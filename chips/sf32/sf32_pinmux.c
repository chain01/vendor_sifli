/****************************************************************************
 * vendor/sifli/chips/sf32/sf32_pinmux.c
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

/* Console pin muxing for the SF32LB57GY LCD board.
 *
 * The console used to inherit PA18/PA19 from the bootloader ("the pads happen
 * to be right"); the review classified that as an outstanding debt: the board
 * must own its console initialization.  This file takes ownership of exactly
 * those two pads and nothing else.
 *
 * Nothing here is a general GPIO driver.  CONFIG_DEV_GPIO still breaks the
 * build, so a configuration that expects GPIO support fails loudly instead of
 * getting a half driver.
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
#include "include/sf32_gpio.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Pad flags for both console pins: pull-up, input enable, schmitt trigger,
 * drive strength 0b10.  This is exactly the value measured as working on the
 * board (pad register 0x4f01), so taking ownership does not change the
 * electrical configuration.
 */

#define SF32_CONSOLE_PAD_FLAGS \
  (SF32_PINMUX_PE | SF32_PINMUX_PS | SF32_PINMUX_IE | \
   SF32_PINMUX_IS | SF32_PINMUX_DS1)

#define SF32_CONSOLE_PAD_VALUE(func) \
  ((SF32_PINMUX_FSEL_MASK & (uint32_t)(func)) | SF32_CONSOLE_PAD_FLAGS)

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: sf32_pinmux_pad_config
 ****************************************************************************/

uint32_t sf32_pinmux_pad_config(unsigned int pad, uint32_t set,
                                uint32_t clear)
{
  uintptr_t reg = SF32_PINMUX1_BASE + SF32_PAD_OFFSET(pad);
  uint32_t  old = getreg32(reg);
  uint32_t  new;

  /* Read-modify-write: only the pad fields above are touched, and within
   * them only the bits the caller asked for.  Reserved bits stay as they are.
   */

  new  = old;
  new &= ~(clear & SF32_PINMUX_FIELD_MASK);
  new |= (set & SF32_PINMUX_FIELD_MASK);
  putreg32(new, reg);

  return getreg32(reg);
}

/****************************************************************************
 * Name: sf32_pinmux_console_init
 ****************************************************************************/

int sf32_pinmux_console_init(void)
{
  uint32_t expect18;
  uint32_t expect19;
  uint32_t got18;
  uint32_t got19;
  int      ret = OK;

  expect18 = SF32_CONSOLE_PAD_VALUE(SF32_PA18_FUNC_USART1_RXD);
  expect19 = SF32_CONSOLE_PAD_VALUE(SF32_PA19_FUNC_USART1_TXD);

  got18 = sf32_pinmux_pad_config(18, expect18,
                                 SF32_PINMUX_FIELD_MASK);
  got19 = sf32_pinmux_pad_config(19, expect19,
                                 SF32_PINMUX_FIELD_MASK);

  /* Verify instead of assuming: a pad that does not take the write means the
   * console will be dead or noisy later, which is much harder to diagnose
   * than an explicit error here.  Compare only the fields this layer owns;
   * the helper deliberately preserves the reserved bits above them.
   */

  if ((got18 & SF32_PINMUX_FIELD_MASK) !=
      (expect18 & SF32_PINMUX_FIELD_MASK))
    {
      _err("ERROR: PA18 pad readback 0x%08lx, expected 0x%08lx\n",
           (unsigned long)(got18 & SF32_PINMUX_FIELD_MASK),
           (unsigned long)expect18);
      ret = -EIO;
    }

  if ((got19 & SF32_PINMUX_FIELD_MASK) !=
      (expect19 & SF32_PINMUX_FIELD_MASK))
    {
      _err("ERROR: PA19 pad readback 0x%08lx, expected 0x%08lx\n",
           (unsigned long)(got19 & SF32_PINMUX_FIELD_MASK),
           (unsigned long)expect19);
      ret = -EIO;
    }

  return ret;
}

/****************************************************************************
 * Name: sf32_pinmux_pad_read
 ****************************************************************************/

uint32_t sf32_pinmux_pad_read(unsigned int pad)
{
  return getreg32(SF32_PINMUX1_BASE + SF32_PAD_OFFSET(pad));
}

/****************************************************************************
 * Name: sf32_pinmux_board_init
 *
 * Description:
 *   M2-A1 pad ownership: PA21 (AW9523 INTN) and PA22/PA23 (I2C1 SCL/SDA pads,
 *   held as GPIO inputs until the I2C controller routing is programmed).
 *
 *   The three pads are written one at a time and each is read back and
 *   compared.  A failed pad leaves the previous ones configured and returns
 *   -EIO: partial progress is visible in the log rather than hidden.
 *
 ****************************************************************************/

int sf32_pinmux_board_init(void)
{
  static const struct
  {
    unsigned int pad;
    uint32_t     func;
    const char  *name;
  } pads[] =
  {
    { 21, SF32_PA21_FUNC_GPIO, "PA21 (AW9523 INTN)" },
    { 22, SF32_PA22_FUNC_GPIO, "PA22 (I2C1 SCL)" },
    { 23, SF32_PA23_FUNC_GPIO, "PA23 (I2C1 SDA)" },
  };

  unsigned int i;

  for (i = 0; i < sizeof(pads) / sizeof(pads[0]); i++)
    {
      uint32_t expect = SF32_BOARD_INPUT_PAD_VALUE(pads[i].func);
      uint32_t got;
      uint32_t doer;

      /* Input enable in the pad (IE) does not revoke the GPIO block's output
       * enable.  If the previous stage drove these pins, switching the pad to
       * GPIO would leave it driving the AW9523 INTN / I2C lines while this
       * function claimed success (review C4).  Clear the direction bit first,
       * then configure the pad.
       */

      putreg32(1u << pads[i].pad,
               SF32_GPIO1_BASE + SF32_GPIO_PA_BANK * SF32_GPIO_BANK_STRIDE +
               SF32_GPIO_DOECR);

      doer = getreg32(SF32_GPIO1_BASE +
                      SF32_GPIO_PA_BANK * SF32_GPIO_BANK_STRIDE +
                      SF32_GPIO_DOER);
      if ((doer & (1u << pads[i].pad)) != 0)
        {
          _err("ERROR: %s output enable did not clear (DOER=0x%08lx)\n",
               pads[i].name, (unsigned long)doer);
          return -EIO;
        }

      got = sf32_pinmux_pad_config(pads[i].pad, expect,
                                   SF32_PINMUX_FIELD_MASK);
      if ((got & SF32_PINMUX_FIELD_MASK) !=
          (expect & SF32_PINMUX_FIELD_MASK))
        {
          _err("ERROR: %s pad readback 0x%08lx, expected 0x%08lx\n",
               pads[i].name, (unsigned long)(got & SF32_PINMUX_FIELD_MASK),
               (unsigned long)expect);
          return -EIO;
        }
    }

  return OK;
}
