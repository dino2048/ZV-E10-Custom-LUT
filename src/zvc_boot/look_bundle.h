#pragma once

#include "zvc_guard.h"
#include "../lut_view/lv_state.h"

#define ZVC_LOOK_PATH "/setting/zvc/zve10_looks.bin"
#define BUNDLE_HEADER 20u
#define BUNDLE_ENTRY 2156u
#define BUNDLE_ENTRY_V2 2204u
#define ZVC_BUNDLE_NEEDS_24 (-93)
#define BUNDLE_MAX (BUNDLE_HEADER + ZVC_VISIBLE_LOOKS * BUNDLE_ENTRY_V2 + 4u)

static inline void zvc_copy(void *dst, const void *src, u32 n)
{
    uint8_t *d = dst;
    const uint8_t *s = src;
    for (u32 i = 0; i < n; i++)
        d[i] = s[i];
}

static inline int zvc_bytes_equal(const void *a, const void *b, u32 n)
{
    const uint8_t *x = a, *y = b;
    for (u32 i = 0; i < n; i++)
        if (x[i] != y[i])
            return 0;
    return 1;
}

static inline u32 zvc_le32(const uint8_t *p)
{
    return (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24;
}

static inline int zvc_entry_text(const uint8_t *src, u32 size, char *short_name)
{
    u32 i = 0, used = 0;
    while (i < size && src[i]) {
        uint8_t first = src[i];
        u32 n = first >= 0x20 && first < 0x7f ? 1 :
                first >= 0xc2 && first <= 0xdf ? 2 :
                first >= 0xe0 && first <= 0xef ? 3 :
                first >= 0xf0 && first <= 0xf4 ? 4 : 0;
        if (!n || i + n >= size)
            return -22;
        for (u32 j = 1; j < n; j++)
            if ((src[i + j] & 0xc0u) != 0x80u)
                return -22;
        if ((first == 0xe0 && src[i + 1] < 0xa0) ||
            (first == 0xed && src[i + 1] >= 0xa0) ||
            (first == 0xf0 && src[i + 1] < 0x90) ||
            (first == 0xf4 && src[i + 1] >= 0x90))
            return -22;
        if (short_name && i + n <= 31) {
            zvc_copy(short_name + i, src + i, n);
            used = i + n;
        }
        i += n;
    }
    if (!i || i == size)
        return -22;
    if (short_name)
        short_name[used] = 0;
    for (; i < size; i++)
        if (src[i])
            return -22;
    return 0;
}

static inline void zvc_decode_entry(const uint8_t *e, u32 slot, ZvcLookSlotPacket *pkt)
{
    pkt->slot_idx = slot;
    pkt->grid_enabled = zvc_le32(e + 100) & 1u;
    pkt->pad0 = 0;
    zvc_copy(pkt->matrix, e + 112, sizeof(pkt->matrix));
    for (u32 i = 0; i < 8; i++)
        pkt->coef[i] = 0;
    zvc_copy(pkt->gamma96, e + 148, sizeof(pkt->gamma96));
    zvc_copy(pkt->grid1620, e + 532, sizeof(pkt->grid1620));
}

static inline u32 zvc_bundle_packet(const uint8_t *bytes, u32 slot, ZvcLookSlotPacket24 *pkt)
{
    u32 stride = zvc_le32(bytes + 16);
    const uint8_t *e = bytes + BUNDLE_HEADER + slot * stride;
    zvc_decode_entry(e, slot, &pkt->fixed);
    zvc_copy(pkt->coef24, e + BUNDLE_ENTRY - 4, sizeof(pkt->coef24));
    return sizeof(*pkt);
}

static inline u32 zvc_bundle_stride(const uint8_t *header, u32 size)
{
    if (size < BUNDLE_HEADER + 4u || size > BUNDLE_MAX ||
        !zvc_bytes_equal(header, "ZVLOOK01", 8))
        return 0;
    u32 version = zvc_le32(header + 8);
    u32 count = zvc_le32(header + 12);
    u32 stride = zvc_le32(header + 16);
    if (!count || count > ZVC_VISIBLE_LOOKS ||
        !((version == 1 && stride == BUNDLE_ENTRY) ||
          (version == 2 && stride == BUNDLE_ENTRY_V2)) ||
        size != BUNDLE_HEADER + count * stride + 4u)
        return 0;
    return stride;
}

/* Call after validation. CRC-sealed entries have a fixed CRC residue, so
 * omit the per-entry checksums and outer checksum from the fingerprint. */
static inline u32 zvc_bundle_fingerprint(const uint8_t *bytes)
{
    u32 stride = zvc_le32(bytes + 16);
    u32 count = zvc_le32(bytes + 12);
    u32 crc = zvc_crc32(bytes, BUNDLE_HEADER);
    bytes += BUNDLE_HEADER;
    for (u32 i = 0; i < count; i++, bytes += stride)
        crc = zvc_crc32_extend(crc, bytes, stride - 4);
    return crc;
}

/* CRC(A || B) = shift(CRC(A), len(B)) XOR CRC(B). The reflected
 * multiplier is 0x80000000 advanced by 2200 * 8 zero bits with the
 * IEEE polynomial. Only V2 entries reach this point. */
static inline u32 append_recipe_crc(u32 prefix, u32 recipe)
{
    _Static_assert(BUNDLE_ENTRY_V2 - 4 == 2200, "update CRC shift factor");
    for (u32 factor = 0x44bb323cu; factor; factor <<= 1) {
        if (factor & 0x80000000u)
            recipe ^= prefix;
        prefix = (prefix >> 1) ^ ((0u - (prefix & 1u)) & 0xedb88320u);
    }
    return recipe;
}

#ifdef ZVC_BOOT_STORAGE
extern u32 zvc_prior_bundle_digest;
extern int zvc_prior_bundle_valid;
#endif

/* Verify outer and per-entry CRCs of an on-disk bundle (v1 or v2) and
 * output its collision-free content fingerprint for catalog matching. */
static inline int zvc_bundle_digest(const uint8_t *bytes, int size, u32 *digest)
{
    if (size < (int)(BUNDLE_HEADER + 4u))
        return -22;
    u32 stride = zvc_bundle_stride(bytes, (u32)size);
    if (!stride || zvc_crc32(bytes, (u32)size - 4) != zvc_le32(bytes + size - 4))
        return -22;
    if (stride == BUNDLE_ENTRY) {
        *digest = zvc_bundle_fingerprint(bytes);
        return 0;
    }
    u32 count = zvc_le32(bytes + 12);
    u32 fp = zvc_crc32(bytes, BUNDLE_HEADER);
    for (u32 i = 0; i < count; i++) {
        const uint8_t *e = bytes + BUNDLE_HEADER + i * stride;
        u32 look_crc = zvc_crc32(e, stride - 4);
        if (look_crc != zvc_le32(e + stride - 4))
            return -22;
        fp = append_recipe_crc(fp, look_crc);
    }
    *digest = fp;
    return 0;
}

static inline int zvc_parse_bundle(const uint8_t *bytes, int size, LvState *view, u32 *digest)
{
    if (size < (int)(BUNDLE_HEADER + 4u))
        return -22;
    u32 stride = zvc_bundle_stride(bytes, (u32)size);
    if (!stride)
        return -22;
    u32 count = zvc_le32(bytes + 12);
    u32 outer_crc = zvc_le32(bytes + size - 4);
    if (zvc_crc32(bytes, (u32)size - 4) != outer_crc)
        return -22;
    if (stride == BUNDLE_ENTRY) {
        *digest = zvc_bundle_fingerprint(bytes);
        return ZVC_BUNDLE_NEEDS_24;
    }

    u32 fp = zvc_crc32(bytes, BUNDLE_HEADER);
    view->magic = LUT_MAGIC;
    view->num_slots = count + 1;
    view->adjust[0].strength10 = 10;
    for (u32 i = 1; i <= count; i++) {
        const uint8_t *e = bytes + BUNDLE_HEADER + (i - 1) * stride;
        u32 flags = zvc_le32(e + 100);
        u32 look_crc = zvc_crc32(e, stride - 4);
        if (look_crc != zvc_le32(e + stride - 4) ||
            zvc_entry_text(e, 32, 0) || zvc_entry_text(e + 32, 64, view->look_names[i]) ||
            !zvc_le32(e + 96) || flags > 3u || e[110] || e[111] || e[130] || e[131])
            return -22;
        if (!(flags & 2u)) {
            fp = append_recipe_crc(fp, look_crc);
            for (u32 k = i + 1; k <= count; k++) {
                const uint8_t *rem = bytes + BUNDLE_HEADER + (k - 1) * stride;
                u32 rem_crc = zvc_crc32(rem, stride - 4);
                if (rem_crc != zvc_le32(rem + stride - 4))
                    return -22;
                fp = append_recipe_crc(fp, rem_crc);
            }
            *digest = fp;
            return ZVC_BUNDLE_NEEDS_24;
        }
        view->look_crc[i] = look_crc;
        fp = append_recipe_crc(fp, look_crc);
        zvc_copy(view->look_ids[i], e, ZVC_LOOK_ID_BYTES);
        for (u32 j = 1; j < i; j++)
            if (zvc_id_equal(view->look_ids[j], view->look_ids[i]))
                return -22;
        ZvcLookAdjust a = {(int8_t)e[104], (int8_t)e[107], (int8_t)e[105],
                           (int8_t)e[106], e[108], e[109]};
        if (!zvc_adjust_valid(a))
            return -22;
        view->adjust[i] = a;
        ZvcLookSlotPacket pkt;
        zvc_decode_entry(e, i - 1, &pkt);
        for (u32 j = 0; j < 9; j++)
            if (pkt.matrix[j] < -4096 || pkt.matrix[j] > 4096)
                return -22;
        for (u32 j = 0; j < 8; j++) {
            const uint8_t *raw = e + BUNDLE_ENTRY - 4;
            int base = (int16_t)(raw[2 * j] | raw[2 * j + 1] << 8);
            int low = j < 4 ? -32640 : -32768;
            int high = j < 4 ? 32640 : 32512;
            for (u32 group = 0; group < 3; group++) {
                u32 at = 16 * group + 2 * j;
                int v = base + (group ? (int16_t)(raw[at] | raw[at + 1] << 8) : 0);
                if (v < low || v > high)
                    return -22;
            }
        }
        for (u32 j = 0; j < 96; j++)
            if (pkt.gamma96[j] > 1023 || (j && pkt.gamma96[j] < pkt.gamma96[j - 1]))
                return -22;
        for (u32 j = 0; j < 405; j++)
            if (pkt.grid1620[j] & ~0x007f7f7fu || (!pkt.grid_enabled && pkt.grid1620[j]))
                return -22;
    }
    view->pack_fingerprint = fp;
    *digest = fp;
    return 0;
}
