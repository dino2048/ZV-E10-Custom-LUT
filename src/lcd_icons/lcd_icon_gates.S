/* SPDX-License-Identifier: GPL-3.0-or-later */
.syntax unified
.thumb
.text

.global zvi_gate_resolver, zvi_gate_normal, zvi_gate_normal_grid, zvi_gate_lookup, zvi_gate_size
.global zvi_orig_resolver, zvi_orig_lookup
.global zvi_bridge_ptr, zvi_resume_resolver, zvi_resume_lookup, zvi_native_size

.balign 4
.thumb_func
zvi_gate_resolver:
    ldr r3, zvi_bridge_ptr
    ldr r2, [r3]
    cbz r2, 1f
    dmb ish
    ldr.w r12, [r3, #4]
    adr.w r3, zvi_orig_resolver
    orr r3, r3, #1
    bx r12
1:  b.w zvi_orig_resolver

/* Replaces BLX r3 and LDRH r2,[r6,#44] in the stock normal-row bind.
 * r3 is the original virtual target, including its Thumb bit. */
.balign 4
.thumb_func
zvi_gate_normal:
    push {r4, lr}
    ldr r4, zvi_bridge_ptr
    ldr r2, [r4]
    cbz r2, 1f
    dmb ish
    ldr r4, [r4, #4]
    blx r4
    b 2f
1:  blx r3
2:  ldrh r2, [r6, #44]
    pop {r4, pc}

/* Full grid binding uses the same resolver and then restores r1 from r9. */
.balign 4
.thumb_func
zvi_gate_normal_grid:
    push {r4, lr}
    ldr r4, zvi_bridge_ptr
    ldr r2, [r4]
    cbz r2, 1f
    dmb ish
    ldr r4, [r4, #4]
    blx r4
    b 2f
1:  blx r3
2:  mov r1, r9
    pop {r4, pc}

.balign 4
.thumb_func
zvi_gate_lookup:
    push {r4, lr}
    ldr r4, zvi_bridge_ptr
    ldr.w r12, [r4]
    cmp.w r12, #0
    beq 1f
    dmb ish
    ldr r4, [r4, #8]
    blx r4
    pop {r4, pc}
1:  pop.w {r4, lr}
    b.w zvi_orig_lookup

.balign 4
.thumb_func
zvi_gate_size:
    ldr r3, zvi_bridge_ptr
    ldr.w r12, [r3]
    cmp.w r12, #0
    beq 1f
    dmb ish
    ldr r3, [r3, #12]
    bx r3
1:  ldr.w pc, zvi_native_size

.balign 4
.thumb_func
zvi_orig_resolver:
    push.w {r4-r8, lr}
    sub sp, #8
    add.w r6, r0, #0x1040
    add r7, sp, #0
    ldr.w pc, zvi_resume_resolver

.balign 4
.thumb_func
zvi_orig_lookup:
    cmp.w r2, #-1
    push {r4, r5, r7, lr}
    sub sp, #8
    ldr.w pc, zvi_resume_lookup

.balign 4
zvi_bridge_ptr:      .word 0
zvi_resume_resolver: .word 0
zvi_resume_lookup:   .word 0
zvi_native_size:     .word 0
