#pragma once

/* Current UI language, as returned by LkmLanguageIF::GetMode() in libObj.so.
 * Both 2.02 and 2.03 use libobj + 0x15ED0C; only the two Chinese modes show
 * Chinese labels, every other language falls back to plain ASCII English. */
#define ZVC_LANG_ZH_CN 7
#define ZVC_LANG_ZH_TW 8

/* Unified UI string IDs served from libzvc_preload.so (zvc_sd_lang_text). */
enum {
    ZVC_TXT_HIGHLIGHTS = 0,
    ZVC_TXT_FADE       = 1,
    ZVC_TXT_STRENGTH   = 2,
    ZVC_TXT_MENU_SD    = 3,
    ZVC_TXT_MENU_LUT   = 4,
    ZVC_TXT_NEEDS_24   = 5,
    ZVC_TXT_GRID_FULL  = 6,
    ZVC_TXT_SD_TITLE   = 7,
    ZVC_TXT_NO_BUNDLE  = 8,
    ZVC_TXT_CANCEL     = 9,
    ZVC_TXT_LUT_SHORTCUT = 10,
    ZVC_TXT_KEY_LUT_ON   = 11,
    ZVC_TXT_COUNT        = 12
};

static inline const char *zvc_lang_pick(int mode, const char *zh_cn,
                                        const char *zh_tw, const char *en)
{
    return mode == ZVC_LANG_ZH_CN ? zh_cn :
           mode == ZVC_LANG_ZH_TW ? zh_tw : en;
}
