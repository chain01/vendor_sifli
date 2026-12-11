/* SPDX-License-Identifier: Apache-2.0 */
#include <nuttx/config.h>
#include <nuttx/init.h>
#include <arch/chip/perf.h>
#include <arch/board/board.h>
#include <nuttx/timers/arch_timer.h>
#include "arm_internal.h"
#include "nvic.h"
#include "systick.h"
#include "sf57_regs.h"

extern void sf57_uart_setup(void);
#ifdef CONFIG_ARM_MPU
extern void sf57_memory_protection(void);
#endif
extern const uint32_t _framfuncs[];
extern uint32_t _sramfuncs[], _eramfuncs[];

const uintptr_t g_idle_topstack = (uintptr_t)_ebss + CONFIG_IDLETHREAD_STACKSIZE;

void sf57_start(void)
{
  uint32_t *dest;
  const uint32_t *src;

  __asm__ volatile ("cpsid i" ::: "memory");
  putreg32((uintptr_t)_vectors, NVIC_VECTAB);
  putreg32(0, NVIC_SYSTICK_CTRL);
  for (dest = (uint32_t *)_sbss; dest < (uint32_t *)_ebss; )
    {
      *dest++ = 0;
    }

  for (src = (const uint32_t *)_eronly, dest = (uint32_t *)_sdata;
       dest < (uint32_t *)_edata; )
    {
      *dest++ = *src++;
    }

  for (src = _framfuncs, dest = _sramfuncs; dest < _eramfuncs; )
    {
      *dest++ = *src++;
    }

  /* Switch to the already running crystal before selecting a divide by one. */
  modifyreg32(SF57_RCC_CSR, 3, SF57_SYSCLK_HXT48 | SF57_PERICLK_HXT48);
  modifyreg32(SF57_RCC_CFGR, 0xff, 1);
  sf57_uart_setup();
  sf57_tick_clock();
#ifdef CONFIG_ARCH_FPU
  arm_fpuconfig();
#endif
#ifdef CONFIG_ARM_MPU
  sf57_memory_protection();
#endif
#ifdef CONFIG_SF57_CPUFREQ
  sf57_clock_boot();
#endif
  nx_start();
}

void up_timer_initialize(void)
{
  up_timer_set_lowerhalf(systick_initialize(false, BOARD_SYSTICK_CLOCK, -1));
}
