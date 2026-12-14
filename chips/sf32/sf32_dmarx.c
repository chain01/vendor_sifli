/****************************************************************************
 * vendor/sifli/chips/sf32/sf32_dmarx.c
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

/* USART1 receive by circular DMA (batch C, review section 3).
 *
 * STATUS: implementation + offline review only.  It has NOT been run on the
 * board yet, so it is compiled only under CONFIG_SF32_UART_DMARX (default n)
 * and is not part of the shipped console path.  Nothing here changes
 * /dev/console until the delivery step below is wired and measured.
 *
 * Hardware facts (SiFli-SDK d0a932f8):
 *   DMAC1 base                0x50081000        register.h:443
 *   DMAC1_CH7 IRQn            56                register.h:90  (NuttX +16)
 *   UART1_RX_DMA_REQUEST      5                 dma_config.h:22
 *   default mapping           DMA1 Channel 7    dma_config.h:459-461
 *   channel registers         CCR/CNDTR/CPAR/CM0AR/CBSR, 0x14 apart, first at
 *                             +0x08                     dmac.h GPDMA_TypeDef
 *   CSELR1/CSELR2             +0xA8/+0xAC, 8-bit field per channel, channels
 *                             5-8 in CSELR2             dmac.h:753-758
 *   CCR1 bits                 EN 0, TCIE 1, HTIE 2, TEIE 3, DIR 4, CIRC 5,
 *                             PINC 6, MINC 7, PSIZE 8, MSIZE 10   dmac.h:284
 *   ISR/IFCR channel 7        TCIF 25, HTIF 26, TEIF 27            dmac.h:163
 *   USART CR3.DMAR            bit 6 (see sf32lb57_usart.h usage below)
 *
 * Delivery model, and what still has to be proven:
 *   - 2 KiB circular buffer in HPSYS RAM0 (DMA reachable; not DTCM, not PSRAM)
 *   - half-transfer and transfer-complete interrupts wake the consumer; the
 *     consumer reads from its own tail to the DMA write index
 *   - the write index comes from CNDTR (sent = size - CNDTR), which alone
 *     cannot distinguish "caught up with the producer" from "the producer
 *     lapped the consumer".  sf32_dmarx_position() therefore returns both the
 *     index and a byte base taken from full completions, and the
 *     consumer must treat a wrap gap larger than the buffer as an overwrite.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <nuttx/irq.h>

#include <stdint.h>
#include <stdbool.h>
#include <errno.h>

#include <debug.h>

#include "arm_internal.h"
#include "include/sf32_dmarx.h"
#include "include/sf32_serial.h"
#include "sf32lb57x/sf32lb57_irq.h"
#include "sf32lb57x/sf32lb57_usart.h"

#ifdef CONFIG_SF32_UART_DMARX

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define SF32_DMAC1_BASE       0x50081000
#define SF32_DMAC_ISR         0x000
#define SF32_DMAC_IFCR        0x004
#define SF32_DMAC_CH_BASE(n)  (0x008 + ((n) - 1) * 0x14)

/* Channel register offsets, in struct order after CCR:
 *   CCR     +0x00
 *   CNDTR   +0x04
 *   CPAR    +0x08   peripheral address (source when DIR=0)
 *   CM0AR   +0x0c   memory address     (destination when DIR=0)
 *   CBSR    +0x10
 */

#define SF32_DMAC_CH_CCR      0x00
#define SF32_DMAC_CH_CNDTR    0x04
#define SF32_DMAC_CH_CPAR     0x08
#define SF32_DMAC_CH_CM0AR    0x0c
#define SF32_DMAC_CSELR1      0x0a8
#define SF32_DMAC_CSELR2      0x0ac

#define SF32_DMAC_CH            7

#define SF32_DMAC_CCR_EN      (1u << 0)
#define SF32_DMAC_CCR_TCIE    (1u << 1)
#define SF32_DMAC_CCR_HTIE    (1u << 2)
#define SF32_DMAC_CCR_TEIE    (1u << 3)
#define SF32_DMAC_CCR_DIR     (1u << 4)
#define SF32_DMAC_CCR_CIRC    (1u << 5)
#define SF32_DMAC_CCR_PINC    (1u << 6)
#define SF32_DMAC_CCR_MINC    (1u << 7)

#define SF32_DMAC_ISR_HTIF7   (1u << 26)
#define SF32_DMAC_ISR_TCIF7   (1u << 25)
#define SF32_DMAC_ISR_TEIF7   (1u << 27)
#define SF32_DMAC_IFCR_CH7    (SF32_DMAC_ISR_HTIF7 | SF32_DMAC_ISR_TCIF7 | \
                               SF32_DMAC_ISR_TEIF7)

#define SF32_UART_CR3_DMAR    (1u << 6)

/* NuttX IRQ numbers are NVIC vector numbers (16 system exceptions
 * first), so the external line 56 becomes IRQ 72.
 */

#define SF32_DMARX_IRQ        (SF32_IRQN_DMAC1_CH7 + NVIC_IRQ_FIRST)

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* 2 KiB = 20.48 ms of line time at 1 Mbaud.  Aligned so the DMA never shares
 * a cache line with anything else if the D-cache is enabled later.
 */

static uint8_t g_dmarx_buffer[CONFIG_SF32_UART_DMARX_BUFSIZE]
  __attribute__((aligned(32)));

static volatile uint32_t g_dmarx_wraps;      /* half/full events seen         */
static volatile uint32_t g_dmarx_half;       /* half events                   */
static volatile uint32_t g_dmarx_full;       /* transfer-complete events      */
static volatile uint32_t g_dmarx_errors;     /* DMA transfer errors           */
static volatile uint32_t g_dmarx_irqs;       /* handler entries               */
static uint32_t          g_dmarx_size;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static inline uint32_t sf32_dmac_getreg(uint32_t offset)
{
  return getreg32(SF32_DMAC1_BASE + offset);
}

static inline void sf32_dmac_putreg(uint32_t offset, uint32_t value)
{
  putreg32(value, SF32_DMAC1_BASE + offset);
}

static int sf32_dmarx_interrupt(int irq, void *context, void *arg)
{
  uint32_t isr = sf32_dmac_getreg(SF32_DMAC_ISR);
  uint32_t flags = isr & SF32_DMAC_IFCR_CH7;

  g_dmarx_irqs++;

  if (flags == 0)
    {
      return OK;
    }

  if ((flags & SF32_DMAC_ISR_HTIF7) != 0)
    {
      g_dmarx_half++;
      g_dmarx_wraps++;
    }

  if ((flags & SF32_DMAC_ISR_TCIF7) != 0)
    {
      g_dmarx_full++;
      g_dmarx_wraps++;
    }

  if ((flags & SF32_DMAC_ISR_TEIF7) != 0)
    {
      g_dmarx_errors++;
    }

  /* Clear first: the wrap count and the buffer position must be consistent
   * before the consumer looks at them.
   */

  sf32_dmac_putreg(SF32_DMAC_IFCR, flags);

  /* Hand the new bytes to the serial layer.  This is the event that used to be
   * missing: delivery only happened on idle-line interrupts, so a continuous
   * stream was delivered once per burst instead of every half buffer.
   */

  sf32_usart1_dma_event();
  return OK;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int sf32_dmarx_start(uint32_t size)
{
  uint32_t ccr;
  uint32_t csel_off;
  uint32_t csel_shift;
  int ret;

  if (size == 0 || size > sizeof(g_dmarx_buffer))
    {
      return -EINVAL;
    }

  g_dmarx_size = size;
  g_dmarx_wraps = 0;
  g_dmarx_half = 0;
  g_dmarx_full = 0;
  g_dmarx_errors = 0;
  g_dmarx_irqs = 0;

  ret = irq_attach(SF32_DMARX_IRQ, sf32_dmarx_interrupt, NULL);
  if (ret < 0)
    {
      return ret;
    }

  up_enable_irq(SF32_DMARX_IRQ);

  /* Channel 7 request selection: channels 5-8 live in CSELR2, one 8-bit field
   * per channel.
   */

  csel_off = (SF32_DMAC_CH > 4) ? SF32_DMAC_CSELR2 : SF32_DMAC_CSELR1;
  csel_shift = ((SF32_DMAC_CH - 1) & 3) * 8;

  modifyreg32(SF32_DMAC1_BASE + csel_off, 0x3fu << csel_shift,
              (uint32_t)SF32_DMARX_REQUEST << csel_shift);

  /* Peripheral address is fixed (RDR), memory increments, 8-bit transfers,
   * circular so the DMA keeps running across the whole buffer.
   */

  ccr = SF32_DMAC_CCR_MINC | SF32_DMAC_CCR_CIRC |
        SF32_DMAC_CCR_HTIE | SF32_DMAC_CCR_TCIE;

  sf32_dmac_putreg(SF32_DMAC_CH_BASE(SF32_DMAC_CH) + SF32_DMAC_CH_CPAR,
                   SF32LB57_USART1_BASE + SF32LB57_USART_RDR_OFFSET);
  sf32_dmac_putreg(SF32_DMAC_CH_BASE(SF32_DMAC_CH) + SF32_DMAC_CH_CM0AR,
                   (uint32_t)(uintptr_t)g_dmarx_buffer);
  sf32_dmac_putreg(SF32_DMAC_CH_BASE(SF32_DMAC_CH) + SF32_DMAC_CH_CNDTR,
                   size);

  /* Enable the USART's DMA receive request, then the channel. */

  modifyreg32(SF32LB57_USART1_BASE + SF32LB57_USART_CR3_OFFSET, 0,
              SF32_UART_CR3_DMAR);

  sf32_dmac_putreg(SF32_DMAC_CH_BASE(SF32_DMAC_CH) + SF32_DMAC_CH_CCR,
                   ccr | SF32_DMAC_CCR_EN);
  return OK;
}

void sf32_dmarx_stop(void)
{
  modifyreg32(SF32LB57_USART1_BASE + SF32LB57_USART_CR3_OFFSET,
              SF32_UART_CR3_DMAR, 0);
  modifyreg32(SF32_DMAC1_BASE + SF32_DMAC_CH_BASE(SF32_DMAC_CH) +
              SF32_DMAC_CH_CCR, SF32_DMAC_CCR_EN, 0);
  up_disable_irq(SF32_DMARX_IRQ);
  irq_detach(SF32_DMARX_IRQ);
}

uint32_t sf32_dmarx_position(uint32_t *wraps)
{
  uint32_t off = SF32_DMAC_CH_BASE(SF32_DMAC_CH) + SF32_DMAC_CH_CNDTR;
  irqstate_t flags = up_irq_save();
  uint32_t rounds = g_dmarx_full;
  uint32_t remaining = sf32_dmac_getreg(off);
  uint32_t produced;

  /* IDLE can win arbitration with the DMA TC interrupt. If TC is
   * pending, sample CNDTR again on the new lap. Never add HT bytes:
   * CNDTR already spans the complete circular buffer.
   */

  if (sf32_dmac_getreg(SF32_DMAC_ISR) & SF32_DMAC_ISR_TCIF7)
    {
      rounds++;
      remaining = sf32_dmac_getreg(off);
    }

  up_irq_restore(flags);

  if (remaining > g_dmarx_size)
    {
      remaining = g_dmarx_size;
    }

  produced = remaining ? g_dmarx_size - remaining : 0;

  if (wraps != NULL)
    {
      *wraps = rounds * g_dmarx_size;
    }

  return produced;
}

void sf32_dmarx_stats(struct sf32_dmarx_stats_s *out)
{
  if (out == NULL)
    {
      return;
    }

  out->half   = g_dmarx_half;
  out->full   = g_dmarx_full;
  out->wraps  = g_dmarx_wraps;
  out->errors = g_dmarx_errors;
  out->irqs   = g_dmarx_irqs;
  out->size   = g_dmarx_size;
}

const uint8_t *sf32_dmarx_buffer(uint32_t *size)
{
  if (size != NULL)
    {
      *size = g_dmarx_size;
    }

  return g_dmarx_buffer;
}

uint8_t sf32_dmarx_peek(uint32_t index)
{
  if (index >= g_dmarx_size)
    {
      return 0;
    }

  return g_dmarx_buffer[index];
}

#endif /* CONFIG_SF32_UART_DMARX */
