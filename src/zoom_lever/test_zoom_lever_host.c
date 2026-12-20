/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host unit test suite for src/zoom_lever/ (state machine, driver, slot planner,
 * createEvent filter, and pure-C RGBA4444 dial renderer). */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "zoom_lever.h"
#include "../zvc_boot/zvc_guard.h"
#include "../zvc_boot/zoom_lever_loader.h"
#include "zl_dial.h"
#include "zl_dial_layout.h"
#include "zl_dial_driver.h"
#include "zl_dial_render.h"
#include "zl_input.h"
#include "zl_elf.h"
#include "zl_canvas.h"

/* ---- Mock camera backend for driver tests ------------------------------- */

typedef struct {
    int32_t raw;
    int32_t pending_raw;
    uint64_t raw_ready_at;
    int     pp;
    int     pending_pp;
    uint64_t pp_ready_at;
    uint8_t category;
    uint64_t now_ms;
    bool    reject_raw;
    bool    reject_pp;
    int     apply_raw_calls;
    int     apply_pp_calls;
} MockCam;

static bool mock_read_raw(void *user, int32_t *out)
{
    MockCam *m = (MockCam *)user;
    if (m->pending_raw && m->now_ms >= m->raw_ready_at) {
        m->raw = m->pending_raw;
        m->pending_raw = 0;
    }
    *out = m->raw;
    return m->raw > 0;
}

static bool mock_apply_raw(void *user, int32_t raw)
{
    MockCam *m = (MockCam *)user;
    ++m->apply_raw_calls;
    if (m->reject_raw) return false;
    m->pending_raw = raw;
    m->raw_ready_at = m->now_ms + 300u; /* simulate 300 ms camera queue lag */
    return true;
}

static bool mock_read_pp(void *user, int *out)
{
    MockCam *m = (MockCam *)user;
    if (m->pending_pp >= 0 && m->now_ms >= m->pp_ready_at) {
        m->pp = m->pending_pp;
        m->pending_pp = -1;
    }
    *out = m->pp;
    return m->pp >= 0;
}

static bool mock_apply_pp(void *user, int pp)
{
    MockCam *m = (MockCam *)user;
    ++m->apply_pp_calls;
    if (m->reject_pp) return false;
    m->pending_pp = pp;
    m->pp_ready_at = m->now_ms + 250u;
    return true;
}

static bool mock_read_cat(void *user, uint8_t *out)
{
    MockCam *m = (MockCam *)user;
    *out = m->category;
    return true;
}

static void init_mock(MockCam *m, ZvlDialDriver *drv, ZvlDialEventQueue *q, uint8_t cat, int32_t raw, int pp)
{
    memset(m, 0, sizeof(*m));
    m->raw = raw;
    m->pp = pp;
    m->pending_pp = -1;
    m->category = cat;
    ZvlDialDriverOps ops = {
        .read_raw = mock_read_raw,
        .apply_raw = mock_apply_raw,
        .read_pp = mock_read_pp,
        .apply_pp = mock_apply_pp,
        .read_category = mock_read_cat,
        .user = m,
    };
    zvl_dial_driver_init(drv, &ops);
    ZvlDialScene scenes[ZVL_DIAL_MODE_COUNT];
    zvl_dial_default_scenes(scenes);
    scenes[ZVL_DIAL_AUTO].exposure_raw = ZVL_EXP_CODE_IAUTO;
    zvl_dial_driver_set_scenes(drv, scenes);
    zvl_dial_queue_init(q);
}

static ZvlDialStepResult step_at(MockCam *m, ZvlDialDriver *drv, ZvlDialEventQueue *q, uint64_t t)
{
    m->now_ms = t;
    ZvlDialEnv env = { .enabled = true, .standby = true, .interrupted = false, .category = m->category };
    ZvlDialStepResult r;
    zvl_dial_driver_step(drv, &env, q, t, &r);
    return r;
}

static void test_accidental_bump_snaps_back(void)
{
    MockCam m; ZvlDialDriver drv; ZvlDialEventQueue q;
    init_mock(&m, &drv, &q, ZVL_DIAL_CATEGORY_STILL, ZVL_EXP_RAW_P, 0);
    step_at(&m, &drv, &q, 100);
    assert(drv.ready);

    /* Short accidental 150 ms bump (13.5 deg < 22.5 deg half detent) -> snaps back to P */
    zvl_dial_queue_rocker(&q, 1, true, 200);
    ZvlDialStepResult r = step_at(&m, &drv, &q, 200);
    assert(r.visible && drv.dial.moving);

    zvl_dial_queue_rocker(&q, 1, false, 350);
    r = step_at(&m, &drv, &q, 350);
    assert(r.visible && drv.dial.snapping);
    assert(drv.dial.candidate == ZVL_DIAL_P);

    /* After 600 ms settle, since candidate == actual (P), hides without writing camera */
    r = step_at(&m, &drv, &q, 960);
    assert(!r.visible && m.apply_raw_calls == 0);
    printf("[PASS] accidental bump snaps back to P without camera write\n");
}

static void test_hold_over_half_commits_after_600ms(void)
{
    MockCam m; ZvlDialDriver drv; ZvlDialEventQueue q;
    init_mock(&m, &drv, &q, ZVL_DIAL_CATEGORY_STILL, ZVL_EXP_RAW_P, 0);
    step_at(&m, &drv, &q, 100);

    /* Hold T (+1) for 300 ms -> 27 deg > 22.5 deg -> snaps forward to A */
    zvl_dial_queue_rocker(&q, 1, true, 200);
    step_at(&m, &drv, &q, 200);
    step_at(&m, &drv, &q, 480);
    zvl_dial_note_presented(&drv.dial, zvl_dial_rotation(&drv.dial, 480), 480);
    zvl_dial_queue_rocker(&q, 1, false, 500);
    ZvlDialStepResult r = step_at(&m, &drv, &q, 500);
    assert(r.visible && drv.dial.candidate == ZVL_DIAL_A);

    /* At 1050 ms (550 ms after release): still waiting in 600 ms settle window */
    r = step_at(&m, &drv, &q, 1050);
    assert(r.visible && m.apply_raw_calls == 0);

    /* At 1100 ms (600 ms after release): commits and hides immediately while reading back */
    r = step_at(&m, &drv, &q, 1100);
    assert(!r.visible && m.apply_raw_calls == 1 && drv.dial.phase == ZVL_DIAL_APPLYING);

    /* At 1450 ms (after 300 ms camera lag): readback confirms silently */
    r = step_at(&m, &drv, &q, 1450);
    assert(r.confirmed && m.raw == ZVL_EXP_RAW_A);
    printf("[PASS] hold >50%% snaps to A, settles 600ms, commits & confirms silently\n");
}

static void test_rotation_speeds(void)
{
    const int rates[] = {90, 120, 60};
    for (unsigned i = 0; i < ZVL_SPEED_COUNT; ++i) {
        for (int dir = -1; dir <= 1; dir += 2) {
            MockCam m; ZvlDialDriver drv; ZvlDialEventQueue q;
            init_mock(&m, &drv, &q, ZVL_DIAL_CATEGORY_STILL, ZVL_EXP_RAW_P, 0);
            drv.dial.rotation_speed = i;
            step_at(&m, &drv, &q, 100);
            zvl_dial_queue_rocker(&q, dir, true, 200);
            step_at(&m, &drv, &q, 200);
            unsigned slots = 0;
            for (unsigned bits = drv.dial.writable; bits; bits &= bits - 1) ++slots;
            uint32_t turn = 360000 / rates[i];
            step_at(&m, &drv, &q, 200 + turn);
            assert(drv.dial.position_mdeg == 0 && drv.dial.detents == slots);
            uint64_t now = 200 + turn + 24000 + 100;
            step_at(&m, &drv, &q, now);
            assert(drv.dial.detents == slots * (1 + 24000 / turn));
            assert(drv.dial.position_mdeg == dir * rates[i] * 100);
            assert(m.apply_raw_calls == 0);
        }
        for (unsigned j = 0; j < ZVL_SPEED_COUNT; ++j) {
            MockCam m; ZvlDialDriver drv; ZvlDialEventQueue q;
            init_mock(&m, &drv, &q, ZVL_DIAL_CATEGORY_STILL, ZVL_EXP_RAW_P, 0);
            drv.dial.rotation_speed = i;
            drv.dial.settle_ms = zvl_settle_ms(j);
            step_at(&m, &drv, &q, 100);
            zvl_dial_queue_rocker(&q, 1, true, 200);
            step_at(&m, &drv, &q, 200);
            step_at(&m, &drv, &q, 500);
            assert(drv.dial.position_mdeg == rates[i] * 300);
            zvl_dial_note_presented(&drv.dial, drv.dial.position_mdeg, 500);
            /* Slow has not crossed halfway in the last frame, even though it has at release. */
            zvl_dial_queue_rocker(&q, 1, false, 600);
            step_at(&m, &drv, &q, 600);
            assert(drv.dial.candidate == (i == ZVL_SPEED_SLOW ? ZVL_DIAL_P : ZVL_DIAL_A));
            assert(drv.dial.confirm_at_ms == 600 + zvl_settle_ms(j));
        }
    }
    printf("[PASS] rotation rates, both directions, multiple turns, displayed snap and 9 speed pairs\n");
}

static void test_settle_speeds(void)
{
    const uint32_t delays[] = {600, 300, 900};
    for (unsigned i = 0; i < ZVL_SPEED_COUNT; ++i) {
        for (unsigned late = 0; late <= 1; ++late) {
            MockCam m; ZvlDialDriver drv; ZvlDialEventQueue q;
            init_mock(&m, &drv, &q, ZVL_DIAL_CATEGORY_STILL, ZVL_EXP_RAW_P, 0);
            drv.dial.settle_ms = zvl_settle_ms(i);
            step_at(&m, &drv, &q, 100);
            zvl_dial_queue_rocker(&q, 1, true, 200);
            step_at(&m, &drv, &q, 200);
            step_at(&m, &drv, &q, 480);
            zvl_dial_note_presented(&drv.dial, zvl_dial_rotation(&drv.dial, 480), 480);
            zvl_dial_queue_rocker(&q, 1, false, 500);
            uint64_t processed = late ? 500 + delays[i] + 1 : 500;
            uint64_t due = processed + (late ? 300 : delays[i]);
            step_at(&m, &drv, &q, processed);
            assert(drv.dial.confirm_at_ms == due);
            step_at(&m, &drv, &q, due - 1);
            assert(m.apply_raw_calls == 0);
            step_at(&m, &drv, &q, due);
            assert(m.apply_raw_calls == 1);
        }
    }
    printf("[PASS] three settle deadlines and delayed release protection\n");
}

static void test_v1_config(void)
{
    /* Legacy little-endian image with C4 backup, prior to adding P0 options. */
    const uint8_t legacy[32] = {
        'Z','V','L','C', 1,0,0,0, 9,1,1,1, 59,162,0,0,
        12,13,0,0, 0,0,0,0, 0,0,0,0, 130,59,171,64
    };
    ZvlConfig c;
    memcpy(&c, legacy, sizeof(c));
    assert(c.magic == ZVL_CFG_MAGIC && c.version == ZVL_CFG_VERSION);
    assert(zvc_crc32(&c, 28) == c.crc32);
    zvl_normalize_options(&c);
    assert(!memcmp(&c, legacy, sizeof(c)));
    assert(c.w_func == ZVL_FUNC_ISO && c.t_func == ZVL_FUNC_MODE_DIAL && c.dial_reverse);
    c.lever_disabled = 1;
    c.settle_speed = ZVL_SPEED_SLOW;
    c.crc32 = zvc_crc32(&c, 28);
    assert(!memcmp(&c, legacy, 20));
    assert(((uint8_t *)&c)[20] == 1 && ((uint8_t *)&c)[21] == 2);
    assert(c.rotation_speed == ZVL_SPEED_NORMAL);
    c.rotation_speed = ZVL_SPEED_FAST;
    assert(((uint8_t *)&c)[22] == 1 && c.settle_speed == ZVL_SPEED_SLOW);
    assert(zvc_crc32(&c, 28) != c.crc32);
    c.crc32 = zvc_crc32(&c, 28);
    c.settle_speed ^= 1;
    assert(zvc_crc32(&c, 28) != c.crc32);
    printf("[PASS] v1 binary compatibility and CRC coverage of new fields\n");
}

static void test_unified_function(void)
{
    ZvlConfig c = { .w_func = ZVL_FUNC_ISO, .t_func = ZVL_FUNC_MODE_DIAL,
                    .dial_reverse = 1, .rotation_speed = ZVL_SPEED_SLOW,
                    .settle_speed = ZVL_SPEED_FAST, .bk_written_mask = 1 };
    ZvlConfig before = c;
    assert(zvc_zoom_selected(&c) == ZL_LEGACY && !memcmp(&before, &c, sizeof(c)));
    c.lever_disabled = 1;
    assert(zvc_zoom_selected(&c) == ZVL_FUNC_DISABLE);
    for (unsigned i = 0; i < ZVL_FUNC_COUNT; ++i) {
        zvc_zoom_assign(&c, i);
        assert(c.w_func == i && c.t_func == i && !c.lever_disabled);
        assert(zvc_zoom_selected(&c) == i);
        assert(c.dial_reverse && c.rotation_speed == ZVL_SPEED_SLOW &&
               c.settle_speed == ZVL_SPEED_FAST && c.bk_written_mask == 1);
        ZvlSlotPlan plan;
        zvl_build_slot_plan(c.w_func, c.t_func, &plan);
        assert(!plan.slot_overflow && plan.w_keycode == plan.t_keycode);
        if (i >= ZVL_FUNC_EXP_FOCUS)
            assert(plan.vslot_used == 1 && plan.w_keycode == ZVL_KEY_CUSTOM4);
        else
            assert(!plan.vslot_used);
    }
    printf("[PASS] unified W/T assignment, legacy settings and single C4 slot\n");
}

static void test_master_disable(void)
{
    ZvlConfig c = {0};
    ZvlInputState st;
    zvl_input_init(&st);
    assert(!c.lever_disabled && zvl_settle_ms(c.settle_speed) == 600);
    c.lever_disabled = c.rotation_speed = c.settle_speed = 255;
    zvl_normalize_options(&c);
    assert(!c.lever_disabled && c.settle_speed == ZVL_SPEED_NORMAL && c.rotation_speed == ZVL_SPEED_NORMAL);
    c.lever_disabled = 1;
    zvl_input_apply_config(&st, &c);
    const uint32_t keys[] = {ZVL_KEY_ZOOM_W, ZVL_KEY_ZOOM_T, ZVL_KEY_ZOOM_W_AUX, ZVL_KEY_ZOOM_T_AUX};
    for (unsigned pass = 0; pass < 2; ++pass) {
        st.playback_active = pass;
        st.mode_dial_ready = true;
        for (unsigned k = 0; k < 4; ++k) {
            uint32_t act = 0;
            assert(zvl_input_process_key(&st, keys[k], true) == ZVL_ACT_CONSUME_SYS);
            assert(zvl_input_filter_create_event(&st, keys[k] | 2u, &act));
            assert(zvl_input_process_key(&st, keys[k], false) == ZVL_ACT_CONSUME_SYS);
            assert(zvl_input_filter_create_event(&st, keys[k], &act));
            assert(!zvl_input_filter_create_event(&st, ZVL_KEY_S1 | 2u, &act));
        }
        c.w_func = ZVL_FUNC_ISO;
        c.t_func = ZVL_FUNC_MODE_DIAL;
        zvl_input_apply_config(&st, &c);
    }
    st.playback_active = false;
    c.lever_disabled = 0;
    zvl_input_apply_config(&st, &c);
    assert(st.w_func == ZVL_FUNC_ISO && st.t_func == ZVL_FUNC_MODE_DIAL);
    assert(zvl_input_process_key(&st, ZVL_KEY_ZOOM_W, true) & ZVL_ACT_ZOOM_W_REMAP);
    uint32_t slot = zvl_input_remap_keycode(&st, true);
    c.lever_disabled = 1;
    zvl_input_apply_config(&st, &c);
    assert(zvl_input_process_key(&st, ZVL_KEY_ZOOM_W, false) & ZVL_ACT_ZOOM_W_REMAP);
    assert(slot && slot == zvl_input_remap_keycode(&st, true));
    printf("[PASS] master disable, playback, legacy defaults and paired shortcut release\n");
}

static void test_menu_cancel_and_ok_confirm(void)
{
    MockCam m; ZvlDialDriver drv; ZvlDialEventQueue q;
    init_mock(&m, &drv, &q, ZVL_DIAL_CATEGORY_STILL, ZVL_EXP_RAW_P, 0);
    step_at(&m, &drv, &q, 100);

    /* Hold 400 ms -> A, then cancel via MENU during 600 ms settle */
    zvl_dial_queue_rocker(&q, 1, true, 200);
    step_at(&m, &drv, &q, 200);
    zvl_dial_queue_rocker(&q, 1, false, 600);
    step_at(&m, &drv, &q, 600);
    assert(drv.dial.candidate == ZVL_DIAL_A);

    zvl_dial_queue_push(&q, ZVL_DIAL_EV_CANCEL, 750);
    ZvlDialStepResult r = step_at(&m, &drv, &q, 750);
    assert(!r.visible && m.apply_raw_calls == 0);

    /* Now hold 500 ms -> A, confirm immediately with OK without waiting 600 ms */
    zvl_dial_queue_rocker(&q, 1, true, 1000);
    step_at(&m, &drv, &q, 1000);
    step_at(&m, &drv, &q, 1480);
    zvl_dial_note_presented(&drv.dial, zvl_dial_rotation(&drv.dial, 1480), 1480);
    zvl_dial_queue_rocker(&q, 1, false, 1500);
    step_at(&m, &drv, &q, 1500);
    zvl_dial_queue_push(&q, ZVL_DIAL_EV_CONFIRM, 1550);
    r = step_at(&m, &drv, &q, 1550);
    assert(!r.visible && m.apply_raw_calls == 1);
    printf("[PASS] MENU cancel aborts write; OK confirms immediately\n");
}

static void test_memory_preset_and_sq_skips_auto(void)
{
    MockCam m; ZvlDialDriver drv; ZvlDialEventQueue q;
    /* S&Q starts in P, PP=0; AUTO is disabled in S&Q so W (-1) from P wraps directly to 3 (M+PP8) */
    init_mock(&m, &drv, &q, ZVL_DIAL_CATEGORY_SQ, ZVL_EXP_RAW_P, 0);
    step_at(&m, &drv, &q, 100);

    /* Hold W (-1) for 600 ms -> crosses midpoint between P (0) and 3 (-90 deg -> mid -45 deg at 500 ms) */
    zvl_dial_queue_rocker(&q, -1, true, 200);
    step_at(&m, &drv, &q, 200);
    step_at(&m, &drv, &q, 780);
    zvl_dial_note_presented(&drv.dial, zvl_dial_rotation(&drv.dial, 780), 780);
    zvl_dial_queue_rocker(&q, -1, false, 800);
    step_at(&m, &drv, &q, 800);
    assert(drv.dial.candidate == ZVL_DIAL_MEMORY_3);

    /* Confirm: must apply M first, wait for M readback, THEN apply PP8 */
    zvl_dial_queue_push(&q, ZVL_DIAL_EV_CONFIRM, 850);
    step_at(&m, &drv, &q, 850);
    assert(m.apply_raw_calls == 1 && m.apply_pp_calls == 0);

    /* After 300 ms M readback completes -> PP8 is sent */
    step_at(&m, &drv, &q, 1200);
    assert(m.raw == ZVL_EXP_RAW_M && m.apply_pp_calls == 1);

    /* After 250 ms PP8 readback completes -> confirmed */
    ZvlDialStepResult r = step_at(&m, &drv, &q, 1500);
    assert(r.confirmed && m.pp == 8);
    printf("[PASS] S&Q skips AUTO; preset 3 sequences M readback then PP8\n");
}

/* Start at a presented candidate so the tests exercise the actual confirm,
 * dispatch, async camera readback and completion paths independently of speed. */
static uint64_t select_mode(MockCam *m, ZvlDialDriver *drv, ZvlDialEventQueue *q, ZvlDialMode target)
{
    uint64_t t = m->now_ms + 1000;
    step_at(m, drv, q, t);
    ZvlDialReading r;
    assert(zvl_dial_driver_read(drv, &r) && r.active != target);
    drv->dial.phase = ZVL_DIAL_SELECTING;
    drv->dial.start_mode = r.active;
    drv->dial.candidate = target;
    drv->dial.presented_in_gesture = true;
    zvl_dial_queue_push(q, ZVL_DIAL_EV_CONFIRM, ++t);
    step_at(m, drv, q, t);
    return t;
}

static void switch_mode(MockCam *m, ZvlDialDriver *drv, ZvlDialEventQueue *q, ZvlDialMode target)
{
    uint64_t t = select_mode(m, drv, q, target);
    step_at(m, drv, q, t + 300);
    step_at(m, drv, q, t + 550);
    assert(drv->dial.actual == target && !drv->pending_valid);
    assert(drv->saved_pp == ZVL_DIAL_PP_KEEP || target >= ZVL_DIAL_MEMORY_1);
}

static void test_pp_restore(void)
{
    MockCam m; ZvlDialDriver drv; ZvlDialEventQueue q;
    for (int pp = 0; pp <= ZVL_DIAL_PP_MAX; ++pp) {
        for (int target = ZVL_DIAL_P; target <= ZVL_DIAL_M; ++target) {
            init_mock(&m, &drv, &q, ZVL_DIAL_CATEGORY_STILL, ZVL_EXP_RAW_A, pp);
            switch_mode(&m, &drv, &q, ZVL_DIAL_MEMORY_2);
            assert(m.pp == 7 && drv.saved_pp == pp);
            switch_mode(&m, &drv, &q, ZVL_DIAL_MEMORY_1);
            assert(m.pp == 0 && drv.saved_pp == pp);
            switch_mode(&m, &drv, &q, ZVL_DIAL_MEMORY_3);
            assert(m.pp == 8 && drv.saved_pp == pp);
            int writes = m.apply_pp_calls;
            switch_mode(&m, &drv, &q, (ZvlDialMode)target);
            assert(m.pp == pp && m.apply_pp_calls == writes + (pp != 8));
            switch_mode(&m, &drv, &q, target == ZVL_DIAL_P ? ZVL_DIAL_A : ZVL_DIAL_P);
            assert(m.pp == pp && m.apply_pp_calls == writes + (pp != 8));
        }
    }
    init_mock(&m, &drv, &q, ZVL_DIAL_CATEGORY_STILL, ZVL_EXP_RAW_M, 6);
    switch_mode(&m, &drv, &q, ZVL_DIAL_MEMORY_3);
    switch_mode(&m, &drv, &q, ZVL_DIAL_AUTO);
    assert(m.pp == 8 && m.apply_pp_calls == 1);
    m.pp = -1; /* AUTO temporarily hides PP; wait for PASM readback. */
    uint64_t at = select_mode(&m, &drv, &q, ZVL_DIAL_A);
    step_at(&m, &drv, &q, at + 300);
    assert(drv.pending_valid && drv.saved_pp == 6 && m.apply_pp_calls == 1);
    m.pp = 8;
    step_at(&m, &drv, &q, at + 350);
    step_at(&m, &drv, &q, at + 600);
    assert(m.pp == 6 && drv.saved_pp == ZVL_DIAL_PP_KEEP);
    switch_mode(&m, &drv, &q, ZVL_DIAL_MEMORY_1);
    assert(m.pp == 0 && drv.saved_pp == 6);
    switch_mode(&m, &drv, &q, ZVL_DIAL_M);
    assert(m.pp == 6);
    printf("[PASS] restore original PP across presets, PASM and AUTO\n");
}

static void test_pp_ownership(void)
{
    MockCam m; ZvlDialDriver drv; ZvlDialEventQueue q;
    init_mock(&m, &drv, &q, ZVL_DIAL_CATEGORY_STILL, ZVL_EXP_RAW_P, 6);
    switch_mode(&m, &drv, &q, ZVL_DIAL_MEMORY_2);
    m.pp = 4;
    switch_mode(&m, &drv, &q, ZVL_DIAL_A);
    assert(m.pp == 4 && m.apply_pp_calls == 1);
    switch_mode(&m, &drv, &q, ZVL_DIAL_MEMORY_3);
    uint64_t t = select_mode(&m, &drv, &q, ZVL_DIAL_S);
    m.pp = 5; /* manual edit before exposure acknowledgement */
    step_at(&m, &drv, &q, t + 300);
    assert(m.pp == 5 && m.apply_pp_calls == 2 && drv.saved_pp == ZVL_DIAL_PP_KEEP);
    switch_mode(&m, &drv, &q, ZVL_DIAL_MEMORY_1);
    m.reject_pp = true;
    t = select_mode(&m, &drv, &q, ZVL_DIAL_A);
    step_at(&m, &drv, &q, t + 300);
    assert(drv.dial.phase == ZVL_DIAL_REJECTED && drv.saved_pp == 5);
    m.reject_pp = false;
    switch_mode(&m, &drv, &q, ZVL_DIAL_P);
    assert(m.pp == 5);
    switch_mode(&m, &drv, &q, ZVL_DIAL_MEMORY_2);
    t = select_mode(&m, &drv, &q, ZVL_DIAL_A);
    m.category = ZVL_DIAL_CATEGORY_MOVIE;
    int writes = m.apply_pp_calls;
    step_at(&m, &drv, &q, t + 300);
    assert(m.apply_pp_calls == writes);
    printf("[PASS] manual PP edits, rejected restoration and category interruption\n");
}

static void test_pp_late_and_cancel(void)
{
    MockCam m; ZvlDialDriver drv; ZvlDialEventQueue q;
    init_mock(&m, &drv, &q, ZVL_DIAL_CATEGORY_STILL, ZVL_EXP_RAW_M, 6);
    uint64_t t = select_mode(&m, &drv, &q, ZVL_DIAL_MEMORY_2);
    m.pp_ready_at = t + ZVL_DIAL_TIMEOUT_MS + 100;
    step_at(&m, &drv, &q, t + ZVL_DIAL_TIMEOUT_MS);
    assert(drv.dial.phase == ZVL_DIAL_REJECTED && drv.saved_pp == ZVL_DIAL_PP_KEEP);
    step_at(&m, &drv, &q, m.pp_ready_at);
    assert(drv.dial.phase == ZVL_DIAL_CONFIRMED && drv.saved_pp == 6);

    /* Menu interruption clears dial.actual. Re-identify memory 2 on return. */
    ZvlDialEnv menu = { .enabled = true, .interrupted = true, .category = ZVL_DIAL_CATEGORY_STILL };
    t = m.now_ms + 100;
    zvl_dial_driver_step(&drv, &menu, &q, t, NULL);
    step_at(&m, &drv, &q, t + 100);
    ZvlDialReading r;
    assert(zvl_dial_driver_read(&drv, &r) && r.active == ZVL_DIAL_MEMORY_2);
    zvl_dial_queue_rocker(&q, -1, true, t + 200);
    step_at(&m, &drv, &q, t + 200);
    step_at(&m, &drv, &q, t + 700);
    zvl_dial_note_presented(&drv.dial, drv.dial.position_mdeg, t + 700);
    zvl_dial_queue_rocker(&q, -1, false, t + 710);
    zvl_dial_queue_push(&q, ZVL_DIAL_EV_CANCEL, t + 720);
    step_at(&m, &drv, &q, t + 730);
    assert(m.pp == 7 && m.apply_pp_calls == 1 && drv.saved_pp == 6);
    switch_mode(&m, &drv, &q, ZVL_DIAL_M);
    assert(m.pp == 6 && !m.apply_raw_calls);
    printf("[PASS] delayed PP acknowledgement, menu interruption, cancel and same-raw M exit\n");
}

static void test_timeout_reject_and_late_readback(void)
{
    MockCam m; ZvlDialDriver drv; ZvlDialEventQueue q;
    init_mock(&m, &drv, &q, ZVL_DIAL_CATEGORY_STILL, ZVL_EXP_RAW_P, 0);
    step_at(&m, &drv, &q, 100);

    zvl_dial_queue_rocker(&q, 1, true, 200);
    step_at(&m, &drv, &q, 200);
    step_at(&m, &drv, &q, 680);
    zvl_dial_note_presented(&drv.dial, zvl_dial_rotation(&drv.dial, 680), 680);
    zvl_dial_queue_rocker(&q, 1, false, 700);
    step_at(&m, &drv, &q, 700);
    zvl_dial_queue_push(&q, ZVL_DIAL_EV_CONFIRM, 750);
    step_at(&m, &drv, &q, 750);

    /* Delay camera response past 2000 ms timeout */
    m.raw_ready_at = 3000;
    ZvlDialStepResult r = step_at(&m, &drv, &q, 2800);
    assert(r.visible && drv.dial.phase == ZVL_DIAL_REJECTED);

    /* Late readback arrives during REJECTED -> clears NOT SET silently */
    r = step_at(&m, &drv, &q, 3050);
    assert(!r.visible && drv.dial.phase == ZVL_DIAL_CONFIRMED);
    printf("[PASS] timeout shows REJECTED (NOT SET), late readback recovers\n");
}

/* ---- Mock backup for virtual slot tests --------------------------------- */
typedef struct {
    uint32_t bk[4]; /* 0:C4_S, 1:C4_M, 2:B_S, 3:B_M */
} MockBk;

static MockBk g_bk;
static int bk_idx(uint32_t id)
{
    if (id == ZVL_BKID_C4_STILL) return 0;
    if (id == ZVL_BKID_C4_MOVIE) return 1;
    if (id == ZVL_BKID_VSLOT_B_STILL) return 2;
    if (id == ZVL_BKID_VSLOT_B_MOVIE) return 3;
    return -1;
}
static int mock_bk_read(uint32_t id, void *buf)
{
    int i = bk_idx(id);
    if (i < 0) return -1;
    *(uint8_t *)buf = (uint8_t)(g_bk.bk[i] & 0xFFu); /* Mirrors real FW 2.03 1-byte Backup_read */
    return 1;
}
static int mock_bk_write(uint32_t subsys, uint32_t id, const void *buf)
{
    (void)subsys;
    int i = bk_idx(id);
    if (i < 0) return -1;
    g_bk.bk[i] = *(const uint8_t *)buf;
    return 1;
}

static int g_save_calls;
static int g_save_fail;
static int mock_save_cfg(const ZvlConfig *c)
{
    (void)c;
    g_save_calls++;
    return g_save_fail ? -1 : 0;
}

static int mock_bk_fail_movie(uint32_t subsys, uint32_t id, const void *buf)
{
    if (id == ZVL_BKID_C4_MOVIE) return -1;
    return mock_bk_write(subsys, id, buf);
}

static int mock_bk_corrupt_readback(uint32_t subsys, uint32_t id, const void *buf)
{
    (void)subsys; (void)buf;
    int i = bk_idx(id);
    if (i < 0) return -1;
    g_bk.bk[i] = 0xEEu; /* Writes wrong value -> readback must fail & rollback */
    return 0;
}

static void test_virtual_slots_and_input_filter(void)
{
    g_bk = (MockBk){ .bk = { 0x32, 0x33, 0x22, 0x23 } };
    g_save_calls = 0; g_save_fail = 0;
    ZvlBackupOps bops = { .backup_read = mock_bk_read, .backup_write = mock_bk_write };
    ZvlConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.magic = ZVL_CFG_MAGIC;
    cfg.version = ZVL_CFG_VERSION;

    /* 1. Plan B single-slot C4 policy: two distinct custom shortcuts MUST fail cleanly */
    cfg.w_func = ZVL_FUNC_EXP_FOCUS;
    cfg.t_func = ZVL_FUNC_CREATIVE_STYLE;
    bool changed = false;
    assert(zvl_sync_vslots(&bops, &cfg, mock_save_cfg, &changed) < 0);
    assert(g_bk.bk[2] == 0x22u && g_bk.bk[3] == 0x23u); /* Focus Hold untouched */

    /* 2. Single C4 slot (W=FocusMag, T=ModeDial) persists backup BEFORE write, then writes & verifies */
    cfg.t_func = ZVL_FUNC_MODE_DIAL;
    assert(zvl_sync_vslots(&bops, &cfg, mock_save_cfg, &changed) == 0 && changed);
    assert(cfg.bk_written_mask == 0x01u && g_save_calls == 1);
    assert(g_bk.bk[0] == 0x1Du && g_bk.bk[1] == 0x1Du);
    assert(cfg.bk_orig[0] == 0x32u && cfg.bk_orig[1] == 0x33u);
    assert(cfg.bk_applied[0] == 0x1Du && cfg.bk_applied[1] == 0x1Du);

    ZvlInputState st;
    zvl_input_init(&st);
    zvl_input_apply_config(&st, &cfg);
    assert(zvl_input_remap_keycode(&st, true) == ZVL_KEY_CUSTOM4);
    assert(zvl_input_remap_keycode(&st, false) == 0u);

    /* Shooting: W press remaps to C4; if playback flips mid-hold, release still pairs cleanly */
    uint32_t act = zvl_input_process_key(&st, ZVL_KEY_ZOOM_W, true);
    assert((act & ZVL_ACT_ZOOM_W_REMAP) && (act & ZVL_ACT_CONSUME_SYS));
    assert(zvl_input_process_key(&st, ZVL_KEY_ZOOM_W_AUX, true) == ZVL_ACT_CONSUME_SYS);
    st.playback_active = true;
    act = zvl_input_process_key(&st, ZVL_KEY_ZOOM_W, false);
    assert((act & ZVL_ACT_ZOOM_W_REMAP) && !st.zoom_w_is_down);
    /* Subsequent press in playback passes through to native magnification */
    assert(zvl_input_process_key(&st, ZVL_KEY_ZOOM_W, true) == ZVL_ACT_NONE);
    st.playback_active = false;

    /* 3. Mode dial createEvent filter: OK confirms, S1 cancels WITHOUT dropping S1, Power passes */
    cfg.w_func = ZVL_FUNC_MODE_DIAL;
    zvl_input_apply_config(&st, &cfg);
    st.mode_dial_visible = true;

    uint32_t ev_act = 0;
    assert(zvl_input_filter_create_event(&st, ZVL_KEY_ENTER | 2u, &ev_act) == true);
    assert(ev_act & ZVL_ACT_MODE_DIAL_CONFIRM);
    assert(zvl_input_filter_create_event(&st, ZVL_KEY_ENTER | 1u, &ev_act) == true);
    assert(zvl_input_filter_create_event(&st, ZVL_KEY_S1 | 2u, &ev_act) == false);
    assert(ev_act & ZVL_ACT_MODE_DIAL_CANCEL);
    assert(zvl_input_filter_create_event(&st, ZVL_KEY_POWER | 2u, &ev_act) == false);
    printf("[PASS] C4 single-slot policy, paired playback release & createEvent filter\n");
}

static void test_vslot_transactions_and_recovery(void)
{
    ZvlBackupOps bops = { .backup_read = mock_bk_read, .backup_write = mock_bk_write };
    ZvlConfig cfg;
    bool changed = false;

    /* A. NULL Backup ops MUST fail (never silently return 0) */
    memset(&cfg, 0, sizeof(cfg));
    cfg.w_func = ZVL_FUNC_EXP_FOCUS;
    ZvlBackupOps null_ops = { 0, 0 };
    assert(zvl_sync_vslots(&null_ops, &cfg, mock_save_cfg, &changed) < 0);

    /* B. Disk save failure aborts BEFORE modifying camera Backup */
    g_bk = (MockBk){ .bk = { 0x32, 0x33, 0x22, 0x23 } };
    g_save_fail = 1;
    assert(zvl_sync_vslots(&bops, &cfg, mock_save_cfg, &changed) < 0);
    assert(g_bk.bk[0] == 0x32u && g_bk.bk[1] == 0x33u && cfg.bk_written_mask == 0u);
    g_save_fail = 0;

    /* C. Partial movie write failure rolls back still slot & clears mask if rollback verified */
    ZvlBackupOps fail_mv = { .backup_read = mock_bk_read, .backup_write = mock_bk_fail_movie };
    assert(zvl_sync_vslots(&fail_mv, &cfg, mock_save_cfg, &changed) < 0);
    assert(g_bk.bk[0] == 0x32u && g_bk.bk[1] == 0x33u && cfg.bk_written_mask == 0u);

    /* D. Readback mismatch triggers rollback */
    ZvlBackupOps bad_rb = { .backup_read = mock_bk_read, .backup_write = mock_bk_corrupt_readback };
    assert(zvl_sync_vslots(&bad_rb, &cfg, mock_save_cfg, &changed) < 0);
    assert(cfg.bk_written_mask == 0x01u); /* Rollback also corrupted -> retains mask! */

    /* E. Failed movie restore MUST retain bk_written_mask bit 0 */
    g_bk = (MockBk){ .bk = { 0x32, 0x33, 0x22, 0x23 } };
    memset(&cfg, 0, sizeof(cfg));
    cfg.w_func = ZVL_FUNC_EXP_FOCUS;
    assert(zvl_sync_vslots(&bops, &cfg, mock_save_cfg, &changed) == 0);
    cfg.w_func = ZVL_FUNC_STOCK;
    assert(zvl_sync_vslots(&fail_mv, &cfg, mock_save_cfg, &changed) < 0);
    assert((cfg.bk_written_mask & 1u) != 0u); /* Recovery record preserved! */
    assert(zvl_sync_vslots(&bops, &cfg, mock_save_cfg, &changed) == 0);
    assert(cfg.bk_written_mask == 0u && g_bk.bk[0] == 0x32u && g_bk.bk[1] == 0x33u);

    /* F. User manual edit to C4 movie slot after reboot is preserved on restore */
    cfg.w_func = ZVL_FUNC_EXP_FOCUS;
    assert(zvl_sync_vslots(&bops, &cfg, mock_save_cfg, &changed) == 0);
    g_bk.bk[1] = 0x77u; /* User changed C4 movie externally */
    cfg.w_func = ZVL_FUNC_STOCK;
    assert(zvl_sync_vslots(&bops, &cfg, mock_save_cfg, &changed) == 0);
    assert(g_bk.bk[0] == 0x32u && g_bk.bk[1] == 0x77u && cfg.bk_written_mask == 0u);
    printf("[PASS] vslot transactions, readback rollback, restore mask & user-edit preservation\n");
}

static void test_security_dial_edge_cases(void)
{
    /* 1. No displayed pose -> 400 ms hold MUST NOT commit */
    MockCam m; ZvlDialDriver drv; ZvlDialEventQueue q;
    init_mock(&m, &drv, &q, ZVL_DIAL_CATEGORY_STILL, ZVL_EXP_RAW_P, 0);
    step_at(&m, &drv, &q, 100);
    zvl_dial_queue_rocker(&q, 1, true, 200); step_at(&m, &drv, &q, 200);
    step_at(&m, &drv, &q, 590);
    /* Intentionally NO zvl_dial_note_presented() */
    zvl_dial_queue_rocker(&q, 1, false, 600); step_at(&m, &drv, &q, 600);
    step_at(&m, &drv, &q, 1400);
    assert(m.apply_raw_calls == 0 && m.apply_pp_calls == 0);

    /* 2. Unknown positive exposure raw (99) -> refuses to open or commit AUTO */
    init_mock(&m, &drv, &q, ZVL_DIAL_CATEGORY_STILL, 99, 0);
    step_at(&m, &drv, &q, 100);
    assert(!drv.ready);
    zvl_dial_queue_rocker(&q, 1, true, 200); step_at(&m, &drv, &q, 200);
    step_at(&m, &drv, &q, 340);
    zvl_dial_note_presented(&drv.dial, zvl_dial_rotation(&drv.dial, 340), 340);
    zvl_dial_queue_rocker(&q, 1, false, 350); step_at(&m, &drv, &q, 350);
    step_at(&m, &drv, &q, 1150);
    assert(m.apply_raw_calls == 0 && m.apply_pp_calls == 0 && m.raw == 99);

    /* 3. External mode change P -> S during settle -> preserves S, ZERO writes */
    init_mock(&m, &drv, &q, ZVL_DIAL_CATEGORY_STILL, ZVL_EXP_RAW_P, 0);
    step_at(&m, &drv, &q, 100);
    zvl_dial_queue_rocker(&q, 1, true, 200); step_at(&m, &drv, &q, 200);
    step_at(&m, &drv, &q, 340);
    zvl_dial_note_presented(&drv.dial, zvl_dial_rotation(&drv.dial, 340), 340);
    zvl_dial_queue_rocker(&q, 1, false, 350); step_at(&m, &drv, &q, 350);
    m.raw = ZVL_EXP_RAW_S; /* External change during settle */
    step_at(&m, &drv, &q, 1150);
    assert(m.apply_raw_calls == 0 && m.apply_pp_calls == 0 && m.raw == ZVL_EXP_RAW_S);

    /* 4. Disable W must NEVER drop subsequent shutter/MENU createEvent */
    ZvlInputState st;
    zvl_input_init(&st);
    st.w_func = ZVL_FUNC_DISABLE;
    assert(zvl_input_process_key(&st, ZVL_KEY_ZOOM_W, true) == ZVL_ACT_CONSUME_SYS);
    uint32_t ev_act = 0;
    assert(zvl_input_filter_create_event(&st, ZVL_KEY_S1 | 2u, &ev_act) == false);
    assert(zvl_input_filter_create_event(&st, ZVL_KEY_MENU | 2u, &ev_act) == false);
    assert(zvl_input_filter_create_event(&st, ZVL_KEY_POWER | 2u, &ev_act) == false);
    printf("[PASS] no headless commit, unknown raw rejected, external change preserved, no key drops\n");
}

static void test_elf_resolver_and_canvas_guardrails(void)
{
    /* Synthetic ELF32 with PT_DYNAMIC before PT_LOAD and two PT_LOADs (first vaddr=0) */
    typedef struct {
        uint8_t e_ident[16]; uint16_t e_type, e_machine;
        uint32_t e_version, e_entry, e_phoff, e_shoff, e_flags;
        uint16_t e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx;
    } Hdr;
    typedef struct { uint32_t p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags, p_align; } Phdr;
    typedef struct { int32_t d_tag; uint32_t d_val; } Dyn;
    typedef struct { uint32_t st_name, st_value, st_size; uint8_t st_info, st_other; uint16_t st_shndx; } Sym;

    _Alignas(8) unsigned char data[4096];
    memset(data, 0, sizeof(data));
    uintptr_t base = (uintptr_t)data;
    Hdr *hdr = (Hdr *)data;
    memcpy(hdr->e_ident, "\x7f" "ELF\1\1\1", 7);
    hdr->e_type = 3; hdr->e_machine = 40; hdr->e_version = 1;
    hdr->e_ehsize = sizeof(*hdr); hdr->e_phoff = sizeof(*hdr);
    hdr->e_phnum = 3; hdr->e_phentsize = sizeof(Phdr);
    Phdr *ph = (Phdr *)(data + hdr->e_phoff);
    ph[0] = (Phdr){ 2, 2304, 2304, 2304, 32, 32, 6, 4 };    /* PT_DYNAMIC FIRST! */
    ph[1] = (Phdr){ 1, 0, 0, 0, 2048, 2048, 5, 2048 };       /* PT_LOAD vaddr=0 */
    ph[2] = (Phdr){ 1, 2048, 2048, 2048, 2048, 2048, 6, 2048 };
    Dyn *dy = (Dyn *)(data + 2304);
    dy[0] = (Dyn){ 6, 512 }; dy[1] = (Dyn){ 5, 768 }; dy[2] = (Dyn){ 4, 1024 };
    Sym *sy = (Sym *)(data + 512);
    sy[1] = (Sym){ 1, 1301, 4, 0x12, 0, 1 };
    memcpy(data + 769, "demo", 5);
    uint32_t *hash = (uint32_t *)(data + 1024);
    hash[0] = 1; hash[1] = 2; hash[2] = 1;
    assert(zvl_elf_find_sym(base, "demo") == base + 1301u);

    /* Canvas blit returns false when grm_lock_bits fails or canvas not ready */
    ZvlCanvas cv;
    memset(&cv, 0, sizeof(cv));
    uint16_t dummy_tile[4] = { 0 };
    assert(zvl_canvas_blit_tile(&cv, dummy_tile) == false);
    /* 60 Hz cadence toggle is disabled (no-op, never mutates ws memory) */
    uint8_t fake_ws[0x500];
    memset(fake_ws, 0xAA, sizeof(fake_ws));
    cv.widget_system = fake_ws;
    zvl_canvas_set_fast_cadence(&cv, true);
    assert(fake_ws[16] == 0xAAu && fake_ws[0x480] == 0xAAu && !cv.ws_fast_active);
    /* Sprite helper mask starts 0 and tracks all 5 verified FW 2.03 helpers */
    assert(zvl_canvas_sprite_mask(&cv) == 0u);
    cv.sprite_set_img = (void (*)(void *, uint32_t, uint32_t))1;
    cv.sprite_invalidate = (void (*)(void *))1;
    cv.element_invalidate = (void (*)(void *, int))1;
    cv.element_mark_dirty = (void (*)(void *))1;
    cv.gfximg_set_dirty = (void (*)(void *))1;
    assert(zvl_canvas_sprite_mask(&cv) == 0x1Fu);
    printf("[PASS] ELF resolver (PT_DYNAMIC first + dual PT_LOAD) & canvas guardrails\n");
}

static void dump_tile(const char *path, const ZvlDial *dial, uint64_t now_ms)
{
    ZvlDialLayout layout;
    assert(zvl_dial_layout(dial, now_ms, ZVL_SCREEN_W, ZVL_SCREEN_H, &layout));
    uint16_t *buf = (uint16_t *)calloc(ZVL_TILE_W * ZVL_TILE_H, sizeof(uint16_t));
    assert(buf != NULL);
    assert(zvl_dial_render_tile(dial, &layout, buf));
    FILE *f = fopen(path, "wb");
    assert(f != NULL);
    fwrite(buf, sizeof(uint16_t), ZVL_TILE_W * ZVL_TILE_H, f);
    fclose(f);
    free(buf);
}

static void render_samples(const char *out_dir)
{
    if (!out_dir) return;
    char path[512];
    ZvlDial d;
    zvl_dial_init(&d);
    d.phase = ZVL_DIAL_SELECTING;
    d.writable = ZVL_DIAL_ALL_MODES;
    d.actual = ZVL_DIAL_P;
    d.candidate = ZVL_DIAL_P;
    d.rotation_target_mdeg = 0;
    d.rotation_from_mdeg = 0;

    snprintf(path, sizeof(path), "%s/dial_p_idle.raw", out_dir);
    dump_tile(path, &d, 0);

    /* Mid-turn between P and A (22.5 deg), S&Q style AUTO dimmed */
    d.writable = ZVL_DIAL_ALL_MODES & (uint8_t)~ZVL_DIAL_MODE_BIT(ZVL_DIAL_AUTO);
    d.moving = true;
    d.position_mdeg = 22500;
    d.candidate = ZVL_DIAL_A;
    snprintf(path, sizeof(path), "%s/dial_turning.raw", out_dir);
    dump_tile(path, &d, 0);

    /* Preset 1 (M + PP OFF) selected while camera is in P */
    d.moving = false;
    d.writable = ZVL_DIAL_ALL_MODES;
    d.candidate = ZVL_DIAL_MEMORY_1;
    d.rotation_target_mdeg = ZVL_DIAL_MEMORY_1 * ZVL_DIAL_STEP_MDEG;
    d.rotation_from_mdeg = d.rotation_target_mdeg;
    snprintf(path, sizeof(path), "%s/dial_preset1.raw", out_dir);
    dump_tile(path, &d, 0);

    /* Orange NOT SET rejection state */
    d.phase = ZVL_DIAL_REJECTED;
    d.candidate = ZVL_DIAL_S;
    d.rotation_target_mdeg = ZVL_DIAL_S * ZVL_DIAL_STEP_MDEG;
    d.rotation_from_mdeg = d.rotation_target_mdeg;
    snprintf(path, sizeof(path), "%s/dial_rejected.raw", out_dir);
    dump_tile(path, &d, 0);
    printf("[PASS] rendered 4 RGBA4444 dial preview tiles to %s\n", out_dir);
}

static int fail_lock, fail_unlock;
static int mock_lock(void *bmp, int plane, void **out)
{
    assert(plane == -1);
    *out = bmp;
    return fail_lock;
}
static int mock_unlock(void *bmp) { (void)bmp; return fail_unlock; }

static void test_cached_render(void)
{
    enum { N = ZVL_TILE_H * ZVL_TILE_W, PITCH = ZVL_SCREEN_W + 8 };
    static uint16_t base[N], tile[N], shadow[N], full[N], screen[ZVL_SCREEN_H][PITCH];
    ZvlCanvas cv = { .canvas_ready = true, .shadow_valid = true, .shadow_buf = shadow,
        .bmp_obj = screen, .bmp_pitch = PITCH * 2, .grm_lock_bits = mock_lock,
        .grm_unlock_bits = mock_unlock, .cache.base = base };
    ZvlDial d = { .moving = true };
    zvl_dial_prepare(&cv.cache, tile);
    assert(zvl_canvas_blit_tile(&cv, tile));
    for (int i = 0; i < 720; ++i) {
        d.position_mdeg = (i < 360 ? i : 719 - i) * 1000;
        d.candidate = ((d.position_mdeg + 22500) / 45000) % 8;
        d.writable = i % 7 ? 255 : 5;
        d.actual = i / 90;
        d.phase = i % 53 ? ZVL_DIAL_SELECTING : ZVL_DIAL_REJECTED;
        ZvlDialLayout layout;
        assert(zvl_dial_layout(&d, 0, ZVL_SCREEN_W, ZVL_SCREEN_H, &layout));
        assert(zvl_dial_render_tile(&d, &layout, full));
        if (i == 700) cv.cache.base = NULL;
        assert(zvl_dial_render_cached(&d, &layout, tile, &cv.cache));
        assert(!memcmp(tile, full, sizeof(full)));
        fail_lock = i == 0 || i == 201;
        fail_unlock = i == 401;
        bool ok = zvl_canvas_blit_tile(&cv, tile);
        assert(ok == !(fail_lock || fail_unlock));
        if (!ok) continue;
        for (int y = 0; y < ZVL_TILE_H; ++y)
            assert(!memcmp(screen[y + ZVL_TILE_Y] + ZVL_TILE_X, full + y * ZVL_TILE_W,
                           ZVL_TILE_W * sizeof(uint16_t)));
    }
    puts("[PASS] 720 frames: cached vs full, reverse, lock recovery and fallback");
}

static void test_frame_pacing(void)
{
    MockCam m; ZvlDialDriver drv; ZvlDialEventQueue q;
    init_mock(&m, &drv, &q, ZVL_DIAL_CATEGORY_STILL, ZVL_EXP_RAW_P, 0);
    drv.pace_frames = true;
    step_at(&m, &drv, &q, 100);
    zvl_dial_queue_rocker(&q, 1, true, 200);
    step_at(&m, &drv, &q, 310);
    assert(drv.dial.position_mdeg == 16 * 90);
    zvl_dial_note_presented(&drv.dial, drv.dial.position_mdeg, 315);
    step_at(&m, &drv, &q, 430);
    assert(drv.dial.position_mdeg == 62 * 90);
    zvl_dial_note_presented(&drv.dial, drv.dial.position_mdeg, 434);
    assert(step_at(&m, &drv, &q, 436).coalesced);
    assert(step_at(&m, &drv, &q, 441).coalesced);
    assert(drv.dial.position_mdeg == 62 * 90 && drv.dial.motion_at_ms == 430);
    step_at(&m, &drv, &q, 463);
    assert(drv.dial.position_mdeg == 106 * 90);
    zvl_dial_note_presented(&drv.dial, drv.dial.position_mdeg, 467);
    zvl_dial_queue_rocker(&q, 1, false, 700);
    step_at(&m, &drv, &q, 720);
    assert(drv.dial.candidate == ZVL_DIAL_P && drv.dial.confirm_at_ms == 1300);
    /* The UI was stalled for the entire press. No held frame was visible. */
    init_mock(&m, &drv, &q, ZVL_DIAL_CATEGORY_STILL, ZVL_EXP_RAW_P, 0);
    drv.pace_frames = true;
    step_at(&m, &drv, &q, 100);
    zvl_dial_queue_rocker(&q, 1, true, 200);
    zvl_dial_queue_rocker(&q, 1, false, 520);
    step_at(&m, &drv, &q, 530);
    assert(drv.dial.rotation_from_mdeg == 16 * 90);
    assert(drv.dial.candidate == ZVL_DIAL_P && drv.dial.confirm_at_ms == 1120);
    zvl_dial_note_presented(&drv.dial, zvl_dial_rotation(&drv.dial, 530), 530);
    step_at(&m, &drv, &q, 1121);
    assert(!m.apply_raw_calls && !m.apply_pp_calls);
    puts("[PASS] delayed start, slow frame, normal cadence and release deadline");
}

static void test_burst_input(void)
{
    MockCam m; ZvlDialDriver drv; ZvlDialEventQueue q;
    for (int dir = -1; dir <= 1; dir += 2) {
        for (int speed = 0; speed < ZVL_SPEED_COUNT; ++speed) {
            const int rates[] = {90, 120, 60};
            int rate = rates[speed];
            init_mock(&m, &drv, &q, ZVL_DIAL_CATEGORY_STILL, ZVL_EXP_RAW_P, 0);
            drv.pace_frames = true;
            drv.dial.rotation_speed = speed;
            step_at(&m, &drv, &q, 100);
            zvl_dial_queue_rocker(&q, dir, true, 200);
            step_at(&m, &drv, &q, 200);
            zvl_dial_note_presented(&drv.dial, 0, 205);
            uint64_t now = 200;
            for (int i = 0; i < 20; ++i) {
                now += 45;
                assert(!step_at(&m, &drv, &q, now).coalesced);
                assert(drv.dial.position_mdeg == dir * rate * (i * 67 + 37));
                zvl_dial_note_presented(&drv.dial, drv.dial.position_mdeg, now + 5);
                now += 22;
                assert(!step_at(&m, &drv, &q, now).coalesced);
                assert(drv.dial.position_mdeg == dir * rate * (i + 1) * 67);
                zvl_dial_note_presented(&drv.dial, drv.dial.position_mdeg, now + 5);
            }
            assert(step_at(&m, &drv, &q, now + 7).coalesced);
            int32_t shown = drv.dial.position_mdeg;
            zvl_dial_queue_rocker(&q, dir, false, now + 8);
            assert(!step_at(&m, &drv, &q, now + 9).coalesced);
            assert(drv.dial.rotation_from_mdeg == shown && drv.dial.confirm_at_ms == now + 608);
            zvl_dial_note_presented(&drv.dial, shown, now + 10);
            assert(step_at(&m, &drv, &q, now + 12).coalesced);
            zvl_dial_queue_rocker(&q, -dir, true, now + 13);
            assert(!step_at(&m, &drv, &q, now + 14).coalesced);
            assert(drv.dial.repeat_direction == -dir && !drv.motion_carry_ms);
            zvl_dial_note_presented(&drv.dial, drv.dial.position_mdeg, now + 15);
            zvl_dial_queue_push(&q, ZVL_DIAL_EV_CANCEL, now + 16);
            assert(!step_at(&m, &drv, &q, now + 17).visible);
            assert(!m.apply_raw_calls && !m.apply_pp_calls);
        }
    }
    puts("[PASS] alternating cadence, three rates, reverse, release and cancel inside bursts");
}

int main(int argc, char **argv)
{
    test_cached_render();
    test_frame_pacing();
    test_burst_input();
    test_accidental_bump_snaps_back();
    test_hold_over_half_commits_after_600ms();
    test_rotation_speeds();
    test_settle_speeds();
    test_v1_config();
    test_unified_function();
    test_master_disable();
    test_menu_cancel_and_ok_confirm();
    test_memory_preset_and_sq_skips_auto();
    test_pp_restore();
    test_pp_ownership();
    test_pp_late_and_cancel();
    test_timeout_reject_and_late_readback();
    test_virtual_slots_and_input_filter();
    test_vslot_transactions_and_recovery();
    test_security_dial_edge_cases();
    test_elf_resolver_and_canvas_guardrails();
    if (argc > 1) render_samples(argv[1]);
    printf("ALL ZOOM LEVER HOST TESTS PASSED\n");
    return 0;
}
