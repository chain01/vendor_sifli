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
#define BOARD_CONSOLE_BAUD            1000000
#define BOARD_CONSOLE_RX_PORT         0     /* GPIO port A */
#define BOARD_CONSOLE_RX_PIN          18
#define BOARD_CONSOLE_TX_PORT         0     /* GPIO port A */
#define BOARD_CONSOLE_TX_PIN          19

/* Clocks ********************************************************************
 *
 * The running firmware banner reports HCLK = 240000000 Hz.  It was read from
 * a log, not measured, and it is not yet proven that this is the clock the
 * NuttX build will run at (the bootloader owns PLL/PMU setup in M1A).
 * Do not use these values to program a divider or a tick before M1C.
 */

#define BOARD_HCLK_FREQUENCY          240000000
#define BOARD_HCLK_CONFIRMED          0

/* SysTick *******************************************************************
 *
 * CONFIG_ARMV8M_SYSTICK / CONFIG_TIMER_ARCH are intentionally left out of the
 * M1A configuration: the chip-side up_timer_initialize() needs a confirmed
 * reference clock.  Enabling them fails the build on purpose.
 */

#endif /* __VENDOR_SIFLI_BOARDS_SF32LB57GY_LCD_INCLUDE_BOARD_H */
