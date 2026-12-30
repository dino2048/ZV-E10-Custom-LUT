/* Own the single CRC implementation in multi-file boot/preload builds. */
#define ZVC_DEFINE_CRC
#include "pack_store.h"

#define CALL PACK_CALL
#define STORE_TMP ZVC_PACK_DIR "/.pack.new"
#define ADJ_TMP ZVC_ADJ_PATH ".new"

u32 zvc_name_length(const char *name)
{
    u32 size = 0;
    while (name[size])
        ++size;
    return size;
}

int zvc_pack_name_valid(const char *name)
{
    u32 len = zvc_name_length(name);
    if (len <= 4 || len >= ZVC_PACK_NAME_BYTES || name[0] == '.' ||
        zvc_entry_text((const uint8_t *)name, len + 1, 0))
        return 0;
    for (u32 i = 0; i < len; i++)
        if (name[i] == '/' || name[i] == '\\')
            return 0;
    return name[len - 4] == '.' && (name[len - 3] | 32) == 'b' &&
           (name[len - 2] | 32) == 'i' && (name[len - 1] | 32) == 'n';
}

static int is_ascii_digit(unsigned char c)
{
    return c >= '0' && c <= '9';
}

static unsigned char fold_ascii_lower(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') ? (unsigned char)(c + 32u) : c;
}

/* Natural sort (numeric runs by value) + case-insensitive ASCII + unsigned UTF-8 byte order. */
int zvc_pack_compare(const char *a, const char *b)
{
    const unsigned char *pa = (const unsigned char *)a;
    const unsigned char *pb = (const unsigned char *)b;
    while (*pa && *pb) {
        if (is_ascii_digit(*pa) && is_ascii_digit(*pb)) {
            const unsigned char *za = pa, *zb = pb;
            while (*pa == '0') pa++;
            while (*pb == '0') pb++;
            const unsigned char *da = pa, *db = pb;
            while (is_ascii_digit(*pa)) pa++;
            while (is_ascii_digit(*pb)) pb++;
            u32 la = (u32)(pa - da), lb = (u32)(pb - db);
            if (la != lb)
                return la < lb ? -1 : 1;
            for (u32 i = 0; i < la; ++i) {
                if (da[i] != db[i])
                    return da[i] < db[i] ? -1 : 1;
            }
            u32 zla = (u32)(da - za), zlb = (u32)(db - zb);
            if (zla != zlb)
                return zla < zlb ? -1 : 1;
            continue;
        }
        unsigned char ca = fold_ascii_lower(*pa);
        unsigned char cb = fold_ascii_lower(*pb);
        if (ca != cb)
            return ca < cb ? -1 : 1;
        pa++;
        pb++;
    }
    if (*pa != *pb)
        return *pa < *pb ? -1 : 1;
    /* Final case-sensitive unsigned tiebreak for deterministic ordering. */
    pa = (const unsigned char *)a;
    pb = (const unsigned char *)b;
    while (*pa && *pa == *pb) {
        pa++;
        pb++;
    }
    return (int)*pa - (int)*pb;
}

int zvc_read_all(long fd, uint8_t *buf, u32 limit)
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

int zvc_replace_file(const char *path, const char *tmp, const void *bytes, u32 size)
{
    long removed = CALL(10, tmp, 0, 0);
    if (removed && removed != -2)
        return (int)removed;
    long fd = CALL(5, tmp, 1 | 0x40 | 0x80 | O_NOFOLLOW, 0600);
    if (fd < 0)
        return (int)fd;
    u32 done = 0;
    while (done < size) {
        long n = CALL(4, fd, (const uint8_t *)bytes + done, size - done);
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

int zvc_sync_directory(const char *path)
{
    long dir = CALL(5, path, O_DIRECTORY | O_NOFOLLOW, 0);
    if (dir < 0)
        return (int)dir;
    int rc = (int)CALL(118, dir, 0, 0);
    CALL(6, dir, 0, 0);
    return rc;
}

long zvc_open_relative(long dir, const char *name)
{
    return pack_call(322, dir, (long)name, O_NOFOLLOW | O_NOATIME | O_NONBLOCK, 0, 0);
}

static int hex_val(unsigned char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    return -1;
}

/* Encode non-ASCII UTF-8 bytes (and '%') as %XX so /setting (vfat, iocharset=ascii)
 * can store Chinese/Japanese/Unicode pack names without remounting /setting. */
static int encode_disk_name(char out[256], const char *name)
{
    static const char hex[] = "0123456789ABCDEF";
    u32 j = 0;
    for (u32 i = 0; name[i]; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c >= 0x80u || c == '%') {
            if (j + 3 > 255)
                return -36;
            out[j++] = '%';
            out[j++] = hex[c >> 4];
            out[j++] = hex[c & 0xfu];
        } else {
            if (j + 1 > 255)
                return -36;
            out[j++] = (char)c;
        }
    }
    out[j] = 0;
    return (int)j;
}

/* Decode %XX sequences back to UTF-8. Returns 1 if decoded validly, 0 otherwise. */
static int decode_disk_name(char out[ZVC_PACK_NAME_BYTES], const char *raw)
{
    u32 j = 0;
    int had_escape = 0;
    for (u32 i = 0; raw[i]; i++) {
        if (raw[i] == '%') {
            int hi = hex_val((unsigned char)raw[i + 1]);
            int lo = hi >= 0 ? hex_val((unsigned char)raw[i + 2]) : -1;
            if (hi < 0 || lo < 0 || j + 1 >= ZVC_PACK_NAME_BYTES)
                return 0;
            int byte = (hi << 4) | lo;
            if (byte < 128 && byte != '%')
                return 0; /* No escaped ASCII aliases, including embedded NUL. */
            out[j++] = (char)byte;
            i += 2;
            had_escape = 1;
        } else {
            if (j + 1 >= ZVC_PACK_NAME_BYTES)
                return 0;
            if ((unsigned char)raw[i] >= 128)
                return 0;
            out[j++] = raw[i];
        }
    }
    out[j] = 0;
    return had_escape && zvc_pack_name_valid(out);
}

int zvc_walk_dir(long dir, int stored, ZvcDirVisit visit, void *arg)
{
    uint8_t buf[1024];
    char decoded[ZVC_PACK_NAME_BYTES];
    for (;;) {
        long n = CALL(217, dir, buf, sizeof(buf));
        if (n == -4)
            continue;
        if (n <= 0)
            return (int)n;
        for (long off = 0; off < n;) {
            if (n - off < 20)
                return -5;
            u32 len = buf[off + 16] | (u32)buf[off + 17] << 8;
            if (len < 20 || off + len > n)
                return -5;
            const char *name = (const char *)buf + off + 19;
            u32 cap = len - 19;
            u32 size = 0;
            while (size < cap && name[size])
                size++;
            uint8_t type = buf[off + 18];
            off += len;
            if ((type == 8 || !type) && size < cap && size < ZVC_PACK_NAME_BYTES &&
                zvc_pack_name_valid(name)) {
                const char *logical = stored && decode_disk_name(decoded, name) ? decoded : name;
                /* A legacy literal and its encoded replacement count once. */
                if (stored && logical == name) {
                    char disk[256];
                    int encoded = encode_disk_name(disk, name);
                    if (encoded < 0)
                        continue;
                    if ((u32)encoded != size) {
                        long fd = zvc_open_relative(dir, disk);
                        if (fd >= 0) {
                            CALL(6, fd, 0, 0);
                            continue;
                        }
                    }
                }
                int rc = visit(dir, logical, arg);
                if (rc)
                    return rc;
            }
        }
    }
}

int zvc_active_name(char name[ZVC_PACK_NAME_BYTES])
{
    int n = zvc_read_all(CALL(5, ZVC_ACTIVE_NAME, O_NOFOLLOW | O_NONBLOCK, 0),
                         (uint8_t *)name, ZVC_PACK_NAME_BYTES);
    if (n > 0 && n < ZVC_PACK_NAME_BYTES) {
        name[n] = 0;
        char disk[256];
        if (zvc_name_length(name) == (u32)n && zvc_pack_name_valid(name) && encode_disk_name(disk, name) >= 0)
            return n;
    }
    name[0] = 0;
    return n < 0 ? n : -22;
}

int zvc_write_active_name(const char *name)
{
    char disk[256];
    if (name[0] && !zvc_pack_name_valid(name))
        return -22;
    if (encode_disk_name(disk, name) < 0)
        return -36;
    if (name[0])
        return zvc_replace_file(ZVC_ACTIVE_NAME, ZVC_NAME_TMP, name, zvc_name_length(name));
    int rc = (int)CALL(10, ZVC_ACTIVE_NAME, 0, 0);
    return rc == -2 ? 0 : rc;
}

int zvc_open_pack_store(int create)
{
    long dir = CALL(5, ZVC_PACK_DIR, O_DIRECTORY | O_NOFOLLOW, 0);
    if (dir != -2 || !create)
        return (int)dir;
    int rc = (int)CALL(39, ZVC_PACK_DIR, 0700, 0);
    if (rc && rc != -17)
        return rc;
    rc = zvc_sync_directory(ZVC_SETTINGS);
    return rc ? rc : (int)CALL(5, ZVC_PACK_DIR, O_DIRECTORY | O_NOFOLLOW, 0);
}

/* Prefer canonical storage. A pre-codec literal percent name may already
 * exist, but never borrow another logical name's encoded disk entry. */
static int disk_name(char disk[256], const char *name)
{
    if (!zvc_pack_name_valid(name))
        return -22;
    int len = encode_disk_name(disk, name);
    if (len < 0 || (u32)len == zvc_name_length(name))
        return len;
    char decoded[ZVC_PACK_NAME_BYTES];
    if (decode_disk_name(decoded, name))
        return len;
    for (u32 i = 0; name[i]; i++)
        if ((unsigned char)name[i] >= 128)
            return len;
    int dir = zvc_open_pack_store(0);
    if (dir < 0)
        return dir;
    long fd = zvc_open_relative(dir, disk);
    if (fd == -2) {
        fd = zvc_open_relative(dir, name);
        if (fd >= 0) {
            len = (int)zvc_name_length(name);
            zvc_copy(disk, name, (u32)len + 1);
        }
    }
    if (fd >= 0)
        CALL(6, fd, 0, 0);
    CALL(6, dir, 0, 0);
    return fd < 0 && fd != -2 ? (int)fd : len;
}

static int pack_path(char path[], const char *name)
{
    zvc_copy(path, ZVC_PACK_DIR "/", sizeof(ZVC_PACK_DIR));
    int len = disk_name(path + sizeof(ZVC_PACK_DIR), name);
    return len < 0 ? len : 0;
}

int zvc_read_pack(long dir, const char *name, uint8_t *bytes)
{
    char disk[256];
    int len = disk_name(disk, name);
    return len < 0 ? len : zvc_read_all(zvc_open_relative(dir, disk), bytes, BUNDLE_MAX);
}

int zvc_write_pack(const char *name, const uint8_t *bytes, u32 size)
{
    char path[sizeof(ZVC_PACK_DIR) + 256];
    int rc = pack_path(path, name);
    return rc ? rc : zvc_replace_file(path, STORE_TMP, bytes, size);
}

int zvc_delete_pack(const char *name)
{
    char path[sizeof(ZVC_PACK_DIR) + 256];
    int rc = pack_path(path, name);
    return rc ? rc : (int)CALL(10, path, 0, 0);
}

int zvc_validate_pack(const uint8_t *bytes, int size)
{
    LvState view;
    u32 digest;
    return zvc_parse_bundle(bytes, size, &view, &digest);
}

#ifdef ZVC_BOOT_STORAGE
u32 zvc_prior_bundle_digest;
int zvc_prior_bundle_valid;
static uint8_t probe[BUNDLE_MAX];

static int first_pack(long dir, const char *name, void *arg)
{
    char *first = arg;
    if ((!first[0] || zvc_pack_compare(name, first) < 0) &&
        !zvc_validate_pack(probe, zvc_read_pack(dir, name, probe)))
        zvc_copy(first, name, zvc_name_length(name) + 1);
    return 0;
}

int zvc_prepare_pack(uint8_t *bytes, int *legacy, int *recovered,
                     LvState *view, u32 *digest)
{
    zvc_prior_bundle_valid = 0;
    int size = zvc_read_all(CALL(5, ZVC_LOOK_PATH, O_NOFOLLOW | O_NONBLOCK, 0), bytes, BUNDLE_MAX);
    int dir = zvc_open_pack_store(0);
    if (dir < 0 && dir != -2)
        goto fallback;
    char name[ZVC_PACK_NAME_BYTES];
    char first[ZVC_PACK_NAME_BYTES];
    first[0] = 0;
    zvc_active_name(name);
    int named_size = dir < 0 || !name[0] ? -2 : zvc_read_pack(dir, name, probe);
    if (!zvc_parse_bundle(probe, named_size, view, digest))
        goto activate;
    if (dir >= 0 && zvc_walk_dir(dir, 1, first_pack, first))
        goto fallback;
    if (first[0]) {
        zvc_copy(name, first, zvc_name_length(first) + 1);
        named_size = zvc_read_pack(dir, name, probe);
        /* A rejected named candidate may have partially filled the view. */
        for (u32 i = 0; i < sizeof(*view); ++i)
            ((uint8_t *)view)[i] = 0;
        if (!zvc_parse_bundle(probe, named_size, view, digest))
            goto activate;
        goto fallback;
    }
    *legacy = 1;
    goto fallback;

activate:
    /* Each independent copy is read once. The parsed named copy is valid
     * for the active bytes only after equality or successful recovery. */
    if (size != named_size || !zvc_bytes_equal(bytes, probe, (u32)size)) {
        u32 prior = 0;
        int had_prior = !zvc_bundle_digest(bytes, size, &prior);
        if (zvc_replace_file(ZVC_LOOK_PATH, ZVC_LOOK_TMP, probe, (u32)named_size))
            goto fallback;
        zvc_prior_bundle_digest = prior;
        zvc_prior_bundle_valid = had_prior;
        *recovered = 1;
        size = named_size;
        zvc_copy(bytes, probe, (u32)size);
    }
    if (first[0] && !zvc_write_active_name(name))
        zvc_sync_directory(ZVC_SETTINGS);
    goto done;

fallback:
    for (u32 i = 0; i < sizeof(*view); ++i)
        ((uint8_t *)view)[i] = 0;
    int status = zvc_parse_bundle(bytes, size, view, digest);
    if (status)
        size = status;
done:
    if (dir >= 0)
        CALL(6, dir, 0, 0);
    return size;
}

int zvc_migrate_pack(const uint8_t *bytes, u32 size)
{
    char name[ZVC_PACK_NAME_BYTES];
    if (zvc_active_name(name) <= 0 || zvc_name_length(name) > 255)
        zvc_copy(name, "Default.bin", sizeof("Default.bin"));
    long dir = zvc_open_pack_store(1);
    if (dir < 0)
        return (int)dir;
    int rc = zvc_write_pack(name, bytes, size);
    if (!rc)
        rc = (int)CALL(118, dir, 0, 0);
    CALL(6, dir, 0, 0);
    if (!rc)
        rc = zvc_write_active_name(name);
    return rc ? rc : zvc_sync_directory(ZVC_SETTINGS);
}
#endif

#define ADJ_MAGIC 0x31414c5au /* ZLA1 */
#define ADJ_LEGACY_LIMIT 128u
#define ADJ_LIMIT 256u

typedef struct {
    u32 crc;
    ZvcLookAdjust adjust;
    int8_t sharpness;
    uint8_t reserved;
} LookAdjustment;

typedef struct {
    u32 magic, count;
    LookAdjustment records[ADJ_LIMIT]; /* Oldest first. */
    u32 crc;
} AdjustmentStore;

#define ADJ_LEGACY_SIZE (offsetof(AdjustmentStore, records) + ADJ_LEGACY_LIMIT * sizeof(LookAdjustment) + 4u)
_Static_assert(ADJ_LEGACY_SIZE == 1548 && sizeof(AdjustmentStore) == 3084, "adjustment file formats");

/* A positive result is the validated on-disk size, kept for rollback. */
static int load_adjustments(AdjustmentStore *store)
{
    for (u32 i = 0; i < sizeof(*store); i++)
        ((uint8_t *)store)[i] = 0;
    int n = zvc_read_all(CALL(5, ZVC_ADJ_PATH, O_NOFOLLOW | O_NONBLOCK, 0),
                         (uint8_t *)store, sizeof(*store));
    u32 limit = n == sizeof(*store) ? ADJ_LIMIT : n == ADJ_LEGACY_SIZE ? ADJ_LEGACY_LIMIT : 0;
    if (limit && store->magic == ADJ_MAGIC && store->count <= limit &&
        zvc_crc32(store, (u32)n - 4) == zvc_le32((const uint8_t *)store + n - 4)) {
        for (u32 i = 0; i < store->count; i++) {
            const LookAdjustment *item = &store->records[i];
            if (!zvc_adjust_valid(item->adjust) || item->reserved ||
                (!zvc_sharpness_valid(item->sharpness) && item->sharpness != ZVC_SHARPNESS_NATIVE))
                goto reset;
        }
        return n;
    }
reset:
    for (u32 i = 0; i < sizeof(*store); i++)
        ((uint8_t *)store)[i] = 0;
    store->magic = ADJ_MAGIC;
    return n == -2 ? n : -22;
}

static int save_adjustments(AdjustmentStore *store)
{
    store->crc = zvc_crc32(store, offsetof(AdjustmentStore, crc));
    int rc = zvc_replace_file(ZVC_ADJ_PATH, ADJ_TMP, store, sizeof(*store));
    return rc ? rc : zvc_sync_directory(ZVC_SETTINGS);
}

static u32 adjustment_index(const AdjustmentStore *store, u32 crc)
{
    for (u32 i = 0; i < store->count; i++)
        if (store->records[i].crc == crc)
            return i;
    return store->count;
}

static void touch_adjustment(AdjustmentStore *store, u32 index, LookAdjustment entry)
{
    if (index == store->count) {
        if (store->count < ADJ_LIMIT)
            store->count++;
        else
            index = 0;
    }
    for (u32 i = index; i + 1 < store->count; i++)
        store->records[i] = store->records[i + 1];
    store->records[store->count - 1] = entry;
}

static void remember_slot(AdjustmentStore *store, const LvState *state, u32 slot)
{
    LookAdjustment entry = {
        state->look_crc[slot],
        state->adjust[slot], state->sharpness[slot], 0
    };
    touch_adjustment(store, adjustment_index(store, entry.crc), entry);
}

int zvc_remember_adjustments(const LvState *state, u32 selected)
{
    AdjustmentStore store, previous;
    int status = load_adjustments(&store);
    zvc_copy(&previous, &store, sizeof(previous));
    if (status == ADJ_LEGACY_SIZE)
        store.records[ADJ_LEGACY_LIMIT].crc = 0; /* The old checksum occupied this word. */
    int changed = 0;
    for (u32 slot = 1; slot < state->num_slots; slot++) {
        if (slot != selected && (state->sharpness[slot] != state->saved_sharpness[slot] ||
            !zvc_bytes_equal(&state->adjust[slot], &state->saved_adjust[slot], sizeof(ZvcLookAdjust)))) {
            remember_slot(&store, state, slot);
            changed = 1;
        }
    }
    if (selected)
        remember_slot(&store, state, selected);
    if (!changed && !selected)
        return 0;

    store.crc = zvc_crc32(&store, offsetof(AdjustmentStore, crc));
    int rc = zvc_replace_file(ZVC_ADJ_PATH, ADJ_TMP, &store, sizeof(store));
    if (rc)
        return rc;
    rc = zvc_sync_directory(ZVC_SETTINGS);
    if (rc) {
        int restored = status < 0 ? (int)CALL(10, ZVC_ADJ_PATH, 0, 0) :
            zvc_replace_file(ZVC_ADJ_PATH, ADJ_TMP, &previous, (u32)status);
        if (restored || zvc_sync_directory(ZVC_SETTINGS))
            return -117;
    }
    return rc;
}

int zvc_restore_adjustments(LvState *state, u32 legacy_matches, int touch)
{
    AdjustmentStore store;
    int status = load_adjustments(&store);
    if (status == ADJ_LEGACY_SIZE)
        store.records[ADJ_LEGACY_LIMIT].crc = 0;
    int dirty = 0;
    for (u32 slot = 1; slot < state->num_slots; slot++) {
        u32 crc = state->look_crc[slot];
        u32 index = adjustment_index(&store, crc);
        /* Older 128-entry files use the recipe CRC directly. Some 256-entry
         * builds used a pack-specific key. Promote it on first matching load. */
        if (index == store.count && status == sizeof(store)) {
            index = adjustment_index(&store, state->pack_fingerprint ^ crc);
            if (index < store.count) {
                store.records[index].crc = crc;
                dirty = 1;
            }
        }
        if (index < store.count) {
            LookAdjustment item = store.records[index];
            state->adjust[slot] = item.adjust;
            state->sharpness[slot] = item.sharpness;
            if (touch && index + 1 < store.count) {
                touch_adjustment(&store, index, item);
                dirty = 1;
            }
        } else if (status == -2 && (legacy_matches & (1u << slot))) {
            remember_slot(&store, state, slot);
            dirty = 1;
        } else {
            state->adjust[slot] = (ZvcLookAdjust){.strength10 = 10};
            state->sharpness[slot] = 0;
        }
    }
    if ((touch && status == ADJ_LEGACY_SIZE) ||
        (dirty && (status < 0 || store.crc != zvc_crc32(&store, offsetof(AdjustmentStore, crc)))))
        return save_adjustments(&store);
    return 0;
}

#define PACK_SEL_MAGIC 0x3153505au /* ZPS1 */
#define PACK_SEL_LIMIT 32u

typedef struct {
    u32 fingerprint, slot;
} PackSelection;

typedef struct {
    u32 magic, count;
    PackSelection records[PACK_SEL_LIMIT]; /* Oldest first. */
    u32 crc;
} PackSelections;

_Static_assert(sizeof(PackSelections) == 268, "pack selection file format");

static void load_pack_selections(PackSelections *store)
{
    int n = zvc_read_all(CALL(5, ZVC_PACK_SEL_PATH, O_NOFOLLOW | O_NONBLOCK, 0),
                         (uint8_t *)store, sizeof(*store));
    if (n == sizeof(*store) && store->magic == PACK_SEL_MAGIC && store->count <= PACK_SEL_LIMIT &&
        store->crc == zvc_crc32(store, offsetof(PackSelections, crc)))
        return;
    for (u32 i = 0; i < sizeof(*store); i++)
        ((uint8_t *)store)[i] = 0;
    store->magic = PACK_SEL_MAGIC;
}

static u32 pack_selection_index(const PackSelections *store, u32 fingerprint)
{
    for (u32 i = 0; i < store->count; i++)
        if (store->records[i].fingerprint == fingerprint)
            return i;
    return store->count;
}

u32 zvc_recall_pack_selection(const LvState *state)
{
    PackSelections store;
    load_pack_selections(&store);
    u32 index = pack_selection_index(&store, state->pack_fingerprint);
    if (index == store.count || store.records[index].slot >= state->num_slots)
        return 0;
    return store.records[index].slot;
}

#ifndef ZVC_BOOT_STORAGE
static int touch_pack_selection(PackSelections *store, const LvState *state)
{
    if (state->num_slots <= 1 || state->saved_sel >= state->num_slots)
        return 0;
    u32 index = pack_selection_index(store, state->pack_fingerprint);
    if (index + 1 == store->count && store->records[index].slot == state->saved_sel)
        return 0;
    if (index == store->count) {
        if (store->count < PACK_SEL_LIMIT)
            store->count++;
        else
            index = 0;
    }
    for (u32 i = index; i + 1 < store->count; i++)
        store->records[i] = store->records[i + 1];
    store->records[store->count - 1] = (PackSelection){state->pack_fingerprint, state->saved_sel};
    return 1;
}

static void save_pack_selections(PackSelections *store)
{
    store->crc = zvc_crc32(store, offsetof(PackSelections, crc));
    /* zvc.cfg remains authoritative for the live pack if the cache write fails. */
    if (!zvc_replace_file(ZVC_PACK_SEL_PATH, ZVC_PACK_SEL_PATH ".new", store, sizeof(*store)))
        zvc_sync_directory(ZVC_SETTINGS);
}

void zvc_remember_pack_selection(const LvState *state)
{
    PackSelections store;
    load_pack_selections(&store);
    if (touch_pack_selection(&store, state))
        save_pack_selections(&store);
}

void zvc_remember_pack_switch(const LvState *previous, const LvState *next)
{
    PackSelections store;
    load_pack_selections(&store);
    /* Keep a recalled entry from being evicted while recording the outgoing pack. */
    int dirty = 0;
    if (previous->pack_fingerprint != next->pack_fingerprint) {
        if (pack_selection_index(&store, next->pack_fingerprint) < store.count)
            dirty = touch_pack_selection(&store, next);
        dirty |= touch_pack_selection(&store, previous);
    }
    dirty |= touch_pack_selection(&store, next);
    if (dirty)
        save_pack_selections(&store);
}

#endif

void zvc_config_from_view(ZvcConfigState *cfg, const LvState *state, u32 selected)
{
    zvc_copy(cfg->selected_id, state->look_ids[selected], ZVC_LOOK_ID_BYTES);
    for (u32 slot = 1; slot < NUM_SLOTS; slot++) {
        zvc_copy(cfg->looks[slot - 1].id, state->look_ids[slot], ZVC_LOOK_ID_BYTES);
        cfg->looks[slot - 1].adjust = state->adjust[slot];
        cfg->sharpness[slot - 1] = state->sharpness[slot];
    }
    cfg->flags = state->shortcut_enabled ? ZVC_CFG_LUT_SHORTCUT : 0u;
    cfg->native_sharpness = 0;
    if (selected && zvc_sharpness_valid(state->native_sharpness)) {
        cfg->flags |= ZVC_CFG_NATIVE_SHARPNESS;
        cfg->native_sharpness = (int8_t)state->native_sharpness;
    }
    zvc_cfg_seal(cfg);
}
