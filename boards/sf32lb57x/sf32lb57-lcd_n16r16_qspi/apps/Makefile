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
include $(APPDIR)/Application.mk
