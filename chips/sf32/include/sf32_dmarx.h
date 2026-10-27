/****************************************************************************
 * vendor/sifli/chips/sf32/include/sf32_dmarx.h
 *
 * USART1 circular receive DMA - see sf32_dmarx.c for the hardware facts and
 * the explicit statement of what is not yet proven.
 ****************************************************************************/

#ifndef __VENDOR_SIFLI_CHIPS_SF32_INCLUDE_SF32_DMARX_H
#define __VENDOR_SIFLI_CHIPS_SF32_INCLUDE_SF32_DMARX_H

#include <nuttx/config.h>

#include <stdint.h>

#ifdef CONFIG_SF32_UART_DMARX

/* Request number for USART1 RX (dma_config.h: UART1_RX_DMA_REQUEST = 5). */

#define SF32_DMARX_REQUEST 5

struct sf32_dmarx_stats_s
{
  uint32_t half;      /* half-transfer interrupts                        */
  uint32_t full;      /* transfer-complete interrupts                    */
  uint32_t wraps;     /* total wrap events (half + full)                 */
  uint32_t errors;    /* DMA transfer errors                             */
  uint32_t irqs;      /* handler entries                                 */
  uint32_t size;      /* buffer size in use                              */
};

int  sf32_dmarx_start(uint32_t size);
void sf32_dmarx_stop(void);

/* Byte index the DMA has produced so far, plus the wrap counter.  A consumer
 * must use both: the index alone cannot tell "caught up" from "lapped".
 */

uint32_t sf32_dmarx_position(uint32_t *wraps);

void sf32_dmarx_stats(struct sf32_dmarx_stats_s *out);

/* Byte at the given buffer offset (bring-up dump). */

uint8_t sf32_dmarx_peek(uint32_t index);

/* Base of the circular buffer, for bulk copies in interrupt context.
 * The delivery path uses memcpy instead of per-byte peeks: 1 KiB of
 * peeks cost ~2.6 ms in the ISR, which is longer than the buffer
 * being refilled.
 */

const uint8_t *sf32_dmarx_buffer(uint32_t *size);

#endif /* CONFIG_SF32_UART_DMARX */

#endif /* __VENDOR_SIFLI_CHIPS_SF32_INCLUDE_SF32_DMARX_H */
