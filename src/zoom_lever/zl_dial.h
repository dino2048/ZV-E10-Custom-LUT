/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Virtual mode dial state machine.
 * Adapted from nolan2628/ZVE10-Plugin (src/zvp_mode_dial.c, GPLv3).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "zoom_lever.h"

static inline uint32_t zvl_settle_ms(uint8_t speed)
{
    return speed == ZVL_SPEED_FAST ? 300u : speed == ZVL_SPEED_SLOW ? 900u : 600u;
}

#define ZVL_DIAL_LATE_SETTLE_MS  300u
#define ZVL_DIAL_ANIMATION_MS    190u
#define ZVL_DIAL_HOLD_MS         400u
#define ZVL_DIAL_REPEAT_MS       210u
#define ZVL_DIAL_LEVER_MAX_LEVEL 8u
#define ZVL_DIAL_TIMEOUT_MS      2000u
#define ZVL_DIAL_CONFIRM_MS      220u
#define ZVL_DIAL_REJECT_MS       900u

/* Eight detents in clockwise order, 45 deg apart:
 * P -> A -> S -> M -> 1 -> 2 -> 3 -> AUTO -> P. */
typedef enum {
    ZVL_DIAL_P = 0,
    ZVL_DIAL_A,
    ZVL_DIAL_S,
    ZVL_DIAL_M,
    ZVL_DIAL_MEMORY_1, /* M + PP Off */
    ZVL_DIAL_MEMORY_2, /* M + PP7 (S-Log2 default) */
    ZVL_DIAL_MEMORY_3, /* M + PP8 (S-Log3 default) */
    ZVL_DIAL_AUTO,
    ZVL_DIAL_MODE_COUNT,
    ZVL_DIAL_MODE_UNKNOWN = ZVL_DIAL_MODE_COUNT,
} ZvlDialMode;

#define ZVL_DIAL_MODE_BIT(mode) (1u << (unsigned)(mode))
#define ZVL_DIAL_ALL_MODES      ((1u << ZVL_DIAL_MODE_COUNT) - 1u)
#define ZVL_DIAL_STEP_MDEG      (360000 / ZVL_DIAL_MODE_COUNT)

#define ZVL_DIAL_PP_UNSET (-1)
#define ZVL_DIAL_PP_TOP   10
#define ZVL_DIAL_PP_ALL   ((1u << (ZVL_DIAL_PP_TOP + 1)) - 1u)

typedef enum {
    ZVL_DIAL_CONTEXT_NONE = 0,
    ZVL_DIAL_CONTEXT_STILL,
    ZVL_DIAL_CONTEXT_MOVIE,
} ZvlDialContext;

typedef enum {
    ZVL_DIAL_HIDDEN = 0,
    ZVL_DIAL_SELECTING,
    ZVL_DIAL_APPLYING,
    ZVL_DIAL_CONFIRMED,
    ZVL_DIAL_REJECTED,
} ZvlDialPhase;

typedef struct {
    ZvlDialContext context;
    uint32_t       generation;
    uint32_t       id;
    ZvlDialMode    mode;
    int8_t         picture_profile;
} ZvlDialRequest;

typedef struct {
    ZvlDialMode active;
    bool        exact;
    uint8_t     writable;
    bool        pp_known;
    int8_t      pp;
    uint16_t    pp_writable;
    uint8_t     pp_modes;
    uint8_t     preset_modes;
    int8_t      preset_pp[ZVL_DIAL_MODE_COUNT];
} ZvlDialReading;

typedef struct {
    bool (*read)(void *user, ZvlDialReading *reading);
    void *user;
} ZvlDialBackend;

typedef struct {
    uint8_t  streak;
    bool     fast;
    bool     backed_off;
    uint32_t fast_frames;
} ZvlDialCadence;

typedef struct {
    uint64_t at_ms;
    int32_t  angle_mdeg;
} ZvlDialPose;

typedef struct {
    ZvlDialPhase   phase;
    ZvlDialContext context;
    uint32_t       generation;
    ZvlDialMode    actual;
    ZvlDialMode    start_mode;
    bool           exact;
    bool           presented_in_gesture;
    uint8_t        writable;
    ZvlDialMode    candidate;
    uint8_t        held;
    int8_t         repeat_direction;
    uint8_t        lever_level[2];
    bool           moving;
    bool           snapping;
    bool           released;
    uint32_t       detents;
    uint32_t       apply_timeout_ms;
    uint64_t       repeat_at_ms;
    uint64_t       confirm_at_ms;
    uint32_t       settle_ms;
    uint8_t        rotation_speed;
    uint64_t       phase_at_ms;
    uint64_t       animated_at_ms;
    uint64_t       motion_at_ms;
    uint64_t       last_submit_ms;
    uint32_t       animation_ms;
    int32_t        position_mdeg;
    int32_t        rotation_from_mdeg;
    int32_t        rotation_target_mdeg;
    uint32_t       next_id;
    ZvlDialRequest pending;
    ZvlDialMode    late_mode;
    ZvlDialPose    presented[2];
    int8_t         pp_actual;
    int8_t         late_pp;
    uint16_t       pp_writable;
    uint8_t        pp_modes;
    int8_t         preset_pp[ZVL_DIAL_MODE_COUNT];
} ZvlDial;

void    zvl_dial_check_cadence(ZvlDialCadence *c, uint64_t interval_ms,
                               uint64_t work_ms, bool fast_active);
void    zvl_dial_init(ZvlDial *dial);
void    zvl_dial_set_context(ZvlDial *dial, ZvlDialContext context, uint32_t generation);
bool    zvl_dial_press(ZvlDial *dial, int direction, const ZvlDialBackend *backend, uint64_t now_ms);
bool    zvl_dial_rocker(ZvlDial *dial, int direction, const ZvlDialBackend *backend, uint64_t now_ms);
void    zvl_dial_note_presented(ZvlDial *dial, int32_t angle_mdeg, uint64_t at_ms);
void    zvl_dial_release(ZvlDial *dial, int direction, uint64_t now_ms);
void    zvl_dial_cancel(ZvlDial *dial);
bool    zvl_dial_confirm(ZvlDial *dial, const ZvlDialBackend *backend,
                         uint64_t now_ms, ZvlDialRequest *request);
bool    zvl_dial_tick(ZvlDial *dial, const ZvlDialBackend *backend,
                      uint64_t now_ms, ZvlDialRequest *request);
bool    zvl_dial_request_is_current(const ZvlDial *dial, const ZvlDialRequest *request);
void    zvl_dial_set_apply_timeout(ZvlDial *dial, uint32_t timeout_ms);
void    zvl_dial_complete(ZvlDial *dial, const ZvlDialBackend *backend,
                          const ZvlDialRequest *request, bool accepted, uint64_t now_ms);
int32_t zvl_dial_rotation(const ZvlDial *dial, uint64_t now_ms);
