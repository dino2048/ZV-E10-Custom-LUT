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
    st->w_func = (cfg->w_func < ZVL_FUNC_COUNT) ? (ZvlFunc)cfg->w_func : ZVL_FUNC_STOCK;
    st->t_func = (cfg->t_func < ZVL_FUNC_COUNT) ? (ZvlFunc)cfg->t_func : ZVL_FUNC_STOCK;
    st->dial_reverse = cfg->dial_reverse != 0u;
    st->zoom_w_is_down = false;
    st->zoom_t_is_down = false;
}

static int alloc_vslot(const ZvlFuncMeta *m, ZvlSlotPlan *plan, uint32_t *out_kc)
{
    for (uint32_t i = 0; i < ZVL_VSLOT_COUNT; ++i) {
        if (plan->vslot_used & (uint8_t)(1u << i)) continue;
        plan->vslot_used |= (uint8_t)(1u << i);
        plan->vslot_still_fid[i] = m->still_fid;
        plan->vslot_movie_fid[i] = m->movie_fid;
        *out_kc = k_vslot_kc[i];
        return (int)i;
    }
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
    zvl_build_slot_plan(st->w_func, st->t_func, &plan);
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
    if (func == ZVL_FUNC_STOCK || func == ZVL_FUNC_MODE_DIAL) {
        *io_is_down = false;
        return ZVL_ACT_NONE;
    }
    if (func == ZVL_FUNC_DISABLE) {
        *io_is_down = false;
        return ZVL_ACT_CONSUME_SYS;
    }
    /* Preserve native image magnification and thumbnail index in playback. */
    if (st->playback_active) {
        *io_is_down = false;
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
    if (*io_is_down) {
        *io_is_down = false;
        return remap_act | ZVL_ACT_CONSUME_SYS;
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
        ZvlFunc func = is_w ? st->w_func : st->t_func;
        bool dial_ready = (func == ZVL_FUNC_MODE_DIAL) &&
                          st->mode_dial_ready && !st->playback_active;
        uint32_t dial_act = process_dial_lever(is_w ? &st->dial_w : &st->dial_t,
                                               dial_ready, is_aux, is_press,
                                               is_w != st->dial_reverse);
        if (dial_act != ZVL_ACT_NONE)
            return dial_act;
        return process_remap_lever(st, func,
                                   is_w ? &st->zoom_w_is_down : &st->zoom_t_is_down,
                                   is_aux, is_press,
                                   is_w ? ZVL_ACT_ZOOM_W_REMAP : ZVL_ACT_ZOOM_T_REMAP);
    }

    const bool owns = st->mode_dial_visible || st->mode_dial_applying;
    if (keycode == ZVL_KEY_ENTER) {
        return process_owned_key(&st->enter_owned, owns, is_press, ZVL_ACT_MODE_DIAL_CONFIRM);
    }
    if (keycode == ZVL_KEY_MENU) {
        return process_owned_key(&st->menu_owned, owns, is_press, ZVL_ACT_MODE_DIAL_CANCEL);
    }
    if (zvl_is_shutter_event(keycode)) {
        /* Cancel pending dial candidate while letting shutter pass straight to camera. */
        return (is_press && st->mode_dial_visible) ? ZVL_ACT_MODE_DIAL_CANCEL : ZVL_ACT_NONE;
    }
    return ZVL_ACT_NONE;
}

bool zvl_input_filter_create_event(ZvlInputState *st, uint32_t ev_id, uint32_t *out_act)
{
    if (out_act) *out_act = ZVL_ACT_NONE;
    if (!st) return false;

    uint32_t base = ev_id & 0xFFFFFFF0u;
    uint32_t edge = ev_id & 0xFu;

    /* Suppress zoom bypass events when lever is disabled or owned by dial. */
    if (base == ZVL_KEY_ZOOM_W) {
        if (st->w_func == ZVL_FUNC_DISABLE) return true;
        if (st->w_func == ZVL_FUNC_MODE_DIAL && st->dial_w.owned) return true;
        if (!st->playback_active && st->w_func >= ZVL_FUNC_EXP_FOCUS && st->w_func < ZVL_FUNC_COUNT)
            return true;
    }
    if (base == ZVL_KEY_ZOOM_T) {
        if (st->t_func == ZVL_FUNC_DISABLE) return true;
        if (st->t_func == ZVL_FUNC_MODE_DIAL && st->dial_t.owned) return true;
        if (!st->playback_active && st->t_func >= ZVL_FUNC_EXP_FOCUS && st->t_func < ZVL_FUNC_COUNT)
            return true;
    }

    /* Shutter press cancels dial selection without consuming shutter event. */
    if (zvl_is_shutter_event(ev_id)) {
        if ((edge == 0u || edge == 2u) && st->mode_dial_visible && out_act)
            *out_act = ZVL_ACT_MODE_DIAL_CANCEL;
        return false;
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
    if (!st->mode_dial_visible && !st->mode_dial_applying && !*owned) return false;

    uint32_t act = zvl_input_process_key(st, keycode, edge == 2u);
    if (out_act) *out_act = act;
    return (act & ZVL_ACT_CONSUME_SYS) != 0u;
}

int zvl_sync_vslots(const ZvlBackupOps *ops, ZvlConfig *cfg, bool *out_cfg_changed)
{
    if (out_cfg_changed) *out_cfg_changed = false;
    if (!ops || !ops->backup_read || !ops->backup_write || !cfg) return 0;

    ZvlSlotPlan plan;
    zvl_build_slot_plan((ZvlFunc)cfg->w_func, (ZvlFunc)cfg->t_func, &plan);

    int rc = 0;
    for (uint32_t i = 0; i < ZVL_VSLOT_COUNT; ++i) {
        uint8_t bit = (uint8_t)(1u << i);
        bool want = (plan.vslot_used & bit) != 0u;
        bool had  = (cfg->bk_written_mask & bit) != 0u;

        if (want) {
            if (!had) {
                uint32_t orig_s = 0u, orig_m = 0u;
                if (ops->backup_read(k_vslot_bkids[i][0], &orig_s) < 0 ||
                    ops->backup_read(k_vslot_bkids[i][1], &orig_m) < 0) {
                    rc = -1;
                    continue;
                }
                cfg->bk_orig[i * 2 + 0] = (uint8_t)(orig_s & 0xFFu);
                cfg->bk_orig[i * 2 + 1] = (uint8_t)(orig_m & 0xFFu);
                cfg->bk_written_mask |= bit;
                if (out_cfg_changed) *out_cfg_changed = true;
            }
            uint32_t vs = (uint32_t)plan.vslot_still_fid[i];
            uint32_t vm = (uint32_t)plan.vslot_movie_fid[i];
            if (ops->backup_write(ZVL_BKID_SUBSYS_SYS, k_vslot_bkids[i][0], &vs) < 0) rc = -1;
            if (ops->backup_write(ZVL_BKID_SUBSYS_SYS, k_vslot_bkids[i][1], &vm) < 0) rc = -1;
        } else if (had) {
            uint32_t vs = (uint32_t)cfg->bk_orig[i * 2 + 0];
            uint32_t vm = (uint32_t)cfg->bk_orig[i * 2 + 1];
            if (ops->backup_write(ZVL_BKID_SUBSYS_SYS, k_vslot_bkids[i][0], &vs) < 0) rc = -1;
            if (ops->backup_write(ZVL_BKID_SUBSYS_SYS, k_vslot_bkids[i][1], &vm) < 0) rc = -1;
            cfg->bk_written_mask &= (uint8_t)~bit;
            if (out_cfg_changed) *out_cfg_changed = true;
        }
    }
    return rc;
}
