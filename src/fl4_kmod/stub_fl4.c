#include <stdint.h>
#include "fl4_data.h"
#include "dyn_look.h"

static inline void st16(uint32_t a, uint16_t v) { *(volatile uint16_t *)a = v; }
static inline uint8_t ld8(uint32_t a) { return *(volatile uint8_t *)a; }

static void copy_out(uint32_t dst, const int16_t *src, int n) {
    for (int i = 0; i < n; i++) st16(dst + (uint32_t)(2 * i), (uint16_t)src[i]);
}

/* ---- Hook 1: Matrix + Coef at 0x63de876e ---- */
static void stub_coord_impl(uint32_t C, uint32_t B) {
    if (!B)
        return;
    ZvcLiveSnapshot live;
    zvc_read_snapshot(&live);
    zvc_last_sampled[ZVC_COORD] = live.generation;
    uint32_t mask = live.mask;
    if (!live.sel)
        return;
    uint32_t b3 = *(volatile uint32_t *)(B + 0x0c);
    if (b3 == 0) return;

    if (mask & 1u) {
        copy_out(b3 + 0x50, live.matrix, 9);
        uint32_t b0 = *(volatile uint32_t *)B;
        uint32_t t = b0 ? *(volatile uint32_t *)b0 : 0;
        if (t != 0) {
            static const uint8_t tidx[9] = { 0, 3, 6, 1, 4, 7, 2, 5, 8 };
            for (int i = 0; i < 9; i++) {
                st16(t + 0xae + (uint32_t)(2 * i), (uint16_t)live.matrix[tidx[i]]);
            }
        }
    }

    if (mask & 2u) {
        uint32_t S = (C != 0) ? *(volatile uint32_t *)C : 0;
        if (S != 0 && ld8(S + 0x4e) == 0 && ld8(S + 0xc4) == 0) {
            copy_out(b3 + 0x36, live.coef, 8);
            if (ld8(S + 3) != 0 && ld8(S + 1) != 0) {
                uint32_t b2 = *(volatile uint32_t *)(B + 0x08);
                if (b2 != 0) copy_out(b2 + 0x6a, live.coef, 8);
            }
        }
    }
}

void stub_coord_c(uint32_t C, uint32_t B) {
    stub_coord_impl(C, B);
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

static const uint32_t *gamma_source(ZvcLiveSnapshot *live, const uint32_t *native,
                                    const uint32_t *segment)
{
    if (!live->sel || !(live->mask & 4u))
        return native;
    if (known_segments(segment))
        return live->gamma;
    uint32_t tmp[96];
    if (resample_gamma(tmp, live->gamma, segment)) {
        for (unsigned int i = 0; i < 96u; i++)
            live->gamma[i] = tmp[i];
        return live->gamma;
    }
    return native;
}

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

void grid_adapter_entry(uint8_t *dest, const uint8_t *compact)
{
    if (!dest || !compact)
        return;
    for (unsigned int i = 0; i < 18; i++)
        dest[i] = compact[0x99 + i];

    ZvcLiveSnapshot live;
    zvc_read_snapshot(&live);
    zvc_last_sampled[ZVC_GRID] = live.generation;
    uint32_t native = (uint32_t)compact[0xac] | (uint32_t)compact[0xad] << 8 |
                      (uint32_t)compact[0xae] << 16 | (uint32_t)compact[0xaf] << 24;
    uint32_t pointer = native;
    uint8_t enabled = compact[0xb0];
    if (live.sel && (live.mask & 8u)) {
        pointer = (uint32_t)(uintptr_t)live.grid;
        enabled = 1;
    } else if (live.restore_grid) {
        /* The adapter has no target acknowledgement. Replay the native
         * descriptor on each bypass rather than consuming a shared counter. */
        pointer = native ? native : (uint32_t)(uintptr_t)ZERO_GRID_1620;
        enabled = 1;
    }
    *(volatile uint32_t *)(dest + 0x14) = pointer;
    dest[0x18] = enabled;
}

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

/* Reproduce the store and ordinate copy; resume after the original memcpy.
 * The following native block still copies all nine segment entries.
 */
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
