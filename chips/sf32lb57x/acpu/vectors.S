/* SPDX-License-Identifier: Apache-2.0 */
.syntax unified
.cpu cortex-m33
.thumb
.section .vectors,"a",%progbits
.balign 512
.word _stack_top
.word acpu_reset
.rept 94
.word acpu_fault
.endr
.word acpu_mailbox
.rept 25
.word acpu_fault
.endr
