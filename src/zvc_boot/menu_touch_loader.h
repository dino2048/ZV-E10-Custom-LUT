/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdint.h>

#ifdef ZVC_MENU_TOUCH
int zvc_menu_touch_enabled(void);
int zvc_menu_touch_set(int enable);
void zvc_menu_touch_on_boot(void);
void zvc_menu_touch_on_redraw(uint32_t menu);
void zvc_menu_touch_on_exit(uint32_t menu);
#else
static inline int zvc_menu_touch_enabled(void) { return 0; }
static inline int zvc_menu_touch_set(int enable) { (void)enable; return -1; }
static inline void zvc_menu_touch_on_redraw(uint32_t menu) { (void)menu; }
static inline void zvc_menu_touch_on_exit(uint32_t menu) { (void)menu; }
#endif
