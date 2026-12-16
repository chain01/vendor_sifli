/****************************************************************************
 * vendor/sifli/chips/sf32/sf32_irq.c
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

/* SF32LB57 HCPU interrupt controller support.
 *
 * Boundary notes:
 *  - NuttX IRQ numbers are NVIC vector numbers (system exceptions 0..15,
 *    peripheral lines 16..121).  See include/irq.h and
 *    sf32lb57x/sf32lb57_irq.h.
 *  - The NVIC on this part implements 106 peripheral lines (IRQn 0..105)
 *    and 3 priority bits.  Both facts come from the fixed SDK reference
 *    register.h and are re-stated in include/irq.h.
 *  - Reserved lines (21..31, 40..45, 68, 77, 102, 104) exist in the NVIC
 *    but have no assigned peripheral.  They are cleared at init and then
 *    left disabled; nothing in the BSP is allowed to attach them.
 *  - Only the generic ARMv8-M vector table is used.  This port does not
 *    build a second vector table, does not register a second PendSV/SVC
 *    handler and does not start another scheduler.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <assert.h>
#include <debug.h>
#include <errno.h>

#include <nuttx/arch.h>
#include <nuttx/irq.h>

#include "arm_internal.h"
#include "nvic.h"
#include "ram_vectors.h"

#include "sf32lb57x/sf32lb57_irq.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define NVIC_ENA_OFFSET    (0)
#define NVIC_CLRENA_OFFSET (NVIC_IRQ0_31_CLEAR - NVIC_IRQ0_31_ENABLE)

#define DEFPRIORITY32      (NVIC_SYSH_PRIORITY_DEFAULT << 24 | \
                            NVIC_SYSH_PRIORITY_DEFAULT << 16 | \
                            NVIC_SYSH_PRIORITY_DEFAULT << 8  | \
                            NVIC_SYSH_PRIORITY_DEFAULT)

/* Three implemented priority bits: every priority byte must be a multiple of
 * NVIC_SYSH_PRIORITY_STEP.
 */

#define SF32_IRQ_PRIORITY_STEP    NVIC_SYSH_PRIORITY_STEP

/****************************************************************************
 * Private Functions
 ****************************************************************************/

#ifdef CONFIG_DEBUG_FEATURES
static int sf32_nmi(int irq, void *context, void *arg)
{
  up_irq_save();
  _err("PANIC!!! NMI received\n");
  PANIC();
  return 0;
}

static int sf32_pendsv(int irq, void *context, void *arg)
{
#ifndef CONFIG_ARCH_HIPRI_INTERRUPT
  up_irq_save();
  _err("PANIC!!! PendSV received outside the NuttX scheduler\n");
  PANIC();
#endif
  return 0;
}
#endif

/****************************************************************************
 * Name: sf32_prioritize_syscall
 *
 * Description:
 *   Set the priority of the SVCall exception (system handler 11).  NuttX
 *   needs this even when prioritized interrupts are not used by drivers.
 *
 ****************************************************************************/

static void sf32_prioritize_syscall(int priority)
{
  uint32_t regval;

  regval  = getreg32(NVIC_SYSH8_11_PRIORITY);
  regval &= ~NVIC_SYSH_PRIORITY_PR11_MASK;
  regval |= (priority << NVIC_SYSH_PRIORITY_PR11_SHIFT);
  putreg32(regval, NVIC_SYSH8_11_PRIORITY);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: up_prioritize_irq
 *
 * Description:
 *   Set the priority of an IRQ or of one of the exceptions that support a
 *   configurable priority.  The value is written into the implemented
 *   priority bits only; the low (unimplemented) bits are still written as
 *   zero so that register dumps stay readable.
 *
 ****************************************************************************/

int up_prioritize_irq(int irq, int priority)
{
  uint32_t regaddr;
  uint32_t regval;
  int shift;

  DEBUGASSERT(irq >= 0 && irq < NR_IRQS);
  DEBUGASSERT((unsigned)priority <= NVIC_SYSH_PRIORITY_MIN);
  DEBUGASSERT((priority & (SF32_IRQ_PRIORITY_STEP - 1)) == 0);

  if (irq < 16)
    {
      /* NVIC_SYSH_PRIORITY() maps {0..15} to one of three priority
       * registers (0-3 are invalid).
       */

      regaddr = NVIC_SYSH_PRIORITY(irq);
      irq    -= 4;
    }
  else
    {
      irq    -= 16;
      regaddr = NVIC_IRQ_PRIORITY(irq);
    }

  regval  = getreg32(regaddr);
  shift   = ((irq & 3) << 3);
  regval &= ~(0xff << shift);
  regval |= (priority << shift);
  putreg32(regval, regaddr);

  return OK;
}

/****************************************************************************
 * Name: up_irqinitialize
 *
 * Description:
 *   Put the interrupt subsystem into the working state.  Called from
 *   up_initialize() after the data/BSS/stack setup done by __start().
 *
 ****************************************************************************/

void up_irqinitialize(void)
{
  uint32_t regaddr;
  int num_priority_registers;
  int i;

  /* Disable every peripheral interrupt line and drop any pending request that
   * the previous stage left behind (106 lines: 4 x 32 bits).  Without the
   * pending clear, an interrupt latched by the bootloader would be delivered
   * as soon as up_irq_enable() runs, before any driver has attached it.
   */

  for (i = 0; i < NR_IRQS - NVIC_IRQ_FIRST; i += 32)
    {
      putreg32(0xffffffff, NVIC_IRQ_CLEAR(i));
      putreg32(0xffffffff, NVIC_IRQ_CLRPEND(i));
    }

  /* Set VTOR to the NuttX vector table.  __start() already did this, but
   * doing it again here keeps the invariant local to the interrupt init and
   * does not depend on the bootloader value.
   */

  putreg32((uint32_t)_vectors, NVIC_VECTAB);

#ifdef CONFIG_ARCH_RAMVECTORS
  /* Not built in this port; guarded so it can never silently regress. */

  arm_ramvec_initialize();
#endif

  /* Default priority for all system exceptions we manage */

  putreg32(DEFPRIORITY32, NVIC_SYSH4_7_PRIORITY);
  putreg32(DEFPRIORITY32, NVIC_SYSH8_11_PRIORITY);
  putreg32(DEFPRIORITY32, NVIC_SYSH12_15_PRIORITY);

  /* Default priority for all peripheral priority registers.  Use the NVIC
   * ICTR value reported by the hardware instead of assuming a count.
   */

  num_priority_registers = (getreg32(NVIC_ICTR) + 1) * 8;

  regaddr = NVIC_IRQ0_3_PRIORITY;
  while (num_priority_registers--)
    {
      putreg32(DEFPRIORITY32, regaddr);
      regaddr += 4;
    }

  /* Attach the exceptions NuttX owns.  Vector 0 is the initial stack
   * pointer, not an exception, and is intentionally never passed to
   * irq_attach().  Vectors 7..10 (SecureFault and reserved) and 13 stay
   * unhandled: if one of them is taken, the generic ARMv8-M dispatcher
   * reports it instead of executing a bogus address.
   */

  irq_attach(SF32_IRQ_SVCALL, arm_svcall, NULL);
  irq_attach(SF32_IRQ_HARDFAULT, arm_hardfault, NULL);

  /* PendSV runs at the lowest priority so that context switches never
   * preempt a real interrupt handler.
   */

  up_prioritize_irq(SF32_IRQ_PENDSV, NVIC_SYSH_PRIORITY_MIN);

  /* SVCall must be able to preempt normal interrupts. */

  sf32_prioritize_syscall(NVIC_SYSH_SVCALL_PRIORITY);

  /* Memory management fault is only meaningful with the MPU enabled; it is
   * off in the first port, but attach it anyway so a stray fault is
   * reported rather than silently escalated to HardFault.
   */

  irq_attach(SF32_IRQ_MEMFAULT, arm_memfault, NULL);

#ifdef CONFIG_DEBUG_FEATURES
  irq_attach(SF32_IRQ_NMI, sf32_nmi, NULL);
  irq_attach(SF32_IRQ_BUSFAULT, arm_busfault, NULL);
  irq_attach(SF32_IRQ_USAGEFAULT, arm_usagefault, NULL);
  irq_attach(SF32_IRQ_DBGMONITOR, arm_dbgmonitor, NULL);
  irq_attach(SF32_IRQ_PENDSV, sf32_pendsv, NULL);
#endif

#ifndef CONFIG_SUPPRESS_INTERRUPTS

  /* Color the interrupt stack before it is used, then let interrupts in. */

  arm_color_intstack();
  up_irq_enable();
#endif
}

/****************************************************************************
 * Name: sf32_irqinfo
 *
 * Description:
 *   Map a NuttX IRQ number to the register and bit that controls it.
 *
 ****************************************************************************/

static int sf32_irqinfo(int irq, uintptr_t *regaddr, uint32_t *bit,
                        uintptr_t offset)
{
  int n;

  DEBUGASSERT(irq >= 0 && irq < NR_IRQS);

  if (irq >= NVIC_IRQ_FIRST)
    {
      /* External interrupt: use set-enable/clear-enable */

      n        = irq - NVIC_IRQ_FIRST;
      *regaddr = NVIC_IRQ_ENABLE(n) + offset;
      *bit     = (uint32_t)0x1 << (n & 0x1f);
    }
  else
    {
      /* Processor exception: only a few of them can be enabled/disabled */

      *regaddr = NVIC_SYSHCON;
      if (irq == SF32_IRQ_MEMFAULT)
        {
          *bit = NVIC_SYSHCON_MEMFAULTENA;
        }
      else if (irq == SF32_IRQ_BUSFAULT)
        {
          *bit = NVIC_SYSHCON_BUSFAULTENA;
        }
      else if (irq == SF32_IRQ_USAGEFAULT)
        {
          *bit = NVIC_SYSHCON_USGFAULTENA;
        }
      else if (irq == SF32_IRQ_SYSTICK)
        {
          *regaddr = NVIC_SYSTICK_CTRL;
          *bit     = NVIC_SYSTICK_CTRL_ENABLE;
        }
      else
        {
          return -EINVAL;
        }
    }

  return OK;
}

/****************************************************************************
 * Name: up_disable_irq
 *
 * Description:
 *   Disable the IRQ specified by 'irq'
 *
 ****************************************************************************/

void up_disable_irq(int irq)
{
  uintptr_t regaddr;
  uint32_t regval;
  uint32_t bit;

  if (sf32_irqinfo(irq, &regaddr, &bit, NVIC_CLRENA_OFFSET) == 0)
    {
      /* For peripheral interrupts write the bit to the clear-enable
       * register; for exceptions clear the bit in NVIC_SYSHCON.
       */

      if (irq >= NVIC_IRQ_FIRST)
        {
          putreg32(bit, regaddr);
        }
      else
        {
          regval  = getreg32(regaddr);
          regval &= ~bit;
          putreg32(regval, regaddr);
        }
    }
}

/****************************************************************************
 * Name: up_enable_irq
 *
 * Description:
 *   Enable the IRQ specified by 'irq'
 *
 ****************************************************************************/

void up_enable_irq(int irq)
{
  uintptr_t regaddr;
  uint32_t regval;
  uint32_t bit;

  if (sf32_irqinfo(irq, &regaddr, &bit, NVIC_ENA_OFFSET) == 0)
    {
      if (irq >= NVIC_IRQ_FIRST)
        {
          putreg32(bit, regaddr);
        }
      else
        {
          regval  = getreg32(regaddr);
          regval |= bit;
          putreg32(regval, regaddr);
        }
    }
}

/****************************************************************************
 * Name: arm_ack_irq
 *
 * Description:
 *   NVIC interrupts are acknowledged by the exception entry itself; there is
 *   no separate controller ack register on this part.
 *
 ****************************************************************************/

void arm_ack_irq(int irq)
{
}
