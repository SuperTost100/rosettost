/* ---- gdiplus.dll: drawing, decoding and GDI interop (see gdiplus.c) ---- */

/* ---- GDI bitmaps <-> GDI+ bitmaps ---- */
/* A 32bpp top-down DIB section of w x h; its bits through *bits. */
static uint64_t rt_gp_dib32(int w, int h, uint32_t **bits) {
    uint8_t bi[40]; memset(bi, 0, sizeof(bi));
    uint32_t hs = 40; int32_t bw = w, bh = -h; uint16_t planes = 1, bpp = 32;
    memcpy(bi, &hs, 4); memcpy(bi + 4, &bw, 4); memcpy(bi + 8, &bh, 4); memcpy(bi + 12, &planes, 2); memcpy(bi + 14, &bpp, 2);
    uint64_t p = 0;
    uint64_t hb = rt_gdi_create_dib_section(0, bi, 0, &p, 0, 0);
    *bits = (uint32_t *)(uintptr_t)p;
    return hb;
}
/* Pixels of any GDI bitmap as 32bpp top-down 0x00RRGGBB, through GetDIBits. */
static uint32_t *rt_gp_read_hbitmap(uint64_t hbm, int *w, int *h) {
    rt_gdi_lock();
    RtBitmap *b = rt_bmp_get(hbm);
    if (b) { *w = b->w; *h = b->h; }
    rt_gdi_unlock();
    if (!b || *w <= 0 || *h <= 0) return NULL;
    uint8_t bi[40 + 1024]; memset(bi, 0, sizeof(bi));
    uint32_t hs = 40; int32_t bw = *w, bh = -*h; uint16_t planes = 1, bpp = 32;
    memcpy(bi, &hs, 4); memcpy(bi + 4, &bw, 4); memcpy(bi + 8, &bh, 4); memcpy(bi + 12, &planes, 2); memcpy(bi + 14, &bpp, 2);
    uint32_t *px = (uint32_t *)malloc((size_t)*w * (size_t)*h * 4);
    if (!px) return NULL;
    if (rt_gdi_get_dibits(0, hbm, 0, (uint32_t)*h, (uint8_t *)px, bi, 0) <= 0) { free(px); return NULL; }
    return px;
}
RT_GUI_API(rt_api_gdip_create_bitmap_from_hbitmap) {
    /* (HBITMAP hbm, HPALETTE hpal, GpBitmap **bitmap): the bitmap's colors; its alpha byte is
       ignored, as GDI+ does */
    if (!GP(2)) { GP_RET(GP_INVALID_PARAMETER); return; }
    int w = 0, h = 0;
    uint32_t *px = rt_gp_read_hbitmap(GA(0), &w, &h);
    if (!px) { GP_RET(GP_INVALID_PARAMETER); return; }
    GpImage *im = rt_gp_image_new(w, h, GP_PF_32RGB);
    if (!im) { free(px); GP_RET(GP_OUT_OF_MEMORY); return; }
    for (size_t i = 0; i < (size_t)w * h; i++) im->px[i] = px[i] | 0xFF000000u;
    free(px);
    rt_gp_out(GP(2), im); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_create_bitmap_from_gdi_dib) {
    /* (const BITMAPINFO *info, VOID *bits, GpBitmap **bitmap)
       shortcut: palette and 16-bit DIBs come in as 24bppRGB rather than their indexed or 16-bit
       PixelFormat; report those formats when an app branches on them. */
    const uint8_t *bmi = (const uint8_t *)GP(0);
    if (!bmi || !GP(1) || !GP(2)) { GP_RET(GP_INVALID_PARAMETER); return; }
    int32_t w = (int32_t)rd32((uint64_t)(uintptr_t)bmi + 4), h = (int32_t)rd32((uint64_t)(uintptr_t)bmi + 8);
    uint16_t bpp = rd16((uint64_t)(uintptr_t)bmi + 14);
    if (rd32((uint64_t)(uintptr_t)bmi) < 40 || w <= 0 || h == 0) { GP_RET(GP_INVALID_PARAMETER); return; }
    int ah = h < 0 ? -h : h;
    uint32_t *bits = NULL;
    uint64_t dib = rt_gp_dib32(w, ah, &bits);
    if (!dib) { GP_RET(GP_OUT_OF_MEMORY); return; }
    int got = rt_gdi_set_dibits(dib, 0, (uint32_t)ah, (const uint8_t *)GP(1), bmi, 0);
    GpImage *im = got > 0 ? rt_gp_image_new(w, ah, bpp == 32 ? GP_PF_32RGB : GP_PF_24RGB) : NULL;
    if (im) for (size_t i = 0; i < (size_t)w * ah; i++) im->px[i] = bits[i] | 0xFF000000u;
    rt_gdi_delete(dib);
    if (!im) { GP_RET(got > 0 ? GP_OUT_OF_MEMORY : GP_INVALID_PARAMETER); return; }
    rt_gp_out(GP(2), im); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_create_hbitmap_from_bitmap) {
    /* (GpBitmap *bitmap, HBITMAP *hbm, ARGB background): a 32bpp DIB section holding the bitmap
       drawn over the background, alpha included (premultiplied, as AlphaBlend wants it) */
    GpImage *im = (GpImage *)rt_gp_check(GA(0), GP_MAGIC_IMAGE);
    if (!im || !GP(1)) { GP_RET(GP_INVALID_PARAMETER); return; }
    uint32_t *bits = NULL;
    uint64_t dib = rt_gp_dib32(im->w, im->h, &bits);
    if (!dib) { GP_RET(GP_OUT_OF_MEMORY); return; }
    uint32_t bg = rt_gp_premul(GU(2));
    uint32_t ba = bg >> 24, br = (bg >> 16) & 255, bgc = (bg >> 8) & 255, bb = bg & 255;
    for (size_t i = 0; i < (size_t)im->w * im->h; i++) {
        uint32_t p = im->px[i], a = p >> 24, k = 255 - a;
        uint32_t oa = a + ba * k / 255, orr = ((p >> 16) & 255) + br * k / 255;
        uint32_t og = ((p >> 8) & 255) + bgc * k / 255, ob = (p & 255) + bb * k / 255;
        bits[i] = (RT_MIN(oa, 255u) << 24) | (RT_MIN(orr, 255u) << 16) | (RT_MIN(og, 255u) << 8) | RT_MIN(ob, 255u);
    }
    memcpy(GP(1), &dib, 8); GP_RET(GP_OK);
}

/* GetDC on a Graphics: its own HDC, or for an image a memory DC on a copy of the pixels;
   ReleaseDC copies back the pixels GDI changed, opaque. */
static bool rt_gp_release_dc_now(GpGraphics *g) {
    if (!g->got_dc) return false;
    if (g->img) {
        uint32_t *bits = NULL;
        rt_gdi_lock();
        RtBitmap *b = rt_bmp_get(g->got_bmp);
        if (b) bits = (uint32_t *)b->bits;
        rt_gdi_unlock();
        if (bits && g->got_copy) {
            GpImage *im = g->img;
            for (size_t i = 0; i < (size_t)im->w * im->h; i++)
                if ((bits[i] & 0xFFFFFFu) != (g->got_copy[i] & 0xFFFFFFu)) im->px[i] = 0xFF000000u | (bits[i] & 0xFFFFFFu);
        }
        rt_gdi_select(g->got_dc, g->got_old);
        rt_gdi_lock(); rt_dc_free(g->got_dc); rt_gdi_unlock();
        rt_gdi_delete(g->got_bmp);
        free(g->got_copy);
        g->got_copy = NULL; g->got_bmp = g->got_old = 0;
    }
    g->got_dc = 0;
    return true;
}
RT_GUI_API(rt_api_gdip_get_dc) {
    GpGraphics *g = (GpGraphics *)rt_gp_check(GA(0), GP_MAGIC_GRAPHICS);
    if (!g || !GP(1)) { GP_RET(GP_INVALID_PARAMETER); return; }
    if (g->got_dc) { GP_RET(GP_OBJECT_BUSY); return; }
    if (g->hdc) { g->got_dc = g->hdc; memcpy(GP(1), &g->hdc, 8); GP_RET(GP_OK); return; }
    GpImage *im = g->img;
    uint32_t *bits = NULL;
    uint64_t dib = rt_gp_dib32(im->w, im->h, &bits);
    uint32_t *copy = (uint32_t *)malloc((size_t)im->w * im->h * 4);
    uint64_t hdc = dib && copy ? rt_gdi_create_compatible_dc(0) : 0;
    if (!hdc) { if (dib) rt_gdi_delete(dib); free(copy); GP_RET(GP_OUT_OF_MEMORY); return; }
    for (size_t i = 0; i < (size_t)im->w * im->h; i++) copy[i] = bits[i] = rt_gp_unpremul(im->px[i]) & 0xFFFFFFu;
    g->got_old = rt_gdi_select(hdc, dib);
    g->got_dc = hdc; g->got_bmp = dib; g->got_copy = copy;
    memcpy(GP(1), &hdc, 8);
    GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_release_dc) {
    GpGraphics *g = (GpGraphics *)rt_gp_check(GA(0), GP_MAGIC_GRAPHICS);
    if (!g || !g->got_dc || g->got_dc != GA(1)) { GP_RET(GP_INVALID_PARAMETER); return; }
    rt_gp_release_dc_now(g);
    GP_RET(GP_OK);
}

/* ---- encoders: ImageCodecInfo (104 bytes on x64) followed by its strings ---- */
typedef struct { uint32_t clsid1; const char *name, *desc, *ext, *mime; uint32_t fmt1; const char *uti; } GpCodec;
static const GpCodec g_gp_codecs[] = {
    { 0x557CF400u, "Built-in BMP Codec", "BMP", "*.BMP;*.DIB;*.RLE", "image/bmp", 0xB96B3CABu, "com.microsoft.bmp" },
    { 0x557CF401u, "Built-in JPEG Codec", "JPEG", "*.JPG;*.JPEG;*.JPE;*.JFIF", "image/jpeg", 0xB96B3CAEu, "public.jpeg" },
    { 0x557CF402u, "Built-in GIF Codec", "GIF", "*.GIF", "image/gif", 0xB96B3CB0u, "com.compuserve.gif" },
    { 0x557CF405u, "Built-in TIFF Codec", "TIFF", "*.TIF;*.TIFF", "image/tiff", 0xB96B3CB1u, "public.tiff" },
    { 0x557CF406u, "Built-in PNG Codec", "PNG", "*.PNG", "image/png", 0xB96B3CAFu, "public.png" },
};
#define GP_NCODECS ((uint32_t)(sizeof(g_gp_codecs) / sizeof(g_gp_codecs[0])))
static size_t rt_gp_codec_strs(const GpCodec *k) {
    return (strlen(k->name) + strlen(k->desc) + strlen(k->ext) + strlen(k->mime) + 4) * 2;
}
static uint32_t rt_gp_codecs_size(void) {
    size_t n = 104u * GP_NCODECS;
    for (uint32_t i = 0; i < GP_NCODECS; i++) n += rt_gp_codec_strs(&g_gp_codecs[i]);
    return (uint32_t)n;
}
static void rt_gp_guid(uint8_t *d, uint32_t d1, uint16_t d2, uint16_t d3, const uint8_t d4[8]) {
    memcpy(d, &d1, 4); memcpy(d + 4, &d2, 2); memcpy(d + 6, &d3, 2); memcpy(d + 8, d4, 8);
}
static const uint8_t g_gp_codec_tail[8] = { 0x9A, 0x73, 0x00, 0x00, 0xF8, 0x1E, 0xF3, 0x2E };
static const uint8_t g_gp_format_tail[8] = { 0x9D, 0x7B, 0x00, 0x00, 0xF8, 0x1E, 0xF3, 0x2E };
RT_GUI_API(rt_api_gdip_get_image_encoders_size) {
    if (!GP(0) || !GP(1)) { GP_RET(GP_INVALID_PARAMETER); return; }
    uint32_t n = GP_NCODECS, sz = rt_gp_codecs_size();
    memcpy(GP(0), &n, 4); memcpy(GP(1), &sz, 4); GP_RET(GP_OK);
}
RT_GUI_API(rt_api_gdip_get_image_encoders) {
    /* (UINT numEncoders, UINT size, ImageCodecInfo *encoders)
       shortcut: the signature patterns are left empty (SigCount 0); fill them in when an app
       sniffs file types through them. */
    uint8_t *out = (uint8_t *)GP(2);
    if (!out || GU(0) != GP_NCODECS || GU(1) != rt_gp_codecs_size()) { GP_RET(GP_INVALID_PARAMETER); return; }
    memset(out, 0, GU(1));
    uint16_t *str = (uint16_t *)(out + 104u * GP_NCODECS);
    for (uint32_t i = 0; i < GP_NCODECS; i++) {
        const GpCodec *k = &g_gp_codecs[i];
        uint8_t *e = out + 104u * i;
        rt_gp_guid(e, k->clsid1, 0x1A04, 0x11D3, g_gp_codec_tail);
        rt_gp_guid(e + 16, k->fmt1, 0x0728, 0x11D3, g_gp_format_tail);
        const char *strs[4] = { k->name, k->desc, k->ext, k->mime };
        const int slots[4] = { 32, 48, 56, 64 }; /* CodecName, FormatDescription, FilenameExtension, MimeType */
        for (int j = 0; j < 4; j++) {
            uint64_t p = (uint64_t)(uintptr_t)str;
            memcpy(e + slots[j], &p, 8);
            for (const char *s = strs[j]; *s; s++) *str++ = (uint16_t)(unsigned char)*s;
            *str++ = 0;
        }
        uint32_t flags = 0x10007u, version = 1; /* Encoder | Decoder | SupportBitmap | Builtin */
        memcpy(e + 72, &flags, 4); memcpy(e + 76, &version, 4);
    }
    GP_RET(GP_OK);
}

#ifdef __APPLE__
/* ---- decoding with ImageIO ---- */
static bool rt_gp_render_cgimage(GpImage *im, CGImageRef img) {
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef cg = CGBitmapContextCreate(im->px, (size_t)im->w, (size_t)im->h, 8, (size_t)im->w * 4, cs,
                                            kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
    CGColorSpaceRelease(cs);
    if (!cg) return false;
    CGContextSetBlendMode(cg, kCGBlendModeCopy);
    CGContextDrawImage(cg, CGRectMake(0, 0, im->w, im->h), img);
    CGContextRelease(cg);
    return true;
}
static double rt_gp_cfnum(CFDictionaryRef d, CFStringRef key, double dflt) {
    CFNumberRef n = d ? (CFNumberRef)CFDictionaryGetValue(d, key) : NULL;
    double v;
    return n && CFGetTypeID(n) == CFNumberGetTypeID() && CFNumberGetValue(n, kCFNumberDoubleType, &v) ? v : dflt;
}
static bool rt_gp_decode_frame(GpImage *im, uint32_t index) {
    CGImageSourceRef src = (CGImageSourceRef)im->source;
    if (!src) return false;
    CGImageRef img = CGImageSourceCreateImageAtIndex(src, index, NULL);
    if (!img) return false;
    bool ok = (int)CGImageGetWidth(img) == im->w && (int)CGImageGetHeight(img) == im->h;
    if (ok) { memset(im->px, 0, (size_t)im->w * im->h * 4); ok = rt_gp_render_cgimage(im, img); }
    CGImageRelease(img);
    if (ok) im->frame = index;
    return ok;
}
static uint32_t rt_gp_decode(const uint8_t *data, size_t len, GpImage **out) {
    CFDataRef d = CFDataCreate(NULL, data, (CFIndex)len);
    CGImageSourceRef src = d ? CGImageSourceCreateWithData(d, NULL) : NULL;
    if (d) CFRelease(d);
    if (!src) return GP_UNKNOWN_IMAGE_FORMAT;
    size_t count = CGImageSourceGetCount(src);
    CGImageRef img = count ? CGImageSourceCreateImageAtIndex(src, 0, NULL) : NULL;
    if (!img) { CFRelease(src); return GP_UNKNOWN_IMAGE_FORMAT; }
    CGImageAlphaInfo ai = CGImageGetAlphaInfo(img);
    bool alpha = ai != kCGImageAlphaNone && ai != kCGImageAlphaNoneSkipFirst && ai != kCGImageAlphaNoneSkipLast;
    GpImage *im = rt_gp_image_new((int)CGImageGetWidth(img), (int)CGImageGetHeight(img), alpha ? GP_PF_32ARGB : GP_PF_24RGB);
    if (!im || !rt_gp_render_cgimage(im, img)) { CGImageRelease(img); CFRelease(src); rt_gp_image_free(im); return GP_OUT_OF_MEMORY; }
    CGImageRelease(img);
    CFDictionaryRef props = CGImageSourceCopyPropertiesAtIndex(src, 0, NULL);
    im->dpi_x = (float)rt_gp_cfnum(props, kCGImagePropertyDPIWidth, 96.0);
    im->dpi_y = (float)rt_gp_cfnum(props, kCGImagePropertyDPIHeight, 96.0);
    double orient = rt_gp_cfnum(props, kCGImagePropertyOrientation, 0);
    if (orient >= 1 && orient <= 8) { uint16_t o = (uint16_t)orient; rt_gp_prop_set(im, 0x0112, 3, &o, 2); } /* PropertyTagOrientation */
    if (props) CFRelease(props);
    CFStringRef type = CGImageSourceGetType(src);
    bool gif = type && CFStringCompare(type, CFSTR("com.compuserve.gif"), 0) == kCFCompareEqualTo;
    im->nframes = (uint32_t)count;
    im->frames_are_pages = !gif;
    if (gif) {
        /* PropertyTagFrameDelay: each frame's delay in 1/100 s; PropertyTagLoopCount */
        int32_t *delays = (int32_t *)calloc(count, 4);
        double loops = 0;
        for (size_t i = 0; delays && i < count; i++) {
            CFDictionaryRef fp = CGImageSourceCopyPropertiesAtIndex(src, i, NULL);
            CFDictionaryRef gd = fp ? (CFDictionaryRef)CFDictionaryGetValue(fp, kCGImagePropertyGIFDictionary) : NULL;
            double dl = rt_gp_cfnum(gd, kCGImagePropertyGIFUnclampedDelayTime, rt_gp_cfnum(gd, kCGImagePropertyGIFDelayTime, 0));
            if (i == 0) loops = rt_gp_cfnum(gd, kCGImagePropertyGIFLoopCount, 0);
            delays[i] = (int32_t)lround(dl * 100.0);
            if (fp) CFRelease(fp);
        }
        if (delays) rt_gp_prop_set(im, 0x5100, 4, delays, (uint32_t)(count * 4));
        free(delays);
        uint16_t lc = (uint16_t)loops; rt_gp_prop_set(im, 0x5101, 3, &lc, 2);
    }
    if (count > 1) im->source = (void *)src; else CFRelease(src);
    *out = im;
    return GP_OK;
}
#else
static bool rt_gp_decode_frame(GpImage *im, uint32_t index) { (void)im; (void)index; return false; }
static uint32_t rt_gp_decode(const uint8_t *data, size_t len, GpImage **out) { (void)data; (void)len; (void)out; return GP_NOT_IMPLEMENTED; }
#endif

RT_GUI_API(rt_api_gdip_create_bitmap_from_stream) {
    /* (IStream *stream, GpBitmap **bitmap): reads the stream from its current position to the end */
    uint64_t stm = GA(0);
    if (!stm || !GP(1)) { GP_RET(GP_INVALID_PARAMETER); return; }
    size_t cap = 65536, len = 0;
    uint8_t *buf = (uint8_t *)malloc(cap);
    uint32_t got = 0;
    while (buf) {
        if (len == cap) {
            if (cap > ((size_t)1 << 30)) { free(buf); buf = NULL; break; }
            uint8_t *nb = (uint8_t *)realloc(buf, cap * 2);
            if (!nb) { free(buf); buf = NULL; break; }
            buf = nb; cap *= 2;
        }
        got = 0;
        uint32_t hr = (uint32_t)rt_com_vcall(stm, 3, 3, (uint64_t)(uintptr_t)(buf + len), cap - len, (uint64_t)(uintptr_t)&got, 0); /* Read */
        if ((hr & 0x80000000u) || got == 0) break;
        len += got;
    }
    if (!buf) { GP_RET(GP_OUT_OF_MEMORY); return; }
    GpImage *im = NULL;
    uint32_t st = len ? rt_gp_decode(buf, len, &im) : GP_UNKNOWN_IMAGE_FORMAT;
    free(buf);
    if (st == GP_OK) rt_gp_out(GP(1), im);
    GP_RET(st);
}

RT_GUI_API(rt_api_gdip_save_image_to_file) {
    /* (GpImage *image, const WCHAR *filename, const CLSID *encoder, const EncoderParameters *params) */
    GpImage *im = (GpImage *)rt_gp_check(GA(0), GP_MAGIC_IMAGE);
    const uint8_t *clsid = (const uint8_t *)GP(2);
    if (!im || !GP(1) || !clsid) { GP_RET(GP_INVALID_PARAMETER); return; }
    const GpCodec *k = NULL;
    for (uint32_t i = 0; i < GP_NCODECS; i++)
        if (rt_guid_is(clsid, g_gp_codecs[i].clsid1, 0x1A04, 0x11D3, g_gp_codec_tail)) k = &g_gp_codecs[i];
    if (!k) { GP_RET(GP_FILE_NOT_FOUND); return; } /* no encoder with that CLSID */
    char host[4096];
    if (!rt_w_host_path((const uint16_t *)GP(1), host, sizeof(host))) { GP_RET(GP_INVALID_PARAMETER); return; }
#ifdef __APPLE__
    /* EncoderQuality {1D5BE4B5-FA4A-452D-9CDD-5DB35105E7EB}: a LONG 0-100 for JPEG */
    static const uint8_t qtail[8] = { 0x9C, 0xDD, 0x5D, 0xB3, 0x51, 0x05, 0xE7, 0xEB };
    double quality = -1;
    const uint8_t *ep = (const uint8_t *)GP(3);
    if (ep) {
        uint32_t n = rd32((uint64_t)(uintptr_t)ep);
        for (uint32_t i = 0; i < n && i < 64; i++) {
            const uint8_t *p = ep + 8 + 32u * i;
            uint64_t val = rd64((uint64_t)(uintptr_t)p + 24);
            if (rt_guid_is(p, 0x1D5BE4B5u, 0xFA4A, 0x452D, qtail) && val && rd32((uint64_t)(uintptr_t)p + 16) >= 1)
                quality = rd32(val) / 100.0;
        }
    }
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGDataProviderRef dp = CGDataProviderCreateWithData(NULL, im->px, (size_t)im->w * im->h * 4, NULL);
    CGImageRef img = CGImageCreate((size_t)im->w, (size_t)im->h, 8, 32, (size_t)im->w * 4, cs,
                                   kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little, dp, NULL, false, kCGRenderingIntentDefault);
    CGDataProviderRelease(dp);
    CGColorSpaceRelease(cs);
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)host, (CFIndex)strlen(host), false);
    CFStringRef uti = CFStringCreateWithCString(NULL, k->uti, kCFStringEncodingUTF8);
    CGImageDestinationRef dst = url && uti ? CGImageDestinationCreateWithURL(url, uti, 1, NULL) : NULL;
    bool ok = false;
    if (dst && img) {
        CFMutableDictionaryRef opts = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        if (quality >= 0) {
            CFNumberRef q = CFNumberCreate(NULL, kCFNumberDoubleType, &quality);
            CFDictionarySetValue(opts, kCGImageDestinationLossyCompressionQuality, q);
            CFRelease(q);
        }
        CGImageDestinationAddImage(dst, img, opts);
        ok = CGImageDestinationFinalize(dst);
        CFRelease(opts);
    }
    if (dst) CFRelease(dst);
    if (uti) CFRelease(uti);
    if (url) CFRelease(url);
    if (img) CGImageRelease(img);
    if (!ok) g_last_error = errno == EACCES ? 5u : 82u; /* ERROR_ACCESS_DENIED, ERROR_CANNOT_MAKE */
    GP_RET(ok ? GP_OK : GP_WIN32_ERROR);
#else
    (void)host;
    GP_RET(GP_NOT_IMPLEMENTED);
#endif
}

#ifdef __APPLE__
/* ---- drawing into a Graphics' target ---- */
typedef struct {
    CGContextRef cg;
    RtDC *dc; RtBitmap *dib; RtSurf *surf; bool surf_locked;
    RtRect damage;           /* surface pixels to tell AppKit about */
    float dev_scale;         /* user space units -> logical pixels, for pen widths */
} GpTarget;

static void rt_gp_end(GpTarget *t) {
    if (t->cg) CGContextRelease(t->cg);
    t->cg = NULL;
    if (t->dc) {
        if (t->surf && t->surf->hwnd && !rt_rect_empty(t->damage)) rt_dc_damage(t->dc, t->damage);
        if (t->surf_locked) pthread_mutex_unlock(&t->surf->mu);
        rt_dc_dib_end(t->dib);
        rt_gdi_unlock();
        t->dc = NULL;
    }
}
/* `stroke`: GDI+'s default pixel offset puts pixel centers on integer coordinates, so a
   one-pixel line at y = 10 covers row 10; CoreGraphics needs the half-pixel shift for that. */
static bool rt_gp_begin(GpGraphics *g, GpTarget *t, bool stroke) {
    memset(t, 0, sizeof(*t));
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    if (g->img) {
        GpImage *im = g->img;
        t->cg = CGBitmapContextCreate(im->px, (size_t)im->w, (size_t)im->h, 8, (size_t)im->w * 4, cs,
                                      kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
        CGColorSpaceRelease(cs);
        if (!t->cg) return false;
        CGContextTranslateCTM(t->cg, 0, im->h);
        CGContextScaleCTM(t->cg, 1, -1);
    } else {
        rt_gdi_lock();
        RtDC *dc = rt_dc_get(g->hdc);
        if (!dc || !dc->surf) { rt_gdi_unlock(); CGColorSpaceRelease(cs); return false; }
        t->dc = dc;
        t->dib = rt_dc_dib_begin(dc);
        RtSurf *s = dc->surf;
        t->surf = s;
        if (s->hwnd) { pthread_mutex_lock(&s->mu); t->surf_locked = true; }
        bool bottom_up = s->stride < 0;
        void *data = bottom_up ? (void *)(s->px + (ptrdiff_t)(s->h - 1) * s->stride) : (void *)s->px;
        size_t bpr = (size_t)(bottom_up ? -s->stride : s->stride) * 4;
        t->cg = CGBitmapContextCreate(data, (size_t)s->w, (size_t)s->h, 8, bpr, cs, kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little);
        CGColorSpaceRelease(cs);
        if (!t->cg) { rt_gp_end(t); return false; }
        /* bitmap memory starts with the top row for a top-down surface: flip to y down */
        if (!bottom_up) { CGContextTranslateCTM(t->cg, 0, s->h); CGContextScaleCTM(t->cg, 1, -1); }
        const RtRgn *eff = rt_dc_eff(dc);
        t->damage = rt_rgn_bounds(eff);
        if (eff->n == 0) CGContextClipToRect(t->cg, CGRectZero);
        else {
            CGRect *rs = (CGRect *)malloc((size_t)eff->n * sizeof(CGRect));
            if (!rs) { rt_gp_end(t); return false; }
            for (int i = 0; i < eff->n; i++) rs[i] = CGRectMake(eff->r[i].l, eff->r[i].t, eff->r[i].r - eff->r[i].l, eff->r[i].b - eff->r[i].t);
            CGContextClipToRects(t->cg, rs, (size_t)eff->n);
            free(rs);
        }
        CGContextScaleCTM(t->cg, s->scale, s->scale);
        CGContextTranslateCTM(t->cg, dc->org_x + dc->st.vp_org_x - dc->st.win_org_x, dc->org_y + dc->st.vp_org_y - dc->st.win_org_y);
    }
    if (stroke) CGContextTranslateCTM(t->cg, 0.5, 0.5);
    CGContextScaleCTM(t->cg, g->page_scale, g->page_scale);
    CGContextConcatCTM(t->cg, CGAffineTransformMake(g->world[0], g->world[1], g->world[2], g->world[3], g->world[4], g->world[5]));
    double det = fabs((double)g->world[0] * g->world[3] - (double)g->world[1] * g->world[2]);
    t->dev_scale = (float)(g->page_scale * sqrt(det > 0 ? det : 1.0));
    bool aa = g->smoothing == 2 || g->smoothing >= 4;
    CGContextSetShouldAntialias(t->cg, aa);
    CGContextSetShouldSmoothFonts(t->cg, false);
    if (g->comp_mode == 1) CGContextSetBlendMode(t->cg, kCGBlendModeCopy);
    CGInterpolationQuality q = kCGInterpolationHigh;
    if (g->interp == 5) q = kCGInterpolationNone;
    else if (g->interp == 1 || g->interp == 3) q = kCGInterpolationLow;
    CGContextSetInterpolationQuality(t->cg, q);
    return true;
}
static void rt_gp_color(CGContextRef cg, uint32_t argb, bool fill) {
    CGFloat r = ((argb >> 16) & 255) / 255.0, gg = ((argb >> 8) & 255) / 255.0, b = (argb & 255) / 255.0, a = (argb >> 24) / 255.0;
    if (fill) CGContextSetRGBFillColor(cg, r, gg, b, a); else CGContextSetRGBStrokeColor(cg, r, gg, b, a);
}

/* An 8 x 8 hatch tile, fore where the pattern is set. */
static bool rt_gp_hatch_bit(int style, int x, int y) {
    static const uint8_t bayer[8][8] = {
        { 0, 32, 8, 40, 2, 34, 10, 42 }, { 48, 16, 56, 24, 50, 18, 58, 26 }, { 12, 44, 4, 36, 14, 46, 6, 38 },
        { 60, 28, 52, 20, 62, 30, 54, 22 }, { 3, 35, 11, 43, 1, 33, 9, 41 }, { 51, 19, 59, 27, 49, 17, 57, 25 },
        { 15, 47, 7, 39, 13, 45, 5, 37 }, { 63, 31, 55, 23, 61, 29, 53, 21 },
    };
    static const int percent[12] = { 5, 10, 20, 25, 30, 40, 50, 60, 70, 75, 80, 90 };
    switch (style) {
    case 0: return y == 0;                      /* Horizontal */
    case 1: return x == 0;                      /* Vertical */
    case 2: return x == y;                      /* ForwardDiagonal: top-left to bottom-right */
    case 3: return x == 7 - y;                  /* BackwardDiagonal */
    case 4: return x == 0 || y == 0;            /* Cross */
    case 5: return x == y || x == 7 - y;        /* DiagonalCross */
    default: return bayer[y][x] < percent[style - 6] * 64 / 100;
    }
}
static void rt_gp_fill(GpTarget *t, const GpBrush *b, CGPathRef path, bool evenodd) {
    CGContextRef cg = t->cg;
    if (b->kind == 0) {
        rt_gp_color(cg, b->fore, true);
        CGContextAddPath(cg, path);
        if (evenodd) CGContextEOFillPath(cg); else CGContextFillPath(cg);
        return;
    }
    /* hatch: the background, then the foreground pixels of the tile, in device pixels */
    CGContextSaveGState(cg);
    CGContextAddPath(cg, path);
    if (evenodd) CGContextEOClip(cg); else CGContextClip(cg);
    CGRect box = CGContextGetClipBoundingBox(cg);
    rt_gp_color(cg, b->back, true);
    CGContextFillRect(cg, box);
    CGContextConcatCTM(cg, CGAffineTransformInvert(CGContextGetCTM(cg)));
    CGRect dev = CGContextGetClipBoundingBox(cg);
    int sc = t->surf ? t->surf->scale : 1;
    rt_gp_color(cg, b->fore, true);
    CGContextSetShouldAntialias(cg, false);
    int x0 = (int)floor(dev.origin.x / sc) - 1, y0 = (int)floor(dev.origin.y / sc) - 1;
    int x1 = (int)ceil((dev.origin.x + dev.size.width) / sc) + 1, y1 = (int)ceil((dev.origin.y + dev.size.height) / sc) + 1;
    bool flipped = !t->surf || t->surf->stride > 0; /* device y runs up from the bottom row */
    int H = t->surf ? t->surf->h / sc : (t->cg ? (int)CGBitmapContextGetHeight(cg) : 0);
    for (int y = y0; y < y1; y++) {
        int ty = flipped ? H - 1 - y : y; /* the row in Windows' top-down numbering */
        for (int x = x0; x < x1; x++)
            if (rt_gp_hatch_bit(b->hatch, ((x % 8) + 8) % 8, ((ty % 8) + 8) % 8)) CGContextFillRect(cg, CGRectMake(x * sc, y * sc, sc, sc));
    }
    CGContextRestoreGState(cg);
}
/* Pen widths: UnitWorld scales with the transform; other units are fixed device sizes. Zero
   is one device pixel. */
static void rt_gp_stroke(GpTarget *t, const GpPen *p, CGPathRef path) {
    float s = 1.0f;
    rt_gp_unit_scale(p->unit, &s);
    float w;
    if (p->width <= 0) w = 1.0f / t->dev_scale;
    else if (p->unit == 0) w = p->width;
    else w = p->width * s / t->dev_scale;
    CGContextSetLineWidth(t->cg, w);
    rt_gp_color(t->cg, p->color, false);
    CGContextAddPath(t->cg, path);
    CGContextStrokePath(t->cg);
}
static CGPathRef rt_gp_cgpath(const GpPath *p) {
    CGMutablePathRef cp = CGPathCreateMutable();
    for (int i = 0; i < p->n; i++) {
        float x = p->pts[2 * i], y = p->pts[2 * i + 1];
        if ((p->types[i] & 7) == GP_PT_START) CGPathMoveToPoint(cp, NULL, x, y);
        else CGPathAddLineToPoint(cp, NULL, x, y);
        if (p->types[i] & GP_PT_CLOSE) CGPathCloseSubpath(cp);
    }
    return cp;
}
#endif

/* The shapes, each as a CGPath; off macOS drawing fails with NotImplemented. */
typedef enum { GP_SHAPE_LINE, GP_SHAPE_RECT, GP_SHAPE_ELLIPSE } GpShape;
static uint32_t rt_gp_draw_shape(GpGraphics *g, const GpPen *pen, const GpBrush *brush, GpShape shape, float x, float y, float w, float h) {
#ifdef __APPLE__
    GpTarget t;
    if (!rt_gp_begin(g, &t, pen != NULL)) return GP_GENERIC_ERROR;
    CGMutablePathRef cp = CGPathCreateMutable();
    if (shape == GP_SHAPE_LINE) { CGPathMoveToPoint(cp, NULL, x, y); CGPathAddLineToPoint(cp, NULL, w, h); }
    else if (shape == GP_SHAPE_RECT) CGPathAddRect(cp, NULL, CGRectMake(x, y, w, h));
    else CGPathAddEllipseInRect(cp, NULL, CGRectMake(x, y, w, h));
    if (pen) rt_gp_stroke(&t, pen, cp); else rt_gp_fill(&t, brush, cp, false);
    CGPathRelease(cp);
    rt_gp_end(&t);
    return GP_OK;
#else
    (void)g; (void)pen; (void)brush; (void)shape; (void)x; (void)y; (void)w; (void)h;
    return GP_NOT_IMPLEMENTED;
#endif
}
#define GP_PEN(i) GpPen *pen = (GpPen *)rt_gp_check(GA(i), GP_MAGIC_PEN); if (!pen) { GP_RET(GP_INVALID_PARAMETER); return; }
#define GP_BRUSH(i) GpBrush *brush = (GpBrush *)rt_gp_check(GA(i), GP_MAGIC_BRUSH); if (!brush) { GP_RET(GP_INVALID_PARAMETER); return; }
RT_GUI_API(rt_api_gdip_draw_line) {
    GP_GRAPHICS(0); GP_PEN(1);
    GP_RET(rt_gp_draw_shape(g, pen, NULL, GP_SHAPE_LINE, rt_gp_f(c, 2), rt_gp_f(c, 3), rt_gp_f(c, 4), rt_gp_f(c, 5)));
}
RT_GUI_API(rt_api_gdip_draw_line_i) {
    GP_GRAPHICS(0); GP_PEN(1);
    GP_RET(rt_gp_draw_shape(g, pen, NULL, GP_SHAPE_LINE, (float)GI(2), (float)GI(3), (float)GI(4), (float)GI(5)));
}
RT_GUI_API(rt_api_gdip_draw_rectangle_i) {
    GP_GRAPHICS(0); GP_PEN(1);
    if (GI(4) < 0 || GI(5) < 0) { GP_RET(GP_INVALID_PARAMETER); return; }
    GP_RET(rt_gp_draw_shape(g, pen, NULL, GP_SHAPE_RECT, (float)GI(2), (float)GI(3), (float)GI(4), (float)GI(5)));
}
RT_GUI_API(rt_api_gdip_fill_rectangle_i) {
    GP_GRAPHICS(0); GP_BRUSH(1);
    if (GI(4) < 0 || GI(5) < 0) { GP_RET(GP_INVALID_PARAMETER); return; }
    GP_RET(rt_gp_draw_shape(g, NULL, brush, GP_SHAPE_RECT, (float)GI(2), (float)GI(3), (float)GI(4), (float)GI(5)));
}
RT_GUI_API(rt_api_gdip_fill_ellipse_i) {
    GP_GRAPHICS(0); GP_BRUSH(1);
    GP_RET(rt_gp_draw_shape(g, NULL, brush, GP_SHAPE_ELLIPSE, (float)GI(2), (float)GI(3), (float)GI(4), (float)GI(5)));
}
static uint32_t rt_gp_path_op(GpGraphics *g, const GpPen *pen, const GpBrush *brush, const GpPath *p) {
#ifdef __APPLE__
    GpTarget t;
    if (!rt_gp_begin(g, &t, pen != NULL)) return GP_GENERIC_ERROR;
    CGPathRef cp = rt_gp_cgpath(p);
    if (pen) rt_gp_stroke(&t, pen, cp); else rt_gp_fill(&t, brush, cp, p->fill_mode == 0);
    CGPathRelease(cp);
    rt_gp_end(&t);
    return GP_OK;
#else
    (void)g; (void)pen; (void)brush; (void)p;
    return GP_NOT_IMPLEMENTED;
#endif
}
RT_GUI_API(rt_api_gdip_draw_path) {
    GP_GRAPHICS(0); GP_PEN(1);
    GpPath *p = (GpPath *)rt_gp_check(GA(2), GP_MAGIC_PATH);
    GP_RET(p ? rt_gp_path_op(g, pen, NULL, p) : GP_INVALID_PARAMETER);
}
RT_GUI_API(rt_api_gdip_fill_path) {
    GP_GRAPHICS(0); GP_BRUSH(1);
    GpPath *p = (GpPath *)rt_gp_check(GA(2), GP_MAGIC_PATH);
    GP_RET(p ? rt_gp_path_op(g, NULL, brush, p) : GP_INVALID_PARAMETER);
}

/* DrawImage: source rectangle in image pixels onto the destination rectangle in world units. */
static uint32_t rt_gp_draw_image(GpGraphics *g, GpImage *im, float dx, float dy, float dw, float dh, float sx, float sy, float sw, float sh) {
    if (sw == 0 || sh == 0 || dw == 0 || dh == 0) return GP_OK;
#ifdef __APPLE__
    bool fx = (sw < 0) != (dw < 0), fy = (sh < 0) != (dh < 0);
    if (sw < 0) { sx += sw; sw = -sw; }
    if (sh < 0) { sy += sh; sh = -sh; }
    if (dw < 0) { dx += dw; dw = -dw; }
    if (dh < 0) { dy += dh; dh = -dh; }
    uint32_t *px = im->px;
    bool copied = g->img == im; /* drawing an image into itself reads a copy */
    if (copied) {
        px = (uint32_t *)malloc((size_t)im->w * im->h * 4);
        if (!px) return GP_OUT_OF_MEMORY;
        memcpy(px, im->px, (size_t)im->w * im->h * 4);
    }
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGDataProviderRef dp = CGDataProviderCreateWithData(NULL, px, (size_t)im->w * im->h * 4, NULL);
    CGImageRef full = CGImageCreate((size_t)im->w, (size_t)im->h, 8, 32, (size_t)im->w * 4, cs,
                                    kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little, dp, NULL, false, kCGRenderingIntentDefault);
    CGDataProviderRelease(dp);
    CGColorSpaceRelease(cs);
    CGImageRef part = full ? CGImageCreateWithImageInRect(full, CGRectMake(sx, sy, sw, sh)) : NULL;
    uint32_t st = GP_GENERIC_ERROR;
    GpTarget t;
    if (part && rt_gp_begin(g, &t, false)) {
        CGContextRef cg = t.cg;
        CGContextSaveGState(cg);
        /* the image is upright in a y-up space: flip around the destination rectangle */
        CGContextTranslateCTM(cg, fx ? dx + dw : dx, fy ? dy : dy + dh);
        CGContextScaleCTM(cg, fx ? -1 : 1, fy ? 1 : -1);
        CGContextDrawImage(cg, CGRectMake(0, 0, dw, dh), part);
        CGContextRestoreGState(cg);
        rt_gp_end(&t);
        st = GP_OK;
    }
    if (part) CGImageRelease(part);
    if (full) CGImageRelease(full);
    if (copied) free(px);
    return st;
#else
    (void)g; (void)im; (void)dx; (void)dy; (void)sx; (void)sy;
    return GP_NOT_IMPLEMENTED;
#endif
}
RT_GUI_API(rt_api_gdip_draw_image_i) {
    /* (graphics, image, INT x, INT y): at its physical size, so its DPI against 96 */
    GP_GRAPHICS(0);
    GpImage *im = (GpImage *)rt_gp_check(GA(1), GP_MAGIC_IMAGE);
    if (!im) { GP_RET(GP_INVALID_PARAMETER); return; }
    float w = (float)im->w * 96.0f / im->dpi_x / g->page_scale, h = (float)im->h * 96.0f / im->dpi_y / g->page_scale;
    GP_RET(rt_gp_draw_image(g, im, (float)GI(2), (float)GI(3), w, h, 0, 0, (float)im->w, (float)im->h));
}
static uint32_t rt_gp_draw_image_rr(CpuState *c, bool ints) {
    /* (graphics, image, dst x, y, w, h, src x, y, w, h, Unit srcUnit, attrs, abort callback, data) */
    GpGraphics *g = (GpGraphics *)rt_gp_check(GA(0), GP_MAGIC_GRAPHICS);
    GpImage *im = (GpImage *)rt_gp_check(GA(1), GP_MAGIC_IMAGE);
    if (!g || !im || (GA(11) && !rt_gp_check(GA(11), GP_MAGIC_ATTRS))) return GP_INVALID_PARAMETER;
    if (g->got_dc) return GP_OBJECT_BUSY;
    /* shortcut: source rectangles in UnitPixel only; convert the other units when an app uses them */
    if (GU(10) != 2) return GP_NOT_IMPLEMENTED;
    float v[8];
    for (int i = 0; i < 8; i++) v[i] = ints ? (float)GI(2 + i) : rt_gp_f(c, 2 + i);
    return rt_gp_draw_image(g, im, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
}
RT_GUI_API(rt_api_gdip_draw_image_rect_rect_i) { GP_RET(rt_gp_draw_image_rr(c, true)); }
RT_GUI_API(rt_api_gdip_draw_image_rect_rect) { GP_RET(rt_gp_draw_image_rr(c, false)); }

RT_GUI_API(rt_api_gdip_draw_string) {
    /* (graphics, const WCHAR *text, INT length, const GpFont *font, const RectF *layout,
        const GpStringFormat *format, const GpBrush *brush) */
    GP_GRAPHICS(0);
    const uint16_t *s = (const uint16_t *)GP(1);
    GpFont *font = (GpFont *)rt_gp_check(GA(3), GP_MAGIC_FONT);
    const GpRectF *rc = (const GpRectF *)GP(4);
    GpStringFormat *fmt = GA(5) ? (GpStringFormat *)rt_gp_check(GA(5), GP_MAGIC_FORMAT) : NULL;
    GpBrush *brush = (GpBrush *)rt_gp_check(GA(6), GP_MAGIC_BRUSH);
    if (!s || !font || !rc || !brush || (GA(5) && !fmt)) { GP_RET(GP_INVALID_PARAMETER); return; }
    int n = rt_gp_strlen(s, GI(2));
#ifdef __APPLE__
    GpLayout L;
    rt_gp_layout(s, n, font, rc, fmt, &L);
    GpTarget t;
    if (!rt_gp_begin(g, &t, false)) { free(L.lines); GP_RET(GP_GENERIC_ERROR); return; }
    CGContextRef cg = t.cg;
    if (!(fmt && (fmt->flags & 0x4000)) && rc->w > 0 && rc->h > 0) CGContextClipToRect(cg, CGRectMake(rc->x, rc->y, rc->w, rc->h));
    CGContextSetShouldAntialias(cg, g->text_hint != 1 && g->text_hint != 2);
    rt_gp_color(cg, brush->fore, true);
    CGContextSetTextMatrix(cg, CGAffineTransformMakeScale(1.0, -1.0));
    RtFontObj *f = font->f;
    for (int k = 0; k < L.nlines; k++) {
        GpLine *ln = &L.lines[k];
        float x = ln->x, base = ln->y + L.ascent;
        int end = ln->start + ln->len;
        for (int i = ln->start; i <= end;) {
            uint32_t ch;
            int used = 1;
            if (i < end) ch = rt_w_next(s, end, i, &used);
            else if (ln->ellipsis) ch = 0x2026;
            else break;
            RtGlyphEnt ge = rt_font_glyph(f, ch);
            if (ge.glyph && ch >= 0x20) {
                CTFontRef fnt = ge.font >= 0 ? f->fallback[ge.font] : f->ct;
                CGGlyph gl = ge.glyph;
                CGPoint p = CGPointMake(x, -base); /* text space, which the text matrix flips */
                CTFontDrawGlyphs(fnt, &gl, &p, 1, cg);
            }
            x += ch == '\t' ? (float)rt_font_glyph(f, ' ').adv * 4.0f : (float)ge.adv;
            i += used;
            if (i > end) break;
        }
        if (font->style & 12) {
            /* underline and strikeout */
            float th = fmaxf(1.0f, (float)CTFontGetUnderlineThickness(f->ct));
            if (font->style & 4) CGContextFillRect(cg, CGRectMake(ln->x, base - (float)CTFontGetUnderlinePosition(f->ct) - th / 2, ln->w, th));
            if (font->style & 8) CGContextFillRect(cg, CGRectMake(ln->x, base - L.ascent * 0.3f - th / 2, ln->w, th));
        }
    }
    rt_gp_end(&t);
    free(L.lines);
    GP_RET(GP_OK);
#else
    (void)g; (void)n;
    GP_RET(GP_NOT_IMPLEMENTED);
#endif
}
