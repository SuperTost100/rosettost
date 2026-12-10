/* Resources (icons, cursors, bitmaps, strings), the common dialogs, shell32 folders and drag and
   drop, imm32, uxtheme and dwmapi, run headless. The test writes the icon, cursor and bitmap files
   gui_resources_win64.rc embeds, sets the ROSETTOST_TEST_* answers for the dialogs, and checks
   the "key=value" lines this prints against the real Mac folders. */
#include "glue_common.h"
#include <commdlg.h>
#include <shlobj.h>
#include <shellapi.h>
#include <imm.h>
#include <uxtheme.h>
#include <dwmapi.h>
#include <wininet.h>

#ifndef DWM_E_COMPOSITIONDISABLED
#define DWM_E_COMPOSITIONDISABLED ((HRESULT)0x80263001L)
#endif

#define IDI_SIZES 101
#define IDI_MASK 102
#define IDI_PNG 103
#define IDC_HOT 104
#define IDB_PAL8 105

static HINSTANCE g_inst;
static WCHAR g_dir[MAX_PATH]; /* the program's folder, with the trailing backslash */

static void put_w(const WCHAR *s) {
    char buf[1024]; int k = 0;
    for (; *s && k < 1020; s++) {
        unsigned c = *s;
        if (c < 0x80) buf[k++] = (char)c;
        else if (c < 0x800) { buf[k++] = (char)(0xC0 | (c >> 6)); buf[k++] = (char)(0x80 | (c & 0x3F)); }
        else { buf[k++] = (char)(0xE0 | (c >> 12)); buf[k++] = (char)(0x80 | ((c >> 6) & 0x3F)); buf[k++] = (char)(0x80 | (c & 0x3F)); }
    }
    buf[k] = 0;
    put(buf);
}
static void put_kv(const char *key, const WCHAR *v) { put(key); put("="); put_w(v); put("\n"); }
static DWORD wlen(const WCHAR *s) { DWORD n = 0; while (s[n]) n++; return n; }
static void wcat(WCHAR *d, const WCHAR *s) { d += wlen(d); while ((*d++ = *s++)) {} }
static int color_near(COLORREF got, int r, int g, int b) {
    int dr = (int)GetRValue(got) - r, dg = (int)GetGValue(got) - g, db = (int)GetBValue(got) - b;
    return got != CLR_INVALID && dr >= -3 && dr <= 3 && dg >= -3 && dg <= 3 && db >= -3 && db <= 3;
}
static void check_color(const char *name, COLORREF got, int r, int g, int b) {
    check(name, color_near(got, r, g, b));
    if (!color_near(got, r, g, b)) { put("  got 0x"); const char *hx = "0123456789ABCDEF"; char t[7]; for (int i = 0; i < 6; i++) t[i] = hx[(got >> (20 - 4 * i)) & 15]; t[6] = 0; put(t); put("\n"); }
}

/* A memory DC on a 64 x 64 32 bpp DIB section filled with `fill`. */
static HDC canvas(COLORREF fill, HBITMAP *out) {
    BITMAPINFO bi; zero(&bi, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = 64; bi.bmiHeader.biHeight = -64; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    void *bits = NULL;
    HBITMAP bm = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    HDC dc = CreateCompatibleDC(NULL);
    SelectObject(dc, bm);
    HBRUSH br = CreateSolidBrush(fill);
    RECT rc = { 0, 0, 64, 64 };
    FillRect(dc, &rc, br);
    DeleteObject(br);
    *out = bm;
    return dc;
}
static void drop_canvas(HDC dc, HBITMAP bm) { DeleteDC(dc); DeleteObject(bm); }

static int icon_size(HICON h, int *w, int *hh, ICONINFO *keep) {
    ICONINFO ii; zero(&ii, sizeof(ii));
    if (!GetIconInfo(h, &ii)) return 0;
    BITMAP bm; zero(&bm, sizeof(bm));
    GetObjectW(ii.hbmColor ? ii.hbmColor : ii.hbmMask, sizeof(bm), &bm);
    *w = bm.bmWidth; *hh = bm.bmHeight;
    if (keep) *keep = ii;
    else { DeleteObject(ii.hbmMask); if (ii.hbmColor) DeleteObject(ii.hbmColor); }
    return 1;
}
static COLORREF draw_and_read(HICON h, int cx, int cy, UINT flags, COLORREF bg, int x, int y) {
    HBITMAP bm; HDC dc = canvas(bg, &bm);
    DrawIconEx(dc, 0, 0, h, cx, cy, 0, NULL, flags);
    COLORREF c = GetPixel(dc, x, y);
    drop_canvas(dc, bm);
    return c;
}

/* The calls Notepad3 makes on the window system: the uxtheme dark-mode exports (by ordinal), its
   AppUserModelID, the composition attribute for dark title bars, and the property store. */
HTHEME WINAPI OpenNcThemeData(HWND hwnd, LPCWSTR classes);
void WINAPI RefreshImmersiveColorPolicyState(void);
BOOL WINAPI GetIsImmersiveColorUsingHighContrast(int mode);
BOOL WINAPI ShouldAppsUseDarkMode(void);
BOOL WINAPI AllowDarkModeForWindow(HWND hwnd, BOOL allow);
int WINAPI SetPreferredAppMode(int mode);
void WINAPI FlushMenuThemes(void);
BOOL WINAPI IsDarkModeAllowedForWindow(HWND hwnd);
typedef struct { DWORD Attrib; PVOID pvData; SIZE_T cbData; } RtWcaData;
BOOL WINAPI SetWindowCompositionAttribute(HWND hwnd, RtWcaData *data);
static void dark_mode_and_shell(void) {
    HWND h = CreateWindowExW(0, L"STATIC", L"dm", WS_POPUP, 0, 0, 10, 10, NULL, NULL, g_inst, NULL);
    RefreshImmersiveColorPolicyState();
    FlushMenuThemes();
    check("dark_mode_off", !ShouldAppsUseDarkMode() && !GetIsImmersiveColorUsingHighContrast(0) && OpenNcThemeData(h, L"ScrollBar") == NULL);
    check("preferred_app_mode", SetPreferredAppMode(1) == 0 && SetPreferredAppMode(0) == 1);
    check("allow_dark_mode_for_window", !IsDarkModeAllowedForWindow(h) && AllowDarkModeForWindow(h, TRUE) && IsDarkModeAllowedForWindow(h)
          && AllowDarkModeForWindow(h, FALSE) && !IsDarkModeAllowedForWindow(h));
    /* The permission belongs to the window: it ends with it, and any number of windows hold one. */
    static HWND many[80];
    BOOL all = TRUE;
    for (int i = 0; i < 80; i++) {
        many[i] = CreateWindowExW(0, L"STATIC", L"dm", WS_POPUP, 0, 0, 10, 10, NULL, NULL, g_inst, NULL);
        all = all && many[i] && AllowDarkModeForWindow(many[i], TRUE);
    }
    for (int i = 0; i < 80; i++) all = all && IsDarkModeAllowedForWindow(many[i]);
    for (int i = 0; i < 80; i++) DestroyWindow(many[i]);
    check("dark_mode_per_window", all && !IsDarkModeAllowedForWindow(many[0]) && !IsDarkModeAllowedForWindow(many[79]));
    BOOL dark = FALSE;
    RtWcaData d = { 26, &dark, sizeof dark };
    check("composition_light_colors", SetWindowCompositionAttribute(h, &d));
    dark = TRUE;
    SetLastError(0);
    check("composition_dark_refused", !SetWindowCompositionAttribute(h, &d) && GetLastError() == ERROR_NOT_SUPPORTED);
    check("lock_set_foreground", LockSetForegroundWindow(LSFW_LOCK) && LockSetForegroundWindow(LSFW_UNLOCK) && !LockSetForegroundWindow(7));
    PWSTR id = NULL;
    check("app_user_model_id_unset", GetCurrentProcessExplicitAppUserModelID(&id) == E_FAIL && id == NULL);
    check("app_user_model_id", SetCurrentProcessExplicitAppUserModelID(L"Rosettost.Demo") == S_OK
          && GetCurrentProcessExplicitAppUserModelID(&id) == S_OK && id && wseq(id, L"Rosettost.Demo"));
    CoTaskMemFree(id);
    void *store = (void *)1;
    static const GUID iid_unknown = { 0, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };
    check("property_store_for_window", SHGetPropertyStoreForWindow(h, &iid_unknown, &store) == E_NOINTERFACE && store == NULL);
    InitMUILanguage(0x0407);
    DestroyWindow(h);
}

static void icons(void) {
    /* LoadIcon: the 32 x 32 image (green: opaque left half, alpha 128 right half), shared */
    HICON a = LoadIconW(g_inst, MAKEINTRESOURCEW(IDI_SIZES));
    int w = 0, h = 0;
    check("load_icon", a != NULL);
    check("load_icon_shared", LoadIconW(g_inst, MAKEINTRESOURCEW(IDI_SIZES)) == a);
    check("load_icon_32", icon_size(a, &w, &h, NULL) && w == 32 && h == 32);
    check_color("draw_alpha_opaque", draw_and_read(a, 0, 0, DI_NORMAL, RGB(0, 0, 255), 4, 4), 0, 255, 0);
    check_color("draw_alpha_half", draw_and_read(a, 0, 0, DI_NORMAL, RGB(0, 0, 255), 24, 4), 0, 128, 127);
    check("destroy_shared_keeps", DestroyIcon(a) && icon_size(a, &w, &h, NULL));

    /* size selection: exact 16 (red), 24 from 32 (green), 64 from 48 (blue) */
    HICON s16 = (HICON)LoadImageW(g_inst, MAKEINTRESOURCEW(IDI_SIZES), IMAGE_ICON, 16, 16, 0);
    check("pick_16", s16 && icon_size(s16, &w, &h, NULL) && w == 16);
    check_color("pick_16_red", draw_and_read(s16, 0, 0, DI_NORMAL, RGB(0, 0, 0), 8, 8), 255, 0, 0);
    HICON s24 = (HICON)LoadImageW(g_inst, MAKEINTRESOURCEW(IDI_SIZES), IMAGE_ICON, 24, 24, 0);
    check("pick_24_scaled", s24 && icon_size(s24, &w, &h, NULL) && w == 24 && h == 24);
    check_color("pick_24_from_32", draw_and_read(s24, 0, 0, DI_NORMAL, RGB(0, 0, 255), 2, 2), 0, 255, 0);
    HICON s64 = (HICON)LoadImageW(g_inst, MAKEINTRESOURCEW(IDI_SIZES), IMAGE_ICON, 64, 64, 0);
    check("pick_64_scaled", s64 && icon_size(s64, &w, &h, NULL) && w == 64);
    check_color("pick_64_from_48", draw_and_read(s64, 0, 0, DI_NORMAL, RGB(0, 0, 0), 30, 30), 0, 0, 255);
    check_color("draw_ex_stretch", draw_and_read(s16, 48, 48, DI_NORMAL, RGB(0, 0, 0), 40, 40), 255, 0, 0);
    check("destroy_unshared", DestroyIcon(s16) && DestroyIcon(s24) && DestroyIcon(s64));
    check("destroy_twice_fails", !DestroyIcon(s16));

    /* LookupIconIdFromDirectoryEx + CreateIconFromResourceEx */
    HRSRC grp = FindResourceW(g_inst, MAKEINTRESOURCEW(IDI_SIZES), (LPCWSTR)RT_GROUP_ICON);
    BYTE *dir = grp ? (BYTE *)LockResource(LoadResource(g_inst, grp)) : NULL;
    int id = dir ? LookupIconIdFromDirectoryEx(dir, TRUE, 16, 16, LR_DEFAULTCOLOR) : 0;
    HRSRC img = id ? FindResourceW(g_inst, MAKEINTRESOURCEW(id), (LPCWSTR)RT_ICON) : NULL;
    HICON fr = img ? CreateIconFromResourceEx((BYTE *)LockResource(LoadResource(g_inst, img)), SizeofResource(g_inst, img), TRUE, 0x30000, 0, 0, 0) : NULL;
    check("lookup_icon_id", fr && icon_size(fr, &w, &h, NULL) && w == 16);
    check_color("lookup_icon_red", draw_and_read(fr, 0, 0, DI_NORMAL, RGB(0, 0, 0), 3, 3), 255, 0, 0);
    DestroyIcon(fr);

    /* AND/XOR mask icon: left transparent, right-top yellow, right-bottom inverts */
    HICON m = (HICON)LoadImageW(g_inst, MAKEINTRESOURCEW(IDI_MASK), IMAGE_ICON, 32, 32, 0);
    check("mask_icon", m != NULL);
    check_color("mask_transparent", draw_and_read(m, 0, 0, DI_NORMAL, RGB(0x20, 0x40, 0x80), 4, 4), 0x20, 0x40, 0x80);
    check_color("mask_opaque", draw_and_read(m, 0, 0, DI_NORMAL, RGB(0x20, 0x40, 0x80), 20, 4), 255, 255, 0);
    check_color("mask_invert", draw_and_read(m, 0, 0, DI_NORMAL, RGB(0x20, 0x40, 0x80), 20, 20), 0xDF, 0xBF, 0x7F);
    check_color("di_mask_only", draw_and_read(m, 0, 0, DI_MASK, RGB(0x20, 0x40, 0x80), 20, 4), 0, 0, 0);
    /* DI_MASK alone copies the mask: white where the icon is transparent */
    check_color("di_mask_only_white", draw_and_read(m, 0, 0, DI_MASK, RGB(0x20, 0x40, 0x80), 4, 4), 255, 255, 255);
    {
        HBITMAP wb; HDC wdc = canvas(RGB(0, 0, 0), &wb);
        check("draw_icon_too_wide", !DrawIconEx(wdc, 0, 0, m, 2049, 32, 0, NULL, DI_NORMAL));
        drop_canvas(wdc, wb);
    }
    ICONINFO mi;
    check("mask_info", icon_size(m, &w, &h, &mi) && w == 32 && mi.hbmColor != NULL && mi.fIcon);
    HDC md = CreateCompatibleDC(NULL);
    HGDIOBJ old = SelectObject(md, mi.hbmMask);
    check("mask_bits", GetPixel(md, 4, 4) == RGB(255, 255, 255) && GetPixel(md, 20, 4) == RGB(0, 0, 0));
    SelectObject(md, old);
    DeleteDC(md);
    DeleteObject(mi.hbmMask); DeleteObject(mi.hbmColor);
    DestroyIcon(m);

    /* PNG-compressed image: top half magenta, bottom half transparent. The glue decodes PNG
       with AppKit, so the test runner sets ROSETTOST_TEST_NO_PNG on other hosts. */
    if (GetEnvironmentVariableW(L"ROSETTOST_TEST_NO_PNG", NULL, 0)) {
        put("skip png_icon: no PNG decoder on this host\n");
    } else {
        HICON p = (HICON)LoadImageW(g_inst, MAKEINTRESOURCEW(IDI_PNG), IMAGE_ICON, 64, 64, 0);
        check("png_icon", p && icon_size(p, &w, &h, NULL) && w == 64);
        check_color("png_opaque", draw_and_read(p, 0, 0, DI_NORMAL, RGB(0, 0, 255), 10, 10), 255, 0, 255);
        check_color("png_transparent", draw_and_read(p, 0, 0, DI_NORMAL, RGB(0, 0, 255), 10, 50), 0, 0, 255);
        DestroyIcon(p);
    }

    /* monochrome cursor with its hot spot */
    HCURSOR cur = LoadCursorW(g_inst, MAKEINTRESOURCEW(IDC_HOT));
    ICONINFO ci;
    check("cursor_info", cur && icon_size(cur, &w, &h, &ci) && !ci.fIcon && ci.xHotspot == 5 && ci.yHotspot == 7 && ci.hbmColor == NULL && h == 64);
    if (cur) DeleteObject(ci.hbmMask);
    HCURSOR prev = SetCursor(cur);
    check("set_cursor", GetCursor() == cur);
    SetCursor(prev);

    /* CreateIconIndirect from a 32 bpp DIB with alpha and a mask */
    BITMAPINFO bi; zero(&bi, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER); bi.bmiHeader.biWidth = 8; bi.bmiHeader.biHeight = -8;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    DWORD *px = NULL;
    HBITMAP color = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, (void **)&px, NULL, 0);
    for (int i = 0; i < 64; i++) px[i] = (i % 8) < 4 ? 0xFFFF0000u : 0;
    HBITMAP mask = CreateBitmap(8, 8, 1, 1, NULL);
    ICONINFO ii; zero(&ii, sizeof(ii));
    ii.fIcon = TRUE; ii.hbmColor = color; ii.hbmMask = mask;
    HICON ind = CreateIconIndirect(&ii);
    check("create_indirect", ind && icon_size(ind, &w, &h, NULL) && w == 8 && h == 8);
    check_color("indirect_alpha", draw_and_read(ind, 0, 0, DI_NORMAL, RGB(0, 255, 0), 1, 1), 255, 0, 0);
    check_color("indirect_clear", draw_and_read(ind, 0, 0, DI_NORMAL, RGB(0, 255, 0), 6, 1), 0, 255, 0);
    HICON cp = CopyIcon(ind);
    check("copy_icon", cp && cp != ind && DestroyIcon(ind) && icon_size(cp, &w, &h, NULL) && w == 8);
    DestroyIcon(cp);
    DeleteObject(color); DeleteObject(mask);

    /* system icons and cursors */
    HICON warn = LoadIconW(NULL, (LPCWSTR)IDI_WARNING);
    HBITMAP bm; HDC dc = canvas(RGB(1, 2, 3), &bm);
    check("draw_system_icon", warn && DrawIcon(dc, 0, 0, warn) && GetPixel(dc, 6, 27) != RGB(1, 2, 3));
    drop_canvas(dc, bm);
    check("system_icon_info", icon_size(warn, &w, &h, NULL) && w == 32);
    HCURSOR arrow = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    check("system_cursor_info", icon_size(arrow, &w, &h, NULL) && w == 32);
    check("oem_cursor", LoadImageW(NULL, MAKEINTRESOURCEW(32512), IMAGE_CURSOR, 0, 0, LR_SHARED) == arrow);
}

static void bitmaps(void) {
    /* 4 x 2, 8 bpp: top row 0 1 2 3 (RGB(10,20,30), red, green, blue), bottom row 3 2 1 0 */
    HBITMAP b = LoadBitmapW(g_inst, MAKEINTRESOURCEW(IDB_PAL8));
    BITMAP bm; zero(&bm, sizeof(bm));
    check("load_bitmap", b && GetObjectW(b, sizeof(bm), &bm) && bm.bmWidth == 4 && bm.bmHeight == 2);
    HDC dc = CreateCompatibleDC(NULL);
    HGDIOBJ old = SelectObject(dc, b);
    check_color("load_bitmap_px0", GetPixel(dc, 0, 0), 10, 20, 30);
    check_color("load_bitmap_px1", GetPixel(dc, 1, 0), 255, 0, 0);
    check_color("load_bitmap_bottom", GetPixel(dc, 0, 1), 0, 0, 255);
    SelectObject(dc, old);
    DeleteObject(b);

    HBITMAP s = (HBITMAP)LoadImageW(g_inst, MAKEINTRESOURCEW(IDB_PAL8), IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION);
    DIBSECTION ds; zero(&ds, sizeof(ds));
    check("dib_section", s && GetObjectW(s, sizeof(ds), &ds) == sizeof(ds) && ds.dsBm.bmBitsPixel == 8 && ds.dsBm.bmBits && ds.dsBm.bmWidth == 4);
    BITMAPINFO bi; zero(&bi, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER); bi.bmiHeader.biWidth = 4; bi.bmiHeader.biHeight = -2;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    DWORD px[8]; zero(px, sizeof(px));
    check("get_dibits", GetDIBits(dc, s, 0, 2, px, &bi, DIB_RGB_COLORS) == 2);
    check("get_dibits_px", (px[2] & 0xFFFFFF) == 0x00FF00u && (px[3] & 0xFFFFFF) == 0x0000FFu && (px[4] & 0xFFFFFF) == 0x0000FFu);
    old = SelectObject(dc, s);
    check_color("dib_section_px", GetPixel(dc, 2, 0), 0, 255, 0);
    SelectObject(dc, old);
    DeleteObject(s);

    /* the first pixel in memory (bottom-left, index 3) takes COLOR_WINDOW */
    HBITMAP t = (HBITMAP)LoadImageW(g_inst, MAKEINTRESOURCEW(IDB_PAL8), IMAGE_BITMAP, 0, 0, LR_LOADTRANSPARENT);
    old = SelectObject(dc, t);
    COLORREF win = GetSysColor(COLOR_WINDOW);
    check_color("load_transparent", GetPixel(dc, 3, 0), GetRValue(win), GetGValue(win), GetBValue(win));
    check_color("load_transparent_keeps", GetPixel(dc, 1, 0), 255, 0, 0);
    SelectObject(dc, old);
    DeleteObject(t);

    WCHAR path[MAX_PATH];
    path[0] = 0; wcat(path, g_dir); wcat(path, L"pal8_file.bmp");
    HBITMAP f = (HBITMAP)LoadImageW(NULL, path, IMAGE_BITMAP, 0, 0, LR_LOADFROMFILE);
    zero(&bm, sizeof(bm));
    check("bitmap_from_file", f && GetObjectW(f, sizeof(bm), &bm) && bm.bmWidth == 4 && bm.bmHeight == 2);
    old = SelectObject(dc, f);
    check_color("bitmap_from_file_px", GetPixel(dc, 1, 0), 255, 0, 0);
    SelectObject(dc, old);
    DeleteObject(f);
    path[0] = 0; wcat(path, g_dir); wcat(path, L"missing.bmp");
    check("bitmap_file_missing", LoadImageW(NULL, path, IMAGE_BITMAP, 0, 0, LR_LOADFROMFILE) == NULL && GetLastError() == ERROR_FILE_NOT_FOUND);
    path[0] = 0; wcat(path, g_dir); wcat(path, L"sizes_file.ico");
    HICON fi = (HICON)LoadImageW(NULL, path, IMAGE_ICON, 16, 16, LR_LOADFROMFILE);
    int w = 0, h = 0;
    check("icon_from_file", fi && icon_size(fi, &w, &h, NULL) && w == 16);
    check_color("icon_from_file_red", draw_and_read(fi, 0, 0, DI_NORMAL, RGB(0, 0, 0), 8, 8), 255, 0, 0);
    DestroyIcon(fi);
    DeleteDC(dc);
}

static void strings(void) {
    WCHAR buf[64];
    check("load_string_w", LoadStringW(g_inst, 1, buf, 64) == 15 && wseq(buf, L"Hello resources"));
    check("load_string_unicode", LoadStringW(g_inst, 2, buf, 64) == 5 && wseq(buf, L"W\x00F6rld"));
    check("load_string_block2", LoadStringW(g_inst, 17, buf, 64) == 9 && wseq(buf, L"seventeen"));
    const WCHAR *ro = NULL;
    check("load_string_pointer", LoadStringW(g_inst, 1, (LPWSTR)&ro, 0) == 15 && ro && ro[0] == 'H' && ro[14] == 's');
    check("load_string_truncates", LoadStringW(g_inst, 1, buf, 6) == 5 && wseq(buf, L"Hello"));
    buf[0] = 'x';
    check("load_string_missing", LoadStringW(g_inst, 3, buf, 64) == 0 && buf[0] == 0);
    char a[64];
    check("load_string_a", LoadStringA(g_inst, 2, a, 64) == 6 && seq(a, "W\xc3\xb6rld"));
}

static OPENFILENAMEW ofn_w(WCHAR *buf, DWORD cap, DWORD flags) {
    OPENFILENAMEW o; zero(&o, sizeof(o));
    o.lStructSize = sizeof(o);
    o.lpstrFilter = L"Text files\0*.txt;*.log\0All files\0*.*\0";
    o.nFilterIndex = 1;
    o.lpstrFile = buf; o.nMaxFile = cap;
    o.Flags = flags;
    buf[0] = 0;
    return o;
}

/* GetRandomRgn(CLIPRGN) gives the clip region the app selected, as GetClipRgn does, not its
   intersection with the visible region, and 0 when there is none. */
#ifndef CLIPRGN
#define CLIPRGN 1 /* MinGW's wingdi.h only defines SYSRGN */
#endif
static void clip_regions(void) {
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP bm = CreateBitmap(40, 40, 1, 32, NULL);
    HGDIOBJ old = SelectObject(dc, bm);
    HRGN got = CreateRectRgn(0, 0, 1, 1);
    check("cliprgn_none", GetRandomRgn(dc, got, CLIPRGN) == 0);
    HRGN clip = CreateRectRgn(30, 30, 60, 60);
    SelectClipRgn(dc, clip);
    RECT box = {0, 0, 0, 0};
    int n = GetRandomRgn(dc, got, CLIPRGN);
    GetRgnBox(got, &box);
    check("cliprgn_is_the_selected_region", n == 1 && box.left == 30 && box.top == 30 && box.right == 60 && box.bottom == 60);
    /* A first RGN_DIFF on a DC without a clip starts from the device: the bitmap's bounds. */
    SelectClipRgn(dc, NULL);
    HRGN empty = CreateRectRgn(0, 0, 0, 0);
    ExtSelectClipRgn(dc, empty, RGN_DIFF);
    n = GetRandomRgn(dc, got, CLIPRGN);
    GetRgnBox(got, &box);
    check("cliprgn_diff_is_the_bitmap", n == 1 && box.left == 0 && box.top == 0 && box.right == 40 && box.bottom == 40);
    /* IntersectClipRect on a DC without a clip takes the rectangle as it is. */
    SelectClipRgn(dc, NULL);
    IntersectClipRect(dc, -10, -10, 50, 50);
    n = GetClipRgn(dc, got);
    GetRgnBox(got, &box);
    check("cliprgn_intersect_is_the_rect", n == 1 && box.left == -10 && box.top == -10 && box.right == 50 && box.bottom == 50);
    DeleteObject(empty);
    DeleteObject(clip);
    DeleteObject(got);
    SelectObject(dc, old);
    DeleteObject(bm);
    DeleteDC(dc);
}

static void dialogs(void) {
    WCHAR buf[MAX_PATH], title[64];
    OPENFILENAMEW o = ofn_w(buf, MAX_PATH, OFN_FILEMUSTEXIST | OFN_EXPLORER);
    o.lpstrFileTitle = title; o.nMaxFileTitle = 64;
    BOOL ok = GetOpenFileNameW(&o);
    check("open_file", ok);
    if (ok) {
        put_kv("open", buf);
        check("open_offsets", wseq(buf + o.nFileOffset, L"report.txt") && wseq(buf + o.nFileExtension, L"txt") && buf[o.nFileOffset - 1] == '\\');
        check("open_title", wseq(title, L"report.txt"));
    }
    o = ofn_w(buf, 5, OFN_EXPLORER);
    check("open_too_small", !GetOpenFileNameW(&o) && CommDlgExtendedError() == FNERR_BUFFERTOOSMALL && *(WORD *)buf > 5);
    o = ofn_w(buf, MAX_PATH, OFN_EXPLORER | OFN_ALLOWMULTISELECT);
    ok = GetOpenFileNameW(&o);
    check("open_multi", ok && buf[o.nFileOffset - 1] == 0 && wseq(buf + o.nFileOffset, L"report.txt") && o.nFileExtension == 0);
    if (ok) {
        put_kv("multi_dir", buf);
        const WCHAR *second = buf + o.nFileOffset + wlen(buf + o.nFileOffset) + 1;
        check("open_multi_second", wseq(second, L"notes.md") && second[wlen(second) + 1] == 0);
    }
    char abuf[MAX_PATH];
    OPENFILENAMEA oa; zero(&oa, sizeof(oa));
    oa.lStructSize = sizeof(oa); oa.lpstrFile = abuf; oa.nMaxFile = MAX_PATH; oa.lpstrFilter = "All\0*.*\0";
    abuf[0] = 0;
    ok = GetOpenFileNameA(&oa);
    check("open_file_a", ok && seq(abuf + oa.nFileOffset, "report.txt") && seq(abuf + oa.nFileExtension, "txt"));
    /* a one-byte ANSI buffer gets no two-byte required size */
    char tiny[4] = { 'x', 'y', 'z', 0 };
    oa.lpstrFile = tiny; oa.nMaxFile = 1;
    check("open_file_a_one_byte", !GetOpenFileNameA(&oa) && CommDlgExtendedError() == FNERR_BUFFERTOOSMALL && tiny[1] == 'y');

    /* save: "new report" gets lpstrDefExt, since the chosen filter (*.*) names no extension */
    o = ofn_w(buf, MAX_PATH, OFN_OVERWRITEPROMPT | OFN_EXPLORER);
    o.nFilterIndex = 2;
    o.lpstrDefExt = L"txt";
    ok = GetSaveFileNameW(&o);
    check("save_file", ok && wseq(buf + o.nFileOffset, L"new report.txt") && wseq(buf + o.nFileExtension, L"txt"));
    if (ok) put_kv("save", buf);

    o = ofn_w(buf, MAX_PATH, 0);
    o.lStructSize = 10;
    check("bad_struct_size", !GetOpenFileNameW(&o) && CommDlgExtendedError() == CDERR_STRUCTSIZE);

    CHOOSECOLORW cc; zero(&cc, sizeof(cc));
    COLORREF cust[16]; zero(cust, sizeof(cust));
    cc.lStructSize = sizeof(cc); cc.lpCustColors = cust; cc.Flags = CC_RGBINIT; cc.rgbResult = RGB(1, 2, 3);
    check("choose_color", ChooseColorW(&cc) && cc.rgbResult == RGB(0x33, 0x66, 0x99));

    LOGFONTW lf; zero(&lf, sizeof(lf));
    CHOOSEFONTW cf; zero(&cf, sizeof(cf));
    cf.lStructSize = sizeof(cf); cf.lpLogFont = &lf; cf.Flags = CF_SCREENFONTS;
    check("choose_font", ChooseFontW(&cf) && wseq(lf.lfFaceName, L"Menlo") && lf.lfWeight == 700 && lf.lfHeight == -17 && cf.iPointSize == 130);
    cf.Flags = CF_SCREENFONTS | CF_LIMITSIZE;
    cf.nSizeMin = 20; cf.nSizeMax = 10;
    check("choose_font_inverted_limits", !ChooseFontW(&cf) && CommDlgExtendedError() == CFERR_MAXLESSTHANMIN);

    PRINTDLGW pd; zero(&pd, sizeof(pd));
    pd.lStructSize = sizeof(pd);
    check("print_dlg_no_printer", !PrintDlgW(&pd) && CommDlgExtendedError() == PDERR_NODEFAULTPRN);

    check("file_title", GetFileTitleW(L"C:\\a\\b\\report.txt", title, 64) == 0 && wseq(title, L"report.txt"));
    check("file_title_size", GetFileTitleW(L"C:\\a\\b\\report.txt", NULL, 0) == 11);
}

static int CALLBACK bff_cb(HWND hwnd, UINT msg, LPARAM lp, LPARAM data) {
    (void)lp;
    if (msg == BFFM_INITIALIZED && IsWindow(hwnd)) *(int *)data = (int)SendMessageW(hwnd, BFFM_SETSELECTIONW, TRUE, (LPARAM)L"C:\\");
    return 0;
}

static void shell(void) {
    static const int ids[] = { CSIDL_PERSONAL, CSIDL_APPDATA, CSIDL_LOCAL_APPDATA, CSIDL_DESKTOPDIRECTORY, CSIDL_PROFILE, CSIDL_MYPICTURES, CSIDL_MYMUSIC, CSIDL_MYVIDEO };
    WCHAR p[MAX_PATH];
    for (unsigned i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
        HRESULT hr = SHGetFolderPathW(NULL, ids[i], NULL, SHGFP_TYPE_CURRENT, p);
        put("folder_"); put_num((unsigned)ids[i]); put("="); if (hr == S_OK) put_w(p); else put("missing"); put("\n");
    }
    check("folder_bad_csidl", SHGetFolderPathW(NULL, 0x7F, NULL, 0, p) == E_INVALIDARG);
    static const GUID docs = { 0xfdd39ad0, 0x238f, 0x46af, { 0xad, 0xb4, 0x6c, 0x85, 0x48, 0x03, 0x69, 0xc7 } };
    PWSTR kp = NULL;
    WCHAR personal[MAX_PATH];
    SHGetFolderPathW(NULL, CSIDL_PERSONAL, NULL, 0, personal);
    check("known_folder", SHGetKnownFolderPath(&docs, 0, NULL, &kp) == S_OK && kp && wseq(kp, personal));
    LPITEMIDLIST pidl = NULL;
    check("folder_pidl", SHGetSpecialFolderLocation(NULL, CSIDL_PERSONAL, &pidl) == S_OK && SHGetPathFromIDListW(pidl, p) && wseq(p, personal));
    ILFree(pidl);
    check("special_folder_path", SHGetSpecialFolderPathW(NULL, p, CSIDL_APPDATA, FALSE) && wstarts(p, L"C:\\"));
    IMalloc *mal = NULL;
    void *blk = NULL;
    check("sh_get_malloc", SHGetMalloc(&mal) == S_OK && mal && (blk = mal->lpVtbl->Alloc(mal, 32)) != NULL && mal->lpVtbl->GetSize(mal, blk) == 32);
    if (blk) mal->lpVtbl->Free(mal, blk);

    /* SHBrowseForFolder: the callback's BFFM_SETSELECTION is taken, the answer is the docs folder */
    WCHAR disp[MAX_PATH];
    int sel = 0;
    BROWSEINFOW bi; zero(&bi, sizeof(bi));
    bi.pszDisplayName = disp; bi.lpszTitle = L"Pick"; bi.lpfn = bff_cb; bi.lParam = (LPARAM)&sel;
    LPITEMIDLIST picked = SHBrowseForFolderW(&bi);
    check("browse_folder", picked && SHGetPathFromIDListW(picked, p) && wseq(disp, L"docs") && sel == 1);
    if (picked) { put_kv("browse", p); ILFree(picked); }

    SHFILEINFOW sfi; zero(&sfi, sizeof(sfi));
    check("file_info_type", SHGetFileInfoW(L"x.txt", FILE_ATTRIBUTE_NORMAL, &sfi, sizeof(sfi), SHGFI_USEFILEATTRIBUTES | SHGFI_TYPENAME | SHGFI_DISPLAYNAME)
                                && wseq(sfi.szTypeName, L"TXT File") && wseq(sfi.szDisplayName, L"x.txt"));
    WCHAR docs_dir[MAX_PATH];
    docs_dir[0] = 0; wcat(docs_dir, g_dir); wcat(docs_dir, L"docs");
    zero(&sfi, sizeof(sfi));
    check("file_info_folder", SHGetFileInfoW(docs_dir, 0, &sfi, sizeof(sfi), SHGFI_ATTRIBUTES | SHGFI_ICON | SHGFI_SMALLICON)
                                  && (sfi.dwAttributes & SFGAO_FOLDER) && sfi.hIcon && DestroyIcon(sfi.hIcon));

    WCHAR deep[MAX_PATH];
    deep[0] = 0; wcat(deep, g_dir); wcat(deep, L"made\\deep\\er");
    check("create_directory", SHCreateDirectoryExW(NULL, deep, NULL) == ERROR_SUCCESS && SHCreateDirectoryExW(NULL, deep, NULL) == ERROR_ALREADY_EXISTS);
    check("create_directory_relative", SHCreateDirectoryExW(NULL, L"rel\\dir", NULL) == ERROR_BAD_PATHNAME);

    /* an HDROP built by hand, ANSI names */
    static const char names[] = "C:\\a.txt\0C:\\bb.txt\0";
    HGLOBAL g = GlobalAlloc(GHND, sizeof(DROPFILES) + sizeof(names) + 1);
    DROPFILES *df = (DROPFILES *)GlobalLock(g);
    df->pFiles = sizeof(DROPFILES); df->pt.x = 3; df->pt.y = 4; df->fNC = FALSE; df->fWide = FALSE;
    memcpy((char *)df + sizeof(DROPFILES), names, sizeof(names));
    GlobalUnlock(g);
    WCHAR f[64]; POINT pt;
    check("drag_query_count", DragQueryFileW((HDROP)g, 0xFFFFFFFF, NULL, 0) == 2);
    check("drag_query_len", DragQueryFileA((HDROP)g, 1, NULL, 0) == 9);
    check("drag_query_name", DragQueryFileW((HDROP)g, 0, f, 64) == 8 && wseq(f, L"C:\\a.txt"));
    check("drag_query_point", DragQueryPoint((HDROP)g, &pt) && pt.x == 3 && pt.y == 4);
    DragFinish((HDROP)g);
}

static int g_dropped = 0;
static WCHAR g_drop_name[MAX_PATH];
static POINT g_drop_pt;
static LRESULT CALLBACK wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_DROPFILES) {
        HDROP d = (HDROP)wp;
        if (DragQueryFileW(d, 0xFFFFFFFF, NULL, 0) == 1) DragQueryFileW(d, 0, g_drop_name, MAX_PATH);
        DragQueryPoint(d, &g_drop_pt);
        DragFinish(d);
        g_dropped++;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void windowed(void) {
    WNDCLASSW wc; zero(&wc, sizeof(wc));
    wc.lpfnWndProc = wndproc; wc.hInstance = g_inst; wc.lpszClassName = L"ResFixture";
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowExW(0, L"ResFixture", L"res", WS_OVERLAPPEDWINDOW, 10, 10, 300, 200, NULL, NULL, g_inst, NULL);
    check("window", hwnd != NULL);

    DragAcceptFiles(hwnd, TRUE);
    check("accept_files_style", (GetWindowLongW(hwnd, GWL_EXSTYLE) & WS_EX_ACCEPTFILES) != 0);
    MSG m;
    for (int i = 0; i < 50 && !g_dropped; i++) while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
    check("drop_files", g_dropped == 1 && g_drop_pt.x == 10 && g_drop_pt.y == 20);
    if (g_dropped) put_kv("dropped", g_drop_name);

    HIMC imc = ImmGetContext(hwnd);
    check("imm_context", imc != NULL);
    check("imm_no_composition", ImmGetCompositionStringW(imc, GCS_COMPSTR, NULL, 0) == 0);
    COMPOSITIONFORM cf; zero(&cf, sizeof(cf));
    cf.dwStyle = CFS_POINT; cf.ptCurrentPos.x = 12; cf.ptCurrentPos.y = 34;
    COMPOSITIONFORM back; zero(&back, sizeof(back));
    check("imm_composition_window", ImmSetCompositionWindow(imc, &cf) && ImmGetCompositionWindow(imc, &back) && back.ptCurrentPos.y == 34);
    LOGFONTW lf; zero(&lf, sizeof(lf)); lf.lfHeight = -13;
    check("imm_composition_font", ImmSetCompositionFontW(imc, &lf));
    check("imm_notify", ImmNotifyIME(imc, NI_COMPOSITIONSTR, CPS_CANCEL, 0));
    check("imm_open_status", !ImmGetOpenStatus(imc));
    check("imm_associate_null", ImmAssociateContext(hwnd, NULL) == imc && ImmGetContext(hwnd) == NULL);
    ImmAssociateContext(hwnd, imc);
    check("imm_associate_back", ImmGetContext(hwnd) == imc && ImmReleaseContext(hwnd, imc));
    HIMC own = ImmCreateContext();
    check("imm_create_destroy", own && own != imc && ImmDestroyContext(own) && !ImmDestroyContext(imc));

    check("open_theme_null", OpenThemeData(hwnd, L"BUTTON") == NULL && !IsThemeActive() && !IsAppThemed());
    check("theme_sys_color", GetThemeSysColor(NULL, COLOR_WINDOW) == GetSysColor(COLOR_WINDOW));
    check("set_window_theme", SetWindowTheme(hwnd, L"", L"") == S_OK);
    RECT rc = { 0, 0, 10, 10 };
    check("draw_theme_no_handle", DrawThemeBackground(NULL, NULL, 1, 1, &rc, NULL) == E_HANDLE);

    BOOL comp = TRUE;
    check("dwm_composition", DwmIsCompositionEnabled(&comp) == S_OK && !comp);
    MARGINS mg = { -1, -1, -1, -1 };
    check("dwm_extend_frame", DwmExtendFrameIntoClientArea(hwnd, &mg) == DWM_E_COMPOSITIONDISABLED);
    RECT wr, fb;
    GetWindowRect(hwnd, &wr);
    check("dwm_frame_bounds", DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &fb, sizeof(fb)) == S_OK && fb.left == wr.left && fb.bottom == wr.bottom);
    BOOL dark = TRUE;
    check("dwm_dark_mode", DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark)) == S_OK);
    check("dwm_bad_attribute", DwmSetWindowAttribute(hwnd, 9999, &dark, sizeof(dark)) == E_INVALIDARG);
    NOTIFYICONDATAW nid; zero(&nid, sizeof(nid));
    nid.cbSize = sizeof(nid); nid.hWnd = hwnd; nid.uID = 7; nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = WM_APP + 3; nid.hIcon = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
    nid.szTip[0] = 'r'; nid.szTip[1] = 0;
    check("tray_add", Shell_NotifyIconW(NIM_ADD, &nid) && !Shell_NotifyIconW(NIM_ADD, &nid));
    nid.uVersion = NOTIFYICON_VERSION_4;
    check("tray_modify", Shell_NotifyIconW(NIM_MODIFY, &nid) && Shell_NotifyIconW(NIM_SETVERSION, &nid));
    check("tray_delete", Shell_NotifyIconW(NIM_DELETE, &nid) && !Shell_NotifyIconW(NIM_DELETE, &nid));
    /* a first-layout NOTIFYICONDATAW (64-character tip) ending at an inaccessible page: only
       its own tip is read */
    BYTE *pages = (BYTE *)VirtualAlloc(NULL, 0x8000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    DWORD oldp;
    /* 16 KiB: the host page size on Apple silicon */
    check("tray_v1_pages", pages && VirtualProtect(pages + 0x4000, 0x4000, PAGE_NOACCESS, &oldp));
    if (pages) {
        NOTIFYICONDATAW *v1 = (NOTIFYICONDATAW *)(pages + 0x4000 - NOTIFYICONDATAW_V1_SIZE);
        zero(v1, NOTIFYICONDATAW_V1_SIZE);
        v1->cbSize = NOTIFYICONDATAW_V1_SIZE; v1->hWnd = hwnd; v1->uID = 8; v1->uFlags = NIF_TIP;
        for (int k = 0; k < 63; k++) v1->szTip[k] = 'a';
        check("tray_v1_tip", Shell_NotifyIconW(NIM_ADD, v1) && Shell_NotifyIconW(NIM_DELETE, v1));
        VirtualFree(pages, 0, MEM_RELEASE);
    }
    DestroyWindow(hwnd);
}

/* ExtractIconEx: the program's own icon groups, and copies of the program on disk read without
   loading them. The test puts next to the program: icons_copy.exe and icons_copy_0.exe to
   icons_copy_19.exe (copies), other\math_helper.dll (a copy under the name of the DLL the
   program loads), and icons_bad_dir.exe and icons_bad_data.exe (copies whose resource directory
   and icon group data point far outside the file). */
int __declspec(dllimport) helper_add(int a, int b);
static int icon_width(HICON h) {
    ICONINFO ii; BITMAP bm;
    if (!h || !GetIconInfo(h, &ii)) return -1;
    HBITMAP b = ii.hbmColor ? ii.hbmColor : ii.hbmMask;
    int w = GetObjectW(b, sizeof bm, &bm) ? bm.bmWidth : -1;
    if (ii.hbmColor) DeleteObject(ii.hbmColor);
    DeleteObject(ii.hbmMask);
    return w;
}
static void icon_files(void) {
    WCHAR self[MAX_PATH], copy[MAX_PATH], path[MAX_PATH];
    GetModuleFileNameW(NULL, self, MAX_PATH);
    check_num("extract_icon_count", ExtractIconExW(self, -1, NULL, NULL, 0) == 3, ExtractIconExW(self, -1, NULL, NULL, 0));
    HICON big = NULL, small = NULL;
    check("extract_icon_pair", ExtractIconExW(self, 0, &big, &small, 1) == 1
          && icon_width(big) == GetSystemMetrics(SM_CXICON) && icon_width(small) == GetSystemMetrics(SM_CXSMICON));
    DestroyIcon(big); DestroyIcon(small);
    big = NULL;
    check("extract_icon_by_id", ExtractIconExW(self, -102, &big, NULL, 1) == 1 && big);
    DestroyIcon(big);
    copy[0] = 0; wcat(copy, g_dir); wcat(copy, L"icons_copy.exe");
    check("extract_icon_from_file_count", ExtractIconExW(copy, -1, NULL, NULL, 0) == 3);
    HICON h = ExtractIconW(g_inst, copy, 1); /* not the PNG icon, which Linux builds can't decode */
    check("extract_icon_from_file", h && icon_width(h) == GetSystemMetrics(SM_CXICON) && (UINT_PTR)ExtractIconW(g_inst, copy, (UINT)-1) == 3);
    DestroyIcon(h);
    /* damaged resource tables are refused, not followed */
    path[0] = 0; wcat(path, g_dir); wcat(path, L"icons_bad_dir.exe");
    big = NULL;
    check("extract_icon_bad_dir", ExtractIconExW(path, -1, NULL, NULL, 0) == 0 && ExtractIconExW(path, 0, &big, NULL, 1) == 0 && !big);
    path[0] = 0; wcat(path, g_dir); wcat(path, L"icons_bad_data.exe");
    check("extract_icon_bad_data", ExtractIconExW(path, 0, &big, NULL, 1) == 0 && !big && ExtractIconW(g_inst, path, 0) == NULL);
    /* each file read is released afterwards, so any number of files can be read */
    int all = 1;
    for (int i = 0; i < 20; i++) {
        WCHAR num[4] = { (WCHAR)('0' + i / 10), (WCHAR)('0' + i % 10), 0 };
        path[0] = 0; wcat(path, g_dir); wcat(path, L"icons_copy_"); wcat(path, i < 10 ? num + 1 : num); wcat(path, L".exe");
        if (ExtractIconExW(path, -1, NULL, NULL, 0) != 3) all = 0;
    }
    check("extract_icon_many_files", all);
    /* a path with a folder names that file, even when a loaded DLL has its name */
    path[0] = 0; wcat(path, g_dir); wcat(path, L"other\\math_helper.dll");
    check_num("extract_icon_named_path", helper_add(1, 2) == 3 && ExtractIconExW(path, -1, NULL, NULL, 0) == 3
              && ExtractIconExW(L"math_helper.dll", -1, NULL, NULL, 0) == 0, ExtractIconExW(path, -1, NULL, NULL, 0));
    /* a standalone .ico file holds one icon */
    path[0] = 0; wcat(path, g_dir); wcat(path, L"sizes_file.ico");
    big = small = NULL;
    check_num("extract_icon_ico_count", ExtractIconExW(path, -1, NULL, NULL, 0) == 1, ExtractIconExW(path, -1, NULL, NULL, 0));
    check("extract_icon_ico", ExtractIconExW(path, 0, &big, &small, 1) == 1
          && icon_width(big) == GetSystemMetrics(SM_CXICON) && icon_width(small) == GetSystemMetrics(SM_CXSMICON));
    DestroyIcon(big); DestroyIcon(small);
    h = ExtractIconW(g_inst, path, 0);
    check("extract_icon_ico_one", h && icon_width(h) == GetSystemMetrics(SM_CXICON) && ExtractIconW(g_inst, path, 1) == NULL);
    DestroyIcon(h);
    /* a missing file: UINT_MAX and ERROR_FILE_NOT_FOUND, unlike a file with no icons */
    SetLastError(0);
    UINT r = ExtractIconExW(L"C:\\no\\such\\file.exe", 0, &big, NULL, 1);
    check_num("extract_icon_missing_file", r == UINT_MAX && GetLastError() == ERROR_FILE_NOT_FOUND, r);
    SetLastError(0);
    check("extract_icon_missing_count", ExtractIconExW(L"C:\\no\\such\\file.exe", -1, NULL, NULL, 0) == UINT_MAX
          && GetLastError() == ERROR_FILE_NOT_FOUND
          && ExtractIconW(g_inst, L"C:\\no\\such\\file.exe", 0) == NULL
          && ExtractIconW(g_inst, L"C:\\no\\such\\file.exe", (UINT)-1) == NULL);
}

/* WinINet: a read before the request was sent clears the byte count, and HttpQueryInfo answers
   with the documented ids and the NUL-separated raw headers. RT_FIXTURE_HTTP_URL is a local
   responder the test runner starts. WinINet runs on NSURLSession, so off macOS every call
   fails and the test runner sets ROSETTOST_TEST_NO_INET there. */
static void inet(void) {
    HINTERNET s = InternetOpenW(L"rt-fixture", INTERNET_OPEN_TYPE_DIRECT, NULL, NULL, 0);
    DWORD e = GetLastError();
    if (GetEnvironmentVariableW(L"ROSETTOST_TEST_NO_INET", NULL, 0)) {
        check_num("inet_open_refused", s == NULL && e == ERROR_INTERNET_INTERNAL_ERROR, e);
        put("skip inet_read_unsent inet_open_url: no WinINet on this host\n");
        return;
    }
    HINTERNET c = s ? InternetConnectW(s, L"127.0.0.1", 80, NULL, NULL, INTERNET_SERVICE_HTTP, 0, 0) : NULL;
    HINTERNET r = c ? HttpOpenRequestW(c, L"GET", L"/", NULL, NULL, NULL, 0, 0) : NULL;
    char b[8];
    DWORD n = 77;
    check("inet_read_unsent", r && !InternetReadFile(r, b, sizeof(b), &n) && n == 0);
    if (r) InternetCloseHandle(r);
    if (c) InternetCloseHandle(c);
    WCHAR url[128];
    DWORD k = GetEnvironmentVariableW(L"RT_FIXTURE_HTTP_URL", url, 128);
    HINTERNET u = s && k && k < 128 ? InternetOpenUrlW(s, url, NULL, 0, INTERNET_FLAG_RELOAD, 0) : NULL;
    check("inet_open_url", u != NULL);
    if (u) {
        WCHAR v[64];
        DWORD len = sizeof(v);
        check("inet_server", HttpQueryInfoW(u, HTTP_QUERY_SERVER, v, &len, NULL) && wseq(v, L"rt-test"));
        len = sizeof(v);
        check("inet_set_cookie", HttpQueryInfoW(u, HTTP_QUERY_SET_COOKIE, v, &len, NULL) && wseq(v, L"a=b"));
        static WCHAR raw[512];
        len = sizeof(raw);
        BOOL ok = HttpQueryInfoW(u, HTTP_QUERY_RAW_HEADERS, raw, &len, NULL);
        /* entries end with a NUL each, and the list with one more */
        int entries = 0, cookie = 0;
        DWORD i = 0, units = len / 2;
        while (ok && i < units && raw[i]) {
            if (wseq(raw + i, L"Set-Cookie: a=b")) cookie = 1;
            while (i < units && raw[i]) i++;
            i++;
            entries++;
        }
        check("inet_raw_headers", ok && entries >= 3 && cookie && i == units && raw[units] == 0 && raw[units - 1] == 0);
        InternetCloseHandle(u);
    }
    if (s) InternetCloseHandle(s);
}

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    g_inst = GetModuleHandleW(NULL);
    DWORD n = GetModuleFileNameW(NULL, g_dir, MAX_PATH);
    while (n && g_dir[n - 1] != '\\') n--;
    g_dir[n] = 0;
    icons();
    icon_files();
    bitmaps();
    dark_mode_and_shell();
    strings();
    dialogs();
    clip_regions();
    shell();
    windowed();
    inet();
    finish("gui_res");
}
