/****************************************************************************
 *
 * Licensed to the Apache Software Foundation (ASF) under one or more
 * contributor license agreements.  See the NOTICE file distributed with
 * this work for additional information regarding copyright ownership.  The
 * ASF licenses this file to you under the Apache License, Version 2.0 (the
 * "License"); you may not use this file except in compliance with the
 * License.  You may obtain a copy of the License at
 *
 *   http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
 * WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.  See the
 * License for the specific language governing permissions and limitations
 * under the License.
 *
 ****************************************************************************/

#include <nuttx/config.h>

#ifdef CONFIG_LV_USE_NUTTX_CUSTOM_INIT

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <nuttx/lcd/lcd.h>
#include <nuttx/lcd/lcd_dev.h>

#include <lvgl/lvgl.h>
#include <lvgl/src/display/lv_display_private.h>
#include <lvgl/src/drivers/nuttx/lv_nuttx_entry.h>
#include <lvgl/src/drivers/nuttx/lv_nuttx_touchscreen.h>

#include "../../drivers/lcd/sf32lb_lcd_ioctl.h"

#define SF32LB52_LVGL_DRAW_LINES 100
#define SF32LB52_LVGL_DRAW_SIZE \
  (CONFIG_LCD_HOR_RES_MAX * SF32LB52_LVGL_DRAW_LINES * \
   (CONFIG_LV_COLOR_DEPTH / 8))

struct sf32lb52_lvgl_s
{
  int fd;
  struct lcddev_area_align_s align;
  struct sf32lb_lcd_async_area_s area;
  FAR uint8_t *shadow;
  uint32_t shadow_stride;
  uint32_t shadow_size;
  bool pending;
};

static uint8_t g_draw_buf1[SF32LB52_LVGL_DRAW_SIZE]
  __attribute__((section(".bss.l2_non_ret_bss_lvgl_lcd"), aligned(64)));
static uint8_t g_draw_buf2[SF32LB52_LVGL_DRAW_SIZE]
  __attribute__((section(".bss.l2_non_ret_bss_lvgl_lcd"), aligned(64)));

static int32_t sf32lb52_align_up(int32_t value, uint16_t align)
{
  return (value + align - 1) & ~(align - 1);
}

static void sf32lb52_rounder_cb(lv_event_t *event)
{
  FAR struct sf32lb52_lvgl_s *lcd = lv_event_get_user_data(event);
  FAR lv_area_t *area = lv_event_get_param(event);

  area->x1 &= ~(lcd->align.col_start_align - 1);
  area->y1 &= ~(lcd->align.row_start_align - 1);
  area->x2 = area->x1 +
             sf32lb52_align_up(lv_area_get_width(area),
                               lcd->align.width_align) - 1;
  area->y2 = area->y1 +
             sf32lb52_align_up(lv_area_get_height(area),
                               lcd->align.height_align) - 1;
}

static void sf32lb52_flush_cb(lv_display_t *disp,
                              FAR const lv_area_t *area,
                              FAR uint8_t *pixels)
{
  FAR struct sf32lb52_lvgl_s *lcd = lv_display_get_driver_data(disp);
  uint32_t pixel_size;
  uint32_t row_size;
  int32_t row;
  int ret;

  pixel_size = lv_color_format_get_size(lv_display_get_color_format(disp));
  row_size = lv_area_get_width(area) * pixel_size;

  for (row = area->y1; row <= area->y2; row++)
    {
      memcpy(lcd->shadow + (uint32_t)row * lcd->shadow_stride +
             (uint32_t)area->x1 * pixel_size,
             pixels + (uint32_t)(row - area->y1) * row_size,
             row_size);
    }

  if (!lv_display_flush_is_last(disp))
    {
      return;
    }

  lcd->area.row_start = 0;
  lcd->area.row_end = lv_display_get_vertical_resolution(disp) - 1;
  lcd->area.col_start = 0;
  lcd->area.col_end = lv_display_get_horizontal_resolution(disp) - 1;
  lcd->area.stride = lcd->shadow_stride;
  lcd->area.data = lcd->shadow;

  ret = ioctl(lcd->fd, SF32LB_LCDIOC_PUTAREA_ASYNC,
              (unsigned long)(uintptr_t)&lcd->area);
  if (ret < 0)
    {
      LV_LOG_ERROR("SiFli LCD async submit failed: %d", errno);
      lv_display_flush_ready(disp);
    }
  else
    {
      lcd->pending = true;
    }
}

static void sf32lb52_flush_wait_cb(lv_display_t *disp)
{
  FAR struct sf32lb52_lvgl_s *lcd = lv_display_get_driver_data(disp);
  bool reported = false;
  int ret;

  if (!lcd->pending)
    {
      return;
    }

  do
    {
      ret = ioctl(lcd->fd, SF32LB_LCDIOC_WAITAREA, 0);
      if (ret < 0 && errno == ETIMEDOUT && !reported)
        {
          LV_LOG_ERROR("SiFli LCD async transfer is still pending");
          reported = true;
        }
    }
  while (ret < 0 && errno == ETIMEDOUT);

  if (ret < 0)
    {
      LV_LOG_ERROR("SiFli LCD async wait failed: %d", errno);
    }

  lcd->pending = false;
}

static void sf32lb52_display_delete_cb(lv_event_t *event)
{
  FAR lv_display_t *disp = lv_event_get_target(event);
  FAR struct sf32lb52_lvgl_s *lcd = lv_display_get_driver_data(disp);

  if (lcd == NULL)
    {
      return;
    }

  sf32lb52_flush_wait_cb(disp);
  lv_display_set_driver_data(disp, NULL);
  lv_display_set_flush_cb(disp, NULL);
  lv_display_set_flush_wait_cb(disp, NULL);
  disp->buf_1 = NULL;
  disp->buf_2 = NULL;

  if (lcd->fd >= 0)
    {
      close(lcd->fd);
    }

  lv_free(lcd->shadow);
  lv_free(lcd);
}

static lv_display_t *sf32lb52_display_create(FAR const char *path)
{
  struct fb_videoinfo_s vinfo;
  struct lcd_planeinfo_s pinfo;
  FAR struct sf32lb52_lvgl_s *lcd;
  FAR lv_display_t *disp;
  uint32_t pixel_size;
  int fd;

  fd = open(path, O_CLOEXEC);
  if (fd < 0)
    {
      LV_LOG_ERROR("cannot open SiFli LCD %s: %d", path, errno);
      return NULL;
    }

  if (ioctl(fd, LCDDEVIO_GETVIDEOINFO,
            (unsigned long)(uintptr_t)&vinfo) < 0 ||
      ioctl(fd, LCDDEVIO_GETPLANEINFO,
            (unsigned long)(uintptr_t)&pinfo) < 0)
    {
      LV_LOG_ERROR("cannot query SiFli LCD: %d", errno);
      close(fd);
      return NULL;
    }

  lcd = lv_malloc_zeroed(sizeof(*lcd));
  if (lcd == NULL)
    {
      close(fd);
      return NULL;
    }

  disp = lv_display_create(vinfo.xres, vinfo.yres);
  if (disp == NULL)
    {
      lv_free(lcd);
      close(fd);
      return NULL;
    }

  lcd->fd = fd;
  pixel_size = lv_color_format_get_size(lv_display_get_color_format(disp));
  lcd->shadow_stride = vinfo.xres * pixel_size;
  lcd->shadow_size = lcd->shadow_stride * vinfo.yres;
  lcd->shadow = lv_malloc_zeroed(lcd->shadow_size);
  if (lcd->shadow == NULL)
    {
      lv_display_delete(disp);
      lv_free(lcd);
      close(fd);
      return NULL;
    }

  if (ioctl(fd, LCDDEVIO_GETAREAALIGN,
            (unsigned long)(uintptr_t)&lcd->align) < 0)
    {
      lcd->align.row_start_align = 1;
      lcd->align.height_align = 1;
      lcd->align.col_start_align = 1;
      lcd->align.width_align = 1;
      lcd->align.buf_align = sizeof(uintptr_t);
    }

  lv_display_set_buffers(disp, g_draw_buf1, g_draw_buf2,
                         sizeof(g_draw_buf1), LV_DISPLAY_RENDER_MODE_PARTIAL);
  lv_display_set_driver_data(disp, lcd);
  lv_display_set_flush_cb(disp, sf32lb52_flush_cb);
  lv_display_set_flush_wait_cb(disp, sf32lb52_flush_wait_cb);
  lv_display_add_event_cb(disp, sf32lb52_rounder_cb,
                          LV_EVENT_INVALIDATE_AREA, lcd);
  lv_display_add_event_cb(disp, sf32lb52_display_delete_cb,
                          LV_EVENT_DELETE, NULL);

  LV_LOG_USER("SiFli LCD draw buffers=%p/%p size=%u shadow=%p size=%u",
              g_draw_buf1, g_draw_buf2, (unsigned int)sizeof(g_draw_buf1),
              lcd->shadow, (unsigned int)lcd->shadow_size);
  return disp;
}

void lv_nuttx_init_custom(FAR const lv_nuttx_dsc_t *dsc,
                          FAR lv_nuttx_result_t *result)
{
  if (dsc == NULL)
    {
      return;
    }

  if (result != NULL && dsc->fb_path != NULL)
    {
      result->disp = sf32lb52_display_create(dsc->fb_path);
    }

#ifdef CONFIG_LV_USE_NUTTX_TOUCHSCREEN
  if (result != NULL && dsc->input_path != NULL)
    {
      result->indev = lv_nuttx_touchscreen_create(dsc->input_path);
    }

  if (result != NULL && dsc->utouch_path != NULL)
    {
      result->utouch_indev = lv_nuttx_touchscreen_create(dsc->utouch_path);
    }
#endif
}

void lv_nuttx_deinit_custom(FAR lv_nuttx_result_t *result)
{
  if (result == NULL)
    {
      return;
    }

  if (result->disp != NULL)
    {
      lv_display_delete(result->disp);
      result->disp = NULL;
    }

  if (result->indev != NULL)
    {
      lv_indev_delete(result->indev);
      result->indev = NULL;
    }

  if (result->utouch_indev != NULL)
    {
      lv_indev_delete(result->utouch_indev);
      result->utouch_indev = NULL;
    }
}

#endif /* CONFIG_LV_USE_NUTTX_CUSTOM_INIT */
