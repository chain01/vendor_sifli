/****************************************************************************
 * vendor/sifli/chips/sf32/sf32_gpio_unimplemented.c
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
 * sf32_gpio.c (native pinmux/GPIO, including USART1 PA18/PA19 ownership) is
 * not part of M1A.  This file is only compiled when CONFIG_DEV_GPIO is
 * selected, so a configuration that asks for GPIO support fails the build
 * instead of exposing a driver that does nothing.
 */

#error "SF32LB57: native GPIO/pinmux driver is not implemented yet (M1C); disable CONFIG_DEV_GPIO for the M1A build"
