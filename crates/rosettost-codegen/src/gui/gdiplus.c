/* ============================ gdiplus.dll: the GDI+ flat API ============================
   GDI+ objects (graphics, pens, brushes, paths, fonts, string formats, images, matrices,
   regions) are native structures handed to the guest as pointers; each starts with a magic
   number, so a stale or foreign pointer fails with InvalidParameter instead of being used.

   Drawing goes through CoreGraphics. A Graphics made from an HDC draws into that DC's surface
   (the window surface, or a memory DC's bitmap) inside the DC's clip; one made from an image
   draws into the image's pixels. Coordinates go through the world transform, then the page
   unit (pixels at 96 DPI), then the DC's origin and the surface's backing scale.

   Images keep their pixels as premultiplied 32-bit BGRA, the layout of PixelFormat32bppPARGB
   and of a premultiplied CoreGraphics bitmap. LockBits converts to and from the format the app
   asks for. Files and streams are decoded with ImageIO.

   Text uses the GDI fonts of text.c (the same Windows face mapping and CoreText glyphs) and
   GDI+'s layout rules: word wrapping inside the layout rectangle, alignment, trimming and the
   1/6 em padding of the generic default format.

   Off macOS (Linux CI) the objects, matrices and text measurement work and drawing fails with
   NotImplemented. */


enum {
    GP_OK = 0, GP_GENERIC_ERROR = 1, GP_INVALID_PARAMETER = 2, GP_OUT_OF_MEMORY = 3, GP_OBJECT_BUSY = 4,
    GP_INSUFFICIENT_BUFFER = 5, GP_NOT_IMPLEMENTED = 6, GP_WIN32_ERROR = 7, GP_WRONG_STATE = 8,
    GP_FILE_NOT_FOUND = 10, GP_VALUE_OVERFLOW = 11, GP_UNKNOWN_IMAGE_FORMAT = 13, GP_FONT_FAMILY_NOT_FOUND = 14,
    GP_UNSUPPORTED_VERSION = 17, GP_PROPERTY_NOT_FOUND = 19
};

/* PixelFormat values */
#define GP_PF_24RGB 0x00021808u
#define GP_PF_32RGB 0x00022009u
#define GP_PF_32ARGB 0x0026200Au
#define GP_PF_32PARGB 0x000E200Bu

enum { GP_MAGIC_GRAPHICS = 0x47704731u, GP_MAGIC_PEN, GP_MAGIC_BRUSH, GP_MAGIC_PATH, GP_MAGIC_FAMILY, GP_MAGIC_FONT,
       GP_MAGIC_FORMAT, GP_MAGIC_IMAGE, GP_MAGIC_MATRIX, GP_MAGIC_REGION, GP_MAGIC_ATTRS };

#define GP_RET(st) GRET((uint32_t)(st))

/* Float argument i of a Win64 call: xmm0-3 for the first four positions, then the low four
   bytes of the stack slot.
   shortcut: ARM64 guests pass floats in v registers that rt_arm64_call_api doesn't map; they
   read 0 until it does. */
static float rt_gp_f(CpuState *c, int i) {
#ifdef RT_ARCH_ARM64
    (void)c; (void)i;
    return 0.0f;
#else
    if (i < 4) return rt_xmm_f32(c->xmm[i]);
    float f; uint32_t u = (uint32_t)rt_gui_arg(c, i); memcpy(&f, &u, 4); return f;
#endif
}
static bool rt_gp_out(void *pp, const void *obj) {
    if (!pp) return false;
    uint64_t v = (uint64_t)(uintptr_t)obj;
    memcpy(pp, &v, 8);
    return true;
}
static void *rt_gp_check(uint64_t p, uint32_t magic) {
    if (!p) return NULL;
    uint32_t m; memcpy(&m, (const void *)(uintptr_t)p, 4);
    return m == magic ? (void *)(uintptr_t)p : NULL;
}
static void rt_gp_kill(void *p) { if (p) { uint32_t z = 0; memcpy(p, &z, 4); free(p); } }

/* ---- matrices: m11 m12 m21 m22 dx dy, row vectors: [x y 1] * M ---- */
typedef struct { uint32_t magic; float m[6]; } GpMatrix;
static void rt_gp_mat_identity(float *m) { m[0] = 1; m[1] = 0; m[2] = 0; m[3] = 1; m[4] = 0; m[5] = 0; }
/* r = a * b: apply a, then b */
static void rt_gp_mat_mul(const float *a, const float *b, float *r) {
    float t[6];
    t[0] = a[0] * b[0] + a[1] * b[2];
    t[1] = a[0] * b[1] + a[1] * b[3];
    t[2] = a[2] * b[0] + a[3] * b[2];
    t[3] = a[2] * b[1] + a[3] * b[3];
    t[4] = a[4] * b[0] + a[5] * b[2] + b[4];
    t[5] = a[4] * b[1] + a[5] * b[3] + b[5];
    memcpy(r, t, sizeof(t));
}
/* MatrixOrderPrepend (0): op first; MatrixOrderAppend (1): op last. */
static bool rt_gp_mat_apply(float *m, const float *op, uint32_t order) {
    if (order > 1) return false;
    if (order == 0) rt_gp_mat_mul(op, m, m); else rt_gp_mat_mul(m, op, m);
    return true;
}
static void rt_gp_mat_point(const float *m, float *x, float *y) {
    float nx = *x * m[0] + *y * m[2] + m[4], ny = *x * m[1] + *y * m[3] + m[5];
    *x = nx; *y = ny;
}
static void rt_gp_mat_translate(float *op, float dx, float dy) { rt_gp_mat_identity(op); op[4] = dx; op[5] = dy; }
static void rt_gp_mat_scale(float *op, float sx, float sy) { rt_gp_mat_identity(op); op[0] = sx; op[3] = sy; }
static void rt_gp_mat_rotate(float *op, float deg) {
    double r = deg * M_PI / 180.0;
    float c = (float)cos(r), s = (float)sin(r);
    rt_gp_mat_identity(op); op[0] = c; op[1] = s; op[2] = -s; op[3] = c;
}

RT_GUI_API(rt_api_gdip_create_matrix) {
    GpMatrix *m = (GpMatrix *)calloc(1, sizeof(GpMatrix));
    if (!GP(0)) { free(m); GP_RET(GP_INVALID_PARAMETER); return; }
    if (!m) { GP_RET(GP_OUT_OF_MEMORY); return; }
    m->magic = GP_MAGIC_MATRIX; rt_gp_mat_identity(m->m);
    rt_gp_out(GP(0), m); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_delete_matrix) {
    GpMatrix *m = (GpMatrix *)rt_gp_check(GA(0), GP_MAGIC_MATRIX);
    if (!m) { GP_RET(GP_INVALID_PARAMETER); return; }
    rt_gp_kill(m); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_translate_matrix) {
    GpMatrix *m = (GpMatrix *)rt_gp_check(GA(0), GP_MAGIC_MATRIX);
    float op[6]; rt_gp_mat_translate(op, rt_gp_f(c, 1), rt_gp_f(c, 2));
    GP_RET(m && rt_gp_mat_apply(m->m, op, GU(3)) ? GP_OK : GP_INVALID_PARAMETER);
}
RT_GUI_API(rt_api_gdip_scale_matrix) {
    GpMatrix *m = (GpMatrix *)rt_gp_check(GA(0), GP_MAGIC_MATRIX);
    float op[6]; rt_gp_mat_scale(op, rt_gp_f(c, 1), rt_gp_f(c, 2));
    GP_RET(m && rt_gp_mat_apply(m->m, op, GU(3)) ? GP_OK : GP_INVALID_PARAMETER);
}
RT_GUI_API(rt_api_gdip_rotate_matrix) {
    GpMatrix *m = (GpMatrix *)rt_gp_check(GA(0), GP_MAGIC_MATRIX);
    float op[6]; rt_gp_mat_rotate(op, rt_gp_f(c, 1));
    GP_RET(m && rt_gp_mat_apply(m->m, op, GU(2)) ? GP_OK : GP_INVALID_PARAMETER);
}
static bool rt_gp_mat_invert(float *m) {
    double det = (double)m[0] * m[3] - (double)m[1] * m[2];
    if (fabs(det) < 1e-12) return false;
    float r[6];
    r[0] = (float)(m[3] / det); r[1] = (float)(-m[1] / det);
    r[2] = (float)(-m[2] / det); r[3] = (float)(m[0] / det);
    r[4] = (float)((m[2] * (double)m[5] - m[3] * (double)m[4]) / det);
    r[5] = (float)((m[1] * (double)m[4] - m[0] * (double)m[5]) / det);
    memcpy(m, r, sizeof(r));
    return true;
}
RT_GUI_API(rt_api_gdip_invert_matrix) {
    GpMatrix *m = (GpMatrix *)rt_gp_check(GA(0), GP_MAGIC_MATRIX);
    GP_RET(m && rt_gp_mat_invert(m->m) ? GP_OK : GP_INVALID_PARAMETER);
}
RT_GUI_API(rt_api_gdip_transform_matrix_points) {
    GpMatrix *m = (GpMatrix *)rt_gp_check(GA(0), GP_MAGIC_MATRIX);
    float *pts = (float *)GP(1);
    int n = GI(2);
    if (!m || !pts || n <= 0) { GP_RET(GP_INVALID_PARAMETER); return; }
    for (int i = 0; i < n; i++) rt_gp_mat_point(m->m, &pts[2 * i], &pts[2 * i + 1]);
    GP_RET(GP_OK);
}

/* ---- startup ---- */
static int g_gp_started;
static pthread_mutex_t g_gp_mu = PTHREAD_MUTEX_INITIALIZER;
/* NotificationHook(ULONG_PTR *token) and NotificationUnhook(ULONG_PTR token): the app calls
   them when it runs GDI+'s background work on its own thread; there is none to run. */
RT_GUI_API(rt_gdip_notification_hook) { if (GP(0)) { uint64_t t = 0x47504E48u; memcpy(GP(0), &t, 8); } GP_RET(GP_OK); }
RT_GUI_API(rt_gdip_notification_unhook) { (void)c; }
RT_GUI_API(rt_api_gdiplus_startup) {
    /* GdiplusStartup(ULONG_PTR *token, const GdiplusStartupInput *input, GdiplusStartupOutput *output) */
    const uint8_t *in = (const uint8_t *)GP(1);
    if (!GP(0) || !in) { GP_RET(GP_INVALID_PARAMETER); return; }
    uint32_t ver = rd32((uint64_t)(uintptr_t)in);
    if (ver < 1 || ver > 3) { GP_RET(GP_UNSUPPORTED_VERSION); return; }
    uint32_t suppress_thread = rd32((uint64_t)(uintptr_t)in + 16);
    if (suppress_thread) {
        uint8_t *out = (uint8_t *)GP(2);
        if (!out) { GP_RET(GP_INVALID_PARAMETER); return; }
        uint64_t hook = rt_gui_native_addr(rt_gdip_notification_hook), unhook = rt_gui_native_addr(rt_gdip_notification_unhook);
        memcpy(out, &hook, 8); memcpy(out + 8, &unhook, 8);
    }
    pthread_mutex_lock(&g_gp_mu);
    uint64_t token = (uint64_t)(++g_gp_started) | 0x4750000000000000ULL;
    pthread_mutex_unlock(&g_gp_mu);
    memcpy(GP(0), &token, 8);
    GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdiplus_shutdown) {
    pthread_mutex_lock(&g_gp_mu);
    if (g_gp_started > 0 && (GA(0) >> 48) == 0x4750u) g_gp_started--;
    pthread_mutex_unlock(&g_gp_mu);
}
RT_GUI_API(rt_api_gdip_alloc) { GRET((uint64_t)(uintptr_t)malloc(GA(0) ? (size_t)GA(0) : 1)); }
RT_GUI_API(rt_api_gdip_free) { free(GP(0)); }

/* ---- units: page units to pixels at 96 DPI ---- */
static bool rt_gp_unit_scale(uint32_t unit, float *s) {
    switch (unit) {
    case 0: case 1: case 2: *s = 1.0f; return true;  /* World, Display, Pixel */
    case 3: *s = 96.0f / 72.0f; return true;        /* Point */
    case 4: *s = 96.0f; return true;                /* Inch */
    case 5: *s = 96.0f / 300.0f; return true;       /* Document */
    case 6: *s = 96.0f / 25.4f; return true;        /* Millimeter */
    default: return false;
    }
}

/* ---- regions: infinite, or a list of rectangles in world units ---- */
typedef struct { float x, y, w, h; } GpRectF;
typedef struct { uint32_t magic; bool infinite; int n, cap; GpRectF *r; } GpRegion;
static void rt_gp_region_add(GpRegion *g, GpRectF r) {
    if (r.w <= 0 || r.h <= 0) return;
    if (g->n == g->cap) {
        int cap = g->cap ? g->cap * 2 : 4;
        GpRectF *nr = (GpRectF *)realloc(g->r, (size_t)cap * sizeof(GpRectF));
        if (!nr) return;
        g->r = nr; g->cap = cap;
    }
    g->r[g->n++] = r;
}
RT_GUI_API(rt_api_gdip_create_region) {
    GpRegion *g = (GpRegion *)calloc(1, sizeof(GpRegion));
    if (!GP(0)) { free(g); GP_RET(GP_INVALID_PARAMETER); return; }
    if (!g) { GP_RET(GP_OUT_OF_MEMORY); return; }
    g->magic = GP_MAGIC_REGION; g->infinite = true;
    rt_gp_out(GP(0), g); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_delete_region) {
    GpRegion *g = (GpRegion *)rt_gp_check(GA(0), GP_MAGIC_REGION);
    if (!g) { GP_RET(GP_INVALID_PARAMETER); return; }
    free(g->r); rt_gp_kill(g); GP_RET(GP_OK);
}
static GpRectF rt_gp_region_bounds(const GpRegion *g) {
    if (g->infinite) return (GpRectF){ -4194304.0f, -4194304.0f, 8388608.0f, 8388608.0f };
    if (!g->n) return (GpRectF){ 0, 0, 0, 0 };
    float l = g->r[0].x, t = g->r[0].y, r = l + g->r[0].w, b = t + g->r[0].h;
    for (int i = 1; i < g->n; i++) {
        l = fminf(l, g->r[i].x); t = fminf(t, g->r[i].y);
        r = fmaxf(r, g->r[i].x + g->r[i].w); b = fmaxf(b, g->r[i].y + g->r[i].h);
    }
    return (GpRectF){ l, t, r - l, b - t };
}

/* ---- images ---- */
typedef struct { uint32_t id, type, len; uint8_t *data; } GpProp;
typedef struct GpImage {
    uint32_t magic;
    int w, h;
    uint32_t format;          /* the PixelFormat the app sees */
    uint32_t *px;             /* premultiplied BGRA, w * h, top-down */
    float dpi_x, dpi_y;
    int locked;               /* LockBits in progress */
    uint8_t *lock_buf; bool lock_own; uint32_t lock_flags, lock_fmt; int lock_x, lock_y, lock_w, lock_h, lock_stride;
    GpProp *props; int nprops;
    uint32_t nframes, frame;  /* multi-frame GIF and TIFF */
    bool frames_are_pages;
    void *source;             /* CGImageSourceRef kept for SelectActiveFrame */
} GpImage;

static GpImage *rt_gp_image_new(int w, int h, uint32_t format) {
    if (w <= 0 || h <= 0 || (int64_t)w * h > 0x10000000LL) return NULL;
    GpImage *im = (GpImage *)calloc(1, sizeof(GpImage));
    if (!im) return NULL;
    im->px = (uint32_t *)calloc((size_t)w * (size_t)h, 4);
    if (!im->px) { free(im); return NULL; }
    im->magic = GP_MAGIC_IMAGE; im->w = w; im->h = h; im->format = format;
    im->dpi_x = im->dpi_y = 96.0f; im->nframes = 1;
    return im;
}
static void rt_gp_image_free(GpImage *im) {
    if (!im) return;
    free(im->px);
    if (im->lock_own) free(im->lock_buf);
    for (int i = 0; i < im->nprops; i++) free(im->props[i].data);
    free(im->props);
#ifdef __APPLE__
    if (im->source) CFRelease((CFTypeRef)im->source);
#endif
    rt_gp_kill(im);
}
static bool rt_gp_format_ok(uint32_t f) { return f == GP_PF_24RGB || f == GP_PF_32RGB || f == GP_PF_32ARGB || f == GP_PF_32PARGB; }
static int rt_gp_format_bytes(uint32_t f) { return f == GP_PF_24RGB ? 3 : 4; }

static inline uint32_t rt_gp_premul(uint32_t argb) {
    uint32_t a = argb >> 24;
    if (a == 255) return argb;
    if (a == 0) return 0;
    uint32_t r = ((argb >> 16) & 255) * a / 255, g = ((argb >> 8) & 255) * a / 255, b = (argb & 255) * a / 255;
    return (a << 24) | (r << 16) | (g << 8) | b;
}
static inline uint32_t rt_gp_unpremul(uint32_t p) {
    uint32_t a = p >> 24;
    if (a == 255 || a == 0) return a ? p : 0;
    uint32_t r = RT_MIN(255u, ((p >> 16) & 255) * 255 / a), g = RT_MIN(255u, ((p >> 8) & 255) * 255 / a), b = RT_MIN(255u, (p & 255) * 255 / a);
    return (a << 24) | (r << 16) | (g << 8) | b;
}
/* One pixel of the internal format to `fmt` at `d`, and back. */
static void rt_gp_px_out(uint32_t p, uint32_t fmt, uint8_t *d) {
    uint32_t v;
    switch (fmt) {
    case GP_PF_32PARGB: v = p; break;
    case GP_PF_32ARGB: v = rt_gp_unpremul(p); break;
    case GP_PF_32RGB: v = rt_gp_unpremul(p) | 0xFF000000u; break;
    default: v = rt_gp_unpremul(p); d[0] = (uint8_t)v; d[1] = (uint8_t)(v >> 8); d[2] = (uint8_t)(v >> 16); return;
    }
    memcpy(d, &v, 4);
}
static uint32_t rt_gp_px_in(const uint8_t *s, uint32_t fmt) {
    uint32_t v;
    switch (fmt) {
    case GP_PF_32PARGB: memcpy(&v, s, 4); return v;
    case GP_PF_32ARGB: memcpy(&v, s, 4); return rt_gp_premul(v);
    case GP_PF_32RGB: memcpy(&v, s, 4); return v | 0xFF000000u;
    default: return 0xFF000000u | ((uint32_t)s[2] << 16) | ((uint32_t)s[1] << 8) | s[0];
    }
}

static void rt_gp_prop_set(GpImage *im, uint32_t id, uint32_t type, const void *data, uint32_t len) {
    for (int i = 0; i < im->nprops; i++) {
        if (im->props[i].id != id) continue;
        uint8_t *d = (uint8_t *)malloc(len ? len : 1);
        if (!d) return;
        memcpy(d, data, len);
        free(im->props[i].data);
        im->props[i].data = d; im->props[i].len = len; im->props[i].type = type;
        return;
    }
    GpProp *np = (GpProp *)realloc(im->props, (size_t)(im->nprops + 1) * sizeof(GpProp));
    if (!np) return;
    im->props = np;
    uint8_t *d = (uint8_t *)malloc(len ? len : 1);
    if (!d) return;
    memcpy(d, data, len);
    im->props[im->nprops++] = (GpProp){ id, type, len, d };
}

RT_GUI_API(rt_api_gdip_create_bitmap_from_scan0) {
    /* (INT width, INT height, INT stride, PixelFormat format, BYTE *scan0, GpBitmap **bitmap)
       shortcut: pixels from scan0 are copied in; later drawing doesn't reach the app's buffer.
       Upgrade by drawing into scan0 directly when an app reads it back without LockBits. */
    int w = GI(0), h = GI(1), stride = GI(2);
    uint32_t fmt = GU(3);
    const uint8_t *scan0 = (const uint8_t *)GP(4);
    if (!GP(5) || w <= 0 || h <= 0) { GP_RET(GP_INVALID_PARAMETER); return; }
    if (!rt_gp_format_ok(fmt)) { GP_RET(GP_NOT_IMPLEMENTED); return; }
    if (scan0 && (stride == 0 || (stride > 0 ? stride : -stride) < w * rt_gp_format_bytes(fmt))) { GP_RET(GP_INVALID_PARAMETER); return; }
    GpImage *im = rt_gp_image_new(w, h, fmt);
    if (!im) { GP_RET(GP_OUT_OF_MEMORY); return; }
    int bp = rt_gp_format_bytes(fmt);
    for (int y = 0; y < h; y++) {
        uint32_t *row = im->px + (size_t)y * w;
        if (scan0) for (int x = 0; x < w; x++) row[x] = rt_gp_px_in(scan0 + (ptrdiff_t)y * stride + (ptrdiff_t)x * bp, fmt);
        else if (fmt != GP_PF_32ARGB && fmt != GP_PF_32PARGB) for (int x = 0; x < w; x++) row[x] = 0xFF000000u;
    }
    rt_gp_out(GP(5), im);
    GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_dispose_image) {
    GpImage *im = (GpImage *)rt_gp_check(GA(0), GP_MAGIC_IMAGE);
    if (!im) { GP_RET(GP_INVALID_PARAMETER); return; }
    rt_gp_image_free(im); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_get_image_width) {
    GpImage *im = (GpImage *)rt_gp_check(GA(0), GP_MAGIC_IMAGE);
    if (!im || !GP(1)) { GP_RET(GP_INVALID_PARAMETER); return; }
    uint32_t v = (uint32_t)im->w; memcpy(GP(1), &v, 4); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_get_image_height) {
    GpImage *im = (GpImage *)rt_gp_check(GA(0), GP_MAGIC_IMAGE);
    if (!im || !GP(1)) { GP_RET(GP_INVALID_PARAMETER); return; }
    uint32_t v = (uint32_t)im->h; memcpy(GP(1), &v, 4); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_get_image_pixel_format) {
    GpImage *im = (GpImage *)rt_gp_check(GA(0), GP_MAGIC_IMAGE);
    if (!im || !GP(1)) { GP_RET(GP_INVALID_PARAMETER); return; }
    memcpy(GP(1), &im->format, 4); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_get_image_horizontal_resolution) {
    GpImage *im = (GpImage *)rt_gp_check(GA(0), GP_MAGIC_IMAGE);
    if (!im || !GP(1)) { GP_RET(GP_INVALID_PARAMETER); return; }
    memcpy(GP(1), &im->dpi_x, 4); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_bitmap_set_resolution) {
    GpImage *im = (GpImage *)rt_gp_check(GA(0), GP_MAGIC_IMAGE);
    float x = rt_gp_f(c, 1), y = rt_gp_f(c, 2);
    if (!im || !(x > 0) || !(y > 0)) { GP_RET(GP_INVALID_PARAMETER); return; }
    im->dpi_x = x; im->dpi_y = y; GP_RET(GP_OK);
}
static GpImage *rt_gp_image_copy_area(const GpImage *s, int x, int y, int w, int h, uint32_t fmt) {
    GpImage *d = rt_gp_image_new(w, h, fmt);
    if (!d) return NULL;
    for (int r = 0; r < h; r++) {
        const uint32_t *sp = s->px + (size_t)(y + r) * s->w + x;
        uint32_t *dp = d->px + (size_t)r * w;
        for (int i = 0; i < w; i++) {
            uint32_t p = sp[i];
            /* formats without alpha keep the color and drop the transparency */
            dp[i] = (fmt == GP_PF_24RGB || fmt == GP_PF_32RGB) ? (rt_gp_unpremul(p) | 0xFF000000u) : p;
        }
    }
    d->dpi_x = s->dpi_x; d->dpi_y = s->dpi_y;
    return d;
}
RT_GUI_API(rt_api_gdip_clone_image) {
    GpImage *s = (GpImage *)rt_gp_check(GA(0), GP_MAGIC_IMAGE);
    if (!s || !GP(1)) { GP_RET(GP_INVALID_PARAMETER); return; }
    GpImage *d = rt_gp_image_copy_area(s, 0, 0, s->w, s->h, s->format);
    if (!d) { GP_RET(GP_OUT_OF_MEMORY); return; }
    for (int i = 0; i < s->nprops; i++) rt_gp_prop_set(d, s->props[i].id, s->props[i].type, s->props[i].data, s->props[i].len);
    rt_gp_out(GP(1), d); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_clone_bitmap_area_i) {
    /* (INT x, INT y, INT width, INT height, PixelFormat format, GpBitmap *src, GpBitmap **dst) */
    int x = GI(0), y = GI(1), w = GI(2), h = GI(3);
    uint32_t fmt = GU(4);
    GpImage *s = (GpImage *)rt_gp_check(GA(5), GP_MAGIC_IMAGE);
    /* the extent is compared with the room left, so x + w cannot wrap */
    if (!s || !GP(6) || x < 0 || y < 0 || w <= 0 || h <= 0 || x >= s->w || y >= s->h || w > s->w - x || h > s->h - y) { GP_RET(GP_INVALID_PARAMETER); return; }
    if (!rt_gp_format_ok(fmt)) { GP_RET(GP_NOT_IMPLEMENTED); return; }
    GpImage *d = rt_gp_image_copy_area(s, x, y, w, h, fmt);
    if (!d) { GP_RET(GP_OUT_OF_MEMORY); return; }
    rt_gp_out(GP(6), d); GP_RET(GP_OK);
}

/* BitmapData: UINT Width, Height; INT Stride; PixelFormat; VOID *Scan0; UINT_PTR Reserved */
RT_GUI_API(rt_api_gdip_bitmap_lock_bits) {
    /* (GpBitmap *bitmap, const GpRect *rect, UINT flags, PixelFormat format, BitmapData *data) */
    GpImage *im = (GpImage *)rt_gp_check(GA(0), GP_MAGIC_IMAGE);
    const int32_t *rc = (const int32_t *)GP(1);
    uint32_t flags = GU(2), fmt = GU(3);
    uint8_t *bd = (uint8_t *)GP(4);
    if (!im || !bd || !(flags & 3u)) { GP_RET(GP_INVALID_PARAMETER); return; }
    if (im->locked) { GP_RET(GP_WRONG_STATE); return; }
    if (!rt_gp_format_ok(fmt)) { GP_RET(GP_NOT_IMPLEMENTED); return; }
    int x = 0, y = 0, w = im->w, h = im->h;
    if (rc) { x = rc[0]; y = rc[1]; w = rc[2]; h = rc[3]; }
    if (x < 0 || y < 0 || w <= 0 || h <= 0 || x >= im->w || y >= im->h || w > im->w - x || h > im->h - y) { GP_RET(GP_INVALID_PARAMETER); return; }
    int bp = rt_gp_format_bytes(fmt);
    uint8_t *buf;
    int stride;
    bool own = !(flags & 4u); /* ImageLockModeUserInputBuf: the app's Scan0 and Stride */
    if (own) {
        stride = (w * bp + 3) & ~3;
        buf = (uint8_t *)calloc((size_t)stride * (size_t)h, 1);
        if (!buf) { GP_RET(GP_OUT_OF_MEMORY); return; }
    } else {
        memcpy(&stride, bd + 8, 4);
        uint64_t p; memcpy(&p, bd + 16, 8);
        buf = (uint8_t *)(uintptr_t)p;
        if (!buf || (stride > 0 ? stride : -stride) < w * bp) { GP_RET(GP_INVALID_PARAMETER); return; }
    }
    if (flags & 1u) /* ImageLockModeRead */
        for (int r = 0; r < h; r++)
            for (int i = 0; i < w; i++) rt_gp_px_out(im->px[(size_t)(y + r) * im->w + x + i], fmt, buf + (ptrdiff_t)r * stride + (ptrdiff_t)i * bp);
    im->locked = 1; im->lock_buf = buf; im->lock_own = own; im->lock_flags = flags; im->lock_fmt = fmt;
    im->lock_x = x; im->lock_y = y; im->lock_w = w; im->lock_h = h; im->lock_stride = stride;
    uint32_t uw = (uint32_t)w, uh = (uint32_t)h;
    uint64_t scan = (uint64_t)(uintptr_t)buf, reserved = 0;
    memcpy(bd, &uw, 4); memcpy(bd + 4, &uh, 4); memcpy(bd + 8, &stride, 4); memcpy(bd + 12, &fmt, 4);
    memcpy(bd + 16, &scan, 8); memcpy(bd + 24, &reserved, 8);
    GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_bitmap_unlock_bits) {
    GpImage *im = (GpImage *)rt_gp_check(GA(0), GP_MAGIC_IMAGE);
    if (!im || !GP(1)) { GP_RET(GP_INVALID_PARAMETER); return; }
    if (!im->locked) { GP_RET(GP_WIN32_ERROR); return; }
    if (im->lock_flags & 2u) { /* ImageLockModeWrite */
        int bp = rt_gp_format_bytes(im->lock_fmt);
        for (int r = 0; r < im->lock_h; r++)
            for (int i = 0; i < im->lock_w; i++)
                im->px[(size_t)(im->lock_y + r) * im->w + im->lock_x + i] =
                    rt_gp_px_in(im->lock_buf + (ptrdiff_t)r * im->lock_stride + (ptrdiff_t)i * bp, im->lock_fmt);
    }
    if (im->lock_own) free(im->lock_buf);
    im->lock_buf = NULL; im->lock_own = false; im->locked = 0;
    GP_RET(GP_OK);
}

RT_GUI_API(rt_api_gdip_image_rotate_flip) {
    GpImage *im = (GpImage *)rt_gp_check(GA(0), GP_MAGIC_IMAGE);
    uint32_t t = GU(1);
    if (!im || t > 7) { GP_RET(GP_INVALID_PARAMETER); return; }
    if (t == 0) { GP_RET(GP_OK); return; }
    if (im->locked) { GP_RET(GP_WRONG_STATE); return; } /* UnlockBits writes back with the locked layout */
    int rot = (int)(t & 3), w = im->w, h = im->h;
    bool flip_x = (t & 4) != 0;
    int nw = (rot & 1) ? h : w, nh = (rot & 1) ? w : h;
    uint32_t *np = (uint32_t *)malloc((size_t)nw * (size_t)nh * 4);
    if (!np) { GP_RET(GP_OUT_OF_MEMORY); return; }
    for (int y = 0; y < nh; y++)
        for (int x = 0; x < nw; x++) {
            /* flipping happens after the clockwise rotation */
            int ox = flip_x ? nw - 1 - x : x, sx, sy;
            switch (rot) {
            case 1: sx = y; sy = h - 1 - ox; break;           /* 90 degrees clockwise */
            case 2: sx = w - 1 - ox; sy = h - 1 - y; break;
            case 3: sx = w - 1 - y; sy = ox; break;           /* 270 degrees */
            default: sx = ox; sy = y; break;
            }
            np[(size_t)y * nw + x] = im->px[(size_t)sy * w + sx];
        }
    free(im->px);
    im->px = np; im->w = nw; im->h = nh;
    if (rot & 1) { float d = im->dpi_x; im->dpi_x = im->dpi_y; im->dpi_y = d; }
    GP_RET(GP_OK);
}

/* PropertyItem: PROPID id; ULONG length; WORD type; VOID *value (24 bytes on x64) */
RT_GUI_API(rt_api_gdip_get_property_item_size) {
    GpImage *im = (GpImage *)rt_gp_check(GA(0), GP_MAGIC_IMAGE);
    if (!im || !GP(2)) { GP_RET(GP_INVALID_PARAMETER); return; }
    for (int i = 0; i < im->nprops; i++)
        if (im->props[i].id == GU(1)) { uint32_t n = 24 + im->props[i].len; memcpy(GP(2), &n, 4); GP_RET(GP_OK); return; }
    GP_RET(GP_PROPERTY_NOT_FOUND);
}
RT_GUI_API(rt_api_gdip_get_property_item) {
    GpImage *im = (GpImage *)rt_gp_check(GA(0), GP_MAGIC_IMAGE);
    uint8_t *out = (uint8_t *)GP(3);
    if (!im || !out) { GP_RET(GP_INVALID_PARAMETER); return; }
    for (int i = 0; i < im->nprops; i++) {
        const GpProp *p = &im->props[i];
        if (p->id != GU(1)) continue;
        if (GU(2) != 24 + p->len) { GP_RET(GP_INVALID_PARAMETER); return; }
        memset(out, 0, 24);
        uint16_t ty = (uint16_t)p->type;
        uint64_t val = (uint64_t)(uintptr_t)(out + 24);
        memcpy(out, &p->id, 4); memcpy(out + 4, &p->len, 4); memcpy(out + 8, &ty, 2); memcpy(out + 16, &val, 8);
        memcpy(out + 24, p->data, p->len);
        GP_RET(GP_OK);
        return;
    }
    GP_RET(GP_PROPERTY_NOT_FOUND);
}
RT_GUI_API(rt_api_gdip_set_property_item) {
    GpImage *im = (GpImage *)rt_gp_check(GA(0), GP_MAGIC_IMAGE);
    const uint8_t *it = (const uint8_t *)GP(1);
    if (!im || !it) { GP_RET(GP_INVALID_PARAMETER); return; }
    uint32_t id = rd32((uint64_t)(uintptr_t)it), len = rd32((uint64_t)(uintptr_t)it + 4);
    uint16_t ty = rd16((uint64_t)(uintptr_t)it + 8);
    const void *val = (const void *)(uintptr_t)rd64((uint64_t)(uintptr_t)it + 16);
    if (len && !val) { GP_RET(GP_INVALID_PARAMETER); return; }
    rt_gp_prop_set(im, id, ty, val, len);
    GP_RET(GP_OK);
}

/* FrameDimensionTime {6AEDBD6D-3FB5-418A-83A6-7F45229DC872}, FrameDimensionPage
   {7462DC86-6180-4C7E-8E3F-EE7333A7A483} */
static int rt_gp_frame_dimension(const uint8_t *g) {
    static const uint8_t time4[8] = { 0x83, 0xA6, 0x7F, 0x45, 0x22, 0x9D, 0xC8, 0x72 };
    static const uint8_t page4[8] = { 0x8E, 0x3F, 0xEE, 0x73, 0x33, 0xA7, 0xA4, 0x83 };
    if (rt_guid_is(g, 0x6AEDBD6Du, 0x3FB5, 0x418A, time4)) return 1;
    if (rt_guid_is(g, 0x7462DC86u, 0x6180, 0x4C7E, page4)) return 2;
    return 0;
}
RT_GUI_API(rt_api_gdip_image_get_frame_count) {
    GpImage *im = (GpImage *)rt_gp_check(GA(0), GP_MAGIC_IMAGE);
    int dim = rt_gp_frame_dimension((const uint8_t *)GP(1));
    if (!im || !GP(2) || !dim) { GP_RET(GP_INVALID_PARAMETER); return; }
    /* a single-frame image has one frame in either dimension */
    uint32_t n = (im->nframes > 1 && (dim == 2) != im->frames_are_pages) ? 0 : im->nframes;
    memcpy(GP(2), &n, 4);
    GP_RET(GP_OK);
}
static bool rt_gp_decode_frame(GpImage *im, uint32_t index); /* below */
RT_GUI_API(rt_api_gdip_image_select_active_frame) {
    GpImage *im = (GpImage *)rt_gp_check(GA(0), GP_MAGIC_IMAGE);
    int dim = rt_gp_frame_dimension((const uint8_t *)GP(1));
    uint32_t idx = GU(2);
    if (!im || !dim || idx >= im->nframes) { GP_RET(GP_INVALID_PARAMETER); return; }
    if (idx == im->frame) { GP_RET(GP_OK); return; }
    GP_RET(rt_gp_decode_frame(im, idx) ? GP_OK : GP_GENERIC_ERROR);
}

/* ---- image attributes: kept for DrawImage ---- */
typedef struct { uint32_t magic; uint32_t wrap; uint32_t color; } GpImageAttributes;
RT_GUI_API(rt_api_gdip_create_image_attributes) {
    GpImageAttributes *a = (GpImageAttributes *)calloc(1, sizeof(GpImageAttributes));
    if (!GP(0)) { free(a); GP_RET(GP_INVALID_PARAMETER); return; }
    if (!a) { GP_RET(GP_OUT_OF_MEMORY); return; }
    a->magic = GP_MAGIC_ATTRS;
    rt_gp_out(GP(0), a); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_dispose_image_attributes) {
    GpImageAttributes *a = (GpImageAttributes *)rt_gp_check(GA(0), GP_MAGIC_ATTRS);
    if (!a) { GP_RET(GP_INVALID_PARAMETER); return; }
    rt_gp_kill(a); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_set_image_attributes_wrap_mode) {
    /* (attrs, WrapMode wrap, ARGB color, BOOL clamp)
       shortcut: the wrap mode is recorded but DrawImage samples only inside the source
       rectangle, which is what WrapModeTileFlipXY gives at the edges; apply it when an app tiles
       an image through DrawImage. */
    GpImageAttributes *a = (GpImageAttributes *)rt_gp_check(GA(0), GP_MAGIC_ATTRS);
    if (!a || GU(1) > 4) { GP_RET(GP_INVALID_PARAMETER); return; }
    a->wrap = GU(1); a->color = GU(2);
    GP_RET(GP_OK);
}

/* ---- pens, brushes ---- */
typedef struct { uint32_t magic; int kind; uint32_t fore, back; int hatch; } GpBrush; /* kind 0 solid, 1 hatch */
typedef struct { uint32_t magic; uint32_t color; float width; uint32_t unit; GpBrush brush; } GpPen;
RT_GUI_API(rt_api_gdip_create_solid_fill) {
    GpBrush *b = (GpBrush *)calloc(1, sizeof(GpBrush));
    if (!GP(1)) { free(b); GP_RET(GP_INVALID_PARAMETER); return; }
    if (!b) { GP_RET(GP_OUT_OF_MEMORY); return; }
    b->magic = GP_MAGIC_BRUSH; b->fore = GU(0);
    rt_gp_out(GP(1), b); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_set_solid_fill_color) {
    GpBrush *b = (GpBrush *)rt_gp_check(GA(0), GP_MAGIC_BRUSH);
    if (!b || b->kind != 0) { GP_RET(GP_INVALID_PARAMETER); return; }
    b->fore = GU(1); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_create_hatch_brush) {
    /* (GpHatchStyle style, ARGB fore, ARGB back, GpHatch **brush)
       shortcut: the line hatches (0-5) and the percentage patterns (6-17) are drawn; the other
       35 styles fail with NotImplemented until an app needs them. */
    int style = GI(0);
    if (!GP(3) || style < 0 || style > 52) { GP_RET(GP_INVALID_PARAMETER); return; }
    if (style > 17) { GP_RET(GP_NOT_IMPLEMENTED); return; }
    GpBrush *b = (GpBrush *)calloc(1, sizeof(GpBrush));
    if (!b) { GP_RET(GP_OUT_OF_MEMORY); return; }
    b->magic = GP_MAGIC_BRUSH; b->kind = 1; b->hatch = style; b->fore = GU(1); b->back = GU(2);
    rt_gp_out(GP(3), b); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_clone_brush) {
    GpBrush *s = (GpBrush *)rt_gp_check(GA(0), GP_MAGIC_BRUSH);
    if (!s || !GP(1)) { GP_RET(GP_INVALID_PARAMETER); return; }
    GpBrush *b = (GpBrush *)malloc(sizeof(GpBrush));
    if (!b) { GP_RET(GP_OUT_OF_MEMORY); return; }
    *b = *s;
    rt_gp_out(GP(1), b); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_delete_brush) {
    GpBrush *b = (GpBrush *)rt_gp_check(GA(0), GP_MAGIC_BRUSH);
    if (!b) { GP_RET(GP_INVALID_PARAMETER); return; }
    rt_gp_kill(b); GP_RET(GP_OK);
}
static uint32_t rt_gp_new_pen(uint32_t color, const GpBrush *brush, float width, uint32_t unit, void *out) {
    float s;
    if (!out || !(width >= 0) || !rt_gp_unit_scale(unit, &s) || unit == 1) return GP_INVALID_PARAMETER;
    GpPen *p = (GpPen *)calloc(1, sizeof(GpPen));
    if (!p) return GP_OUT_OF_MEMORY;
    p->magic = GP_MAGIC_PEN; p->color = color; p->width = width; p->unit = unit;
    if (brush) { p->brush = *brush; p->color = brush->fore; }
    else { p->brush.magic = GP_MAGIC_BRUSH; p->brush.fore = color; }
    rt_gp_out(out, p);
    return GP_OK;
}
RT_GUI_API(rt_api_gdip_create_pen1) { GP_RET(rt_gp_new_pen(GU(0), NULL, rt_gp_f(c, 1), GU(2), GP(3))); }
RT_GUI_API(rt_api_gdip_create_pen2) {
    GpBrush *b = (GpBrush *)rt_gp_check(GA(0), GP_MAGIC_BRUSH);
    GP_RET(b ? rt_gp_new_pen(0, b, rt_gp_f(c, 1), GU(2), GP(3)) : GP_INVALID_PARAMETER);
}
RT_GUI_API(rt_api_gdip_delete_pen) {
    GpPen *p = (GpPen *)rt_gp_check(GA(0), GP_MAGIC_PEN);
    if (!p) { GP_RET(GP_INVALID_PARAMETER); return; }
    rt_gp_kill(p); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_set_pen_width) {
    GpPen *p = (GpPen *)rt_gp_check(GA(0), GP_MAGIC_PEN);
    float w = rt_gp_f(c, 1);
    if (!p || !(w >= 0)) { GP_RET(GP_INVALID_PARAMETER); return; }
    p->width = w; GP_RET(GP_OK);
}

/* ---- paths: points with GDI+ point types ---- */
#define GP_PT_START 0u
#define GP_PT_LINE 1u
#define GP_PT_CLOSE 0x80u
typedef struct { uint32_t magic; uint32_t fill_mode; int n, cap; float *pts; uint8_t *types; } GpPath;
static bool rt_gp_path_add(GpPath *p, float x, float y, uint8_t type) {
    if (p->n == p->cap) {
        int cap = p->cap ? p->cap * 2 : 16;
        float *np = (float *)realloc(p->pts, (size_t)cap * 2 * sizeof(float));
        if (!np) return false;
        p->pts = np;
        uint8_t *nt = (uint8_t *)realloc(p->types, (size_t)cap);
        if (!nt) return false;
        p->types = nt; p->cap = cap;
    }
    p->pts[2 * p->n] = x; p->pts[2 * p->n + 1] = y; p->types[p->n] = type;
    p->n++;
    return true;
}
RT_GUI_API(rt_api_gdip_create_path) {
    if (!GP(1) || GU(0) > 1) { GP_RET(GP_INVALID_PARAMETER); return; }
    GpPath *p = (GpPath *)calloc(1, sizeof(GpPath));
    if (!p) { GP_RET(GP_OUT_OF_MEMORY); return; }
    p->magic = GP_MAGIC_PATH; p->fill_mode = GU(0);
    rt_gp_out(GP(1), p); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_delete_path) {
    GpPath *p = (GpPath *)rt_gp_check(GA(0), GP_MAGIC_PATH);
    if (!p) { GP_RET(GP_INVALID_PARAMETER); return; }
    free(p->pts); free(p->types); rt_gp_kill(p); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_add_path_rectangle_i) {
    GpPath *p = (GpPath *)rt_gp_check(GA(0), GP_MAGIC_PATH);
    if (!p) { GP_RET(GP_INVALID_PARAMETER); return; }
    float x = (float)GI(1), y = (float)GI(2), w = (float)GI(3), h = (float)GI(4);
    if (w <= 0 || h <= 0) { GP_RET(GP_OK); return; } /* GDI+ adds nothing for an empty rectangle */
    bool ok = rt_gp_path_add(p, x, y, GP_PT_START) && rt_gp_path_add(p, x + w, y, GP_PT_LINE) &&
              rt_gp_path_add(p, x + w, y + h, GP_PT_LINE) && rt_gp_path_add(p, x, y + h, GP_PT_LINE | GP_PT_CLOSE);
    GP_RET(ok ? GP_OK : GP_OUT_OF_MEMORY);
}
RT_GUI_API(rt_api_gdip_winding_mode_outline) {
    /* (GpPath *path, GpMatrix *matrix, REAL flatness)
       shortcut: the points are transformed and the path switches to winding fill, which fills the
       same pixels as the outline; the overlapping edges inside stay in the path, so stroking it
       draws them. Compute the real union when an app strokes the result. */
    GpPath *p = (GpPath *)rt_gp_check(GA(0), GP_MAGIC_PATH);
    GpMatrix *m = GA(1) ? (GpMatrix *)rt_gp_check(GA(1), GP_MAGIC_MATRIX) : NULL;
    if (!p || (GA(1) && !m)) { GP_RET(GP_INVALID_PARAMETER); return; }
    if (m) for (int i = 0; i < p->n; i++) rt_gp_mat_point(m->m, &p->pts[2 * i], &p->pts[2 * i + 1]);
    p->fill_mode = 1;
    GP_RET(GP_OK);
}

/* ---- font families and fonts ---- */
typedef struct { uint32_t magic; uint16_t name[32]; } GpFontFamily;
typedef struct { uint32_t magic; uint16_t family[32]; float em; int32_t style; uint32_t unit; float em_px; RtFontObj *f; } GpFont;

#ifdef __APPLE__
/* Whether a Windows face name maps to an installed font, through text.c's face mapping. */
static bool rt_gp_family_exists(const uint16_t *name) {
    RtFontObj probe; memset(&probe, 0, sizeof(probe));
    size_t n = rt_wcslen16(name);
    memcpy(probe.face, name, RT_MIN(n, 31) * 2);
    bool system_font;
    const char *mac = rt_font_mac_name(&probe, &system_font);
    if (system_font) return true;
    if (!mac) return false;
    CFStringRef fam = CFStringCreateWithCString(NULL, mac, kCFStringEncodingUTF8);
    if (!fam) return false;
    CTFontRef f = CTFontCreateWithName(fam, 12.0, NULL);
    bool ok = false;
    if (f) {
        CFStringRef got = CTFontCopyFamilyName(f);
        ok = got && CFStringCompare(got, fam, kCFCompareCaseInsensitive) == kCFCompareEqualTo;
        if (!ok && got) {
            /* a PostScript or full name also identifies the font */
            CFStringRef ps = CTFontCopyPostScriptName(f), full = CTFontCopyFullName(f);
            ok = (ps && CFStringCompare(ps, fam, kCFCompareCaseInsensitive) == kCFCompareEqualTo) ||
                 (full && CFStringCompare(full, fam, kCFCompareCaseInsensitive) == kCFCompareEqualTo);
            if (ps) CFRelease(ps);
            if (full) CFRelease(full);
        }
        if (got) CFRelease(got);
        CFRelease(f);
    }
    CFRelease(fam);
    return ok;
}
#else
/* Off macOS fonts have fallback metrics only; the families are those of a stock Windows install. */
static bool rt_gp_family_exists(const uint16_t *name) {
    static const char *stock[] = { "Arial", "Courier New", "Times New Roman", "Microsoft Sans Serif", "MS Shell Dlg",
                                   "MS Shell Dlg 2", "Segoe UI", "Tahoma", "Verdana", "Georgia", "Trebuchet MS",
                                   "Consolas", "Lucida Console", "Calibri", "Cambria", "Symbol", "Wingdings" };
    for (size_t i = 0; i < sizeof stock / sizeof stock[0]; i++)
        if (rt_face_is(name, stock[i])) return true;
    return false;
}
#endif

static GpFontFamily *rt_gp_family_new(const uint16_t *name) {
    GpFontFamily *f = (GpFontFamily *)calloc(1, sizeof(GpFontFamily));
    if (!f) return NULL;
    f->magic = GP_MAGIC_FAMILY;
    size_t n = RT_MIN(rt_wcslen16(name), (size_t)31);
    memcpy(f->name, name, n * 2);
    return f;
}
RT_GUI_API(rt_api_gdip_create_font_family_from_name) {
    /* (const WCHAR *name, GpFontCollection *collection, GpFontFamily **family) */
    const uint16_t *name = (const uint16_t *)GP(0);
    if (!name || !GP(2)) { GP_RET(GP_INVALID_PARAMETER); return; }
    if (GA(1)) { GP_RET(GP_FONT_FAMILY_NOT_FOUND); return; } /* no private font collections are made */
    if (!name[0] || !rt_gp_family_exists(name)) { GP_RET(GP_FONT_FAMILY_NOT_FOUND); return; }
    GpFontFamily *f = rt_gp_family_new(name);
    if (!f) { GP_RET(GP_OUT_OF_MEMORY); return; }
    rt_gp_out(GP(2), f); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_get_generic_font_family_sans_serif) {
    if (!GP(0)) { GP_RET(GP_INVALID_PARAMETER); return; }
    GpFontFamily *f = rt_gp_family_new((const uint16_t *)u"Microsoft Sans Serif");
    if (!f) { GP_RET(GP_OUT_OF_MEMORY); return; }
    rt_gp_out(GP(0), f); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_delete_font_family) {
    GpFontFamily *f = (GpFontFamily *)rt_gp_check(GA(0), GP_MAGIC_FAMILY);
    if (!f) { GP_RET(GP_INVALID_PARAMETER); return; }
    rt_gp_kill(f); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_get_family_name) {
    /* (family, WCHAR name[LF_FACESIZE], LANGID language) */
    GpFontFamily *f = (GpFontFamily *)rt_gp_check(GA(0), GP_MAGIC_FAMILY);
    if (!f || !GP(1)) { GP_RET(GP_INVALID_PARAMETER); return; }
    memcpy(GP(1), f->name, 64); GP_RET(GP_OK);
}

static RtFontObj *rt_gp_font_resolve(const uint16_t *family, float em_px, int32_t style) {
    RtFontObj *f = (RtFontObj *)rt_gui_xalloc(sizeof(RtFontObj));
    int32_t h = -(int32_t)lroundf(em_px), weight = (style & 1) ? 700 : 400;
    if (h == 0) h = -1;
    memcpy(f->lf, &h, 4);
    memcpy(f->lf + 16, &weight, 4);
    f->lf[20] = (style & 2) ? 1 : 0;
    f->lf[21] = (style & 4) ? 1 : 0;
    f->lf[22] = (style & 8) ? 1 : 0;
    f->lf[23] = 1; /* DEFAULT_CHARSET */
    memcpy(f->lf + 28, family, RT_MIN(rt_wcslen16(family), (size_t)31) * 2);
    rt_font_resolve(f);
    return f;
}
static uint32_t rt_gp_font_new(const uint16_t *family, float em, int32_t style, uint32_t unit, void *out) {
    float s;
    if (!out || !(em > 0) || !rt_gp_unit_scale(unit, &s) || unit == 1) return GP_INVALID_PARAMETER;
    GpFont *f = (GpFont *)calloc(1, sizeof(GpFont));
    if (!f) return GP_OUT_OF_MEMORY;
    f->magic = GP_MAGIC_FONT;
    memcpy(f->family, family, RT_MIN(rt_wcslen16(family), (size_t)31) * 2);
    f->em = em; f->style = style; f->unit = unit;
    /* shortcut: UnitWorld sizes are taken as pixels, not as the target graphics' world units;
       scale them per graphics when an app draws world-unit text on a transformed page. */
    f->em_px = em * s;
    f->f = rt_gp_font_resolve(f->family, f->em_px, style);
    rt_gp_out(out, f);
    return GP_OK;
}
RT_GUI_API(rt_api_gdip_create_font) {
    /* (const GpFontFamily *family, REAL emSize, INT style, Unit unit, GpFont **font) */
    GpFontFamily *fam = (GpFontFamily *)rt_gp_check(GA(0), GP_MAGIC_FAMILY);
    GP_RET(fam ? rt_gp_font_new(fam->name, rt_gp_f(c, 1), GI(2), GU(3), GP(4)) : GP_INVALID_PARAMETER);
}
static uint32_t rt_gp_font_from_logfont_w(const uint8_t *lfw, void *out) {
    int32_t h; memcpy(&h, lfw, 4);
    int32_t weight; memcpy(&weight, lfw + 16, 4);
    int32_t style = (weight >= 600 ? 1 : 0) | (lfw[20] ? 2 : 0) | (lfw[21] ? 4 : 0) | (lfw[22] ? 8 : 0);
    uint16_t face[32]; memcpy(face, lfw + 28, 64); face[31] = 0;
    if (!face[0]) memcpy(face, u"Microsoft Sans Serif", 42);
    float em;
    if (h < 0) em = (float)-h;
    else {
        /* a positive height is the cell height: the em is that less the internal leading */
        RtFontObj *probe = rt_gp_font_resolve(face, h ? (float)h : 13.0f, style);
        em = h ? (float)h * (float)h / (float)RT_MAX(1, probe->height) : 13.0f;
        rt_font_free(probe);
    }
    return rt_gp_font_new(face, em, style, 0, out); /* UnitWorld: pixels */
}
RT_GUI_API(rt_api_gdip_create_font_from_logfont_a) {
    const uint8_t *lfa = (const uint8_t *)GP(1);
    if (!lfa || !GP(2)) { GP_RET(GP_INVALID_PARAMETER); return; }
    uint8_t lfw[92];
    rt_logfont_a2w(lfa, lfw);
    GP_RET(rt_gp_font_from_logfont_w(lfw, GP(2)));
}
RT_GUI_API(rt_api_gdip_create_font_from_dc) {
    if (!GP(1)) { GP_RET(GP_INVALID_PARAMETER); return; }
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(GA(0));
    RtFontObj *f = dc ? rt_dc_font(dc) : NULL;
    uint8_t lfw[92];
    if (f) memcpy(lfw, f->lf, 92);
    rt_gdi_unlock();
    if (!f) { GP_RET(GP_INVALID_PARAMETER); return; }
    GP_RET(rt_gp_font_from_logfont_w(lfw, GP(1)));
}
RT_GUI_API(rt_api_gdip_delete_font) {
    GpFont *f = (GpFont *)rt_gp_check(GA(0), GP_MAGIC_FONT);
    if (!f) { GP_RET(GP_INVALID_PARAMETER); return; }
    rt_font_free(f->f); rt_gp_kill(f); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_get_family) {
    GpFont *f = (GpFont *)rt_gp_check(GA(0), GP_MAGIC_FONT);
    if (!f || !GP(1)) { GP_RET(GP_INVALID_PARAMETER); return; }
    GpFontFamily *fam = rt_gp_family_new(f->family);
    if (!fam) { GP_RET(GP_OUT_OF_MEMORY); return; }
    rt_gp_out(GP(1), fam); GP_RET(GP_OK);
}

/* ---- graphics ---- */
typedef struct {
    uint32_t magic;
    uint64_t hdc;             /* a Graphics on an HDC */
    GpImage *img;             /* or on an image */
    float world[6];
    uint32_t page_unit; float page_scale;
    int smoothing, comp_mode, comp_quality, text_hint, interp, pixel_offset;
    uint64_t got_dc;          /* GetDC's DC for an image Graphics */
    uint64_t got_bmp, got_old;
    uint32_t *got_copy;
} GpGraphics;
static GpGraphics *rt_gp_graphics_new(uint64_t hdc, GpImage *img) {
    GpGraphics *g = (GpGraphics *)calloc(1, sizeof(GpGraphics));
    if (!g) return NULL;
    g->magic = GP_MAGIC_GRAPHICS; g->hdc = hdc; g->img = img;
    rt_gp_mat_identity(g->world);
    g->page_unit = 1; g->page_scale = 1.0f; /* UnitDisplay: pixels on a screen */
    return g;
}
RT_GUI_API(rt_api_gdip_create_from_hdc) {
    if (!GP(1)) { GP_RET(GP_INVALID_PARAMETER); return; }
    rt_gdi_lock();
    bool ok = rt_dc_get(GA(0)) != NULL;
    rt_gdi_unlock();
    if (!ok) { GP_RET(GP_OUT_OF_MEMORY); return; } /* what GDI+ reports for an invalid HDC */
    GpGraphics *g = rt_gp_graphics_new(GA(0), NULL);
    if (!g) { GP_RET(GP_OUT_OF_MEMORY); return; }
    rt_gp_out(GP(1), g); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_get_image_graphics_context) {
    GpImage *im = (GpImage *)rt_gp_check(GA(0), GP_MAGIC_IMAGE);
    if (!im || !GP(1)) { GP_RET(GP_INVALID_PARAMETER); return; }
    GpGraphics *g = rt_gp_graphics_new(0, im);
    if (!g) { GP_RET(GP_OUT_OF_MEMORY); return; }
    rt_gp_out(GP(1), g); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_create_bitmap_from_graphics) {
    /* (INT width, INT height, GpGraphics *target, GpBitmap **bitmap) */
    GpGraphics *g = (GpGraphics *)rt_gp_check(GA(2), GP_MAGIC_GRAPHICS);
    if (!g || !GP(3) || GI(0) <= 0 || GI(1) <= 0) { GP_RET(GP_INVALID_PARAMETER); return; }
    GpImage *im = rt_gp_image_new(GI(0), GI(1), GP_PF_32PARGB);
    if (!im) { GP_RET(GP_OUT_OF_MEMORY); return; }
    rt_gp_out(GP(3), im); GP_RET(GP_OK);
}
static bool rt_gp_release_dc_now(GpGraphics *g); /* below */
RT_GUI_API(rt_api_gdip_delete_graphics) {
    GpGraphics *g = (GpGraphics *)rt_gp_check(GA(0), GP_MAGIC_GRAPHICS);
    if (!g) { GP_RET(GP_INVALID_PARAMETER); return; }
    if (g->got_dc) rt_gp_release_dc_now(g);
    rt_gp_kill(g); GP_RET(GP_OK);
}
#define GP_GRAPHICS(i) GpGraphics *g = (GpGraphics *)rt_gp_check(GA(i), GP_MAGIC_GRAPHICS); \
    if (!g) { GP_RET(GP_INVALID_PARAMETER); return; } \
    if (g->got_dc) { GP_RET(GP_OBJECT_BUSY); return; }
RT_GUI_API(rt_api_gdip_set_page_unit) {
    GP_GRAPHICS(0);
    float s;
    if (GU(1) == 0 || !rt_gp_unit_scale(GU(1), &s)) { GP_RET(GP_INVALID_PARAMETER); return; } /* UnitWorld isn't a page unit */
    g->page_unit = GU(1); g->page_scale = s; GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_set_smoothing_mode) {
    GP_GRAPHICS(0);
    if (GI(1) < 0 || GI(1) > 6) { GP_RET(GP_INVALID_PARAMETER); return; }
    g->smoothing = GI(1); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_set_compositing_mode) {
    GP_GRAPHICS(0);
    if (GU(1) > 1) { GP_RET(GP_INVALID_PARAMETER); return; }
    g->comp_mode = GI(1); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_set_compositing_quality) {
    GP_GRAPHICS(0);
    if (GI(1) < 0 || GI(1) > 4) { GP_RET(GP_INVALID_PARAMETER); return; }
    g->comp_quality = GI(1); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_set_text_rendering_hint) {
    GP_GRAPHICS(0);
    if (GU(1) > 5) { GP_RET(GP_INVALID_PARAMETER); return; }
    g->text_hint = GI(1); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_set_interpolation_mode) {
    GP_GRAPHICS(0);
    if (GI(1) < 0 || GI(1) > 7) { GP_RET(GP_INVALID_PARAMETER); return; }
    g->interp = GI(1); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_reset_world_transform) { GP_GRAPHICS(0); rt_gp_mat_identity(g->world); GP_RET(GP_OK); }
RT_GUI_API(rt_api_gdip_set_world_transform) {
    GP_GRAPHICS(0);
    GpMatrix *m = (GpMatrix *)rt_gp_check(GA(1), GP_MAGIC_MATRIX);
    if (!m) { GP_RET(GP_INVALID_PARAMETER); return; }
    memcpy(g->world, m->m, sizeof(g->world)); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_translate_world_transform) {
    GP_GRAPHICS(0);
    float op[6]; rt_gp_mat_translate(op, rt_gp_f(c, 1), rt_gp_f(c, 2));
    GP_RET(rt_gp_mat_apply(g->world, op, GU(3)) ? GP_OK : GP_INVALID_PARAMETER);
}
RT_GUI_API(rt_api_gdip_scale_world_transform) {
    GP_GRAPHICS(0);
    float op[6]; rt_gp_mat_scale(op, rt_gp_f(c, 1), rt_gp_f(c, 2));
    GP_RET(rt_gp_mat_apply(g->world, op, GU(3)) ? GP_OK : GP_INVALID_PARAMETER);
}
RT_GUI_API(rt_api_gdip_rotate_world_transform) {
    GP_GRAPHICS(0);
    float op[6]; rt_gp_mat_rotate(op, rt_gp_f(c, 1));
    GP_RET(rt_gp_mat_apply(g->world, op, GU(2)) ? GP_OK : GP_INVALID_PARAMETER);
}
RT_GUI_API(rt_api_gdip_get_clip) {
    /* No SetClip is lowered, so the Graphics clip is always the infinite region. */
    GP_GRAPHICS(0);
    GpRegion *r = (GpRegion *)rt_gp_check(GA(1), GP_MAGIC_REGION);
    if (!r) { GP_RET(GP_INVALID_PARAMETER); return; }
    r->infinite = true; r->n = 0;
    GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_get_region_bounds) {
    /* (region, graphics, GpRectF *rect) */
    GpRegion *r = (GpRegion *)rt_gp_check(GA(0), GP_MAGIC_REGION);
    if (!r || !rt_gp_check(GA(1), GP_MAGIC_GRAPHICS) || !GP(2)) { GP_RET(GP_INVALID_PARAMETER); return; }
    GpRectF b = rt_gp_region_bounds(r);
    memcpy(GP(2), &b, 16); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_get_region_hrgn) {
    /* (region, graphics, HRGN *hrgn): NULL for the infinite region */
    GpRegion *r = (GpRegion *)rt_gp_check(GA(0), GP_MAGIC_REGION);
    if (!r || !rt_gp_check(GA(1), GP_MAGIC_GRAPHICS) || !GP(2)) { GP_RET(GP_INVALID_PARAMETER); return; }
    uint64_t h = 0;
    if (!r->infinite) {
        h = rt_rgn_new(rt_rect(0, 0, 0, 0));
        rt_gdi_lock();
        RtGdiObj *o = rt_gdi_get(h, RT_GO_REGION);
        if (o) {
            o->rgn.n = 0;
            for (int i = 0; i < r->n; i++)
                rt_rgn_add_rect(&o->rgn, rt_rect((int)floorf(r->r[i].x), (int)floorf(r->r[i].y), (int)ceilf(r->r[i].x + r->r[i].w), (int)ceilf(r->r[i].y + r->r[i].h)));
        }
        rt_gdi_unlock();
    }
    memcpy(GP(2), &h, 8); GP_RET(h || r->infinite ? GP_OK : GP_OUT_OF_MEMORY);
}

/* ---- string formats ---- */
typedef struct { int32_t first, length; } GpRange;
typedef struct {
    uint32_t magic; int32_t flags; int align, line_align, trimming; bool typographic, generic;
    int nranges; GpRange ranges[32];
} GpStringFormat;
static GpStringFormat g_gp_fmt_default = { GP_MAGIC_FORMAT, 0, 0, 0, 1, false, true, 0, { { 0, 0 } } };
static GpStringFormat g_gp_fmt_typographic = { GP_MAGIC_FORMAT, 0x4 | 0x2000 | 0x4000, 0, 0, 0, true, true, 0, { { 0, 0 } } };
RT_GUI_API(rt_api_gdip_create_string_format) {
    if (!GP(2)) { GP_RET(GP_INVALID_PARAMETER); return; }
    GpStringFormat *f = (GpStringFormat *)calloc(1, sizeof(GpStringFormat));
    if (!f) { GP_RET(GP_OUT_OF_MEMORY); return; }
    f->magic = GP_MAGIC_FORMAT; f->flags = GI(0); f->trimming = 1;
    rt_gp_out(GP(2), f); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_string_format_get_generic_default) { GP_RET(rt_gp_out(GP(0), &g_gp_fmt_default) ? GP_OK : GP_INVALID_PARAMETER); }
RT_GUI_API(rt_api_gdip_string_format_get_generic_typographic) { GP_RET(rt_gp_out(GP(0), &g_gp_fmt_typographic) ? GP_OK : GP_INVALID_PARAMETER); }
RT_GUI_API(rt_api_gdip_clone_string_format) {
    GpStringFormat *s = (GpStringFormat *)rt_gp_check(GA(0), GP_MAGIC_FORMAT);
    if (!s || !GP(1)) { GP_RET(GP_INVALID_PARAMETER); return; }
    GpStringFormat *f = (GpStringFormat *)malloc(sizeof(GpStringFormat));
    if (!f) { GP_RET(GP_OUT_OF_MEMORY); return; }
    *f = *s; f->generic = false;
    rt_gp_out(GP(1), f); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_delete_string_format) {
    GpStringFormat *f = (GpStringFormat *)rt_gp_check(GA(0), GP_MAGIC_FORMAT);
    if (!f) { GP_RET(GP_INVALID_PARAMETER); return; }
    if (!f->generic) rt_gp_kill(f); /* the generic formats live as long as GDI+ */
    GP_RET(GP_OK);
}
#define GP_FORMAT(i) GpStringFormat *f = (GpStringFormat *)rt_gp_check(GA(i), GP_MAGIC_FORMAT); \
    if (!f) { GP_RET(GP_INVALID_PARAMETER); return; }
RT_GUI_API(rt_api_gdip_set_string_format_align) { GP_FORMAT(0); if (GU(1) > 2) { GP_RET(GP_INVALID_PARAMETER); return; } f->align = GI(1); GP_RET(GP_OK); }
RT_GUI_API(rt_api_gdip_set_string_format_line_align) { GP_FORMAT(0); if (GU(1) > 2) { GP_RET(GP_INVALID_PARAMETER); return; } f->line_align = GI(1); GP_RET(GP_OK); }
RT_GUI_API(rt_api_gdip_set_string_format_trimming) { GP_FORMAT(0); if (GU(1) > 5) { GP_RET(GP_INVALID_PARAMETER); return; } f->trimming = GI(1); GP_RET(GP_OK); }
RT_GUI_API(rt_api_gdip_set_string_format_flags) { GP_FORMAT(0); f->flags = GI(1); GP_RET(GP_OK); }
RT_GUI_API(rt_api_gdip_get_string_format_flags) {
    GP_FORMAT(0);
    if (!GP(1)) { GP_RET(GP_INVALID_PARAMETER); return; }
    memcpy(GP(1), &f->flags, 4); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_set_string_format_measurable_character_ranges) {
    GP_FORMAT(0);
    int n = GI(1);
    if (n < 0 || n > 32 || (n && !GP(2))) { GP_RET(n > 32 ? GP_VALUE_OVERFLOW : GP_INVALID_PARAMETER); return; }
    f->nranges = n;
    if (n) memcpy(f->ranges, GP(2), (size_t)n * sizeof(GpRange));
    GP_RET(GP_OK);
}

/* ---- text layout ----
   Lines are laid out in pixels from the font's glyph advances: hard breaks at CR/LF, word
   wrapping at spaces (or inside a word too long for the line), trailing spaces left out of
   the width unless MeasureTrailingSpaces, and ellipsis trimming for text that doesn't fit. */
typedef struct { int start, len; float x, y, w; bool ellipsis; } GpLine;
typedef struct {
    GpLine *lines; int nlines;
    float pad, line_h, ascent;
    GpRectF box;            /* what MeasureString reports */
    int fitted;             /* code units laid out */
} GpLayout;

static float rt_gp_adv(RtFontObj *f, const uint16_t *s, int i, int n, int *used) {
    uint32_t ch = rt_w_next(s, n, i, used);
    if (ch == '\t') return (float)rt_font_glyph(f, ' ').adv * 4.0f;
    return (float)rt_font_glyph(f, ch).adv;
}
static float rt_gp_width(RtFontObj *f, const uint16_t *s, int start, int len) {
    float w = 0;
    for (int i = start; i < start + len;) { int u; w += rt_gp_adv(f, s, i, start + len, &u); i += u; }
    return w;
}

static void rt_gp_layout(const uint16_t *s, int n, GpFont *font, const GpRectF *rc, const GpStringFormat *fmt, GpLayout *L) {
    memset(L, 0, sizeof(*L));
    RtFontObj *f = font->f;
    int32_t flags = fmt ? fmt->flags : 0;
    bool typographic = fmt && fmt->typographic;
    L->pad = typographic ? 0.0f : font->em_px / 6.0f;
    L->line_h = (float)(f->height + f->ext_leading);
    L->ascent = (float)f->ascent;
    bool wrap = !(flags & 0x1000) && rc->w > 0;
    float avail = rc->w > 0 ? rc->w - 2 * L->pad : 1e30f;
    if (avail < 0) avail = 0;
    bool trailing = (flags & 0x800) != 0;
    int cap = 8;
    L->lines = (GpLine *)calloc((size_t)cap, sizeof(GpLine));
    int i = 0;
    while (i < n && L->lines) {
        /* one paragraph up to the next hard break */
        int pe = i;
        while (pe < n && s[pe] != '\n' && s[pe] != '\r') pe++;
        int ls = i;
        do {
            int le = pe;
            if (wrap) {
                float w = 0; int last_space = -1, k = ls;
                while (k < pe) {
                    int u; float a = rt_gp_adv(f, s, k, pe, &u);
                    if (s[k] == ' ') last_space = k;
                    else if (w + a > avail && k > ls) { le = last_space > ls ? last_space : k; break; }
                    w += a; k += u;
                }
            }
            if (L->nlines == cap) {
                cap *= 2;
                GpLine *nl = (GpLine *)realloc(L->lines, (size_t)cap * sizeof(GpLine));
                if (!nl) break;
                L->lines = nl;
            }
            int vis = le;
            if (!trailing) while (vis > ls && s[vis - 1] == ' ') vis--;
            GpLine *ln = &L->lines[L->nlines++];
            ln->start = ls; ln->len = vis - ls; ln->w = rt_gp_width(f, s, ls, vis - ls);
            ls = le;
            while (ls < pe && s[ls] == ' ' && wrap) ls++; /* the break eats the spaces */
        } while (ls < pe);
        if (pe < n && s[pe] == '\r' && pe + 1 < n && s[pe + 1] == '\n') pe++;
        i = pe < n ? pe + 1 : pe;
        if (pe >= n) break;
        if (i >= n) { /* a final line break starts an empty line */
            if (L->nlines < cap) { GpLine *ln = &L->lines[L->nlines++]; memset(ln, 0, sizeof(*ln)); ln->start = n; }
        }
    }
    if (n == 0) L->nlines = 0;
    /* lines that fit the height: LineLimit keeps whole lines only */
    int shown = L->nlines;
    if (rc->h > 0) {
        float fit = rc->h / L->line_h;
        int whole = (int)floorf(fit + 1e-4f), part = (int)ceilf(fit - 1e-4f);
        shown = RT_MIN(shown, (flags & 0x2000) ? whole : part);
        if (shown < 0) shown = 0;
    }
    bool trimmed = shown < L->nlines;
    L->nlines = shown;
    /* ellipsis trimming: the last line shown, and any line wider than the rectangle */
    int trim = fmt ? fmt->trimming : 1;
    if ((trim == 3 || trim == 4 || trim == 5) && rc->w > 0) {
        float ell = (float)rt_font_glyph(f, 0x2026).adv;
        for (int k = 0; k < L->nlines; k++) {
            GpLine *ln = &L->lines[k];
            bool cut = ln->w > avail + 0.01f || (trimmed && k == L->nlines - 1);
            if (!cut) continue;
            int e = ln->start + ln->len;
            while (e > ln->start && rt_gp_width(f, s, ln->start, e - ln->start) + ell > avail) e--;
            if (trim == 4) { int w = e; while (w > ln->start && s[w - 1] != ' ') w--; if (w > ln->start) e = w; }
            while (e > ln->start && s[e - 1] == ' ') e--;
            ln->len = e - ln->start; ln->ellipsis = true;
            ln->w = rt_gp_width(f, s, ln->start, ln->len) + ell;
        }
    }
    /* positions */
    float maxw = 0;
    for (int k = 0; k < L->nlines; k++) maxw = fmaxf(maxw, L->lines[k].w);
    float total_h = L->line_h * (float)L->nlines;
    int align = fmt ? fmt->align : 0, lalign = fmt ? fmt->line_align : 0;
    float top = rc->y;
    if (rc->h > 0 && lalign == 1) top = rc->y + (rc->h - total_h) / 2;
    else if (rc->h > 0 && lalign == 2) top = rc->y + rc->h - total_h;
    float minx = 1e30f;
    for (int k = 0; k < L->nlines; k++) {
        GpLine *ln = &L->lines[k];
        float x = rc->x + L->pad;
        float room = rc->w > 0 ? avail : maxw;
        if (align == 1) x += (room - ln->w) / 2;
        else if (align == 2) x += room - ln->w;
        if (rc->w <= 0 && align != 0) x = rc->x + L->pad - (align == 1 ? ln->w / 2 : ln->w); /* around the point */
        ln->x = x; ln->y = top + L->line_h * (float)k;
        minx = fminf(minx, x);
    }
    L->fitted = L->nlines ? L->lines[L->nlines - 1].start + L->lines[L->nlines - 1].len : 0;
    if (L->nlines && L->fitted < n && !trimmed) L->fitted = n;
    if (!L->nlines) minx = rc->x + L->pad;
    L->box = (GpRectF){ minx - L->pad, top, maxw + 2 * L->pad, total_h };
    if (rc->w > 0 && L->box.w > rc->w && !(flags & 0x4000)) L->box.w = rc->w;
}
static int rt_gp_strlen(const uint16_t *s, int n) { return n >= 0 ? n : (int)rt_wcslen16(s); }

RT_GUI_API(rt_api_gdip_measure_string) {
    /* (graphics, const WCHAR *text, INT length, const GpFont *font, const RectF *layout,
        const GpStringFormat *format, RectF *bbox, INT *codepointsFitted, INT *linesFilled) */
    GP_GRAPHICS(0);
    const uint16_t *s = (const uint16_t *)GP(1);
    GpFont *font = (GpFont *)rt_gp_check(GA(3), GP_MAGIC_FONT);
    const GpRectF *rc = (const GpRectF *)GP(4);
    GpStringFormat *fmt = GA(5) ? (GpStringFormat *)rt_gp_check(GA(5), GP_MAGIC_FORMAT) : NULL;
    if (!s || !font || !rc || !GP(6) || (GA(5) && !fmt)) { GP_RET(GP_INVALID_PARAMETER); return; }
    (void)g;
    GpLayout L;
    rt_gp_layout(s, rt_gp_strlen(s, GI(2)), font, rc, fmt, &L);
    memcpy(GP(6), &L.box, 16);
    if (GP(7)) memcpy(GP(7), &L.fitted, 4);
    if (GP(8)) memcpy(GP(8), &L.nlines, 4);
    free(L.lines);
    GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_measure_character_ranges) {
    /* (graphics, text, INT length, font, const RectF *layout, format, INT regionCount, GpRegion **regions) */
    GP_GRAPHICS(0);
    const uint16_t *s = (const uint16_t *)GP(1);
    GpFont *font = (GpFont *)rt_gp_check(GA(3), GP_MAGIC_FONT);
    const GpRectF *rc = (const GpRectF *)GP(4);
    GpStringFormat *fmt = (GpStringFormat *)rt_gp_check(GA(5), GP_MAGIC_FORMAT);
    int count = GI(6);
    const uint64_t *regions = (const uint64_t *)GP(7);
    if (!s || !font || !rc || !fmt || !regions || count != fmt->nranges) { GP_RET(GP_INVALID_PARAMETER); return; }
    (void)g;
    int n = rt_gp_strlen(s, GI(2));
    GpLayout L;
    rt_gp_layout(s, n, font, rc, fmt, &L);
    uint32_t st = GP_OK;
    for (int r = 0; r < count; r++) {
        GpRegion *rg = (GpRegion *)rt_gp_check(regions[r], GP_MAGIC_REGION);
        if (!rg) { st = GP_INVALID_PARAMETER; break; }
        rg->infinite = false; rg->n = 0;
        int a = fmt->ranges[r].first, b = a + fmt->ranges[r].length;
        if (a < 0 || b > n || b < a) { st = GP_INVALID_PARAMETER; break; }
        for (int k = 0; k < L.nlines; k++) {
            GpLine *ln = &L.lines[k];
            int s0 = RT_MAX(a, ln->start), s1 = RT_MIN(b, ln->start + ln->len);
            if (s1 <= s0) continue;
            float x0 = ln->x + rt_gp_width(font->f, s, ln->start, s0 - ln->start);
            float w = rt_gp_width(font->f, s, s0, s1 - s0);
            rt_gp_region_add(rg, (GpRectF){ x0, ln->y, w, L.line_h });
        }
    }
    free(L.lines);
    GP_RET(st);
}
RT_GUI_API(rt_api_gdip_get_font_height) {
    /* (font, graphics, REAL *height): the line spacing in the graphics' page units */
    GpFont *f = (GpFont *)rt_gp_check(GA(0), GP_MAGIC_FONT);
    GpGraphics *g = GA(1) ? (GpGraphics *)rt_gp_check(GA(1), GP_MAGIC_GRAPHICS) : NULL;
    if (!f || !GP(2) || (GA(1) && !g)) { GP_RET(GP_INVALID_PARAMETER); return; }
    float h = (float)(f->f->height + f->f->ext_leading);
    if (g) h /= g->page_scale;
    memcpy(GP(2), &h, 4); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_get_log_font_w) {
    GpFont *f = (GpFont *)rt_gp_check(GA(0), GP_MAGIC_FONT);
    if (!f || !rt_gp_check(GA(1), GP_MAGIC_GRAPHICS) || !GP(2)) { GP_RET(GP_INVALID_PARAMETER); return; }
    memcpy(GP(2), f->f->lf, 92); GP_RET(GP_OK);
}
