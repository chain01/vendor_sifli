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

/****************************************************************************
 * Public Functions
 ****************************************************************************/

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
  uint32_t cr1 = getreg32(SF32LB57_USART1_CR1);

  /* If the previous stage did not leave the transmitter enabled there is no
   * safe way to emit a character without taking over pinmux/clock ownership
   * (M1C).  Drop it instead of writing into a disabled peripheral.
   */

  if ((cr1 & (SF32LB57_USART_CR1_UE | SF32LB57_USART_CR1_TE)) !=
      (SF32LB57_USART_CR1_UE | SF32LB57_USART_CR1_TE))
    {
      return;
    }

  if (!sf32_usart_ready(SF32LB57_USART_ISR_TXE))
    {
      return;
    }

  putreg32((uint32_t)(ch & 0xff), SF32LB57_USART1_TDR);

  /* Wait for transmission complete so that a following reset/PANIC does not
   * truncate the line.  Bounded for the same reason as above.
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
