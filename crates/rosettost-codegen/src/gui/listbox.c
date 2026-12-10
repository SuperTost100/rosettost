/* ============================ LISTBOX, COMBOBOX and ComboLBox ============================ */

#define LBS_NOTIFY 0x1u
#define LBS_SORT 0x2u
#define LBS_NOREDRAW 0x4u
#define LBS_MULTIPLESEL 0x8u
#define LBS_OWNERDRAWFIXED 0x10u
#define LBS_OWNERDRAWVARIABLE 0x20u
#define LBS_HASSTRINGS 0x40u
#define LBS_USETABSTOPS 0x80u
#define LBS_NOINTEGRALHEIGHT 0x100u
#define LBS_MULTICOLUMN 0x200u
#define LBS_WANTKEYBOARDINPUT 0x400u
#define LBS_EXTENDEDSEL 0x800u
#define LBS_DISABLENOSCROLL 0x1000u
#define LBS_NODATA 0x2000u
#define LBS_NOSEL 0x4000u
#define LBS_COMBOBOX 0x8000u
#define LB_OKAY 0
#define LB_ERR ((uint64_t)(int64_t)-1)
#define LB_ERRSPACE ((uint64_t)(int64_t)-2)
#define LBN_ERRSPACE ((uint16_t)-2)
#define LBN_SELCHANGE 1
#define LBN_DBLCLK 2
#define LBN_SELCANCEL 3
#define LBN_SETFOCUS 4
#define LBN_KILLFOCUS 5

#define CBS_SIMPLE 0x1u
#define CBS_DROPDOWN 0x2u
#define CBS_DROPDOWNLIST 0x3u
#define CBS_OWNERDRAWFIXED 0x10u
#define CBS_OWNERDRAWVARIABLE 0x20u
#define CBS_AUTOHSCROLL 0x40u
#define CBS_OEMCONVERT 0x80u
#define CBS_SORT 0x100u
#define CBS_HASSTRINGS 0x200u
#define CBS_NOINTEGRALHEIGHT 0x400u
#define CBS_DISABLENOSCROLL 0x800u
#define CBS_UPPERCASE 0x2000u
#define CBS_LOWERCASE 0x4000u
#define CBN_ERRSPACE ((uint16_t)-1)
#define CBN_SELCHANGE 1
#define CBN_DBLCLK 2
#define CBN_SETFOCUS 3
#define CBN_KILLFOCUS 4
#define CBN_EDITCHANGE 5
#define CBN_EDITUPDATE 6
#define CBN_DROPDOWN 7
#define CBN_CLOSEUP 8
#define CBN_SELENDOK 9
#define CBN_SELENDCANCEL 10

typedef struct { uint16_t *text; uint64_t data; bool sel; int height; } RtLbItem;
typedef struct {
    RtLbItem *items; int n, cap;
    int cur;          /* the selection (single) / the caret (multiple) */
    int anchor;
    int top;
    int item_h;
    int tabs[32]; int ntabs;
    bool has_focus, tracking;
    uint64_t combo;   /* the COMBOBOX that owns this list, or 0 */
    int hext;
    int col_w;
} RtListbox;

static bool rt_lb_owner(RtWnd *w) { return (w->style & (LBS_OWNERDRAWFIXED | LBS_OWNERDRAWVARIABLE)) != 0; }
static bool rt_lb_strings(RtWnd *w) { return !rt_lb_owner(w) || (w->style & LBS_HASSTRINGS); }
static bool rt_lb_multi(RtWnd *w) { return (w->style & (LBS_MULTIPLESEL | LBS_EXTENDEDSEL)) != 0; }
static int rt_lb_visible(RtWnd *w, RtListbox *b) { return RT_MAX(1, (w->cr.b - w->cr.t) / RT_MAX(1, b->item_h)); }

static int rt_lb_cmp(RtWnd *w, RtListbox *b, int ai, const uint16_t *s, uint64_t data) {
    const RtLbItem *a = &b->items[ai];
    if (rt_lb_strings(w)) return rt_wcsicmp16(a->text ? a->text : (const uint16_t *)u"", s ? s : (const uint16_t *)u"");
    /* sorted owner-drawn items without strings: WM_COMPAREITEM */
    uint8_t cis[56]; memset(cis, 0, sizeof(cis)); /* COMPAREITEMSTRUCT */
    RtWnd *owner = b->combo ? rt_wnd(b->combo) : w;
    if (!owner) return 0;
    uint32_t type = b->combo ? ODT_COMBOBOX : ODT_LISTBOX, id = (uint32_t)owner->id;
    memcpy(cis, &type, 4); memcpy(cis + 4, &id, 4); memcpy(cis + 8, &owner->hwnd, 8);
    uint32_t i1 = (uint32_t)ai; memcpy(cis + 16, &i1, 4); memcpy(cis + 24, &a->data, 8);
    uint32_t i2 = (uint32_t)-1; memcpy(cis + 32, &i2, 4); memcpy(cis + 40, &data, 8);
    return (int)(int64_t)rt_msg_send(owner->parent, WM_COMPAREITEM, id, (uint64_t)(uintptr_t)cis, true);
}

static int rt_lb_measure(RtWnd *w, RtListbox *b, int index, uint64_t data) {
    if (!(w->style & (LBS_OWNERDRAWFIXED | LBS_OWNERDRAWVARIABLE))) return b->item_h;
    /* MEASUREITEMSTRUCT: CtlType, CtlID, itemID, itemWidth, itemHeight, itemData */
    uint8_t mis[32]; memset(mis, 0, sizeof(mis));
    uint32_t type = b->combo ? ODT_COMBOBOX : ODT_LISTBOX;
    RtWnd *owner = b->combo ? rt_wnd(b->combo) : w;
    uint32_t id = owner ? (uint32_t)owner->id : 0, item = (uint32_t)index, h = (uint32_t)b->item_h, wd = (uint32_t)(w->cr.r - w->cr.l);
    memcpy(mis, &type, 4); memcpy(mis + 4, &id, 4); memcpy(mis + 8, &item, 4); memcpy(mis + 12, &wd, 4); memcpy(mis + 16, &h, 4); memcpy(mis + 24, &data, 8);
    if (owner && rt_wnd_is_child(owner)) rt_msg_send(owner->parent, WM_MEASUREITEM, id, (uint64_t)(uintptr_t)mis, true);
    memcpy(&h, mis + 16, 4);
    return (int)RT_MAX(1u, h);
}

/* Whether window `hwnd` still has the list `b`: a callback into the application (a comparison,
   a measurement, a notification) may have destroyed it. */
static bool rt_lb_alive(uint64_t hwnd, RtListbox *b) { RtWnd *w = rt_wnd(hwnd); return w && w->ctl == b; }

/* Returns the row, -2 without memory, or -3 when a comparison or measurement destroyed the list. */
static int rt_lb_insert(RtWnd *w, RtListbox *b, int at, const uint16_t *s, uint64_t data, bool add) {
    uint64_t hwnd = w->hwnd;
    if (b->n == b->cap) {
        b->cap = b->cap ? b->cap * 2 : 16;
        RtLbItem *ni = (RtLbItem *)realloc(b->items, sizeof(RtLbItem) * (size_t)b->cap);
        if (!ni) return -2;
        b->items = ni;
    }
    bool sort = add && (w->style & LBS_SORT); /* LB_INSERTSTRING keeps its index in a sorted list */
    if (sort) {
        at = b->n;
        for (int i = 0; i < b->n; i++) {
            int c = rt_lb_cmp(w, b, i, s, data);
            if (!rt_lb_alive(hwnd, b)) return -3;
            if (c > 0) { at = i; break; }
        }
    } else if (at < 0 || at > b->n) at = b->n;
    memmove(b->items + at + 1, b->items + at, sizeof(RtLbItem) * (size_t)(b->n - at));
    RtLbItem *it = &b->items[at];
    memset(it, 0, sizeof(*it));
    if (rt_lb_strings(w)) it->text = rt_gui_wdup(s ? s : (const uint16_t *)u"", -1);
    else it->data = data;
    b->n++;
    if (b->cur >= at && b->cur >= 0 && b->n > 1) b->cur++;
    if (b->anchor >= at && b->n > 1) b->anchor++;
    if ((w->style & LBS_OWNERDRAWVARIABLE)) { int h = rt_lb_measure(w, b, at, it->data); if (!rt_lb_alive(hwnd, b)) return -3; b->items[at].height = h; }
    return at;
}
static void rt_lb_delete_item(RtWnd *w, RtListbox *b, int i) {
    if (i < 0 || i >= b->n) return;
    if (rt_lb_owner(w) && rt_wnd_is_child(w)) {
        /* WM_DELETEITEM: DELETEITEMSTRUCT CtlType, CtlID, itemID, hwndItem, itemData */
        uint8_t dis[32]; memset(dis, 0, sizeof(dis));
        uint32_t type = b->combo ? ODT_COMBOBOX : ODT_LISTBOX;
        RtWnd *owner = b->combo ? rt_wnd(b->combo) : w;
        uint32_t id = owner ? (uint32_t)owner->id : 0, item = (uint32_t)i;
        memcpy(dis, &type, 4); memcpy(dis + 4, &id, 4); memcpy(dis + 8, &item, 4); memcpy(dis + 16, &w->hwnd, 8); memcpy(dis + 24, &b->items[i].data, 8);
        if (owner) rt_msg_send(owner->parent, WM_DELETEITEM, id, (uint64_t)(uintptr_t)dis, true);
    }
    free(b->items[i].text);
    memmove(b->items + i, b->items + i + 1, sizeof(RtLbItem) * (size_t)(b->n - i - 1));
    b->n--;
    if (b->cur == i) b->cur = rt_lb_multi(w) ? RT_MIN(i, b->n - 1) : -1;
    else if (b->cur > i) b->cur--;
    if (b->anchor > i || b->anchor >= b->n) b->anchor = RT_MAX(0, b->anchor - 1);
}

static void rt_lb_update_scroll(RtWnd *w, RtListbox *b) {
    if (!(w->style & WS_VSCROLL)) return;
    uint8_t si[28] = { 0 }; uint32_t m = SIF_RANGE | SIF_PAGE | SIF_POS | ((w->style & LBS_DISABLENOSCROLL) ? SIF_DISABLENOSCROLL : 0);
    int32_t mn = 0, mx = b->n - 1, pos = b->top; uint32_t page = (uint32_t)rt_lb_visible(w, b);
    if (mx < 0) mx = 0;
    memcpy(si + 4, &m, 4); memcpy(si + 8, &mn, 4); memcpy(si + 12, &mx, 4); memcpy(si + 16, &page, 4); memcpy(si + 20, &pos, 4);
    RtScroll *s = &w->sb[SB_VERT];
    s->min = mn; s->max = mx; s->page = (int)page; s->pos = pos;
    if (s->page > s->max - s->min + 1) s->page = s->max - s->min + 1;
    s->disabled = b->n <= (int)page;
    rt_wnd_redraw_frame(w);
}
static int rt_lb_item_top(RtWnd *w, RtListbox *b, int i) {
    if (!(w->style & LBS_OWNERDRAWVARIABLE)) return (i - b->top) * b->item_h;
    int y = 0;
    if (i >= b->top) for (int k = b->top; k < i; k++) y += b->items[k].height;
    else for (int k = i; k < b->top; k++) y -= b->items[k].height;
    return y;
}
static int rt_lb_item_height(RtWnd *w, RtListbox *b, int i) { return (w->style & LBS_OWNERDRAWVARIABLE) && i >= 0 && i < b->n ? b->items[i].height : b->item_h; }
static void rt_lb_ensure_visible(RtWnd *w, RtListbox *b, int i) {
    if (i < 0 || i >= b->n) return;
    int vis = rt_lb_visible(w, b);
    int old = b->top;
    if (i < b->top) b->top = i;
    else if (i >= b->top + vis) b->top = i - vis + 1;
    if (b->top != old) { rt_wnd_invalidate(w, NULL, true, false); rt_lb_update_scroll(w, b); }
}

static void rt_lb_paint(RtWnd *w, RtListbox *b, uint64_t hdc) {
    RtRect c = rt_rect(0, 0, w->cr.r - w->cr.l, w->cr.b - w->cr.t);
    uint64_t of = rt_gdi_select(hdc, rt_ctl_font(b->combo && rt_wnd(b->combo) ? rt_wnd(b->combo) : w));
    uint64_t br = rt_ctl_color(b->combo && rt_wnd(b->combo) ? rt_wnd(b->combo) : w, hdc, WM_CTLCOLORLISTBOX);
    rt_gdi_fill_rect(hdc, c, br);
    uint32_t tc = rt_hdc_text_color(hdc, 0); rt_hdc_text_color(hdc, tc);
    uint32_t bk = rt_hdc_bk_color(hdc, 0); rt_hdc_bk_color(hdc, bk);
    bool disabled = (w->style & WS_DISABLED) != 0;
    for (int i = b->top; i < b->n; i++) {
        int y = rt_lb_item_top(w, b, i);
        if (y >= c.b) break;
        int h = rt_lb_item_height(w, b, i);
        RtRect ir = rt_rect(0, y, c.r, y + h);
        bool sel = rt_lb_multi(w) ? b->items[i].sel : (i == b->cur);
        bool focus = b->has_focus && i == b->cur && !rt_ui_hide_focus(w);
        if (rt_lb_owner(w)) {
            uint32_t st = (sel ? ODS_SELECTED : 0) | (focus ? ODS_FOCUS : 0) | (disabled ? ODS_DISABLED : 0);
            RtWnd *owner = b->combo ? rt_wnd(b->combo) : w;
            uint8_t dis[64]; memset(dis, 0, sizeof(dis));
            uint32_t type = b->combo ? ODT_COMBOBOX : ODT_LISTBOX, id = owner ? (uint32_t)owner->id : 0, item = (uint32_t)i, act = ODA_DRAWENTIRE;
            memcpy(dis, &type, 4); memcpy(dis + 4, &id, 4); memcpy(dis + 8, &item, 4); memcpy(dis + 12, &act, 4); memcpy(dis + 16, &st, 4);
            memcpy(dis + 24, &w->hwnd, 8); memcpy(dis + 32, &hdc, 8); rt_rect_write(dis + 40, ir); memcpy(dis + 56, &b->items[i].data, 8);
            if (owner && rt_wnd_is_child(owner)) rt_msg_send(owner->parent, WM_DRAWITEM, id, (uint64_t)(uintptr_t)dis, true);
            continue;
        }
        if (sel) rt_hdc_fill_color(hdc, ir, rt_sys_color(13));
        rt_hdc_text_color(hdc, disabled ? rt_sys_color(17) : sel ? rt_sys_color(14) : tc);
        rt_hdc_bk_mode(hdc, 1);
        RtRect tr = rt_rect(ir.l + 2, ir.t, ir.r - 2, ir.b);
        rt_gdi_draw_text(hdc, b->items[i].text, -1, &tr, RT_DT_SINGLELINE | RT_DT_VCENTER | RT_DT_NOPREFIX | ((w->style & LBS_USETABSTOPS) ? RT_DT_EXPANDTABS : 0), 0);
        if (focus) {
            for (int x = ir.l; x < ir.r; x += 2) { rt_gdi_invert_rect(hdc, rt_rect(x, ir.t, x + 1, ir.t + 1)); rt_gdi_invert_rect(hdc, rt_rect(x, ir.b - 1, x + 1, ir.b)); }
            for (int yy = ir.t + 2; yy < ir.b - 1; yy += 2) { rt_gdi_invert_rect(hdc, rt_rect(ir.l, yy, ir.l + 1, yy + 1)); rt_gdi_invert_rect(hdc, rt_rect(ir.r - 1, yy, ir.r, yy + 1)); }
        }
    }
    rt_hdc_text_color(hdc, tc); rt_hdc_bk_color(hdc, bk);
    rt_gdi_select(hdc, of);
}

static int rt_lb_hit(RtWnd *w, RtListbox *b, int y) {
    if (y < 0) return b->top > 0 ? b->top - 1 : 0;
    int acc = 0;
    for (int i = b->top; i < b->n; i++) {
        int h = rt_lb_item_height(w, b, i);
        if (y < acc + h) return i;
        acc += h;
    }
    return b->n - 1;
}

static void rt_lb_notify(RtWnd *w, RtListbox *b, uint16_t code) {
    if (b->combo) {
        RtWnd *cw = rt_wnd(b->combo);
        if (cw) rt_msg_send(b->combo, 0x7FFF0000u | code, 0, 0, true); /* private message to the combobox */
        return;
    }
    if (w->style & LBS_NOTIFY) rt_ctl_notify(w, code);
}

/* Select item `i` the way a click with the given keys would. The notification comes last: its
   handler may destroy the list. */
static void rt_lb_select(RtWnd *w, RtListbox *b, int i, bool shift, bool ctrl, bool notify) {
    if (i < 0 || i >= b->n || (w->style & LBS_NOSEL)) return;
    bool changed = true;
    if (!rt_lb_multi(w)) {
        changed = b->cur != i || b->combo; /* a combo hears of every click */
        if (b->cur != i) { b->cur = i; rt_wnd_invalidate(w, NULL, false, false); }
    } else if (w->style & LBS_MULTIPLESEL) {
        b->items[i].sel = !b->items[i].sel; b->cur = i;
        rt_wnd_invalidate(w, NULL, false, false);
    } else { /* LBS_EXTENDEDSEL */
        if (shift) {
            int an = b->anchor >= 0 && b->anchor < b->n ? b->anchor : i;
            int a = RT_MIN(an, i), z = RT_MAX(an, i);
            if (!ctrl) for (int k = 0; k < b->n; k++) b->items[k].sel = false;
            for (int k = a; k <= z; k++) b->items[k].sel = true;
        } else if (ctrl) { b->items[i].sel = !b->items[i].sel; b->anchor = i; }
        else { for (int k = 0; k < b->n; k++) b->items[k].sel = (k == i); b->anchor = i; }
        b->cur = i;
        rt_wnd_invalidate(w, NULL, false, false);
    }
    rt_lb_ensure_visible(w, b, i);
    if (notify && changed) rt_lb_notify(w, b, LBN_SELCHANGE);
}

static uint64_t rt_lb_find(RtWnd *w, RtListbox *b, int start, const uint16_t *s, uint64_t data, bool exact) {
    if (b->n == 0) return LB_ERR;
    uint64_t hwnd = w->hwnd;
    size_t sl = s && rt_lb_strings(w) ? rt_wcslen16(s) : 0; /* without strings, lParam is item data */
    for (int k = 1; k <= b->n; k++) {
        int i = (start + k) % b->n;
        if (start < 0 || start >= b->n) i = k - 1;
        RtLbItem *it = &b->items[i];
        if (!rt_lb_strings(w)) {
            bool eq = exact && (w->style & LBS_SORT) ? rt_lb_cmp(w, b, i, NULL, data) == 0 : it->data == data;
            if (eq) return (uint64_t)i;
            if (!rt_lb_alive(hwnd, b)) return LB_ERR; /* the comparison destroyed the list */
            continue;
        }
        if (!it->text) continue;
        if (exact) { if (rt_wcsicmp16(it->text, s) == 0) return (uint64_t)i; }
        else {
            bool pre = rt_wcslen16(it->text) >= sl;
            for (size_t c = 0; pre && c < sl; c++) {
                uint16_t x = it->text[c], y = s[c];
                if (x >= 'a' && x <= 'z') x -= 32;
                if (y >= 'a' && y <= 'z') y -= 32;
                if (x != y) pre = false;
            }
            if (pre) return (uint64_t)i;
        }
    }
    return LB_ERR;
}

RT_BUILTIN_WNDPROC(rt_listbox_proc)
static uint64_t rt_listbox_proc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) return 0;
    RtListbox *b = (RtListbox *)w->ctl;
    if (!b && msg != WM_NCCREATE) return rt_def_window_proc(hwnd, msg, wp, lp, true);
    switch (msg) {
    case WM_NCCREATE: {
        b = (RtListbox *)rt_gui_xalloc(sizeof(RtListbox));
        b->cur = -1;
        w->ctl = b; w->ctl_free = NULL;
        if (w->style & LBS_COMBOBOX) b->combo = w->parent;
        uint64_t r = rt_def_window_proc(hwnd, msg, wp, lp, true);
        w = rt_wnd(hwnd);
        uint64_t hdc = rt_wnd_get_dc(hwnd, false, NULL, false);
        if (hdc) { rt_gdi_select(hdc, rt_ctl_font(w)); b->item_h = rt_hdc_font_height(hdc); rt_wnd_release_dc(hwnd, hdc); }
        if (b->item_h <= 0) b->item_h = 16;
        if (w && (w->style & LBS_OWNERDRAWFIXED)) b->item_h = rt_lb_measure(w, b, 0, 0); /* once, as on Windows */
        return r;
    }
    case WM_NCDESTROY:
        for (int i = b->n - 1; i >= 0; i--) rt_lb_delete_item(w, b, i);
        free(b->items); free(b);
        w->ctl = NULL;
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    case WM_PAINT: {
        uint8_t ps[72];
        uint64_t hdc = wp ? wp : rt_wnd_begin_paint(hwnd, ps);
        if (hdc) { rt_lb_paint(w, b, hdc); if (!wp) rt_wnd_end_paint(hwnd, ps); }
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: rt_lb_update_scroll(w, b); return 0;
    case WM_SETFONT: {
        w->font = wp;
        if (!(w->style & (LBS_OWNERDRAWFIXED | LBS_OWNERDRAWVARIABLE))) b->item_h = rt_font_handle_height(wp ? wp : rt_gdi_stock(13));
        if (lp) rt_wnd_invalidate(w, NULL, true, false);
        rt_lb_update_scroll(w, b);
        return 0;
    }
    case WM_GETFONT: return w->font;
    case WM_GETDLGCODE: return DLGC_WANTARROWS | DLGC_WANTCHARS;
    case WM_SETFOCUS: b->has_focus = true; rt_wnd_invalidate(w, NULL, false, false); rt_lb_notify(w, b, LBN_SETFOCUS); return 0;
    case WM_KILLFOCUS: b->has_focus = false; rt_wnd_invalidate(w, NULL, false, false); rt_lb_notify(w, b, LBN_KILLFOCUS); return 0;
    case WM_ENABLE: rt_wnd_invalidate(w, NULL, true, false); return 0;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: {
        if (!b->has_focus && !b->combo) rt_wnd_set_focus(hwnd);
        w = rt_wnd(hwnd); if (!w) return 0;
        int y = RT_GET_Y_LPARAM(lp);
        if (b->n == 0) return 0;
        int i = rt_lb_hit(w, b, y);
        if (msg == WM_LBUTTONDBLCLK) { if (!b->combo) rt_lb_notify(w, b, LBN_DBLCLK); return 0; }
        rt_lb_select(w, b, i, (wp & 0x4u) != 0, (wp & 0x8u) != 0, true); /* a dropped combo waits for the close */
        if (!rt_lb_alive(hwnd, b)) return 0;
        b->tracking = true;
        rt_wnd_set_capture(hwnd);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (b->tracking && !rt_lb_multi(w) && b->n && !(w->style & LBS_NOSEL)) {
            int i = rt_lb_hit(w, b, RT_GET_Y_LPARAM(lp));
            if (i != b->cur) { b->cur = i; rt_wnd_invalidate(w, NULL, false, false); rt_lb_ensure_visible(w, b, i); rt_lb_notify(w, b, LBN_SELCHANGE); }
        } else if (b->combo && b->n) {
            /* a dropped list follows the mouse */
            int y = RT_GET_Y_LPARAM(lp), x = RT_GET_X_LPARAM(lp);
            if (x >= 0 && y >= 0 && x < w->cr.r - w->cr.l && y < w->cr.b - w->cr.t) {
                int i = rt_lb_hit(w, b, y);
                if (i != b->cur) { b->cur = i; rt_wnd_invalidate(w, NULL, false, false); }
            }
        }
        return 0;
    case WM_LBUTTONUP:
        if (b->tracking) { b->tracking = false; if (g_capture == hwnd && !b->combo) rt_wnd_set_capture(0); }
        if (b->combo) {
            int x = RT_GET_X_LPARAM(lp), y = RT_GET_Y_LPARAM(lp);
            bool inside = x >= 0 && y >= 0 && x < w->cr.r - w->cr.l && y < w->cr.b - w->cr.t;
            rt_msg_send(b->combo, 0x7FFF1000u, inside ? 1 : 0, 0, true); /* close the dropdown */
            if (g_capture == hwnd) rt_wnd_set_capture(0); /* CBS_SIMPLE: nothing to close */
        }
        return 0;
    case WM_CAPTURECHANGED: b->tracking = false; if (b->combo && lp != hwnd) rt_msg_send(b->combo, 0x7FFF1000u, 0, 0, true); return 0;
    case WM_MOUSEWHEEL: {
        int d = (int16_t)RT_HIWORD(wp);
        int nt = RT_MAX(0, RT_MIN(b->top - d / 40 - (d > 0 && d < 40 ? 1 : 0) + (d < 0 && d > -40 ? 1 : 0), b->n - rt_lb_visible(w, b)));
        if (nt < 0) nt = 0;
        if (nt != b->top) { b->top = nt; rt_wnd_invalidate(w, NULL, true, false); rt_lb_update_scroll(w, b); }
        return 0;
    }
    case WM_VSCROLL: {
        int code = RT_LOWORD(wp), vis = rt_lb_visible(w, b), nt = b->top;
        switch (code) { case 0: nt--; break; case 1: nt++; break; case 2: nt -= vis; break; case 3: nt += vis; break; case 4: case 5: nt = RT_HIWORD(wp); break; case 6: nt = 0; break; case 7: nt = b->n; break; default: return 0; }
        nt = RT_MAX(0, RT_MIN(nt, b->n - vis));
        if (nt < 0) nt = 0;
        if (nt != b->top) { b->top = nt; rt_wnd_invalidate(w, NULL, true, false); rt_lb_update_scroll(w, b); }
        return 0;
    }
    case WM_KEYDOWN: {
        if ((w->style & LBS_WANTKEYBOARDINPUT) && rt_wnd_is_child(w)) {
            int64_t r = (int64_t)rt_msg_send(w->parent, WM_VKEYTOITEM, RT_MAKELONG(wp, b->cur), hwnd, true);
            if (r == -2) return 0;
            if (r >= 0) { rt_lb_select(w, b, (int)r, false, false, true); return 0; }
        }
        int i = b->cur, vis = rt_lb_visible(w, b);
        switch (wp) {
        case 0x26: i--; break; case 0x28: i++; break; case 0x21: i -= vis - 1; break; case 0x22: i += vis - 1; break;
        case 0x24: i = 0; break; case 0x23: i = b->n - 1; break;
        case 0x20: if (w->style & LBS_MULTIPLESEL) { if (b->cur >= 0) rt_lb_select(w, b, b->cur, false, false, true); } return 0;
        default: return 0;
        }
        if (b->n == 0) return 0;
        i = RT_MAX(0, RT_MIN(i, b->n - 1));
        if (w->style & LBS_MULTIPLESEL) { b->cur = i; rt_lb_ensure_visible(w, b, i); rt_wnd_invalidate(w, NULL, false, false); }
        else rt_lb_select(w, b, i, (rt_key_state(0x10) & 0x8000) != 0, false, true);
        return 0;
    }
    case WM_CHAR: {
        if ((w->style & LBS_WANTKEYBOARDINPUT) && rt_wnd_is_child(w) && !rt_lb_strings(w)) {
            int64_t r = (int64_t)rt_msg_send(w->parent, WM_CHARTOITEM, RT_MAKELONG(wp, b->cur), hwnd, true);
            if (r >= 0) rt_lb_select(w, b, (int)r, false, false, true);
            return 0;
        }
        if (!rt_lb_strings(w)) return 0;
        uint16_t s[2] = { (uint16_t)wp, 0 };
        uint64_t f = rt_lb_find(w, b, b->cur, s, 0, false);
        if (f != LB_ERR) rt_lb_select(w, b, (int)f, false, false, true);
        return 0;
    }
    /* LB_* */
    case 0x0180: { int at = rt_lb_insert(w, b, -1, (const uint16_t *)(uintptr_t)lp, lp, true); if (at < 0) return LB_ERRSPACE; rt_wnd_invalidate(w, NULL, true, false); rt_lb_update_scroll(w, b); return (uint64_t)at; } /* LB_ADDSTRING */
    case 0x0181: { int at = rt_lb_insert(w, b, (int)(int32_t)wp, (const uint16_t *)(uintptr_t)lp, lp, false); if (at < 0) return LB_ERRSPACE; rt_wnd_invalidate(w, NULL, true, false); rt_lb_update_scroll(w, b); return (uint64_t)at; } /* LB_INSERTSTRING */
    case 0x0182: { int i = (int)wp; if (i < 0 || i >= b->n) return LB_ERR; rt_lb_delete_item(w, b, i); if (b->top > 0 && b->top >= b->n) b->top = RT_MAX(0, b->n - 1); rt_wnd_invalidate(w, NULL, true, false); rt_lb_update_scroll(w, b); return (uint64_t)b->n; } /* LB_DELETESTRING */
    case 0x0184: for (int i = b->n - 1; i >= 0; i--) rt_lb_delete_item(w, b, i); b->cur = -1; b->anchor = 0; b->top = 0; rt_wnd_invalidate(w, NULL, true, false); rt_lb_update_scroll(w, b); return 0; /* LB_RESETCONTENT */
    case 0x0185: { /* LB_SETSEL */
        if (!rt_lb_multi(w)) return LB_ERR;
        int i = (int)(int32_t)lp;
        if (i == -1) { for (int k = 0; k < b->n; k++) b->items[k].sel = wp != 0; }
        else { if (i < 0 || i >= b->n) return LB_ERR; b->items[i].sel = wp != 0; if (wp) { b->cur = i; b->anchor = i; } }
        rt_wnd_invalidate(w, NULL, false, false);
        return 0;
    }
    case 0x0186: { /* LB_SETCURSEL */
        if (rt_lb_multi(w)) return LB_ERR;
        int i = (int)(int32_t)wp;
        if (i < -1 || i >= b->n) { b->cur = -1; rt_wnd_invalidate(w, NULL, false, false); return LB_ERR; }
        b->cur = i;
        if (i >= 0) rt_lb_ensure_visible(w, b, i);
        rt_wnd_invalidate(w, NULL, false, false);
        return i < 0 ? LB_ERR : (uint64_t)i;
    }
    case 0x0187: { int i = (int)wp; if (i < 0 || i >= b->n) return LB_ERR; return rt_lb_multi(w) ? b->items[i].sel : (i == b->cur); } /* LB_GETSEL */
    case 0x0188: return rt_lb_multi(w) ? (b->cur < 0 ? 0 : (uint64_t)b->cur) : (b->cur < 0 ? LB_ERR : (uint64_t)b->cur); /* LB_GETCURSEL */
    case 0x0189: { /* LB_GETTEXT */
        int i = (int)wp;
        if (i < 0 || i >= b->n) return LB_ERR;
        if (!rt_lb_strings(w)) { if (lp) memcpy((void *)(uintptr_t)lp, &b->items[i].data, 8); return 8; }
        uint16_t *out = (uint16_t *)(uintptr_t)lp;
        size_t n = rt_wcslen16(b->items[i].text);
        if (out) { memcpy(out, b->items[i].text, (n + 1) * 2); }
        return n;
    }
    case 0x018A: { int i = (int)wp; if (i < 0 || i >= b->n) return LB_ERR; return rt_lb_strings(w) ? rt_wcslen16(b->items[i].text) : 8; } /* LB_GETTEXTLEN */
    case 0x018B: return (uint64_t)b->n; /* LB_GETCOUNT */
    case 0x018C: { /* LB_SELECTSTRING */
        uint64_t f = rt_lb_find(w, b, (int)(int32_t)wp, (const uint16_t *)(uintptr_t)lp, lp, false);
        if (f == LB_ERR) return LB_ERR;
        if (!rt_lb_multi(w)) { b->cur = (int)f; rt_lb_ensure_visible(w, b, b->cur); rt_wnd_invalidate(w, NULL, false, false); }
        return f;
    }
    case 0x018E: return (uint64_t)b->top; /* LB_GETTOPINDEX */
    case 0x018F: return rt_lb_find(w, b, (int)(int32_t)wp, (const uint16_t *)(uintptr_t)lp, lp, false); /* LB_FINDSTRING */
    case 0x01A2: return rt_lb_find(w, b, (int)(int32_t)wp, (const uint16_t *)(uintptr_t)lp, lp, true); /* LB_FINDSTRINGEXACT */
    case 0x0190: { int k = 0; if (!rt_lb_multi(w)) return LB_ERR; for (int i = 0; i < b->n; i++) k += b->items[i].sel; return (uint64_t)k; } /* LB_GETSELCOUNT */
    case 0x0191: { /* LB_GETSELITEMS */
        if (!rt_lb_multi(w)) return LB_ERR;
        int32_t *out = (int32_t *)(uintptr_t)lp; int k = 0;
        for (int i = 0; i < b->n && k < (int)wp; i++) if (b->items[i].sel) { if (out) out[k] = i; k++; }
        return (uint64_t)k;
    }
    case 0x0192: { b->ntabs = RT_MIN((int)wp, 32); const int32_t *t = (const int32_t *)(uintptr_t)lp; for (int i = 0; i < b->ntabs && t; i++) b->tabs[i] = t[i]; return 1; } /* LB_SETTABSTOPS */
    case 0x0193: return (uint64_t)b->hext; /* LB_GETHORIZONTALEXTENT */
    case 0x0194: b->hext = (int)wp; return 0; /* LB_SETHORIZONTALEXTENT */
    case 0x0195: b->col_w = (int)wp; return 0; /* LB_SETCOLUMNWIDTH */
    case 0x0197: { int i = (int)wp; i = RT_MAX(0, RT_MIN(i, b->n - 1)); if (b->n) { b->top = i; rt_wnd_invalidate(w, NULL, true, false); rt_lb_update_scroll(w, b); } return 0; } /* LB_SETTOPINDEX */
    case 0x0198: { /* LB_GETITEMRECT */
        int i = (int)wp;
        if (i < 0 || (b->n ? i >= b->n : i > 0) || !lp) return LB_ERR; /* an empty list has only row 0 */
        int y = rt_lb_item_top(w, b, i);
        rt_rect_write((void *)(uintptr_t)lp, rt_rect(0, y, w->cr.r - w->cr.l, y + rt_lb_item_height(w, b, i)));
        return 1;
    }
    case 0x0199: { int i = (int)wp; if (i < 0 || i >= b->n) return LB_ERR; return b->items[i].data; } /* LB_GETITEMDATA */
    case 0x019A: { int i = (int)(int32_t)wp; if (i == -1) { for (int k = 0; k < b->n; k++) b->items[k].data = lp; return 1; } if (i < 0 || i >= b->n) return LB_ERR; b->items[i].data = lp; return 1; } /* LB_SETITEMDATA */
    case 0x019B: case 0x0183: { /* LB_SELITEMRANGE (wp select, lp first|last), LB_SELITEMRANGEEX (wp first, lp last) */
        if (!rt_lb_multi(w)) return LB_ERR;
        int a, z; bool sel;
        if (msg == 0x019B) { a = RT_LOWORD(lp); z = RT_HIWORD(lp); sel = wp != 0; }
        else { a = (int)wp; z = (int)lp; sel = a <= z; if (a > z) { int t = a; a = z; z = t; } }
        for (int i = RT_MAX(0, a); i <= z && i < b->n; i++) b->items[i].sel = sel;
        rt_wnd_invalidate(w, NULL, false, false);
        return 0;
    }
    case 0x019C: if ((int)wp < 0 || (int)wp >= b->n) return LB_ERR; b->anchor = (int)wp; return 0; /* LB_SETANCHORINDEX */
    case 0x019D: return (uint64_t)b->anchor; /* LB_GETANCHORINDEX */
    case 0x019E: { int i = (int)wp; if (i < 0 || i >= b->n) return LB_ERR; b->cur = i; rt_lb_ensure_visible(w, b, i); rt_wnd_invalidate(w, NULL, false, false); return 0; } /* LB_SETCARETINDEX */
    case 0x019F: return (uint64_t)b->cur; /* LB_GETCARETINDEX */
    case 0x01A0: { /* LB_SETITEMHEIGHT */
        int h = RT_LOWORD(lp);
        if (h <= 0 || h > 255) return LB_ERR;
        if (w->style & LBS_OWNERDRAWVARIABLE) { int i = (int)wp; if (i < 0 || i >= b->n) return LB_ERR; b->items[i].height = h; }
        else b->item_h = h;
        rt_wnd_invalidate(w, NULL, true, false);
        rt_lb_update_scroll(w, b);
        return 0;
    }
    case 0x01A1: { if (w->style & LBS_OWNERDRAWVARIABLE) { int i = (int)wp; if (i < 0 || i >= b->n) return LB_ERR; return (uint64_t)b->items[i].height; } return (uint64_t)b->item_h; } /* LB_GETITEMHEIGHT */
    case 0x01A8: { /* LB_INITSTORAGE */
        if (wp > (uint64_t)(0x7FFFFFFF - b->n)) return LB_ERRSPACE;
        int need = b->n + (int)wp;
        if (need > b->cap) { RtLbItem *ni = (RtLbItem *)realloc(b->items, sizeof(RtLbItem) * (size_t)need); if (!ni) return LB_ERRSPACE; b->items = ni; b->cap = need; }
        return (uint64_t)b->cap;
    }
    case 0x01A9: { /* LB_ITEMFROMPOINT */
        int x = RT_GET_X_LPARAM(lp), y = RT_GET_Y_LPARAM(lp);
        bool out = x < 0 || y < 0 || x >= w->cr.r - w->cr.l || y >= w->cr.b - w->cr.t;
        int i = b->n ? rt_lb_hit(w, b, y) : 0;
        return RT_MAKELONG(i, out ? 1 : 0);
    }
    case 0x01A5: return 0x0409; /* LB_SETLOCALE: the previous locale */
    case 0x01A7: { /* LB_SETCOUNT: only no-data lists, whose rows have no text or data */
        int n = (int)wp;
        if (!(w->style & LBS_NODATA) || rt_lb_strings(w) || n < 0) return LB_ERR;
        if (n > b->cap) { RtLbItem *ni = (RtLbItem *)realloc(b->items, sizeof(RtLbItem) * (size_t)n); if (!ni) return LB_ERRSPACE; b->items = ni; b->cap = n; }
        if (n > b->n) memset(b->items + b->n, 0, sizeof(RtLbItem) * (size_t)(n - b->n));
        b->n = n;
        if (b->cur >= n) b->cur = -1;
        if (b->anchor >= n) b->anchor = 0;
        if (b->top >= n) b->top = RT_MAX(0, n - 1);
        rt_wnd_invalidate(w, NULL, true, false); rt_lb_update_scroll(w, b);
        return 0;
    }
    case 0x01A6: return 0x0409; /* LB_GETLOCALE */
    case 0x01B2: return (uint64_t)rt_lb_visible(w, b); /* LB_GETLISTBOXINFO: items per column */
    case 0x018D: return LB_ERR; /* LB_DIR: shortcut: no directory listing in list boxes; add with FindFirstFile when an app needs it */
    default: break;
    }
    return rt_def_window_proc(hwnd, msg, wp, lp, true);
}


/* ---- COMBOBOX ---- */
typedef struct {
    uint64_t edit;      /* CBS_DROPDOWN / CBS_SIMPLE */
    uint64_t list;      /* the list box (a popup for dropdowns, a child for CBS_SIMPLE) */
    bool dropped;
    int sel_at_drop;
    int drop_h;         /* height of the dropped list, from the creation height */
    int item_h, edit_h;
    bool has_focus;
    bool extended_ui;
    int min_visible;
    int drop_w;         /* CB_SETDROPPEDWIDTH: the list's minimum width */
} RtCombo;

static uint32_t rt_cb_type(RtWnd *w) { return w->style & 3u; }

static void rt_cb_layout(RtWnd *w, RtCombo *cb) {
    int cw = w->cr.r - w->cr.l;
    if (cb->edit) { RtWnd *e = rt_wnd(cb->edit); if (e) rt_wnd_set_pos(e, 0, 0, 0, rt_cb_type(w) == CBS_SIMPLE ? cw : cw - RT_SB_W, cb->edit_h, SWP_NOZORDER | SWP_NOACTIVATE); }
    if (rt_cb_type(w) == CBS_SIMPLE && cb->list) {
        RtWnd *l = rt_wnd(cb->list);
        if (l) rt_wnd_set_pos(l, 0, 0, cb->edit_h, cw, RT_MAX(0, (w->cr.b - w->cr.t) - cb->edit_h), SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

static uint64_t rt_cb_lb(RtCombo *cb, uint32_t msg, uint64_t wp, uint64_t lp) { return cb->list ? rt_msg_send(cb->list, msg, wp, lp, true) : (uint64_t)-1; }

/* Show the current selection in the edit or the static field. */
static void rt_cb_sync_text(RtWnd *w, RtCombo *cb) {
    int sel = (int)(int64_t)rt_cb_lb(cb, 0x0188, 0, 0);
    if (cb->edit) {
        if (sel >= 0) {
            int n = (int)rt_cb_lb(cb, 0x018A, (uint64_t)sel, 0);
            uint16_t *buf = (uint16_t *)rt_gui_xalloc(sizeof(uint16_t) * (size_t)(RT_MAX(n, 0) + 1));
            rt_cb_lb(cb, 0x0189, (uint64_t)sel, (uint64_t)(uintptr_t)buf);
            rt_msg_send(cb->edit, WM_SETTEXT, 0, (uint64_t)(uintptr_t)buf, true);
            rt_msg_send(cb->edit, 0x00B1, 0, (uint64_t)-1, true); /* EM_SETSEL all */
            free(buf);
        }
    }
    rt_wnd_invalidate(w, NULL, false, false);
}

static void rt_cb_close(RtWnd *w, RtCombo *cb, bool ok) {
    if (!cb->dropped) return;
    cb->dropped = false;
    uint64_t hwnd = w->hwnd;
    if (g_capture == cb->list) rt_wnd_set_capture(0);
    RtWnd *l = rt_wnd(cb->list);
    if (l) rt_wnd_show(l, 0);
    w = rt_wnd(hwnd); if (!w) return;
    int sel = (int)(int64_t)rt_cb_lb(cb, 0x0188, 0, 0);
    if (!ok && sel != cb->sel_at_drop) { rt_cb_lb(cb, 0x0186, (uint64_t)(int64_t)cb->sel_at_drop, 0); sel = cb->sel_at_drop; }
    int at_drop = cb->sel_at_drop;
    rt_ctl_notify(w, CBN_CLOSEUP);
    if (!(w = rt_wnd(hwnd))) return; /* the handler destroyed the combo */
    rt_ctl_notify(w, ok ? CBN_SELENDOK : CBN_SELENDCANCEL);
    if (!(w = rt_wnd(hwnd))) return;
    if (ok && sel != at_drop) { rt_cb_sync_text(w, cb); rt_ctl_notify(w, CBN_SELCHANGE); if (!(w = rt_wnd(hwnd))) return; }
    rt_cb_sync_text(w, cb);
    if (cb->has_focus && cb->edit) rt_wnd_set_focus(cb->edit);
    rt_wnd_invalidate(w, NULL, false, false);
}

static int rt_cb_drop_w(RtWnd *w, RtCombo *cb) { return RT_MAX(cb->drop_w, w->wr.r - w->wr.l); }

static void rt_cb_drop(RtWnd *w, RtCombo *cb) {
    if (cb->dropped || rt_cb_type(w) == CBS_SIMPLE || !cb->list) return;
    uint64_t hwnd = w->hwnd;
    rt_ctl_notify(w, CBN_DROPDOWN);
    w = rt_wnd(hwnd); if (!w) return;
    cb->dropped = true;
    cb->sel_at_drop = (int)(int64_t)rt_cb_lb(cb, 0x0188, 0, 0);
    /* place the list below the combo box, in screen coordinates */
    int sx = 0, sy = 0;
    rt_wnd_client_to_screen(w, &sx, &sy);
    int n = (int)rt_cb_lb(cb, 0x018B, 0, 0);
    int ih = (int)rt_cb_lb(cb, 0x01A1, 0, 0);
    int rows = RT_MAX(1, RT_MIN(n, cb->min_visible ? cb->min_visible : 30));
    int h = RT_MIN(RT_MAX(cb->drop_h, ih + 2), rows * ih + 2);
    if (n <= cb->min_visible || n * ih + 2 <= cb->drop_h) h = n * ih + 2;
    if (h < ih + 2) h = ih + 2;
    RtWnd *l = rt_wnd(cb->list);
    if (!l) return;
    rt_wnd_set_pos(l, (uint64_t)-1, sx, sy + (w->cr.b - w->cr.t), rt_cb_drop_w(w, cb), h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    l = rt_wnd(cb->list);
    RtListbox *lb = l ? (RtListbox *)l->ctl : NULL;
    if (lb && lb->cur >= 0) rt_lb_ensure_visible(l, lb, lb->cur);
    rt_wnd_set_capture(cb->list);
    rt_wnd_invalidate(w, NULL, false, false);
}

static void rt_cb_paint(RtWnd *w, RtCombo *cb, uint64_t hdc) {
    RtRect r = rt_rect(0, 0, w->cr.r - w->cr.l, w->cr.b - w->cr.t);
    if (rt_cb_type(w) == CBS_SIMPLE) { uint64_t br = rt_ctl_color(w, hdc, WM_CTLCOLORLISTBOX); rt_gdi_fill_rect(hdc, r, br); return; }
    RtRect field = rt_rect(0, 0, r.r, cb->edit_h);
    RtRect btn = rt_rect(r.r - RT_SB_W, 0, r.r, cb->edit_h);
    uint64_t of = rt_gdi_select(hdc, rt_ctl_font(w));
    bool disabled = (w->style & WS_DISABLED) != 0;
    if (rt_cb_type(w) == CBS_DROPDOWNLIST) {
        uint64_t br = rt_ctl_color(w, hdc, WM_CTLCOLOREDIT);
        RtRect inner = rt_rect(field.l, field.t, btn.l, field.b);
        rt_gdi_fill_rect(hdc, inner, br);
        int sel = (int)(int64_t)rt_cb_lb(cb, 0x0188, 0, 0);
        bool focus = cb->has_focus && !cb->dropped;
        RtRect tr = rt_rect(inner.l + 2, inner.t + 2, inner.r - 1, inner.b - 2);
        RtWnd *lw = rt_wnd(cb->list);
        if (lw && (lw->style & (LBS_OWNERDRAWFIXED | LBS_OWNERDRAWVARIABLE))) {
            uint64_t data = sel >= 0 ? rt_cb_lb(cb, 0x0199, (uint64_t)sel, 0) : 0;
            uint32_t st = (focus ? ODS_SELECTED | ODS_FOCUS : 0) | ODS_COMBOBOXEDIT | (disabled ? ODS_DISABLED : 0);
            if (focus) rt_hdc_fill_color(hdc, tr, rt_sys_color(13));
            uint8_t dis[64]; memset(dis, 0, sizeof(dis));
            uint32_t type = ODT_COMBOBOX, id = (uint32_t)w->id, item = (uint32_t)sel, act = ODA_DRAWENTIRE;
            memcpy(dis, &type, 4); memcpy(dis + 4, &id, 4); memcpy(dis + 8, &item, 4); memcpy(dis + 12, &act, 4); memcpy(dis + 16, &st, 4);
            memcpy(dis + 24, &w->hwnd, 8); memcpy(dis + 32, &hdc, 8); rt_rect_write(dis + 40, tr); memcpy(dis + 56, &data, 8);
            if (rt_wnd_is_child(w)) rt_msg_send(w->parent, WM_DRAWITEM, id, (uint64_t)(uintptr_t)dis, true);
        } else if (sel >= 0) {
            int n = (int)rt_cb_lb(cb, 0x018A, (uint64_t)sel, 0);
            uint16_t *buf = (uint16_t *)rt_gui_xalloc(sizeof(uint16_t) * (size_t)(RT_MAX(n, 0) + 1));
            rt_cb_lb(cb, 0x0189, (uint64_t)sel, (uint64_t)(uintptr_t)buf);
            if (focus) rt_hdc_fill_color(hdc, tr, rt_sys_color(13));
            rt_hdc_text_color(hdc, disabled ? rt_sys_color(17) : focus ? rt_sys_color(14) : rt_sys_color(8));
            rt_hdc_bk_mode(hdc, 1);
            RtRect t2 = rt_rect(tr.l + 1, tr.t, tr.r, tr.b);
            rt_gdi_draw_text(hdc, buf, -1, &t2, RT_DT_SINGLELINE | RT_DT_VCENTER | RT_DT_NOPREFIX, 0);
            free(buf);
        }
        if (focus) {
            for (int x = tr.l; x < tr.r; x += 2) { rt_gdi_invert_rect(hdc, rt_rect(x, tr.t, x + 1, tr.t + 1)); rt_gdi_invert_rect(hdc, rt_rect(x, tr.b - 1, x + 1, tr.b)); }
        }
    }
    RtRect e = field;
    rt_draw_edge(hdc, &e, 0xAu, 0xFu); /* EDGE_SUNKEN around the field */
    RtRect b2 = rt_rect(btn.l, btn.t + 2, btn.r - 2, btn.b - 2);
    rt_sb_draw_arrow(hdc, b2, 1, !disabled, cb->dropped);
    rt_gdi_select(hdc, of);
}

RT_BUILTIN_WNDPROC(rt_combobox_proc)
static uint64_t rt_combobox_proc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) return 0;
    RtCombo *cb = (RtCombo *)w->ctl;
    if (!cb && msg != WM_NCCREATE) return rt_def_window_proc(hwnd, msg, wp, lp, true);
    switch (msg) {
    case WM_NCCREATE: {
        cb = (RtCombo *)rt_gui_xalloc(sizeof(RtCombo));
        w->ctl = cb; w->ctl_free = rt_gui_free;
        cb->min_visible = 30;
        cb->drop_h = RT_MAX(0, w->wr.b - w->wr.t);
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    }
    case WM_CREATE: {
        /* the field is one text line high: the rest of the creation height is the dropdown */
        int fh = rt_font_handle_height(rt_ctl_font(w));
        cb->item_h = fh;
        cb->edit_h = fh + 6;
        uint32_t lstyle = WS_CHILD | WS_VSCROLL | LBS_NOTIFY | LBS_COMBOBOX | (w->style & (CBS_OWNERDRAWFIXED | CBS_OWNERDRAWVARIABLE)) |
                          ((w->style & CBS_SORT) ? LBS_SORT : 0) | ((w->style & CBS_HASSTRINGS) ? LBS_HASSTRINGS : 0) |
                          ((w->style & CBS_NOINTEGRALHEIGHT) ? LBS_NOINTEGRALHEIGHT : 0) | ((w->style & CBS_DISABLENOSCROLL) ? LBS_DISABLENOSCROLL : 0);
        if (rt_cb_type(w) == CBS_SIMPLE) lstyle |= WS_VISIBLE | WS_BORDER;
        else { lstyle &= ~WS_CHILD; lstyle |= WS_POPUP | WS_BORDER; }
        uint16_t lname[] = u"ComboLBox";
        cb->list = rt_wnd_create(WS_EX_TOOLWINDOW, lname, 0, NULL, lstyle, 0, cb->edit_h, w->cr.r - w->cr.l, 100,
                                 rt_cb_type(w) == CBS_SIMPLE ? hwnd : hwnd, 1000, w->hinst, 0, true, 0, 0);
        RtWnd *lw = rt_wnd(cb->list);
        if (lw) {
            RtListbox *lb = (RtListbox *)lw->ctl;
            if (lb) lb->combo = hwnd;
            lw->font = w->font;
            if (rt_cb_type(w) != CBS_SIMPLE) lw->owner = rt_wnd_top(w) ? rt_wnd_top(w)->hwnd : 0;
        }
        if (rt_cb_type(w) != CBS_DROPDOWNLIST) {
            uint16_t ename[] = u"Edit";
            uint32_t es = WS_CHILD | WS_VISIBLE | ((w->style & CBS_AUTOHSCROLL) ? ES_AUTOHSCROLL : 0) | ((w->style & CBS_UPPERCASE) ? ES_UPPERCASE : 0) | ((w->style & CBS_LOWERCASE) ? ES_LOWERCASE : 0);
            cb->edit = rt_wnd_create(0, ename, 0, NULL, es, 1, 1, RT_MAX(1, w->cr.r - w->cr.l - RT_SB_W - 2), cb->edit_h - 2, hwnd, 1001, w->hinst, 0, true, 0, 0);
        }
        /* a dropdown list is created without its combo, so its fixed rows are measured now, as the combo's */
        RtWnd *dl = rt_wnd(cb->list);
        if (dl && dl->ctl && (dl->style & WS_POPUP) && (dl->style & LBS_OWNERDRAWFIXED)) {
            RtListbox *lb = (RtListbox *)dl->ctl;
            int ih = rt_lb_measure(dl, lb, 0, 0);
            if (rt_lb_alive(cb->list, lb)) lb->item_h = ih;
        }
        w = rt_wnd(hwnd);
        if (!w) return (uint64_t)-1;
        /* the combo box's own height is the field (plus the list for CBS_SIMPLE) */
        if (rt_cb_type(w) != CBS_SIMPLE) {
            int x = w->wr.l, y = w->wr.t;
            w->wr = rt_rect(x, y, w->wr.r, y + cb->edit_h);
            w->cr = rt_rect(x, y, w->wr.r, y + cb->edit_h);
        }
        rt_cb_layout(w, cb);
        return 0;
    }
    case WM_DESTROY:
        if (cb->list && rt_wnd(cb->list) && rt_cb_type(w) != CBS_SIMPLE) rt_wnd_destroy(cb->list);
        return 0;
    case WM_SIZE: rt_cb_layout(w, cb); return 0;
    case WM_PAINT: {
        uint8_t ps[72];
        uint64_t hdc = wp ? wp : rt_wnd_begin_paint(hwnd, ps);
        if (hdc) { rt_cb_paint(w, cb, hdc); if (!wp) rt_wnd_end_paint(hwnd, ps); }
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_SETFONT: {
        w->font = wp;
        if (cb->edit) rt_msg_send(cb->edit, WM_SETFONT, wp, lp, true);
        if (cb->list) rt_msg_send(cb->list, WM_SETFONT, wp, lp, true);
        int fh = rt_font_handle_height(rt_ctl_font(w));
        cb->item_h = fh; cb->edit_h = fh + 6;
        if (rt_cb_type(w) != CBS_SIMPLE) rt_wnd_set_pos(w, 0, 0, 0, w->wr.r - w->wr.l, cb->edit_h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        rt_cb_layout(w, cb);
        if (lp) rt_wnd_invalidate(w, NULL, true, false);
        return 0;
    }
    case WM_GETFONT: return w->font;
    case WM_SETFOCUS:
        cb->has_focus = true;
        if (cb->edit) { rt_wnd_set_focus(cb->edit); rt_msg_send(cb->edit, 0x00B1, 0, (uint64_t)-1, true); }
        rt_wnd_invalidate(w, NULL, false, false);
        rt_ctl_notify(w, CBN_SETFOCUS);
        return 0;
    case WM_KILLFOCUS:
        if (wp && (wp == cb->edit || wp == cb->list)) return 0;
        cb->has_focus = false;
        rt_cb_close(w, cb, false);
        w = rt_wnd(hwnd); if (!w) return 0;
        rt_wnd_invalidate(w, NULL, false, false);
        rt_ctl_notify(w, CBN_KILLFOCUS);
        return 0;
    case WM_COMMAND:
        /* from the edit field */
        if (lp == cb->edit) {
            uint16_t code = RT_HIWORD(wp);
            if (code == EN_CHANGE) rt_ctl_notify(w, CBN_EDITCHANGE);
            else if (code == EN_UPDATE) rt_ctl_notify(w, CBN_EDITUPDATE);
            else if (code == EN_SETFOCUS && !cb->has_focus) { cb->has_focus = true; rt_ctl_notify(w, CBN_SETFOCUS); }
            else if (code == EN_KILLFOCUS && (!g_focus || !rt_wnd_is_descendant(g_focus, hwnd))) { cb->has_focus = false; rt_cb_close(w, cb, false); rt_ctl_notify(w, CBN_KILLFOCUS); }
        }
        return 0;
    case 0x7FFF0000u | LBN_SELCHANGE:
        /* the list changed selection (CBS_SIMPLE: right away) */
        if (!cb->dropped) { rt_cb_sync_text(w, cb); rt_ctl_notify(w, CBN_SELCHANGE); }
        return 0;
    case 0x7FFF0000u | LBN_DBLCLK: rt_ctl_notify(w, CBN_DBLCLK); return 0;
    case 0x7FFF1000u: rt_cb_close(w, cb, wp != 0); return 0;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK:
        if (!cb->has_focus) rt_wnd_set_focus(cb->edit ? cb->edit : hwnd);
        w = rt_wnd(hwnd); if (!w) return 0;
        if (cb->dropped) rt_cb_close(w, cb, true);
        else if (rt_cb_type(w) == CBS_DROPDOWNLIST || RT_GET_X_LPARAM(lp) >= w->cr.r - w->cr.l - RT_SB_W) rt_cb_drop(w, cb);
        return 0;
    case WM_GETDLGCODE: {
        uint64_t code = DLGC_WANTCHARS | DLGC_WANTARROWS;
        const uint8_t *m = (const uint8_t *)(uintptr_t)lp;
        if (m && cb->dropped) { uint32_t mm; uint64_t mw; memcpy(&mm, m + 8, 4); memcpy(&mw, m + 16, 8); if (mm == WM_KEYDOWN && (mw == 0x0D || mw == 0x1B)) code |= DLGC_WANTALLKEYS; }
        return code;
    }
    case WM_KEYDOWN: case WM_SYSKEYDOWN: {
        bool alt = msg == WM_SYSKEYDOWN;
        if ((wp == 0x73 && !alt) || ((wp == 0x26 || wp == 0x28) && alt) || (cb->extended_ui && wp == 0x28 && !cb->dropped)) {
            if (cb->dropped) rt_cb_close(w, cb, true); else rt_cb_drop(w, cb);
            return 0;
        }
        if (cb->dropped && (wp == 0x0D || wp == 0x1B)) { rt_cb_close(w, cb, wp == 0x0D); return 0; }
        if (alt) return rt_def_window_proc(hwnd, msg, wp, lp, true);
        int n = (int)rt_cb_lb(cb, 0x018B, 0, 0), sel = (int)(int64_t)rt_cb_lb(cb, 0x0188, 0, 0), ns = sel;
        switch (wp) {
        case 0x26: case 0x25: ns = sel < 0 ? 0 : sel - 1; break;
        case 0x28: case 0x27: ns = sel < 0 ? 0 : sel + 1; break;
        case 0x21: ns = sel - 8; break; case 0x22: ns = sel + 8; break;
        case 0x24: ns = 0; break; case 0x23: ns = n - 1; break;
        default: return 0;
        }
        if (!n) return 0;
        ns = RT_MAX(0, RT_MIN(ns, n - 1));
        if (ns != sel) {
            rt_cb_lb(cb, 0x0186, (uint64_t)ns, 0);
            if (!cb->dropped) { rt_cb_sync_text(w, cb); rt_ctl_notify(w, CBN_SELCHANGE); }
            else rt_wnd_invalidate(w, NULL, false, false);
        }
        return 0;
    }
    case WM_CHAR: {
        if (cb->edit) return rt_msg_send(cb->edit, msg, wp, lp, true);
        uint16_t s[2] = { (uint16_t)wp, 0 };
        int sel = (int)(int64_t)rt_cb_lb(cb, 0x0188, 0, 0);
        uint64_t f = rt_cb_lb(cb, 0x018F, (uint64_t)(int64_t)sel, (uint64_t)(uintptr_t)s);
        if (f != (uint64_t)-1 && (int)f != sel) { rt_cb_lb(cb, 0x0186, f, 0); if (!cb->dropped) { rt_cb_sync_text(w, cb); rt_ctl_notify(w, CBN_SELCHANGE); } }
        return 0;
    }
    case WM_MOUSEWHEEL: {
        if (cb->dropped) return rt_msg_send(cb->list, msg, wp, lp, true);
        int d = (int16_t)RT_HIWORD(wp);
        rt_combobox_proc(hwnd, WM_KEYDOWN, d > 0 ? 0x26 : 0x28, 0);
        return 0;
    }
    case WM_ENABLE:
        if (cb->edit) { RtWnd *e = rt_wnd(cb->edit); if (e) { if (wp) e->style &= ~WS_DISABLED; else e->style |= WS_DISABLED; rt_wnd_invalidate(e, NULL, true, false); } }
        rt_wnd_invalidate(w, NULL, true, false);
        return 0;
    case WM_SETTEXT: {
        if (cb->edit) return rt_msg_send(cb->edit, msg, wp, lp, true);
        /* a drop-down list selects the matching item */
        uint64_t f = rt_cb_lb(cb, 0x01A2, (uint64_t)-1, lp);
        if (f == (uint64_t)-1) return (uint64_t)-1; /* CB_ERR */
        rt_cb_lb(cb, 0x0186, f, 0);
        rt_wnd_invalidate(w, NULL, false, false);
        return 1;
    }
    case WM_GETTEXT: {
        if (cb->edit) return rt_msg_send(cb->edit, msg, wp, lp, true);
        int sel = (int)(int64_t)rt_cb_lb(cb, 0x0188, 0, 0);
        if (sel < 0) { if (lp && wp) *(uint16_t *)(uintptr_t)lp = 0; return 0; }
        int n = (int)rt_cb_lb(cb, 0x018A, (uint64_t)sel, 0);
        uint16_t *buf = (uint16_t *)rt_gui_xalloc(sizeof(uint16_t) * (size_t)(RT_MAX(n, 0) + 1));
        rt_cb_lb(cb, 0x0189, (uint64_t)sel, (uint64_t)(uintptr_t)buf);
        int r = rt_gui_copy_w((uint16_t *)(uintptr_t)lp, (int)wp, buf);
        free(buf);
        return (uint64_t)r;
    }
    case WM_GETTEXTLENGTH: {
        if (cb->edit) return rt_msg_send(cb->edit, msg, wp, lp, true);
        int sel = (int)(int64_t)rt_cb_lb(cb, 0x0188, 0, 0);
        return sel < 0 ? 0 : rt_cb_lb(cb, 0x018A, (uint64_t)sel, 0);
    }
    /* CB_* (most map to the list box) */
    case 0x0140: { uint32_t s = 0, e = 0; if (cb->edit) rt_msg_send(cb->edit, 0x00B0, (uint64_t)(uintptr_t)&s, (uint64_t)(uintptr_t)&e, true); if (wp) memcpy((void *)(uintptr_t)wp, &s, 4); if (lp) memcpy((void *)(uintptr_t)lp, &e, 4); return RT_MAKELONG(s, e); } /* CB_GETEDITSEL */
    case 0x0141: if (!cb->edit) return (uint64_t)-1; rt_msg_send(cb->edit, 0x00C5, wp, 0, true); return 1; /* CB_LIMITTEXT */
    case 0x0142: if (!cb->edit) return (uint64_t)-1; rt_msg_send(cb->edit, 0x00B1, (uint64_t)(int64_t)(int16_t)RT_LOWORD(lp), (uint64_t)(int64_t)(int16_t)RT_HIWORD(lp), true); return 1; /* CB_SETEDITSEL */
    case 0x0143: { uint64_t r = rt_cb_lb(cb, 0x0180, wp, lp); return r; } /* CB_ADDSTRING */
    case 0x0144: return rt_cb_lb(cb, 0x0182, wp, lp); /* CB_DELETESTRING */
    case 0x0145: return rt_cb_lb(cb, 0x018D, wp, lp); /* CB_DIR */
    case 0x0146: return rt_cb_lb(cb, 0x018B, wp, lp); /* CB_GETCOUNT */
    case 0x0147: return rt_cb_lb(cb, 0x0188, wp, lp); /* CB_GETCURSEL */
    case 0x0148: return rt_cb_lb(cb, 0x0189, wp, lp); /* CB_GETLBTEXT */
    case 0x0149: return rt_cb_lb(cb, 0x018A, wp, lp); /* CB_GETLBTEXTLEN */
    case 0x014A: return rt_cb_lb(cb, 0x0181, wp, lp); /* CB_INSERTSTRING */
    case 0x014B: { rt_cb_lb(cb, 0x0184, 0, 0); if (cb->edit) rt_msg_send(cb->edit, WM_SETTEXT, 0, (uint64_t)(uintptr_t)u"", true); rt_wnd_invalidate(w, NULL, false, false); return 0; } /* CB_RESETCONTENT */
    case 0x014C: return rt_cb_lb(cb, 0x018F, wp, lp); /* CB_FINDSTRING */
    case 0x014D: { uint64_t r = rt_cb_lb(cb, 0x018C, wp, lp); if (r != (uint64_t)-1) rt_cb_sync_text(w, cb); return r; } /* CB_SELECTSTRING */
    case 0x014E: { /* CB_SETCURSEL */
        uint64_t r = rt_cb_lb(cb, 0x0186, wp, lp);
        if ((int64_t)wp == -1 && cb->edit) rt_msg_send(cb->edit, WM_SETTEXT, 0, (uint64_t)(uintptr_t)u"", true);
        rt_cb_sync_text(w, cb);
        return r;
    }
    case 0x014F: if (wp) rt_cb_drop(w, cb); else rt_cb_close(w, cb, true); return 1; /* CB_SHOWDROPDOWN */
    case 0x0150: return rt_cb_lb(cb, 0x0199, wp, lp); /* CB_GETITEMDATA */
    case 0x0151: return rt_cb_lb(cb, 0x019A, wp, lp); /* CB_SETITEMDATA */
    case 0x0152: { /* CB_GETDROPPEDCONTROLRECT */
        if (!lp) return 0;
        int sx = 0, sy = 0; rt_wnd_client_to_screen(w, &sx, &sy);
        rt_rect_write((void *)(uintptr_t)lp, rt_rect(sx, sy, sx + (w->cr.r - w->cr.l), sy + cb->edit_h + cb->drop_h));
        return 1;
    }
    case 0x0153: { /* CB_SETITEMHEIGHT */
        if ((int64_t)wp == -1) { cb->edit_h = RT_LOWORD(lp) + 2; rt_cb_layout(w, cb); return 0; }
        return rt_cb_lb(cb, 0x01A0, wp, lp);
    }
    case 0x0154: if ((int64_t)wp == -1) return (uint64_t)(cb->edit_h - 2); return rt_cb_lb(cb, 0x01A1, wp, lp); /* CB_GETITEMHEIGHT */
    case 0x0155: cb->extended_ui = wp != 0; return 0; /* CB_SETEXTENDEDUI */
    case 0x0156: return cb->extended_ui; /* CB_GETEXTENDEDUI */
    case 0x0157: return cb->dropped; /* CB_GETDROPPEDSTATE */
    case 0x0158: return rt_cb_lb(cb, 0x01A2, wp, lp); /* CB_FINDSTRINGEXACT */
    case 0x0159: return 0; /* CB_SETLOCALE */
    case 0x015A: return 0x0409; /* CB_GETLOCALE */
    case 0x015B: return rt_cb_lb(cb, 0x018E, wp, lp); /* CB_GETTOPINDEX */
    case 0x015C: return rt_cb_lb(cb, 0x0197, wp, lp); /* CB_SETTOPINDEX */
    case 0x015D: return rt_cb_lb(cb, 0x0193, wp, lp); /* CB_GETHORIZONTALEXTENT */
    case 0x015E: return rt_cb_lb(cb, 0x0194, wp, lp); /* CB_SETHORIZONTALEXTENT */
    case 0x015F: return (uint64_t)rt_cb_drop_w(w, cb); /* CB_GETDROPPEDWIDTH */
    case 0x0160: if ((int64_t)wp < 0) return (uint64_t)-1; /* CB_ERR */ cb->drop_w = (int)RT_MIN(wp, 0x7FFFu); return (uint64_t)rt_cb_drop_w(w, cb); /* CB_SETDROPPEDWIDTH */
    case 0x0161: return rt_cb_lb(cb, 0x01A8, wp, lp); /* CB_INITSTORAGE */
    case 0x0164: { /* CB_GETCOMBOBOXINFO: COMBOBOXINFO cbSize, rcItem, rcButton, stateButton, hwndCombo, hwndItem, hwndList */
        uint8_t *p = (uint8_t *)(uintptr_t)lp;
        if (!p) return 0;
        rt_rect_write(p + 4, rt_rect(2, 2, w->cr.r - w->cr.l - RT_SB_W, cb->edit_h - 2));
        rt_rect_write(p + 20, rt_rect(w->cr.r - w->cr.l - RT_SB_W, 0, w->cr.r - w->cr.l, cb->edit_h));
        uint32_t st = cb->dropped ? 0x8u : 0; memcpy(p + 36, &st, 4);
        memcpy(p + 40, &hwnd, 8); memcpy(p + 48, &cb->edit, 8); memcpy(p + 56, &cb->list, 8);
        return 1;
    }
    case 0x1701: cb->min_visible = (int)wp; return 1; /* CB_SETMINVISIBLE */
    case 0x1702: return (uint64_t)cb->min_visible; /* CB_GETMINVISIBLE */
    case 0x1703: if (cb->edit) return rt_msg_send(cb->edit, 0x1501, 0, lp, true); return 0; /* CB_SETCUEBANNER */
    default: break;
    }
    return rt_def_window_proc(hwnd, msg, wp, lp, true);
}

RT_GUI_API(rt_api_get_combo_box_info) { GRET(rt_wnd(GA(0)) ? rt_msg_send(GA(0), 0x0164, 0, GA(1), true) : 0); }
RT_GUI_API(rt_api_get_list_box_info) { GRET(rt_wnd(GA(0)) ? rt_msg_send(GA(0), 0x01B2, 0, 0, true) : 0); }

/* Messages whose lParam is a string in the sender's character set. */
static bool rt_ctl_string_msg(RtWnd *w, uint32_t msg) {
    if (!w || w->proc == 0) return false;
    RtWndProcC fn = rt_builtin_proc_fn(g_classes[w->cls].proc);
    bool lb = fn == (RtWndProcC)rt_listbox_proc;
    bool cb = fn == (RtWndProcC)rt_combobox_proc;
    bool ed = fn == (RtWndProcC)rt_edit_proc;
    if (ed) return msg == 0x00C2 || msg == 0x1501; /* EM_REPLACESEL, EM_SETCUEBANNER */
    if (lb) {
        bool strings = !((w->style & (LBS_OWNERDRAWFIXED | LBS_OWNERDRAWVARIABLE)) && !(w->style & LBS_HASSTRINGS));
        switch (msg) {
        case 0x0180: case 0x0181: return strings;                  /* LB_ADDSTRING, LB_INSERTSTRING */
        case 0x018F: case 0x01A2: case 0x018C: return strings;     /* LB_FINDSTRING, LB_FINDSTRINGEXACT, LB_SELECTSTRING */
        case 0x018D: return true;                                  /* LB_DIR */
        default: return false;
        }
    }
    if (cb) {
        bool strings = !((w->style & (CBS_OWNERDRAWFIXED | CBS_OWNERDRAWVARIABLE)) && !(w->style & CBS_HASSTRINGS));
        switch (msg) {
        case 0x0143: case 0x014A: return strings;                  /* CB_ADDSTRING, CB_INSERTSTRING */
        case 0x014C: case 0x0158: case 0x014D: return strings;     /* CB_FINDSTRING, CB_FINDSTRINGEXACT, CB_SELECTSTRING */
        case 0x0145: return true;                                  /* CB_DIR */
        default: return false;
        }
    }
    return false;
}

