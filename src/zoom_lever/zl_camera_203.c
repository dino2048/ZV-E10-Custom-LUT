/* SPDX-License-Identifier: GPL-3.0-or-later */
/* FW 2.03 native camera bridge for exposure mode, Shoot Mode commit, PP, and standby gates.
 * Adapted from nolan2628/ZVE10-Plugin (src/zvp_native_bridge.c, GPLv3).
 */
#include "zl_camera_203.h"
#include "zl_elf.h"

#define ZVL_EXPMODE_GETTER_OFF  0x0044121Cu
#define ZVL_EXPMODE_SETTER_OFF  0x004412B0u
#define ZVL_SHOOT_COMMIT_OFF    0x006DEC6Cu
#define ZVL_SHOOT_CATEGORY_BKID 0x01071D27
#define ZVL_REC_MODE_BKID       0x010708BF
#define ZVL_MOVIE_EXP_BKID      0x01070314
#define ZVL_PP_FUNCTION_ID      345
#define ZVL_PP_STOCK_OFF        10

#define ZVL_STILL_ITEM_BASE     3
#define ZVL_STILL_REC_BASE      1u
#define ZVL_STILL_ITEM_IAUTO    0x0c
#define ZVL_STILL_REC_IAUTO     1u
#define ZVL_MOVIE_ITEM_BASE     0x24
#define ZVL_MOVIE_ITEM_IAUTO    0x29
#define ZVL_MOVIE_REC_IAUTO     40u
#define ZVL_MOVIE_EXP_IAUTO     6u

static const uint8_t k_expmode_getter_sig[64] = {
    0x90u, 0xb5u, 0x87u, 0xb0u, 0x00u, 0xafu, 0x00u, 0x21u, 0x38u, 0x1du, 0x4au, 0xf5u,
    0xfcu, 0xeeu, 0x0bu, 0x20u, 0x0fu, 0x21u, 0x3au, 0x1du, 0x00u, 0x23u, 0x4au, 0xf5u,
    0x2cu, 0xebu, 0x40u, 0xb1u, 0x38u, 0x1du, 0x4fu, 0xf4u, 0x96u, 0x71u, 0x4fu, 0xf5u,
    0x87u, 0xfcu, 0x04u, 0x46u, 0x10u, 0xb1u, 0x4fu, 0xf5u, 0x7fu, 0xfcu, 0x04u, 0x46u,
    0x38u, 0x1du, 0x4au, 0xf5u, 0x18u, 0xebu, 0x20u, 0x46u, 0x07u, 0xf1u, 0x1cu, 0x07u,
    0xbdu, 0x46u, 0x90u, 0xbdu,
};

static const uint8_t k_expmode_setter_sig[70] = {
    0x2du, 0xe9u, 0xf0u, 0x41u, 0x05u, 0x46u, 0x00u, 0xafu, 0x14u, 0x20u, 0x45u, 0xf5u,
    0xf8u, 0xecu, 0x00u, 0x21u, 0x04u, 0x46u, 0x4au, 0xf5u, 0xaeu, 0xeeu, 0x14u, 0x20u,
    0x45u, 0xf5u, 0xf0u, 0xecu, 0x29u, 0x46u, 0x06u, 0x46u, 0x4fu, 0xf5u, 0x1au, 0xfcu,
    0x20u, 0x46u, 0x32u, 0x46u, 0x4fu, 0xf4u, 0x95u, 0x71u, 0x4au, 0xf5u, 0x12u, 0xe9u,
    0x0bu, 0x20u, 0x10u, 0x21u, 0x22u, 0x46u, 0x46u, 0xf5u, 0x2au, 0xecu, 0x4au, 0xf5u,
    0x34u, 0xe9u, 0xbdu, 0xe8u, 0xf0u, 0x41u, 0x09u, 0xf0u, 0x09u, 0xbdu,
};

static const uint8_t k_shoot_commit_sig[20] = {
    0xb0u, 0xb5u, 0x84u, 0xb0u, 0x00u, 0xafu, 0x0cu, 0x46u, 0xffu, 0xf7u,
    0xd0u, 0xffu, 0x38u, 0x1du, 0x00u, 0x25u, 0xfdu, 0x73u, 0xbdu, 0x73u,
};

static const uint8_t k_pp_get_sig[24] = {
    0x98u, 0xb5u, 0x00u, 0xafu, 0x14u, 0x46u, 0xffu, 0xf7u, 0x5bu, 0xfeu, 0x20u, 0xb1u,
    0x03u, 0x68u, 0x21u, 0x46u, 0x5bu, 0x69u, 0x98u, 0x47u, 0x98u, 0xbdu, 0x98u, 0xbdu,
};

static const uint8_t k_pp_set_sig[24] = {
    0x98u, 0xb5u, 0x00u, 0xafu, 0x14u, 0x46u, 0xffu, 0xf7u, 0x68u, 0xffu, 0x20u, 0xb1u,
    0x03u, 0x68u, 0x21u, 0x46u, 0x1bu, 0x6eu, 0x98u, 0x47u, 0x98u, 0xbdu, 0x98u, 0xbdu,
};

static bool bytes_eq(const void *a, const void *b, uint32_t n)
{
    const uint8_t *p = (const uint8_t *)a;
    const uint8_t *q = (const uint8_t *)b;
    for (uint32_t i = 0; i < n; ++i) {
        if (p[i] != q[i]) return false;
    }
    return true;
}

static void cam_zero(void *p, uint32_t n)
{
    uint8_t *b = (uint8_t *)p;
    for (uint32_t i = 0; i < n; ++i) b[i] = 0;
}

static void cam_resolve(ZvlCamera203 *cam)
{
    if (!cam || cam->probed) return;
    cam->probed = true;

    uintptr_t vb = cam->view_base;
    uintptr_t lb = cam->libobj_base;
    uintptr_t bb = cam->libbackup_base;
    if (!bb) {
        bb = zvl_find_module_base("libbackup.so");
        cam->libbackup_base = bb;
    }

    if (bb) {
        cam->backup_read  = (int (*)(uint32_t, void *))zvl_elf_find_sym(bb, "Backup_read");
        cam->backup_write = (int (*)(uint32_t, uint32_t, const void *))zvl_elf_find_sym(bb, "Backup_write");
    }
    if (lb) {
        cam->bkup_read  = (int (*)(int, void *))zvl_elf_find_sym(lb, "_ZN13BackupManager9Bkup_ReadEiPv");
        cam->bkup_write = (int (*)(int, const void *))zvl_elf_find_sym(lb, "_ZN13BackupManager10Bkup_WriteEiPKv");
    }
    if (!vb) return;

    uintptr_t getter = zvl_elf_find_sym(vb, "_ZN33CmnViewModelWrpCameraExposureMode21getExposureModeActValEv");
    bool base_ok = (getter == (vb + ZVL_EXPMODE_GETTER_OFF + 1u));
    bool get_sig = base_ok && bytes_eq((const void *)(vb + ZVL_EXPMODE_GETTER_OFF),
                                       k_expmode_getter_sig, (uint32_t)sizeof(k_expmode_getter_sig));
    bool set_sig = base_ok && bytes_eq((const void *)(vb + ZVL_EXPMODE_SETTER_OFF),
                                       k_expmode_setter_sig, (uint32_t)sizeof(k_expmode_setter_sig));

    if (get_sig && set_sig) {
        cam->exp_get = (int (*)(void *))getter;
        cam->exp_set = (void (*)(int))(vb + ZVL_EXPMODE_SETTER_OFF + 1u);

        uintptr_t category = zvl_elf_find_sym(vb, "_ZN21CmnViewModelIfWrapper10backupReadEiPv");
        if (category == (vb + 0x6C9127u))
            cam->read_category = (int (*)(int, void *))category;

        if (bytes_eq((const void *)(vb + ZVL_SHOOT_COMMIT_OFF),
                     k_shoot_commit_sig, (uint32_t)sizeof(k_shoot_commit_sig))) {
            cam->shoot_commit = (void (*)(void *, int))(vb + ZVL_SHOOT_COMMIT_OFF + 1u);
        }

        uintptr_t ctor = zvl_elf_find_sym(vb, "_ZN24CmnViewRemoteDataMgrUtilC1Ev");
        uintptr_t dtor = zvl_elf_find_sym(vb, "_ZN24CmnViewRemoteDataMgrUtilD1Ev");
        if (ctor == (vb + 0x5CF939u) && dtor == (vb + 0x5CF8E1u) &&
            bytes_eq((const void *)(vb + 0x48DAE8u), k_pp_get_sig, (uint32_t)sizeof(k_pp_get_sig)) &&
            bytes_eq((const void *)(vb + 0x48D8CEu), k_pp_set_sig, (uint32_t)sizeof(k_pp_set_sig))) {
            cam->pp_ctor   = (void *(*)(void *))ctor;
            cam->pp_dtor   = (void *(*)(void *))dtor;
            cam->pp_vtable = (const uintptr_t *)(vb + 0xBAF6B8u);
            cam->pp_get    = (void (*)(void *, int, int *))(vb + 0x48DAE9u);
            cam->pp_set    = (void (*)(void *, int, int))(vb + 0x48D8CFu);
        }
    }

    cam->menu          = (int (*)(void))zvl_elf_find_sym(vb, "_ZN27CmnForUseMultipleViewStatus22getMenuExistenceStatusEv");
    cam->fn_menu       = (int (*)(void))zvl_elf_find_sym(vb, "_ZN27CmnForUseMultipleViewStatus24getFnMenuExistenceStatusEv");
    cam->qnavi_menu    = (int (*)(void))zvl_elf_find_sym(vb, "_ZN27CmnForUseMultipleViewStatus27getQNaviMenuExistenceStatusEv");
    cam->pb            = (int (*)(void))zvl_elf_find_sym(vb, "_ZN27CmnForUseMultipleViewStatus20getPbExistenceStatusEv");
    cam->pb_open       = (int (*)(void))zvl_elf_find_sym(vb, "_ZN18WrapperSettingUtil14isPlaybackOpenEv");
    cam->movie_mode    = (int (*)(void))zvl_elf_find_sym(vb, "_ZN27CmnForUseMultipleViewStatus18getMovieModeStatusEv");
    cam->movie_running = (int (*)(void))zvl_elf_find_sym(vb, "_ZN27CmnForUseMultipleViewStatus21getMovieRunningStatusEv");
    cam->wrap_ctor     = (void *(*)(void *))zvl_elf_find_sym(vb, "_ZN18WrapperSettingUtilC1Ev");
    cam->wrap_dtor     = (void *(*)(void *))zvl_elf_find_sym(vb, "_ZN18WrapperSettingUtilD1Ev");
    cam->is_rec        = (int (*)(void *, void *))zvl_elf_find_sym(vb, "_ZN18WrapperSettingUtil16isMovieRecordingEP15ViewBaseProduct");
}

void zvl_cam_init(ZvlCamera203 *cam, uintptr_t libobj_base,
                  uintptr_t view_base, uintptr_t libbackup_base)
{
    cam_zero(cam, (uint32_t)sizeof(*cam));
    cam->libobj_base = libobj_base;
    cam->view_base = view_base;
    cam->libbackup_base = libbackup_base;
    cam_resolve(cam);
}

void zvl_cam_backup_ops(ZvlCamera203 *cam, ZvlBackupOps *out_ops)
{
    cam_resolve(cam);
    out_ops->backup_read  = cam->backup_read;
    out_ops->backup_write = cam->backup_write;
}

bool zvl_cam_exp_available(ZvlCamera203 *cam)
{
    cam_resolve(cam);
    return cam->exp_get && cam->exp_set && cam->menu && cam->fn_menu &&
           cam->qnavi_menu && cam->pb && cam->movie_mode &&
           cam->movie_running && cam->read_category;
}

bool zvl_cam_exp_read(ZvlCamera203 *cam, int32_t *out_raw)
{
    cam_resolve(cam);
    if (!cam->exp_get || !out_raw) return false;
    int raw = cam->exp_get(0);
    if (raw == 0) return false;
    *out_raw = (int32_t)raw;
    return true;
}

bool zvl_cam_exp_apply(ZvlCamera203 *cam, int32_t raw)
{
    cam_resolve(cam);
    if (!cam->exp_set || raw < ZVL_EXP_RAW_P || raw > ZVL_EXP_RAW_M) return false;
    cam->exp_set((int)raw);
    return true;
}

bool zvl_cam_auto_available(ZvlCamera203 *cam)
{
    cam_resolve(cam);
    return cam->shoot_commit && cam->read_category;
}

bool zvl_cam_category_read(ZvlCamera203 *cam, uint8_t *out_category)
{
    cam_resolve(cam);
    uint32_t value = 0xFFFFFFFFu;
    if (!out_category || !cam->read_category ||
        cam->read_category(ZVL_SHOOT_CATEGORY_BKID, &value) != 0 ||
        (value & 0xFFu) > 2u) {
        return false;
    }
    *out_category = (uint8_t)((value & 0xFFu) + ZVL_DIAL_CATEGORY_STILL);
    return true;
}

bool zvl_cam_iauto_read(ZvlCamera203 *cam, uint8_t category, bool *out_iauto)
{
    uint8_t current = 0;
    uint32_t rec = 0xFFFFFFFFu;
    if (!out_iauto || !zvl_cam_category_read(cam, &current) || current != category ||
        cam->read_category(ZVL_REC_MODE_BKID, &rec) != 0) {
        return false;
    }
    rec &= 0xFFu;
    *out_iauto = (category == ZVL_DIAL_CATEGORY_STILL && rec == ZVL_STILL_REC_IAUTO) ||
                 (category == ZVL_DIAL_CATEGORY_MOVIE && rec == ZVL_MOVIE_REC_IAUTO);
    return true;
}

int zvl_cam_pasm_commit(ZvlCamera203 *cam, uint8_t category, int32_t raw)
{
    uint8_t current = 0;
    if (!zvl_cam_auto_available(cam) || !zvl_cam_category_read(cam, &current) ||
        current != category ||
        (category != ZVL_DIAL_CATEGORY_STILL && category != ZVL_DIAL_CATEGORY_MOVIE) ||
        raw < ZVL_EXP_RAW_P || raw > ZVL_EXP_RAW_M) {
        return -1;
    }
    uint32_t rec = 0xFFFFFFFFu;
    if (cam->read_category(ZVL_REC_MODE_BKID, &rec) != 0) return -1;
    if (category == ZVL_DIAL_CATEGORY_STILL && (rec & 0xFFu) == (ZVL_STILL_REC_BASE + (uint32_t)raw))
        return 0; /* Already synced; avoid unnecessary view reopen */
    int base = (category == ZVL_DIAL_CATEGORY_STILL) ? ZVL_STILL_ITEM_BASE : ZVL_MOVIE_ITEM_BASE;
    cam->shoot_commit(0, base + (int)raw);
    return 1;
}

int zvl_cam_auto_commit(ZvlCamera203 *cam, uint8_t category)
{
    bool iauto = false;
    if ((category != ZVL_DIAL_CATEGORY_STILL && category != ZVL_DIAL_CATEGORY_MOVIE) ||
        !zvl_cam_auto_available(cam) || !zvl_cam_iauto_read(cam, category, &iauto)) {
        return -1;
    }
    if (iauto) return 0;
    if (category == ZVL_DIAL_CATEGORY_MOVIE) {
        if (!cam->bkup_read || !cam->bkup_write) return -1;
        uint32_t cur = 0xFFu;
        if (cam->bkup_read(ZVL_MOVIE_EXP_BKID, &cur) != 0) return -1;
        if ((cur & 0xFFu) != ZVL_MOVIE_EXP_IAUTO) {
            uint32_t val = ZVL_MOVIE_EXP_IAUTO;
            if (cam->bkup_write(ZVL_MOVIE_EXP_BKID, &val) != 0) return -1;
            uint32_t rb = 0xFFu;
            if (cam->bkup_read(ZVL_MOVIE_EXP_BKID, &rb) != 0 || (rb & 0xFFu) != ZVL_MOVIE_EXP_IAUTO) {
                /* Best-effort rollback of previous movie exposure backup value on readback mismatch. */
                (void)cam->bkup_write(ZVL_MOVIE_EXP_BKID, &cur);
                return -1;
            }
        }
    }
    int item = (category == ZVL_DIAL_CATEGORY_STILL) ? ZVL_STILL_ITEM_IAUTO : ZVL_MOVIE_ITEM_IAUTO;
    cam->shoot_commit(0, item);
    return 1;
}

static void *pp_manager(ZvlCamera203 *cam)
{
    cam_resolve(cam);
    if (!cam->pp_ctor) return 0;
    _Alignas(8) uint8_t util[256];
    cam_zero(util, (uint32_t)sizeof(util));
    cam->pp_ctor(util);
    void *manager = *(void *const *)(util + 4u);
    cam->pp_dtor(util);
    if (!manager) return 0;
    const uintptr_t *vt = *(const uintptr_t *const *)manager;
    if (vt != cam->pp_vtable ||
        vt[3] != (uintptr_t)cam->pp_get ||
        vt[17] != (uintptr_t)cam->pp_set) {
        return 0;
    }
    return manager;
}

bool zvl_cam_pp_read(ZvlCamera203 *cam, int *out_pp)
{
    void *mgr = out_pp ? pp_manager(cam) : 0;
    if (!mgr) return false;
    int value = -1;
    cam->pp_get(mgr, ZVL_PP_FUNCTION_ID, &value);
    if (value < 0 || value > ZVL_PP_STOCK_OFF) return false;
    *out_pp = (value == ZVL_PP_STOCK_OFF) ? ZVL_DIAL_PP_OFF : (value + 1);
    return true;
}

bool zvl_cam_pp_apply(ZvlCamera203 *cam, int pp)
{
    void *mgr = (pp >= ZVL_DIAL_PP_OFF && pp <= ZVL_DIAL_PP_MAX) ? pp_manager(cam) : 0;
    if (!mgr) return false;
    int value = (pp == ZVL_DIAL_PP_OFF) ? ZVL_PP_STOCK_OFF : (pp - 1);
    cam->pp_set(mgr, ZVL_PP_FUNCTION_ID, value);
    return true;
}

void zvl_cam_read_shoot_state(ZvlCamera203 *cam, ZvlShootState *out)
{
    if (!out) return;
    cam_zero(out, (uint32_t)sizeof(*out));
    cam_resolve(cam);
    out->valid = cam->menu && cam->pb && cam->movie_mode && cam->movie_running;
    out->camera_menu = (cam->menu && cam->menu()) ||
                       (cam->fn_menu && cam->fn_menu()) ||
                       (cam->qnavi_menu && cam->qnavi_menu());
    out->playback    = (cam->pb && cam->pb()) ||
                       (cam->pb_open && cam->pb_open());
    out->movie_mode  = cam->movie_mode && cam->movie_mode();
    out->recording   = cam->movie_running && cam->movie_running();
    if (!out->recording && cam->wrap_ctor && cam->wrap_dtor && cam->is_rec) {
        _Alignas(8) uint8_t util[32];
        cam_zero(util, (uint32_t)sizeof(util));
        cam->wrap_ctor(util);
        out->recording = cam->is_rec(util, 0) != 0;
        cam->wrap_dtor(util);
    }
}
