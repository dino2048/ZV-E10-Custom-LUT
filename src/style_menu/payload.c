/* ZV-E10 custom colour menu payload.
 *
 * Shape follows the native menu model that the 2026-11-23 dry run confirmed:
 *   tab (7th root child) -> page (row list) -> row -> options
 * A value row owns its options as child nodes; pressing OK on the row calls
 * PAS_MenuListTab::openLevel2Popup(row) (hook_enter), the native popup then
 * lists the row's children and calls option->setItemSelected() (slot 46),
 * which is where we capture the choice.
 *
 * The blob lives in a read-only RX mapping of viewUnified2; every hook entry
 * first mprotects the page writable because both our payload and the UI write
 * into these fake nodes (selected_idx / s24).
 */
typedef unsigned int u32;
typedef int i32;
typedef unsigned char u8;

/* ---- minimal display-verification patches (2026-11-24) --------------------
 * Each is independent and compiled in only when its macro is defined, so a
 * build contains exactly one behavioural change and a failure has one cause.
 *
 * PATCH_C  f_int_prop: the row answers int property 11 = 2 ("value item").
 *          Native row loop 0x862320 then takes the value text from the
 *          current child's resid property 0 (the selected option name) and
 *          writes btn+0xB60. Without it the value stays at the default
 *          0x0204E003 (blank).
 *
 * PATCH_A  f_resid_prop: the page node answers resid property 0 with NAME_TAB.
 *          0x8625C0 resolves the tab heading as
 *          root->curChild()->curChild()->getResidProperty(0) and sets
 *          GEN_Label menu+0x5470; our page node answered nothing, so the
 *          heading fell back to the default 0x0204E003 (blank).
 *
 * PATCH_B  f_resid_prop: the tab node STOPS answering resid property 2.
 *          The per-tab second GEN_Icon at menu+0x1A7C+i*0x220 takes its image
 *          from that property and the native tabs leave it unanswered, so all
 *          of them use the default image 0x0205C6BD. We were returning a
 *          string resource id (0x0204E959), which cannot be loaded as an
 *          image, so the 7th cell had no backdrop/frame.
 *
 * PATCH_D  builds on PATCH_C. Two problems showed up on the camera:
 *          (1) pressing OK changed the preview immediately but the value text
 *              only refreshed when the page was redrawn, and
 *          (2) after several page switches the text and the preview disagreed.
 *          Fix 1: write the value label directly (menu+0x9EB0 = row 0 button
 *          +0xB60) with GEN_Label::setText from inside the OK hook, so the
 *          text changes at once. The function pointer is a fixed data word
 *          filled by hotpatch.py (hook_fn_label_set_text).
 *          Fix 2: the row answers getCurrentChild/getCurrentIndex from the
 *          payload's own c->sel instead of node->selected_idx, which the UI
 *          also writes; text and preview therefore always follow one value.
 *          Diagnostics in diag[] record how often the UI called
 *          setItemSelected on options and how far selected_idx drifted.
 * -------------------------------------------------------------------------- */

typedef struct Node {
    void **vtable;
    struct Node **children;
    i32 child_count;
    void *props;            /* for our nodes: the context pointer */
    struct Node *parent;
    u32 layer_depth;
    i32 selected_idx;
    u32 s1c, s20, s24;
} Node;

#define NV 72
#define MAGIC 0x534c5431u   /* "SLT1" */
#define VERSION 2u

/* Language resource ids. Stock 2.02/2.03 UXC leaves slots 2393/2395 (0x0204E959/E95B)
 * empty, so visible labels use stock 0x0204E0DE ("自定义"/"Custom") or setTextDirect
 * in lut_view.c, while 0x0204E959/E95B serve only as unique value-renderer markers. */
#define STOCK_CUSTOM 0x0204E0DEu /* factory: 自定义 / Custom  slot 222  */
#define NAME_TAB 0x0204E959u   /* marker / legacy UXC slot 2393       */
#define NAME_ROW 0x0204E95Bu   /* marker / legacy UXC slot 2395       */
#define NAME_OFF 0x0204E970u   /* factory: 关闭 / Close                */
#define NAME_A   0x0204E9DEu   /* 示范A / Demo A          slot 2526   */
#define NAME_B   0x0204E9E0u   /* 示范B / Demo B          slot 2528   */

typedef struct {
    u32 magic, version;
    Node tab, page, row, options[3];
    Node *page_ptrs[1];
    Node *row_ptrs[1];
    Node *opt_ptrs[3];
    Node *root_children[8];
    Node *orig_root;
    Node **orig_children;
    i32 orig_count;
    void *orig_tab5;
    void *vtable[NV];
    u32 ready;
    u32 sel;                /* 0 off, 1 A, 2 B */
    u32 status;             /* 0 idle, 1 requested, 3 bridge failed */
    u32 err;                /* last menu object seen by hook_enter */
    void *orig_set_selected;/* native slot 46 */
    void *orig_set_by_index;/* native slot 47 */
    void *orig_set_by_srnum;/* native slot 48 */
    u32 cnt[8];             /* vtable call counters: 0 cc 1 child 2 cur_child
                               3 cur_idx 4 int_prop 5 resid_prop 6 set_sel
                               7 enter_hook */
    u32 last_prop;          /* last property id / option index seen */
    u32 last_node;
    u32 prop_hist[32];      /* requests per property id (tab/row/options) */
    u32 text_n;             /* setTextDirect observation: pair count */
    u32 text_pairs[96];     /* {widget, text_ptr} pairs (max 48) */
    u32 pad;
    u32 last_menu;          /* menu object from the last openLevel2Popup call */
    /* PATCH_D diagnostics (append-only, keeps every earlier offset stable):
       0 option setItemSelected calls, 1..3 per-index histogram,
       4 selected_idx != c->sel+1 observations, 5 last label widget,
       6 last value resid written, 7 writes performed. */
    u32 diag[8];
#ifdef ZVC_CATALOG_UI
    u32 sd_enabled;
    Node sd_row, sd_option;
    Node *sd_rows[4], *sd_child[2];
    void (*shortcut_init)(Node *, Node *);
    Node shortcut_row, manage_row, manage_option;
    Node *manage_child[2];
#endif
} Ctx;
#ifdef ZVC_CATALOG_UI
#include "../zvc_boot/zvc_guard.h"
_Static_assert(offsetof(Ctx, sel) == ZVC_DA_SELECTED, "DA selection ABI");
_Static_assert(sizeof(Node) == ZVC_DA_OPTION_STRIDE, "DA node ABI");
_Static_assert(offsetof(Ctx, options) + offsetof(Node, s24) == ZVC_DA_OPTION_STATE, "DA option ABI");
_Static_assert(offsetof(Ctx, row) + offsetof(Node, selected_idx) == ZVC_DA_ROW_SELECTED, "DA row ABI");
#endif


#ifdef PATCH_D
#define D_OPT_N   (c->diag[0])
#define D_OPT_H   (c->diag[1])   /* diag[1..3] */
#define D_DRIFT   (c->diag[4])
#define D_WIDGET  (c->diag[5])
#define D_MENU_MAGIC (c->diag[6])
#define D_WRITES  (c->diag[7])
#define D_MENU_MAGIC_V 0x4D4E5531u  /* "MNU1" */
/* Row 0 of the page; the row button is menu+0x9350 and its value label
 * sits at +0xB60 (confirmed by 0x85D576 in viewUnified2). */
#define ROW0_VALUE_WIDGET(menu) ((u32)(menu) + 0x9EB0u)
/* Filled by hotpatch.py with libobj + GEN_Label::setText (0x116574) + 1. */
extern u32 hook_fn_label_set_text;
#endif

#define CNT(c,i) ((c)->cnt[(i)]++)

__attribute__((used, section(".cold"))) static int f_ret0(void) { return 0; }
__attribute__((used, section(".cold"))) static int f_ret1(void) { return 1; }
__attribute__((used)) static int f_child_count(Node *n, i32 *out) {
    Ctx *c = (Ctx *)n->props; if (c && c->magic == MAGIC) CNT(c, 0);
    *out = n->child_count; return 1;
}
__attribute__((used)) static int f_child(Node *n, i32 idx1, void **out) {
    Ctx *c = (Ctx *)n->props;
    if (c && c->magic == MAGIC) { CNT(c, 1); c->last_prop = (u32)idx1; c->last_node = (u32)n; }
    if (idx1 >= 1 && idx1 <= n->child_count) { *out = n->children[idx1 - 1]; return 1; }
    *out = 0; return 0;
}
__attribute__((used)) static int f_cur_child(Node *n, void **out) {
    Ctx *c = (Ctx *)n->props; if (c && c->magic == MAGIC) CNT(c, 2);
    i32 k = n->selected_idx;
#ifdef PATCH_D
    if (c && c->magic == MAGIC && n == &c->row) {
        i32 want = (c->sel == 0u) ? 1 : 2;
        if (n->selected_idx != want) D_DRIFT++;
        k = want;
    }
#endif
    if (k < 1) k = 1;
    if (k <= n->child_count) { *out = n->children[k - 1]; return 1; }
    *out = 0; return 0;
}
__attribute__((used)) static int f_cur_idx(Node *n, i32 *out) {
    Ctx *c = (Ctx *)n->props; if (c && c->magic == MAGIC) CNT(c, 3);
    i32 k = n->selected_idx;
#ifdef PATCH_D
    if (c && c->magic == MAGIC && n == &c->row) k = (c->sel == 0u) ? 1 : 2;
#endif
    if (k < 1) k = 1;
    *out = k; return 1;
}
__attribute__((section(".cold"))) static int f_is_disabled(Node *n, u8 *out) { (void)n; if (out) *out = 0; return 0; }

static int is_option(Ctx *c, Node *n) {
    return n >= &c->options[0] && n < &c->options[3];
}
static int is_row(Ctx *c, Node *n) { return n == &c->row; }

#if defined(PATCH_D) && !defined(ZVC_CATALOG_UI)
/* Immediate value-label update. GEN_Label::setText compares the requested
 * resid with its cached one (this+0x2DC) and skips redundant work, so calling
 * it on every change is cheap. Must run on the UI thread, which our hooks do.
 * noinline keeps the two call sites from each carrying a copy: the whole
 * payload has to stay below 0x800 because the installed stubs jump there. */
__attribute__((noinline, used, section(".cold"))) static void write_value_label(Ctx *c, u32 idx) {
    u32 fn = *(volatile u32 *)&hook_fn_label_set_text;
    /* last_menu/diag live past the end of the ctx that the previous install
     * wrote, so treat them as valid only after payload_before_enter stamped
     * the magic. Without this an early UI setItemSelected call could try to
     * write through a garbage pointer. */
    if (!fn || idx > 2u || D_MENU_MAGIC != D_MENU_MAGIC_V) return;
    if (c->last_menu < 0x00010000u) return;
    /* Liveness: the menu keeps its root CmnViewSettingNode at +0x186AC.
     * A freed/reused object almost never has a plausible node pointer there.
     * Only the pointer value is checked, so this cannot fault on its own. */
    if (*(volatile u32 *)(c->last_menu + 0x186ACu) < 0x00010000u) return;
    ((int (*)(void *, u32))fn)((void *)(c->last_menu + 0x9EB0u),
        idx == 0 ? NAME_OFF : (idx == 1 ? NAME_A : NAME_B));
    D_WRITES++;
}
#endif

__attribute__((used)) static int f_int_prop(Node *n, i32 prop, i32 *out) {
    Ctx *c = (Ctx *)n->props;
    if (c && c->magic == MAGIC) { CNT(c, 4); c->last_prop = (u32)prop; c->last_node = (u32)n; c->prop_hist[32u - 1u]++; }
    if (prop == 11) {
        /* PATCH_C: a value row is type 2. The framework then reads the value
         * text from the current child (our selected option) instead of
         * leaving the value label at its blank default. */
        *out = 0;
#ifdef PATCH_C
        if (c && c->magic == MAGIC && n == &c->row) *out = 2;
#ifdef ZVC_CATALOG_UI
        if (c && c->magic == MAGIC && (n == &c->sd_row || n == &c->manage_row)) *out = 2;
#endif
#endif
        return 1;
    }
    if (!c || c->magic != MAGIC) return 0;
    if (prop == 12 && (n == &c->row || is_option(c, n)
#ifdef ZVC_CATALOG_UI
        || n == &c->sd_row || n == &c->sd_option || n == &c->manage_row || n == &c->manage_option
#endif
    )) { *out = 0; return 1; }
    if (n == &c->tab && c->orig_tab5) {
        Node *t5 = (Node *)c->orig_tab5;
        int (*fn)(void *, i32, i32 *) = (int (*)(void *, i32, i32 *))t5->vtable[23];
        return fn(t5, prop, out);
    }
    return 0;
}

__attribute__((used)) static int f_resid_prop(Node *n, i32 prop, u32 *out) {
    Ctx *c = (Ctx *)n->props;
    if (!c || c->magic != MAGIC) return 0;
    CNT(c, 5); c->last_prop = (u32)prop; c->last_node = (u32)n;
    c->prop_hist[(u32)prop & 31u]++;
    if (n == &c->tab) {
        if (prop == 0) { *out = STOCK_CUSTOM; return 1; }
#ifndef PATCH_B
        /* PATCH_B drops this branch: property 2 must stay unanswered so the
         * caller keeps its default cell image 0x0205C6BD. */
        if (prop == 2) { *out = STOCK_CUSTOM; return 1; }
#endif
        if ((prop == 29 || prop == 30 || prop == 31) && c->orig_tab5) {
            Node *t5 = (Node *)c->orig_tab5;
            int (*fn)(void *, i32, u32 *) = (int (*)(void *, i32, u32 *))t5->vtable[32];
            return fn(t5, prop, out);
        }
        return 0;
    }
#ifdef PATCH_A
    /* PATCH_A: the tab heading label (menu+0x5470) is set from the page node;
     * answering property 0 gives it a real string resource. */
    if (n == &c->page && prop == 0) { *out = STOCK_CUSTOM; return 1; }
#endif
#ifdef ZVC_CATALOG_UI
    if ((n == &c->sd_row || n == &c->manage_row) && (prop == 0 || prop == 2)) { *out = STOCK_CUSTOM; return 1; }
    if (n == &c->sd_option && (prop == 0 || prop == 2)) { *out = ZVC_SD_VALUE_RESID; return 1; }
    if (n == &c->manage_option && (prop == 0 || prop == 2)) { *out = ZVC_MANAGE_VALUE_RESID; return 1; }
#endif
    if (n == &c->row && (prop == 0 || prop == 2)) { *out = STOCK_CUSTOM; return 1; }
    if (is_option(c, n) && (prop == 0 || prop == 2)) {
#ifdef ZVC_CATALOG_UI
        *out = ZVC_DYNAMIC_VALUE_RESID;
#else
        static const u32 look_res[11] = {
            0x0204E970u, /*  0: 关闭 */
            0x0204E9B7u, /*  1: 标准 */
            0x0204E0EAu, /*  2: 肖像 */
            0x0204E087u, /*  3: 中性 */
            0x0204E0E9u, /*  4: 鲜艳 */
            0x0204E088u, /*  5: VV2  */
            0x0204E9DEu, /*  6: FL   */
            0x0204E9E0u, /*  7: IN   */
            0x0204E089u, /*  8: SH   */
            0x0204E0EDu, /*  9: 黑白 */
            0x0204E08Eu, /* 10: 棕褐色 */
        };
        u32 i = (u32)(n - &c->options[0]);
        if (i == 0u) *out = NAME_OFF;
        else if (c->sel >= 1u && c->sel <= 10u) *out = look_res[c->sel];
        else *out = (i == 1u) ? NAME_A : NAME_B;
#endif
        return 1;
    }
    return 0;
}

/* The blob lives in a read-only RX mapping of viewUnified2; any store from
 * inside the process (our payload or the UI writing selected_idx/s24 into the
 * fake nodes) faults unless the page is writable: mprotect on every entry is
 * cheap and idempotent. */
static void ensure_writable(void *p) {
    register u32 r0 __asm__("r0") = ((u32)p) & ~0xFFFu;
    register u32 r1 __asm__("r1") = 0x2000u;
    register u32 r2 __asm__("r2") = 7u;           /* PROT_READ|WRITE|EXEC */
    register u32 r7 __asm__("r7") = 125u;         /* __NR_mprotect */
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
}

/* Kernel bridge: write(0x7E57, NULL, sel). */
static int zvc_syscall_sel(u32 sel) {
    register u32 r0 __asm__("r0") = 0x7E57u;
    register u32 r1 __asm__("r1") = 0u;
    register u32 r2 __asm__("r2") = sel;
    register u32 r7 __asm__("r7") = 4u;   /* __NR_write */
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
    return (int)r0;
}

/* slot 46: setItemSelected(void) on an option = the user picked it.
 * tab/page/row must behave natively, otherwise the framework never treats
 * them as selected and the tab cannot be entered. */
__attribute__((used)) static int f_set_selected(Node *n) {
    Ctx *c = (Ctx *)n->props;
    u32 i, idx;
    if (!c || c->magic != MAGIC) return 0;
    CNT(c, 6);
    if (!is_option(c, n)) {
        if (c->orig_set_selected)
            return ((int (*)(Node *))c->orig_set_selected)(n);
        return 1;
    }
#ifdef ZVC_CATALOG_UI
    return 1;
#else
    idx = (u32)(n - &c->options[0]);
    for (i = 0; i < 3; i++) c->options[i].s24 = (i == idx) ? 2u : 1u;
    c->row.selected_idx = (i32)idx + 1;
    c->sel = idx;
    c->status = 1;
    c->err = 0;
    if (zvc_syscall_sel(idx) != 0) c->status = 3; /* kernel bridge not loaded */
#ifdef PATCH_D
    D_OPT_N++;
    if (idx < 3u) c->diag[1u + idx]++;
    write_value_label(c, idx);
#endif
    return 1;
#endif
}

/* Record a chosen option index (1-based) on our row. */
static void record_choice(Ctx *c, u32 idx1) {
    u32 i, sel;
    if (!c || c->magic != MAGIC || idx1 < 1u || idx1 > 3u) return;
    sel = idx1 - 1u;
    for (i = 0; i < 3; i++) c->options[i].s24 = (i == sel) ? 2u : 1u;
    c->row.selected_idx = (i32)idx1;
    c->sel = sel;
    c->status = 1;
    if (zvc_syscall_sel(sel) != 0) c->status = 3;
}

/* slot 47: setItemSelectedByIndex(int) - popup confirm path on our row. */
__attribute__((used)) static int f_set_by_index(Node *n, i32 idx) {
    Ctx *c = (Ctx *)n->props;
    if (c && c->magic == MAGIC && n == &c->row) {
#ifdef ZVC_CATALOG_UI
        return 1;
#else
        if (idx >= 1 && idx <= 3)
            record_choice(c, (u32)idx);
#endif
    }
    if (c && c->orig_set_by_index) return ((int (*)(Node *, i32))c->orig_set_by_index)(n, idx);
    return 1;
}

/* slot 48: setItemSelectedBySRNum(int). */
__attribute__((used)) static int f_set_by_srnum(Node *n, i32 srnum) {
    Ctx *c = (Ctx *)n->props;
    if (c && c->magic == MAGIC && n == &c->row) {
#ifdef ZVC_CATALOG_UI
        return 1;
#else
        if (srnum >= 1 && srnum <= 3)
            record_choice(c, (u32)srnum);
#endif
    }
    if (c && c->orig_set_by_srnum) return ((int (*)(Node *, i32))c->orig_set_by_srnum)(n, srnum);
    return 1;
}

static void build_nodes(Ctx *c) {
    Node *t = &c->tab, *p = &c->page, *r = &c->row;
    u32 i;
#ifdef ZVC_CATALOG_UI
    __asm__(".global da_sd_enabled, da_sd_row, da_shortcut_init, da_shortcut_row\n"
            ".equ da_sd_enabled, %c0\n.equ da_sd_row, %c1\n"
            ".equ da_shortcut_init, %c2\n.equ da_shortcut_row, %c3\n"
            ".global da_manage_row\n.equ da_manage_row, %c4"
            :: "i"(offsetof(Ctx, sd_enabled)), "i"(offsetof(Ctx, sd_row)),
               "i"(offsetof(Ctx, shortcut_init)), "i"(offsetof(Ctx, shortcut_row)),
               "i"(offsetof(Ctx, manage_row)));
#endif
    t->vtable = c->vtable; t->children = c->page_ptrs; t->child_count = 1;
    t->props = c; t->parent = 0; t->layer_depth = 2; t->selected_idx = 1;
    t->s1c = t->s20 = 7; t->s24 = 1;
    p->vtable = c->vtable; p->children = c->row_ptrs; p->child_count = 1;
    p->props = c; p->parent = t; p->layer_depth = 3; p->selected_idx = 1;
    p->s1c = p->s20 = 1; p->s24 = 1;
    r->vtable = c->vtable; r->children = c->opt_ptrs; r->child_count = 3;
    r->props = c; r->parent = p; r->layer_depth = 4;
#ifdef ZVC_CATALOG_UI
    r->selected_idx = c->sel ? 2 : 1;
#else
    r->selected_idx = 1;
#endif
    r->s1c = r->s20 = 1; r->s24 = 1;
    for (i = 0; i < 3; i++) {
        Node *o = &c->options[i];
        o->vtable = c->vtable; o->children = 0; o->child_count = 0;
        o->props = c; o->parent = r; o->layer_depth = 5; o->selected_idx = 1;
        o->s1c = o->s20 = i + 1; o->s24 = (i + 1u == (u32)r->selected_idx) ? 2u : 1u;
        c->opt_ptrs[i] = o;
    }
    c->page_ptrs[0] = p;
    c->row_ptrs[0] = r;
#ifdef ZVC_CATALOG_UI
    if (c->sd_enabled) {
        c->manage_row = (Node){c->vtable, c->manage_child, 2, c, p, 4, 1, 2, 2, 1};
        c->manage_option = (Node){c->vtable, 0, 0, c, &c->manage_row, 5, 1, 1, 1, 2};
        c->manage_child[0] = c->manage_child[1] = &c->manage_option;
        c->sd_row = (Node){c->vtable, c->sd_child, 2, c, p, 4, 1, 3, 3, 1};
        c->sd_option = (Node){c->vtable, 0, 0, c, &c->sd_row, 5, 1, 1, 1, 2};
        c->sd_rows[0] = r;
        c->sd_rows[1] = &c->manage_row;
        c->sd_rows[2] = &c->sd_row;
        c->sd_child[0] = &c->sd_option;
        c->sd_child[1] = &c->sd_option;
        p->children = c->sd_rows;
        p->child_count = 3;
        if (c->shortcut_init) {
            c->shortcut_init(&c->shortcut_row, p);
            c->sd_rows[3] = &c->shortcut_row;
            p->child_count = 4;
        }
    }
#endif
}

static void vtable_init(Ctx *c, Node *root) {
    u32 i;
    for (i = 0; i < 65 && i < NV; i++) c->vtable[i] = root->vtable[i];
    for (i = 65; i < NV; i++) c->vtable[i] = (void *)f_ret0;
    c->vtable[4] = (void *)f_child_count;
    c->vtable[9] = (void *)f_child;
    c->vtable[10] = (void *)f_cur_child;
    c->vtable[12] = (void *)f_cur_idx;
    c->vtable[23] = (void *)f_int_prop;
    c->vtable[26] = (void *)f_ret0;   /* getBoolProperty: props is our Ctx */
    c->vtable[29] = (void *)f_ret0;   /* getCharProperty: props is our Ctx */
    c->vtable[32] = (void *)f_resid_prop;
    c->vtable[35] = (void *)f_ret1;
    c->vtable[40] = (void *)f_is_disabled;
    c->orig_set_selected = c->vtable[46];
    c->vtable[46] = (void *)f_set_selected;
    c->orig_set_by_index = c->vtable[47];
    c->vtable[47] = (void *)f_set_by_index;
    c->orig_set_by_srnum = c->vtable[48];
    c->vtable[48] = (void *)f_set_by_srnum;
}

/* Non-zero initializer keeps this in .data; magic != MAGIC means "uninitialized". */
__attribute__((section(".ctx"), used)) Ctx payload_ctx = {1u, 0u};

u32 payload_before_set_root(u32 menu, u32 root_addr, Ctx *c) {
    Node *root = (Node *)root_addr;
    if (c) ensure_writable(c);
#ifdef PATCH_D
    /* Refresh the menu pointer on every set_root: this is the point where the
     * view has just (re)built the menu, so `menu` is certainly live. Combined
     * with the liveness check in write_value_label this bounds the window in
     * which a freed object could be written. */
    if (c) {
        c->last_menu = menu;
        c->diag[6] = D_MENU_MAGIC_V;
        c->diag[5]++;           /* set_root generation, for diagnostics */
    }
#else
    (void)menu;
#endif
#ifdef DRYRUN
    if (!c) return root_addr;
    if (c->magic != MAGIC) { c->magic = MAGIC; c->version = VERSION; c->ready = 0; c->status = 0; c->sel = 0; }
    c->ready++;
    c->orig_root = (Node *)root_addr;
    c->orig_count = root ? (i32)root->child_count : -1;
    c->orig_children = root ? root->children : 0;
    c->orig_tab5 = root ? (void *)root->vtable : 0;
    c->err = menu;
    return root_addr;
#else
    if (!root || !root->vtable || !root->children) return root_addr;
    if (root->child_count != 6 && root->child_count != 7) return root_addr;
    if (!c) return root_addr;
    if (c->magic != MAGIC) {
        u32 i;
        c->magic = MAGIC; c->version = VERSION;
#ifndef ZVC_CATALOG_UI
        c->sel = 0;
#endif
        c->status = 0; c->err = 0;
        c->orig_root = 0; c->orig_children = 0; c->orig_count = 0;
        c->orig_tab5 = 0; c->ready = 0;
        for (i = 0; i < NV; i++) c->vtable[i] = 0;
    }
    if (!c->ready) {
        vtable_init(c, root);
        build_nodes(c);
        c->ready = 1;
    }
    if (root->child_count == 6 && root->children != c->root_children) {
        u32 i;
        c->orig_root = root;
        c->orig_children = root->children;
        c->orig_count = root->child_count;
        for (i = 0; i < 6; i++) c->root_children[i] = root->children[i];
        c->orig_tab5 = root->children[5];
        root->children = c->root_children;
    }
    if (root->children != c->root_children) return root_addr;
    c->tab.parent = root;
    c->root_children[6] = &c->tab;
    root->child_count = 7;
    return root_addr;
#endif
}

/* Called from hook_set_text (GEN_Label::setTextDirect): log widget+text. */
void payload_text_hook(u32 widget, u32 text, Ctx *c) {
    if (c) ensure_writable(c);
    if (!c || c->magic != MAGIC) return;
    if (c->text_n < 48u) {
        u32 i = c->text_n * 2u;
        c->text_pairs[i] = widget;
        c->text_pairs[i + 1u] = text;
        c->text_n++;
    }
}

/* Called from hook_enter with r0=menu, r1=node being opened, r2=ctx.
 * Pressing OK on our row cycles 關閉 -> 示範A -> 示範B and consumes the event;
 * the row's displayed value follows selected_idx through f_cur_child. */
int payload_before_enter(u32 menu, u32 leaf_addr, Ctx *c) {
    Node *leaf = (Node *)leaf_addr;
    u32 i, idx;
    if (c) ensure_writable(c);
    if (!c || c->magic != MAGIC || !c->ready) return -1;
    CNT(c, 7);
    c->err = menu;
    if (!is_row(c, leaf)) { c->status++; return -1; }
#ifdef ZVC_CATALOG_UI
    return 0;
#else
    idx = c->sel + 1u;            /* 0..2 -> 1..3, wrap; no libgcc division */
    if (idx >= 3u) idx = 0;
    c->sel = idx;
    c->row.selected_idx = (i32)idx + 1;
    for (i = 0; i < 3; i++) c->options[i].s24 = (i == idx) ? 2u : 1u;
    c->status = 1;
    if (zvc_syscall_sel(idx) != 0) c->status = 3;
#ifdef PATCH_D
    c->last_menu = menu;
    D_MENU_MAGIC = D_MENU_MAGIC_V;
    write_value_label(c, idx);
#endif
    return 0;                     /* consume: no native popup */
#endif
}
