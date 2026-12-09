/* SPDX-License-Identifier: Apache-2.0 */
#include "sf57_layout.h"
MEMORY { loader (rwx) : ORIGIN = SF57_BOOT_RUN, LENGTH = SF57_BOOT_LIMIT }
ENTRY(sf57_stage2)
SECTIONS {
  .text : { KEEP(*(.vectors)) *(.text .text.* .rodata .rodata.*) } > loader
  .data : { *(.data .data.*) } > loader
  .bss (NOLOAD) : { *(.bss .bss.* COMMON) } > loader
  ASSERT(SIZEOF(.bss) == 0, "initialize stage2 state explicitly")
  /DISCARD/ : { *(.note.* .ARM.exidx*) }
}
