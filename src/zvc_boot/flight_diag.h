#pragma once
#include <stdint.h>

#ifdef ZVC_FLIGHT_DIAG

static inline long zvc_fd_sc6(long n, long a, long b, long c, long d, long e, long f)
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

static inline void zvc_fd_hex(char *out, uint32_t v)
{
    for (int i = 7; i >= 0; --i) {
        unsigned d = v & 0xfu;
        out[i] = (char)(d < 10u ? ('0' + d) : ('a' + d - 10u));
        v >>= 4;
    }
}

static inline void zvc_flight_write(const char *path, const char *tag, uint32_t a, uint32_t b, uint32_t c, uint32_t d, int do_sync)
{
    uint32_t ts[2] = {0, 0};
    zvc_fd_sc6(263, 1, (long)ts, 0, 0, 0, 0); /* clock_gettime(CLOCK_MONOTONIC) */
    char buf[72];
    unsigned n = 0;
    zvc_fd_hex(buf + n, ts[0]); n += 8;
    buf[n++] = '.';
    zvc_fd_hex(buf + n, ts[1] >> 12); n += 8;
    buf[n++] = ' ';
    for (unsigned i = 0; tag[i] && i < 8; ++i) buf[n++] = tag[i];
    const uint32_t vals[4] = {a, b, c, d};
    for (unsigned i = 0; i < 4; ++i) {
        buf[n++] = ' ';
        zvc_fd_hex(buf + n, vals[i]);
        n += 8;
    }
    buf[n++] = '\n';
    long fd = zvc_fd_sc6(5, (long)path, 1 | 0x40 | 0x400, 0600, 0, 0, 0); /* O_WRONLY|O_CREAT|O_APPEND */
    if (fd >= 0) {
        if (zvc_fd_sc6(19, fd, 0, 2, 0, 0, 0) >= 65536) /* lseek(SEEK_END) >= 64 KiB */
            zvc_fd_sc6(93, fd, 0, 0, 0, 0, 0); /* ftruncate(0) */
        zvc_fd_sc6(4, fd, (long)buf, n, 0, 0, 0);
        if (do_sync)
            zvc_fd_sc6(118, fd, 0, 0, 0, 0, 0); /* fsync */
        zvc_fd_sc6(6, fd, 0, 0, 0, 0, 0);
    }
}

#define ZVC_FLIGHT(tag, a, b, c, d) \
    zvc_flight_write("/setting/zvc/flight.log", (tag), (uint32_t)(a), (uint32_t)(b), (uint32_t)(c), (uint32_t)(d), 0)

static inline int zvc_fd_contains(const char *s, unsigned n, const char *needle)
{
    for (unsigned i = 0; i < n; ++i) {
        unsigned j = 0;
        while (needle[j] && (i + j) < n && s[i + j] == needle[j])
            ++j;
        if (!needle[j])
            return 1;
    }
    return 0;
}

static inline void zvc_dump_kmsg(void)
{
    static char kbuf[4096];
    long n = zvc_fd_sc6(103, 3, (long)kbuf, sizeof(kbuf), 0, 0, 0); /* syslog(SYSLOG_ACTION_READ_ALL) */
    if (n <= 0)
        return;
    long fd = zvc_fd_sc6(5, (long)"/setting/zvc/kmsg.log", 1 | 0x40 | 0x200, 0600, 0, 0, 0); /* O_WRONLY|O_CREAT|O_TRUNC */
    if (fd >= 0) {
        zvc_fd_sc6(4, fd, (long)kbuf, n, 0, 0, 0);
        zvc_fd_sc6(118, fd, 0, 0, 0, 0, 0);
        zvc_fd_sc6(6, fd, 0, 0, 0, 0, 0);
    }
}

static inline void zvc_dump_maps(const char *out_path)
{
    long in_fd = zvc_fd_sc6(5, (long)"/proc/self/maps", 0, 0, 0, 0, 0);
    if (in_fd < 0)
        return;
    long out_fd = zvc_fd_sc6(5, (long)out_path, 1 | 0x40 | 0x400, 0600, 0, 0, 0);
    if (out_fd < 0) {
        zvc_fd_sc6(6, in_fd, 0, 0, 0, 0, 0);
        return;
    }
    char rbuf[512], line[192];
    unsigned llen = 0;
    for (;;) {
        long nr = zvc_fd_sc6(3, in_fd, (long)rbuf, sizeof(rbuf), 0, 0, 0);
        if (nr <= 0)
            break;
        for (long i = 0; i < nr; ++i) {
            char ch = rbuf[i];
            if (ch == '\n' || llen + 1 >= sizeof(line)) {
                line[llen++] = '\n';
                if (zvc_fd_contains(line, llen, "r-xp") &&
                    (zvc_fd_contains(line, llen, "zvc") ||
                     zvc_fd_contains(line, llen, "zvm") ||
                     zvc_fd_contains(line, llen, "viewUnified2") ||
                     zvc_fd_contains(line, llen, "libObj") ||
                     zvc_fd_contains(line, llen, "CautionConfig"))) {
                    zvc_fd_sc6(4, out_fd, (long)line, llen, 0, 0, 0);
                }
                llen = 0;
            } else {
                line[llen++] = ch;
            }
        }
    }
    zvc_fd_sc6(118, out_fd, 0, 0, 0, 0, 0);
    zvc_fd_sc6(6, out_fd, 0, 0, 0, 0, 0);
    zvc_fd_sc6(6, in_fd, 0, 0, 0, 0, 0);
}

/* Minimal ARM Linux ucontext_t register offsets (mcontext at +0x14, arm_r0 at +0x20,
 * arm_sp at +0x54, arm_lr at +0x58, arm_pc at +0x5c, fault_address at +0x64). */
static void zvc_crash_handler(int sig, void *si, void *uctx)
{
    uint32_t pc = 0, lr = 0, sp = 0, fault = 0;
    if (uctx) {
        const uint32_t *u = (const uint32_t *)uctx;
        sp = u[0x54 / 4];
        lr = u[0x58 / 4];
        pc = u[0x5c / 4];
        fault = u[0x64 / 4];
    }
    (void)si;
    if (sig == 15) {
        zvc_flight_write("/setting/zvc/flight.log", "TERM", (uint32_t)sig, pc, lr, 0, 1);
    } else {
        zvc_flight_write("/setting/zvc/crash.log", "CRASH", (uint32_t)sig, pc, lr, fault, 1);
        zvc_flight_write("/setting/zvc/crash.log", "SP", sp, (uint32_t)(uintptr_t)&zvc_crash_handler, 0, 0, 1);
        zvc_dump_maps("/setting/zvc/crash.log");
    }
    zvc_dump_kmsg();
    /* Restore SIG_DFL and re-raise */
    uint32_t act[5];
    act[0] = 0; act[1] = 0; act[2] = 0; act[3] = 0; act[4] = 0;
    zvc_fd_sc6(174, sig, (long)act, 0, 8, 0, 0);
    zvc_fd_sc6(37, zvc_fd_sc6(20, 0, 0, 0, 0, 0, 0), sig, 0, 0, 0, 0); /* kill(getpid(), sig) */
}

static inline void zvc_install_crash_handler(void)
{
    uint32_t act[5];
    act[0] = (uint32_t)(uintptr_t)&zvc_crash_handler;
    act[1] = 0x00000004u | 0x80000000u; /* SA_SIGINFO | SA_RESETHAND */
    act[2] = 0;
    act[3] = 0;
    act[4] = 0;
    const int sigs[5] = {11, 7, 4, 6, 15}; /* SIGSEGV, SIGBUS, SIGILL, SIGABRT, SIGTERM */
    for (unsigned i = 0; i < 5; ++i)
        zvc_fd_sc6(174, sigs[i], (long)act, 0, 8, 0, 0);
    zvc_dump_kmsg();
}
#else
#define ZVC_FLIGHT(tag, a, b, c, d) ((void)0)
#define zvc_install_crash_handler() ((void)0)
#endif
