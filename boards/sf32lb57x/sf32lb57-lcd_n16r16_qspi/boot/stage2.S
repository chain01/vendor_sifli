/* SPDX-License-Identifier: Apache-2.0 */
#include "sf57_layout.h"
.syntax unified
.thumb
.section .vectors,"a",%progbits
.word SF57_BOOT_STACK
.word sf57_stage2
.rept 14
.word sf57_boot_halt
.endr
.section .text.boot,"ax",%progbits
.global sf57_stage2
.type sf57_stage2, %function
.thumb_func
sf57_stage2:
  cpsid i
  movs r0, #0
  msr msplim, r0
  msr psplim, r0
  msr control, r0
  isb
  ldr r0, =SF57_BOOT_STACK
  msr msp, r0
  ldr r0, =0xe000ed08
  ldr r1, =SF57_BOOT_RUN
  str r1, [r0]
  dsb
  isb
  bl sf57_boot_main
.type sf57_boot_halt,%function
.thumb_func
sf57_boot_halt:
  wfe
  b sf57_boot_halt

.global sf57_enter_app
.type sf57_enter_app,%function
.thumb_func
sf57_enter_app:
  /* No stack references after replacing the loader's MSP. */
  msr msp, r0
  dsb
  isb
  bx r1
