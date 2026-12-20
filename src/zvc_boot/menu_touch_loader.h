/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdint.h>

#define ZVC_ZOOM_OPT_COUNT 60u

#ifdef ZVC_MENU_TOUCH
int zvc_touch_gate_ready(void);
void zvc_select_dial_gate(uint32_t gate);
int zvc_menu_touch_enabled(void);
int zvc_menu_touch_set(int enable);
void zvc_menu_touch_on_boot(void);
void zvc_menu_touch_on_redraw(uint32_t menu);
void zvc_menu_touch_on_exit(uint32_t menu);
uint32_t zvc_zoom_lever_get(int is_w);
int zvc_zoom_lever_set(int is_w, uint32_t idx);
uint32_t zvc_zoom_lever_res_id(uint32_t idx);
#else
static inline int zvc_menu_touch_enabled(void) { return 0; }
static inline int zvc_menu_touch_set(int enable) { (void)enable; return -1; }
static inline void zvc_menu_touch_on_redraw(uint32_t menu) { (void)menu; }
static inline void zvc_menu_touch_on_exit(uint32_t menu) { (void)menu; }
static inline uint32_t zvc_zoom_lever_get(int is_w) { (void)is_w; return 0; }
static inline int zvc_zoom_lever_set(int is_w, uint32_t idx) { (void)is_w; (void)idx; return -1; }
static inline uint32_t zvc_zoom_lever_res_id(uint32_t idx) { (void)idx; return 0; }
#endif
