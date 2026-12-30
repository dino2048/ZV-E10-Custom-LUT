/*
 * stub_fl4.c - Low-level ARM/Thumb hook trampolines and parameter-injection stubs for zvc_fl4.ko.
 *
 * Covers:
 *  - style_copy_entry : normalizes upstream Creative Style baseline to Standard while LUT is active
 *                       and PP / Picture Effect are off.
 *  - stub_coord_c     : applies Q10 3x3 color matrix (and fixed 8-term chroma fallback when needed).
 *  - ec_gamma_entry   : unified single-point EC Gamma hook for Live View, Still JPEG, and Movie.
 *  - zvc_fl24_*       : passes 24-term dynamic chroma directly into Sony's native chroma interpolator
 *                       and clears stock BW/SE flags in the task descriptor.
 *  - grid_adapter_*   : submits the scaled 5x9x9 3D color grid.
 */
#include <stdint.h>
#include "fl4_data.h"
#include "dyn_look.h"

static inline void st16(uint32_t a, uint16_t v) { *(volatile uint16_t *)a = v; }
static inline uint8_t ld8(uint32_t a) { return *(volatile uint8_t *)a; }

#define ZVC_PP_MODE_VA 0x6448e5ccu
#define ZVC_PE_MODE_VA 0x6448e528u

static inline int zvc_should_bypass(void) {
    return (*(volatile uint32_t *)ZVC_PP_MODE_VA != 0u) ||
           (*(volatile uint32_t *)ZVC_PE_MODE_VA != 0u);
}

/* The overwritten LSRS instructions define r0 and NZC at the continuation.
 * Reuse the dead incoming r0 and leave r1 (the packed settings word) intact.
 * TST and LSRS preserve V. No stack or scratch register is needed. */
__attribute__((naked))
void style_copy_entry(void) {
    __asm__ volatile(
        "ldr r0, =zvc_ec_gamma_state\n"
        "ldr r0, [r0]\n"
        "tst r0, #%c0\n"
        "beq 1f\n"
        "ldr r0, =0x6448e5cc\n"
        "ldr r0, [r0]\n"
        "tst r0, r0\n"
        "bne 1f\n"
        "ldr r0, =0x6448e528\n"
        "ldr r0, [r0]\n"
        "tst r0, r0\n"
        "bne 1f\n"
        "mov r0, #0\n"
        "strb r0, [r4, #0x2c]\n"
        "b 2f\n"
        "1: strb r1, [r4, #0x2c]\n"
        "2: lsrs r0, r1, #8\n"
        "strb r0, [r4, #0x2d]\n"
        "lsrs r0, r1, #16\n"
        "ldr pc, =0x635d199d\n"
        ".ltorg\n"
        :: "i"(ZVC_STYLE_STD_ACTIVE));
}

static inline int16_t ld16s(uint32_t a) { return *(volatile int16_t *)a; }

static void copy_out(uint32_t dst, const int16_t *src, int n) {
    for (int i = 0; i < n; i++) st16(dst + (uint32_t)(2 * i), (uint16_t)src[i]);
}

/* Per-descriptor cache of Sony's live WB-calibrated stock ST 3x3 matrix
 * (and fixed 8-term chroma when dynamic chroma is disabled). Prevents
 * multi-frame feedback drift if Sony reuses b3 across frames without
 * rewriting b3+0x50, while picking up fresh WB matrix updates immediately. */
#define ZVC_MAT_CACHE_SLOTS 4u
typedef struct {
    uint32_t b3_va;
    int16_t stock_mat[9];
    int16_t last_out_mat[9];
#if !ZVC_ENABLE_DYNAMIC_CHROMA
    int16_t stock_coef[8];
    int16_t last_out_coef[8];
    uint8_t coef_valid;
#endif
    uint8_t mat_valid;
} ZvcStockCoordCache;

static ZvcStockCoordCache stock_coord_cache[ZVC_MAT_CACHE_SLOTS];
static unsigned int stock_coord_next;

static ZvcStockCoordCache *find_stock_coord_cache(uint32_t b3_va) {
    for (unsigned int i = 0; i < ZVC_MAT_CACHE_SLOTS; i++) {
        if (stock_coord_cache[i].b3_va == b3_va &&
            stock_coord_cache[i].mat_valid)
            return &stock_coord_cache[i];
    }
    for (unsigned int i = 0; i < ZVC_MAT_CACHE_SLOTS; i++) {
        if (!stock_coord_cache[i].mat_valid) {
            stock_coord_cache[i].b3_va = b3_va;
#if !ZVC_ENABLE_DYNAMIC_CHROMA
            stock_coord_cache[i].coef_valid = 0u;
#endif
            return &stock_coord_cache[i];
        }
    }
    unsigned int slot = stock_coord_next;
    stock_coord_next = (slot + 1u) & (ZVC_MAT_CACHE_SLOTS - 1u);
    stock_coord_cache[slot].b3_va = b3_va;
    stock_coord_cache[slot].mat_valid = 0u;
#if !ZVC_ENABLE_DYNAMIC_CHROMA
    stock_coord_cache[slot].coef_valid = 0u;
#endif
    return &stock_coord_cache[slot];
}

static void invalidate_stock_coord_cache(void) {
    for (unsigned int i = 0; i < ZVC_MAT_CACHE_SLOTS; i++) {
        stock_coord_cache[i].mat_valid = 0u;
#if !ZVC_ENABLE_DYNAMIC_CHROMA
        stock_coord_cache[i].coef_valid = 0u;
#endif
    }
}

/* ---- Hook 1: Matrix + Coef at 0x63de876e ---- */
static __attribute__((noinline))
void apply_coord_snapshot(uint32_t C, uint32_t B, const ZvcCoordSnapshot *live) {
    uint32_t mask = live->mask;
    if (!B || !live->sel)
        return;
    uint32_t b3 = *(volatile uint32_t *)(B + 0x0c);
    if (b3 == 0) return;

    unsigned int strength = live->strength10 > 10u ? 10u : live->strength10;
    int blend = (int)((strength * 52429u + 256u) >> 9);
    ZvcStockCoordCache *mc = find_stock_coord_cache(b3);

    if (mask & 1u) {
        int16_t cur[9];
        int same = mc->mat_valid;
        for (int i = 0; i < 9; i++) {
            cur[i] = ld16s(b3 + 0x50u + (uint32_t)(2 * i));
            if (same && cur[i] != mc->last_out_mat[i])
                same = 0;
        }
        if (!same) {
            for (int i = 0; i < 9; i++)
                mc->stock_mat[i] = cur[i];
        }

        int blended[9];
        if (strength >= 10u) {
            for (int i = 0; i < 9; i++)
                blended[i] = live->matrix[i];
        } else {
            for (int i = 0; i < 9; i++)
                blended[i] = mc->stock_mat[i] +
                             (((live->matrix[i] - mc->stock_mat[i]) * blend + 512) >> 10);
        }

        int16_t out_mat[9];
        if (live->saturation == 0) {
            for (int i = 0; i < 9; i++)
                out_mat[i] = (int16_t)blended[i];
        } else {
            static const int weights[3] = {306, 601, 117};
            int gain = 1024 + (int)live->saturation * 64;
            for (unsigned int row = 0; row < 3; row++) {
                for (unsigned int col = 0; col < 3; col++) {
                    int acc = 0;
                    for (unsigned int k = 0; k < 3; k++) {
                        int mix = ((1024 - gain) * weights[k]) >> 10;
                        if (row == k)
                            mix += gain;
                        acc += mix * blended[k * 3 + col];
                    }
                    out_mat[row * 3 + col] = (int16_t)((acc + 512) >> 10);
                }
            }
        }

        for (int i = 0; i < 9; i++)
            mc->last_out_mat[i] = out_mat[i];
        mc->mat_valid = 1u;

        copy_out(b3 + 0x50, out_mat, 9);
        uint32_t b0 = *(volatile uint32_t *)B;
        uint32_t t = b0 ? *(volatile uint32_t *)b0 : 0;
        if (t != 0) {
            static const uint8_t tidx[9] = { 0, 3, 6, 1, 4, 7, 2, 5, 8 };
            for (int i = 0; i < 9; i++) {
                st16(t + 0xae + (uint32_t)(2 * i), (uint16_t)out_mat[tidx[i]]);
            }
        }
    }

#if !ZVC_ENABLE_DYNAMIC_CHROMA
    if ((mask & 2u) && live->chroma_mode != ZVC_CHROMA_FULL) {
        uint32_t S = (C != 0) ? *(volatile uint32_t *)C : 0;
        if (S != 0 && ld8(S + 0x4e) == 0 && ld8(S + 0xc4) == 0) {
            int16_t cur_c[8];
            int same_c = mc->coef_valid;
            for (int i = 0; i < 8; i++) {
                cur_c[i] = ld16s(b3 + 0x36u + (uint32_t)(2 * i));
                if (same_c && cur_c[i] != mc->last_out_coef[i])
                    same_c = 0;
            }
            if (!same_c) {
                for (int i = 0; i < 8; i++)
                    mc->stock_coef[i] = cur_c[i];
            }
            int16_t out_c[8];
            int gain = 1024 + (int)live->saturation * 48;
            for (int i = 0; i < 8; i++) {
                int v = strength >= 10u
                      ? live->coef[i]
                      : mc->stock_coef[i] +
                        (((live->coef[i] - mc->stock_coef[i]) * blend + 512) >> 10);
                if (i >= 4 && live->saturation != 0)
                    v = (v * gain + 512) >> 10;
                int low = i < 4 ? -256 : 0;
                v = v < low ? low : v > 255 ? 255 : v;
                out_c[i] = (int16_t)v;
                mc->last_out_coef[i] = out_c[i];
            }
            mc->coef_valid = 1u;
            copy_out(b3 + 0x36, out_c, 8);
            if (ld8(S + 3) != 0 && ld8(S + 1) != 0) {
                uint32_t b2 = *(volatile uint32_t *)(B + 0x08);
                if (b2 != 0) copy_out(b2 + 0x6a, out_c, 8);
            }
        }
    }
#endif
}

void stub_coord_c(uint32_t C, uint32_t B) {
    if (!B || zvc_should_bypass()) {
        invalidate_stock_coord_cache();
        return;
    }
    ZvcCoordSnapshot live;
    int ok = zvc_read_coord_snapshot(&live);
    zvc_last_sampled[ZVC_COORD] = live.generation;
    if (ok && live.sel)
        apply_coord_snapshot(C, B, &live);
    else
        invalidate_stock_coord_cache();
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
        ".ltorg\n"
    );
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

int zvc_resample_gamma_g0s1(uint32_t dst_y[96], const uint32_t src_y[96])
{
    static const uint32_t G0S1_SEG[9] = { 2u, 2u, 4u, 3u, 4u, 4u, 3u, 3u, 4u };
    return resample_gamma(dst_y, src_y, G0S1_SEG);
}

/* Cached movie gamma ordinates: avoids 96 software divisions on every 60 Hz
 * steady-state movie frame while staying strictly keyed on (generation, axis). */
static uint32_t movie_gamma_cache_valid;
static uint32_t movie_gamma_cache_gen;
static uint32_t movie_gamma_cache_axis[9];
static uint32_t movie_gamma_cache_y[96];

/* The native continuation copies the original nine exponents. Only the
 * ordinates need replacing, after the movie wrapper's native fallback. */
static __attribute__((noinline)) int movie_gamma_resample(uint32_t *dest,
                                                          const uint32_t *axis)
{
    ZvcLiveSnapshot live;
    zvc_read_snapshot(&live);
    if (!live.sel || !(live.mask & 4u) || zvc_should_bypass())
        return 0;

    if (movie_gamma_cache_valid && movie_gamma_cache_gen == live.generation) {
        unsigned int same = 1u;
        for (unsigned int i = 0; i < 9u; i++) {
            if (movie_gamma_cache_axis[i] != axis[i]) {
                same = 0u;
                break;
            }
        }
        if (same) {
            ((void (*)(uint32_t *, const uint32_t *, uint32_t))0x63ae83ecu)(
                dest, movie_gamma_cache_y, 384u);
            return 1;
        }
    }

    if (!resample_gamma(dest, live.gamma, axis))
        return 0;

    movie_gamma_cache_valid = 0u;
    for (unsigned int i = 0; i < 9u; i++)
        movie_gamma_cache_axis[i] = axis[i];
    ((void (*)(uint32_t *, const uint32_t *, uint32_t))0x63ae83ecu)(
        movie_gamma_cache_y, dest, 384u);
    movie_gamma_cache_gen = live.generation;
    movie_gamma_cache_valid = 1u;
    return 1;
}

__attribute__((noinline)) void movie_gamma_copy(uint32_t *dest, const uint32_t *native,
                                                uint32_t caller)
{
    uint32_t generation, sel, mask;
    if ((caller == 0x63c080e5u || caller == 0x63c07edfu) &&
        !zvc_should_bypass() &&
        zvc_read_gamma_gate(&generation, &sel, &mask) && sel && (mask & 4u) &&
        movie_gamma_resample(dest, native + 96))
        return;

    ((void (*)(uint32_t *, const uint32_t *, uint32_t))0x63ae83ecu)(dest, native, 384u);
}

__attribute__((naked, noinline)) void movie_isp_gamma_entry(void)
{
    __asm__ volatile(
        "str r0, [r7, #0x424]\n"
        "ldr r2, [sp, #20]\n" /* 0x63e1a982 saved caller LR */
        "push {r4, lr}\n"
        "add r0, r7, #0x27c\n"
        "mov r1, r4\n"
        "bl movie_gamma_copy\n"
        "pop {r4, lr}\n"
        "ldr pc, =0x63e1a9c5\n");
}

__attribute__((naked, noinline)) void movie_buffer_gamma_entry(void)
{
    __asm__ volatile(
        "ldr r2, [sp, #12]\n" /* 0x63e1aaaa saved caller LR */
        "push {r4, lr}\n"
        "mov r0, r6\n"
        "mov r1, r5\n"
        "bl movie_gamma_copy\n"
        "pop {r4, lr}\n"
        "add r5, r5, #0x180\n"
        "add r6, r6, #0x180\n"
        "ldr pc, =0x63e1aad3\n");
}

/* Single-point EC Gamma hook at 0x63BE0182 (FUN_63BE0148, LiveView + Still + Movie).
 * Zero net stack delta, no firmware calls, no .data table mutation.
 * Replays original 5 instructions last so CPSR Z-flag for beq.w at 0x63BE018E is preserved. */
__attribute__((naked, noinline)) void ec_gamma_entry(void)
{
    __asm__ volatile(
        "ldr  r0, =0x6448e5cc\n"
        "ldr  r0, [r0]\n"
        "cmp  r0, #0\n"
        "bne  1f\n"
        "ldr  r0, =0x6448e528\n"
        "ldr  r0, [r0]\n"
        "cmp  r0, #0\n"
        "bne  1f\n"
        "ldrb r0, [r4, #0x631]\n"
        "ldrb r1, [r4, #0x633]\n"
        "orr  r0, r0, r1\n"
        "ldrb r1, [r4, #0x635]\n"
        "orrs r0, r0, r1\n"
        "bne  1f\n"
        "ldrb r0, [r4, #0x639]\n"
        "cmp  r0, #8\n"
        "bhi  1f\n"
        "ldr  r1, =0x1fb\n"
        "mov  r1, r1, lsr r0\n"
        "tst  r1, #1\n"
        "beq  1f\n"
        "ldrb r1, [r4, #0x636]\n"
        "cmp  r1, #1\n"
        "bhi  1f\n"
        "cmp  r0, #0\n"
        "cmpeq r1, #1\n"
        "ldreq r0, =zvc_ec_gamma_g0s1\n"
        "ldrne r0, =zvc_ec_gamma_std\n"
        "ldr  r2, =zvc_ec_gamma_state\n"
        "ldr  r2, [r2]\n"
        ".inst 0xf57ff05b\n"
        "tst  r2, #1\n"
        "beq  1f\n"
        "and  r3, r2, #6\n"
        "ldr  ip, =zvc_ec_gamma_guards\n"
        "add  ip, ip, r3, lsl #1\n"
        /* A stale state cannot pin a recycled slot: compare its token inside
         * the same exclusive transaction that increments the reader count. */
        ".arch armv7-a\n"
        "2: ldrex r1, [ip]\n"
        "eor  r3, r1, r2\n"
        "lsrs r3, r3, #8\n"
        "bne  3f\n"
        "and  r3, r1, #255\n"
        "cmp  r3, #255\n"
        "beq  3f\n"
        "add  r1, r1, #1\n"
        "strex r3, r1, [ip]\n"
        "cmp  r3, #0\n"
        "bne  2b\n"
        ".arch armv5te\n"
        ".inst 0xf57ff05b\n"
        /* Use the same settings byte for the stock branch and the pin. The
         * forced override can replace r6, so it must keep the stock pointer. */
        "ldr  r3, =0x3e3c\n"
        "ldr  r1, [r5, r3]\n"
        "ldrb r3, [r1]\n"
        "str  r1, [sp, #36]\n"
        "cmp  r3, #0\n"
        "ldrne r1, [sp, #32]\n"
        "cmpne r3, r1\n"
        "bne  4f\n"
        "cmp  r3, #0\n"
        "bne  5f\n"
        "4:\n"
        "ldr  ip, =zvc_last_sampled\n"
        "mov  r1, r2, lsr #8\n"
        "str  r1, [ip, #4]\n"
        "str  r1, [ip, #8]\n"
        "and  r2, r2, #6\n"
        "mov  r2, r2, lsr #1\n"
        "ldr  r1, =436\n"
        "mla  r6, r1, r2, r0\n"
        "b    6f\n"
        ".arch armv7-a\n"
        "3: clrex\n"
        "b    1f\n"
        "5: ldrex r1, [ip]\n"
        "sub  r1, r1, #1\n"
        "strex r2, r1, [ip]\n"
        "cmp  r2, #0\n"
        "bne  5b\n"
        ".arch armv5te\n"
        "6: ldr r2, [sp, #36]\n"
        "mov  r1, r8\n"
        "b    7f\n"
        "1:\n"
        "mov  r1, r8\n"
        "ldr  r3, =0x3e3c\n"
        "ldr  r2, [r5, r3]\n"
        "ldrb r3, [r2, #0]\n"
        "str  r2, [sp, #36]\n"
        "7: cmp r3, #0\n"
        "ldr  ip, =0x63be018f\n"
        "bx   ip\n"
    );
}

/* The native function keeps r6 through its final read, so the selected
 * record identifies the pin even when a reader was suspended across writes. */
__attribute__((naked, noinline)) void ec_gamma_return(void)
{
    __asm__ volatile(
        "mrs  ip, cpsr\n"
        "ldr  r0, =zvc_ec_gamma_std\n"
        "sub  r1, r6, r0\n"
        "ldr  r2, =1744\n"
        "cmp  r1, r2\n"
        "blo  1f\n"
        "ldr  r0, =zvc_ec_gamma_g0s1\n"
        "sub  r1, r6, r0\n"
        "cmp  r1, r2\n"
        "bhs  4f\n"
        "1: ldr r0, =zvc_ec_gamma_guards\n"
        "ldr  r2, =436\n"
        "2: subs r1, r1, r2\n"
        "addhs r0, r0, #4\n"
        "bhs  2b\n"
        ".inst 0xf57ff05b\n"
        ".arch armv7-a\n"
        "3: ldrex r1, [r0]\n"
        "sub  r1, r1, #1\n"
        "strex r2, r1, [r0]\n"
        "cmp  r2, #0\n"
        "bne  3b\n"
        ".arch armv5te\n"
        "4: mov r0, r8\n"
        "msr  cpsr_f, ip\n"
        "add  sp, sp, #156\n"
        "ldmia sp!, {r4-r11, pc}\n"
    );
}

/* LiveView/Movie 60 Hz descriptor sync caller (0x63afeb56: BL 0x63dec4a8).
 * Downstream consumer 0x63c2f28c -> 0x63d122bc writes CamCore +0x15d40 = 1 and
 * synchronously copies 1620 B into uncached 3D-LUT MMIO (+0x17000..+0x17800)
 * without VBLANK wait (~15-30 us = 2-4 scanlines in 1080p 120fps).
 * Match stock 0x63aff918 semantics: pulse enabled=1 for a few frames only when
 * the grid/generation/metadata/epoch changes or stock itself requests an upload,
 * then keep enabled=0 in steady state so CamCore SRAM retains its contents
 * without mid-scanout bus contention. Still/Develop callers always upload. */
#define ZVC_GRID_LV_CALLER   0x63afeb5bu
#define ZVC_GRID_CACHE_SLOTS 8u
#define ZVC_GRID_PULSE_LEN   4u

typedef struct {
    uint32_t dest_va;
    uint32_t last_ptr;
    uint32_t last_gen;
    uint32_t last_epoch;
    uint32_t meta_hash;
    uint8_t  pulse_left;
    uint8_t  valid;
} ZvcGridLvState;

static ZvcGridLvState grid_lv_cache[ZVC_GRID_CACHE_SLOTS];
static uint32_t grid_lv_next_evict;
static volatile uint32_t grid_lv_epoch;

static uint32_t hash_grid_meta(const uint8_t *m)
{
    uint32_t h = 2166136261u;
    for (unsigned int i = 0; i < 18u; i++) {
        h ^= (uint32_t)m[i];
        h *= 16777619u;
    }
    return h;
}

static ZvcGridLvState *find_or_alloc_grid_lv(uint32_t dest_va)
{
    for (unsigned int i = 0; i < ZVC_GRID_CACHE_SLOTS; i++) {
        if (grid_lv_cache[i].valid && grid_lv_cache[i].dest_va == dest_va)
            return &grid_lv_cache[i];
    }
    for (unsigned int i = 0; i < ZVC_GRID_CACHE_SLOTS; i++) {
        if (!grid_lv_cache[i].valid) {
            grid_lv_cache[i].dest_va = dest_va;
            grid_lv_cache[i].valid = 1u;
            grid_lv_cache[i].last_ptr = 0u;
            grid_lv_cache[i].pulse_left = 0u;
            return &grid_lv_cache[i];
        }
    }
    unsigned int slot = grid_lv_next_evict;
    grid_lv_next_evict = (slot + 1u) & (ZVC_GRID_CACHE_SLOTS - 1u);
    grid_lv_cache[slot].dest_va = dest_va;
    grid_lv_cache[slot].valid = 1u;
    grid_lv_cache[slot].last_ptr = 0u;
    grid_lv_cache[slot].pulse_left = 0u;
    return &grid_lv_cache[slot];
}

void grid_adapter_entry(uint8_t *dest, const uint8_t *compact)
{
    if (!dest || !compact)
        return;
    uint32_t caller = (uint32_t)(uintptr_t)__builtin_return_address(0);
    for (unsigned int i = 0; i < 18; i++)
        dest[i] = compact[0x99 + i];

    uint32_t stock_ptr = (uint32_t)compact[0xac] | (uint32_t)compact[0xad] << 8 |
                         (uint32_t)compact[0xae] << 16 | (uint32_t)compact[0xaf] << 24;
    uint8_t stock_en = compact[0xb0];
    uint32_t pointer = stock_ptr;
    uint8_t enabled = stock_en;
    int bypass = zvc_should_bypass();
    ZvcGridSnapshot live;
    int ok = zvc_read_grid_snapshot(&live);
    if (!bypass)
        zvc_last_sampled[ZVC_GRID] = live.generation;

    int zvc_override = 0;
    if (ok && !bypass && live.sel && (live.mask & 8u)) {
        pointer = (uint32_t)(uintptr_t)live.grid;
        enabled = 1;
        zvc_override = 1;
    } else if (zvc_grid_was_selected && (!pointer || !enabled)) {
        /* A fresh descriptor can feed an ISP slot that still has a LUT grid.
         * The consumer skips the upload unless both fields are nonzero.
         * Supply a neutral grid pulse whenever stock supplies no upload. */
        pointer = (uint32_t)(uintptr_t)ZERO_GRID_1620;
        enabled = 1;
        zvc_override = 1;
    }

    if (caller != ZVC_GRID_LV_CALLER) {
        /* Still/Develop/mode-init paths always upload and invalidate LV cache
         * so the next 60 Hz LV/Movie frame re-syncs CamCore SRAM cleanly. */
        grid_lv_epoch++;
        *(volatile uint32_t *)(dest + 0x14) = pointer;
        dest[0x18] = enabled;
        return;
    }

    ZvcGridLvState *st = find_or_alloc_grid_lv((uint32_t)(uintptr_t)dest);
    if (!zvc_override) {
        /* Stock path (LUT never selected or PP/PE supplying its own grid):
         * pass stock through verbatim and mark cache dirty for future return. */
        st->last_ptr = 0u;
        st->pulse_left = 0u;
        *(volatile uint32_t *)(dest + 0x14) = pointer;
        dest[0x18] = enabled;
        return;
    }

    uint32_t epoch = grid_lv_epoch;
    uint32_t mhash = hash_grid_meta(compact + 0x99);
    if (st->last_ptr != pointer ||
        st->last_gen != live.generation ||
        st->last_epoch != epoch ||
        st->meta_hash != mhash ||
        stock_en != 0u) {
        st->last_ptr = pointer;
        st->last_gen = live.generation;
        st->last_epoch = epoch;
        st->meta_hash = mhash;
        st->pulse_left = ZVC_GRID_PULSE_LEN;
    }

    if (st->pulse_left > 0u) {
        st->pulse_left--;
        *(volatile uint32_t *)(dest + 0x14) = pointer;
        dest[0x18] = 1u;
    } else {
        *(volatile uint32_t *)(dest + 0x14) = 0u;
        dest[0x18] = 0u;
    }
}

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
    /* When reader_detour ran (live->applied), Sony's native WB interpolator
     * already produced the exact stock-ST -> LUT strength-blended chroma in
     * b3+0x36. Only post-apply user saturation when nonzero. */
    if (live->applied && !live->saturation)
        return;

    uint32_t b2 = ld8(s + 3) && ld8(s + 1) ? *(const uint32_t *)(B + 8) : 0;
    int gain = 1024 + live->saturation * 48;
    if (live->applied) {
        for (unsigned int i = 4; i < 8; i++) {
            uint32_t at = 2u * i;
            int value = *(volatile int16_t *)(b3 + 0x36 + at);
            value = (value * gain + 512) >> 10;
            uint16_t output = (uint16_t)limit_chroma(i, value);
            st16(b3 + 0x36 + at, output);
            if (b2)
                st16(b2 + 0x6a + at, output);
        }
        return;
    }

    int16_t correction[8];
    int16_t stock24[24];
    unsigned int strength = live->strength10 > 10u ? 10u : live->strength10;
    if (strength < 10u) {
        uint32_t c1 = ((const uint32_t *)C)[1];
        uint32_t std_slot = (c1 && ld8(c1 + 3u) != 0u) ? 0u : 4u;
        ((void (*)(int16_t *, uint32_t, uint32_t))0x63b03fb9u)(stock24, std_slot, C);
    }
    ((void (*)(int16_t *, uint32_t))0x63b024b5u)(correction, C);
    int blend = (int)((strength * 52429u + 256u) >> 9);
    for (unsigned int i = 0; i < 8; i++) {
        uint32_t at = 2u * i;
        int target = limit_chroma(i, live->coef24[i] + correction[i]);
        int value = strength >= 10u
                  ? target
                  : stock24[i] + (((target - stock24[i]) * blend + 512) >> 10);
        if (i >= 4 && live->saturation != 0)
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
    int bypass = zvc_should_bypass();
    ZvcChromaSnapshot live;
    int ok = bypass ? 0 : zvc_read_chroma_snapshot(&live);
    if (!ok)
        live.coord.chroma_mode = ZVC_CHROMA_FIXED;
    live.applied = 0;
    const uint32_t *params = (const uint32_t *)C;
    const uint32_t *blocks = (const uint32_t *)B;
    int suppress_style = ok && live.coord.sel && C && B;
    unsigned int aux_mode = 0;
    uint8_t *cache = 0;
    unsigned int old_chroma = 0, old_mode = 0;
    if (suppress_style && params[0]) {
        aux_mode = ld8(params[0] + 1u);
        if (!aux_mode && blocks[4]) {
            cache = (uint8_t *)blocks[4] + 0x24u;
            old_chroma = cache[0];
            old_mode = cache[1];
        }
    }
    ((Stage)0x63b02f4du)(C, B);
    if (suppress_style) {
        uint8_t *desc = (uint8_t *)blocks[3];
        if (desc) {
            uint8_t *task = blocks[0] ? *(uint8_t **)blocks[0] : 0;
            uint32_t s = params[0];
            uint32_t c1 = params[1];
            uint8_t std_slot = (c1 && ld8(c1 + 3u) != 0u) ? 0u : 4u;
            /* Stage 1 constructs desc and copies it before returning. Only
             * touch the secondary copy when the native memcpy ran. */
            uint8_t *aux = blocks[2] && aux_mode && s && ld8(s + 3u)
                         ? (uint8_t *)blocks[2] + 0x87u : 0;
            uint8_t mode = desc[8];
            if (mode == 1u || mode == 2u) {
                desc[8] = 0;
                if (task) task[0x36a] = 0;
                if (aux) aux[8] = 0;
            }
            if (desc[0] != std_slot) {
                desc[0] = std_slot;
                if (task) task[0x364] = std_slot;
                if (aux) aux[0] = std_slot;
            }
            if (desc[1] != std_slot) {
                desc[1] = std_slot;
                if (task) task[0x365] = std_slot;
                if (aux) aux[1] = std_slot;
                if (cache) {
                    desc[7] = old_chroma != std_slot || old_mode != desc[2];
                    cache[0] = std_slot;
                }
            }
            /* Only the proven still caller consumes these offsets in C[1]. */
            if ((uintptr_t)__builtin_return_address(0) == 0x63b2dd0fu) {
                uint8_t *still = (uint8_t *)c1;
                if (still && still != task) {
                    if (still[0x36a] == 1u || still[0x36a] == 2u)
                        still[0x36a] = 0;
                    if (still[0x364] != std_slot)
                        still[0x364] = std_slot;
                    if (still[0x365] != std_slot)
                        still[0x365] = std_slot;
                }
            }
        }
    }
    zvc_fl24_consumer(C, B, &live);
    ((Stage)0x63b01a05u)(C, B);
    ((Stage)0x63aff919u)(C, B);
    ((Stage)0x63affc99u)(C, B);
    ((Stage)0x63de8ec7u)(C, B);
    if (!bypass)
        zvc_last_sampled[ZVC_COORD] = live.coord.generation;
    if (ok && live.coord.sel) {
        apply_coord_snapshot(C, B, &live.coord);
#if ZVC_ENABLE_DYNAMIC_CHROMA
        submit_chroma(C, B, &live);
#endif
    } else {
        invalidate_stock_coord_cache();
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

static __attribute__((noinline, used)) void zvc_fl24_fill_table(
    int16_t *out24, uint32_t slot_idx, uint32_t C, ZvcChromaSnapshot *live)
{
    int16_t corr[8];
    unsigned int strength = live->strength10 > 10u ? 10u : live->strength10;
    if (strength < 10u) {
        /* Load Sony's native ST 24-term chroma table (already includes corr)
         * as the 0% baseline before blending toward the active LUT table. */
        ((void (*)(int16_t *, uint32_t, uint32_t))0x63b03fb9u)(out24, slot_idx, C);
    }
    ((void (*)(int16_t *, uint32_t))0x63b024b5u)(corr, C);
    live->applied = 1u;
    if (strength >= 10u) {
        for (unsigned int i = 0; i < 8u; i++) {
            int b = live->coef24[i] + corr[i];
            out24[i] = (int16_t)b;
            out24[i + 8u] = (int16_t)(b + live->coef24[i + 8u]);
            out24[i + 16u] = (int16_t)(b + live->coef24[i + 16u]);
        }
        return;
    }
    int blend = (int)((strength * 52429u + 256u) >> 9);
    for (unsigned int i = 0; i < 8u; i++) {
        int b = live->coef24[i] + corr[i];
        int t1 = b + live->coef24[i + 8u];
        int t2 = b + live->coef24[i + 16u];
        out24[i]       = (int16_t)(out24[i]       + (((b  - out24[i])       * blend + 512) >> 10));
        out24[i + 8u]  = (int16_t)(out24[i + 8u]  + (((t1 - out24[i + 8u])  * blend + 512) >> 10));
        out24[i + 16u] = (int16_t)(out24[i + 16u] + (((t2 - out24[i + 16u]) * blend + 512) >> 10));
    }
}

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
        "mov  r3, r5\n"
        "bl   zvc_fl24_fill_table\n"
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
        ".ltorg\n"
    );
}
#endif
