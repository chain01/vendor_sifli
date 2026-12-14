# ##############################################################################
# vendor/sifli/chips/sf32/CMakeLists.txt
#
# Licensed to the Apache Software Foundation (ASF) under one or more
# contributor license agreements.  See the NOTICE file distributed with this
# work for additional information regarding copyright ownership.  The ASF
# licenses this file to you under the Apache License, Version 2.0 (the
# "License"); you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#   http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
# WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.  See the
# License for the specific language governing permissions and limitations
# under the License.
#
# ##############################################################################

# Explicit source list only.  No glob over vendor HAL directories, no global
# USE_HAL_DRIVER, no SDK include path injection.  Anything that is not listed
# here is not part of the image; see docs/dependency-ledger.md.

set(SRCS
    sf32_start.c
    sf32_irq.c
    sf32_allocateheap.c
    sf32_lowputc.c
)

# USART1 console / serial port (M1C).  Needed whenever a console or the
# standard serial driver is configured.

if(CONFIG_DEV_CONSOLE OR CONFIG_STANDARD_SERIAL)
  list(APPEND SRCS sf32_serial.c sf32_pinmux.c)
endif()

# M2-A1: minimal PA-bank GPIO (input read / output drive) plus the board pad
# ownership that goes with it.  Not the NuttX GPIO lower half.

if(CONFIG_SF32_GPIO)
  list(APPEND SRCS sf32_gpio.c)
endif()

# Raw single-consumer measurement harness for H-06.  Diagnostic image only:
# it becomes the init task and owns the console by itself (see Kconfig).

if(CONFIG_SF32_UART_TEST)
  list(APPEND SRCS sf32_uarttest.c)
endif()

# M2-A2: I2C1 master.  Step 1 is clock/pin/timing only; the transaction state
# machine is added with the next commit.

if(CONFIG_SF32_I2C)
  list(APPEND SRCS sf32_i2c.c)
endif()

# USART1 receive by circular DMA (batch C).  Default off and not yet wired to
# the NuttX serial ring: see the Kconfig help.

if(CONFIG_SF32_UART_DMARX)
  list(APPEND SRCS sf32_dmarx.c)
endif()

# System tick: generic ARMv8-M SysTick with the measured core clock.

if(CONFIG_TIMER_ARCH)
  list(APPEND SRCS sf32_timer.c)
endif()

# A configuration that asks for a driver this batch does not implement yet
# must fail the build.  This translation unit contains a single #error.

if(CONFIG_DEV_GPIO)
  list(APPEND SRCS sf32_gpio_unimplemented.c)
endif()

if(CONFIG_SF32_LPTIM)
  list(APPEND SRCS sf32_lptim.c)
endif()

if(CONFIG_SF32_PM)
  list(APPEND SRCS sf32_pm.c)
endif()

if(CONFIG_SF32_EPD_HIBERNATE)
  list(APPEND SRCS sf32_rtcwake.c)
endif()

target_sources(arch PRIVATE ${SRCS})

# SF32LB57_HCPU marks the HCPU build of a dual-core die.  It is a plain
# compile-time selector for the register set, not a SDK/HAL switch.

target_compile_definitions(arch PRIVATE SF32LB57_HCPU=1)

target_include_directories(arch PRIVATE ${NUTTX_CHIP_ABS_DIR}/include)
