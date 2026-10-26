/****************************************************************************
 * vendor/sifli/chips/sf32/sf32_timer_unimplemented.c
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

/* Explicit build break, not an empty stub.
 *
 * up_timer_initialize() for SF32LB57 needs a confirmed SysTick/CoreClock
 * source (HCLK is only known from an unverified firmware banner).  That work
 * is batch M1C, together with CONFIG_ARMV8M_SYSTICK.  This file is only
 * compiled when CONFIG_TIMER_ARCH is selected, so enabling the system tick
 * before its clock is confirmed fails the build instead of producing a
 * silently non-ticking kernel.
 */

#error "SF32LB57: up_timer_initialize()/SysTick is not implemented yet (M1C); disable CONFIG_TIMER_ARCH and CONFIG_ARMV8M_SYSTICK for the M1A build"
