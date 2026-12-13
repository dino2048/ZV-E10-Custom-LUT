/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "lcd_icons.h"
#include "lut_font.inc"

static int glyph_index(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'Z') return 10 + (c - 'A');
    if (c >= 'a' && c <= 'z') return 10 + (c - 'a');
    if (c == '+') return 36;
    if (c == '-') return 37;
    return -1;
}

static char to_upper(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
}

static int str_eq_ci(const char *a, const char *b)
{
    while (*a && *b) {
        if (to_upper(*a) != to_upper(*b)) return 0;
        ++a;
        ++b;
    }
    return *a == 0 && *b == 0;
}

static int starts_with_ci(const char *s, const char *prefix)
{
    while (*prefix) {
        if (to_upper(*s) != to_upper(*prefix)) return 0;
        ++s;
        ++prefix;
    }
    return 1;
}

/* Compact NUL-separated key/code pairs in .rodata: zero relocations, ~850 B. */
static const char EXACT_TABLE[] =
    /* Sony */
    "zv1m2-st\0ST\0" "zv1m2-pt\0PT\0" "zv1m2-nt\0NT\0"
    "zv1m2-vv\0VV\0" "zv1m2-vv2\0VV2\0" "zv1m2-fl\0FL\0"
    "sony-fl2\0FL2\0" "sony-fl3\0FL3\0" "zv1m2-in\0IN\0" "zv1m2-sh\0SH\0"
    /* Fuji (3-letter intuitive set) */
    "fuji-provia\0PRV\0" "fuji-velvia\0VLV\0" "fuji-astia\0AST\0"
    "fuji-cc\0CC\0" "fuji-nc\0NC\0" "fuji-nn\0NN\0"
    "fuji-reala\0RLA\0" "fuji-pnhi\0PNH\0" "fuji-pnstd\0PNS\0"
    "fuji-eterna\0ETR\0" "fuji-ebb\0EBB\0" "fuji-acros\0ACR\0"
    /* Kodak / CineStill */
    "kodak-portra-160\0P160\0" "kodak-portra-400\0P400\0" "kodak-portra-800\0P800\0"
    "kodak-gold-200\0G200\0" "kodak-ektar-100\0E100\0" "kodak-ultramax-400\0U400\0"
    "kodak-colorplus-200\0C200\0" "kodak-ektachrome-e100\0EKT\0" "kodak-2383\0" "2383\0"
    "kodak-trix-400\0TX4\0" "kodak-tmax-100\0TM1\0" "kodak-tmax-400\0TM4\0"
    "kodak-tmax-p3200\0" "3200\0" "kodak-double-x\0XX\0" "cinestill-800t\0" "800T\0"
    /* Leica */
    "leica-m9-standard\0M9\0" "leica-m9-embedded\0M9E\0"
    "leica-m10r-standard\0M10R\0" "leica-m8-standard\0M8\0"
    "leica-dlux7-standard\0STD\0" "leica-dlux7-natural\0NAT\0"
    "leica-dlux7-portrait\0PRT\0" "leica-dlux7-vivid\0VVD\0"
    "leica-dlux7-scenery\0SCN\0" "leica-dlux7-mono\0BW\0"
    "leica-dlux7-mono-hc\0HC\0" "leica-dlux7-mono-hc-plus\0HC+\0"
    /* Ricoh GR */
    "ricoh-gr-pos\0POS\0" "ricoh-gr-neg\0NEG\0"
    "ricoh-gr-standard\0STD\0" "ricoh-gr-vivid\0VVD\0"
    "ricoh-gr-mono\0BW\0" "ricoh-gr-soft-mono\0SBW\0"
    "\0";

static const char BRAND_PREFIXES[] =
    "zv1m2-\0sony-\0fuji-\0kodak-\0ricoh-gr-\0ricoh-\0"
    "leica-\0cinestill-\0agfa-\0ilford-\0nikon-\0canon-\0\0";

void zvi_make_lut_code(const char *look_id, char out[5])
{
    out[0] = 'L'; out[1] = 'U'; out[2] = 'T'; out[3] = 0; out[4] = 0;
    if (!look_id || !look_id[0])
        return;

    /* 1. Exact table match */
    for (const char *p = EXACT_TABLE; *p; ) {
        const char *key = p;
        while (*p) ++p;
        ++p;
        const char *val = p;
        while (*p) ++p;
        ++p;
        if (str_eq_ci(look_id, key)) {
            unsigned j = 0;
            while (j < 4 && val[j]) { out[j] = val[j]; ++j; }
            out[j] = 0;
            return;
        }
    }

    /* 2. Strip known brand prefix */
    const char *s = look_id;
    for (const char *p = BRAND_PREFIXES; *p; ) {
        const char *pref = p;
        unsigned len = 0;
        while (*p) { ++p; ++len; }
        ++p;
        if (starts_with_ci(s, pref)) {
            s += len;
            break;
        }
    }

    /* 3. Extract up to 4 valid uppercase alphanumeric/'+' chars */
    char buf[5] = {0, 0, 0, 0, 0};
    unsigned n = 0;
    for (const char *p = s; *p && n < 4; ++p) {
        char c = to_upper(*p);
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '+')
            buf[n++] = c;
    }

    /* 4. Fallback to "LUT" if fewer than 2 valid chars */
    if (n >= 2) {
        for (unsigned i = 0; i < 5; ++i)
            out[i] = buf[i];
    }
}

static void stamp_text(ZviImage *img, const char *code, int focused)
{
    unsigned len = 0;
    int gis[4];
    int total_w = 0;
    while (len < 4 && code[len]) {
        int gi = glyph_index(code[len]);
        if (gi < 0) gi = 0;
        gis[len] = gi;
        total_w += (int)lut_font_w[gi];
        ++len;
    }
    if (!len) return;

    /* Slight negative tracking for 4-char labels so wide codes like M10R stay inside the frame. */
    int gap = (len <= 3u) ? 0 : -1;
    if (len == 4 && total_w > 53)
        gap = -2;
    total_w += gap * (int)(len - 1u);
    int cursor = 31 - total_w / 2;
    const int origin_y = 12;
    const uint16_t *pal = focused ? lut_pal_focused : lut_pal_normal;

    for (unsigned ci = 0; ci < len; ++ci) {
        int gi = gis[ci];
        unsigned w = lut_font_w[gi];
        const uint8_t *rle = lut_font_rle + lut_font_off[gi];
        unsigned gx = 0, gy = 0;
        while (gy < LUT_FONT_H) {
            uint8_t b = *rle++;
            unsigned run = ((b >> 4) & 0x0Fu) + 1u;
            unsigned lvl = b & 0x0Fu;
            uint16_t color = lvl ? pal[lvl] : 0;
            for (unsigned k = 0; k < run && gy < LUT_FONT_H; ++k) {
                if (lvl) {
                    int x = cursor + (int)gx;
                    int y = origin_y + (int)gy;
                    if (x >= 6 && x < 56 && y >= 9 && y < 32) {
                        uint16_t cur = img->pixels[y * ZVI_WIDTH + x];
                        if ((color & 15u) >= (cur & 15u))
                            img->pixels[y * ZVI_WIDTH + x] = color;
                    }
                }
                if (++gx == w) {
                    gx = 0;
                    ++gy;
                }
            }
        }
        cursor += (int)w + gap;
    }
}

int zvi_build_lut_bank(ZviLutBank *bank, uint32_t first, const ZviLutPack *pack)
{
    if (!bank || !first || !pack || !pack->look_ids ||
        pack->num_slots < 2u || pack->num_slots > ZVI_LUT_MAX_SLOTS + 1u)
        return 0;
    unsigned count = pack->num_slots - 1u;
    for (unsigned i = 0; i < count; ++i) {
        char id[sizeof(pack->look_ids[0]) + 1];
        for (unsigned j = 0; j < sizeof(pack->look_ids[0]); ++j)
            id[j] = pack->look_ids[i + 1u][j];
        id[sizeof(id) - 1] = 0;
        char code[5];
        zvi_make_lut_code(id, code);
        zvi_decode_image(&bank->image[i], ZVI_BLANK_NORMAL, first + i);
        stamp_text(&bank->image[i], code, 0);
        zvi_decode_image(&bank->image[ZVI_LUT_MAX_SLOTS + i], ZVI_BLANK_FOCUSED,
                         first + ZVI_LUT_MAX_SLOTS + i);
        stamp_text(&bank->image[ZVI_LUT_MAX_SLOTS + i], code, 1);
    }
    bank->first = first;
    bank->count = count;
    return 1;
}

void zvi_build_off_badges(ZviImage out[2], uint32_t first)
{
    zvi_decode_image(&out[0], ZVI_BLANK_NORMAL, first);
    stamp_text(&out[0], "OFF", 0);
    zvi_decode_image(&out[1], ZVI_BLANK_FOCUSED, first + 1u);
    stamp_text(&out[1], "OFF", 1);
}

int zvi_lut_lookup(const ZviLutBank *bank, uint32_t resid, ZviRecordPtr *out)
{
    if (!bank || !bank->first || !out)
        return 0;
    unsigned idx = resid - bank->first;
    if (idx >= ZVI_LUT_RECORDS)
        return 0;
    unsigned slot = (idx >= ZVI_LUT_MAX_SLOTS) ? (idx - ZVI_LUT_MAX_SLOTS) : idx;
    if (slot >= bank->count)
        return 0;
    out->record = &bank->image[idx];
    out->aux = 0;
    return 1;
}
