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
#include <sched.h>
#include <semaphore.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <nuttx/lcd/lcd.h>
#include <nuttx/lcd/lcd_dev.h>
#include <nuttx/cache.h>
#include <nuttx/clock.h>
#include <nuttx/irq.h>

#include <lvgl/lvgl.h>
#include <lvgl/src/display/lv_display_private.h>
#include <lvgl/src/drivers/nuttx/lv_nuttx_entry.h>
#include <lvgl/src/drivers/nuttx/lv_nuttx_touchscreen.h>

#include "../../drivers/lcd/sf32lb_lcd_ioctl.h"
#include "sf32lb52_dmacopy.h"
#include "sf32lb52_lvgl_stats.h"

#define SF32LB52_LVGL_DRAW_LINES 100
#define SF32LB52_LVGL_DRAW_SIZE \
  (CONFIG_LCD_HOR_RES_MAX * SF32LB52_LVGL_DRAW_LINES * \
   (CONFIG_LV_COLOR_DEPTH / 8))
#define SF32LB52_LVGL_USE_SUBMIT_WORKER 0
#define SF32LB52_LVGL_USE_ASYNC_SUBMIT  1
#define SF32LB52_LVGL_SUBMIT_WORKER_STACK 4096
#define SF32LB52_LVGL_DMA_COPY_TIMEOUT_MS 2000
#define SF32LB52_LVGL_USE_DIRECT_FB 0
#define SF32LB52_LVGL_USE_SCANOUT_MANAGER 0
#define SF32LB52_LVGL_SCANOUT_COUNT 2
#define SF32LB52_LVGL_USE_SCANOUT_DMA 1
#define SF32LB52_LVGL_SYNC_WAIT_SCANOUT_DMA 1
#define SF32LB52_LVGL_USE_SHADOW_DMA_COPY 1
#define SF32LB52_LVGL_EARLY_DMA_FLUSH 1

struct sf32lb52_scanout_s
{
  FAR uint8_t *data;
  lv_area_t stale_area;
  lv_area_t clip;
  bool stale_valid;
  bool ready;
  bool flushing;
};

struct sf32lb52_lvgl_s
{
  int fd;
  struct lcddev_area_align_s align;
  struct sf32lb_lcd_async_area_s area;
  FAR uint8_t *shadow;
  FAR uint8_t *direct_buf1;
  FAR uint8_t *direct_buf2;
  struct sf32lb52_scanout_s scanout[SF32LB52_LVGL_SCANOUT_COUNT];
  uint32_t shadow_stride;
  uint32_t shadow_size;
  bool direct_mode;
  bool scanout_mode;
  bool direct_flush_waiting;
  int8_t scanout_flushing_idx;
  lv_area_t dirty_area;
  bool dirty_valid;
  bool ready;
  bool pending;
  bool deferred_submit;
  bool async_scheduled;
  sem_t submit_req;
  sem_t submit_done;
  int submit_ret;
  int worker_pid;
  bool worker_stop;
  bool worker_running;
  struct
  {
    lv_display_t *disp;
    lv_area_t area;
    FAR uint8_t *pixels;
    uint32_t pixel_size;
    uint32_t row_size;
    bool last;
    bool dma;
    bool in_progress;
    bool submitted_early;
    int8_t scanout_slot;
    clock_t start;
  } copy;
  struct sf32lb52_lvgl_display_stats_s stats;
};

static uint8_t g_draw_buf1[SF32LB52_LVGL_DRAW_SIZE]
  __attribute__((section(".bss.l2_non_ret_bss_lvgl_lcd"), aligned(64)));
static uint8_t g_draw_buf2[SF32LB52_LVGL_DRAW_SIZE]
  __attribute__((section(".bss.l2_non_ret_bss_lvgl_lcd"), aligned(64)));

static FAR struct sf32lb52_lvgl_s *g_submit_worker_lcd;
static FAR struct sf32lb52_lvgl_s *g_display_lcd;

static void sf32lb52_flush_wait_cb(lv_display_t *disp);
static int sf32lb52_submit_async(FAR struct sf32lb52_lvgl_s *lcd);
static void sf32lb52_async_submit_cb(void *arg);
static void sf32lb52_direct_flush(FAR struct sf32lb52_lvgl_s *lcd,
                                  lv_display_t *disp,
                                  FAR const lv_area_t *area,
                                  FAR uint8_t *pixels);

static void sf32lb52_stats_add_duration(FAR uint32_t *total,
                                        FAR uint32_t *maximum,
                                        clock_t start)
{
  uint32_t elapsed = (uint32_t)(clock_systime_ticks() - start);

  *total += elapsed;
  if (elapsed > *maximum)
    {
      *maximum = elapsed;
    }
}

int sf32lb52_lvgl_get_display_stats(
  FAR struct sf32lb52_lvgl_display_stats_s *stats)
{
  irqstate_t flags;

  if (stats == NULL || g_display_lcd == NULL)
    {
      return -ENODEV;
    }

  flags = up_irq_save();
  *stats = g_display_lcd->stats;
  up_irq_restore(flags);
  return OK;
}

int sf32lb52_lvgl_reset_display_stats(void)
{
  irqstate_t flags;

  if (g_display_lcd == NULL)
    {
      return -ENODEV;
    }

  flags = up_irq_save();
  memset(&g_display_lcd->stats, 0, sizeof(g_display_lcd->stats));
  up_irq_restore(flags);
  return OK;
}

static void sf32lb52_submit_deferred(FAR struct sf32lb52_lvgl_s *lcd)
{
  int ret;

  if (!lcd->deferred_submit)
    {
      return;
    }

  lcd->deferred_submit = false;
  lcd->async_scheduled = false;

  if (!lcd->ready)
    {
      lcd->stats.state_error_count++;
      LV_LOG_ERROR("SiFli LCD submit without a ready framebuffer");
      return;
    }

  if (lcd->pending)
    {
      bool reported = false;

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
      lcd->stats.pending_wait_count++;
    }

  ret = sf32lb52_submit_async(lcd);
  if (ret < 0)
    {
      LV_LOG_ERROR("SiFli LCD async submit failed: %d", errno);
      lcd->ready = false;
    }
  else
    {
      lcd->pending = true;
      lcd->ready = false;
      lcd->stats.submit_count++;
    }
}

static void sf32lb52_schedule_deferred_submit(FAR struct sf32lb52_lvgl_s *lcd)
{
  lcd->deferred_submit = true;
  lcd->stats.deferred_submit_count++;
  if (!lcd->async_scheduled)
    {
      lcd->async_scheduled = lv_async_call(sf32lb52_async_submit_cb, lcd) ==
                             LV_RESULT_OK;
      if (!lcd->async_scheduled)
        {
          sf32lb52_submit_deferred(lcd);
        }
    }
}

static void sf32lb52_async_submit_cb(void *arg)
{
  sf32lb52_submit_deferred(arg);
}

static void sf32lb52_sem_wait_uninterruptible(FAR sem_t *sem)
{
  while (sem_wait(sem) < 0 && errno == EINTR)
    {
    }
}

static void sf32lb52_sem_drain(FAR sem_t *sem)
{
  while (sem_trywait(sem) == 0)
    {
    }
}

static int sf32lb52_submit_worker(int argc, FAR char *argv[])
{
  FAR struct sf32lb52_lvgl_s *lcd = g_submit_worker_lcd;

  (void)argc;
  (void)argv;

  if (lcd == NULL)
    {
      return -ENODEV;
    }

  lcd->worker_running = true;

  for (; ; )
    {
      sf32lb52_sem_wait_uninterruptible(&lcd->submit_req);
      if (lcd->worker_stop)
        {
          break;
        }

      lcd->submit_ret = ioctl(lcd->fd, SF32LB_LCDIOC_PUTAREA_ASYNC,
                              (unsigned long)(uintptr_t)&lcd->area);
      sem_post(&lcd->submit_done);
    }

  lcd->worker_running = false;
  return OK;
}

static int sf32lb52_submit_async(FAR struct sf32lb52_lvgl_s *lcd)
{
#if SF32LB52_LVGL_USE_SUBMIT_WORKER
  sf32lb52_sem_drain(&lcd->submit_done);
  lcd->submit_ret = -EINPROGRESS;
  sem_post(&lcd->submit_req);
  sf32lb52_sem_wait_uninterruptible(&lcd->submit_done);
  return lcd->submit_ret;
#else
  return ioctl(lcd->fd, SF32LB_LCDIOC_PUTAREA_ASYNC,
               (unsigned long)(uintptr_t)&lcd->area);
#endif
}

static void sf32lb52_submit_ready_now(FAR struct sf32lb52_lvgl_s *lcd)
{
  bool reported = false;
  int ret;

  if (!lcd->ready)
    {
      lcd->stats.state_error_count++;
      LV_LOG_ERROR("SiFli LCD submit without a ready framebuffer");
      return;
    }

  if (lcd->pending)
    {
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
      lcd->stats.pending_wait_count++;
    }

  ret = sf32lb52_submit_async(lcd);
  if (ret < 0)
    {
      LV_LOG_ERROR("SiFli LCD async submit failed: %d", errno);
      lcd->ready = false;
    }
  else
    {
      lcd->pending = true;
      lcd->ready = false;
      lcd->stats.submit_count++;
    }
}

static void sf32lb52_wait_writeable(lv_display_t *disp,
                                    FAR const lv_area_t *area)
{
  FAR struct sf32lb52_lvgl_s *lcd = lv_display_get_driver_data(disp);
  struct sf32lb_lcd_async_area_s wait_area;
  bool reported = false;
  int ret;

  if (lcd->deferred_submit)
    {
      sf32lb52_submit_deferred(lcd);
    }

  if (!lcd->pending)
    {
      return;
    }

  wait_area.row_start = area->y1;
  wait_area.row_end = area->y2;
  wait_area.col_start = area->x1;
  wait_area.col_end = area->x2;
  wait_area.stride = 0;
  wait_area.data = NULL;

  do
    {
      ret = ioctl(lcd->fd, SF32LB_LCDIOC_WAITWRITE,
                  (unsigned long)(uintptr_t)&wait_area);
      if (ret < 0 && errno == ETIMEDOUT && !reported)
        {
          LV_LOG_ERROR("SiFli LCD framebuffer lines are still busy");
          reported = true;
        }
    }
  while (ret < 0 && errno == ETIMEDOUT);

  if (ret < 0)
    {
      LV_LOG_ERROR("SiFli LCD framebuffer write wait failed: %d", errno);
    }
}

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

/* This is intentionally separate from submitting the copy.  The SDK's
 * write_fb_async callback is the ownership boundary: only after it runs may
 * LVGL reuse the draw buffer or may the retained FB become ready for LCDC.
 */

static bool sf32lb52_publish_frame_ready(FAR struct sf32lb52_lvgl_s *lcd)
{
  FAR lv_display_t *disp = lcd->copy.disp;
  FAR const lv_area_t *area = &lcd->copy.area;

  if (!lcd->dirty_valid)
    {
      lcd->dirty_area = *area;
      lcd->dirty_valid = true;
    }
  else
    {
      _lv_area_join(&lcd->dirty_area, &lcd->dirty_area, area);
      lcd->stats.clip_join_count++;
    }

  if (!lcd->copy.last)
    {
      return false;
    }

  if (!lcd->dirty_valid)
    {
      return false;
    }

  /* Match SDK drv_lcd_fb::fb_clip semantics: LCDC receives the actual joined
   * dirty clip.  Do not expand a large bounding box to a full frame here;
   * that was a Vela-only throughput heuristic and changes the amount of data
   * transmitted independently of the application's invalidated region.
   */

  lcd->area.row_start = lcd->dirty_area.y1;
  lcd->area.row_end = lcd->dirty_area.y2;
  lcd->area.col_start = lcd->dirty_area.x1;
  lcd->area.col_end = lcd->dirty_area.x2;

  if (lcd->area.row_start == 0 &&
      lcd->area.row_end == lv_display_get_vertical_resolution(disp) - 1 &&
      lcd->area.col_start == 0 &&
      lcd->area.col_end == lv_display_get_horizontal_resolution(disp) - 1)
    {
      lcd->stats.full_frame_clip_count++;
    }

  lcd->area.stride = lcd->shadow_stride;
  lcd->area.data = lcd->shadow;
  lcd->ready = true;
  lcd->stats.frame_ready_count++;
  lcd->dirty_valid = false;
  return true;
}

static void sf32lb52_flush_after_copy(FAR struct sf32lb52_lvgl_s *lcd)
{
  FAR lv_display_t *disp = lcd->copy.disp;
  int ret;

  if (!sf32lb52_publish_frame_ready(lcd))
    {
      lv_display_flush_ready(disp);
      return;
    }

#if SF32LB52_LVGL_USE_ASYNC_SUBMIT
  (void)ret;
  sf32lb52_schedule_deferred_submit(lcd);
  lv_display_flush_ready(disp);
#else
  ret = sf32lb52_submit_async(lcd);
  if (ret < 0)
    {
      LV_LOG_ERROR("SiFli LCD async submit failed: %d", errno);
      lcd->ready = false;
      lv_display_flush_ready(disp);
    }
  else
    {
      lcd->pending = true;
      lcd->ready = false;
      lcd->stats.submit_count++;
      lv_display_flush_ready(disp);
    }
#endif
}

static void sf32lb52_direct_cache_clean(FAR struct sf32lb52_lvgl_s *lcd,
                                         FAR const lv_area_t *area,
                                         FAR uint8_t *pixels)
{
  int32_t row;
  size_t bytes = (size_t)lv_area_get_width(area) * lcd->copy.pixel_size;

  /* Only clean bytes whose framebuffer contents are being published.  Do not
   * clean the stride gap: it can belong to an unrelated line-valid region on
   * the other half of the single-buffer compatibility path. */

  for (row = area->y1; row <= area->y2; row++)
    {
      uintptr_t start = (uintptr_t)pixels +
                        (size_t)row * lcd->shadow_stride +
                        (size_t)area->x1 * lcd->copy.pixel_size;
      up_clean_dcache(start, start + bytes);
    }
}

static bool sf32lb52_area_is_full(lv_display_t *disp,
                                  FAR const lv_area_t *area)
{
  return area->x1 == 0 &&
         area->y1 == 0 &&
         area->x2 == lv_display_get_horizontal_resolution(disp) - 1 &&
         area->y2 == lv_display_get_vertical_resolution(disp) - 1;
}

static void sf32lb52_area_join_valid(FAR lv_area_t *dst,
                                     FAR bool *dst_valid,
                                     FAR const lv_area_t *src)
{
  if (!*dst_valid)
    {
      *dst = *src;
      *dst_valid = true;
    }
  else
    {
      _lv_area_join(dst, dst, src);
    }
}

static int sf32lb52_scanout_submit_ready(FAR struct sf32lb52_lvgl_s *lcd)
{
  FAR struct sf32lb52_scanout_s *slot;
  int i;
  int ret;

  if (lcd->pending)
    {
      return -EBUSY;
    }

  for (i = 0; i < SF32LB52_LVGL_SCANOUT_COUNT; i++)
    {
      slot = &lcd->scanout[i];
      if (!slot->ready)
        {
          continue;
        }

      lcd->area.row_start = slot->clip.y1;
      lcd->area.row_end = slot->clip.y2;
      lcd->area.col_start = slot->clip.x1;
      lcd->area.col_end = slot->clip.x2;
      lcd->area.stride = lcd->shadow_stride;
      lcd->area.data = slot->data;

      ret = sf32lb52_submit_async(lcd);
      if (ret < 0)
        {
          lcd->stats.state_error_count++;
          slot->ready = false;
          LV_LOG_ERROR("SiFli scanout submit failed: %d", errno);
          return ret;
        }

      slot->ready = false;
      slot->flushing = true;
      lcd->pending = true;
      lcd->scanout_flushing_idx = i;
      lcd->stats.submit_count++;
      lcd->stats.scanout_queued_count++;
      return OK;
    }

  return -ENOENT;
}

static int sf32lb52_scanout_wait_pending(FAR struct sf32lb52_lvgl_s *lcd)
{
  FAR struct sf32lb52_scanout_s *slot;
  bool reported = false;
  int ret;

  if (!lcd->pending)
    {
      return OK;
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

  if (lcd->scanout_flushing_idx >= 0 &&
      lcd->scanout_flushing_idx < SF32LB52_LVGL_SCANOUT_COUNT)
    {
      slot = &lcd->scanout[lcd->scanout_flushing_idx];
      slot->flushing = false;
    }

  lcd->scanout_flushing_idx = -1;
  lcd->pending = false;
  lcd->stats.pending_wait_count++;
  lcd->stats.scanout_flush_complete_count++;
  return ret;
}

static int sf32lb52_scanout_find_writeable(FAR struct sf32lb52_lvgl_s *lcd)
{
  int i;

  for (i = 0; i < SF32LB52_LVGL_SCANOUT_COUNT; i++)
    {
      if (!lcd->scanout[i].ready && !lcd->scanout[i].flushing)
        {
          return i;
        }
    }

  return -1;
}

static void sf32lb52_scanout_mark_stale(FAR struct sf32lb52_lvgl_s *lcd,
                                        FAR const lv_area_t *area)
{
  int i;

  for (i = 0; i < SF32LB52_LVGL_SCANOUT_COUNT; i++)
    {
      bool was_valid = lcd->scanout[i].stale_valid;

      sf32lb52_area_join_valid(&lcd->scanout[i].stale_area,
                               &lcd->scanout[i].stale_valid, area);
      if (was_valid)
        {
          lcd->stats.scanout_stale_join_count++;
        }
    }
}

static void sf32lb52_scanout_copy_cpu(FAR struct sf32lb52_lvgl_s *lcd)
{
  FAR struct sf32lb52_scanout_s *slot =
    &lcd->scanout[lcd->copy.scanout_slot];
  FAR const lv_area_t *area = &lcd->copy.area;
  int32_t row;

  for (row = area->y1; row <= area->y2; row++)
    {
      memcpy(slot->data + (uint32_t)row * lcd->shadow_stride +
             (uint32_t)area->x1 * lcd->copy.pixel_size,
             lcd->copy.pixels + (uint32_t)row * lcd->shadow_stride +
             (uint32_t)area->x1 * lcd->copy.pixel_size,
             lcd->copy.row_size);
    }
}

static void sf32lb52_scanout_copy_complete(FAR struct sf32lb52_lvgl_s *lcd)
{
  FAR struct sf32lb52_scanout_s *slot =
    &lcd->scanout[lcd->copy.scanout_slot];
  FAR lv_display_t *disp = lcd->copy.disp;

  lcd->copy.in_progress = false;
  lcd->copy.dma = false;
  slot->clip = lcd->copy.area;
  slot->stale_valid = false;
  slot->ready = true;
  lcd->stats.copy_complete_count++;
  lcd->stats.frame_ready_count++;
  lcd->stats.scanout_ready_count++;
  sf32lb52_stats_add_duration(&lcd->stats.copy_ticks_total,
                              &lcd->stats.copy_ticks_max,
                              lcd->copy.start);

  if (!lcd->pending)
    {
      (void)sf32lb52_scanout_submit_ready(lcd);
    }

  lcd->copy.scanout_slot = -1;
  lv_display_flush_ready(disp);
}

static void sf32lb52_scanout_copy_submit(FAR struct sf32lb52_lvgl_s *lcd,
                                         FAR lv_display_t *disp,
                                         FAR const lv_area_t *area,
                                         FAR uint8_t *pixels,
                                         int slot_idx)
{
  struct sf32lb52_dmacopy_job_s job;
  int ret;

  lcd->copy.disp = disp;
  lcd->copy.area = *area;
  lcd->copy.pixels = pixels;
  lcd->copy.pixel_size =
    lv_color_format_get_size(lv_display_get_color_format(disp));
  lcd->copy.row_size = lv_area_get_width(area) * lcd->copy.pixel_size;
  lcd->copy.last = true;
  lcd->copy.in_progress = true;
  lcd->copy.dma = false;
  lcd->copy.scanout_slot = slot_idx;
  lcd->copy.start = clock_systime_ticks();
  lcd->stats.copy_count++;
  lcd->stats.copy_bytes += lcd->copy.row_size * lv_area_get_height(area);

  job.src = pixels + (uint32_t)area->y1 * lcd->shadow_stride +
            (uint32_t)area->x1 * lcd->copy.pixel_size;
  job.dst = lcd->scanout[slot_idx].data +
            (uint32_t)area->y1 * lcd->shadow_stride +
            (uint32_t)area->x1 * lcd->copy.pixel_size;

  if (area->x1 == 0 && lcd->copy.row_size == lcd->shadow_stride)
    {
      job.row_bytes = lcd->copy.row_size * lv_area_get_height(area);
      job.src_stride = job.row_bytes;
      job.dst_stride = job.row_bytes;
      job.rows = 1;
    }
  else
    {
      job.row_bytes = lcd->copy.row_size;
      job.src_stride = lcd->shadow_stride;
      job.dst_stride = lcd->shadow_stride;
      job.rows = lv_area_get_height(area);
    }

#if SF32LB52_LVGL_USE_SCANOUT_DMA
  ret = sf32lb52_dmacopy_start(&job);
  if (ret == OK)
    {
      lcd->copy.dma = true;
#if SF32LB52_LVGL_SYNC_WAIT_SCANOUT_DMA
      ret = sf32lb52_dmacopy_wait(SF32LB52_LVGL_DMA_COPY_TIMEOUT_MS);
      if (ret < 0)
        {
          lcd->stats.state_error_count++;
          LV_LOG_ERROR("SiFli scanout DMA copy failed: %d; using CPU", ret);
          sf32lb52_scanout_copy_cpu(lcd);
        }

      sf32lb52_scanout_copy_complete(lcd);
#endif
      return;
    }

  lcd->stats.state_error_count++;
  LV_LOG_WARN("SiFli scanout DMA copy start failed: %d; using CPU", ret);
#else
  (void)job;
  (void)ret;
#endif
  sf32lb52_scanout_copy_cpu(lcd);
  sf32lb52_scanout_copy_complete(lcd);
}

static void sf32lb52_direct_flush(FAR struct sf32lb52_lvgl_s *lcd,
                                  lv_display_t *disp,
                                  FAR const lv_area_t *area,
                                  FAR uint8_t *pixels)
{
  lv_area_t frame_dirty;
  int slot_idx;

  lcd->copy.disp = disp;
  lcd->copy.area = *area;
  lcd->copy.pixels = pixels;
  lcd->copy.pixel_size = lv_color_format_get_size(
    lv_display_get_color_format(disp));
  lcd->copy.last = lv_display_flush_is_last(disp);

  sf32lb52_area_join_valid(&lcd->dirty_area, &lcd->dirty_valid, area);

  if (!lcd->copy.last)
    {
      /* The buffer remains the active direct render target; no LCDC owns it
       * until the final area submits this frame. */
      lv_display_flush_ready(disp);
      return;
    }

  frame_dirty = lcd->dirty_area;
  lcd->dirty_valid = false;

  if (sf32lb52_area_is_full(disp, &frame_dirty))
    {
      lcd->stats.full_frame_clip_count++;
    }

  if (!lcd->scanout_mode)
    {
      int ret;

      lcd->area.row_start = frame_dirty.y1;
      lcd->area.row_end = frame_dirty.y2;
      lcd->area.col_start = frame_dirty.x1;
      lcd->area.col_end = frame_dirty.x2;
      lcd->area.stride = lcd->shadow_stride;
      lcd->area.data = pixels;
      sf32lb52_direct_cache_clean(lcd, &frame_dirty, pixels);

      ret = sf32lb52_submit_async(lcd);
      if (ret < 0)
        {
          lcd->stats.state_error_count++;
          LV_LOG_ERROR("SiFli direct framebuffer submit failed: %d", errno);
          lv_display_flush_ready(disp);
          return;
        }

      lcd->pending = true;
      lcd->direct_flush_waiting = true;
      lcd->stats.submit_count++;
      return;
    }

  sf32lb52_scanout_mark_stale(lcd, &frame_dirty);

  slot_idx = sf32lb52_scanout_find_writeable(lcd);
  if (slot_idx < 0)
    {
      lcd->stats.scanout_backpressure_wait_count++;
      (void)sf32lb52_scanout_wait_pending(lcd);
      (void)sf32lb52_scanout_submit_ready(lcd);
      slot_idx = sf32lb52_scanout_find_writeable(lcd);
    }

  if (slot_idx < 0 || !lcd->scanout[slot_idx].stale_valid)
    {
      lcd->stats.state_error_count++;
      LV_LOG_ERROR("SiFli scanout has no writeable framebuffer");
      sf32lb52_direct_cache_clean(lcd, &frame_dirty, pixels);
      lv_display_flush_ready(disp);
      return;
    }

  /* Copy every region this scanout missed, not just this frame's dirty clip.
   * This mirrors SDK two-FB ownership while keeping Vela direct rendering.
   */

  sf32lb52_scanout_copy_submit(lcd, disp,
                               &lcd->scanout[slot_idx].stale_area,
                               pixels, slot_idx);
}

static void sf32lb52_shadow_copy_complete(
  FAR struct sf32lb52_lvgl_s *lcd)
{
  FAR lv_display_t *disp = lcd->copy.disp;
  bool submitted_early = lcd->copy.submitted_early;

  lcd->copy.in_progress = false;
  lcd->copy.dma = false;
  lcd->copy.submitted_early = false;
  lcd->stats.copy_complete_count++;
  sf32lb52_stats_add_duration(&lcd->stats.copy_ticks_total,
                               &lcd->stats.copy_ticks_max,
                               lcd->copy.start);

  if (submitted_early)
    {
      lv_display_flush_ready(disp);
      return;
    }

  sf32lb52_flush_after_copy(lcd);
}

static void sf32lb52_shadow_copy_cpu(FAR struct sf32lb52_lvgl_s *lcd)
{
  FAR const lv_area_t *area = &lcd->copy.area;
  int32_t row;

  for (row = area->y1; row <= area->y2; row++)
    {
      memcpy(lcd->shadow + (uint32_t)row * lcd->shadow_stride +
             (uint32_t)area->x1 * lcd->copy.pixel_size,
             lcd->copy.pixels + (uint32_t)(row - area->y1) *
                                lcd->copy.row_size,
             lcd->copy.row_size);
    }
}

static void sf32lb52_shadow_copy_submit(FAR struct sf32lb52_lvgl_s *lcd,
                                         FAR lv_display_t *disp,
                                         FAR const lv_area_t *area,
                                         FAR uint8_t *pixels)
{
  struct sf32lb52_dmacopy_job_s job;
  int ret;

  if (lcd->copy.in_progress)
    {
      lcd->stats.state_error_count++;
      LV_LOG_ERROR("SiFli LCD shadow copy overlaps a live source buffer");
      return;
    }

  lcd->copy.disp = disp;
  lcd->copy.area = *area;
  lcd->copy.pixels = pixels;
  lcd->copy.pixel_size =
    lv_color_format_get_size(lv_display_get_color_format(disp));
  lcd->copy.row_size = lv_area_get_width(area) * lcd->copy.pixel_size;
  lcd->copy.last = lv_display_flush_is_last(disp);
  lcd->copy.in_progress = true;
  lcd->copy.dma = false;
  lcd->copy.submitted_early = false;
  lcd->copy.start = clock_systime_ticks();
  lcd->stats.copy_count++;
  lcd->stats.copy_bytes += lcd->copy.row_size * lv_area_get_height(area);

  /* Preserve the source draw buffer until flush_wait_cb returns the DMA
   * completion to this LVGL task.  That makes the hardware ownership window
   * explicit while allowing LVGL to render into its other partial buffer.
   */

  job.src = pixels;
  job.dst = lcd->shadow + (uint32_t)area->y1 * lcd->shadow_stride +
            (uint32_t)area->x1 * lcd->copy.pixel_size;

  /* A full-width partial buffer is one physically contiguous source and
   * destination span.  Submit it as one DMA job so the dynamic HAL can chain
   * its own count-limited segments without one IRQ/configuration round trip
   * per display row.  Narrower clips retain the row-by-row form: treating
   * their destination stride gap as pixels would overwrite valid framebuffer
   * data and violate the LCDC line-valid contract.
   */

  if (area->x1 == 0 && lcd->copy.row_size == lcd->shadow_stride)
    {
      job.row_bytes = lcd->copy.row_size * lv_area_get_height(area);
      job.src_stride = job.row_bytes;
      job.dst_stride = job.row_bytes;
      job.rows = 1;
    }
  else
    {
      /* The SDK's fast copy path is optimized for continuous framebuffer
       * spans.  A narrow dirty clip would require one DMA transaction per
       * row in this Vela adapter; the setup/IRQ cost is higher than a CPU
       * memcpy for benchmark-sized clips and can add long tail latency.
       */

      sf32lb52_shadow_copy_cpu(lcd);
      sf32lb52_shadow_copy_complete(lcd);
      return;
    }

#if SF32LB52_LVGL_USE_SHADOW_DMA_COPY
  ret = sf32lb52_dmacopy_start(&job);
  if (ret == OK)
    {
      lcd->copy.dma = true;
#if SF32LB52_LVGL_EARLY_DMA_FLUSH
      /* SDK drv_lcd_fb treats framebuffer copy completion as the LVGL
       * ownership boundary, but starts LCDC as soon as a final continuous
       * DMA copy is in flight when DMA is faster than LCDC.  Keep the same
       * rule here: LVGL's draw buffer is not released until the DMA finishes,
       * while the panel can overlap its TE/LCDC wait with the copy.
       */

      if (lcd->copy.last && sf32lb52_publish_frame_ready(lcd))
        {
          lcd->stats.early_submit_count++;
          lcd->copy.submitted_early = true;
          sf32lb52_submit_ready_now(lcd);
        }
#endif
      return;
    }

  /* A transient dynamic-channel shortage must never release LVGL's source
   * early or leave a half-updated retained framebuffer.  Complete this same
   * clip on CPU under the existing ownership contract and retain visibility
   * through lcdstat state_error_count.
   */

  lcd->stats.state_error_count++;
  LV_LOG_WARN("SiFli DMA shadow copy start failed: %d; using CPU", ret);
#else
  (void)job;
  (void)ret;
#endif
  sf32lb52_shadow_copy_cpu(lcd);
  sf32lb52_shadow_copy_complete(lcd);
}

static void sf32lb52_flush_cb(lv_display_t *disp,
                              FAR const lv_area_t *area,
                              FAR uint8_t *pixels)
{
  FAR struct sf32lb52_lvgl_s *lcd = lv_display_get_driver_data(disp);

  if (lcd->direct_mode)
    {
      sf32lb52_direct_flush(lcd, disp, area, pixels);
      return;
    }

  /* Preserve the established line-valid single retained framebuffer path:
   * resolve a deferred panel submit before touching any potentially busy
   * shadow line, then let the copy completion path publish LVGL readiness.
   */

  if (lcd->deferred_submit)
    {
      sf32lb52_submit_deferred(lcd);
    }

  if (lv_display_flush_is_last(disp) && !SF32LB52_LVGL_USE_ASYNC_SUBMIT)
    {
      sf32lb52_flush_wait_cb(disp);
    }
  else
    {
      sf32lb52_wait_writeable(disp, area);
    }

  sf32lb52_shadow_copy_submit(lcd, disp, area, pixels);
}

static void sf32lb52_flush_wait_cb(lv_display_t *disp)
{
  FAR struct sf32lb52_lvgl_s *lcd = lv_display_get_driver_data(disp);
  bool reported = false;
  bool waited_copy = false;
  bool submitted_early = false;
  int ret;

  /* This callback runs in LVGL's refresh task, not the DMA ISR.  The DMA ISR
   * only advances rows and posts its semaphore.  Consequently all LVGL state
   * (flush_ready, dirty join, ready/deferred/pending) stays task-owned exactly
   * like SDK drv_lcd_fb's async-copy completion path.
   */

  if (lcd->copy.in_progress && lcd->copy.dma)
    {
      submitted_early = lcd->copy.submitted_early;
      ret = sf32lb52_dmacopy_wait(SF32LB52_LVGL_DMA_COPY_TIMEOUT_MS);
      if (ret < 0)
        {
          lcd->stats.state_error_count++;
          LV_LOG_ERROR("SiFli DMA display copy failed: %d; using CPU", ret);
          if (lcd->direct_mode && lcd->copy.scanout_slot >= 0)
            {
              sf32lb52_scanout_copy_cpu(lcd);
            }
          else
            {
              sf32lb52_shadow_copy_cpu(lcd);
            }
        }

      if (lcd->direct_mode && lcd->copy.scanout_slot >= 0)
        {
          sf32lb52_scanout_copy_complete(lcd);
          return;
        }
      else
        {
          sf32lb52_shadow_copy_complete(lcd);
        }

      waited_copy = true;
    }

  if (submitted_early || waited_copy)
    {
      return;
    }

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

  if (lcd->scanout_mode && lcd->scanout_flushing_idx >= 0 &&
      lcd->scanout_flushing_idx < SF32LB52_LVGL_SCANOUT_COUNT)
    {
      lcd->scanout[lcd->scanout_flushing_idx].flushing = false;
      lcd->scanout_flushing_idx = -1;
      lcd->stats.scanout_flush_complete_count++;
    }

  lcd->pending = false;
  lcd->stats.pending_wait_count++;

  if (lcd->scanout_mode)
    {
      (void)sf32lb52_scanout_submit_ready(lcd);
    }
  else if (lcd->direct_mode && lcd->direct_flush_waiting)
    {
      lcd->direct_flush_waiting = false;
      lv_display_flush_ready(disp);
    }
}

static void sf32lb52_display_delete_cb(lv_event_t *event)
{
  FAR lv_display_t *disp = lv_event_get_target(event);
  FAR struct sf32lb52_lvgl_s *lcd = lv_display_get_driver_data(disp);
  int i;

  if (lcd == NULL)
    {
      return;
    }

  if (lcd->async_scheduled)
    {
      lv_async_call_cancel(sf32lb52_async_submit_cb, lcd);
      lcd->async_scheduled = false;
    }

  sf32lb52_flush_wait_cb(disp);
  if (lcd->direct_mode)
    {
      bool ready;

      do
        {
          ready = false;
          for (i = 0; i < SF32LB52_LVGL_SCANOUT_COUNT; i++)
            {
              ready = ready || lcd->scanout[i].ready;
            }

          if (!lcd->pending && ready)
            {
              (void)sf32lb52_scanout_submit_ready(lcd);
            }

          if (lcd->pending)
            {
              (void)sf32lb52_scanout_wait_pending(lcd);
            }
        }
      while (lcd->pending || ready);
    }
#if SF32LB52_LVGL_USE_SUBMIT_WORKER
  if (lcd->worker_pid >= 0)
    {
      lcd->worker_stop = true;
      sem_post(&lcd->submit_req);
      while (lcd->worker_running)
        {
          usleep(1000);
        }
    }
#endif

  lv_display_set_driver_data(disp, NULL);
  lv_display_set_flush_cb(disp, NULL);
  lv_display_set_flush_wait_cb(disp, NULL);
  disp->buf_1 = NULL;
  disp->buf_2 = NULL;

  if (lcd->fd >= 0)
    {
      close(lcd->fd);
    }

  sem_destroy(&lcd->submit_req);
  sem_destroy(&lcd->submit_done);
  g_submit_worker_lcd = NULL;
  if (g_display_lcd == lcd)
    {
      g_display_lcd = NULL;
    }

  lv_free(lcd->shadow);
  lv_free(lcd->direct_buf1);
  lv_free(lcd->direct_buf2);
  for (i = 0; i < SF32LB52_LVGL_SCANOUT_COUNT; i++)
    {
      lv_free(lcd->scanout[i].data);
    }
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

  sem_init(&lcd->submit_req, 0, 0);
  sem_init(&lcd->submit_done, 0, 0);
  lcd->worker_pid = -1;
  lcd->scanout_flushing_idx = -1;
  lcd->copy.scanout_slot = -1;

  disp = lv_display_create(vinfo.xres, vinfo.yres);
  if (disp == NULL)
    {
      sem_destroy(&lcd->submit_req);
      sem_destroy(&lcd->submit_done);
      lv_free(lcd);
      close(fd);
      return NULL;
    }

  lcd->fd = fd;
  pixel_size = lv_color_format_get_size(lv_display_get_color_format(disp));
  lcd->shadow_stride = vinfo.xres * pixel_size;
  lcd->shadow_size = lcd->shadow_stride * vinfo.yres;
#if SF32LB52_LVGL_USE_DIRECT_FB
  lcd->direct_buf1 = lv_malloc_zeroed(lcd->shadow_size);
  lcd->direct_buf2 = lv_malloc_zeroed(lcd->shadow_size);
  lcd->direct_mode = lcd->direct_buf1 != NULL && lcd->direct_buf2 != NULL;
#if SF32LB52_LVGL_USE_SCANOUT_MANAGER
  if (lcd->direct_mode)
    {
      int i;

      lcd->scanout_mode = true;
      for (i = 0; i < SF32LB52_LVGL_SCANOUT_COUNT; i++)
        {
          lcd->scanout[i].data = lv_malloc_zeroed(lcd->shadow_size);
          if (lcd->scanout[i].data == NULL)
            {
              lcd->scanout_mode = false;
              break;
            }
        }

      if (!lcd->scanout_mode)
        {
          for (i = 0; i < SF32LB52_LVGL_SCANOUT_COUNT; i++)
            {
              lv_free(lcd->scanout[i].data);
              lcd->scanout[i].data = NULL;
            }

          LV_LOG_WARN("SiFli scanout framebuffers unavailable; using direct path");
        }
    }
#endif

  if (!lcd->direct_mode)
    {
      int i;

      for (i = 0; i < SF32LB52_LVGL_SCANOUT_COUNT; i++)
        {
          lv_free(lcd->scanout[i].data);
          lcd->scanout[i].data = NULL;
        }

      lv_free(lcd->direct_buf1);
      lv_free(lcd->direct_buf2);
      lcd->direct_buf1 = NULL;
      lcd->direct_buf2 = NULL;
      LV_LOG_WARN("SiFli direct framebuffers unavailable; using shadow path");
    }
#endif

  if (!lcd->direct_mode)
    {
      lcd->shadow = lv_malloc_zeroed(lcd->shadow_size);
    }

  if (!lcd->direct_mode && lcd->shadow == NULL)
    {
      lv_display_delete(disp);
      sem_destroy(&lcd->submit_req);
      sem_destroy(&lcd->submit_done);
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

#if SF32LB52_LVGL_USE_SUBMIT_WORKER
  g_submit_worker_lcd = lcd;
  lcd->worker_pid = task_create("lcd_submit",
                                SCHED_PRIORITY_DEFAULT,
                                SF32LB52_LVGL_SUBMIT_WORKER_STACK,
                                sf32lb52_submit_worker,
                                NULL);
  if (lcd->worker_pid < 0)
    {
      LV_LOG_ERROR("cannot create SiFli LCD submit worker: %d", errno);
      g_submit_worker_lcd = NULL;
      lv_display_delete(disp);
      sem_destroy(&lcd->submit_req);
      sem_destroy(&lcd->submit_done);
      lv_free(lcd->shadow);
      lv_free(lcd);
      close(fd);
      return NULL;
    }
#endif

  if (lcd->direct_mode)
    {
      int i;

      if (lcd->scanout_mode)
        {
          for (i = 0; i < SF32LB52_LVGL_SCANOUT_COUNT; i++)
            {
              lcd->scanout[i].stale_area.x1 = 0;
              lcd->scanout[i].stale_area.y1 = 0;
              lcd->scanout[i].stale_area.x2 = vinfo.xres - 1;
              lcd->scanout[i].stale_area.y2 = vinfo.yres - 1;
              lcd->scanout[i].stale_valid = true;
            }
        }

      lv_display_set_buffers(disp, lcd->direct_buf1, lcd->direct_buf2,
                             lcd->shadow_size, LV_DISPLAY_RENDER_MODE_DIRECT);
    }
  else
    {
      lv_display_set_buffers(disp, g_draw_buf1, g_draw_buf2,
                             sizeof(g_draw_buf1),
                             LV_DISPLAY_RENDER_MODE_PARTIAL);
    }
  lv_display_set_driver_data(disp, lcd);
  lv_display_set_flush_cb(disp, sf32lb52_flush_cb);
  lv_display_set_flush_wait_cb(disp, sf32lb52_flush_wait_cb);
  lv_display_add_event_cb(disp, sf32lb52_rounder_cb,
                          LV_EVENT_INVALIDATE_AREA, lcd);
  lv_display_add_event_cb(disp, sf32lb52_display_delete_cb,
                          LV_EVENT_DELETE, NULL);

  LV_LOG_USER("SiFli LCD mode=%s draw=%p/%p size=%u shadow=%p size=%u",
              lcd->scanout_mode ? "scanout" :
              (lcd->direct_mode ? "direct" : "partial"),
              lcd->direct_mode ? lcd->direct_buf1 : g_draw_buf1,
              lcd->direct_mode ? lcd->direct_buf2 : g_draw_buf2,
              (unsigned int)(lcd->direct_mode ? lcd->shadow_size :
                             sizeof(g_draw_buf1)), lcd->shadow,
              (unsigned int)lcd->shadow_size);
  g_display_lcd = lcd;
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
