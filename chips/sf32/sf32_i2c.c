/****************************************************************************
 * vendor/sifli/chips/sf32/sf32_i2c.c
 *
 * Licensed to the Apache Software Foundation (ASF) under one or more
 * contributor license agreements.  See the NOTICE file distributed with
 * this work for additional information regarding copyright ownership.  The
 * ASF licenses this file to you under the Apache License, Version 2.0 (the
 * "License"); you may not use this file except in compliance with the
 * License.  You may obtain a copy of the License at
 *
 *   http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
 * WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.  See the
 * License for the specific language governing permissions and limitations
 * under the License.
 *
 ****************************************************************************/

/* I2C1 bring-up for M2-A2 step 1.  See include/sf32_i2c.h for the register
 * sources and for what is deliberately not implemented yet: no START, no
 * address phase, no data - those arrive with the transaction step and are
 * required before anyone may claim I2C works.
 *
 * Order follows the vendor HAL (bf0_hal_i2c.c, HAL_I2C_Init):
 *   clock gate -> controller reset -> pin routing -> CR -> LCR -> SAR
 * with a readback check on each programmed value.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdint.h>
#include <errno.h>

#include <debug.h>

#include "arm_internal.h"
#include "sf32_pinmux.h"
#include "include/sf32_i2c.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define SF32_HPSYS_RCC_BASE       0x50000000
#define SF32_RCC_RSTR1            (SF32_HPSYS_RCC_BASE + 0x00)
#define SF32_RCC_ENR1             (SF32_HPSYS_RCC_BASE + 0x08)
#define SF32_RCC_ENR1_I2C1        (1u << 27)

/* I2C pads also need pull-ups enabled and the input buffer on: the bus is
 * open drain and the board's 2.2k resistors are the pull-up, but the pad
 * still has to be able to read the line back.
 */

#define SF32_I2C_PAD_FLAGS \
  (SF32_PINMUX_PE | SF32_PINMUX_PS | SF32_PINMUX_IE | \
   SF32_PINMUX_IS | SF32_PINMUX_DS1)

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static inline uint32_t sf32_i2c_getreg(uint32_t offset)
{
  return getreg32(SF32_I2C1_BASE + offset);
}

static inline void sf32_i2c_putreg(uint32_t offset, uint32_t value)
{
  putreg32(value, SF32_I2C1_BASE + offset);
}

/* scl = clk / (5 * (PRESC + 1)) with the divider spread over FLV, exactly as
 * the HAL computes it:
 *
 *   flv = ((clk + baud/2)/baud - dnf - 7 + 1) / 2
 *
 * At 100 kHz with dnf=0 that is ((48000000 + 50000)/100000 - 7 + 1)/2 = 237.
 */

static uint32_t sf32_i2c_flv(uint32_t clk, uint32_t baud, uint32_t dnf)
{
  uint32_t div = (clk + (baud >> 1)) / baud;

  if (div < (dnf + 8))
    {
      return 0;
    }

  return (div - dnf - 7 + 1) / 2;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int sf32_i2c1_init(uint32_t baud, struct sf32_i2c_state_s *state)
{
  uint32_t flv;
  uint32_t expect_pad22;
  uint32_t expect_pad23;
  int ret = OK;

  if (baud == 0)
    {
      return -EINVAL;
    }

  flv = sf32_i2c_flv(SF32_I2C_KERNEL_CLOCK, baud, 0);
  if (flv == 0 || flv > (SF32_I2C_LCR_FLV >> SF32_I2C_LCR_FLV_POS))
    {
      _err("ERROR: I2C1 %lu baud is out of range (flv=%lu)\n",
           (unsigned long)baud, (unsigned long)flv);
      return -EINVAL;
    }

  /* 1. Clock gate.  Reset first so the block starts from a known state, the
   *    same order the HAL uses.
   */

  modifyreg32(SF32_RCC_RSTR1, 0, SF32_RCC_ENR1_I2C1);
  modifyreg32(SF32_RCC_RSTR1, SF32_RCC_ENR1_I2C1, 0);
  modifyreg32(SF32_RCC_ENR1, 0, SF32_RCC_ENR1_I2C1);

  /* 2. Pad routing: on this SoC the pad function-select value *is* the
   *    routing (no PINR block), so I2C1_SCL/SDA are selected by writing their
   *    matrix numbers into PA22/PA23.
   */

  expect_pad22 = (SF32_PA_FUNC_I2C1_SCL & SF32_PINMUX_FSEL_MASK) |
                 SF32_I2C_PAD_FLAGS;
  expect_pad23 = (SF32_PA_FUNC_I2C1_SDA & SF32_PINMUX_FSEL_MASK) |
                 SF32_I2C_PAD_FLAGS;

  if ((sf32_pinmux_pad_config(22, expect_pad22, SF32_PINMUX_FIELD_MASK) &
       SF32_PINMUX_FIELD_MASK) != (expect_pad22 & SF32_PINMUX_FIELD_MASK))
    {
      _err("ERROR: PA22 did not take I2C1_SCL routing\n");
      ret = -EIO;
    }

  if ((sf32_pinmux_pad_config(23, expect_pad23, SF32_PINMUX_FIELD_MASK) &
       SF32_PINMUX_FIELD_MASK) != (expect_pad23 & SF32_PINMUX_FIELD_MASK))
    {
      _err("ERROR: PA23 did not take I2C1_SDA routing\n");
      ret = -EIO;
    }

  /* 3. Controller: fast/standard mode master, SCL enabled, no digital noise
   *    filter (dnf = 0, matching the FLV calculation above).
   */

  sf32_i2c_putreg(SF32_I2C_CR, SF32_I2C_CR_MODE_FS | SF32_I2C_CR_SCLE);
  sf32_i2c_putreg(SF32_I2C_IER, 0);
  sf32_i2c_putreg(SF32_I2C_SAR, 0);

  modifyreg32(SF32_I2C1_BASE + SF32_I2C_LCR, SF32_I2C_LCR_FLV,
              flv << SF32_I2C_LCR_FLV_POS);

  /* The HAL also fills SLV; it only matters for the bus-reset helper, but
   * matching it keeps the register state identical to the vendor driver.
   */

  modifyreg32(SF32_I2C1_BASE + SF32_I2C_LCR, SF32_I2C_LCR_SLV,
              SF32_I2C_LCR_SLV);

  /* 4. Readback: a controller that silently ignored the write would look
   *    "configured" until the first transaction failed.
   */

  if (state != NULL)
    {
      state->cr    = sf32_i2c_getreg(SF32_I2C_CR);
      state->lcr   = sf32_i2c_getreg(SF32_I2C_LCR);
      state->sr    = sf32_i2c_getreg(SF32_I2C_SR);
      state->enr1  = getreg32(SF32_RCC_ENR1);
      state->pad22 = sf32_pinmux_pad_read(22);
      state->pad23 = sf32_pinmux_pad_read(23);
      state->flv   = (state->lcr & SF32_I2C_LCR_FLV) >>
                     SF32_I2C_LCR_FLV_POS;
    }

  if ((sf32_i2c_getreg(SF32_I2C_CR) &
       (SF32_I2C_CR_MODE_FS | SF32_I2C_CR_SCLE)) !=
      (SF32_I2C_CR_MODE_FS | SF32_I2C_CR_SCLE))
    {
      _err("ERROR: I2C1 CR readback 0x%08lx\n",
           (unsigned long)sf32_i2c_getreg(SF32_I2C_CR));
      ret = -EIO;
    }

  if (((sf32_i2c_getreg(SF32_I2C_LCR) & SF32_I2C_LCR_FLV) >>
       SF32_I2C_LCR_FLV_POS) != flv)
    {
      _err("ERROR: I2C1 LCR.FLV readback 0x%08lx, expected %lu\n",
           (unsigned long)sf32_i2c_getreg(SF32_I2C_LCR),
           (unsigned long)flv);
      ret = -EIO;
    }

  if ((getreg32(SF32_RCC_ENR1) & SF32_RCC_ENR1_I2C1) == 0)
    {
      _err("ERROR: I2C1 clock gate did not stay enabled\n");
      ret = -EIO;
    }

  return ret;
}
