/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdint.h>

/* Shared by the icon module and the deferred cursor path. Never use a
 * native bind to probe whether the asynchronous view has finished layout. */
static long zvi_syscall6(long n, long a, long b, long c, long d, long e, long f)
{
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    register long r3 __asm__("r3") = d;
    register long r4 __asm__("r4") = e;
    register long r5 __asm__("r5") = f;
    register long r7 __asm__("r7") = n;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7) : "memory");
    return r0;
}

static uintptr_t zvi_find_belt(uint32_t view_base, uint32_t view)
{
    uint32_t belt, vptr, slots[2];
    const long fd = zvi_syscall6(5, (long)"/proc/self/mem", 0, 0, 0, 0, 0);
    if (fd < 0)
        return 0;

    uintptr_t base = 0;
    long bytes = zvi_syscall6(180, fd, (long)&belt, sizeof(belt), 0, view + 0x160u, 0);
    if (bytes != sizeof(belt) || !belt || (belt & 3u) || belt > UINT32_MAX - 0x410u)
        goto close;
    bytes = zvi_syscall6(180, fd, (long)&vptr, sizeof(vptr), 0, belt + 0x410u, 0);
    if (bytes != sizeof(vptr) || vptr != view_base + 0xC16E38u)
        goto close;
    bytes = zvi_syscall6(180, fd, (long)slots, sizeof(slots), 0, vptr + 0x1b4u, 0);
    if (bytes != sizeof(slots))
        goto close;
    if (slots[0] == view_base + 0x8B7239u && slots[1] == view_base + 0x8B7C29u)
        base = belt + 0x410u;

close:
    zvi_syscall6(6, fd, 0, 0, 0, 0, 0);
    return base;
}
