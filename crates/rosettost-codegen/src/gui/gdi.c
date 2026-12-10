/* ============================ GDI: objects, surfaces, rasterizer ============================
   Pixels are 32-bit 0x00RRGGBB values, the memory layout of a 32bpp Windows DIB (B, G, R, X).
   A surface is a pixel buffer with a row stride that may be negative, so a bottom-up 32bpp DIB
   section is drawn in place with no copy. Surfaces that back windows and device-dependent
   bitmaps (CreateCompatibleBitmap) carry the screen's backing scale: one logical pixel is
   scale x scale surface pixels. DIBs, whose bits the guest can read, are always scale 1.

   Drawing happens in surface pixels: logical coordinates go through the DC's mapping mode to
   device units (logical pixels of the target), then through the DC's origin inside the surface
   and the scale. Every operation is clipped to the surface, the DC's visible region (the window
   area it may draw) and the application's clip region. Shapes follow GDI's rules: a rectangle
   fills [left, right) x [top, bottom), LineTo leaves out the last pixel, pens are cosmetic
   (one pixel) unless wider, and colors combine through the DC's ROP2 or a blit's ROP3. */

/* ---- object types: the OBJ_* values GetObjectType returns ---- */
enum {
    RT_GO_FREE = 0, RT_GO_PEN = 1, RT_GO_BRUSH = 2, RT_GO_DC = 3, RT_GO_METADC = 4, RT_GO_PAL = 5,
    RT_GO_FONT = 6, RT_GO_BITMAP = 7, RT_GO_REGION = 8, RT_GO_METAFILE = 9, RT_GO_MEMDC = 10,
    RT_GO_EXTPEN = 11, RT_GO_ENHMETADC = 12, RT_GO_ENHMETAFILE = 13, RT_GO_COLORSPACE = 14
};

typedef struct RtSurf {
    uint32_t *px;        /* top row */
    int w, h;            /* in surface pixels */
    ptrdiff_t stride;    /* pixels from one row to the next (negative for bottom-up DIBs) */
    int scale;           /* surface pixels per logical pixel */
    bool own;            /* px was allocated here */
    void *alloc;         /* what to free */
    pthread_mutex_t mu;  /* window surfaces are read by the main thread */
    /* Window surfaces: the area drawn since AppKit was last told, in surface pixels. */
    RtRect dirty;
    uint64_t hwnd;       /* top-level window this surface backs, or 0 */
} RtSurf;

static inline uint32_t *rt_surf_row(const RtSurf *s, int y) { return s->px + (ptrdiff_t)y * s->stride; }

static RtSurf *rt_surf_new(int w, int h, int scale) {
    RtSurf *s = (RtSurf *)rt_gui_xalloc(sizeof(RtSurf));
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    s->w = w; s->h = h; s->scale = scale < 1 ? 1 : scale;
    s->stride = w;
    s->alloc = calloc((size_t)w * (size_t)h, 4);
    if (!s->alloc) rt_trap("out of memory for a bitmap");
    s->px = (uint32_t *)s->alloc;
    s->own = true;
    pthread_mutex_init(&s->mu, NULL);
    return s;
}
/* A surface over guest pixels (a 32bpp DIB section). */
static RtSurf *rt_surf_wrap(uint32_t *bits, int w, int h, bool bottom_up) {
    RtSurf *s = (RtSurf *)rt_gui_xalloc(sizeof(RtSurf));
    s->w = w; s->h = h; s->scale = 1;
    if (bottom_up) { s->px = bits + (ptrdiff_t)(h - 1) * w; s->stride = -w; }
    else { s->px = bits; s->stride = w; }
    s->own = false;
    pthread_mutex_init(&s->mu, NULL);
    return s;
}
static void rt_surf_free(RtSurf *s) {
    if (!s) return;
    if (s->own) free(s->alloc);
    pthread_mutex_destroy(&s->mu);
    free(s);
}
/* Resize a window surface, keeping the pixels that still fit. */
static void rt_surf_resize(RtSurf *s, int w, int h, int scale, uint32_t fill) {
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (s->w == w && s->h == h && s->scale == scale) return;
    uint32_t *np = (uint32_t *)calloc((size_t)w * (size_t)h, 4);
    if (!np) rt_trap("out of memory for a window surface");
    for (size_t i = 0; i < (size_t)w * (size_t)h; i++) np[i] = fill;
    if (s->scale == scale) {
        int cw = RT_MIN(w, s->w), ch = RT_MIN(h, s->h);
        for (int y = 0; y < ch; y++) memcpy(np + (size_t)y * w, rt_surf_row(s, y), (size_t)cw * 4);
    }
    if (s->own) free(s->alloc);
    s->alloc = np; s->px = np; s->stride = w; s->w = w; s->h = h; s->scale = scale; s->own = true;
}

/* ---- GDI objects ---- */
typedef struct {
    int style;             /* BS_* */
    uint32_t color;        /* COLORREF */
    int hatch;             /* HS_* */
    RtSurf *pat;           /* BS_PATTERN / BS_DIBPATTERN: a scale-1 copy */
    bool pat_mono;         /* a monochrome pattern uses the DC's text and background colors */
} RtBrush;

typedef struct {
    uint32_t style;        /* PS_* including the type and cap bits of ExtCreatePen */
    int width;
    uint32_t color;
    bool ext;
} RtPen;

typedef struct {
    RtSurf *surf;
    int bpp;               /* 1 (monochrome) or 32 for device-dependent bitmaps; the DIB's own for DIB sections */
    bool dib;              /* a DIB section */
    void *bits;            /* DIB section bits, as the guest sees them */
    uint8_t bih[40];       /* BITMAPINFOHEADER of a DIB section */
    uint32_t masks[3];
    uint32_t colors[256];  /* DIB section color table (RGBQUAD) */
    int ncolors;
    int w, h;              /* logical size */
    uint64_t selected_dc;  /* the memory DC it is selected into, or 0 */
    uint64_t section;      /* file-mapping handle given to CreateDIBSection */
    int width_bytes;
    int32_t dimension[2];  /* SetBitmapDimensionEx */
} RtBitmap;

typedef struct { int n; uint32_t entries[256]; } RtPalette;

struct RtFontObj;

typedef struct {
    uint8_t type;
    bool stock;
    uint16_t gen;
    union {
        RtBrush brush;
        RtPen pen;
        RtBitmap bmp;
        RtPalette pal;
    } u;
    RtRgn rgn;                 /* regions */
    struct RtFontObj *font;    /* fonts (text.c) */
    struct RtDC *dc;           /* DCs */
} RtGdiObj;

#define RT_GDI_BASE 0x02000000ULL
#define RT_GDI_MAX 16384
static RtGdiObj *g_gdi; /* RT_GDI_MAX slots */
static pthread_mutex_t g_gdi_mu;
static pthread_once_t g_gdi_once = PTHREAD_ONCE_INIT;
static void rt_gdi_init_once(void);
static void rt_gdi_lock(void) { pthread_once(&g_gdi_once, rt_gdi_init_once); pthread_mutex_lock(&g_gdi_mu); }
static void rt_gdi_unlock(void) { pthread_mutex_unlock(&g_gdi_mu); }

static uint64_t rt_gdi_handle(int idx) { return RT_GDI_BASE | ((uint64_t)(g_gdi[idx].gen & 0xFFu) << 16) | (uint64_t)idx; }
/* Caller holds the GDI lock. */
static RtGdiObj *rt_gdi_get(uint64_t h, int type) {
    if ((h & ~0xFFFFFFULL) != RT_GDI_BASE) return NULL;
    int idx = (int)(h & 0xFFFFu);
    if (idx >= RT_GDI_MAX) return NULL;
    RtGdiObj *o = &g_gdi[idx];
    if (o->type == RT_GO_FREE || (o->gen & 0xFFu) != ((h >> 16) & 0xFFu)) return NULL;
    if (type && o->type != type) {
        /* A memory DC is also a DC, and an extended pen also a pen. */
        if (!(type == RT_GO_DC && o->type == RT_GO_MEMDC) && !(type == RT_GO_PEN && o->type == RT_GO_EXTPEN)) return NULL;
    }
    return o;
}
static uint64_t rt_gdi_alloc(int type, RtGdiObj **out) {
    for (int i = 1; i < RT_GDI_MAX; i++) {
        if (g_gdi[i].type == RT_GO_FREE) {
            RtGdiObj *o = &g_gdi[i];
            uint16_t gen = (uint16_t)(o->gen + 1);
            memset(o, 0, sizeof(*o));
            o->gen = gen ? gen : 1;
            o->type = (uint8_t)type;
            rt_rgn_init(&o->rgn);
            *out = o;
            return rt_gdi_handle(i);
        }
    }
    g_last_error = 8; /* ERROR_NOT_ENOUGH_MEMORY: the GDI handle table is full */
    *out = NULL;
    return 0;
}

/* ---- device contexts ---- */
enum { RT_DC_WINDOW = 1, RT_DC_MEMORY = 2, RT_DC_INFO = 3 };

typedef struct RtDCState {
    uint64_t pen, brush, font, bitmap, palette;
    uint32_t text_color, bk_color;
    int bk_mode, rop2, poly_fill, stretch_mode, map_mode, gfx_mode, arc_dir;
    uint32_t text_align;
    int32_t char_extra;
    int32_t vp_org_x, vp_org_y, vp_ext_x, vp_ext_y, win_org_x, win_org_y, win_ext_x, win_ext_y;
    int32_t cur_x, cur_y, brush_org_x, brush_org_y;
    uint32_t layout;
    bool has_clip;
    RtRgn clip;               /* device units */
    uint32_t dc_brush_color, dc_pen_color;
    float xform[6];           /* world transform (GM_ADVANCED); only translation and scale are applied */
} RtDCState;

typedef struct RtDC {
    int kind;
    uint64_t self;
    uint64_t hwnd;            /* window DCs */
    bool whole_window;        /* GetWindowDC */
    bool paint;               /* from BeginPaint */
    uint32_t owner_tid;
    RtSurf *surf;             /* current target */
    int org_x, org_y;         /* device origin inside the surface, in logical pixels */
    int dev_w, dev_h;         /* device size in logical pixels (window client or bitmap) */
    RtRgn vis;                /* visible region, device units */
    RtDCState st;
    RtDCState *saved;
    int nsaved, capsaved;
    /* clip in surface pixels, rebuilt when vis or clip change */
    bool eff_valid;
    RtRgn eff;
} RtDC;

/* Stock objects (GetStockObject indices). */
#define RT_STOCK_COUNT 20
static uint64_t g_stock[RT_STOCK_COUNT];
static uint64_t g_stock_bitmap;  /* the 1x1 monochrome bitmap a new memory DC holds */
static uint64_t g_dc_brush, g_dc_pen;

static uint64_t rt_gdi_new_brush(int style, uint32_t color, int hatch);
static uint64_t rt_gdi_new_pen(uint32_t style, int width, uint32_t color);
static uint64_t rt_font_stock(int which); /* text.c */
static int g_gui_scale = 1;              /* the main screen's backing scale (cocoa.c sets it) */

static void rt_gdi_init_once(void) {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&g_gdi_mu, &a);
    pthread_mutexattr_destroy(&a);
    g_gdi = (RtGdiObj *)rt_gui_xalloc(sizeof(RtGdiObj) * RT_GDI_MAX);
    pthread_mutex_lock(&g_gdi_mu);
    /* WHITE_BRUSH 0, LTGRAY_BRUSH 1, GRAY_BRUSH 2, DKGRAY_BRUSH 3, BLACK_BRUSH 4, NULL_BRUSH 5,
       WHITE_PEN 6, BLACK_PEN 7, NULL_PEN 8, OEM_FIXED_FONT 10, ANSI_FIXED_FONT 11,
       ANSI_VAR_FONT 12, SYSTEM_FONT 13, DEVICE_DEFAULT_FONT 14, DEFAULT_PALETTE 15,
       SYSTEM_FIXED_FONT 16, DEFAULT_GUI_FONT 17, DC_BRUSH 18, DC_PEN 19 */
    g_stock[0] = rt_gdi_new_brush(0, 0xFFFFFFu, 0);
    g_stock[1] = rt_gdi_new_brush(0, 0xC0C0C0u, 0);
    g_stock[2] = rt_gdi_new_brush(0, 0x808080u, 0);
    g_stock[3] = rt_gdi_new_brush(0, 0x404040u, 0);
    g_stock[4] = rt_gdi_new_brush(0, 0x000000u, 0);
    g_stock[5] = rt_gdi_new_brush(1, 0, 0);
    g_stock[6] = rt_gdi_new_pen(0, 0, 0xFFFFFFu);
    g_stock[7] = rt_gdi_new_pen(0, 0, 0x000000u);
    g_stock[8] = rt_gdi_new_pen(5, 0, 0);
    RtGdiObj *o;
    g_stock[15] = rt_gdi_alloc(RT_GO_PAL, &o);
    if (o) {
        static const uint32_t vga[20] = { 0x000000, 0x000080, 0x008000, 0x008080, 0x800000, 0x800080, 0x808000, 0xC0C0C0,
            0xC0DCC0, 0xF0CAA6, 0xF0FBFF, 0xA4A0A0, 0x808080, 0x0000FF, 0x00FF00, 0x00FFFF, 0xFF0000, 0xFF00FF, 0xFFFF00, 0xFFFFFF };
        o->u.pal.n = 20;
        for (int i = 0; i < 20; i++) o->u.pal.entries[i] = vga[i];
    }
    g_stock[18] = rt_gdi_new_brush(0, 0xFFFFFFu, 0);
    g_stock[19] = rt_gdi_new_pen(0, 0, 0x000000u);
    g_dc_brush = g_stock[18]; g_dc_pen = g_stock[19];
    g_stock_bitmap = rt_gdi_alloc(RT_GO_BITMAP, &o);
    if (o) { o->u.bmp.surf = rt_surf_new(1, 1, 1); o->u.bmp.surf->px[0] = 0xFFFFFFu; o->u.bmp.bpp = 1; o->u.bmp.w = 1; o->u.bmp.h = 1; o->u.bmp.width_bytes = 2; }
    for (int i = 0; i < RT_STOCK_COUNT; i++) {
        RtGdiObj *s = rt_gdi_get(g_stock[i], 0);
        if (s) s->stock = true;
    }
    if ((o = rt_gdi_get(g_stock_bitmap, 0))) o->stock = true;
    pthread_mutex_unlock(&g_gdi_mu);
}

static uint64_t rt_gdi_new_brush(int style, uint32_t color, int hatch) {
    RtGdiObj *o;
    uint64_t h = rt_gdi_alloc(RT_GO_BRUSH, &o);
    if (!o) return 0;
    o->u.brush.style = style;
    o->u.brush.color = color & 0xFFFFFFu;
    o->u.brush.hatch = hatch;
    return h;
}
static uint64_t rt_gdi_new_pen(uint32_t style, int width, uint32_t color) {
    RtGdiObj *o;
    uint64_t h = rt_gdi_alloc(RT_GO_PEN, &o);
    if (!o) return 0;
    o->u.pen.style = style;
    o->u.pen.width = width < 0 ? 0 : width;
    o->u.pen.color = color & 0xFFFFFFu;
    return h;
}

static uint64_t rt_gdi_stock(int i) {
    pthread_once(&g_gdi_once, rt_gdi_init_once);
    if (i >= 10 && i <= 17 && i != 15) return rt_font_stock(i);
    return (i >= 0 && i < RT_STOCK_COUNT) ? g_stock[i] : 0;
}

/* ---- DC state ---- */
static void rt_dc_state_default(RtDCState *s) {
    memset(s, 0, sizeof(*s));
    s->pen = g_stock[7];
    s->brush = g_stock[0];
    s->font = rt_font_stock(13);
    s->palette = g_stock[15];
    s->text_color = 0x000000u;
    s->bk_color = 0xFFFFFFu;
    s->bk_mode = 2;            /* OPAQUE */
    s->rop2 = 13;              /* R2_COPYPEN */
    s->poly_fill = 1;          /* ALTERNATE */
    s->stretch_mode = 1;       /* BLACKONWHITE */
    s->map_mode = 1;           /* MM_TEXT */
    s->gfx_mode = 1;           /* GM_COMPATIBLE */
    s->arc_dir = 1;            /* AD_COUNTERCLOCKWISE */
    s->vp_ext_x = s->vp_ext_y = s->win_ext_x = s->win_ext_y = 1;
    s->dc_brush_color = 0xFFFFFFu;
    s->dc_pen_color = 0x000000u;
    s->xform[0] = 1; s->xform[3] = 1;
    rt_rgn_init(&s->clip);
}

static RtDC *rt_dc_get(uint64_t hdc) {
    RtGdiObj *o = rt_gdi_get(hdc, RT_GO_DC);
    return o ? o->dc : NULL;
}

static uint64_t rt_dc_new(int kind, RtDC **out) {
    RtGdiObj *o;
    uint64_t h = rt_gdi_alloc(kind == RT_DC_MEMORY ? RT_GO_MEMDC : RT_GO_DC, &o);
    if (!o) { *out = NULL; return 0; }
    RtDC *dc = (RtDC *)rt_gui_xalloc(sizeof(RtDC));
    dc->kind = kind;
    dc->self = h;
    rt_rgn_init(&dc->vis);
    rt_rgn_init(&dc->eff);
    rt_dc_state_default(&dc->st);
    dc->owner_tid = (uint32_t)rt_thread_id();
    o->dc = dc;
    *out = dc;
    return h;
}

static void rt_dc_free(uint64_t hdc) {
    RtGdiObj *o = rt_gdi_get(hdc, RT_GO_DC);
    if (!o) return;
    RtDC *dc = o->dc;
    if (dc) {
        RtGdiObj *b = rt_gdi_get(dc->st.bitmap, RT_GO_BITMAP);
        if (b && b->u.bmp.selected_dc == hdc) b->u.bmp.selected_dc = 0;
        rt_rgn_free(&dc->vis);
        rt_rgn_free(&dc->eff);
        rt_rgn_free(&dc->st.clip);
        for (int i = 0; i < dc->nsaved; i++) rt_rgn_free(&dc->saved[i].clip);
        free(dc->saved);
        free(dc);
    }
    o->dc = NULL;
    o->type = RT_GO_FREE;
}

/* Logical -> device units through the mapping mode and the world transform's translation. */
static inline int32_t rt_dc_lx(const RtDC *dc, double x) {
    const RtDCState *s = &dc->st;
    if (s->gfx_mode == 2) x = x * s->xform[0] + s->xform[4];
    double d = (x - s->win_org_x) * (double)s->vp_ext_x / (double)(s->win_ext_x ? s->win_ext_x : 1) + s->vp_org_x;
    return (int32_t)floor(d + 0.5);
}
static inline int32_t rt_dc_ly(const RtDC *dc, double y) {
    const RtDCState *s = &dc->st;
    if (s->gfx_mode == 2) y = y * s->xform[3] + s->xform[5];
    double d = (y - s->win_org_y) * (double)s->vp_ext_y / (double)(s->win_ext_y ? s->win_ext_y : 1) + s->vp_org_y;
    return (int32_t)floor(d + 0.5);
}
/* Device -> logical (DPtoLP): the mapping mode, then the world transform's scale and translation. */
static inline int32_t rt_dc_dx_to_l(const RtDC *dc, int32_t x) {
    const RtDCState *s = &dc->st;
    double d = (double)(x - s->vp_org_x) * (double)s->win_ext_x / (double)(s->vp_ext_x ? s->vp_ext_x : 1) + s->win_org_x;
    if (s->gfx_mode == 2 && s->xform[0] != 0) d = (d - s->xform[4]) / s->xform[0];
    return (int32_t)floor(d + 0.5);
}
static inline int32_t rt_dc_dy_to_l(const RtDC *dc, int32_t y) {
    const RtDCState *s = &dc->st;
    double d = (double)(y - s->vp_org_y) * (double)s->win_ext_y / (double)(s->vp_ext_y ? s->vp_ext_y : 1) + s->win_org_y;
    if (s->gfx_mode == 2 && s->xform[3] != 0) d = (d - s->xform[5]) / s->xform[3];
    return (int32_t)floor(d + 0.5);
}
/* A logical length in x (pen widths, font sizes) to device units. */
static inline int32_t rt_dc_lenx(const RtDC *dc, int32_t v) {
    const RtDCState *s = &dc->st;
    return (int32_t)llabs((long long)((double)v * (double)s->vp_ext_x / (double)(s->win_ext_x ? s->win_ext_x : 1)));
}

/* The effective clip in surface pixels. Caller holds the GDI lock. */
static const RtRgn *rt_dc_eff(RtDC *dc) {
    if (dc->eff_valid) return &dc->eff;
    rt_rgn_copy(&dc->eff, &dc->vis);
    if (dc->st.has_clip) rt_rgn_and(&dc->eff, &dc->st.clip);
    int sc = dc->surf ? dc->surf->scale : 1;
    for (int i = 0; i < dc->eff.n; i++) {
        RtRect r = rt_rect_offset(dc->eff.r[i], dc->org_x, dc->org_y);
        dc->eff.r[i] = rt_rect(r.l * sc, r.t * sc, r.r * sc, r.b * sc);
    }
    if (dc->surf) rt_rgn_and_rect(&dc->eff, rt_rect(0, 0, dc->surf->w, dc->surf->h));
    else dc->eff.n = 0;
    dc->eff_valid = true;
    return &dc->eff;
}
static void rt_dc_invalidate_clip(RtDC *dc) { dc->eff_valid = false; }

/* Device rectangle -> surface pixels. */
static inline RtRect rt_dc_dev_to_px(const RtDC *dc, RtRect r) {
    int sc = dc->surf ? dc->surf->scale : 1;
    r = rt_rect_offset(r, dc->org_x, dc->org_y);
    return rt_rect(r.l * sc, r.t * sc, r.r * sc, r.b * sc);
}

static void rt_gui_surface_damaged(RtSurf *s, RtRect px); /* cocoa.c, or a no-op off macOS */

/* Note that pixels in `px` of the DC's surface changed. */
static void rt_dc_damage(RtDC *dc, RtRect px) {
    if (dc->surf && dc->surf->hwnd) rt_gui_surface_damaged(dc->surf, px);
}

/* ---- per-pixel color combination ---- */
/* ROP2 (R2_BLACK 1 ... R2_WHITE 16) of pen color p onto destination d. */
static inline uint32_t rt_rop2(int rop, uint32_t p, uint32_t d) {
    switch (rop) {
    case 1: return 0;                     /* R2_BLACK */
    case 2: return ~(p | d) & 0xFFFFFFu;  /* R2_NOTMERGEPEN */
    case 3: return d & ~p & 0xFFFFFFu;    /* R2_MASKNOTPEN */
    case 4: return ~p & 0xFFFFFFu;        /* R2_NOTCOPYPEN */
    case 5: return p & ~d & 0xFFFFFFu;    /* R2_MASKPENNOT */
    case 6: return ~d & 0xFFFFFFu;        /* R2_NOT */
    case 7: return (p ^ d) & 0xFFFFFFu;   /* R2_XORPEN */
    case 8: return ~(p & d) & 0xFFFFFFu;  /* R2_NOTMASKPEN */
    case 9: return p & d;                 /* R2_MASKPEN */
    case 10: return ~(p ^ d) & 0xFFFFFFu; /* R2_NOTXORPEN */
    case 11: return d;                    /* R2_NOP */
    case 12: return (d | ~p) & 0xFFFFFFu; /* R2_MERGENOTPEN */
    case 14: return (p | ~d) & 0xFFFFFFu; /* R2_MERGEPENNOT */
    case 15: return p | d;                /* R2_MERGEPEN */
    case 16: return 0xFFFFFFu;            /* R2_WHITE */
    default: return p;                    /* R2_COPYPEN */
    }
}
/* ROP3 code (the high byte of a raster operation) of pattern p, source s, destination d. */
static inline uint32_t rt_rop3(uint8_t rop, uint32_t p, uint32_t s, uint32_t d) {
    switch (rop) {
    case 0xCC: return s;                 /* SRCCOPY */
    case 0xF0: return p;                 /* PATCOPY */
    case 0x00: return 0;                 /* BLACKNESS */
    case 0xFF: return 0xFFFFFFu;         /* WHITENESS */
    case 0x55: return ~d & 0xFFFFFFu;    /* DSTINVERT */
    case 0x66: return s ^ d;             /* SRCINVERT */
    case 0x88: return s & d;             /* SRCAND */
    case 0xEE: return s | d;             /* SRCPAINT */
    case 0x5A: return p ^ d;             /* PATINVERT */
    case 0xAA: return d;
    default: break;
    }
    uint32_t r = 0;
    for (int bit = 0; bit < 8; bit++) {
        if (!(rop & (1u << bit))) continue;
        uint32_t pp = (bit & 4) ? p : ~p, ss = (bit & 2) ? s : ~s, dd = (bit & 1) ? d : ~d;
        r |= pp & ss & dd;
    }
    return r & 0xFFFFFFu;
}

/* ---- brushes as pixel sources ---- */
typedef struct {
    int kind;          /* 0 none (hollow), 1 solid, 2 hatch, 3 pattern */
    uint32_t color;    /* pixel */
    uint32_t bk;       /* hatch background pixel, or ~0 when the background is transparent */
    int hatch;
    const RtSurf *pat;
    bool pat_mono;
    uint32_t fg, bg;   /* monochrome pattern colors: the DC's text and background */
    int org_x, org_y;  /* brush origin in surface pixels */
    int scale;
} RtPaint;

static const uint8_t k_hatch[6][8] = {
    { 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x00, 0x00 }, /* HS_HORIZONTAL */
    { 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08 }, /* HS_VERTICAL */
    { 0x80, 0x40, 0x20, 0x10, 0x08, 0x04, 0x02, 0x01 }, /* HS_FDIAGONAL */
    { 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80 }, /* HS_BDIAGONAL */
    { 0x08, 0x08, 0x08, 0xFF, 0x08, 0x08, 0x08, 0x08 }, /* HS_CROSS */
    { 0x81, 0x42, 0x24, 0x18, 0x18, 0x24, 0x42, 0x81 }, /* HS_DIAGCROSS */
};

static RtPaint rt_dc_brush_paint(RtDC *dc) {
    RtPaint p;
    memset(&p, 0, sizeof(p));
    p.scale = dc->surf ? dc->surf->scale : 1;
    RtGdiObj *o = rt_gdi_get(dc->st.brush, RT_GO_BRUSH);
    if (!o) return p;
    const RtBrush *b = &o->u.brush;
    uint32_t color = dc->st.brush == g_dc_brush ? dc->st.dc_brush_color : b->color;
    p.org_x = (dc->st.brush_org_x + dc->org_x) * p.scale;
    p.org_y = (dc->st.brush_org_y + dc->org_y) * p.scale;
    switch (b->style) {
    case 0: p.kind = 1; p.color = rt_cr_to_px(color); break;                  /* BS_SOLID */
    case 1: p.kind = 0; break;                                                  /* BS_NULL */
    case 2:                                                                     /* BS_HATCHED */
        p.kind = 2; p.color = rt_cr_to_px(color); p.hatch = b->hatch % 6;
        p.bk = dc->st.bk_mode == 2 ? rt_cr_to_px(dc->st.bk_color) : ~0u;
        break;
    default:                                                                    /* BS_PATTERN, BS_DIBPATTERN */
        if (b->pat) {
            p.kind = 3; p.pat = b->pat; p.pat_mono = b->pat_mono;
            p.fg = rt_cr_to_px(dc->st.text_color); p.bg = rt_cr_to_px(dc->st.bk_color);
        }
        break;
    }
    return p;
}
/* The brush color at surface pixel (x, y); false where a hatch brush is transparent. */
static inline bool rt_paint_at(const RtPaint *p, int x, int y, uint32_t *out) {
    switch (p->kind) {
    case 1: *out = p->color; return true;
    case 2: {
        int lx = ((x - p->org_x) / p->scale) & 7, ly = ((y - p->org_y) / p->scale) & 7;
        if (x - p->org_x < 0) lx = ((((x - p->org_x) - (p->scale - 1)) / p->scale) % 8 + 8) % 8;
        if (y - p->org_y < 0) ly = ((((y - p->org_y) - (p->scale - 1)) / p->scale) % 8 + 8) % 8;
        if (k_hatch[p->hatch][ly] & (0x80u >> lx)) { *out = p->color; return true; }
        if (p->bk == ~0u) return false;
        *out = p->bk; return true;
    }
    case 3: {
        int pw = p->pat->w, ph = p->pat->h;
        int lx = (x - p->org_x) / p->scale, ly = (y - p->org_y) / p->scale;
        lx = ((lx % pw) + pw) % pw; ly = ((ly % ph) + ph) % ph;
        uint32_t v = rt_surf_row(p->pat, ly)[lx] & 0xFFFFFFu;
        if (p->pat_mono) v = v ? p->bg : p->fg;
        *out = v; return true;
    }
    default: return false;
    }
}

/* ---- primitive fills (surface pixels, clipped) ---- */
/* Fill `px` with the paint through ROP2 `rop`. */
static void rt_fill_px(RtDC *dc, RtRect px, const RtPaint *p, int rop) {
    if (!dc->surf || p->kind == 0) return;
    const RtRgn *eff = rt_dc_eff(dc);
    RtSurf *s = dc->surf;
    bool locked = s->hwnd != 0;
    if (locked) pthread_mutex_lock(&s->mu);
    for (int i = 0; i < eff->n; i++) {
        RtRect r = rt_rect_isect(px, eff->r[i]);
        if (rt_rect_empty(r)) continue;
        for (int y = r.t; y < r.b; y++) {
            uint32_t *row = rt_surf_row(s, y);
            if (p->kind == 1 && rop == 13) {
                for (int x = r.l; x < r.r; x++) row[x] = p->color;
            } else {
                for (int x = r.l; x < r.r; x++) {
                    uint32_t c;
                    if (!rt_paint_at(p, x, y, &c)) continue;
                    row[x] = rt_rop2(rop, c, row[x] & 0xFFFFFFu);
                }
            }
        }
        rt_dc_damage(dc, r);
    }
    if (locked) pthread_mutex_unlock(&s->mu);
}
static void rt_fill_px_color(RtDC *dc, RtRect px, uint32_t color_px, int rop) {
    RtPaint p; memset(&p, 0, sizeof(p)); p.kind = 1; p.color = color_px; p.scale = 1;
    rt_fill_px(dc, px, &p, rop);
}

/* Fill a device-unit span list: spans are [x0, x1) on row y, all in surface pixels. */
typedef struct { int y, x0, x1; } RtSpan;
static void rt_fill_spans(RtDC *dc, const RtSpan *sp, int n, const RtPaint *p, int rop) {
    if (!dc->surf || p->kind == 0 || n == 0) return;
    const RtRgn *eff = rt_dc_eff(dc);
    RtSurf *s = dc->surf;
    bool locked = s->hwnd != 0;
    if (locked) pthread_mutex_lock(&s->mu);
    RtRect dmg = rt_rect(0, 0, 0, 0);
    for (int k = 0; k < n; k++) {
        for (int i = 0; i < eff->n; i++) {
            RtRect c = eff->r[i];
            if (sp[k].y < c.t || sp[k].y >= c.b) continue;
            int x0 = RT_MAX(sp[k].x0, c.l), x1 = RT_MIN(sp[k].x1, c.r);
            if (x0 >= x1) continue;
            uint32_t *row = rt_surf_row(s, sp[k].y);
            for (int x = x0; x < x1; x++) {
                uint32_t col;
                if (!rt_paint_at(p, x, sp[k].y, &col)) continue;
                row[x] = (rop == 13) ? col : rt_rop2(rop, col, row[x] & 0xFFFFFFu);
            }
            dmg = rt_rect_union(dmg, rt_rect(x0, sp[k].y, x1, sp[k].y + 1));
        }
    }
    /* the damage goes into s->dirty, which the surface lock protects */
    if (!rt_rect_empty(dmg)) rt_dc_damage(dc, dmg);
    if (locked) pthread_mutex_unlock(&s->mu);
}

/* ---- polygons ----
   Vertices are in surface pixels, as doubles. A pixel is filled when its center is inside,
   with the even-odd (ALTERNATE) or nonzero (WINDING) rule. */
typedef struct { double x, y; } RtPtF;
static int rt_cmp_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y ? 1 : 0;
}
typedef struct { double x; int dir; } RtXing;
static int rt_cmp_xing(const void *a, const void *b) {
    double x = ((const RtXing *)a)->x, y = ((const RtXing *)b)->x;
    return x < y ? -1 : x > y ? 1 : 0;
}
/* Fill polygons (several, for PolyPolygon) given as point lists. */
static void rt_fill_polys(RtDC *dc, const RtPtF *pts, const int *counts, int npolys, bool winding, const RtPaint *paint, int rop) {
    if (!dc->surf || paint->kind == 0) return;
    int total = 0;
    double ymin = 1e18, ymax = -1e18;
    for (int k = 0; k < npolys; k++) total += counts[k];
    if (total < 3) return;
    for (int i = 0; i < total; i++) { ymin = RT_MIN(ymin, pts[i].y); ymax = RT_MAX(ymax, pts[i].y); }
    int y0 = (int)floor(ymin), y1 = (int)ceil(ymax);
    y0 = RT_MAX(y0, 0); y1 = RT_MIN(y1, dc->surf->h);
    if (y0 >= y1) return;
    RtXing *xs = (RtXing *)rt_gui_xalloc(sizeof(RtXing) * (size_t)(total + 4));
    RtSpan *spans = (RtSpan *)rt_gui_xalloc(sizeof(RtSpan) * (size_t)(total + 4));
    for (int y = y0; y < y1; y++) {
        double cy = y + 0.5;
        int nx = 0, base = 0;
        for (int k = 0; k < npolys; k++) {
            int n = counts[k];
            for (int i = 0; i < n; i++) {
                RtPtF a = pts[base + i], b = pts[base + (i + 1) % n];
                if (a.y == b.y) continue;
                bool up = a.y > b.y;
                double ylo = up ? b.y : a.y, yhi = up ? a.y : b.y;
                if (cy < ylo || cy >= yhi) continue;
                xs[nx].x = a.x + (cy - a.y) * (b.x - a.x) / (b.y - a.y);
                xs[nx].dir = up ? -1 : 1;
                nx++;
            }
            base += n;
        }
        if (nx < 2) continue;
        qsort(xs, (size_t)nx, sizeof(RtXing), rt_cmp_xing);
        int ns = 0;
        if (!winding) {
            for (int i = 0; i + 1 < nx; i += 2) {
                int x0 = (int)ceil(xs[i].x - 0.5), x1 = (int)ceil(xs[i + 1].x - 0.5);
                if (x1 > x0) { spans[ns].y = y; spans[ns].x0 = x0; spans[ns].x1 = x1; ns++; }
            }
        } else {
            int wind = 0;
            for (int i = 0; i + 1 < nx; i++) {
                wind += xs[i].dir;
                if (wind != 0) {
                    int x0 = (int)ceil(xs[i].x - 0.5), x1 = (int)ceil(xs[i + 1].x - 0.5);
                    if (x1 > x0) { spans[ns].y = y; spans[ns].x0 = x0; spans[ns].x1 = x1; ns++; }
                }
            }
        }
        rt_fill_spans(dc, spans, ns, paint, rop);
    }
    free(xs);
    free(spans);
}

/* ---- pens ---- */
typedef struct {
    bool null;
    int width_px;      /* surface pixels */
    bool cosmetic;     /* one logical pixel, drawn with Bresenham */
    uint32_t color;    /* pixel */
    int style;         /* PS_SOLID 0, DASH 1, DOT 2, DASHDOT 3, DASHDOTDOT 4, NULL 5, INSIDEFRAME 6, ALTERNATE 8 */
    int width_log;     /* device units */
} RtPenInfo;

static RtPenInfo rt_dc_pen(RtDC *dc) {
    RtPenInfo pi;
    memset(&pi, 0, sizeof(pi));
    RtGdiObj *o = rt_gdi_get(dc->st.pen, RT_GO_PEN);
    int sc = dc->surf ? dc->surf->scale : 1;
    if (!o) { pi.null = true; return pi; }
    const RtPen *p = &o->u.pen;
    pi.style = (int)(p->style & 0xFu);
    if (pi.style == 5) { pi.null = true; return pi; }
    uint32_t color = dc->st.pen == g_dc_pen ? dc->st.dc_pen_color : p->color;
    pi.color = rt_cr_to_px(color);
    int w = rt_dc_lenx(dc, p->width);
    bool geometric = p->ext && (p->style & 0x10000u);
    if (w <= 1 && !geometric) { pi.cosmetic = true; w = 1; }
    if (w < 1) w = 1;
    pi.width_log = w;
    pi.width_px = w * sc;
    /* Styled lines are only dashed when one pixel wide, as on Windows. */
    if (!pi.cosmetic && pi.style >= 1 && pi.style <= 4) pi.style = 0;
    return pi;
}

/* Dash patterns in logical pixels: on, off, on, off ... */
static const int k_dash[5][6] = { {0}, {18, 6, 0}, {3, 3, 0}, {9, 6, 3, 6, 0}, {9, 3, 3, 3, 3, 3} };
static const int k_dash_len[5] = { 0, 2, 2, 4, 6 };

/* A cosmetic line from (x0, y0) to (x1, y1) in device units, last point excluded (Bresenham
   on the logical grid, each logical pixel scale x scale surface pixels). `phase` carries the
   dash position from one segment of a polyline to the next. */
static void rt_draw_cosmetic_line(RtDC *dc, int32_t x0, int32_t y0, int32_t x1, int32_t y1, const RtPenInfo *pen, int *phase, bool include_last) {
    if (!dc->surf) return;
    int sc = dc->surf->scale;
    int dx = abs(x1 - x0), dy = -abs(y1 - y0);
    int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    int x = x0, y = y0;
    int n = RT_MAX(dx, -dy) + (include_last ? 1 : 0);
    if (n <= 0) return;
    RtSpan *sp = (RtSpan *)rt_gui_xalloc(sizeof(RtSpan) * (size_t)n * (size_t)sc);
    int ns = 0;
    int bk_ns_start = 0;
    RtSpan *bk = NULL; int nbk = 0;
    bool styled = pen->style >= 1 && pen->style <= 4;
    bool alt = pen->style == 8;
    if (styled && dc->st.bk_mode == 2) bk = (RtSpan *)rt_gui_xalloc(sizeof(RtSpan) * (size_t)n * (size_t)sc);
    (void)bk_ns_start;
    for (int i = 0; i < n; i++) {
        bool on = true;
        if (styled) {
            int total = 0;
            for (int k = 0; k < k_dash_len[pen->style]; k++) total += k_dash[pen->style][k];
            int pos = (*phase) % total, acc = 0;
            for (int k = 0; k < k_dash_len[pen->style]; k++) {
                acc += k_dash[pen->style][k];
                if (pos < acc) { on = (k % 2) == 0; break; }
            }
        } else if (alt) {
            on = ((*phase) & 1) == 0;
        }
        (*phase)++;
        int ox = (x + dc->org_x) * sc, oy = (y + dc->org_y) * sc;
        for (int k = 0; k < sc; k++) {
            if (on) { sp[ns].y = oy + k; sp[ns].x0 = ox; sp[ns].x1 = ox + sc; ns++; }
            else if (bk) { bk[nbk].y = oy + k; bk[nbk].x0 = ox; bk[nbk].x1 = ox + sc; nbk++; }
        }
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x += sx; }
        if (e2 <= dx) { err += dx; y += sy; }
    }
    RtPaint p; memset(&p, 0, sizeof(p)); p.kind = 1; p.color = pen->color; p.scale = sc;
    rt_fill_spans(dc, sp, ns, &p, dc->st.rop2);
    if (bk && nbk) {
        RtPaint b = p; b.color = rt_cr_to_px(dc->st.bk_color);
        rt_fill_spans(dc, bk, nbk, &b, dc->st.rop2);
    }
    free(bk);
    free(sp);
}

/* A wide line as a filled quadrilateral with square ends, in surface pixels. */
static void rt_draw_wide_line(RtDC *dc, double x0, double y0, double x1, double y1, const RtPenInfo *pen) {
    double dx = x1 - x0, dy = y1 - y0;
    double len = sqrt(dx * dx + dy * dy);
    double hw = pen->width_px / 2.0;
    RtPaint p; memset(&p, 0, sizeof(p)); p.kind = 1; p.color = pen->color; p.scale = dc->surf ? dc->surf->scale : 1;
    if (len < 1e-9) {
        RtPtF sq[4] = { {x0 - hw, y0 - hw}, {x0 + hw, y0 - hw}, {x0 + hw, y0 + hw}, {x0 - hw, y0 + hw} };
        int cnt = 4;
        rt_fill_polys(dc, sq, &cnt, 1, true, &p, dc->st.rop2);
        return;
    }
    double nx = -dy / len * hw, ny = dx / len * hw;
    RtPtF q[4] = { {x0 + nx, y0 + ny}, {x1 + nx, y1 + ny}, {x1 - nx, y1 - ny}, {x0 - nx, y0 - ny} };
    int cnt = 4;
    rt_fill_polys(dc, q, &cnt, 1, true, &p, dc->st.rop2);
    /* round joins and ends (PS_ENDCAP_ROUND is the default) */
    int segs = 16;
    RtPtF circ[16];
    for (int pass = 0; pass < 2; pass++) {
        double cx = pass ? x1 : x0, cy = pass ? y1 : y0;
        for (int i = 0; i < segs; i++) {
            double a = 2.0 * M_PI * i / segs;
            circ[i].x = cx + cos(a) * hw; circ[i].y = cy + sin(a) * hw;
        }
        int cs = segs;
        rt_fill_polys(dc, circ, &cs, 1, true, &p, dc->st.rop2);
    }
}

/* Device-unit point -> surface pixel center coordinates. */
static inline RtPtF rt_dc_dev_ptf(const RtDC *dc, double x, double y) {
    int sc = dc->surf ? dc->surf->scale : 1;
    RtPtF r = { (x + dc->org_x) * sc, (y + dc->org_y) * sc };
    return r;
}

/* Stroke a polyline given in device units. */
static void rt_stroke_poly(RtDC *dc, const int32_t *xy, int n, bool closed) {
    RtPenInfo pen = rt_dc_pen(dc);
    if (pen.null || n < 2) return;
    int phase = 0;
    int segs = closed ? n : n - 1;
    for (int i = 0; i < segs; i++) {
        int32_t ax = xy[2 * i], ay = xy[2 * i + 1];
        int32_t bx = xy[2 * ((i + 1) % n)], by = xy[2 * ((i + 1) % n) + 1];
        if (pen.cosmetic) rt_draw_cosmetic_line(dc, ax, ay, bx, by, &pen, &phase, false);
        else {
            /* A wide pen is centered on the line through pixel centers. */
            RtPtF a = rt_dc_dev_ptf(dc, ax + 0.5, ay + 0.5), b = rt_dc_dev_ptf(dc, bx + 0.5, by + 0.5);
            rt_draw_wide_line(dc, a.x, a.y, b.x, b.y, &pen);
        }
    }
}

/* ---- shapes ---- */
/* Points of an ellipse inscribed in [l, r) x [t, b) (device units), as surface-pixel polygon. */
static int rt_ellipse_pts(const RtDC *dc, double l, double t, double r, double b, RtPtF *out, int max) {
    double cx = (l + r) / 2.0, cy = (t + b) / 2.0, rx = (r - l) / 2.0, ry = (b - t) / 2.0;
    int n = (int)RT_MIN((double)max, RT_MAX(16.0, (rx + ry) * (dc->surf ? dc->surf->scale : 1)));
    for (int i = 0; i < n; i++) {
        double a = 2.0 * M_PI * i / n;
        out[i] = rt_dc_dev_ptf(dc, cx + cos(a) * rx, cy + sin(a) * ry);
    }
    return n;
}

/* Rectangle with the current pen and brush, in logical coordinates. */
static bool rt_gdi_rectangle(RtDC *dc, int32_t l, int32_t t, int32_t r, int32_t b) {
    RtRect d = rt_rect(rt_dc_lx(dc, l), rt_dc_ly(dc, t), rt_dc_lx(dc, r), rt_dc_ly(dc, b));
    if (d.l > d.r) { int32_t x = d.l; d.l = d.r; d.r = x; }
    if (d.t > d.b) { int32_t x = d.t; d.t = d.b; d.b = x; }
    RtPenInfo pen = rt_dc_pen(dc);
    RtPaint br = rt_dc_brush_paint(dc);
    int inset = pen.null ? 0 : (pen.cosmetic ? 1 : pen.width_log / 2);
    /* With a null pen the fill is one pixel smaller on the right and bottom, as on Windows. */
    if (pen.null) { d.r--; d.b--; }
    if (pen.style == 6 && !pen.cosmetic) inset = pen.width_log; /* PS_INSIDEFRAME */
    RtRect fill = pen.null ? d : rt_rect(d.l + inset, d.t + inset, d.r - inset, d.b - inset);
    if (!rt_rect_empty(fill)) rt_fill_px(dc, rt_dc_dev_to_px(dc, fill), &br, dc->st.rop2);
    if (!pen.null) {
        if (pen.cosmetic) {
            int32_t pts[8] = { d.l, d.t, d.r - 1, d.t, d.r - 1, d.b - 1, d.l, d.b - 1 };
            int phase = 0;
            for (int i = 0; i < 4; i++) {
                rt_draw_cosmetic_line(dc, pts[2 * i], pts[2 * i + 1], pts[(2 * i + 2) % 8], pts[(2 * i + 3) % 8], &pen, &phase, false);
            }
        } else {
            int w = pen.width_log;
            int o = pen.style == 6 ? 0 : w / 2;
            RtRect outer = rt_rect(d.l - o, d.t - o, d.r - o + w - 1 + (w == 1), d.b - o + w - 1 + (w == 1));
            if (pen.style == 6) outer = d;
            RtPaint pp; memset(&pp, 0, sizeof(pp)); pp.kind = 1; pp.color = pen.color; pp.scale = 1;
            rt_fill_px(dc, rt_dc_dev_to_px(dc, rt_rect(outer.l, outer.t, outer.r, outer.t + w)), &pp, dc->st.rop2);
            rt_fill_px(dc, rt_dc_dev_to_px(dc, rt_rect(outer.l, outer.b - w, outer.r, outer.b)), &pp, dc->st.rop2);
            rt_fill_px(dc, rt_dc_dev_to_px(dc, rt_rect(outer.l, outer.t + w, outer.l + w, outer.b - w)), &pp, dc->st.rop2);
            rt_fill_px(dc, rt_dc_dev_to_px(dc, rt_rect(outer.r - w, outer.t + w, outer.r, outer.b - w)), &pp, dc->st.rop2);
        }
    }
    return true;
}

static bool rt_gdi_ellipse(RtDC *dc, int32_t l, int32_t t, int32_t r, int32_t b) {
    double dl = rt_dc_lx(dc, l), dt = rt_dc_ly(dc, t), dr = rt_dc_lx(dc, r), db = rt_dc_ly(dc, b);
    RtPtF pts[1024];
    RtPenInfo pen = rt_dc_pen(dc);
    RtPaint br = rt_dc_brush_paint(dc);
    double in = pen.null ? 0.5 : 0.5;
    int n = rt_ellipse_pts(dc, dl + in, dt + in, dr - in, db - in, pts, 1024);
    rt_fill_polys(dc, pts, &n, 1, false, &br, dc->st.rop2);
    if (!pen.null) {
        int32_t *xy = (int32_t *)rt_gui_xalloc(sizeof(int32_t) * 2 * (size_t)n);
        int sc = dc->surf ? dc->surf->scale : 1;
        for (int i = 0; i < n; i++) { xy[2 * i] = (int32_t)floor(pts[i].x / sc - dc->org_x); xy[2 * i + 1] = (int32_t)floor(pts[i].y / sc - dc->org_y); }
        rt_stroke_poly(dc, xy, n, true);
        free(xy);
    }
    return true;
}

/* ---- blits ----
   Source pixels are sampled with nearest-neighbor scaling between surfaces of different
   scales and for StretchBlt. A monochrome source becomes the destination's text color (0
   bits) and background color (1 bits); a color source going into a monochrome destination
   becomes 1 where it matches the source DC's background color. */
typedef struct {
    const RtSurf *surf;
    bool mono_src;
    bool mono_dst;
    uint32_t fg, bg;       /* mono -> color */
    uint32_t src_bk;       /* color -> mono */
} RtBlitSrc;

static bool rt_dc_is_mono(RtDC *dc) {
    if (dc->kind != RT_DC_MEMORY) return false;
    RtGdiObj *b = rt_gdi_get(dc->st.bitmap, RT_GO_BITMAP);
    return b && b->u.bmp.bpp == 1;
}

/* Generic stretch blit in device units with ROP3. `sdc` may be NULL for pattern-only ROPs. */
static bool rt_gdi_stretch_blt(RtDC *ddc, int32_t dx, int32_t dy, int32_t dw, int32_t dh,
                               RtDC *sdc, int32_t sx, int32_t sy, int32_t sw, int32_t sh, uint32_t rop) {
    if (!ddc->surf) return false;
    uint8_t r3 = (uint8_t)(rop >> 16);
    bool uses_src = ((r3 >> 2) ^ r3) & 0x33;
    bool uses_pat = ((r3 >> 4) ^ r3) & 0x0F;
    if (uses_src && (!sdc || !sdc->surf)) { g_last_error = 6; return false; }
    if (dw == 0 || dh == 0) return true;
    bool mirror_x = (dw < 0) != (sw < 0), mirror_y = (dh < 0) != (sh < 0);
    if (dw < 0) { dx += dw; dw = -dw; }
    if (dh < 0) { dy += dh; dh = -dh; }
    if (sw < 0) { sx += sw; sw = -sw; }
    if (sh < 0) { sy += sh; sh = -sh; }
    RtPaint pat = uses_pat ? rt_dc_brush_paint(ddc) : (RtPaint){0};
    if (uses_pat && pat.kind == 0) { pat.kind = 1; pat.color = 0; } /* a null brush reads as black */
    int dsc = ddc->surf->scale;
    RtRect dpx = rt_dc_dev_to_px(ddc, rt_rect(dx, dy, dx + dw, dy + dh));
    const RtRgn *eff = rt_dc_eff(ddc);
    RtBlitSrc src; memset(&src, 0, sizeof(src));
    int ssc = 1, sox = 0, soy = 0;
    if (uses_src) {
        src.surf = sdc->surf;
        src.mono_src = rt_dc_is_mono(sdc);
        src.mono_dst = rt_dc_is_mono(ddc);
        src.fg = rt_cr_to_px(ddc->st.text_color);
        src.bg = rt_cr_to_px(ddc->st.bk_color);
        src.src_bk = rt_cr_to_px(sdc->st.bk_color);
        ssc = sdc->surf->scale;
        sox = sdc->org_x; soy = sdc->org_y;
    }
    RtSurf *ds = ddc->surf;
    bool same = uses_src && src.surf == ds;
    /* Overlapping copies within one surface read from a snapshot. */
    uint32_t *snap = NULL;
    int snap_w = 0;
    RtRect sarea = rt_rect(0, 0, 0, 0);
    if (same) {
        sarea = rt_rect((sx + sox) * ssc, (sy + soy) * ssc, (sx + sw + sox) * ssc, (sy + sh + soy) * ssc);
        sarea = rt_rect_isect(sarea, rt_rect(0, 0, ds->w, ds->h));
        snap_w = sarea.r - sarea.l;
        if (snap_w > 0 && sarea.b > sarea.t) {
            snap = (uint32_t *)rt_gui_xalloc((size_t)snap_w * (size_t)(sarea.b - sarea.t) * 4);
            for (int y = sarea.t; y < sarea.b; y++) memcpy(snap + (size_t)(y - sarea.t) * snap_w, rt_surf_row(ds, y) + sarea.l, (size_t)snap_w * 4);
        }
    }
    bool locked = ds->hwnd != 0;
    if (locked) pthread_mutex_lock(&ds->mu);
    bool src_locked = uses_src && !same && src.surf->hwnd != 0;
    if (src_locked) pthread_mutex_lock(&((RtSurf *)src.surf)->mu);
    for (int i = 0; i < eff->n; i++) {
        RtRect r = rt_rect_isect(dpx, eff->r[i]);
        if (rt_rect_empty(r)) continue;
        for (int y = r.t; y < r.b; y++) {
            uint32_t *drow = rt_surf_row(ds, y);
            /* destination pixel center -> source device units */
            double fy = ((y + 0.5) / dsc - ddc->org_y - dy) / dh;
            if (mirror_y) fy = 1.0 - fy;
            int syp = 0;
            const uint32_t *srow = NULL;
            if (uses_src) {
                syp = (int)floor(((sy + fy * sh) + soy) * ssc);
                if (same) {
                    if (syp >= sarea.t && syp < sarea.b && snap) srow = snap + (size_t)(syp - sarea.t) * snap_w - sarea.l;
                } else if (syp >= 0 && syp < src.surf->h) srow = rt_surf_row(src.surf, syp);
            }
            for (int x = r.l; x < r.r; x++) {
                uint32_t s = 0, p = 0, d = drow[x] & 0xFFFFFFu;
                if (uses_src) {
                    double fx = ((x + 0.5) / dsc - ddc->org_x - dx) / dw;
                    if (mirror_x) fx = 1.0 - fx;
                    int sxp = (int)floor(((sx + fx * sw) + sox) * ssc);
                    bool in = srow && (same ? (sxp >= sarea.l && sxp < sarea.r) : (sxp >= 0 && sxp < src.surf->w));
                    s = in ? (srow[sxp] & 0xFFFFFFu) : 0xFFFFFFu;
                    if (src.mono_src && !src.mono_dst) s = s ? src.bg : src.fg;
                    else if (!src.mono_src && src.mono_dst) s = (s == src.src_bk) ? 0xFFFFFFu : 0;
                }
                if (uses_pat && !rt_paint_at(&pat, x, y, &p)) p = d;
                uint32_t v = rt_rop3(r3, p, s, d);
                if (rt_dc_is_mono(ddc)) v = v ? 0xFFFFFFu : 0;
                drow[x] = v;
            }
        }
        rt_dc_damage(ddc, r);
    }
    if (src_locked) pthread_mutex_unlock(&((RtSurf *)src.surf)->mu);
    if (locked) pthread_mutex_unlock(&ds->mu);
    free(snap);
    return true;
}

/* ---- DIB conversion ----
   `bi` is a BITMAPINFO in guest memory. Supports 1, 4, 8, 16, 24 and 32 bits per pixel, BI_RGB
   and BI_BITFIELDS, top-down and bottom-up, and DIB_RGB_COLORS. DIB_PAL_COLORS indexes the
   default palette. */
typedef struct {
    int w, h, bpp, comp;
    bool top_down;
    int stride;           /* bytes per row */
    uint32_t masks[3];
    uint32_t pal[256];
    int npal;
    int hdr;              /* header size */
} RtDibInfo;

static int rt_mask_shift(uint32_t m) { int s = 0; if (!m) return 0; while (!(m & 1u)) { m >>= 1; s++; } return s; }
static int rt_mask_bits(uint32_t m) { int n = 0; while (m) { n += (int)(m & 1u); m >>= 1; } return n; }

static bool rt_dib_parse(const uint8_t *bi, uint32_t usage, RtDibInfo *d) {
    if (!bi) return false;
    memset(d, 0, sizeof(*d));
    uint32_t sz = rd32((uint64_t)(uintptr_t)bi);
    if (sz == 12) { /* BITMAPCOREHEADER */
        uint16_t w, h, planes, bpp;
        memcpy(&w, bi + 4, 2); memcpy(&h, bi + 6, 2); memcpy(&planes, bi + 8, 2); memcpy(&bpp, bi + 10, 2);
        d->w = w; d->h = h; d->bpp = bpp; d->comp = 0; d->hdr = 12;
        d->top_down = false;
        if (bpp <= 8) {
            d->npal = 1 << bpp;
            for (int i = 0; i < d->npal; i++) { const uint8_t *q = bi + 12 + 3 * i; d->pal[i] = ((uint32_t)q[2] << 16) | ((uint32_t)q[1] << 8) | q[0]; }
        }
    } else {
        if (sz < 40) return false;
        int32_t w, h; uint16_t bpp; uint32_t comp, used;
        memcpy(&w, bi + 4, 4); memcpy(&h, bi + 8, 4); memcpy(&bpp, bi + 14, 2); memcpy(&comp, bi + 16, 4); memcpy(&used, bi + 32, 4);
        d->w = w; d->h = h < 0 ? -h : h; d->top_down = h < 0; d->bpp = bpp; d->comp = (int)comp; d->hdr = (int)sz;
        if (w <= 0 || h == 0) return false;
        const uint8_t *after = bi + sz;
        if (comp == 3 || comp == 6) { /* BI_BITFIELDS, BI_ALPHABITFIELDS */
            if (sz >= 52) { memcpy(d->masks, bi + 40, 12); }
            else { memcpy(d->masks, after, 12); after += (comp == 6) ? 16 : 12; }
        } else if (comp == 0) {
            if (bpp == 16) { d->masks[0] = 0x7C00; d->masks[1] = 0x03E0; d->masks[2] = 0x001F; }
            else if (bpp >= 24) { d->masks[0] = 0xFF0000; d->masks[1] = 0xFF00; d->masks[2] = 0xFF; }
        } else {
            return false; /* RLE and JPEG/PNG DIBs are not decoded */
        }
        if (bpp <= 8) {
            d->npal = used ? (int)RT_MIN(used, 256u) : (1 << bpp);
            for (int i = 0; i < d->npal; i++) {
                if (usage == 1) { /* DIB_PAL_COLORS */
                    uint16_t ix; memcpy(&ix, after + 2 * i, 2);
                    static const uint32_t vga[16] = { 0x000000, 0x800000, 0x008000, 0x808000, 0x000080, 0x800080, 0x008080, 0xC0C0C0,
                        0x808080, 0xFF0000, 0x00FF00, 0xFFFF00, 0x0000FF, 0xFF00FF, 0x00FFFF, 0xFFFFFF };
                    d->pal[i] = vga[ix & 15];
                } else {
                    uint32_t q; memcpy(&q, after + 4 * i, 4);
                    d->pal[i] = q & 0xFFFFFFu;
                }
            }
        }
    }
    if (!(d->bpp == 1 || d->bpp == 4 || d->bpp == 8 || d->bpp == 16 || d->bpp == 24 || d->bpp == 32)) return false;
    d->stride = ((d->w * d->bpp + 31) / 32) * 4;
    return true;
}
/* Pixel (x, y), y counted from the top, of DIB bits. */
static inline uint32_t rt_dib_get(const RtDibInfo *d, const uint8_t *bits, int x, int y) {
    int row = d->top_down ? y : d->h - 1 - y;
    const uint8_t *p = bits + (size_t)row * (size_t)d->stride;
    switch (d->bpp) {
    case 1: return d->pal[(p[x >> 3] >> (7 - (x & 7))) & 1];
    case 4: return d->pal[(p[x >> 1] >> ((x & 1) ? 0 : 4)) & 15];
    case 8: return d->pal[p[x]];
    case 16: {
        uint16_t v; memcpy(&v, p + 2 * x, 2);
        uint32_t r = (v & d->masks[0]) >> rt_mask_shift(d->masks[0]), g = (v & d->masks[1]) >> rt_mask_shift(d->masks[1]), b = (v & d->masks[2]) >> rt_mask_shift(d->masks[2]);
        int rb = rt_mask_bits(d->masks[0]), gb = rt_mask_bits(d->masks[1]), bb = rt_mask_bits(d->masks[2]);
        r = rb ? (r * 255u / ((1u << rb) - 1)) : 0; g = gb ? (g * 255u / ((1u << gb) - 1)) : 0; b = bb ? (b * 255u / ((1u << bb) - 1)) : 0;
        return (r << 16) | (g << 8) | b;
    }
    case 24: return ((uint32_t)p[3 * x + 2] << 16) | ((uint32_t)p[3 * x + 1] << 8) | p[3 * x];
    default: {
        uint32_t v; memcpy(&v, p + 4 * x, 4);
        if (d->comp == 0) return v; /* the high byte is the alpha that AlphaBlend and icons use */
        uint32_t r = (v & d->masks[0]) >> rt_mask_shift(d->masks[0]), g = (v & d->masks[1]) >> rt_mask_shift(d->masks[1]), b = (v & d->masks[2]) >> rt_mask_shift(d->masks[2]);
        int rb = rt_mask_bits(d->masks[0]);
        if (rb > 8) { r >>= (rb - 8); g >>= (rb - 8); b >>= (rb - 8); }
        return ((r & 255u) << 16) | ((g & 255u) << 8) | (b & 255u);
    }
    }
}
static inline int rt_dib_nearest(const RtDibInfo *d, uint32_t px) {
    int best = 0; uint32_t bd = ~0u;
    for (int i = 0; i < d->npal; i++) {
        int dr = (int)((px >> 16) & 255) - (int)((d->pal[i] >> 16) & 255);
        int dg = (int)((px >> 8) & 255) - (int)((d->pal[i] >> 8) & 255);
        int db = (int)(px & 255) - (int)(d->pal[i] & 255);
        uint32_t dd = (uint32_t)(dr * dr + dg * dg + db * db);
        if (dd < bd) { bd = dd; best = i; }
    }
    return best;
}
static inline void rt_dib_put(const RtDibInfo *d, uint8_t *bits, int x, int y, uint32_t px) {
    int row = d->top_down ? y : d->h - 1 - y;
    uint8_t *p = bits + (size_t)row * (size_t)d->stride;
    switch (d->bpp) {
    case 1: { int v = rt_dib_nearest(d, px); if (v) p[x >> 3] |= (uint8_t)(0x80u >> (x & 7)); else p[x >> 3] &= (uint8_t)~(0x80u >> (x & 7)); break; }
    case 4: { int v = rt_dib_nearest(d, px); if (x & 1) p[x >> 1] = (uint8_t)((p[x >> 1] & 0xF0u) | v); else p[x >> 1] = (uint8_t)((p[x >> 1] & 0x0Fu) | (v << 4)); break; }
    case 8: p[x] = (uint8_t)rt_dib_nearest(d, px); break;
    case 16: {
        uint32_t r = (px >> 16) & 255, g = (px >> 8) & 255, b = px & 255;
        int rb = rt_mask_bits(d->masks[0]), gb = rt_mask_bits(d->masks[1]), bb = rt_mask_bits(d->masks[2]);
        uint16_t v = (uint16_t)(((r >> (8 - rb)) << rt_mask_shift(d->masks[0])) | ((g >> (8 - gb)) << rt_mask_shift(d->masks[1])) | ((b >> (8 - bb)) << rt_mask_shift(d->masks[2])));
        memcpy(p + 2 * x, &v, 2);
        break;
    }
    case 24: p[3 * x] = (uint8_t)px; p[3 * x + 1] = (uint8_t)(px >> 8); p[3 * x + 2] = (uint8_t)(px >> 16); break;
    default: {
        uint32_t v = px;
        if (d->comp == 3) {
            v = (((px >> 16) & 255) << rt_mask_shift(d->masks[0])) | (((px >> 8) & 255) << rt_mask_shift(d->masks[1])) | ((px & 255) << rt_mask_shift(d->masks[2]));
        }
        memcpy(p + 4 * x, &v, 4);
        break;
    }
    }
}

/* ---- bitmaps ---- */
static RtBitmap *rt_bmp_get(uint64_t h) {
    RtGdiObj *o = rt_gdi_get(h, RT_GO_BITMAP);
    return o ? &o->u.bmp : NULL;
}

/* A device-dependent bitmap of logical size w x h: monochrome (bpp 1) or screen color at the
   backing scale. */
static uint64_t rt_bmp_new_ddb(int w, int h, int bpp) {
    if (w < 0 || h < 0 || (int64_t)w * h > 0x10000000LL) { g_last_error = 87; return 0; }
    RtGdiObj *o;
    uint64_t hb = rt_gdi_alloc(RT_GO_BITMAP, &o);
    if (!o) return 0;
    RtBitmap *b = &o->u.bmp;
    int scale = bpp == 1 ? 1 : g_gui_scale;
    b->surf = rt_surf_new(RT_MAX(w, 1) * scale, RT_MAX(h, 1) * scale, scale);
    if (bpp == 1) for (int i = 0; i < b->surf->w * b->surf->h; i++) b->surf->px[i] = 0; /* black */
    b->bpp = bpp == 1 ? 1 : 32;
    b->w = w; b->h = h;
    b->width_bytes = bpp == 1 ? ((w + 15) / 16) * 2 : w * 4;
    return hb;
}

/* Copy `lines` scan lines from `start` (DIB order: counted from the bottom of a bottom-up DIB)
   into a bitmap's surface. `bits` holds just those lines, the first one first. */
static void rt_bmp_set_from_dib(RtBitmap *b, const RtDibInfo *di, const uint8_t *bits, int start, int lines) {
    int sc = b->surf->scale;
    RtDibInfo dk = *di;
    dk.h = lines; dk.top_down = true;
    for (int k = 0; k < lines; k++) {
        int scan = start + k;
        if (scan < 0 || scan >= di->h) continue;
        int y = di->top_down ? scan : (di->h - 1 - scan);
        if (y >= b->h) continue;
        for (int x = 0; x < b->w && x < di->w; x++) {
            uint32_t v = rt_dib_get(&dk, bits, x, k);
            if (b->bpp == 1) v = ((((v >> 16) & 255) + ((v >> 8) & 255) + (v & 255)) >= 384) ? 0xFFFFFFu : 0;
            for (int m = 0; m < sc; m++) {
                uint32_t *row = rt_surf_row(b->surf, y * sc + m);
                for (int q = 0; q < sc; q++) row[x * sc + q] = v;
            }
        }
    }
}

/* ---- the GDI calls ---- */
#define RT_GDI_DC(var, h, fail) RtDC *var = rt_dc_get(h); if (!var) { rt_gdi_unlock(); g_last_error = 6; return fail; }

static uint64_t rt_gdi_select(uint64_t hdc, uint64_t hobj);
static void rt_font_free(struct RtFontObj *f); /* text.c */

static bool rt_gdi_delete(uint64_t h) {
    rt_gdi_lock();
    RtGdiObj *o = rt_gdi_get(h, 0);
    if (!o) { rt_gdi_unlock(); g_last_error = 6; return false; }
    if (o->stock) { rt_gdi_unlock(); return true; }
    switch (o->type) {
    case RT_GO_BITMAP:
        /* A bitmap selected into a DC is not deleted. */
        if (o->u.bmp.selected_dc && rt_dc_get(o->u.bmp.selected_dc)) { rt_gdi_unlock(); return false; }
        rt_surf_free(o->u.bmp.surf);
        if (o->u.bmp.dib && o->u.bmp.bits && !o->u.bmp.section) free(o->u.bmp.bits);
        break;
    case RT_GO_BRUSH:
        rt_surf_free(o->u.brush.pat);
        break;
    case RT_GO_FONT:
        rt_font_free(o->font);
        break;
    case RT_GO_REGION:
        rt_rgn_free(&o->rgn);
        break;
    case RT_GO_DC: case RT_GO_MEMDC:
        rt_gdi_unlock();
        g_last_error = 6;
        return false;
    default: break;
    }
    o->type = RT_GO_FREE;
    rt_gdi_unlock();
    return true;
}

/* SelectObject. Returns the previous object, HGDI_ERROR (~0) or 0 on failure; for a region
   the region complexity. */
static uint64_t rt_gdi_select(uint64_t hdc, uint64_t hobj) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(hdc);
    RtGdiObj *o = rt_gdi_get(hobj, 0);
    if (!dc || !o) { rt_gdi_unlock(); g_last_error = 6; return 0; }
    uint64_t prev = 0;
    switch (o->type) {
    case RT_GO_PEN: case RT_GO_EXTPEN: prev = dc->st.pen; dc->st.pen = hobj; break;
    case RT_GO_BRUSH: prev = dc->st.brush; dc->st.brush = hobj; break;
    case RT_GO_FONT: prev = dc->st.font; dc->st.font = hobj; break;
    case RT_GO_PAL: prev = dc->st.palette; dc->st.palette = hobj; break;
    case RT_GO_REGION: {
        /* Selecting a region sets the clip region to a copy of it (device units). */
        rt_rgn_copy(&dc->st.clip, &o->rgn);
        dc->st.has_clip = true;
        rt_dc_invalidate_clip(dc);
        prev = (uint64_t)rt_rgn_kind(&dc->st.clip);
        break;
    }
    case RT_GO_BITMAP: {
        if (dc->kind != RT_DC_MEMORY) { rt_gdi_unlock(); return 0; }
        RtBitmap *b = &o->u.bmp;
        if (b->selected_dc && b->selected_dc != hdc && rt_dc_get(b->selected_dc)) { rt_gdi_unlock(); return 0; }
        RtBitmap *old = rt_bmp_get(dc->st.bitmap);
        if (old && old->selected_dc == hdc) old->selected_dc = 0;
        prev = dc->st.bitmap;
        dc->st.bitmap = hobj;
        if (!o->stock) b->selected_dc = hdc;
        dc->surf = b->surf;
        dc->dev_w = b->w; dc->dev_h = b->h;
        rt_rgn_set_rect(&dc->vis, rt_rect(0, 0, b->w, b->h));
        rt_dc_invalidate_clip(dc);
        break;
    }
    default: rt_gdi_unlock(); return 0;
    }
    rt_gdi_unlock();
    return prev;
}

static uint64_t rt_gdi_create_compatible_dc(uint64_t hdc) {
    rt_gdi_lock();
    if (hdc && !rt_dc_get(hdc)) { rt_gdi_unlock(); g_last_error = 6; return 0; }
    RtDC *dc;
    uint64_t h = rt_dc_new(RT_DC_MEMORY, &dc);
    if (h) {
        RtBitmap *b = rt_bmp_get(g_stock_bitmap);
        dc->st.bitmap = g_stock_bitmap;
        dc->surf = b ? b->surf : NULL;
        dc->dev_w = 1; dc->dev_h = 1;
        rt_rgn_set_rect(&dc->vis, rt_rect(0, 0, 1, 1));
    }
    rt_gdi_unlock();
    return h;
}

static bool rt_bmp_shadowed(const RtBitmap *b);
static void rt_bmp_dib_info(const RtBitmap *b, RtDibInfo *di);

/* GetPixel / SetPixel in logical coordinates. */
static uint32_t rt_gdi_get_pixel(uint64_t hdc, int32_t x, int32_t y) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(hdc);
    if (!dc || !dc->surf) { rt_gdi_unlock(); return 0xFFFFFFFFu; } /* CLR_INVALID */
    int32_t dx = rt_dc_lx(dc, x), dy = rt_dc_ly(dc, y);
    if (!rt_rgn_has(&dc->vis, dx, dy) || (dc->st.has_clip && !rt_rgn_has(&dc->st.clip, dx, dy))) { rt_gdi_unlock(); return 0xFFFFFFFFu; }
    int sc = dc->surf->scale;
    int px = (dx + dc->org_x) * sc, py = (dy + dc->org_y) * sc;
    uint32_t v = 0xFFFFFFFFu;
    RtBitmap *shadowed = dc->kind == RT_DC_MEMORY ? rt_bmp_get(dc->st.bitmap) : NULL;
    if (shadowed && !rt_bmp_shadowed(shadowed)) shadowed = NULL;
    if (shadowed && px >= 0 && py >= 0 && px < shadowed->w && py < shadowed->h) {
        /* A DIB section the app may have written: read its bits, not the shadow surface. */
        RtDibInfo di; rt_bmp_dib_info(shadowed, &di);
        v = rt_px_to_cr(rt_dib_get(&di, (const uint8_t *)shadowed->bits, px, py) & 0xFFFFFFu);
    } else if (!shadowed && px >= 0 && py >= 0 && px < dc->surf->w && py < dc->surf->h) {
        if (dc->surf->hwnd) pthread_mutex_lock(&dc->surf->mu);
        v = rt_px_to_cr(rt_surf_row(dc->surf, py)[px] & 0xFFFFFFu);
        if (dc->surf->hwnd) pthread_mutex_unlock(&dc->surf->mu);
    }
    rt_gdi_unlock();
    return v;
}
static uint32_t rt_gdi_set_pixel(uint64_t hdc, int32_t x, int32_t y, uint32_t cr) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(hdc);
    if (!dc || !dc->surf) { rt_gdi_unlock(); return 0xFFFFFFFFu; }
    int32_t dx = rt_dc_lx(dc, x), dy = rt_dc_ly(dc, y);
    uint32_t px = rt_cr_to_px(cr);
    if (rt_dc_is_mono(dc)) px = (cr & 0xFFFFFFu) == 0 ? 0 : 0xFFFFFFu;
    RtRect at = rt_dc_dev_to_px(dc, rt_rect(dx, dy, dx + 1, dy + 1));
    /* -1 for a point outside the bitmap or the clip region, as Windows returns */
    if (!rt_rgn_hits_rect(rt_dc_eff(dc), at)) { rt_gdi_unlock(); return 0xFFFFFFFFu; }
    rt_fill_px_color(dc, at, px, 13);
    rt_gdi_unlock();
    return rt_px_to_cr(px);
}

/* FillRect with a brush (or a COLOR_* index + 1). */
static uint64_t rt_gui_sys_color_brush(int index); /* sys.c */
static RtBitmap *rt_dc_dib_begin(RtDC *dc);
static void rt_dc_dib_end(RtBitmap *b);
static bool rt_gdi_fill_rect(uint64_t hdc, RtRect r, uint64_t hbr) {
    if (hbr && hbr <= 31) hbr = rt_gui_sys_color_brush((int)hbr - 1);
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(hdc);
    if (!dc) { rt_gdi_unlock(); g_last_error = 6; return false; }
    uint64_t saved = dc->st.brush;
    if (!rt_gdi_get(hbr, RT_GO_BRUSH)) { rt_gdi_unlock(); g_last_error = 6; return false; }
    dc->st.brush = hbr;
    RtPaint p = rt_dc_brush_paint(dc);
    dc->st.brush = saved;
    RtRect d = rt_rect(rt_dc_lx(dc, r.l), rt_dc_ly(dc, r.t), rt_dc_lx(dc, r.r), rt_dc_ly(dc, r.b));
    RtBitmap *dib = rt_dc_dib_begin(dc); /* a DIB section the surface only shadows */
    rt_fill_px(dc, rt_dc_dev_to_px(dc, d), &p, 13);
    rt_dc_dib_end(dib);
    rt_gdi_unlock();
    return true;
}

/* GetObject for bitmaps: BITMAP (32 bytes) or DIBSECTION (104 bytes). */
static int rt_gdi_get_object_bitmap(RtBitmap *b, int cb, uint8_t *out) {
    if (!out) return b->dib ? 104 : 32;
    if (cb < 24) return 0;
    uint8_t bm[32]; memset(bm, 0, sizeof(bm));
    int32_t w = b->w, h = b->h, wb = b->width_bytes;
    uint16_t planes = 1, bpp = (uint16_t)b->bpp;
    memcpy(bm + 4, &w, 4); memcpy(bm + 8, &h, 4); memcpy(bm + 12, &wb, 4);
    memcpy(bm + 16, &planes, 2); memcpy(bm + 18, &bpp, 2);
    if (b->dib) { uint64_t p = (uint64_t)(uintptr_t)b->bits; memcpy(bm + 24, &p, 8); }
    int n = RT_MIN(cb, 32);
    memcpy(out, bm, (size_t)n);
    if (b->dib && cb >= 104) {
        memcpy(out + 32, b->bih, 40);
        memcpy(out + 72, b->masks, 12);
        memset(out + 84, 0, 20);
        memcpy(out + 88, &b->section, 8);
        return 104;
    }
    return n;
}

/* CreateDIBSection: the bits are guest-visible; 32bpp sections are drawn in place, the others
   through a shadow surface that is converted on every GDI read and write. */
static void rt_dib_section_pull(RtBitmap *b); /* bits -> shadow */
static void rt_dib_section_push(RtBitmap *b); /* shadow -> bits */

/* DIB section bits: zeroed and page-aligned, from the heap, which for x86 guests is the guest
   arena, so the address CreateDIBSection returns is one the guest can use. */
static void *rt_dib_bits_alloc(size_t bytes) {
    size_t n = (RT_MAX(bytes, (size_t)1) + 4095u) & ~(size_t)4095u;
    void *p = aligned_alloc(4096, n);
    if (p) memset(p, 0, n);
    return p;
}

static uint64_t rt_gdi_create_dib_section(uint64_t hdc, const uint8_t *bi, uint32_t usage, uint64_t *ppbits, uint64_t section, uint32_t offset) {
    (void)hdc;
    RtDibInfo di;
    if (!rt_dib_parse(bi, usage, &di)) { g_last_error = 87; return 0; }
    size_t bytes = (size_t)di.stride * (size_t)di.h;
    void *bits;
    if (section) {
        /* shortcut: a file-mapping section is not mapped into the bitmap; the bits are private
           memory, add the mapping when an app shares DIB bits through a section. */
        bits = rt_dib_bits_alloc(bytes);
        (void)offset;
    } else {
        bits = rt_dib_bits_alloc(bytes);
    }
    if (!bits) { g_last_error = 8; return 0; }
    rt_gdi_lock();
    RtGdiObj *o;
    uint64_t hb = rt_gdi_alloc(RT_GO_BITMAP, &o);
    if (!o) { rt_gdi_unlock(); free(bits); return 0; }
    RtBitmap *b = &o->u.bmp;
    b->dib = true; b->bits = bits; b->bpp = di.bpp; b->w = di.w; b->h = di.h; b->width_bytes = di.stride;
    b->section = 0;
    memset(b->bih, 0, 40);
    memcpy(b->bih, bi, RT_MIN(40, rd32((uint64_t)(uintptr_t)bi) >= 40 ? 40 : 12));
    if (rd32((uint64_t)(uintptr_t)bi) < 40) { /* store a BITMAPINFOHEADER for GetObject */
        uint32_t hs = 40; int32_t w = di.w, h = di.h; uint16_t one = 1, bc = (uint16_t)di.bpp;
        memcpy(b->bih, &hs, 4); memcpy(b->bih + 4, &w, 4); memcpy(b->bih + 8, &h, 4); memcpy(b->bih + 12, &one, 2); memcpy(b->bih + 14, &bc, 2);
    }
    uint32_t img = (uint32_t)bytes; memcpy(b->bih + 20, &img, 4);
    memcpy(b->masks, di.masks, 12);
    b->ncolors = di.npal;
    memcpy(b->colors, di.pal, sizeof(di.pal));
    if (di.bpp == 32 && di.comp == 0) b->surf = rt_surf_wrap((uint32_t *)bits, di.w, di.h, !di.top_down);
    else b->surf = rt_surf_new(di.w, di.h, 1);
    rt_gdi_unlock();
    if (ppbits) *ppbits = (uint64_t)(uintptr_t)bits;
    return hb;
}

static bool rt_bmp_shadowed(const RtBitmap *b) { return b->dib && !(b->bpp == 32 && b->surf && !b->surf->own); }
static void rt_bmp_dib_info(const RtBitmap *b, RtDibInfo *di) {
    memset(di, 0, sizeof(*di));
    int32_t h; memcpy(&h, b->bih + 8, 4);
    uint32_t comp; memcpy(&comp, b->bih + 16, 4);
    di->w = b->w; di->h = b->h; di->bpp = b->bpp; di->top_down = h < 0; di->comp = (int)comp;
    di->stride = b->width_bytes;
    memcpy(di->masks, b->masks, 12);
    di->npal = b->ncolors;
    memcpy(di->pal, b->colors, sizeof(di->pal));
    if (comp == 0 && b->bpp == 16) { di->masks[0] = 0x7C00; di->masks[1] = 0x03E0; di->masks[2] = 0x1F; }
}
static void rt_dib_section_pull(RtBitmap *b) {
    if (!rt_bmp_shadowed(b)) return;
    RtDibInfo di; rt_bmp_dib_info(b, &di);
    for (int y = 0; y < b->h; y++) {
        uint32_t *row = rt_surf_row(b->surf, y);
        for (int x = 0; x < b->w; x++) row[x] = rt_dib_get(&di, (const uint8_t *)b->bits, x, y);
    }
}
static void rt_dib_section_push(RtBitmap *b) {
    if (!rt_bmp_shadowed(b)) return;
    RtDibInfo di; rt_bmp_dib_info(b, &di);
    for (int y = 0; y < b->h; y++) {
        uint32_t *row = rt_surf_row(b->surf, y);
        for (int x = 0; x < b->w; x++) rt_dib_put(&di, (uint8_t *)b->bits, x, y, row[x]);
    }
}
/* Around a GDI operation on a DC whose target may be a shadowed DIB section. */
static RtBitmap *rt_dc_dib_begin(RtDC *dc) {
    if (dc->kind != RT_DC_MEMORY) return NULL;
    RtBitmap *b = rt_bmp_get(dc->st.bitmap);
    if (b && rt_bmp_shadowed(b)) { rt_dib_section_pull(b); return b; }
    return NULL;
}
static void rt_dc_dib_end(RtBitmap *b) { if (b) rt_dib_section_push(b); }

/* GetDIBits: copy `lines` scan lines from `start` (counted from the bottom for bottom-up
   DIBs) of bitmap `hbm` into `bits` in the format `bi` describes. With bits == NULL it fills
   in the header. Returns the lines copied. */
static int rt_gdi_get_dibits(uint64_t hdc, uint64_t hbm, uint32_t start, uint32_t lines, uint8_t *bits, uint8_t *bi, uint32_t usage) {
    (void)hdc;
    rt_gdi_lock();
    RtBitmap *b = rt_bmp_get(hbm);
    if (!b || !bi) { rt_gdi_unlock(); g_last_error = 87; return 0; }
    uint32_t hs = rd32((uint64_t)(uintptr_t)bi);
    if (hs < 40) { rt_gdi_unlock(); g_last_error = 87; return 0; }
    uint16_t want_bpp; memcpy(&want_bpp, bi + 14, 2);
    if (want_bpp == 0) {
        /* Fill in the bitmap's format. */
        int32_t w = b->w, h = b->h; uint16_t planes = 1, bpp = (uint16_t)(b->bpp == 1 ? 1 : (b->dib ? b->bpp : 32));
        uint32_t comp = 0, img = (uint32_t)(((w * bpp + 31) / 32) * 4 * h);
        memcpy(bi + 4, &w, 4); memcpy(bi + 8, &h, 4); memcpy(bi + 12, &planes, 2); memcpy(bi + 14, &bpp, 2);
        memcpy(bi + 16, &comp, 4); memcpy(bi + 20, &img, 4);
        rt_gdi_unlock();
        return 1;
    }
    RtDibInfo di;
    uint32_t saved_used = 0;
    memcpy(&saved_used, bi + 32, 4);
    if (!rt_dib_parse(bi, usage, &di)) { rt_gdi_unlock(); g_last_error = 87; return 0; }
    if (di.bpp <= 8) {
        /* Fill the color table: the bitmap's own, or a standard one. */
        di.npal = 1 << di.bpp;
        for (int i = 0; i < di.npal; i++) {
            uint32_t v;
            if (b->dib && b->ncolors > i) v = b->colors[i];
            else if (di.bpp == 1) v = i ? 0xFFFFFFu : 0;
            else if (di.bpp == 4) { static const uint32_t vga[16] = { 0x000000, 0x800000, 0x008000, 0x808000, 0x000080, 0x800080, 0x008080, 0xC0C0C0, 0x808080, 0xFF0000, 0x00FF00, 0xFFFF00, 0x0000FF, 0xFF00FF, 0x00FFFF, 0xFFFFFF }; v = vga[i]; }
            else v = ((uint32_t)((i >> 5) * 255 / 7) << 16) | ((uint32_t)(((i >> 2) & 7) * 255 / 7) << 8) | (uint32_t)((i & 3) * 255 / 3);
            di.pal[i] = v;
            memcpy(bi + hs + 4 * i, &v, 4);
        }
    }
    (void)saved_used;
    if (!bits) { rt_gdi_unlock(); return (int)di.h; }
    if (b->dib) rt_dib_section_pull(b);
    int sc = b->surf->scale;
    int copied = 0;
    RtDibInfo dk = di;
    dk.h = (int)lines; dk.top_down = true;
    for (uint32_t k = 0; k < lines; k++) {
        uint32_t scan = start + k;               /* scan line in DIB order */
        if ((int)scan >= di.h || (int)scan >= b->h) break;
        int by = di.top_down ? (int)scan : (b->h - 1 - (int)scan);
        if (by < 0 || by >= b->h) continue;
        const uint32_t *srow = rt_surf_row(b->surf, by * sc);
        for (int x = 0; x < di.w && x < b->w; x++) rt_dib_put(&dk, bits, x, (int)k, srow[x * sc]);
        copied++;
    }
    rt_gdi_unlock();
    return copied;
}

/* SetDIBits into a bitmap. */
static int rt_gdi_set_dibits(uint64_t hbm, uint32_t start, uint32_t lines, const uint8_t *bits, const uint8_t *bi, uint32_t usage) {
    RtDibInfo di;
    if (!rt_dib_parse(bi, usage, &di) || !bits) { g_last_error = 87; return 0; }
    rt_gdi_lock();
    RtBitmap *b = rt_bmp_get(hbm);
    if (!b) { rt_gdi_unlock(); g_last_error = 6; return 0; }
    if (b->dib) rt_dib_section_pull(b);
    rt_bmp_set_from_dib(b, &di, bits, (int)start, (int)lines);
    if (b->dib) rt_dib_section_push(b);
    rt_gdi_unlock();
    return (int)RT_MIN(lines, (uint32_t)di.h);
}

/* StretchDIBits / SetDIBitsToDevice: draw DIB bits through ROP3. */
static int rt_gdi_stretch_dibits(uint64_t hdc, int32_t xd, int32_t yd, int32_t wd, int32_t hd,
                                 int32_t xs, int32_t ys, int32_t ws, int32_t hs, const uint8_t *bits, const uint8_t *bi,
                                 uint32_t usage, uint32_t rop) {
    RtDibInfo di;
    if (!rt_dib_parse(bi, usage, &di) || !bits) { g_last_error = 87; return 0; }
    /* Convert the source rectangle into a scale-1 temporary memory DC and blit from it. */
    RtSurf *tmp = rt_surf_new(di.w, di.h, 1);
    for (int y = 0; y < di.h; y++) {
        uint32_t *row = rt_surf_row(tmp, y);
        for (int x = 0; x < di.w; x++) row[x] = rt_dib_get(&di, bits, x, y);
    }
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(hdc);
    if (!dc) { rt_gdi_unlock(); rt_surf_free(tmp); g_last_error = 6; return 0; }
    RtDC src; memset(&src, 0, sizeof(src));
    src.kind = RT_DC_INFO; src.surf = tmp; rt_dc_state_default(&src.st);
    RtBitmap *bd = rt_dc_dib_begin(dc);
    /* The source rectangle's y counts from the bottom of a bottom-up DIB. */
    int32_t sy = di.top_down ? ys : (di.h - ys - hs);
    RtRect dd = rt_rect(rt_dc_lx(dc, xd), rt_dc_ly(dc, yd), rt_dc_lx(dc, xd + wd), rt_dc_ly(dc, yd + hd));
    rt_gdi_stretch_blt(dc, dd.l, dd.t, dd.r - dd.l, dd.b - dd.t, &src, xs, sy, ws, hs, rop);
    rt_dc_dib_end(bd);
    rt_gdi_unlock();
    rt_surf_free(tmp);
    return hs;
}

/* AlphaBlend (msimg32) with a BLENDFUNCTION: constant alpha and optional per-pixel alpha
   (AC_SRC_ALPHA, premultiplied source). */
static bool rt_gdi_alpha_blend(uint64_t hdst, int32_t xd, int32_t yd, int32_t wd, int32_t hd, uint64_t hsrc, int32_t xs, int32_t ys, int32_t ws, int32_t hs, uint32_t blend) {
    uint8_t sca = (uint8_t)(blend >> 16), fmt = (uint8_t)(blend >> 24);
    rt_gdi_lock();
    RtDC *d = rt_dc_get(hdst), *s = rt_dc_get(hsrc);
    if (!d || !s || !d->surf || !s->surf || wd < 0 || hd < 0 || ws < 0 || hs < 0) { rt_gdi_unlock(); g_last_error = 87; return false; }
    RtBitmap *bd = rt_dc_dib_begin(d);
    RtBitmap *bs = rt_dc_dib_begin(s);
    RtRect dd = rt_rect(rt_dc_lx(d, xd), rt_dc_ly(d, yd), rt_dc_lx(d, xd + wd), rt_dc_ly(d, yd + hd));
    RtRect sr = rt_rect(rt_dc_lx(s, xs), rt_dc_ly(s, ys), rt_dc_lx(s, xs + ws), rt_dc_ly(s, ys + hs));
    RtRect dpx = rt_dc_dev_to_px(d, dd);
    const RtRgn *eff = rt_dc_eff(d);
    int dsc = d->surf->scale, ssc = s->surf->scale;
    bool locked = d->surf->hwnd != 0;
    if (locked) pthread_mutex_lock(&d->surf->mu);
    for (int i = 0; i < eff->n; i++) {
        RtRect r = rt_rect_isect(dpx, eff->r[i]);
        for (int y = r.t; y < r.b; y++) {
            uint32_t *drow = rt_surf_row(d->surf, y);
            double fy = ((y + 0.5) / dsc - d->org_y - dd.t) / (double)(dd.b - dd.t);
            int syp = (int)floor((sr.t + fy * (sr.b - sr.t) + s->org_y) * ssc);
            if (syp < 0 || syp >= s->surf->h) continue;
            const uint32_t *srow = rt_surf_row(s->surf, syp);
            for (int x = r.l; x < r.r; x++) {
                double fx = ((x + 0.5) / dsc - d->org_x - dd.l) / (double)(dd.r - dd.l);
                int sxp = (int)floor((sr.l + fx * (sr.r - sr.l) + s->org_x) * ssc);
                if (sxp < 0 || sxp >= s->surf->w) continue;
                uint32_t sp = srow[sxp], dp = drow[x];
                uint32_t a = fmt ? (((sp >> 24) & 255u) * sca + 127u) / 255u : sca;
                uint32_t out = 0;
                for (int k = 0; k < 24; k += 8) {
                    uint32_t sc_ = (sp >> k) & 255u, dc_ = (dp >> k) & 255u;
                    uint32_t v = fmt ? (sc_ * sca / 255u + dc_ * (255u - a) / 255u) : (sc_ * a + dc_ * (255u - a)) / 255u;
                    out |= RT_MIN(v, 255u) << k;
                }
                uint32_t da = (dp >> 24) & 255u;
                uint32_t oa = RT_MIN(255u, a + da * (255u - a) / 255u);
                drow[x] = out | (oa << 24);
            }
        }
        rt_dc_damage(d, r);
    }
    if (locked) pthread_mutex_unlock(&d->surf->mu);
    rt_dc_dib_end(bs);
    rt_dc_dib_end(bd);
    rt_gdi_unlock();
    return true;
}

/* TransparentBlt: copy, skipping source pixels of color `key`. */
static bool rt_gdi_transparent_blt(uint64_t hdst, int32_t xd, int32_t yd, int32_t wd, int32_t hd, uint64_t hsrc, int32_t xs, int32_t ys, int32_t ws, int32_t hs, uint32_t key) {
    rt_gdi_lock();
    RtDC *d = rt_dc_get(hdst), *s = rt_dc_get(hsrc);
    if (!d || !s || !d->surf || !s->surf || wd <= 0 || hd <= 0 || ws <= 0 || hs <= 0) { rt_gdi_unlock(); g_last_error = 87; return false; }
    RtBitmap *bd = rt_dc_dib_begin(d);
    RtBitmap *bs = rt_dc_dib_begin(s);
    uint32_t kp = rt_cr_to_px(key);
    RtRect dd = rt_rect(rt_dc_lx(d, xd), rt_dc_ly(d, yd), rt_dc_lx(d, xd + wd), rt_dc_ly(d, yd + hd));
    RtRect sr = rt_rect(rt_dc_lx(s, xs), rt_dc_ly(s, ys), rt_dc_lx(s, xs + ws), rt_dc_ly(s, ys + hs));
    RtRect dpx = rt_dc_dev_to_px(d, dd);
    const RtRgn *eff = rt_dc_eff(d);
    int dsc = d->surf->scale, ssc = s->surf->scale;
    bool locked = d->surf->hwnd != 0;
    if (locked) pthread_mutex_lock(&d->surf->mu);
    for (int i = 0; i < eff->n; i++) {
        RtRect r = rt_rect_isect(dpx, eff->r[i]);
        for (int y = r.t; y < r.b; y++) {
            uint32_t *drow = rt_surf_row(d->surf, y);
            double fy = ((y + 0.5) / dsc - d->org_y - dd.t) / (double)(dd.b - dd.t);
            int syp = (int)floor((sr.t + fy * (sr.b - sr.t) + s->org_y) * ssc);
            if (syp < 0 || syp >= s->surf->h) continue;
            const uint32_t *srow = rt_surf_row(s->surf, syp);
            for (int x = r.l; x < r.r; x++) {
                double fx = ((x + 0.5) / dsc - d->org_x - dd.l) / (double)(dd.r - dd.l);
                int sxp = (int)floor((sr.l + fx * (sr.r - sr.l) + s->org_x) * ssc);
                if (sxp < 0 || sxp >= s->surf->w) continue;
                uint32_t v = srow[sxp] & 0xFFFFFFu;
                if (v != kp) drow[x] = v;
            }
        }
        rt_dc_damage(d, r);
    }
    if (locked) pthread_mutex_unlock(&d->surf->mu);
    rt_dc_dib_end(bs);
    rt_dc_dib_end(bd);
    rt_gdi_unlock();
    return true;
}

/* A DC's device clip box in logical coordinates (GetClipBox). */
static int rt_gdi_clip_box(RtDC *dc, RtRect *out) {
    RtRgn r; rt_rgn_init(&r);
    rt_rgn_copy(&r, &dc->vis);
    if (dc->st.has_clip) rt_rgn_and(&r, &dc->st.clip);
    RtRect b = rt_rgn_bounds(&r);
    int kind = rt_rgn_kind(&r);
    rt_rgn_free(&r);
    *out = rt_rect(rt_dc_dx_to_l(dc, b.l), rt_dc_dy_to_l(dc, b.t), rt_dc_dx_to_l(dc, b.r), rt_dc_dy_to_l(dc, b.b));
    return kind;
}

/* Clip-region edits (device units): mode RGN_AND 1, OR 2, XOR 3, DIFF 4, COPY 5. */
static int rt_gdi_combine_clip(RtDC *dc, const RtRgn *r, int mode) {
    if (!dc->st.has_clip) {
        /* No clip region means the whole device: the bitmap of a memory DC, the client area (or
           the window, for GetWindowDC) of a window DC. */
        rt_rgn_set_rect(&dc->st.clip, rt_rect(0, 0, dc->dev_w, dc->dev_h));
    }
    switch (mode) {
    case 1: rt_rgn_and(&dc->st.clip, r); break;
    case 2: rt_rgn_add(&dc->st.clip, r); break;
    case 3: rt_rgn_xor(&dc->st.clip, r); break;
    case 4: rt_rgn_sub(&dc->st.clip, r); break;
    case 5: rt_rgn_copy(&dc->st.clip, r); break;
    default: return 0;
    }
    dc->st.has_clip = true;
    rt_dc_invalidate_clip(dc);
    RtRgn v; rt_rgn_init(&v); rt_rgn_copy(&v, &dc->vis); rt_rgn_and(&v, &dc->st.clip);
    int k = rt_rgn_kind(&v);
    rt_rgn_free(&v);
    return k;
}

/* SaveDC / RestoreDC. */
static int rt_gdi_save_dc(RtDC *dc) {
    if (dc->nsaved == dc->capsaved) {
        dc->capsaved = dc->capsaved ? dc->capsaved * 2 : 4;
        RtDCState *n = (RtDCState *)realloc(dc->saved, sizeof(RtDCState) * (size_t)dc->capsaved);
        if (!n) return 0;
        dc->saved = n;
    }
    RtDCState *s = &dc->saved[dc->nsaved];
    *s = dc->st;
    rt_rgn_init(&s->clip);
    rt_rgn_copy(&s->clip, &dc->st.clip);
    return ++dc->nsaved;
}
static bool rt_gdi_restore_dc(RtDC *dc, int which) {
    int target = which < 0 ? dc->nsaved + which : which - 1;
    if (target < 0 || target >= dc->nsaved) return false;
    for (int i = dc->nsaved - 1; i > target; i--) rt_rgn_free(&dc->saved[i].clip);
    rt_rgn_free(&dc->st.clip);
    uint64_t bitmap = dc->st.bitmap;
    dc->st = dc->saved[target];
    if (dc->kind == RT_DC_MEMORY && dc->st.bitmap != bitmap) {
        /* Restoring brings back the bitmap selected at save time. */
        uint64_t b = dc->st.bitmap;
        dc->st.bitmap = bitmap;
        rt_gdi_select(dc->self, b);
    }
    dc->nsaved = target;
    rt_dc_invalidate_clip(dc);
    return true;
}
