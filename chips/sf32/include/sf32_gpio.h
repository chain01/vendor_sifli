/****************************************************************************
 * vendor/sifli/chips/sf32/include/sf32_gpio.h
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

/* Minimal HPSYS GPIO access for M2-A1.
 *
 * This is deliberately not a /dev/gpio driver and not the NuttX GPIO lower
 * half: the first M2 batch only needs to prove that the board owns its pads
 * and can read a level.  A configuration that asks for CONFIG_DEV_GPIO still
 * fails the build (sf32_gpio_unimplemented.c), so nobody can mistake this for
 * finished GPIO support.
 *
 * Register facts (SiFli-SDK drivers/cmsis/sf32lb57x/register.h, gpio1.h):
 *
 *   GPIO1 base            0x500a0000           register.h:465
 *   bank stride           0x80                 gpio1.h struct (20 regs +
 *                                              4+3+5 reserved words)
 *   DIR0      +0x00       input level          (read the pad state here)
 *   DOR0      +0x04       output data
 *   DOSR0     +0x08       output data set
 *   DOCR0     +0x0c       output data clear
 *   DOER0     +0x10       output enable
 *   DOESR0    +0x14       output enable set
 *   DOECR0    +0x18       output enable clear
 *
 * The PA bank is GPIO1 bank 0, so PA00..PA31 are bits 0..31 of these
 * registers.  GPIO2_BASE is 0 in the same header, i.e. the PB bank is not
 * described there; this port therefore refuses PB pins instead of guessing an
 * address.
 *
 * The pad itself (function select, pull, input enable) is configured through
 * sf32_pinmux.h; GPIO only controls direction and level.
 */

#ifndef __VENDOR_SIFLI_CHIPS_SF32_INCLUDE_SF32_GPIO_H
#define __VENDOR_SIFLI_CHIPS_SF32_INCLUDE_SF32_GPIO_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdint.h>
#include <stdbool.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define SF32_GPIO1_BASE          0x500a0000

#define SF32_GPIO_BANK_STRIDE    0x80

#define SF32_GPIO_DIR            0x00   /* input level                     */
#define SF32_GPIO_DOR            0x04   /* output data                     */
#define SF32_GPIO_DOSR           0x08   /* output data set                 */
#define SF32_GPIO_DOCR           0x0c   /* output data clear               */
#define SF32_GPIO_DOER           0x10   /* output enable                   */
#define SF32_GPIO_DOESR          0x14   /* output enable set               */
#define SF32_GPIO_DOECR          0x18   /* output enable clear             */

/* PA00..PA31 live in bank 0 */

#define SF32_GPIO_PA_BANK        0

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

#ifdef __cplusplus
extern "C"
{
#endif

/* Read the level currently seen on a PA pad (0 or 1).  Returns -ENODEV for a
 * pin outside the PA range rather than reading a made-up address.
 */

int sf32_gpio_read(unsigned int pin);

/* Drive a PA pad as a push-pull output with the given level. */

int sf32_gpio_output(unsigned int pin, bool level);

/* Return the pad to input (high impedance) mode. */

int sf32_gpio_input(unsigned int pin);

/* Read the PA-bank output-enable register (DOER).  Used by the board's pad
 * ownership check so board code does not need kernel register helpers.
 */

uint32_t sf32_gpio_output_mask(void);

#ifdef __cplusplus
}
#endif

#endif /* __VENDOR_SIFLI_CHIPS_SF32_INCLUDE_SF32_GPIO_H */
