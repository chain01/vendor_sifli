# SPDX-License-Identifier: Apache-2.0
include $(TOPDIR)/Make.defs
CSRCS = sf57_board.c
ifeq ($(CONFIG_SF57_SDCARD),y)
CSRCS += sf57_tf.c
CFLAGS += ${INCDIR_PREFIX}$(TOPDIR)/drivers/platform/ioexpander
endif
ifeq ($(CONFIG_SF57_BOARD_EPD)$(CONFIG_SF57_WIFI),yy)
CSRCS += sf57_epd_wifi.c
endif
ifeq ($(CONFIG_SF57_EPD_DISPLAY),y)
CSRCS += sf57_epd.c
endif
ifeq ($(CONFIG_SF57_EPD_INPUT),y)
CSRCS += sf57_epd_input.c
endif
ifneq ($(filter y,$(CONFIG_SF57_BOARD_INPUT) $(CONFIG_SF57_EPD_INPUT)),)
CSRCS += sf57_input.c
endif
ifeq ($(CONFIG_SF57_BOARD_DISPLAY),y)
CSRCS += sf57_display.c
ifeq ($(CONFIG_ETC_ROMFS)$(CONFIG_LCD_DEV),yy)
RCSRCS += etc/init.d/rcS
endif
CFLAGS += ${INCDIR_PREFIX}$(TOPDIR)/drivers/platform/display
CFLAGS += ${INCDIR_PREFIX}$(TOPDIR)/drivers/platform/ioexpander
endif
include $(TOPDIR)/boards/Board.mk

ifeq ($(CONFIG_LV_USE_DEMO_BENCHMARK)$(CONFIG_ETC_ROMFS),yy)
BENCH_ASSETS = bin_demo.bin bin_demo_I8.bin bin_demo_A8.bin
BENCH_DIR = $(TOPDIR)/../apps/graphics/lvgl/lvgl/demos/benchmark/assets
$(ETCSRC): $(addprefix $(ETCDIR)/etc/benchmark/,$(BENCH_ASSETS))
$(ETCDIR)/etc/benchmark/%: $(BENCH_DIR)/%
	$(Q) mkdir -p $(dir $@)
	$(Q) cp $< $@
endif
