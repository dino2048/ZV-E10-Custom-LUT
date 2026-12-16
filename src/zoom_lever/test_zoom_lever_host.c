/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host unit test suite for src/zoom_lever/ (state machine, driver, slot planner,
 * createEvent filter, and pure-C RGBA4444 dial renderer). */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "zoom_lever.h"
#include "zl_dial.h"
#include "zl_dial_layout.h"
#include "zl_dial_driver.h"
#include "zl_dial_render.h"
#include "zl_input.h"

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

static void test_timeout_reject_and_late_readback(void)
{
    MockCam m; ZvlDialDriver drv; ZvlDialEventQueue q;
    init_mock(&m, &drv, &q, ZVL_DIAL_CATEGORY_STILL, ZVL_EXP_RAW_P, 0);
    step_at(&m, &drv, &q, 100);

    zvl_dial_queue_rocker(&q, 1, true, 200);
    step_at(&m, &drv, &q, 200);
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
    *(uint32_t *)buf = g_bk.bk[i];
    return 0;
}
static int mock_bk_write(uint32_t subsys, uint32_t id, const void *buf)
{
    (void)subsys;
    int i = bk_idx(id);
    if (i < 0) return -1;
    g_bk.bk[i] = *(const uint32_t *)buf;
    return 0;
}

static void test_virtual_slots_and_input_filter(void)
{
    g_bk = (MockBk){ .bk = { 0x00, 0x00, 0x22, 0x23 } };
    ZvlBackupOps bops = { .backup_read = mock_bk_read, .backup_write = mock_bk_write };
    ZvlConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.magic = ZVL_CFG_MAGIC;
    cfg.version = ZVL_CFG_VERSION;

    /* 1. W=FocusMag, T=CreativeStyle -> allocates C4 + FocusHold */
    cfg.w_func = ZVL_FUNC_EXP_FOCUS;
    cfg.t_func = ZVL_FUNC_CREATIVE_STYLE;
    bool changed = false;
    assert(zvl_sync_vslots(&bops, &cfg, &changed) == 0 && changed);
    assert(cfg.bk_written_mask == 0x03u);
    assert(g_bk.bk[0] == 0x1Du && g_bk.bk[1] == 0x1Du);
    assert(g_bk.bk[2] == 0x0Du && g_bk.bk[3] == 0x0Du);
    assert(cfg.bk_orig[2] == 0x22u && cfg.bk_orig[3] == 0x23u);

    ZvlInputState st;
    zvl_input_init(&st);
    zvl_input_apply_config(&st, &cfg);
    assert(zvl_input_remap_keycode(&st, true) == ZVL_KEY_CUSTOM4);
    assert(zvl_input_remap_keycode(&st, false) == ZVL_KEY_VSLOT_B);

    /* Shooting: W press remaps to C4; playback passes through to stock zoom */
    uint32_t act = zvl_input_process_key(&st, ZVL_KEY_ZOOM_W, true);
    assert((act & ZVL_ACT_ZOOM_W_REMAP) && (act & ZVL_ACT_CONSUME_SYS));
    assert(zvl_input_process_key(&st, ZVL_KEY_ZOOM_W_AUX, true) == ZVL_ACT_CONSUME_SYS);
    act = zvl_input_process_key(&st, ZVL_KEY_ZOOM_W, false);
    assert(act & ZVL_ACT_ZOOM_W_REMAP);

    st.playback_active = true;
    assert(zvl_input_process_key(&st, ZVL_KEY_ZOOM_W, true) == ZVL_ACT_NONE);
    st.playback_active = false;

    /* 2. Reset T to Stock -> FocusHold slot restored to original 0x22/0x23 */
    cfg.t_func = ZVL_FUNC_STOCK;
    assert(zvl_sync_vslots(&bops, &cfg, &changed) == 0 && changed);
    assert(cfg.bk_written_mask == 0x01u);
    assert(g_bk.bk[2] == 0x22u && g_bk.bk[3] == 0x23u);

    /* 3. Mode dial createEvent filter: OK confirms, MENU cancels, S1 cancels WITHOUT dropping S1 */
    cfg.w_func = ZVL_FUNC_MODE_DIAL;
    cfg.t_func = ZVL_FUNC_MODE_DIAL;
    zvl_input_apply_config(&st, &cfg);
    st.mode_dial_visible = true;

    uint32_t ev_act = 0;
    assert(zvl_input_filter_create_event(&st, ZVL_KEY_ENTER | 2u, &ev_act) == true);
    assert(ev_act & ZVL_ACT_MODE_DIAL_CONFIRM);
    assert(zvl_input_filter_create_event(&st, ZVL_KEY_ENTER | 1u, &ev_act) == true);

    assert(zvl_input_filter_create_event(&st, ZVL_KEY_S1 | 2u, &ev_act) == false); /* passthrough! */
    assert(ev_act & ZVL_ACT_MODE_DIAL_CANCEL);
    printf("[PASS] C4/FocusHold virtual slots, backup restore & createEvent filter\n");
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

int main(int argc, char **argv)
{
    test_accidental_bump_snaps_back();
    test_hold_over_half_commits_after_600ms();
    test_menu_cancel_and_ok_confirm();
    test_memory_preset_and_sq_skips_auto();
    test_timeout_reject_and_late_readback();
    test_virtual_slots_and_input_filter();
    if (argc > 1) render_samples(argv[1]);
    printf("ALL ZOOM LEVER HOST TESTS PASSED\n");
    return 0;
}
