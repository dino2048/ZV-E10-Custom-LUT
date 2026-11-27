.syntax unified
.thumb
.global _start
.thumb_func
_start:
    ldr r0, [sp]
    add r1, sp, #4
    bl main
    mov r7, #1
    svc #0
