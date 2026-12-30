/* Runs on the same UI thread as the existing custom LUT actions. */
#include "sd_update.h"
#include "pack_store.h"
#include "lcd_cal.h"
#include "flight_diag.h"
#include "menu_touch_loader.h"
#include "focus_bracket.h"
#include "osd_hud.h"
#include "lut_exif.h"
#include "dual_hud.h"
#include "../lut_view/zvc_lang.h"
#include "../fl4_kmod/de24_abi.h"

#define CALL PACK_CALL
#define SD_DIRECTORY (O_DIRECTORY | O_NOFOLLOW | O_NOATIME)
#define SD_MOUNT "/tmp/zvc-sd"
#define SD_DEVICE "/dev/mmca1"
#define CONFIG_TMP ZVC_CONFIG_PATH ".new"

__attribute__((visibility("hidden"))) ZvcUiBinding zvc_ui_binding = {ZVC_UI_ABI};

/* 7 = Simplified Chinese, 8 = Traditional Chinese, anything else -> English. */
static int ui_lang_mode(void)
{
    u32 fn = zvc_ui_binding.lang_mode;
    return fn ? ((int (*)(void))fn)() : -1;
}

/* Shared strings for the LUT selector and SD bundle picker. */
__attribute__((visibility("hidden")))
const char *zvc_sd_lang_text(u32 id)
{
    int mode = ui_lang_mode();
    if (id == ZVC_TXT_SD_TITLE)
        id = ZVC_TXT_MENU_SD;
    switch (id) {
#define PACK_TEXT(id, cn, tw, en) case ZVC_TXT_##id: return zvc_lang_pick(mode, cn, tw, en);
    ZVC_UI_STRINGS(PACK_TEXT)
#undef PACK_TEXT
    default:
        return "";
    }
}

static struct {
    u32 digest;
    int size;
    LvState next;
    uint8_t bytes[BUNDLE_MAX];
    uint8_t previous[BUNDLE_MAX];
} preview;

static int sd_mount_path(char path[256])
{
    /* A service may already have mounted mmca1. Only accept the SD
     * partition, never an eMMC /dev/mmcca* volume or an arbitrary mount. */
    char mounts[8192];
    int n = zvc_read_all(CALL(5, "/proc/mounts", 0, 0), (uint8_t *)mounts, sizeof(mounts));
    if (n < 0)
        return n;
    for (int start = 0, end = 0; end < n; start = ++end) {
        while (end < n && mounts[end] != '\n')
            end++;
        int field = start;
        while (field < end && mounts[field] != ' ')
            field++;
        u32 len = (u32)(field - start);
        if (!((len == sizeof(SD_DEVICE) - 1 && zvc_bytes_equal(mounts + start, SD_DEVICE, len)) ||
              (len == sizeof("/dev/mmca10p1") - 1 && zvc_bytes_equal(mounts + start, "/dev/mmca10p1", len))))
            continue;
        int first = ++field;
        while (field < end && mounts[field] != ' ' && mounts[field] != '\\')
            field++;
        if (field > first && field < end && mounts[field] == ' ' &&
            mounts[first] == '/' && field - first < 256) {
            zvc_copy(path, mounts + first, (u32)(field - first));
            path[field - first] = 0;
            return 1;
        }
        return -22;
    }
    return 0;
}

static u32 rd32(const uint8_t *p)
{
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static long pread_at(long fd, void *buf, u32 len, uint64_t off)
{
    /* ARM EABI _llseek(fd, hi, lo, &res, SEEK_SET=0) = syscall 140 */
    uint64_t res = 0;
    long r = pack_call(140, fd, (long)(off >> 32), (long)(off & 0xffffffffu), (long)&res, 0);
    if (r < 0)
        return r;
    u32 done = 0;
    while (done < len) {
        long n = CALL(3, fd, (uint8_t *)buf + done, len - done);
        if (n == -4) continue;
        if (n <= 0) return n < 0 ? n : (long)done;
        done += (u32)n;
    }
    return (long)done;
}

#define NAME_BYTES ZVC_PACK_NAME_BYTES

typedef char PackName[NAME_BYTES];
static PackName initial_names[ZVC_PACK_LIMIT];
static PackName *names;
static u32 name_capacity = ZVC_PACK_LIMIT, pack_count;
static char current_name[NAME_BYTES];
static int current_name_loaded;

const char *zvc_current_pack_label(void)
{
    if (!current_name_loaded) {
        zvc_active_name(current_name);
        current_name_loaded = 1;
    }
    return current_name;
}

static int same_name(const char *a, const char *b)
{
    while (*a && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

static int is_bundle(const char *name, uint64_t size)
{
    return size >= BUNDLE_HEADER + BUNDLE_ENTRY + 4 && size <= BUNDLE_MAX &&
           zvc_pack_name_valid(name);
}

static void *alloc_pages(u32 size)
{
    register long r0 __asm__("r0") = 0;
    register long r1 __asm__("r1") = size;
    register long r2 __asm__("r2") = 3;
    register long r3 __asm__("r3") = 0x22; /* MAP_PRIVATE | MAP_ANONYMOUS */
    register long r4 __asm__("r4") = -1;
    register long r5 __asm__("r5") = 0;
    register long r7 __asm__("r7") = 192; /* mmap2 */
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7) : "memory");
    return (u32)r0 >= (u32)-4095 ? 0 : (void *)r0;
}

static int add_pack(const char *name, int size)
{
    if (zvc_validate_pack(preview.bytes, size))
        return 0;
    if (pack_count == name_capacity) {
        if (name_capacity > 0x7fffffffu / (2u * sizeof(PackName)))
            return -12;
        PackName *bigger = alloc_pages(2u * name_capacity * sizeof(PackName));
        if (!bigger)
            return -12;
        zvc_copy(bigger, names, pack_count * sizeof(PackName));
        if (names != initial_names)
            CALL(91, names, name_capacity * sizeof(PackName), 0);
        names = bigger;
        name_capacity *= 2;
    }
    u32 i = pack_count;
    while (i && zvc_pack_compare(name, names[i - 1]) < 0)
        --i;
    if (i && same_name(name, names[i - 1]))
        return 0;
    for (u32 pos = pack_count++; pos > i; --pos) {
        zvc_copy(names[pos], names[pos - 1], zvc_name_length(names[pos - 1]) + 1);
    }
    zvc_copy(names[i], name, zvc_name_length(name) + 1);
    return 0;
}

typedef struct {
    uint64_t size, valid;
    u32 cluster;
    int dir, contiguous;
} ExfatEntry;

typedef struct {
    long fd;
    uint64_t fat, heap;
    u32 cluster_size, cluster_count;
} Exfat;

static int valid_cluster(const Exfat *fs, u32 n)
{
    return n >= 2 && n < 0xfffffff7u && n - 2 < fs->cluster_count;
}

static u32 advance_cluster(const Exfat *fs, u32 n, int contiguous)
{
    uint8_t raw[4];
    if (contiguous)
        return n + 1u;
    if (pread_at(fs->fd, raw, sizeof(raw), fs->fat + (uint64_t)n * 4u) != sizeof(raw))
        return 0;
    return rd32(raw);
}

static uint64_t cluster_offset(const Exfat *fs, u32 n)
{
    return fs->heap + (uint64_t)(n - 2u) * fs->cluster_size;
}

static int utf16_name(char name[NAME_BYTES], const uint16_t *units, u32 size)
{
    u32 out = 0;
    for (u32 i = 0; i < size; i++) {
        u32 ch = units[i];
        if (ch >= 0xd800 && ch <= 0xdbff) {
            if (++i == size || units[i] < 0xdc00 || units[i] > 0xdfff)
                return 0;
            ch = 0x10000u + ((ch - 0xd800u) << 10) + units[i] - 0xdc00u;
        } else if (ch < 32 || ch == 127 || ch == '/' || ch == '\\' ||
                   (ch >= 0xdc00 && ch <= 0xdfff)) {
            return 0;
        }
        if (ch < 128) {
            name[out++] = (char)ch;
            continue;
        }
        u32 n = ch < 0x800 ? 2 : ch < 0x10000 ? 3 : 4;
        name[out++] = (char)((0x100u - (1u << (8 - n))) | (ch >> (6 * (n - 1))));
        while (--n)
            name[out++] = (char)(0x80u | ((ch >> (6 * (n - 1))) & 63u));
    }
    name[out] = 0;
    return 1;
}

typedef int (*ExfatVisit)(const Exfat *, const ExfatEntry *, const char *, void *);

static int walk_exfat(const Exfat *fs, ExfatEntry dir, ExfatVisit visit, void *arg)
{
    uint8_t sector[512];
    uint16_t units[255];
    char name[NAME_BYTES];
    ExfatEntry entry;
    u32 state = 0, len = 0, got = 0, remain = 0;
    u32 n = dir.cluster;
    u32 checkpoint = n, window = 1, steps = 0;
    uint64_t left = dir.size;
    while (left && valid_cluster(fs, n)) {
        u32 bytes = left < fs->cluster_size ? (u32)left : fs->cluster_size;
        uint64_t base = cluster_offset(fs, n);
        for (u32 off = 0; off + sizeof(sector) <= bytes; off += sizeof(sector)) {
            if (pread_at(fs->fd, sector, sizeof(sector), base + off) != sizeof(sector))
                return -5;
            for (u32 e = 0; e < sizeof(sector); e += 32) {
                const uint8_t *p = sector + e;
                if (!p[0])
                    return 0;
                if (p[0] == 0x85) {
                    entry.dir = (p[4] & 0x10u) != 0;
                    remain = p[1];
                    state = remain >= 2 ? 1 : 0;
                } else if (p[0] == 0xc0 && state == 1) {
                    entry.contiguous = (p[1] & 2u) != 0;
                    len = p[3];
                    got = 0;
                    entry.cluster = rd32(p + 20);
                    entry.valid = rd32(p + 8) | (uint64_t)rd32(p + 12) << 32;
                    entry.size = rd32(p + 24) | (uint64_t)rd32(p + 28) << 32;
                    state = len && len <= (remain - 1) * 15 ? 2 : 0;
                } else if (p[0] == 0xc1 && state == 2) {
                    for (u32 i = 0; i < 15 && got < len; i++)
                        units[got++] = (uint16_t)(p[2 + 2*i] | (u32)p[3 + 2*i] << 8);
                    if (got == len) {
                        state = 0;
                        if (valid_cluster(fs, entry.cluster) && utf16_name(name, units, len)) {
                            int rc = visit(fs, &entry, name, arg);
                            if (rc)
                                return rc;
                        }
                    }
                } else {
                    state = 0;
                }
            }
        }
        left -= bytes;
        if (left) {
            n = advance_cluster(fs, n, dir.contiguous);
            if (n == checkpoint)
                return -5;
            if (++steps == window) {
                checkpoint = n;
                window <<= 1;
                steps = 0;
            }
        }
    }
    return 0;
}

static int find_zvc(const Exfat *fs, const ExfatEntry *entry, const char *name, void *out)
{
    (void)fs;
    if (!entry->dir || (name[0] | 32) != 'z' || (name[1] | 32) != 'v' || (name[2] | 32) != 'c' || name[3])
        return 0;
    zvc_copy(out, entry, sizeof(*entry));
    return 1;
}

static int visit_exfat_pack(const Exfat *fs, const ExfatEntry *entry, const char *name, void *arg)
{
    const char *selected = arg;
    if (entry->dir || entry->valid != entry->size || !is_bundle(name, entry->size))
        return 0;
    if (selected && !same_name(selected, name))
        return 0;
    u32 size = (u32)entry->size, done = 0, cluster = entry->cluster;
    while (done < size && valid_cluster(fs, cluster)) {
        u32 take = size - done;
        if (take > fs->cluster_size)
            take = fs->cluster_size;
        if (pread_at(fs->fd, preview.bytes + done, take, cluster_offset(fs, cluster)) != take)
            return selected ? -5 : 0;
        done += take;
        if (done < size)
            cluster = advance_cluster(fs, cluster, entry->contiguous);
    }
    if (selected)
        return done == size ? (int)size : -5;
    return done == size ? add_pack(name, (int)size) : 0;
}

static int read_raw_exfat(const char *selected)
{
    long fd = CALL(5, SD_DEVICE, 0, 0);
    if (fd < 0)
        return -19;
    uint8_t vbr[512];
    int rc = -5;
    if (pread_at(fd, vbr, sizeof(vbr), 0) != sizeof(vbr))
        goto done;
    rc = -19;
    if (!zvc_bytes_equal(vbr + 3, "EXFAT   ", 8))
        goto done;
    u32 bps = vbr[108], spc = vbr[109];
    rc = -22;
    if (bps < 9 || bps > 12 || bps + spc > 25)
        goto done;

    /* Keep offsets 64-bit, including for SDXC volumes. */
    uint64_t fat_sector = rd32(vbr + 80);
    if (vbr[110] == 2 && (vbr[106] & 1))
        fat_sector += rd32(vbr + 84);
    Exfat fs = {fd, fat_sector << bps, (uint64_t)rd32(vbr + 88) << bps,
                1u << (bps + spc), rd32(vbr + 92)};
    ExfatEntry root = {UINT64_MAX, UINT64_MAX, rd32(vbr + 96), 1, 0}, dir;
    rc = walk_exfat(&fs, root, find_zvc, &dir);
    if (rc > 0)
        rc = walk_exfat(&fs, dir, visit_exfat_pack, (void *)selected);
    if (!rc && selected)
        rc = -2;
done:
    CALL(6, fd, 0, 0);
    return rc;
}

static int scan_pack(long dir, const char *name, void *arg)
{
    if (arg && same_name(name, arg))
        return 0;
    return add_pack(name, zvc_read_pack(dir, name, preview.bytes));
}

static int read_sd_pack(long dir, const char *name)
{
    return zvc_read_all(zvc_open_relative(dir, name), preview.bytes, BUNDLE_MAX);
}

static int scan_sd_pack(long dir, const char *name, void *arg)
{
    (void)arg;
    return add_pack(name, read_sd_pack(dir, name));
}

static int mounted_bundle(const char *path, const char *selected)
{
    long root = CALL(5, path, SD_DIRECTORY, 0);
    if (root < 0)
        return (int)root;
    long dir = pack_call(322, root, (long)"ZVC", SD_DIRECTORY, 0, 0);
    CALL(6, root, 0, 0);
    if (dir < 0)
        return (int)dir;
    int rc = selected ? read_sd_pack(dir, selected) : zvc_walk_dir(dir, 0, scan_sd_pack, 0);
    CALL(6, dir, 0, 0);
    return rc;
}

static int sd_bundle(const char *selected)
{
    char path[256];
    int mounted = sd_mount_path(path);
    if (mounted)
        return mounted < 0 ? mounted : mounted_bundle(path, selected);
    int rc = read_raw_exfat(selected);
    if (rc != -19)
        return rc;
    rc = (int)CALL(39, SD_MOUNT, 0700, 0);
    if (rc == -17 && !CALL(40, SD_MOUNT, 0, 0))
        rc = (int)CALL(39, SD_MOUNT, 0700, 0);
    if (rc < 0)
        return rc;
    const long flags = 1 | 2 | 4 | 8 | 1024; /* ro,nosuid,nodev,noexec,noatime */
    rc = (int)pack_call(21, (long)SD_DEVICE, (long)SD_MOUNT, (long)"vfat", flags, (long)"utf8=1");
    if (!rc) {
        rc = mounted_bundle(SD_MOUNT, selected);
        if (CALL(52, SD_MOUNT, 2, 0))
            return -5;
    }
    CALL(40, SD_MOUNT, 0, 0);
    return rc;
}

static int sync_install(long dir)
{
    int rc = (int)CALL(118, dir, 0, 0);
    if (rc)
        return rc;
    /* syncfs on the internal setting filesystem only. An older kernel
     * without syncfs still gets file and parent directory fsync. */
    rc = (int)CALL(373, dir, 0, 0);
    return rc == -38 ? 0 : rc;
}

static long bridge(u32 fd, uintptr_t arg, u32 command)
{
    long rc;
    for (u32 i = 0; i < 16; i++) {
        rc = CALL(4, fd, arg, command);
        if (rc != -16)
            return rc;
        CALL(158, 0, 0, 0);
    }
    return rc;
}

static int restore_file(const char *path, const char *tmp, const void *bytes, int size)
{
    if (size != -2)
        return zvc_replace_file(path, tmp, bytes, (u32)size);
    int rc = (int)CALL(10, path, 0, 0);
    return rc == -2 ? 0 : rc;
}

static int activate(const char *name)
{
    long dir = CALL(5, ZVC_SETTINGS, O_DIRECTORY | O_NOFOLLOW, 0);
    if (dir < 0)
        return (int)dir;
    int old_size = zvc_read_all(CALL(5, ZVC_LOOK_PATH, O_NOFOLLOW, 0), preview.previous, BUNDLE_MAX);
    int rc = -22;
    if (old_size < (int)(BUNDLE_HEADER + 4))
        goto done;
    u32 old_crc = 0;
    if (zvc_bundle_digest(preview.previous, old_size, &old_crc))
        goto done;

    uint8_t old_config[sizeof(ZvcConfigState)];
    int old_config_size = zvc_read_all(CALL(5, ZVC_CONFIG_PATH, O_NOFOLLOW, 0),
                                      old_config, sizeof(old_config));
    if (old_config_size < 0 && old_config_size != -2) {
        rc = old_config_size;
        goto done;
    }
    LvState *next = &preview.next;
    next->shortcut_enabled = g_lv.shortcut_enabled;
    next->sharpness[0] = ZVC_SHARPNESS_NATIVE;
    next->native_sharpness = ZVC_SHARPNESS_NATIVE;
    zvc_restore_adjustments(next, 0, 0);
    u32 selected = g_lv.num_slots > 1 && g_lv.pack_fingerprint == next->pack_fingerprint
                 ? g_lv.saved_sel : zvc_recall_pack_selection(next);
    if (selected >= next->num_slots)
        selected = 0;
    next->saved_sel = next->preview_sel = selected;

    u32 count = next->num_slots - 1;
    rc = (int)bridge(ZVC_FD_CATALOG, old_crc, ZVC_CATALOG_HOT_BEGIN + count);
    if (rc)
        goto done;
    for (u32 i = 0; !rc && i < count; i++) {
        ZvcLookSlotPacket24 pkt;
        u32 packet_size = zvc_bundle_packet(preview.bytes, i, &pkt);
        rc = (int)bridge(ZVC_FD_LOAD, (uintptr_t)&pkt, packet_size);
    }
    if (!rc)
        rc = (int)bridge(ZVC_FD_CATALOG, zvc_pack_adjust(next->adjust[selected]),
                         ZVC_CATALOG_HOT_SELECT + selected);
    int wrote_pack = 0, wrote_config = 0, wrote_name = 0;
    if (!rc) {
        rc = zvc_replace_file(ZVC_LOOK_PATH, ZVC_LOOK_TMP, preview.bytes, (u32)preview.size);
        wrote_pack = !rc;
    }
    if (!rc) {
        rc = lv_save_config(selected, next);
        wrote_config = !rc;
    }
    if (!rc) {
        rc = zvc_write_active_name(name);
        wrote_name = !rc;
    }
    if (!rc)
        rc = sync_install(dir);
    if (!rc)
        rc = (int)bridge(ZVC_FD_CATALOG, preview.digest, ZVC_CATALOG_HOT_COMMIT);
    if (rc) {
        int failed = 0;
        if (wrote_name)
            failed |= zvc_write_active_name(zvc_current_pack_label()) != 0;
        if (wrote_config)
            failed |= restore_file(ZVC_CONFIG_PATH, CONFIG_TMP, old_config, old_config_size) != 0;
        if (wrote_pack)
            failed |= restore_file(ZVC_LOOK_PATH, ZVC_LOOK_TMP, preview.previous, old_size) != 0;
        failed |= sync_install(dir) != 0;
        failed |= bridge(ZVC_FD_CATALOG, 0, ZVC_CATALOG_HOT_ABORT) != 0;
        if (failed)
            rc = -117;
        goto done;
    }

    current_name_loaded = 1;
    zvc_copy(current_name, name, zvc_name_length(name) + 1);
    zvc_remember_pack_switch(&g_lv, next);
    zvc_copy(&g_lv, next, sizeof(g_lv));
    lv_sync_da_menu_sel(selected);
    zvc_restore_adjustments(next, 0, 1);

done:
    CALL(6, dir, 0, 0);
    return rc;
}

static int read_selection(long dir, const char *name)
{
    for (u32 i = 0; i < sizeof(preview.next); i++)
        ((uint8_t *)&preview.next)[i] = 0;
    preview.size = dir < 0 ? sd_bundle(name) : zvc_read_pack(dir, name, preview.bytes);
    if (preview.size < 0)
        return preview.size;
    int rc = zvc_parse_bundle(preview.bytes, preview.size, &preview.next, &preview.digest);
    return rc;
}

/* Capacity tracks valid packs only. Keep the prior file for hot-load rollback. */
static uint8_t prior_stored[BUNDLE_MAX];
static int count_pack(long dir, const char *name, void *arg)
{
    if (!zvc_validate_pack(prior_stored, zvc_read_pack(dir, name, prior_stored)))
        ++*(u32 *)arg;
    return 0;
}

#define STORE_FULL (-122) /* Distinct from the kernel's grid-buffer ENOSPC. */

static int import_pack(long dir, const char *name, u32 *count, int make_active)
{
    int rc = read_selection(-1, name);
    if (rc)
        return rc;
    int size = zvc_read_pack(dir, name, prior_stored);
    int new_pack = zvc_validate_pack(prior_stored, size) != 0;
    if (new_pack && *count >= ZVC_PACK_LIMIT)
        return STORE_FULL;
    if (size < 0 && size != -2)
        return size;
    rc = zvc_write_pack(name, preview.bytes, (u32)preview.size);
    if (rc)
        return rc;
    rc = zvc_sync_directory(ZVC_PACK_DIR);
    if (!rc && (make_active || !zvc_current_pack_label()[0] ||
                same_name(name, zvc_current_pack_label())))
        rc = activate(name);
    if (rc) {
        int undo = size == -2 ? zvc_delete_pack(name) : zvc_write_pack(name, prior_stored, (u32)size);
        if (undo || zvc_sync_directory(ZVC_PACK_DIR))
            rc = -117;
    } else {
        *count += (u32)new_pack;
    }
    return rc;
}

/* Native level-two radio buttons for the Custom LUT switches. */
typedef struct MenuNode {
    uintptr_t *vtable;
    struct MenuNode **children;
    i32 child_count;
    void *props;
    struct MenuNode *parent;
    u32 depth, selected, index, resource, state;
} MenuNode;

_Static_assert(sizeof(MenuNode) == 0x28, "DA node ABI");

static uintptr_t shortcut_vtable[72], shortcut_option_vtable[72];
static MenuNode shortcut_items[2], shortcut_marker, *shortcut_children[2];
typedef struct {
    MenuNode row, items[2], marker, *children[2];
} LcdRadio;
static LcdRadio lcd_switch, lcd_reset, touch_switch, dual_hud_switch, dexp_cont_switch, fb_ael_switch, fb_ret_switch, exif_switch;
static MenuNode *page1_rows[5];

/* ---- Hardware Double Exposure (zvc_fl4.ko de24_engine + in-process libmpr.so hook) ---- */
#define DEXP_CFG_PATH "/setting/zvc/dexp.cfg"
static u32 de24_hooked;
static u32 dexp_cfg_loaded;
static u32 dexp_cfg_synced;
static u32 dexp_saved_mode = DE24_MODE_MEAN;
static u32 dexp_saved_cont;

static void dexp_load_cfg(void)
{
    if (dexp_cfg_loaded)
        return;
    dexp_saved_mode = DE24_MODE_MEAN;
    dexp_saved_cont = 0u;
    uint8_t buf[16];
    int n = zvc_read_all(CALL(5, DEXP_CFG_PATH, O_NOFOLLOW | O_NONBLOCK, 0), buf, sizeof(buf));
    if (n == 8 && buf[0] == 'm' && buf[1] == '=' && buf[3] == '\n' &&
        buf[4] == 'c' && buf[5] == '=' && buf[7] == '\n' &&
        buf[2] >= '0' && buf[2] <= '9' && buf[6] >= '0' && buf[6] <= '9') {
        u32 m = (u32)(buf[2] - '0');
        u32 c = (u32)(buf[6] - '0');
        if (m < DE24_MODE_COUNT)
            dexp_saved_mode = m;
        if (c <= 1u)
            dexp_saved_cont = c;
    }
    dexp_cfg_loaded = 1u;
}

static int dexp_save_cfg(u32 mode, u32 cont)
{
    if (mode >= DE24_MODE_COUNT)
        return -22;
    cont = cont ? 1u : 0u;
    char cfg[8] = {
        'm', '=', (char)('0' + mode), '\n',
        'c', '=', (char)('0' + cont), '\n',
    };
    if (zvc_replace_file(DEXP_CFG_PATH, DEXP_CFG_PATH ".tmp", cfg, sizeof(cfg)))
        return -1;
    int sync_rc = zvc_sync_directory(ZVC_SETTINGS);
    dexp_saved_mode = mode;
    dexp_saved_cont = cont;
    dexp_cfg_loaded = 1u;
    return sync_rc ? -1 : 0;
}

static void dexp_sync_cfg(void)
{
    dexp_load_cfg();
    if (dexp_cfg_synced)
        return;
    long r1 = CALL(4, ZVC_FD_DE24_CTRL, dexp_saved_mode, DE24_CMD_SET_MODE);
    long r2 = CALL(4, ZVC_FD_DE24_CTRL, dexp_saved_cont, DE24_CMD_SET_CONT);
    if (r1 >= 0 && r2 >= 0)
        dexp_cfg_synced = 1u;
}

static int de24_query_state(u32 *out_state)
{
    dexp_sync_cfg();
    long rc = CALL(4, ZVC_FD_DE24_CTRL, 0, DE24_CMD_GET_STATE);
    if (rc < 0)
        return (int)rc;
    if (out_state)
        *out_state = (u32)rc;
    return 0;
}

static u32 de24_state(void)
{
    u32 st = 0u;
    return de24_query_state(&st) == 0 ? st : 0u;
}

static int de24_ctrl(u32 cmd, u32 arg)
{
    if (cmd == DE24_CMD_START)
        dexp_sync_cfg();
    long rc = CALL(4, ZVC_FD_DE24_CTRL, arg, cmd);
    return rc < 0 ? (int)rc : 0;
}

/* Cancel Double Exposure and verify kernel state is BOTH disarmed AND completely drained
 * (never let a failed CANCEL followed by armed==0 bypass draining/busy confirmation). */
static int de24_disarm_confirmed(void)
{
    struct { long sec; long nsec; } ts = { 0, 20000000L };
    int cancel_failed = 0;
    /* Cap UI-thread cancel attempts to 2 (~1s worst-case) so a stuck hardware op
     * shows the Caution dialog instead of freezing Sony's main UI thread for ~9s. */
    for (u32 attempt = 0u; attempt < 2u; attempt++) {
        u32 st = 0u;
        int qrc = de24_query_state(&st);
        if (qrc == -38 && !cancel_failed) {
            /* ENOSYS only: DE24 kernel ABI absent in stub/offline test environment. */
            zvc_osd_hud_set_de24_watch(0);
            return 0;
        }
        if (qrc == 0 && !cancel_failed && !(st & (DE24_ST_ARMED | DE24_ST_BUSY))) {
            zvc_osd_hud_set_de24_watch(0);
            return 0;
        }
        if (qrc == 0) {
            if (de24_ctrl(DE24_CMD_CANCEL, 0) == 0) {
                u32 st2 = 0u;
                if (de24_query_state(&st2) == 0 && !(st2 & (DE24_ST_ARMED | DE24_ST_BUSY))) {
                    zvc_osd_hud_set_de24_watch(0);
                    return 0;
                }
            }
            cancel_failed = 1;
        }
        CALL(162, &ts, 0, 0);
    }
    return -16;
}

static int de24_ensure_hook(void)
{
    if (de24_hooked)
        return 0;
    char maps[8192];
    int fd = (int)CALL(5, "/proc/self/maps", 0, 0);
    if (fd < 0)
        return -1;
    u32 base = 0u;
    int lpos = 0;
    char line[256];
    for (;;) {
        long n = CALL(3, fd, maps, sizeof(maps));
        if (n <= 0) break;
        for (long i = 0; i < n; i++) {
            char c = maps[i];
            if (c == '\n') {
                line[lpos] = 0;
                /* Match r-xp mapping of libmpr.so */
                int has_mpr = 0, has_rx = 0;
                for (int k = 0; k + 9 <= lpos; k++) {
                    if (zvc_bytes_equal(line + k, "libmpr.so", 9)) has_mpr = 1;
                    if (k + 4 <= lpos && zvc_bytes_equal(line + k, "r-xp", 4)) has_rx = 1;
                }
                if (has_mpr && has_rx) {
                    u32 v = 0u;
                    for (int k = 0; k < lpos; k++) {
                        char h = line[k];
                        if (h >= '0' && h <= '9') v = (v << 4) | (u32)(h - '0');
                        else if (h >= 'a' && h <= 'f') v = (v << 4) | (u32)(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') v = (v << 4) | (u32)(h - 'A' + 10);
                        else break;
                    }
                    if (v >= 0x01000000u) { base = v; break; }
                }
                lpos = 0;
            } else if (lpos < (int)sizeof(line) - 1) {
                line[lpos++] = c;
            }
        }
        if (base) break;
    }
    CALL(6, fd, 0, 0);
    if (!base)
        return -2;

    const u32 off_site   = 0x008a5accu;
    const u32 off_resume = 0x008a5ad5u;
    const u32 off_cave   = 0x00999100u;
    volatile u32 *site = (volatile u32 *)(uintptr_t)(base + off_site);
    volatile u32 *cave = (volatile u32 *)(uintptr_t)(base + off_cave);
    if (site[0] == 0xf000f8dfu && site[1] == (base + off_cave)) {
        de24_hooked = 1u;
        return 0;
    }
    if (site[0] != 0xb082b5b0u || site[1] != 0x4604af00u || cave[0] != 0u)
        return -3;

    /* mprotect cave RWX, write 52-byte ARM trampoline, flush I-cache, restore RX */
    u32 cave_pg = (base + off_cave) & ~0xfffu;
    if (CALL(125, cave_pg, 0x1000u, 7u) != 0)
        return -4;
    static const u32 tramp_body[12] = {
        0xe92d508fu, /* push {r0, r1, r2, r3, r7, r12, lr} */
        0xe3070e60u, /* movw r0, #0x7e60 */
        0xe1a01002u, /* mov  r1, r2 (MPR::StillInfo *info) */
        0xe3a02c01u, /* mov  r2, #0x100 */
        0xe3a07004u, /* mov  r7, #4 (__NR_write) */
        0xef000000u, /* svc  #0 */
        0xe8bd508fu, /* pop  {r0, r1, r2, r3, r7, r12, lr} */
        0xe92d40b0u, /* push {r4, r5, r7, lr} */
        0xe24dd008u, /* sub  sp, sp, #8 */
        0xe1a0700du, /* mov  r7, sp */
        0xe1a04000u, /* mov  r4, r0 */
        0xe51ff004u  /* ldr  pc, [pc, #-4] */
    };
    for (u32 i = 0; i < 12u; i++) cave[i] = tramp_body[i];
    cave[12] = base + off_resume;
    CALL(0x0f0002, base + off_cave, base + off_cave + 52u, 0);
    CALL(125, cave_pg, 0x1000u, 5u);

    /* mprotect site RWX, patch 8-byte jump -> cave, flush I-cache, restore RX */
    u32 site_pg = (base + off_site) & ~0xfffu;
    if (CALL(125, site_pg, 0x1000u, 7u) != 0)
        return -5;
    site[0] = 0xf000f8dfu;
    site[1] = base + off_cave;
    CALL(0x0f0002, base + off_site, base + off_site + 8u, 0);
    CALL(125, site_pg, 0x1000u, 5u);
    de24_hooked = 1u;
    return 0;
}

/* Display order of the 7 official SA6 blend modes (Mean first as default) */
static const u32 dexp_mode_order[DE24_MODE_COUNT] = {
    DE24_MODE_MEAN, DE24_MODE_ADD, DE24_MODE_LIGHTEN, DE24_MODE_DARKEN,
    DE24_MODE_SCREEN, DE24_MODE_MULTIPLY, DE24_MODE_WEIGHT_MEAN
};

static u32 dexp_mode_text_id(u32 mode)
{
    switch (mode) {
    case DE24_MODE_ADD:         return ZVC_TXT_DEXP_M_ADD;
    case DE24_MODE_MEAN:        return ZVC_TXT_DEXP_M_MEAN;
    case DE24_MODE_LIGHTEN:     return ZVC_TXT_DEXP_M_LIGHTEN;
    case DE24_MODE_DARKEN:      return ZVC_TXT_DEXP_M_DARKEN;
    case DE24_MODE_SCREEN:      return ZVC_TXT_DEXP_M_SCREEN;
    case DE24_MODE_MULTIPLY:    return ZVC_TXT_DEXP_M_MULTIPLY;
    case DE24_MODE_WEIGHT_MEAN: return ZVC_TXT_DEXP_M_WEIGHT;
    default:                    return ZVC_TXT_DEXP_M_MEAN;
    }
}

static void lcd_radio_confirmed(u32 view, LcdRadio *radio, const MenuNode *item);

static LcdRadio *lcd_radio(const MenuNode *row)
{
    if (row == &lcd_switch.row)
        return &lcd_switch;
    if (row == &touch_switch.row)
        return &touch_switch;
    if (row == &dual_hud_switch.row)
        return &dual_hud_switch;
    if (row == &dexp_cont_switch.row)
        return &dexp_cont_switch;
    if (row == &fb_ael_switch.row)
        return &fb_ael_switch;
    if (row == &fb_ret_switch.row)
        return &fb_ret_switch;
    if (row == &exif_switch.row)
        return &exif_switch;
    return row == &lcd_reset.row ? &lcd_reset : 0;
}

static int child_int(MenuNode *row, i32 index, i32 prop, i32 *out)
{
    if (index < 1 || index > row->child_count || (prop != 11 && prop != 12))
        return 0;
    *out = 0;
    return 1;
}

static int shortcut_child_resid(MenuNode *row, i32 index, i32 prop, u32 *out)
{
    if (index < 1 || index > row->child_count || (prop != 0 && prop != 35))
        return 0;
    *out = index == 1 ? ZVC_SWITCH_OFF_RESID : ZVC_SWITCH_ON_RESID;
    return 1;
}

static int shortcut_current_marker(MenuNode *row, MenuNode **out)
{
    LcdRadio *radio = lcd_radio(row);
    *out = radio ? &radio->marker : &shortcut_marker;
    return 1;
}

static int shortcut_row_int(MenuNode *row, i32 prop, i32 *out)
{
    (void)row;
    if (prop != 11 && prop != 12)
        return 0;
    *out = prop == 11 ? 2 : 0;
    return 1;
}

static int shortcut_row_resid(MenuNode *row, i32 prop, u32 *out)
{
    (void)row;
    if (prop != 0 && prop != 2)
        return 0;
    *out = 0x0204E0DEu; /* Native Custom title until the renderer replaces it. */
    return 1;
}

static int shortcut_option_resid(MenuNode *item, i32 prop, u32 *out)
{
    if (item == &lcd_switch.marker && (prop == 0 || prop == 2)) {
        *out = zvc_lcd_settings()->enabled ? ZVC_SWITCH_ON_RESID : ZVC_SWITCH_OFF_RESID;
        return 1;
    }
    if ((item == &shortcut_marker || item == &lcd_reset.marker) && (prop == 0 || prop == 2)) {
        *out = ZVC_SHORTCUT_VALUE_RESID;
        return 1;
    }
    return shortcut_child_resid(item->parent, (i32)item->index, prop, out);
}

static void sync_switch_popup(MenuNode *row, u32 enabled)
{
    row->selected = enabled + 1u;
    for (u32 i = 0; i < 2; i++)
        row->children[i]->state = i == enabled ? 2u : 1u;
}

static void init_switch_popup(MenuNode *row, MenuNode *page, u32 index,
                              MenuNode *items, MenuNode **children, u32 enabled)
{
    *row = (MenuNode){shortcut_vtable, children, 2, page->props, page, 4, 1, index, index, 1};
    for (u32 i = 0; i < 2; i++) {
        u32 option = i + 1;
        items[i] = (MenuNode){shortcut_option_vtable, 0, 0, page->props, row, 5, 1, option, option, 1};
        children[i] = &items[i];
    }
    sync_switch_popup(row, enabled);
}

void zvc_sd_shortcut_init(MenuNode *row, MenuNode *page)
{
    zvc_copy(shortcut_vtable, page->vtable, sizeof(shortcut_vtable));
    zvc_copy(shortcut_option_vtable, page->vtable, sizeof(shortcut_option_vtable));
    shortcut_vtable[10] = (uintptr_t)shortcut_current_marker;
    shortcut_vtable[23] = (uintptr_t)shortcut_row_int;
    shortcut_vtable[25] = (uintptr_t)child_int;
    shortcut_vtable[32] = (uintptr_t)shortcut_row_resid;
    shortcut_vtable[34] = (uintptr_t)shortcut_child_resid;
    shortcut_option_vtable[32] = (uintptr_t)shortcut_option_resid;
    shortcut_marker = (MenuNode){shortcut_option_vtable, 0, 0, page->props, row, 5, 1, 0, 0, 1};
    init_switch_popup(row, page, 4, shortcut_items, shortcut_children, g_lv.shortcut_enabled);
}

int zvc_sd_enter(u32 menu, u32 leaf, u32 ctx)
{
    const ZvcUiBinding *b = &zvc_ui_binding;
    if (ctx == b->da_ctx) {
        LcdRadio *radio = lcd_radio((MenuNode *)leaf);
        if (radio) {
            u32 state = radio == &lcd_switch ? zvc_lcd_settings()->enabled :
                        radio == &touch_switch ? (u32)zvc_menu_touch_enabled() :
                        radio == &dual_hud_switch ? (u32)zvc_dual_hud_enabled() :
                        radio == &dexp_cont_switch ? ((de24_state() & DE24_ST_CONT) ? 1u : 0u) :
                        radio == &fb_ael_switch ? (zvc_fb_config()->ael_lock ? 1u : 0u) :
                        radio == &fb_ret_switch ? (zvc_fb_config()->return_origin ? 1u : 0u) :
                        radio == &exif_switch ? (u32)zvc_lut_exif_enabled() : 0;
            sync_switch_popup(&radio->row, state);
            /* Both firmware versions take a one-based option here. ENTER
             * reads the tab's confirmation index, not the popup highlight. */
            static const unsigned char update_index[] = {
                0x80, 0xb5, 0x01, 0x39, 0x00, 0xaf, 0xc0, 0xf8, 0xfc, 0x11, 0x80, 0xbd
            };
            uintptr_t fn = b->view_base + 0x862124u;
            if (menu && zvc_bytes_equal((const void *)fn, update_index, sizeof(update_index)))
                ((void (*)(u32, int))(fn | 1u))(menu, radio->row.selected);
            return -1;
        }
        if (leaf == b->shortcut_row) {
            sync_switch_popup((MenuNode *)leaf, g_lv.shortcut_enabled);
            return -1;
        }
        if (leaf == b->sd_row || leaf == b->manage_row)
            return 0;
    }
    return lv_before_enter(menu, leaf, ctx);
}

static void set_text(u32 label, const char *text)
{
    ((void (*)(u32, const char *))(zvc_ui_binding.libobj_base + 0x11573Fu))(label, text);
}

void zvc_sd_draw(u32 popup, u32 label, const u32 *resid)
{
    const ZvcUiBinding *b = &zvc_ui_binding;
    ((void (*)(u32, u32, const u32 *))(b->view_base + 0x88CDC5u))(popup, label, resid);
    u32 row = *(const u32 *)(popup + 0x6490u);
    LcdRadio *radio = lcd_radio((MenuNode *)row);
    if (radio) {
        int reset = radio == &lcd_reset;
        u32 title = reset ? ZVC_TXT_LCD_RESET :
                    radio == &touch_switch ? ZVC_TXT_MENU_TOUCH :
                    radio == &dual_hud_switch ? ZVC_TXT_DUAL_HUD :
                    radio == &dexp_cont_switch ? ZVC_TXT_DEXP_CONT :
                    radio == &fb_ael_switch ? ZVC_TXT_FB_AEL :
                    radio == &fb_ret_switch ? ZVC_TXT_FB_RETURN :
                    radio == &exif_switch ? ZVC_TXT_LUT_EXIF : ZVC_TXT_LCD;
        set_text(popup + 0x60D8u, zvc_sd_lang_text(title));
        if (*resid == ZVC_SWITCH_OFF_RESID || *resid == ZVC_SWITCH_ON_RESID) {
            u32 text = *resid == ZVC_SWITCH_ON_RESID ?
                       (reset ? ZVC_TXT_LCD_CONFIRM : ZVC_TXT_LCD_ON) :
                       (reset ? ZVC_TXT_CANCEL : ZVC_TXT_LCD_OFF);
            set_text(label, zvc_sd_lang_text(text));
        }
    } else if (b->shortcut_row && row == b->shortcut_row) {
        set_text(popup + 0x60D8u, zvc_sd_lang_text(ZVC_TXT_LUT_SHORTCUT));
        if (*resid == ZVC_SWITCH_ON_RESID)
            set_text(label, zvc_sd_lang_text(ZVC_TXT_KEY_LUT_ON));
    }
}

int zvc_sd_confirm(u32 view, MenuNode *row, MenuNode *item)
{
    const ZvcUiBinding *b = &zvc_ui_binding;
    LcdRadio *radio = lcd_radio(row);
    if (radio) {
        lcd_radio_confirmed(view, radio, item);
        return 0;
    }
    if ((u32)row != b->shortcut_row)
        return ((int (*)(u32, MenuNode *, MenuNode *))(b->view_base + 0x301D4Fu))(view, row, item);
    if (item && item->parent == row && item->index >= 1 && item->index <= 2 &&
        row->children[item->index - 1] == item) {
        u32 previous = g_lv.shortcut_enabled;
        g_lv.shortcut_enabled = item->index - 1u;
        if (previous != g_lv.shortcut_enabled) {
            int rc = lv_save_config(g_lv.saved_sel, &g_lv);
            if (rc) {
                g_lv.shortcut_enabled = previous;
                g_lv.last_error = rc;
            }
        }
        sync_switch_popup(row, g_lv.shortcut_enabled);
    }
    ((void (*)(u32))(b->view_base + 0x2F43F5u))(view);
    return 0;
}

/* PAS_MenuListTab and its owning ViewSettingMenu fields used by the native
 * Action, setRoot, position update and redraw paths. */
#define MENU_ACTION_OK 1u
#define MENU_ACTION_RIGHT 4u
#define MENU_ACTION_LEFT 5u
#define MENU_ACTION_BACK 15u
#define VIEW_LIST_MODE 0x164u
#define VIEW_SETTING_ROOT 0x1B8u
#define MENU_WIDGET_ID 0xA056F604u
#define MENU_ROOT 0x186ACu
#define MENU_TAB_FOCUS 0x1D8u
#define MENU_TITLE_LABEL 0x5470u
#define MENU_PAGE_LABEL 0x77E8u
#define MENU_PAGE_COUNT_LABEL 0x7B80u
#define MENU_LEFT_ARROW 0x7F18u
#define MENU_RIGHT_ARROW 0x8138u
#define MENU_FIRST_BUTTON 0x9350u
#define MENU_BUTTON_STRIDE 0x1118u
#define BUTTON_NAME_LABEL 0x7C8u
#define BUTTON_VALUE_LABEL 0xB60u
#define LABEL_POS_X 0x4Cu
#define LABEL_WIDTH 0x164u
#define LABEL_HEIGHT 0x168u
#define MENU_ROWS 6u

enum PackPage {
    ROOT, MANAGE, IMPORT, DELETE_LIST, DELETE_CONFIRM, NOTICE, LCD,
    LCD_PRESETS, LCD_TARGET, LCD_SYNC, ZOOM, ZOOM_PICK,
    TOOLS, DEXP, DEXP_MODE, FB, FB_MODE_PICK, FB_STEP_PICK, FB_SHOTS_PICK, FB_ORDER_PICK, FB_INTV_PICK, FB_ADV
};
enum RowAction {
    PACK, IMPORT_ALL, DELETE, CANCEL, CONFIRM, ACK, LCD_TOGGLE, LCD_EDIT, LCD_OPEN,
    LCD_PICK_PRESET, LCD_APPLY, LCD_EXECUTE, LCD_RESET, MENU_TOUCH, DUAL_HUD, VERSION_INFO, ZOOM_OPEN, ZOOM_SET,
    TOOLS_OPEN_DEXP, TOOLS_OPEN_FB,
    DEXP_TOGGLE, DEXP_OPEN_MODE, DEXP_SET_MODE, DEXP_CONT,
    FB_TOGGLE, FB_OPEN_MODE, FB_SET_MODE, FB_PICK_RANGE, FB_OPEN_ADV,
    FB_OPEN_STEP, FB_SET_STEP, FB_OPEN_SHOTS, FB_SET_SHOTS,
    FB_OPEN_ORDER, FB_SET_ORDER, FB_OPEN_INTV, FB_SET_INTV, FB_AEL, FB_RETURN
};

typedef struct {
    enum PackPage page;
    u32 slice, cursor;
} PageFrame;

typedef struct {
    enum RowAction action;
    u32 index, text_id;
} PackRow;

typedef struct {
    float width, height;
} LabelSize;

static struct {
    u32 view, menu, depth;
    MenuNode *page, **root_rows;
    i32 root_count, root_cursor;
    PageFrame frames[4]; /* Manage, delete list, confirmation, optional error. */
    MenuNode nodes[MENU_ROWS], *children[MENU_ROWS];
    PackRow rows[MENU_ROWS];
    LabelSize widths[MENU_ROWS];
    u32 widened, row_count, page_count, notice_id, notice_count;
    u32 lcd_preset, zoom_side;
    char delete_name[NAME_BYTES];
} browser;

static char count_text[96];
static u32 restore_lcd, restore_menu, restore_cursor;

static void enter_pages(u32 view, u32 menu, MenuNode *page, enum PackPage entry);
static void prepare_page(void);

static const char *format_count(u32 id, u32 count)
{
    const char *text = zvc_sd_lang_text(id);
    char digits[10], *dest = count_text;
    u32 n = 0;
    do {
        u32 q = count / 10u;
        digits[n++] = (char)('0' + count - q * 10u);
        count = q;
    } while (count);
    while (*text && *text != '%')
        *dest++ = *text++;
    while (n)
        *dest++ = digits[--n];
    if (*text)
        text += 2; /* The language table uses a single %u. */
    while ((*dest++ = *text++))
        ;
    return count_text;
}

static int scan_internal(const char *excluded)
{
    long dir = zvc_open_pack_store(0);
    if (dir < 0)
        return dir == -2 ? 0 : (int)dir;
    int rc = zvc_walk_dir(dir, 1, scan_pack, (void *)excluded);
    CALL(6, dir, 0, 0);
    if (pack_count > ZVC_PACK_LIMIT) {
        for (u32 i = ZVC_PACK_LIMIT; i < pack_count; i++)
            if (same_name(names[i], zvc_current_pack_label())) {
                zvc_copy(names[ZVC_PACK_LIMIT - 1], names[i], zvc_name_length(names[i]) + 1);
                break;
            }
        pack_count = ZVC_PACK_LIMIT;
    }
    return rc;
}

static int scan_page(enum PackPage page)
{
    if (!names)
        names = initial_names;
    pack_count = 0;
    int rc = page == IMPORT ? sd_bundle(0) :
             scan_internal(page == DELETE_LIST ? zvc_current_pack_label() : 0);
    if (rc)
        pack_count = 0;
    return rc;
}

static MenuNode *pack_page(void)
{
    MenuNode *manage = (MenuNode *)zvc_ui_binding.manage_row;
    return manage ? manage->parent : 0;
}

static MenuNode *menu_root(u32 menu)
{
    return menu ? *(MenuNode **)(menu + MENU_ROOT) : 0;
}

static u32 menu_widget(u32 view)
{
    u32 base = zvc_ui_binding.view_base;
    if (!view || !base)
        return 0;
    u32 menu = ((u32 (*)(u32, u32))(base + 0x186DB0u))(view, MENU_WIDGET_ID);
    if (!menu)
        return 0;
    return ((u32 (*)(u32))(base + 0x18DA6Cu))(menu);
}

/* Only the array installed by payload_before_set_root has a known seventh
 * slot. Never probe past the end of an independent six-tab stock array. */
static MenuNode **mounted_tabs;
/* The payload builds this row array once. Virtual lists use another array. */
static MenuNode **mounted_rows;
static i32 mounted_row_count;

static int mounted_root(MenuNode *root, MenuNode *page)
{
    if (!root || !page || !page->parent || root != page->parent->parent ||
        !mounted_tabs || root->children != mounted_tabs || mounted_tabs[6] != page->parent)
        return 0;
    if (root->child_count == 6)
        root->child_count = 7;
    return root->child_count == 7;
}

static int is_custom_tab(MenuNode *root, MenuNode *page)
{
    if (!mounted_root(root, page) || root->selected != 7 || !root->vtable || !root->vtable[10])
        return 0;
    MenuNode *tab = 0;
    ((int (*)(MenuNode *, MenuNode **))root->vtable[10])(root, &tab);
    return tab == page->parent;
}

static u32 row_label(u32 menu, u32 row)
{
    return menu + MENU_FIRST_BUTTON + row * MENU_BUTTON_STRIDE + BUTTON_NAME_LABEL;
}

static void set_label_size(u32 label, float width, float height)
{
    ((void (*)(u32, float, float))(zvc_ui_binding.libobj_base + 0x1161F1u))(label, width, height);
}

static void restore_row_widths(void)
{
    for (u32 i = 0; i < MENU_ROWS; i++)
        if (browser.widened & (1u << i))
            set_label_size(row_label(browser.menu, i), browser.widths[i].width, browser.widths[i].height);
    browser.widened = 0;
}

static void size_rows(u32 menu, float right_reserve)
{
    for (u32 i = 0; i < MENU_ROWS; i++) {
        u32 label = row_label(menu, i);
        LabelSize *size = &browser.widths[i];
        size->width = *(const float *)(label + LABEL_WIDTH);
        size->height = *(const float *)(label + LABEL_HEIGHT);
        u32 value = label + BUTTON_VALUE_LABEL - BUTTON_NAME_LABEL;
        float width = *(const float *)(value + LABEL_POS_X) - *(const float *)(label + LABEL_POS_X)
                      + *(const float *)(value + LABEL_WIDTH) - right_reserve;
        if (width > size->width && width <= 720.0f && size->height > 0) {
            set_label_size(label, width, size->height);
            browser.widened |= 1u << i;
        }
    }
}

static void reset_pages(int restore_labels)
{
    if (!browser.depth)
        return;
    if (browser.page->children == browser.children) {
        browser.page->children = browser.root_rows;
        browser.page->child_count = browser.root_count;
        browser.page->selected = browser.root_cursor;
    }
    if (restore_labels)
        restore_row_widths();
    browser.depth = browser.widened = 0;
    browser.view = browser.menu = browser.row_count = browser.page_count = 0;
    browser.page = 0;
    browser.root_rows = 0;
}

static void remember_lcd_page(void)
{
    enum PackPage p0 = browser.frames[0].page;
    if ((p0 != LCD && p0 != DEXP && p0 != FB && p0 != ZOOM) ||
        browser.page->children != browser.children)
        return;
    restore_menu = 0;
    restore_lcd = p0 == FB ? 4u : p0 == DEXP ? 3u : p0 == ZOOM ? 2u : 1u;
    restore_cursor = browser.depth == 1 ? browser.page->selected - 1 : browser.frames[0].cursor;
}

static u32 lcd_model_plt(u32 offset)
{
    u32 address = zvc_ui_binding.view_base + offset;
    return address + (*(const u32 *)address == 0x46C04778u ? 4u : 0u);
}

static int lcd_model_value(u32 view, unsigned info, u32 key)
{
    u32 list[8];
    for (unsigned i = 0; i < 8; ++i)
        ((volatile u32 *)list)[i] = 0;
    ((void (*)(u32 *, u32))lcd_model_plt(0x18C020u))(list, 0);
    int value = ZVC_LCD_QUERY_FAILED;
    u32 query = zvc_ui_binding.view_base + 0x6C90F3u;
    int rc = view ? ((int (*)(u32, int, unsigned, u32 *, u32))lcd_model_plt(0x18DB70u))(view, 6, info, list, 0) :
                    ((int (*)(int, unsigned, u32 *, u32))query)(6, info, list, 0);
    if (rc) {
        const int *param = ((const int *(*)(u32 *, u32, u32))lcd_model_plt(0x18EAB4u))(list, key, 1);
        value = !param ? ZVC_LCD_NO_PARAM : param[4] < 0 ? ZVC_LCD_BAD_VALUE : param[4];
    }
    ((void (*)(u32 *))lcd_model_plt(0x18B880u))(list);
    return value;
}

static int lcd_read_level(u32 view)
{
    u32 base = zvc_ui_binding.view_base;
    if (!base || (!view && (*(const uint16_t *)(base + 0x6C90F2u) != 0xE92Du ||
                            *(const uint16_t *)(base + 0x6C90F4u) != 0x41F0u)))
        return ZVC_LCD_NO_MODEL;
    if (lcd_model_value(view, 31, 0x12006010u) > 0)
        return ZVC_LCD_LEVELS - 1;
    int manual = lcd_model_value(view, 10, 0x12006011u);
    return manual >= (int)ZVC_LCD_LEVELS - 1 ? ZVC_LCD_BAD_VALUE : manual;
}

int zvc_sd_read_lcd_level(void)
{
    return lcd_read_level(0);
}

static int dexp_model_value(int model, unsigned info, u32 key)
{
    u32 list[8];
    for (unsigned i = 0; i < 8; ++i)
        ((volatile u32 *)list)[i] = 0;
    ((void (*)(u32 *, u32))lcd_model_plt(0x18C020u))(list, 0);
    int value = -1;
    int rc = ((int (*)(int, unsigned, u32 *, u32))lcd_model_plt(0x18B88Cu))(model, info, list, 0);
    if (rc) {
        const int *param = ((const int *(*)(u32 *, u32, u32))lcd_model_plt(0x18EAB4u))(list, key, 1);
        if (param)
            value = param[4];
    }
    ((void (*)(u32 *))lcd_model_plt(0x18B880u))(list);
    return value;
}

static u32 dexp_caution_txt_id;
static u32 dexp_caution_hooked;

/* Exact string resource ID for Sony Caution 0x0a45 ("This function is currently disabled.")
 * verified on FW 2.02 & 2.03: m_caution2RsrcIdTbl[0x0a45] -> rsrc 0x6e -> 0x0204E31D.
 * Filtering on this exact res_id prevents unrelated menu/header PAS_Label::setText calls
 * from consuming dexp_caution_txt_id before ViewCaution opens asynchronously. */
#define ZVC_CAUTION_0A45_RESID 0x0204E31Du

static void dexp_caution_set_text_auto(u32 label, u32 res_id)
{
    u32 base = zvc_ui_binding.view_base;
    u32 txt_id = dexp_caution_txt_id;
    if (txt_id && res_id == ZVC_CAUTION_0A45_RESID && base) {
        dexp_caution_txt_id = 0u;
        ((void (*)(u32, const char *))(base + 0x0087eb49u))(label, zvc_sd_lang_text(txt_id));
        return;
    }
    if (base)
        ((void (*)(u32, u32))(base + 0x0087eb39u))(label, res_id);
}

static void dexp_caution_set_text_custom(u32 label, u32 res_id)
{
    u32 base = zvc_ui_binding.view_base;
    u32 txt_id = dexp_caution_txt_id;
    if (txt_id && res_id == ZVC_CAUTION_0A45_RESID && base) {
        dexp_caution_txt_id = 0u;
        ((void (*)(u32, const char *))(base + 0x0087eb49u))(label, zvc_sd_lang_text(txt_id));
        return;
    }
    if (base)
        ((void (*)(u32, u32))(base + 0x008b2103u))(label, res_id);
}

static void dexp_show_caution(u32 view, u32 txt_id)
{
    u32 base = zvc_ui_binding.view_base;
    if (!base)
        return;
    if (!dexp_caution_hooked) {
        /* Both PAS_LabelAutoLine (+0x00c0ed0c) and PAS_LabelCustom (+0x00c16524)
         * live in PT_LOAD[1] (RW) and are identical on FW 2.02 & 2.03. */
        volatile u32 *s_auto = (volatile u32 *)(uintptr_t)(base + 0x00c0ed0cu);
        volatile u32 *s_cust = (volatile u32 *)(uintptr_t)(base + 0x00c16524u);
        int ok = 0;
        if (*s_auto == base + 0x0087eb39u) {
            *s_auto = (u32)(uintptr_t)&dexp_caution_set_text_auto;
            ok = 1;
        } else if (*s_auto == (u32)(uintptr_t)&dexp_caution_set_text_auto) {
            ok = 1;
        }
        if (*s_cust == base + 0x008b2103u) {
            *s_cust = (u32)(uintptr_t)&dexp_caution_set_text_custom;
            ok = 1;
        } else if (*s_cust == (u32)(uintptr_t)&dexp_caution_set_text_custom) {
            ok = 1;
        }
        if (ok)
            dexp_caution_hooked = 1u;
    }
    if (dexp_caution_hooked)
        dexp_caution_txt_id = txt_id;
    /* Trigger unconditional Sony native black Caution box (0x0a45: zero factor conditions!) */
    ((void (*)(u32, u32, u32))lcd_model_plt(0x18D3F8u))(view, 0x0a45u, 1u);
}

static u32 dexp_check_prereq(void)
{
    u32 base = zvc_ui_binding.view_base;
    if (!base)
        return 0;
    if (((int (*)(void))lcd_model_plt(0x18C780u))() != 0)
        return ZVC_TXT_DEXP_NEED_STILL;
    if (((int (*)(void))lcd_model_plt(0x1893C0u))() != 0)
        return ZVC_TXT_DEXP_NEED_STILL;
    int fmt = dexp_model_value(15, 22, 344u);
    if (fmt >= 0 && fmt != 0)
        return ZVC_TXT_DEXP_NEED_JPEG;
    int drv = dexp_model_value(15, 12, 358u);
    if (drv >= 0 && drv != 0)
        return ZVC_TXT_DEXP_NEED_SINGLE;
    if (((int (*)(void))(base + 0x00685597u))() != 0)
        return ZVC_TXT_DEXP_NEED_NO_INTV;
    if (((int (*)(void))(base + 0x004421d7u))() > 0)
        return ZVC_TXT_DEXP_NEED_NO_SMILE;
    return 0;
}

static u32 fb_check_prereq(void)
{
    u32 base = zvc_ui_binding.view_base;
    if (!base)
        return 0;
    if (((int (*)(void))lcd_model_plt(0x18C780u))() != 0)
        return ZVC_TXT_DEXP_NEED_STILL;
    if (((int (*)(void))lcd_model_plt(0x1893C0u))() != 0)
        return ZVC_TXT_DEXP_NEED_STILL;
    int drv = dexp_model_value(15, 12, 358u);
    if (drv >= 0 && drv != 0)
        return ZVC_TXT_DEXP_NEED_SINGLE;
    if (((int (*)(void))(base + 0x00685597u))() != 0)
        return ZVC_TXT_DEXP_NEED_NO_INTV;
    if (((int (*)(void))(base + 0x004421d7u))() > 0)
        return ZVC_TXT_DEXP_NEED_NO_SMILE;
    return 0;
}

static void lcd_observe_view(void)
{
    zvc_lcd_observe_level(zvc_sd_read_lcd_level());
}

u32 zvc_sd_set_root(u32 menu, u32 root, u32 ctx)
{
    zvc_lcd_start_after_ui();
    if (zvc_ui_binding.libobj_base && zvc_ui_binding.view_base) {
        zvc_lut_exif_init(zvc_ui_binding.libobj_base, zvc_ui_binding.view_base);
        zvc_dual_hud_init(zvc_ui_binding.libobj_base, zvc_ui_binding.view_base);
        zvc_fb_ensure_ev_hook(zvc_ui_binding.libobj_base, zvc_ui_binding.view_base);
    }
    if (browser.depth && (menu == browser.menu || root == (u32)browser.page->parent->parent)) {
        remember_lcd_page();
        reset_pages(menu == browser.menu);
    }
    u32 result = ((u32 (*)(u32, u32, u32))zvc_ui_binding.stock_set_root)(menu, root, ctx);
    MenuNode *node = (MenuNode *)result, *page = pack_page();
    if (node && page && page->parent && node == page->parent->parent &&
        node->child_count == 7 && node->children && node->children[6] == page->parent) {
        /* Both the widget and root can be new after a view rebuild. The
         * payload reuses a single page; never resize the retired widget. */
        if (browser.depth)
            reset_pages(0);
        mounted_tabs = node->children;
        if (shortcut_vtable[10] && page->children && page->children != mounted_rows &&
            page->children != browser.children &&
            (page->child_count == 3 || page->child_count == 4) &&
            (u32)page->children[1] == zvc_ui_binding.manage_row &&
            (u32)page->children[2] == zvc_ui_binding.sd_row) {
            u32 base_n = (u32)page->child_count;
            for (u32 i = 0; i < base_n; i++)
                page1_rows[i] = page->children[i];
            init_switch_popup(&exif_switch.row, page, base_n + 1u,
                              exif_switch.items, exif_switch.children,
                              (u32)zvc_lut_exif_enabled());
            exif_switch.marker = (MenuNode){shortcut_option_vtable, 0, 0, page->props,
                                            &exif_switch.row, 5, 1, 0, 0, 1};
            page1_rows[base_n] = &exif_switch.row;
            page->children = page1_rows;
            page->child_count = (i32)(base_n + 1u);
            mounted_rows = page1_rows;
            mounted_row_count = (i32)(base_n + 1u);
        }
        if (restore_lcd)
            restore_menu = menu;
    }
    return result;
}

void zvc_sd_menu_exit(u32 view)
{
    if (!view)
        return;
    zvc_menu_touch_on_exit(menu_widget(view));
    if (*(const u32 *)(view + VIEW_LIST_MODE) == 1 && zvc_lcd_settings()->enabled && menu_widget(view))
        lcd_observe_view();
    if (browser.depth && (view == browser.view || !browser.view)) {
        int same_menu = menu_widget(view) == browser.menu;
        if (same_menu || view == browser.view) {
            if (!same_menu || is_custom_tab(menu_root(browser.menu), browser.page))
                remember_lcd_page();
            reset_pages(same_menu);
        }
    }
}

static PageFrame *frame(void)
{
    return &browser.frames[browser.depth - 1];
}

static const char *heading(enum PackPage page)
{
    switch (page) {
    case DELETE_LIST: return zvc_sd_lang_text(ZVC_TXT_DELETE_PACK);
    case DELETE_CONFIRM: return browser.delete_name;
    case NOTICE: page = browser.frames[0].page; break;
    default: break;
    }
    if (page == TOOLS)
        return zvc_sd_lang_text(ZVC_TXT_TOOLS_PAGE);
    if (page == DEXP)
        return zvc_sd_lang_text(ZVC_TXT_DEXP_PAGE);
    if (page == DEXP_MODE)
        return zvc_sd_lang_text(ZVC_TXT_DEXP_MODE);
    if (page == FB)
        return zvc_sd_lang_text(ZVC_TXT_FB_PAGE);
    if (page == FB_MODE_PICK)
        return zvc_sd_lang_text(ZVC_TXT_FB_MODE);
    if (page == FB_STEP_PICK)
        return zvc_sd_lang_text(ZVC_TXT_FB_STEP);
    if (page == FB_SHOTS_PICK)
        return zvc_sd_lang_text(ZVC_TXT_FB_SHOTS);
    if (page == FB_ORDER_PICK)
        return zvc_sd_lang_text(ZVC_TXT_FB_ORDER);
    if (page == FB_INTV_PICK)
        return zvc_sd_lang_text(ZVC_TXT_FB_INTERVAL);
    if (page == FB_ADV)
        return zvc_sd_lang_text(ZVC_TXT_FB_ADV);
    if (page == ZOOM)
        return zvc_sd_lang_text(ZVC_TXT_ZOOM_PAGE);
    if (page == ZOOM_PICK)
        return zvc_sd_lang_text(browser.zoom_side ? ZVC_TXT_ZOOM_W : ZVC_TXT_ZOOM_T);
    if (page >= LCD)
        return zvc_sd_lang_text(page == LCD_SYNC ? ZVC_TXT_LCD_SYNC :
                                page == LCD_PRESETS || page == LCD_TARGET ? ZVC_TXT_LCD_PRESET :
                                page == LCD ? ZVC_TXT_DISPLAY_PAGE : ZVC_TXT_LCD);
    return zvc_sd_lang_text(page == IMPORT ? ZVC_TXT_MENU_SD : ZVC_TXT_MENU_MANAGE);
}

static void draw_zoom_label(u32 label, u32 idx)
{
    u32 res_id = zvc_zoom_lever_res_id(idx);
    if (res_id && zvc_ui_binding.libobj_base) {
        ((void (*)(u32, u32))(zvc_ui_binding.libobj_base + 0x116575u))(label, res_id);
        return;
    }
    u32 tid = idx == 0 ? ZVC_TXT_ZOOM_STOCK :
              idx == 1 ? ZVC_TXT_ZOOM_DISABLE :
              idx == 10 ? ZVC_TXT_ZOOM_SPOT_AEL : ZVC_TXT_ZOOM_STILL_MOVIE;
    set_text(label, zvc_sd_lang_text(tid));
}

static const char *fb_format_uint(u32 val, char suffix)
{
    char digits[10], *p = count_text;
    u32 n = 0;
    do {
        u32 q = val / 10u;
        digits[n++] = (char)('0' + val - q * 10u);
        val = q;
    } while (val);
    while (n) *p++ = digits[--n];
    if (suffix) *p++ = suffix;
    *p = 0;
    return count_text;
}

static const char *fb_format_range(const ZvcFbConfig *fc)
{
    if (!fc->fd_a || fc->fd_b <= fc->fd_a)
        return zvc_sd_lang_text(ZVC_TXT_FB_UNSET);
    char *p = count_text;
    p = zvc_fb_format_dist(p, fc->fd_a, 0);
    *p++ = '\xe2'; *p++ = '\x86'; *p++ = '\x92'; /* → */
    p = zvc_fb_format_dist(p, fc->fd_b, 0);
    if (fc->mode == ZVC_FB_MODE_AB_STEP) {
        u32 est = zvc_fb_estimate_ab_shots(fc->fd_a, fc->fd_b, fc->ab_step_width);
        if (est) {
            *p++ = ' '; *p++ = '(';
            *p++ = '\xe2'; *p++ = '\x89'; *p++ = '\x88'; /* ≈ centered in Sony font */
            char digits[10];
            u32 n = 0;
            do { u32 q = est / 10u; digits[n++] = (char)('0' + est - q * 10u); est = q; } while (est);
            while (n) *p++ = digits[--n];
            *p++ = ')';
        }
    }
    *p = 0;
    return count_text;
}

static u32 fb_mode_text_id(u32 m)
{
    return m == ZVC_FB_MODE_AB_STEP ? ZVC_TXT_FB_MODE_AB_STEP :
           m == ZVC_FB_MODE_AB_FIXED ? ZVC_TXT_FB_MODE_AB_FIXED : ZVC_TXT_FB_MODE_MANUAL;
}

static const char *row_text(PackRow row, char active[NAME_BYTES + 2])
{
    (void)active;
    if (row.action == FB_SET_STEP)
        return fb_format_uint(row.index, 0);
    if (row.action == FB_SET_SHOTS)
        return fb_format_uint(zvc_fb_shots_value(row.index), 0);
    if (row.action == FB_SET_INTV) {
        u32 sec = zvc_fb_interval_sec(row.index);
        return sec ? fb_format_uint(sec, 's') : zvc_sd_lang_text(ZVC_TXT_FB_INTV_MIN);
    }
    if (row.action == PACK)
        return names[row.index];
    if (row.action == IMPORT_ALL)
        return format_count(ZVC_TXT_IMPORT_ALL, pack_count);
    if (row.text_id == ZVC_TXT_LCD_PRESET_STORED) {
        const char *prefix = zvc_sd_lang_text(ZVC_TXT_LCD_PRESET_STORED);
        const char *target = zvc_sd_lang_text(
            browser.notice_count <= ZVC_LCD_ALL ? ZVC_TXT_LCD_MINUS2 + browser.notice_count : ZVC_TXT_LCD_ALL);
        u32 n = 0;
        while (prefix[n] && n + 1 < sizeof(count_text))
            count_text[n] = prefix[n], ++n;
        for (u32 i = 0; target[i] && n + 1 < sizeof(count_text); ++i)
            count_text[n++] = target[i];
        count_text[n] = 0;
        return count_text;
    }
    if (row.text_id == ZVC_TXT_IMPORTED || row.text_id == ZVC_TXT_IMPORTED_FULL ||
        row.text_id == ZVC_TXT_IMPORT_FAILED)
        return format_count(row.text_id, browser.notice_count);
    return zvc_sd_lang_text(row.text_id);
}

static void set_page_number(u32 label, u32 number)
{
    u32 base = zvc_ui_binding.view_base;
    u32 variant[4]; /* VariantInfoArray, passed indirectly to GEN_Label::setVariantInfo. */
    ((void (*)(u32 *))(base + 0x188CC8u))(variant);
    ((void (*)(u32 *, const char *, u32))(base + 0x18E16Cu))(variant, "v1", number);
    ((void (*)(u32, u32 *))(base + 0x187D90u))(label, variant);
    ((void (*)(u32 *))(base + 0x1867ACu))(variant);
}

static void draw_page_indicator(u32 menu, u32 current, u32 count)
{
    set_page_number(menu + MENU_PAGE_LABEL, current);
    set_page_number(menu + MENU_PAGE_COUNT_LABEL, count);
    /* The native redraw has already positioned both arrow widgets. */
    void (*set_mode)(u32, u32) = (void *)(zvc_ui_binding.view_base + 0x18E24Cu);
    set_mode(menu + MENU_LEFT_ARROW, current > 1 ? 2 : 3);
    set_mode(menu + MENU_RIGHT_ARROW, current < count ? 2 : 3);
}

void zvc_sd_menu_redraw(u32 menu, u32 flags)
{
    if (!menu || !zvc_ui_binding.stock_menu_redraw)
        return;
    zvc_menu_touch_on_redraw(menu);
    if (browser.depth && menu == browser.menu &&
        (!is_custom_tab(menu_root(menu), browser.page) || browser.page->children != browser.children))
        reset_pages(1);
    MenuNode *page = pack_page();
    MenuNode *tab = is_custom_tab(menu_root(menu), page) ? page->parent : 0;
    /* Virtual position 2 is only a drawing coordinate. Never propagate it
     * to the physical one-page tree read by the next touch. */
    int single_page = tab && tab->child_count == 1 && tab->children && tab->children[0] == page;
    if (single_page) {
        tab->selected = 1;
        if (!browser.depth && mounted_rows && page->children == mounted_rows)
            page->child_count = mounted_row_count;
        else if (browser.depth && browser.menu == menu && page->children == browser.children)
            page->child_count = (i32)browser.row_count;
        if (page->child_count > 0 && page->selected - 1 >= (u32)page->child_count)
            page->selected = 1;
    }
    if (restore_lcd && menu == restore_menu && !tab)
        restore_lcd = restore_menu = 0;
    if (!browser.depth && restore_lcd && menu == restore_menu && tab) {
        enum PackPage target_page = restore_lcd == 4u ? FB :
                                    restore_lcd == 3u ? DEXP :
                                    restore_lcd == 2u ? ZOOM : LCD;
        restore_lcd = restore_menu = 0;
        enter_pages(0, menu, page, target_page);
        frame()->cursor = restore_cursor;
        prepare_page();
    }
    /* The top-level pages share a row owner. Expose all five positions
     * only for synchronous native pager layout, never for key navigation. */
    int top_lcd  = browser.depth && menu == browser.menu && frame()->page == LCD;
    int top_dexp = browser.depth && menu == browser.menu && frame()->page == DEXP;
    int top_fb   = browser.depth && menu == browser.menu && frame()->page == FB;
    int top_zoom = browser.depth && menu == browser.menu && frame()->page == ZOOM;
    int virtual_five = single_page && (!browser.depth || top_lcd || top_dexp || top_fb || top_zoom);
    MenuNode **original = 0;
    static MenuNode *positions[5];
    if (virtual_five) {
        original = tab->children;
        positions[0] = positions[1] = positions[2] = positions[3] = positions[4] = page;
        tab->children = positions;
        tab->child_count = 5;
        tab->selected = top_zoom ? 5 : top_fb ? 4 : top_dexp ? 3 : top_lcd ? 2 : 1;
    }
    ((void (*)(u32, u32))zvc_ui_binding.stock_menu_redraw)(menu, flags);
    if (virtual_five) {
        tab->selected = 1;
        tab->child_count = 1;
        tab->children = original;
    }
    if (browser.depth && menu == browser.menu) {
        char active[NAME_BYTES + 2];
        set_text(menu + MENU_TITLE_LABEL, heading(frame()->page));
        if (frame()->page == LCD)
            draw_page_indicator(menu, 2, 5);
        else if (frame()->page == DEXP)
            draw_page_indicator(menu, 3, 5);
        else if (frame()->page == FB)
            draw_page_indicator(menu, 4, 5);
        else if (frame()->page == ZOOM)
            draw_page_indicator(menu, 5, 5);
        else
            draw_page_indicator(menu, frame()->slice + 1, browser.page_count);
        for (u32 i = 0; i < browser.row_count; i++) {
            u32 val_lbl = menu + MENU_FIRST_BUTTON + i * MENU_BUTTON_STRIDE + BUTTON_VALUE_LABEL;
            if (browser.rows[i].action == ZOOM_SET) {
                draw_zoom_label(row_label(menu, i), browser.rows[i].index);
                u32 cur = zvc_zoom_lever_get((int)browser.zoom_side);
                set_text(val_lbl, browser.rows[i].index == cur ? "\xe2\x97\x8f" : "");
            } else {
                set_text(row_label(menu, i), row_text(browser.rows[i], active));
                if (frame()->page == MANAGE) {
                    int is_cur = browser.rows[i].action == PACK &&
                                 same_name(names[browser.rows[i].index], zvc_current_pack_label());
                    set_text(val_lbl, is_cur ? "\xe2\x97\x8f" : "");
                } else if (frame()->page == DEXP_MODE) {
                    u32 cur_m = (de24_state() & DE24_ST_MODE_MASK) >> DE24_ST_MODE_SHIFT;
                    set_text(val_lbl, browser.rows[i].index == cur_m ? "\xe2\x97\x8f" : "");
                } else if (frame()->page == FB_MODE_PICK) {
                    set_text(val_lbl, browser.rows[i].index == zvc_fb_config()->mode ? "\xe2\x97\x8f" : "");
                } else if (frame()->page == FB_STEP_PICK) {
                    set_text(val_lbl, browser.rows[i].index == zvc_fb_cur_step_width() ? "\xe2\x97\x8f" : "");
                } else if (frame()->page == FB_SHOTS_PICK) {
                    set_text(val_lbl, browser.rows[i].index == zvc_fb_cur_shots_idx() ? "\xe2\x97\x8f" : "");
                } else if (frame()->page == FB_ORDER_PICK) {
                    set_text(val_lbl, browser.rows[i].index == zvc_fb_config()->order ? "\xe2\x97\x8f" : "");
                } else if (frame()->page == FB_INTV_PICK) {
                    set_text(val_lbl, browser.rows[i].index == zvc_fb_config()->interval_idx ? "\xe2\x97\x8f" : "");
                }
            }
        }
        if (frame()->page == LCD) {
            set_text(menu + MENU_FIRST_BUTTON + BUTTON_VALUE_LABEL,
                     zvc_sd_lang_text(zvc_lcd_settings()->enabled ? ZVC_TXT_LCD_ON : ZVC_TXT_LCD_OFF));
            set_text(menu + MENU_FIRST_BUTTON + 1 * MENU_BUTTON_STRIDE + BUTTON_VALUE_LABEL, "");
            set_text(menu + MENU_FIRST_BUTTON + 2 * MENU_BUTTON_STRIDE + BUTTON_VALUE_LABEL, "");
            set_text(menu + MENU_FIRST_BUTTON + 3 * MENU_BUTTON_STRIDE + BUTTON_VALUE_LABEL, "");
            set_text(menu + MENU_FIRST_BUTTON + 4 * MENU_BUTTON_STRIDE + BUTTON_VALUE_LABEL,
                     zvc_sd_lang_text(zvc_menu_touch_enabled() ? ZVC_TXT_LCD_ON : ZVC_TXT_LCD_OFF));
        } else if (frame()->page == ZOOM) {
            draw_zoom_label(menu + MENU_FIRST_BUTTON + BUTTON_VALUE_LABEL,
                            zvc_zoom_lever_get(1));
            draw_zoom_label(menu + MENU_FIRST_BUTTON + 1 * MENU_BUTTON_STRIDE + BUTTON_VALUE_LABEL,
                            zvc_zoom_lever_get(0));
            set_text(menu + MENU_FIRST_BUTTON + 2 * MENU_BUTTON_STRIDE + BUTTON_VALUE_LABEL,
                     zvc_sd_lang_text(zvc_dual_hud_enabled() ? ZVC_TXT_LCD_ON : ZVC_TXT_LCD_OFF));
            set_text(menu + MENU_FIRST_BUTTON + 3 * MENU_BUTTON_STRIDE + BUTTON_VALUE_LABEL,
                     ZVC_PLUGIN_VERSION);
        } else if (frame()->page == TOOLS) {
            set_text(menu + MENU_FIRST_BUTTON + BUTTON_VALUE_LABEL,
                     (de24_state() & DE24_ST_ARMED) ? zvc_sd_lang_text(ZVC_TXT_LCD_ON) : "");
            set_text(menu + MENU_FIRST_BUTTON + 1 * MENU_BUTTON_STRIDE + BUTTON_VALUE_LABEL,
                     zvc_fb_is_armed() ? zvc_sd_lang_text(ZVC_TXT_LCD_ON) : "");
        } else if (frame()->page == DEXP) {
            u32 st = de24_state();
            u32 cur_m = (st & DE24_ST_MODE_MASK) >> DE24_ST_MODE_SHIFT;
            set_text(menu + MENU_FIRST_BUTTON + BUTTON_VALUE_LABEL, "");
            set_text(menu + MENU_FIRST_BUTTON + 1 * MENU_BUTTON_STRIDE + BUTTON_VALUE_LABEL,
                     zvc_sd_lang_text(dexp_mode_text_id(cur_m)));
            set_text(menu + MENU_FIRST_BUTTON + 2 * MENU_BUTTON_STRIDE + BUTTON_VALUE_LABEL,
                     zvc_sd_lang_text((st & DE24_ST_CONT) ? ZVC_TXT_LCD_ON : ZVC_TXT_LCD_OFF));
        } else if (frame()->page == FB || frame()->page == FB_ADV) {
            ZvcFbConfig *fc = zvc_fb_config();
            for (u32 i = 0; i < browser.row_count; i++) {
                u32 v_lbl = menu + MENU_FIRST_BUTTON + i * MENU_BUTTON_STRIDE + BUTTON_VALUE_LABEL;
                switch (browser.rows[i].action) {
                case FB_OPEN_MODE:
                    set_text(v_lbl, zvc_sd_lang_text(fb_mode_text_id(fc->mode)));
                    break;
                case FB_TOGGLE:
                    set_text(v_lbl, "");
                    break;
                case FB_PICK_RANGE:
                    set_text(v_lbl, fb_format_range(fc));
                    break;
                case FB_OPEN_STEP:
                    set_text(v_lbl, fb_format_uint(zvc_fb_cur_step_width(), 0));
                    break;
                case FB_OPEN_SHOTS:
                    set_text(v_lbl, fb_format_uint(zvc_fb_shots_value(zvc_fb_cur_shots_idx()), 0));
                    break;
                case FB_OPEN_ORDER:
                    set_text(v_lbl, zvc_sd_lang_text(fc->order ? ZVC_TXT_FB_ORDER_PM : ZVC_TXT_FB_ORDER_PLUS));
                    break;
                case FB_OPEN_INTV: {
                    u32 sec = zvc_fb_interval_sec(fc->interval_idx);
                    set_text(v_lbl, sec ? fb_format_uint(sec, 's') : zvc_sd_lang_text(ZVC_TXT_FB_INTV_MIN));
                    break;
                }
                case FB_AEL:
                    set_text(v_lbl, zvc_sd_lang_text(fc->ael_lock ? ZVC_TXT_LCD_ON : ZVC_TXT_LCD_OFF));
                    break;
                case FB_RETURN:
                    set_text(v_lbl, zvc_sd_lang_text(fc->return_origin ? ZVC_TXT_LCD_ON : ZVC_TXT_LCD_OFF));
                    break;
                default:
                    set_text(v_lbl, "");
                    break;
                }
            }
        }
    } else if (is_custom_tab(menu_root(menu), pack_page())) {
        set_text(menu + MENU_TITLE_LABEL, zvc_sd_lang_text(ZVC_TXT_MENU_LUT));
        draw_page_indicator(menu, 1, 5);
        if (mounted_rows == page1_rows && mounted_row_count >= 4) {
            u32 eidx = (u32)(mounted_row_count - 1);
            set_text(row_label(menu, eidx), zvc_sd_lang_text(ZVC_TXT_LUT_EXIF));
            set_text(menu + MENU_FIRST_BUTTON + eidx * MENU_BUTTON_STRIDE + BUTTON_VALUE_LABEL,
                     zvc_sd_lang_text(zvc_lut_exif_enabled() ? ZVC_TXT_LCD_ON : ZVC_TXT_LCD_OFF));
        }
    }
}

static void append_row(enum RowAction action, u32 index, u32 text_id)
{
    browser.rows[browser.row_count++] = (PackRow){action, index, text_id};
}

static void make_list(PageFrame *current)
{
    enum PackPage page = current->page;
    if (!pack_count) {
        append_row(ACK, 0, page == IMPORT ?
                   (g_lv.num_slots == 1 ? ZVC_TXT_NEEDS_24 : ZVC_TXT_NO_BUNDLE) :
                   ZVC_TXT_NO_INTERNAL_PACK);
        return;
    }

    u32 prefix = page == IMPORT;
    u32 total = prefix + pack_count + (page == MANAGE && pack_count >= 2);
    browser.page_count = (total + MENU_ROWS - 1) / MENU_ROWS;
    if (current->slice >= browser.page_count)
        current->slice = browser.page_count - 1;

    u32 first = current->slice * MENU_ROWS;
    for (u32 i = first; i < total && i < first + MENU_ROWS; i++) {
        if (i < prefix)
            append_row(IMPORT_ALL, 0, 0);
        else if (i < prefix + pack_count)
            append_row(PACK, i - prefix, 0);
        else
            append_row(DELETE, 0, ZVC_TXT_DELETE_PACK);
    }
}

static void make_lcd_list(PageFrame *current)
{
    switch (current->page) {
    case LCD:
        append_row(LCD_TOGGLE, 0, ZVC_TXT_LCD);
        append_row(LCD_EDIT, 0, ZVC_TXT_LCD_EDIT);
        append_row(LCD_OPEN, LCD_PRESETS, ZVC_TXT_LCD_PRESET);
        append_row(LCD_RESET, 0, ZVC_TXT_LCD_RESET);
        append_row(MENU_TOUCH, 0, ZVC_TXT_MENU_TOUCH);
        break;
    case LCD_PRESETS:
        for (u32 i = 0; i < ZVC_LCD_PRESETS; ++i)
            append_row(LCD_PICK_PRESET, i, ZVC_TXT_LCD_FACTORY + i);
        break;
    case LCD_TARGET:
        browser.page_count = 2;
        if (current->slice)
            append_row(LCD_APPLY, ZVC_LCD_ALL, ZVC_TXT_LCD_ALL);
        else
            for (u32 i = 0; i < ZVC_LCD_LEVELS; ++i)
                append_row(LCD_APPLY, i, ZVC_TXT_LCD_MINUS2 + i);
        break;
    case ZOOM:
        append_row(ZOOM_OPEN, 1, ZVC_TXT_ZOOM_W);
        append_row(ZOOM_OPEN, 0, ZVC_TXT_ZOOM_T);
        append_row(DUAL_HUD, 0, ZVC_TXT_DUAL_HUD);
        append_row(VERSION_INFO, 0, ZVC_TXT_VERSION);
        break;
    case ZOOM_PICK: {
        browser.page_count = (ZVC_ZOOM_OPT_COUNT + MENU_ROWS - 1u) / MENU_ROWS;
        if (current->slice >= browser.page_count)
            current->slice = browser.page_count - 1u;
        u32 first = current->slice * MENU_ROWS;
        for (u32 i = first; i < ZVC_ZOOM_OPT_COUNT && i < first + MENU_ROWS; ++i)
            append_row(ZOOM_SET, i, 0);
        break;
    }
    case TOOLS:
        append_row(TOOLS_OPEN_DEXP, 0, ZVC_TXT_DEXP_PAGE);
        append_row(TOOLS_OPEN_FB, 0, ZVC_TXT_FB_PAGE);
        break;
    case DEXP: {
        u32 st = de24_state();
        append_row(DEXP_TOGGLE, 0, (st & DE24_ST_ARMED) ? ZVC_TXT_DEXP_CANCEL : ZVC_TXT_DEXP_START);
        append_row(DEXP_OPEN_MODE, 0, ZVC_TXT_DEXP_MODE);
        append_row(DEXP_CONT, 0, ZVC_TXT_DEXP_CONT);
        break;
    }
    case DEXP_MODE: {
        browser.page_count = (DE24_MODE_COUNT + MENU_ROWS - 1u) / MENU_ROWS;
        if (current->slice >= browser.page_count)
            current->slice = browser.page_count - 1u;
        u32 first = current->slice * MENU_ROWS;
        for (u32 i = first; i < DE24_MODE_COUNT && i < first + MENU_ROWS; ++i) {
            u32 m = dexp_mode_order[i];
            append_row(DEXP_SET_MODE, m, dexp_mode_text_id(m));
        }
        break;
    }
    case FB: {
        u32 m = zvc_fb_config()->mode;
        append_row(FB_OPEN_MODE, 0, ZVC_TXT_FB_MODE);
        if (m == ZVC_FB_MODE_AB_STEP) {
            if (zvc_fb_is_armed())
                append_row(FB_TOGGLE, 0, ZVC_TXT_FB_CANCEL);
            append_row(FB_PICK_RANGE, 0, ZVC_TXT_FB_SET_RANGE);
            append_row(FB_OPEN_STEP, 0, ZVC_TXT_FB_STEP);
        } else if (m == ZVC_FB_MODE_AB_FIXED) {
            if (zvc_fb_is_armed())
                append_row(FB_TOGGLE, 0, ZVC_TXT_FB_CANCEL);
            append_row(FB_PICK_RANGE, 0, ZVC_TXT_FB_SET_RANGE);
            append_row(FB_OPEN_SHOTS, 0, ZVC_TXT_FB_SHOTS);
        } else {
            append_row(FB_TOGGLE, 0, zvc_fb_is_armed() ? ZVC_TXT_FB_CANCEL : ZVC_TXT_FB_START);
            append_row(FB_OPEN_STEP, 0, ZVC_TXT_FB_STEP);
            append_row(FB_OPEN_SHOTS, 0, ZVC_TXT_FB_SHOTS);
            append_row(FB_OPEN_ORDER, 0, ZVC_TXT_FB_ORDER);
        }
        append_row(FB_OPEN_ADV, 0, ZVC_TXT_FB_ADV);
        break;
    }
    case FB_ADV:
        append_row(FB_AEL, 0, ZVC_TXT_FB_AEL);
        append_row(FB_OPEN_INTV, 0, ZVC_TXT_FB_INTERVAL);
        append_row(FB_RETURN, 0, ZVC_TXT_FB_RETURN);
        break;
    case FB_MODE_PICK:
        append_row(FB_SET_MODE, ZVC_FB_MODE_AB_STEP, ZVC_TXT_FB_MODE_AB_STEP);
        append_row(FB_SET_MODE, ZVC_FB_MODE_AB_FIXED, ZVC_TXT_FB_MODE_AB_FIXED);
        append_row(FB_SET_MODE, ZVC_FB_MODE_MANUAL, ZVC_TXT_FB_MODE_MANUAL);
        break;
    case FB_STEP_PICK: {
        browser.page_count = (10u + MENU_ROWS - 1u) / MENU_ROWS;
        if (current->slice >= browser.page_count)
            current->slice = browser.page_count - 1u;
        u32 first = current->slice * MENU_ROWS;
        for (u32 i = first; i < 10u && i < first + MENU_ROWS; ++i)
            append_row(FB_SET_STEP, i + 1u, 0);
        break;
    }
    case FB_SHOTS_PICK: {
        browser.page_count = (ZVC_FB_SHOTS_OPT_COUNT + MENU_ROWS - 1u) / MENU_ROWS;
        if (current->slice >= browser.page_count)
            current->slice = browser.page_count - 1u;
        u32 first = current->slice * MENU_ROWS;
        for (u32 i = first; i < ZVC_FB_SHOTS_OPT_COUNT && i < first + MENU_ROWS; ++i)
            append_row(FB_SET_SHOTS, i, 0);
        break;
    }
    case FB_ORDER_PICK:
        append_row(FB_SET_ORDER, 0u, ZVC_TXT_FB_ORDER_PLUS);
        append_row(FB_SET_ORDER, 1u, ZVC_TXT_FB_ORDER_PM);
        break;
    case FB_INTV_PICK:
        for (u32 i = 0; i < ZVC_FB_INTV_OPT_COUNT; ++i)
            append_row(FB_SET_INTV, i, 0);
        break;
    default:
        append_row(CANCEL, 0, ZVC_TXT_CANCEL);
        append_row(LCD_EXECUTE, 0, ZVC_TXT_LCD_CONFIRM);
        break;
    }
}

static void prepare_page(void)
{
    if (browser.depth) {
        PageFrame *current = frame();
        browser.row_count = 0;
        browser.page_count = 1;
        if (current->page == DELETE_CONFIRM) {
            append_row(CANCEL, 0, ZVC_TXT_CANCEL);
            append_row(CONFIRM, 0, ZVC_TXT_CONFIRM_DELETE);
        } else if (current->page == NOTICE) {
            append_row(ACK, 0, browser.notice_id);
        } else if (current->page >= LCD) {
            make_lcd_list(current);
        } else {
            make_list(current);
        }

        MenuNode *page = browser.page;
        for (u32 i = 0; i < browser.row_count; i++) {
            enum RowAction action = browser.rows[i].action;
            if (action == LCD_TOGGLE || action == LCD_RESET || action == MENU_TOUCH ||
                action == DUAL_HUD || action == DEXP_CONT || action == FB_AEL || action == FB_RETURN) {
                LcdRadio *radio = action == LCD_TOGGLE ? &lcd_switch :
                                  action == MENU_TOUCH ? &touch_switch :
                                  action == DUAL_HUD ? &dual_hud_switch :
                                  action == DEXP_CONT ? &dexp_cont_switch :
                                  action == FB_AEL ? &fb_ael_switch :
                                  action == FB_RETURN ? &fb_ret_switch : &lcd_reset;
                u32 init_val = radio == &lcd_switch ? zvc_lcd_settings()->enabled :
                               radio == &touch_switch ? (u32)zvc_menu_touch_enabled() :
                               radio == &dual_hud_switch ? (u32)zvc_dual_hud_enabled() :
                               radio == &dexp_cont_switch ? ((de24_state() & DE24_ST_CONT) ? 1u : 0u) :
                               radio == &fb_ael_switch ? (zvc_fb_config()->ael_lock ? 1u : 0u) :
                               radio == &fb_ret_switch ? (zvc_fb_config()->return_origin ? 1u : 0u) : 0;
                init_switch_popup(&radio->row, page, i + 1, radio->items, radio->children, init_val);
                radio->marker = (MenuNode){shortcut_option_vtable, 0, 0, page->props,
                                           &radio->row, 5, 1, 0, 0, 1};
                browser.children[i] = &radio->row;
                continue;
            }
            MenuNode *row = &browser.nodes[i];
            *row = (MenuNode){page->vtable, 0, 0, page->props, page, 4, 1, i + 1, i + 1, 1};
            browser.children[i] = row;
        }
        if (current->cursor >= browser.row_count)
            current->cursor = browser.row_count - 1;
        page->children = browser.children;
        page->child_count = (i32)browser.row_count;
        page->selected = current->cursor + 1;
    }
}

static void display_page(u32 menu)
{
    prepare_page();
    zvc_sd_menu_redraw(menu, 1);
}

static void push_page(enum PackPage page)
{
    browser.frames[browser.depth++] = (PageFrame){page, 0, 0};
}

static void notice(u32 id, u32 count)
{
    browser.notice_id = id;
    browser.notice_count = count;
    push_page(NOTICE);
}

static int lcd_radio_page(const LcdRadio *radio)
{
    u32 index = radio->row.index - 1;
    return browser.depth && (frame()->page == LCD || frame()->page == ZOOM || frame()->page == DEXP || frame()->page == FB || frame()->page == FB_ADV) &&
           browser.page->children == browser.children &&
           index < browser.row_count && browser.children[index] == &radio->row;
}

static void lcd_radio_confirmed(u32 view, LcdRadio *radio, const MenuNode *item)
{
    if (radio == &exif_switch) {
        if (item == &radio->items[0] || item == &radio->items[1]) {
            u32 second = item == &radio->items[1];
            zvc_lut_exif_set_enabled((int)second);
            sync_switch_popup(&radio->row, (u32)zvc_lut_exif_enabled());
        }
        ((void (*)(u32))(zvc_ui_binding.view_base + 0x2F43F5u))(view);
        u32 m = menu_widget(view);
        if (m)
            zvc_sd_menu_redraw(m, 1);
        return;
    }
    u32 menu = view == browser.view && lcd_radio_page(radio) ? browser.menu : 0;
    int rc = 0;
    if (menu && (item == &radio->items[0] || item == &radio->items[1])) {
        if (radio == &lcd_switch)
            lcd_observe_view();
        ZvcLcdSettings next;
        zvc_copy(&next, zvc_lcd_settings(), sizeof(next));
        u32 second = item == &radio->items[1];
        ZVC_FLIGHT("RADIO", radio->row.index, item->index, radio->row.selected,
                   *(const u32 *)(menu + 0x1fcu));
        if (radio == &touch_switch) {
            if ((u32)zvc_menu_touch_enabled() != second)
                rc = zvc_menu_touch_set((int)second);
        } else if (radio == &dual_hud_switch) {
            if ((u32)zvc_dual_hud_enabled() != second)
                rc = zvc_dual_hud_set_enabled((int)second);
        } else if (radio == &dexp_cont_switch) {
            dexp_load_cfg();
            rc = de24_ctrl(DE24_CMD_SET_CONT, second);
            if (!rc) {
                dexp_cfg_synced = 1u;
                rc = dexp_save_cfg(dexp_saved_mode, second);
            }
        } else if (radio == &fb_ael_switch) {
            zvc_fb_config()->ael_lock = second ? 1u : 0u;
            zvc_fb_save_cfg();
        } else if (radio == &fb_ret_switch) {
            zvc_fb_config()->return_origin = second ? 1u : 0u;
            zvc_fb_save_cfg();
        } else if (radio == &lcd_reset) {
            if (second) {
                zvc_lcd_reset(&next);
                rc = zvc_lcd_commit(&next);
            }
        } else if (next.enabled != second) {
            next.enabled = second;
            rc = zvc_lcd_commit(&next);
        }
    }
    ((void (*)(u32))(zvc_ui_binding.view_base + 0x2F43F5u))(view);
    if (menu && browser.menu == menu && lcd_radio_page(radio)) {
        if (rc)
            notice(ZVC_TXT_LCD_FAILED, 0);
        display_page(menu);
    }
}

static void go_back(void)
{
    enum PackPage leaving = frame()->page;
    if (browser.depth == 1) {
        reset_pages(1);
    } else {
        --browser.depth;
        if (leaving == DELETE_LIST)
            scan_page(MANAGE);
        else if (leaving == ZOOM_PICK)
            restore_row_widths();
    }
}

static u32 error_text(int rc)
{
    g_lv.last_error = rc;
    switch (rc) {
    case STORE_FULL: return ZVC_TXT_STORAGE_FULL;
    case -28: return ZVC_TXT_GRID_FULL;
    case ZVC_BUNDLE_NEEDS_24: return ZVC_TXT_NEEDS_24;
    default: return ZVC_TXT_PACK_FAILED;
    }
}

static void confirm_import(int all, u32 index)
{
    int dir = zvc_open_pack_store(1);
    u32 stored_count = 0, imported = 0;
    int rc = dir < 0 ? dir : zvc_walk_dir(dir, 1, count_pack, &stored_count);
    if (!rc && all) {
        for (; imported < pack_count; imported++) {
            rc = import_pack(dir, names[imported], &stored_count, 0);
            if (rc)
                break;
        }
    } else if (!rc) {
        rc = import_pack(dir, names[index], &stored_count, 1);
        imported = !rc;
    }
    if (dir >= 0)
        CALL(6, dir, 0, 0);

    u32 message = ZVC_TXT_IMPORTED;
    if (rc) {
        if (all && rc == STORE_FULL)
            message = ZVC_TXT_IMPORTED_FULL;
        else if (imported)
            message = ZVC_TXT_IMPORT_FAILED;
        else
            message = error_text(rc);
    }
    notice(message, imported);
}

static int delete_selected(void)
{
    char active[NAME_BYTES];
    if (zvc_active_name(active) < 0 || same_name(active, browser.delete_name) ||
        same_name(zvc_current_pack_label(), browser.delete_name))
        return -22;
    int dir = zvc_open_pack_store(0);
    if (dir < 0)
        return dir;
    u32 count = 0;
    int rc = zvc_walk_dir(dir, 1, count_pack, &count);
    if (!rc && count < 2)
        rc = -22;
    if (!rc)
        rc = zvc_validate_pack(prior_stored, zvc_read_pack(dir, browser.delete_name, prior_stored));
    if (!rc)
        rc = zvc_delete_pack(browser.delete_name);
    if (!rc) {
        /* Selections and shared recipe adjustments survive removal/reimport. */
        rc = zvc_sync_directory(ZVC_PACK_DIR);
    }
    CALL(6, dir, 0, 0);
    return rc;
}


static void select_pack(u32 index)
{
    if (frame()->page == IMPORT) {
        confirm_import(0, index);
    } else if (frame()->page == DELETE_LIST) {
        zvc_copy(browser.delete_name, names[index], zvc_name_length(names[index]) + 1);
        push_page(DELETE_CONFIRM);
    } else if (!same_name(names[index], zvc_current_pack_label())) {
        int dir = zvc_open_pack_store(0);
        int rc = dir < 0 ? dir : read_selection(dir, names[index]);
        if (dir >= 0)
            CALL(6, dir, 0, 0);
        if (!rc)
            rc = activate(names[index]);
        if (rc)
            notice(error_text(rc), 0);
    }
}

static void choose_row(u32 index)
{
    PageFrame *current = frame();
    current->cursor = index;
    PackRow row = browser.rows[index];
    switch (row.action) {
    case LCD_OPEN:
        push_page(row.index);
        break;
    case LCD_PICK_PRESET:
        browser.lcd_preset = row.index;
        push_page(LCD_TARGET);
        break;
    case LCD_EDIT:
        break; /* The caller opens the view and skips the parent redraw. */
    case MENU_TOUCH:
        if (zvc_menu_touch_set(!zvc_menu_touch_enabled()))
            notice(ZVC_TXT_LCD_FAILED, 0);
        break;
    case DUAL_HUD:
        if (zvc_dual_hud_set_enabled(!zvc_dual_hud_enabled()))
            notice(ZVC_TXT_LCD_FAILED, 0);
        break;
    case ZOOM_OPEN: {
        browser.zoom_side = row.index;
        u32 cur = zvc_zoom_lever_get((int)browser.zoom_side);
        size_rows(browser.menu, 36.0f);
        push_page(ZOOM_PICK);
        frame()->slice = cur / MENU_ROWS;
        frame()->cursor = cur % MENU_ROWS;
        break;
    }
    case ZOOM_SET:
        if (zvc_zoom_lever_set((int)browser.zoom_side, row.index))
            notice(ZVC_TXT_LCD_FAILED, 0);
        else
            go_back();
        break;
    case TOOLS_OPEN_DEXP:
        push_page(DEXP);
        break;
    case TOOLS_OPEN_FB:
        push_page(FB);
        break;
    case DEXP_OPEN_MODE: {
        u32 cur_m = (de24_state() & DE24_ST_MODE_MASK) >> DE24_ST_MODE_SHIFT;
        u32 pos = 0u;
        for (u32 i = 0; i < DE24_MODE_COUNT; i++) {
            if (dexp_mode_order[i] == cur_m) { pos = i; break; }
        }
        push_page(DEXP_MODE);
        frame()->slice = pos >= MENU_ROWS ? 1u : 0u;
        frame()->cursor = pos >= MENU_ROWS ? pos - MENU_ROWS : pos;
        break;
    }
    case DEXP_SET_MODE:
        dexp_load_cfg();
        if (de24_ctrl(DE24_CMD_SET_MODE, row.index) ||
            dexp_save_cfg(row.index, dexp_saved_cont)) {
            notice(ZVC_TXT_DEXP_FAILED, 0);
        } else {
            dexp_cfg_synced = 1u;
            go_back();
        }
        break;
    case DEXP_TOGGLE:
    case FB_TOGGLE:
    case VERSION_INFO:
        break; /* Handled in zvc_sd_menu_action (or read-only info row) */
    case FB_OPEN_MODE:
        push_page(FB_MODE_PICK);
        frame()->cursor = zvc_fb_config()->mode;
        break;
    case FB_SET_MODE:
        zvc_fb_config()->mode = row.index < ZVC_FB_MODE_COUNT ? row.index : ZVC_FB_MODE_AB_STEP;
        zvc_fb_save_cfg();
        go_back();
        break;
    case FB_PICK_RANGE:
        break; /* Handled in zvc_sd_menu_action to exit cleanly into LiveView A/B picker */
    case FB_OPEN_ADV:
        push_page(FB_ADV);
        frame()->cursor = 0u;
        break;
    case FB_OPEN_STEP: {
        u32 sw = zvc_fb_cur_step_width();
        u32 pos = sw ? sw - 1u : 0u;
        push_page(FB_STEP_PICK);
        frame()->slice = pos / MENU_ROWS;
        frame()->cursor = pos % MENU_ROWS;
        break;
    }
    case FB_SET_STEP:
        zvc_fb_set_cur_step_width(row.index);
        go_back();
        break;
    case FB_OPEN_SHOTS: {
        u32 pos = zvc_fb_cur_shots_idx();
        push_page(FB_SHOTS_PICK);
        frame()->slice = pos / MENU_ROWS;
        frame()->cursor = pos % MENU_ROWS;
        break;
    }
    case FB_SET_SHOTS:
        zvc_fb_set_cur_shots_idx(row.index);
        go_back();
        break;
    case FB_OPEN_ORDER:
        push_page(FB_ORDER_PICK);
        frame()->cursor = zvc_fb_config()->order ? 1u : 0u;
        break;
    case FB_SET_ORDER:
        zvc_fb_config()->order = row.index ? 1u : 0u;
        zvc_fb_save_cfg();
        go_back();
        break;
    case FB_OPEN_INTV:
        push_page(FB_INTV_PICK);
        frame()->cursor = zvc_fb_config()->interval_idx;
        break;
    case FB_SET_INTV:
        zvc_fb_config()->interval_idx = row.index;
        zvc_fb_save_cfg();
        go_back();
        break;
    case LCD_APPLY:
    case LCD_EXECUTE: {
        if (row.action == LCD_APPLY)
            zvc_lcd_preset_attempt(browser.lcd_preset, row.index);
        int live = zvc_sd_read_lcd_level();
        if (live < 0 && browser.view)
            live = lcd_read_level(browser.view);
        ZvcLcdSettings next;
        zvc_copy(&next, zvc_lcd_settings(), sizeof(next));
        if (row.action == LCD_APPLY) {
            int rc = zvc_lcd_preset(&next, browser.lcd_preset, row.index);
            if (rc) {
                zvc_lcd_preset_result(browser.lcd_preset, row.index, live, rc);
                notice(ZVC_TXT_LCD_FAILED, 0);
                break;
            }
            next.enabled = 1;
        } else {
            zvc_lcd_sync(&next, live >= 0 ? (unsigned)live : zvc_lcd_current_level());
        }
        int rc = zvc_lcd_commit_at_level(&next, live);
        if (row.action == LCD_APPLY)
            zvc_lcd_preset_result(browser.lcd_preset, row.index, live, rc);
        if (rc) {
            notice(ZVC_TXT_LCD_FAILED, 0);
        } else {
            browser.depth = 1;
            if (row.action == LCD_APPLY)
                notice(ZVC_TXT_LCD_PRESET_STORED, row.index);
        }
        break;
    }
    case PACK:
        select_pack(row.index);
        break;
    case IMPORT_ALL:
        confirm_import(1, 0);
        break;
    case DELETE:
        if (scan_page(DELETE_LIST)) {
            scan_page(MANAGE);
            notice(ZVC_TXT_PACK_FAILED, 0);
        } else {
            push_page(DELETE_LIST);
        }
        break;
    case CONFIRM: {
        int rc = delete_selected();
        if (rc) {
            notice(error_text(rc), 0);
        } else {
            browser.depth = 1;
            scan_page(MANAGE);
        }
        break;
    }
    case CANCEL:
    case ACK:
        go_back();
        break;
    }
}

static void enter_pages(u32 view, u32 menu, MenuNode *page, enum PackPage entry)
{
    browser.view = view;
    browser.menu = menu;
    browser.page = page;
    browser.root_rows = page->children;
    browser.root_count = page->child_count;
    browser.root_cursor = (i32)page->selected;
    zvc_current_pack_label();
    if (entry != LCD && entry != ZOOM && entry != TOOLS)
        size_rows(menu, entry == MANAGE ? 36.0f : 0.0f);
    push_page(entry);
    if (entry == LCD) {
        if (view)
            lcd_observe_view();
        zvc_lcd_refresh();
        return;
    }
    if (entry == ZOOM || entry == TOOLS)
        return;
    int rc = scan_page(entry);
    if (rc && rc != -2 && rc != -19)
        notice(error_text(rc), 0);
    if (!rc && entry == MANAGE) {
        u32 slice = 0, cursor = 0;
        for (u32 i = 0; i < pack_count; i++) {
            if (same_name(names[i], current_name)) {
                frame()->slice = slice;
                frame()->cursor = cursor;
                break;
            }
            if (++cursor == MENU_ROWS) {
                cursor = 0;
                slice++;
            }
        }
    }
}

static int list_ready(u32 menu)
{
    return *(const u32 *)(menu + 0x1E0) == 2 &&
           !*(const unsigned char *)(menu + 0xFB20 + 0x648E);
}

static u32 active_menu(u32 view, MenuNode *page)
{
    if (*(const u32 *)(view + VIEW_LIST_MODE) != 1)
        return 0;
    MenuNode *root = *(MenuNode **)(view + VIEW_SETTING_ROOT);
    u32 menu = menu_widget(view);
    if (!menu || menu_root(menu) != root)
        return 0;
    /* A tab change can precede its redraw. Retire only our own overlay,
     * including on the first key after the change. */
    int custom = is_custom_tab(root, page);
    if (browser.depth) {
        if (menu != browser.menu)
            return 0;
        if (!custom || browser.page != page || page->children != browser.children ||
            page->child_count != (i32)browser.row_count) {
            reset_pages(1);
            return 0;
        }
        if (browser.view && view != browser.view)
            return 0;
        browser.view = view;
    }
    if (!custom || !list_ready(menu))
        return 0;
    return menu;
}

/* Event 5 checks the selected row before emitting Action(1). Allow browser
 * commands through while the list owns input, including the LCD radio row. */
int zvc_sd_menu_ok(u32 view)
{
    if (!view || !browser.depth || !active_menu(view, browser.page))
        return 0;
    return (frame()->page == LCD_TARGET || !*(const unsigned char *)(browser.menu + MENU_TAB_FOCUS)) &&
           browser.page->children == browser.children &&
           browser.page->selected - 1 < browser.row_count;
}

/* setItemSelectedByIndex clears the previous child's selected state as
 * well as changing the parent index. A raw index write leaves the old child
 * selected, so selecting it again succeeds without moving the parent. */
static int select_menu_index(MenuNode *parent, u32 index)
{
    if (!parent || !parent->vtable || !parent->vtable[47] || !parent->children ||
        !index || parent->child_count < (i32)index || !parent->children[index - 1])
        return 0;
    int (*select_index)(MenuNode *, i32) = (void *)parent->vtable[47];
    return select_index(parent, (i32)index) == 1 && parent->selected == index;
}

/* Keep native Action dispatch for stock menus and single-page directions. */
int zvc_sd_menu_action(u32 view, u32 action)
{
    if (!view)
        return 0;
    zvc_lcd_start_after_ui();
    if (zvc_ui_binding.libobj_base && zvc_ui_binding.view_base) {
        zvc_lut_exif_init(zvc_ui_binding.libobj_base, zvc_ui_binding.view_base);
        zvc_dual_hud_init(zvc_ui_binding.libobj_base, zvc_ui_binding.view_base);
        zvc_fb_ensure_ev_hook(zvc_ui_binding.libobj_base, zvc_ui_binding.view_base);
    }
    int flip = action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT;
    if ((action == 2u || action == 3u) && browser.depth &&
        (frame()->page == LCD || frame()->page == ZOOM || frame()->page == TOOLS ||
         frame()->page == DEXP || frame()->page == FB)) {
        MenuNode *p = pack_page();
        u32 m = active_menu(view, p);
        if (m && *(u32 *)(m + 0x1F4u) > 1u)
            *(u32 *)(m + 0x1F4u) = 1u;
        return 0;
    }
    if (action != MENU_ACTION_OK && !flip && (action != MENU_ACTION_BACK || !browser.depth))
        return 0;
    MenuNode *page = pack_page();
    u32 menu = active_menu(view, page);
    if (!menu) {
        if (action == MENU_ACTION_LEFT && !browser.depth && page &&
            *(const u32 *)(view + VIEW_LIST_MODE) == 1) {
            u32 m = menu_widget(view);
            MenuNode *root = m ? menu_root(m) : 0;
            if (root && root == *(MenuNode **)(view + VIEW_SETTING_ROOT) &&
                mounted_root(root, page) && root->selected == 1 &&
                list_ready(m) && root->children[0] && root->children[0]->child_count > 1 &&
                root->children[0]->selected == 1 && select_menu_index(root, 7)) {
                *(unsigned char *)(m + MENU_TAB_FOCUS) = 0;
                enter_pages(view, m, page, ZOOM);
                if (zvc_ui_binding.view_base)
                    ((void (*)(u32))(zvc_ui_binding.view_base + 0x2F4B5Bu))(view);
                display_page(m);
                return 1;
            }
        }
        return 0;
    }
    int target = browser.depth && frame()->page == LCD_TARGET &&
                 page->children == browser.children && page->selected - 1 < browser.row_count;
    if (((action == MENU_ACTION_OK && !target) || (!browser.depth && flip)) &&
        *(const unsigned char *)(menu + MENU_TAB_FOCUS))
        return 0;

    u32 index = page->selected - 1;
    if (action == MENU_ACTION_BACK) {
        if (browser.depth == 1 && (frame()->page == LCD || frame()->page == DEXP ||
                                   frame()->page == FB || frame()->page == ZOOM)) {
            remember_lcd_page();
            reset_pages(1);
            return 0; /* Let the camera exit to live view. */
        }
        go_back();
    } else if (flip) {
        if (!browser.depth) {
            if (action != MENU_ACTION_RIGHT)
                return 0;
            enter_pages(view, menu, page, LCD);
        } else {
            PageFrame *current = frame();
            if (current->page == LCD && action == MENU_ACTION_LEFT) {
                go_back();
            } else if (current->page == LCD && action == MENU_ACTION_RIGHT) {
                current->page = DEXP;
                current->slice = 0;
                current->cursor = 0;
            } else if (current->page == DEXP && action == MENU_ACTION_LEFT) {
                current->page = LCD;
                current->slice = 0;
                current->cursor = 0;
                lcd_observe_view();
                zvc_lcd_refresh();
            } else if (current->page == DEXP && action == MENU_ACTION_RIGHT) {
                current->page = FB;
                current->slice = 0;
                current->cursor = 0;
            } else if (current->page == FB && action == MENU_ACTION_LEFT) {
                current->page = DEXP;
                current->slice = 0;
                current->cursor = 0;
            } else if (current->page == FB && action == MENU_ACTION_RIGHT) {
                current->page = ZOOM;
                current->slice = 0;
                current->cursor = 0;
            } else if (current->page == ZOOM && action == MENU_ACTION_LEFT) {
                current->page = FB;
                current->slice = 0;
                current->cursor = 0;
            } else if (current->page == ZOOM && action == MENU_ACTION_RIGHT) {
                MenuNode *root = menu_root(menu);
                go_back();
                if (mounted_root(root, page) && select_menu_index(root->children[0], 1) &&
                    select_menu_index(root, 1)) {
                    *(unsigned char *)(menu + MENU_TAB_FOCUS) = 0;
                    if (zvc_ui_binding.view_base && root == *(MenuNode **)(view + VIEW_SETTING_ROOT)) {
                        ((void (*)(u32, u32, u32))(zvc_ui_binding.view_base + 0x2FFD75u))(view, 1u, 1u);
                        ((void (*)(u32))(zvc_ui_binding.view_base + 0x2F4B5Bu))(view);
                    }
                    display_page(menu);
                    return 1;
                }
                return 0;
            } else {
                if (browser.page_count < 2)
                    return 0;
                if (action == MENU_ACTION_LEFT)
                    current->slice = current->slice ? current->slice - 1 : browser.page_count - 1;
                else
                    current->slice = current->slice + 1 == browser.page_count ? 0 : current->slice + 1;
                current->cursor = 0;
            }
        }
    } else if (browser.depth) {
        if (index >= browser.row_count)
            return 0;
        if (browser.rows[index].action == LCD_TOGGLE || browser.rows[index].action == LCD_RESET ||
            browser.rows[index].action == MENU_TOUCH || browser.rows[index].action == DUAL_HUD ||
            browser.rows[index].action == DEXP_CONT ||
            browser.rows[index].action == FB_AEL || browser.rows[index].action == FB_RETURN) {
            frame()->cursor = index;
            /* Native Action(1) opens the radio popup and switches the
             * owning ViewSettingMenu to popup input mode on success. */
            return 0;
        } else if (browser.rows[index].action == DEXP_TOGGLE) {
            frame()->cursor = index;
            u32 cur_st = 0u;
            int qrc = de24_query_state(&cur_st);
            if (qrc < 0 && qrc != -38) {
                dexp_show_caution(view, ZVC_TXT_DEXP_FAILED);
                return 1;
            }
            if (cur_st & (DE24_ST_ARMED | DE24_ST_BUSY)) {
                if (de24_disarm_confirmed() != 0) {
                    dexp_show_caution(view, ZVC_TXT_DEXP_FAILED);
                    return 1;
                }
            } else {
                u32 reason_txt = dexp_check_prereq();
                if (!reason_txt) {
                    zvc_fb_cancel();
                    if (!zvc_fb_is_armed() && de24_ensure_hook() == 0 && de24_ctrl(DE24_CMD_START, 0) == 0) {
                        zvc_osd_hud_install(zvc_ui_binding.libobj_base, zvc_ui_binding.view_base);
                        zvc_osd_hud_set_de24_watch(1);
                        zvc_osd_hud_set_liveview(1);
                        remember_lcd_page();
                        reset_pages(1);
                        if (zvc_ui_binding.view_base)
                            ((void (*)(u32, u32))(zvc_ui_binding.view_base + 0x30412Bu))(view, MENU_ACTION_BACK);
                        zvc_fb_kick_to_rec(zvc_ui_binding.libobj_base, zvc_ui_binding.view_base);
                        return 1;
                    }
                }
                dexp_show_caution(view, reason_txt ? reason_txt : ZVC_TXT_DEXP_FAILED);
                return 1;
            }
        } else if (browser.rows[index].action == FB_TOGGLE) {
            frame()->cursor = index;
            if (zvc_fb_is_armed()) {
                zvc_fb_cancel();
            } else {
                u32 reason_txt = fb_check_prereq();
                if (!reason_txt && zvc_fb_config()->mode != ZVC_FB_MODE_MANUAL &&
                    !zvc_fb_has_valid_ab()) {
                    reason_txt = ZVC_TXT_FB_NEED_RANGE;
                }
                if (!reason_txt) {
                    if (de24_disarm_confirmed() == 0 &&
                        de24_ensure_hook() == 0 &&
                        zvc_fb_start(zvc_ui_binding.libobj_base, zvc_ui_binding.view_base) == 0) {
                        zvc_osd_hud_set_liveview(1);
                        remember_lcd_page();
                        reset_pages(1);
                        if (zvc_ui_binding.view_base)
                            ((void (*)(u32, u32))(zvc_ui_binding.view_base + 0x30412Bu))(view, MENU_ACTION_BACK);
                        zvc_fb_kick_to_rec(zvc_ui_binding.libobj_base, zvc_ui_binding.view_base);
                        return 1;
                    }
                }
                dexp_show_caution(view, reason_txt ? reason_txt : ZVC_TXT_FB_FAILED);
                return 1;
            }
        } else if (browser.rows[index].action == FB_PICK_RANGE) {
            frame()->cursor = index;
            u32 reason_txt = fb_check_prereq();
            if (!reason_txt) {
                if (de24_disarm_confirmed() == 0) {
                    zvc_fb_cancel();
                    if (!zvc_fb_is_armed() &&
                        de24_ensure_hook() == 0 &&
                        zvc_fb_start_ab_picker(zvc_ui_binding.libobj_base, zvc_ui_binding.view_base) == 0) {
                        zvc_osd_hud_set_liveview(1);
                        remember_lcd_page();
                        reset_pages(1);
                        if (zvc_ui_binding.view_base)
                            ((void (*)(u32, u32))(zvc_ui_binding.view_base + 0x30412Bu))(view, MENU_ACTION_BACK);
                        zvc_fb_kick_to_rec(zvc_ui_binding.libobj_base, zvc_ui_binding.view_base);
                        return 1;
                    }
                }
            }
            dexp_show_caution(view, reason_txt ? reason_txt : ZVC_TXT_FB_FAILED);
            return 1;
        } else if (browser.rows[index].action == LCD_EDIT) {
            frame()->cursor = index;
            lcd_observe_view();
            if (!lv_open_lcd())
                return 1;
            notice(ZVC_TXT_LCD_FAILED, 0);
        } else {
            choose_row(index);
        }
    } else {
        if (index >= (u32)page->child_count)
            return 0;
        u32 row = (u32)page->children[index];
        if (row != zvc_ui_binding.manage_row && row != zvc_ui_binding.sd_row)
            return 0;
        enter_pages(view, menu, page, row == zvc_ui_binding.manage_row ? MANAGE : IMPORT);
    }

    *(unsigned char *)(menu + MENU_TAB_FOCUS) = 0;
    display_page(menu);
    return 1;
}
