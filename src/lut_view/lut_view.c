/* ZV-E10 A7IV-style transparent live-view LUT selector (reuses native ViewCreativeStyle).
 *
 * Runs in libzvc_preload.so; native view trampolines call into this module.
 * The custom menu requests openView(0x21, 0); ViewCreativeStyle claims it on entry.
 * Stock Creative Style (lut_view_active==0) is 100% untouched.
 */
#include <stdint.h>
#include "lv_state.h"
#include "../zvc_boot/flight_diag.h"
#include "lcd_ui.h"
#ifdef ZVC_LCD_ICONS
#include "../lcd_icons/zvi_belt.h"
#endif
#include "zvc_lang.h"
#include "../zvc_boot/zvc_guard.h"
#include "../zvc_boot/sd_update.h"
#include "../zvc_boot/pack_store.h"
#include "../zvc_boot/lcd_cal.h"

#define NAME_TITLE    0x0204E0DEu  /* 原厂: 自定义 / Custom (原 0x0204E95B 为空槽) */
#define STOCK_TITLE   0x0204E0E7u  /* 创意风格 */
#define NAME_OFF      0x0204E970u  /* 关闭 */
#define NAME_A        0x0204E9DEu  /* 示范A (FL ZV-1M2) */
#define NAME_B        0x0204E9E0u  /* 示范B (FL ZV-1F) */

/* Built-in ZV-E10 Chinese string resids for Page 1 & Page 2 bottom sliders */
#define STR_CONTRAST  0x0204E0EEu  /* 对比度 */
#define STR_SATURATE  0x0204E0EFu  /* 饱和度 */
#define STR_SHARPNESS 0x0204E0F0u  /* 锐度 */
#define STR_HIGHLIGHT 0x0204E38Au  /* 亮度 (代表高光) */
#define STR_SHADOW    0x0204E0D9u  /* 阴影 */
#define STR_FADE      0x0204E08Au  /* 轻淡 (代表褪色) */

/* ViewCreativeStyle bottom 6 PAS_BtnCombo widgets (3 normal + 3 style-box) + label */
#define WID_BOX0      0x6C1AE279u  /* Contrast */
#define WID_BOX1      0xBF331BAAu  /* Saturation */
#define WID_BOX2      0xC25939DAu  /* Native sharpness */
#define SHARPNESS_SLOT 6u
#define STRENGTH_SLOT  7u
#define WID_BOX3      0xA52216B1u  /* Highlights (reused style-box slot 0) */
#define WID_BOX4      0xCE1DDAAFu  /* Shadows    (reused style-box slot 1) */
#define WID_BOX5      0x278A4743u  /* Fade       (reused style-box slot 2) */
#define WID_BOX_ICON  0x33540D88u  /* Unused style-box icon */
#define WID_BG_FRAME1 0x3E08B7C1u  /* Bottom bar 1-row border frame 1 */
#define WID_BG_FRAME2 0x654CB9E6u  /* Bottom bar 1-row border frame 2 */
#define WID_ADJ_LBL   0xF317DD02u
#define WID_VIEW_TITLE 0xF3F34818u
#define WID_NAME_LBL  0xB93B403Bu  /* Middle-left Look name PAS_LabelCustom */
#define WID_NAME_LBL2 0x01AB1A80u  /* Upper name PAS_LabelCustom */

#define STOCK_ICON_HI_0 0x0205C8BEu /* Std highlight icon (+0x10) */
#define STOCK_SHORT_0   0x0204E191u /* Std short label    (+0x14) */
#define STOCK_TAG_0     0x0000020Bu /* Std icon tag       (+0x18) */
#define STOCK_ICON_LO_0 0x0205C863u /* Std normal icon    (+0x20) */
#define STOCK_ICON_HI_1 0x0205C8BFu /* Vivid */
#define STOCK_SHORT_1   0x0204E192u
#define STOCK_TAG_1     0x0000020Cu
#define STOCK_ICON_LO_1 0x0205C864u
#define STOCK_ICON_HI_2 0x0205C8C0u /* Ntrl */
#define STOCK_SHORT_2   0x0204E51Du
#define STOCK_TAG_2     0x0000020Du
#define STOCK_ICON_LO_2 0x0205C865u


/* Boot binds the firmware bases before installing any native calls. */
#define lv_view_base (zvc_ui_binding.view_base)
#define lv_da_ctx_addr (zvc_ui_binding.da_ctx)
#define lv_fn_orig_enter (zvc_ui_binding.stock_enter)
#define lv_fn_open_view_int (zvc_ui_binding.libobj_base + 0x140FB9u)
#define lv_fn_label_set_text (zvc_ui_binding.libobj_base + 0x116575u)
#define lv_fn_label_set_text_direct (zvc_ui_binding.libobj_base + 0x11573Fu)
#define lv_fn_set_disp (zvc_ui_binding.libobj_base + 0x16239Du)
#define lv_fn_set_pos (zvc_ui_binding.libobj_base + 0x613711u)
#define lv_fn_set_scale (zvc_ui_binding.libobj_base + 0x613765u)

LvState g_lv;
enum { LCD_TILE_COUNT = 6 };
static struct {
    int active;
    int icons_pending;
    unsigned focus;
    ZvcLcdSettings draft;
    ZvcLcdUiEntry entry;
    _Alignas(8) uint8_t rendering[LCD_UI_STATE_BYTES];
} lcd_editor;

static int ensure_rw(void *p) {
    register u32 r0 __asm__("r0") = ((u32)p) & ~0xFFFu;
    register u32 r1 __asm__("r1") = 0x2000u;
    register u32 r2 __asm__("r2") = 7u;   /* RWX */
    register u32 r7 __asm__("r7") = 125u; /* __NR_mprotect */
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
    return (int)r0;
}


static long lv_sc3(u32 n, u32 a, u32 b, u32 c)
{
    register u32 r0 __asm__("r0") = a;
    register u32 r1 __asm__("r1") = b;
    register u32 r2 __asm__("r2") = c;
    register u32 r7 __asm__("r7") = n;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
    return (long)r0;
}

static int apply_selection(u32 sel, ZvcLookAdjust adjust)
{
    if (sel >= g_lv.num_slots)
        return -22;
    int rc;
    for (int attempt = 0; ; attempt++) {
        rc = (int)lv_sc3(4u, ZVC_FD_APPLY, zvc_pack_adjust(adjust), sel);
        if (rc != -16 || attempt == 2)
            break;
        lv_sc3(158u, 0, 0, 0); /* sched_yield */
    }
    g_lv.last_error = rc;
    return rc;
}

static i32 effective_sharpness(u32 view_obj, i32 value)
{
    if (value == ZVC_SHARPNESS_NATIVE)
        value = g_lv.native_sharpness;
    if (value == ZVC_SHARPNESS_NATIVE)
        value = *(const i32 *)(view_obj + 0x18Cu);
    if (value < ZVC_SHARPNESS_MIN)
        return ZVC_SHARPNESS_MIN;
    return value > ZVC_SHARPNESS_MAX ? ZVC_SHARPNESS_MAX : value;
}

/* Use the same native get/submit pair as the original style view. Passing
 * zero style/box to the getter requests the camera's current native style. */
__attribute__((noinline)) static int refresh_preview(u32 view_obj, i32 sharpness)
{
    u32 wrapper = *(const u32 *)(view_obj + 0x154u);
    if (!wrapper)
        return -19;
    u32 vb = lv_view_base;
    typedef int (*get_fn)(u32, u32, i32 *, i32 *, i32 *, i32 *, i32 *, i32, i32);
    typedef int (*submit_fn)(u32, u32, i32, i32, i32, i32, i32);
    i32 style, box, contrast, saturation, stock_sharpness;
    get_fn get_stock = (get_fn)(vb + 0x5C03F5u);
    int rc = get_stock(wrapper, view_obj, &style, &box, &contrast, &saturation,
                       &stock_sharpness, 0, 0);
    if (rc) {
        const i32 *native = (const i32 *)view_obj;
        style = native[0x194u / 4];
        box = native[0x17Cu / 4];
        contrast = native[0x184u / 4];
        saturation = native[0x188u / 4];
        stock_sharpness = native[0x18Cu / 4];
    }
    if ((u32)style > 19u)
        return -22;
    if (g_lv.native_sharpness == ZVC_SHARPNESS_NATIVE)
        g_lv.native_sharpness = stock_sharpness;
    submit_fn submit = (submit_fn)(vb + 0x5C0469u);
    return submit(wrapper, view_obj, style, box, contrast, saturation,
                  effective_sharpness(view_obj, sharpness));
}

enum { LV_IDLE, LV_ACTIVE, LV_OPENING, LV_REQUESTING };

typedef void (*widget_pos_fn)(u32, const u32 *);
typedef void (*widget_int_fn)(u32, u32);
typedef void (*widget_size_fn)(u32, u32, u32);

static const u32 row_scale[2] = { 0x3F570A3Du, 0x3F570A3Du }; /* 0.84, 0.84 */
static const u32 strength_scale_val[2] = { 0x3F75C28Fu, 0x3F75C28Fu }; /* 0.96, 0.96 */
#define VALUE_Y 0x41800000u /* 16: native numeric controls */
#define STRENGTH_TEXT_Y 0x00000000u /* 0: keep inner text inside outer widget clip */
#define STRENGTH_Y_OFFSET_F 18.0f /* shift outer widget down to align with 6 tiles */
#define STRENGTH_X 0x440B0000u /* 556 */
#define BOX_WIDTH  0x429C0000u /* 78 */
#define BOX_HEIGHT 0x42600000u /* 56 */

/* These Thumb entry points are in the same libObj.so as the patched imports. */
#define LABEL_FONT ((widget_int_fn)(lv_fn_label_set_text_direct + 0x94u))
#define LABEL_SIZE ((widget_size_fn)(lv_fn_label_set_text_direct + 0xAB2u))
#define WIDGET_ALPHA ((widget_int_fn)(lv_fn_set_pos + 0x1Cu))

static void restore_strength_widget(void)
{
    u32 label = g_lv.strength_widget;
    if (!label)
        return;
    widget_pos_fn set_pos = (widget_pos_fn)lv_fn_set_pos;
    ((widget_pos_fn)lv_fn_set_scale)(label, g_lv.strength_scale);
    set_pos(label, g_lv.strength_position);
    u32 text = label + 0x1D8u;
    set_pos(text, g_lv.strength_text_position);
    LABEL_SIZE(text, g_lv.strength_text_size[0], g_lv.strength_text_size[1]);
    LABEL_FONT(text, g_lv.strength_style);
    WIDGET_ALPHA(label, g_lv.strength_alpha);
    g_lv.strength_widget = 0;
}

static u32 strength_label_id(u32 view_obj)
{
    return *(const u32 *)(view_obj + 0x168u) ? WID_NAME_LBL : WID_NAME_LBL2;
}

static void render_strength(u32 label, u32 y, u32 selected, u32 value, u32 normal_style)
{
    if (g_lv.strength_widget != label || !value)
        restore_strength_widget();
    if (!label)
        return;
    ((widget_int_fn)lv_fn_set_disp)(label, value != 0);
    if (!value)
        return;

    u32 text = label + 0x1D8u;
    if (!g_lv.strength_widget) {
        const u32 *widget = (const u32 *)label;
        const u32 *child = (const u32 *)text;
        for (u32 i = 0; i < 2; i++) {
            g_lv.strength_position[i] = widget[0x4C / 4 + i];
            g_lv.strength_scale[i] = widget[0x54 / 4 + i];
            g_lv.strength_text_position[i] = child[0x4C / 4 + i];
            g_lv.strength_text_size[i] = child[0x164 / 4 + i];
        }
        g_lv.strength_alpha = *(const uint8_t *)(label + 0x6Fu);
        g_lv.strength_style = child[0x2BC / 4];
        g_lv.strength_widget = label;
    }

    union { u32 u; float f; } y_outer;
    y_outer.u = y;
    y_outer.f += STRENGTH_Y_OFFSET_F;
    const u32 position[2] = { STRENGTH_X, y_outer.u };
    static const u32 text_position[2] = { 0x41000000u, STRENGTH_TEXT_Y };
    widget_pos_fn set_pos = (widget_pos_fn)lv_fn_set_pos;
    set_pos(label, position);
    ((widget_pos_fn)lv_fn_set_scale)(label, strength_scale_val);
    set_pos(text, text_position);
    LABEL_SIZE(text, 0x428C0000u, 0x42000000u); /* Text stays inside the 78x56 tile. */
    LABEL_FONT(text, selected ? g_lv.strength_style : normal_style);
    WIDGET_ALPHA(label, 255u); /* Crisp white when unselected, bright orange when selected. */

    char *pct = g_lv.strength_tile;
    if (value == 10u) {
        *pct++ = '1';
        *pct++ = '0';
    } else {
        *pct++ = (char)('0' + value);
    }
    *pct++ = '0';
    *pct++ = '%';
    *pct = 0;
    ((void (*)(u32, const char *))lv_fn_label_set_text_direct)(text, g_lv.strength_tile);
}

static void render_adjustments(u32 view_obj, u32 focus_slot) {
    u32 vb = *(volatile u32 *)&lv_view_base;
    typedef u32 (*fn_getw_t)(u32, u32);
    typedef u32 (*fn_cast_t)(u32);
    typedef void (*fn_set_t)(u32, i32);
    typedef void (*fn_vec_t)(u32, const u32 *);
    fn_getw_t getw = (fn_getw_t)(vb + 0x186DB0u);
    fn_cast_t cast_btn = (fn_cast_t)(vb + 0x8BFE3Cu + 1u);
    fn_cast_t cast_lbl = (fn_cast_t)(vb + 0x18DB58u);
    fn_set_t set_val  = (fn_set_t)(vb + 0x8C00B4u + 1u);
    fn_set_t set_hi01 = (fn_set_t)(vb + 0x8BFDB8u + 1u);
    fn_set_t set_hi2  = (fn_set_t)(vb + 0x8BFB9Cu + 1u);
    fn_set_t set_disp = (fn_set_t)lv_fn_set_disp;
    fn_vec_t set_pos  = (fn_vec_t)lv_fn_set_pos;
    fn_vec_t set_scl  = (fn_vec_t)lv_fn_set_scale;

    static const u32 wids[6] = { WID_BOX0, WID_BOX4, WID_BOX5, WID_BOX3, WID_BOX1, WID_BOX2 };
    /* Highlight left edges: 142 + 69*i. Subtract each native inset at the
     * shared scale. The seven 78-pixel tiles then occupy x=142..621.52. */
    static const u32 row_x[6] = { 0x42EB47AEu, 0x434ECCCDu, 0x4389E666u, 0x43AC6666u, 0x43C4D1ECu, 0x43E751ECu };
    typedef void (*fn_icon_size_t)(u32, u32, u32);
    fn_icon_size_t icon_set_size = (fn_icon_size_t)(vb + 0x18963Cu);
    typedef void (*fn_set_text_t)(u32, u32);
    fn_set_text_t set_lbl_text = (fn_set_text_t)lv_fn_label_set_text;
    static const u32 lbls[SHARPNESS_SLOT] = {
        STR_CONTRAST, STR_HIGHLIGHT, STR_SHADOW,
        STR_FADE, STR_SATURATE, STR_SHARPNESS
    };

    /* Hide unused style-box icon & narrow 3-box border frames */
    static const u32 hide_wids[3] = { WID_BOX_ICON, WID_BG_FRAME1, WID_BG_FRAME2 };
    for (u32 i = 0; i < 3u; i++) {
        u32 hw = getw(view_obj, hide_wids[i]);
        if (hw && set_disp) set_disp(hw, 0);
    }

    u32 sel = g_lv.preview_sel;
    if (sel >= NUM_SLOTS) sel = 0u;
    u32 lb = cast_lbl(getw(view_obj, WID_ADJ_LBL));
    u32 strength_label = cast_lbl(getw(view_obj, strength_label_id(view_obj)));

    /* When "关闭" (sel == 0): hide all 6 adjustment boxes & label */
    if (sel == 0u) {
        for (u32 i = 0; i < 6u; i++) {
            u32 w = cast_btn(getw(view_obj, wids[i]));
            if (w && set_disp) set_disp(w, 0);
        }
        if (lb && set_disp) set_disp(lb, 0);
        render_strength(strength_label, 0, 0, 0, 0);
        return;
    }

    ZvcLookAdjust adj = g_lv.adjust[sel];
    i32 vals[SHARPNESS_SLOT] = {
        adj.contrast, adj.highlights, adj.shadows, adj.fade, adj.saturation,
        effective_sharpness(view_obj, g_lv.sharpness[sel])
    };
    fn_set_t set_mode = (fn_set_t)(vb + 0x18E24Cu);
    void (*set_dir)(u32, const char *) = (void (*)(u32, const char *))lv_fn_label_set_text_direct;
    u32 normal_style = UINT32_MAX;

    /* Read native bottom Y from WID_BOX3 */
    u32 b3_raw = getw(view_obj, WID_BOX3);
    u32 y_bot = b3_raw ? *(volatile u32 *)(b3_raw + 0x50u) : 0x43B00000u;

    for (u32 i = 0; i < SHARPNESS_SLOT; i++) {
        u32 w = cast_btn(getw(view_obj, wids[i]));
        if (!w) continue;
        u32 is_norm = (i == 0u || i == 4u || i == 5u);
        set_disp(w, 1);
        set_scl(w, row_scale);
        {
            u32 pos[2] = { row_x[i], y_bot };
            set_pos(w, pos);
        }
        /* Clamp stock set_val to [-5..+5] for internal arrow state, then set exact -9..+9 UXC resid! */
        i32 v = vals[i];
        i32 vc = v;
        if (vc < -5) vc = -5;
        if (vc > 5) vc = 5;
        set_val(w, vc);
        ((fn_set_t)(vb + 0x8BFC21u))(w, 1);
        i32 is_hi = (focus_slot == (i + 1u)) ? 1 : 0;
        if (i == 2u || i == 5u) set_hi2(w, is_hi); /* WID_BOX5 (i=2) & WID_BOX2 (i=5) */
        else set_hi01(w, is_hi);
        if (set_lbl_text && v >= -9 && v <= 9) {
            set_lbl_text(w + 0x0878u, (u32)(0x0204E6B3 + v)); /* built-in -9..±0..+9 UXC resids */
        }
        if (!is_hi && normal_style == UINT32_MAX)
            normal_style = *(const u32 *)(w + 0x0878u + 0x2BCu);
        /* Pull centered VAL (+0x878) closer to ICON so [ICON + ±0] fits cleanly inside 74px HI */
        if (set_pos) {
            u32 val_x = is_norm ? 0x422C0000u : 0x41A00000u; /* 43.0f / 20.0f */
            u32 p_val[2] = { val_x, VALUE_Y };
            set_pos(w + 0x0878u, p_val);
        }
        if (is_hi) {
            i32 max = i + 1u == SHARPNESS_SLOT ? ZVC_SHARPNESS_MAX : 9;
            i32 min = i + 1u == SHARPNESS_SLOT ? ZVC_SHARPNESS_MIN : i == 3u ? 0 : -9;
            set_mode(w + 0x0C10u, v < max ? 2 : 3);
            set_mode(w + 0x0E30u, v > min ? 2 : 3);
            u32 hi_x  = is_norm ? 0x41E80000u : 0x40A00000u; /* 29.0f /  5.0f */
            u32 arr_x = is_norm ? 0x424C0000u : 0x41D80000u; /* 51.0f / 27.0f */
            if (set_pos) {
                u32 hi_y = *(volatile u32 *)(w + 0x1050u + 0x50u);
                u32 p_hi[2] = { hi_x, hi_y };
                u32 p_up[2] = { arr_x, 0x00000000u }; /* y = 0.0f  */
                u32 p_dn[2] = { arr_x, 0x42600000u }; /* y = 56.0f */
                set_pos(w + 0x1050u, p_hi);
                set_pos(w + 0x0C10u, p_up);
                set_pos(w + 0x0E30u, p_dn);
            }
            icon_set_size(w + 0x1050u, BOX_WIDTH, BOX_HEIGHT); /* 78.0f x 56.0f */
        }
    }

    render_strength(strength_label, y_bot, focus_slot == STRENGTH_SLOT,
                    adj.strength10, normal_style);
    if (lb) {
        const char *title = focus_slot == 2u ? zvc_sd_lang_text(ZVC_TXT_HIGHLIGHTS) :
                            focus_slot == 4u ? zvc_sd_lang_text(ZVC_TXT_FADE) :
                            focus_slot == STRENGTH_SLOT ? zvc_sd_lang_text(ZVC_TXT_STRENGTH) : 0;
        if (title) {
            if (set_dir) set_dir(lb + 0x1D8u, title);
        } else if (focus_slot >= 1u && focus_slot <= SHARPNESS_SLOT) {
            u32 vt = *(volatile u32 *)lb;
            u32 fn_set_res = *(volatile u32 *)(vt + 0x1B4u);
            ((void (*)(u32, u32))fn_set_res)(lb, lbls[focus_slot - 1u]);
        }
        if (set_disp) set_disp(lb, focus_slot != 0);
    }
}

/* 19-row CmnViewMenuItem array pointed to by 0xDA65D4->items (vaddr 0xDA62DC).
 * Each row is 0x28 (40) bytes: +0x08=menuId (0,1,2..), +0x0C=name_resid. */
static const uint8_t row_fields[] = {0, 3, 4, 6, 8};

static void patch_names_custom(void) {
    if (g_lv.names_saved) return;
    u32 vb = *(volatile u32 *)&lv_view_base;
    u32 nslots = lcd_editor.active ? ZVC_LCD_LEVELS : g_lv.num_slots;
    g_lv.names_saved = nslots;
    volatile u32 *row = (volatile u32 *)(vb + 0xDA62DCu);
    for (u32 i = 0; i < nslots; i++, row += 10u) {
        for (u32 j = 0; j < sizeof(row_fields); j++)
            g_lv.orig_rows[i][j] = row[row_fields[j]];
        volatile uint8_t *child_count = (volatile uint8_t *)row + 4u;
        g_lv.saved_child_count[i] = *child_count;
        /* A leaf must have neither children nor a child count. */
        *child_count = 0;
        row[0] = 0;
        u32 r3 = 0x0204E9B7u, r4 = 0x0205C8BEu, r6 = 0x20Bu, r8 = 0x0205C863u;
        if (lcd_editor.active) {
            /* Keep the native icon for each of the six belt positions. */
            r3 = g_lv.orig_rows[i][1];
            r4 = g_lv.orig_rows[i][2];
            r6 = g_lv.orig_rows[i][3];
            r8 = g_lv.orig_rows[i][4];
        } else if (i == 0u) {
            r3 = 0x0204E970u; /* 关闭 */
        } else if (zvc_id_equal(g_lv.look_ids[i], "zv1m2-pt")) {
            r3 = 0x0204E0EAu; r4 = 0x0205C8C4u; r6 = 0x211u; r8 = 0x0205C869u;
        } else if (zvc_id_equal(g_lv.look_ids[i], "zv1m2-nt")) {
            r3 = 0x0204E087u; r4 = 0x0205C8C0u; r6 = 0x20Du; r8 = 0x0205C865u;
        }
        row[3] = r3; row[4] = r4; row[6] = r6; row[8] = r8;
    }
    /* Replace LayoutST_SETTING title resid "创意风格" (0x8CAFB0) -> "自定义 LUT" */
    volatile u32 *title_lit = (volatile u32 *)(vb + 0x8CAFB0u);
    *title_lit = NAME_TITLE;
}

__attribute__((noinline)) static void restore_names_stock(void) {
    u32 vb = *(volatile u32 *)&lv_view_base;
    if (!g_lv.names_saved) return;
    volatile u32 *row = (volatile u32 *)(vb + 0xDA62DCu);
    for (u32 i = 0; i < g_lv.names_saved; i++, row += 10u) {
        for (u32 j = 0; j < sizeof(row_fields); j++)
            row[row_fields[j]] = g_lv.orig_rows[i][j];
        *((volatile uint8_t *)row + 4u) = g_lv.saved_child_count[i];
    }
    volatile u32 *title_lit = (volatile u32 *)(vb + 0x8CAFB0u);
    *title_lit = STOCK_TITLE;
    g_lv.names_saved = 0u;
}

static struct {
    u32 label, resid, size[2];
} lut_title;

static u32 find_lut_title(u32 name_lbl) {
    u32 lib = zvc_ui_binding.libobj_base;
    u32 (*parent)(u32) = (void *)(lib + 0x613A2Du);
    u32 (*child)(u32) = (void *)(lib + 0x613A9Du);
    u32 (*next)(u32) = (void *)(lib + 0x613A6Du);
    u32 (*visible)(u32) = (void *)(lib + 0x6278C5u);
    u32 (*label_resid)(u32) = (void *)(lib + 0x115723u);
    void (*project)(u32 *, u32, const u32 *) = (void *)(lib + 0x61359Du);
    u32 ref = name_lbl + 0x1D8u;
    const u32 origin[2] = {0, 0};
    u32 root = name_lbl;
    for (unsigned i = 0; i < 6; ++i) {
        u32 upper = parent(root);
        if (!upper || upper == root) break;
        root = upper;
    }
    u32 pending[12];
    unsigned depth = 0;
    u32 widget = child(root);
    for (unsigned seen = 0; seen < 320 && widget; ++seen) {
        if (*(const u32 *)widget == *(const u32 *)ref && visible(widget + 0x30)) {
            u32 resid = label_resid(widget);
            if (resid == NAME_TITLE || resid == STOCK_TITLE) {
                u32 xy[2];
                project(xy, widget, origin);
                union { u32 bits; float number; } x = {xy[0]}, y = {xy[1]};
                if (x.number >= 85.0f && x.number < 400.0f && y.number >= 0.0f && y.number < 105.0f)
                    return widget;
            }
        }
        u32 sibling = next(widget);
        u32 first = depth < sizeof(pending) / sizeof(*pending) ? child(widget) : 0;
        if (first) {
            pending[depth++] = sibling;
            widget = first;
        } else {
            widget = sibling;
            while (!widget && depth)
                widget = pending[--depth];
        }
    }
    return 0;
}

static void apply_dynamic_look_name(u32 view_obj, u32 sel) {
    u32 vb = *(volatile u32 *)&lv_view_base;
    typedef u32 (*fn_getw_t)(u32, u32);
    typedef u32 (*fn_cast_t)(u32);
    typedef void (*fn_dir_t)(u32, const char *);
    fn_getw_t getw = (fn_getw_t)(vb + 0x186DB0u);
    fn_cast_t cast_lbl = (fn_cast_t)(vb + 0x18DB58u);
    fn_dir_t set_dir = (fn_dir_t)lv_fn_label_set_text_direct;
    u32 spare = strength_label_id(view_obj);
    u32 name_lbl = cast_lbl(getw(view_obj, spare == WID_NAME_LBL ? WID_NAME_LBL2 : WID_NAME_LBL));
    if (!lut_title.label && name_lbl) {
        u32 title = find_lut_title(name_lbl);
        if (!title) {
            u32 fallback = cast_lbl(getw(view_obj, WID_VIEW_TITLE));
            if (fallback) title = fallback + 0x1D8u;
        }
        if (title) {
            lut_title.label = title;
            lut_title.resid = ((u32 (*)(u32))(zvc_ui_binding.libobj_base + 0x115723u))(title);
            lut_title.size[0] = *(const u32 *)(title + 0x164u);
            lut_title.size[1] = *(const u32 *)(title + 0x168u);
            union { u32 bits; float number; } w = {lut_title.size[0]};
            if (w.number > 0.0f && w.number < 256.0f) {
                union { float number; u32 bits; } wide = {256.0f};
                ((void (*)(u32, u32, u32))(zvc_ui_binding.libobj_base + 0x1161F1u))(title, wide.bits, lut_title.size[1]);
            }
        }
    }
    if (lut_title.label && set_dir)
        set_dir(lut_title.label, zvc_sd_lang_text(ZVC_TXT_MENU_LUT));
    if (sel == 0u || sel >= NUM_SLOTS || g_lv.look_names[sel][0] == 0) return;
    if (name_lbl && set_dir)
        set_dir(name_lbl + 0x1D8u, g_lv.look_names[sel]);
}



static int write_config_temp(u32 path, const void *buf, u32 size)
{
    long fd = lv_sc3(5u, path, 0x241u, 0600u);
    if (fd < 0)
        return (int)fd;
    u32 done = 0;
    while (done < size) {
        long n = lv_sc3(4u, (u32)fd, (u32)buf + done, size - done);
        if (n == -4)
            continue;
        if (n <= 0)
            break;
        done += (u32)n;
    }
    int failed = done != size || lv_sc3(118u, (u32)fd, 0, 0);
    failed |= lv_sc3(6u, (u32)fd, 0, 0) != 0;
    return failed ? -5 : 0;
}

static int read_previous_config(u32 path, uint8_t *buf, u32 max)
{
    long fd = lv_sc3(5u, path, 0, 0);
    if (fd < 0)
        return fd == -2 ? 0 : (int)fd;
    u32 done = 0;
    long n = 0;
    while (done < max) {
        n = lv_sc3(3u, (u32)fd, (u32)buf + done, max - done);
        if (n == -4)
            continue;
        if (n <= 0)
            break;
        done += (u32)n;
    }
    int failed = lv_sc3(6u, (u32)fd, 0, 0) != 0 || n < 0;
    return failed ? -5 : (int)done;
}

static int save_config(u32 sel, const LvState *state, int remember)
{
    ZvcConfigState cfg;
    const u32 tmp = (u32)"/setting/zvc/zvc.cfg.new";
    const u32 dst = (u32)"/setting/zvc/zvc.cfg";
    zvc_config_from_view(&cfg, state, sel);

    uint8_t previous[sizeof(cfg) + 1u];
    int old_size = read_previous_config(dst, previous, sizeof(previous));
    if (old_size < 0)
        return old_size;
    if (old_size > (int)sizeof(cfg))
        return -27;
    long dir = lv_sc3(5u, (u32)"/setting/zvc", 0x4000u, 0);
    if (dir < 0)
        return (int)dir;
    int rc = -5;
    if (!lv_sc3(118u, (u32)dir, 0, 0) && !write_config_temp(tmp, &cfg, sizeof(cfg)) &&
        !lv_sc3(38u, tmp, dst, 0)) {
        rc = (int)lv_sc3(118u, (u32)dir, 0, 0);
        if (!rc && remember)
            rc = zvc_remember_adjustments(state, sel);
        if (rc) {
            /* If the last durability check fails, compensate before reporting
             * failure. Never restore a truncated copy of an oversize file. */
            int restored = -5;
            if (!old_size)
                restored = (int)lv_sc3(10u, dst, 0, 0);
            else if (!write_config_temp(tmp, previous, (u32)old_size))
                restored = (int)lv_sc3(38u, tmp, dst, 0);
            if (restored || lv_sc3(118u, (u32)dir, 0, 0))
                rc = -117; /* on-disk state could not be verified */
        }
    }
    lv_sc3(6u, (u32)dir, 0, 0);
    if (rc)
        lv_sc3(10u, tmp, 0, 0);
    return rc;
}

int lv_save_config(u32 sel, const LvState *state)
{
    return save_config(sel, state, 0);
}

/* Called only from the native settings value renderer, with its live button. */

void lv_settings_value(u32 button, u32 resid, void (*native)(u32, u32))
{
    if (!button || !native)
        return;
    u32 sel = g_lv.saved_sel;
    if (resid == ZVC_DYNAMIC_VALUE_RESID) {
        if (g_lv.active == LV_OPENING) {
            /* The originating menu resumed without the selector claiming it. */
            g_lv.active = LV_IDLE;
            lcd_editor.active = 0;
            lcd_editor.icons_pending = 0;
            zvc_lcd_set_editing(0);
            restore_names_stock();
        }
        if (sel && sel < g_lv.num_slots && lv_sc3(4u, ZVC_FD_STAT, 0u, 1u) > 0)
            sel = 0u;
    }
    void (*set_dir)(u32, const char *) = (void (*)(u32, const char *))lv_fn_label_set_text_direct;
    if (resid == ZVC_SHORTCUT_VALUE_RESID) {
        native(button, g_lv.shortcut_enabled ? ZVC_SWITCH_ON_RESID : ZVC_SWITCH_OFF_RESID);
        set_dir(button + 0x7C8u, zvc_sd_lang_text(ZVC_TXT_LUT_SHORTCUT));
        return;
    }
    if (resid == ZVC_MANAGE_VALUE_RESID) {
        native(button, NAME_OFF);
        set_dir(button + 0x7C8u, zvc_sd_lang_text(ZVC_TXT_MENU_MANAGE));
        set_dir(button + 0xB60u, zvc_current_pack_label());
        return;
    }
    native(button, (resid == ZVC_DYNAMIC_VALUE_RESID && (!sel || sel >= g_lv.num_slots)) ? NAME_OFF : resid);
    const char *text = 0;
    if (resid == ZVC_SD_VALUE_RESID) {
        set_dir(button + 0x7C8u, zvc_sd_lang_text(ZVC_TXT_MENU_SD));
        text = "";
    } else if (resid == ZVC_DYNAMIC_VALUE_RESID) {
        set_dir(button + 0x7C8u, zvc_sd_lang_text(ZVC_TXT_MENU_LUT));
        if (sel && sel < g_lv.num_slots)
            text = g_lv.look_names[sel];
    }
    if (text)
        set_dir(button + 0xB60u, text);
}

void lv_sync_da_menu_sel(u32 sel) {
    if (sel >= NUM_SLOTS) sel = 0u;
    u32 da_ctx = *(volatile u32 *)&lv_da_ctx_addr;
    u32 option = sel ? 1 : 0;
    *(volatile u32 *)(da_ctx + ZVC_DA_SELECTED) = sel;
    *(volatile u32 *)(da_ctx + ZVC_DA_ROW_SELECTED) = option + 1;
    for (u32 i = 0; i < 3; i++)
        *(volatile u32 *)(da_ctx + ZVC_DA_OPTION_STATE + i * ZVC_DA_OPTION_STRIDE) =
            i == option ? 2 : 1;
    /* Do NOT call GEN_Label::setText(g_lv.last_menu + 0x9EB0) here: ViewMenu is
     * closed/suspended while ViewCreativeStyle is open, so touching last_menu
     * crashes im.elf on OK. ViewMenu redraws the value label cleanly via
     * f_cur_child -> f_resid_prop when returning from ViewCreativeStyle. */
}

static int commit_preview(void)
{
    u32 sel = g_lv.preview_sel;
    if (sel >= g_lv.num_slots || apply_selection(sel, g_lv.adjust[sel]))
        return -1;
    g_lv.last_error = save_config(sel, &g_lv, 1);
    if (g_lv.last_error)
        return -1;
    g_lv.saved_sel = sel;
    zvc_remember_pack_selection(&g_lv);
    lv_sync_da_menu_sel(sel);
    return 0;
}

static int restore_committed(u32 view_obj, int closing)
{
    u32 sel = g_lv.saved_sel;
    int rc = apply_selection(sel, g_lv.saved_adjust[sel]);
    if (rc && !closing)
        return -1;
    g_lv.preview_error = rc ? rc : refresh_preview(view_obj, g_lv.saved_sharpness[sel]);
    if (!closing && g_lv.preview_error &&
        g_lv.sharpness[g_lv.preview_sel] != g_lv.saved_sharpness[sel]) {
        apply_selection(g_lv.preview_sel, g_lv.adjust[g_lv.preview_sel]);
        return -1;
    }
    for (u32 i = 0; i < NUM_SLOTS; i++) {
        g_lv.adjust[i] = g_lv.saved_adjust[i];
        g_lv.sharpness[i] = g_lv.saved_sharpness[i];
    }
    g_lv.preview_sel = sel;
    return 0;
}

/* Arm the selector before openView, which may synchronously enter it. */
static int prepare_selector(u32 da_ctx)
{
    if (!da_ctx || !lv_view_base ||
        (!lcd_editor.active && (!g_lv.num_slots || g_lv.num_slots > NUM_SLOTS ||
                                g_lv.saved_sel >= g_lv.num_slots)) ||
        ensure_rw((void *)da_ctx) ||
        ensure_rw((void *)(lv_view_base + 0x8CAFB0u)))
        return 0;
    g_lv.adj_page = 0u;
    g_lv.last_error = g_lv.preview_error = 0;
    if (g_lv.saved_sel == 0u || !zvc_sharpness_valid(g_lv.native_sharpness))
        g_lv.native_sharpness = ZVC_SHARPNESS_NATIVE;
    g_lv.preview_sel = g_lv.saved_sel;
    for (u32 i = 0; i < NUM_SLOTS; i++) {
        g_lv.saved_adjust[i] = g_lv.adjust[i];
        g_lv.saved_sharpness[i] = g_lv.sharpness[i];
    }
    g_lv.confirmed = 0u;
    g_lv.active = LV_REQUESTING;
    patch_names_custom();
    return 1;
}

static void open_creative_style(u32 cond, int prepared)
{
    ((void (*)(int, u32))lv_fn_open_view_int)(0x21, cond);
    if (prepared && g_lv.active == LV_REQUESTING)
        g_lv.active = LV_OPENING;
}

int lv_open_lcd(void)
{
    if (g_lv.active != LV_IDLE || lcd_editor.active)
        return -16;
    zvc_lcd_view_stage(0);
    lcd_editor.entry = zvc_lcd_ui_reload();
    for (unsigned i = 0; i < sizeof(lcd_editor.rendering); ++i)
        lcd_editor.rendering[i] = 0;
    zvc_copy(&lcd_editor.draft, zvc_lcd_settings(), sizeof(lcd_editor.draft));
    lcd_editor.draft.active = zvc_lcd_current_level();
    lcd_editor.active = 1;
    lcd_editor.icons_pending = 0;
    lcd_editor.focus = 0;
    if (!prepare_selector(lv_da_ctx_addr)) {
        lcd_editor.active = 0;
        lcd_editor.icons_pending = 0;
        return -16;
    }
    zvc_lcd_set_editing(1);
    zvc_lcd_view_stage(1);
    open_creative_style(0, 1);
    return 0;
}

static int lcd_ui_read(const char *path, uint8_t *data, u32 bytes)
{
    return zvc_read_all(PACK_CALL(5, path, O_NOFOLLOW | O_NONBLOCK, 0), data, bytes);
}

#ifdef ZVC_LCD_ICONS
static int lut_icons_pending;

static void lut_icons(u32 view, int exiting)
{
    const ZvcLcdUiHost host = {LCD_UI_ABI, sizeof(host), lv_view_base, zvc_ui_binding.libobj_base,
        zvc_sd_lang_text, zvc_lcd_preview, zvc_lcd_commit, zvc_lcd_current_level,
        zvc_lcd_view_values, lcd_ui_read};
    _Static_assert(NUM_SLOTS == 19 && ZVC_LOOK_ID_BYTES == 32, "LUT icon pack ABI");
    if (exiting) {
        lut_icons_pending = 0;
        zvc_lcd_icons_update(&host, view | 1u);
    } else {
        lut_icons_pending = g_lv.num_slots > 1u &&
            !zvc_lcd_icons_first_frame_lut(&host, view, g_lv.pack_fingerprint,
                                           g_lv.num_slots, g_lv.look_ids);
    }
}
#endif

static void lcd_ui(unsigned operation, u32 view, unsigned argument)
{
    const ZvcLcdUiHost host = {LCD_UI_ABI, sizeof(host), lv_view_base, zvc_ui_binding.libobj_base,
        zvc_sd_lang_text, zvc_lcd_preview, zvc_lcd_commit, zvc_lcd_current_level,
        zvc_lcd_view_values, lcd_ui_read};
    const ZvcLcdUiFrame frame = {view, lcd_editor.focus, lcd_editor.draft.active,
                               lcd_editor.draft.profile[lcd_editor.draft.active].value};
#ifdef ZVC_LCD_ICONS
    if (operation == LCD_UI_FIRST_FRAME) {
        if (!*(const u32 *)lcd_editor.rendering) {
            lcd_editor.icons_pending = 1;
            return;
        }
        lcd_editor.icons_pending = !zvc_lcd_icons_first_frame(&host, view);
        return;
    }
    if (operation == LCD_UI_RESTORE)
        zvc_lcd_icons_update(&host, view | 1u);
#endif
    if (lcd_editor.entry)
        lcd_editor.entry(&host, lcd_editor.rendering, &frame, operation, argument);
#ifdef ZVC_LCD_ICONS
    if (operation == LCD_UI_LAYOUT && lcd_editor.icons_pending && *(const u32 *)lcd_editor.rendering) {
        if (zvc_lcd_icons_first_frame(&host, view))
            lcd_editor.icons_pending = 0;
    }
#endif
}

static void lcd_preview_draft(void)
{
    ZvcLcdSettings next;
    zvc_copy(&next, &lcd_editor.draft, sizeof(next));
    next.enabled = 1;
    g_lv.preview_error = zvc_lcd_preview(&next);
}

static int lcd_action(u32 view, u32 action)
{
    u32 base = lv_view_base;
    u32 util = *(const u32 *)(view + 0x15cu);
    u32 belt = *(const u32 *)(view + 0x160u);
    if (action == 0) {
        zvc_lcd_view_stage(2);
        ((void (*)(u32, u32, u32))(base + 0x18c1a8u))(util, view + 0x158u, base + 0xda65d4u);
        for (unsigned i = 0; i < NUM_SLOTS; ++i)
            ((void (*)(u32, u32, u32))(base + 0x8cd791u))(view, i, i < ZVC_LCD_LEVELS);
        zvc_lcd_view_stage(3);
        lcd_ui(LCD_UI_BACKLIGHT, view, 0);
        lcd_ui(LCD_UI_LAYOUT, view, 0);
        zvc_lcd_view_stage(4);
#ifdef ZVC_LCD_ICONS
        lcd_ui(LCD_UI_FIRST_FRAME, view, 0);
#endif
        lcd_ui(LCD_UI_LABELS, view, 0);
    } else if (action == 16 && util && belt) {
        ((void (*)(u32, u32, u32, u32))(base + 0x18dee0u))(util, belt, 1, 0);
        u32 level = ((u32 (*)(u32))(base + 0x18ded4u))(util);
        if (level < ZVC_LCD_LEVELS) {
            zvc_lcd_stop_preview();
            lcd_editor.draft.active = level;
            lcd_editor.focus = 0;
            lcd_ui(LCD_UI_BACKLIGHT, view, 0);
            lcd_preview_draft();
        }
        ((void (*)(u32, u32))(base + 0x8cc475u))(view, 0);
        lcd_ui(LCD_UI_LAYOUT, view, 0);
        lcd_ui(LCD_UI_LABELS, view, 0);
    } else if (action == 5 || action == 6) {
        unsigned previous = lcd_editor.focus;
        if (action == 5 && lcd_editor.focus < ZVC_LCD_CONTROLS)
            ++lcd_editor.focus;
        if (action == 6 && lcd_editor.focus)
            --lcd_editor.focus;
        if (previous == lcd_editor.focus)
            return 1;
        *(volatile u32 *)(view + 0x170u) = lcd_editor.focus ? 1 : 0;
        if (previous > LCD_TILE_COUNT || lcd_editor.focus > LCD_TILE_COUNT) {
            lcd_ui(LCD_UI_LAYOUT, view, 0);
            lcd_ui(LCD_UI_LABELS, view, 0);
            return 1;
        }
        lcd_ui(LCD_UI_FOCUS, view, previous);
        lcd_ui(LCD_UI_LABELS, view, 0);
    } else if (action == 7 || action == 8 || action == 11 || action == 12) {
        if (!lcd_editor.focus)
            return 0;
        int8_t *v = &lcd_editor.draft.profile[lcd_editor.draft.active].value[lcd_editor.focus - 1];
        int previous = *v;
        int next = previous + (action == 7 || action == 12 ? 1 : -1);
        if (next >= -30 && next <= 30) {
            *v = (int8_t)next;
            lcd_ui(LCD_UI_VALUE, view, (previous == -30 || previous == 30 || next == -30 || next == 30));
            lcd_preview_draft();
        }
    } else if (action == 1 || action == 13) {
        zvc_lcd_stop_preview();
        if (action == 1)
            lcd_editor.draft.enabled = 1;
        else
            lcd_ui(LCD_UI_BACKLIGHT, view, 1);
        int rc = action == 1 ? zvc_lcd_commit_at_level(&lcd_editor.draft, lcd_editor.draft.active)
                             : zvc_lcd_refresh();
        if (!rc) {
            g_lv.confirmed = action == 1 ? 1 : 2;
            ((void (*)(u32, u32))(base + 0x188d48u))(view, 0x21u);
        }
        return 1;
    } else if (action == 14u || action == 18u) {
        /* Swallow stock ViewCreativeStyle HelpGuide/subview actions (0x44 / 0x76). */
        return 1;
    } else {
        return 0;
    }
    return 1;
}

void lv_on_cs_custom_key(u32 view, u32 id)
{
    ZVC_FLIGHT("C1", view, id, g_lv.active, g_lv.shortcut_enabled);
    (void)view;
    zvc_lcd_start_after_ui();
    zvc_lcd_note_view_open(id);
    /* Custom keys (C1/Delete/etc. bound to Creative Style) enter ViewBase::openView(0x21).
     * PP/PE and a failed status query leave the native view in charge. */
    if (view && lv_view_base && lv_da_ctx_addr && id == 0x21 && g_lv.shortcut_enabled && g_lv.active == LV_IDLE &&
        lv_sc3(4u, ZVC_FD_STAT, 0u, 1u) == 0 && prepare_selector(lv_da_ctx_addr)) {
        g_lv.active = LV_OPENING;
    }
}

int lv_before_enter(u32 menu, u32 leaf_addr, u32 da_ctx) {
    if (leaf_addr && da_ctx) {
        u32 props = *(volatile u32 *)(leaf_addr + 0x0Cu);
        u32 depth = *(volatile u32 *)(leaf_addr + 0x14u);
        if (props == da_ctx && depth == 4u) {
            if (g_lv.active != LV_IDLE)
                return 0;
            long paused = lv_sc3(4u, ZVC_FD_STAT, 0u, 1u);
            int prepared = paused == 0 && prepare_selector(da_ctx);
            if (paused > 0 || prepared)
                open_creative_style(0, prepared);
            return 0; /* consume popup event */
        }
    }
    u32 orig = *(volatile u32 *)&lv_fn_orig_enter;
    if (orig) return ((int (*)(u32, u32, u32))orig)(menu, leaf_addr, da_ctx);
    return -1;
}

/* Called from ViewCreativeStyle::Action hook (0x8CE9A4).
 * Returns 1 if handled (skip stock Action), 0 to run stock Action. */
int lv_on_action(u32 view_obj, u32 action_id) {
    if (!lv_view_base || view_obj < 0x10000u || (view_obj & 3u))
        return 0;
    if (action_id == 0u || action_id == 1u || action_id == 2u || action_id == 14u || action_id == 18u)
        ZVC_FLIGHT("LV_ACT", view_obj, action_id, g_lv.active, lcd_editor.active);
    if (action_id == 0u && g_lv.active >= LV_OPENING)
        g_lv.active = LV_ACTIVE;
    if (g_lv.active != LV_ACTIVE)
        return 0;
    if (action_id == 0u || action_id == 16u) {
        u32 util = *(volatile u32 *)(view_obj + 0x15cu);
        if (util < 0x10000u || (util & 3u))
            return 1;
        if (action_id == 16u) {
            u32 belt = *(volatile u32 *)(view_obj + 0x160u);
            if (belt < 0x10000u || (belt & 3u))
                return 1;
#ifdef ZVC_LCD_ICONS
            /* Cursor movement can arrive before the first valid grid. */
            if ((lcd_editor.active ? lcd_editor.icons_pending : lut_icons_pending) &&
                !zvi_find_belt(lv_view_base, view_obj))
                return 1;
#endif
        }
    }
    if (lcd_editor.active)
        return lcd_action(view_obj, action_id);
    u32 vb = *(volatile u32 *)&lv_view_base;

    if (action_id == 0u) {
        /* The firmware has 19 physical rows, including the off row. */
        u32 util = *(volatile u32 *)(view_obj + 0x15Cu);
        u32 tbl  = vb + 0xDA65D4u;
        ((void (*)(u32, u32, u32))(vb + 0x18C1A8u))(util, view_obj + 0x158u, tbl);
        void (*set_vis)(u32, u32, u32) = (void (*)(u32, u32, u32))(vb + 0x8CD790u + 1u);
        u32 nslots = g_lv.num_slots;
        for (u32 i = 0; i < NUM_SLOTS; i++) set_vis(view_obj, i, (i < nslots) ? 1u : 0u);
#ifdef ZVC_LCD_ICONS
        lut_icons(view_obj, 0);
#endif
        apply_dynamic_look_name(view_obj, g_lv.saved_sel);
        return 1;
    }

    if (action_id == 16u) {
        /* Belt cursor moved -> update belt cursor, refresh center-left label, & switch live preview via zvc_fl4 */
        u32 util = *(volatile u32 *)(view_obj + 0x15Cu);
        u32 belt = *(volatile u32 *)(view_obj + 0x160u);
        if (util && belt) {
            ((void (*)(u32, u32, u32, u32))(vb + 0x18DEE0u))(util, belt, 1u, 0u);
            u32 mid = ((u32 (*)(u32))(vb + 0x18DED4u))(util);

            if (mid >= g_lv.num_slots || apply_selection(mid, g_lv.adjust[mid])) {
                if (mid >= g_lv.num_slots)
                    g_lv.last_error = -22;
                ((void (*)(u32, u32))(vb + 0x18D108u))(util, g_lv.preview_sel);
                ((void (*)(u32, u32))(vb + 0x59C66Fu))(util, belt);
                mid = g_lv.preview_sel;
            } else {
                g_lv.preview_error = refresh_preview(view_obj, g_lv.sharpness[mid]);
            }
#ifdef ZVC_LCD_ICONS
            if (lut_icons_pending)
                lut_icons(view_obj, 0);
#endif
            ((void (*)(u32, u32))(vb + 0x8CC475u))(view_obj, 0u);
            apply_dynamic_look_name(view_obj, mid);
            g_lv.preview_sel = mid;
            g_lv.adj_page = 0u;
            *(volatile u32 *)(view_obj + 0x170u) = 0u;
            render_adjustments(view_obj, 0u);
        }
        return 1;
    }

    if (action_id == 5u) {
        if (g_lv.preview_sel == 0u) return 1;
        u32 slot = g_lv.adj_page;
        if (slot < STRENGTH_SLOT) slot++;
        g_lv.adj_page = slot;
        *(volatile u32 *)(view_obj + 0x170u) = (slot <= 3u) ? slot : 3u;
        render_adjustments(view_obj, slot);
        return 1;
    }

    if (action_id == 6u) {
        u32 slot = g_lv.adj_page;
        if (slot > 0u) slot--;
        g_lv.adj_page = slot;
        *(volatile u32 *)(view_obj + 0x170u) = (slot <= 3u) ? slot : 3u;
        render_adjustments(view_obj, slot);
        return 1;
    }

    if (action_id == 7u || action_id == 8u || action_id == 11u || action_id == 12u) {
        u32 slot = g_lv.adj_page;
        if (slot == 0u) return 0;
        u32 sel = g_lv.preview_sel;
        if (!sel || sel >= g_lv.num_slots)
            return 1;
        int delta = action_id == 7u || action_id == 12u ? 1 : -1;
        if (slot == SHARPNESS_SLOT) {
            i32 sharpness = effective_sharpness(view_obj, g_lv.sharpness[sel]) + delta;
            if (zvc_sharpness_valid(sharpness)) {
                g_lv.preview_error = refresh_preview(view_obj, sharpness);
                if (!g_lv.preview_error)
                    g_lv.sharpness[sel] = (int8_t)sharpness;
            }
            render_adjustments(view_obj, slot);
            return 1;
        }
        ZvcLookAdjust next = g_lv.adjust[sel];
        int8_t *value = slot == 1u ? &next.contrast :
                        slot == 2u ? &next.highlights :
                        slot == 3u ? &next.shadows :
                        slot == 4u ? (int8_t *)&next.fade :
                        slot == 5u ? &next.saturation :
                                     (int8_t *)&next.strength10;
        int lo = slot == STRENGTH_SLOT ? 1 : slot == 4u ? 0 : -9;
        int hi = slot == STRENGTH_SLOT ? 10 : 9;
        int v = *value + delta;
        if (v >= lo && v <= hi) {
            *value = (int8_t)v;
            if (!apply_selection(sel, next)) {
                g_lv.adjust[sel] = next;
                g_lv.preview_error = refresh_preview(view_obj, g_lv.sharpness[sel]);
            }
        }
        render_adjustments(view_obj, slot);
        return 1;
    }

    if (action_id == 1u || action_id == 13u || action_id == 14u || action_id == 18u) {
        int save = action_id != 13u;
        if (save) {
            if (commit_preview()) {
                render_adjustments(view_obj, g_lv.adj_page);
                return 1;
            }
        } else {
            if (restore_committed(view_obj, 0)) {
                render_adjustments(view_obj, g_lv.adj_page);
                return 1;
            }
        }
        g_lv.confirmed = save ? 1u : 2u;
        ((void (*)(u32, u32))(vb + 0x188D48u))(view_obj, 0x21u);
        return 1;
    }

    /* Other actions retain the stock handler. */
    return 0;
}

/* Called from ViewCreativeStyle::styleToMenuId hook (0x8CC110).
 * Returns >= 0 (visible menu ID) when active to decouple initial cursor from
 * stock Creative Style; returns -1 when inactive so stock runs untouched. */
i32 lv_on_cursor(u32 view_obj) {
    if (!lv_view_base || view_obj < 0x10000u || (view_obj & 3u))
        return -1;
    if (g_lv.active >= LV_OPENING)
        g_lv.active = LV_ACTIVE;
    if (g_lv.active != LV_ACTIVE)
        return -1;
    u32 vb = *(volatile u32 *)&lv_view_base;
    u32 util = *(volatile u32 *)(view_obj + 0x15Cu);
    if (util >= 0x10000u && !(util & 3u)) {
        ((void (*)(u32, u32))(vb + 0x18D108u))(util, 0x61u);
    }
    return lcd_editor.active ? lcd_editor.draft.active :
           (i32)(g_lv.saved_sel < g_lv.num_slots ? g_lv.saved_sel : 0);
}

/* Called after stock ViewCreativeStyle::Transition (0x8CD4F0) returns.
 * Delete / ? (event 7 in State 1) transitions to State 2 (blank In-Camera Guide),
 * which destroys State 1 widgets without calling Exit and crashes on OK.
 * Block State 2 whenever Custom LUT or Custom LCD Calibration owns the view;
 * in Custom LUT map it to Action 1 (Save & Exit) matching stock C1 behavior,
 * and in Custom LCD Calibration swallow it without exiting. */
void lv_on_transition(u32 view_obj, u32 *out_next_state, u32 *out_action, u32 prev_state) {
    if (!lv_view_base || view_obj < 0x10000u || (view_obj & 3u) || !out_next_state)
        return;
    if (g_lv.active == LV_IDLE)
        return;
    if (prev_state != 2u && *out_next_state == 2u) {
        ZVC_FLIGHT("LV_TRN", view_obj, *out_next_state, out_action ? *out_action : 0u, lcd_editor.active);
        *out_next_state = prev_state;
        if (g_lv.active == LV_ACTIVE && !lcd_editor.active && out_action)
            *out_action = 1u;
    }
}

/* Called from ViewCreativeStyle::Exit hook (0x8CD3F0). */
void lv_on_exit(u32 view_obj) {
    if (!lv_view_base || view_obj < 0x10000u || (view_obj & 3u))
        return;
    ZVC_FLIGHT("LV_EXT", view_obj, g_lv.active, lcd_editor.active, g_lv.confirmed);
    if (g_lv.active != LV_ACTIVE) return;

    /* S1 can close the view without an Action. If saving fails after
     * the view is already closing, discard the session's edits. */
    if (lcd_editor.active) {
        if (!g_lv.confirmed) {
            zvc_lcd_stop_preview();
            lcd_ui(LCD_UI_BACKLIGHT, view_obj, 1);
            if (zvc_lcd_commit(&lcd_editor.draft))
                zvc_lcd_refresh();
        }
        lcd_ui(LCD_UI_RESTORE, view_obj, g_lv.confirmed == 1u);
        lcd_editor.active = 0;
        lcd_editor.icons_pending = 0;
        zvc_lcd_set_editing(0);
    } else {
#ifdef ZVC_LCD_ICONS
        lut_icons(view_obj, 1);
#endif
        if (!g_lv.confirmed && commit_preview()) {
            i32 error = g_lv.last_error;
            restore_committed(view_obj, 1);
            g_lv.last_error = error;
        }
    }
    if (lut_title.label) {
        if (*(const u32 *)(lut_title.label + 0x164u) != lut_title.size[0])
            ((void (*)(u32, u32, u32))(zvc_ui_binding.libobj_base + 0x1161F1u))(lut_title.label, lut_title.size[0], lut_title.size[1]);
        if (lut_title.resid != 0xFFFFFFFFu)
            ((void (*)(u32, u32))(zvc_ui_binding.libobj_base + 0x1157D3u))(lut_title.label, lut_title.resid);
        lut_title.label = 0;
    }
    restore_strength_widget();
    restore_names_stock();
    g_lv.active = LV_IDLE;
    g_lv.confirmed = 0u;
}
