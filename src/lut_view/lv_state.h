/* Boot, view and settings-menu share the same committed catalog. */
#pragma once

#include "../fl4_kmod/dyn_look.h"

typedef uint32_t u32;
typedef int32_t i32;

#define LUT_MAGIC 0x4C555432u /* LUT2 */
#define NUM_SLOTS (ZVC_VISIBLE_LOOKS + 1u)

typedef struct {
    u32 magic, active, confirmed;
    u32 saved_sel, preview_sel, num_slots, names_saved;
    u32 adj_page;
    int32_t last_error;
    u32 orig_rows[NUM_SLOTS][5];
    ZvcLookAdjust adjust[NUM_SLOTS], saved_adjust[NUM_SLOTS];
    char look_ids[NUM_SLOTS][ZVC_LOOK_ID_BYTES];
    char look_names[NUM_SLOTS][32];
    char strength_tile[8];
    u32 strength_widget, strength_position[2], strength_scale[2], strength_alpha, strength_style;
    int8_t sharpness[NUM_SLOTS], saved_sharpness[NUM_SLOTS];
    u32 strength_text_position[2], strength_text_size[2];
    i32 preview_error, native_sharpness;
    uint8_t saved_child_count[NUM_SLOTS];
    uint8_t shortcut_enabled;
    u32 look_crc[NUM_SLOTS];
    u32 pack_fingerprint;
} LvState;

_Static_assert(NUM_SLOTS == 19 && ZVC_VISIBLE_LOOKS <= MAX_DYN_LOOKS, "native row limit");
_Static_assert(offsetof(LvState, orig_rows) == 36, "UI row snapshot offset");
_Static_assert(offsetof(LvState, shortcut_enabled) == 1979, "shortcut state offset");
_Static_assert(sizeof(LvState) == 2060, "UI state ABI");
