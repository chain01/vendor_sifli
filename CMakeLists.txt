# SPDX-License-Identifier: Apache-2.0
if(CONFIG_SF57_MEMSPEED)
  nuttx_add_application(NAME memspeed STACKSIZE 4096
    SRCS boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/apps/memspeed.c)
endif()
if(CONFIG_SF57_CPUFREQ)
  nuttx_add_application(NAME cpuclk STACKSIZE 2048
    SRCS boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/apps/cpuclk.c)
endif()
if(CONFIG_SF57_MEMSPEED AND CONFIG_SF57_CPUFREQ AND CONFIG_ARM_MPU)
  set(diag_dir boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/apps)
  nuttx_add_application(NAME busread STACKSIZE 4096
    SRCS ${diag_dir}/busread.c ${diag_dir}/read_bursts.S)
endif()
if(CONFIG_LV_USE_DRAW_EPIC AND CONFIG_SF57_EPIC)
  set(EPIC_LVGL_DIR ${CMAKE_CURRENT_LIST_DIR}/chips/sf32lb57x/lv_draw_epic)
  target_sources(lvgl PRIVATE
    ${EPIC_LVGL_DIR}/lv_draw_epic.c
    ${EPIC_LVGL_DIR}/lv_draw_epic_fill.c
    ${EPIC_LVGL_DIR}/lv_draw_epic_img.c
    ${EPIC_LVGL_DIR}/lv_draw_epic_label.c)
  target_include_directories(lvgl PRIVATE
    ${EPIC_LVGL_DIR}
    ${NUTTX_APPS_DIR}/graphics/lvgl)
endif()

if(CONFIG_SF57_EPIC_DIAG)
  nuttx_add_application(NAME epictl STACKSIZE 4096
    SRCS boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/apps/epictl.c)
  target_include_directories(apps_epictl PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/boards/sf32lb57x/drivers/display)
endif()
if(CONFIG_SF57_BOARD_DISPLAY AND CONFIG_LCD_DEV)
  nuttx_add_application(NAME lcdtest STACKSIZE 4096
    SRCS boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/apps/lcdtest.c)
  target_include_directories(apps_lcdtest PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/boards/sf32lb57x/drivers/display)
endif()
if(CONFIG_SF57_AMP_COREMARK)
  add_subdirectory(boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/amp)
endif()
if(CONFIG_SF57_BOARD_IO)
  nuttx_add_application(NAME periph STACKSIZE 4096
    SRCS boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/apps/periph.c)
endif()

if(CONFIG_SF57_WIFI_AIC)
  set(AIC8800_DRV_DIR
    ${CMAKE_CURRENT_LIST_DIR}/boards/sf32lb57x/drivers/wireless/aic8800)
  nuttx_add_application(NAME wifictl STACKSIZE 4096
    SRCS boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/apps/wifictl.c)
  target_include_directories(apps_wifictl PRIVATE
    ${AIC8800_DRV_DIR}/include
    ${AIC8800_DRV_DIR}/sdk/include
    ${AIC8800_DRV_DIR}/sdk/include/drv_api/inc
    ${AIC8800_DRV_DIR}/sdk/include/drv_wifi
    ${AIC8800_DRV_DIR}/sdk/include/utils/inc
    ${AIC8800_DRV_DIR}/sdk/port/inc)
endif()
