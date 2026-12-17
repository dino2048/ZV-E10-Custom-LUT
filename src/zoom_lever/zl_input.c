/* SPDX-License-Identifier: GPL-3.0-or-later */
/* W/T zoom lever input filter, mode dial key routing, and C4/FocusHold virtual slot planner.
 * Adapted from nolan2628/ZVE10-Plugin (src/zvp_input_hook.c & src/zvp_recovery.c, GPLv3).
 */
#include "zl_input.h"

typedef struct {
    uint8_t needs_slot;
    uint8_t still_fid;
    uint8_t movie_fid;
} ZvlFuncMeta;

/* Verified FW 2.02/2.03 Sony Backup-layer Custom Key FuncIDs (viewUnified2.so getFuncEvent) */
static const ZvlFuncMeta k_func_meta[ZVL_FUNC_COUNT] = {
    [ZVL_FUNC_STOCK]           = { 0u, 0x00u, 0x00u },
    [ZVL_FUNC_MODE_DIAL]       = { 0u, 0x00u, 0x00u },
    [ZVL_FUNC_DISABLE]         = { 0u, 0x00u, 0x00u },
    [ZVL_FUNC_EXP_FOCUS]       = { 1u, 0x1Du, 0x1Du }, /* Focus Magnifier */
    [ZVL_FUNC_WB]              = { 1u, 0x0Bu, 0x0Bu }, /* White Balance */
    [ZVL_FUNC_AEL]             = { 1u, 0x13u, 0x13u }, /* AEL Toggle */
    [ZVL_FUNC_AF_MF]           = { 1u, 0x18u, 0x18u }, /* AF/MF Toggle */
    [ZVL_FUNC_PEAKING]         = { 1u, 0xA9u, 0xA9u }, /* Peaking Display */
    [ZVL_FUNC_ZEBRA]           = { 1u, 0xA8u, 0xA8u }, /* Zebra Display */
    [ZVL_FUNC_ISO]             = { 1u, 0x08u, 0x08u }, /* ISO */
    [ZVL_FUNC_EXP_COMP]        = { 1u, 0x01u, 0x01u }, /* Exposure Comp */
    [ZVL_FUNC_METERING]        = { 1u, 0x09u, 0x09u }, /* Metering Mode */
    [ZVL_FUNC_DRIVE_MODE]      = { 1u, 0x02u, 0x02u }, /* Drive Mode */
    [ZVL_FUNC_CREATIVE_STYLE]  = { 1u, 0x0Du, 0x0Du }, /* Creative Style */
    [ZVL_FUNC_PICTURE_PROFILE] = { 1u, 0x61u, 0x61u }, /* Picture Profile */
    [ZVL_FUNC_FOCUS_MODE]      = { 1u, 0x04u, 0x04u }, /* Focus Mode */
    [ZVL_FUNC_FOCUS_AREA]      = { 1u, 0x05u, 0x05u }, /* Focus Area */
    [ZVL_FUNC_FACE_DETECT]     = { 1u, 0x07u, 0x07u }, /* Face/Smile Detect */
    [ZVL_FUNC_LOCK_ON_AF]      = { 1u, 0x16u, 0x16u }, /* Object Tracking */
};

static const uint32_t k_vslot_kc[ZVL_VSLOT_COUNT] = {
    ZVL_KEY_CUSTOM4,
    ZVL_KEY_VSLOT_B,
};

static const uint32_t k_vslot_bkids[ZVL_VSLOT_COUNT][2] = {
    { ZVL_BKID_C4_STILL,      ZVL_BKID_C4_MOVIE      },
    { ZVL_BKID_VSLOT_B_STILL, ZVL_BKID_VSLOT_B_MOVIE },
};

void zvl_input_init(ZvlInputState *st)
{
    for (unsigned i = 0; i < sizeof(*st); ++i)
        ((uint8_t *)st)[i] = 0;
    st->w_func = ZVL_FUNC_STOCK;
    st->t_func = ZVL_FUNC_STOCK;
}

void zvl_input_apply_config(ZvlInputState *st, const ZvlConfig *cfg)
{
    if (!st || !cfg) return;
    ZvlFunc wf = (cfg->w_func < ZVL_FUNC_COUNT) ? (ZvlFunc)cfg->w_func : ZVL_FUNC_STOCK;
    ZvlFunc tf = (cfg->t_func < ZVL_FUNC_COUNT) ? (ZvlFunc)cfg->t_func : ZVL_FUNC_STOCK;
    __atomic_store_n(&st->w_func, wf, __ATOMIC_RELEASE);
    __atomic_store_n(&st->t_func, tf, __ATOMIC_RELEASE);
    __atomic_store_n(&st->lever_disabled, cfg->lever_disabled == 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&st->dial_reverse, cfg->dial_reverse != 0u, __ATOMIC_RELEASE);
}

static int alloc_vslot(const ZvlFuncMeta *m, ZvlSlotPlan *plan, uint32_t *out_kc)
{
    const uint32_t limit = ZVL_ENABLE_VSLOT_B ? ZVL_VSLOT_COUNT : 1u;
    for (uint32_t i = 0; i < limit; ++i) {
        if (plan->vslot_used & (uint8_t)(1u << i)) continue;
        plan->vslot_used |= (uint8_t)(1u << i);
        plan->vslot_still_fid[i] = m->still_fid;
        plan->vslot_movie_fid[i] = m->movie_fid;
        *out_kc = k_vslot_kc[i];
        return (int)i;
    }
    plan->slot_overflow = true;
    return -1;
}

void zvl_build_slot_plan(ZvlFunc w_func, ZvlFunc t_func, ZvlSlotPlan *out_plan)
{
    if (!out_plan) return;
    for (unsigned i = 0; i < sizeof(*out_plan); ++i)
        ((uint8_t *)out_plan)[i] = 0;
    if ((unsigned)w_func >= ZVL_FUNC_COUNT) w_func = ZVL_FUNC_STOCK;
    if ((unsigned)t_func >= ZVL_FUNC_COUNT) t_func = ZVL_FUNC_STOCK;

    const ZvlFuncMeta *mw = &k_func_meta[w_func];
    const ZvlFuncMeta *mt = &k_func_meta[t_func];
    if (!mw->needs_slot && !mt->needs_slot) return;

    if (mw->needs_slot && mt->needs_slot && w_func == t_func) {
        if (alloc_vslot(mw, out_plan, &out_plan->w_keycode) >= 0)
            out_plan->t_keycode = out_plan->w_keycode;
        return;
    }
    if (mw->needs_slot)
        (void)alloc_vslot(mw, out_plan, &out_plan->w_keycode);
    if (mt->needs_slot)
        (void)alloc_vslot(mt, out_plan, &out_plan->t_keycode);
}

uint32_t zvl_input_remap_keycode(const ZvlInputState *st, bool is_w)
{
    if (!st) return 0u;
    ZvlSlotPlan plan;
    ZvlFunc wf = __atomic_load_n(&st->w_func, __ATOMIC_ACQUIRE);
    ZvlFunc tf = __atomic_load_n(&st->t_func, __ATOMIC_ACQUIRE);
    zvl_build_slot_plan(wf, tf, &plan);
    return is_w ? plan.w_keycode : plan.t_keycode;
}

bool zvl_is_zoom_keycode(uint32_t kc)
{
    return kc == ZVL_KEY_ZOOM_W || kc == ZVL_KEY_ZOOM_W_AUX ||
           kc == ZVL_KEY_ZOOM_T || kc == ZVL_KEY_ZOOM_T_AUX;
}

bool zvl_is_shutter_event(uint32_t ev_id)
{
    uint32_t base = ev_id & 0xFFFFFFF0u;
    return base == ZVL_KEY_S1 || base == ZVL_KEY_S2 ||
           base == ZVL_KEY_S1_ALT || base == ZVL_KEY_S2_ALT;
}

bool zvl_is_power_event(uint32_t ev_id)
{
    uint32_t base = ev_id & 0xFFFFFFF0u;
    return base == ZVL_KEY_POWER || ev_id == 0x0002u || ev_id == 0x01D2u;
}

static uint32_t process_dial_lever(ZvlDialLever *lever, bool ready,
                                   bool is_aux, bool is_press, bool ccw)
{
    if (is_aux) {
        if (is_press && !lever->aux_down)
            lever->aux_owned = lever->down ? lever->owned : ready;
        lever->aux_down = is_press;
        return lever->aux_owned ? ZVL_ACT_CONSUME_SYS : ZVL_ACT_NONE;
    }

    if (is_press && !lever->down) {
        lever->owned = ready && (!lever->aux_down || lever->aux_owned);
        if (lever->owned) {
            lever->aux_owned = true;
            lever->ccw = ccw;
        }
    }
    bool edge = (lever->down != is_press);
    lever->down = is_press;
    if (lever->owned) {
        uint32_t act = lever->ccw ? ZVL_ACT_MODE_DIAL_W : ZVL_ACT_MODE_DIAL_T;
        return ZVL_ACT_CONSUME_SYS | (edge ? act : ZVL_ACT_NONE);
    }
    return (ready && !is_press && !edge) ? ZVL_ACT_CONSUME_SYS : ZVL_ACT_NONE;
}

static uint32_t process_remap_lever(const ZvlInputState *st, ZvlFunc func,
                                    bool *io_is_down, bool is_aux,
                                    bool is_press, uint32_t remap_act)
{
    /* If a remapped press is still held when playback or config changes, always pair
     * the release to the same remapped key so playback never gets an orphan release. */
    if (!is_press && !is_aux && *io_is_down) {
        *io_is_down = false;
        return remap_act | ZVL_ACT_CONSUME_SYS;
    }
    if (func == ZVL_FUNC_STOCK || func == ZVL_FUNC_MODE_DIAL) {
        *io_is_down = false;
        return ZVL_ACT_NONE;
    }
    if (func == ZVL_FUNC_DISABLE) {
        *io_is_down = false;
        return ZVL_ACT_CONSUME_SYS;
    }
    /* Preserve native image magnification and thumbnail index in playback. */
    if (__atomic_load_n(&st->playback_active, __ATOMIC_ACQUIRE)) {
        return ZVL_ACT_NONE;
    }
    if (is_aux) return ZVL_ACT_CONSUME_SYS;

    if (is_press) {
        if (!*io_is_down) {
            *io_is_down = true;
            return remap_act | ZVL_ACT_CONSUME_SYS;
        }
        return ZVL_ACT_CONSUME_SYS;
    }
    return ZVL_ACT_CONSUME_SYS;
}

static uint32_t process_owned_key(bool *io_owned, bool active, bool is_press, uint32_t press_act)
{
    if (is_press) {
        if (*io_owned) return ZVL_ACT_CONSUME_SYS;
        if (!active) return ZVL_ACT_NONE;
        *io_owned = true;
        return press_act | ZVL_ACT_CONSUME_SYS;
    }
    if (*io_owned) {
        *io_owned = false;
        return ZVL_ACT_CONSUME_SYS;
    }
    return ZVL_ACT_NONE;
}

uint32_t zvl_input_process_key(ZvlInputState *st, uint32_t keycode, bool is_press)
{
    if (!st) return ZVL_ACT_NONE;

    if (zvl_is_power_event(keycode))
        return ZVL_ACT_POWER_OFF; /* Always pass through to stock system */

    if (zvl_is_zoom_keycode(keycode)) {
        bool is_w   = (keycode == ZVL_KEY_ZOOM_W || keycode == ZVL_KEY_ZOOM_W_AUX);
        bool is_aux = (keycode == ZVL_KEY_ZOOM_W_AUX || keycode == ZVL_KEY_ZOOM_T_AUX);
        ZvlFunc func = is_w ? __atomic_load_n(&st->w_func, __ATOMIC_ACQUIRE)
                            : __atomic_load_n(&st->t_func, __ATOMIC_ACQUIRE);
        /* Keep configured slot IDs intact for a pending shortcut release. */
        if (__atomic_load_n(&st->lever_disabled, __ATOMIC_ACQUIRE)) func = ZVL_FUNC_DISABLE;
        bool dial_ready = (func == ZVL_FUNC_MODE_DIAL) &&
                          __atomic_load_n(&st->mode_dial_ready, __ATOMIC_ACQUIRE) &&
                          !__atomic_load_n(&st->playback_active, __ATOMIC_ACQUIRE);
        bool rev = __atomic_load_n(&st->dial_reverse, __ATOMIC_ACQUIRE);
        uint32_t dial_act = process_dial_lever(is_w ? &st->dial_w : &st->dial_t,
                                               dial_ready, is_aux, is_press,
                                               is_w != rev);
        if (dial_act != ZVL_ACT_NONE)
            return dial_act;
        return process_remap_lever(st, func,
                                   is_w ? &st->zoom_w_is_down : &st->zoom_t_is_down,
                                   is_aux, is_press,
                                   is_w ? ZVL_ACT_ZOOM_W_REMAP : ZVL_ACT_ZOOM_T_REMAP);
    }

    const bool visible  = __atomic_load_n(&st->mode_dial_visible, __ATOMIC_ACQUIRE);
    const bool applying = __atomic_load_n(&st->mode_dial_applying, __ATOMIC_ACQUIRE);
    const bool owns = visible || applying;
    if (keycode == ZVL_KEY_ENTER) {
        return process_owned_key(&st->enter_owned, owns, is_press, ZVL_ACT_MODE_DIAL_CONFIRM);
    }
    if (keycode == ZVL_KEY_MENU) {
        return process_owned_key(&st->menu_owned, owns, is_press, ZVL_ACT_MODE_DIAL_CANCEL);
    }
    if (zvl_is_shutter_event(keycode)) {
        /* Cancel pending dial candidate while letting shutter pass straight to camera. */
        return (is_press && visible) ? ZVL_ACT_MODE_DIAL_CANCEL : ZVL_ACT_NONE;
    }
    return ZVL_ACT_NONE;
}

bool zvl_input_filter_create_event(ZvlInputState *st, uint32_t ev_id, uint32_t *out_act)
{
    if (out_act) *out_act = ZVL_ACT_NONE;
    if (!st) return false;

    /* Power and shutter events MUST NEVER be dropped by createEvent filtering. */
    if (zvl_is_power_event(ev_id))
        return false;

    uint32_t base = ev_id & 0xFFFFFFF0u;
    uint32_t edge = ev_id & 0xFu;
    bool visible  = __atomic_load_n(&st->mode_dial_visible, __ATOMIC_ACQUIRE);
    bool applying = __atomic_load_n(&st->mode_dial_applying, __ATOMIC_ACQUIRE);
    bool playback = __atomic_load_n(&st->playback_active, __ATOMIC_ACQUIRE);
    ZvlFunc wf    = __atomic_load_n(&st->w_func, __ATOMIC_ACQUIRE);
    ZvlFunc tf    = __atomic_load_n(&st->t_func, __ATOMIC_ACQUIRE);

    /* Shutter press cancels dial selection without ever consuming the shutter event. */
    if (zvl_is_shutter_event(ev_id)) {
        if ((edge == 0u || edge == 2u) && visible && out_act)
            *out_act = ZVL_ACT_MODE_DIAL_CANCEL;
        return false;
    }

    /* Suppress zoom bypass events ONLY for the zoom lever itself when disabled/owned/remapped. */
    if ((base == ZVL_KEY_ZOOM_W || base == ZVL_KEY_ZOOM_T) &&
        __atomic_load_n(&st->lever_disabled, __ATOMIC_ACQUIRE)) return true;
    if (base == ZVL_KEY_ZOOM_W) {
        if (wf == ZVL_FUNC_DISABLE) return true;
        if (wf == ZVL_FUNC_MODE_DIAL && st->dial_w.owned) return true;
        if ((!playback || st->zoom_w_is_down) && wf >= ZVL_FUNC_EXP_FOCUS && wf < ZVL_FUNC_COUNT)
            return true;
    }
    if (base == ZVL_KEY_ZOOM_T) {
        if (tf == ZVL_FUNC_DISABLE) return true;
        if (tf == ZVL_FUNC_MODE_DIAL && st->dial_t.owned) return true;
        if ((!playback || st->zoom_t_is_down) && tf >= ZVL_FUNC_EXP_FOCUS && tf < ZVL_FUNC_COUNT)
            return true;
    }

    /* Center OK (only arrives via createEvent) and MENU while dial is visible/applying. */
    bool *owned = 0;
    uint32_t keycode = 0u;
    if (base == ZVL_KEY_ENTER) {
        keycode = ZVL_KEY_ENTER;
        owned = &st->enter_owned;
    } else if (base == ZVL_KEY_MENU) {
        keycode = ZVL_KEY_MENU;
        owned = &st->menu_owned;
    } else {
        return false;
    }

    if (edge == 4u) return *owned; /* Consume key-repeat only if press was owned */
    if (edge != 1u && edge != 2u) return false;
    if (!visible && !applying && !*owned) return false;

    uint32_t act = zvl_input_process_key(st, keycode, edge == 2u);
    if (out_act) *out_act = act;
    return (act & ZVL_ACT_CONSUME_SYS) != 0u;
}

static bool bk_write_verify(const ZvlBackupOps *ops, uint32_t bkid, uint8_t want)
{
    uint32_t v = (uint32_t)want;
    if (ops->backup_write(ZVL_BKID_SUBSYS_SYS, bkid, &v) < 0)
        return false;
    uint32_t rb = 0xFFFFFFFFu;
    if (ops->backup_read(bkid, &rb) < 0)
        return false;
    return (uint8_t)(rb & 0xFFu) == want;
}

static bool bk_rollback_verify(const ZvlBackupOps *ops, uint32_t bkid, uint8_t orig)
{
    uint32_t cur = 0xFFFFFFFFu;
    if (ops->backup_read(bkid, &cur) >= 0 && (uint8_t)(cur & 0xFFu) == orig)
        return true;
    return bk_write_verify(ops, bkid, orig);
}

int zvl_sync_vslots(const ZvlBackupOps *ops, ZvlConfig *cfg,
                    int (*save_cfg)(const ZvlConfig *), bool *out_cfg_changed)
{
    if (out_cfg_changed) *out_cfg_changed = false;
    if (!cfg) return -1;

    ZvlSlotPlan plan;
    zvl_build_slot_plan((ZvlFunc)cfg->w_func, (ZvlFunc)cfg->t_func, &plan);
    if (plan.slot_overflow)
        return -1;
    if (!plan.vslot_used && !cfg->bk_written_mask)
        return 0;
    if (!ops || !ops->backup_read || !ops->backup_write)
        return -1;

    int rc = 0;
    for (uint32_t i = 0; i < ZVL_VSLOT_COUNT; ++i) {
        uint8_t bit = (uint8_t)(1u << i);
        bool want = (plan.vslot_used & bit) != 0u;
        bool had  = (cfg->bk_written_mask & bit) != 0u;

        if (want) {
            bool newly_armed = false;
            if (!had) {
                uint32_t orig_s = 0u, orig_m = 0u;
                if (ops->backup_read(k_vslot_bkids[i][0], &orig_s) < 0 ||
                    ops->backup_read(k_vslot_bkids[i][1], &orig_m) < 0) {
                    return -1;
                }
                ZvlConfig backup = *cfg;
                backup.bk_orig[i * 2 + 0] = (uint8_t)(orig_s & 0xFFu);
                backup.bk_orig[i * 2 + 1] = (uint8_t)(orig_m & 0xFFu);
                backup.bk_applied[i * 2 + 0] = plan.vslot_still_fid[i];
                backup.bk_applied[i * 2 + 1] = plan.vslot_movie_fid[i];
                backup.bk_written_mask |= bit;
                /* Persist original values BEFORE modifying camera Backup slots. */
                if (save_cfg && save_cfg(&backup) != 0)
                    return -1;
                *cfg = backup;
                newly_armed = true;
                if (out_cfg_changed) *out_cfg_changed = true;
            }
            uint8_t vs = plan.vslot_still_fid[i];
            uint8_t vm = plan.vslot_movie_fid[i];
            bool ok_s = bk_write_verify(ops, k_vslot_bkids[i][0], vs);
            bool ok_m = ok_s ? bk_write_verify(ops, k_vslot_bkids[i][1], vm) : false;
            if (!ok_s || !ok_m) {
                /* Roll back any partially written slot; only clear mask if restore is verified. */
                bool rb_s = bk_rollback_verify(ops, k_vslot_bkids[i][0], cfg->bk_orig[i * 2 + 0]);
                bool rb_m = bk_rollback_verify(ops, k_vslot_bkids[i][1], cfg->bk_orig[i * 2 + 1]);
                if (newly_armed && rb_s && rb_m) {
                    cfg->bk_written_mask &= (uint8_t)~bit;
                    cfg->bk_applied[i * 2 + 0] = 0u;
                    cfg->bk_applied[i * 2 + 1] = 0u;
                    if (save_cfg) (void)save_cfg(cfg);
                }
                return -1;
            }
            if (cfg->bk_applied[i * 2 + 0] != vs || cfg->bk_applied[i * 2 + 1] != vm) {
                cfg->bk_applied[i * 2 + 0] = vs;
                cfg->bk_applied[i * 2 + 1] = vm;
                if (out_cfg_changed) *out_cfg_changed = true;
            }
        } else if (had) {
            bool all_ok = true;
            for (uint32_t j = 0; j < 2u; ++j) {
                uint32_t cur = 0xFFFFFFFFu;
                if (ops->backup_read(k_vslot_bkids[i][j], &cur) < 0) {
                    all_ok = false;
                    continue;
                }
                uint8_t applied = cfg->bk_applied[i * 2 + j];
                /* If user manually changed this slot after reboot, do not clobber user's edit. */
                if (applied != 0u && (uint8_t)(cur & 0xFFu) != applied)
                    continue;
                if (!bk_write_verify(ops, k_vslot_bkids[i][j], cfg->bk_orig[i * 2 + j]))
                    all_ok = false;
            }
            if (all_ok) {
                cfg->bk_written_mask &= (uint8_t)~bit;
                cfg->bk_applied[i * 2 + 0] = 0u;
                cfg->bk_applied[i * 2 + 1] = 0u;
                if (out_cfg_changed) *out_cfg_changed = true;
            } else {
                /* Retain bk_written_mask so recovery is never silently forgotten. */
                rc = -1;
            }
        }
    }
    return rc;
}
