#pragma once
#include "../zvc_boot/lcd_cal.h"

#define LCD_UI_MAGIC 0x4955565au /* ZVUI */
#define LCD_UI_ABI 1u
#define LCD_UI_LIMIT 32768u
#define LCD_UI_STATE_BYTES 2048u

enum { LCD_UI_LAYOUT, LCD_UI_LABELS, LCD_UI_FOCUS, LCD_UI_VALUE, LCD_UI_RESTORE, LCD_UI_FIRST_FRAME, LCD_UI_BACKLIGHT };

typedef struct {
    uint32_t abi, bytes, view_base, libobj_base;
    const char *(*lang)(uint32_t);
    int (*preview)(const ZvcLcdSettings *);
    int (*commit)(const ZvcLcdSettings *);
    unsigned (*current_level)(void);
    void (*log)(const char *, const uint32_t *, unsigned);
    int (*read_file)(const char *, uint8_t *, uint32_t);
} ZvcLcdUiHost;

typedef struct {
    uint32_t view, focus, level;
    const int8_t *values;
} ZvcLcdUiFrame;

typedef void (*ZvcLcdUiEntry)(const ZvcLcdUiHost *, void *,
                             const ZvcLcdUiFrame *, unsigned, unsigned);

void zvc_lcd_ui_render(const ZvcLcdUiHost *, void *, const ZvcLcdUiFrame *, unsigned, unsigned);
ZvcLcdUiEntry zvc_lcd_ui_reload(void);

#ifdef ZVC_LCD_ICONS
void zvc_lcd_icons_update(const ZvcLcdUiHost *, uint32_t);
int zvc_lcd_icons_first_frame(const ZvcLcdUiHost *host, uint32_t view);
int zvc_lcd_icons_first_frame_lut(const ZvcLcdUiHost *host, uint32_t view,
                                  uint32_t fingerprint, uint32_t num_slots,
                                  const char (*look_ids)[32]);
#endif
