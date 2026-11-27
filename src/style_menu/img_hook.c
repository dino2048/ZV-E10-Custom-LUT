/* Image-resource hook for the ZV-E10 tab-bar background test.
 *
 * Installed at CAVE+0x1000 by the guard; libObj site 0x85EDDE branches to
 * img_entry.  The hook sees the record pointer returned by libObj's record
 * lookup and may substitute its own record.
 *
 * For id 0x0205CB80 (the 640x52 tab-bar background, a 64x52 0xE8000000 image)
 * it serves a 640x52 raw RGBA4444 record filled with one flat colour, so we
 * can tell whether the tab-bar frame comes from that image.
 */
typedef unsigned int u32;
typedef unsigned short u16;

#define HOOK_ID 0x0205CB80u
#define IMG_W 640u
#define IMG_H 52u
#define IMG_PIX (IMG_W * IMG_H * 2u)      /* 66,560 */
#define BUF_LEN 0x12000u                  /* record + pixels + slack */
#define PIX_OFF 0x18u                     /* record is 20 B, data_off = 0x14 */

typedef struct {
    u32 buf;        /* mmap'd record+pixel buffer, 0 until first use */
    u32 ready;      /* record built */
    u32 hits;       /* substitutions performed */
    u32 src;        /* last record pointer seen */
} ImgState;

/* Defined in img_hook.S, patched by the guard at install time. */
extern u32 d_bind;   /* RecordPtr(out, record, arena) */
extern u32 d_ctor;   /* empty RecordPtr(out) */

static int mem_protect(u32 addr, u32 len, u32 prot) {
    register u32 r0 __asm__("r0") = addr;
    register u32 r1 __asm__("r1") = len;
    register u32 r2 __asm__("r2") = prot;
    register u32 r7 __asm__("r7") = 125u;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
    return (int)r0;
}

static u32 mem_map(u32 len) {
    register u32 r0 __asm__("r0") = 0;
    register u32 r1 __asm__("r1") = len;
    register u32 r2 __asm__("r2") = 3u;         /* RW */
    register u32 r3 __asm__("r3") = 0x22u;      /* PRIVATE|ANON */
    register u32 r4 __asm__("r4") = 0xFFFFFFFFu;
    register u32 r5 __asm__("r5") = 0;
    register u32 r7 __asm__("r7") = 192u;       /* mmap2 */
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7) : "memory");
    return r0;
}

static void build_image(ImgState *s) {
    volatile u16 *px;
    volatile u32 *rec;
    u32 i;
    if (!s->buf) {
        u32 b = mem_map(BUF_LEN);
        if (!b || b >= 0xFFFFF000u) return;
        s->buf = b;
    }
    if (s->ready) return;
    px = (volatile u16 *)(s->buf + PIX_OFF);
    for (i = 0; i < IMG_W * IMG_H; i++) px[i] = (u16)0x000Fu;   /* solid black, opaque */
    rec = (volatile u32 *)s->buf;
    rec[0] = 0x14u;                              /* data = record + 4 + off */
    rec[1] = HOOK_ID;
    rec[2] = 0x80000000u;                        /* raw 16bpp RGBA4444 */
    rec[3] = (IMG_H << 16) | IMG_W;              /* h<<16 | w */
    rec[4] = IMG_PIX;
    s->ready = 1;
}

/* Called from img_entry with the caller's r0/r4/r7 and the state pointer. */
__attribute__((used)) void img_hook(u32 rec, u32 out, u32 fp, ImgState *s) {
    u32 arena;
    if (!s) return;
    if (!s->buf) {                               /* first use: our page is r-x */
        mem_protect((u32)s & ~0xFFFu, 0x2000u, 7u);
    }
    s->src = rec;
    if (rec) {
        if (*(volatile u32 *)(rec + 4u) == HOOK_ID) {
            build_image(s);
            if (s->buf) { rec = s->buf; s->hits++; }
        }
        arena = *(volatile u32 *)(fp + 4u);
        ((void (*)(u32, u32, u32))d_bind)(out, rec, arena);
    } else {
        ((void (*)(u32))d_ctor)(out);
    }
}
