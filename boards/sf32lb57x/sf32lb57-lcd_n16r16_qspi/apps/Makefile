# SPDX-License-Identifier: Apache-2.0
include $(APPDIR)/Make.defs
ifeq ($(CONFIG_SF57_CPUFREQ),y)
PROGNAME += cpuclk
MAINSRC += cpuclk.c
STACKSIZE += 2048
endif
ifeq ($(CONFIG_SF57_MEMSPEED),y)
PROGNAME += memspeed
MAINSRC += memspeed.c
STACKSIZE += 4096
endif
ifeq ($(CONFIG_SF57_MEMSPEED)$(CONFIG_SF57_CPUFREQ)$(CONFIG_ARM_MPU),yyy)
PROGNAME += busread
MAINSRC += busread.c
ASRCS += read_bursts.S
STACKSIZE += 4096
endif
ifeq ($(CONFIG_SF57_USBDEV),y)
PROGNAME += usbrx
MAINSRC += usbrx.c
STACKSIZE += 2048
endif

ifeq ($(CONFIG_SF57_BOARD_IO),y)
PROGNAME += periph
MAINSRC += periph.c
STACKSIZE += 4096
endif

ifeq ($(CONFIG_SF57_WIFI_AIC),y)
PROGNAME += wifictl
MAINSRC += wifictl.c
STACKSIZE += 4096
endif

include $(APPDIR)/Application.mk
