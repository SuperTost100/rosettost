/* comctl32 end-to-end fixture: the toolbar (ToolbarWindow32, CreateToolbarEx,
   CreateMappedBitmap) and the rebar (ReBarWindow32). It drives the controls with messages and
   clicks, records the WM_COMMAND and WM_NOTIFY traffic its parent windows get, and reads the
   drawn pixels back with GetPixel. Prints one "fail:" line per broken check, then
   "gui_comctl_tool=ok" or "gui_comctl_tool=fail". Resources come from gui_comctl_tool_win64.rc. */
#include <stdint.h>
#include <windows.h>
#include <commctrl.h>

/* -nostdlib: the compiler may still call these for structure copies */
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
/* "Tip <n>" into a buffer of `cap` characters */
static void tip_w(WCHAR *d, int cap, int n) {
    char t[16]; int k = 0, i = 0;
    do { t[k++] = (char)('0' + n % 10); n /= 10; } while (n);
    const char *p = "Tip ";
    while (*p && i < cap - 1) d[i++] = (WCHAR)*p++;
    while (k && i < cap - 1) d[i++] = (WCHAR)t[--k];
    d[i] = 0;
}
static void tip_a(char *d, int cap, int n) {
    WCHAR w[16]; tip_w(w, 16, n);
    int i = 0;
    while (w[i] && i < cap - 1) { d[i] = (char)w[i]; i++; }
    d[i] = 0;
}

/* ---- the parent's log ---- */
typedef struct { UINT msg, code; int id, a, b; DWORD flags; HWND from; RECT rc; } Ev;
static Ev g_ev[256];
static int g_nev;
static LRESULT g_drop_ret;

static void ev_clear(void) { g_nev = 0; }
static int ev_count(UINT msg, UINT code) { int n = 0; for (int i = 0; i < g_nev; i++) if (g_ev[i].msg == msg && (msg != WM_NOTIFY || g_ev[i].code == code)) n++; return n; }
static int ev_index(UINT msg, UINT code) { for (int i = 0; i < g_nev; i++) if (g_ev[i].msg == msg && (msg != WM_NOTIFY || g_ev[i].code == code)) return i; return -1; }
static const Ev *ev_last(UINT msg, UINT code) { for (int i = g_nev - 1; i >= 0; i--) if (g_ev[i].msg == msg && (msg != WM_NOTIFY || g_ev[i].code == code)) return &g_ev[i]; return NULL; }
static Ev *ev_add(UINT msg) {
    static Ev spare;
    Ev *e = g_nev < 256 ? &g_ev[g_nev++] : &spare;
    memset(e, 0, sizeof(*e));
    e->msg = msg;
    return e;
}

static LRESULT record(WPARAM wp, LPARAM lp, UINT msg) {
    if (msg == WM_COMMAND) {
        Ev *e = ev_add(WM_COMMAND);
        e->id = LOWORD(wp); e->a = HIWORD(wp); e->from = (HWND)lp;
        return 0;
    }
    NMHDR *h = (NMHDR *)lp;
    Ev *e = ev_add(WM_NOTIFY);
    e->code = h->code; e->from = h->hwndFrom;
    switch (h->code) {
    case NM_CLICK: case NM_RCLICK: e->id = (int)((NMMOUSE *)lp)->dwItemSpec; break;
    case TBN_DROPDOWN: e->id = ((NMTOOLBARW *)lp)->iItem; e->rc = ((NMTOOLBARW *)lp)->rcButton; return g_drop_ret;
    case TBN_HOTITEMCHANGE: {
        NMTBHOTITEM *ht = (NMTBHOTITEM *)lp;
        e->a = ht->idOld; e->b = ht->idNew; e->flags = ht->dwFlags;
        break;
    }
    case TBN_GETINFOTIPW: {
        NMTBGETINFOTIPW *gi = (NMTBGETINFOTIPW *)lp;
        e->id = gi->iItem;
        tip_w(gi->pszText, gi->cchTextMax, gi->iItem);
        break;
    }
    case TBN_GETINFOTIPA: {
        NMTBGETINFOTIPA *gi = (NMTBGETINFOTIPA *)lp;
        e->id = gi->iItem;
        tip_a(gi->pszText, gi->cchTextMax, gi->iItem);
        break;
    }
    case RBN_CHILDSIZE: {
        NMREBARCHILDSIZE *cs = (NMREBARCHILDSIZE *)lp;
        e->id = (int)cs->wID; e->a = (int)cs->uBand; e->rc = cs->rcChild;
        break;
    }
    default: break;
    }
    return 0;
}

static LRESULT CALLBACK ParentProcW(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_COMMAND || msg == WM_NOTIFY) return record(wp, lp, msg);
    return DefWindowProcW(hwnd, msg, wp, lp);
}
static LRESULT CALLBACK ChildProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) { return DefWindowProcW(hwnd, msg, wp, lp); }
static LRESULT CALLBACK ParentProcA(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_COMMAND || msg == WM_NOTIFY) return record(wp, lp, msg);
    return DefWindowProcA(hwnd, msg, wp, lp);
}

/* ---- helpers ---- */
static HBITMAP make_strip(int w, int h, const DWORD *colors, void **bits_out) {
    BITMAPINFO bi;
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    void *bits = NULL;
    HBITMAP hb = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (hb && bits) for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) ((DWORD *)bits)[y * w + x] = colors[x / h];
    if (bits_out) *bits_out = bits;
    return hb;
}
static void set_btn(TBBUTTON *b, int image, int id, BYTE state, BYTE style, INT_PTR str) {
    memset(b, 0, sizeof(*b));
    b->iBitmap = image; b->idCommand = id; b->fsState = state; b->fsStyle = style; b->iString = str;
}
static RECT item_rect(HWND tb, int i) { RECT r; memset(&r, 0, sizeof(r)); SendMessageW(tb, TB_GETITEMRECT, i, (LPARAM)&r); return r; }
static void click_at(HWND tb, int x, int y) {
    SendMessageW(tb, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
    SendMessageW(tb, WM_LBUTTONUP, 0, MAKELPARAM(x, y));
}
static void click(HWND tb, int i) { RECT r = item_rect(tb, i); click_at(tb, (r.left + r.right) / 2, (r.top + r.bottom) / 2); }
static int checked(HWND tb, int id) { return SendMessageW(tb, TB_ISBUTTONCHECKED, id, 0) != 0; }
/* text pixels: antialiased black text on the button face is well below the face's 0xF0 */
static int dark(COLORREF c) { return GetRValue(c) < 0xB0 && GetGValue(c) < 0xB0 && GetBValue(c) < 0xB0; }
static int has_dark(HDC dc, RECT r) {
    for (int y = r.top; y < r.bottom; y++) for (int x = r.left; x < r.right; x++) if (dark(GetPixel(dc, x, y))) return 1;
    return 0;
}
static RECT child_rect(HWND child, HWND in) { RECT r; GetWindowRect(child, &r); MapWindowPoints(NULL, in, (POINT *)&r, 2); return r; }

/* ---- the toolbar ---- */
static void test_toolbar(HWND parent, HINSTANCE hinst) {
    HWND tb = CreateWindowExW(0, TOOLBARCLASSNAMEW, NULL, WS_CHILD | WS_VISIBLE | TBSTYLE_FLAT | CCS_NODIVIDER, 0, 0, 0, 0,
                              parent, (HMENU)200, hinst, NULL);
    CHECK(tb != NULL);
    if (!tb) return;
    CHECK(sizeof(TBBUTTON) == 32);
    SendMessageW(tb, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0);
    /* images: red, green, blue, yellow */
    HIMAGELIST il = ImageList_Create(16, 16, ILC_COLOR32, 4, 4);
    static const DWORD colors[4] = { 0x00FF0000u, 0x0000FF00u, 0x000000FFu, 0x00FFFF00u };
    HBITMAP strip = make_strip(64, 16, colors, NULL);
    CHECK(ImageList_Add(il, strip, NULL) == 0);
    CHECK(SendMessageW(tb, TB_SETIMAGELIST, 0, (LPARAM)il) == 0);
    CHECK((HIMAGELIST)SendMessageW(tb, TB_GETIMAGELIST, 0, 0) == il);

    TBBUTTON b[8];
    set_btn(&b[0], 0, 101, TBSTATE_ENABLED, BTNS_BUTTON, -1);
    set_btn(&b[1], 0, 0, 0, BTNS_SEP, -1);
    set_btn(&b[2], 1, 102, TBSTATE_ENABLED, BTNS_CHECK, -1);
    set_btn(&b[3], 2, 103, TBSTATE_ENABLED, BTNS_CHECKGROUP, -1);
    set_btn(&b[4], 3, 104, TBSTATE_ENABLED, BTNS_CHECKGROUP, -1);
    set_btn(&b[5], 0, 0, 0, BTNS_SEP, -1);
    set_btn(&b[6], 0, 105, TBSTATE_ENABLED, BTNS_DROPDOWN, -1);
    set_btn(&b[7], 3, 106, 0, BTNS_BUTTON, -1);
    CHECK(SendMessageW(tb, TB_ADDBUTTONSW, 8, (LPARAM)b));
    CHECK(SendMessageW(tb, TB_BUTTONCOUNT, 0, 0) == 8);
    CHECK(SendMessageW(tb, TB_COMMANDTOINDEX, 102, 0) == 2);
    CHECK(SendMessageW(tb, TB_COMMANDTOINDEX, 106, 0) == 7);
    CHECK(SendMessageW(tb, TB_COMMANDTOINDEX, 999, 0) == -1);
    /* insert before index 1, then delete it again */
    TBBUTTON ins;
    set_btn(&ins, 1, 107, TBSTATE_ENABLED, BTNS_BUTTON, -1);
    CHECK(SendMessageW(tb, TB_INSERTBUTTONW, 1, (LPARAM)&ins));
    CHECK(SendMessageW(tb, TB_BUTTONCOUNT, 0, 0) == 9);
    CHECK(SendMessageW(tb, TB_COMMANDTOINDEX, 107, 0) == 1);
    CHECK(SendMessageW(tb, TB_COMMANDTOINDEX, 102, 0) == 3);
    CHECK(SendMessageW(tb, TB_DELETEBUTTON, 1, 0));
    CHECK(!SendMessageW(tb, TB_DELETEBUTTON, 40, 0));
    CHECK(SendMessageW(tb, TB_BUTTONCOUNT, 0, 0) == 8);
    CHECK(SendMessageW(tb, TB_COMMANDTOINDEX, 107, 0) == -1);
    CHECK(SendMessageW(tb, TB_COMMANDTOINDEX, 102, 0) == 2);
    TBBUTTON got;
    memset(&got, 0, sizeof(got));
    CHECK(SendMessageW(tb, TB_GETBUTTON, 2, (LPARAM)&got) && got.idCommand == 102 && got.fsStyle == BTNS_CHECK && got.iBitmap == 1);

    /* geometry: buttons the button size, separators 8 pixels, the toolbar across the parent's top */
    CHECK(SendMessageW(tb, TB_SETBUTTONSIZE, 0, MAKELONG(30, 28)));
    SendMessageW(tb, TB_AUTOSIZE, 0, 0);
    CHECK(SendMessageW(tb, TB_GETBUTTONSIZE, 0, 0) == MAKELONG(30, 28));
    RECT r0 = item_rect(tb, 0), r1 = item_rect(tb, 1), r2 = item_rect(tb, 2), r5 = item_rect(tb, 5), r7 = item_rect(tb, 7);
    CHECK(r0.left == 0 && r0.top == 0 && r0.right == 30 && r0.bottom == 28);
    CHECK(r1.left == r0.right && r1.right - r1.left == 8 && r1.bottom - r1.top == 28);
    CHECK(r2.left == r1.right && r2.right - r2.left == 30);
    CHECK(SendMessageW(tb, TB_GETROWS, 0, 0) == 1);
    SIZE mx;
    CHECK(SendMessageW(tb, TB_GETMAXSIZE, 0, (LPARAM)&mx) && mx.cx == r7.right && mx.cy == 28);
    RECT wr, pc;
    GetWindowRect(tb, &wr);
    MapWindowPoints(NULL, parent, (POINT *)&wr, 2);
    GetClientRect(parent, &pc);
    CHECK(wr.left == 0 && wr.top == 0 && wr.right == pc.right);
    CHECK(wr.bottom - wr.top >= 28 && wr.bottom - wr.top <= 34);
    RECT byid;
    CHECK(SendMessageW(tb, TB_GETRECT, 102, (LPARAM)&byid) && byid.left == r2.left && byid.right == r2.right);
    POINT pt = { (r2.left + r2.right) / 2, 10 };
    CHECK(SendMessageW(tb, TB_HITTEST, 0, (LPARAM)&pt) == 2);
    pt.x = (r5.left + r5.right) / 2;
    CHECK(SendMessageW(tb, TB_HITTEST, 0, (LPARAM)&pt) == -5);
    pt.x = pc.right - 2;
    CHECK(SendMessageW(tb, TB_HITTEST, 0, (LPARAM)&pt) == -1);

    /* a click: NM_CLICK, then WM_COMMAND with the id */
    ev_clear();
    click(tb, 0);
    CHECK(ev_count(WM_COMMAND, 0) == 1);
    const Ev *cmd = ev_last(WM_COMMAND, 0);
    CHECK(cmd && cmd->id == 101 && cmd->a == 0 && cmd->from == tb);
    CHECK(ev_index(WM_NOTIFY, NM_CLICK) >= 0 && ev_index(WM_NOTIFY, NM_CLICK) < ev_index(WM_COMMAND, 0));
    CHECK(ev_last(WM_NOTIFY, NM_CLICK) && ev_last(WM_NOTIFY, NM_CLICK)->id == 101);
    /* pressed while the button is down; released outside, no command */
    ev_clear();
    SendMessageW(tb, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(10, 10));
    CHECK(SendMessageW(tb, TB_ISBUTTONPRESSED, 101, 0));
    SendMessageW(tb, WM_LBUTTONUP, 0, MAKELPARAM((r2.left + r2.right) / 2, 10));
    CHECK(!SendMessageW(tb, TB_ISBUTTONPRESSED, 101, 0));
    CHECK(ev_count(WM_COMMAND, 0) == 0);
    /* a disabled button does nothing */
    ev_clear();
    click(tb, 7);
    CHECK(ev_count(WM_COMMAND, 0) == 0);
    CHECK(SendMessageW(tb, TB_ISBUTTONENABLED, 106, 0) == 0);
    CHECK(SendMessageW(tb, TB_ENABLEBUTTON, 106, TRUE));
    click(tb, 7);
    CHECK(ev_count(WM_COMMAND, 0) == 1 && ev_last(WM_COMMAND, 0)->id == 106);
    CHECK(SendMessageW(tb, TB_ENABLEBUTTON, 106, FALSE));
    CHECK(SendMessageW(tb, TB_GETSTATE, 106, 0) == 0);
    /* a check button toggles */
    ev_clear();
    click(tb, 2);
    CHECK(checked(tb, 102));
    click(tb, 2);
    CHECK(!checked(tb, 102));
    CHECK(ev_count(WM_COMMAND, 0) == 2 && ev_last(WM_COMMAND, 0)->id == 102);
    /* a check group keeps one button checked */
    click(tb, 3);
    CHECK(checked(tb, 103) && !checked(tb, 104));
    click(tb, 4);
    CHECK(!checked(tb, 103) && checked(tb, 104));
    click(tb, 4);
    CHECK(checked(tb, 104));
    CHECK(SendMessageW(tb, TB_CHECKBUTTON, 103, TRUE));
    CHECK(checked(tb, 103) && !checked(tb, 104));

    /* drop-down: the whole button without TBSTYLE_EX_DRAWDDARROWS */
    ev_clear();
    g_drop_ret = TBDDRET_DEFAULT;
    click(tb, 6);
    CHECK(ev_count(WM_NOTIFY, TBN_DROPDOWN) == 1 && ev_last(WM_NOTIFY, TBN_DROPDOWN)->id == 105);
    CHECK(ev_count(WM_COMMAND, 0) == 0);
    ev_clear();
    g_drop_ret = TBDDRET_TREATPRESSED;
    click(tb, 6);
    CHECK(ev_count(WM_NOTIFY, TBN_DROPDOWN) == 1 && ev_count(WM_COMMAND, 0) == 1 && ev_last(WM_COMMAND, 0)->id == 105);
    g_drop_ret = TBDDRET_DEFAULT;
    /* with the arrows drawn: the arrow drops down, the button part is a button */
    RECT r6 = item_rect(tb, 6);
    CHECK(SendMessageW(tb, TB_SETEXTENDEDSTYLE, 0, TBSTYLE_EX_DRAWDDARROWS) == 0);
    CHECK(SendMessageW(tb, TB_GETEXTENDEDSTYLE, 0, 0) == TBSTYLE_EX_DRAWDDARROWS);
    RECT r6d = item_rect(tb, 6);
    CHECK(r6d.right - r6d.left > r6.right - r6.left);
    ev_clear();
    click_at(tb, r6d.right - 3, 10);
    CHECK(ev_count(WM_NOTIFY, TBN_DROPDOWN) == 1 && ev_count(WM_COMMAND, 0) == 0);
    const Ev *dd = ev_last(WM_NOTIFY, TBN_DROPDOWN);
    CHECK(dd && dd->rc.left == r6d.left && dd->rc.right == r6d.right);
    ev_clear();
    click_at(tb, r6d.left + 5, 10);
    CHECK(ev_count(WM_NOTIFY, TBN_DROPDOWN) == 0 && ev_count(WM_COMMAND, 0) == 1 && ev_last(WM_COMMAND, 0)->id == 105);

    /* hot tracking in a flat toolbar */
    ev_clear();
    SendMessageW(tb, WM_MOUSEMOVE, 0, MAKELPARAM(10, 10));
    const Ev *hot = ev_last(WM_NOTIFY, TBN_HOTITEMCHANGE);
    CHECK(hot && hot->a == 0 && hot->b == 101 && (hot->flags & HICF_MOUSE) && (hot->flags & HICF_ENTERING));
    CHECK(SendMessageW(tb, TB_GETHOTITEM, 0, 0) == 0);
    SendMessageW(tb, WM_MOUSEMOVE, 0, MAKELPARAM((r2.left + r2.right) / 2, 10));
    hot = ev_last(WM_NOTIFY, TBN_HOTITEMCHANGE);
    CHECK(hot && hot->a == 101 && hot->b == 102 && !(hot->flags & HICF_ENTERING));
    SendMessageW(tb, WM_MOUSEMOVE, 0, MAKELPARAM(pc.right - 2, 10));
    hot = ev_last(WM_NOTIFY, TBN_HOTITEMCHANGE);
    CHECK(hot && hot->a == 102 && (hot->flags & HICF_LEAVING));
    CHECK(SendMessageW(tb, TB_GETHOTITEM, 0, 0) == -1);
    CHECK(ev_count(WM_NOTIFY, TBN_HOTITEMCHANGE) == 3);

    /* drawn: the button face, the images, a checked button's dither, a disabled image */
    CHECK(SendMessageW(tb, TB_CHECKBUTTON, 102, TRUE));
    r7 = item_rect(tb, 7);
    UpdateWindow(parent);
    HDC dc = GetDC(tb);
    COLORREF face = GetSysColor(COLOR_BTNFACE);
    CHECK(GetPixel(dc, r0.left + 2, r0.top + 2) == face && GetPixel(dc, r0.left + 3, r0.top + 2) == face);
    CHECK(GetPixel(dc, (r0.left + r0.right) / 2, (r0.top + r0.bottom) / 2) == RGB(255, 0, 0));
    CHECK(GetPixel(dc, (r2.left + r2.right) / 2 + 1, (r2.top + r2.bottom) / 2 + 1) == RGB(0, 255, 0));
    COLORREF d1 = GetPixel(dc, r2.left + 2, r2.top + 2), d2 = GetPixel(dc, r2.left + 3, r2.top + 2);
    CHECK(d1 != d2 && (d1 == GetSysColor(COLOR_BTNHIGHLIGHT) || d2 == GetSysColor(COLOR_BTNHIGHLIGHT)));
    COLORREF dis = GetPixel(dc, (r7.left + r7.right) / 2, (r7.top + r7.bottom) / 2);
    CHECK(dis != CLR_INVALID && dis != RGB(255, 255, 0));
    ReleaseDC(tb, dc);

    /* hiding a button moves the ones after it */
    CHECK(SendMessageW(tb, TB_HIDEBUTTON, 101, TRUE));
    CHECK(SendMessageW(tb, TB_ISBUTTONHIDDEN, 101, 0));
    RECT h1 = item_rect(tb, 1);
    CHECK(h1.left == 0);
    CHECK(!SendMessageW(tb, TB_GETITEMRECT, 0, (LPARAM)&h1));
    CHECK(SendMessageW(tb, TB_HIDEBUTTON, 101, FALSE));
    CHECK(item_rect(tb, 1).left == 30);

    /* button info */
    TBBUTTONINFOW bi;
    memset(&bi, 0, sizeof(bi));
    bi.cbSize = sizeof(bi);
    CHECK(sizeof(bi) == 48);
    bi.dwMask = TBIF_TEXT | TBIF_LPARAM;
    bi.pszText = (WCHAR *)L"Run";
    bi.lParam = 77;
    CHECK(SendMessageW(tb, TB_SETBUTTONINFOW, 101, (LPARAM)&bi));
    WCHAR wbuf[16];
    memset(&bi, 0, sizeof(bi));
    bi.cbSize = sizeof(bi);
    bi.dwMask = TBIF_TEXT | TBIF_LPARAM | TBIF_COMMAND | TBIF_STYLE | TBIF_BYINDEX;
    bi.pszText = wbuf; bi.cchText = 16;
    CHECK(SendMessageW(tb, TB_GETBUTTONINFOW, 0, (LPARAM)&bi) == 0);
    CHECK(bi.idCommand == 101 && bi.lParam == 77 && bi.fsStyle == BTNS_BUTTON && wcs_eq(wbuf, L"Run"));
    CHECK(SendMessageW(tb, TB_GETBUTTONTEXTW, 101, 0) == 3);
    bi.cbSize = 12;
    CHECK(SendMessageW(tb, TB_GETBUTTONINFOW, 0, (LPARAM)&bi) == -1);
    bi.cbSize = sizeof(bi);
    bi.dwMask = TBIF_COMMAND;
    CHECK(SendMessageW(tb, TB_GETBUTTONINFOW, 999, (LPARAM)&bi) == -1);

    /* the tooltip's TTN_GETDISPINFO becomes TBN_GETINFOTIPW for a Unicode parent */
    ev_clear();
    NMTTDISPINFOW di;
    memset(&di, 0, sizeof(di));
    di.hdr.hwndFrom = tb; di.hdr.idFrom = 102; di.hdr.code = TTN_GETDISPINFOW;
    SendMessageW(tb, WM_NOTIFY, 102, (LPARAM)&di);
    CHECK(ev_count(WM_NOTIFY, TBN_GETINFOTIPW) == 1 && ev_count(WM_NOTIFY, TBN_GETINFOTIPA) == 0);
    CHECK(ev_last(WM_NOTIFY, TBN_GETINFOTIPW) && ev_last(WM_NOTIFY, TBN_GETINFOTIPW)->id == 102);
    CHECK(di.lpszText && wcs_eq(di.lpszText, L"Tip 102"));

    /* the string pool */
    CHECK(SendMessageW(tb, TB_ADDSTRINGW, 0, (LPARAM)L"One\0Two\0") == 0);
    CHECK(SendMessageW(tb, TB_ADDSTRINGW, 0, (LPARAM)L"Three\0") == 2);

    DestroyWindow(tb);
    ImageList_Destroy(il);
    DeleteObject(strip);
}

/* Text buttons without images, BTNS_AUTOSIZE, CCS_NORESIZE and the divider. */
static void test_text_toolbar(HWND parent, HINSTANCE hinst) {
    HWND tb = CreateWindowExW(0, TOOLBARCLASSNAMEW, NULL, WS_CHILD | WS_VISIBLE | CCS_NORESIZE | CCS_NOPARENTALIGN, 0, 100, 300, 40,
                              parent, (HMENU)201, hinst, NULL);
    CHECK(tb != NULL);
    if (!tb) return;
    SendMessageW(tb, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0);
    CHECK(SendMessageW(tb, TB_ADDSTRINGW, 0, (LPARAM)L"Go\0Wide label text\0") == 0);
    TBBUTTON b[3];
    set_btn(&b[0], I_IMAGENONE, 301, TBSTATE_ENABLED, BTNS_BUTTON, 0);
    set_btn(&b[1], I_IMAGENONE, 302, TBSTATE_ENABLED, BTNS_AUTOSIZE, 1);
    set_btn(&b[2], I_IMAGENONE, 303, TBSTATE_ENABLED, BTNS_BUTTON, (INT_PTR)L"Direct");
    CHECK(SendMessageW(tb, TB_ADDBUTTONSW, 3, (LPARAM)b));
    SendMessageW(tb, TB_AUTOSIZE, 0, 0);
    RECT wr, cr;
    GetWindowRect(tb, &wr);
    GetClientRect(tb, &cr);
    CHECK(wr.right - wr.left == 300 && wr.bottom - wr.top == 40);  /* CCS_NORESIZE keeps the size */
    CHECK(cr.bottom == 38);                                         /* the divider takes two pixels */
    WCHAR buf[32];
    CHECK(SendMessageW(tb, TB_GETBUTTONTEXTW, 301, (LPARAM)buf) == 2 && wcs_eq(buf, L"Go"));
    CHECK(SendMessageW(tb, TB_GETBUTTONTEXTW, 303, (LPARAM)buf) == 6 && wcs_eq(buf, L"Direct"));
    CHECK(SendMessageW(tb, TB_GETBUTTONTEXTW, 999, (LPARAM)buf) == -1);
    RECT a = item_rect(tb, 0), w = item_rect(tb, 1), c = item_rect(tb, 2);
    CHECK(a.right - a.left == c.right - c.left);   /* the shared width */
    CHECK(w.right - w.left > a.right - a.left);    /* BTNS_AUTOSIZE fits its longer text */
    CHECK(a.right - a.left >= 24);
    UpdateWindow(parent);
    HDC dc = GetDC(tb);
    CHECK(has_dark(dc, a));                        /* the text is drawn */
    CHECK(has_dark(dc, c));
    CHECK(!has_dark(dc, (RECT){ c.right + 4, 2, c.right + 30, 30 }));
    ReleaseDC(tb, dc);
    DestroyWindow(tb);
}

/* TB_ADDBITMAP from a bitmap handle and from resources, CreateMappedBitmap, CreateToolbarEx,
   string resources. */
static void test_bitmaps(HWND parent, HINSTANCE hinst) {
    HWND tb = CreateWindowExW(0, TOOLBARCLASSNAMEW, NULL, WS_CHILD | WS_VISIBLE | TBSTYLE_FLAT | CCS_NORESIZE | CCS_NODIVIDER, 0, 0, 300, 30,
                              parent, (HMENU)202, hinst, NULL);
    CHECK(tb != NULL);
    if (!tb) return;
    SendMessageW(tb, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0);
    CHECK(SendMessageW(tb, TB_GETIMAGELIST, 0, 0) == 0);
    static const DWORD cyan_magenta[2] = { 0x0000FFFFu, 0x00FF00FFu };
    HBITMAP strip = make_strip(32, 16, cyan_magenta, NULL);
    TBADDBITMAP ab = { NULL, (UINT_PTR)strip };
    CHECK(SendMessageW(tb, TB_ADDBITMAP, 2, (LPARAM)&ab) == 0);
    CHECK(SendMessageW(tb, TB_ADDBITMAP, 2, (LPARAM)&ab) == 0);   /* the same bitmap: the same images */
    HIMAGELIST own = (HIMAGELIST)SendMessageW(tb, TB_GETIMAGELIST, 0, 0);
    CHECK(own != NULL && ImageList_GetImageCount(own) == 2);
    TBADDBITMAP std = { HINST_COMMCTRL, IDB_STD_SMALL_COLOR };
    CHECK(SendMessageW(tb, TB_ADDBITMAP, 15, (LPARAM)&std) == -1);
    TBADDBITMAP res = { hinst, 100 };
    CHECK(SendMessageW(tb, TB_ADDBITMAP, 2, (LPARAM)&res) == 2);
    CHECK(ImageList_GetImageCount(own) == 4);
    int s = (int)SendMessageW(tb, TB_ADDSTRINGW, (WPARAM)hinst, 200);
    CHECK(s == 0);
    TBBUTTON b[2];
    set_btn(&b[0], 0, 701, TBSTATE_ENABLED, BTNS_BUTTON, -1);
    set_btn(&b[1], 2, 702, TBSTATE_ENABLED, BTNS_BUTTON, -1);
    CHECK(SendMessageW(tb, TB_ADDBUTTONSW, 2, (LPARAM)b));
    TBBUTTONINFOW bi;
    memset(&bi, 0, sizeof(bi));
    bi.cbSize = sizeof(bi);
    bi.dwMask = TBIF_TEXT;
    WCHAR wbuf[16];
    bi.pszText = wbuf; bi.cchText = 16;
    CHECK(SendMessageW(tb, TB_SETMAXTEXTROWS, 0, 0));           /* text only in tooltips */
    TBBUTTON nb;
    set_btn(&nb, 0, 703, TBSTATE_ENABLED, BTNS_BUTTON, s + 1);
    CHECK(SendMessageW(tb, TB_INSERTBUTTONW, 2, (LPARAM)&nb));
    CHECK(SendMessageW(tb, TB_GETBUTTONTEXTW, 701, (LPARAM)wbuf) == 0);
    CHECK(SendMessageW(tb, TB_GETBUTTONTEXTW, 703, (LPARAM)wbuf) == 4 && wcs_eq(wbuf, L"Open"));
    wbuf[0] = 0;
    bi.dwMask = TBIF_TEXT | TBIF_BYINDEX;
    CHECK(SendMessageW(tb, TB_GETBUTTONINFOW, 2, (LPARAM)&bi) == 2 && wcs_eq(wbuf, L"Open"));
    RECT r0 = item_rect(tb, 0), r1 = item_rect(tb, 1);
    UpdateWindow(parent);
    HDC dc = GetDC(tb);
    CHECK(GetPixel(dc, (r0.left + r0.right) / 2, (r0.top + r0.bottom) / 2) == RGB(0, 255, 255));
    CHECK(GetPixel(dc, (r1.left + r1.right) / 2, (r1.top + r1.bottom) / 2) == RGB(255, 0, 0)); /* the resource's red square */
    ReleaseDC(tb, dc);
    DestroyWindow(tb);
    DeleteObject(strip);

    /* CreateMappedBitmap: the classic colors become the system's, or the map's colors replace theirs */
    HBITMAP mb = CreateMappedBitmap(hinst, 100, 0, NULL, 0);
    CHECK(mb != NULL);
    BITMAP bm;
    CHECK(GetObjectW(mb, sizeof(bm), &bm) && bm.bmWidth == 32 && bm.bmHeight == 16);
    HDC m = CreateCompatibleDC(NULL);
    HGDIOBJ old = SelectObject(m, mb);
    CHECK(GetPixel(m, 0, 0) == GetSysColor(COLOR_BTNTEXT));
    CHECK(GetPixel(m, 1, 0) == GetSysColor(COLOR_BTNSHADOW));
    CHECK(GetPixel(m, 2, 0) == GetSysColor(COLOR_BTNHIGHLIGHT));
    CHECK(GetPixel(m, 3, 1) == GetSysColor(COLOR_BTNFACE));
    CHECK(GetPixel(m, 8, 8) == RGB(255, 0, 0));
    CHECK(GetPixel(m, 24, 8) == RGB(0, 0, 255));
    COLORMAP cm = { RGB(255, 0, 0), RGB(0, 128, 0) };
    HBITMAP mb2 = CreateMappedBitmap(hinst, 100, 0, &cm, 1);
    CHECK(mb2 != NULL);
    SelectObject(m, mb2);
    CHECK(GetPixel(m, 8, 8) == RGB(0, 128, 0));
    CHECK(GetPixel(m, 3, 1) == RGB(0xC0, 0xC0, 0xC0));          /* a map replaces the default one */
    SelectObject(m, old);
    DeleteDC(m);
    DeleteObject(mb);
    DeleteObject(mb2);
    CHECK(CreateMappedBitmap(hinst, 999, 0, NULL, 0) == NULL);

    /* CreateToolbarEx */
    TBBUTTON eb[2];
    set_btn(&eb[0], 0, 501, TBSTATE_ENABLED, BTNS_BUTTON, -1);
    set_btn(&eb[1], 1, 502, TBSTATE_ENABLED, BTNS_BUTTON, -1);
    HWND te = CreateToolbarEx(parent, WS_CHILD | WS_VISIBLE | CCS_NODIVIDER, 401, 2, hinst, 100, eb, 2, 0, 0, 16, 16, sizeof(TBBUTTON));
    CHECK(te != NULL);
    if (te) {
        CHECK(GetParent(te) == parent && GetDlgCtrlID(te) == 401);
        CHECK(SendMessageW(te, TB_BUTTONCOUNT, 0, 0) == 2);
        HIMAGELIST eil = (HIMAGELIST)SendMessageW(te, TB_GETIMAGELIST, 0, 0);
        CHECK(eil && ImageList_GetImageCount(eil) == 2);
        int cx = 0, cy = 0;
        CHECK(ImageList_GetIconSize(eil, &cx, &cy) && cx == 16 && cy == 16);
        ev_clear();
        click(te, 1);
        CHECK(ev_count(WM_COMMAND, 0) == 1 && ev_last(WM_COMMAND, 0)->id == 502 && ev_last(WM_COMMAND, 0)->from == te);
        DestroyWindow(te);
    }
}

/* An ANSI parent: A strings and the A notifications. */
static void test_ansi(HINSTANCE hinst) {
    WNDCLASSA wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = ParentProcA;
    wc.hInstance = hinst;
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = "ToolAnsiParent";
    CHECK(RegisterClassA(&wc));
    HWND parent = CreateWindowExA(0, "ToolAnsiParent", "Ansi", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 50, 50, 400, 200, NULL, NULL, hinst, NULL);
    HWND tb = CreateWindowExA(0, TOOLBARCLASSNAMEA, NULL, WS_CHILD | WS_VISIBLE | TBSTYLE_LIST | TBSTYLE_FLAT, 0, 0, 0, 0, parent, (HMENU)210, hinst, NULL);
    CHECK(parent && tb);
    if (!parent || !tb) return;
    CHECK(SendMessageA(tb, CCM_GETUNICODEFORMAT, 0, 0) == 0);
    SendMessageA(tb, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0);
    TBBUTTON b;
    set_btn(&b, I_IMAGENONE, 601, TBSTATE_ENABLED, BTNS_BUTTON, (INT_PTR)"Ansi");
    CHECK(SendMessageA(tb, TB_ADDBUTTONSA, 1, (LPARAM)&b));
    char buf[16];
    CHECK(SendMessageA(tb, TB_GETBUTTONTEXTA, 601, (LPARAM)buf) == 4 && str_eq(buf, "Ansi"));
    CHECK(SendMessageA(tb, TB_ADDSTRINGA, 0, (LPARAM)"First\0Second\0") == 0);
    ev_clear();
    NMTTDISPINFOA di;
    memset(&di, 0, sizeof(di));
    di.hdr.hwndFrom = tb; di.hdr.idFrom = 601; di.hdr.code = TTN_GETDISPINFOA;
    SendMessageA(tb, WM_NOTIFY, 601, (LPARAM)&di);
    CHECK(ev_count(WM_NOTIFY, TBN_GETINFOTIPA) == 1 && ev_count(WM_NOTIFY, TBN_GETINFOTIPW) == 0);
    CHECK(di.lpszText && str_eq(di.lpszText, "Tip 601"));
    /* the same request in Unicode still asks the ANSI parent in ANSI */
    ev_clear();
    NMTTDISPINFOW dw;
    memset(&dw, 0, sizeof(dw));
    dw.hdr.hwndFrom = tb; dw.hdr.idFrom = 601; dw.hdr.code = TTN_GETDISPINFOW;
    SendMessageA(tb, WM_NOTIFY, 601, (LPARAM)&dw);
    CHECK(ev_count(WM_NOTIFY, TBN_GETINFOTIPA) == 1);
    CHECK(dw.lpszText && wcs_eq(dw.lpszText, L"Tip 601"));
    ev_clear();
    click(tb, 0);
    CHECK(ev_count(WM_COMMAND, 0) == 1 && ev_last(WM_COMMAND, 0)->id == 601);

    /* a rebar band with ANSI text */
    HWND rb = CreateWindowExA(0, REBARCLASSNAMEA, NULL, WS_CHILD | WS_VISIBLE | CCS_NODIVIDER, 0, 0, 0, 0, parent, (HMENU)211, hinst, NULL);
    CHECK(rb != NULL);
    if (rb) {
        REBARBANDINFOA ba;
        memset(&ba, 0, sizeof(ba));
        ba.cbSize = REBARBANDINFOA_V3_SIZE;
        ba.fMask = RBBIM_TEXT | RBBIM_ID | RBBIM_SIZE;
        ba.lpText = (char *)"Band";
        ba.wID = 21; ba.cx = 120;
        CHECK(SendMessageA(rb, RB_INSERTBANDA, (WPARAM)-1, (LPARAM)&ba));
        memset(buf, 0, sizeof(buf));
        ba.fMask = RBBIM_TEXT | RBBIM_ID;
        ba.lpText = buf; ba.cch = 16; ba.wID = 0;
        CHECK(SendMessageA(rb, RB_GETBANDINFOA, 0, (LPARAM)&ba) && str_eq(buf, "Band") && ba.wID == 21);
        ba.cbSize = 40;
        CHECK(!SendMessageA(rb, RB_INSERTBANDA, (WPARAM)-1, (LPARAM)&ba));   /* too small a structure */
        CHECK(SendMessageA(rb, RB_GETBANDCOUNT, 0, 0) == 1);
    }
    DestroyWindow(parent);
}

/* ---- the rebar ---- */
static void test_rebar(HWND parent, HINSTANCE hinst) {
    HWND rb = CreateWindowExW(0, REBARCLASSNAMEW, NULL, WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | RBS_BANDBORDERS | RBS_VARHEIGHT | CCS_NODIVIDER,
                              0, 0, 0, 0, parent, (HMENU)300, hinst, NULL);
    CHECK(rb != NULL);
    if (!rb) return;
    CHECK(SendMessageW(rb, RB_GETBANDCOUNT, 0, 0) == 0);
    HWND c[4];
    for (int i = 0; i < 4; i++) c[i] = CreateWindowExW(0, L"ToolChild", L"", WS_CHILD | WS_VISIBLE, 0, 0, 10, 10, parent, (HMENU)(INT_PTR)(310 + i), hinst, NULL);
    CHECK(c[0] && c[1] && c[2] && c[3]);
    RECT pc;
    GetClientRect(parent, &pc);

    ev_clear();
    REBARBANDINFOW bi;
    memset(&bi, 0, sizeof(bi));
    bi.cbSize = sizeof(bi);
    CHECK(sizeof(bi) == 128);
    bi.fMask = RBBIM_STYLE | RBBIM_TEXT | RBBIM_CHILD | RBBIM_CHILDSIZE | RBBIM_SIZE | RBBIM_ID;
    bi.fStyle = 0;
    bi.lpText = (WCHAR *)L"Tools";
    bi.hwndChild = c[0];
    bi.cxMinChild = 50; bi.cyMinChild = 20; bi.cx = 200; bi.wID = 11;
    CHECK(SendMessageW(rb, RB_INSERTBANDW, (WPARAM)-1, (LPARAM)&bi));
    CHECK(ev_count(WM_NOTIFY, RBN_HEIGHTCHANGE) == 1);
    CHECK(GetParent(c[0]) == rb);
    CHECK(SendMessageW(rb, RB_GETBARHEIGHT, 0, 0) == 20);
    RECT wr, cr;
    GetWindowRect(rb, &wr);
    MapWindowPoints(NULL, parent, (POINT *)&wr, 2);
    GetClientRect(rb, &cr);
    CHECK(wr.left == 0 && wr.top == 0 && wr.right == pc.right);   /* across the parent's top */
    CHECK(cr.bottom == 20);

    /* a V6-size structure, then a band on a new row, then one inserted first */
    memset(&bi, 0, sizeof(bi));
    bi.cbSize = REBARBANDINFOW_V6_SIZE;
    bi.fMask = RBBIM_CHILD | RBBIM_CHILDSIZE | RBBIM_SIZE | RBBIM_ID;
    bi.hwndChild = c[1]; bi.cxMinChild = 40; bi.cyMinChild = 30; bi.cyChild = 30; bi.cx = 150; bi.wID = 12;
    CHECK(SendMessageW(rb, RB_INSERTBANDW, (WPARAM)-1, (LPARAM)&bi));
    CHECK(ev_count(WM_NOTIFY, RBN_HEIGHTCHANGE) == 2);
    bi.cbSize = sizeof(bi);
    bi.fMask = RBBIM_STYLE | RBBIM_CHILD | RBBIM_CHILDSIZE | RBBIM_ID;
    bi.fStyle = RBBS_BREAK;
    bi.hwndChild = c[2]; bi.cxMinChild = 30; bi.cyMinChild = 24; bi.wID = 13;
    CHECK(SendMessageW(rb, RB_INSERTBANDW, (WPARAM)-1, (LPARAM)&bi));
    bi.fMask = RBBIM_CHILD | RBBIM_CHILDSIZE | RBBIM_SIZE | RBBIM_ID;
    bi.hwndChild = c[3]; bi.cxMinChild = 30; bi.cyMinChild = 20; bi.cx = 100; bi.wID = 10;
    ev_clear();
    CHECK(SendMessageW(rb, RB_INSERTBANDW, 0, (LPARAM)&bi));
    CHECK(SendMessageW(rb, RB_GETBANDCOUNT, 0, 0) == 4);
    CHECK(SendMessageW(rb, RB_IDTOINDEX, 10, 0) == 0);
    CHECK(SendMessageW(rb, RB_IDTOINDEX, 11, 0) == 1);
    CHECK(SendMessageW(rb, RB_IDTOINDEX, 12, 0) == 2);
    CHECK(SendMessageW(rb, RB_IDTOINDEX, 13, 0) == 3);
    CHECK(SendMessageW(rb, RB_IDTOINDEX, 99, 0) == -1);
    CHECK(SendMessageW(rb, RB_GETROWCOUNT, 0, 0) == 2);
    RECT b[4];
    for (int i = 0; i < 4; i++) CHECK(SendMessageW(rb, RB_GETRECT, i, (LPARAM)&b[i]));
    GetClientRect(rb, &cr);
    CHECK(b[0].left == 0 && b[1].left == b[0].right + 2 && b[2].left == b[1].right + 2);   /* left to right, band borders between */
    CHECK(b[2].right == cr.right);                                                         /* the last band takes the rest */
    CHECK(b[0].right - b[0].left == 100 && b[1].right - b[1].left == 200);
    CHECK(b[3].left == 0 && b[3].top == b[0].bottom + 2 && b[3].right == cr.right);
    CHECK(SendMessageW(rb, RB_GETROWHEIGHT, 0, 0) == 30 && SendMessageW(rb, RB_GETROWHEIGHT, 3, 0) == 24);
    CHECK(SendMessageW(rb, RB_GETBARHEIGHT, 0, 0) == 56 && cr.bottom == 56);
    CHECK(ev_count(WM_NOTIFY, RBN_HEIGHTCHANGE) == 0);   /* the new band fit in the first row */

    /* the children sit in their bands, after the header, as RBN_CHILDSIZE said */
    RECT k0 = child_rect(c[0], rb), k1 = child_rect(c[1], rb), k2 = child_rect(c[2], rb), k3 = child_rect(c[3], rb);
    CHECK(k0.left > b[1].left + 10 && k0.right <= b[1].right && k0.bottom - k0.top == 20);
    CHECK(k0.top >= b[1].top && k0.bottom <= b[1].bottom && k0.top - b[1].top == b[1].bottom - k0.bottom);
    CHECK(k1.left > b[2].left && k1.top == b[2].top && k1.bottom - k1.top == 30);
    CHECK(k2.left > b[3].left && k2.top == b[3].top && k2.bottom - k2.top == 24);
    CHECK(k3.left > b[0].left && k3.right <= b[0].right);
    int found = 0;
    for (int i = g_nev - 1; i >= 0 && !found; i--) {
        if (g_ev[i].msg == WM_NOTIFY && g_ev[i].code == RBN_CHILDSIZE && g_ev[i].id == 11) {
            found = 1;
            CHECK(g_ev[i].a == 1 && g_ev[i].rc.left == k0.left && g_ev[i].rc.top == k0.top && g_ev[i].rc.right == k0.right && g_ev[i].rc.bottom == k0.bottom);
        }
    }
    CHECK(found);
    RBHITTESTINFO ht;
    memset(&ht, 0, sizeof(ht));
    ht.pt.x = b[1].left + 3; ht.pt.y = (b[1].top + b[1].bottom) / 2;
    CHECK(SendMessageW(rb, RB_HITTEST, 0, (LPARAM)&ht) == 1 && ht.iBand == 1 && ht.flags == RBHT_GRABBER);
    ht.pt.x = b[1].left + 12;
    CHECK(SendMessageW(rb, RB_HITTEST, 0, (LPARAM)&ht) == 1 && ht.flags == RBHT_CAPTION);
    ht.pt.x = (k0.left + k0.right) / 2;
    CHECK(SendMessageW(rb, RB_HITTEST, 0, (LPARAM)&ht) == 1 && ht.flags == RBHT_CLIENT);
    ht.pt.y = 500;
    CHECK(SendMessageW(rb, RB_HITTEST, 0, (LPARAM)&ht) == -1 && ht.flags == RBHT_NOWHERE && ht.iBand == -1);

    /* band info both ways */
    WCHAR buf[16];
    memset(&bi, 0, sizeof(bi));
    bi.cbSize = sizeof(bi);
    bi.fMask = RBBIM_TEXT | RBBIM_ID | RBBIM_CHILDSIZE | RBBIM_CHILD;
    bi.lpText = buf; bi.cch = 16;
    CHECK(SendMessageW(rb, RB_GETBANDINFOW, 1, (LPARAM)&bi));
    CHECK(wcs_eq(buf, L"Tools") && bi.wID == 11 && bi.cyMinChild == 20 && bi.cxMinChild == 50 && bi.hwndChild == c[0]);
    CHECK(!SendMessageW(rb, RB_GETBANDINFOW, 9, (LPARAM)&bi));
    ev_clear();
    bi.fMask = RBBIM_CHILDSIZE;
    bi.cxMinChild = 40; bi.cyMinChild = 40; bi.cyChild = 40;
    CHECK(SendMessageW(rb, RB_SETBANDINFOW, 2, (LPARAM)&bi));
    CHECK(ev_count(WM_NOTIFY, RBN_HEIGHTCHANGE) == 1);
    CHECK(SendMessageW(rb, RB_GETBARHEIGHT, 0, 0) == 40 + 2 + 24);

    /* hiding, showing and deleting bands */
    CHECK(SendMessageW(rb, RB_SHOWBAND, 3, FALSE));
    CHECK(SendMessageW(rb, RB_GETROWCOUNT, 0, 0) == 1 && !IsWindowVisible(c[2]));
    CHECK(SendMessageW(rb, RB_GETBARHEIGHT, 0, 0) == 40);
    CHECK(SendMessageW(rb, RB_SHOWBAND, 3, TRUE));
    CHECK(SendMessageW(rb, RB_GETROWCOUNT, 0, 0) == 2 && IsWindowVisible(c[2]));
    /* the same through the band's style */
    REBARBANDINFOW st;
    memset(&st, 0, sizeof(st));
    st.cbSize = sizeof(st); st.fMask = RBBIM_STYLE;
    CHECK(SendMessageW(rb, RB_GETBANDINFOW, 3, (LPARAM)&st));
    st.fStyle |= RBBS_HIDDEN;
    CHECK(SendMessageW(rb, RB_SETBANDINFOW, 3, (LPARAM)&st) && !IsWindowVisible(c[2]));
    st.fStyle &= ~RBBS_HIDDEN;
    CHECK(SendMessageW(rb, RB_SETBANDINFOW, 3, (LPARAM)&st) && IsWindowVisible(c[2]));
    CHECK(SendMessageW(rb, RB_DELETEBAND, 0, 0));
    CHECK(!SendMessageW(rb, RB_DELETEBAND, 7, 0));
    CHECK(SendMessageW(rb, RB_GETBANDCOUNT, 0, 0) == 3 && SendMessageW(rb, RB_IDTOINDEX, 11, 0) == 0);
    CHECK(!IsWindowVisible(c[3]));
    RECT n0, n1;
    SendMessageW(rb, RB_GETRECT, 0, (LPARAM)&n0);
    SendMessageW(rb, RB_GETRECT, 1, (LPARAM)&n1);
    CHECK(n0.left == 0 && n1.left == n0.right + 2);
    CHECK(SendMessageW(rb, RB_MINIMIZEBAND, 0, 0) == 0);
    SendMessageW(rb, RB_GETRECT, 0, (LPARAM)&n0);
    CHECK(n0.right < 200);
    CHECK(SendMessageW(rb, RB_MAXIMIZEBAND, 0, FALSE) == 0);
    SendMessageW(rb, RB_GETRECT, 0, (LPARAM)&n0);
    SendMessageW(rb, RB_GETRECT, 1, (LPARAM)&n1);
    CHECK(n0.right > 200 && n1.right == cr.right);

    /* drawn: the band border between the bands and the gripper's raised edge */
    UpdateWindow(parent);
    HDC dc = GetDC(rb);
    int mid = (n0.top + n0.bottom) / 2;
    CHECK(GetPixel(dc, n0.right, mid) == GetSysColor(COLOR_BTNSHADOW));
    CHECK(GetPixel(dc, n0.right + 1, mid) == GetSysColor(COLOR_BTNHIGHLIGHT));
    CHECK(GetPixel(dc, n0.left + 2, mid) == GetSysColor(COLOR_BTNHIGHLIGHT));
    CHECK(GetPixel(dc, n0.left + 4, mid) == GetSysColor(COLOR_BTNSHADOW));
    CHECK(GetPixel(dc, n0.left + 7, n0.top + 1) == GetSysColor(COLOR_BTNFACE));
    ReleaseDC(rb, dc);
    DestroyWindow(rb);
}

/* The tooltip a TBSTYLE_TOOLTIPS toolbar makes for itself shows when the mouse rests on a button. */
static void test_toolbar_tips(HWND parent, HINSTANCE hinst) {
    HWND tb = CreateWindowExW(0, TOOLBARCLASSNAMEW, NULL, WS_CHILD | WS_VISIBLE | TBSTYLE_TOOLTIPS | CCS_NODIVIDER, 0, 0, 0, 0,
                              parent, (HMENU)210, hinst, NULL);
    CHECK(tb != NULL);
    if (!tb) return;
    SendMessageW(tb, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0);
    TBBUTTON b;
    set_btn(&b, 0, 102, TBSTATE_ENABLED, BTNS_BUTTON, -1);
    CHECK(SendMessageW(tb, TB_ADDBUTTONSW, 1, (LPARAM)&b));
    HWND tip = (HWND)SendMessageW(tb, TB_GETTOOLTIPS, 0, 0);
    RECT r;
    CHECK(tip != NULL && SendMessageW(tb, TB_GETITEMRECT, 0, (LPARAM)&r));
    if (tip) {
        SendMessageW(tb, WM_MOUSEMOVE, 0, MAKELPARAM((r.left + r.right) / 2, (r.top + r.bottom) / 2));
        DWORD start = GetTickCount();
        MSG m;
        while (!IsWindowVisible(tip) && GetTickCount() - start < 3000) {
            while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
            Sleep(5);
        }
        CHECK(IsWindowVisible(tip));
        /* a new command id moves the button's tool to that id */
        CHECK(SendMessageW(tb, TB_SETCMDID, 0, 120));
        TTTOOLINFOW ti;
        memset(&ti, 0, sizeof(ti));
        ti.cbSize = sizeof(ti); ti.hwnd = tb; ti.uId = 120;
        CHECK(SendMessageW(tip, TTM_GETTOOLINFOW, 0, (LPARAM)&ti));
        ti.uId = 102;
        CHECK(!SendMessageW(tip, TTM_GETTOOLINFOW, 0, (LPARAM)&ti));
        CHECK(SendMessageW(tip, TTM_GETTOOLCOUNT, 0, 0) == 1);
    }
    DestroyWindow(tb);

    /* TB_ADDBITMAP adds the same bitmap again after TB_SETIMAGELIST replaced list 0 */
    tb = CreateWindowExW(0, TOOLBARCLASSNAMEW, NULL, WS_CHILD | CCS_NODIVIDER, 0, 0, 0, 0, parent, (HMENU)211, hinst, NULL);
    SendMessageW(tb, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0);
    static const DWORD red[1] = { 0x00FF0000u };
    HBITMAP strip = make_strip(16, 16, red, NULL);
    TBADDBITMAP ab = { NULL, (UINT_PTR)strip };
    CHECK(SendMessageW(tb, TB_ADDBITMAP, 1, (LPARAM)&ab) == 0);
    HIMAGELIST fresh = ImageList_Create(16, 16, ILC_COLOR32 | ILC_MASK, 1, 1);
    SendMessageW(tb, TB_SETIMAGELIST, 0, (LPARAM)fresh);
    CHECK(SendMessageW(tb, TB_ADDBITMAP, 1, (LPARAM)&ab) == 0 && ImageList_GetImageCount(fresh) == 1);
    DestroyWindow(tb);
    ImageList_Destroy(fresh);
    DeleteObject(strip);
}

/* A narrow row shrinks the resizable band before a fixed-size one. */
static void test_rebar_fixed(HWND parent, HINSTANCE hinst) {
    HWND rb = CreateWindowExW(0, REBARCLASSNAMEW, NULL, WS_CHILD | WS_VISIBLE | CCS_NORESIZE | CCS_NODIVIDER, 0, 200, 400, 30,
                              parent, (HMENU)310, hinst, NULL);
    CHECK(rb != NULL);
    if (!rb) return;
    REBARBANDINFOW bi;
    memset(&bi, 0, sizeof(bi));
    bi.cbSize = sizeof(bi);
    bi.fMask = RBBIM_SIZE | RBBIM_CHILDSIZE | RBBIM_STYLE;
    bi.cxMinChild = 30; bi.cyMinChild = 20;
    bi.fStyle = RBBS_NOGRIPPER; bi.cx = 100;
    CHECK(SendMessageW(rb, RB_INSERTBANDW, -1, (LPARAM)&bi));
    bi.fStyle = RBBS_NOGRIPPER | RBBS_FIXEDSIZE; bi.cx = 150;
    CHECK(SendMessageW(rb, RB_INSERTBANDW, -1, (LPARAM)&bi));
    RECT wide, narrow;
    SendMessageW(rb, RB_GETRECT, 1, (LPARAM)&wide);
    SetWindowPos(rb, NULL, 0, 0, 200, 30, SWP_NOMOVE | SWP_NOZORDER);
    SendMessageW(rb, RB_GETRECT, 1, (LPARAM)&narrow);
    CHECK(SendMessageW(rb, RB_GETROWCOUNT, 0, 0) == 1 && narrow.right - narrow.left == wide.right - wide.left);
    DestroyWindow(rb);
}

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    HINSTANCE hinst = GetModuleHandleW(NULL);
    INITCOMMONCONTROLSEX icc;
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_BAR_CLASSES | ICC_COOL_CLASSES;
    CHECK(InitCommonControlsEx(&icc));

    WNDCLASSW wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = ParentProcW;
    wc.hInstance = hinst;
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"ToolParent";
    CHECK(RegisterClassW(&wc));
    wc.lpfnWndProc = ChildProc;
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = L"ToolChild";
    CHECK(RegisterClassW(&wc));
    HWND parent = CreateWindowExW(0, L"ToolParent", L"comctl32 bars", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 100, 100, 640, 400, NULL, NULL, hinst, NULL);
    CHECK(parent != NULL);
    if (parent) {
        test_toolbar(parent, hinst);
        test_toolbar_tips(parent, hinst);
        test_text_toolbar(parent, hinst);
        test_bitmaps(parent, hinst);
        test_rebar(parent, hinst);
        test_rebar_fixed(parent, hinst);
        DestroyWindow(parent);
    }
    test_ansi(hinst);

    put(g_fails ? "gui_comctl_tool=fail\n" : "gui_comctl_tool=ok\n");
    ExitProcess(g_fails ? 1 : 0);
}
