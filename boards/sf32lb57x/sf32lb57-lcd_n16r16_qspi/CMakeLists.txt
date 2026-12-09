# SPDX-License-Identifier: Apache-2.0
target_sources(board PRIVATE src/sf57_board.c)
set_property(GLOBAL PROPERTY LD_SCRIPT ${CMAKE_CURRENT_LIST_DIR}/scripts/flash.ld)
set_property(GLOBAL PROPERTY LD_SCRIPT_DEPENDS
             ${CMAKE_CURRENT_LIST_DIR}/include/sf57_layout.h)
