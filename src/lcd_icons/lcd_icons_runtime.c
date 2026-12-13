/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "lcd_icons.h"
#include "../lut_view/lcd_ui.h"

enum { OFF_BADGE = 0x0205FF6E, FIRST_BADGE = 0x0205FF70, LUT_FIRST_BADGE = FIRST_BADGE + ZVI_RECORDS };
typedef void (*ZviLog)(const char *, const uint32_t *, unsigned);
typedef uint32_t (*Resolver)(void *, uint32_t);
_Static_assert(sizeof(ZvcLcdUiHost) == 40 &&
               __builtin_offsetof(ZvcLcdUiHost, log) == 32 &&
               __builtin_offsetof(ZvcLcdUiHost, read_file) == 36, "LCD host ABI");
_Static_assert(sizeof(ZviBridge) == 28 && __builtin_offsetof(ZviBridge, ready) == 24,
               "LCD bridge ABI");
_Static_assert(sizeof(ZviBank) == 61636, "full twelve-record bank");

#ifdef ZVC_LCD_WRITE_TRACE
#define START_TRACE(host, label, ...) do { \
    const uint32_t data[] = { __VA_ARGS__ }; \
    (host)->log(label, data, sizeof(data) / sizeof(data[0])); \
} while (0)
#else
#define START_TRACE(host, label, ...) ((void)0)
#endif

typedef ZviRecordPtr *(*Lookup)(ZviRecordPtr *, uint32_t, uint32_t, uint32_t);
typedef int (*ImageSize)(uint32_t, uint16_t *, uint16_t *);

typedef struct LutGeneration {
    const struct LutGeneration *previous;
    uintptr_t renderer;
    uint32_t fingerprint;
    ZviLutBank bank;
    uint32_t off_stock[2];
    ZviImage off_image[2];
} LutGeneration;

typedef struct {
    uint32_t view_base, obj_base;
    ZviLog log;
    uintptr_t scope; /* aligned belt base, tagged with the active mode */
    uint32_t active_view;
    Lookup lookup;
    Resolver focused_resolver;
    uint32_t stock[ZVI_RECORDS];
    uint32_t lut_stock[ZVI_LUT_RECORDS];
    uint32_t measured, bound;
    const LutGeneration *lut;
    const LutGeneration *generations; /* written by the view thread */
    ZviBank bank;
} Runtime;

#include "zvi_belt.h"

#define CALL(n, a, b, c) zvi_syscall6(n, (long)(a), (long)(b), (long)(c), 0, 0, 0)

static void *map_rw(unsigned bytes)
{
    long address = zvi_syscall6(192, 0, bytes, 3, 0x22, -1, 0);
    return (uint32_t)address >= (uint32_t)-4095 ? 0 : (void *)address;
}

static uint32_t resolve(void *belt, uint32_t index, Runtime *rt, Resolver native)
{
    if (!native || !belt)
        return 0;
    uint32_t stock = native(belt, index);
    if (!rt)
        return stock;
    uintptr_t scope = __atomic_load_n(&rt->scope, __ATOMIC_ACQUIRE);
    if ((uintptr_t)belt != (scope & ~3u) ||
        !stock || stock == UINT32_MAX || stock == 0x0205C6BDu)
        return stock;
    int focused = native == rt->focused_resolver;
    if (!focused && (uintptr_t)native != rt->view_base + 0x8B7239u)
        return stock;
    uint32_t mode = scope & 3u;
    if (mode == 1u) {
        if (index >= ZVI_LEVELS)
            return stock;
        if (focused)
            index += ZVI_LEVELS;
        __atomic_store_n(&rt->stock[index], stock, __ATOMIC_RELEASE);
        return FIRST_BADGE + index;
    }
    if (mode == 2u) {
        const LutGeneration *generation = __atomic_load_n(&rt->lut, __ATOMIC_ACQUIRE);
        if (!generation || index > generation->bank.count)
            return stock;
        if (index == 0u) {
            unsigned oi = focused ? 1u : 0u;
            __atomic_store_n(&((LutGeneration *)generation)->off_stock[oi], stock, __ATOMIC_RELEASE);
            return OFF_BADGE + oi;
        }
        unsigned slot = index - 1u;
        if (focused)
            slot += ZVI_LUT_MAX_SLOTS;
        __atomic_store_n(&rt->lut_stock[slot], stock, __ATOMIC_RELEASE);
        return generation->bank.first + slot;
    }
    return stock;
}

__attribute__((used, noinline))
static ZviRecordPtr *record_hook(ZviRecordPtr *out, uint32_t handle, uint32_t resid,
                                uint32_t arena, Runtime *rt)
{
    if (!rt || !out)
        return out;
    unsigned mode = __atomic_load_n(&rt->scope, __ATOMIC_ACQUIRE) & 3u;
    unsigned index = resid - FIRST_BADGE;
    if (mode == 1u && index < ZVI_RECORDS) {
        if (!__atomic_load_n(&rt->stock[index], __ATOMIC_ACQUIRE) || !zvi_lookup(&rt->bank, resid, out))
            return rt->lookup(out, handle, resid, arena);
        if (!__atomic_exchange_n(&rt->bound, 1, __ATOMIC_RELAXED)) {
            const uint32_t info[] = {resid, (uintptr_t)out, (uintptr_t)out->record,
                                     out->aux, (uintptr_t)out, out->record->header[2]};
            rt->log("lcd icon RecordPtr resid out record aux ret wh", info, 6);
        }
        return out;
    }
    const LutGeneration *generation = __atomic_load_n(&rt->lut, __ATOMIC_ACQUIRE);
    unsigned off_idx = resid - OFF_BADGE;
    if (mode == 2u && generation && off_idx < 2u &&
        __atomic_load_n(&generation->off_stock[off_idx], __ATOMIC_ACQUIRE)) {
        out->record = &generation->off_image[off_idx];
        out->aux = 0;
        return out;
    }
    unsigned lut_idx = generation ? (resid - generation->bank.first) : ZVI_LUT_RECORDS;
    if (mode == 2u && lut_idx < ZVI_LUT_RECORDS) {
        if (!__atomic_load_n(&rt->lut_stock[lut_idx], __ATOMIC_ACQUIRE) ||
            !zvi_lut_lookup(&generation->bank, resid, out))
            return rt->lookup(out, handle, resid, arena);
        if (!__atomic_exchange_n(&rt->bound, 1, __ATOMIC_RELAXED)) {
            const uint32_t info[] = {resid, (uintptr_t)out->record, out->record->header[2]};
            rt->log("lut icon lookup resid rec wh", info, 3);
        }
        return out;
    }
    return rt->lookup(out, handle, resid, arena);
}

__attribute__((naked)) static void record_veneer(void)
{
    __asm__ volatile("push {r4,lr}\n"
                     "sub sp,#8\n"
                     "str r12,[sp]\n"
                     "bl record_hook\n"
                     "add sp,#8\n"
                     "pop {r4,pc}\n");
}

__attribute__((used, noinline))
static uint32_t size_hook(uint32_t resid, uint16_t *w, uint16_t *h, Runtime *rt, uint32_t icon)
{
    if (!rt || !w || !h)
        return resid;
    ImageSize size = (ImageSize)(rt->obj_base + 0x610B11u);
    unsigned index = resid - FIRST_BADGE;
    const LutGeneration *lut_gen = __atomic_load_n(&rt->lut, __ATOMIC_ACQUIRE);
    unsigned off_idx = resid - OFF_BADGE;
    unsigned lut_idx = lut_gen ? (resid - lut_gen->bank.first) : ZVI_LUT_RECORDS;
    uint32_t stock = 0;
    if (index < ZVI_RECORDS)
        stock = __atomic_load_n(&rt->stock[index], __ATOMIC_ACQUIRE);
    else if (lut_gen && off_idx < 2u)
        stock = __atomic_load_n(&lut_gen->off_stock[off_idx], __ATOMIC_ACQUIRE);
    else if (lut_idx < ZVI_LUT_RECORDS)
        stock = __atomic_load_n(&rt->lut_stock[lut_idx], __ATOMIC_ACQUIRE);
    if (stock) {
        const uint32_t *vt = icon ? *(const uint32_t * const *)icon : 0;
        if (!vt || !vt[0x24 / 4] || !vt[0x28 / 4]) {
            size(stock, w, h);
            return stock;
        }
        float width = ((float (*)(uint32_t))vt[0x24 / 4])(icon);
        float height = ((float (*)(uint32_t))vt[0x28 / 4])(icon);
        int fit = width >= ZVI_WIDTH && height >= ZVI_HEIGHT;
        int measured = 0;
        unsigned mode = __atomic_load_n(&rt->scope, __ATOMIC_ACQUIRE) & 3u;
        if (fit && index < ZVI_RECORDS && mode == 1u)
            measured = size(resid, w, h) && *w == ZVI_WIDTH && *h == ZVI_HEIGHT;
        if (fit && lut_gen && off_idx < 2u && mode == 2u) {
            *w = ZVI_WIDTH;
            *h = ZVI_HEIGHT;
            measured = 1;
        }
        if (fit && lut_idx < ZVI_LUT_RECORDS && mode == 2u) {
            /* A synthetic ID can reach size lookup before native image caching. */
            const LutGeneration *generation = __atomic_load_n(&rt->lut, __ATOMIC_ACQUIRE);
            ZviRecordPtr record;
            if (generation && zvi_lut_lookup(&generation->bank, resid, &record)) {
                uint32_t dimensions = record.record->header[2];
                *w = (uint16_t)dimensions;
                *h = dimensions >> 16;
                measured = *w == ZVI_WIDTH && *h == ZVI_HEIGHT;
            }
        }
        if (index < ZVI_RECORDS &&
            !(__atomic_fetch_or(&rt->measured, 1u << index, __ATOMIC_RELAXED) & (1u << index))) {
            union { float f; uint32_t u; } wf = {width}, hf = {height};
            const uint32_t info[] = {resid, icon, wf.u, hf.u, fit, measured};
            rt->log("lcd PAS_Icon resid this w h fit measured", info, 6);
        }
#ifdef ZVC_LCD_WRITE_TRACE
        if (lut_idx < ZVI_LUT_RECORDS &&
            !(__atomic_fetch_or(&rt->measured, 1u, __ATOMIC_RELAXED) & 1u)) {
            union { float f; uint32_t u; } wf = {width}, hf = {height};
            START_TRACE(rt, "lut PAS_Icon resid this w h fit measured", resid, icon,
                        wf.u, hf.u, fit, measured);
        }
#endif
        if (measured)
            return resid;
        *(uint32_t *)(icon + 0x1d8) = stock;
        resid = stock;
    }
    size(resid, w, h);
    return resid;
}

__attribute__((naked)) static void size_veneer(void)
{
    /* Resume PAS_Icon::setImage with r5 equal to the resource we measured. */
    __asm__ volatile("push {r4,lr}\n"
                     "sub sp,#8\n"
                     "str r4,[sp]\n"
                     "mov r3,r12\n"
                     "bl size_hook\n"
                     "mov r5,r0\n"
                     "add sp,#8\n"
                     "pop {r4,pc}\n");
}

/* The stock ViewCreativeStyle refresh consumes this flag before binding
 * the belt. Do not force a nested native draw from the LCD action hook. */
static void queue_stock_refresh(uint32_t view)
{
    *(volatile uint8_t *)(view + 0x19c) = 1;
}

static unsigned firmware(const ZvcLcdUiHost *host)
{
    uint8_t text[24];
    int count = host->read_file("/version.txt", text, sizeof(text));
    if (count < 0 || (unsigned)count > sizeof(text))
        return 0;
    while (count > 0 && (text[count - 1] == '\n' || text[count - 1] == '\r'))
        --count;
    static const char versions[][sizeof("30110_05.2025031501")] = {"30110_05.2025031501", "30110_06.2026060501"};
    for (unsigned i = 0; i < 2 && count == sizeof(versions[0]) - 1; ++i) {
        unsigned j = 0;
        while (j < sizeof(versions[0]) - 1 && text[j] == versions[i][j])
            ++j;
        if (j == sizeof(versions[0]) - 1)
            return 202 + i;
    }
    return 0;
}

/* The preload pins this module and its immutable bank for the process lifetime.
 * The low bit of view revokes substitutions before repainting the stock belt. */
__attribute__((section(".text.zvi_entry")))
void *zvi_runtime(const ZvcLcdUiHost *host, Runtime *rt, uint32_t view, ZviBridge *bridge,
                  const ZviLutPack *lut_pack)
{
    if (!host || host->abi != LCD_UI_ABI || host->bytes != sizeof(*host) ||
        !host->log || !host->read_file || !bridge || bridge->ready != ZVI_BRIDGE_READY)
        return rt;
    int exiting = view & 1u;
    view &= ~1u;
    if (!view)
        return rt;
    if (exiting) {
        if (rt && rt->active_view == view) {
            __atomic_store_n(&rt->scope, 0, __ATOMIC_RELEASE);
            rt->active_view = 0;
            queue_stock_refresh(view);
        }
        return rt;
    }
    if (!rt) {
        host->log("lcd icon entry validated", 0, 0);
        START_TRACE(host, "lcd icon entry view bridge host", view, (uintptr_t)bridge, (uintptr_t)host);
    }
    uintptr_t belt = zvi_find_belt(host->view_base, view);
    START_TRACE(host, "lcd icon checked belt", belt);
    if (!belt) {
        host->log("lcd icon belt unavailable", 0, 0);
        return rt;
    }
    if (!rt) {
        START_TRACE(host, "lcd icon firmware read callback", (uintptr_t)host->read_file);
        unsigned version = firmware(host);
        START_TRACE(host, "lcd icon firmware matched", version);
        const uintptr_t orig_resolver = bridge->orig_resolver;
        const uintptr_t orig_lookup = bridge->orig_lookup;
        const uintptr_t context = __atomic_load_n(&bridge->context, __ATOMIC_ACQUIRE);
        START_TRACE(host, "lcd icon original resolver lookup context", orig_resolver, orig_lookup, context);
        if (!version || !(orig_resolver & 1u) || !(orig_lookup & 1u) || context) {
            host->log("lcd icon inactive firmware or bridge", 0, 0);
            return 0;
        }
        const uint32_t allocation[] = {version, sizeof(ZviBank), sizeof(Runtime)};
        host->log("lcd icon alloc firmware bank runtime bytes", allocation, 3);
        rt = map_rw(sizeof(*rt));
        if (!rt) {
            host->log("lcd icon bank allocation failed", 0, 0);
            return 0;
        }
        START_TRACE(host, "lcd icon bank mapped address bytes", (uintptr_t)rt, sizeof(*rt));
        rt->view_base = host->view_base;
        rt->obj_base = host->libobj_base;
        rt->log = host->log;
        rt->lookup = (Lookup)orig_lookup;
        rt->focused_resolver = (Resolver)orig_resolver;
        START_TRACE(host, "lcd icon bank expand records", ZVI_RECORDS);
        if (!zvi_build(&rt->bank, FIRST_BADGE, ZVI_WIDTH, ZVI_HEIGHT)) {
            CALL(91, rt, sizeof(*rt), 0);
            return 0;
        }
        const uint32_t info[] = {FIRST_BADGE, (uintptr_t)&rt->bank};
        rt->log("lcd icon bank first address", info, 2);
        bridge->resolver = (uintptr_t)resolve;
        bridge->lookup = (uintptr_t)record_veneer;
        bridge->size = (uintptr_t)size_veneer;
        __atomic_store_n(&bridge->context, (uintptr_t)rt, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&rt->scope, 0, __ATOMIC_RELEASE);
    rt->active_view = 0;
    /* Prior callbacks can still be in flight after the reload. */
    __atomic_store_n(&bridge->resolver, (uintptr_t)resolve, __ATOMIC_RELEASE);
    __atomic_store_n(&bridge->lookup, (uintptr_t)record_veneer, __ATOMIC_RELEASE);
    __atomic_store_n(&bridge->size, (uintptr_t)size_veneer, __ATOMIC_RELEASE);
    if (lut_pack) {
        if (!lut_pack->look_ids || lut_pack->num_slots <= 1u ||
            lut_pack->num_slots > ZVI_LUT_MAX_SLOTS + 1u)
            return rt;
        const LutGeneration *generation = rt->generations;
        uintptr_t renderer = (uintptr_t)resolve;
        /* Published records can still be borrowed. Bound the pinned list,
         * reuse existing packs at capacity and leave new packs on stock icons. */
        enum { MAX_GENERATIONS = 18 };
        unsigned depth = 0;
        while (generation && depth < MAX_GENERATIONS && (generation->renderer != renderer ||
               generation->fingerprint != lut_pack->fingerprint ||
               generation->bank.count != lut_pack->num_slots - 1u)) {
            ++depth;
            generation = generation->previous;
        }
        if (depth == MAX_GENERATIONS)
            return rt;
        if (!generation) {
            LutGeneration *next = map_rw(sizeof(*next));
            if (!next) {
                host->log("lut icon bank allocation failed", 0, 0);
                return rt;
            }
            uint32_t next_first = rt->generations ? (rt->generations->bank.first + ZVI_LUT_RECORDS) : LUT_FIRST_BADGE;
            if (next_first > 0x0206F000u)
                next_first = LUT_FIRST_BADGE;
            if (!zvi_build_lut_bank(&next->bank, next_first, lut_pack)) {
                CALL(91, next, sizeof(*next), 0);
                return rt;
            }
            zvi_build_off_badges(next->off_image, OFF_BADGE);
            /* Native RecordPtr borrows this memory. Keep every published
             * generation until the process exits. */
            next->previous = rt->generations;
            next->renderer = renderer;
            next->fingerprint = lut_pack->fingerprint;
            rt->generations = next;
            generation = next;
        }
        __atomic_store_n(&rt->lut, generation, __ATOMIC_RELEASE);
        START_TRACE(host, "lut icon enter fp nslots bank", lut_pack->fingerprint,
                    lut_pack->num_slots, (uintptr_t)&generation->bank);
    }
    __atomic_store_n(&rt->measured, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&rt->bound, 0, __ATOMIC_RELAXED);
    rt->active_view = view;
    __atomic_store_n(&rt->scope, belt | (lut_pack ? 2u : 1u), __ATOMIC_RELEASE);
    queue_stock_refresh(view);
    return rt;
}
