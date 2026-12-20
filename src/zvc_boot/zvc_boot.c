/* Freestanding ARM boot injector for the ZV-E10 2.02/2.03 release. */
#include <boot_cfg.h>
#include "zvc_guard.h"
#include "../lut_view/lv_state.h"
#include "look_bundle.h"
#include "pack_store.h"
#include "sd_update.h"

typedef unsigned short u16;
typedef unsigned char u8;
typedef long long i64;

static inline long sc6(long n, long a, long b, long c, long d, long e, long f) {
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

/* ARM EABI pread64/pwrite64: 64-bit offset in even register pair r4:r5 (r3 unused) */
static inline long pread64_(long fd, void *buf, u32 n, u32 off) {
    register long r0 __asm__("r0") = fd;
    register long r1 __asm__("r1") = (long)buf;
    register long r2 __asm__("r2") = (long)n;
    register long r3 __asm__("r3") = 0;
    register long r4 __asm__("r4") = (long)off;
    register long r5 __asm__("r5") = 0;
    register long r7 __asm__("r7") = 180; /* __NR_pread64 */
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7) : "memory");
    return r0;
}

static inline long pwrite64_(long fd, const void *buf, u32 n, u32 off) {
    register long r0 __asm__("r0") = fd;
    register long r1 __asm__("r1") = (long)buf;
    register long r2 __asm__("r2") = (long)n;
    register long r3 __asm__("r3") = 0;
    register long r4 __asm__("r4") = (long)off;
    register long r5 __asm__("r5") = 0;
    register long r7 __asm__("r7") = 181; /* __NR_pwrite64 */
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7) : "memory");
    return r0;
}

#define SYS_EXIT        1
#define SYS_READ        3
#define SYS_WRITE       4
#define SYS_OPEN        5
#define SYS_CLOSE       6
#define SYS_UNLINK      10
#define SYS_RENAME      38
#define SYS_KILL        37
#define SYS_FLOCK       143
#define SYS_FSYNC       118
#define SYS_INIT_MODULE 128
#define SYS_NANOSLEEP   162
#define SYS_GETDENTS64  217

static long g_logfd = -1;

static u32 slen(const char *s) { u32 n = 0; while (s[n]) n++; return n; }

static void log_s(const char *s) {
    u32 n = slen(s);
    sc6(SYS_WRITE, 1, (long)s, n, 0, 0, 0);
    if (g_logfd >= 0) sc6(SYS_WRITE, g_logfd, (long)s, n, 0, 0, 0);
}

static void log_hex(u32 v) {
    char b[11]; b[0] = '0'; b[1] = 'x';
    for (int i = 0; i < 8; i++) {
        u32 d = (v >> (28 - 4 * i)) & 0xFu;
        b[2 + i] = (char)(d < 10 ? ('0' + d) : ('a' + d - 10));
    }
    b[10] = 0;
    log_s(b);
}

static void msleep(u32 ms) {
    struct { long sec; long nsec; } ts;
    long sec = 0;
    while (ms >= 1000u) { ms -= 1000u; sec++; }
    ts.sec = sec;
    ts.nsec = (long)(ms * 1000000u);
    sc6(SYS_NANOSLEEP, (long)&ts, 0, 0, 0, 0, 0);
}

static int memeq(const u8 *a, const u8 *b, u32 n) {
    for (u32 i = 0; i < n; i++) if (a[i] != b[i]) return 0;
    return 1;
}

static void memcp(u8 *dst, const u8 *src, u32 n) {
    for (u32 i = 0; i < n; i++) dst[i] = src[i];
}

static int str_contains(const char *hay, u32 hlen, const char *needle) {
    u32 nlen = slen(needle);
    if (nlen == 0 || nlen > hlen) return 0;
    for (u32 i = 0; i + nlen <= hlen; i++) {
        u32 j = 0;
        while (j < nlen && hay[i + j] == needle[j]) j++;
        if (j == nlen) return 1;
    }
    return 0;
}


static int read_and_close(long fd, u8 *buf, u32 max_n)
{
    if (fd < 0)
        return (int)fd;
    u32 total = 0;
    long r = 0;
    while (total < max_n) {
        r = sc6(SYS_READ, fd, (long)(buf + total), max_n - total, 0, 0, 0);
        if (r == -4)
            continue;
        if (r <= 0)
            break;
        total += (u32)r;
    }
    if (total == max_n) {
        u8 extra;
        do {
            r = sc6(SYS_READ, fd, (long)&extra, 1, 0, 0, 0);
        } while (r == -4);
        if (r > 0)
            r = -27;
    }
    long closed = sc6(SYS_CLOSE, fd, 0, 0, 0, 0, 0);
    if (r < 0)
        return (int)r;
    return closed < 0 ? (int)closed : (int)total;
}

static int read_file_all(const char *path, u8 *buf, u32 max_n)
{
    return read_and_close(sc6(SYS_OPEN, (long)path, 0, 0, 0, 0, 0), buf, max_n);
}

static u32 udiv10(u32 n, u32 *rem) {
    u32 q = 0;
    while (n >= 10u) { n -= 10u; q++; }
    *rem = n;
    return q;
}

static void make_proc_path(char *out, int pid, const char *suf) {
    int i = 0;
    const char *pre = "/proc/"; while (*pre) out[i++] = *pre++;
    char num[12]; int k = 0; u32 p = (u32)pid;
    if (!p) num[k++] = '0';
    while (p) { u32 r; p = udiv10(p, &r); num[k++] = (char)('0' + r); }
    while (k) out[i++] = num[--k];
    while (*suf) out[i++] = *suf++;
    out[i] = 0;
}

static int find_im_pid(void) {
    long fd = sc6(SYS_OPEN, (long)"/proc", 0, 0, 0, 0, 0); /* O_RDONLY */
    if (fd < 0) return -1;
    static u8 dbuf[4096];
    for (;;) {
        long n = sc6(SYS_GETDENTS64, fd, (long)dbuf, sizeof(dbuf), 0, 0, 0);
        if (n <= 0) break;
        long pos = 0;
        while (pos < n) {
            u16 reclen = *(u16 *)(dbuf + pos + 16);
            const char *name = (const char *)(dbuf + pos + 19);
            if (name[0] >= '1' && name[0] <= '9') {
                int pid = 0, ok = 1;
                for (int i = 0; name[i]; i++) {
                    if (name[i] < '0' || name[i] > '9') { ok = 0; break; }
                    pid = pid * 10 + (name[i] - '0');
                }
                if (ok) {
                    char p[32], comm[16];
                    make_proc_path(p, pid, "/comm");
                    int r = read_file_all(p, (u8 *)comm, 15);
                    if (r >= 6 && comm[0]=='i' && comm[1]=='m' && comm[2]=='.' && comm[3]=='e' && comm[4]=='l' && comm[5]=='f') {
                        sc6(SYS_CLOSE, fd, 0, 0, 0, 0, 0);
                        return pid;
                    }
                }
            }
            pos += reclen;
        }
    }
    sc6(SYS_CLOSE, fd, 0, 0, 0, 0, 0);
    return -1;
}

static u32 parse_hex_line(const char *s) {
    u32 v = 0;
    while ((*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'f') || (*s >= 'A' && *s <= 'F')) {
        v <<= 4;
        if (*s >= '0' && *s <= '9') v |= (u32)(*s - '0');
        else if (*s >= 'a' && *s <= 'f') v |= (u32)(*s - 'a' + 10);
        else v |= (u32)(*s - 'A' + 10);
        s++;
    }
    return v;
}

static u32 find_map_base(const char *maps, u32 mlen, const char *needle, const char *perm) {
    u32 i = 0;
    while (i < mlen) {
        u32 ls = i;
        while (i < mlen && maps[i] != '\n') i++;
        u32 ll = i - ls;
        if (i < mlen) i++;
        if (str_contains(maps + ls, ll, needle) && (!perm || str_contains(maps + ls, ll, perm))) {
            return parse_hex_line(maps + ls);
        }
    }
    return 0;
}

static u32 find_preload_base(const char *maps, u32 size)
{
    static const char path[] = " /setting/zvc/libzvc_preload.so";
    for (u32 start = 0, end = 0; end < size; start = ++end) {
        while (end < size && maps[end] != '\n')
            end++;
        u32 length = end - start;
        if (length >= sizeof(path) - 1 &&
            zvc_bytes_equal(maps + end - sizeof(path) + 1, path, sizeof(path) - 1) &&
            str_contains(maps + start, length, " r-xp 00000000 "))
            return parse_hex_line(maps + start);
    }
    return 0;
}

static int mem_rd(long mfd, u32 addr, u8 *buf, u32 n) {
    return pread64_(mfd, buf, n, addr) == (long)n ? 0 : -1;
}

static int mem_wr_verify(long mfd, u32 addr, const u8 *buf, u32 n) {
    static u8 back[8192];
    if (n > sizeof(back)) return -2;
    if (pwrite64_(mfd, buf, n, addr) != (long)n) return -1;
    if (pread64_(mfd, back, n, addr) != (long)n) return -3;
    return memeq(back, buf, n) ? 0 : -4;
}

static void put32(u8 *p, u32 v) {
    p[0] = (u8)(v & 0xFFu); p[1] = (u8)((v >> 8) & 0xFFu);
    p[2] = (u8)((v >> 16) & 0xFFu); p[3] = (u8)((v >> 24) & 0xFFu);
}

static u32 get32(const u8 *p) {
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}


static u8 bundle[BUNDLE_MAX];
static u8 modbuf[KMOD_SIZE], da_img[DA_SIZE], lv_img[LV_SIZE];
static LvState initial_view;

_Static_assert(LV_SIZE <= 6880u && DA_SIZE <= 0x1000u, "native caves");
_Static_assert(UI_SO_BINDING >= UI_SO_RW_START &&
               UI_SO_BINDING + sizeof(ZvcUiBinding) <= UI_SO_RW_FILE_END, "preload binding in writable file segment");
_Static_assert(UI_SO_STATE >= UI_SO_RW_FILE_END &&
               UI_SO_STATE + sizeof(LvState) <= UI_SO_RW_END, "view state in preload BSS");
_Static_assert(DA_OFF_CTX + ZVC_DA_SELECTED + 4u <= DA_SIZE, "settings state in payload");


static int check_image(const char *path, u8 *buf, u32 len, u32 crc)
{
    int n = read_file_all(path, buf, len);
    if (n == -2)
        return n;
    if (n == -27) {
        log_s(path); log_s(": file exceeds expected size "); log_hex(len); log_s("\n");
        return n;
    }
    if (n < 0) {
        log_s(path); log_s(": read failed, errno "); log_hex((u32)-n); log_s("\n");
        return n;
    }
    if ((u32)n != len) {
        log_s(path); log_s(": size "); log_hex((u32)n);
        log_s(", expected "); log_hex(len); log_s("\n");
        return -22;
    }
    u32 observed = zvc_crc32(buf, len);
    if (observed == crc)
        return 0;
    log_s(path); log_s(": CRC "); log_hex(observed);
    log_s(", expected "); log_hex(crc); log_s("\n");
    return -22;
}

static int load_images(int release)
{
    const char *module = release ? ZVC_RELEASE_DIR "zvc_fl4.ko" : "/setting/zvc/zvc_fl4.ko";
    const char *menu = release ? ZVC_RELEASE_DIR "style_menu.bin" : "/setting/zvc/style_menu.bin";
    const char *view = release ? ZVC_RELEASE_DIR "lut_view.bin" : "/setting/zvc/lut_view.bin";
    const char *path = module;
    int rc = check_image(module, modbuf, KMOD_SIZE, KMOD_CRC);
    if (!rc) {
        path = menu;
        rc = check_image(menu, da_img, DA_SIZE, DA_CRC);
    }
    if (!rc) {
        path = view;
        rc = check_image(view, lv_img, LV_SIZE, LV_CRC);
    }
    if (rc == -2 && !release) {
        log_s(path); log_s(": missing\n");
    }
    return rc;
}

static long catalog_command(u32 action, u32 arg)
{
    return sc6(SYS_WRITE, ZVC_FD_CATALOG, arg, action, 0, 0, 0);
}

static int init_catalog(u32 digest)
{
    long rc = sc6(SYS_INIT_MODULE, (long)modbuf, KMOD_SIZE, (long)"", 0, 0, 0);
    if (rc != 0 && rc != -17)
        return (int)rc;
    if (!catalog_command(ZVC_CATALOG_MATCH, digest))
        return 0;
    if (initial_view.num_slots == 1)
        return (int)catalog_command(ZVC_CATALOG_EMPTY, digest);
    u32 count = initial_view.num_slots - 1;
    rc = catalog_command(count, 0);
    if (rc)
        return (int)rc;
    for (u32 i = 0; i < count; i++) {
        ZvcLookSlotPacket24 pkt;
        u32 packet_size = zvc_bundle_packet(bundle, i, &pkt);
        rc = sc6(SYS_WRITE, ZVC_FD_LOAD, (long)&pkt, packet_size, 0, 0, 0);
        if (rc)
            break;
    }
    if (!rc)
        rc = catalog_command(ZVC_CATALOG_COMMIT, digest);
    if (rc && catalog_command(ZVC_CATALOG_ABORT, 0))
        log_s("catalog: abort failed\n");
    return (int)rc;
}

static int load_config(void)
{
    ZvcConfigState cfg;
    int matched = 0;
    for (u32 i = 0; i < NUM_SLOTS; i++)
        initial_view.sharpness[i] = ZVC_SHARPNESS_NATIVE;
    initial_view.native_sharpness = ZVC_SHARPNESS_NATIVE;
    int size = read_file_all("/setting/zvc/zvc.cfg", (u8 *)&cfg, sizeof(cfg));
    int v5 = size == sizeof(cfg);
    if (v5) {
        if (!zvc_cfg_valid(&cfg))
            return 0;
    } else {
        if (size != ZVC_CFG_V4_CRC_OFFSET + 4 || cfg.magic != ZVC_CFG_MAGIC || cfg.version != 4)
            return 0;
        const u8 *crc = (const u8 *)&cfg + ZVC_CFG_V4_CRC_OFFSET;
        u32 value = (u32)crc[0] | (u32)crc[1] << 8 | (u32)crc[2] << 16 | (u32)crc[3] << 24;
        if (value != zvc_crc32(&cfg, ZVC_CFG_V4_CRC_OFFSET))
            return 0;
    }
    for (u32 i = 1; i < initial_view.num_slots; i++) {
        const char *id = initial_view.look_ids[i];
        if (zvc_id_equal(cfg.selected_id, id))
            initial_view.saved_sel = i;
        for (u32 j = 0; j < ZVC_VISIBLE_LOOKS; j++) {
            const ZvcConfigLook *entry = &cfg.looks[j];
            if (zvc_id_equal(entry->id, id) && zvc_adjust_valid(entry->adjust)) {
                initial_view.adjust[i] = entry->adjust;
                matched |= 1u << i;
                if (v5 && zvc_sharpness_valid(cfg.sharpness[j]))
                    initial_view.sharpness[i] = cfg.sharpness[j];
                break;
            }
        }
    }
    if (v5) {
        initial_view.shortcut_enabled = (cfg.flags & ZVC_CFG_LUT_SHORTCUT) != 0;
        if (initial_view.saved_sel && (cfg.flags & ZVC_CFG_NATIVE_SHARPNESS) &&
            zvc_sharpness_valid(cfg.native_sharpness))
            initial_view.native_sharpness = cfg.native_sharpness;
    }
    initial_view.preview_sel = initial_view.saved_sel;
    return matched;
}

static int sync_settings_directory(void)
{
    long fd = sc6(SYS_OPEN, (long)"/setting/zvc", 0x4000, 0, 0, 0, 0); /* O_DIRECTORY */
    if (fd < 0)
        return (int)fd;
    long rc = sc6(SYS_FSYNC, fd, 0, 0, 0, 0, 0);
    long closed = sc6(SYS_CLOSE, fd, 0, 0, 0, 0, 0);
    return rc ? (int)rc : (int)closed;
}

static int atomic_write_verified(const char *path, const char *tmp, const u8 *buf, u32 n)
{
    u8 back[sizeof(ZvcBootGuard)];
    if (!n || n > sizeof(back))
        return -22;
    long fd = sc6(SYS_OPEN, (long)tmp, 0x241, 0600, 0, 0, 0);
    if (fd < 0)
        return (int)fd;
    u32 wrote = 0;
    while (wrote < n) {
        long w = sc6(SYS_WRITE, fd, (long)(buf + wrote), n - wrote, 0, 0, 0);
        if (w == -4)
            continue;
        if (w <= 0)
            break;
        wrote += (u32)w;
    }
    int failed = wrote != n || sc6(SYS_FSYNC, fd, 0, 0, 0, 0, 0);
    failed |= sc6(SYS_CLOSE, fd, 0, 0, 0, 0, 0) != 0;
    if (!failed && read_file_all(tmp, back, n) == (int)n && memeq(back, buf, n) &&
        !sync_settings_directory() &&
        !sc6(SYS_RENAME, (long)tmp, (long)path, 0, 0, 0, 0))
        return sync_settings_directory();
    sc6(SYS_UNLINK, (long)tmp, 0, 0, 0, 0, 0);
    return -5;
}

static int file_exists(const char *path) {
    long fd = sc6(SYS_OPEN, (long)path, 0, 0, 0, 0, 0);
    if (fd >= 0) { sc6(SYS_CLOSE, fd, 0, 0, 0, 0, 0); return 1; }
    return 0;
}

static void guard_read(ZvcBootGuard *g) {
    u8 raw[sizeof(ZvcBootGuard)];
    if (read_file_all("/setting/zvc/boot.guard", raw, sizeof(raw)) == (int)sizeof(raw)) {
        memcp((u8 *)g, raw, sizeof(raw));
        if (zvc_guard_valid(g)) return;
    }
    zvc_guard_init(g);
}

static int guard_save(ZvcBootGuard *g) {
    zvc_guard_seal(g);
    return atomic_write_verified("/setting/zvc/boot.guard", "/setting/zvc/boot.guard.new",
                          (const u8 *)g, (u32)sizeof(*g));
}


typedef struct {
    u32 va, n, offset;
} UndoWrite;
#ifdef ICON_BRIDGE_SO
#include "../lcd_icons/lcd_icons.h"
#define ICON_UNDO_COUNT 7
#define ICON_UNDO_BYTES (sizeof(icon_gates) + sizeof(ZviBridge) + 32)
#else
#define ICON_UNDO_COUNT 0
#define ICON_UNDO_BYTES 0
#endif
#ifdef TOUCH_BRIDGE_SO
#include "../menu_touch/menu_touch.h"
#define TOUCH_UNDO_COUNT 5
#define TOUCH_UNDO_BYTES (sizeof(touch_gates) + sizeof(ZvtBridge) + 36)
#else
#define TOUCH_UNDO_COUNT 0
#define TOUCH_UNDO_BYTES 0
#endif
#ifdef ZOOM_BRIDGE_SO
#include "../zoom_lever/zoom_lever.h"
#define ZOOM_UNDO_COUNT 10
#define ZOOM_UNDO_BYTES (sizeof(zoom_gates) + sizeof(ZvlBridge) + 80)
#else
#define ZOOM_UNDO_COUNT 0
#define ZOOM_UNDO_BYTES 0
#endif
static UndoWrite undo[32 + ICON_UNDO_COUNT + TOUCH_UNDO_COUNT + ZOOM_UNDO_COUNT];
/* The native patch sites take ~110 bytes, including menu and ProductEntry branches. */
static u8 original[DA_SIZE + LV_SIZE + sizeof(ZvcUiBinding) + sizeof(LvState) + 256 + sizeof(u32) + ICON_UNDO_BYTES + TOUCH_UNDO_BYTES + ZOOM_UNDO_BYTES];
static u32 undo_count, undo_bytes;

static int journal_write(long fd, u32 va, const u8 *buf, u32 n)
{
    if (undo_count >= sizeof(undo) / sizeof(undo[0]) || n > sizeof(original) - undo_bytes ||
        mem_rd(fd, va, original + undo_bytes, n))
        return -5;
    undo[undo_count++] = (UndoWrite){va, n, undo_bytes};
    undo_bytes += n;
    return mem_wr_verify(fd, va, buf, n);
}

static int rollback_to(long fd, u32 mark)
{
    int failed = 0;
    /* Restore every attempted write, including a short write. */
    u32 count = undo_count, bytes = undo_bytes;
    while (undo_count > mark) {
        const UndoWrite *w = &undo[--undo_count];
        if (mem_wr_verify(fd, w->va, original + w->offset, w->n))
            failed = 1;
        undo_bytes = w->offset;
    }
    if (failed) {
        undo_count = count;
        undo_bytes = bytes;
    }
    return failed;
}

static int rollback(long fd)
{
    return rollback_to(fd, 0);
}

static void relocate(u8 *image, u32 displacement, const u16 *sites, u32 count)
{
    for (u32 i = 0; i < count; i++)
        put32(image + sites[i], get32(image + sites[i]) + displacement);
}

static void bind_images(u32 view, u32 libobj, u32 cave, u32 preload)
{
    relocate(da_img, cave - DA_LINK, da_relocations, sizeof(da_relocations) / sizeof(*da_relocations));
    put32(da_img + DA_OFF_SET_RES1, view + 0x861EF9u);
    put32(da_img + DA_OFF_SET_RES2, view + 0x861F05u);
    put32(da_img + DA_OFF_ENT_RES, view + 0x862935u);
    put32(da_img + DA_OFF_FN_SET, preload + SD_SO_SET_ROOT);
    put32(da_img + DA_OFF_FN_ENT, preload + SD_SO_ENTER);
    put32(da_img + DA_OFF_FN_LBL, libobj + 0x116575u);
    put32(da_img + DA_OFF_CTX + ZVC_DA_SELECTED, initial_view.saved_sel);

    put32(da_img + DA_OFF_CTX + DA_SD_ENABLED, 1);
    put32(da_img + DA_OFF_CTX + DA_SHORTCUT_INIT, preload + SD_SO_SHORTCUT_INIT);
    put32(da_img + DA_OFF_POPUP_RENDERER, preload + SD_SO_DRAW);
    put32(da_img + DA_OFF_POPUP_CONFIRMER, preload + SD_SO_CONFIRM);
    put32(da_img + DA_OFF_MENU_ACTION_HANDLER, preload + SD_SO_MENU_ACTION);
    put32(da_img + DA_OFF_MENU_ACTION_RESUME, view + 0x30412Fu);
    put32(da_img + DA_OFF_MENU_OK_HANDLER, preload + SD_SO_MENU_OK);
    put32(da_img + DA_OFF_MENU_OK_RESUME, view + 0x2FB2A5u);
    put32(da_img + DA_OFF_MENU_EXIT_HANDLER, preload + SD_SO_MENU_EXIT);
    put32(da_img + DA_OFF_MENU_EXIT_RESUME, view + 0x2FF98Du);
    put32(da_img + DA_OFF_MENU_REDRAW_HANDLER, preload + SD_SO_MENU_REDRAW);
    put32(da_img + DA_OFF_MENU_REDRAW_RESUME, view + 0x8629FDu);
    put32(da_img + DA_OFF_PRODUCT_ENTRY_HANDLER, preload + SD_SO_PRODUCT_ENTRY);
    put32(da_img + DA_OFF_PRODUCT_ENTRY_RESUME, view + 0x59C72Bu);
    put32(lv_img + LV_OFF_FN_ACT, preload + LV_SO_ON_ACTION);
    put32(lv_img + LV_OFF_FN_EXT, preload + LV_SO_ON_EXIT);
    put32(lv_img + LV_OFF_FN_CUR, preload + LV_SO_ON_CURSOR);
    put32(lv_img + LV_OFF_FN_VALUE, preload + LV_SO_SETTINGS_VALUE);
    put32(lv_img + LV_OFF_FN_CS_KEY, preload + LV_SO_ON_CS_CUSTOM_KEY);
    put32(lv_img + LV_OFF_RES_ACT, view + 0x8CE9ADu);
    put32(lv_img + LV_OFF_RES_EXT, view + 0x8CD3FBu);
    put32(lv_img + LV_OFF_RES_CUR, view + 0x8CC119u);
    put32(lv_img + LV_OFF_RES_VALUE, view + 0x862293u);
    put32(lv_img + LV_OFF_FN_OPEN_VB_IN, libobj + 0x139429u);
    put32(lv_img + LV_OFF_RES_OPEN_VB, libobj + 0x1394B9u);
}

/* ARM EABI stat64. Compare identity and content metadata, never atime
 * (the preflight read itself can update it). Recheck immediately before
 * use, keeping bulk file reads and CRC outside the UI stop interval. */
typedef struct {
    uint64_t dev;
    u8 pad[40];
    uint64_t size;
    u8 skip[24];
    u32 mtime, mtime_ns, ctime, ctime_ns;
    uint64_t inode;
} BootStat;
_Static_assert(sizeof(BootStat) == 104 && offsetof(BootStat, mtime) == 80, "ARM stat64");
typedef struct {
    const char *path;
    BootStat stamp;
} CheckedFile;

static CheckedFile preload_file;
static u8 image[SD_SO_SIZE];

static int unchanged(const CheckedFile *file)
{
    BootStat now;
    const BootStat *old = &file->stamp;
    return file->path && !sc6(195, (long)file->path, (long)&now, 0, 0, 0, 0) &&
           old->dev == now.dev && old->inode == now.inode && old->size == now.size &&
           old->mtime == now.mtime && old->mtime_ns == now.mtime_ns &&
           old->ctime == now.ctime && old->ctime_ns == now.ctime_ns;
}

static int read_stable(CheckedFile *file, const char *path, u32 limit)
{
    long fd = sc6(SYS_OPEN, (long)path, 0, 0, 0, 0, 0);
    if (fd < 0)
        return -1;
    if (sc6(197, fd, (long)&file->stamp, 0, 0, 0, 0)) {
        sc6(SYS_CLOSE, fd, 0, 0, 0, 0, 0);
        return -1;
    }
    int bytes = read_and_close(fd, image, limit);
    file->path = path;
    if (bytes < 0 || file->stamp.size != (u32)bytes || !unchanged(file))
        return -1;
    return bytes;
}

#ifdef ICON_BRIDGE_SO
static CheckedFile icon_file;
#endif
#ifdef TOUCH_BRIDGE_SO
static CheckedFile touch_file;
#endif
#ifdef ZOOM_BRIDGE_SO
static CheckedFile zoom_file;
static u8 zl_image[ZVL_LIMIT + 44u];

static void check_zoom_image(void)
{
    const char *path = ZVC_SETTINGS "/zvc_zoom_lever.bin";
    long fd = sc6(SYS_OPEN, (long)path, 0, 0, 0, 0, 0);
    if (fd < 0) {
        zoom_file.path = 0;
        return;
    }
    if (sc6(197, fd, (long)&zoom_file.stamp, 0, 0, 0, 0)) {
        sc6(SYS_CLOSE, fd, 0, 0, 0, 0, 0);
        zoom_file.path = 0;
        return;
    }
    int n = read_and_close(fd, zl_image, sizeof(zl_image));
    zoom_file.path = path;
    if (n < 48 || zoom_file.stamp.size != (u32)n || !unchanged(&zoom_file) ||
        get32(zl_image) != ZVL_MAGIC || get32(zl_image + 4) != ZVL_ABI ||
        get32(zl_image + 8) != (u32)n - 16u ||
        get32(zl_image + 12) != zvc_crc32(zl_image + 16, (u32)n - 16u)) {
        zoom_file.path = 0;
        return;
    }
    u32 code_size = (u32)n - 44u;
    for (u32 i = 0; i < 6u; ++i) {
        u32 e = get32(zl_image + 16u + i * 4u);
        if ((e & 1u) == 0u || (e & ~1u) >= code_size) {
            zoom_file.path = 0;
            return;
        }
    }
    u32 slot_state = get32(zl_image + 40u);
    if ((slot_state & 3u) != 0u || slot_state > code_size - 4u ||
        get32(zl_image + 44u + slot_state) != 0u) {
        zoom_file.path = 0;
    }
}
#endif
#if defined(ICON_BRIDGE_SO) || defined(TOUCH_BRIDGE_SO)
static void check_optional(CheckedFile *file, const char *path, u32 limit,
                           int minimum, u32 magic, u32 abi)
{
    int n = read_stable(file, path, limit);
    if (n < minimum || get32(image) != magic || get32(image + 4) != abi ||
        get32(image + 8) != (u32)n - 16 ||
        get32(image + 12) != zvc_crc32(image + 16, (u32)n - 16))
        file->path = 0;
}
#endif

static int prepare_ui_files(void)
{
    if (read_stable(&preload_file, ZVC_SETTINGS "/libzvc_preload.so", SD_SO_SIZE) != SD_SO_SIZE ||
        zvc_crc32(image, SD_SO_SIZE) != SD_SO_CRC) {
        log_s("ui: preload file crc/size mismatch\n");
        return -5;
    }
#ifdef ICON_BRIDGE_SO
    _Static_assert(ZVI_RUNTIME_FILE_LIMIT <= sizeof(image), "icon scratch size");
    check_optional(&icon_file, ZVC_SETTINGS "/zvc_lcd_icons.bin", ZVI_RUNTIME_FILE_LIMIT,
                   20, ZVI_RUNTIME_MAGIC, ZVI_RUNTIME_ABI);
#endif
#ifdef TOUCH_BRIDGE_SO
    _Static_assert(sizeof(ZvtImageHeader) + ZVT_LIMIT <= sizeof(image), "touch scratch size");
    check_optional(&touch_file, ZVC_SETTINGS "/zvc_menu_touch.bin", sizeof(ZvtImageHeader) + ZVT_LIMIT,
                   (int)sizeof(ZvtImageHeader) + 4, ZVT_MAGIC, ZVT_ABI);
#endif
#ifdef ZOOM_BRIDGE_SO
    check_zoom_image();
#endif
    return 0;
}

static int bind_preload_ui(long fd, u32 view, u32 libobj, u32 cave, u32 preload)
{
    if (!preload) {
        log_s("ui: preload not mapped\n");
        return -5;
    }
    if (!unchanged(&preload_file)) {
        log_s("ui: preload changed after preflight\n");
        return -5;
    }
    if (mem_rd(fd, preload, image, SD_TEXT_SIZE) || zvc_crc32(image, SD_TEXT_SIZE) != SD_TEXT_CRC) {
        log_s("ui: preload text crc mismatch\n");
        return -5;
    }
    u32 binding_addr = preload + UI_SO_BINDING;
    u32 state_addr = preload + UI_SO_STATE;
    static const ZvcUiBinding empty_binding = {.abi = ZVC_UI_ABI};
    static const LvState empty_state;
    ZvcUiBinding original_binding;
    if (mem_rd(fd, binding_addr, (u8 *)&original_binding, sizeof(original_binding)) ||
        !memeq((const u8 *)&original_binding, (const u8 *)&empty_binding, sizeof(empty_binding)) ||
        mem_rd(fd, state_addr, image, sizeof(empty_state)) ||
        !memeq(image, (const u8 *)&empty_state, sizeof(empty_state))) {
        log_s("ui: preload binding ABI or initial state mismatch\n");
        return -5;
    }
    u32 ctx = cave + DA_OFF_CTX;
    ZvcUiBinding binding = {
        ZVC_UI_ABI, view, libobj, ctx, ctx + DA_SD_ROW,
        cave + DA_OFF_PAY_ENT + 1u, libobj + 0x15ED0Du, ctx + DA_SHORTCUT_ROW,
        ctx + DA_MANAGE_ROW, cave + DA_OFF_PAY_SET + 1u, cave + DA_OFF_NATIVE_MENU_REDRAW + 1u
    };
    return journal_write(fd, binding_addr, (const u8 *)&binding, sizeof(binding)) ||
           journal_write(fd, state_addr, (const u8 *)&initial_view, sizeof(initial_view));
}

typedef struct {
    u32 rva, n;
    const u8 *original;
} Gate;

static const u8 orig_set[] = {0x04,0x46,0x00,0xaf,0x51,0xb1,0x00,0xf5,0xc2,0x33,0x03,0xf5,0x2b,0x73,0x19,0x60};
static const u8 orig_ent[] = {0x00,0xf5,0xc2,0x33,0x03,0xf5,0x2c,0x73};
static const u8 orig_act[] = {0xb0,0xb5,0x04,0x46,0x00,0xaf,0x16,0x29};
static const u8 orig_ext[] = {0xb0,0xb5,0x04,0x46,0x00,0xaf,0xd0,0xf8,0x54,0x01};
static const u8 orig_cur[] = {0x98,0xb5,0x0c,0x46,0x00,0xaf,0x06,0x2a};
static const u8 orig_value[] = {0xda,0xf8,0x00,0x30};
static const u8 orig_open_vb[] = {
    0x80,0xb5,0x00,0xaf,0xcf,0xf7,0x0a,0xe9,0xbd,0xe8,0x80,0x40,0xcf,0xf7,0x0c,0xbe
};
static const u8 orig_label_size[] = {0xf0,0xb5,0x04,0x46,0x83,0xb0,0x0e,0x46};
static const u8 orig_popup_draw[] = {0xff,0xf7,0x12,0xfa};
static const u8 orig_popup_confirm[] = {0xfe,0xf7,0x2e,0xfa};
static const u8 orig_menu_action[] = {0xb0,0xb5,0x04,0x46,0x00,0xaf,0x93,0x29};
static const u8 orig_menu_ok[] = {0x2d,0xe9,0xf0,0x41,0x82,0xb0,0x00,0xaf};
static const u8 orig_menu_exit[] = {0xb0,0xb5,0x86,0xb0,0x00,0xaf,0x05,0x46};
static const u8 orig_menu_redraw[] = {0x00,0xf5,0xc2,0x33,0x03,0xf5,0x2a,0x73};
static const u8 orig_bg_visible[] = {0x01,0x23};
static const u8 tab_bg_six[] = {0x46,0xc1,0x0c,0x02};
static const u8 orig_tab_bg_seven[] = {0x44,0xcb,0x05,0x02};
static const u8 orig_product_entry[] = {0x98,0xb5,0x04,0x46};
static const u8 zero8[8];
static const Gate gates[] = {
    {0x861EE8u, sizeof(orig_set), orig_set}, {0x86292Cu, sizeof(orig_ent), orig_ent},
    {0x8CE9A4u, sizeof(orig_act), orig_act}, {0x8CD3F0u, sizeof(orig_ext), orig_ext},
    {0x8CC110u, sizeof(orig_cur), orig_cur}, {0x862284u, sizeof(orig_value), orig_value},
    {0x88D99Cu, sizeof(orig_popup_draw), orig_popup_draw},
    {0x3038EEu, sizeof(orig_popup_confirm), orig_popup_confirm},
    {0x30412Au, sizeof(orig_menu_action), orig_menu_action},
    {0x2FB2A0u, sizeof(orig_menu_ok), orig_menu_ok},
    {0x2FF988u, sizeof(orig_menu_exit), orig_menu_exit},
    {0x8629F8u, sizeof(orig_menu_redraw), orig_menu_redraw},
    {0x59C726u, sizeof(orig_product_entry), orig_product_entry},
    {0x86126Au, sizeof(orig_bg_visible), orig_bg_visible},
    {0xA8AFD4u, sizeof(tab_bg_six), tab_bg_six},
    {0xA8AFD8u, sizeof(orig_tab_bg_seven), orig_tab_bg_seven},
    {0xA8B278u, sizeof(zero8), zero8}, {0xA8B2F8u, sizeof(zero8), zero8},
};

static int gate_sites(long fd, u32 view, u32 libobj)
{
    u8 cur[16];
    for (u32 i = 0; i < sizeof(gates) / sizeof(*gates); i++) {
        const Gate *g = &gates[i];
        if (mem_rd(fd, view + g->rva, cur, g->n) || !memeq(cur, g->original, g->n))
            return -22;
    }
    if (mem_rd(fd, libobj + 0x1394B0u, cur, sizeof(orig_open_vb)) ||
        !memeq(cur, orig_open_vb, sizeof(orig_open_vb)) ||
        mem_rd(fd, libobj + 0x1161F0u, cur, sizeof(orig_label_size)) ||
        !memeq(cur, orig_label_size, sizeof(orig_label_size)))
        return -22;
    return 0;
}

static int install_jump(long fd, u32 physical, u32 target, u32 len)
{
    u8 instruction[16] = {0,0xbf, 0,0xbf, 0,0xbf, 0,0xbf, 0,0xbf, 0,0xbf, 0,0xbf, 0,0xbf};
    u32 off = (physical & 2u) ? 2u : 0u;
    if (off + 8u > len)
        return -22;
    instruction[off + 0] = 0xdf;
    instruction[off + 1] = 0xf8;
    instruction[off + 2] = 0x00;
    instruction[off + 3] = 0xf0;
    put32(instruction + off + 4, target | 1u);
    return journal_write(fd, physical, instruction, len);
}

static int install_thumb_branch(long fd, u32 site, u32 entry, int link)
{
    i32 delta = (i32)(entry - (site + 4u));
    if ((delta & 1) || delta < -0x1000000 || delta >= 0x1000000)
        return -22;
    u32 imm = (u32)delta;
    u32 s = (imm >> 24) & 1;
    u32 j1 = ((imm >> 23) & 1) ^ s ^ 1;
    u32 j2 = ((imm >> 22) & 1) ^ s ^ 1;
    u8 branch[4];
    put32(branch, (0xf000u | s << 10 | ((imm >> 12) & 1023u)) |
                  (((link ? 0xd000u : 0x9000u) | j1 << 13 | j2 << 11 | ((imm >> 1) & 2047u)) << 16));
    return journal_write(fd, site, branch, sizeof(branch));
}

#ifdef ICON_BRIDGE_SO
static int install_lcd_icon_gates(long fd, u32 view, u32 libobj, u32 lv_base, u32 preload)
{
    if (!unchanged(&icon_file))
        return 0;

    _Static_assert(LV_SIZE <= ZVI_CAVE_OFFSET && ZVI_CAVE_OFFSET + sizeof(icon_gates) <= 6880,
                   "icon gates must stay within the native cave");
    static const u8 resolver[] = {0x2d,0xe9,0xf0,0x41,0x82,0xb0,0x00,0xf5,0x82,0x56,0x00,0xaf};
    static const u8 lookup[] = {0xb2,0xf1,0xff,0x3f,0xb0,0xb5,0x82,0xb0};
    static const u8 size_call[] = {0x3a,0x1d,0x28,0x46,0xd6,0xf4,0x60,0xe0,0xfb,0x88,0x07,0xee};
    static const u8 normal_call[] = {0xd3,0xf8,0xb4,0x31,0x98,0x47,0xb2,0x8d,0x6b,0x46};
    static const u8 normal_grid[] = {0xd3,0xf8,0xb4,0x31,0x98,0x47,0x49,0x46,0x82,0x46};
    static const u8 first_frame[] = {0x98,0xb5,0x04,0x46,0x00,0xaf,0x08,0x46,0x51,0xb1};
    static const u8 first_caption[] = {0x2d,0xe9,0xf0,0x47,0x00,0xaf,0x24,0x49};
    static const u8 zero_cave[sizeof(icon_gates)];
    static const ZviBridge empty;
    u32 cave = lv_base + ZVI_CAVE_OFFSET;
    u32 bridge = preload + ICON_BRIDGE_SO;
    u8 cur[sizeof(icon_gates)];
    if (mem_rd(fd, view + 0x8B7C28u, cur, sizeof(resolver)) || !memeq(cur, resolver, sizeof(resolver)) ||
        mem_rd(fd, libobj + 0x85EDB0u, cur, sizeof(lookup)) || !memeq(cur, lookup, sizeof(lookup)) ||
        mem_rd(fd, view + 0x8B0428u, cur, sizeof(size_call)) || !memeq(cur, size_call, sizeof(size_call)) ||
        mem_rd(fd, view + 0x8B7856u, cur, sizeof(normal_call)) || !memeq(cur, normal_call, sizeof(normal_call)) ||
        mem_rd(fd, view + 0x8B8072u, cur, sizeof(normal_grid)) || !memeq(cur, normal_grid, sizeof(normal_grid)) ||
        mem_rd(fd, view + 0x59C66Eu, cur, sizeof(first_frame)) || !memeq(cur, first_frame, sizeof(first_frame)) ||
        mem_rd(fd, view + 0x8CC474u, cur, sizeof(first_caption)) || !memeq(cur, first_caption, sizeof(first_caption)) ||
        mem_rd(fd, cave, cur, sizeof(icon_gates)) || !memeq(cur, zero_cave, sizeof(icon_gates)) ||
        mem_rd(fd, bridge, cur, sizeof(empty)) || !memeq(cur, (const u8 *)&empty, sizeof(empty))) {
        log_s("lcd icon gate unavailable\n");
        return 0;
    }

    u8 code[sizeof(icon_gates)];
    memcp(code, icon_gates, sizeof(code));
    put32(code + ICON_BRIDGE_PTR, bridge);
    put32(code + ICON_RESUME_RESOLVER, view + 0x8B7C35u);
    put32(code + ICON_RESUME_LOOKUP, libobj + 0x85EDB9u);
    put32(code + ICON_NATIVE_SIZE, view + 0x1864F0u); /* original BLX lands in the ARM PLT */
    u32 mark = undo_count;
    ZviBridge binding;
    binding.context = 0;
    binding.resolver = 0;
    binding.lookup = 0;
    binding.size = 0;
    binding.orig_resolver = (cave + ICON_ORIG_RESOLVER) | 1u;
    binding.orig_lookup = (cave + ICON_ORIG_LOOKUP) | 1u;
    binding.ready = ZVI_BRIDGE_READY;
    if (journal_write(fd, cave, code, sizeof(code)) ||
        journal_write(fd, bridge, (const u8 *)&binding, sizeof(binding)) ||
        install_jump(fd, libobj + 0x85EDB0u, cave + ICON_GATE_LOOKUP, sizeof(lookup)) ||
        install_thumb_branch(fd, view + 0x8B042Cu, cave + ICON_GATE_SIZE, 1) ||
        install_thumb_branch(fd, view + 0x8B785Au, cave + ICON_GATE_NORMAL, 1) ||
        install_thumb_branch(fd, view + 0x8B8076u, cave + ICON_GATE_NORMAL_GRID, 1) ||
        install_jump(fd, view + 0x8B7C28u, cave + ICON_GATE_RESOLVER, sizeof(resolver))) {
        log_s("lcd icon gate write failed\n");
        return rollback_to(fd, mark) ? -5 : 0;
    }
    log_s("lcd icon gates installed dormant\n");
    return 0;
}
#endif

#ifdef TOUCH_BRIDGE_SO
static int install_menu_touch_gates(long fd, u32 libobj, u32 lv_base, u32 preload)
{
    if (!unchanged(&touch_file))
        return 0;

    _Static_assert(ZVT_CAVE_OFFSET + sizeof(touch_gates) <= 6880,
                   "touch gates must stay within the native cave");
    static const u8 press[] = {0x2d,0xe9,0xf0,0x47,0x88,0xb0,0x4f,0xf0,0x14,0x09,0x01,0x22};
    static const u8 release[] = {0x2d,0xe9,0xf0,0x47,0x88,0xb0,0x4f,0xf0,0x14,0x08,0x01,0x22};
    static const u8 create_ev[] = {0xf8,0xb5,0x10,0x20,0x00,0xaf,0x0e,0x46,0x15,0x46};
    static const u8 zero_cave[sizeof(touch_gates)];
    static const ZvtBridge empty;
    u32 cave = lv_base + ZVT_CAVE_OFFSET;
    u32 bridge = preload + TOUCH_BRIDGE_SO;
    u8 cur[sizeof(touch_gates)];
    if (mem_rd(fd, libobj + ZVT_PRESS, cur, sizeof(press)) || !memeq(cur, press, sizeof(press)) ||
        mem_rd(fd, libobj + ZVT_RELEASE, cur, sizeof(release)) || !memeq(cur, release, sizeof(release)) ||
        mem_rd(fd, libobj + ZVT_CREATE_EVENT, cur, sizeof(create_ev)) || !memeq(cur, create_ev, sizeof(create_ev)) ||
        mem_rd(fd, cave, cur, sizeof(touch_gates)) || !memeq(cur, zero_cave, sizeof(touch_gates)) ||
        mem_rd(fd, bridge, cur, sizeof(empty)) || !memeq(cur, (const u8 *)&empty, sizeof(empty))) {
        log_s("menu touch gate unavailable\n");
        return 0;
    }

    u8 code[sizeof(touch_gates)];
    memcp(code, touch_gates, sizeof(code));
    put32(code + TOUCH_BRIDGE_PTR, bridge);
    put32(code + TOUCH_RESUME_PRESS, libobj + ZVT_PRESS + ZVT_PROLOGUE + 1u);
    put32(code + TOUCH_RESUME_RELEASE, libobj + ZVT_RELEASE + ZVT_PROLOGUE + 1u);
    put32(code + TOUCH_RESUME_CREATE_EVENT, libobj + ZVT_CREATE_EVENT + ZVT_CREATE_EVENT_PROLOGUE + 1u);
    u32 mark = undo_count;
    ZvtBridge binding = {0, 0, 0, ZVT_BRIDGE_READY, 0, 0};
    if (journal_write(fd, cave, code, sizeof(code)) ||
        journal_write(fd, bridge, (const u8 *)&binding, sizeof(binding)) ||
        install_jump(fd, libobj + ZVT_PRESS, cave + TOUCH_GATE_PRESS, sizeof(press)) ||
        install_jump(fd, libobj + ZVT_RELEASE, cave + TOUCH_GATE_RELEASE, sizeof(release)) ||
        install_jump(fd, libobj + ZVT_CREATE_EVENT, cave + TOUCH_GATE_CREATE_EVENT, sizeof(create_ev))) {
        log_s("menu touch gate write failed\n");
        return rollback_to(fd, mark) ? -5 : 0;
    }
    log_s("menu touch gates installed dormant\n");
    return 0;
}
#endif

#ifdef ZOOM_BRIDGE_SO
static int is_fw_203_boot(void)
{
    u8 ver[32];
    int n = read_file_all("/version.txt", ver, sizeof(ver));
    return n >= 19 && memeq(ver, (const u8 *)"30110_06.2026060501", 19u) &&
           (n == 19 || ver[19] == '\n' || ver[19] == '\r' || ver[19] == '\0');
}

/* Handles both 4-byte aligned (8B+) and halfword-aligned 4k+2 (10B+: nop + ldr.w pc) Thumb sites. */
static int install_zoom_jump(long fd, u32 physical, u32 target, u32 len)
{
    if ((physical & 2u) == 0u) {
        if (len < 8u || len > 16u)
            return -22;
        return install_jump(fd, physical, target, len);
    }
    if (len < 10u || len > 16u)
        return -22;
    u8 instruction[16] = {
        0x00, 0xbf,
        0xdf, 0xf8, 0x00, 0xf0,
        0, 0, 0, 0,
        0x00, 0xbf, 0x00, 0xbf, 0x00, 0xbf
    };
    put32(instruction + 6, target | 1u);
    return journal_write(fd, physical, instruction, len);
}

static int install_zoom_lever_gates(long fd, u32 libobj, u32 lv_base, u32 preload)
{
    if (!is_fw_203_boot() || !unchanged(&zoom_file) ||
        file_exists(ZVC_SETTINGS "/zoom_lever.disable") ||
        file_exists(ZVC_SETTINGS "/zoom_lever.guard"))
        return 0;

    _Static_assert(ZVL_CAVE_OFFSET >= ZVT_CAVE_OFFSET + sizeof(touch_gates) &&
                   ZVL_CAVE_OFFSET + sizeof(zoom_gates) <= 6880u,
                   "zoom lever gates must stay within the native cave");

    static const u8 orig_snd[16]        = {0xf0,0xb5,0x83,0xb0,0x00,0xaf,0x04,0x46,0xeb,0xf7,0x06,0xef,0xc8,0xb9,0x07,0xf1};
    static const u8 orig_panel[16]      = {0x2d,0xe9,0xf0,0x47,0x0d,0x46,0x2c,0x4e,0x00,0xaf,0x2c,0x4c,0x7e,0x44,0xd1,0xf8};
    static const u8 orig_direct[16]     = {0x80,0xb5,0x00,0x22,0x00,0xaf,0xff,0xf7,0x36,0xff,0xbd,0xe8,0x80,0x40,0xeb,0xf7};
    static const u8 orig_convert[16]    = {0x80,0xb5,0x00,0xaf,0xff,0xf7,0x80,0xff,0xbd,0xe8,0x80,0x40,0xeb,0xf7,0x58,0xbf};
    static const u8 orig_direct_nu[14]  = {0x80,0xb5,0x00,0x22,0x00,0xaf,0xbd,0xe8,0x80,0x40,0xff,0xf7,0x5d,0xbf};
    static const u8 orig_cap[16]        = {0x2d,0xe9,0xf0,0x47,0x0e,0x46,0x00,0xaf,0x3c,0x4c,0xec,0xf7,0xee,0xec,0xb0,0x68};
    static const u8 orig_fmag[16]       = {0x2d,0xe9,0xf0,0x41,0x08,0x46,0x00,0xaf,0x20,0x4d,0x0c,0x46,0xd1,0xf8,0x00,0x80};
    static const u8 zero_cave[sizeof(zoom_gates)];
    static const ZvlBridge empty;
    u32 cave = lv_base + ZVL_CAVE_OFFSET;
    u32 bridge = preload + ZOOM_BRIDGE_SO;
    u8 cur[sizeof(zoom_gates)];
    u8 lit_panel_raw[4];

    if (mem_rd(fd, libobj + 0x11C62Cu, cur, sizeof(orig_snd)) || !memeq(cur, orig_snd, sizeof(orig_snd)) ||
        mem_rd(fd, libobj + 0x11FAE0u, cur, sizeof(orig_panel)) || !memeq(cur, orig_panel, sizeof(orig_panel)) ||
        mem_rd(fd, libobj + 0x11FD46u, cur, sizeof(orig_direct)) || !memeq(cur, orig_direct, sizeof(orig_direct)) ||
        mem_rd(fd, libobj + 0x11FE50u, cur, sizeof(orig_convert)) || !memeq(cur, orig_convert, sizeof(orig_convert)) ||
        mem_rd(fd, libobj + 0x11FCF4u, cur, sizeof(orig_direct_nu)) || !memeq(cur, orig_direct_nu, sizeof(orig_direct_nu)) ||
        mem_rd(fd, libobj + 0x11F32Cu, cur, sizeof(orig_cap)) || !memeq(cur, orig_cap, sizeof(orig_cap)) ||
        mem_rd(fd, libobj + 0x11E650u, cur, sizeof(orig_fmag)) || !memeq(cur, orig_fmag, sizeof(orig_fmag)) ||
        mem_rd(fd, libobj + 0x11FB98u, lit_panel_raw, sizeof(lit_panel_raw)) ||
        mem_rd(fd, cave, cur, sizeof(zoom_gates)) || !memeq(cur, zero_cave, sizeof(zoom_gates)) ||
        mem_rd(fd, bridge, cur, sizeof(empty)) || !memeq(cur, (const u8 *)&empty, sizeof(empty))) {
        log_s("zoom lever gate unavailable\n");
        return 0;
    }

    u8 code[sizeof(zoom_gates)];
    memcp(code, zoom_gates, sizeof(code));
    put32(code + ZOOM_BRIDGE_PTR,     bridge);
    put32(code + ZOOM_RESUME_SND,     libobj + 0x11C635u);
    put32(code + ZOOM_RESUME_PANEL,   libobj + 0x11FAE9u);
    put32(code + ZOOM_LIT_PANEL,      get32(lit_panel_raw));
    put32(code + ZOOM_TARGET_DIRECT,  libobj + 0x11FBBDu);
    put32(code + ZOOM_RESUME_DIRECT,  libobj + 0x11FD51u);
    put32(code + ZOOM_TARGET_CONVERT, libobj + 0x11FD59u);
    put32(code + ZOOM_RESUME_CONVERT, libobj + 0x11FE59u);
    put32(code + ZOOM_RESUME_CAP,     libobj + 0x11F335u);
    put32(code + ZOOM_RESUME_FMAG,    libobj + 0x11E659u);
    put32(code + ZOOM_RESUME_CREATE,  libobj + 0x11C8A5u);

    u32 mark = undo_count;
    /* Only the touch gate patches createEvent. Its destination switches
     * between the native shortcuts and this dial ABI adapter. */
    ZvlBridge binding = {0, 0, 0, ZVL_BRIDGE_READY, cave + ZOOM_GATE_CREATE + 1u};
    if (journal_write(fd, cave, code, sizeof(code)) ||
        journal_write(fd, bridge, (const u8 *)&binding, sizeof(binding)) ||
        install_zoom_jump(fd, libobj + 0x11C62Cu, cave + ZOOM_GATE_SND,         8u) ||
        install_zoom_jump(fd, libobj + 0x11FAE0u, cave + ZOOM_GATE_CB_PANEL,    8u) ||
        install_zoom_jump(fd, libobj + 0x11FD46u, cave + ZOOM_GATE_CB_DIRECT,  10u) ||
        install_zoom_jump(fd, libobj + 0x11FE50u, cave + ZOOM_GATE_CB_CONVERT,  8u) ||
        install_zoom_jump(fd, libobj + 0x11FCF4u, cave + ZOOM_GATE_CB_DIRECT_NU, 10u) ||
        install_zoom_jump(fd, libobj + 0x11F32Cu, cave + ZOOM_GATE_CB_CAP,      8u) ||
        install_zoom_jump(fd, libobj + 0x11E650u, cave + ZOOM_GATE_CB_FMAG,     8u)) {
        log_s("zoom lever gate write failed\n");
        return rollback_to(fd, mark) ? -5 : 0;
    }
    log_s("zoom lever gates installed dormant\n");
    return 0;
}
#endif

static int install_ui(long fd, u32 view, u32 libobj, u32 preload)
{
    u32 cave = view + 0xA6EA30u;
    u32 lv_base = cave + 0x1400u;
    static const u8 rect7[] = {0x15,0x02,0,0,0x5b,0,0x42,0};
    if (bind_preload_ui(fd, view, libobj, cave, preload))
        return -5;
    bind_images(view, libobj, cave, preload);
    if (
        journal_write(fd, cave, da_img, DA_SIZE) ||
        journal_write(fd, lv_base, lv_img, LV_SIZE) ||
        journal_write(fd, view + 0xA8B278u, rect7, sizeof(rect7)) ||
        journal_write(fd, view + 0xA8B2F8u, rect7, sizeof(rect7)) ||
        /* Reuse the Sony header whose dividers align with the tab icons. */
        journal_write(fd, view + 0xA8AFD8u, tab_bg_six, sizeof(tab_bg_six)) ||
        install_thumb_branch(fd, view + 0x862284u, lv_base + LV_OFF_VALUE, 1) ||
        install_thumb_branch(fd, view + 0x88D99Cu, cave + DA_OFF_POPUP_DRAW, 1) ||
        install_thumb_branch(fd, view + 0x3038EEu, cave + DA_OFF_POPUP_CONFIRM, 1) ||
        install_thumb_branch(fd, view + 0x30412Au, cave + DA_OFF_MENU_ACTION, 0) ||
        install_thumb_branch(fd, view + 0x2FB2A0u, cave + DA_OFF_MENU_OK, 0) ||
        install_thumb_branch(fd, view + 0x2FF988u, cave + DA_OFF_MENU_EXIT, 0) ||
        install_thumb_branch(fd, view + 0x8629F8u, cave + DA_OFF_MENU_REDRAW, 0) ||
        install_thumb_branch(fd, view + 0x59C726u, cave + DA_OFF_PRODUCT_ENTRY, 0) ||
        install_jump(fd, view + 0x8CE9A4u, lv_base + LV_OFF_TRAMP_ACT, sizeof(orig_act)) ||
        install_jump(fd, view + 0x8CD3F0u, lv_base + LV_OFF_TRAMP_EXT, sizeof(orig_ext)) ||
        install_jump(fd, view + 0x8CC110u, lv_base + LV_OFF_TRAMP_CUR, sizeof(orig_cur)) ||
        install_jump(fd, view + 0x861EE8u, cave + DA_OFF_HOOK_SET, sizeof(orig_set)) ||
        install_jump(fd, view + 0x86292Cu, cave + DA_OFF_HOOK_ENT, sizeof(orig_ent)) ||
        install_jump(fd, libobj + 0x1394B0u, lv_base + LV_OFF_TRAMP_CS_KEY, 8u))
        return -5;
#ifdef ICON_BRIDGE_SO
    if (install_lcd_icon_gates(fd, view, libobj, lv_base, preload))
        return -5;
#endif
#ifdef TOUCH_BRIDGE_SO
    if (install_menu_touch_gates(fd, libobj, lv_base, preload))
        return -5;
#endif
#ifdef ZOOM_BRIDGE_SO
    if (install_zoom_lever_gates(fd, libobj, lv_base, preload))
        return -5;
#endif
    return 0;
}

static int stop_status(int tid)
{
    char path[32];
    u8 status[4096];
    make_proc_path(path, tid, "/status");
    int n = read_file_all(path, status, sizeof(status));
    if (n < 0)
        return n;
    return str_contains((const char *)status, (u32)n, "State:\tT ");
}

static int all_threads_stopped(int pid)
{
    char path[32];
    make_proc_path(path, pid, "/task");
    long fd = sc6(SYS_OPEN, (long)path, 0, 0, 0, 0, 0);
    if (fd < 0)
        return 0;
    static u8 buffer[4096];
    int seen = 0, stopped = 1;
    while (stopped) {
        long n = sc6(SYS_GETDENTS64, fd, (long)buffer, sizeof(buffer), 0, 0, 0);
        if (n <= 0) {
            stopped = n == 0;
            break;
        }
        for (long pos = 0; pos + 20 <= n;) {
            u32 reclen = (u32)buffer[pos + 16] | (u32)buffer[pos + 17] << 8;
            if (reclen < 20 || pos + (long)reclen > n) {
                stopped = 0;
                break;
            }
            int tid = 0;
            for (u32 i = 19; i < reclen && buffer[pos + i] >= '0' && buffer[pos + i] <= '9'; i++)
                tid = tid * 10 + buffer[pos + i] - '0';
            if (tid) {
                seen = 1;
                if (stop_status(tid) != 1) {
                    stopped = 0;
                    break;
                }
            }
            pos += (long)reclen;
        }
    }
    sc6(SYS_CLOSE, fd, 0, 0, 0, 0, 0);
    return seen && stopped;
}

int main(void)
{
    long lock = sc6(SYS_OPEN, (long)"/tmp/zvc.boot.lock", 0x42, 0600, 0, 0, 0);
    if (lock < 0 || sc6(SYS_FLOCK, lock, 6, 0, 0, 0, 0))
        return 1;

    g_logfd = sc6(SYS_OPEN, (long)"/tmp/zvc_boot.log", 0x241, 0644, 0, 0, 0);
    if (file_exists("/setting/zvc/zvc.disable")) {
        log_s("disabled by /setting/zvc/zvc.disable\n");
        return 0;
    }
    ZvcBootGuard guard;
    guard_read(&guard);
    if (zvc_guard_should_skip(&guard)) {
        log_s("boot.guard blocks activation, pending "); log_hex(guard.pending_cnt);
        log_s(", disabled "); log_hex(guard.disabled); log_s("\n");
        return 0;
    }

    if (!load_images(1)) {
        log_s("verified generation " ZVC_RELEASE_DIR "\n");
    } else if (!load_images(0)) {
        log_s("verified flat install /setting/zvc/\n");
    } else {
        return 1;
    }
    u32 digest;
    int legacy = 0, recovered = 0;
    int size = zvc_prepare_pack(bundle, &legacy, &recovered, &initial_view, &digest);
    if (size == ZVC_BUNDLE_NEEDS_24) {
        u8 *bytes = (u8 *)&initial_view;
        for (u32 i = 0; i < sizeof(initial_view); ++i)
            bytes[i] = 0;
        initial_view.magic = LUT_MAGIC;
        initial_view.num_slots = 1;
        initial_view.adjust[0].strength10 = 10;
        initial_view.sharpness[0] = ZVC_SHARPNESS_NATIVE;
        initial_view.last_error = size;
        log_s("LUT catalog requires a 24-coefficient bundle; open SD Import LUT\n");
    } else if (size < 0) {
        log_s("/setting/zvc/zve10_looks.bin: invalid catalog\n");
        return 1;
    } else {
        int matched = load_config();
        if (recovered) {
            initial_view.saved_sel = initial_view.preview_sel = zvc_recall_pack_selection(&initial_view);
            initial_view.native_sharpness = ZVC_SHARPNESS_NATIVE;
        }
        int adjustments = zvc_restore_adjustments(&initial_view, legacy ? matched : 0, 1);
        /* Write the old adjustments first so an interrupted migration can retry. */
        if (legacy && (adjustments || zvc_migrate_pack(bundle, (u32)size)))
            log_s("could not migrate legacy pack\n");
        if (recovered) {
            ZvcConfigState cfg;
            zvc_config_from_view(&cfg, &initial_view, initial_view.saved_sel);
            if (zvc_replace_file(ZVC_CONFIG_PATH, ZVC_CONFIG_PATH ".new", &cfg, sizeof(cfg)) ||
                zvc_sync_directory(ZVC_SETTINGS))
                log_s("could not persist recovered pack selection\n");
        }
    }

    static char maps[131072];
    int pid = -1;
    u32 view = 0, libobj = 0, preload = 0;
    for (int i = 0; i < 400; i++) {
        pid = find_im_pid();
        if (pid > 0) {
            char path[32];
            make_proc_path(path, pid, "/maps");
            int size = read_file_all(path, (u8 *)maps, sizeof(maps));
            if (size > 0) {
                view = find_map_base(maps, (u32)size, "viewUnified2.so", "r-xp");
                libobj = find_map_base(maps, (u32)size, "libObj.so", "r-xp");
                preload = find_preload_base(maps, (u32)size);
                if (view && libobj)
                    break;
            }
        }
        msleep(50);
    }
    if (!view || !libobj || pid <= 0 || stop_status(pid) != 0) {
        log_s("im.elf mappings unavailable or process unavailable\n");
        return 1;
    }

    char memp[32];
    make_proc_path(memp, pid, "/mem");
    long fd = sc6(SYS_OPEN, (long)memp, 2, 0, 0, 0, 0);
    if (fd < 0 || gate_sites(fd, view, libobj)) {
        log_s("im.elf memory unavailable or original UI bytes differ\n");
        return 1;
    }

    if (prepare_ui_files())
        return 1;

    guard.pending_cnt++;
    guard.last_stage = 1;
    if (guard_save(&guard)) {
        log_s("could not save boot.guard before activation\n");
        return 1;
    }
    if (sc6(SYS_KILL, pid, 19, 0, 0, 0, 0))
        return 1;

    int frozen = 0, rc = 1;
    for (int i = 0; i < 30 && !frozen; i++) {
        frozen = all_threads_stopped(pid);
        if (!frozen)
            msleep(20);
    }
    int active = 0;
    if (frozen && !gate_sites(fd, view, libobj) && !init_catalog(digest) &&
        !install_ui(fd, view, libobj, preload)) {
        u32 sel = initial_view.saved_sel;
        if (!sc6(SYS_WRITE, ZVC_FD_APPLY, zvc_pack_adjust(initial_view.adjust[sel]), sel, 0, 0, 0)) {
            active = 1;
            guard.last_stage = 0xFFu;
            guard.pending_cnt = 0;
            u8 ready[4] = {1, 0, 0, 0};
            rc = guard_save(&guard) != 0 ||
                 journal_write(fd, preload + UI_SO_BINDING + offsetof(ZvcUiBinding, lcd_boot_ready),
                               ready, sizeof(ready));
        }
    }
    if (rc) {
        if (active && sc6(SYS_WRITE, ZVC_FD_APPLY,
                          zvc_pack_adjust(initial_view.adjust[0]), 0, 0, 0, 0))
            log_s("failed to restore kernel selection\n");
        if (rollback(fd)) {
            log_s("rollback could not be verified; UI is still stopped\n");
            return 2;
        }
        log_s("release installation failed\n");
    }
    if (sc6(SYS_KILL, pid, 18, 0, 0, 0, 0))
        return 2;
    log_s(rc ? "stock UI resumed\n" : "release active\n");
    return rc;
}

__attribute__((naked)) void _start(void) {
    __asm__ volatile(
        "bl main\n"
        "mov r7, #1\n"
        "svc 0\n"
    );
}
