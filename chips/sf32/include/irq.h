/****************************************************************************
 * vendor/sifli/chips/sf32/include/irq.h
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

/* This file should never be included directly but, rather, only indirectly
 * through nuttx/irq.h.
 */

#ifndef __VENDOR_SIFLI_CHIPS_SF32_INCLUDE_IRQ_H
#define __VENDOR_SIFLI_CHIPS_SF32_INCLUDE_IRQ_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <sys/types.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* NuttX IRQ numbers are NVIC vector numbers: the 16 ARMv8-M system
 * exceptions come first, then the peripheral interrupts.
 */

#define NVIC_IRQ_FIRST  (16)   /* Vector number of the first peripheral IRQ */

/* SF32LB57 HCPU peripheral interrupt count.
 *
 * Source: SiFli-SDK (fixed reference d0a932f8) drivers/cmsis/sf32lb57x/
 *         register.h, IRQn_Type:
 *           AON_IRQn                = 0
 *           ...
 *           PWM1_IRQn               = 105
 *           "Interrupts 106 .. 479 are left out"
 *
 * So the highest implemented line is 105 and 106 lines exist.  Some numbers
 * inside the range are not wired on this part and appear as
 * "InterruptNN_IRQn": 21..31, 40..45, 68, 77, 102, 104.  They stay in the
 * table as reserved lines and must not be enabled by a driver.
 *
 * NVIC priority: __NVIC_PRIO_BITS == 3 for the SF32LB57 HCPU (same source),
 * therefore only bits[7:5] of each priority byte are implemented.
 */

#define SF32LB57_IRQ_LINES    (106)
#define SF32LB57_IRQ_MAX      (SF32LB57_IRQ_LINES - 1)   /* 105 */

#define NR_IRQS               (SF32LB57_IRQ_LINES + NVIC_IRQ_FIRST)

/* NVIC priority levels (3 implemented bits, step 0x20) */

#define NVIC_SYSH_PRIORITY_MAX      0x00 /* Zero is maximum priority */
#define NVIC_SYSH_PRIORITY_DEFAULT  0x80 /* Midpoint is the default */
#define NVIC_SYSH_PRIORITY_MIN      0xe0 /* All bits set in minimum priority */
#define NVIC_SYSH_PRIORITY_STEP     0x20 /* Three bits of priority used */

#endif /* __VENDOR_SIFLI_CHIPS_SF32_INCLUDE_IRQ_H */
