/* SPDX-License-Identifier: Apache-2.0 */
/* QuickApp draws into the EPD driver's portrait Y8 canvas. Only an explicit
 * epdinput refresh command runs a waveform, outside the UI and audio loops.
 */

#include <nuttx/config.h>
#include <nuttx/compiler.h>
#include <nuttx/input/touchscreen.h>
#include <nuttx/video/fb.h>
#include <arch/board/sf57_input.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <string.h>
#include <unistd.h>
#include <lvgl/lvgl.h>
#include <uv.h>

#define PANEL_W 684
#define PANEL_H 1216
#define SCALE(x) (((x) * SF57_QA_SCALE_NUM + SF57_QA_SCALE_DEN - 1) / \
                  SF57_QA_SCALE_DEN)

_Static_assert(2 * SF57_QA_OFFSET_X + SCALE(SF57_QA_WIDTH) == PANEL_W &&
               2 * SF57_QA_OFFSET_Y + SCALE(SF57_QA_HEIGHT) == PANEL_H,
               "QuickApp viewport must be centered on the EPD");
_Static_assert(sizeof(uv_loop_t) == 504 && sizeof(uv_async_t) == 68,
               "Check QuickApp libuv backend and version");
_Static_assert(sizeof(pthread_mutex_t) == 28 && sizeof(pthread_cond_t) == 24 &&
               sizeof(sem_t) == 16 && sizeof(off_t) == 8,
               "Check QuickApp pthread, semaphore and file ABI");

static uint16_t g_draw[SF57_QA_WIDTH * 16] aligned_data(32);
static uint8_t *g_canvas;
static size_t g_stride;
static atomic_bool g_ready;
static lv_indev_t *g_touch;
static bool g_pressed;
static bool g_pending;
static struct touch_sample_s g_sample;

bool sf57_qa_canvas_ready(void)
{
  return atomic_load(&g_ready);
}

static void map_canvas(const char *path)
{
  struct fb_videoinfo_s info;
  struct fb_planeinfo_s plane = {0};
  int fd = open(path, O_RDWR);

  atomic_store(&g_ready, false);
  g_canvas = NULL;
  if (fd < 0)
    {
      return;
    }

  /* SF57 uses FLAT mode. sf57_epd_initialize owns this allocation for
   * the life of the board, independently of the file descriptor.
   */

  if (ioctl(fd, FBIOGET_VIDEOINFO, (unsigned long)&info) == 0 &&
      ioctl(fd, FBIOGET_PLANEINFO, (unsigned long)&plane) == 0 &&
      info.fmt == FB_FMT_Y8 && info.xres == PANEL_W && info.yres == PANEL_H &&
      plane.fbmem && plane.bpp == 8 && plane.stride >= PANEL_W &&
      plane.stride <= plane.fblen / PANEL_H)
    {
      g_stride = plane.stride;
      memset(plane.fbmem, 255, g_stride * PANEL_H);
      g_canvas = (uint8_t *)plane.fbmem + SF57_QA_OFFSET_Y * g_stride +
                 SF57_QA_OFFSET_X;
    }

  close(fd);
}

static uint8_t luma(uint16_t pixel)
{
  unsigned int r = pixel >> 11;
  unsigned int g = (pixel >> 5) & 63;
  unsigned int b = pixel & 31;

  r = (r << 3) | (r >> 2);
  g = (g << 2) | (g >> 4);
  b = (b << 3) | (b >> 2);
  return (77 * r + 150 * g + 29 * b) >> 8;
}

static void flush(lv_display_t *disp, const lv_area_t *area, uint8_t *pixels)
{
  if (g_canvas && area->x1 >= 0 && area->y1 >= 0 &&
      area->x2 < SF57_QA_WIDTH && area->y2 < SF57_QA_HEIGHT)
    {
      size_t stride = lv_display_get_buf_active(disp)->header.stride;
      int left = SCALE(area->x1);
      int width = SCALE(area->x2 + 1) - left;

      /* Scale absolute, half-open pixel intervals so neighboring dirty
       * rectangles meet exactly, even if split across multiple flushes.
       */

      atomic_store(&g_ready, false);
      for (int y = area->y1; y <= area->y2; y++, pixels += stride)
        {
          const uint16_t *src = (const uint16_t *)pixels;
          int first = SCALE(y);
          uint8_t *row = g_canvas + first * g_stride;
          int pos = left;

          for (int x = area->x1; x <= area->x2; x++)
            {
              uint8_t gray = luma(*src++);
              int end = SCALE(x + 1);
              while (pos < end) row[pos++] = gray;
            }

          for (int i = first + 1; i < SCALE(y + 1); i++)
            {
              memcpy(g_canvas + i * g_stride + left, row + left, width);
            }
        }

      if (lv_display_flush_is_last(disp)) atomic_store(&g_ready, true);
    }

  lv_display_flush_ready(disp);
}

static void touch_read(lv_indev_t *dev, lv_indev_data_t *data)
{
  /* The stock reader clips to the logical resolution before returning.
   * Use the same fd as lv_nuttx_libuv.c and scale the single contact first.
   * LVGL supplies the last known coordinates for release events.
   */

  int fd = *(int *)lv_indev_get_driver_data(dev);
  if (g_pending || read(fd, &g_sample, sizeof(g_sample)) == sizeof(g_sample))
    {
      unsigned int flags = g_sample.npoints ? g_sample.point[0].flags : 0;
      int x = g_sample.point[0].x - SF57_QA_OFFSET_X;
      int y = g_sample.point[0].y - SF57_QA_OFFSET_Y;
      bool inside = x >= 0 && x < SCALE(SF57_QA_WIDTH) &&
                    y >= 0 && y < SCALE(SF57_QA_HEIGHT);

      if (flags & TOUCH_UP)
        {
          g_pressed = false;
        }
      else if (flags & (TOUCH_DOWN | TOUCH_MOVE))
        {
          if (flags & TOUCH_DOWN) g_pressed = inside;
          if (g_pressed && !inside)
            {
              lv_indev_wait_release(dev);
              g_pressed = false;
            }

          if (g_pressed)
            {
              data->point.x = x * SF57_QA_SCALE_DEN / SF57_QA_SCALE_NUM;
              data->point.y = y * SF57_QA_SCALE_DEN / SF57_QA_SCALE_NUM;
            }
        }

      /* The touchscreen upper half permits one poll waiter per fd. Use
       * nonblocking lookahead to drain queued events without a second poll.
       */

      g_pending = read(fd, &g_sample, sizeof(g_sample)) == sizeof(g_sample);
      data->continue_reading = g_pending;
    }

  data->state = g_pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

void lv_nuttx_init_custom(const lv_nuttx_dsc_t *dsc, lv_nuttx_result_t *result)
{
  lv_display_t *disp = lv_display_create(SF57_QA_WIDTH, SF57_QA_HEIGHT);
  if (!disp) return;

  map_canvas(dsc && dsc->fb_path ? dsc->fb_path : "/dev/fb0");
  if (!g_canvas) LV_LOG_WARN("EPD canvas unavailable, running headless");

  lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
  lv_display_set_buffers(disp, g_draw, NULL, sizeof(g_draw),
                         LV_DISPLAY_RENDER_MODE_PARTIAL);
  lv_display_set_flush_cb(disp, flush);
  g_pressed = false;
  g_pending = false;
  g_touch = dsc && dsc->input_path ?
            lv_nuttx_touchscreen_create(dsc->input_path) : NULL;
  if (g_touch) lv_indev_set_read_cb(g_touch, touch_read);
  if (result)
    {
      result->disp = disp;
      result->indev = g_touch;
    }
}

void *__wrap_lv_nuttx_uv_init(lv_nuttx_uv_t *info)
{
  if (!info) return NULL;
  lv_nuttx_uv_t epd = *info;
  epd.indev = g_touch;
  return lv_nuttx_uv_init_partial(&epd, LV_NUTTX_UV_INIT_TIMER |
                                (g_touch ? LV_NUTTX_UV_INIT_INPUT : 0));
}

void lv_nuttx_deinit_custom(lv_nuttx_result_t *result)
{
  atomic_store(&g_ready, false);
  g_canvas = NULL;
  if (g_touch) lv_indev_delete(g_touch);
  g_touch = NULL;
  if (result)
    {
      if (result->disp) lv_display_delete(result->disp);
      result->disp = NULL;
      result->indev = NULL;
    }
}
