# ##############################################################################
# vendor/sifli/boards/sf32lb57_epd/src/CMakeLists.txt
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

target_sources(board PRIVATE sf32_epd.c)
target_include_directories(board PRIVATE ${NUTTX_CHIP_ABS_DIR})

if(CONFIG_SF32_PM)
  nuttx_add_application(NAME sfpm STACKSIZE 4096 PRIORITY 100 SRCS sfpm.c)
endif()

if(CONFIG_SF32_EPD_BT)
  nuttx_add_application(NAME sfbt STACKSIZE 12288 PRIORITY 100 SRCS sfbt.c sfbt_link.c)
endif()
