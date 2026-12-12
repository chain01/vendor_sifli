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

if(CONFIG_SF57_ACCEL_DIAG)
  nuttx_add_application(NAME accelctl STACKSIZE 6144
    SRCS boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/apps/accelctl.c)
endif()

if(CONFIG_SF57_TIMER_DIAG)
  nuttx_add_application(NAME timerctl STACKSIZE 4096
    SRCS boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/apps/timerctl.c)
endif()

if(CONFIG_SF57_BUSCTL)
  nuttx_add_application(NAME busctl STACKSIZE 4096
    SRCS boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/apps/busctl.c)
endif()

if(CONFIG_SF57_ACPU)
  nuttx_add_application(NAME acpuctl STACKSIZE 4096
    SRCS boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/apps/acpuctl.c)
endif()

if(CONFIG_SF57_SOC_DIAG)
  nuttx_add_application(NAME socctl STACKSIZE 4096
    SRCS boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/apps/socctl.c)
endif()

if(CONFIG_SF57_SDCARD AND CONFIG_FS_FAT)
  set(SF57_TF_APPS boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/apps)
  nuttx_add_application(NAME tfctl STACKSIZE 8192
    SRCS ${SF57_TF_APPS}/tfctl.c ${SF57_TF_APPS}/tfbench.c)
endif()

if(CONFIG_QUICKAPP AND CONFIG_SF57_BOARD_EPD)
  target_sources(lvgl PRIVATE boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/apps/sf57_qa_epd.c)
endif()

if(CONFIG_QUICKAPP AND CONFIG_SF57_WIFI_AIC)
  nuttx_add_application(NAME qaloop STACKSIZE 4096
    SRCS boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/apps/qaloop.c)
endif()

if(CONFIG_SF57_LCD_AUDIO OR CONFIG_SF57_EPD_AUDIO)
  nuttx_add_application(NAME audioctl STACKSIZE 6144
    SRCS boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/apps/audioctl.c)
endif()

if(CONFIG_SF57_BOARD_EPD)
  set(SF57_EPD_APPS boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/apps)
  if(CONFIG_SF57_EPD_DISPLAY)
    nuttx_add_application(NAME epdctl STACKSIZE 4096 SRCS ${SF57_EPD_APPS}/epdctl.c)
  endif()
  if(CONFIG_SF57_EPD_INPUT)
    nuttx_add_application(NAME epdinput STACKSIZE 4096 SRCS ${SF57_EPD_APPS}/epdinput.c)
  endif()
endif()

if(CONFIG_SF57_BOARD_INPUT)
  set(SF57_INPUT_DIR ${CMAKE_CURRENT_LIST_DIR}/boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/apps)
  nuttx_add_application(NAME inputtest STACKSIZE 4096 SRCS ${SF57_INPUT_DIR}/inputtest.c)
  if(CONFIG_LV_USE_NUTTX_CUSTOM_INIT AND CONFIG_LV_USE_NUTTX_TOUCHSCREEN AND CONFIG_LV_USE_NUTTX_LCD)
    target_sources(lvgl PRIVATE ${SF57_INPUT_DIR}/sf57_lvinput.c)
    if(CONFIG_QUICKAPP AND CONFIG_SF57_BOARD_DISPLAY AND CONFIG_LV_USE_FREETYPE)
      target_sources(lvgl PRIVATE ${SF57_INPUT_DIR}/sf57_qa_font.c)
      target_link_options(nuttx PRIVATE -Wl,--wrap=FT_New_Face)
    endif()
  endif()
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

if(CONFIG_SF57_WIFI_AIC AND CONFIG_BUILD_FLAT)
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
