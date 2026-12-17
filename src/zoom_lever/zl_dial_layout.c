/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Circular layout geometry for the virtual mode dial (zero libm).
 * Adapted from nolan2628/ZVE10-Plugin (src/zvp_mode_dial_layout.c, GPLv3).
 */
#include "zl_dial_layout.h"

int32_t zvl_dial_round(double v)
{
    return v >= 0.0 ? (int32_t)(v + 0.5) : (int32_t)(v - 0.5);
}

void zvl_dial_sin_cos(int32_t angle_mdeg, double *out_sin, double *out_cos)
{
    int32_t a = angle_mdeg % 360000;
    if (a < 0) a += 360000;
    int32_t quadrant = a / 90000;
    int32_t local = a % 90000;
    bool swap = local > 45000;
    if (swap) local = 90000 - local;

    double x = (double)local * (3.14159265358979323846 / 180000.0);
    double x2 = x * x;
    double s = x, c = 1.0, ts = x, tc = 1.0;
    for (int n = 1; n <= 6; ++n) {
        ts *= -x2 / (double)((2 * n) * (2 * n + 1));
        tc *= -x2 / (double)((2 * n - 1) * (2 * n));
        s += ts;
        c += tc;
    }
    if (swap) {
        double t = s;
        s = c;
        c = t;
    }
    switch (quadrant) {
    case 0: *out_sin = s;  *out_cos = c;  break;
    case 1: *out_sin = c;  *out_cos = -s; break;
    case 2: *out_sin = -s; *out_cos = -c; break;
    default:*out_sin = -c; *out_cos = s;  break;
    }
}

static ZvlPoint rounded_point(ZvlPoint center, int32_t radius, double x, double y)
{
    return (ZvlPoint){
        .x = center.x + zvl_dial_round((double)radius * x),
        .y = center.y + zvl_dial_round((double)radius * y),
    };
}

bool zvl_dial_layout(const ZvlDial *dial, uint64_t now_ms,
                     int32_t width, int32_t height, ZvlDialLayout *layout)
{
    for (unsigned i = 0; i < sizeof(*layout); ++i)
        ((uint8_t *)layout)[i] = 0;
    if (dial->phase == ZVL_DIAL_HIDDEN || width <= 0 || height <= 0)
        return false;

    int32_t shorter = width < height ? width : height;
    layout->center = (ZvlPoint){ width / 2, height / 2 };
    layout->radius = shorter * 11 / 40; /* 132 px on 640x480 */

    int32_t angle = zvl_dial_rotation(dial, now_ms);
    int32_t step = ZVL_DIAL_STEP_MDEG;
    layout->rotation_mdeg = angle;
    layout->step_mdeg = step;
    for (unsigned mode = 0; mode < ZVL_DIAL_MODE_COUNT; ++mode) {
        ZvlDialMark *mark = &layout->modes[mode];
        double x, y;
        zvl_dial_sin_cos(angle, &x, &y);
        y = -y;
        mark->present = true;
        mark->writable = (dial->writable & ZVL_DIAL_MODE_BIT(mode)) != 0;
        mark->selected = mark->writable && mode == (unsigned)dial->candidate;
        mark->active = mode == (unsigned)dial->actual;
        mark->angle_mdeg = angle;
        mark->label = rounded_point(layout->center, layout->radius * 70 / 100, x, y);
        mark->marker = rounded_point(layout->center, layout->radius * 43 / 100, x, y);
        angle -= step;
    }
    return true;
}
