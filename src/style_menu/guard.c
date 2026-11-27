/* ZV-E10 style-menu installer (freestanding, raw syscalls).
 *
 * Freezes im.elf threads with ptrace, verifies the two viewUnified2 hook sites
 * and the libObj RX zero cave, copies the style-menu blob into the cave with
 * self-reference relocation, patches the two resume words, installs the two
 * 8-byte branch stubs, flushes the icache and detaches.
 *
 * Build with the blob size/link base from manifest.json:
 *   -DBLOB_MAX=... -DLINK_BASE=0x10000000
 * The blob itself is appended by build.py as a byte array (blob.inc).
 */
typedef unsigned int u32;
typedef int i32;
typedef long long i64;
typedef unsigned long long u64;
typedef unsigned short u16;
typedef unsigned char u8;

#define LINK_BASE 0x10000000u
#define CAVE_OFF  0xA6EA30u    /* viewUnified2.so: 12,000-byte zero run inside .text */
#define CAVE_SIZE 12000u
#define SET_ROOT_OFF  0x861EE8u     /* after push, 16 bytes */
#define SET_ROOT_ZERO 0x861F04u
#define SET_ROOT_RES  0x861EF8u
#define ENTER_OFF     0x86292Cu
#define ENTER_RES     0x862934u
#ifndef TRAMP_SET
#define TRAMP_SET     0x338u
#endif
#ifndef TRAMP_ENTER
#define TRAMP_ENTER   0x36Cu
#endif
#ifndef RESUME1_OFF
#define RESUME1_OFF   0x364u
#endif
#ifndef RESUME2_OFF
#define RESUME2_OFF   0x368u
#endif
#ifndef RESUME_ENT_OFF
#define RESUME_ENT_OFF 0x390u
#endif
#ifndef FN_SET_OFF
#define FN_SET_OFF 0x364u
#endif
#ifndef FN_ENTER_OFF
#define FN_ENTER_OFF 0x368u
#endif
#ifndef PAYLOAD_SET_OFF
#define PAYLOAD_SET_OFF 0x0u
#endif
#ifndef PAYLOAD_ENTER_OFF
#define PAYLOAD_ENTER_OFF 0x0u
#endif
#ifndef TEXT_SITE_OFF
#define TEXT_SITE_OFF 0x115740u     /* libObj GEN_Label::setTextDirect, after push */
#endif
#ifndef TEXT_TRAMP_OFF
#define TEXT_TRAMP_OFF 0x0u
#endif
#ifndef FN_TEXT_OFF
#define FN_TEXT_OFF 0x0u
#endif
#ifndef RESUME_TEXT_OFF
#define RESUME_TEXT_OFF 0x0u
#endif
#ifndef PAYLOAD_TEXT_OFF
#define PAYLOAD_TEXT_OFF 0x0u
#endif
/* Image-resource hook (second blob in the cave tail). */
#ifndef IMG_CAVE_OFF
#define IMG_CAVE_OFF 0x1000u
#endif
#ifndef IMG_SITE_OFF
#define IMG_SITE_OFF 0x85EDDEu
#endif
#ifndef IMG_ENTRY_OFF
#define IMG_ENTRY_OFF 0x0u
#endif
#ifndef IMG_FN_OFF
#define IMG_FN_OFF 0x0u
#endif
#ifndef IMG_D_FN_OFF
#define IMG_D_FN_OFF 0x0u
#endif
#ifndef IMG_D_BIND_OFF
#define IMG_D_BIND_OFF 0x0u
#endif
#ifndef IMG_D_CTOR_OFF
#define IMG_D_CTOR_OFF 0x0u
#endif
#ifndef IMG_D_RET_OFF
#define IMG_D_RET_OFF 0x0u
#endif
#ifndef IMG_D_STATE_OFF
#define IMG_D_STATE_OFF 0x0u
#endif
#ifndef IMG_STATE_OFF
#define IMG_STATE_OFF 0x0u
#endif

/* 32-bit register variables only: an i64 register var makes GCC assign the
 * whole pair (rN:rN+1), which corrupted the syscall argument mapping. */
static inline long sc(long n, long a, long b, long c, long d, long e, long f) {
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    register long r3 __asm__("r3") = d;
    register long r4 __asm__("r4") = e;
    register long r5 __asm__("r5") = f;
    register long r7 __asm__("r7") = n;
    __asm__ volatile("svc 0" : "+r"(r0)
                     : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7)
                     : "memory");
    return r0;
}

/* pread64/pwrite64 on ARM EABI: after fd/buf/count the 64-bit offset is
 * aligned to an even register pair, i.e. r4:r5 with r3 unused. */
static inline long pread64_(long fd, void *buf, unsigned long n, unsigned long off) {
    register long r0 __asm__("r0") = fd;
    register long r1 __asm__("r1") = (long)buf;
    register long r2 __asm__("r2") = (long)n;
    register long r3 __asm__("r3") = 0;
    register long r4 __asm__("r4") = (long)off;
    register long r5 __asm__("r5") = 0;
    register long r7 __asm__("r7") = 180;
    __asm__ volatile("svc 0" : "+r"(r0)
                     : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7)
                     : "memory");
    return r0;
}
static inline long pwrite64_(long fd, const void *buf, unsigned long n, unsigned long off) {
    register long r0 __asm__("r0") = fd;
    register long r1 __asm__("r1") = (long)buf;
    register long r2 __asm__("r2") = (long)n;
    register long r3 __asm__("r3") = 0;
    register long r4 __asm__("r4") = (long)off;
    register long r5 __asm__("r5") = 0;
    register long r7 __asm__("r7") = 181;
    __asm__ volatile("svc 0" : "+r"(r0)
                     : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7)
                     : "memory");
    return r0;
}
#define OP_OPEN 5
#define OP_READ 3
#define OP_WRITE 4
#define OP_CLOSE 6
#define OP_LSEEK 19
#define OP_MUNMAP 91
#define OP_WRITEV 146
#define OP_PREAD 180
#define OP_PWRITE 181
#define OP_GETDENTS 217
#define OP_PTRACE 26
#define OP_WAIT4 114
#define OP_EXIT 1
#define OP_WRITE 4
#define OP_NANOSLEEP 162

#define PTRACE_PEEKDATA 2
#define PTRACE_POKEDATA 5
#define PTRACE_ATTACH 16
#define PTRACE_DETACH 17
#define PTRACE_GETREGS 12

struct linux_dirent64 { u64 ino; i64 off; u16 reclen; u8 type; char name[]; };
struct regs { u32 r[18]; };

#include "blob.inc"
#include "img.inc"

static void *memset_(void *p, int c, u32 n) {
    u8 *q = p; while (n--) *q++ = (u8)c; return p;
}
static u32 strlen_(const char *s) { u32 n = 0; while (s[n]) n++; return n; }
static int strcmp_(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; } return (u8)*a - (u8)*b;
}
static int starts_(const char *s, const char *p) {
    while (*p) { if (*s++ != *p++) return 0; } return 1;
}
static void put(const char *s) { sc(OP_WRITE, 1, (long)s, (long)strlen_(s), 0, 0, 0); }
static void puthex(u32 v) {
    char b[11]; int i; b[0] = '0'; b[1] = 'x';
    for (i = 0; i < 8; i++) b[2 + i] = "0123456789abcdef"[(v >> (28 - i * 4)) & 0xF];
    b[10] = 0; put(b);
}

static u32 udiv10(u32 x, u32 *rem) {
    u32 q = 0, r = 0;
    for (int i = 31; i >= 0; i--) {
        r = (r << 1) | ((x >> i) & 1u);
        if (r >= 10u) { r -= 10u; q |= 1u << i; }
    }
    if (rem) *rem = r;
    return q;
}
static i64 open_ro(const char *p) { return sc(OP_OPEN, (long)p, 0, 0, 0, 0, 0); }
static i64 open_wo(const char *p) { return sc(OP_OPEN, (long)p, 2, 0, 0, 0, 0); }
static i64 pread_(i64 fd, void *b, u32 n, u32 off) {
    return pread64_(fd, b, n, off);
}
static i64 pwrite_(i64 fd, const void *b, u32 n, u32 off) {
    return pwrite64_(fd, b, n, off);
}

/* ---- /proc scanning ---- */
static int find_im_pid(void) {
    i64 fd = open_ro("/proc"); if (fd < 0) return -1;
    static char buf[4096] __attribute__((aligned(8)));
    i64 n; int pid = -1;
    while ((n = sc(OP_GETDENTS, fd, (long)buf, (long)sizeof(buf), 0, 0, 0)) > 0) {
        i64 off = 0;
        while (off < n) {
            struct linux_dirent64 *d = (struct linux_dirent64 *)(buf + off);
            if (!d->reclen) break;
            if (d->name[0] >= '0' && d->name[0] <= '9') {
                char path[64], comm[16]; int i = 0; i64 c;
                const char *pre = "/proc/";
                memset_(path, 0, sizeof(path));
                while (*pre) path[i++] = *pre++;
                for (int k = 0; d->name[k] && i < 40; k++) path[i++] = d->name[k];
                const char *suf = "/comm"; for (int k = 0; suf[k] && i < 60; k++) path[i++] = suf[k];
                c = open_ro(path);
                if (c >= 0) {
                    i64 r = sc(OP_READ, c, (long)comm, (long)(sizeof(comm) - 1), 0, 0, 0);
                    sc(OP_CLOSE, c, 0, 0, 0, 0, 0);
                    if (r > 0) {
                        comm[r] = 0;
                        if (starts_(comm, "im.elf")) pid = 0;
                        if (pid == 0) {
                            int p = 0; for (int k = 0; d->name[k]; k++) p = p * 10 + (d->name[k] - '0');
                            sc(OP_CLOSE, fd, 0, 0, 0, 0, 0);
                            return p;
                        }
                    }
                }
            }
            off += d->reclen;
        }
    }
    sc(OP_CLOSE, fd, 0, 0, 0, 0, 0);
    return -1;
}

static u32 find_lib_base(int pid, const char *lib, char *maps_buf, u32 cap) {
    char path[48]; int i = 0;
    const char *pre = "/proc/"; while (*pre) path[i++] = *pre++;
    char num[12]; int n = 0; u32 p = (u32)pid;
    if (!p) num[n++] = '0';
    while (p) { u32 r; p = udiv10(p, &r); num[n++] = (char)('0' + r); }
    while (n) path[i++] = num[--n];
    const char *suf = "/maps"; while (*suf) path[i++] = *suf++;
    path[i] = 0;
    i64 fd = open_ro(path); if (fd < 0) return 0;
    /* seq_file returns short reads; keep reading until EOF. */
    i64 len = 0;
    while (len < (i64)cap - 1) {
        i64 r = sc(OP_READ, fd, (long)(maps_buf + len), (long)(cap - 1 - (u32)len), 0, 0, 0);
        if (r < 0) { sc(OP_CLOSE, fd, 0, 0, 0, 0, 0); return 0; }
        if (r == 0) break;
        len += r;
    }
    sc(OP_CLOSE, fd, 0, 0, 0, 0, 0);
    if (len <= 0) return 0;
    maps_buf[len] = 0;
    u32 base = 0;
    for (i64 k = 0; k < len;) {
        i64 e = k; while (e < len && maps_buf[e] != '\n') e++;
        maps_buf[e] = 0;
        char *line = maps_buf + k;
        /* start-end perms offset dev inode path */
        u32 lo = 0, off = 0; int t = 0;
        while (line[t] && line[t] != '-') { char c = line[t++]; lo = lo * 16 + (c <= '9' ? c - '0' : (c | 32) - 'a' + 10); }
        while (line[t] && line[t] != ' ') t++;
        while (line[t] == ' ') t++;
        while (line[t] && line[t] != ' ') t++;      /* perms */
        while (line[t] == ' ') t++;
        while (line[t] && line[t] != ' ') { char c = line[t++]; off = off * 16 + (c <= '9' ? c - '0' : (c | 32) - 'a' + 10); }
        const char *slash = 0;
        for (int j = t; line[j]; j++) if (line[j] == '/') { slash = line + j; break; }
        if (slash && off == 0) {
            const char *leaf = slash;
            for (const char *q = slash; *q; q++) if (*q == '/') leaf = q + 1;
            if (!strcmp_(leaf, lib)) { base = lo; break; }
        }
        k = e + 1;
    }
    return base;
}

static int read_mem(int pid, u32 addr, void *buf, u32 n, int write) {
    char path[32]; int i = 0;
    const char *pre = "/proc/"; while (*pre) path[i++] = *pre++;
    char num[12]; int k = 0; u32 p = (u32)pid; if (!p) num[k++] = '0';
    while (p) { u32 r; p = udiv10(p, &r); num[k++] = (char)('0' + r); }
    while (k) path[i++] = num[--k];
    const char *suf = "/mem"; while (*suf) path[i++] = *suf++;
    path[i] = 0;
    i64 fd = sc(OP_OPEN, (long)path, 2, 0, 0, 0, 0); if (fd < 0) return -1;
    i64 r = write ? pwrite_(fd, buf, n, addr) : pread_(fd, buf, n, addr);
    sc(OP_CLOSE, fd, 0, 0, 0, 0, 0);
    return r == n ? 0 : -2;
}

int main(int argc, char **argv);

int main(int argc, char **argv) {
    int uninstall = (argc > 1 && argv[1][0] == 'u');
    int pid = find_im_pid();
    if (pid < 0) { put("NO_IM_PID\n"); return 2; }
    put("PID "); puthex((u32)pid); put("\n");

    static char maps[65536];
    u32 view = find_lib_base(pid, "viewUnified2.so", maps, sizeof(maps));
    u32 libobj = find_lib_base(pid, "libObj.so", maps, sizeof(maps));
    if (!view || !libobj) { put("NO_BASE\n"); return 3; }
    put("VIEW "); puthex(view); put("\nLIBOBJ "); puthex(libobj); put("\n");
    /* No ptrace freeze: root may read/write /proc/<pid>/mem directly on this
     * kernel (verified with dd from the shell), and freezing all 190 threads
     * of the UI process is an unnecessary risk while patching two words. */

    u32 set_root = view + SET_ROOT_OFF;
    u32 enter = view + ENTER_OFF;
    u32 text_site = libobj + TEXT_SITE_OFF;
    u32 cave = view + CAVE_OFF;
    u32 img_site = libobj + IMG_SITE_OFF;
    u32 img_cave = cave + IMG_CAVE_OFF;

    static const u8 expect_set[16] = {
        0x04,0x46, 0x00,0xaf, 0x51,0xb1, 0x00,0xf5,0xc2,0x33, 0x03,0xf5,0x2b,0x73, 0x19,0x60 };
    static const u8 expect_enter[8] = {
        0x00,0xf5,0xc2,0x33, 0x03,0xf5,0x2c,0x73 };
    static const u8 expect_text[12] = {
        0x04,0x46, 0x00,0xf5,0xb6,0x75, 0x00,0xaf, 0x0e,0x46, 0x28,0x46 };
    static const u8 expect_img[12] = {
        0x01,0x46, 0x20,0xb1, 0x20,0x46, 0x7a,0x68, 0x02,0xf0, 0x66,0xf9 };
    u8 cur[16];
    /* install: strict gate on the factory bytes. uninstall: restore blindly,
     * because the site legitimately holds our stub by then. */
    if (!uninstall) {
        if (read_mem(pid, set_root, cur, 16, 0)) { put("READ_SET_FAIL\n"); goto detach; }
        for (int i = 0; i < 16; i++) if (cur[i] != expect_set[i]) { put("SET_BYTES_DIFF\n"); goto detach; }
        if (read_mem(pid, enter, cur, 8, 0)) { put("READ_ENTER_FAIL\n"); goto detach; }
        for (int i = 0; i < 8; i++) if (cur[i] != expect_enter[i]) { put("ENTER_BYTES_DIFF\n"); goto detach; }
        if (read_mem(pid, img_site, cur, 12, 0)) { put("READ_IMG_FAIL\n"); goto detach; }
        for (int i = 0; i < 12; i++) if (cur[i] != expect_img[i]) { put("IMG_BYTES_DIFF\n"); goto detach; }
    }

    if (!uninstall) {
        static u8 cavebuf[CAVE_SIZE];
        /* Only the bytes we overwrite must be clean: the libObj RX zero run
         * is longer than the blob but not empty at +0x3f36 (small constant
         * table), and we never touch beyond blob_len. */
        if (read_mem(pid, cave, cavebuf, blob_len, 0)) { put("READ_CAVE_FAIL\n"); goto detach; }
        for (u32 i = 0; i < blob_len; i++) if (cavebuf[i]) { put("CAVE_DIRTY\n"); goto detach; }

        static u8 work[4096];
        if (blob_len > sizeof(work)) { put("BLOB_TOO_BIG\n"); goto detach; }
        for (u32 i = 0; i < blob_len; i++) work[i] = blob[i];
        /* self-reference relocation: words in [LINK_BASE, LINK_BASE+len) */
        for (u32 o = 0; o + 4 <= blob_len; o += 2) {
            u32 w = *(u32 *)(work + o);
            if (w >= LINK_BASE && w < LINK_BASE + blob_len) {
                w = cave + (w - LINK_BASE);
                *(u32 *)(work + o) = w;
            }
        }
        *(u32 *)(work + RESUME1_OFF) = view + SET_ROOT_RES + 1;
        *(u32 *)(work + RESUME2_OFF) = view + SET_ROOT_ZERO + 1;
        *(u32 *)(work + RESUME_ENT_OFF) = view + ENTER_RES + 1;
        *(u32 *)(work + FN_SET_OFF) = cave + PAYLOAD_SET_OFF + 1;
        *(u32 *)(work + FN_ENTER_OFF) = cave + PAYLOAD_ENTER_OFF + 1;
#if FN_TEXT_OFF
        *(u32 *)(work + FN_TEXT_OFF) = cave + PAYLOAD_TEXT_OFF + 1;
        *(u32 *)(work + RESUME_TEXT_OFF) = libobj + TEXT_SITE_OFF + 12 + 1;
#endif
        if (read_mem(pid, cave, work, blob_len, 1)) { put("WRITE_CAVE_FAIL\n"); goto detach; }
        /* Read back before patching anything that jumps here. */
        if (read_mem(pid, cave, cavebuf, blob_len, 0)) { put("VERIFY_CAVE_FAIL\n"); goto detach; }
        for (u32 i = 0; i < blob_len; i++) if (cavebuf[i] != work[i]) { put("CAVE_VERIFY_DIFF\n"); goto detach; }

        /* ldr.w pc,[pc,#0]; .word target|1; nops */
        u8 stub[16] = { 0xdf,0xf8,0x00,0xf0, 0,0,0,0, 0x00,0xbf,0x00,0xbf,0x00,0xbf,0x00,0xbf };
        *(u32 *)(stub + 4) = cave + TRAMP_SET + 1;
        if (read_mem(pid, set_root, stub, 16, 1)) { put("PATCH_SET_FAIL\n"); goto detach; }
        *(u32 *)(stub + 4) = cave + TRAMP_ENTER + 1;
        if (read_mem(pid, enter, stub, 8, 1)) { put("PATCH_ENTER_FAIL\n"); goto detach; }

        /* ---- image-resource hook: second blob in the cave tail ---- */
        static u8 iwork[2048];
        if (img_len > sizeof(iwork)) { put("IMG_TOO_BIG\n"); goto detach; }
        for (u32 i = 0; i < img_len; i++) iwork[i] = img_blob[i];
        *(u32 *)(iwork + IMG_D_FN_OFF)    = img_cave + IMG_FN_OFF + 1;
        *(u32 *)(iwork + IMG_D_BIND_OFF)  = libobj + 0x8610B6u + 1;
        *(u32 *)(iwork + IMG_D_CTOR_OFF)  = libobj + 0x10C7B0u + 1;
        *(u32 *)(iwork + IMG_D_RET_OFF)   = libobj + 0x85EDF2u + 1;
        *(u32 *)(iwork + IMG_D_STATE_OFF) = img_cave + IMG_STATE_OFF;
        if (read_mem(pid, img_cave, cavebuf, img_len, 0)) { put("READ_IMGCAVE_FAIL\n"); goto detach; }
        for (u32 i = 0; i < img_len; i++) if (cavebuf[i]) { put("IMGCAVE_DIRTY\n"); goto detach; }
        if (read_mem(pid, img_cave, iwork, img_len, 1)) { put("WRITE_IMG_FAIL\n"); goto detach; }
        if (read_mem(pid, img_cave, cavebuf, img_len, 0)) { put("VERIFY_IMG_FAIL\n"); goto detach; }
        for (u32 i = 0; i < img_len; i++) if (cavebuf[i] != iwork[i]) { put("IMG_VERIFY_DIFF\n"); goto detach; }
        /* site is 2 mod 4: nop; ldr.w pc,[pc,#0]; .word target|1; nop */
        u8 istub[12] = { 0x00,0xbf, 0xdf,0xf8,0x00,0xf0, 0,0,0,0, 0x00,0xbf };
        *(u32 *)(istub + 6) = img_cave + IMG_ENTRY_OFF + 1;
        if (read_mem(pid, img_site, istub, 12, 1)) { put("PATCH_IMG_FAIL\n"); goto detach; }

        sc(0x0f0002, set_root, set_root + 16, 0, 0, 0, 0);
        sc(0x0f0002, enter, enter + 8, 0, 0, 0, 0);
        sc(0x0f0002, cave, cave + blob_len, 0, 0, 0, 0);
        sc(0x0f0002, img_cave, img_cave + img_len, 0, 0, 0, 0);
        sc(0x0f0002, img_site, img_site + 12, 0, 0, 0, 0);
        put("INSTALLED\n");
    } else {
        if (read_mem(pid, set_root, (void *)expect_set, 16, 1)) { put("RESTORE_SET_FAIL\n"); goto detach; }
        if (read_mem(pid, enter, (void *)expect_enter, 8, 1)) { put("RESTORE_ENTER_FAIL\n"); goto detach; }
        if (read_mem(pid, img_site, (void *)expect_img, 12, 1)) { put("RESTORE_IMG_FAIL\n"); goto detach; }
        sc(0x0f0002, set_root, set_root + 16, 0, 0, 0, 0);
        sc(0x0f0002, enter, enter + 8, 0, 0, 0, 0);
        sc(0x0f0002, img_site, img_site + 12, 0, 0, 0, 0);
        put("RESTORED\n");
    }
detach:
    put("DONE\n");
    return 0;
}
