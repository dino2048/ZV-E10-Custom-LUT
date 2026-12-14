/* Freestanding CRC32 & atomic BootGuard / Config structs for ZV-E10 zvc_boot.
 * Follows Gen-4 A7R V r5_filter_store.c atomic-write & CRC32 pattern.
 * Zero glibc dependencies; usable in freestanding ARM and host C tests.
 */
#pragma once

#include "../fl4_kmod/dyn_look.h"

#define ZVC_GUARD_MAGIC_0 0x4743565Au /* "ZVCG" */
#define ZVC_GUARD_MAGIC_1 0x31304452u /* "RD01" */
#define ZVC_GUARD_MAX_PENDING 2u      /* Trip fuse after 2 unfinished boots */

#define ZVC_CFG_MAGIC   0x4343565Au   /* "ZVCC" */
#define ZVC_CFG_VERSION 5u
#define ZVC_CFG_V4_CRC_OFFSET 724u
#define ZVC_CFG_NATIVE_SHARPNESS 1u
#define ZVC_CFG_LUT_SHORTCUT 2u
#define ZVC_SHARPNESS_NATIVE 127
#define ZVC_SHARPNESS_MIN (-5)
#define ZVC_SHARPNESS_MAX 5
#define ZVC_DYNAMIC_VALUE_RESID 0x0204E95Bu
#define ZVC_SD_VALUE_RESID 0x0204E959u /* custom tab resource, reused as an SD value marker */
#define ZVC_SHORTCUT_VALUE_RESID 0x7F5A0001u /* private renderer marker */
#define ZVC_MANAGE_VALUE_RESID 0x7F5A0002u
#define ZVC_SWITCH_OFF_RESID 0x0204E071u
#define ZVC_SWITCH_ON_RESID  0x0204E070u
#define ZVC_DA_ROW_SELECTED 0x70u
#define ZVC_DA_SELECTED 0x260u
#define ZVC_DA_OPTION_STATE 0xA4u
#define ZVC_DA_OPTION_STRIDE 0x28u

typedef struct {
    uint32_t magic0;
    uint32_t magic1;
    uint32_t version;
    uint32_t pending_cnt;
    uint32_t disabled;
    uint32_t last_stage;
    uint32_t crc32;
} ZvcBootGuard;


typedef struct {
    char id[ZVC_LOOK_ID_BYTES];
    ZvcLookAdjust adjust;
} ZvcConfigLook;

typedef struct {
    uint32_t magic, version;
    char selected_id[ZVC_LOOK_ID_BYTES];
    ZvcConfigLook looks[ZVC_VISIBLE_LOOKS];
    int8_t sharpness[ZVC_VISIBLE_LOOKS]; /* indexed by the preceding ID records */
    uint8_t flags; /* native-sharpness validity and the LUT shortcut */
    int8_t native_sharpness;
    uint32_t crc32;
} ZvcConfigState;

static inline int zvc_id_equal(const char *a, const char *b)
{
    for (unsigned int i = 0; i < ZVC_LOOK_ID_BYTES; i++) {
        if (a[i] != b[i])
            return 0;
        if (!a[i])
            return 1;
    }
    return 0;
}

_Static_assert(sizeof(ZvcBootGuard) == 28, "boot guard ABI");
_Static_assert(sizeof(ZvcConfigLook) == 38, "configuration entry ABI");
_Static_assert(offsetof(ZvcConfigState, sharpness) == ZVC_CFG_V4_CRC_OFFSET, "v4 prefix ABI");
_Static_assert(offsetof(ZvcConfigState, flags) == 742, "configuration flags offset");
_Static_assert(offsetof(ZvcConfigState, crc32) == 744, "configuration CRC offset");
_Static_assert(sizeof(ZvcConfigState) == 748, "configuration ABI");

#ifdef ZVC_SHARED_CRC
uint32_t zvc_crc32_extend(uint32_t crc, const void *data, uint32_t len);
#endif
#if !defined(ZVC_SHARED_CRC) || defined(ZVC_DEFINE_CRC)
#ifndef ZVC_SHARED_CRC
static inline
#endif
uint32_t zvc_crc32_extend(uint32_t crc, const void *data, uint32_t len) {
    const uint8_t *p = (const uint8_t *)data;
    uint32_t c = ~crc;
    /* Reflected IEEE CRC32, four polynomial steps per lookup. */
    static const uint32_t nibble[16] = {
        0x00000000u, 0x1db71064u, 0x3b6e20c8u, 0x26d930acu,
        0x76dc4190u, 0x6b6b51f4u, 0x4db26158u, 0x5005713cu,
        0xedb88320u, 0xf00f9344u, 0xd6d6a3e8u, 0xcb61b38cu,
        0x9b64c2b0u, 0x86d3d2d4u, 0xa00ae278u, 0xbdbdf21cu
    };
    for (uint32_t i = 0; i < len; i++) {
        c ^= p[i];
        c = (c >> 4) ^ nibble[c & 15u];
        c = (c >> 4) ^ nibble[c & 15u];
    }
    return ~c;
}
#endif

static inline uint32_t zvc_crc32(const void *data, uint32_t len) {
    return zvc_crc32_extend(0, data, len);
}

static inline void zvc_guard_init(ZvcBootGuard *g) {
    g->magic0 = ZVC_GUARD_MAGIC_0;
    g->magic1 = ZVC_GUARD_MAGIC_1;
    g->version = 1u;
    g->pending_cnt = 0u;
    g->disabled = 0u;
    g->last_stage = 0u;
    g->crc32 = zvc_crc32(g, (uint32_t)(sizeof(*g) - sizeof(uint32_t)));
}

static inline void zvc_guard_seal(ZvcBootGuard *g) {
    g->magic0 = ZVC_GUARD_MAGIC_0;
    g->magic1 = ZVC_GUARD_MAGIC_1;
    g->version = 1u;
    g->crc32 = zvc_crc32(g, (uint32_t)(sizeof(*g) - sizeof(uint32_t)));
}

static inline int zvc_guard_valid(const ZvcBootGuard *g) {
    if (g->magic0 != ZVC_GUARD_MAGIC_0 || g->magic1 != ZVC_GUARD_MAGIC_1 || g->version != 1u) {
        return 0;
    }
    uint32_t expect = zvc_crc32(g, (uint32_t)(sizeof(*g) - sizeof(uint32_t)));
    return g->crc32 == expect;
}

static inline int zvc_guard_should_skip(const ZvcBootGuard *g) {
    if (!zvc_guard_valid(g)) return 0; /* corrupted/missing guard resets cleanly */
    if (g->disabled != 0u) return 1;
    if (g->pending_cnt >= ZVC_GUARD_MAX_PENDING) return 1;
    return 0;
}

static inline void zvc_cfg_seal(ZvcConfigState *c) {
    c->magic = ZVC_CFG_MAGIC;
    c->version = ZVC_CFG_VERSION;
    c->crc32 = zvc_crc32(c, (uint32_t)(sizeof(*c) - sizeof(uint32_t)));
}

static inline int zvc_sharpness_valid(int value)
{
    return value >= ZVC_SHARPNESS_MIN && value <= ZVC_SHARPNESS_MAX;
}

static inline int zvc_cfg_valid(const ZvcConfigState *c) {
    if (c->magic != ZVC_CFG_MAGIC || c->version != ZVC_CFG_VERSION) return 0;
    uint32_t expect = zvc_crc32(c, (uint32_t)(sizeof(*c) - sizeof(uint32_t)));
    return c->crc32 == expect;
}
