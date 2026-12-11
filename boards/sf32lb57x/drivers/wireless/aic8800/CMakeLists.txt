# SPDX-License-Identifier: Apache-2.0
#
# AIC8800 Wi-Fi Host Driver & NuttX Port (isolated kernel library)
#

target_include_directories(board PRIVATE ${CMAKE_CURRENT_LIST_DIR}/include)

if(CONFIG_SF57_WIFI_AIC)
  set(AIC_SDK_DIR ${CMAKE_CURRENT_LIST_DIR}/sdk)

  nuttx_add_kernel_library(aic8800_wifi)

  target_sources(aic8800_wifi PRIVATE
    port/aic_wifi.c
    port/aic_sdio.c
    port/aic_net.c
    port/aic_osal.c
    port/aic_compat.c
    ${AIC_SDK_DIR}/platform/fmac/aic_fw_port.c
    ${AIC_SDK_DIR}/platform/fmac/aic_chip_desc_port.c
    ${AIC_SDK_DIR}/platform/fmac/userconfig.c
    ${AIC_SDK_DIR}/platform/wifi_port.c
    ${AIC_SDK_DIR}/platform/wifi_port_sta.c
    ${AIC_SDK_DIR}/platform/wifi_port_ap.c
    ${AIC_SDK_DIR}/platform/wifi_port_p2p.c
    ${AIC_SDK_DIR}/platform/wifi_port_wps.c
    ${AIC_SDK_DIR}/platform/wifi_port_cmd.c
    ${AIC_SDK_DIR}/platform/bt/aic_bt_host.c
  )

  target_include_directories(aic8800_wifi PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/include
    ${CMAKE_CURRENT_LIST_DIR}/port
    ${AIC_SDK_DIR}/include
    ${AIC_SDK_DIR}/include/drv_api/inc
    ${AIC_SDK_DIR}/include/drv_wifi
    ${AIC_SDK_DIR}/include/utils/inc
    ${AIC_SDK_DIR}/port/inc
    ${AIC_SDK_DIR}/platform/fmac
    ${AIC_SDK_DIR}/platform/fmac/fw
    ${AIC_SDK_DIR}/platform
    ${AIC_SDK_DIR}/platform/bt
    ${AIC_SDK_DIR}/platform/wifi
    ${AIC_SDK_DIR}/platform/uapapi
  )

  # Scoped strictly PRIVATE to aic8800_wifi — never leaked to global nuttx targets.
  target_compile_definitions(aic8800_wifi PRIVATE
    CONFIG_RX_NOCOPY
    CONFIG_AIC8800D80N
    CONFIG_AIC8800D80N_U02C
    CONFIG_LOAD_FW=2
    CONFIG_SDIO_SUPPORT
    CONFIG_SDIO_BUS_PWRCTRL
    CONFIG_SDIO_BUS_PWRCTRL_DYN
    AIC_HCI_OVER_SDIO
    SYS_SOCK_DEFINE
    PLATFORM_NO_FILE
    LWIP_DHCPS=0
  )

  # Prebuilt AIC host & mbedtls archives (kept isolated here so future swap to
  # full source build touches only this directory).
  set_property(GLOBAL APPEND PROPERTY NUTTX_KERNEL_LIBRARIES
    ${AIC_SDK_DIR}/lib/libaic8800_driver.a
    ${AIC_SDK_DIR}/lib/libaic_mbedtls.a
  )
endif()
