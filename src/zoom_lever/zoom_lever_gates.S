/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Byte-gated, dormant-by-default Thumb-2 input trampolines for FW 2.03 libObj.so.
 * Installed into viewUnified2.so native cave (lv_base + ZVL_CAVE_OFFSET) by zvc_boot.elf
 * while im.elf threads are SIGSTOP-frozen.
 *
 * When zvc_zoom_bridge.{on_snd,on_cb,on_create} == 0, every gate branches directly
 * to the corresponding zvl_orig_* thunk (100% stock behavior, zero side effects).
 * All 8 original prologues were captured and verified on real FW 2.03 hardware (Phase 1).
 */
.syntax unified
.thumb
.text

.global zvl_gate_snd
.global zvl_gate_cb_panel, zvl_gate_cb_direct, zvl_gate_cb_convert
.global zvl_gate_cb_direct_nu, zvl_gate_cb_cap, zvl_gate_cb_fmag
.global zvl_gate_create
.global zvl_orig_snd
.global zvl_orig_cb_panel, zvl_orig_cb_direct, zvl_orig_cb_convert
.global zvl_orig_cb_direct_nu, zvl_orig_cb_cap, zvl_orig_cb_fmag
.global zvl_orig_create
.global zvl_bridge_ptr
.global zvl_resume_snd, zvl_resume_panel, zvl_lit_panel
.global zvl_target_direct, zvl_resume_direct
.global zvl_target_convert, zvl_resume_convert
.global zvl_resume_cap, zvl_resume_fmag, zvl_resume_create

/* ---- Gates: check bridge slot; if 0 -> stock orig thunk; else tail-call module ---- */

.balign 4
.thumb_func
zvl_gate_snd:
    ldr     r3, zvl_bridge_ptr
    ldr.w   r12, [r3, #0]           /* bridge->on_snd */
    cmp.w   r12, #0
    beq     1f
    dmb     ish
    mov     r1, r0                  /* arg2: ZvlInfraEvent *ev */
    adr.w   r0, zvl_orig_snd
    adds    r0, #1                  /* arg1: real_fn (Thumb) */
    bx      r12
1:  b.w     zvl_orig_snd

.macro ZVL_CB_GATE gate_sym, orig_sym
.balign 4
.thumb_func
\gate_sym:
    ldr     r3, zvl_bridge_ptr
    ldr.w   r12, [r3, #4]           /* bridge->on_cb */
    cmp.w   r12, #0
    beq     1f
    dmb     ish
    mov     r2, r1                  /* arg3: ZvlInfraEvent *ev */
    mov     r1, r0                  /* arg2: int dev */
    adr.w   r0, \orig_sym
    adds    r0, #1                  /* arg1: real_fn (Thumb) */
    bx      r12
1:  b.w     \orig_sym
.endm

ZVL_CB_GATE zvl_gate_cb_panel,     zvl_orig_cb_panel
ZVL_CB_GATE zvl_gate_cb_direct,    zvl_orig_cb_direct
ZVL_CB_GATE zvl_gate_cb_convert,   zvl_orig_cb_convert
ZVL_CB_GATE zvl_gate_cb_direct_nu, zvl_orig_cb_direct_nu
ZVL_CB_GATE zvl_gate_cb_cap,       zvl_orig_cb_cap
ZVL_CB_GATE zvl_gate_cb_fmag,      zvl_orig_cb_fmag

.balign 4
.thumb_func
zvl_gate_create:
    ldr     r3, zvl_bridge_ptr
    ldr.w   r12, [r3, #8]           /* bridge->on_create */
    cmp.w   r12, #0
    beq     1f
    dmb     ish
    mov     r3, r2                  /* arg4: unsigned char flag */
    mov     r2, r1                  /* arg3: unsigned long ev_id */
    mov     r1, r0                  /* arg2: void *self */
    adr.w   r0, zvl_orig_create
    adds    r0, #1                  /* arg1: real_fn (Thumb) */
    bx      r12
1:  b.w     zvl_orig_create

/* ---- Stock original-prologue thunks (verified against FW 2.03 libObj.so) ---- */

/* INP[0] snd_InfraInputEvent_to_InputServant @ 0x11c62c (8B patch -> resume 0x11c635) */
.balign 4
.thumb_func
zvl_orig_snd:
    push    {r4, r5, r6, r7, lr}
    sub     sp, #12
    add     r7, sp, #0
    mov     r4, r0
    ldr.w   pc, zvl_resume_snd

/* INP[1] InputService::callback_panel @ 0x11fae0 (8B patch -> resume 0x11fae9)
 * 0x11fae6 was ldr r6, [pc, #176] -> *(u32*)(libObj + 0x11fb98); patched into zvl_lit_panel. */
.balign 4
.thumb_func
zvl_orig_cb_panel:
    push.w  {r4-r10, lr}
    mov     r5, r1
    ldr     r6, zvl_lit_panel
    ldr.w   pc, zvl_resume_panel

/* INP[2] InputService::callback_direct @ 0x11fd46 (10B unaligned patch -> resume 0x11fd51)
 * 0x11fd4c was bl libObj+0x11fbbc. */
.balign 4
.thumb_func
zvl_orig_cb_direct:
    push    {r7, lr}
    movs    r2, #0
    add     r7, sp, #0
    ldr     r3, zvl_target_direct
    blx     r3
    ldr.w   pc, zvl_resume_direct

/* INP[3] InputService::callback_convert @ 0x11fe50 (8B patch -> resume 0x11fe59)
 * 0x11fe54 was bl libObj+0x11fd58. */
.balign 4
.thumb_func
zvl_orig_cb_convert:
    push    {r7, lr}
    add     r7, sp, #0
    ldr     r3, zvl_target_convert
    blx     r3
    ldr.w   pc, zvl_resume_convert

/* INP[4] InputService::callback_direct_not_user_operation_and_not_reload_mss @ 0x11fcf4 (10B patch)
 * Entire stock body: push {r7,lr}; movs r2,#0; add r7,sp,#0; pop {r7,lr}; b.w libObj+0x11fbbc. */
.balign 4
.thumb_func
zvl_orig_cb_direct_nu:
    movs    r2, #0
    ldr.w   pc, zvl_target_direct

/* INP[5] InputService::callback_convert_cap @ 0x11f32c (8B patch -> resume 0x11f335) */
.balign 4
.thumb_func
zvl_orig_cb_cap:
    push.w  {r4-r10, lr}
    mov     r6, r1
    add     r7, sp, #0
    ldr.w   pc, zvl_resume_cap

/* INP[6] InputService::callback_convert_focus_mag @ 0x11e650 (8B patch -> resume 0x11e659) */
.balign 4
.thumb_func
zvl_orig_cb_fmag:
    push.w  {r4-r8, lr}
    mov     r0, r1
    add     r7, sp, #0
    ldr.w   pc, zvl_resume_fmag

/* INP[7] InputService::createEvent @ 0x11c89a (10B unaligned patch -> resume 0x11c8a5) */
.balign 4
.thumb_func
zvl_orig_create:
    push    {r3, r4, r5, r6, r7, lr}
    movs    r0, #16
    add     r7, sp, #0
    mov     r6, r1
    mov     r5, r2
    ldr.w   pc, zvl_resume_create

/* ---- Literal pool (patched by zvc_boot.elf before unfreezing im.elf) ---- */
.balign 4
zvl_bridge_ptr:     .word 0
zvl_resume_snd:     .word 0
zvl_resume_panel:   .word 0
zvl_lit_panel:      .word 0
zvl_target_direct:  .word 0
zvl_resume_direct:  .word 0
zvl_target_convert: .word 0
zvl_resume_convert: .word 0
zvl_resume_cap:     .word 0
zvl_resume_fmag:    .word 0
zvl_resume_create:  .word 0
