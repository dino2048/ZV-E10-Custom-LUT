/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <stdint.h>

enum {
    ZVT_ABI = 5,
    ZVT_RELEASE = 0x618000,
    ZVT_PRESS = 0x61810c,
    ZVT_HIT = 0x613334,
    ZVT_POSITION = 0x6172cc,
    ZVT_PROLOGUE = 12,
    ZVT_CREATE_EVENT = 0x11c89a,
    ZVT_CREATE_EVENT_PROLOGUE = 10,
    ZVT_SPINAL_ZOOM = 0xa85b34,
    ZVT_SPINAL_ZOOM_PROLOGUE = 10,
    ZVT_SPINAL_ZOOM_GOT_OFF = 0xa85e88,
    ZVT_MFM_HANDLE = 0x145178,
    ZVT_MFM_PROLOGUE = 8,
    ZVT_ZOOM_RATIO = 0x1c4f72,
    ZVT_ZOOM_RATIO_PROLOGUE = 10,
    ZVT_ZOOM_STOCK = 0,
    ZVT_ZOOM_DISABLE = 1,
    ZVT_TAB = 1,
    ZVT_ROW = 2,
    ZVT_PAGE = 3,
    ZVT_MAGIC = 0x544d565au,        /* ZVMT */
    ZVT_BRIDGE_READY = 0x3154565au, /* ZVT1 */
    ZVT_CAVE_OFFSET = 0x1200u,
    ZVT_LIMIT = 12288u,
};

typedef struct {
    uint32_t press, release, create_event, spinal_zoom, ready;
    uint32_t zoom_w_ev, zoom_t_ev, zoom_seq;
    uint32_t mfm_handle, zoom_ratio;
} ZvtBridge;

typedef struct {
    uint32_t magic, abi, size, crc;
    uint32_t entry_prepare, entry_press, entry_release, entry_create_event, entry_spinal_zoom, entry_mfm_handle, entry_zoom_ratio;
    uint32_t slot_state, slot_resume_press, slot_resume_release, slot_resume_create_event;
    uint32_t slot_resume_spinal_zoom, slot_spinal_got_off, slot_resume_mfm_handle, slot_resume_zoom_ratio;
} ZvtImageHeader;

typedef struct ZvtNode {
    const void *vtable;
    const struct ZvtNode *const *children;
    int32_t count;
    const void *properties;
    const struct ZvtNode *parent;
    uint32_t depth, selected;
} ZvtNode;

typedef struct {
    const void *menu;
    const ZvtNode *root;
    const ZvtNode *custom_tab;
    uint32_t epoch;
} ZvtMenu;

typedef struct {
    uint32_t abi, bytes, ui_ready, firmware;
    const uint8_t *libobj;
    uint32_t libobj_rx_bytes;
    void *context;
    /* Supply a live, readable main-menu tree and widget region. Return 0
     * for playback, overlays, dialogs, Fn, and the My Menu editor. */
    int (*main_menu)(void *context, ZvtMenu *menu);
    /* Use the native select/refresh path on the UI thread. A row request
     * only moves focus. The index is 1-based. Revalidate before applying. */
    void (*select)(void *context, const ZvtMenu *menu, const ZvtNode *owner,
                   uint32_t kind, uint32_t index);
} ZvtHost;

typedef struct {
    ZvtMenu menu;
    const ZvtNode *owner;
    const ZvtNode *child;
    const ZvtNode *const *root_children;
    const ZvtNode *const *children;
    uint32_t tab, page, selected, kind, index;
    int16_t x, y;
    uint8_t mouse;
} ZvtTap;

typedef struct {
    ZvtHost host;
    ZvtTap pending;
    uint32_t enabled, busy;
} ZvtState;

/* The host owns state and initializes it before publishing hooks. Exact
 * config contents "menu_touch=1\n" opt in. 1 = ready, 0 = off, -1 =
 * incompatible. No hook or firmware memory is written by this function. */
int zvt_prepare(ZvtState *state, const ZvtHost *host, const char *config, uint32_t bytes);
