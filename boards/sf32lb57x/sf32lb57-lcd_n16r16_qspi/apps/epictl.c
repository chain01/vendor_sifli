/* SPDX-License-Identifier: Apache-2.0 */

#include <nuttx/config.h>
#include <arch/chip/epic.h>
#include <nuttx/mutex.h>
#include <lvgl/lvgl.h>
#include <lvgl/src/draw/sw/blend/lv_draw_sw_blend.h>
#include <lvgl/src/draw/sw/blend/lv_draw_sw_blend_to_rgb565.h>
#include <errno.h>
#if defined(CONFIG_SF57_BOARD_DISPLAY) && defined(CONFIG_LCD_DEV)
#  include <fcntl.h>
#  include <unistd.h>
#  include <sys/ioctl.h>
#  include <nuttx/lcd/lcd_dev.h>
#  include "co5300.h"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Diagnostics share this uncached on-chip buffer. The second pixel test
 * uses an oversized normal-heap allocation to exercise write-back PSRAM.
 */

#define WIDTH  65
#define HEIGHT 33
#define STRIDE 72

static uint16_t g_local[STRIDE * (HEIGHT + 2)] aligned_data(32);
static mutex_t g_diag_lock = NXMUTEX_INITIALIZER;

static const char *const modes[] = {"sw", "fill", "all"};
static const char *const names[] = {"fill", "rgb565", "rgb888", "xrgb", "argb", "a8", "565+a8", "a8565"};

static void status(void)
{
  struct sf57_epic_stats_s s;
  sf57_epic_getstats(&s);
  printf("EPIC mode=%s direct=%lu staged=%lu irqs=%lu faults=%lu\n",
         modes[s.mode], (unsigned long)s.direct, (unsigned long)s.staged,
         (unsigned long)s.irqs, (unsigned long)s.faults);
  for (int op = 0; op < SF57_EPIC_NOPS; op++)
    {
      printf("  %-6s jobs=%lu pixels=%lu\n", names[op],
             (unsigned long)s.jobs[op], (unsigned long)s.pixels[op]);
    }
  printf("  xform  jobs=%lu pixels=%lu\n",
         (unsigned long)s.transforms, (unsigned long)s.transform_pixels);
}

/* Compare a padded subrectangle, all surrounding pixels and row padding.
 * One-pixel LVGL reference calls take the stock C fallback even when the
 * acceleration hooks are enabled.
 */

static uint8_t expand(unsigned int channel, unsigned int max)
{
  return (channel * 255 + max / 2) / max;
}

/* Independent 8-bit straight-alpha source-over, quantized to RGB565 after
 * compositing. LVGL's RGB565 C path quantizes the inputs before blending.
 */

static uint16_t reference565(const struct sf57_epic_blit_s *j, int x, int y,
                             uint16_t bg)
{
  const uint8_t *s = (const uint8_t *)j->src + y * j->src_stride;
  unsigned int alpha = j->opacity;
  unsigned int r = (j->rgb >> 16) & 255;
  unsigned int g = (j->rgb >> 8) & 255;
  unsigned int b = j->rgb & 255;
  if (j->op == SF57_EPIC_RGB565 || j->op == SF57_EPIC_RGB565_MASK ||
      j->op == SF57_EPIC_ARGB8565)
    {
      uint16_t p;
      if (j->op == SF57_EPIC_ARGB8565)
        {
          p = (uint16_t)s[3 * x] | ((uint16_t)s[3 * x + 1] << 8);
          alpha = (s[3 * x + 2] * alpha + 127) / 255;
        }
      else
        {
          memcpy(&p, s + 2 * x, sizeof(p));
          if (j->op == SF57_EPIC_RGB565_MASK)
            {
              alpha = (j->mask[y * j->mask_stride + x] * alpha + 127) / 255;
            }
        }
      r = expand(p >> 11, 31);
      g = expand(p >> 5 & 63, 63);
      b = expand(p & 31, 31);
    }
  else if (j->op == SF57_EPIC_A8)
    {
      alpha = (s[x] * alpha + 127) / 255;
    }
  else if (j->op != SF57_EPIC_SOLID)
    {
      s += x * (j->op == SF57_EPIC_RGB888 ? 3 : 4);
      r = s[2];
      g = s[1];
      b = s[0];
      if (j->op == SF57_EPIC_ARGB8888)
        {
          alpha = (s[3] * alpha + 127) / 255;
        }
    }

  unsigned int inv = 255 - alpha;
  r = (r * alpha + expand(bg >> 11, 31) * inv + 127) / 255;
  g = (g * alpha + expand(bg >> 5 & 63, 63) * inv + 127) / 255;
  b = (b * alpha + expand(bg & 31, 31) * inv + 127) / 255;
  return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3);
}

static int compare(uint16_t *buf, uint16_t *ref, uint8_t *source,
                   enum sf57_epic_op_e op, uint8_t opacity)
{
  static const lv_color_format_t formats[] =
    {LV_COLOR_FORMAT_UNKNOWN, LV_COLOR_FORMAT_RGB565, LV_COLOR_FORMAT_RGB888,
     LV_COLOR_FORMAT_XRGB8888, LV_COLOR_FORMAT_ARGB8888, LV_COLOR_FORMAT_A8,
     LV_COLOR_FORMAT_RGB565, LV_COLOR_FORMAT_RGB565};
  static const int bpp[] = {0, 2, 3, 4, 4, 1, 2, 3};
  struct sf57_epic_blit_s job =
    {
      .dst = buf + STRIDE + 3, .src = source, .op = op, .rgb = 0x479bdf,
      .mask = source + 2 * STRIDE * HEIGHT, .mask_stride = STRIDE,
      .width = WIDTH, .height = HEIGHT, .dst_stride = STRIDE * 2,
      .src_stride = STRIDE * bpp[op], .opacity = opacity
    };

  for (int i = 0; i < STRIDE * (HEIGHT + 2); i++)
    {
      buf[i] = ref[i] = 0x5aa5u ^ (i * 97u);
    }

  for (int y = 0; y < HEIGHT; y++)
    {
      for (int x = 0; x < WIDTH; x++)
        {
          uint16_t *pixel = ref + (y + 1) * STRIDE + x + 3;
          if (op == SF57_EPIC_SOLID || op == SF57_EPIC_A8)
            {
              _lv_draw_sw_blend_fill_dsc_t d =
                {
                  .dest_buf = pixel, .dest_w = 1, .dest_h = 1,
                  .dest_stride = 2, .opa = opacity,
                  .color = lv_color_hex(job.rgb), .mask_stride = 1,
                  .mask_buf = op == SF57_EPIC_A8 ? source + y * STRIDE + x : NULL
                };

              lv_draw_sw_blend_color_to_rgb565(&d);
            }
          else
            {
              _lv_draw_sw_blend_image_dsc_t d =
                {
                  .dest_buf = pixel, .dest_w = 1, .dest_h = 1,
                  .dest_stride = 2, .src_color_format = formats[op],
                  .src_buf = source + y * job.src_stride + x * bpp[op],
                  .src_stride = bpp[op], .opa = opacity, .mask_stride = 1,
                  .mask_buf = op == SF57_EPIC_RGB565_MASK ? job.mask + y * STRIDE + x :
                              op == SF57_EPIC_ARGB8565 ? source + y * job.src_stride + x * 3 + 2 : NULL,
                  .blend_mode = LV_BLEND_MODE_NORMAL
                };

              lv_draw_sw_blend_image_to_rgb565(&d);
            }
        }
    }

  int ret = sf57_epic_blit(&job);
  if (ret < 0)
    {
      printf("%s opa=%u submit=%d\n", names[op], opacity, ret);
      return ret;
    }

  int maxr = 0;
  int maxg = 0;
  int maxb = 0;
  int guards = 0;
  int ideal_max = 0;
  for (int i = 0; i < STRIDE * (HEIGHT + 2); i++)
    {
      int x = i % STRIDE - 3;
      int y = i / STRIDE - 1;
      if (x < 0 || x >= WIDTH || y < 0 || y >= HEIGHT)
        {
          guards += ref[i] != buf[i];
          continue;
        }

      uint16_t ideal = reference565(&job, x, y, (uint16_t)(0x5aa5u ^ (i * 97u)));
      int dr = abs((buf[i] >> 11) - (ideal >> 11));
      int dg = abs((buf[i] >> 5 & 63) - (ideal >> 5 & 63));
      int db = abs((buf[i] & 31) - (ideal & 31));
      if (dr > ideal_max) ideal_max = dr;
      if (dg > ideal_max) ideal_max = dg;
      if (db > ideal_max) ideal_max = db;

      int r = abs((buf[i] >> 11) - (ref[i] >> 11));
      int g = abs((buf[i] >> 5 & 63) - (ref[i] >> 5 & 63));
      int b = abs((buf[i] & 31) - (ref[i] & 31));
      if (r > maxr) maxr = r;
      if (g > maxg) maxg = g;
      if (b > maxb) maxb = b;
    }

  printf("%s opa=%u lvgl_diff=%d,%d,%d ideal_diff=%d guard_errors=%d\n",
         names[op], opacity, maxr, maxg, maxb, ideal_max, guards);
  bool blended = opacity != 255 || op == SF57_EPIC_ARGB8888 ||
                 op == SF57_EPIC_A8 || op == SF57_EPIC_RGB565_MASK ||
                 op == SF57_EPIC_ARGB8565;
  int lvgl_limit = blended ? 2 : 0;
  return guards || ideal_max > (blended ? 1 : 0) ||
         maxr > lvgl_limit || maxg > lvgl_limit || maxb > lvgl_limit ? -EIO : 0;
}

/* Exercise packed DMA with shared leading/trailing cache lines, including
 * all sixteen halfword offsets, and read the neighboring sentinels back.
 */

static int packed_fill_test(uint16_t *buf)
{
  const unsigned int count = WIDTH * HEIGHT;
  unsigned int errors = 0;
  for (unsigned int off = 0; off < 16; off++)
    {
      for (unsigned int i = 0; i < count + 32; i++)
        {
          buf[i] = (uint16_t)(0x7293 ^ i);
        }

      const struct sf57_epic_blit_s j =
        {
          .dst = buf + off, .width = WIDTH, .height = HEIGHT,
          .dst_stride = WIDTH * 2, .rgb = 0x00c864,
          .op = SF57_EPIC_SOLID, .opacity = 255
        };

      if (sf57_epic_blit(&j) < 0)
        {
          return 1;
        }

      for (unsigned int i = 0; i < count + 32; i++)
        {
          uint16_t expected = i >= off && i < off + count ? 0x064c :
                              (uint16_t)(0x7293 ^ i);
          errors += buf[i] != expected;
        }
    }

  printf("packed RGB565 fill 16 offsets errors=%u\n", errors);
  return errors != 0;
}

static int flash_copy_test(void)
{
  /* Nonuniform leading/trailing pixels catch a wrong system-bus alias
   * and a constant-source copy. This const array lives in linked NOR.
   */

  static const uint16_t pattern[512] =
    {
      [0] = 0xf800, [1] = 0x07e0, [2] = 0x001f, [219] = 0xaa55,
      [257] = 0x5831, [510] = 0x9876, [511] = 0xffff
    };
  const struct sf57_epic_blit_s j =
    {
      .dst = g_local, .src = pattern, .width = 64, .height = 8,
      .dst_stride = 128, .src_stride = 128, .op = SF57_EPIC_RGB565,
      .opacity = 255
    };

  memset(g_local, 0x77, sizeof(pattern));
  int ret = sf57_epic_blit(&j);
  bool ok = ret == 0 && memcmp(g_local, pattern, sizeof(pattern)) == 0;
  printf("NOR to SRAM src=%p dst=%p exact=%u ret=%d\n",
         pattern, g_local, ok, ret);
  return !ok;
}

static int check(void)
{
  size_t n = STRIDE * (HEIGHT + 2);
  uint16_t *buf = g_local;
  uint16_t *ref = malloc(n * 2);
  uint8_t *source = memalign(32, n * 4);
  int errors = 0;

  if (!ref || !source)
    {
      errors = 1;
    }
  else
    {
      uint32_t v = 47873;
      for (size_t i = 0; i < n * 4; i++)
        {
          v = v * 1664525u + 1013904223u;
          source[i] = v >> 24;
        }

      errors += flash_copy_test();

      /* A request larger than on-chip SRAM forces the second pair into
       * write-back PSRAM. Keep the ordinary heap case for the first pass.
       */

      uint8_t *external = memalign(32, 512 * 1024);
      if (!external)
        {
          errors++;
        }

      for (int pass = 0; pass < (external ? 2 : 1); pass++)
        {
          uint16_t *dst = pass ? (uint16_t *)external : buf;
          uint8_t *src = pass ? external + 2 * n : source;
          if (pass)
            {
              memcpy(src, source, n * 4);
            }

          printf("EPIC check dst=%p src=%p\n", dst, src);
          errors += packed_fill_test(dst);
          for (int op = 0; op < SF57_EPIC_NOPS; op++)
            {
              errors += compare(dst, ref, src, op, 255) != 0;
              errors += compare(dst, ref, src, op, 137) != 0;
            }
        }

      free(external);
    }

  free(source);
  free(ref);
  /* Hardware VL rotation & scaling sanity + clip-guard check in SRAM. */
  {
    static const int angles[] = {0, 375, 900, 1800, 2700, 3150};
    static const int scales[] = {128, 256, 384};
    uint32_t *rsrc = memalign(32, 32 * 32 * 4);
    if (!rsrc)
      {
        errors++;
      }
    else
      {
        for (int y = 0; y < 32; y++)
          {
            for (int x = 0; x < 32; x++)
              {
                rsrc[y * 32 + x] = 0xc0000000u | ((uint32_t)(x * 8) << 16) |
                                   ((uint32_t)(y * 8) << 8) | 0x40u;
              }
          }
        sf57_epic_setmode(SF57_EPIC_FULL);
        int xform_err = 0;
        for (unsigned int ai = 0; ai < sizeof(angles) / sizeof(angles[0]); ai++)
          {
            for (unsigned int si = 0; si < sizeof(scales) / sizeof(scales[0]); si++)
              {
                memset(g_local, 0x5a, STRIDE * (HEIGHT + 2) * 2);
                struct sf57_epic_transform_s xf =
                  {
                    .dst = g_local, .dst_stride = STRIDE * 2,
                    .dst_x = 0, .dst_y = 0, .dst_w = 64, .dst_h = 32,
                    .clip_x1 = 4, .clip_y1 = 2, .clip_x2 = 59, .clip_y2 = 29,
                    .src = rsrc, .src_stride = 32 * 4,
                    .src_x = 16, .src_y = 0, .src_w = 32, .src_h = 32,
                    .pivot_x = 16, .pivot_y = 16,
                    .angle = angles[ai], .scale_x = scales[si],
                    .scale_y = scales[si], .op = SF57_EPIC_ARGB8888,
                    .opacity = 255
                  };
                int r = sf57_epic_transform(&xf);
                int changed = 0;
                int guard = 0;
                for (int y = 0; y < 32; y++)
                  {
                    for (int x = 0; x < 64; x++)
                      {
                        uint16_t v = g_local[y * STRIDE + x];
                        if (x >= 4 && x <= 59 && y >= 2 && y <= 29)
                          {
                            if (v != 0x5a5au) changed++;
                          }
                        else if (v != 0x5a5au)
                          {
                            guard++;
                          }
                      }
                  }
                if (r != 0 || changed == 0 || guard != 0)
                  {
                    printf("VL xform angle=%d scale=%d ret=%d changed=%d guard=%d\n",
                           angles[ai], scales[si], r, changed, guard);
                    xform_err++;
                  }
              }
          }
        printf("VL transform 18 cases errors=%d\n", xform_err);
        errors += xform_err;
        free(rsrc);
      }
  }
  printf("EPIC check errors=%d\n", errors);
  return errors ? EXIT_FAILURE : EXIT_SUCCESS;
}

/* DWT is enabled by the board clock driver. Measure the same LVGL blend
 * entry points in both modes with a padded source and packed destination.
 */

static int speed(void)
{
  static const unsigned int widths[] = {16, 32, 64};
  static const unsigned int heights[] = {8, 16, 32};
  static const lv_color_format_t cf[] =
    {LV_COLOR_FORMAT_UNKNOWN, LV_COLOR_FORMAT_RGB565, LV_COLOR_FORMAT_RGB888,
     LV_COLOR_FORMAT_XRGB8888, LV_COLOR_FORMAT_ARGB8888, LV_COLOR_FORMAT_A8,
     LV_COLOR_FORMAT_RGB565, LV_COLOR_FORMAT_RGB565};
  static const uint8_t bytes[] = {0, 2, 3, 4, 4, 1, 2, 3};
  struct sf57_epic_stats_s saved;
  sf57_epic_getstats(&saved);
  uint8_t *src = memalign(32, 64 * 32 * 4);
  uint16_t *dst = g_local;
  if (!src)
    {
      return EXIT_FAILURE;
    }

  for (unsigned int i = 0; i < 64 * 32 * 4; i++)
    {
      src[i] = (uint8_t)(i * 29u + (i >> 5));
    }

  memset(dst, 0x56, 64 * 32 * 2);
  printf("LVGL blend cycles/pixel x100 dst=%p src=%p\n", dst, src);
  for (unsigned int n = 0; n < sizeof(widths) / sizeof(widths[0]); n++)
    {
      int w = widths[n];
      int h = heights[n];
      for (int op = 0; op <= SF57_EPIC_RGB565_MASK; op++)
        {
          unsigned long sample[2];
          for (int hw = 0; hw < 2; hw++)
            {
              sf57_epic_setmode(hw ? SF57_EPIC_FULL : SF57_EPIC_SW);
              _lv_draw_sw_blend_fill_dsc_t f =
                {
                  .dest_buf = dst, .dest_w = w, .dest_h = h,
                  .dest_stride = w * 2, .opa = 255, .color = lv_color_hex(0xa37952),
                  .mask_buf = op == SF57_EPIC_A8 ? src : NULL, .mask_stride = w
                };

              _lv_draw_sw_blend_image_dsc_t d =
                {
                  .dest_buf = dst, .dest_w = w, .dest_h = h, .dest_stride = w * 2,
                  .src_buf = src, .src_stride = w * bytes[op],
                  .src_color_format = cf[op], .opa = 255, .mask_stride = w,
                  .mask_buf = op == SF57_EPIC_RGB565_MASK ? src + w * h * 2 : NULL,
                  .blend_mode = LV_BLEND_MODE_NORMAL
                };

              volatile const uint32_t *cycles = (volatile const uint32_t *)0xe0001004u;
              uint32_t best = UINT32_MAX;
              for (int trial = 0; trial < 4; trial++)
                {
                  uint32_t start = *cycles;
                  const struct sf57_epic_blit_s ejob =
                    {
                      .dst = dst,
                      .src = op == SF57_EPIC_SOLID ? NULL : src,
                      .mask = op == SF57_EPIC_RGB565_MASK ? src + w * h * 2 : NULL,
                      .mask_stride = w, .width = w, .height = h,
                      .dst_stride = w * 2, .src_stride = w * bytes[op],
                      .rgb = 0xa37952u, .op = (enum sf57_epic_op_e)op,
                      .opacity = 255, .inplace_pad_ok = true
                    };
                  for (int k = 0; k < 8; k++)
                    {
                      if (hw)
                        {
                          sf57_epic_blit(&ejob);
                        }
                      else if (op == SF57_EPIC_SOLID || op == SF57_EPIC_A8)
                        {
                          lv_draw_sw_blend_color_to_rgb565(&f);
                        }
                      else
                        {
                          lv_draw_sw_blend_image_to_rgb565(&d);
                        }
                    }

                  uint32_t elapsed = *cycles - start;
                  if (elapsed < best) best = elapsed;
                }

              sample[hw] = (uint64_t)100 * best / (8 * w * h);
            }

          printf("%s px=%d sw=%lu selected=%lu\n", names[op], w * h,
                 sample[0], sample[1]);
        }
    }

  sf57_epic_setmode(saved.mode);
  free(src);
  return 0;
}

#if defined(CONFIG_SF57_BOARD_DISPLAY) && defined(CONFIG_LCD_DEV)
/* Compare the panel's independent RAMRD response after LVGL software and
 * EPIC render the same opaque RGB888 chart. Restore the on-screen area.
 */

static int panelcheck(void)
{
  enum { W = 64, H = 8, SAMPLES = 16 };
  uint16_t *saved = g_local;
  uint16_t *pixels = saved + W * H;
  uint8_t *src = (uint8_t *)(pixels + W * H);
  struct lcddev_area_s area =
    {
      .col_start = 160, .col_end = 160 + W - 1,
      .row_start = 216, .row_end = 216 + H - 1, .data = (uint8_t *)saved
    };

  int fd = open("/dev/lcd0", O_RDWR);
  if (fd < 0)
    {
      return EXIT_FAILURE;
    }

  bool has_saved = true;
  if (ioctl(fd, LCDDEVIO_GETAREA, (unsigned long)&area) < 0)
    {
      if (errno == ENOTSUP)
        {
          has_saved = false;
        }
      else
        {
          close(fd);
          return EXIT_FAILURE;
        }
    }

  for (int i = 0; i < W * H; i++)
    {
      src[3 * i] = i * 7;
      src[3 * i + 1] = (i / 3) * 19;
      src[3 * i + 2] = 255 - i * 5;
    }

  struct sf57_epic_stats_s before;
  struct sf57_epic_stats_s after;
  uint32_t signature[2] = {2166136261u, 2166136261u};
  uint16_t samples[SAMPLES];
  unsigned int different = 0;
  unsigned int mismatches = 0;
  int ret = 0;
  sf57_epic_getstats(&before);
  for (int pass = 0; pass < 2 && ret == 0; pass++)
    {
      memset(pixels, pass ? 0xff : 0, W * H * 2);
      sf57_epic_setmode(pass ? SF57_EPIC_FULL : SF57_EPIC_SW);
      _lv_draw_sw_blend_image_dsc_t d =
        {
          .dest_buf = pixels, .dest_w = W, .dest_h = H, .dest_stride = W * 2,
          .src_buf = src, .src_stride = W * 3, .opa = 255,
          .src_color_format = LV_COLOR_FORMAT_RGB888,
          .blend_mode = LV_BLEND_MODE_NORMAL
        };

      if (pass == 0)
        {
          lv_draw_sw_blend_image_to_rgb565(&d);
        }
      else
        {
          const struct sf57_epic_blit_s job =
            {
              .dst = pixels, .src = src, .width = W, .height = H,
              .dst_stride = W * 2, .src_stride = W * 3,
              .op = SF57_EPIC_RGB888, .opacity = 255,
              .inplace_pad_ok = true
            };
          if (sf57_epic_blit(&job) != 0)
            {
              ret = -1;
              break;
            }
        }
      area.data = (uint8_t *)pixels;
      ret = ioctl(fd, LCDDEVIO_PUTAREA, (unsigned long)&area);
      for (int i = 0; i < SAMPLES && ret == 0; i++)
        {
          struct co5300_sample_s s =
            { .x = area.col_start + 4 * i, .y = area.row_start + i % H };
          ret = ioctl(fd, CO5300IOC_SAMPLE, (unsigned long)&s);
          if (ret == 0)
            {
              uint16_t v = s.raw >> 8;
              signature[pass] = (signature[pass] ^ v) * 16777619u;
              if (pass)
                {
                  mismatches += v != samples[i];
                }
              else
                {
                  samples[i] = v;
                  different += v != samples[0];
                }
            }
        }
    }

  sf57_epic_getstats(&after);
  sf57_epic_setmode(after.faults == before.faults ? before.mode : SF57_EPIC_SW);
  int restored = 0;
  if (has_saved)
    {
      area.data = (uint8_t *)saved;
      restored = ioctl(fd, LCDDEVIO_PUTAREA, (unsigned long)&area);
    }
  close(fd);
  unsigned long jobs = after.jobs[SF57_EPIC_RGB888] - before.jobs[SF57_EPIC_RGB888];
  printf("panel RAMRD sw=%08lx epic=%08lx mismatches=%u/%u jobs=%lu restore=%d\n",
         (unsigned long)signature[0], (unsigned long)signature[1], mismatches,
         SAMPLES, jobs, restored);
  if (ret < 0 || restored < 0 || !jobs || !different || mismatches)
    {
      printf("panel FAIL io=%d restore=%d jobs=%lu changed=%u mismatches=%u\n",
             ret, restored, jobs, different, mismatches);
      return EXIT_FAILURE;
    }

  return EXIT_SUCCESS;
}
#endif

int main(int argc, char *argv[])
{
  char selected[12];
  if (argc == 3 && strcmp(argv[1], "modefile") == 0)
    {
      FILE *fp = fopen(argv[2], "r");
      if (!fp)
        {
          return EXIT_FAILURE;
        }

      bool read_ok = fgets(selected, sizeof(selected), fp) != NULL;
      fclose(fp);
      if (!read_ok)
        {
          return EXIT_FAILURE;
        }

      selected[strcspn(selected, "\r\n")] = 0;
      for (int i = 0; i <= SF57_EPIC_FULL; i++)
        {
          if (strcmp(selected, modes[i]) == 0)
            {
              return sf57_epic_setmode(i) == 0 ? 0 : EXIT_FAILURE;
            }
        }

      fprintf(stderr, "Expected sw, fill or all in %s\n", argv[2]);
      return EXIT_FAILURE;
    }

  if (argc == 2)
    {
      if (strcmp(argv[1], "status") == 0)
        {
          status();
          return 0;
        }

      bool measure = strcmp(argv[1], "speed") == 0;
      bool panel = false;
#if defined(CONFIG_SF57_BOARD_DISPLAY) && defined(CONFIG_LCD_DEV)
      panel = strcmp(argv[1], "panel") == 0;
#endif
      if (measure || panel || strcmp(argv[1], "check") == 0)
        {
          if (nxmutex_lock(&g_diag_lock) < 0)
            {
              return EXIT_FAILURE;
            }

          int ret;
#if defined(CONFIG_SF57_BOARD_DISPLAY) && defined(CONFIG_LCD_DEV)
          if (panel)
            {
              ret = panelcheck();
            }
          else
#endif
            {
              ret = measure ? speed() : check();
            }
          nxmutex_unlock(&g_diag_lock);
          return ret;
        }

      for (int i = 0; i <= SF57_EPIC_FULL; i++)
        {
          if (strcmp(argv[1], modes[i]) == 0)
            {
              return sf57_epic_setmode(i) == 0 ? 0 : EXIT_FAILURE;
            }
        }
    }

  fprintf(stderr, "Usage: epictl status|sw|fill|all|check|panel|speed|modefile FILE\n");
  return EXIT_FAILURE;
}
