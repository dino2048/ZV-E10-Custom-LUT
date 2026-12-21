/* SPDX-License-Identifier: GPL-3.0-or-later */
.syntax unified
.thumb
.text

.global zvt_gate_press, zvt_gate_release, zvt_gate_create_event, zvt_gate_spinal_zoom
.global zvt_orig_press, zvt_orig_release, zvt_orig_create_event, zvt_orig_spinal_zoom
.global zvt_bridge_ptr, zvt_resume_press, zvt_resume_release, zvt_resume_create_event
.global zvt_resume_spinal_zoom, zvt_spinal_got_off

.balign 4
.thumb_func
zvt_gate_press:
    ldr r3, zvt_bridge_ptr
    ldr.w r12, [r3, #0]
    cmp.w r12, #0
    beq 1f
    dmb ish
    bx r12
1:  b.w zvt_orig_press

.balign 4
.thumb_func
zvt_gate_release:
    ldr r3, zvt_bridge_ptr
    ldr.w r12, [r3, #4]
    cmp.w r12, #0
    beq 1f
    dmb ish
    bx r12
1:  b.w zvt_orig_release

.balign 4
.thumb_func
zvt_gate_create_event:
    ldr r3, zvt_bridge_ptr
    ldr.w r12, [r3, #8]
    cmp.w r12, #0
    beq 1f
    dmb ish
    bx r12
1:  b.w zvt_orig_create_event

.balign 4
.thumb_func
zvt_gate_spinal_zoom:
    ldr r3, zvt_bridge_ptr
    ldr.w r12, [r3, #12]
    cmp.w r12, #0
    beq 1f
    dmb ish
    bx r12
1:  b.w zvt_orig_spinal_zoom

.balign 4
.thumb_func
zvt_orig_press:
    push.w {r4-r10, lr}
    sub sp, #32
    mov.w r9, #20
    movs r2, #1
    ldr.w pc, zvt_resume_press

.balign 4
.thumb_func
zvt_orig_release:
    push.w {r4-r10, lr}
    sub sp, #32
    mov.w r8, #20
    movs r2, #1
    ldr.w pc, zvt_resume_release

.balign 4
.thumb_func
zvt_orig_create_event:
    push {r3, r4, r5, r6, r7, lr}
    movs r0, #16
    add r7, sp, #0
    mov r6, r1
    mov r5, r2
    ldr.w pc, zvt_resume_create_event

.balign 4
.thumb_func
zvt_orig_spinal_zoom:
    push {r4, r5, r6, r7, lr}
    sub sp, #348
    ldr r4, zvt_spinal_got_off
    mov r5, r1
    add r7, sp, #0
    ldr.w pc, zvt_resume_spinal_zoom

.balign 4
zvt_bridge_ptr:          .word 0
zvt_resume_press:        .word 0
zvt_resume_release:      .word 0
zvt_resume_create_event: .word 0
zvt_resume_spinal_zoom:  .word 0
zvt_spinal_got_off:      .word 0
