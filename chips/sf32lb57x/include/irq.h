/* SPDX-License-Identifier: Apache-2.0 */
#ifndef __ARCH_ARM_INCLUDE_SF32LB57X_IRQ_H
#define __ARCH_ARM_INCLUDE_SF32LB57X_IRQ_H

#define SF57_EXTERNAL_IRQS 106
#define NR_IRQS            (16 + SF57_EXTERNAL_IRQS)

/* HCPU peripheral IRQs (NuttX IRQ = 16 + CMSIS IRQn) */
#define SF57_LPTIM1_IRQ    (16 + 46)
#define SF57_LPTIM2_IRQ    (16 + 47)
#define SF57_RTC_IRQ       (16 + 49)
#define SF57_DMAC1_CH1_IRQ (16 + 50)
#define SF57_LCPU2HCPU_IRQ (16 + 58)
#define SF57_USART1_IRQ    (16 + 59)
#define SF57_SPI1_IRQ      (16 + 60)
#define SF57_I2C1_IRQ      (16 + 61)
#define SF57_EPIC_IRQ      (16 + 62)
#define SF57_LCDC1_IRQ     (16 + 63)
#define SF57_AES_IRQ       (16 + 67)
#define SF57_TRNG_IRQ      (16 + 69)
#define SF57_GPTIM1_IRQ    (16 + 70)
#define SF57_GPTIM2_IRQ    (16 + 71)
#define SF57_USART2_IRQ    (16 + 74)
#define SF57_SPI2_IRQ      (16 + 75)
#define SF57_I2C2_IRQ      (16 + 76)
#define SF57_I2C4_IRQ      (16 + 78)
#define SF57_SDMMC1_IRQ    (16 + 79)
#define SF57_SDMMC2_IRQ    (16 + 81)
#define SF57_GPIO1_IRQ     (16 + 84)
#define SF57_USBC_IRQ      (16 + 92)
#define SF57_I2C3_IRQ      (16 + 93)
#define SF57_USART3_IRQ    (16 + 95)

#endif
