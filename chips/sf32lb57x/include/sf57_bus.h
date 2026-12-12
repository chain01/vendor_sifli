/* SPDX-License-Identifier: Apache-2.0 */
#ifndef __ARCH_ARM_INCLUDE_SF32LB57X_SF57_BUS_H
#define __ARCH_ARM_INCLUDE_SF32LB57X_SF57_BUS_H

#include <nuttx/config.h>
#include <nuttx/fs/ioctl.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef CONFIG_SF57_UART_DMA
/* Synchronous, unframed 8-bit I/O. Provide one or both buffers. RX is
 * armed before TX. Keep the TTY quiescent for the duration of this ioctl.
 * Only a complete, error-free RX block is returned to the caller.
 */

#define SF57IOC_UART_DMA    _TIOC(0x57)
#define SF57_UART_DMA_MAX   256

struct sf57_uart_dma_s
{
  const uint8_t *tx;
  uint8_t *rx;
  uint16_t len;
  uint16_t timeout_ms; /* 1..2000 */
  uint16_t tx_done;
  uint16_t rx_done;
  uint32_t isr;        /* USART status at completion or timeout */
};

struct dma_chan_s;
struct dma_chan_s *sf57_dma_try_get(unsigned int index);
#endif

#if defined(CONFIG_SF57_BUSCTL) && defined(CONFIG_SF57_I2C)
struct sf57_i2c_stats_s
{
  uint32_t transfers;
  uint32_t errors;
  uint32_t nack;
  uint32_t timeout;
  uint32_t arbitration;
  uint32_t hz;
  uint32_t sr;
  uint16_t address;
  uint8_t lines;
  uint8_t read;
  int byte;      /* -2 idle, -1 address, data byte index, -3 STOP */
  int result;
};

int sf57_i2c_stats(int bus, struct sf57_i2c_stats_s *out);
#endif

#if defined(CONFIG_SF57_BUSCTL) && defined(CONFIG_SF57_SPI)
#  include <nuttx/spi/spi.h>
struct sf57_spi_stats_s
{
  uint32_t pio_words;
  uint32_t dma_words;
  uint32_t dma_chunks;
  bool dma_enabled;
};

int sf57_spi_stats(int bus, struct sf57_spi_stats_s *out);
int sf57_spi_wire(int bus, unsigned hz, enum spi_mode_e mode, int bits,
                  const void *tx, void *rx, size_t words);
#endif

#endif /* __ARCH_ARM_INCLUDE_SF32LB57X_SF57_BUS_H */
