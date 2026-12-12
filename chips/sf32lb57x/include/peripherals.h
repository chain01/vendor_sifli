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

/* SF32LB57x FreeIO matrix function identifiers (from SiFli bf0_pin_const.h) */
#define SF57_FREEIO_I2C1_SCL    16u
#define SF57_FREEIO_I2C1_SDA    17u
#define SF57_FREEIO_I2C2_SCL    18u
#define SF57_FREEIO_I2C2_SDA    19u
#define SF57_FREEIO_I2C3_SCL    20u
#define SF57_FREEIO_I2C3_SDA    21u
#define SF57_FREEIO_I2C4_SCL    22u
#define SF57_FREEIO_I2C4_SDA    23u

#define SF57_FREEIO_SPI1_CLK    24u
#define SF57_FREEIO_SPI1_CS     25u
#define SF57_FREEIO_SPI1_DI     26u
#define SF57_FREEIO_SPI1_DIO    27u
#define SF57_FREEIO_SPI2_CLK    28u
#define SF57_FREEIO_SPI2_CS     29u
#define SF57_FREEIO_SPI2_DI     30u
#define SF57_FREEIO_SPI2_DIO    31u

#define SF57_FREEIO_USART1_TXD  32u
#define SF57_FREEIO_USART1_RXD  33u
#define SF57_FREEIO_USART1_RTS  34u
#define SF57_FREEIO_USART1_CTS  35u
#define SF57_FREEIO_USART2_TXD  36u
#define SF57_FREEIO_USART2_RXD  37u
#define SF57_FREEIO_USART2_RTS  38u
#define SF57_FREEIO_USART2_CTS  39u
#define SF57_FREEIO_USART3_TXD  40u
#define SF57_FREEIO_USART3_RXD  41u
#define SF57_FREEIO_USART3_RTS  42u
#define SF57_FREEIO_USART3_CTS  43u

#define SF57_FREEIO_LCDC1_TE    121u
#define SF57_FREEIO_LCDC1_CS    123u
#define SF57_FREEIO_LCDC1_CLK   124u
#define SF57_FREEIO_LCDC1_D0    127u
#define SF57_FREEIO_LCDC1_D1    128u
#define SF57_FREEIO_LCDC1_D2    129u
#define SF57_FREEIO_LCDC1_D3    130u

/* Pinmux helpers */
int sf57_pinmux_set_input(unsigned int pin);
int sf57_pinmux_set_output(unsigned int pin, bool high);
int sf57_pinmux_read(unsigned int pin);
bool sf57_pinmux_pins_shorted(unsigned int pin_a, unsigned int pin_b);
int sf57_pinmux_set_drive(unsigned int pin, unsigned int milliamps);
int sf57_pinmux_set_freeio(unsigned pin, unsigned function, uint32_t pull);
int sf57_pinmux_set_fixed(unsigned pin, unsigned function, uint32_t flags);

/* GPDMA */
#ifdef CONFIG_SF57_GPDMA
FAR struct dma_dev_s *sf57_dma_get_device(void);
void sf57_dma_initialize(void);
#endif

#ifdef CONFIG_SF57_LCD_AUDIO
int sf57_lcd_audio_power(unsigned int pin, bool on);
#endif
#if defined(CONFIG_SF57_EPD_AUDIO) || defined(CONFIG_SF57_LCD_AUDIO)
int sf57_audio_initialize(unsigned int pa_enable, unsigned int mic_enable);
#endif

/* TF socket on SDMMC1 (LCD) or SDMMC2 (EPD). */
#ifdef CONFIG_SF57_SDCARD
FAR struct sdio_dev_s *sf57_sdio_initialize(int slotno);
unsigned int sf57_sdio_buswidth(void);
#if CONFIG_MMCSD_MULTIBLOCK_LIMIT > 1
struct sf57_sd_stats_s
{
  uint32_t hz;
  uint32_t reads;
  uint32_t writes;
  uint32_t errors;
};

void sf57_sdio_stats(FAR struct sf57_sd_stats_s *stats);
#endif
void sf57_sdio_mediachange(struct sdio_dev_s *dev, bool present);
#endif

/* GPIO1 */
#ifdef CONFIG_SF57_GPIO
int sf57_gpio_register(unsigned pin, enum gpio_pintype_e type, bool input_only);
int sf57_gpio_falling(unsigned pin, pin_interrupt_t handler);
#endif

#if defined(CONFIG_SF57_BOARD_INPUT) || defined(CONFIG_SF57_EPD_INPUT)
void sf57_gpadc_key_init(void);
int sf57_gpadc_key_read(void);
#endif

/* Multi-instance I2C (bus = 1..4) */
#ifdef CONFIG_SF57_I2C
FAR struct i2c_master_s *sf57_i2c_initialize(int bus);
FAR struct i2c_master_s *sf57_i2c_initialize_pins(int bus, unsigned scl,
                                                  unsigned sda,
                                                  uint32_t default_hz);
FAR struct i2c_master_s *sf57_i2c1_initialize(unsigned scl, unsigned sda);
#endif

/* Multi-instance SPI (bus = 1..2) */
#ifdef CONFIG_SF57_SPI
FAR struct spi_dev_s *sf57_spi_initialize(int bus);
int sf57_spi_loopback(int bus, unsigned hz, enum spi_mode_e mode, int bits,
                      FAR const void *tx, FAR void *rx, size_t words);
FAR struct spi_dev_s *sf57_spi2_initialize(void);
int sf57_spi2_loopback(unsigned hz, enum spi_mode_e mode, int bits,
                       FAR const void *tx, FAR void *rx, size_t words);
#endif

#endif
