# SPDX-License-Identifier: Apache-2.0

target_sources(board PRIVATE sf57_board.c)
if(CONFIG_SF57_BOARD_DISPLAY)
  target_sources(board PRIVATE sf57_display.c)
  if(CONFIG_ETC_ROMFS AND CONFIG_LCD_DEV)
    if(CONFIG_LV_USE_DEMO_BENCHMARK)
      foreach(asset bin_demo.bin bin_demo_I8.bin bin_demo_A8.bin)
        set(dst ${CMAKE_CURRENT_BINARY_DIR}/etc/benchmark/${asset})
        configure_file(${NUTTX_APPS_DIR}/graphics/lvgl/lvgl/demos/benchmark/assets/${asset}
                       ${dst} COPYONLY)
        list(APPEND bench_assets ${dst})
      endforeach()
    endif()
    nuttx_add_romfs(NAME etc MOUNTPOINT etc RCSRCS etc/init.d/rcS
                    DEPENDS ${bench_assets} PATH ${CMAKE_CURRENT_BINARY_DIR}/etc)
    target_link_libraries(board PRIVATE romfs_etc)
  endif()
endif()
