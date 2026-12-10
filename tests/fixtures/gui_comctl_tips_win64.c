/* comctl32 end-to-end fixture: tooltips and the tab control. Prints one "fail:" line per
   broken check, then "gui_comctl_tips=ok" or "gui_comctl_tips=fail". */
#include <stdint.h>
#include <windows.h>
#include <commctrl.h>

void *memset(void *d, int c, size_t n) { unsigned char *p = d; while (n--) *p++ = (unsigned char)c; return d; }
void *memcpy(void *d, const void *s, size_t n) { unsigned char *p = d; const unsigned char *q = s; while (n--) *p++ = *q++; return d; }

static HANDLE g_out;
static int g_fails;
static void put(const char *s) { DWORD n = 0, w; while (s[n]) n++; WriteFile(g_out, s, n, &w, NULL); }
static void put_int(long v) {
    char b[24]; int i = 23; unsigned long u = v < 0 ? 0ul - (unsigned long)v : (unsigned long)v;
    b[i] = 0;
    do { b[--i] = (char)('0' + u % 10); u /= 10; } while (u);
    if (v < 0) b[--i] = '-';
    put(b + i);
}
static void check(int ok, const char *what, int line) {
    if (ok) return;
    g_fails++;
    put("fail: "); put(what); put(" (line "); put_int(line); put(")\n");
}
#define CHECK(c) check((c) ? 1 : 0, #c, __LINE__)
static int wcs_eq(const WCHAR *a, const WCHAR *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
static int str_eq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
static void wcs_cpy(WCHAR *d, const WCHAR *s) { while ((*d++ = *s++)) {} }
static void str_cpy(char *d, const char *s) { while ((*d++ = *s++)) {} }

typedef struct { UINT code; UINT_PTR id; HWND from; } Note;
static Note g_notes[64];
static int g_nnotes;
static int g_veto_tab;
static void notes_clear(void) { g_nnotes = 0; }
static int note_count(UINT code) { int n = 0; for (int i = 0; i < g_nnotes; i++) if (g_notes[i].code == code) n++; return n; }

static LRESULT record(LPARAM lp) {
    NMHDR *h = (NMHDR *)lp;
    if (g_nnotes < 64) { g_notes[g_nnotes].code = h->code; g_notes[g_nnotes].id = h->idFrom; g_notes[g_nnotes].from = h->hwndFrom; g_nnotes++; }
    if (h->code == TTN_GETDISPINFOW) wcs_cpy(((NMTTDISPINFOW *)lp)->szText, L"Dynamic");
    if (h->code == TTN_GETDISPINFOA) str_cpy(((NMTTDISPINFOA *)lp)->szText, "AnsiTip");
    if (h->code == TCN_SELCHANGING) return g_veto_tab;
    return 0;
}
static int g_drawitems, g_drawn_selected = -1;
static LRESULT CALLBACK ParentProcW(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NOTIFY) return record(lp);
    if (msg == WM_DRAWITEM) {
        DRAWITEMSTRUCT *d = (DRAWITEMSTRUCT *)lp;
        if (d->CtlType == ODT_TAB) { g_drawitems++; if (d->itemState & ODS_SELECTED) g_drawn_selected = (int)d->itemID; }
        return TRUE;
    }
    if (msg == WM_PAINT) { PAINTSTRUCT ps; BeginPaint(hwnd, &ps); EndPaint(hwnd, &ps); return 0; }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
static LRESULT CALLBACK ParentProcA(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NOTIFY) return record(lp);
    return DefWindowProcA(hwnd, msg, wp, lp);
}
static LRESULT CALLBACK PlainProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) { return DefWindowProcW(hwnd, msg, wp, lp); }

static void pump_until(HWND tip, int want_visible, DWORD ms) {
    DWORD start = GetTickCount();
    MSG m;
    while (GetTickCount() - start < ms) {
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
        if (!!IsWindowVisible(tip) == !!want_visible) return;
        Sleep(5);
    }
}

static HINSTANCE g_hinst;

static void tool_init(TTTOOLINFOW *ti, HWND hwnd, UINT_PTR id) {
    memset(ti, 0, sizeof(*ti));
    ti->cbSize = sizeof(*ti);
    ti->hwnd = hwnd;
    ti->uId = id;
}

static void test_tooltips(HWND parent) {
    HWND child = CreateWindowExW(0, L"PlainChild", L"", WS_CHILD | WS_VISIBLE, 200, 20, 80, 30, parent, (HMENU)50, g_hinst, NULL);
    HWND tip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, NULL, WS_POPUP | TTS_ALWAYSTIP, CW_USEDEFAULT, CW_USEDEFAULT,
                               CW_USEDEFAULT, CW_USEDEFAULT, parent, NULL, g_hinst, NULL);
    CHECK(child && tip);
    if (!child || !tip) return;
    TTTOOLINFOW ti;
    tool_init(&ti, parent, 1);
    ti.uFlags = 0;
    ti.rect.left = 10; ti.rect.top = 10; ti.rect.right = 60; ti.rect.bottom = 40;
    ti.lpszText = (WCHAR *)L"Hello";
    CHECK(SendMessageW(tip, TTM_ADDTOOLW, 0, (LPARAM)&ti));
    CHECK(!SendMessageW(tip, TTM_ADDTOOLW, 0, (LPARAM)&ti));   /* the same tool twice */
    tool_init(&ti, parent, (UINT_PTR)child);
    ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
    ti.lpszText = LPSTR_TEXTCALLBACKW;
    CHECK(SendMessageW(tip, TTM_ADDTOOLW, 0, (LPARAM)&ti));
    CHECK(SendMessageW(tip, TTM_GETTOOLCOUNT, 0, 0) == 2);

    WCHAR buf[80];
    tool_init(&ti, parent, 1);
    ti.lpszText = buf; buf[0] = 0;
    SendMessageW(tip, TTM_GETTEXTW, 80, (LPARAM)&ti);
    CHECK(wcs_eq(buf, L"Hello"));
    notes_clear();
    tool_init(&ti, parent, (UINT_PTR)child);
    ti.lpszText = buf; buf[0] = 0;
    SendMessageW(tip, TTM_GETTEXTW, 80, (LPARAM)&ti);
    CHECK(wcs_eq(buf, L"Dynamic"));
    CHECK(g_nnotes == 1 && g_notes[0].code == TTN_GETDISPINFOW && g_notes[0].id == (UINT_PTR)child && g_notes[0].from == tip);

    /* hit testing, enumeration, info */
    TTHITTESTINFOW ht;
    memset(&ht, 0, sizeof(ht));
    ht.hwnd = parent; ht.pt.x = 20; ht.pt.y = 20; ht.ti.cbSize = sizeof(TTTOOLINFOW);
    CHECK(SendMessageW(tip, TTM_HITTESTW, 0, (LPARAM)&ht) && ht.ti.uId == 1);
    ht.pt.x = 100; ht.pt.y = 100;
    CHECK(!SendMessageW(tip, TTM_HITTESTW, 0, (LPARAM)&ht));
    tool_init(&ti, NULL, 0);
    CHECK(SendMessageW(tip, TTM_ENUMTOOLSW, 1, (LPARAM)&ti) && ti.uId == (UINT_PTR)child && ti.lpszText == LPSTR_TEXTCALLBACKW);
    CHECK(!SendMessageW(tip, TTM_ENUMTOOLSW, 2, (LPARAM)&ti));
    tool_init(&ti, parent, 1);
    ti.lpszText = buf;
    CHECK(SendMessageW(tip, TTM_GETTOOLINFOW, 0, (LPARAM)&ti) && ti.rect.left == 10 && ti.rect.bottom == 40 && wcs_eq(buf, L"Hello"));
    ti.rect.left = 0; ti.rect.right = 30;
    SendMessageW(tip, TTM_NEWTOOLRECTW, 0, (LPARAM)&ti);
    ti.lpszText = (WCHAR *)L"Bye";
    SendMessageW(tip, TTM_UPDATETIPTEXTW, 0, (LPARAM)&ti);
    ti.lpszText = buf; ti.rect.left = 99;
    CHECK(SendMessageW(tip, TTM_GETTOOLINFOW, 0, (LPARAM)&ti) && ti.rect.left == 0 && ti.rect.right == 30 && wcs_eq(buf, L"Bye"));

    /* delays */
    CHECK(SendMessageW(tip, TTM_GETDELAYTIME, TTDT_INITIAL, 0) == 500 && SendMessageW(tip, TTM_GETDELAYTIME, TTDT_AUTOPOP, 0) == 5000);
    SendMessageW(tip, TTM_SETDELAYTIME, TTDT_INITIAL, 250);
    CHECK(SendMessageW(tip, TTM_GETDELAYTIME, TTDT_INITIAL, 0) == 250);
    SendMessageW(tip, TTM_SETDELAYTIME, TTDT_AUTOMATIC, -1);
    CHECK(SendMessageW(tip, TTM_GETDELAYTIME, TTDT_INITIAL, 0) == 500 && SendMessageW(tip, TTM_GETDELAYTIME, TTDT_RESHOW, 0) == 100);
    CHECK(SendMessageW(tip, TTM_SETMAXTIPWIDTH, 0, 300) == -1 && SendMessageW(tip, TTM_GETMAXTIPWIDTH, 0, 0) == 300);
    SendMessageW(tip, TTM_SETMAXTIPWIDTH, 0, -1);

    /* the subclassed tool shows its tip after the initial delay, and a click hides it */
    SendMessageW(tip, TTM_SETDELAYTIME, TTDT_INITIAL, 20);
    notes_clear();
    SendMessageW(child, WM_MOUSEMOVE, 0, MAKELPARAM(5, 5));
    CHECK(!IsWindowVisible(tip));
    pump_until(tip, 1, 3000);
    CHECK(IsWindowVisible(tip));
    CHECK(note_count(TTN_SHOW) == 1 && note_count(TTN_GETDISPINFOW) >= 1);
    tool_init(&ti, NULL, 0);
    CHECK(SendMessageW(tip, TTM_GETCURRENTTOOLW, 0, (LPARAM)&ti) && ti.uId == (UINT_PTR)child);
    SendMessageW(child, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(5, 5));
    CHECK(!IsWindowVisible(tip) && note_count(TTN_POP) == 1);
    CHECK(!SendMessageW(tip, TTM_GETCURRENTTOOLW, 0, 0));
    /* TTM_RELAYEVENT over the rectangle tool */
    MSG m;
    memset(&m, 0, sizeof(m));
    m.hwnd = parent; m.message = WM_MOUSEMOVE; m.lParam = MAKELPARAM(5, 15);
    SendMessageW(tip, TTM_RELAYEVENT, 0, (LPARAM)&m);
    pump_until(tip, 1, 3000);
    CHECK(IsWindowVisible(tip));
    m.lParam = MAKELPARAM(150, 150);
    SendMessageW(tip, TTM_RELAYEVENT, 0, (LPARAM)&m);
    CHECK(!IsWindowVisible(tip));

    /* tracking: shown where asked, drawn in the info colors */
    tool_init(&ti, parent, 7);
    ti.uFlags = TTF_TRACK | TTF_ABSOLUTE;
    ti.lpszText = (WCHAR *)L"Tracking tip";
    CHECK(SendMessageW(tip, TTM_ADDTOOLW, 0, (LPARAM)&ti));
    SendMessageW(tip, TTM_TRACKPOSITION, 0, MAKELPARAM(300, 200));
    notes_clear();
    SendMessageW(tip, TTM_TRACKACTIVATE, TRUE, (LPARAM)&ti);
    CHECK(IsWindowVisible(tip) && note_count(TTN_SHOW) == 1);
    RECT wr;
    GetWindowRect(tip, &wr);
    CHECK(wr.left == 300 && wr.top == 200 && wr.right > wr.left + 20 && wr.bottom > wr.top + 8);
    LRESULT bubble = SendMessageW(tip, TTM_GETBUBBLESIZE, 0, (LPARAM)&ti);
    CHECK(LOWORD(bubble) == wr.right - wr.left && HIWORD(bubble) == wr.bottom - wr.top);
    SendMessageW(tip, TTM_TRACKPOSITION, 0, MAKELPARAM(320, 210));
    GetWindowRect(tip, &wr);
    CHECK(wr.left == 320 && wr.top == 210);
    /* new text for the tool on show resizes the tip */
    int narrow = wr.right - wr.left;
    ti.lpszText = (WCHAR *)L"Tracking tip, now with a much longer text";
    SendMessageW(tip, TTM_SETTOOLINFOW, 0, (LPARAM)&ti);
    GetWindowRect(tip, &wr);
    CHECK(wr.right - wr.left > narrow + 40);
    ti.lpszText = (WCHAR *)L"Tracking tip";
    SendMessageW(tip, TTM_SETTOOLINFOW, 0, (LPARAM)&ti);
    GetWindowRect(tip, &wr);
    CHECK(wr.right - wr.left == narrow);
    UpdateWindow(tip);
    HDC dc = GetDC(tip);
    CHECK(GetPixel(dc, 0, 0) == GetSysColor(COLOR_WINDOWFRAME));
    CHECK(GetPixel(dc, 2, 2) == GetSysColor(COLOR_INFOBK));
    ReleaseDC(tip, dc);
    SendMessageW(tip, TTM_TRACKACTIVATE, FALSE, (LPARAM)&ti);
    CHECK(!IsWindowVisible(tip) && note_count(TTN_POP) == 1);

    /* a hover that started before the tracking tool was activated does not replace it */
    SendMessageW(child, WM_MOUSEMOVE, 0, MAKELPARAM(5, 5));
    SendMessageW(tip, TTM_TRACKACTIVATE, TRUE, (LPARAM)&ti);
    DWORD start = GetTickCount();
    while (GetTickCount() - start < 1200) {
        MSG pm;
        while (PeekMessageW(&pm, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&pm); DispatchMessageW(&pm); }
        Sleep(5);
    }
    TTTOOLINFOW cur;
    tool_init(&cur, NULL, 0);
    CHECK(SendMessageW(tip, TTM_GETCURRENTTOOLW, 0, (LPARAM)&cur) && cur.uId == 7);
    SendMessageW(tip, TTM_TRACKACTIVATE, FALSE, (LPARAM)&ti);

    /* the tip is wide enough for its title */
    static const WCHAR title[] = L"A long title over a short tip";
    CHECK(SendMessageW(tip, TTM_SETTITLEW, TTI_NONE, (LPARAM)title));
    ti.lpszText = (WCHAR *)L"x";
    SendMessageW(tip, TTM_SETTOOLINFOW, 0, (LPARAM)&ti);
    SendMessageW(tip, TTM_TRACKACTIVATE, TRUE, (LPARAM)&ti);
    HDC tdc = GetDC(tip);
    HFONT tf = (HFONT)SendMessageW(tip, WM_GETFONT, 0, 0);
    HGDIOBJ of = SelectObject(tdc, tf ? (HGDIOBJ)tf : GetStockObject(DEFAULT_GUI_FONT)); /* no font set: the tip draws with DEFAULT_GUI_FONT */
    SIZE ext;
    GetTextExtentPoint32W(tdc, title, (int)(sizeof(title) / sizeof(title[0])) - 1, &ext);
    SelectObject(tdc, of);
    ReleaseDC(tip, tdc);
    GetWindowRect(tip, &wr);
    CHECK(wr.right - wr.left >= ext.cx + 6);
    SendMessageW(tip, TTM_TRACKACTIVATE, FALSE, (LPARAM)&ti);
    SendMessageW(tip, TTM_SETTITLEW, TTI_NONE, (LPARAM)L"");

    tool_init(&ti, parent, 1);
    SendMessageW(tip, TTM_DELTOOLW, 0, (LPARAM)&ti);
    CHECK(SendMessageW(tip, TTM_GETTOOLCOUNT, 0, 0) == 2);
    DestroyWindow(tip);
    /* the subclass went with the tooltip: the child's procedure is its own again */
    CHECK((WNDPROC)GetWindowLongPtrW(child, GWLP_WNDPROC) == PlainProc);
    DestroyWindow(child);
}

/* A tool whose window is ANSI gets TTN_GETDISPINFOA. */
static void test_tooltips_ansi(void) {
    WNDCLASSA wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = ParentProcA; wc.hInstance = g_hinst; wc.lpszClassName = "TipsAnsiParent";
    CHECK(RegisterClassA(&wc));
    HWND owner = CreateWindowExA(0, "TipsAnsiParent", "a", WS_OVERLAPPEDWINDOW, 10, 10, 200, 100, NULL, NULL, g_hinst, NULL);
    HWND tip = CreateWindowExA(0, "tooltips_class32", NULL, WS_POPUP, 0, 0, 0, 0, owner, NULL, g_hinst, NULL);
    CHECK(owner && tip);
    if (!owner || !tip) return;
    TTTOOLINFOA ti;
    memset(&ti, 0, sizeof(ti));
    ti.cbSize = sizeof(ti); ti.hwnd = owner; ti.uId = 3; ti.lpszText = LPSTR_TEXTCALLBACKA;
    ti.rect.right = 50; ti.rect.bottom = 50;
    CHECK(SendMessageA(tip, TTM_ADDTOOLA, 0, (LPARAM)&ti));
    char buf[80] = "";
    ti.lpszText = buf;
    notes_clear();
    SendMessageA(tip, TTM_GETTEXTA, 80, (LPARAM)&ti);
    CHECK(str_eq(buf, "AnsiTip"));
    CHECK(g_nnotes == 1 && g_notes[0].code == TTN_GETDISPINFOA && g_notes[0].id == 3);
    DestroyWindow(tip);
    DestroyWindow(owner);
}

static int tab_insert(HWND tab, int at, const WCHAR *text, LPARAM param) {
    TCITEMW it;
    memset(&it, 0, sizeof(it));
    it.mask = TCIF_TEXT | TCIF_PARAM;
    it.pszText = (WCHAR *)text;
    it.lParam = param;
    return (int)SendMessageW(tab, TCM_INSERTITEMW, at, (LPARAM)&it);
}

static void test_tabs(HWND parent) {
    HWND tab = CreateWindowExW(0, WC_TABCONTROLW, L"", WS_CHILD | WS_VISIBLE, 10, 100, 300, 200, parent, (HMENU)60, g_hinst, NULL);
    CHECK(tab != NULL);
    if (!tab) return;
    CHECK(SendMessageW(tab, TCM_GETCURSEL, 0, 0) == -1);
    CHECK(tab_insert(tab, 0, L"One", 10) == 0);
    CHECK(tab_insert(tab, 5, L"Three", 30) == 1);   /* past the end: appended */
    CHECK(tab_insert(tab, 1, L"Two", 20) == 1);
    CHECK(SendMessageW(tab, TCM_GETITEMCOUNT, 0, 0) == 3);
    CHECK(SendMessageW(tab, TCM_GETCURSEL, 0, 0) == 0);  /* the first tab inserted is selected */
    /* TCM_REMOVEIMAGE takes the image out of the list too */
    HIMAGELIST il = ImageList_Create(16, 16, ILC_COLOR32, 2, 2);
    HBITMAP two = CreateBitmap(32, 16, 1, 32, NULL);
    CHECK(ImageList_Add(il, two, NULL) == 0 && ImageList_GetImageCount(il) == 2);
    SendMessageW(tab, TCM_SETIMAGELIST, 0, (LPARAM)il);
    SendMessageW(tab, TCM_REMOVEIMAGE, 0, 0);
    CHECK(ImageList_GetImageCount(il) == 1);
    SendMessageW(tab, TCM_SETIMAGELIST, 0, 0);
    ImageList_Destroy(il);
    DeleteObject(two);
    WCHAR buf[32];
    TCITEMW it;
    memset(&it, 0, sizeof(it));
    it.mask = TCIF_TEXT | TCIF_PARAM; it.pszText = buf; it.cchTextMax = 32;
    CHECK(SendMessageW(tab, TCM_GETITEMW, 1, (LPARAM)&it) && wcs_eq(buf, L"Two") && it.lParam == 20);
    CHECK(SendMessageW(tab, TCM_GETITEMW, 2, (LPARAM)&it) && wcs_eq(buf, L"Three") && it.lParam == 30);
    char abuf[32];
    TCITEMA ia;
    memset(&ia, 0, sizeof(ia));
    ia.mask = TCIF_TEXT; ia.pszText = abuf; ia.cchTextMax = 32;
    CHECK(SendMessageA(tab, TCM_GETITEMA, 0, (LPARAM)&ia) && str_eq(abuf, "One"));
    CHECK(!SendMessageW(tab, TCM_SETITEMEXTRA, 4, 0));     /* only before the first item */

    RECT r0, r1, r2;
    CHECK(SendMessageW(tab, TCM_GETITEMRECT, 0, (LPARAM)&r0) && SendMessageW(tab, TCM_GETITEMRECT, 1, (LPARAM)&r1) && SendMessageW(tab, TCM_GETITEMRECT, 2, (LPARAM)&r2));
    CHECK(r1.left >= r0.right && r2.left >= r1.right && r0.top == r1.top && r0.bottom - r0.top > 10);
    CHECK(r2.right - r2.left > r1.right - r1.left);       /* "Three" is wider than "Two" */
    TCHITTESTINFO ht;
    ht.pt.x = (r2.left + r2.right) / 2; ht.pt.y = (r2.top + r2.bottom) / 2;
    CHECK(SendMessageW(tab, TCM_HITTEST, 0, (LPARAM)&ht) == 2 && (ht.flags & TCHT_ONITEM));
    ht.pt.x = 290; ht.pt.y = 150;
    CHECK(SendMessageW(tab, TCM_HITTEST, 0, (LPARAM)&ht) == -1 && ht.flags == TCHT_NOWHERE);

    /* a click: TCN_SELCHANGING, TCN_SELCHANGE, then NM_CLICK on the way up */
    notes_clear();
    LPARAM at = MAKELPARAM((r2.left + r2.right) / 2, (r2.top + r2.bottom) / 2);
    SendMessageW(tab, WM_LBUTTONDOWN, MK_LBUTTON, at);
    SendMessageW(tab, WM_LBUTTONUP, 0, at);
    CHECK(g_nnotes == 3 && g_notes[0].code == TCN_SELCHANGING && g_notes[1].code == TCN_SELCHANGE && g_notes[2].code == NM_CLICK);
    CHECK(g_notes[1].id == 60 && g_notes[1].from == tab);
    CHECK(SendMessageW(tab, TCM_GETCURSEL, 0, 0) == 2);
    g_veto_tab = 1;
    at = MAKELPARAM((r0.left + r0.right) / 2, (r0.top + r0.bottom) / 2);
    SendMessageW(tab, WM_LBUTTONDOWN, MK_LBUTTON, at);
    SendMessageW(tab, WM_LBUTTONUP, 0, at);
    g_veto_tab = 0;
    CHECK(SendMessageW(tab, TCM_GETCURSEL, 0, 0) == 2);
    notes_clear();
    SendMessageW(tab, WM_KEYDOWN, VK_LEFT, 0);
    CHECK(SendMessageW(tab, TCM_GETCURSEL, 0, 0) == 1);
    CHECK(g_nnotes == 3 && g_notes[0].code == TCN_KEYDOWN && g_notes[1].code == TCN_SELCHANGING && g_notes[2].code == TCN_SELCHANGE);
    notes_clear();
    CHECK(SendMessageW(tab, TCM_SETCURSEL, 0, 0) == 1);
    CHECK(g_nnotes == 0 && SendMessageW(tab, TCM_GETCURSEL, 0, 0) == 0);
    CHECK(SendMessageW(tab, TCM_SETCURSEL, 9, 0) == -1);

    /* the display area */
    RECT d;
    GetClientRect(tab, &d);
    SendMessageW(tab, TCM_ADJUSTRECT, FALSE, (LPARAM)&d);
    CHECK(d.top >= r0.bottom && d.left > 0 && d.right < 300);
    SendMessageW(tab, TCM_ADJUSTRECT, TRUE, (LPARAM)&d);
    CHECK(d.left == 0 && d.top == 0 && d.right == 300 && d.bottom == 200);

    /* drawing: the faces, a tab's highlight edge */
    UpdateWindow(parent);
    HDC dc = GetDC(tab);
    CHECK(GetPixel(dc, (r1.left + r1.right) / 2, r1.top + 3) == GetSysColor(COLOR_BTNFACE));
    /* tab 2's left edge (the selected tab 0 is drawn 2 pixels wider and covers tab 1's) */
    CHECK(GetPixel(dc, r2.left, (r2.top + r2.bottom) / 2) == GetSysColor(COLOR_BTNHIGHLIGHT));
    CHECK(GetPixel(dc, r2.right - 1, (r2.top + r2.bottom) / 2) == GetSysColor(COLOR_3DDKSHADOW));
    CHECK(GetPixel(dc, 150, 150) == GetSysColor(COLOR_BTNFACE));
    ReleaseDC(tab, dc);

    /* deleting the selected tab leaves no selection */
    CHECK(SendMessageW(tab, TCM_DELETEITEM, 0, 0));
    CHECK(SendMessageW(tab, TCM_GETITEMCOUNT, 0, 0) == 2 && SendMessageW(tab, TCM_GETCURSEL, 0, 0) == -1);
    CHECK(SendMessageW(tab, TCM_DELETEALLITEMS, 0, 0) && SendMessageW(tab, TCM_GETITEMCOUNT, 0, 0) == 0);
    DestroyWindow(tab);

    /* owner-drawn tabs ask the parent to draw */
    tab = CreateWindowExW(0, WC_TABCONTROLW, L"", WS_CHILD | WS_VISIBLE | TCS_OWNERDRAWFIXED, 10, 100, 300, 100, parent, (HMENU)61, g_hinst, NULL);
    tab_insert(tab, 0, L"A", 0);
    tab_insert(tab, 1, L"B", 0);
    SendMessageW(tab, TCM_SETCURSEL, 1, 0);
    g_drawitems = 0;
    UpdateWindow(parent);
    CHECK(g_drawitems == 2 && g_drawn_selected == 1);
    DestroyWindow(tab);
}

/* Property sheet pages: their callback sees PSPCB_ADDREF on creation and PSPCB_RELEASE on
   destruction; icons at a size come back as an HRESULT. (A missing icon resource can't be
   checked yet: until resources.c lands, the icon loader returns a placeholder handle.) */
static int g_psp_calls[3];
static LPARAM g_psp_lparam;
static UINT CALLBACK PageCallback(HWND hwnd, UINT msg, LPPROPSHEETPAGEW ppsp) {
    (void)hwnd;
    if (msg < 3) g_psp_calls[msg]++;
    if (ppsp) g_psp_lparam = ppsp->lParam;
    return 1;
}
static void test_pages_and_icons(void) {
    PROPSHEETPAGEW psp;
    memset(&psp, 0, sizeof(psp));
    psp.dwSize = sizeof(psp);
    psp.dwFlags = PSP_USECALLBACK;
    psp.hInstance = g_hinst;
    psp.lParam = 0x4242;
    psp.pfnCallback = PageCallback;
    HPROPSHEETPAGE page = CreatePropertySheetPageW(&psp);
    CHECK(page != NULL && g_psp_calls[PSPCB_ADDREF] == 1 && g_psp_lparam == 0x4242);
    CHECK(DestroyPropertySheetPage(page) && g_psp_calls[PSPCB_RELEASE] == 1);
    psp.dwSize = 8;
    CHECK(CreatePropertySheetPageW(&psp) == NULL);
    HICON icon = NULL;
    CHECK(LoadIconMetric(NULL, (PCWSTR)IDI_APPLICATION, LIM_SMALL, &icon) == S_OK && icon != NULL);
}

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    g_hinst = GetModuleHandleW(NULL);
    InitCommonControls();
    WNDCLASSW wc;
    memset(&wc, 0, sizeof(wc));
    wc.hInstance = g_hinst;
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpfnWndProc = ParentProcW; wc.lpszClassName = L"TipsParent";
    CHECK(RegisterClassW(&wc));
    wc.lpfnWndProc = PlainProc; wc.lpszClassName = L"PlainChild";
    CHECK(RegisterClassW(&wc));
    HWND parent = CreateWindowExW(0, L"TipsParent", L"tips", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 100, 100, 480, 360, NULL, NULL, g_hinst, NULL);
    CHECK(parent != NULL);
    if (parent) {
        test_tooltips(parent);
        test_tabs(parent);
        DestroyWindow(parent);
    }
    test_tooltips_ansi();
    test_pages_and_icons();
    put(g_fails ? "gui_comctl_tips=fail\n" : "gui_comctl_tips=ok\n");
    ExitProcess(g_fails ? 1 : 0);
}
