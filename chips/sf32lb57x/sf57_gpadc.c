/* SPDX-License-Identifier: Apache-2.0 */
/* SF32LB57x HCPU GPADC. The board keys, ADC scans and RF calibration
 * share the converter. Only the short FIFO handoff needs IRQ exclusion.
 */

#include <nuttx/config.h>
#include <nuttx/arch.h>
#include <nuttx/mutex.h>
#include <arch/chip/sf57_adc.h>
#ifdef CONFIG_SF57_GPADC
#  include <nuttx/analog/adc.h>
#  include <nuttx/analog/ioctl.h>
#endif
#include "sf57_iochip.h"
#define __IO volatile
#include "radio/gpadc.h"
#include "radio/hpsys_cfg.h"
#undef __IO

#define GPADC           ((GPADC_TypeDef *)0x500b2000u)
#define HPSYS_CFG       ((HPSYS_CFG_TypeDef *)0x5000b000u)
#define ANAU            ((uintptr_t)&HPSYS_CFG->ANAU_CR)
#define RCC_GPADC       (1u << 22)
#define KEY_CHANNEL     6u
#define VBAT_CHANNEL    11u
#define ADC_CHANNELS    12u
#define ADC_FIRST_PIN   28u
#define ADC_ANALOG      0x0fu
#define ADC_SLOT(ch)    (GPADC_ADC_SLOT0_REG_SLOT_EN | \
                         ((ch) << GPADC_ADC_SLOT0_REG_PCHNL_SEL_Pos))

static mutex_t g_lock = NXMUTEX_INITIALIZER;
static bool g_powered;
static bool g_keys;

static void adc_powerup(void)
{
  if (g_powered) return;
  putreg32(RCC_GPADC, SF57_RCC_ESR2);

  /* EN_BG is also used by the clock tree and TSEN. Never clear it. */

  modifyreg32(ANAU, 0, HPSYS_CFG_ANAU_CR_EN_BG);

  /* Fixed 48 MHz clock. The width fields encode cycles minus one.
   * Reuse slot zero and preserve the analog trim fields.
   */

  GPADC->ADC_CTRL_REG = GPADC_ADC_CTRL_REG_UNSIGNED_RSLT |
                        (8u << GPADC_ADC_CTRL_REG_INIT_TIME_Pos) |
                        (3u << GPADC_ADC_CTRL_REG_DATA_SAMP_DLY_Pos);
  GPADC->ADC_CTRL_REG2 = (94u << GPADC_ADC_CTRL_REG2_SAMP_WIDTH_Pos) |
                         (99u << GPADC_ADC_CTRL_REG2_CONV_WIDTH_Pos);
  for (unsigned i = 1; i < ADC_CHANNELS; i++)
    {
      putreg32(0, (uintptr_t)&GPADC->ADC_SLOT0_REG + i * sizeof(uint32_t));
    }

  GPADC->ADC_SLOT0_REG = ADC_SLOT(KEY_CHANNEL);
  GPADC->ADC_CFG_REG1 = (GPADC->ADC_CFG_REG1 &
                         ~(GPADC_ADC_CFG_REG1_ANAU_GPADC_EN_V18 |
                           GPADC_ADC_CFG_REG1_ANAU_GPADC_P_INT_EN |
                           GPADC_ADC_CFG_REG1_ANAU_GPADC_VSP |
                           GPADC_ADC_CFG_REG1_ANAU_GPADC_MUTE)) |
                         GPADC_ADC_CFG_REG1_ANAU_GPADC_SE |
                         GPADC_ADC_CFG_REG1_ANAU_GPADC_LDOREF_EN |
                         (2u << GPADC_ADC_CFG_REG1_ANAU_GPADC_VSP_Pos);
  GPADC->ADC_CFG_REG2 |= GPADC_ADC_CFG_REG2_ANAU_GPADC_LDO_SW_EN;
  up_udelay(200);
  GPADC->ADC_CTRL_REG |= GPADC_ADC_CTRL_REG_FRC_EN_ADC;
  up_udelay(200);
  g_powered = true;
}

static void adc_powerdown(void)
{
  GPADC->ADC_CTRL_REG = GPADC_ADC_CTRL_REG_ADC_STOP;
  GPADC->GPADC_IRQ = GPADC_GPADC_IRQ_GPADC_ICR;
  GPADC->ADC_CFG_REG2 &= ~GPADC_ADC_CFG_REG2_ANAU_GPADC_LDO_SW_EN;
  GPADC->ADC_CFG_REG1 &= ~GPADC_ADC_CFG_REG1_ANAU_GPADC_LDOREF_EN;
  g_powered = false;
}

static int adc_convert(void)
{
  GPADC->GPADC_IRQ = GPADC_GPADC_IRQ_GPADC_ICR;
  GPADC->ADC_CTRL_REG |= GPADC_ADC_CTRL_REG_ADC_START;
  for (unsigned i = 0; i < 100; i++)
    {
      if (GPADC->GPADC_IRQ & GPADC_GPADC_IRQ_GPADC_IRSR)
        {
          int raw = GPADC->ADC_RDATA0 & 0xfffu;
          GPADC->GPADC_IRQ = GPADC_GPADC_IRQ_GPADC_ICR;
          return raw;
        }

      up_udelay(2);
    }

  adc_powerdown();
  return -ETIMEDOUT;
}

#ifdef SF57_ADC_KEYS
void sf57_gpadc_key_init(void)
{
  if (nxmutex_lock(&g_lock) < 0) return;
  putreg32(SF57_RCC_PINMUX, SF57_RCC_ESR1);
  putreg32(SF57_GPIO_CLOCK, SF57_RCC_ESR2);
  sf57_gpio_drive(34, false);
  modifyreg32(SF57_PIN_PA(34), 0x7ffu, ADC_ANALOG);
  g_keys = true;
  adc_powerup();
  nxmutex_unlock(&g_lock);
}

int sf57_gpadc_key_read(void)
{
  int ret = nxmutex_lock(&g_lock);
  if (ret < 0) return ret;
  adc_powerup();
  ret = adc_convert(); /* Discard possible residual charge from VBAT/RF. */
  if (ret >= 0) ret = adc_convert();
  nxmutex_unlock(&g_lock);
  return ret;
}
#endif

#ifdef SF57_ADC_SHARED_RF
/* The radio uses the same ATE bank and the ADC's internal test input.
 * Preserve the software trigger and slot on both success and timeout.
 */

static uint32_t g_saved[5];

int sf57_adc_rf_acquire(void)
{
  int ret = nxmutex_lock(&g_lock);
  if (ret < 0) return ret;
  putreg32(RCC_GPADC, SF57_RCC_ESR2);
  g_saved[0] = GPADC->ADC_CFG_REG1;
  g_saved[1] = GPADC->ADC_CFG_REG2;
  g_saved[2] = GPADC->ADC_CTRL_REG;
  g_saved[3] = GPADC->ADC_CTRL_REG2;
  g_saved[4] = GPADC->ADC_SLOT0_REG;
  GPADC->ADC_CTRL_REG = 0;
  GPADC->ADC_SLOT0_REG = 0;
  GPADC->GPADC_IRQ = GPADC_GPADC_IRQ_GPADC_ICR;
  return OK;
}

void sf57_adc_rf_release(void)
{
  GPADC->ADC_CTRL_REG = GPADC_ADC_CTRL_REG_ADC_STOP;
  GPADC->GPADC_IRQ = GPADC_GPADC_IRQ_GPADC_ICR;
  GPADC->ADC_CFG_REG1 = g_saved[0];
  GPADC->ADC_CFG_REG2 = g_saved[1];
  GPADC->ADC_SLOT0_REG = g_saved[4];
  GPADC->ADC_CTRL_REG2 = g_saved[3];
  GPADC->ADC_CTRL_REG = g_saved[2] & ~(GPADC_ADC_CTRL_REG_ADC_START |
                                       GPADC_ADC_CTRL_REG_ADC_STOP);
  nxmutex_unlock(&g_lock);
}
#endif

#ifdef CONFIG_SF57_GPADC
#define ADC_MASK       CONFIG_SF57_GPADC_CHANMASK
#define EFUSE_BASE     0x5000c000u

#if ADC_MASK <= 0 || ADC_MASK > 0xfff
#  error "SF57_GPADC_CHANMASK must select at least one of channels 0..11"
#endif

/* Linear interpolation: mV = (raw * slope - zero) / divisor.
 * The VBAT divider is calibrated at one additional known voltage.
 */

struct calibration_s
{
  int32_t slope;
  int32_t zero;
  int32_t divisor;
  int32_t battery_mv;
  int32_t battery_ref;
  bool valid;
};

static struct calibration_s g_cal;
static FAR const struct adc_callback_s *g_callback;

static void read_calibration(void)
{
  /* Same read-only ATE bank 1 operation as sf57_clock.c. Layout from
   * SiFli bf0_sys_cfg_sf32lb57x.c BSP_CONFIG_get(FACTORY_CFG_ID_ADC).
   */

  putreg32(1u << 11, SF57_RCC_ESR1);
  putreg32(1, EFUSE_BASE + 8);
  putreg32(1u << 2, EFUSE_BASE);
  putreg32((1u << 2) | 1u, EFUSE_BASE);
  for (unsigned i = 0; i < 1000; i++)
    {
      if (getreg32(EFUSE_BASE + 8) & 1) break;
      up_udelay(1);
    }

  if (!(getreg32(EFUSE_BASE + 8) & 1)) return;
  putreg32(1, EFUSE_BASE + 8);
  if (!(getreg32(EFUSE_BASE + 0x50) & 255)) return;
  uint32_t a = getreg32(EFUSE_BASE + 0x54);
  uint32_t b = getreg32(EFUSE_BASE + 0x58);
  int lo = a & 0xfff;
  int low_mv = ((a >> 12) & 31) * 100;
  int hi = (a >> 17) & 0xfff;
  int high_mv = ((a >> 29) | ((b & 3) << 3)) * 100;
  int battery_raw = (b >> 2) & 0xfff;
  int battery_mv = ((b >> 14) & 63) * 100;
  if (!lo || hi <= lo || !low_mv || high_mv <= low_mv ||
      !battery_raw || !battery_mv) return;

  int dv = high_mv - low_mv;
  int dr = hi - lo;
  int zero = lo * dv - low_mv * dr;
  int ref = battery_raw * dv - zero;

  /* Reject corrupt trims rather than extrapolating a near-zero span. */

  if (zero < 0 || dv * 2 < dr || dv > dr * 2 ||
      ref <= 0 || battery_mv * dr < ref || battery_mv * dr > ref * 4)
    return;

  g_cal = (struct calibration_s){dv, zero, dr, battery_mv, ref, true};
}

bool sf57_adc_calibrated(unsigned int channel)
{
  return channel < ADC_CHANNELS && g_cal.valid;
}

int sf57_adc_raw_to_mv(unsigned int channel, unsigned int raw)
{
  if (channel >= ADC_CHANNELS || raw > 4095) return -EINVAL;
  int scale = g_cal.valid ? g_cal.slope : 1068;
  int zero = g_cal.valid ? g_cal.zero : 822 * 1068;
  int divisor = g_cal.valid ? g_cal.divisor : 1000;
  int64_t value = (int)raw * scale - zero;
  if (value <= 0) return 0;
  if (channel == VBAT_CHANNEL)
    {
      value *= g_cal.valid ? g_cal.battery_mv : 201;
      divisor = g_cal.valid ? g_cal.battery_ref : 100000;
    }

  return (int)((value + divisor / 2) / divisor);
}

static int adc_sample(unsigned ch)
{
  bool battery = ch == VBAT_CHANNEL;
  unsigned pin = ADC_FIRST_PIN + ch;
  uint32_t saved;
  int ret;

  if (battery)
    {
      saved = getreg32(ANAU) & HPSYS_CFG_ANAU_CR_EN_VBAT_MON;
      modifyreg32(ANAU, 0, HPSYS_CFG_ANAU_CR_EN_VBAT_MON);
      up_udelay(200);
    }
  else
    {
      /* A static mask authorizes only these pins. Reject active outputs,
       * interrupt inputs and other peripherals. The USB data pads also
       * use the analog function, so check them explicitly.
       */

#if defined(CONFIG_SF57_USBDEV) && defined(CONFIG_USBDEV)
      if (pin == 35 || pin == 36) return -EBUSY;
#endif
      uintptr_t bank = sf57_bank(pin);
      saved = getreg32(SF57_PIN_PA(pin));
      if (((saved & 0xffu) != 0 && (saved & 0xffu) != ADC_ANALOG) ||
          ((getreg32(bank + 0x10) | getreg32(bank + 0x1c)) & sf57_bit(pin)))
        return -EBUSY;
      modifyreg32(SF57_PIN_PA(pin), 0x7ffu, ADC_ANALOG);
    }

  GPADC->ADC_SLOT0_REG = ADC_SLOT(ch);
  ret = adc_convert(); /* Discard the first conversion after switching. */
  if (ret >= 0) ret = adc_convert();
  if (battery)
    {
      modifyreg32(ANAU, HPSYS_CFG_ANAU_CR_EN_VBAT_MON, saved);
    }
  else
    {
      putreg32(saved, SF57_PIN_PA(pin));
    }

  return ret;
}

static int adc_scan(FAR struct adc_dev_s *dev)
{
  uint8_t channels[ADC_CHANNELS];
  uint32_t values[ADC_CHANNELS];
  unsigned n = 0;
  int ret = nxmutex_lock(&g_lock);
  if (ret < 0) return ret;
  putreg32(SF57_RCC_PINMUX, SF57_RCC_ESR1);
  putreg32(SF57_GPIO_CLOCK, SF57_RCC_ESR2);
  adc_powerup();
  for (unsigned ch = 0; ch < ADC_CHANNELS; ch++)
    {
      if (!(ADC_MASK & (1u << ch))) continue;
      ret = adc_sample(ch);
      if (ret < 0) break;
      channels[n] = ch;
      values[n++] = ret;
    }

  GPADC->ADC_SLOT0_REG = ADC_SLOT(KEY_CHANNEL);
  if (!g_keys && g_powered) adc_powerdown();
  if (ret >= 0)
    {
      /* Queue only complete scans. adc_read() uses this same spinlock. */

      irqstate_t flags = spin_lock_irqsave(&dev->ad_spinlock);
      ret = g_callback->au_receive_batch(dev, channels, values, n);
      spin_unlock_irqrestore(&dev->ad_spinlock, flags);
    }

  nxmutex_unlock(&g_lock);
  return ret;
}

static int adc_bind(FAR struct adc_dev_s *dev,
                    FAR const struct adc_callback_s *callback)
{
  if (!callback || !callback->au_receive_batch) return -EINVAL;
  g_callback = callback;
  return OK;
}

static int adc_setup(FAR struct adc_dev_s *dev)
{
  return OK; /* Power and pinmux are managed by each synchronous scan. */
}

static void adc_idle(FAR struct adc_dev_s *dev)
{
  /* Reset and last close must not disrupt an active board-key reader. */
}

static void adc_rxint(FAR struct adc_dev_s *dev, bool enable)
{
  /* Software-triggered conversions run in the caller's thread. */
}

static int adc_ioctl(FAR struct adc_dev_s *dev, int cmd, unsigned long arg)
{
  switch (cmd)
    {
      case ANIOC_GET_NCHANNELS:
        return __builtin_popcount(ADC_MASK);
      case ANIOC_TRIGGER:
        return adc_scan(dev);
      default:
        return -ENOTTY;
    }
}

static const struct adc_ops_s g_ops =
{
  .ao_bind = adc_bind,
  .ao_reset = adc_idle,
  .ao_setup = adc_setup,
  .ao_shutdown = adc_idle,
  .ao_rxint = adc_rxint,
  .ao_ioctl = adc_ioctl
};

static struct adc_dev_s g_dev =
{
  .ad_ops = &g_ops,
  .ad_recv.af_fifosize = CONFIG_ADC_FIFOSIZE > ADC_CHANNELS ?
                         CONFIG_ADC_FIFOSIZE : ADC_CHANNELS + 1
};

int sf57_adc_initialize(void)
{
  int ret = nxmutex_lock(&g_lock);
  if (ret < 0) return ret;
  read_calibration();
  nxmutex_unlock(&g_lock);
  return adc_register("/dev/adc0", &g_dev);
}
#endif
