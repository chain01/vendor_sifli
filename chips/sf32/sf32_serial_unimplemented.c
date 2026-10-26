/****************************************************************************
 * vendor/sifli/chips/sf32/sf32_serial_unimplemented.c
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
 * sf32_serial.c does not exist yet: the interrupt driven USART lower half is
 * batch M1C.  This translation unit is only added to the build when the
 * configuration asks for a serial console / serial driver, so a configuration
 * that expects a console fails here instead of producing an image whose
 * /dev/console silently does nothing.
 *
 * M1A only provides the polled up_putc()/arm_lowputc() early sink in
 * sf32_lowputc.c, and that sink does not register a character device.
 */

#error "SF32LB57: serial driver (/dev/console) is not implemented yet (M1C); disable CONFIG_DEV_CONSOLE and CONFIG_STANDARD_SERIAL for the M1A build"
