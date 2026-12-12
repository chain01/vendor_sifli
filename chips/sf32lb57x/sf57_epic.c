/* SPDX-License-Identifier: Apache-2.0 */
/* SF32LB57x EPIC 2.5D graphics accelerator:
 * - Zero-copy in-place blending on non-cacheable SRAM (with 2px horizontal
 *   canvas padding for odd X/width regions)
 * - Hardware VL arbitrary-angle rotation and scaling
 * - Hybrid fast-spin / EOF-IRQ completion (SF57_EPIC_IRQ)
 * - Zero dynamic heap allocation (strip-chunked 4 KiB SRAM fallback)
 */

#include <nuttx/arch.h>
#include <nuttx/cache.h>
#include <nuttx/clock.h>
#include <nuttx/irq.h>
#include <nuttx/mutex.h>
#include <nuttx/semaphore.h>
#include <nuttx/spinlock.h>
#include <arch/board/sf57_layout.h>
#include <arch/chip/epic.h>
#include <arch/chip/irq.h>
#include <errno.h>
#include <string.h>
#include "arm_internal.h"
#include "sf57_regs.h"

/* EPIC register offsets verified against SF32LB57x epic.h */

#define EPIC(off)            (0x50007000u + (off))
#define CMD                  EPIC(0x000)
#define STATUS               EPIC(0x004)
#define EOF_IRQ              EPIC(0x008)
#define SETTING              EPIC(0x00c)
#define CANVAS_TL            EPIC(0x010)
#define CANVAS_BR            EPIC(0x014)
#define CANVAS_BG            EPIC(0x018)

/* Video Layer (hardware rotation & scaling) */

#define VL_CFG               EPIC(0x01c)
#define VL_TL                EPIC(0x020)
#define VL_BR                EPIC(0x024)
#define VL_EXTENTS           EPIC(0x028)
#define VL_FILTER            EPIC(0x02c)
#define VL_SRC               EPIC(0x030)
#define VL_ROT               EPIC(0x034)
#define VL_SCALE_RATIO_H     EPIC(0x03c)
#define VL_SCALE_RATIO_V     EPIC(0x040)
#define VL_FILL              EPIC(0x044)
#define VL_MISC_CFG          EPIC(0x048)

/* Normal Layers L0 / L1 / L2 */

#define L0                   EPIC(0x050)
#define L1                   EPIC(0x070)
#define L2                   EPIC(0x090)
#define L_CFG                0x00
#define L_TL                 0x04
#define L_BR                 0x08
#define L_FILTER             0x0c
#define L_SRC                0x10
#define L_FILL               0x14
#define L_MISC_CFG           0x18

/* Mask Layer */

#define MASK_CFG             EPIC(0x0e0)
#define MASK_TL              EPIC(0x0e4)
#define MASK_BR              EPIC(0x0e8)
#define MASK_SRC             EPIC(0x0ec)
#define MASK_L1              (1u << 3)

/* Output AHB & VL manual transform registers */

#define AHB_CTRL             EPIC(0x15c)
#define AHB_MEM              EPIC(0x160)
#define AHB_STRIDE           EPIC(0x164)
#define VL_ROT_M_CFG1        EPIC(0x16c)
#define VL_ROT_M_CFG2        EPIC(0x170)
#define VL_ROT_M_CFG3        EPIC(0x174)
#define VL_SCALE_INIT_CFG1   EPIC(0x178)
#define VL_SCALE_INIT_CFG2   EPIC(0x17c)

/* Control & status bits */

#define EPIC_GATE            (1u << 6)
#define AUTO_GATE            (1u << 4)
#define EOF_IRQ_ENABLE       (1u << 0)
#define ERR_IRQ_ENABLE       (3u << 2)
#define IRQ_ENABLE_ALL       (EOF_IRQ_ENABLE | ERR_IRQ_ENABLE)
#define EOF_EVENT            ((1u << 16) | 1u)
#define ERROR_EVENTS         ((12u << 16) | 12u)

#define L_ACTIVE             (1u << 31)
#define L_PIXEL_ALPHA        (1u << 13)
#define L_GLOBAL_ALPHA       (1u << 4)

#define VL_ROT_CALC_CLR      (1u << 1)
#define VL_ROT_DEG_FORCE     (1u << 12)
#define VL_ROT_M_MODE        (1u << 31)
#define VL_BLEND_DEPTH_OVER_L0 (1u << 30)

#define CACHE_LINE           32u
#define SCRATCH_PIXELS       2048u
#define EPIC_MAX_COORD       8191
#define EPIC_SCALE_1         0x10000u

static const uint8_t g_bpp[SF57_EPIC_NOPS] = {0, 2, 3, 4, 4, 1, 2, 3};
static const uint8_t g_format[SF57_EPIC_NOPS] = {0, 0, 1, 2, 2, 4, 0, 3};

/* Q15 sin(0..90 deg), matching SiFli HAL bf0_hal_epic.c */

static const int16_t g_sin0_90[91] =
{
      0,   572,  1144,  1715,  2286,  2856,  3425,  3993,  4560,  5126,
   5690,  6252,  6813,  7371,  7927,  8481,  9032,  9580, 10126, 10668,
  11207, 11743, 12275, 12803, 13328, 13848, 14364, 14876, 15383, 15886,
  16383, 16876, 17364, 17846, 18323, 18794, 19260, 19720, 20173, 20621,
  21062, 21497, 21925, 22347, 22762, 23170, 23571, 23964, 24351, 24730,
  25101, 25465, 25821, 26169, 26509, 26841, 27165, 27481, 27788, 28087,
  28377, 28659, 28932, 29196, 29451, 29697, 29934, 30162, 30381, 30591,
  30791, 30982, 31163, 31335, 31498, 31650, 31794, 31927, 32051, 32165,
  32269, 32364, 32448, 32523, 32587, 32642, 32687, 32722, 32747, 32762,
  32767
};

static mutex_t g_lock = NXMUTEX_INITIALIZER;
static sem_t g_done = SEM_INITIALIZER(0);
static volatile uint32_t g_irq_events;
static struct sf57_epic_stats_s g_stats = { .mode = SF57_EPIC_FULL };
static uint16_t g_scratch[SCRATCH_PIXELS] aligned_data(32);
static bool g_ready;
static bool g_irq_attached;

static inline uint32_t pack_xy(int x, int y)
{
  return ((uint32_t)x & 0x1fffu) | (((uint32_t)y & 0x1fffu) << 16);
}

static bool in_region(uintptr_t p, size_t n, uintptr_t base, size_t size)
{
  return n <= size && p >= base && p - base <= size - n;
}

static bool in_psram(uintptr_t p, size_t n)
{
  return in_region(p, n, SF57_PSRAM_BASE, SF57_PSRAM_SIZE);
}

static bool in_sram(uintptr_t p, size_t n)
{
  return in_region(p, n, SF57_SRAM_BASE, SF57_SRAM_SIZE);
}

static bool in_nor(uintptr_t p, size_t n)
{
  return in_region(p, n, SF57_NOR_BASE, SF57_NOR_SIZE);
}

static bool valid_read_buf(uintptr_t p, size_t n)
{
  return in_sram(p, n) || in_psram(p, n) || in_nor(p, n);
}

static void clean_rows(uintptr_t addr, unsigned int stride, unsigned int row,
                       unsigned int height)
{
  if (stride > row + 4 * CACHE_LINE && stride > 2 * row)
    {
      for (unsigned int y = 0; y < height; y++, addr += stride)
        {
          up_clean_dcache(addr, addr + row);
        }
    }
  else
    {
      up_clean_dcache(addr, addr + (height - 1) * stride + row);
    }
}

static int epic_interrupt(int irq, void *context, void *arg)
{
  uint32_t events = getreg32(EOF_IRQ);

  (void)irq;
  (void)context;
  (void)arg;

  putreg32(AUTO_GATE, SETTING);
  putreg32(events, EOF_IRQ);
  g_irq_events = events;
  nxsem_post(&g_done);
  return OK;
}

static void reset_engine(void)
{
  irqstate_t flags = enter_critical_section();
  putreg32(EPIC_GATE, SF57_RCC_ESR1);
  modifyreg32(SF57_RCC, 0, EPIC_GATE);
  modifyreg32(SF57_RCC, EPIC_GATE, 0);
  leave_critical_section(flags);

  putreg32(AUTO_GATE, SETTING);
  putreg32(0, AHB_CTRL);       /* RAM output, RGB565 */
  putreg32(0, CANVAS_TL);
  putreg32(0, VL_CFG);
  putreg32(0, L0 + L_CFG);
  putreg32(0, L1 + L_CFG);
  putreg32(0, L2 + L_CFG);
  putreg32(0, MASK_CFG);

  if (!g_irq_attached)
    {
      if (irq_attach(SF57_EPIC_IRQ, epic_interrupt, NULL) == OK)
        {
          up_enable_irq(SF57_EPIC_IRQ);
          g_irq_attached = true;
        }
    }

  g_ready = true;
}

static uintptr_t input_address(uintptr_t data)
{
  return in_nor(data, 1) ? data + 0x50000000u : data;
}

static void set_layer_rect(uintptr_t layer, uintptr_t data, int stride,
                           uint32_t tl, uint32_t br, uint8_t format,
                           unsigned int opacity, bool pixel_alpha)
{
  putreg32(tl, layer + L_TL);
  putreg32(br, layer + L_BR);
  putreg32(0, layer + L_FILTER);
  putreg32(input_address(data), layer + L_SRC);
  putreg32(0, layer + L_MISC_CFG);
  putreg32(L_ACTIVE | ((uint32_t)stride << 16) |
           (pixel_alpha ? L_PIXEL_ALPHA : L_GLOBAL_ALPHA) |
           (opacity << 5) | format, layer + L_CFG);
}

/* Hybrid wait: fast spin for tiny operations (~2 us), EOF-IRQ sleep for
 * larger blends and hardware rotations so the CPU stays free for LCDC or SW.
 */

static int run_engine(bool use_irq)
{
  clock_t start = clock_systime_ticks();
  const clock_t budget = MSEC2TICK(50);

  putreg32(getreg32(EOF_IRQ), EOF_IRQ);

  if (use_irq && g_irq_attached)
    {
      int ret;

      nxsem_reset(&g_done, 0);
      g_irq_events = 0;
      putreg32(AUTO_GATE | IRQ_ENABLE_ALL, SETTING);
      UP_DSB();
      putreg32(1, CMD);

      ret = nxsem_tickwait_uninterruptible(&g_done, budget);
      if (ret < 0)
        {
          putreg32(AUTO_GATE, SETTING);
          return ret;
        }

      g_stats.irqs++;
      if ((g_irq_events & ERROR_EVENTS) != 0)
        {
          return -EIO;
        }

      /* Wait for AHB write drain to finish before returning buffer to CPU. */
      while (getreg32(STATUS) != 0)
        {
          /* An EOF interrupt does not guarantee AHB has drained. */
          if ((clock_t)(clock_systime_ticks() - start) >= budget)
            {
              return -ETIMEDOUT;
            }
        }

      UP_DSB();
      return 0;
    }

  putreg32(AUTO_GATE, SETTING);
  UP_DSB();
  putreg32(1, CMD);

  for (;;)
    {
      for (unsigned int i = 0; i < 64; i++)
        {
          uint32_t events = getreg32(EOF_IRQ);
          if ((events & ERROR_EVENTS) != 0)
            {
              return -EIO;
            }

          if ((events & EOF_EVENT) != 0 && getreg32(STATUS) == 0)
            {
              UP_DSB();
              return 0;
            }
        }

      if ((clock_t)(clock_systime_ticks() - start) >= budget)
        {
          return -ETIMEDOUT;
        }
    }
}

static int16_t trigo_sin_deg(int deg)
{
  while (deg < 0)
    {
      deg += 360;
    }

  while (deg >= 360)
    {
      deg -= 360;
    }

  if (deg <= 90)
    {
      return g_sin0_90[deg];
    }

  if (deg < 180)
    {
      return g_sin0_90[180 - deg];
    }

  if (deg <= 270)
    {
      return -g_sin0_90[deg - 180];
    }

  return -g_sin0_90[360 - deg];
}

static void trigo_sincos_0p1(int angle, int32_t *sin_q15, int32_t *cos_q15)
{
  int deg_lo = angle / 10;
  int rem = angle - deg_lo * 10;
  int deg_hi = deg_lo + 1;

  int32_t s1 = trigo_sin_deg(deg_lo);
  int32_t s2 = trigo_sin_deg(deg_hi);
  int32_t c1 = trigo_sin_deg(deg_lo + 90);
  int32_t c2 = trigo_sin_deg(deg_hi + 90);

  *sin_q15 = (s1 * (10 - rem) + s2 * rem) / 10;
  *cos_q15 = (c1 * (10 - rem) + c2 * rem) / 10;
}

static inline int32_t epic_scale_i32(int32_t v, uint32_t pitch)
{
  return (int32_t)(((int64_t)v << 16) / (int64_t)pitch);
}

static inline int32_t epic_rscale_i32(int32_t v, uint32_t pitch)
{
  return (int32_t)(((int64_t)v * (int64_t)pitch) >> 16);
}

static void scale_offset_and_init(uint32_t pitch, int32_t old_pivot_q16,
                                  int32_t frac_in, int *offset_out,
                                  uint32_t *init_out, int32_t *new_pivot_out)
{
  int32_t new_pivot = epic_scale_i32(old_pivot_q16, pitch);
  int32_t new_pivot_int = new_pivot & ~0xffff;
  int32_t new_pivot_frac = new_pivot - new_pivot_int;
  uint32_t scale_init;
  int layer_offset = 0;

  if (new_pivot_frac < frac_in)
    {
      scale_init = (uint32_t)epic_rscale_i32(
          (int32_t)EPIC_SCALE_1 - frac_in + new_pivot_frac, pitch);
      layer_offset += 1;
    }
  else
    {
      scale_init = (uint32_t)epic_rscale_i32(new_pivot_frac - frac_in, pitch);
    }

  layer_offset += (old_pivot_q16 - new_pivot_int) >> 16;
  *new_pivot_out = new_pivot;
  *init_out = scale_init;
  *offset_out = layer_offset;
}

int sf57_epic_blit(const struct sf57_epic_blit_s *j)
{
  if (!j || (unsigned int)j->op >= SF57_EPIC_NOPS ||
      j->width < 1 || j->height < 1 ||
      j->width > EPIC_MAX_COORD + 1 || j->height > EPIC_MAX_COORD + 1 ||
      j->dst_stride < j->width * 2 || j->dst_stride > 0x7fff)
    {
      return -EINVAL;
    }

  const uint32_t pixels = (uint32_t)j->width * j->height;
  const size_t row = (size_t)j->width * 2;
  const size_t dst_len = (size_t)(j->height - 1) * j->dst_stride + row;
  const uintptr_t dst = (uintptr_t)j->dst;
  const uintptr_t src = (uintptr_t)j->src;
  const uintptr_t mask = (uintptr_t)j->mask;
  const bool solid = j->op == SF57_EPIC_SOLID;
  const bool pixel_alpha = j->op == SF57_EPIC_ARGB8888 ||
                           j->op == SF57_EPIC_ARGB8565 ||
                           j->op == SF57_EPIC_A8;
  const bool masked = j->op == SF57_EPIC_RGB565_MASK;
  const bool blend = j->opacity != 255 || pixel_alpha || masked;
  const bool dst_psram = in_psram(dst, dst_len);
  const bool dst_sram = !dst_psram && in_sram(dst, dst_len);
  const int pitch = (j->width + 1) & ~1;
  size_t src_len = 0;
  size_t mask_len = 0;
  int ret;

  if (!dst_psram && !dst_sram)
    {
      return -ENOTSUP;
    }

  if (!solid)
    {
      int src_row = j->width * g_bpp[j->op];
      if (j->src_stride < src_row || j->src_stride > 0x7fff)
        {
          return -EINVAL;
        }

      src_len = (size_t)(j->height - 1) * j->src_stride + src_row;
      if (!valid_read_buf(src, src_len))
        {
          return -ENOTSUP;
        }

      if (src < dst + dst_len && dst < src + src_len)
        {
          return -ENOTSUP;
        }
    }

  if (masked)
    {
      if (j->mask_stride < j->width || j->mask_stride > 0x1fff)
        {
          return -EINVAL;
        }

      mask_len = (size_t)(j->height - 1) * j->mask_stride + j->width;
      if (!valid_read_buf(mask, mask_len) ||
          (mask < dst + dst_len && dst < mask + mask_len))
        {
          return -ENOTSUP;
        }
    }

  ret = nxmutex_lock(&g_lock);
  if (ret < 0)
    {
      return ret;
    }

  if (g_stats.mode == SF57_EPIC_SW ||
      (g_stats.mode == SF57_EPIC_FILL_ONLY && (!solid || blend)))
    {
      ret = -ENOTSUP;
      goto out;
    }

  if (!g_ready)
    {
      reset_engine();
    }

  /* Clean cached PSRAM inputs once before hardware execution. */

  if (src_len && in_psram(src, src_len))
    {
      clean_rows(src, j->src_stride, j->width * g_bpp[j->op], j->height);
    }

  if (masked && in_psram(mask, mask_len))
    {
      clean_rows(mask, j->mask_stride, j->width, j->height);
    }

  /* Determine whether we can write directly in-place to dst without staging:
   * 1) Non-cacheable SRAM with word-aligned stride:
   *    - Exact 4-byte aligned & even width: direct in-place for ALL ops
   *      (both opaque and blended, using L0 == AHB_MEM).
   *    - Odd X or odd width with inplace_pad_ok (LVGL draw_buf) and !solid:
   *      expand CANVAS/L0 to 2px horizontal alignment while keeping L1/MASK
   *      at exact sub-coordinates so boundary pixels stay bit-exact!
   * 2) Cached PSRAM:
   *    - Contiguous cache-line-aligned opaque writes (or packed solid fills).
   */

  bool direct = false;
  int x_pad = 0;
  int w_aligned = j->width;
  uintptr_t dma_dst = dst;
  size_t dma_len = dst_len;
  unsigned int leading = 0;
  unsigned int bulk = 0;
  unsigned int line = pixels >= 4096 ? 256 : 64;

  if (dst_sram && (j->dst_stride & 3) == 0)
    {
      if ((dst & 3u) == 0 && (j->width & 1) == 0)
        {
          direct = true;
        }
      else if (j->inplace_pad_ok && !solid && (dst & 1u) == 0)
        {
          x_pad = (dst & 2u) ? 1 : 0;
          w_aligned = (x_pad + j->width + 1) & ~1;
          dma_dst = dst - (uintptr_t)x_pad * 2;
          if (in_sram(dma_dst, (size_t)(j->height - 1) * j->dst_stride +
                               (size_t)w_aligned * 2))
            {
              direct = true;
            }
        }
    }
  else if (dst_psram && !blend && (dst & 3u) == 0 && (j->dst_stride & 3) == 0 &&
           row == (size_t)j->dst_stride &&
           ((dst | dst_len) & (CACHE_LINE - 1)) == 0)
    {
      direct = true;
    }
  else if (dst_psram && solid && !blend && (dst & 1u) == 0 &&
           row == (size_t)j->dst_stride && pixels >= 512 &&
           pixels / line <= 8192)
    {
      leading = ((CACHE_LINE - (dst & (CACHE_LINE - 1))) &
                 (CACHE_LINE - 1)) / 2;
      bulk = (pixels - leading) / line * line;
      dma_dst += leading * 2;
      dma_len = bulk * 2;
      direct = true;
    }

  if (direct)
    {
      if (dst_psram)
        {
          up_invalidate_dcache(dma_dst, dma_dst + dma_len);
        }

      uint32_t canvas_br = bulk ?
                           pack_xy((int)line - 1, (int)(bulk / line) - 1) :
                           pack_xy(w_aligned - 1, j->height - 1);
      bool need_l0_bg = blend || x_pad != 0 || w_aligned != j->width;

      putreg32(0, VL_CFG);
      putreg32(0, L0 + L_CFG);
      putreg32(0, L1 + L_CFG);
      putreg32(0, L2 + L_CFG);
      putreg32(0, MASK_CFG);
      putreg32(0, CANVAS_TL);
      putreg32(canvas_br, CANVAS_BR);
      putreg32(solid ? (j->rgb & 0xffffffu) : 0u, CANVAS_BG);

      if (need_l0_bg)
        {
          unsigned int bg_alpha = (solid && blend) ? (255u - j->opacity) : 255u;
          set_layer_rect(L0, dma_dst, j->dst_stride, 0, canvas_br,
                         0, bg_alpha, false);
        }

      if (!solid)
        {
          uint32_t fg_tl = pack_xy(x_pad, 0);
          uint32_t fg_br = pack_xy(x_pad + j->width - 1, j->height - 1);
          uintptr_t fg_layer = need_l0_bg ? L1 : L0;

          set_layer_rect(fg_layer, src, j->src_stride, fg_tl, fg_br,
                         g_format[j->op], j->opacity, pixel_alpha);
          if (pixel_alpha)
            {
              putreg32(j->op == SF57_EPIC_A8 ? (j->rgb & 0xffffffu) : 0u,
                       fg_layer + L_FILL);
            }

          if (masked)
            {
              putreg32(fg_tl, MASK_TL);
              putreg32(fg_br, MASK_BR);
              putreg32(input_address(mask), MASK_SRC);
              putreg32(L_ACTIVE | ((uint32_t)j->mask_stride << 16) | MASK_L1,
                       MASK_CFG);
            }
        }

      putreg32(0, AHB_CTRL);
      putreg32(dma_dst, AHB_MEM);
      putreg32(bulk ? 0u : (uint32_t)(j->dst_stride - w_aligned * 2),
               AHB_STRIDE);

      ret = run_engine(pixels >= 1536u);
      if (ret < 0)
        {
          reset_engine();
          g_stats.faults++;
          __atomic_store_n(&g_stats.mode, SF57_EPIC_SW, __ATOMIC_RELAXED);
        }

      if (dst_psram)
        {
          up_invalidate_dcache(dma_dst, dma_dst + dma_len);
        }

      if (ret == 0)
        {
          if (bulk)
            {
              uint16_t *p = j->dst;
              uint16_t rgb565 = ((j->rgb >> 8) & 0xf800) |
                                ((j->rgb >> 5) & 0x07e0) |
                                ((j->rgb >> 3) & 0x001f);
              for (unsigned int i = 0; i < leading; i++)
                {
                  p[i] = rgb565;
                }

              for (unsigned int i = leading + bulk; i < pixels; i++)
                {
                  p[i] = rgb565;
                }
            }

          g_stats.direct++;
          g_stats.jobs[j->op]++;
          g_stats.pixels[j->op] += pixels;
        }

      goto out;
    }

  /* Strip-chunked fallback through 4 KiB on-chip SRAM g_scratch (zero heap
   * allocation, safe for cached PSRAM and guard-banded unit tests).
   */

  int strip_h = (int)(SCRATCH_PIXELS / (unsigned int)pitch);
  if (strip_h < 1)
    {
      ret = -ENOTSUP;
      goto out;
    }

  if (dst_psram && blend)
    {
      clean_rows(dst, j->dst_stride, row, j->height);
    }

  putreg32(0, VL_CFG);
  putreg32(0, L2 + L_CFG);
  putreg32(0, AHB_CTRL);
  putreg32(0, CANVAS_TL);
  putreg32(solid ? (j->rgb & 0xffffffu) : 0u, CANVAS_BG);

  ret = 0;
  for (int y = 0; y < j->height && ret == 0; y += strip_h)
    {
      int h = j->height - y;
      if (h > strip_h)
        {
          h = strip_h;
        }

      uint32_t corner = pack_xy(j->width - 1, h - 1);
      uintptr_t dst_y = dst + (size_t)y * j->dst_stride;

      putreg32(0, L0 + L_CFG);
      putreg32(0, L1 + L_CFG);
      putreg32(0, MASK_CFG);
      putreg32(corner, CANVAS_BR);

      if (blend)
        {
          unsigned int alpha = solid ? (255u - j->opacity) : 255u;
          set_layer_rect(L0, dst_y, j->dst_stride, 0, corner,
                         0, alpha, false);
        }

      if (!solid)
        {
          uintptr_t src_y = src + (size_t)y * j->src_stride;
          uintptr_t fg_layer = blend ? L1 : L0;
          set_layer_rect(fg_layer, src_y, j->src_stride, 0, corner,
                         g_format[j->op], j->opacity, pixel_alpha);
          if (pixel_alpha)
            {
              putreg32(j->op == SF57_EPIC_A8 ? (j->rgb & 0xffffffu) : 0u,
                       fg_layer + L_FILL);
            }
        }

      if (masked)
        {
          uintptr_t mask_y = mask + (size_t)y * j->mask_stride;
          putreg32(0, MASK_TL);
          putreg32(corner, MASK_BR);
          putreg32(input_address(mask_y), MASK_SRC);
          putreg32(L_ACTIVE | ((uint32_t)j->mask_stride << 16) | MASK_L1,
                   MASK_CFG);
        }

      putreg32((uintptr_t)g_scratch, AHB_MEM);
      putreg32((uint32_t)(pitch * 2 - (int)row), AHB_STRIDE);

      ret = run_engine((uint32_t)j->width * (uint32_t)h >= 1536u);
      if (ret < 0)
        {
          reset_engine();
          g_stats.faults++;
          __atomic_store_n(&g_stats.mode, SF57_EPIC_SW, __ATOMIC_RELAXED);
          break;
        }

      if (j->dst_stride == (int)row && pitch == j->width)
        {
          memcpy((void *)dst_y, g_scratch, (size_t)j->width * h * 2u);
        }
      else
        {
          for (int r = 0; r < h; r++)
            {
              memcpy((uint8_t *)dst_y + (size_t)r * j->dst_stride,
                     g_scratch + r * pitch, row);
            }
        }
    }

  if (ret == 0)
    {
      g_stats.staged++;
      g_stats.jobs[j->op]++;
      g_stats.pixels[j->op] += pixels;
    }

out:
  nxmutex_unlock(&g_lock);
  return ret;
}

int sf57_epic_transform(const struct sf57_epic_transform_s *j)
{
  if (!j || j->op == SF57_EPIC_SOLID || j->op == SF57_EPIC_RGB565_MASK ||
      (unsigned int)j->op >= SF57_EPIC_NOPS ||
      j->src_w < 1 || j->src_h < 1 || j->dst_w < 2 || j->dst_h < 1 ||
      (j->dst_w & 1) != 0 || (j->dst_stride & 3) != 0 ||
      j->dst_stride < j->dst_w * 2 || j->dst_stride > 0x7fff ||
      j->scale_x < 16 || j->scale_y < 16 ||
      j->scale_x > 4096 || j->scale_y > 4096)
    {
      return -EINVAL;
    }

  const uintptr_t dst_base = (uintptr_t)j->dst;
  const size_t dst_total = (size_t)(j->dst_h - 1) * j->dst_stride +
                           (size_t)j->dst_w * 2;
  const uintptr_t src = (uintptr_t)j->src;
  const int src_row = j->src_w * g_bpp[j->op];
  const size_t src_len = (size_t)(j->src_h - 1) * j->src_stride + src_row;

  /* Require non-cacheable SRAM destination for zero-copy direct in-place VL
   * compositing. Cached PSRAM destinations return -ENOTSUP for SW fallback.
   */

  if ((dst_base & 3u) != 0 || !in_sram(dst_base, dst_total) ||
      j->src_stride < src_row || j->src_stride > 0x7fff ||
      !valid_read_buf(src, src_len))
    {
      return -ENOTSUP;
    }

  if (src < dst_base + dst_total && dst_base < src + src_len)
    {
      return -ENOTSUP;
    }

  int angle = j->angle % 3600;
  if (angle < 0)
    {
      angle += 3600;
    }

  const uint32_t epic_scale_x = ((256u << 16) + (uint32_t)j->scale_x / 2u) /
                                (uint32_t)j->scale_x;
  const uint32_t epic_scale_y = ((256u << 16) + (uint32_t)j->scale_y / 2u) /
                                (uint32_t)j->scale_y;
  if (epic_scale_x == 0 || epic_scale_y == 0 ||
      epic_scale_x > 0x1fffffffu || epic_scale_y > 0x1fffffffu)
    {
      return -EINVAL;
    }

  int32_t sin_q15 = 0;
  int32_t cos_q15 = 32767;
  if (angle != 0)
    {
      trigo_sincos_0p1(angle, &sin_q15, &cos_q15);
    }

  float sin_f = (float)sin_q15 / 32768.0f;
  float cos_f = (float)cos_q15 / 32768.0f;
  float scale_x_f = (float)j->scale_x / 256.0f;
  float scale_y_f = (float)j->scale_y / 256.0f;

  /* Replace pivot with source image center (matches SiFli HAL). */

  int piv_x = j->src_w / 2;
  int piv_y = j->src_h / 2;
  float xt = (float)(piv_x - j->pivot_x);
  float yt = (float)(piv_y - j->pivot_y);
  float tx = (cos_f * xt - sin_f * yt) * scale_x_f;
  float ty = (sin_f * xt + cos_f * yt) * scale_y_f;
  int32_t now_x = (int32_t)(((float)j->src_x + tx - xt) * 65536.0f);
  int32_t now_y = (int32_t)(((float)j->src_y + ty - yt) * 65536.0f);

  int fg_x = now_x >> 16;
  int fg_y = now_y >> 16;
  int32_t fg_x_frac = now_x & 0xffff;
  int32_t fg_y_frac = now_y & 0xffff;

  int vl_x = fg_x;
  int vl_y = fg_y;
  int vl_w = j->src_w - 1;
  int vl_h = j->src_h - 1;
  int rot_w = j->src_w - 1;
  int rot_h = j->src_h - 1;
  int rot_max_col = 0;
  int rot_max_line = 0;
  int rot_piv_x = piv_x;
  int rot_piv_y = piv_y;
  int rot_src_x = 0;
  int rot_src_y = 0;
  int angle_degree = 0;

  if (angle != 0)
    {
      angle_degree = angle / 10;
      if ((angle_degree % 90) == 0)
        {
          angle_degree += 1;
        }

      int ax0 = -piv_x;
      int ay0 = -piv_y;
      int ax1 = j->src_w - piv_x;
      int ay1 = j->src_h - piv_y;

      int cx[4] =
        {
          (int)(cos_f * ax0 - sin_f * ay0) + piv_x,
          (int)(cos_f * ax1 - sin_f * ay0) + piv_x,
          (int)(cos_f * ax0 - sin_f * ay1) + piv_x,
          (int)(cos_f * ax1 - sin_f * ay1) + piv_x
        };
      int cy[4] =
        {
          (int)(sin_f * ax0 + cos_f * ay0) + piv_y,
          (int)(sin_f * ax1 + cos_f * ay0) + piv_y,
          (int)(sin_f * ax0 + cos_f * ay1) + piv_y,
          (int)(sin_f * ax1 + cos_f * ay1) + piv_y
        };

      int rx0 = cx[0];
      int rx1 = cx[0];
      int ry0 = cy[0];
      int ry1 = cy[0];
      for (int i = 1; i < 4; i++)
        {
          if (cx[i] < rx0) rx0 = cx[i];
          if (cx[i] > rx1) rx1 = cx[i];
          if (cy[i] < ry0) ry0 = cy[i];
          if (cy[i] > ry1) ry1 = cy[i];
        }

      rx0 -= 1;
      ry0 -= 1;
      rx1 += 1;
      ry1 += 1;

      int df_x = -rx0;
      int df_y = -ry0;
      rot_w = rx1 - rx0 + 1;
      rot_h = ry1 - ry0 + 1;
      vl_x = fg_x - df_x;
      vl_y = fg_y - df_y;
      vl_w = rot_w - 1;
      vl_h = rot_h - 1;
      rot_piv_x = piv_x + df_x;
      rot_piv_y = piv_y + df_y;
      rot_src_x = df_x;
      rot_src_y = df_y;

      int r_x0 = rx0 + df_x;
      int r_y0 = ry0 + df_y;
      int r_x1 = rx1 + df_x;
      int r_y1 = ry1 + df_y;
      int min_rx = r_x0 < rot_src_x ? r_x0 : rot_src_x;
      int min_ry = r_y0 < rot_src_y ? r_y0 : rot_src_y;
      int max_rx = r_x1 > (rot_src_x + j->src_w - 1) ?
                   r_x1 : (rot_src_x + j->src_w - 1);
      int max_ry = r_y1 > (rot_src_y + j->src_h - 1) ?
                   r_y1 : (rot_src_y + j->src_h - 1);
      rot_max_col = max_rx - min_rx;
      rot_max_line = max_ry - min_ry;

      if (rot_max_col < 0 || rot_max_line < 0 ||
          rot_max_col > EPIC_MAX_COORD || rot_max_line > EPIC_MAX_COORD ||
          rot_piv_x < -EPIC_MAX_COORD || rot_piv_x > EPIC_MAX_COORD ||
          rot_piv_y < -EPIC_MAX_COORD || rot_piv_y > EPIC_MAX_COORD ||
          rot_src_x < -EPIC_MAX_COORD || rot_src_x > EPIC_MAX_COORD ||
          rot_src_y < -EPIC_MAX_COORD || rot_src_y > EPIC_MAX_COORD)
        {
          return -ENOTSUP;
        }
    }

  uint32_t scale_init_x = 0;
  uint32_t scale_init_y = 0;
  if (epic_scale_x != EPIC_SCALE_1 || epic_scale_y != EPIC_SCALE_1 ||
      fg_x_frac != 0 || fg_y_frac != 0)
    {
      int off_x;
      int off_y;
      int32_t np_x;
      int32_t np_y;

      scale_offset_and_init(epic_scale_x, (int32_t)rot_piv_x << 16, fg_x_frac,
                            &off_x, &scale_init_x, &np_x);
      vl_x += off_x;

      scale_offset_and_init(epic_scale_y, (int32_t)rot_piv_y << 16, fg_y_frac,
                            &off_y, &scale_init_y, &np_y);
      vl_y += off_y;

      uint32_t rw_q16 = (uint32_t)rot_w << 16;
      uint32_t rh_q16 = (uint32_t)rot_h << 16;
      if (rw_q16 <= scale_init_x || rw_q16 < epic_scale_x ||
          rh_q16 <= scale_init_y || rh_q16 < epic_scale_y)
        {
          return 0; /* Transformed area completely collapsed */
        }

      vl_w = epic_scale_i32((int32_t)(rw_q16 - scale_init_x), epic_scale_x) >> 16;
      vl_h = epic_scale_i32((int32_t)(rh_q16 - scale_init_y), epic_scale_y) >> 16;
      if (vl_w < 0 || vl_h < 0)
        {
          return 0;
        }
    }

  /* Intersect VL bounding box with destination buffer and clip rectangle. */

  int out_x1 = vl_x;
  int out_y1 = vl_y;
  int out_x2 = vl_x + vl_w;
  int out_y2 = vl_y + vl_h;

  if (out_x1 < j->clip_x1) out_x1 = j->clip_x1;
  if (out_y1 < j->clip_y1) out_y1 = j->clip_y1;
  if (out_x2 > j->clip_x2) out_x2 = j->clip_x2;
  if (out_y2 > j->clip_y2) out_y2 = j->clip_y2;

  if (out_x1 < j->dst_x) out_x1 = j->dst_x;
  if (out_y1 < j->dst_y) out_y1 = j->dst_y;
  if (out_x2 > j->dst_x + j->dst_w - 1) out_x2 = j->dst_x + j->dst_w - 1;
  if (out_y2 > j->dst_y + j->dst_h - 1) out_y2 = j->dst_y + j->dst_h - 1;

  if (out_x1 > out_x2 || out_y1 > out_y2)
    {
      return 0; /* Fully clipped */
    }

  /* Align canvas horizontally to 2 pixels relative to dst_x so AHB_MEM and
   * AHB_STRIDE stay 4-byte aligned for zero-copy in-place output. If an odd
   * clip edge requires 1px padding inside VL, preserve those 1px edge columns
   * around the hardware run so clipping remains 100% pixel-exact.
   */

  const int orig_x1 = out_x1;
  const int orig_x2 = out_x2;
  int rel_x1 = (orig_x1 - j->dst_x) & ~1;
  int rel_x2 = (orig_x2 - j->dst_x) | 1;
  if (rel_x2 >= j->dst_w)
    {
      rel_x2 = j->dst_w - 1;
    }

  out_x1 = j->dst_x + rel_x1;
  out_x2 = j->dst_x + rel_x2;

  const bool pad_left = (out_x1 < orig_x1) && (vl_x < orig_x1);
  const bool pad_right = (out_x2 > orig_x2) && (vl_x + vl_w > orig_x2);
  if ((pad_left || pad_right) && (out_y2 - out_y1 + 1) > (int)(SCRATCH_PIXELS / 2))
    {
      return -ENOTSUP;
    }

  /* Clamp VL bottom-right to output canvas (does not affect VL TL/pivot). */

  int vl_x2 = vl_x + vl_w;
  int vl_y2 = vl_y + vl_h;
  if (vl_x2 > out_x2) vl_x2 = out_x2;
  if (vl_y2 > out_y2) vl_y2 = out_y2;
  if (vl_x > vl_x2 || vl_y > vl_y2)
    {
      return 0;
    }

  /* Shift all layer origins into non-negative EPIC canvas coordinate space. */

  int min_x = out_x1 < vl_x ? out_x1 : vl_x;
  int min_y = out_y1 < vl_y ? out_y1 : vl_y;

  int c_x1 = out_x1 - min_x;
  int c_y1 = out_y1 - min_y;
  int c_x2 = out_x2 - min_x;
  int c_y2 = out_y2 - min_y;

  int v_x1 = vl_x - min_x;
  int v_y1 = vl_y - min_y;
  int v_x2 = vl_x2 - min_x;
  int v_y2 = vl_y2 - min_y;

  if (c_x2 > EPIC_MAX_COORD || c_y2 > EPIC_MAX_COORD ||
      v_x2 > EPIC_MAX_COORD || v_y2 > EPIC_MAX_COORD)
    {
      return -ENOTSUP;
    }

  int ret = nxmutex_lock(&g_lock);
  if (ret < 0)
    {
      return ret;
    }

  if (g_stats.mode != SF57_EPIC_FULL)
    {
      ret = -ENOTSUP;
      goto out;
    }

  if (!g_ready)
    {
      reset_engine();
    }

  if (in_psram(src, src_len))
    {
      clean_rows(src, j->src_stride, src_row, j->src_h);
    }

  const int out_w = out_x2 - out_x1 + 1;
  const int out_h = out_y2 - out_y1 + 1;
  const uintptr_t out_addr = dst_base +
      (size_t)(out_y1 - j->dst_y) * j->dst_stride +
      (size_t)(out_x1 - j->dst_x) * 2;
  const uint32_t canvas_tl = pack_xy(c_x1, c_y1);
  const uint32_t canvas_br = pack_xy(c_x2, c_y2);
  const bool pixel_alpha = j->op == SF57_EPIC_ARGB8888 ||
                           j->op == SF57_EPIC_ARGB8565 ||
                           j->op == SF57_EPIC_A8;

  putreg32(0, VL_CFG);
  putreg32(0, L0 + L_CFG);
  putreg32(0, L1 + L_CFG);
  putreg32(0, L2 + L_CFG);
  putreg32(0, MASK_CFG);

  putreg32(canvas_tl, CANVAS_TL);
  putreg32(canvas_br, CANVAS_BR);
  putreg32(0, CANVAS_BG);

  /* L0 holds the existing RGB565 background pixels at out_addr. */

  set_layer_rect(L0, out_addr, j->dst_stride, canvas_tl, canvas_br,
                 0, 255u, false);

  /* Configure VL for hardware rotation / scaling over L0 (BLEND_DEPTH = 1). */

  putreg32(pack_xy(v_x1, v_y1), VL_TL);
  putreg32(pack_xy(v_x2, v_y2), VL_BR);
  putreg32(((uint32_t)(j->src_w - 1) << 16) | (uint32_t)(j->src_h - 1),
           VL_EXTENTS);
  putreg32(0, VL_FILTER);
  putreg32(input_address(src), VL_SRC);
  putreg32(j->op == SF57_EPIC_A8 ? (j->rgb & 0xffffffu) : 0u, VL_FILL);

  putreg32(VL_ROT_CALC_CLR, VL_ROT);
  if (angle != 0)
    {
      uint32_t abs_sin = (uint32_t)(sin_q15 < 0 ? -sin_q15 : sin_q15) >> 3;
      uint32_t abs_cos = (uint32_t)(cos_q15 < 0 ? -cos_q15 : cos_q15) >> 3;

      putreg32(VL_BLEND_DEPTH_OVER_L0 |
               ((abs_sin & 0x1fffu) << 16) |
               ((abs_cos & 0x1fffu) << 3),
               VL_MISC_CFG);
      putreg32(VL_ROT_DEG_FORCE | ((uint32_t)angle_degree << 2), VL_ROT);
      putreg32(VL_ROT_M_MODE |
               (((uint32_t)rot_max_col & 0x3fffu) << 16) |
               ((uint32_t)rot_max_line & 0x3fffu),
               VL_ROT_M_CFG1);
      putreg32((((uint32_t)rot_piv_y & 0x3fffu) << 16) |
               ((uint32_t)rot_piv_x & 0x3fffu),
               VL_ROT_M_CFG2);
      putreg32((((uint32_t)rot_src_y & 0x3fffu) << 16) |
               ((uint32_t)rot_src_x & 0x3fffu),
               VL_ROT_M_CFG3);
    }
  else
    {
      putreg32(VL_BLEND_DEPTH_OVER_L0, VL_MISC_CFG);
      putreg32(0, VL_ROT_M_CFG1);
      putreg32(0, VL_ROT);
    }

  putreg32(epic_scale_x, VL_SCALE_RATIO_H);
  putreg32(epic_scale_y, VL_SCALE_RATIO_V);
  putreg32(scale_init_x, VL_SCALE_INIT_CFG1);
  putreg32(scale_init_y, VL_SCALE_INIT_CFG2);

  putreg32(L_ACTIVE | ((uint32_t)j->src_stride << 16) |
           (pixel_alpha ? L_PIXEL_ALPHA : L_GLOBAL_ALPHA) |
           ((uint32_t)j->opacity << 5) | g_format[j->op],
           VL_CFG);

  putreg32(0, AHB_CTRL);
  putreg32(out_addr, AHB_MEM);
  putreg32((uint32_t)(j->dst_stride - out_w * 2), AHB_STRIDE);

  uint16_t *save_left = g_scratch;
  uint16_t *save_right = g_scratch + out_h;
  if (pad_left)
    {
      const uint8_t *row = (const uint8_t *)out_addr;
      for (int y = 0; y < out_h; y++, row += j->dst_stride)
        {
          save_left[y] = *(const uint16_t *)row;
        }
    }
  if (pad_right)
    {
      const uint8_t *row = (const uint8_t *)out_addr + (size_t)(out_w - 1) * 2u;
      for (int y = 0; y < out_h; y++, row += j->dst_stride)
        {
          save_right[y] = *(const uint16_t *)row;
        }
    }

  uint32_t out_pixels = (uint32_t)out_w * (uint32_t)out_h;
  ret = run_engine(out_pixels >= 512u);

  if (pad_left)
    {
      uint8_t *row = (uint8_t *)out_addr;
      for (int y = 0; y < out_h; y++, row += j->dst_stride)
        {
          *(uint16_t *)row = save_left[y];
        }
    }
  if (pad_right)
    {
      uint8_t *row = (uint8_t *)out_addr + (size_t)(out_w - 1) * 2u;
      for (int y = 0; y < out_h; y++, row += j->dst_stride)
        {
          *(uint16_t *)row = save_right[y];
        }
    }
  if (ret < 0)
    {
      reset_engine();
      g_stats.faults++;
      __atomic_store_n(&g_stats.mode, SF57_EPIC_SW, __ATOMIC_RELAXED);
    }
  else
    {
      g_stats.direct++;
      g_stats.transforms++;
      g_stats.transform_pixels += out_pixels;
    }

out:
  nxmutex_unlock(&g_lock);
  return ret;
}

enum sf57_epic_mode_e sf57_epic_getmode(void)
{
  return __atomic_load_n(&g_stats.mode, __ATOMIC_RELAXED);
}

void sf57_epic_getstats(struct sf57_epic_stats_s *stats)
{
  nxmutex_lock(&g_lock);
  *stats = g_stats;
  nxmutex_unlock(&g_lock);
}

void sf57_epic_reset_stats(void)
{
  nxmutex_lock(&g_lock);
  enum sf57_epic_mode_e mode = g_stats.mode;
  memset(&g_stats, 0, sizeof(g_stats));
  g_stats.mode = mode;
  nxmutex_unlock(&g_lock);
}

int sf57_epic_setmode(enum sf57_epic_mode_e mode)
{
  if ((unsigned int)mode > SF57_EPIC_FULL)
    {
      return -EINVAL;
    }

  int ret = nxmutex_lock(&g_lock);
  if (ret == 0)
    {
      __atomic_store_n(&g_stats.mode, mode, __ATOMIC_RELAXED);
      nxmutex_unlock(&g_lock);
    }

  return ret;
}
