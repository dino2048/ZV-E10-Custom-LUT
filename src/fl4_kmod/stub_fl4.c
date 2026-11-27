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


/* The recipe curve requires the stock 96-ordinate basis. Manual tone
 * adjustments can also operate on valid native output ordinates. */
static int known_segments(const uint32_t *segment)
{
    if (!segment)
        return 0;
    for (unsigned int i = 0; i < 9; i++)
        if (segment[i] != FL_SEG[i])
            return 0;
    return 1;
}

static const uint32_t *gamma_source(ZvcLiveSnapshot *live, const uint32_t *native,
                                    const uint32_t *segment)
{
    if (!live->sel || !(live->mask & 4u))
        return native;
    if (known_segments(segment))
        return live->gamma;
    if (!native || (!live->tone_low && !live->tone_high && !live->fade_floor))
        return native;

    /* The native curve may use a different input axis. Preserve that axis
     * and reject any data that does not look like 96 ordered 10-bit samples. */
    uint32_t previous = 0;
    for (unsigned int i = 0; i < 96; i++) {
        if (native[i] < previous || native[i] > 1023)
            return native;
        previous = native[i];
    }
    if (native[0] == native[95])
        return native;

    previous = 0;
    for (unsigned int i = 0; i < 96; i++) {
        uint32_t y = zvc_tone_ordinate((int)native[i], live->tone_low,
                                      live->tone_high, live->fade_floor);
        if (y < previous)
            y = previous;
        live->gamma[i] = y;
        previous = y;
    }
    return live->gamma;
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
