#ifndef ZVC_FOCUS_BRACKET_H
#define ZVC_FOCUS_BRACKET_H

#include <stdint.h>

/* Focus Bracketing modes:
 *   0 = Auto A->B (Step): step by step_width from Near A until Far B
 *   1 = Auto A->B (Shots): evenly distribute N shots from Near A to Far B
 *   2 = Manual (to Inf): step_width + shots + order, auto-stops at Infinity
 */
#define ZVC_FB_MODE_AB_STEP     0u
#define ZVC_FB_MODE_AB_FIXED    1u
#define ZVC_FB_MODE_MANUAL      2u
#define ZVC_FB_MODE_COUNT       3u

#define ZVC_FB_FD_INF           65536000u /* 0x03E80000 = Sony ZV-E10 Infinity sentinel */

#define ZVC_FB_SHOTS_OPT_COUNT  12u
#define ZVC_FB_INTV_OPT_COUNT   4u

typedef struct {
    uint32_t mode;          /* 0=A->B Step, 1=A->B Shots, 2=Manual */
    uint32_t ab_step_width; /* 1..10 for A->B Step mode */
    uint32_t ab_shots_idx;  /* shots index for A->B Shots mode */
    uint32_t man_step_width;/* 1..10 for Manual mode */
    uint32_t man_shots_idx; /* shots index for Manual mode */
    uint32_t order;         /* 0 = 0->+, 1 = 0->- ->+ (Manual mode only) */
    uint32_t interval_idx;  /* 0=Shortest, 1=1s, 2=2s, 3=5s */
    uint32_t ael_lock;      /* 0=Off, 1=On (default 1) */
    uint32_t return_origin; /* 0=Off (default, 0s AF restore), 1=On (fast FocusDrive return) */
    uint32_t fd_a;          /* Near point A focus distance in mm (0 = unset) */
    uint32_t fd_b;          /* Far  point B focus distance in mm (0 = unset, >=INF = Infinity) */
} ZvcFbConfig;

ZvcFbConfig *zvc_fb_config(void);
uint32_t     zvc_fb_cur_step_width(void);
void         zvc_fb_set_cur_step_width(uint32_t w);
uint32_t     zvc_fb_cur_shots_idx(void);
void         zvc_fb_set_cur_shots_idx(uint32_t idx);
void         zvc_fb_save_cfg(void);
uint32_t zvc_fb_shots_value(uint32_t idx);
uint32_t zvc_fb_interval_sec(uint32_t idx);
int      zvc_fb_has_valid_ab(void);
uint32_t zvc_fb_estimate_ab_shots(uint32_t fd_a, uint32_t fd_b, uint32_t step_width);
char    *zvc_fb_format_dist(char *p, uint32_t mm, int ascii_inf);
int      zvc_fb_is_armed(void);
int      zvc_fb_start(uint32_t libobj_base, uint32_t view_base);
int      zvc_fb_start_ab_picker(uint32_t libobj_base, uint32_t view_base);
void     zvc_fb_ensure_ev_hook(uint32_t libobj_base, uint32_t view_base);
void     zvc_fb_kick_to_rec(uint32_t libobj_base, uint32_t view_base);
void     zvc_fb_cancel(void);

#endif
