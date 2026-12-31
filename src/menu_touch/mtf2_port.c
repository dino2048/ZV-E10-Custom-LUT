/* Guarded full-menu touch prototype — ZV-E10 port:
 * - Main menu (PAS_MenuListTab): tap tabs, page dots, rows (1st=select, 2nd=enter),
 *   plus horizontal swipe left/right for next/prev page.
 * - Popup menu (PAS_MenuListPopup): tap row to select+confirm, vertical swipe to scroll,
 *   tap outside popup panel to cancel/close.
 *
 * ZV-E10 (BIONZ X / CXD90045, CE Linux 8.2.7.6, FW 2.02 / 2.03).
 * Verified against on-device firmware dump symbols and disassembly.
 * RAM-only injection via ptrace into libObj.so RX zero padding (0x011964f0).
 * Dynamic base addresses resolved via state block in libObj.so .data (0x013f8000).
 */
#include <stdint.h>

#define MT_FULL_MAGIC 0x4d544632u /* "MTF2" */
#define MT_FULL_VERSION 2u

/* libObj.so relative offsets */
#define MT_SYSTEM_ADDR       0x0145cb1cu  /* WidgetSystem instance in .bss */
#define MT_OFFSET_GET_POS    0x006172cdu  /* WidgetSystem::getMousePosInFramebuffer */
#define MT_OFFSET_LOOKUP     0x005f05afu  /* WidgetLayouter::getWidget */
#define MT_OFFSET_IS_HIT     0x00613335u  /* Widget::isHit */
#define MT_OFFSET_INHERITED  0x00613bd1u  /* Widget::calcFinalMode */
#define MT_OFFSET_CREATE_EVT 0x0012c651u  /* Event factory: create_event(ulong id, u8 type) */
#define MT_OFFSET_PUSH_EVT   0x0012c62du  /* Event dispatcher: push_event(Event* ev) */
#define MT_OFFSET_VIEW_MGR_PTR     0x0149221cu /* pViewManager in libObj.so .bss (2.03) */
#define MT_OFFSET_VIEW_MGR_GOT     0x013dc7b4u /* GOT entry for pViewManager (2.03) */
#define MT_OFFSET_VIEW_MGR_PTR_ALT 0x014921d4u /* pViewManager in libObj.so .bss (alt/2.02) */
#define MT_OFFSET_VIEW_MGR_GOT_ALT 0x013dc76cu /* GOT entry for pViewManager (alt/2.02) */

/* viewUnified2.so relative offsets */
#define MT_OFFSET_VTV_PAS_TAB 0x00c09e28u /* PAS_MenuListTab vtable addr pt (verified live: 0x168d8e28 - 0x15ccf000) */
#define MT_OFFSET_POPUP_PREV  0x00861b4fu /* PAS_MenuListTab::setPopupPrev */
#define MT_OFFSET_POPUP_NEXT  0x00861b79u /* PAS_MenuListTab::setPopupNext */
#define MT_OFFSET_REFRESH     0x008629f9u /* PAS_MenuListTab::refresh */
#define MT_OFFSET_SYNC_CURSOR 0x002f4b5bu /* ViewSettingMenu::syncCursorCache */
#define MT_OFFSET_UPDATE_PAGE 0x002ffd75u /* ViewSettingMenu::updatePageItems(page, tab) */
#define MT_OFFSET_VTV_SETTING_MENU 0x00baabb0u /* ViewSettingMenu primary vtable addr pt (viewUnified2.so) */
#define MT_OFFSET_VTV_SINGLE_PB    0x00ba68a8u /* ViewSinglePb primary vtable addr pt (viewUnified2.so) */
#define MT_OFFSET_VTV_ZOOM_PB      0x00c18cf0u /* ViewZoomPb primary vtable addr pt (viewUnified2.so) */
#define MT_OFFSET_VTV_CAUTION      0x00ba4000u /* ViewCaution primary vtable addr pt (viewUnified2.so) */
#define MT_OFFSET_VTV_STLREC       0x00ba7f38u /* ViewStlrec primary vtable addr pt (viewUnified2.so) */
#define MT_OFFSET_VTV_MOVIE_REC    0x00ba1110u /* ViewMovieRecPatch primary vtable addr pt (viewUnified2.so) */
#define MT_OFFSET_VTV_MOVIE_EXP    0x00b9f4e8u /* ViewMovieExpMode primary vtable addr pt (viewUnified2.so) */
#define MT_OFFSET_VTV_PANORAMA_STL 0x00ba2d48u /* ViewPanoramaStl primary vtable addr pt (viewUnified2.so) */
#define MT_OFFSET_VTV_SMILE_SHUT   0x00ba5850u /* ViewSmileShutter primary vtable addr pt (viewUnified2.so) */
#define MT_OFFSET_VTV_SPECIAL_MODE 0x00ba6c00u /* ViewSpecialMode primary vtable addr pt (viewUnified2.so) */
#define MT_OFFSET_VTV_IR_SHOOTING  0x00c1a120u /* ViewIRShooting primary vtable addr pt (viewUnified2.so) */
#define MT_OFFSET_ACTION_DISPATCH  0x0030412bu /* ViewSettingMenu::ProductAction(this, action_id) */
#define MT_OFFSET_MENU_EXISTENCE   0x00590bb5u /* CmnForUseMultipleViewStatus::getMenuExistenceStatus */
#define MT_OFFSET_PB_EXISTENCE     0x00591371u /* CmnForUseMultipleViewStatus::getPbExistenceStatus */
#define MT_OFFSET_FN_EXISTENCE     0x0059140du /* CmnForUseMultipleViewStatus::getFnMenuExistenceStatus */

/* viewUnified4.so relative offsets */
#define MT_OFFSET_VTV_VIEW_FN      0x00317bd8u /* ViewFnMenu primary vtable offset */
#define MT_OFFSET_VTV_VIEW_FN_SEC  0x00317d84u /* ViewFnMenu secondary vtable offset */
#define MT_OFFSET_FN_SET_CURSOR    0x00227bccu /* ViewFnMenu::setCursorFocus (Thumb +1) */
#define MT_OFFSET_FN_NOTIFY        0x0022a0ceu /* ViewFnMenu::notifyLayout (Thumb +1) */
#define MT_OFFSET_FN_UPDATE_TILE   0x0022c438u /* ViewFnMenu::updateTileVisual (Thumb +1) */
#define MT_OFFSET_FN_ACTION        0x0023249eu /* ViewFnMenu::ProductAction (Thumb +1) */
#define MT_OFFSET_FN_SHOW_CURSOR   0x002284b4u /* ViewFnMenu::showCursor (Thumb +1) */
#define MT_OFFSET_FN_UPDATE_SEL    0x00227af4u /* ViewFnMenu::updateSelection (Thumb +1) */

/* Key event codes (category 0x1501: 4=Center/Enter, 5=Up, 6=Down, 7=Left, 8=Right, F=Fn) */
#define MT_EVT_KEY_ENTER           0x15010042u /* Physical Center button (ENTER/DECIDE) */
#define MT_EVT_KEY_UP              0x15010052u /* Physical Up button */
#define MT_EVT_KEY_DOWN            0x15010062u /* Physical Down button */
#define MT_EVT_KEY_LEFT            0x15010072u /* Physical Left button */
#define MT_EVT_KEY_RIGHT           0x15010082u /* Physical Right button */
#define MT_EVT_KEY_FN              0x150100f2u /* Physical Fn key */

/* CautionConfig.so relative offsets */
#define MT_OFFSET_VTV_NODE    0x00fab968u /* CmnViewSettingNode vtable addr pt */
#define MT_OFFSET_SEL_INDEX   0x00b8e127u /* CmnViewSettingNode::getIndexSelectedItem */
#define MT_OFFSET_IDX_CHILD   0x00b8e0cbu /* CmnViewSettingNode::getSubItemByIndex */
#define MT_OFFSET_SET_INDEX   0x00b8e5ebu /* CmnViewSettingNode::setItemSelectedByIndex */

#define MT_EVENT_CAP 16u

#define MT_ACT_NONE 0u
#define MT_ACT_TAB 1u
#define MT_ACT_PAGE 2u
#define MT_ACT_ROW_SELECT 3u
#define MT_ACT_ROW_ENTER 4u
#define MT_ACT_SWIPE_PAGE 5u
#define MT_ACT_POPUP_SELECT 6u
#define MT_ACT_POPUP_SCROLL 7u
#define MT_ACT_POPUP_CANCEL 8u
#define MT_ACT_FN_SELECT    10u
#define MT_ACT_FN_ENTER     11u
#define MT_ACT_FN_CANCEL    12u

#ifndef MT_MAX_TABS
#define MT_MAX_TABS 6u
#endif
#define MT_MAX_PAGES 15u
#define MT_MAX_ROWS 6u

struct mt_point {
    float x;
    float y;
};

struct mt_full_event {
    uint32_t seq;
    uint32_t tid;
    uint32_t action;
    uint32_t target;
    int32_t x;
    int32_t y;
    uint32_t tab;
    uint32_t page;
    uint32_t row;
};

struct mt_full_state {
    uint32_t magic;
    uint32_t version;
    uint32_t enabled;
    uint32_t count;
    uint32_t inflight;
    uint32_t capacity;
    uint32_t last_action;
    uint32_t last_target;
    int32_t last_x;
    int32_t last_y;
    uint32_t last_err;
    int32_t press_x;
    int32_t press_y;
    uint32_t press_valid;
    uint32_t lib_base;
    uint32_t view_base;
    uint32_t caution_base;
    uint32_t press_view;
    uint32_t view4_base;
    uint32_t reserved_menu; /* Preserve state layout. Never retain a widget address. */
    uint32_t press_mouse, press_fn;
    uint32_t zoom_bridge, zoom_w_down, zoom_t_down, spinal_zoom_dir;
    uint32_t zoom_stale5, zoom_ui_seq, spinal_zoom_seq;
    uint8_t pinch_active, pinch_id[2], pinch_last_view;
    int16_t pinch_x[2], pinch_y[2];
    uint16_t pinch_anchor_d, pinch_base_ratio;
    uint16_t pinch_target_ratio, pinch_last_sent;
    uint16_t pb_cur_ratio, pb_max_ratio;
    uint16_t pinch_widest_d, pinch_last_span;
    uint8_t pinch_pending, pinch_opening;
    uint16_t pinch_last_dist;
    uint32_t pinch_send_ms, pinch_f_ms[2];
#ifdef ZVC_FLIGHT_DIAG
    uint32_t diag_spinal_sig;
    uint32_t diag_mfm_cnt;
#endif
    struct mt_full_event events[MT_EVENT_CAP];
};

_Static_assert(sizeof(struct mt_full_state) <= 768, "touch host state budget");
#include "menu_touch.h"
extern void *zvt_bound_state(void);
extern uint32_t zvt_stock_press(void *, void *);
extern uint32_t zvt_stock_release(void *, void *);
extern void *zvt_stock_create_event(void *, uint32_t, uint8_t);
extern void zvt_stock_spinal_zoom(int, void *);
extern uint32_t zvt_stock_mfm_handle(void *);

static inline uint32_t mt_original_release(void *a, void *b) { return zvt_stock_release(a, b); }
static inline uint32_t mt_original_press(void *a, void *b) { return zvt_stock_press(a, b); }
static inline volatile struct mt_full_state *mt_get_state_ptr(void) {
    return (volatile struct mt_full_state *)zvt_bound_state();
}

static inline volatile struct mt_full_state *get_state(void) {
    return mt_get_state_ptr();
}

static inline uint32_t rd32(uint32_t addr, unsigned off) {
    return *(const volatile uint32_t *)(addr + off);
}

static inline unsigned rd8(uint32_t addr, unsigned off) {
    return *(const volatile uint8_t *)(addr + off);
}

static inline void wr32(uint32_t addr, unsigned off, uint32_t val) {
    *(volatile uint32_t *)(addr + off) = val;
}

static inline void wr8(uint32_t addr, unsigned off, uint8_t val) {
    *(volatile uint8_t *)(addr + off) = val;
}

static uint32_t get_tid(void) {
    register uint32_t r0 __asm__("r0") = 0;
    register uint32_t r7 __asm__("r7") = 224;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r7) : "memory", "cc");
    return r0;
}

static inline int iabs(int v) {
    return v < 0 ? -v : v;
}

static inline int is_valid_ptr(uint32_t p) {
    return p >= 0x00010000u && p < 0xc0000000u && (p & 3u) == 0u;
}

#ifdef ZVC_FLIGHT_DIAG
static inline long mt_sc3(long n, long a, long b, long c);

static void mt_hex8(char *out, uint32_t v) {
    for (int i = 7; i >= 0; --i) {
        unsigned d = v & 0xfu;
        out[i] = (char)(d < 10u ? ('0' + d) : ('a' + d - 10u));
        v >>= 4;
    }
}
#endif

static void record_event_detail(volatile struct mt_full_state *s, uint32_t action, uint32_t target,
                         int32_t x, int32_t y, uint32_t tab, uint32_t page, uint32_t row,
                         const uint32_t *detail) {
    uint32_t idx = __sync_fetch_and_add(&s->count, 1u);
    s->last_action = action;
    s->last_target = target;
    s->last_x = x;
    s->last_y = y;
    if (idx < MT_EVENT_CAP) {
        volatile struct mt_full_event *e = &s->events[idx];
        e->tid = get_tid();
        e->action = action;
        e->target = target;
        e->x = x;
        e->y = y;
        e->tab = tab;
        e->page = page;
        e->row = row;
        __sync_synchronize();
        e->seq = idx + 1u;
    }
#ifdef ZVC_FLIGHT_DIAG
    uint32_t ts[2] = {0};
    mt_sc3(263, 1, (long)ts, 0); /* Same monotonic timestamp as flight.log. */
    long fd = mt_sc3(5, (long)"/setting/zvc/touch_diag.log", 1 | 0x40 | 0x400, 0600);
    if (fd >= 0) {
        if (mt_sc3(19, fd, 0, 2) >= 65536)
            mt_sc3(93, fd, 0, 0);
        char line[18 + 9 * 9];
        mt_hex8(line, ts[0]);
        line[8] = '.';
        mt_hex8(line + 9, ts[1] >> 12);
        unsigned n = 17;
        const uint32_t fields[] = {action, target, (uint32_t)x, (uint32_t)y,
                                   (tab << 16) | (page & 0xffffu), row};
        for (unsigned i = 0; i < (detail ? 9u : 6u); ++i) {
            line[n++] = ' ';
            mt_hex8(line + n, i < 6 ? fields[i] : detail[i - 6]);
            n += 8;
        }
        line[n++] = '\n';
        mt_sc3(4, fd, (long)line, n);
        mt_sc3(6, fd, 0, 0);
    }
#endif
}

static void record_event(volatile struct mt_full_state *s, uint32_t action, uint32_t target,
                         int32_t x, int32_t y, uint32_t tab, uint32_t page, uint32_t row) {
    record_event_detail(s, action, target, x, y, tab, page, row, 0);
}

static void sync_refresh(volatile struct mt_full_state *s, uint32_t menu) {
    void (*refresh)(uint32_t, uint32_t) = (void *)(s->view_base + MT_OFFSET_REFRESH);
    refresh(menu, 0u);
}

static void sync_page_and_refresh(volatile struct mt_full_state *s, uint32_t owner,
                                  uint32_t menu, uint32_t root, uint32_t tab, uint32_t page) {
    /* Refresh live setting values and caution grey-out states for stock tabs
     * (1..6) via Sony's native page-item updater, then sync ViewSettingMenu's
     * cached tab/page/row indices before redrawing PAS_MenuListTab. */
    if (rd32(owner, 0x1b8u) == root) {
        if (tab >= 1u && tab <= 6u && page >= 1u) {
            void (*update_page)(uint32_t, uint32_t, uint32_t) =
                (void *)(s->view_base + MT_OFFSET_UPDATE_PAGE);
            update_page(owner, page, tab);
        }
        void (*sync_cursor)(uint32_t) = (void *)(s->view_base + MT_OFFSET_SYNC_CURSOR);
        sync_cursor(owner);
    }
    void (*refresh)(uint32_t, uint32_t) = (void *)(s->view_base + MT_OFFSET_REFRESH);
    refresh(menu, 1u);
}

static void push_async_event(volatile struct mt_full_state *s, uint32_t event_id, uint8_t ev_type) {
    if (!event_id) {
        return;
    }
    void *(*create_evt)(uint32_t, uint8_t) = (void *)(s->lib_base + MT_OFFSET_CREATE_EVT);
    void (*push_evt)(void *) = (void *)(s->lib_base + MT_OFFSET_PUSH_EVT);
    void *ev = create_evt(event_id, ev_type);
    if (!ev) {
        return;
    }
    push_evt(ev);
}

static void push_key_click(volatile struct mt_full_state *s, uint32_t key);

static uint32_t get_view_mgr(volatile struct mt_full_state *s) {
    static const uint32_t ptr_offs[2] = { MT_OFFSET_VIEW_MGR_PTR, MT_OFFSET_VIEW_MGR_PTR_ALT };
    static const uint32_t got_offs[2] = { MT_OFFSET_VIEW_MGR_GOT, MT_OFFSET_VIEW_MGR_GOT_ALT };
    /* Check the relocated pViewManager slot before following a pointer.
     * The other firmware's BSS offset can contain unrelated live data. */
    for (int i = 0; i < 2; i++) {
        uint32_t slot = rd32(s->lib_base + got_offs[i], 0u);
        if (slot == s->lib_base + ptr_offs[i])
            return rd32(slot, 0u);
    }
    return 0u;
}

/* Both builds: libObj+0x8a393c scans occupied slots in descending order.
 * ViewBase::transformByTriggerTable (+0x50) and its FuncEvent counterpart
 * (+0x5c) both return the continue sentinel without a table (View+0x20).
 * Do not call foreign handlers to probe them, or look through overrides. */
static int passive_view(volatile struct mt_full_state *s, uint32_t view, uint32_t vt) {
    return !rd32(view, 0x20u) &&
           rd32(vt, 0x50u) == s->lib_base + 0x139121u &&
           rd32(vt, 0x5cu) == s->lib_base + 0x1390e9u;
}

static uint32_t foreground_view(volatile struct mt_full_state *s) {
    uint32_t vm = get_view_mgr(s);
    if (!is_valid_ptr(vm)) return 0u;
    uint32_t count = rd32(vm, 0u);
    uint32_t entries = rd32(vm, 0x20u);
    if (count > 128u || !is_valid_ptr(entries)) return 0u;
    while (count) {
        uint32_t top = rd32(entries + (--count) * 16u, 4u);
        if (!top) continue;
        if (!is_valid_ptr(top)) return 0u;
        uint32_t vt = rd32(top, 0u);
        if (!is_valid_ptr(vt)) return 0u;
        if (vt == s->view_base + MT_OFFSET_VTV_SETTING_MENU ||
            vt == s->view_base + MT_OFFSET_VTV_SINGLE_PB ||
            vt == s->view_base + MT_OFFSET_VTV_ZOOM_PB)
            return top;
        if (!rd32(top, 4u) || passive_view(s, top, vt)) continue;
        return 0u; /* An active child or unknown input owner blocks our gesture. */
    }
    return 0u;
}

static int is_menu_active(volatile struct mt_full_state *s, uint32_t top) {
    return top && rd32(top, 0u) == s->view_base + MT_OFFSET_VTV_SETTING_MENU &&
           rd32(top, 4u) != 0u;
}

static void handle_popup_touch(volatile struct mt_full_state *s, uint32_t menu,
                               int16_t x, int16_t y, int dx, int dy, int has_press) {
    uint32_t lib = s->lib_base;
    uint32_t view = s->view_base;

    uint32_t popup = menu + 0xfb20u;
    uint32_t pnode = rd32(popup, 0x6490u);
    if (!is_valid_ptr(pnode)) {
        s->last_err = 201u; /* popup node null */
        return;
    }
    uint32_t pvtv = rd32(pnode, 0u);
    /* Allow both CautionConfig.so vtables and our custom Tab 7 MenuNode vtable. */
    if (!is_valid_ptr(pvtv)) {
        s->last_err = 202u; /* popup node vtable invalid */
        s->last_target = pvtv;
        return;
    }

    int (*is_hit)(uint32_t, const struct mt_point *) = (void *)(lib + MT_OFFSET_IS_HIT);
    void (*popup_up)(uint32_t) = (void *)(view + MT_OFFSET_POPUP_PREV);
    void (*popup_down)(uint32_t) = (void *)(view + MT_OFFSET_POPUP_NEXT);

    unsigned total = rd32(pnode, 8u);
    unsigned vis_cnt = rd8(popup, 0x6480u);
    if (total < 1u || total > 128u || vis_cnt < 1u || vis_cnt > MT_MAX_ROWS) {
        s->last_err = 203u; /* popup counts out of range */
        s->last_target = (total << 16) | vis_cnt;
        return;
    }

    if (has_press && iabs(dy) >= 36 && iabs(dy) > iabs(dx)) {
        uint32_t dir = dy < 0 ? 1u : 0u;
        if (dir) {
            popup_down(menu);
        } else {
            popup_up(menu);
        }
        record_event(s, MT_ACT_POPUP_SCROLL, dir, x, y, 0u, 0u, rd8(popup, 0x648du));
        return;
    }

    unsigned top = rd8(popup, 0x648cu);
    struct mt_point pt = {(float)x, (float)y};

    for (unsigned r = 0; r < vis_cnt; r++) {
        unsigned opt = top + r + 1u;
        if (opt > total) {
            break;
        }
        if (is_hit(popup + 0x1070u + r * 0x398u, &pt) ||
            is_hit(popup + 0x36a8u + r * 0x220u, &pt)) {
            /* Confirm through the view, which owns both the popup and key mode. */
            unsigned cur = top + rd8(popup, 0x648du);
            unsigned target = top + r;
            if (cur >= total || cur - top >= vis_cnt) return;
#ifdef ZVC_FLIGHT_DIAG
            /* Snapshot before queuing keys. Columns after opt,x,y,top,row:
             * absolute highlight, native confirmation index, node selection. */
            const uint32_t detail[] = {cur, rd32(menu, 0x1fcu), rd32(pnode, 0x18u)};
#else
            const uint32_t *detail = 0;
#endif
            while (cur < target) { push_key_click(s, MT_EVT_KEY_DOWN); cur++; }
            while (cur > target) { push_key_click(s, MT_EVT_KEY_UP); cur--; }
            push_key_click(s, MT_EVT_KEY_ENTER);
            record_event_detail(s, MT_ACT_POPUP_SELECT, opt, x, y, 0u, top, r + 1u, detail);
            return;
        }
    }

    if ((!is_hit(popup + 0x64cu, &pt) || x < 80 || x > 560 || y < 32 || y > 456) &&
        !is_hit(popup + 0x60d8u, &pt) && !is_hit(popup + 0x5c04u, &pt) &&
        !is_hit(popup + 0x2780u, &pt)) {
        /* Action 6 is the firmware's MENU/LEFT in popup mode. Closing the
         * widget alone strands ViewSettingMenu in mode 2. */
        uint32_t sm = foreground_view(s);
        if (!is_menu_active(s, sm) || rd32(sm, 0x164u) != 2u || rd32(sm, 0x1b8u) != rd32(menu, 0x186acu))
            return;
        void (*action)(uint32_t, int) = (void *)(view + MT_OFFSET_ACTION_DISPATCH);
        record_event(s, MT_ACT_POPUP_CANCEL, 0u, x, y, 0u, 0u, rd8(popup, 0x648du));
        action(sm, 6);
        return;
    }

    s->last_err = 204u; /* popup touch missed hit targets */
    s->last_target = ((uint32_t)(uint16_t)x << 16) | (uint16_t)y;
}

static void handle_menu_touch(volatile struct mt_full_state *s, uint32_t mouse) {
    uint32_t lib = s->lib_base;
    uint32_t view = s->view_base;
    uint32_t caution = s->caution_base;

    int16_t x = 0, y = 0;
    void (*get_pos)(uint32_t, unsigned, int16_t *, int16_t *) = (void *)(lib + MT_OFFSET_GET_POS);
    get_pos(lib + MT_SYSTEM_ADDR, mouse, &x, &y);

    int has_press = (s->press_valid != 0u);
    int dx = (int)x - s->press_x;
    int dy = (int)y - s->press_y;
    s->press_valid = 0u;

    if (x == 32767 || y == 32767) {
        s->last_err = 99u; /* invalid coordinate */
        return;
    }

    s->last_x = x;
    s->last_y = y;
    s->last_action = 100u; /* reached handle_menu_touch */

    uint32_t expected_vtv = view + MT_OFFSET_VTV_PAS_TAB;
    uint32_t err = ~0u;
    uint32_t (*lookup)(uint32_t, uint32_t, uint32_t, uint32_t *) = (void *)(lib + MT_OFFSET_LOOKUP);
    uint32_t menu = lookup(0xaadca2c7u, 0xdfdc8dddu, 0xa056f604u, &err);
    /* The host's last menu may already be unmapped after physical-key
     * navigation. A failed global lookup never authorizes list actions.
     * Only a popup can use the current owner's typed widget lookup, as
     * in sd_update.c:menu_widget(). Never dereference the cached address. */
    uint32_t owner = s->press_view;
    uint32_t mode = rd32(owner, 0x164u);
    if (err || !menu) {
        menu = 0u;
        if (mode == 2u) {
            uint32_t (*get_widget)(uint32_t, uint32_t) = (void *)(view + 0x186db0u);
            uint32_t (*check_tab)(uint32_t) = (void *)(view + 0x18da6cu);
            uint32_t widget = get_widget(owner, 0xa056f604u);
            if (is_valid_ptr(widget)) menu = check_tab(widget);
        }
    }
    if (!is_valid_ptr(menu)) {
        s->last_err = 101u;
        s->last_target = err;
        return;
    }
    s->last_target = menu;
    uint32_t menu_vtv = rd32(menu, 0u);
    if (menu_vtv != expected_vtv) {
        s->last_err = 103u; /* menu vtable mismatch */
        s->last_target = menu_vtv;
        return;
    }
    if (rd32(menu, 0x1cu) != menu) {
        s->last_err = 104u; /* self pointer mismatch */
        s->last_target = rd32(menu, 0x1cu);
        return;
    }

    uint32_t root = rd32(menu, 0x186acu);
    if (!is_valid_ptr(root) || root != rd32(owner, 0x1b8u)) {
        s->last_err = 108u;
        return;
    }
    int (*inherited_mode)(uint32_t) = (void *)(lib + MT_OFFSET_INHERITED);
    uint8_t m21 = rd8(menu, 0x21u);
    int inh = inherited_mode(menu);
    if (m21 != 2u) {
        s->last_err = 105u; /* mode byte != 2 */
        s->last_target = (uint32_t)m21;
        return;
    }
    if (inh > 2) {
        s->last_err = 106u; /* inherited_mode > 2 */
        s->last_target = (uint32_t)inh;
        return;
    }

    uint32_t m_state = rd32(menu, 0x1e0u);
    uint8_t popup_open_byte = rd8(menu + 0xfb20u, 0x648eu);
    if (mode == 2u && (m_state == 3u || popup_open_byte != 0u)) {
        s->last_action = 110u; /* in popup */
        if (s->enabled >= 2u) {
            handle_popup_touch(s, menu, x, y, dx, dy, has_press);
        }
        return;
    }

    if (mode != 1u || m_state != 2u || popup_open_byte) {
        s->last_err = 107u; /* main_state != 2 */
        s->last_target = m_state;
        return;
    }

    if (s->enabled < 2u) {
        record_event(s, MT_ACT_NONE, 0u, x, y, menu, 0u, 0u);
        return;
    }

    uint32_t root_vtv = rd32(root, 0u);
    uint32_t expected_node = caution + MT_OFFSET_VTV_NODE;
    if (root_vtv != expected_node) {
        s->last_err = 109u; /* root node vtable mismatch */
        s->last_target = root_vtv;
        return;
    }

    int (*selected_index)(uint32_t, unsigned *) = (void *)(caution + MT_OFFSET_SEL_INDEX);
    int (*indexed_child)(uint32_t, unsigned, uint32_t *) = (void *)(caution + MT_OFFSET_IDX_CHILD);
    int (*set_selected_index)(uint32_t, unsigned) = (void *)(caution + MT_OFFSET_SET_INDEX);
    int (*is_hit)(uint32_t, const struct mt_point *) = (void *)(lib + MT_OFFSET_IS_HIT);

    unsigned tabs = rd32(root, 8u), tab_sel = 0;
    if (tabs < 1u || tabs > MT_MAX_TABS) {
        s->last_err = 112u; /* tabs count out of range */
        s->last_target = tabs;
        return;
    }
    if (selected_index(root, &tab_sel) != 1 || tab_sel < 1u || tab_sel > tabs) {
        s->last_err = 113u; /* tab_sel out of range */
        s->last_target = tab_sel;
        return;
    }

    s->last_action = 120u; /* reached hit tests */

    struct mt_point pt = {(float)x, (float)y};
    int is_swipe = has_press && iabs(dx) >= 48 && iabs(dx) > 2 * iabs(dy);

    if (is_swipe) {
        wr8(menu, 0x1d8u, 0);
        push_key_click(s, dx < 0 ? MT_EVT_KEY_LEFT : MT_EVT_KEY_RIGHT);
        record_event(s, MT_ACT_SWIPE_PAGE, dx < 0 ? 1u : 2u, x, y, tab_sel, 0u, 0u);
        return;
    }


    if (!is_swipe) {
        for (unsigned i = 0; i < tabs; i++) {
            if (is_hit(menu + 0x0b9cu + i * 0x220u, &pt)) {
                if (i + 1u != tab_sel) {
                    if (set_selected_index(root, i + 1u) == 1) {
                        unsigned dest_page = 1u;
                        uint32_t dest_tab = 0u;
                        if (indexed_child(root, i + 1u, &dest_tab) == 1 && dest_tab) {
                            unsigned dest_pages = rd32(dest_tab, 8u);
                            unsigned saved = 0u;
                            if (selected_index(dest_tab, &saved) == 1 && saved >= 1u &&
                                (!dest_pages || saved <= dest_pages))
                                dest_page = saved;
                        }
                        sync_page_and_refresh(s, owner, menu, root, i + 1u, dest_page);
                    } else {
                        s->last_err = 1u;
                    }
                }
                record_event(s, MT_ACT_TAB, i + 1u, x, y, tab_sel, 0u, 0u);
                return;
            }
        }
    }

    unsigned pages, page_sel, rows, row_sel = 0;
    uint32_t tab_node, page_node;
    for (unsigned attempt = 0; ; ++attempt) {
        tab_node = page_node = page_sel = 0;
        if (indexed_child(root, tab_sel, &tab_node) != 1 || !tab_node ||
            (tab_sel != 7u && rd32(tab_node, 0u) != expected_node)) {
            s->last_err = 115u;
            return;
        }
        pages = rd32(tab_node, 8u);
        if (pages < 1u || pages > MT_MAX_PAGES ||
            selected_index(tab_node, &page_sel) != 1 || page_sel < 1u || page_sel > pages) {
            s->last_err = 116u;
        } else {
            if (indexed_child(tab_node, page_sel, &page_node) != 1 || !page_node ||
                (tab_sel != 7u && rd32(page_node, 0u) != expected_node)) {
                s->last_err = 116u;
                return;
            }
            rows = rd32(page_node, 8u);
            if (tab_sel != 7u || pages != 1u || (rows && rows == rd32(menu, 0x1ecu)))
                break;
            s->last_err = 199u;
        }

        /* The virtual header can outlive the redraw that displayed it.
         * Reconcile once via the owner, never force a row hit or replay OK. */
        if (attempt || tab_sel != 7u || pages != 1u || rd32(tab_node, 0u) == expected_node)
            return;
        sync_refresh(s, menu);
        if (rd32(menu, 0x186acu) != root || rd32(menu, 0x1e0u) != 2u ||
            rd8(menu + 0xfb20u, 0x648eu) || selected_index(root, &tab_sel) != 1 || tab_sel != 7u)
            return;
        s->last_err = 0;
    }
    if (rows > MT_MAX_ROWS) {
        rows = MT_MAX_ROWS;
    }
    if (selected_index(page_node, &row_sel) != 1 || row_sel < 1u || row_sel > rows) {
        row_sel = 0u; /* no row currently highlighted/selected */
    }
    if (row_sel > 0u && rd32(menu, 0x1f8u) != row_sel - 1u) {
        *(volatile uint32_t *)(menu + 0x1f8u) = row_sel - 1u;
    }

    /* The custom header advertises virtual top-level pages on a single row owner.
     * Navigate through the same key path so the destination rows are built. */
    unsigned vpages = rd32(menu, 0x1e8u);
    if (tab_sel == 7u && pages == 1u && vpages >= 2u && vpages <= MT_MAX_PAGES) {
        unsigned current = rd32(menu, 0x1f4u);
        for (unsigned p = 1; p <= vpages; ++p) {
            if (!is_hit(menu + 0x166b4u + (p - 1) * 0x220u, &pt))
                continue;
            if (p != current && current >= 1 && current <= vpages) {
                wr8(menu, 0x1d8u, 0);
                uint32_t key = p > current ? MT_EVT_KEY_RIGHT : MT_EVT_KEY_LEFT;
                unsigned steps = p > current ? p - current : current - p;
                while (steps--)
                    push_key_click(s, key);
            }
            record_event(s, MT_ACT_PAGE, p, x, y, tab_sel, current, row_sel);
            return;
        }
        pages = 0; /* All virtual dots have already been tested. */
    }
    for (unsigned p = 0; p < pages; p++) {
        if (is_hit(menu + 0x166b4u + p * 0x220u, &pt)) {
            if (p + 1u != page_sel) {
                if (set_selected_index(tab_node, p + 1u) == 1) {
                    sync_page_and_refresh(s, owner, menu, root, tab_sel, p + 1u);
                } else {
                    s->last_err = 2u;
                }
            }
            record_event(s, MT_ACT_PAGE, p + 1u, x, y, tab_sel, page_sel, row_sel);
            return;
        }
    }

    for (unsigned r = 0; r < rows; r++) {
        if (is_hit(menu + 0x9350u + r * 0x1118u, &pt)) {
            if (r + 1u != row_sel) {
                int sel_ok = (set_selected_index(page_node, r + 1u) == 1);
                if (!sel_ok && tab_sel == 7u) {
                    *(volatile uint32_t *)(page_node + 0x18u) = r + 1u;
                    sel_ok = 1;
                }
                if (sel_ok) {
                    *(volatile uint32_t *)(menu + 0x1f8u) = r;
                    *(volatile uint8_t *)(menu + 0x1d8u) = 0;
                    sync_refresh(s, menu);
                } else {
                    s->last_err = 3u;
                }
                record_event(s, MT_ACT_ROW_SELECT, r + 1u, x, y, tab_sel, page_sel, row_sel);
            } else {
                /* Leave +0x1fc (the option index) to the native menu.
                 * Let the same OK gate as the physical key open the row. */
                wr8(menu, 0x1d8u, 0);
                push_key_click(s, MT_EVT_KEY_ENTER);
                record_event(s, MT_ACT_ROW_ENTER, r + 1u, x, y, tab_sel, page_sel, row_sel);
            }
            return;
        }
    }

    s->last_err = 199u; /* no widget hit at coordinates */
}

static void push_key_click(volatile struct mt_full_state *s, uint32_t key) {
    push_async_event(s, key, 4u); /* Key down */
    push_async_event(s, key, 2u); /* Key up */
}

static inline long mt_sc3(long n, long a, long b, long c) {
    register long r0 asm("r0") = a;
    register long r1 asm("r1") = b;
    register long r2 asm("r2") = c;
    register long r7 asm("r7") = n;
    asm volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
    return r0;
}

static uint32_t scan_v4_maps(void) {
    long fd = mt_sc3(5, (long)"/proc/self/maps", 0, 0);
    if (fd < 0)
        return 0u;
    char buf[512];
    uint32_t line_addr = 0u, found = 0u;
    int in_addr = 1, match = 0;
    static const char needle[] = "viewUnified4.so";
    for (;;) {
        long n = mt_sc3(3, fd, (long)buf, (long)sizeof(buf));
        if (n <= 0)
            break;
        for (long i = 0; i < n; ++i) {
            char c = buf[i];
            if (c == '\n') {
                if (match == 15) {
                    found = line_addr;
                    goto done;
                }
                line_addr = 0u;
                in_addr = 1;
                match = 0;
                continue;
            }
            if (in_addr) {
                if (c >= '0' && c <= '9')
                    line_addr = (line_addr << 4) | (uint32_t)(c - '0');
                else if (c >= 'a' && c <= 'f')
                    line_addr = (line_addr << 4) | (uint32_t)(c - 'a' + 10);
                else if (c >= 'A' && c <= 'F')
                    line_addr = (line_addr << 4) | (uint32_t)(c - 'A' + 10);
                else
                    in_addr = 0;
            } else if (match < 15) {
                if (c == needle[match])
                    ++match;
                else
                    match = (c == needle[0]) ? 1 : 0;
            }
        }
    }
done:
    mt_sc3(6, fd, 0, 0);
    return found;
}

static inline uint32_t get_v4_base(volatile struct mt_full_state *s) {
    if (!s->view4_base) {
        uint32_t found = scan_v4_maps();
        if (found)
            s->view4_base = found;
    }
    return s->view4_base;
}

static uint32_t find_fn_menu_view(volatile struct mt_full_state *s) {
    uint32_t v4_base = get_v4_base(s);
    uint32_t vtv = v4_base + MT_OFFSET_VTV_VIEW_FN;
    uint32_t sec_vtv = v4_base + MT_OFFSET_VTV_VIEW_FN_SEC;

    /* Resolve against the current view list on every tap. A detached
     * instance can retain its class signature after the menu closed. */
    if (!v4_base)
        return 0u;
    uint32_t vm = get_view_mgr(s);
    if (is_valid_ptr(vm)) {
        int cnt = (int)rd32(vm, 0u);
        if (cnt > 0 && cnt <= 128) {
            uint32_t views_arr = rd32(vm, 4u);
            if (is_valid_ptr(views_arr)) {
                for (int i = 0; i < cnt; i++) {
                    uint32_t vwrap = rd32(views_arr, (uint32_t)i * 4u);
                    if (is_valid_ptr(vwrap)) {
                        if (rd32(vwrap, 0u) == vtv && rd32(vwrap, 0x28u) == sec_vtv) {
                            return vwrap;
                        }
                        uint32_t inner = rd32(vwrap, 0x18u);
                        if (is_valid_ptr(inner) && rd32(inner, 0u) == vtv && rd32(inner, 0x28u) == sec_vtv) {
                            return inner;
                        }
                    }
                }
            }
            uint32_t entries = rd32(vm, 0x20u);
            if (is_valid_ptr(entries)) {
                for (int i = 0; i < cnt; i++) {
                    uint32_t ent = entries + (uint32_t)i * 16u;
                    uint32_t vwrap = rd32(ent, 4u);
                    if (is_valid_ptr(vwrap)) {
                        if (rd32(vwrap, 0u) == vtv && rd32(vwrap, 0x28u) == sec_vtv) {
                            return vwrap;
                        }
                        uint32_t inner = rd32(vwrap, 0x18u);
                        if (is_valid_ptr(inner) && rd32(inner, 0u) == vtv && rd32(inner, 0x28u) == sec_vtv) {
                            return inner;
                        }
                    }
                }
            }
        }
    }

    return 0u;
}

static inline void step_fn_action(uint32_t view_fn, int action, void (*fn_action)(uint32_t, int)) {
    /* Ensure focus mode is active and clear inhibit/busy flags on every step */
    wr8(view_fn, 0x221u, 1u);
    wr8(view_fn, 0x3b4u, 0u);
    wr8(view_fn, 0x230u, 0u);
    wr8(view_fn, 0x231u, 0u);
    fn_action(view_fn, action);
}

static void handle_fn_touch(volatile struct mt_full_state *s, uint32_t mouse) {
    uint32_t lib = s->lib_base;
    int16_t x = 0, y = 0;
    void (*get_pos)(uint32_t, unsigned, int16_t *, int16_t *) = (void *)(lib + MT_OFFSET_GET_POS);
    get_pos(lib + MT_SYSTEM_ADDR, mouse, &x, &y);

    if (x == 32767 || y == 32767) {
        s->last_err = 99u;
        s->press_valid = 0u;
        return;
    }

    /* Resolve the released tile, never snap across row/column boundaries.
     * A tap that started inside the grid cannot dismiss it by drifting up. */
    if (y < 260 && s->press_y >= 260) {
        if (s->press_y - y > 25) {
            s->press_valid = 0;
            return;  /* A drag out of the grid is neither a tile tap nor dismiss. */
        }
        y = 260;
    }
    s->press_valid = 0u;

    s->last_x = x;
    s->last_y = y;

    /* 1. Tap outside Fn menu grid (upper screen area: y < 260) -> CANCEL / DISMISS Fn menu or submenu */
    if (y < 260) {
        push_key_click(s, MT_EVT_KEY_FN);
        record_event(s, MT_ACT_FN_CANCEL, 0u, x, y, 0u, 0u, 0u);
        s->last_action = MT_ACT_FN_CANCEL;
        s->last_err = 0u;
        return;
    }

    /* 2. Locate ViewFnMenu instance */
    uint32_t view_fn = find_fn_menu_view(s);
    if (!view_fn) {
        s->last_err = 301u; /* ViewFnMenu not found */
        return;
    }

    /* 3. Compute target tile index (2 rows of 6 tiles)
     * Calibrated 6-column widths to ensure full LCD edge coverage:
     * Col 0: < 110 (extreme left edge down to 0)
     * Col 1: < 215
     * Col 2: < 320
     * Col 3: < 425
     * Col 4: < 530
     * Col 5: >= 530 (extreme right edge up to 640+)
     */
    int col;
    if (x < 110) {
        col = 0;
    } else if (x < 215) {
        col = 1;
    } else if (x < 320) {
        col = 2;
    } else if (x < 425) {
        col = 3;
    } else if (x < 530) {
        col = 4;
    } else {
        col = 5;
    }

    int row = (y >= 370) ? 1 : 0;
    uint32_t target_idx = (uint32_t)(row * 6 + col);
    if (target_idx > 11u) target_idx = 11u;

    uint32_t cur_idx = rd32(view_fn, 0x17cu);
    if (cur_idx > 11u) cur_idx = 0u;

    uint32_t v4_base = get_v4_base(s);
    void (*fn_action)(uint32_t, int) = (void *)(v4_base + MT_OFFSET_FN_ACTION + 1u);

    uint8_t focus_active = (uint8_t)rd8(view_fn, 0x221u);

    if (focus_active && cur_idx == target_idx) {
        /* Second tap on same tile: open setting dialogue */
        step_fn_action(view_fn, 4, fn_action); /* Action 4 = DECIDE / ENTER */
        record_event(s, MT_ACT_FN_ENTER, target_idx, x, y, cur_idx, target_idx, 0u);
        s->last_action = MT_ACT_FN_ENTER;
        s->last_target = target_idx;
        s->last_err = 0u;
        return;
    }

    /* If focus is not yet active (menu just opened without D-pad movement), activate it */
    if (!focus_active) {
        wr8(view_fn, 0x221u, 1u);
        wr8(view_fn, 0x3b4u, 0u);
        void (*show_cursor)(uint32_t) = (void *)(v4_base + MT_OFFSET_FN_SHOW_CURSOR + 1u);
        show_cursor(view_fn);
        void (*update_visual)(uint32_t) = (void *)(v4_base + MT_OFFSET_FN_UPDATE_TILE + 1u);
        update_visual(view_fn);
    }

    /* Ring navigation: shortest circular path on 12-tile continuous ring */
    int diff = (int)target_idx - (int)cur_idx + 12;
    if (diff >= 12) diff -= 12;
    if (diff <= 6) {
        for (int k = 0; k < diff; k++) {
            step_fn_action(view_fn, 1, fn_action); /* Action 1 = RIGHT (+1) */
        }
    } else {
        int steps = 12 - diff;
        for (int k = 0; k < steps; k++) {
            step_fn_action(view_fn, 0, fn_action); /* Action 0 = LEFT (-1) */
        }
    }

    uint32_t new_idx = rd32(view_fn, 0x17cu);
    s->last_target = new_idx;
    s->last_action = MT_ACT_FN_SELECT;
    record_event(s, MT_ACT_FN_SELECT, new_idx, x, y, cur_idx, target_idx, 0u);
    s->last_err = 0u;
}

uint32_t mt_full_press(void *system, void *message) {
    volatile struct mt_full_state *s = get_state();
    if (!s || s->magic != MT_FULL_MAGIC || s->version != MT_FULL_VERSION) {
        return mt_original_press(system, message);
    }
    __sync_fetch_and_add(&s->inflight, 1u);
    s->press_valid = 0u;
    uint32_t top = s->enabled && message ? foreground_view(s) : 0u;
    int eligible = is_menu_active(s, top) ||
        (top && rd32(top, 0u) == s->view_base + MT_OFFSET_VTV_SINGLE_PB);
    uint32_t result = mt_original_press(system, message);
    if (s->enabled && message) {
        unsigned mouse = ((const uint8_t *)message)[0x14];
        if (mouse < 4u) {
            int16_t px = 0, py = 0;
            void (*get_pos)(uint32_t, unsigned, int16_t *, int16_t *) = (void *)(s->lib_base + MT_OFFSET_GET_POS);
            get_pos(s->lib_base + MT_SYSTEM_ADDR, mouse, &px, &py);
            if (px != 32767 && py != 32767) {
                s->press_x = px;
                s->press_y = py;
                s->press_mouse = mouse;
                s->press_fn = !!((int (*)(void))(s->view_base + MT_OFFSET_FN_EXISTENCE))();
                s->press_view = top;
                s->press_valid = s->press_fn || eligible;
            }
        }
    }
    __sync_fetch_and_sub(&s->inflight, 1u);
    return result;
}

static void handle_playback_swipe(volatile struct mt_full_state *s, uint32_t mouse) {
    if (!s->press_valid) return;
    int16_t x = 0, y = 0;
    void (*get_pos)(uint32_t, unsigned, int16_t *, int16_t *) = (void *)(s->lib_base + MT_OFFSET_GET_POS);
    get_pos(s->lib_base + MT_SYSTEM_ADDR, mouse, &x, &y);
    int dx = (int)x - (int)s->press_x;
    int dy = (int)y - (int)s->press_y;
    uint32_t top = s->press_view;
    s->press_valid = 0u;
    if (x == 32767 || y == 32767) return;
    /* ViewSinglePb caches the live applied display rotation (0=0deg, 1=90deg, 2=180deg, 3=270deg)
     * at top + 0x16c (updates in real time when Display Rotation is Auto; 0 when Off). */
    uint32_t disp_rot = is_valid_ptr(top) ? rd32(top, 0x16cu) : 0u;
    if (disp_rot > 3u) disp_rot = 0u;
    if (disp_rot == 1u || disp_rot == 3u) {
        if (iabs(dy) >= 48 && iabs(dy) > 2 * iabs(dx)) {
            int next = (disp_rot == 1u) ? (dy > 0) : (dy < 0);
            push_key_click(s, next ? MT_EVT_KEY_RIGHT : MT_EVT_KEY_LEFT);
            record_event(s, MT_ACT_SWIPE_PAGE, next ? 5u : 6u, x, y, disp_rot, 0u, 0u);
        }
    } else {
        if (iabs(dx) >= 48 && iabs(dx) > 2 * iabs(dy)) {
            int next = (disp_rot == 2u) ? (dx < 0) : (dx > 0);
            push_key_click(s, next ? MT_EVT_KEY_RIGHT : MT_EVT_KEY_LEFT);
            record_event(s, MT_ACT_SWIPE_PAGE, next ? 4u : 3u, x, y, disp_rot, 0u, 0u);
        }
    }
}

uint32_t mt_full_release(void *system, void *message) {
    volatile struct mt_full_state *s = get_state();
    if (!s || s->magic != MT_FULL_MAGIC || s->version != MT_FULL_VERSION) {
        return mt_original_release(system, message);
    }
    __sync_fetch_and_add(&s->inflight, 1u);
    /* Native release can itself close a child and uncover the menu. */
    if (s->press_valid && !s->press_fn && foreground_view(s) != s->press_view)
        s->press_valid = 0u;
    uint32_t result = mt_original_release(system, message);
    if (s->enabled && message) {
        unsigned mouse = ((const uint8_t *)message)[0x14];
        if (mouse < 4u) {
            int (*get_fn_active)(void) = (void *)(s->view_base + MT_OFFSET_FN_EXISTENCE);
            unsigned fn = !!get_fn_active();
            if (!s->press_valid || mouse != s->press_mouse || fn != s->press_fn) {
                s->press_valid = 0;
                s->last_err = 97;
            } else if (fn) {
                handle_fn_touch(s, mouse);
            } else {
                uint32_t top = foreground_view(s);
                if (!top || top != s->press_view) {
                    s->press_valid = 0u;
                } else if (is_menu_active(s, top)) {
                    s->last_err = 0u;
                    handle_menu_touch(s, mouse);
                } else if (rd32(top, 0u) == s->view_base + MT_OFFSET_VTV_SINGLE_PB) {
                    handle_playback_swipe(s, mouse);
                } else {
                    s->press_valid = 0u;
                }
            }
        } else {
            s->press_valid = 0;
            s->last_err = 98u; /* mouse index >= 4 */
        }
    } else {
        s->press_valid = 0;
    }
    __sync_fetch_and_sub(&s->inflight, 1u);
    return result;
}

int zvt_prepare(ZvtState *raw_state, const ZvtHost *host, const char *config, uint32_t bytes)
{
    if (!raw_state || !host || host->abi != ZVT_ABI || host->bytes < sizeof(*host) ||
        !host->ui_ready || !host->libobj || !host->context)
        return -1;
    const uint32_t *bases = (const uint32_t *)host->context;
    if (!bases[0] || !bases[1])
        return -1;
    volatile struct mt_full_state *s = (volatile struct mt_full_state *)raw_state;
    s->magic = MT_FULL_MAGIC;
    s->version = MT_FULL_VERSION;
    s->enabled = s->press_valid = 0;
    s->reserved_menu = 0u;
    static const char opt_in[] = "menu_touch=1\n";
    if (!config || bytes != sizeof(opt_in) - 1u)
        return 0;
    for (unsigned i = 0; i < bytes; ++i)
        if (config[i] != opt_in[i])
            return 0;
    s->enabled = 2u;
    s->capacity = MT_EVENT_CAP;
    s->lib_base = (uint32_t)(uintptr_t)host->libobj;
    s->view_base = bases[0];
    s->caution_base = bases[1];
    s->press_view = 0;
    s->view4_base = 0u;
    s->zoom_bridge = bases[3];
    s->zoom_w_down = 0u;
    s->zoom_t_down = 0u;
    s->spinal_zoom_dir = 0u;
    s->zoom_stale5 = 0u;
    s->zoom_ui_seq = 0u;
    s->spinal_zoom_seq = 0u;
    s->pinch_id[0] = 0xffu;
    s->pinch_id[1] = 0xffu;
    s->pinch_last_view = 0u;
#ifdef ZVC_FLIGHT_DIAG
    s->diag_spinal_sig = 0xffffffffu;
#endif
    return 1;
}

uint32_t zvt_press(void *system, void *message) { return mt_full_press(system, message); }
uint32_t zvt_release(void *system, void *message) { return mt_full_release(system, message); }

#define ZVT_ZOOM_ST_IDLE         0u
#define ZVT_ZOOM_ST_PASSTHROUGH  1u
#define ZVT_ZOOM_ST_SWALLOW      2u
#define ZVT_ZOOM_ST_IDLE_PASS    3u /* Idle after passthrough primary release (low==1), waiting for optional +4 shadow (low==5). */
#define ZVT_ZOOM_ST_IDLE_SWALLOW 4u /* Idle after swallowed/paired primary release (low==1), waiting for optional +4 shadow (low==5). */

#define ZVT_SPINAL_IDLE     0u /* Idle or unknown (e.g. stock zoom already active before attach): pass neutral 0 through. */
#define ZVT_SPINAL_STOCK_T  1u /* Stock Tele zoom active. */
#define ZVT_SPINAL_STOCK_W  2u /* Stock Wide zoom active. */
#define ZVT_SPINAL_BLOCKED  3u /* Blocked custom/disabled lever cycle active: swallow its neutral 0 release. */

#define ZVT_ZOOM_ROUTE_PASSTHROUGH 0u
#define ZVT_ZOOM_ROUTE_SWALLOW     1u
#define ZVT_ZOOM_ROUTE_ACTIVE      2u

static void read_zoom_cfg(const volatile ZvtBridge *br, uint32_t *w_ev, uint32_t *t_ev, uint32_t *seq_out) {
    for (unsigned tries = 0; tries < 8u; ++tries) {
        uint32_t s1 = __atomic_load_n(&br->zoom_seq, __ATOMIC_ACQUIRE);
        if (s1 & 1u)
            continue;
        uint32_t w = __atomic_load_n(&br->zoom_w_ev, __ATOMIC_RELAXED);
        uint32_t t = __atomic_load_n(&br->zoom_t_ev, __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t s2 = __atomic_load_n(&br->zoom_seq, __ATOMIC_RELAXED);
        if (s1 == s2) {
            *w_ev = w;
            *t_ev = t;
            *seq_out = s1;
            return;
        }
    }
    *w_ev = ZVT_ZOOM_STOCK;
    *t_ev = ZVT_ZOOM_STOCK;
    *seq_out = 0u;
}

static int is_shooting_base_vtable(uint32_t vb, uint32_t vt) {
    return vt == vb + MT_OFFSET_VTV_STLREC ||
           vt == vb + MT_OFFSET_VTV_MOVIE_REC ||
           vt == vb + MT_OFFSET_VTV_MOVIE_EXP ||
           vt == vb + MT_OFFSET_VTV_PANORAMA_STL ||
           vt == vb + MT_OFFSET_VTV_SMILE_SHUT ||
           vt == vb + MT_OFFSET_VTV_SPECIAL_MODE ||
           vt == vb + MT_OFFSET_VTV_IR_SHOOTING;
}

/* Classify current UI context once at lever-press start (native Sony C1 semantics):
 * - Playback / photo multi-select (including Menu -> Delete/Protect/Rating -> Multiple Img.) -> PASSTHROUGH
 * - Main Menu, Fn Menu, or blocking ViewCaution dialog -> SWALLOW
 * - Shooting live view (7 modes), transparent ViewCaution (0/10/13/15), and shooting sub-dialogs
 *   (e.g. ViewDgtlZoomSetting, Min SS, WB, Metering, Creative Style) over a shooting base -> ACTIVE,
 *   so flicking once opens/switches and flicking again closes back to live view just like physical C1. */
static uint32_t classify_zoom_route(volatile struct mt_full_state *s, uint32_t *out_diag) {
    uint32_t vb = s->view_base;
    uint32_t pb = !!((int (*)(void))(vb + MT_OFFSET_PB_EXISTENCE))();
    uint32_t mu = !!((int (*)(void))(vb + MT_OFFSET_MENU_EXISTENCE))();
    uint32_t fn = !!((int (*)(void))(vb + MT_OFFSET_FN_EXISTENCE))();
    if (out_diag) {
        out_diag[0] = (pb << 20) | (mu << 16) | (fn << 12);
        out_diag[1] = 0u;
        out_diag[2] = 0u;
    }
    if (pb)
        return ZVT_ZOOM_ROUTE_PASSTHROUGH;
    if (mu || fn)
        return ZVT_ZOOM_ROUTE_SWALLOW;

    uint32_t vm = get_view_mgr(s);
    if (!is_valid_ptr(vm))
        return ZVT_ZOOM_ROUTE_PASSTHROUGH;
    uint32_t count = rd32(vm, 0u);
    uint32_t entries = rd32(vm, 0x20u);
    if (count > 128u || !is_valid_ptr(entries))
        return ZVT_ZOOM_ROUTE_PASSTHROUGH;

    uint32_t top = 0u;
    int has_shoot = 0;
    while (count) {
        uint32_t v = rd32(entries + (--count) * 16u, 4u);
        if (!v) continue;
        if (!is_valid_ptr(v)) return ZVT_ZOOM_ROUTE_PASSTHROUGH;
        uint32_t vt = rd32(v, 0u);
        if (!is_valid_ptr(vt)) return ZVT_ZOOM_ROUTE_PASSTHROUGH;
        if (is_shooting_base_vtable(vb, vt))
            has_shoot = 1;
        if (!top) {
            if (vt == vb + MT_OFFSET_VTV_CAUTION) {
                /* ViewCaution inherits default ViewBase transform pointers, so never rely on
                 * passive_view() here: only verified transparent/idle states pass through. */
                uint32_t st = rd32(v, 4u);
                if (st == 0u || st == 10u || st == 13u || st == 15u)
                    continue;
                top = v;
            } else if (vt == vb + MT_OFFSET_VTV_SETTING_MENU ||
                       vt == vb + MT_OFFSET_VTV_SINGLE_PB ||
                       vt == vb + MT_OFFSET_VTV_ZOOM_PB ||
                       is_shooting_base_vtable(vb, vt) ||
                       !passive_view(s, v, vt)) {
                top = v;
            }
        }
    }
    if (out_diag) {
        out_diag[0] |= ((uint32_t)has_shoot << 8);
        if (top) {
            out_diag[1] = rd32(top, 0u);
            out_diag[2] = rd32(top, 4u);
        }
    }
    if (!top)
        return ZVT_ZOOM_ROUTE_PASSTHROUGH;
    uint32_t top_vt = rd32(top, 0u);
    if (top_vt == vb + MT_OFFSET_VTV_SINGLE_PB || top_vt == vb + MT_OFFSET_VTV_ZOOM_PB)
        return ZVT_ZOOM_ROUTE_PASSTHROUGH;
    if (top_vt == vb + MT_OFFSET_VTV_SETTING_MENU || top_vt == vb + MT_OFFSET_VTV_CAUTION)
        return ZVT_ZOOM_ROUTE_SWALLOW;
    return has_shoot ? ZVT_ZOOM_ROUTE_ACTIVE : ZVT_ZOOM_ROUTE_PASSTHROUGH;
}

void *zvt_create_event(void *self, uint32_t ev_id, uint8_t flag)
{
    uint32_t base = ev_id & 0xfffffff0u;
    if (base != 0x15010210u && base != 0x15010200u)
        return zvt_stock_create_event(self, ev_id, flag);

    volatile struct mt_full_state *s = get_state();
    if (!s || s->magic != MT_FULL_MAGIC || s->version != MT_FULL_VERSION || !s->zoom_bridge)
        return zvt_stock_create_event(self, ev_id, flag);

    int is_w = (base == 0x15010210u);
    uint32_t side_bit = is_w ? 1u : 2u;
    volatile uint32_t *st = is_w ? &s->zoom_w_down : &s->zoom_t_down;
    const volatile ZvtBridge *br = (const volatile ZvtBridge *)(uintptr_t)s->zoom_bridge;
    uint32_t w_act, t_act, cfg_seq;
    read_zoom_cfg(br, &w_act, &t_act, &cfg_seq);
    uint32_t prev_before_reset = *st;
    if (s->zoom_ui_seq != cfg_seq) {
        s->zoom_w_down = ZVT_ZOOM_ST_IDLE;
        s->zoom_t_down = ZVT_ZOOM_ST_IDLE;
        s->zoom_stale5 = 0u;
        s->zoom_ui_seq = cfg_seq;
    }
    uint32_t action = is_w ? w_act : t_act;
    if (action == ZVT_ZOOM_STOCK) {
        *st = ZVT_ZOOM_ST_IDLE;
        s->zoom_stale5 &= ~side_bit;
        if ((ev_id & 0xfu) == 1u && prev_before_reset >= 0x150a0000u)
            return zvt_stock_create_event(self, (prev_before_reset & 0xfffffff0u) | 1u, flag);
        return zvt_stock_create_event(self, ev_id, flag);
    }

    uint32_t low = ev_id & 0xfu;
    uint32_t prev = *st;
    uint32_t out_ev = 0u;
    uint32_t diag[3] = {0u, 0u, 0u};

    /* Real HW emits primary events (low=2 press, 4 hold/speed, 1 release) followed ~0.8ms
     * later by +4 shadow companions (low=6, 8, 5). Shadow events must NEVER arm SWALLOW. */
    if (low == 1u) {
        s->zoom_stale5 &= ~side_bit;
        if (prev == ZVT_ZOOM_ST_SWALLOW) {
            *st = ZVT_ZOOM_ST_IDLE_SWALLOW;
            out_ev = 0u;
        } else if (prev >= 0x150a0000u) {
            *st = ZVT_ZOOM_ST_IDLE_SWALLOW;
            out_ev = (prev & 0xfffffff0u) | 1u;
        } else if (prev == ZVT_ZOOM_ST_IDLE_SWALLOW) {
            *st = ZVT_ZOOM_ST_IDLE;
            out_ev = 0u;
        } else {
            *st = ZVT_ZOOM_ST_IDLE_PASS;
            out_ev = ev_id;
        }
    } else if (low == 5u) {
        if (s->zoom_stale5 & side_bit) {
            /* Late trailing shadow release from the previous cycle that already ended via low==1;
             * discard without disturbing the newly started cycle. */
            s->zoom_stale5 &= ~side_bit;
            out_ev = 0u;
        } else if (prev == ZVT_ZOOM_ST_PASSTHROUGH || prev == ZVT_ZOOM_ST_IDLE_PASS) {
            *st = ZVT_ZOOM_ST_IDLE;
            out_ev = ev_id;
        } else if (prev >= 0x150a0000u) {
            /* Primary release (low==1) was dropped; recover cleanly and release paired action. */
            *st = ZVT_ZOOM_ST_IDLE;
            out_ev = (prev & 0xfffffff0u) | 1u;
        } else {
            /* Recovers SWALLOW / IDLE_SWALLOW / IDLE back to IDLE. */
            *st = ZVT_ZOOM_ST_IDLE;
            out_ev = 0u;
        }
    } else if (low != 2u && low != 4u) {
        /* Shadow companions (low=6, 8) mirror active cycle without mutating *st.
         * Seeing the new cycle's shadow press/hold confirms any earlier stale 5 has passed. */
        s->zoom_stale5 &= ~side_bit;
        out_ev = (prev == ZVT_ZOOM_ST_PASSTHROUGH) ? ev_id : 0u;
    } else if (prev == ZVT_ZOOM_ST_PASSTHROUGH) {
        out_ev = ev_id;
    } else if (prev != ZVT_ZOOM_ST_IDLE && prev != ZVT_ZOOM_ST_IDLE_PASS && prev != ZVT_ZOOM_ST_IDLE_SWALLOW) {
        out_ev = 0u;
    } else {
        if (prev == ZVT_ZOOM_ST_IDLE_PASS || prev == ZVT_ZOOM_ST_IDLE_SWALLOW)
            s->zoom_stale5 |= side_bit;
        else
            s->zoom_stale5 &= ~side_bit;
        uint32_t route = classify_zoom_route(s, diag);
        diag[0] |= (route << 24);
        if (route == ZVT_ZOOM_ROUTE_PASSTHROUGH) {
            *st = ZVT_ZOOM_ST_PASSTHROUGH;
            out_ev = ev_id;
        } else if (route == ZVT_ZOOM_ROUTE_SWALLOW || action == ZVT_ZOOM_DISABLE) {
            *st = ZVT_ZOOM_ST_SWALLOW;
            out_ev = 0u;
        } else {
            *st = (action & 1u) ? action : ZVT_ZOOM_ST_SWALLOW;
            out_ev = action & ~1u;
        }
    }

#ifdef ZVC_FLIGHT_DIAG
    /* Log state transitions, emitted events, and primary press/release edges; skip silent hold spam. */
    if (out_ev != 0u || prev != *st || low == 2u || low == 1u) {
        diag[0] |= ((prev & 0xfu) << 4) | ((*st) & 0xfu);
        record_event_detail(s, 0x92u, ev_id, (int32_t)out_ev, (int32_t)action,
                            (diag[0] >> 16) & 0xffffu, diag[0] & 0xffffu, diag[2],
                            (const uint32_t[]){diag[1], s->view_base, s->view4_base});
    }
#endif
    return out_ev ? zvt_stock_create_event(self, out_ev, flag) : (void *)0;
}

/* Filter Sony's movie-mode SpinalUtil low-latency zoom callback (libObj + 0xa85b34)
 * which subscribes directly to InfraInput keys 0x800001bf (slide lever), 0x800001f5 (T),
 * and 0x800001f3 (W), bypassing InputService::createEvent.
 * Keep any stock direction flowing at full native low-latency; block customized/disabled
 * directions and cleanly stop an active stock zoom if flipped straight to a blocked side. */
void zvt_spinal_zoom(int id, void *ev_ptr)
{
    volatile struct mt_full_state *s = get_state();
    if (!is_valid_ptr((uint32_t)(uintptr_t)ev_ptr) ||
        !s || s->magic != MT_FULL_MAGIC || s->version != MT_FULL_VERSION || !s->zoom_bridge) {
        zvt_stock_spinal_zoom(id, ev_ptr);
        return;
    }
    const volatile ZvtBridge *br = (const volatile ZvtBridge *)(uintptr_t)s->zoom_bridge;
    uint32_t w_act, t_act, cfg_seq;
    read_zoom_cfg(br, &w_act, &t_act, &cfg_seq);
    if (s->spinal_zoom_seq != cfg_seq) {
        s->spinal_zoom_dir = ZVT_SPINAL_IDLE;
        s->spinal_zoom_seq = cfg_seq;
    }
    const uint32_t *ev = (const uint32_t *)ev_ptr;
    uint32_t key = ev[0];
    uint32_t val = ev[2];
    int pass = 1;

    if (key == 0x800001f3u) {
        pass = (w_act == ZVT_ZOOM_STOCK);
    } else if (key == 0x800001f5u) {
        pass = (t_act == ZVT_ZOOM_STOCK);
    } else if (key == 0x800001bfu) {
        if (val == 0u) {
            uint32_t prev = s->spinal_zoom_dir;
            s->spinal_zoom_dir = ZVT_SPINAL_IDLE;
            /* Only swallow neutral release if we explicitly blocked this custom cycle.
             * Pass through for stock zoom AND unknown/initial state (e.g. zoom started pre-hook). */
            pass = (prev != ZVT_SPINAL_BLOCKED);
        } else if (val & 0x8000u) {
            /* Tele (T) */
            if (t_act == ZVT_ZOOM_STOCK) {
                s->spinal_zoom_dir = ZVT_SPINAL_STOCK_T;
                pass = 1;
            } else {
                if (s->spinal_zoom_dir == ZVT_SPINAL_STOCK_W) {
                    /* Read only the proven 12-byte event header (+0..+8); zero-fill tail safely. */
                    uint32_t stop_ev[6] = { ev[0], ev[1], 0u, 0u, 0u, 0u };
                    s->spinal_zoom_dir = ZVT_SPINAL_BLOCKED;
                    zvt_stock_spinal_zoom(id, stop_ev);
                } else {
                    s->spinal_zoom_dir = ZVT_SPINAL_BLOCKED;
                }
                pass = 0;
            }
        } else {
            /* Wide (W) */
            if (w_act == ZVT_ZOOM_STOCK) {
                s->spinal_zoom_dir = ZVT_SPINAL_STOCK_W;
                pass = 1;
            } else {
                if (s->spinal_zoom_dir == ZVT_SPINAL_STOCK_T) {
                    /* Read only the proven 12-byte event header (+0..+8); zero-fill tail safely. */
                    uint32_t stop_ev[6] = { ev[0], ev[1], 0u, 0u, 0u, 0u };
                    s->spinal_zoom_dir = ZVT_SPINAL_BLOCKED;
                    zvt_stock_spinal_zoom(id, stop_ev);
                } else {
                    s->spinal_zoom_dir = ZVT_SPINAL_BLOCKED;
                }
                pass = 0;
            }
        }
    }

#ifdef ZVC_FLIGHT_DIAG
    uint32_t sig = ((key & 0xffu) << 24) | ((val & 0xffffu) << 8) | ((uint32_t)(pass != 0) << 4) | (s->spinal_zoom_dir & 0xfu);
    if (sig != s->diag_spinal_sig) {
        s->diag_spinal_sig = sig;
        record_event_detail(s, 0x93u, key, (int32_t)val, (int32_t)pass,
                            w_act & 0xffffu, t_act & 0xffffu, s->spinal_zoom_dir,
                            (const uint32_t[]){w_act, t_act, (uint32_t)id});
    }
#endif
    if (pass)
        zvt_stock_spinal_zoom(id, ev_ptr);
}

static uint32_t mt_now_ms(void)
{
    uint32_t ts[2] = {0u, 0u};
    mt_sc3(263, 1, (long)ts, 0); /* clock_gettime(CLOCK_MONOTONIC) */
    return ts[0] * 1000u + (ts[1] >> 20);
}

static uint32_t mt_isqrt(uint32_t n)
{
    uint32_t res = 0u;
    uint32_t bit = 1u << 30;
    while (bit > n)
        bit >>= 2;
    while (bit != 0u) {
        if (n >= res + bit) {
            n -= res + bit;
            res = (res >> 1) + bit;
        } else {
            res >>= 1;
        }
        bit >>= 2;
    }
    return res;
}

static uint32_t mt_udiv(uint32_t num, uint32_t den)
{
    if (!den) return 0u;
    uint32_t q = 0u, bit = 1u;
    while (den < num && !(den & 0x80000000u)) {
        den <<= 1;
        bit <<= 1;
    }
    while (bit) {
        if (num >= den) {
            num -= den;
            q |= bit;
        }
        den >>= 1;
        bit >>= 1;
    }
    return q;
}

static uint8_t nearest_zoom_step(uint32_t percent, uint32_t base_min, uint8_t max_step)
{
    /* calcNextZoomStatus uses base_min * 1.1^step; find nearest step without FP or div. */
    if (base_min < 100u) base_min = 100u;
    uint32_t val = base_min * 100u;
    uint8_t step = 0u;
    while (step < max_step && val * 105u < percent * 10000u) {
        val = val + mt_udiv(val, 10u);
        ++step;
    }
    return step;
}

/* Hook at libObj.so + 0x1c4f72 right after calcNextZoomStatus(this, ZoomStatus*, ...):
 * ZoomStatus (18 B): +0 mode, +2 initial, +4 ref, +6 max, +8 min, +10 cur, +12 steps, +13 index, +16 first.
 * Enforces one-in-flight handshake: applies latest pinch_target_ratio, computes index from real min,
 * clamps index >= 2 while pinching above 1.03x so check ZOOM Cancel (0x1bb44c) never fires prematurely. */
void zvt_zoom_ratio_c(uint8_t *st)
{
    volatile struct mt_full_state *s = get_state();
    if (!s || s->magic != MT_FULL_MAGIC || s->version != MT_FULL_VERSION ||
        s->enabled != 2u || !is_valid_ptr((uint32_t)(uintptr_t)st))
        return;
    uint16_t cur = *(const uint16_t *)(st + 10u);
    uint16_t max_r = *(const uint16_t *)(st + 6u);
    uint16_t min_r = *(const uint16_t *)(st + 8u);
    if (max_r < 200u || max_r > 2500u)
        max_r = 800u;
    s->pb_max_ratio = max_r;
    uint16_t target = s->pinch_target_ratio;
    if (!target) {
        if (cur >= 100u && cur <= 2500u)
            s->pb_cur_ratio = cur;
        s->pinch_pending = 0u;
        s->pinch_opening = 0u;
        return;
    }
    if (target < 100u) target = 100u;
    if (target > max_r) target = max_r;
    int was_opening = (s->pinch_opening != 0u);
    if (was_opening || (*(const uint16_t *)(st + 16u) == cur && *(const uint16_t *)(st + 2u) == cur)) {
        *(uint16_t *)(st + 16u) = target; /* first */
        s->pinch_opening = 0u;
    }
    *(uint16_t *)(st + 10u) = target; /* current */
    uint8_t step_num = st[12];
    if (step_num < 4u || step_num > 48u) step_num = 16u;
    uint8_t idx = nearest_zoom_step(target, min_r, step_num);
    if (idx < 2u && step_num >= 2u)
        idx = 2u; /* keep ViewZoomPb open down to 1.00x; exit only on explicit over-pinch ENTER */
    st[13] = idx;
    s->pb_cur_ratio = target;
    s->pinch_pending = 0u;
    if (!s->pinch_active)
        s->pinch_target_ratio = 0u;
#ifdef ZVC_FLIGHT_DIAG
    if (was_opening)
        record_event(s, 0x7au, target, cur, min_r, max_r, step_num, idx);
#endif
}

static __attribute__((noinline)) void clear_pinch(volatile struct mt_full_state *s, int all_fingers)
{
    s->pinch_active = 0u;
    s->pinch_target_ratio = 0u;
    s->pinch_pending = 0u;
    s->pinch_opening = 0u;
    if (all_fingers) {
        s->pinch_id[0] = 0xffu;
        s->pinch_id[1] = 0xffu;
    }
}

static void set_pinch_goal(volatile struct mt_full_state *s, uint32_t goal, uint32_t dist)
{
    s->pinch_target_ratio = (uint16_t)goal;
    s->pinch_last_sent = (uint16_t)goal;
    s->pinch_last_span = (uint16_t)dist;
}

static void send_pinch_key(volatile struct mt_full_state *s, uint32_t key, uint32_t now_ms)
{
    s->pinch_pending = 1u;
    s->pinch_send_ms = now_ms;
    push_key_click(s, key);
}

/* MultiFingerManager::handleEvent(Event *ev) @ libObj.so + 0x145178.
 * Implements continuous proportional 2-finger pinch-to-zoom in ViewSinglePb & ViewZoomPb
 * with a strict 1-in-flight handshake so Sony's zoom queue never backs up or runs away. */
uint32_t zvt_mfm_handle(void *ev)
{
    volatile struct mt_full_state *s = get_state();
    uint32_t ea = (uint32_t)(uintptr_t)ev;
    if (!s || s->magic != MT_FULL_MAGIC || s->version != MT_FULL_VERSION ||
        s->enabled != 2u || !is_valid_ptr(s->view_base) || !is_valid_ptr(ea)) {
        return zvt_stock_mfm_handle(ev);
    }

    uint32_t top = foreground_view(s);
    uint32_t vtv = is_valid_ptr(top) ? rd32(top, 0u) : 0u;
    int in_single = (vtv == s->view_base + MT_OFFSET_VTV_SINGLE_PB);
    int in_zoom   = (vtv == s->view_base + MT_OFFSET_VTV_ZOOM_PB);
    uint32_t now_ms = mt_now_ms();
    if (s->pinch_opening && (now_ms - s->pinch_send_ms) >= 1500u)
        clear_pinch(s, 0);

    if (!in_single && !in_zoom) {
        /* Preserve 1.10x opening target across ViewSinglePb -> ViewZoomPb transition,
         * never blocking Menu or Shooting views. */
        if (s->pinch_opening &&
            vtv != s->view_base + MT_OFFSET_VTV_SETTING_MENU &&
            vtv != s->view_base + MT_OFFSET_VTV_STLREC) {
            return 0u;
        }
        s->pinch_last_view = 0u;
        clear_pinch(s, 1);
        return zvt_stock_mfm_handle(ev);
    }

    /* ViewZoomPb teardown calls MultiFingerManager::resetAllFingers (0x14528c) directly
     * without routing UP events through handleEvent. Mirror that reset on zoom->single exit. */
    uint8_t cur_view = in_zoom ? 2u : 1u;
    if (s->pinch_last_view == 2u && cur_view == 1u)
        clear_pinch(s, 1);
    s->pinch_last_view = cur_view;

    uint32_t vptr = rd32(ea, 0u);
    if (vptr == 0x17005002u) {
        /* Sony emits 0x17005002 (touch suspend/resume) during ViewSinglePb -> ViewZoomPb
         * transition BEFORE zvt_zoom_ratio_c runs. Preserve live finger slots and the
         * pending 1.10x opening target while opening; fully reset otherwise. */
        s->pinch_active = 0u;
        if (!s->pinch_opening)
            clear_pinch(s, 1);
        return zvt_stock_mfm_handle(ev);
    }

    uint32_t xy = rd32(ea, 4u);
    int16_t y = (int16_t)(xy & 0xffffu);
    int16_t x = (int16_t)(xy >> 16);
    uint32_t st = rd32(ea, 8u);
    uint32_t flags = rd32(ea, 16u);
    uint8_t hwid = (uint8_t)(flags & 0xfu);

    /* Match Sony's 0x1451c2: flags & 0xf is a 4-bit hardware touch ID (0..15). */
    int slot = -1;
    if (s->pinch_id[0] == hwid) slot = 0;
    else if (s->pinch_id[1] == hwid) slot = 1;
    if (st == 0u) {
        if (slot >= 0)
            s->pinch_id[slot] = 0xffu;
    } else {
        if (slot < 0) {
            if (s->pinch_id[0] == 0xffu) slot = 0;
            else if (s->pinch_id[1] == 0xffu) slot = 1;
        }
        if (slot >= 0) {
            int other = slot ^ 1;
            if (st == 1u && s->pinch_id[other] != 0xffu && (now_ms - s->pinch_f_ms[other]) > 350u) {
                s->pinch_id[other] = 0xffu;
                if (!s->pinch_opening)
                    clear_pinch(s, 0);
            }
            s->pinch_id[slot] = hwid;
            s->pinch_x[slot] = x;
            s->pinch_y[slot] = y;
            s->pinch_f_ms[slot] = now_ms;
            if (st == 1u && s->pinch_id[other] == 0xffu && s->pinch_active && !s->pinch_opening)
                clear_pinch(s, 0);
        }
    }

    /* Wait for the 1.10x opening frame to complete before anchoring in-zoom 1:1 tracking,
     * so finger motion during the 0.5s 24MP decode never causes an initial jump. */
    if (s->pinch_opening)
        return 0u;

    if (s->pinch_id[0] != 0xffu && s->pinch_id[1] != 0xffu) {
        int dx = (int)s->pinch_x[1] - (int)s->pinch_x[0];
        int dy = (int)s->pinch_y[1] - (int)s->pinch_y[0];
        uint32_t dist = mt_isqrt((uint32_t)(dx * dx + dy * dy));
        if (!s->pinch_active) {
            if (dist >= 28u) {
                s->pinch_active = 1u;
                s->pinch_anchor_d = (uint16_t)dist;
                s->pinch_widest_d = (uint16_t)dist;
                s->pinch_last_span = (uint16_t)dist;
                s->pinch_last_dist = (uint16_t)dist;
                uint16_t base_r = in_single ? 100u :
                    ((s->pb_cur_ratio >= 100u && s->pb_cur_ratio <= 2500u) ? s->pb_cur_ratio : 110u);
                s->pinch_base_ratio = base_r;
                s->pinch_last_sent = base_r;
                s->pinch_pending = 0u;
                s->press_valid = 0u;
                /* Cleanly release first finger in stock MFM using its actual hardware ID. */
                uint32_t rel_ev[6];
                for (unsigned i = 0; i < 6u; ++i)
                    rel_ev[i] = rd32(ea, i * 4u);
                rel_ev[1] = ((uint32_t)(uint16_t)s->pinch_x[0] << 16) | (uint32_t)(uint16_t)s->pinch_y[0];
                rel_ev[2] = 0u; /* UP */
                rel_ev[4] = (flags & ~0xfu) | (uint32_t)s->pinch_id[0];
                zvt_stock_mfm_handle(rel_ev);
            }
            return 0u;
        }

        /* Guard against touchscreen driver 2->1 finger-ID renumbering collisions at screen
         * edges (remaining finger renumbered onto fid=0 before departed finger emits UP,
         * collapsing both slots onto the same point in a single frame). */
        if (dist < 20u || (dist < 48u && s->pinch_last_dist >= dist + 80u)) {
            s->pinch_active = 0u;
            s->pinch_id[0] = 0xffu;
            s->pinch_id[1] = 0xffu;
            s->pinch_last_dist = 0u;
            s->press_valid = 0u;
            if (!s->pinch_pending)
                s->pinch_target_ratio = 0u;
            return 0u;
        }
        s->pinch_last_dist = (uint16_t)dist;

        if (dist > s->pinch_widest_d)
            s->pinch_widest_d = (uint16_t)dist;
        uint32_t max_r = (s->pb_max_ratio >= 200u && s->pb_max_ratio <= 2500u) ? s->pb_max_ratio : 800u;
        uint32_t anchor = s->pinch_anchor_d ? (uint32_t)s->pinch_anchor_d : 1u;
        uint32_t raw_goal = mt_udiv((uint32_t)s->pinch_base_ratio * dist + (anchor >> 1), anchor);
        uint32_t goal = raw_goal;
        if (goal < 100u) goal = 100u;
        if (goal > max_r) goal = max_r;

        if (in_single) {
            if (raw_goal >= 108u) {
                /* Open ViewZoomPb deterministically at 1.10x (matching Sony's 0x8c9a5c gentle-start
                 * constant), then seamlessly anchor 1:1 tracking once the 24MP decode finishes. */
                s->pinch_active = 0u;
                set_pinch_goal(s, 110u, dist);
                s->pb_cur_ratio = 110u;
                s->pinch_opening = 1u;
                send_pinch_key(s, 0x15010202u, now_ms);
            }
        } else {
            int want_exit = (s->pinch_base_ratio <= 125u)
                ? (raw_goal <= 82u && (uint32_t)s->pinch_widest_d >= dist + 28u)
                : (raw_goal <= 65u && dist < 90u && (uint32_t)s->pinch_widest_d >= dist + 40u);
            if (s->pinch_pending) {
                /* Latest-value mailbox while 1 zoom frame is in flight. If ViewZoomPb dropped
                 * an early key during entry decode (>160ms with no zvt_zoom_ratio_c callback),
                 * auto-clear pending so rapid pinch-out resumes immediately without stalling. */
                if ((now_ms - s->pinch_send_ms) < 160u) {
                    if (s->pinch_target_ratio && !want_exit)
                        set_pinch_goal(s, goal, dist);
                    return 0u;
                }
                s->pinch_pending = 0u;
                s->pinch_opening = 0u;
                s->pinch_last_sent = s->pb_cur_ratio ? s->pb_cur_ratio : 100u;
                s->pinch_last_span = 0u;
            }
            if (want_exit) {
                s->pinch_target_ratio = 0u;
                s->pinch_last_sent = 100u;
                send_pinch_key(s, MT_EVT_KEY_ENTER, now_ms);
                return 0u;
            }
            uint32_t cur_r = s->pinch_last_sent ? (uint32_t)s->pinch_last_sent : 100u;
            uint32_t diff = (uint32_t)iabs((int)goal - (int)cur_r);
            if (!diff)
                return 0u;
            if (goal != 100u && goal != max_r &&
                (diff < 2u || iabs((int)dist - (int)s->pinch_last_span) < 1))
                return 0u;
            set_pinch_goal(s, goal, dist);
            /* ViewZoomPb action 40 (0x150101e2) = Zoom In, action 4 (0x150200b2) = Zoom Out */
            send_pinch_key(s, (goal > cur_r) ? 0x150101e2u : 0x150200b2u, now_ms);
        }
        return 0u;
    }

    if (s->pinch_active) {
        /* Swallow remaining events until BOTH fingers have lifted cleanly.
         * Keep pinch_target_ratio intact if 1 frame is still in flight so it finishes
         * at the exact final pinch ratio instead of running as stock zoom! */
        if (s->pinch_id[0] == 0xffu && s->pinch_id[1] == 0xffu) {
            s->pinch_active = 0u;
            if (!s->pinch_pending)
                s->pinch_target_ratio = 0u;
            s->press_valid = 0u;
        }
        return 0u;
    }

    return zvt_stock_mfm_handle(ev);
}
