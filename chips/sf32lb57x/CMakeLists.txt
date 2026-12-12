# SPDX-License-Identifier: Apache-2.0
#
# SiFli SF32LB57x SoC Chip Drivers (libarch)
#

set(SRCS
  sf57_reset.S
  sf57_start.c
  sf57_irq.c
  sf57_clock.c
  sf57_pinmux.c
)

# Headless builds also require the early console hooks.
list(APPEND SRCS sf57_serial.c)

if(CONFIG_ARM_MPU)
  list(APPEND SRCS sf57_mpu.c)
endif()

if(CONFIG_MM_REGIONS GREATER 1)
  list(APPEND SRCS sf57_psram.c)
endif()

if(CONFIG_SF57_NOR)
  list(APPEND SRCS sf57_nor.c)
endif()

if(CONFIG_SF57_EPIC)
  list(APPEND SRCS sf57_epic.c)
endif()

if(CONFIG_SF57_LCDC)
  list(APPEND SRCS sf57_lcdc.c)
endif()

if(CONFIG_SF57_EPD_DISPLAY)
  list(APPEND SRCS sf57_tcon.c)
endif()

if(CONFIG_SF57_TSEN)
  list(APPEND SRCS sf57_tsen.c)
endif()

if(CONFIG_SF57_WDT1)
  list(APPEND SRCS sf57_wdt1.c)
endif()

if(CONFIG_SF57_GPADC OR CONFIG_SF57_BOARD_INPUT OR CONFIG_SF57_EPD_INPUT)
  list(APPEND SRCS sf57_gpadc.c)
endif()
if(CONFIG_SF57_GPIO)
  list(APPEND SRCS sf57_gpio.c)
endif()

if(CONFIG_SF57_I2C)
  list(APPEND SRCS sf57_i2c.c)
endif()

if(CONFIG_SF57_SPI)
  list(APPEND SRCS sf57_spi.c)
endif()

if(CONFIG_SF57_RTC)
  list(APPEND SRCS sf57_rtc.c)
endif()

if(CONFIG_SF57_TRNG)
  list(APPEND SRCS sf57_rng.c)
endif()

if(CONFIG_SF57_WDT)
  list(APPEND SRCS sf57_wdt.c)
endif()

if(CONFIG_SF57_SDCARD)
  list(APPEND SRCS sf57_sdio.c)
endif()

if(CONFIG_NET_ARCH_CHKSUM)
  list(APPEND SRCS sf57_chksum.c)
endif()

if(CONFIG_SF57_SDMMC2 OR CONFIG_SF57_WIFI)
  list(APPEND SRCS sf57_sdmmc2.c)
endif()

if(CONFIG_SF57_AES)
  list(APPEND SRCS sf57_aes.c)
endif()

if(CONFIG_SF57_GPDMA)
  list(APPEND SRCS sf57_dma.c)
endif()

if(CONFIG_SF57_EPD_AUDIO OR CONFIG_SF57_LCD_AUDIO)
  list(APPEND SRCS sf57_audio.c sf57_dac.c sf57_pdm.c)
endif()

if(CONFIG_SF57_ONESHOT)
  list(APPEND SRCS sf57_oneshot.c)
endif()

if(CONFIG_SF57_USBDEV)
  list(APPEND SRCS sf57_usbdev.c)
endif()

if(CONFIG_SF57_BLUETOOTH)
  list(APPEND SRCS sf57_bluetooth.c sf57_radio.c sf57_rfcal.c)
endif()

if(CONFIG_SF57_ACCEL)
  list(APPEND SRCS sf57_accel.c sf57_decode.c)
endif()

if(CONFIG_SF57_TIMER)
  list(APPEND SRCS sf57_timer.c)
endif()

if(CONFIG_SF57_ACPU)
  add_subdirectory(acpu)
endif()

target_sources(arch PRIVATE ${SRCS})
target_include_directories(arch PRIVATE ${CMAKE_CURRENT_LIST_DIR}/include)
