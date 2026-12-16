/****************************************************************************
 * vendor/sifli/chips/sf32/sf32_timer.c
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

/* SF32LB57 system tick.
 *
 * The system tick is the ARMv8-M SysTick driven by the processor clock.  The
 * frequency is NOT an assumption: the clock tree was read back from the
 * running board with the debugger (2026-10-26):
 *
 *   HPSYS_RCC.CSR.SEL_SYS    = 3 -> RCC_SYSCLK_DLL1
 *   HPSYS_RCC.DLL1CR.STG     = 5 -> 5 * 24 MHz + 24 MHz = 144 MHz
 *   HPSYS_RCC.CFGR.HDIV      = 1 -> HCLK = SysCLK / 1
 *
 * So HCLK = 144 MHz at the point where this kernel runs.  This file does not
 * program the PLL/DLL; it uses the fixed, inherited clock ("固定频点") and
 * leaves any clock reconfiguration to a later batch.
 *
 * The generic ARMv8-M SysTick driver owns the hardware: no second tick
 * source, no HAL tick, no SysTick handler of our own.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdint.h>

#include <arch/board/board.h>

#include <nuttx/timers/arch_timer.h>

#include "arm_internal.h"
#include "nvic.h"
#include "systick.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define SF32_SYSTICK_RELOAD  ((BOARD_HCLK_FREQUENCY / CLK_TCK) - 1)

#if SF32_SYSTICK_RELOAD > NVIC_MAX_SYSTICK_CNT
#  error "CLK_TCK is too low for the SF32LB57 core clock"
#endif

#if SF32_SYSTICK_RELOAD < NVIC_MIN_SYSTICK_CNT
#  error "CLK_TCK is too high for the SF32LB57 core clock"
#endif

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: up_timer_initialize
 *
 * Description:
 *   Start the system tick.  Called from clock_initialize() during bring-up.
 *
 ****************************************************************************/

void up_timer_initialize(void)
{
  /* Preload the reload value before enabling the timer: with a reload of
   * zero the counter would not produce a usable periodic interrupt.
   */

  putreg32(SF32_SYSTICK_RELOAD, NVIC_SYSTICK_RELOAD);

  up_timer_set_lowerhalf(systick_initialize(true, BOARD_HCLK_FREQUENCY, -1));
}
