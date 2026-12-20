/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <stdint.h>
#include "../zoom_lever/zoom_lever.h"

/* Legacy split mappings remain active until a function is explicitly chosen. */
enum { ZL_FUNCTION = 100, ZL_LEGACY, ZL_DIRECTION, ZL_CONFIRM = 105, ZL_ROTATION = 109 };

static inline uint8_t zvc_zoom_selected(const ZvlConfig *cfg)
{
    if (cfg->lever_disabled) return ZVL_FUNC_DISABLE;
    return cfg->w_func == cfg->t_func ? cfg->w_func : ZL_LEGACY;
}

static inline void zvc_zoom_assign(ZvlConfig *cfg, uint8_t func)
{
    cfg->w_func = cfg->t_func = func;
    cfg->lever_disabled = 0;
}

#ifdef ZVC_ZOOM_LEVER
extern ZvlBridge zvc_zoom_bridge;
void             zvc_zoom_lever_on_boot(void);
const ZvlConfig *zvc_zoom_lever_config(void);
const char      *zvc_zoom_lever_func_name(uint8_t func, int lang);
int              zvc_zoom_lever_set_func(uint8_t func);
int              zvc_zoom_lever_cycle_option(uint8_t option);
#else
static inline void zvc_zoom_lever_on_boot(void) {}
#endif
