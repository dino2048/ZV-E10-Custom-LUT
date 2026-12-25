#ifndef ZVC_OSD_HUD_H
#define ZVC_OSD_HUD_H

#include <stdint.h>

/* Lightweight zero-LVGL synchronous OSD HUD overlay for ZV-E10 (FW 2.02 & 2.03).
 * Hooks libObj.so vdf_if_port_send_update (+0x6fb28c) and draws a compact
 * translucent dark pill right-of-center directly into the live RGBA4444/RGBA8888
 * OSD buffer right before VPH flip -> 0% flicker, 0% residue.
 *
 * Text inside '<...>' is highlighted in warm Sony amber and blinks when blink_dim
 * toggles between 0 (bright) and 1 (dim). The '<' and '>' markers are not drawn.
 */
int  zvc_osd_hud_install(uint32_t libobj_base, uint32_t view_base);
void zvc_osd_hud_set_liveview(int in_liveview);
int  zvc_osd_hud_is_liveview(void);
void zvc_osd_hud_set_text(const char *text);
void zvc_osd_hud_set_text_ex(const char *text, int blink_dim);
void zvc_osd_hud_set_de24_watch(int enable);
void zvc_osd_hud_set_pb_text(const char *text);
int  zvc_osd_hud_pb_layout_mode(void);
void zvc_osd_hud_clear(void);

#endif
