/* SPDX-License-Identifier: Apache-2.0 */
#include <nuttx/config.h>
#include <nuttx/irq.h>
#include <arch/arm_m/nvicpri.h>
#include "arm_internal.h"
#include "nvic.h"
#include "ram_vectors.h"
#include "chip.h"

static void fault_enable(int irq, bool enable)
{
  uint32_t bit = 1u << (16 + irq - NVIC_IRQ_MEMFAULT);
  modifyreg32(NVIC_SYSHCON, enable ? 0 : bit, enable ? bit : 0);
}

void up_disable_irq(int irq)
{
  if (irq >= NVIC_IRQ_FIRST && irq < NR_IRQS)
    {
      unsigned int n = irq - NVIC_IRQ_FIRST;
      putreg32(1u << (n & 31), NVIC_IRQ_CLEAR(n));
    }
  else if (irq >= NVIC_IRQ_MEMFAULT && irq <= NVIC_IRQ_USAGEFAULT)
    {
      fault_enable(irq, false);
    }
  else if (irq == NVIC_IRQ_SYSTICK)
    {
      modifyreg32(NVIC_SYSTICK_CTRL, NVIC_SYSTICK_CTRL_TICKINT, 0);
    }
}

void up_enable_irq(int irq)
{
  if (irq >= NVIC_IRQ_FIRST && irq < NR_IRQS)
    {
      unsigned int n = irq - NVIC_IRQ_FIRST;
      putreg32(1u << (n & 31), NVIC_IRQ_ENABLE(n));
    }
  else if (irq >= NVIC_IRQ_MEMFAULT && irq <= NVIC_IRQ_USAGEFAULT)
    {
      fault_enable(irq, true);
    }
  else if (irq == NVIC_IRQ_SYSTICK)
    {
      modifyreg32(NVIC_SYSTICK_CTRL, 0, NVIC_SYSTICK_CTRL_TICKINT);
    }
}

void arm_ack_irq(int irq)
{
  /* The NVIC acknowledges on exception entry. Each peripheral clears its
   * interrupt source in its own handler.
   */
}

#ifdef CONFIG_ARCH_IRQPRIO
int up_prioritize_irq(int irq, int priority)
{
  if (irq < NVIC_IRQ_MEMFAULT || irq >= NR_IRQS ||
      (unsigned int)priority > NVIC_SYSH_PRIORITY_MIN)
    {
      return -EINVAL;
    }

  if (irq < NVIC_IRQ_FIRST)
    {
      putreg8(priority, NVIC_SYSH4_7_PRIORITY + irq - NVIC_IRQ_MEMFAULT);
    }
  else
    {
      putreg8(priority, NVIC_IRQ0_3_PRIORITY + irq - NVIC_IRQ_FIRST);
    }

  return OK;
}
#endif

void up_irqinitialize(void)
{
  unsigned int n;
  for (n = 0; n < SF57_EXTERNAL_IRQS; n += 32)
    {
      putreg32(UINT32_MAX, NVIC_IRQ_CLEAR(n));
      putreg32(UINT32_MAX, NVIC_IRQ_CLRPEND(n));
    }

  for (n = 0; n < SF57_EXTERNAL_IRQS; n++)
    {
      putreg8(NVIC_SYSH_PRIORITY_DEFAULT, NVIC_IRQ0_3_PRIORITY + n);
    }

  for (n = 4; n < NVIC_IRQ_FIRST; n++)
    {
      putreg8(NVIC_SYSH_PRIORITY_DEFAULT, NVIC_SYSH4_7_PRIORITY + n - 4);
    }

  putreg8(NVIC_SYSH_SVCALL_PRIORITY, NVIC_SYSH4_7_PRIORITY + 11 - 4);
  putreg32((uintptr_t)_vectors, NVIC_VECTAB);
#ifdef CONFIG_ARCH_RAMVECTORS
  arm_ramvec_initialize();
#endif
  irq_attach(NVIC_IRQ_SVCALL, arm_svcall, NULL);
  irq_attach(NVIC_IRQ_HARDFAULT, arm_hardfault, NULL);
  irq_attach(NVIC_IRQ_BUSFAULT, arm_busfault, NULL);
  irq_attach(NVIC_IRQ_USAGEFAULT, arm_usagefault, NULL);
  irq_attach(NVIC_IRQ_MEMFAULT, arm_memfault, NULL);
  up_enable_irq(NVIC_IRQ_MEMFAULT);
  up_enable_irq(NVIC_IRQ_BUSFAULT);
  up_enable_irq(NVIC_IRQ_USAGEFAULT);
  arm_color_intstack();
#ifndef CONFIG_SUPPRESS_INTERRUPTS
  up_irq_enable();
#endif
}
