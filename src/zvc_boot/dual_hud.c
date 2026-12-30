/* Simultaneous native Electronic Level + LiveView Histogram HUD for Sony ZV-E10 (FW 2.02 & 2.03).
 *
 * Pure user-space GOT/vtable hooks inside libzvc_preload.so (zero custom drawing, zero /usr edits):
 *   1. libObj.so RecordPtr::getResID / ~RecordPtr GOT hooks: when ResourceLayoutParser::parseLayout
 *      loads RES_ID_LEVEL_OUTER (0x02008029), swap RecordPtr's backing record to our synthesized
 *      41-widget payload (stock Level outer + cloned Histogram master 0xd1073927 -> 0xd1153927),
 *      and restore the original pointer cleanly on ~RecordPtr.
 *   2. viewUnified2.so LayoutST_NORMAL_LEVEL_LRE route slot (0xba7c54) hook: route WID_HISTOGRAM
 *      (0xc96d8ddc) -> WID_NEW_MASTER (0xd1153927) -> WID_ROOT_MASTER (0x984516c0).
 *   3. viewUnified2.so ViewBaseProduct::UserGetLayoutMode GOT hook: at the histogram enable gate
 *      (0x210b9a LCD / 0x210bba EVF), return Mode 5 (Histogram) when in Mode 4 (Level) and enabled,
 *      so Sony's native CmnViewModelWrpHistogram feeds live histogram data automatically.
 *
 * Approach inspired by Kailujiang/A7R4-Addon (a7r3_dual_hud / a7r4_dual_hud).
 */
#include "dual_hud.h"
#include "dual_hud_payload.h"
#include "pack_store.h"

#define DUAL_HUD_CFG_PATH "/setting/zvc/dual_hud.cfg"

/* Verified identical on ZV-E10 FW 2.02 & FW 2.03 */
#define DUAL_LIBOBJ_REC_DTOR_PLT   0x00108414u
#define DUAL_LIBOBJ_GET_RESID_PLT  0x00108634u
#define DUAL_LIBOBJ_REC_DTOR_REAL  0x00861013u /* _ZN5libra9RecordPtrD1Ev, Thumb */
#define DUAL_LIBOBJ_GET_RESID_REAL 0x00861021u /* _ZNK5libra9RecordPtr8getResIDEv, Thumb */
#define DUAL_LIBOBJ_PARSER_RET     0x005e978eu /* ResourceLayoutParser::parseLayout */

#define DUAL_VU2_GET_LAYOUT_GOT    0x00c1c980u
#define DUAL_VU2_GET_LAYOUT_REAL   0x0059ce19u /* _ZN15ViewBaseProduct17UserGetLayoutModeEi, Thumb */
#define DUAL_VU2_LEVEL_ROUTE_SLOT  0x00ba7c54u
#define DUAL_VU2_LEVEL_ROUTE_REAL  0x0025a431u /* LayoutST_NORMAL_LEVEL_LRE route, Thumb */
#define DUAL_VU2_MOVR_ROUTE_SLOT   0x00ba091cu
#define DUAL_VU2_MOVR_ROUTE_REAL   0x001a9039u /* LayoutST_MOVR_LEVEL_LRE route (Movie & S&Q), Thumb */
#define DUAL_VU2_GATE1_RET_LCD     0x00290638u /* ViewStlrec LCD (dev=0) gate before setHistogram */
#define DUAL_VU2_GATE1_RET_MOV     0x001c510cu /* ViewMovieExpMode LCD (Movie & S&Q) gate before setHistogram */

#define RES_ID_LEVEL_OUTER         0x02008029u
#define RES_ID_MOVR_LEVEL_OUTER    0x0203a01fu
#define WID_HISTOGRAM              0xc96d8ddcu
#define WID_NEW_MASTER             0xd1153927u
#define WID_ROOT_MASTER            0x984516c0u
#define SAVED_REC_SLOTS            32u

typedef uint32_t (*get_res_id_fn)(void *rec_ptr);
typedef void *(*rec_dtor_fn)(void *rec_ptr);
typedef int (*get_layout_mode_fn)(void *self, int dev);
typedef int (*level_route_fn)(void *self, uint32_t widget_id, uint32_t *out_master_id);

typedef struct {
    void *volatile addr;
    void *orig_w0;
} SavedRecSlot;

static SavedRecSlot g_saved_recs[SAVED_REC_SLOTS];
static volatile unsigned char g_rec_lock;
static uint32_t g_active_rec_cnt;
static uint32_t g_obj_base;
static uint32_t g_vu2_base;
static get_res_id_fn g_real_get_res_id;
static rec_dtor_fn g_real_rec_dtor;
static get_layout_mode_fn g_real_get_layout_mode;
static level_route_fn g_real_level_route;
static level_route_fn g_real_movr_route;

static volatile uint32_t *g_dtor_slot;
static volatile uint32_t *g_resid_slot;
static volatile uint32_t *g_layout_slot;
static volatile uint32_t *g_route_slot;
static volatile uint32_t *g_movr_slot;
static uint32_t g_orig_dtor_val;
static uint32_t g_orig_resid_val;
static uint32_t g_orig_layout_val;
static uint32_t g_orig_route_val;
static uint32_t g_orig_movr_val;

static volatile uint32_t g_dual_inited;
static volatile uint32_t g_dual_cfg_loaded;
static volatile uint32_t g_dual_enabled;
static volatile uint32_t g_dual_ever_parsed;

static inline void dual_lock_recs(void)
{
    while (__atomic_test_and_set(&g_rec_lock, __ATOMIC_ACQUIRE)) {}
}

static inline void dual_unlock_recs(void)
{
    __atomic_clear(&g_rec_lock, __ATOMIC_RELEASE);
}

static void dual_try_uninstall_hooks_locked(void)
{
    if (__atomic_load_n(&g_dual_enabled, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&g_dual_inited, __ATOMIC_ACQUIRE))
        return;
    /* Stop new RecordPtr swaps and layout-mode overrides immediately. */
    if (g_resid_slot && g_orig_resid_val)
        *g_resid_slot = g_orig_resid_val;
    if (g_layout_slot && g_orig_layout_val)
        *g_layout_slot = g_orig_layout_val;
    __asm__ volatile("dsb" ::: "memory");
    /* Complete full 5-slot unhook once all previously redirected RecordPtrs have destructed. */
    if (g_active_rec_cnt == 0u) {
        if (g_route_slot && g_orig_route_val)
            *g_route_slot = g_orig_route_val;
        if (g_movr_slot && g_orig_movr_val)
            *g_movr_slot = g_orig_movr_val;
        __asm__ volatile("dsb" ::: "memory");
        if (g_dtor_slot && g_orig_dtor_val)
            *g_dtor_slot = g_orig_dtor_val;
        __asm__ volatile("dsb" ::: "memory");
        __atomic_store_n(&g_dual_ever_parsed, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_dual_inited, 0u, __ATOMIC_RELEASE);
    }
}

#ifdef ZVC_FLIGHT_DIAG
static volatile uint32_t g_dh_log_res;
static volatile uint32_t g_dh_log_mode;
static volatile uint32_t g_dh_log_rt;

static void dh_diag_log(const char *tag, uint32_t a, uint32_t b, uint32_t c)
{
    char buf[80];
    int n = 0;
    while (tag[n] && n < 24) { buf[n] = tag[n]; n++; }
    buf[n++] = ' ';
    static const char H[] = "0123456789abcdef";
    for (int s = 28; s >= 0; s -= 4) buf[n++] = H[(a >> s) & 0xf];
    buf[n++] = ' ';
    for (int s = 28; s >= 0; s -= 4) buf[n++] = H[(b >> s) & 0xf];
    buf[n++] = ' ';
    for (int s = 28; s >= 0; s -= 4) buf[n++] = H[(c >> s) & 0xf];
    buf[n++] = '\n';
    long fd = PACK_CALL(5, "/setting/zvc/fb.log", 0x441, 0600);
    if (fd >= 0) {
        PACK_CALL(4, fd, buf, n);
        PACK_CALL(6, fd, 0, 0);
    }
}
#else
#define dh_diag_log(tag, a, b, c) ((void)0)
#endif

static uint32_t arm_ror_imm(uint32_t ins)
{
    uint32_t rot = ((ins >> 8) & 0xfu) * 2u;
    uint32_t imm = ins & 0xffu;
    return rot ? ((imm >> rot) | (imm << (32u - rot))) : imm;
}

/* Decode an ARM PLT stub (with optional 4-byte Thumb-to-ARM veneer 0x46c04778)
 * to its exact GOT slot virtual address, independent of lazy binding or FW 2.02/2.03 delta. */
static uint32_t decode_plt_got(uint32_t base, uint32_t plt_off)
{
    uint32_t addr = base + plt_off;
    const uint32_t *w = (const uint32_t *)(uintptr_t)addr;
    if (w[0] == 0x46c04778u) {
        addr += 4u;
        w = (const uint32_t *)(uintptr_t)addr;
    }
    if ((w[0] & 0xfffff000u) != 0xe28fc000u ||
        (w[1] & 0xfffff000u) != 0xe28cc000u ||
        (w[2] & 0xfffff000u) != 0xe5bcf000u) {
        return 0u;
    }
    return addr + 8u + arm_ror_imm(w[0]) + arm_ror_imm(w[1]) + (w[2] & 0xfffu);
}

/* Tri-state config reader: returns 0 when *out_on is authoritative (including -2 ENOENT -> default 0),
 * or < 0 on transient I/O errors (e.g. -5 EIO) so callers never misinterpret a read error as OFF. */
static int dual_read_cfg_disk(uint32_t *out_on)
{
    long fd = PACK_CALL(5, DUAL_HUD_CFG_PATH, O_NOFOLLOW | O_NONBLOCK, 0);
    if (fd == -2) {
        *out_on = 0u;
        return 0;
    }
    if (fd < 0)
        return (int)fd;
    uint8_t buf[16];
    int n = zvc_read_all(fd, buf, sizeof(buf));
    if (n < 0)
        return n;
    *out_on = (n == 11 && zvc_bytes_equal(buf, "dual_hud=1\n", 11)) ? 1u : 0u;
    return 0;
}

static void dual_load_cfg(void)
{
    if (__atomic_load_n(&g_dual_cfg_loaded, __ATOMIC_ACQUIRE))
        return;
    uint32_t on = 0u;
    if (dual_read_cfg_disk(&on) < 0)
        return;
    __atomic_store_n(&g_dual_enabled, on, __ATOMIC_RELEASE);
    __atomic_store_n(&g_dual_cfg_loaded, 1u, __ATOMIC_RELEASE);
}

__attribute__((noinline))
static uint32_t dual_get_res_id_hook(void *rec_ptr)
{
    uint32_t lr = (uint32_t)(uintptr_t)__builtin_return_address(0);
    uint32_t res_id = g_real_get_res_id(rec_ptr);

    if (__atomic_load_n(&g_dual_enabled, __ATOMIC_ACQUIRE) &&
        (res_id == RES_ID_LEVEL_OUTER || res_id == RES_ID_MOVR_LEVEL_OUTER) &&
        (lr & ~1u) == (g_obj_base + DUAL_LIBOBJ_PARSER_RET) &&
        rec_ptr != (void *)0) {
        const void *target_rec = (res_id == RES_ID_MOVR_LEVEL_OUTER)
            ? (const void *)&zvc_dual_movr_rec
            : (const void *)&zvc_dual_level_rec;
#ifdef ZVC_FLIGHT_DIAG
        if (g_dh_log_res < 16u) {
            g_dh_log_res++;
            dh_diag_log("dh_res_hit", res_id, (lr & ~1u) - g_obj_base, (uint32_t)(uintptr_t)rec_ptr);
        }
#endif
        void *orig_w0 = *(void *const *)rec_ptr;
        if (orig_w0 != target_rec) {
            dual_lock_recs();
            if (__atomic_load_n(&g_dual_enabled, __ATOMIC_ACQUIRE)) {
                void *cur_w0 = *(void *const *)rec_ptr;
                if (cur_w0 != target_rec) {
                    int saved = 0;
                    for (uint32_t i = 0u; i < SAVED_REC_SLOTS; i++) {
                        if (g_saved_recs[i].addr == rec_ptr) {
                            saved = 1;
                            break;
                        }
                    }
                    if (!saved) {
                        for (uint32_t i = 0u; i < SAVED_REC_SLOTS; i++) {
                            if (g_saved_recs[i].addr == (void *)0) {
                                g_saved_recs[i].orig_w0 = cur_w0;
                                g_saved_recs[i].addr = rec_ptr;
                                g_active_rec_cnt++;
                                saved = 1;
                                break;
                            }
                        }
                    }
                    /* Never swap *rec_ptr unless its original backing pointer is safely recorded! */
                    if (saved) {
                        *(const void **)rec_ptr = target_rec;
                        __asm__ volatile("dsb" ::: "memory");
                        __atomic_store_n(&g_dual_ever_parsed, 1u, __ATOMIC_RELEASE);
                    }
                }
            }
            dual_unlock_recs();
        }
    }
    return res_id;
}

__attribute__((noinline))
static void *dual_rec_dtor_hook(void *rec_ptr)
{
    rec_dtor_fn real_dtor = g_real_rec_dtor;
    if (rec_ptr != (void *)0) {
        dual_lock_recs();
        for (uint32_t i = 0u; i < SAVED_REC_SLOTS; i++) {
            if (g_saved_recs[i].addr == rec_ptr) {
                const void *cur = *(const void *const *)rec_ptr;
                if (cur == (const void *)&zvc_dual_level_rec || cur == (const void *)&zvc_dual_movr_rec) {
                    *(void **)rec_ptr = g_saved_recs[i].orig_w0;
                    __asm__ volatile("dsb" ::: "memory");
                }
                g_saved_recs[i].addr = (void *)0;
                g_saved_recs[i].orig_w0 = (void *)0;
                if (g_active_rec_cnt > 0u)
                    g_active_rec_cnt--;
                if (g_active_rec_cnt == 0u && !__atomic_load_n(&g_dual_enabled, __ATOMIC_ACQUIRE))
                    dual_try_uninstall_hooks_locked();
                break;
            }
        }
        dual_unlock_recs();
    }
    return real_dtor(rec_ptr);
}

__attribute__((noinline))
static int dual_level_route_hook(void *self, uint32_t widget_id, uint32_t *out_master_id)
{
    if ((__atomic_load_n(&g_dual_enabled, __ATOMIC_ACQUIRE) ||
         __atomic_load_n(&g_dual_ever_parsed, __ATOMIC_ACQUIRE)) &&
        out_master_id != (uint32_t *)0) {
        if (widget_id == WID_HISTOGRAM) {
#ifdef ZVC_FLIGHT_DIAG
            if (g_dh_log_rt < 16u) {
                g_dh_log_rt++;
                dh_diag_log("dh_rt_hist", widget_id, WID_NEW_MASTER, 0u);
            }
#endif
            *out_master_id = WID_NEW_MASTER;
            return 0;
        }
        if (widget_id == WID_NEW_MASTER) {
#ifdef ZVC_FLIGHT_DIAG
            if (g_dh_log_rt < 16u) {
                g_dh_log_rt++;
                dh_diag_log("dh_rt_mst", widget_id, WID_ROOT_MASTER, 0u);
            }
#endif
            *out_master_id = WID_ROOT_MASTER;
            return 0;
        }
    }
    return g_real_level_route(self, widget_id, out_master_id);
}

__attribute__((noinline))
static int dual_movr_route_hook(void *self, uint32_t widget_id, uint32_t *out_master_id)
{
    if ((__atomic_load_n(&g_dual_enabled, __ATOMIC_ACQUIRE) ||
         __atomic_load_n(&g_dual_ever_parsed, __ATOMIC_ACQUIRE)) &&
        out_master_id != (uint32_t *)0) {
        if (widget_id == WID_HISTOGRAM) {
#ifdef ZVC_FLIGHT_DIAG
            if (g_dh_log_rt < 16u) {
                g_dh_log_rt++;
                dh_diag_log("dh_mrt_hst", widget_id, WID_NEW_MASTER, 0u);
            }
#endif
            *out_master_id = WID_NEW_MASTER;
            return 0;
        }
        if (widget_id == WID_NEW_MASTER) {
            *out_master_id = WID_ROOT_MASTER;
            return 0;
        }
    }
    return g_real_movr_route(self, widget_id, out_master_id);
}

__attribute__((noinline))
static int dual_get_layout_mode_hook(void *self, int dev)
{
    uint32_t lr = (uint32_t)(uintptr_t)__builtin_return_address(0);
    int mode = g_real_get_layout_mode(self, dev);

    if (__atomic_load_n(&g_dual_enabled, __ATOMIC_ACQUIRE)) {
        uint32_t ret = lr & ~1u;
        if (ret == (g_vu2_base + DUAL_VU2_GATE1_RET_LCD) ||
            ret == (g_vu2_base + DUAL_VU2_GATE1_RET_MOV)) {
#ifdef ZVC_FLIGHT_DIAG
            if (g_dh_log_mode < 32u) {
                g_dh_log_mode++;
                dh_diag_log("dh_g1", ret - g_vu2_base, (uint32_t)dev, (uint32_t)mode);
            }
#endif
            if (mode == 4)
                return 5;
        }
    }
    return mode;
}

static int dual_install_hooks(uint32_t libobj_base, uint32_t view_base)
{
    if (!libobj_base || !view_base)
        return 1;
    const uint8_t *eh_lo = (const uint8_t *)(uintptr_t)libobj_base;
    const uint8_t *eh_vu = (const uint8_t *)(uintptr_t)view_base;
    /* Unpopulated sparse test pages (all zero) defer installation until real UI ELFs map. */
    if (*(const uint32_t *)(const void *)eh_lo == 0u && *(const uint32_t *)(const void *)eh_vu == 0u)
        return 1;
    if (eh_lo[0] != 0x7fu || eh_lo[1] != 'E' || eh_lo[2] != 'L' || eh_lo[3] != 'F' ||
        eh_vu[0] != 0x7fu || eh_vu[1] != 'E' || eh_vu[2] != 'L' || eh_vu[3] != 'F')
        return -1;

    dual_lock_recs();
    if (__atomic_load_n(&g_dual_inited, __ATOMIC_ACQUIRE)) {
        /* Re-activate front-end slots if re-enabled while deferred dtor/route hooks were waiting. */
        if (g_resid_slot)
            *g_resid_slot = (uint32_t)(uintptr_t)&dual_get_res_id_hook;
        if (g_layout_slot)
            *g_layout_slot = (uint32_t)(uintptr_t)&dual_get_layout_mode_hook;
        __asm__ volatile("dsb" ::: "memory");
        dual_unlock_recs();
        return 0;
    }

    uint32_t dtor_got  = decode_plt_got(libobj_base, DUAL_LIBOBJ_REC_DTOR_PLT);
    uint32_t resid_got = decode_plt_got(libobj_base, DUAL_LIBOBJ_GET_RESID_PLT);
    if (!dtor_got || !resid_got) {
        dual_unlock_recs();
        dh_diag_log("dh_plt_bad", dtor_got, resid_got, libobj_base);
        return -2;
    }

    volatile uint32_t *route_slot  = (volatile uint32_t *)(uintptr_t)(view_base + DUAL_VU2_LEVEL_ROUTE_SLOT);
    volatile uint32_t *movr_slot   = (volatile uint32_t *)(uintptr_t)(view_base + DUAL_VU2_MOVR_ROUTE_SLOT);
    volatile uint32_t *layout_slot = (volatile uint32_t *)(uintptr_t)(view_base + DUAL_VU2_GET_LAYOUT_GOT);
    volatile uint32_t *dtor_slot   = (volatile uint32_t *)(uintptr_t)dtor_got;
    volatile uint32_t *resid_slot  = (volatile uint32_t *)(uintptr_t)resid_got;

    if (*dtor_slot == 0u || *resid_slot == 0u || *layout_slot == 0u ||
        *route_slot != (view_base + DUAL_VU2_LEVEL_ROUTE_REAL) ||
        *movr_slot != (view_base + DUAL_VU2_MOVR_ROUTE_REAL)) {
        dual_unlock_recs();
        dh_diag_log("dh_rt_bad", *route_slot, *movr_slot, view_base);
        return -3;
    }

    g_obj_base             = libobj_base;
    g_vu2_base             = view_base;
    g_real_get_res_id      = (get_res_id_fn)(uintptr_t)(libobj_base + DUAL_LIBOBJ_GET_RESID_REAL);
    g_real_rec_dtor        = (rec_dtor_fn)(uintptr_t)(libobj_base + DUAL_LIBOBJ_REC_DTOR_REAL);
    g_real_get_layout_mode = (get_layout_mode_fn)(uintptr_t)(view_base + DUAL_VU2_GET_LAYOUT_REAL);
    g_real_level_route     = (level_route_fn)(uintptr_t)(view_base + DUAL_VU2_LEVEL_ROUTE_REAL);
    g_real_movr_route      = (level_route_fn)(uintptr_t)(view_base + DUAL_VU2_MOVR_ROUTE_REAL);

    g_dtor_slot       = dtor_slot;
    g_resid_slot      = resid_slot;
    g_layout_slot     = layout_slot;
    g_route_slot      = route_slot;
    g_movr_slot       = movr_slot;
    g_orig_dtor_val   = *dtor_slot;
    g_orig_resid_val  = *resid_slot;
    g_orig_layout_val = *layout_slot;
    g_orig_route_val  = *route_slot;
    g_orig_movr_val   = *movr_slot;

    g_active_rec_cnt = 0u;
    for (uint32_t i = 0u; i < SAVED_REC_SLOTS; i++) {
        g_saved_recs[i].addr = (void *)0;
        g_saved_recs[i].orig_w0 = (void *)0;
    }

    /* Install ~RecordPtr before getResID so no redirected RecordPtr can destruct un-restored. */
    __asm__ volatile("dsb" ::: "memory");
    *dtor_slot   = (uint32_t)(uintptr_t)&dual_rec_dtor_hook;
    __asm__ volatile("dsb" ::: "memory");
    *resid_slot  = (uint32_t)(uintptr_t)&dual_get_res_id_hook;
    *layout_slot = (uint32_t)(uintptr_t)&dual_get_layout_mode_hook;
    *route_slot  = (uint32_t)(uintptr_t)&dual_level_route_hook;
    *movr_slot   = (uint32_t)(uintptr_t)&dual_movr_route_hook;
    __asm__ volatile("dsb" ::: "memory");
    __atomic_store_n(&g_dual_inited, 1u, __ATOMIC_RELEASE);
    dual_unlock_recs();
    dh_diag_log("dh_inst_ok", dtor_got - libobj_base, resid_got - libobj_base, *layout_slot);
    return 0;
}

int zvc_dual_hud_enabled(void)
{
    dual_load_cfg();
    return __atomic_load_n(&g_dual_enabled, __ATOMIC_ACQUIRE) != 0u;
}

int zvc_dual_hud_hooks_active(void)
{
    return __atomic_load_n(&g_dual_enabled, __ATOMIC_ACQUIRE) != 0u &&
           __atomic_load_n(&g_dual_inited, __ATOMIC_ACQUIRE) != 0u;
}

int zvc_dual_hud_set_enabled(int enable)
{
    dual_load_cfg();
    uint32_t prev = __atomic_load_n(&g_dual_enabled, __ATOMIC_ACQUIRE);
    uint32_t want = enable ? 1u : 0u;
    uint32_t was_inited = __atomic_load_n(&g_dual_inited, __ATOMIC_ACQUIRE);
    int newly_installed = 0;
    if (want) {
        if (g_obj_base && g_vu2_base) {
            int irc = dual_install_hooks(g_obj_base, g_vu2_base);
            if (irc < 0)
                return -1;
            if (irc == 0 && !was_inited)
                newly_installed = 1;
        }
    }
    const char *line = want ? "dual_hud=1\n" : "dual_hud=0\n";
    int wrc = zvc_replace_file(DUAL_HUD_CFG_PATH, DUAL_HUD_CFG_PATH ".tmp", line, 11u);
    if (wrc != 0) {
        if (newly_installed) {
            __atomic_store_n(&g_dual_enabled, 0u, __ATOMIC_RELEASE);
            dual_lock_recs();
            dual_try_uninstall_hooks_locked();
            dual_unlock_recs();
        }
        return -1;
    }
    int sync_rc = zvc_sync_directory(ZVC_SETTINGS);
    if (sync_rc != 0) {
        /* Rename already replaced dual_hud.cfg on disk: attempt rollback to prev, then
         * re-read actual disk state; if re-read hits an I/O error, retain the last confirmed
         * renamed value and schedule a lazy reload (`g_dual_cfg_loaded = 0`). */
        uint32_t last_written = want;
        const char *prev_line = prev ? "dual_hud=1\n" : "dual_hud=0\n";
        if (prev != want && zvc_replace_file(DUAL_HUD_CFG_PATH, DUAL_HUD_CFG_PATH ".tmp", prev_line, 11u) == 0) {
            last_written = prev;
            (void)zvc_sync_directory(ZVC_SETTINGS);
        }
        uint32_t disk_on = last_written;
        int rrc = dual_read_cfg_disk(&disk_on);
        if (rrc < 0)
            disk_on = last_written;
        if (disk_on && g_obj_base && g_vu2_base && dual_install_hooks(g_obj_base, g_vu2_base) < 0)
            disk_on = 0u;
        __atomic_store_n(&g_dual_enabled, disk_on, __ATOMIC_RELEASE);
        __atomic_store_n(&g_dual_cfg_loaded, (rrc == 0) ? 1u : 0u, __ATOMIC_RELEASE);
        if (!disk_on) {
            dual_lock_recs();
            dual_try_uninstall_hooks_locked();
            dual_unlock_recs();
        }
        return -1;
    }
    __atomic_store_n(&g_dual_enabled, want, __ATOMIC_RELEASE);
    __atomic_store_n(&g_dual_cfg_loaded, 1u, __ATOMIC_RELEASE);
    if (!want) {
        dual_lock_recs();
        dual_try_uninstall_hooks_locked();
        dual_unlock_recs();
    }
    return 0;
}

void zvc_dual_hud_init(uint32_t libobj_base, uint32_t view_base)
{
    dual_load_cfg();
    if (libobj_base && view_base) {
        g_obj_base = libobj_base;
        g_vu2_base = view_base;
    }
    /* Zero-invasion boot: when OFF, touch ZERO GOT/vtable bytes. */
    if (!__atomic_load_n(&g_dual_enabled, __ATOMIC_ACQUIRE))
        return;
    if (dual_install_hooks(g_obj_base, g_vu2_base) < 0)
        __atomic_store_n(&g_dual_enabled, 0u, __ATOMIC_RELEASE);
}
