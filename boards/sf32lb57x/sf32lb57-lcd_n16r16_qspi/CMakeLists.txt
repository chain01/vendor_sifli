# SPDX-License-Identifier: Apache-2.0
#
# SiFli SF32LB57-DevKit-LCD (sf32lb57-lcd_n16r16_qspi) Board Build
#

add_subdirectory(src)

set_property(GLOBAL PROPERTY LD_SCRIPT ${CMAKE_CURRENT_LIST_DIR}/scripts/flash.ld)
set_property(GLOBAL PROPERTY LD_SCRIPT_DEPENDS
             ${CMAKE_CURRENT_LIST_DIR}/include/sf57_layout.h)
