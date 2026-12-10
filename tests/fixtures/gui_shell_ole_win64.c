/* The shell, OLE and user32 extras that Notepad2 and Notepad++ import: wsprintf against the
   outputs of Windows' own formatter, URL cracking, GUID strings, the shell folder objects, file
   operations, frame controls drawn pixel by pixel, the menu bar, printing failures, OLE drag and
   drop and synthetic input. Runs headless (ROSETTOST_HEADLESS_GUI=1) in a scratch folder, with
   ROSETTOST_TEST_TRASH_DIR standing in for the Trash. */
#define _WIN32_WINNT 0x0A00
#define COBJMACROS
#include "glue_common.h"
#include <stdarg.h>
#include <ole2.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <wininet.h>
#include <sensapi.h>
#include <wintrust.h>
#include <softpub.h>

static void wput(const WCHAR *w) {
    char b[1024]; int i = 0;
    while (*w && i < 1000) { b[i++] = *w < 0x80 ? (char)*w : '?'; w++; }
    b[i] = 0;
    put(b);
}
static void check_w(const char *name, const WCHAR *got, const WCHAR *want) {
    int ok = got && wseq(got, want);
    check(name, ok);
    if (!ok) { put("  got  ["); if (got) wput(got); put("]\n  want ["); wput(want); put("]\n"); }
}
static void check_hr(const char *name, HRESULT got, HRESULT want) { check_num(name, got == want, (unsigned long)got); }
static int wlen(const WCHAR *s) { int n = 0; while (s[n]) n++; return n; }
static void wcat(WCHAR *d, const WCHAR *s) { while (*d) d++; while (*s) *d++ = *s++; *d = 0; }
static void wcpy(WCHAR *d, const WCHAR *s) { while ((*d++ = *s++)) {} }
static int bytes_differ(const void *a, const void *b, int n) {
    const unsigned char *x = a, *y = b;
    for (int i = 0; i < n; i++) if (x[i] != y[i]) return 1;
    return 0;
}

/* ---- wsprintf ---- */
static int vfmt(WCHAR *b, const WCHAR *f, ...) {
    va_list a;
    va_start(a, f);
    int n = wvsprintfW(b, f, a);
    va_end(a);
    return n;
}
static void test_wsprintf(void) {
    static WCHAR b[2048];
    static char a[256];
    int n = wsprintfW(b, L"%d|%u|%x|%X|%5d|%-5d|%05d|%.3d|%i", 42, 42u, 255u, 255u, 42, 42, 42, 7, -12);
    check_w("wsprintf_numbers", b, L"42|42|ff|FF|   42|42   |00042|007|-12");
    check_num("wsprintf_returns_length", n == wlen(b), (unsigned)n);
    wsprintfW(b, L"%s|%S|%c|%C|%ls|%hs|%lc|%hc", L"wide", "ansi", L'W', 'A', L"l", "h", L'x', 'y');
    check_w("wsprintf_strings_and_chars", b, L"wide|ansi|W|A|l|h|x|y");
    wsprintfW(b, L"%#x|%#X|%I64d|%I64x|%lu|%u", 255u, 255u, (LONGLONG)1 << 40, 0x123456789abcULL, 4000000000u, (unsigned)-1);
    check_w("wsprintf_prefix_and_64bit", b, L"0xff|0XFF|1099511627776|123456789abc|4000000000|4294967295");
    wsprintfW(b, L"[%s]", (WCHAR *)NULL);
    check_w("wsprintf_null_string", b, L"[(null)]");
    wsprintfW(b, L"%.2s|%5.1s|%-4s|%3s", L"abcdef", L"xyz", L"ab", L"long");
    check_w("wsprintf_width_precision", b, L"ab|    x|ab  |long");
    wsprintfW(b, L"%d%%|%y|%", 5);
    check_w("wsprintf_percent_and_unknown", b, L"5%|y|");
    /* user32 stops at 1024 characters with the NUL */
    static WCHAR big[1501];
    for (int i = 0; i < 1500; i++) big[i] = (WCHAR)('a' + i % 26);
    big[1500] = 0;
    n = wsprintfW(b, L"%s", big);
    check_num("wsprintf_1024_limit", n == 1023 && b[1023] == 0 && b[1022] == big[1022], (unsigned)n);
    /* %.8s reads at most 8 characters: the field ends at a page nothing may read */
    BYTE *pg = (BYTE *)VirtualAlloc(NULL, 65536, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    DWORD oldp;
    /* 32 KiB in, a boundary for 4 KiB pages and for the Mac's 16 KiB ones */
    BOOL guarded = pg && VirtualProtect(pg + 32768, 32768, PAGE_NOACCESS, &oldp);
    check("guard_page", guarded);
    if (guarded) {
        WCHAR *wf = (WCHAR *)(pg + 32768 - 16);
        char *af = (char *)(pg + 32768 - 8);
        for (int k = 0; k < 8; k++) { wf[k] = (WCHAR)('A' + k); }
        wsprintfW(b, L"[%.8s]", wf);
        check_w("wsprintf_precision_bounds_read", b, L"[ABCDEFGH]");
        for (int k = 0; k < 8; k++) af[k] = (char)('a' + k);
        wsprintfA(a, "[%.8s]", af);
        check("wsprintfa_precision_bounds_read", seq(a, "[abcdefgh]"));
        /* the same with the argument in the other width, which converts as it reads */
        wsprintfW(b, L"[%.8S]", af);
        check_w("wsprintf_precision_bounds_read_narrow_arg", b, L"[abcdefgh]");
        for (int k = 0; k < 8; k++) { wf[k] = (WCHAR)('A' + k); }
        wsprintfA(a, "[%.8S]", wf);
        check("wsprintfa_precision_bounds_read_wide_arg", seq(a, "[ABCDEFGH]"));
    }
    n = wsprintfA(a, "%s-%S-%d-%c-%C", "a", L"b", -7, 'z', L'Q');
    check("wsprintfa_mixed", seq(a, "a-b--7-z-Q") && n == 10);
    if (!seq(a, "a-b--7-z-Q")) { put("  got "); put(a); put("\n"); }
    vfmt(b, L"%s=%d (%04X)", L"key", 99, 0xBEEFu);
    check_w("wvsprintf_va_list", b, L"key=99 (BEEF)");
}

/* ---- InternetCrackUrl ---- */
static void test_crack_url(void) {
    const WCHAR *url = L"http://user:pw@www.example.com:8080/dir/page.html?x=1#frag";
    URL_COMPONENTSW uc;
    zero(&uc, sizeof uc);
    uc.dwStructSize = sizeof uc;
    uc.dwSchemeLength = uc.dwHostNameLength = uc.dwUserNameLength = uc.dwPasswordLength = 1;
    uc.dwUrlPathLength = uc.dwExtraInfoLength = 1;
    BOOL ok = InternetCrackUrlW(url, 0, 0, &uc);
    check("crackurl_pointers", ok && uc.nScheme == INTERNET_SCHEME_HTTP && uc.nPort == 8080 &&
                                   uc.lpszScheme == url && uc.dwSchemeLength == 4 &&
                                   uc.lpszUserName == url + 7 && uc.dwUserNameLength == 4 &&
                                   uc.lpszPassword == url + 12 && uc.dwPasswordLength == 2 &&
                                   uc.lpszHostName == url + 15 && uc.dwHostNameLength == 15 &&
                                   uc.lpszUrlPath == url + 35 && uc.dwUrlPathLength == 14 &&
                                   uc.lpszExtraInfo == url + 49 && uc.dwExtraInfoLength == 9);
    WCHAR host[64], path[64], extra[64];
    zero(&uc, sizeof uc);
    uc.dwStructSize = sizeof uc;
    uc.lpszHostName = host; uc.dwHostNameLength = 64;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 64;
    uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = 64;
    ok = InternetCrackUrlW(L"https://Example.org", 0, 0, &uc);
    {
        WCHAR p2[64];
        URL_COMPONENTSW u2;
        zero(&u2, sizeof u2);
        u2.dwStructSize = sizeof u2;
        u2.lpszUrlPath = p2; u2.dwUrlPathLength = 64;
        BOOL ok2 = InternetCrackUrlW(L"http://h/find?q=abc#top", 0, 0, &u2);
        check("crackurl_path_keeps_query", ok2 && wseq(p2, L"/find?q=abc#top") && u2.dwUrlPathLength == 15);
    }
    check("crackurl_default_port", ok && uc.nScheme == INTERNET_SCHEME_HTTPS && uc.nPort == 443 && uc.dwUrlPathLength == 0 && uc.dwExtraInfoLength == 0);
    check_w("crackurl_copied_host", host, L"Example.org");
    check_num("crackurl_copied_host_length", uc.dwHostNameLength == 11, uc.dwHostNameLength);
    zero(&uc, sizeof uc);
    uc.dwStructSize = sizeof uc;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 64;
    ok = InternetCrackUrlW(L"ftp://h/a%20b/c", 0, ICU_DECODE, &uc);
    check("crackurl_decode", ok && uc.nPort == 21);
    check_w("crackurl_decoded_path", path, L"/a b/c");
    WCHAR tiny[4];
    zero(&uc, sizeof uc);
    uc.dwStructSize = sizeof uc;
    uc.lpszHostName = tiny; uc.dwHostNameLength = 4;
    SetLastError(0);
    ok = InternetCrackUrlW(L"http://example.com/", 0, 0, &uc);
    check_num("crackurl_small_buffer", !ok && GetLastError() == ERROR_INSUFFICIENT_BUFFER && uc.dwHostNameLength == 12, GetLastError());
    zero(&uc, sizeof uc);
    uc.dwStructSize = sizeof uc;
    uc.dwHostNameLength = 1;
    ok = InternetCrackUrlW(L"nocolon", 0, 0, &uc);
    check_num("crackurl_no_scheme", !ok && GetLastError() == ERROR_INTERNET_UNRECOGNIZED_SCHEME, GetLastError());
    uc.dwStructSize = 10;
    ok = InternetCrackUrlW(L"http://x/", 0, 0, &uc);
    check_num("crackurl_bad_struct_size", !ok && GetLastError() == ERROR_INVALID_PARAMETER, GetLastError());
}

/* ---- GUIDs ---- */
/* The desktop is the root of the shell namespace: its location is the empty item ID list, whose
   path is the desktop folder. */
static void test_desktop_location(void) {
    LPITEMIDLIST desk = NULL;
    check_hr("folderlocation_desktop", SHGetFolderLocation(NULL, CSIDL_DESKTOP, NULL, 0, &desk), S_OK);
    check("desktop_is_empty_id_list", desk && desk->mkid.cb == 0);
    /* The test sets HOME; its Desktop is HOME's Windows path plus \Desktop, C:\Desktop for "/" */
    static WCHAR from_pidl[MAX_PATH], want[MAX_PATH];
    static char home[MAX_PATH];
    DWORD hn = GetEnvironmentVariableA("HOME", home, MAX_PATH);
    while (hn && home[hn - 1] == '/') hn--;
    int i = 0;
    want[i++] = 'C'; want[i++] = ':';
    for (DWORD k = 0; k < hn; k++) want[i++] = home[k] == '/' ? '\\' : (WCHAR)home[k];
    want[i] = 0;
    wcat(want, L"\\Desktop");
    from_pidl[0] = 0;
    if (desk) SHGetPathFromIDListW(desk, from_pidl);
    check_w("desktop_id_list_path", from_pidl, want);
    CoTaskMemFree(desk);
    desk = NULL;
    check_hr("special_folderlocation_desktop", SHGetSpecialFolderLocation(NULL, CSIDL_DESKTOP, &desk), S_OK);
    check("special_desktop_is_empty", desk && desk->mkid.cb == 0);
    CoTaskMemFree(desk);
}

static void test_guids(void) {
    static const GUID g = { 0x6B29FC40, 0xCA47, 0x1067, { 0xB3, 0x1D, 0x00, 0xDD, 0x01, 0x06, 0x62, 0xDA } };
    WCHAR b[64];
    int n = StringFromGUID2(&g, b, 64);
    check_num("stringfromguid2_length", n == 39, (unsigned)n);
    check_w("stringfromguid2_text", b, L"{6B29FC40-CA47-1067-B31D-00DD010662DA}");
    check_num("stringfromguid2_small_buffer", StringFromGUID2(&g, b, 38) == 0, 0);
    CLSID c;
    memset(&c, 0xAB, sizeof c);
    HRESULT hr = CLSIDFromProgID(L"Rosettost.NoSuchClass", &c);
    const unsigned char *cb = (const unsigned char *)&c;
    int zeroed = 1;
    for (int i = 0; i < 16; i++) if (cb[i]) zeroed = 0;
    check_hr("clsidfromprogid_unknown", hr, CO_E_CLASSSTRING);
    check("clsidfromprogid_clsid_null", zeroed);
    GUID a1, a2;
    check("cocreateguid", CoCreateGuid(&a1) == S_OK && CoCreateGuid(&a2) == S_OK && bytes_differ(&a1, &a2, 16) &&
                              (a1.Data3 >> 12) == 4 && (a1.Data4[0] & 0xC0) == 0x80);
}

/* ---- the scratch folder ---- */
static WCHAR g_dir[MAX_PATH];

static void make_file(const WCHAR *name, const char *text) {
    static WCHAR p[MAX_PATH];
    wcpy(p, g_dir); wcat(p, L"\\"); wcat(p, name);
    HANDLE f = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD w;
    WriteFile(f, text, slen(text), &w, NULL);
    CloseHandle(f);
}
static int exists(const WCHAR *name) {
    static WCHAR p[MAX_PATH];
    wcpy(p, g_dir); wcat(p, L"\\"); wcat(p, name);
    return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
}
static int content_is(const WCHAR *name, const char *text) {
    static WCHAR p[MAX_PATH];
    static char buf[256];
    wcpy(p, g_dir); wcat(p, L"\\"); wcat(p, name);
    HANDLE f = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    DWORD n = 0;
    ReadFile(f, buf, sizeof buf - 1, &n, NULL);
    CloseHandle(f);
    buf[n] = 0;
    return seq(buf, text);
}
static void in_dir(WCHAR *out, const WCHAR *name) { wcpy(out, g_dir); wcat(out, L"\\"); wcat(out, name); }
/* A double-NUL list of one path in the scratch folder. */
static void list1(WCHAR *out, const WCHAR *name) { in_dir(out, name); out[wlen(out) + 1] = 0; }

/* Paths are in the scratch folder; a `to` starting with '=' is passed as it is. */
static int fileop(UINT func, const WCHAR *from, const WCHAR *to, FILEOP_FLAGS flags) {
    static WCHAR f[2 * MAX_PATH], t[2 * MAX_PATH];
    zero(f, sizeof f); zero(t, sizeof t);
    list1(f, from);
    if (to && to[0] == '=') wcpy(t, to + 1);
    else if (to) list1(t, to);
    SHFILEOPSTRUCTW op;
    zero(&op, sizeof op);
    op.wFunc = func;
    op.pFrom = f;
    op.pTo = to ? t : NULL;
    op.fFlags = flags | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
    return SHFileOperationW(&op);
}

/* Draws image i of il at (0, 0) of the 32x32 DIB px selected into dc, over a fill color. */
static void draw_cell(HIMAGELIST il, int i, HDC dc, DWORD *px) {
    for (int k = 0; k < 32 * 32; k++) px[k] = 0x00123456u;
    ImageList_Draw(il, i, dc, 0, 0, ILD_NORMAL);
    GdiFlush();
}
static HDC new_dib_dc(DWORD **px, HBITMAP *bm) {
    HDC dc = CreateCompatibleDC(NULL);
    BITMAPINFO bi;
    zero(&bi, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = 32;
    bi.bmiHeader.biHeight = -32;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    *px = NULL;
    *bm = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, (void **)px, NULL, 0);
    SelectObject(dc, *bm);
    return dc;
}
static DWORD sysil_attr_index(const WCHAR *name, UINT flags) {
    SHFILEINFOW f;
    zero(&f, sizeof f);
    if (!SHGetFileInfoW(name, FILE_ATTRIBUTE_NORMAL, &f, sizeof f, SHGFI_SYSICONINDEX | SHGFI_USEFILEATTRIBUTES | flags)) return (DWORD)-1;
    return (DWORD)f.iIcon;
}
/* Looks up file types the list hasn't seen yet, which appends to both lists. It starts after
   the main thread's first draw, so the two overlap however the threads are scheduled. */
static volatile LONG g_sysil_adding, g_sysil_drawn;
static DWORD WINAPI sysil_adder(void *arg) {
    (void)arg;
    while (!g_sysil_drawn) Sleep(0);
    WCHAR name[32];
    for (int k = 0; k < 600; k++) {
        wsprintfW(name, L"f.grow%d", k);
        sysil_attr_index(name, 0);
    }
    InterlockedExchange(&g_sysil_adding, 0);
    return 0;
}

/* The system image list: SHGetFileInfo(SHGFI_SYSICONINDEX) returns the process's small or large
   list and the item's index in it, the same in both and the same for items of one kind, as file
   managers such as 7-Zip's use it for their list views. */
static void test_system_image_list(void) {
    make_file(L"sysil_a.txt", "a");
    make_file(L"sysil_b.txt", "b");
    static WCHAR a[MAX_PATH], b[MAX_PATH];
    in_dir(a, L"sysil_a.txt");
    in_dir(b, L"sysil_b.txt");
    /* the first lookup finds one image-list slot free, too few for both lists; once more are free,
       lookups work */
    static HIMAGELIST fill[1100];
    int nfill = 0;
    while (nfill < 1100 && (fill[nfill] = ImageList_Create(1, 1, ILC_COLOR32, 1, 1))) nfill++;
    if (nfill) ImageList_Destroy(fill[--nfill]);
    static SHFILEINFOW fp, fi;
    zero(&fp, sizeof fp);
    SHGetFileInfoW(a, 0, &fp, sizeof fp, SHGFI_SYSICONINDEX | SHGFI_SMALLICON);
    while (nfill) ImageList_Destroy(fill[--nfill]);
    static SHFILEINFOW fa, fb, fd, fl, fv;
    zero(&fa, sizeof fa); zero(&fb, sizeof fb); zero(&fd, sizeof fd); zero(&fl, sizeof fl); zero(&fv, sizeof fv);
    HIMAGELIST small = (HIMAGELIST)SHGetFileInfoW(a, 0, &fa, sizeof fa, SHGFI_SYSICONINDEX | SHGFI_SMALLICON);
    HIMAGELIST small2 = (HIMAGELIST)SHGetFileInfoW(b, 0, &fb, sizeof fb, SHGFI_SYSICONINDEX | SHGFI_SMALLICON);
    HIMAGELIST small3 = (HIMAGELIST)SHGetFileInfoW(g_dir, 0, &fd, sizeof fd, SHGFI_SYSICONINDEX | SHGFI_SMALLICON);
    HIMAGELIST large = (HIMAGELIST)SHGetFileInfoW(a, 0, &fl, sizeof fl, SHGFI_SYSICONINDEX);
    HIMAGELIST virt = (HIMAGELIST)SHGetFileInfoW(L"nowhere.txt", FILE_ATTRIBUTE_NORMAL, &fv, sizeof fv,
                                                SHGFI_SYSICONINDEX | SHGFI_SMALLICON | SHGFI_USEFILEATTRIBUTES);
    check("sysil_small", small != NULL && small2 == small && small3 == small && virt == small && large != NULL && large != small);
    int cx = 0, cy = 0, lx = 0, ly = 0;
    check("sysil_sizes", ImageList_GetIconSize(small, &cx, &cy) && cx == GetSystemMetrics(SM_CXSMICON) && cy == GetSystemMetrics(SM_CYSMICON) &&
                             ImageList_GetIconSize(large, &lx, &ly) && lx == GetSystemMetrics(SM_CXICON));
    check("sysil_same_kind_same_index", fa.iIcon == fb.iIcon && fv.iIcon == fa.iIcon && fl.iIcon == fa.iIcon);
    check("sysil_folder_differs", fd.iIcon != fa.iIcon);
    check_num("sysil_indexes_in_list", ImageList_GetImageCount(small) > fa.iIcon && ImageList_GetImageCount(small) > fd.iIcon &&
              ImageList_GetImageCount(large) == ImageList_GetImageCount(small), (unsigned)ImageList_GetImageCount(small));
    /* asking for the icon too keeps the index */
    zero(&fi, sizeof fi);
    SHGetFileInfoW(g_dir, 0, &fi, sizeof fi, SHGFI_SYSICONINDEX | SHGFI_ICON | SHGFI_SMALLICON);
    check_num("sysil_icon_keeps_index", fi.iIcon == fd.iIcon && fi.hIcon != NULL, (unsigned)fi.iIcon);
    if (fi.hIcon) DestroyIcon(fi.hIcon);
    /* the type comes from the last path component, whichever slash ends the folder */
    DWORD s1 = sysil_attr_index(L"more.files\\noext", SHGFI_SMALLICON), s2 = sysil_attr_index(L"more.files/noext", SHGFI_SMALLICON);
    check_num("sysil_last_component", s1 != (DWORD)-1 && s1 == s2 && s2 == sysil_attr_index(L"plain", SHGFI_SMALLICON), s2);
    /* the icon draws */
    static DWORD ref[32 * 32];
    DWORD *px;
    HBITMAP bm;
    HDC dc = new_dib_dc(&px, &bm);
    draw_cell(small, fd.iIcon, dc, px);
    int changed = 0;
    for (int i = 0; i < 32 * 32; i++) if ((px[i] & 0xFFFFFFu) != 0x00123456u) changed++;
    check_num("sysil_icon_draws", changed > 20, (unsigned)changed);
    /* attribute-only lookups (7-Zip's) show the type's icon, where the host has file types */
    if (!GetEnvironmentVariableW(L"ROSETTOST_TEST_NO_ASSOC", NULL, 0)) {
        draw_cell(small, (int)sysil_attr_index(L"pic.png", SHGFI_SMALLICON), dc, px);
        for (int i = 0; i < 32 * 32; i++) ref[i] = px[i];
        draw_cell(small, (int)sysil_attr_index(L"doc.rtf", SHGFI_SMALLICON), dc, px);
        check("sysil_type_icons_by_extension", bytes_differ(ref, px, sizeof ref));
    }
    /* a type whose icon can't be made in one size is added to neither list, and the next ones
       still get the same index in both */
    static HICON icons[8300];
    BYTE andb[4] = {0xFF, 0xFF, 0xFF, 0xFF}, xorb[4] = {0, 0, 0, 0};
    int nic = 0;
    while (nic < 8300 && (icons[nic] = CreateIcon(NULL, 1, 1, 1, 1, andb, xorb))) nic++;
    if (nic) DestroyIcon(icons[--nic]);
    sysil_attr_index(L"x.sysilfull", SHGFI_SMALLICON);
    while (nic) DestroyIcon(icons[--nic]);
    DWORD next = sysil_attr_index(L"x.sysilnext", SHGFI_SMALLICON);
    check_num("sysil_counts_stay_equal", next != (DWORD)-1 && ImageList_GetImageCount(small) == ImageList_GetImageCount(large) &&
              (int)next < ImageList_GetImageCount(small), next);
    /* drawing from the list while another thread grows it */
    draw_cell(large, fd.iIcon, dc, px);
    for (int i = 0; i < 32 * 32; i++) ref[i] = px[i];
    g_sysil_adding = 1;
    HANDLE t = CreateThread(NULL, 0, sysil_adder, NULL, 0, NULL);
    int draws = 0, wrong = 0;
    while (t && g_sysil_adding) {
        draw_cell(large, fd.iIcon, dc, px);
        draws++;
        if (bytes_differ(ref, px, sizeof ref)) wrong++;
        InterlockedExchange(&g_sysil_drawn, 1);
    }
    if (t) {
        WaitForSingleObject(t, INFINITE);
        CloseHandle(t);
    }
    check_num("sysil_draws_while_growing", t && draws > 0 && wrong == 0, (unsigned)wrong);
    DeleteDC(dc);
    DeleteObject(bm);
}

static void test_file_operations(void) {
    make_file(L"a.txt", "hello");
    { WCHAR p[MAX_PATH]; in_dir(p, L"sub"); CreateDirectoryW(p, NULL); }
    check_num("fileop_copy", fileop(FO_COPY, L"a.txt", L"b.txt", 0) == 0 && content_is(L"b.txt", "hello") && exists(L"a.txt"), 0);
    check_num("fileop_copy_onto_itself_renames", fileop(FO_COPY, L"a.txt", L"a.txt", FOF_RENAMEONCOLLISION) == 0 && exists(L"a - Copy.txt"), 0);
    check_num("fileop_copy_onto_itself_fails", fileop(FO_COPY, L"a.txt", L"a.txt", 0) == 0x71, 0); /* DE_SAMEFILE */
    check("fileop_move_into_folder", fileop(FO_MOVE, L"b.txt", L"sub", 0) == 0 && !exists(L"b.txt") && exists(L"sub\\b.txt"));
    check("fileop_rename_bare_name", fileop(FO_RENAME, L"sub\\b.txt", L"=c.txt", 0) == 0 && exists(L"sub\\c.txt") && !exists(L"sub\\b.txt"));
    check("fileop_copy_folder", fileop(FO_COPY, L"sub", L"sub2", 0) == 0 && exists(L"sub2\\c.txt"));
    make_file(L"x.tmp", "1");
    make_file(L"y.tmp", "2");
    check("fileop_delete_pattern", fileop(FO_DELETE, L"*.tmp", NULL, 0) == 0 && !exists(L"x.tmp") && !exists(L"y.tmp") && exists(L"a.txt"));
    check("fileop_delete_missing", fileop(FO_DELETE, L"nothing.here", NULL, 0) == ERROR_FILE_NOT_FOUND);
    /* FOF_ALLOWUNDO goes to the Trash (the test folder standing in for it) */
    static char trash[MAX_PATH];
    DWORD tn = GetEnvironmentVariableA("ROSETTOST_TEST_TRASH_DIR", trash, MAX_PATH);
    static WCHAR tw[MAX_PATH];
    int i = 0;
    tw[i++] = 'C'; tw[i++] = ':';
    for (DWORD k = 0; k < tn; k++) tw[i++] = trash[k] == '/' ? '\\' : (WCHAR)trash[k];
    tw[i] = 0;
    wcat(tw, L"\\a - Copy.txt");
    check("fileop_delete_to_trash", tn && fileop(FO_DELETE, L"a - Copy.txt", NULL, FOF_ALLOWUNDO) == 0 && !exists(L"a - Copy.txt") &&
                                        GetFileAttributesW(tw) != INVALID_FILE_ATTRIBUTES);
    /* several sources into a folder that does not exist yet */
    static WCHAR f[4 * MAX_PATH], t[2 * MAX_PATH];
    zero(f, sizeof f); zero(t, sizeof t);
    in_dir(f, L"a.txt");
    in_dir(f + wlen(f) + 1, L"sub\\c.txt");
    list1(t, L"made");
    SHFILEOPSTRUCTW op;
    zero(&op, sizeof op);
    op.wFunc = FO_COPY; op.pFrom = f; op.pTo = t; op.fFlags = FOF_NOCONFIRMATION | FOF_NOCONFIRMMKDIR | FOF_SILENT;
    check("fileop_many_into_new_folder", SHFileOperationW(&op) == 0 && exists(L"made\\a.txt") && exists(L"made\\c.txt"));
    check("fileop_delete_tree", fileop(FO_DELETE, L"sub2", NULL, 0) == 0 && !exists(L"sub2"));

    /* the checks below work in "ops" (the runner makes "ops\\ro" read-only) */
    { WCHAR p[MAX_PATH]; in_dir(p, L"ops"); CreateDirectoryW(p, NULL); }
    /* the same file under another spelling is the same file: on a case-insensitive volume
       nothing is replaced */
    make_file(L"ops\\case.txt", "hello");
    if (exists(L"ops\\CASE.TXT"))
        check_num("fileop_copy_alias_samefile", fileop(FO_COPY, L"ops\\case.txt", L"ops\\CASE.TXT", 0) == 0x71 && content_is(L"ops\\case.txt", "hello"), 0);
    /* FOF_NORECURSION: a folder with files in it isn't deleted, and a pattern leaves subfolders alone */
    { WCHAR p[MAX_PATH]; in_dir(p, L"ops\\nr"); CreateDirectoryW(p, NULL); in_dir(p, L"ops\\nr2"); CreateDirectoryW(p, NULL); in_dir(p, L"ops\\nr2\\d"); CreateDirectoryW(p, NULL); }
    make_file(L"ops\\nr\\x.txt", "x");
    make_file(L"ops\\nr2\\f.txt", "f");
    make_file(L"ops\\nr2\\d\\g.txt", "g");
    check("fileop_norecursion_folder", fileop(FO_DELETE, L"ops\\nr", NULL, FOF_NORECURSION) != 0 && exists(L"ops\\nr\\x.txt"));
    check("fileop_norecursion_pattern", fileop(FO_DELETE, L"ops\\nr2\\*", NULL, FOF_NORECURSION) == 0 && !exists(L"ops\\nr2\\f.txt") && exists(L"ops\\nr2\\d\\g.txt"));
    /* a move that fails keeps the file it would have replaced */
    if (exists(L"ops\\ro\\f.txt")) {
        make_file(L"ops\\keep.txt", "keep");
        check("fileop_failed_move_keeps_destination", fileop(FO_MOVE, L"ops\\ro\\f.txt", L"ops\\keep.txt", 0) != 0 && content_is(L"ops\\keep.txt", "keep") && exists(L"ops\\ro\\f.txt"));
    }
}

/* ---- the shell namespace ---- */
static const GUID k_iid_shell_folder = { 0x000214E6, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };
static const GUID k_iid_shell_item = { 0x43826D1E, 0xE718, 0x42EE, { 0xBC, 0x55, 0xA1, 0xE2, 0x61, 0xC3, 0x7B, 0xFE } };

/* "This PC" (CSIDL_DRIVES), a virtual folder with no file system path, as Double Commander's
   shell file source reads it at startup. */
static void test_this_pc(void) {
    IShellFolder *desk = NULL, *pc = NULL;
    if (SHGetDesktopFolder(&desk) != S_OK || !desk) return;
    LPITEMIDLIST drives = NULL;
    check_hr("folderlocation_drives", SHGetFolderLocation(NULL, CSIDL_DRIVES, NULL, 0, &drives), S_OK);
    if (!drives) { IShellFolder_Release(desk); return; }
    STRRET sr;
    static WCHAR name[MAX_PATH], path[MAX_PATH];
    check_hr("drives_infolder", IShellFolder_GetDisplayNameOf(desk, drives, SHGDN_INFOLDER, &sr), S_OK);
    StrRetToBufW(&sr, drives, name, MAX_PATH);
    check_w("drives_name", name, L"This PC");
    IShellFolder_GetDisplayNameOf(desk, drives, SHGDN_FORPARSING, &sr);
    StrRetToBufW(&sr, drives, name, MAX_PATH);
    check_w("drives_parsing_name", name, L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}");
    path[0] = 'x';
    check("drives_has_no_path", !SHGetPathFromIDListW(drives, path) && path[0] == 0);
    ULONG at = SFGAO_FOLDER | SFGAO_FILESYSTEM | SFGAO_HASSUBFOLDER;
    IShellFolder_GetAttributesOf(desk, 1, (LPCITEMIDLIST *)&drives, &at);
    check_num("drives_attributes", at == (SFGAO_FOLDER | SFGAO_HASSUBFOLDER), at);
    LPITEMIDLIST parsed = NULL;
    ULONG eaten = 0;
    check_hr("drives_parse", IShellFolder_ParseDisplayName(desk, NULL, NULL, L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}", &eaten, &parsed, NULL), S_OK);
    check("drives_parse_same_item", parsed && HRESULT_CODE(IShellFolder_CompareIDs(desk, 0, parsed, drives)) == 0);
    CoTaskMemFree(parsed);
    /* SHParseDisplayName takes the same parsing name. */
    parsed = NULL;
    at = 0;
    check_hr("drives_shparse", SHParseDisplayName(L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}", NULL, &parsed, SFGAO_FOLDER | SFGAO_FILESYSTEM, &at), S_OK);
    check_num("drives_shparse_item", parsed && at == SFGAO_FOLDER && HRESULT_CODE(IShellFolder_CompareIDs(desk, 0, parsed, drives)) == 0, at);
    CoTaskMemFree(parsed);
    /* SHGetFileInfo describes the folder without looking for a file. */
    SHFILEINFOW sfi;
    zero(&sfi, sizeof(sfi));
    check_num("drives_file_info", SHGetFileInfoW((LPCWSTR)drives, 0, &sfi, sizeof(sfi), SHGFI_PIDL | SHGFI_ATTRIBUTES | SHGFI_DISPLAYNAME | SHGFI_TYPENAME) &&
                                      sfi.dwAttributes == (SFGAO_FOLDER | SFGAO_FILESYSANCESTOR | SFGAO_HASSUBFOLDER) &&
                                      wseq(sfi.szDisplayName, L"This PC") && wseq(sfi.szTypeName, L"System Folder"),
              sfi.dwAttributes);
    /* The desktop lists This PC among its folders, whatever the Desktop folder holds. */
    IEnumIDList *de = NULL;
    LPITEMIDLIST item;
    int desk_has_pc = 0;
    check_hr("desktop_enum", IShellFolder_EnumObjects(desk, NULL, SHCONTF_FOLDERS, &de), S_OK);
    while (de && IEnumIDList_Next(de, 1, &item, NULL) == S_OK) {
        if (HRESULT_CODE(IShellFolder_CompareIDs(desk, 0, item, drives)) == 0) desk_has_pc++;
        CoTaskMemFree(item);
    }
    if (de) IEnumIDList_Release(de);
    check_num("desktop_lists_this_pc", desk_has_pc == 1, (unsigned)desk_has_pc);
    check_hr("drives_bind", IShellFolder_BindToObject(desk, drives, NULL, &k_iid_shell_folder, (void **)&pc), S_OK);
    if (pc) {
        IEnumIDList *e = NULL;
        LPITEMIDLIST child;
        int n = 0, saw_c = 0;
        check_hr("drives_enum", IShellFolder_EnumObjects(pc, NULL, SHCONTF_FOLDERS, &e), S_OK);
        while (e && IEnumIDList_Next(e, 1, &child, NULL) == S_OK) {
            n++;
            static WCHAR shown[MAX_PATH];
            IShellFolder_GetDisplayNameOf(pc, child, SHGDN_INFOLDER, &sr);
            StrRetToBufW(&sr, child, shown, MAX_PATH);
            if (SHGetPathFromIDListW(child, path) && wseq(path, L"C:\\")) {
                saw_c = wseq(shown, L"Local Disk (C:)");
                /* This PC's ID joined to the drive's: its parent is This PC, which lists the drive */
                UINT a = 0, b = 0;
                while (((BYTE *)drives)[a] || ((BYTE *)drives)[a + 1]) a += *(USHORT *)((BYTE *)drives + a);
                while (((BYTE *)child)[b] || ((BYTE *)child)[b + 1]) b += *(USHORT *)((BYTE *)child + b);
                BYTE *joined = (BYTE *)CoTaskMemAlloc(a + b + 2);
                memcpy(joined, drives, a);
                memcpy(joined + a, child, b + 2);
                IShellFolder *parent = NULL;
                LPCITEMIDLIST last = NULL;
                IEnumIDList *pe = NULL;
                LPITEMIDLIST first = NULL;
                int parent_ok = SHBindToParent((LPCITEMIDLIST)joined, &k_iid_shell_folder, (void **)&parent, &last) == S_OK && parent &&
                                last == (LPCITEMIDLIST)(joined + a) && IShellFolder_EnumObjects(parent, NULL, SHCONTF_FOLDERS, &pe) == S_OK &&
                                pe && IEnumIDList_Next(pe, 1, &first, NULL) == S_OK && SHGetPathFromIDListW(first, path) && wseq(path, L"C:\\");
                check("drive_parent_is_this_pc", parent_ok);
                CoTaskMemFree(first);
                if (pe) IEnumIDList_Release(pe);
                if (parent) IShellFolder_Release(parent);
                CoTaskMemFree(joined);
            }
            CoTaskMemFree(child);
        }
        check_num("drives_lists_c", n == 1 && saw_c, (unsigned)n);
        if (e) IEnumIDList_Release(e);
        e = NULL;
        check("drives_no_files", IShellFolder_EnumObjects(pc, NULL, SHCONTF_NONFOLDERS, &e) == S_OK && e && IEnumIDList_Next(e, 1, &child, NULL) == S_FALSE);
        if (e) IEnumIDList_Release(e);
        IShellFolder_Release(pc);
    }
    /* Double Commander lists the drives through IShellFolder2. */
    static const GUID iid_shell_folder2 = { 0x93F2F68C, 0x1D1B, 0x11D3, { 0xA3, 0x0E, 0x00, 0xC0, 0x4F, 0x79, 0xAB, 0xD1 } };
    IShellFolder2 *pc2 = NULL, *desk2 = NULL;
    check_hr("drives_bind_folder2", IShellFolder_BindToObject(desk, drives, NULL, &iid_shell_folder2, (void **)&pc2), S_OK);
    if (pc2) {
        IEnumIDList *e = NULL;
        LPITEMIDLIST child = NULL;
        check("folder2_enum", IShellFolder2_EnumObjects(pc2, NULL, SHCONTF_FOLDERS | SHCONTF_STORAGE, &e) == S_OK && e && IEnumIDList_Next(e, 1, &child, NULL) == S_OK);
        CoTaskMemFree(child);
        if (e) IEnumIDList_Release(e);
        IShellFolder2_Release(pc2);
    }
    check_hr("desktop_qi_folder2", IShellFolder_QueryInterface(desk, &iid_shell_folder2, (void **)&desk2), S_OK);
    if (desk2) IShellFolder2_Release(desk2);
    CoTaskMemFree(drives);
    IShellFolder_Release(desk);
}

static void test_shell_folder(void) {
    make_file(L"one.txt", "12345");
    make_file(L".hidden", "x");
    IShellFolder *desk = NULL, *folder = NULL;
    check_hr("shgetdesktopfolder", SHGetDesktopFolder(&desk), S_OK);
    if (!desk) return;
    ULONG eaten = 0, attrs = SFGAO_FOLDER | SFGAO_FILESYSTEM;
    LPITEMIDLIST dir_pidl = NULL;
    HRESULT hr = IShellFolder_ParseDisplayName(desk, NULL, NULL, g_dir, &eaten, &dir_pidl, &attrs);
    check("parsedisplayname", hr == S_OK && dir_pidl && eaten == (ULONG)wlen(g_dir) && attrs == (SFGAO_FOLDER | SFGAO_FILESYSTEM));
    hr = IShellFolder_BindToObject(desk, dir_pidl, NULL, &k_iid_shell_folder, (void **)&folder);
    check_hr("bindtoobject", hr, S_OK);
    if (!folder) return;
    IEnumIDList *e = NULL;
    check_hr("enumobjects", IShellFolder_EnumObjects(folder, NULL, SHCONTF_FOLDERS | SHCONTF_NONFOLDERS, &e), S_OK);
    int count = 0, saw_one = 0, saw_hidden = 0, sub_is_folder = 0, one_size = 0, joined_ok = 0;
    LPITEMIDLIST child, one_pidl = NULL, sub_pidl = NULL;
    while (e && IEnumIDList_Next(e, 1, &child, NULL) == S_OK) {
        count++;
        STRRET sr;
        static WCHAR name[MAX_PATH];
        IShellFolder_GetDisplayNameOf(folder, child, SHGDN_INFOLDER, &sr);
        StrRetToBufW(&sr, child, name, MAX_PATH);
        if (wseq(name, L".hidden")) saw_hidden = 1;
        if (wseq(name, L"one.txt")) {
            saw_one = 1;
            one_pidl = child;
            WIN32_FIND_DATAW fd;
            HRESULT dh = SHGetDataFromIDListW(folder, child, SHGDFIL_FINDDATA, &fd, sizeof fd);
            if (dh == S_OK && wseq(fd.cFileName, L"one.txt")) one_size = (int)fd.nFileSizeLow;
            else { put("  SHGetDataFromIDListW "); put_num((unsigned long)dh); put(" "); if (dh == S_OK) wput(fd.cFileName); put("\n"); }
            SHDESCRIPTIONID did;
            check("shgetdatafromidlist_file_id", SHGetDataFromIDListW(folder, child, SHGDFIL_DESCRIPTIONID, &did, sizeof did) == S_OK &&
                                                 did.dwDescriptionId == SHDID_FS_FILE);
            /* a folder's ID joined to a child's names the child, as Notepad2 builds them */
            UINT a = 0, b = 0;
            while (((BYTE *)dir_pidl)[a] || ((BYTE *)dir_pidl)[a + 1]) a += *(USHORT *)((BYTE *)dir_pidl + a);
            while (((BYTE *)child)[b] || ((BYTE *)child)[b + 1]) b += *(USHORT *)((BYTE *)child + b);
            BYTE *joined = (BYTE *)CoTaskMemAlloc(a + b + 2);
            memcpy(joined, dir_pidl, a);
            memcpy(joined + a, child, b + 2);
            static WCHAR path[MAX_PATH], want[MAX_PATH];
            in_dir(want, L"one.txt");
            joined_ok = SHGetPathFromIDListW((LPCITEMIDLIST)joined, path) && wseq(path, want);
            CoTaskMemFree(joined);
            continue;
        }
        if (wseq(name, L"sub")) {
            ULONG at = SFGAO_FOLDER | SFGAO_STREAM;
            IShellFolder_GetAttributesOf(folder, 1, (LPCITEMIDLIST *)&child, &at);
            sub_is_folder = at == SFGAO_FOLDER;
            sub_pidl = child;
            continue;
        }
        CoTaskMemFree(child);
    }
    check("enum_skips_hidden", saw_one && !saw_hidden);
    check_num("enum_counts_visible_items", count == 5, (unsigned)count); /* a.txt, one.txt, sub, made, ops */
    check("getattributesof_folder", sub_is_folder);
    check_num("shgetdatafromidlist_finddata", one_size == 5, (unsigned)one_size);
    check("joined_pidl_names_child", joined_ok);
    if (one_pidl && sub_pidl) {
        HRESULT c1 = IShellFolder_CompareIDs(folder, 0, sub_pidl, one_pidl);
        HRESULT c2 = IShellFolder_CompareIDs(folder, 0, one_pidl, one_pidl);
        check("compareids_folders_first", (short)HRESULT_CODE(c1) < 0 && HRESULT_CODE(c2) == 0);
        STRRET sr;
        static WCHAR full[MAX_PATH], want[MAX_PATH];
        IShellFolder_GetDisplayNameOf(folder, one_pidl, SHGDN_FORPARSING, &sr);
        StrRetToBufW(&sr, one_pidl, full, MAX_PATH);
        in_dir(want, L"one.txt");
        check_w("getdisplaynameof_forparsing", full, want);
    }
    CoTaskMemFree(one_pidl);
    CoTaskMemFree(sub_pidl);
    if (e) IEnumIDList_Release(e);
    IShellFolder_Release(folder);
    CoTaskMemFree(dir_pidl);
    IShellFolder_Release(desk);

    /* IShellItem */
    static WCHAR p[MAX_PATH];
    in_dir(p, L"one.txt");
    IShellItem *item = NULL;
    check_hr("shcreateitemfromparsingname", SHCreateItemFromParsingName(p, NULL, &k_iid_shell_item, (void **)&item), S_OK);
    if (item) {
        LPWSTR s = NULL;
        IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &s);
        check_w("shellitem_filesyspath", s, p);
        CoTaskMemFree(s);
        s = NULL;
        IShellItem_GetDisplayName(item, SIGDN_NORMALDISPLAY, &s);
        check_w("shellitem_normal_name", s, L"one.txt");
        CoTaskMemFree(s);
        IShellItem *parent = NULL;
        s = NULL;
        if (IShellItem_GetParent(item, &parent) == S_OK) { IShellItem_GetDisplayName(parent, SIGDN_FILESYSPATH, &s); IShellItem_Release(parent); }
        check_w("shellitem_parent", s, g_dir);
        CoTaskMemFree(s);
        IShellItem_Release(item);
    }
    in_dir(p, L"missing.txt");
    item = NULL;
    check_hr("shcreateitem_missing", SHCreateItemFromParsingName(p, NULL, &k_iid_shell_item, (void **)&item), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));

    /* SHGetNewLinkInfo (Notepad2 imports it as ordinal 180) */
    static WCHAR name[MAX_PATH], want[MAX_PATH];
    BOOL must = TRUE;
    BOOL ok = SHGetNewLinkInfoW(L"C:\\docs\\notes.txt", g_dir, name, &must, SHGNLI_PREFIXNAME);
    in_dir(want, L"Shortcut to notes.txt.lnk");
    check("shgetnewlinkinfo_prefix", ok && !must);
    check_w("shgetnewlinkinfo_name", name, want);
    make_file(L"Shortcut to notes.txt.lnk", "");
    SHGetNewLinkInfoW(L"C:\\docs\\notes.txt", g_dir, name, &must, SHGNLI_PREFIXNAME);
    in_dir(want, L"Shortcut to notes.txt (2).lnk");
    check_w("shgetnewlinkinfo_unique", name, want);
    ok = SHGetNewLinkInfoW(L"C:\\docs\\old.lnk", g_dir, name, &must, 0);
    in_dir(want, L"old.lnk");
    check("shgetnewlinkinfo_link_must_copy", ok && must);
    check_w("shgetnewlinkinfo_link_name", name, want);

    /* AssocQueryString: Launch Services knows what opens .txt on every Mac. Other hosts have
       no associations, so the test runner sets ROSETTOST_TEST_NO_ASSOC there. */
    static WCHAR exe[MAX_PATH];
    DWORD cch = MAX_PATH;
    if (GetEnvironmentVariableW(L"ROSETTOST_TEST_NO_ASSOC", NULL, 0)) {
        put("skip assoc_executable: no file associations on this host\n");
    } else {
        cch = 0;
        hr = AssocQueryStringW(ASSOCF_INIT_IGNOREUNKNOWN, ASSOCSTR_EXECUTABLE, L".txt", NULL, NULL, &cch);
        DWORD need = cch;
        check_num("assoc_size_query", hr == S_FALSE && need > 3, (unsigned long)hr);
        cch = MAX_PATH;
        hr = AssocQueryStringW(ASSOCF_INIT_IGNOREUNKNOWN, ASSOCSTR_EXECUTABLE, L".txt", NULL, exe, &cch);
        check("assoc_executable", hr == S_OK && cch == need && wlen(exe) == (int)need - 1 && exe[1] == ':');
        cch = 2;
        check_hr("assoc_notruncate", AssocQueryStringW(ASSOCF_NOTRUNCATE, ASSOCSTR_EXECUTABLE, L".txt", NULL, exe, &cch), E_POINTER);
    }
    cch = MAX_PATH;
    check_hr("assoc_unknown_extension", AssocQueryStringW(0, ASSOCSTR_EXECUTABLE, L".rosettost-none", NULL, exe, &cch), HRESULT_FROM_WIN32(ERROR_NO_ASSOCIATION));
}

/* ---- frame controls ---- */
static HDC g_mdc;
static void fill(COLORREF c) { RECT r = {0, 0, 32, 32}; HBRUSH b = CreateSolidBrush(c); FillRect(g_mdc, &r, b); DeleteObject(b); }
static int px_is(int x, int y, int sys) { return GetPixel(g_mdc, x, y) == GetSysColor(sys); }

static void test_frame_controls(void) {
    BITMAPINFO bi;
    zero(&bi, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = 32; bi.bmiHeader.biHeight = -32;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    void *bits;
    HBITMAP dib = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    g_mdc = CreateCompatibleDC(NULL);
    HGDIOBJ old = SelectObject(g_mdc, dib);
    RECT r = {0, 0, 20, 20};
    fill(RGB(1, 2, 3));
    check("dfc_push_ok", DrawFrameControl(g_mdc, &r, DFC_BUTTON, DFCS_BUTTONPUSH));
    check("dfc_push_raised_edges", px_is(0, 0, COLOR_BTNHIGHLIGHT) && px_is(1, 1, COLOR_3DLIGHT) &&
                                       px_is(19, 19, COLOR_3DDKSHADOW) && px_is(18, 18, COLOR_BTNSHADOW));
    check_num("dfc_push_face", px_is(10, 10, COLOR_BTNFACE), GetPixel(g_mdc, 10, 10));
    check("dfc_push_stays_in_rect", GetPixel(g_mdc, 20, 20) == RGB(1, 2, 3));
    fill(RGB(1, 2, 3));
    DrawFrameControl(g_mdc, &r, DFC_BUTTON, DFCS_BUTTONPUSH | DFCS_PUSHED);
    check("dfc_pushed_sunken", px_is(0, 0, COLOR_BTNSHADOW) && px_is(19, 19, COLOR_BTNHIGHLIGHT));
    RECT adj = r;
    DrawFrameControl(g_mdc, &adj, DFC_BUTTON, DFCS_BUTTONPUSH | DFCS_ADJUSTRECT);
    check("dfc_adjustrect", adj.left == 2 && adj.top == 2 && adj.right == 18 && adj.bottom == 18);
    /* a check box: sunken square, window-colored inside, the mark only when checked */
    RECT box = {0, 0, 13, 13};
    fill(RGB(1, 2, 3));
    DrawFrameControl(g_mdc, &box, DFC_BUTTON, DFCS_BUTTONCHECK);
    int marks = 0;
    for (int y = 2; y < 11; y++) for (int x = 2; x < 11; x++) if (px_is(x, y, COLOR_WINDOWTEXT)) marks++;
    check("dfc_check_unchecked", px_is(0, 0, COLOR_BTNSHADOW) && px_is(6, 6, COLOR_WINDOW) && marks == 0);
    DrawFrameControl(g_mdc, &box, DFC_BUTTON, DFCS_BUTTONCHECK | DFCS_CHECKED);
    marks = 0;
    for (int y = 2; y < 11; y++) for (int x = 2; x < 11; x++) if (px_is(x, y, COLOR_WINDOWTEXT)) marks++;
    check_num("dfc_check_checked_mark", marks >= 10, (unsigned)marks);
    /* menu marks are black on white, for masks */
    RECT m = {0, 0, 16, 16};
    fill(RGB(1, 2, 3));
    DrawFrameControl(g_mdc, &m, DFC_MENU, DFCS_MENUCHECK);
    int black = 0, white = 0;
    for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x++) { COLORREF c = GetPixel(g_mdc, x, y); if (c == 0) black++; else if (c == 0xFFFFFF) white++; }
    check_num("dfc_menu_check_mask", black >= 10 && black + white == 256, (unsigned)black);
    fill(RGB(1, 2, 3));
    DrawFrameControl(g_mdc, &m, DFC_SCROLL, DFCS_SCROLLDOWN);
    check("dfc_scroll_arrow", px_is(0, 0, COLOR_3DLIGHT) && GetPixel(g_mdc, 8, 8) == 0);
    check("dfc_bad_type", !DrawFrameControl(g_mdc, &m, 99, 0));
    SelectObject(g_mdc, old);
    DeleteObject(dib);

    /* printing: there is no printer DC to start a document on */
    DOCINFOW di;
    zero(&di, sizeof di);
    di.cbSize = sizeof di;
    di.lpszDocName = L"doc";
    SetLastError(0);
    int sd = StartDocW(g_mdc, &di);
    check_num("startdoc_fails_on_memory_dc", sd <= 0 && GetLastError() == ERROR_NOT_SUPPORTED, GetLastError());
    check("startpage_endpage_enddoc_fail", StartPage(g_mdc) <= 0 && EndPage(g_mdc) <= 0 && EndDoc(g_mdc) <= 0);
    SetLastError(0);
    sd = StartDocW((HDC)(ULONG_PTR)0x1234, &di);
    check_num("startdoc_bad_handle", sd <= 0 && GetLastError() == ERROR_INVALID_HANDLE, GetLastError());
    DeleteDC(g_mdc);
}

/* ---- windows: menu bar, owned popups, message filter, synthetic mouse ---- */
static int g_popup_parent_closing, g_popup_parent_opening;
static LRESULT CALLBACK popup_proc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    if (msg == WM_SHOWWINDOW && l == SW_PARENTCLOSING && !w) g_popup_parent_closing++;
    if (msg == WM_SHOWWINDOW && l == SW_PARENTOPENING && w) g_popup_parent_opening++;
    return DefWindowProcW(h, msg, w, l);
}

static HWND make_window(const WCHAR *cls, WNDPROC proc, DWORD style, HWND owner, int x) {
    WNDCLASSW wc;
    zero(&wc, sizeof wc);
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = cls;
    RegisterClassW(&wc);
    return CreateWindowExW(0, cls, L"w", style, x, 100, 300, 200, owner, NULL, GetModuleHandleW(NULL), NULL);
}

static DWORD WINAPI desktop_worker(LPVOID go) { WaitForSingleObject((HANDLE)go, 5000); return 0; }

/* The thread's desktop, "Default" in WinSta0, as MFC asks for it at startup. */
static void test_thread_desktop(void) {
    HDESK d = GetThreadDesktop(GetCurrentThreadId());
    static WCHAR name[64], type[64];
    DWORD need = 0;
    check("thread_desktop", d != NULL && GetUserObjectInformationW(d, UOI_NAME, name, sizeof name, &need) && wseq(name, L"Default") &&
                                GetUserObjectInformationW(d, UOI_TYPE, type, sizeof type, &need) && wseq(type, L"Desktop"));
    SetLastError(0);
    check_num("thread_desktop_bad_thread", GetThreadDesktop(0) == NULL && GetLastError() == ERROR_INVALID_PARAMETER, GetLastError());
    /* a worker has the desktop while it runs, and its ID names no thread once it has ended */
    HANDLE go = CreateEventW(NULL, TRUE, FALSE, NULL);
    DWORD tid = 0;
    HANDLE t = CreateThread(NULL, 0, desktop_worker, go, 0, &tid);
    check("thread_desktop_worker", t && GetThreadDesktop(tid) == d);
    SetEvent(go);
    if (t) { WaitForSingleObject(t, 5000); CloseHandle(t); }
    CloseHandle(go);
    check("thread_desktop_ended_thread", GetThreadDesktop(tid) == NULL);
}

static void test_windows(HWND main) {
    HMENU bar = CreateMenu();
    AppendMenuW(bar, MF_STRING, 1, L"&File");
    AppendMenuW(bar, MF_STRING, 2, L"&Edit");
    SetMenu(main, bar);
    MENUBARINFO mbi;
    zero(&mbi, sizeof mbi);
    mbi.cbSize = sizeof mbi;
    POINT org = {0, 0};
    ClientToScreen(main, &org);
    RECT cr;
    GetClientRect(main, &cr);
    BOOL ok = GetMenuBarInfo(main, OBJID_MENU, 0, &mbi);
    check("menubarinfo_bar", ok && mbi.hMenu == bar && mbi.rcBar.left == org.x && mbi.rcBar.top == org.y &&
                                 mbi.rcBar.bottom == org.y && mbi.rcBar.right == org.x + cr.right && !mbi.fBarFocused);
    SetLastError(0);
    check_num("menubarinfo_item_has_no_rect", !GetMenuBarInfo(main, OBJID_MENU, 1, &mbi) && GetLastError() == 1456, GetLastError());
    check_num("menubarinfo_item_out_of_range", !GetMenuBarInfo(main, OBJID_MENU, 3, &mbi) && GetLastError() == ERROR_INVALID_PARAMETER, GetLastError());
    mbi.cbSize = 12;
    check_num("menubarinfo_bad_size", !GetMenuBarInfo(main, OBJID_MENU, 0, &mbi) && GetLastError() == ERROR_INVALID_PARAMETER, GetLastError());

    /* ShowOwnedPopups hides and brings back only the popups it hid */
    HWND popup = make_window(L"RtPopup", popup_proc, WS_POPUP | WS_VISIBLE, main, 700);
    HWND hidden = make_window(L"RtPopup2", popup_proc, WS_POPUP, main, 700);
    ShowOwnedPopups(main, FALSE);
    check("showownedpopups_hide", !IsWindowVisible(popup) && g_popup_parent_closing == 1);
    ShowOwnedPopups(main, TRUE);
    check("showownedpopups_show", IsWindowVisible(popup) && !IsWindowVisible(hidden) && g_popup_parent_opening == 1);

    /* hiding and destroying many popups doesn't fill up what ShowOwnedPopups remembers */
    for (int k = 0; k < 300; k++) {
        HWND t = make_window(L"RtPopup3", popup_proc, WS_POPUP | WS_VISIBLE, main, 700);
        ShowOwnedPopups(main, FALSE);
        DestroyWindow(t);
        ShowOwnedPopups(main, TRUE);
    }
    ShowOwnedPopups(main, FALSE);
    check("showownedpopups_after_many", !IsWindowVisible(popup));
    ShowOwnedPopups(main, TRUE);
    check("showownedpopups_after_many_back", IsWindowVisible(popup));

    CHANGEFILTERSTRUCT cfs = { sizeof cfs, 99 };
    check("changewindowmessagefilterex", ChangeWindowMessageFilterEx(main, WM_COPYDATA, MSGFLT_ALLOW, &cfs) && cfs.ExtStatus == MSGFLTINFO_NONE);
    cfs.cbSize = 4;
    check("changewindowmessagefilterex_bad_size", !ChangeWindowMessageFilterEx(main, WM_COPYDATA, MSGFLT_ALLOW, &cfs) && GetLastError() == ERROR_INVALID_PARAMETER);
    NotifyWinEvent(EVENT_OBJECT_FOCUS, main, OBJID_CLIENT, CHILDID_SELF);
    RECT a = {0, 0, 10, 10}, b = {50, 50, 100, 100};
    check("drawanimatedrects", DrawAnimatedRects(main, IDANI_CAPTION, &a, &b));

    /* mouse_event lands on the window under the cursor */
    POINT pt = {40, 30};
    ClientToScreen(main, &pt);
    SetCursorPos(pt.x, pt.y);
    MSG msg;
    while (PeekMessageW(&msg, NULL, WM_MOUSEFIRST, WM_MOUSELAST, PM_REMOVE)) {}
    mouse_event(MOUSEEVENTF_LEFTDOWN, 0, 0, 0, 0);
    int got_down = 0;
    while (PeekMessageW(&msg, NULL, WM_MOUSEFIRST, WM_MOUSELAST, PM_REMOVE))
        if (msg.message == WM_LBUTTONDOWN && msg.hwnd == main && LOWORD(msg.lParam) == 40 && HIWORD(msg.lParam) == 30 && (msg.wParam & MK_LBUTTON)) got_down = 1;
    check("mouse_event_button_down", got_down && (GetAsyncKeyState(VK_LBUTTON) & 0x8000));
    mouse_event(MOUSEEVENTF_LEFTUP, 0, 0, 0, 0);
    mouse_event(MOUSEEVENTF_MOVE, 5, 3, 0, 0);
    POINT now;
    GetCursorPos(&now);
    check("mouse_event_move", now.x == pt.x + 5 && now.y == pt.y + 3 && !(GetAsyncKeyState(VK_LBUTTON) & 0x8000));
    while (PeekMessageW(&msg, NULL, WM_MOUSEFIRST, WM_MOUSELAST, PM_REMOVE)) {}
    DestroyWindow(popup);
    DestroyWindow(hidden);
}

/* ---- OLE drag and drop ---- */
typedef struct { IDropTarget t; LONG refs; char log[32]; int n; POINTL last; IDataObject *data; int dead; } TestTarget;
static HWND g_tt_revoke_main;
static HRESULT STDMETHODCALLTYPE tt_qi(IDropTarget *t, REFIID iid, void **pp) { (void)iid; *pp = t; ((TestTarget *)t)->refs++; return S_OK; }
static ULONG STDMETHODCALLTYPE tt_addref(IDropTarget *t) { return ++((TestTarget *)t)->refs; }
static ULONG STDMETHODCALLTYPE tt_release(IDropTarget *t) { return --((TestTarget *)t)->refs; }
/* a call after the last Release reaches a "freed" object */
static void tt_alive(TestTarget *x) { if (x->refs <= 0) x->dead = 1; }
static void tt_log(TestTarget *t, char c) { if (t->n < 31) { t->log[t->n++] = c; t->log[t->n] = 0; } }
static HRESULT STDMETHODCALLTYPE tt_enter(IDropTarget *t, IDataObject *d, DWORD k, POINTL p, DWORD *e) {
    (void)k; TestTarget *x = (TestTarget *)t; tt_alive(x); tt_log(x, 'E'); x->last = p; x->data = d; *e = DROPEFFECT_COPY;
    if (g_tt_revoke_main) { RevokeDragDrop(g_tt_revoke_main); x->refs--; /* the app drops its own reference too */ }
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE tt_over(IDropTarget *t, DWORD k, POINTL p, DWORD *e) { (void)k; TestTarget *x = (TestTarget *)t; tt_alive(x); tt_log(x, 'O'); x->last = p; *e = DROPEFFECT_COPY; return S_OK; }
static HRESULT STDMETHODCALLTYPE tt_leave(IDropTarget *t) { tt_alive((TestTarget *)t); tt_log((TestTarget *)t, 'L'); return S_OK; }
static HRESULT STDMETHODCALLTYPE tt_drop(IDropTarget *t, IDataObject *d, DWORD k, POINTL p, DWORD *e) {
    (void)k; TestTarget *x = (TestTarget *)t; tt_alive(x); tt_log(x, 'D'); x->last = p; x->data = d; *e = DROPEFFECT_COPY; return S_OK;
}
static IDropTargetVtbl g_tt_vtbl = { tt_qi, tt_addref, tt_release, tt_enter, tt_over, tt_leave, tt_drop };

typedef struct { IDropSource s; int calls, feedback; int drop_after; HRESULT end; } TestSource;
static HRESULT STDMETHODCALLTYPE ts_qi(IDropSource *s, REFIID iid, void **pp) { (void)iid; *pp = s; return S_OK; }
static ULONG STDMETHODCALLTYPE ts_addref(IDropSource *s) { (void)s; return 2; }
static ULONG STDMETHODCALLTYPE ts_release(IDropSource *s) { (void)s; return 1; }
static HRESULT STDMETHODCALLTYPE ts_query(IDropSource *s, BOOL esc, DWORD keys) {
    (void)esc; (void)keys;
    TestSource *x = (TestSource *)s;
    return ++x->calls > x->drop_after ? x->end : S_OK;
}
static HRESULT STDMETHODCALLTYPE ts_feedback(IDropSource *s, DWORD e) { (void)e; ((TestSource *)s)->feedback++; return DRAGDROP_S_USEDEFAULTCURSORS; }
static IDropSourceVtbl g_ts_vtbl = { ts_qi, ts_addref, ts_release, ts_query, ts_feedback };

typedef struct { IUnknown u; LONG refs; } TestUnk;
static HRESULT STDMETHODCALLTYPE tu_qi(IUnknown *u, REFIID iid, void **pp) { (void)iid; *pp = u; return S_OK; }
static ULONG STDMETHODCALLTYPE tu_addref(IUnknown *u) { return ++((TestUnk *)u)->refs; }
static ULONG STDMETHODCALLTYPE tu_release(IUnknown *u) { return --((TestUnk *)u)->refs; }
static IUnknownVtbl g_tu_vtbl = { tu_qi, tu_addref, tu_release };

/* EnumProps and EnumPropsEx: every property once, string properties by name and integer atoms
   as atoms; the callback may stop the walk, and a window without properties gives -1. The LCL
   walks a window's properties when it destroys the window. */
static int g_props_seen, g_props_sum;
static BOOL CALLBACK enum_props_w(HWND h, LPCWSTR name, HANDLE data) {
    (void)h;
    g_props_seen++;
    if (IS_INTRESOURCE(name)) { if ((ULONG_PTR)name == 0x1234) g_props_sum += (int)(INT_PTR)data * 100; }
    else if (wseq(name, L"alpha") || wseq(name, L"beta")) g_props_sum += (int)(INT_PTR)data;
    return TRUE;
}
static BOOL CALLBACK enum_props_a(HWND h, LPCSTR name, HANDLE data) {
    (void)h; (void)data;
    if (!IS_INTRESOURCE(name) && name[0] == 'a' && name[1] == 'l' && name[5] == 0) g_props_seen += 10;
    return TRUE;
}
static BOOL CALLBACK enum_props_stop(HWND h, LPWSTR name, HANDLE data, ULONG_PTR param) {
    (void)h; (void)name; (void)data;
    g_props_seen++;
    return param == 7 ? FALSE : TRUE;
}
static void test_enum_props(HWND main) {
    HWND w = make_window(L"RtProps", DefWindowProcW, WS_POPUP, main, 40);
    check("enum_props_none", EnumPropsW(w, enum_props_w) == -1);
    SetPropW(w, L"alpha", (HANDLE)1);
    SetPropW(w, L"beta", (HANDLE)2);
    SetPropW(w, MAKEINTRESOURCEW(0x1234), (HANDLE)3);
    g_props_seen = g_props_sum = 0;
    check_num("enum_props_w", EnumPropsW(w, enum_props_w) == TRUE && g_props_seen == 3 && g_props_sum == 303, (unsigned)(g_props_seen * 1000 + g_props_sum));
    g_props_seen = 0;
    check_num("enum_props_a_names", EnumPropsA(w, enum_props_a) == TRUE && g_props_seen == 10, (unsigned)g_props_seen);
    g_props_seen = 0;
    check_num("enum_props_ex_stops", EnumPropsExW(w, enum_props_stop, 7) == FALSE && g_props_seen == 1, (unsigned)g_props_seen);
    RemovePropW(w, L"alpha");
    RemovePropW(w, L"beta");
    RemovePropW(w, MAKEINTRESOURCEW(0x1234));
    DestroyWindow(w);
}

static void test_drag_drop(HWND main) {
    TestTarget tt;
    zero(&tt, sizeof tt);
    tt.t.lpVtbl = &g_tt_vtbl;
    tt.refs = 1;
    check_hr("registerdragdrop_needs_oleinitialize", RegisterDragDrop(main, &tt.t), E_OUTOFMEMORY);
    check_hr("oleinitialize", OleInitialize(NULL), S_OK);
    check_hr("oleinitialize_again", OleInitialize(NULL), S_FALSE);
    OleUninitialize();
    check_hr("registerdragdrop_bad_window", RegisterDragDrop((HWND)(ULONG_PTR)0x1234, &tt.t), DRAGDROP_E_INVALIDHWND);
    check_hr("registerdragdrop_no_target", RegisterDragDrop(main, NULL), E_INVALIDARG);
    check_hr("registerdragdrop", RegisterDragDrop(main, &tt.t), S_OK);
    check_num("registerdragdrop_addrefs", tt.refs == 2, (unsigned)tt.refs);
    check_hr("registerdragdrop_twice", RegisterDragDrop(main, &tt.t), DRAGDROP_E_ALREADYREGISTERED);

    /* DoDragDrop over the window: two moves, then the source drops */
    POINT pt = {60, 50};
    ClientToScreen(main, &pt);
    SetCursorPos(pt.x, pt.y);
    TestUnk data;
    data.u.lpVtbl = &g_tu_vtbl;
    data.refs = 1;
    TestSource src;
    zero(&src, sizeof src);
    src.s.lpVtbl = &g_ts_vtbl;
    src.drop_after = 2;
    src.end = DRAGDROP_S_DROP;
    DWORD eff = 0xFF;
    HRESULT hr = DoDragDrop((IDataObject *)&data.u, &src.s, DROPEFFECT_COPY | DROPEFFECT_MOVE, &eff);
    check_hr("dodragdrop_drop", hr, DRAGDROP_S_DROP);
    check("dodragdrop_target_calls", seq(tt.log, "EOOD"));
    if (!seq(tt.log, "EOOD")) { put("  got "); put(tt.log); put("\n"); }
    check("dodragdrop_effect_and_point", eff == DROPEFFECT_COPY && tt.last.x == pt.x && tt.last.y == pt.y && tt.data == (IDataObject *)&data.u &&
                                             src.feedback == 2);
    /* a cancel before the first move reaches no target */
    tt.n = 0; tt.log[0] = 0;
    zero(&src, sizeof src);
    src.s.lpVtbl = &g_ts_vtbl;
    src.end = DRAGDROP_S_CANCEL;
    eff = 0xFF;
    hr = DoDragDrop((IDataObject *)&data.u, &src.s, DROPEFFECT_COPY, &eff);
    check("dodragdrop_cancel", hr == DRAGDROP_S_CANCEL && eff == DROPEFFECT_NONE && tt.n == 0);
    /* a drop where no window takes it */
    SetCursorPos(5000, 5000);
    zero(&src, sizeof src);
    src.s.lpVtbl = &g_ts_vtbl;
    src.end = DRAGDROP_S_DROP;
    hr = DoDragDrop((IDataObject *)&data.u, &src.s, DROPEFFECT_COPY, &eff);
    check("dodragdrop_no_target", hr == DRAGDROP_S_DROP && eff == DROPEFFECT_NONE && tt.n == 0);

    /* a target that revokes itself in DragEnter: DoDragDrop holds its own reference */
    g_tt_revoke_main = main;
    tt.n = 0; tt.log[0] = 0;
    SetCursorPos(pt.x, pt.y);
    zero(&src, sizeof src);
    src.s.lpVtbl = &g_ts_vtbl;
    src.drop_after = 2;
    src.end = DRAGDROP_S_DROP;
    hr = DoDragDrop((IDataObject *)&data.u, &src.s, DROPEFFECT_COPY, &eff);
    g_tt_revoke_main = NULL;
    /* every call came while DoDragDrop still held the target, and its last Release ends it */
    check_num("dodragdrop_holds_target", hr == DRAGDROP_S_DROP && !tt.dead && tt.refs == 0, (unsigned)tt.refs);
    tt.refs = 1;
    RegisterDragDrop(main, &tt.t); /* again, for the checks below */

    check_hr("revokedragdrop", RevokeDragDrop(main), S_OK);
    check_num("revokedragdrop_releases", tt.refs == 1, (unsigned)tt.refs);
    check_hr("revokedragdrop_twice", RevokeDragDrop(main), DRAGDROP_E_NOTREGISTERED);

    /* ReleaseStgMedium frees by type, or leaves it to pUnkForRelease */
    STGMEDIUM sm;
    zero(&sm, sizeof sm);
    sm.tymed = TYMED_HGLOBAL;
    HGLOBAL freed = sm.hGlobal = GlobalAlloc(GMEM_MOVEABLE, 16);
    ReleaseStgMedium(&sm);
    check("releasestgmedium_hglobal", sm.tymed == TYMED_NULL && sm.hGlobal == NULL && GlobalSize(freed) == 0);
    TestUnk owner;
    owner.u.lpVtbl = &g_tu_vtbl;
    owner.refs = 2;
    sm.tymed = TYMED_HGLOBAL;
    HGLOBAL kept = sm.hGlobal = GlobalAlloc(GMEM_MOVEABLE, 16);
    sm.pUnkForRelease = &owner.u;
    ReleaseStgMedium(&sm);
    /* the owner frees the block, so it is still there */
    check("releasestgmedium_unk_for_release", owner.refs == 1 && sm.pUnkForRelease == NULL && GlobalSize(kept) == 16);
    GlobalFree(kept);
    /* a stream is released even when pUnkForRelease is set */
    TestUnk stream;
    stream.u.lpVtbl = &g_tu_vtbl;
    stream.refs = 1;
    owner.refs = 2;
    zero(&sm, sizeof sm);
    sm.tymed = TYMED_ISTREAM;
    sm.pstm = (IStream *)&stream.u;
    sm.pUnkForRelease = &owner.u;
    ReleaseStgMedium(&sm);
    check("releasestgmedium_stream_with_owner", stream.refs == 0 && owner.refs == 1);

    /* SHAutoComplete needs the AutoComplete COM class, which is not registered */
    HWND edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD, 0, 0, 100, 20, main, NULL, GetModuleHandleW(NULL), NULL);
    check_hr("shautocomplete_no_class", SHAutoComplete(edit, SHACF_FILESYSTEM), REGDB_E_CLASSNOTREG);
    /* the last OleUninitialize closes the apartment and releases its message filter */
    TestUnk filter = { { &g_tu_vtbl }, 1 };
    check_hr("message_filter", CoRegisterMessageFilter((LPMESSAGEFILTER)&filter.u, NULL), S_OK);
    OleUninitialize();
    check_num("message_filter_released_by_oleuninitialize", filter.refs == 1, (unsigned long)filter.refs);
    check_hr("shautocomplete_without_com", SHAutoComplete(edit, SHACF_FILESYSTEM), CO_E_NOTINITIALIZED);
    DestroyWindow(edit);
}

/* ---- network, trust and ShellExecuteEx ---- */
/* GetCharABCWidthsI takes a count of glyphs, from an index array or a first index. */
static void test_glyph_widths(void) {
    HDC dc = GetDC(NULL);
    ABC abc[3], want[2];
    for (int i = 0; i < 3; i++) { abc[i].abcA = 0x55; abc[i].abcB = 0x55; abc[i].abcC = 0x55; }
    BOOL one = GetCharABCWidthsI(dc, 'A', 1, NULL, abc);
    check("abc_widths_i_count", one && abc[1].abcA == 0x55 && abc[1].abcB == 0x55 && abc[1].abcC == 0x55);
    WORD idx[2] = { 'W', 'i' };
    BOOL listed = GetCharABCWidthsI(dc, 0, 2, idx, abc);
    GetCharABCWidthsW(dc, 'W', 'W', &want[0]);
    GetCharABCWidthsW(dc, 'i', 'i', &want[1]);
    check_num("abc_widths_i_indices", listed && abc[0].abcB == want[0].abcB && abc[1].abcB == want[1].abcB && abc[2].abcB == 0x55,
              abc[1].abcB);
    ReleaseDC(NULL, dc);
}

static void test_system(void) {
    DWORD flags = 0xFF;
    SetLastError(5);
    BOOL alive = IsNetworkAlive(&flags);
    check("isnetworkalive", alive ? (flags & (NETWORK_ALIVE_LAN | NETWORK_ALIVE_WAN)) != 0 : (flags == 0 && GetLastError() == 0));
    QOCINFO q;
    zero(&q, sizeof q);
    q.dwSize = sizeof q;
    check("isdestinationreachable_loopback", IsDestinationReachableW(L"127.0.0.1", &q));
    check("isdestinationreachable_empty", !IsDestinationReachableW(L"", NULL) && GetLastError() == ERROR_INVALID_PARAMETER);

    /* WinVerifyTrust on this (unsigned) program: no signature */
    static WCHAR self[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, self, MAX_PATH);
    if (n < 4 || self[n - 4] != '.') wcat(self, L".exe"); /* the translated binary sits next to its .exe */
    WINTRUST_FILE_INFO fi;
    zero(&fi, sizeof fi);
    fi.cbStruct = sizeof fi;
    fi.pcwszFilePath = self;
    WINTRUST_DATA wd;
    zero(&wd, sizeof wd);
    wd.cbStruct = sizeof wd;
    wd.dwUIChoice = WTD_UI_NONE;
    wd.dwUnionChoice = WTD_CHOICE_FILE;
    wd.pFile = &fi;
    wd.dwStateAction = WTD_STATEACTION_VERIFY;
    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    check_hr("winverifytrust_unsigned", WinVerifyTrust(NULL, &action, &wd), TRUST_E_NOSIGNATURE);
    /* a PE file cut off before its data directories isn't a form WinVerifyTrust knows */
    static BYTE trunc[0xA0];
    zero(trunc, sizeof trunc);
    trunc[0] = 'M'; trunc[1] = 'Z'; trunc[0x3C] = 0x40;
    trunc[0x40] = 'P'; trunc[0x41] = 'E';
    trunc[0x58] = 0x0B; trunc[0x59] = 0x02; /* PE32+ optional header magic */
    for (int k = 0x5A; k < 0xA0; k++) trunc[k] = 0xFF; /* garbage where nothing was read */
    static WCHAR tpath[MAX_PATH];
    in_dir(tpath, L"trunc.exe");
    HANDLE tf = CreateFileW(tpath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD tw;
    WriteFile(tf, trunc, sizeof trunc, &tw, NULL);
    CloseHandle(tf);
    fi.pcwszFilePath = tpath;
    wd.dwStateAction = WTD_STATEACTION_VERIFY;
    check_hr("winverifytrust_truncated_pe", WinVerifyTrust(NULL, &action, &wd), TRUST_E_SUBJECT_FORM_UNKNOWN);
    fi.pcwszFilePath = self;
    GUID other = { 1, 2, 3, { 4, 5, 6, 7, 8, 9, 10, 11 } };
    check_hr("winverifytrust_unknown_action", WinVerifyTrust(NULL, &other, &wd), TRUST_E_PROVIDER_UNKNOWN);
    wd.dwStateAction = WTD_STATEACTION_CLOSE;
    check_hr("winverifytrust_close", WinVerifyTrust(NULL, &action, &wd), S_OK);

    /* ShellExecuteEx starts this program's translated build and hands back its process */
    SHELLEXECUTEINFOW sei;
    zero(&sei, sizeof sei);
    sei.cbSize = sizeof sei;
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    sei.lpFile = self;
    sei.lpParameters = L"--child";
    sei.nShow = SW_SHOWNORMAL;
    BOOL ok = ShellExecuteExW(&sei);
    DWORD code = 0;
    if (ok && sei.hProcess) { WaitForSingleObject(sei.hProcess, 20000); GetExitCodeProcess(sei.hProcess, &code); CloseHandle(sei.hProcess); }
    check_num("shellexecuteex_program_process", ok && (INT_PTR)sei.hInstApp > 32 && code == 7, code);
    zero(&sei, sizeof sei);
    sei.cbSize = sizeof sei;
    sei.lpFile = self;
    sei.lpVerb = L"runas";
    check("shellexecuteex_runas", !ShellExecuteExW(&sei) && GetLastError() == ERROR_NOT_SUPPORTED);
    sei.lpVerb = L"properties";
    check("shellexecuteex_unknown_verb", !ShellExecuteExW(&sei) && GetLastError() == ERROR_NO_ASSOCIATION && (INT_PTR)sei.hInstApp == SE_ERR_NOASSOC);
    sei.lpVerb = NULL;
    sei.lpFile = L"C:\\no\\such\\file.txt";
    check("shellexecuteex_missing_file", !ShellExecuteExW(&sei) && (GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND));
    /* explore resolves a relative folder in lpDirectory, not in the current folder */
    { WCHAR p[MAX_PATH]; in_dir(p, L"here_only"); CreateDirectoryW(p, NULL); in_dir(p, L"lpdir"); CreateDirectoryW(p, NULL); }
    static WCHAR lpdir[MAX_PATH];
    in_dir(lpdir, L"lpdir");
    sei.lpVerb = L"explore";
    sei.lpFile = L"here_only";
    sei.lpDirectory = lpdir;
    check_num("shellexecuteex_explore_in_lpdirectory", !ShellExecuteExW(&sei) && GetLastError() == ERROR_FILE_NOT_FOUND, GetLastError());
    sei.lpVerb = NULL;
    sei.lpDirectory = NULL;
    sei.cbSize = 8;
    check("shellexecuteex_bad_size", !ShellExecuteExW(&sei) && GetLastError() == ERROR_ACCESS_DENIED);
}

static LRESULT CALLBACK main_proc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcW(h, m, w, l); }

/* CreateStreamOnHGlobal: a zero-byte write past the end leaves the size alone, and a write
   ending past what the stream can hold fails. */
static void test_hglobal_stream(void) {
    IStream *st = NULL;
    check("hgstream_create", CreateStreamOnHGlobal(NULL, TRUE, &st) == S_OK && st);
    if (!st) return;
    LARGE_INTEGER mv;
    ULARGE_INTEGER np;
    ULONG n = 7;
    BYTE b[2] = { 1, 2 };
    mv.QuadPart = 100;
    check("hgstream_seek_past_end", IStream_Seek(st, mv, STREAM_SEEK_SET, &np) == S_OK && np.QuadPart == 100);
    check("hgstream_write_nothing", IStream_Write(st, b, 0, &n) == S_OK && n == 0);
    mv.QuadPart = 0;
    check_num("hgstream_size_unchanged", IStream_Seek(st, mv, STREAM_SEEK_END, &np) == S_OK && np.QuadPart == 0, np.QuadPart);
    mv.QuadPart = 0x7FFFFFFFFFFFFFFFLL;
    IStream_Seek(st, mv, STREAM_SEEK_SET, &np);
    check_hr("hgstream_write_too_far", IStream_Write(st, b, 2, &n), STG_E_MEDIUMFULL);
    IStream_Release(st);
}

void entry(void) {
    /* the child that ShellExecuteEx starts */
    const WCHAR *cl = GetCommandLineW();
    for (const WCHAR *p = cl; *p; p++)
        if (wstarts(p, L"--child")) ExitProcess(7);
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    GetCurrentDirectoryW(MAX_PATH, g_dir);
    test_thread_desktop();
    test_wsprintf();
    test_crack_url();
    test_desktop_location();
    test_guids();
    test_file_operations();
    test_shell_folder();
    test_this_pc();
    test_frame_controls();
    test_glyph_widths();
    HWND main = make_window(L"RtMain", main_proc, WS_OVERLAPPEDWINDOW | WS_VISIBLE, NULL, 100);
    test_windows(main);
    test_enum_props(main);
    test_drag_drop(main);
    test_system();
    test_hglobal_stream();
    test_system_image_list();
    DestroyWindow(main);
    finish("gui_shell_ole");
}
