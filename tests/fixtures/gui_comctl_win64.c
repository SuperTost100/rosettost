/* comctl32 end-to-end fixture: InitCommonControlsEx, window subclassing, image lists and the
   tree view. It drives the controls itself (messages, keys, clicks), records the WM_NOTIFY
   traffic its parent windows get, and reads the drawn pixels back with GetPixel. Prints one
   "fail:" line per broken check, then "gui_comctl=ok" or "gui_comctl=fail". */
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
static void wcs_cpy(WCHAR *d, const WCHAR *s, int cap) { int i = 0; while (s[i] && i < cap - 1) { d[i] = s[i]; i++; } d[i] = 0; }

/* ---- notification log ---- */
typedef struct { UINT code; UINT action; HTREEITEM old_item, new_item; LPARAM new_param; int text_ok; } Note;
static Note g_notes[64];
static int g_nnotes;
static int g_veto_select;
static const WCHAR *g_expect_text_w;
static const char *g_expect_text_a;
static int g_probe_visible;          /* TVN_DELETEITEM asks for TVGN_FIRSTVISIBLE */
static HTREEITEM g_probe_result;

static void notes_clear(void) { g_nnotes = 0; }
static int note_count(UINT code) { int n = 0; for (int i = 0; i < g_nnotes; i++) if (g_notes[i].code == code) n++; return n; }
static int note_index(UINT code) { for (int i = 0; i < g_nnotes; i++) if (g_notes[i].code == code) return i; return -1; }
static const Note *note_get(UINT code) { int i = note_index(code); return i >= 0 ? &g_notes[i] : NULL; }

static LRESULT record_tree(LPARAM lp, int wide) {
    NMHDR *h = (NMHDR *)lp;
    if (g_nnotes < 64) {
        Note *n = &g_notes[g_nnotes++];
        n->code = h->code;
        n->action = 0; n->old_item = n->new_item = NULL; n->new_param = 0; n->text_ok = -1;
        switch (h->code) {
        case TVN_SELCHANGINGW: case TVN_SELCHANGEDW: case TVN_ITEMEXPANDINGW: case TVN_ITEMEXPANDEDW: case TVN_DELETEITEMW:
        case TVN_SELCHANGINGA: case TVN_SELCHANGEDA: case TVN_ITEMEXPANDINGA: case TVN_ITEMEXPANDEDA: case TVN_DELETEITEMA: {
            NMTREEVIEWW *tv = (NMTREEVIEWW *)lp; /* same layout in both forms */
            n->action = tv->action;
            n->old_item = tv->itemOld.hItem;
            n->new_item = tv->itemNew.hItem;
            n->new_param = tv->itemNew.lParam;
            if (g_probe_visible && h->code == TVN_DELETEITEMW && tv->itemOld.lParam == 2)
                g_probe_result = (HTREEITEM)SendMessageW(h->hwndFrom, TVM_GETNEXTITEM, TVGN_FIRSTVISIBLE, 0);
            if ((tv->itemNew.mask & TVIF_TEXT) && tv->itemNew.pszText) {
                if (wide && g_expect_text_w) n->text_ok = wcs_eq(tv->itemNew.pszText, g_expect_text_w);
                if (!wide && g_expect_text_a) n->text_ok = str_eq((const char *)tv->itemNew.pszText, g_expect_text_a);
            }
            break;
        }
        default: break;
        }
    }
    if ((h->code == TVN_SELCHANGINGW || h->code == TVN_SELCHANGINGA) && g_veto_select) return TRUE;
    if (h->code == TVN_GETDISPINFOW) {
        NMTVDISPINFOW *di = (NMTVDISPINFOW *)lp;
        if (di->item.mask & TVIF_TEXT) wcs_cpy(di->item.pszText, L"Callback", di->item.cchTextMax);
    }
    return 0;
}

static LRESULT CALLBACK ParentProcW(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NOTIFY) return record_tree(lp, 1);
    return DefWindowProcW(hwnd, msg, wp, lp);
}
static LRESULT CALLBACK ParentProcA(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NOTIFY) return record_tree(lp, 0);
    return DefWindowProcA(hwnd, msg, wp, lp);
}

/* ---- subclass procedures ---- */
static int g_sub_calls[2];
static int g_sub_order[8];
static int g_nsub_order;
static LRESULT CALLBACK SubProc1(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref) {
    if (msg == TVM_GETCOUNT) { g_sub_calls[0]++; if (g_nsub_order < 8) g_sub_order[g_nsub_order++] = 1; }
    if (msg == WM_APP + 5) return (LRESULT)(ref + id);
    return DefSubclassProc(hwnd, msg, wp, lp);
}
static LRESULT CALLBACK SubProc2(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref) {
    (void)id; (void)ref;
    if (msg == TVM_GETCOUNT) { g_sub_calls[1]++; if (g_nsub_order < 8) g_sub_order[g_nsub_order++] = 2; }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

static HTREEITEM insert_w(HWND tv, HTREEITEM parent, HTREEITEM after, const WCHAR *text, LPARAM param) {
    TVINSERTSTRUCTW is;
    memset(&is, 0, sizeof(is));
    is.hParent = parent;
    is.hInsertAfter = after;
    is.item.mask = TVIF_TEXT | TVIF_PARAM;
    is.item.pszText = (WCHAR *)text;
    is.item.lParam = param;
    return (HTREEITEM)SendMessageW(tv, TVM_INSERTITEMW, 0, (LPARAM)&is);
}
static HTREEITEM next_item(HWND tv, HTREEITEM h, UINT code) { return (HTREEITEM)SendMessageW(tv, TVM_GETNEXTITEM, code, (LPARAM)h); }
static int item_rect(HWND tv, HTREEITEM h, BOOL text_only, RECT *r) { *(HTREEITEM *)r = h; return (int)SendMessageW(tv, TVM_GETITEMRECT, text_only, (LPARAM)r); }
static UINT item_state(HWND tv, HTREEITEM h, UINT mask) { return (UINT)SendMessageW(tv, TVM_GETITEMSTATE, (WPARAM)h, mask); }

/* ---- the checks ---- */

/* A TVN_DELETEITEM handler that asks for the first visible item while the root's children
   are deleted one by one gets the item being deleted, not the one freed just before it. */
static void test_tree_delete_notify(HWND parent) {
    HWND tv = CreateWindowExW(0, WC_TREEVIEWW, L"", WS_CHILD | WS_VISIBLE, 10, 10, 200, 220, parent, (HMENU)102, GetModuleHandleW(NULL), NULL);
    CHECK(tv != NULL);
    if (!tv) return;
    insert_w(tv, TVI_ROOT, TVI_LAST, L"First", 1);
    HTREEITEM second = insert_w(tv, TVI_ROOT, TVI_LAST, L"Second", 2);
    CHECK(next_item(tv, NULL, TVGN_FIRSTVISIBLE) != NULL);
    g_probe_visible = 1;
    g_probe_result = NULL;
    CHECK(SendMessageW(tv, TVM_DELETEITEM, 0, (LPARAM)TVI_ROOT));
    g_probe_visible = 0;
    CHECK(g_probe_result == second);
    DestroyWindow(tv);

    /* Page Down with no selection in a one-row tree selects the first row */
    tv = CreateWindowExW(0, WC_TREEVIEWW, L"", WS_CHILD | WS_VISIBLE, 10, 10, 200, 20, parent, (HMENU)103, GetModuleHandleW(NULL), NULL);
    HTREEITEM first = insert_w(tv, TVI_ROOT, TVI_LAST, L"First", 1);
    insert_w(tv, TVI_ROOT, TVI_LAST, L"Second", 2);
    CHECK(SendMessageW(tv, TVM_GETVISIBLECOUNT, 0, 0) == 1 && next_item(tv, NULL, TVGN_CARET) == NULL);
    SendMessageW(tv, WM_KEYDOWN, VK_NEXT, 0);
    CHECK(next_item(tv, NULL, TVGN_CARET) == first);
    DestroyWindow(tv);
}
static void test_init(void) {
    INITCOMMONCONTROLSEX icc;
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_TREEVIEW_CLASSES | ICC_BAR_CLASSES | ICC_LISTVIEW_CLASSES;
    CHECK(InitCommonControlsEx(&icc));
    icc.dwSize = 0;
    CHECK(!InitCommonControlsEx(&icc));
    InitCommonControls();
}

static void test_imagelist(void) {
    HIMAGELIST il = ImageList_Create(16, 16, ILC_COLOR32 | ILC_MASK, 2, 2);
    CHECK(il != NULL);
    int cx = 0, cy = 0;
    CHECK(ImageList_GetIconSize(il, &cx, &cy) && cx == 16 && cy == 16);
    /* a 32x16 strip: red image, then blue with a magenta (mask color) top half */
    BITMAPINFO bi;
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = 32; bi.bmiHeader.biHeight = -16; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    void *bits = NULL;
    HBITMAP strip = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    CHECK(strip && bits);
    if (!strip || !bits) return;
    DWORD *px = (DWORD *)bits;
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 32; x++)
            px[y * 32 + x] = x < 16 ? 0x00FF0000u : (y < 8 ? 0x00FF00FFu : 0x000000FFu);
    CHECK(ImageList_AddMasked(il, strip, RGB(255, 0, 255)) == 0);
    CHECK(ImageList_GetImageCount(il) == 2);

    /* draw into a white 32x16 memory bitmap */
    HDC mdc = CreateCompatibleDC(NULL);
    void *tbits = NULL;
    HBITMAP target = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &tbits, NULL, 0);
    HGDIOBJ old = SelectObject(mdc, target);
    DWORD *tp = (DWORD *)tbits;
    for (int i = 0; i < 32 * 16; i++) tp[i] = 0x00FFFFFFu;
    CHECK(ImageList_Draw(il, 1, mdc, 0, 0, ILD_TRANSPARENT));
    CHECK(GetPixel(mdc, 4, 12) == RGB(0, 0, 255));       /* the blue half */
    CHECK(GetPixel(mdc, 4, 2) == RGB(255, 255, 255));    /* masked: left as it was */
    /* icons out of and into image lists: image 1 as an icon, appended to a second list */
    HICON icon = ImageList_GetIcon(il, 1, ILD_NORMAL);
    CHECK(icon != NULL);
    HIMAGELIST il2 = ImageList_Create(16, 16, ILC_COLOR32 | ILC_MASK, 1, 1);
    CHECK(ImageList_ReplaceIcon(il2, -1, icon) == 0 && ImageList_GetImageCount(il2) == 1);
    for (int i = 0; i < 32 * 16; i++) tp[i] = 0x00FFFFFFu;
    CHECK(ImageList_Draw(il2, 0, mdc, 0, 0, ILD_TRANSPARENT));
    CHECK(GetPixel(mdc, 4, 12) == RGB(0, 0, 255) && GetPixel(mdc, 4, 2) == RGB(255, 255, 255));
    ImageList_Destroy(il2);
    DestroyIcon(icon);
    ImageList_SetBkColor(il, RGB(0, 255, 0));
    CHECK(ImageList_GetBkColor(il) == RGB(0, 255, 0));
    CHECK(ImageList_Draw(il, 1, mdc, 16, 0, ILD_NORMAL));
    CHECK(GetPixel(mdc, 20, 2) == RGB(0, 255, 0));       /* ILD_NORMAL fills the mask with the background */
    CHECK(GetPixel(mdc, 20, 12) == RGB(0, 0, 255));
    CHECK(ImageList_Draw(il, 0, mdc, 0, 0, ILD_TRANSPARENT | ILD_BLEND50));
    COLORREF blended = GetPixel(mdc, 4, 4);
    CHECK(blended != RGB(255, 0, 0) && blended != RGB(255, 255, 255) && GetRValue(blended) > 80);
    CHECK(!ImageList_Draw(il, 5, mdc, 0, 0, ILD_NORMAL));
    IMAGEINFO ii;
    CHECK(ImageList_GetImageInfo(il, 1, &ii) && ii.hbmImage && ii.rcImage.left == 16 && ii.rcImage.right == 32);
    CHECK(ImageList_Remove(il, 0) && ImageList_GetImageCount(il) == 1);
    CHECK(ImageList_Remove(il, -1) && ImageList_GetImageCount(il) == 0);
    CHECK(ImageList_Destroy(il));
    CHECK(!ImageList_Destroy(il));
    SelectObject(mdc, old);
    DeleteObject(target);
    DeleteDC(mdc);
    DeleteObject(strip);
}

static void test_tree(HWND parent) {
    HWND tv = CreateWindowExW(0, WC_TREEVIEWW, L"", WS_CHILD | WS_VISIBLE | TVS_HASLINES | TVS_HASBUTTONS | TVS_LINESATROOT | TVS_SHOWSELALWAYS,
                              10, 10, 200, 220, parent, (HMENU)100, GetModuleHandleW(NULL), NULL);
    CHECK(tv != NULL);
    if (!tv) return;
    notes_clear();
    HTREEITEM alpha = insert_w(tv, TVI_ROOT, TVI_LAST, L"Alpha", 1);
    HTREEITEM charlie = insert_w(tv, TVI_ROOT, TVI_LAST, L"Charlie", 3);
    HTREEITEM bravo = insert_w(tv, TVI_ROOT, TVI_SORT, L"Bravo", 2);
    HTREEITEM a2 = insert_w(tv, alpha, TVI_LAST, L"A2", 12);
    HTREEITEM a1 = insert_w(tv, alpha, TVI_FIRST, L"A1", 11);
    HTREEITEM a1x = insert_w(tv, a1, TVI_LAST, L"A1x", 111);
    CHECK(alpha && bravo && charlie && a1 && a2 && a1x);
    CHECK(g_nnotes == 0);
    CHECK(SendMessageW(tv, TVM_GETCOUNT, 0, 0) == 6);

    /* navigation */
    CHECK(next_item(tv, NULL, TVGN_ROOT) == alpha);
    CHECK(next_item(tv, alpha, TVGN_NEXT) == bravo);
    CHECK(next_item(tv, bravo, TVGN_NEXT) == charlie);
    CHECK(next_item(tv, charlie, TVGN_NEXT) == NULL);
    CHECK(next_item(tv, bravo, TVGN_PREVIOUS) == alpha);
    CHECK(next_item(tv, alpha, TVGN_CHILD) == a1);
    CHECK(next_item(tv, a1, TVGN_NEXT) == a2);
    CHECK(next_item(tv, a1, TVGN_PARENT) == alpha);
    CHECK(next_item(tv, alpha, TVGN_PARENT) == NULL);
    CHECK(next_item(tv, NULL, TVGN_CHILD) == alpha);
    CHECK(next_item(tv, alpha, TVGN_NEXTVISIBLE) == bravo);   /* Alpha is collapsed */
    CHECK(next_item(tv, NULL, TVGN_LASTVISIBLE) == charlie);
    CHECK(next_item(tv, NULL, TVGN_FIRSTVISIBLE) == alpha);
    CHECK(next_item(tv, NULL, TVGN_CARET) == NULL);
    CHECK(next_item(tv, (HTREEITEM)(uintptr_t)0x1234, TVGN_NEXT) == NULL);

    /* TVM_EXPAND notifies the first time only */
    CHECK(SendMessageW(tv, TVM_EXPAND, TVE_EXPAND, (LPARAM)alpha));
    CHECK(g_nnotes == 2 && g_notes[0].code == TVN_ITEMEXPANDINGW && g_notes[1].code == TVN_ITEMEXPANDEDW);
    CHECK(g_notes[0].action == TVE_EXPAND && g_notes[0].new_item == alpha && g_notes[0].new_param == 1);
    CHECK(item_state(tv, alpha, TVIS_EXPANDED | TVIS_EXPANDEDONCE) == (TVIS_EXPANDED | TVIS_EXPANDEDONCE));
    CHECK(next_item(tv, alpha, TVGN_NEXTVISIBLE) == a1);
    CHECK(next_item(tv, a1, TVGN_NEXTVISIBLE) == a2);
    CHECK(next_item(tv, a2, TVGN_NEXTVISIBLE) == bravo);
    CHECK(next_item(tv, bravo, TVGN_PREVIOUSVISIBLE) == a2);
    notes_clear();
    CHECK(SendMessageW(tv, TVM_EXPAND, TVE_COLLAPSE, (LPARAM)alpha));
    CHECK(!SendMessageW(tv, TVM_EXPAND, TVE_COLLAPSE, (LPARAM)alpha)); /* already collapsed */
    CHECK(SendMessageW(tv, TVM_EXPAND, TVE_EXPAND, (LPARAM)alpha));
    CHECK(g_nnotes == 0);
    CHECK(!SendMessageW(tv, TVM_EXPAND, TVE_EXPAND, (LPARAM)a2));      /* no children */

    /* selection */
    notes_clear();
    g_expect_text_w = L"A2";
    CHECK(SendMessageW(tv, TVM_SELECTITEM, TVGN_CARET, (LPARAM)a2));
    CHECK(g_nnotes == 2 && g_notes[0].code == TVN_SELCHANGINGW && g_notes[1].code == TVN_SELCHANGEDW);
    CHECK(g_notes[1].action == TVC_UNKNOWN && g_notes[1].old_item == NULL && g_notes[1].new_item == a2 && g_notes[1].new_param == 12);
    CHECK(g_notes[1].text_ok == 1);
    CHECK(next_item(tv, NULL, TVGN_CARET) == a2);
    CHECK(item_state(tv, a2, TVIS_SELECTED) == TVIS_SELECTED);
    notes_clear();
    g_veto_select = 1;
    CHECK(!SendMessageW(tv, TVM_SELECTITEM, TVGN_CARET, (LPARAM)bravo));
    g_veto_select = 0;
    CHECK(g_nnotes == 1 && g_notes[0].code == TVN_SELCHANGINGW);
    CHECK(next_item(tv, NULL, TVGN_CARET) == a2);
    /* a hidden item: once the change is allowed, its parent opens (with notifications), then
       the change is reported */
    notes_clear();
    g_expect_text_w = L"A1x";
    CHECK(SendMessageW(tv, TVM_SELECTITEM, TVGN_CARET, (LPARAM)a1x));
    CHECK(g_nnotes == 4 && g_notes[0].code == TVN_SELCHANGINGW && g_notes[1].code == TVN_ITEMEXPANDINGW
          && g_notes[2].code == TVN_ITEMEXPANDEDW && g_notes[3].code == TVN_SELCHANGEDW);
    CHECK(g_notes[1].new_item == a1 && g_notes[3].old_item == a2 && g_notes[3].new_item == a1x);
    CHECK(item_state(tv, a1, TVIS_EXPANDED) == TVIS_EXPANDED);
    CHECK(item_state(tv, a2, TVIS_SELECTED) == 0);

    /* keyboard: rows are Alpha, A1, A1x, A2, Bravo, Charlie */
    SendMessageW(tv, TVM_SELECTITEM, TVGN_CARET, (LPARAM)bravo);
    notes_clear();
    SendMessageW(tv, WM_KEYDOWN, VK_UP, 0);
    CHECK(next_item(tv, NULL, TVGN_CARET) == a2);
    CHECK(g_nnotes == 3 && g_notes[0].code == TVN_KEYDOWN && g_notes[1].code == TVN_SELCHANGINGW && g_notes[2].code == TVN_SELCHANGEDW);
    CHECK(g_notes[2].action == TVC_BYKEYBOARD && g_notes[2].old_item == bravo);
    SendMessageW(tv, WM_KEYDOWN, VK_LEFT, 0);   /* no children: to the parent */
    CHECK(next_item(tv, NULL, TVGN_CARET) == alpha);
    notes_clear();
    SendMessageW(tv, WM_KEYDOWN, VK_LEFT, 0);   /* expanded: collapses, and notifies */
    CHECK(!(item_state(tv, alpha, TVIS_EXPANDED)));
    CHECK(note_count(TVN_ITEMEXPANDINGW) == 1 && note_count(TVN_ITEMEXPANDEDW) == 1);
    CHECK(note_get(TVN_ITEMEXPANDEDW) && note_get(TVN_ITEMEXPANDEDW)->action == TVE_COLLAPSE);
    SendMessageW(tv, WM_KEYDOWN, VK_DOWN, 0);
    CHECK(next_item(tv, NULL, TVGN_CARET) == bravo);
    SendMessageW(tv, WM_KEYDOWN, VK_HOME, 0);
    CHECK(next_item(tv, NULL, TVGN_CARET) == alpha);
    SendMessageW(tv, WM_KEYDOWN, VK_RIGHT, 0);  /* collapsed: expands */
    CHECK(item_state(tv, alpha, TVIS_EXPANDED) == TVIS_EXPANDED);
    SendMessageW(tv, WM_KEYDOWN, VK_RIGHT, 0);  /* expanded: first child */
    CHECK(next_item(tv, NULL, TVGN_CARET) == a1);
    SendMessageW(tv, WM_CHAR, 'c', 0);          /* incremental search */
    CHECK(next_item(tv, NULL, TVGN_CARET) == charlie);

    /* geometry and hit testing */
    RECT rb, rbfull, rc;
    CHECK(item_rect(tv, bravo, TRUE, &rb));
    CHECK(item_rect(tv, bravo, FALSE, &rbfull));
    CHECK(item_rect(tv, charlie, TRUE, &rc));
    CHECK(rb.left > 0 && rb.right > rb.left && rb.bottom > rb.top && rbfull.left == 0 && rbfull.top == rb.top);
    CHECK(rc.top == rb.bottom);
    TVHITTESTINFO ht;
    ht.pt.x = (rb.left + rb.right) / 2; ht.pt.y = (rb.top + rb.bottom) / 2;
    CHECK((HTREEITEM)SendMessageW(tv, TVM_HITTEST, 0, (LPARAM)&ht) == bravo && ht.hItem == bravo && (ht.flags & TVHT_ONITEMLABEL));
    ht.pt.x = 5; ht.pt.y = 215;
    SendMessageW(tv, TVM_HITTEST, 0, (LPARAM)&ht);
    CHECK(ht.hItem == NULL && (ht.flags & TVHT_NOWHERE));
    ht.pt.x = -3; ht.pt.y = 5;
    SendMessageW(tv, TVM_HITTEST, 0, (LPARAM)&ht);
    CHECK(ht.flags & TVHT_TOLEFT);

    /* a click selects on the way up, after NM_CLICK */
    SetFocus(tv);
    notes_clear();
    LPARAM at = MAKELPARAM((rb.left + rb.right) / 2, (rb.top + rb.bottom) / 2);
    SendMessageW(tv, WM_LBUTTONDOWN, MK_LBUTTON, at);
    CHECK(g_nnotes == 0);
    SendMessageW(tv, WM_LBUTTONUP, 0, at);
    CHECK(g_nnotes == 3 && g_notes[0].code == NM_CLICK && g_notes[1].code == TVN_SELCHANGINGW && g_notes[2].code == TVN_SELCHANGEDW);
    CHECK(g_notes[2].action == TVC_BYMOUSE && g_notes[2].new_item == bravo);
    /* a click on Alpha's button collapses it */
    RECT ra;
    item_rect(tv, alpha, FALSE, &ra);
    int indent = (int)SendMessageW(tv, TVM_GETINDENT, 0, 0);
    CHECK(indent > 0);
    ht.pt.x = indent / 2; ht.pt.y = (ra.top + ra.bottom) / 2;
    SendMessageW(tv, TVM_HITTEST, 0, (LPARAM)&ht);
    CHECK(ht.hItem == alpha && (ht.flags & TVHT_ONITEMBUTTON));
    notes_clear();
    SendMessageW(tv, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(ht.pt.x, ht.pt.y));
    SendMessageW(tv, WM_LBUTTONUP, 0, MAKELPARAM(ht.pt.x, ht.pt.y));
    CHECK(!(item_state(tv, alpha, TVIS_EXPANDED)));
    CHECK(g_nnotes >= 2 && g_notes[0].code == TVN_ITEMEXPANDINGW && g_notes[0].action == TVE_COLLAPSE);
    CHECK(!item_rect(tv, a1x, TRUE, &rc));       /* hidden under a collapsed parent */
    CHECK(next_item(tv, NULL, TVGN_CARET) == bravo);

    /* items: text, parameters, callbacks */
    WCHAR buf[32];
    TVITEMW it;
    memset(&it, 0, sizeof(it));
    it.mask = TVIF_TEXT | TVIF_PARAM;
    it.hItem = bravo; it.pszText = buf; it.cchTextMax = 32;
    CHECK(SendMessageW(tv, TVM_GETITEMW, 0, (LPARAM)&it) && wcs_eq(buf, L"Bravo") && it.lParam == 2);
    it.mask = TVIF_TEXT; it.pszText = (WCHAR *)L"Beta";
    CHECK(SendMessageW(tv, TVM_SETITEMW, 0, (LPARAM)&it));
    it.pszText = buf; buf[0] = 0;
    CHECK(SendMessageW(tv, TVM_GETITEMW, 0, (LPARAM)&it) && wcs_eq(buf, L"Beta"));
    char abuf[32];
    it.pszText = (WCHAR *)abuf;
    CHECK(SendMessageW(tv, TVM_GETITEMA, 0, (LPARAM)&it) && str_eq(abuf, "Beta"));
    HTREEITEM cb = insert_w(tv, charlie, TVI_LAST, LPSTR_TEXTCALLBACKW, 30);
    it.hItem = cb; it.pszText = buf; it.mask = TVIF_TEXT; buf[0] = 0;
    notes_clear();
    CHECK(SendMessageW(tv, TVM_GETITEMW, 0, (LPARAM)&it) && wcs_eq(buf, L"Callback"));
    CHECK(note_count(TVN_GETDISPINFOW) == 1);

    /* drawing: the focused selection is highlighted, other rows show the window color */
    UpdateWindow(parent);
    HDC dc = GetDC(tv);
    item_rect(tv, bravo, TRUE, &rb);
    item_rect(tv, charlie, TRUE, &rc);
    CHECK(GetPixel(dc, rb.left + 1, rb.top + 1) == GetSysColor(COLOR_HIGHLIGHT));
    CHECK(GetPixel(dc, rc.left + 1, rc.top + 1) == GetSysColor(COLOR_WINDOW));
    CHECK(GetPixel(dc, rc.right + 20, rc.top + 1) == GetSysColor(COLOR_WINDOW));
    ReleaseDC(tv, dc);
    SetFocus(parent);                            /* TVS_SHOWSELALWAYS keeps an inactive highlight */
    UpdateWindow(parent);
    dc = GetDC(tv);
    CHECK(GetPixel(dc, rb.left + 1, rb.top + 1) == GetSysColor(COLOR_BTNFACE));
    ReleaseDC(tv, dc);

    /* an image list on the tree: the item's image is drawn left of its label */
    HIMAGELIST il = ImageList_Create(12, 12, ILC_COLOR32, 1, 1);
    BITMAPINFO bi;
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = 12; bi.bmiHeader.biHeight = 12; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    void *bits = NULL;
    HBITMAP green = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    for (int i = 0; bits && i < 144; i++) ((DWORD *)bits)[i] = 0x0000C000u;
    CHECK(ImageList_Add(il, green, NULL) == 0);
    CHECK(SendMessageW(tv, TVM_SETIMAGELIST, TVSIL_NORMAL, (LPARAM)il) == 0);
    CHECK((HIMAGELIST)SendMessageW(tv, TVM_GETIMAGELIST, TVSIL_NORMAL, 0) == il);
    RECT rb2;
    item_rect(tv, bravo, TRUE, &rb2);
    CHECK(rb2.left >= rb.left + 12);
    InvalidateRect(tv, NULL, TRUE);
    UpdateWindow(tv);
    dc = GetDC(tv);
    CHECK(GetPixel(dc, rb2.left - 8, (rb2.top + rb2.bottom) / 2) == RGB(0, 0xC0, 0));
    ReleaseDC(tv, dc);
    SendMessageW(tv, TVM_SETIMAGELIST, TVSIL_NORMAL, 0);
    ImageList_Destroy(il);
    DeleteObject(green);

    /* deleting the selection moves it to the next sibling */
    notes_clear();
    CHECK(SendMessageW(tv, TVM_DELETEITEM, 0, (LPARAM)bravo));
    CHECK(g_nnotes == 3 && g_notes[0].code == TVN_DELETEITEMW && g_notes[0].old_item == bravo);
    CHECK(g_notes[1].code == TVN_SELCHANGINGW && g_notes[2].code == TVN_SELCHANGEDW && g_notes[2].new_item == charlie && g_notes[2].old_item == NULL);
    CHECK(next_item(tv, NULL, TVGN_CARET) == charlie);
    CHECK(SendMessageW(tv, TVM_GETCOUNT, 0, 0) == 6);
    notes_clear();
    CHECK(SendMessageW(tv, TVM_DELETEITEM, 0, (LPARAM)alpha));  /* children go first */
    CHECK(g_nnotes == 4 && g_notes[0].old_item == a1x && g_notes[3].old_item == alpha);
    CHECK(SendMessageW(tv, TVM_GETCOUNT, 0, 0) == 2);
    CHECK(!SendMessageW(tv, TVM_DELETEITEM, 0, (LPARAM)alpha));  /* gone */

    /* subclassing */
    WNDPROC orig = (WNDPROC)GetWindowLongPtrW(tv, GWLP_WNDPROC);
    CHECK(SetWindowSubclass(tv, SubProc1, 7, 0x1230));
    CHECK(SetWindowSubclass(tv, SubProc2, 8, 0));
    CHECK((WNDPROC)GetWindowLongPtrW(tv, GWLP_WNDPROC) != orig);
    g_nsub_order = 0;
    CHECK(SendMessageW(tv, TVM_GETCOUNT, 0, 0) == 2);
    CHECK(g_nsub_order == 2 && g_sub_order[0] == 2 && g_sub_order[1] == 1);
    CHECK(SendMessageW(tv, WM_APP + 5, 0, 0) == 0x1237);
    DWORD_PTR ref = 0;
    CHECK(GetWindowSubclass(tv, SubProc1, 7, &ref) && ref == 0x1230);
    CHECK(!GetWindowSubclass(tv, SubProc1, 9, &ref));
    CHECK(SetWindowSubclass(tv, SubProc1, 7, 0x1240));           /* same pair: new data */
    CHECK(SendMessageW(tv, WM_APP + 5, 0, 0) == 0x1247);
    CHECK(RemoveWindowSubclass(tv, SubProc2, 8));
    CHECK(!RemoveWindowSubclass(tv, SubProc2, 8));
    g_nsub_order = 0;
    SendMessageW(tv, TVM_GETCOUNT, 0, 0);
    CHECK(g_nsub_order == 1 && g_sub_order[0] == 1);
    CHECK(RemoveWindowSubclass(tv, SubProc1, 7));
    CHECK((WNDPROC)GetWindowLongPtrW(tv, GWLP_WNDPROC) == orig);

    /* destroying the tree deletes the remaining items with notifications */
    notes_clear();
    DestroyWindow(tv);
    CHECK(note_count(TVN_DELETEITEMW) == 2);
}

/* An ANSI parent gets the A notifications; CCM_SETUNICODEFORMAT and NF_REQUERY switch. */
static void test_tree_ansi(HINSTANCE hinst) {
    WNDCLASSA wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = ParentProcA;
    wc.hInstance = hinst;
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = "ComctlAnsiParent";
    CHECK(RegisterClassA(&wc));
    HWND parent = CreateWindowExA(0, "ComctlAnsiParent", "Ansi", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 50, 50, 300, 200, NULL, NULL, hinst, NULL);
    CHECK(parent != NULL);
    HWND tv = CreateWindowExA(0, "SysTreeView32", "", WS_CHILD | WS_VISIBLE, 0, 0, 150, 150, parent, (HMENU)5, hinst, NULL);
    CHECK(tv != NULL);
    if (!parent || !tv) return;
    TVINSERTSTRUCTA is;
    memset(&is, 0, sizeof(is));
    is.hParent = TVI_ROOT; is.hInsertAfter = TVI_LAST;
    is.item.mask = TVIF_TEXT | TVIF_PARAM; is.item.pszText = (char *)"Ansi"; is.item.lParam = 9;
    HTREEITEM a = (HTREEITEM)SendMessageA(tv, TVM_INSERTITEMA, 0, (LPARAM)&is);
    is.item.pszText = (char *)"Second";
    HTREEITEM b = (HTREEITEM)SendMessageA(tv, TVM_INSERTITEMA, 0, (LPARAM)&is);
    CHECK(a && b);
    CHECK(SendMessageA(tv, CCM_GETUNICODEFORMAT, 0, 0) == 0);
    notes_clear();
    g_expect_text_a = "Ansi";
    SendMessageA(tv, TVM_SELECTITEM, TVGN_CARET, (LPARAM)a);
    CHECK(g_nnotes == 2 && g_notes[0].code == TVN_SELCHANGINGA && g_notes[1].code == TVN_SELCHANGEDA);
    CHECK(g_notes[1].new_item == a && g_notes[1].new_param == 9 && g_notes[1].text_ok == 1);
    char buf[16];
    TVITEMA it;
    memset(&it, 0, sizeof(it));
    it.mask = TVIF_TEXT; it.hItem = a; it.pszText = buf; it.cchTextMax = 16;
    CHECK(SendMessageA(tv, TVM_GETITEMA, 0, (LPARAM)&it) && str_eq(buf, "Ansi"));
    /* CCM_SETUNICODEFORMAT: W notifications from now on */
    CHECK(SendMessageA(tv, CCM_SETUNICODEFORMAT, TRUE, 0) == 0);
    notes_clear();
    SendMessageA(tv, TVM_SELECTITEM, TVGN_CARET, (LPARAM)b);
    CHECK(g_nnotes == 2 && g_notes[0].code == TVN_SELCHANGINGW && g_notes[1].code == TVN_SELCHANGEDW);
    /* NF_REQUERY asks the parent again, which answers NFR_ANSI */
    CHECK(SendMessageA(tv, WM_NOTIFYFORMAT, (WPARAM)parent, NF_REQUERY) == NFR_ANSI);
    notes_clear();
    SendMessageA(tv, TVM_SELECTITEM, TVGN_CARET, (LPARAM)a);
    CHECK(g_nnotes == 2 && g_notes[0].code == TVN_SELCHANGINGA);
    DestroyWindow(tv);

    /* subclassing an ANSI window: the original procedure still gets ANSI text */
    CHECK(SetWindowSubclass(parent, SubProc1, 1, 0));
    char title[16];
    CHECK(GetWindowTextA(parent, title, 16) == 4 && str_eq(title, "Ansi"));
    CHECK(SetWindowTextA(parent, "Renamed"));
    WCHAR wtitle[16];
    CHECK(GetWindowTextW(parent, wtitle, 16) == 7 && wcs_eq(wtitle, L"Renamed"));
    CHECK(RemoveWindowSubclass(parent, SubProc1, 1));
    CHECK((WNDPROC)GetWindowLongPtrA(parent, GWLP_WNDPROC) == ParentProcA);
    DestroyWindow(parent);
}

/* A 32-bit top-down DIB section of w x h filled from `px` (0x00RRGGBB, alpha in the top byte). */
static HBITMAP make_dib(int w, int h, const DWORD *px) {
    BITMAPINFO bi;
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    void *bits = NULL;
    HBITMAP b = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (b && bits) memcpy(bits, px, (size_t)w * h * 4);
    return b;
}

/* A mask color in COLORREF order, a mask bitmap wider than the image, the source offset of
   ImageList_DrawIndirect, and the alpha of an icon taken from a 32-bit list. */
static void test_imagelist_edges(void) {
    HDC mdc = CreateCompatibleDC(NULL);
    static const DWORD white[16 * 16] = {0};
    HBITMAP canvas = make_dib(16, 16, white);
    HGDIOBJ old = SelectObject(mdc, canvas);

    DWORD rb[16 * 16];
    for (int i = 0; i < 16 * 16; i++) rb[i] = (i % 16) < 8 ? 0x00FF0000u : 0x000000FFu; /* red, then blue */
    HBITMAP b1 = make_dib(16, 16, rb);
    HIMAGELIST il = ImageList_Create(16, 16, ILC_COLOR32 | ILC_MASK, 1, 1);
    CHECK(ImageList_AddMasked(il, b1, RGB(255, 0, 0)) == 0);
    PatBlt(mdc, 0, 0, 16, 16, WHITENESS);
    CHECK(ImageList_Draw(il, 0, mdc, 0, 0, ILD_TRANSPARENT));
    CHECK(GetPixel(mdc, 2, 2) == RGB(255, 255, 255) && GetPixel(mdc, 12, 2) == RGB(0, 0, 255));
    ImageList_Destroy(il);

    static const DWORD green[4] = { 0x0000FF00u, 0x0000FF00u, 0x0000FF00u, 0x0000FF00u };
    static const DWORD wide_mask[6] = { 0, 0, 0x00FFFFFFu, 0, 0, 0 }; /* 3 x 2: only the column outside the image is set */
    HBITMAP img = make_dib(2, 2, green), msk = make_dib(3, 2, wide_mask);
    il = ImageList_Create(2, 2, ILC_COLOR32 | ILC_MASK, 1, 1);
    CHECK(ImageList_Add(il, img, msk) == 0);
    PatBlt(mdc, 0, 0, 16, 16, WHITENESS);
    CHECK(ImageList_Draw(il, 0, mdc, 0, 0, ILD_TRANSPARENT));
    CHECK(GetPixel(mdc, 0, 1) == RGB(0, 255, 0));
    ImageList_Destroy(il);

    static const DWORD two[4] = { 0x00FF0000u, 0x000000FFu, 0x00FF0000u, 0x000000FFu }; /* red, blue */
    HBITMAP b2 = make_dib(2, 2, two);
    il = ImageList_Create(2, 2, ILC_COLOR32, 1, 1);
    CHECK(ImageList_Add(il, b2, NULL) == 0);
    IMAGELISTDRAWPARAMS dp;
    memset(&dp, 0, sizeof(dp));
    dp.cbSize = sizeof(dp); dp.himl = il; dp.i = 0; dp.hdcDst = mdc; dp.x = 5; dp.y = 5; dp.cx = 1; dp.cy = 1; dp.xBitmap = 1;
    dp.rgbBk = CLR_NONE; dp.rgbFg = CLR_DEFAULT; dp.fStyle = ILD_NORMAL;
    PatBlt(mdc, 0, 0, 16, 16, WHITENESS);
    CHECK(ImageList_DrawIndirect(&dp));
    CHECK(GetPixel(mdc, 5, 5) == RGB(0, 0, 255) && GetPixel(mdc, 6, 5) == RGB(255, 255, 255));
    ImageList_Destroy(il);

    static const DWORD alpha[4] = { 0x00FF0000u, 0xFF0000FFu, 0xFF0000FFu, 0xFF0000FFu }; /* a clear pixel, then opaque blue */
    HBITMAP b3 = make_dib(2, 2, alpha);
    il = ImageList_Create(2, 2, ILC_COLOR32, 1, 1);
    CHECK(ImageList_Add(il, b3, NULL) == 0);
    HICON icon = ImageList_GetIcon(il, 0, ILD_NORMAL);
    CHECK(icon != NULL);
    PatBlt(mdc, 0, 0, 16, 16, WHITENESS);
    CHECK(icon && DrawIconEx(mdc, 0, 0, icon, 2, 2, 0, NULL, DI_NORMAL));
    CHECK(GetPixel(mdc, 0, 0) == RGB(255, 255, 255) && GetPixel(mdc, 1, 0) == RGB(0, 0, 255));
    if (icon) DestroyIcon(icon);
    ImageList_Destroy(il);

    SelectObject(mdc, old);
    DeleteObject(canvas); DeleteObject(b1); DeleteObject(img); DeleteObject(msk); DeleteObject(b2); DeleteObject(b3);
    DeleteDC(mdc);
}

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    HINSTANCE hinst = GetModuleHandleW(NULL);
    test_init();
    test_imagelist();
    test_imagelist_edges();

    WNDCLASSW wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = ParentProcW;
    wc.hInstance = hinst;
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"ComctlParent";
    CHECK(RegisterClassW(&wc));
    HWND parent = CreateWindowExW(0, L"ComctlParent", L"comctl32", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 100, 100, 480, 360, NULL, NULL, hinst, NULL);
    CHECK(parent != NULL);
    if (parent) {
        CHECK(SendMessageW(parent, WM_NOTIFYFORMAT, (WPARAM)parent, NF_QUERY) == NFR_UNICODE);
        test_tree(parent);
        test_tree_delete_notify(parent);
        DestroyWindow(parent);
    }
    test_tree_ansi(hinst);

    put(g_fails ? "gui_comctl=fail\n" : "gui_comctl=ok\n");
    ExitProcess(g_fails ? 1 : 0);
}
