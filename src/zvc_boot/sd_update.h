#pragma once

#include "../lut_view/lv_state.h"

#define ZVC_UI_ABI 0x5a55493au

/* Boot publishes these pointers while the UI process is stopped. */
typedef struct {
    u32 abi, view_base, libobj_base, da_ctx, sd_row, stock_enter;
    u32 lang_mode;   /* libobj + 0x15ED0D: LkmLanguageIF::GetMode */
    u32 shortcut_row, manage_row;
    u32 stock_set_root, stock_menu_redraw;
    u32 lcd_boot_ready;
} ZvcUiBinding;

_Static_assert(sizeof(ZvcUiBinding) == 48, "preload UI binding ABI");

__attribute__((visibility("hidden"))) extern ZvcUiBinding zvc_ui_binding;
__attribute__((visibility("hidden"))) extern LvState g_lv;
__attribute__((visibility("hidden"))) const char *zvc_sd_lang_text(u32 id);
const char *zvc_current_pack_label(void);
int lv_before_enter(u32 menu, u32 leaf, u32 ctx);
int lv_save_config(u32 sel, const LvState *state);
void lv_sync_da_menu_sel(u32 sel);
int lv_open_lcd(void);
__attribute__((visibility("hidden"))) int zvc_sd_read_lcd_level(void);
void zvc_lcd_start_after_ui(void);
