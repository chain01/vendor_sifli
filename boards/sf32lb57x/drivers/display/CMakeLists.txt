# SPDX-License-Identifier: Apache-2.0
if(CONFIG_SF57_CO5300)
  target_sources(drivers PRIVATE co5300.c)
  target_include_directories(board PRIVATE ${CMAKE_CURRENT_LIST_DIR})
endif()
