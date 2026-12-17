/* SPDX-License-Identifier: GPL-3.0-or-later */
/* W/T zoom lever input filter, mode dial key routing, and C4/FocusHold virtual slot planner.
 * Adapted from nolan2628/ZVE10-Plugin (src/zvp_input_hook.c & src/zvp_recovery.c, GPLv3).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "zoom_lever.h"

/* Sony ZV-E10 confirmed key event constants */
#define ZVL_KEY_POWER       0x15010010u
#define ZVL_KEY_S1          0x15010020u
#define ZVL_KEY_S2          0x15010030u
#define ZVL_KEY_ENTER       0x15010040u
#define ZVL_KEY_MENU        0x150100F0u
#define ZVL_KEY_ZOOM_T      0x15010200u
#define ZVL_KEY_ZOOM_T_AUX  0x15010204u
#define ZVL_KEY_ZOOM_W      0x15010210u
#define ZVL_KEY_ZOOM_W_AUX  0x15010214u
#define ZVL_KEY_S1_ALT      0x15010230u
#define ZVL_KEY_S2_ALT      0x15010290u
#define ZVL_KEY_CUSTOM4     0x150103A0u /* Virtual slot 0: C4 (no physical key on ZV-E10) */
#define ZVL_KEY_VSLOT_B     0x150103B0u /* Virtual slot 1: Lens Focus Hold */

/* Sony Backup IDs for C4 and Focus Hold custom key slots (subsys 0x0107) */
#define ZVL_BKID_SUBSYS_SYS       0x0107u
#define ZVL_BKID_C4_STILL         0x01070C15u
#define ZVL_BKID_C4_MOVIE         0x010719A7u
#define ZVL_BKID_VSLOT_B_STILL    0x01071741u
#define ZVL_BKID_VSLOT_B_MOVIE    0x0107199Au

/* Action bitmask returned by zvl_input_process_key() */
#define ZVL_ACT_NONE              0x0000u
#define ZVL_ACT_CONSUME_SYS       0x0001u
#define ZVL_ACT_ZOOM_W_REMAP      0x0002u
#define ZVL_ACT_ZOOM_T_REMAP      0x0004u
#define ZVL_ACT_MODE_DIAL_W       0x0008u
#define ZVL_ACT_MODE_DIAL_T       0x0010u
#define ZVL_ACT_MODE_DIAL_CONFIRM 0x0020u
#define ZVL_ACT_MODE_DIAL_CANCEL  0x0040u
#define ZVL_ACT_POWER_OFF         0x0080u

/* First-stage Plan B policy: only virtual slot 0 (C4, no physical button) is active;
 * slot 1 (Focus Hold, lens physical button) is disabled until C4 recovery is proven. */
#ifndef ZVL_ENABLE_VSLOT_B
#define ZVL_ENABLE_VSLOT_B 0
#endif

typedef struct {
    uint8_t  vslot_used;
    uint8_t  vslot_still_fid[ZVL_VSLOT_COUNT];
    uint8_t  vslot_movie_fid[ZVL_VSLOT_COUNT];
    uint32_t w_keycode;
    uint32_t t_keycode;
    bool     slot_overflow; /* true when both W and T require distinct slots > active limit */
} ZvlSlotPlan;

typedef struct {
    bool down;
    bool owned;
    bool ccw;
    bool aux_down;
    bool aux_owned;
} ZvlDialLever;

typedef struct {
    ZvlFunc      w_func;
    ZvlFunc      t_func;
    bool         dial_reverse;
    bool         lever_disabled;
    bool         playback_active;
    bool         mode_dial_ready;
    bool         mode_dial_visible;
    bool         mode_dial_applying;
    bool         zoom_w_is_down;
    bool         zoom_t_is_down;
    bool         enter_owned;
    bool         menu_owned;
    ZvlDialLever dial_w;
    ZvlDialLever dial_t;
} ZvlInputState;

typedef struct {
    int (*backup_read)(uint32_t bkid, void *buf);
    int (*backup_write)(uint32_t subsys, uint32_t bkid, const void *buf);
} ZvlBackupOps;

void     zvl_input_init(ZvlInputState *st);
void     zvl_input_apply_config(ZvlInputState *st, const ZvlConfig *cfg);
void     zvl_build_slot_plan(ZvlFunc w_func, ZvlFunc t_func, ZvlSlotPlan *out_plan);
uint32_t zvl_input_remap_keycode(const ZvlInputState *st, bool is_w);
bool     zvl_is_zoom_keycode(uint32_t kc);
bool     zvl_is_shutter_event(uint32_t ev_id);
bool     zvl_is_power_event(uint32_t ev_id);

uint32_t zvl_input_process_key(ZvlInputState *st, uint32_t keycode, bool is_press);

/* Filter InputService::createEvent(ev_id). Returns true if the event must be
 * dropped (createEvent returns NULL). Outputs optional dial confirm/cancel action. */
bool     zvl_input_filter_create_event(ZvlInputState *st, uint32_t ev_id, uint32_t *out_act);

/* Transactional sync of C4 (and optionally Focus Hold) RAM backup FuncIDs:
 * - Returns -1 if Backup ops are unavailable or any write/readback/restore fails.
 * - Persists original backup values via save_cfg (if provided) BEFORE first write.
 * - Verifies every write and restore via backup_read; rolls back on partial failure.
 * - Preserves bk_written_mask if restoration is incomplete; skips overwriting values
 *   that were modified externally by the user (current != bk_applied). */
int      zvl_sync_vslots(const ZvlBackupOps *ops, ZvlConfig *cfg,
                         int (*save_cfg)(const ZvlConfig *), bool *out_cfg_changed);
