/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The sequence-numbered queue follows Dmitry Vyukov's bounded MPMC queue
 * (Copyright (c) 2010-2011 Dmitry Vyukov, Simplified BSD license).
 * Virtual mode dial driver adapted from nolan2628/ZVE10-Plugin (GPLv3).
 */
#include "zl_dial_driver.h"

#define QUEUE_MASK (ZVL_DIAL_EVENT_QUEUE_SIZE - 1u)

_Static_assert((ZVL_DIAL_EVENT_QUEUE_SIZE & QUEUE_MASK) == 0u,
               "event queue size must be a power of two");

static void zl_zero(void *p, uint32_t n)
{
    uint8_t *b = (uint8_t *)p;
    for (uint32_t i = 0; i < n; ++i) b[i] = 0;
}

static void zl_copy(void *dst, const void *src, uint32_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (uint32_t i = 0; i < n; ++i) d[i] = s[i];
}

bool zvl_dial_mode_from_raw(int32_t raw, ZvlDialMode *out_mode)
{
    ZvlDialMode mode;
    switch (raw) {
    case ZVL_EXP_RAW_P: mode = ZVL_DIAL_P; break;
    case ZVL_EXP_RAW_A: mode = ZVL_DIAL_A; break;
    case ZVL_EXP_RAW_S: mode = ZVL_DIAL_S; break;
    case ZVL_EXP_RAW_M: mode = ZVL_DIAL_M; break;
    default: return false;
    }
    if (out_mode) *out_mode = mode;
    return true;
}

int32_t zvl_dial_raw_from_mode(ZvlDialMode mode)
{
    switch (mode) {
    case ZVL_DIAL_P: return ZVL_EXP_RAW_P;
    case ZVL_DIAL_A: return ZVL_EXP_RAW_A;
    case ZVL_DIAL_S: return ZVL_EXP_RAW_S;
    case ZVL_DIAL_M: return ZVL_EXP_RAW_M;
    default: return 0;
    }
}

void zvl_dial_default_scenes(ZvlDialScene scenes[ZVL_DIAL_MODE_COUNT])
{
    for (unsigned mode = 0; mode < ZVL_DIAL_MODE_COUNT; ++mode) {
        scenes[mode] = (ZvlDialScene){
            .exposure_raw = zvl_dial_raw_from_mode((ZvlDialMode)mode),
            .picture_profile = ZVL_DIAL_PP_KEEP,
        };
    }
    scenes[ZVL_DIAL_MEMORY_1] = (ZvlDialScene){ ZVL_EXP_RAW_M, ZVL_DIAL_PP_OFF };
    scenes[ZVL_DIAL_MEMORY_2] = (ZvlDialScene){ ZVL_EXP_RAW_M, 7 };
    scenes[ZVL_DIAL_MEMORY_3] = (ZvlDialScene){ ZVL_EXP_RAW_M, 8 };
}

void zvl_dial_queue_init(ZvlDialEventQueue *q)
{
    zl_zero(q, (uint32_t)sizeof(*q));
    for (uint32_t i = 0u; i < ZVL_DIAL_EVENT_QUEUE_SIZE; ++i)
        q->slots[i].seq = i;
}

bool zvl_dial_queue_push(ZvlDialEventQueue *q, uint8_t kind, uint64_t at_ms)
{
    uint32_t pos = __atomic_load_n(&q->tail, __ATOMIC_RELAXED);
    for (;;) {
        uint32_t seq = __atomic_load_n(&q->slots[pos & QUEUE_MASK].seq, __ATOMIC_ACQUIRE);
        int32_t diff = (int32_t)(seq - pos);
        if (diff == 0) {
            if (__atomic_compare_exchange_n(&q->tail, &pos, pos + 1u, true,
                                            __ATOMIC_RELAXED, __ATOMIC_RELAXED))
                break;
        } else if (diff < 0) {
            __atomic_add_fetch(&q->dropped, 1u, __ATOMIC_RELAXED);
            return false;
        } else {
            pos = __atomic_load_n(&q->tail, __ATOMIC_RELAXED);
        }
    }
    q->slots[pos & QUEUE_MASK].kind = kind;
    q->slots[pos & QUEUE_MASK].at_ms = at_ms;
    __atomic_store_n(&q->slots[pos & QUEUE_MASK].seq, pos + 1u, __ATOMIC_RELEASE);
    return true;
}

bool zvl_dial_queue_rocker(ZvlDialEventQueue *q, int direction, bool pressed, uint64_t at_ms)
{
    if (direction != -1 && direction != 1) return false;
    uint8_t kind;
    if (pressed)
        kind = (direction < 0) ? (uint8_t)ZVL_DIAL_EV_W_ROCKER : (uint8_t)ZVL_DIAL_EV_T_ROCKER;
    else
        kind = (direction < 0) ? (uint8_t)ZVL_DIAL_EV_W_RELEASE : (uint8_t)ZVL_DIAL_EV_T_RELEASE;
    return zvl_dial_queue_push(q, kind, at_ms);
}

bool zvl_dial_queue_pop(ZvlDialEventQueue *q, ZvlDialEvent *out)
{
    uint32_t pos = __atomic_load_n(&q->head, __ATOMIC_RELAXED);
    uint32_t seq = __atomic_load_n(&q->slots[pos & QUEUE_MASK].seq, __ATOMIC_ACQUIRE);
    if (seq != pos + 1u) return false;
    out->kind = q->slots[pos & QUEUE_MASK].kind;
    out->at_ms = q->slots[pos & QUEUE_MASK].at_ms;
    __atomic_store_n(&q->slots[pos & QUEUE_MASK].seq, pos + ZVL_DIAL_EVENT_QUEUE_SIZE,
                     __ATOMIC_RELEASE);
    __atomic_store_n(&q->head, pos + 1u, __ATOMIC_RELAXED);
    return true;
}

bool zvl_dial_queue_pending(const ZvlDialEventQueue *q)
{
    uint32_t pos = __atomic_load_n(&q->head, __ATOMIC_RELAXED);
    return __atomic_load_n(&q->slots[pos & QUEUE_MASK].seq, __ATOMIC_ACQUIRE) == pos + 1u;
}

static bool current_category(ZvlDialDriver *drv, uint8_t *out)
{
    uint8_t category = drv->env.category;
    if (drv->ops.read_category && !drv->ops.read_category(drv->ops.user, &category))
        return false;
    if (category < ZVL_DIAL_CATEGORY_STILL || category > ZVL_DIAL_CATEGORY_SQ ||
        category != drv->env.category)
        return false;
    drv->last_category = category;
    *out = category;
    return true;
}

static bool read_profile(ZvlDialDriver *drv, int *pp)
{
    return drv->ops.read_pp && drv->ops.read_pp(drv->ops.user, pp) &&
           *pp >= ZVL_DIAL_PP_OFF && *pp <= ZVL_DIAL_PP_MAX;
}

static bool is_preset(ZvlDialMode mode)
{
    return mode >= ZVL_DIAL_MEMORY_1 && mode <= ZVL_DIAL_MEMORY_3;
}

static bool scene_writable(const ZvlDialDriver *drv, ZvlDialMode mode, uint8_t category)
{
    const ZvlDialScene *scene = &drv->scenes[mode];
    if (scene->exposure_raw <= 0 || !drv->ops.apply_raw ||
        (mode == ZVL_DIAL_AUTO && category == ZVL_DIAL_CATEGORY_SQ))
        return false;
    return scene->picture_profile == ZVL_DIAL_PP_KEEP ||
           (drv->ops.apply_pp && drv->last_pp != ZVL_DIAL_PP_KEEP &&
            scene->picture_profile >= ZVL_DIAL_PP_OFF &&
            scene->picture_profile <= ZVL_DIAL_PP_MAX);
}

static bool scene_matches(const ZvlDialScene *scene, int32_t raw, int pp)
{
    return scene->exposure_raw == raw &&
           (scene->picture_profile == ZVL_DIAL_PP_KEEP || scene->picture_profile == pp);
}

bool zvl_dial_driver_read(ZvlDialDriver *drv, ZvlDialReading *reading)
{
    uint8_t category;
    int32_t raw;
    if (!current_category(drv, &category) || !drv->ops.read_raw ||
        !drv->ops.read_raw(drv->ops.user, &raw) || raw <= 0)
        return false;
    int pp;
    drv->last_raw = raw;
    drv->last_pp = read_profile(drv, &pp) ? pp : ZVL_DIAL_PP_KEEP;

    ZvlDialMode active;
    bool exact = zvl_dial_mode_from_raw(raw, &active);
    if (exact && active == ZVL_DIAL_AUTO && category == ZVL_DIAL_CATEGORY_SQ)
        exact = false;
    if (!exact) {
        active = ZVL_DIAL_AUTO;
        exact = category != ZVL_DIAL_CATEGORY_SQ &&
                scene_matches(&drv->scenes[active], raw, drv->last_pp);
    }
    if (!exact) {
        /* Refuse to guess or map unrecognized camera modes (e.g. Scene Selection) to AUTO. */
        ++drv->unknown_raw_reads;
        return false;
    }

    bool pending = drv->pending_valid && zvl_dial_request_is_current(&drv->dial, &drv->pending);
    ZvlDialMode preferred = pending ? drv->pending.mode : drv->dial.actual;
    if (category == ZVL_DIAL_CATEGORY_STILL && active != ZVL_DIAL_AUTO) {
        /* A delayed preset acknowledgement may arrive during the rejection window. */
        if (!pending && drv->dial.phase == ZVL_DIAL_REJECTED &&
            is_preset(drv->dial.late_mode) && drv->apply.pp_sent &&
            scene_matches(&drv->scenes[drv->dial.late_mode], raw, drv->last_pp)) {
            drv->saved_pp = drv->apply.original_pp;
            drv->owned_preset = drv->dial.late_mode;
        }
        if (!pending && drv->saved_pp != ZVL_DIAL_PP_KEEP) {
            /* Preserve the virtual detent across menu/playback context resets.
             * A different, readable PP belongs to the user. Never write on a poll. */
            if (drv->last_pp != ZVL_DIAL_PP_KEEP &&
                drv->last_pp != drv->scenes[drv->owned_preset].picture_profile)
                drv->saved_pp = ZVL_DIAL_PP_KEEP;
            else if (raw == ZVL_EXP_RAW_M)
                preferred = drv->owned_preset;
        }
    }
    if (preferred >= ZVL_DIAL_MEMORY_1 && preferred <= ZVL_DIAL_MEMORY_3 &&
        scene_matches(&drv->scenes[preferred], raw, drv->last_pp)) {
        active = preferred;
        exact = true;
    }

    uint8_t writable = 0;
    uint8_t pp_modes = 0;
    zl_zero(reading, (uint32_t)sizeof(*reading));
    reading->active = active;
    reading->exact = exact;
    for (int mode = 0; mode < ZVL_DIAL_MODE_COUNT; ++mode) {
        const ZvlDialScene *scene = &drv->scenes[mode];
        if (scene_writable(drv, (ZvlDialMode)mode, category)) {
            writable |= (uint8_t)ZVL_DIAL_MODE_BIT(mode);
            if (scene->picture_profile == ZVL_DIAL_PP_KEEP && mode != ZVL_DIAL_AUTO &&
                scene->exposure_raw >= ZVL_EXP_RAW_P && scene->exposure_raw <= ZVL_EXP_RAW_M)
                pp_modes |= (uint8_t)ZVL_DIAL_MODE_BIT(mode);
        }
        if (scene->picture_profile >= ZVL_DIAL_PP_OFF && scene->picture_profile <= ZVL_DIAL_PP_MAX) {
            reading->preset_modes |= (uint8_t)ZVL_DIAL_MODE_BIT(mode);
            reading->preset_pp[mode] = scene->picture_profile;
        }
    }
    reading->writable = writable;
    if (drv->last_pp != ZVL_DIAL_PP_KEEP) {
        reading->pp_known = true;
        reading->pp = (int8_t)drv->last_pp;
        reading->pp_writable = drv->ops.apply_pp ? (uint16_t)ZVL_DIAL_PP_ALL : 0u;
        reading->pp_modes = pp_modes;
    }
    return true;
}

static bool backend_read(void *user, ZvlDialReading *reading)
{
    return zvl_dial_driver_read((ZvlDialDriver *)user, reading);
}

void zvl_dial_driver_init(ZvlDialDriver *drv, const ZvlDialDriverOps *ops)
{
    zl_zero(drv, (uint32_t)sizeof(*drv));
    zvl_dial_init(&drv->dial);
    if (ops) drv->ops = *ops;
    drv->backend.read = backend_read;
    drv->backend.user = drv;
    drv->last_pp = ZVL_DIAL_PP_KEEP;
    drv->saved_pp = ZVL_DIAL_PP_KEEP;
    zvl_dial_default_scenes(drv->scenes);
}

void zvl_dial_driver_set_scenes(ZvlDialDriver *drv, const ZvlDialScene scenes[ZVL_DIAL_MODE_COUNT])
{
    zl_copy(drv->scenes, scenes, (uint32_t)sizeof(drv->scenes));
}

static void finish(ZvlDialDriver *drv, bool accepted, uint64_t at_ms, ZvlDialStepResult *out)
{
    zvl_dial_complete(&drv->dial, &drv->backend, &drv->pending, accepted, at_ms);
    drv->pending_valid = false;
    if (!accepted) {
        ++drv->apply_failures;
    } else if (drv->dial.phase == ZVL_DIAL_CONFIRMED) {
        if (drv->apply.restoring)
            drv->saved_pp = ZVL_DIAL_PP_KEEP;
        ++drv->confirms;
        out->confirmed = true;
    }
}

static void advance(ZvlDialDriver *drv, uint64_t at_ms, ZvlDialStepResult *out)
{
    if (!drv->pending_valid) return;
    if (!zvl_dial_request_is_current(&drv->dial, &drv->pending)) {
        drv->pending_valid = false;
        return;
    }
    uint8_t category;
    if (!drv->env.standby || !current_category(drv, &category) || category != drv->apply.category)
        return;

    const ZvlDialScene *scene = &drv->scenes[drv->pending.mode];
    int32_t raw;
    if (!drv->ops.read_raw(drv->ops.user, &raw) || raw <= 0)
        return;
    if (raw != scene->exposure_raw) {
        if (drv->apply.raw_sent) return;
        if (!drv->ops.apply_raw(drv->ops.user, scene->exposure_raw)) {
            finish(drv, false, at_ms, out);
            return;
        }
        drv->apply.raw_sent = true;
        out->applied = true;
        if (!drv->ops.read_raw(drv->ops.user, &raw) || raw != scene->exposure_raw)
            return;
    }

    const int target_pp = drv->pending.picture_profile != ZVL_DIAL_PP_KEEP
                          ? drv->pending.picture_profile : scene->picture_profile;
    if (target_pp != ZVL_DIAL_PP_KEEP) {
        int pp;
        if (!current_category(drv, &category) || !read_profile(drv, &pp))
            return;
        if (pp != target_pp) {
            if (drv->apply.pp_sent) return;
            /* The raw exposure switch can take several frames. Recheck ownership
             * before writing so a manual PP change during that interval wins. */
            if (drv->apply.restoring && pp != drv->scenes[drv->owned_preset].picture_profile) {
                drv->saved_pp = ZVL_DIAL_PP_KEEP;
                drv->pending.picture_profile = drv->dial.pending.picture_profile = ZVL_DIAL_PP_KEEP;
                finish(drv, true, at_ms, out);
                return;
            }
            if (!drv->ops.apply_pp(drv->ops.user, target_pp)) {
                finish(drv, false, at_ms, out);
                return;
            }
            drv->apply.pp_sent = true;
            out->applied = true;
            if (!read_profile(drv, &pp) || pp != target_pp)
                return;
        }
    }
    if (category == ZVL_DIAL_CATEGORY_STILL && is_preset(drv->pending.mode)) {
        drv->saved_pp = drv->apply.original_pp;
        drv->owned_preset = drv->pending.mode;
    }
    finish(drv, true, at_ms, out);
}

static void dispatch(ZvlDialDriver *drv, const ZvlDialRequest *request,
                     uint64_t at_ms, ZvlDialStepResult *out)
{
    drv->pending = *request;
    drv->pending_valid = true;
    uint8_t category;
    if (!current_category(drv, &category) || !scene_writable(drv, request->mode, category)) {
        finish(drv, false, at_ms, out);
        return;
    }
    drv->apply = (ZvlDialApply){ .category = category, .original_pp = ZVL_DIAL_PP_KEEP };
    if (category == ZVL_DIAL_CATEGORY_STILL) {
        /* Confirmation just read the camera. Snapshot before changing exposure,
         * but publish the snapshot only after the preset has been read back. */
        if (is_preset(request->mode)) {
            drv->apply.original_pp = drv->saved_pp != ZVL_DIAL_PP_KEEP ? drv->saved_pp : drv->last_pp;
            drv->pending.picture_profile = drv->scenes[request->mode].picture_profile;
        } else if (request->mode <= ZVL_DIAL_M && drv->saved_pp != ZVL_DIAL_PP_KEEP) {
            /* AUTO may hide PP. Defer restoration until PASM is readable. */
            drv->apply.restoring = true;
            drv->pending.picture_profile = drv->saved_pp;
        }
        drv->dial.pending.picture_profile = drv->pending.picture_profile;
    }
    ++drv->applies;
    advance(drv, at_ms, out);
}

static void run_tick(ZvlDialDriver *drv, uint64_t at_ms, ZvlDialStepResult *out)
{
    ZvlDialRequest request;
    if (zvl_dial_tick(&drv->dial, &drv->backend, at_ms, &request))
        dispatch(drv, &request, at_ms, out);
    advance(drv, at_ms, out);
}

#define MIN_COMPOSITE_MS 10u
#define NOMINAL_STEP_MS  33u
#define MAX_STEP_MS      46u

/* Only merge callbacks without new input. The unconsumed interval remains
 * in motion_at_ms. A real release still snaps to the last successful blit. */
static bool pace_display(ZvlDialDriver *drv, uint64_t now_ms, bool had_event)
{
    ZvlDial *d = &drv->dial;
    if (!drv->pace_frames || had_event || d->phase != ZVL_DIAL_SELECTING ||
        !d->last_submit_ms || (!d->moving && !d->snapping)) {
        drv->motion_carry_ms = 0;
        return false;
    }
    if (now_ms >= d->last_submit_ms && now_ms - d->last_submit_ms < MIN_COMPOSITE_MS)
        return true;
    /* Snap easing already has its own clock and a real-time deadline. */
    if (!d->moving || !d->presented[0].at_ms || now_ms <= d->motion_at_ms)
        return false;

    /* Bias the step toward one 30 Hz period, never borrow future time.
     * Retain at most one period of debt so a stall can't cause a long chase. */
    uint64_t dt = now_ms - d->motion_at_ms;
    uint32_t available = (dt > MAX_STEP_MS + NOMINAL_STEP_MS ?
                          MAX_STEP_MS + NOMINAL_STEP_MS : (uint32_t)dt) + drv->motion_carry_ms;
    uint32_t step = (available + 2u * NOMINAL_STEP_MS + 1u) / 3u;
    if (step > available) step = available;
    if (step > MAX_STEP_MS) step = MAX_STEP_MS;
    uint32_t carry = available - step;
    drv->motion_carry_ms = (uint8_t)(carry > NOMINAL_STEP_MS ? NOMINAL_STEP_MS : carry);
    d->motion_at_ms = now_ms - step;
    return false;
}

/* Each call to driver_step may tick several queued events before the display
 * tick. Share a single motion budget across them, including a delayed release. */
static void frame_tick(ZvlDialDriver *drv, uint64_t at_ms, ZvlDialStepResult *out,
                       uint32_t *used_ms)
{
    ZvlDial *dial = &drv->dial;
    if (drv->pace_frames && dial->moving && at_ms > dial->motion_at_ms) {
        uint32_t cap = dial->presented[0].at_ms ? MAX_STEP_MS : 16u;
        uint32_t left = *used_ms < cap ? cap - *used_ms : 0u;
        if (at_ms - dial->motion_at_ms > left)
            dial->motion_at_ms = at_ms - left;
        *used_ms += (uint32_t)(at_ms - dial->motion_at_ms);
    }
    run_tick(drv, at_ms, out);
}

static void begin_rocker(ZvlDialDriver *drv, int direction, uint64_t at_ms)
{
    if (drv->dial.phase == ZVL_DIAL_APPLYING) {
        drv->waiting_direction = (int8_t)direction;
        return;
    }
    drv->waiting_direction = 0;
    if (zvl_dial_rocker(&drv->dial, direction, &drv->backend, at_ms))
        drv->rocker_start_ms = at_ms;
}

static void handle_event(ZvlDialDriver *drv, const ZvlDialEvent *ev,
                         uint64_t at_ms, ZvlDialStepResult *out)
{
    ZvlDialRequest request;
    switch (ev->kind) {
    case ZVL_DIAL_EV_W_PRESS:
    case ZVL_DIAL_EV_T_PRESS:
        (void)zvl_dial_press(&drv->dial, ev->kind == ZVL_DIAL_EV_W_PRESS ? -1 : 1,
                             &drv->backend, at_ms);
        break;
    case ZVL_DIAL_EV_W_ROCKER:
    case ZVL_DIAL_EV_T_ROCKER:
        begin_rocker(drv, ev->kind == ZVL_DIAL_EV_W_ROCKER ? -1 : 1, at_ms);
        break;
    case ZVL_DIAL_EV_W_RELEASE:
    case ZVL_DIAL_EV_T_RELEASE: {
        int direction = ev->kind == ZVL_DIAL_EV_W_RELEASE ? -1 : 1;
        if (drv->waiting_direction == direction) drv->waiting_direction = 0;
        zvl_dial_release(&drv->dial, direction, at_ms);
        break;
    }
    case ZVL_DIAL_EV_CONFIRM:
        drv->waiting_direction = 0;
        if (zvl_dial_confirm(&drv->dial, &drv->backend, at_ms, &request))
            dispatch(drv, &request, at_ms, out);
        break;
    case ZVL_DIAL_EV_CANCEL:
        drv->waiting_direction = 0;
        zvl_dial_cancel(&drv->dial);
        break;
    default:
        break;
    }
}

void zvl_dial_driver_step(ZvlDialDriver *drv, const ZvlDialEnv *env,
                          ZvlDialEventQueue *queue, uint64_t now_ms,
                          ZvlDialStepResult *out)
{
    ZvlDialStepResult local;
    if (!out) out = &local;
    zl_zero(out, (uint32_t)sizeof(*out));
    if (now_ms < drv->last_ms) now_ms = drv->last_ms;

    uint8_t previous_category = drv->env.category;
    if (env) drv->env = *env;
    else zl_zero(&drv->env, (uint32_t)sizeof(drv->env));

    bool available = drv->env.enabled && drv->env.standby && !drv->env.interrupted &&
                     drv->env.category >= ZVL_DIAL_CATEGORY_STILL &&
                     drv->env.category <= ZVL_DIAL_CATEGORY_SQ;
    bool category_changed = previous_category != ZVL_DIAL_CATEGORY_UNKNOWN &&
                            previous_category != drv->env.category;
    if (available != drv->available || category_changed) {
        drv->available = available;
        ++drv->generation;
        zvl_dial_set_context(&drv->dial,
                             available ? ZVL_DIAL_CONTEXT_STILL : ZVL_DIAL_CONTEXT_NONE,
                             drv->generation);
        drv->pending_valid = false;
        drv->waiting_direction = 0;
    }

    uint32_t dropped = queue ? __atomic_load_n(&queue->dropped, __ATOMIC_ACQUIRE) : 0;
    bool input_lost = dropped != drv->input_dropped;
    drv->input_dropped = dropped;
    if (input_lost) {
        drv->waiting_direction = 0;
        zvl_dial_cancel(&drv->dial);
    }

    ZvlDialEvent ev;
    uint32_t used_ms = 0;
    bool had_event = false;
    bool release_last = false;
    while (queue && zvl_dial_queue_pop(queue, &ev)) {
        if (!available || category_changed || input_lost) continue;
        had_event = true;
        uint64_t at_ms = ev.at_ms < drv->last_ms ? drv->last_ms : ev.at_ms;
        if (at_ms > now_ms) at_ms = now_ms;
        frame_tick(drv, at_ms, out, &used_ms);
        handle_event(drv, &ev, at_ms, out);
        drv->last_ms = at_ms;
        release_last = ev.kind == ZVL_DIAL_EV_W_RELEASE || ev.kind == ZVL_DIAL_EV_T_RELEASE;
    }

    if (release_last && drv->dial.phase == ZVL_DIAL_SELECTING && drv->dial.released &&
        now_ms >= drv->dial.confirm_at_ms) {
        drv->dial.confirm_at_ms = now_ms + ZVL_DIAL_LATE_SETTLE_MS;
    }
    if (release_last && drv->dial.phase == ZVL_DIAL_SELECTING && drv->dial.released &&
        drv->dial.snapping && now_ms - drv->dial.animated_at_ms > 33u) {
        drv->dial.animated_at_ms = now_ms - 33u;
    }

    bool ready = false;
    if (available) {
        out->coalesced = pace_display(drv, now_ms, had_event);
        if (!out->coalesced || !drv->dial.moving)
            frame_tick(drv, now_ms, out, &used_ms);
        if (drv->waiting_direction && drv->dial.phase != ZVL_DIAL_APPLYING)
            begin_rocker(drv, drv->waiting_direction, now_ms);
        if (drv->dial.phase == ZVL_DIAL_APPLYING) {
            ready = true;
        } else if (drv->dial.moving) {
            ready = drv->dial.writable != 0u;
        } else if (drv->env.standby) {
            ZvlDialReading reading;
            bool readable = zvl_dial_driver_read(drv, &reading);
            ready = readable && reading.writable != 0u;
            if (drv->dial.phase == ZVL_DIAL_SELECTING || drv->dial.phase == ZVL_DIAL_HIDDEN)
                drv->dial.writable = readable ? reading.writable : 0u;
        }
    }
    drv->last_ms = now_ms;
    drv->ready = ready;
    out->ready = ready;
    out->visible = drv->dial.phase == ZVL_DIAL_SELECTING ||
                   drv->dial.phase == ZVL_DIAL_REJECTED;
}
