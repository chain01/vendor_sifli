/* SPDX-License-Identifier: Apache-2.0 */
/* Demo-only probe. LVGL events belong to the JS/UI task. The LCD worker
 * updates the separate blit counters after the blocking LCDC driver exits.
 */
#include <nuttx/config.h>
#include <nuttx/lcd/lcd_dev.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <arch/chip/epic.h>
#include <arch/board/sf57_layout.h>
#include <lvgl/lvgl.h>
#include <stdio.h>
#include <time.h>

struct transfers_s
{
  uint64_t last;
  uint32_t blocks;
  uint32_t pixels;
  uint32_t busy;
  uint32_t errors;
  uint32_t direct;
};

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static struct transfers_s g_tx;
static lv_display_t *g_display;
static uint64_t g_render_start;
static uint32_t g_render_us;
static uint32_t g_renders;

uint64_t sf57_bench_us(void)
{
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000u + ts.tv_nsec / 1000u;
}

/* Hash the fixed widget area of the RGB565 shadow after settling. This
 * excludes the header and status text. Never put these reads in a timed
 * section. Negative values mean there was no trustworthy observation.
 */
int64_t sf57_bench_fingerprint(void)
{
  uint16_t row[320];
  struct lcddev_run_s run = {0, 35, (uint8_t *)row, 320};
  uint32_t hash = 2166136261u;
  int fd = open("/dev/lcd0", O_RDONLY | O_CLOEXEC);
  if (fd < 0) return -1;
  for (run.row = 194; run.row < 344; ++run.row)
    {
      if (ioctl(fd, LCDDEVIO_GETRUN, (unsigned long)&run) < 0)
        {
          close(fd);
          return -1;
        }

      for (unsigned int i = 0; i < 320; i++)
        hash = (hash ^ row[i]) * 16777619u;
    }

  close(fd);
  return hash;
}

int __real_sf57_lcdc_blit(uint32_t cmd, const uint16_t *src, unsigned int w,
                          unsigned int h, unsigned int stride);

int __wrap_sf57_lcdc_blit(uint32_t cmd, const uint16_t *src, unsigned int w,
                          unsigned int h, unsigned int stride)
{
  uint64_t start = sf57_bench_us();
  int ret = __real_sf57_lcdc_blit(cmd, src, w, h, stride);
  uint64_t end = sf57_bench_us();
  pthread_mutex_lock(&g_lock);
  if (ret == 0)
    {
      g_tx.last = end;
      g_tx.busy += (uint32_t)(end - start);
      g_tx.blocks++;
      g_tx.pixels += w * h;
      if ((uintptr_t)src - SF57_SRAM_BASE < SF57_SRAM_SIZE) g_tx.direct++;
    }
  else
    {
      g_tx.errors++;
    }

  pthread_mutex_unlock(&g_lock);
  return ret;
}

static void display_event(lv_event_t *event)
{
  switch (lv_event_get_code(event))
    {
      case LV_EVENT_RENDER_START:
        g_render_start = sf57_bench_us();
        break;
      case LV_EVENT_RENDER_READY:
        g_render_us += (uint32_t)(sf57_bench_us() - g_render_start);
        g_renders++;
        break;
      case LV_EVENT_DELETE:
        g_display = NULL;
        break;
      default:
        break;
    }
}

/* Called only by the QuickApp thread. Read cumulative counters, never
 * reset global GPU diagnostics. JS computes unsigned deltas per sample.
 */
int sf57_bench_snapshot(char *out, size_t size)
{
  struct sf57_epic_stats_s gpu;
  if (!g_display)
    {
      g_display = lv_display_get_default();
      if (!g_display) return -1;
      lv_display_add_event_cb(g_display, display_event, LV_EVENT_ALL, NULL);
    }

  sf57_epic_getstats(&gpu);
  pthread_mutex_lock(&g_lock);
  struct transfers_s tx = g_tx;
  pthread_mutex_unlock(&g_lock);
  return snprintf(out, size, "%llu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu",
                  (unsigned long long)tx.last, tx.blocks, tx.pixels, tx.busy,
                  g_renders, g_render_us, gpu.direct + gpu.staged, gpu.faults,
                  tx.errors, tx.direct);
}
