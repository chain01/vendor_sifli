# ##############################################################################
# vendor/sifli/boards/sf32lb57gy_lcd/src/CMakeLists.txt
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

# The board brings up no peripheral of its own in M1A.  It contributes the
# build-time configuration checks; LCD, touch, camera, storage and PMIC code
# arrive with their own batches and are listed here explicitly when they do.

set(SRCS
    sf32lb57gy_boardcheck.c
    sf32lb57gy_bringup.c
)

target_sources(board PRIVATE ${SRCS})


target_include_directories(board PRIVATE ${NUTTX_CHIP_ABS_DIR})
