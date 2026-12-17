/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Zero-LVGL pure-C RGBA4444 soft rasterizer for the virtual mode dial.
 *
 * Visual design follows Sony ZV-E10 stock HUD conventions and
 * nolan2628/ZVE10-Plugin (src/zvp_mode_dial_view.c, GPLv3):
 *  - 60% translucent black disc (r=132), 3 px light-grey inward rim, 1 px dark outer halo
 *  - Fixed 12 o'clock triangular pointer above rim
 *  - 8 upright detents around the ring (P, A, S, M, 1, 2, 3, AUTO)
 *  - Reverse selection tag on candidate detent; active dot on camera's real detent
 *  - Center hub (r=49, 80% black, 2 px dark-grey rim) with candidate + status caption
 *  - Sony orange (0xDD5500) warning state on NOT SET rejection
 */
#include "zl_dial_render.h"
#include "zl_dial_font.h"

/* RGB888 palette matching Sony HUD color_cmn.uxc */
#define COL_INK_R       0xDDu
#define COL_INK_G       0xDDu
#define COL_INK_B       0xDDu

#define COL_SOFT_R      0xBBu
#define COL_SOFT_G      0xBBu
#define COL_SOFT_B      0xBBu

#define COL_DIM_R       0x55u
#define COL_DIM_G       0x55u
#define COL_DIM_B       0x55u

#define COL_WARN_R      0xDDu
#define COL_WARN_G      0x55u
#define COL_WARN_B      0x00u

#define FACE_ALPHA      0x99u /* 60% black */
#define HUB_ALPHA       0xCCu /* 80% black */
#define EDGE_ALPHA      0x80u /* 50% dark edge */

#define RIM_WIDTH       3
#define HUB_RADIUS      49
#define HUB_BORDER      2

static inline uint16_t pack_rgba4444(uint32_t r8, uint32_t g8, uint32_t b8, uint32_t a8)
{
    uint32_t r4 = (r8 + 8u) >> 4;
    uint32_t g4 = (g8 + 8u) >> 4;
    uint32_t b4 = (b8 + 8u) >> 4;
    uint32_t a4 = (a8 + 8u) >> 4;
    if (r4 > 15u) r4 = 15u;
    if (g4 > 15u) g4 = 15u;
    if (b4 > 15u) b4 = 15u;
    if (a4 > 15u) a4 = 15u;
    return (uint16_t)((r4 << 12) | (g4 << 8) | (b4 << 4) | a4);
}

/* Porter-Duff SRC_OVER blend into straight RGBA4444 tile pixel. */
static inline void blend_px(uint16_t *dst_px, uint32_t sr, uint32_t sg, uint32_t sb, uint32_t sa)
{
    if (sa == 0u) return;
    if (sa >= 250u) {
        *dst_px = pack_rgba4444(sr, sg, sb, 255u);
        return;
    }
    uint16_t d = *dst_px;
    uint32_t da = (uint32_t)(d & 0xFu) * 17u;
    if (da == 0u) {
        *dst_px = pack_rgba4444(sr, sg, sb, sa);
        return;
    }
    uint32_t dr = (uint32_t)((d >> 12) & 0xFu) * 17u;
    uint32_t dg = (uint32_t)((d >> 8) & 0xFu) * 17u;
    uint32_t db = (uint32_t)((d >> 4) & 0xFu) * 17u;

    uint32_t inv_sa = 255u - sa;
    uint32_t out_a = sa + (da * inv_sa + 127u) / 255u;
    if (out_a == 0u) {
        *dst_px = 0u;
        return;
    }
    uint32_t da_w = (da * inv_sa + 127u) / 255u;
    uint32_t out_r = (sr * sa + dr * da_w + (out_a >> 1)) / out_a;
    uint32_t out_g = (sg * sa + dg * da_w + (out_a >> 1)) / out_a;
    uint32_t out_b = (sb * sa + db * da_w + (out_a >> 1)) / out_a;
    *dst_px = pack_rgba4444(out_r, out_g, out_b, out_a);
}

static inline void plot_screen(uint16_t *tile, int32_t sx, int32_t sy,
                               uint32_t r, uint32_t g, uint32_t b, uint32_t a)
{
    int32_t tx = sx - ZVL_TILE_X;
    int32_t ty = sy - ZVL_TILE_Y;
    if ((uint32_t)tx >= ZVL_TILE_W || (uint32_t)ty >= ZVL_TILE_H) return;
    blend_px(&tile[ty * ZVL_TILE_W + tx], r, g, b, a);
}

/* Integer square root (fast, exact, no libm). */
static uint32_t isqrt32(uint32_t x)
{
    uint32_t r = 0u;
    uint32_t bit = 1u << 30;
    while (bit > x) bit >>= 2;
    while (bit != 0u) {
        if (x >= r + bit) {
            x -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    return r;
}

/* Draw the main disc (r=132) + 3 px light-grey inward rim + 1 px dark outer edge,
 * and the center hub (r=49) + 2 px dim rim, using 4-bit fixed-point distance AA. */
static void draw_disc_and_hub(uint16_t *tile, int32_t cx, int32_t cy, int32_t r)
{
    const int32_t r_outer = r + 1;
    const int32_t r_inner_rim = r - RIM_WIDTH;
    const int32_t hub_r = HUB_RADIUS;
    const int32_t hub_inner = hub_r - HUB_BORDER;

    /* Fixed-point radius scaled by 16 for smooth 1-pixel edge anti-aliasing. */
    const int32_t r_outer_16 = r_outer * 16;
    const int32_t r_16       = r * 16;
    const int32_t r_rim_16   = r_inner_rim * 16;
    const int32_t hub_16     = hub_r * 16;
    const int32_t hub_in_16  = hub_inner * 16;

    const uint16_t face_px = pack_rgba4444(0u, 0u, 0u, FACE_ALPHA);
    const uint16_t rim_px  = pack_rgba4444(COL_INK_R, COL_INK_G, COL_INK_B, 255u);
    const uint16_t hub_px  = pack_rgba4444(0u, 0u, 0u, HUB_ALPHA);
    const uint16_t hrim_px = pack_rgba4444(COL_DIM_R, COL_DIM_G, COL_DIM_B, 255u);

    const int32_t max_r2 = (r_outer + 2) * (r_outer + 2);
    const int32_t min_face_r2 = (r_inner_rim - 2) * (r_inner_rim - 2);
    const int32_t max_hub_r2  = (hub_r + 2) * (hub_r + 2);
    const int32_t min_hub_r2  = (hub_inner - 2) * (hub_inner - 2);

    for (int32_t ty = 0; ty < ZVL_TILE_H; ++ty) {
        int32_t dy = (ZVL_TILE_Y + ty) - cy;
        int32_t dy2 = dy * dy;
        uint16_t *row = tile + ty * ZVL_TILE_W;
        if (dy2 > max_r2) {
            for (int32_t tx = 0; tx < ZVL_TILE_W; ++tx) row[tx] = 0u;
            continue;
        }
        for (int32_t tx = 0; tx < ZVL_TILE_W; ++tx) {
            int32_t dx = (ZVL_TILE_X + tx) - cx;
            int32_t d2 = dx * dx + dy2;
            if (d2 > max_r2) {
                row[tx] = 0u;
                continue;
            }
            /* Fast interior paths (no sqrt needed for ~90% of pixels) */
            if (d2 < min_hub_r2) {
                row[tx] = hub_px;
                continue;
            }
            if (d2 > max_hub_r2 && d2 < min_face_r2) {
                row[tx] = face_px;
                continue;
            }

            /* Distance in 1/16th pixel units */
            int32_t d16 = (int32_t)isqrt32((uint32_t)d2 << 8);
            uint16_t px = 0u;

            if (d16 <= r_rim_16 - 16) {
                px = face_px;
            } else if (d16 < r_rim_16) {
                /* Transition from face to rim */
                uint32_t t = (uint32_t)(d16 - (r_rim_16 - 16)); /* 0..16 */
                px = face_px;
                blend_px(&px, COL_INK_R, COL_INK_G, COL_INK_B, (t * 255u) >> 4);
            } else if (d16 <= r_16 - 16) {
                px = rim_px;
            } else if (d16 < r_16) {
                /* Outer edge of rim over dark outer halo */
                uint32_t t = (uint32_t)(r_16 - d16); /* 1..16 */
                px = pack_rgba4444(0u, 0u, 0u, EDGE_ALPHA);
                blend_px(&px, COL_INK_R, COL_INK_G, COL_INK_B, (t * 255u) >> 4);
            } else if (d16 < r_outer_16) {
                uint32_t t = (uint32_t)(r_outer_16 - d16); /* 1..16 */
                px = pack_rgba4444(0u, 0u, 0u, (t * EDGE_ALPHA) >> 4);
            }

            /* Hub ring overlay */
            if (d16 <= hub_in_16 - 16) {
                px = hub_px;
            } else if (d16 < hub_in_16) {
                uint32_t t = (uint32_t)(d16 - (hub_in_16 - 16));
                px = hub_px;
                blend_px(&px, COL_DIM_R, COL_DIM_G, COL_DIM_B, (t * 255u) >> 4);
            } else if (d16 <= hub_16 - 16) {
                px = hrim_px;
            } else if (d16 < hub_16) {
                uint32_t t = (uint32_t)(hub_16 - d16);
                blend_px(&px, COL_DIM_R, COL_DIM_G, COL_DIM_B, (t * 255u) >> 4);
            }

            row[tx] = px;
        }
    }
}

/* Filled downward-pointing isosceles triangle with 1-px edge anti-aliasing. */
static void draw_triangle_down(uint16_t *tile, int32_t cx, int32_t top,
                               int32_t half_w, int32_t bottom,
                               uint32_t r, uint32_t g, uint32_t b, uint32_t a)
{
    int32_t h = bottom - top;
    if (h <= 0 || half_w <= 0) return;
    for (int32_t sy = top; sy <= bottom; ++sy) {
        /* Half width in 1/16 px at scanline sy */
        int32_t hw16 = ((bottom - sy) * half_w * 16) / h;
        int32_t max_dx = (hw16 + 15) >> 4;
        for (int32_t dx = -max_dx; dx <= max_dx; ++dx) {
            int32_t adx16 = (dx < 0 ? -dx : dx) * 16;
            int32_t diff = hw16 - adx16;
            if (diff <= 0) continue;
            uint32_t cov = diff >= 16 ? 16u : (uint32_t)diff;
            plot_screen(tile, cx + dx, sy, r, g, b, (a * cov) >> 4);
        }
    }
}

/* Rounded rectangle fill (used for reverse selection tag). */
static void draw_round_rect(uint16_t *tile, int32_t x1, int32_t y1, int32_t x2, int32_t y2,
                            int32_t radius, uint32_t r, uint32_t g, uint32_t b, uint32_t a)
{
    int32_t r16 = radius * 16;
    for (int32_t sy = y1; sy <= y2; ++sy) {
        int32_t cy = sy < y1 + radius ? (y1 + radius) : (sy > y2 - radius ? (y2 - radius) : sy);
        int32_t dy = sy - cy;
        for (int32_t sx = x1; sx <= x2; ++sx) {
            int32_t cx = sx < x1 + radius ? (x1 + radius) : (sx > x2 - radius ? (x2 - radius) : sx);
            int32_t dx = sx - cx;
            if (dx == 0 || dy == 0) {
                plot_screen(tile, sx, sy, r, g, b, a);
                continue;
            }
            int32_t d16 = (int32_t)isqrt32((uint32_t)(dx * dx + dy * dy) << 8);
            if (d16 <= r16 - 16) {
                plot_screen(tile, sx, sy, r, g, b, a);
            } else if (d16 < r16) {
                uint32_t cov = (uint32_t)(r16 - d16);
                plot_screen(tile, sx, sy, r, g, b, (a * cov) >> 4);
            }
        }
    }
}

/* Small anti-aliased solid dot (for active camera detent marker). */
static void draw_dot(uint16_t *tile, int32_t cx, int32_t cy, int32_t radius,
                     uint32_t r, uint32_t g, uint32_t b, uint32_t a)
{
    int32_t r16 = radius * 16 + 8;
    for (int32_t dy = -radius - 1; dy <= radius + 1; ++dy) {
        for (int32_t dx = -radius - 1; dx <= radius + 1; ++dx) {
            int32_t d16 = (int32_t)isqrt32((uint32_t)(dx * dx + dy * dy) << 8);
            if (d16 <= r16 - 16) {
                plot_screen(tile, cx + dx, cy + dy, r, g, b, a);
            } else if (d16 < r16) {
                uint32_t cov = (uint32_t)(r16 - d16);
                plot_screen(tile, cx + dx, cy + dy, r, g, b, (a * cov) >> 4);
            }
        }
    }
}

static const ZvlGlyph *find_glyph(const ZvlFont *font, char ch)
{
    uint8_t c = (uint8_t)ch;
    for (uint8_t i = 0; i < font->count; ++i) {
        if (font->glyphs[i].ch == c) return &font->glyphs[i];
    }
    return 0;
}

static int32_t measure_text(const ZvlFont *font, const char *s)
{
    int32_t w = 0;
    int32_t n = 0;
    for (const char *p = s; *p; ++p) {
        const ZvlGlyph *g = find_glyph(font, *p);
        if (!g) continue;
        if (n++ > 0) w += font->spacing;
        w += g->w;
    }
    return w;
}

static void draw_text_centered(uint16_t *tile, const ZvlFont *font, const char *s,
                               int32_t cx, int32_t cy, bool halo,
                               uint32_t r, uint32_t g, uint32_t b)
{
    int32_t total_w = measure_text(font, s);
    int32_t x0 = cx - total_w / 2;
    int32_t y0 = cy - (int32_t)font->height / 2;
    int32_t cur_x = x0;

    for (const char *p = s; *p; ++p) {
        const ZvlGlyph *gl = find_glyph(font, *p);
        if (!gl) continue;
        const uint8_t *bits = font->bitmap + gl->offset;
        uint32_t w = gl->w;
        uint32_t h = font->height;
        for (uint32_t gy = 0; gy < h; ++gy) {
            uint32_t row_idx = gy * w;
            for (uint32_t gx = 0; gx < w; ++gx) {
                uint32_t idx = row_idx + gx;
                uint32_t lvl = (idx & 1u) ? (uint32_t)(bits[idx >> 1] >> 4)
                                          : (uint32_t)(bits[idx >> 1] & 0xFu);
                if (lvl == 0u) continue;
                if (lvl <= 7u) {
                    if (halo) {
                        uint32_t ha = (lvl * 210u) / 7u;
                        plot_screen(tile, cur_x + (int32_t)gx, y0 + (int32_t)gy, 0u, 0u, 0u, ha);
                    }
                } else {
                    uint32_t ia = ((lvl - 7u) * 255u) >> 3;
                    plot_screen(tile, cur_x + (int32_t)gx, y0 + (int32_t)gy, r, g, b, ia);
                }
            }
        }
        cur_x += (int32_t)w + font->spacing;
    }
}

static const char *mode_name(unsigned mode)
{
    switch (mode) {
    case ZVL_DIAL_P:        return "P";
    case ZVL_DIAL_A:        return "A";
    case ZVL_DIAL_S:        return "S";
    case ZVL_DIAL_M:        return "M";
    case ZVL_DIAL_MEMORY_1: return "1";
    case ZVL_DIAL_MEMORY_2: return "2";
    case ZVL_DIAL_MEMORY_3: return "3";
    case ZVL_DIAL_AUTO:     return "AUTO";
    default:                return "";
    }
}

static const char *mode_desc(unsigned mode)
{
    switch (mode) {
    case ZVL_DIAL_P:        return "PROGRAM";
    case ZVL_DIAL_A:        return "APERTURE";
    case ZVL_DIAL_S:        return "SHUTTER";
    case ZVL_DIAL_M:        return "MANUAL";
    case ZVL_DIAL_MEMORY_1: return "M PP OFF";
    case ZVL_DIAL_MEMORY_2: return "M PP7";
    case ZVL_DIAL_MEMORY_3: return "M PP8";
    case ZVL_DIAL_AUTO:     return "IAUTO";
    default:                return "";
    }
}

static void background(uint16_t *tile_rgba4444, int32_t cx, int32_t cy, int32_t r)
{
    /* 1. Main disc, 3 px rim, outer halo, center hub */
    draw_disc_and_hub(tile_rgba4444, cx, cy, r);

    /* 2. Fixed 12 o'clock pointer above the rim */
    draw_triangle_down(tile_rgba4444, cx, cy - r - 16, 11, cy - r - 1,
                       0u, 0u, 0u, EDGE_ALPHA);
    draw_triangle_down(tile_rgba4444, cx, cy - r - 15, 9, cy - r - 3,
                       COL_INK_R, COL_INK_G, COL_INK_B, 255u);
}

void zvl_dial_prepare(ZvlDialCache *cache, uint16_t *tile)
{
    if (!cache->base) return;
    background(cache->base, ZVL_SCREEN_W / 2, ZVL_SCREEN_H / 2, ZVL_SCREEN_H * 11 / 40);
    for (unsigned i = 0; i < ZVL_TILE_W * ZVL_TILE_H; ++i)
        tile[i] = cache->base[i];
    for (unsigned i = 0; i < ZVL_TILE_H / 16; ++i) {
        cache->previous[i] = 0;
        cache->dirty[i] = (1u << (ZVL_TILE_W / 16)) - 1u;
    }
}

static void bounds(ZvlDialCache *cache, int x, int y, int w, int h)
{
    if (!cache) return;
    x -= ZVL_TILE_X;
    y -= ZVL_TILE_Y;
    int left = x - w, right = x + w, top = y - h, bottom = y + h;
    if (left < 0) left = 0;
    if (right >= ZVL_TILE_W) right = ZVL_TILE_W - 1;
    if (top < 0) top = 0;
    if (bottom >= ZVL_TILE_H) bottom = ZVL_TILE_H - 1;
    if (left > right || top > bottom) return;
    uint32_t mask = (2u << (right / 16)) - (1u << (left / 16));
    for (int row = top / 16; row <= bottom / 16; ++row)
        cache->previous[row] |= mask;
}

bool zvl_dial_render_cached(const ZvlDial *dial, const ZvlDialLayout *layout,
                            uint16_t *tile_rgba4444, ZvlDialCache *cache)
{
    if (!dial || !layout || !tile_rgba4444 || dial->phase == ZVL_DIAL_HIDDEN)
        return false;
    const int32_t cx = layout->center.x, cy = layout->center.y;
    if (!cache || !cache->base) {
        cache = 0;
        background(tile_rgba4444, cx, cy, layout->radius);
    } else {
        for (unsigned row = 0; row < ZVL_TILE_H / 16; ++row) {
            uint32_t mask = cache->previous[row];
            cache->dirty[row] |= mask;
            cache->previous[row] = 0;
            while (mask) {
                unsigned offset = row * 16 * ZVL_TILE_W + __builtin_ctz(mask) * 16;
                for (unsigned y = 0; y < 16; ++y, offset += ZVL_TILE_W)
                    for (unsigned x = 0; x < 16; ++x)
                        tile_rgba4444[offset + x] = cache->base[offset + x];
                mask &= mask - 1u;
            }
        }
    }

    /* 3. Eight detents around the ring */
    const bool rejected = (dial->phase == ZVL_DIAL_REJECTED);
    const uint32_t mark_r = rejected ? COL_WARN_R : COL_INK_R;
    const uint32_t mark_g = rejected ? COL_WARN_G : COL_INK_G;
    const uint32_t mark_b = rejected ? COL_WARN_B : COL_INK_B;

    const ZvlFont font_label   = zvl_get_font_label();
    const ZvlFont font_value   = zvl_get_font_value();
    const ZvlFont font_caption = zvl_get_font_caption();

    for (unsigned i = 0; i < ZVL_DIAL_MODE_COUNT; ++i) {
        const ZvlDialMark *m = &layout->modes[i];
        const ZvlFont *font = (i == ZVL_DIAL_AUTO) ? &font_value : &font_label;
        const char *label = mode_name(i);
        int32_t tw = measure_text(font, label);
        bounds(cache, m->label.x, m->label.y, tw / 2 + 6,
               font->height / 2 > 16 ? font->height / 2 : 16);

        if (!m->writable) {
            draw_text_centered(tile_rgba4444, font, label, m->label.x, m->label.y,
                               false, COL_DIM_R, COL_DIM_G, COL_DIM_B);
        } else if (m->selected) {
            int32_t half_w = tw / 2 + 6;
            int32_t half_h = (i == ZVL_DIAL_AUTO) ? 12 : 16;
            draw_round_rect(tile_rgba4444,
                            m->label.x - half_w, m->label.y - half_h,
                            m->label.x + half_w, m->label.y + half_h,
                            4, mark_r, mark_g, mark_b, 255u);
            draw_text_centered(tile_rgba4444, font, label, m->label.x, m->label.y,
                               false, 0u, 0u, 0u);
        } else {
            draw_text_centered(tile_rgba4444, font, label, m->label.x, m->label.y,
                               true, COL_INK_R, COL_INK_G, COL_INK_B);
        }

        if (m->active) {
            bounds(cache, m->marker.x, m->marker.y, 4, 4);
            draw_dot(tile_rgba4444, m->marker.x, m->marker.y, 3,
                     COL_INK_R, COL_INK_G, COL_INK_B, 255u);
        }
    }

    /* 4. Center hub candidate label + caption */
    unsigned mode = (unsigned)dial->candidate;
    if (mode < ZVL_DIAL_MODE_COUNT) {
        const ZvlFont *font = (mode == ZVL_DIAL_AUTO) ? &font_value : &font_label;
        bounds(cache, cx, cy - 10, measure_text(font, mode_name(mode)) / 2, font->height / 2);
        draw_text_centered(tile_rgba4444, font, mode_name(mode), cx, cy - 10,
                           false, mark_r, mark_g, mark_b);
        const char *detail = rejected ? "NOT SET" :
                             (dial->phase == ZVL_DIAL_APPLYING) ? "SETTING" :
                             (dial->phase == ZVL_DIAL_CONFIRMED) ? "SET" :
                             mode_desc(mode);
        uint32_t dr = rejected ? COL_WARN_R : COL_SOFT_R;
        uint32_t dg = rejected ? COL_WARN_G : COL_SOFT_G;
        uint32_t db = rejected ? COL_WARN_B : COL_SOFT_B;
        bounds(cache, cx, cy + 17, measure_text(&font_caption, detail) / 2, font_caption.height / 2);
        draw_text_centered(tile_rgba4444, &font_caption, detail, cx, cy + 17,
                           false, dr, dg, db);
    }

    if (cache)
        for (unsigned row = 0; row < ZVL_TILE_H / 16; ++row)
            cache->dirty[row] |= cache->previous[row];
    return true;
}

bool zvl_dial_render_tile(const ZvlDial *dial, const ZvlDialLayout *layout, uint16_t *tile)
{
    return zvl_dial_render_cached(dial, layout, tile, 0);
}
