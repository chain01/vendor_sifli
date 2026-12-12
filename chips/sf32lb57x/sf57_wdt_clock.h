/* SPDX-License-Identifier: Apache-2.0 */
#ifndef __ARCH_ARM_SRC_SF32LB57X_SF57_WDT_CLOCK_H
#define __ARCH_ARM_SRC_SF32LB57X_SF57_WDT_CLOCK_H

/* UM5701 tables 2-5 and 2-7. Both watchdogs use clk_wdt, which can
 * differ from clk_rtc. Measure 128 periods against HXT48 on first use.
 * The RC frequency varies substantially between boards. Share the
 * measurement across both devices without changing any clock selector.
 */

#include <nuttx/mutex.h>
#include <nuttx/arch.h>
#include "sf57_regs.h"

int sf57_wdt_frequency(void);

/* Provide the common routine once, including in WDT1-only builds. */

#ifdef SF57_WDT_CLOCK_IMPLEMENTATION
#define RCC_RC10CAL1     (SF57_RCC + 0x50)
#define RCC_RC10CAL2     (SF57_RCC + 0x54)
#define CAL_AUTO         (1u << 16)
#define CAL_START        (1u << 17)
#define CAL_STOP         (1u << 18)
#define CAL_WDT          (1u << 19)
#define CAL_CONTINUOUS   (1u << 30)
#define CAL_DONE         (1u << 31)
#define CAL_CYCLES       128u

static int sf57_wdt_measure(void)
{
  uint32_t saved = getreg32(RCC_RC10CAL1);
  uint32_t config = CAL_WDT | CAL_CYCLES;
  uint32_t result = 0;
  uint64_t hz;

  if ((saved & (CAL_AUTO | CAL_CONTINUOUS | CAL_START)) != 0)
    {
      return -EBUSY;
    }

  putreg32(config, RCC_RC10CAL1);
  putreg32(config | CAL_START, RCC_RC10CAL1);
  for (int i = 0; i < 3000; i++)
    {
      up_udelay(10);
      result = getreg32(RCC_RC10CAL2);
      if ((result & CAL_DONE) != 0)
        {
          break;
        }
    }

  if ((result & CAL_DONE) == 0)
    {
      putreg32(config | CAL_STOP, RCC_RC10CAL1);
      putreg32(saved, RCC_RC10CAL1);
      return -ETIMEDOUT;
    }

  putreg32(saved, RCC_RC10CAL1);
  result &= ~CAL_DONE;
  if (result == 0)
    {
      return -EIO;
    }

  hz = ((uint64_t)SF57_XTAL_HZ * CAL_CYCLES + result / 2) / result;
  if (hz < 5000 || hz > 45000)
    {
      return -EIO;
    }

  return (int)hz;
}

int sf57_wdt_frequency(void)
{
  static mutex_t lock = NXMUTEX_INITIALIZER;
  static int rate;
  int ret = nxmutex_lock(&lock);

  if (ret < 0)
    {
      return ret;
    }

  if (rate <= 0)
    {
      rate = sf57_wdt_measure();
    }

  ret = rate;
  nxmutex_unlock(&lock);
  return ret;
}
#endif

#endif /* __ARCH_ARM_SRC_SF32LB57X_SF57_WDT_CLOCK_H */
