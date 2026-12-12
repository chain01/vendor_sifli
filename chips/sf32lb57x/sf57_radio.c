/* SPDX-License-Identifier: Apache-2.0 */
/* Start the SF32LB57x ROM controller. Its config, NVDS, patch and queues
 * live in reserved, non-cacheable SRAM; it has no HCPU OS dependency.
 */
#include <nuttx/config.h>
#include <nuttx/arch.h>
#include <arch/chip/perf.h>
#include <arch/chip/sf57_adc.h>
#include <errno.h>
#include <string.h>
#include <syslog.h>
#include "arm_internal.h"
#include "sf57_regs.h"
#include "radio/sf57_rf.h"
#include "radio/sf57_controller.h"
#include "radio/lcpu_patch.inc"

#define HP_ISSR         0x500c0024u
#define HP_LP_REQ       (1u << 0)
#define LP_ACTIVE       (1u << 5)
#define LP_PMR          0x40040000u
#define LP_CPUWAIT      (1u << 2)
#define LP_SLEEP        0x40040038u
#define LP_SLEEPING     (1u << 4)
#define LP_WAKE         (1u << 1)
#define LP_SPR          0x40040100u
#define LP_PCR          0x40040104u
#define LP_PATCH_RAM    0x20410000u
#define LP_PATCH_HW     0x40004000u
#define LP_CONFIG       0x20413800u
#define LP_NVDS         0x20413600u
#define EFUSE           0x5000c000u
#define DWT_COUNT       0xe0001004u
#define LP_RESET_BITS   (LPSYS_RCC_RSTR1_LCPU | LPSYS_RCC_RSTR1_MAC)

static uint32_t g_cycles_per_us;

void sf57_radio_delay(unsigned int us)
{
  uint32_t start = getreg32(DWT_COUNT);
  while ((uint32_t)(getreg32(DWT_COUNT) - start) < us * g_cycles_per_us)
    {
    }
}

bool sf57_radio_wait(volatile uint32_t *reg, uint32_t mask)
{
  for (unsigned int i = 0; i < 10000; i++)
    {
      if ((*reg & mask) != 0)
        {
          return true;
        }

      sf57_radio_delay(1);
    }

  syslog(LOG_ERR, "SF57 BT: timeout at %08lx mask %08lx\n",
         (unsigned long)reg, (unsigned long)mask);
  return false;
}

void sf57_radio_div(unsigned int div)
{
  MODIFY_REG(hwp_lpsys_rcc->CFGR, LPSYS_RCC_CFGR_HDIV1_Msk, div);
}

void sf57_radio_rf_reset(void)
{
  hwp_lpsys_rcc->RSTR1 |= LPSYS_RCC_RSTR1_RFC;
  (void)hwp_lpsys_rcc->RSTR1;
  hwp_lpsys_rcc->RSTR1 &= ~LPSYS_RCC_RSTR1_RFC;
}

static int sf57_read_bank(unsigned int bank)
{
  putreg32(1u << 11, SF57_RCC_ESR1);
  putreg32(1, EFUSE + 8);
  putreg32(bank << 2, EFUSE);
  putreg32((bank << 2) | 1, EFUSE);
  if (!sf57_radio_wait((volatile uint32_t *)(EFUSE + 8), 1))
    {
      return -ETIMEDOUT;
    }

  putreg32(1, EFUSE + 8);
  return 0;
}

/* Prefer the programmed address with its factory check byte. Older parts
 * encode lot/wafer/die fields in the UID (SiFli legacy address format).
 */
static int sf57_identity(uint8_t *addr)
{
  uint8_t uid[16];
  uint8_t sum = 0;
  uint32_t lot;
  uint32_t high = 0;
  uint32_t radix = 1;
  uint64_t mac;

  if (sf57_read_bank(0) < 0)
    {
      return -ETIMEDOUT;
    }

  memcpy(uid, (const void *)(EFUSE + 0x30), sizeof(uid));
  for (unsigned int i = 0; i < 6; i++)
    {
      sum += uid[i];
    }

  if (uid[7] == 0xa5 && uid[6] == sum)
    {
      memcpy(addr, uid, 6);
    }
  else
    {
      lot = (uid[10] >> 3) | ((uid[11] & 0x7fu) << 5) |
            ((uint32_t)uid[12] << 12) | ((uint32_t)uid[13] << 20) |
            ((uid[14] & 3u) << 28);
      for (unsigned int i = 0; i < 5; i++)
        {
          high += ((lot & 63) % 36) * radix;
          lot >>= 6;
          radix *= 36;
        }

      mac = ((uint64_t)(high & 0x0fffffff) << 20) |
            ((uid[10] & 7u) << 16) | (uid[9] << 8) | uid[8];
      memcpy(addr, &mac, 6);
    }

  return memcmp(addr, "\0\0\0\0\0\0", 6) &&
         memcmp(addr, "\xff\xff\xff\xff\xff\xff", 6) ? 0 : -ENODATA;
}

static void sf57_patch(void)
{
  /* The ROM reads this patch header before enabling its hooks. */
  putreg32(0x48434150, LP_PATCH_RAM);
  putreg32(11, LP_PATCH_RAM + 4);
  putreg32(LP_PATCH_RAM + 13, LP_PATCH_RAM + 8);
  memset((void *)(LP_PATCH_RAM + 12), 0, 8192);
  memcpy((void *)(LP_PATCH_RAM + 12), g_lcpu_patch_bin,
         sizeof(g_lcpu_patch_bin));
  uint32_t enabled = 0;
  putreg32(0, LP_PATCH_HW + 0x80);
  for (unsigned int i = 2; i < sizeof(g_lcpu_patch_list) / 4; i += 2)
    {
      unsigned int channel = (i - 2) / 2;
      putreg32(g_lcpu_patch_list[i] & 0x7fffcu, LP_PATCH_HW + 4 * channel);
      putreg32(1u << channel, LP_PATCH_HW + 0x84);
      putreg32(g_lcpu_patch_list[i + 1], LP_PATCH_HW + 0x88);
      enabled |= 1u << channel;
    }

  putreg32(0, LP_PATCH_HW + 0x84);
  putreg32(enabled, LP_PATCH_HW + 0x80);
}

static int sf57_radio_boot(void)
{
  /* RC-clock NVDS tags: wakeup time, sleep, debug mask, BD_ADDR, RC clock. */
  uint8_t nvds[] = {0x0d, 2, 0x64, 0x19, 0x12, 1, 1, 0x2f, 4, 0x20, 0, 0, 0,
                    1, 6, 0, 0, 0, 0, 0, 0, 0x15, 1, 1};
  int ret;
  g_cycles_per_us = sf57_hclk_hz() / 1000000u;
  modifyreg32(0xe000edfc, 0, 1u << 24); /* DEMCR.TRCENA */
  modifyreg32(0xe0001000, 0, 1);         /* DWT.CTRL.CYCCNTENA */

  modifyreg32(HP_ISSR, 0, HP_LP_REQ);
  sf57_radio_delay(230);
  if (!sf57_radio_wait((volatile uint32_t *)HP_ISSR, LP_ACTIVE))
    {
      modifyreg32(HP_ISSR, HP_LP_REQ, 0);
      return -ETIMEDOUT;
    }

  sf57_radio_delay(30);
  if ((getreg32(HP_ISSR) & LP_ACTIVE) == 0)
    {
      return -ETIMEDOUT;
    }

  modifyreg32(LP_PMR, 0, LP_CPUWAIT);
  hwp_lpsys_rcc->RSTR1 |= LP_RESET_BITS;
  (void)hwp_lpsys_rcc->RSTR1;
  if (getreg32(LP_SLEEP) & LP_SLEEPING)
    {
      modifyreg32(LP_SLEEP, 0, LP_WAKE);
      for (unsigned int i = 0; getreg32(LP_SLEEP) & LP_SLEEPING; i++)
        {
          if (i == 10000)
            {
              return -ETIMEDOUT;
            }

          sf57_radio_delay(1);
        }
    }

  hwp_lpsys_rcc->RSTR1 &= ~LP_RESET_BITS;
  putreg32(1u << 1, SF57_RCC_ESR1); /* HPSYS mailbox */
  putreg32(1u << 22, SF57_RCC_ESR2); /* GPADC for RF calibration */
  hwp_lpsys_rcc->ESR1 = LPSYS_RCC_ENR1_DMAC2 | LPSYS_RCC_ENR1_MAILBOX2 |
                          LPSYS_RCC_ENR1_RFC | LPSYS_RCC_ENR1_MAC |
                          LPSYS_RCC_ENR1_PHY;
  MODIFY_REG(hwp_lpsys_rcc->CFGR, LPSYS_RCC_CFGR_HDIV1_Msk |
             LPSYS_RCC_CFGR_PDIV1_Msk | LPSYS_RCC_CFGR_PDIV2_Msk,
             2u | (1u << 8) | (5u << 12));
  putreg32(0, LP_SPR);
  putreg32(0, LP_PCR);

  ret = sf57_identity(nvds + 15);
  if (ret < 0)
    {
      return ret;
    }

  ret = sf57_read_bank(1);
  if (ret < 0)
    {
      return ret;
    }

  putreg32(0x4e564453, LP_NVDS);
  putreg32(sizeof(nvds), LP_NVDS + 4);
  memcpy((void *)(LP_NVDS + 8), nvds, sizeof(nvds));
  memset((void *)LP_CONFIG, 0, 256);
  putreg32(0x45457878, LP_CONFIG);
  putreg32(10, LP_CONFIG + 12);
  putreg32(0xff, LP_CONFIG + 16);
  putreg16(32768, LP_CONFIG + 24);
  putreg8(1, LP_CONFIG + 27);      /* Calibrate RC on LCPU */
  putreg32(1u << 6, LP_CONFIG + 172); /* No external 32 kHz crystal */
  putreg32(SF57_BT_TX_LP_ALIAS, LP_CONFIG + 200);
  sf57_patch();
  return sf57_radio_calibrate();
}

int sf57_radio_prepare(void)
{
#ifdef SF57_ADC_SHARED_RF
  /* Protect both the shared ATE bank and RF's internal ADC input. */

  int ret = sf57_adc_rf_acquire();
  if (ret < 0) return ret;
  ret = sf57_radio_boot();
  sf57_adc_rf_release();
  return ret;
#else
  return sf57_radio_boot();
#endif
}

void sf57_radio_release(void)
{
  UP_DSB();
  modifyreg32(LP_PMR, LP_CPUWAIT, 0);
}

void sf57_radio_stop(void)
{
  if ((getreg32(HP_ISSR) & (HP_LP_REQ | LP_ACTIVE)) == (HP_LP_REQ | LP_ACTIVE))
    {
      modifyreg32(LP_PMR, 0, LP_CPUWAIT);
      hwp_lpsys_rcc->RSTR1 |= LP_RESET_BITS;
      (void)hwp_lpsys_rcc->RSTR1;
    }

  modifyreg32(HP_ISSR, HP_LP_REQ, 0);
}
