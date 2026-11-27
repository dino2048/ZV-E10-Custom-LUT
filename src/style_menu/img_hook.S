@ Image-resource hook entry.  Linked at 0 and copied to CAVE+0x1000 by the
@ guard, which patches only the data words below.  Everything is PC-relative,
@ so nothing needs relocation when the blob moves.
@
@ Hooked site (libObj + 0x85EDDE) is inside the record lookup tail:
@   r0 = record pointer from 0x85ED2C, r4 = out RecordPtr, r7 = frame pointer
@ On return we must have called either 0x8610B6(out, record, arena) or
@ 0x10C7B0(out) (empty RecordPtr), then continue at 0x85EDF2.
.syntax unified
.thumb
.section .text,"ax"

.global img_entry
.thumb_func
img_entry:
    push {r4, lr}
    mov  r1, r4                  @ out
    mov  r2, r7                  @ frame pointer
    adr  r3, d_state
    ldr  r3, [r3]
    adr  r12, d_img_fn
    ldr  r12, [r12]
    blx  r12                     @ img_hook(rec, out, fp, state)
    pop  {r4, lr}
    adr  r12, d_ret
    ldr  r12, [r12]
    bx   r12                     @ continue at 0x85EDF2

@ ---- data words, patched by the guard ----
.align 2
.global d_bind, d_ctor, d_state, d_ret, d_img_fn
d_bind:   .word 0        @ libObj + 0x8610B6 + 1  (RecordPtr(out, record, arena))
d_ctor:   .word 0        @ libObj + 0x10C7B0 + 1  (empty RecordPtr)
d_state:  .word 0        @ &img_state
d_ret:    .word 0        @ libObj + 0x85EDF2 + 1  (resume)
d_img_fn: .word 0        @ img_hook | 1

@ ---- mutable state: {buf, ready, hits, src} ----
.align 2
.global img_state
img_state: .space 16

.align 2
.ltorg
