/* SPDX-License-Identifier: Apache-2.0 */
#ifndef __SF57_LPTIM_H
#define __SF57_LPTIM_H

#include <errno.h>
#include <stdint.h>
#include "arm_internal.h"

#define SF57_LPTIM1_BASE      0x500c1000u
#define SF57_LPTIM_ISR        (SF57_LPTIM1_BASE + 0x00u)
#define SF57_LPTIM_ICR        (SF57_LPTIM1_BASE + 0x04u)
#define SF57_LPTIM_IER        (SF57_LPTIM1_BASE + 0x08u)
#define SF57_LPTIM_CFGR       (SF57_LPTIM1_BASE + 0x0cu)
#define SF57_LPTIM_CR         (SF57_LPTIM1_BASE + 0x10u)
#define SF57_LPTIM_ARR        (SF57_LPTIM1_BASE + 0x18u)
#define SF57_LPTIM_CNT        (SF57_LPTIM1_BASE + 0x1cu)

#define SF57_LPTIM_IRQ        (16 + 46)   /* LPTIM1_IRQn = 46 */

/* Control register */

#define LPTIM_CR_ENABLE       (1u << 0)
#define LPTIM_CR_SNGSTRT      (1u << 1)
#define LPTIM_CR_CNTSTRT      (1u << 2)
#define LPTIM_CR_COUNTRST     (1u << 3)

/* Configuration register */

#define LPTIM_CFGR_CKSEL      (1u << 0)   /* 0: internal clock            */
#define LPTIM_CFGR_INTCKSEL   (1u << 5)   /* 0: LP clock, 1: APB clock    */
#define LPTIM_CFGR_PRESC_MASK (0x7u << 9) /* /1,2,4..128                  */

/* Interrupt status / clear / enable */

#define LPTIM_ISR_OF          (1u << 1)
#define LPTIM_ICR_OFCLR       (1u << 1)
#define LPTIM_IER_OFIE        (1u << 1)

#define LPTIM_ARR_MAX         0x00ffffffu

#define SF57_COUNTRST_TIMEOUT 100000u

/* Reset the 24-bit counter; the bit is self-clearing but bound the wait so a
 * dead LP clock cannot wedge the caller.
 */

static inline int sf57_lptim_countreset(void)
{
  uint32_t n;

  putreg32(LPTIM_CR_COUNTRST, SF57_LPTIM_CR);

  for (n = 0; n < SF57_COUNTRST_TIMEOUT; n++)
    {
      if ((getreg32(SF57_LPTIM_CR) & LPTIM_CR_COUNTRST) == 0)
        {
          return OK;
        }
    }

  return -ETIMEDOUT;
}

/* CNT lives in the asynchronous LP clock domain: read twice and use a stable
 * value (vendor SVD note).
 */

static inline uint32_t sf57_lptim_count(void)
{
  uint32_t count = getreg32(SF57_LPTIM_CNT) & LPTIM_ARR_MAX;

  /* Never spin indefinitely with interrupts masked. A changing counter
   * still gives us a best-effort timestamp on the final sample.
   */

  for (unsigned int attempt = 0; attempt < 8; attempt++)
    {
      uint32_t next = getreg32(SF57_LPTIM_CNT) & LPTIM_ARR_MAX;
      if (count == next)
        {
          break;
        }

      count = next;
    }

  return count;
}

static inline void sf57_lptim_disable(void)
{
  putreg32(0, SF57_LPTIM_CR);
  putreg32(0, SF57_LPTIM_IER);
  putreg32(LPTIM_ICR_OFCLR, SF57_LPTIM_ICR);
}

#endif
