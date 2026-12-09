/* Runs on the same UI thread as the existing custom LUT actions. */
#include "sd_update.h"
#include "pack_store.h"
#include "../lut_view/zvc_lang.h"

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
static PackName *names = initial_names;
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
    u32 i = pack_count++;
    while (i && zvc_pack_compare(name, names[i - 1]) < 0) {
        zvc_copy(names[i], names[i - 1], zvc_name_length(names[i - 1]) + 1);
        --i;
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

static int mounted_bundle(const char *path, const char *selected)
{
    long root = CALL(5, path, SD_DIRECTORY, 0);
    if (root < 0)
        return (int)root;
    long dir = pack_call(322, root, (long)"ZVC", SD_DIRECTORY, 0, 0);
    CALL(6, root, 0, 0);
    if (dir < 0)
        return (int)dir;
    int rc = selected ? zvc_read_pack(dir, selected, preview.bytes) : zvc_walk_dir(dir, scan_pack, 0);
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
    u32 old_crc = zvc_le32(preview.previous + old_size - 4);
    if (zvc_crc32(preview.previous, (u32)old_size - 4) != old_crc)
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
    if (!rc)
        preview.next.pack_fingerprint = zvc_bundle_fingerprint(preview.bytes);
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

/* Use the existing level-two popup only for the custom-key switch. */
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
    (void)row;
    *out = &shortcut_marker;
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
    if (item == &shortcut_marker && (prop == 0 || prop == 2)) {
        *out = ZVC_SHORTCUT_VALUE_RESID;
        return 1;
    }
    return shortcut_child_resid(item->parent, (i32)item->index, prop, out);
}

static void sync_shortcut_popup(MenuNode *row)
{
    row->selected = g_lv.shortcut_enabled + 1u;
    for (u32 i = 0; i < 2; i++)
        row->children[i]->state = i == g_lv.shortcut_enabled ? 2u : 1u;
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
    *row = (MenuNode){shortcut_vtable, shortcut_children, 2, page->props, page, 4, 1, 4, 4, 1};
    shortcut_marker = (MenuNode){shortcut_option_vtable, 0, 0, page->props, row, 5, 1, 0, 0, 1};
    for (u32 i = 0; i < 2; i++) {
        u32 index = i + 1;
        shortcut_items[i] = (MenuNode){shortcut_option_vtable, 0, 0, page->props, row, 5, 1, index, index, 1};
        shortcut_children[i] = &shortcut_items[i];
    }
    sync_shortcut_popup(row);
}

int zvc_sd_enter(u32 menu, u32 leaf, u32 ctx)
{
    const ZvcUiBinding *b = &zvc_ui_binding;
    if (ctx == b->da_ctx) {
        if (leaf == b->shortcut_row) {
            sync_shortcut_popup((MenuNode *)leaf);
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
    if (b->shortcut_row && *(const u32 *)(popup + 0x6490u) == b->shortcut_row) {
        set_text(popup + 0x60D8u, zvc_sd_lang_text(ZVC_TXT_LUT_SHORTCUT));
        if (*resid == ZVC_SWITCH_ON_RESID)
            set_text(label, zvc_sd_lang_text(ZVC_TXT_KEY_LUT_ON));
    }
}

int zvc_sd_confirm(u32 view, MenuNode *row, MenuNode *item)
{
    const ZvcUiBinding *b = &zvc_ui_binding;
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
        sync_shortcut_popup(row);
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

enum PackPage { ROOT, MANAGE, IMPORT, DELETE_LIST, DELETE_CONFIRM, NOTICE };
enum RowAction { PACK, IMPORT_ALL, DELETE, CANCEL, CONFIRM, ACK };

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
    char delete_name[NAME_BYTES];
} browser;

static char count_text[96];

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
    int rc = zvc_walk_dir(dir, scan_pack, (void *)excluded);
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
    pack_count = 0;
    int rc = page == IMPORT ? sd_bundle(0) :
             scan_internal(page == DELETE_LIST ? zvc_current_pack_label() : 0);
    if (rc)
        pack_count = 0;
    return rc;
}

static MenuNode *pack_page(void)
{
    return ((MenuNode *)zvc_ui_binding.manage_row)->parent;
}

static MenuNode *menu_root(u32 menu)
{
    return *(MenuNode **)(menu + MENU_ROOT);
}

static u32 menu_widget(u32 view)
{
    u32 base = zvc_ui_binding.view_base;
    u32 menu = ((u32 (*)(u32, u32))(base + 0x186DB0u))(view, MENU_WIDGET_ID);
    return ((u32 (*)(u32))(base + 0x18DA6Cu))(menu);
}

static int is_custom_tab(MenuNode *root, MenuNode *page)
{
    if (!root || !page || !page->parent || root != page->parent->parent)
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

static void size_rows(u32 menu)
{
    for (u32 i = 0; i < MENU_ROWS; i++) {
        u32 label = row_label(menu, i);
        LabelSize *size = &browser.widths[i];
        size->width = *(const float *)(label + LABEL_WIDTH);
        size->height = *(const float *)(label + LABEL_HEIGHT);
        u32 value = label + BUTTON_VALUE_LABEL - BUTTON_NAME_LABEL;
        float width = *(const float *)(value + LABEL_POS_X) - *(const float *)(label + LABEL_POS_X)
                      + *(const float *)(value + LABEL_WIDTH);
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
    browser.page->children = browser.root_rows;
    browser.page->child_count = browser.root_count;
    browser.page->selected = browser.root_cursor;
    if (restore_labels)
        for (u32 i = 0; i < MENU_ROWS; i++)
            if (browser.widened & (1u << i))
                set_label_size(row_label(browser.menu, i), browser.widths[i].width, browser.widths[i].height);
    browser.depth = browser.widened = 0;
    browser.view = browser.menu = 0;
}

u32 zvc_sd_set_root(u32 menu, u32 root, u32 ctx)
{
    if (browser.depth && (menu == browser.menu || root == (u32)browser.page->parent->parent))
        reset_pages(menu == browser.menu);
    return ((u32 (*)(u32, u32, u32))zvc_ui_binding.stock_set_root)(menu, root, ctx);
}

void zvc_sd_menu_exit(u32 view)
{
    if (browser.depth && view == browser.view)
        reset_pages(menu_widget(view) == browser.menu);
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
    return zvc_sd_lang_text(page == IMPORT ? ZVC_TXT_MENU_SD : ZVC_TXT_MENU_MANAGE);
}

static const char *row_text(PackRow row, char active[NAME_BYTES + 2])
{
    if (row.action == PACK) {
        const char *name = names[row.index];
        if (frame()->page != MANAGE || !same_name(name, zvc_current_pack_label()))
            return name;
        active[0] = '*';
        active[1] = ' ';
        zvc_copy(active + 2, name, zvc_name_length(name) + 1);
        return active;
    }
    if (row.action == IMPORT_ALL)
        return format_count(ZVC_TXT_IMPORT_ALL, pack_count);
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

static void draw_page_indicator(u32 menu)
{
    u32 current = frame()->slice + 1;
    set_page_number(menu + MENU_PAGE_LABEL, current);
    set_page_number(menu + MENU_PAGE_COUNT_LABEL, browser.page_count);
    /* The native redraw has already positioned both arrow widgets. */
    void (*set_mode)(u32, u32) = (void *)(zvc_ui_binding.view_base + 0x18E24Cu);
    set_mode(menu + MENU_LEFT_ARROW, current > 1 ? 2 : 3);
    set_mode(menu + MENU_RIGHT_ARROW, current < browser.page_count ? 2 : 3);
}

void zvc_sd_menu_redraw(u32 menu, u32 flags)
{
    if (browser.depth && menu == browser.menu && !is_custom_tab(menu_root(menu), browser.page))
        reset_pages(1);
    ((void (*)(u32, u32))zvc_ui_binding.stock_menu_redraw)(menu, flags);
    if (browser.depth && menu == browser.menu) {
        char active[NAME_BYTES + 2];
        set_text(menu + MENU_TITLE_LABEL, heading(frame()->page));
        draw_page_indicator(menu);
        for (u32 i = 0; i < browser.row_count; i++)
            set_text(row_label(menu, i), row_text(browser.rows[i], active));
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

static void display_page(u32 menu)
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
        } else {
            make_list(current);
        }

        MenuNode *page = browser.page;
        for (u32 i = 0; i < browser.row_count; i++) {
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

static void go_back(void)
{
    enum PackPage leaving = frame()->page;
    if (browser.depth == 1) {
        reset_pages(1);
    } else {
        --browser.depth;
        if (leaving == DELETE_LIST)
            scan_page(MANAGE);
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
    int rc = dir < 0 ? dir : zvc_walk_dir(dir, count_pack, &stored_count);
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
    int rc = zvc_walk_dir(dir, count_pack, &count);
    if (!rc && count < 2)
        rc = -22;
    if (!rc)
        rc = zvc_validate_pack(prior_stored, zvc_read_pack(dir, browser.delete_name, prior_stored));
    if (!rc)
        rc = zvc_delete_pack(browser.delete_name);
    if (!rc) {
        zvc_forget_pack_state(prior_stored);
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
    size_rows(menu);
    push_page(entry);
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

static u32 active_menu(u32 view, MenuNode *page)
{
    if (*(const u32 *)(view + VIEW_LIST_MODE) != 1)
        return 0;
    MenuNode *root = *(MenuNode **)(view + VIEW_SETTING_ROOT);
    if (!is_custom_tab(root, page))
        return 0;

    u32 menu = menu_widget(view);
    if (!menu || menu_root(menu) != root)
        return 0;
    if (browser.depth && (view != browser.view || menu != browser.menu))
        return 0;
    return menu;
}

/* Event 5 checks the selected row before emitting Action(1). Native popup
 * rows have property 12 == 0 and at least two options. Our subpage rows are
 * leaves, so allow only the selected leaf of the active browser through. */
int zvc_sd_menu_ok(u32 view)
{
    if (!browser.depth || view != browser.view || !active_menu(view, browser.page))
        return 0;
    return !*(const unsigned char *)(browser.menu + MENU_TAB_FOCUS) &&
           browser.page->children == browser.children &&
           browser.page->selected - 1 < browser.row_count;
}

/* Keep native Action dispatch for stock menus and single-page directions. */
int zvc_sd_menu_action(u32 view, u32 action)
{
    int flip = action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT;
    if (action != MENU_ACTION_OK &&
        (!browser.depth || (action != MENU_ACTION_BACK && (!flip || browser.page_count < 2))))
        return 0;
    MenuNode *page = pack_page();
    u32 menu = active_menu(view, page);
    if (!menu)
        return 0;
    if (action == MENU_ACTION_OK && *(const unsigned char *)(menu + MENU_TAB_FOCUS))
        return 0;

    u32 index = page->selected - 1;
    if (action == MENU_ACTION_BACK) {
        go_back();
    } else if (flip) {
        PageFrame *current = frame();
        if (action == MENU_ACTION_LEFT)
            current->slice = current->slice ? current->slice - 1 : browser.page_count - 1;
        else
            current->slice = current->slice + 1 == browser.page_count ? 0 : current->slice + 1;
        current->cursor = 0;
    } else if (browser.depth) {
        if (index < browser.row_count)
            choose_row(index);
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
