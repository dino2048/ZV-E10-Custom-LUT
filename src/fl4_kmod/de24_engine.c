/* Hardware 24MP Double Exposure engine for ZV-E10-Custom-LUT (zvc_fl4.ko).
 *
 * Production v6.8 architecture (Sony ZV-E10 FW 2.02 & 2.03):
 *   - Idle (disarmed): 0 bytes allocated, VPH untouched, WriteStill returns in <10ns.
 *   - Armed (DE24_CMD_START): on-demand 32KB coherent SA6 workspace + vmalloc Shot1 cache + VPH hook.
 *   - Shot 1: cache mainJpg (<=16MB) + screenNail in Linux vmalloc; decode screenNail -> 640x428 ghost;
 *             wait for post-shutter SRAM settle (+2 frames) -> 0 flash!
 *   - LiveView (30fps SRAM & 60fps DDR): official rcrt_Resize hw YCC decompress/scale with true RTOS
 *             IRQ wakeup (get_tid/tslp_tsk/wup_tsk) + SA6 core[3] blend (all 7 modes!) + Quad-Ring
 *             + 1-frame SRAM<->DDR transition hold.
 *   - Shot 2: official DmmAlloc + PL330 hw DMA + SA6 core[3] 24MP in-place blend + 1.0x native DQT
 *             adaptive encode + screenNail (1616x1080) + EXIF thumJpg (160x120) hardware sync!
 *   - Auto-disarm after Shot 2 when continuous == 0 (single-shot default).
 */
#include <stdint.h>
#include "de24_abi.h"
#include "sa_mle_v5_data.h"

#ifdef ZVC_DE24_LOG
extern int printk(const char *fmt, ...);
static void de24_log_fmt(const char *fmt, ...);
#define DE24_LOG(...) de24_log_fmt(__VA_ARGS__)
#else
#define DE24_LOG(...) do {} while (0)
#endif
extern unsigned long kallsyms_lookup_name(const char *name);

typedef struct __attribute__((packed)) {
    uint32_t input0_axi_addr;
    uint32_t input1_axi_addr;
    uint32_t map_axi_addr;
    uint32_t output_axi_addr;
    uint32_t blend_mode;
    uint32_t weight_mean_flag;
    uint32_t weight_mean_val;
    uint32_t width;
    uint32_t height;
    uint32_t input0_stride_px;
    uint32_t input1_stride_px;
    uint32_t output_stride_px;
    uint32_t sfr_mode;
    uint32_t reserved;
    uint8_t  pad[200];
} De24SAParam;

typedef struct {
    uint32_t size;
    uint32_t src_addr;
    uint32_t dst_addr;
} De24DmaInfo;

typedef struct {
    uint32_t ch;
    uint32_t num;
    uint32_t info_pa;
    void    (*callback)(int err, void *cookies);
    void    *cookies;
    uint32_t priv[8];
} De24DmaReq;

typedef void *(*fn_dma_alloc_t)(void *dev, uint32_t size, uint32_t *dma_handle, uint32_t gfp);
typedef void  (*fn_dma_free_t)(void *dev, uint32_t size, void *cpu_addr, uint32_t dma_handle);
typedef void *(*fn_vmalloc_t)(unsigned long size);
typedef void  (*fn_vfree_t)(const void *addr);
typedef void *(*fn_memcpy_t)(void *dst, const void *src, unsigned long n);
typedef void  (*fn_msleep_t)(unsigned int msecs);
typedef void  (*fn_usleep_range_t)(unsigned long min, unsigned long max);
#ifdef ZVC_DE24_LOG
typedef struct { long tv_sec; long tv_usec; } De24Timeval;
typedef void  (*fn_gettimeofday_t)(De24Timeval *tv);
typedef void *(*fn_filp_open_t)(const char *path, int flags, int mode);
typedef int   (*fn_filp_close_t)(void *filp, void *id);
typedef long  (*fn_vfs_write_t)(void *filp, const char *buf, unsigned long count, long long *pos);
typedef int   (*fn_vsnprintf_t)(char *buf, unsigned long size, const char *fmt, __builtin_va_list args);
#endif
typedef unsigned long (*fn_copy_u_t)(void *to, const void *from, unsigned long n);
typedef uint32_t (*fn_conv_t)(uint32_t addr, uint32_t a1, uint32_t a2);
typedef uint32_t (*fn_jopen_t)(uint32_t mode, void *cb);
typedef uint32_t (*fn_jclose_t)(uint32_t uid, void *cb);
typedef uint32_t (*fn_jenc_t)(uint32_t uid, void *param);
typedef uint32_t (*fn_jana_t)(uint32_t uid, void *param);
typedef uint32_t (*fn_jdec_t)(uint32_t uid, void *param);
typedef void     (*fn_qtab_t)(uint32_t *out2);
typedef int      (*fn_alloc_msg_t)(uint32_t mbx, uint32_t **out_ptr, uint32_t size, uint32_t opt);
typedef int      (*fn_send_msg_t)(uint32_t mbx, uint32_t *ptr);
typedef int      (*fn_dmm_alloc_t)(uint32_t type, uint32_t flags, uint32_t tmo, void *out, uint32_t a5);
typedef int      (*fn_dmm_open_t)(uint32_t hdl, uint32_t a2, uint32_t a3, void *out, uint32_t a5);
typedef int      (*fn_dmm_close_t)(uint32_t hdl, uint32_t a2);
typedef int      (*fn_dmm_free_t)(uint32_t hdl, uint32_t flags, uint32_t a3);
typedef int      (*fn_dma330_t)(void *req);
typedef void     (*fn_sa_w2_t)(int core, uint32_t val);
typedef void     (*fn_sa_mbx_t)(int core, uint32_t idx, uint32_t val);
typedef uint32_t *(*fn_get_vph_t)(void);
typedef uint32_t  (*fn_vph_upd_t)(void *self, void *vph_param_0x90, uint32_t flag);
typedef int       (*fn_rcrt_resize_t)(void *req_200b, void *cb_fn, uint32_t *out_seq);
typedef int       (*fn_get_tid_t)(int *out_tid);
typedef int       (*fn_tslp_tsk_t)(uint32_t tmout);
typedef int       (*fn_wup_tsk_t)(int tid);

#define LV_W             640u
#define LV_H             428u
#define LV_SA6_W         640u
#define LV_SA6_H         432u
#define LV_RING_STRIDE   0x00090000u

#define S1_MAIN_CAP_HI   (24u * 1024u * 1024u)
#define S1_MAIN_CAP_MID  (16u * 1024u * 1024u)
#define S1_MAIN_CAP_LO   (10u * 1024u * 1024u)
#define S1_SCRN_CAP      (2u  * 1024u * 1024u)
#define S2_THUM_CAP      (64u * 1024u)
#define S2_MAIN_ENC_MAX  0x01800000u

static fn_dma_alloc_t g_dalloc;
static fn_dma_free_t  g_dfree;
static fn_vmalloc_t   g_vmalloc;
static fn_vfree_t     g_vfree;
static fn_memcpy_t    g_kmemcpy;
static fn_msleep_t    g_msleep;
static fn_usleep_range_t g_usleep_range;
#ifdef ZVC_DE24_LOG
static fn_gettimeofday_t g_gettimeofday;
static fn_filp_open_t    g_filp_open;
static fn_filp_close_t   g_filp_close;
static fn_vfs_write_t    g_vfs_write;
static fn_vsnprintf_t    g_vsnprintf;
static char              g_log_line[256];
static uint32_t de_now_ms(void) {
    if (!g_gettimeofday) return 0u;
    De24Timeval tv;
    g_gettimeofday(&tv);
    return (uint32_t)((uint32_t)tv.tv_sec * 1000u + (uint32_t)(tv.tv_usec / 1000));
}
static void de24_log_fmt(const char *fmt, ...) {
    if (!g_vsnprintf) return;
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    int n = g_vsnprintf(g_log_line, sizeof(g_log_line) - 1u, fmt, ap);
    __builtin_va_end(ap);
    if (n <= 0) return;
    if (n >= (int)sizeof(g_log_line)) n = (int)sizeof(g_log_line) - 1;
    g_log_line[n] = '\0';
    printk("%s", g_log_line);
    if (g_filp_open && g_vfs_write && g_filp_close) {
        void *f = g_filp_open("/setting/zvc/de24.log", 0x441, 0600);
        if (f && (unsigned long)f < 0xfffff000u) {
            unsigned long sp_val;
            __asm__ volatile("mov %0, sp" : "=r"(sp_val));
            volatile uint32_t *limit = (volatile uint32_t *)((sp_val & ~0x1fffUL) + 8UL);
            uint32_t old_limit = *limit;
            *limit = 0xffffffffu;
            long long pos = 0;
            g_vfs_write(f, g_log_line, (unsigned long)n, &pos);
            *limit = old_limit;
            g_filp_close(f, (void *)0);
        }
    }
}
#endif
static void de_wait_short(void) {
    if (g_usleep_range) g_usleep_range(200u, 500u);
    else g_msleep(1u);
}
static int de_wait_flag(volatile uint32_t *flag, uint32_t max_ms) {
    uint32_t iters = g_usleep_range ? (max_ms * 3u) : max_ms;
    for (uint32_t i = 0u; i < iters && !__atomic_load_n(flag, __ATOMIC_ACQUIRE); i++) de_wait_short();
    return __atomic_load_n(flag, __ATOMIC_ACQUIRE) ? 1 : 0;
}
static fn_copy_u_t    g_copy_from_user;
static fn_copy_u_t    g_copy_to_user;
static fn_dma330_t    g_dma330;
static int            g_syms_ok;

/* On-demand resources (allocated only while g_armed == 1!) */
static uint8_t       *g_sa_ws;
static uint32_t       g_sa_pa;
static uint8_t       *g_s1_main_buf;
static uint32_t       g_s1_main_cap;
static uint8_t       *g_s1_scrn_buf;
static uint8_t       *g_s2_scrn_tmp;
static uint8_t        g_thum_tmp[S2_THUM_CAP];

static uint32_t      *g_vph_obj;
static uint32_t       g_vph_orig_vtbl;
static fn_vph_upd_t   g_vph_orig_upd;
static uint32_t       g_vph_shadow_vtbl[16] __attribute__((aligned(16)));

#define RC_GEN_MAX      0x3fffffffu
#define RC_CLAIM_BIT    0x80000000u

static uint32_t       g_h_lv = 0xffffu, g_pa_lv, g_sz_lv;
static uint32_t       g_h_lv2 = 0xffffu, g_pa_lv2, g_sz_lv2;
static uint8_t        g_c_lv, g_c_lv2;
static uint8_t        g_rc_req[0xd0] __attribute__((aligned(16)));
static volatile uint32_t g_rc_inflight;
static volatile uint32_t g_rc_req_gen;
static volatile uint32_t g_rc_active_gen;
static volatile uint32_t g_rc_claimed_gen;
static volatile uint32_t g_rc_done;
static volatile uint32_t g_rc_done_gen;
static volatile int      g_rc_err;
static volatile int      g_rc_wait_tid;
static volatile uint32_t g_lv_active;
static volatile uint32_t g_lv_vph_refs;
static volatile uint32_t g_lv_ok_frame;
static volatile uint32_t g_lv_cur_out_pa;
static volatile uint32_t g_lv_buf_idx;
static volatile uint32_t g_lv_wait_sram;
static volatile uint32_t g_lv_wait_max;
static volatile uint32_t g_lv_settle;
static volatile uint32_t g_lv_last_mem;
static volatile uint32_t g_lv_hold_frames;
static volatile uint32_t g_lv_sa_busy;
static uint16_t g_lv_w = (uint16_t)LV_W;
static uint16_t g_lv_h = (uint16_t)LV_H;
static uint16_t g_lv_sa6_h = (uint16_t)LV_SA6_H;

static void de24_select_lv_dims(uint32_t w, uint32_t h)
{
    uint32_t w100 = w * 100u;
    if (w100 > h * 165u) {
        /* 16:9 */
        g_lv_w = 640u; g_lv_h = 360u; g_lv_sa6_h = 368u;
    } else if (w100 >= h * 140u) {
        /* 3:2 (default) */
        g_lv_w = 640u; g_lv_h = 428u; g_lv_sa6_h = 432u;
    } else if (w100 >= h * 118u) {
        /* 4:3 */
        g_lv_w = 576u; g_lv_h = 432u; g_lv_sa6_h = 432u;
    } else {
        /* 1:1 */
        g_lv_w = 432u; g_lv_h = 432u; g_lv_sa6_h = 432u;
    }
}
#ifdef ZVC_DE24_LOG
static volatile uint32_t g_lv_cnt_ok, g_lv_cnt_hold, g_lv_cnt_rc_fail, g_lv_cnt_sa_fail, g_lv_cnt_pass;
static volatile uint32_t g_lv_pass_pa, g_lv_pass_wh, g_lv_pass_dwh, g_lv_pass_ycc, g_lv_pass_flag, g_lv_last_rrc;
static void de24_log_lv_summary(const char *tag) {
    DE24_LOG("zvc_de24: LV(%s) lv=%ux%u ok=%u hold=%u rcf=%u(rrc=%08x) saf=%u pass=%u last(pa=%08x wh=%ux%u dwh=%ux%u ycc=%u flg=%u)\n",
             tag, g_lv_w, g_lv_h, g_lv_cnt_ok, g_lv_cnt_hold, g_lv_cnt_rc_fail, g_lv_last_rrc, g_lv_cnt_sa_fail, g_lv_cnt_pass,
             g_lv_pass_pa, g_lv_pass_wh >> 16, g_lv_pass_wh & 0xffffu,
             g_lv_pass_dwh >> 16, g_lv_pass_dwh & 0xffffu, g_lv_pass_ycc, g_lv_pass_flag);
}
#endif

static uint8_t        g_param_buf[0x180] __attribute__((aligned(16)));
static uint8_t        g_qtab_y[64] __attribute__((aligned(16)));
static uint8_t        g_qtab_c[64] __attribute__((aligned(16)));
static uint8_t        g_dmm_o1[0x80] __attribute__((aligned(16)));
static uint8_t        g_dmm_o2[0x80] __attribute__((aligned(16)));
static De24DmaReq     g_dma_req __attribute__((aligned(16)));
static uint8_t        g_info_buf[0x100];

static volatile uint32_t g_armed;
static volatile uint32_t g_draining;
static volatile uint32_t g_continuous;
static volatile uint32_t g_blend_mode = DE24_MODE_MEAN;
static volatile uint32_t g_busy;
static volatile uint32_t g_in_ws;
static volatile uint32_t g_ws_seq;
static volatile uint32_t g_worker_lock;
static volatile uint32_t g_w_inflight;
static volatile uint32_t g_w_req_gen;
static volatile uint32_t g_w_active_gen;
static volatile uint32_t g_w_done_gen;
static volatile uint32_t g_orphan_juid;
static volatile uint32_t g_orphan_jstate; /* 0=NONE, 1=PENDING_SUBMIT, 2=WAIT_CB */
static volatile uint32_t g_jclose_lock;
static volatile uint32_t g_shot_ready;

static uint32_t g_s1_main_len, g_s1_main_w, g_s1_main_h;
static uint32_t g_s1_scrn_len, g_s1_scrn_w, g_s1_scrn_h;

static uint32_t g_h_low1 = 0xffffu, g_pa_low1, g_sz_low1;
static uint32_t g_h_low2 = 0xffffu, g_pa_low2, g_sz_low2;
static uint32_t g_h_big  = 0xffffu, g_pa_big,  g_sz_big;
static uint8_t  g_c_low1, g_c_low2, g_c_big;
static volatile uint32_t g_dmm_ok;

static volatile uint32_t g_dma_done;
static volatile int      g_dma_err;
static volatile uint32_t g_open_done, g_open_err, g_open_uid;
static volatile uint32_t g_close_done, g_close_err;
static volatile uint32_t g_w_done, g_w_uid, g_w_op, g_w_rc1, g_w_rc2;
static void *volatile    g_w_param;
/* Scale helper args for op 8 (thumJpg hardware scale) */
static uint32_t g_sc_src_pa, g_sc_dst_pa;
static uint16_t g_sc_sw, g_sc_sh, g_sc_dw, g_sc_dh;

static void *de_memset(void *d, int c, uint32_t n) {
    uint8_t *p = (uint8_t *)d;
    while (n--) *p++ = (uint8_t)c;
    return d;
}
static void de_copy(void *d, const void *s, uint32_t n) {
    if (g_kmemcpy) { g_kmemcpy(d, s, n); return; }
    uint32_t *dw = (uint32_t *)d; const uint32_t *sw = (const uint32_t *)s;
    if ((((uintptr_t)d | (uintptr_t)s) & 3u) == 0u) { while (n >= 4u) { *dw++ = *sw++; n -= 4u; } }
    uint8_t *db = (uint8_t *)dw; const uint8_t *sb = (const uint8_t *)sw;
    while (n--) *db++ = *sb++;
}

static void de_dma_cb(int err, void *cookies) {
    (void)cookies;
    g_dma_err = err;
    __asm__ volatile(".inst 0xf57ff04f" ::: "memory");
    g_dma_done = 1u;
}

static void hw_dma_copy(uint32_t dst_pa, uint32_t src_pa, uint32_t len, uint8_t *dst_va, const uint8_t *src_va)
{
    (void)dst_pa; (void)src_pa;
    /* Use deterministic kernel memcpy instead of async PL330 scatter-gather to prevent
     * intermittent 1MB chunk drops/shifts under concurrent camera DMA activity. */
    de_copy(dst_va, src_va, len);
}

static void de_open_cb(uint32_t err, uint32_t uid) {
    g_open_err = err; g_open_uid = uid;
    __asm__ volatile(".inst 0xf57ff04f" ::: "memory");
    __atomic_store_n(&g_open_done, 1u, __ATOMIC_RELEASE);
}
static void de_close_cb(uint32_t err) {
    __atomic_store_n(&g_close_err, err, __ATOMIC_RELAXED);
    __asm__ volatile(".inst 0xf57ff04f" ::: "memory");
    __atomic_store_n(&g_close_done, 1u, __ATOMIC_RELEASE);
}

static uint32_t de_rc_next_gen(void) {
    uint32_t cur = __atomic_load_n(&g_rc_req_gen, __ATOMIC_RELAXED);
    for (;;) {
        uint32_t nxt = (cur >= RC_GEN_MAX) ? 1u : (cur + 1u);
        if (__atomic_compare_exchange_n(&g_rc_req_gen, &cur, nxt, 0,
                                        __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
            return nxt;
    }
}

/* Atomically claim the generation-keyed completion token `gen -> (gen | RC_CLAIM_BIT)` BEFORE
 * writing result fields, and release `g_rc_inflight` LAST. Using non-zero `gen` as the expected
 * unclaimed value eliminates cross-generation ABA steals by paused duplicate completers. */
static void de_rc_complete_once(uint32_t gen, int err) {
    if (gen == 0u || gen > RC_GEN_MAX ||
        __atomic_load_n(&g_rc_inflight, __ATOMIC_ACQUIRE) == 0u ||
        __atomic_load_n(&g_rc_active_gen, __ATOMIC_ACQUIRE) != gen)
        return;
    uint32_t expected_claim = gen;
    if (!__atomic_compare_exchange_n(&g_rc_claimed_gen, &expected_claim, gen | RC_CLAIM_BIT, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
        return;
    __atomic_store_n(&g_rc_err, err, __ATOMIC_RELAXED);
    __asm__ volatile(".inst 0xf57ff04f" ::: "memory");
    __atomic_store_n(&g_rc_done_gen, gen, __ATOMIC_RELEASE);
    __atomic_store_n(&g_rc_done, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_rc_inflight, 0u, __ATOMIC_RELEASE);
    int tid = __atomic_load_n(&g_rc_wait_tid, __ATOMIC_ACQUIRE);
    if (tid > 0) ((fn_wup_tsk_t)(0x635df098u | 1u))(tid);
}

/* Verified Sony FW 2.02 & 2.03 rcrt_Resize callback ABI (0x63a3d450 & 0x63ab280c):
 *   r0 = int err (0 on success, non-zero RC result error code)
 *   r1 = uint32_t cb_id ([obj + 0x170], NOT *param_3 [obj + 0x16c])
 * Because &de_rc_cb is private to our single-in-flight g_rc_inflight request and
 * g_rc_claimed_gen/g_rc_active_gen are published BEFORE calling rcrt_Resize, both
 * synchronous and asynchronous callbacks complete directly via de_rc_complete_once. */
static void de_rc_cb(int err, uint32_t cb_id) {
    (void)cb_id;
    if (__atomic_load_n(&g_rc_inflight, __ATOMIC_ACQUIRE) == 0u)
        return;
    uint32_t gen = __atomic_load_n(&g_rc_active_gen, __ATOMIC_ACQUIRE);
    if (gen == 0u || gen > RC_GEN_MAX)
        return;
    de_rc_complete_once(gen, err);
}

static uint32_t lv_rc_scale_ex_rtos(uint32_t src_pa, uint32_t src_sz,
                                    uint16_t in_cw, uint16_t in_ch,
                                    uint16_t in_vw, uint16_t in_vh,
                                    uint32_t in_ycc, uint32_t dst_pa,
                                    uint16_t out_w, uint16_t out_h)
{
    /* Never clobber g_rc_req or submit a concurrent DMA request if a previous
     * timed-out rcrt_Resize is still in-flight in hardware. */
    if (__atomic_exchange_n(&g_rc_inflight, 1u, __ATOMIC_ACQ_REL) != 0u)
        return 0xee000002u;

    uint32_t gen = de_rc_next_gen();

    uint8_t *r = g_rc_req;
    de_memset(r, 0, sizeof(g_rc_req));
    *(uint32_t *)(r + 0x04u) = 1u;
    *(uint32_t *)(r + 0x08u) = src_pa;
    *(uint32_t *)(r + 0x0cu) = src_sz;
    *(uint16_t *)(r + 0x28u) = in_cw;
    *(uint16_t *)(r + 0x2au) = in_ch;
    *(uint16_t *)(r + 0x30u) = in_vw;
    *(uint16_t *)(r + 0x32u) = in_vh;
    *(uint16_t *)(r + 0x38u) = in_vw;
    *(uint16_t *)(r + 0x3au) = in_vh;
    *(uint32_t *)(r + 0x4cu) = 1u;
    *(uint32_t *)(r + 0x50u) = in_ycc;
    *(uint32_t *)(r + 0x5cu) = 1u;
    *(uint32_t *)(r + 0x60u) = dst_pa;
    *(uint32_t *)(r + 0x64u) = (uint32_t)out_w * (uint32_t)out_h * 2u;
    *(uint16_t *)(r + 0x80u) = out_w;
    *(uint16_t *)(r + 0x82u) = out_h;
    *(uint16_t *)(r + 0x88u) = out_w;
    *(uint16_t *)(r + 0x8au) = out_h;
    *(uint16_t *)(r + 0x90u) = out_w;
    *(uint16_t *)(r + 0x92u) = out_h;
    *(uint32_t *)(r + 0x98u) = 1u;
    *(uint32_t *)(r + 0x9cu) = 0u;

    int tid = 0;
    ((fn_get_tid_t)(0x635df454u | 1u))(&tid);
    __atomic_store_n(&g_rc_active_gen, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_rc_done, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&g_rc_done_gen, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&g_rc_err, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&g_rc_wait_tid, tid, __ATOMIC_RELEASE);
    __atomic_store_n(&g_rc_claimed_gen, gen, __ATOMIC_RELEASE);
    __atomic_store_n(&g_rc_active_gen, gen, __ATOMIC_RELEASE);
    uint32_t seq_id = 0u;
    __asm__ volatile(".inst 0xf57ff04f" ::: "memory");
    int rc = ((fn_rcrt_resize_t)(0x63a4b274u | 1u))(r, (void *)(uintptr_t)&de_rc_cb, &seq_id);
    if (rc != 0) {
        __atomic_store_n(&g_rc_active_gen, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_rc_claimed_gen, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_rc_wait_tid, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&g_rc_inflight, 0u, __ATOMIC_RELEASE);
        return (uint32_t)rc;
    }
    for (int t = 0; t < 3; t++) {
        if (__atomic_load_n(&g_rc_done, __ATOMIC_ACQUIRE) != 0u &&
            __atomic_load_n(&g_rc_done_gen, __ATOMIC_ACQUIRE) == gen)
            break;
        int sr = ((fn_tslp_tsk_t)(0x635df07cu | 1u))(25u);
        if (__atomic_load_n(&g_rc_done, __ATOMIC_ACQUIRE) != 0u &&
            __atomic_load_n(&g_rc_done_gen, __ATOMIC_ACQUIRE) == gen)
            break;
        if (sr != 0) break;
    }
    __atomic_store_n(&g_rc_wait_tid, 0, __ATOMIC_RELEASE);
    if (__atomic_load_n(&g_rc_done, __ATOMIC_ACQUIRE) == 0u ||
        __atomic_load_n(&g_rc_done_gen, __ATOMIC_ACQUIRE) != gen) {
        /* Leave g_rc_inflight == 1u until the matching late callback confirms hardware completion. */
        return 0xee000001u;
    }
    int err = __atomic_load_n(&g_rc_err, __ATOMIC_ACQUIRE);
    return (err == 0) ? 0u : (uint32_t)err;
}

static int rtos_dmm_free_one(uint32_t *ph, uint8_t *pclosed, uint32_t *ppa, uint32_t *psz)
{
    if (*ph == 0xffffu) {
        if (pclosed) *pclosed = 0u;
        return 0;
    }
    if (!pclosed || !*pclosed) {
        int crc = ((fn_dmm_close_t)(0x63970380u | 1u))(*ph, 5u);
        if (crc != 0)
            return crc;
        if (pclosed) *pclosed = 1u;
    }
    int frc = ((fn_dmm_free_t)(0x6396ffd0u | 1u))(*ph, 0u, 5u);
    if (frc != 0)
        return frc;
    *ph = 0xffffu;
    if (pclosed) *pclosed = 0u;
    if (ppa) *ppa = 0u;
    if (psz) *psz = 0u;
    return 0;
}

static int rtos_dmm_try_one(uint32_t type, uint32_t min_sz, int require_low512,
                            uint32_t *out_h, uint8_t *out_closed, uint32_t *out_pa, uint32_t *out_sz)
{
    fn_dmm_alloc_t fn_da   = (fn_dmm_alloc_t)(0x6396fb34u | 1u);
    fn_dmm_open_t  fn_do   = (fn_dmm_open_t)(0x63970228u | 1u);
    fn_dmm_close_t fn_dc   = (fn_dmm_close_t)(0x63970380u | 1u);
    fn_dmm_free_t  fn_df   = (fn_dmm_free_t)(0x6396ffd0u | 1u);
    fn_conv_t      fn_conv = (fn_conv_t)(0x63c48e0cu | 1u);

    if (*out_h != 0xffffu)
        return -16;
    *(uint16_t *)(g_dmm_o1 + 4) = 0xffffu;
    if (fn_da(type, 0x10u, 0u, g_dmm_o1, 5u) != 0) return -1;
    uint32_t hdl = *(uint16_t *)(g_dmm_o1 + 4);
    if (hdl == 0xffffu) return -2;
    if (fn_do(hdl, 0u, 0xffffffffu, g_dmm_o2, 5u) != 0) {
        if (fn_df(hdl, 0u, 5u) != 0) {
            /* Retain unfreed handle in *out_h (marked already closed) for retry! */
            *out_h = hdl;
            if (out_closed) *out_closed = 1u;
            *out_pa = 0u; *out_sz = 0u;
        }
        return -3;
    }
    uint32_t pa = *(uint32_t *)(g_dmm_o2 + 0x10);
    uint32_t sz = *(uint32_t *)(g_dmm_o2 + 0x14);
    uint32_t cv = fn_conv(pa, 0x10u, 3u);
    if (cv == 0u || sz < min_sz || (require_low512 && (pa >= 0x20000000u || pa + sz > 0x20000000u))) {
        int crc = fn_dc(hdl, 5u);
        int frc = (crc == 0) ? fn_df(hdl, 0u, 5u) : -5;
        if (crc != 0 || frc != 0) {
            *out_h = hdl;
            if (out_closed) *out_closed = (crc == 0) ? 1u : 0u;
            *out_pa = 0u; *out_sz = 0u;
        }
        return -4;
    }
    *out_h = hdl;
    if (out_closed) *out_closed = 0u;
    *out_pa = pa; *out_sz = sz;
    return 0;
}

static void rtos_jpeg_worker(void) {
    uint32_t my_gen = __atomic_load_n(&g_w_active_gen, __ATOMIC_ACQUIRE);
    uint32_t op = g_w_op;
    uint32_t uid = g_w_uid;
    void *param = g_w_param;
    if (op == 1u) {
        g_w_rc1 = ((fn_jenc_t)(0x63dbc3feu | 1u))(uid, param);
    } else if (op == 2u) {
        g_w_rc1 = ((fn_jana_t)(0x63dbc472u | 1u))(uid, param);
        g_w_rc2 = (g_w_rc1 == 0u) ? ((fn_jdec_t)(0x63dbc4c6u | 1u))(uid, param) : 999u;
    } else if (op == 3u) {
        static const uint32_t low_types[] = { 0x1dfu, 0x2beu, 0x311u, 0x337u, 0x121u };
        static const uint32_t big_types[] = { 0x307u, 0x308u, 0x2bcu, 0x321u };
        /* Never discard leftover handles without verifying close/free succeeded first. */
        int f1 = rtos_dmm_free_one(&g_h_big,  &g_c_big,  &g_pa_big,  &g_sz_big);
        int f2 = rtos_dmm_free_one(&g_h_low2, &g_c_low2, &g_pa_low2, &g_sz_low2);
        int f3 = rtos_dmm_free_one(&g_h_low1, &g_c_low1, &g_pa_low1, &g_sz_low1);
        g_dmm_ok = 0u;
        if (f1 != 0 || f2 != 0 || f3 != 0) {
            g_w_rc1 = 0xee000004u;
        } else {
            for (uint32_t i = 0; i < 5u; i++) {
                if (rtos_dmm_try_one(low_types[i], 0x03000000u, 1, &g_h_low1, &g_c_low1, &g_pa_low1, &g_sz_low1) == 0) break;
                if (g_h_low1 != 0xffffu) break;
            }
            if (g_h_low1 != 0xffffu && g_pa_low1 != 0u) {
                for (uint32_t i = 0; i < 5u; i++) {
                    if (rtos_dmm_try_one(low_types[i], 0x03000000u, 1, &g_h_low2, &g_c_low2, &g_pa_low2, &g_sz_low2) == 0) break;
                    if (g_h_low2 != 0xffffu) break;
                }
                for (uint32_t i = 0; i < 4u; i++) {
                    if (rtos_dmm_try_one(big_types[i], 0x06000000u, 0, &g_h_big, &g_c_big, &g_pa_big, &g_sz_big) == 0) break;
                    if (g_h_big != 0xffffu) break;
                }
            }
            if (g_h_low1 != 0xffffu && g_pa_low1 != 0u &&
                (g_h_low2 == 0xffffu || g_pa_low2 != 0u) &&
                g_h_big != 0xffffu && g_pa_big != 0u) {
                g_dmm_ok = 1u;
                g_w_rc1 = 0u;
            } else {
                rtos_dmm_free_one(&g_h_big,  &g_c_big,  &g_pa_big,  &g_sz_big);
                rtos_dmm_free_one(&g_h_low2, &g_c_low2, &g_pa_low2, &g_sz_low2);
                rtos_dmm_free_one(&g_h_low1, &g_c_low1, &g_pa_low1, &g_sz_low1);
                g_w_rc1 = 0xee000003u;
            }
        }
    } else if (op == 4u) {
        if (__atomic_load_n(&g_rc_inflight, __ATOMIC_ACQUIRE) != 0u) {
            g_w_rc1 = 0xee000002u;
        } else {
            int f1 = rtos_dmm_free_one(&g_h_big,  &g_c_big,  &g_pa_big,  &g_sz_big);
            int f2 = rtos_dmm_free_one(&g_h_low2, &g_c_low2, &g_pa_low2, &g_sz_low2);
            int f3 = rtos_dmm_free_one(&g_h_low1, &g_c_low1, &g_pa_low1, &g_sz_low1);
            g_dmm_ok = 0u;
            g_w_rc1 = (f1 == 0 && f2 == 0 && f3 == 0) ? 0u : (uint32_t)(f1 ? f1 : (f2 ? f2 : f3));
        }
    } else if (op == 5u) {
        static const uint32_t lv_types[] = { 0x184u, 0x158u, 0x17eu };
        if (__atomic_load_n(&g_rc_inflight, __ATOMIC_ACQUIRE) != 0u) {
            g_w_rc1 = 0xee000002u;
        } else {
            int f2 = rtos_dmm_free_one(&g_h_lv2, &g_c_lv2, &g_pa_lv2, &g_sz_lv2);
            int f1 = rtos_dmm_free_one(&g_h_lv,  &g_c_lv,  &g_pa_lv,  &g_sz_lv);
            if (f1 != 0 || f2 != 0) {
                g_w_rc1 = 0xee000004u;
            } else {
                g_lv_ok_frame = 0u; g_lv_cur_out_pa = 0u; g_lv_buf_idx = 0u;
                g_lv_wait_sram = 1u; g_lv_wait_max = 24u; g_lv_settle = 3u;
                g_lv_last_mem = 0u; g_lv_hold_frames = 0u;
#ifdef ZVC_DE24_LOG
                g_lv_cnt_ok = g_lv_cnt_hold = g_lv_cnt_rc_fail = g_lv_cnt_sa_fail = g_lv_cnt_pass = 0u;
                g_lv_pass_pa = g_lv_pass_wh = g_lv_pass_ycc = g_lv_pass_flag = 0u;
#endif
                for (uint32_t i = 0; i < 3u; i++) {
                    if (rtos_dmm_try_one(lv_types[i], 0x002d0000u, 1, &g_h_lv, &g_c_lv, &g_pa_lv, &g_sz_lv) == 0) break;
                    if (g_h_lv != 0xffffu) break;
                }
                if (g_h_lv != 0xffffu && g_pa_lv != 0u) {
                    static const uint32_t lv2_fb_types[] = { 0x1dfu, 0x2beu, 0x311u, 0x337u, 0x121u };
                    for (uint32_t i = 0; i < 3u; i++) {
                        if (rtos_dmm_try_one(lv_types[i], 0x00360000u, 1, &g_h_lv2, &g_c_lv2, &g_pa_lv2, &g_sz_lv2) == 0) break;
                        if (g_h_lv2 != 0xffffu) break;
                    }
                    if (g_h_lv2 == 0xffffu) {
                        for (uint32_t i = 0; i < 5u; i++) {
                            if (rtos_dmm_try_one(lv2_fb_types[i], 0x00360000u, 1, &g_h_lv2, &g_c_lv2, &g_pa_lv2, &g_sz_lv2) == 0) break;
                            if (g_h_lv2 != 0xffffu) break;
                        }
                    }
                }
                if (g_h_lv != 0xffffu && g_pa_lv != 0u && (g_h_lv2 == 0xffffu || g_pa_lv2 != 0u)) {
                    g_w_rc1 = 0u;
                } else {
                    rtos_dmm_free_one(&g_h_lv2, &g_c_lv2, &g_pa_lv2, &g_sz_lv2);
                    rtos_dmm_free_one(&g_h_lv,  &g_c_lv,  &g_pa_lv,  &g_sz_lv);
                    g_w_rc1 = 0xee000003u;
                }
            }
        }
    } else if (op == 6u) {
        if (__atomic_load_n(&g_rc_inflight, __ATOMIC_ACQUIRE) != 0u) {
            /* Hardware resize DMA still live; retain handles until in-flight clears. */
            g_w_rc1 = 0xee000002u;
        } else {
            int f2 = rtos_dmm_free_one(&g_h_lv2, &g_c_lv2, &g_pa_lv2, &g_sz_lv2);
            int f1 = rtos_dmm_free_one(&g_h_lv,  &g_c_lv,  &g_pa_lv,  &g_sz_lv);
            if (f1 == 0 && f2 == 0) g_lv_ok_frame = 0u;
            g_w_rc1 = (f1 == 0 && f2 == 0) ? 0u : (uint32_t)(f2 ? f2 : f1);
        }
    } else if (op == 7u) {
        uint16_t sw = (uint16_t)(uid >> 16);
        uint16_t sh = (uint16_t)(uid & 0xffffu);
        g_w_rc1 = lv_rc_scale_ex_rtos(g_pa_lv2, (uint32_t)sw * (uint32_t)sh * 2u,
                                      sw, sh, sw, sh, 0u, g_pa_lv, g_lv_w, g_lv_h);
        if (__atomic_load_n(&g_rc_inflight, __ATOMIC_ACQUIRE) == 0u) {
            int f2 = rtos_dmm_free_one(&g_h_lv2, &g_c_lv2, &g_pa_lv2, &g_sz_lv2);
            if (f2 != 0 && g_w_rc1 == 0u) g_w_rc1 = (uint32_t)f2;
        }
    } else if (op == 8u) {
        g_w_rc1 = lv_rc_scale_ex_rtos(g_sc_src_pa, (uint32_t)g_sc_sw * (uint32_t)g_sc_sh * 2u,
                                      g_sc_sw, g_sc_sh, g_sc_sw, g_sc_sh, 0u,
                                      g_sc_dst_pa, g_sc_dw, g_sc_dh);
    }
    __asm__ volatile(".inst 0xf57ff04f" ::: "memory");
    __atomic_store_n(&g_w_done_gen, my_gen, __ATOMIC_RELEASE);
    __atomic_store_n(&g_w_done, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_w_inflight, 0u, __ATOMIC_RELEASE);
}

/* Non-blocking 3-state JPEG UID reaper (0=NONE, 1=PENDING_SUBMIT, 2=WAIT_CB):
 *   - ZERO internal sleep (never amplifies outer drain loops!).
 *   - Submits jclose at most once while waiting for de_close_cb; synchronous rejection keeps
 *     state==1 for retry, and callback completion transitions 2->0 (or 2->1 on error). */
static int de24_poll_orphan_juid(void)
{
    uint32_t st = __atomic_load_n(&g_orphan_jstate, __ATOMIC_ACQUIRE);
    if (st == 0u)
        return 0;
    if (__atomic_load_n(&g_w_inflight, __ATOMIC_ACQUIRE) != 0u)
        return -16;
    if (__atomic_exchange_n(&g_jclose_lock, 1u, __ATOMIC_ACQ_REL) != 0u)
        return -16;

    int rc = -16;
    st = __atomic_load_n(&g_orphan_jstate, __ATOMIC_ACQUIRE);
    if (st == 0u) {
        rc = 0;
    } else if (__atomic_load_n(&g_w_inflight, __ATOMIC_ACQUIRE) == 0u) {
        if (st == 1u) {
            fn_jclose_t jclose = (fn_jclose_t)(0x63a2aaa4u | 1u);
            uint32_t uid = __atomic_load_n(&g_orphan_juid, __ATOMIC_ACQUIRE);
            __atomic_store_n(&g_close_done, 0u, __ATOMIC_RELAXED);
            __atomic_store_n(&g_close_err, 99u, __ATOMIC_RELAXED);
            __asm__ volatile(".inst 0xf57ff04f" ::: "memory");
            if (jclose(uid, (void *)&de_close_cb) == 0u) {
                __atomic_store_n(&g_orphan_jstate, 2u, __ATOMIC_RELEASE);
                st = 2u;
            }
        }
        if (st == 2u && __atomic_load_n(&g_close_done, __ATOMIC_ACQUIRE) != 0u) {
            uint32_t cerr = __atomic_load_n(&g_close_err, __ATOMIC_ACQUIRE);
            if (cerr == 0u) {
                __atomic_store_n(&g_orphan_jstate, 0u, __ATOMIC_RELEASE);
                rc = 0;
            } else {
                __atomic_store_n(&g_orphan_jstate, 1u, __ATOMIC_RELEASE);
            }
        }
    }
    __atomic_store_n(&g_jclose_lock, 0u, __ATOMIC_RELEASE);
    return rc;
}

/* Bounded single-level wait used ONLY at the end of synchronous decode/encode calls. */
static int de24_wait_orphan_juid_ms(uint32_t max_ms)
{
    if (de24_poll_orphan_juid() == 0)
        return 0;
    uint32_t iters = g_usleep_range ? (max_ms * 3u) : max_ms;
    for (uint32_t i = 0u; i < iters; i++) {
        if (__atomic_load_n(&g_orphan_jstate, __ATOMIC_ACQUIRE) == 2u &&
            __atomic_load_n(&g_close_done, __ATOMIC_ACQUIRE) != 0u) {
            if (de24_poll_orphan_juid() == 0)
                return 0;
        } else if (__atomic_load_n(&g_orphan_jstate, __ATOMIC_ACQUIRE) == 0u) {
            return 0;
        }
        de_wait_short();
    }
    return de24_poll_orphan_juid();
}

static int run_on_jpegtsk(uint32_t op, uint32_t uid, void *param) {
    fn_alloc_msg_t fn_alloc = (fn_alloc_msg_t)(0x635df710u | 1u);
    fn_send_msg_t  fn_send  = (fn_send_msg_t)(0x635df64cu | 1u);
    for (uint32_t spin = 0u; ; spin++) {
        if (__atomic_exchange_n(&g_worker_lock, 1u, __ATOMIC_ACQ_REL) == 0u)
            break;
        if (spin >= 500u)
            return -16;
        g_msleep(2u);
    }
    /* Never overwrite g_w_op / g_w_param while a previously posted RTOS worker is still in-flight! */
    for (uint32_t w = 0u; __atomic_load_n(&g_w_inflight, __ATOMIC_ACQUIRE) != 0u; w++) {
        if (w >= 100u) {
            __atomic_store_n(&g_worker_lock, 0u, __ATOMIC_RELEASE);
            return -16;
        }
        g_msleep(2u);
    }
    de24_poll_orphan_juid();
    if ((op == 1u || op == 2u) && __atomic_load_n(&g_orphan_jstate, __ATOMIC_ACQUIRE) != 0u) {
        __atomic_store_n(&g_worker_lock, 0u, __ATOMIC_RELEASE);
        return -16;
    }

    uint32_t *msg = (uint32_t *)0;
    uint32_t wgen = __atomic_add_fetch(&g_w_req_gen, 1u, __ATOMIC_ACQ_REL);
    if (wgen == 0u)
        wgen = __atomic_add_fetch(&g_w_req_gen, 1u, __ATOMIC_ACQ_REL);
    g_w_op = op; g_w_uid = uid; g_w_param = param;
    g_w_rc1 = 999u; g_w_rc2 = 999u;
    __atomic_store_n(&g_w_active_gen, wgen, __ATOMIC_RELAXED);
    __atomic_store_n(&g_w_done_gen, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&g_w_done, 0u, __ATOMIC_RELAXED);
    __asm__ volatile(".inst 0xf57ff04f" ::: "memory");
    if (fn_alloc(0x00640100u, &msg, 16u, 0u) != 0 || !msg) {
        __atomic_store_n(&g_worker_lock, 0u, __ATOMIC_RELEASE);
        return -1;
    }
    msg[0] = (uint32_t)(uintptr_t)&rtos_jpeg_worker;
    msg[1] = 0u; msg[2] = 0u; msg[3] = 0u;
    msg[-1] = 0x00bebeafu;
    __atomic_store_n(&g_w_inflight, 1u, __ATOMIC_RELEASE);
    __asm__ volatile(".inst 0xf57ff04f" ::: "memory");
    if (fn_send(0x00640100u, msg) != 0) {
        __atomic_store_n(&g_w_inflight, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_worker_lock, 0u, __ATOMIC_RELEASE);
        return -2;
    }
    int ok = de_wait_flag(&g_w_done, 2000u);
    if (!ok)
        ok = de_wait_flag(&g_w_done, 500u);
    if (ok && (__atomic_load_n(&g_w_done_gen, __ATOMIC_ACQUIRE) != wgen ||
               __atomic_load_n(&g_w_inflight, __ATOMIC_ACQUIRE) != 0u)) {
        for (uint32_t k = 0u; k < 50u && __atomic_load_n(&g_w_inflight, __ATOMIC_ACQUIRE) != 0u; k++)
            de_wait_short();
        ok = (__atomic_load_n(&g_w_done_gen, __ATOMIC_ACQUIRE) == wgen &&
              __atomic_load_n(&g_w_inflight, __ATOMIC_ACQUIRE) == 0u);
    }
    __atomic_store_n(&g_worker_lock, 0u, __ATOMIC_RELEASE);
    return ok ? 0 : -3;
}

static int de24_is_hw_idle_now(void)
{
    return (__atomic_load_n(&g_lv_vph_refs, __ATOMIC_ACQUIRE) == 0u &&
            __atomic_load_n(&g_lv_sa_busy, __ATOMIC_ACQUIRE) == 0u &&
            __atomic_load_n(&g_rc_inflight, __ATOMIC_ACQUIRE) == 0u &&
            __atomic_load_n(&g_w_inflight, __ATOMIC_ACQUIRE) == 0u &&
            __atomic_load_n(&g_orphan_jstate, __ATOMIC_ACQUIRE) == 0u) ? 1 : 0;
}

static int de24_wait_hw_idle(uint32_t max_ms)
{
    uint32_t steps = (max_ms + 1u) / 2u;
    for (uint32_t t = 0u; t < steps; t++) {
        de24_poll_orphan_juid();
        if (de24_is_hw_idle_now())
            return 0;
        g_msleep(2u);
    }
    de24_poll_orphan_juid();
    return de24_is_hw_idle_now() ? 0 : -16;
}

static int de24_release_dmm_reliable(uint32_t op)
{
    for (uint32_t attempt = 0u; attempt < 5u; attempt++) {
        if (op == 6u && g_h_lv == 0xffffu && g_h_lv2 == 0xffffu)
            return 0;
        if (op == 4u && g_h_low1 == 0xffffu && g_h_low2 == 0xffffu && g_h_big == 0xffffu)
            return 0;
        de24_poll_orphan_juid();
        if (__atomic_load_n(&g_lv_vph_refs, __ATOMIC_ACQUIRE) == 0u &&
            __atomic_load_n(&g_lv_sa_busy, __ATOMIC_ACQUIRE) == 0u &&
            __atomic_load_n(&g_rc_inflight, __ATOMIC_ACQUIRE) == 0u &&
            __atomic_load_n(&g_w_inflight, __ATOMIC_ACQUIRE) == 0u &&
            run_on_jpegtsk(op, 0u, 0) == 0 && g_w_rc1 == 0u)
            return 0;
        g_msleep(10u);
    }
    return (op == 6u)
        ? ((g_h_lv == 0xffffu && g_h_lv2 == 0xffffu) ? 0 : -16)
        : ((g_h_low1 == 0xffffu && g_h_low2 == 0xffffu && g_h_big == 0xffffu) ? 0 : -16);
}

static int parse_jpeg_info(const uint8_t *jpg, uint32_t len,
                           uint32_t *out_w, uint32_t *out_h, uint32_t *out_exif_len,
                           int *out_has_soi, uint8_t *qtab_y, uint8_t *qtab_c, int *out_has_qtab)
{
    if (len < 32u || jpg[0] != 0xffu) return -1;
    uint32_t pos = 0u, exif_end = 0u;
    int got_sof = 0, got_exif_end = 0, got_qy = 0, got_qc = 0;
    if (jpg[1] == 0xd8u) {
        *out_has_soi = 1; pos = 2u; exif_end = 2u;
    } else if (jpg[1] == 0xdbu || jpg[1] == 0xc0u || jpg[1] == 0xc4u || (jpg[1] & 0xf0u) == 0xe0u) {
        *out_has_soi = 0; pos = 0u; exif_end = 0u;
        if (jpg[1] == 0xdbu || jpg[1] == 0xc0u || jpg[1] == 0xc4u) got_exif_end = 1;
    } else {
        return -1;
    }
    while (pos + 4u < len) {
        if (jpg[pos] != 0xffu) return -2;
        while (pos < len && jpg[pos] == 0xffu) pos++;
        if (pos >= len) break;
        uint8_t m = jpg[pos++];
        if (m == 0xd9u || m == 0xdau) break;
        if (pos + 2u > len) break;
        uint32_t seg_len = ((uint32_t)jpg[pos] << 8) | (uint32_t)jpg[pos + 1u];
        if (seg_len < 2u || pos + seg_len > len) break;
        if (!got_exif_end && (m == 0xdbu || m == 0xc0u || m == 0xc4u)) {
            exif_end = pos - 2u; got_exif_end = 1;
        }
        if (m == 0xdbu && qtab_y && qtab_c) {
            uint32_t p = pos + 2u, end = pos + seg_len;
            while (p + 65u <= end) {
                uint8_t pt = jpg[p++];
                if ((pt >> 4) == 0u) {
                    if ((pt & 0x0fu) == 0u) { de_copy(qtab_y, jpg + p, 64u); got_qy = 1; }
                    else if ((pt & 0x0fu) == 1u) { de_copy(qtab_c, jpg + p, 64u); got_qc = 1; }
                    p += 64u;
                } else { p += 128u; }
            }
        }
        if (m == 0xc0u && seg_len >= 9u) {
            *out_h = ((uint32_t)jpg[pos + 3u] << 8) | (uint32_t)jpg[pos + 4u];
            *out_w = ((uint32_t)jpg[pos + 5u] << 8) | (uint32_t)jpg[pos + 6u];
            got_sof = 1; break;
        }
        pos += seg_len;
    }
    if (!got_sof || *out_w < 64u || *out_w > 8192u || *out_h < 64u || *out_h > 8192u ||
        ((*out_w | *out_h) & 1u) != 0u) return -3;
    *out_exif_len = got_exif_end ? exif_end : (*out_has_soi ? 2u : 0u);
    if (out_has_qtab) *out_has_qtab = (got_qy && got_qc) ? 1 : 0;
    return 0;
}

static int hw_jpeg_decode(uint32_t jpg_pa, uint32_t jpg_len, uint32_t yuv_pa, uint32_t w, uint32_t h)
{
    if (__atomic_load_n(&g_w_inflight, __ATOMIC_ACQUIRE) != 0u) return -16;
    if (de24_poll_orphan_juid() != 0) return -16;
    fn_jopen_t jopen = (fn_jopen_t)(0x63a2aa30u | 1u);
    g_open_done = 0u; g_open_err = 99u; g_open_uid = 0u;
    if (jopen(1u, (void *)&de_open_cb) != 0u) return -1;
    de_wait_flag(&g_open_done, 500u);
    if (!g_open_done || g_open_err != 0u) return -2;

    uint8_t *dp = g_param_buf;
    de_memset(dp, 0, 0x164u);
    uint32_t buf_sz = (jpg_len + 0xfffu) & ~0xfffu;
    if (buf_sz < 0x10000u) buf_sz = 0x10000u;
    *(uint32_t *)(dp + 0x000u) = jpg_pa;
    *(uint32_t *)(dp + 0x004u) = buf_sz;
    *(uint32_t *)(dp + 0x008u) = jpg_len;
    *(uint32_t *)(dp + 0x010u) = w;
    *(uint32_t *)(dp + 0x014u) = h;
    *(uint16_t *)(dp + 0x018u) = 1u;
    *(uint32_t *)(dp + 0x01cu) = jpg_pa;
    *(uint32_t *)(dp + 0x020u) = buf_sz;

    *(uint32_t *)(dp + 0x08cu) = yuv_pa;
    *(uint32_t *)(dp + 0x090u) = w;
    *(uint32_t *)(dp + 0x094u) = h;
    *(uint32_t *)(dp + 0x0a0u) = w;
    *(uint32_t *)(dp + 0x0a4u) = h;
    *(uint32_t *)(dp + 0x0b0u) = w;
    *(uint32_t *)(dp + 0x0b4u) = h;
    *(uint16_t *)(dp + 0x0b8u) = 1u;
    *(uint32_t *)(dp + 0x0bcu) = yuv_pa;
    *(uint32_t *)(dp + 0x0c0u) = w * h * 2u;

    *(uint32_t *)(dp + 0x154u) = 100u;
    *(uint32_t *)(dp + 0x158u) = 100u;
    *(uint32_t *)(dp + 0x15cu) = 7u;
    *(uint32_t *)(dp + 0x160u) = 7u;

    int wrc = run_on_jpegtsk(2u, g_open_uid, dp);
    int ret = (wrc == 0 && g_w_rc1 == 0u && g_w_rc2 == 0u) ? 0 : -3;

    __atomic_store_n(&g_orphan_juid, g_open_uid, __ATOMIC_RELAXED);
    __atomic_store_n(&g_orphan_jstate, 1u, __ATOMIC_RELEASE);
    if (__atomic_load_n(&g_w_inflight, __ATOMIC_ACQUIRE) == 0u) {
        if (de24_wait_orphan_juid_ms(500u) != 0 && ret == 0)
            ret = -16;
    }
    return ret;
}

static int hw_sa6_blend(uint32_t pa0, uint32_t pa1, uint32_t pa_out, uint32_t w, uint32_t h, uint32_t mode)
{
    De24SAParam *sp = (De24SAParam *)(g_sa_ws + 0x5000u);
    de_memset(sp, 0, sizeof(De24SAParam));
    sp->input0_axi_addr  = pa0;
    sp->input1_axi_addr  = pa1;
    sp->map_axi_addr     = (mode == DE24_MODE_MEAN || mode == DE24_MODE_WEIGHT_MEAN) ? 0u : pa0;
    sp->output_axi_addr  = pa_out;
    sp->blend_mode       = mode < DE24_MODE_COUNT ? mode : DE24_MODE_MEAN;
    sp->weight_mean_flag = 1u;
    sp->weight_mean_val  = 127u;
    sp->width            = w;
    sp->height           = h;
    sp->input0_stride_px = w;
    sp->input1_stride_px = w;
    sp->output_stride_px = w;
    sp->sfr_mode         = 0u;

    const int sa_core = 3;
    volatile uint32_t *mmio = (volatile uint32_t *)(uintptr_t)0xF35C0000u;
    ((fn_sa_w2_t)(0x63aa0978u | 1u))(sa_core, 0u);
    ((fn_sa_w2_t)(0x63aa08f4u | 1u))(sa_core, 0u);
    ((fn_sa_w2_t)(0x63aa0814u | 1u))(sa_core, 0x11u);
    ((fn_sa_w2_t)(0x63aa0760u | 1u))(sa_core, 5u);
    mmio[0x104/4] = 0xffu;
    ((fn_sa_mbx_t)(0x63aa0e2cu | 1u))(sa_core, 0u, g_sa_pa + 0x5000u);
    ((fn_sa_mbx_t)(0x63aa0e2cu | 1u))(sa_core, 1u, 0u);
    ((fn_sa_mbx_t)(0x63aa0e2cu | 1u))(sa_core, 2u, 0u);
    ((fn_sa_mbx_t)(0x63aa0e2cu | 1u))(sa_core, 3u, 0u);
    ((fn_sa_w2_t)(0x63aa09bcu | 1u))(sa_core, 0x80000000u);
    ((fn_sa_w2_t)(0x63aa0b60u | 1u))(sa_core, g_sa_pa + 0x0200u);
    __asm__ volatile(".inst 0xf57ff04f" ::: "memory");
    ((fn_sa_w2_t)(0x63aa08f4u | 1u))(sa_core, 1u);
    __asm__ volatile(".inst 0xf57ff04f" ::: "memory");
    ((fn_sa_w2_t)(0x63aa0978u | 1u))(sa_core, 1u);

    uint32_t f100 = 0u;
    uint32_t sa_iters = g_usleep_range ? 900u : 300u;
    for (uint32_t it = 0u; it < sa_iters; it++) {
        f100 = mmio[0x100/4];
        if ((f100 & 0xffu) != 0u) break;
        de_wait_short();
    }
    __asm__ volatile(".inst 0xf57ff04f" ::: "memory");
    ((fn_sa_w2_t)(0x63aa0978u | 1u))(sa_core, 0u);
    ((fn_sa_w2_t)(0x63aa08f4u | 1u))(sa_core, 0u);
    mmio[0x104/4] = 0xffu;
    return ((f100 & 0xffu) == 1u) ? 0 : -1;
}

static int hw_jpeg_encode(uint32_t yuv_pa, uint32_t jpg_pa, uint32_t max_sz,
                          uint32_t w, uint32_t h, uint32_t exif_len,
                          uint32_t q_float_bits, const uint8_t *custom_qy, const uint8_t *custom_qc,
                          uint32_t *out_len)
{
    if (__atomic_load_n(&g_w_inflight, __ATOMIC_ACQUIRE) != 0u ||
        de24_poll_orphan_juid() != 0) {
        *out_len = 0u;
        return -16;
    }
    fn_jopen_t jopen = (fn_jopen_t)(0x63a2aa30u | 1u);
    fn_qtab_t  jqtab = (fn_qtab_t)(0x63a2acfcu | 1u);
    g_open_done = 0u; g_open_err = 99u; g_open_uid = 0u;
    if (jopen(0u, (void *)&de_open_cb) != 0u) return -1;
    de_wait_flag(&g_open_done, 500u);
    if (!g_open_done || g_open_err != 0u) return -2;

    uint8_t *ep = g_param_buf;
    de_memset(ep, 0, 0x160u);
    *(uint32_t *)(ep + 0x000u) = yuv_pa;
    *(uint32_t *)(ep + 0x004u) = w;
    *(uint32_t *)(ep + 0x008u) = h;
    *(uint32_t *)(ep + 0x014u) = w;
    *(uint32_t *)(ep + 0x018u) = h;
    *(uint32_t *)(ep + 0x024u) = w;
    *(uint32_t *)(ep + 0x028u) = h;
    *(uint16_t *)(ep + 0x02cu) = 1u;
    *(uint32_t *)(ep + 0x030u) = yuv_pa;
    *(uint32_t *)(ep + 0x034u) = w * h * 2u;

    *(uint32_t *)(ep + 0x090u) = jpg_pa;
    *(uint32_t *)(ep + 0x094u) = max_sz;
    *(uint32_t *)(ep + 0x098u) = max_sz;
    *(uint32_t *)(ep + 0x09cu) = exif_len;
    *(uint32_t *)(ep + 0x0a0u) = w;
    *(uint32_t *)(ep + 0x0a4u) = h;
    *(uint16_t *)(ep + 0x0a8u) = 1u;
    *(uint32_t *)(ep + 0x0acu) = jpg_pa;
    *(uint32_t *)(ep + 0x0b0u) = max_sz;

    *(uint32_t *)(ep + 0x11cu) = q_float_bits;
    *(uint32_t *)(ep + 0x120u) = q_float_bits;
    if (custom_qy && custom_qc) {
        *(uint32_t *)(ep + 0x124u) = (uint32_t)(uintptr_t)custom_qy;
        *(uint32_t *)(ep + 0x128u) = (uint32_t)(uintptr_t)custom_qc;
    } else {
        jqtab((uint32_t *)(ep + 0x124u));
    }
    *(uint32_t *)(ep + 0x13cu) = 100u;
    *(uint32_t *)(ep + 0x140u) = 100u;
    *(uint32_t *)(ep + 0x144u) = 7u;
    *(uint32_t *)(ep + 0x148u) = 7u;

    int wrc = run_on_jpegtsk(1u, g_open_uid, ep);
    uint32_t clen = (wrc == 0) ? *(uint32_t *)(ep + 0x14cu) : 0u;
    int ret = (wrc == 0 && g_w_rc1 == 0u && clen > 32u) ? 0 : -3;
    if (ret == 0) *out_len = clen + exif_len;
    else *out_len = 0u;

    __atomic_store_n(&g_orphan_juid, g_open_uid, __ATOMIC_RELAXED);
    __atomic_store_n(&g_orphan_jstate, 1u, __ATOMIC_RELEASE);
    if (__atomic_load_n(&g_w_inflight, __ATOMIC_ACQUIRE) == 0u) {
        if (de24_wait_orphan_juid_ms(500u) != 0) {
            *out_len = 0u;
            if (ret == 0) ret = -16;
        }
    }
    return ret;
}

static int read_img_buf(uint32_t ptr, uint32_t sz, uint8_t *dst)
{
    if (g_copy_from_user(dst, (const void *)(uintptr_t)ptr, sz) == 0u) return 0;
    fn_conv_t fn_conv = (fn_conv_t)(0x63c48e0cu | 1u);
    if (ptr >= 0x15800000u) {
        uint32_t va = fn_conv(ptr, 0x10u, 3u);
        if (va) { de_copy(dst, (const void *)(uintptr_t)va, sz); return 0; }
    }
    return -1;
}

static int write_img_buf(const uint8_t *src, uint32_t ptr, uint32_t sz)
{
    if (g_copy_to_user((void *)(uintptr_t)ptr, src, sz) == 0u) return 0;
    fn_conv_t fn_conv = (fn_conv_t)(0x63c48e0cu | 1u);
    if (ptr >= 0x15800000u) {
        uint32_t va = fn_conv(ptr, 0x10u, 3u);
        if (va) { de_copy((void *)(uintptr_t)va, src, sz); return 0; }
    }
    return -1;
}

/* RTOS-safe fast SA6 core[3] blend for 30/60fps LiveView (~1.1ms, syncs with active blend_mode!) */
static int lv_sa6_blend_rtos(uint32_t live_pa, uint32_t snap_pa, uint32_t out_pa)
{
    uint32_t mode = g_blend_mode;
    if (mode >= DE24_MODE_COUNT) mode = DE24_MODE_MEAN;
    De24SAParam *sp = (De24SAParam *)(g_sa_ws + 0x5400u);
    de_memset(sp, 0, sizeof(De24SAParam));
    sp->input0_axi_addr  = snap_pa;
    sp->input1_axi_addr  = live_pa;
    sp->map_axi_addr     = (mode == DE24_MODE_MEAN || mode == DE24_MODE_WEIGHT_MEAN) ? 0u : snap_pa;
    sp->output_axi_addr  = out_pa;
    sp->blend_mode       = mode;
    sp->weight_mean_flag = 1u;
    sp->weight_mean_val  = 127u;
    sp->width            = g_lv_w;
    sp->height           = g_lv_sa6_h;
    sp->input0_stride_px = g_lv_w;
    sp->input1_stride_px = g_lv_w;
    sp->output_stride_px = g_lv_w;
    sp->sfr_mode         = 0u;

    const int sa_core = 3;
    volatile uint32_t *mmio = (volatile uint32_t *)(uintptr_t)0xF35C0000u;
    ((fn_sa_w2_t)(0x63aa0978u | 1u))(sa_core, 0u);
    ((fn_sa_w2_t)(0x63aa08f4u | 1u))(sa_core, 0u);
    ((fn_sa_w2_t)(0x63aa0814u | 1u))(sa_core, 0x11u);
    ((fn_sa_w2_t)(0x63aa0760u | 1u))(sa_core, 5u);
    mmio[0x104/4] = 0xffu;
    ((fn_sa_mbx_t)(0x63aa0e2cu | 1u))(sa_core, 0u, g_sa_pa + 0x5400u);
    ((fn_sa_mbx_t)(0x63aa0e2cu | 1u))(sa_core, 1u, 0u);
    ((fn_sa_mbx_t)(0x63aa0e2cu | 1u))(sa_core, 2u, 0u);
    ((fn_sa_mbx_t)(0x63aa0e2cu | 1u))(sa_core, 3u, 0u);
    ((fn_sa_w2_t)(0x63aa09bcu | 1u))(sa_core, 0x80000000u);
    ((fn_sa_w2_t)(0x63aa0b60u | 1u))(sa_core, g_sa_pa + 0x0200u);
    __asm__ volatile(".inst 0xf57ff04f" ::: "memory");
    ((fn_sa_w2_t)(0x63aa08f4u | 1u))(sa_core, 1u);
    __asm__ volatile(".inst 0xf57ff04f" ::: "memory");
    ((fn_sa_w2_t)(0x63aa0978u | 1u))(sa_core, 1u);

    uint32_t f100 = 0u;
    for (uint32_t it = 0u; it < 200000u; it++) {
        f100 = mmio[0x100/4];
        if ((f100 & 0xffu) != 0u) break;
    }
    ((fn_sa_w2_t)(0x63aa0978u | 1u))(sa_core, 0u);
    ((fn_sa_w2_t)(0x63aa08f4u | 1u))(sa_core, 0u);
    mmio[0x104/4] = 0xffu;
    return ((f100 & 0xffu) == 1u) ? 0 : -1;
}

static uint32_t hook_vph_upd(void *self, void *p90, uint32_t flag)
{
    __atomic_fetch_add(&g_lv_vph_refs, 1u, __ATOMIC_ACQ_REL);
    if (p90 && !__atomic_load_n(&g_busy, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&g_lv_active, __ATOMIC_ACQUIRE) && g_pa_lv != 0u) {
        uint8_t *b = (uint8_t *)p90;
        uint32_t pa     = *(uint32_t *)(b + 0x00u);
        uint16_t buf_w  = *(uint16_t *)(b + 0x04u);
        uint16_t buf_h  = *(uint16_t *)(b + 0x06u);
        uint16_t disp_w = *(uint16_t *)(b + 0x0cu);
        uint16_t disp_h = *(uint16_t *)(b + 0x0eu);
        uint32_t ycc    = *(uint32_t *)(b + 0x20u);
        uint32_t dev_id = *(uint32_t *)(b + 0x4cu);
        int is_ddr  = (pa >= 0x15800000u && pa < 0x1fe00000u);
        int is_sram = (pa >= 0xfe000000u && pa < 0xff000000u);
        uint32_t mem_t = is_sram ? 1u : (is_ddr ? 2u : 0u);

        int valid_wh = (buf_w >= 512u && buf_w <= 1280u && (buf_w & 15u) == 0u &&
                        buf_h >= 360u && buf_h <= 960u);
#ifdef ZVC_DE24_LOG
        if (dev_id == 1u && flag == 0u && !valid_wh) {
            g_lv_cnt_pass++;
            g_lv_pass_pa   = pa;
            g_lv_pass_wh   = ((uint32_t)buf_w << 16) | buf_h;
            g_lv_pass_dwh  = ((uint32_t)disp_w << 16) | disp_h;
            g_lv_pass_ycc  = ycc;
            g_lv_pass_flag = flag;
        }
#endif
        if ((dev_id == 0u || dev_id == 1u) && flag == 0u && ycc == 1u &&
            (is_ddr || is_sram) && valid_wh) {
            uint16_t in_vw = (disp_w >= 320u && disp_w <= buf_w) ? disp_w : buf_w;
            uint16_t in_vh = (disp_h >= 240u && disp_h <= buf_h) ? disp_h : buf_h;
            uint32_t src_sz = is_sram ? 0x0010a400u : 0x0012c000u;
            if (g_lv_wait_sram || g_lv_settle > 0u) {
                if (dev_id == 1u) {
                    if (g_lv_wait_sram) {
                        if (is_sram || g_lv_wait_max == 0u) g_lv_wait_sram = 0u;
                        else g_lv_wait_max--;
                    } else if (g_lv_settle > 0u) {
                        g_lv_settle--;
                    }
                    g_lv_last_mem = mem_t;
                }
                __atomic_fetch_sub(&g_lv_vph_refs, 1u, __ATOMIC_ACQ_REL);
                return g_vph_orig_upd(self, p90, flag);
            }

            if (dev_id == 1u) {
                int mem_chg = (g_lv_last_mem != 0u && mem_t != g_lv_last_mem);
                g_lv_last_mem = mem_t;
                if (mem_chg && g_lv_ok_frame && g_lv_cur_out_pa != 0u) {
                    g_lv_hold_frames = 1u;
                }
                if (g_lv_hold_frames > 0u) {
                    g_lv_hold_frames--;
#ifdef ZVC_DE24_LOG
                    g_lv_cnt_hold++;
#endif
                } else if (__atomic_load_n(&g_rc_inflight, __ATOMIC_ACQUIRE) == 0u) {
                    __atomic_store_n(&g_lv_sa_busy, 1u, __ATOMIC_RELEASE);
                    if (__atomic_load_n(&g_lv_active, __ATOMIC_ACQUIRE) && g_pa_lv != 0u) {
                        g_lv_buf_idx = (g_lv_buf_idx + 1u) & 3u;
                        uint32_t out_pa = g_pa_lv + (1u + g_lv_buf_idx) * LV_RING_STRIDE;
                        uint32_t rrc = lv_rc_scale_ex_rtos(pa, src_sz, buf_w, buf_h, in_vw, in_vh, 1u,
                                                           out_pa, g_lv_w, g_lv_h);
                        if (rrc == 0u) {
                            if (lv_sa6_blend_rtos(out_pa, g_pa_lv, out_pa) == 0) {
                                g_lv_cur_out_pa = out_pa;
                                g_lv_ok_frame = 1u;
#ifdef ZVC_DE24_LOG
                                g_lv_cnt_ok++;
#endif
                            }
#ifdef ZVC_DE24_LOG
                            else { g_lv_cnt_sa_fail++; }
#endif
                        }
#ifdef ZVC_DE24_LOG
                        else { g_lv_cnt_rc_fail++; g_lv_last_rrc = rrc; g_lv_pass_wh = ((uint32_t)buf_w << 16) | buf_h; g_lv_pass_dwh = ((uint32_t)disp_w << 16) | disp_h; }
#endif
                    }
                    __atomic_store_n(&g_lv_sa_busy, 0u, __ATOMIC_RELEASE);
                }
            }
            if (g_lv_ok_frame && g_lv_cur_out_pa != 0u) {
                uint32_t s04 = *(uint32_t *)(b + 0x04u);
                uint32_t s0c = *(uint32_t *)(b + 0x0cu);
                *(uint32_t *)(b + 0x00u) = g_lv_cur_out_pa;
                *(uint16_t *)(b + 0x04u) = g_lv_w;
                *(uint16_t *)(b + 0x06u) = g_lv_h;
                *(uint16_t *)(b + 0x0cu) = g_lv_w;
                *(uint16_t *)(b + 0x0eu) = g_lv_h;
                *(uint32_t *)(b + 0x20u) = 0u;
                uint32_t rc = g_vph_orig_upd(self, p90, flag);
                *(uint32_t *)(b + 0x00u) = pa;
                *(uint32_t *)(b + 0x04u) = s04;
                *(uint32_t *)(b + 0x0cu) = s0c;
                *(uint32_t *)(b + 0x20u) = ycc;
                __atomic_fetch_sub(&g_lv_vph_refs, 1u, __ATOMIC_ACQ_REL);
                return rc;
            }
        } else if (dev_id == 1u && flag == 0u && ycc == 1u && (is_ddr || is_sram) &&
                   !g_lv_wait_sram && g_lv_settle == 0u &&
                   g_lv_ok_frame && g_lv_cur_out_pa != 0u) {
            g_lv_last_mem = mem_t;
#ifdef ZVC_DE24_LOG
            g_lv_cnt_pass++;
            g_lv_pass_pa   = pa;
            g_lv_pass_wh   = ((uint32_t)buf_w << 16) | buf_h;
            g_lv_pass_dwh  = ((uint32_t)disp_w << 16) | disp_h;
            g_lv_pass_ycc  = ycc;
            g_lv_pass_flag = flag;
#endif
            uint32_t s04 = *(uint32_t *)(b + 0x04u);
            uint32_t s0c = *(uint32_t *)(b + 0x0cu);
            *(uint32_t *)(b + 0x00u) = g_lv_cur_out_pa;
            *(uint16_t *)(b + 0x04u) = g_lv_w;
            *(uint16_t *)(b + 0x06u) = g_lv_h;
            *(uint16_t *)(b + 0x0cu) = g_lv_w;
            *(uint16_t *)(b + 0x0eu) = g_lv_h;
            *(uint32_t *)(b + 0x20u) = 0u;
            uint32_t rc = g_vph_orig_upd(self, p90, flag);
            *(uint32_t *)(b + 0x00u) = pa;
            *(uint32_t *)(b + 0x04u) = s04;
            *(uint32_t *)(b + 0x0cu) = s0c;
            *(uint32_t *)(b + 0x20u) = ycc;
            __atomic_fetch_sub(&g_lv_vph_refs, 1u, __ATOMIC_ACQ_REL);
            return rc;
        }
    }
    __atomic_fetch_sub(&g_lv_vph_refs, 1u, __ATOMIC_ACQ_REL);
    return g_vph_orig_upd(self, p90, flag);
}

static int de24_disarm_locked(void)
{
#ifdef ZVC_DE24_LOG
    if (g_lv_cnt_ok || g_lv_cnt_pass || g_lv_cnt_hold) de24_log_lv_summary("DISARM");
    DE24_LOG("zvc_de24: DISARM mode=%u cont=%u\n", g_blend_mode, g_continuous);
#endif
    __atomic_store_n(&g_lv_active, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_shot_ready, 0u, __ATOMIC_RELEASE);
    if (g_vph_obj && g_vph_orig_vtbl) {
        g_vph_obj[0] = g_vph_orig_vtbl;
        __asm__ volatile(".inst 0xf57ff04f" ::: "memory");
        g_msleep(40u);
        g_vph_orig_vtbl = 0u;
        g_vph_obj = 0;
    }
    int idle = de24_wait_hw_idle(500u);
    int rc_lv = (g_h_lv != 0xffffu || g_h_lv2 != 0xffffu) ? de24_release_dmm_reliable(6u) : 0;
    int rc_s2 = (g_h_low1 != 0xffffu || g_h_low2 != 0xffffu || g_h_big != 0xffffu) ? de24_release_dmm_reliable(4u) : 0;
    int clean = (idle == 0 && rc_lv == 0 && rc_s2 == 0) ? 1 : 0;
    if (g_s1_main_buf) { g_vfree(g_s1_main_buf); g_s1_main_buf = 0; }
    if (g_s1_scrn_buf) { g_vfree(g_s1_scrn_buf); g_s1_scrn_buf = 0; }
    if (g_s2_scrn_tmp) { g_vfree(g_s2_scrn_tmp); g_s2_scrn_tmp = 0; }
    __atomic_store_n(&g_armed, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_draining, clean ? 0u : 1u, __ATOMIC_RELEASE);
    /* Retain 32KB SA6 DMA workspace only if an abandoned SA6/DMA op never drained. */
    if (g_sa_ws && clean) {
        g_dfree((void *)0, 32768u, g_sa_ws, g_sa_pa);
        g_sa_ws = 0; g_sa_pa = 0u;
    }
    return clean ? 0 : -16;
}

static long de24_arm_locked(void)
{
    if (!g_syms_ok) return -38;
    if (__atomic_load_n(&g_armed, __ATOMIC_ACQUIRE)) {
        /* Re-arming resets Shot 1 cleanly after draining any live VPH/DMA op */
        __atomic_store_n(&g_lv_active, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_shot_ready, 0u, __ATOMIC_RELEASE);
        if (de24_wait_hw_idle(500u) != 0)
            return -16;
        if ((g_h_lv != 0xffffu || g_h_lv2 != 0xffffu) && de24_release_dmm_reliable(6u) != 0)
            return -16;
        return 0;
    }
    if (de24_wait_hw_idle(200u) != 0)
        return -16;
    if ((g_h_lv != 0xffffu || g_h_lv2 != 0xffffu) && de24_release_dmm_reliable(6u) != 0)
        return -16;
    if ((g_h_low1 != 0xffffu || g_h_low2 != 0xffffu || g_h_big != 0xffffu) && de24_release_dmm_reliable(4u) != 0)
        return -16;
    if (!g_sa_ws) {
        g_sa_ws = (uint8_t *)g_dalloc((void *)0, 32768u, &g_sa_pa, 0xd0u);
        if (!g_sa_ws) return -12;
    }
    de_memset(g_sa_ws, 0, 32768u);
    de_copy(g_sa_ws, sa_mle_v5_bin, SA_MLE_V5_LEN);

    g_s1_main_cap = S1_MAIN_CAP_HI;
    g_s1_main_buf = (uint8_t *)g_vmalloc(g_s1_main_cap);
    if (!g_s1_main_buf) {
        g_s1_main_cap = S1_MAIN_CAP_MID;
        g_s1_main_buf = (uint8_t *)g_vmalloc(g_s1_main_cap);
    }
    if (!g_s1_main_buf) {
        g_s1_main_cap = S1_MAIN_CAP_LO;
        g_s1_main_buf = (uint8_t *)g_vmalloc(g_s1_main_cap);
    }
    g_s1_scrn_buf = (uint8_t *)g_vmalloc(S1_SCRN_CAP);
    g_s2_scrn_tmp = (uint8_t *)g_vmalloc(S1_SCRN_CAP);
    if (!g_s1_main_buf || !g_s1_scrn_buf || !g_s2_scrn_tmp) {
        de24_disarm_locked();
        return -12;
    }

    g_vph_obj = ((fn_get_vph_t)(0x63723438u | 1u))();
    if (g_vph_obj && g_vph_obj[0] >= 0x63000000u && g_vph_obj[0] < 0x66000000u) {
        g_vph_orig_vtbl = g_vph_obj[0];
        uint32_t *ov = (uint32_t *)(uintptr_t)g_vph_orig_vtbl;
        for (int i = 0; i < 16; i++) g_vph_shadow_vtbl[i] = ov[i];
        g_vph_orig_upd = (fn_vph_upd_t)(uintptr_t)ov[0];
        g_vph_shadow_vtbl[0] = (uint32_t)(uintptr_t)&hook_vph_upd;
        __asm__ volatile(".inst 0xf57ff04f" ::: "memory");
        g_vph_obj[0] = (uint32_t)(uintptr_t)g_vph_shadow_vtbl;
        __asm__ volatile(".inst 0xf57ff04f" ::: "memory");
    }
    __atomic_store_n(&g_draining, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_shot_ready, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_armed, 1u, __ATOMIC_RELEASE);
    return 0;
}

static long handle_write_still(void *info_user)
{
    if (!__atomic_load_n(&g_armed, __ATOMIC_ACQUIRE) || !g_s1_main_buf) return 0;
    if (g_copy_from_user(g_info_buf, info_user, 0x100u) != 0u) return -1;
    uint32_t main_ptr = *(uint32_t *)(g_info_buf + 0x98u);
    uint32_t main_sz  = *(uint32_t *)(g_info_buf + 0x9cu);
    uint32_t thum_ptr = *(uint32_t *)(g_info_buf + 0xa8u);
    uint32_t thum_sz  = *(uint32_t *)(g_info_buf + 0xacu);
    uint32_t scrn_ptr = *(uint32_t *)(g_info_buf + 0xb8u);
    uint32_t scrn_sz  = *(uint32_t *)(g_info_buf + 0xbcu);

    /* Distinguish Shot 1 vs Shot 2 BEFORE capacity validation so an oversized or
     * invalid Shot 2 never returns 0 early leaving Shot 1 stale for Shot 3. */
    if (__atomic_load_n(&g_shot_ready, __ATOMIC_ACQUIRE) == 0u) {
        if (!main_ptr || main_sz < 1024u || g_s1_main_cap <= 2u || main_sz > g_s1_main_cap - 2u)
            return 0;
        if (read_img_buf(main_ptr, main_sz, g_s1_main_buf + 2u) != 0) return 0;
        uint32_t w = 0u, h = 0u, ex = 0u; int has_soi = 0;
        if (parse_jpeg_info(g_s1_main_buf + 2u, main_sz, &w, &h, &ex, &has_soi, 0, 0, 0) != 0) return 0;
        DE24_LOG("zvc_de24: S1 main=%08x(%u) thum=%08x(%u) scrn=%08x(%u) %ux%u ex=%u soi=%d\n",
                 main_ptr, main_sz, thum_ptr, thum_sz, scrn_ptr, scrn_sz, w, h, ex, has_soi);
        if (!has_soi) { g_s1_main_buf[0] = 0xffu; g_s1_main_buf[1] = 0xd8u; g_s1_main_len = main_sz + 2u; }
        else { g_s1_main_buf[0] = 0u; g_s1_main_buf[1] = 0u; g_s1_main_len = main_sz; }
        g_s1_main_w = w; g_s1_main_h = h;
        de24_select_lv_dims(w, h);
        g_s1_scrn_len = 0u;
        if (scrn_ptr && scrn_sz > 256u && scrn_sz <= S1_SCRN_CAP - 2u &&
            read_img_buf(scrn_ptr, scrn_sz, g_s1_scrn_buf + 2u) == 0) {
            uint32_t sw = 0u, sh = 0u, sex = 0u; int shas = 0;
            if (parse_jpeg_info(g_s1_scrn_buf + 2u, scrn_sz, &sw, &sh, &sex, &shas, 0, 0, 0) == 0 &&
                sw <= 4096u && sh <= 4096u) {
                g_s1_scrn_len = scrn_sz; g_s1_scrn_w = sw; g_s1_scrn_h = sh;
            }
        }
        __atomic_store_n(&g_shot_ready, 1u, __ATOMIC_RELEASE);
        int exact_ghost = 0;
        if (g_vph_orig_vtbl) {
            __atomic_store_n(&g_lv_active, 0u, __ATOMIC_RELEASE);
            if (de24_wait_hw_idle(200u) == 0 &&
                run_on_jpegtsk(5u, 0u, 0) == 0 && g_w_rc1 == 0u &&
                g_h_lv != 0xffffu && g_pa_lv != 0u) {
                /* Stage Shot 1 screenNail inside the idle Quad-Ring region [LV_RING_STRIDE .. g_sz_lv)
                 * (>= 2.25 MiB guaranteed in-bounds, eliminating the old +5*LV_RING_STRIDE OOB write
                 * and 576 KB truncation of high-detail screenNails) — ghost is strictly Shot 1 only. */
                uint32_t scrn_tmp_cap = (g_sz_lv > LV_RING_STRIDE) ? (g_sz_lv - LV_RING_STRIDE) : 0u;
                if (g_h_lv2 != 0xffffu && g_pa_lv2 != 0u && g_s1_scrn_len > 256u &&
                    g_s1_scrn_w > 0u && g_s1_scrn_h > 0u &&
                    g_s1_scrn_w * g_s1_scrn_h * 2u <= g_sz_lv2 && scrn_tmp_cap >= 0x10000u) {
                    uint32_t s1w = 0u, s1h = 0u, s1ex = 0u; int s1has = 0;
                    fn_conv_t fn_c = (fn_conv_t)(0x63c48e0cu | 1u);
                    uint32_t scrn_tmp_pa = g_pa_lv + LV_RING_STRIDE;
                    uint8_t *va_j = (uint8_t *)(uintptr_t)fn_c(scrn_tmp_pa, 0x10u, 3u);
                    if (va_j && parse_jpeg_info(g_s1_scrn_buf + 2u, g_s1_scrn_len, &s1w, &s1h, &s1ex, &s1has, 0, 0, 0) == 0 &&
                        s1w == g_s1_scrn_w && s1h == g_s1_scrn_h &&
                        g_s1_scrn_len > s1ex + 128u) {
                        uint32_t dec_in_len = (g_s1_scrn_len - s1ex) + 2u;
                        uint32_t dec_buf_sz = (dec_in_len + 0xfffu) & ~0xfffu;
                        if (dec_buf_sz < 0x10000u) dec_buf_sz = 0x10000u;
                        if (dec_buf_sz <= scrn_tmp_cap) {
                            va_j[0] = 0xffu; va_j[1] = 0xd8u;
                            de_copy(va_j + 2u, g_s1_scrn_buf + 2u + s1ex, g_s1_scrn_len - s1ex);
                            if (hw_jpeg_decode(scrn_tmp_pa, dec_in_len, g_pa_lv2, s1w, s1h) == 0) {
                                if (run_on_jpegtsk(7u, (s1w << 16) | (s1h & 0xffffu), 0) == 0 && g_w_rc1 == 0u) {
                                    exact_ghost = 1;
                                    __atomic_store_n(&g_lv_active, 1u, __ATOMIC_RELEASE);
                                }
                            }
                        }
                    }
                }
                if (!exact_ghost) {
                    /* Never fake a ghost by snapping a post-shutter LiveView frame; release LV DMM cleanly. */
                    de24_release_dmm_reliable(6u);
                }
            }
        }
        return 0;
    }

    /* SHOT 2: Disable LiveView ghost, drain any active VPH/DMA op, and return LV DMM pools! */
#ifdef ZVC_DE24_LOG
    de24_log_lv_summary("S2");
    uint32_t t0 = de_now_ms(), t_dmm = t0, t_dec2 = t0, t_dec1 = t0, t_bld = t0, t_enc = t0, t_scrn = t0;
    uint32_t enc_passes = 0u;
#endif
    __atomic_store_n(&g_lv_active, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_shot_ready, 0u, __ATOMIC_RELEASE);
    int shot2_rc = -5;
    if (de24_wait_hw_idle(500u) != 0) goto finish_shot2;
    if ((g_h_lv != 0xffffu || g_h_lv2 != 0xffffu) && de24_release_dmm_reliable(6u) != 0)
        goto finish_shot2;
    if (!main_ptr || main_sz < 1024u || main_sz > S2_MAIN_ENC_MAX - 2u)
        goto finish_shot2;

    if (run_on_jpegtsk(3u, 0u, 0) != 0 || !g_dmm_ok) goto finish_shot2;
#ifdef ZVC_DE24_LOG
    t_dmm = de_now_ms();
#endif
    int zero_copy = (g_h_low2 != 0xffffu);

    fn_conv_t fn_conv = (fn_conv_t)(0x63c48e0cu | 1u);
    uint8_t *va_low1 = (uint8_t *)(uintptr_t)fn_conv(g_pa_low1, 0x10u, 3u);
    uint8_t *va_big  = (uint8_t *)(uintptr_t)fn_conv(g_pa_big,  0x10u, 3u);
    if (!va_low1 || !va_big) goto cleanup_dmm;

    uint32_t pa_jscr = zero_copy ? g_pa_big : g_pa_low1;
    uint8_t *va_jscr = zero_copy ? va_big   : va_low1;
    uint32_t sz_jscr = zero_copy ? g_sz_big : g_sz_low1;
    if (sz_jscr < S2_MAIN_ENC_MAX || main_sz > sz_jscr - 2u || g_s1_main_len > sz_jscr)
        goto cleanup_dmm;

    if (read_img_buf(main_ptr, main_sz, va_jscr + 2u) != 0) goto cleanup_dmm;
    uint32_t w = 0u, h = 0u, exif_len = 0u; int has_soi = 0, has_qtab = 0;
    if (parse_jpeg_info(va_jscr + 2u, main_sz, &w, &h, &exif_len, &has_soi, g_qtab_y, g_qtab_c, &has_qtab) != 0) goto cleanup_dmm;
    if (w != g_s1_main_w || h != g_s1_main_h) goto cleanup_dmm;
    uint32_t frame_bytes = w * h * 2u;
    if (zero_copy) {
        if (frame_bytes > g_sz_low1 || frame_bytes > g_sz_low2) goto cleanup_dmm;
    } else {
        uint32_t check_half = (h / 2u) & ~15u;
        if (check_half == 0u || frame_bytes > g_sz_big / 2u ||
            g_sz_low1 < 0x03000000u || check_half * w * 2u > 0x01800000u)
            goto cleanup_dmm;
    }

    uint32_t pa_yuv1 = zero_copy ? g_pa_low1 : g_pa_big;
    uint32_t pa_yuv2 = zero_copy ? g_pa_low2 : (g_pa_big + frame_bytes);

    /* 1. Decode Shot 2 -> pa_yuv2 */
    uint32_t s2_pa = pa_jscr + 2u, s2_len = main_sz;
    if (!has_soi) { va_jscr[0] = 0xffu; va_jscr[1] = 0xd8u; s2_pa = pa_jscr; s2_len = main_sz + 2u; }
    if (hw_jpeg_decode(s2_pa, s2_len, pa_yuv2, w, h) != 0) goto cleanup_dmm;
#ifdef ZVC_DE24_LOG
    t_dec2 = de_now_ms();
#endif

    /* 2. Decode Shot 1 -> pa_yuv1 */
    uint32_t s1_off = (g_s1_main_buf[0] == 0xffu && g_s1_main_buf[1] == 0xd8u) ? 0u : 2u;
    de_copy(va_jscr, g_s1_main_buf + s1_off, g_s1_main_len);
    if (hw_jpeg_decode(pa_jscr, g_s1_main_len, pa_yuv1, w, h) != 0) goto cleanup_dmm;
#ifdef ZVC_DE24_LOG
    t_dec1 = de_now_ms();
#endif

    /* 3. SA6 core[3] 24MP hardware blend */
    uint32_t mode = g_blend_mode;
    if (zero_copy) {
        if (hw_sa6_blend(pa_yuv1, pa_yuv2, pa_yuv1, w, h, mode) != 0) goto cleanup_dmm;
    } else {
        uint32_t half_h = (h / 2u) & ~15u;
        for (uint32_t y = 0u; y < h; y += half_h) {
            uint32_t sh  = (y + half_h <= h) ? half_h : (h - y);
            uint32_t off = y * w * 2u;
            uint32_t sb  = sh * w * 2u;
            hw_dma_copy(g_pa_low1,               g_pa_big + off,               sb, va_low1,               va_big + off);
            hw_dma_copy(g_pa_low1 + 0x01800000u, g_pa_big + frame_bytes + off, sb, va_low1 + 0x01800000u, va_big + frame_bytes + off);
            if (hw_sa6_blend(g_pa_low1, g_pa_low1 + 0x01800000u, g_pa_low1, w, sh, mode) != 0) goto cleanup_dmm;
            hw_dma_copy(g_pa_big + off, g_pa_low1, sb, va_big + off, va_low1);
        }
    }
#ifdef ZVC_DE24_LOG
    t_bld = de_now_ms();
#endif

    /* 4. Re-encode 24MP mainJpg (predict first-pass Q when Shot 1 > 1.125x Shot 2 to skip pass 2) */
    if (exif_len > 0x40000u || exif_len > main_sz) exif_len = has_soi ? 2u : 0u;
    if (exif_len > 0u && read_img_buf(main_ptr, exif_len, va_jscr) != 0) goto cleanup_dmm;

    uint32_t new_len = 0u;
    uint32_t q_init = (has_qtab && g_s1_main_len > main_sz + (main_sz >> 3)) ? 0x42300000u : 0x42480000u;
    int erc = hw_jpeg_encode(pa_yuv1, pa_jscr, S2_MAIN_ENC_MAX, w, h, exif_len, q_init,
                             has_qtab ? g_qtab_y : 0, has_qtab ? g_qtab_c : 0, &new_len);
#ifdef ZVC_DE24_LOG
    enc_passes = 1u;
#endif
    if ((erc != 0 || new_len > main_sz) && has_qtab && new_len > 0u) {
        static const uint32_t q_tbl[9] = {
            0x42300000u, 0x42240000u, 0x42140000u, 0x42040000u,
            0x41f00000u, 0x41d80000u, 0x41c00000u, 0x41a00000u, 0x41800000u
        };
        uint32_t pct = (main_sz * 100u) / new_len;
        uint32_t qi = (pct >= 95u) ? 0u : (pct >= 90u) ? 1u : (pct >= 82u) ? 2u :
                      (pct >= 75u) ? 3u : (pct >= 68u) ? 4u : (pct >= 60u) ? 5u :
                      (pct >= 52u) ? 6u : (pct >= 44u) ? 7u : 8u;
        if (q_init == 0x42300000u && qi == 0u) qi = 1u;
        erc = hw_jpeg_encode(pa_yuv1, pa_jscr, S2_MAIN_ENC_MAX, w, h, exif_len, q_tbl[qi], g_qtab_y, g_qtab_c, &new_len);
#ifdef ZVC_DE24_LOG
        enc_passes++;
#endif
        if ((erc != 0 || new_len > main_sz) && qi < 8u) {
            uint32_t qi2 = (qi + 2u <= 8u) ? (qi + 2u) : 8u;
            erc = hw_jpeg_encode(pa_yuv1, pa_jscr, S2_MAIN_ENC_MAX, w, h, exif_len, q_tbl[qi2], g_qtab_y, g_qtab_c, &new_len);
#ifdef ZVC_DE24_LOG
            enc_passes++;
#endif
        }
    }
    if (erc != 0 || new_len > main_sz) {
        static const uint32_t fb_q[4] = { 0x42480000u, 0x420c0000u, 0x41c80000u, 0x41800000u };
        for (uint32_t fi = 0u; fi < 4u; fi++) {
            erc = hw_jpeg_encode(pa_yuv1, pa_jscr, S2_MAIN_ENC_MAX, w, h, exif_len, fb_q[fi], 0, 0, &new_len);
#ifdef ZVC_DE24_LOG
            enc_passes++;
#endif
            if (erc == 0 && new_len > 32u && new_len <= main_sz) break;
        }
    }
    int main_ok = 0;
    /* Stage a verified full-path backup of Shot 2's untouched main_ptr BEFORE overwriting:
     *   - zero_copy: va_big + S2_MAIN_ENC_MAX (>=72 MiB spare in g_pa_big)
     *   - striped:   va_big + frame_bytes (pa_yuv2 region in g_pa_big, dead after Step 3 blend!)
     * If backup staging fails, exit before modifying main_ptr. Any partial write or size update
     * failure restores both main_ptr bytes and the original main_sz length. */
    uint8_t *va_s2_backup = (uint8_t *)0;
    if (zero_copy) {
        if (g_sz_big >= S2_MAIN_ENC_MAX && main_sz <= g_sz_big - S2_MAIN_ENC_MAX)
            va_s2_backup = va_big + S2_MAIN_ENC_MAX;
    } else {
        if (g_sz_big > frame_bytes && main_sz <= g_sz_big - frame_bytes)
            va_s2_backup = va_big + frame_bytes;
    }
    if (erc == 0 && new_len > 32u && new_len <= main_sz && va_s2_backup != (uint8_t *)0 &&
        read_img_buf(main_ptr, main_sz, va_s2_backup) == 0 &&
        g_copy_to_user((uint8_t *)info_user + 0x9cu, &main_sz, 4u) == 0u) {
        int wrc = write_img_buf(va_jscr, main_ptr, new_len);
        if (wrc == 0 && g_copy_to_user((uint8_t *)info_user + 0x9cu, &new_len, 4u) == 0u) {
            main_ok = 1;
            shot2_rc = 0;
            DE24_LOG("zvc_de24: S2 main OK %u->%u zc=%d mode=%u ex=%u h=%02x%02x%02x%02x t=%02x%02x\n",
                     main_sz, new_len, zero_copy, mode, exif_len,
                     va_jscr[0], va_jscr[1], va_jscr[2], va_jscr[3],
                     va_jscr[new_len - 2u], va_jscr[new_len - 1u]);
        } else {
            /* Partial/failed write_img_buf OR failed size update: restore original image & length! */
            int r1 = write_img_buf(va_s2_backup, main_ptr, main_sz);
            if (r1 != 0) r1 = write_img_buf(va_s2_backup, main_ptr, main_sz);
            unsigned long r2 = g_copy_to_user((uint8_t *)info_user + 0x9cu, &main_sz, 4u);
            if (r2 != 0u) r2 = g_copy_to_user((uint8_t *)info_user + 0x9cu, &main_sz, 4u);
            (void)r1; (void)r2;
            DE24_LOG("zvc_de24: S2 main commit ROLLBACK wrc=%d new=%u orig=%u\n", wrc, new_len, main_sz);
        }
    } else {
        DE24_LOG("zvc_de24: S2 main SKIP erc=%d new=%u orig=%u zc=%d\n", erc, new_len, main_sz, zero_copy);
    }
#ifdef ZVC_DE24_LOG
    t_enc = de_now_ms();
#endif

    /* 5. Blend screenNail (1616x1080) & hardware-scale EXIF thumJpg (160x120) ONLY if mainJpg succeeded! */
    if (main_ok && g_s1_scrn_len > 256u && scrn_ptr && scrn_sz > 256u && scrn_sz <= S1_SCRN_CAP &&
        read_img_buf(scrn_ptr, scrn_sz, g_s2_scrn_tmp) == 0) {
        uint32_t sw = 0u, sh = 0u, sex = 0u; int shas = 0, sq = 0;
        if (parse_jpeg_info(g_s2_scrn_tmp, scrn_sz, &sw, &sh, &sex, &shas, g_qtab_y, g_qtab_c, &sq) == 0 &&
            sw == g_s1_scrn_w && sh == g_s1_scrn_h && sw * sh * 2u <= 0x00800000u && scrn_sz > sex + 128u) {
            uint32_t sy1 = g_pa_low1 + 0x00800000u;
            uint32_t sy2 = g_pa_low1 + 0x01000000u;
            va_jscr[0] = 0xffu; va_jscr[1] = 0xd8u;
            de_copy(va_jscr + 2u, g_s2_scrn_tmp + sex, scrn_sz - sex);
            int sd2 = hw_jpeg_decode(pa_jscr, (scrn_sz - sex) + 2u, sy2, sw, sh);
            int sd1 = -1;
            if (sd2 == 0) {
                uint32_t s1w = 0u, s1h = 0u, s1ex = 0u; int s1has = 0;
                if (parse_jpeg_info(g_s1_scrn_buf + 2u, g_s1_scrn_len, &s1w, &s1h, &s1ex, &s1has, 0, 0, 0) == 0 &&
                    g_s1_scrn_len > s1ex + 128u) {
                    va_jscr[0] = 0xffu; va_jscr[1] = 0xd8u;
                    de_copy(va_jscr + 2u, g_s1_scrn_buf + 2u + s1ex, g_s1_scrn_len - s1ex);
                    sd1 = hw_jpeg_decode(pa_jscr, (g_s1_scrn_len - s1ex) + 2u, sy1, sw, sh);
                }
            }
            if (sd1 == 0 && hw_sa6_blend(sy1, sy2, sy1, sw, sh, mode) == 0) {
                if (sex > 0x20000u) sex = shas ? 2u : 0u;
                if (sex > 0u) de_copy(va_jscr, g_s2_scrn_tmp, sex);
                uint32_t slen = 0u;
                int se = hw_jpeg_encode(sy1, pa_jscr, 0x200000u, sw, sh, sex, 0x42480000u,
                                        sq ? g_qtab_y : 0, sq ? g_qtab_c : 0, &slen);
                if (se != 0 || slen > scrn_sz) {
                    se = hw_jpeg_encode(sy1, pa_jscr, 0x200000u, sw, sh, sex, 0x42480000u, 0, 0, &slen);
                }
                if (se == 0 && slen > 32u && slen <= scrn_sz && write_img_buf(va_jscr, scrn_ptr, slen) == 0) {
                    g_copy_to_user((uint8_t *)info_user + 0xbcu, &slen, 4u);
                    DE24_LOG("zvc_de24: S2 scrn OK %u->%u\n", scrn_sz, slen);
                }

                /* 6. EXIF 160x120 thumbnail (thumJpg) hardware scale & replace! */
                if (thum_ptr && thum_sz > 256u && thum_sz <= S2_THUM_CAP &&
                    read_img_buf(thum_ptr, thum_sz, g_thum_tmp) == 0) {
                    uint32_t tw = 0u, th = 0u, tex = 0u; int thas = 0;
                    if (parse_jpeg_info(g_thum_tmp, thum_sz, &tw, &th, &tex, &thas, 0, 0, 0) == 0 &&
                        tw == 160u && th == 120u && tex <= 0x4000u) {
                        g_sc_src_pa = sy1; g_sc_dst_pa = sy2;
                        g_sc_sw = (uint16_t)sw; g_sc_sh = (uint16_t)sh;
                        g_sc_dw = (uint16_t)tw; g_sc_dh = (uint16_t)th;
                        if (run_on_jpegtsk(8u, 0u, 0) == 0 && g_w_rc1 == 0u) {
                            static const uint32_t tq[] = { 0x42480000u, 0x420c0000u, 0x41c80000u };
                            if (tex > 0u) de_copy(va_jscr, g_thum_tmp, tex);
                            uint32_t tlen = 0u; int te = -1;
                            for (uint32_t qi = 0u; qi < 3u; qi++) {
                                te = hw_jpeg_encode(sy2, pa_jscr, 0x20000u, tw, th, tex, tq[qi], 0, 0, &tlen);
                                if (te == 0 && tlen > 64u && tlen <= thum_sz) break;
                            }
                            if (te == 0 && tlen > 64u && tlen <= thum_sz) {
                                /* Keep original thum_sz intact (zero-pad after FF D9) so WriteStill's APP1/XMP framing stays 100% exact! */
                                if (tlen < thum_sz) de_memset(va_jscr + tlen, 0, thum_sz - tlen);
                                if (write_img_buf(va_jscr, thum_ptr, thum_sz) == 0) {
                                    DE24_LOG("zvc_de24: S2 thum OK %u(pad=%u) (tex=%u soi=%d)\n", tlen, thum_sz, tex, thas);
                                }
                            } else {
                                DE24_LOG("zvc_de24: S2 thum SKIP te=%d tlen=%u orig=%u\n", te, tlen, thum_sz);
                            }
                        }
                    } else {
                        DE24_LOG("zvc_de24: S2 thum SKIP parse tw=%u th=%u sz=%u\n", tw, th, thum_sz);
                    }
                }
            }
        }
    }

cleanup_dmm:
    de24_release_dmm_reliable(4u);
#ifdef ZVC_DE24_LOG
    t_scrn = de_now_ms();
    DE24_LOG("zvc_de24: S2 ms dmm=%u dec2=%u dec1=%u bld=%u enc=%u(p=%u) scrn=%u tot=%u uslp=%d\n",
             t_dmm - t0, t_dec2 - t_dmm, t_dec1 - t_dec2, t_bld - t_dec1,
             t_enc - t_bld, enc_passes, t_scrn - t_enc, t_scrn - t0, g_usleep_range ? 1 : 0);
#endif
finish_shot2:
    if (!__atomic_load_n(&g_continuous, __ATOMIC_ACQUIRE)) {
        de24_disarm_locked();
    }
    return shot2_rc;
}

void zvc_de24_init(void)
{
    g_dalloc  = (fn_dma_alloc_t)kallsyms_lookup_name("dma_alloc_coherent");
    g_dfree   = (fn_dma_free_t)kallsyms_lookup_name("dma_free_coherent");
    g_vmalloc = (fn_vmalloc_t)kallsyms_lookup_name("vmalloc");
    g_vfree   = (fn_vfree_t)kallsyms_lookup_name("vfree");
    g_kmemcpy = (fn_memcpy_t)kallsyms_lookup_name("memcpy");
    g_msleep  = (fn_msleep_t)kallsyms_lookup_name("msleep");
    g_usleep_range = (fn_usleep_range_t)kallsyms_lookup_name("usleep_range");
#ifdef ZVC_DE24_LOG
    g_gettimeofday = (fn_gettimeofday_t)kallsyms_lookup_name("do_gettimeofday");
    g_filp_open    = (fn_filp_open_t)kallsyms_lookup_name("filp_open");
    g_filp_close   = (fn_filp_close_t)kallsyms_lookup_name("filp_close");
    g_vfs_write    = (fn_vfs_write_t)kallsyms_lookup_name("vfs_write");
    g_vsnprintf    = (fn_vsnprintf_t)kallsyms_lookup_name("vsnprintf");
#endif
    g_dma330  = (fn_dma330_t)kallsyms_lookup_name("dma330_mem_transfer_async");
    g_copy_from_user = (fn_copy_u_t)kallsyms_lookup_name("arm_copy_from_user");
    if (!g_copy_from_user) g_copy_from_user = (fn_copy_u_t)kallsyms_lookup_name("__copy_from_user");
    g_copy_to_user = (fn_copy_u_t)kallsyms_lookup_name("arm_copy_to_user");
    if (!g_copy_to_user) g_copy_to_user = (fn_copy_u_t)kallsyms_lookup_name("__copy_to_user");
    g_syms_ok = (g_dalloc && g_dfree && g_vmalloc && g_vfree && g_msleep &&
                 g_copy_from_user && g_copy_to_user) ? 1 : 0;
}

long zvc_de24_dispatch(unsigned int fd, const void *buf, unsigned long count)
{
    if (fd == ZVC_FD_DE24_HOOK) {
        if (count != 0x100u || !buf) return -22;
        __atomic_fetch_add(&g_ws_seq, 1u, __ATOMIC_ACQ_REL);
        if (!__atomic_load_n(&g_armed, __ATOMIC_ACQUIRE)) return 0;
        if (__atomic_exchange_n(&g_in_ws, 1u, __ATOMIC_ACQ_REL) != 0u) return -16;
        __atomic_store_n(&g_busy, 1u, __ATOMIC_RELEASE);
        long r = handle_write_still((void *)buf);
        __atomic_store_n(&g_busy, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_in_ws, 0u, __ATOMIC_RELEASE);
        return r;
    }
    if (fd == ZVC_FD_DE24_CTRL) {
        uint32_t arg = (uint32_t)(uintptr_t)buf;
        switch (count) {
        case DE24_CMD_GET_STATE: {
            uint32_t armed = __atomic_load_n(&g_armed, __ATOMIC_ACQUIRE);
            uint32_t busy = (__atomic_load_n(&g_draining, __ATOMIC_ACQUIRE) != 0u ||
                             __atomic_load_n(&g_in_ws, __ATOMIC_ACQUIRE) != 0u ||
                             __atomic_load_n(&g_busy, __ATOMIC_ACQUIRE) != 0u ||
                             __atomic_load_n(&g_rc_inflight, __ATOMIC_ACQUIRE) != 0u ||
                             __atomic_load_n(&g_w_inflight, __ATOMIC_ACQUIRE) != 0u ||
                             __atomic_load_n(&g_orphan_jstate, __ATOMIC_ACQUIRE) != 0u ||
                             (!armed && (__atomic_load_n(&g_lv_vph_refs, __ATOMIC_ACQUIRE) != 0u ||
                                         __atomic_load_n(&g_lv_sa_busy, __ATOMIC_ACQUIRE) != 0u ||
                                         g_h_lv != 0xffffu || g_h_lv2 != 0xffffu ||
                                         g_h_low1 != 0xffffu || g_h_low2 != 0xffffu ||
                                         g_h_big != 0xffffu))) ? DE24_ST_BUSY : 0u;
            return (long)((armed ? DE24_ST_ARMED : 0u) |
                          (__atomic_load_n(&g_shot_ready, __ATOMIC_ACQUIRE) ? DE24_ST_SHOT1 : 0u) |
                          ((__atomic_load_n(&g_blend_mode, __ATOMIC_ACQUIRE) & 0xFu) << DE24_ST_MODE_SHIFT) |
                          (__atomic_load_n(&g_continuous, __ATOMIC_ACQUIRE) ? DE24_ST_CONT : 0u) |
                          busy);
        }
        case DE24_CMD_START: {
            if (__atomic_exchange_n(&g_in_ws, 1u, __ATOMIC_ACQ_REL) != 0u) return -16;
            long sr = de24_arm_locked();
            DE24_LOG("zvc_de24: ARM rc=%ld mode=%u cont=%u\n", sr, g_blend_mode, g_continuous);
            __atomic_store_n(&g_in_ws, 0u, __ATOMIC_RELEASE);
            return sr;
        }
        case DE24_CMD_CANCEL: {
            if (__atomic_exchange_n(&g_in_ws, 1u, __ATOMIC_ACQ_REL) != 0u) return -16;
            int crc = de24_disarm_locked();
            __atomic_store_n(&g_in_ws, 0u, __ATOMIC_RELEASE);
            return crc;
        }
        case DE24_CMD_SET_MODE:
            if (arg >= DE24_MODE_COUNT) return -22;
            __atomic_store_n(&g_blend_mode, arg, __ATOMIC_RELEASE);
            return 0;
        case DE24_CMD_SET_CONT:
            __atomic_store_n(&g_continuous, arg ? 1u : 0u, __ATOMIC_RELEASE);
            return 0;
        case DE24_CMD_GET_WS_SEQ:
            return (long)(__atomic_load_n(&g_ws_seq, __ATOMIC_ACQUIRE) & 0x7fffffffu);
        case DE24_CMD_GET_RC_DROPS:
            return 0;
        default:
            return -22;
        }
    }
    return -22;
}
