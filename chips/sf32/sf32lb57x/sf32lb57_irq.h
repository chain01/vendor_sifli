/****************************************************************************
 * vendor/sifli/chips/sf32/sf32lb57x/sf32lb57_irq.h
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

/* SF32LB57 HCPU interrupt table.
 *
 * Source: SiFli-SDK (reference d0a932f8) drivers/cmsis/sf32lb57x/register.h,
 *         enum IRQn (SOC_BF0_HCPU branch).
 *
 * NuttX IRQ numbers are NVIC vector numbers, so a peripheral IRQn N becomes
 * SF32_IRQ(N) == 16 + N.  The values below are the raw IRQn numbers; always
 * use the SF32_IRQ() wrapper or the SF32_IRQ_xxx macros.
 */

#ifndef __VENDOR_SIFLI_CHIPS_SF32_SF32LB57X_IRQ_H
#define __VENDOR_SIFLI_CHIPS_SF32_SF32LB57X_IRQ_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

/* ARMv8-M system exception vectors (IRQn values, not line numbers) */

#define SF32_IRQ_NMI               2
#define SF32_IRQ_HARDFAULT         3
#define SF32_IRQ_MEMFAULT          4
#define SF32_IRQ_BUSFAULT          5
#define SF32_IRQ_USAGEFAULT        6
#define SF32_IRQ_SECUREFAULT       7
#define SF32_IRQ_SVCALL            11
#define SF32_IRQ_DBGMONITOR        12
#define SF32_IRQ_PENDSV            14
#define SF32_IRQ_SYSTICK           15
#define SF32_IRQ_FIRST             16

#define SF32_IRQ(n)                (SF32_IRQ_FIRST + (n))

/* HCPU peripheral IRQn numbers */

#define SF32_IRQN_AON              0
#define SF32_IRQN_BLE_MAC          1
#define SF32_IRQN_DMAC2_CH1        2
#define SF32_IRQN_DMAC2_CH2        3
#define SF32_IRQN_DMAC2_CH3        4
#define SF32_IRQN_DMAC2_CH4        5
#define SF32_IRQN_DMAC2_CH5        6
#define SF32_IRQN_DMAC2_CH6        7
#define SF32_IRQN_DMAC2_CH7        8
#define SF32_IRQN_DMAC2_CH8        9
#define SF32_IRQN_PATCH            10
#define SF32_IRQN_DM_MAC           11
#define SF32_IRQN_USART4           12
#define SF32_IRQN_USART5           13
#define SF32_IRQN_SECU2            14
#define SF32_IRQN_BT_MAC           15
#define SF32_IRQN_BTIM3            16
#define SF32_IRQN_BTIM4            17
#define SF32_IRQN_PTC2             18
#define SF32_IRQN_LPTIM3           19
#define SF32_IRQN_GPIO2            20
/* 21..31 are not wired on this part (InterruptNN_IRQn).  HPSYS0/HPSYS1/
 * HCPU2LCPU/ACPU2LCPU only exist in the LCPU IRQn table (IRQn -1) and are
 * not valid HCPU lines.
 */
#define SF32_IRQN_PTM1_CORE0       32
#define SF32_IRQN_PTM1_CORE1       33
#define SF32_IRQN_PTM1_CORE2       34
#define SF32_IRQN_PTM1_CORE3       35
#define SF32_IRQN_PTM1_CORE4       36
#define SF32_IRQN_PTM1_CORE5       37
#define SF32_IRQN_PTM1_CORE6       38
#define SF32_IRQN_PTM1_CORE7       39
/* 40..45 are not wired on this part (InterruptNN_IRQn) */
#define SF32_IRQN_LPTIM1           46
#define SF32_IRQN_LPTIM2           47
#define SF32_IRQN_CHG              48
#define SF32_IRQN_RTC              49
#define SF32_IRQN_DMAC1_CH1        50
#define SF32_IRQN_DMAC1_CH2        51
#define SF32_IRQN_DMAC1_CH3        52
#define SF32_IRQN_DMAC1_CH4        53
#define SF32_IRQN_DMAC1_CH5        54
#define SF32_IRQN_DMAC1_CH6        55
#define SF32_IRQN_DMAC1_CH7        56
#define SF32_IRQN_DMAC1_CH8        57
#define SF32_IRQN_LCPU2HCPU        58
#define SF32_IRQN_USART1           59
#define SF32_IRQN_SPI1             60
#define SF32_IRQN_I2C1             61
#define SF32_IRQN_EPIC             62
#define SF32_IRQN_LCDC1            63
#define SF32_IRQN_I2S1             64
#define SF32_IRQN_GPADC            65
#define SF32_IRQN_EFUSEC           66
#define SF32_IRQN_AES              67
/* 68 is not wired on this part (Interrupt68_IRQn) */
#define SF32_IRQN_TRNG             69
#define SF32_IRQN_GPTIM1           70
#define SF32_IRQN_GPTIM2           71
#define SF32_IRQN_BTIM1            72
#define SF32_IRQN_BTIM2            73
#define SF32_IRQN_USART2           74
#define SF32_IRQN_SPI2             75
#define SF32_IRQN_I2C2             76
/* 77 is not wired on this part (Interrupt77_IRQn) */
#define SF32_IRQN_I2C4             78
#define SF32_IRQN_SDMMC1           79
#define SF32_IRQN_ACPU2HCPU        80
#define SF32_IRQN_SDMMC2           81
#define SF32_IRQN_PDM1             82
#define SF32_IRQN_CAN1             83
#define SF32_IRQN_GPIO1            84
#define SF32_IRQN_MPI1             85
#define SF32_IRQN_MPI2             86
#define SF32_IRQN_MPI3             87
#define SF32_IRQN_PDM2             88
#define SF32_IRQN_EZIP             89
#define SF32_IRQN_AUDPRC           90
#define SF32_IRQN_TSEN             91
#define SF32_IRQN_USBC             92
#define SF32_IRQN_I2C3             93
#define SF32_IRQN_ATIM1            94
#define SF32_IRQN_USART3           95
#define SF32_IRQN_AUD_HP           96
#define SF32_IRQN_DCMI             97
#define SF32_IRQN_SECU1            98
#define SF32_IRQN_JPEGD            99
#define SF32_IRQN_CAN2             100
#define SF32_IRQN_ATIM2            101
/* 102 is not wired on this part (Interrupt102_IRQn) */
#define SF32_IRQN_I2S2             103
/* 104 is not wired on this part (Interrupt104_IRQn) */
#define SF32_IRQN_PWM1             105

/* Convenience macros: NuttX IRQ number of the peripheral used by this port */

#define SF32_IRQ_USART1            SF32_IRQ(SF32_IRQN_USART1)   /* 75 */
#define SF32_IRQ_GPIO1             SF32_IRQ(SF32_IRQN_GPIO1)    /* 100 */
#define SF32_IRQ_LCPU2HCPU         SF32_IRQ(SF32_IRQN_LCPU2HCPU)/* 74 */

#endif /* __VENDOR_SIFLI_CHIPS_SF32_SF32LB57X_IRQ_H */
