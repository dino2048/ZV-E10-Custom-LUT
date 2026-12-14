#pragma once

#include "look_bundle.h"

#define ZVC_PACK_LIMIT 18u
#define ZVC_PACK_NAME_BYTES 766u /* exFAT: up to 255 UTF-16 code units */
#define ZVC_PACK_DIR "/setting/zvc/packs"
#define ZVC_ACTIVE_NAME "/setting/zvc/last-sd-lut"
#define ZVC_NAME_TMP ZVC_ACTIVE_NAME ".new"
#define ZVC_LOOK_TMP ZVC_LOOK_PATH ".tmp"
#define ZVC_CONFIG_PATH "/setting/zvc/zvc.cfg"
#define ZVC_ADJ_PATH "/setting/zvc/look_adj.bin"
#define ZVC_PACK_SEL_PATH "/setting/zvc/pack_sel.bin"
#define ZVC_SETTINGS "/setting/zvc"

#define O_NONBLOCK 0x800
#define O_DIRECTORY 0x4000
#define O_NOFOLLOW 0x8000
#define O_NOATIME 0x40000

static inline long pack_call(long n, long a, long b, long c, long d, long e)
{
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    register long r3 __asm__("r3") = d;
    register long r4 __asm__("r4") = e;
    register long r7 __asm__("r7") = n;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r7) : "memory");
    return r0;
}

#define PACK_CALL(n, a, b, c) pack_call((n), (long)(a), (long)(b), (long)(c), 0, 0)

typedef int (*ZvcDirVisit)(long dir, const char *name, void *arg);

u32 zvc_name_length(const char *name);
int zvc_pack_name_valid(const char *name);
int zvc_pack_compare(const char *a, const char *b);
int zvc_read_all(long fd, uint8_t *buf, u32 limit);
int zvc_walk_dir(long dir, int stored, ZvcDirVisit visit, void *arg);
long zvc_open_relative(long dir, const char *name);
int zvc_replace_file(const char *path, const char *tmp, const void *bytes, u32 size);
int zvc_sync_directory(const char *path);
int zvc_active_name(char name[ZVC_PACK_NAME_BYTES]);
int zvc_write_active_name(const char *name);
int zvc_open_pack_store(int create);
int zvc_read_pack(long dir, const char *name, uint8_t *bytes);
int zvc_write_pack(const char *name, const uint8_t *bytes, u32 size);
int zvc_delete_pack(const char *name);
int zvc_validate_pack(const uint8_t *bytes, int size);
/* Positive validated byte length, or a negative parser status. */
int zvc_prepare_pack(uint8_t *bytes, int *legacy, int *recovered,
                     LvState *view, u32 *digest);
int zvc_migrate_pack(const uint8_t *bytes, u32 size);
int zvc_restore_adjustments(LvState *state, u32 legacy_matches, int touch);
int zvc_remember_adjustments(const LvState *state, u32 selected);
u32 zvc_recall_pack_selection(const LvState *state);
void zvc_remember_pack_selection(const LvState *state);
void zvc_remember_pack_switch(const LvState *previous, const LvState *next);
void zvc_config_from_view(ZvcConfigState *cfg, const LvState *state, u32 selected);
