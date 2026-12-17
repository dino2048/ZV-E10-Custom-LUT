/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Native Sony WidgetSystem 640x480 RGBA4444 overlay + WidgetBase::onAnimate ticker.
 * Adapted from nolan2628/ZVE10-Plugin (src/hal/hal_canvas.c, GPLv3).
 */
#include "zl_canvas.h"
#include "zl_elf.h"

#if defined(__arm__) && !defined(ZVL_HOST_TEST)
static long cv_mmap_rw(uint32_t size)
{
    register long r0 __asm__("r0") = 0;
    register long r1 __asm__("r1") = (long)size;
    register long r2 __asm__("r2") = 3;      /* PROT_READ | PROT_WRITE */
    register long r3 __asm__("r3") = 0x22;   /* MAP_PRIVATE | MAP_ANONYMOUS */
    register long r4 __asm__("r4") = -1;
    register long r5 __asm__("r5") = 0;
    register long r7 __asm__("r7") = 192;    /* __NR_mmap2 */
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7) : "memory");
    return r0;
}
#ifdef ZVL_STAGE_DIAL_DRYRUN
static inline long cv_sc3(long n, long a, long b, long c)
{
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    register long r7 __asm__("r7") = n;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
    return r0;
}

static void cv_hex8(char *out, uint32_t v)
{
    for (int i = 7; i >= 0; --i) {
        unsigned d = v & 0xfu;
        out[i] = (char)(d < 10u ? ('0' + d) : ('a' + d - 10u));
        v >>= 4;
    }
}

static void cv_trace(ZvlCanvas *cv, const char *tag, uint32_t a, uint32_t b)
{
    if (!cv || cv->trace_lines >= 48u) return;
    cv->trace_lines++;
    char line[32];
    unsigned n = 0;
    for (unsigned i = 0; tag[i] && i < 6u; ++i) line[n++] = tag[i];
    line[n++] = ' ';
    cv_hex8(line + n, a); n += 8;
    line[n++] = ' ';
    cv_hex8(line + n, b); n += 8;
    line[n++] = '\n';
    long fd = cv_sc3(5, (long)"/setting/zvc/zoom_stage3_trace.log", 1 | 0x40 | 0x400, 0600);
    if (fd >= 0) {
        (void)cv_sc3(4, fd, (long)line, (long)n);
        (void)cv_sc3(118, fd, 0, 0);
        (void)cv_sc3(6, fd, 0, 0);
    }
}
#else
#define cv_trace(cv, tag, a, b) ((void)0)
#endif
#else
static long cv_mmap_rw(uint32_t size) { (void)size; return -1; }
#define cv_trace(cv, tag, a, b) ((void)0)
#endif

static void cv_zero(void *p, uint32_t n)
{
    uint8_t *b = (uint8_t *)p;
    for (uint32_t i = 0; i < n; ++i) b[i] = 0;
}

static bool cv_bytes_eq(const void *a, const uint8_t *b, uint32_t n)
{
    const uint8_t *p = (const uint8_t *)a;
    for (uint32_t i = 0; i < n; ++i) {
        if (p[i] != b[i]) return false;
    }
    return true;
}

static int resolve_libobj(ZvlCanvas *cv, uintptr_t libobj_base)
{
    if (cv->symbols_resolved) return 0;
    if (!libobj_base) return -1;
    cv->libobj_base = libobj_base;

#define SYM_REQ(field, type, name) do { \
    uintptr_t a = zvl_elf_find_sym(libobj_base, name); \
    if (!a) return -1; \
    cv->field = (type)a; \
} while (0)

#define SYM_OPT(field, type, name) do { \
    uintptr_t a = zvl_elf_find_sym(libobj_base, name); \
    cv->field = (type)a; \
} while (0)

    SYM_REQ(ws_get_instance,  void *(*)(void),                                "_ZN2ux6wgtsys12WidgetSystem15sys_getInstanceEv");
    SYM_REQ(ws_get_layer,     void *(*)(void *, const uint32_t *),            "_ZNK2ux6wgtsys12WidgetSystem8getLayerERKNS_4core2IDE");
    SYM_REQ(ws_create_layer,  void *(*)(void *, const uint32_t *),            "_ZN2ux6wgtsys12WidgetSystem11createLayerERKNS_4core2IDE");
    SYM_REQ(layer_set_active, void (*)(void *, bool),                         "_ZN2ux6wgtsys5Layer9setActiveEb");
    SYM_OPT(layer_set_clear,  void (*)(void *, bool),                         "_ZN2ux6wgtsys5Layer8setClearEb");
    SYM_OPT(layer_move_last,  void (*)(void *),                               "_ZN2ux6wgtsys9LayerBase8moveLastEv");

    SYM_REQ(cacheimg_ctor,    void (*)(void *),                               "_ZN15GEN_CacheInsImgC1Ev");
    SYM_REQ(cacheimg_set_size,void (*)(void *, float, float),                 "_ZN15GEN_CacheInsImg7setSizeEff");
    SYM_OPT(cacheimg_clear,   void (*)(void *, uint32_t),                     "_ZN15GEN_CacheInsImg10clearImageEN6stella6CColorE");

    SYM_REQ(widget_set_layer, void (*)(void *, const uint32_t *),             "_ZN2ux6wgtsys6Widget10setLayerIDERKNS_4core2IDE");
    SYM_REQ(widget_set_pos,   void (*)(void *, const float[2]),               "_ZN2ux6wgtsys6Widget11setLocalPosERKNS_4core7Vector2E");
    SYM_REQ(widget_set_size,  void (*)(void *, float, float),                 "_ZN2ux6wgtsys6Widget7setSizeEff");
    SYM_OPT(widget_move_last, void (*)(void *),                               "_ZN2ux6wgtsys6Widget8moveLastEv");
    SYM_REQ(widget_ctor,      void (*)(void *),                               "_ZN2ux6wgtsys6WidgetC1Ev");
    SYM_REQ(widget_set_anim,  void (*)(void *, bool),                         "_ZN2ux6wgtsys10WidgetBase10setAnimateEb");
    SYM_OPT(widget_set_passive,void (*)(void *, bool),                        "_ZN2ux6wgtsys6Widget16setPassiveRegionEb");
    SYM_OPT(widget_get_arena, uint8_t (*)(void *),                            "_ZN13AppWidgetBase10getArenaIDEv");

    cv->addr_on_animate = zvl_elf_find_sym(libobj_base, "_ZN2ux6wgtsys10WidgetBase9onAnimateEv");

    SYM_REQ(resmgr_create_img,int (*)(const void *, void *),                  "_ZN2ux6resmgr15ResourceManager11createImageERKN5libra16CreateImageParamEPNS2_9ImageDataE");
    SYM_REQ(create_param_ctor,void (*)(void *, uint16_t, uint16_t, int),      "_ZN5libra16CreateImageParamC1Etti");
    SYM_OPT(create_param_arena,void (*)(void *, uint8_t),                     "_ZN5libra16CreateImageParam10setArenaIDEh");
    SYM_REQ(img_sys_get,      void *(*)(void *),                              "_ZN5libra9ImageData16sys_getImageDataEv");
    SYM_REQ(img_get_resid,    uint32_t (*)(const void *),                     "_ZNK5libra9ImageData8getResIDEv");
    SYM_REQ(gfx_get_internal, void *(*)(void *),                              "_ZN2ux4core13GraphicsImage21sys_getInternalObjectEPv");
    SYM_REQ(grm_lock_bits,    int (*)(void *, int, void **),                  "GRM_bitmapWriteLockBits");
    SYM_REQ(grm_unlock_bits,  int (*)(void *),                                "GRM_bitmapWriteUnlockBits");
    SYM_OPT(grm_row_pixels,   int (*)(void *, uint16_t *),                    "GRM_bitmapGetRowPixelCount");
    SYM_OPT(core_id_gen,      uint32_t (*)(const char *),                     "_ZN2ux4core2ID5genIDEPKc");

#undef SYM_REQ
#undef SYM_OPT

#if ZVL_ENABLE_UNEXPORTED_SPRITE
    /* Full machine-code signatures captured on real FW 2.03 libObj.so (Phase 1 zoom_probe.log). */
    static const uint8_t k_spr0_sig[16] = {
        0xb1u, 0xf1u, 0xffu, 0x3fu, 0x2du, 0xe9u, 0xf0u, 0x43u,
        0x85u, 0xb0u, 0x04u, 0x46u, 0x04u, 0xafu, 0x0du, 0x46u,
    };
    static const uint8_t k_spr1_sig[16] = {
        0xf0u, 0xb5u, 0x00u, 0xf1u, 0x48u, 0x04u, 0x85u, 0xb0u,
        0x06u, 0x46u, 0x20u, 0x46u, 0x00u, 0xafu, 0xe3u, 0xf6u,
    };
    static const uint8_t k_spr2_sig[16] = {
        0xb0u, 0xb5u, 0x04u, 0x46u, 0x00u, 0xafu, 0x09u, 0xb1u,
        0xffu, 0xf7u, 0x05u, 0xffu, 0x20u, 0x46u, 0xe6u, 0xf6u,
    };
    static const uint8_t k_spr3_sig[16] = {
        0x80u, 0xb5u, 0x04u, 0x30u, 0x00u, 0xafu, 0x01u, 0x21u,
        0xbdu, 0xe8u, 0x80u, 0x40u, 0x08u, 0xf0u, 0x91u, 0xb9u,
    };
    static const uint8_t k_spr4_sig[10] = {
        0x80u, 0xb5u, 0x01u, 0x23u, 0x00u, 0xafu, 0x43u, 0x84u, 0x80u, 0xbdu,
    };
    uintptr_t s_set = libobj_base + (ZVL_OFF_SPRITE_SET_IMG & ~1u);
    uintptr_t s_inv = libobj_base + (ZVL_OFF_SPRITE_INVALIDATE & ~1u);
    uintptr_t e_inv = libobj_base + (ZVL_OFF_ELEMENT_INVALIDATE & ~1u);
    uintptr_t e_drt = libobj_base + (ZVL_OFF_ELEMENT_MARK_DIRTY & ~1u);
    uintptr_t g_drt = libobj_base + (ZVL_OFF_GFXIMG_SET_DIRTY & ~1u);
    if (cv_bytes_eq((const void *)s_set, k_spr0_sig, sizeof(k_spr0_sig)))
        cv->sprite_set_img     = (void (*)(void *, uint32_t, uint32_t))(s_set | 1u);
    if (cv_bytes_eq((const void *)s_inv, k_spr1_sig, sizeof(k_spr1_sig)))
        cv->sprite_invalidate  = (void (*)(void *))(s_inv | 1u);
    if (cv_bytes_eq((const void *)e_inv, k_spr2_sig, sizeof(k_spr2_sig)))
        cv->element_invalidate = (void (*)(void *, int))(e_inv | 1u);
    if (cv_bytes_eq((const void *)e_drt, k_spr3_sig, sizeof(k_spr3_sig)))
        cv->element_mark_dirty = (void (*)(void *))(e_drt | 1u);
    if (cv_bytes_eq((const void *)g_drt, k_spr4_sig, sizeof(k_spr4_sig)))
        cv->gfximg_set_dirty   = (void (*)(void *))(g_drt | 1u);
#endif

    cv->symbols_resolved = true;
    return 0;
}

#if ZVL_ENABLE_WS_60HZ
static bool ws_timing_plausible(uint32_t step, uint64_t interval_us)
{
    return step <= 3u && interval_us >= 14000ull && interval_us <= 70000ull;
}
#endif

int zvl_canvas_ensure_ticker(ZvlCanvas *cv, uintptr_t libobj_base, void (*trampoline)(void *))
{
    if (!cv || !trampoline) return -1;
    if (cv->ticker_ready) return 0;
    if (cv->ticker_failed) return -1;
    if (resolve_libobj(cv, libobj_base) != 0) return -1;

    void *ws = cv->ws_get_instance();
    if (!ws) return -1;

    uint32_t tlid = cv->core_id_gen ? cv->core_id_gen("ZVC_DIAL_TICKER") : 0x9A557E21u;
    cv->ticker_layer_id = tlid;
    void *tlayer = cv->ws_get_layer(ws, &tlid);
    if (!tlayer) tlayer = cv->ws_create_layer(ws, &tlid);
    if (!tlayer) {
        cv->ticker_failed = true;
        return -1;
    }
    cv->ticker_layer = tlayer;
    if (cv->layer_set_clear) cv->layer_set_clear(tlayer, false);

    void *tk = cv->ticker_widget;
    cv_zero(tk, ZVL_TICKER_WIDGET_SIZE);
    cv->widget_ctor(tk);

    uintptr_t *orig_vt = *(uintptr_t **)tk;
    if (!orig_vt) {
        cv->ticker_failed = true;
        return -1;
    }
    for (int i = 0; i < 68; ++i)
        cv->cloned_vtable[i] = (orig_vt - 2)[i];

    int slot = -1;
    if (cv->addr_on_animate) {
        for (int i = 0; i < 48; ++i) {
            if (orig_vt[i] == cv->addr_on_animate) {
                slot = i;
                break;
            }
        }
    }
    /* Never guess a fallback vtable slot if WidgetBase::onAnimate was not matched exactly. */
    if (slot < 0 || slot >= 48) {
        cv->ticker_failed = true;
        return -1;
    }
    cv->on_animate_slot = slot;
    cv->orig_on_animate = (void (*)(void *))orig_vt[slot];
    cv->cloned_vtable[slot + 2] = (uintptr_t)trampoline;
    *(uintptr_t **)tk = &cv->cloned_vtable[2];

    if (cv->widget_set_passive) cv->widget_set_passive(tk, true);
    cv->widget_set_layer(tk, &tlid);
    const float xy[2] = { 0.0f, 0.0f };
    cv->widget_set_pos(tk, xy);
    cv->widget_set_size(tk, 0.0f, 0.0f);
    cv->layer_set_active(tlayer, true);
    cv->widget_set_anim(tk, true);

    cv->widget_system = ws;
#if ZVL_ENABLE_WS_60HZ
    cv->ws_orig_step = *(const volatile uint32_t *)((const uint8_t *)ws + 0x480u);
    cv->ws_orig_interval_us = *(const volatile uint64_t *)((const uint8_t *)ws + 16u);
    cv->ws_timing_valid = ws_timing_plausible(cv->ws_orig_step, cv->ws_orig_interval_us);
#endif
    cv->ticker_ready = true;
    return 0;
}

void zvl_canvas_set_fast_cadence(ZvlCanvas *cv, bool fast)
{
#if !ZVL_ENABLE_WS_60HZ
    (void)cv;
    (void)fast;
    return;
#else
    if (!cv || !cv->widget_system) return;
    uint8_t *ws = (uint8_t *)cv->widget_system;
    uint32_t cur_step = *(const volatile uint32_t *)(ws + 0x480u);
    uint64_t cur_interval = *(const volatile uint64_t *)(ws + 16u);

    if (!cv->ws_timing_valid) {
        if (!ws_timing_plausible(cur_step, cur_interval)) return;
        cv->ws_orig_step = cur_step;
        cv->ws_orig_interval_us = cur_interval;
        cv->ws_timing_valid = true;
    }

    if (fast) {
        bool need_write = (cur_step != 0u) || (cur_interval < 15000ull || cur_interval > 17000ull);
        if (!cv->ws_fast_active) {
            if (ws_timing_plausible(cur_step, cur_interval)) {
                cv->ws_orig_step = cur_step;
                cv->ws_orig_interval_us = cur_interval;
            }
            if (need_write) {
                *(volatile uint32_t *)(ws + 0x480u) = 0u;
                *(volatile uint64_t *)(ws + 16u) = 16666ull;
            }
            cv->ws_fast_active = true;
        } else if (need_write) {
            if (ws_timing_plausible(cur_step, cur_interval)) {
                cv->ws_orig_step = cur_step;
                cv->ws_orig_interval_us = cur_interval;
            }
            *(volatile uint32_t *)(ws + 0x480u) = 0u;
            *(volatile uint64_t *)(ws + 16u) = 16666ull;
        }
    } else {
        if (cv->ws_fast_active) {
            *(volatile uint32_t *)(ws + 0x480u) = cv->ws_orig_step;
            *(volatile uint64_t *)(ws + 16u) = cv->ws_orig_interval_us;
            cv->ws_fast_active = false;
        } else if (ws_timing_plausible(cur_step, cur_interval)) {
            cv->ws_orig_step = cur_step;
            cv->ws_orig_interval_us = cur_interval;
        }
    }
#endif
}

void zvl_canvas_stop_ticker(ZvlCanvas *cv)
{
    if (!cv || !cv->ticker_ready) return;
    if (cv->ws_fast_active) zvl_canvas_set_fast_cadence(cv, false);
    if (cv->widget_set_anim) cv->widget_set_anim(cv->ticker_widget, false);
    if (cv->ticker_layer && cv->layer_set_active) cv->layer_set_active(cv->ticker_layer, false);
}

static int16_t detect_bmp_pitch(void *bmp_obj)
{
    int16_t pitch = (int16_t)(ZVL_SCREEN_W * 2);
    uintptr_t *vt = *(uintptr_t **)bmp_obj;
    if (vt && vt[0x20u / sizeof(uintptr_t)]) {
        int (*fn_rb)(void *, int16_t *) = (int (*)(void *, int16_t *))vt[0x20u / sizeof(uintptr_t)];
        int16_t rb = 0;
        if (fn_rb(bmp_obj, &rb) == 0 && rb > 0) pitch = rb;
    }
    return pitch;
}

int zvl_canvas_ensure_overlay(ZvlCanvas *cv)
{
    if (!cv) return -1;
    if (cv->canvas_ready) return 0;
    if (cv->canvas_failed) return -1;
    if (!cv->symbols_resolved) return -1;

    cv_trace(cv, "O01", (uint32_t)(uintptr_t)cv->ws_get_instance, 0u);
    void *ws = cv->ws_get_instance();
    if (!ws) return -1;

    uint32_t lid = cv->core_id_gen ? cv->core_id_gen("ZVC_DIAL_LYR") : 0x9A557E20u;
    cv->overlay_layer_id = lid;
    void *layer = cv->ws_get_layer(ws, &lid);
    if (!layer) layer = cv->ws_create_layer(ws, &lid);
    cv_trace(cv, "O02", lid, (uint32_t)(uintptr_t)layer);
    if (!layer) {
        cv->canvas_failed = true;
        return -1;
    }
    cv->overlay_layer = layer;
    if (cv->layer_set_clear) cv->layer_set_clear(layer, false);
    cv->layer_set_active(layer, false);

    void *cw = cv->canvas_widget;
    cv_zero(cw, ZVL_CACHEIMG_SIZE);
    cv_trace(cv, "O03", (uint32_t)(uintptr_t)cw, (uint32_t)(uintptr_t)cv->cacheimg_ctor);
    cv->cacheimg_ctor(cw);
    cv_trace(cv, "O04", (uint32_t)(uintptr_t)cw, 0u);
    if (cv->widget_set_passive) cv->widget_set_passive(cw, true);
    cv->widget_set_layer(cw, &lid);
    const float xy[2] = { 0.0f, 0.0f };
    cv->widget_set_pos(cw, xy);
    cv->widget_set_size(cw, (float)ZVL_SCREEN_W, (float)ZVL_SCREEN_H);
    cv->cacheimg_set_size(cw, (float)ZVL_SCREEN_W, (float)ZVL_SCREEN_H);
    *((uint8_t *)cw + ZVL_CACHEIMG_OFF_INIT_FLAG1) = 1u;

    cv_trace(cv, "O05", (uint32_t)(uintptr_t)cv->widget_get_arena, (uint32_t)(uintptr_t)cv->create_param_arena);
    uint32_t param[16];
    cv_zero(param, (uint32_t)sizeof(param));
    cv->create_param_ctor(param, ZVL_SCREEN_W, ZVL_SCREEN_H, ZVL_PIXEL_FMT_RGBA4444);
    if (cv->create_param_arena && cv->widget_get_arena)
        cv->create_param_arena(param, cv->widget_get_arena(cw));

    void *img_data = (uint8_t *)cw + ZVL_CACHEIMG_OFF_IMGDATA;
    int created = cv->resmgr_create_img(param, img_data);
    if (!created && cv->create_param_arena) {
        cv_zero(param, (uint32_t)sizeof(param));
        cv->create_param_ctor(param, ZVL_SCREEN_W, ZVL_SCREEN_H, ZVL_PIXEL_FMT_RGBA4444);
        created = cv->resmgr_create_img(param, img_data);
    }
    cv_trace(cv, "O06", (uint32_t)created, (uint32_t)(uintptr_t)img_data);
    if (!created) {
        cv->canvas_failed = true;
        return -1;
    }

    void *gfx_img = cv->img_sys_get(img_data);
    void *bmp = gfx_img ? cv->gfx_get_internal(gfx_img) : 0;
    cv_trace(cv, "O07", (uint32_t)(uintptr_t)gfx_img, (uint32_t)(uintptr_t)bmp);
    if (!bmp) {
        cv->canvas_failed = true;
        return -1;
    }

    uint32_t rid = cv->img_get_resid(img_data);
    void *sprite = (uint8_t *)cw + ZVL_CACHEIMG_OFF_SPRITE;
    cv_trace(cv, "O08", rid, (uint32_t)(uintptr_t)cv->sprite_set_img);
    if (cv->sprite_set_img)
        cv->sprite_set_img(sprite, rid, 0x80u);
    else if (cv->cacheimg_clear)
        cv->cacheimg_clear(cw, 0u);

    *((uint8_t *)cw + ZVL_CACHEIMG_OFF_INIT_DONE) = 1u;
    *((uint8_t *)cw + ZVL_CACHEIMG_OFF_INIT_FLAG2) = 1u;

    /* Prefer Sony's exported GRM_bitmapGetRowPixelCount; never dereference bmp vtable
     * when the exported C API already supplies a valid row pixel count. */
    cv_trace(cv, "O09", (uint32_t)(uintptr_t)cv->grm_row_pixels, (uint32_t)(uintptr_t)bmp);
    int16_t pitch = 0;
    uint16_t row_px = 0;
    bool have_row_px = (cv->grm_row_pixels && cv->grm_row_pixels(bmp, &row_px) == 0 && row_px >= ZVL_SCREEN_W);
    if (have_row_px) {
        pitch = (int16_t)((int32_t)row_px * 2);
    } else {
        pitch = detect_bmp_pitch(bmp);
    }
    cv_trace(cv, "O10", (uint32_t)have_row_px, (uint32_t)(uint16_t)pitch);
    if (pitch < (int16_t)(ZVL_SCREEN_W * 2) || pitch > (int16_t)(ZVL_SCREEN_W * 4) || (pitch & 1) != 0) {
        cv->canvas_failed = true;
        return -1;
    }

    /* Clear full 640x480 bitmap once to transparent using the validated pitch. */
    void *bits = 0;
    cv_trace(cv, "O11", (uint32_t)(uintptr_t)cv->grm_lock_bits, (uint32_t)(uint16_t)pitch);
    if (cv->grm_lock_bits(bmp, -1, &bits) != 0 || !bits) {
        cv->canvas_failed = true;
        return -1;
    }
    for (int32_t y = 0; y < ZVL_SCREEN_H; ++y) {
        volatile uint32_t *row32 = (volatile uint32_t *)((uint8_t *)bits + (uint32_t)y * (uint32_t)pitch);
        for (int32_t x = 0; x < (ZVL_SCREEN_W >> 1); ++x)
            row32[x] = 0u;
    }
    if (cv->grm_unlock_bits(bmp) != 0) {
        cv->canvas_failed = true;
        return -1;
    }

    /* Lazily mmap tile + shadow buffers (2 x 272 x 288 x 2 = 313344 B) */
    cv_trace(cv, "O12", (uint32_t)(uintptr_t)bits, 0u);
    const uint32_t tile_bytes = (uint32_t)ZVL_TILE_W * (uint32_t)ZVL_TILE_H * 2u;
    long mem = cv_mmap_rw(tile_bytes * 2u);
    if ((uint32_t)mem >= (uint32_t)-4095) {
        cv->canvas_failed = true;
        return -1;
    }
    cv->tile_buf   = (uint16_t *)(uintptr_t)mem;
    cv->shadow_buf = cv->tile_buf + tile_bytes / 2u;
    cv->shadow_valid = true;
    /* Optional 153 KiB. The original full renderer remains usable under pressure. */
    long base = cv_mmap_rw(tile_bytes);
    if ((uint32_t)base < (uint32_t)-4095) {
        cv->cache.base = (uint16_t *)(uintptr_t)base;
        zvl_dial_prepare(&cv->cache, cv->tile_buf);
    }

    cv->bmp_obj = bmp;
    cv->gfx_img = gfx_img;
    cv->res_id = rid;
    cv->bmp_pitch = pitch;
    cv_trace(cv, "O13", (uint32_t)mem, rid);
    cv->cacheimg_set_size(cw, 0.0f, 0.0f);
    cv->widget_set_anim(cw, false);
    if (cv->sprite_invalidate) cv->sprite_invalidate(sprite);

    cv->canvas_ready = true;
    cv_trace(cv, "O14", (uint32_t)(uint16_t)pitch, rid);
    return 0;
}

void zvl_canvas_set_visible(ZvlCanvas *cv, bool visible)
{
    if (!cv || !cv->canvas_ready || !cv->overlay_layer) return;
    if (cv->visible == visible) return;
    cv->visible = visible;
    void *cw = cv->canvas_widget;
    if (visible) {
        cv->cacheimg_set_size(cw, (float)ZVL_SCREEN_W, (float)ZVL_SCREEN_H);
        cv->layer_set_active(cv->overlay_layer, true);
        if (cv->layer_move_last) cv->layer_move_last(cv->overlay_layer);
        if (cv->widget_move_last) cv->widget_move_last(cw);
    } else {
        cv->cacheimg_set_size(cw, 0.0f, 0.0f);
        cv->layer_set_active(cv->overlay_layer, false);
    }
    if (cv->sprite_invalidate)
        cv->sprite_invalidate((uint8_t *)cw + ZVL_CACHEIMG_OFF_SPRITE);
}

/* Aligned 32-bit span writer safe for uncached (:uc) VRAM. */
static void write_rgba4444_span(uint16_t *dst_ptr, const uint16_t *src_rgba, int32_t w)
{
    int32_t col = 0;
    if (col < w && (((uintptr_t)(dst_ptr + col) & 3u) != 0u)) {
        *(volatile uint16_t *)(dst_ptr + col) = src_rgba[col];
        ++col;
    }
    volatile uint32_t *dst32 = (volatile uint32_t *)(dst_ptr + col);
    int32_t pairs = (w - col) >> 1;
    const uint16_t *sp = src_rgba + col;
    for (int32_t i = 0; i < pairs; ++i)
        dst32[i] = (uint32_t)sp[i * 2] | ((uint32_t)sp[i * 2 + 1] << 16);
    col += pairs * 2;
    if (col < w)
        *(volatile uint16_t *)(dst_ptr + col) = src_rgba[col];
}

bool zvl_canvas_blit_tile(ZvlCanvas *cv, const uint16_t *tile_rgba4444)
{
    if (!cv || !cv->canvas_ready || !cv->bmp_obj || !tile_rgba4444) return false;
    const int16_t pitch = cv->bmp_pitch;
    if (pitch < (int16_t)(ZVL_SCREEN_W * 2) || (pitch & 1) != 0) return false;
    void *bits = 0;
    if (cv->grm_lock_bits(cv->bmp_obj, -1, &bits) != 0 || !bits) return false;

    for (int32_t row = 0; row < ZVL_TILE_H; ++row) {
        const uint16_t *src = tile_rgba4444 + row * ZVL_TILE_W;
        uint16_t *dst = (uint16_t *)((uint8_t *)bits + (uint32_t)(ZVL_TILE_Y + row) * (uint32_t)pitch)
                        + ZVL_TILE_X;
        if (cv->shadow_valid && cv->shadow_buf) {
            uint16_t *sh = cv->shadow_buf + row * ZVL_TILE_W;
            uint32_t mask = cv->cache.base ? cv->cache.dirty[row / 16] :
                            (1u << (ZVL_TILE_W / 16)) - 1u;
            while (mask) {
                int32_t col = __builtin_ctz(mask) * 16;
                int32_t end = col;
                do {
                    mask &= mask - 1u;
                    end += 16;
                } while (mask & (1u << (end / 16)));
                while (col < end) {
                    while (col < end && src[col] == sh[col]) ++col;
                    if (col >= end) break;
                    int32_t l = col++;
                    while (col < end) {
                        if (src[col] != sh[col]) {
                            ++col;
                        } else if (col + 1 < end && src[col + 1] != sh[col + 1]) {
                            col += 2;
                        } else {
                            break;
                        }
                    }
                    int32_t cnt = col - l;
                    for (int32_t k = 0; k < cnt; ++k) sh[l + k] = src[l + k];
                    write_rgba4444_span(dst + l, src + l, cnt);
                }
            }
        } else {
            write_rgba4444_span(dst, src, ZVL_TILE_W);
            if (cv->shadow_buf)
                for (int x = 0; x < ZVL_TILE_W; ++x)
                    cv->shadow_buf[row * ZVL_TILE_W + x] = src[x];
        }
    }

    cv->shadow_valid = cv->grm_unlock_bits(cv->bmp_obj) == 0;
    if (cv->shadow_valid)
        for (unsigned i = 0; i < ZVL_TILE_H / 16; ++i) cv->cache.dirty[i] = 0;
    return cv->shadow_valid;
}

void zvl_canvas_commit(ZvlCanvas *cv)
{
    if (!cv || !cv->canvas_ready) return;
    void *sprite = (uint8_t *)cv->canvas_widget + ZVL_CACHEIMG_OFF_SPRITE;
    if (cv->gfx_img && cv->gfximg_set_dirty && cv->element_mark_dirty && cv->element_invalidate) {
        cv->gfximg_set_dirty(cv->gfx_img);
        cv->element_mark_dirty(sprite);
        cv->element_invalidate(sprite, 0);
        return;
    }
    if (cv->sprite_set_img) cv->sprite_set_img(sprite, cv->res_id, 0x80u);
    if (cv->sprite_invalidate) cv->sprite_invalidate(sprite);
}

uint32_t zvl_canvas_sprite_mask(const ZvlCanvas *cv)
{
    if (!cv) return 0u;
    return ((cv->sprite_set_img     != 0) ? 1u  : 0u) |
           ((cv->sprite_invalidate  != 0) ? 2u  : 0u) |
           ((cv->element_invalidate != 0) ? 4u  : 0u) |
           ((cv->element_mark_dirty != 0) ? 8u  : 0u) |
           ((cv->gfximg_set_dirty   != 0) ? 16u : 0u);
}
