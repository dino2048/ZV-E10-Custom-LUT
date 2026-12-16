/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Freestanding loader + zero-libdl LD_PRELOAD input shims for zvc_zoom_lever.bin. */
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

__attribute__((used)) ZvlBridge zvc_zoom_bridge;

static ZvlConfig zl_cfg;
static int       zl_cfg_loaded;
static void     *zl_code;
static int     (*zl_fn_apply_cfg)(const ZvlConfig *, ZvlConfig *);
static const char *(*zl_fn_func_name)(uint32_t, int);
static uint32_t  zl_entry_snd, zl_entry_cb, zl_entry_create;
static uint8_t   zl_state_buf[ZVL_STATE_BYTES] __attribute__((aligned(8)));
static uint32_t  zl_libobj_cache;

/* ---- Minimal freestanding ARM32 ELF symbol resolver (zero libdl) -------- */

typedef struct {
    uint8_t  e_ident[16];
    uint16_t e_type, e_machine;
    uint32_t e_version, e_entry, e_phoff, e_shoff, e_flags;
    uint16_t e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx;
} Elf32Ehdr;

typedef struct {
    uint32_t p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags, p_align;
} Elf32Phdr;

typedef struct { int32_t d_tag; uint32_t d_val; } Elf32Dyn;
typedef struct { uint32_t st_name, st_value, st_size; uint8_t st_info, st_other; uint16_t st_shndx; } Elf32Sym;

ZL_THUMB static int streq(const char *a, const char *b)
{
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

ZL_THUMB static uint32_t umod32(uint32_t a, uint32_t b)
{
    uint32_t d = b, shift = 0;
    while ((d & 0x80000000u) == 0u && (d << 1) <= a) { d <<= 1; ++shift; }
    for (;;) {
        if (a >= d) a -= d;
        if (!shift) return a;
        d >>= 1;
        --shift;
    }
}

ZL_THUMB static uintptr_t elf_lookup(uintptr_t base, const char *name)
{
    if (!base) return 0u;
    const Elf32Ehdr *eh = (const Elf32Ehdr *)base;
    if (eh->e_ident[0] != 0x7fu || eh->e_ident[1] != 'E' || eh->e_ident[2] != 'L' || eh->e_ident[3] != 'F')
        return 0u;
    const Elf32Phdr *ph = (const Elf32Phdr *)(base + eh->e_phoff);
    uintptr_t bias = base;
    const Elf32Dyn *dyn = 0;
    for (uint16_t i = 0; i < eh->e_phnum; ++i) {
        if (ph[i].p_type == 1u && bias == base) bias = base - ph[i].p_vaddr;
        else if (ph[i].p_type == 2u) dyn = (const Elf32Dyn *)(bias + ph[i].p_vaddr);
    }
    if (!dyn) return 0u;
    const Elf32Sym *syms = 0;
    const char *strs = 0;
    const uint32_t *ht = 0;
    const uint32_t *gt = 0;
    for (const Elf32Dyn *d = dyn; d->d_tag; ++d) {
        uintptr_t p = (d->d_val < bias) ? (bias + d->d_val) : (uintptr_t)d->d_val;
        if (d->d_tag == 6) syms = (const Elf32Sym *)p;
        else if (d->d_tag == 5) strs = (const char *)p;
        else if (d->d_tag == 4) ht = (const uint32_t *)p;
        else if (d->d_tag == (int32_t)0x6ffffef5) gt = (const uint32_t *)p;
    }
    if (!syms || !strs) return 0u;
    if (ht && ht[0] && ht[1]) {
        uint32_t h = 0u, g;
        for (const char *s = name; *s; ++s) {
            h = (h << 4) + (uint8_t)*s;
            g = h & 0xf0000000u;
            if (g) h ^= g >> 24;
            h &= ~g;
        }
        uint32_t idx = ht[2 + umod32(h, ht[0])];
        const uint32_t *chains = &ht[2 + ht[0]];
        for (uint32_t n = 0; idx && idx < ht[1] && n < ht[1]; ++n, idx = chains[idx]) {
            const Elf32Sym *s = &syms[idx];
            if (s->st_shndx && s->st_value && streq(strs + s->st_name, name))
                return bias + s->st_value;
        }
    }
    if (gt && gt[0] && gt[2]) {
        uint32_t h = 5381u;
        for (const char *s = name; *s; ++s) h = (h << 5) + h + (uint8_t)*s;
        const uint32_t *buckets = &gt[4 + gt[2]];
        const uint32_t *chains = &buckets[gt[0]];
        uint32_t idx = buckets[umod32(h, gt[0])];
        if (idx >= gt[1]) {
            for (uint32_t n = 0; n < 65536u; ++n, ++idx) {
                uint32_t ch = chains[idx - gt[1]];
                if ((ch | 1u) == (h | 1u)) {
                    const Elf32Sym *s = &syms[idx];
                    if (s->st_shndx && s->st_value && streq(strs + s->st_name, name))
                        return bias + s->st_value;
                }
                if (ch & 1u) break;
            }
        }
    }
    return 0u;
}

ZL_THUMB static uintptr_t resolve_libobj_sym(uintptr_t *slot, const char *name)
{
    uintptr_t fn = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
    if (fn) return fn;
    uint32_t base = zvc_ui_binding.libobj_base;
    if (!base) base = __atomic_load_n(&zl_libobj_cache, __ATOMIC_ACQUIRE);
    if (!base) {
        base = zvc_find_so_base("libObj.so", 9u);
        if (base) __atomic_store_n(&zl_libobj_cache, base, __ATOMIC_RELEASE);
    }
    if (!base) return 0u;
    fn = elf_lookup(base, name);
    if (fn) __atomic_store_n(slot, fn, __ATOMIC_RELEASE);
    return fn;
}

/* ---- Exported LD_PRELOAD shims (zero overhead when bridge is dormant) --- */

ZL_THUMB __attribute__((visibility("default")))
int snd_InfraInputEvent_to_InputServant(ZvlInfraEvent *ev)
{
    static uintptr_t real_slot;
    int (*real_fn)(ZvlInfraEvent *) = (int (*)(ZvlInfraEvent *))
        resolve_libobj_sym(&real_slot, "snd_InfraInputEvent_to_InputServant");
    uint32_t hook = __atomic_load_n(&zvc_zoom_bridge.on_snd, __ATOMIC_ACQUIRE);
    if (hook) return ((int (*)(int (*)(ZvlInfraEvent *), ZvlInfraEvent *))(uintptr_t)hook)(real_fn, ev);
    return real_fn ? real_fn(ev) : 0;
}

ZL_THUMB static int cb_shim(uintptr_t *slot, const char *sym, int dev, ZvlInfraEvent *ev)
{
    int (*real_fn)(int, ZvlInfraEvent *) = (int (*)(int, ZvlInfraEvent *))
        resolve_libobj_sym(slot, sym);
    uint32_t hook = __atomic_load_n(&zvc_zoom_bridge.on_cb, __ATOMIC_ACQUIRE);
    if (hook) return ((int (*)(int (*)(int, ZvlInfraEvent *), int, ZvlInfraEvent *))(uintptr_t)hook)(real_fn, dev, ev);
    return real_fn ? real_fn(dev, ev) : 0;
}

#define DEF_CB_SHIM(sym) \
ZL_THUMB __attribute__((visibility("default"))) \
int sym(int dev, ZvlInfraEvent *ev) { \
    static uintptr_t s; \
    return cb_shim(&s, #sym, dev, ev); \
}

DEF_CB_SHIM(_ZN12InputService14callback_panelEiP16_InfraInputEvent)
DEF_CB_SHIM(_ZN12InputService15callback_directEiP16_InfraInputEvent)
DEF_CB_SHIM(_ZN12InputService16callback_convertEiP16_InfraInputEvent)
DEF_CB_SHIM(_ZN12InputService53callback_direct_not_user_operation_and_not_reload_mssEiP16_InfraInputEvent)
DEF_CB_SHIM(_ZN12InputService20callback_convert_capEiP16_InfraInputEvent)
DEF_CB_SHIM(_ZN12InputService26callback_convert_focus_magEiP16_InfraInputEvent)

ZL_THUMB __attribute__((visibility("default")))
void *_ZN12InputService11createEventEmh(void *self, unsigned long ev_id, unsigned char flag)
{
    static uintptr_t real_slot;
    void *(*real_fn)(void *, unsigned long, unsigned char) =
        (void *(*)(void *, unsigned long, unsigned char))
        resolve_libobj_sym(&real_slot, "_ZN12InputService11createEventEmh");
    uint32_t hook = __atomic_load_n(&zvc_zoom_bridge.on_create, __ATOMIC_ACQUIRE);
    if (hook)
        return ((void *(*)(void *(*)(void *, unsigned long, unsigned char), void *, unsigned long, unsigned char))
                (uintptr_t)hook)(real_fn, self, ev_id, flag);
    return real_fn ? real_fn(self, ev_id, flag) : 0;
}

/* ---- Config persistence & module hot-loader ----------------------------- */

ZL_THUMB static int save_cfg_disk(const ZvlConfig *in)
{
    ZvlConfig c = *in;
    c.magic = ZVL_CFG_MAGIC;
    c.version = ZVL_CFG_VERSION;
    c.crc32 = zvc_crc32(&c, (uint32_t)(sizeof(c) - sizeof(c.crc32)));
    if (zvc_replace_file(ZL_CFG_PATH, ZL_CFG_PATH ".tmp", &c, (u32)sizeof(c)))
        return -1;
    (void)zvc_sync_directory(ZVC_SETTINGS);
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
        zl_cfg = c;
        return;
    }
    for (uint32_t i = 0; i < sizeof(zl_cfg); ++i) ((uint8_t *)&zl_cfg)[i] = 0;
    zl_cfg.magic = ZVL_CFG_MAGIC;
    zl_cfg.version = ZVL_CFG_VERSION;
}

ZL_THUMB static int file_exists(const char *path)
{
    long fd = PACK_CALL(5, path, O_NOFOLLOW | O_NONBLOCK, 0);
    if (fd >= 0) { PACK_CALL(6, fd, 0, 0); return 1; }
    return 0;
}

ZL_THUMB static void arm_guard(void)
{
    long fd = PACK_CALL(5, ZL_GUARD_PATH, 1 | 0x40 | 0x200 | O_NOFOLLOW, 0600);
    if (fd >= 0) {
        PACK_CALL(4, fd, "1\n", 2);
        PACK_CALL(118, fd, 0, 0);
        PACK_CALL(6, fd, 0, 0);
        (void)zvc_sync_directory(ZVC_SETTINGS);
    }
}

ZL_THUMB static int load_zoom_module(int check_guard)
{
    if (zl_code) return 1;
    if (!zvc_ui_binding.libobj_base || !zvc_ui_binding.view_base) return 0;
    if (file_exists(ZL_DISABLE_PATH)) return 0;
    if (check_guard && file_exists(ZL_GUARD_PATH)) return 0;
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
    PACK_CALL(6, fd, 0, 0);

    uint32_t crc = zvc_crc32(&hdr.entry_init, 28u);
    crc = zvc_crc32_extend(crc, code, code_size);

    if (!ok || crc != hdr.crc ||
        hdr.entry_init >= code_size || hdr.entry_config >= code_size ||
        hdr.entry_snd >= code_size || hdr.entry_cb >= code_size ||
        hdr.entry_create >= code_size || hdr.entry_func_name >= code_size ||
        hdr.slot_state + 4u > code_size) {
        PACK_CALL(91, code, code_size, 0);
        return 0;
    }

    *(uint32_t *)(code + hdr.slot_state) = (uint32_t)(uintptr_t)zl_state_buf;
    if (PACK_CALL(125, code, code_size, 5) || PACK_CALL(0x0f0002, code, code + code_size, 0)) {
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

    arm_guard();
    int (*init_fn)(const ZvlHost *, const ZvlConfig *) =
        (int (*)(const ZvlHost *, const ZvlConfig *))(uintptr_t)(code + hdr.entry_init);
    if (init_fn(&host, &zl_cfg) != 1) {
        PACK_CALL(91, code, code_size, 0);
        return 0;
    }

    zl_code         = code;
    zl_fn_apply_cfg = (int (*)(const ZvlConfig *, ZvlConfig *))(uintptr_t)(code + hdr.entry_config);
    zl_fn_func_name = (const char *(*)(uint32_t, int))(uintptr_t)(code + hdr.entry_func_name);
    zl_entry_snd    = (uint32_t)(uintptr_t)(code + hdr.entry_snd);
    zl_entry_cb     = (uint32_t)(uintptr_t)(code + hdr.entry_cb);
    zl_entry_create = (uint32_t)(uintptr_t)(code + hdr.entry_create);
    return 1;
}

ZL_THUMB const char *zvc_zoom_lever_func_name(uint8_t func, int lang)
{
    if (!zl_fn_func_name) (void)load_zoom_module(0);
    return zl_fn_func_name ? zl_fn_func_name(func, lang) : "--";
}

ZL_THUMB static void publish_zoom_hooks(int enable)
{
    if (enable) {
        __atomic_store_n(&zvc_zoom_bridge.on_snd,    zl_entry_snd,    __ATOMIC_RELEASE);
        __atomic_store_n(&zvc_zoom_bridge.on_cb,     zl_entry_cb,     __ATOMIC_RELEASE);
        __atomic_store_n(&zvc_zoom_bridge.on_create, zl_entry_create, __ATOMIC_RELEASE);
        __atomic_store_n(&zvc_zoom_bridge.ready,     ZVL_BRIDGE_READY, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&zvc_zoom_bridge.on_snd,    0u, __ATOMIC_RELEASE);
        __atomic_store_n(&zvc_zoom_bridge.on_cb,     0u, __ATOMIC_RELEASE);
        __atomic_store_n(&zvc_zoom_bridge.on_create, 0u, __ATOMIC_RELEASE);
    }
}

ZL_THUMB static int zoom_active(const ZvlConfig *c)
{
    return c->w_func != ZVL_FUNC_STOCK || c->t_func != ZVL_FUNC_STOCK;
}

ZL_THUMB void zvc_zoom_lever_on_boot(void)
{
    load_cfg_once();
    if (!zoom_active(&zl_cfg) && !zl_cfg.bk_written_mask)
        return;
    if (load_zoom_module(1))
        publish_zoom_hooks(zoom_active(&zl_cfg));
}

ZL_THUMB const ZvlConfig *zvc_zoom_lever_config(void)
{
    load_cfg_once();
    return &zl_cfg;
}

ZL_THUMB static int commit_zoom_cfg(ZvlConfig next)
{
    if (zoom_active(&next) || next.bk_written_mask || zl_code) {
        if (!load_zoom_module(0)) return -1;
        ZvlConfig updated = next;
        if (zl_fn_apply_cfg && zl_fn_apply_cfg(&next, &updated) == 0)
            next = updated;
        publish_zoom_hooks(zoom_active(&next));
    }
    return save_cfg_disk(&next);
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

ZL_THUMB int zvc_zoom_lever_toggle_dir(void)
{
    load_cfg_once();
    ZvlConfig next = zl_cfg;
    next.dial_reverse = next.dial_reverse ? 0u : 1u;
    return commit_zoom_cfg(next);
}
#endif
