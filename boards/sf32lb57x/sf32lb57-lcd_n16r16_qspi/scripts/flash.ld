/* SPDX-License-Identifier: Apache-2.0 */
#include <nuttx/config.h>
#include "../include/sf57_layout.h"
MEMORY
{
  flash (rx) : ORIGIN = SF57_APP_BASE, LENGTH = SF57_APP_LIMIT
  ram (rwx)  : ORIGIN = SF57_SRAM_BASE, LENGTH = SF57_SRAM_SIZE
}
/* Distinct ELF load records for writable data and the SRAM-resident
 * NOR routines. ROM consumes the flat image produced from their LMAs. */
PHDRS
{
  code PT_LOAD FLAGS(5);
  data PT_LOAD FLAGS(6);
  ramcode PT_LOAD FLAGS(5);
  zero PT_LOAD FLAGS(6);
  note PT_NOTE FLAGS(4);
  exidx 0x70000001 FLAGS(4);
}
ENTRY(__start)
EXTERN(_vectors)
SECTIONS
{
  .text : {
    _stext = .;
    KEEP(*(.vectors))
    *(.text .text.* .rodata .rodata.* .gnu.linkonce.t.* .gnu.linkonce.r.*)
    *(.glue_7 .glue_7t .got .got.*)
    _etext = .;
  } > flash :code
  .note.gnu.build-id : { *(.note.gnu.build-id) } > flash :code :note
  ASSERT(_vectors == ORIGIN(flash), "vectors must precede metadata")
  .init_array : {
    _sinit = .;
    KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*)))
    KEEP(*(.init_array))
    _einit = .;
  } > flash :code
  .ARM.extab : { *(.ARM.extab*) } > flash :code
  .ARM.exidx : { __exidx_start = .; *(.ARM.exidx*) __exidx_end = .; } > flash :code :exidx
  .data : {
    _sdata = .;
    *(.data .data.* .gnu.linkonce.d.*)
    . = ALIGN(4);
    _edata = .;
  } > ram AT > flash :data
  _eronly = LOADADDR(.data);
  .ramfunc : {
    _sramfuncs = .;
    KEEP(*(.ramfunc .ramfunc.*))
    . = ALIGN(4);
    _eramfuncs = .;
  } > ram AT > flash :ramcode
  _framfuncs = LOADADDR(.ramfunc);
  .bss (NOLOAD) : {
    _sbss = .;
    /* CoreMark's static byte array is passed to a list of pointers.
     * The upstream algorithm requires an aligned data block. */
    . = ALIGN(8);
    *(.bss.static_memblk)
    *(.bss .bss.* COMMON)
    . = ALIGN(8);
    _ebss = .;
  } > ram :zero
}
