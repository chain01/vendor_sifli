/* SPDX-License-Identifier: Apache-2.0 */
/* Board-specific layout from the SF32LB57GYD7N6 NOR partition table.
 * Also parsed by the offline image packer; use literal hex constants.
 */
#ifndef __SF57_LAYOUT_H
#define __SF57_LAYOUT_H
#define SF57_NOR_BASE       0x12000000
#define SF57_NOR_SIZE       0x01000000
#define SF57_TABLE_SIZE     0x00008000
#define SF57_TABLE_IMAGES   0x00001000
#define SF57_TABLE_IMG_SIZE 0x00000200
#define SF57_CAL_BASE       0x12008000
#define SF57_CAL_SIZE       0x00002000
#define SF57_BOOT_STORAGE   0x12010000
#define SF57_BOOT_LIMIT     0x00010000
#define SF57_BOOT_RUN       0x20020000
#define SF57_BOOT_STACK     0x20042000
#define SF57_APP_BASE       0x12020000
#define SF57_SRAM_BASE      0x20000000
#define SF57_SRAM_SIZE      0x0006fc00
#define SF57_PSRAM_BASE     0x60000000
#define SF57_PSRAM_SIZE     0x01000000
#ifdef CONFIG_SF57_BOARD_EPD
#  include "sf57_epd_layout.h"
#else
#define SF57_APP_LIMIT      0x00700000
#define SF57_FS_BASE        0x128e0000
#define SF57_FS_SIZE        0x00400000
/* Unallocated on this board; reserve the final 64 KiB for memspeed. */
#define SF57_BENCH_BASE     0x12ff0000
#define SF57_BENCH_SIZE     0x00010000
#endif
#endif
