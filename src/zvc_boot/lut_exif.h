#ifndef ZVC_LUT_EXIF_H
#define ZVC_LUT_EXIF_H

#include <stdint.h>

/* In-place EXIF UserComment (0x9286, 64B pre-allocated Sony slot) writer for
 * ZV-E10 .JPG & .ARW files + Playback Histogram-mode LUT HUD display.
 *
 * - Zero file size change, zero MakerNote / pixel offset shift.
 * - Hooks Fsys_Open via RW GOT in libObj.so & libmpr.so (0 hardcoded GOT offsets).
 * - Hooks ACT_IconCreativeStylePb::WidgetUpdateSync (viewUnified2.so +0x81f8f8,
 *   identical on FW 2.02 & 2.03) so Playback LUT HUD appears ONLY on the
 *   Histogram Detailed Info screen where Sony natively shows Creative Style.
 */
void zvc_lut_exif_init(uint32_t libobj_base, uint32_t view_base);
int  zvc_lut_exif_enabled(void);
int  zvc_lut_exif_set_enabled(int enabled);
uint32_t zvc_lut_exif_photo_seq(void);
int  zvc_lut_exif_hook_ready(void);
uint32_t zvc_lut_exif_drop_count(void);

#endif
