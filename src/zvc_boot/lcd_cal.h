#pragma once

#include <stdint.h>

enum {
    ZVC_LCD_LEVELS = 6,
    ZVC_LCD_ALL = ZVC_LCD_LEVELS,
    ZVC_LCD_POINTS = 33,
    ZVC_LCD_FILE_BYTES = 60,
};

enum ZvcLcdControl {
    ZVC_LCD_TEMPERATURE, ZVC_LCD_TINT, ZVC_LCD_SATURATION, ZVC_LCD_CONTRAST,
    ZVC_LCD_GAMMA, ZVC_LCD_RED, ZVC_LCD_GREEN, ZVC_LCD_BLUE, ZVC_LCD_CONTROLS,
};

enum ZvcLcdPreset {
    ZVC_LCD_FACTORY, ZVC_LCD_CLEAR, ZVC_LCD_WARM, ZVC_LCD_OUTDOOR, ZVC_LCD_PRESETS,
};

typedef struct {
    int8_t value[ZVC_LCD_CONTROLS];
} ZvcLcdProfile;

typedef struct {
    uint8_t enabled;
    ZvcLcdProfile profile[ZVC_LCD_LEVELS];
    uint8_t active;
} ZvcLcdSettings;

typedef struct {
    int16_t matrix[3][3];
    uint16_t curve[3][ZVC_LCD_POINTS];
} ZvcLcdTables;

/* Reset the six profiles while preserving the user's master switch. */
void zvc_lcd_reset(ZvcLcdSettings *settings);
int zvc_lcd_preset(ZvcLcdSettings *settings, unsigned preset, unsigned target);
int zvc_lcd_sync(ZvcLcdSettings *settings, unsigned source);
int zvc_lcd_render(const ZvcLcdProfile *profile, ZvcLcdTables *tables);

/* lcd_cal.bin wire format. Decoding failure clears the switch and profiles. */
int zvc_lcd_decode(ZvcLcdSettings *settings, const uint8_t *bytes, unsigned size);
int zvc_lcd_encode(const ZvcLcdSettings *settings, uint8_t bytes[ZVC_LCD_FILE_BYTES]);
int zvc_lcd_load_file(ZvcLcdSettings *settings);
int zvc_lcd_save_file(const ZvcLcdSettings *settings);

/* Preview is best effort on the UI thread; the monitor owns deferred work. */
void zvc_lcd_stop_preview(void);
const ZvcLcdSettings *zvc_lcd_settings(void);
int zvc_lcd_refresh(void);
__attribute__((visibility("hidden"))) int zvc_lcd_commit(const ZvcLcdSettings *next);
int zvc_lcd_commit_at_level(const ZvcLcdSettings *next, int level);
void zvc_lcd_preset_result(unsigned preset, unsigned target, int native_level, int rc);
void zvc_lcd_preset_attempt(unsigned preset, unsigned target);
void zvc_lcd_monitor_note(const char *stage, int detail);
__attribute__((visibility("hidden"))) int zvc_lcd_preview(const ZvcLcdSettings *draft);
int zvc_lcd_wants_boot_restore(void);
void zvc_lcd_boot_restore(const volatile uint32_t *ready);
void zvc_lcd_monitor(const volatile uint32_t *ready, int (*read_level)(void));
__attribute__((visibility("hidden"))) unsigned zvc_lcd_current_level(void);
void zvc_lcd_set_editing(int active);
void zvc_lcd_observe_level(unsigned level);
__attribute__((visibility("hidden"))) void zvc_lcd_note_view_open(uint32_t view_id);
void zvc_lcd_view_stage(unsigned stage);
__attribute__((visibility("hidden"))) void zvc_lcd_view_values(const char *label, const uint32_t *values, unsigned count);
enum {
    ZVC_LCD_NO_MODEL = -20,
    ZVC_LCD_QUERY_FAILED = -21,
    ZVC_LCD_NO_PARAM = -22,
    ZVC_LCD_BAD_VALUE = -23,
};
