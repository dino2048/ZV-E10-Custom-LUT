#include <stdint.h>
#include "fl4_data.h"
#include "dyn_look.h"

static inline void st16(uint32_t a, uint16_t v) { *(volatile uint16_t *)a = v; }
static inline uint8_t ld8(uint32_t a) { return *(volatile uint8_t *)a; }

static void copy_out(uint32_t dst, const int16_t *src, int n) {
    for (int i = 0; i < n; i++) st16(dst + (uint32_t)(2 * i), (uint16_t)src[i]);
}

/* ---- Hook 1: Matrix + Coef at 0x63de876e ---- */
static inline __attribute__((always_inline))
void apply_coord_snapshot(uint32_t C, uint32_t B, const ZvcCoordSnapshot *live) {
    uint32_t mask = live->mask;
    if (!B || !live->sel)
        return;
    uint32_t b3 = *(volatile uint32_t *)(B + 0x0c);
    if (b3 == 0) return;

    if (mask & 1u) {
        copy_out(b3 + 0x50, live->matrix, 9);
        uint32_t b0 = *(volatile uint32_t *)B;
        uint32_t t = b0 ? *(volatile uint32_t *)b0 : 0;
        if (t != 0) {
            static const uint8_t tidx[9] = { 0, 3, 6, 1, 4, 7, 2, 5, 8 };
            for (int i = 0; i < 9; i++) {
                st16(t + 0xae + (uint32_t)(2 * i), (uint16_t)live->matrix[tidx[i]]);
            }
        }
    }

#if !ZVC_ENABLE_DYNAMIC_CHROMA
    if ((mask & 2u) && live->chroma_mode != ZVC_CHROMA_FULL) {
        uint32_t S = (C != 0) ? *(volatile uint32_t *)C : 0;
        if (S != 0 && ld8(S + 0x4e) == 0 && ld8(S + 0xc4) == 0) {
            copy_out(b3 + 0x36, live->coef, 8);
            if (ld8(S + 3) != 0 && ld8(S + 1) != 0) {
                uint32_t b2 = *(volatile uint32_t *)(B + 0x08);
                if (b2 != 0) copy_out(b2 + 0x6a, live->coef, 8);
            }
        }
    }
#endif
}

void stub_coord_c(uint32_t C, uint32_t B) {
    if (!B)
        return;
    ZvcCoordSnapshot live;
    int ok = zvc_read_coord_snapshot(&live);
    zvc_last_sampled[ZVC_COORD] = live.generation;
    if (ok)
        apply_coord_snapshot(C, B, &live);
}

__attribute__((naked, noinline)) void stub_entry(void) {
    __asm__ volatile(
        "push {r0-r3,r12,lr}\n"
        "ldr  r12, =0x63de8ec7\n"
        "blx  r12\n"
        "ldr  r0, [sp, #0]\n"
        "ldr  r1, [sp, #4]\n"
        "bl   stub_coord_c\n"
        "pop  {r0-r3,r12,lr}\n"
        "mov  r0, r5\n"
        "mov  r1, r4\n"
        "ldmia sp!, {r4,r5,r6,lr}\n"
        "ldr  r12, =0x63b02269\n"
        "bx   r12\n"
    );
}


/* The recipe curve is stored on the FL_SEG 96-point basis. For any other valid
 * 96-point 9-segment axis (e.g. Standard 2,2,4,3,4,4,3,3,4), resample onto the
 * caller's actual axis; only pass through if segment metadata is invalid. */
static int known_segments(const uint32_t *segment)
{
    if (!segment)
        return 0;
    for (unsigned int i = 0; i < 9; i++)
        if (segment[i] != FL_SEG[i])
            return 0;
    return 1;
}

static int build_gamma_axis(const uint32_t *segment, uint16_t x[96])
{
    static const uint8_t order[9] = { 0, 1, 3, 2, 5, 4, 7, 6, 8 };
    static const uint16_t start[9] = { 0, 32, 64, 128, 256, 512, 1024, 2048, 4096 };
    static const uint16_t width[9] = { 32, 32, 64, 128, 256, 512, 1024, 2048, 4096 };
    if (!segment)
        return 0;
    unsigned int pos = 0;
    for (unsigned int k = 0; k < 9; k++) {
        uint32_t e = segment[order[k]];
        if (e > 5u)
            return 0;
        unsigned int n = 1u << e;
        if (pos + n > 96u)
            return 0;
        unsigned int step = width[k] >> e;
        for (unsigned int j = 0; j < n; j++) {
            unsigned int v = start[k] + step * (j + 1u);
            x[pos++] = (uint16_t)(v > 8191u ? 8191u : v);
        }
    }
    return pos == 96u;
}

static uint32_t udiv32(uint32_t num, uint32_t den)
{
    uint32_t q = 0, r = 0;
    for (int i = 31; i >= 0; i--) {
        r = (r << 1) | ((num >> i) & 1u);
        if (r >= den) {
            r -= den;
            q |= 1u << i;
        }
    }
    return q;
}

static int resample_gamma(uint32_t dst_y[96], const uint32_t src_y[96],
                          const uint32_t *dst_seg)
{
    uint16_t src_x[96], dst_x[96];
    if (!build_gamma_axis(FL_SEG, src_x) || !build_gamma_axis(dst_seg, dst_x))
        return 0;
    unsigned int j = 0;
    uint32_t prev = 0;
    for (unsigned int i = 0; i < 96u; i++) {
        uint32_t x = dst_x[i];
        uint32_t y;
        while (j + 1u < 96u && src_x[j] < x)
            j++;
        if (x <= src_x[0]) {
            y = src_y[0];
        } else if (x >= src_x[95]) {
            y = src_y[95];
        } else if (src_x[j] == x) {
            y = src_y[j];
        } else {
            uint32_t x0 = src_x[j - 1u], x1 = src_x[j];
            uint32_t y0 = src_y[j - 1u], y1 = src_y[j];
            uint32_t dx = x1 - x0;
            y = dx ? (y0 + udiv32((y1 - y0) * (x - x0) + (dx >> 1), dx)) : y1;
        }
        if (y < prev)
            y = prev;
        if (y > 1023u)
            y = 1023u;
        dst_y[i] = y;
        prev = y;
    }
    return 1;
}

#ifndef ZVC_DIAG_PHOTO_THIN
#define ZVC_DIAG_PHOTO_THIN 0
#endif
#ifndef ZVC_DIAG_PREVIEW_THIN
#define ZVC_DIAG_PREVIEW_THIN 1
#endif
#ifndef ZVC_DIAG_PHOTO_TAILCALL
#define ZVC_DIAG_PHOTO_TAILCALL 1
#endif
#ifndef ZVC_DIAG_PREVIEW_ZERO
#define ZVC_DIAG_PREVIEW_ZERO 1
#endif

_Static_assert(sizeof(ZvcLiveSnapshot) == 456, "ZvcLiveSnapshot size for asm");
_Static_assert(offsetof(ZvcLiveSnapshot, sel) == 4, "ZvcLiveSnapshot.sel offset");
_Static_assert(offsetof(ZvcLiveSnapshot, mask) == 8, "ZvcLiveSnapshot.mask offset");
_Static_assert(offsetof(ZvcLiveSnapshot, gamma) == 68, "ZvcLiveSnapshot.gamma offset");

static __attribute__((noinline)) int resample_gamma_inplace(uint32_t gamma[96],
                                                            const uint32_t *segment)
{
    uint32_t tmp[96];
    if (!resample_gamma(tmp, gamma, segment))
        return 0;
    for (unsigned int i = 0; i < 96u; i++)
        gamma[i] = tmp[i];
    return 1;
}

static const uint32_t *gamma_source(ZvcLiveSnapshot *live, const uint32_t *native,
                                    const uint32_t *segment)
{
    if (!live->sel || !(live->mask & 4u))
        return native;
    if (known_segments(segment))
        return live->gamma;
    if (resample_gamma_inplace(live->gamma, segment))
        return live->gamma;
    return native;
}

#if ZVC_DIAG_PHOTO_THIN || ZVC_DIAG_PHOTO_TAILCALL
static __attribute__((noinline)) void photo_gamma_submit_active(
    const uint32_t *ordinates, const uint32_t *segment, void *context, uint32_t arg)
{
    ZvcLiveSnapshot live;
    zvc_read_snapshot(&live);
    zvc_last_sampled[ZVC_PHOTO_GAMMA] = live.generation;
    ordinates = gamma_source(&live, ordinates, segment);
    ((void (*)(const uint32_t *, const uint32_t *, void *, uint32_t))0x63c2f02d)(
        ordinates, segment, context, arg);
}
#endif

#if ZVC_DIAG_PHOTO_TAILCALL
int photo_gamma_should_wrap(void)
{
    uint32_t gen = 0, sel = 0, mask = 0;
    int ok = zvc_read_gamma_gate(&gen, &sel, &mask);
    zvc_last_sampled[ZVC_PHOTO_GAMMA] = gen;
    return ok && sel && (mask & 4u);
}

void photo_gamma_submit(const uint32_t *ordinates, const uint32_t *segment,
                        void *context, uint32_t arg)
{
    photo_gamma_submit_active(ordinates, segment, context, arg);
}

__attribute__((naked, noinline)) void photo_gamma_entry(void)
{
    __asm__ volatile(
        "ldr ip, =zvc_photo_gamma_active\n"
        "ldr ip, [ip]\n"
        "cmp ip, #0\n"
        "bne 1f\n"
        "ldr ip, =0x63c2f02d\n"
        "bx ip\n"
        "1:\n"
        "push {r0, r1, r2, r3, r4, lr}\n"
        "bl photo_gamma_submit_active\n"
        "pop {r0, r1, r2, r3, r4, lr}\n"
        "bx lr\n"
    );
}
#elif ZVC_DIAG_PHOTO_THIN
void photo_gamma_submit(const uint32_t *ordinates, const uint32_t *segment,
                        void *context, uint32_t arg)
{
    uint32_t gen = 0, sel = 0, mask = 0;
    int ok = zvc_read_gamma_gate(&gen, &sel, &mask);
    if (!ok || !sel || !(mask & 4u)) {
        zvc_last_sampled[ZVC_PHOTO_GAMMA] = gen;
        ((void (*)(const uint32_t *, const uint32_t *, void *, uint32_t))0x63c2f02d)(
            ordinates, segment, context, arg);
        return;
    }
    photo_gamma_submit_active(ordinates, segment, context, arg);
}

__attribute__((naked, noinline)) void photo_gamma_entry(void)
{
    __asm__ volatile(
        "push {r0, r1, r2, r3, r4, lr}\n"
        "bl photo_gamma_submit\n"
        "pop {r0, r1, r2, r3, r4, lr}\n"
        "bx lr\n"
    );
}
#else
void photo_gamma_submit(const uint32_t *ordinates, const uint32_t *segment,
                        void *context, uint32_t arg)
{
    ZvcLiveSnapshot live;
    zvc_read_snapshot(&live);
    zvc_last_sampled[ZVC_PHOTO_GAMMA] = live.generation;
    ordinates = gamma_source(&live, ordinates, segment);
    ((void (*)(const uint32_t *, const uint32_t *, void *, uint32_t))0x63c2f02d)(
        ordinates, segment, context, arg);
}

__attribute__((naked, noinline)) void photo_gamma_entry(void)
{
    __asm__ volatile(
        "push {r0, r1, r2, r3, r4, lr}\n"
        "bl photo_gamma_submit\n"
        "pop {r0, r1, r2, r3, r4, lr}\n"
        "bx lr\n"
    );
}
#endif

void grid_adapter_entry(uint8_t *dest, const uint8_t *compact)
{
    if (!dest || !compact)
        return;
    for (unsigned int i = 0; i < 18; i++)
        dest[i] = compact[0x99 + i];

    ZvcGridSnapshot live;
    int ok = zvc_read_grid_snapshot(&live);
    zvc_last_sampled[ZVC_GRID] = live.generation;
    uint32_t native = (uint32_t)compact[0xac] | (uint32_t)compact[0xad] << 8 |
                      (uint32_t)compact[0xae] << 16 | (uint32_t)compact[0xaf] << 24;
    uint32_t pointer = native;
    uint8_t enabled = compact[0xb0];
    if (ok && live.sel && (live.mask & 8u)) {
        pointer = (uint32_t)(uintptr_t)live.grid;
        enabled = 1;
    } else if (ok && live.restore_grid) {
        /* The adapter has no target acknowledgement. Replay the native
         * descriptor on each bypass rather than consuming a shared counter. */
        pointer = native ? native : (uint32_t)(uintptr_t)ZERO_GRID_1620;
        enabled = 1;
    }
    *(volatile uint32_t *)(dest + 0x14) = pointer;
    dest[0x18] = enabled;
}

#if ZVC_DIAG_PREVIEW_THIN
static __attribute__((noinline)) void preview_gamma_copy_active(uint32_t *dest,
                                                                const uint32_t *native)
{
    ZvcLiveSnapshot live;
    zvc_read_snapshot(&live);
    zvc_last_sampled[ZVC_PREVIEW_GAMMA] = live.generation;
    const uint32_t *src = gamma_source(&live, native, native ? native + 96 : 0);
    if (src)
        for (unsigned int i = 0; i < 96; i++)
            dest[i] = src[i];
}

void preview_gamma_copy(uint32_t *dest, const uint32_t *native)
{
    uint32_t gen = 0, sel = 0, mask = 0;
    int ok = zvc_read_gamma_gate(&gen, &sel, &mask);
    if (!ok || !sel || !(mask & 4u)) {
        zvc_last_sampled[ZVC_PREVIEW_GAMMA] = gen;
        if (native)
            for (unsigned int i = 0; i < 96; i++)
                dest[i] = native[i];
        return;
    }
    preview_gamma_copy_active(dest, native);
}
#else
void preview_gamma_copy(uint32_t *dest, const uint32_t *native)
{
    ZvcLiveSnapshot live;
    zvc_read_snapshot(&live);
    zvc_last_sampled[ZVC_PREVIEW_GAMMA] = live.generation;
    const uint32_t *src = gamma_source(&live, native, native ? native + 96 : 0);
    if (src)
        for (unsigned int i = 0; i < 96; i++)
            dest[i] = src[i];
}
#endif

/* Reproduce the store and ordinate copy; resume after the original memcpy.
 * The following native block still copies all nine segment entries.
 * Zero net stack delta for both bypass (LUT off) and active (LUT on) paths.
 */
#if ZVC_DIAG_PREVIEW_ZERO
__attribute__((naked, noinline)) void preview_gamma_entry(void)
{
    __asm__ volatile(
        "str r0, [r7, #0x424]\n"
        "mov r0, #8\n"
        "1:\n"
        "ldr ip, =generation\n"
        "ldr r1, [ip]\n"
        ".inst 0xf57ff05b\n"
        "and r2, r1, #1\n"
        "ldr r3, =456\n"
        "ldr ip, =snapshots\n"
        "mla ip, r3, r2, ip\n"
        "ldr r2, [ip, #4]\n"
        "ldr r3, [ip, #8]\n"
        ".inst 0xf57ff05b\n"
        "ldr lr, =generation\n"
        "ldr lr, [lr]\n"
        "cmp lr, r1\n"
        "beq 2f\n"
        "subs r0, r0, #1\n"
        "bne 1b\n"
        "mov r1, r4\n"
        "b 3f\n"
        "2:\n"
        "ldr lr, =zvc_last_sampled\n"
        "str r1, [lr, #8]\n"
        "cmp r2, #0\n"
        "moveq r1, r4\n"
        "beq 3f\n"
        "tst r3, #4\n"
        "moveq r1, r4\n"
        "addne r1, ip, #68\n"
        "3:\n"
        "mov r2, #0x180\n"
        "add r0, r7, #0x27c\n"
        "ldr lr, =4f\n"
        "ldr ip, =0x63ae83ec\n"
        "bx ip\n"
        "4:\n"
        "ldr ip, =0x63e1a9c5\n"
        "bx ip\n"
    );
}
#else
__attribute__((naked, noinline)) void preview_gamma_entry(void)
{
    __asm__ volatile(
        "str r0, [r7, #0x424]\n"
        "push {r0, r1, r2, r3, r12, lr}\n"
        "add r0, r7, #0x27c\n"
        "mov r1, r4\n"
        "bl preview_gamma_copy\n"
        "pop {r0, r1, r2, r3, r12, lr}\n"
        "ldr r12, =0x63e1a9c5\n"
        "bx r12\n"
    );
}
#endif

#if ZVC_HAS_CHROMA_READER
#if ZVC_ENABLE_DYNAMIC_CHROMA
static inline int limit_chroma(unsigned int i, int value)
{
    int low = i < 4 ? -256 : 0;
    return value < low ? low : value > 255 ? 255 : value;
}

static __attribute__((noinline)) void submit_chroma(uint32_t C, uint32_t B,
                                                     const ZvcChromaSnapshot *live)
{
    if (live->coord.chroma_mode != ZVC_CHROMA_FULL || !C || !B)
        return;
    uint32_t s = *(const uint32_t *)C;
    uint32_t b3 = *(const uint32_t *)(B + 0x0c);
    if (!s || !b3 || ld8(s + 0x4e) || ld8(s + 0xc4))
        return;
    if (live->applied && live->strength10 == 10 && !live->saturation)
        return;

    int16_t correction[8];
    if (!live->applied)
        ((void (*)(int16_t *, uint32_t))0x63b024b5u)(correction, C);
    uint32_t b2 = ld8(s + 3) && ld8(s + 1) ? *(const uint32_t *)(B + 8) : 0;
    int blend = (int)((live->strength10 * 52429u + 256u) >> 9);
    int gain = 1024 + live->saturation * 48;
    for (unsigned int i = 0; i < 8; i++) {
        int neutral = i < 4 ? 0 : 128;
        uint32_t at = 2u * i;
        int value = live->applied ? *(volatile int16_t *)(b3 + 0x36 + at)
                                  : limit_chroma(i, live->coef24[i] + correction[i]);
        value = neutral + (((value - neutral) * blend + 512) >> 10);
        if (i >= 4)
            value = (value * gain + 512) >> 10;
        uint16_t output = (uint16_t)limit_chroma(i, value);
        st16(b3 + 0x36 + at, output);
        if (b2)
            st16(b2 + 0x6a + at, output);
    }
}
#endif

/* Match the original coordinator's call order and hold a private snapshot
 * across the consumer and the existing post-processing boundary. */
static void zvc_fl24_consumer(uint32_t C, uint32_t B, const ZvcChromaSnapshot *live)
    __attribute__((naked, noinline));

static void zvc_fl24_consumer(uint32_t C, uint32_t B, const ZvcChromaSnapshot *live)
{
    __asm__ volatile(
        "push {r4, lr}\n"
        "push {r2, r3}\n"
        "ldr  r12, =0x63b00aa5\n"
        "blx  r12\n"
        ".global zvc_fl24_consumer_return\n"
        "zvc_fl24_consumer_return:\n"
        "add  sp, sp, #8\n"
        "pop  {r4, pc}\n"
    );
}

uint32_t zvc_fl24_coord_entry(uint32_t C, uint32_t B)
{
    typedef void (*Stage)(uint32_t, uint32_t);
    ZvcChromaSnapshot live;
    int ok = zvc_read_chroma_snapshot(&live);
    live.applied = 0;
    ((Stage)0x63b02f4du)(C, B);
    zvc_fl24_consumer(C, B, &live);
    ((Stage)0x63b01a05u)(C, B);
    ((Stage)0x63aff919u)(C, B);
    ((Stage)0x63affc99u)(C, B);
    ((Stage)0x63de8ec7u)(C, B);
    zvc_last_sampled[ZVC_COORD] = live.coord.generation;
    if (ok) {
        apply_coord_snapshot(C, B, &live.coord);
#if ZVC_ENABLE_DYNAMIC_CHROMA
        submit_chroma(C, B, &live);
#endif
    }
    return ((uint32_t (*)(uint32_t, uint32_t))0x63b02269u)(C, B);
}

#if ZVC_ENABLE_FL24_TEST
/* ZV-1 II v2.01 FL slot-34 raw 24 chroma coefficients: base[8], delta1[8], delta2[8]. */
const int16_t zvc_fl24_table[24] = {
    -18, -34, -19, -87, -48, -35, 1, -63,
    -72,  56, -49,  77,   1, -31, 1,  -8,
    -75,  38, -66,  67,  28, -24, 63,  -8
};
#endif

__attribute__((naked, noinline)) void reader_detour(void)
{
    __asm__ volatile(
        "push {r4-r6, lr}\n"
        "cmp  r1, #30\n"
        "bhi  1f\n"
        /* Saved LRs in the interp (136 B) and consumer (304 B) frames.
         * The wrapper's private snapshot pointer follows both frames.
         * Include this detour's 16 B push in each offset. */
        "ldr  r3, [sp, #148]\n"
        "ldr  r12, =0x63b00c97\n"
        "cmp  r3, r12\n"
        "bne  1f\n"
        "ldr  r3, [sp, #452]\n"
        "ldr  r12, =zvc_fl24_consumer_return\n"
        "cmp  r3, r12\n"
        "bne  1f\n"
        "ldr  r5, [sp, #456]\n"
        "ldr  r3, [r5, #12]\n"
        "cmp  r3, #2\n"
        "bne  1f\n"
        "mov  r4, r0\n"
        "sub  sp, sp, #16\n"
        "mov  r0, sp\n"
        "mov  r1, r2\n"
        "ldr  r12, =0x63b024b5\n"
        "blx  r12\n"
        "mov  r0, #1\n"
        "str  r0, [r5, #100]\n"
        "add  r5, r5, #52\n"
        "mov  r6, #0\n"
        "2:\n"
        "ldrh r0, [r5, r6]\n"
        "ldrh r1, [sp, r6]\n"
        "add  r0, r0, r1\n"
        "add  r3, r4, r6\n"
        "strh r0, [r3]\n"
        "add  r12, r5, r6\n"
        "ldrh r1, [r12, #16]\n"
        "add  r1, r0, r1\n"
        "strh r1, [r3, #16]\n"
        "ldrh r1, [r12, #32]\n"
        "add  r1, r0, r1\n"
        "strh r1, [r3, #32]\n"
        "add  r6, r6, #2\n"
        "cmp  r6, #16\n"
        "bne  2b\n"
        "add  sp, sp, #16\n"
        "b    3f\n"
        "1:\n"
        "ldr  r12, =0x63b03fb9\n"
        "blx  r12\n"
        "3:\n"
        "pop  {r4-r6, lr}\n"
        "ldr  r12, =0x63b00aa0\n"
        "ldr  r3, [r12]\n"
        "ldr  r12, =0x63b00868\n"
        "add  r4, r4, r12\n"
        "ldr  r4, [r4, r3]\n"
        "mov  r11, r4\n"
        "ldr  lr, =0x63b00863\n"
        "ldr  r12, =0x63b0086b\n"
        "bx   r12\n"
    );
}
#endif
