/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Standalone zvc_zoom_lever.bin runtime:
 * - W/T zoom lever remapping via C4 / Focus Hold virtual slots
 * - Virtual Mode Dial (90 deg/s rotation, half-detent snap, 600 ms settle,
 *   OK confirm, MENU/shutter cancel, pure-C RGBA4444 overlay, FW 2.03 bridge)
 *
 * Adapted from nolan2628/ZVE10-Plugin (GPLv3).
 */
#include "zoom_lever.h"
#include "zl_elf.h"
#include "zl_input.h"
#include "zl_dial.h"
#include "zl_dial_layout.h"
#include "zl_dial_driver.h"
#include "zl_dial_render.h"
#include "zl_canvas.h"
#include "zl_camera_203.h"

extern void *zvl_bound_state(void);

#define ZVL_SUPPRESS_SLOTS       8u
#define ZVL_STILL_COMMIT_IDLE_MS 500u
#define ZVL_LEAVE_WINDOW_MS      10000u
#define ZVL_LEAVE_FIRST_MS       1200u
#define ZVL_LEAVE_RETRY_MS       500u
#define ZVL_POLL_IDLE_MS         80u
#define ZVL_GUARD_HEALTHY_MS     3000u
#define ZVL_GUARD_PATH           "/setting/zvc/zoom_lever.guard"
#define ZVL_DIAG_LOG_PATH        "/setting/zvc/zoom_diag.log"

typedef struct {
    volatile long     tid;
    volatile uint64_t until_ms;
} ZvlSuppressSlot;

typedef struct {
    uint32_t          initialized;
    ZvlHost           host;
    ZvlConfig         cfg;
    ZvlInputState     input;
    ZvlCamera203      cam;
    ZvlCanvas         canvas;
    ZvlDialDriver     driver;
    ZvlDialEventQueue queue;
    ZvlDialCadence    cadence;

    volatile long     key_dispatch_tid;
    volatile uint32_t power_off_seen;
    volatile uint32_t in_anim;
    long              ui_tid;
    ZvlSuppressSlot   suppress[ZVL_SUPPRESS_SLOTS];

    bool              auto_scene_enabled;
    uint64_t          last_poll_ms;
    uint64_t          last_anim_ms;
    uint64_t          boot_ms;
    bool              guard_cleared;
    uint32_t          diag_key_logs;
    int32_t           last_drawn_angle;
    int32_t           last_drawn_phase;
    int32_t           last_drawn_cand;
    int32_t           last_drawn_actual;
    uint8_t           last_drawn_writable;
    bool              drawn_once;

    /* Deferred still-mode view commit (reopens view 0xC3 to update top-left mode icon) */
    int32_t           commit_raw;
    uint64_t          commit_idle_ms;

    /* Leaving iAuto retry state (waits for imaging engine restart) */
    int32_t           leave_raw;
    uint8_t           leave_category;
    int32_t           leave_from;
    uint64_t          leave_ms;
    uint64_t          leave_try_ms;
    uint8_t           leave_tries;
} ZvlRuntimeState;

_Static_assert(sizeof(ZvlRuntimeState) <= ZVL_STATE_BYTES, "ZvlRuntimeState exceeds host budget");

#if defined(__arm__) && !defined(ZVL_HOST_TEST)
static inline long rt_sc3(long n, long a, long b, long c)
{
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    register long r7 __asm__("r7") = n;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
    return r0;
}

static long rt_gettid(void)
{
    return rt_sc3(224, 0, 0, 0); /* __NR_gettid */
}

static uint64_t rt_monotonic_ms(void)
{
    int32_t ts[2] = { 0, 0 };
    if (rt_sc3(263, 1, (long)ts, 0) != 0) return 0ull; /* CLOCK_MONOTONIC */
    return (uint64_t)(uint32_t)ts[0] * 1000ull + (uint64_t)(uint32_t)ts[1] / 1000000ull;
}

static void rt_unlink(const char *path)
{
    (void)rt_sc3(10, (long)path, 0, 0); /* __NR_unlink */
}

#ifdef ZVC_FLIGHT_DIAG
static void zl_hex8(char *out, uint32_t v)
{
    for (int i = 7; i >= 0; --i) {
        unsigned d = v & 0xfu;
        out[i] = (char)(d < 10u ? ('0' + d) : ('a' + d - 10u));
        v >>= 4;
    }
}

static void zl_diag_log(const char *tag, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    int32_t ts[2] = { 0, 0 };
    (void)rt_sc3(263, 1, (long)ts, 0);
    char line[72];
    unsigned n = 0;
    zl_hex8(line + n, (uint32_t)ts[0]); n += 8;
    line[n++] = '.';
    zl_hex8(line + n, (uint32_t)ts[1] >> 12); n += 8;
    line[n++] = ' ';
    for (unsigned i = 0; tag[i] && i < 8; ++i) line[n++] = tag[i];
    const uint32_t vals[4] = { a, b, c, d };
    for (unsigned i = 0; i < 4; ++i) {
        line[n++] = ' ';
        zl_hex8(line + n, vals[i]);
        n += 8;
    }
    line[n++] = '\n';
    long fd = rt_sc3(5, (long)ZVL_DIAG_LOG_PATH, 1 | 0x40 | 0x400, 0600);
    if (fd >= 0) {
        (void)rt_sc3(4, fd, (long)line, (long)n);
        (void)rt_sc3(6, fd, 0, 0);
    }
}
#else
#define zl_diag_log(tag, a, b, c, d) ((void)0)
#endif
#else
static long rt_gettid(void) { return 1; }
static uint64_t rt_monotonic_ms(void) { return 0ull; }
static void rt_unlink(const char *path) { (void)path; }
#define zl_diag_log(tag, a, b, c, d) ((void)0)
#endif

static void rt_zero(void *p, uint32_t n)
{
    uint8_t *b = (uint8_t *)p;
    for (uint32_t i = 0; i < n; ++i) b[i] = 0;
}

static void mark_thread_suppress(ZvlRuntimeState *rt, long tid, bool enable)
{
    uint64_t until = enable ? (rt_monotonic_ms() + 15ull) : 0ull;
    int free_idx = -1;
    for (uint32_t i = 0; i < ZVL_SUPPRESS_SLOTS; ++i) {
        long cur = __atomic_load_n(&rt->suppress[i].tid, __ATOMIC_RELAXED);
        if (cur == tid) {
            __atomic_store_n(&rt->suppress[i].until_ms, until, __ATOMIC_RELEASE);
            if (!enable) __atomic_store_n(&rt->suppress[i].tid, 0L, __ATOMIC_RELEASE);
            return;
        }
        if (cur == 0L && free_idx < 0) free_idx = (int)i;
    }
    if (enable && free_idx >= 0) {
        __atomic_store_n(&rt->suppress[free_idx].until_ms, until, __ATOMIC_RELAXED);
        __atomic_store_n(&rt->suppress[free_idx].tid, tid, __ATOMIC_RELEASE);
    }
}

static bool should_suppress_thread(ZvlRuntimeState *rt, long tid)
{
    uint64_t now = rt_monotonic_ms();
    for (uint32_t i = 0; i < ZVL_SUPPRESS_SLOTS; ++i) {
        if (__atomic_load_n(&rt->suppress[i].tid, __ATOMIC_ACQUIRE) == tid) {
            uint64_t until = __atomic_load_n(&rt->suppress[i].until_ms, __ATOMIC_ACQUIRE);
            if (until && now <= until) return true;
            __atomic_store_n(&rt->suppress[i].until_ms, 0ull, __ATOMIC_RELEASE);
            __atomic_store_n(&rt->suppress[i].tid, 0L, __ATOMIC_RELEASE);
            return false;
        }
    }
    return false;
}

/* ---- Driver camera callbacks (always run on Sony UI main thread) -------- */

static bool drv_read_raw(void *user, int32_t *out_raw)
{
    ZvlRuntimeState *rt = (ZvlRuntimeState *)user;
    uint8_t category = ZVL_DIAL_CATEGORY_UNKNOWN;
    bool iauto = false;
    if (zvl_cam_category_read(&rt->cam, &category) &&
        zvl_cam_iauto_read(&rt->cam, category, &iauto) && iauto) {
        *out_raw = ZVL_EXP_CODE_IAUTO;
        return true;
    }
    if (rt->leave_raw != 0 && rt->leave_category == category) {
        int32_t raw = 0;
        if (zvl_cam_exp_read(&rt->cam, &raw) && raw == rt->leave_raw) {
            rt->leave_raw = 0;
            *out_raw = raw;
            return true;
        }
        return false;
    }
    return zvl_cam_exp_read(&rt->cam, out_raw);
}

static bool drv_apply_raw(void *user, int32_t raw)
{
    ZvlRuntimeState *rt = (ZvlRuntimeState *)user;
    uint8_t category = ZVL_DIAL_CATEGORY_UNKNOWN;
    (void)zvl_cam_category_read(&rt->cam, &category);

    if (raw == ZVL_EXP_CODE_IAUTO) {
        int rc = zvl_cam_auto_commit(&rt->cam, category);
        if (rc >= 0) {
            rt->commit_raw = 0;
            rt->leave_raw = 0;
            zvl_dial_set_apply_timeout(&rt->driver.dial, ZVL_LEAVE_WINDOW_MS);
            return true;
        }
        return false;
    }

    bool iauto = false;
    if ((rt->leave_raw != 0 && rt->leave_category == category) ||
        (zvl_cam_iauto_read(&rt->cam, category, &iauto) && iauto)) {
        int32_t from = 0;
        (void)zvl_cam_exp_read(&rt->cam, &from);
        int rc = zvl_cam_pasm_commit(&rt->cam, category, raw);
        if (rc < 0) return false;
        rt->commit_raw = 0;
        rt->leave_raw = raw;
        rt->leave_category = category;
        rt->leave_from = from;
        rt->leave_ms = rt_monotonic_ms();
        rt->leave_tries = 0u;
        zvl_dial_set_apply_timeout(&rt->driver.dial, ZVL_LEAVE_WINDOW_MS);
        return true;
    }

    if (!zvl_cam_exp_apply(&rt->cam, raw)) return false;
    if (category == ZVL_DIAL_CATEGORY_STILL) {
        rt->commit_raw = raw;
        rt->commit_idle_ms = 0ull;
    }
    return true;
}

static bool drv_read_category(void *user, uint8_t *out_category)
{
    ZvlRuntimeState *rt = (ZvlRuntimeState *)user;
    return zvl_cam_category_read(&rt->cam, out_category);
}

static bool drv_read_pp(void *user, int *out_pp)
{
    ZvlRuntimeState *rt = (ZvlRuntimeState *)user;
    return zvl_cam_pp_read(&rt->cam, out_pp);
}

static bool drv_apply_pp(void *user, int pp)
{
    ZvlRuntimeState *rt = (ZvlRuntimeState *)user;
    return zvl_cam_pp_apply(&rt->cam, pp);
}

static void step_leave_iauto(ZvlRuntimeState *rt, uint64_t now, const ZvlDialEnv *env)
{
    int32_t raw = rt->leave_raw;
    if (!raw) return;
    if (!env->standby || env->category != rt->leave_category) {
        rt->leave_raw = 0;
        return;
    }
    uint64_t elapsed = (now >= rt->leave_ms) ? (now - rt->leave_ms) : 0ull;
    if (elapsed >= ZVL_LEAVE_WINDOW_MS) {
        rt->leave_raw = 0;
        return;
    }
    int32_t before = 0;
    bool readable = zvl_cam_exp_read(&rt->cam, &before);
    if (readable && before == raw && before != rt->leave_from) {
        rt->leave_raw = 0;
        return;
    }
    if (elapsed < ZVL_LEAVE_FIRST_MS) return;
    if (rt->leave_tries > 0u && now >= rt->leave_try_ms &&
        (now - rt->leave_try_ms) < ZVL_LEAVE_RETRY_MS)
        return;
    if (rt->leave_tries < 255u) rt->leave_tries++;
    rt->leave_try_ms = now;
    (void)zvl_cam_exp_apply(&rt->cam, raw);
}

static void step_deferred_still_commit(ZvlRuntimeState *rt, uint64_t now,
                                       const ZvlDialEnv *env, bool dial_busy)
{
    if (!rt->commit_raw) return;
    if (!env->standby || env->category != ZVL_DIAL_CATEGORY_STILL) {
        rt->commit_raw = 0;
        rt->commit_idle_ms = 0ull;
        return;
    }
    if (dial_busy || rt->input.dial_w.down || rt->input.dial_t.down) {
        rt->commit_idle_ms = 0ull;
        return;
    }
    int32_t cur = 0;
    if (!zvl_cam_exp_read(&rt->cam, &cur) || cur != rt->commit_raw)
        return;
    if (rt->commit_idle_ms == 0ull) {
        rt->commit_idle_ms = now;
        return;
    }
    if (now >= rt->commit_idle_ms && (now - rt->commit_idle_ms) >= ZVL_STILL_COMMIT_IDLE_MS) {
        (void)zvl_cam_pasm_commit(&rt->cam, ZVL_DIAL_CATEGORY_STILL, rt->commit_raw);
        rt->commit_raw = 0;
        rt->commit_idle_ms = 0ull;
    }
}

/* ---- Sony UI main-thread frame callback (WidgetBase::onAnimate) --------- */

static void on_animate_trampoline(void *self)
{
    ZvlRuntimeState *rt = (ZvlRuntimeState *)zvl_bound_state();
    if (!rt || !rt->initialized) return;
    if (rt->canvas.orig_on_animate)
        rt->canvas.orig_on_animate(self);

    long tid = rt_gettid();
    if (rt->ui_tid == 0L) rt->ui_tid = tid;
    else if (tid != rt->ui_tid) return;

    if (__atomic_load_n(&rt->power_off_seen, __ATOMIC_ACQUIRE)) {
        if (rt->canvas.ws_fast_active)
            zvl_canvas_set_fast_cadence(&rt->canvas, false);
        if (rt->canvas.visible)
            zvl_canvas_set_visible(&rt->canvas, false);
        return;
    }

    if (!__atomic_compare_exchange_n(&rt->in_anim, &(uint32_t){0u}, 1u, false,
                                     __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        return;

    uint64_t t_start = rt_monotonic_ms();
    if (!rt->guard_cleared) {
        if (rt->boot_ms == 0ull) rt->boot_ms = t_start;
        else if (t_start >= rt->boot_ms && (t_start - rt->boot_ms) >= ZVL_GUARD_HEALTHY_MS) {
            rt_unlink(ZVL_GUARD_PATH);
            rt->guard_cleared = true;
            zl_diag_log("ZL_OK", (uint32_t)tid, (uint32_t)(t_start - rt->boot_ms),
                        (uint32_t)rt->canvas.ticker_ready, (uint32_t)zvl_cam_exp_available(&rt->cam));
        }
    }
    uint64_t interval_ms = (rt->last_anim_ms && t_start >= rt->last_anim_ms)
                           ? (t_start - rt->last_anim_ms) : 33ull;
    rt->last_anim_ms = t_start;

    bool dial_enabled = (rt->input.w_func == ZVL_FUNC_MODE_DIAL ||
                         rt->input.t_func == ZVL_FUNC_MODE_DIAL);
    bool remap_enabled = (rt->input.w_func >= ZVL_FUNC_EXP_FOCUS ||
                          rt->input.t_func >= ZVL_FUNC_EXP_FOCUS);

    bool busy = rt->input.mode_dial_visible ||
                rt->driver.dial.phase != ZVL_DIAL_HIDDEN ||
                zvl_dial_queue_pending(&rt->queue) ||
                rt->input.dial_w.down || rt->input.dial_t.down ||
                rt->commit_raw != 0 || rt->leave_raw != 0;

    if (!dial_enabled && !remap_enabled && !busy) {
        rt->input.mode_dial_ready = false;
        rt->input.mode_dial_visible = false;
        rt->input.mode_dial_applying = false;
        if (rt->canvas.visible) zvl_canvas_set_visible(&rt->canvas, false);
        if (rt->canvas.ws_fast_active) zvl_canvas_set_fast_cadence(&rt->canvas, false);
        __atomic_store_n(&rt->in_anim, 0u, __ATOMIC_RELEASE);
        return;
    }

    /* Rate-limit idle polling to ~12 Hz to keep UI thread overhead near zero. */
    if (!busy && rt->last_poll_ms != 0ull && t_start >= rt->last_poll_ms &&
        (t_start - rt->last_poll_ms) < ZVL_POLL_IDLE_MS) {
        __atomic_store_n(&rt->in_anim, 0u, __ATOMIC_RELEASE);
        return;
    }
    rt->last_poll_ms = t_start;

    ZvlShootState sh;
    zvl_cam_read_shoot_state(&rt->cam, &sh);
    rt->input.playback_active = sh.valid && sh.playback;

    if (!dial_enabled && !busy) {
        rt->input.mode_dial_ready = false;
        __atomic_store_n(&rt->in_anim, 0u, __ATOMIC_RELEASE);
        return;
    }

    /* Enable AUTO detent once Shoot Mode commit bridge is verified on FW 2.03 */
    if (!rt->auto_scene_enabled && zvl_cam_auto_available(&rt->cam)) {
        ZvlDialScene scenes[ZVL_DIAL_MODE_COUNT];
        zvl_dial_default_scenes(scenes);
        scenes[ZVL_DIAL_AUTO].exposure_raw = ZVL_EXP_CODE_IAUTO;
        zvl_dial_driver_set_scenes(&rt->driver, scenes);
        rt->auto_scene_enabled = true;
    }

    uint8_t category = ZVL_DIAL_CATEGORY_UNKNOWN;
    (void)zvl_cam_category_read(&rt->cam, &category);

    ZvlDialEnv env;
    env.enabled     = dial_enabled && zvl_cam_exp_available(&rt->cam);
    env.standby     = sh.valid && !sh.camera_menu && !sh.playback && !sh.recording;
    env.interrupted = !sh.valid || sh.camera_menu || sh.playback || sh.recording;
    env.category    = category;

    step_leave_iauto(rt, t_start, &env);

    ZvlDialStepResult step;
    zvl_dial_driver_step(&rt->driver, &env, &rt->queue, t_start, &step);

    rt->input.mode_dial_ready    = step.ready;
    rt->input.mode_dial_visible  = step.visible;
    rt->input.mode_dial_applying = (rt->driver.dial.phase == ZVL_DIAL_APPLYING);

    bool dial_busy = step.visible || rt->input.mode_dial_applying ||
                     zvl_dial_queue_pending(&rt->queue);
    step_deferred_still_commit(rt, t_start, &env, dial_busy);

    if (step.visible) {
        if (!rt->canvas.canvas_ready && !rt->canvas.canvas_failed) {
            (void)zvl_canvas_ensure_overlay(&rt->canvas);
            zl_diag_log("ZL_CANV", (uint32_t)rt->canvas.canvas_ready,
                        (uint32_t)(uint16_t)rt->canvas.bmp_pitch, rt->canvas.res_id, 0u);
        }
        if (rt->canvas.canvas_ready && rt->canvas.tile_buf) {
            ZvlDialLayout layout;
            if (zvl_dial_layout(&rt->driver.dial, t_start, ZVL_SCREEN_W, ZVL_SCREEN_H, &layout)) {
                bool dirty = !rt->drawn_once ||
                             layout.rotation_mdeg != rt->last_drawn_angle ||
                             (int32_t)rt->driver.dial.phase != rt->last_drawn_phase ||
                             (int32_t)rt->driver.dial.candidate != rt->last_drawn_cand ||
                             (int32_t)rt->driver.dial.actual != rt->last_drawn_actual ||
                             rt->driver.dial.writable != rt->last_drawn_writable;
                if (dirty) {
                    if (zvl_dial_render_tile(&rt->driver.dial, &layout, rt->canvas.tile_buf)) {
                        zvl_canvas_set_visible(&rt->canvas, true);
                        zvl_canvas_blit_tile(&rt->canvas, rt->canvas.tile_buf);
                        zvl_canvas_commit(&rt->canvas);
                        zvl_dial_note_presented(&rt->driver.dial, layout.rotation_mdeg, t_start);
                        rt->last_drawn_angle    = layout.rotation_mdeg;
                        rt->last_drawn_phase    = (int32_t)rt->driver.dial.phase;
                        rt->last_drawn_cand     = (int32_t)rt->driver.dial.candidate;
                        rt->last_drawn_actual   = (int32_t)rt->driver.dial.actual;
                        rt->last_drawn_writable = rt->driver.dial.writable;
                        rt->drawn_once          = true;
                    }
                }
            }
        }
        /* Adaptive 30 -> 60 Hz cadence while actively turning or snapping */
        if (rt->driver.dial.moving || rt->driver.dial.snapping) {
            uint64_t work_ms = rt_monotonic_ms() - t_start;
            zvl_dial_check_cadence(&rt->cadence, interval_ms, work_ms, rt->canvas.ws_fast_active);
            if (rt->cadence.fast != rt->canvas.ws_fast_active)
                zvl_canvas_set_fast_cadence(&rt->canvas, rt->cadence.fast);
        } else {
            rt->cadence = (ZvlDialCadence){0};
            if (rt->canvas.ws_fast_active)
                zvl_canvas_set_fast_cadence(&rt->canvas, false);
        }
    } else {
        rt->drawn_once = false;
        rt->cadence = (ZvlDialCadence){0};
        if (rt->canvas.ws_fast_active)
            zvl_canvas_set_fast_cadence(&rt->canvas, false);
        if (rt->canvas.visible)
            zvl_canvas_set_visible(&rt->canvas, false);
    }

    __atomic_store_n(&rt->in_anim, 0u, __ATOMIC_RELEASE);
}

/* ---- Module exported entry points --------------------------------------- */

static void sync_slots_and_save(ZvlRuntimeState *rt)
{
    ZvlBackupOps bops;
    zvl_cam_backup_ops(&rt->cam, &bops);
    bool cfg_changed = false;
    (void)zvl_sync_vslots(&bops, &rt->cfg, &cfg_changed);
    if (cfg_changed && rt->host.save_config)
        (void)rt->host.save_config(&rt->cfg);
}

__attribute__((visibility("default")))
int zvl_init(const ZvlHost *host, const ZvlConfig *cfg)
{
    ZvlRuntimeState *rt = (ZvlRuntimeState *)zvl_bound_state();
    if (!rt || !host || host->abi != ZVL_ABI || host->state != rt ||
        host->state_bytes < sizeof(ZvlRuntimeState) || !host->libobj_base || !host->view_base)
        return -1;

    rt_zero(rt, (uint32_t)sizeof(*rt));
    rt->host = *host;
    if (cfg && cfg->magic == ZVL_CFG_MAGIC && cfg->version == ZVL_CFG_VERSION) {
        rt->cfg = *cfg;
    } else {
        rt->cfg.magic = ZVL_CFG_MAGIC;
        rt->cfg.version = ZVL_CFG_VERSION;
    }

    zvl_input_init(&rt->input);
    zvl_input_apply_config(&rt->input, &rt->cfg);
    zvl_dial_queue_init(&rt->queue);
    zvl_cam_init(&rt->cam, host->libobj_base, host->view_base, host->libbackup_base);

    ZvlDialDriverOps ops;
    ops.read_raw      = drv_read_raw;
    ops.apply_raw     = drv_apply_raw;
    ops.read_pp       = drv_read_pp;
    ops.apply_pp      = drv_apply_pp;
    ops.read_category = drv_read_category;
    ops.user          = rt;
    zvl_dial_driver_init(&rt->driver, &ops);

    /* Attach UI frame ticker on Sony UI thread (caller is zvc_sd_product_entry / redraw) */
    (void)zvl_canvas_ensure_ticker(&rt->canvas, host->libobj_base, on_animate_trampoline);
    rt->boot_ms = rt_monotonic_ms();
    zl_diag_log("ZL_INIT", host->libobj_base, host->view_base, host->libbackup_base,
                ((uint32_t)rt->cfg.w_func << 8) | (uint32_t)rt->cfg.t_func);
    zl_diag_log("ZL_CAM", (uint32_t)zvl_cam_exp_available(&rt->cam),
                (uint32_t)zvl_cam_auto_available(&rt->cam),
                (uint32_t)(rt->cam.pp_ctor != 0), (uint32_t)rt->canvas.ticker_ready);

    /* If ticker could not attach, clear guard immediately so we do not falsely trip it */
    if (!rt->canvas.ticker_ready) {
        rt_unlink(ZVL_GUARD_PATH);
        rt->guard_cleared = true;
    }

    /* Sync C4 / Focus Hold virtual slots if remapping is active (or restore leftover slots) */
    sync_slots_and_save(rt);

    rt->initialized = 1u;
    return 1;
}

__attribute__((visibility("default")))
int zvl_apply_config(const ZvlConfig *cfg, ZvlConfig *out_cfg)
{
    ZvlRuntimeState *rt = (ZvlRuntimeState *)zvl_bound_state();
    if (!rt || !rt->initialized || !cfg) return -1;

    /* Preserve bk_written_mask / bk_orig managed by slot sync, update user fields */
    rt->cfg.magic        = ZVL_CFG_MAGIC;
    rt->cfg.version      = ZVL_CFG_VERSION;
    rt->cfg.w_func       = (cfg->w_func < ZVL_FUNC_COUNT) ? cfg->w_func : ZVL_FUNC_STOCK;
    rt->cfg.t_func       = (cfg->t_func < ZVL_FUNC_COUNT) ? cfg->t_func : ZVL_FUNC_STOCK;
    rt->cfg.dial_reverse = cfg->dial_reverse ? 1u : 0u;

    zvl_input_apply_config(&rt->input, &rt->cfg);
    ZvlBackupOps bops;
    zvl_cam_backup_ops(&rt->cam, &bops);
    bool dummy = false;
    (void)zvl_sync_vslots(&bops, &rt->cfg, &dummy);

    /* Ensure ticker is mounted if first enabled after boot */
    if (!rt->canvas.ticker_ready && !rt->canvas.ticker_failed)
        (void)zvl_canvas_ensure_ticker(&rt->canvas, rt->host.libobj_base, on_animate_trampoline);

    if (out_cfg) *out_cfg = rt->cfg;
    return 0;
}

static int dispatch_common(bool is_snd, void *real_fn, int dev, ZvlInfraEvent *ev)
{
    ZvlRuntimeState *rt = (ZvlRuntimeState *)zvl_bound_state();
    if (!rt || !rt->initialized || !ev || __atomic_load_n(&rt->power_off_seen, __ATOMIC_ACQUIRE)) {
        if (!real_fn) return 0;
        return is_snd ? ((int (*)(ZvlInfraEvent *))real_fn)(ev)
                      : ((int (*)(int, ZvlInfraEvent *))real_fn)(dev, ev);
    }

    long tid = rt_gettid();
    if (!__atomic_compare_exchange_n(&rt->key_dispatch_tid, &(long){0L}, tid, false,
                                     __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        if (!real_fn) return 0;
        return is_snd ? ((int (*)(ZvlInfraEvent *))real_fn)(ev)
                      : ((int (*)(int, ZvlInfraEvent *))real_fn)(dev, ev);
    }

    uint32_t keycode = ev->w0;
    bool is_press = (ev->w2 != 0u);
    uint64_t now = rt_monotonic_ms();
    uint32_t act = zvl_input_process_key(&rt->input, keycode, is_press);

    if (act & ZVL_ACT_POWER_OFF) {
        __atomic_store_n(&rt->power_off_seen, 1u, __ATOMIC_RELEASE);
    }
    if (act & (ZVL_ACT_MODE_DIAL_W | ZVL_ACT_MODE_DIAL_T)) {
        int dir = (act & ZVL_ACT_MODE_DIAL_W) ? -1 : 1;
        (void)zvl_dial_queue_rocker(&rt->queue, dir, is_press, now);
    }
    if (act & ZVL_ACT_MODE_DIAL_CONFIRM)
        (void)zvl_dial_queue_push(&rt->queue, ZVL_DIAL_EV_CONFIRM, now);
    if (act & ZVL_ACT_MODE_DIAL_CANCEL)
        (void)zvl_dial_queue_push(&rt->queue, ZVL_DIAL_EV_CANCEL, now);

    uint32_t remap_kc = 0u;
    if (act & (ZVL_ACT_ZOOM_W_REMAP | ZVL_ACT_ZOOM_T_REMAP)) {
        bool is_w = (act & ZVL_ACT_ZOOM_W_REMAP) != 0u;
        remap_kc = zvl_input_remap_keycode(&rt->input, is_w);
    }
    if (act != ZVL_ACT_NONE && rt->diag_key_logs < 64u) {
        rt->diag_key_logs++;
        zl_diag_log("ZL_KEY", keycode, (uint32_t)is_press, act, remap_kc);
    }
    bool consumed = (act & ZVL_ACT_CONSUME_SYS) != 0u;
    bool suppress = consumed && (remap_kc == 0u);
    mark_thread_suppress(rt, tid, suppress);

    int ret = 0;
    if (suppress) {
        ret = 0;
    } else if (remap_kc != 0u) {
        ZvlInfraEvent remapped = *ev;
        remapped.w0 = remap_kc;
        if (real_fn) {
            ret = is_snd ? ((int (*)(ZvlInfraEvent *))real_fn)(&remapped)
                         : ((int (*)(int, ZvlInfraEvent *))real_fn)(dev, &remapped);
        }
    } else if (real_fn) {
        ret = is_snd ? ((int (*)(ZvlInfraEvent *))real_fn)(ev)
                     : ((int (*)(int, ZvlInfraEvent *))real_fn)(dev, ev);
    }

    __atomic_store_n(&rt->key_dispatch_tid, 0L, __ATOMIC_RELEASE);
    return ret;
}

__attribute__((visibility("default")))
int zvl_on_snd(int (*real_fn)(ZvlInfraEvent *), ZvlInfraEvent *ev)
{
    return dispatch_common(true, (void *)real_fn, 0, ev);
}

__attribute__((visibility("default")))
int zvl_on_cb(int (*real_fn)(int, ZvlInfraEvent *), int dev, ZvlInfraEvent *ev)
{
    return dispatch_common(false, (void *)real_fn, dev, ev);
}

__attribute__((visibility("default")))
void *zvl_on_create(void *(*real_fn)(void *, unsigned long, unsigned char),
                    void *self, unsigned long ev_id, unsigned char flag)
{
    ZvlRuntimeState *rt = (ZvlRuntimeState *)zvl_bound_state();
    if (!rt || !rt->initialized || __atomic_load_n(&rt->power_off_seen, __ATOMIC_ACQUIRE))
        return real_fn ? real_fn(self, ev_id, flag) : 0;

    uint32_t ev32 = (uint32_t)ev_id;
    if (zvl_is_power_event(ev32)) {
        __atomic_store_n(&rt->power_off_seen, 1u, __ATOMIC_RELEASE);
        return real_fn ? real_fn(self, ev_id, flag) : 0;
    }

    uint32_t base = ev32 & 0xFFFFFFF0u;
    bool dial_key = (base == ZVL_KEY_ENTER && rt->input.enter_owned) ||
                    (base == ZVL_KEY_MENU && rt->input.menu_owned) ||
                    ((rt->input.mode_dial_visible || rt->input.mode_dial_applying) &&
                     (base == ZVL_KEY_ENTER || base == ZVL_KEY_MENU)) ||
                    (rt->input.mode_dial_visible && zvl_is_shutter_event(ev32));
    if (!dial_key && should_suppress_thread(rt, rt_gettid()))
        return 0;

    uint32_t act = ZVL_ACT_NONE;
    bool drop = zvl_input_filter_create_event(&rt->input, ev32, &act);
    if (act != ZVL_ACT_NONE) {
        uint64_t now = rt_monotonic_ms();
        if (act & ZVL_ACT_MODE_DIAL_CONFIRM)
            (void)zvl_dial_queue_push(&rt->queue, ZVL_DIAL_EV_CONFIRM, now);
        if (act & ZVL_ACT_MODE_DIAL_CANCEL)
            (void)zvl_dial_queue_push(&rt->queue, ZVL_DIAL_EV_CANCEL, now);
    }
    if (drop) return 0;
    return real_fn ? real_fn(self, ev_id, flag) : 0;
}

__attribute__((visibility("default")))
const char *zvl_func_name(uint32_t func, int lang)
{
    int cn = (lang == 7);
    int tw = (lang == 8);
    switch (func) {
    case ZVL_FUNC_STOCK:           return cn ? "原厂默认(变焦)" : tw ? "原廠預設(變焦)" : "Stock (Zoom)";
    case ZVL_FUNC_MODE_DIAL:       return cn ? "虚拟模式拨盘"   : tw ? "虛擬模式撥盤"   : "Virtual Mode Dial";
    case ZVL_FUNC_DISABLE:         return cn ? "禁用变焦拨杆"   : tw ? "停用變焦撥桿"   : "Disable Lever";
    case ZVL_FUNC_EXP_FOCUS:       return cn ? "放大对焦"       : tw ? "放大對焦"       : "Focus Magnifier";
    case ZVL_FUNC_WB:              return cn ? "白平衡"         : tw ? "白平衡"         : "White Balance";
    case ZVL_FUNC_AEL:             return cn ? "AE锁定"         : tw ? "AE鎖定"         : "AEL Toggle";
    case ZVL_FUNC_AF_MF:           return cn ? "AF/MF切换"      : tw ? "AF/MF切換"      : "AF/MF Toggle";
    case ZVL_FUNC_PEAKING:         return cn ? "峰值"           : tw ? "峰值"           : "Peaking";
    case ZVL_FUNC_ZEBRA:           return cn ? "斑马纹"         : tw ? "斑馬紋"         : "Zebra";
    case ZVL_FUNC_ISO:             return cn ? "ISO感光度"      : tw ? "ISO感光度"      : "ISO";
    case ZVL_FUNC_EXP_COMP:        return cn ? "曝光补偿"       : tw ? "曝光補償"       : "Exposure Comp";
    case ZVL_FUNC_METERING:        return cn ? "测光模式"       : tw ? "測光模式"       : "Metering Mode";
    case ZVL_FUNC_DRIVE_MODE:      return cn ? "驱动模式"       : tw ? "驅動模式"       : "Drive Mode";
    case ZVL_FUNC_CREATIVE_STYLE:  return cn ? "创意风格"       : tw ? "創意風格"       : "Creative Style";
    case ZVL_FUNC_PICTURE_PROFILE: return cn ? "图像配置文件"   : tw ? "影像設定檔"     : "Picture Profile";
    case ZVL_FUNC_FOCUS_MODE:      return cn ? "对焦模式"       : tw ? "對焦模式"       : "Focus Mode";
    case ZVL_FUNC_FOCUS_AREA:      return cn ? "对焦区域"       : tw ? "對焦區域"       : "Focus Area";
    case ZVL_FUNC_FACE_DETECT:     return cn ? "人脸检测"       : tw ? "人臉偵測"       : "Face Detect";
    case ZVL_FUNC_LOCK_ON_AF:      return cn ? "对象跟踪"       : tw ? "物件追蹤"       : "Lock-on AF";
    case 100u:                     return cn ? "W 端: "         : tw ? "W 端: "         : "W: ";
    case 101u:                     return cn ? "T 端: "         : tw ? "T 端: "         : "T: ";
    case 102u:                     return cn ? "拨盘转向: "     : tw ? "撥盤轉向: "     : "Dial Dir: ";
    case 103u:                     return cn ? "默认(W逆/T顺)"  : tw ? "預設(W逆/T順)"  : "Normal (W-/T+)";
    case 104u:                     return cn ? "反转(W顺/T逆)"  : tw ? "反轉(W順/T逆)"  : "Rev (W+/T-)";
    default:                       return "--";
    }
}
