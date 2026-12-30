/* Shared dynamic look packet (0x7E5C) for zvc_fl4.ko and zvc_boot.c. */
#pragma once

#include <stddef.h>
#include <stdint.h>
#define ZVC_FD_STAT 0x7E59u
#define ZVC_PAUSED_PP 1u
#define ZVC_PAUSED_PE 2u

#define MAX_DYN_LOOKS 24
#ifndef ZVC_ENABLE_FL24_TEST
#define ZVC_ENABLE_FL24_TEST 0
#endif
#ifndef ZVC_ENABLE_DYNAMIC_CHROMA
#define ZVC_ENABLE_DYNAMIC_CHROMA 0
#endif
#define ZVC_HAS_CHROMA_READER (ZVC_ENABLE_FL24_TEST || ZVC_ENABLE_DYNAMIC_CHROMA)
#define ZVC_CHROMA_FIXED 1u
#define ZVC_CHROMA_FULL 2u

typedef struct {
    uint32_t slot_idx;      /* 0..23 (maps to sel 1..24) */
    uint32_t grid_enabled;  /* 0 = identity zero grid, 1 = use grid1620 */
    int16_t  matrix[9];
    int16_t  coef[8];
    uint16_t pad0;
    uint32_t gamma96[96];
    uint32_t grid1620[405];
} ZvcLookSlotPacket;

typedef struct {
    ZvcLookSlotPacket fixed;
    int16_t coef24[24];
} ZvcLookSlotPacket24;

_Static_assert(sizeof(ZvcLookSlotPacket24) == 2096, "dynamic slot packet size");

#define ZVC_VISIBLE_LOOKS 18u
#define ZVC_LOOK_ID_BYTES 32u
#define ZVC_FD_LOAD 0x7E5Cu
#define ZVC_FD_APPLY 0x7E5Du
#define ZVC_FD_CATALOG 0x7E5Eu
#define ZVC_CATALOG_COMMIT 0x100u
#define ZVC_CATALOG_ABORT 0x101u
#define ZVC_CATALOG_MATCH 0x102u
#define ZVC_CATALOG_EMPTY 0x103u
#define ZVC_CATALOG_HOT_BEGIN 0x200u /* + entry count; argument is old digest */
#define ZVC_CATALOG_HOT_SELECT 0x240u /* + new slot; argument is packed adjustment */
#define ZVC_CATALOG_HOT_COMMIT 0x260u
#define ZVC_CATALOG_HOT_ABORT 0x261u

typedef struct {
    int8_t contrast, saturation, highlights, shadows;
    uint8_t fade, strength10;
} ZvcLookAdjust;

static inline int zvc_adjust_valid(ZvcLookAdjust a)
{
    return a.contrast >= -9 && a.contrast <= 9 &&
           a.saturation >= -9 && a.saturation <= 9 &&
           a.highlights >= -9 && a.highlights <= 9 &&
           a.shadows >= -9 && a.shadows <= 9 &&
           a.fade <= 9 && a.strength10 >= 1 && a.strength10 <= 10;
}

/* Packed scalar in the write buffer argument. FD_APPLY never dereferences it. */
static inline uint32_t zvc_pack_adjust(ZvcLookAdjust a)
{
    return (uint32_t)(a.contrast + 9) | (uint32_t)(a.saturation + 9) << 5 |
           (uint32_t)(a.highlights + 9) << 10 | (uint32_t)(a.shadows + 9) << 15 |
           (uint32_t)a.fade << 20 | (uint32_t)a.strength10 << 24;
}

static inline ZvcLookAdjust zvc_unpack_adjust(uint32_t bits)
{
    return (ZvcLookAdjust) {
        (int8_t)((int)(bits & 31u) - 9),
        (int8_t)((int)((bits >> 5) & 31u) - 9),
        (int8_t)((int)((bits >> 10) & 31u) - 9),
        (int8_t)((int)((bits >> 15) & 31u) - 9),
        (uint8_t)((bits >> 20) & 15u),
        (uint8_t)((bits >> 24) & 15u),
    };
}

typedef struct {
    uint32_t generation, sel, mask, strength10;
    int32_t tone_low, tone_high;
    uint32_t fade_floor;
    int16_t matrix[9], coef[8];
    uint8_t chroma_mode;
    int8_t saturation;
    uint32_t gamma[96];
    const uint32_t *grid;
} ZvcLiveSnapshot;

/* Alter the output ordinates without touching the native input axis. */
static inline uint32_t zvc_tone_ordinate(int x, int low, int high, uint32_t floor)
{
    int y = x < 471 ? x - ((low * ((x * (471 - x)) >> 8)) >> 4)
                    : x + ((high * (((x - 471) * (1023 - x)) >> 8)) >> 4);
    y = y < 0 ? 0 : y > 1023 ? 1023 : y;
    uint32_t n = (uint32_t)y * (1023u - floor) + 511u;
    /* Exact division by 1023 over this numerator range. */
    return floor + ((n + 1u + (n >> 10)) >> 10);
}

enum ZvcHook {
    ZVC_COORD, ZVC_PHOTO_GAMMA, ZVC_PREVIEW_GAMMA, ZVC_GRID, ZVC_HOOK_COUNT
};
typedef struct {
    uint32_t generation, sel, mask, chroma_mode;
    int16_t matrix[9], coef[8];
    uint8_t strength10;
    int8_t saturation;
} ZvcCoordSnapshot;

#if ZVC_HAS_CHROMA_READER
_Static_assert(offsetof(ZvcCoordSnapshot, chroma_mode) == 12, "FL24 assembly mode offset");
#endif

typedef struct {
    uint32_t generation, sel, mask;
    const uint32_t *grid;
} ZvcGridSnapshot;

typedef struct {
    uint32_t y[96];
    uint32_t exps[9];
    uint32_t bit_depth;
    uint32_t gamma_id;
    uint32_t sub_flag;
    uint32_t tail_flag;
} ZvcEcGammaRecord;

_Static_assert(sizeof(ZvcEcGammaRecord) == 436, "EC Gamma record size");

#define ZVC_EC_GAMMA_SLOTS 4
#define ZVC_STYLE_STD_ACTIVE 8
#define ZVC_EC_GAMMA_GENERATION_MAX 0xffffffu
extern volatile ZvcEcGammaRecord zvc_ec_gamma_std[ZVC_EC_GAMMA_SLOTS];
extern volatile ZvcEcGammaRecord zvc_ec_gamma_g0s1[ZVC_EC_GAMMA_SLOTS];
extern volatile uint32_t zvc_ec_gamma_state;
extern volatile uint32_t zvc_ec_gamma_guards[ZVC_EC_GAMMA_SLOTS];

extern volatile uint32_t zvc_last_sampled[ZVC_HOOK_COUNT];
extern volatile uint32_t zvc_grid_was_selected;
int zvc_try_lock(volatile uint32_t *lock);
void zvc_unlock(volatile uint32_t *lock);
void zvc_read_snapshot(ZvcLiveSnapshot *snapshot);
int zvc_read_gamma_gate(uint32_t *out_generation, uint32_t *out_sel, uint32_t *out_mask);
int zvc_read_coord_snapshot(ZvcCoordSnapshot *out);
#if ZVC_HAS_CHROMA_READER
typedef struct {
    ZvcCoordSnapshot coord;
    int16_t coef24[24];
    volatile uint32_t applied;
    uint32_t strength10;
    int32_t saturation;
} ZvcChromaSnapshot;
int zvc_read_chroma_snapshot(ZvcChromaSnapshot *out);
_Static_assert(offsetof(ZvcChromaSnapshot, coef24) == 52, "assembly coefficient offset");
_Static_assert(offsetof(ZvcChromaSnapshot, applied) == 100, "assembly applied offset");
#endif
int zvc_read_grid_snapshot(ZvcGridSnapshot *out);

_Static_assert(sizeof(ZvcLookSlotPacket) == 2048, "slot packet size");
_Static_assert(offsetof(ZvcLookSlotPacket, coef) == 26, "slot coef offset");
_Static_assert(offsetof(ZvcLookSlotPacket, gamma96) == 44, "slot gamma offset");
_Static_assert(offsetof(ZvcLookSlotPacket, grid1620) == 428, "slot grid offset");
_Static_assert(sizeof(ZvcLookAdjust) == 6, "adjust layout");
