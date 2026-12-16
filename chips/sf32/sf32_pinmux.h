/****************************************************************************
 * vendor/sifli/chips/sf32/sf32_pinmux.h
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

/* Minimal SF32LB57 HPSYS pad configuration.
 *
 * This is NOT a GPIO driver: it only provides the read-modify-write helper the
 * console needs to own its two pins.  General GPIO support stays out of scope
 * (CONFIG_DEV_GPIO still fails the build on purpose).
 *
 * Register layout (SiFli-SDK drivers/cmsis/sf32lb57x/hpsys_pinmux.h):
 *
 *   one 32-bit register per pad, at PINMUX1_BASE + PAD_PA00_OFFSET + 4*n
 *
 *   FSEL [7:0]   function select
 *   PE   [8]     pull enable
 *   PS   [9]     pull select (1 = pull-up)
 *   IE   [10]    input enable
 *   IS   [11]    input schmitt trigger
 *   SR   [12]    slew rate
 *   DS0  [13]    drive strength bit 0
 *   DS1  [14]    drive strength bit 1
 *   POE  [15]    pad output enable override
 *
 * Bits above 15 are reserved and are preserved by the helper.
 */

#ifndef __VENDOR_SIFLI_CHIPS_SF32_SF32_PINMUX_H
#define __VENDOR_SIFLI_CHIPS_SF32_SF32_PINMUX_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdint.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define SF32_PINMUX1_BASE        0x50003000

/* PAD_SA00..SA12 = 13 entries, PAD_SB00..SB12 = 13 entries, then PAD_PA00. */

#define SF32_PAD_PA00_OFFSET     0x68
#define SF32_PAD_OFFSET(pad)     (SF32_PAD_PA00_OFFSET + 4 * (pad))

/* Field bits */

#define SF32_PINMUX_FSEL_MASK    0x000000ffu
#define SF32_PINMUX_PE           (1u << 8)   /* pull enable */
#define SF32_PINMUX_PS           (1u << 9)   /* pull select: 1 = up */
#define SF32_PINMUX_IE           (1u << 10)  /* input enable */
#define SF32_PINMUX_IS           (1u << 11)  /* input schmitt */
#define SF32_PINMUX_SR           (1u << 12)  /* slew rate */
#define SF32_PINMUX_DS0          (1u << 13)
#define SF32_PINMUX_DS1          (1u << 14)
#define SF32_PINMUX_POE          (1u << 15)

#define SF32_PINMUX_FIELD_MASK   0x0000ffffu

/* Function select values used by this port (bf0_pin_const.h) */

#define SF32_PA18_FUNC_GPIO       0
#define SF32_PA18_FUNC_USART1_RXD 1
#define SF32_PA19_FUNC_GPIO       0
#define SF32_PA19_FUNC_USART1_TXD 1

/* M2-A1 pads.  Function 0 is GPIO on every one of them (bf0_pin_const.c
 * pad_pa21/22/23_fsel_func_tbl).  PA22/PA23 carry I2C1 SCL/SDA in the final
 * wiring, but that path does not use the pad FSEL at all - it is routed
 * through HPSYS_CFG.I2C1_PINR (bf0_hal_pinmux.c HAL_PIN_SetI2cFunc) - so the
 * pads stay GPIO until the I2C batch programs that register.
 */

#define SF32_PA21_FUNC_GPIO       0
#define SF32_PA22_FUNC_GPIO       0
#define SF32_PA23_FUNC_GPIO       0

/* Input with pull-up: enough for the AW9523 INTN line (open drain, board has
 * no external pull-up on PA21) and for the two I2C pads before they are
 * routed to the controller.
 */

#define SF32_BOARD_INPUT_PAD_FLAGS \
  (SF32_PINMUX_PE | SF32_PINMUX_PS | SF32_PINMUX_IE | SF32_PINMUX_IS)

#define SF32_BOARD_INPUT_PAD_VALUE(func) \
  ((SF32_PINMUX_FSEL_MASK & (uint32_t)(func)) | SF32_BOARD_INPUT_PAD_FLAGS)

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

#ifndef __ASSEMBLY__

#undef EXTERN
#if defined(__cplusplus)
#define EXTERN extern "C"
extern "C"
{
#else
#define EXTERN extern
#endif

/****************************************************************************
 * Name: sf32_pinmux_pad_config
 *
 * Description:
 *   Apply the given field set to one HPSYS pad, preserving the reserved bits
 *   above bit 15 and every bit that is not part of the supplied mask.
 *
 * Input Parameters:
 *   pad   - pad number inside the PA group (0..57)
 *   set   - field values to OR in (FSEL/PE/PS/IE/IS/SR/DS0/DS1/POE)
 *   clear - field bits to clear first
 *
 * Returned Value:
 *   The value read back from the pad register after the write.  The caller
 *   can compare it with the expected value; the console setup does that and
 *   reports a mismatch instead of assuming success.
 *
 ****************************************************************************/

uint32_t sf32_pinmux_pad_config(unsigned int pad, uint32_t set,
                                uint32_t clear);

/****************************************************************************
 * Name: sf32_pinmux_console_init
 *
 * Description:
 *   Configure PA18 (USART1_RXD) and PA19 (USART1_TXD) for the board console.
 *
 *   Values are the ones measured as working on this board (pad readback
 *   0x4f01): FSEL 1 (DED_USART1_RXD/TXD), pull-up, input enable, schmitt
 *   trigger, drive strength 0b10.  The receive/transmit direction is derived
 *   from FSEL, so both pins carry the same pad flags.
 *
 * Returned Value:
 *   Zero (OK) when both pads read back as configured, -EIO otherwise.
 *
 ****************************************************************************/

int sf32_pinmux_console_init(void);

/****************************************************************************
 * Name: sf32_pinmux_board_init
 *
 * Description:
 *   Take ownership of the M2-A1 pads: PA21 (AW9523 INTN, input with pull-up)
 *   and PA22/PA23 (the board's I2C1 SCL/SDA pads, held as inputs with pull-up
 *   until the I2C batch routes them through HPSYS_CFG.I2C1_PINR).
 *
 *   Each pad is written and read back; a mismatch is reported and the call
 *   returns -EIO instead of pretending the pad is configured.
 *
 * Returned Value:
 *   Zero (OK) or -EIO on a readback mismatch.
 *
 ****************************************************************************/

int sf32_pinmux_board_init(void);

/****************************************************************************
 * Name: sf32_pinmux_pad_read
 *
 * Description:
 *   Read a pad register without modifying it (diagnostics / readback).
 *
 ****************************************************************************/

uint32_t sf32_pinmux_pad_read(unsigned int pad);

#undef EXTERN
#if defined(__cplusplus)
}
#endif

#endif /* __ASSEMBLY__ */

#endif /* __VENDOR_SIFLI_CHIPS_SF32_SF32_PINMUX_H */
