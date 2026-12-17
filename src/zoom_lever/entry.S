/* SPDX-License-Identifier: GPL-3.0-or-later */
.syntax unified
.thumb
.text

.balign 4
.global zvl_bound_state
.hidden zvl_bound_state
.thumb_func
zvl_bound_state:
    ldr r0, zvl_state_slot
    bx lr

.balign 4
.global zvl_state_slot
zvl_state_slot:
    .word 0

.section .note.GNU-stack,"",%progbits
