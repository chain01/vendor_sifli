# SPDX-License-Identifier: Apache-2.0

target_include_directories(board PRIVATE ${CMAKE_CURRENT_LIST_DIR})

if(CONFIG_SF57_AW9523 OR CONFIG_SF57_WIFI OR CONFIG_SF57_SDCARD)
  target_sources(drivers PRIVATE aw9523.c)
  target_include_directories(drivers PRIVATE ${CMAKE_CURRENT_LIST_DIR})
endif()
