/****************************************************************************
 * vendor/sifli/boards/sf32lb57gy_lcd/src/sf32lb57gy_boardcheck.c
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

/* Compile-time consistency checks for the SF32LB57GY LCD board.
 *
 * These turn a silently inconsistent configuration (Kconfig vs. chip memory
 * map vs. board header) into a build error.  They complement, but do not
 * replace, the linker ASSERT()s in scripts/ld.script: the linker checks the
 * produced image, these check the configuration that produced it.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <assert.h>
#include <stdint.h>

#include <arch/irq.h>

#include <arch/board/board.h>

#include "sf32lb57x/sf32lb57_memorymap.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define SF32LB57_CONSOLE_GPIO_PA18  18
#define SF32LB57_CONSOLE_GPIO_PA19  19

/****************************************************************************
 * Public Data
 ****************************************************************************/

/* Keep a marker in the image so the board configuration used for a given
 * ELF can be identified from the map file.
 */

const char g_sf32lb57gy_board_name[] = BOARD_NAME;

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/* NuttX RAM window must be exactly the conservative first-round window that
 * the chip memory map and the linker script agree on.
 */

_Static_assert(CONFIG_RAM_START == SF32LB57_NUTTX_RAM_BASE,
               "CONFIG_RAM_START is not the SF32LB57 NuttX RAM base");

_Static_assert(CONFIG_RAM_SIZE ==
               (SF32LB57_NUTTX_RAM_LIMIT - SF32LB57_NUTTX_RAM_BASE),
               "CONFIG_RAM_SIZE is not the SF32LB57 NuttX RAM window size");

_Static_assert(SF32LB57_NUTTX_RAM_LIMIT <= SF32LB57_HCPU_RAM_LIMIT,
               "NuttX RAM window leaves the HCPU RAM partition");

/* Interrupt table size: 16 system exceptions plus 106 peripheral lines. */

_Static_assert(NR_IRQS == 122,
               "NR_IRQS does not match the SF32LB57 HCPU interrupt table");

_Static_assert(ARMV8M_PERIPHERAL_INTERRUPTS == SF32LB57_IRQ_LINES,
               "peripheral interrupt count mismatch");

/* Stack sizes: ARMv8-M requires 8-byte stack alignment. */

_Static_assert((CONFIG_IDLETHREAD_STACKSIZE % 8) == 0,
               "IDLE thread stack must be 8-byte aligned");

_Static_assert(CONFIG_IDLETHREAD_STACKSIZE >= 1024,
               "IDLE thread stack is too small");

_Static_assert((CONFIG_ARCH_INTERRUPTSTACK % 8) == 0,
               "interrupt stack must be 8-byte aligned");

_Static_assert(CONFIG_ARCH_INTERRUPTSTACK > 7,
               "CONFIG_ARCH_INTERRUPTSTACK must be > 7 for the ARMv8-M "
               "interrupt stack trap/frame logic");

/* Console facts taken from the confirmed board baseline.  If these change the
 * board evidence has to change too.
 */

_Static_assert(BOARD_CONSOLE_USART == 1,
               "this board's debug console is USART1");

_Static_assert(BOARD_CONSOLE_RX_PIN == SF32LB57_CONSOLE_GPIO_PA18 &&
               BOARD_CONSOLE_TX_PIN == SF32LB57_CONSOLE_GPIO_PA19,
               "console pins must match PA18/PA19");

/* The baud rate is a runtime setting (CONFIG_SF32_USART1_BAUD); only sanity
 * check that it is usable at the measured 48 MHz USART clock. */

_Static_assert(BOARD_CONSOLE_BAUD >= 9600 && BOARD_CONSOLE_BAUD <= 6000000,
               "console baud must be within the USART range");
