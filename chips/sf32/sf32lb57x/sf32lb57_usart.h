/****************************************************************************
 * vendor/sifli/chips/sf32/sf32lb57x/sf32lb57_usart.h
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

/* Minimal SF32LB57 USART register definitions.
 *
 * These are plain register offsets taken from the fixed official SDK
 * reference (SiFli-SDK d0a932f8):
 *   drivers/cmsis/Include/usart.h          (USART_TypeDef layout)
 *   drivers/cmsis/sf32lb57x/register.h     (USART1_BASE 0x50084000)
 *
 * Only the handful of fields needed by the polled early-output path are
 * declared.  No HAL type, handle or function is exposed to NuttX code: this
 * header is the native boundary for M1A and is extended only when the real
 * interrupt driven driver arrives (M1C).
 */

#ifndef __VENDOR_SIFLI_CHIPS_SF32_SF32LB57X_USART_H
#define __VENDOR_SIFLI_CHIPS_SF32_SF32LB57X_USART_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>
#include <stdint.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Register block base addresses (register.h) */

#define SF32LB57_USART1_BASE        0x50084000
#define SF32LB57_USART2_BASE        0x50085000
#define SF32LB57_USART3_BASE        0x50086000

/* Register offsets (usart.h USART_TypeDef) */

#define SF32LB57_USART_CR1_OFFSET   0x00
#define SF32LB57_USART_CR2_OFFSET   0x04
#define SF32LB57_USART_CR3_OFFSET   0x08
#define SF32LB57_USART_BRR_OFFSET   0x0c
#define SF32LB57_USART_ISR_OFFSET   0x1c
#define SF32LB57_USART_ICR_OFFSET   0x20
#define SF32LB57_USART_RDR_OFFSET   0x24
#define SF32LB57_USART_TDR_OFFSET   0x28

#define SF32LB57_USART1_CR1         (SF32LB57_USART1_BASE + \
                                     SF32LB57_USART_CR1_OFFSET)
#define SF32LB57_USART1_BRR         (SF32LB57_USART1_BASE + \
                                     SF32LB57_USART_BRR_OFFSET)
#define SF32LB57_USART1_ISR         (SF32LB57_USART1_BASE + \
                                     SF32LB57_USART_ISR_OFFSET)
#define SF32LB57_USART1_TDR         (SF32LB57_USART1_BASE + \
                                     SF32LB57_USART_TDR_OFFSET)

/* CR1 bits (usart.h) */

#define SF32LB57_USART_CR1_UE       (1 << 0)
#define SF32LB57_USART_CR1_RE       (1 << 2)
#define SF32LB57_USART_CR1_TE       (1 << 3)
/* Idle-line interrupt, bit 4.  Source: SiFli-SDK drivers/cmsis/Include/
 * usart.h: USART_CR1_IDLEIE_Pos = 4.  Needed by the DMA receive path to
 * deliver short packets that never cross a half/full boundary.
 */

#define SF32LB57_USART_CR1_IDLEIE   (1 << 4)

#define SF32LB57_USART_CR1_RXNEIE   (1 << 5)
#define SF32LB57_USART_CR1_TXEIE    (1 << 7)
#define SF32LB57_USART_CR1_PEIE     (1 << 8)
#define SF32LB57_USART_CR1_PS       (1 << 9)
#define SF32LB57_USART_CR1_PCE      (1 << 10)
#define SF32LB57_USART_CR1_OVER8    (1 << 14)

/* Word length encoding (bf0_hal_uart.h, UART_WORDLENGTH_*):
 *   M[1:0] = 00 -> 6 data bits   01 -> 7
 *            10 -> 8 data bits   11 -> 9
 * The field starts at bit 27 and is TWO bits wide.  Writing zero therefore
 * selects 6-bit frames, not 8: a plain "clear M" is wrong (review issue R2).
 */

#define SF32LB57_USART_CR1_M_SHIFT   27
#define SF32LB57_USART_CR1_M_MASK    (3 << SF32LB57_USART_CR1_M_SHIFT)
#define SF32LB57_USART_CR1_M_6B      (0 << SF32LB57_USART_CR1_M_SHIFT)
#define SF32LB57_USART_CR1_M_7B      (1 << SF32LB57_USART_CR1_M_SHIFT)
#define SF32LB57_USART_CR1_M_8B      (2 << SF32LB57_USART_CR1_M_SHIFT)
#define SF32LB57_USART_CR1_M_9B      (3 << SF32LB57_USART_CR1_M_SHIFT)

/* CR2 bits (usart.h) */

#define SF32LB57_USART_CR2_STOP     (3 << 12)   /* 00 = 1 stop bit */

/* CR3 bits (usart.h) */

#define SF32LB57_USART_CR3_EIE      (1 << 0)    /* error interrupt enable */

/* ISR bits (usart.h) */

#define SF32LB57_USART_ISR_PE       (1 << 0)
#define SF32LB57_USART_ISR_FE       (1 << 1)
#define SF32LB57_USART_ISR_NE       (1 << 2)
#define SF32LB57_USART_ISR_ORE      (1 << 3)
#define SF32LB57_USART_ISR_IDLE     (1 << 4)
#define SF32LB57_USART_ISR_RXNE     (1 << 5)
#define SF32LB57_USART_ISR_TC       (1 << 6)
#define SF32LB57_USART_ISR_BUSY     (1 << 16)
#define SF32LB57_USART_ISR_TXE      (1 << 7)

/* ICR bits (usart.h): write one to clear the corresponding ISR flag */

#define SF32LB57_USART_ICR_PECF     (1 << 0)
#define SF32LB57_USART_ICR_FECF     (1 << 1)
#define SF32LB57_USART_ICR_NCF      (1 << 2)
#define SF32LB57_USART_ICR_ORECF    (1 << 3)
#define SF32LB57_USART_ICR_IDLECF   (1 << 4)
#define SF32LB57_USART_ICR_TCCF     (1 << 6)

/****************************************************************************
 * Public Types
 ****************************************************************************/

#ifndef __ASSEMBLY__

/* Read/write helpers are provided by arch/arm/src/common/arm_internal.h
 * (getreg32/putreg32); this header deliberately declares no functions.
 */

#endif /* __ASSEMBLY__ */

#endif /* __VENDOR_SIFLI_CHIPS_SF32_SF32LB57X_USART_H */
