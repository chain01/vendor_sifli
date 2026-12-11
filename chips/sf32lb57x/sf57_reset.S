/* SPDX-License-Identifier: Apache-2.0 */
.syntax unified
.thumb
.section .text.__start,"ax",%progbits
.global __start
.type __start, %function
.thumb_func
__start:
  cpsid i
  /* ROM and stage 2 may leave a limit referring to their own stack.
   * Do this before any compiler-generated PUSH on the application's MSP.
   */
  movs r0, #0
  msr msplim, r0
  msr psplim, r0
  msr control, r0
  isb
  ldr r0, =_vectors
  ldr r1, [r0]
  msr msp, r1
  ldr r1, =0xe000ed08
  str r0, [r1]
  dsb
  isb
  b sf57_start
.size __start, .-__start
