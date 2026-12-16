/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Circular layout geometry for the virtual mode dial (zero libm).
 * Adapted from nolan2628/ZVE10-Plugin (include/zvp_mode_dial_layout.h, GPLv3).
 */
#pragma once

#include "zl_dial.h"

typedef struct {
    int32_t x;
    int32_t y;
} ZvlPoint;

typedef struct {
    bool     present;
    bool     writable;
    bool     selected;
    bool     active;
    int32_t  angle_mdeg;
    ZvlPoint label;
    ZvlPoint marker;
} ZvlDialMark;

typedef struct {
    ZvlPoint    center;
    int32_t     radius;
    int32_t     rotation_mdeg;
    int32_t     step_mdeg;
    ZvlDialMark modes[ZVL_DIAL_MODE_COUNT];
} ZvlDialLayout;

int32_t zvl_dial_round(double v);
void    zvl_dial_sin_cos(int32_t angle_mdeg, double *out_sin, double *out_cos);
bool    zvl_dial_layout(const ZvlDial *dial, uint64_t now_ms,
                        int32_t width, int32_t height, ZvlDialLayout *layout);
