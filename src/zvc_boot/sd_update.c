/* Runs on the same UI thread as the existing custom LUT actions. */
#include "sd_update.h"
#include "look_bundle.h"
#include "zvc_guard.h"
#include "../lut_view/zvc_lang.h"

static inline long sd_call(long n, long a, long b, long c, long d, long e)
{
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    register long r3 __asm__("r3") = d;
    register long r4 __asm__("r4") = e;
    register long r7 __asm__("r7") = n;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r7) : "memory");
    return r0;
}

#define CALL(n, a, b, c) sd_call((n), (long)(a), (long)(b), (long)(c), 0, 0)
#define O_NONBLOCK 0x800
#define O_DIRECTORY 0x4000 /* ARM EABI */
#define O_NOFOLLOW 0x8000
#define O_NOATIME 0x40000
#define SD_DIRECTORY (O_DIRECTORY | O_NOFOLLOW | O_NOATIME)
#define SD_MOUNT "/tmp/zvc-sd"
#define SD_DEVICE "/dev/mmca1"
#define LOOK_TMP ZVC_LOOK_PATH ".tmp"
#define CONFIG_PATH "/setting/zvc/zvc.cfg"
#define CONFIG_TMP CONFIG_PATH ".new"

__attribute__((visibility("hidden"))) ZvcSdBinding zvc_sd_binding = {ZVC_SD_ABI};

/* 7 = Simplified Chinese, 8 = Traditional Chinese, anything else -> English. */
static int ui_lang_mode(void)
{
    u32 fn = zvc_sd_binding.lang_mode;
    return fn ? ((int (*)(void))fn)() : -1;
}

/* Single source of truth for all injected UI strings, living in libzvc_preload.so
 * so lut_view.bin does not spend its limited code-cave bytes on string tables. */
__attribute__((visibility("hidden")))
const char *zvc_sd_lang_text(u32 id)
{
    int mode = ui_lang_mode();
    switch (id) {
    case ZVC_TXT_HIGHLIGHTS:
        return zvc_lang_pick(mode, "高光", "高光", "Highlights");
    case ZVC_TXT_FADE:
        return zvc_lang_pick(mode, "褪色", "褪色", "Fade");
    case ZVC_TXT_STRENGTH:
        return zvc_lang_pick(mode, "强度", "強度", "Strength");
    case ZVC_TXT_MENU_SD:
        return zvc_lang_pick(mode, "从SD卡导入LUT", "從SD卡匯入LUT", "Import LUT from SD");
    case ZVC_TXT_MENU_LUT:
        return zvc_lang_pick(mode, "自定义 LUT", "自訂 LUT", "Custom LUT");
    case ZVC_TXT_NEEDS_24:
        return zvc_lang_pick(mode, "LUT 格式过旧，需 24 项系数",
                             "LUT 格式過舊，需 24 項係數", "LUT needs 24 coefficients");
    case ZVC_TXT_GRID_FULL:
        return zvc_lang_pick(mode, "网格缓冲已满，重启相机后可继续导入",
                             "網格緩衝已滿，重新啟動相機後可繼續匯入", "Grid buffer full; restart camera");
    case ZVC_TXT_SD_TITLE:
        return zvc_lang_pick(mode, "从SD卡导入LUT", "從SD卡匯入LUT", "Import LUT from SD");
    case ZVC_TXT_NO_BUNDLE:
        return zvc_lang_pick(mode, "未找到可导入的 24 项滤镜包",
                             "未找到可匯入的 24 項濾鏡包", "No 24-coef bundle found");
    case ZVC_TXT_CANCEL:
        return zvc_lang_pick(mode, "取消", "取消", "Cancel");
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

static int read_all(long fd, uint8_t *buf, u32 limit)
{
    if (fd < 0)
        return (int)fd;
    u32 total = 0;
    long n = 0;
    while (total < limit) {
        n = CALL(3, fd, buf + total, limit - total);
        if (n == -4)
            continue;
        if (n <= 0)
            break;
        total += (u32)n;
    }
    if (total == limit) {
        uint8_t extra;
        do {
            n = CALL(3, fd, &extra, 1);
        } while (n == -4);
        if (n > 0)
            n = -27;
    }
    long closed = CALL(6, fd, 0, 0);
    return n < 0 ? (int)n : closed < 0 ? (int)closed : (int)total;
}

static int sd_mount_path(char path[256])
{
    /* A service may already have mounted mmca1. Only accept the SD
     * partition, never an eMMC /dev/mmcca* volume or an arbitrary mount. */
    char mounts[8192];
    int n = read_all(CALL(5, "/proc/mounts", 0, 0), (uint8_t *)mounts, sizeof(mounts));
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
    long r = sd_call(140, fd, (long)(off >> 32), (long)(off & 0xffffffffu), (long)&res, 0);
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

#define MAX_PACKS 12u
#define NAME_BYTES 766u /* exFAT maximum: 255 UTF-16 code units */
#define SD_LABEL_BASE 0x5A560100u
#define SD_LABEL_ERROR (SD_LABEL_BASE + MAX_PACKS)

static char names[MAX_PACKS][NAME_BYTES];
static u32 pack_count;
#define LAST_PACK_PATH "/setting/zvc/last-sd-lut"
#define LAST_PACK_TMP "/setting/zvc/.last-sd-lut.new"

static int same_name(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static int is_bundle(const char *name, uint64_t size)
{
    if (!name[0] || name[0] == '.')
        return 0;
    if (size < BUNDLE_HEADER + BUNDLE_ENTRY + 4 || size > BUNDLE_MAX)
        return 0;
    u32 len = 0;
    while (name[len])
        len++;
    return len > 4 && name[len - 4] == '.' &&
           (name[len - 3] | 32) == 'b' && (name[len - 2] | 32) == 'i' &&
           (name[len - 1] | 32) == 'n';
}

static void add_pack(const char *name)
{
    char *dest = names[pack_count++];
    do { *dest++ = *name; } while (*name++);
}

static int selectable_pack(int size)
{
    if (zvc_bundle_stride(preview.bytes, (u32)size) != BUNDLE_ENTRY_V2)
        return 0;
    u32 count = zvc_le32(preview.bytes + 12);
    for (u32 i = 0; i < count; ++i) {
        u32 flags = zvc_le32(preview.bytes + BUNDLE_HEADER + i * BUNDLE_ENTRY_V2 + 100);
        if (flags != 2u && flags != 3u)
            return 0;
    }
    return 1; /* The selected file is re-read and fully validated before installation. */
}

static void prioritize_last_pack(void)
{
    char last[NAME_BYTES];
    int n = read_all(CALL(5, LAST_PACK_PATH, O_NOFOLLOW, 0), (uint8_t *)last, sizeof(last));
    if (n <= 0 || n >= (int)sizeof(last))
        return;
    last[n] = 0;
    for (u32 i = 1; i < pack_count; ++i) {
        if (!same_name(names[i], last))
            continue;
        for (u32 j = i; j; --j)
            zvc_copy(names[j], names[j - 1], NAME_BYTES);
        zvc_copy(names[0], last, (u32)n + 1u);
        break;
    }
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
    uint64_t left = dir.size;
    for (u32 seen = 0; seen < 64 && left && valid_cluster(fs, n); seen++) {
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
        if (left)
            n = advance_cluster(fs, n, dir.contiguous);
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
            return -5;
        done += take;
        if (done < size)
            cluster = advance_cluster(fs, cluster, entry->contiguous);
    }
    if (selected)
        return done == size ? (int)size : -5;
    if (done == size && selectable_pack((int)size))
        add_pack(name);
    return pack_count == MAX_PACKS;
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

static long open_pack(long dir, const char *name)
{
    return sd_call(322, dir, (long)name, O_NOFOLLOW | O_NOATIME | O_NONBLOCK, 0, 0);
}

static void check_mounted_pack(long dir, const char *name)
{
    long fd = open_pack(dir, name);
    if (fd < 0)
        return;
    uint64_t size;
    if (!sd_call(140, fd, 0, 0, (long)&size, 2) && is_bundle(name, size) &&
        pread_at(fd, preview.bytes, (u32)size, 0) == size &&
        selectable_pack((int)size))
        add_pack(name);
    CALL(6, fd, 0, 0);
}

static int mounted_bundle(const char *path, const char *selected)
{
    long root = CALL(5, path, SD_DIRECTORY, 0);
    if (root < 0)
        return (int)root;
    long dir = sd_call(322, root, (long)"ZVC", SD_DIRECTORY, 0, 0);
    CALL(6, root, 0, 0);
    if (dir < 0)
        return (int)dir;
    int rc = 0;
    if (selected) {
        rc = read_all(open_pack(dir, selected), preview.bytes, BUNDLE_MAX);
    } else {
        uint8_t buf[1024];
        while (pack_count < MAX_PACKS) {
            long n = CALL(217, dir, buf, sizeof(buf));
            if (n == -4)
                continue;
            if (n <= 0) {
                rc = (int)n;
                break;
            }
            for (long off = 0; off + 20 <= n && pack_count < MAX_PACKS;) {
                u32 len = buf[off + 16] | (u32)buf[off + 17] << 8;
                if (len < 20 || off + len > n) {
                    rc = -5;
                    break;
                }
                const uint8_t *name = buf + off + 19;
                u32 cap = len - 19;
                u32 size = 0;
                while (size < cap && name[size])
                    size++;
                uint8_t type = buf[off + 18]; /* DT_REG or DT_UNKNOWN */
                if ((type == 8 || !type) && size < cap && size < NAME_BYTES &&
                    !zvc_entry_text(name, size + 1, 0) &&
                    is_bundle((const char *)name, BUNDLE_MAX))
                    check_mounted_pack(dir, (const char *)name);
                off += len;
            }
            if (rc)
                break;
        }
    }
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
    rc = (int)sd_call(21, (long)SD_DEVICE, (long)SD_MOUNT, (long)"vfat", flags, (long)"utf8=1");
    if (!rc) {
        rc = mounted_bundle(SD_MOUNT, selected);
        if (CALL(52, SD_MOUNT, 2, 0))
            return -5;
    }
    CALL(40, SD_MOUNT, 0, 0);
    return rc;
}

static int replace_file(const char *path, const char *tmp, const uint8_t *bytes, u32 size)
{
    long removed = CALL(10, tmp, 0, 0);
    if (removed && removed != -2)
        return (int)removed;
    long fd = CALL(5, tmp, 1 | 0x40 | 0x80 | O_NOFOLLOW, 0600);
    if (fd < 0)
        return (int)fd;
    u32 done = 0;
    while (done < size) {
        long n = CALL(4, fd, bytes + done, size - done);
        if (n == -4)
            continue;
        if (n <= 0)
            break;
        done += (u32)n;
    }
    int failed = done != size || CALL(118, fd, 0, 0);
    failed |= CALL(6, fd, 0, 0) != 0;
    if (!failed && !CALL(38, tmp, path, 0))
        return 0;
    CALL(10, tmp, 0, 0);
    return -5;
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

static int install(const char *name)
{
    long dir = CALL(5, "/setting/zvc", O_DIRECTORY | O_NOFOLLOW, 0);
    if (dir < 0)
        return (int)dir;
    long fd = CALL(5, ZVC_LOOK_PATH, O_NOFOLLOW, 0);
    int old_size = read_all(fd, preview.previous, BUNDLE_MAX);
    int rc = -22;
    if (old_size < (int)(BUNDLE_HEADER + 4))
        goto done;
    u32 old_crc = zvc_le32(preview.previous + old_size - 4);
    if (zvc_crc32(preview.previous, (u32)old_size - 4) != old_crc)
        goto done;

    /* Save the prior configuration for rollback if staging the reset or
     * publishing the new catalog fails. */
    uint8_t old_config[sizeof(ZvcConfigState)];
    int old_config_size = read_all(CALL(5, CONFIG_PATH, O_NOFOLLOW, 0),
                                   old_config, sizeof(old_config));
    if (old_config_size < 0 && old_config_size != -2) {
        rc = old_config_size;
        goto done;
    }
    LvState *next = &preview.next;
    next->sharpness[0] = ZVC_SHARPNESS_NATIVE;
    for (u32 i = 1; i < next->num_slots; i++)
        next->adjust[i] = (ZvcLookAdjust){.strength10 = 10};
    u32 count = next->num_slots - 1;
    rc = (int)bridge(ZVC_FD_CATALOG, old_crc, ZVC_CATALOG_HOT_BEGIN + count);
    if (rc)
        goto done;
    rc = replace_file(ZVC_LOOK_PATH, LOOK_TMP, preview.bytes, (u32)preview.size);
    if (rc)
        goto abort;
    rc = sync_install(dir);
    for (u32 i = 0; !rc && i < count; i++) {
        ZvcLookSlotPacket24 pkt;
        u32 packet_size = zvc_bundle_packet(preview.bytes, i, &pkt);
        rc = (int)bridge(ZVC_FD_LOAD, (uintptr_t)&pkt, packet_size);
    }
    if (!rc)
        rc = (int)bridge(ZVC_FD_CATALOG, zvc_pack_adjust(next->adjust[0]), ZVC_CATALOG_HOT_SELECT);
    if (!rc) {
        int (*save_config)(u32, const LvState *) =
            (int (*)(u32, const LvState *))zvc_sd_binding.save_config;
        rc = save_config(0, next);
        if (!rc) {
            rc = (int)bridge(ZVC_FD_CATALOG, preview.digest, ZVC_CATALOG_HOT_COMMIT);
            if (!rc) {
                u32 length = 0;
                while (name[length])
                    ++length;
                if (!replace_file(LAST_PACK_PATH, LAST_PACK_TMP, (const uint8_t *)name, length))
                    CALL(118, dir, 0, 0);
                goto done;
            }
            int restore = old_config_size == -2 ?
                (int)CALL(10, CONFIG_PATH, 0, 0) :
                replace_file(CONFIG_PATH, CONFIG_TMP, old_config, (u32)old_config_size);
            if (restore || sync_install(dir))
                rc = -117;
        }
    }
    /* A failure after rename requires restoring the exact prior bundle. */
    if (replace_file(ZVC_LOOK_PATH, LOOK_TMP, preview.previous, (u32)old_size) || sync_install(dir))
        rc = -117;
abort:
    if (bridge(ZVC_FD_CATALOG, 0, ZVC_CATALOG_HOT_ABORT))
        rc = -117;
done:
    CALL(6, dir, 0, 0);
    return rc;
}

/* The SD row starts with the same layout as the other DA nodes. Only its
 * popup-specific vtable methods and temporary children live in preload RAM. */
typedef struct MenuNode {
    uintptr_t *vtable;
    struct MenuNode **children;
    i32 child_count;
    void *props;
    struct MenuNode *parent;
    u32 depth, selected, index, resource, state;
} MenuNode;

_Static_assert(sizeof(MenuNode) == 0x28, "DA node ABI");

static uintptr_t row_vtable[72], option_vtable[72];
static MenuNode items[MAX_PACKS], *children[MAX_PACKS], *value_marker;
static u32 popup_ready, confirming, popup_title;
#define NEEDS_24 zvc_sd_lang_text(ZVC_TXT_NEEDS_24)
#define GRID_FULL zvc_sd_lang_text(ZVC_TXT_GRID_FULL)

static int current_marker(MenuNode *row, MenuNode **out)
{
    (void)row;
    *out = value_marker; /* Keeps the main menu's right-hand value blank. */
    return 1;
}

static int option_resid(MenuNode *node, i32 prop, u32 *out)
{
    if (prop != 0 && prop != 2 && prop != 35)
        return 0;
    *out = SD_LABEL_BASE + node->index - 1;
    return 1;
}

static int child_resid(MenuNode *row, i32 index, i32 prop, u32 *out)
{
    /* PAS_MenuListPopup uses child property 2 to detect option images.
     * Leave it absent so native layout keeps the radio dot and omits the
     * extra image column. Properties 0 and 35 carry the option text. */
    if (prop == 2 || index < 1 || index > row->child_count)
        return 0;
    return option_resid(row->children[index - 1], prop, out);
}

static int child_int(MenuNode *row, i32 index, i32 prop, i32 *out)
{
    if (index < 1 || index > row->child_count || (prop != 11 && prop != 12))
        return 0;
    *out = 0;
    return 1;
}

static int choose_index(MenuNode *row, i32 index)
{
    const ZvcSdBinding *b = &zvc_sd_binding;
    if ((u32)row != b->sd_row || !confirming || !popup_ready || index < 1 || (u32)index > pack_count)
        return 1;
    popup_ready = 0;
    LvState *live = (LvState *)b->state;
    uint8_t *state = (uint8_t *)&preview.next;
    for (u32 i = 0; i < sizeof(preview.next); i++)
        state[i] = 0;
    preview.size = sd_bundle(names[index - 1]);
    int rc = zvc_parse_bundle(preview.bytes, preview.size, &preview.next, &preview.digest);
    if (rc) {
        live->last_error = rc;
        return rc;
    }
    rc = (int)CALL(125, b->state & ~4095u, 8192, 7);
    if (rc)
        return 1;
    rc = install(names[index - 1]);
    if (rc) {
        live->last_error = rc;
        return 1;
    }

    zvc_copy(live, &preview.next, sizeof(*live));
    *(u32 *)(b->da_ctx + ZVC_DA_SELECTED) = 0;
    *(u32 *)(b->da_ctx + ZVC_DA_ROW_SELECTED) = 1;
    for (u32 i = 0; i < 3; i++)
        *(u32 *)(b->da_ctx + ZVC_DA_OPTION_STATE + i * ZVC_DA_OPTION_STRIDE) = i == 0 ? 2 : 1;
    return 1;
}

static void populate(MenuNode *row)
{
    if (!value_marker) {
        value_marker = row->children[0];
        zvc_copy(row_vtable, row->vtable, sizeof(row_vtable));
        zvc_copy(option_vtable, value_marker->vtable, sizeof(option_vtable));
        row_vtable[10] = (uintptr_t)current_marker;
        row_vtable[25] = (uintptr_t)child_int;
        row_vtable[34] = (uintptr_t)child_resid;
        row_vtable[47] = (uintptr_t)choose_index;
        option_vtable[32] = (uintptr_t)option_resid;
        row->vtable = row_vtable;
    }
    row->children = children;
    /* Sony's ViewSettingMenu requires child_count >= 2 to open Level 2 popup. */
    u32 total = pack_count >= 2 ? pack_count : 2;
    row->child_count = (i32)total;
    row->selected = 1;
    for (u32 i = 0; i < total; i++) {
        u32 index = (i < pack_count) ? (i + 1) : (i == 0 ? MAX_PACKS + 1 : MAX_PACKS + 2);
        items[i] = (MenuNode){option_vtable, 0, 0, row->props, row, 5, 1, index, index, i ? 1 : 2};
        children[i] = &items[i];
    }
}

int zvc_sd_enter(u32 menu, u32 leaf, u32 ctx)
{
    const ZvcSdBinding *b = &zvc_sd_binding;
    if (ctx != b->da_ctx || leaf != b->sd_row)
        return ((int (*)(u32, u32, u32))b->enter)(menu, leaf, ctx);
    popup_ready = 0;
    popup_title = 0;
    pack_count = 0;
    if (sd_bundle(0) < 0)
        pack_count = 0;
    prioritize_last_pack();
    populate((MenuNode *)leaf);
    popup_ready = 1;
    return -1; /* Replay the original prologue and openLevel2Popup body. */
}

void zvc_sd_draw(u32 popup, u32 label, const u32 *resid)
{
    const ZvcSdBinding *b = &zvc_sd_binding;
    void (*native)(u32, u32, const u32 *) = (void (*)(u32, u32, const u32 *))(b->view_base + 0x88CDC5u);
    u32 id = *resid;
    u32 index = id - SD_LABEL_BASE;
    if (index >= pack_count && id != SD_LABEL_ERROR && id != SD_LABEL_ERROR + 1) {
        native(popup, label, resid);
        return;
    }
    const u32 placeholder = 0x0204E970u;
    native(popup, label, &placeholder);
    /* Set popup header title (PAS_MenuListPopup + 0x60D8) to match menu entry. */
    popup_title = popup + 0x60D8u;
    const LvState *live = (const LvState *)b->state;
    ((void (*)(u32, const char *))b->label_direct)(popup_title,
        live->last_error == -28 ? GRID_FULL :
        live->num_slots == 1 || live->last_error == ZVC_BUNDLE_NEEDS_24 ? NEEDS_24 :
        zvc_sd_lang_text(ZVC_TXT_SD_TITLE));
    const char *text = id == SD_LABEL_ERROR ?
        zvc_sd_lang_text(ZVC_TXT_NO_BUNDLE) :
        id == SD_LABEL_ERROR + 1 ? zvc_sd_lang_text(ZVC_TXT_CANCEL) : names[index];
    ((void (*)(u32, const char *))b->label_direct)(label, text);
}

/* ViewSettingMenu's OK handler has already resolved the highlighted child.
 * Slot 46 also runs during normal menu navigation, so import only here. */
int zvc_sd_confirm(u32 view, MenuNode *row, MenuNode *item)
{
    const ZvcSdBinding *b = &zvc_sd_binding;
    if ((u32)row != b->sd_row)
        return ((int (*)(u32, MenuNode *, MenuNode *))(b->view_base + 0x301D4Fu))(view, row, item);

    if (item && item->parent == row && item->index >= 1 &&
        item->index <= pack_count && row->children[item->index - 1] == item) {
        confirming = 1;
        int result = ((int (*)(MenuNode *, i32))row->vtable[47])(row, (i32)item->index);
        confirming = 0;
        const LvState *live = (const LvState *)b->state;
        if ((result == ZVC_BUNDLE_NEEDS_24 || live->last_error == -28) && popup_title) {
            ((void (*)(u32, const char *))b->label_direct)(popup_title,
                result == ZVC_BUNDLE_NEEDS_24 ? NEEDS_24 : GRID_FULL);
            return 0; /* Keep warning visible until OK or MENU dismisses it. */
        }
    }
    popup_ready = 0;
    /* Native closeLevel2Popup path restores ViewSettingMenu state 2 -> 1.
     * Return zero to skip the normal Sony setting-change processing. */
    ((void (*)(u32))(b->view_base + 0x2F43F5u))(view);
    return 0;
}
