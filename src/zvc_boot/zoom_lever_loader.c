/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Freestanding host loader for zvc_zoom_lever.bin (FW 2.03 only).
 *
 * Security invariants (Plan B):
 * 1. Exports ZERO Sony input symbols in libzvc_preload.so .dynsym so zvc.disable,
 *    boot.guard, default-off mode, FW 2.02, and non-im.elf processes are 100% isolated.
 * 2. Browsing the Tab 7 menu NEVER loads zvc_zoom_lever.bin or touches WidgetSystem.
 * 3. Every module load enforces: /version.txt == 30110_06.2026060501, absence of
 *    zoom_lever.disable & zoom_lever.guard (only -ENOENT passes), durable guard
 *    creation (open+write+fsync+close+sync_dir), and strict ZVZL header/bounds/EOF checks.
 */
#ifdef ZVC_ZOOM_LEVER
#include "zoom_lever_loader.h"
#include "pack_store.h"
#include "sd_update.h"
#include "zvc_guard.h"

extern long     zvc_map_rw(uint32_t size);
extern int      zvc_read_exact(long fd, void *buf, uint32_t n);
extern uint32_t zvc_find_so_base(const char *needle, uint32_t nlen);

#define ZL_THUMB __attribute__((target("thumb")))

#define ZL_CFG_PATH     ZVC_SETTINGS "/zoom_lever.cfg"
#define ZL_BIN_PATH     ZVC_SETTINGS "/zvc_zoom_lever.bin"
#define ZL_DISABLE_PATH ZVC_SETTINGS "/zoom_lever.disable"
#define ZL_GUARD_PATH   ZVC_SETTINGS "/zoom_lever.guard"
#define ZL_FW203_VER    "30110_06.2026060501"
#define ZL_FW203_LEN    19u

__attribute__((used)) ZvlBridge zvc_zoom_bridge;

static ZvlConfig zl_cfg;
static int       zl_cfg_loaded;
static void     *zl_code;
static int     (*zl_fn_apply_cfg)(const ZvlConfig *, ZvlConfig *);
static uint32_t  zl_entry_snd, zl_entry_cb, zl_entry_create;
static uint8_t   zl_state_buf[ZVL_STATE_BYTES] __attribute__((aligned(8)));
static int       zl_fw_checked;
static int       zl_is_203;

/* ---- Runtime FW 2.03 check & strict guard/disable helpers --------------- */

ZL_THUMB static int is_fw_203(void)
{
    if (zl_fw_checked) return zl_is_203;
    zl_fw_checked = 1;
    uint8_t buf[32];
    int n = zvc_read_all(PACK_CALL(5, "/version.txt", O_NOFOLLOW | O_NONBLOCK, 0), buf, sizeof(buf));
    if (n >= (int)ZL_FW203_LEN && zvc_bytes_equal(buf, ZL_FW203_VER, ZL_FW203_LEN)) {
        if (n == (int)ZL_FW203_LEN || buf[ZL_FW203_LEN] == '\n' ||
            buf[ZL_FW203_LEN] == '\r' || buf[ZL_FW203_LEN] == '\0') {
            zl_is_203 = 1;
        }
    }
    return zl_is_203;
}

/* Returns 0 ONLY when path is definitively absent (-ENOENT == -2).
 * Returns 1 if file exists, -1 on any indeterminate error (blocks load). */
ZL_THUMB static int check_absent_strict(const char *path)
{
    long fd = PACK_CALL(5, path, O_NOFOLLOW | O_NONBLOCK, 0);
    if (fd >= 0) {
        PACK_CALL(6, fd, 0, 0);
        return 1;
    }
    return (fd == -2) ? 0 : -1;
}

ZL_THUMB static int arm_guard_strict(void)
{
    long fd = PACK_CALL(5, ZL_GUARD_PATH, 1 | 0x40 | 0x200 | O_NOFOLLOW, 0600);
    if (fd < 0) return -1;
    long w = PACK_CALL(4, fd, "1\n", 2);
    long s = PACK_CALL(118, fd, 0, 0);
    long c = PACK_CALL(6, fd, 0, 0);
    int ds = zvc_sync_directory(ZVC_SETTINGS);
    return (w == 2 && s == 0 && c == 0 && ds == 0) ? 0 : -1;
}

/* ---- Read-only menu names (never loads module or touches WidgetSystem) -- */

ZL_THUMB const char *zvc_zoom_lever_func_name(uint8_t func, int lang)
{
    /* Packed CN/EN pairs avoid pointer relocations and keep the preload under 64 KiB.
     * Order: ZvlFunc 0..18, followed by menu labels 100..115. */
    static const char labels[] =
        "原厂默认(变焦)\0" "Stock (Zoom)\0" /* ZVL_FUNC_STOCK */
        "虚拟模式拨盘\0" "Virtual Mode Dial\0" /* ZVL_FUNC_MODE_DIAL */
        "禁用变焦拨杆\0" "Disable Lever\0" /* ZVL_FUNC_DISABLE */
        "放大对焦\0" "Focus Magnifier\0" /* ZVL_FUNC_EXP_FOCUS */
        "白平衡\0" "White Balance\0" /* ZVL_FUNC_WB */
        "AE锁定\0" "AEL Toggle\0" /* ZVL_FUNC_AEL */
        "AF/MF切换\0" "AF/MF Toggle\0" /* ZVL_FUNC_AF_MF */
        "峰值\0" "Peaking\0" /* ZVL_FUNC_PEAKING */
        "斑马纹\0" "Zebra\0" /* ZVL_FUNC_ZEBRA */
        "ISO感光度\0" "ISO\0" /* ZVL_FUNC_ISO */
        "曝光补偿\0" "Exposure Comp\0" /* ZVL_FUNC_EXP_COMP */
        "测光模式\0" "Metering Mode\0" /* ZVL_FUNC_METERING */
        "驱动模式\0" "Drive Mode\0" /* ZVL_FUNC_DRIVE_MODE */
        "创意风格\0" "Creative Style\0" /* ZVL_FUNC_CREATIVE_STYLE */
        "图像配置文件\0" "Picture Profile\0" /* ZVL_FUNC_PICTURE_PROFILE */
        "对焦模式\0" "Focus Mode\0" /* ZVL_FUNC_FOCUS_MODE */
        "对焦区域\0" "Focus Area\0" /* ZVL_FUNC_FOCUS_AREA */
        "人脸检测\0" "Face Detect\0" /* ZVL_FUNC_FACE_DETECT */
        "对象跟踪\0" "Lock-on AF\0" /* ZVL_FUNC_LOCK_ON_AF */
        "W 端: \0" "W: \0" /* 100u */
        "T 端: \0" "T: \0" /* 101u */
        "拨盘转向: \0" "Dial Dir: \0" /* ZL_DIRECTION */
        "默认(W逆/T顺)\0" "Normal (W-/T+)\0" /* 103u */
        "反转(W顺/T逆)\0" "Rev (W+/T-)\0" /* 104u */
        "禁用拨杆: \0" "Disable Lever: \0" /* ZL_DISABLE */
        "关\0" "Off\0" /* 106u */
        "开\0" "On\0" /* 107u */
        "确认速度: \0" "Confirm Speed: \0" /* ZL_CONFIRM */
        "中 (600 ms)\0" "Normal (600 ms)\0" /* 109u */
        "快 (300 ms)\0" "Fast (300 ms)\0" /* 110u */
        "慢 (900 ms)\0" "Slow (900 ms)\0" /* 111u */
        "旋转速度: \0" "Rotation Speed: \0" /* ZL_ROTATION */
        "中\0" "Normal\0" /* 113u */
        "快\0" "Fast\0" /* 114u */
        "慢\0" "Slow\0" /* 115u */;
    _Static_assert(ZVL_FUNC_COUNT == 19, "update packed zoom labels");
    unsigned index = func;
    if (func >= 100u && func <= 115u) index = ZVL_FUNC_COUNT + func - 100u;
    else if (func >= ZVL_FUNC_COUNT) return "--";
    unsigned skip = index * 2u + (lang != 7 && lang != 8);
    const char *label = labels;
    while (skip--) {
        while (*label) ++label;
        ++label;
    }
    return label;
}

/* ---- Config persistence & strict module loader -------------------------- */

ZL_THUMB static int save_cfg_disk(const ZvlConfig *in)
{
    ZvlConfig c = *in;
    c.magic = ZVL_CFG_MAGIC;
    c.version = ZVL_CFG_VERSION;
    c.crc32 = zvc_crc32(&c, (uint32_t)(sizeof(c) - sizeof(c.crc32)));
    if (zvc_replace_file(ZL_CFG_PATH, ZL_CFG_PATH ".tmp", &c, (u32)sizeof(c)))
        return -1;
    if (zvc_sync_directory(ZVC_SETTINGS) != 0)
        return -1;
    zl_cfg = c;
    zl_cfg_loaded = 1;
    return 0;
}

ZL_THUMB static void load_cfg_once(void)
{
    if (zl_cfg_loaded) return;
    zl_cfg_loaded = 1;
    ZvlConfig c;
    int n = zvc_read_all(PACK_CALL(5, ZL_CFG_PATH, O_NOFOLLOW | O_NONBLOCK, 0),
                         (uint8_t *)&c, (u32)sizeof(c));
    if (n == (int)sizeof(c) && c.magic == ZVL_CFG_MAGIC && c.version == ZVL_CFG_VERSION &&
        c.crc32 == zvc_crc32(&c, (uint32_t)(sizeof(c) - sizeof(c.crc32))) &&
        c.w_func < ZVL_FUNC_COUNT && c.t_func < ZVL_FUNC_COUNT) {
        zvl_normalize_options(&c);
        zl_cfg = c;
        return;
    }
    for (uint32_t i = 0; i < sizeof(zl_cfg); ++i) ((uint8_t *)&zl_cfg)[i] = 0;
    zl_cfg.magic = ZVL_CFG_MAGIC;
    zl_cfg.version = ZVL_CFG_VERSION;
}

ZL_THUMB static int entry_valid(uint32_t entry, uint32_t code_size)
{
    return (entry & 1u) != 0u && (entry & ~1u) < code_size;
}

ZL_THUMB static int load_zoom_module(void)
{
    if (zl_code) return 1;
    if (!zvc_ui_binding.libobj_base || !zvc_ui_binding.view_base) return 0;
    if (!is_fw_203()) return 0;
#ifndef ZVC_ZOOM_PROBE
    if (__atomic_load_n(&zvc_zoom_bridge.ready, __ATOMIC_ACQUIRE) != ZVL_BRIDGE_READY)
        return 0;
#endif
    if (check_absent_strict(ZL_DISABLE_PATH) != 0) return 0;
    if (check_absent_strict(ZL_GUARD_PATH) != 0) return 0;

    long fd = PACK_CALL(5, ZL_BIN_PATH, O_NOFOLLOW | O_NONBLOCK, 0);
    if (fd < 0) return 0;

    ZvlImageHeader hdr;
    if (!zvc_read_exact(fd, &hdr, (uint32_t)sizeof(hdr)) ||
        hdr.magic != ZVL_MAGIC || hdr.abi != ZVL_ABI ||
        hdr.size < 32u || hdr.size > ZVL_LIMIT + 28u) {
        PACK_CALL(6, fd, 0, 0);
        return 0;
    }
    uint32_t code_size = hdr.size - 28u;
    long mapping = zvc_map_rw(code_size);
    if ((uint32_t)mapping >= (uint32_t)-4095) {
        PACK_CALL(6, fd, 0, 0);
        return 0;
    }
    uint8_t *code = (uint8_t *)(uintptr_t)mapping;
    int ok = zvc_read_exact(fd, code, code_size);
    /* Verify exact EOF (no trailing unauthenticated bytes) */
    uint8_t extra = 0;
    long trailing = ok ? PACK_CALL(3, fd, &extra, 1) : -1;
    PACK_CALL(6, fd, 0, 0);

    uint32_t crc = zvc_crc32(&hdr.entry_init, 28u);
    crc = zvc_crc32_extend(crc, code, code_size);

    if (!ok || trailing != 0 || crc != hdr.crc || code_size < 4u ||
        !entry_valid(hdr.entry_init, code_size) ||
        !entry_valid(hdr.entry_config, code_size) ||
        !entry_valid(hdr.entry_snd, code_size) ||
        !entry_valid(hdr.entry_cb, code_size) ||
        !entry_valid(hdr.entry_create, code_size) ||
        !entry_valid(hdr.entry_func_name, code_size) ||
        (hdr.slot_state & 3u) != 0u || hdr.slot_state > code_size - 4u ||
        *(const uint32_t *)(code + hdr.slot_state) != 0u) {
        PACK_CALL(91, code, code_size, 0);
        return 0;
    }

    *(uint32_t *)(code + hdr.slot_state) = (uint32_t)(uintptr_t)zl_state_buf;
    if (PACK_CALL(125, code, code_size, 5) || PACK_CALL(0x0f0002, code, code + code_size, 0)) {
        PACK_CALL(91, code, code_size, 0);
        return 0;
    }

    if (arm_guard_strict() != 0) {
        PACK_CALL(91, code, code_size, 0);
        return 0;
    }

    ZvlHost host;
    host.abi            = ZVL_ABI;
    host.bytes          = (uint32_t)sizeof(host);
    host.libobj_base    = zvc_ui_binding.libobj_base;
    host.view_base      = zvc_ui_binding.view_base;
    host.libbackup_base = zvc_find_so_base("libbackup.so", 12u);
    host.state          = zl_state_buf;
    host.state_bytes    = (uint32_t)sizeof(zl_state_buf);
    host.save_config    = save_cfg_disk;

    int (*init_fn)(const ZvlHost *, const ZvlConfig *) =
        (int (*)(const ZvlHost *, const ZvlConfig *))(uintptr_t)(code + hdr.entry_init);
    if (init_fn(&host, &zl_cfg) != 1) {
        PACK_CALL(91, code, code_size, 0);
        return 0;
    }

    zl_code         = code;
    zl_fn_apply_cfg = (int (*)(const ZvlConfig *, ZvlConfig *))(uintptr_t)(code + hdr.entry_config);
    zl_entry_snd    = (uint32_t)(uintptr_t)(code + hdr.entry_snd);
    zl_entry_cb     = (uint32_t)(uintptr_t)(code + hdr.entry_cb);
    zl_entry_create = (uint32_t)(uintptr_t)(code + hdr.entry_create);
    return 1;
}

ZL_THUMB static void publish_zoom_hooks(int enable)
{
#ifdef ZVC_ZOOM_PROBE
    (void)enable;
#else
    if (enable && zl_code) {
        __atomic_store_n(&zvc_zoom_bridge.on_snd,    zl_entry_snd,    __ATOMIC_RELEASE);
        __atomic_store_n(&zvc_zoom_bridge.on_cb,     zl_entry_cb,     __ATOMIC_RELEASE);
        __atomic_store_n(&zvc_zoom_bridge.on_create, zl_entry_create, __ATOMIC_RELEASE);
        __atomic_store_n(&zvc_zoom_bridge.ready,     ZVL_BRIDGE_READY, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&zvc_zoom_bridge.on_snd,    0u, __ATOMIC_RELEASE);
        __atomic_store_n(&zvc_zoom_bridge.on_cb,     0u, __ATOMIC_RELEASE);
        __atomic_store_n(&zvc_zoom_bridge.on_create, 0u, __ATOMIC_RELEASE);
    }
#endif
}

ZL_THUMB static int zoom_active(const ZvlConfig *c)
{
    return c->lever_disabled || c->w_func != ZVL_FUNC_STOCK || c->t_func != ZVL_FUNC_STOCK;
}

ZL_THUMB void zvc_zoom_lever_on_boot(void)
{
    if (!is_fw_203()) return;
#ifdef ZVC_ZOOM_PROBE
    /* Phase 1 read-only diagnostic probe: runs once on boot, zero hooks, zero writes. */
    load_cfg_once();
    (void)load_zoom_module();
    return;
#elif defined(ZVC_ZOOM_PASSTHROUGH) || defined(ZVC_ZOOM_DIAL_DRYRUN)
    /* Phase 2 passthrough / Phase 3 dial dry-run: activates module through boot gates. */
    load_cfg_once();
    if (load_zoom_module())
        publish_zoom_hooks(1);
    return;
#else
    load_cfg_once();
    if (!zoom_active(&zl_cfg) && !zl_cfg.bk_written_mask)
        return;
    if (load_zoom_module())
        publish_zoom_hooks(zoom_active(&zl_cfg));
#endif
}

ZL_THUMB const ZvlConfig *zvc_zoom_lever_config(void)
{
    load_cfg_once();
    return &zl_cfg;
}

ZL_THUMB static int commit_zoom_cfg(ZvlConfig next)
{
#if defined(ZVC_ZOOM_PROBE) || defined(ZVC_ZOOM_PASSTHROUGH) || defined(ZVC_ZOOM_DIAL_DRYRUN)
    (void)next;
    return -1;
#else
    if (!is_fw_203()) return -1;
    ZvlConfig prev = zl_cfg;
    if (zoom_active(&next) || next.bk_written_mask || zl_code) {
        if (!load_zoom_module() || !zl_fn_apply_cfg) return -1;
        ZvlConfig updated = next;
        int rc = zl_fn_apply_cfg(&next, &updated);
        if (rc != 0) {
            /* If recovery mask changed during partial rollback, persist it without publishing hooks. */
            if (updated.bk_written_mask != prev.bk_written_mask ||
                updated.bk_orig[0] != prev.bk_orig[0] || updated.bk_orig[1] != prev.bk_orig[1]) {
                ZvlConfig recover = prev;
                recover.bk_written_mask = updated.bk_written_mask;
                for (uint32_t i = 0; i < sizeof(recover.bk_orig); ++i)
                    recover.bk_orig[i] = updated.bk_orig[i];
                for (uint32_t i = 0; i < sizeof(recover.bk_applied); ++i)
                    recover.bk_applied[i] = updated.bk_applied[i];
                (void)save_cfg_disk(&recover);
            }
            return -1;
        }
        next = updated;
    }
    if (save_cfg_disk(&next) != 0) {
        if (zl_fn_apply_cfg) {
            ZvlConfig dummy = prev;
            (void)zl_fn_apply_cfg(&prev, &dummy);
        }
        publish_zoom_hooks(zoom_active(&prev));
        return -1;
    }
    publish_zoom_hooks(zoom_active(&next));
    return 0;
#endif
}

ZL_THUMB int zvc_zoom_lever_set_func(int is_w, uint8_t func)
{
    if (func >= ZVL_FUNC_COUNT) return -1;
    load_cfg_once();
    ZvlConfig next = zl_cfg;
    if (is_w) next.w_func = func;
    else      next.t_func = func;
    return commit_zoom_cfg(next);
}

ZL_THUMB int zvc_zoom_lever_cycle_option(uint8_t option)
{
    load_cfg_once();
    ZvlConfig next = zl_cfg;
    if (option == ZL_DISABLE) next.lever_disabled = !next.lever_disabled;
    else if (option == ZL_DIRECTION) next.dial_reverse = !next.dial_reverse;
    else {
        if (option != ZL_ROTATION && option != ZL_CONFIRM) return -1;
        uint8_t *speed = option == ZL_ROTATION ? &next.rotation_speed : &next.settle_speed;
        if (++*speed >= ZVL_SPEED_COUNT) *speed = ZVL_SPEED_NORMAL;
    }
    return commit_zoom_cfg(next);
}
#endif
