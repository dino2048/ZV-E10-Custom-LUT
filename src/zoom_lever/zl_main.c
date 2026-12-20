/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Standalone zvc_zoom_lever.bin runtime (FW 2.03 virtual mode dial):
 * - Phase 1 (-DZVL_STAGE_PROBE): 100% read-only diagnostic probe (zero hooks, zero writes).
 * - Full runtime:
 *   - Legacy C4 slot recovery (new W/T shortcuts use native FuncEvents via zvc_menu_touch.bin)
 *   - Virtual Mode Dial (adjustable rotation, half-detent snap, configurable settle, OK confirm,
 *     MENU/shutter cancel, pure-C RGBA4444 overlay, FW 2.03 bridge, 30 Hz stock cadence)
 *   - Strict guard clearance (real repeated frames + verified unlink)
 *   - Exact key/edge filtering (shutter & power always pass; Suspend-to-RAM quiet window)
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

#define ZVL_STILL_COMMIT_IDLE_MS 500u
#define ZVL_LEAVE_WINDOW_MS      10000u
#define ZVL_LEAVE_FIRST_MS       1200u
#define ZVL_LEAVE_RETRY_MS       500u
#define ZVL_POLL_IDLE_MS         80u
#define ZVL_GUARD_HEALTHY_MS     3000u
#define ZVL_GUARD_MIN_FRAMES     30u
#define ZVL_POWER_QUIET_MS       1000u
/* Restrict Virtual Mode Dial to Photo (Still) mode by default so Video/S&Q keep stock zoom. */
#ifndef ZVL_DIAL_STILL_ONLY
#define ZVL_DIAL_STILL_ONLY      1
#endif
#define ZVL_GUARD_PATH           "/setting/zvc/zoom_lever.guard"
#define ZVL_DIAG_LOG_PATH        "/setting/zvc/zoom_diag.log"
#if defined(ZVC_FLIGHT_DIAG) && defined(__arm__) && !defined(ZVL_HOST_TEST)
#define ZVL_FRAME_TRACE 1
#define TRACE_ROWS 112u
#define TRACE_REPORTS 6u
#define TRACE_WIDTH 74u  /* marker + nine hex words + newline */
#endif
#define ZVL_PROBE_LOG_PATH       "/setting/zvc/zoom_probe.log"
#define ZVL_STAGE2_LOG_PATH      "/setting/zvc/zoom_stage2.log"
#define ZVL_STAGE3_LOG_PATH      "/setting/zvc/zoom_stage3.log"

#ifdef ZVL_STAGE_PASSTHROUGH
#define ZVL_PT_MAX_CB            8u
#define ZVL_PT_MAX_SAMPLES       32u
typedef struct {
    uint32_t kind;   /* 0=snd, 1..8=cb slot+1, 9=create */
    uint32_t code;   /* ev->w0 or ev_id */
    uint32_t val;    /* ev->w2 or flag */
} ZvlPtSample;
#endif

typedef struct {
    uint32_t          initialized;
    ZvlHost           host;
    ZvlConfig         cfg;
    ZvlInputState     input;
    ZvlCamera203      cam;
    ZvlCanvas         canvas;
    ZvlDialDriver     driver;
    ZvlDialEventQueue queue;

    volatile long     key_dispatch_tid;
    volatile uint32_t power_quiet_until_ms;
    volatile uint32_t in_anim;
    long              ui_tid;

    bool              auto_scene_enabled;
    uint64_t          last_poll_ms;
    uint64_t          first_anim_ms;
    uint32_t          anim_frames;
    bool              guard_cleared;
    int32_t           last_drawn_angle;
    int32_t           last_drawn_phase;
    int32_t           last_drawn_cand;
    int32_t           last_drawn_actual;
    uint8_t           last_drawn_writable;
    bool              drawn_once;
#ifdef ZVL_FRAME_TRACE
    struct {
        uint32_t count, last_entry, first, init, reports, submitted, failures, first_wait;
        char rows[TRACE_ROWS + 1][TRACE_WIDTH];
    } perf;
#endif

    /* Deferred still-mode view commit (bound to driver generation) */
    int32_t           commit_raw;
    uint32_t          commit_gen;
    uint64_t          commit_idle_ms;

    /* Leaving iAuto retry state (bound to driver generation) */
    int32_t           leave_raw;
    uint32_t          leave_gen;
    uint8_t           leave_category;
    int32_t           leave_from;
    uint64_t          leave_ms;
    uint64_t          leave_try_ms;
    uint8_t           leave_tries;
#ifdef ZVL_STAGE_PASSTHROUGH
    uint64_t          pt_init_ms;
    uint64_t          pt_last_flush_ms;
    uint32_t          pt_last_total;
    uint32_t          pt_snd_cnt;
    uint32_t          pt_create_cnt;
    uint32_t          pt_cb_fn[ZVL_PT_MAX_CB];
    uint32_t          pt_cb_cnt[ZVL_PT_MAX_CB];
    uint32_t          pt_sample_cnt;
    ZvlPtSample       pt_samples[ZVL_PT_MAX_SAMPLES];
    volatile uint32_t pt_flushing;
    uint32_t          pt_flush_seq;
    uint32_t          pt_guard_cleared;
#endif
#ifdef ZVL_STAGE_DIAL_DRYRUN
    uint32_t          dry_seq;
    uint32_t          dry_blits;
    uint32_t          dry_last_flushed_blits;
    uint64_t          dry_last_flush_ms;
    uint32_t          dry_raw_cnt;
    int32_t           dry_last_raw;
    uint32_t          dry_pp_cnt;
    int32_t           dry_last_pp;
    bool              dry_seen_live_exp;
    bool              dry_seen_canvas;
#endif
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

/* Unlink path and verify it is actually gone (-ENOENT == -2). */
static bool rt_unlink_verified(const char *path)
{
    if (rt_sc3(10, (long)path, 0, 0) != 0)
        return false;
    long fd = rt_sc3(5, (long)path, 0x20000 | 0x800, 0); /* O_NOFOLLOW | O_NONBLOCK */
    if (fd >= 0) {
        (void)rt_sc3(6, fd, 0, 0);
        return false;
    }
    return fd == -2;
}

static void zl_hex8(char *out, uint32_t v)
{
    for (int i = 7; i >= 0; --i) {
        unsigned d = v & 0xfu;
        out[i] = (char)(d < 10u ? ('0' + d) : ('a' + d - 10u));
        v >>= 4;
    }
}

#if defined(ZVC_FLIGHT_DIAG) || defined(ZVL_STAGE_PROBE) || defined(ZVL_STAGE_PASSTHROUGH) || defined(ZVL_STAGE_DIAL_DRYRUN)
static void zl_write_str(long fd, const char *s)
{
    uint32_t n = 0;
    while (s[n]) ++n;
    if (n) (void)rt_sc3(4, fd, (long)s, (long)n);
}

static void zl_write_hex32(long fd, uint32_t v)
{
    char b[8];
    zl_hex8(b, v);
    (void)rt_sc3(4, fd, (long)b, 8);
}

static void zl_write_hex_bytes(long fd, const uint8_t *p, uint32_t n)
{
    char b[2];
    for (uint32_t i = 0; i < n; ++i) {
        unsigned hi = (p[i] >> 4) & 0xfu;
        unsigned lo = p[i] & 0xfu;
        b[0] = (char)(hi < 10u ? ('0' + hi) : ('a' + hi - 10u));
        b[1] = (char)(lo < 10u ? ('0' + lo) : ('a' + lo - 10u));
        (void)rt_sc3(4, fd, (long)b, 2);
    }
}
#endif

#ifdef ZVC_FLIGHT_DIAG
static void diag_append(const char *buf, unsigned size)
{
    long fd = rt_sc3(5, (long)ZVL_DIAG_LOG_PATH, 1 | 0x40 | 0x400, 0600);
    if (fd >= 0) {
        (void)rt_sc3(4, fd, (long)buf, (long)size);
        (void)rt_sc3(6, fd, 0, 0);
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
    diag_append(line, n);
}
#else
#define zl_diag_log(tag, a, b, c, d) ((void)0)
#endif
#else
static long rt_gettid(void) { return 1; }
static uint64_t rt_monotonic_ms(void) { return 0ull; }
static bool rt_unlink_verified(const char *path) { (void)path; return true; }
#define zl_diag_log(tag, a, b, c, d) ((void)0)
#endif

static void rt_zero(void *p, uint32_t n)
{
    uint8_t *b = (uint8_t *)p;
    for (uint32_t i = 0; i < n; ++i) b[i] = 0;
}

/* Brief non-latching quiet window on power switch events so shutdown is never
 * interfered with while suspend-to-RAM wake (power switch OFF->ON) resumes cleanly. */
static void rt_note_power_event(ZvlRuntimeState *rt, uint64_t now)
{
    uint32_t until = (uint32_t)now + ZVL_POWER_QUIET_MS;
    if (until == 0u) until = 1u;
    __atomic_store_n(&rt->power_quiet_until_ms, until, __ATOMIC_RELEASE);
    (void)zvl_dial_queue_push(&rt->queue, ZVL_DIAL_EV_CANCEL, now);
    rt_zero(&rt->input.dial_w, (uint32_t)sizeof(rt->input.dial_w));
    rt_zero(&rt->input.dial_t, (uint32_t)sizeof(rt->input.dial_t));
    rt->input.zoom_w_is_down = false;
    rt->input.zoom_t_is_down = false;
    rt->input.enter_owned = false;
    rt->input.menu_owned = false;
}

static bool rt_in_power_quiet(ZvlRuntimeState *rt, uint64_t now)
{
    uint32_t until = __atomic_load_n(&rt->power_quiet_until_ms, __ATOMIC_ACQUIRE);
    if (until == 0u) return false;
    if ((int32_t)(until - (uint32_t)now) > 0) return true;
    __atomic_store_n(&rt->power_quiet_until_ms, 0u, __ATOMIC_RELEASE);
    return false;
}

/* ---- Phase 1 Read-Only Diagnostic Probe (zero hooks, zero writes) ------- */
#if defined(ZVL_STAGE_PROBE) && defined(__arm__) && !defined(ZVL_HOST_TEST)
/* Pure PC-relative switch helper (avoids pointer table in .data.rel.ro for PIC). */
static const char *probe_input_sym_name(uint32_t i)
{
    switch (i) {
    case 0u: return "snd_InfraInputEvent_to_InputServant";
    case 1u: return "_ZN12InputService14callback_panelEiP16_InfraInputEvent";
    case 2u: return "_ZN12InputService15callback_directEiP16_InfraInputEvent";
    case 3u: return "_ZN12InputService16callback_convertEiP16_InfraInputEvent";
    case 4u: return "_ZN12InputService53callback_direct_not_user_operation_and_not_reload_mssEiP16_InfraInputEvent";
    case 5u: return "_ZN12InputService20callback_convert_capEiP16_InfraInputEvent";
    case 6u: return "_ZN12InputService26callback_convert_focus_magEiP16_InfraInputEvent";
    case 7u: return "_ZN12InputService11createEventEmh";
    default: return "";
    }
}

static void run_readonly_probe(ZvlRuntimeState *rt, const ZvlHost *host)
{
    long fd = rt_sc3(5, (long)ZVL_PROBE_LOG_PATH, 1 | 0x40 | 0x400, 0600);
    if (fd < 0) return;

    zl_write_str(fd, "=== ZVL_PROBE_START ts=");
    zl_write_hex32(fd, (uint32_t)rt_monotonic_ms());
    zl_write_str(fd, " libobj=");
    zl_write_hex32(fd, host->libobj_base);
    zl_write_str(fd, " view=");
    zl_write_hex32(fd, host->view_base);
    zl_write_str(fd, " libbk=");
    zl_write_hex32(fd, host->libbackup_base);
    zl_write_str(fd, " ===\n");

    for (uint32_t i = 0; i < 8u; ++i) {
        uintptr_t base = 0u;
        char soname[40];
        uintptr_t sym = zvl_find_sym_in_maps(probe_input_sym_name(i), &base, soname, (uint32_t)sizeof(soname));
        zl_write_str(fd, "INP[");
        char idx_c = (char)('0' + i);
        (void)rt_sc3(4, fd, (long)&idx_c, 1);
        zl_write_str(fd, "] ");
        zl_write_str(fd, soname[0] ? soname : "NOT_FOUND");
        zl_write_str(fd, " va=");
        zl_write_hex32(fd, (uint32_t)sym);
        zl_write_str(fd, " off=");
        zl_write_hex32(fd, (sym && base && sym >= base) ? (uint32_t)(sym - base) : 0u);
        if (sym) {
            zl_write_str(fd, " bytes=");
            zl_write_hex_bytes(fd, (const uint8_t *)(sym & ~(uintptr_t)1u), 16u);
        }
        zl_write_str(fd, "\n");
    }

    /* Probe WidgetBase::onAnimate & unexported sprite helper bytes (read-only) */
    uintptr_t on_anim = zvl_elf_find_sym(host->libobj_base, "_ZN2ux6wgtsys10WidgetBase9onAnimateEv");
    zl_write_str(fd, "UI onAnimate=");
    zl_write_hex32(fd, (uint32_t)on_anim);
    zl_write_str(fd, "\n");
    static const uint32_t k_spr_offs[5] = {
        ZVL_OFF_SPRITE_SET_IMG,
        ZVL_OFF_SPRITE_INVALIDATE,
        ZVL_OFF_ELEMENT_INVALIDATE,
        ZVL_OFF_ELEMENT_MARK_DIRTY,
        ZVL_OFF_GFXIMG_SET_DIRTY,
    };
    for (uint32_t i = 0; i < 5u; ++i) {
        uintptr_t p = (uintptr_t)host->libobj_base + (k_spr_offs[i] & ~1u);
        zl_write_str(fd, "SPR[");
        char idx_c = (char)('0' + i);
        (void)rt_sc3(4, fd, (long)&idx_c, 1);
        zl_write_str(fd, "] off=");
        zl_write_hex32(fd, k_spr_offs[i]);
        zl_write_str(fd, " bytes=");
        zl_write_hex_bytes(fd, (const uint8_t *)p, 16u);
        zl_write_str(fd, "\n");
    }

    /* Probe camera bridge & Backup ops (strictly read-only calls) */
    zvl_cam_init(&rt->cam, host->libobj_base, host->view_base, host->libbackup_base);
    zl_write_str(fd, "CAM exp=");
    zl_write_hex32(fd, (uint32_t)zvl_cam_exp_available(&rt->cam));
    zl_write_str(fd, " auto=");
    zl_write_hex32(fd, (uint32_t)zvl_cam_auto_available(&rt->cam));
    zl_write_str(fd, " pp=");
    zl_write_hex32(fd, (uint32_t)(rt->cam.pp_ctor != 0));
    zl_write_str(fd, " bk_rd=");
    zl_write_hex32(fd, (uint32_t)(uintptr_t)rt->cam.backup_read);
    zl_write_str(fd, " bk_wr=");
    zl_write_hex32(fd, (uint32_t)(uintptr_t)rt->cam.backup_write);
    zl_write_str(fd, "\n");

    uint32_t c4_s = 0xFFFFFFFFu, c4_m = 0xFFFFFFFFu;
    int rcs = rt->cam.backup_read ? rt->cam.backup_read(ZVL_BKID_C4_STILL, &c4_s) : -1;
    int rcm = rt->cam.backup_read ? rt->cam.backup_read(ZVL_BKID_C4_MOVIE, &c4_m) : -1;
    zl_write_str(fd, "C4 still_rc=");
    zl_write_hex32(fd, (uint32_t)rcs);
    zl_write_str(fd, " val=");
    zl_write_hex32(fd, c4_s);
    zl_write_str(fd, " movie_rc=");
    zl_write_hex32(fd, (uint32_t)rcm);
    zl_write_str(fd, " val=");
    zl_write_hex32(fd, c4_m);
    zl_write_str(fd, "\n");

    uint8_t cat = 0;
    bool iauto = false;
    int32_t raw = 0;
    int pp = -1;
    ZvlShootState sh;
    bool cat_ok = zvl_cam_category_read(&rt->cam, &cat);
    bool iauto_ok = cat_ok && zvl_cam_iauto_read(&rt->cam, cat, &iauto);
    bool raw_ok = zvl_cam_exp_read(&rt->cam, &raw);
    bool pp_ok = zvl_cam_pp_read(&rt->cam, &pp);
    zvl_cam_read_shoot_state(&rt->cam, &sh);
    zl_write_str(fd, "READ cat=");
    zl_write_hex32(fd, cat_ok ? cat : 0xFFu);
    zl_write_str(fd, " iauto=");
    zl_write_hex32(fd, iauto_ok ? (uint32_t)iauto : 0xFFu);
    zl_write_str(fd, " raw=");
    zl_write_hex32(fd, raw_ok ? (uint32_t)raw : 0xFFFFFFFFu);
    zl_write_str(fd, " pp=");
    zl_write_hex32(fd, pp_ok ? (uint32_t)pp : 0xFFFFFFFFu);
    zl_write_str(fd, " sh=");
    zl_write_hex32(fd, ((uint32_t)sh.valid << 4) | ((uint32_t)sh.camera_menu << 3) |
                       ((uint32_t)sh.playback << 2) | ((uint32_t)sh.movie_mode << 1) |
                       (uint32_t)sh.recording);
    zl_write_str(fd, "\n");

    bool cleared = rt_unlink_verified(ZVL_GUARD_PATH);
    zl_write_str(fd, "GUARD_CLEARED=");
    zl_write_hex32(fd, cleared ? 1u : 0u);
    zl_write_str(fd, "\n=== ZVL_PROBE_END ===\n");
    (void)rt_sc3(118, fd, 0, 0); /* fsync */
    (void)rt_sc3(6, fd, 0, 0);
}
#endif

/* ---- Phase 2 Count-Only Passthrough (zero consume/remap/canvas/writes) -- */
#if defined(ZVL_STAGE_PASSTHROUGH) && defined(__arm__) && !defined(ZVL_HOST_TEST)
static uint32_t pt_cb_slot(ZvlRuntimeState *rt, uint32_t fn)
{
    for (uint32_t i = 0; i < ZVL_PT_MAX_CB; ++i) {
        uint32_t cur = __atomic_load_n(&rt->pt_cb_fn[i], __ATOMIC_ACQUIRE);
        if (cur == fn) return i;
        if (cur == 0u) {
            uint32_t expected = 0u;
            if (__atomic_compare_exchange_n(&rt->pt_cb_fn[i], &expected, fn,
                                            false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
                return i;
            if (expected == fn) return i;
        }
    }
    return ZVL_PT_MAX_CB - 1u;
}

static void pt_record_sample(ZvlRuntimeState *rt, uint32_t kind, uint32_t code, uint32_t val)
{
    uint32_t idx = __atomic_fetch_add(&rt->pt_sample_cnt, 1u, __ATOMIC_RELAXED);
    if (idx < ZVL_PT_MAX_SAMPLES) {
        rt->pt_samples[idx].kind = kind;
        rt->pt_samples[idx].code = code;
        rt->pt_samples[idx].val  = val;
    }
}

static uint32_t pt_total_events(const ZvlRuntimeState *rt)
{
    uint32_t total = __atomic_load_n(&rt->pt_snd_cnt, __ATOMIC_RELAXED) +
                     __atomic_load_n(&rt->pt_create_cnt, __ATOMIC_RELAXED);
    for (uint32_t i = 0; i < ZVL_PT_MAX_CB; ++i)
        total += __atomic_load_n(&rt->pt_cb_cnt[i], __ATOMIC_RELAXED);
    return total;
}

static void pt_maybe_flush(ZvlRuntimeState *rt, bool force)
{
    uint64_t now = rt_monotonic_ms();
    uint32_t total = pt_total_events(rt);
    if (!force) {
        bool checkpoint = (total == 1u || total == 5u || total == 10u ||
                           total == 25u || total == 60u || total == 120u);
        bool periodic = (total > rt->pt_last_total) &&
                        (now >= rt->pt_last_flush_ms + 3000ull);
        if (!checkpoint && !periodic)
            return;
    }
    if (__atomic_exchange_n(&rt->pt_flushing, 1u, __ATOMIC_ACQUIRE) != 0u)
        return;

    if (!rt->pt_guard_cleared && total >= 10u && now >= rt->pt_init_ms + ZVL_GUARD_HEALTHY_MS) {
        if (rt_unlink_verified(ZVL_GUARD_PATH))
            rt->pt_guard_cleared = 1u;
    }

    rt->pt_last_flush_ms = now;
    rt->pt_last_total = total;
    rt->pt_flush_seq++;

    long fd = rt_sc3(5, (long)ZVL_STAGE2_LOG_PATH, 1 | 0x40 | 0x200, 0600);
    if (fd >= 0) {
        zl_write_str(fd, "=== ZVL_STAGE2_START seq=");
        zl_write_hex32(fd, rt->pt_flush_seq);
        zl_write_str(fd, " ts=");
        zl_write_hex32(fd, (uint32_t)now);
        zl_write_str(fd, " libobj=");
        zl_write_hex32(fd, rt->host.libobj_base);
        zl_write_str(fd, " view=");
        zl_write_hex32(fd, rt->host.view_base);
        zl_write_str(fd, " ===\nSND cnt=");
        zl_write_hex32(fd, __atomic_load_n(&rt->pt_snd_cnt, __ATOMIC_RELAXED));
        zl_write_str(fd, "\n");
        for (uint32_t i = 0; i < ZVL_PT_MAX_CB; ++i) {
            uint32_t fn = __atomic_load_n(&rt->pt_cb_fn[i], __ATOMIC_ACQUIRE);
            uint32_t c  = __atomic_load_n(&rt->pt_cb_cnt[i], __ATOMIC_RELAXED);
            if (!fn && !c) continue;
            zl_write_str(fd, "CB[");
            char idx_c = (char)('0' + i);
            (void)rt_sc3(4, fd, (long)&idx_c, 1);
            zl_write_str(fd, "] fn=");
            zl_write_hex32(fd, fn);
            zl_write_str(fd, " cnt=");
            zl_write_hex32(fd, c);
            zl_write_str(fd, "\n");
        }
        zl_write_str(fd, "CREATE cnt=");
        zl_write_hex32(fd, __atomic_load_n(&rt->pt_create_cnt, __ATOMIC_RELAXED));
        zl_write_str(fd, "\nSAMPLES total=");
        uint32_t sc = __atomic_load_n(&rt->pt_sample_cnt, __ATOMIC_RELAXED);
        zl_write_hex32(fd, sc);
        zl_write_str(fd, "\n");
        uint32_t shown = (sc < ZVL_PT_MAX_SAMPLES) ? sc : ZVL_PT_MAX_SAMPLES;
        for (uint32_t i = 0; i < shown; ++i) {
            char hdr[6] = { 'S', '[', (char)('0' + (i / 10u)), (char)('0' + (i % 10u)), ']', ' ' };
            (void)rt_sc3(4, fd, (long)hdr, 6);
            zl_write_str(fd, "k=");
            zl_write_hex32(fd, rt->pt_samples[i].kind);
            zl_write_str(fd, " c=");
            zl_write_hex32(fd, rt->pt_samples[i].code);
            zl_write_str(fd, " v=");
            zl_write_hex32(fd, rt->pt_samples[i].val);
            zl_write_str(fd, "\n");
        }
        zl_write_str(fd, "GUARD_CLEARED=");
        zl_write_hex32(fd, rt->pt_guard_cleared);
        zl_write_str(fd, "\n=== ZVL_STAGE2_END ===\n");
        (void)rt_sc3(118, fd, 0, 0);
        (void)rt_sc3(6, fd, 0, 0);
    }
    __atomic_store_n(&rt->pt_flushing, 0u, __ATOMIC_RELEASE);
}
#endif

/* ---- Phase 3 Virtual Mode Dial Dry-Run Snapshot (zero camera writes) ---- */
#if defined(ZVL_STAGE_DIAL_DRYRUN) && defined(__arm__) && !defined(ZVL_HOST_TEST)
static void dry_trace(ZvlRuntimeState *rt, const char *tag, uint32_t a, uint32_t b)
{
    if (!rt || rt->canvas.trace_lines >= 48u) return;
    rt->canvas.trace_lines++;
    char line[32];
    unsigned n = 0;
    for (unsigned i = 0; tag[i] && i < 6u; ++i) line[n++] = tag[i];
    line[n++] = ' ';
    zl_hex8(line + n, a); n += 8;
    line[n++] = ' ';
    zl_hex8(line + n, b); n += 8;
    line[n++] = '\n';
    long fd = rt_sc3(5, (long)"/setting/zvc/zoom_stage3_trace.log", 1 | 0x40 | 0x400, 0600);
    if (fd >= 0) {
        (void)rt_sc3(4, fd, (long)line, (long)n);
        (void)rt_sc3(118, fd, 0, 0);
        (void)rt_sc3(6, fd, 0, 0);
    }
}

static void dry_flush_log(ZvlRuntimeState *rt, uint64_t now)
{
    rt->dry_seq++;
    rt->dry_last_flush_ms = now;
    rt->dry_last_flushed_blits = rt->dry_blits;

    uint8_t cat = 0;
    bool iauto = false;
    int32_t raw = 0;
    int pp = -1;
    ZvlShootState sh;
    bool cat_ok = zvl_cam_category_read(&rt->cam, &cat);
    bool iauto_ok = cat_ok && zvl_cam_iauto_read(&rt->cam, cat, &iauto);
    bool exp_ok = zvl_cam_exp_read(&rt->cam, &raw);
    bool pp_ok = zvl_cam_pp_read(&rt->cam, &pp);
    zvl_cam_read_shoot_state(&rt->cam, &sh);
    uint32_t sh_bits = ((uint32_t)sh.valid << 4) | ((uint32_t)sh.camera_menu << 3) |
                       ((uint32_t)sh.playback << 2) | ((uint32_t)sh.movie_mode << 1) |
                       (uint32_t)sh.recording;

    long fd = rt_sc3(5, (long)ZVL_STAGE3_LOG_PATH, 1 | 0x40 | 0x200, 0600);
    if (fd < 0) return;
    zl_write_str(fd, "=== ZVL_STAGE3_START seq=");
    zl_write_hex32(fd, rt->dry_seq);
    zl_write_str(fd, " ts=");
    zl_write_hex32(fd, (uint32_t)now);
    zl_write_str(fd, " ===\nTICKER ready=");
    zl_write_hex32(fd, (uint32_t)rt->canvas.ticker_ready);
    zl_write_str(fd, " slot=");
    zl_write_hex32(fd, (uint32_t)rt->canvas.on_animate_slot);
    zl_write_str(fd, " frames=");
    zl_write_hex32(fd, rt->anim_frames);
    zl_write_str(fd, " guard_cleared=");
    zl_write_hex32(fd, (uint32_t)rt->guard_cleared);
    zl_write_str(fd, "\nCANVAS ready=");
    zl_write_hex32(fd, (uint32_t)rt->canvas.canvas_ready);
    zl_write_str(fd, " failed=");
    zl_write_hex32(fd, (uint32_t)rt->canvas.canvas_failed);
    zl_write_str(fd, " pitch=");
    zl_write_hex32(fd, (uint32_t)(uint16_t)rt->canvas.bmp_pitch);
    zl_write_str(fd, " res_id=");
    zl_write_hex32(fd, rt->canvas.res_id);
    zl_write_str(fd, " spr_mask=");
    zl_write_hex32(fd, zvl_canvas_sprite_mask(&rt->canvas));
    zl_write_str(fd, "\nLIVE exp_ok=");
    zl_write_hex32(fd, (uint32_t)exp_ok);
    zl_write_str(fd, " raw=");
    zl_write_hex32(fd, exp_ok ? (uint32_t)raw : 0xFFFFFFFFu);
    zl_write_str(fd, " cat=");
    zl_write_hex32(fd, cat_ok ? cat : 0xFFu);
    zl_write_str(fd, " iauto=");
    zl_write_hex32(fd, iauto_ok ? (uint32_t)iauto : 0xFFu);
    zl_write_str(fd, " pp_ok=");
    zl_write_hex32(fd, (uint32_t)pp_ok);
    zl_write_str(fd, " pp=");
    zl_write_hex32(fd, pp_ok ? (uint32_t)pp : 0xFFFFFFFFu);
    zl_write_str(fd, " sh=");
    zl_write_hex32(fd, sh_bits);
    zl_write_str(fd, "\nDIAL ready=");
    zl_write_hex32(fd, (uint32_t)rt->driver.ready);
    zl_write_str(fd, " phase=");
    zl_write_hex32(fd, (uint32_t)rt->driver.dial.phase);
    zl_write_str(fd, " blits=");
    zl_write_hex32(fd, rt->dry_blits);
    zl_write_str(fd, " dry_raw=");
    zl_write_hex32(fd, rt->dry_raw_cnt);
    zl_write_str(fd, " last_raw=");
    zl_write_hex32(fd, (uint32_t)rt->dry_last_raw);
    zl_write_str(fd, " dry_pp=");
    zl_write_hex32(fd, rt->dry_pp_cnt);
    zl_write_str(fd, " last_pp=");
    zl_write_hex32(fd, (uint32_t)rt->dry_last_pp);
    zl_write_str(fd, "\n=== ZVL_STAGE3_END ===\n");
    (void)rt_sc3(118, fd, 0, 0);
    (void)rt_sc3(6, fd, 0, 0);
}
#endif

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
    if (rt->leave_raw != 0 && rt->leave_gen == rt->driver.generation &&
        rt->leave_category == category) {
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
#ifdef ZVL_STAGE_DIAL_DRYRUN
    rt->dry_raw_cnt++;
    rt->dry_last_raw = raw;
#if defined(__arm__) && !defined(ZVL_HOST_TEST)
    dry_flush_log(rt, rt_monotonic_ms());
#endif
    return false;
#else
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
    if ((rt->leave_raw != 0 && rt->leave_gen == rt->driver.generation &&
         rt->leave_category == category) ||
        (zvl_cam_iauto_read(&rt->cam, category, &iauto) && iauto)) {
        int32_t from = 0;
        (void)zvl_cam_exp_read(&rt->cam, &from);
        int rc = zvl_cam_pasm_commit(&rt->cam, category, raw);
        if (rc < 0) return false;
        rt->commit_raw = 0;
        rt->leave_raw = raw;
        rt->leave_gen = rt->driver.generation;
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
        rt->commit_gen = rt->driver.generation;
        rt->commit_idle_ms = 0ull;
    }
    return true;
#endif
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
#ifdef ZVL_STAGE_DIAL_DRYRUN
    rt->dry_pp_cnt++;
    rt->dry_last_pp = pp;
#if defined(__arm__) && !defined(ZVL_HOST_TEST)
    dry_flush_log(rt, rt_monotonic_ms());
#endif
    return false;
#else
    return zvl_cam_pp_apply(&rt->cam, pp);
#endif
}

static void step_leave_iauto(ZvlRuntimeState *rt, uint64_t now, const ZvlDialEnv *env)
{
#ifdef ZVL_STAGE_DIAL_DRYRUN
    (void)rt; (void)now; (void)env;
    return;
#else
    int32_t raw = rt->leave_raw;
    if (!raw) return;
    if (!env->enabled || !env->standby || env->category != rt->leave_category ||
        rt->leave_gen != rt->driver.generation ||
        rt->driver.dial.phase != ZVL_DIAL_APPLYING) {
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
#endif
}

static void step_deferred_still_commit(ZvlRuntimeState *rt, uint64_t now,
                                       const ZvlDialEnv *env, bool dial_busy)
{
#ifdef ZVL_STAGE_DIAL_DRYRUN
    (void)rt; (void)now; (void)env; (void)dial_busy;
    return;
#else
    if (!rt->commit_raw) return;
    if (!env->enabled || !env->standby || env->category != ZVL_DIAL_CATEGORY_STILL ||
        rt->commit_gen != rt->driver.generation) {
        rt->commit_raw = 0;
        rt->commit_idle_ms = 0ull;
        return;
    }
    if (dial_busy || rt->input.dial_w.down || rt->input.dial_t.down) {
        rt->commit_idle_ms = 0ull;
        return;
    }
    int32_t cur = 0;
    if (!zvl_cam_exp_read(&rt->cam, &cur) || cur != rt->commit_raw) {
        /* External change or unreadable -> cancel deferred commit rather than overwriting. */
        rt->commit_raw = 0;
        rt->commit_idle_ms = 0ull;
        return;
    }
    if (rt->commit_idle_ms == 0ull) {
        rt->commit_idle_ms = now;
        return;
    }
    if (now >= rt->commit_idle_ms && (now - rt->commit_idle_ms) >= ZVL_STILL_COMMIT_IDLE_MS) {
        (void)zvl_cam_pasm_commit(&rt->cam, ZVL_DIAL_CATEGORY_STILL, rt->commit_raw);
        rt->commit_raw = 0;
        rt->commit_idle_ms = 0ull;
    }
#endif
}

#ifdef ZVL_FRAME_TRACE
static uint32_t perf_us(void)
{
    uint32_t ts[2] = {0};
    (void)rt_sc3(263, 1, (long)ts, 0);
    return ts[0] * 1000000u + ts[1] / 1000u;
}
static uint32_t thread_us(void)
{
    uint32_t ts[2] = {0};
    /* CLOCK_THREAD_CPUTIME_ID may be unavailable on a camera kernel. */
    if (rt_sc3(263, 3, (long)ts, 0) != 0) return UINT32_MAX;
    return ts[0] * 1000000u + ts[1] / 1000u;
}

static void trace_row(char *dst, char marker, const uint32_t words[9])
{
    dst[0] = marker;
    for (unsigned i = 0; i < 9; ++i) zl_hex8(dst + 1 + i * 8, words[i]);
    dst[TRACE_WIDTH - 1] = '\n';
}

static void trace_flush(ZvlRuntimeState *rt)
{
    if (!rt->perf.count || rt->perf.reports >= TRACE_REPORTS) return;
    unsigned n = rt->perf.count > TRACE_ROWS ? TRACE_ROWS : rt->perf.count;
    const uint32_t header[9] = { ++rt->perf.reports, n, rt->perf.count,
        rt->perf.first, rt->perf.init, rt->canvas.cache.base != 0,
        rt->perf.submitted, rt->perf.failures, rt->perf.first_wait };
    trace_row(rt->perf.rows[0], '#', header);
    diag_append((const char *)rt->perf.rows, (n + 1) * TRACE_WIDTH);
    rt->perf.count = rt->perf.init = rt->perf.submitted = rt->perf.failures = 0;
    rt->perf.first = 0;
}
#define PERF_START(name) uint32_t name = perf_us()
#define PERF_ELAPSED(dst, start) ((dst) = perf_us() - (start))
#else
#define PERF_START(name) ((void)0)
#define PERF_ELAPSED(dst, start) ((void)0)
#endif

/* ---- Sony UI main-thread frame callback (WidgetBase::onAnimate) --------- */

static void on_animate_trampoline(void *self)
{
    ZvlRuntimeState *rt = (ZvlRuntimeState *)zvl_bound_state();
    if (!rt || !rt->initialized) return;
#ifdef ZVL_FRAME_TRACE
    uint32_t cpu_entry = thread_us();
#endif
    PERF_START(entry);
    if (rt->canvas.orig_on_animate)
        rt->canvas.orig_on_animate(self);
#ifdef ZVL_FRAME_TRACE
    uint32_t original = perf_us() - entry;
#endif

    long tid = rt_gettid();
    if (rt->ui_tid == 0L) rt->ui_tid = tid;
    else if (tid != rt->ui_tid) return;

    uint64_t t_start = rt_monotonic_ms();
    if (rt_in_power_quiet(rt, t_start)) {
        __atomic_store_n(&rt->input.mode_dial_ready, false, __ATOMIC_RELEASE);
        __atomic_store_n(&rt->input.mode_dial_visible, false, __ATOMIC_RELEASE);
        __atomic_store_n(&rt->input.mode_dial_applying, false, __ATOMIC_RELEASE);
        rt->drawn_once = false;
        if (rt->canvas.visible)
            zvl_canvas_set_visible(&rt->canvas, false);
        return;
    }

    if (!__atomic_compare_exchange_n(&rt->in_anim, &(uint32_t){0u}, 1u, false,
                                     __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        return;
#ifdef ZVL_FRAME_TRACE
    uint32_t entry_gap = entry - rt->perf.last_entry;
    rt->perf.last_entry = entry;
#endif
    /* Guard health check: requires BOTH >= 30 real animation frames AND >= 3000 ms
     * elapsed since the FIRST real animation frame, plus verified unlink (-ENOENT). */
    if (!rt->guard_cleared) {
        if (rt->anim_frames == 0u) rt->first_anim_ms = t_start;
        if (rt->anim_frames < 0xFFFFFFFFu) rt->anim_frames++;
        if (rt->anim_frames >= ZVL_GUARD_MIN_FRAMES &&
            t_start >= rt->first_anim_ms &&
            (t_start - rt->first_anim_ms) >= ZVL_GUARD_HEALTHY_MS) {
            if (rt_unlink_verified(ZVL_GUARD_PATH)) {
                rt->guard_cleared = true;
                zl_diag_log("ZL_OK", (uint32_t)tid, rt->anim_frames,
                            (uint32_t)(t_start - rt->first_anim_ms),
                            (uint32_t)zvl_cam_exp_available(&rt->cam));
#if defined(ZVL_STAGE_DIAL_DRYRUN) && defined(__arm__) && !defined(ZVL_HOST_TEST)
                dry_flush_log(rt, t_start);
#endif
            }
        }
    }

    ZvlFunc wf = __atomic_load_n(&rt->input.w_func, __ATOMIC_ACQUIRE);
    ZvlFunc tf = __atomic_load_n(&rt->input.t_func, __ATOMIC_ACQUIRE);
    bool disabled = __atomic_load_n(&rt->input.lever_disabled, __ATOMIC_ACQUIRE);
    bool dial_enabled = !disabled && (wf == ZVL_FUNC_MODE_DIAL || tf == ZVL_FUNC_MODE_DIAL);
    bool remap_enabled = !disabled && (wf >= ZVL_FUNC_EXP_FOCUS || tf >= ZVL_FUNC_EXP_FOCUS);

    bool busy = __atomic_load_n(&rt->input.mode_dial_visible, __ATOMIC_ACQUIRE) ||
                rt->driver.dial.phase != ZVL_DIAL_HIDDEN ||
                zvl_dial_queue_pending(&rt->queue) ||
                rt->input.dial_w.down || rt->input.dial_t.down ||
                rt->commit_raw != 0 || rt->leave_raw != 0;

    if (!dial_enabled && !remap_enabled && !busy) {
        __atomic_store_n(&rt->input.mode_dial_ready, false, __ATOMIC_RELEASE);
        __atomic_store_n(&rt->input.mode_dial_visible, false, __ATOMIC_RELEASE);
        __atomic_store_n(&rt->input.mode_dial_applying, false, __ATOMIC_RELEASE);
        if (rt->canvas.visible) zvl_canvas_set_visible(&rt->canvas, false);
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

    PERF_START(frame_start);
    ZvlShootState sh;
    zvl_cam_read_shoot_state(&rt->cam, &sh);
    __atomic_store_n(&rt->input.playback_active, sh.valid && sh.playback, __ATOMIC_RELEASE);

    if (!dial_enabled && !busy) {
        __atomic_store_n(&rt->input.mode_dial_ready, false, __ATOMIC_RELEASE);
        __atomic_store_n(&rt->in_anim, 0u, __ATOMIC_RELEASE);
        return;
    }

    if (!rt->auto_scene_enabled && zvl_cam_auto_available(&rt->cam)) {
        ZvlDialScene scenes[ZVL_DIAL_MODE_COUNT];
        zvl_dial_default_scenes(scenes);
        scenes[ZVL_DIAL_AUTO].exposure_raw = ZVL_EXP_CODE_IAUTO;
        zvl_dial_driver_set_scenes(&rt->driver, scenes);
        rt->auto_scene_enabled = true;
    }

    uint8_t category = ZVL_DIAL_CATEGORY_UNKNOWN;
    (void)zvl_cam_category_read(&rt->cam, &category);

#if ZVL_DIAL_STILL_ONLY
    bool dial_category_ok = (category == ZVL_DIAL_CATEGORY_STILL) && !sh.movie_mode;
#else
    bool dial_category_ok = true;
#endif

    ZvlDialEnv env;
    env.enabled     = dial_enabled && dial_category_ok && zvl_cam_exp_available(&rt->cam) && !rt->canvas.canvas_failed;
    env.standby     = sh.valid && dial_category_ok && !sh.camera_menu && !sh.playback && !sh.recording;
    env.interrupted = !sh.valid || !dial_category_ok || sh.camera_menu || sh.playback || sh.recording;
    env.category    = category;

    step_leave_iauto(rt, t_start, &env);

    ZvlDialStepResult step;
    rt->driver.pace_frames = true;
    zvl_dial_driver_step(&rt->driver, &env, &rt->queue, t_start, &step);

    __atomic_store_n(&rt->input.mode_dial_ready, step.ready, __ATOMIC_RELEASE);
    __atomic_store_n(&rt->input.mode_dial_visible, step.visible, __ATOMIC_RELEASE);
    __atomic_store_n(&rt->input.mode_dial_applying,
                     rt->driver.dial.phase == ZVL_DIAL_APPLYING, __ATOMIC_RELEASE);

    bool dial_busy = step.visible || (rt->driver.dial.phase == ZVL_DIAL_APPLYING) ||
                     zvl_dial_queue_pending(&rt->queue);
    step_deferred_still_commit(rt, t_start, &env, dial_busy);
#ifdef ZVL_FRAME_TRACE
    uint32_t state_us = perf_us() - frame_start;
    uint32_t draw_us = 0, blit_us = 0, flags = rt->driver.dial.moving ? 1u : 0u;
    if (step.coalesced) flags |= 8u;
#endif

    /* Prime on the UI thread after startup, retaining on-demand initialization. */
    bool prime = !busy && !step.visible && step.ready && env.standby && rt->guard_cleared &&
                 !zvl_dial_queue_pending(&rt->queue) && t_start >= rt->first_anim_ms + 3500u;
    if ((prime || step.visible) && !rt->canvas.canvas_ready && !rt->canvas.canvas_failed) {
#if defined(ZVL_STAGE_DIAL_DRYRUN) && defined(__arm__) && !defined(ZVL_HOST_TEST)
        dry_trace(rt, "D01", (uint32_t)rt->driver.dial.phase, (uint32_t)rt->driver.dial.actual);
#endif
        PERF_START(init_start);
        (void)zvl_canvas_ensure_overlay(&rt->canvas);
        /* Seed the hidden bitmap too. Only a real visible frame may count as presented. */
        if (prime && rt->canvas.canvas_ready && rt->canvas.cache.base)
            (void)zvl_canvas_blit_tile(&rt->canvas, rt->canvas.tile_buf);
        PERF_ELAPSED(rt->perf.init, init_start);
    }
    if (step.visible) {
        if (!step.coalesced && rt->canvas.canvas_ready && rt->canvas.tile_buf) {
            ZvlDialLayout layout;
            if (zvl_dial_layout(&rt->driver.dial, t_start, ZVL_SCREEN_W, ZVL_SCREEN_H, &layout)) {
                bool dirty = !rt->drawn_once ||
                             layout.rotation_mdeg != rt->last_drawn_angle ||
                             (int32_t)rt->driver.dial.phase != rt->last_drawn_phase ||
                             (int32_t)rt->driver.dial.candidate != rt->last_drawn_cand ||
                             (int32_t)rt->driver.dial.actual != rt->last_drawn_actual ||
                             rt->driver.dial.writable != rt->last_drawn_writable;
                if (dirty) {
#if defined(ZVL_STAGE_DIAL_DRYRUN) && defined(__arm__) && !defined(ZVL_HOST_TEST)
                    if (!rt->drawn_once) dry_trace(rt, "R01", (uint32_t)layout.rotation_mdeg, (uint32_t)(uintptr_t)rt->canvas.tile_buf);
#endif
                    PERF_START(render_start);
                    if (zvl_dial_render_cached(&rt->driver.dial, &layout, rt->canvas.tile_buf,
                                               &rt->canvas.cache)) {
                        PERF_ELAPSED(draw_us, render_start);
                        PERF_START(blit_start);
#if defined(ZVL_STAGE_DIAL_DRYRUN) && defined(__arm__) && !defined(ZVL_HOST_TEST)
                        if (!rt->drawn_once) dry_trace(rt, "R02", (uint32_t)rt->canvas.visible, 0u);
#endif
                        zvl_canvas_set_visible(&rt->canvas, true);
#if defined(ZVL_STAGE_DIAL_DRYRUN) && defined(__arm__) && !defined(ZVL_HOST_TEST)
                        if (!rt->drawn_once) dry_trace(rt, "R03", (uint32_t)(uintptr_t)rt->canvas.bmp_obj, (uint32_t)(uint16_t)rt->canvas.bmp_pitch);
#endif
                        /* Only record presentation when VRAM lock/blit/unlock actually succeeded. */
                        if (zvl_canvas_blit_tile(&rt->canvas, rt->canvas.tile_buf)) {
#if defined(ZVL_STAGE_DIAL_DRYRUN) && defined(__arm__) && !defined(ZVL_HOST_TEST)
                            if (!rt->drawn_once) dry_trace(rt, "R04", zvl_canvas_sprite_mask(&rt->canvas), rt->canvas.res_id);
#endif
                            zvl_canvas_commit(&rt->canvas);
#if defined(ZVL_STAGE_DIAL_DRYRUN) && defined(__arm__) && !defined(ZVL_HOST_TEST)
                            if (!rt->drawn_once) dry_trace(rt, "R05", 1u, 0u);
#endif
                            uint64_t submitted = rt_monotonic_ms();
                            zvl_dial_note_presented(&rt->driver.dial, layout.rotation_mdeg, submitted);
#ifdef ZVL_FRAME_TRACE
                            PERF_ELAPSED(blit_us, blit_start);
                            flags |= 2u;
                            if (rt->perf.submitted++ == 0)
                                rt->perf.first = (uint32_t)(submitted - rt->driver.rocker_start_ms);
#endif
                            rt->last_drawn_angle    = layout.rotation_mdeg;
                            rt->last_drawn_phase    = (int32_t)rt->driver.dial.phase;
                            rt->last_drawn_cand     = (int32_t)rt->driver.dial.candidate;
                            rt->last_drawn_actual   = (int32_t)rt->driver.dial.actual;
                            rt->last_drawn_writable = rt->driver.dial.writable;
                            rt->drawn_once          = true;
#ifdef ZVL_STAGE_DIAL_DRYRUN
                            rt->dry_blits++;
#endif
                        } else {
#ifdef ZVL_FRAME_TRACE
                            PERF_ELAPSED(blit_us, blit_start);
                            flags |= 4u;
                            ++rt->perf.failures;
#endif
                            rt->drawn_once = false;
                        }
                    }
                }
            }
        }
#ifdef ZVL_FRAME_TRACE
        if (rt->perf.reports < TRACE_REPORTS && ++rt->perf.count <= TRACE_ROWS) {
            uint32_t angle = (uint32_t)rt->last_drawn_angle & 0xffffffu;
            if (rt->perf.count == 1)
                rt->perf.first_wait = (uint32_t)(t_start - rt->driver.rocker_start_ms);
            const uint32_t values[9] = { entry, entry_gap, original, state_us, draw_us,
                blit_us, perf_us() - entry, (flags << 24) | angle, cpu_entry };
            trace_row(rt->perf.rows[rt->perf.count], '@', values);
        }
#endif
    } else {
        rt->drawn_once = false;
        if (rt->canvas.visible)
            zvl_canvas_set_visible(&rt->canvas, false);
#ifdef ZVL_FRAME_TRACE
        trace_flush(rt);
#endif
    }

#if defined(ZVL_STAGE_DIAL_DRYRUN) && defined(__arm__) && !defined(ZVL_HOST_TEST)
    {
        bool flush_now = false;
        if (!rt->dry_seen_live_exp) {
            int32_t live_raw = 0;
            if (zvl_cam_exp_read(&rt->cam, &live_raw)) {
                rt->dry_seen_live_exp = true;
                flush_now = true;
            }
        }
        if (!rt->dry_seen_canvas && (rt->canvas.canvas_ready || rt->canvas.canvas_failed)) {
            rt->dry_seen_canvas = true;
            flush_now = true;
        }
        if (rt->dry_blits > rt->dry_last_flushed_blits &&
            (rt->dry_blits == 1u || t_start >= rt->dry_last_flush_ms + 2000ull)) {
            flush_now = true;
        }
        if (flush_now)
            dry_flush_log(rt, t_start);
    }
#endif

    __atomic_store_n(&rt->in_anim, 0u, __ATOMIC_RELEASE);
}

/* ---- Module exported entry points --------------------------------------- */

static void publish_input_config(ZvlRuntimeState *rt)
{
    __atomic_store_n(&rt->driver.dial.rotation_speed, rt->cfg.rotation_speed, __ATOMIC_RELEASE);
    __atomic_store_n(&rt->driver.dial.settle_ms, zvl_settle_ms(rt->cfg.settle_speed), __ATOMIC_RELEASE);
    zvl_input_apply_config(&rt->input, &rt->cfg);
}

static int sync_slots_and_save(ZvlRuntimeState *rt)
{
    ZvlBackupOps bops;
    zvl_cam_backup_ops(&rt->cam, &bops);
    bool cfg_changed = false;
    int rc = zvl_sync_vslots(&bops, &rt->cfg, rt->host.save_config, &cfg_changed);
    if (cfg_changed && rt->host.save_config)
        (void)rt->host.save_config(&rt->cfg);
    return rc;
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

#ifdef ZVL_STAGE_PROBE
#if defined(__arm__) && !defined(ZVL_HOST_TEST)
    run_readonly_probe(rt, host);
#endif
    return 1;
#elif defined(ZVL_STAGE_PASSTHROUGH)
    rt->pt_init_ms = rt_monotonic_ms();
    rt->initialized = 1u;
#if defined(__arm__) && !defined(ZVL_HOST_TEST)
    pt_maybe_flush(rt, true);
#endif
    return 1;
#else
    zvl_input_init(&rt->input);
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

    /* Attach UI frame ticker on Sony UI thread. If ticker fails, NEVER clear
     * zoom_lever.guard and abort activation before touching virtual slots. */
    (void)zvl_canvas_ensure_ticker(&rt->canvas, host->libobj_base, on_animate_trampoline);
    zl_diag_log("ZL_INIT", host->libobj_base, host->view_base, host->libbackup_base,
                ((uint32_t)rt->cfg.w_func << 8) | (uint32_t)rt->cfg.t_func);
    zl_diag_log("ZL_CAM", (uint32_t)zvl_cam_exp_available(&rt->cam),
                (uint32_t)zvl_cam_auto_available(&rt->cam),
                (uint32_t)(rt->cam.pp_ctor != 0), (uint32_t)rt->canvas.ticker_ready);
    if (!rt->canvas.ticker_ready) {
#if defined(ZVL_STAGE_DIAL_DRYRUN) && defined(__arm__) && !defined(ZVL_HOST_TEST)
        dry_flush_log(rt, rt_monotonic_ms());
#endif
        return -1;
    }

#ifdef ZVL_STAGE_DIAL_DRYRUN
    /* Phase 3 display dry-run: in-memory Virtual Mode Dial on W/T, zero Backup/config writes. */
    rt->cfg.w_func = ZVL_FUNC_MODE_DIAL;
    rt->cfg.t_func = ZVL_FUNC_MODE_DIAL;
    rt->cfg.dial_reverse = 0u;
    rt->cfg.lever_disabled = 0u;
    rt->cfg.rotation_speed = ZVL_SPEED_NORMAL;
    rt->cfg.settle_speed = ZVL_SPEED_NORMAL;
    publish_input_config(rt);
    rt->initialized = 1u;
#if defined(__arm__) && !defined(ZVL_HOST_TEST)
    dry_flush_log(rt, rt_monotonic_ms());
#endif
    return 1;
#else
    if (sync_slots_and_save(rt) != 0)
        return -1;

    publish_input_config(rt);
    rt->initialized = 1u;
    return 1;
#endif
#endif
}

__attribute__((visibility("default")))
int zvl_apply_config(const ZvlConfig *cfg, ZvlConfig *out_cfg)
{
#if defined(ZVL_STAGE_PROBE) || defined(ZVL_STAGE_PASSTHROUGH) || defined(ZVL_STAGE_DIAL_DRYRUN)
    (void)cfg;
    (void)out_cfg;
    return -1;
#else
    ZvlRuntimeState *rt = (ZvlRuntimeState *)zvl_bound_state();
    if (!rt || !rt->initialized || !cfg) return -1;

    ZvlConfig next = rt->cfg;
    next.magic        = ZVL_CFG_MAGIC;
    next.version      = ZVL_CFG_VERSION;
    next.w_func       = (cfg->w_func < ZVL_FUNC_COUNT) ? cfg->w_func : ZVL_FUNC_STOCK;
    next.t_func       = (cfg->t_func < ZVL_FUNC_COUNT) ? cfg->t_func : ZVL_FUNC_STOCK;
    next.dial_reverse = cfg->dial_reverse ? 1u : 0u;
    next.lever_disabled = cfg->lever_disabled;
    next.rotation_speed = cfg->rotation_speed;
    next.settle_speed = cfg->settle_speed;
    zvl_normalize_options(&next);

    /* Reject unsupported dual-slot combinations cleanly before mutating Backup or input state. */
    ZvlSlotPlan plan;
    zvl_build_slot_plan((ZvlFunc)next.w_func, (ZvlFunc)next.t_func, &plan);
    if (plan.slot_overflow)
        return -1;

    ZvlBackupOps bops;
    zvl_cam_backup_ops(&rt->cam, &bops);
    bool changed = false;
    /* Menu-only changes must not rewrite C4. Boot still reconciles all slots. */
    bool mapping_changed = next.w_func != rt->cfg.w_func || next.t_func != rt->cfg.t_func;
    int rc = mapping_changed ? zvl_sync_vslots(&bops, &next, rt->host.save_config, &changed) : 0;
    if (rc != 0) {
        /* Propagate any recovery-mask state to caller so failed restore is never lost. */
        rt->cfg.bk_written_mask = next.bk_written_mask;
        for (uint32_t i = 0; i < sizeof(rt->cfg.bk_orig); ++i)
            rt->cfg.bk_orig[i] = next.bk_orig[i];
        for (uint32_t i = 0; i < sizeof(rt->cfg.bk_applied); ++i)
            rt->cfg.bk_applied[i] = next.bk_applied[i];
        if (out_cfg) *out_cfg = next;
        return -1;
    }

    rt->cfg = next;
    publish_input_config(rt);
    if (out_cfg) *out_cfg = rt->cfg;
    return 0;
#endif
}

static int dispatch_common(bool is_snd, void *real_fn, int dev, ZvlInfraEvent *ev)
{
    ZvlRuntimeState *rt = (ZvlRuntimeState *)zvl_bound_state();
    uint64_t now = rt_monotonic_ms();
    if (!rt || !rt->initialized || !ev || rt_in_power_quiet(rt, now)) {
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
    uint32_t act = zvl_input_process_key(&rt->input, keycode, is_press);

    if (act & ZVL_ACT_POWER_OFF) {
        rt_note_power_event(rt, now);
    }
    if (act & (ZVL_ACT_MODE_DIAL_W | ZVL_ACT_MODE_DIAL_T)) {
        int dir = (act & ZVL_ACT_MODE_DIAL_W) ? -1 : 1;
#if defined(ZVL_STAGE_DIAL_DRYRUN) && defined(__arm__) && !defined(ZVL_HOST_TEST)
        if (rt->canvas.trace_lines < 2u) dry_trace(rt, "K01", keycode, (uint32_t)is_press);
#endif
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
    /* Keep logging off the input path, including consume-only repeats. */
    bool consumed = (act & ZVL_ACT_CONSUME_SYS) != 0u;
    bool suppress = consumed && (remap_kc == 0u);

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
#ifdef ZVL_STAGE_PASSTHROUGH
    ZvlRuntimeState *rt = (ZvlRuntimeState *)zvl_bound_state();
    uint32_t w0 = ev ? ev->w0 : 0u;
    uint32_t w2 = ev ? ev->w2 : 0u;
    int ret = real_fn ? real_fn(ev) : 0;
    if (rt && rt->initialized) {
        __atomic_fetch_add(&rt->pt_snd_cnt, 1u, __ATOMIC_RELAXED);
#if defined(__arm__) && !defined(ZVL_HOST_TEST)
        pt_record_sample(rt, 0u, w0, w2);
        pt_maybe_flush(rt, false);
#endif
    }
    return ret;
#else
    return dispatch_common(true, (void *)real_fn, 0, ev);
#endif
}

__attribute__((visibility("default")))
int zvl_on_cb(int (*real_fn)(int, ZvlInfraEvent *), int dev, ZvlInfraEvent *ev)
{
#ifdef ZVL_STAGE_PASSTHROUGH
    ZvlRuntimeState *rt = (ZvlRuntimeState *)zvl_bound_state();
    uint32_t w0 = ev ? ev->w0 : 0u;
    uint32_t w2 = ev ? ev->w2 : 0u;
    int ret = real_fn ? real_fn(dev, ev) : 0;
    if (rt && rt->initialized) {
#if defined(__arm__) && !defined(ZVL_HOST_TEST)
        uint32_t slot = pt_cb_slot(rt, (uint32_t)(uintptr_t)real_fn);
        __atomic_fetch_add(&rt->pt_cb_cnt[slot], 1u, __ATOMIC_RELAXED);
        pt_record_sample(rt, 1u + slot, w0, w2);
        pt_maybe_flush(rt, false);
#endif
    }
    return ret;
#else
    return dispatch_common(false, (void *)real_fn, dev, ev);
#endif
}

__attribute__((visibility("default")))
void *zvl_on_create(void *(*real_fn)(void *, unsigned long, unsigned char),
                    void *self, unsigned long ev_id, unsigned char flag)
{
#ifdef ZVL_STAGE_PASSTHROUGH
    ZvlRuntimeState *rt = (ZvlRuntimeState *)zvl_bound_state();
    void *ret = real_fn ? real_fn(self, ev_id, flag) : 0;
    if (rt && rt->initialized) {
        __atomic_fetch_add(&rt->pt_create_cnt, 1u, __ATOMIC_RELAXED);
#if defined(__arm__) && !defined(ZVL_HOST_TEST)
        pt_record_sample(rt, 9u, (uint32_t)ev_id, (uint32_t)flag);
        pt_maybe_flush(rt, false);
#endif
    }
    return ret;
#else
    ZvlRuntimeState *rt = (ZvlRuntimeState *)zvl_bound_state();
    uint64_t now = rt_monotonic_ms();
    if (!rt || !rt->initialized || rt_in_power_quiet(rt, now))
        return real_fn ? real_fn(self, ev_id, flag) : 0;

    uint32_t ev32 = (uint32_t)ev_id;
    if (zvl_is_power_event(ev32)) {
        rt_note_power_event(rt, now);
        return real_fn ? real_fn(self, ev_id, flag) : 0;
    }

    /* Exact key/edge filtering only — never suppress unrelated events by thread timer. */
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
#endif
}

__attribute__((visibility("default")))
const char *zvl_func_name(uint32_t func, int lang)
{
    (void)func;
    (void)lang;
    return "--";
}
