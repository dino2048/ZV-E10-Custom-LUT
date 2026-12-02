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
.global lv_view_base, lv_fn_open_view_int, lv_fn_orig_enter, lv_da_ctx_addr, lv_fn_label_set_text, lv_fn_label_set_text_direct
.global lv_fn_set_disp, lv_fn_set_pos, lv_fn_set_scale, lv_fn_lang_text
.global lv_fn_on_action, lv_fn_on_exit, lv_fn_on_cursor
.global lv_resume_action, lv_resume_exit, lv_resume_cursor
lv_view_base:        .word 0
lv_fn_open_view_int: .word 0
lv_fn_orig_enter:    .word 0
lv_da_ctx_addr:      .word 0
lv_fn_label_set_text:.word 0
lv_fn_label_set_text_direct:.word 0
lv_fn_set_disp:      .word 0
lv_fn_set_pos:       .word 0
lv_fn_set_scale:     .word 0
lv_fn_lang_text:     .word 0
lv_fn_on_action:     .word 0
lv_fn_on_exit:       .word 0
lv_fn_on_cursor:     .word 0
lv_resume_action:    .word 0
lv_resume_exit:      .word 0
lv_resume_cursor:    .word 0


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
    bl lv_settings_value
    ldr r12, =lv_view_base
    ldr r12, [r12]
    ldr r3, =0x862293
    add r12, r3
    bx r12
