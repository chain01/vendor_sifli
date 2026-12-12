/* SPDX-License-Identifier: Apache-2.0 */

#include <nuttx/config.h>
#include <nuttx/arch.h>
#include <nuttx/irq.h>
#include <nuttx/spinlock.h>

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#include "sf57_iochip.h"
#include "sf57_audio_hw.h"

/* SF32LB57x PDM1 uses the two half-band filters and register layout
 * in SiFli's sf32lb57x/pdm.h. Older LPF variants have a different FIFO.
 */

#define PDM_BASE            0x5009a000u
#define PDM_CFG0            (PDM_BASE + 0x00)
#define PDM_SINC_CFG        (PDM_BASE + 0x08)
#define PDM_COMP_FLT_CFG    (PDM_BASE + 0x0c)
#define PDM_HPF_CFG         (PDM_BASE + 0x10)
#define PDM_PGA_CFG         (PDM_BASE + 0x14)
#define PDM_HBF_CFG         (PDM_BASE + 0x18)
#define PDM_FIFO_CFG        (PDM_BASE + 0x1c)
#define PDM_DATA_L          (PDM_BASE + 0x20)
#define PDM_INT_MSK         (PDM_BASE + 0x30)
#define PDM_INT_CLR         (PDM_BASE + 0x34)

#define PDM_CORE_EN         (1u << 0)
#define PDM_CLK_DIV(n)      ((n) << 2)
#define PDM_LEFT_EN         (1u << 9)
#define PDM_RIGHT_EN        (1u << 10)
#define PDM_STEREO_EN       (1u << 11)
#define PDM_SINC_RATE_MASK  0xffu
#define PDM_SINC_ORDER4     (1u << 8)
#define PDM_COMP_COEFF4     (1u << 0)
#define PDM_HPF_RUN         (1u << 5)
#define PDM_HBF1_GAIN       (1u << 0)
#define PDM_HBF2_BYPASS     (1u << 3)
#define PDM_FIFO_COMBINE    (1u << 0)
#define PDM_FIFO_16BIT      (1u << 1)
#define PDM_MASK_DMA_R      (1u << 6)
#define PDM_MASK_DMA_L      (1u << 7)
#define PDM_OVERRUN_BOTH    3u
#define PDM_DRQ_L           36u

#define PDM_RCC_RSTR1       (SF57_RCC + 0x00)
#define PDM_RCC_ECR1        (SF57_RCC + 0x18)
#define PDM_RCC_PDM1        (1u << 25)
#ifdef CONFIG_SF57_LCD_AUDIO
#  define PDM_CLK_PIN       56u
#  define PDM_DATA_PIN      55u
#else
#  define PDM_CLK_PIN       55u
#  define PDM_DATA_PIN      56u
#endif
#define PDM_CLK_FUNC        151u
#define PDM_DATA_FUNC       153u
#define PDM_GAIN_12DB       ((12u + 15u) * 2u) /* -15 dB + 0.5 dB/step */

static bool g_pdm_prepared;

static void pdm_release(void)
{
  /* Also handle rollback before the DMA engine was started. */

  modifyreg32(PDM_CFG0, PDM_CORE_EN, 0);
  sf57_pinmux_set_input(PDM_CLK_PIN);
  sf57_pinmux_set_input(PDM_DATA_PIN);
  sf57_pinmux_set_fixed(PDM_CLK_PIN, 0, 0);
  sf57_pinmux_set_fixed(PDM_DATA_PIN, 0, 0);
  putreg32(PDM_RCC_PDM1, PDM_RCC_ECR1);
  g_pdm_prepared = false;
}

int sf57_pdm_prepare(unsigned int rate)
{
  irqstate_t flags;
  uint32_t div;
  uint32_t sinc;
  uint32_t hbf;
  uint32_t comp;
  int ret;

  /* UM5701 table 11-1. CLK_SEL=0 selects HXT48 / 5 independently of
   * the speaker PLL. Each enabled half-band filter decimates by two.
   */

  switch (rate)
    {
      case 8000:
      case 16000:
        div = 4;
        sinc = 75;
        comp = 0;
        hbf = PDM_HBF1_GAIN | (rate == 16000 ? PDM_HBF2_BYPASS : 0);
        break;

      case 32000:
      case 48000:
        div = rate == 32000 ? 6 : 4;
        sinc = 25 | PDM_SINC_ORDER4;
        comp = PDM_COMP_COEFF4;
        hbf = PDM_HBF2_BYPASS;
        break;

      default:
        return -EINVAL;
    }

  flags = enter_critical_section();
  if (g_pdm_prepared)
    {
      leave_critical_section(flags);
      return -EBUSY;
    }

  /* Reset only PDM1 to discard any partial frame from the last stream. */

  putreg32(PDM_RCC_PDM1 | SF57_RCC_PINMUX, SF57_RCC_ESR1);
  modifyreg32(PDM_RCC_RSTR1, 0, PDM_RCC_PDM1);
  modifyreg32(PDM_RCC_RSTR1, PDM_RCC_PDM1, 0);
  putreg32(PDM_OVERRUN_BOTH, PDM_INT_MSK);
  putreg32(PDM_CLK_DIV(div) | PDM_LEFT_EN | PDM_RIGHT_EN | PDM_STEREO_EN,
           PDM_CFG0);
  modifyreg32(PDM_SINC_CFG, PDM_SINC_RATE_MASK | PDM_SINC_ORDER4, sinc);
  putreg32(comp, PDM_COMP_FLT_CFG);
  putreg32(hbf, PDM_HBF_CFG);
  putreg32(PDM_HPF_RUN | 7u, PDM_HPF_CFG);
  putreg32(PDM_GAIN_12DB | (PDM_GAIN_12DB << 7), PDM_PGA_CFG);

  /* Native edge order, no swap. Each DATA_L word holds MIC1 (left)
   * in bits 15:0 and MIC2 (right) in bits 31:16, both signed PCM.
   */

  putreg32(PDM_FIFO_COMBINE | PDM_FIFO_16BIT | PDM_MASK_DMA_R |
           PDM_MASK_DMA_L, PDM_FIFO_CFG);
  ret = sf57_pinmux_set_freeio(PDM_DATA_PIN, PDM_DATA_FUNC, SF57_PULLDOWN);
  if (ret == OK)
    {
      ret = sf57_pinmux_set_freeio(PDM_CLK_PIN, PDM_CLK_FUNC, 0);
    }

  if (ret < 0)
    {
      pdm_release();
    }
  else
    {
      g_pdm_prepared = true;
    }

  leave_critical_section(flags);
  return ret;
}

void sf57_pdm_enable(void)
{
  irqstate_t flags = enter_critical_section();

  if (g_pdm_prepared)
    {
      putreg32(PDM_OVERRUN_BOTH, PDM_INT_CLR);
      modifyreg32(PDM_FIFO_CFG, PDM_MASK_DMA_L, 0);
      modifyreg32(PDM_CFG0, 0, PDM_CORE_EN);
    }

  leave_critical_section(flags);
}

void sf57_pdm_disable(void)
{
  irqstate_t flags = enter_critical_section();

  if (g_pdm_prepared)
    {
      modifyreg32(PDM_FIFO_CFG, 0, PDM_MASK_DMA_L);
      modifyreg32(PDM_CFG0, PDM_CORE_EN, 0);
    }

  leave_critical_section(flags);
}

void sf57_pdm_shutdown(void)
{
  irqstate_t flags = enter_critical_section();

  if (g_pdm_prepared)
    {
      pdm_release();
    }

  leave_critical_section(flags);
}

uintptr_t sf57_pdm_fifo(void)
{
  return PDM_DATA_L;
}

unsigned int sf57_pdm_drq(void)
{
  return PDM_DRQ_L;
}
