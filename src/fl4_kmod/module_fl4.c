/*
 * zvc_fl4.ko - Sony ZV-E10 (firmware 2.02 / 2.03) 4-pipeline ISP kernel module.
 *
 * Hook architecture (av-cam.bin load base 0x635c6000):
 *  - COORD_VA      (0x63de876e): 3x3 Q10 color matrix injection (stock ZV-E10 matrix is
 *                                constant across CCTs) and fixed 8-term chroma fallback.
 *  - FL24_VA       (0x63b0085e) / FL24_COORD_VA (0x63de8740): feeds 24-term dynamic chroma
 *                                (8 base + 2 delta sets) directly into Sony's native
 *                                interpolation path for cross-CCT adaptation.
 *  - EC_GAMMA_VA   (0x63be0182): unified single-point EC Gamma hook covering Live View,
 *                                Still JPEG, and Movie paths, adapting to sub0/sub1 axes.
 *  - GRID_VA       (0x63dec4a8): 5x9x9 3D color grid (405 packed u32 words) submission.
 *  - STYLE_COPY_VA (0x635d1990): normalizes upstream task Creative Style baseline to Standard
 *                                while LUT is active; all four stages yield automatically to
 *                                Picture Profile (PP) and Picture Effect.
 */
#include <stdint.h>
#include "dyn_look.h"
#include "de24_abi.h"

extern void zvc_de24_init(void);
extern long zvc_de24_dispatch(unsigned int fd, const void *buf, unsigned long count);

#define COORD_VA      0x63de876eu
#define GRID_VA       0x63dec4a8u
#define MOVIE_ISP_GAMMA_VA 0x63e1a9b2u
#define MOVIE_BUFFER_GAMMA_VA 0x63e1aac0u
#define EC_GAMMA_VA   0x63be0182u
#define EC_RETURN_VA  0x63be0598u
#define STYLE_COPY_VA 0x635d1990u
#if ZVC_HAS_CHROMA_READER
#define FL24_VA       0x63b0085eu
#define FL24_COORD_VA 0x63de8740u
#endif

#define NR_WRITE      4
#define FD_SEL        0x7E57u
#define FD_MASK       0x7E58u
#define FD_STAT       ZVC_FD_STAT
#define FD_ADJ        0x7E5Au
#define FD_TONE       0x7E5Bu


extern const uint32_t STOCK_GAMMA[96];
extern const uint32_t ZERO_GRID_1620[405];

typedef struct {
    ZvcLookSlotPacket fixed;
#if ZVC_ENABLE_DYNAMIC_CHROMA
    int16_t coef24[24];
#endif
} CatalogLook;
#if ZVC_ENABLE_DYNAMIC_CHROMA
_Static_assert(sizeof(CatalogLook) == sizeof(ZvcLookSlotPacket24), "catalog slot wire size");
#endif

static CatalogLook catalog[MAX_DYN_LOOKS];
static uint32_t catalog_count, catalog_digest, catalog_empty, staging_count, staging_slots;
static ZvcLookAdjust adjust = {0, 0, 0, 0, 0, 10};

/* Tasks can retain exported pointers. Keep the current and the previous hot
 * bank; the one before those is released only after a later commit has
 * published. MAX_HOT_GRID_BANKS is the fallback cap used when the kernel
 * exposes no vfree. */
#define MAX_HOT_GRID_BANKS 12u
typedef uint32_t GridRow[10][405];
static GridRow boot_grids[MAX_DYN_LOOKS] __attribute__((aligned(16)));
static GridRow *scaled_grids = boot_grids, *staged_grids;
/* Hot-import banks only. boot_grids must never enter these slots. */
static GridRow *hot_current, *hot_previous;
static uint32_t hot_grid_banks, hot_staging, hot_selection, hot_prepared;
static ZvcLookAdjust hot_adjust;
static CatalogLook staged_catalog[ZVC_VISIBLE_LOOKS];
static void *(*fn_vmalloc)(unsigned long);
static void (*fn_vfree)(const void *);
static uint16_t grid_ready[MAX_DYN_LOOKS];

volatile ZvcLiveSnapshot snapshots[2];
/* Publish before the grid can reach a descriptor. There is no ISP
 * acknowledgement that would let a reader safely clear this flag. */
volatile uint32_t zvc_grid_was_selected;
volatile ZvcEcGammaRecord zvc_ec_gamma_std[ZVC_EC_GAMMA_SLOTS];
volatile ZvcEcGammaRecord zvc_ec_gamma_g0s1[ZVC_EC_GAMMA_SLOTS];
/* State: generation[31:8], style active[3], gamma slot[2:1], gamma active[0].
 * Each guard uses the same generation with a reader count in [7:0].
 * Zero invalidates a slot. */
volatile uint32_t zvc_ec_gamma_state __attribute__((aligned(4)));
volatile uint32_t zvc_ec_gamma_guards[ZVC_EC_GAMMA_SLOTS];
#if ZVC_HAS_CHROMA_READER
static volatile int16_t chroma_snapshots[2][24];
#endif
volatile uint32_t generation;
static volatile uint32_t load_busy;
volatile uint32_t zvc_last_sampled[ZVC_HOOK_COUNT];

static unsigned long (*fn_copy_from_user)(void *, const void *, unsigned long);
static int (*fn_capable)(int);

extern unsigned long kallsyms_lookup_name(const char *name);
extern int printk(const char *fmt, ...);
extern int stop_machine(int (*fn)(void *), void *data, const void *cpus);
extern void on_each_cpu(void (*func)(void *), void *info, int wait);

extern void stub_entry(void);
extern void ec_gamma_entry(void);
extern void movie_isp_gamma_entry(void);
extern void movie_buffer_gamma_entry(void);
extern void ec_gamma_return(void);
extern void style_copy_entry(void);
extern int zvc_resample_gamma_g0s1(uint32_t dst_y[96], const uint32_t src_y[96]);
extern void grid_adapter_entry(uint8_t *dest, const uint8_t *compact);
#if ZVC_HAS_CHROMA_READER
extern void reader_detour(void);
extern uint32_t zvc_fl24_coord_entry(uint32_t C, uint32_t B);
#endif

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

int zvc_try_lock(volatile uint32_t *lock)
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
            : "r"(lock), "r"(1u)
            : "cc", "memory");
        if (old)
            return 0;
    } while (failed);
    data_barrier();
    return 1;
}

void zvc_unlock(volatile uint32_t *lock)
{
    data_barrier();
    *lock = 0;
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

static int read_coord_snapshot(ZvcCoordSnapshot *out, void *chroma_snapshot)
{
    for (unsigned int tries = 0; tries < 8u; tries++) {
        uint32_t observed = generation;
        data_barrier();
        const volatile ZvcLiveSnapshot *src = &snapshots[observed & 1u];
        out->generation = observed;
        out->sel = src->sel;
        out->mask = src->mask;
#if ZVC_HAS_CHROMA_READER
        out->chroma_mode = src->chroma_mode;
#else
        out->chroma_mode = 1u;
#endif
#if ZVC_HAS_CHROMA_READER
        ZvcChromaSnapshot *chroma = chroma_snapshot;
        if (chroma && out->chroma_mode == ZVC_CHROMA_FULL) {
            chroma->strength10 = src->strength10;
            chroma->saturation = src->saturation;
            for (unsigned int i = 0; i < 24u; i++)
                chroma->coef24[i] = chroma_snapshots[observed & 1u][i];
        }
#else
        (void)chroma_snapshot;
#endif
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
    out->chroma_mode = 0;
    return 0;
}

int zvc_read_coord_snapshot(ZvcCoordSnapshot *out)
{
    return read_coord_snapshot(out, 0);
}

#if ZVC_HAS_CHROMA_READER
int zvc_read_chroma_snapshot(ZvcChromaSnapshot *out)
{
    return read_coord_snapshot(&out->coord, out);
}
#endif

int zvc_read_grid_snapshot(ZvcGridSnapshot *out)
{
    for (unsigned int tries = 0; tries < 8u; tries++) {
        uint32_t observed = generation;
        data_barrier();
        const volatile ZvcLiveSnapshot *src = &snapshots[observed & 1u];
        out->generation = observed;
        out->sel = src->sel;
        out->mask = src->mask;
        out->grid = src->grid;
        data_barrier();
        if (observed == generation)
            return 1;
    }
    out->generation = generation;
    out->sel = 0;
    out->mask = 0;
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

#if !ZVC_ENABLE_DYNAMIC_CHROMA
    for (unsigned int i = 0; i < 8; i++) {
        int neutral = i < 4 ? 0 : 128;
        int value = neutral + (((look->coef[i] - neutral) * blend + 512) >> 10);
        if (i >= 4)
            value = (value * (1024 + saturation * 48) + 512) >> 10;
        out->coef[i] = (int16_t)(value > 255 ? 255 : value);
    }
#endif
}

#if ZVC_ENABLE_FL24_TEST
extern const int16_t zvc_fl24_table[24];

/* Default v1 zv1m2-fl packet, excluding its position in the catalog. */
static int is_test_fl(const ZvcLookSlotPacket *look)
{
    if (!look)
        return 0;
    const unsigned char *p = (const unsigned char *)look + sizeof(look->slot_idx);
    uint32_t crc = 0xffffffffu;
    for (unsigned int i = 0; i < sizeof(*look) - sizeof(look->slot_idx); ++i) {
        crc ^= p[i];
        for (unsigned int bit = 0; bit < 8u; ++bit)
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0u);
    }
    return ~crc == 0x0bc76e4cu;
}
#endif

/* The control lock serializes writers. Reserve before changing a catalog or
 * adjustments, since a suspended EC reader can keep a slot pinned. */
static int reserve_gamma_slot(uint32_t sel, uint32_t mask)
{
    if (!sel || !(mask & 4u))
        return 0;
    uint32_t state = zvc_ec_gamma_state;
    unsigned int current = (state >> 1) & (ZVC_EC_GAMMA_SLOTS - 1u);
    for (unsigned int i = 1; i <= ZVC_EC_GAMMA_SLOTS; i++) {
        unsigned int slot = (current + i) & (ZVC_EC_GAMMA_SLOTS - 1u);
        if ((state & 1u) && slot == current)
            continue;
        uint32_t guard, failed;
        __asm__ volatile(
            ".arch armv7-a\n"
            "ldrex %0, [%2]\n"
            "tst %0, #255\n"
            "bne 1f\n"
            "strex %1, %3, [%2]\n"
            "b 2f\n"
            "1: clrex\n"
            "mov %1, #1\n"
            "2:\n"
            ".arch armv5te\n"
            : "=&r"(guard), "=&r"(failed)
            : "r"(&zvc_ec_gamma_guards[slot]), "r"(0u) : "cc", "memory");
        if (!failed) {
            data_barrier();
            return (int)slot;
        }
    }
    return -16;
}

static void publish(uint32_t sel, uint32_t mask, unsigned int gamma_slot)
{
    uint32_t next = generation + 1;
    volatile ZvcLiveSnapshot *out = &snapshots[next & 1u];
    const CatalogLook *chosen = sel ? &catalog[sel - 1] : 0;
    const ZvcLookSlotPacket *look = chosen ? &chosen->fixed : 0;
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
    out->saturation = adjust.saturation;
#if ZVC_HAS_CHROMA_READER
    const int16_t *coef24 = 0;
    if (chosen && (mask & 2u)) {
#if ZVC_ENABLE_DYNAMIC_CHROMA
        coef24 = chosen->coef24;
#endif
#if ZVC_ENABLE_FL24_TEST
        if (strength == 10u && adjust.saturation == 0 && is_test_fl(look))
            coef24 = zvc_fl24_table;
#endif
    }
    out->chroma_mode = coef24 ? ZVC_CHROMA_FULL : ZVC_CHROMA_FIXED;
    if (coef24)
        for (unsigned int i = 0; i < 24u; i++)
            chroma_snapshots[next & 1u][i] = coef24[i];
#endif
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
            if (mask & 8u)
                zvc_grid_was_selected = 1;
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

    uint32_t gamma_state = next << 8;
    if (sel && (mask & 4u)) {
        static const uint32_t exps_std[9]  = { 2u, 2u, 3u, 4u, 4u, 4u, 4u, 3u, 3u };
        static const uint32_t exps_g0s1[9] = { 2u, 2u, 3u, 4u, 4u, 4u, 3u, 3u, 4u };
        uint32_t gamma10[96], g0s1_y[96];
        for (unsigned int i = 0; i < 96; i++)
            gamma10[i] = out->gamma[i];
        int g0s1_ok = zvc_resample_gamma_g0s1(g0s1_y, gamma10);
        volatile ZvcEcGammaRecord *rstd  = &zvc_ec_gamma_std[gamma_slot];
        volatile ZvcEcGammaRecord *rg0s1 = &zvc_ec_gamma_g0s1[gamma_slot];
        for (unsigned int i = 0; i < 96; i++) {
            rstd->y[i]  = gamma10[i] << 6;
            rg0s1->y[i] = (g0s1_ok ? g0s1_y[i] : gamma10[i]) << 6;
        }
        for (unsigned int i = 0; i < 9; i++) {
            rstd->exps[i]  = exps_std[i];
            rg0s1->exps[i] = exps_g0s1[i];
        }
        rstd->bit_depth = 12u;  rstd->gamma_id = 0u;  rstd->sub_flag = 1u;  rstd->tail_flag = 1u;
        rg0s1->bit_depth = 12u; rg0s1->gamma_id = 0u; rg0s1->sub_flag = 0u; rg0s1->tail_flag = 1u;
        data_barrier();
        zvc_ec_gamma_guards[gamma_slot] = gamma_state;
        gamma_state |= (gamma_slot << 1) | 1u;
    }

    if (sel)
        gamma_state |= ZVC_STYLE_STD_ACTIVE;
    data_barrier();
    zvc_ec_gamma_state = gamma_state;
    generation = next;
}

static long stage_look(const void *buf, unsigned long count)
{
    static CatalogLook packet;
    if (!staging_count || hot_prepared || !buf ||
        count != sizeof(packet))
        return -22;
    /* The loader is privileged and ARM's copy helper is below access_ok(). */
    if ((uintptr_t)buf > UINTPTR_MAX - count ||
        fn_copy_from_user(&packet, buf, count))
        return -14;

    uint32_t slot = packet.fixed.slot_idx;
    if (slot >= staging_count || packet.fixed.grid_enabled > 1 || packet.fixed.pad0)
        return -22;
    for (unsigned int i = 0; i < 9; i++)
        if (packet.fixed.matrix[i] < -4096 || packet.fixed.matrix[i] > 4096)
            return -22;
#if ZVC_ENABLE_DYNAMIC_CHROMA
    for (unsigned int i = 0; i < 8; i++) {
        int base = packet.coef24[i];
        int low = i < 4 ? -32640 : -32768;
        int high = i < 4 ? 32640 : 32512;
        for (unsigned int j = 0; j < 3; j++) {
            int value = base + (j ? packet.coef24[j * 8 + i] : 0);
            if (value < low || value > high)
                return -22;
        }
    }
#else
    for (unsigned int i = 0; i < 8; i++)
        if (packet.fixed.coef[i] < (i < 4 ? -256 : 0) || packet.fixed.coef[i] > 255)
            return -22;
#endif
    for (unsigned int i = 0; i < 96; i++)
        if (packet.fixed.gamma96[i] > 1023 || (i && packet.fixed.gamma96[i] < packet.fixed.gamma96[i - 1]))
            return -22;
    for (unsigned int i = 0; i < 405; i++)
        packet.fixed.grid1620[i] &= 0x007F7F7Fu;
    if (hot_staging)
        staged_catalog[slot] = packet;
    else
        catalog[slot] = packet;
    staging_slots |= 1u << slot;
    return 0;
}

/* Release a hot bank that is at least two generations old. The static boot
 * bank and any bank still reachable from a snapshot are never freed. */
static void release_grid_bank(GridRow *bank)
{
    if (!bank || !fn_vfree)
        return;
    if (bank == boot_grids || bank == scaled_grids ||
        bank == hot_current || bank == hot_previous)
        return;
    fn_vfree(bank);
}

static void clear_staging(void)
{
    if (staged_grids && fn_vfree)
        fn_vfree(staged_grids);
    staged_grids = 0;
    staging_count = staging_slots = hot_staging = hot_prepared = 0;
}

static long hot_catalog_control(unsigned long command, uint32_t arg)
{
    if (command > ZVC_CATALOG_HOT_BEGIN &&
        command <= ZVC_CATALOG_HOT_BEGIN + ZVC_VISIBLE_LOOKS) {
        if (staging_count)
            return -16;
        if ((!catalog_count && !catalog_empty) || catalog_digest != arg)
            return -22;
        if (generation == ZVC_EC_GAMMA_GENERATION_MAX)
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
        for (unsigned int i = 0; i < staging_count; i++) {
            if (!staged_catalog[i].fixed.grid_enabled)
                continue;
            if (!fn_vmalloc)
                return -28;
            /* Without vfree the banks stay resident, so keep the old cap. */
            if (!fn_vfree && hot_grid_banks >= MAX_HOT_GRID_BANKS)
                return -28;
            staged_grids = fn_vmalloc(staging_count * sizeof(GridRow));
            if (!staged_grids)
                return -12;
            break;
        }
        hot_selection = command - ZVC_CATALOG_HOT_SELECT;
        hot_adjust = zvc_unpack_adjust(arg);
        hot_prepared = 1;
        return 0;
    }
    if (command != ZVC_CATALOG_HOT_COMMIT || !hot_prepared)
        return -22;
    uint32_t mask = snapshots[generation & 1u].mask;
    int gamma_slot = reserve_gamma_slot(hot_selection, mask);
    if (gamma_slot < 0)
        return gamma_slot;
    for (unsigned int i = 0; i < staging_count; i++) {
        catalog[i] = staged_catalog[i];
        grid_ready[i] = 0;
    }
    GridRow *new_bank = staged_grids;
    scaled_grids = new_bank;
    staged_grids = 0;
    catalog_count = staging_count;
    catalog_digest = arg;
    catalog_empty = 0;
    adjust = hot_adjust;
    /* Publish first: the new snapshot must stop pointing at the bank that is
     * about to leave the current/previous window. */
    publish(hot_selection, mask, (unsigned int)gamma_slot);
    GridRow *old_previous = hot_previous;
    hot_previous = hot_current;
    hot_current = new_bank;
    if (new_bank)
        hot_grid_banks++;
    release_grid_bank(old_previous);
    clear_staging();
    return 0;
}

static long catalog_control(unsigned long command, uint32_t digest)
{
    if (command > ZVC_CATALOG_HOT_BEGIN)
        return hot_catalog_control(command, digest);
    if (command == ZVC_CATALOG_MATCH)
        return (catalog_count || catalog_empty) && catalog_digest == digest ? 0 : -22;
    /* The bank is sealed before any pointer to a derived grid is published. */
    if (catalog_count || catalog_empty)
        return -16;
    if (command == ZVC_CATALOG_EMPTY) {
        if (staging_count)
            return -16;
        catalog_digest = digest;
        catalog_empty = 1;
        return 0;
    }
    if (command == ZVC_CATALOG_ABORT) {
        staging_count = staging_slots = 0;
        return 0;
    }
    if (command == ZVC_CATALOG_COMMIT) {
        if (!staging_count || staging_slots != (1u << staging_count) - 1u)
            return -22;
        catalog_count = staging_count;
        catalog_digest = digest;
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
    if (generation == ZVC_EC_GAMMA_GENERATION_MAX)
        return -75;
    int gamma_slot = reserve_gamma_slot(sel, mask);
    if (gamma_slot < 0)
        return gamma_slot;
    adjust = next;
    publish(sel, mask, (unsigned int)gamma_slot);
    return 0;
}

long zvc_write_hook(unsigned int fd, const void *buf, unsigned long count)
{
    if (fd == ZVC_FD_DE24_HOOK || fd == ZVC_FD_DE24_CTRL)
        return zvc_de24_dispatch(fd, buf, count);
    if (fd < FD_SEL || fd > ZVC_FD_CATALOG)
        return ((long (*)(unsigned int, const void *, unsigned long))orig_write)(fd, buf, count);
    if (fd == FD_STAT && count == 1u)
        return (*(volatile uint32_t *)0x6448e5ccu ? ZVC_PAUSED_PP : 0u) |
               (*(volatile uint32_t *)0x6448e528u ? ZVC_PAUSED_PE : 0u);
    if (!zvc_try_lock(&load_busy))
        return -16;
    long result = control(fd, buf, count);
    zvc_unlock(&load_busy);
    return result;
}

static const unsigned char coord_orig[12] = {
    0x00, 0xf0, 0xaa, 0xfb, 0x28, 0x46, 0x21, 0x46, 0xbd, 0xe8, 0x70, 0x40
};
static const unsigned char grid_orig[12] = {
    0x38, 0xb5, 0x0c, 0x46, 0x05, 0x46, 0x50, 0xb1, 0x01, 0xf1, 0x99, 0x01
};
static const unsigned char movie_isp_gamma_orig[18] = {
    0x21, 0x46, 0x4f, 0xf4, 0xc0, 0x72, 0xc7, 0xf8, 0x24, 0x04,
    0x07, 0xf5, 0x1f, 0x70, 0xcd, 0xf4, 0x14, 0xed
};
static const unsigned char movie_buffer_gamma_orig[18] = {
    0x29, 0x46, 0x05, 0xf5, 0xc0, 0x75, 0x4f, 0xf4, 0xc0, 0x72,
    0x06, 0xf5, 0xc0, 0x76, 0xcd, 0xf4, 0x8e, 0xec
};
static const unsigned char ec_gamma_orig[12] = {
    0xdf, 0xf8, 0x30, 0x34, 0xea, 0x58, 0x13, 0x78, 0x09, 0x92, 0x00, 0x2b
};
static const unsigned char ec_return_orig[8] = {
    0x40, 0x46, 0x27, 0xb0, 0xbd, 0xe8, 0xf0, 0x8f
};
static const unsigned char style_copy_orig[12] = {
    0x84, 0xf8, 0x2c, 0x10, 0x08, 0x0a, 0x84, 0xf8, 0x2d, 0x00, 0x08, 0x0c
};
#if ZVC_HAS_CHROMA_READER
static const unsigned char fl24_orig[12] = {
    0x03, 0xf0, 0xab, 0xfb, 0x8f, 0x4b, 0x7c, 0x44, 0xe4, 0x58, 0xa3, 0x46
};
static unsigned char fl24_patch[12];
static const unsigned char fl24_coord_orig[12] = {
    0x70, 0xb5, 0x05, 0x46, 0x0c, 0x46, 0x1a, 0xf5, 0x01, 0xfc, 0x28, 0x46
};
#endif

static unsigned char coord_patch[12];
static unsigned char grid_patch[12];
static unsigned char ec_gamma_patch[12];
static unsigned char movie_isp_gamma_patch[18];
static unsigned char movie_buffer_gamma_patch[18];
static unsigned char ec_return_patch[8];
static unsigned char style_copy_patch[12] = {[9] = 0xbf, [11] = 0xbf}; /* Thumb NOPs */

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

/* The sites are word-aligned, so Thumb PC addresses the inline target. */
static void build_literal_jump(unsigned char out[8], uint32_t target) {
    out[0] = 0xdf; out[1] = 0xf8; out[2] = 0x00; out[3] = 0xf0; /* ldr.w pc,[pc] */
    for (unsigned int i = 0; i < 4; i++)
        out[4 + i] = (unsigned char)(target >> (8u * i));
}

static void build_all_patches(void) {
#if ZVC_HAS_CHROMA_READER
    build_movwt_jump(coord_patch, (uint32_t)(uintptr_t)&zvc_fl24_coord_entry, 0);
#else
    build_movwt_jump(coord_patch, (uint32_t)(uintptr_t)&stub_entry, 1);
#endif
    build_movwt_jump(grid_patch,     (uint32_t)(uintptr_t)&grid_adapter_entry, 0);
    build_movwt_jump(ec_gamma_patch, (uint32_t)(uintptr_t)&ec_gamma_entry, 0);
    build_movwt_jump(movie_isp_gamma_patch, (uint32_t)(uintptr_t)&movie_isp_gamma_entry, 0);
    build_movwt_jump(movie_buffer_gamma_patch, (uint32_t)(uintptr_t)&movie_buffer_gamma_entry, 0);
    for (unsigned int i = 12; i < sizeof(movie_isp_gamma_patch); i += 2) {
        movie_isp_gamma_patch[i + 1] = 0xbf;
        movie_buffer_gamma_patch[i + 1] = 0xbf;
    }
    build_literal_jump(ec_return_patch, (uint32_t)(uintptr_t)&ec_gamma_return);
    build_literal_jump(style_copy_patch, (uint32_t)(uintptr_t)&style_copy_entry);
#if ZVC_HAS_CHROMA_READER
    build_movwt_jump(fl24_patch, (uint32_t)(uintptr_t)&reader_detour, 0);
#endif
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
    for (unsigned int i = 0; i < site->length; i++)
        dest[i] = data[i];
}

static int do_patch_all(void *arg)
{
    (void)arg;
    const PatchSite sites[] = {
#if ZVC_HAS_CHROMA_READER
        {FL24_COORD_VA, fl24_coord_orig, coord_patch, sizeof(fl24_coord_orig), 1u},
        {FL24_VA, fl24_orig, fl24_patch, sizeof(fl24_orig), 1u},
#else
        {COORD_VA, coord_orig, coord_patch, sizeof(coord_orig), 1u},
#endif
        {GRID_VA, grid_orig, grid_patch, sizeof(grid_orig), 2u},
        {EC_RETURN_VA, ec_return_orig, ec_return_patch, sizeof(ec_return_orig), 4u},
        {EC_GAMMA_VA, ec_gamma_orig, ec_gamma_patch, sizeof(ec_gamma_orig), 4u},
        {MOVIE_ISP_GAMMA_VA, movie_isp_gamma_orig, movie_isp_gamma_patch, sizeof(movie_isp_gamma_orig), 4u},
        {MOVIE_BUFFER_GAMMA_VA, movie_buffer_gamma_orig, movie_buffer_gamma_patch, sizeof(movie_buffer_gamma_orig), 4u},
        {STYLE_COPY_VA, style_copy_orig, style_copy_patch, sizeof(style_copy_orig), 8u},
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
    flush_line(EC_GAMMA_VA);
    flush_line(EC_GAMMA_VA + 11);
    flush_line(EC_RETURN_VA);
    flush_line(EC_RETURN_VA + 7);
    flush_line(MOVIE_ISP_GAMMA_VA);
    flush_line(MOVIE_ISP_GAMMA_VA + sizeof(movie_isp_gamma_orig) - 1);
    flush_line(MOVIE_BUFFER_GAMMA_VA);
    flush_line(MOVIE_BUFFER_GAMMA_VA + sizeof(movie_buffer_gamma_orig) - 1);
    flush_line(STYLE_COPY_VA);
    flush_line(STYLE_COPY_VA + sizeof(style_copy_orig) - 1);
#if ZVC_HAS_CHROMA_READER
    flush_line(FL24_COORD_VA);
    flush_line(FL24_COORD_VA + 11);
    flush_line(FL24_VA);
    flush_line(FL24_VA + 11);
#endif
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
    publish(0, 15, 0);
    build_all_patches();
    int ret = stop_machine(do_patch_all, 0, 0);
    on_each_cpu(invalidate_instructions, 0, 1);
    if (ret) {
        printk("zvc_fl4: patch or rollback failed: %d\n", ret);
        /* Positive status pins the module, but the control ABI stays offline. */
        return ret < 0 ? ret : 0;
    }

    zvc_de24_init();
    data_barrier();
    syscall_table[NR_WRITE] = (uint32_t)(uintptr_t)&zvc_write_hook;
    flush_line((uintptr_t)&syscall_table[NR_WRITE]);
    data_barrier();
    return 0;
}
