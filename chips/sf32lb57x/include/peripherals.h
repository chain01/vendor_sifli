/* SPDX-License-Identifier: Apache-2.0 */
#ifndef __ARCH_ARM_INCLUDE_SF32LB57X_PERIPHERALS_H
#define __ARCH_ARM_INCLUDE_SF32LB57X_PERIPHERALS_H
#include <nuttx/config.h>
#include <nuttx/dma/dma.h>
#include <nuttx/i2c/i2c_master.h>
#include <nuttx/ioexpander/gpio.h>
#include <nuttx/sdio.h>
#include <nuttx/spi/spi.h>
#include <stdint.h>

/* SF32LB57 FreeIO matrix function identifiers from the SiFli pin table. */
#define SF57_FREEIO_I2C1_SCL 16u
#define SF57_FREEIO_I2C1_SDA 17u
#define SF57_FREEIO_SPI2_CLK 28u
#define SF57_FREEIO_SPI2_CS 29u
#define SF57_FREEIO_SPI2_DI 30u
#define SF57_FREEIO_SPI2_DIO 31u
#define SF57_FREEIO_USART1_TXD 32u
#define SF57_FREEIO_USART1_RXD 33u
#define SF57_FREEIO_USART1_RTS 34u
#define SF57_FREEIO_USART1_CTS 35u

int sf57_pinmux_set_freeio(unsigned pin, unsigned function, uint32_t pull);
int sf57_pinmux_set_fixed(unsigned pin, unsigned function, uint32_t flags);
#ifdef CONFIG_SF57_GPDMA
FAR struct dma_dev_s *sf57_dma_get_device(void);
void sf57_dma_initialize(void);
#endif
#ifdef CONFIG_SF57_SDCARD
struct sdio_dev_s *sf57_sdio_initialize(int slotno);
#endif
int sf57_gpio_register(unsigned pin, enum gpio_pintype_e type, bool input_only);
struct i2c_master_s *sf57_i2c1_initialize(unsigned scl, unsigned sda);
struct spi_dev_s *sf57_spi2_initialize(void);
/* Verify the SPI2 controller with its internal data loop and CS inactive. */
int sf57_spi2_loopback(unsigned hz, enum spi_mode_e mode, int bits,
                       const void *tx, void *rx, size_t words);
#endif
