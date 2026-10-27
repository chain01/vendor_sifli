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
#include <arch/board/board.h>

#include "arm_internal.h"
#include "nvic.h"
#include "sf32lb57x/sf32lb57_irq.h"
#include "sf32lb57x/sf32lb57_memorymap.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* M1A scope guards.  These are intentional build breaks: a configuration
 * that asks for a feature this batch does not implement must not produce a
 * binary that pretends to support it.
 *
 * The I-cache is allowed by batch C: the image executes in place from SPI NOR
 * (0x12200000), and with the cache off the measured USART interrupt handler
 * took ~340 us per character - far longer than the 10 us byte time at
 * 1 Mbaud, which is what destroyed burst input.  Enabling the I-cache is a
 * read-only optimisation here (no self-modifying code, no DMA into flash), so
 * it needs no maintenance hooks.  The D-cache is still refused: it would
 * change how every DMA-capable buffer has to be handled.
 */

#if defined(CONFIG_ARMV8M_DCACHE)
#  error "SF32LB57: data cache needs DMA coherency work first (M3)"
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

/* arm_internal.h only declares the .ramfunc linker symbols when
 * CONFIG_ARCH_RAMFUNCS is set.  This port copies that section whenever it is
 * non-empty (review B5: a config-gated copy can leave code linked into RAM but
 * never copied), so the symbols are needed either way.
 */

#ifndef CONFIG_ARCH_RAMFUNCS
extern const uint8_t _framfuncs[];
extern uint8_t _sramfuncs[];
extern uint8_t _eramfuncs[];
#endif

/****************************************************************************
 * Public Data
 ****************************************************************************/

/* Cache control words captured at boot.  Recorded instead of assumed: a
 * bootloader may leave the I-cache enabled, so the config alone never proves
 * the hardware state.  Filled by the CONFIG_SF32_ICACHE block in __start().
 */

uint32_t g_sf32_cfgcon_entry;
uint32_t g_sf32_cfgcon_after;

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

  /* Copy the RAM-resident functions.
   *
   * Unconditional on purpose (review B5): the linker script always collects
   * .ramfunc, so a config-gated copy could produce "linked into RAM but never
   * copied", i.e. execution of uninitialised RAM.  Copying an empty section
   * costs nothing, so there is no configuration in which the two disagree.
   */

  for (src = (const uint32_t *)_framfuncs, dest = (uint32_t *)_sramfuncs;
       dest < (uint32_t *)_eramfuncs; )
    {
      *dest++ = *src++;
    }

  /* Prove the copy instead of trusting it: after a RAM-placement change, a
   * mismatch here is the difference between "the function runs" and "the CPU
   * jumps into a half-initialised section".
   */

#ifdef CONFIG_DEBUG_ASSERTIONS
  for (src = (const uint32_t *)_framfuncs, dest = (uint32_t *)_sramfuncs;
       dest < (uint32_t *)_eramfuncs; )
    {
      if (*dest != *src)
        {
          break;
        }

      dest++;
      src++;
    }

  if (dest != (const uint32_t *)_eramfuncs)
    {
      /* No console is guaranteed yet; the fault handler at least reports the
       * PC/LR and stack for whoever reads the log.
       */

      _err("PANIC!!! .ramfunc copy mismatch at %p\n", dest);
      PANIC();
    }
#endif

  UP_MB();

  /* The C runtime (bss/data/ramfunc) is now valid: from here on it is safe to
   * touch driver state.  Console bring-up must happen *after* this point -
   * sf32_setup() reads dev->priv (a .data object) and would otherwise program
   * a stale base address and baud rate (review issue R1).
   */

#ifdef CONFIG_SF32_ICACHE
  /* Everything that follows executes in place from SPI NOR.
   *
   * Order follows the vendor's STAR-MC1 core implementation (SiFli SDK
   * d0a932f8, core_mstar.h): barrier -> invalidate -> barrier -> enable ->
   * barrier.  Without the DSB/ISB between ICIALLU and the enable, the cache
   * control write can be observed before the invalidation completes.
   *
   * The entry state is recorded rather than assumed: a bootloader may have
   * left the I-cache on, and "CONFIG off" alone would never prove the
   * hardware was off.  The D-cache is not touched here; if a future stage
   * finds CFGCON.DC set at entry, discarding dirty lines without a rule for
   * their contents would be wrong, so that stays a contract question.
   */

  g_sf32_cfgcon_entry = getreg32(NVIC_CFGCON);

  UP_MB();                          /* DSB + ISB */
  putreg32(0, NVIC_ICIALLU);        /* invalidate the whole I-cache */
  UP_MB();
  modifyreg32(NVIC_CFGCON, 0, NVIC_CFGCON_IC);
  UP_MB();

  g_sf32_cfgcon_after = getreg32(NVIC_CFGCON);
#endif

#ifdef USE_EARLYSERIALINIT
  arm_earlyserialinit();
#endif

  /* Diagnostic builds time the interrupt handler with the DWT cycle counter.
   * Enable it here, once, with the measured core clock; up_perf_gettime() is
   * then a single register read.  Off for any normal build.
   */

#ifdef CONFIG_ARCH_PERF_EVENTS
  up_perf_init((void *)(uintptr_t)BOARD_HCLK_FREQUENCY);
#endif

  /* Boot stage markers.  Compile-time optional: they are bring-up evidence,
   * not normal console traffic (CONFIG_SF32_EARLY_DEBUG).
   */

#ifdef CONFIG_SF32_EARLY_DEBUG
  sf32_early_console_probe();
  arm_lowputs("\r\nSF32:M1B runtime ready\r\n");

#ifdef CONFIG_SF32_ICACHE
  /* Cache state as found and as programmed.  Kept in the diagnostic build:
   * it is the only direct evidence that the bootloader's setting was what we
   * think it was.
   */

  {
    char line[80];
    snprintf(line, sizeof(line), "SF32:ICACHE cfgcon entry=0x%08lx now=0x%08lx\r\n",
             (unsigned long)g_sf32_cfgcon_entry,
             (unsigned long)g_sf32_cfgcon_after);
    arm_lowputs(line);
  }
#endif
#endif

  /* Hand over to the common NuttX start logic.  nx_start() initialises the
   * interrupt system (up_irqinitialize), the heap and the scheduler, and it
   * enables interrupts only when the system is ready.
   */

#ifdef CONFIG_SF32_EARLY_DEBUG
  arm_lowputs("SF32:M1B nx_start\r\n");
#endif

  nx_start();

  /* nx_start() must not return.  Do not spin silently: report and panic so
   * the failure is visible instead of looking like a hang during bring-up.
   */

  _err("PANIC!!! nx_start() returned\n");
  PANIC();
}
