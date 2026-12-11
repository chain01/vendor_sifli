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
