/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifdef ZVC_MENU_TOUCH
#include "menu_touch_loader.h"
#include "pack_store.h"
#include "sd_update.h"
#include "../menu_touch/menu_touch.h"
#include "../lut_view/zvc_lang.h"

#define TOUCH_CFG_PATH ZVC_SETTINGS "/menu_touch.cfg"
#define ZOOM_CFG_PATH  ZVC_SETTINGS "/zoom_lever.cfg"
#define TOUCH_BIN_PATH ZVC_SETTINGS "/zvc_menu_touch.bin"

__attribute__((used)) ZvtBridge zvc_touch_bridge;

static uint32_t touch_menu;
/* Modal dialogs can hide the menu from the widget lookup. Consult
 * the current owner rather than retaining a menu across view exits. */
static int live_touch_menu(void *unused, ZvtMenu *snapshot)
{
    (void)unused;
    snapshot->menu = (void *)(uintptr_t)__atomic_load_n(&touch_menu, __ATOMIC_ACQUIRE);
    return snapshot->menu != 0;
}

static int touch_cfg_loaded;
static int touch_cfg_on;
static int zoom_cfg_loaded;
static uint32_t zoom_w_idx, zoom_t_idx;
static uint32_t touch_loaded, touch_loading;
static void *touch_code;
static uint32_t touch_press_entry, touch_release_entry, touch_create_entry, touch_spinal_entry, touch_mfm_entry, touch_zoom_ratio_entry;
static uint8_t touch_state_buf[768] __attribute__((aligned(8)));

/* Firmware-verified 0x150Axxxx low-16-bit FuncEvent codes (ZV-E10 2.02 & 2.03).
 * Closed via viewUnified2.so 0x72C9C0 (UI->Backup tbh) + t_c4 (0xD55E0C) + real HW:
 *   0xED -> 0x150A23B2 (PASM Shoot Mode, verified via MOVIE key 0x010709A7),
 *   0x75 -> 0x150A1352 (Silent Shooting, verified via C1 key 0x01070C71).
 * 0 = Stock Zoom, 1 = Disable (shooting only; Playback auto-passes through).
 * Bit 0 (| 1u) marks entries whose t_c4 ev_release != 0x150A0000 (paired +1 release). */
static const uint16_t zoom_ev_lo[ZVC_ZOOM_OPT_COUNT] = {
    /* P1: Core */
    0x0000u, 0x0001u, 0x23b2u, 0x0172u, 0x0122u, 0x0152u,
    /* P2: Exposure & Metering */
    0x00b2u, 0x1212u, 0x0132u, 0x01d3u, 0x01f3u, 0x19c2u,
    /* P3: Focus Core */
    0x00e2u, 0x00f2u, 0x1dd2u, 0x0282u, 0x0223u, 0x17e3u,
    /* P4: Face/Eye & Movie AF */
    0x10f2u, 0x2272u, 0x2282u, 0x0292u, 0x0aa3u, 0x0c02u,
    /* P5: Drive, Shutter & SteadyShot */
    0x00c2u, 0x1352u, 0x14b2u, 0x0e02u, 0x16c2u, 0x1ec2u,
    /* P6: Color & Skin */
    0x1562u, 0x0512u, 0x1e12u, 0x0162u, 0x10e2u, 0x0182u,
    /* P7: Peaking, Zebra & Grid */
    0x18b2u, 0x0e52u, 0x0e62u, 0x18a2u, 0x0e22u, 0x0e32u,
    /* P8: Monitor & Display Assist */
    0x0c62u, 0x1122u, 0x1222u, 0x18c2u, 0x1332u, 0x18e2u,
    /* P9: Quality, Aspect & Flash */
    0x1862u, 0x1872u, 0x0192u, 0x0522u, 0x00d2u, 0x0142u,
    /* P10: Movie, Audio & Tools */
    0x0042u, 0x12f2u, 0x0e12u, 0x01b2u, 0x0a82u, 0x1fd2u,
};

/* Official Sony 32-bit string resource IDs from CautionConfig.so (FW 2.02 & 2.03).
 * Passed to GEN_Label::setText(uint32_t) so all 35+ camera languages render Sony's
 * exact official menu text. 0 = custom label served by zvc_sd_lang_text(). */
static const uint32_t zoom_res_id[ZVC_ZOOM_OPT_COUNT] = {
    /* P1: Core */
    0x00000000u, 0x00000000u, 0x0204e292u, 0x0204e0e7u, 0x0204e43bu, 0x0204e43fu,
    /* P2: Exposure & Metering */
    0x0204e0e6u, 0x021bac9cu, 0x0204e444u, 0x0204e076u, 0x00000000u, 0x021ba76bu,
    /* P3: Focus Core */
    0x021bb74eu, 0x0204e350u, 0x021ba8a1u, 0x0204e4ddu, 0x0204e4b2u, 0x021bb547u,
    /* P4: Face/Eye & Movie AF */
    0x021ba74eu, 0x021bbb0eu, 0x021bbb26u, 0x0204e798u, 0x021ba8d9u, 0x0204e692u,
    /* P5: Drive, Shutter & SteadyShot */
    0x0204e441u, 0x021bbb5eu, 0x021bb1f3u, 0x0204e0f9u, 0x0204e07cu, 0x021bab20u,
    /* P6: Color & Skin */
    0x021bae6eu, 0x0204e362u, 0x021ba1fau, 0x0204e443u, 0x021bae09u, 0x0204e38cu,
    /* P7: Peaking, Zebra & Grid */
    0x021badf2u, 0x0204e355u, 0x0204e356u, 0x021bb471u, 0x021bb482u, 0x0204e0f3u,
    /* P8: Monitor & Display Assist */
    0x0204e125u, 0x021bbbb5u, 0x021baa3fu, 0x021bac12u, 0x021bb2e9u, 0x021bb352u,
    /* P9: Quality, Aspect & Flash */
    0x021bbb17u, 0x021bbb0bu, 0x021bbb55u, 0x021bbb0cu, 0x0204e445u, 0x0204e440u,
    /* P10: Movie, Audio & Tools */
    0x00000000u, 0x021bb762u, 0x021baf2bu, 0x021bac70u, 0x021bb120u, 0x021bada0u,
};

static uint32_t zoom_idx_to_ev(uint32_t idx)
{
    if (idx >= ZVC_ZOOM_OPT_COUNT)
        return ZVT_ZOOM_STOCK;
    uint16_t lo = zoom_ev_lo[idx];
    return lo <= 1u ? (uint32_t)lo : (0x150a0000u | (uint32_t)lo);
}

uint32_t zvc_zoom_lever_res_id(uint32_t idx)
{
    return idx < ZVC_ZOOM_OPT_COUNT ? zoom_res_id[idx] : 0u;
}

static long map_rw_touch(uint32_t size)
{
    register long r0 __asm__("r0") = 0;
    register long r1 __asm__("r1") = size;
    register long r2 __asm__("r2") = 3;
    register long r3 __asm__("r3") = 0x22;
    register long r4 __asm__("r4") = -1;
    register long r5 __asm__("r5") = 0;
    register long r7 __asm__("r7") = 192;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7) : "memory");
    return r0;
}

static int read_exact_touch(long fd, void *buf, uint32_t n)
{
    uint8_t *p = buf;
    while (n) {
        long r = PACK_CALL(3, fd, p, n);
        if (r == -4)
            continue;
        if (r <= 0)
            return 0;
        p += r;
        n -= (uint32_t)r;
    }
    return 1;
}

static uint32_t find_caution_base_maps(void)
{
    long fd = PACK_CALL(5, "/proc/self/maps", 0, 0);
    if (fd < 0)
        return 0;
    char buf[512];
    uint32_t line_addr = 0, found = 0;
    int in_addr = 1, match = 0;
    static const char needle[] = "CautionConfig.so";
    for (;;) {
        long n = PACK_CALL(3, fd, buf, sizeof(buf));
        if (n <= 0)
            break;
        for (long i = 0; i < n; ++i) {
            char c = buf[i];
            if (c == '\n') {
                if (match == 16) {
                    found = line_addr;
                    goto done;
                }
                line_addr = 0;
                in_addr = 1;
                match = 0;
                continue;
            }
            if (in_addr) {
                if (c >= '0' && c <= '9')
                    line_addr = (line_addr << 4) | (uint32_t)(c - '0');
                else if (c >= 'a' && c <= 'f')
                    line_addr = (line_addr << 4) | (uint32_t)(c - 'a' + 10);
                else if (c >= 'A' && c <= 'F')
                    line_addr = (line_addr << 4) | (uint32_t)(c - 'A' + 10);
                else
                    in_addr = 0;
            } else if (match < 16) {
                if (c == needle[match])
                    ++match;
                else
                    match = (c == needle[0]) ? 1 : 0;
            }
        }
    }
done:
    PACK_CALL(6, fd, 0, 0);
    return found;
}

static int valid_entry(uint32_t off, uint32_t code_size)
{
    return (off & 1u) != 0u && off < code_size;
}

static int valid_slot(uint32_t off, uint32_t code_size)
{
    return (off & 3u) == 0u && code_size >= 4u && off <= code_size - 4u;
}

static int load_touch_module(void)
{
    if (__atomic_load_n(&touch_loaded, __ATOMIC_ACQUIRE))
        return 1;
    if (zvc_touch_bridge.ready != ZVT_BRIDGE_READY || !zvc_ui_binding.libobj_base)
        return 0;
    if (__atomic_exchange_n(&touch_loading, 1u, __ATOMIC_ACQUIRE))
        return 0;
    if (__atomic_load_n(&touch_loaded, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&touch_loading, 0u, __ATOMIC_RELEASE);
        return 1;
    }
    long fd = PACK_CALL(5, TOUCH_BIN_PATH, O_NOFOLLOW | O_NONBLOCK, 0);
    if (fd < 0) {
        __atomic_store_n(&touch_loading, 0u, __ATOMIC_RELEASE);
        return 0;
    }
    ZvtImageHeader hdr;
    if (!read_exact_touch(fd, &hdr, sizeof(hdr)) || hdr.magic != ZVT_MAGIC ||
        hdr.abi != ZVT_ABI || hdr.size < 64 || hdr.size > ZVT_LIMIT + 60) {
        PACK_CALL(6, fd, 0, 0);
        __atomic_store_n(&touch_loading, 0u, __ATOMIC_RELEASE);
        return 0;
    }
    uint32_t code_size = hdr.size - 60u;
    long mapping = map_rw_touch(code_size);
    if ((uint32_t)mapping >= (uint32_t)-4095) {
        PACK_CALL(6, fd, 0, 0);
        __atomic_store_n(&touch_loading, 0u, __ATOMIC_RELEASE);
        return 0;
    }
    uint8_t *code = (uint8_t *)mapping;
    int ok = read_exact_touch(fd, code, code_size);
    PACK_CALL(6, fd, 0, 0);
    /* Verify CRC over the 60-byte table + code body. */
    uint32_t crc = 0xffffffffu;
    const uint8_t *tbl = (const uint8_t *)&hdr.entry_prepare;
    for (uint32_t i = 0; i < 60u; ++i) {
        crc ^= tbl[i];
        for (int b = 0; b < 8; ++b)
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    for (uint32_t i = 0; i < code_size; ++i) {
        crc ^= code[i];
        for (int b = 0; b < 8; ++b)
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    crc = ~crc;
    if (!ok || crc != hdr.crc ||
        !valid_entry(hdr.entry_prepare, code_size) || !valid_entry(hdr.entry_press, code_size) ||
        !valid_entry(hdr.entry_release, code_size) || !valid_entry(hdr.entry_create_event, code_size) ||
        !valid_entry(hdr.entry_spinal_zoom, code_size) || !valid_entry(hdr.entry_mfm_handle, code_size) ||
        !valid_entry(hdr.entry_zoom_ratio, code_size) ||
        !valid_slot(hdr.slot_state, code_size) || !valid_slot(hdr.slot_resume_press, code_size) ||
        !valid_slot(hdr.slot_resume_release, code_size) || !valid_slot(hdr.slot_resume_create_event, code_size) ||
        !valid_slot(hdr.slot_resume_spinal_zoom, code_size) || !valid_slot(hdr.slot_spinal_got_off, code_size) ||
        !valid_slot(hdr.slot_resume_mfm_handle, code_size) || !valid_slot(hdr.slot_resume_zoom_ratio, code_size)) {
        PACK_CALL(91, code, code_size, 0);
        __atomic_store_n(&touch_loading, 0u, __ATOMIC_RELEASE);
        return 0;
    }
    uint32_t lib = zvc_ui_binding.libobj_base;
    uint32_t view = zvc_ui_binding.view_base;
    uint32_t menu = __atomic_load_n(&touch_menu, __ATOMIC_ACQUIRE);
    uint32_t caution = 0;
    if (menu) {
        const uint32_t *root = *(const uint32_t *const *)(uintptr_t)(menu + 0x186acu);
        if (root && *root > 0x00fab968u)
            caution = *root - 0x00fab968u;
    }
    if (!caution)
        caution = find_caution_base_maps();
    if (!view || !caution) {
        PACK_CALL(91, code, code_size, 0);
        __atomic_store_n(&touch_loading, 0u, __ATOMIC_RELEASE);
        return 0;
    }
    *(uint32_t *)(code + hdr.slot_state) = (uint32_t)(uintptr_t)touch_state_buf;
    *(uint32_t *)(code + hdr.slot_resume_press) = lib + ZVT_PRESS + ZVT_PROLOGUE + 1u;
    *(uint32_t *)(code + hdr.slot_resume_release) = lib + ZVT_RELEASE + ZVT_PROLOGUE + 1u;
    *(uint32_t *)(code + hdr.slot_resume_create_event) = lib + ZVT_CREATE_EVENT + ZVT_CREATE_EVENT_PROLOGUE + 1u;
    *(uint32_t *)(code + hdr.slot_resume_spinal_zoom) = lib + ZVT_SPINAL_ZOOM + ZVT_SPINAL_ZOOM_PROLOGUE + 1u;
    *(uint32_t *)(code + hdr.slot_spinal_got_off) = *(const uint32_t *)(uintptr_t)(lib + ZVT_SPINAL_ZOOM_GOT_OFF);
    *(uint32_t *)(code + hdr.slot_resume_mfm_handle) = lib + ZVT_MFM_HANDLE + ZVT_MFM_PROLOGUE + 1u;
    *(uint32_t *)(code + hdr.slot_resume_zoom_ratio) = lib + ZVT_ZOOM_RATIO + ZVT_ZOOM_RATIO_PROLOGUE + 1u;
    if (PACK_CALL(125, code, code_size, 5) ||
        PACK_CALL(0x0f0002, code, code + code_size, 0)) {
        PACK_CALL(91, code, code_size, 0);
        __atomic_store_n(&touch_loading, 0u, __ATOMIC_RELEASE);
        return 0;
    }
    typedef int (*PrepareFn)(void *, const ZvtHost *, const char *, uint32_t);
    uint32_t bases[4] = {view, caution, menu, (uint32_t)(uintptr_t)&zvc_touch_bridge};
    ZvtHost host = {
        ZVT_ABI, sizeof(host), 1u, 202u,
        (const uint8_t *)(uintptr_t)lib, 0x700000u,
        bases, live_touch_menu, 0
    };
    static const char opt_in[] = "menu_touch=1\n";
    for (uint32_t i = 0; i < sizeof(touch_state_buf); ++i)
        touch_state_buf[i] = 0;
    PrepareFn prep = (PrepareFn)(uintptr_t)(code + hdr.entry_prepare);
    if (prep(touch_state_buf, &host, opt_in, sizeof(opt_in) - 1) != 1) {
        PACK_CALL(91, code, code_size, 0);
        __atomic_store_n(&touch_loading, 0u, __ATOMIC_RELEASE);
        return 0;
    }
    touch_code = code;
    touch_press_entry = (uint32_t)(uintptr_t)(code + hdr.entry_press);
    touch_release_entry = (uint32_t)(uintptr_t)(code + hdr.entry_release);
    touch_create_entry = (uint32_t)(uintptr_t)(code + hdr.entry_create_event);
    touch_spinal_entry = (uint32_t)(uintptr_t)(code + hdr.entry_spinal_zoom);
    touch_mfm_entry = (uint32_t)(uintptr_t)(code + hdr.entry_mfm_handle);
    touch_zoom_ratio_entry = (uint32_t)(uintptr_t)(code + hdr.entry_zoom_ratio);
    __atomic_store_n(&touch_loaded, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&touch_loading, 0u, __ATOMIC_RELEASE);
    return 1;
}

int zvc_menu_touch_enabled(void)
{
    if (!touch_cfg_loaded) {
        uint8_t buf[16];
        int n = zvc_read_all(PACK_CALL(5, TOUCH_CFG_PATH, O_NOFOLLOW | O_NONBLOCK, 0), buf, sizeof(buf));
        /* Default to enabled when menu_touch.cfg is absent; only disable on explicit menu_touch=0. */
        touch_cfg_on = !(n == 13 && zvc_bytes_equal(buf, "menu_touch=0\n", 13));
        touch_cfg_loaded = 1;
    }
    return touch_cfg_on;
}

static void publish_touch_hooks(int enable)
{
    if (enable) {
        __atomic_store_n(&zvc_touch_bridge.press, touch_press_entry, __ATOMIC_RELEASE);
        __atomic_store_n(&zvc_touch_bridge.release, touch_release_entry, __ATOMIC_RELEASE);
        __atomic_store_n(&zvc_touch_bridge.mfm_handle, touch_mfm_entry, __ATOMIC_RELEASE);
        __atomic_store_n(&zvc_touch_bridge.zoom_ratio, touch_zoom_ratio_entry, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&zvc_touch_bridge.press, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&zvc_touch_bridge.release, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&zvc_touch_bridge.mfm_handle, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&zvc_touch_bridge.zoom_ratio, 0, __ATOMIC_RELEASE);
        /* Keep the published image pinned and reuse it when re-enabled. */
    }
}

int zvc_menu_touch_set(int enable)
{
    int want = enable ? 1 : 0;
    if (want && !load_touch_module())
        return -1;
    const char *line = want ? "menu_touch=1\n" : "menu_touch=0\n";
    if (zvc_replace_file(TOUCH_CFG_PATH, TOUCH_CFG_PATH ".tmp", line, 13))
        return -1;
    int sync_rc = zvc_sync_directory(ZVC_SETTINGS);
    /* The rename already committed the new config on disk; always publish the
     * matching runtime state so memory and disk never diverge. */
    publish_touch_hooks(want);
    touch_cfg_on = want;
    touch_cfg_loaded = 1;
    return sync_rc ? -1 : 0;
}

static void load_zoom_cfg(void)
{
    if (zoom_cfg_loaded)
        return;
    zoom_w_idx = zoom_t_idx = 0;
    uint8_t buf[16];
    int n = zvc_read_all(PACK_CALL(5, ZOOM_CFG_PATH, O_NOFOLLOW | O_NONBLOCK, 0), buf, sizeof(buf));
    if (n == 10 && buf[0] == 'w' && buf[1] == '=' && buf[4] == '\n' &&
        buf[5] == 't' && buf[6] == '=' && buf[9] == '\n' &&
        buf[2] >= '0' && buf[2] <= '9' && buf[3] >= '0' && buf[3] <= '9' &&
        buf[7] >= '0' && buf[7] <= '9' && buf[8] >= '0' && buf[8] <= '9') {
        uint32_t w = (uint32_t)(buf[2] - '0') * 10u + (uint32_t)(buf[3] - '0');
        uint32_t t = (uint32_t)(buf[7] - '0') * 10u + (uint32_t)(buf[8] - '0');
        if (w < ZVC_ZOOM_OPT_COUNT)
            zoom_w_idx = w;
        if (t < ZVC_ZOOM_OPT_COUNT)
            zoom_t_idx = t;
    }
    zoom_cfg_loaded = 1;
}

static void publish_zoom_hooks(void)
{
    uint32_t w_ev = zoom_idx_to_ev(zoom_w_idx);
    uint32_t t_ev = zoom_idx_to_ev(zoom_t_idx);
    uint32_t seq = __atomic_load_n(&zvc_touch_bridge.zoom_seq, __ATOMIC_RELAXED);
    /* Seqlock transaction: odd while writing, even on commit. The generation bump
     * also forces UI and Spinal callbacks to discard any stale in-flight lever state. */
    __atomic_store_n(&zvc_touch_bridge.zoom_seq, seq + 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&zvc_touch_bridge.zoom_w_ev, w_ev, __ATOMIC_RELAXED);
    __atomic_store_n(&zvc_touch_bridge.zoom_t_ev, t_ev, __ATOMIC_RELAXED);
    __atomic_store_n(&zvc_touch_bridge.zoom_seq, seq + 2u, __ATOMIC_RELEASE);
    __atomic_store_n(&zvc_touch_bridge.create_event,
                     (w_ev || t_ev) ? touch_create_entry : 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&zvc_touch_bridge.spinal_zoom,
                     (w_ev || t_ev) ? touch_spinal_entry : 0u, __ATOMIC_RELEASE);
}

uint32_t zvc_zoom_lever_get(int is_w)
{
    load_zoom_cfg();
    return is_w ? zoom_w_idx : zoom_t_idx;
}

int zvc_zoom_lever_set(int is_w, uint32_t idx)
{
    if (idx >= ZVC_ZOOM_OPT_COUNT)
        return -1;
    load_zoom_cfg();
    uint32_t nw = is_w ? idx : zoom_w_idx;
    uint32_t nt = is_w ? zoom_t_idx : idx;
    if ((nw || nt) && !load_touch_module())
        return -1;
    char cfg[10] = {
        'w', '=', (char)('0' + nw / 10u), (char)('0' + nw % 10u), '\n',
        't', '=', (char)('0' + nt / 10u), (char)('0' + nt % 10u), '\n',
    };
    if (zvc_replace_file(ZOOM_CFG_PATH, ZOOM_CFG_PATH ".tmp", cfg, sizeof(cfg)))
        return -1;
    int sync_rc = zvc_sync_directory(ZVC_SETTINGS);
    zoom_w_idx = nw;
    zoom_t_idx = nt;
    publish_zoom_hooks();
    return sync_rc ? -1 : 0;
}

static void sync_runtime_hooks(void)
{
    int want_touch = zvc_menu_touch_enabled();
    load_zoom_cfg();
    int want_zoom = (zoom_w_idx != 0u || zoom_t_idx != 0u);
    int need_touch = want_touch && !__atomic_load_n(&zvc_touch_bridge.press, __ATOMIC_ACQUIRE);
    int need_zoom = want_zoom &&
                    (!__atomic_load_n(&zvc_touch_bridge.create_event, __ATOMIC_ACQUIRE) ||
                     !__atomic_load_n(&zvc_touch_bridge.spinal_zoom, __ATOMIC_ACQUIRE));
    if ((need_touch || need_zoom) && load_touch_module()) {
        if (want_touch)
            publish_touch_hooks(1);
        if (want_zoom)
            publish_zoom_hooks();
    }
}

void zvc_menu_touch_on_boot(void)
{
    sync_runtime_hooks();
}

void zvc_menu_touch_on_redraw(uint32_t menu)
{
    __atomic_store_n(&touch_menu, menu, __ATOMIC_RELEASE);
    sync_runtime_hooks();
}

void zvc_menu_touch_on_exit(uint32_t menu)
{
    if (__atomic_load_n(&touch_menu, __ATOMIC_ACQUIRE) == menu)
        __atomic_store_n(&touch_menu, 0, __ATOMIC_RELEASE);
}
#endif
