/* SPDX-License-Identifier: Apache-2.0 */
.syntax unified
.cpu cortex-m33
.thumb
.section .vectors,"a",%progbits
.balign 512
.word 0x2007f800
.word acpu_reset
.rept 94
.word acpu_fault
.endr
.word acpu_mailbox_irq
.rept 25
.word acpu_fault
.endr
