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

ifeq ($(CONFIG_SF57_ACCEL_DIAG),y)
PROGNAME += accelctl
MAINSRC += accelctl.c
STACKSIZE += 6144
endif

ifeq ($(CONFIG_SF57_TIMER_DIAG),y)
PROGNAME += timerctl
MAINSRC += timerctl.c
STACKSIZE += 4096
endif

ifeq ($(CONFIG_SF57_BUSCTL),y)
PROGNAME += busctl
MAINSRC += busctl.c
STACKSIZE += 4096
endif

ifeq ($(CONFIG_SF57_SOC_DIAG),y)
PROGNAME += socctl
MAINSRC += socctl.c
STACKSIZE += 4096
endif

ifeq ($(CONFIG_SF57_EPIC_DIAG),y)
PROGNAME += epictl
MAINSRC += epictl.c
STACKSIZE += 4096
endif

ifeq ($(CONFIG_SF57_BOARD_DISPLAY)$(CONFIG_LCD_DEV),yy)
CFLAGS += ${INCDIR_PREFIX}$(TOPDIR)/drivers/platform/display
PROGNAME += lcdtest
MAINSRC += lcdtest.c
STACKSIZE += 4096
endif

ifneq ($(filter y,$(CONFIG_SF57_EPD_AUDIO) $(CONFIG_SF57_LCD_AUDIO)),)
PROGNAME += audioctl
MAINSRC += audioctl.c
STACKSIZE += 6144
endif
ifeq ($(CONFIG_SF57_EPD_DISPLAY),y)
PROGNAME += epdctl
MAINSRC += epdctl.c
STACKSIZE += 4096
endif
ifeq ($(CONFIG_SF57_EPD_INPUT),y)
PROGNAME += epdinput
MAINSRC += epdinput.c
STACKSIZE += 4096
endif

include $(APPDIR)/Application.mk
