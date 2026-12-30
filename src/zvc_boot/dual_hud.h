#pragma once
#include <stdint.h>

void zvc_dual_hud_init(uint32_t libobj_base, uint32_t view_base);
int  zvc_dual_hud_enabled(void);
int  zvc_dual_hud_hooks_active(void);
int  zvc_dual_hud_set_enabled(int enable);
