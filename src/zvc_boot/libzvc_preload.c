/* Freestanding ARM preload shim (/setting/zvc/libzvc_preload.so) loaded via /etc/ld.so.preload.
 * The constructor uses raw ARM EABI syscalls only.
 * - Immediately returns for any process other than "im.elf".
 * - Forks a detached child to execve("/setting/zvc/zvc_boot.elf") so im.elf startup is never blocked.
 */
#include "lcd_cal.h"
#include "menu_touch_loader.h"
#include "focus_bracket.h"
#include "osd_hud.h"
#include "lut_exif.h"
#include "dual_hud.h"
#include "pack_store.h"
#include "sd_update.h"

#ifndef ZVC_LCD_READONLY
static _Alignas(8) unsigned char lcd_boot_stack[16384];

__attribute__((naked, noinline)) static long start_lcd_worker(void *stack, const volatile uint32_t *ready)
{
    /* Raw clone returns on the supplied stack in the child. Neither the
     * trampoline nor the worker calls libc or uses thread-local storage. */
    __asm__ volatile(
        "push {r4, r5, r7, lr}\n"
        "mov r5, r1\n"
        "mov r1, r0\n"
        "movw r0, #0x0f00\n"
        "movt r0, #5\n"
        "mov r2, #0\n"
        "mov r3, #0\n"
        "mov r4, #0\n"
        "mov r7, #120\n"
        "svc 0\n"
        "cmp r0, #0\n"
        "popne {r4, r5, r7, pc}\n"
        "mov r0, r5\n"
        "bl zvc_lcd_boot_restore\n"
        "mov r0, #0\n"
        "mov r7, #1\n"
        "svc 0\n"
        "udf #0\n");
}
#endif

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

#ifndef ZVC_LCD_READONLY
static unsigned monitor_state;
static int last_failure;

static void *lcd_monitor_main(void *ready)
{
    zvc_lcd_monitor(ready, zvc_sd_read_lcd_level);
    return 0;
}

/* Only called by patched native UI callbacks, never by the constructor
 * or raw clone. The caller runs on a thread with native libc/TLS. */
static void start_lcd_monitor(u32 base)
{
    unsigned idle = 0;
    if (!__atomic_compare_exchange_n(&monitor_state, &idle, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        return;
    const char *reason = "UI: libObj mapping unavailable";
    int detail = 0, failure = 1;
    if (!base)
        goto failed;
    const u32 *create = (const u32 *)(base + 0x10C7C8u);
    const u32 *detach = (const u32 *)(base + 0x10A1B4u);
    if (create[0] != 0xe28fc612u || create[1] != 0xe28ccaccu ||
        (create[2] != 0xe5bcfae0u && create[2] != 0xe5bcfb28u)) {
        reason = "UI: pthread_create PLT mismatch";
        detail = create[2];
        failure = 2;
        goto failed;
    }
    if (detach[0] != 0xe28fc612u || detach[1] != 0xe28ccaceu ||
        (detach[2] != 0xe5bcf4f0u && detach[2] != 0xe5bcf538u)) {
        reason = "UI: pthread_detach PLT mismatch";
        detail = detach[2];
        failure = 3;
        goto failed;
    }
    u32 thread;
    detail = ((int (*)(u32 *, const void *, void *(*)(void *), void *))create)(
            &thread, 0, lcd_monitor_main, &zvc_ui_binding.lcd_boot_ready);
    if (detail) {
        reason = "UI: pthread_create error";
        failure = 4;
        goto failed;
    }
    detail = ((int (*)(u32))detach)(thread);
    zvc_lcd_monitor_note("UI: native brightness monitor started; detach result", detail);
    __atomic_store_n(&monitor_state, 2, __ATOMIC_RELEASE);
    return;

failed:
    if (last_failure != failure)
        zvc_lcd_monitor_note(reason, detail);
    last_failure = failure;
    __atomic_store_n(&monitor_state, 0, __ATOMIC_RELEASE);
}
#endif

void zvc_lcd_start_after_ui(void)
{
#ifndef ZVC_LCD_READONLY
    if (__atomic_load_n(&zvc_ui_binding.lcd_boot_ready, __ATOMIC_ACQUIRE) == 1 &&
        !__atomic_load_n(&monitor_state, __ATOMIC_RELAXED))
        start_lcd_monitor(zvc_ui_binding.libobj_base);
#endif
}

static int is_shooting_live_view(uint32_t self)
{
    if (!self || !zvc_ui_binding.view_base)
        return 0;
    uint32_t off = *(const uint32_t *)(uintptr_t)self - zvc_ui_binding.view_base;
    return off == 0x00ba7f38u || /* ViewStlrec */
           off == 0x00ba1110u || /* ViewMovieRecPatch (Movie / S&Q) */
           off == 0x00b9f4e8u || /* ViewMovieExpMode */
           off == 0x00ba2d48u || /* ViewPanoramaStl */
           off == 0x00ba5850u || /* ViewSmileShutter */
           off == 0x00ba6c00u || /* ViewSpecialMode */
           off == 0x00c1a120u;   /* ViewIRShooting */
}

__attribute__((visibility("default")))
void zvc_sd_product_entry(uint32_t self)
{
    int in_lv = is_shooting_live_view(self);
    zvc_osd_hud_set_liveview(in_lv);
    if (in_lv) {
#ifndef ZVC_LCD_READONLY
        zvc_lcd_start_after_ui();
#endif
#ifdef ZVC_MENU_TOUCH
        zvc_menu_touch_on_boot();
#endif
        if (zvc_ui_binding.libobj_base && zvc_ui_binding.view_base) {
            zvc_lut_exif_init(zvc_ui_binding.libobj_base, zvc_ui_binding.view_base);
            zvc_dual_hud_init(zvc_ui_binding.libobj_base, zvc_ui_binding.view_base);
            zvc_fb_ensure_ev_hook(zvc_ui_binding.libobj_base, zvc_ui_binding.view_base);
        }
    }
}

#include "flight_diag.h"

__attribute__((visibility("default")))
void zvc_preload_init(void) {
    if (!is_im_elf()) return;
    if (has_disable_flag()) return;
    zvc_install_crash_handler();
    ZVC_FLIGHT("BOOT", (uint32_t)(uintptr_t)&zvc_crash_handler, 0, 0, 0);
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
#ifndef ZVC_LCD_READONLY
    if (pid > 0)
        start_lcd_worker(lcd_boot_stack + sizeof(lcd_boot_stack), &zvc_ui_binding.lcd_boot_ready);
#endif
}
