/****************************************************************************
 * vendor/sifli/chips/sf32/sf32_start.c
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

/* SF32LB57 HCPU reset entry point.
 *
 * This is the M1A build wiring, not a validated boot path.  It performs only
 * the operations that are required to enter C code and hand over to nx_start():
 *
 *   1. mask interrupts (the bootloader state of PRIMASK is not confirmed)
 *   2. point VTOR at our own vector table (do not trust the inherited value)
 *   3. configure the FPU (CPACR) before any float instruction is emitted
 *   4. clear .bss
 *   5. copy .data and .ramfunc from their load addresses
 *   6. call nx_start()
 *
 * Deliberately NOT done here:
 *   - no HAL_Init(), no RT-Thread, no SDK system_bf0_ap.c SystemInit()
 *   - no PLL/clock reconfiguration, no PMU/LDO programming
 *   - no MPI2/PSRAM re-initialisation (the bootloader already provides XIP)
 *   - no MPU/cache programming
 *
 * Every one of those is either provided by the bootloader under an unconfirmed
 * contract or belongs to a later batch (M1B/M1C).  See docs/boot-contract.md.
 * Enabling the corresponding configuration from here fails at compile time
 * instead of silently doing nothing.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>
#include <nuttx/init.h>

#include <stdint.h>
#include <debug.h>

#include <arch/barriers.h>

#include "arm_internal.h"
#include "sf32lb57x/sf32lb57_irq.h"
#include "sf32lb57x/sf32lb57_memorymap.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* M1A scope guards.  These are intentional build breaks: a configuration
 * that asks for a feature this batch does not implement must not produce a
 * binary that pretends to support it.
 */

#if defined(CONFIG_ARMV8M_ICACHE) || defined(CONFIG_ARMV8M_DCACHE)
#  error "SF32LB57: cache initialisation is not implemented yet (M1B/M1D)"
#endif

#if defined(CONFIG_ARM_MPU)
#  error "SF32LB57: MPU configuration is not implemented yet (M1D)"
#endif

#if defined(CONFIG_ARCH_RAMVECTORS)
#  error "SF32LB57: RAM vector table support is not implemented yet"
#endif

#if defined(CONFIG_BUILD_PROTECTED) || defined(CONFIG_BUILD_KERNEL)
#  error "SF32LB57: first port supports the flat build only"
#endif

/* System Control Block Vector Table Offset Register */

#define SF32_SCB_VTOR               (0xe000ed08)

/* ARMv8-M system control registers needed to sanitise the inherited state */

#define SF32_SCB_ICSR               (0xe000ed04)  /* bit 25: PENDSTCLR */
#define SF32_SCB_ICSR_PENDSTCLR     (1u << 25)
#define SF32_SYST_CSR               (0xe000e010)  /* SYST_CSR */
#define SF32_SYST_RVR               (0xe000e014)  /* SYST_RVR */
#define SF32_SYST_CVR               (0xe000e018)  /* SYST_CVR */

/* Pointer to the bring-up UART probe (chips/sf32/sf32_lowputc.c).  It is
 * declared here instead of in a header because it has exactly one caller.
 */

void sf32_early_console_probe(void);

/****************************************************************************
 * Public Data
 ****************************************************************************/

/* g_idle_topstack: the IDLE thread stack sits directly above .bss and the
 * heap starts above the IDLE stack.  The value must stay inside the linker
 * RAM window; the linker script asserts the same boundary.
 */

const uintptr_t g_idle_topstack = (uintptr_t)_ebss +
                                  CONFIG_IDLETHREAD_STACKSIZE;

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: __start
 *
 * Description:
 *   Reset entry point, called from the ARMv8-M vector table trampoline
 *   (arch/arm/src/arm_m/arm_vectors.c:start()).  That trampoline has already
 *   loaded MSP from vector[0] and is the Thumb entry referenced by vector[1].
 *
 ****************************************************************************/

void __start(void)
{
  const uint32_t *src;
  uint32_t *dest;

  /* Interrupts must stay masked until NuttX owns the NVIC. */

  __asm__ __volatile__ ("cpsid i" : : : "memory");

  /* The previous stage (SFBL / SDK firmware) is entered through run_img()
   * with "LDR SP,[dest]; LDR PC,[dest,#4]" and hands over an unknown
   * interrupt-masking state.  NuttX only manipulates PRIMASK, so a leftover
   * BASEPRI would silently keep interrupts masked forever.
   */

  __asm__ __volatile__ ("msr basepri, %0" : : "r"(0) : "memory");

  /* The SFBL bootloader leaves MSPLIM pointing into its own stack area; the
   * ARMv8-M vector trampoline clears it before its first push (see
   * arch/arm/src/arm_m/arm_vectors.c).  Clear it once more here so the state
   * is owned by this file even if the trampoline is ever changed, and so a
   * stale PSPLIM cannot break the first exception entry.
   */

  __asm__ __volatile__ ("mov r0, #0\n\t"
                        "msr msplim, r0\n\t"
                        "msr psplim, r0"
                        :
                        :
                        : "r0", "memory");

  /* Do not inherit a running system tick: from here on the tick belongs to
   * NuttX (M1C).  Disable SysTick, clear its pending bit and stop counting.
   */

  putreg32(0, SF32_SYST_CSR);
  putreg32(0, SF32_SYST_RVR);
  putreg32(0, SF32_SYST_CVR);
  putreg32(SF32_SCB_ICSR_PENDSTCLR, SF32_SCB_ICSR);

  /* Install our vector table before anything can fault. */

  putreg32((uint32_t)_vectors, SF32_SCB_VTOR);
  UP_MB();

  /* Enable the FPU (CP10/CP11) before any floating point code runs. */

#ifdef CONFIG_ARCH_FPU
  arm_fpuconfig();
#endif

  /* Bring the console port up before the driver is registered, so that the
   * boot markers and any later kernel message use the real line settings.
   */

#ifdef USE_EARLYSERIALINIT
  arm_earlyserialinit();
#endif

  /* Boot stage markers on the early polled console.  They are the only
   * runtime evidence available before NuttX has a console device, and they
   * are what M1B acceptance asks for ("实板启动阶段标记").  They cost a few
   * microseconds at 1 Mbaud and do not touch any global state.
   */

  sf32_early_console_probe();
  arm_lowputs("\r\nSF32:M1B entry\r\n");

  /* Clear .bss */

#ifndef CONFIG_ARCH_SKIP_ZERO_BSS
  for (dest = (uint32_t *)_sbss; dest < (uint32_t *)_ebss; )
    {
      *dest++ = 0;
    }
#endif

  /* Copy initialised data from its load address in external NOR */

  for (src = (const uint32_t *)_eronly, dest = (uint32_t *)_sdata;
       dest < (uint32_t *)_edata; )
    {
      *dest++ = *src++;
    }

  /* Copy the RAM-resident functions.  The section exists in the linker
   * script; it is empty unless CONFIG_ARCH_RAMFUNCS is enabled.
   */

#ifdef CONFIG_ARCH_RAMFUNCS
  for (src = (const uint32_t *)_framfuncs, dest = (uint32_t *)_sramfuncs;
       dest < (uint32_t *)_eramfuncs; )
    {
      *dest++ = *src++;
    }
#endif

  UP_MB();

  arm_lowputs("SF32:M1B data ready\r\n");

  /* Hand over to the common NuttX start logic.  nx_start() initialises the
   * interrupt system (up_irqinitialize), the heap and the scheduler, and it
   * enables interrupts only when the system is ready.
   */

  arm_lowputs("SF32:M1B nx_start\r\n");

  nx_start();

  /* nx_start() must not return.  Do not spin silently: report and panic so
   * the failure is visible instead of looking like a hang during bring-up.
   */

  _err("PANIC!!! nx_start() returned\n");
  PANIC();
}
