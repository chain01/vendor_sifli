/****************************************************************************
 * vendor/sifli/boards/sf32lb57_epd/include/board.h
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

#ifndef __VENDOR_SIFLI_BOARDS_SF32LB57_EPD_INCLUDE_BOARD_H
#define __VENDOR_SIFLI_BOARDS_SF32LB57_EPD_INCLUDE_BOARD_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Board identity ************************************************************/

#define BOARD_NAME                    "sf32lb57-epd"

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

/* HCLK is inherited from the EPD SFBL. USART1 uses the 48 MHz root. */

#ifdef CONFIG_SF32_PM
#  define BOARD_SF32_LXT 1
#  ifndef __ASSEMBLY__
void board_lowclock_initialize(void);
#  endif
#endif

#define BOARD_BOOT_HCLK_FREQUENCY     144000000
#ifdef CONFIG_SF32_PM
#  define BOARD_HCLK_FREQUENCY        48000000
#else
#  define BOARD_HCLK_FREQUENCY        BOARD_BOOT_HCLK_FREQUENCY
#endif
#define BOARD_CONSOLE_CLOCK           48000000

#endif
