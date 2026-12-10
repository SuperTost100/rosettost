/* ============================ Resources: icons, cursors, bitmaps and strings ============================
   An icon or cursor is an image the glue keeps itself at one size: a color plane with straight
   (not premultiplied) alpha and a 1-bit AND mask. Images come from RT_GROUP_ICON/RT_ICON and
   RT_GROUP_CURSOR/RT_CURSOR resources, .ico and .cur files (BMP or PNG images, PNG decoded by
   AppKit on macOS), bitmaps (CreateIconIndirect), or are drawn for the system icons and cursors.

   Handles: 0x07000000 | slot for these. 0x05000000 | IDC_* id and 0x06000000 | IDI_* id are the
   system cursors and icons, and their images are made the first time something draws or reads
   them. Icons from LoadIcon, LoadCursor and LR_SHARED are shared: loading the same one again
   returns the same handle and DestroyIcon leaves it alone, as on Windows. */
#define RT_GUI_HAVE_RESOURCES 1

typedef struct {
    int w, h;              /* pixels */
    int hx, hy;            /* hot spot (the center for icons) */
    bool cursor;           /* ICONINFO.fIcon is FALSE */
    bool color;            /* has a color plane; a monochrome icon has only the AND and XOR masks */
    bool alpha;            /* the color plane's alpha channel is used */
    uint32_t *px;          /* w*h 0xAARRGGBB; for monochrome icons the XOR mask, black or white */
    uint8_t *mask;         /* w*h AND mask: 1 keeps the destination pixel */
    bool shared;
    uint64_t key_hinst;    /* shared icons: what was loaded */
    uint16_t key_id;
    uint16_t *key_name;
    int key_cx, key_cy;
    void *ns_cursor;       /* NSCursor made from the image (macOS), retained */
} RtIcon;

#define RT_ICON_BASE 0x07000000ULL
#define RT_MAX_ICONS 8192
#define RT_SYS_ICON_FIRST 32512
#define RT_SYS_ICON_COUNT 160
static RtIcon *g_icons[RT_MAX_ICONS];
static RtIcon *g_sys_icons[2][RT_SYS_ICON_COUNT]; /* [0] cursors, [1] icons */
static pthread_mutex_t g_icon_mu;
static pthread_once_t g_icon_once = PTHREAD_ONCE_INIT;
static void rt_icon_mu_init(void) {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&g_icon_mu, &a);
    pthread_mutexattr_destroy(&a);
}
/* Lock order: the icon lock, then the GDI lock. */
static void rt_icon_lock(void) { pthread_once(&g_icon_once, rt_icon_mu_init); pthread_mutex_lock(&g_icon_mu); }
static void rt_icon_unlock(void) { pthread_mutex_unlock(&g_icon_mu); }

static RtIcon *rt_icon_alloc(int w, int h) {
    if (w <= 0 || h <= 0 || w > 2048 || h > 2048) return NULL;
    RtIcon *ic = (RtIcon *)rt_gui_xalloc(sizeof(RtIcon));
    ic->w = w; ic->h = h;
    ic->px = (uint32_t *)rt_gui_xalloc((size_t)w * (size_t)h * 4);
    ic->mask = (uint8_t *)rt_gui_xalloc((size_t)w * (size_t)h);
    ic->color = true;
    ic->hx = w / 2; ic->hy = h / 2;
    return ic;
}
static void rt_icon_free(RtIcon *ic) {
    if (!ic) return;
#ifdef __APPLE__
    if (ic->ns_cursor) {
        /* AppKit may still show it; let go of it on the main thread. */
        void *nc = ic->ns_cursor;
        dispatch_async(dispatch_get_main_queue(), ^{ CFRelease(nc); });
    }
#endif
    free(ic->px); free(ic->mask); free(ic->key_name); free(ic);
}
static RtIcon *rt_icon_clone(const RtIcon *s) {
    RtIcon *ic = rt_icon_alloc(s->w, s->h);
    if (!ic) return NULL;
    memcpy(ic->px, s->px, (size_t)s->w * (size_t)s->h * 4);
    memcpy(ic->mask, s->mask, (size_t)s->w * (size_t)s->h);
    ic->hx = s->hx; ic->hy = s->hy; ic->cursor = s->cursor; ic->color = s->color; ic->alpha = s->alpha;
    return ic;
}
/* Takes ownership of `ic`. Returns its handle, or 0 when the table is full. */
static uint64_t rt_icon_register(RtIcon *ic) {
    if (!ic) return 0;
    rt_icon_lock();
    for (int i = 1; i < RT_MAX_ICONS; i++) {
        if (!g_icons[i]) { g_icons[i] = ic; rt_icon_unlock(); return RT_ICON_BASE | (uint64_t)i; }
    }
    rt_icon_unlock();
    rt_icon_free(ic);
    g_last_error = 8; /* ERROR_NOT_ENOUGH_MEMORY */
    return 0;
}

static RtIcon *rt_icon_make_system(bool cursor, uint16_t id); /* below */

/* The icon behind a handle, the system ones made on first use. Caller holds the icon lock. */
static RtIcon *rt_icon_lookup(uint64_t h) {
    uint64_t kind = h & ~0xFFFFULL;
    uint32_t low = (uint32_t)(h & 0xFFFFu);
    if (kind == RT_ICON_BASE) return low < RT_MAX_ICONS ? g_icons[low] : NULL;
    if (kind == 0x05000000ULL || kind == 0x06000000ULL) {
        if (low < RT_SYS_ICON_FIRST || low >= RT_SYS_ICON_FIRST + RT_SYS_ICON_COUNT) return NULL;
        int c = kind == 0x05000000ULL ? 0 : 1;
        RtIcon **slot = &g_sys_icons[c][low - RT_SYS_ICON_FIRST];
        if (!*slot) *slot = rt_icon_make_system(c == 0, (uint16_t)low);
        return *slot;
    }
    return NULL;
}

/* ---- decoding ---- */
static void rt_icon_unpremultiply(uint32_t *px, size_t n) {
    for (size_t i = 0; i < n; i++) {
        uint32_t v = px[i], a = v >> 24;
        if (a == 0) { px[i] = 0; continue; }
        if (a == 255) continue;
        uint32_t r = RT_MIN(255u, (((v >> 16) & 255u) * 255u + a / 2) / a);
        uint32_t g = RT_MIN(255u, (((v >> 8) & 255u) * 255u + a / 2) / a);
        uint32_t b = RT_MIN(255u, ((v & 255u) * 255u + a / 2) / a);
        px[i] = (a << 24) | (r << 16) | (g << 8) | b;
    }
}

#ifdef __APPLE__
/* Draw a CGImage into a new icon of size w x h (straight alpha). */
static RtIcon *rt_icon_from_cgimage(CGImageRef img, int w, int h) {
    RtIcon *ic = rt_icon_alloc(w, h);
    if (!ic) return NULL;
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef ctx = CGBitmapContextCreate(ic->px, (size_t)w, (size_t)h, 8, (size_t)w * 4, cs,
                                             (CGBitmapInfo)kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
    CGColorSpaceRelease(cs);
    if (!ctx) { rt_icon_free(ic); return NULL; }
    CGContextSetInterpolationQuality(ctx, kCGInterpolationHigh);
    CGContextDrawImage(ctx, CGRectMake(0, 0, w, h), img);
    CGContextRelease(ctx);
    rt_icon_unpremultiply(ic->px, (size_t)w * (size_t)h);
    for (int i = 0; i < w * h; i++) ic->mask[i] = (ic->px[i] >> 24) == 0;
    ic->alpha = true;
    return ic;
}
static RtIcon *rt_icon_from_nsimage(NSImage *im, int w, int h) {
    if (!im) return NULL;
    NSRect r = NSMakeRect(0, 0, w, h);
    CGImageRef cg = [im CGImageForProposedRect:&r context:nil hints:nil];
    return cg ? rt_icon_from_cgimage(cg, w, h) : NULL;
}
static RtIcon *rt_icon_from_png(const uint8_t *p, uint32_t n) {
    @autoreleasepool {
        NSData *d = [NSData dataWithBytes:p length:n];
        NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithData:d];
        CGImageRef img = rep ? [rep CGImage] : NULL;
        if (!img) return NULL;
        return rt_icon_from_cgimage(img, (int)CGImageGetWidth(img), (int)CGImageGetHeight(img));
    }
}
#else
static RtIcon *rt_icon_from_png(const uint8_t *p, uint32_t n) {
    /* shortcut: PNG icons are decoded by AppKit only; add a decoder for other hosts if needed */
    (void)p; (void)n;
    return NULL;
}
#endif

/* Size of a packed DIB's header, bit masks and color table. 0 when it is not a DIB. */
static uint32_t rt_dib_header_size(const uint8_t *bi, uint32_t n) {
    if (n < 12) return 0;
    uint32_t hs = rd32((uint64_t)(uintptr_t)bi);
    if (hs == 12) {
        uint16_t bpp = rd16((uint64_t)(uintptr_t)(bi + 10));
        uint32_t t = 12 + (bpp <= 8 ? 3u << bpp : 0);
        return t <= n ? t : 0;
    }
    if (hs < 40 || hs > n) return 0;
    uint16_t bpp = rd16((uint64_t)(uintptr_t)(bi + 14));
    uint32_t comp = rd32((uint64_t)(uintptr_t)(bi + 16)), used = rd32((uint64_t)(uintptr_t)(bi + 32));
    uint32_t t = hs;
    if (hs == 40 && comp == 3) t += 12;
    if (hs == 40 && comp == 6) t += 16;
    if (bpp <= 8) t += 4u * (used && used <= 256 ? used : (1u << bpp));
    return t <= n ? t : 0;
}

/* An icon image in DIB form: BITMAPINFOHEADER with double height, color table, XOR bits, AND mask. */
static RtIcon *rt_icon_from_dib(const uint8_t *p, uint32_t n) {
    uint32_t ht = rt_dib_header_size(p, n);
    if (!ht || rd32((uint64_t)(uintptr_t)p) < 40) return NULL;
    uint8_t *hdr = (uint8_t *)rt_gui_xalloc(ht);
    memcpy(hdr, p, ht);
    int32_t w, h2; memcpy(&w, hdr + 4, 4); memcpy(&h2, hdr + 8, 4);
    int32_t h = (h2 < 0 ? -h2 : h2) / 2;
    if (w <= 0 || h <= 0) { free(hdr); return NULL; }
    memcpy(hdr + 8, &h, 4); /* the XOR plane alone, bottom-up */
    RtDibInfo di;
    bool ok = rt_dib_parse(hdr, 0, &di);
    free(hdr);
    if (!ok) return NULL;
    const uint8_t *bits = p + ht;
    size_t xor_sz = (size_t)di.stride * (size_t)h;
    size_t and_stride = ((size_t)w + 31) / 32 * 4;
    if (ht + xor_sz > n) return NULL;
    const uint8_t *andm = (ht + xor_sz + and_stride * (size_t)h <= n) ? bits + xor_sz : NULL;
    RtIcon *ic = rt_icon_alloc(w, h);
    if (!ic) return NULL;
    ic->color = di.bpp != 1;
    bool any_alpha = false;
    for (int y = 0; y < h; y++) {
        const uint8_t *row = bits + (size_t)(h - 1 - y) * (size_t)di.stride;
        for (int x = 0; x < w; x++) {
            uint32_t v = rt_dib_get(&di, bits, x, y);
            if (di.bpp == 32) { uint32_t a = row[4 * x + 3]; v |= a << 24; if (a) any_alpha = true; }
            if (di.bpp == 1) v = ((((v >> 16) & 255) + ((v >> 8) & 255) + (v & 255)) >= 384) ? 0xFFFFFFu : 0;
            ic->px[(size_t)y * w + x] = v;
            uint8_t m = 0;
            if (andm) m = (andm[(size_t)(h - 1 - y) * and_stride + (x >> 3)] >> (7 - (x & 7))) & 1;
            ic->mask[(size_t)y * w + x] = m;
        }
    }
    if (any_alpha) {
        ic->alpha = true;
        if (!andm) for (int i = 0; i < w * h; i++) ic->mask[i] = (ic->px[i] >> 24) == 0;
    } else {
        for (int i = 0; i < w * h; i++) ic->px[i] &= 0xFFFFFFu;
    }
    return ic;
}

/* An RT_ICON or RT_CURSOR resource (a cursor starts with its hot spot), or an image of a file. */
static RtIcon *rt_icon_decode(const uint8_t *d, uint32_t n, bool cursor_res) {
    int hx = 0, hy = 0;
    if (cursor_res) {
        if (n < 4) return NULL;
        hx = rd16((uint64_t)(uintptr_t)d); hy = rd16((uint64_t)(uintptr_t)(d + 2));
        d += 4; n -= 4;
    }
    RtIcon *ic = (n >= 8 && memcmp(d, "\x89PNG\r\n\x1a\n", 8) == 0) ? rt_icon_from_png(d, n) : rt_icon_from_dib(d, n);
    if (ic && cursor_res) { ic->cursor = true; ic->hx = hx; ic->hy = hy; }
    return ic;
}

/* A copy of `s` resampled to w x h: area averaging for alpha icons, nearest pixel for mask icons
   (whose AND and XOR planes must stay exact). The hot spot scales along. */
static RtIcon *rt_icon_scaled(const RtIcon *s, int w, int h) {
    RtIcon *ic = rt_icon_alloc(w, h);
    if (!ic) return NULL;
    ic->cursor = s->cursor; ic->color = s->color; ic->alpha = s->alpha;
    ic->hx = s->hx * w / s->w; ic->hy = s->hy * h / s->h;
    double fx = (double)s->w / w, fy = (double)s->h / h;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            size_t o = (size_t)y * w + x;
            if (!s->alpha || (fx <= 1.0 && fy <= 1.0)) {
                int sx = RT_MIN(s->w - 1, (int)((x + 0.5) * fx)), sy = RT_MIN(s->h - 1, (int)((y + 0.5) * fy));
                ic->px[o] = s->px[(size_t)sy * s->w + sx];
                ic->mask[o] = s->mask[(size_t)sy * s->w + sx];
                continue;
            }
            double x0 = x * fx, x1 = (x + 1) * fx, y0 = y * fy, y1 = (y + 1) * fy;
            double acc[4] = { 0, 0, 0, 0 }, wsum = 0, msum = 0;
            for (int sy = (int)y0; sy < (int)ceil(y1) && sy < s->h; sy++) {
                double wy = RT_MIN(y1, sy + 1.0) - RT_MAX(y0, (double)sy);
                for (int sx = (int)x0; sx < (int)ceil(x1) && sx < s->w; sx++) {
                    double wgt = wy * (RT_MIN(x1, sx + 1.0) - RT_MAX(x0, (double)sx));
                    if (wgt <= 0) continue;
                    uint32_t v = s->px[(size_t)sy * s->w + sx];
                    double a = (double)(v >> 24);
                    acc[0] += wgt * a;
                    acc[1] += wgt * a * ((v >> 16) & 255u);
                    acc[2] += wgt * a * ((v >> 8) & 255u);
                    acc[3] += wgt * a * (v & 255u);
                    wsum += wgt;
                    msum += wgt * s->mask[(size_t)sy * s->w + sx];
                }
            }
            uint32_t a = wsum > 0 ? (uint32_t)lround(acc[0] / wsum) : 0, r = 0, g = 0, b = 0;
            if (acc[0] > 0) {
                r = (uint32_t)lround(acc[1] / acc[0]); g = (uint32_t)lround(acc[2] / acc[0]); b = (uint32_t)lround(acc[3] / acc[0]);
            }
            ic->px[o] = (RT_MIN(a, 255u) << 24) | (RT_MIN(r, 255u) << 16) | (RT_MIN(g, 255u) << 8) | RT_MIN(b, 255u);
            ic->mask[o] = wsum > 0 && msum / wsum >= 0.5;
        }
    }
    return ic;
}

/* For comctl32's image lists: the icon at cx x cy as 0xAARRGGBB pixels (the caller frees them),
   and an icon made from such pixels. Pixels the AND mask keeps are transparent.
   shortcut: a monochrome icon's inverted pixels (AND 1, XOR 1) come out transparent; draw them
   with DrawIconEx instead if an app puts inverting icons in an image list. */
#define RT_GUI_HAVE_ICON_PIXELS 1
static bool rt_icon_pixels(uint64_t hicon, int cx, int cy, uint32_t **out) {
    *out = NULL;
    rt_icon_lock();
    RtIcon *ic = rt_icon_lookup(hicon);
    if (!ic) { rt_icon_unlock(); return false; }
    if (cx <= 0) cx = ic->w;
    if (cy <= 0) cy = ic->h;
    RtIcon *src = (ic->w == cx && ic->h == cy) ? ic : rt_icon_scaled(ic, cx, cy);
    if (!src) { rt_icon_unlock(); return false; }
    uint32_t *px = (uint32_t *)rt_gui_xalloc((size_t)cx * (size_t)cy * 4);
    for (size_t k = 0; k < (size_t)cx * (size_t)cy; k++) {
        if (src->alpha) px[k] = src->px[k];
        else px[k] = src->mask[k] ? 0 : (src->px[k] | 0xFF000000u);
    }
    if (src != ic) rt_icon_free(src);
    rt_icon_unlock();
    *out = px;
    return true;
}
static uint64_t rt_icon_from_pixels(const uint32_t *px, int cx, int cy) {
    RtIcon *ic = rt_icon_alloc(cx, cy);
    if (!ic) return 0;
    ic->alpha = true;
    for (size_t k = 0; k < (size_t)cx * (size_t)cy; k++) {
        ic->px[k] = px[k];
        ic->mask[k] = (px[k] >> 24) == 0;
    }
    return rt_icon_register(ic);
}

/* ---- icon directories ---- */
typedef struct { int w, h, bpp; uint32_t bytes; uint32_t id; int hx, hy; } RtIconEntry;

/* Entries of an RT_GROUP_ICON / RT_GROUP_CURSOR resource (`file` false; id is the RT_ICON or
   RT_CURSOR name) or of an .ico / .cur file (`file` true; id is the image's file offset).
   Returns the count, or -1 when the data is not a directory of the wanted kind. */
static int rt_icon_dir(const uint8_t *p, uint32_t n, bool file, bool cursor, RtIconEntry *e, int max) {
    if (n < 6 || rd16((uint64_t)(uintptr_t)p) != 0) return -1;
    uint16_t type = rd16((uint64_t)(uintptr_t)(p + 2)), count = rd16((uint64_t)(uintptr_t)(p + 4));
    if (type != (cursor ? 2 : 1)) return -1;
    int esz = file ? 16 : 14, k = 0;
    for (int i = 0; i < count && k < max; i++) {
        const uint8_t *q = p + 6 + (size_t)esz * i;
        if ((size_t)(q - p) + (size_t)esz > n) break;
        RtIconEntry *x = &e[k++];
        memset(x, 0, sizeof(*x));
        if (!file && cursor) {
            x->w = rd16((uint64_t)(uintptr_t)q); x->h = rd16((uint64_t)(uintptr_t)(q + 2)) / 2;
            x->bpp = rd16((uint64_t)(uintptr_t)(q + 6));
        } else {
            x->w = q[0] ? q[0] : 256; x->h = q[1] ? q[1] : 256;
            if (file && cursor) { x->hx = rd16((uint64_t)(uintptr_t)(q + 4)); x->hy = rd16((uint64_t)(uintptr_t)(q + 6)); }
            else x->bpp = rd16((uint64_t)(uintptr_t)(q + 6));
            if (!x->bpp) x->bpp = q[2] == 2 ? 1 : q[2] == 16 ? 4 : 8;
        }
        x->bytes = rd32((uint64_t)(uintptr_t)(q + 8));
        x->id = file ? rd32((uint64_t)(uintptr_t)(q + 12)) : rd16((uint64_t)(uintptr_t)(q + 12));
    }
    return k;
}

/* The entry that fits cx x cy best: an exact size first, then the smallest larger one (scaled
   down), then the largest smaller one; among equal sizes the most colors up to 32 bpp. */
static int rt_icon_pick(const RtIconEntry *e, int n, int cx, int cy) {
    int best = -1;
    long bk0 = 0, bk1 = 0, bk2 = 0;
    for (int i = 0; i < n; i++) {
        long k0 = (e[i].w == cx && e[i].h == cy) ? 0 : (e[i].w >= cx && e[i].h >= cy) ? 1 : 2;
        long k1 = k0 == 2 ? -(long)(e[i].w + e[i].h) : (long)(labs((long)e[i].w - cx) + labs((long)e[i].h - cy));
        long k2 = -(long)RT_MIN(e[i].bpp, 32);
        if (best < 0 || k0 < bk0 || (k0 == bk0 && (k1 < bk1 || (k1 == bk1 && k2 < bk2)))) { best = i; bk0 = k0; bk1 = k1; bk2 = k2; }
    }
    return best;
}

static int rt_icon_metric(bool cursor, bool y) { return rt_sys_metric(cursor ? (y ? 14 : 13) : (y ? 12 : 11)); }

/* Load from the RT_GROUP_ICON / RT_GROUP_CURSOR `name` (or `id`) of `hinst` the image that fits
   cx x cy best (0: the system size). With `fit`, the image is scaled to exactly that size. */
static RtIcon *rt_icon_load_group(uint64_t hinst, const uint16_t *name, uint16_t id, bool cursor, int cx, int cy, bool fit) {
    uint8_t *d; uint32_t sz;
    if (!rt_gui_find_res(hinst, cursor ? 12u : 14u, name, id, &d, &sz)) return NULL;
    RtIconEntry e[64];
    int n = rt_icon_dir(d, sz, false, cursor, e, 64);
    if (n <= 0) { g_last_error = 1812; return NULL; } /* ERROR_RESOURCE_DATA_NOT_FOUND */
    int want_w = cx ? cx : rt_icon_metric(cursor, false), want_h = cy ? cy : rt_icon_metric(cursor, true);
    int k = rt_icon_pick(e, n, want_w, want_h);
    uint8_t *img; uint32_t isz;
    if (!rt_resource_find(hinst, cursor ? 1u : 3u, e[k].id, 0, &img, &isz)) return NULL;
    RtIcon *ic = rt_icon_decode(img, isz, cursor);
    if (!ic) { g_last_error = 13; return NULL; } /* ERROR_INVALID_DATA */
    if (fit && (ic->w != want_w || ic->h != want_h)) {
        RtIcon *s = rt_icon_scaled(ic, want_w, want_h);
        rt_icon_free(ic);
        ic = s;
    }
    return ic;
}

/* Shared icons: the same resource at the same size returns the same handle. */
static uint64_t rt_icon_shared_find(uint64_t hinst, const uint16_t *name, uint16_t id, bool cursor, int cx, int cy) {
    uint64_t r = 0;
    rt_icon_lock();
    for (int i = 1; i < RT_MAX_ICONS && !r; i++) {
        RtIcon *ic = g_icons[i];
        if (!ic || !ic->shared || ic->cursor != cursor || ic->key_hinst != hinst || ic->key_cx != cx || ic->key_cy != cy) continue;
        if (name ? (ic->key_name && rt_wcsicmp16(ic->key_name, name) == 0) : (!ic->key_name && ic->key_id == id)) r = RT_ICON_BASE | (uint64_t)i;
    }
    rt_icon_unlock();
    return r;
}
static uint64_t rt_icon_load_shared(uint64_t hinst, const uint16_t *name, uint16_t id, bool cursor, int cx, int cy, bool fit) {
    uint64_t h = rt_icon_shared_find(hinst, name, id, cursor, cx, cy);
    if (h) return h;
    RtIcon *ic = rt_icon_load_group(hinst, name, id, cursor, cx, cy, fit);
    if (!ic) return 0;
    ic->shared = true;
    ic->key_hinst = hinst; ic->key_id = id; ic->key_name = name ? rt_gui_wdup(name, -1) : NULL; ic->key_cx = cx; ic->key_cy = cy;
    return rt_icon_register(ic);
}

/* LoadIcon / LoadCursor from a module: LoadImage with LR_DEFAULTSIZE | LR_SHARED. */
static uint64_t rt_load_icon_res(uint64_t hinst, const uint16_t *name, uint16_t id, bool cursor, int cx, int cy) {
    if (!hinst) { g_last_error = 1814; return 0; } /* only the system icons have no module */
    return rt_icon_load_shared(hinst, name, id, cursor, cx, cy, true);
}

/* ---- system icons and cursors ---- */
#ifdef __APPLE__
static void rt_cg_text(CGContextRef ctx, const char *s, double size, CGColorRef color, double cx, double cy) {
    CTFontRef f = CTFontCreateWithName(CFSTR("Helvetica-Bold"), size, NULL);
    CFStringRef str = CFStringCreateWithCString(NULL, s, kCFStringEncodingUTF8);
    CFStringRef keys[2] = { kCTFontAttributeName, kCTForegroundColorAttributeName };
    CFTypeRef vals[2] = { f, color };
    CFDictionaryRef attrs = CFDictionaryCreate(NULL, (const void **)keys, (const void **)vals, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFAttributedStringRef as = CFAttributedStringCreate(NULL, str, attrs);
    CTLineRef line = CTLineCreateWithAttributedString(as);
    CGRect b = CTLineGetImageBounds(line, ctx);
    CGContextSetTextPosition(ctx, cx - b.origin.x - b.size.width / 2, cy - b.origin.y - b.size.height / 2);
    CTLineDraw(line, ctx);
    CFRelease(line); CFRelease(as); CFRelease(attrs); CFRelease(str); CFRelease(f);
}
/* The standard icons (IDI_*), drawn at 32 x 32. */
static RtIcon *rt_icon_draw_system(uint16_t id) {
    const int s = 32;
    RtIcon *ic = rt_icon_alloc(s, s);
    if (!ic) return NULL;
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef ctx = CGBitmapContextCreate(ic->px, s, s, 8, s * 4, cs, (CGBitmapInfo)kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
    CGColorSpaceRelease(cs);
    if (!ctx) { rt_icon_free(ic); return NULL; }
    CGColorRef white = CGColorCreateGenericRGB(1, 1, 1, 1), black = CGColorCreateGenericRGB(0, 0, 0, 1);
    CGRect disc = CGRectMake(2, 2, s - 4, s - 4);
    switch (id) {
    case 32513: /* IDI_HAND / IDI_ERROR */
        CGContextSetRGBFillColor(ctx, 0.85, 0.12, 0.12, 1); CGContextFillEllipseInRect(ctx, disc);
        CGContextSetStrokeColorWithColor(ctx, white); CGContextSetLineWidth(ctx, 3.5); CGContextSetLineCap(ctx, kCGLineCapRound);
        CGContextMoveToPoint(ctx, 10, 10); CGContextAddLineToPoint(ctx, 22, 22);
        CGContextMoveToPoint(ctx, 22, 10); CGContextAddLineToPoint(ctx, 10, 22); CGContextStrokePath(ctx);
        break;
    case 32514: /* IDI_QUESTION */
        CGContextSetRGBFillColor(ctx, 0.12, 0.42, 0.85, 1); CGContextFillEllipseInRect(ctx, disc);
        rt_cg_text(ctx, "?", 20, white, s / 2.0, s / 2.0);
        break;
    case 32515: /* IDI_EXCLAMATION / IDI_WARNING */
        CGContextSetRGBFillColor(ctx, 0.98, 0.78, 0.1, 1);
        CGContextMoveToPoint(ctx, s / 2.0, s - 2); CGContextAddLineToPoint(ctx, s - 1, 3); CGContextAddLineToPoint(ctx, 1, 3);
        CGContextClosePath(ctx); CGContextFillPath(ctx);
        rt_cg_text(ctx, "!", 18, black, s / 2.0, 12);
        break;
    case 32516: /* IDI_ASTERISK / IDI_INFORMATION */
        CGContextSetRGBFillColor(ctx, 0.12, 0.42, 0.85, 1); CGContextFillEllipseInRect(ctx, disc);
        rt_cg_text(ctx, "i", 20, white, s / 2.0, s / 2.0);
        break;
    case 32517: /* IDI_WINLOGO */
        CGContextSetRGBFillColor(ctx, 0.95, 0.3, 0.13, 1); CGContextFillRect(ctx, CGRectMake(3, 17, 12, 12));
        CGContextSetRGBFillColor(ctx, 0.5, 0.73, 0.0, 1); CGContextFillRect(ctx, CGRectMake(17, 17, 12, 12));
        CGContextSetRGBFillColor(ctx, 0.0, 0.64, 0.94, 1); CGContextFillRect(ctx, CGRectMake(3, 3, 12, 12));
        CGContextSetRGBFillColor(ctx, 1.0, 0.73, 0.0, 1); CGContextFillRect(ctx, CGRectMake(17, 3, 12, 12));
        break;
    case 32518: /* IDI_SHIELD */
        CGContextSetRGBFillColor(ctx, 0.12, 0.42, 0.85, 1);
        CGContextMoveToPoint(ctx, 5, 28); CGContextAddLineToPoint(ctx, 27, 28); CGContextAddLineToPoint(ctx, 27, 15);
        CGContextAddQuadCurveToPoint(ctx, 26, 6, 16, 2); CGContextAddQuadCurveToPoint(ctx, 6, 6, 5, 15);
        CGContextClosePath(ctx); CGContextFillPath(ctx);
        break;
    default: /* IDI_APPLICATION: a window */
        CGContextSetRGBFillColor(ctx, 0.45, 0.45, 0.45, 1); CGContextFillRect(ctx, CGRectMake(2, 4, 28, 24));
        CGContextSetRGBFillColor(ctx, 1, 1, 1, 1); CGContextFillRect(ctx, CGRectMake(3, 5, 26, 18));
        CGContextSetRGBFillColor(ctx, 0.12, 0.42, 0.85, 1); CGContextFillRect(ctx, CGRectMake(3, 23, 26, 4));
        break;
    }
    CGColorRelease(white); CGColorRelease(black);
    CGContextRelease(ctx);
    rt_icon_unpremultiply(ic->px, (size_t)s * s);
    for (int i = 0; i < s * s; i++) ic->mask[i] = (ic->px[i] >> 24) == 0;
    ic->alpha = true;
    return ic;
}
static NSCursor *rt_ns_system_cursor(uint16_t id) {
    switch (id) {
    case 32513: return [NSCursor IBeamCursor];
    case 32515: return [NSCursor crosshairCursor];
    case 32516: return [NSCursor resizeUpCursor];
    case 32644: return [NSCursor resizeLeftRightCursor];
    case 32645: return [NSCursor resizeUpDownCursor];
    case 32646: return [NSCursor openHandCursor];
    case 32648: return [NSCursor operationNotAllowedCursor];
    case 32649: return [NSCursor pointingHandCursor];
    default: return [NSCursor arrowCursor];
    }
}
#endif

/* A plain arrow, the cursor image when AppKit's is not available. */
static RtIcon *rt_icon_plain_arrow(void) {
    RtIcon *ic = rt_icon_alloc(32, 32);
    if (!ic) return NULL;
    for (int i = 0; i < 32 * 32; i++) ic->mask[i] = 1;
    for (int y = 0; y < 17; y++) {
        for (int x = 0; x <= y && x < 12; x++) {
            bool edge = x == 0 || x == y || y == 16;
            ic->px[y * 32 + x] = edge ? 0xFF000000u : 0xFFFFFFFFu;
            ic->mask[y * 32 + x] = 0;
        }
    }
    ic->alpha = true; ic->cursor = true; ic->hx = 0; ic->hy = 0;
    return ic;
}

static RtIcon *rt_icon_make_system(bool cursor, uint16_t id) {
    RtIcon *ic = NULL;
#ifdef __APPLE__
    @autoreleasepool {
        if (cursor) {
            NSCursor *nc = rt_ns_system_cursor(id);
            NSImage *im = [nc image];
            NSSize sz = im ? [im size] : NSZeroSize;
            int w = (int)ceil(sz.width), h = (int)ceil(sz.height);
            if (w > 0 && h > 0 && w <= 64 && h <= 64) {
                RtIcon *raw = rt_icon_from_nsimage(im, w, h);
                if (raw) {
                    /* Windows cursors are 32 x 32: put AppKit's image in the top-left corner. */
                    ic = rt_icon_alloc(32, 32);
                    if (ic) {
                        for (int i = 0; i < 32 * 32; i++) ic->mask[i] = 1;
                        for (int y = 0; y < h && y < 32; y++)
                            for (int x = 0; x < w && x < 32; x++) { ic->px[y * 32 + x] = raw->px[y * w + x]; ic->mask[y * 32 + x] = raw->mask[y * w + x]; }
                        ic->alpha = true; ic->cursor = true;
                        NSPoint hs = [nc hotSpot];
                        ic->hx = RT_MIN(31, (int)hs.x); ic->hy = RT_MIN(31, (int)hs.y);
                    }
                    rt_icon_free(raw);
                }
            }
        } else {
            ic = rt_icon_draw_system(id);
        }
    }
#endif
    if (!ic && cursor) ic = rt_icon_plain_arrow();
    if (!ic) {
        ic = rt_icon_alloc(32, 32);
        if (ic) { for (int i = 0; i < 32 * 32; i++) ic->px[i] = 0xFF1E6BD9u; ic->alpha = true; }
    }
    if (ic) ic->shared = true;
    return ic;
}

/* ---- drawing ---- */
#define RT_DI_MASK 1u
#define RT_DI_IMAGE 2u
#define RT_DI_DEFAULTSIZE 8u

/* DrawIconEx: the icon at (x, y) in logical units, cx x cy (0: the icon's size, or the system
   size with DI_DEFAULTSIZE). Alpha icons are blended; the others go through the AND mask, then
   the XOR (color) plane, as BitBlt with SRCAND and SRCINVERT would. */
static bool rt_icon_draw(uint64_t hdc, int32_t x, int32_t y, uint64_t hicon, int32_t cx, int32_t cy, uint64_t hbr, uint32_t flags) {
    if (!(flags & (RT_DI_MASK | RT_DI_IMAGE))) flags |= RT_DI_MASK | RT_DI_IMAGE;
    rt_icon_lock();
    RtIcon *ic = rt_icon_lookup(hicon);
    if (!ic) { rt_icon_unlock(); g_last_error = 1402; return false; } /* ERROR_INVALID_CURSOR_HANDLE */
    if (cx == 0) cx = (flags & RT_DI_DEFAULTSIZE) ? rt_icon_metric(ic->cursor, false) : ic->w;
    if (cy == 0) cy = (flags & RT_DI_DEFAULTSIZE) ? rt_icon_metric(ic->cursor, true) : ic->h;
    if (hbr && !rt_gdi_fill_rect(hdc, rt_rect(x, y, x + cx, y + cy), hbr)) { rt_icon_unlock(); return false; }
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(hdc);
    if (!dc || !dc->surf) { rt_gdi_unlock(); rt_icon_unlock(); g_last_error = 6; return false; }
    RtBitmap *bd = rt_dc_dib_begin(dc);
    RtRect dev = rt_rect(rt_dc_lx(dc, x), rt_dc_ly(dc, y), rt_dc_lx(dc, x + cx), rt_dc_ly(dc, y + cy));
    bool mx = dev.r < dev.l, my = dev.b < dev.t;
    if (mx) { int32_t t = dev.l; dev.l = dev.r; dev.r = t; }
    if (my) { int32_t t = dev.t; dev.t = dev.b; dev.b = t; }
    RtRect pxr = rt_dc_dev_to_px(dc, dev);
    int pw = pxr.r - pxr.l, ph = pxr.b - pxr.t;
    bool drawn = true;
    if (pw > 0 && ph > 0) {
        /* rt_icon_scaled refuses sizes past what rt_icon_alloc holds: report that, not success */
        RtIcon *img = (pw == ic->w && ph == ic->h) ? ic : (pw <= 4096 && ph <= 4096 ? rt_icon_scaled(ic, pw, ph) : NULL);
        if (!img) { drawn = false; g_last_error = 87; }
        if (img) {
            const RtRgn *eff = rt_dc_eff(dc);
            bool mono = rt_dc_is_mono(dc);
            RtSurf *s = dc->surf;
            if (s->hwnd) pthread_mutex_lock(&s->mu);
            for (int i = 0; i < eff->n; i++) {
                RtRect r = rt_rect_isect(pxr, eff->r[i]);
                for (int yy = r.t; yy < r.b; yy++) {
                    uint32_t *row = rt_surf_row(s, yy);
                    int iy = my ? (pxr.b - 1 - yy) : (yy - pxr.t);
                    for (int xx = r.l; xx < r.r; xx++) {
                        int ix = mx ? (pxr.r - 1 - xx) : (xx - pxr.l);
                        size_t k = (size_t)iy * img->w + ix;
                        uint32_t sp = img->px[k], d = row[xx], out;
                        uint32_t da = d & 0xFF000000u;
                        if (img->alpha && (flags & RT_DI_IMAGE)) {
                            uint32_t a = sp >> 24;
                            if (a == 0) continue;
                            out = 0;
                            for (int sh = 0; sh < 24; sh += 8)
                                out |= ((((sp >> sh) & 255u) * a + ((d >> sh) & 255u) * (255u - a) + 127u) / 255u) << sh;
                            uint32_t oa = a + (((d >> 24) & 255u) * (255u - a) + 127u) / 255u;
                            da = RT_MIN(oa, 255u) << 24;
                        } else {
                            out = d & 0xFFFFFFu;
                            /* the mask ANDs with both planes and is copied (SRCCOPY) on its own */
                            if (flags & RT_DI_MASK) out = img->mask[k] ? ((flags & RT_DI_IMAGE) ? out : 0xFFFFFFu) : 0;
                            if (flags & RT_DI_IMAGE) out = (flags & RT_DI_MASK) ? (out ^ (sp & 0xFFFFFFu)) : (sp & 0xFFFFFFu);
                        }
                        if (mono) out = ((((out >> 16) & 255) + ((out >> 8) & 255) + (out & 255)) >= 384) ? 0xFFFFFFu : 0;
                        row[xx] = out | da;
                    }
                }
                if (!rt_rect_empty(r)) rt_dc_damage(dc, r);
            }
            if (s->hwnd) pthread_mutex_unlock(&s->mu);
            if (img != ic) rt_icon_free(img);
        }
    }
    rt_dc_dib_end(bd);
    rt_gdi_unlock();
    rt_icon_unlock();
    return drawn;
}

/* ---- icons and bitmaps ---- */
/* Pixel (x, y) in logical pixels of a bitmap, its alpha byte included. Caller holds the GDI lock. */
static inline uint32_t rt_bmp_px(const RtBitmap *b, int x, int y) {
    int sc = b->surf->scale;
    return rt_surf_row(b->surf, y * sc)[x * sc];
}
static inline void rt_bmp_set_px(RtBitmap *b, int x, int y, uint32_t v) {
    int sc = b->surf->scale;
    for (int m = 0; m < sc; m++) {
        uint32_t *row = rt_surf_row(b->surf, y * sc + m);
        for (int q = 0; q < sc; q++) row[x * sc + q] = v;
    }
}

/* CreateIconIndirect: an icon from ICONINFO's mask and color bitmaps (copied). A 32 bpp color
   bitmap with any alpha makes an alpha icon. Without a color bitmap the mask holds the AND mask
   over the XOR mask. */
static uint64_t rt_icon_from_iconinfo(const uint8_t *ii) {
    if (!ii) { g_last_error = 87; return 0; }
    int32_t f_icon; uint32_t hx, hy; uint64_t hmask, hcolor;
    memcpy(&f_icon, ii, 4); memcpy(&hx, ii + 4, 4); memcpy(&hy, ii + 8, 4); memcpy(&hmask, ii + 16, 8); memcpy(&hcolor, ii + 24, 8);
    rt_gdi_lock();
    RtBitmap *bm = rt_bmp_get(hmask), *bc = hcolor ? rt_bmp_get(hcolor) : NULL;
    if (!bm || (hcolor && !bc)) { rt_gdi_unlock(); g_last_error = 87; return 0; }
    int w = bc ? bc->w : bm->w, h = bc ? bc->h : bm->h / 2;
    RtIcon *ic = rt_icon_alloc(w, h);
    if (!ic) { rt_gdi_unlock(); g_last_error = 87; return 0; }
    if (bm->dib) rt_dib_section_pull(bm);
    if (bc && bc->dib) rt_dib_section_pull(bc);
    bool any_alpha = false;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            size_t o = (size_t)y * w + x;
            uint32_t m = (x < bm->w && y < bm->h) ? rt_bmp_px(bm, x, y) : 0;
            ic->mask[o] = ((((m >> 16) & 255) + ((m >> 8) & 255) + (m & 255)) >= 384);
            if (bc) {
                uint32_t v = rt_bmp_px(bc, x, y);
                if (bc->bpp != 32) v &= 0xFFFFFFu;
                if (v >> 24) any_alpha = true;
                ic->px[o] = v;
            } else {
                uint32_t v = (y + h < bm->h) ? rt_bmp_px(bm, x, y + h) : 0;
                ic->px[o] = ((((v >> 16) & 255) + ((v >> 8) & 255) + (v & 255)) >= 384) ? 0xFFFFFFu : 0;
            }
        }
    }
    rt_gdi_unlock();
    ic->color = bc != NULL;
    ic->alpha = any_alpha;
    if (!any_alpha) for (int i = 0; i < w * h; i++) ic->px[i] &= 0xFFFFFFu;
    ic->cursor = !f_icon;
    if (!f_icon) { ic->hx = (int)hx; ic->hy = (int)hy; }
    return rt_icon_register(ic);
}

/* GetIconInfo: new mask and color bitmaps the caller deletes. */
static bool rt_icon_get_info(uint64_t hicon, uint8_t *ii) {
    if (!ii) { g_last_error = 998; return false; } /* ERROR_NOACCESS */
    rt_icon_lock();
    RtIcon *ic = rt_icon_lookup(hicon);
    if (!ic) { rt_icon_unlock(); g_last_error = 1402; return false; }
    rt_gdi_lock();
    int mh = ic->color ? ic->h : ic->h * 2;
    uint64_t hm = rt_bmp_new_ddb(ic->w, mh, 1);
    uint64_t hc = ic->color ? rt_bmp_new_ddb(ic->w, ic->h, 32) : 0;
    RtBitmap *bm = rt_bmp_get(hm), *bc = hc ? rt_bmp_get(hc) : NULL;
    if (!bm || (ic->color && !bc)) {
        rt_gdi_unlock(); rt_icon_unlock();
        if (hm) rt_gdi_delete(hm);
        if (hc) rt_gdi_delete(hc);
        return false;
    }
    for (int y = 0; y < ic->h; y++) {
        for (int x = 0; x < ic->w; x++) {
            size_t o = (size_t)y * ic->w + x;
            rt_bmp_set_px(bm, x, y, ic->mask[o] ? 0xFFFFFFu : 0);
            if (bc) rt_bmp_set_px(bc, x, y, ic->px[o]);
            else rt_bmp_set_px(bm, x, y + ic->h, ic->px[o] & 0xFFFFFFu);
        }
    }
    rt_gdi_unlock();
    int32_t f_icon = !ic->cursor;
    uint32_t hx = (uint32_t)ic->hx, hy = (uint32_t)ic->hy;
    rt_icon_unlock();
    memset(ii, 0, 32);
    memcpy(ii, &f_icon, 4); memcpy(ii + 4, &hx, 4); memcpy(ii + 8, &hy, 4); memcpy(ii + 16, &hm, 8); memcpy(ii + 24, &hc, 8);
    return true;
}

/* A new, unshared copy of an icon, optionally resized. */
static uint64_t rt_icon_copy(uint64_t hicon, int cx, int cy) {
    rt_icon_lock();
    RtIcon *ic = rt_icon_lookup(hicon);
    RtIcon *n = NULL;
    if (ic) n = ((cx && cx != ic->w) || (cy && cy != ic->h)) ? rt_icon_scaled(ic, cx ? cx : ic->w, cy ? cy : ic->h) : rt_icon_clone(ic);
    rt_icon_unlock();
    if (!ic) { g_last_error = 1402; return 0; }
    return rt_icon_register(n);
}

static bool rt_icon_destroy(uint64_t h) {
    uint64_t kind = h & ~0xFFFFULL;
    if (kind == 0x05000000ULL || kind == 0x06000000ULL) return true;
    if (kind != RT_ICON_BASE) { g_last_error = 1402; return false; }
    uint32_t i = (uint32_t)(h & 0xFFFFu);
    rt_icon_lock();
    RtIcon *ic = i < RT_MAX_ICONS ? g_icons[i] : NULL;
    if (!ic) { rt_icon_unlock(); g_last_error = 1402; return false; }
    if (!ic->shared) g_icons[i] = NULL;
    rt_icon_unlock();
    if (!ic->shared) rt_icon_free(ic);
    return true;
}

/* CopyImage for IMAGE_ICON and IMAGE_CURSOR (api.c). LR_COPYDELETEORG deletes the original. */
static uint64_t rt_icon_copy_image(uint64_t h, int cx, int cy, uint32_t flags) {
    uint64_t r = rt_icon_copy(h, cx, cy);
    if (r && (flags & 0x8u)) rt_icon_destroy(h);
    return r;
}

/* CreateIconFromResourceEx: one RT_ICON / RT_CURSOR image. */
static uint64_t rt_icon_from_resource(const uint8_t *bits, uint32_t size, bool icon, uint32_t ver, int cx, int cy, uint32_t flags) {
    if (!bits || (ver != 0x30000u && ver != 0x20000u)) { g_last_error = 87; return 0; }
    RtIcon *ic = rt_icon_decode(bits, size, !icon);
    if (!ic) { g_last_error = 13; return 0; }
    if (!cx && (flags & 0x40u)) cx = rt_icon_metric(!icon, false);  /* LR_DEFAULTSIZE */
    if (!cy && (flags & 0x40u)) cy = rt_icon_metric(!icon, true);
    if ((cx && cx != ic->w) || (cy && cy != ic->h)) {
        RtIcon *s = rt_icon_scaled(ic, cx ? cx : ic->w, cy ? cy : ic->h);
        rt_icon_free(ic);
        ic = s;
    }
    return rt_icon_register(ic);
}

/* ---- bitmaps from DIBs ---- */
#define RT_LR_MONOCHROME 0x0001u
#define RT_LR_LOADFROMFILE 0x0010u
#define RT_LR_LOADTRANSPARENT 0x0020u
#define RT_LR_DEFAULTSIZE 0x0040u
#define RT_LR_LOADMAP3DCOLORS 0x1000u
#define RT_LR_CREATEDIBSECTION 0x2000u
#define RT_LR_SHARED 0x8000u

/* A bitmap from DIB header `bi` (with its color table) and `bits`: a DIB section
   in the DIB's own format with LR_CREATEDIBSECTION, else a device-dependent bitmap (monochrome
   for 1 bpp DIBs and LR_MONOCHROME). LR_LOADTRANSPARENT and LR_LOADMAP3DCOLORS change the color
   table, so they apply to DIBs of 8 bpp or less, as on Windows. */
static uint64_t rt_bitmap_from_dib(const uint8_t *bi, const uint8_t *bits, size_t bits_size, uint32_t flags) {
    RtDibInfo di;
    if (!rt_dib_parse(bi, 0, &di)) { g_last_error = 13; return 0; }
    size_t need = (size_t)di.stride * (size_t)di.h;
    if (bits_size < need) { g_last_error = 13; return 0; }
    /* Rebuild as BITMAPINFOHEADER + masks + RGBQUAD table, which every path below accepts. */
    uint8_t *h = (uint8_t *)rt_gui_xalloc(40 + 12 + 1024);
    int32_t w = di.w, ht = di.top_down ? -di.h : di.h;
    uint16_t one = 1, bpp = (uint16_t)di.bpp;
    uint32_t hs = 40, comp = (uint32_t)di.comp, used = (uint32_t)di.npal;
    memcpy(h, &hs, 4); memcpy(h + 4, &w, 4); memcpy(h + 8, &ht, 4); memcpy(h + 12, &one, 2); memcpy(h + 14, &bpp, 2);
    memcpy(h + 16, &comp, 4); memcpy(h + 32, &used, 4);
    uint8_t *pal = h + 40;
    if (comp == 3) { memcpy(pal, di.masks, 12); pal += 12; }
    for (int i = 0; i < di.npal; i++) memcpy(pal + 4 * i, &di.pal[i], 4);
    if (di.bpp <= 8 && di.npal > 0) {
        if (flags & RT_LR_LOADMAP3DCOLORS) {
            for (int i = 0; i < di.npal; i++) {
                uint32_t v = di.pal[i] & 0xFFFFFFu, nv = v;
                if (v == 0x808080u) nv = rt_cr_to_px(rt_sys_color(16));      /* COLOR_3DSHADOW */
                else if (v == 0xC0C0C0u) nv = rt_cr_to_px(rt_sys_color(15)); /* COLOR_3DFACE */
                else if (v == 0xDFDFDFu) nv = rt_cr_to_px(rt_sys_color(22)); /* COLOR_3DLIGHT */
                memcpy(pal + 4 * i, &nv, 4);
            }
        }
        if (flags & RT_LR_LOADTRANSPARENT) {
            /* the first pixel in memory, as Windows reads it */
            int ix = di.bpp == 8 ? bits[0] : di.bpp == 4 ? (bits[0] >> 4) : (bits[0] >> 7);
            uint32_t nv = rt_cr_to_px(rt_sys_color((flags & RT_LR_LOADMAP3DCOLORS) ? 15 : 5)); /* COLOR_3DFACE : COLOR_WINDOW */
            if (ix < di.npal) memcpy(pal + 4 * ix, &nv, 4);
        }
    }
    uint64_t hb;
    if (flags & RT_LR_CREATEDIBSECTION) {
        uint64_t pbits = 0;
        hb = rt_gdi_create_dib_section(0, h, 0, &pbits, 0, 0);
        if (hb && pbits) {
            memcpy((void *)(uintptr_t)pbits, bits, need);
            rt_gdi_lock();
            RtBitmap *b = rt_bmp_get(hb);
            if (b) rt_dib_section_pull(b);
            rt_gdi_unlock();
        }
    } else {
        rt_gdi_lock();
        hb = rt_bmp_new_ddb(di.w, di.h, (di.bpp == 1 || (flags & RT_LR_MONOCHROME)) ? 1 : 32);
        rt_gdi_unlock();
        if (hb) rt_gdi_set_dibits(hb, 0, (uint32_t)di.h, bits, h, 0);
    }
    free(h);
    return hb;
}
/* A bitmap from a packed DIB (an RT_BITMAP resource). */
static uint64_t rt_bitmap_from_packed(const uint8_t *dib, uint32_t n, uint32_t flags) {
    uint32_t ht = rt_dib_header_size(dib, n);
    if (!ht) { g_last_error = 13; return 0; }
    return rt_bitmap_from_dib(dib, dib + ht, n - ht, flags);
}

/* Read a whole file named by a Windows path. Caller frees. */
static uint8_t *rt_res_read_file(const uint16_t *wpath, uint32_t *size) {
    char *p8 = rt_gui_w2a(wpath, -1), host[2048];
    bool ok = rt_map_win_path(p8, host, sizeof(host));
    free(p8);
    if (!ok) return NULL;
    FILE *f = fopen(host, "rb");
    if (!f) { g_last_error = errno == ENOENT ? 2 : 5; return NULL; }
    uint8_t *buf = NULL;
    long len = -1;
    if (fseek(f, 0, SEEK_END) == 0) len = ftell(f);
    if (len >= 0 && len < 0x10000000L && fseek(f, 0, SEEK_SET) == 0) {
        buf = (uint8_t *)rt_gui_xalloc((size_t)len + 1);
        if (fread(buf, 1, (size_t)len, f) != (size_t)len) { free(buf); buf = NULL; }
    }
    fclose(f);
    if (!buf) { g_last_error = 30; return NULL; } /* ERROR_READ_FAULT */
    *size = (uint32_t)len;
    return buf;
}

/* The image of an .ico or .cur file's contents `d` that fits cx x cy best (0: the system size),
   scaled to exactly that size with `fit`; NULL with ERROR_INVALID_DATA when there is none. */
static RtIcon *rt_icon_file_image(const uint8_t *d, uint32_t n, bool cursor, int cx, int cy, bool fit) {
    RtIconEntry e[64];
    int k = rt_icon_dir(d, n, true, cursor, e, 64);
    if (k <= 0) { g_last_error = 13; return NULL; }
    int want_w = cx ? cx : rt_icon_metric(cursor, false), want_h = cy ? cy : rt_icon_metric(cursor, true);
    int i = rt_icon_pick(e, k, want_w, want_h);
    RtIcon *ic = (e[i].id < n && e[i].bytes <= n - e[i].id) ? rt_icon_decode(d + e[i].id, e[i].bytes, false) : NULL;
    if (!ic) { g_last_error = 13; return NULL; }
    ic->cursor = cursor;
    if (cursor) { ic->hx = e[i].hx; ic->hy = e[i].hy; }
    if (fit && (ic->w != want_w || ic->h != want_h)) { RtIcon *s = rt_icon_scaled(ic, want_w, want_h); rt_icon_free(ic); ic = s; }
    return ic;
}

/* LoadImage from a .bmp, .ico or .cur file. */
static uint64_t rt_load_image_file(const uint16_t *wpath, uint32_t type, int cx, int cy, uint32_t flags) {
    uint32_t n = 0;
    uint8_t *d = rt_res_read_file(wpath, &n);
    if (!d) return 0;
    uint64_t r = 0;
    if (type == 0) {
        uint32_t off = n >= 14 ? rd32((uint64_t)(uintptr_t)(d + 10)) : 0;
        uint32_t ht = n > 14 ? rt_dib_header_size(d + 14, n - 14) : 0;
        if (n < 14 || d[0] != 'B' || d[1] != 'M' || !ht) g_last_error = 13;
        else {
            if (off < 14 + ht || off >= n) off = 14 + ht;
            r = rt_bitmap_from_dib(d + 14, d + off, n - off, flags);
        }
    } else {
        RtIcon *ic = rt_icon_file_image(d, n, type == 2, cx, cy, cx || cy || (flags & RT_LR_DEFAULTSIZE));
        if (ic) r = rt_icon_register(ic);
    }
    free(d);
    return r;
}

/* LoadImageA/W. */
static uint64_t rt_load_image(uint64_t hinst, uint64_t name, bool wide, uint32_t type, int cx, int cy, uint32_t flags) {
    if (type > 2) { g_last_error = 87; return 0; } /* IMAGE_ENHMETAFILE is not loadable */
    if (!name) { g_last_error = 87; return 0; }
    if (cx < 0 || cy < 0) { g_last_error = 87; return 0; }
    uint16_t *w = rt_arg_wstr(name, wide);
    uint64_t r = 0;
    if (flags & RT_LR_LOADFROMFILE) {
        if (!w) g_last_error = 87;
        else r = rt_load_image_file(w, type, cx, cy, flags);
        free(w);
        return r;
    }
    uint16_t id = w ? 0 : (uint16_t)name;
    if (!hinst) {
        /* OEM images: OCR_* cursors and OIC_* icons are the system ones. */
        if (!w && type == 2 && id >= RT_SYS_ICON_FIRST && id < RT_SYS_ICON_FIRST + RT_SYS_ICON_COUNT) r = 0x05000000ULL | id;
        else if (!w && type == 1 && id >= RT_SYS_ICON_FIRST && id <= 32518) r = 0x06000000ULL | id;
        /* shortcut: the OBM_* system bitmaps are not drawn; LoadImage fails for them as for an unknown name */
        else g_last_error = 1814;
        if (r && !(flags & RT_LR_SHARED) && (cx || cy)) r = rt_icon_copy(r, cx, cy);
        free(w);
        return r;
    }
    if (type == 0) {
        uint8_t *d; uint32_t sz;
        if (rt_gui_find_res(hinst, 2, w, id, &d, &sz)) r = rt_bitmap_from_packed(d, sz, flags);
    } else {
        bool cursor = type == 2;
        bool fit = cx || cy || (flags & RT_LR_DEFAULTSIZE);
        if (flags & RT_LR_SHARED) r = rt_icon_load_shared(hinst, w, id, cursor, cx, cy, fit);
        else {
            RtIcon *ic = rt_icon_load_group(hinst, w, id, cursor, cx, cy, fit);
            if (ic) r = rt_icon_register(ic);
        }
    }
    free(w);
    return r;
}

/* ---- strings ---- */
/* String `uid` of the RT_STRING tables (16 per block): its UTF-16 text and length, without NUL. */
static bool rt_res_string(uint64_t hinst, uint32_t uid, const uint16_t **text, int *len) {
    uint8_t *d; uint32_t sz;
    if (!rt_resource_find(hinst, 6, (uid >> 4) + 1, 0, &d, &sz)) return false;
    const uint8_t *p = d, *end = d + sz;
    for (uint32_t i = 0; i < (uid & 15u); i++) {
        if (p + 2 > end) { g_last_error = 1814; return false; }
        p += 2 + 2u * rd16((uint64_t)(uintptr_t)p);
    }
    if (p + 2 > end) { g_last_error = 1814; return false; }
    int n = rd16((uint64_t)(uintptr_t)p);
    if (p + 2 + 2 * n > end) { g_last_error = 1814; return false; }
    if (n == 0) { g_last_error = 1814; return false; } /* an empty slot is no string */
    *text = (const uint16_t *)(p + 2);
    *len = n;
    return true;
}
static int rt_load_string(uint64_t hinst, uint32_t uid, void *buf, int cap, bool wide) {
    const uint16_t *t = NULL; int n = 0;
    if (!buf) { g_last_error = 998; return 0; }
    bool found = rt_res_string(hinst, uid, &t, &n);
    if (wide) {
        if (cap == 0) {
            /* a read-only pointer into the resource, not NUL-terminated */
            uint64_t p = found ? (uint64_t)(uintptr_t)t : 0;
            memcpy(buf, &p, 8);
            return found ? n : 0;
        }
        if (cap < 0) return 0;
        if (!found) { *(uint16_t *)buf = 0; return 0; }
        int k = RT_MIN(n, cap - 1);
        memcpy(buf, t, (size_t)k * 2);
        ((uint16_t *)buf)[k] = 0;
        return k;
    }
    if (cap <= 0) return 0;
    if (!found) { *(char *)buf = 0; return 0; }
    uint16_t *tmp = rt_gui_wdup(t, n);
    int k = rt_gui_copy_a((char *)buf, cap, tmp);
    free(tmp);
    return k;
}

/* ---- macOS: cursors and the Dock icon ---- */
#ifdef __APPLE__
/* An NSImage of an icon. Mask icons become opaque where the mask is 0, transparent where it is 1
   over a black XOR pixel, and black where Windows would invert the screen. */
static NSImage *rt_icon_nsimage(const RtIcon *ic) {
    size_t n = (size_t)ic->w * (size_t)ic->h;
    NSMutableData *buf = [NSMutableData dataWithLength:n * 4];
    uint32_t *px = (uint32_t *)[buf mutableBytes];
    for (size_t i = 0; i < n; i++) {
        uint32_t v = ic->px[i];
        if (ic->alpha) px[i] = v;
        else if (!ic->mask[i]) px[i] = 0xFF000000u | v;
        else px[i] = (v & 0xFFFFFFu) ? 0xFF000000u : 0;
    }
    CGDataProviderRef dp = CGDataProviderCreateWithCFData((__bridge CFDataRef)buf);
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGImageRef img = CGImageCreate((size_t)ic->w, (size_t)ic->h, 8, 32, (size_t)ic->w * 4, cs,
                                   (CGBitmapInfo)kCGImageAlphaFirst | kCGBitmapByteOrder32Little, dp, NULL, false, kCGRenderingIntentDefault);
    CGColorSpaceRelease(cs);
    CGDataProviderRelease(dp);
    if (!img) return nil;
    NSImage *im = [[NSImage alloc] initWithCGImage:img size:NSMakeSize(ic->w, ic->h)];
    CGImageRelease(img);
    return im;
}

/* The NSCursor for a cursor handle from a resource, file or bitmaps (cocoa.c sets it). */
static NSCursor *rt_res_ns_cursor(uint64_t h) {
    NSCursor *c = nil;
    rt_icon_lock();
    RtIcon *ic = (h & ~0xFFFFULL) == RT_ICON_BASE ? rt_icon_lookup(h) : NULL;
    if (ic) {
        if (!ic->ns_cursor) {
            NSImage *im = rt_icon_nsimage(ic);
            if (im) {
                NSCursor *nc = [[NSCursor alloc] initWithImage:im hotSpot:NSMakePoint(RT_MIN(ic->hx, ic->w - 1), RT_MIN(ic->hy, ic->h - 1))];
                ic->ns_cursor = (__bridge_retained void *)nc;
            }
        }
        if (ic->ns_cursor) c = (__bridge NSCursor *)ic->ns_cursor;
    }
    rt_icon_unlock();
    return c;
}

/* The program's first RT_GROUP_ICON, as Explorer shows it, becomes the Dock icon. */
static void rt_res_set_app_icon(void) {
    uint32_t rva = 0;
    const uint8_t *root = rt_resource_root(g_image_base, &rva);
    if (!root) return;
    const uint8_t *e = rt_resource_entry(root, root, 14, false, "");
    if (!e) return;
    uint32_t off = 0; memcpy(&off, e + 4, 4);
    if (!(off & 0x80000000u)) return;
    const uint8_t *dir = root + (off & 0x7FFFFFFFu);
    uint16_t named = 0, ids = 0; memcpy(&named, dir + 12, 2); memcpy(&ids, dir + 14, 2);
    if (named + ids == 0) return;
    uint32_t nm = 0; memcpy(&nm, dir + 16, 4);
    uint16_t *name = NULL, id = 0;
    if (nm & 0x80000000u) {
        const uint8_t *s = root + (nm & 0x7FFFFFFFu);
        uint16_t len = 0; memcpy(&len, s, 2);
        name = rt_gui_wdup((const uint16_t *)(s + 2), len);
    } else {
        id = (uint16_t)nm;
    }
    /* the largest image the group has */
    RtIcon *ic = rt_icon_load_group(g_image_base, name, id, false, 1024, 1024, false);
    free(name);
    if (!ic) return;
    NSImage *im = rt_icon_nsimage(ic);
    rt_icon_free(ic);
    if (im) [NSApp setApplicationIconImage:im];
}
#endif

/* ---- the lowerings ---- */
RT_GUI_API(rt_api_destroy_icon) { GRET(rt_icon_destroy(GA(0))); }
RT_GUI_API(rt_api_destroy_cursor) { GRET(rt_icon_destroy(GA(0))); }
RT_GUI_API(rt_api_copy_icon) { GRET(rt_icon_copy(GA(0), 0, 0)); }
/* DrawIcon(hdc, x, y, hicon): the icon at the system size; a cursor's hot spot is ignored. */
RT_GUI_API(rt_api_draw_icon) { GRET(rt_icon_draw(GA(0), GI(1), GI(2), GA(3), 0, 0, 0, RT_DI_MASK | RT_DI_IMAGE | RT_DI_DEFAULTSIZE)); }
/* DrawIconEx(hdc, x, y, hicon, cx, cy, istep, hbrFlickerFree, flags) */
RT_GUI_API(rt_api_draw_icon_ex) {
    /* shortcut: animated cursors are not loaded, so istepIfAniCur has no frames to pick */
    GRET(rt_icon_draw(GA(0), GI(1), GI(2), GA(3), GI(4), GI(5), GA(7), GU(8)));
}
RT_GUI_API(rt_api_create_icon_indirect) { GRET(rt_icon_from_iconinfo(GP(0))); }
RT_GUI_API(rt_api_get_icon_info) { GRET(rt_icon_get_info(GA(0), GP(1))); }
/* An icon from device-dependent AND and XOR planes (rows padded to 16 bits, top-down). */
static uint64_t rt_icon_from_planes(int w, int h, int planes, int bpp, const uint8_t *andb, const uint8_t *xorb, bool cursor, int hx, int hy) {
    if (w <= 0 || h <= 0 || !andb || !xorb || planes != 1 || !(bpp == 1 || bpp == 32)) { g_last_error = 87; return 0; }
    RtIcon *ic = rt_icon_alloc(w, h);
    if (!ic) { g_last_error = 87; return 0; }
    int as = ((w + 15) / 16) * 2, xs = ((w * bpp + 15) / 16) * 2;
    bool any_alpha = false;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            size_t o = (size_t)y * w + x;
            ic->mask[o] = (andb[(size_t)y * as + (x >> 3)] >> (7 - (x & 7))) & 1;
            if (bpp == 1) ic->px[o] = ((xorb[(size_t)y * xs + (x >> 3)] >> (7 - (x & 7))) & 1) ? 0xFFFFFFu : 0;
            else { uint32_t v; memcpy(&v, xorb + (size_t)y * xs + 4 * x, 4); ic->px[o] = v; if (v >> 24) any_alpha = true; }
        }
    }
    ic->color = bpp != 1;
    ic->alpha = any_alpha;
    if (!any_alpha) for (int i = 0; i < w * h; i++) ic->px[i] &= 0xFFFFFFu;
    if (cursor) { ic->cursor = true; ic->hx = hx; ic->hy = hy; }
    return rt_icon_register(ic);
}
/* CreateIcon(hinst, w, h, planes, bpp, and_bits, xor_bits) */
RT_GUI_API(rt_api_create_icon) { GRET(rt_icon_from_planes(GI(1), GI(2), (int)(uint8_t)GU(3), (int)(uint8_t)GU(4), GP(5), GP(6), false, 0, 0)); }
/* CreateCursor(hinst, xHot, yHot, w, h, and_bits, xor_bits): a monochrome cursor. */
RT_GUI_API(rt_api_create_cursor) { GRET(rt_icon_from_planes(GI(3), GI(4), 1, 1, GP(5), GP(6), true, GI(1), GI(2))); }
/* CreateIconFromResource(bits, size, fIcon, ver) and CreateIconFromResourceEx(..., cx, cy, flags) */
RT_GUI_API(rt_api_create_icon_from_resource) { GRET(rt_icon_from_resource(GP(0), GU(1), GI(2) != 0, GU(3), 0, 0, RT_LR_DEFAULTSIZE)); }
RT_GUI_API(rt_api_create_icon_from_resource_ex) { GRET(rt_icon_from_resource(GP(0), GU(1), GI(2) != 0, GU(3), GI(4), GI(5), GU(6))); }
/* LookupIconIdFromDirectoryEx(dir, fIcon, cx, cy, flags): the RT_ICON / RT_CURSOR id that fits. */
static int rt_lookup_icon_id(const uint8_t *dir, bool icon, int cx, int cy) {
    if (!dir) { g_last_error = 87; return 0; }
    RtIconEntry e[64];
    int n = rt_icon_dir(dir, 6 + 14 * 64, false, !icon, e, 64);
    if (n <= 0) { g_last_error = 13; return 0; }
    if (!cx) cx = rt_icon_metric(!icon, false);
    if (!cy) cy = rt_icon_metric(!icon, true);
    return (int)e[rt_icon_pick(e, n, cx, cy)].id;
}
RT_GUI_API(rt_api_lookup_icon_id_from_directory) { GRETI(rt_lookup_icon_id(GP(0), GI(1) != 0, 0, 0)); }
RT_GUI_API(rt_api_lookup_icon_id_from_directory_ex) { GRETI(rt_lookup_icon_id(GP(0), GI(1) != 0, GI(2), GI(3))); }
RT_GUI_API(rt_api_load_image_a) { GRET(rt_load_image(GA(0), GA(1), false, GU(2), GI(3), GI(4), GU(5))); }
RT_GUI_API(rt_api_load_image_w) { GRET(rt_load_image(GA(0), GA(1), true, GU(2), GI(3), GI(4), GU(5))); }
/* LoadBitmap: a device-dependent bitmap from an RT_BITMAP resource. */
RT_GUI_API(rt_api_load_bitmap_a) { GRET(rt_load_image(GA(0), GA(1), false, 0, 0, 0, 0)); }
RT_GUI_API(rt_api_load_bitmap_w) { GRET(rt_load_image(GA(0), GA(1), true, 0, 0, 0, 0)); }
RT_GUI_API(rt_api_load_string_a) { GRETI(rt_load_string(GA(0), GU(1), GP(2), GI(3), false)); }
RT_GUI_API(rt_api_load_string_w) { GRETI(rt_load_string(GA(0), GU(1), GP(2), GI(3), true)); }
