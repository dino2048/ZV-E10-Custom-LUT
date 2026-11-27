#pragma once

#include "zvc_guard.h"
#include "../lut_view/lv_state.h"

#define ZVC_LOOK_PATH "/setting/zvc/zve10_looks.bin"
#define BUNDLE_HEADER 20u
#define BUNDLE_ENTRY 2156u
#define BUNDLE_MAX (BUNDLE_HEADER + ZVC_VISIBLE_LOOKS * BUNDLE_ENTRY + 4u)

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
    pkt->grid_enabled = zvc_le32(e + 100);
    pkt->pad0 = 0;
    zvc_copy(pkt->matrix, e + 112, sizeof(pkt->matrix));
    zvc_copy(pkt->coef, e + 132, sizeof(pkt->coef));
    zvc_copy(pkt->gamma96, e + 148, sizeof(pkt->gamma96));
    zvc_copy(pkt->grid1620, e + 532, sizeof(pkt->grid1620));
}

static inline int zvc_parse_bundle(const uint8_t *bytes, int size, LvState *view, u32 *digest)
{
    if (size < (int)(BUNDLE_HEADER + 4u) || size > (int)BUNDLE_MAX ||
        !zvc_bytes_equal(bytes, "ZVLOOK01", 8))
        return -22;
    u32 count = zvc_le32(bytes + 12);
    if (zvc_le32(bytes + 8) != 1 || !count || count > ZVC_VISIBLE_LOOKS ||
        zvc_le32(bytes + 16) != BUNDLE_ENTRY || (u32)size != BUNDLE_HEADER + count * BUNDLE_ENTRY + 4)
        return -22;
    *digest = zvc_le32(bytes + size - 4);
    if (zvc_crc32(bytes, (u32)size - 4) != *digest)
        return -22;

    view->magic = LUT_MAGIC;
    view->num_slots = count + 1;
    view->adjust[0].strength10 = 10;
    for (u32 i = 1; i <= count; i++) {
        const uint8_t *e = bytes + BUNDLE_HEADER + (i - 1) * BUNDLE_ENTRY;
        if (zvc_crc32(e, BUNDLE_ENTRY - 4) != zvc_le32(e + BUNDLE_ENTRY - 4) ||
            zvc_entry_text(e, 32, 0) || zvc_entry_text(e + 32, 64, view->look_names[i]) ||
            !zvc_le32(e + 96) || zvc_le32(e + 100) > 1 || e[110] || e[111] || e[130] || e[131])
            return -22;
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
        for (u32 j = 0; j < 8; j++)
            if (pkt.coef[j] < (j < 4 ? -256 : 0) || pkt.coef[j] > 255)
                return -22;
        for (u32 j = 0; j < 96; j++)
            if (pkt.gamma96[j] > 1023 || (j && pkt.gamma96[j] < pkt.gamma96[j - 1]))
                return -22;
        for (u32 j = 0; j < 405; j++)
            if (pkt.grid1620[j] & ~0x007f7f7fu || (!pkt.grid_enabled && pkt.grid1620[j]))
                return -22;
    }
    return 0;
}
