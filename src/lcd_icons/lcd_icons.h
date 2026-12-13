/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <stdint.h>

enum { ZVI_WIDTH = 64, ZVI_HEIGHT = 40,
       ZVI_LEVELS = 6, ZVI_RECORDS = 2 * ZVI_LEVELS,
       ZVI_LUT_MAX_SLOTS = 18, ZVI_LUT_RECORDS = 2 * ZVI_LUT_MAX_SLOTS,
       ZVI_BLANK_NORMAL = ZVI_RECORDS, ZVI_BLANK_FOCUSED = ZVI_RECORDS + 1 };

typedef struct {
    uint32_t header[4];
    uint16_t pixels[ZVI_WIDTH * ZVI_HEIGHT];
} ZviImage;

typedef struct {
    uint32_t first;
    ZviImage image[ZVI_RECORDS];
} ZviBank;

typedef struct {
    uint32_t first;
    uint32_t count; /* active LUT slots (0..ZVI_LUT_MAX_SLOTS) */
    ZviImage image[ZVI_LUT_RECORDS];
} ZviLutBank;

typedef struct {
    uint32_t fingerprint;
    uint32_t num_slots; /* total slots including slot 0 (Off) */
    const char (*look_ids)[32];
} ZviLutPack;

typedef struct {
    const ZviImage *record;
    uint32_t aux;
} ZviRecordPtr;

typedef struct {
    const ZviBank *bank;
    const void *belt_base;
    uint8_t level_by_index[ZVI_LEVELS];
} ZviScope;

typedef struct {
    uint32_t firmware, ready;
    const uint8_t *view;
    uint32_t view_rx_bytes;
    const uint8_t *obj;
    uint32_t obj_rx_bytes;
} ZviFirmware;

int zvi_supported(const ZviFirmware *fw);
/* first must be a host-reserved, collision-checked resource ID. Build once
 * before publishing the immutable bank. Do not reuse borrowed storage. */
int zvi_build(ZviBank *bank, uint32_t first, uint32_t max_width, uint32_t max_height);
int zvi_scope(ZviScope *scope, const ZviBank *bank, const void *belt_base, const uint8_t *level_by_index);
uint32_t zvi_resolve(const ZviScope *scope, const void *belt_base, uint32_t index, uint32_t stock);
int zvi_lookup(const ZviBank *bank, uint32_t resid, ZviRecordPtr *out);
void zvi_decode_image(ZviImage *image, unsigned src_index, uint32_t resid);
void zvi_make_lut_code(const char *look_id, char out[5]);
int zvi_build_lut_bank(ZviLutBank *bank, uint32_t first, const ZviLutPack *pack);
void zvi_build_off_badges(ZviImage out[2], uint32_t first);
int zvi_lut_lookup(const ZviLutBank *bank, uint32_t resid, ZviRecordPtr *out);

/* The boot transaction publishes stock trampolines before setting ready.
 * The UI thread publishes context last, after populating the callbacks. */
#define ZVI_BRIDGE_READY 0x3249565au
#define ZVI_RUNTIME_MAGIC 0x4349565au /* ZVIC */
#define ZVI_RUNTIME_ABI 4u
#define ZVI_RUNTIME_FILE_LIMIT 32768u
#define ZVI_CAVE_OFFSET 0x1000u
typedef struct {
    uint32_t context, resolver, lookup, size;
    uint32_t orig_resolver, orig_lookup, ready;
} ZviBridge;
