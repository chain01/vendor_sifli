/* SPDX-License-Identifier: Apache-2.0 */
/* SiFli-EPD-Platform project/sf32lb57-epd-gyd7n6_hcpu/ptab.json.
 * Preserve resources, ACPU, BLE, wave table and the end-of-NOR DFU area.
 * No writable benchmarking partition on this board.
 */
#ifndef __SF57_EPD_LAYOUT_H
#define __SF57_EPD_LAYOUT_H
#define SF57_APP_LIMIT      0x003b8000
#define SF57_RESOURCE_BASE  0x123d8000
#define SF57_RESOURCE_SIZE  0x00748000
#define SF57_WAVE_BASE      0x12b20000
#define SF57_WAVE_SIZE      0x00040000
#define SF57_FS_BASE        0x12b60000
#define SF57_FS_SIZE        0x00460000
#define SF57_DFU_BASE       0x12fc0000
#define SF57_DFU_SIZE       0x00040000
#endif
