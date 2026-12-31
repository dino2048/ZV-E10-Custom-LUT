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
.global zvt_stock_create_event
.hidden zvt_stock_create_event
.thumb_func
zvt_stock_create_event:
    push {r3, r4, r5, r6, r7, lr}
    movs r0, #16
    add r7, sp, #0
    mov r6, r1
    mov r5, r2
    ldr.w pc, 1f
.balign 4
.global zvt_resume_create_event
zvt_resume_create_event:
1:  .word 0

.balign 4
.global zvt_stock_spinal_zoom
.hidden zvt_stock_spinal_zoom
.thumb_func
zvt_stock_spinal_zoom:
    push {r4, r5, r6, r7, lr}
    sub sp, #348
    ldr r4, zvt_spinal_got_off
    mov r5, r1
    add r7, sp, #0
    ldr.w pc, 1f
.balign 4
.global zvt_resume_spinal_zoom
zvt_resume_spinal_zoom:
1:  .word 0
.global zvt_spinal_got_off
zvt_spinal_got_off:
    .word 0

.balign 4
.global zvt_stock_mfm_handle
.hidden zvt_stock_mfm_handle
.thumb_func
zvt_stock_mfm_handle:
    push.w {r3-r11, lr}
    add r7, sp, #0
    mov r8, r0
    ldr.w pc, 1f
.balign 4
.global zvt_resume_mfm_handle
zvt_resume_mfm_handle:
1:  .word 0

.balign 4
.global zvt_zoom_ratio
.hidden zvt_zoom_ratio
.thumb_func
zvt_zoom_ratio:
    push {r0, r1, r2, r3, r12, lr}
    mov r0, r8
    bl zvt_zoom_ratio_c
    pop {r0, r1, r2, r3, r12, lr}
    ldrh.w r3, [r7, #142]
    str r3, [r7, #24]
    ldmia r5!, {r0, r1, r2, r3}
    stmia r6!, {r0, r1, r2, r3}
    ldr.w pc, 1f
.balign 4
.global zvt_resume_zoom_ratio
zvt_resume_zoom_ratio:
1:  .word 0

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
