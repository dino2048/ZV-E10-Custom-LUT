/* Lightweight zero-LVGL synchronous OSD HUD overlay for Sony ZV-E10 (FW 2.02 & 2.03).
 *
 * - Hooks libObj.so :: vdf_if_port_send_update (+0x6fb28c, byte-identical 2.02 & 2.03).
 * - Uses native grm::bmp query helpers (byte-identical 2.02 & 2.03):
 *     BMP_GetRowBytes       (+0x69ce05 Thumb)
 *     BMP_GetFormat         (+0x69ce65 Thumb)  1=RGBA4444, 2=RGBA8888
 *     BMP_GetLogicalAddress (+0x69cef5 Thumb)
 * - Draws a compact ~56% translucent dark pill positioned right-of-center with
 *   2x-scaled 5x7 crisp bitmap text directly into the live OSD buffer before flip.
 * - Supports '<...>' amber blinking highlight (for live A/B focus distance picking)
 *   and zero-thread Double Exposure standby pill ("DE 1/2 MEAN" / "DE 2/2 MEAN").
 */
#include "osd_hud.h"
#include "lut_exif.h"
#include "../fl4_kmod/de24_abi.h"

#define OSD_OFF_VDF_SEND_UPDATE  0x006fb28cu
#define OSD_OFF_VDF_RESUME       0x006fb295u /* Thumb */
#define OSD_OFF_BMP_ROWBYTES     0x0069ce05u /* Thumb */
#define OSD_OFF_BMP_FORMAT       0x0069ce65u /* Thumb */
#define OSD_OFF_BMP_LOGICAL_VA   0x0069cef5u /* Thumb */
#define OSD_OFF_VIEW_MGR_PTR     0x0149221cu /* pViewManager in libObj.so .bss (2.03) */
#define OSD_OFF_VIEW_MGR_GOT     0x013dc7b4u /* GOT entry for pViewManager (2.03) */
#define OSD_OFF_VIEW_MGR_PTR_ALT 0x014921d4u /* pViewManager in libObj.so .bss (2.02) */
#define OSD_OFF_VIEW_MGR_GOT_ALT 0x013dc76cu /* GOT entry for pViewManager (2.02) */
#define OSD_OFF_PASSIVE_50       0x00139121u /* Thumb: ViewBase::transformByTriggerTable */
#define OSD_OFF_PASSIVE_5C       0x001390e9u /* Thumb */

#define OSD_VIEW_MENU_EXIST      0x00590bb5u /* Thumb */
#define OSD_VIEW_PB_EXIST        0x00591371u /* Thumb */
#define OSD_VIEW_FN_EXIST        0x0059140du /* Thumb */
#define OSD_VIEW_QNAVI_EXIST     0x00591461u /* Thumb */
#define OSD_VIEW_WB_EXIST        0x00591525u /* Thumb */
#define OSD_VIEW_CAUTION_EXIST   0x00591675u /* Thumb */
#define OSD_VIEW_SHOOTSET_EXIST  0x00591addu /* Thumb */
#define OSD_VIEW_FN_DEDIC_EXIST  0x00592115u /* Thumb */
#define OSD_VIEW_QN_DEDIC_EXIST  0x00592145u /* Thumb */
#define OSD_VIEW_INFO_OFF_DRAG   0x0059218du /* Thumb: getDispModeInfoOffByDrag */
#define OSD_VIEW_DEDICATED_EXIST 0x00592aa1u /* Thumb: getDedicatedOpenedStatus (C1/PASM/ISO/etc.) */
#define OSD_VIEW_USER_GET_LAYOUT 0x0059ce19u /* Thumb: ViewBaseProduct::UserGetLayoutMode(this, grp) */
#define OSD_VIEW_SINGLE_PB_ERR   0x0024de3du /* Thumb: ViewSinglePb::isErrorContent(this) */
#define OSD_VIEW_VTV_SINGLE_PB   0x00ba68a8u /* ViewSinglePb primary vtable (2.02 & 2.03) */

#define OSD_HUD_MAX_CHARS        40u
#define OSD_HUD_Y                32u
#define OSD_HUD_H                24u
#define OSD_HUD_PAD_X            10u
#define OSD_HUD_PAD_Y            5u
#define OSD_HUD_LEFT_X           68u

static uint32_t g_osd_libobj;
static uint32_t g_osd_view;
static volatile uint32_t g_osd_hooked;
static volatile uint32_t g_osd_in_liveview = 1u;
static volatile uint32_t g_osd_active;
static volatile uint32_t g_osd_blink_dim;
static volatile uint32_t g_osd_de24_watch;
static volatile uint32_t g_osd_pb_active;
static volatile uint32_t g_osd_clear_left;
static volatile uint32_t g_osd_lock;
static uint32_t g_osd_last_x;
static uint32_t g_osd_last_y;
static uint32_t g_osd_last_w;
static uint32_t g_osd_prev_drawn;
static uint32_t g_osd_de24_tick;
static uint32_t g_osd_de24_cached_st;
static uint32_t g_osd_de24_seen_shot2;
static uint32_t g_osd_de24_shot2_pseq;
static uint32_t g_osd_de24_hold_ticks;
static uint32_t g_osd_de24_settle;
static char g_osd_text[OSD_HUD_MAX_CHARS + 1u];
static char g_osd_pb_text[OSD_HUD_MAX_CHARS + 1u];

#ifdef ZVC_FLIGHT_DIAG
static volatile uint32_t g_osd_logged;
#endif

static inline long osd_sys3(long n, long a, long b, long c)
{
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    register long r7 __asm__("r7") = n;
    __asm__ volatile("svc #0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
    return r0;
}

#ifdef ZVC_FLIGHT_DIAG
static void osd_diag_log(const char *tag, uint32_t a, uint32_t b, uint32_t c)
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
    for (int s = 28; s >= 0; s -= 4) buf[n++] = H[(c >> s) & 0xf];
    buf[n++] = '\n';
    int fd = (int)osd_sys3(5, (long)"/setting/zvc/fb.log", 0x441, 0600);
    if (fd >= 0) {
        osd_sys3(4, fd, (long)buf, n);
        osd_sys3(6, fd, 0, 0);
    }
}
#else
#define osd_diag_log(tag, a, b, c) ((void)0)
#endif

static uint32_t g_osd_ovl_logged;

static uint32_t osd_overlay_mask(uint32_t vb)
{
    if (!vb) return 0u;
    uint32_t m = 0u;
    if (((int (*)(void))(uintptr_t)(vb + OSD_VIEW_MENU_EXIST))() != 0)     m |= 1u << 0;
    if (((int (*)(void))(uintptr_t)(vb + OSD_VIEW_PB_EXIST))() != 0)       m |= 1u << 1;
    if (((int (*)(void))(uintptr_t)(vb + OSD_VIEW_FN_EXIST))() != 0)       m |= 1u << 2;
    if (((int (*)(void))(uintptr_t)(vb + OSD_VIEW_QNAVI_EXIST))() != 0)    m |= 1u << 3;
    if (((int (*)(void))(uintptr_t)(vb + OSD_VIEW_WB_EXIST))() != 0)       m |= 1u << 4;
    if (((int (*)(void))(uintptr_t)(vb + OSD_VIEW_CAUTION_EXIST))() != 0)  m |= 1u << 5;
    if (((int (*)(void))(uintptr_t)(vb + OSD_VIEW_SHOOTSET_EXIST))() != 0) m |= 1u << 6;
    if (((int (*)(void))(uintptr_t)(vb + OSD_VIEW_FN_DEDIC_EXIST))() != 0)  m |= 1u << 7;
    if (((int (*)(void))(uintptr_t)(vb + OSD_VIEW_QN_DEDIC_EXIST))() != 0)  m |= 1u << 8;
    if (((int (*)(void))(uintptr_t)(vb + OSD_VIEW_DEDICATED_EXIST))() != 0) m |= 1u << 9;
    return m;
}

static int osd_any_overlay_open(uint32_t vb)
{
    uint32_t m = osd_overlay_mask(vb);
#ifdef ZVC_FLIGHT_DIAG
    if ((m & 3u) == 0u && __atomic_load_n(&g_osd_ovl_logged, __ATOMIC_RELAXED) == 0u) {
        __atomic_store_n(&g_osd_ovl_logged, 1u, __ATOMIC_RELAXED);
        osd_diag_log("osd_ovl", m, g_osd_active, g_osd_de24_watch);
    }
#endif
    /* Bit 4 (getWBExistenceStatus +0x591525) is always 1 in LiveView, and
     * Bit 6 (getSettingMenuExistenceForCommonShootingSetting +0x591add) can
     * remain sticky 1 in LiveView after menu/setting transitions (confirmed via
     * live fb.log: osd_ovl=00000050). Keep bits 0,1,2,3,5,7,8,9 (Menu/PB/Fn/
     * QNavi/Caution/DedFn/DedQn/Dedicated) plus in_lv foreground view gating. */
    return (m & 0x3afu) != 0u;
}

static inline int osd_valid_ptr(uint32_t p)
{
    return p >= 0x00010000u && p < 0xc0000000u && (p & 3u) == 0u;
}

static inline uint32_t osd_rd32(uint32_t p, uint32_t off)
{
    return *(const volatile uint32_t *)(uintptr_t)(p + off);
}

/* Exact Sony 3-state Playback DISP query on foreground ViewSinglePb:
 *   -1 = not in active foreground ViewSinglePb (e.g. LiveView, Menu, ZoomPb, Index, Caution)
 *    0 = WITH_INFO (Standard Info screen: LayoutSTILLPB_MASTER_WITH_INFO)
 *    1 = WITHOUT_INFO (Full-screen clean photo: LayoutSTILLPB_MASTER_WITHOUT_INFO)
 *    2 = HISTOGRAM (Detailed Histogram screen: LayoutSTILLPB_MASTER_HISTOGRAM)
 *    3 = Error / unplayable / info dragged off */
int zvc_osd_hud_pb_layout_mode(void)
{
    uint32_t lo = g_osd_libobj;
    uint32_t vb = g_osd_view;
    if (!lo || !vb) return -1;
    if (((int (*)(void))(uintptr_t)(vb + OSD_VIEW_PB_EXIST))() == 0 ||
        ((int (*)(void))(uintptr_t)(vb + OSD_VIEW_MENU_EXIST))() != 0 ||
        ((int (*)(void))(uintptr_t)(vb + OSD_VIEW_CAUTION_EXIST))() != 0) {
        return -1;
    }

    static const uint32_t ptr_offs[2] = { OSD_OFF_VIEW_MGR_PTR, OSD_OFF_VIEW_MGR_PTR_ALT };
    static const uint32_t got_offs[2] = { OSD_OFF_VIEW_MGR_GOT, OSD_OFF_VIEW_MGR_GOT_ALT };
    uint32_t vm = 0u;
    for (int i = 0; i < 2; i++) {
        uint32_t slot = osd_rd32(lo + got_offs[i], 0u);
        if (slot == lo + ptr_offs[i]) {
            vm = osd_rd32(slot, 0u);
            break;
        }
    }
    if (!osd_valid_ptr(vm)) return -1;

    uint32_t count = osd_rd32(vm, 0u);
    uint32_t entries = osd_rd32(vm, 0x20u);
    if (count == 0u || count > 128u || !osd_valid_ptr(entries)) return -1;

    uint32_t spb = 0u;
    while (count) {
        uint32_t top = osd_rd32(entries + (--count) * 16u, 4u);
        if (!top) continue;
        if (!osd_valid_ptr(top)) return -1;
        uint32_t vt = osd_rd32(top, 0u);
        if (!osd_valid_ptr(vt)) return -1;
        if (vt == vb + OSD_VIEW_VTV_SINGLE_PB) {
            if (!osd_rd32(top, 4u)) return -1;
            spb = top;
            break;
        }
        int passive = !osd_rd32(top, 0x20u) &&
                      osd_rd32(vt, 0x50u) == lo + OSD_OFF_PASSIVE_50 &&
                      osd_rd32(vt, 0x5cu) == lo + OSD_OFF_PASSIVE_5C;
        if (!osd_rd32(top, 4u) || passive) continue;
        return -1; /* ViewZoomPb, Index, Menu, Caution, or child view owns foreground */
    }
    if (!spb) return -1;

    if (((int (*)(void))(uintptr_t)(vb + OSD_VIEW_INFO_OFF_DRAG))() != 0) return 3;
    if (((int (*)(uint32_t))(uintptr_t)(vb + OSD_VIEW_SINGLE_PB_ERR))(spb) != 0) return 3;
    int mode = ((int (*)(uint32_t, int))(uintptr_t)(vb + OSD_VIEW_USER_GET_LAYOUT))(spb, 2);
    return (mode >= 0 && mode <= 2) ? mode : 3;
}

static const uint8_t *osd_glyph_5x7(char ch)
{
    static const uint8_t g_lower_m[7] = {0x00,0x00,0x1a,0x15,0x15,0x15,0x15}; /* m */
    static const uint8_t g_inf[7]     = {0x00,0x0a,0x15,0x15,0x0a,0x00,0x00}; /* ∞ (encoded as '^') */
    if (ch == 'm') return g_lower_m;
    if (ch == '^') return g_inf;
    if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
    static const uint8_t g_digits[10][7] = {
        {0x0e,0x11,0x13,0x15,0x19,0x11,0x0e}, /* 0 */
        {0x04,0x0c,0x04,0x04,0x04,0x04,0x0e}, /* 1 */
        {0x0e,0x11,0x01,0x02,0x04,0x08,0x1f}, /* 2 */
        {0x1e,0x01,0x01,0x0e,0x01,0x01,0x1e}, /* 3 */
        {0x02,0x06,0x0a,0x12,0x1f,0x02,0x02}, /* 4 */
        {0x1f,0x10,0x1e,0x01,0x01,0x11,0x0e}, /* 5 */
        {0x06,0x08,0x10,0x1e,0x11,0x11,0x0e}, /* 6 */
        {0x1f,0x01,0x02,0x04,0x08,0x08,0x08}, /* 7 */
        {0x0e,0x11,0x11,0x0e,0x11,0x11,0x0e}, /* 8 */
        {0x0e,0x11,0x11,0x0f,0x01,0x02,0x0c}, /* 9 */
    };
    static const uint8_t g_alpha[26][7] = {
        {0x0e,0x11,0x11,0x1f,0x11,0x11,0x11}, /* A */
        {0x1e,0x11,0x11,0x1e,0x11,0x11,0x1e}, /* B */
        {0x0e,0x11,0x10,0x10,0x10,0x11,0x0e}, /* C */
        {0x1c,0x12,0x11,0x11,0x11,0x12,0x1c}, /* D */
        {0x1f,0x10,0x10,0x1e,0x10,0x10,0x1f}, /* E */
        {0x1f,0x10,0x10,0x1e,0x10,0x10,0x10}, /* F */
        {0x0e,0x11,0x10,0x17,0x11,0x11,0x0f}, /* G */
        {0x11,0x11,0x11,0x1f,0x11,0x11,0x11}, /* H */
        {0x0e,0x04,0x04,0x04,0x04,0x04,0x0e}, /* I */
        {0x07,0x02,0x02,0x02,0x12,0x12,0x0c}, /* J */
        {0x11,0x12,0x14,0x18,0x14,0x12,0x11}, /* K */
        {0x10,0x10,0x10,0x10,0x10,0x10,0x1f}, /* L */
        {0x11,0x1b,0x15,0x15,0x11,0x11,0x11}, /* M */
        {0x11,0x19,0x15,0x13,0x11,0x11,0x11}, /* N */
        {0x0e,0x11,0x11,0x11,0x11,0x11,0x0e}, /* O */
        {0x1e,0x11,0x11,0x1e,0x10,0x10,0x10}, /* P */
        {0x0e,0x11,0x11,0x11,0x15,0x12,0x0d}, /* Q */
        {0x1e,0x11,0x11,0x1e,0x14,0x12,0x11}, /* R */
        {0x0f,0x10,0x10,0x0e,0x01,0x01,0x1e}, /* S */
        {0x1f,0x04,0x04,0x04,0x04,0x04,0x04}, /* T */
        {0x11,0x11,0x11,0x11,0x11,0x11,0x0e}, /* U */
        {0x11,0x11,0x11,0x11,0x11,0x0a,0x04}, /* V */
        {0x11,0x11,0x11,0x15,0x15,0x1b,0x11}, /* W */
        {0x11,0x11,0x0a,0x04,0x0a,0x11,0x11}, /* X */
        {0x11,0x11,0x0a,0x04,0x04,0x04,0x04}, /* Y */
        {0x1f,0x01,0x02,0x04,0x08,0x10,0x1f}, /* Z */
    };
    static const uint8_t g_slash[7] = {0x01,0x02,0x02,0x04,0x08,0x08,0x10};
    static const uint8_t g_dash[7]  = {0x00,0x00,0x00,0x1f,0x00,0x00,0x00};
    static const uint8_t g_gt[7]    = {0x10,0x08,0x04,0x02,0x04,0x08,0x10};
    static const uint8_t g_colon[7] = {0x00,0x04,0x04,0x00,0x04,0x04,0x00};
    static const uint8_t g_dot[7]   = {0x00,0x00,0x00,0x00,0x00,0x0c,0x0c};
    static const uint8_t g_pipe[7]  = {0x04,0x04,0x04,0x04,0x04,0x04,0x04};
    static const uint8_t g_plus[7]  = {0x00,0x04,0x04,0x1f,0x04,0x04,0x00};
    static const uint8_t g_tilde[7] = {0x00,0x00,0x00,0x0d,0x16,0x00,0x00};
    static const uint8_t g_lbr[7]   = {0x0e,0x08,0x08,0x08,0x08,0x08,0x0e};
    static const uint8_t g_rbr[7]   = {0x0e,0x02,0x02,0x02,0x02,0x02,0x0e};
    static const uint8_t g_eq[7]    = {0x00,0x00,0x1f,0x00,0x1f,0x00,0x00};
    static const uint8_t g_space[7] = {0x00,0x00,0x00,0x00,0x00,0x00,0x00};

    if (ch >= '0' && ch <= '9') return g_digits[ch - '0'];
    if (ch >= 'A' && ch <= 'Z') return g_alpha[ch - 'A'];
    switch (ch) {
    case '/': return g_slash;
    case '-': return g_dash;
    case '>': return g_gt;
    case ':': return g_colon;
    case '.': return g_dot;
    case '|': return g_pipe;
    case '+': return g_plus;
    case '~': return g_tilde;
    case '[': return g_lbr;
    case ']': return g_rbr;
    case '=': return g_eq;
    default:  return g_space;
    }
}

static void osd_fill_rect(uint8_t *va, uint32_t stride, int fmt,
                          uint32_t x0, uint32_t y0, uint32_t w, uint32_t h,
                          uint16_t px4444, uint32_t px8888)
{
    for (uint32_t y = y0; y < y0 + h; y++) {
        if (fmt == 1) {
            volatile uint16_t *row = (volatile uint16_t *)(va + y * stride);
            for (uint32_t x = x0; x < x0 + w; x++) row[x] = px4444;
        } else {
            volatile uint32_t *row = (volatile uint32_t *)(va + y * stride);
            for (uint32_t x = x0; x < x0 + w; x++) row[x] = px8888;
        }
    }
}

static void osd_draw_char_2x(uint8_t *va, uint32_t stride, int fmt,
                             uint32_t x0, uint32_t y0, char ch,
                             uint16_t px4444, uint32_t px8888)
{
    const uint8_t *g = osd_glyph_5x7(ch);
    for (uint32_t ry = 0; ry < 7u; ry++) {
        uint8_t bits = g[ry];
        if (!bits) continue;
        uint32_t py = y0 + ry * 2u;
        for (uint32_t rx = 0; rx < 5u; rx++) {
            if (!(bits & (0x10u >> rx))) continue;
            uint32_t px = x0 + rx * 2u;
            if (fmt == 1) {
                volatile uint16_t *r0 = (volatile uint16_t *)(va + py * stride);
                volatile uint16_t *r1 = (volatile uint16_t *)(va + (py + 1u) * stride);
                r0[px] = px4444; r0[px + 1u] = px4444;
                r1[px] = px4444; r1[px + 1u] = px4444;
            } else {
                volatile uint32_t *r0 = (volatile uint32_t *)(va + py * stride);
                volatile uint32_t *r1 = (volatile uint32_t *)(va + (py + 1u) * stride);
                r0[px] = px8888; r0[px + 1u] = px8888;
                r1[px] = px8888; r1[px + 1u] = px8888;
            }
        }
    }
}

static void osd_put_px(uint8_t *va, uint32_t stride, int fmt,
                       uint32_t x, uint32_t y, uint16_t px4444, uint32_t px8888)
{
    if (fmt == 1) ((volatile uint16_t *)(va + y * stride))[x] = px4444;
    else          ((volatile uint32_t *)(va + y * stride))[x] = px8888;
}

/* Large, crisp 16x10 native-pixel Infinity (∞) symbol (2px stroke) */
static void osd_draw_inf_big(uint8_t *va, uint32_t stride, int fmt,
                             uint32_t x0, uint32_t y0,
                             uint16_t px4444, uint32_t px8888)
{
    static const uint16_t k_inf[10] = {
        0x3c3cu, /* ..####....####.. */
        0x7e7eu, /* .######..######. */
        0xe7e7u, /* ###..######..### */
        0xc3c3u, /* ##....####....## */
        0xc183u, /* ##.....##.....## */
        0xc183u, /* ##.....##.....## */
        0xc3c3u, /* ##....####....## */
        0xe7e7u, /* ###..######..### */
        0x7e7eu, /* .######..######. */
        0x3c3cu, /* ..####....####.. */
    };
    for (uint32_t ry = 0; ry < 10u; ry++) {
        uint16_t row = k_inf[ry];
        for (uint32_t rx = 0; rx < 16u; rx++) {
            if (row & (0x8000u >> rx)) {
                osd_put_px(va, stride, fmt, x0 + rx, y0 + ry, px4444, px8888);
            }
        }
    }
}

/* Sony Gen-4 style 3-layer Focus Bracketing icon (16x14, native Sony white/gray) */
static void osd_draw_fb_icon(uint8_t *va, uint32_t stride, int fmt, uint32_t x0, uint32_t y0)
{
    uint16_t fr4 = 0xFFFFu, md4 = 0xCCCFu, bk4 = 0x888Fu;
    uint32_t fr8 = 0xFFFFFFFFu, md8 = 0xFFCCCCCCu, bk8 = 0xFF888888u;
    /* Back layer (+6,+0) */
    osd_fill_rect(va, stride, fmt, x0 + 6u, y0 + 0u, 9u, 1u, bk4, bk8);
    osd_fill_rect(va, stride, fmt, x0 + 14u, y0 + 0u, 1u, 8u, bk4, bk8);
    /* Middle layer (+3,+3) */
    osd_fill_rect(va, stride, fmt, x0 + 3u, y0 + 3u, 9u, 1u, md4, md8);
    osd_fill_rect(va, stride, fmt, x0 + 11u, y0 + 3u, 1u, 8u, md4, md8);
    osd_fill_rect(va, stride, fmt, x0 + 3u, y0 + 3u, 1u, 2u, md4, md8);
    /* Front bold layer (+0,+6) */
    osd_fill_rect(va, stride, fmt, x0 + 0u, y0 + 6u, 9u, 2u, fr4, fr8);
    osd_fill_rect(va, stride, fmt, x0 + 0u, y0 + 12u, 9u, 2u, fr4, fr8);
    osd_fill_rect(va, stride, fmt, x0 + 0u, y0 + 6u, 2u, 8u, fr4, fr8);
    osd_fill_rect(va, stride, fmt, x0 + 7u, y0 + 6u, 2u, 8u, fr4, fr8);
}

/* Sony official Multiple Exposure shot 1/2 icon (18x14, solid/hollow swap) */
static void osd_draw_de_shot_icon(uint8_t *va, uint32_t stride, int fmt,
                                  uint32_t x0, uint32_t y0, int is_shot2)
{
    uint16_t wh4 = 0xEEEFu, bk4 = 0x111Fu;
    uint32_t wh8 = 0xFFF0F0F0u, bk8 = 0xFF101010u;
    if (!is_shot2) {
        osd_fill_rect(va, stride, fmt, x0 + 5u, y0 + 4u, 12u, 9u, wh4, wh8);
        osd_fill_rect(va, stride, fmt, x0 + 7u, y0 + 6u, 8u, 5u, bk4, bk8);
        osd_fill_rect(va, stride, fmt, x0 + 0u, y0 + 0u, 13u, 10u, bk4, bk8);
        osd_fill_rect(va, stride, fmt, x0 + 1u, y0 + 1u, 11u, 8u, wh4, wh8);
    } else {
        osd_fill_rect(va, stride, fmt, x0 + 0u, y0 + 0u, 12u, 9u, wh4, wh8);
        osd_fill_rect(va, stride, fmt, x0 + 2u, y0 + 2u, 8u, 5u, bk4, bk8);
        osd_fill_rect(va, stride, fmt, x0 + 4u, y0 + 4u, 13u, 10u, bk4, bk8);
        osd_fill_rect(va, stride, fmt, x0 + 5u, y0 + 5u, 11u, 8u, wh4, wh8);
    }
}

/* Sony official 2-circle Venn blend mode icon (20x14, integer circle test) */
static void osd_draw_de_venn_icon(uint8_t *va, uint32_t stride, int fmt,
                                  uint32_t x0, uint32_t y0, uint32_t mode)
{
    uint16_t l4 = 0x229Fu, r4 = (mode == 6u) ? 0xEBEFu : 0xE8DFu, b4 = 0x111Fu, m4;
    uint32_t l8 = 0xFF9B2A2Au, r8 = (mode == 6u) ? 0xFFEBB9E8u : 0xFFDA82E0u, b8 = 0xFF101010u, m8;
    switch (mode) {
    case 0u: m4 = 0xA4CFu; m8 = 0xFFC648A8u; break; /* Add */
    case 1u: m4 = 0x75BFu; m8 = 0xFFB9567Du; break; /* Mean */
    case 2u: m4 = r4;      m8 = r8;          break; /* Lighten */
    case 3u: m4 = l4;      m8 = l8;          break; /* Darken */
    case 4u: m4 = 0xECFFu; m8 = 0xFFF0C6EEu; break; /* Screen */
    case 5u: m4 = 0x116Fu; m8 = 0xFF5F1212u; break; /* Multiply */
    default: m4 = 0x86CFu; m8 = 0xFFC86C84u; break; /* Weighted */
    }
    /* Scaled by 2 to avoid float: centers (13,13) and (25,13), r^2 <= 120, border <= 168 */
    for (int dy = 0; dy < 14; dy++) {
        int vy = dy * 2 - 13;
        int vy2 = vy * vy;
        for (int dx = 0; dx < 20; dx++) {
            int vx1 = dx * 2 - 13;
            int vx2 = dx * 2 - 25;
            int d1 = vx1 * vx1 + vy2;
            int d2 = vx2 * vx2 + vy2;
            int in1 = (d1 <= 120), in2 = (d2 <= 120);
            int bd = (!in1 && d1 <= 168) || (!in2 && d2 <= 168);
            if (in1 && in2)      osd_put_px(va, stride, fmt, x0 + (uint32_t)dx, y0 + (uint32_t)dy, m4, m8);
            else if (in1)        osd_put_px(va, stride, fmt, x0 + (uint32_t)dx, y0 + (uint32_t)dy, l4, l8);
            else if (in2)        osd_put_px(va, stride, fmt, x0 + (uint32_t)dx, y0 + (uint32_t)dy, r4, r8);
            else if (bd)         osd_put_px(va, stride, fmt, x0 + (uint32_t)dx, y0 + (uint32_t)dy, b4, b8);
        }
    }
}

static void osd_format_de24(uint32_t st, char out[OSD_HUD_MAX_CHARS + 1u])
{
    uint32_t m = (st & DE24_ST_MODE_MASK) >> DE24_ST_MODE_SHIFT;
    if (m > 6u) m = 1u;
    /* Compact internal encoding: "DE" + ('1'|'2') + ('0'..'6') */
    out[0] = 'D';
    out[1] = 'E';
    out[2] = (st & DE24_ST_SHOT1) ? '2' : '1';
    out[3] = (char)('0' + m);
    out[4] = '\0';
}

static void osd_draw_to_va(uint8_t *va, uint32_t stride, int fmt,
                           uint32_t dst_w, uint32_t dst_h,
                           int want_draw, const char *txt, int blink_dim)
{
    if (!want_draw) {
        if (g_osd_last_w > 0u && g_osd_last_x + g_osd_last_w <= dst_w &&
            g_osd_last_y + OSD_HUD_H <= dst_h) {
            osd_fill_rect(va, stride, fmt, g_osd_last_x, g_osd_last_y,
                          g_osd_last_w, OSD_HUD_H, 0x0000u, 0x00000000u);
            __asm__ volatile("dsb" ::: "memory");
        }
        return;
    }

    int is_de    = (txt[0] == 'D' && txt[1] == 'E' && (txt[2] == '1' || txt[2] == '2'));
    int is_fb    = (txt[0] == 'F' && txt[1] == 'B' && txt[2] == ' ');
    int is_pause = is_fb && (txt[3] == 'P' && txt[4] == 'A' && txt[5] == 'U' && txt[6] == 'S' && txt[7] == 'E');
    int is_badge = (txt[0] == 'B' && txt[1] == 'A' && txt[2] == 'D' && txt[3] == 'G' && txt[4] == 'E' && txt[5] == ' ');
    int is_lut   = is_badge || (txt[0] == 'L' && txt[1] == 'U' && txt[2] == 'T' && txt[3] == ' ');
    uint32_t content_w = 0u;
    if (is_de) {
        /* 18px shot icon + 4px gap + 34px ("1/2") + 6px gap + 20px Venn icon = 82px */
        content_w = 82u;
    } else {
        uint32_t start_i = is_badge ? 6u : (is_fb ? 3u : 0u);
        if (is_fb) content_w = 22u;
        for (uint32_t i = start_i; txt[i] && i < OSD_HUD_MAX_CHARS; i++) {
            char ch = txt[i];
            if (ch == '<' || ch == '>' || ch == '{' || ch == '}' || ch == '(' || ch == ')') continue;
            content_w += (ch == '^') ? 18u : 12u;
        }
        if (content_w > 2u) content_w -= 2u;
    }
    if (content_w == 0u) return;

    uint32_t pad_x = is_badge ? 8u : OSD_HUD_PAD_X;
    uint32_t bar_w = is_badge ? 64u : (content_w + pad_x * 2u);
    if (is_badge && bar_w < content_w + 12u) bar_w = content_w + 12u;
    uint32_t x0, y0;
    if (is_lut) {
        /* Playback Histogram screen: center directly under the 4 histograms
         * (Sony GraphView X=495, W=132 -> center X=561 on 640x480; 64px badge -> X=529, right margin=47px). */
        uint32_t max_w = (dst_w > 296u) ? (dst_w - 296u) : (dst_w - 32u);
        if (bar_w > max_w) bar_w = max_w;
        if (is_badge && dst_w == 640u) {
            x0 = 561u - bar_w / 2u;
        } else {
            uint32_t rmargin = is_badge ? ((dst_w * 47u + 320u) / 640u) : 16u;
            x0 = (dst_w > bar_w + rmargin) ? (dst_w - bar_w - rmargin) : ((dst_w - bar_w) / 2u);
        }
        y0 = (dst_h > OSD_HUD_H + 14u) ? (dst_h - OSD_HUD_H - 14u) : OSD_HUD_Y;
    } else {
        /* Shooting screen: upper-left open pocket (x=88, y=42..66 on 640x480),
         * clearing the left icon column (x<76) and top status row (y<36). */
        uint32_t max_w = (dst_w > OSD_HUD_LEFT_X + 16u) ? (dst_w - OSD_HUD_LEFT_X - 16u) : (dst_w - 32u);
        if (bar_w > max_w) bar_w = max_w;
        x0 = (dst_w > bar_w + OSD_HUD_LEFT_X) ? OSD_HUD_LEFT_X : ((dst_w - bar_w) / 2u);
        y0 = OSD_HUD_Y;
    }
    if (y0 + OSD_HUD_H > dst_h) return;

    if (g_osd_last_w > 0u &&
        (g_osd_last_x != x0 || g_osd_last_y != y0 || g_osd_last_w != bar_w) &&
        g_osd_last_x + g_osd_last_w <= dst_w &&
        g_osd_last_y + OSD_HUD_H <= dst_h) {
        osd_fill_rect(va, stride, fmt, g_osd_last_x, g_osd_last_y,
                      g_osd_last_w, OSD_HUD_H, 0x0000u, 0x00000000u);
    }
    g_osd_last_x = x0;
    g_osd_last_y = y0;
    g_osd_last_w = bar_w;

    /* Unified dark translucent pill + crisp border (black bg + white text for Playback badge too) */
    uint16_t bg4 = is_pause ? 0x0005u : 0x0009u;
    uint32_t bg8 = is_pause ? 0x50080808u : 0x90080808u;
    uint16_t bd4 = is_pause ? 0x5556u : 0x666Au;
    uint32_t bd8 = is_pause ? 0x68555555u : 0xA8666666u;
    osd_fill_rect(va, stride, fmt, x0, y0, bar_w, OSD_HUD_H, bg4, bg8);
    osd_fill_rect(va, stride, fmt, x0, y0, bar_w, 1u, bd4, bd8);
    osd_fill_rect(va, stride, fmt, x0, y0 + OSD_HUD_H - 1u, bar_w, 1u, bd4, bd8);
    osd_fill_rect(va, stride, fmt, x0, y0, 1u, OSD_HUD_H, bd4, bd8);
    osd_fill_rect(va, stride, fmt, x0 + bar_w - 1u, y0, 1u, OSD_HUD_H, bd4, bd8);

    uint32_t cx = is_badge ? (x0 + (bar_w - content_w) / 2u) : (x0 + pad_x);
    uint32_t cy = y0 + OSD_HUD_PAD_Y;

    if (is_de) {
        osd_draw_de_shot_icon(va, stride, fmt, cx, cy, txt[2] == '2');
        cx += 22u;
        osd_draw_char_2x(va, stride, fmt, cx, cy, txt[2], 0xFFFFu, 0xFFFFFFFFu); cx += 12u;
        osd_draw_char_2x(va, stride, fmt, cx, cy, '/',    0xFFFFu, 0xFFFFFFFFu); cx += 12u;
        osd_draw_char_2x(va, stride, fmt, cx, cy, '2',    0xFFFFu, 0xFFFFFFFFu); cx += 16u;
        osd_draw_de_venn_icon(va, stride, fmt, cx, cy, (uint32_t)(txt[3] - '0'));
        __asm__ volatile("dsb" ::: "memory");
        return;
    }

    uint32_t start_i = is_badge ? 6u : 0u;
    if (is_fb) {
        osd_draw_fb_icon(va, stride, fmt, cx, cy);
        cx += 22u;
        start_i = 3u;
    }

    /* Inline color tags (not drawn):
     *   <...> = Sony amber active highlight
     *   {...} = muted light gray (unset placeholder like B:--)
     *   (...) = Sony AF-lock green (READY) */
    int color_mode = 0; /* 0=white, 1=amber, 2=gray, 3=green */
    for (uint32_t i = start_i; txt[i] && i < OSD_HUD_MAX_CHARS && cx + 10u <= x0 + bar_w - 4u; i++) {
        char ch = txt[i];
        if (ch == '<') { color_mode = 1; continue; }
        if (ch == '{') { color_mode = 2; continue; }
        if (ch == '(') { color_mode = 3; continue; }
        if (ch == '>' || ch == '}' || ch == ')') { color_mode = 0; continue; }
        uint16_t c4 = is_pause ? 0x999Au : 0xFFFFu;
        uint32_t c8 = is_pause ? 0xA0999999u : 0xFFFFFFFFu;
        if (color_mode == 1) {
            c4 = blink_dim ? 0x6419u : 0xFC2Fu;
            c8 = blink_dim ? 0x90204870u : 0xFF28C4FFu;
        } else if (color_mode == 2) {
            c4 = 0x999Fu;
            c8 = 0xFF999999u;
        } else if (color_mode == 3) {
            c4 = 0x3E5Fu; /* Sony AF-confirmed green (RGBA4444: R=3, G=E, B=5, A=F) */
            c8 = 0xFF55E838u;
        } else if (!is_badge && is_lut && i < 3u) {
            c4 = 0xFB2Fu;
            c8 = 0xFF28B8FFu;
        }
        if (ch == '^') {
            if (cx + 16u <= x0 + bar_w - 2u) {
                osd_draw_inf_big(va, stride, fmt, cx, cy + 2u, c4, c8);
            }
            cx += 18u;
        } else {
            osd_draw_char_2x(va, stride, fmt, cx, cy, ch, c4, c8);
            cx += 12u;
        }
    }
    __asm__ volatile("dsb" ::: "memory");
}

static void osd_paint_surface(const uint8_t *rec, int want_draw, const char *txt, int blink_dim)
{
    uint32_t lo = g_osd_libobj;
    void *bmp = *(void *const *)(rec + 0x1cu);
    if (!bmp || !lo) return;

    uint16_t dst_h = *(const uint16_t *)(rec + 0x04u);
    uint16_t dst_w = *(const uint16_t *)(rec + 0x06u);
    if (dst_w < 320u || dst_h < 240u || dst_w > 1280u || dst_h > 960u) return;

    int fmt = 0;
    int16_t row_bytes = 0;
    void *va_ptr = (void *)0;
    ((int (*)(void *, int *))(uintptr_t)(lo + OSD_OFF_BMP_FORMAT))(bmp, &fmt);
    ((int (*)(void *, int16_t *))(uintptr_t)(lo + OSD_OFF_BMP_ROWBYTES))(bmp, &row_bytes);
    ((int (*)(void *, void **))(uintptr_t)(lo + OSD_OFF_BMP_LOGICAL_VA))(bmp, &va_ptr);

#ifdef ZVC_FLIGHT_DIAG
    if (__atomic_load_n(&g_osd_logged, __ATOMIC_RELAXED) == 0u) {
        __atomic_store_n(&g_osd_logged, 1u, __ATOMIC_RELAXED);
        osd_diag_log("osd_surf", ((uint32_t)dst_w << 16) | dst_h,
                     ((uint32_t)(uint16_t)row_bytes << 16) | (uint32_t)(fmt & 0xffff),
                     (uint32_t)(uintptr_t)va_ptr);
    }
#endif

    if ((fmt != 1 && fmt != 2) || !va_ptr || row_bytes <= 0) return;
    uint32_t stride = (uint32_t)(uint16_t)row_bytes;
    uint32_t bpp = (fmt == 1) ? 2u : 4u;
    if (stride < dst_w * bpp) return;

    /* NEVER cache va_ptr across frames: Sony can unmap/reallocate OSD surfaces on
     * mode/playback/menu transitions! Only touch the live va_ptr passed right here. */
    osd_draw_to_va((uint8_t *)va_ptr, stride, fmt, dst_w, dst_h, want_draw, txt, blink_dim);
}

__attribute__((used))
static uint32_t zvc_osd_on_vdf_update(const uint8_t *recs, int count)
{
    uint32_t ret = g_osd_libobj + OSD_OFF_VDF_RESUME;
    uint32_t act = __atomic_load_n(&g_osd_active, __ATOMIC_ACQUIRE);
    uint32_t dew = __atomic_load_n(&g_osd_de24_watch, __ATOMIC_ACQUIRE);
    uint32_t pba = __atomic_load_n(&g_osd_pb_active, __ATOMIC_ACQUIRE);
    uint32_t clr = __atomic_load_n(&g_osd_clear_left, __ATOMIC_ACQUIRE);
    if ((!act && !dew && !pba && !clr) || !recs || count <= 0) return ret;

    if (__sync_lock_test_and_set(&g_osd_lock, 1u) == 0u) {
        char local_txt[OSD_HUD_MAX_CHARS + 1u];
        int want_draw = 0;
        int is_pb_mode = 0;
        int blink_dim = (int)__atomic_load_n(&g_osd_blink_dim, __ATOMIC_RELAXED);

        if (act) {
            for (uint32_t i = 0; i <= OSD_HUD_MAX_CHARS; i++) local_txt[i] = g_osd_text[i];
            want_draw = 1;
        } else if (dew) {
            if (g_osd_de24_settle > 0u) {
                if (!osd_any_overlay_open(g_osd_view)) {
                    g_osd_de24_settle--;
                }
            } else {
                if (g_osd_de24_cached_st == 0u || (g_osd_de24_tick++ & 7u) == 0u) {
                    long rc = osd_sys3(4, ZVC_FD_DE24_CTRL, 0, DE24_CMD_GET_STATE);
                    g_osd_de24_cached_st = rc < 0 ? 0u : (uint32_t)rc;
                }
                if (g_osd_de24_cached_st & DE24_ST_ARMED) {
                    uint32_t disp_st = g_osd_de24_cached_st;
                    if (disp_st & DE24_ST_SHOT1) {
                        g_osd_de24_seen_shot2 = 1u;
                        g_osd_de24_shot2_pseq = zvc_lut_exif_photo_seq();
                        g_osd_de24_hold_ticks = 0u;
                    } else if (g_osd_de24_seen_shot2) {
                        if (!(disp_st & DE24_ST_CONT)) {
                            /* Single-shot mode: hold 2/2 during Shot-2 synthesis until DE disarms */
                            disp_st |= DE24_ST_SHOT1;
                        } else {
                            /* Continuous mode: hold 2/2 until composite photo is written to SD */
                            uint32_t cur_pseq = zvc_lut_exif_photo_seq();
                            if (cur_pseq == g_osd_de24_shot2_pseq && g_osd_de24_hold_ticks < 45u) {
                                g_osd_de24_hold_ticks++;
                                disp_st |= DE24_ST_SHOT1;
                            } else {
                                g_osd_de24_seen_shot2 = 0u;
                                g_osd_de24_hold_ticks = 0u;
                            }
                        }
                    }
                    osd_format_de24(disp_st, local_txt);
                    want_draw = 1;
                    blink_dim = 0;
                } else {
                    g_osd_de24_seen_shot2 = 0u;
                    g_osd_de24_hold_ticks = 0u;
                    __atomic_store_n(&g_osd_de24_watch, 0u, __ATOMIC_RELEASE);
                    __atomic_store_n(&g_osd_clear_left, 6u, __ATOMIC_RELEASE);
                    clr = 6u;
                }
            }
        } else if (pba) {
            for (uint32_t i = 0; i <= OSD_HUD_MAX_CHARS; i++) local_txt[i] = g_osd_pb_text[i];
            want_draw = 1;
            is_pb_mode = 1;
            blink_dim = 0;
        }

        int blocked_by_overlay = 0;
        int in_lv = __atomic_load_n(&g_osd_in_liveview, __ATOMIC_ACQUIRE) != 0u;
        if (want_draw) {
            if (is_pb_mode) {
                int pb_mode = zvc_osd_hud_pb_layout_mode();
                if (pb_mode < 0) {
                    /* Left ViewSinglePb (e.g. Menu, ZoomPb, Index, Caution, or LiveView):
                     * do NOT touch the incoming view's OSD buffer! */
                    want_draw = 0;
                    blocked_by_overlay = 1;
                } else if (pb_mode != 2) {
                    /* Still inside ViewSinglePb, switched to Mode 0 (With Info) or Mode 1 (Fullscreen):
                     * allow osd_draw_to_va(!want_draw) to erase our 64x24 bottom-right pill cleanly! */
                    want_draw = 0;
                }
            } else if (!in_lv || osd_any_overlay_open(g_osd_view)) {
                want_draw = 0;
                blocked_by_overlay = 1;
            }
        } else if (!in_lv || (g_osd_view && osd_any_overlay_open(g_osd_view))) {
            /* In Playback ViewSinglePb (non-Histogram), allow pending clear frames to erase our pill */
            if (!(clr > 0u && zvc_osd_hud_pb_layout_mode() >= 0)) {
                /* Rule 1: NEVER write 0x0000 over Menu/Fn/CreativeStyle/Mode/ZoomPb overlays! */
                blocked_by_overlay = 1;
            }
        }

        if (!blocked_by_overlay) {
            int n = count > 2 ? 2 : count;
            for (int i = 0; i < n; i++) {
                osd_paint_surface(recs + (uint32_t)i * 0x20u, want_draw, local_txt, blink_dim);
            }
        } else {
            g_osd_last_w = 0u;
        }
        if (want_draw) {
            g_osd_prev_drawn = 1u;
        } else if (g_osd_prev_drawn) {
            g_osd_prev_drawn = 0u;
        }
        if (!act && !dew && !pba && clr > 0u) {
            __atomic_store_n(&g_osd_clear_left, clr - 1u, __ATOMIC_RELEASE);
        }
        __sync_lock_release(&g_osd_lock);
    }
    return ret;
}

__attribute__((naked, target("thumb")))
static void zvc_osd_vdf_trampoline(void)
{
    __asm__ volatile(
        "push {r0, r1, r2, r3, lr}\n"
        "bl   zvc_osd_on_vdf_update\n"
        "mov  r12, r0\n"
        "pop  {r0, r1, r2, r3, lr}\n"
        "push {r4, r5, r7, lr}\n"
        "mov  r4, r1\n"
        "sub  sp, #24\n"
        "movw r1, #0x003b\n"
        "movt r1, #0x0080\n"
        "bx   r12\n"
    );
}

int zvc_osd_hud_install(uint32_t libobj_base, uint32_t view_base)
{
    if (!libobj_base || !view_base) return -1;
    g_osd_libobj = libobj_base;
    g_osd_view   = view_base;
    if (__atomic_load_n(&g_osd_hooked, __ATOMIC_ACQUIRE)) return 0;

    uint32_t target = libobj_base + OSD_OFF_VDF_SEND_UPDATE;
    const uint32_t *orig = (const uint32_t *)(uintptr_t)target;
    if (orig[0] != 0x460cb5b0u || orig[1] != 0x491cb086u) {
        osd_diag_log("osd_bad_sig", orig[0], orig[1], target);
        return -2;
    }

    uint32_t page = target & ~0xfffu;
    if (osd_sys3(125, (long)page, 4096, 7 /* RWX */) != 0) return -3;

    volatile uint32_t *patch = (volatile uint32_t *)(uintptr_t)target;
    patch[0] = 0xf000f8dfu; /* ldr.w pc, [pc, #0] */
    patch[1] = ((uint32_t)(uintptr_t)&zvc_osd_vdf_trampoline) | 1u;
    __asm__ volatile("dsb" ::: "memory");
    osd_sys3(0xf0002, (long)target, (long)(target + 8u), 0);
    osd_sys3(125, (long)page, 4096, 5 /* RX */);

    __atomic_store_n(&g_osd_hooked, 1u, __ATOMIC_RELEASE);
    osd_diag_log("osd_hooked", target, patch[1], 0u);
    return 0;
}

void zvc_osd_hud_set_liveview(int in_liveview)
{
    uint32_t v = in_liveview ? 1u : 0u;
    uint32_t prev = __atomic_exchange_n(&g_osd_in_liveview, v, __ATOMIC_ACQ_REL);
    if (prev != v) {
        osd_diag_log("osd_lv", v, g_osd_active, g_osd_de24_watch);
    }
}

int zvc_osd_hud_is_liveview(void)
{
    return __atomic_load_n(&g_osd_in_liveview, __ATOMIC_ACQUIRE) != 0u;
}

void zvc_osd_hud_set_text_ex(const char *text, int blink_dim)
{
    if (!text || !text[0]) {
        zvc_osd_hud_clear();
        return;
    }
    uint32_t i = 0u;
    while (text[i] && i < OSD_HUD_MAX_CHARS) {
        g_osd_text[i] = text[i];
        i++;
    }
    g_osd_text[i] = '\0';
    __atomic_store_n(&g_osd_blink_dim, blink_dim ? 1u : 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&g_osd_clear_left, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_osd_active, 1u, __ATOMIC_RELEASE);
}

void zvc_osd_hud_set_text(const char *text)
{
    zvc_osd_hud_set_text_ex(text, 0);
}

void zvc_osd_hud_set_de24_watch(int enable)
{
    if (enable) {
        long rc = osd_sys3(4, ZVC_FD_DE24_CTRL, 0, DE24_CMD_GET_STATE);
        g_osd_de24_tick = 0u;
        g_osd_de24_cached_st = rc < 0 ? 0u : (uint32_t)rc;
        g_osd_de24_seen_shot2 = 0u;
        g_osd_de24_hold_ticks = 0u;
        /* Draw on the very first pure-LiveView frame after Menu closes (0 delay) */
        g_osd_de24_settle = 0u;
        __atomic_store_n(&g_osd_clear_left, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_osd_de24_watch, 1u, __ATOMIC_RELEASE);
    } else {
        g_osd_de24_seen_shot2 = 0u;
        g_osd_de24_settle = 0u;
        __atomic_store_n(&g_osd_de24_watch, 0u, __ATOMIC_RELEASE);
        if (!__atomic_load_n(&g_osd_active, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&g_osd_clear_left, 4u, __ATOMIC_RELEASE);
        }
    }
}

void zvc_osd_hud_set_pb_text(const char *text)
{
    if (!text || !text[0]) {
        __atomic_store_n(&g_osd_pb_active, 0u, __ATOMIC_RELEASE);
        if (!__atomic_load_n(&g_osd_active, __ATOMIC_ACQUIRE) &&
            !__atomic_load_n(&g_osd_de24_watch, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&g_osd_clear_left, 4u, __ATOMIC_RELEASE);
        }
        return;
    }
    uint32_t i = 0u;
    while (text[i] && i < OSD_HUD_MAX_CHARS) {
        g_osd_pb_text[i] = text[i];
        i++;
    }
    g_osd_pb_text[i] = '\0';
    __atomic_store_n(&g_osd_clear_left, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_osd_pb_active, 1u, __ATOMIC_RELEASE);
}

void zvc_osd_hud_clear(void)
{
    __atomic_store_n(&g_osd_active, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_osd_clear_left, 8u, __ATOMIC_RELEASE);
}
