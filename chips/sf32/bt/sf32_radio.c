/* SPDX-License-Identifier: Apache-2.0 */
/* SF32LB57 only. SDK RF code is isolated from the OS. See dependency ledger. */
#include <errno.h>
#include <stdio.h>
#include "lcpu_config_type_int.h"

extern void bt_rf_cal(void);
extern void lcpu_patch_install(void);

_Static_assert(LCPU_ROM_CONFIG_START_ADDR == 0x20413800, "ROM layout");
_Static_assert(LCPU2HCPU_MB_CH1_BUF_START_ADDR == 0x20413a00, "rx layout");
_Static_assert(HCPU2LCPU_MB_CH1_BUF_START_ADDR == 0x2007fe00, "tx layout");
_Static_assert(sizeof(hal_lcpu_bluetooth_rom_config_t) == 24, "ROM config");

void sf32_cal_fault(int line)
{
  /* Continuing into the controller with a failed calibration is unsafe. */
  (void)line;
  NVIC_SystemReset();
}

void HAL_Delay_us(uint32_t us)
{
  uint32_t start = DWT->CYCCNT;
  while ((uint32_t)(DWT->CYCCNT - start) < us * 48u)
    {
      __NOP();
    }
}

void HAL_RCC_LCPU_SetDiv(int div, int p1, int p2)
{
  uint32_t reg = hwp_lpsys_rcc->CFGR;
  if (div > 0)
    {
      MODIFY_REG(reg, LPSYS_RCC_CFGR_HDIV1, div << LPSYS_RCC_CFGR_HDIV1_Pos);
    }

  if (p1 >= 0)
    {
      MODIFY_REG(reg, LPSYS_RCC_CFGR_PDIV1, p1 << LPSYS_RCC_CFGR_PDIV1_Pos);
    }

  if (p2 >= 0)
    {
      MODIFY_REG(reg, LPSYS_RCC_CFGR_PDIV2, p2 << LPSYS_RCC_CFGR_PDIV2_Pos);
    }

  hwp_lpsys_rcc->CFGR = reg;
  __DSB();
}

void HAL_RCC_ResetBluetoothRF(void)
{
  hwp_lpsys_rcc->RSTR1 |= LPSYS_RCC_RSTR1_RFC;
  __DSB();
  hwp_lpsys_rcc->RSTR1 &= ~LPSYS_RCC_RSTR1_RFC;
  __DSB();
}

/* 57x PMU sequences use the clock named SEL_WDT. This is independent
 * of the 32.768 kHz crystal used by RTC, GTIM and the radio scheduler.
 * The SDK starts RC32K and selects it before the LCPU leaves reset.
 */

static uint32_t saved_rc32;
static uint32_t saved_sel;

static int lp_clock_start(void)
{
  saved_rc32 = hwp_pmuc->LRC32_CR & PMUC_LRC32_CR_EN;
  saved_sel = hwp_pmuc->CR & PMUC_CR_SEL_WDT;
  hwp_pmuc->LRC32_CR |= PMUC_LRC32_CR_EN;
  uint32_t start = hwp_hpsys_aon->GTIMR;
  while (!(hwp_pmuc->LRC32_CR & PMUC_LRC32_CR_RDY))
    {
      if ((uint32_t)(hwp_hpsys_aon->GTIMR - start) > 328)
        {
          return -ETIMEDOUT;
        }
    }

  hwp_pmuc->CR |= PMUC_CR_SEL_WDT;
  __DSB();
  return 0;
}

static void controller_config(void)
{
  /* bf0_lcpu_init.c and bf0_bt_nvds.c. 32k crystal, no RC maintenance.
   * NVDS lives in LPSYS RAM only. The demo uses a static random LE address.
   */

  volatile uint32_t *cfg = (volatile uint32_t *)LCPU_ROM_CONFIG_START_ADDR;
  volatile uint32_t *nvds = (volatile uint32_t *)NVDS_BUF_START_ADDR;
  static const uint8_t tags[] =
    {
      0x2f, 4, 0x20, 0, 0, 0, 1, 6, 0x84, 0x57, 0x51, 0x0a, 0x57, 0xc2,
      0x15, 1, 1,
      0x0d, 2, 0xac, 0x0d /* 3500 us, SDK ble_nvds_update_wakeup_time */
    };

  hal_lcpu_bluetooth_rom_config_t bt = {0};
  bt.bit_valid = 1u << 6;
  bt.default_xtal_enabled = 1;
  memset((void *)cfg, 0, LCPU_ROM_CONFIG_SIZE);
  cfg[LCPU_CONFIG_WDT_TIME_ROM_OFFSET / 4] = 10;
  cfg[LCPU_CONFIG_WDT_STATUS_ROM_OFFSET / 4] = 0xff;
  cfg[LCPU_CONFIG_WDT_CLK_ROM_OFFSET / 4] = 32768;
  memcpy((void *)(LCPU_ROM_CONFIG_START_ADDR + LCPU_CONFIG_BT_ROM_CONFIG_ROM_OFFSET),
         &bt, sizeof(bt));
  cfg[0] = LPCU_CONFIG_MAGIC_NUM;
  memset((void *)nvds, 0, NVDS_BUF_SIZE);
  memcpy((void *)(nvds + 2), tags, sizeof(tags));
  nvds[1] = sizeof(tags);
  nvds[0] = 0x4e564453;
}

/* Called only with HP2LP asserted. The last LP write requests
 * forced standby. A sleeping LP bus must never be probed from HCPU.
 */

void sf32_radio_halt(void)
{
  hwp_lpsys_aon->PMR = LPSYS_AON_PMR_CPUWAIT;
  hwp_lpsys_rcc->RSTR1 |= LPSYS_RCC_RSTR1_MAC | LPSYS_RCC_RSTR1_LCPU;
  __DSB();
  hwp_lpsys_aon->WER = 1u << 6;
  hwp_lpsys_aon->CR &= ~LPSYS_AON_CR_GTIM_EN;
  hwp_hpsys_rcc->ECR1 = HPSYS_RCC_ENR1_MAILBOX1 | HPSYS_RCC_ENR1_EFUSEC;
  __DSB();
  hwp_lpsys_aon->PMR = (1u << 31) | LPSYS_AON_PMR_CPUWAIT | 3u;
  __DSB();
  MODIFY_REG(hwp_pmuc->CR, PMUC_CR_SEL_WDT, saved_sel);
  __DSB();
  MODIFY_REG(hwp_pmuc->LRC32_CR, PMUC_LRC32_CR_EN, saved_rc32);
  __DSB();
}

int sf32_radio_boot(void)
{
  uint32_t mask = LPSYS_RCC_RSTR1_MAC | LPSYS_RCC_RSTR1_LCPU;
  uint32_t trace = CoreDebug->DEMCR;
  uint32_t dwt = DWT->CTRL;
  int result = -ETIMEDOUT;

  if (lp_clock_start() < 0)
    {
      return -ETIMEDOUT;
    }

  CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
  __DSB();
  DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
  __ISB();
  uint32_t cycles = DWT->CYCCNT;
  __DSB();
  if (cycles == DWT->CYCCNT)
    {
      goto done;
    }

  /* HP2LP request is held by the caller. R4 left LP in forced standby.
   * Reset LCPU and MAC with CPUWAIT asserted before touching ROM state.
   */

  hwp_lpsys_aon->PMR = LPSYS_AON_PMR_CPUWAIT;
  hwp_lpsys_rcc->RSTR1 |= mask;
  __DSB();
  if (hwp_lpsys_aon->SLP_CTRL & LPSYS_AON_SLP_CTRL_SLEEP_STATUS)
    {
      uint32_t timeout = 100000;
      hwp_lpsys_aon->SLP_CTRL |= LPSYS_AON_SLP_CTRL_WKUP_REQ;
      while (hwp_lpsys_aon->SLP_CTRL & LPSYS_AON_SLP_CTRL_SLEEP_STATUS)
        {
          if (!--timeout)
            {
              goto done;
            }
        }
    }

  hwp_lpsys_rcc->RSTR1 &= ~mask;
  HAL_RCC_LCPU_SetDiv(2, 1, 5);
  hwp_lpsys_rcc->ESR1 = LPSYS_RCC_ENR1_DMAC2 | LPSYS_RCC_ENR1_MAILBOX2 |
                        LPSYS_RCC_ENR1_PATCH | LPSYS_RCC_ENR1_RFC |
                        LPSYS_RCC_ENR1_PHY | LPSYS_RCC_ENR1_MAC;
  hwp_hpsys_rcc->ESR1 = HPSYS_RCC_ENR1_EFUSEC | HPSYS_RCC_ENR1_MAILBOX1;
  __DSB();
  /* HCPU GTIM is already the NuttX clock. Only start the companion
   * counter here. LCPU ROM waits on this clock to complete sleep exit.
   */

  hwp_lpsys_aon->CR |= LPSYS_AON_CR_GTIM_EN;
  hwp_lpsys_aon->SPR = 0;
  hwp_lpsys_aon->PCR = 0;
  controller_config();
  lcpu_patch_install();
  if (hwp_patch->CER != 0x1f)
    {
      result = -EIO;
      goto done;
    }

  /* The EDR LO calibration uses a polled GPADC conversion even for a
   * BLE-only host. R4 gates it at startup. Only own it during calibration.
   */

  hwp_hpsys_rcc->ESR2 = HPSYS_RCC_ENR2_GPADC;
  __DSB();
  bt_rf_cal();
  hwp_hpsys_rcc->ECR2 = HPSYS_RCC_ENR2_GPADC;
  hwp_hpsys_rcc->ECR1 = HPSYS_RCC_ENR1_EFUSEC;
  result = 0;
done:
  DWT->CTRL = dwt;
  CoreDebug->DEMCR = trace;
  __DSB();
  return result;
}
