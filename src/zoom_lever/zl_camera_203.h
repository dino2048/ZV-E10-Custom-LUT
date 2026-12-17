/* SPDX-License-Identifier: GPL-3.0-or-later */
/* FW 2.03 native camera bridge for exposure mode, Shoot Mode commit, PP, and standby gates.
 * Adapted from nolan2628/ZVE10-Plugin (src/zvp_native_bridge.c, GPLv3).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "zl_dial_driver.h"
#include "zl_input.h"

typedef struct {
    bool valid;
    bool camera_menu;
    bool playback;
    bool movie_mode;
    bool recording;
} ZvlShootState;

typedef struct {
    bool      probed;
    uintptr_t libobj_base;
    uintptr_t view_base;
    uintptr_t libbackup_base;

    int      (*exp_get)(void *self);
    void     (*exp_set)(int raw);
    void     (*shoot_commit)(void *self, int item);
    int      (*read_category)(int bkid, void *buf);

    int      (*bkup_read)(int bkid, void *buf);
    int      (*bkup_write)(int bkid, const void *buf);
    int      (*backup_read)(uint32_t bkid, void *buf);
    int      (*backup_write)(uint32_t subsys, uint32_t bkid, const void *buf);

    int      (*menu)(void);
    int      (*fn_menu)(void);
    int      (*qnavi_menu)(void);
    int      (*pb)(void);
    int      (*pb_open)(void);
    int      (*movie_mode)(void);
    int      (*movie_running)(void);
    void    *(*wrap_ctor)(void *self);
    void    *(*wrap_dtor)(void *self);
    int      (*is_rec)(void *self, void *view_product);

    void    *(*pp_ctor)(void *self);
    void    *(*pp_dtor)(void *self);
    const uintptr_t *pp_vtable;
    void     (*pp_get)(void *manager, int func_id, int *value_id);
    void     (*pp_set)(void *manager, int func_id, int value_id);
} ZvlCamera203;

void zvl_cam_init(ZvlCamera203 *cam, uintptr_t libobj_base,
                  uintptr_t view_base, uintptr_t libbackup_base);
void zvl_cam_backup_ops(ZvlCamera203 *cam, ZvlBackupOps *out_ops);

bool zvl_cam_exp_available(ZvlCamera203 *cam);
bool zvl_cam_exp_read(ZvlCamera203 *cam, int32_t *out_raw);
bool zvl_cam_exp_apply(ZvlCamera203 *cam, int32_t raw);

bool zvl_cam_auto_available(ZvlCamera203 *cam);
bool zvl_cam_iauto_read(ZvlCamera203 *cam, uint8_t category, bool *out_iauto);
int  zvl_cam_auto_commit(ZvlCamera203 *cam, uint8_t category);
int  zvl_cam_pasm_commit(ZvlCamera203 *cam, uint8_t category, int32_t raw);

bool zvl_cam_category_read(ZvlCamera203 *cam, uint8_t *out_category);
bool zvl_cam_pp_read(ZvlCamera203 *cam, int *out_pp);
bool zvl_cam_pp_apply(ZvlCamera203 *cam, int pp);
void zvl_cam_read_shoot_state(ZvlCamera203 *cam, ZvlShootState *out);
