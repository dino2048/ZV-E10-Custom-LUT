#include <stdint.h>
#include "dyn_look.h"

#define COORD_VA      0x63de876eu
#define GRID_VA       0x63dec4a8u
#define GAMMA_SITE_VA 0x63e28338u
#define GAMMA_CAVE_VA 0x63e2e474u
#define PGAMMA_VA     0x63e1a9b2u

#define NR_WRITE      4
#define FD_SEL        0x7E57u
#define FD_MASK       0x7E58u
#define FD_STAT       0x7E59u
#define FD_ADJ        0x7E5Au
#define FD_TONE       0x7E5Bu


extern const uint32_t STOCK_GAMMA[96];
extern const uint32_t ZERO_GRID_1620[405];

static ZvcLookSlotPacket catalog[MAX_DYN_LOOKS];
static uint32_t catalog_count, catalog_digest, staging_count, staging_slots;
static ZvcLookAdjust adjust = {0, 0, 0, 0, 0, 10};

/* Tasks can retain exported pointers and the hardware adapter never reports
 * that it dropped one, so a published grid bank can never be released. Spending
 * a fresh bank per transaction drains the eight-bank reserve during an ordinary
 * editing session, after which the loader answers -ENOSPC.
 *
 * A palette transaction only rewrites matrix and gamma: grid1620 is copied
 * through from the live slot, so the grid it stages is byte-identical to what
 * the working bank already holds. Such a transaction points at that bank
 * instead of allocating, so editing costs nothing. Content that really changed
 * still gets a fresh bank - the reserve is spent only on genuinely new looks. */
#define MAX_HOT_GRID_BANKS 8u
typedef uint32_t GridRow[10][405];
static GridRow boot_grids[MAX_DYN_LOOKS] __attribute__((aligned(16)));
static GridRow *scaled_grids = boot_grids, *staged_grids;
/* Leading rows of scaled_grids that hold grid built from catalog[]. */
static uint32_t pool_rows;
/* Set when staged_grids was allocated for this transaction. A re-used bank is
 * never freed - the hardware may still be reading through it. */
static uint32_t staged_grids_owned;
static uint32_t hot_grid_banks, hot_staging, hot_selection, hot_prepared;
static ZvcLookAdjust hot_adjust;
static ZvcLookSlotPacket staged_catalog[ZVC_VISIBLE_LOOKS];
static void *(*fn_vmalloc)(unsigned long);
static void (*fn_vfree)(const void *);
static uint16_t grid_ready[MAX_DYN_LOOKS];

volatile ZvcLiveSnapshot snapshots[2];
volatile uint32_t generation;
volatile uint32_t zvc_photo_gamma_active;
static volatile uint32_t load_busy;
volatile uint32_t zvc_last_sampled[ZVC_HOOK_COUNT];

static unsigned long (*fn_copy_from_user)(void *, const void *, unsigned long);
static int (*fn_capable)(int);

extern unsigned long kallsyms_lookup_name(const char *name);
extern int printk(const char *fmt, ...);
extern int stop_machine(int (*fn)(void *), void *data, const void *cpus);
extern void on_each_cpu(void (*func)(void *), void *info, int wait);

extern void stub_entry(void);
extern void photo_gamma_entry(void);
extern void preview_gamma_entry(void);
extern void grid_adapter_entry(uint8_t *dest, const uint8_t *compact);

static uint32_t *syscall_table;
static uint32_t orig_write;

static inline int scale_s7(int v, int s_q10) {
    int mag = (v < 0) ? -v : v;
    int sc = (mag * s_q10 + 512) >> 10;
    int res = (v < 0) ? -sc : sc;
    return (res < -64) ? -64 : ((res > 63) ? 63 : res);
}

static void scale_grid(uint32_t *dest, const uint32_t *src, int s_q10) {
    for (int i = 0; i < 405; i++) {
        uint32_t w = src[i];
        int a = (int)((w >> 16) & 0x7Fu); if (a >= 64) a -= 128;
        int b = (int)((w >> 8)  & 0x7Fu); if (b >= 64) b -= 128;
        int c = (int)( w        & 0x7Fu); if (c >= 64) c -= 128;
        int as = scale_s7(a, s_q10);
        int bs = scale_s7(b, s_q10);
        int cs = scale_s7(c, s_q10);
        dest[i] = (((uint32_t)(as & 0x7Fu)) << 16) |
                         (((uint32_t)(bs & 0x7Fu)) << 8)  |
                          ((uint32_t)(cs & 0x7Fu));
    }
}


static inline void data_barrier(void)
{
    __asm__ volatile(".inst 0xf57ff05b" ::: "memory"); /* dmb ish */
}

static int try_lock_writer(void)
{
    uint32_t old, failed;
    do {
        __asm__ volatile(
            ".arch armv7-a\n"
            "ldrex %0, [%2]\n"
            "cmp %0, #0\n"
            "bne 1f\n"
            "strex %1, %3, [%2]\n"
            "b 2f\n"
            "1: clrex\n"
            "2:\n"
            ".arch armv5te\n"
            : "=&r"(old), "=&r"(failed)
            : "r"(&load_busy), "r"(1u)
            : "cc", "memory");
        if (old)
            return 0;
    } while (failed);
    data_barrier();
    return 1;
}

void zvc_read_snapshot(ZvcLiveSnapshot *snapshot)
{
    uint32_t observed;
    do {
        observed = generation;
        data_barrier();
        uint8_t *dest = (uint8_t *)snapshot;
        const volatile uint8_t *source = (const volatile uint8_t *)&snapshots[observed & 1u];
        for (unsigned int i = 0; i < sizeof(*snapshot); i++)
            dest[i] = source[i];
        data_barrier();
    } while (observed != generation);
}

int zvc_read_gamma_gate(uint32_t *out_generation, uint32_t *out_sel, uint32_t *out_mask)
{
    for (unsigned int tries = 0; tries < 8u; tries++) {
        uint32_t observed = generation;
        data_barrier();
        const volatile ZvcLiveSnapshot *src = &snapshots[observed & 1u];
        uint32_t sel = src->sel;
        uint32_t mask = src->mask;
        data_barrier();
        if (observed == generation) {
            *out_generation = observed;
            *out_sel = sel;
            *out_mask = mask;
            return 1;
        }
    }
    *out_generation = generation;
    *out_sel = 0;
    *out_mask = 0;
    return 0;
}

int zvc_read_coord_snapshot(ZvcCoordSnapshot *out)
{
    for (unsigned int tries = 0; tries < 8u; tries++) {
        uint32_t observed = generation;
        data_barrier();
        const volatile ZvcLiveSnapshot *src = &snapshots[observed & 1u];
        out->generation = observed;
        out->sel = src->sel;
        out->mask = src->mask;
        if (out->sel) {
            for (unsigned int i = 0; i < 9u; i++)
                out->matrix[i] = src->matrix[i];
            for (unsigned int i = 0; i < 8u; i++)
                out->coef[i] = src->coef[i];
        }
        data_barrier();
        if (observed == generation)
            return 1;
    }
    out->generation = generation;
    out->sel = 0;
    out->mask = 0;
    return 0;
}

int zvc_read_grid_snapshot(ZvcGridSnapshot *out)
{
    for (unsigned int tries = 0; tries < 8u; tries++) {
        uint32_t observed = generation;
        data_barrier();
        const volatile ZvcLiveSnapshot *src = &snapshots[observed & 1u];
        out->generation = observed;
        out->sel = src->sel;
        out->mask = src->mask;
        out->restore_grid = src->restore_grid;
        out->grid = src->grid;
        data_barrier();
        if (observed == generation)
            return 1;
    }
    out->generation = generation;
    out->sel = 0;
    out->mask = 0;
    out->restore_grid = 0;
    out->grid = ZERO_GRID_1620;
    return 0;
}

static void build_color(volatile ZvcLiveSnapshot *out, const ZvcLookSlotPacket *look,
                        int blend, int saturation)
{
    static const int16_t eye[9] = {1024, 0, 0, 0, 1024, 0, 0, 0, 1024};
    static const int weights[3] = {306, 601, 117};
    int matrix[9];
    for (unsigned int i = 0; i < 9; i++)
        matrix[i] = eye[i] + (((look->matrix[i] - eye[i]) * blend + 512) >> 10);
    int gain = 1024 + saturation * 64;
    for (unsigned int row = 0; row < 3; row++)
        for (unsigned int col = 0; col < 3; col++) {
            int acc = 0;
            for (unsigned int k = 0; k < 3; k++) {
                int mix = ((1024 - gain) * weights[k]) >> 10;
                if (row == k)
                    mix += gain;
                acc += mix * matrix[k * 3 + col];
            }
            out->matrix[row * 3 + col] = (int16_t)((acc + 512) >> 10);
        }

    /* A packet carrying all-zero chroma gains has no colour intent: zero gain
       would wipe Cr/Cb and render a grey frame. Treat it as neutral instead so
       the stock passthrough packet stays coloured. */
    int zero_gain = !(look->coef[4] | look->coef[5] | look->coef[6] | look->coef[7]);
    for (unsigned int i = 0; i < 8; i++) {
        int neutral = i < 4 ? 0 : 128;
        int src = (i >= 4 && zero_gain) ? 128 : look->coef[i];
        int value = neutral + (((src - neutral) * blend + 512) >> 10);
        if (i >= 4)
            value = (value * (1024 + saturation * 48) + 512) >> 10;
        out->coef[i] = (int16_t)(value > 255 ? 255 : value);
    }
}

static void publish(uint32_t sel, uint32_t mask)
{
    uint32_t next = generation + 1;
    volatile ZvcLiveSnapshot *out = &snapshots[next & 1u];
    const ZvcLookSlotPacket *look = sel ? &catalog[sel - 1] : 0;
    unsigned int strength = adjust.strength10;
    int blend = (int)((strength * 52429u + 256u) >> 9);
    int low = adjust.contrast - adjust.shadows;
    int high = adjust.contrast + adjust.highlights;
    unsigned int floor = adjust.fade * 18u;
    uint32_t prev = 0;

    out->generation = next;
    out->sel = sel;
    out->mask = mask;
    out->tone_low = low;
    out->tone_high = high;
    out->fade_floor = floor;
    out->strength10 = strength;
    out->restore_grid = snapshots[generation & 1u].restore_grid;
    if (sel && (mask & 8u))
        out->restore_grid = next ? next : 1u;
    out->grid = ZERO_GRID_1620;

    if (look) {
        build_color(out, look, blend, adjust.saturation);
        if (look->grid_enabled) {
            uint32_t *grid = scaled_grids[sel - 1][strength - 1];
            uint16_t bit = (uint16_t)(1u << (strength - 1));
            if (!(grid_ready[sel - 1] & bit)) {
                scale_grid(grid, look->grid1620, blend);
                grid_ready[sel - 1] |= bit;
            }
            out->grid = grid;
        }
    }

    for (unsigned int i = 0; i < 96; i++) {
        int base = (int)STOCK_GAMMA[i];
        int target = look ? (int)look->gamma96[i] : base;
        int x = base + (((target - base) * blend + 512) >> 10);
        uint32_t y = zvc_tone_ordinate(x, low, high, floor);
        if (y < prev)
            y = prev;
        out->gamma[i] = (uint32_t)y;
        prev = y;
    }
    data_barrier();
    zvc_photo_gamma_active = (sel && (mask & 4u)) ? 1u : 0u;
    generation = next;
}

static long stage_look(const void *buf, unsigned long count)
{
    static ZvcLookSlotPacket packet;
    if (!staging_count || hot_prepared || !buf || count != sizeof(packet))
        return -22;
    /* The loader is privileged and ARM's copy helper is below access_ok(). */
    if ((uintptr_t)buf > UINTPTR_MAX - sizeof(packet) ||
        fn_copy_from_user(&packet, buf, sizeof(packet)))
        return -14;

    uint32_t slot = packet.slot_idx;
    if (slot >= staging_count || packet.grid_enabled > 1 || packet.pad0)
        return -22;
    for (unsigned int i = 0; i < 9; i++)
        if (packet.matrix[i] < -4096 || packet.matrix[i] > 4096)
            return -22;
    for (unsigned int i = 0; i < 8; i++)
        if (packet.coef[i] < (i < 4 ? -256 : 0) || packet.coef[i] > 255)
            return -22;
    for (unsigned int i = 0; i < 96; i++)
        if (packet.gamma96[i] > 1023 || (i && packet.gamma96[i] < packet.gamma96[i - 1]))
            return -22;
    for (unsigned int i = 0; i < 405; i++)
        packet.grid1620[i] &= 0x007F7F7Fu;
    if (hot_staging)
        staged_catalog[slot] = packet;
    else
        catalog[slot] = packet;
    staging_slots |= 1u << slot;
    return 0;
}

/* True when the working bank already holds the grid this transaction would
 * build. Only the leading `rows` slots are checked, which is what lets a
 * one-slot palette transaction match the eighteen-slot bank a bundle install
 * published - staging_count shrinks to one, but catalog[] keeps every row. The
 * blend must agree too: another strength rescales the grid to different values,
 * and rewriting rows the adapter may still be reading would tear the image. */
static int pool_matches(uint32_t rows, unsigned int strength)
{
    if (rows > pool_rows || adjust.strength10 != strength)
        return 0;
    for (uint32_t i = 0; i < rows; i++) {
        if (staged_catalog[i].grid_enabled != catalog[i].grid_enabled)
            return 0;
        if (!catalog[i].grid_enabled)
            continue;
        for (unsigned int j = 0; j < 405; j++)
            if (staged_catalog[i].grid1620[j] != catalog[i].grid1620[j])
                return 0;
    }
    return 1;
}

static void clear_staging(void)
{
    if (staged_grids && staged_grids_owned)
        fn_vfree(staged_grids);
    staged_grids = 0;
    staged_grids_owned = 0;
    staging_count = staging_slots = hot_staging = hot_prepared = 0;
}

static long hot_catalog_control(unsigned long command, uint32_t arg)
{
    if (command > ZVC_CATALOG_HOT_BEGIN &&
        command <= ZVC_CATALOG_HOT_BEGIN + ZVC_VISIBLE_LOOKS) {
        if (staging_count)
            return -16;
        if (!catalog_count || catalog_digest != arg)
            return -22;
        if (generation == UINT32_MAX)
            return -75;
        staging_count = command - ZVC_CATALOG_HOT_BEGIN;
        hot_staging = 1;
        return 0;
    }
    if (!hot_staging)
        return -22;
    if (command == ZVC_CATALOG_HOT_ABORT) {
        clear_staging();
        return 0;
    }
    if (command >= ZVC_CATALOG_HOT_SELECT &&
        command <= ZVC_CATALOG_HOT_SELECT + staging_count) {
        if (hot_prepared || staging_slots != (1u << staging_count) - 1u ||
            arg >> 28 || !zvc_adjust_valid(zvc_unpack_adjust(arg)))
            return -22;
        uint32_t rows = 0;
        staged_grids = 0;
        staged_grids_owned = 0;
        for (unsigned int i = 0; i < staging_count; i++)
            if (staged_catalog[i].grid_enabled)
                rows = staging_count;
        if (rows && !pool_matches(rows, zvc_unpack_adjust(arg).strength10)) {
            if (hot_grid_banks >= MAX_HOT_GRID_BANKS || !fn_vmalloc || !fn_vfree)
                return -28;
            staged_grids = fn_vmalloc(rows * sizeof(GridRow));
            if (!staged_grids)
                return -12;
            staged_grids_owned = 1;
        }
        hot_selection = command - ZVC_CATALOG_HOT_SELECT;
        hot_adjust = zvc_unpack_adjust(arg);
        hot_prepared = 1;
        return 0;
    }
    if (command != ZVC_CATALOG_HOT_COMMIT || !hot_prepared)
        return -22;
    for (unsigned int i = 0; i < staging_count; i++) {
        catalog[i] = staged_catalog[i];
        /* A re-used bank already holds these rows scaled at this strength;
         * dropping the bits would rewrite them in place under the adapter. */
        if (staged_grids_owned)
            grid_ready[i] = 0;
    }
    if (staged_grids) {
        scaled_grids = staged_grids;
        if (staged_grids_owned) {
            hot_grid_banks++;
            pool_rows = staging_count;
        }
    }
    staged_grids = 0;
    catalog_count = staging_count;
    catalog_digest = arg;
    adjust = hot_adjust;
    publish(hot_selection, snapshots[generation & 1u].mask);
    clear_staging();
    return 0;
}

static long catalog_control(unsigned long command, uint32_t digest)
{
    if (command > ZVC_CATALOG_HOT_BEGIN)
        return hot_catalog_control(command, digest);
    if (command == ZVC_CATALOG_MATCH)
        return catalog_count && catalog_digest == digest ? 0 : -22;
    /* The bank is sealed before any pointer to a derived grid is published. */
    if (catalog_count)
        return -16;
    if (command == ZVC_CATALOG_ABORT) {
        staging_count = staging_slots = 0;
        return 0;
    }
    if (command == ZVC_CATALOG_COMMIT) {
        if (!staging_count || staging_slots != (1u << staging_count) - 1u)
            return -22;
        catalog_count = staging_count;
        catalog_digest = digest;
        /* boot_grids is the working bank from here on. */
        pool_rows = staging_count;
        staging_count = staging_slots = 0;
        return 0;
    }
    if (!command || command > MAX_DYN_LOOKS)
        return -22;
    if (staging_count)
        return -16;
    staging_count = command;
    staging_slots = 0;
    return 0;
}

static long control(unsigned int fd, const void *buf, unsigned long count)
{
    uint32_t sel = snapshots[generation & 1u].sel;
    uint32_t mask = snapshots[generation & 1u].mask;
    uint32_t packed = (uint32_t)(uintptr_t)buf;
    ZvcLookAdjust next = adjust;
    if (fd == ZVC_FD_LOAD || fd == ZVC_FD_CATALOG) {
        if (!fn_capable(21)) /* CAP_SYS_ADMIN */
            return -1;
        return fd == ZVC_FD_LOAD ? stage_look(buf, count) : catalog_control(count, packed);
    }
    if (hot_staging && fd != FD_STAT)
        return -16;
    switch (fd) {
    case ZVC_FD_APPLY:
        if (packed >> 28 || count > catalog_count)
            return -22;
        next = zvc_unpack_adjust(packed);
        sel = count;
        break;
    case FD_SEL:
        if (count > catalog_count)
            return -22;
        sel = count;
        break;
    case FD_ADJ:
        if (count >> 16)
            return -22;
        if ((count & 255) < 7 || (count & 255) > 25 ||
            ((count >> 8) & 255) < 7 || ((count >> 8) & 255) > 25)
            return -22;
        next.contrast = (int8_t)((int)(count & 255) - 16);
        next.saturation = (int8_t)((int)((count >> 8) & 255) - 16);
        break;
    case FD_TONE:
        if ((count & 255) < 7 || (count & 255) > 25 ||
            ((count >> 8) & 255) < 7 || ((count >> 8) & 255) > 25)
            return -22;
        next.highlights = (int8_t)((int)(count & 255) - 16);
        next.shadows = (int8_t)((int)((count >> 8) & 255) - 16);
        next.fade = (count >> 16) & 255;
        next.strength10 = (count >> 24) & 255;
        break;
    case FD_MASK:
        if (count > 15)
            return -22;
        mask = count;
        break;
    case FD_STAT:
        printk("zvc_fl4: generation=%u sel=%u mask=%x strength=%u catalog=%u\n",
               generation, sel, mask, (unsigned int)adjust.strength10, catalog_count);
        printk("zvc_fl4: sampled coord=%u photo=%u preview=%u grid=%u\n",
               zvc_last_sampled[ZVC_COORD], zvc_last_sampled[ZVC_PHOTO_GAMMA],
               zvc_last_sampled[ZVC_PREVIEW_GAMMA], zvc_last_sampled[ZVC_GRID]);
        return 0;
    default:
        return -22;
    }
    if (!zvc_adjust_valid(next))
        return -22;
    if (generation == UINT32_MAX)
        return -75;
    adjust = next;
    publish(sel, mask);
    return 0;
}

long zvc_write_hook(unsigned int fd, const void *buf, unsigned long count)
{
    if (fd < FD_SEL || fd > ZVC_FD_CATALOG)
        return ((long (*)(unsigned int, const void *, unsigned long))orig_write)(fd, buf, count);
    if (!try_lock_writer())
        return -16;
    long result = control(fd, buf, count);
    data_barrier();
    load_busy = 0;
    return result;
}

static const unsigned char coord_orig[12] = {
    0x00, 0xf0, 0xaa, 0xfb, 0x28, 0x46, 0x21, 0x46, 0xbd, 0xe8, 0x70, 0x40
};
static const unsigned char grid_orig[12] = {
    0x38, 0xb5, 0x0c, 0x46, 0x05, 0x46, 0x50, 0xb1, 0x01, 0xf1, 0x99, 0x01
};
static const unsigned char cave_orig[12] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};
static const unsigned char pgamma_orig[14] = {
    0x21, 0x46, 0x4f, 0xf4, 0xc0, 0x72, 0xc7, 0xf8, 0x24, 0x04, 0x07, 0xf5, 0x1f, 0x70
};
static const uint32_t gamma_site_orig  = 0xbe78f606u; /* 06 f6 78 be = b.w 0x66902c */
static const uint32_t gamma_site_patch = 0xb89cf006u; /* 06 f0 9c b8 = b.w 0x63e2e474 */

static unsigned char coord_patch[12];
static unsigned char grid_patch[12];
static unsigned char cave_patch[12];
static unsigned char pgamma_patch[14];

static int bytes_equal(const unsigned char *a, const unsigned char *b, int n) {
    for (int i = 0; i < n; i++) if (a[i] != b[i]) return 0;
    return 1;
}

static void build_movwt_jump(unsigned char out[12], uint32_t target, int use_blx) {
    uint16_t lo = (uint16_t)target, hi = (uint16_t)(target >> 16);
    unsigned imm4, i, imm3, imm8;
    imm4 = (lo >> 12) & 0xf; i = (lo >> 11) & 1; imm3 = (lo >> 8) & 7; imm8 = lo & 0xff;
    uint16_t mw1 = 0xf240 | (i << 10) | imm4;
    uint16_t mw2 = (imm3 << 12) | (12 << 8) | imm8;
    imm4 = (hi >> 12) & 0xf; i = (hi >> 11) & 1; imm3 = (hi >> 8) & 7; imm8 = hi & 0xff;
    uint16_t mt1 = 0xf2c0 | (i << 10) | imm4;
    uint16_t mt2 = (imm3 << 12) | (12 << 8) | imm8;
    uint16_t jmp = use_blx ? 0x47e0 : 0x4760; /* blx r12 vs bx r12 */
    uint16_t nop = 0xbf00;
    out[0] = mw1; out[1] = mw1 >> 8;
    out[2] = mw2; out[3] = mw2 >> 8;
    out[4] = mt1; out[5] = mt1 >> 8;
    out[6] = mt2; out[7] = mt2 >> 8;
    out[8] = jmp; out[9] = jmp >> 8;
    out[10] = nop; out[11] = nop >> 8;
}

static void build_all_patches(void) {
    build_movwt_jump(coord_patch,  (uint32_t)(uintptr_t)&stub_entry, 1);
    build_movwt_jump(grid_patch,   (uint32_t)(uintptr_t)&grid_adapter_entry, 0);
    build_movwt_jump(pgamma_patch, (uint32_t)(uintptr_t)&preview_gamma_entry, 0);
    pgamma_patch[12] = 0x00; pgamma_patch[13] = 0xbf; /* nop to fill 14B */
    /* cave at 0x63b86e68: ldr.w r12, [pc, #4]; bx r12; nop; .word photo_gamma_entry */
    uint32_t pe = (uint32_t)(uintptr_t)&photo_gamma_entry;
    cave_patch[0] = 0xdf; cave_patch[1] = 0xf8; cave_patch[2] = 0x04; cave_patch[3] = 0xc0;
    cave_patch[4] = 0x60; cave_patch[5] = 0x47; cave_patch[6] = 0x00; cave_patch[7] = 0xbf;
    cave_patch[8]  = (unsigned char)(pe);
    cave_patch[9]  = (unsigned char)(pe >> 8);
    cave_patch[10] = (unsigned char)(pe >> 16);
    cave_patch[11] = (unsigned char)(pe >> 24);
}


#ifndef ZVC_INSTALL_MASK
#define ZVC_INSTALL_MASK 0xFu
#endif

typedef struct {
    uintptr_t address;
    const unsigned char *original;
    const unsigned char *patch;
    unsigned int length;
    unsigned int bit;
} PatchSite;

static void flush_patch_data(void);

static void write_site(const PatchSite *site, const unsigned char *data)
{
    volatile unsigned char *dest = (volatile unsigned char *)site->address;
    if (site->address == GAMMA_SITE_VA) {
        *(volatile uint32_t *)dest = *(const uint32_t *)data;
        return;
    }
    for (unsigned int i = 0; i < site->length; i++)
        dest[i] = data[i];
}

static int do_patch_all(void *arg)
{
    (void)arg;
    const PatchSite sites[] = {
        {GAMMA_CAVE_VA, cave_orig, cave_patch, sizeof(cave_orig), 4u},
        {COORD_VA, coord_orig, coord_patch, sizeof(coord_orig), 1u},
        {GRID_VA, grid_orig, grid_patch, sizeof(grid_orig), 2u},
        {PGAMMA_VA, pgamma_orig, pgamma_patch, sizeof(pgamma_orig), 8u},
        {GAMMA_SITE_VA, (const unsigned char *)&gamma_site_orig,
         (const unsigned char *)&gamma_site_patch, sizeof(gamma_site_orig), 4u},
    };
    const unsigned int count = sizeof(sites) / sizeof(sites[0]);
    for (unsigned int i = 0; i < count; i++)
        if (!bytes_equal((const unsigned char *)sites[i].address, sites[i].original, sites[i].length))
            return -22;

    for (unsigned int i = 0; i < count; i++) {
        if (!(ZVC_INSTALL_MASK & sites[i].bit))
            continue;
        write_site(&sites[i], sites[i].patch);
        if (bytes_equal((const unsigned char *)sites[i].address, sites[i].patch, sites[i].length))
            continue;
        do {
            if (ZVC_INSTALL_MASK & sites[i].bit)
                write_site(&sites[i], sites[i].original);
        } while (i-- != 0);
        flush_patch_data();
        for (unsigned int j = 0; j < count; j++)
            if (!bytes_equal((const unsigned char *)sites[j].address, sites[j].original, sites[j].length))
                return 1; /* retain module memory if a branch may still reach it */
        return -5;
    }
    flush_patch_data();
    return 0;
}

static void flush_line(unsigned long addr) {
    __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" :: "r"(addr) : "memory");
}

static void flush_patch_data(void) {
    flush_line(COORD_VA);
    flush_line(COORD_VA + 11);
    flush_line(GRID_VA);
    flush_line(GRID_VA + 11);
    flush_line(GAMMA_CAVE_VA);
    flush_line(GAMMA_CAVE_VA + 11);
    flush_line(GAMMA_SITE_VA);
    flush_line(PGAMMA_VA);
    flush_line(PGAMMA_VA + 13);
    __asm__ volatile(".inst 0xf57ff04f" ::: "memory");
    /* ARMv7 MP: broadcast before releasing the stopped CPUs. */
    __asm__ volatile("mcr p15, 0, %0, c7, c1, 0" :: "r"(0) : "memory");
    __asm__ volatile(".inst 0xf57ff04f\n\t.inst 0xf57ff06f" ::: "memory");
}

static void invalidate_instructions(void *arg)
{
    (void)arg;
    __asm__ volatile("mcr p15, 0, %0, c7, c5, 0" :: "r"(0) : "memory");
    __asm__ volatile(".inst 0xf57ff04f\n\t.inst 0xf57ff06f" ::: "memory");
}

int init_module(void)
{
    fn_copy_from_user = (void *)kallsyms_lookup_name("arm_copy_from_user");
    if (!fn_copy_from_user)
        fn_copy_from_user = (void *)kallsyms_lookup_name("__copy_from_user");
    fn_capable = (void *)kallsyms_lookup_name("capable");
    fn_vmalloc = (void *)kallsyms_lookup_name("vmalloc");
    fn_vfree = (void *)kallsyms_lookup_name("vfree");
    syscall_table = (uint32_t *)kallsyms_lookup_name("sys_call_table");
    if (!fn_capable || !fn_copy_from_user || !syscall_table || !syscall_table[NR_WRITE])
        return -38;

    orig_write = syscall_table[NR_WRITE];
    publish(0, 15);
    build_all_patches();
    int ret = stop_machine(do_patch_all, 0, 0);
    on_each_cpu(invalidate_instructions, 0, 1);
    if (ret) {
        printk("zvc_fl4: patch or rollback failed: %d\n", ret);
        /* Positive status pins the module, but the control ABI stays offline. */
        return ret < 0 ? ret : 0;
    }

    data_barrier();
    syscall_table[NR_WRITE] = (uint32_t)(uintptr_t)&zvc_write_hook;
    flush_line((uintptr_t)&syscall_table[NR_WRITE]);
    data_barrier();
    return 0;
}
