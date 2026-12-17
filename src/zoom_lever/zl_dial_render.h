/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Zero-LVGL pure-C RGBA4444 soft rasterizer for the virtual mode dial. */
#pragma once

#include "zl_dial.h"
#include "zl_dial_layout.h"

#define ZVL_SCREEN_W 640
#define ZVL_SCREEN_H 480

/* Tight bounding box around the 132 px radius dial + 12 o'clock pointer on 640x480:
 * center = (320, 240), radius = 132 -> x in [184..455] (272 px), y in [88..375] (288 px). */
#define ZVL_TILE_X   184
#define ZVL_TILE_Y   88
#define ZVL_TILE_W   272
#define ZVL_TILE_H   288

/* Each bit covers a 16x16 block. Keep old and new bounds until blit succeeds. */
typedef struct {
    uint16_t *base;
    uint32_t previous[ZVL_TILE_H / 16];
    uint32_t dirty[ZVL_TILE_H / 16];
} ZvlDialCache;

void zvl_dial_prepare(ZvlDialCache *cache, uint16_t *tile);
bool zvl_dial_render_cached(const ZvlDial *dial, const ZvlDialLayout *layout,
                            uint16_t *tile, ZvlDialCache *cache);

/* Render the current dial frame into a 272x288 RGBA4444 tile buffer
 * (origin at screen (ZVL_TILE_X, ZVL_TILE_Y)).
 * Pixel format: (R4 << 12) | (G4 << 8) | (B4 << 4) | A4 (matches Sony fmt=7).
 * Returns false if dial is hidden (buffer is not touched). */
bool zvl_dial_render_tile(const ZvlDial *dial, const ZvlDialLayout *layout,
                          uint16_t *tile_rgba4444);
