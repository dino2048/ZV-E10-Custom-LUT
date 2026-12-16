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
int              zvc_zoom_lever_toggle_dir(void);
#else
static inline void zvc_zoom_lever_on_boot(void) {}
#endif
