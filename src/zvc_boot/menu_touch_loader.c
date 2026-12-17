/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifdef ZVC_MENU_TOUCH
#include "menu_touch_loader.h"
#include "pack_store.h"
#include "sd_update.h"
#include "../menu_touch/menu_touch.h"

#define MT_THUMB __attribute__((target("thumb")))

#define TOUCH_CFG_PATH ZVC_SETTINGS "/menu_touch.cfg"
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
static void *touch_code;
static uint32_t touch_press_entry, touch_release_entry;
static uint8_t touch_state_buf[768] __attribute__((aligned(8)));

/* Shared freestanding helpers also reused by zoom_lever_loader.c */
MT_THUMB long zvc_map_rw(uint32_t size)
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

MT_THUMB int zvc_read_exact(long fd, void *buf, uint32_t n)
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

MT_THUMB uint32_t zvc_find_so_base(const char *needle, uint32_t nlen)
{
    if (!needle || !nlen)
        return 0;
    long fd = PACK_CALL(5, "/proc/self/maps", 0, 0);
    if (fd < 0)
        return 0;
    char buf[512];
    uint32_t line_addr = 0, found = 0;
    int col = 0; /* 0=start_addr, 1=end_addr, 2=perms, 3=offset, 4=dev/inode/path */
    char perm[4] = {0, 0, 0, 0};
    int perm_idx = 0;
    int off_nonzero = 0;
    int saw_off_char = 0;
    char path_tail[40];
    uint32_t tail_len = 0;
    int in_path = 0;
    for (;;) {
        long n = PACK_CALL(3, fd, buf, sizeof(buf));
        if (n <= 0)
            break;
        for (long i = 0; i < n; ++i) {
            char c = buf[i];
            if (c == '\n') {
                if (perm[0] == 'r' && perm[2] == 'x' && saw_off_char && !off_nonzero &&
                    tail_len == nlen) {
                    int eq = 1;
                    for (uint32_t k = 0; k < nlen; ++k) {
                        if (path_tail[k] != needle[k]) { eq = 0; break; }
                    }
                    if (eq) {
                        found = line_addr;
                        goto done;
                    }
                }
                line_addr = 0;
                col = 0;
                perm[0] = perm[1] = perm[2] = perm[3] = 0;
                perm_idx = 0;
                off_nonzero = 0;
                saw_off_char = 0;
                tail_len = 0;
                in_path = 0;
                continue;
            }
            if (col == 0) {
                if (c >= '0' && c <= '9')
                    line_addr = (line_addr << 4) | (uint32_t)(c - '0');
                else if (c >= 'a' && c <= 'f')
                    line_addr = (line_addr << 4) | (uint32_t)(c - 'a' + 10);
                else if (c >= 'A' && c <= 'F')
                    line_addr = (line_addr << 4) | (uint32_t)(c - 'A' + 10);
                else
                    col = 1;
            } else if (col == 1) {
                if (c == ' ') col = 2;
            } else if (col == 2) {
                if (c == ' ') col = 3;
                else if (perm_idx < 4) perm[perm_idx++] = c;
            } else if (col == 3) {
                if (c == ' ') col = 4;
                else {
                    saw_off_char = 1;
                    if (c != '0') off_nonzero = 1;
                }
            } else {
                if (c == '/') {
                    in_path = 1;
                    tail_len = 0;
                } else if (in_path) {
                    if (tail_len < sizeof(path_tail))
                        path_tail[tail_len++] = c;
                    else
                        tail_len = sizeof(path_tail) + 1; /* overflow -> won't match */
                }
            }
        }
    }
done:
    PACK_CALL(6, fd, 0, 0);
    return found;
}

MT_THUMB static int load_touch_module(void)
{
    if (touch_code)
        return 1;
    if (zvc_touch_bridge.ready != ZVT_BRIDGE_READY || !zvc_ui_binding.libobj_base)
        return 0;
    long fd = PACK_CALL(5, TOUCH_BIN_PATH, O_NOFOLLOW | O_NONBLOCK, 0);
    if (fd < 0)
        return 0;
    ZvtImageHeader hdr;
    if (!zvc_read_exact(fd, &hdr, sizeof(hdr)) || hdr.magic != ZVT_MAGIC ||
        hdr.abi != ZVT_ABI || hdr.size < 28 || hdr.size > ZVT_LIMIT + 24) {
        PACK_CALL(6, fd, 0, 0);
        return 0;
    }
    uint32_t code_size = hdr.size - 24u;
    long mapping = zvc_map_rw(code_size);
    if ((uint32_t)mapping >= (uint32_t)-4095) {
        PACK_CALL(6, fd, 0, 0);
        return 0;
    }
    uint8_t *code = (uint8_t *)mapping;
    int ok = zvc_read_exact(fd, code, code_size);
    PACK_CALL(6, fd, 0, 0);
    /* Verify CRC over the 24-byte table + code body. */
    uint32_t crc = 0xffffffffu;
    const uint8_t *tbl = (const uint8_t *)&hdr.entry_prepare;
    for (uint32_t i = 0; i < 24u; ++i) {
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
        hdr.entry_prepare >= code_size || hdr.entry_press >= code_size || hdr.entry_release >= code_size ||
        hdr.slot_state + 4 > code_size || hdr.slot_resume_press + 4 > code_size ||
        hdr.slot_resume_release + 4 > code_size) {
        PACK_CALL(91, code, code_size, 0);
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
        caution = zvc_find_so_base("CautionConfig.so", 16u);
    if (!view || !caution) {
        PACK_CALL(91, code, code_size, 0);
        return 0;
    }
    *(uint32_t *)(code + hdr.slot_state) = (uint32_t)(uintptr_t)touch_state_buf;
    *(uint32_t *)(code + hdr.slot_resume_press) = lib + ZVT_PRESS + ZVT_PROLOGUE + 1u;
    *(uint32_t *)(code + hdr.slot_resume_release) = lib + ZVT_RELEASE + ZVT_PROLOGUE + 1u;
    if (PACK_CALL(125, code, code_size, 5) ||
        PACK_CALL(0x0f0002, code, code + code_size, 0)) {
        PACK_CALL(91, code, code_size, 0);
        return 0;
    }
    typedef int (*PrepareFn)(void *, const ZvtHost *, const char *, uint32_t);
    uint32_t bases[3] = {view, caution, menu};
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
        return 0;
    }
    touch_code = code;
    touch_press_entry = (uint32_t)(uintptr_t)(code + hdr.entry_press);
    touch_release_entry = (uint32_t)(uintptr_t)(code + hdr.entry_release);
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
    } else {
        __atomic_store_n(&zvc_touch_bridge.press, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&zvc_touch_bridge.release, 0, __ATOMIC_RELEASE);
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

void zvc_menu_touch_on_boot(void)
{
    if (zvc_menu_touch_enabled() && !__atomic_load_n(&zvc_touch_bridge.press, __ATOMIC_ACQUIRE)) {
        if (load_touch_module())
            publish_touch_hooks(1);
    }
}

void zvc_menu_touch_on_redraw(uint32_t menu)
{
    __atomic_store_n(&touch_menu, menu, __ATOMIC_RELEASE);
    if (zvc_menu_touch_enabled() && !__atomic_load_n(&zvc_touch_bridge.press, __ATOMIC_ACQUIRE)) {
        if (load_touch_module())
            publish_touch_hooks(1);
    }
}

void zvc_menu_touch_on_exit(uint32_t menu)
{
    if (__atomic_load_n(&touch_menu, __ATOMIC_ACQUIRE) == menu)
        __atomic_store_n(&touch_menu, 0, __ATOMIC_RELEASE);
}
#endif
