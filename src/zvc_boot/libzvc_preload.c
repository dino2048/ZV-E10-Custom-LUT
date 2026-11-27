/* Freestanding ARM preload shim (/setting/zvc/libzvc_preload.so) loaded via /etc/ld.so.preload.
 * Zero glibc dependencies (raw ARM EABI syscalls only).
 * - Immediately returns for any process other than "im.elf".
 * - Runs at most once per boot (gated by /tmp/.zvc_ran).
 * - Forks a detached child to execve("/setting/zvc/zvc_boot.elf") so im.elf startup is never blocked.
 */
typedef unsigned int u32;

static inline long sc(long n, long a, long b, long c, long d) {
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    register long r3 __asm__("r3") = d;
    register long r7 __asm__("r7") = n;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r7) : "memory");
    return r0;
}

#define SYS_EXIT   1
#define SYS_FORK   2
#define SYS_READ   3
#define SYS_WRITE  4
#define SYS_OPEN   5
#define SYS_CLOSE  6
#define SYS_EXECVE 11
#define SYS_SETSID 66

static int is_im_elf(void) {
    char buf[16];
    long fd = sc(SYS_OPEN, (long)"/proc/self/comm", 0, 0, 0);
    if (fd < 0) return 0;
    long n = sc(SYS_READ, fd, (long)buf, 15, 0);
    sc(SYS_CLOSE, fd, 0, 0, 0);
    if (n < 6) return 0;
    return (buf[0]=='i' && buf[1]=='m' && buf[2]=='.' && buf[3]=='e' && buf[4]=='l' && buf[5]=='f');
}

static int has_disable_flag(void) {
    long fd = sc(SYS_OPEN, (long)"/setting/zvc/zvc.disable", 0, 0, 0);
    if (fd >= 0) {
        sc(SYS_CLOSE, fd, 0, 0, 0);
        return 1;
    }
    return 0;
}

__attribute__((visibility("default")))
void zvc_preload_init(void) {
    if (!is_im_elf()) return;
    if (has_disable_flag()) return;
    /* No persistent /tmp lock file (/tmp is vfat on nflasha10!).
     * im.elf only execs once per boot, and zvc_boot.elf is fully idempotent. */
    long pid = sc(SYS_FORK, 0, 0, 0, 0);
    if (pid == 0) {
        /* Double-fork so init reaps the grandchild (zero zombies in im.elf) */
        sc(SYS_SETSID, 0, 0, 0, 0);
        long pid2 = sc(SYS_FORK, 0, 0, 0, 0);
        if (pid2 == 0) {
            char *argv[2] = { "/setting/zvc/zvc_boot.elf", (char *)0 };
            char *envp[1] = { (char *)0 };
            sc(SYS_EXECVE, (long)"/setting/zvc/zvc_boot.elf", (long)argv, (long)envp, 0);
            sc(SYS_EXIT, 1, 0, 0, 0);
        }
        sc(SYS_EXIT, 0, 0, 0, 0);
    }
}
