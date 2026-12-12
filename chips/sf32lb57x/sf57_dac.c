/* SPDX-License-Identifier: Apache-2.0 */
/* SF32LB57x HCPU AUDCODEC DAC0, mono signed PCM via the APB DMA port.
 * Clock profiles and analogue sequencing follow SiFli SDK 2.5.2
 * drv_audcodec_m.c and bf0_hal_audcodec_m.c (SF32LB57X, AVDD33_AUD).
 */

#include <nuttx/config.h>
#include <nuttx/clock.h>
#include <nuttx/irq.h>
#include <nuttx/signal.h>
#include <nuttx/spinlock.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#include "arm_internal.h"
#include "sf57_regs.h"
#include "sf57_audio_hw.h"

#define PMUC_HXT_CR1       0x500ca06cu
#define HXT_BUF_AUDIO      (1u << 8)
#define RCC_AUDCODEC       (1u << 19)
#define RCC_ECR2           (SF57_RCC + 0x1c)

#define CODEC(off)         (0x50088000u + (off))
#define CODEC_CFG          CODEC(0x04)
#define CODEC_IRQ          CODEC(0x08)
#define CODEC_IRQ_MASK     CODEC(0x0c)
#define DAC_CFG            CODEC(0x10)
#define DAC_CH0            CODEC(0x30)
#define DAC_CH0_EXT        CODEC(0x34)
#define DAC_CH0_ENTRY      CODEC(0x50)
#define DAC_CH0_DEBUG      CODEC(0x58)
#define BG_CFG0            CODEC(0x74)
#define BG_CFG1            CODEC(0x78)
#define BG_CFG2            CODEC(0x7c)
#define REFGEN_CFG         CODEC(0x80)
#define PLL_CFG0           CODEC(0x84)
#define PLL_CFG1           CODEC(0x88)
#define PLL_CFG2           CODEC(0x8c)
#define PLL_CFG3           CODEC(0x90)
#define PLL_CFG4           CODEC(0x94)
#define PLL_CFG5           CODEC(0x98)

/* Use the SF32LB57x CMSIS/SVD layout. Offset 0xc0 in the preliminary
 * manual actually addresses ADC2_CFG2 on this part.
 */

#define DAC1_CFG           CODEC(0xd4)
#define CODEC_ADC_EN       (1u << 0)
#define CODEC_DAC_EN       (1u << 1)
#define CODEC_DAC_TEST     (1u << 2)
#define DAC_IRQS           7u
#define DAC_APB            (1u << 4)
#define DAC_RESET          (1u << 6)
#define DAC_XTAL_DIV1      (1u << 8)
#define CH0_ENABLE         (1u << 0)
#define CH0_MUTE           (1u << 1)
#define CH0_DEM            (2u << 2)
#define CH0_DMA            (1u << 7)
#define CH0_GAIN_M6DB      (5u << 8) /* -36 + 6 * 5 dB */
#define CH0_PCM16          (1u << 16)
#define CH0_SINC           (0x14du << 17)
#define DEBUG_BYPASS       (1u << 16)
#define DEBUG_SILENCE      0xffu

#define BG_EN              (1u << 0)
#define REF_EN             (1u << 0)
#define REF_CHOP           (1u << 1)
#define REF_LOW_POWER      (1u << 4)
#define REF_LOW_VOLTAGE    (1u << 5)
#define PLL_ICP_MASK       (31u << 6)
#define PLL_ANA_EN         (1u << 15)
#define PLL_VCO_EN         (1u << 27)
#define PLL_IARY_EN        (1u << 28)
#define PLL_POWER          (PLL_ANA_EN | PLL_VCO_EN | PLL_IARY_EN)
#define PLL_RSTB           (1u << 8)
#define PLL_DIG_EN         (1u << 13)
#define PLL_SDM_EN         (1u << 30)
#define CLK_CHOP_DAC       (1u << 5)
#define CLK_DAC            (1u << 11)
#define CLK_DAC_9M6        (1u << 12)
#define CLK_DAC_SRC_MASK   (3u << 13)
#define CLK_DIG_DIVB_MASK  (3u << 18)
#define CLK_DIG_EN         (1u << 25)
#define CLK_CHOP_BG        (1u << 7)
#define CLK_CHOP_REF       (1u << 15)

#define DAC_OS_EN          (1u << 0)
#define DAC_SHORT          (1u << 12)
#define DAC_LOW_POWER      (1u << 14)
#define DAC_AMP_EN         (1u << 21)
#define DAC_VCM_EN         (1u << 22)
#define DAC_ANALOG_EN      (1u << 23)

static bool g_prepared;
static bool g_gate_codec;
static bool g_gate_buffer;

static uint32_t dac_now_us(void)
{
  struct timespec now;

  clock_systime_timespec(&now);
  return (uint32_t)now.tv_sec * USEC_PER_SEC + now.tv_nsec / NSEC_PER_USEC;
}

/* Analog settling must not depend on HCLK. Sleep for long intervals,
 * then cover any shortfall from an interrupted sleep or tick rounding.
 */

static void dac_delay(uint32_t us)
{
  uint32_t start = dac_now_us();

  if (us >= 100)
    {
      nxsig_usleep(us);
    }

  while ((uint32_t)(dac_now_us() - start) <= us)
    {
    }
}

static void dac_release_clocks(void)
{
  if (g_gate_codec)
    {
      putreg32(RCC_AUDCODEC, RCC_ECR2);
    }

  if (g_gate_buffer)
    {
      modifyreg32(PMUC_HXT_CR1, HXT_BUF_AUDIO, 0);
    }
}

static void dac_power_up(uint32_t dac_clock)
{
  /* Continuous bandgap, 2.2 V reference, RC filter and amplifier on.
   * Stop both sample-clock phases to avoid clicks.
   */

  putreg32(BG_EN | (12u << 2) | (1u << 8) | (4u << 9) | (1u << 12),
           BG_CFG0);
  putreg32(0, BG_CFG1);
  putreg32(0, BG_CFG2);
  dac_delay(100);

  /* The XTAL profiles still power the codec's PLL bias and digital
   * clock tree. Neither DAC clock mux selects the fractional PLL.
   */

  modifyreg32(PLL_CFG0, PLL_ICP_MASK, PLL_POWER | (3u << 6));
  modifyreg32(PLL_CFG2, 0, PLL_DIG_EN);
  modifyreg32(PLL_CFG3, 0, PLL_SDM_EN);
  modifyreg32(PLL_CFG4, CLK_DIG_DIVB_MASK, CLK_DIG_EN | (2u << 18));
  putreg32(3u | (1u << 4) | (3u << 8) | (6u << 11), PLL_CFG1);
  dac_delay(50);

  modifyreg32(REFGEN_CFG, REF_CHOP | REF_LOW_POWER | REF_LOW_VOLTAGE,
              REF_EN);
  modifyreg32(PLL_CFG5, 0, CLK_CHOP_BG | CLK_CHOP_REF);
  dac_delay(2000);

  modifyreg32(PLL_CFG4, CLK_DAC_SRC_MASK | CLK_DAC_9M6,
              CLK_DAC | CLK_CHOP_DAC | dac_clock);
  modifyreg32(PLL_CFG2, PLL_RSTB, 0);
  dac_delay(100);
  modifyreg32(PLL_CFG2, 0, PLL_RSTB);

  /* Keep the output shorted until VCM, amplifier and offset DAC settle. */

  modifyreg32(DAC1_CFG, DAC_LOW_POWER | DAC_OS_EN, DAC_SHORT | DAC_VCM_EN);
  dac_delay(5);
  modifyreg32(DAC1_CFG, 0, DAC_AMP_EN);
  dac_delay(1);
  modifyreg32(DAC1_CFG, 0, DAC_OS_EN);
  dac_delay(10);
  modifyreg32(DAC1_CFG, 0, DAC_ANALOG_EN);
  dac_delay(10);
  modifyreg32(DAC1_CFG, DAC_SHORT, 0);
}

int sf57_dac_prepare(unsigned int rate)
{
  irqstate_t flags;
  uint32_t osr;
  uint32_t dac_clock = 0;

  /* codec_dac_clk_config_xtal. OSR is encoded, not a literal divider. */

  switch (rate)
    {
      case 8000:                          /* 9.6 MHz / 1200 */
        dac_clock = CLK_DAC_9M6;
        osr = 8;
        break;
      case 16000:                         /* 4.8 MHz / 300 */
        osr = 4;
        break;
      case 32000:                         /* 4.8 MHz / 150 */
        osr = 1;
        break;
      case 48000:                         /* 4.8 MHz / 100 */
        osr = 0;
        break;
      default:
        return -EINVAL;
    }

  flags = enter_critical_section();
  if (g_prepared)
    {
      leave_critical_section(flags);
      return -EBUSY;
    }

  g_gate_buffer = !(getreg32(PMUC_HXT_CR1) & HXT_BUF_AUDIO);
  g_gate_codec = !(getreg32(SF57_RCC_ENR2) & RCC_AUDCODEC);
  modifyreg32(PMUC_HXT_CR1, 0, HXT_BUF_AUDIO);
  putreg32(RCC_AUDCODEC, SF57_RCC_ESR2);

  /* The reference and clock tree are shared with the codec ADC. */

  if ((getreg32(CODEC_CFG) & (CODEC_ADC_EN | CODEC_DAC_EN)) ||
      (getreg32(PLL_CFG0) & PLL_ANA_EN))
    {
      dac_release_clocks();
      leave_critical_section(flags);
      return -EBUSY;
    }

  g_prepared = true;
  leave_critical_section(flags);

  /* Reset just the DAC FIFO and filters. Leave the external amplifier
   * and the DMA channel to the upper layer. Ramp at zero crossings.
   */

  modifyreg32(CODEC_CFG, CODEC_DAC_TEST, 0);
  modifyreg32(CODEC_IRQ_MASK, DAC_IRQS, 0);
  putreg32(DAC_RESET | DAC_XTAL_DIV1 | DAC_APB | osr, DAC_CFG);
  putreg32(DAC_XTAL_DIV1 | DAC_APB | osr, DAC_CFG);
  putreg32(CH0_ENABLE | CH0_MUTE | CH0_DEM | CH0_GAIN_M6DB |
           CH0_PCM16 | CH0_SINC, DAC_CH0);
  putreg32(7u | (2u << 3), DAC_CH0_EXT);
  putreg32(DEBUG_BYPASS | DEBUG_SILENCE, DAC_CH0_DEBUG);
  dac_power_up(dac_clock);
  return OK;
}

void sf57_dac_enable(void)
{
  if (g_prepared)
    {
      putreg32(DAC_IRQS, CODEC_IRQ);
      modifyreg32(DAC_CH0, 0, CH0_DMA);
      modifyreg32(CODEC_CFG, 0, CODEC_DAC_EN);
      modifyreg32(DAC_CH0, CH0_MUTE, 0);
      putreg32(DEBUG_SILENCE, DAC_CH0_DEBUG);
    }
}

void sf57_dac_disable(void)
{
  if (g_prepared)
    {
      modifyreg32(DAC_CH0, CH0_DMA, CH0_MUTE);
      putreg32(DEBUG_BYPASS | DEBUG_SILENCE, DAC_CH0_DEBUG);
      modifyreg32(CODEC_CFG, CODEC_DAC_EN, 0);
    }
}

void sf57_dac_shutdown(void)
{
  if (!g_prepared)
    {
      return;
    }

  sf57_dac_disable();
  modifyreg32(DAC1_CFG, 0, DAC_SHORT);
  dac_delay(10);
  modifyreg32(DAC1_CFG, DAC_ANALOG_EN, 0);
  dac_delay(10);
  modifyreg32(DAC1_CFG, DAC_VCM_EN, 0);
  dac_delay(10);
  modifyreg32(DAC1_CFG, DAC_AMP_EN | DAC_OS_EN, 0);
  modifyreg32(DAC_CH0, CH0_ENABLE, 0);
  modifyreg32(PLL_CFG4, CLK_DAC | CLK_CHOP_DAC | CLK_DIG_EN, 0);
  modifyreg32(PLL_CFG5, CLK_CHOP_BG | CLK_CHOP_REF, 0);
  modifyreg32(PLL_CFG0, PLL_POWER, 0);
  modifyreg32(PLL_CFG2, PLL_DIG_EN, 0);
  modifyreg32(PLL_CFG3, PLL_SDM_EN, 0);
  modifyreg32(REFGEN_CFG, REF_EN, 0);
  modifyreg32(BG_CFG0, BG_EN, 0);
  dac_release_clocks();
  g_prepared = false;
}

uintptr_t sf57_dac_fifo(void)
{
  /* APB PCM16 packs two samples in one 32-bit word, earliest in [15:0]. */

  return DAC_CH0_ENTRY;
}

unsigned int sf57_dac_drq(void)
{
  return 41; /* HCPU DMAC1, AUDCODEC_DAC0 */
}
