/* In-place EXIF UserComment (0x9286) LUT metadata writer & Playback Histogram HUD
 * for Sony ZV-E10 (FW 2.02 & 2.03).
 *
 * Verified on real ZV-E10 .JPG (DSC03709.JPG) & .ARW (ZVE10hSLI00100NR0.ARW):
 *   - Both formats pre-allocate an identical 64-byte all-zero ExifIFD tag 0x9286
 *     (UserComment, type=7).
 *   - Writing 64 bytes in-place ("ASCII\0\0\0LUT:<name> ...") never changes file
 *     size and never shifts MakerNote, thumbnails, MPF, or pixel/RAW data.
 *   - Playback HUD activates ONLY on Mode (c) Histogram Detailed Info screen
 *     (detected via ACT_IconCreativeStylePb::WidgetUpdateSync +0x81f8f8).
 */
#include "lut_exif.h"
#include "osd_hud.h"
#include "pack_store.h"
#include "sd_update.h"

#define EXIF_CFG_PATH            "/setting/zvc/exif.cfg"

/* Verified identical on FW 2.02 & 2.03 libObj.so */
#define EXIF_LIBOBJ_FSYS_WRITE   0x0010b6f8u
#define EXIF_LIBOBJ_FSYS_READ    0x0010bebcu
#define EXIF_LIBOBJ_FSYS_CLOSE   0x0010c3f4u
#define EXIF_LIBOBJ_FSYS_SEEK    0x0010df58u
#define EXIF_LIBOBJ_PTHREAD_CRT  0x0010c7c8u
#define EXIF_LIBOBJ_PTHREAD_DET  0x0010a1b4u
#define EXIF_LIBOBJ_USLEEP       0x0010fd14u

/* Verified identical on FW 2.02 & 2.03 viewUnified2.so */
#define EXIF_VIEW_PB_EXIST       0x00591371u /* Thumb */
#define EXIF_VIEW_MENU_EXIST     0x00590bb5u /* Thumb */
#define EXIF_VIEW_CS_PB_UPDATE   0x0081f8f8u /* ACT_IconCreativeStylePb::WidgetUpdateSync */
#define EXIF_VIEW_CS_PB_RESUME   0x0081f901u /* Thumb */

#define EXIF_PATH_MAX            96u
#define EXIF_WRITE_SLOTS         32u
#define EXIF_STEM_SLOTS          8u

typedef int (*fn_fsys_open_t)(const char *path, int *out_fh, int mode);
typedef int (*fn_fsys_read_t)(int fh, void *buf, uint32_t size);
typedef int (*fn_fsys_write_t)(int fh, const void *buf, uint32_t size);
typedef int (*fn_fsys_seek_t)(int fh, int64_t off, int whence, int64_t *out_pos);
typedef int (*fn_fsys_close_t)(int fh);

typedef struct {
    char path[EXIF_PATH_MAX];
    char tag[56];
    int  fh;
    uint32_t enq_tick;
    uint32_t retries;
    volatile uint32_t closed;
    volatile uint32_t ready;
} ExifWriteJob;

typedef struct {
    char stem[EXIF_PATH_MAX];
    uint8_t mask;
    uint32_t age;
} ExifStemEntry;

static uint32_t g_exif_lo;
static uint32_t g_exif_vb;
static volatile uint32_t g_exif_inited;
static volatile uint32_t g_exif_hook_ok;
static volatile uint32_t g_exif_cfg_loaded;
static volatile uint32_t g_exif_enabled = 1u;
static volatile uint32_t g_pb_hist_active;
static volatile uint32_t g_pb_seq;
static volatile uint32_t g_pb_sync_seq;
static volatile uint32_t g_photo_write_seq;
static volatile uint32_t g_exif_drop_cnt;
static volatile uint32_t g_exif_worker_tick;
static volatile uint32_t g_pb_lock;
static volatile uint32_t g_hdr_lock;
static char g_pb_path[EXIF_PATH_MAX];
static char g_pb_cached_tag[40];

static fn_fsys_open_t  g_real_fsys_open;
static fn_fsys_close_t g_real_fsys_close;
static ExifWriteJob g_jobs[EXIF_WRITE_SLOTS];
static volatile uint32_t g_job_head;
static uint8_t g_exif_hdr_buf[65536]; /* Single worker-only header buffer in BSS */

static inline long exif_sys3(long n, long a, long b, long c)
{
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    register long r7 __asm__("r7") = n;
    __asm__ volatile("svc #0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
    return r0;
}

#ifdef ZVC_FLIGHT_DIAG
static void exif_diag_log(const char *tag, uint32_t a, uint32_t b, int32_t rc)
{
    char buf[96];
    int n = 0;
    while (tag[n] && n < 32) { buf[n] = tag[n]; n++; }
    buf[n++] = ' ';
    static const char H[] = "0123456789abcdef";
    for (int s = 28; s >= 0; s -= 4) buf[n++] = H[(a >> s) & 0xf];
    buf[n++] = ' ';
    for (int s = 28; s >= 0; s -= 4) buf[n++] = H[(b >> s) & 0xf];
    buf[n++] = ' ';
    uint32_t u = (uint32_t)rc;
    for (int s = 28; s >= 0; s -= 4) buf[n++] = H[(u >> s) & 0xf];
    buf[n++] = '\n';
    int fd = (int)exif_sys3(5, (long)"/setting/zvc/fb.log", 0x441, 0600);
    if (fd >= 0) {
        exif_sys3(4, fd, (long)buf, n);
        exif_sys3(6, fd, 0, 0);
    }
}
#else
#define exif_diag_log(tag, a, b, rc) ((void)0)
#endif

static uint32_t exif_plt(uint32_t base, uint32_t off)
{
    uint32_t addr = base + off;
    return addr + (*(const uint32_t *)(uintptr_t)addr == 0x46c04778u ? 4u : 0u);
}

static char exif_upper(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
}

static int exif_is_dcim_photo(const char *path, int *out_is_arw)
{
    if (!path) return 0;
    int has_dcim = 0;
    uint32_t len = 0u;
    while (path[len] && len < EXIF_PATH_MAX - 1u) {
        if (!has_dcim &&
            (len == 0u || path[len - 1u] == '/' || path[len - 1u] == '\\') &&
            exif_upper(path[len]) == 'D' && exif_upper(path[len + 1u]) == 'C' &&
            exif_upper(path[len + 2u]) == 'I' && exif_upper(path[len + 3u]) == 'M' &&
            (path[len + 4u] == '/' || path[len + 4u] == '\\')) {
            has_dcim = 1;
        }
        len++;
    }
    if (!has_dcim || len < 8u || path[len - 4u] != '.') return 0;
    char e0 = exif_upper(path[len - 3u]);
    char e1 = exif_upper(path[len - 2u]);
    char e2 = exif_upper(path[len - 1u]);
    if (e0 == 'J' && e1 == 'P' && e2 == 'G') {
        if (out_is_arw) *out_is_arw = 0;
        return 1;
    }
    if (e0 == 'A' && e1 == 'R' && e2 == 'W') {
        if (out_is_arw) *out_is_arw = 1;
        return 1;
    }
    return 0;
}

static char *exif_app_str(char *p, char *end, const char *s)
{
    while (*s && p < end) *p++ = *s++;
    return p;
}

static char *exif_app_signed(char *p, char *end, const char *pfx, int val)
{
    if (val == 0 || p + 4 >= end) return p;
    p = exif_app_str(p, end, pfx);
    if (val > 0 && p < end) *p++ = '+';
    else if (val < 0 && p < end) { *p++ = '-'; val = -val; }
    if (val >= 10 && p < end) *p++ = (char)('0' + (val / 10));
    if (p < end) *p++ = (char)('0' + (val % 10));
    return p;
}

static int exif_str_eq_ci(const char *a, const char *b)
{
    while (*a && *b) {
        if (exif_upper(*a) != exif_upper(*b)) return 0;
        a++; b++;
    }
    return *a == '\0' && *b == '\0';
}

static int exif_starts_with_ci(const char *s, const char *p)
{
    while (*p) {
        if (exif_upper(*s) != exif_upper(*p)) return 0;
        s++; p++;
    }
    return 1;
}

/* Match lut_badge.c short 2-4 char code so Playback Histogram shows the exact
 * same compact icon badge as the Custom LUT selector (e.g. NC, CC, FL, P400). */
static void exif_make_lut_code(const char *look_id, const char *look_name, char out[5])
{
    static const char k_exact[] =
        "zv1m2-st\0ST\0" "zv1m2-pt\0PT\0" "zv1m2-nt\0NT\0"
        "zv1m2-vv\0VV\0" "zv1m2-vv2\0VV2\0" "zv1m2-fl\0FL\0"
        "sony-fl2\0FL2\0" "sony-fl3\0FL3\0" "zv1m2-in\0IN\0" "zv1m2-sh\0SH\0"
        "fuji-provia\0PRV\0" "fuji-velvia\0VLV\0" "fuji-astia\0AST\0"
        "fuji-cc\0CC\0" "fuji-nc\0NC\0" "fuji-nn\0NN\0"
        "fuji-reala\0RLA\0" "fuji-pnhi\0PNH\0" "fuji-pnstd\0PNS\0"
        "fuji-eterna\0ETR\0" "fuji-ebb\0EBB\0" "fuji-acros\0ACR\0"
        "kodak-portra-160\0P160\0" "kodak-portra-400\0P400\0" "kodak-portra-800\0P800\0"
        "kodak-gold-200\0G200\0" "kodak-ektar-100\0E100\0" "kodak-ultramax-400\0U400\0"
        "kodak-colorplus-200\0C200\0" "kodak-ektachrome-e100\0EKT\0" "kodak-2383\0" "2383\0"
        "kodak-trix-400\0TX4\0" "kodak-tmax-100\0TM1\0" "kodak-tmax-400\0TM4\0"
        "kodak-tmax-p3200\0" "3200\0" "kodak-double-x\0XX\0" "cinestill-800t\0" "800T\0"
        "leica-m9-standard\0M9\0" "leica-m9-embedded\0M9E\0"
        "leica-m10r-standard\0M10R\0" "leica-m8-standard\0M8\0"
        "leica-dlux7-standard\0STD\0" "leica-dlux7-natural\0NAT\0"
        "leica-dlux7-portrait\0PRT\0" "leica-dlux7-vivid\0VVD\0"
        "leica-dlux7-scenery\0SCN\0" "leica-dlux7-mono\0BW\0"
        "leica-dlux7-mono-hc\0HC\0" "leica-dlux7-mono-hc-plus\0HC+\0"
        "ricoh-gr-pos\0POS\0" "ricoh-gr-neg\0NEG\0"
        "ricoh-gr-standard\0STD\0" "ricoh-gr-vivid\0VVD\0"
        "ricoh-gr-mono\0BW\0" "ricoh-gr-soft-mono\0SBW\0\0";
    static const char k_brand[] =
        "zv1m2-\0sony-\0fuji-\0kodak-\0ricoh-gr-\0ricoh-\0"
        "leica-\0cinestill-\0agfa-\0ilford-\0nikon-\0canon-\0\0";

    out[0] = 'L'; out[1] = 'U'; out[2] = 'T'; out[3] = '\0'; out[4] = '\0';
    const char *src = (look_id && look_id[0]) ? look_id : look_name;
    if (!src || !src[0]) return;

    for (const char *p = k_exact; *p; ) {
        const char *key = p;
        while (*p) p++;
        p++;
        const char *val = p;
        while (*p) p++;
        p++;
        if (exif_str_eq_ci(src, key)) {
            uint32_t j = 0u;
            while (j < 4u && val[j]) { out[j] = val[j]; j++; }
            out[j] = '\0';
            return;
        }
    }
    const char *s = src;
    for (const char *p = k_brand; *p; ) {
        const char *pref = p;
        uint32_t len = 0u;
        while (*p) { p++; len++; }
        p++;
        if (exif_starts_with_ci(s, pref)) { s += len; break; }
    }
    char buf[5] = {0, 0, 0, 0, 0};
    uint32_t n = 0u;
    for (const char *p = s; *p && n < 4u; p++) {
        char c = exif_upper(*p);
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '+') buf[n++] = c;
    }
    if (n >= 2u) {
        for (uint32_t i = 0u; i < 5u; i++) out[i] = buf[i];
    }
}

/* Format active custom LUT + short badge code + non-default adjustments into <=55 ASCII bytes */
static int exif_build_current_lut_tag(char out[56])
{
    u32 sel = g_lv.saved_sel;
    if (sel == 0u || sel >= g_lv.num_slots || sel >= NUM_SLOTS) return 0;
    /* Skip tagging when zvc_fl4 is bypassing LUT due to active PP or PE. */
    if (exif_sys3(4, 0x7E59L /* ZVC_FD_STAT */, 0, 1) > 0) return 0;
    const char *name = g_lv.look_names[sel];
    if (!name[0]) return 0;

    char code[5];
    exif_make_lut_code(g_lv.look_ids[sel], name, code);

    char *p = out;
    char *end = out + 55;
    p = exif_app_str(p, end, "LUT:[");
    p = exif_app_str(p, end, code);
    p = exif_app_str(p, end, "] ");
    for (uint32_t i = 0; name[i] && i < 24u && p < end; i++) {
        uint8_t c = (uint8_t)name[i];
        if (c >= 0x20u && c <= 0x7eu) *p++ = (char)c;
    }
    ZvcLookAdjust a = g_lv.saved_adjust[sel];
    if (a.strength10 >= 1u && a.strength10 < 10u && p + 4 < end) {
        p = exif_app_str(p, end, " S");
        *p++ = (char)('0' + a.strength10);
        *p++ = '0';
    }
    p = exif_app_signed(p, end, " C",  (int)a.contrast);
    p = exif_app_signed(p, end, " Sa", (int)a.saturation);
    p = exif_app_signed(p, end, " H",  (int)a.highlights);
    p = exif_app_signed(p, end, " Sh", (int)a.shadows);
    if (a.fade > 0u && a.fade <= 9u && p + 3 < end) {
        p = exif_app_str(p, end, " F");
        *p++ = (char)('0' + a.fade);
    }
    *p = '\0';
    return (p > out + 4);
}

#ifdef ZVC_FLIGHT_DIAG
static uint32_t g_exif_enq_log;
static uint32_t g_exif_pb_log;
#endif
static volatile unsigned char g_stem_lock;
static ExifStemEntry g_stem_table[EXIF_STEM_SLOTS];
static uint32_t g_stem_age_seq;

/* Deduplicate RAW+JPEG pairs across up to EXIF_STEM_SLOTS interleaved stems (e.g. A.ARW, B.ARW, A.JPG, B.JPG)
 * under an atomic spinlock so g_photo_write_seq increments strictly once per physical shutter shot. */
static int exif_register_shot_stem(const char *path, int is_arw)
{
    uint32_t plen = 0u;
    while (path[plen] && plen < EXIF_PATH_MAX - 1u) plen++;
    uint32_t slen = (plen > 4u) ? (plen - 4u) : plen;
    uint8_t ext_bit = is_arw ? 2u : 1u;
    int is_pair_second = 0;

    while (__atomic_test_and_set(&g_stem_lock, __ATOMIC_ACQUIRE)) {}
    for (uint32_t s = 0u; s < EXIF_STEM_SLOTS; s++) {
        if (g_stem_table[s].mask != 0u && (g_stem_table[s].mask & ext_bit) == 0u) {
            uint32_t k = 0u;
            while (k < slen && g_stem_table[s].stem[k] == exif_upper(path[k])) k++;
            if (k == slen && g_stem_table[s].stem[k] == '\0') {
                g_stem_table[s].stem[0] = '\0';
                g_stem_table[s].mask = 0u;
                g_stem_table[s].age = 0u;
                is_pair_second = 1;
                break;
            }
        }
    }
    if (!is_pair_second) {
        uint32_t target = 0u;
        uint32_t oldest = 0xffffffffu;
        for (uint32_t s = 0u; s < EXIF_STEM_SLOTS; s++) {
            if (g_stem_table[s].mask == 0u) {
                target = s;
                break;
            }
            if (g_stem_table[s].age < oldest) {
                oldest = g_stem_table[s].age;
                target = s;
            }
        }
        for (uint32_t k = 0u; k < slen; k++)
            g_stem_table[target].stem[k] = exif_upper(path[k]);
        g_stem_table[target].stem[slen] = '\0';
        g_stem_table[target].mask = ext_bit;
        g_stem_table[target].age = ++g_stem_age_seq;
    }
    __atomic_clear(&g_stem_lock, __ATOMIC_RELEASE);
    return is_pair_second;
}

static int lut_exif_fsys_close(int fh)
{
    fn_fsys_close_t real_close = g_real_fsys_close;
    if (!real_close) {
        real_close = (fn_fsys_close_t)exif_plt(g_exif_lo, EXIF_LIBOBJ_FSYS_CLOSE);
    }
    int rc = real_close(fh);
    if (fh >= 0) {
        for (uint32_t s = 0u; s < EXIF_WRITE_SLOTS; s++) {
            if (__atomic_load_n(&g_jobs[s].ready, __ATOMIC_ACQUIRE) == 1u &&
                g_jobs[s].fh == fh) {
                __atomic_store_n(&g_jobs[s].closed, 1u, __ATOMIC_RELEASE);
            }
        }
    }
    return rc;
}

/* ---- Fsys_Open GOT Hook (zero-blocking!) ---- */
static int lut_exif_fsys_open(const char *path, int *out_fh, int mode)
{
    fn_fsys_open_t real_fn = g_real_fsys_open;
    if (!real_fn) return -1;
    int rc = real_fn(path, out_fh, mode);
    if (rc == 0 && path) {
        int is_arw = 0;
        if (exif_is_dcim_photo(path, &is_arw)) {
            if (mode & 2) {
                if (!exif_register_shot_stem(path, is_arw)) {
                    __atomic_fetch_add(&g_photo_write_seq, 1u, __ATOMIC_RELEASE);
                }
                /* Photo opened for writing -> enqueue in-place EXIF UserComment tag */
                if (__atomic_load_n(&g_exif_enabled, __ATOMIC_RELAXED)) {
                    char tag[56];
                    int has_tag = exif_build_current_lut_tag(tag);
#ifdef ZVC_FLIGHT_DIAG
                    if (g_exif_enq_log < 12u) {
                        g_exif_enq_log++;
                        exif_diag_log("exif_enq", (uint32_t)mode, g_lv.saved_sel, has_tag);
                    }
#endif
                    if (has_tag) {
                        uint32_t start = __atomic_load_n(&g_job_head, __ATOMIC_RELAXED);
                        int enqueued = 0;
                        int opened_fh = out_fh ? *out_fh : -1;
                        uint32_t now_tick = __atomic_load_n(&g_exif_worker_tick, __ATOMIC_RELAXED);
                        for (uint32_t k = 0u; k < EXIF_WRITE_SLOTS; k++) {
                            uint32_t slot = (start + k) % EXIF_WRITE_SLOTS;
                            uint32_t expected = 0u;
                            if (__atomic_compare_exchange_n(&g_jobs[slot].ready, &expected, 2u, 0,
                                                            __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
                                __atomic_store_n(&g_job_head, slot + 1u, __ATOMIC_RELAXED);
                                uint32_t i = 0u;
                                while (path[i] && i < EXIF_PATH_MAX - 1u) { g_jobs[slot].path[i] = path[i]; i++; }
                                g_jobs[slot].path[i] = '\0';
                                for (uint32_t j = 0; j < 56u; j++) g_jobs[slot].tag[j] = tag[j];
                                g_jobs[slot].fh = opened_fh;
                                g_jobs[slot].enq_tick = now_tick;
                                g_jobs[slot].retries = 0u;
                                __atomic_store_n(&g_jobs[slot].closed, 0u, __ATOMIC_RELAXED);
                                __atomic_store_n(&g_jobs[slot].ready, 1u, __ATOMIC_RELEASE);
                                enqueued = 1;
                                break;
                            }
                        }
                        if (!enqueued) {
                            __atomic_fetch_add(&g_exif_drop_cnt, 1u, __ATOMIC_RELAXED);
                            exif_diag_log("exif_q_full", EXIF_WRITE_SLOTS,
                                          __atomic_load_n(&g_exif_drop_cnt, __ATOMIC_RELAXED), 0);
                        }
                    }
                }
            } else if (g_exif_vb &&
                       ((int (*)(void))(uintptr_t)(g_exif_vb + EXIF_VIEW_PB_EXIST))() != 0) {
                /* Photo opened for Playback -> record path for Histogram LUT HUD */
                if (__sync_lock_test_and_set(&g_pb_lock, 1u) == 0u) {
                    uint32_t i = 0u;
                    while (path[i] && i < EXIF_PATH_MAX - 1u) { g_pb_path[i] = path[i]; i++; }
                    g_pb_path[i] = '\0';
                    __atomic_fetch_add(&g_pb_seq, 1u, __ATOMIC_RELEASE);
                    __sync_lock_release(&g_pb_lock);
                }
            }
        }
    }
    return rc;
}

static int exif_read_pb_lut_tag(const char *path, char out[40]);

static volatile uint32_t g_pb_sync_busy = 0u;

/* Ensure g_pb_cached_tag matches the currently opened Playback photo (g_pb_seq),
 * arming g_osd_pb_text whenever the photo carries an EXIF LUT tag.
 * MUST be called synchronously from Sony's Playback UI thread only (never from
 * exif_worker) so Fsys_Open/Fsys_Close never races with rapid Playback Delete
 * or Image Database (MDB) updates. */
static void exif_sync_pb_tag_now(void)
{
    if (__sync_lock_test_and_set(&g_pb_sync_busy, 1u) != 0u) return;
    uint32_t cur_seq = __atomic_load_n(&g_pb_seq, __ATOMIC_ACQUIRE);
    if (cur_seq != __atomic_load_n(&g_pb_sync_seq, __ATOMIC_ACQUIRE)) {
        char local_path[EXIF_PATH_MAX];
        local_path[0] = '\0';
        if (__sync_lock_test_and_set(&g_pb_lock, 1u) == 0u) {
            for (uint32_t k = 0; k < EXIF_PATH_MAX; k++) local_path[k] = g_pb_path[k];
            __sync_lock_release(&g_pb_lock);
        }
        if (local_path[0]) {
            if (!exif_read_pb_lut_tag(local_path, g_pb_cached_tag)) {
                g_pb_cached_tag[0] = '\0';
            }
            __atomic_store_n(&g_pb_sync_seq, cur_seq, __ATOMIC_RELEASE);
        }
    }
    if (g_pb_cached_tag[0]) {
        __atomic_store_n(&g_pb_hist_active, 1u, __ATOMIC_RELEASE);
        zvc_osd_hud_set_pb_text(g_pb_cached_tag);
    } else {
        __atomic_store_n(&g_pb_hist_active, 0u, __ATOMIC_RELEASE);
        zvc_osd_hud_set_pb_text((const char *)0);
    }
    __sync_lock_release(&g_pb_sync_busy);
}

/* ---- ACT_IconCreativeStylePb::WidgetUpdateSync Hook (+0x81f8f8) ---- */
__attribute__((used))
static uint32_t exif_on_cs_pb_update(void)
{
    int disp_mode = zvc_osd_hud_pb_layout_mode();
#ifdef ZVC_FLIGHT_DIAG
    if (g_exif_pb_log < 24u) exif_diag_log("exif_cspb_hit", (uint32_t)disp_mode, g_pb_seq, 0);
#endif
    /* Only open/read DCIM photo EXIF on-demand when actually on Mode 2 (Histogram)
     * so normal Playback (WithInfo / Fullscreen) performs zero extra Fsys_Open calls. */
    if (disp_mode == 2) {
        exif_sync_pb_tag_now();
    }
    return g_exif_vb + EXIF_VIEW_CS_PB_RESUME;
}

__attribute__((naked, target("thumb")))
static void exif_cs_pb_trampoline(void)
{
    __asm__ volatile(
        "push {r0, r1, r2, r3, lr}\n"
        "bl   exif_on_cs_pb_update\n"
        "mov  r12, r0\n"
        "pop  {r0, r1, r2, r3, lr}\n"
        "push {r3, r4, r7, lr}\n"
        "mov  r4, r0\n"
        "movs r3, #1\n"
        "add  r7, sp, #0\n"
        "bx   r12\n"
    );
}

static void exif_hook_cs_pb(uint32_t vb)
{
    uint32_t target = vb + EXIF_VIEW_CS_PB_UPDATE;
    const uint32_t *orig = (const uint32_t *)(uintptr_t)target;
    /* Exact 8B prologue: b598 4604 2301 af00 */
    if (orig[0] != 0x4604b598u || orig[1] != 0xaf002301u) {
        exif_diag_log("exif_cspb_bad", orig[0], orig[1], (int32_t)target);
        return;
    }
    uint32_t page = target & ~0xfffu;
    if (exif_sys3(125, (long)page, 4096, 7) != 0) return;
    volatile uint32_t *patch = (volatile uint32_t *)(uintptr_t)target;
    patch[0] = 0xf000f8dfu;
    patch[1] = ((uint32_t)(uintptr_t)&exif_cs_pb_trampoline) | 1u;
    __asm__ volatile("dsb" ::: "memory");
    exif_sys3(0xf0002, (long)target, (long)(target + 8u), 0);
    exif_sys3(125, (long)page, 4096, 5);
    exif_diag_log("exif_cspb_ok", target, patch[1], 0);
}

/* ---- Portable ELF PT_DYNAMIC GOT Hook for Fsys_Open (0 hardcoded GOT offsets) ---- */
static int exif_str_eq(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static int exif_hook_got_fsys_open(uint32_t elf_base, int do_patch)
{
    if (!elf_base) return -1;
    const uint8_t *eh = (const uint8_t *)(uintptr_t)elf_base;
    if (eh[0] != 0x7fu || eh[1] != 'E' || eh[2] != 'L' || eh[3] != 'F') return -2;

    uint32_t phoff = *(const uint32_t *)(eh + 28u);
    uint16_t phent = *(const uint16_t *)(eh + 42u);
    uint16_t phnum = *(const uint16_t *)(eh + 44u);
    const uint32_t *dyn = (const uint32_t *)0;
    uint32_t img_end = 0u;
    for (uint16_t i = 0; i < phnum; i++) {
        const uint32_t *ph = (const uint32_t *)(eh + phoff + (uint32_t)i * phent);
        if (ph[0] == 1u /* PT_LOAD */) {
            uint32_t seg_end = ph[2] + ph[5]; /* p_vaddr + p_memsz */
            if (seg_end > img_end) img_end = seg_end;
        } else if (ph[0] == 2u /* PT_DYNAMIC */) {
            dyn = (const uint32_t *)(uintptr_t)(elf_base + ph[2]);
        }
    }
    if (!dyn) return -3;
    if (!img_end) img_end = 0x00200000u;

    uint32_t jmprel = 0u, pltrelsz = 0u, symtab = 0u, strtab = 0u;
    for (uint32_t i = 0; dyn[i] != 0u; i += 2u) {
        uint32_t tag = dyn[i], val = dyn[i + 1u];
        if (tag == 23u /* DT_JMPREL */)   jmprel = val;
        else if (tag == 2u /* DT_PLTRELSZ */) pltrelsz = val;
        else if (tag == 6u /* DT_SYMTAB */)   symtab = val;
        else if (tag == 5u /* DT_STRTAB */)   strtab = val;
    }
    if (!jmprel || !pltrelsz || !symtab || !strtab) return -4;
    if (jmprel < elf_base) jmprel += elf_base;
    if (symtab < elf_base) symtab += elf_base;
    if (strtab < elf_base) strtab += elf_base;

    uint32_t nrel = pltrelsz / 8u;
    int found_open = 0;
    for (uint32_t i = 0; i < nrel; i++) {
        const uint32_t *rel = (const uint32_t *)(uintptr_t)(jmprel + i * 8u);
        uint32_t r_off = rel[0];
        uint32_t r_info = rel[1];
        if ((r_info & 0xffu) != 22u /* R_ARM_JUMP_SLOT */) continue;
        uint32_t sym_idx = r_info >> 8;
        const uint32_t *sym = (const uint32_t *)(uintptr_t)(symtab + sym_idx * 16u);
        const char *name = (const char *)(uintptr_t)(strtab + sym[0]);
        if (exif_str_eq(name, "Fsys_Open")) {
            volatile uint32_t *got = (volatile uint32_t *)(uintptr_t)(elf_base + r_off);
            uint32_t orig = *got;
            /* Reject unresolved lazy-binding PLT[0] stubs that point inside elf_base itself! */
            int is_real = (orig != 0u) &&
                          (orig != (uint32_t)(uintptr_t)&lut_exif_fsys_open) &&
                          (orig < elf_base || orig >= elf_base + img_end);
            if (!g_real_fsys_open && is_real) {
                g_real_fsys_open = (fn_fsys_open_t)(uintptr_t)orig;
            }
            if (do_patch && g_real_fsys_open) {
                *got = (uint32_t)(uintptr_t)&lut_exif_fsys_open;
                exif_diag_log("exif_got_ok", elf_base, (uint32_t)(uintptr_t)got,
                              (int32_t)(uint32_t)(uintptr_t)g_real_fsys_open);
            }
            found_open = 1;
        } else if (exif_str_eq(name, "Fsys_Close")) {
            volatile uint32_t *got = (volatile uint32_t *)(uintptr_t)(elf_base + r_off);
            uint32_t orig = *got;
            int is_real = (orig != 0u) &&
                          (orig != (uint32_t)(uintptr_t)&lut_exif_fsys_close) &&
                          (orig < elf_base || orig >= elf_base + img_end);
            if (!g_real_fsys_close && is_real) {
                g_real_fsys_close = (fn_fsys_close_t)(uintptr_t)orig;
            }
            if (do_patch && g_real_fsys_close) {
                *got = (uint32_t)(uintptr_t)&lut_exif_fsys_close;
            }
        }
    }
    return found_open ? 0 : -5;
}

static uint32_t exif_find_so_base(const char *needle)
{
    int fd = (int)exif_sys3(5, (long)"/proc/self/maps", 0, 0);
    if (fd < 0) return 0u;
    char buf[512], line[256];
    int lpos = 0;
    uint32_t found = 0u;
    uint32_t nlen = 0u;
    while (needle[nlen]) nlen++;
    for (;;) {
        long n = exif_sys3(3, fd, (long)buf, sizeof(buf));
        if (n <= 0) break;
        for (long i = 0; i < n; i++) {
            char c = buf[i];
            if (c == '\n') {
                line[lpos] = '\0';
                for (int j = 0; j + (int)nlen <= lpos; j++) {
                    uint32_t k = 0u;
                    while (k < nlen && line[j + (int)k] == needle[k]) k++;
                    if (k == nlen) {
                        uint32_t addr = 0u;
                        for (int h = 0; h < lpos && line[h] != '-'; h++) {
                            char ch = line[h];
                            uint32_t d = (ch >= '0' && ch <= '9') ? (uint32_t)(ch - '0') :
                                         (ch >= 'a' && ch <= 'f') ? (uint32_t)(ch - 'a' + 10) :
                                         (ch >= 'A' && ch <= 'F') ? (uint32_t)(ch - 'A' + 10) : 16u;
                            if (d >= 16u) break;
                            addr = (addr << 4) | d;
                        }
                        if (addr) { found = addr; break; }
                    }
                }
                if (found) break;
                lpos = 0;
            } else if (lpos < (int)sizeof(line) - 1) {
                line[lpos++] = c;
            }
        }
        if (found) break;
    }
    exif_sys3(6, fd, 0, 0);
    return found;
}

/* ---- Standard TIFF/EXIF UserComment (0x9286) Parser (JPG & ARW unified) ---- */
static uint16_t rd16(const uint8_t *p, int le)
{
    return le ? (uint16_t)(p[0] | ((uint16_t)p[1] << 8))
              : (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t rd32(const uint8_t *p, int le)
{
    return le ? ((uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24))
              : (((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]);
}

static uint32_t exif_find_user_comment(const uint8_t *buf, uint32_t len, int is_arw)
{
    uint32_t tiff_off = 0u;
    if (!is_arw) {
        if (len < 16u || buf[0] != 0xffu || buf[1] != 0xd8u) return 0u;
        uint32_t pos = 2u;
        int found = 0;
        while (pos + 10u < len) {
            if (buf[pos] != 0xffu) break;
            uint8_t m = buf[pos + 1u];
            if (m == 0xdau) break;
            uint16_t slen = (uint16_t)(((uint16_t)buf[pos + 2u] << 8) | buf[pos + 3u]);
            if (slen < 2u || pos + 2u + slen > len) break;
            if (m == 0xe1u && buf[pos + 4u] == 'E' && buf[pos + 5u] == 'x' &&
                buf[pos + 6u] == 'i' && buf[pos + 7u] == 'f' &&
                buf[pos + 8u] == 0u && buf[pos + 9u] == 0u) {
                tiff_off = pos + 10u;
                found = 1;
                break;
            }
            pos += 2u + slen;
        }
        if (!found) return 0u;
    }
    if (tiff_off + 16u > len) return 0u;
    const uint8_t *tiff = buf + tiff_off;
    uint32_t tlen = len - tiff_off;
    int le = (tiff[0] == 'I' && tiff[1] == 'I');
    int be = (tiff[0] == 'M' && tiff[1] == 'M');
    if (!le && !be) return 0u;

    uint32_t ifd0 = rd32(tiff + 4u, le);
    if (ifd0 + 2u > tlen) return 0u;
    uint16_t cnt0 = rd16(tiff + ifd0, le);
    uint32_t exif_ifd = 0u;
    for (uint16_t i = 0; i < cnt0; i++) {
        uint32_t eoff = ifd0 + 2u + (uint32_t)i * 12u;
        if (eoff + 12u > tlen) break;
        if (rd16(tiff + eoff, le) == 0x8769u) {
            exif_ifd = rd32(tiff + eoff + 8u, le);
            break;
        }
    }
    if (!exif_ifd || exif_ifd + 2u > tlen) return 0u;
    uint16_t cnt1 = rd16(tiff + exif_ifd, le);
    for (uint16_t i = 0; i < cnt1; i++) {
        uint32_t eoff = exif_ifd + 2u + (uint32_t)i * 12u;
        if (eoff + 12u > tlen) break;
        if (rd16(tiff + eoff, le) == 0x9286u &&
            rd16(tiff + eoff + 2u, le) == 7u &&
            rd32(tiff + eoff + 4u, le) >= 64u) {
            uint32_t val_off = rd32(tiff + eoff + 8u, le);
            if (val_off + 64u <= tlen) {
                return tiff_off + val_off;
            }
        }
    }
    return 0u;
}

/* Returns 1 when terminal (written or permanent skip), 0 when transient (file still flushing -> retry). */
static int exif_process_write_job(const ExifWriteJob *job)
{
    int is_arw = 0;
    if (!exif_is_dcim_photo(job->path, &is_arw) || !g_real_fsys_open) return 1;

    fn_fsys_read_t  f_read  = (void *)exif_plt(g_exif_lo, EXIF_LIBOBJ_FSYS_READ);
    fn_fsys_write_t f_write = (void *)exif_plt(g_exif_lo, EXIF_LIBOBJ_FSYS_WRITE);
    fn_fsys_seek_t  f_seek  = (void *)exif_plt(g_exif_lo, EXIF_LIBOBJ_FSYS_SEEK);
    fn_fsys_close_t f_close = g_real_fsys_close ? g_real_fsys_close : (void *)exif_plt(g_exif_lo, EXIF_LIBOBJ_FSYS_CLOSE);

    if (__sync_lock_test_and_set(&g_hdr_lock, 1u) != 0u) return 0;

    /* Step 1: Open RO (mode=0, verified on ZV-E10) to locate & verify all-zero UserComment */
    int fh = -1;
    int orc = g_real_fsys_open(job->path, &fh, 0 /* RO */);
    if (orc != 0 || fh < 0) {
        __sync_lock_release(&g_hdr_lock);
        exif_diag_log("exif_ro_fail", (uint32_t)is_arw, (uint32_t)fh, orc);
        return 0;
    }

    int rd = f_read(fh, g_exif_hdr_buf, sizeof(g_exif_hdr_buf));
    f_close(fh);
    if (rd <= 256) {
        __sync_lock_release(&g_hdr_lock);
        exif_diag_log("exif_rd_short", (uint32_t)is_arw, 0u, rd);
        return 0;
    }

    uint32_t uoff = exif_find_user_comment(g_exif_hdr_buf, (uint32_t)rd, is_arw);
    if (!uoff) {
        __sync_lock_release(&g_hdr_lock);
        exif_diag_log("exif_no_tag", (uint32_t)rd, (uint32_t)is_arw, 0);
        return 0;
    }
    for (uint32_t k = 0; k < 64u; k++) {
        if (g_exif_hdr_buf[uoff + k] != 0u) {
            uint32_t b0 = (uint32_t)g_exif_hdr_buf[uoff];
            __sync_lock_release(&g_hdr_lock);
            exif_diag_log("exif_nonzero", uoff, b0, 0);
            return 1;
        }
    }
    __sync_lock_release(&g_hdr_lock);

    /* Step 2: Open for in-place write (Sony mode=2 is write-only; fallback 3=R/W) */
    uint8_t payload[64];
    for (uint32_t k = 0; k < 64u; k++) payload[k] = 0u;
    payload[0] = 'A'; payload[1] = 'S'; payload[2] = 'C';
    payload[3] = 'I'; payload[4] = 'I';
    for (uint32_t k = 0; k < 55u && job->tag[k]; k++) {
        payload[8u + k] = (uint8_t)job->tag[k];
    }

    fh = -1;
    orc = g_real_fsys_open(job->path, &fh, 2 /* WO/RW */);
    if (orc != 0 || fh < 0) {
        fh = -1;
        orc = g_real_fsys_open(job->path, &fh, 3 /* RW fallback */);
    }
    if (orc != 0 || fh < 0) {
        exif_diag_log("exif_wo_fail", uoff, (uint32_t)is_arw, orc);
        return 0;
    }

    int64_t pos = 0;
    int src = f_seek(fh, (int64_t)uoff, 0 /* SEEK_SET */, &pos);
    int done = 0;
    if (src == 0) {
        int wr = f_write(fh, payload, 64u);
        done = (wr == 64) ? 1 : 0;
        exif_diag_log("exif_wrote", uoff, (uint32_t)is_arw, wr);
    } else {
        exif_diag_log("exif_seek_fail", uoff, (uint32_t)is_arw, src);
    }
    f_close(fh);
    return done;
}

static int exif_read_pb_lut_tag(const char *path, char out[40])
{
    int is_arw = 0;
    if (!exif_is_dcim_photo(path, &is_arw) || !g_real_fsys_open) return 0;

    fn_fsys_read_t  f_read  = (void *)exif_plt(g_exif_lo, EXIF_LIBOBJ_FSYS_READ);
    fn_fsys_close_t f_close = g_real_fsys_close ? g_real_fsys_close : (void *)exif_plt(g_exif_lo, EXIF_LIBOBJ_FSYS_CLOSE);

    int fh = -1;
    if (g_real_fsys_open(path, &fh, 0 /* RO */) != 0 || fh < 0) return 0;

    if (__sync_lock_test_and_set(&g_hdr_lock, 1u) != 0u) {
        f_close(fh);
        return 0;
    }
    int rd = f_read(fh, g_exif_hdr_buf, sizeof(g_exif_hdr_buf));
    f_close(fh);
    if (rd <= 256) {
        __sync_lock_release(&g_hdr_lock);
        return 0;
    }

    uint32_t uoff = exif_find_user_comment(g_exif_hdr_buf, (uint32_t)rd, is_arw);
#ifdef ZVC_FLIGHT_DIAG
    if (g_exif_pb_log < 12u) {
        g_exif_pb_log++;
        uint32_t head = uoff ? ((uint32_t)g_exif_hdr_buf[uoff] << 24 |
                                (uint32_t)g_exif_hdr_buf[uoff + 8u] << 16 |
                                (uint32_t)g_exif_hdr_buf[uoff + 9u] << 8 |
                                (uint32_t)g_exif_hdr_buf[uoff + 10u]) : 0u;
        exif_diag_log("exif_pb_rd", (uint32_t)rd, uoff, (int32_t)head);
    }
#endif
    int found = 0;
    if (uoff) {
        const uint8_t *p = g_exif_hdr_buf + uoff;
        if (p[0] == 'A' && p[1] == 'S' && p[2] == 'C' && p[3] == 'I' && p[4] == 'I' &&
            p[8] == 'L' && p[9] == 'U' && p[10] == 'T' && p[11] == ':') {
            /* Format for Playback Histogram compact blue icon badge: "BADGE <CODE>" */
            out[0] = 'B'; out[1] = 'A'; out[2] = 'D'; out[3] = 'G'; out[4] = 'E'; out[5] = ' ';
            uint32_t n = 6u;
            if (p[12] == '[') {
                for (uint32_t k = 13u; k < 20u && p[k] && p[k] != ']' && n < 10u; k++) {
                    out[n++] = (char)p[k];
                }
            } else {
                /* Backward-compatible fallback for photos tagged before [CODE] format:
                 * derive 2-4 char initials/uppercase code cleanly without truncating spaces. */
                char raw[25];
                uint32_t r = 0u;
                for (uint32_t k = 12u; k < 64u && p[k] && r < 24u; k++) {
                    if (p[k] == ' ' && k + 2u < 64u &&
                        ((p[k + 1u] == 'S' && (p[k + 2u] >= '1' && p[k + 2u] <= '9')) ||
                         (p[k + 1u] == 'C' && (p[k + 2u] == '+' || p[k + 2u] == '-')) ||
                         (p[k + 1u] == 'H' && (p[k + 2u] == '+' || p[k + 2u] == '-')) ||
                         (p[k + 1u] == 'F' && (p[k + 2u] >= '1' && p[k + 2u] <= '9')))) {
                        break;
                    }
                    raw[r++] = (char)p[k];
                }
                raw[r] = '\0';
                /* Try initials of words first (e.g. "Classic Chrome" -> "CC", "Classic Negative" -> "CN") */
                char code[5] = {0, 0, 0, 0, 0};
                uint32_t cn = 0u;
                int word_start = 1;
                for (uint32_t k = 0u; k < r && cn < 4u; k++) {
                    char c = exif_upper(raw[k]);
                    if (c == ' ' || c == '-' || c == '_') {
                        word_start = 1;
                    } else if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '+') {
                        if (word_start) { code[cn++] = c; word_start = 0; }
                    }
                }
                if (cn < 2u) {
                    cn = 0u;
                    for (uint32_t k = 0u; k < r && cn < 4u; k++) {
                        char c = exif_upper(raw[k]);
                        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '+') code[cn++] = c;
                    }
                }
                for (uint32_t k = 0u; k < cn && n < 10u; k++) out[n++] = code[k];
            }
            out[n] = '\0';
            found = (n > 6u);
        }
    }
    __sync_lock_release(&g_hdr_lock);
    return found;
}

static void *exif_worker(void *arg)
{
    (void)arg;
    int (*uslp)(uint32_t) = (void *)exif_plt(g_exif_lo, EXIF_LIBOBJ_USLEEP);
    uint32_t last_pb_seq = 0u;
    int pb_hud_shown = 0;
    char cached_pb_tag[40];
    cached_pb_tag[0] = '\0';

    for (;;) {
        uint32_t tick = __atomic_add_fetch(&g_exif_worker_tick, 1u, __ATOMIC_RELAXED);
        int in_pb = g_exif_vb &&
                    ((int (*)(void))(uintptr_t)(g_exif_vb + EXIF_VIEW_PB_EXIST))() != 0;
        int pending = 0;

        /* 1. Drain ready post-capture EXIF write jobs ONLY when not in Playback:
         *    never issue background Fsys_Open/Write while the user may be deleting
         *    photos or updating Sony's Image Database (MDB) in Playback. */
        if (!in_pb) {
            for (uint32_t i = 0; i < EXIF_WRITE_SLOTS; i++) {
                if (__atomic_load_n(&g_jobs[i].ready, __ATOMIC_ACQUIRE) == 1u) {
                    pending = 1;
                    int is_closed = (__atomic_load_n(&g_jobs[i].closed, __ATOMIC_ACQUIRE) != 0u);
                    uint32_t age = tick - g_jobs[i].enq_tick;
                    if (is_closed || age >= 4u) {
                        if (exif_process_write_job(&g_jobs[i]) || ++g_jobs[i].retries >= 24u) {
                            __atomic_store_n(&g_jobs[i].ready, 0u, __ATOMIC_RELEASE);
                        }
                    }
                }
            }
            if (__atomic_load_n(&g_pb_hist_active, __ATOMIC_ACQUIRE) || pb_hud_shown) {
                __atomic_store_n(&g_pb_hist_active, 0u, __ATOMIC_RELEASE);
                zvc_osd_hud_set_pb_text((const char *)0);
                pb_hud_shown = 0;
            }
            g_pb_cached_tag[0] = '\0';
#ifdef ZVC_FLIGHT_DIAG
            last_pb_seq = 0xffffffffu;
#endif
        } else {
            /* Never call exif_sync_pb_tag_now() / Fsys_Open from this background
             * thread during Playback — Histogram LUT badges are synced strictly
             * on Sony's UI thread in exif_on_cs_pb_update() (mode == 2 only). */
            if (__atomic_load_n(&g_pb_hist_active, __ATOMIC_ACQUIRE)) {
                pb_hud_shown = 1;
            }
#ifdef ZVC_FLIGHT_DIAG
            int cur_mode = zvc_osd_hud_pb_layout_mode();
            if ((uint32_t)cur_mode != last_pb_seq && g_exif_pb_log < 32u) {
                last_pb_seq = (uint32_t)cur_mode;
                g_exif_pb_log++;
                exif_diag_log("exif_pb_mode", (uint32_t)cur_mode, g_pb_seq,
                              (int32_t)__atomic_load_n(&g_pb_hist_active, __ATOMIC_RELAXED));
            }
#endif
        }
        (void)last_pb_seq;
        (void)cached_pb_tag;
        uslp(pending ? 25000u : 80000u);
    }
    return (void *)0;
}

static void exif_load_cfg(void)
{
    if (__atomic_load_n(&g_exif_cfg_loaded, __ATOMIC_ACQUIRE)) return;
    int fd = (int)exif_sys3(5, (long)EXIF_CFG_PATH, O_NOFOLLOW | O_NONBLOCK, 0);
    if (fd >= 0) {
        char c = '1';
        if (exif_sys3(3, fd, (long)&c, 1) == 1) {
            __atomic_store_n(&g_exif_enabled, c == '0' ? 0u : 1u, __ATOMIC_RELEASE);
        }
        exif_sys3(6, fd, 0, 0);
    }
    __atomic_store_n(&g_exif_cfg_loaded, 1u, __ATOMIC_RELEASE);
}

int zvc_lut_exif_enabled(void)
{
    exif_load_cfg();
    return __atomic_load_n(&g_exif_enabled, __ATOMIC_ACQUIRE) != 0u;
}

int zvc_lut_exif_set_enabled(int enabled)
{
    uint32_t v = enabled ? 1u : 0u;
    char c = v ? '1' : '0';
    if (zvc_replace_file(EXIF_CFG_PATH, EXIF_CFG_PATH ".tmp", &c, 1u) != 0)
        return -1;
    int sync_rc = zvc_sync_directory(ZVC_SETTINGS);
    __atomic_store_n(&g_exif_enabled, v, __ATOMIC_RELEASE);
    __atomic_store_n(&g_exif_cfg_loaded, 1u, __ATOMIC_RELEASE);
    return sync_rc ? -1 : 0;
}

uint32_t zvc_lut_exif_photo_seq(void)
{
    return __atomic_load_n(&g_photo_write_seq, __ATOMIC_ACQUIRE);
}

int zvc_lut_exif_hook_ready(void)
{
    return __atomic_load_n(&g_exif_hook_ok, __ATOMIC_ACQUIRE) != 0u;
}

uint32_t zvc_lut_exif_drop_count(void)
{
    return __atomic_load_n(&g_exif_drop_cnt, __ATOMIC_ACQUIRE);
}

void zvc_lut_exif_init(uint32_t libobj_base, uint32_t view_base)
{
    if (!libobj_base || !view_base) return;
    const uint8_t *eh = (const uint8_t *)(uintptr_t)libobj_base;
    if (eh[0] != 0x7fu || eh[1] != 'E' || eh[2] != 'L' || eh[3] != 'F') return;
    if (__atomic_exchange_n(&g_exif_inited, 1u, __ATOMIC_ACQ_REL)) return;

    g_exif_lo = libobj_base;
    g_exif_vb = view_base;
    exif_load_cfg();

    zvc_osd_hud_install(libobj_base, view_base);
    uint32_t mpr_base = exif_find_so_base("libmpr.so");
    /* Pass 1: resolve real Fsys_Open address first (skipping unresolved PLT[0] stubs) */
    if (mpr_base) exif_hook_got_fsys_open(mpr_base, 0);
    if (!g_real_fsys_open) exif_hook_got_fsys_open(libobj_base, 0);
    /* Pass 2: only patch GOT slots & spawn worker once g_real_fsys_open is verified valid */
    if (!g_real_fsys_open) {
        exif_diag_log("exif_got_skip", mpr_base, libobj_base, 0);
        __atomic_store_n(&g_exif_inited, 0u, __ATOMIC_RELEASE);
        return;
    }
    if (mpr_base) exif_hook_got_fsys_open(mpr_base, 1);
    exif_hook_got_fsys_open(libobj_base, 1);
    __atomic_store_n(&g_exif_hook_ok, 1u, __ATOMIC_RELEASE);
    exif_hook_cs_pb(view_base);

    uint32_t tid = 0u;
    int (*pcreate)(uint32_t *, void *, void *(*)(void *), void *) = (void *)exif_plt(libobj_base, EXIF_LIBOBJ_PTHREAD_CRT);
    int (*pdetach)(uint32_t) = (void *)exif_plt(libobj_base, EXIF_LIBOBJ_PTHREAD_DET);
    if (pcreate(&tid, (void *)0, exif_worker, (void *)0) == 0) {
        pdetach(tid);
    }
}
