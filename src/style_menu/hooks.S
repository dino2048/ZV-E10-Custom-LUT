@ ZV-E10 custom color menu: two native hooks as Thumb trampolines.
@ The installer patches the resume words with the live viewUnified2 base.
.syntax unified
.thumb
.section .hooks,"ax"

.global hook_set_root
.thumb_func
hook_set_root:
    push {r0, r1, r2, lr}          @ 16 bytes: keeps r2 and the 8-byte stack alignment
.ifndef NOPAYLOAD
    ldr  r2, =payload_ctx
    ldr  r12, hook_fn_set_root
    blx  r12
    mov  r3, r0
.endif
    pop  {r0, r1, r2, lr}
.ifndef NOPAYLOAD
    cmp  r3, #0
    it   ne
    movne r1, r3
.endif
    mov  r4, r0
    add  r7, sp, #0
    cbz  r1, 9f
    add.w r3, r0, #0x18400
    add.w r3, r3, #0x2ac
    str  r1, [r3]
    ldr  r2, hook_set_root_resume1
    bx   r2
9:
    ldr  r2, hook_set_root_resume2
    bx   r2

.align 2
.global hook_fn_set_root, hook_fn_enter
hook_fn_set_root: .word 0
hook_fn_enter:    .word 0

.align 2
.global hook_set_root_resume1, hook_set_root_resume2
hook_set_root_resume1: .word 0
hook_set_root_resume2: .word 0

.global hook_enter
.thumb_func
hook_enter:
    push {r0, r1, r2, lr}
.ifndef NOPAYLOAD
    ldr  r2, =payload_ctx
    ldr  r12, hook_fn_enter
    blx  r12
    cmp  r0, #0
    blt  9f
    add  sp, #12
    pop  {pc}
9:
.endif
    pop  {r0, r1, r2, lr}
    add.w r3, r0, #0x18400
    add.w r3, r3, #0x2b0
    ldr  ip, hook_enter_resume
    bx   ip
.align 2
.global hook_enter_resume
hook_enter_resume: .word 0

@ ---- GEN_Label::setTextDirect observation hook (libObj + 0x115740) ----
@ Not built by default: it is only needed for the one-off observation run, and
@ leaving it out frees room in .hooks so .cold can hold the menu-liveness check.
.ifdef WITH_TEXT_HOOK
.global hook_set_text
.thumb_func
hook_set_text:
    push {r0, r1, r2, lr}
    ldr  r2, =payload_ctx
    ldr  r12, hook_fn_text
    blx  r12
    pop  {r0, r1, r2, lr}
    mov  r4, r0
    add.w r5, r0, #0x16c
    add  r7, sp, #0
    mov  r6, r1
    mov  r0, r5
    ldr  r2, hook_text_resume
    bx   r2
.align 2
.global hook_fn_text, hook_text_resume
hook_fn_text:     .word 0
hook_text_resume: .word 0
.endif

@ Filled by hotpatch.py with libobj + GEN_Label::setText(unsigned) + 1.
@ Used by PATCH_D to write the row value label immediately.
.align 2
.global hook_fn_label_set_text
hook_fn_label_set_text: .word 0

@ The native popup's per-row label call reaches preload through this Thumb veneer.
.section .text.sd_popup,"ax"
.align 2
.global da_popup_draw, da_popup_renderer
.thumb_func
da_popup_draw:
    ldr.w r12, da_popup_renderer
    bx r12
.align 2
da_popup_renderer: .word 0

.align 2
.global da_popup_confirm, da_popup_confirmer
.thumb_func
da_popup_confirm:
    ldr.w r12, da_popup_confirmer
    bx r12
.align 2
da_popup_confirmer: .word 0

.ifdef FULLSCREEN_PACK_MENU
@ ViewSettingMenu::Action. The original CMP recomputes flags after the replay.
.section .zvc_menu_hooks,"ax"
.align 2
.global da_menu_action, da_menu_action_handler, da_menu_action_resume
.thumb_func
da_menu_action:
    push {r0-r3, r12, lr}
    ldr.w r12, da_menu_action_handler
    blx r12
    cmp r0, #0
    pop {r0-r3, r12, lr}
    bne 1f
    push {r4, r5, r7, lr}
    mov r4, r0
    ldr.w pc, da_menu_action_resume
1:
    bx lr
.align 2
da_menu_action_handler: .word 0
da_menu_action_resume: .word 0

@ Native center-key eligibility, before the event mapper emits Action(1).
.global da_menu_ok, da_menu_ok_handler, da_menu_ok_resume
.thumb_func
da_menu_ok:
    push {r0-r3, r12, lr}
    ldr.w r12, da_menu_ok_handler
    blx r12
    cmp r0, #0
    pop {r0-r3, r12, lr}
    bne 2f
    push.w {r4-r8, lr}
    ldr.w pc, da_menu_ok_resume
2:
    movs r0, #1
    bx lr
.align 2
da_menu_ok_handler: .word 0
da_menu_ok_resume: .word 0

.global da_menu_exit, da_menu_exit_handler, da_menu_exit_resume
.thumb_func
da_menu_exit:
    push {r0-r3, r12, lr}
    ldr.w r12, da_menu_exit_handler
    blx r12
    pop {r0-r3, r12, lr}
    push {r4, r5, r7, lr}
    sub sp, #24
    ldr.w pc, da_menu_exit_resume
.align 2
da_menu_exit_handler: .word 0
da_menu_exit_resume: .word 0

.global da_menu_redraw, da_menu_redraw_handler, da_menu_redraw_resume, da_native_menu_redraw
.thumb_func
da_menu_redraw:
    ldr.w r12, da_menu_redraw_handler
    bx r12
.thumb_func
da_native_menu_redraw:
    add.w r3, r0, #0x18400
    ldr.w pc, da_menu_redraw_resume
.align 2
da_menu_redraw_handler: .word 0
da_menu_redraw_resume: .word 0

.global da_product_entry, da_product_entry_handler, da_product_entry_resume
.thumb_func
da_product_entry:
    push {r0-r3, r12, lr}
    ldr.w r12, da_product_entry_handler
    blx r12
    pop {r0-r3, r12, lr}
    push {r3, r4, r7, lr}
    mov r4, r0
    ldr.w pc, da_product_entry_resume
.align 2
da_product_entry_handler: .word 0
da_product_entry_resume: .word 0
.endif
