/****************************************************************************
 * vendor/sifli/chips/sf32/sf32_lowputc.c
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

/* Polled early console output on USART1 (PA19 TX, 1000000 8N1 per board
 * baseline).
 *
 * SCOPE (M1A): this is a last-resort character sink for syslog/panic.  It is
 * NOT a serial driver:
 *   - transmit only, no RX, no interrupts, no buffer
 *   - it never programs the baud rate, pin mux, or the USART kernel clock
 *
 * Consequently it only produces correct characters if the previous stage
 * (bootloader / SDK firmware left resident after an RTS reset) already
 * configured USART1.  That assumption is UNCONFIRMED and is tracked in
 * docs/boot-contract.md; M1C replaces this file with a real driver that owns
 * pinmux, clock and BRR.
 *
 * Failure behaviour: every wait loop is bounded.  If the transmitter is not
 * ready, or the peripheral is not enabled, the character is dropped and the
 * function returns.  It never spins forever and it never claims success.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdint.h>

#include <nuttx/arch.h>

#include "arm_internal.h"
#include "sf32lb57x/sf32lb57_usart.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Bounded poll budget.  At 1 Mbaud one character takes 10 us; a ready
 * transmitter sets TXE long before this many reads even at low HCLK.
 */

#ifndef CONFIG_SF32_LOWPUTC_POLL_LIMIT
#  define SF32_LOWPUTC_POLL_LIMIT 200000u
#else
#  define SF32_LOWPUTC_POLL_LIMIT CONFIG_SF32_LOWPUTC_POLL_LIMIT
#endif

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static bool sf32_usart_ready(uint32_t mask)
{
  uint32_t guard = SF32_LOWPUTC_POLL_LIMIT;

  while (guard-- > 0)
    {
      if ((getreg32(SF32LB57_USART1_ISR) & mask) != 0)
        {
          return true;
        }
    }

  return false;
}

/* Raw helpers used only by the bring-up probe: no CR1 gating, bounded waits,
 * so they can report on a USART whose enable state is unknown.
 */

static void sf32_raw_putc(int ch)
{
  if (!sf32_usart_ready(SF32LB57_USART_ISR_TXE))
    {
      return;
    }

  putreg32((uint32_t)(ch & 0xff), SF32LB57_USART1_TDR);
  sf32_usart_ready(SF32LB57_USART_ISR_TC);
}

static void sf32_raw_puts(const char *s)
{
  while (*s != '\0')
    {
      sf32_raw_putc(*s++);
    }
}

static void sf32_raw_hex(uint32_t value)
{
  static const char digits[] = "0123456789abcdef";
  int shift;

  for (shift = 28; shift >= 0; shift -= 4)
    {
      sf32_raw_putc(digits[(value >> shift) & 0xf]);
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: sf32_early_console_probe
 *
 * Description:
 *   Bring-up probe for the earliest possible UART output.
 *
 *   The bootloader configures USART1 to print its own "SFBL" banner, but what
 *   it leaves behind at hand-over is unknown: it may keep the peripheral
 *   enabled (then up_putc() works as-is) or it may disable/reset it.  This
 *   function makes the minimum possible assumption:
 *
 *     - it does NOT touch BRR, CR2, CR3 or the pin mux, so it inherits the
 *       baud rate and framing that the previous stage programmed;
 *     - it only sets UE|TE if they are clear;
 *     - it then writes a diagnostic line through a raw, un-gated path, so that
 *       the line appears even if the read-back of CR1 shows the bits did not
 *       stick.
 *
 *   It must only be used from __start(), before NuttX owns the console.
 *   M1C replaces all of this with a driver that owns pinmux, clock and BRR.
 *
 ****************************************************************************/

void sf32_early_console_probe(void)
{
  uint32_t cr1;

  /* Only meaningful as a bring-up aid (CONFIG_SF32_EARLY_DEBUG).  It must not
   * be used as evidence that the driver initialised the port: the real setup
   * runs in arm_earlyserialinit() after .data/.bss are valid.
   */

  cr1 = getreg32(SF32LB57_USART1_CR1);
  if ((cr1 & (SF32LB57_USART_CR1_UE | SF32LB57_USART_CR1_TE)) !=
      (SF32LB57_USART_CR1_UE | SF32LB57_USART_CR1_TE))
    {
      putreg32(cr1 | SF32LB57_USART_CR1_UE | SF32LB57_USART_CR1_TE,
               SF32LB57_USART1_CR1);
    }
  /* Raw, un-gated output: this is the probe itself, so it must not be
   * suppressed by the CR1 check inside up_putc().
   */

  sf32_raw_puts("\r\nSF32:P cr1=");
  sf32_raw_hex(getreg32(SF32LB57_USART1_CR1));
  sf32_raw_puts(" brr=");
  sf32_raw_hex(getreg32(SF32LB57_USART1_BRR));
  sf32_raw_puts(" isr=");
  sf32_raw_hex(getreg32(SF32LB57_USART1_ISR));
  sf32_raw_puts("\r\n");
}

/****************************************************************************
 * Name: up_putc
 *
 * Description:
 *   Write one character to the early console.  Called from syslog, PANIC and
 *   low-level debugging paths; must be re-entrant and must not block.
 *
 ****************************************************************************/

void up_putc(int ch)
{
  irqstate_t flags;
  uint32_t cr1;
  int tries;

  /* If the previous stage did not leave the transmitter enabled there is no
   * safe way to emit a character without taking over pinmux/clock ownership
   * (M1D).  Drop it instead of writing into a disabled peripheral.
   */

  cr1 = getreg32(SF32LB57_USART1_CR1);
  if ((cr1 & (SF32LB57_USART_CR1_UE | SF32LB57_USART_CR1_TE)) !=
      (SF32LB57_USART_CR1_UE | SF32LB57_USART_CR1_TE))
    {
      return;
    }

  /* The driver's TX path runs from the USART interrupt and shares TDR with
   * this polled path, so "check TXE then write" must not be interrupted.
   *
   * The *wait* for TXE must stay outside the critical section though: a
   * bounded wait of up to SF32_LOWPUTC_POLL_LIMIT MMIO reads with interrupts
   * disabled would add an unbounded interrupt latency and cost RX bytes
   * (review issue R5).  So: wait with interrupts enabled, then enter the
   * critical section only for a single re-check plus the store.  If the ISR
   * took the TXE slot in between, retry a bounded number of times.
   */

  for (tries = 0; tries < 4; tries++)
    {
      if (!sf32_usart_ready(SF32LB57_USART_ISR_TXE))
        {
          break;
        }

      flags = up_irq_save();
      if ((getreg32(SF32LB57_USART1_ISR) & SF32LB57_USART_ISR_TXE) != 0)
        {
          putreg32((uint32_t)(ch & 0xff), SF32LB57_USART1_TDR);
          up_irq_restore(flags);
          break;
        }

      up_irq_restore(flags);
    }

  /* Wait for transmission complete with interrupts enabled: a long TC wait
   * inside the critical section would block RX and cost input bytes.
   * Bounded for the same reason as the TXE wait.
   */

  sf32_usart_ready(SF32LB57_USART_ISR_TC);
}

/****************************************************************************
 * Name: arm_lowputc
 *
 * Description:
 *   ARM low-level helper used by arm_lowputs()/up_puts().
 *
 ****************************************************************************/

void arm_lowputc(char ch)
{
  up_putc((int)(unsigned char)ch);
}
