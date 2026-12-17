/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Virtual mode dial state machine (W/T rocker: 60/90/120 deg/s continuous motion,
 * half-detent snap from last presented frame, configurable settle, OK confirm,
 * MENU/shutter cancel, background readback with late-readback recovery).
 *
 * Adapted from nolan2628/ZVE10-Plugin (src/zvp_mode_dial.c, GPLv3).
 */
#include "zl_dial.h"

enum {
    ROCKER_LEVEL       = ZVL_DIAL_LEVER_MAX_LEVEL + 1,
    FULL_TURN_MDEG     = ZVL_DIAL_STEP_MDEG * ZVL_DIAL_MODE_COUNT,
    ROCKER_PERIOD_MS   = 12000, /* Common multiple of the 3, 4 and 6 second turns. */
};

_Static_assert(FULL_TURN_MDEG == 360000, "rocker speeds use millidegrees");

void zvl_dial_check_cadence(ZvlDialCadence *c, uint64_t interval_ms,
                            uint64_t work_ms, bool fast_active)
{
    if (c->backed_off) return;
    if (!c->fast) {
        if (!fast_active && interval_ms >= 24u && interval_ms <= 40u && work_ms <= 7u) {
            if (++c->streak == 3u) {
                c->fast = true;
                c->streak = 0;
            }
        } else {
            c->streak = 0;
        }
    } else if (fast_active) {
        ++c->fast_frames;
        if (c->fast_frames > 1u && (interval_ms > 25u || work_ms > 11u)) {
            if (++c->streak >= 2u || interval_ms > 42u) {
                c->fast = false;
                c->backed_off = true;
            }
        } else {
            c->streak = 0;
        }
    }
}

static int8_t pp_or_unset(int pp)
{
    return (pp >= 0 && pp <= ZVL_DIAL_PP_TOP) ? (int8_t)pp : (int8_t)ZVL_DIAL_PP_UNSET;
}

static bool read_actual(ZvlDial *dial, const ZvlDialBackend *backend)
{
    ZvlDialReading reading;
    for (unsigned i = 0; i < sizeof(reading); ++i)
        ((uint8_t *)&reading)[i] = 0;
    reading.active = ZVL_DIAL_MODE_UNKNOWN;

    if (!backend || !backend->read || !backend->read(backend->user, &reading) ||
        (unsigned)reading.active >= ZVL_DIAL_MODE_COUNT) {
        dial->actual = ZVL_DIAL_MODE_UNKNOWN;
        dial->exact = false;
        dial->pp_actual = ZVL_DIAL_PP_UNSET;
        dial->pp_writable = 0;
        return false;
    }

    dial->actual = reading.active;
    dial->exact = reading.exact;
    dial->writable = (uint8_t)(reading.writable & ZVL_DIAL_ALL_MODES);
    dial->pp_actual = reading.pp_known ? pp_or_unset(reading.pp) : (int8_t)ZVL_DIAL_PP_UNSET;
    dial->pp_writable = dial->pp_actual >= 0 ? (uint16_t)(reading.pp_writable & ZVL_DIAL_PP_ALL) : 0u;
    dial->pp_modes = (uint8_t)(reading.pp_modes & ZVL_DIAL_ALL_MODES);
    for (unsigned i = 0; i < ZVL_DIAL_MODE_COUNT; ++i) {
        dial->preset_pp[i] = (reading.preset_modes & ZVL_DIAL_MODE_BIT(i))
                             ? pp_or_unset(reading.preset_pp[i]) : (int8_t)ZVL_DIAL_PP_UNSET;
    }
    return true;
}

static uint8_t direction_bit(int direction)
{
    if (direction == -1) return 1u;
    return direction == 1 ? 2u : 0u;
}

static void stop_motion(ZvlDial *dial)
{
    dial->held = 0;
    dial->repeat_direction = 0;
    dial->moving = false;
    dial->lever_level[0] = dial->lever_level[1] = 0;
    dial->presented[0].at_ms = dial->presented[1].at_ms = 0;
}

static void hide(ZvlDial *dial)
{
    dial->last_submit_ms = 0;
    dial->phase = ZVL_DIAL_HIDDEN;
    dial->candidate = ZVL_DIAL_MODE_UNKNOWN;
    dial->start_mode = ZVL_DIAL_MODE_UNKNOWN;
    dial->presented_in_gesture = false;
    stop_motion(dial);
    dial->snapping = false;
    dial->released = false;
    dial->late_mode = ZVL_DIAL_MODE_UNKNOWN;
    dial->late_pp = ZVL_DIAL_PP_UNSET;
}

static void reject(ZvlDial *dial, uint64_t now_ms)
{
    dial->phase = ZVL_DIAL_REJECTED;
    dial->phase_at_ms = now_ms;
    stop_motion(dial);
    dial->released = false;
    dial->late_mode = ZVL_DIAL_MODE_UNKNOWN;
    dial->late_pp = ZVL_DIAL_PP_UNSET;
}

static uint64_t elapsed_ms(uint64_t now_ms, uint64_t event_ms)
{
    return now_ms >= event_ms ? now_ms - event_ms : 0;
}

void zvl_dial_init(ZvlDial *dial)
{
    for (unsigned i = 0; i < sizeof(*dial); ++i)
        ((uint8_t *)dial)[i] = 0;
    dial->settle_ms = zvl_settle_ms(ZVL_SPEED_NORMAL);
    dial->actual = ZVL_DIAL_MODE_UNKNOWN;
    dial->start_mode = ZVL_DIAL_MODE_UNKNOWN;
    dial->candidate = ZVL_DIAL_MODE_UNKNOWN;
    dial->apply_timeout_ms = ZVL_DIAL_TIMEOUT_MS;
    dial->late_mode = ZVL_DIAL_MODE_UNKNOWN;
    dial->pp_actual = ZVL_DIAL_PP_UNSET;
    dial->late_pp = ZVL_DIAL_PP_UNSET;
    for (unsigned i = 0; i < ZVL_DIAL_MODE_COUNT; ++i)
        dial->preset_pp[i] = ZVL_DIAL_PP_UNSET;
}

void zvl_dial_set_context(ZvlDial *dial, ZvlDialContext context, uint32_t generation)
{
    if (dial->context == context && dial->generation == generation)
        return;
    hide(dial);
    dial->actual = ZVL_DIAL_MODE_UNKNOWN;
    dial->exact = false;
    dial->writable = 0;
    dial->context = context;
    dial->generation = generation;
}

int32_t zvl_dial_rotation(const ZvlDial *dial, uint64_t now_ms)
{
    if (dial->moving)
        return dial->position_mdeg;
    uint64_t elapsed = elapsed_ms(now_ms, dial->animated_at_ms);
    if (elapsed >= dial->animation_ms)
        return dial->rotation_target_mdeg;

    int64_t duration = (int64_t)dial->animation_ms;
    int64_t delta = (int64_t)dial->rotation_target_mdeg - (int64_t)dial->rotation_from_mdeg;
    if (dial->snapping) {
        int64_t t = (int64_t)elapsed;
        return dial->rotation_from_mdeg +
               (int32_t)(delta * t * t * (3 * duration - 2 * t) /
                         (duration * duration * duration));
    }
    int64_t remaining = duration - (int64_t)elapsed;
    return dial->rotation_target_mdeg -
           (int32_t)(delta * remaining * remaining * remaining /
                     (duration * duration * duration));
}

static ZvlDialMode angle_mode(int32_t detent)
{
    int mode = detent % ZVL_DIAL_MODE_COUNT;
    return (ZvlDialMode)((mode + ZVL_DIAL_MODE_COUNT) % ZVL_DIAL_MODE_COUNT);
}

static int32_t next_center(uint8_t writable, int32_t angle, int direction)
{
    int32_t detent = angle / ZVL_DIAL_STEP_MDEG;
    const int32_t remainder = angle % ZVL_DIAL_STEP_MDEG;
    if (!remainder || remainder * direction > 0)
        detent += direction;
    for (unsigned i = 0; i < ZVL_DIAL_MODE_COUNT; ++i, detent += direction) {
        if (writable & ZVL_DIAL_MODE_BIT(angle_mode(detent)))
            return detent * ZVL_DIAL_STEP_MDEG;
    }
    return angle;
}

static int32_t nearest_center(const ZvlDial *dial, int direction)
{
    int32_t angle = dial->position_mdeg;
    if (angle % ZVL_DIAL_STEP_MDEG == 0 &&
        (dial->writable & ZVL_DIAL_MODE_BIT(angle_mode(angle / ZVL_DIAL_STEP_MDEG)))) {
        return angle;
    }
    int32_t before = next_center(dial->writable, angle, -direction);
    int32_t after = next_center(dial->writable, angle, direction);
    return (angle - before) * direction <= (after - angle) * direction ? before : after;
}

static void advance_rocker(ZvlDial *dial, int direction, uint64_t elapsed)
{
    uint64_t crossed = 0;
    /* Bound the multiplication and keep divisors constant on ARM. */
    uint8_t speed = __atomic_load_n(&dial->rotation_speed, __ATOMIC_ACQUIRE);
    uint32_t rate = speed == ZVL_SPEED_FAST ? 120u : speed == ZVL_SPEED_SLOW ? 60u : 90u;
    uint32_t partial = (uint32_t)(elapsed % ROCKER_PERIOD_MS) * rate;
    uint64_t cycles = (elapsed / ROCKER_PERIOD_MS) * (ROCKER_PERIOD_MS * rate / FULL_TURN_MDEG)
                    + partial / FULL_TURN_MDEG;
    if (cycles) {
        uint8_t writable = dial->writable;
        while (writable) {
            writable &= (uint8_t)(writable - 1u);
            crossed += cycles;
        }
    }
    int32_t travel = (int32_t)(partial % FULL_TURN_MDEG);
    int32_t angle = dial->position_mdeg + direction * travel;
    int32_t center = nearest_center(dial, direction);
    for (int32_t next = next_center(dial->writable, center, direction);
         (angle - (center + next) / 2) * direction > 0;
         next = next_center(dial->writable, center, direction)) {
        center = next;
        ++crossed;
    }
    dial->position_mdeg = angle % FULL_TURN_MDEG;
    dial->candidate = angle_mode(center / ZVL_DIAL_STEP_MDEG);
    uint64_t detents = (uint64_t)dial->detents + crossed;
    dial->detents = detents > UINT32_MAX ? UINT32_MAX : (uint32_t)detents;
}

static void advance_motion(ZvlDial *dial, uint64_t now_ms)
{
    if (!dial->moving)
        return;
    uint64_t elapsed = elapsed_ms(now_ms, dial->motion_at_ms);
    dial->motion_at_ms = now_ms;
    if ((dial->writable & (dial->writable - 1u)) == 0u)
        return;
    int direction = dial->repeat_direction;
    int32_t level = dial->lever_level[direction > 0];
    if (level == ROCKER_LEVEL) {
        advance_rocker(dial, direction, elapsed);
        return;
    }
    if (elapsed > 120u) elapsed = 120u;
    int32_t speed = 48 + 6 * (level - 1) * (level - 1);
    const int32_t brake_mdeg = 8000;
    while (elapsed) {
        int32_t dt = elapsed > 8u ? 8 : (int32_t)elapsed;
        int32_t angle = dial->position_mdeg;
        int32_t near = nearest_center(dial, direction);
        int32_t distance = angle >= near ? angle - near : near - angle;
        int32_t eased = speed;
        if (distance < brake_mdeg)
            eased -= speed * (brake_mdeg - distance) / (3 * brake_mdeg);
        dial->position_mdeg = (angle + direction * eased * dt) % 360000;
        const int32_t center = nearest_center(dial, direction);
        ZvlDialMode candidate = angle_mode(center / ZVL_DIAL_STEP_MDEG);
        if (candidate != dial->candidate) {
            dial->candidate = candidate;
            ++dial->detents;
        }
        elapsed -= (uint64_t)dt;
    }
}

static void snap_motion(ZvlDial *dial, uint64_t now_ms)
{
    advance_motion(dial, now_ms);
    if (dial->lever_level[dial->repeat_direction > 0] == ROCKER_LEVEL) {
        for (unsigned i = 0; i < 2; ++i) {
            ZvlDialPose pose = dial->presented[i];
            if (pose.at_ms && pose.at_ms <= now_ms) {
                dial->position_mdeg = pose.angle_mdeg;
                break;
            }
        }
    }
    const int32_t angle = dial->position_mdeg;
    const int32_t target = nearest_center(dial, dial->repeat_direction);
    const int32_t delta = target >= angle ? target - angle : angle - target;
    if (dial->writable)
        dial->candidate = angle_mode(target / ZVL_DIAL_STEP_MDEG);
    dial->moving = false;
    dial->snapping = true;
    dial->rotation_from_mdeg = angle;
    dial->rotation_target_mdeg = target;
    dial->animated_at_ms = now_ms;
    dial->animation_ms = 150u + (uint32_t)(delta < 45000 ? delta : 45000) / 500u;
}

static void step_detent(ZvlDial *dial, int direction, uint64_t now_ms)
{
    int mode = (int)dial->candidate;
    int distance = 1;
    for (; distance < ZVL_DIAL_MODE_COUNT; ++distance) {
        mode = (mode + direction + ZVL_DIAL_MODE_COUNT) % ZVL_DIAL_MODE_COUNT;
        if (dial->writable & ZVL_DIAL_MODE_BIT(mode))
            break;
    }
    if (distance == ZVL_DIAL_MODE_COUNT)
        return;

    int32_t step = distance * ZVL_DIAL_STEP_MDEG;
    int32_t target = dial->rotation_target_mdeg + direction * step;
    int32_t from = zvl_dial_rotation(dial, now_ms);
    int32_t travel = direction * (target - from);
    if (travel <= 0 || travel > step)
        from = dial->rotation_target_mdeg;
    int32_t normalized = target % 360000;
    dial->rotation_from_mdeg = from + normalized - target;
    dial->rotation_target_mdeg = normalized;
    dial->animated_at_ms = now_ms;
    dial->animation_ms = ZVL_DIAL_ANIMATION_MS;
    dial->snapping = false;
    dial->candidate = (ZvlDialMode)mode;
    ++dial->detents;
}

static bool begin_selection(ZvlDial *dial, const ZvlDialBackend *backend, uint64_t now_ms)
{
    if (!read_actual(dial, backend) || !dial->exact || !dial->writable) {
        hide(dial);
        return false;
    }
    if (dial->phase != ZVL_DIAL_SELECTING) {
        dial->phase = ZVL_DIAL_SELECTING;
        dial->snapping = false;
        dial->late_mode = ZVL_DIAL_MODE_UNKNOWN;
        dial->start_mode = dial->actual;
        dial->presented_in_gesture = false;
        dial->candidate = dial->actual;
        dial->rotation_target_mdeg = (int32_t)dial->actual * ZVL_DIAL_STEP_MDEG;
        dial->rotation_from_mdeg = dial->rotation_target_mdeg;
        dial->animated_at_ms = now_ms;
        dial->animation_ms = 0;
    }
    return true;
}

bool zvl_dial_press(ZvlDial *dial, int direction, const ZvlDialBackend *backend, uint64_t now_ms)
{
    uint8_t bit = direction_bit(direction);
    if (!bit || (dial->context != ZVL_DIAL_CONTEXT_STILL &&
                 dial->context != ZVL_DIAL_CONTEXT_MOVIE))
        return false;
    if (dial->phase == ZVL_DIAL_APPLYING || (dial->held & bit))
        return true;
    if (!begin_selection(dial, backend, now_ms))
        return false;
    if (dial->moving)
        snap_motion(dial, now_ms);
    step_detent(dial, direction, now_ms);
    dial->held |= bit;
    dial->repeat_direction = (int8_t)direction;
    dial->repeat_at_ms = now_ms + ZVL_DIAL_HOLD_MS;
    dial->released = false;
    return true;
}

bool zvl_dial_rocker(ZvlDial *dial, int direction, const ZvlDialBackend *backend, uint64_t now_ms)
{
    uint8_t bit = direction_bit(direction);
    if (!bit || dial->context == ZVL_DIAL_CONTEXT_NONE)
        return false;
    if (dial->phase == ZVL_DIAL_APPLYING)
        return true;
    unsigned index = (unsigned)(direction > 0);
    if (dial->held & bit)
        return true;
    advance_motion(dial, now_ms);
    if (!begin_selection(dial, backend, now_ms))
        return false;
    if (!dial->moving) {
        dial->position_mdeg = zvl_dial_rotation(dial, now_ms);
        dial->snapping = false;
        dial->motion_at_ms = now_ms;
        dial->moving = true;
    }
    if (dial->repeat_direction != direction || dial->lever_level[index] != ROCKER_LEVEL)
        dial->presented[0].at_ms = dial->presented[1].at_ms = 0;
    dial->held |= bit;
    dial->lever_level[index] = ROCKER_LEVEL;
    dial->repeat_direction = (int8_t)direction;
    if (dial->writable)
        dial->candidate = angle_mode(nearest_center(dial, direction) / ZVL_DIAL_STEP_MDEG);
    dial->released = false;
    return true;
}

void zvl_dial_note_presented(ZvlDial *dial, int32_t angle_mdeg, uint64_t at_ms)
{
    dial->last_submit_ms = at_ms;
    if (dial->phase == ZVL_DIAL_SELECTING)
        dial->presented_in_gesture = true;
    if (dial->moving && dial->lever_level[dial->repeat_direction > 0] == ROCKER_LEVEL &&
        (!dial->presented[0].at_ms || angle_mdeg != dial->presented[0].angle_mdeg)) {
        dial->presented[1] = dial->presented[0];
        dial->presented[0] = (ZvlDialPose){ .at_ms = at_ms, .angle_mdeg = angle_mdeg };
    }
}

void zvl_dial_release(ZvlDial *dial, int direction, uint64_t now_ms)
{
    uint8_t bit = direction_bit(direction);
    if (dial->phase == ZVL_DIAL_SELECTING && (dial->held & bit)) {
        advance_motion(dial, now_ms);
        dial->held &= (uint8_t)~bit;
        if (dial->held == 0) {
            if (dial->moving)
                snap_motion(dial, now_ms);
            dial->repeat_direction = 0;
            dial->confirm_at_ms = now_ms + __atomic_load_n(&dial->settle_ms, __ATOMIC_ACQUIRE);
            dial->released = true;
        } else if (dial->repeat_direction == direction) {
            bool other_continuous = dial->lever_level[direction < 0] != 0;
            if (dial->moving && !other_continuous) {
                snap_motion(dial, now_ms);
            } else if (!dial->moving && other_continuous) {
                dial->position_mdeg = zvl_dial_rotation(dial, now_ms);
                dial->snapping = false;
                dial->motion_at_ms = now_ms;
                dial->moving = true;
            }
            dial->repeat_direction = (int8_t)-direction;
            dial->repeat_at_ms = now_ms + ZVL_DIAL_HOLD_MS;
            dial->presented[0].at_ms = dial->presented[1].at_ms = 0;
        }
        dial->lever_level[direction > 0] = 0;
    }
}

void zvl_dial_cancel(ZvlDial *dial)
{
    if (dial->phase != ZVL_DIAL_APPLYING)
        hide(dial);
}

bool zvl_dial_confirm(ZvlDial *dial, const ZvlDialBackend *backend,
                      uint64_t now_ms, ZvlDialRequest *request)
{
    if (dial->phase != ZVL_DIAL_SELECTING || !request)
        return false;
    /* Never commit a mode change if the dial overlay was never visibly presented. */
    if (!dial->presented_in_gesture) {
        hide(dial);
        return false;
    }
    const bool was_moving = dial->moving;
    if (was_moving)
        snap_motion(dial, now_ms);
    if (!read_actual(dial, backend) || !dial->exact) {
        hide(dial);
        return false;
    }
    /* If the camera mode changed externally while selecting/settling, respect the external change. */
    if (dial->start_mode < ZVL_DIAL_MODE_COUNT && dial->actual != dial->start_mode) {
        hide(dial);
        return false;
    }
    if (dial->candidate == dial->actual || dial->candidate == dial->start_mode) {
        if (was_moving) {
            stop_motion(dial);
            dial->released = true;
            dial->confirm_at_ms = now_ms + __atomic_load_n(&dial->settle_ms, __ATOMIC_ACQUIRE);
            return false;
        }
        hide(dial);
        return false;
    }
    if (!(dial->writable & ZVL_DIAL_MODE_BIT(dial->candidate))) {
        reject(dial, now_ms);
        return false;
    }
    dial->pending = (ZvlDialRequest){
        .context = dial->context,
        .generation = dial->generation,
        .id = ++dial->next_id,
        .mode = dial->candidate,
        .picture_profile = ZVL_DIAL_PP_UNSET,
    };
    dial->phase = ZVL_DIAL_APPLYING;
    dial->phase_at_ms = now_ms;
    dial->apply_timeout_ms = ZVL_DIAL_TIMEOUT_MS;
    stop_motion(dial);
    dial->released = false;
    *request = dial->pending;
    return true;
}

bool zvl_dial_tick(ZvlDial *dial, const ZvlDialBackend *backend,
                   uint64_t now_ms, ZvlDialRequest *request)
{
    advance_motion(dial, now_ms);
    if (dial->phase == ZVL_DIAL_SELECTING && !dial->moving && dial->repeat_direction &&
        now_ms >= dial->repeat_at_ms) {
        if (!read_actual(dial, backend) || !dial->writable) {
            hide(dial);
            return false;
        }
        step_detent(dial, dial->repeat_direction, now_ms);
        dial->repeat_at_ms = now_ms + ZVL_DIAL_REPEAT_MS;
    }
    if (dial->phase == ZVL_DIAL_SELECTING && dial->released &&
        now_ms >= dial->confirm_at_ms) {
        return zvl_dial_confirm(dial, backend, now_ms, request);
    }
    if (dial->phase == ZVL_DIAL_APPLYING &&
        elapsed_ms(now_ms, dial->phase_at_ms) >= dial->apply_timeout_ms) {
        (void)read_actual(dial, backend);
        reject(dial, now_ms);
        dial->late_mode = dial->pending.mode;
        dial->late_pp = dial->pending.picture_profile;
    } else if (dial->phase == ZVL_DIAL_REJECTED &&
               (unsigned)dial->late_mode < ZVL_DIAL_MODE_COUNT &&
               read_actual(dial, backend) && dial->actual == dial->late_mode && dial->exact &&
               (dial->late_pp < 0 || dial->pp_actual == dial->late_pp)) {
        dial->phase = ZVL_DIAL_CONFIRMED;
        dial->phase_at_ms = now_ms;
        dial->late_mode = ZVL_DIAL_MODE_UNKNOWN;
    } else if (dial->phase == ZVL_DIAL_CONFIRMED &&
               elapsed_ms(now_ms, dial->phase_at_ms) >= ZVL_DIAL_CONFIRM_MS) {
        hide(dial);
    } else if (dial->phase == ZVL_DIAL_REJECTED &&
               elapsed_ms(now_ms, dial->phase_at_ms) >= ZVL_DIAL_REJECT_MS) {
        hide(dial);
    }
    return false;
}

bool zvl_dial_request_is_current(const ZvlDial *dial, const ZvlDialRequest *request)
{
    return request && dial->phase == ZVL_DIAL_APPLYING &&
           request->id == dial->pending.id && request->context == dial->context &&
           request->generation == dial->generation && request->mode == dial->pending.mode &&
           request->picture_profile == dial->pending.picture_profile;
}

void zvl_dial_set_apply_timeout(ZvlDial *dial, uint32_t timeout_ms)
{
    if (dial->phase == ZVL_DIAL_APPLYING && timeout_ms > dial->apply_timeout_ms)
        dial->apply_timeout_ms = timeout_ms;
}

void zvl_dial_complete(ZvlDial *dial, const ZvlDialBackend *backend,
                       const ZvlDialRequest *request, bool accepted, uint64_t now_ms)
{
    if (!zvl_dial_request_is_current(dial, request))
        return;
    bool readable = read_actual(dial, backend);
    if (!accepted || !readable || dial->actual != request->mode || !dial->exact ||
        (request->picture_profile >= 0 && dial->pp_actual != request->picture_profile) ||
        elapsed_ms(now_ms, dial->phase_at_ms) >= dial->apply_timeout_ms) {
        reject(dial, now_ms);
        return;
    }
    dial->phase = ZVL_DIAL_CONFIRMED;
    dial->phase_at_ms = now_ms;
}
