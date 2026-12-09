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
