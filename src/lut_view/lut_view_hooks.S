@ Thumb-2 trampolines for ViewCreativeStyle::Action (0x8CE9A4) and Exit (0x8CD3F0).
.syntax unified
.thumb
.section .lv_hooks,"ax"

@ ---- Action hook @ view + 0x8CE9A4 (8 bytes: push {r4,r5,r7,lr}; mov r4,r0; add r7,sp,#0; cmp r1,#22) ----
.global lv_tramp_action
.thumb_func
lv_tramp_action:
    push {r0, r1, r2, r3, r12, lr}
    ldr  r12, lv_fn_on_action
    blx  r12
    cmp  r0, #0
    pop  {r0, r1, r2, r3, r12, lr}
    bne  1f
    @ Replay original 8 bytes at 0x8CE9A4..0x8CE9AC, then resume at 0x8CE9AC | 1
    push {r4, r5, r7, lr}
    mov  r4, r0
    add  r7, sp, #0
    cmp  r1, #22
    ldr  r12, lv_resume_action
    bx   r12
1:
    bx   lr

@ ---- Exit hook @ view + 0x8CD3F0 (10 bytes: push {r4,r5,r7,lr}; mov r4,r0; add r7,sp,#0; ldr.w r0,[r0,#0x154]) ----
.global lv_tramp_exit
.thumb_func
lv_tramp_exit:
    push {r0, r1, r2, r3, r12, lr}
    ldr  r12, lv_fn_on_exit
    blx  r12
    pop  {r0, r1, r2, r3, r12, lr}
    push {r4, r5, r7, lr}
    mov  r4, r0
    add  r7, sp, #0
    ldr.w r0, [r0, #0x154]
    ldr  r12, lv_resume_exit
    bx   r12

@ ---- Cursor hook @ view + 0x8CC110 (8 bytes: push {r3,r4,r7,lr}; mov r4,r1; add r7,sp,#0; cmp r2,#6) ----
.global lv_tramp_cursor
.thumb_func
lv_tramp_cursor:
    push {r0, r1, r2, r3, r12, lr}
    ldr  r12, lv_fn_on_cursor
    blx  r12
    cmp  r0, #0
    bge  2f
    pop  {r0, r1, r2, r3, r12, lr}
    push {r3, r4, r7, lr}
    mov  r4, r1
    add  r7, sp, #0
    cmp  r2, #6
    ldr  r12, lv_resume_cursor
    bx   r12
2:
    add  sp, #4
    pop  {r1, r2, r3, r12, pc}

.align 2
.global lv_fn_on_action, lv_fn_on_exit, lv_fn_on_cursor, lv_fn_settings_value
.global lv_resume_action, lv_resume_exit, lv_resume_cursor, lv_resume_value
lv_fn_on_action:     .word 0
lv_fn_on_exit:       .word 0
lv_fn_on_cursor:     .word 0
lv_fn_settings_value:.word 0
lv_resume_action:    .word 0
lv_resume_exit:      .word 0
lv_resume_cursor:    .word 0
lv_resume_value:     .word 0


/* Replaces the first instruction of the native value setter sequence.
 * r4 is the live button, r7 the native frame, r10 its vtable owner.
 */
.global lv_tramp_settings_value
.thumb_func
lv_tramp_settings_value:
    mov r0, r4
    ldr r1, [r7, #84]
    ldr r2, [r10]
    ldr r2, [r2, #444]
    ldr r12, lv_fn_settings_value
    blx r12
    ldr r12, lv_resume_value
    bx r12

/* ViewBase::openView(this, id, cond, bool) @ libObj + 0x1394B0 (Custom Key -> 0x21). */
.global lv_tramp_cs_custom_key
.thumb_func
lv_tramp_cs_custom_key:
    push {r0, r1, r2, r3, r12, lr}
    ldr r12, lv_fn_cs_custom_key
    blx r12
    pop {r0, r1, r2, r3, r12, lr}
    push {r7, lr}
    add r7, sp, #0
    ldr r12, lv_fn_open_vb_inner
    blx r12
    ldr.w pc, lv_resume_open_vb

.align 2
.global lv_fn_cs_custom_key, lv_fn_open_vb_inner, lv_resume_open_vb
lv_fn_cs_custom_key: .word 0
lv_fn_open_vb_inner: .word 0
lv_resume_open_vb:   .word 0

@ ---- Transition hook @ view + 0x8CD4F0 (8 bytes: stmdb sp!, {r4-r8, lr}; add r7, sp, #0; mov r4, r0) ----
.global lv_tramp_transition
.thumb_func
lv_tramp_transition:
    push {r4, r5, r6, r7, r8, lr}
    mov  r4, r0
    mov  r5, r1
    mov  r6, r2
    movs r7, #0
    cbz  r5, 1f
    ldr  r7, [r5]
1:
    bl   lv_orig_transition
    mov  r0, r4
    mov  r1, r5
    mov  r2, r6
    mov  r3, r7
    ldr  r12, lv_fn_on_transition
    blx  r12
    pop  {r4, r5, r6, r7, r8, pc}

.thumb_func
lv_orig_transition:
    stmdb sp!, {r4, r5, r6, r7, r8, lr}
    add  r7, sp, #0
    mov  r4, r0
    ldr  r12, lv_resume_transition
    bx   r12

.align 2
.global lv_fn_on_transition, lv_resume_transition
lv_fn_on_transition:  .word 0
lv_resume_transition: .word 0
