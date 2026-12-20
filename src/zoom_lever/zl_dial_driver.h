/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Virtual mode dial event queue and camera state driver.
 * Adapted from nolan2628/ZVE10-Plugin (include/zvp_mode_dial_driver.h, GPLv3).
 */
#pragma once

#include "zl_dial.h"

#define ZVL_EXP_RAW_P       1
#define ZVL_EXP_RAW_A       2
#define ZVL_EXP_RAW_S       3
#define ZVL_EXP_RAW_M       4
#define ZVL_EXP_CODE_IAUTO  0x101

typedef enum {
    ZVL_DIAL_CATEGORY_UNKNOWN = 0,
    ZVL_DIAL_CATEGORY_STILL,
    ZVL_DIAL_CATEGORY_MOVIE,
    ZVL_DIAL_CATEGORY_SQ,
} ZvlDialCategory;

#define ZVL_DIAL_PP_KEEP ZVL_DIAL_PP_UNSET
#define ZVL_DIAL_PP_OFF  0
#define ZVL_DIAL_PP_MAX  ZVL_DIAL_PP_TOP

typedef struct {
    int32_t exposure_raw;
    int8_t  picture_profile;
} ZvlDialScene;

typedef enum {
    ZVL_DIAL_EV_NONE = 0,
    ZVL_DIAL_EV_W_PRESS,
    ZVL_DIAL_EV_W_RELEASE,
    ZVL_DIAL_EV_T_PRESS,
    ZVL_DIAL_EV_T_RELEASE,
    ZVL_DIAL_EV_CONFIRM,
    ZVL_DIAL_EV_CANCEL,
    ZVL_DIAL_EV_W_ROCKER,
    ZVL_DIAL_EV_T_ROCKER,
} ZvlDialEventKind;

typedef struct {
    uint8_t  kind;
    uint64_t at_ms;
} ZvlDialEvent;

#define ZVL_DIAL_EVENT_QUEUE_SIZE 32u

typedef struct {
    struct {
        uint32_t seq;
        uint8_t  kind;
        uint64_t at_ms;
    } slots[ZVL_DIAL_EVENT_QUEUE_SIZE];
    uint32_t head;
    uint32_t tail;
    uint32_t dropped;
} ZvlDialEventQueue;

typedef struct {
    bool (*read_raw)(void *user, int32_t *out_raw);
    bool (*apply_raw)(void *user, int32_t raw);
    bool (*read_pp)(void *user, int *out_pp);
    bool (*apply_pp)(void *user, int pp);
    bool (*read_category)(void *user, uint8_t *out_category);
    void *user;
} ZvlDialDriverOps;

typedef struct {
    bool    enabled;
    bool    standby;
    bool    interrupted;
    uint8_t category;
} ZvlDialEnv;

typedef struct {
    bool ready;
    bool visible;
    bool applied;
    bool confirmed;
    bool coalesced;
} ZvlDialStepResult;

typedef struct {
    uint8_t category;
    bool    raw_sent;
    bool    pp_sent;
    int8_t  original_pp;
    bool    restoring;
} ZvlDialApply;

typedef struct {
    ZvlDial          dial;
    ZvlDialDriverOps ops;
    ZvlDialBackend   backend;
    ZvlDialScene     scenes[ZVL_DIAL_MODE_COUNT];
    ZvlDialEnv       env;
    bool             available;
    uint32_t         generation;
    bool             ready;
    bool             pending_valid;
    ZvlDialRequest   pending;
    ZvlDialApply     apply;
    int8_t           waiting_direction;
    uint64_t         rocker_start_ms;
    bool             pace_frames;
    uint8_t          motion_carry_ms;
    uint64_t         last_ms;
    uint32_t         input_dropped;
    int32_t          last_raw;
    int              last_pp;
    /* Still-session only. OFF (0) is a valid original value. */
    int8_t           saved_pp;
    ZvlDialMode      owned_preset;
    uint8_t          last_category;
    uint32_t         applies;
    uint32_t         apply_failures;
    uint32_t         confirms;
    uint32_t         unknown_raw_reads;
} ZvlDialDriver;

bool    zvl_dial_mode_from_raw(int32_t raw, ZvlDialMode *out_mode);
int32_t zvl_dial_raw_from_mode(ZvlDialMode mode);
void    zvl_dial_default_scenes(ZvlDialScene scenes[ZVL_DIAL_MODE_COUNT]);

void    zvl_dial_queue_init(ZvlDialEventQueue *q);
bool    zvl_dial_queue_push(ZvlDialEventQueue *q, uint8_t kind, uint64_t at_ms);
bool    zvl_dial_queue_rocker(ZvlDialEventQueue *q, int direction, bool pressed, uint64_t at_ms);
bool    zvl_dial_queue_pop(ZvlDialEventQueue *q, ZvlDialEvent *out);
bool    zvl_dial_queue_pending(const ZvlDialEventQueue *q);

void    zvl_dial_driver_init(ZvlDialDriver *drv, const ZvlDialDriverOps *ops);
void    zvl_dial_driver_set_scenes(ZvlDialDriver *drv, const ZvlDialScene scenes[ZVL_DIAL_MODE_COUNT]);
bool    zvl_dial_driver_read(ZvlDialDriver *drv, ZvlDialReading *reading);
void    zvl_dial_driver_step(ZvlDialDriver *drv, const ZvlDialEnv *env,
                             ZvlDialEventQueue *queue, uint64_t now_ms,
                             ZvlDialStepResult *out);
