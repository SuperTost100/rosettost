/* comctl32 end-to-end fixture for the header control and the list view. It drives the
   controls itself (messages, keys, clicks), records the WM_NOTIFY traffic its parent windows
   get, and reads the drawn pixels back with GetPixel. Prints one "fail:" line per broken
   check, then "gui_comctl_list=ok" or "gui_comctl_list=fail". */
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
static WCHAR g_endlabel[32]; /* the text LVN_ENDLABELEDITW reported */
static int str_eq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
static void wcs_cpy(WCHAR *d, const WCHAR *s, int cap) { int i = 0; while (s[i] && i < cap - 1) { d[i] = s[i]; i++; } d[i] = 0; }
static void str_cpy(char *d, const char *s, int cap) { int i = 0; while (s[i] && i < cap - 1) { d[i] = s[i]; i++; } d[i] = 0; }
/* "Item <n>" */
static void item_name(WCHAR *d, int cap, int n) {
    WCHAR b[16]; int i = 15;
    b[i] = 0;
    do { b[--i] = (WCHAR)('0' + n % 10); n /= 10; } while (n);
    wcs_cpy(d, L"Item ", cap);
    int k = 0; while (d[k]) k++;
    wcs_cpy(d + k, b + i, cap - k);
}

/* ---- notification log ---- */
typedef struct { UINT code; HWND from; int item, sub; UINT nw, old, changed; LPARAM param; int cxy; UINT hmask; } Note;
static Note g_notes[256];
static int g_nnotes;
static int g_veto_hd, g_suppress_delete, g_od, g_cd_on;
static HWND g_cd_lv;
static int g_cd_pre, g_cd_item, g_cd_sub;
static int g_cache_from = -1;

static void notes_clear(void) { g_nnotes = 0; }
static int note_count(UINT code) { int n = 0; for (int i = 0; i < g_nnotes; i++) if (g_notes[i].code == code) n++; return n; }
static int note_index(UINT code) { for (int i = 0; i < g_nnotes; i++) if (g_notes[i].code == code) return i; return -1; }
static const Note *note_get(UINT code) { int i = note_index(code); return i >= 0 ? &g_notes[i] : NULL; }
static const Note *note_last(UINT code) { for (int i = g_nnotes - 1; i >= 0; i--) if (g_notes[i].code == code) return &g_notes[i]; return NULL; }

static LRESULT on_notify(LPARAM lp, int wide) {
    NMHDR *h = (NMHDR *)lp;
    UINT code = h->code;
    if (code == NM_CUSTOMDRAW) {
        NMLVCUSTOMDRAW *cd = (NMLVCUSTOMDRAW *)lp;
        if (!g_cd_on || h->hwndFrom != g_cd_lv) return CDRF_DODEFAULT;
        if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) { g_cd_pre++; return CDRF_NOTIFYITEMDRAW; }
        if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) { g_cd_item++; return CDRF_NOTIFYSUBITEMDRAW; }
        if (cd->nmcd.dwDrawStage == (CDDS_ITEMPREPAINT | CDDS_SUBITEM)) {
            g_cd_sub++;
            if (cd->nmcd.dwItemSpec == 0 && cd->iSubItem == 1) cd->clrTextBk = RGB(255, 0, 0);
            return CDRF_NEWFONT;
        }
        return CDRF_DODEFAULT;
    }
    if (code == LVN_ODCACHEHINT) { g_cache_from = ((NMLVCACHEHINT *)lp)->iFrom; return 0; }
    if (g_nnotes < 256) {
        Note *n = &g_notes[g_nnotes++];
        memset(n, 0, sizeof(*n));
        n->code = code; n->from = h->hwndFrom; n->item = -2;
        switch (code) {
        case LVN_ITEMCHANGING: case LVN_ITEMCHANGED: case LVN_INSERTITEM: case LVN_DELETEITEM: case LVN_DELETEALLITEMS:
        case LVN_COLUMNCLICK: case LVN_BEGINDRAG: {
            NMLISTVIEW *v = (NMLISTVIEW *)lp;
            n->item = v->iItem; n->sub = v->iSubItem; n->nw = v->uNewState; n->old = v->uOldState; n->changed = v->uChanged; n->param = v->lParam;
            break;
        }
        case NM_CLICK: case NM_DBLCLK: case NM_RCLICK: case LVN_ITEMACTIVATE: {
            NMITEMACTIVATE *a = (NMITEMACTIVATE *)lp;
            if (h->hwndFrom && GetDlgCtrlID(h->hwndFrom) >= 10) { n->item = a->iItem; n->sub = a->iSubItem; }
            break;
        }
        case HDN_ITEMCHANGINGW: case HDN_ITEMCHANGEDW: case HDN_BEGINTRACKW: case HDN_TRACKW: case HDN_ENDTRACKW:
        case HDN_ITEMCLICKW: case HDN_DIVIDERDBLCLICKW:
        case HDN_ITEMCHANGINGA: case HDN_ITEMCHANGEDA: case HDN_ITEMCLICKA: {
            NMHEADERW *hd = (NMHEADERW *)lp; /* same layout in both forms */
            n->item = hd->iItem;
            if (hd->pitem) { n->hmask = hd->pitem->mask; n->cxy = hd->pitem->cxy; }
            break;
        }
        case LVN_GETDISPINFOW: case LVN_GETDISPINFOA: case LVN_BEGINLABELEDITW: case LVN_BEGINLABELEDITA:
            n->item = ((NMLVDISPINFOW *)lp)->item.iItem;
            n->sub = ((NMLVDISPINFOW *)lp)->item.iSubItem;
            break;
        default: break;
        }
    }
    switch (code) {
    case HDN_ITEMCHANGINGW: case HDN_ITEMCHANGINGA: return g_veto_hd;
    case LVN_DELETEALLITEMS: return g_suppress_delete;
    case LVN_GETDISPINFOW: {
        LVITEMW *it = &((NMLVDISPINFOW *)lp)->item;
        if (it->mask & LVIF_TEXT) {
            if (g_od) item_name(it->pszText, it->cchTextMax, it->iItem);
            else wcs_cpy(it->pszText, L"cbw", it->cchTextMax);
        }
        if (it->mask & LVIF_IMAGE) it->iImage = -1;
        return 0;
    }
    case LVN_GETDISPINFOA: {
        LVITEMA *it = &((NMLVDISPINFOA *)lp)->item;
        if (it->mask & LVIF_TEXT) str_cpy(it->pszText, "cba", it->cchTextMax);
        return 0;
    }
    case LVN_ODFINDITEMW: return 7;
    case LVN_ENDLABELEDITW: {
        const WCHAR *t = ((NMLVDISPINFOW *)lp)->item.pszText;
        wcs_cpy(g_endlabel, t ? t : L"(null)", 32);
        return TRUE;
    }
    case LVN_ENDLABELEDITA: return TRUE;
    default: return 0;
    }
    (void)wide;
}

static LRESULT CALLBACK ParentProcW(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NOTIFY) return on_notify(lp, 1);
    return DefWindowProcW(hwnd, msg, wp, lp);
}
static LRESULT CALLBACK ParentProcA(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NOTIFY) return on_notify(lp, 0);
    return DefWindowProcA(hwnd, msg, wp, lp);
}

/* ---- helpers ---- */
static int hd_insert(HWND hd, int idx, const WCHAR *text, int cx) {
    HDITEMW it;
    memset(&it, 0, sizeof(it));
    it.mask = HDI_TEXT | HDI_WIDTH | HDI_FORMAT;
    it.pszText = (WCHAR *)text; it.cxy = cx; it.fmt = HDF_LEFT | HDF_STRING;
    return (int)SendMessageW(hd, HDM_INSERTITEMW, idx, (LPARAM)&it);
}
static RECT hd_rect(HWND hd, int i) { RECT r = { -1, -1, -1, -1 }; SendMessageW(hd, HDM_GETITEMRECT, i, (LPARAM)&r); return r; }
static LPARAM mid(RECT r) { return MAKELPARAM((r.left + r.right) / 2, (r.top + r.bottom) / 2); }

static int lv_col(HWND lv, int idx, const WCHAR *text, int cx) {
    LVCOLUMNW c;
    memset(&c, 0, sizeof(c));
    c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
    c.pszText = (WCHAR *)text; c.cx = cx; c.iSubItem = idx;
    return (int)SendMessageW(lv, LVM_INSERTCOLUMNW, idx, (LPARAM)&c);
}
static int lv_insert(HWND lv, int idx, const WCHAR *text, LPARAM param) {
    LVITEMW it;
    memset(&it, 0, sizeof(it));
    it.mask = LVIF_TEXT | LVIF_PARAM;
    it.iItem = idx; it.pszText = (WCHAR *)text; it.lParam = param;
    return (int)SendMessageW(lv, LVM_INSERTITEMW, 0, (LPARAM)&it);
}
static int lv_text_is(HWND lv, int i, int sub, const WCHAR *want) {
    WCHAR buf[64];
    LVITEMW it;
    memset(&it, 0, sizeof(it));
    it.iSubItem = sub; it.pszText = buf; it.cchTextMax = 64;
    buf[0] = L'?'; buf[1] = 0; /* a getter that writes nothing does not match an empty text */
    SendMessageW(lv, LVM_GETITEMTEXTW, i, (LPARAM)&it);
    return wcs_eq(buf, want);
}
static void lv_set_text(HWND lv, int i, int sub, const WCHAR *text) {
    LVITEMW it;
    memset(&it, 0, sizeof(it));
    it.iSubItem = sub; it.pszText = (WCHAR *)text;
    SendMessageW(lv, LVM_SETITEMTEXTW, i, (LPARAM)&it);
}
static BOOL lv_set_state(HWND lv, int i, UINT state, UINT mask) {
    LVITEMW it;
    memset(&it, 0, sizeof(it));
    it.state = state; it.stateMask = mask;
    return (BOOL)SendMessageW(lv, LVM_SETITEMSTATE, i, (LPARAM)&it);
}
static RECT lv_rect(HWND lv, int i, int code) { RECT r; r.left = code; SendMessageW(lv, LVM_GETITEMRECT, i, (LPARAM)&r); return r; }
static RECT lv_subrect(HWND lv, int i, int sub, int code) { RECT r; r.top = sub; r.left = code; SendMessageW(lv, LVM_GETSUBITEMRECT, i, (LPARAM)&r); return r; }
static int lv_next(HWND lv, int start, UINT flags) { return (int)SendMessageW(lv, LVM_GETNEXTITEM, start, flags); }
static UINT lv_state(HWND lv, int i) { return (UINT)SendMessageW(lv, LVM_GETITEMSTATE, i, LVIS_SELECTED | LVIS_FOCUSED); }

static int CALLBACK by_param_desc(LPARAM a, LPARAM b, LPARAM sort) { (void)sort; return a < b ? 1 : a > b ? -1 : 0; }
static HWND g_sort_lv;
static int CALLBACK by_text_ex(LPARAM a, LPARAM b, LPARAM sort) {
    (void)sort;
    WCHAR x[32], y[32];
    LVITEMW it;
    memset(&it, 0, sizeof(it));
    it.cchTextMax = 32;
    it.pszText = x; SendMessageW(g_sort_lv, LVM_GETITEMTEXTW, (WPARAM)a, (LPARAM)&it);
    it.pszText = y; SendMessageW(g_sort_lv, LVM_GETITEMTEXTW, (WPARAM)b, (LPARAM)&it);
    for (int i = 0;; i++) { if (x[i] != y[i]) return (int)x[i] - (int)y[i]; if (!x[i]) return 0; }
}

/* ---- the header control on its own ---- */
static void test_header(HWND parent, HINSTANCE hinst) {
    HWND hd = CreateWindowExW(0, WC_HEADERW, L"", WS_CHILD | WS_VISIBLE | HDS_BUTTONS | HDS_HORZ, 0, 0, 0, 0, parent, (HMENU)3, hinst, NULL);
    CHECK(hd != NULL);
    if (!hd) return;
    RECT area = { 0, 0, 400, 300 };
    WINDOWPOS pos;
    HDLAYOUT lay = { &area, &pos };
    CHECK(SendMessageW(hd, HDM_LAYOUT, 0, (LPARAM)&lay));
    CHECK(pos.cy > 0 && area.top == pos.cy && pos.cx == 400 && pos.hwnd == hd);
    SetWindowPos(hd, NULL, pos.x, pos.y, pos.cx, pos.cy, SWP_NOZORDER);

    /* order after inserts and deletes */
    CHECK(hd_insert(hd, 0, L"Name", 100) == 0);
    CHECK(hd_insert(hd, 5, L"Size", 80) == 1);           /* past the end: appended */
    CHECK(hd_insert(hd, 1, L"Date", 60) == 1);
    CHECK(SendMessageW(hd, HDM_GETITEMCOUNT, 0, 0) == 3);
    WCHAR wbuf[16];
    char abuf[16];
    HDITEMW it;
    memset(&it, 0, sizeof(it));
    it.mask = HDI_TEXT | HDI_WIDTH; it.pszText = wbuf; it.cchTextMax = 16;
    CHECK(SendMessageW(hd, HDM_GETITEMW, 1, (LPARAM)&it) && wcs_eq(wbuf, L"Date") && it.cxy == 60);
    it.pszText = (WCHAR *)abuf;
    CHECK(SendMessageW(hd, HDM_GETITEMA, 2, (LPARAM)&it) && str_eq(abuf, "Size") && it.cxy == 80);
    RECT r1 = hd_rect(hd, 1), r2 = hd_rect(hd, 2);
    CHECK(r1.left == 100 && r1.right == 160 && r1.top == 0 && r1.bottom == pos.cy && r2.left == 160 && r2.right == 240);
    CHECK(SendMessageW(hd, HDM_DELETEITEM, 1, 0));
    CHECK(SendMessageW(hd, HDM_GETITEMCOUNT, 0, 0) == 2);
    r1 = hd_rect(hd, 1);
    CHECK(r1.left == 100 && r1.right == 180);
    CHECK(!SendMessageW(hd, HDM_GETITEMRECT, 5, (LPARAM)&r1));

    /* HDM_SETITEM: HDN_ITEMCHANGING (which can veto), then HDN_ITEMCHANGED */
    notes_clear();
    memset(&it, 0, sizeof(it));
    it.mask = HDI_WIDTH; it.cxy = 120;
    CHECK(SendMessageW(hd, HDM_SETITEMW, 0, (LPARAM)&it));
    CHECK(g_nnotes == 2 && g_notes[0].code == HDN_ITEMCHANGINGW && g_notes[1].code == HDN_ITEMCHANGEDW);
    CHECK(g_notes[1].item == 0 && (g_notes[1].hmask & HDI_WIDTH) && g_notes[1].cxy == 120 && g_notes[1].from == hd);
    CHECK(hd_rect(hd, 1).left == 120);
    g_veto_hd = 1;
    it.cxy = 10;
    CHECK(!SendMessageW(hd, HDM_SETITEMW, 0, (LPARAM)&it));
    g_veto_hd = 0;
    CHECK(hd_rect(hd, 0).right == 120);

    /* order arrays */
    int ord[2] = { 1, 0 }, got[2] = { -1, -1 };
    CHECK(SendMessageW(hd, HDM_SETORDERARRAY, 2, (LPARAM)ord));
    CHECK(hd_rect(hd, 1).left == 0 && hd_rect(hd, 0).left == 80);
    CHECK(SendMessageW(hd, HDM_ORDERTOINDEX, 0, 0) == 1);
    CHECK(SendMessageW(hd, HDM_GETORDERARRAY, 2, (LPARAM)got) && got[0] == 1 && got[1] == 0);
    CHECK(!SendMessageW(hd, HDM_SETORDERARRAY, 1, (LPARAM)ord));
    ord[0] = 0; ord[1] = 1;
    CHECK(SendMessageW(hd, HDM_SETORDERARRAY, 2, (LPARAM)ord));

    /* hit testing */
    HDHITTESTINFO ht;
    ht.pt.x = 10; ht.pt.y = 5;
    CHECK(SendMessageW(hd, HDM_HITTEST, 0, (LPARAM)&ht) == 0 && ht.flags == HHT_ONHEADER && ht.iItem == 0);
    ht.pt.x = 118;
    CHECK(SendMessageW(hd, HDM_HITTEST, 0, (LPARAM)&ht) == 0 && ht.flags == HHT_ONDIVIDER);
    ht.pt.x = 350;
    CHECK(SendMessageW(hd, HDM_HITTEST, 0, (LPARAM)&ht) == -1 && ht.flags == HHT_NOWHERE);

    /* dragging a divider */
    notes_clear();
    SendMessageW(hd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(120, 5));
    CHECK(g_nnotes == 1 && g_notes[0].code == HDN_BEGINTRACKW && g_notes[0].item == 0 && g_notes[0].cxy == 120);
    SendMessageW(hd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(150, 5));
    CHECK(g_nnotes == 2 && g_notes[1].code == HDN_TRACKW && g_notes[1].cxy == 150);
    CHECK(hd_rect(hd, 0).right == 120);                   /* no HDS_FULLDRAG: the width waits */
    SendMessageW(hd, WM_LBUTTONUP, 0, MAKELPARAM(150, 5));
    CHECK(g_nnotes == 5 && g_notes[2].code == HDN_ENDTRACKW && g_notes[3].code == HDN_ITEMCHANGINGW && g_notes[4].code == HDN_ITEMCHANGEDW);
    CHECK(g_notes[4].cxy == 150 && hd_rect(hd, 0).right == 150 && hd_rect(hd, 1).left == 150);

    /* clicks */
    notes_clear();
    SendMessageW(hd, WM_LBUTTONDOWN, MK_LBUTTON, mid(hd_rect(hd, 1)));
    CHECK(g_nnotes == 0);
    SendMessageW(hd, WM_LBUTTONUP, 0, mid(hd_rect(hd, 1)));
    CHECK(g_nnotes == 1 && g_notes[0].code == HDN_ITEMCLICKW && g_notes[0].item == 1);
    notes_clear();
    SendMessageW(hd, WM_LBUTTONDOWN, MK_LBUTTON, mid(hd_rect(hd, 1)));
    SendMessageW(hd, WM_LBUTTONUP, 0, MAKELPARAM(5, 5));   /* released over another item: no click */
    CHECK(note_count(HDN_ITEMCLICKW) == 0);
    SendMessageW(hd, WM_LBUTTONDBLCLK, MK_LBUTTON, MAKELPARAM(150, 5));
    CHECK(note_count(HDN_DIVIDERDBLCLICKW) == 1 && note_get(HDN_DIVIDERDBLCLICKW)->item == 0);

    /* drawing: a raised button face per item */
    memset(&it, 0, sizeof(it));
    it.mask = HDI_FORMAT; it.fmt = HDF_STRING | HDF_SORTUP;
    CHECK(SendMessageW(hd, HDM_SETITEMW, 1, (LPARAM)&it));
    UpdateWindow(parent);
    HDC dc = GetDC(hd);
    RECT r0 = hd_rect(hd, 0);
    CHECK(GetPixel(dc, r0.right - 10, r0.bottom / 2) == GetSysColor(COLOR_BTNFACE));
    CHECK(GetPixel(dc, r0.left + 1, r0.top + 1) == GetSysColor(COLOR_BTNHIGHLIGHT));
    r1 = hd_rect(hd, 1);
    int arrow = 0;                                         /* the sort arrow is drawn in shadow */
    for (int x = r1.left + 6; x < r1.right - 2; x++)
        for (int y = r1.top + 2; y < r1.bottom - 2; y++)
            if (GetPixel(dc, x, y) == GetSysColor(COLOR_BTNSHADOW)) arrow++;
    CHECK(arrow > 3);
    ReleaseDC(hd, dc);
    DestroyWindow(hd);
}

/* ---- the list view in report view ---- */
static void test_report(HWND parent, HINSTANCE hinst) {
    HWND lv = CreateWindowExW(0, WC_LISTVIEWW, L"", WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SHOWSELALWAYS,
                              0, 0, 360, 220, parent, (HMENU)10, hinst, NULL);
    CHECK(lv != NULL);
    if (!lv) return;
    HWND hd = (HWND)SendMessageW(lv, LVM_GETHEADER, 0, 0);
    CHECK(hd != NULL && GetParent(hd) == lv && IsWindowVisible(hd));
    CHECK(SendMessageW(lv, LVM_GETVIEW, 0, 0) == LV_VIEW_DETAILS);
    CHECK(SendMessageW(lv, CCM_GETUNICODEFORMAT, 0, 0) == 1);

    /* columns: order after inserts and deletes, kept in step with the header */
    CHECK(lv_col(lv, 0, L"Name", 100) == 0);
    CHECK(lv_col(lv, 1, L"Value", 80) == 1);
    CHECK(lv_col(lv, 1, L"Extra", 70) == 1);
    CHECK(SendMessageW(hd, HDM_GETITEMCOUNT, 0, 0) == 3);
    WCHAR wbuf[32];
    LVCOLUMNW col;
    memset(&col, 0, sizeof(col));
    col.mask = LVCF_TEXT | LVCF_WIDTH; col.pszText = wbuf; col.cchTextMax = 32;
    CHECK(SendMessageW(lv, LVM_GETCOLUMNW, 1, (LPARAM)&col) && wcs_eq(wbuf, L"Extra") && col.cx == 70);
    CHECK(SendMessageW(lv, LVM_GETCOLUMNWIDTH, 2, 0) == 80);
    CHECK(SendMessageW(lv, LVM_DELETECOLUMN, 1, 0));
    CHECK(SendMessageW(lv, LVM_GETCOLUMNW, 1, (LPARAM)&col) && wcs_eq(wbuf, L"Value"));
    CHECK(!SendMessageW(lv, LVM_GETCOLUMNW, 2, (LPARAM)&col));
    CHECK(SendMessageW(hd, HDM_GETITEMCOUNT, 0, 0) == 2);

    /* items: order after inserts and deletes, LVN_INSERTITEM / LVN_DELETEITEM */
    notes_clear();
    CHECK(lv_insert(lv, 0, L"Alpha", 10) == 0);
    CHECK(lv_insert(lv, 1, L"Gamma", 20) == 1);
    CHECK(lv_insert(lv, 1, L"Beta", 30) == 1);
    CHECK(lv_insert(lv, 99, L"Delta", 40) == 3);           /* past the end: appended */
    CHECK(note_count(LVN_INSERTITEM) == 4 && g_notes[2].item == 1 && g_notes[2].param == 30);
    CHECK(SendMessageW(lv, LVM_GETITEMCOUNT, 0, 0) == 4);
    CHECK(lv_text_is(lv, 0, 0, L"Alpha") && lv_text_is(lv, 1, 0, L"Beta") && lv_text_is(lv, 2, 0, L"Gamma"));
    notes_clear();
    CHECK(SendMessageW(lv, LVM_DELETEITEM, 3, 0));
    CHECK(g_nnotes == 1 && g_notes[0].code == LVN_DELETEITEM && g_notes[0].item == 3 && g_notes[0].param == 40);
    CHECK(!SendMessageW(lv, LVM_DELETEITEM, 3, 0));
    CHECK(SendMessageW(lv, LVM_GETITEMCOUNT, 0, 0) == 3);

    /* texts in W and A; changing the label sends LVN_ITEMCHANGING/ED, column texts don't */
    lv_set_text(lv, 0, 1, L"a-one");
    char abuf[32];
    LVITEMA ia;
    memset(&ia, 0, sizeof(ia));
    ia.iSubItem = 1; ia.pszText = abuf; ia.cchTextMax = 32;
    CHECK(SendMessageW(lv, LVM_GETITEMTEXTA, 0, (LPARAM)&ia) == 5 && str_eq(abuf, "a-one"));
    ia.iSubItem = 0; ia.pszText = (char *)"Gamma2";
    notes_clear();
    CHECK(SendMessageW(lv, LVM_SETITEMTEXTA, 2, (LPARAM)&ia));
    CHECK(g_nnotes == 2 && g_notes[0].code == LVN_ITEMCHANGING && g_notes[1].code == LVN_ITEMCHANGED);
    CHECK(g_notes[1].item == 2 && g_notes[1].changed == LVIF_TEXT && g_notes[1].param == 20);
    CHECK(lv_text_is(lv, 2, 0, L"Gamma2") && lv_text_is(lv, 1, 1, L""));
    notes_clear();
    lv_set_text(lv, 1, 1, L"b-one");
    CHECK(g_nnotes == 0 && lv_text_is(lv, 1, 1, L"b-one"));
    LVITEMW iw;
    memset(&iw, 0, sizeof(iw));
    iw.mask = LVIF_TEXT | LVIF_PARAM; iw.iItem = 1; iw.pszText = wbuf; iw.cchTextMax = 32;
    CHECK(SendMessageW(lv, LVM_GETITEMW, 0, (LPARAM)&iw) && wcs_eq(wbuf, L"Beta") && iw.lParam == 30);
    iw.iItem = 7;
    CHECK(!SendMessageW(lv, LVM_GETITEMW, 0, (LPARAM)&iw));

    /* LVM_SETITEMSTATE: one LVN_ITEMCHANGING/ED pair with the old and new states */
    notes_clear();
    CHECK(lv_set_state(lv, 1, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED));
    CHECK(g_nnotes == 2 && g_notes[0].code == LVN_ITEMCHANGING && g_notes[1].code == LVN_ITEMCHANGED);
    CHECK(g_notes[1].item == 1 && g_notes[1].nw == (LVIS_SELECTED | LVIS_FOCUSED) && g_notes[1].old == 0 && g_notes[1].changed == LVIF_STATE && g_notes[1].param == 30);
    CHECK(lv_next(lv, -1, LVNI_SELECTED) == 1 && lv_next(lv, 1, LVNI_SELECTED) == -1);
    CHECK(lv_next(lv, -1, LVNI_FOCUSED) == 1 && lv_next(lv, -1, LVNI_ALL) == 0);
    CHECK(lv_next(lv, 1, LVNI_BELOW) == 2 && lv_next(lv, 1, LVNI_ABOVE) == 0 && lv_next(lv, 0, LVNI_ABOVE) == -1);
    CHECK(SendMessageW(lv, LVM_GETSELECTEDCOUNT, 0, 0) == 1);
    notes_clear();
    CHECK(lv_set_state(lv, 1, LVIS_SELECTED, LVIS_SELECTED)); /* no change: no notification */
    CHECK(g_nnotes == 0);

    /* a click moves the selection on button down; NM_CLICK comes with the button up */
    SetFocus(lv);
    RECT lab2 = lv_rect(lv, 2, LVIR_LABEL);
    notes_clear();
    SendMessageW(lv, WM_LBUTTONDOWN, MK_LBUTTON, mid(lab2));
    CHECK(note_count(NM_CLICK) == 0);
    const Note *last = note_last(LVN_ITEMCHANGED);
    CHECK(last && last->item == 2 && last->nw == (LVIS_SELECTED | LVIS_FOCUSED) && last->old == 0 && last->changed == LVIF_STATE);
    const Note *first = note_get(LVN_ITEMCHANGED);
    CHECK(first && first->item == 1 && first->nw == LVIS_FOCUSED && first->old == (LVIS_SELECTED | LVIS_FOCUSED));
    CHECK(note_count(LVN_ITEMCHANGING) == note_count(LVN_ITEMCHANGED) && g_notes[0].code == LVN_ITEMCHANGING);
    CHECK(lv_state(lv, 1) == 0 && lv_state(lv, 2) == (LVIS_SELECTED | LVIS_FOCUSED));
    SendMessageW(lv, WM_LBUTTONUP, 0, mid(lab2));
    CHECK(g_notes[g_nnotes - 1].code == NM_CLICK && g_notes[g_nnotes - 1].item == 2);
    /* ctrl+click adds, shift+click extends from the selection mark */
    SendMessageW(lv, WM_LBUTTONDOWN, MK_LBUTTON | MK_CONTROL, mid(lv_rect(lv, 0, LVIR_LABEL)));
    SendMessageW(lv, WM_LBUTTONUP, MK_CONTROL, mid(lv_rect(lv, 0, LVIR_LABEL)));
    CHECK(SendMessageW(lv, LVM_GETSELECTEDCOUNT, 0, 0) == 2 && lv_next(lv, -1, LVNI_SELECTED) == 0 && lv_next(lv, 0, LVNI_SELECTED) == 2);
    CHECK(lv_state(lv, 0) == (LVIS_SELECTED | LVIS_FOCUSED) && lv_state(lv, 2) == LVIS_SELECTED);
    CHECK(SendMessageW(lv, LVM_GETSELECTIONMARK, 0, 0) == 0);
    SendMessageW(lv, WM_LBUTTONDOWN, MK_LBUTTON | MK_SHIFT, mid(lv_rect(lv, 1, LVIR_LABEL)));
    SendMessageW(lv, WM_LBUTTONUP, MK_SHIFT, mid(lv_rect(lv, 1, LVIR_LABEL)));
    CHECK(SendMessageW(lv, LVM_GETSELECTEDCOUNT, 0, 0) == 2 && lv_state(lv, 1) == (LVIS_SELECTED | LVIS_FOCUSED) && lv_state(lv, 2) == 0);
    /* index -1: every item */
    CHECK(lv_set_state(lv, -1, 0, LVIS_SELECTED));
    CHECK(SendMessageW(lv, LVM_GETSELECTEDCOUNT, 0, 0) == 0);
    CHECK(lv_set_state(lv, -1, LVIS_SELECTED, LVIS_SELECTED) && SendMessageW(lv, LVM_GETSELECTEDCOUNT, 0, 0) == 3);
    CHECK(!lv_set_state(lv, -1, LVIS_FOCUSED, LVIS_FOCUSED));
    lv_set_state(lv, -1, 0, LVIS_SELECTED);
    /* keyboard: the down arrow moves the selection, LVN_KEYDOWN first */
    notes_clear();
    SendMessageW(lv, WM_KEYDOWN, VK_DOWN, 0);
    CHECK(g_nnotes > 0 && g_notes[0].code == LVN_KEYDOWN && lv_state(lv, 2) == (LVIS_SELECTED | LVIS_FOCUSED));
    SendMessageW(lv, WM_KEYDOWN, VK_HOME, 0);
    CHECK(lv_state(lv, 0) == (LVIS_SELECTED | LVIS_FOCUSED) && SendMessageW(lv, LVM_GETSELECTEDCOUNT, 0, 0) == 1);

    /* double click: NM_DBLCLK, then LVN_ITEMACTIVATE */
    notes_clear();
    SendMessageW(lv, WM_LBUTTONDBLCLK, MK_LBUTTON, mid(lv_rect(lv, 1, LVIR_LABEL)));
    CHECK(g_nnotes == 2 && g_notes[0].code == NM_DBLCLK && g_notes[0].item == 1 && g_notes[1].code == LVN_ITEMACTIVATE && g_notes[1].item == 1);

    /* geometry and hit testing */
    RECT hr;
    GetWindowRect(hd, &hr);
    RECT b0 = lv_rect(lv, 0, LVIR_BOUNDS), b1 = lv_rect(lv, 1, LVIR_BOUNDS);
    CHECK(b0.top == hr.bottom - hr.top && b1.top == b0.bottom && b0.left == 0 && b0.right == 180);
    RECT s1 = lv_subrect(lv, 1, 1, LVIR_BOUNDS);
    CHECK(s1.left == 100 && s1.right == 180 && s1.top == b1.top);
    LVHITTESTINFO ht;
    memset(&ht, 0, sizeof(ht));
    ht.pt.x = 20; ht.pt.y = (b1.top + b1.bottom) / 2;
    CHECK(SendMessageW(lv, LVM_HITTEST, 0, (LPARAM)&ht) == 1 && ht.flags == LVHT_ONITEMLABEL);
    ht.pt.x = 140;
    CHECK(SendMessageW(lv, LVM_HITTEST, 0, (LPARAM)&ht) == -1);    /* another column, no full-row select */
    CHECK(SendMessageW(lv, LVM_SUBITEMHITTEST, 0, (LPARAM)&ht) == 1 && ht.iSubItem == 1);
    ht.pt.y = 200;
    CHECK(SendMessageW(lv, LVM_HITTEST, 0, (LPARAM)&ht) == -1 && ht.flags == LVHT_NOWHERE);

    /* LVN_COLUMNCLICK when the header is clicked; the header's own notification follows */
    notes_clear();
    RECT h1 = hd_rect(hd, 1);
    SendMessageW(hd, WM_LBUTTONDOWN, MK_LBUTTON, mid(h1));
    SendMessageW(hd, WM_LBUTTONUP, 0, mid(h1));
    CHECK(g_nnotes == 2 && g_notes[0].code == LVN_COLUMNCLICK && g_notes[0].from == lv && g_notes[0].item == -1 && g_notes[0].sub == 1);
    CHECK(g_notes[1].code == HDN_ITEMCLICKW && g_notes[1].from == hd && g_notes[1].item == 1);
    /* column widths go through the header, whose HDN_ITEMCHANGED reaches the parent */
    notes_clear();
    CHECK(SendMessageW(lv, LVM_SETCOLUMNWIDTH, 0, MAKELPARAM(120, 0)));
    CHECK(SendMessageW(lv, LVM_GETCOLUMNWIDTH, 0, 0) == 120 && hd_rect(hd, 1).left == 120);
    const Note *hc = note_get(HDN_ITEMCHANGEDW);
    CHECK(hc && hc->from == hd && hc->item == 0 && hc->cxy == 120);
    CHECK(lv_subrect(lv, 1, 1, LVIR_BOUNDS).left == 120);
    CHECK(SendMessageW(lv, LVM_SETCOLUMNWIDTH, 1, LVSCW_AUTOSIZE));
    int auto_w = (int)SendMessageW(lv, LVM_GETCOLUMNWIDTH, 1, 0);
    CHECK(auto_w > 12 && auto_w < 80);
    CHECK(SendMessageW(lv, LVM_SETCOLUMNWIDTH, 1, LVSCW_AUTOSIZE_USEHEADER));
    CHECK(SendMessageW(lv, LVM_GETCOLUMNWIDTH, 1, 0) == 360 - 120); /* the last column fills the rest */
    SendMessageW(lv, LVM_SETCOLUMNWIDTH, 1, MAKELPARAM(80, 0));

    /* finding */
    LVFINDINFOW fi;
    memset(&fi, 0, sizeof(fi));
    fi.flags = LVFI_STRING; fi.psz = L"gamma2";
    CHECK(SendMessageW(lv, LVM_FINDITEMW, -1, (LPARAM)&fi) == 2);
    fi.flags = LVFI_PARTIAL | LVFI_STRING; fi.psz = L"be";
    CHECK(SendMessageW(lv, LVM_FINDITEMW, -1, (LPARAM)&fi) == 1);
    CHECK(SendMessageW(lv, LVM_FINDITEMW, 1, (LPARAM)&fi) == -1);
    fi.flags |= LVFI_WRAP;
    CHECK(SendMessageW(lv, LVM_FINDITEMW, 1, (LPARAM)&fi) == 1);
    fi.flags = LVFI_PARAM; fi.lParam = 20;
    CHECK(SendMessageW(lv, LVM_FINDITEMW, -1, (LPARAM)&fi) == 2);

    /* sorting: by lParam, and by index with SORTITEMSEX; the focus follows its item */
    CHECK(SendMessageW(lv, LVM_SORTITEMS, 0, (LPARAM)by_param_desc));
    CHECK(lv_text_is(lv, 0, 0, L"Beta") && lv_text_is(lv, 1, 0, L"Gamma2") && lv_text_is(lv, 2, 0, L"Alpha"));
    CHECK(lv_text_is(lv, 0, 1, L"b-one") && lv_text_is(lv, 2, 1, L"a-one"));
    CHECK(lv_next(lv, -1, LVNI_FOCUSED) == 2 && lv_state(lv, 2) == (LVIS_SELECTED | LVIS_FOCUSED));
    g_sort_lv = lv;
    CHECK(SendMessageW(lv, LVM_SORTITEMSEX, 0, (LPARAM)by_text_ex));
    CHECK(lv_text_is(lv, 0, 0, L"Alpha") && lv_text_is(lv, 1, 0, L"Beta") && lv_text_is(lv, 2, 0, L"Gamma2"));

    /* scrolling */
    for (int i = 3; i < 40; i++) lv_insert(lv, i, L"More", 100 + i);
    CHECK(SendMessageW(lv, LVM_GETTOPINDEX, 0, 0) == 0);
    int per = (int)SendMessageW(lv, LVM_GETCOUNTPERPAGE, 0, 0);
    CHECK(per > 2 && per < 40);
    CHECK(SendMessageW(lv, LVM_ENSUREVISIBLE, 39, FALSE));
    CHECK(SendMessageW(lv, LVM_GETTOPINDEX, 0, 0) == 40 - per);
    CHECK(SendMessageW(lv, LVM_SCROLL, 0, -10000) && SendMessageW(lv, LVM_GETTOPINDEX, 0, 0) == 0);
    SendMessageW(lv, WM_VSCROLL, SB_LINEDOWN, 0);
    CHECK(SendMessageW(lv, LVM_GETTOPINDEX, 0, 0) == 1);
    CHECK(lv_rect(lv, 1, LVIR_BOUNDS).top == b0.top);
    SendMessageW(lv, WM_VSCROLL, SB_TOP, 0);
    for (int i = 39; i >= 3; i--) SendMessageW(lv, LVM_DELETEITEM, i, 0);
    CHECK(SendMessageW(lv, LVM_GETITEMCOUNT, 0, 0) == 3);

    /* drawing: the focused selection is highlighted, other rows show the window color */
    lv_set_state(lv, -1, 0, LVIS_SELECTED);
    lv_set_state(lv, 1, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    SetFocus(lv);
    UpdateWindow(parent);
    HDC dc = GetDC(lv);
    RECT l0 = lv_rect(lv, 0, LVIR_LABEL), l1 = lv_rect(lv, 1, LVIR_LABEL);
    CHECK(GetPixel(dc, l1.left + 1, l1.top + 1) == GetSysColor(COLOR_HIGHLIGHT));
    CHECK(GetPixel(dc, l0.left + 1, l0.top + 1) == GetSysColor(COLOR_WINDOW));
    RECT c1 = lv_subrect(lv, 1, 1, LVIR_BOUNDS);
    CHECK(GetPixel(dc, c1.right - 3, c1.top + 1) == GetSysColor(COLOR_WINDOW));
    ReleaseDC(lv, dc);
    dc = GetDC(hd);
    RECT h0 = hd_rect(hd, 0);
    CHECK(GetPixel(dc, h0.right - 10, h0.bottom / 2) == GetSysColor(COLOR_BTNFACE));
    ReleaseDC(hd, dc);
    /* full-row select highlights the other columns too */
    SendMessageW(lv, LVM_SETEXTENDEDLISTVIEWSTYLE, LVS_EX_FULLROWSELECT, LVS_EX_FULLROWSELECT);
    CHECK(SendMessageW(lv, LVM_GETEXTENDEDLISTVIEWSTYLE, 0, 0) == LVS_EX_FULLROWSELECT);
    UpdateWindow(parent);
    dc = GetDC(lv);
    CHECK(GetPixel(dc, c1.right - 3, c1.top + 1) == GetSysColor(COLOR_HIGHLIGHT));
    ReleaseDC(lv, dc);
    /* losing the focus: LVS_SHOWSELALWAYS keeps an inactive highlight */
    SetFocus(parent);
    UpdateWindow(parent);
    dc = GetDC(lv);
    CHECK(GetPixel(dc, l1.left + 1, l1.top + 1) == GetSysColor(COLOR_BTNFACE));
    ReleaseDC(lv, dc);
    /* custom draw per column: the parent paints item 0's second column red */
    g_cd_on = 1;
    g_cd_lv = lv;
    InvalidateRect(lv, NULL, TRUE);
    UpdateWindow(parent);
    g_cd_on = 0;
    CHECK(g_cd_pre >= 1 && g_cd_item >= 3 && g_cd_sub >= 6);
    RECT c0 = lv_subrect(lv, 0, 1, LVIR_BOUNDS);
    dc = GetDC(lv);
    CHECK(GetPixel(dc, c0.right - 3, c0.top + 1) == RGB(255, 0, 0));
    ReleaseDC(lv, dc);
    /* check boxes: a click on the box toggles state image 1 and 2 */
    SendMessageW(lv, LVM_SETEXTENDEDLISTVIEWSTYLE, LVS_EX_CHECKBOXES, LVS_EX_CHECKBOXES);
    CHECK((SendMessageW(lv, LVM_GETITEMSTATE, 0, LVIS_STATEIMAGEMASK) >> 12) == 1);
    RECT ic = lv_rect(lv, 0, LVIR_ICON), bb = lv_rect(lv, 0, LVIR_BOUNDS);
    notes_clear();
    SendMessageW(lv, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM((bb.left + ic.left) / 2, (bb.top + bb.bottom) / 2));
    SendMessageW(lv, WM_LBUTTONUP, 0, MAKELPARAM((bb.left + ic.left) / 2, (bb.top + bb.bottom) / 2));
    CHECK((SendMessageW(lv, LVM_GETITEMSTATE, 0, LVIS_STATEIMAGEMASK) >> 12) == 2);
    CHECK(note_count(LVN_ITEMCHANGED) == 1 && note_get(LVN_ITEMCHANGED)->nw == INDEXTOSTATEIMAGEMASK(2));

    /* deleting the selected, focused item: it gives up its state first, and the focus stays
       at its index, on the next item */
    CHECK(lv_state(lv, 1) == (LVIS_SELECTED | LVIS_FOCUSED));
    notes_clear();
    CHECK(SendMessageW(lv, LVM_DELETEITEM, 1, 0));
    CHECK(g_nnotes == 3 && g_notes[0].code == LVN_ITEMCHANGING && g_notes[1].code == LVN_ITEMCHANGED && g_notes[2].code == LVN_DELETEITEM);
    CHECK(g_notes[1].item == 1 && (g_notes[1].nw & 3) == 0 && (g_notes[1].old & 3) == 3 && g_notes[2].item == 1);
    CHECK(lv_next(lv, -1, LVNI_FOCUSED) == 1 && lv_text_is(lv, 1, 0, L"Gamma2") && SendMessageW(lv, LVM_GETSELECTEDCOUNT, 0, 0) == 0);

    /* callback text */
    int cbi = lv_insert(lv, 9, LPSTR_TEXTCALLBACKW, 50);
    CHECK(cbi == 2);
    notes_clear();
    CHECK(lv_text_is(lv, cbi, 0, L"cbw") && note_count(LVN_GETDISPINFOW) == 1 && g_notes[0].item == cbi);
    /* its subitems nobody set come from the parent too */
    notes_clear();
    CHECK(lv_text_is(lv, cbi, 1, L"cbw") && note_count(LVN_GETDISPINFOW) == 1 && g_notes[0].item == cbi && g_notes[0].sub == 1);

    /* LVN_DELETEALLITEMS answered TRUE: no LVN_DELETEITEM for each item */
    notes_clear();
    g_suppress_delete = 1;
    CHECK(SendMessageW(lv, LVM_DELETEALLITEMS, 0, 0));
    g_suppress_delete = 0;
    CHECK(g_nnotes == 1 && g_notes[0].code == LVN_DELETEALLITEMS && g_notes[0].item == -1);
    CHECK(SendMessageW(lv, LVM_GETITEMCOUNT, 0, 0) == 0);
    /* destroying the list deletes the items from the last, with notifications */
    lv_insert(lv, 0, L"One", 1);
    lv_insert(lv, 1, L"Two", 2);
    SetFocus(parent);
    notes_clear();
    DestroyWindow(lv);
    CHECK(g_nnotes == 3 && g_notes[0].code == LVN_DELETEALLITEMS && g_notes[1].code == LVN_DELETEITEM && g_notes[1].item == 1 && g_notes[2].item == 0);
    CHECK(!IsWindow(hd));
}

/* ---- list view mode ---- */
static void test_list_mode(HWND parent, HINSTANCE hinst) {
    HWND lv = CreateWindowExW(0, WC_LISTVIEWW, L"", WS_CHILD | WS_VISIBLE | LVS_LIST | LVS_SINGLESEL,
                              0, 0, 300, 120, parent, (HMENU)11, hinst, NULL);
    CHECK(lv != NULL);
    if (!lv) return;
    CHECK(SendMessageW(lv, LVM_GETVIEW, 0, 0) == LV_VIEW_LIST);
    HWND hd = (HWND)SendMessageW(lv, LVM_GETHEADER, 0, 0);
    CHECK(hd != NULL && !IsWindowVisible(hd));
    WCHAR name[16];
    for (int i = 0; i < 30; i++) { item_name(name, 16, i); lv_insert(lv, i, name, i); }
    CHECK(SendMessageW(lv, LVM_SETCOLUMNWIDTH, 0, MAKELPARAM(90, 0)) && SendMessageW(lv, LVM_GETCOLUMNWIDTH, 0, 0) == 90);
    RECT r0 = lv_rect(lv, 0, LVIR_BOUNDS);
    int per = 1;
    while (per < 30 && lv_rect(lv, per, LVIR_BOUNDS).left == r0.left) per++;
    CHECK(per > 1 && per < 30);
    CHECK(lv_rect(lv, per, LVIR_BOUNDS).left == r0.left + 90 && lv_rect(lv, per, LVIR_BOUNDS).top == r0.top);
    CHECK(lv_next(lv, 0, LVNI_BELOW) == 1 && lv_next(lv, 0, LVNI_TORIGHT) == per && lv_next(lv, per, LVNI_TOLEFT) == 0);
    CHECK(lv_next(lv, per - 1, LVNI_BELOW) == -1);
    lv_set_state(lv, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    SendMessageW(lv, WM_KEYDOWN, VK_RIGHT, 0);
    CHECK(lv_next(lv, -1, LVNI_FOCUSED) == per && lv_next(lv, -1, LVNI_SELECTED) == per && SendMessageW(lv, LVM_GETSELECTEDCOUNT, 0, 0) == 1);
    /* single selection: selecting one item drops the other */
    lv_set_state(lv, 2, LVIS_SELECTED, LVIS_SELECTED);
    CHECK(SendMessageW(lv, LVM_GETSELECTEDCOUNT, 0, 0) == 1 && lv_next(lv, -1, LVNI_SELECTED) == 2);
    CHECK(!lv_set_state(lv, -1, LVIS_SELECTED, LVIS_SELECTED));
    /* the list scrolls by columns */
    CHECK(SendMessageW(lv, LVM_SCROLL, 1, 0) && SendMessageW(lv, LVM_GETTOPINDEX, 0, 0) == per);
    CHECK(lv_rect(lv, per, LVIR_BOUNDS).left == 0);
    /* dx is in pixels, rounded up to whole 90-pixel columns */
    CHECK(SendMessageW(lv, LVM_SCROLL, -90, 0) && SendMessageW(lv, LVM_GETTOPINDEX, 0, 0) == 0);
    CHECK(SendMessageW(lv, LVM_SCROLL, 90, 0) && SendMessageW(lv, LVM_GETTOPINDEX, 0, 0) == per);
    CHECK(SendMessageW(lv, LVM_SCROLL, -1, 0) && SendMessageW(lv, LVM_GETTOPINDEX, 0, 0) == 0);
    CHECK(!SendMessageW(lv, LVM_SCROLL, 0, 5));
    /* switching to report view shows the header */
    CHECK(SendMessageW(lv, LVM_SETVIEW, LV_VIEW_DETAILS, 0) == 1 && SendMessageW(lv, LVM_GETVIEW, 0, 0) == LV_VIEW_DETAILS);
    CHECK(SendMessageW(lv, LVM_SETVIEW, LV_VIEW_TILE, 0) == -1);
    lv_col(lv, 0, L"Name", 100);
    CHECK(IsWindowVisible(hd) && lv_rect(lv, 0, LVIR_BOUNDS).top > 0);
    DestroyWindow(lv);
}

/* ---- an owner-data (virtual) list ---- */
static void test_ownerdata(HWND parent, HINSTANCE hinst) {
    HWND lv = CreateWindowExW(0, WC_LISTVIEWW, L"", WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_OWNERDATA,
                              0, 0, 300, 200, parent, (HMENU)12, hinst, NULL);
    CHECK(lv != NULL);
    if (!lv) return;
    g_od = 1;
    lv_col(lv, 0, L"Virtual", 150);
    CHECK(SendMessageW(lv, LVM_SETITEMCOUNT, 1000, 0));
    CHECK(SendMessageW(lv, LVM_GETITEMCOUNT, 0, 0) == 1000);
    notes_clear();
    CHECK(lv_text_is(lv, 500, 0, L"Item 500"));
    CHECK(note_count(LVN_GETDISPINFOW) == 1 && g_notes[0].item == 500);
    /* states live in the control; no LVN_ITEMCHANGING for owner data */
    notes_clear();
    CHECK(lv_set_state(lv, 5, LVIS_SELECTED, LVIS_SELECTED));
    CHECK(g_nnotes == 1 && g_notes[0].code == LVN_ITEMCHANGED && g_notes[0].item == 5 && g_notes[0].nw == LVIS_SELECTED);
    CHECK(lv_next(lv, -1, LVNI_SELECTED) == 5 && SendMessageW(lv, LVM_GETSELECTEDCOUNT, 0, 0) == 1);
    notes_clear();
    CHECK(lv_set_state(lv, -1, 0, LVIS_SELECTED));
    CHECK(g_nnotes == 1 && g_notes[0].code == LVN_ITEMCHANGED && g_notes[0].item == -1 && g_notes[0].old == LVIS_SELECTED);
    CHECK(lv_next(lv, -1, LVNI_SELECTED) == -1);
    LVFINDINFOW fi;
    memset(&fi, 0, sizeof(fi));
    fi.flags = LVFI_STRING; fi.psz = L"Item 7";
    notes_clear();
    CHECK(SendMessageW(lv, LVM_FINDITEMW, -1, (LPARAM)&fi) == 7 && note_count(LVN_ODFINDITEMW) == 1);
    /* drawing asks for the visible items only, after a cache hint */
    CHECK(SendMessageW(lv, LVM_ENSUREVISIBLE, 900, FALSE));
    int top = (int)SendMessageW(lv, LVM_GETTOPINDEX, 0, 0);
    CHECK(top > 850 && top <= 900);
    notes_clear();
    g_cache_from = -1;
    InvalidateRect(lv, NULL, TRUE);
    UpdateWindow(parent);
    CHECK(g_cache_from == top);
    int asked = note_count(LVN_GETDISPINFOW);
    CHECK(asked > 0 && asked < 100);
    for (int i = 0; i < g_nnotes; i++) if (g_notes[i].code == LVN_GETDISPINFOW && g_notes[i].item < top) { CHECK(!"asked for a hidden item"); break; }
    CHECK(!SendMessageW(lv, LVM_SORTITEMS, 0, (LPARAM)by_param_desc));
    g_od = 0;
    DestroyWindow(lv);
}

/* ---- an ANSI parent gets the A forms ---- */
static void test_ansi(HINSTANCE hinst) {
    WNDCLASSA wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = ParentProcA;
    wc.hInstance = hinst;
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = "ListAnsiParent";
    CHECK(RegisterClassA(&wc));
    HWND parent = CreateWindowExA(0, "ListAnsiParent", "Ansi", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 50, 50, 400, 300, NULL, NULL, hinst, NULL);
    CHECK(parent != NULL);
    HWND lv = CreateWindowExA(0, "SysListView32", "", WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_EDITLABELS, 0, 0, 300, 200, parent, (HMENU)13, hinst, NULL);
    CHECK(lv != NULL);
    if (!parent || !lv) return;
    CHECK(SendMessageA(lv, CCM_GETUNICODEFORMAT, 0, 0) == 0);
    LVCOLUMNA col;
    memset(&col, 0, sizeof(col));
    col.mask = LVCF_TEXT | LVCF_WIDTH; col.pszText = (char *)"First"; col.cx = 100;
    CHECK(SendMessageA(lv, LVM_INSERTCOLUMNA, 0, (LPARAM)&col) == 0);
    col.pszText = (char *)"Second";
    CHECK(SendMessageA(lv, LVM_INSERTCOLUMNA, 1, (LPARAM)&col) == 1);
    LVITEMA it;
    memset(&it, 0, sizeof(it));
    it.mask = LVIF_TEXT; it.pszText = (char *)"plain";
    CHECK(SendMessageA(lv, LVM_INSERTITEMA, 0, (LPARAM)&it) == 0);
    it.iItem = 1; it.pszText = LPSTR_TEXTCALLBACKA;
    CHECK(SendMessageA(lv, LVM_INSERTITEMA, 0, (LPARAM)&it) == 1);
    char buf[16];
    memset(&it, 0, sizeof(it));
    it.pszText = buf; it.cchTextMax = 16;
    notes_clear();
    CHECK(SendMessageA(lv, LVM_GETITEMTEXTA, 1, (LPARAM)&it) == 3 && str_eq(buf, "cba"));
    CHECK(g_nnotes == 1 && g_notes[0].code == LVN_GETDISPINFOA);
    WCHAR wb[16];
    LVITEMW iw;
    memset(&iw, 0, sizeof(iw));
    iw.pszText = wb; iw.cchTextMax = 16;
    CHECK(SendMessageW(lv, LVM_GETITEMTEXTW, 0, (LPARAM)&iw) == 5 && wcs_eq(wb, L"plain"));
    /* the header's notifications reach the ANSI parent in their A form */
    HWND hd = (HWND)SendMessageA(lv, LVM_GETHEADER, 0, 0);
    notes_clear();
    SendMessageA(hd, WM_LBUTTONDOWN, MK_LBUTTON, mid(hd_rect(hd, 1)));
    SendMessageA(hd, WM_LBUTTONUP, 0, mid(hd_rect(hd, 1)));
    CHECK(g_nnotes == 2 && g_notes[0].code == LVN_COLUMNCLICK && g_notes[0].sub == 1 && g_notes[1].code == HDN_ITEMCLICKA);
    notes_clear();
    CHECK(SendMessageA(lv, LVM_SETCOLUMNWIDTH, 1, MAKELPARAM(60, 0)));
    CHECK(note_count(HDN_ITEMCHANGINGA) == 1 && note_count(HDN_ITEMCHANGEDA) == 1 && note_get(HDN_ITEMCHANGEDA)->cxy == 60);
    CHECK(note_count(HDN_ITEMCHANGEDW) == 0);
    /* label editing starts with LVN_BEGINLABELEDITA */
    notes_clear();
    SetFocus(lv);
    HWND edit = (HWND)SendMessageA(lv, LVM_EDITLABELA, 0, 0);
    CHECK(edit != NULL);
    CHECK(note_count(LVN_BEGINLABELEDITA) == 1 && note_get(LVN_BEGINLABELEDITA)->item == 0);
    CHECK(note_count(LVN_BEGINLABELEDITW) == 0);
    CHECK((HWND)SendMessageA(lv, LVM_GETEDITCONTROL, 0, 0) == edit);
    if (edit) SendMessageA(lv, LVM_CANCELEDITLABEL, 0, 0);
    CHECK(!SendMessageA(lv, LVM_GETEDITCONTROL, 0, 0));
    DestroyWindow(parent);
}

/* A horizontal scroll moves the report header with the rows, a label edit ends with the text
   the user typed, and the list view destroys its image lists unless LVS_SHAREIMAGELISTS is set. */
static void test_list_edges(HWND parent, HINSTANCE hinst) {
    HWND lv = CreateWindowExW(0, WC_LISTVIEWW, L"", WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_EDITLABELS, 0, 0, 300, 200, parent, (HMENU)14, hinst, NULL);
    CHECK(lv != NULL);
    if (!lv) return;
    LVCOLUMNW col;
    memset(&col, 0, sizeof(col));
    col.mask = LVCF_WIDTH | LVCF_TEXT;
    col.cx = 300;
    col.pszText = L"Col";
    for (int i = 0; i < 3; i++) SendMessageW(lv, LVM_INSERTCOLUMNW, i, (LPARAM)&col);
    lv_insert(lv, 0, L"old", 1);
    CHECK(SendMessageW(lv, LVM_SCROLL, 40, 0));
    HWND hd = (HWND)SendMessageW(lv, LVM_GETHEADER, 0, 0);
    RECT r;
    GetWindowRect(hd, &r);
    MapWindowPoints(NULL, lv, (POINT *)&r, 2);
    CHECK(r.left == -40);
    SendMessageW(lv, LVM_SCROLL, -40, 0);

    /* a column change the header's parent vetoes leaves the column as it was */
    LVCOLUMNW fc;
    memset(&fc, 0, sizeof(fc));
    fc.mask = LVCF_FMT; fc.fmt = LVCFMT_RIGHT;
    g_veto_hd = 1;
    CHECK(!SendMessageW(lv, LVM_SETCOLUMNW, 1, (LPARAM)&fc));
    g_veto_hd = 0;
    fc.fmt = -1;
    CHECK(SendMessageW(lv, LVM_GETCOLUMNW, 1, (LPARAM)&fc) && (fc.fmt & LVCFMT_JUSTIFYMASK) == LVCFMT_LEFT);

    HWND e = (HWND)SendMessageW(lv, LVM_EDITLABELW, 0, 0);
    CHECK(e != NULL);
    if (e) {
        SendMessageW(e, WM_CHAR, 'n', 0);
        SendMessageW(e, WM_CHAR, 'e', 0);
        SendMessageW(e, WM_CHAR, 'w', 0);
        g_endlabel[0] = 0;
        SendMessageW(e, WM_KEYDOWN, VK_RETURN, 0);
        CHECK(wcs_eq(g_endlabel, L"new") && lv_text_is(lv, 0, 0, L"new"));
    }

    HIMAGELIST a = ImageList_Create(16, 16, ILC_COLOR32, 1, 1), b = ImageList_Create(16, 16, ILC_COLOR32, 1, 1);
    SendMessageW(lv, LVM_SETIMAGELIST, LVSIL_NORMAL, (LPARAM)a);
    SendMessageW(lv, LVM_SETIMAGELIST, LVSIL_SMALL, (LPARAM)a);
    SendMessageW(lv, LVM_SETIMAGELIST, LVSIL_STATE, (LPARAM)b);
    DestroyWindow(lv);
    CHECK(!ImageList_Destroy(a) && !ImageList_Destroy(b));
    HWND shared = CreateWindowExW(0, WC_LISTVIEWW, L"", WS_CHILD | LVS_REPORT | LVS_SHAREIMAGELISTS, 0, 0, 300, 200, parent, (HMENU)15, hinst, NULL);
    HIMAGELIST c = ImageList_Create(16, 16, ILC_COLOR32, 1, 1);
    SendMessageW(shared, LVM_SETIMAGELIST, LVSIL_SMALL, (LPARAM)c);
    DestroyWindow(shared);
    CHECK(ImageList_Destroy(c));
}

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    HINSTANCE hinst = GetModuleHandleW(NULL);
    INITCOMMONCONTROLSEX icc;
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_LISTVIEW_CLASSES;
    CHECK(InitCommonControlsEx(&icc));

    WNDCLASSW wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = ParentProcW;
    wc.hInstance = hinst;
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"ListParent";
    CHECK(RegisterClassW(&wc));
    HWND parent = CreateWindowExW(0, L"ListParent", L"lists", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 100, 100, 480, 360, NULL, NULL, hinst, NULL);
    CHECK(parent != NULL);
    if (parent) {
        test_header(parent, hinst);
        test_report(parent, hinst);
        test_list_mode(parent, hinst);
        test_ownerdata(parent, hinst);
        test_list_edges(parent, hinst);
        DestroyWindow(parent);
    }
    test_ansi(hinst);

    put(g_fails ? "gui_comctl_list=fail\n" : "gui_comctl_list=ok\n");
    ExitProcess(g_fails ? 1 : 0);
}
