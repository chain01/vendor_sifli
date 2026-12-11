/* SPDX-License-Identifier: Apache-2.0 */
#ifndef __ARCH_ARM_SRC_SF32LB57X_REGS_H
#define __ARCH_ARM_SRC_SF32LB57X_REGS_H

/* SF32LB57x HPSYS RCC & Pinmux registers */
#define SF57_RCC             0x50000000u
#define SF57_RCC_ENR1        (SF57_RCC + 0x08)
#define SF57_RCC_ENR2        (SF57_RCC + 0x0c)
#define SF57_RCC_ESR1        (SF57_RCC + 0x10)
#define SF57_RCC_ESR2        (SF57_RCC + 0x14)
#define SF57_RCC_CSR         (SF57_RCC + 0x20)
#define SF57_RCC_CFGR        (SF57_RCC + 0x24)

/* HPSYS_RCC ENR1/ESR1 bits */
#define SF57_RCC_DMAC1       (1u << 0)
#define SF57_RCC_PINMUX      (1u << 2)
#define SF57_RCC_USART1      (1u << 3)
#define SF57_RCC_USART2      (1u << 4)
#define SF57_RCC_AES         (1u << 12)
#define SF57_RCC_TRNG        (1u << 14)
#define SF57_RCC_SPI1        (1u << 20)
#define SF57_RCC_SPI2        (1u << 21)
#define SF57_RCC_I2C1        (1u << 27)
#define SF57_RCC_I2C2        (1u << 28)

/* HPSYS_RCC ENR2/ESR2 bits */
#define SF57_RCC_GPIO1       (1u << 0)
#define SF57_RCC_SDMMC1      (1u << 4)
#define SF57_RCC_SDMMC2      (1u << 5)
#define SF57_RCC_USBC        (1u << 6)
#define SF57_RCC_I2C3        (1u << 8)
#define SF57_RCC_USART3      (1u << 12)
#define SF57_RCC_I2C4        (1u << 25)

#define SF57_SYSCLK_HXT48    1u
#define SF57_PERICLK_HXT48   (1u << 12)
#define SF57_XTAL_HZ         48000000u

/* Pinmux pads (PA00..PA57) */
#define SF57_PIN_PA(n)       (0x50003000u + 4u * (26u + (n)))
#define SF57_PIN_UART        1u
#define SF57_PIN_PULLUP      (3u << 8)
#define SF57_PIN_INPUT       (1u << 10)

/* Peripheral base addresses */
#define SF57_USART1          0x50084000u
#define SF57_USART2          0x50085000u
#define SF57_USART3          0x50086000u

#define SF57_SPI1_BASE       0x50095000u
#define SF57_SPI2_BASE       0x50096000u

#define SF57_I2C1_BASE       0x5009c000u
#define SF57_I2C2_BASE       0x5009d000u
#define SF57_I2C3_BASE       0x5009e000u
#define SF57_I2C4_BASE       0x5009f000u

/* USART register offsets (shared by USART1/2/3) */
#define SF57_UART_CR1_OFF    0x00u
#define SF57_UART_CR2_OFF    0x04u
#define SF57_UART_CR3_OFF    0x08u
#define SF57_UART_BRR_OFF    0x0cu
#define SF57_UART_ISR_OFF    0x1cu
#define SF57_UART_ICR_OFF    0x20u
#define SF57_UART_RDR_OFF    0x24u
#define SF57_UART_TDR_OFF    0x28u
#define SF57_UART_MISC_OFF   0x2cu

/* Backward-compatible USART1 register aliases (also used by stage2) */
#define SF57_UART_CR1        (SF57_USART1 + SF57_UART_CR1_OFF)
#define SF57_UART_CR2        (SF57_USART1 + SF57_UART_CR2_OFF)
#define SF57_UART_CR3        (SF57_USART1 + SF57_UART_CR3_OFF)
#define SF57_UART_BRR        (SF57_USART1 + SF57_UART_BRR_OFF)
#define SF57_UART_ISR        (SF57_USART1 + SF57_UART_ISR_OFF)
#define SF57_UART_ICR        (SF57_USART1 + SF57_UART_ICR_OFF)
#define SF57_UART_RDR        (SF57_USART1 + SF57_UART_RDR_OFF)
#define SF57_UART_TDR        (SF57_USART1 + SF57_UART_TDR_OFF)
#define SF57_UART_MISC       (SF57_USART1 + SF57_UART_MISC_OFF)
#define SF57_UART_8BIT       (2u << 27)
#define SF57_UART_ENABLE     (SF57_UART_8BIT | 1u | (1u << 2) | (1u << 3))
#define SF57_UART_RXNE       (1u << 5)
#define SF57_UART_TC         (1u << 6)
#define SF57_UART_TXE        (1u << 7)
#define SF57_UART_ERRORS     0x0fu

#endif
