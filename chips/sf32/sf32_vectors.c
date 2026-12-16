/****************************************************************************
 * vendor/sifli/chips/sf32/sf32_vectors.c
 *
 *   Copyright (C) 2013 Gregory Nutt. All rights reserved.
 *   Author: Gregory Nutt <gnutt@nuttx.org>
 *
 *   Copyright (C) 2012 Michael Smith. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in
 *    the documentation and/or other materials provided with the
 *    distribution.
 * 3. Neither the name NuttX nor the names of its contributors may be
 *    used to endorse or promote products derived from this software
 *    without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS
 * FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE
 * COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING,
 * BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS
 * OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED
 * AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN
 * ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 *
 ****************************************************************************/

/* Adapted from NuttX arm_m/arm_vectors.c. The SF32 bootloader can
 * leave the previous stack limits above the new image's initial MSP.
 * Clear them before any push, then let NuttX set its IRQ stack limits.
 * Keep the generic exception dispatch and the NuttX idle stack layout.
 */

#include <nuttx/config.h>

#include "chip.h"
#include "arm_internal.h"
#include "ram_vectors.h"
#include "nvic.h"

extern void __start(void);
extern void exception_common(void);
extern void exception_direct(void);

#if CONFIG_ARCH_INTERRUPTSTACK > 7
#  define ARM_INITSTACK_ASM "bl arm_initialize_stack\n\t"
#else
#  define ARM_INITSTACK_ASM ""
#endif

static void sf32_reset(void) naked_function;
static void sf32_reset(void)
{
  /* "mov lr, #0" is not encodable on ARMv8-M Baseline (Cortex-M23) either, so
   * zero lr through a low register and use the register form (which exists in
   * both Thumb-1 and Thumb-2).
   */

  __asm__ __volatile__
    (
     "movs r0, #0\n\t"
     "msr msplim, r0\n\t"
     "msr psplim, r0\n\t"
     ARM_INITSTACK_ASM
     "movs r0, #0\n\t"
     "mov lr, r0\n\t"
     "ldr r1, =__start\n\t"
     "bx r1\n\t"
    );
}

const void * const _vectors[] locate_data(".vectors")
                              aligned_data(VECTAB_ALIGN) =
{
  _ebss + CONFIG_IDLETHREAD_STACKSIZE,
  sf32_reset,
  [2 ... NVIC_IRQ_PENDSV] = &exception_common,
  [(NVIC_IRQ_PENDSV + 1) ... (15 + ARMV8M_PERIPHERAL_INTERRUPTS)] =
    &exception_direct
};
