/* SPDX-License-Identifier: Apache-2.0 */
ENTRY(acpu_reset)
MEMORY
{
  text (rx) : ORIGIN = 0x2006fc00, LENGTH = 0xc400
  local (rw) : ORIGIN = 0x2007c800, LENGTH = 0x1000
}
SECTIONS
{
  .text : { KEEP(*(.vectors)) *(.text .text.* .rodata .rodata.*) } > text
  .ARM.exidx : { *(.ARM.exidx*) } > text
  .data : { *(.data .data.*) } > local
  ASSERT(SIZEOF(.data) == 0, "worker must not require data relocation")
  .bss (NOLOAD) : {
    . = ALIGN(4); _bss_start = .; *(.bss .bss.* COMMON)
    . = ALIGN(4); _bss_end = .;
  } > local
  ASSERT(ADDR(.text) == 0x2006fc00, "unexpected worker vector base")
}
