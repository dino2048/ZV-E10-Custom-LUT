/* SPDX-License-Identifier: GPL-3.0-or-later */
.syntax unified
.thumb
.text

/* Replay the audited 12 bytes before resuming the stock function.
 * Slots are filled by the host before sealing the image RX. */
.macro stock name, reg
    .balign 4
    .global zvt_stock_\name
    .hidden zvt_stock_\name
    .thumb_func
zvt_stock_\name:
    push.w {r4-r10, lr}
    sub sp, #32
    mov.w \reg, #20
    movs r2, #1
    ldr.w pc, 1f
    .global zvt_resume_\name
zvt_resume_\name:
1:  .word 0
.endm
stock press, r9
stock release, r8

.balign 4
.global zvt_bound_state
.hidden zvt_bound_state
.thumb_func
zvt_bound_state:
    ldr r0, zvt_state_slot
    bx lr
.global zvt_state_slot
zvt_state_slot:
    .word 0

.section .note.GNU-stack,"",%progbits
