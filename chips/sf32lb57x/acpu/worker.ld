/* SPDX-License-Identifier: Apache-2.0 */
/* SF32LB57GYD7N6 partition table: keep both mailbox pairs outside our RAM. */
ENTRY(acpu_reset)
MEMORY
{
  ram (rwx) : ORIGIN = 0x2006fc00, LENGTH = 0xfc00
}
PHDRS
{
  code PT_LOAD FLAGS(5);
  data PT_LOAD FLAGS(6);
}
_stack_top = ORIGIN(ram) + LENGTH(ram);
SECTIONS
{
  .text : { KEEP(*(.vectors)) *(.text .text.* .rodata .rodata.*) } > ram :code
  .ARM.exidx : { *(.ARM.exidx*) } > ram :code
  .data : { *(.data .data.*) } > ram :data
  .bss (NOLOAD) : {
    . = ALIGN(4);
    _bss_start = .;
    *(.bss .bss.* COMMON)
    . = ALIGN(4);
    _bss_end = .;
  } > ram
  ASSERT(_bss_end <= _stack_top - 4096, "ACPU stack overlaps image")
}
