/****************************************************************************
 * vendor/sifli/chips/sf32/include/sf32_serial.h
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

/* Layered receive/transmit counters for the SF32 USART driver.
 *
 * The point of this header is to keep the three loss layers *separate*, so
 * that "characters went missing" can be attributed instead of guessed:
 *
 *   hardware : ore  - the receiver was not serviced before the next character
 *                     arrived, so the peripheral itself dropped data
 *              fe/ne/pe - the signal was not clean (line problem, not load)
 *   driver   : rdr_reads - characters the driver took out of RDR; this is the
 *                     upper bound of what could reach the software ring
 *   software : rdr_reads - (bytes the application read) is the part the ring
 *                     or the consumer lost.  The driver cannot observe the
 *                     ring itself, so this is computed where both numbers are
 *                     known (see scripts/uart-layered-test.py); it is not a
 *                     hardware overrun and must not be counted as one.
 *   transmit : tdr_writes - characters handed to the transmitter.  Comparing
 *                     this with what the host received measures the TX
 *                     direction on its own.
 *
 * The timing fields are only compiled in for the diagnostic image
 * (CONFIG_SF32_UART_TEST), because they read a cycle counter from the
 * interrupt handler.
 *
 * Timing limits, stated so the numbers are not over-read:
 *   isr_max_cyc  - wall time the USART handler itself was running
 *   rxoff_max_cyc- longest interval with RXNEIE cleared (the driver's own
 *                  "receive disabled" window)
 *   isr_gap_max_cyc - longest gap between two consecutive USART interrupts
 *                  while characters were arriving; this is a *service spacing*
 *                  figure, not the true arrival-to-entry latency (that would
 *                  need a hardware timestamp on the RXNE edge)
 */

#ifndef __VENDOR_SIFLI_CHIPS_SF32_INCLUDE_SF32_SERIAL_H
#define __VENDOR_SIFLI_CHIPS_SF32_INCLUDE_SF32_SERIAL_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdint.h>

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct sf32_usart_stats_s
{
  /* Receiver, hardware layer */

  uint32_t ore;              /* Overrun: hardware dropped a character        */
  uint32_t fe;               /* Framing error                                */
  uint32_t ne;               /* Noise error                                  */
  uint32_t pe;               /* Parity error                                 */
  uint32_t first_error;      /* ISR status word of the first error seen, or 0*/

  /* Receiver, driver layer */

  uint32_t rdr_reads;        /* Characters taken out of RDR                  */
  uint32_t rxint_off;        /* Times RX interrupts were disabled            */
  uint32_t rxint_on;         /* Times RX interrupts were enabled             */

  /* Transmitter */

  uint32_t tdr_writes;       /* Characters handed to TDR                     */

  /* Receive-DMA path (CONFIG_SF32_UART_DMARX).  rdr_reads above stays the
   * total pulled out of the hardware: with DMA it counts what the DMA
   * delivered, not what the ISR read from RDR.
   */

  uint32_t dmarx_bytes;      /* bytes moved from the DMA buffer to the ring  */
  uint32_t dmarx_dropped;    /* bytes the ring could not take                */
  uint32_t dmarx_overwrite;  /* times the producer lapped the consumer       */
  uint32_t dmarx_calls;      /* delivery calls                               */
  uint32_t dmarx_ringfull;   /* delivery stopped because the ring was full   */
  uint32_t dmarx_rxint;      /* deliveries triggered from rxint(enable)      */

  /* Interrupt activity and timing (timing only with CONFIG_SF32_UART_TEST) */

  uint32_t isr_count;        /* USART interrupts serviced                    */
  uint32_t isr_sum_cyc;      /* Total handler cycles (for the average)       */
  uint32_t recv_sum_cyc;     /* Cycles spent inside uart_recvchars()         */
  uint32_t isr_max_cyc;      /* Longest handler run, in core cycles          */
  uint32_t rxoff_max_cyc;    /* Longest RX-disabled window, in core cycles   */
  uint32_t isr_gap_max_cyc;  /* Longest gap between handler entries          */

  /* Validity markers */

  uint32_t cycle_freq;       /* 0 = cycle counter unavailable, timing unused */
  uint32_t sample_cycles;    /* Cycle count at snapshot (for cross-checks)   */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

#ifdef __cplusplus
extern "C"
{
#endif

/* Take a consistent snapshot of the counters.  Copy only - the critical
 * section is a handful of loads, never any printing.
 */

void sf32_usart1_stats(FAR struct sf32_usart_stats_s *out);

#ifdef CONFIG_SF32_UART_DMARX
/* Called from the DMA interrupt: a half/full event means new bytes
 * are waiting in the circular buffer.
 */

void sf32_usart1_dma_event(void);
#ifdef CONFIG_SF32_PM
int sf32_usart1_pm_pause(void);
void sf32_usart1_pm_resume(void);
#endif
#endif

/* Clear the counters and the timing baselines (start of a measurement). */

void sf32_usart1_stats_reset(void);

#ifdef __cplusplus
}
#endif

#endif /* __VENDOR_SIFLI_CHIPS_SF32_INCLUDE_SF32_SERIAL_H */
