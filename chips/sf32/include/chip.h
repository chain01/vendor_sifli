/****************************************************************************
 * vendor/sifli/chips/sf32/include/chip.h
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

#ifndef __VENDOR_SIFLI_CHIPS_SF32_INCLUDE_CHIP_H
#define __VENDOR_SIFLI_CHIPS_SF32_INCLUDE_CHIP_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>
#include <arch/irq.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* This is an ARMv8-M Cortex-M33 chip: tell the generic ARMv8-M vector code
 * how many peripheral interrupt lines exist (NR_IRQS includes the 16 system
 * exceptions, NVIC_IRQ_FIRST == 16).
 */

#define ARMV8M_PERIPHERAL_INTERRUPTS (NR_IRQS - NVIC_IRQ_FIRST)

#endif /* __VENDOR_SIFLI_CHIPS_SF32_INCLUDE_CHIP_H */
