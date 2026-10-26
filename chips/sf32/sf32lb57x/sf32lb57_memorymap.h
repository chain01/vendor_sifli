/****************************************************************************
 * vendor/sifli/chips/sf32/sf32lb57x/sf32lb57_memorymap.h
 *
 * Licensed to the Apache Software Foundation (ASF) under one or more
 * contributor license agreements.  See the NOTICE file distributed with
 * this work for additional information regarding copyright ownership.  The
 * ASF licenses this file to you under the Apache License, Version 2.0 (the
 * "License"); you may not use this file except in compliance with the
 * License.  You may obtain a copy of the License at
 *
 *   http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
 * WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.  See the
 * License for the specific language governing permissions and limitations
 * under the License.
 *
 ****************************************************************************/

/* SF32LB57 (HCPU) memory map used by the NuttX port.
 *
 * Provenance of every number is given next to it.  "ptab" is the board
 * partition table snapshot of the existing firmware:
 *   research/board/source-baseline/ptab.json
 * "mem_map" is the fixed official SDK reference:
 *   references/SiFli-SDK/drivers/cmsis/sf32lb57x/mem_map.h
 *   (SiFli-SDK d0a932f8b6c26b69b669b8a4a2be1e13eace69b7)
 * "flash.json" is the shipped flash configuration of the existing firmware:
 *   research/board/source-baseline/flash.json
 *
 * Nothing here is a measured result; see docs/boot-contract.md for the
 * confirmed / unconfirmed status of each item.
 */

#ifndef __VENDOR_SIFLI_CHIPS_SF32_SF32LB57X_MEMORYMAP_H
#define __VENDOR_SIFLI_CHIPS_SF32_SF32LB57X_MEMORYMAP_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

/* On-chip memory (HPSYS) ****************************************************/

/* mem_map.h: HPSYS_RAM0_BASE 0x20000000, 128 KiB, DTCM and retention RAM */

#define SF32LB57_HPSYS_RAM0_BASE     0x20000000
#define SF32LB57_HPSYS_RAM0_SIZE     0x00020000

/* mem_map.h: HPSYS_RAM1_BASE 0x20020000, 128 KiB */

#define SF32LB57_HPSYS_RAM1_BASE     0x20020000
#define SF32LB57_HPSYS_RAM1_SIZE     0x00020000

/* mem_map.h: HPSYS_RAM2_BASE 0x20040000, 256 KiB */

#define SF32LB57_HPSYS_RAM2_BASE     0x20040000
#define SF32LB57_HPSYS_RAM2_SIZE     0x00040000

/* ptab: hpsys_ram regions.  HCPU_RAM_DATA [0x20000000, 0x2006fc00),
 * ACPU_RAM_DATA [0x2006fc00, 0x2007f800).
 */

#define SF32LB57_HCPU_RAM_BASE       0x20000000
#define SF32LB57_HCPU_RAM_LIMIT      0x2006fc00

#define SF32LB57_ACPU_RAM_BASE       0x2006fc00
#define SF32LB57_ACPU_RAM_LIMIT      0x2007f800

/* mem_map.h HPSYS_MBOX_BUF_ADDR: 4 * 512 bytes at the very top of HPSYS RAM.
 * 0x2007f800 .. 0x20080000 is shared with the ACPU/LCPU IPC queues and must
 * never be added to the NuttX heap.
 */

#define SF32LB57_MBOX_BASE           0x2007f800
#define SF32LB57_MBOX_LIMIT          0x20080000

/* Bootloader resident code/data inside HPSYS RAM2 (mem_map.h
 * BOOTLOADER_PATCH_CODE_ADDR / BOOTLOADER_PATCH_DATA_ADDR).  Whether the ROM
 * bootloader patch is still live while the application runs is NOT confirmed,
 * so the first NuttX build keeps out of all of HPSYS RAM2.
 */

#define SF32LB57_BOOT_PATCH_CODE_BASE  0x20050000
#define SF32LB57_BOOT_PATCH_CODE_LIMIT 0x20060000
#define SF32LB57_BOOT_PATCH_DATA_BASE  0x20060000
#define SF32LB57_BOOT_PATCH_DATA_LIMIT 0x20070000

/* First-round NuttX RAM window.
 *
 * HPSYS RAM0 only (128 KiB).
 *
 * This limit is not a guess any more: the FTAB read back from the board on
 * 2026-10-26 shows the SFBL bootloader image is *loaded and executed from*
 * HPSYS RAM1:
 *
 *   ftab[3] base=0x12010000 size=0x10000 xip_base=0x20020000
 *   imgs[1] length=0x9728  -> 0x20020000..0x20029728
 *
 * Whether that resident copy is still needed after the handover to the
 * application is unknown, but the NuttX heap must not be allowed to grow into
 * it.  HPSYS RAM1/RAM2 therefore stay out of the window:
 *   - 0x20020000  SFBL image (live or not, unproven)
 *   - 0x20050000  ROM patch code loaded from ftab[5] (must stay resident)
 *   - 0x20060000  ROM patch data
 *   - 0x2006fc00  ACPU reservation, 0x2007f800 IPC mailbox
 *
 * RAM0 is application RAM: the existing firmware starts with MSP=0x20002000
 * (read back from its vector table), so 0x20000000 upwards is already used by
 * the application today.
 *
 * Evidence: evidence/hw-backup-20261026/{ftab,bootloader,main}-*.bin and
 * decode-ftab.py output.  Expansion needs evidence that the SFBL copy is
 * dead; then RAM1 can be added and finally RAM2 (minus patch regions).
 */

#define SF32LB57_NUTTX_RAM_BASE       SF32LB57_HPSYS_RAM0_BASE
#define SF32LB57_NUTTX_RAM_LIMIT      SF32LB57_HPSYS_RAM1_BASE

/* External memory (MPI2 NOR at 0x12000000) ***********************************/

/* mem_map.h: QSPI2_MEM_BASE == MPI2_MEM_BASE == 0x12000000 (XIP window) */

#define SF32LB57_MPI2_BASE           0x12000000

/* ptab region offsets are relative to 0x12000000.
 *
 *   FTAB          0x12000000  0x00010000  (flash_board.py whitelist)
 *   Bootloader    0x12010000  0x00010000  (flash_board.py whitelist)
 *   DFU           0x12020000  0x00060000  (ptab DFU_FLASH_CODE)
 *   HCPU main     0x12200000  0x00200000  (ptab "main", HCPU_FLASH_CODE)
 *
 * flash.json of the existing firmware writes main.bin to 0x12200000 and
 * ftab.bin to 0x12000000, i.e. the application image starts with its vector
 * table at the region base.  That layout is the working hypothesis of this
 * port; the FTAB/secure-boot contract has not been read back from the board
 * yet, so 0x12200000 is a candidate and not a validated flash address.
 */

#define SF32LB57_FTAB_BASE           0x12000000
#define SF32LB57_FTAB_SIZE           0x00010000

#define SF32LB57_BOOTLOADER_BASE     0x12010000
#define SF32LB57_BOOTLOADER_SIZE     0x00010000

#define SF32LB57_DFU_BASE            0x12020000
#define SF32LB57_DFU_SIZE            0x00060000

#define SF32LB57_HCPU_IMAGE_BASE     0x12200000
#define SF32LB57_HCPU_IMAGE_SIZE     0x00200000

/* mem_map.h: PSRAM_BASE 0x60000000.  ptab psram1 is 16 MiB.  Not used by the
 * first NuttX configuration and never added to the heap.
 */

#define SF32LB57_PSRAM_BASE          0x60000000
#define SF32LB57_PSRAM_SIZE          0x01000000

#endif /* __VENDOR_SIFLI_CHIPS_SF32_SF32LB57X_MEMORYMAP_H */
