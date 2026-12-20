/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Native Sony WidgetSystem 640x480 RGBA4444 overlay + WidgetBase::onAnimate ticker.
 * Adapted from nolan2628/ZVE10-Plugin (src/hal/hal_canvas.c, GPLv3) for freestanding ARM.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "zl_dial_render.h"

#define ZVL_CACHEIMG_SIZE           0x0400u
#define ZVL_TICKER_WIDGET_SIZE      0x0300u
#define ZVL_CACHEIMG_OFF_IMGDATA    0x015Cu
#define ZVL_CACHEIMG_OFF_SPRITE     0x0164u
#define ZVL_CACHEIMG_OFF_INIT_FLAG1 0x020Cu
#define ZVL_CACHEIMG_OFF_INIT_FLAG2 0x020Du
#define ZVL_CACHEIMG_OFF_INIT_DONE  0x020Eu
#define ZVL_PIXEL_FMT_RGBA4444      7

#define ZVL_OFF_SPRITE_SET_IMG      0x00624DD5u
#define ZVL_OFF_SPRITE_INVALIDATE   0x00624EB5u
#define ZVL_OFF_ELEMENT_INVALIDATE  0x0062798Bu
#define ZVL_OFF_ELEMENT_MARK_DIRTY  0x008646F1u
#define ZVL_OFF_GFXIMG_SET_DIRTY    0x006427C9u

/* Keep stock 30 Hz WidgetSystem cadence; global 60 Hz mutation stays disabled. */
#ifndef ZVL_ENABLE_WS_60HZ
#define ZVL_ENABLE_WS_60HZ 0
#endif

/* Unexported FW 2.03 sprite helpers verified with full 16B/10B machine-code signatures (Phase 1). */
#ifndef ZVL_ENABLE_UNEXPORTED_SPRITE
#define ZVL_ENABLE_UNEXPORTED_SPRITE 1
#endif

typedef struct {
    bool      symbols_resolved;
    bool      ticker_ready;
    bool      ticker_failed;
    bool      canvas_ready;
    bool      canvas_failed;
    bool      visible;
    bool      ws_timing_valid;
    bool      ws_fast_active;
    bool      shadow_valid;

    uintptr_t libobj_base;
    void     *widget_system;
    uint32_t  ws_orig_step;
    uint64_t  ws_orig_interval_us;

    uint32_t  ticker_layer_id;
    void     *ticker_layer;
    void     (*orig_on_animate)(void *self);
    int       on_animate_slot;

    uint32_t  overlay_layer_id;
    void     *overlay_layer;
    void     *bmp_obj;
    void     *gfx_img;
    uint32_t  res_id;
    int16_t   bmp_pitch;

    /* Resolved libObj.so function pointers */
    void    *(*ws_get_instance)(void);
    void    *(*ws_get_layer)(void *ws, const uint32_t *core_id);
    void    *(*ws_create_layer)(void *ws, const uint32_t *core_id);
    void     (*layer_set_active)(void *layer, bool val);
    void     (*layer_set_clear)(void *layer, bool val);
    void     (*layer_move_last)(void *layer);
    void     (*cacheimg_ctor)(void *self);
    void     (*cacheimg_set_size)(void *self, float w, float h);
    void     (*cacheimg_clear)(void *self, uint32_t ccolor);
    void     (*widget_set_layer)(void *w, const uint32_t *core_id);
    void     (*widget_set_pos)(void *w, const float xy[2]);
    void     (*widget_set_size)(void *w, float w_px, float h_px);
    void     (*widget_move_last)(void *w);
    void     (*widget_ctor)(void *w);
    void     (*widget_set_anim)(void *w, bool en);
    void     (*widget_set_passive)(void *w, bool en);
    uint8_t  (*widget_get_arena)(void *w);
    uintptr_t addr_on_animate;
    int      (*resmgr_create_img)(const void *param, void *img_data);
    void     (*create_param_ctor)(void *param, uint16_t w, uint16_t h, int fmt);
    void     (*create_param_arena)(void *param, uint8_t arena_id);
    void    *(*img_sys_get)(void *img_data);
    uint32_t (*img_get_resid)(const void *img_data);
    void    *(*gfx_get_internal)(void *gfx_img);
    int      (*grm_lock_bits)(void *bmp, int plane, void **out_bits);
    int      (*grm_unlock_bits)(void *bmp);
    int      (*grm_row_pixels)(void *bmp, uint16_t *out_px);
    void     (*sprite_set_img)(void *sprite, uint32_t res_id, uint32_t flag);
    void     (*sprite_invalidate)(void *sprite);
    void     (*element_invalidate)(void *elem, int check_rect);
    void     (*element_mark_dirty)(void *elem);
    void     (*gfximg_set_dirty)(void *gfx_img);
    uint32_t (*core_id_gen)(const char *name);

    /* Lazily mmap'd 272x288 RGBA4444 tile + shadow diff buffer */
    uint16_t *tile_buf;
    uint16_t *shadow_buf;
    ZvlDialCache cache;
    uint32_t  trace_lines;

    /* Embedded aligned Sony widget storage (no malloc/calloc needed) */
    uintptr_t cloned_vtable[68];
    _Alignas(8) uint8_t ticker_widget[ZVL_TICKER_WIDGET_SIZE];
    _Alignas(8) uint8_t canvas_widget[ZVL_CACHEIMG_SIZE];
} ZvlCanvas;

int  zvl_canvas_ensure_ticker(ZvlCanvas *cv, uintptr_t libobj_base, void (*trampoline)(void *));
int  zvl_canvas_ensure_overlay(ZvlCanvas *cv);
void zvl_canvas_set_visible(ZvlCanvas *cv, bool visible);
void zvl_canvas_set_fast_cadence(ZvlCanvas *cv, bool fast);
bool zvl_canvas_blit_tile(ZvlCanvas *cv, const uint16_t *tile_rgba4444);
void zvl_canvas_commit(ZvlCanvas *cv);
void zvl_canvas_stop_ticker(ZvlCanvas *cv);
uint32_t zvl_canvas_sprite_mask(const ZvlCanvas *cv);
