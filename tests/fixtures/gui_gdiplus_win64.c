/* GDI+ flat API semantics SumatraPDF relies on: startup, matrices, bitmaps and LockBits,
   drawing read back through LockBits and GDI, hatch brushes, text measurement, RotateFlip,
   HBITMAP conversions, encoders, and a PNG saved and loaded again through an IStream the guest
   implements. Runs headless. ROSETTOST_TEST_NO_DRAWING (set by the test runner off macOS)
   skips the checks that need CoreGraphics and ImageIO. */
#include "glue_common.h"

typedef int GpStatus;
typedef float REAL;
typedef struct { REAL X, Y, Width, Height; } RectF;
typedef struct { INT X, Y, Width, Height; } GpRect;
typedef struct { REAL X, Y; } PointF;
typedef struct { INT First, Length; } CharacterRange;
typedef struct { UINT GdiplusVersion; void *DebugEventCallback; BOOL SuppressBackgroundThread, SuppressExternalCodecs; } StartupInput;
typedef struct { void *hook, *unhook; } StartupOutput;
typedef struct { UINT Width, Height; INT Stride; INT PixelFormat; void *Scan0; UINT_PTR Reserved; } BitmapData;
typedef struct {
    CLSID Clsid; GUID FormatID; const WCHAR *CodecName, *DllName, *FormatDescription, *FilenameExtension, *MimeType;
    DWORD Flags, Version, SigCount, SigSize; const BYTE *SigPattern, *SigMask;
} ImageCodecInfo;

#define GP WINAPI
GpStatus GP GdiplusStartup(ULONG_PTR *, const StartupInput *, StartupOutput *);
void GP GdiplusShutdown(ULONG_PTR);
GpStatus GP GdipCreateMatrix(void **);
GpStatus GP GdipDeleteMatrix(void *);
GpStatus GP GdipRotateMatrix(void *, REAL, int);
GpStatus GP GdipTranslateMatrix(void *, REAL, REAL, int);
GpStatus GP GdipScaleMatrix(void *, REAL, REAL, int);
GpStatus GP GdipInvertMatrix(void *);
GpStatus GP GdipTransformMatrixPoints(void *, PointF *, INT);
GpStatus GP GdipCreateBitmapFromScan0(INT, INT, INT, INT, BYTE *, void **);
GpStatus GP GdipBitmapLockBits(void *, const GpRect *, UINT, INT, BitmapData *);
GpStatus GP GdipBitmapUnlockBits(void *, BitmapData *);
GpStatus GP GdipDisposeImage(void *);
GpStatus GP GdipGetImageWidth(void *, UINT *);
GpStatus GP GdipGetImageHeight(void *, UINT *);
GpStatus GP GdipGetImagePixelFormat(void *, INT *);
GpStatus GP GdipImageRotateFlip(void *, int);
GpStatus GP GdipCloneBitmapAreaI(INT, INT, INT, INT, INT, void *, void **);
GpStatus GP GdipGetImageGraphicsContext(void *, void **);
GpStatus GP GdipCreateFromHDC(HDC, void **);
GpStatus GP GdipDeleteGraphics(void *);
GpStatus GP GdipCreateSolidFill(DWORD, void **);
GpStatus GP GdipCreateHatchBrush(int, DWORD, DWORD, void **);
GpStatus GP GdipDeleteBrush(void *);
GpStatus GP GdipCreatePen1(DWORD, REAL, int, void **);
GpStatus GP GdipDeletePen(void *);
GpStatus GP GdipFillRectangleI(void *, void *, INT, INT, INT, INT);
GpStatus GP GdipDrawLineI(void *, void *, INT, INT, INT, INT);
GpStatus GP GdipDrawLine(void *, void *, REAL, REAL, REAL, REAL);
GpStatus GP GdipTranslateWorldTransform(void *, REAL, REAL, int);
GpStatus GP GdipResetWorldTransform(void *);
GpStatus GP GdipCreateFontFamilyFromName(const WCHAR *, void *, void **);
GpStatus GP GdipGetGenericFontFamilySansSerif(void **);
GpStatus GP GdipGetFamilyName(void *, WCHAR *, WORD);
GpStatus GP GdipDeleteFontFamily(void *);
GpStatus GP GdipCreateFont(void *, REAL, INT, int, void **);
GpStatus GP GdipDeleteFont(void *);
GpStatus GP GdipGetFontHeight(void *, void *, REAL *);
GpStatus GP GdipStringFormatGetGenericTypographic(void **);
GpStatus GP GdipStringFormatGetGenericDefault(void **);
GpStatus GP GdipGetStringFormatFlags(void *, INT *);
GpStatus GP GdipCreateStringFormat(INT, WORD, void **);
GpStatus GP GdipDeleteStringFormat(void *);
GpStatus GP GdipSetStringFormatMeasurableCharacterRanges(void *, INT, const CharacterRange *);
GpStatus GP GdipMeasureString(void *, const WCHAR *, INT, void *, const RectF *, void *, RectF *, INT *, INT *);
GpStatus GP GdipMeasureCharacterRanges(void *, const WCHAR *, INT, void *, const RectF *, void *, INT, void **);
GpStatus GP GdipCreateRegion(void **);
GpStatus GP GdipDeleteRegion(void *);
GpStatus GP GdipGetRegionBounds(void *, void *, RectF *);
GpStatus GP GdipGetClip(void *, void *);
GpStatus GP GdipGetRegionHRgn(void *, void *, HRGN *);
GpStatus GP GdipCreateHBITMAPFromBitmap(void *, HBITMAP *, DWORD);
GpStatus GP GdipCreateBitmapFromHBITMAP(HBITMAP, HPALETTE, void **);
GpStatus GP GdipGetImageEncodersSize(UINT *, UINT *);
GpStatus GP GdipGetImageEncoders(UINT, UINT, ImageCodecInfo *);
GpStatus GP GdipSaveImageToFile(void *, const WCHAR *, const CLSID *, const void *);
GpStatus GP GdipCreateBitmapFromStream(void *, void **);
GpStatus GP GdipImageGetFrameCount(void *, const GUID *, UINT *);

static int no_drawing;
static ULONG_PTR g_token;

/* ---- a read-only IStream over a buffer, implemented here as an app would ---- */
typedef struct MemStream { void **vtbl; const BYTE *data; DWORD len, pos; LONG refs; } MemStream;
static HRESULT WINAPI ms_qi(MemStream *s, REFIID iid, void **out) { (void)iid; *out = s; s->refs++; return S_OK; }
static ULONG WINAPI ms_addref(MemStream *s) { return (ULONG)++s->refs; }
static ULONG WINAPI ms_release(MemStream *s) { return (ULONG)--s->refs; }
static HRESULT WINAPI ms_read(MemStream *s, void *pv, ULONG cb, ULONG *got) {
    ULONG n = s->len - s->pos < cb ? s->len - s->pos : cb;
    memcpy(pv, s->data + s->pos, n);
    s->pos += n;
    if (got) *got = n;
    return n == cb ? S_OK : S_FALSE;
}
static HRESULT WINAPI ms_notimpl(void) { return E_NOTIMPL; }
static void *g_ms_vtbl[14] = { (void *)ms_qi, (void *)ms_addref, (void *)ms_release, (void *)ms_read,
    (void *)ms_notimpl, (void *)ms_notimpl, (void *)ms_notimpl, (void *)ms_notimpl, (void *)ms_notimpl,
    (void *)ms_notimpl, (void *)ms_notimpl, (void *)ms_notimpl, (void *)ms_notimpl, (void *)ms_notimpl };

static DWORD px_at(void *bmp, int x, int y) {
    BitmapData d; GpRect r = { x, y, 1, 1 };
    DWORD v = 0xDEADBEEF;
    if (GdipBitmapLockBits(bmp, &r, 1, 0x0026200A, &d) == 0) { v = *(DWORD *)d.Scan0; GdipBitmapUnlockBits(bmp, &d); }
    return v;
}
static int close_to(REAL a, REAL b) { REAL d = a - b; return d < 0.001f && d > -0.001f; }

static void startup(void) {
    StartupInput in; zero(&in, sizeof in);
    in.GdiplusVersion = 99;
    check("startup_bad_version", GdiplusStartup(&g_token, &in, NULL) == 17);
    in.GdiplusVersion = 1; in.SuppressBackgroundThread = TRUE;
    StartupOutput out; zero(&out, sizeof out);
    check("startup", GdiplusStartup(&g_token, &in, &out) == 0 && g_token != 0 && out.hook && out.unhook);
    ULONG_PTR hook_token = 0;
    check("notification_hook", ((GpStatus(WINAPI *)(ULONG_PTR *))out.hook)(&hook_token) == 0 && hook_token);
}

static void matrices(void) {
    void *m;
    GdipCreateMatrix(&m);
    GdipRotateMatrix(m, 90.0f, 0);
    PointF p = { 1, 0 };
    GdipTransformMatrixPoints(m, &p, 1);
    check("rotate_90", close_to(p.X, 0) && close_to(p.Y, 1));
    GdipDeleteMatrix(m);
    /* Append applies the new operation last: scale then translate */
    GdipCreateMatrix(&m);
    GdipScaleMatrix(m, 2, 3, 0);
    GdipTranslateMatrix(m, 10, 20, 1);
    PointF q = { 1, 1 };
    GdipTransformMatrixPoints(m, &q, 1);
    check("matrix_order", close_to(q.X, 12) && close_to(q.Y, 23));
    GdipInvertMatrix(m);
    GdipTransformMatrixPoints(m, &q, 1);
    check("matrix_invert", close_to(q.X, 1) && close_to(q.Y, 1));
    GdipScaleMatrix(m, 0, 1, 0);
    check("matrix_singular", GdipInvertMatrix(m) == 2);
    GdipDeleteMatrix(m);
    check("bad_object", GdipDeleteMatrix(&p) == 2);
}

static void bitmaps(void) {
    DWORD src[4] = { 0x80FF0000, 0xFF00FF00, 0x00000000, 0xFF0000FF };
    void *b;
    check("scan0_create", GdipCreateBitmapFromScan0(2, 2, 8, 0x0026200A, (BYTE *)src, &b) == 0);
    UINT w = 0, h = 0; INT f = 0;
    GdipGetImageWidth(b, &w); GdipGetImageHeight(b, &h); GdipGetImagePixelFormat(b, &f);
    check("bitmap_size", w == 2 && h == 2 && f == 0x0026200A);
    check("argb_round_trip", px_at(b, 0, 0) == 0x80FF0000 && px_at(b, 1, 1) == 0xFF0000FF);
    BitmapData d;
    GpRect all = { 0, 0, 2, 2 };
    check("lock_pargb", GdipBitmapLockBits(b, &all, 1, 0x000E200B, &d) == 0 && d.Stride == 8 && ((DWORD *)d.Scan0)[0] == 0x80800000);
    check("lock_twice", GdipBitmapLockBits(b, &all, 1, 0x000E200B, &d) == 8);
    GdipBitmapUnlockBits(b, &d);
    check("lock_24", GdipBitmapLockBits(b, &all, 3, 0x00021808, &d) == 0 && d.Stride == 8 &&
                     ((BYTE *)d.Scan0)[3] == 0 && ((BYTE *)d.Scan0)[4] == 0xFF && ((BYTE *)d.Scan0)[5] == 0);
    ((BYTE *)d.Scan0)[0] = 0x11; ((BYTE *)d.Scan0)[1] = 0x22; ((BYTE *)d.Scan0)[2] = 0x33;
    GdipBitmapUnlockBits(b, &d);
    check("unlock_writes", px_at(b, 0, 0) == 0xFF332211);
    GdipDisposeImage(b);

    /* RotateFlip: Rotate90FlipNone turns a 2 x 1 image into 1 x 2, the left pixel on top */
    DWORD row[2] = { 0xFFFF0000, 0xFF0000FF };
    GdipCreateBitmapFromScan0(2, 1, 8, 0x0026200A, (BYTE *)row, &b);
    /* not while the bits are locked: UnlockBits writes back with the locked layout */
    GpRect one = { 0, 0, 2, 1 };
    check("rotate_locked", GdipBitmapLockBits(b, &one, 3, 0x0026200A, &d) == 0 && GdipImageRotateFlip(b, 1) == 8 &&
                           (GdipGetImageWidth(b, &w), w == 2));
    GdipBitmapUnlockBits(b, &d);
    /* rectangles whose far edge passes INT_MAX are refused, not wrapped */
    GpRect huge = { 1, 0, 0x7FFFFFFF, 1 };
    check("lock_huge_rect", GdipBitmapLockBits(b, &huge, 1, 0x0026200A, &d) == 2);
    void *clone = NULL;
    check("clone_huge_rect", GdipCloneBitmapAreaI(1, 0, 0x7FFFFFFF, 1, 0x0026200A, b, &clone) == 2 && !clone);
    check("rotate_flip", GdipImageRotateFlip(b, 1) == 0 && (GdipGetImageWidth(b, &w), w == 1) &&
                         px_at(b, 0, 0) == 0xFFFF0000 && px_at(b, 0, 1) == 0xFF0000FF);
    GdipDisposeImage(b);
}

static void drawing(void) {
    void *b, *g, *red, *pen;
    GdipCreateBitmapFromScan0(16, 16, 0, 0x0026200A, NULL, &b);
    check("transparent_start", px_at(b, 3, 3) == 0);
    GdipGetImageGraphicsContext(b, &g);
    GdipCreateSolidFill(0xFFFF0000, &red);
    check("fill_rect", GdipFillRectangleI(g, red, 2, 2, 4, 4) == 0);
    check("fill_inside", px_at(b, 2, 2) == 0xFFFF0000 && px_at(b, 5, 5) == 0xFFFF0000);
    check("fill_exclusive", px_at(b, 6, 6) == 0 && px_at(b, 1, 1) == 0);
    /* a one-pixel line at y = 10 covers row 10 only */
    GdipCreatePen1(0xFF0000FF, 1.0f, 2, &pen);
    GdipDrawLineI(g, pen, 0, 10, 15, 10);
    check("line_row", px_at(b, 8, 10) == 0xFF0000FF && px_at(b, 8, 9) == 0 && px_at(b, 8, 11) == 0);
    /* the world transform moves drawing */
    GdipTranslateWorldTransform(g, 8, 0, 0);
    GdipFillRectangleI(g, red, 0, 12, 1, 1);
    check("world_transform", px_at(b, 8, 12) == 0xFFFF0000 && px_at(b, 0, 12) == 0);
    GdipResetWorldTransform(g);
    /* a horizontal hatch: rows 0 and 8 of each tile in the foreground */
    void *hatch;
    check("hatch_brush", GdipCreateHatchBrush(0, 0xFF00FF00, 0xFF000000, &hatch) == 0);
    GdipFillRectangleI(g, hatch, 12, 0, 4, 16);
    check("hatch_rows", px_at(b, 13, 0) == 0xFF00FF00 && px_at(b, 13, 1) == 0xFF000000 && px_at(b, 13, 8) == 0xFF00FF00);
    GdipDeleteBrush(hatch);
    GdipDeleteGraphics(g);

    /* HBITMAP round trip */
    HBITMAP hbm = NULL;
    check("to_hbitmap", GdipCreateHBITMAPFromBitmap(b, &hbm, 0xFFFFFFFF) == 0 && hbm);
    HDC mdc = CreateCompatibleDC(NULL);
    HGDIOBJ old = SelectObject(mdc, hbm);
    check("hbitmap_pixels", GetPixel(mdc, 3, 3) == RGB(255, 0, 0) && GetPixel(mdc, 0, 0) == RGB(255, 255, 255));
    /* GDI+ drawing on a memory DC */
    void *gdc;
    check("graphics_from_hdc", GdipCreateFromHDC(mdc, &gdc) == 0);
    GdipFillRectangleI(gdc, red, 0, 0, 1, 1);
    GdipDeleteGraphics(gdc);
    GdiFlush();
    check("hdc_drawing", GetPixel(mdc, 0, 0) == RGB(255, 0, 0) && GetPixel(mdc, 1, 1) == RGB(255, 255, 255));
    SelectObject(mdc, old);
    void *back;
    check("from_hbitmap", GdipCreateBitmapFromHBITMAP(hbm, NULL, &back) == 0 && px_at(back, 0, 0) == 0xFFFF0000 && px_at(back, 3, 3) == 0xFFFF0000);
    GdipDisposeImage(back);
    DeleteDC(mdc);
    DeleteObject(hbm);
    GdipDeletePen(pen);
    GdipDeleteBrush(red);

    /* encoders, saving, and loading through the app's IStream */
    UINT n = 0, size = 0;
    GdipGetImageEncodersSize(&n, &size);
    static BYTE codec_buf[4096];
    ImageCodecInfo *ci = (ImageCodecInfo *)codec_buf;
    int png = -1;
    if (size <= sizeof codec_buf && GdipGetImageEncoders(n, size, ci) == 0)
        for (UINT i = 0; i < n; i++) if (wseq(ci[i].MimeType, L"image/png")) png = (int)i;
    check("png_encoder", n == 5 && png >= 0);
    WCHAR path[MAX_PATH];
    GetTempPathW(MAX_PATH, path);
    WCHAR *e = path; while (*e) e++;
    const WCHAR *leaf = L"rosettost_gdiplus.png";
    while (*leaf) *e++ = *leaf++;
    *e = 0;
    check("save_png", png >= 0 && GdipSaveImageToFile(b, path, &ci[png].Clsid, NULL) == 0);
    HANDLE fh = CreateFileW(path, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    static BYTE file[65536];
    DWORD got = 0;
    if (fh != INVALID_HANDLE_VALUE) { ReadFile(fh, file, sizeof file, &got, NULL); CloseHandle(fh); }
    DeleteFileW(path);
    MemStream ms = { g_ms_vtbl, file, got, 0, 1 };
    void *loaded = NULL;
    check("load_stream", got > 8 && GdipCreateBitmapFromStream(&ms, &loaded) == 0);
    UINT lw = 0;
    if (loaded) GdipGetImageWidth(loaded, &lw);
    check("loaded_pixels", loaded && lw == 16 && px_at(loaded, 3, 3) == 0xFFFF0000 && px_at(loaded, 8, 10) == 0xFF0000FF && px_at(loaded, 0, 0) == 0);
    static const GUID page = { 0x7462dc86, 0x6180, 0x4c7e, { 0x8e, 0x3f, 0xee, 0x73, 0x33, 0xa7, 0xa4, 0x83 } };
    UINT frames = 0;
    check("frame_count", loaded && GdipImageGetFrameCount(loaded, &page, &frames) == 0 && frames == 1);
    if (loaded) GdipDisposeImage(loaded);
    GdipDisposeImage(b);
}

static void text(void) {
    void *fam;
    check("unknown_family", GdipCreateFontFamilyFromName(L"No Such Font 123", NULL, &fam) == 14);
    check("sans_serif", GdipGetGenericFontFamilySansSerif(&fam) == 0);
    WCHAR name[32];
    GdipGetFamilyName(fam, name, 0);
    check("family_name", wseq(name, L"Microsoft Sans Serif"));
    void *font;
    check("create_font", GdipCreateFont(fam, 16.0f, 0, 2, &font) == 0);
    void *typo, *dflt;
    GdipStringFormatGetGenericTypographic(&typo);
    GdipStringFormatGetGenericDefault(&dflt);
    INT flags = 0;
    GdipGetStringFormatFlags(typo, &flags);
    check("typographic_flags", flags == (0x4 | 0x2000 | 0x4000));
    void *bmp, *g;
    GdipCreateBitmapFromScan0(8, 8, 0, 0x0026200A, NULL, &bmp);
    GdipGetImageGraphicsContext(bmp, &g);
    REAL lh = 0;
    GdipGetFontHeight(font, g, &lh);
    check("font_height", lh >= 16.0f && lh < 24.0f);
    RectF none = { 0, 0, 0, 0 }, wide, narrow, dbox;
    INT fit = 0, lines = 0;
    GdipMeasureString(g, L"WWW", -1, font, &none, typo, &wide, NULL, NULL);
    GdipMeasureString(g, L"iii", -1, font, &none, typo, &narrow, NULL, NULL);
    check("measure_proportional", wide.Width > narrow.Width && narrow.Width > 0 && close_to(wide.Height, lh));
    GdipMeasureString(g, L"iii", -1, font, &none, dflt, &dbox, NULL, NULL);
    check("default_padding", dbox.Width > narrow.Width + 4.0f);
    RectF box = { 0, 0, wide.Width * 1.5f, 1000 }, out;
    GdipMeasureString(g, L"WWW WWW WWW", -1, font, &box, typo, &out, &fit, &lines);
    check_num("wrap_lines", lines == 3 && fit == 11, (unsigned long long)lines);
    void *fmt;
    GdipCreateStringFormat(0, 0, &fmt);
    CharacterRange cr = { 3, 3 };
    GdipSetStringFormatMeasurableCharacterRanges(fmt, 1, &cr);
    void *rg;
    GdipCreateRegion(&rg);
    RectF rb;
    check("char_ranges", GdipMeasureCharacterRanges(g, L"iiiWWW", -1, font, &none, fmt, 1, &rg) == 0 &&
                         GdipGetRegionBounds(rg, g, &rb) == 0 && rb.X > 0 && close_to(rb.Width, wide.Width));
    GdipGetClip(g, rg);
    HRGN hr = (HRGN)1;
    check("infinite_clip", GdipGetRegionHRgn(rg, g, &hr) == 0 && hr == NULL);
    GdipDeleteRegion(rg);
    GdipDeleteStringFormat(fmt);
    GdipDeleteGraphics(g);
    GdipDisposeImage(bmp);
    GdipDeleteFont(font);
    GdipDeleteFontFamily(fam);
}

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    no_drawing = GetEnvironmentVariableW(L"ROSETTOST_TEST_NO_DRAWING", NULL, 0) != 0;
    startup();
    matrices();
    bitmaps();
    if (no_drawing) put("skip drawing: no CoreGraphics on this host\n");
    else drawing();
    text();
    GdiplusShutdown(g_token);
    finish("gui_gdiplus");
}
