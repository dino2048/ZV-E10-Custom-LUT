/* SPDX-License-Identifier: GPL-3.0-or-later */
.syntax unified
.thumb
.text

.global zvt_gate_press, zvt_gate_release
.global zvt_orig_press, zvt_orig_release
.global zvt_bridge_ptr, zvt_resume_press, zvt_resume_release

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
zvt_bridge_ptr:     .word 0
zvt_resume_press:   .word 0
zvt_resume_release: .word 0
