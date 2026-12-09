/* SPDX-License-Identifier: Apache-2.0 */
.syntax unified
.thumb
.section .text.sf57_read_bursts,"ax",%progbits
.global sf57_read_bursts
.type sf57_read_bursts,%function
.thumb_func
sf57_read_bursts:
  push {r4-r9,lr}
  movs r12, #0
  cbz r1, 2f
  .p2align 3
1:
  ldmia r0!, {r2-r9}
  eors r2, r3
  eors r4, r5
  eors r6, r7
  eor r8, r8, r9
  eors r2, r4
  eor r6, r6, r8
  eor r12, r12, r2
  eor r12, r12, r6
  ldmia r0!, {r2-r9}
  eors r2, r3
  eors r4, r5
  eors r6, r7
  eor r8, r8, r9
  eors r2, r4
  eor r6, r6, r8
  eor r12, r12, r2
  eor r12, r12, r6
  subs r1, r1, #64
  bne 1b
2:
  mov r0, r12
  pop {r4-r9,pc}
.size sf57_read_bursts, .-sf57_read_bursts

/* Store full 32-byte lines with sequential AXI transfers. Caller owns a
 * line-aligned, non-empty multiple of 64 bytes and drains the D-cache. */
.section .text.sf57_fill_bursts,"ax",%progbits
.global sf57_fill_bursts
.type sf57_fill_bursts,%function
.thumb_func
sf57_fill_bursts:
  push {r4-r9,lr}
  adds r3, r2, #1
  adds r4, r2, #2
  adds r5, r2, #3
  adds r6, r2, #4
  adds r7, r2, #5
  add r8, r2, #6
  add r9, r2, #7
  .p2align 3
3:
  stmia r0!, {r2-r9}
  stmia r0!, {r2-r9}
  subs r1, r1, #64
  bne 3b
  pop {r4-r9,pc}
.size sf57_fill_bursts, .-sf57_fill_bursts
