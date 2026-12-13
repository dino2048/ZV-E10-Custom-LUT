/* Shared renderer for the built-in fallback and the hot-loaded UI image. */
#include "lcd_ui.h"
#include "zvc_lang.h"
#include "../zvc_boot/look_bundle.h"

#define WID_BOX0 0x6C1AE279u
#define WID_BOX1 0xBF331BAAu
#define WID_BOX2 0xC25939DAu
#define WID_BOX3 0xA52216B1u
#define WID_BOX4 0xCE1DDAAFu
#define WID_BOX5 0x278A4743u
#define WID_BOX_ICON 0x33540D88u
#define WID_BG_FRAME1 0x3E08B7C1u
#define WID_BG_FRAME2 0x654CB9E6u
#define WID_ADJ_LBL 0xF317DD02u
#define WID_VIEW_TITLE 0xF3F34818u
#define WID_NAME_LBL 0xB93B403Bu
#define WID_NAME_LBL2 0x01AB1A80u
#define lv_view_base (host->view_base)
#define lv_fn_label_set_text_direct (host->libobj_base + 0x11573Fu)
#define lv_fn_set_disp (host->libobj_base + 0x16239Du)
#define lv_fn_set_pos (host->libobj_base + 0x613711u)
#define lv_fn_set_scale (host->libobj_base + 0x613765u)
#define LABEL_RESID ((u32 (*)(u32))(host->libobj_base + 0x115723u))
#define LABEL_SET_RESID ((widget_int_fn)(host->libobj_base + 0x116575u))
#define LABEL_ALIGN ((widget_int_fn)(lv_fn_label_set_text_direct + 0x6Eu))
#define LABEL_FONT_STYLE ((widget_int_fn)(lv_fn_label_set_text_direct + 0x94u))
#define LABEL_FONT_SIZE ((widget_int_fn)(lv_fn_label_set_text_direct + 0xBAu))
#define LABEL_SIZE ((widget_size_fn)(lv_fn_label_set_text_direct + 0xAB2u))
#define ICON_IMAGE ((widget_image_fn)(host->libobj_base + 0x12EB41u))
#define ICON_RESID(widget) (*(const u32 *)((widget) + 0x210u))
#define UPPER_ARROW_RESID 0x0205C00Eu
#define WIDGET_ALPHA ((widget_int_fn)(lv_fn_set_pos + 0x1Cu))
#define VALUE_WIDTH 124.0f
#define BOX_WIDTH 118.0f
#define BOX_HEIGHT 56.0f
#define TILE_SCALE 0.75f
#define VALUE_HEIGHT 48.0f
#define STOCK_FRAME_Y 12.0f
#define STOCK_UPPER_Y 0.0f
#define STOCK_LOWER_Y 56.0f
#define COMBO_LABEL 0x878u
#define COMBO_UP 0xc10u
#define COMBO_DOWN 0xe30u
#define COMBO_FRAME 0x1050u

typedef void (*widget_pos_fn)(u32, const u32 *);
typedef void (*widget_int_fn)(u32, u32);
typedef void (*widget_size_fn)(u32, u32, u32);
typedef void (*widget_image_fn)(u32, u32, int);

enum { LCD_TILE_COUNT = 6, LCD_FIRST_PAGE_AXES = 5 };
typedef struct {
    u32 widget, pos[5][2], scale[2], size[2], box_size[2], resid, up_resid;
    uint8_t auto_line, icon_alpha, visible, up_alpha;
    char number[9];
} LcdTile;
typedef struct {
    u32 widget, label, resid, size[2];
    uint8_t visible;
} LcdCaption;

typedef struct {
    LcdTile tiles[LCD_TILE_COUNT];
    unsigned page, focus;
    uint32_t binding_status;
    u32 row_y, value_y;
    u32 hidden[3], visible[3];
    LcdCaption title, brightness, hint, pager;
    u32 pager_pos[2], pager_scale[2], pager_inner[2];
    u32 pager_style, pager_font, pager_align;
    unsigned pager_page;
    uint8_t backlight_ready, saved_level, previewed_level;
} LcdUiState;
_Static_assert(sizeof(LcdUiState) <= LCD_UI_STATE_BYTES, "LCD UI state fits host storage");

static u32 strength_label_id(u32 view)
{
    return *(const u32 *)(view + 0x168u) ? WID_NAME_LBL : WID_NAME_LBL2;
}

static const u32 lcd_pos_fields[] = {0, COMBO_LABEL, COMBO_UP, COMBO_DOWN, COMBO_FRAME};

#define LCD_AUTOLINE ((widget_int_fn)(lv_fn_label_set_text_direct + 0x642u))

typedef union { float number; u32 bits; } LcdFloat;

static u32 float_bits(float number)
{
    return ((LcdFloat){.number = number}).bits;
}

static unsigned lcd_first_axis(unsigned focus)
{
    return focus > LCD_FIRST_PAGE_AXES ? LCD_FIRST_PAGE_AXES : 0;
}

static void lcd_focus_tile(const ZvcLcdUiHost *host, u32 widget, unsigned slot, unsigned selected)
{
    ((widget_int_fn)(lv_view_base + 0x8BFC21u))(widget, 1);
    ((widget_int_fn)(lv_view_base + (slot == 1 || slot == 5 ? 0x8BFB9Du : 0x8BFDB9u)))(widget, selected);
    WIDGET_ALPHA(widget + 0x658, 0);
}

static void lcd_restore_caption(const ZvcLcdUiHost *host, const LcdCaption *caption)
{
    if (!caption->label)
        return;
    if (caption->resid != UINT32_MAX)
        LABEL_SET_RESID(caption->label, caption->resid);
    if (caption->widget)
        ((widget_int_fn)lv_fn_set_disp)(caption->widget, caption->visible);
}

static void lcd_restore_tiles(const ZvcLcdUiHost *host, LcdUiState *state)
{
    widget_pos_fn pos = (widget_pos_fn)lv_fn_set_pos;
    if (state->title.label && *(const u32 *)(state->title.label + 0x164) != state->title.size[0])
        LABEL_SIZE(state->title.label, state->title.size[0], state->title.size[1]);
    lcd_restore_caption(host, &state->title);
    lcd_restore_caption(host, &state->brightness);
    lcd_restore_caption(host, &state->hint);
    if (state->pager.label) {
        u32 label = state->pager.label;
        pos(state->pager.widget, state->pager_pos);
        ((widget_pos_fn)lv_fn_set_scale)(state->pager.widget, state->pager_scale);
        pos(label, state->pager_inner);
        LABEL_FONT_STYLE(label, state->pager_style);
        LABEL_FONT_SIZE(label, state->pager_font);
        LABEL_ALIGN(label, state->pager_align);
        LABEL_SIZE(label, state->pager.size[0], state->pager.size[1]);
        lcd_restore_caption(host, &state->pager);
    }
    widget_size_fn icon_size = (widget_size_fn)(lv_view_base + 0x18963Cu);
    for (unsigned i = 0; i < LCD_TILE_COUNT; ++i) {
        LcdTile *tile = &state->tiles[i];
        u32 widget = tile->widget;
        if (!widget)
            continue;
        if (i < LCD_FIRST_PAGE_AXES) {
            lcd_focus_tile(host, widget, i, 0);
            for (unsigned k = 0; k < sizeof(lcd_pos_fields) / sizeof(*lcd_pos_fields); ++k)
                pos(widget + lcd_pos_fields[k], tile->pos[k]);
            WIDGET_ALPHA(widget + 0x658, tile->icon_alpha);
            u32 up = widget + COMBO_UP;
            if (tile->up_resid != UINT32_MAX && ICON_RESID(up) != tile->up_resid)
                ICON_IMAGE(up, tile->up_resid, 0);
            WIDGET_ALPHA(up, tile->up_alpha);
            ((widget_pos_fn)lv_fn_set_scale)(widget, tile->scale);
            u32 label = widget + COMBO_LABEL;
            if (*(const uint8_t *)(label + 0x2cc) != tile->auto_line)
                LCD_AUTOLINE(label, tile->auto_line);
            LABEL_SIZE(label, tile->size[0], tile->size[1]);
            icon_size(widget + COMBO_FRAME, tile->box_size[0], tile->box_size[1]);
            if (tile->resid != UINT32_MAX)
                LABEL_SET_RESID(label, tile->resid);
        }
        ((widget_int_fn)lv_fn_set_disp)(widget, tile->visible);
    }
    for (unsigned i = 0; i < sizeof(state->hidden) / sizeof(*state->hidden); ++i)
        if (state->hidden[i])
            ((widget_int_fn)lv_fn_set_disp)(state->hidden[i], state->visible[i]);
}

static void lcd_sync_arrows(const ZvcLcdUiHost *host, u32 widget, unsigned axis, int value)
{
    widget_int_fn mode = (widget_int_fn)(lv_view_base + 0x18E24Cu);
    u32 up = widget + COMBO_UP;
    u32 down = widget + COMBO_DOWN;
    if (value < 30) {
        /* Native focus can leave a transparent resource in an enabled
         * arrow, for example when the original Combo mode is upper limit. */
        u32 resid = ICON_RESID(up);
        const u32 *size = (const u32 *)(up + 0x88);
        float width = ((LcdFloat){.bits = size[0]}).number;
        float height = ((LcdFloat){.bits = size[1]}).number;
        if (resid != UPPER_ARROW_RESID)
            ICON_IMAGE(up, UPPER_ARROW_RESID, 0);
        if (width <= 1.0f || height <= 1.0f) {
            /* Same normal arrow dimensions read by the native focus path. */
            const uint16_t *native = (const uint16_t *)(widget + 0x1270);
            if (native[0] > 1 && native[0] <= 64 && native[1] > 1 && native[1] <= 64) {
                widget_size_fn icon_size = (widget_size_fn)(lv_view_base + 0x18963Cu);
                icon_size(up, float_bits((float)native[0]), float_bits((float)native[1]));
            }
        }
        if (*(const uint8_t *)(up + 0x6f) != 255)
            WIDGET_ALPHA(up, 255);
    }
    mode(up, value < 30 ? 2 : 3);
    mode(down, value > -30 ? 2 : 3);
}

static void lcd_tile_value(const ZvcLcdUiHost *host, LcdUiState *state, const ZvcLcdUiFrame *frame, unsigned axis, int arrows)
{
    static const char tags[][4] = {"TMP", "TNT", "SAT", "CON", "GAM", "R", "G", "B"};
    unsigned slot = axis - lcd_first_axis(frame->focus);
    LcdTile *tile = &state->tiles[slot];
    if (!tile->widget)
        return;
    int value = frame->values[axis];
    unsigned magnitude = value < 0 ? -value : value;
    char *out = tile->number;
    const char *tag = tags[axis];
    while (*tag)
        *out++ = *tag++;
    *out++ = ' ';
    *out++ = value < 0 ? '-' : '+';
    unsigned tens = 0;
    while (magnitude >= 10) {
        magnitude -= 10;
        ++tens;
    }
    *out++ = '0' + tens;
    *out++ = '0' + magnitude;
    *out = 0;
    u32 label = tile->widget + COMBO_LABEL;
    ((void (*)(u32, const char *))lv_fn_label_set_text_direct)(label, tile->number);
    if (arrows && frame->focus == axis + 1)
        lcd_sync_arrows(host, tile->widget, axis, value);
}

/* Vector2 returns through r0, with Widget* in r1 and the input vector in r2. */
typedef void (*widget_world_fn)(u32 *, u32, const u32 *);
typedef u32 (*widget_link_fn)(u32);

static u32 lcd_find_title(const ZvcLcdUiHost *host, u32 name, u32 reference)
{
    widget_link_fn parent = (widget_link_fn)(host->libobj_base + 0x613A2Du);
    widget_link_fn child = (widget_link_fn)(host->libobj_base + 0x613A9Du);
    widget_link_fn next = (widget_link_fn)(host->libobj_base + 0x613A6Du);
    widget_link_fn visible = (widget_link_fn)(host->libobj_base + 0x6278C5u);
    widget_world_fn project = (widget_world_fn)(host->libobj_base + 0x61359Du);
    const u32 origin[2] = {0, 0};
    u32 root = name;
    for (unsigned i = 0; i < 6; ++i) {
        u32 upper = parent(root);
        if (!upper || upper == root)
            break;
        root = upper;
    }

    /* Match the actual Custom title resource and GEN_Label type. The
     * Creative Style detail labels also have title-like widget IDs. */
    u32 pending[12];
    unsigned depth = 0;
    u32 widget = child(root);
    for (unsigned seen = 0; seen < 320 && widget; ++seen) {
        if (*(const u32 *)widget == *(const u32 *)reference && visible(widget + 0x30)) {
            u32 resid = LABEL_RESID(widget);
            if (resid == 0x0204E0DEu || resid == 0x0204E0E7u) {
                u32 xy[2];
                project(xy, widget, origin);
                float x = ((LcdFloat){.bits = xy[0]}).number;
                float y = ((LcdFloat){.bits = xy[1]}).number;
                if (x >= 85.0f && x < 400.0f && y >= 0.0f && y < 105.0f)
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

static void lcd_save_caption(const ZvcLcdUiHost *host, LcdCaption *caption, u32 widget, u32 label)
{
    caption->widget = widget;
    caption->label = label;
    caption->visible = widget ? *(const uint8_t *)(widget + 0x15c) : 0;
    caption->resid = LABEL_RESID(label);
    zvc_copy(caption->size, (const void *)(label + 0x164), 8);
}

static void lcd_labels(const ZvcLcdUiHost *host, LcdUiState *state, const ZvcLcdUiFrame *frame)
{
    u32 (*get)(u32, u32) = (void *)(lv_view_base + 0x186DB0u);
    u32 (*cast)(u32) = (void *)(lv_view_base + 0x18DB58u);
    void (*text)(u32, const char *) = (void *)lv_fn_label_set_text_direct;
    widget_int_fn show = (widget_int_fn)lv_fn_set_disp;
    if (!state->brightness.label) {
        u32 spare = strength_label_id(frame->view);
        u32 name = cast(get(frame->view, spare == WID_NAME_LBL ? WID_NAME_LBL2 : WID_NAME_LBL));
        if (name)
            lcd_save_caption(host, &state->brightness, name, name + 0x1d8u);
    }
    if (!state->hint.label) {
        u32 hint = cast(get(frame->view, WID_ADJ_LBL));
        if (hint)
            lcd_save_caption(host, &state->hint, hint, hint + 0x1d8u);
    }
    if (!state->title.label) {
        u32 title = state->brightness.widget ?
                    lcd_find_title(host, state->brightness.widget, state->brightness.label) : 0;
        if (title) {
            lcd_save_caption(host, &state->title, 0, title);
            float width = ((LcdFloat){.bits = state->title.size[0]}).number;
            if (width > 0.0f && width < 256.0f)
                LABEL_SIZE(title, float_bits(256.0f), state->title.size[1]);
        } else {
            u32 fallback = cast(get(frame->view, WID_VIEW_TITLE));
            if (fallback)
                lcd_save_caption(host, &state->title, 0, fallback + 0x1d8u);
        }
    }
    if (state->title.label)
        text(state->title.label, host->lang(ZVC_TXT_LCD_EDIT));
    if (state->brightness.label) {
        const char *level = host->lang(ZVC_TXT_LCD_MINUS2 + frame->level);
        text(state->brightness.label, level);
        show(state->brightness.widget, 1);
    }
    if (state->hint.label) {
        if (frame->focus)
            text(state->hint.label, host->lang(ZVC_TXT_LCD_TEMPERATURE + frame->focus - 1));
        show(state->hint.widget, frame->focus != 0);
    }
}

static void lcd_draw_pager(const ZvcLcdUiHost *host, LcdUiState *state, u32 view)
{
    if (!state->page)
        return;
    if (!state->pager.widget) {
        u32 (*get)(u32, u32) = (void *)(lv_view_base + 0x186DB0u);
        u32 (*cast)(u32) = (void *)(lv_view_base + 0x18DB58u);
        u32 raw = get(view, strength_label_id(view));
        u32 widget = raw ? cast(raw) : 0;
        if (!widget || widget == state->brightness.widget || widget == state->hint.widget)
            return;
        u32 label = widget + 0x1d8u;
        lcd_save_caption(host, &state->pager, widget, label);
        zvc_copy(state->pager_pos, (const void *)(widget + 0x4c), 8);
        zvc_copy(state->pager_scale, (const void *)(widget + 0x54), 8);
        zvc_copy(state->pager_inner, (const void *)(label + 0x4c), 8);
        state->pager_font = *(const u32 *)(label + 0x2b8);
        state->pager_style = *(const u32 *)(label + 0x2bc);
        state->pager_align = *(const u32 *)(label + 0x2c0);
        if (state->pager_style != UINT32_MAX)
            LABEL_FONT_STYLE(label, 0x02066026u);
        if (state->pager_font != UINT32_MAX)
            LABEL_FONT_SIZE(label, 0x0207a00eu);
        if (state->pager_align != UINT32_MAX)
            LABEL_ALIGN(label, 0x0207a000u);
        const u32 scale[] = {float_bits(TILE_SCALE), float_bits(TILE_SCALE)};
        const u32 inner[] = {0, state->value_y};
        ((widget_pos_fn)lv_fn_set_scale)(widget, scale);
        ((widget_pos_fn)lv_fn_set_pos)(label, inner);
        LABEL_SIZE(label, float_bits(22.0f), float_bits(VALUE_HEIGHT));
    }
    if (state->pager_page != state->page) {
        const u32 outer[] = {float_bits(state->page == 1 ? 623.0f : 127.0f), state->row_y};
        ((widget_pos_fn)lv_fn_set_pos)(state->pager.widget, outer);
        ((void (*)(u32, const char *))lv_fn_label_set_text_direct)(state->pager.label,
                                                                  state->page == 1 ? ">" : "<");
        state->pager_page = state->page;
    }
    ((widget_int_fn)lv_fn_set_disp)(state->pager.widget, 1);
}

#ifndef ZVC_LCD_ICONS
static void lcd_world_rect(widget_world_fn project, u32 widget, u32 out[4])
{
    const u32 origin[2] = {0, 0};
    const u32 *size = (const u32 *)(widget + 0x88);
    u32 corner[2];
    project(out, widget, origin);
    project(corner, widget, size);
    for (unsigned i = 0; i < 2; ++i)
        out[i + 2] = float_bits(((LcdFloat){.bits = corner[i]}).number -
                                ((LcdFloat){.bits = out[i]}).number);
}

static void lcd_log_page(const ZvcLcdUiHost *host, const LcdUiState *state,
                         u32 first, unsigned count)
{
    const u32 page[] = {state->page, first, count};
    host->log("lcd page number first_axis count", page, 3);
    widget_world_fn project = (widget_world_fn)(host->libobj_base + 0x61359Du);
    for (unsigned i = 0; i < count; ++i) {
        u32 widget = state->tiles[i].widget;
        if (!widget)
            continue;
        u32 bounds[9];
        bounds[0] = first + i;
        lcd_world_rect(project, widget + COMBO_LABEL, bounds + 1);
        lcd_world_rect(project, widget + COMBO_FRAME, bounds + 5);
        host->log("lcd cell axis label_xywh box_xywh", bounds, 9);
    }
}

#endif

typedef u32 (*layout_widget_fn)(u32, u32, u32, u32 *);
typedef u32 (*combo_cast_fn)(u32);

static u32 lcd_combo_in_layouts(const ZvcLcdUiHost *host, u32 view, u32 id,
                                u32 hint, combo_cast_fn cast)
{
    /* ViewBase::getWidget rejects duplicate IDs across its six layout slots. */
    layout_widget_fn get = (layout_widget_fn)(host->libobj_base + 0x5F05AFu);
    const u32 *layouts = (const u32 *)(view + 0x80);
    u32 layouter = *(const u32 *)(view + 0x74);
    u32 unique = 0, visible = 0;
    unsigned matches = 0, shown = 0;
    if (!layouter)
        return 0;
    for (unsigned i = 0; i < 6; ++i) {
        u32 layout = layouts[i];
        if (!layout || layout == 0x35CC4D2Eu)
            continue;
        u32 error = 0;
        u32 raw = get(layouter, layout, id, &error);
        u32 widget = raw ? cast(raw) : 0;
        if (!widget)
            continue;
        if (hint && get(layouter, layout, WID_ADJ_LBL, &error) == hint)
            return widget;
        if (widget == unique || widget == visible)
            continue;
        unique = widget;
        ++matches;
        if (*(const uint8_t *)(widget + 0x15c)) {
            visible = widget;
            ++shown;
        }
    }
    return shown == 1 ? visible : matches == 1 ? unique : 0;
}

static int lcd_prepare_tiles(const ZvcLcdUiHost *host, LcdUiState *state, u32 view)
{
    u32 (*get)(u32, u32) = (void *)(lv_view_base + 0x186DB0u);
    combo_cast_fn cast = (combo_cast_fn)(lv_view_base + 0x8BFE3Du);
    widget_int_fn show = (widget_int_fn)lv_fn_set_disp;
    widget_pos_fn pos = (widget_pos_fn)lv_fn_set_pos;
    widget_size_fn icon_size = (widget_size_fn)(lv_view_base + 0x18963Cu);
    const u32 ids[LCD_TILE_COUNT] = {WID_BOX4, WID_BOX5, WID_BOX1, WID_BOX0, WID_BOX3, WID_BOX2};
    const u32 scale[] = {float_bits(TILE_SCALE), float_bits(TILE_SCALE)};
    u32 widgets[LCD_TILE_COUNT], raw_mask = 0, cast_mask = 0, bound_mask = 0;
    u32 hint = get(view, WID_ADJ_LBL);
    for (unsigned i = 0; i < LCD_TILE_COUNT; ++i) {
        u32 raw = get(view, ids[i]);
        u32 widget = raw ? cast(raw) : 0;
        if (raw)
            raw_mask |= 1u << i;
        if (widget)
            cast_mask |= 1u << i;
        else
            widget = lcd_combo_in_layouts(host, view, ids[i], hint, cast);
        widgets[i] = widget;
        if (widget)
            bound_mask |= 1u << i;
    }
    u32 signature = (1u << 18) | raw_mask | (cast_mask << 6) | (bound_mask << 12);
    if (signature != state->binding_status) {
        const u32 masks[] = {raw_mask, cast_mask, bound_mask};
        state->binding_status = signature;
        host->log("lcd combo masks raw cast bound", masks, 3);
    }
    const u32 required = (1u << LCD_FIRST_PAGE_AXES) - 1;
    if ((bound_mask & required) != required)
        return 0;

    static const u32 hide[] = {WID_BOX_ICON, WID_BG_FRAME1, WID_BG_FRAME2};
    for (unsigned i = 0; i < sizeof(hide) / sizeof(*hide); ++i) {
        u32 widget = get(view, hide[i]);
        if (!widget)
            continue;
        state->hidden[i] = widget;
        state->visible[i] = *(const uint8_t *)(widget + 0x15c);
        show(widget, 0);
    }

    u32 anchor = widgets[4];
    u32 y = anchor ? *(const u32 *)(anchor + 0x50) : float_bits(352.0f);
    /* Use the original row anchor and focus-frame inset before moving the
     * Combo widgets. Keep the 48-unit label centered in the 56-unit frame. */
    float frame_y = ((LcdFloat){.bits = *(const u32 *)(widgets[0] + COMBO_FRAME + 0x50)}).number;
    if (!(frame_y >= 0.0f && frame_y <= 24.0f))
        frame_y = STOCK_FRAME_Y;
    state->row_y = y;
    state->value_y = float_bits(frame_y + (BOX_HEIGHT - VALUE_HEIGHT) * 0.5f);
    for (unsigned i = 0; i < LCD_TILE_COUNT; ++i) {
        LcdTile *tile = &state->tiles[i];
        tile->widget = widgets[i];
        if (!tile->widget)
            continue;

        u32 widget = tile->widget;
        tile->visible = *(const uint8_t *)(widget + 0x15c);
        if (i == LCD_FIRST_PAGE_AXES) {
            show(widget, 0);
            continue;
        }
        u32 label = widget + COMBO_LABEL;
        u32 box = widget + COMBO_FRAME;
        for (unsigned k = 0; k < sizeof(lcd_pos_fields) / sizeof(*lcd_pos_fields); ++k)
            zvc_copy(tile->pos[k], (const void *)(widget + lcd_pos_fields[k] + 0x4c), 8);
        zvc_copy(tile->scale, (const void *)(widget + 0x54), 8);
        zvc_copy(tile->size, (const void *)(label + 0x164), 8);
        zvc_copy(tile->box_size, (const void *)(box + 0x88), 8);
        tile->resid = LABEL_RESID(label);
        tile->auto_line = *(const uint8_t *)(label + 0x2cc);
        tile->icon_alpha = *(const uint8_t *)(widget + 0x658 + 0x6f);
        tile->up_resid = ICON_RESID(widget + COMBO_UP);
        tile->up_alpha = *(const uint8_t *)(widget + COMBO_UP + 0x6f);

        /* Both pages use these same physical columns and native label fonts. */
        float inset = i == 2 || i == 3 ? 29.0f : 5.0f;
        u32 arrow = float_bits(inset + VALUE_WIDTH * 0.5f);
        const u32 outer[] = {float_bits(145.0f + 96.0f * i - inset * TILE_SCALE), y};
        const u32 value[] = {float_bits(inset), state->value_y};
        const u32 upper[] = {arrow, float_bits(STOCK_UPPER_Y)};
        const u32 lower[] = {arrow, float_bits(STOCK_LOWER_Y)};
        const u32 box_pos[] = {float_bits(inset + (VALUE_WIDTH - BOX_WIDTH) * 0.5f), float_bits(frame_y)};
        ((widget_pos_fn)lv_fn_set_scale)(widget, scale);
        pos(widget, outer);
        pos(label, value);
        pos(widget + COMBO_UP, upper);
        pos(widget + COMBO_DOWN, lower);
        pos(box, box_pos);
        if (tile->auto_line)
            LCD_AUTOLINE(label, 0);
        LABEL_SIZE(label, float_bits(VALUE_WIDTH), float_bits(VALUE_HEIGHT));
        icon_size(box, float_bits(BOX_WIDTH), float_bits(BOX_HEIGHT));
    }
    return 1;
}

static void lcd_layout(const ZvcLcdUiHost *host, LcdUiState *state, const ZvcLcdUiFrame *frame,
                       unsigned force_refresh)
{
    unsigned first = lcd_first_axis(frame->focus);
    unsigned page = first ? 2 : 1;
    if (state->page != page || force_refresh) {
        if (!state->page && !lcd_prepare_tiles(host, state, frame->view))
            return;
        state->page = page;
        state->focus = frame->focus;
        unsigned count = first ? ZVC_LCD_CONTROLS - first : LCD_FIRST_PAGE_AXES;
        widget_int_fn show = (widget_int_fn)lv_fn_set_disp;
        for (unsigned i = 0; i < LCD_FIRST_PAGE_AXES; ++i) {
            u32 widget = state->tiles[i].widget;
            if (!widget)
                continue;
            show(widget, i < count);
            if (i < count) {
                lcd_focus_tile(host, widget, i, first + i + 1 == frame->focus);
                lcd_tile_value(host, state, frame, first + i, 1);
            }
        }
#ifndef ZVC_LCD_ICONS
        lcd_log_page(host, state, first, count);
#endif
        return;
    }

    if (state->focus == frame->focus)
        return;
    if (state->focus) {
        unsigned slot = state->focus - 1 - first;
        if (state->tiles[slot].widget)
            lcd_focus_tile(host, state->tiles[slot].widget, slot, 0);
    }
    state->focus = frame->focus;
    if (frame->focus) {
        unsigned slot = frame->focus - 1 - first;
        if (state->tiles[slot].widget) {
            lcd_focus_tile(host, state->tiles[slot].widget, slot, 1);
            lcd_tile_value(host, state, frame, frame->focus - 1, 1);
        }
    }
}

static void lcd_req_model_exec(const ZvcLcdUiHost *host, u32 view, u32 exec, u32 pkey, u32 val)
{
    u32 base = host->view_base;
    void *(*op_new)(u32) = (void *)(base + 0x186ca8u);
    void (*pl_ctor)(void *, u32) = (void *)(base + 0x18c020u);
    void (*param_ctor)(void *, u32) = (void *)(base + 0x190b09u);
    void (*pl_add)(void *, u32, void *) = (void *)(base + 0x18b500u);
    void (*req_exec)(u32, int, u32, void *) = (void *)(base + 0x18a4dcu);
    void *pl = op_new(20u);
    if (!pl)
        return;
    pl_ctor(pl, 0u);
    void *pb = op_new(20u);
    if (!pb) {
        ((void (*)(void *))(base + 0x18b880u))(pl);
        return;
    }
    param_ctor(pb, val);
    pl_add(pl, pkey, pb);
    req_exec(view, 6, exec, pl);
}

static void lcd_preview_backlight(const ZvcLcdUiHost *host, u32 view, unsigned level)
{
    if (level >= 5u) {
        lcd_req_model_exec(host, view, 18u, 0x12006010u, 0u);
        lcd_req_model_exec(host, view, 44u, 0x12006010u, 1u);
    } else {
        lcd_req_model_exec(host, view, 18u, 0x12006010u, 0u);
        lcd_req_model_exec(host, view, 44u, 0x12006010u, 0u);
        lcd_req_model_exec(host, view, 17u, 0x12006011u, level);
    }
}

__attribute__((section(".text.lcd_ui_entry")))
void zvc_lcd_ui_render(const ZvcLcdUiHost *host, void *storage, const ZvcLcdUiFrame *frame,
                       unsigned operation, unsigned argument)
{
    LcdUiState *state = storage;
    if (host->abi != LCD_UI_ABI || host->bytes != sizeof(*host))
        return;
    switch (operation) {
    case LCD_UI_LAYOUT:
        if (!state->backlight_ready) {
            unsigned cur = host->current_level();
            state->saved_level = (uint8_t)(cur < ZVC_LCD_LEVELS ? cur : frame->level);
            state->previewed_level = state->saved_level;
            state->backlight_ready = 1;
        }
        if (frame->level < ZVC_LCD_LEVELS && frame->level != state->previewed_level) {
            lcd_preview_backlight(host, frame->view, frame->level);
            state->previewed_level = (uint8_t)frame->level;
        }
        lcd_layout(host, state, frame, 1);
        break;
    case LCD_UI_FOCUS: lcd_layout(host, state, frame, 0); break;
    case LCD_UI_LABELS:
        lcd_labels(host, state, frame);
        if (!state->page)
            lcd_layout(host, state, frame, 0);
        lcd_draw_pager(host, state, frame->view);
        break;
    case LCD_UI_RESTORE:
        if (!argument && state->backlight_ready && state->previewed_level != state->saved_level) {
            lcd_preview_backlight(host, frame->view, state->saved_level);
            state->previewed_level = state->saved_level;
        }
        lcd_restore_tiles(host, state);
        break;
    case LCD_UI_VALUE:
        if (!state->page) {
            lcd_layout(host, state, frame, 0);
            lcd_draw_pager(host, state, frame->view);
        } else if (frame->focus)
            lcd_tile_value(host, state, frame, frame->focus - 1, argument);
        break;
    }
}
