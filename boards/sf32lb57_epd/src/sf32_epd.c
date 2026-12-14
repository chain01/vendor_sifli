/* SPDX-License-Identifier: Apache-2.0 */
/* SF32LB57GYD7N6 EPD V1.1. Cold boot only, before any display or storage
 * client. This is not a power-off sequence for a running TPS or mounted TF.
 */

#include <nuttx/config.h>
#include <nuttx/board.h>
#include <sys/mount.h>
#include <stdint.h>
#include <errno.h>
#include <syslog.h>
#include <arch/board/board.h>
#include "sf32lb57x/sf32lb57_memorymap.h"
#include "sf32lb57x/sf32lb57_pm.h"
#include "sf32_pinmux.h"
#include "include/sf32_gpio.h"
#include "include/sf32_pm.h"
#ifdef CONFIG_SF32_I2C
#  include "include/sf32_i2c.h"
#endif

_Static_assert(SF32LB57_HCPU_IMAGE_BASE == 0x12020000, "EPD main address");
_Static_assert(CONFIG_RAM_START == SF32LB57_NUTTX_RAM_BASE &&
               CONFIG_RAM_SIZE == SF32LB57_HPSYS_RAM0_SIZE, "SRAM layout");

#ifdef CONFIG_SF32_PM
/* EPD V1.1 routes PA22/23 to the 32.768 kHz crystal. Before the
 * scheduler starts, try it once. If the crystal fails to start, restore
 * the pad and oscillator settings and calibrate the inherited RC clock.
 */

void board_lowclock_initialize(void)
{
  volatile uint32_t *pmu = (volatile uint32_t *)PMUC_CR;
  volatile uint32_t *lxt = (volatile uint32_t *)PMUC_LXT_CR;
  volatile uint32_t *gt = (volatile uint32_t *)HP_GTIM;
  uint32_t saved = *lxt;
  uint32_t pa22 = sf32_pinmux_pad_read(22);
  uint32_t pa23 = sf32_pinmux_pad_read(23);
  uint32_t start = *gt;
  uint32_t budget = 8000000;

  if (*pmu & 2u)
    {
      return;
    }

  *lxt = saved & ~3u;
  sf32_pinmux_pad_config(22, 8, SF32_PINMUX_FIELD_MASK);
  sf32_pinmux_pad_config(23, 8, SF32_PINMUX_FIELD_MASK);
  *lxt = (saved & ~0x40ffu) | 0xcbu; /* BM=2 AMP_BM=3 EN RSN */
  while (!(*lxt & (1u << 31)))
    {
      if (!--budget || (uint32_t)(*gt - start) > 12500)
        {
          *lxt = saved;
          sf32_pinmux_pad_config(22, pa22, SF32_PINMUX_FIELD_MASK);
          sf32_pinmux_pad_config(23, pa23, SF32_PINMUX_FIELD_MASK);
          return;
        }
    }

  *pmu |= 2u; /* PMUC_CR_SEL_RTC also selects GTIM and LPTIM1 */
  __asm__ volatile ("dsb sy\n isb sy" ::: "memory");
}

static int epd_park(unsigned int pin, bool low)
{
  uintptr_t bank = SF32_GPIO1_BASE + SF32_GPIO_BANK_STRIDE * (pin / 32);
  volatile uint32_t *gpio = (volatile uint32_t *)bank;
  uint32_t bit = 1u << (pin % 32);
  uint32_t mask = SF32_PINMUX_FSEL_MASK | SF32_PINMUX_PE |
                  SF32_PINMUX_PS | SF32_PINMUX_IE | SF32_PINMUX_POE;

  if (low)
    {
      gpio[SF32_GPIO_DOCR / 4] = bit;
      gpio[SF32_GPIO_DOESR / 4] = bit;
    }
  else
    {
      gpio[SF32_GPIO_DOECR / 4] = bit;
    }

  /* FSEL=0 is GPIO. With both output and input disabled the pad is
   * disconnected. The two GPIO banks use write-one set/clear registers.
   */

  if ((sf32_pinmux_pad_config(pin, 0, mask) & mask) ||
      (gpio[SF32_GPIO_DOER / 4] & bit) != (low ? bit : 0) ||
      (low && (gpio[SF32_GPIO_DOR / 4] & bit)))
    {
      return -EIO;
    }

  return OK;
}

static int epd_quiet(void)
{
  static const uint8_t floating[] =
  {
    2, 3, 4,                  /* Touch interrupt, SDA, SCL */
    6, 7,                     /* USB detect and CHG_STATUS */
    11,                       /* Unpowered Wi-Fi wake-to-host */
    12, 13, 14, 15, 16, 17,   /* Unpowered Wi-Fi SD1 */
    20, 21,                   /* I2C1 has external 2.2k pull-ups R39/R40 */
    34,                       /* Key ladder */
    45, 46, 47, 48, 49, 50,   /* Unpowered TF SD2 */
    51,                       /* TF detect has external R56 to VDD_3V3 */
    55, 56                    /* PDM clock and data */
  };

  static const uint8_t low[] =
  {
    1, 5, 9, 8, 52,           /* CTP reset and rail, Wi-Fi PDN/VDD, TF VDD */
    10,                       /* Host wake to unpowered Wi-Fi */
    53, 54, 57,               /* Frontlight, audio amplifier, microphones */
    43, 44, 42,               /* TPS PWRCOM, PWRUP and WAKEUP */
    24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 37, 38, 39, 40, 41
  };

  for (unsigned int i = 0; i < sizeof(floating); ++i)
    {
      if (epd_park(floating[i], false) < 0)
        {
          return -EIO;
        }
    }

  for (unsigned int i = 0; i < sizeof(low); ++i)
    {
      if (epd_park(low[i], true) < 0)
        {
          return -EIO;
        }
    }

  return OK;
}
#endif

int board_app_initialize(uintptr_t arg)
{
  const volatile uint32_t *r = (const volatile uint32_t *)HP_RCC;
  const volatile uint32_t *a = (const volatile uint32_t *)HP_AON;

  syslog(LOG_INFO, "EPD boot csr=%08lx cfgr=%08lx dll=%08lx/%08lx dw=%08lx\n",
         r[8], r[9], r[11], r[12], r[17]);
  syslog(LOG_INFO, "EPD EN=%08lx/%08lx cr=%08lx acr=%08lx wer=%08lx "
         "issr=%08lx gt=%lu\n", r[2], r[3], a[1], a[2], a[6], a[9], a[11]);

#ifdef CONFIG_SF32_PM
  if (epd_quiet() < 0 || sf32_pm_prepare() < 0)
    {
      syslog(LOG_ERR, "EPD PM preparation failed\n");
      return -EIO;
    }

#ifdef CONFIG_SF32_I2C
  int ret = sf32_epd_i2c_initialize();
  if (ret < 0)
    {
      syslog(LOG_ERR, "EPD I2C1 registration failed %d\n", ret);
      return ret;
    }
#endif

#ifdef CONFIG_SF32_EPD_CALENDAR
  int rtc = sf32_calendar_register();
  if (rtc < 0)
    {
      syslog(LOG_ERR, "EPD RTC registration failed %d\n", rtc);
      return rtc;
    }
#endif

#ifdef CONFIG_SF32_EPD_BT
  extern int sf32_bt_register(void);
  int bt = sf32_bt_register();
  if (bt < 0)
    {
      syslog(LOG_ERR, "EPD HCI registration failed %d\n", bt);
      return bt;
    }
#endif

  syslog(LOG_INFO, "EPD PM parked\n");
#endif
#ifdef CONFIG_FS_PROCFS
  if (mount(NULL, "/proc", "procfs", 0, NULL) < 0)
    {
      return -errno;
    }
#endif
  return OK;
}
