/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <stdint.h>
#include "../zoom_lever/zoom_lever.h"

#ifdef ZVC_ZOOM_LEVER
extern ZvlBridge zvc_zoom_bridge;
void             zvc_zoom_lever_on_boot(void);
const ZvlConfig *zvc_zoom_lever_config(void);
const char      *zvc_zoom_lever_func_name(uint8_t func, int lang);
int              zvc_zoom_lever_set_func(int is_w, uint8_t func);
enum { ZL_DIRECTION = 102, ZL_DISABLE = 105, ZL_CONFIRM = 108, ZL_ROTATION = 112 };
int              zvc_zoom_lever_cycle_option(uint8_t option);
#else
static inline void zvc_zoom_lever_on_boot(void) {}
#endif
