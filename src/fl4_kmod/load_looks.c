/* Freestanding ARM hot-loader for ZVLOOK01 bundle -> zvc_fl4.ko (FD_LOAD_LOOK 0x7E5C). */
#include <stdint.h>
#include "../zvc_boot/look_bundle.h"

#define SYS_EXIT  1
#define SYS_READ  3
#define SYS_WRITE 4
#define SYS_OPEN  5
#define SYS_CLOSE 6

typedef uint8_t u8;

static inline long sc6(long n, long a, long b, long c, long d, long e, long f) {
    register long r7 __asm__("r7") = n;
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    register long r3 __asm__("r3") = d;
    register long r4 __asm__("r4") = e;
    register long r5 __asm__("r5") = f;
    __asm__ volatile("svc #0" : "+r"(r0) : "r"(r7), "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5) : "memory");
    return r0;
}

static void out_s(const char *s) {
    long n = 0; while (s[n]) n++;
    sc6(SYS_WRITE, 1, (long)s, n, 0, 0, 0);
}

static void out_hex(u32 v) {
    char b[10]; b[0] = '0'; b[1] = 'x';
    for (int i = 0; i < 8; i++) {
        u32 d = (v >> (28 - i * 4)) & 0xFu;
        b[2 + i] = (char)(d < 10 ? ('0' + d) : ('a' + d - 10));
    }
    sc6(SYS_WRITE, 1, (long)b, 10, 0, 0, 0);
}

void _start(void) {
    static u8 bbuf[BUNDLE_MAX + 1u];
    static LvState view;
    long fd = sc6(SYS_OPEN, (long)"/setting/zvc/zve10_looks.bin", 0, 0, 0, 0, 0);
    if (fd < 0) { out_s("open fail\n"); sc6(SYS_EXIT, 1, 0, 0, 0, 0, 0); }
    long tot = 0;
    while (tot < (long)sizeof(bbuf)) {
        long r = sc6(SYS_READ, fd, (long)(bbuf + tot), (long)sizeof(bbuf) - tot, 0, 0, 0);
        if (r == -4) continue;
        if (r < 0) sc6(SYS_EXIT, 1, 0, 0, 0, 0, 0);
        if (r == 0) break;
        tot += r;
    }
    sc6(SYS_CLOSE, fd, 0, 0, 0, 0, 0);

    u32 digest;
    if (zvc_parse_bundle(bbuf, (int)tot, &view, &digest)) {
        out_s("invalid look bundle\n");
        sc6(SYS_EXIT, 3, 0, 0, 0, 0, 0);
    }
    u32 cnt = view.num_slots - 1u;
    if (!sc6(SYS_WRITE, ZVC_FD_CATALOG, digest, ZVC_CATALOG_MATCH, 0, 0, 0))
        sc6(SYS_EXIT, 0, 0, 0, 0, 0, 0);
    if (sc6(SYS_WRITE, ZVC_FD_CATALOG, 0, cnt, 0, 0, 0)) {
        out_s("catalog is sealed or busy; cold boot required\n");
        sc6(SYS_EXIT, 5, 0, 0, 0, 0, 0);
    }
    u32 loaded = 0;
    for (u32 i = 0; i < cnt; i++) {
        ZvcLookSlotPacket24 pkt;
        u32 packet_size = zvc_bundle_packet(bbuf, i, &pkt);
        if (sc6(SYS_WRITE, ZVC_FD_LOAD, (long)&pkt, packet_size, 0, 0, 0))
            break;
        loaded++;
    }
    out_s("loaded="); out_hex(loaded); out_s("\n");
    if (loaded == cnt && !sc6(SYS_WRITE, ZVC_FD_CATALOG, digest, ZVC_CATALOG_COMMIT, 0, 0, 0))
        sc6(SYS_EXIT, 0, 0, 0, 0, 0, 0);
    sc6(SYS_WRITE, ZVC_FD_CATALOG, 0, ZVC_CATALOG_ABORT, 0, 0, 0);
    sc6(SYS_EXIT, 5, 0, 0, 0, 0, 0);
}
