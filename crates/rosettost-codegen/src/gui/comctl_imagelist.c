/* ============================ comctl32: image lists ============================
   An image list keeps its images as 0xAARRGGBB pixels with a transparency mask, one cx x cy
   cell per image. Images come from bitmaps (ImageList_Add, AddMasked, Replace, LoadImage)
   with their alpha channel when the list is ILC_COLOR32 and the source is a 32-bit DIB.
   ImageList_GetImageInfo hands out GDI bitmaps of the whole list (one row of cells) built
   from those pixels. Drawing composites through rt_cc_blend, so it follows the target DC's
   clip, mapping and backing scale. */

#define RT_ILC_MASK 0x1u
#define RT_ILC_COLOR32 0x20u
#define RT_ILC_COLORMASK 0xFEu
#define RT_ILD_TRANSPARENT 0x1u
#define RT_ILD_BLEND25 0x2u
#define RT_ILD_BLEND50 0x4u
#define RT_ILD_MASK 0x10u
#define RT_ILD_IMAGE 0x20u
#define RT_ILD_OVERLAYMASK 0xF00u

/* Icon pixels come from the resources glue when it provides them: an icon's or cursor's
   image as 0xAARRGGBB pixels (caller frees), and an icon made from pixels. Without it, image
   lists cannot take or give icons and say so. */
#ifndef RT_GUI_HAVE_ICON_PIXELS
static bool rt_icon_pixels(uint64_t hicon, int cx, int cy, uint32_t **px) { (void)hicon; (void)cx; (void)cy; *px = NULL; return false; }
static uint64_t rt_icon_from_pixels(const uint32_t *px, int cx, int cy) { (void)px; (void)cx; (void)cy; return 0; }
#endif

typedef struct {
    bool used;
    uint16_t gen;
    int cx, cy, n, cap, grow;
    uint32_t flags;
    uint32_t *px;          /* cap cells of cx * cy pixels */
    uint8_t *mask;         /* 1 = transparent, same layout */
    uint32_t bk;           /* CLR_NONE or a COLORREF */
    int overlay[16];       /* overlay index (1-15) -> image */
    uint64_t hbm_image, hbm_mask; /* for ImageList_GetImageInfo */
} RtImageList;

#define RT_IL_BASE 0x0B000000ULL
#define RT_IL_MAX 1024
static RtImageList g_ils[RT_IL_MAX];
static pthread_mutex_t g_il_mu = PTHREAD_MUTEX_INITIALIZER;

static RtImageList *rt_il(uint64_t h) {
    if ((h & ~0xFFFFFFULL) != RT_IL_BASE) return NULL;
    int i = (int)(h & 0xFFFFu);
    if (i >= RT_IL_MAX || !g_ils[i].used || (uint16_t)((h >> 16) & 0xFFu) != (g_ils[i].gen & 0xFFu)) return NULL;
    return &g_ils[i];
}
static uint64_t rt_il_handle(RtImageList *il) { return RT_IL_BASE | ((uint64_t)(il->gen & 0xFFu) << 16) | (uint64_t)(il - g_ils); }

static bool rt_il_reserve(RtImageList *il, int need) {
    if (need <= il->cap) return true;
    int cap = RT_MAX(need, il->cap + RT_MAX(il->grow, 4));
    size_t cell = (size_t)il->cx * (size_t)il->cy;
    uint32_t *np = (uint32_t *)realloc(il->px, cell * (size_t)cap * 4);
    if (!np) return false;
    il->px = np;
    uint8_t *nm = (uint8_t *)realloc(il->mask, cell * (size_t)cap);
    if (!nm) return false;
    il->mask = nm;
    memset(il->px + cell * (size_t)il->cap, 0, cell * (size_t)(cap - il->cap) * 4);
    memset(il->mask + cell * (size_t)il->cap, 0, cell * (size_t)(cap - il->cap));
    il->cap = cap;
    return true;
}

static uint64_t rt_il_create(int cx, int cy, uint32_t flags, int initial, int grow) {
    if (cx <= 0 || cy <= 0 || cx > 4096 || cy > 4096) { g_last_error = 87; return 0; }
    pthread_mutex_lock(&g_il_mu);
    RtImageList *il = NULL;
    for (int i = 0; i < RT_IL_MAX; i++) if (!g_ils[i].used) { il = &g_ils[i]; break; }
    if (!il) { pthread_mutex_unlock(&g_il_mu); g_last_error = 8; return 0; }
    uint16_t gen = (uint16_t)(il->gen + 1);
    memset(il, 0, sizeof(*il));
    il->gen = gen ? gen : 1;
    il->used = true;
    il->cx = cx; il->cy = cy; il->flags = flags;
    il->grow = grow > 0 ? grow : 4;
    il->bk = RT_CLR_NONE;
    for (int i = 0; i < 16; i++) il->overlay[i] = -1;
    if (!rt_il_reserve(il, RT_MAX(initial, 1))) { il->used = false; pthread_mutex_unlock(&g_il_mu); g_last_error = 8; return 0; }
    uint64_t h = rt_il_handle(il);
    pthread_mutex_unlock(&g_il_mu);
    return h;
}

static void rt_il_drop_bitmaps(RtImageList *il) {
    if (il->hbm_image) rt_gdi_delete(il->hbm_image);
    if (il->hbm_mask) rt_gdi_delete(il->hbm_mask);
    il->hbm_image = il->hbm_mask = 0;
}

/* Pixels of a bitmap as 0xAARRGGBB, logical size. Alpha is kept only for 32-bit DIBs
   whose alpha channel is used; otherwise every pixel is opaque. Caller frees. */
static uint32_t *rt_il_bitmap_pixels(uint64_t hbm, int *w, int *h, bool *has_alpha) {
    rt_gdi_lock();
    RtBitmap *b = rt_bmp_get(hbm);
    if (!b || !b->surf) { rt_gdi_unlock(); return NULL; }
    if (rt_bmp_shadowed(b)) rt_dib_section_pull(b);
    int bw = b->w, bh = b->h, sc = b->surf->scale;
    uint32_t *out = (uint32_t *)malloc((size_t)RT_MAX(bw, 1) * (size_t)RT_MAX(bh, 1) * 4);
    if (!out) { rt_gdi_unlock(); return NULL; }
    bool alpha_src = b->dib && b->bpp == 32;
    bool any_alpha = false;
    for (int y = 0; y < bh; y++) {
        const uint32_t *row = rt_surf_row(b->surf, RT_MIN(y * sc, b->surf->h - 1));
        for (int x = 0; x < bw; x++) {
            uint32_t v = row[RT_MIN(x * sc, b->surf->w - 1)];
            if (b->bpp == 1) v = (v & 0xFFFFFFu) ? 0xFFFFFFu : 0;
            if (alpha_src && (v >> 24)) any_alpha = true;
            out[(size_t)y * bw + x] = v;
        }
    }
    rt_gdi_unlock();
    for (size_t i = 0; i < (size_t)bw * (size_t)bh; i++) {
        if (!any_alpha) out[i] = (out[i] & 0xFFFFFFu) | 0xFF000000u;
    }
    *w = bw; *h = bh; *has_alpha = any_alpha;
    return out;
}

/* Store cell `idx` from source pixels at column `sx` of a source `sw` wide. `msk` (may be
   NULL, `msw` wide) has 0xFFFFFF where the mask is set. `key` is in pixel order. */
static void rt_il_store(RtImageList *il, int idx, const uint32_t *src, int sw, int sh, int sx, const uint32_t *msk, int msw, bool use_key, uint32_t key) {
    size_t cell = (size_t)il->cx * (size_t)il->cy;
    uint32_t *dp = il->px + cell * (size_t)idx;
    uint8_t *dm = il->mask + cell * (size_t)idx;
    bool keep_alpha = (il->flags & RT_ILC_COLORMASK) == RT_ILC_COLOR32;
    for (int y = 0; y < il->cy; y++) {
        for (int x = 0; x < il->cx; x++) {
            size_t o = (size_t)y * il->cx + x;
            if (y >= sh || sx + x >= sw) { dp[o] = 0; dm[o] = 1; continue; }
            uint32_t v = src[(size_t)y * sw + sx + x];
            bool transparent = false;
            if (msk) transparent = (msk[(size_t)y * msw + sx + x] & 0xFFFFFFu) != 0;
            if (use_key && (v & 0xFFFFFFu) == key) transparent = true;
            if (!keep_alpha) v |= 0xFF000000u;
            dp[o] = v;
            dm[o] = (il->flags & RT_ILC_MASK) && transparent ? 1 : 0;
        }
    }
}

/* Add the images of a strip of bitmaps; returns the first new index or -1. */
static int rt_il_add_bitmap(uint64_t himl, uint64_t hbm, uint64_t hmask, bool use_key, uint32_t key, int replace) {
    RtImageList *il = rt_il(himl);
    if (!il) { g_last_error = 6; return -1; }
    int w, h; bool alpha;
    uint32_t *src = rt_il_bitmap_pixels(hbm, &w, &h, &alpha);
    if (!src) { g_last_error = 6; return -1; }
    uint32_t *msk = NULL;
    int mw = 0;
    if (hmask) {
        int mh; bool ma;
        msk = rt_il_bitmap_pixels(hmask, &mw, &mh, &ma);
        if (msk && (mw < w || mh < h)) { free(msk); msk = NULL; }
    }
    /* the top-left pixel, or the COLORREF turned into pixel order */
    if (use_key) key = key == RT_CLR_DEFAULT ? src[0] & 0xFFFFFFu : rt_cr_to_px(key) & 0xFFFFFFu;
    int count = replace >= 0 ? 1 : w / il->cx;
    if (count <= 0) { free(src); free(msk); g_last_error = 87; return -1; }
    pthread_mutex_lock(&g_il_mu);
    int first = replace >= 0 ? replace : il->n;
    if (replace < 0 && !rt_il_reserve(il, il->n + count)) { pthread_mutex_unlock(&g_il_mu); free(src); free(msk); g_last_error = 8; return -1; }
    for (int i = 0; i < count; i++) rt_il_store(il, first + i, src, w, h, i * il->cx, msk, mw, use_key, key);
    if (replace < 0) il->n += count;
    rt_il_drop_bitmaps(il);
    pthread_mutex_unlock(&g_il_mu);
    free(src); free(msk);
    return first;
}

/* Draw image `i` (the ILD_* style in `style`) at (x, y), cropped to dx x dy when nonzero. */
/* Draw image `i`, starting `sx`,`sy` into its cell (ImageList_DrawIndirect's xBitmap and yBitmap). */
static bool rt_il_draw_from(uint64_t himl, int i, uint64_t hdc, int x, int y, int dx, int dy, int sx, int sy, uint32_t bk, uint32_t fg, uint32_t style) {
    if (fg == RT_CLR_DEFAULT || fg == RT_CLR_NONE) fg = rt_sys_color(RT_COLOR_HIGHLIGHT);
    /* the list's pixels are read under its lock, which growth takes too (the shell grows the
       system image list from any thread), and drawn from a copy after */
    pthread_mutex_lock(&g_il_mu);
    RtImageList *il = rt_il(himl);
    if (!il || i < 0 || i >= il->n) { pthread_mutex_unlock(&g_il_mu); g_last_error = 87; return false; }
    if (!rt_dc_get(hdc)) { pthread_mutex_unlock(&g_il_mu); g_last_error = 6; return false; }
    sx = RT_MAX(sx, 0);
    sy = RT_MAX(sy, 0);
    int w = dx > 0 ? RT_MIN(dx, il->cx - sx) : il->cx - sx, h = dy > 0 ? RT_MIN(dy, il->cy - sy) : il->cy - sy;
    if (w <= 0 || h <= 0) { pthread_mutex_unlock(&g_il_mu); return true; }
    if (bk == RT_CLR_DEFAULT) bk = il->bk;
    if (style & RT_ILD_TRANSPARENT) bk = RT_CLR_NONE;
    int blend = (style & RT_ILD_BLEND50) ? 128 : (style & RT_ILD_BLEND25) ? 64 : 0;
    uint32_t *out = (uint32_t *)malloc((size_t)w * (size_t)h * 4 * 2);
    if (!out) { pthread_mutex_unlock(&g_il_mu); g_last_error = 8; return false; }
    int layers = 0;
    for (int layer = 0; layer < 2; layer++, layers++) {
        int idx = i;
        if (layer == 1) {
            int ov = (int)((style & RT_ILD_OVERLAYMASK) >> 8);
            if (!ov || il->overlay[ov] < 0 || il->overlay[ov] >= il->n) break;
            idx = il->overlay[ov];
        }
        size_t cell = (size_t)il->cx * (size_t)il->cy;
        const uint32_t *src = il->px + cell * (size_t)idx;
        const uint8_t *m = il->mask + cell * (size_t)idx;
        for (int yy = 0; yy < h; yy++) {
            for (int xx = 0; xx < w; xx++) {
                size_t o = (size_t)(yy + sy) * il->cx + xx + sx;
                uint32_t v = src[o];
                uint32_t outv;
                bool transparent = m[o] || (v >> 24) == 0;
                if (style & RT_ILD_MASK) {
                    /* the mask: black where the image is, white where it is transparent */
                    outv = (layer == 0) ? (transparent ? 0xFFFFFFFFu : 0xFF000000u) : (transparent ? 0 : 0xFF000000u);
                } else if (transparent && !(v >> 24 && !m[o])) {
                    outv = (layer == 0 && bk != RT_CLR_NONE) ? (0xFF000000u | rt_cr_to_px(bk)) : 0;
                } else {
                    outv = v;
                    if (blend) {
                        uint32_t f = rt_cr_to_px(fg);
                        uint32_t r = (((v >> 16) & 255u) * (256u - (uint32_t)blend) + ((f >> 16) & 255u) * (uint32_t)blend) >> 8;
                        uint32_t g = (((v >> 8) & 255u) * (256u - (uint32_t)blend) + ((f >> 8) & 255u) * (uint32_t)blend) >> 8;
                        uint32_t b = ((v & 255u) * (256u - (uint32_t)blend) + (f & 255u) * (uint32_t)blend) >> 8;
                        outv = (v & 0xFF000000u) | (r << 16) | (g << 8) | b;
                    }
                    if (bk != RT_CLR_NONE && layer == 0 && (outv >> 24) < 255) {
                        /* a partly transparent pixel over the background color */
                        uint32_t a = outv >> 24, bp = rt_cr_to_px(bk);
                        uint32_t r = (((outv >> 16) & 255u) * a + ((bp >> 16) & 255u) * (255u - a)) / 255u;
                        uint32_t g = (((outv >> 8) & 255u) * a + ((bp >> 8) & 255u) * (255u - a)) / 255u;
                        uint32_t b = ((outv & 255u) * a + (bp & 255u) * (255u - a)) / 255u;
                        outv = 0xFF000000u | (r << 16) | (g << 8) | b;
                    }
                }
                out[(size_t)(layer * h + yy) * w + xx] = outv;
            }
        }
    }
    pthread_mutex_unlock(&g_il_mu);
    for (int layer = 0; layer < layers; layer++) rt_cc_blend(hdc, x, y, out + (size_t)layer * w * h, w, h);
    free(out);
    return true;
}
static bool rt_il_draw(uint64_t himl, int i, uint64_t hdc, int x, int y, int dx, int dy, uint32_t bk, uint32_t fg, uint32_t style) {
    return rt_il_draw_from(himl, i, hdc, x, y, dx, dy, 0, 0, bk, fg, style);
}

/* ---- the API ---- */
RT_GUI_API(rt_api_imagelist_create) { GRET(rt_il_create(GI(0), GI(1), GU(2), GI(3), GI(4))); }
static bool rt_il_destroy(uint64_t himl) {
    pthread_mutex_lock(&g_il_mu);
    RtImageList *il = rt_il(himl);
    if (!il) { pthread_mutex_unlock(&g_il_mu); g_last_error = 6; return false; }
    rt_il_drop_bitmaps(il);
    free(il->px); free(il->mask);
    il->px = NULL; il->mask = NULL;
    il->used = false;
    pthread_mutex_unlock(&g_il_mu);
    return true;
}
RT_GUI_API(rt_api_imagelist_destroy) { GRET(rt_il_destroy(GA(0))); }
RT_GUI_API(rt_api_imagelist_add) { GRETI(rt_il_add_bitmap(GA(0), GA(1), GA(2), false, 0, -1)); }
RT_GUI_API(rt_api_imagelist_add_masked) { GRETI(rt_il_add_bitmap(GA(0), GA(1), 0, GU(2) != RT_CLR_NONE, GU(2), -1)); }
RT_GUI_API(rt_api_imagelist_replace) {
    RtImageList *il = rt_il(GA(0));
    if (!il || GI(1) < 0 || GI(1) >= il->n) { g_last_error = 87; GRET(0); return; }
    GRET(rt_il_add_bitmap(GA(0), GA(2), GA(3), false, 0, GI(1)) >= 0);
}
/* ImageList_ReplaceIcon(himl, i, hicon): i == -1 appends. */
static int rt_il_replace_icon(uint64_t himl, int i, uint64_t hicon) {
    RtImageList *il = rt_il(himl);
    if (!il || i < -1 || i >= il->n) { g_last_error = 87; return -1; }
    uint32_t *px = NULL;
    if (!rt_icon_pixels(hicon, il->cx, il->cy, &px) || !px) { g_last_error = 1402; return -1; } /* ERROR_INVALID_CURSOR_HANDLE */
    pthread_mutex_lock(&g_il_mu);
    if (i == -1) {
        if (!rt_il_reserve(il, il->n + 1)) { pthread_mutex_unlock(&g_il_mu); free(px); g_last_error = 8; return -1; }
        i = il->n++;
    }
    uint32_t flags = il->flags;
    il->flags |= RT_ILC_MASK;
    uint32_t *msk = (uint32_t *)rt_gui_xalloc((size_t)il->cx * (size_t)il->cy * 4);
    for (size_t k = 0; k < (size_t)il->cx * (size_t)il->cy; k++) msk[k] = (px[k] >> 24) ? 0 : 0xFFFFFFu;
    il->flags = flags | RT_ILC_COLOR32;
    rt_il_store(il, i, px, il->cx, il->cy, 0, (flags & RT_ILC_MASK) ? msk : NULL, il->cx, false, 0);
    il->flags = flags;
    rt_il_drop_bitmaps(il);
    pthread_mutex_unlock(&g_il_mu);
    free(msk); free(px);
    return i;
}
RT_GUI_API(rt_api_imagelist_replace_icon) { GRETI(rt_il_replace_icon(GA(0), GI(1), GA(2))); }
/* Drops the images from index n on, to undo an append. */
static void rt_il_truncate(uint64_t himl, int n) {
    pthread_mutex_lock(&g_il_mu);
    RtImageList *il = rt_il(himl);
    if (il && n >= 0 && n < il->n) { il->n = n; rt_il_drop_bitmaps(il); }
    pthread_mutex_unlock(&g_il_mu);
}
/* ImageList_Remove(himl, i): -1 removes all. */
static bool rt_il_remove(uint64_t himl, int i) {
    pthread_mutex_lock(&g_il_mu);
    RtImageList *il = rt_il(himl);
    if (!il || i < -1 || i >= il->n) { pthread_mutex_unlock(&g_il_mu); g_last_error = 87; return false; }
    if (i == -1) il->n = 0;
    else {
        size_t cell = (size_t)il->cx * (size_t)il->cy;
        memmove(il->px + cell * (size_t)i, il->px + cell * (size_t)(i + 1), cell * (size_t)(il->n - i - 1) * 4);
        memmove(il->mask + cell * (size_t)i, il->mask + cell * (size_t)(i + 1), cell * (size_t)(il->n - i - 1));
        il->n--;
    }
    rt_il_drop_bitmaps(il);
    pthread_mutex_unlock(&g_il_mu);
    return true;
}
RT_GUI_API(rt_api_imagelist_remove) { GRET(rt_il_remove(GA(0), GI(1))); }
RT_GUI_API(rt_api_imagelist_get_image_count) { RtImageList *il = rt_il(GA(0)); GRETI(il ? il->n : 0); }
/* ImageList_SetImageCount(himl, n): new images are blank. */
RT_GUI_API(rt_api_imagelist_set_image_count) {
    pthread_mutex_lock(&g_il_mu);
    RtImageList *il = rt_il(GA(0));
    if (!il || !rt_il_reserve(il, (int)GU(1))) { pthread_mutex_unlock(&g_il_mu); g_last_error = il ? 8 : 6; GRET(0); return; }
    size_t cell = (size_t)il->cx * (size_t)il->cy;
    if ((int)GU(1) > il->n) {
        memset(il->px + cell * (size_t)il->n, 0, cell * (GU(1) - (size_t)il->n) * 4);
        memset(il->mask + cell * (size_t)il->n, 1, cell * (GU(1) - (size_t)il->n));
    }
    il->n = (int)GU(1);
    rt_il_drop_bitmaps(il);
    pthread_mutex_unlock(&g_il_mu);
    GRET(1);
}
RT_GUI_API(rt_api_imagelist_get_icon_size) {
    RtImageList *il = rt_il(GA(0));
    if (!il || !GP(1) || !GP(2)) { GRET(0); return; }
    rt_cc_set32(GP(1), 0, (uint32_t)il->cx);
    rt_cc_set32(GP(2), 0, (uint32_t)il->cy);
    GRET(1);
}
/* ImageList_SetIconSize: a new size empties the list. */
RT_GUI_API(rt_api_imagelist_set_icon_size) {
    pthread_mutex_lock(&g_il_mu);
    RtImageList *il = rt_il(GA(0));
    if (!il || GI(1) <= 0 || GI(2) <= 0) { pthread_mutex_unlock(&g_il_mu); g_last_error = 87; GRET(0); return; }
    free(il->px); free(il->mask);
    il->px = NULL; il->mask = NULL; il->cap = 0; il->n = 0;
    il->cx = GI(1); il->cy = GI(2);
    rt_il_drop_bitmaps(il);
    bool ok = rt_il_reserve(il, 4);
    pthread_mutex_unlock(&g_il_mu);
    GRET(ok);
}
RT_GUI_API(rt_api_imagelist_get_bk_color) { RtImageList *il = rt_il(GA(0)); GRET(il ? il->bk : RT_CLR_NONE); }
RT_GUI_API(rt_api_imagelist_set_bk_color) {
    RtImageList *il = rt_il(GA(0));
    if (!il) { GRET(RT_CLR_NONE); return; }
    uint32_t old = il->bk;
    il->bk = GU(1);
    GRET(old);
}
RT_GUI_API(rt_api_imagelist_set_overlay_image) {
    RtImageList *il = rt_il(GA(0));
    int img = GI(1), ov = GI(2);
    if (!il || ov < 1 || ov > 15 || img < 0 || img >= il->n) { g_last_error = 87; GRET(0); return; }
    il->overlay[ov] = img;
    GRET(1);
}
RT_GUI_API(rt_api_imagelist_draw) { GRET(rt_il_draw(GA(0), GI(1), GA(2), GI(3), GI(4), 0, 0, RT_CLR_DEFAULT, RT_CLR_DEFAULT, GU(5))); }
RT_GUI_API(rt_api_imagelist_draw_ex) { GRET(rt_il_draw(GA(0), GI(1), GA(2), GI(3), GI(4), GI(5), GI(6), GU(7), GU(8), GU(9))); }
/* ImageList_DrawIndirect(IMAGELISTDRAWPARAMS *): cbSize 0, himl 8, i 16, hdcDst 24, x 32,
   y 36, cx 40, cy 44, xBitmap 48, yBitmap 52, rgbBk 56, rgbFg 60, fStyle 64. */
RT_GUI_API(rt_api_imagelist_draw_indirect) {
    const uint8_t *p = GP(0);
    if (!p || rt_cc_u32(p, 0) < 68) { g_last_error = 87; GRET(0); return; }
    GRET(rt_il_draw_from(rt_cc_u64(p, 8), rt_cc_i32(p, 16), rt_cc_u64(p, 24), rt_cc_i32(p, 32), rt_cc_i32(p, 36), rt_cc_i32(p, 40),
                         rt_cc_i32(p, 44), rt_cc_i32(p, 48), rt_cc_i32(p, 52), rt_cc_u32(p, 56), rt_cc_u32(p, 60), rt_cc_u32(p, 64)));
}

/* Rebuild the GDI bitmaps that show the whole list as one row of cells. */
static void rt_il_make_bitmaps(RtImageList *il) {
    if (il->hbm_image) return;
    int w = il->cx * RT_MAX(il->n, 1), h = il->cy;
    uint8_t bi[40]; memset(bi, 0, sizeof(bi));
    int32_t bw = w, bh = -h; uint16_t planes = 1, bpp = 32; uint32_t hs = 40;
    memcpy(bi, &hs, 4); memcpy(bi + 4, &bw, 4); memcpy(bi + 8, &bh, 4); memcpy(bi + 12, &planes, 2); memcpy(bi + 14, &bpp, 2);
    uint64_t bits = 0;
    il->hbm_image = rt_gdi_create_dib_section(0, bi, 0, &bits, 0, 0);
    rt_gdi_lock();
    il->hbm_mask = rt_bmp_new_ddb(w, h, 1);
    rt_gdi_unlock();
    if (!il->hbm_image || !bits) return;
    uint32_t *dst = (uint32_t *)(uintptr_t)bits;
    size_t cell = (size_t)il->cx * (size_t)il->cy;
    rt_gdi_lock();
    RtBitmap *mb = rt_bmp_get(il->hbm_mask);
    for (int k = 0; k < il->n; k++) {
        for (int y = 0; y < il->cy; y++) {
            for (int x = 0; x < il->cx; x++) {
                size_t o = (size_t)y * il->cx + x;
                dst[(size_t)y * w + k * il->cx + x] = il->px[cell * (size_t)k + o];
                if (mb) rt_surf_row(mb->surf, y)[k * il->cx + x] = il->mask[cell * (size_t)k + o] ? 0xFFFFFFu : 0;
            }
        }
    }
    rt_gdi_unlock();
}
/* ImageList_GetImageInfo(himl, i, IMAGEINFO *): hbmImage 0, hbmMask 8, rcImage 24. */
RT_GUI_API(rt_api_imagelist_get_image_info) {
    pthread_mutex_lock(&g_il_mu);
    RtImageList *il = rt_il(GA(0));
    int i = GI(1);
    uint8_t *info = GP(2);
    if (!il || !info || i < 0 || i >= il->n) { pthread_mutex_unlock(&g_il_mu); g_last_error = 87; GRET(0); return; }
    rt_il_make_bitmaps(il);
    memset(info, 0, 40);
    rt_cc_set64(info, 0, il->hbm_image);
    rt_cc_set64(info, 8, (il->flags & RT_ILC_MASK) ? il->hbm_mask : 0);
    rt_rect_write(info + 24, rt_rect(i * il->cx, 0, (i + 1) * il->cx, il->cy));
    pthread_mutex_unlock(&g_il_mu);
    GRET(il->hbm_image != 0);
}
/* ImageList_GetIcon(himl, i, flags) */
RT_GUI_API(rt_api_imagelist_get_icon) {
    pthread_mutex_lock(&g_il_mu);
    RtImageList *il = rt_il(GA(0));
    int i = GI(1);
    if (!il || i < 0 || i >= il->n) { pthread_mutex_unlock(&g_il_mu); g_last_error = 87; GRET(0); return; }
    int cx = il->cx, cy = il->cy;
    size_t cell = (size_t)cx * (size_t)cy;
    uint32_t *px = (uint32_t *)rt_gui_xalloc(cell * 4);
    /* keep the cell's alpha; a cell with none (an image stored without alpha) is opaque */
    bool any_alpha = false;
    for (size_t k = 0; k < cell; k++) {
        px[k] = il->mask[cell * (size_t)i + k] ? 0 : il->px[cell * (size_t)i + k];
        if (px[k] >> 24) any_alpha = true;
    }
    if (!any_alpha)
        for (size_t k = 0; k < cell; k++) if (!il->mask[cell * (size_t)i + k]) px[k] |= 0xFF000000u;
    pthread_mutex_unlock(&g_il_mu);
    uint64_t h = rt_icon_from_pixels(px, cx, cy);
    free(px);
    if (!h) g_last_error = 120; /* ERROR_CALL_NOT_IMPLEMENTED: no icon support in this build */
    GRET(h);
}
RT_GUI_API(rt_api_imagelist_duplicate) {
    RtImageList *il = rt_il(GA(0));
    if (!il) { g_last_error = 6; GRET(0); return; }
    uint64_t h = rt_il_create(il->cx, il->cy, il->flags, il->n, il->grow);
    RtImageList *d = rt_il(h);
    if (!d) { GRET(0); return; }
    pthread_mutex_lock(&g_il_mu);
    rt_il_reserve(d, il->n);
    size_t cell = (size_t)il->cx * (size_t)il->cy;
    memcpy(d->px, il->px, cell * (size_t)il->n * 4);
    memcpy(d->mask, il->mask, cell * (size_t)il->n);
    d->n = il->n; d->bk = il->bk;
    memcpy(d->overlay, il->overlay, sizeof(d->overlay));
    pthread_mutex_unlock(&g_il_mu);
    GRET(h);
}
/* ImageList_Copy(himlDst, iDst, himlSrc, iSrc, flags): within one list; ILCF_SWAP 1 swaps. */
RT_GUI_API(rt_api_imagelist_copy) {
    RtImageList *d = rt_il(GA(0)), *s = rt_il(GA(2));
    int id = GI(1), is = GI(3);
    if (!d || d != s || id < 0 || id >= d->n || is < 0 || is >= s->n) { g_last_error = 87; GRET(0); return; }
    pthread_mutex_lock(&g_il_mu);
    size_t cell = (size_t)d->cx * (size_t)d->cy;
    uint32_t *tp = (uint32_t *)rt_gui_xalloc(cell * 4);
    uint8_t *tm = (uint8_t *)rt_gui_xalloc(cell);
    memcpy(tp, d->px + cell * (size_t)id, cell * 4); memcpy(tm, d->mask + cell * (size_t)id, cell);
    memcpy(d->px + cell * (size_t)id, d->px + cell * (size_t)is, cell * 4);
    memcpy(d->mask + cell * (size_t)id, d->mask + cell * (size_t)is, cell);
    if (GU(4) & 1u) { memcpy(d->px + cell * (size_t)is, tp, cell * 4); memcpy(d->mask + cell * (size_t)is, tm, cell); }
    free(tp); free(tm);
    rt_il_drop_bitmaps(d);
    pthread_mutex_unlock(&g_il_mu);
    GRET(1);
}

/* ImageList_LoadImageA/W(hinst, name, cx, grow, crMask, type, flags): bitmaps only. */
static uint64_t rt_il_load_image(CpuState *c, bool wide) {
    uint64_t hinst = GA(0), name = GA(1);
    int cx = GI(2), grow = GI(3);
    uint32_t mask = GU(4), type = GU(5), flags = GU(6);
    if (type != 0) { g_last_error = 120; return 0; }       /* icons and cursors need icon pixels */
    if (flags & 0x10u) { g_last_error = 120; return 0; }   /* shortcut: LR_LOADFROMFILE is not read; add it with a file-to-DIB path */
    if (hinst == (uint64_t)-1) { g_last_error = 1813; return 0; } /* HINST_COMMCTRL: comctl32's own bitmaps are not shipped */
    uint16_t *wn = rt_arg_wstr(name, wide);
    uint8_t *data; uint32_t size;
    bool ok = rt_gui_find_res(hinst, 2, wn, wn ? 0 : name, &data, &size); /* RT_BITMAP */
    free(wn);
    if (!ok) return 0;
    RtDibInfo di;
    if (size < 40 || !rt_dib_parse(data, 0, &di)) { g_last_error = 1812; return 0; }
    size_t off = (size_t)di.hdr + (di.comp == 3 && di.hdr == 40 ? 12 : 0) + (size_t)di.npal * 4;
    if (off + (size_t)di.stride * (size_t)di.h > size) { g_last_error = 1812; return 0; }
    if (cx <= 0) cx = di.h;
    uint32_t ilc = (di.bpp == 32 ? RT_ILC_COLOR32 : 0x18u) | (mask != RT_CLR_NONE ? RT_ILC_MASK : 0);
    int count = di.w / cx;
    uint64_t himl = rt_il_create(cx, di.h, ilc, RT_MAX(count, 1), grow);
    RtImageList *il = rt_il(himl);
    if (!il) return 0;
    uint32_t *px = (uint32_t *)rt_gui_xalloc((size_t)di.w * (size_t)di.h * 4);
    bool any_alpha = false;
    for (int y = 0; y < di.h; y++) {
        for (int x = 0; x < di.w; x++) {
            uint32_t v = rt_dib_get(&di, data + off, x, y);
            if (di.bpp == 32) {
                int row = di.top_down ? y : di.h - 1 - y;
                uint8_t a = data[off + (size_t)row * (size_t)di.stride + (size_t)x * 4 + 3];
                v |= (uint32_t)a << 24;
                if (a) any_alpha = true;
            }
            px[(size_t)y * di.w + x] = v;
        }
    }
    if (!any_alpha) for (size_t k = 0; k < (size_t)di.w * (size_t)di.h; k++) px[k] |= 0xFF000000u;
    uint32_t key = mask == RT_CLR_DEFAULT ? (px[0] & 0xFFFFFFu) : (rt_cr_to_px(mask) & 0xFFFFFFu);
    pthread_mutex_lock(&g_il_mu);
    for (int i = 0; i < count; i++) rt_il_store(il, i, px, di.w, di.h, i * cx, NULL, 0, mask != RT_CLR_NONE, key);
    il->n = count;
    pthread_mutex_unlock(&g_il_mu);
    free(px);
    return himl;
}
RT_GUI_API(rt_api_imagelist_load_image_a) { GRET(rt_il_load_image(c, false)); }
RT_GUI_API(rt_api_imagelist_load_image_w) { GRET(rt_il_load_image(c, true)); }

/* ---- dragging ----
   The drag state is kept so the calls answer as on Windows.
   shortcut: the drag image is not drawn over the windows; draw it in the locked window's
   surface when an app depends on seeing it. */
static struct { uint64_t himl; int hot_x, hot_y; uint64_t lock; int x, y; bool shown, entered; } g_il_drag;
RT_GUI_API(rt_api_imagelist_begin_drag) {
    RtImageList *il = rt_il(GA(0));
    if (!il || GI(1) < 0 || GI(1) >= il->n) { g_last_error = 87; GRET(0); return; }
    if (g_il_drag.himl) { rt_il_destroy(g_il_drag.himl); }
    /* the drag image is a copy of the one image */
    uint64_t h = rt_il_create(il->cx, il->cy, il->flags, 1, 1);
    RtImageList *d = rt_il(h);
    if (!d) { GRET(0); return; }
    size_t cell = (size_t)il->cx * (size_t)il->cy;
    memcpy(d->px, il->px + cell * (size_t)GI(1), cell * 4);
    memcpy(d->mask, il->mask + cell * (size_t)GI(1), cell);
    d->n = 1;
    g_il_drag.himl = h;
    g_il_drag.hot_x = GI(2); g_il_drag.hot_y = GI(3);
    g_il_drag.shown = false; g_il_drag.entered = false;
    GRET(1);
}
RT_GUI_API(rt_api_imagelist_drag_enter) {
    if (!g_il_drag.himl) { GRET(0); return; }
    g_il_drag.lock = GA(0); g_il_drag.x = GI(1); g_il_drag.y = GI(2);
    g_il_drag.entered = true; g_il_drag.shown = true;
    GRET(1);
}
RT_GUI_API(rt_api_imagelist_drag_leave) {
    if (!g_il_drag.entered) { GRET(0); return; }
    g_il_drag.entered = false; g_il_drag.shown = false; g_il_drag.lock = 0;
    GRET(1);
}
RT_GUI_API(rt_api_imagelist_drag_move) {
    if (!g_il_drag.himl) { GRET(0); return; }
    g_il_drag.x = GI(0); g_il_drag.y = GI(1);
    GRET(1);
}
RT_GUI_API(rt_api_imagelist_drag_show_nolock) {
    if (!g_il_drag.himl) { GRET(0); return; }
    g_il_drag.shown = GI(0) != 0;
    GRET(1);
}
RT_GUI_API(rt_api_imagelist_end_drag) {
    if (g_il_drag.himl) rt_il_destroy(g_il_drag.himl);
    memset(&g_il_drag, 0, sizeof(g_il_drag));
    GRET(0);
}
/* ImageList_GetDragImage(POINT *pt, POINT *hotspot) */
RT_GUI_API(rt_api_imagelist_get_drag_image) {
    if (!g_il_drag.himl) { GRET(0); return; }
    if (GP(0)) { rt_cc_set32(GP(0), 0, (uint32_t)g_il_drag.x); rt_cc_set32(GP(0), 4, (uint32_t)g_il_drag.y); }
    if (GP(1)) { rt_cc_set32(GP(1), 0, (uint32_t)g_il_drag.hot_x); rt_cc_set32(GP(1), 4, (uint32_t)g_il_drag.hot_y); }
    GRET(g_il_drag.himl);
}
