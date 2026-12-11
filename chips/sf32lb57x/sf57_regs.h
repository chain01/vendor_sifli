/* SPDX-License-Identifier: Apache-2.0 */
#ifndef __ARCH_ARM_SRC_SF32LB57X_REGS_H
#define __ARCH_ARM_SRC_SF32LB57X_REGS_H

/* SF32LB57x HPSYS registers. UART1 and the HXT48 source are available
 * when ROM hands off to an image on MPI2 NOR.
 */
#define SF57_RCC             0x50000000u
#define SF57_RCC_ESR1        (SF57_RCC + 0x10)
#define SF57_RCC_CSR         (SF57_RCC + 0x20)
#define SF57_RCC_CFGR        (SF57_RCC + 0x24)
#define SF57_RCC_PINMUX      (1u << 2)
#define SF57_RCC_USART1      (1u << 3)
#define SF57_SYSCLK_HXT48    1u
#define SF57_PERICLK_HXT48   (1u << 12)
#define SF57_XTAL_HZ        48000000u
#define SF57_PIN_PA(n)       (0x50003000u + 4u * (26u + (n)))
#define SF57_PIN_UART        1u
#define SF57_PIN_PULLUP      (3u << 8)
#define SF57_PIN_INPUT       (1u << 10)
#define SF57_USART1          0x50084000u
#define SF57_UART_CR1        (SF57_USART1 + 0x00)
#define SF57_UART_CR2        (SF57_USART1 + 0x04)
#define SF57_UART_CR3        (SF57_USART1 + 0x08)
#define SF57_UART_BRR        (SF57_USART1 + 0x0c)
#define SF57_UART_ISR        (SF57_USART1 + 0x1c)
#define SF57_UART_ICR        (SF57_USART1 + 0x20)
#define SF57_UART_RDR        (SF57_USART1 + 0x24)
#define SF57_UART_TDR        (SF57_USART1 + 0x28)
#define SF57_UART_MISC       (SF57_USART1 + 0x2c)
#define SF57_UART_8BIT       (2u << 27)
#define SF57_UART_ENABLE     (SF57_UART_8BIT | 1u | (1u << 2) | (1u << 3))
#define SF57_UART_RXNE       (1u << 5)
#define SF57_UART_TC         (1u << 6)
#define SF57_UART_TXE        (1u << 7)
#define SF57_UART_ERRORS     0x0fu
#endif
