/* ============================ GDI text: fonts, metrics, drawing ============================
   A LOGFONT resolves to a CoreText font at the requested em size in logical pixels. Windows
   face names map to fonts macOS ships (Courier New, Arial, Tahoma, Verdana, Times New Roman
   are on every Mac; Consolas and Lucida Console become Menlo, Segoe UI and the dialog fonts
   become the system font or Tahoma). Character advances are rounded to whole logical pixels,
   as raster GDI text is, and text is laid out glyph by glyph on those advances, so
   GetTextExtentPoint and ExtTextOut agree. Glyphs are rendered with gray antialiasing at the
   surface's scale and blended in the text color.
   shortcut: no shaping (Arabic joining, Indic reordering) and no bidi reordering; characters
   map to glyphs one to one, with CoreText's font fallback. Upgrade with CTLine layout when an
   app needs complex scripts.
   Off macOS (the Linux verification build) fonts have fixed synthetic metrics and draw no
   glyphs. */

typedef struct RtGlyphEnt { uint32_t ch; uint16_t glyph; int8_t font; int16_t adv; bool used; } RtGlyphEnt;
#define RT_GLYPH_CACHE 1024

typedef struct RtFontObj {
    uint8_t lf[92];        /* LOGFONTW */
    int em;                /* em size in device units (logical pixels) */
    int ascent, descent, int_leading, ext_leading, ave_w, max_w, height;
    int weight;
    bool italic, underline, strike, fixed;
    int charset;
    int pitch_family;
    uint16_t face[32];
    int escapement;
#ifdef __APPLE__
    CTFontRef ct;          /* at size em */
    CTFontRef fallback[8];
    int nfallback;
#endif
    RtGlyphEnt cache[RT_GLYPH_CACHE];
    pthread_mutex_t mu;
} RtFontObj;

static void rt_font_free(RtFontObj *f) {
    if (!f) return;
#ifdef __APPLE__
    if (f->ct) CFRelease(f->ct);
    for (int i = 0; i < f->nfallback; i++) CFRelease(f->fallback[i]);
#endif
    pthread_mutex_destroy(&f->mu);
    free(f);
}

static bool rt_face_is(const uint16_t *face, const char *name) {
    size_t i = 0;
    for (; name[i]; i++) {
        uint16_t a = face[i], b = (uint16_t)(unsigned char)name[i];
        if (a >= 'a' && a <= 'z') a -= 32;
        if (b >= 'a' && b <= 'z') b -= 32;
        if (a != b) return false;
    }
    return face[i] == 0;
}

#ifdef __APPLE__
/* The macOS font for a Windows face name, or NULL for the system font. */
static const char *rt_font_mac_name(const RtFontObj *f, bool *system_font) {
    const uint16_t *face = f->face;
    *system_font = false;
    static const struct { const char *win, *mac; } map[] = {
        { "Courier New", "Courier New" }, { "Courier", "Courier" }, { "Consolas", "Menlo" },
        { "Lucida Console", "Menlo" }, { "Lucida Sans Typewriter", "Menlo" }, { "Fixedsys", "Menlo" },
        { "Terminal", "Menlo" }, { "Cascadia Mono", "Menlo" }, { "Cascadia Code", "Menlo" },
        { "DejaVu Sans Mono", "Menlo" }, { "Source Code Pro", "Menlo" },
        { "Arial", "Arial" }, { "Helvetica", "Helvetica" }, { "Verdana", "Verdana" }, { "Tahoma", "Tahoma" },
        { "Times New Roman", "Times New Roman" }, { "Times", "Times" }, { "Georgia", "Georgia" },
        { "Trebuchet MS", "Trebuchet MS" }, { "Comic Sans MS", "Comic Sans MS" }, { "Impact", "Impact" },
        { "MS Shell Dlg", "Tahoma" }, { "MS Shell Dlg 2", "Tahoma" }, { "MS Sans Serif", "Tahoma" },
        { "Microsoft Sans Serif", "Tahoma" }, { "Arial Unicode MS", "Arial Unicode MS" },
        { "Calibri", "Helvetica Neue" }, { "Cambria", "Times New Roman" }, { "Wingdings", "Wingdings" },
        { "Symbol", "Symbol" }, { "Webdings", "Webdings" }, { "Marlett", "Menlo" },
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) if (rt_face_is(face, map[i].win)) return map[i].mac;
    if (rt_face_is(face, "Segoe UI") || rt_face_is(face, "System") || rt_face_is(face, "Segoe UI Variable")) { *system_font = true; return NULL; }
    if (face[0]) return NULL; /* try the face name itself */
    int fam = f->pitch_family & 0xF0, pitch = f->pitch_family & 3;
    if (pitch == 1 || fam == 0x30) return "Courier New";     /* FIXED_PITCH, FF_MODERN */
    if (fam == 0x10) return "Times New Roman";               /* FF_ROMAN */
    if (fam == 0x20) return "Arial";                         /* FF_SWISS */
    if (fam == 0x40) return "Comic Sans MS";                 /* FF_SCRIPT */
    *system_font = true;
    return NULL;
}

static CTFontRef rt_font_ct_at(const RtFontObj *f, double size) {
    bool sys = false;
    const char *mac = rt_font_mac_name(f, &sys);
    CTFontRef base = NULL;
    if (sys) {
        base = CTFontCreateUIFontForLanguage(kCTFontUIFontSystem, size, NULL);
    } else {
        CFStringRef name;
        if (mac) name = CFStringCreateWithCString(NULL, mac, kCFStringEncodingUTF8);
        else name = CFStringCreateWithCharacters(NULL, (const UniChar *)f->face, (CFIndex)rt_wcslen16(f->face));
        base = CTFontCreateWithName(name, size, NULL);
        /* An unknown name gives some other font: then use the system font, as Windows falls
           back to a default face. */
        if (base && !mac) {
            CFStringRef fam = CTFontCopyFamilyName(base);
            bool same = fam && CFStringCompare(fam, name, kCFCompareCaseInsensitive) == kCFCompareEqualTo;
            if (fam) CFRelease(fam);
            if (!same) { CFRelease(base); base = CTFontCreateUIFontForLanguage(kCTFontUIFontSystem, size, NULL); }
        }
        CFRelease(name);
    }
    if (!base) base = CTFontCreateWithName(CFSTR("Helvetica"), size, NULL);
    CTFontSymbolicTraits want = 0;
    if (f->weight >= 600) want |= kCTFontTraitBold;
    if (f->italic) want |= kCTFontTraitItalic;
    if (want) {
        CTFontRef t = CTFontCreateCopyWithSymbolicTraits(base, size, NULL, want, want);
        if (t) { CFRelease(base); base = t; }
    }
    return base;
}
#endif

#ifndef __APPLE__
/* Without CoreText (headless Linux builds) fonts get fixed metrics: monospaced faces the
   Courier advance, proportional ones Helvetica's widths, which Arial shares.
   shortcut: no glyph shapes and no fonts beyond these two widths; enough for layout tests,
   upgrade with FreeType if a non-Mac build ever has to draw text. */
static bool rt_font_fallback_fixed(const RtFontObj *f) {
    static const char *mono[] = { "Courier", "Courier New", "Consolas", "Lucida Console", "Lucida Sans Typewriter",
                                  "Fixedsys", "Terminal", "Menlo", "Monaco", "Cascadia Mono", "Cascadia Code",
                                  "DejaVu Sans Mono", "Source Code Pro" };
    for (size_t i = 0; i < sizeof mono / sizeof mono[0]; i++)
        if (rt_face_is(f->face, mono[i])) return true;
    return (f->pitch_family & 3) == 1 /* FIXED_PITCH */ || (f->pitch_family & 0xF0) == 0x30 /* FF_MODERN */;
}
static int rt_font_fallback_adv(const RtFontObj *f, uint32_t ch) {
    /* Helvetica advance widths of U+0020..U+007E in 1/1000 em */
    static const uint16_t helv[95] = {
        278, 278, 355, 556, 556, 889, 667, 191, 333, 333, 389, 584, 278, 333, 278, 278, 556, 556, 556, 556,
        556, 556, 556, 556, 556, 556, 278, 278, 584, 584, 584, 556, 1015, 667, 667, 722, 722, 667, 611, 778,
        722, 278, 500, 667, 556, 833, 722, 778, 667, 778, 722, 667, 611, 722, 667, 944, 667, 667, 611, 278,
        278, 278, 469, 556, 333, 556, 556, 500, 556, 556, 278, 556, 556, 222, 222, 500, 222, 833, 556, 556,
        556, 556, 333, 500, 278, 556, 500, 722, 500, 500, 500, 334, 260, 334, 584,
    };
    int units = ch >= 0x20 && ch <= 0x7E ? helv[ch - 0x20] : ch >= 0x2E80 ? 1000 : 556;
    return (units * f->em + 500) / 1000 + (f->weight >= 600 ? 1 : 0);
}
#endif

/* Resolve the LOGFONT into metrics. */
static void rt_font_resolve(RtFontObj *f) {
    int32_t h, w, esc, weight;
    memcpy(&h, f->lf, 4); memcpy(&w, f->lf + 4, 4); memcpy(&esc, f->lf + 8, 4); memcpy(&weight, f->lf + 16, 4);
    f->italic = f->lf[20] != 0; f->underline = f->lf[21] != 0; f->strike = f->lf[22] != 0;
    f->charset = f->lf[23];
    f->pitch_family = f->lf[27];
    f->weight = weight ? weight : 400;
    f->escapement = esc;
    memcpy(f->face, f->lf + 28, 64);
    f->face[31] = 0;
    pthread_mutex_init(&f->mu, NULL);
#ifdef __APPLE__
    /* A positive height is the cell height (ascent + descent), a negative one the em size. */
    double em;
    if (h < 0) em = -h;
    else {
        int cell = h ? h : 16;
        CTFontRef probe = rt_font_ct_at(f, 100.0);
        double a = CTFontGetAscent(probe), d = CTFontGetDescent(probe);
        CFRelease(probe);
        em = cell * 100.0 / (a + d > 0 ? a + d : 120.0);
    }
    if (em < 1) em = 1;
    f->ct = rt_font_ct_at(f, em);
    f->em = (int)lround(em);
    double asc = CTFontGetAscent(f->ct), desc = CTFontGetDescent(f->ct), lead = CTFontGetLeading(f->ct);
    f->ascent = (int)ceil(asc - 0.01);
    f->descent = (int)ceil(desc - 0.01);
    f->height = f->ascent + f->descent;
    f->int_leading = RT_MAX(0, f->height - f->em);
    f->ext_leading = (int)lround(lead);
    CTFontSymbolicTraits tr = CTFontGetSymbolicTraits(f->ct);
    f->fixed = (tr & kCTFontTraitMonoSpace) != 0;
    /* Average width: the OS/2 xAvgCharWidth when the font has it, as Windows reports. */
    int ave = 0;
    CFDataRef os2 = CTFontCopyTable(f->ct, kCTFontTableOS2, kCTFontTableOptionNoOptions);
    if (os2 && CFDataGetLength(os2) >= 4) {
        const uint8_t *p = CFDataGetBytePtr(os2);
        int16_t xavg = (int16_t)((p[2] << 8) | p[3]);
        ave = (int)lround(xavg * em / CTFontGetUnitsPerEm(f->ct));
    }
    if (os2) CFRelease(os2);
    UniChar xch = 'x';
    CGGlyph xg = 0;
    CTFontGetGlyphsForCharacters(f->ct, &xch, &xg, 1);
    CGSize adv;
    CTFontGetAdvancesForGlyphs(f->ct, kCTFontOrientationHorizontal, &xg, &adv, 1);
    if (f->fixed || ave <= 0) ave = (int)lround(adv.width);
    if (w > 0 && ave > 0) {
        /* A requested average width: scale the font horizontally by recreating it with a matrix. */
        CGAffineTransform m = CGAffineTransformMakeScale((double)w / ave, 1.0);
        CTFontRef sc = CTFontCreateCopyWithAttributes(f->ct, em, &m, NULL);
        if (sc) { CFRelease(f->ct); f->ct = sc; ave = w; }
    }
    f->ave_w = RT_MAX(1, ave);
    CGRect bb = CTFontGetBoundingBox(f->ct);
    f->max_w = RT_MAX(f->ave_w, (int)ceil(bb.size.width));
    if (f->fixed) f->max_w = f->ave_w;
#else
    int em = h < 0 ? -h : (h ? (h * 4 + 2) / 5 : 13);
    if (em < 1) em = 1;
    f->em = em;
    f->ascent = (em * 4 + 2) / 5 + 1;
    f->descent = em / 4 + 1;
    f->height = f->ascent + f->descent;
    f->int_leading = RT_MAX(0, f->height - em);
    f->ext_leading = 0;
    f->fixed = rt_font_fallback_fixed(f);
    /* Courier's advance is 0.6 em; Arial's tmAveCharWidth is about 0.44 em */
    f->ave_w = w > 0 ? w : RT_MAX(1, f->fixed ? (em * 3 + 2) / 5 : (em * 44 + 50) / 100);
    if (w <= 0 && f->weight >= 600) f->ave_w += 1; /* Windows' simulated bold: one pixel wider */
    f->max_w = f->fixed ? f->ave_w : RT_MAX(f->ave_w, rt_font_fallback_adv(f, 0x40));
#endif
}

static uint64_t rt_font_create(const uint8_t *lfw) {
    RtFontObj *f = (RtFontObj *)rt_gui_xalloc(sizeof(RtFontObj));
    memcpy(f->lf, lfw, 92);
    rt_font_resolve(f);
    rt_gdi_lock();
    RtGdiObj *o;
    uint64_t h = rt_gdi_alloc(RT_GO_FONT, &o);
    if (!o) { rt_gdi_unlock(); rt_font_free(f); return 0; }
    o->font = f;
    rt_gdi_unlock();
    return h;
}
/* LOGFONTA -> LOGFONTW (the face name is UTF-8 here, the ANSI code page). */
static void rt_logfont_a2w(const uint8_t *lfa, uint8_t *lfw) {
    memset(lfw, 0, 92);
    memcpy(lfw, lfa, 28);
    char face[33]; memcpy(face, lfa + 28, 32); face[32] = 0;
    uint16_t wface[32];
    size_t n = rt_utf8_to_utf16_n(face, (int)strnlen(face, 32), wface, 31);
    if (n > 31) n = 31;
    wface[n] = 0;
    memcpy(lfw + 28, wface, (n + 1) * 2);
}
static void rt_logfont_w2a(const uint8_t *lfw, uint8_t *lfa) {
    memset(lfa, 0, 60);
    memcpy(lfa, lfw, 28);
    uint16_t face[32]; memcpy(face, lfw + 28, 64); face[31] = 0;
    rt_gui_copy_a((char *)lfa + 28, 32, face);
}

/* Stock fonts: SYSTEM_FONT, DEFAULT_GUI_FONT and the fixed ones. */
/* Guarded by the GDI lock, which font creation takes too: a lock of its own deadlocked with a
   thread that held the GDI lock (CreateCompatibleDC) and asked for a stock font. */
static uint64_t g_font_stock[8];
static uint64_t rt_font_make(int height, int weight, int pitch_family, const char *face) {
    uint8_t lf[92]; memset(lf, 0, sizeof(lf));
    int32_t h = height;
    memcpy(lf, &h, 4);
    memcpy(lf + 16, &weight, 4);
    lf[23] = 1; /* DEFAULT_CHARSET */
    lf[27] = (uint8_t)pitch_family;
    for (int i = 0; face[i] && i < 31; i++) { uint16_t ch = (uint16_t)(unsigned char)face[i]; memcpy(lf + 28 + 2 * i, &ch, 2); }
    return rt_font_create(lf);
}
static uint64_t rt_font_stock(int which) {
    if (which < 10 || which > 17) return 0;
    int k = which - 10;
    rt_gdi_lock();
    if (!g_font_stock[k]) {
        uint64_t h;
        switch (which) {
        case 10: case 11: case 16: h = rt_font_make(16, 400, 1 | 0x30, "Courier New"); break; /* OEM_FIXED, ANSI_FIXED, SYSTEM_FIXED */
        case 12: h = rt_font_make(16, 400, 2 | 0x20, "MS Sans Serif"); break;                   /* ANSI_VAR_FONT */
        case 13: h = rt_font_make(16, 700, 2 | 0x20, "System"); break;                          /* SYSTEM_FONT */
        case 14: h = rt_font_make(16, 400, 2 | 0x20, "System"); break;                          /* DEVICE_DEFAULT_FONT */
        default: h = rt_font_make(-11, 400, 2 | 0x20, "MS Shell Dlg"); break;                   /* DEFAULT_GUI_FONT */
        }
        RtGdiObj *o = rt_gdi_get(h, RT_GO_FONT);
        if (o) o->stock = true;
        g_font_stock[k] = h;
    }
    uint64_t r = g_font_stock[k];
    rt_gdi_unlock();
    return r;
}

static RtFontObj *rt_dc_font(RtDC *dc) {
    RtGdiObj *o = rt_gdi_get(dc->st.font, RT_GO_FONT);
    if (!o) o = rt_gdi_get(rt_font_stock(13), RT_GO_FONT);
    return o ? o->font : NULL;
}

/* ---- glyphs ---- */
/* Glyph, font index (-1 primary) and rounded advance for code point `ch`. */
static RtGlyphEnt rt_font_glyph(RtFontObj *f, uint32_t ch) {
    pthread_mutex_lock(&f->mu);
    RtGlyphEnt *e = &f->cache[(ch * 2654435761u) % RT_GLYPH_CACHE];
    if (e->used && e->ch == ch) { RtGlyphEnt r = *e; pthread_mutex_unlock(&f->mu); return r; }
    RtGlyphEnt r; memset(&r, 0, sizeof(r));
    r.ch = ch; r.used = true; r.font = -1;
#ifdef __APPLE__
    UniChar u[2]; int nu = 1;
    if (ch >= 0x10000) { u[0] = (UniChar)(0xD800 + ((ch - 0x10000) >> 10)); u[1] = (UniChar)(0xDC00 + ((ch - 0x10000) & 0x3FF)); nu = 2; }
    else u[0] = (UniChar)ch;
    CGGlyph g[2] = { 0, 0 };
    CTFontRef use = f->ct;
    if (!CTFontGetGlyphsForCharacters(f->ct, u, g, nu) || !g[0]) {
        CFStringRef s = CFStringCreateWithCharacters(NULL, u, nu);
        CTFontRef fb = CTFontCreateForString(f->ct, s, CFRangeMake(0, nu));
        CFRelease(s);
        if (fb) {
            int idx = -1;
            CFStringRef fbn = CTFontCopyPostScriptName(fb);
            for (int i = 0; i < f->nfallback && idx < 0; i++) {
                CFStringRef n2 = CTFontCopyPostScriptName(f->fallback[i]);
                if (n2 && fbn && CFEqual(n2, fbn)) idx = i;
                if (n2) CFRelease(n2);
            }
            if (fbn) CFRelease(fbn);
            if (idx < 0 && f->nfallback < 8) { idx = f->nfallback++; f->fallback[idx] = fb; }
            else CFRelease(fb);
            if (idx >= 0 && CTFontGetGlyphsForCharacters(f->fallback[idx], u, g, nu) && g[0]) { use = f->fallback[idx]; r.font = (int8_t)idx; }
        }
    }
    r.glyph = g[0];
    CGSize adv = { 0, 0 };
    CTFontGetAdvancesForGlyphs(use, kCTFontOrientationHorizontal, &r.glyph, &adv, 1);
    r.adv = (int16_t)lround(adv.width);
    if (f->fixed && r.font == -1 && ch >= 0x20) r.adv = (int16_t)f->ave_w;
#else
    r.glyph = (uint16_t)ch;
    r.adv = (int16_t)(f->fixed ? f->ave_w : rt_font_fallback_adv(f, ch));
#endif
    if (ch < 0x20 && ch != '\t') r.adv = 0;
    *e = r;
    pthread_mutex_unlock(&f->mu);
    return r;
}

/* Decode UTF-16 at s[i]: the code point and how many units it used. */
static inline uint32_t rt_w_next(const uint16_t *s, int n, int i, int *used) {
    uint32_t c = s[i];
    if (c >= 0xD800 && c < 0xDC00 && i + 1 < n && s[i + 1] >= 0xDC00 && s[i + 1] < 0xE000) {
        *used = 2;
        return 0x10000u + ((c - 0xD800u) << 10) + (s[i + 1] - 0xDC00u);
    }
    *used = 1;
    return c;
}

/* Advances (logical pixels) of each UTF-16 unit of s; the second unit of a pair gets 0.
   Returns the total width. char_extra is SetTextCharacterExtra. */
static int rt_text_advances(RtFontObj *f, const uint16_t *s, int n, int char_extra, int *adv) {
    int total = 0;
    for (int i = 0; i < n;) {
        int used;
        uint32_t ch = rt_w_next(s, n, i, &used);
        int a = rt_font_glyph(f, ch).adv + char_extra;
        if (adv) { adv[i] = a; if (used == 2) adv[i + 1] = 0; }
        total += a;
        i += used;
    }
    return total;
}

/* ---- drawing glyph runs ----
   Render glyphs of `s` (n units) with the given advances (device units) starting at pen
   position (x, baseline y) in device units, clipped to the DC and to `clip` (device units) if
   given, blended in the DC's text color. */
static void rt_text_draw_run(RtDC *dc, RtFontObj *f, const uint16_t *s, int n, const int *adv, int32_t x, int32_t y, const RtRect *clip, bool glyph_index) {
    if (!dc->surf || n <= 0) return;
    int sc = dc->surf->scale;
    int total = 0;
    for (int i = 0; i < n; i++) total += adv[i];
    /* The run box in device units, with room for overhangs. */
    int pad = f->em / 2 + 2;
    RtRect box = rt_rect(x - pad, y - f->ascent - 2, x + RT_MAX(total, 0) + pad, y + f->descent + 2);
    if (total < 0) box.l = x + total - pad;
    if (clip) box = rt_rect_isect(box, *clip);
    if (rt_rect_empty(box)) return;
    RtRect bpx = rt_dc_dev_to_px(dc, box);
    const RtRgn *eff = rt_dc_eff(dc);
    if (!rt_rgn_hits_rect(eff, bpx)) return;
    bpx = rt_rect_isect(bpx, rt_rgn_bounds(eff));
    if (rt_rect_empty(bpx)) return;
    int bw = bpx.r - bpx.l, bh = bpx.b - bpx.t;
    uint8_t *mask = (uint8_t *)calloc((size_t)bw * (size_t)bh, 1);
    if (!mask) return;
#ifdef __APPLE__
    CGColorSpaceRef gray = CGColorSpaceCreateDeviceGray();
    CGContextRef cg = CGBitmapContextCreate(mask, (size_t)bw, (size_t)bh, 8, (size_t)bw, gray, (CGBitmapInfo)kCGImageAlphaNone);
    CGColorSpaceRelease(gray);
    if (cg) {
        CGContextSetGrayFillColor(cg, 1.0, 1.0);
        CGContextSetShouldAntialias(cg, true);
        CGContextSetShouldSmoothFonts(cg, false);
        /* CG's origin is the bottom-left of the mask; surface y grows down. */
        CGContextTranslateCTM(cg, -bpx.l, bh + bpx.t);
        CGContextScaleCTM(cg, sc, -sc);
        /* Now user space is surface pixels / scale, i.e. device units + DC origin, y down
           mirrored. Draw each glyph with a text matrix flipped back upright. */
        CGContextSetTextMatrix(cg, CGAffineTransformMakeScale(1.0, -1.0));
        double pen = x + dc->org_x;
        double base = y + dc->org_y;
        double ang = f->escapement ? -f->escapement * M_PI / 1800.0 : 0.0;
        double ca = cos(ang), sa = sin(ang);
        for (int i = 0; i < n;) {
            int used = 1;
            uint32_t ch = glyph_index ? s[i] : rt_w_next(s, n, i, &used);
            RtGlyphEnt ge = rt_font_glyph(f, ch);
            CTFontRef fnt = ge.font >= 0 ? f->fallback[ge.font] : f->ct;
            if (ge.glyph && ch >= 0x20) {
                CGGlyph g = ge.glyph;
                double off = pen - (x + dc->org_x);
                CGPoint p = CGPointMake(x + dc->org_x + off * ca, base - off * sa);
                if (ang != 0.0) {
                    CGContextSaveGState(cg);
                    CGContextTranslateCTM(cg, p.x, p.y);
                    CGContextRotateCTM(cg, ang);
                    CGPoint o = CGPointMake(0, 0);
                    CTFontDrawGlyphs(fnt, &g, &o, 1, cg);
                    CGContextRestoreGState(cg);
                } else {
                    /* glyph positions are in text space, which the text matrix flips */
                    CGPoint tp = CGPointMake(p.x, -p.y);
                    CTFontDrawGlyphs(fnt, &g, &tp, 1, cg);
                }
            }
            for (int k = 0; k < used; k++) pen += adv[i + k];
            i += used;
        }
        CGContextRelease(cg);
    }
#else
    (void)glyph_index; (void)sc; (void)s;
#endif
    uint32_t tc = rt_cr_to_px(dc->st.text_color);
    RtSurf *surf = dc->surf;
    bool locked = surf->hwnd != 0;
    if (locked) pthread_mutex_lock(&surf->mu);
    bool mono = rt_dc_is_mono(dc);
    for (int k = 0; k < eff->n; k++) {
        RtRect r = rt_rect_isect(bpx, eff->r[k]);
        if (rt_rect_empty(r)) continue;
        for (int yy = r.t; yy < r.b; yy++) {
            uint32_t *row = rt_surf_row(surf, yy);
            const uint8_t *mr = mask + (size_t)(yy - bpx.t) * bw;
            for (int xx = r.l; xx < r.r; xx++) {
                uint32_t a = mr[xx - bpx.l];
                if (!a) continue;
                if (mono) { if (a >= 128) row[xx] = tc ? 0xFFFFFFu : 0; continue; }
                if (a >= 250) { row[xx] = tc; continue; }
                uint32_t d = row[xx], o = 0;
                for (int sh = 0; sh < 24; sh += 8) {
                    uint32_t cs = (tc >> sh) & 255u, cd = (d >> sh) & 255u;
                    o |= ((cs * a + cd * (255u - a) + 127u) / 255u) << sh;
                }
                row[xx] = o;
            }
        }
        rt_dc_damage(dc, r);
    }
    if (locked) pthread_mutex_unlock(&surf->mu);
    free(mask);
}

/* ExtTextOutW in logical coordinates. `dx` has n advances (or 2n with ETO_PDY). */
static bool rt_gdi_ext_text_out(uint64_t hdc, int32_t x, int32_t y, uint32_t opts, const RtRect *lrect, const uint16_t *s, int n, const int32_t *dx) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(hdc);
    if (!dc) { rt_gdi_unlock(); g_last_error = 6; return false; }
    if (n < 0 || (n > 0 && !s)) { rt_gdi_unlock(); g_last_error = 87; return false; }
    RtFontObj *f = rt_dc_font(dc);
    if (!f) { rt_gdi_unlock(); return false; }
    RtBitmap *dib = rt_dc_dib_begin(dc);
    uint32_t align = dc->st.text_align;
    if (align & 1u) { x = dc->st.cur_x; y = dc->st.cur_y; }     /* TA_UPDATECP */
    int32_t dxp = rt_dc_lx(dc, x), dyp = rt_dc_ly(dc, y);
    /* advances in device units */
    int *adv = (int *)rt_gui_xalloc(sizeof(int) * (size_t)(n + 1));
    if (dx) {
        bool pdy = (opts & 0x2000u) != 0;
        for (int i = 0; i < n; i++) adv[i] = rt_dc_lenx(dc, dx[pdy ? 2 * i : i]) * (dx[pdy ? 2 * i : i] < 0 ? -1 : 1);
    } else {
        rt_text_advances(f, s, n, dc->st.char_extra, adv);
        if (opts & 0x10u) { /* ETO_GLYPH_INDEX: our glyph indices are the characters */
            for (int i = 0; i < n; i++) adv[i] = rt_font_glyph(f, s[i]).adv + dc->st.char_extra;
        }
    }
    int total = 0;
    for (int i = 0; i < n; i++) total += adv[i];
    /* alignment */
    int32_t px = dxp, by;
    uint32_t h = align & 6u;
    if (h == 6u) px -= total / 2;          /* TA_CENTER */
    else if (h == 2u) px -= total;         /* TA_RIGHT */
    uint32_t v = align & 24u;
    if (v == 24u) by = dyp;                /* TA_BASELINE */
    else if (v == 8u) by = dyp - f->descent; /* TA_BOTTOM */
    else by = dyp + f->ascent;             /* TA_TOP */
    RtRect drect = rt_rect(0, 0, 0, 0);
    if (lrect) {
        drect = rt_rect(rt_dc_lx(dc, lrect->l), rt_dc_ly(dc, lrect->t), rt_dc_lx(dc, lrect->r), rt_dc_ly(dc, lrect->b));
        if (drect.l > drect.r) { int32_t t = drect.l; drect.l = drect.r; drect.r = t; }
        if (drect.t > drect.b) { int32_t t = drect.t; drect.t = drect.b; drect.b = t; }
    }
    uint32_t bkp = rt_cr_to_px(dc->st.bk_color);
    if (lrect && (opts & 2u)) rt_fill_px_color(dc, rt_dc_dev_to_px(dc, drect), bkp, 13);  /* ETO_OPAQUE */
    if (dc->st.bk_mode == 2 && n > 0 && !(lrect && (opts & 2u))) {
        RtRect cell = rt_rect(px, by - f->ascent, px + total, by + f->descent);
        if (lrect && (opts & 4u)) cell = rt_rect_isect(cell, drect);
        rt_fill_px_color(dc, rt_dc_dev_to_px(dc, cell), bkp, 13);
    }
    if (n > 0) {
        rt_text_draw_run(dc, f, s, n, adv, px, by, (lrect && (opts & 4u)) ? &drect : NULL, (opts & 0x10u) != 0);
        if (f->underline || f->strike) {
            int th = RT_MAX(1, f->em / 14);
            uint32_t tc = rt_cr_to_px(dc->st.text_color);
            if (f->underline) {
                RtRect u = rt_rect(px, by + 1, px + total, by + 1 + th);
                if (lrect && (opts & 4u)) u = rt_rect_isect(u, drect);
                rt_fill_px_color(dc, rt_dc_dev_to_px(dc, u), tc, 13);
            }
            if (f->strike) {
                int sy = by - f->ascent / 3;
                RtRect u = rt_rect(px, sy, px + total, sy + th);
                if (lrect && (opts & 4u)) u = rt_rect_isect(u, drect);
                rt_fill_px_color(dc, rt_dc_dev_to_px(dc, u), tc, 13);
            }
        }
    }
    if (align & 1u) dc->st.cur_x = rt_dc_dx_to_l(dc, dxp + ((h == 2u) ? 0 : total));
    free(adv);
    rt_dc_dib_end(dib);
    rt_gdi_unlock();
    return true;
}

/* GetTextExtentPoint32W in logical units. */
static bool rt_gdi_text_extent(uint64_t hdc, const uint16_t *s, int n, int32_t *cx, int32_t *cy) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(hdc);
    if (!dc || n < 0) { rt_gdi_unlock(); g_last_error = dc ? 87 : 6; return false; }
    RtFontObj *f = rt_dc_font(dc);
    int w = f ? rt_text_advances(f, s, n, dc->st.char_extra, NULL) : 0;
    if (cx) *cx = rt_dc_dx_to_l(dc, w) - rt_dc_dx_to_l(dc, 0);
    if (cy) *cy = f ? f->height : 0;
    rt_gdi_unlock();
    return true;
}

/* TEXTMETRICW (60 bytes) or TEXTMETRICA (56 bytes). */
static bool rt_gdi_text_metrics(uint64_t hdc, uint8_t *tm, bool wide) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(hdc);
    if (!dc || !tm) { rt_gdi_unlock(); g_last_error = 6; return false; }
    RtFontObj *f = rt_dc_font(dc);
    if (!f) { rt_gdi_unlock(); return false; }
    int32_t v[11] = { f->height, f->ascent, f->descent, f->int_leading, f->ext_leading, f->ave_w, f->max_w, f->weight, 0, 96, 96 };
    memset(tm, 0, wide ? 60 : 56);
    memcpy(tm, v, 44);
    if (wide) {
        uint16_t chars[4] = { 0x20, 0xFFFC, 0x1F, 0x20 };
        memcpy(tm + 44, chars, 8);
        tm[52] = f->italic; tm[53] = f->underline; tm[54] = f->strike;
        /* TMPF_FIXED_PITCH is set for *variable* pitch fonts; TMPF_VECTOR 2, TMPF_TRUETYPE 4 */
        tm[55] = (uint8_t)((f->fixed ? 0 : 1) | 2 | 4 | (f->pitch_family & 0xF0));
        tm[56] = (uint8_t)(f->charset == 1 ? 0 : f->charset);
    } else {
        tm[44] = 0x20; tm[45] = 0xFF; tm[46] = 0x1F; tm[47] = 0x20;
        tm[48] = f->italic; tm[49] = f->underline; tm[50] = f->strike;
        tm[51] = (uint8_t)((f->fixed ? 0 : 1) | 2 | 4 | (f->pitch_family & 0xF0));
        tm[52] = (uint8_t)(f->charset == 1 ? 0 : f->charset);
    }
    rt_gdi_unlock();
    return true;
}

/* ---- DrawText ---- */
#define RT_DT_CENTER 0x1u
#define RT_DT_RIGHT 0x2u
#define RT_DT_VCENTER 0x4u
#define RT_DT_BOTTOM 0x8u
#define RT_DT_WORDBREAK 0x10u
#define RT_DT_SINGLELINE 0x20u
#define RT_DT_EXPANDTABS 0x40u
#define RT_DT_TABSTOP 0x80u
#define RT_DT_NOCLIP 0x100u
#define RT_DT_EXTERNALLEADING 0x200u
#define RT_DT_CALCRECT 0x400u
#define RT_DT_NOPREFIX 0x800u
#define RT_DT_PATH_ELLIPSIS 0x4000u
#define RT_DT_END_ELLIPSIS 0x8000u
#define RT_DT_MODIFYSTRING 0x10000u
#define RT_DT_WORD_ELLIPSIS 0x40000u
#define RT_DT_HIDEPREFIX 0x100000u
#define RT_DT_PREFIXONLY 0x200000u

/* One line of DrawText output: the characters to draw and the index of the mnemonic
   character to underline (-1 for none). */
typedef struct { uint16_t *s; int n; int ul; } RtDtLine;

static int rt_dt_width(RtFontObj *f, const uint16_t *s, int n, int tab_px) {
    int w = 0;
    for (int i = 0; i < n; i++) {
        if (s[i] == '\t' && tab_px > 0) { w = (w / tab_px + 1) * tab_px; continue; }
        int used;
        uint32_t ch = rt_w_next(s, n, i, &used);
        w += rt_font_glyph(f, ch).adv;
        i += used - 1;
    }
    return w;
}

/* DrawTextW. Returns the text height (or the offset from the top with DT_VCENTER/DT_BOTTOM). */
static int rt_gdi_draw_text(uint64_t hdc, const uint16_t *src, int n, RtRect *rc, uint32_t fmt, int tab_len) {
    if (!src || !rc) { g_last_error = 87; return 0; }
    if (n < 0) n = (int)rt_wcslen16(src);
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(hdc);
    if (!dc) { rt_gdi_unlock(); g_last_error = 6; return 0; }
    RtFontObj *f = rt_dc_font(dc);
    if (!f) { rt_gdi_unlock(); return 0; }
    int lh = f->height + ((fmt & RT_DT_EXTERNALLEADING) ? f->ext_leading : 0);
    int tab_px = (fmt & RT_DT_EXPANDTABS) ? f->ave_w * (((fmt & RT_DT_TABSTOP) && tab_len) ? tab_len : 8) : 0;
    int width = rc->r - rc->l;
    /* Split into lines: hard breaks, then word wrapping. */
    RtDtLine *lines = NULL; int nl = 0, cap = 0;
    uint16_t *buf = (uint16_t *)rt_gui_xalloc(sizeof(uint16_t) * (size_t)(n + 1));
    int start = 0;
    while (start <= n) {
        int end = start;
        if (!(fmt & RT_DT_SINGLELINE)) while (end < n && src[end] != '\n' && src[end] != '\r') end++;
        else end = n;
        /* strip prefixes into buf */
        int bn = 0, ul = -1;
        for (int i = start; i < end; i++) {
            uint16_t ch = src[i];
            if (fmt & RT_DT_SINGLELINE) { if (ch == '\r' || ch == '\n') ch = ' '; }
            if (!(fmt & RT_DT_NOPREFIX) && ch == '&') {
                if (i + 1 < end && src[i + 1] == '&') { buf[bn++] = '&'; i++; continue; }
                if (i + 1 < end) { if (ul < 0) ul = bn; continue; }
                continue;
            }
            buf[bn++] = ch;
        }
        if (fmt & RT_DT_HIDEPREFIX) ul = -1;
        /* wrap */
        int ls = 0;
        do {
            int le = bn;
            if ((fmt & RT_DT_WORDBREAK) && !(fmt & RT_DT_SINGLELINE) && width > 0) {
                int w = 0, last_space = -1;
                le = ls;
                while (le < bn) {
                    int cw = rt_dt_width(f, buf + le, 1, tab_px);
                    if (buf[le] == ' ') last_space = le;
                    if (w + cw > width && le > ls) break;
                    w += cw; le++;
                }
                if (le < bn && last_space > ls) le = last_space;
            }
            if (nl == cap) { cap = cap ? cap * 2 : 8; lines = (RtDtLine *)realloc(lines, sizeof(RtDtLine) * (size_t)cap); }
            lines[nl].s = rt_gui_wdup(buf + ls, le - ls);
            lines[nl].n = le - ls;
            lines[nl].ul = (ul >= ls && ul < le) ? ul - ls : -1;
            nl++;
            ls = le;
            while (ls < bn && buf[ls] == ' ' && (fmt & RT_DT_WORDBREAK)) ls++;
        } while (ls < bn);
        if (end >= n) break;
        if (src[end] == '\r' && end + 1 < n && src[end + 1] == '\n') end++;
        start = end + 1;
    }
    free(buf);
    int total_h = nl * lh;
    int maxw = 0;
    for (int i = 0; i < nl; i++) maxw = RT_MAX(maxw, rt_dt_width(f, lines[i].s, lines[i].n, tab_px));
    int ret = total_h;
    if (fmt & RT_DT_CALCRECT) {
        if (fmt & RT_DT_SINGLELINE) { rc->r = rc->l + maxw; rc->b = rc->t + lh; }
        else { rc->r = rc->l + RT_MAX(maxw, (fmt & RT_DT_WORDBREAK) ? 0 : 0); if (!(fmt & RT_DT_WORDBREAK)) rc->r = rc->l + maxw; else rc->r = rc->l + RT_MAX(maxw, 0); rc->b = rc->t + total_h; }
    } else {
        int y = rc->t;
        if (fmt & RT_DT_SINGLELINE) {
            if (fmt & RT_DT_VCENTER) y = rc->t + ((rc->b - rc->t) - lh) / 2;
            else if (fmt & RT_DT_BOTTOM) y = rc->b - lh;
            ret = (y - rc->t) + lh;
        }
        RtRect clip = *rc;
        uint32_t saved_align = dc->st.text_align;
        dc->st.text_align = 0;
        for (int i = 0; i < nl; i++, y += lh) {
            uint16_t *ls = lines[i].s; int ln = lines[i].n;
            int w = rt_dt_width(f, ls, ln, tab_px);
            uint16_t *tmp = NULL;
            if ((fmt & (RT_DT_END_ELLIPSIS | RT_DT_PATH_ELLIPSIS | RT_DT_WORD_ELLIPSIS)) && w > width && width > 0) {
                int ell = rt_dt_width(f, (const uint16_t *)u"...", 3, 0);
                tmp = (uint16_t *)rt_gui_xalloc(sizeof(uint16_t) * (size_t)(ln + 4));
                int keep = ln;
                if (fmt & RT_DT_PATH_ELLIPSIS) {
                    /* keep the last path component, drop characters before it */
                    int slash = ln - 1; while (slash > 0 && ls[slash] != '\\' && ls[slash] != '/') slash--;
                    int tail_w = rt_dt_width(f, ls + slash, ln - slash, 0);
                    int head = slash;
                    while (head > 0 && rt_dt_width(f, ls, head, 0) + ell + tail_w > width) head--;
                    memcpy(tmp, ls, sizeof(uint16_t) * (size_t)head);
                    tmp[head] = '.'; tmp[head + 1] = '.'; tmp[head + 2] = '.';
                    memcpy(tmp + head + 3, ls + slash, sizeof(uint16_t) * (size_t)(ln - slash));
                    keep = head + 3 + (ln - slash);
                } else {
                    while (keep > 0 && rt_dt_width(f, ls, keep, tab_px) + ell > width) keep--;
                    memcpy(tmp, ls, sizeof(uint16_t) * (size_t)keep);
                    tmp[keep] = '.'; tmp[keep + 1] = '.'; tmp[keep + 2] = '.';
                    keep += 3;
                }
                ls = tmp; ln = keep;
                w = rt_dt_width(f, ls, ln, tab_px);
                if (fmt & RT_DT_MODIFYSTRING) { /* shortcut: the caller's string is not modified */ }
            }
            int x = rc->l;
            if (fmt & RT_DT_CENTER) x = rc->l + (width - w) / 2;
            else if (fmt & RT_DT_RIGHT) x = rc->r - w;
            if (ln > 0) {
                /* expand tabs into advances */
                int32_t *dxs = (int32_t *)rt_gui_xalloc(sizeof(int32_t) * (size_t)ln);
                int pen = 0;
                for (int k = 0; k < ln; k++) {
                    int a;
                    if (ls[k] == '\t' && tab_px > 0) a = (pen / tab_px + 1) * tab_px - pen;
                    else { int used; uint32_t ch = rt_w_next(ls, ln, k, &used); a = rt_font_glyph(f, ch).adv; if (used == 2) { dxs[k] = a; dxs[k + 1] = 0; pen += a; k++; continue; } }
                    dxs[k] = a; pen += a;
                }
                for (int k = 0; k < ln; k++) if (ls[k] == '\t') ls[k] = ' ';
                /* DT_PREFIXONLY draws only the mnemonic underline. */
                if (!(fmt & RT_DT_PREFIXONLY)) {
                    rt_gdi_unlock();
                    rt_gdi_ext_text_out(hdc, x, y, (fmt & RT_DT_NOCLIP) ? 0 : 4u, (fmt & RT_DT_NOCLIP) ? NULL : &clip, ls, ln, dxs);
                    rt_gdi_lock();
                }
                if (lines[i].ul >= 0 && lines[i].ul < ln) {
                    int ux = x; for (int k = 0; k < lines[i].ul; k++) ux += dxs[k];
                    RtRect u = rt_rect(ux, y + f->ascent + 1, ux + dxs[lines[i].ul], y + f->ascent + 2);
                    if (!(fmt & RT_DT_NOCLIP)) u = rt_rect_isect(u, clip);
                    if (!rt_rect_empty(u)) {
                        u = rt_rect(rt_dc_lx(dc, u.l), rt_dc_ly(dc, u.t), rt_dc_lx(dc, u.r), rt_dc_ly(dc, u.b));
                        RtBitmap *dib = rt_dc_dib_begin(dc); /* the glyph run already wrote its bits back */
                        rt_fill_px_color(dc, rt_dc_dev_to_px(dc, u), rt_cr_to_px(dc->st.text_color), 13);
                        rt_dc_dib_end(dib);
                    }
                }
                free(dxs);
            }
            free(tmp);
        }
        dc->st.text_align = saved_align;
    }
    for (int i = 0; i < nl; i++) free(lines[i].s);
    free(lines);
    rt_gdi_unlock();
    return ret;
}

/* EnumFontFamiliesEx support: the face names of the fonts on this Mac. */
static int rt_font_family_names(uint16_t (**out)[32]) {
    *out = NULL;
#ifdef __APPLE__
    CFArrayRef fams = CTFontManagerCopyAvailableFontFamilyNames();
    if (!fams) return 0;
    CFIndex n = CFArrayGetCount(fams);
    uint16_t (*names)[32] = (uint16_t (*)[32])rt_gui_xalloc(sizeof(uint16_t[32]) * (size_t)(n + 1));
    int k = 0;
    for (CFIndex i = 0; i < n; i++) {
        CFStringRef s = (CFStringRef)CFArrayGetValueAtIndex(fams, i);
        CFIndex len = CFStringGetLength(s);
        if (len <= 0 || len > 31 || CFStringGetCharacterAtIndex(s, 0) == '.') continue;
        CFStringGetCharacters(s, CFRangeMake(0, len), (UniChar *)names[k]);
        names[k][len] = 0;
        k++;
    }
    CFRelease(fams);
    *out = names;
    return k;
#else
    return 0;
#endif
}
