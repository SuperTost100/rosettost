/* comctl32 end-to-end fixture: status bar, progress bar, trackbar, up-down control and the
   drag-list helpers (MakeDragList, LBItemFromPt, DrawInsert). Drives the controls with
   messages, records what the parent window receives and reads drawn pixels back. Prints one
   "fail:" line per broken check, then "gui_comctl_bars=ok" or "gui_comctl_bars=fail". */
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

/* ---- what the parent receives ---- */
typedef struct { UINT msg; UINT code; WPARAM wp; LPARAM lp; int a, b; } Ev;
static Ev g_ev[64];
static int g_nev;
static UINT g_draglist_msg;
static int g_veto_delta, g_accept_drag = 1;
static void ev_clear(void) { g_nev = 0; }
static void ev_add(UINT msg, UINT code, WPARAM wp, LPARAM lp, int a, int b) {
    if (g_nev < 64) { Ev *e = &g_ev[g_nev++]; e->msg = msg; e->code = code; e->wp = wp; e->lp = lp; e->a = a; e->b = b; }
}

static LRESULT CALLBACK ParentProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_NOTIFY: {
        NMHDR *h = (NMHDR *)lp;
        if (h->code == UDN_DELTAPOS) {
            NMUPDOWN *u = (NMUPDOWN *)lp;
            ev_add(msg, h->code, wp, (LPARAM)h->hwndFrom, u->iPos, u->iDelta);
            return g_veto_delta;
        }
        if (h->code == NM_CLICK) { ev_add(msg, h->code, wp, (LPARAM)h->hwndFrom, (int)((NMMOUSE *)lp)->dwItemSpec, 0); return 0; }
        ev_add(msg, h->code, wp, (LPARAM)h->hwndFrom, 0, 0);
        return 0;
    }
    case WM_HSCROLL: case WM_VSCROLL:
        ev_add(msg, LOWORD(wp), wp, lp, HIWORD(wp), 0);
        return 0;
    case WM_DRAWITEM: {
        DRAWITEMSTRUCT *d = (DRAWITEMSTRUCT *)lp;
        ev_add(msg, d->itemID, wp, (LPARAM)d->itemData, (int)(d->rcItem.right - d->rcItem.left), 0);
        return TRUE;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd, &ps);
        EndPaint(hwnd, &ps);
        return 0;
    }
    default:
        if (g_draglist_msg && msg == g_draglist_msg) {
            DRAGLISTINFO *d = (DRAGLISTINFO *)lp;
            ev_add(msg, d->uNotification, wp, (LPARAM)d->hWnd, 0, 0);
            if (d->uNotification == DL_BEGINDRAG) return g_accept_drag;
            if (d->uNotification == DL_DRAGGING) return DL_MOVECURSOR;
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}
static int ev_find(UINT msg, UINT code) { for (int i = 0; i < g_nev; i++) if (g_ev[i].msg == msg && g_ev[i].code == code) return i; return -1; }

/* A buddy window: DefWindowProc keeps its text. */
static LRESULT CALLBACK PlainProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) { return DefWindowProcW(hwnd, msg, wp, lp); }

/* A stand-in list box: 16-pixel items, `g_lb_count` of them, from `g_lb_top`. */
static int g_lb_top, g_lb_count = 10, g_lb_presses;
static LRESULT CALLBACK FakeListProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case LB_GETTOPINDEX: return g_lb_top;
    case LB_SETTOPINDEX: g_lb_top = (int)wp; return 0;
    case LB_GETITEMRECT: {
        if ((int)wp < 0 || (int)wp >= g_lb_count) return LB_ERR;
        RECT *r = (RECT *)lp, c;
        GetClientRect(hwnd, &c);
        r->left = 0; r->right = c.right; r->top = ((int)wp - g_lb_top) * 16; r->bottom = r->top + 16;
        return 0;
    }
    case WM_LBUTTONDOWN: g_lb_presses++; return 0;
    default: return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

static HWND g_parent;
static HINSTANCE g_hinst;

static void test_status(void) {
    HWND sb = CreateStatusWindowW(WS_CHILD | WS_VISIBLE | SBARS_SIZEGRIP, L"Ready", g_parent, 200);
    CHECK(sb != NULL);
    if (!sb) return;
    RECT pc, sr, sc;
    GetClientRect(g_parent, &pc);
    GetWindowRect(sb, &sr);
    GetClientRect(sb, &sc);
    POINT br = { pc.right, pc.bottom };
    ClientToScreen(g_parent, &br);
    CHECK(sr.bottom == br.y && sc.right == pc.right && sr.bottom - sr.top > 10);
    WCHAR buf[32];
    CHECK(LOWORD(SendMessageW(sb, SB_GETTEXTW, 0, (LPARAM)buf)) == 5 && wcs_eq(buf, L"Ready"));
    int rights[3] = { 100, 200, -1 }, got[3] = { 0, 0, 0 };
    CHECK(SendMessageW(sb, SB_SETPARTS, 3, (LPARAM)rights));
    CHECK(SendMessageW(sb, SB_GETPARTS, 3, (LPARAM)got) == 3 && got[0] == 100 && got[1] == 200 && got[2] == -1);
    RECT r1;
    CHECK(SendMessageW(sb, SB_GETRECT, 1, (LPARAM)&r1) && r1.left == 102 && r1.right == 200);
    CHECK(SendMessageA(sb, SB_SETTEXTA, 2 | SBT_POPOUT, (LPARAM)"Ansi"));
    CHECK(SendMessageA(sb, SB_GETTEXTLENGTHA, 2, 0) == MAKELONG(4, SBT_POPOUT));
    CHECK(LOWORD(SendMessageW(sb, SB_GETTEXTW, 2, (LPARAM)buf)) == 4 && wcs_eq(buf, L"Ansi"));
    CHECK(!SendMessageW(sb, SB_SETTEXTW, 7, (LPARAM)L"none"));    /* no such part */
    SendMessageW(sb, SB_SIMPLE, TRUE, 0);
    CHECK(SendMessageW(sb, SB_ISSIMPLE, 0, 0));
    RECT rs;
    CHECK(SendMessageW(sb, SB_GETRECT, 0, (LPARAM)&rs) && rs.left == 0 && rs.right == sc.right);
    SendMessageW(sb, SB_SIMPLE, FALSE, 0);
    /* clicks report the part */
    ev_clear();
    SendMessageW(sb, WM_LBUTTONUP, 0, MAKELPARAM(150, 8));
    CHECK(g_nev == 1 && g_ev[0].code == NM_CLICK && g_ev[0].a == 1 && g_ev[0].wp == 200);
    /* owner-drawn part: WM_DRAWITEM with the data, and SB_GETTEXT returns the data */
    CHECK(SendMessageW(sb, SB_SETTEXTW, 1 | SBT_OWNERDRAW, 0x1234));
    CHECK(SendMessageW(sb, SB_GETTEXTW, 1, 0) == 0x1234);
    ev_clear();
    UpdateWindow(g_parent);
    int di = ev_find(WM_DRAWITEM, 1);
    CHECK(di >= 0 && g_ev[di].lp == 0x1234 && g_ev[di].wp == 200);
    HDC dc = GetDC(sb);
    CHECK(GetPixel(dc, 95, (sc.bottom + 2) / 2) == GetSysColor(COLOR_BTNFACE));
    ReleaseDC(sb, dc);
    /* following the parent's new size */
    MoveWindow(g_parent, 100, 100, 600, 400, TRUE);
    SendMessageW(sb, WM_SIZE, 0, 0);
    GetClientRect(g_parent, &pc);
    GetClientRect(sb, &sc);
    CHECK(sc.right == pc.right);
    DestroyWindow(sb);
}

static void test_progress(void) {
    HWND pb = CreateWindowExW(0, PROGRESS_CLASSW, L"", WS_CHILD | WS_VISIBLE | PBS_SMOOTH, 10, 10, 204, 20, g_parent, (HMENU)210, g_hinst, NULL);
    CHECK(pb != NULL);
    if (!pb) return;
    PBRANGE r;
    CHECK(SendMessageW(pb, PBM_GETRANGE, TRUE, (LPARAM)&r) == 0 && r.iLow == 0 && r.iHigh == 100);
    CHECK(SendMessageW(pb, PBM_SETRANGE32, 0, 200) == MAKELONG(0, 100));
    CHECK(SendMessageW(pb, PBM_SETPOS, 50, 0) == 0);
    CHECK(SendMessageW(pb, PBM_GETPOS, 0, 0) == 50);
    SendMessageW(pb, PBM_SETPOS, 500, 0);
    CHECK(SendMessageW(pb, PBM_GETPOS, 0, 0) == 200);   /* clamped */
    CHECK(SendMessageW(pb, PBM_SETSTEP, 30, 0) == 10);
    SendMessageW(pb, PBM_SETPOS, 190, 0);
    CHECK(SendMessageW(pb, PBM_STEPIT, 0, 0) == 190);
    CHECK(SendMessageW(pb, PBM_GETPOS, 0, 0) == 20);    /* past the end starts over */
    SendMessageW(pb, PBM_DELTAPOS, (WPARAM)-100, 0);
    CHECK(SendMessageW(pb, PBM_GETPOS, 0, 0) == 0);
    /* half full: the left half is the highlight, the right half the face */
    SendMessageW(pb, PBM_SETPOS, 100, 0);
    UpdateWindow(g_parent);
    HDC dc = GetDC(pb);
    CHECK(GetPixel(dc, 20, 10) == GetSysColor(COLOR_HIGHLIGHT));
    CHECK(GetPixel(dc, 98, 10) == GetSysColor(COLOR_HIGHLIGHT));
    CHECK(GetPixel(dc, 110, 10) == GetSysColor(COLOR_BTNFACE));
    CHECK(GetPixel(dc, 190, 10) == GetSysColor(COLOR_BTNFACE));
    ReleaseDC(pb, dc);
    SendMessageW(pb, PBM_SETBARCOLOR, 0, RGB(255, 0, 0));
    CHECK(SendMessageW(pb, PBM_GETBARCOLOR, 0, 0) == RGB(255, 0, 0));
    UpdateWindow(g_parent);
    dc = GetDC(pb);
    CHECK(GetPixel(dc, 20, 10) == RGB(255, 0, 0));
    ReleaseDC(pb, dc);
    DestroyWindow(pb);
    /* the classic block style starts with a block at the left edge */
    pb = CreateWindowExW(0, PROGRESS_CLASSW, L"", WS_CHILD | WS_VISIBLE, 10, 40, 204, 20, g_parent, (HMENU)211, g_hinst, NULL);
    SendMessageW(pb, PBM_SETPOS, 100, 0);
    UpdateWindow(g_parent);
    dc = GetDC(pb);
    CHECK(GetPixel(dc, 3, 10) == GetSysColor(COLOR_HIGHLIGHT));
    ReleaseDC(pb, dc);
    DestroyWindow(pb);
}

static void test_trackbar(void) {
    HWND tb = CreateWindowExW(0, TRACKBAR_CLASSW, L"", WS_CHILD | WS_VISIBLE | TBS_AUTOTICKS, 10, 70, 220, 40, g_parent, (HMENU)220, g_hinst, NULL);
    CHECK(tb != NULL);
    if (!tb) return;
    CHECK(SendMessageW(tb, TBM_GETRANGEMIN, 0, 0) == 0 && SendMessageW(tb, TBM_GETRANGEMAX, 0, 0) == 100);
    SendMessageW(tb, TBM_SETRANGE, TRUE, MAKELONG(0, 50));
    SendMessageW(tb, TBM_SETPOS, TRUE, 10);
    CHECK(SendMessageW(tb, TBM_GETPOS, 0, 0) == 10);
    CHECK(SendMessageW(tb, TBM_GETPAGESIZE, 0, 0) == 10);
    SendMessageW(tb, TBM_SETPOS, TRUE, 80);
    CHECK(SendMessageW(tb, TBM_GETPOS, 0, 0) == 50);     /* clamped */
    SendMessageW(tb, TBM_SETPOS, TRUE, 10);
    ev_clear();
    SendMessageW(tb, WM_KEYDOWN, VK_RIGHT, 0);
    SendMessageW(tb, WM_KEYUP, VK_RIGHT, 0);
    CHECK(SendMessageW(tb, TBM_GETPOS, 0, 0) == 11);
    CHECK(g_nev == 2 && g_ev[0].msg == WM_HSCROLL && g_ev[0].code == TB_LINEDOWN && g_ev[0].lp == (LPARAM)tb && g_ev[1].code == TB_ENDTRACK);
    ev_clear();
    SendMessageW(tb, WM_KEYDOWN, VK_NEXT, 0);
    CHECK(SendMessageW(tb, TBM_GETPOS, 0, 0) == 21 && g_nev == 1 && g_ev[0].code == TB_PAGEDOWN);
    SendMessageW(tb, WM_KEYDOWN, VK_END, 0);
    CHECK(SendMessageW(tb, TBM_GETPOS, 0, 0) == 50 && g_nev > 0 && g_ev[g_nev - 1].code == TB_BOTTOM);
    /* the thumb follows the position */
    RECT t0, t50, ch;
    SendMessageW(tb, TBM_GETTHUMBRECT, 0, (LPARAM)&t50);
    SendMessageW(tb, TBM_SETPOS, TRUE, 0);
    SendMessageW(tb, TBM_GETTHUMBRECT, 0, (LPARAM)&t0);
    SendMessageW(tb, TBM_GETCHANNELRECT, 0, (LPARAM)&ch);
    CHECK(t50.left > t0.left + 100 && t0.right - t0.left == t50.right - t50.left);
    CHECK(ch.left < t0.right && ch.right > t50.left);
    /* a click beside the thumb pages toward it */
    ev_clear();
    int cy = (ch.top + ch.bottom) / 2;
    SendMessageW(tb, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(ch.right - 10, cy));
    SendMessageW(tb, WM_LBUTTONUP, 0, MAKELPARAM(ch.right - 10, cy));
    CHECK(SendMessageW(tb, TBM_GETPOS, 0, 0) == 10 && g_nev >= 1 && g_ev[0].code == TB_PAGEDOWN);
    /* dragging the thumb to the far end */
    RECT th;
    SendMessageW(tb, TBM_GETTHUMBRECT, 0, (LPARAM)&th);
    int tx = (th.left + th.right) / 2, ty = (th.top + th.bottom) / 2;
    ev_clear();
    SendMessageW(tb, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(tx, ty));
    SendMessageW(tb, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(ch.right + 30, ty));
    SendMessageW(tb, WM_LBUTTONUP, 0, MAKELPARAM(ch.right + 30, ty));
    CHECK(SendMessageW(tb, TBM_GETPOS, 0, 0) == 50);
    int ti = ev_find(WM_HSCROLL, TB_THUMBTRACK), tp = ev_find(WM_HSCROLL, TB_THUMBPOSITION), te = ev_find(WM_HSCROLL, TB_ENDTRACK);
    CHECK(ti >= 0 && tp > ti && te > tp && g_ev[tp].a == 50);
    /* drawing: the thumb's face and the channel's inside */
    SendMessageW(tb, TBM_SETPOS, TRUE, 0);
    UpdateWindow(g_parent);
    SendMessageW(tb, TBM_GETTHUMBRECT, 0, (LPARAM)&th);
    HDC dc = GetDC(tb);
    CHECK(GetPixel(dc, (th.left + th.right) / 2, (th.top + th.bottom) / 2) == GetSysColor(COLOR_BTNFACE));
    CHECK(GetPixel(dc, (ch.left + ch.right) / 2 + 40, (ch.top + ch.bottom) / 2) == GetSysColor(COLOR_WINDOW));
    ReleaseDC(tb, dc);
    DestroyWindow(tb);
}

static void test_updown(void) {
    WCHAR buf[32];
    HWND buddy = CreateWindowExW(0, L"PlainBuddy", L"", WS_CHILD | WS_VISIBLE, 250, 10, 80, 20, g_parent, (HMENU)301, g_hinst, NULL);
    CHECK(buddy != NULL);
    HWND ud = CreateUpDownControl(WS_CHILD | WS_VISIBLE | UDS_SETBUDDYINT | UDS_ALIGNRIGHT | UDS_ARROWKEYS, 0, 0, 16, 0,
                                  g_parent, 300, g_hinst, buddy, 10, 0, 5);
    CHECK(ud != NULL);
    if (!buddy || !ud) return;
    GetWindowTextW(buddy, buf, 32);
    CHECK(wcs_eq(buf, L"5"));
    int lo = -1, hi = -1;
    SendMessageW(ud, UDM_GETRANGE32, (WPARAM)&lo, (LPARAM)&hi);
    CHECK(lo == 0 && hi == 10);
    CHECK(SendMessageW(ud, UDM_GETPOS32, 0, 0) == 5);
    CHECK((HWND)SendMessageW(ud, UDM_GETBUDDY, 0, 0) == buddy);
    /* UDS_ALIGNRIGHT: inside the buddy's old right edge */
    RECT ur, brc;
    GetWindowRect(ud, &ur);
    GetWindowRect(buddy, &brc);
    CHECK(ur.right - ur.left == 16 && brc.right == ur.left && brc.right - brc.left == 64 && ur.bottom - ur.top == 20);
    /* the up arrow: UDN_DELTAPOS, then the position, then the end of the press */
    ev_clear();
    SendMessageW(ud, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(8, 3));
    SendMessageW(ud, WM_LBUTTONUP, 0, MAKELPARAM(8, 3));
    CHECK(g_nev == 3 && g_ev[0].code == UDN_DELTAPOS && g_ev[0].a == 5 && g_ev[0].b == 1 && g_ev[0].wp == 300);
    CHECK(g_ev[1].msg == WM_VSCROLL && g_ev[1].code == SB_THUMBPOSITION && g_ev[1].a == 6 && g_ev[1].lp == (LPARAM)ud);
    CHECK(g_ev[2].msg == WM_VSCROLL && g_ev[2].code == SB_ENDSCROLL);
    GetWindowTextW(buddy, buf, 32);
    CHECK(wcs_eq(buf, L"6") && SendMessageW(ud, UDM_GETPOS32, 0, 0) == 6);
    /* the parent may refuse a step */
    g_veto_delta = 1;
    SendMessageW(ud, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(8, 15));
    SendMessageW(ud, WM_LBUTTONUP, 0, MAKELPARAM(8, 15));
    g_veto_delta = 0;
    CHECK(SendMessageW(ud, UDM_GETPOS32, 0, 0) == 6);
    /* arrow keys in the buddy step the control */
    SendMessageW(buddy, WM_KEYDOWN, VK_DOWN, 0);
    CHECK(SendMessageW(ud, UDM_GETPOS32, 0, 0) == 5);
    /* the top of the range holds */
    SendMessageW(ud, UDM_SETPOS32, 0, 10);
    SendMessageW(ud, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(8, 3));
    SendMessageW(ud, WM_LBUTTONUP, 0, MAKELPARAM(8, 3));
    CHECK(SendMessageW(ud, UDM_GETPOS32, 0, 0) == 10);
    /* text that is not a number is an error */
    SetWindowTextW(buddy, L"abc");
    CHECK(HIWORD(SendMessageW(ud, UDM_GETPOS, 0, 0)) != 0);
    BOOL err = FALSE;
    SendMessageW(ud, UDM_GETPOS32, 0, (LPARAM)&err);
    CHECK(err);
    /* number formats */
    SendMessageW(ud, UDM_SETRANGE32, 0, 5000);
    SendMessageW(ud, UDM_SETPOS32, 0, 1234);
    GetWindowTextW(buddy, buf, 32);
    CHECK(wcs_eq(buf, L"1,234"));
    CHECK(SendMessageW(ud, UDM_SETBASE, 16, 0) == 10);
    GetWindowTextW(buddy, buf, 32);
    CHECK(wcs_eq(buf, L"0x04D2"));
    CHECK(SendMessageW(ud, UDM_GETPOS32, 0, 0) == 1234);
    /* drawing: the button face */
    UpdateWindow(g_parent);
    HDC dc = GetDC(ud);
    CHECK(GetPixel(dc, 3, 3) == GetSysColor(COLOR_BTNFACE));
    ReleaseDC(ud, dc);
    /* a plain up-down control runs from 100 down to 0 */
    HWND ud2 = CreateWindowExW(0, UPDOWN_CLASSW, L"", WS_CHILD, 0, 0, 16, 20, g_parent, (HMENU)302, g_hinst, NULL);
    CHECK(SendMessageW(ud2, UDM_GETRANGE, 0, 0) == MAKELONG(0, 100));
    DestroyWindow(ud2);
    DestroyWindow(ud);
    DestroyWindow(buddy);
}

static void test_draglist(void) {
    HWND lb = CreateWindowExW(0, L"FakeListBox", L"", WS_CHILD | WS_VISIBLE, 300, 150, 100, 160, g_parent, (HMENU)400, g_hinst, NULL);
    CHECK(lb != NULL);
    if (!lb) return;
    g_draglist_msg = RegisterWindowMessageW(L"commctrl_DragListMsg");
    CHECK(g_draglist_msg >= 0xC000);
    CHECK(MakeDragList(lb));
    ev_clear();
    SendMessageW(lb, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(10, 20));
    CHECK(g_nev == 1 && g_ev[0].code == DL_BEGINDRAG && g_ev[0].lp == (LPARAM)lb && g_ev[0].wp == 400);
    CHECK(g_lb_presses == 1);              /* the list box still gets the press */
    CHECK(GetCapture() == lb);
    SendMessageW(lb, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(10, 40));
    SendMessageW(lb, WM_LBUTTONUP, 0, MAKELPARAM(10, 40));
    CHECK(g_nev == 3 && g_ev[1].code == DL_DRAGGING && g_ev[2].code == DL_DROPPED);
    CHECK(GetCapture() == NULL);
    ev_clear();
    SendMessageW(lb, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(10, 20));
    SendMessageW(lb, WM_KEYDOWN, VK_ESCAPE, 0);
    SendMessageW(lb, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(10, 40));
    CHECK(g_nev == 2 && g_ev[1].code == DL_CANCELDRAG);
    ev_clear();
    g_accept_drag = 0;
    SendMessageW(lb, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(10, 20));
    SendMessageW(lb, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(10, 40));
    SendMessageW(lb, WM_LBUTTONUP, 0, MAKELPARAM(10, 40));
    CHECK(g_nev == 1 && g_ev[0].code == DL_BEGINDRAG);
    g_accept_drag = 1;
    /* LBItemFromPt takes screen points */
    POINT o = { 0, 0 };
    ClientToScreen(lb, &o);
    POINT p = { o.x + 5, o.y + 16 * 2 + 3 };
    CHECK(LBItemFromPt(lb, p, FALSE) == 2);
    g_lb_top = 1;
    CHECK(LBItemFromPt(lb, p, FALSE) == 3);
    POINT below = { o.x + 5, o.y + 200 };
    CHECK(LBItemFromPt(lb, below, FALSE) == -1 && g_lb_top == 1);
    CHECK(LBItemFromPt(lb, below, TRUE) == -1 && g_lb_top == 2);   /* scrolled one item */
    g_lb_top = 0;
    /* DrawInsert: the arrow points at the item's top, just left of the list box */
    UpdateWindow(g_parent);
    DrawInsert(g_parent, lb, 1);
    HDC dc = GetDC(g_parent);
    CHECK(GetPixel(dc, 298, 150 + 16) == GetSysColor(COLOR_WINDOWTEXT));
    CHECK(GetPixel(dc, 298, 150 + 16 + 8) != GetSysColor(COLOR_WINDOWTEXT));
    ReleaseDC(g_parent, dc);
    DrawInsert(g_parent, lb, -1);
    dc = GetDC(g_parent);
    CHECK(GetPixel(dc, 298, 150 + 16) == GetSysColor(COLOR_BTNFACE));
    ReleaseDC(g_parent, dc);
    DestroyWindow(lb);
}

/* An up-down control without a buddy steps from its own position, TBM_SETPOSNOTIFY tells the
   parent, an owner-drawn status part has no text length, and a progress bar over the whole int
   range draws its fill. */
static void test_bar_edges(void) {
    HWND ud = CreateWindowExW(0, UPDOWN_CLASSW, L"", WS_CHILD | UDS_ARROWKEYS, 0, 0, 16, 20, g_parent, (HMENU)303, g_hinst, NULL);
    SendMessageW(ud, UDM_SETRANGE32, 0, 100);
    SendMessageW(ud, UDM_SETPOS32, 0, 50);
    SendMessageW(ud, WM_KEYDOWN, VK_UP, 0);
    CHECK(SendMessageW(ud, UDM_GETPOS32, 0, 0) == 51);
    DestroyWindow(ud);
    HWND tb = CreateWindowExW(0, TRACKBAR_CLASSW, L"", WS_CHILD | WS_VISIBLE, 10, 70, 220, 40, g_parent, (HMENU)221, g_hinst, NULL);
    ev_clear();
    SendMessageW(tb, WM_USER + 34, 0, 25); /* TBM_SETPOSNOTIFY, missing from the mingw headers */
    CHECK(SendMessageW(tb, TBM_GETPOS, 0, 0) == 25 && g_nev == 1 && g_ev[0].msg == WM_HSCROLL && g_ev[0].code == TB_THUMBPOSITION && g_ev[0].a == 25);
    DestroyWindow(tb);
    HWND sb = CreateStatusWindowW(WS_CHILD | WS_VISIBLE, L"", g_parent, 201);
    SendMessageW(sb, SB_SETTEXTW, SBT_OWNERDRAW, 0x1234);
    LRESULT len = SendMessageW(sb, SB_GETTEXTLENGTHW, 0, 0);
    CHECK(LOWORD(len) == 0 && HIWORD(len) == SBT_OWNERDRAW && SendMessageW(sb, SB_GETTEXTW, 0, 0) == 0x1234);
    DestroyWindow(sb);
    HWND pb = CreateWindowExW(0, PROGRESS_CLASSW, L"", WS_CHILD | WS_VISIBLE | PBS_SMOOTH, 10, 10, 204, 20, g_parent, (HMENU)212, g_hinst, NULL);
    SendMessageW(pb, PBM_SETRANGE32, (WPARAM)-2000000000, 2000000000);
    SendMessageW(pb, PBM_SETPOS, 0, 0);
    UpdateWindow(g_parent);
    HDC dc = GetDC(pb);
    CHECK(GetPixel(dc, 20, 10) == GetSysColor(COLOR_HIGHLIGHT) && GetPixel(dc, 190, 10) == GetSysColor(COLOR_BTNFACE));
    ReleaseDC(pb, dc);
    SendMessageW(pb, PBM_DELTAPOS, 2000000000, 0);
    CHECK(SendMessageW(pb, PBM_GETPOS, 0, 0) == 2000000000);
    DestroyWindow(pb);
}

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    g_hinst = GetModuleHandleW(NULL);
    InitCommonControls();
    WNDCLASSW wc;
    memset(&wc, 0, sizeof(wc));
    wc.hInstance = g_hinst;
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpfnWndProc = ParentProc; wc.lpszClassName = L"BarsParent";
    CHECK(RegisterClassW(&wc));
    wc.lpfnWndProc = PlainProc; wc.lpszClassName = L"PlainBuddy";
    CHECK(RegisterClassW(&wc));
    wc.lpfnWndProc = FakeListProc; wc.lpszClassName = L"FakeListBox"; wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    CHECK(RegisterClassW(&wc));
    g_parent = CreateWindowExW(0, L"BarsParent", L"bars", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 100, 100, 480, 360, NULL, NULL, g_hinst, NULL);
    CHECK(g_parent != NULL);
    if (g_parent) {
        test_status();
        test_progress();
        test_trackbar();
        test_updown();
        test_bar_edges();
        test_draglist();
        DestroyWindow(g_parent);
    }
    put(g_fails ? "gui_comctl_bars=fail\n" : "gui_comctl_bars=ok\n");
    ExitProcess(g_fails ? 1 : 0);
}
