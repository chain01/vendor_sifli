/****************************************************************************
 * vendor/sifli/boards/sf32lb57gy_lcd/include/board.h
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

#ifndef __VENDOR_SIFLI_BOARDS_SF32LB57GY_LCD_INCLUDE_BOARD_H
#define __VENDOR_SIFLI_BOARDS_SF32LB57GY_LCD_INCLUDE_BOARD_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Board identity ************************************************************/

#define BOARD_NAME                    "sf32lb57gy-lcd"

/* Console (debug UART) ******************************************************
 *
 * Baseline (confirmed on the running SDK firmware, see
 * docs/SF32LB57GY-BOARD.md):
 *   USART1, PA18 = RXD, PA19 = TXD, 1000000 baud, 8N1, no flow control.
 *
 * What is NOT confirmed yet: the USART1 kernel clock and the divider that the
 * SDK firmware uses.  No BRR value is invented here; M1C must derive it from
 * a confirmed clock tree entry.  In M1A the polled up_putc() only works if
 * the previous stage left USART1 enabled.
 */

#define BOARD_CONSOLE_USART           1
#ifdef CONFIG_SF32_USART1_BAUD
#  define BOARD_CONSOLE_BAUD          CONFIG_SF32_USART1_BAUD
#else
#  define BOARD_CONSOLE_BAUD          1000000
#endif
#define BOARD_CONSOLE_RX_PORT         0     /* GPIO port A */
#define BOARD_CONSOLE_RX_PIN          18
#define BOARD_CONSOLE_TX_PORT         0     /* GPIO port A */
#define BOARD_CONSOLE_TX_PIN          19

/* Clocks ********************************************************************
 *
 * Measured on the board with the debugger on 2026-10-26, while the kernel was
 * running:
 *
 *   HPSYS_RCC.CSR    = 0x000010a3 -> SEL_SYS = 3 (RCC_SYSCLK_DLL1)
 *   HPSYS_RCC.DLL1CR = 0x8203ba55 -> EN = 1, STG = 5
 *                       DLL frequency = STG * 24 MHz + 24 MHz = 144 MHz
 *                       (SiFli HAL: DLL_STG_STEP 24000000, DLL_MIN_FREQ
 *                        24000000 - same formula as HAL_RCC_HCPU_GetDLLFreq)
 *   HPSYS_RCC.CFGR   = 0x00026101 -> HDIV = 1 (HCLK = SysCLK / 1)
 *                                    PDIV1 = 1
 *   USART1 BRR       = 0x00000030 at 1000000 8N1
 *                    -> USART1 kernel clock = baud * BRR = 48 MHz
 *
 * HCLK = 144 MHz is confirmed independently by the tick: with a 192000-count
 * SysTick reload the measured "sleep 1" took 1.40 s, i.e. the real reload
 * period is 1.333 ms -> 192000 / 1.333 ms = 144 MHz.  The 192 MHz guess came
 * from a comment in the SDK header and was wrong; the register value wins.
 *
 * The 240 MHz in the old firmware banner is what the *application* programs
 * for itself; it is not what the kernel inherits.
 */

#define BOARD_HCLK_FREQUENCY          144000000
#define BOARD_HCLK_CONFIRMED          1
#define BOARD_CONSOLE_CLOCK           48000000

/* SysTick *******************************************************************
 *
 * CONFIG_ARMV8M_SYSTICK + CONFIG_TIMER_ARCH drive the generic ARMv8-M SysTick
 * lower half with BOARD_HCLK_FREQUENCY.  The tick accuracy is validated
 * separately (see docs/validation/M1C.md); nothing here reprograms the clock
 * tree.
 */

#endif /* __VENDOR_SIFLI_BOARDS_SF32LB57GY_LCD_INCLUDE_BOARD_H */
