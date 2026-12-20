/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Shared ABI between libzvc_preload.so (zoom_lever_loader.c) and zvc_zoom_lever.bin.
 *
 * Adapted from nolan2628/ZVE10-Plugin (GPLv3) for ZV-E10 Custom LUT (FW 2.03).
 */
#pragma once

#include <stdint.h>

enum {
    ZVL_ABI          = 1u,
    ZVL_MAGIC        = 0x4C5A565Au, /* "ZVZL" */
    ZVL_BRIDGE_READY = 0x314C565Au, /* "ZVL1" */
    ZVL_CAVE_OFFSET  = 0x1300u,     /* Native cave offset inside lv_base (after ZVT) */
    ZVL_LIMIT        = 98304u,      /* 96 KiB max module code + rodata */
    ZVL_STATE_BYTES  = 16384u,      /* Host-allocated RW state buffer */
};

/* Selectable W / T zoom lever functions. */
typedef enum {
    ZVL_FUNC_STOCK           = 0,  /* Native zoom */
    ZVL_FUNC_MODE_DIAL       = 1,  /* Virtual Mode Dial (P/A/S/M/1/2/3/AUTO) */
    ZVL_FUNC_DISABLE         = 2,  /* Suppress zoom lever */
    ZVL_FUNC_EXP_FOCUS       = 3,  /* Focus Magnifier (0x1D) */
    ZVL_FUNC_WB              = 4,  /* White Balance (0x0B) */
    ZVL_FUNC_AEL             = 5,  /* AEL Toggle (0x13) */
    ZVL_FUNC_AF_MF           = 6,  /* AF/MF Toggle (0x18) */
    ZVL_FUNC_PEAKING         = 7,  /* Peaking Display (0xA9) */
    ZVL_FUNC_ZEBRA           = 8,  /* Zebra Display (0xA8) */
    ZVL_FUNC_ISO             = 9,  /* ISO Sensitivity (0x08) */
    ZVL_FUNC_EXP_COMP        = 10, /* Exposure Comp. (0x01) */
    ZVL_FUNC_METERING        = 11, /* Metering Mode (0x09) */
    ZVL_FUNC_DRIVE_MODE      = 12, /* Drive Mode (0x02) */
    ZVL_FUNC_CREATIVE_STYLE  = 13, /* Creative Style (0x0D) — chains with Custom Key LUT */
    ZVL_FUNC_PICTURE_PROFILE = 14, /* Picture Profile (0x61) */
    ZVL_FUNC_FOCUS_MODE      = 15, /* Focus Mode (0x04) */
    ZVL_FUNC_FOCUS_AREA      = 16, /* Focus Area (0x05) */
    ZVL_FUNC_FACE_DETECT     = 17, /* Face/Smile Detect (0x07) */
    ZVL_FUNC_LOCK_ON_AF      = 18, /* Lock-on AF / Object Tracking (0x16) */
    ZVL_FUNC_COUNT           = 19,
} ZvlFunc;

enum { ZVL_SPEED_NORMAL, ZVL_SPEED_FAST, ZVL_SPEED_SLOW, ZVL_SPEED_COUNT };

/* Persisted configuration stored in /setting/zvc/zoom_dial.cfg (32 bytes, CRC32-checked). */
#define ZVL_CFG_MAGIC   0x434C565Au /* "ZVLC" */
#define ZVL_CFG_VERSION 1u
#define ZVL_VSLOT_COUNT 2u

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint8_t  w_func;
    uint8_t  t_func;
    uint8_t  dial_reverse;       /* 0: W=CCW/T=CW, 1: W=CW/T=CCW */
    uint8_t  bk_written_mask;    /* bit 0: C4 written, bit 1: Focus Hold written (reserved) */
    uint8_t  bk_orig[ZVL_VSLOT_COUNT * 2];    /* [slot*2 + 0]=Still, [slot*2 + 1]=Movie */
    uint8_t  bk_applied[ZVL_VSLOT_COUNT * 2]; /* Last values written by plugin (to detect user edits) */
    uint8_t  lever_disabled; /* v1 reserved bytes, zero preserves legacy behavior */
    uint8_t  settle_speed;
    uint8_t  rotation_speed;
    uint8_t  reserved[5];
    uint32_t crc32;
} ZvlConfig;

_Static_assert(__builtin_offsetof(ZvlConfig, lever_disabled) == 20u &&
               __builtin_offsetof(ZvlConfig, rotation_speed) == 22u &&
               __builtin_offsetof(ZvlConfig, crc32) == 28u, "v1 config offsets");

static inline void zvl_normalize_options(ZvlConfig *c)
{
    c->lever_disabled = c->lever_disabled == 1u;
    if (c->rotation_speed >= ZVL_SPEED_COUNT) c->rotation_speed = ZVL_SPEED_NORMAL;
    if (c->settle_speed >= ZVL_SPEED_COUNT) c->settle_speed = ZVL_SPEED_NORMAL;
}

_Static_assert(sizeof(ZvlConfig) == 32u, "ZvlConfig ABI size");

/* Sony 24-byte _InfraInputEvent structure. */
typedef struct {
    uint32_t w0;
    uint32_t w1;
    uint32_t w2;
    uint32_t w3;
    uint32_t w4;
    uint32_t w5;
} ZvlInfraEvent;

/* Framed image header for zvc_zoom_lever.bin (on-disk layout). */
typedef struct {
    uint32_t magic;
    uint32_t abi;
    uint32_t size;          /* bytes after header.crc (table + code) */
    uint32_t crc;
    uint32_t entry_init;    /* int zvl_init(const ZvlHost *host, const ZvlConfig *cfg) */
    uint32_t entry_config;  /* int zvl_apply_config(const ZvlConfig *cfg, ZvlConfig *out_cfg) */
    uint32_t entry_snd;     /* int zvl_on_snd(int (*real_fn)(ZvlInfraEvent *), ZvlInfraEvent *ev) */
    uint32_t entry_cb;      /* int zvl_on_cb(int (*real_fn)(int, ZvlInfraEvent *), int dev, ZvlInfraEvent *ev) */
    uint32_t entry_create;  /* void *zvl_on_create(void *(*real_fn)(void *, unsigned long, unsigned char), void *self, unsigned long ev_id, unsigned char flag) */
    uint32_t entry_func_name; /* const char *zvl_func_name(uint32_t func, int lang) */
    uint32_t slot_state;    /* offset of state pointer slot inside RX code */
} ZvlImageHeader;

/* Runtime host info passed from libzvc_preload.so to zvl_init(). */
typedef struct {
    uint32_t abi;
    uint32_t bytes;
    uint32_t libobj_base;
    uint32_t view_base;
    uint32_t libbackup_base;
    void    *state;
    uint32_t state_bytes;
    int    (*save_config)(const ZvlConfig *cfg);
} ZvlHost;

/* Lock-free bridge published in libzvc_preload.so .bss for LD_PRELOAD input shims.
 * Zero pointers mean dormant pass-through to stock libObj.so. */
typedef struct {
    uint32_t on_snd;
    uint32_t on_cb;
    uint32_t on_create;
    uint32_t ready;
    uint32_t create_gate; /* Thumb adapter for the shared touch gate */
} ZvlBridge;
