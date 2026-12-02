#pragma once

#include "../lut_view/lv_state.h"

#define ZVC_SD_ABI 0x53445535u

/* Boot publishes these pointers while the UI process is stopped. */
typedef struct {
    u32 abi, view_base, da_ctx, sd_row, state;
    u32 enter, label_direct, save_config;
    u32 lang_mode;   /* libobj + 0x15ED0D: LkmLanguageIF::GetMode */
} ZvcSdBinding;
