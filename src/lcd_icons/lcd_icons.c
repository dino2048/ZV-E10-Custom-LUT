/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "lcd_icons.h"
#include "rgba.inc"

enum { RESID_MAX = 0x03ffffff };

_Static_assert(sizeof(ZviImage) == 5136, "inline image record");
_Static_assert(sizeof(ZviRecordPtr) == 8, "borrowed record ABI");

static uint32_t word(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

int zvi_supported(const ZviFirmware *fw)
{
    const uint32_t resolver = 0x8b7c28, lookup = 0x85edb0;
    return fw && fw->ready == 1 && (fw->firmware == 202 || fw->firmware == 203) &&
        fw->view && fw->view_rx_bytes >= resolver + 12 &&
        fw->obj && fw->obj_rx_bytes >= lookup + 8 &&
        word(fw->view + resolver) == 0x41f0e92d &&
        word(fw->view + resolver + 4) == 0xf500b082 &&
        word(fw->view + resolver + 8) == 0xaf005682 &&
        word(fw->obj + lookup) == 0x3ffff1b2 &&
        word(fw->obj + lookup + 4) == 0xb082b5b0;
}

void zvi_decode_image(ZviImage *image, unsigned src_index, uint32_t resid)
{
    image->header[0] = (4u << 26) | resid;
    image->header[1] = 0x80000000u;
    image->header[2] = (ZVI_HEIGHT << 16) | ZVI_WIDTH;
    image->header[3] = sizeof(image->pixels);
    /* Identical scanlines share a stream of run lengths and palette indices. */
    uint16_t *pixel = image->pixels;
    for (unsigned y = 0; y < ZVI_HEIGHT; ++y) {
        const uint8_t *run = rgba_stream + rgba_rows[src_index * ZVI_HEIGHT + y];
        const uint16_t *end = pixel + ZVI_WIDTH;
        while (pixel < end) {
            unsigned code = *run++;
            unsigned count = 1;
            if (code >= 0xbf) {
                count = code - 0xbf + 2;
                code = *run++;
            }
            uint16_t rgba = rgba_palette[code];
            for (unsigned i = 0; i < count; ++i)
                *pixel++ = rgba;
        }
    }
}

int zvi_build(ZviBank *bank, uint32_t first, uint32_t max_width, uint32_t max_height)
{
    if (!bank || !first || first > RESID_MAX - (ZVI_RECORDS - 1) ||
        max_width < ZVI_WIDTH || max_height < ZVI_HEIGHT)
        return 0;

    for (unsigned level = 0; level < ZVI_RECORDS; ++level)
        zvi_decode_image(&bank->image[level], level, first + level);
    bank->first = first;
    return 1;
}

int zvi_scope(ZviScope *scope, const ZviBank *bank, const void *belt_base, const uint8_t *level_by_index)
{
    if (!scope || !bank || !bank->first || !belt_base || !level_by_index)
        return 0;
    unsigned seen = 0;
    for (unsigned i = 0; i < ZVI_LEVELS; ++i) {
        unsigned level = level_by_index[i];
        if (level >= ZVI_LEVELS || (seen & (1u << level)))
            return 0;
        seen |= 1u << level;
    }
    for (unsigned i = 0; i < ZVI_LEVELS; ++i)
        scope->level_by_index[i] = level_by_index[i];
    scope->belt_base = belt_base;
    scope->bank = bank;
    return 1;
}

uint32_t zvi_resolve(const ZviScope *scope, const void *belt_base, uint32_t index, uint32_t stock)
{
    if (!scope || !scope->bank || scope->belt_base != belt_base || index >= ZVI_LEVELS ||
        !stock || stock == UINT32_MAX)
        return stock;
    return scope->bank->first + scope->level_by_index[index];
}

int zvi_lookup(const ZviBank *bank, uint32_t resid, ZviRecordPtr *out)
{
    if (!bank || !bank->first || !out || resid - bank->first >= ZVI_RECORDS)
        return 0;
    out->record = &bank->image[resid - bank->first];
    out->aux = 0;
    return 1;
}
