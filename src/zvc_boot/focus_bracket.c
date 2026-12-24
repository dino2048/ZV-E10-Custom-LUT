/* Native Focus Bracketing engine for Sony ZV-E10 (FW 2.02 & 2.03).
 *
 * Pure user-space implementation inside libzvc_preload.so:
 *   - All libObj.so & viewUnified2.so offsets are verified identical on FW 2.02 & 2.03.
 *   - Decoupled workflows:
 *       1) zvc_fb_start_ab_picker(): LiveView A->B range setup wizard.
 *          Temporarily intercepts Center OK (0x15010042) ONLY while picking A & B.
 *          In AF-C/AF-S, pulses MF for ~120ms on OK press to read true physical
 *          FocusDist (mm) and restores AF immediately.
 *          Bulletproof release: ANY non-OK/non-Shutter key (Fn, Up/Down/Left/Right,
 *          C1, Delete, MENU, Playback, Movie) or 60s timeout immediately cancels the
 *          wizard and restores Center OK so no submenu can ever be locked out!
 *       2) zvc_fb_start(): Pure Focus Bracketing shooting standby (NEVER hijacks OK!).
 *          Waits for physical shutter Shot 1, switches MF + optional AEL, steps lens
 *          motor, auto-stops at B (A->B modes) or Infinity (65536000, Manual mode),
 *          optionally returns fast via FocusDrive(11, 25, speed 3), restores MF/AEL.
 */
#include "focus_bracket.h"
#include "osd_hud.h"
#include "lut_exif.h"
#include "../fl4_kmod/de24_abi.h"

static inline long fb_sys3(long n, long a, long b, long c)
{
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    register long r7 __asm__("r7") = n;
    __asm__ volatile("svc #0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
    return r0;
}

/* Verified identical on ZV-E10 FW 2.02 & 2.03 libObj.so */
#define FB_LIBOBJ_OBJMSG_CTOR2   0x0010b4ccu
#define FB_LIBOBJ_OBJMSG_CTOR0   0x0010b464u
#define FB_LIBOBJ_OBJMSG_DTOR    0x0010aca8u
#define FB_LIBOBJ_PARAMINT_CTOR  0x0010c04cu
#define FB_LIBOBJ_PARAMINT_DTOR  0x0010a5ecu
#define FB_LIBOBJ_OBJMSG_ADDP    0x0010d2d0u
#define FB_LIBOBJ_ISSUE_SYNC     0x0010bc0cu
#define FB_LIBOBJ_GET_OBJ_HDL    0x003c7507u /* Thumb */
#define FB_LIBOBJ_OSAL_VALLOC    0x0010e630u
#define FB_LIBOBJ_OSAL_SND       0x0010fd80u
#define FB_LIBOBJ_PTHREAD_CREATE 0x0010c7c8u
#define FB_LIBOBJ_PTHREAD_DETACH 0x0010a1b4u
#define FB_LIBOBJ_USLEEP         0x0010fd14u
#define FB_LIBOBJ_EV_PUSH        0x008a1794u /* EventManager::push(Event*, bool) */
#define FB_LIBOBJ_EV_PUSH_RESUME 0x008a179du /* Thumb */

/* Verified identical on ZV-E10 FW 2.02 & 2.03 viewUnified2.so */
#define FB_VIEW_GET_FOCUS_MODE   0x006847b1u /* Thumb */
#define FB_VIEW_SET_FOCUS_MODE   0x00684721u /* Thumb */
#define FB_VIEW_GET_AEL          0x00433541u /* Thumb */
#define FB_VIEW_SET_AEL          0x004334f9u /* Thumb */
#define FB_VIEW_MENU_EXIST       0x00590bb5u /* Thumb */
#define FB_VIEW_PB_EXIST         0x00591371u /* Thumb */
#define FB_VIEW_FN_EXIST         0x0059140du /* Thumb */
#define FB_VIEW_QNAVI_EXIST      0x00591461u /* Thumb */
#define FB_VIEW_WB_EXIST         0x00591525u /* Thumb */
#define FB_VIEW_CAUTION_EXIST    0x00591675u /* Thumb */
#define FB_VIEW_SHOOTSET_EXIST   0x00591addu /* Thumb */
#define FB_VIEW_FN_DEDIC_EXIST   0x00592115u /* Thumb */
#define FB_VIEW_QN_DEDIC_EXIST   0x00592145u /* Thumb */
#define FB_VIEW_DEDICATED_EXIST  0x00592aa1u /* Thumb: getDedicatedOpenedStatus (C1/PASM/ISO/etc.) */
#define FB_VIEW_MOVIE_PLT        0x0018c780u /* PLT */
#define FB_VIEW_OP_NEW           0x00186cacu /* PLT */
#define FB_VIEW_PARAMLIST_CTOR   0x0018c020u /* PLT */
#define FB_VIEW_PARAMLIST_DTOR   0x0018b880u /* PLT */
#define FB_VIEW_PARAMLIST_ADD    0x0018b504u /* PLT */
#define FB_VIEW_PARAMINT_VCTOR   0x00190b09u /* Thumb */
#define FB_VIEW_REQ_EXEC         0x00187b38u /* PLT */
#define FB_VIEW_GET_MODEL_INFO   0x0018b88cu /* PLT */
#define FB_VIEW_PARAMLIST_GET    0x0018eab4u /* PLT */

#define FB_OBJID_CAMERA          8u
#define FB_MSG_CAT_CAMERA        0x3100u
#define FB_MSG_ID_STEP_FOCUS     0x6530u
#define FB_PARAM_STEP_DIR        0x9c40u
#define FB_VAL_STEP_NEAR         0x68cu
#define FB_VAL_STEP_FAR          0x68du

#define FB_OSAL_Q_INFRA_INPUT    0x007a0020u
#define FB_OSAL_MSG_PHY_KEY      0x016a8471u
#define FB_KEY_REMOTE_S1         0x1a00000du
#define FB_KEY_REMOTE_S2         0x1a00000eu

#define FB_EVT_KEY_MASK          0xffff0000u
#define FB_EVT_KEY_CAT           0x15010000u
#define FB_EVT_KEY_S1_UP         0x15010021u
#define FB_EVT_KEY_S1_DOWN       0x15010022u
#define FB_EVT_KEY_S2_UP         0x15010031u
#define FB_EVT_KEY_S2_DOWN       0x15010032u
#define FB_EVT_KEY_CENTER_UP     0x15010041u
#define FB_EVT_KEY_CENTER_DOWN   0x15010042u

static ZvcFbConfig g_fb_cfg = {
    .mode           = ZVC_FB_MODE_AB_STEP,
    .ab_step_width  = 4u,
    .ab_shots_idx   = 3u, /* 10 shots */
    .man_step_width = 4u,
    .man_shots_idx  = 5u, /* 20 shots */
    .order          = 0u, /* 0 -> + */
    .interval_idx   = 0u, /* shortest */
    .ael_lock       = 1u, /* AEL lock On */
    .return_origin  = 0u, /* Off by default (0s instant AF restore) */
    .fd_a           = 0u,
    .fd_b           = 0u,
};
static volatile uint32_t g_fb_cfg_loaded;

#define FB_CFG_PATH  "/setting/zvc/fb.cfg"
#define FB_CFG_MAGIC 0x46423032u /* "FB02" (per-mode independent step/shots) */

typedef struct {
    uint32_t magic;
    uint32_t mode;
    uint32_t ab_step_width;
    uint32_t ab_shots_idx;
    uint32_t man_step_width;
    uint32_t man_shots_idx;
    uint32_t order;
    uint32_t interval_idx;
    uint32_t ael_lock;
    uint32_t return_origin;
    uint32_t csum;
} FbDiskCfg;

static uint32_t fb_cfg_csum(const FbDiskCfg *d)
{
    return d->magic ^ d->mode ^ (d->ab_step_width << 3) ^ (d->ab_shots_idx << 7) ^
           (d->man_step_width << 11) ^ (d->man_shots_idx << 15) ^ (d->order << 19) ^
           (d->interval_idx << 21) ^ (d->ael_lock << 25) ^ (d->return_origin << 27) ^
           0x5a3c96a5u;
}

static void fb_load_cfg(void)
{
    if (__atomic_load_n(&g_fb_cfg_loaded, __ATOMIC_ACQUIRE)) return;
    int fd = (int)fb_sys3(5, (long)FB_CFG_PATH, 0, 0);
    if (fd >= 0) {
        FbDiskCfg d;
        if (fb_sys3(3, fd, (long)&d, (long)sizeof(d)) == (long)sizeof(d) &&
            d.magic == FB_CFG_MAGIC && d.csum == fb_cfg_csum(&d)) {
            if (d.mode < ZVC_FB_MODE_COUNT) g_fb_cfg.mode = d.mode;
            if (d.ab_step_width >= 1u && d.ab_step_width <= 10u) g_fb_cfg.ab_step_width = d.ab_step_width;
            if (d.ab_shots_idx < ZVC_FB_SHOTS_OPT_COUNT) g_fb_cfg.ab_shots_idx = d.ab_shots_idx;
            if (d.man_step_width >= 1u && d.man_step_width <= 10u) g_fb_cfg.man_step_width = d.man_step_width;
            if (d.man_shots_idx < ZVC_FB_SHOTS_OPT_COUNT) g_fb_cfg.man_shots_idx = d.man_shots_idx;
            g_fb_cfg.order         = d.order ? 1u : 0u;
            if (d.interval_idx < ZVC_FB_INTV_OPT_COUNT) g_fb_cfg.interval_idx = d.interval_idx;
            g_fb_cfg.ael_lock      = d.ael_lock ? 1u : 0u;
            g_fb_cfg.return_origin = d.return_origin ? 1u : 0u;
        }
        fb_sys3(6, fd, 0, 0);
    }
    __atomic_store_n(&g_fb_cfg_loaded, 1u, __ATOMIC_RELEASE);
}

void zvc_fb_save_cfg(void)
{
    FbDiskCfg d;
    d.magic          = FB_CFG_MAGIC;
    d.mode           = g_fb_cfg.mode;
    d.ab_step_width  = g_fb_cfg.ab_step_width;
    d.ab_shots_idx   = g_fb_cfg.ab_shots_idx;
    d.man_step_width = g_fb_cfg.man_step_width;
    d.man_shots_idx  = g_fb_cfg.man_shots_idx;
    d.order          = g_fb_cfg.order;
    d.interval_idx   = g_fb_cfg.interval_idx;
    d.ael_lock       = g_fb_cfg.ael_lock;
    d.return_origin  = g_fb_cfg.return_origin;
    d.csum           = fb_cfg_csum(&d);
    int fd = (int)fb_sys3(5, (long)FB_CFG_PATH, 0x241 /* O_WRONLY|O_CREAT|O_TRUNC */, 0644);
    if (fd >= 0) {
        fb_sys3(4, fd, (long)&d, (long)sizeof(d));
        fb_sys3(6, fd, 0, 0);
    }
    __atomic_store_n(&g_fb_cfg_loaded, 1u, __ATOMIC_RELEASE);
}

uint32_t zvc_fb_cur_step_width(void)
{
    fb_load_cfg();
    return (g_fb_cfg.mode == ZVC_FB_MODE_MANUAL) ? g_fb_cfg.man_step_width : g_fb_cfg.ab_step_width;
}

void zvc_fb_set_cur_step_width(uint32_t w)
{
    fb_load_cfg();
    if (w < 1u || w > 10u) return;
    if (g_fb_cfg.mode == ZVC_FB_MODE_MANUAL) g_fb_cfg.man_step_width = w;
    else                                     g_fb_cfg.ab_step_width  = w;
    zvc_fb_save_cfg();
}

uint32_t zvc_fb_cur_shots_idx(void)
{
    fb_load_cfg();
    return (g_fb_cfg.mode == ZVC_FB_MODE_MANUAL) ? g_fb_cfg.man_shots_idx : g_fb_cfg.ab_shots_idx;
}

void zvc_fb_set_cur_shots_idx(uint32_t idx)
{
    fb_load_cfg();
    if (idx >= ZVC_FB_SHOTS_OPT_COUNT) return;
    if (g_fb_cfg.mode == ZVC_FB_MODE_MANUAL) g_fb_cfg.man_shots_idx = idx;
    else                                     g_fb_cfg.ab_shots_idx  = idx;
    zvc_fb_save_cfg();
}

static volatile uint32_t g_fb_armed;
static volatile uint32_t g_fb_worker_busy;
static volatile uint32_t g_fb_picker_only;
static volatile uint32_t g_fb_ev_hooked;
static volatile uint32_t g_fb_ok_hijack;
static volatile uint32_t g_fb_key_yielded;
static volatile uint32_t g_fb_ok_seq;
static uint32_t g_fb_libobj_base;
static uint32_t g_fb_view_base;

#ifdef ZVC_FLIGHT_DIAG
static void fb_diag_log(const char *tag, uint32_t a, uint32_t b, int32_t rc)
{
    char buf[96];
    int n = 0;
    while (tag[n] && n < 36) { buf[n] = tag[n]; n++; }
    buf[n++] = ' ';
    static const char H[] = "0123456789abcdef";
    for (int s = 28; s >= 0; s -= 4) buf[n++] = H[(a >> s) & 0xf];
    buf[n++] = ' ';
    for (int s = 28; s >= 0; s -= 4) buf[n++] = H[(b >> s) & 0xf];
    buf[n++] = ' ';
    uint32_t u = (uint32_t)rc;
    for (int s = 28; s >= 0; s -= 4) buf[n++] = H[(u >> s) & 0xf];
    buf[n++] = '\n';
    int fd = (int)fb_sys3(5, (long)"/setting/zvc/fb.log", 0x441, 0600);
    if (fd >= 0) {
        fb_sys3(4, fd, (long)buf, n);
        fb_sys3(6, fd, 0, 0);
    }
}
#else
#define fb_diag_log(tag, a, b, rc) ((void)0)
#endif

static uint32_t fb_udiv(uint32_t num, uint32_t den)
{
    if (!den) return 0u;
    uint32_t q = 0u, bit = 1u;
    while (den < num && !(den & 0x80000000u)) { den <<= 1; bit <<= 1; }
    while (bit) {
        if (num >= den) { num -= den; q |= bit; }
        den >>= 1;
        bit >>= 1;
    }
    return q;
}

static uint32_t fb_plt(uint32_t base, uint32_t off)
{
    uint32_t addr = base + off;
    return addr + (*(const uint32_t *)(uintptr_t)addr == 0x46c04778u ? 4u : 0u);
}

static uint32_t fb_ws_seq(void)
{
    uint32_t pseq = zvc_lut_exif_photo_seq();
    long rc = fb_sys3(4, ZVC_FD_DE24_CTRL, 0, DE24_CMD_GET_WS_SEQ);
    return pseq + (rc < 0 ? 0u : (uint32_t)rc);
}

static uint32_t fb_overlay_mask(uint32_t vb)
{
    if (!vb) return 0u;
    uint32_t m = 0u;
    if (((int (*)(void))(uintptr_t)(vb + FB_VIEW_MENU_EXIST))() != 0)     m |= 1u << 0;
    if (((int (*)(void))(uintptr_t)(vb + FB_VIEW_PB_EXIST))() != 0)       m |= 1u << 1;
    if (((int (*)(void))(uintptr_t)(vb + FB_VIEW_FN_EXIST))() != 0)       m |= 1u << 2;
    if (((int (*)(void))(uintptr_t)(vb + FB_VIEW_QNAVI_EXIST))() != 0)    m |= 1u << 3;
    if (((int (*)(void))(uintptr_t)(vb + FB_VIEW_WB_EXIST))() != 0)       m |= 1u << 4;
    if (((int (*)(void))(uintptr_t)(vb + FB_VIEW_CAUTION_EXIST))() != 0)  m |= 1u << 5;
    if (((int (*)(void))(uintptr_t)(vb + FB_VIEW_SHOOTSET_EXIST))() != 0) m |= 1u << 6;
    if (((int (*)(void))(uintptr_t)(vb + FB_VIEW_FN_DEDIC_EXIST))() != 0)  m |= 1u << 7;
    if (((int (*)(void))(uintptr_t)(vb + FB_VIEW_QN_DEDIC_EXIST))() != 0)  m |= 1u << 8;
    if (((int (*)(void))(uintptr_t)(vb + FB_VIEW_DEDICATED_EXIST))() != 0) m |= 1u << 9;
    return m;
}

static int fb_sub_overlay_open(uint32_t vb)
{
    /* Exclude bit 4 (WB +0x591525, always 1 in LiveView) and bits 0..1 (Menu/PB handled separately) */
    return (fb_overlay_mask(vb) & 0x3ecu) != 0u;
}

/* ---- Auto-Pausing Center OK Hijack (ONLY active during A->B setup in pure LiveView) ----
 * Whenever Fn, QuickNavi, ISO/Drive/ExpComp/Mode, WB, Caution, Menu, or Playback
 * is open, OK hijack automatically pauses so native controls work 100% normally;
 * returning to LiveView seamlessly resumes A/B picking! */
__attribute__((used))
static uint32_t fb_on_ev_push(void *self, void *ev, int flag)
{
    (void)self;
    (void)flag;
    if (ev && g_fb_view_base) {
        uint32_t *eid = (uint32_t *)((uint8_t *)ev + 4u);
        uint32_t id = *eid;
        if (id == 0x15010052u /* UP / DISP key */ &&
            ((int (*)(void))(uintptr_t)(g_fb_view_base + FB_VIEW_PB_EXIST))() != 0) {
            zvc_lut_exif_on_pb_disp_key();
        }
        if (__atomic_load_n(&g_fb_ok_hijack, __ATOMIC_ACQUIRE)) {
            if (id == FB_EVT_KEY_S1_DOWN || id == 0x15010232u) {
                /* Half-press S1: native return-to-LiveView & focus -> wake A/B picker! */
                __atomic_store_n(&g_fb_key_yielded, 0u, __ATOMIC_RELEASE);
            } else if (id == FB_EVT_KEY_CENTER_DOWN || id == FB_EVT_KEY_CENTER_UP) {
                if (__atomic_load_n(&g_fb_key_yielded, __ATOMIC_ACQUIRE) == 0u &&
                    zvc_osd_hud_is_liveview() &&
                    ((int (*)(void))(uintptr_t)(g_fb_view_base + FB_VIEW_MENU_EXIST))() == 0 &&
                    ((int (*)(void))(uintptr_t)(g_fb_view_base + FB_VIEW_PB_EXIST))() == 0 &&
                    !fb_sub_overlay_open(g_fb_view_base)) {
                    if (id == FB_EVT_KEY_CENTER_DOWN) {
                        __atomic_fetch_add(&g_fb_ok_seq, 1u, __ATOMIC_RELEASE);
                    }
                    *eid = 0u; /* swallow Center OK cleanly without leaking Event */
                }
            } else if ((id & 0xffff000fu) == 0x15010002u &&
                       id != 0x15010292u && id != FB_EVT_KEY_S2_DOWN) {
                /* ANY other button (C1/Fn/PASM/ISO/Drive/Trash/etc.) -> auto-yield OK immediately! */
                __atomic_store_n(&g_fb_key_yielded, 1u, __ATOMIC_RELEASE);
            }
        }
    }
    return g_fb_libobj_base + FB_LIBOBJ_EV_PUSH_RESUME;
}

__attribute__((naked, target("thumb")))
static void fb_ev_push_trampoline(void)
{
    __asm__ volatile(
        "push {r0, r1, r2, r3, lr}\n"
        "bl   fb_on_ev_push\n"
        "mov  r12, r0\n"
        "pop  {r0, r1, r2, r3, lr}\n"
        "stmdb sp!, {r4, r5, r6, r7, r8, lr}\n"
        "sub  sp, #16\n"
        "mov  r4, r0\n"
        "bx   r12\n"
    );
}

static int fb_ev_hook_install(uint32_t lo)
{
    if (__atomic_load_n(&g_fb_ev_hooked, __ATOMIC_ACQUIRE)) return 0;
    uint32_t target = lo + FB_LIBOBJ_EV_PUSH;
    const uint32_t *orig = (const uint32_t *)(uintptr_t)target;
    if (orig[0] != 0x41f0e92du || orig[1] != 0x4604b084u) {
        fb_diag_log("fb_ev_badsig", orig[0], orig[1], (int32_t)target);
        return -1;
    }
    uint32_t page = target & ~0xfffu;
    if (fb_sys3(125, (long)page, 4096, 7 /* RWX */) != 0) return -2;
    volatile uint32_t *patch = (volatile uint32_t *)(uintptr_t)target;
    patch[0] = 0xf000f8dfu;
    patch[1] = ((uint32_t)(uintptr_t)&fb_ev_push_trampoline) | 1u;
    __asm__ volatile("dsb" ::: "memory");
    fb_sys3(0xf0002, (long)target, (long)(target + 8u), 0);
    fb_sys3(125, (long)page, 4096, 5 /* RX */);
    __atomic_store_n(&g_fb_ev_hooked, 1u, __ATOMIC_RELEASE);
    fb_diag_log("fb_ev_hooked", target, patch[1], 0);
    return 0;
}

static int fb_model_int(uint32_t view_base, int model, unsigned info, uint32_t key)
{
    if (!view_base) return -1;
    uint32_t list[8];
    for (unsigned i = 0; i < 8; i++) ((volatile uint32_t *)list)[i] = 0u;
    ((void (*)(uint32_t *, uint32_t))fb_plt(view_base, FB_VIEW_PARAMLIST_CTOR))(list, 0u);
    int val = -1;
    int rc = ((int (*)(int, unsigned, uint32_t *, uint32_t))fb_plt(view_base, FB_VIEW_GET_MODEL_INFO))(model, info, list, 0u);
    if (rc) {
        const int *p = ((const int *(*)(uint32_t *, uint32_t, uint32_t))fb_plt(view_base, FB_VIEW_PARAMLIST_GET))(list, key, 1u);
        if (p) val = p[4];
    }
    ((void (*)(uint32_t *))fb_plt(view_base, FB_VIEW_PARAMLIST_DTOR))(list);
    return val;
}

static uint32_t fb_read_fd_raw(uint32_t vb)
{
    int fd = fb_model_int(vb, 11, 4u, 0x10au);
    if (fd <= 0) return 0u;
    if ((uint32_t)fd >= ZVC_FB_FD_INF) return ZVC_FB_FD_INF;
    return (uint32_t)fd;
}

/* Read true physical FocusDist even in AF-C / AF-S:
 * Sony only populates Model 11 info 4 key 0x10a when in MF mode.
 * When restore_af != 0 (Stage 0 picking A), restore the user's original AF mode
 * immediately so they can AF onto point B.
 * When restore_af == 0 (Stage 1 picking B), stay in MF directly so we NEVER
 * issue a back-to-back MF -> AF-C -> MF race that Sony drops! */
static uint32_t fb_read_fd_true(uint32_t lo, uint32_t vb, int restore_af, int *out_orig_fmode)
{
    int (*uslp)(uint32_t) = (void *)fb_plt(lo, FB_LIBOBJ_USLEEP);
    int fmode = ((int (*)(void))(uintptr_t)(vb + FB_VIEW_GET_FOCUS_MODE))();
    if (out_orig_fmode) *out_orig_fmode = fmode;
    if (fmode == 1) {
        return fb_read_fd_raw(vb);
    }
    for (int tries = 0; tries < 6; tries++) {
        ((void (*)(int))(uintptr_t)(vb + FB_VIEW_SET_FOCUS_MODE))(1);
        uslp(140000u);
        if (((int (*)(void))(uintptr_t)(vb + FB_VIEW_GET_FOCUS_MODE))() == 1) break;
    }
    uint32_t fd = fb_read_fd_raw(vb);
    if (restore_af) {
        ((void (*)(int))(uintptr_t)(vb + FB_VIEW_SET_FOCUS_MODE))(fmode);
    }
    fb_diag_log("fb_mf_pulse", (uint32_t)fmode | ((uint32_t)restore_af << 8), fd, 0);
    return fd;
}

/* Actively verify FocusMode == 1 (MF) before any FocusDrive / StepFocus command.
 * Prevents Sony's async setFocusMode() from silently leaving the camera in AF-C. */
static int fb_ensure_mf(uint32_t lo, uint32_t vb, int *io_held, int *io_orig)
{
    int (*uslp)(uint32_t) = (void *)fb_plt(lo, FB_LIBOBJ_USLEEP);
    int cur = ((int (*)(void))(uintptr_t)(vb + FB_VIEW_GET_FOCUS_MODE))();
    if (!*io_held && cur != 1) {
        *io_orig = cur;
        *io_held = 1;
    }
    if (cur == 1) return 1;
    for (int tries = 0; tries < 10 && g_fb_armed; tries++) {
        ((void (*)(int))(uintptr_t)(vb + FB_VIEW_SET_FOCUS_MODE))(1);
        uslp(150000u);
        cur = ((int (*)(void))(uintptr_t)(vb + FB_VIEW_GET_FOCUS_MODE))();
        if (cur == 1) {
            uslp(120000u); /* let lens motor controller settle in MF */
            fb_diag_log("fb_mf_ok", (uint32_t)(tries + 1), fb_read_fd_raw(vb), 0);
            return 1;
        }
    }
    fb_diag_log("fb_mf_fail", (uint32_t)cur, 0u, -1);
    return 0;
}

static void fb_focus_drive(uint32_t vb, int far, int speed)
{
    if (!vb) return;
    void *(*op_new)(uint32_t) = (void *)fb_plt(vb, FB_VIEW_OP_NEW);
    void (*pl_ctor)(void *, uint32_t) = (void *)fb_plt(vb, FB_VIEW_PARAMLIST_CTOR);
    void (*pi_ctor)(void *, int) = (void *)(uintptr_t)(vb + FB_VIEW_PARAMINT_VCTOR);
    void (*pl_add)(void *, uint32_t, void *) = (void *)fb_plt(vb, FB_VIEW_PARAMLIST_ADD);
    void (*req_exec)(int, uint32_t, void *) = (void *)fb_plt(vb, FB_VIEW_REQ_EXEC);

    void *list = op_new(20u);
    if (!list) return;
    pl_ctor(list, 0u);
    void *p_spd = op_new(20u);
    void *p_dir = op_new(20u);
    if (p_spd && p_dir) {
        pi_ctor(p_spd, speed);
        pl_add(list, 0x162u, p_spd);
        pi_ctor(p_dir, far ? 1 : 0);
        pl_add(list, 0x161u, p_dir);
    }
    req_exec(11, 25u, list);
}

static uint32_t fb_pulses_for_width(uint32_t w)
{
    switch (w) {
    case 1u:  return 1u;
    case 2u:  return 2u;
    case 3u:  return 3u;
    case 4u:  return 4u;
    case 5u:  return 6u;
    case 6u:  return 8u;
    case 7u:  return 10u;
    case 8u:  return 12u;
    case 9u:  return 16u;
    case 10u: return 20u;
    default:  return 4u;
    }
}

uint32_t zvc_fb_shots_value(uint32_t idx)
{
    static const uint16_t k_shots[ZVC_FB_SHOTS_OPT_COUNT] = {
        3u, 5u, 8u, 10u, 15u, 20u, 30u, 40u, 50u, 75u, 100u, 150u
    };
    return idx < ZVC_FB_SHOTS_OPT_COUNT ? (uint32_t)k_shots[idx] : 20u;
}

uint32_t zvc_fb_interval_sec(uint32_t idx)
{
    switch (idx) {
    case 0u: return 0u;
    case 1u: return 1u;
    case 2u: return 2u;
    case 3u: return 5u;
    default: return 0u;
    }
}

ZvcFbConfig *zvc_fb_config(void) { fb_load_cfg(); return &g_fb_cfg; }
int zvc_fb_is_armed(void) { return g_fb_armed != 0u && !g_fb_picker_only; }
int zvc_fb_has_valid_ab(void) { return g_fb_cfg.fd_a > 0u && g_fb_cfg.fd_b > g_fb_cfg.fd_a; }

uint32_t zvc_fb_estimate_ab_shots(uint32_t fd_a, uint32_t fd_b, uint32_t step_width)
{
    if (fd_a == 0u || fd_b <= fd_a) return 0u;
    uint32_t inv_a = (fd_a >= ZVC_FB_FD_INF) ? 0u : fb_udiv(1000000u, fd_a);
    uint32_t inv_b = (fd_b >= ZVC_FB_FD_INF) ? 0u : fb_udiv(1000000u, fd_b);
    if (inv_a <= inv_b) return 2u;
    uint32_t delta_md = inv_a - inv_b;
    uint32_t pulses = fb_pulses_for_width(step_width);
    /* Calibrated on live ZV-E10 logs (~13 mD per StepFocus pulse) */
    uint32_t md_per_shot = pulses * 13u;
    if (md_per_shot == 0u) md_per_shot = 1u;
    uint32_t est = 1u + fb_udiv(delta_md + md_per_shot - 1u, md_per_shot);
    if (est < 2u) est = 2u;
    if (est > 200u) est = 200u;
    return est;
}

static char *fb_append_str(char *p, const char *s)
{
    while (*s) *p++ = *s++;
    return p;
}

static char *fb_append_u32(char *p, uint32_t v)
{
    char tmp[12];
    int n = 0;
    if (v == 0u) { *p++ = '0'; return p; }
    while (v > 0u && n < 10) {
        uint32_t q = fb_udiv(v, 10u);
        tmp[n++] = (char)('0' + (v - q * 10u));
        v = q;
    }
    while (n > 0) *p++ = tmp[--n];
    return p;
}

char *zvc_fb_format_dist(char *p, uint32_t mm, int ascii_inf)
{
    if (mm == 0u) return fb_append_str(p, "--");
    if (mm >= ZVC_FB_FD_INF) {
        return fb_append_str(p, ascii_inf ? "^" : "\xe2\x88\x9e");
    }
    if (mm < 1000u) {
        uint32_t cm = fb_udiv(mm + 5u, 10u);
        if (cm >= 100u) return fb_append_str(p, "1.0m");
        *p++ = '0'; *p++ = '.';
        uint32_t tens = fb_udiv(cm, 10u);
        *p++ = (char)('0' + tens);
        *p++ = (char)('0' + (cm - tens * 10u));
        *p++ = 'm';
        return p;
    }
    if (mm < 10000u) {
        uint32_t dm = fb_udiv(mm + 50u, 100u);
        uint32_t m  = fb_udiv(dm, 10u);
        uint32_t f  = dm - m * 10u;
        p = fb_append_u32(p, m);
        *p++ = '.';
        *p++ = (char)('0' + f);
        *p++ = 'm';
        return p;
    }
    uint32_t m = fb_udiv(mm + 500u, 1000u);
    p = fb_append_u32(p, m);
    *p++ = 'm';
    return p;
}

/* Compact range formatter: "0.34-5.1m" (omits redundant 'm' on near end when far end has 'm') */
static char *fb_append_range(char *p, uint32_t fd_a, uint32_t fd_b)
{
    char *s0 = p;
    p = zvc_fb_format_dist(p, fd_a, 1);
    if (p > s0 && p[-1] == 'm' && fd_b < ZVC_FB_FD_INF) p--;
    *p++ = '-';
    p = zvc_fb_format_dist(p, fd_b, 1);
    return p;
}

static void fb_hud_ab_picker(uint32_t mode, uint32_t stage, int is_mf, uint32_t cur_fd,
                             uint32_t fd_a, uint32_t fd_b, uint32_t step_w, uint32_t shots, int blink_dim)
{
    (void)mode; (void)is_mf; (void)cur_fd; (void)fd_b; (void)step_w; (void)shots;
    char buf[44];
    char *p = buf;
    p = fb_append_str(p, "FB ");
    if (stage == 0u) {
        p = fb_append_str(p, "<SET A> {B:--}");
    } else {
        p = fb_append_str(p, "A:");
        p = zvc_fb_format_dist(p, fd_a, 1);
        p = fb_append_str(p, " <SET B>");
    }
    *p = '\0';
    zvc_osd_hud_set_text_ex(buf, blink_dim);
}

static void fb_hud_ready_ex(uint32_t mode, uint32_t fd_a, uint32_t fd_b, uint32_t step_w, uint32_t shots, int with_shutter)
{
    char buf[44];
    char *p = buf;
    p = fb_append_str(p, "FB ");
    if (mode != ZVC_FB_MODE_MANUAL && fd_a > 0u && fd_b > fd_a) {
        p = fb_append_range(p, fd_a, fd_b);
        if (with_shutter) {
            *p++ = ' ';
            if (mode == ZVC_FB_MODE_AB_STEP) {
                *p++ = 'W';
                p = fb_append_u32(p, step_w);
                p = fb_append_str(p, " (READY)");
            } else {
                p = fb_append_u32(p, shots);
                p = fb_append_str(p, "P (READY)");
            }
        }
    } else {
        p = fb_append_u32(p, shots);
        if (with_shutter) p = fb_append_str(p, "P (READY)");
        else              *p++ = 'P';
    }
    *p = '\0';
    zvc_osd_hud_set_text(buf);
}

static void fb_hud_ready(uint32_t mode, uint32_t fd_a, uint32_t fd_b, uint32_t step_w, uint32_t shots)
{
    fb_hud_ready_ex(mode, fd_a, fd_b, step_w, shots, 1);
}

static void fb_hud_shot(uint32_t mode, uint32_t cur, uint32_t tot, uint32_t fd_a, uint32_t fd_b)
{
    char buf[44];
    char *p = buf;
    p = fb_append_str(p, "FB ");
    p = fb_append_u32(p, cur);
    if (mode == ZVC_FB_MODE_AB_STEP) {
        *p++ = 'P';
    } else {
        *p++ = '/';
        p = fb_append_u32(p, tot);
    }
    if (mode != ZVC_FB_MODE_MANUAL && fd_a > 0u && fd_b > fd_a) {
        *p++ = ' ';
        p = fb_append_range(p, fd_a, fd_b);
    }
    *p = '\0';
    zvc_osd_hud_set_text(buf);
}

static int fb_send_key(uint32_t lo, uint32_t key, uint32_t state)
{
    uint32_t *msg = (uint32_t *)0;
    int (*valloc)(uint32_t, uint32_t **, uint32_t, uint32_t) = (void *)fb_plt(lo, FB_LIBOBJ_OSAL_VALLOC);
    int (*snd)(uint32_t, void *) = (void *)fb_plt(lo, FB_LIBOBJ_OSAL_SND);
    if (valloc(FB_OSAL_Q_INFRA_INPUT, &msg, 0x10u, 1u) != 0 || !msg) return -1;
    msg[0] = key;
    msg[1] = 0u;
    msg[2] = state;
    msg[3] = 0u;
    msg[-1] = FB_OSAL_MSG_PHY_KEY;
    return snd(FB_OSAL_Q_INFRA_INPUT, msg);
}

static int fb_step_once(uint32_t lo, int far)
{
    void *(*get_hdl)(uint32_t) = (void *)(uintptr_t)(lo + FB_LIBOBJ_GET_OBJ_HDL);
    void *cam = get_hdl(FB_OBJID_CAMERA);
    if (!cam) return -1;
    uint32_t cmd[4], reply[4], param[4];
    ((void (*)(void *, uint32_t, uint32_t))fb_plt(lo, FB_LIBOBJ_OBJMSG_CTOR2))(cmd, FB_MSG_CAT_CAMERA, FB_MSG_ID_STEP_FOCUS);
    ((void (*)(void *))fb_plt(lo, FB_LIBOBJ_OBJMSG_CTOR0))(reply);
    ((void (*)(void *, int32_t))fb_plt(lo, FB_LIBOBJ_PARAMINT_CTOR))(param, far ? (int32_t)FB_VAL_STEP_FAR : (int32_t)FB_VAL_STEP_NEAR);
    ((void (*)(void *, uint32_t, const void *))fb_plt(lo, FB_LIBOBJ_OBJMSG_ADDP))(cmd, FB_PARAM_STEP_DIR, param);
    ((void (*)(void *))fb_plt(lo, FB_LIBOBJ_PARAMINT_DTOR))(param);
    int rc = ((int (*)(void *, void *, void *))fb_plt(lo, FB_LIBOBJ_ISSUE_SYNC))(cam, cmd, reply);
    ((void (*)(void *))fb_plt(lo, FB_LIBOBJ_OBJMSG_DTOR))(reply);
    ((void (*)(void *))fb_plt(lo, FB_LIBOBJ_OBJMSG_DTOR))(cmd);
    return rc;
}

static int fb_should_abort(uint32_t vb)
{
    if (!g_fb_armed) return 1;
    if (((int (*)(void))(uintptr_t)(vb + FB_VIEW_MENU_EXIST))() != 0) return 1;
    if (((int (*)(void))(uintptr_t)(vb + FB_VIEW_PB_EXIST))() != 0) return 1;
    if (((int (*)(void))fb_plt(vb, FB_VIEW_MOVIE_PLT))() != 0) return 1;
    return 0;
}

static void fb_sleep_ms(uint32_t lo, uint32_t ms)
{
    int (*uslp)(uint32_t) = (void *)fb_plt(lo, FB_LIBOBJ_USLEEP);
    uint32_t chunks = (ms + 49u) / 50u;
    for (uint32_t i = 0; i < chunks && g_fb_armed; i++) {
        uslp(50000u);
    }
}

/* Closed-loop 3-stage adaptive diopter-residual focus controller.
 * Computes real-time diopter error delta_md = |1e6/cur - 1e6/tgt| and scales
 * step cadence + readout polling smoothly:
 *   > 180 mD : fast cruise   ( 2ms/step, poll every 6 steps)
 *   50..180  : medium brake  ( 6ms/step, poll every 2 steps)
 *   <= 50 mD : fine settle   (14ms/step, poll every 1 step -> zero overshoot!) */
static uint32_t fb_drive_to_fd(uint32_t lo, uint32_t vb, uint32_t tgt_fd, int go_near, int32_t *net_steps)
{
    int (*uslp)(uint32_t) = (void *)fb_plt(lo, FB_LIBOBJ_USLEEP);
    uint32_t cur = fb_read_fd_raw(vb);
    if (cur == 0u || tgt_fd == 0u) return cur;

    uint32_t inv_tgt = (tgt_fd >= ZVC_FB_FD_INF) ? 0u : fb_udiv(1000000u, tgt_fd);
    uint32_t prev = cur;
    uint32_t stall_steps = 0u;
    uint32_t since_poll = 0u;
    uint32_t moved = 0u;
    int dir = go_near ? 0 : 1;

    for (uint32_t g = 0u; g < 3000u && !fb_should_abort(vb); g++) {
        if (go_near) {
            if (cur <= tgt_fd) break;
        } else {
            if (cur >= tgt_fd || cur >= ZVC_FB_FD_INF) break;
        }
        uint32_t inv_cur = (cur >= ZVC_FB_FD_INF) ? 0u : fb_udiv(1000000u, cur);
        uint32_t delta_md = (inv_cur > inv_tgt) ? (inv_cur - inv_tgt) : (inv_tgt - inv_cur);
        uint32_t step_us, poll_every;
        if (delta_md > 220u) {
            step_us = 2000u; poll_every = 6u;
        } else if (delta_md > 80u) {
            step_us = 12000u; poll_every = 2u;
        } else {
            /* Match lens Model 11 ~60ms readout latency to prevent far-end B overshoot */
            step_us = 35000u; poll_every = 1u;
        }

        if (fb_step_once(lo, dir) != 0) break;
        moved++;
        since_poll++;
        if (net_steps) *net_steps += go_near ? -1 : 1;
        uslp(step_us);

        if (since_poll >= poll_every) {
            cur = fb_read_fd_raw(vb);
            int progressed = go_near ? (cur > 0u && cur < prev) : (cur > prev);
            if (progressed) {
                stall_steps = 0u;
                prev = cur;
            } else {
                stall_steps += since_poll;
                if (stall_steps >= 240u) break;
            }
            since_poll = 0u;
        }
    }
    uslp(40000u);
    cur = fb_read_fd_raw(vb);
    fb_diag_log("fb_drive", (uint32_t)go_near | (moved << 8), cur, (int32_t)tgt_fd);
    return cur;
}

static void *fb_worker(void *arg)
{
    (void)arg;
    uint32_t lo = g_fb_libobj_base;
    uint32_t vb = g_fb_view_base;
    int (*uslp)(uint32_t) = (void *)fb_plt(lo, FB_LIBOBJ_USLEEP);

    uint32_t picker_only = g_fb_picker_only;
    uint32_t mode        = g_fb_cfg.mode;
    uint32_t step_w      = zvc_fb_cur_step_width();
    uint32_t pulses      = fb_pulses_for_width(step_w);
    uint32_t shots       = zvc_fb_shots_value(zvc_fb_cur_shots_idx());
    uint32_t order       = g_fb_cfg.order;
    uint32_t intv_ms     = zvc_fb_interval_sec(g_fb_cfg.interval_idx) * 1000u;
    uint32_t want_ael    = g_fb_cfg.ael_lock;
    uint32_t want_ret    = g_fb_cfg.return_origin;
    uint32_t fd_a        = g_fb_cfg.fd_a;
    uint32_t fd_b        = g_fb_cfg.fd_b;

    zvc_osd_hud_install(lo, vb);
    /* Wait up to 2.5s for Menu (and Playback, if entered from PB) to finish closing */
    for (uint32_t mw = 0u; mw < 50u && g_fb_armed; mw++) {
        if (((int (*)(void))(uintptr_t)(vb + FB_VIEW_MENU_EXIST))() == 0 &&
            ((int (*)(void))(uintptr_t)(vb + FB_VIEW_PB_EXIST))() == 0) break;
        uslp(50000u);
    }
    fb_sleep_ms(lo, 150u);
    uint32_t start_seq = fb_ws_seq();

    int standby_mf_held = 0;
    int standby_orig_fmode = 0;
    int locked_ael = 0;

    /* ---- Mode A: Dedicated A->B Range Setup Wizard ---- */
    if (picker_only) {
        fb_ev_hook_install(lo);
        uint32_t last_ok = __atomic_load_n(&g_fb_ok_seq, __ATOMIC_ACQUIRE);
        __atomic_store_n(&g_fb_key_yielded, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_fb_ok_hijack, 1u, __ATOMIC_RELEASE);
        fb_diag_log("fb_picker_on", mode, fd_a, (int32_t)fd_b);

        uint32_t stage = 0u;
        uint32_t tmp_a = 0u, tmp_b = 0u;
        int picked_both = 0;
        int was_in_lv = zvc_osd_hud_is_liveview();
        /* 60s safety timeout (1200 * 50ms) */
        for (uint32_t tick = 0u; tick < 1200u && g_fb_armed; tick++) {
            if (fb_should_abort(vb) || fb_ws_seq() != start_seq) {
                fb_diag_log("fb_picker_exit", stage, 0u, 0);
                goto done_clean;
            }
            int now_in_lv = zvc_osd_hud_is_liveview();
            if (now_in_lv && !was_in_lv) {
                /* Returned from Creative Style / Mode / sub-view to pure LiveView -> auto-resume! */
                __atomic_store_n(&g_fb_key_yielded, 0u, __ATOMIC_RELEASE);
            }
            was_in_lv = now_in_lv;
            if (!now_in_lv || fb_sub_overlay_open(vb)) {
                /* Non-LiveView screen: osd_hud automatically hides the pill cleanly */
                tick = 0u;
                uslp(50000u);
                continue;
            }
            if (__atomic_load_n(&g_fb_key_yielded, __ATOMIC_ACQUIRE)) {
                /* User pressed a non-View-switching key (e.g. inline popup) -> hide pill & yield OK until S1 */
                zvc_osd_hud_clear();
                tick = 0u;
                uslp(50000u);
                continue;
            }
            int is_mf = (((int (*)(void))(uintptr_t)(vb + FB_VIEW_GET_FOCUS_MODE))() == 1);
            uint32_t cur_ok = __atomic_load_n(&g_fb_ok_seq, __ATOMIC_ACQUIRE);
            if (cur_ok != last_ok) {
                last_ok = cur_ok;
                if (stage == 0u) {
                    uint32_t true_fd = fb_read_fd_true(lo, vb, 1, (int *)0);
                    if (true_fd > 0u) {
                        tmp_a = true_fd;
                        stage = 1u;
                        fb_diag_log("fb_pick_a", tmp_a, (uint32_t)is_mf, 0);
                    }
                } else {
                    int orig_fm = 1;
                    /* Stay in MF when locking B so we immediately park at A without MF->AF->MF race */
                    uint32_t true_fd = fb_read_fd_true(lo, vb, 0, &orig_fm);
                    if (true_fd > 0u && true_fd != tmp_a) {
                        if (orig_fm != 1) {
                            standby_orig_fmode = orig_fm;
                            standby_mf_held = 1;
                        }
                        if (true_fd < tmp_a) { tmp_b = tmp_a; tmp_a = true_fd; }
                        else                 { tmp_b = true_fd; }
                        g_fb_cfg.fd_a = tmp_a;
                        g_fb_cfg.fd_b = tmp_b;
                        fd_a = tmp_a;
                        fd_b = tmp_b;
                        fb_diag_log("fb_pick_b", tmp_a, tmp_b, orig_fm);
                        __atomic_store_n(&g_fb_ok_hijack, 0u, __ATOMIC_RELEASE);
                        picked_both = 1;
                        break;
                    } else if (orig_fm != 1) {
                        /* Invalid/duplicate B -> restore AF so user can refocus */
                        ((void (*)(int))(uintptr_t)(vb + FB_VIEW_SET_FOCUS_MODE))(orig_fm);
                    }
                }
                tick = 0u;
            }
            if ((tick & 3u) == 0u) {
                uint32_t live_fd = is_mf ? fb_read_fd_raw(vb) : 0u;
                /* Solid warm amber highlight (no blink) so static scenes never freeze mid-blink */
                fb_hud_ab_picker(mode, stage, is_mf, live_fd, tmp_a, tmp_b, step_w, shots, 0);
            }
            uslp(50000u);
        }
        if (!picked_both) goto done_clean;
        /* Fall straight through to Mode B: auto-park at A and stay in LiveView ready for shutter! */
    }

    /* ---- Mode B: Focus Bracketing Shooting Standby (NEVER hijacks OK!) ---- */
    if (mode != ZVC_FB_MODE_MANUAL && fd_a > 0u && fd_b > fd_a) {
        /* Show locked A-B range immediately (native MF bar below shows live return progress) */
        fb_hud_ready_ex(mode, fd_a, fd_b, step_w, shots, 0);
        /* Actively verify MF mode (with retry) before driving lens back to A */
        if (fb_ensure_mf(lo, vb, &standby_mf_held, &standby_orig_fmode)) {
            uint32_t now_fd = fb_read_fd_raw(vb);
            if (now_fd > fd_a + (fd_a >> 4)) {
                /* Stage 1: fast native FocusDrive(near, speed=3) at 15ms cadence (~3x faster) */
                uint32_t prev_fast = now_fd;
                uint32_t fast_stall = 0u;
                uint32_t fast_pulses = 0u;
                uint32_t fast_stop_fd = fd_a + (fd_a >> 3);
                for (uint32_t k = 0u; k < 240u && !fb_should_abort(vb); k++) {
                    uint32_t cur = fb_read_fd_raw(vb);
                    if (cur > 0u && cur <= fast_stop_fd) break;
                    fb_focus_drive(vb, 0, 3);
                    fast_pulses++;
                    uslp(15000u);
                    cur = fb_read_fd_raw(vb);
                    if (cur > 0u && cur < prev_fast) {
                        prev_fast = cur;
                        fast_stall = 0u;
                    } else if (++fast_stall >= 20u) {
                        break;
                    }
                }
                uslp(80000u);
                uint32_t mid_fd = fb_read_fd_raw(vb);
                fb_diag_log("fb_fast_a", fast_pulses, mid_fd, (int32_t)fd_a);

                /* Stage 2: precise closed-loop micro-step fine tune onto A */
                uint32_t landed = mid_fd;
                if (mid_fd > fd_a + (fd_a >> 5)) {
                    landed = fb_drive_to_fd(lo, vb, fd_a, 1, (int32_t *)0);
                } else if (mid_fd > 0u && mid_fd + (fd_a >> 4) < fd_a) {
                    landed = fb_drive_to_fd(lo, vb, fd_a, 0, (int32_t *)0);
                }
                fb_diag_log("fb_park_a", now_fd, landed, (int32_t)fd_a);
            }
        }
    }

    start_seq = fb_ws_seq();
    fb_diag_log("fb_armed", (mode << 24) | (pulses << 16) | shots, fd_a, (int32_t)fd_b);
    fb_hud_ready(mode, fd_a, fd_b, step_w, shots);

    while (g_fb_armed) {
        if (fb_should_abort(vb)) {
            fb_diag_log("fb_wait_abort", start_seq, fb_ws_seq(), 0);
            goto done_clean;
        }
        if (fb_ws_seq() != start_seq) break;
        uslp(50000u);
    }
    if (!g_fb_armed) goto done_clean;

    uint32_t est_shots = (mode == ZVC_FB_MODE_AB_STEP)
                             ? zvc_fb_estimate_ab_shots(fd_a, fd_b, step_w)
                             : shots;
    uint32_t max_shots = (mode == ZVC_FB_MODE_AB_STEP) ? 200u : shots;

    /* Shot 1 saved! Guarantee MF (readback verified) & wait 350ms for LiveView metering
     * to recover from Shot 1's shutter blackout BEFORE locking AEL.
     * Verified via viewUnified2.so (0x1c5df0): setAel(0)=Normal AEL (keeps user's metering),
     * setAel(1)=AEL OFF, setAel(2)=Spot AEL! */
    fb_ensure_mf(lo, vb, &standby_mf_held, &standby_orig_fmode);
    int orig_ael = ((int (*)(void))(uintptr_t)(vb + FB_VIEW_GET_AEL))();
    if (want_ael && orig_ael == 1) {
        uslp(350000u);
        if (!fb_should_abort(vb)) {
            ((void (*)(int))(uintptr_t)(vb + FB_VIEW_SET_AEL))(0); /* 0 = Normal AEL Lock ON */
            locked_ael = 1;
            uslp(50000u);
        }
    }

    uint32_t orig_fd = fb_read_fd_raw(vb);
    uint32_t start_fd = (orig_fd > 0u && orig_fd < ZVC_FB_FD_INF) ? orig_fd : fd_a;
    uint32_t inv_start = (start_fd > 0u && start_fd < ZVC_FB_FD_INF) ? fb_udiv(1000000u, start_fd) : 0u;
    uint32_t inv_b     = (fd_b > 0u && fd_b < ZVC_FB_FD_INF) ? fb_udiv(1000000u, fd_b) : 0u;
    fb_diag_log("fb_shot1_ok", (uint32_t)standby_orig_fmode, orig_fd, (int32_t)fb_ws_seq());
    fb_hud_shot(mode, 1u, est_shots, fd_a, fd_b);

    int32_t net_steps = 0;
    uint32_t shots_taken = 1u;
    uint32_t stall_cnt = 0u;
    uint32_t stall_limit = (pulses <= 4u) ? 4u : 2u;

    for (uint32_t i = 1u; i < max_shots && !fb_should_abort(vb); i++) {
        uint32_t wait_ms = intv_ms > 300u ? intv_ms : 300u;
        uint32_t chunks = (wait_ms + 49u) / 50u;
        for (uint32_t c = 0; c < chunks && !fb_should_abort(vb); c++) uslp(50000u);
        if (fb_should_abort(vb)) break;

        uint32_t fd_before = fb_read_fd_raw(vb);
        int hit_end = 0;

        if (mode == ZVC_FB_MODE_AB_FIXED) {
            /* Always stay in closed-loop A->B interpolation; never fall through to blind fixed steps */
            if (inv_start <= inv_b || max_shots <= 1u) {
                fb_diag_log("fb_ab_done_early", start_fd, fd_b, 0);
                break;
            }
            uint32_t inv_tgt = inv_start - fb_udiv((inv_start - inv_b) * i, max_shots - 1u);
            uint32_t tgt_fd = (inv_tgt > 0u) ? fb_udiv(1000000u, inv_tgt) : ZVC_FB_FD_INF;
            if (tgt_fd > fd_b) tgt_fd = fd_b;
            uint32_t cur_fd = fb_drive_to_fd(lo, vb, tgt_fd, 0, &net_steps);
            if (cur_fd >= fd_b || cur_fd >= ZVC_FB_FD_INF) hit_end = 1;
        } else {
            int far = (mode == ZVC_FB_MODE_MANUAL && order != 0u) ? ((i & 1u) ? 0 : 1) : 1;
            uint32_t n_steps = (mode == ZVC_FB_MODE_MANUAL && order != 0u) ? (i * pulses) : pulses;
            for (uint32_t s = 0; s < n_steps && !fb_should_abort(vb); s++) {
                int rc = fb_step_once(lo, far);
                if (rc != 0) {
                    fb_diag_log("fb_step_end", i, s, rc);
                    hit_end = 1;
                    break;
                }
                net_steps += far ? 1 : -1;
                uslp(35000u);
            }
        }

        uslp(60000u);
        uint32_t fd_after = fb_read_fd_raw(vb);
        fb_diag_log("fb_fd_step", fd_before, fd_after, (int32_t)net_steps);

        if (mode == ZVC_FB_MODE_AB_STEP && fd_after >= fd_b) {
            hit_end = 1;
        } else if (mode != ZVC_FB_MODE_AB_FIXED && !(mode == ZVC_FB_MODE_MANUAL && order != 0u)) {
            if (fd_after >= ZVC_FB_FD_INF) {
                fb_diag_log("fb_inf_hit", i, fd_after, (int32_t)net_steps);
                hit_end = 1;
            } else if (fd_before > 0u && (fd_after == 0u || fd_after <= fd_before)) {
                stall_cnt++;
                if (stall_cnt >= stall_limit) {
                    fb_diag_log("fb_inf_stall", i, fd_after, (int32_t)stall_cnt);
                    hit_end = 1;
                }
            } else {
                stall_cnt = 0u;
            }
        }

        if (fb_should_abort(vb)) break;
        fb_hud_shot(mode, i + 1u, est_shots, fd_a, fd_b);

        uint32_t prev_seq = fb_ws_seq();
        fb_send_key(lo, FB_KEY_REMOTE_S1, 1u);
        uslp(120000u);
        fb_send_key(lo, FB_KEY_REMOTE_S2, 1u);
        uslp(50000u);
        fb_send_key(lo, FB_KEY_REMOTE_S2, 0u);
        uslp(40000u);
        fb_send_key(lo, FB_KEY_REMOTE_S1, 0u);

        int saved = 0;
        for (uint32_t w = 0; w < 300u && !fb_should_abort(vb); w++) {
            if (fb_ws_seq() != prev_seq) { saved = 1; break; }
            uslp(50000u);
        }
        if (saved) shots_taken = i + 1u;
        fb_diag_log("fb_shot", i + 1u, (uint32_t)net_steps, saved);
        if (!saved || hit_end) break;
    }

    if (want_ret && net_steps != 0 && !fb_should_abort(vb)) {
        zvc_osd_hud_set_text("FB RESET...");
        int back_far = (net_steps < 0) ? 1 : 0;
        if (orig_fd > 0u && orig_fd < ZVC_FB_FD_INF && !back_far) {
            for (uint32_t k = 0; k < 25u && !fb_should_abort(vb); k++) {
                uint32_t cur = fb_read_fd_raw(vb);
                if (cur > 0u && cur <= orig_fd) break;
                fb_focus_drive(vb, 0, 3);
                uslp(60000u);
            }
        } else {
            uint32_t back_n = (uint32_t)(net_steps < 0 ? -net_steps : net_steps);
            if (back_n > 60u) back_n = 60u;
            for (uint32_t s = 0; s < back_n && !fb_should_abort(vb); s++) {
                if (fb_step_once(lo, back_far) != 0) break;
                uslp(25000u);
            }
        }
    }

    fb_diag_log("fb_done", shots_taken, (uint32_t)net_steps, 0);

done_clean:
    if (locked_ael) ((void (*)(int))(uintptr_t)(vb + FB_VIEW_SET_AEL))(1); /* 1 = AEL OFF */
    if (standby_mf_held) ((void (*)(int))(uintptr_t)(vb + FB_VIEW_SET_FOCUS_MODE))(standby_orig_fmode);
    __atomic_store_n(&g_fb_key_yielded, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_fb_ok_hijack, 0u, __ATOMIC_RELEASE);
    zvc_osd_hud_clear();
    g_fb_picker_only = 0u;
    g_fb_armed = 0u;
    __atomic_store_n(&g_fb_worker_busy, 0u, __ATOMIC_RELEASE);
    return (void *)0;
}

static int fb_launch(uint32_t libobj_base, uint32_t view_base, uint32_t picker_only)
{
    if (!libobj_base || !view_base) return -1;
    if (__atomic_load_n(&g_fb_worker_busy, __ATOMIC_ACQUIRE)) return -2;
    fb_load_cfg();
    g_fb_libobj_base = libobj_base;
    g_fb_view_base   = view_base;
    g_fb_picker_only = picker_only;
    g_fb_armed       = 1u;
    __atomic_store_n(&g_fb_worker_busy, 1u, __ATOMIC_RELEASE);

    /* Pre-arm OSD HUD synchronously BEFORE Menu closes so the pill paints on the
     * very first LiveView frame (even when the camera is completely stationary!). */
    zvc_osd_hud_install(libobj_base, view_base);
    uint32_t step_w = zvc_fb_cur_step_width();
    uint32_t shots  = zvc_fb_shots_value(zvc_fb_cur_shots_idx());
    if (picker_only) {
        /* Entering A->B Range Setup always clears any previous A/B range immediately */
        g_fb_cfg.fd_a = 0u;
        g_fb_cfg.fd_b = 0u;
        fb_hud_ab_picker(g_fb_cfg.mode, 0u, 0, 0u, 0u, 0u, step_w, shots, 0);
    } else {
        fb_hud_ready(g_fb_cfg.mode, g_fb_cfg.fd_a, g_fb_cfg.fd_b, step_w, shots);
    }

    uint32_t tid = 0u;
    int (*pcreate)(uint32_t *, void *, void *(*)(void *), void *) = (void *)fb_plt(libobj_base, FB_LIBOBJ_PTHREAD_CREATE);
    int (*pdetach)(uint32_t) = (void *)fb_plt(libobj_base, FB_LIBOBJ_PTHREAD_DETACH);
    if (pcreate(&tid, (void *)0, fb_worker, (void *)0) != 0) {
        zvc_osd_hud_clear();
        g_fb_picker_only = 0u;
        g_fb_armed = 0u;
        __atomic_store_n(&g_fb_worker_busy, 0u, __ATOMIC_RELEASE);
        return -3;
    }
    pdetach(tid);
    return 0;
}

int zvc_fb_start(uint32_t libobj_base, uint32_t view_base)
{
    return fb_launch(libobj_base, view_base, 0u);
}

int zvc_fb_start_ab_picker(uint32_t libobj_base, uint32_t view_base)
{
    return fb_launch(libobj_base, view_base, 1u);
}

void zvc_fb_ensure_ev_hook(uint32_t libobj_base, uint32_t view_base)
{
    if (!libobj_base || !view_base) return;
    g_fb_libobj_base = libobj_base;
    g_fb_view_base   = view_base;
    fb_ev_hook_install(libobj_base);
}

/* If the user opened MENU from Playback and started Double Exposure / Focus Bracketing,
 * send a brief half-shutter S1 tap so Sony cleanly exits Playback into LiveView. */
void zvc_fb_kick_to_rec(uint32_t libobj_base, uint32_t view_base)
{
    if (!libobj_base || !view_base) return;
    if (((int (*)(void))(uintptr_t)(view_base + FB_VIEW_PB_EXIST))() == 0) return;
    int (*uslp)(uint32_t) = (void *)fb_plt(libobj_base, FB_LIBOBJ_USLEEP);
    fb_send_key(libobj_base, FB_KEY_REMOTE_S1, 1u);
    uslp(30000u);
    fb_send_key(libobj_base, FB_KEY_REMOTE_S1, 0u);
}

void zvc_fb_cancel(void)
{
    __atomic_store_n(&g_fb_ok_hijack, 0u, __ATOMIC_RELEASE);
    g_fb_armed = 0u;
    zvc_osd_hud_clear();
}
