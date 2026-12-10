/* ============================ comctl32: header and list view ============================
   SysHeader32 is a row of column buttons. Items keep their index; `ord` says in which order
   they are shown. Dragging a divider sends HDN_BEGINTRACK, HDN_TRACK and HDN_ENDTRACK, then
   HDN_ITEMCHANGING/ED for the new width, as classic comctl32 does.

   SysListView32 shows its items in report view (rows under a child header that holds the
   columns' widths and order) or in list view (columns of items, top to bottom). Item state
   changes send LVN_ITEMCHANGING before and LVN_ITEMCHANGED after (Microsoft's pages for the
   two notifications), one pair per item; an item taking the focus takes it from the old one
   with its own pair in between. Owner-data lists (LVS_OWNERDATA) keep only the count and the
   selection and focus states, send only LVN_ITEMCHANGED (the LVN_ITEMCHANGING page says they
   don't send it), and get everything else from LVN_GETDISPINFO.

   Win64 layouts (pointers 8 bytes, NMHDR 24 bytes), checked against MinGW's commctrl.h:
     HDITEM      mask 0, cxy 4, pszText 8, hbm 16, cchTextMax 24, fmt 28, lParam 32,
                 iImage 40, iOrder 44, type 48, pvFilter 56, state 64; 72 bytes
     NMHEADER    hdr, iItem 24, iButton 28, pitem 32; 40 bytes
     NMHDDISPINFO hdr, iItem 24, mask 28, pszText 32, cchTextMax 40, iImage 44, lParam 48; 56
     HDLAYOUT    prc 0, pwpos 8 (WINDOWPOS: hwnd 0, after 8, x 16, y 20, cx 24, cy 28, flags 32)
     HDHITTESTINFO pt 0, flags 8, iItem 12; 16 bytes
     LVITEM      mask 0, iItem 4, iSubItem 8, state 12, stateMask 16, pszText 24,
                 cchTextMax 32, iImage 36, lParam 40, iIndent 48; 88 bytes in all
     LVCOLUMN    mask 0, fmt 4, cx 8, pszText 16, cchTextMax 24, iSubItem 28, iImage 32,
                 iOrder 36, cxMin 40; 56 bytes
     NMLISTVIEW  hdr, iItem 24, iSubItem 28, uNewState 32, uOldState 36, uChanged 40,
                 ptAction 44, lParam 56; 64 bytes (NMITEMACTIVATE adds uKeyFlags 64; 72)
     NMLVDISPINFO hdr, LVITEM 24; 112 bytes
     NMLVKEYDOWN hdr, wVKey 24, flags 26 (packed); 30 bytes
     LVHITTESTINFO pt 0, flags 8, iItem 12, iSubItem 16, iGroup 20; 24 bytes
     LVFINDINFO  flags 0, psz 8, lParam 16, pt 24, vkDirection 32; 40 bytes
     NMLVFINDITEM hdr, iStart 24, lvfi 32; 72 bytes
     NMLVCACHEHINT hdr, iFrom 24, iTo 28; NMLVODSTATECHANGE adds uNewState 32, uOldState 36
     NMLVCUSTOMDRAW NMCUSTOMDRAW (80), clrText 80, clrTextBk 84, iSubItem 88; 136 bytes */

/* ---------------------------------- header ---------------------------------- */
#define RT_HDS_BUTTONS 0x2u
#define RT_HDS_HIDDEN 0x8u
#define RT_HDS_DRAGDROP 0x40u
#define RT_HDS_FULLDRAG 0x80u

#define RT_HDI_WIDTH 0x1u
#define RT_HDI_TEXT 0x2u
#define RT_HDI_FORMAT 0x4u
#define RT_HDI_LPARAM 0x8u
#define RT_HDI_BITMAP 0x10u
#define RT_HDI_IMAGE 0x20u
#define RT_HDI_DI_SETITEM 0x40u
#define RT_HDI_ORDER 0x80u
#define RT_HDI_STATE 0x200u

#define RT_HDF_JUSTIFYMASK 0x3u
#define RT_HDF_RIGHT 0x1u
#define RT_HDF_CENTER 0x2u
#define RT_HDF_SORTDOWN 0x200u
#define RT_HDF_SORTUP 0x400u
#define RT_HDF_IMAGE 0x800u
#define RT_HDF_BITMAP_ON_RIGHT 0x1000u
#define RT_HDF_BITMAP 0x2000u
#define RT_HDF_STRING 0x4000u
#define RT_HDF_OWNERDRAW 0x8000u

#define RT_HHT_NOWHERE 0x1u
#define RT_HHT_ONHEADER 0x2u
#define RT_HHT_ONDIVIDER 0x4u
#define RT_HHT_ONDIVOPEN 0x8u
#define RT_HHT_ABOVE 0x100u
#define RT_HHT_BELOW 0x200u
#define RT_HHT_TORIGHT 0x400u
#define RT_HHT_TOLEFT 0x800u

/* notifications: W, A (each W code is its A code minus 20) */
#define RT_HDN_ITEMCHANGING(u) ((u) ? (uint32_t)-320 : (uint32_t)-300)
#define RT_HDN_ITEMCHANGED(u) ((u) ? (uint32_t)-321 : (uint32_t)-301)
#define RT_HDN_ITEMCLICK(u) ((u) ? (uint32_t)-322 : (uint32_t)-302)
#define RT_HDN_ITEMDBLCLICK(u) ((u) ? (uint32_t)-323 : (uint32_t)-303)
#define RT_HDN_DIVIDERDBLCLICK(u) ((u) ? (uint32_t)-325 : (uint32_t)-305)
#define RT_HDN_BEGINTRACK(u) ((u) ? (uint32_t)-326 : (uint32_t)-306)
#define RT_HDN_ENDTRACK(u) ((u) ? (uint32_t)-327 : (uint32_t)-307)
#define RT_HDN_TRACK(u) ((u) ? (uint32_t)-328 : (uint32_t)-308)
#define RT_HDN_GETDISPINFO(u) ((u) ? (uint32_t)-329 : (uint32_t)-309)

#define RT_I_IMAGENONE (-2)

typedef struct {
    uint16_t *text;          /* NULL for LPSTR_TEXTCALLBACK */
    int cxy, image;
    uint32_t fmt, state;
    uint64_t lparam, hbm;
} RtHdItem;

typedef struct {
    RtCcBase b;
    RtHdItem *items;
    int *ord;                /* ord[k]: index of the item shown k-th from the left */
    int n, cap;
    uint64_t himl;
    int margin;              /* HDM_SETBITMAPMARGIN */
    int pressed;             /* item drawn pushed, or -1 */
    int down;                /* item the left button went down on, or -1 */
    int track;               /* item whose divider is being dragged, or -1 */
    int track_x, track_w, track_cur;
} RtHeader;

static void rt_hd_free(void *p);
/* The header state of `hwnd`, or NULL when it is not a header (the list view keeps a handle
   to its header, which the app can destroy). */
static RtHeader *rt_hd_get(uint64_t hwnd) {
    RtWnd *w = rt_wnd(hwnd);
    return (w && w->ctl && w->ctl_free == rt_hd_free) ? (RtHeader *)w->ctl : NULL;
}
static uint32_t rt_hd_style(RtHeader *h) { RtWnd *w = rt_wnd(h->b.hwnd); return w ? w->style : 0; }

/* The fields of an HDITEM, read from guest memory or about to be written there. */
typedef struct {
    uint32_t mask;
    int cxy, image, order;
    uint16_t *text;          /* owned; NULL with text_cb for LPSTR_TEXTCALLBACK */
    bool text_cb;
    uint32_t fmt, state;
    uint64_t lparam, hbm;
} RtHdSpec;

static void rt_hd_spec_read(RtHdSpec *s, const uint8_t *hdi, bool wide) {
    memset(s, 0, sizeof(*s));
    s->mask = rt_cc_u32(hdi, 0);
    s->cxy = rt_cc_i32(hdi, 4);
    if (s->mask & RT_HDI_TEXT) {
        uint64_t p = rt_cc_u64(hdi, 8);
        s->text_cb = p == RT_TEXTCALLBACK;
        s->text = s->text_cb ? NULL : rt_cc_str(p, wide);
    }
    s->hbm = rt_cc_u64(hdi, 16);
    s->fmt = rt_cc_u32(hdi, 28);
    s->lparam = rt_cc_u64(hdi, 32);
    s->image = rt_cc_i32(hdi, 40);
    s->order = rt_cc_i32(hdi, 44);
    s->state = rt_cc_u32(hdi, 64);
}
/* An HDITEM for a notification in the parent's character set; *tmp holds its text. */
static void rt_hd_spec_write(const RtHdSpec *s, uint8_t *hdi, bool wide, void **tmp) {
    memset(hdi, 0, 72);
    *tmp = NULL;
    rt_cc_set32(hdi, 0, s->mask);
    rt_cc_set32(hdi, 4, (uint32_t)s->cxy);
    if (s->mask & RT_HDI_TEXT) {
        if (s->text_cb) rt_cc_set64(hdi, 8, RT_TEXTCALLBACK);
        else {
            const uint16_t *t = s->text ? s->text : (const uint16_t *)u"";
            *tmp = wide ? (void *)rt_gui_wdup(t, -1) : (void *)rt_gui_w2a(t, -1);
            rt_cc_set64(hdi, 8, (uint64_t)(uintptr_t)*tmp);
            rt_cc_set32(hdi, 24, (uint32_t)rt_wcslen16(t) + 1);
        }
    }
    rt_cc_set64(hdi, 16, s->hbm);
    rt_cc_set32(hdi, 28, s->fmt);
    rt_cc_set64(hdi, 32, s->lparam);
    rt_cc_set32(hdi, 40, (uint32_t)s->image);
    rt_cc_set32(hdi, 44, (uint32_t)s->order);
    rt_cc_set32(hdi, 64, s->state);
}

static uint64_t rt_hd_notify(RtHeader *h, uint32_t code, int item, const RtHdSpec *s) {
    uint8_t nm[40], hdi[72];
    void *tmp = NULL;
    memset(nm, 0, sizeof(nm));
    rt_cc_set32(nm, 24, (uint32_t)item);
    if (s) { rt_hd_spec_write(s, hdi, h->b.unicode, &tmp); rt_cc_set64(nm, 32, (uint64_t)(uintptr_t)hdi); }
    uint64_t r = rt_cc_notify(&h->b, code, nm);
    free(tmp);
    return r;
}
static uint64_t rt_hd_notify_width(RtHeader *h, uint32_t code, int item, int cxy) {
    RtHdSpec s;
    memset(&s, 0, sizeof(s));
    s.mask = RT_HDI_WIDTH;
    s.cxy = cxy;
    return rt_hd_notify(h, code, item, &s);
}

static int rt_hd_order_of(RtHeader *h, int i) {
    for (int k = 0; k < h->n; k++) if (h->ord[k] == i) return k;
    return -1;
}
/* Item i's rectangle in client coordinates. */
static RtRect rt_hd_rect(RtHeader *h, int i) {
    RtRect c = rt_cc_client(h->b.hwnd);
    int x = 0;
    for (int k = 0; k < h->n; k++) {
        int j = h->ord[k];
        if (j == i) return rt_rect(x, 0, x + h->items[j].cxy, c.b);
        x += h->items[j].cxy;
    }
    return rt_rect(0, 0, 0, 0);
}
static int rt_hd_total(RtHeader *h) {
    int x = 0;
    for (int i = 0; i < h->n; i++) x += h->items[i].cxy;
    return x;
}
static int rt_hd_height(RtHeader *h) {
    int fh = rt_cc_font_height(rt_cc_font(h->b.hwnd)) + 4;
    RtImageList *il = rt_il(h->himl);
    if (il && il->cy + 4 > fh) fh = il->cy + 4;
    return fh;
}

/* Text of item i, asking the parent for callback text. Caller frees. */
static uint16_t *rt_hd_text(RtHeader *h, int i) {
    RtHdItem *it = &h->items[i];
    if (it->text) return rt_gui_wdup(it->text, -1);
    uint8_t nm[56];
    memset(nm, 0, sizeof(nm));
    void *buf = rt_gui_xalloc(520);
    rt_cc_set32(nm, 24, (uint32_t)i);
    rt_cc_set32(nm, 28, RT_HDI_TEXT);
    rt_cc_set64(nm, 32, (uint64_t)(uintptr_t)buf);
    rt_cc_set32(nm, 40, 260);
    rt_cc_set64(nm, 48, it->lparam);
    rt_cc_notify(&h->b, RT_HDN_GETDISPINFO(h->b.unicode), nm);
    uint16_t *s = rt_cc_str(rt_cc_u64(nm, 32), h->b.unicode);
    if ((rt_cc_u32(nm, 28) & RT_HDI_DI_SETITEM) && i < h->n && !h->items[i].text) h->items[i].text = rt_gui_wdup(s, -1);
    free(buf);
    return s;
}

/* Move item i to display position `order`. */
static void rt_hd_move(RtHeader *h, int i, int order) {
    int k = rt_hd_order_of(h, i);
    if (k < 0) return;
    if (order < 0) order = 0;
    if (order >= h->n) order = h->n - 1;
    memmove(h->ord + k, h->ord + k + 1, sizeof(int) * (size_t)(h->n - k - 1));
    memmove(h->ord + order + 1, h->ord + order, sizeof(int) * (size_t)(h->n - 1 - order));
    h->ord[order] = i;
}

static void rt_hd_apply(RtHdItem *it, const RtHdSpec *s) {
    if (s->mask & RT_HDI_WIDTH) it->cxy = RT_MAX(s->cxy, 0);
    if (s->mask & RT_HDI_TEXT) { free(it->text); it->text = s->text_cb ? NULL : rt_gui_wdup(s->text, -1); }
    if (s->mask & RT_HDI_FORMAT) it->fmt = s->fmt;
    if (s->mask & RT_HDI_LPARAM) it->lparam = s->lparam;
    if (s->mask & RT_HDI_BITMAP) it->hbm = s->hbm;
    if (s->mask & RT_HDI_IMAGE) it->image = s->image;
    if (s->mask & RT_HDI_STATE) it->state = s->state;
}

/* HDM_INSERTITEM: returns the new index or -1. */
static int rt_hd_insert(RtHeader *h, int idx, const RtHdSpec *s) {
    if (idx < 0 || !s->mask) return -1;
    if (idx > h->n) idx = h->n;
    if (h->n == h->cap) {
        int cap = h->cap ? h->cap * 2 : 8;
        RtHdItem *ni = (RtHdItem *)realloc(h->items, sizeof(RtHdItem) * (size_t)cap);
        if (!ni) { g_last_error = 8; return -1; }
        h->items = ni;
        int *no = (int *)realloc(h->ord, sizeof(int) * (size_t)cap);
        if (!no) { g_last_error = 8; return -1; }
        h->ord = no;
        h->cap = cap;
    }
    int order = (s->mask & RT_HDI_ORDER) ? s->order : -1;
    if (order < 0 || order > h->n) order = idx;
    memmove(h->items + idx + 1, h->items + idx, sizeof(RtHdItem) * (size_t)(h->n - idx));
    for (int k = 0; k < h->n; k++) if (h->ord[k] >= idx) h->ord[k]++;
    memmove(h->ord + order + 1, h->ord + order, sizeof(int) * (size_t)(h->n - order));
    h->ord[order] = idx;
    h->n++;
    RtHdItem *it = &h->items[idx];
    memset(it, 0, sizeof(*it));
    it->text = rt_gui_wdup((const uint16_t *)u"", 0);
    it->image = RT_I_IMAGENONE;
    rt_hd_apply(it, s);
    /* format bits comctl32 sets on insertion */
    if (s->mask & RT_HDI_TEXT) it->fmt |= RT_HDF_STRING;
    if ((s->mask & RT_HDI_BITMAP) && s->hbm) it->fmt |= RT_HDF_BITMAP;
    if (s->mask & RT_HDI_IMAGE) it->fmt |= RT_HDF_IMAGE;
    rt_cc_invalidate(h->b.hwnd);
    return idx;
}
static bool rt_hd_delete(RtHeader *h, int idx) {
    if (idx < 0 || idx >= h->n) return false;
    free(h->items[idx].text);
    memmove(h->items + idx, h->items + idx + 1, sizeof(RtHdItem) * (size_t)(h->n - idx - 1));
    int k = rt_hd_order_of(h, idx);
    memmove(h->ord + k, h->ord + k + 1, sizeof(int) * (size_t)(h->n - k - 1));
    h->n--;
    for (int j = 0; j < h->n; j++) if (h->ord[j] > idx) h->ord[j]--;
    if (h->pressed >= h->n) h->pressed = -1;
    if (h->down >= h->n) h->down = -1;
    if (h->track >= h->n) h->track = -1;
    rt_cc_invalidate(h->b.hwnd);
    return true;
}
/* HDM_SETITEM, with HDN_ITEMCHANGING (which can veto) and HDN_ITEMCHANGED. */
static bool rt_hd_set(RtHeader *h, int idx, const RtHdSpec *s) {
    if (idx < 0 || idx >= h->n) return false;
    uint64_t hwnd = h->b.hwnd;
    if (rt_hd_notify(h, RT_HDN_ITEMCHANGING(h->b.unicode), idx, s)) return false;
    if (rt_hd_get(hwnd) != h || idx >= h->n) return false;
    rt_hd_apply(&h->items[idx], s);
    if (s->mask & RT_HDI_ORDER) rt_hd_move(h, idx, s->order);
    rt_cc_invalidate(hwnd);
    rt_hd_notify(h, RT_HDN_ITEMCHANGED(h->b.unicode), idx, s);
    return true;
}
static bool rt_hd_set_width(RtHeader *h, int idx, int cx) {
    RtHdSpec s;
    memset(&s, 0, sizeof(s));
    s.mask = RT_HDI_WIDTH;
    s.cxy = RT_MAX(cx, 0);
    return rt_hd_set(h, idx, &s);
}
/* HDM_GETITEM */
static bool rt_hd_get_item(RtHeader *h, int idx, uint8_t *hdi, bool wide) {
    if (!hdi || idx < 0 || idx >= h->n) return false;
    uint32_t mask = rt_cc_u32(hdi, 0);
    RtHdItem *it = &h->items[idx];
    if (mask & RT_HDI_WIDTH) rt_cc_set32(hdi, 4, (uint32_t)it->cxy);
    if (mask & RT_HDI_TEXT) {
        uint16_t *s = rt_hd_text(h, idx);
        if (rt_hd_get(h->b.hwnd) == h && idx < h->n) rt_cc_copy_out(rt_cc_u64(hdi, 8), rt_cc_i32(hdi, 24), s, wide);
        free(s);
        if (rt_hd_get(h->b.hwnd) != h || idx >= h->n) return false;
        it = &h->items[idx];
    }
    if (mask & RT_HDI_BITMAP) rt_cc_set64(hdi, 16, it->hbm);
    if (mask & RT_HDI_FORMAT) rt_cc_set32(hdi, 28, it->fmt);
    if (mask & RT_HDI_LPARAM) rt_cc_set64(hdi, 32, it->lparam);
    if (mask & RT_HDI_IMAGE) rt_cc_set32(hdi, 40, (uint32_t)it->image);
    if (mask & RT_HDI_ORDER) rt_cc_set32(hdi, 44, (uint32_t)rt_hd_order_of(h, idx));
    if (mask & RT_HDI_STATE) rt_cc_set32(hdi, 64, it->state);
    return true;
}

/* Hit test: the item under (x, y) or -1, with HHT_* flags. A divider is the 8 pixels
   around an item's right edge; a zero-width item right of it is reached from its right
   half (HHT_ONDIVOPEN). */
static int rt_hd_hit(RtHeader *h, int x, int y, uint32_t *flags) {
    RtRect c = rt_cc_client(h->b.hwnd);
    uint32_t f = 0;
    if (x < 0) f |= RT_HHT_TOLEFT; else if (x >= c.r) f |= RT_HHT_TORIGHT;
    if (y < 0) f |= RT_HHT_ABOVE; else if (y >= c.b) f |= RT_HHT_BELOW;
    if (f) { *flags = f; return -1; }
    int left = 0;
    for (int k = 0; k < h->n; k++) {
        int i = h->ord[k], r = left + h->items[i].cxy;
        if (x >= r - 4 && x < r + 4) {
            if (x >= r) {
                /* hidden items after this divider open from its right half */
                int last = -1;
                for (int j = k + 1; j < h->n && h->items[h->ord[j]].cxy == 0; j++) last = h->ord[j];
                if (last >= 0) { *flags = RT_HHT_ONDIVOPEN; return last; }
            }
            *flags = RT_HHT_ONDIVIDER;
            return i;
        }
        if (x >= left && x < r) { *flags = RT_HHT_ONHEADER; return i; }
        left = r;
    }
    *flags = RT_HHT_NOWHERE;
    return -1;
}

/* ---- header painting ---- */
static void rt_hd_draw_item(RtHeader *h, uint64_t hdc, int i, RtRect r) {
    RtHdItem *it = &h->items[i];
    uint32_t st = rt_hd_style(h);
    bool pushed = h->pressed == i && (st & RT_HDS_BUTTONS);
    if (it->fmt & RT_HDF_OWNERDRAW) {
        /* DRAWITEMSTRUCT: CtlType 0, CtlID 4, itemID 8, itemAction 12, itemState 16,
           hwndItem 24, hDC 32, rcItem 40, itemData 56; 64 bytes */
        uint8_t dis[64];
        memset(dis, 0, sizeof(dis));
        rt_cc_set32(dis, 0, 100); /* ODT_HEADER */
        rt_cc_set32(dis, 4, (uint32_t)rt_cc_id(h->b.hwnd));
        rt_cc_set32(dis, 8, (uint32_t)i);
        rt_cc_set32(dis, 12, 1); /* ODA_DRAWENTIRE */
        rt_cc_set32(dis, 16, pushed ? 1u : 0u); /* ODS_SELECTED */
        rt_cc_set64(dis, 24, h->b.hwnd);
        rt_cc_set64(dis, 32, hdc);
        rt_rect_write(dis + 40, r);
        rt_cc_set64(dis, 56, it->lparam);
        rt_cc_button_face(hdc, r, pushed);
        if (h->b.notify && rt_wnd(h->b.notify)) rt_msg_send(h->b.notify, WM_DRAWITEM, rt_cc_id(h->b.hwnd), (uint64_t)(uintptr_t)dis, true);
        return;
    }
    rt_cc_button_face(hdc, r, pushed);
    int off = pushed ? 1 : 0;
    RtRect a = rt_rect(r.l + h->margin + off, r.t + 2 + off, r.r - h->margin + off, r.b - 2 + off);
    if (a.r <= a.l) return;
    RtImageList *il = rt_il(h->himl);
    if ((it->fmt & RT_HDF_IMAGE) && il && it->image >= 0) {
        int ix = (it->fmt & RT_HDF_BITMAP_ON_RIGHT) ? a.r - il->cx : a.l;
        rt_il_draw(h->himl, it->image, hdc, ix, (r.t + r.b - il->cy) / 2 + off, 0, 0, RT_CLR_NONE, RT_CLR_DEFAULT, RT_ILD_TRANSPARENT);
        if (it->fmt & RT_HDF_BITMAP_ON_RIGHT) a.r -= il->cx + h->margin; else a.l += il->cx + h->margin;
    }
    /* shortcut: HDF_BITMAP items draw only their text, blit it.hbm when an app needs the bitmap */
    RtWnd *w = rt_wnd(h->b.hwnd);
    uint32_t fg = rt_sys_color((w && (w->style & WS_DISABLED)) ? RT_COLOR_GRAYTEXT : RT_COLOR_BTNTEXT);
    uint32_t sort = it->fmt & (RT_HDF_SORTUP | RT_HDF_SORTDOWN);
    if (sort && a.r - a.l > 12) a.r -= 12;
    uint16_t *s = rt_hd_text(h, i);
    int tw = 0;
    rt_cc_text_size(hdc, s, -1, &tw, NULL);
    uint32_t just = it->fmt & RT_HDF_JUSTIFYMASK;
    uint32_t fmt = RT_DT_SINGLELINE | RT_DT_VCENTER | RT_DT_NOPREFIX | RT_DT_END_ELLIPSIS |
                   (just == RT_HDF_RIGHT ? RT_DT_RIGHT : just == RT_HDF_CENTER ? RT_DT_CENTER : 0);
    rt_cc_text(hdc, s, -1, a, fmt, fg);
    free(s);
    if (sort) {
        /* the arrow follows the text, or sits at the right when the text fills the item */
        int tx = just == RT_HDF_RIGHT ? a.r : just == RT_HDF_CENTER ? (a.l + a.r + tw) / 2 : a.l + tw;
        int ax = RT_MIN(tx, a.r) + 2;
        rt_cc_arrow(hdc, rt_rect(ax, a.t, ax + 10, a.b), (it->fmt & RT_HDF_SORTUP) ? 0 : 1, rt_sys_color(RT_COLOR_BTNSHADOW));
    }
}

static void rt_hd_paint(RtHeader *h, uint64_t hdc, RtRect clip) {
    RtRect c = rt_cc_client(h->b.hwnd);
    uint8_t cd[80];
    memset(cd, 0, sizeof(cd));
    rt_cc_set32(cd, 24, RT_CDDS_PREPAINT);
    rt_cc_set64(cd, 32, hdc);
    rt_rect_write(cd + 40, c);
    uint64_t hwnd = h->b.hwnd;
    uint64_t cdr = rt_cc_notify(&h->b, RT_NM_CUSTOMDRAW, cd);
    if (rt_hd_get(hwnd) != h || (cdr & RT_CDRF_SKIPDEFAULT)) return;
    int x = 0;
    for (int k = 0; k < h->n; k++) {
        int i = h->ord[k];
        RtRect r = rt_rect(x, 0, x + h->items[i].cxy, c.b);
        x = r.r;
        if (rt_rect_empty(rt_rect_isect(r, clip))) continue;
        uint64_t idr = 0;
        if (cdr & RT_CDRF_NOTIFYITEMDRAW) {
            memset(cd, 0, sizeof(cd));
            rt_cc_set32(cd, 24, RT_CDDS_ITEMPREPAINT);
            rt_cc_set64(cd, 32, hdc);
            rt_rect_write(cd + 40, r);
            rt_cc_set64(cd, 56, (uint64_t)i);
            rt_cc_set32(cd, 64, h->pressed == i ? RT_CDIS_SELECTED : 0);
            rt_cc_set64(cd, 72, h->items[i].lparam);
            idr = rt_cc_notify(&h->b, RT_NM_CUSTOMDRAW, cd);
            if (rt_hd_get(hwnd) != h || i >= h->n) return;
            if (idr & RT_CDRF_SKIPDEFAULT) continue;
        }
        rt_hd_draw_item(h, hdc, i, r);
        if (rt_hd_get(hwnd) != h || k >= h->n) return;
        if (idr & RT_CDRF_NOTIFYPOSTPAINT) {
            rt_cc_set32(cd, 24, RT_CDDS_ITEMPOSTPAINT);
            rt_cc_notify(&h->b, RT_NM_CUSTOMDRAW, cd);
            if (rt_hd_get(hwnd) != h) return;
        }
    }
    /* the space after the last item is an empty raised face */
    if (x < c.r) rt_cc_button_face(hdc, rt_rect(x, 0, c.r, c.b), false);
    if (cdr & RT_CDRF_NOTIFYPOSTPAINT) {
        memset(cd, 0, sizeof(cd));
        rt_cc_set32(cd, 24, RT_CDDS_POSTPAINT);
        rt_cc_set64(cd, 32, hdc);
        rt_rect_write(cd + 40, c);
        rt_cc_notify(&h->b, RT_NM_CUSTOMDRAW, cd);
    }
}

/* End a divider drag: HDN_ENDTRACK, then the new width with HDN_ITEMCHANGING/ED. */
static void rt_hd_end_track(RtHeader *h, bool apply) {
    int i = h->track, cx = h->track_cur;
    h->track = -1;
    if (g_capture == h->b.hwnd) rt_wnd_set_capture(0);
    if (i < 0 || i >= h->n) return;
    uint64_t hwnd = h->b.hwnd;
    rt_hd_notify_width(h, RT_HDN_ENDTRACK(h->b.unicode), i, cx);
    if (!apply || rt_hd_get(hwnd) != h || i >= h->n || h->items[i].cxy == cx) return;
    rt_hd_set_width(h, i, cx);
}

static void rt_hd_free(void *p) {
    RtHeader *h = (RtHeader *)p;
    for (int i = 0; i < h->n; i++) free(h->items[i].text);
    free(h->items);
    free(h->ord);
    free(h);
}

RT_BUILTIN_WNDPROC(rt_hd_proc)
static uint64_t rt_hd_proc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) return 0;
    RtHeader *h = (RtHeader *)w->ctl;
    if (msg == WM_NCCREATE) {
        h = (RtHeader *)rt_gui_xalloc(sizeof(RtHeader));
        h->b.hwnd = hwnd;
        h->pressed = h->down = h->track = -1;
        h->margin = 6; /* 3 * SM_CXEDGE */
        w->ctl = h;
        w->ctl_free = rt_hd_free;
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    }
    if (!h) return rt_def_window_proc(hwnd, msg, wp, lp, true);
    uint64_t res = 0;
    if (rt_cc_base_msg(&h->b, msg, wp, lp, &res)) return res;
    bool wide = true;
    switch (msg) {
    case WM_CREATE: rt_cc_base_init(&h->b, hwnd, lp); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: case WM_PRINTCLIENT: {
        RtCcPaint p;
        if (rt_cc_paint_begin(hwnd, msg, wp, &p)) {
            rt_hd_paint(h, p.hdc, p.paint);
            rt_cc_paint_end(hwnd, &p);
        }
        return 0;
    }
    case WM_SIZE: case WM_ENABLE: case WM_SYSCOLORCHANGE: case WM_STYLECHANGED: rt_cc_invalidate(hwnd); return 0;
    /* shortcut: the cursor stays an arrow over dividers, show IDC_SIZEWE when apps rely on it */
    case WM_LBUTTONDOWN: {
        int x = RT_GET_X_LPARAM(lp), y = RT_GET_Y_LPARAM(lp);
        uint32_t f;
        int i = rt_hd_hit(h, x, y, &f);
        if (i >= 0 && (f & (RT_HHT_ONDIVIDER | RT_HHT_ONDIVOPEN))) {
            int cx = h->items[i].cxy;
            if (rt_hd_notify_width(h, RT_HDN_BEGINTRACK(h->b.unicode), i, cx)) return 0;
            if (rt_hd_get(hwnd) != h || i >= h->n) return 0;
            h->track = i; h->track_x = x; h->track_w = cx; h->track_cur = cx;
            rt_wnd_set_capture(hwnd);
        } else if (i >= 0) {
            h->down = i;
            if (rt_hd_style(h) & RT_HDS_BUTTONS) { h->pressed = i; rt_cc_invalidate_rect(hwnd, rt_hd_rect(h, i)); }
            rt_wnd_set_capture(hwnd);
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        int x = RT_GET_X_LPARAM(lp), y = RT_GET_Y_LPARAM(lp);
        if (h->track >= 0) {
            int cx = RT_MAX(0, h->track_w + x - h->track_x);
            if (cx == h->track_cur) return 0;
            h->track_cur = cx;
            int i = h->track;
            /* Without HDS_FULLDRAG the width changes when the drag ends.
               shortcut: no tracking line is drawn meanwhile, draw the XOR line when apps need it */
            if (rt_hd_notify_width(h, RT_HDN_TRACK(h->b.unicode), i, cx)) {
                if (rt_hd_get(hwnd) == h) rt_hd_end_track(h, true); /* TRUE ends the tracking */
                return 0;
            }
            if (rt_hd_get(hwnd) == h && (rt_hd_style(h) & RT_HDS_FULLDRAG) && h->track == i) rt_hd_set_width(h, i, cx);
        } else if (h->down >= 0 && (rt_hd_style(h) & RT_HDS_BUTTONS)) {
            uint32_t f;
            int i = rt_hd_hit(h, x, y, &f);
            int p = (i == h->down && (f & RT_HHT_ONHEADER)) ? i : -1;
            if (p != h->pressed) { h->pressed = p; rt_cc_invalidate_rect(hwnd, rt_hd_rect(h, h->down)); }
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        if (h->track >= 0) { rt_hd_end_track(h, true); return 0; }
        int d = h->down;
        h->down = -1;
        if (h->pressed >= 0) { rt_cc_invalidate_rect(hwnd, rt_hd_rect(h, h->pressed)); h->pressed = -1; }
        if (g_capture == hwnd) rt_wnd_set_capture(0);
        if (d < 0) return 0;
        uint32_t f;
        int i = rt_hd_hit(h, RT_GET_X_LPARAM(lp), RT_GET_Y_LPARAM(lp), &f);
        if (i == d && (f & RT_HHT_ONHEADER)) rt_hd_notify(h, RT_HDN_ITEMCLICK(h->b.unicode), i, NULL);
        return 0;
    }
    case WM_LBUTTONDBLCLK: {
        uint32_t f;
        int i = rt_hd_hit(h, RT_GET_X_LPARAM(lp), RT_GET_Y_LPARAM(lp), &f);
        if (i < 0) return 0;
        if (f & (RT_HHT_ONDIVIDER | RT_HHT_ONDIVOPEN)) rt_hd_notify(h, RT_HDN_DIVIDERDBLCLICK(h->b.unicode), i, NULL);
        else if ((f & RT_HHT_ONHEADER) && (rt_hd_style(h) & RT_HDS_BUTTONS)) rt_hd_notify(h, RT_HDN_ITEMDBLCLICK(h->b.unicode), i, NULL);
        return 0;
    }
    case WM_RBUTTONUP: rt_cc_notify_simple(&h->b, RT_NM_RCLICK); return 0;
    case WM_CAPTURECHANGED:
        if (lp != hwnd) {
            if (h->track >= 0) rt_hd_end_track(h, false);
            if (h->pressed >= 0) rt_cc_invalidate_rect(hwnd, rt_hd_rect(h, h->pressed));
            h->pressed = h->down = -1;
        }
        return 0;

    /* ---- HDM_* ---- */
    case 0x1200u: return (uint64_t)h->n; /* HDM_GETITEMCOUNT */
    case 0x1201u: wide = false; /* fall through: HDM_INSERTITEMA */
    case 0x120Au: { /* HDM_INSERTITEMW */
        if (!lp) return (uint64_t)-1;
        RtHdSpec s;
        rt_hd_spec_read(&s, (const uint8_t *)(uintptr_t)lp, wide);
        int r = rt_hd_insert(h, (int)wp, &s);
        free(s.text);
        return (uint64_t)(int64_t)r;
    }
    case 0x1202u: return rt_hd_delete(h, (int)wp); /* HDM_DELETEITEM */
    case 0x1203u: wide = false; /* fall through: HDM_GETITEMA */
    case 0x120Bu: return rt_hd_get_item(h, (int)wp, (uint8_t *)(uintptr_t)lp, wide); /* HDM_GETITEMW */
    case 0x1204u: wide = false; /* fall through: HDM_SETITEMA */
    case 0x120Cu: { /* HDM_SETITEMW */
        if (!lp) return 0;
        RtHdSpec s;
        rt_hd_spec_read(&s, (const uint8_t *)(uintptr_t)lp, wide);
        bool ok = rt_hd_set(h, (int)wp, &s);
        free(s.text);
        return ok;
    }
    case 0x1205u: { /* HDM_LAYOUT */
        uint8_t *lay = (uint8_t *)(uintptr_t)lp;
        if (!lay || !rt_cc_u64(lay, 0) || !rt_cc_u64(lay, 8)) return 0;
        uint8_t *prc = (uint8_t *)(uintptr_t)rt_cc_u64(lay, 0), *pos = (uint8_t *)(uintptr_t)rt_cc_u64(lay, 8);
        RtRect r = rt_rect_read(prc);
        int cy = (rt_hd_style(h) & RT_HDS_HIDDEN) ? 0 : rt_hd_height(h);
        memset(pos, 0, 40);
        rt_cc_set64(pos, 0, hwnd);
        rt_cc_set32(pos, 16, (uint32_t)r.l);
        rt_cc_set32(pos, 20, (uint32_t)r.t);
        rt_cc_set32(pos, 24, (uint32_t)(r.r - r.l));
        rt_cc_set32(pos, 28, (uint32_t)cy);
        rt_cc_set32(pos, 32, SWP_NOZORDER);
        r.t += cy;
        rt_rect_write(prc, r);
        return 1;
    }
    case 0x1206u: { /* HDM_HITTEST */
        uint8_t *ht = (uint8_t *)(uintptr_t)lp;
        if (!ht) return (uint64_t)-1;
        uint32_t f;
        int i = rt_hd_hit(h, rt_cc_i32(ht, 0), rt_cc_i32(ht, 4), &f);
        rt_cc_set32(ht, 8, f);
        rt_cc_set32(ht, 12, (uint32_t)i);
        return (uint64_t)(int64_t)i;
    }
    case 0x1207u: /* HDM_GETITEMRECT */
        if (!lp || (int)wp < 0 || (int)wp >= h->n) return 0;
        rt_rect_write((void *)(uintptr_t)lp, rt_hd_rect(h, (int)wp));
        return 1;
    case 0x1208u: { /* HDM_SETIMAGELIST */
        /* shortcut: HDSIL_STATE lists are refused, keep one when apps put check boxes in headers */
        if (wp != 0) return 0;
        uint64_t o = h->himl;
        h->himl = lp;
        rt_cc_invalidate(hwnd);
        return o;
    }
    case 0x1209u: return wp == 0 ? h->himl : 0; /* HDM_GETIMAGELIST */
    case 0x120Fu: return ((int)wp >= 0 && (int)wp < h->n) ? (uint64_t)h->ord[wp] : wp; /* HDM_ORDERTOINDEX */
    case 0x1211u: /* HDM_GETORDERARRAY */
        if (!lp || (int)wp < h->n) { g_last_error = 122; return 0; }
        memcpy((void *)(uintptr_t)lp, h->ord, sizeof(int) * (size_t)h->n);
        return 1;
    case 0x1212u: { /* HDM_SETORDERARRAY */
        const int32_t *o = (const int32_t *)(uintptr_t)lp;
        if (!o || (int)wp != h->n) return 0;
        for (int k = 0; k < h->n; k++) {
            if (o[k] < 0 || o[k] >= h->n) return 0;
            for (int j = 0; j < k; j++) if (o[j] == o[k]) return 0;
        }
        memcpy(h->ord, o, sizeof(int) * (size_t)h->n);
        rt_cc_invalidate(hwnd);
        return 1;
    }
    case 0x1214u: { int o = h->margin; h->margin = (int)wp; rt_cc_invalidate(hwnd); return (uint64_t)o; } /* HDM_SETBITMAPMARGIN */
    case 0x1215u: return (uint64_t)h->margin; /* HDM_GETBITMAPMARGIN */
    default:
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    }
}

static void rt_cc_register_header(void) {
    rt_cc_register((const uint16_t *)u"SysHeader32", rt_hd_proc, rt_hd_proc_entry, CS_DBLCLKS, 0);
}

/* -------------------------------- list view -------------------------------- */
#define RT_LVS_REPORT 0x1u
#define RT_LVS_LIST 0x3u
#define RT_LVS_TYPEMASK 0x3u
#define RT_LVS_SINGLESEL 0x4u
#define RT_LVS_SHOWSELALWAYS 0x8u
#define RT_LVS_SORTASCENDING 0x10u
#define RT_LVS_SORTDESCENDING 0x20u
#define RT_LVS_SHAREIMAGELISTS 0x40u
#define RT_LVS_EDITLABELS 0x200u
#define RT_LVS_OWNERDRAWFIXED 0x400u
#define RT_LVS_OWNERDATA 0x1000u
#define RT_LVS_NOCOLUMNHEADER 0x4000u
#define RT_LVS_NOSORTHEADER 0x8000u

#define RT_LVS_EX_GRIDLINES 0x1u
#define RT_LVS_EX_CHECKBOXES 0x4u
#define RT_LVS_EX_HEADERDRAGDROP 0x10u
#define RT_LVS_EX_FULLROWSELECT 0x20u

#define RT_LVIF_TEXT 0x1u
#define RT_LVIF_IMAGE 0x2u
#define RT_LVIF_PARAM 0x4u
#define RT_LVIF_STATE 0x8u
#define RT_LVIF_INDENT 0x10u
#define RT_LVIF_DI_SETITEM 0x1000u

#define RT_LVIS_FOCUSED 0x1u
#define RT_LVIS_SELECTED 0x2u
#define RT_LVIS_CUT 0x4u
#define RT_LVIS_DROPHILITED 0x8u
#define RT_LVIS_OVERLAYMASK 0xF00u
#define RT_LVIS_STATEIMAGEMASK 0xF000u
#define RT_LV_OD_STATES 0xFu    /* the states an owner-data list keeps itself */

#define RT_LVNI_FOCUSED 0x1u
#define RT_LVNI_SELECTED 0x2u
#define RT_LVNI_CUT 0x4u
#define RT_LVNI_DROPHILITED 0x8u
#define RT_LVNI_ABOVE 0x100u
#define RT_LVNI_BELOW 0x200u
#define RT_LVNI_TOLEFT 0x400u
#define RT_LVNI_TORIGHT 0x800u

#define RT_LVIR_BOUNDS 0
#define RT_LVIR_ICON 1
#define RT_LVIR_LABEL 2
#define RT_LVIR_SELECTBOUNDS 3

#define RT_LVHT_NOWHERE 0x1u
#define RT_LVHT_ONITEMICON 0x2u
#define RT_LVHT_ONITEMLABEL 0x4u
#define RT_LVHT_ONITEMSTATEICON 0x8u
#define RT_LVHT_ABOVE 0x8u
#define RT_LVHT_BELOW 0x10u
#define RT_LVHT_TORIGHT 0x20u
#define RT_LVHT_TOLEFT 0x40u
#define RT_LVHT_ONITEM (RT_LVHT_ONITEMICON | RT_LVHT_ONITEMLABEL | RT_LVHT_ONITEMSTATEICON)

#define RT_LVCF_FMT 0x1u
#define RT_LVCF_WIDTH 0x2u
#define RT_LVCF_TEXT 0x4u
#define RT_LVCF_SUBITEM 0x8u
#define RT_LVCF_IMAGE 0x10u
#define RT_LVCF_ORDER 0x20u
#define RT_LVCF_MINWIDTH 0x40u

#define RT_LVFI_PARAM 0x1u
#define RT_LVFI_STRING 0x2u
#define RT_LVFI_SUBSTRING 0x4u
#define RT_LVFI_PARTIAL 0x8u
#define RT_LVFI_WRAP 0x20u

#define RT_LVKF_ALT 0x1u
#define RT_LVKF_CONTROL 0x2u
#define RT_LVKF_SHIFT 0x4u

#define RT_MK_SHIFT 0x4u
#define RT_MK_CONTROL 0x8u

/* notifications; the A and W forms differ only where text travels */
#define RT_LVN_ITEMCHANGING ((uint32_t)-100)
#define RT_LVN_ITEMCHANGED ((uint32_t)-101)
#define RT_LVN_INSERTITEM ((uint32_t)-102)
#define RT_LVN_DELETEITEM ((uint32_t)-103)
#define RT_LVN_DELETEALLITEMS ((uint32_t)-104)
#define RT_LVN_BEGINLABELEDIT(u) ((u) ? (uint32_t)-175 : (uint32_t)-105)
#define RT_LVN_ENDLABELEDIT(u) ((u) ? (uint32_t)-176 : (uint32_t)-106)
#define RT_LVN_COLUMNCLICK ((uint32_t)-108)
#define RT_LVN_BEGINDRAG ((uint32_t)-109)
#define RT_LVN_BEGINRDRAG ((uint32_t)-111)
#define RT_LVN_ODCACHEHINT ((uint32_t)-113)
#define RT_LVN_ITEMACTIVATE ((uint32_t)-114)
#define RT_LVN_GETDISPINFO(u) ((u) ? (uint32_t)-177 : (uint32_t)-150)
#define RT_LVN_ODFINDITEM(u) ((u) ? (uint32_t)-179 : (uint32_t)-152)
#define RT_LVN_KEYDOWN ((uint32_t)-155)

/* views (LV_VIEW_*, the same numbers as the LVS_ view styles) */
#define RT_LV_VIEW_ICON 0u
#define RT_LV_VIEW_DETAILS 1u
#define RT_LV_VIEW_SMALLICON 2u
#define RT_LV_VIEW_LIST 3u

/* LPSTR_TEXTCALLBACK in an item's text slots */
static uint16_t k_lv_cb_mark[1];
#define RT_LV_CB k_lv_cb_mark

typedef struct {
    uint16_t **sub;          /* text by column, sub[0] the label: NULL empty, RT_LV_CB callback */
    int nsub;
    int image, indent;
    uint32_t state;
    uint64_t lparam;
} RtLvItem;

typedef struct { uint32_t fmt; int cxmin; } RtLvCol;

typedef struct {
    RtCcBase b;
    uint64_t header;
    RtLvItem **items;        /* NULL for owner-data lists */
    uint8_t *odstate;        /* owner data: each item's RT_LV_OD_STATES */
    int count, cap;
    RtLvCol *cols;           /* parallel to the header's items */
    int ncols, capcols;
    uint32_t view, ex_style, cb_mask;
    int focus, mark, hot;
    int top;                 /* report: first row shown; list: first column shown */
    int xoff;                /* report: horizontal scroll in pixels */
    int row_h, hdr_h;
    int list_cx, list_auto;  /* list view column width: set, or measured */
    bool list_cx_set, list_dirty;
    uint64_t himl_normal, himl_small, himl_state;
    uint32_t bk, fg, text_bk;
    bool focused;
    /* mouse */
    bool ldown, rdown, dragging;
    int down_x, down_y, down_item, defer_sel;
    bool down_was_focus;
    /* incremental search */
    uint16_t search[64];
    int nsearch;
    uint32_t search_time;
    /* label editing */
    uint64_t edit;
    int edit_item;
    uint64_t edit_proc;
    bool edit_unicode;
} RtList;

static void rt_lv_free(void *p);
static RtList *rt_lv_get(uint64_t hwnd) {
    RtWnd *w = rt_wnd(hwnd);
    return (w && w->ctl && w->ctl_free == rt_lv_free) ? (RtList *)w->ctl : NULL;
}
static uint32_t rt_lv_style(RtList *l) { RtWnd *w = rt_wnd(l->b.hwnd); return w ? w->style : 0; }
static bool rt_lv_report(RtList *l) { return l->view == RT_LV_VIEW_DETAILS; }
/* The list still exists and item i is still the item `it` (NULL: any item at i). */
static bool rt_lv_same(RtList *l, uint64_t hwnd, int i, const RtLvItem *it) {
    return rt_lv_get(hwnd) == l && i >= 0 && i < l->count && (!it || !l->items || l->items[i] == it);
}
static uint32_t rt_lv_st(RtList *l, int i) { return l->items ? l->items[i]->state : l->odstate[i]; }
static void rt_lv_put(RtList *l, int i, uint32_t s) {
    if (l->items) l->items[i]->state = s; else l->odstate[i] = (uint8_t)(s & RT_LV_OD_STATES);
}

/* ---- storage ---- */
static bool rt_lv_reserve(RtList *l, int n) {
    if (n <= l->cap) return true;
    int cap = l->cap ? l->cap : 16;
    while (cap < n) cap *= 2;
    if (l->items) {
        RtLvItem **ni = (RtLvItem **)realloc(l->items, sizeof(RtLvItem *) * (size_t)cap);
        if (!ni) return false;
        l->items = ni;
    } else {
        uint8_t *ns = (uint8_t *)realloc(l->odstate, (size_t)cap);
        if (!ns) return false;
        l->odstate = ns;
    }
    l->cap = cap;
    return true;
}
static void rt_lv_text_free(uint16_t *s) { if (s != RT_LV_CB) free(s); }
static void rt_lv_item_free(RtLvItem *it) {
    for (int k = 0; k < it->nsub; k++) rt_lv_text_free(it->sub[k]);
    free(it->sub);
    free(it);
}
/* Set column `sub`'s text (taking `s`), growing the item's slots. */
static void rt_lv_set_sub(RtLvItem *it, int sub, uint16_t *s) {
    if (sub >= it->nsub) {
        uint16_t **ns = (uint16_t **)realloc(it->sub, sizeof(uint16_t *) * (size_t)(sub + 1));
        if (!ns) rt_trap("out of memory in a list view");
        for (int k = it->nsub; k <= sub; k++) ns[k] = NULL;
        it->sub = ns;
        it->nsub = sub + 1;
    }
    rt_lv_text_free(it->sub[sub]);
    it->sub[sub] = s;
}
/* Text from a guest pointer: RT_LV_CB for LPSTR_TEXTCALLBACK. */
static uint16_t *rt_lv_text_arg(uint64_t p, bool wide) { return p == RT_TEXTCALLBACK ? RT_LV_CB : rt_cc_str(p, wide); }

/* ---- metrics ---- */
static uint64_t rt_lv_himl(RtList *l) { return l->view == RT_LV_VIEW_ICON ? l->himl_normal : l->himl_small; }
static int rt_lv_icon_w(RtList *l) { RtImageList *il = rt_il(rt_lv_himl(l)); return il ? il->cx : 0; }
static int rt_lv_state_w(RtList *l) {
    RtImageList *sl = rt_il(l->himl_state);
    if (sl) return sl->cx;
    return (l->ex_style & RT_LVS_EX_CHECKBOXES) ? 16 : 0;
}
static void rt_lv_measure(RtList *l) {
    int h = rt_cc_font_height(rt_cc_font(l->b.hwnd)) + 2;
    RtImageList *il = rt_il(rt_lv_himl(l)), *sl = rt_il(l->himl_state);
    if (il && il->cy > h) h = il->cy;
    if (sl && sl->cy > h) h = sl->cy;
    if ((l->ex_style & RT_LVS_EX_CHECKBOXES) && h < 16) h = 16;
    l->row_h = RT_MAX(h, 1);
    l->list_dirty = true;
}
static int rt_lv_per_page(RtList *l) {
    RtRect c = rt_cc_client(l->b.hwnd);
    return RT_MAX(1, (c.b - l->hdr_h) / l->row_h);
}
static int rt_lv_per_col(RtList *l) {
    RtRect c = rt_cc_client(l->b.hwnd);
    return RT_MAX(1, c.b / l->row_h);
}
/* Column `col`'s horizontal extent in client coordinates (report view). */
static bool rt_lv_col_span(RtList *l, int col, int *x0, int *x1) {
    RtHeader *h = rt_hd_get(l->header);
    if (!h || col < 0 || col >= h->n) return false;
    RtRect r = rt_hd_rect(h, col);
    *x0 = r.l - l->xoff;
    *x1 = r.r - l->xoff;
    return true;
}
static int rt_lv_total(RtList *l) { RtHeader *h = rt_hd_get(l->header); return h ? rt_hd_total(h) : 0; }
static int rt_lv_ncols(RtList *l) { RtHeader *h = rt_hd_get(l->header); return h ? RT_MIN(h->n, l->ncols) : 0; }

/* Fields of item i (`mask`: LVIF_TEXT for column `sub`, LVIF_IMAGE, LVIF_PARAM, LVIF_INDENT),
   asking the parent with LVN_GETDISPINFO for the ones it keeps. o->text is the caller's.
   Returns false when the list or the item went away meanwhile. */
typedef struct { uint16_t *text; int image, indent; uint64_t lparam; uint32_t state; } RtLvInfo;
static bool rt_lv_info(RtList *l, int i, int sub, uint32_t mask, RtLvInfo *o) {
    memset(o, 0, sizeof(*o));
    RtLvItem *it = l->items ? l->items[i] : NULL;
    uint32_t cb = 0;
    if (it) {
        o->image = it->image; o->indent = it->indent; o->lparam = it->lparam; o->state = it->state;
        if (mask & RT_LVIF_TEXT) {
            uint16_t *s = sub < it->nsub ? it->sub[sub] : NULL;
            /* a subitem nobody set takes the item's own kind: the parent supplies the subitems of
               a LPSTR_TEXTCALLBACK item too (7-Zip fills every column that way) */
            if (!s && sub > 0 && it->nsub > 0 && it->sub[0] == RT_LV_CB) s = RT_LV_CB;
            if (s == RT_LV_CB) cb |= RT_LVIF_TEXT;
            else o->text = rt_gui_wdup(s ? s : (const uint16_t *)u"", -1);
        }
        if ((mask & RT_LVIF_IMAGE) && sub == 0 && it->image == RT_I_IMAGECALLBACK) cb |= RT_LVIF_IMAGE;
    } else {
        o->state = l->odstate[i];
        cb = mask & (sub ? RT_LVIF_TEXT : (RT_LVIF_TEXT | RT_LVIF_IMAGE | RT_LVIF_PARAM | RT_LVIF_INDENT));
    }
    if (!cb) return true;
    uint8_t nm[112];
    memset(nm, 0, sizeof(nm));
    uint8_t *v = nm + 24;
    rt_cc_set32(v, 0, cb);
    rt_cc_set32(v, 4, (uint32_t)i);
    rt_cc_set32(v, 8, (uint32_t)sub);
    rt_cc_set32(v, 12, o->state);
    void *buf = NULL;
    if (cb & RT_LVIF_TEXT) {
        buf = rt_gui_xalloc(520);
        rt_cc_set64(v, 24, (uint64_t)(uintptr_t)buf);
        rt_cc_set32(v, 32, 260);
    }
    rt_cc_set32(v, 36, (uint32_t)o->image);
    rt_cc_set64(v, 40, o->lparam);
    rt_cc_set32(v, 48, (uint32_t)o->indent);
    uint64_t hwnd = l->b.hwnd;
    bool wide = l->b.unicode;
    rt_cc_notify(&l->b, RT_LVN_GETDISPINFO(wide), nm);
    if (cb & RT_LVIF_TEXT) o->text = rt_cc_str(rt_cc_u64(v, 24), wide);
    if (cb & RT_LVIF_IMAGE) o->image = rt_cc_i32(v, 36);
    if (cb & RT_LVIF_PARAM) o->lparam = rt_cc_u64(v, 40);
    if (cb & RT_LVIF_INDENT) o->indent = rt_cc_i32(v, 48);
    free(buf);
    bool alive = rt_lv_same(l, hwnd, i, it);
    if (alive && it && (rt_cc_u32(v, 0) & RT_LVIF_DI_SETITEM)) {
        /* the parent asks the list to keep the answer */
        if (cb & RT_LVIF_TEXT) rt_lv_set_sub(it, sub, rt_gui_wdup(o->text, -1));
        if (cb & RT_LVIF_IMAGE) it->image = o->image;
    }
    return alive;
}
static uint16_t *rt_lv_text(RtList *l, int i, int sub) {
    RtLvInfo inf;
    rt_lv_info(l, i, sub, RT_LVIF_TEXT, &inf);
    return inf.text;
}

/* Width of the widest label, for list view columns that were not given a width. */
static int rt_lv_list_cx(RtList *l) {
    if (l->list_cx_set) return l->list_cx;
    if (!l->list_dirty) return l->list_auto;
    int w = 0;
    if (!l->items) w = rt_cc_font_height(rt_cc_font(l->b.hwnd)) * 8; /* shortcut: owner-data lists get a fixed width, measure the visible items when apps need it */
    else {
        uint64_t hwnd = l->b.hwnd;
        uint64_t hdc = rt_gdi_create_compatible_dc(0);
        if (hdc) rt_gdi_select(hdc, rt_cc_font(hwnd));
        for (int i = 0; hdc && i < l->count; i++) {
            uint16_t *s = rt_lv_text(l, i, 0);
            int tw = 0;
            rt_cc_text_size(hdc, s, -1, &tw, NULL);
            free(s);
            if (rt_lv_get(hwnd) != l) break;
            w = RT_MAX(w, tw);
        }
        if (hdc) { rt_gdi_lock(); rt_dc_free(hdc); rt_gdi_unlock(); }
        if (rt_lv_get(hwnd) != l) return 100;
    }
    l->list_auto = RT_MAX(rt_lv_state_w(l) + rt_lv_icon_w(l) + w + 12, 16);
    l->list_dirty = false;
    return l->list_auto;
}
static int rt_lv_vis_cols(RtList *l) {
    RtRect c = rt_cc_client(l->b.hwnd);
    return RT_MAX(1, c.r / RT_MAX(rt_lv_list_cx(l), 1));
}

/* ---- item geometry ----
   Report view: the state image and the small icon start column 0 (after the indent), the
   label fills the rest of the column, and the text part of the label (what a selection
   highlights) is the text plus 2 pixels on each side. List view: the same pieces, with a
   label as wide as its text, in columns `list_cx` wide. */
typedef struct { RtRect bounds, state, icon, label, text; } RtLvRects;
/* The rectangles of item i, whose label is `tw` pixels wide and indented `indent` images. */
static void rt_lv_layout(RtList *l, int i, int tw, int indent, RtLvRects *o) {
    int h = l->row_h, sw = rt_lv_state_w(l), iw = rt_lv_icon_w(l);
    int ind = RT_MAX(indent, 0) * iw;
    if (rt_lv_report(l)) {
        int y = l->hdr_h + (i - l->top) * h;
        int x0, x1;
        if (!rt_lv_col_span(l, 0, &x0, &x1)) x0 = x1 = -l->xoff;
        o->bounds = rt_rect(-l->xoff, y, rt_lv_total(l) - l->xoff, y + h);
        o->state = rt_rect(x0 + ind, y, x0 + ind + sw, y + h);
        o->icon = rt_rect(o->state.r, y, o->state.r + iw, y + h);
        o->label = rt_rect(o->icon.r, y, RT_MAX(o->icon.r, x1), y + h);
        o->text = rt_rect(o->label.l, y, RT_MIN(o->label.r, o->label.l + tw + 4), y + h);
    } else {
        /* shortcut: icon and small icon views lay out as list view, arrange icons in rows when apps need them */
        int per = rt_lv_per_col(l), cx = rt_lv_list_cx(l);
        int x = (i / per - l->top) * cx, y = (i % per) * h;
        o->state = rt_rect(x + ind, y, x + ind + sw, y + h);
        o->icon = rt_rect(o->state.r, y, o->state.r + iw, y + h);
        o->label = rt_rect(o->icon.r, y, RT_MAX(o->icon.r, RT_MIN(x + cx, o->icon.r + tw + 4)), y + h);
        o->text = o->label;
        o->bounds = rt_rect(x, y, o->label.r, y + h);
    }
}
static int rt_lv_label_w(RtList *l, uint64_t hdc, const uint16_t *s) {
    int tw = 0;
    if (hdc) rt_cc_text_size(hdc, s, -1, &tw, NULL);
    else tw = rt_cc_font_width(rt_cc_font(l->b.hwnd), s, -1);
    return tw;
}
static void rt_lv_rects(RtList *l, int i, uint64_t hdc, RtLvRects *o) {
    RtLvInfo inf;
    rt_lv_info(l, i, 0, RT_LVIF_TEXT | RT_LVIF_INDENT, &inf);
    int tw = rt_lv_label_w(l, hdc, inf.text);
    free(inf.text);
    rt_lv_layout(l, i, tw, inf.indent, o);
}
static RtRect rt_lv_sel_rect(RtList *l, const RtLvRects *r) {
    if (rt_lv_report(l) && (l->ex_style & RT_LVS_EX_FULLROWSELECT)) return rt_rect(r->icon.l, r->bounds.t, r->bounds.r, r->bounds.b);
    return rt_rect(r->icon.l, r->bounds.t, r->text.r, r->bounds.b);
}
/* The column under x in report view, or -1. */
static int rt_lv_col_at(RtList *l, int x) {
    int n = rt_lv_ncols(l);
    for (int c = 0; c < n; c++) {
        int x0, x1;
        if (rt_lv_col_span(l, c, &x0, &x1) && x >= x0 && x < x1) return c;
    }
    return -1;
}

/* Hit test. With `cells`, a point anywhere on a report row's columns hits it (as
   LVM_SUBITEMHITTEST does). */
static int rt_lv_hit(RtList *l, int x, int y, uint32_t *flags, int *sub, bool cells) {
    RtRect c = rt_cc_client(l->b.hwnd);
    uint32_t f = 0;
    *sub = 0;
    if (x < 0) f |= RT_LVHT_TOLEFT; else if (x >= c.r) f |= RT_LVHT_TORIGHT;
    if (y < 0) f |= RT_LVHT_ABOVE; else if (y >= c.b) f |= RT_LVHT_BELOW;
    if (f) { *flags = f; return -1; }
    int i = -1;
    bool report = rt_lv_report(l);
    if (report) { if (y >= l->hdr_h) i = l->top + (y - l->hdr_h) / l->row_h; }
    else {
        int per = rt_lv_per_col(l), row = y / l->row_h;
        if (row < per) i = (x / RT_MAX(rt_lv_list_cx(l), 1) + l->top) * per + row;
    }
    if (i < 0 || i >= l->count) { *flags = RT_LVHT_NOWHERE; return -1; }
    RtLvRects r;
    rt_lv_rects(l, i, 0, &r);
    if (rt_rect_has(r.state, x, y)) f = RT_LVHT_ONITEMSTATEICON;
    else if (rt_rect_has(r.icon, x, y)) f = RT_LVHT_ONITEMICON;
    else if (rt_rect_has(report ? r.label : r.text, x, y)) f = RT_LVHT_ONITEMLABEL;
    else if (report && (cells || (l->ex_style & RT_LVS_EX_FULLROWSELECT)) && rt_rect_has(r.bounds, x, y)) f = RT_LVHT_ONITEMLABEL;
    if (report) *sub = RT_MAX(rt_lv_col_at(l, x), 0);
    if (!f) { *flags = RT_LVHT_NOWHERE; return -1; }
    *flags = f;
    return i;
}

/* ---- the header in report view, and scrolling ---- */
static void rt_lv_layout_header(RtList *l) {
    RtWnd *hw = rt_wnd(l->header);
    if (!hw) { l->hdr_h = 0; return; }
    if (!rt_lv_report(l) || (rt_lv_style(l) & RT_LVS_NOCOLUMNHEADER)) {
        l->hdr_h = 0;
        if (hw->style & WS_VISIBLE) rt_wnd_show(hw, 0);
        return;
    }
    RtRect c = rt_cc_client(l->b.hwnd);
    uint8_t rc[16], pos[40], lay[16];
    rt_rect_write(rc, rt_rect(-l->xoff, 0, c.r, c.b));
    rt_cc_set64(lay, 0, (uint64_t)(uintptr_t)rc);
    rt_cc_set64(lay, 8, (uint64_t)(uintptr_t)pos);
    memset(pos, 0, sizeof(pos));
    rt_msg_send(l->header, 0x1205u /* HDM_LAYOUT */, 0, (uint64_t)(uintptr_t)lay, true);
    hw = rt_wnd(l->header);
    if (!hw) return;
    l->hdr_h = rt_cc_i32(pos, 28);
    rt_wnd_set_pos(hw, 0, rt_cc_i32(pos, 16), rt_cc_i32(pos, 20), rt_cc_i32(pos, 24), l->hdr_h, SWP_NOZORDER | SWP_NOACTIVATE);
    hw = rt_wnd(l->header);
    if (hw && !(hw->style & WS_VISIBLE)) rt_wnd_show(hw, 5);
}

/* Keep `top` and `xoff` in range and the scroll bars' state in step with them. */
static void rt_lv_update_scroll(RtList *l) {
    RtRect c = rt_cc_client(l->b.hwnd);
    RtWnd *w = rt_wnd(l->b.hwnd);
    int old_x = l->xoff;
    if (rt_lv_report(l)) {
        int page = rt_lv_per_page(l), total = rt_lv_total(l);
        l->top = RT_MAX(0, RT_MIN(l->top, l->count - page));
        l->xoff = RT_MAX(0, RT_MIN(l->xoff, total - c.r));
        if (w && (w->style & WS_VSCROLL)) { RtScroll *s = &w->sb[1]; s->min = 0; s->max = RT_MAX(l->count - 1, 0); s->page = page; s->pos = l->top; }
        if (w && (w->style & WS_HSCROLL)) { RtScroll *s = &w->sb[0]; s->min = 0; s->max = RT_MAX(total - 1, 0); s->page = c.r; s->pos = l->xoff; }
    } else {
        int per = rt_lv_per_col(l), ncol = (l->count + per - 1) / per, vis = rt_lv_vis_cols(l);
        l->top = RT_MAX(0, RT_MIN(l->top, ncol - vis));
        l->xoff = 0;
        if (w && (w->style & WS_HSCROLL)) { RtScroll *s = &w->sb[0]; s->min = 0; s->max = RT_MAX(ncol - 1, 0); s->page = vis; s->pos = l->top; }
        if (w && (w->style & WS_VSCROLL)) { RtScroll *s = &w->sb[1]; s->min = s->max = s->page = s->pos = 0; }
    }
    if (w && (w->style & (WS_VSCROLL | WS_HSCROLL))) w->upd_frame = true;
    if (l->xoff != old_x) rt_lv_layout_header(l);
}
static void rt_lv_scroll_to(RtList *l, int top, int xoff) {
    int ot = l->top, ox = l->xoff;
    l->top = top;
    l->xoff = xoff;
    rt_lv_update_scroll(l);
    if (l->xoff != ox) rt_lv_layout_header(l); /* rt_lv_update_scroll compares against the offset already stored */
    if (l->top != ot || l->xoff != ox) rt_cc_invalidate(l->b.hwnd);
}
static void rt_lv_ensure_visible(RtList *l, int i, bool partial) {
    if (i < 0 || i >= l->count) return;
    if (rt_lv_report(l)) {
        int page = rt_lv_per_page(l), top = l->top;
        RtRect c = rt_cc_client(l->b.hwnd);
        int y = l->hdr_h + (i - top) * l->row_h;
        if (i < top) top = i;
        else if (i >= top + page && !(partial && y < c.b)) top = i - page + 1;
        rt_lv_scroll_to(l, top, l->xoff);
    } else {
        int col = i / rt_lv_per_col(l), vis = rt_lv_vis_cols(l), top = l->top;
        if (col < top) top = col;
        else if (col >= top + vis) top = col - vis + 1;
        rt_lv_scroll_to(l, top, 0);
    }
}
static void rt_lv_invalidate_item(RtList *l, int i) {
    if (i < 0 || i >= l->count) return;
    RtRect c = rt_cc_client(l->b.hwnd);
    if (rt_lv_report(l)) {
        int y = l->hdr_h + (i - l->top) * l->row_h;
        rt_cc_invalidate_rect(l->b.hwnd, rt_rect(0, y, c.r, y + l->row_h));
    } else {
        int per = rt_lv_per_col(l), cx = rt_lv_list_cx(l);
        int x = (i / per - l->top) * cx, y = (i % per) * l->row_h;
        rt_cc_invalidate_rect(l->b.hwnd, rt_rect(x, y, x + cx, y + l->row_h));
    }
}

/* ---- notifications ---- */
static uint64_t rt_lv_nmlv(RtList *l, uint32_t code, int item, int sub, uint32_t nw, uint32_t old, uint32_t changed, int x, int y, uint64_t lparam) {
    uint8_t nm[64];
    memset(nm, 0, sizeof(nm));
    rt_cc_set32(nm, 24, (uint32_t)item);
    rt_cc_set32(nm, 28, (uint32_t)sub);
    rt_cc_set32(nm, 32, nw);
    rt_cc_set32(nm, 36, old);
    rt_cc_set32(nm, 40, changed);
    rt_cc_set32(nm, 44, (uint32_t)x);
    rt_cc_set32(nm, 48, (uint32_t)y);
    rt_cc_set64(nm, 56, lparam);
    return rt_cc_notify(&l->b, code, nm);
}
static uint32_t rt_lv_key_flags(void) {
    return (rt_key_state(0x12) < 0 ? RT_LVKF_ALT : 0) | (rt_key_state(RT_VK_CONTROL) < 0 ? RT_LVKF_CONTROL : 0) |
           (rt_key_state(RT_VK_SHIFT) < 0 ? RT_LVKF_SHIFT : 0);
}
/* NM_CLICK and friends, LVN_ITEMACTIVATE: NMITEMACTIVATE. */
static uint64_t rt_lv_nmia(RtList *l, uint32_t code, int item, int sub, int x, int y) {
    uint8_t nm[72];
    memset(nm, 0, sizeof(nm));
    rt_cc_set32(nm, 24, (uint32_t)item);
    rt_cc_set32(nm, 28, (uint32_t)sub);
    if (item >= 0 && item < l->count) {
        rt_cc_set32(nm, 32, rt_lv_st(l, item));
        if (l->items) rt_cc_set64(nm, 56, l->items[item]->lparam);
    }
    rt_cc_set32(nm, 44, (uint32_t)x);
    rt_cc_set32(nm, 48, (uint32_t)y);
    rt_cc_set32(nm, 64, rt_lv_key_flags());
    return rt_cc_notify(&l->b, code, nm);
}

/* ---- item states ---- */
static bool rt_lv_set_state(RtList *l, int i, uint32_t st, uint32_t mask);
static void rt_lv_deselect_all(RtList *l, int skip) {
    uint64_t hwnd = l->b.hwnd;
    for (int i = 0; i < l->count; i++) {
        if (i != skip && (rt_lv_st(l, i) & RT_LVIS_SELECTED)) {
            rt_lv_set_state(l, i, 0, RT_LVIS_SELECTED);
            if (rt_lv_get(hwnd) != l) return;
        }
    }
}
/* What follows a state change of item i: single selection drops the others, and an item
   taking the focus takes it from the old one. */
static void rt_lv_after_state(RtList *l, int i, uint32_t old, uint32_t nw) {
    uint64_t hwnd = l->b.hwnd;
    if ((nw & ~old & RT_LVIS_SELECTED) && (rt_lv_style(l) & RT_LVS_SINGLESEL)) {
        rt_lv_deselect_all(l, i);
        if (rt_lv_get(hwnd) != l) return;
    }
    if (nw & ~old & RT_LVIS_FOCUSED) {
        int f = l->focus;
        if (f >= 0 && f != i && f < l->count) {
            rt_lv_set_state(l, f, 0, RT_LVIS_FOCUSED);
            if (rt_lv_get(hwnd) != l) return;
        }
        l->focus = i;
    } else if ((old & ~nw & RT_LVIS_FOCUSED) && l->focus == i) l->focus = -1;
}
/* Change the bits `mask` of item i's state to `st`, with LVN_ITEMCHANGING (which can veto;
   owner-data lists don't send it, as on Windows) and LVN_ITEMCHANGED. */
static bool rt_lv_set_state(RtList *l, int i, uint32_t st, uint32_t mask) {
    if (i < 0 || i >= l->count) return false;
    if (!l->items) mask &= RT_LV_OD_STATES;
    uint64_t hwnd = l->b.hwnd;
    RtLvItem *it = l->items ? l->items[i] : NULL;
    uint32_t old = rt_lv_st(l, i), nw = (old & ~mask) | (st & mask);
    if (nw == old) return true;
    uint64_t lp = it ? it->lparam : 0;
    if (it) {
        if (rt_lv_nmlv(l, RT_LVN_ITEMCHANGING, i, 0, nw, old, RT_LVIF_STATE, 0, 0, lp)) return false;
        if (!rt_lv_same(l, hwnd, i, it)) return false;
    }
    rt_lv_put(l, i, nw);
    rt_lv_invalidate_item(l, i);
    rt_lv_after_state(l, i, old, nw);
    if (rt_lv_same(l, hwnd, i, it)) rt_lv_nmlv(l, RT_LVN_ITEMCHANGED, i, 0, nw, old, RT_LVIF_STATE, 0, 0, lp);
    return true;
}
static int rt_lv_selcount(RtList *l) {
    int n = 0;
    for (int i = 0; i < l->count; i++) if (rt_lv_st(l, i) & RT_LVIS_SELECTED) n++;
    return n;
}
/* LVM_SETITEMSTATE with index -1: every item. Owner-data lists send one LVN_ITEMCHANGED
   for item -1 instead of one per item. */
static bool rt_lv_set_state_all(RtList *l, uint32_t st, uint32_t mask) {
    if (st == 0 && mask == RT_LVIS_SELECTED && !rt_lv_selcount(l)) return true;
    if ((st & mask & RT_LVIS_SELECTED) && (rt_lv_style(l) & RT_LVS_SINGLESEL)) return false;
    if (st & mask & RT_LVIS_FOCUSED) return false;
    uint64_t hwnd = l->b.hwnd;
    if (!l->items) {
        mask &= RT_LV_OD_STATES;
        uint32_t old = 0;
        if (!(st & RT_LVIS_SELECTED) && rt_lv_selcount(l)) old |= RT_LVIS_SELECTED;
        if (l->focus >= 0) old |= RT_LVIS_FOCUSED;
        for (int i = 0; i < l->count; i++) l->odstate[i] = (uint8_t)((l->odstate[i] & ~mask) | (st & mask));
        if (mask & RT_LVIS_FOCUSED) l->focus = -1;
        rt_cc_invalidate(hwnd);
        rt_lv_nmlv(l, RT_LVN_ITEMCHANGED, -1, 0, st & mask, old & mask, RT_LVIF_STATE, 0, 0, 0);
        return true;
    }
    for (int i = 0; i < l->count; i++) {
        rt_lv_set_state(l, i, st, mask);
        if (rt_lv_get(hwnd) != l) break;
    }
    return true;
}
/* Select item i alone and give it the focus (a plain click or arrow key). */
static void rt_lv_select_only(RtList *l, int i) {
    uint64_t hwnd = l->b.hwnd;
    rt_lv_deselect_all(l, i);
    if (rt_lv_get(hwnd) != l || i < 0 || i >= l->count) return;
    rt_lv_set_state(l, i, RT_LVIS_SELECTED | RT_LVIS_FOCUSED, RT_LVIS_SELECTED | RT_LVIS_FOCUSED);
    if (rt_lv_get(hwnd) == l) l->mark = i;
}
/* Select from the selection mark to i (shift), keeping the rest when `keep` (ctrl). */
static void rt_lv_select_range(RtList *l, int i, bool keep) {
    uint64_t hwnd = l->b.hwnd;
    int a = l->mark >= 0 && l->mark < l->count ? l->mark : i;
    int lo = RT_MIN(a, i), hi = RT_MAX(a, i);
    for (int k = 0; !keep && k < l->count; k++) {
        if ((k < lo || k > hi) && (rt_lv_st(l, k) & RT_LVIS_SELECTED)) rt_lv_set_state(l, k, 0, RT_LVIS_SELECTED);
        if (rt_lv_get(hwnd) != l) return;
    }
    for (int k = lo; k <= hi && k < l->count; k++) {
        rt_lv_set_state(l, k, RT_LVIS_SELECTED, RT_LVIS_SELECTED);
        if (rt_lv_get(hwnd) != l) return;
    }
    rt_lv_set_state(l, i, RT_LVIS_FOCUSED, RT_LVIS_FOCUSED);
    if (rt_lv_get(hwnd) == l) l->mark = a;
}

/* ---- inserting and deleting items ---- */
static void rt_lv_shift(RtList *l, int at, int dir) {
    int *idx[] = { &l->focus, &l->mark, &l->hot, &l->edit_item };
    for (int k = 0; k < 4; k++) {
        int *p = idx[k];
        if (*p < 0) continue;
        if (dir > 0) { if (*p >= at) (*p)++; }
        else if (*p > at) (*p)--;
        else if (*p == at) *p = k == 0 || k == 1 ? RT_MIN(at, l->count - 1) : -1; /* the focus and mark stay at the index */
    }
}

static int rt_lv_insert(RtList *l, const uint8_t *lvi, bool wide) {
    if (!lvi || rt_cc_i32(lvi, 8) != 0) return -1;
    int idx = rt_cc_i32(lvi, 4);
    if (idx < 0) return -1;
    if (idx > l->count) idx = l->count;
    uint64_t hwnd = l->b.hwnd;
    uint32_t style = rt_lv_style(l), mask = rt_cc_u32(lvi, 0);
    if (!rt_lv_reserve(l, l->count + 1)) { g_last_error = 8; return -1; }
    if (!l->items) {
        /* owner data: only the count grows */
        memmove(l->odstate + idx + 1, l->odstate + idx, (size_t)(l->count - idx));
        l->odstate[idx] = 0;
        l->count++;
        rt_lv_shift(l, idx, 1);
        rt_lv_update_scroll(l);
        rt_cc_invalidate(hwnd);
        return idx;
    }
    uint64_t ptext = (mask & RT_LVIF_TEXT) ? rt_cc_u64(lvi, 24) : 0;
    bool sorted = (style & (RT_LVS_SORTASCENDING | RT_LVS_SORTDESCENDING)) != 0;
    if (sorted && ptext == RT_TEXTCALLBACK) return -1; /* sorted lists can't sort callback text */
    RtLvItem *it = (RtLvItem *)rt_gui_xalloc(sizeof(RtLvItem));
    rt_lv_set_sub(it, 0, (mask & RT_LVIF_TEXT) ? rt_lv_text_arg(ptext, wide) : NULL);
    it->image = (mask & RT_LVIF_IMAGE) ? rt_cc_i32(lvi, 36) : 0;
    it->lparam = (mask & RT_LVIF_PARAM) ? rt_cc_u64(lvi, 40) : 0;
    it->indent = (mask & RT_LVIF_INDENT) ? rt_cc_i32(lvi, 48) : 0;
    uint32_t st = (mask & RT_LVIF_STATE) ? (rt_cc_u32(lvi, 12) & rt_cc_u32(lvi, 16)) : 0;
    if ((l->ex_style & RT_LVS_EX_CHECKBOXES) && !(st & RT_LVIS_STATEIMAGEMASK)) st |= 1u << 12;
    it->state = st & ~RT_LVIS_FOCUSED;
    if (sorted) {
        const uint16_t *key = it->sub[0] ? it->sub[0] : (const uint16_t *)u"";
        bool desc = (style & RT_LVS_SORTDESCENDING) != 0;
        idx = l->count;
        for (int i = 0; i < l->count; i++) {
            uint16_t *s = l->items[i]->sub[0];
            int cmp = rt_wcsicmp16(s && s != RT_LV_CB ? s : (const uint16_t *)u"", key);
            if (desc ? cmp < 0 : cmp > 0) { idx = i; break; }
        }
    }
    memmove(l->items + idx + 1, l->items + idx, sizeof(RtLvItem *) * (size_t)(l->count - idx));
    l->items[idx] = it;
    l->count++;
    rt_lv_shift(l, idx, 1);
    l->list_dirty = true;
    if (st & RT_LVIS_FOCUSED) {
        int f = l->focus;
        if (f >= 0) rt_lv_set_state(l, f, 0, RT_LVIS_FOCUSED);
        if (!rt_lv_same(l, hwnd, idx, it)) return -1;
        it->state |= RT_LVIS_FOCUSED;
        l->focus = idx;
    }
    if ((st & RT_LVIS_SELECTED) && (style & RT_LVS_SINGLESEL)) {
        rt_lv_deselect_all(l, idx);
        if (!rt_lv_same(l, hwnd, idx, it)) return -1;
    }
    rt_lv_nmlv(l, RT_LVN_INSERTITEM, idx, 0, 0, 0, 0, 0, 0, it->lparam);
    if (rt_lv_get(hwnd) != l) return -1;
    rt_lv_update_scroll(l);
    rt_cc_invalidate(hwnd);
    return idx;
}

static bool rt_lv_end_edit(RtList *l, bool cancel);
static bool rt_lv_delete(RtList *l, int i) {
    if (i < 0 || i >= l->count) return false;
    uint64_t hwnd = l->b.hwnd;
    if (l->edit && l->edit_item == i) { rt_lv_end_edit(l, true); if (rt_lv_get(hwnd) != l || i >= l->count) return false; }
    RtLvItem *it = l->items ? l->items[i] : NULL;
    bool had_focus = l->focus == i;
    /* the item gives up its selection and focus (with LVN_ITEMCHANGING/ED), then goes */
    rt_lv_set_state(l, i, 0, RT_LVIS_SELECTED | RT_LVIS_FOCUSED);
    if (!rt_lv_same(l, hwnd, i, it)) return rt_lv_get(hwnd) == l;
    rt_lv_nmlv(l, RT_LVN_DELETEITEM, i, 0, 0, 0, 0, 0, 0, it ? it->lparam : 0);
    if (!rt_lv_same(l, hwnd, i, it)) return rt_lv_get(hwnd) == l;
    if (it) {
        rt_lv_item_free(it);
        memmove(l->items + i, l->items + i + 1, sizeof(RtLvItem *) * (size_t)(l->count - i - 1));
    } else memmove(l->odstate + i, l->odstate + i + 1, (size_t)(l->count - i - 1));
    l->count--;
    if (had_focus && l->focus < 0) l->focus = i; /* rt_lv_shift moves it to the item now at i */
    rt_lv_shift(l, i, -1);
    /* the focus stays at its index, on the next item (or the new last one), silently */
    if (had_focus && l->focus >= 0) rt_lv_put(l, l->focus, rt_lv_st(l, l->focus) | RT_LVIS_FOCUSED);
    l->list_dirty = true;
    rt_lv_update_scroll(l);
    rt_cc_invalidate(hwnd);
    return true;
}
/* LVM_DELETEALLITEMS and destruction: LVN_DELETEALLITEMS, then LVN_DELETEITEM for each
   item from the last unless the parent returned TRUE. */
static bool rt_lv_delete_all(RtList *l, bool destroy) {
    uint64_t hwnd = l->b.hwnd;
    if (l->edit) { rt_lv_end_edit(l, true); if (rt_lv_get(hwnd) != l) return true; }
    bool suppress = false;
    if (l->items || !destroy) {
        suppress = rt_lv_nmlv(l, RT_LVN_DELETEALLITEMS, -1, 0, 0, 0, 0, 0, 0, 0) != 0;
        if (rt_lv_get(hwnd) != l) return true;
    }
    if (l->items) {
        for (int i = l->count - 1; i >= 0; i--) {
            if (i >= l->count) continue;
            RtLvItem *it = l->items[i];
            if (!suppress) {
                rt_lv_nmlv(l, RT_LVN_DELETEITEM, i, 0, 0, 0, 0, 0, 0, it->lparam);
                if (rt_lv_get(hwnd) != l) return true;
                if (i >= l->count || l->items[i] != it) continue;
            }
            rt_lv_item_free(it);
            l->count = i;
        }
    }
    l->count = 0;
    l->focus = l->mark = l->hot = -1;
    l->top = 0;
    l->list_dirty = true;
    if (!destroy) { rt_lv_update_scroll(l); rt_cc_invalidate(hwnd); }
    return true;
}

/* ---- LVM_GETITEM, LVM_SETITEM ---- */
static bool rt_lv_get_item(RtList *l, uint8_t *lvi, bool wide, int *text_len) {
    if (!lvi) return false;
    int i = rt_cc_i32(lvi, 4), sub = rt_cc_i32(lvi, 8);
    if (i < 0 || i >= l->count || sub < 0) return false;
    uint32_t mask = rt_cc_u32(lvi, 0);
    RtLvInfo inf;
    bool alive = rt_lv_info(l, i, sub, mask & (RT_LVIF_TEXT | RT_LVIF_IMAGE | RT_LVIF_PARAM | RT_LVIF_INDENT), &inf);
    if (mask & RT_LVIF_TEXT) {
        int n = rt_cc_copy_out(rt_cc_u64(lvi, 24), rt_cc_i32(lvi, 32), inf.text, wide);
        if (text_len) *text_len = n;
    }
    free(inf.text);
    if (!alive) return false;
    if (sub == 0) {
        if (mask & RT_LVIF_IMAGE) rt_cc_set32(lvi, 36, (uint32_t)inf.image);
        if (mask & RT_LVIF_PARAM) rt_cc_set64(lvi, 40, inf.lparam);
        if (mask & RT_LVIF_INDENT) rt_cc_set32(lvi, 48, (uint32_t)inf.indent);
    }
    if (mask & RT_LVIF_STATE) rt_cc_set32(lvi, 12, rt_lv_st(l, i) & rt_cc_u32(lvi, 16));
    return true;
}

/* Item i's fields from LVITEM `lvi` that `mask` names. Changes to the item itself (column 0)
   go out with LVN_ITEMCHANGING/ED; column texts change silently, as on Windows. */
static bool rt_lv_set_item(RtList *l, int i, int sub, uint32_t mask, const uint8_t *lvi, bool wide) {
    if (i < 0 || i >= l->count || sub < 0) return false;
    if (!l->items) {
        /* owner data: the parent keeps everything but the states */
        if (sub || !(mask & RT_LVIF_STATE)) return false;
        return rt_lv_set_state(l, i, rt_cc_u32(lvi, 12), rt_cc_u32(lvi, 16));
    }
    uint64_t hwnd = l->b.hwnd;
    RtLvItem *it = l->items[i];
    if (sub > 0) {
        if (sub >= l->ncols) return false;
        if (mask & RT_LVIF_TEXT) rt_lv_set_sub(it, sub, rt_lv_text_arg(rt_cc_u64(lvi, 24), wide));
        rt_lv_invalidate_item(l, i);
        return true;
    }
    uint32_t changed = 0;
    uint16_t *ntext = NULL;
    if (mask & RT_LVIF_TEXT) {
        ntext = rt_lv_text_arg(rt_cc_u64(lvi, 24), wide);
        uint16_t *cur = it->sub[0];
        if (ntext == RT_LV_CB || cur == RT_LV_CB) { if (ntext != cur) changed |= RT_LVIF_TEXT; }
        else if (!rt_cc_wcseq(cur ? cur : (const uint16_t *)u"", ntext)) changed |= RT_LVIF_TEXT;
    }
    if ((mask & RT_LVIF_IMAGE) && it->image != rt_cc_i32(lvi, 36)) changed |= RT_LVIF_IMAGE;
    if ((mask & RT_LVIF_PARAM) && it->lparam != rt_cc_u64(lvi, 40)) changed |= RT_LVIF_PARAM;
    if ((mask & RT_LVIF_INDENT) && it->indent != rt_cc_i32(lvi, 48)) changed |= RT_LVIF_INDENT;
    uint32_t old = it->state, nw = old;
    if (mask & RT_LVIF_STATE) {
        uint32_t sm = rt_cc_u32(lvi, 16);
        nw = (old & ~sm) | (rt_cc_u32(lvi, 12) & sm);
        if (nw != old) changed |= RT_LVIF_STATE;
    }
    if (!changed) { rt_lv_text_free(ntext); return true; }
    bool st = (mask & RT_LVIF_STATE) != 0;
    if (rt_lv_nmlv(l, RT_LVN_ITEMCHANGING, i, 0, st ? nw : 0, st ? old : 0, changed, 0, 0, it->lparam) || !rt_lv_same(l, hwnd, i, it)) {
        rt_lv_text_free(ntext);
        return false;
    }
    if (changed & RT_LVIF_TEXT) { rt_lv_set_sub(it, 0, ntext); ntext = NULL; l->list_dirty = true; }
    rt_lv_text_free(ntext);
    if (changed & RT_LVIF_IMAGE) it->image = rt_cc_i32(lvi, 36);
    if (changed & RT_LVIF_PARAM) it->lparam = rt_cc_u64(lvi, 40);
    if (changed & RT_LVIF_INDENT) it->indent = rt_cc_i32(lvi, 48);
    rt_lv_invalidate_item(l, i);
    if (changed & RT_LVIF_STATE) {
        it->state = nw;
        rt_lv_after_state(l, i, old, nw);
        if (!rt_lv_same(l, hwnd, i, it)) return true;
    }
    rt_lv_nmlv(l, RT_LVN_ITEMCHANGED, i, 0, st ? nw : 0, st ? old : 0, changed, 0, 0, it->lparam);
    return true;
}

/* ---- columns ---- */
static void rt_lv_col_spec(const uint8_t *col, bool wide, int idx, uint32_t keep_fmt, RtHdSpec *s) {
    memset(s, 0, sizeof(*s));
    uint32_t mask = rt_cc_u32(col, 0);
    if (mask & RT_LVCF_FMT) {
        uint32_t fmt = rt_cc_u32(col, 4);
        /* the leftmost column is always left-aligned */
        s->mask |= RT_HDI_FORMAT;
        s->fmt = (idx == 0 ? 0 : fmt & RT_HDF_JUSTIFYMASK) | (fmt & (RT_HDF_IMAGE | RT_HDF_BITMAP_ON_RIGHT)) | RT_HDF_STRING | keep_fmt;
    }
    if (mask & RT_LVCF_WIDTH) { s->mask |= RT_HDI_WIDTH; s->cxy = RT_MAX(rt_cc_i32(col, 8), 0); }
    if (mask & RT_LVCF_TEXT) {
        uint64_t p = rt_cc_u64(col, 16);
        s->mask |= RT_HDI_TEXT;
        s->text_cb = p == RT_TEXTCALLBACK;
        s->text = s->text_cb ? NULL : rt_cc_str(p, wide);
    }
    if (mask & RT_LVCF_IMAGE) { s->mask |= RT_HDI_IMAGE; s->image = rt_cc_i32(col, 32); }
    if (mask & RT_LVCF_ORDER) { s->mask |= RT_HDI_ORDER; s->order = rt_cc_i32(col, 36); }
}

static int rt_lv_insert_col(RtList *l, int idx, const uint8_t *col, bool wide) {
    RtHeader *h = rt_hd_get(l->header);
    if (!col || idx < 0 || !h) return -1;
    if (idx > l->ncols) idx = l->ncols;
    RtHdSpec s;
    rt_lv_col_spec(col, wide, idx, 0, &s);
    s.mask |= RT_HDI_FORMAT | RT_HDI_WIDTH;
    if (!(rt_cc_u32(col, 0) & RT_LVCF_FMT)) s.fmt = RT_HDF_STRING;
    int r = rt_hd_insert(h, idx, &s);
    free(s.text);
    if (r < 0) return -1;
    if (l->ncols == l->capcols) {
        int cap = l->capcols ? l->capcols * 2 : 8;
        RtLvCol *nc = (RtLvCol *)realloc(l->cols, sizeof(RtLvCol) * (size_t)cap);
        if (!nc) { rt_hd_delete(h, r); g_last_error = 8; return -1; }
        l->cols = nc;
        l->capcols = cap;
    }
    memmove(l->cols + idx + 1, l->cols + idx, sizeof(RtLvCol) * (size_t)(l->ncols - idx));
    uint32_t mask = rt_cc_u32(col, 0);
    l->cols[idx].fmt = (mask & RT_LVCF_FMT) ? rt_cc_u32(col, 4) : 0;
    l->cols[idx].cxmin = (mask & RT_LVCF_MINWIDTH) ? rt_cc_i32(col, 40) : 0;
    l->ncols++;
    /* column texts at or after the new column move right; the label (column 0's text) stays */
    int pos = RT_MAX(idx, 1);
    for (int i = 0; l->items && i < l->count; i++) {
        RtLvItem *it = l->items[i];
        if (it->nsub <= pos) continue;
        rt_lv_set_sub(it, it->nsub, NULL);
        memmove(it->sub + pos + 1, it->sub + pos, sizeof(uint16_t *) * (size_t)(it->nsub - 1 - pos));
        it->sub[pos] = NULL;
    }
    rt_lv_update_scroll(l);
    rt_cc_invalidate(l->b.hwnd);
    return idx;
}
static bool rt_lv_delete_col(RtList *l, int idx) {
    RtHeader *h = rt_hd_get(l->header);
    if (!h || idx < 0 || idx >= l->ncols) return false;
    rt_hd_delete(h, idx);
    memmove(l->cols + idx, l->cols + idx + 1, sizeof(RtLvCol) * (size_t)(l->ncols - idx - 1));
    l->ncols--;
    for (int i = 0; idx > 0 && l->items && i < l->count; i++) {
        RtLvItem *it = l->items[i];
        if (it->nsub <= idx) continue;
        rt_lv_text_free(it->sub[idx]);
        memmove(it->sub + idx, it->sub + idx + 1, sizeof(uint16_t *) * (size_t)(it->nsub - idx - 1));
        it->nsub--;
    }
    rt_lv_update_scroll(l);
    rt_cc_invalidate(l->b.hwnd);
    return true;
}
static bool rt_lv_get_col(RtList *l, int idx, uint8_t *col, bool wide) {
    RtHeader *h = rt_hd_get(l->header);
    if (!h || !col || idx < 0 || idx >= rt_lv_ncols(l)) return false;
    uint32_t mask = rt_cc_u32(col, 0);
    if (mask & RT_LVCF_FMT) rt_cc_set32(col, 4, l->cols[idx].fmt);
    if (mask & RT_LVCF_WIDTH) rt_cc_set32(col, 8, (uint32_t)h->items[idx].cxy);
    if (mask & RT_LVCF_TEXT) {
        uint16_t *s = rt_hd_text(h, idx);
        rt_cc_copy_out(rt_cc_u64(col, 16), rt_cc_i32(col, 24), s, wide);
        free(s);
        if (rt_hd_get(l->header) != h || idx >= h->n) return false;
    }
    if (mask & RT_LVCF_SUBITEM) rt_cc_set32(col, 28, (uint32_t)idx);
    if (mask & RT_LVCF_IMAGE) rt_cc_set32(col, 32, (uint32_t)h->items[idx].image);
    if (mask & RT_LVCF_ORDER) rt_cc_set32(col, 36, (uint32_t)rt_hd_order_of(h, idx));
    if (mask & RT_LVCF_MINWIDTH) rt_cc_set32(col, 40, (uint32_t)l->cols[idx].cxmin);
    return true;
}
static bool rt_lv_set_col(RtList *l, int idx, const uint8_t *col, bool wide) {
    RtHeader *h = rt_hd_get(l->header);
    if (!h || !col || idx < 0 || idx >= rt_lv_ncols(l)) return false;
    uint32_t mask = rt_cc_u32(col, 0);
    RtHdSpec s;
    rt_lv_col_spec(col, wide, idx, h->items[idx].fmt & (RT_HDF_SORTUP | RT_HDF_SORTDOWN | RT_HDF_OWNERDRAW | RT_HDF_BITMAP), &s);
    bool ok = s.mask ? rt_hd_set(h, idx, &s) : true;
    free(s.text);
    if (rt_lv_get(l->b.hwnd) != l) return ok;
    /* the list's own copy changes only when the header took the change */
    if (ok && idx < rt_lv_ncols(l)) {
        if (mask & RT_LVCF_FMT) l->cols[idx].fmt = rt_cc_u32(col, 4);
        if (mask & RT_LVCF_MINWIDTH) l->cols[idx].cxmin = rt_cc_i32(col, 40);
    }
    rt_lv_update_scroll(l);
    rt_cc_invalidate(l->b.hwnd);
    return ok;
}
/* The width LVSCW_AUTOSIZE gives column `col`: its widest text; with `header`, at least
   the header's text. */
static int rt_lv_autosize(RtList *l, int col, bool header) {
    uint64_t hwnd = l->b.hwnd;
    uint64_t hdc = rt_gdi_create_compatible_dc(0);
    if (!hdc) return 0;
    rt_gdi_select(hdc, rt_cc_font(hwnd));
    int w = 0;
    for (int i = 0; i < l->count; i++) {
        uint16_t *s = rt_lv_text(l, i, col);
        int tw = 0;
        rt_cc_text_size(hdc, s, -1, &tw, NULL);
        free(s);
        if (rt_lv_get(hwnd) != l) break;
        w = RT_MAX(w, col == 0 ? rt_lv_state_w(l) + rt_lv_icon_w(l) + tw + 6 : tw + 12);
    }
    RtHeader *h = header && rt_lv_get(hwnd) == l ? rt_hd_get(l->header) : NULL;
    if (h && col < h->n) {
        uint16_t *s = rt_hd_text(h, col);
        int tw = 0;
        rt_cc_text_size(hdc, s, -1, &tw, NULL);
        free(s);
        if (rt_hd_get(l->header) == h && col < h->n) {
            tw += 2 * h->margin + ((h->items[col].fmt & (RT_HDF_SORTUP | RT_HDF_SORTDOWN)) ? 12 : 0);
            w = RT_MAX(w, tw);
        }
    }
    rt_gdi_lock(); rt_dc_free(hdc); rt_gdi_unlock();
    return w;
}
/* LVM_SETCOLUMNWIDTH */
static bool rt_lv_set_col_width(RtList *l, int col, int cx) {
    uint64_t hwnd = l->b.hwnd;
    if (l->view == RT_LV_VIEW_LIST) {
        if (col != 0) return false;
        if (cx == -1 || cx == -2) l->list_cx_set = false; /* LVSCW_AUTOSIZE: the widest label */
        else if (cx < 1) return false;
        else { l->list_cx = cx; l->list_cx_set = true; }
        rt_lv_update_scroll(l);
        rt_cc_invalidate(hwnd);
        return true;
    }
    if (!rt_lv_report(l)) return false;
    RtHeader *h = rt_hd_get(l->header);
    if (!h || col < 0 || col >= rt_lv_ncols(l) || cx < -2) return false;
    if (cx == -1) cx = rt_lv_autosize(l, col, false);
    else if (cx == -2) {
        cx = rt_lv_autosize(l, col, true);
        h = rt_hd_get(l->header);
        if (rt_lv_get(hwnd) != l || !h || col >= h->n) return false;
        /* LVSCW_AUTOSIZE_USEHEADER on the last column fills the rest of the client area */
        if (h->ord[h->n - 1] == col) {
            RtRect c = rt_cc_client(hwnd);
            cx = RT_MAX(cx, c.r - (rt_hd_total(h) - h->items[col].cxy));
        }
    }
    if (rt_lv_get(hwnd) != l || rt_hd_get(l->header) != h || col >= h->n) return false;
    bool ok = h->items[col].cxy == cx || rt_hd_set_width(h, col, cx);
    if (rt_lv_get(hwnd) == l) { rt_lv_update_scroll(l); rt_cc_invalidate(hwnd); }
    return ok;
}

/* ---- finding, walking, sorting ---- */
static bool rt_lv_has_states(RtList *l, int i, uint32_t need) { return (rt_lv_st(l, i) & need) == need; }
/* LVM_GETNEXTITEM */
static int rt_lv_next(RtList *l, int start, uint32_t flags) {
    uint32_t need = 0;
    if (flags & RT_LVNI_FOCUSED) need |= RT_LVIS_FOCUSED;
    if (flags & RT_LVNI_SELECTED) need |= RT_LVIS_SELECTED;
    if (flags & RT_LVNI_CUT) need |= RT_LVIS_CUT;
    if (flags & RT_LVNI_DROPHILITED) need |= RT_LVIS_DROPHILITED;
    uint32_t dir = flags & (RT_LVNI_ABOVE | RT_LVNI_BELOW | RT_LVNI_TOLEFT | RT_LVNI_TORIGHT);
    if (!dir) {
        for (int i = RT_MAX(start + 1, 0); i < l->count; i++) if (rt_lv_has_states(l, i, need)) return i;
        return -1;
    }
    if (start < 0 || start >= l->count) return -1;
    int step;
    bool report = rt_lv_report(l);
    int per = report ? 1 : rt_lv_per_col(l);
    if (dir == RT_LVNI_ABOVE) step = -1;
    else if (dir == RT_LVNI_BELOW) step = 1;
    else if (report) return -1; /* report rows have nothing left or right of them */
    else step = dir == RT_LVNI_TOLEFT ? -per : per;
    for (int i = start + step; i >= 0 && i < l->count; i += step) {
        /* up and down stay in the item's list view column */
        if (!report && (step == 1 || step == -1) && i / per != start / per) return -1;
        if (rt_lv_has_states(l, i, need)) return i;
    }
    return -1;
}
static bool rt_lv_prefix(const uint16_t *s, const uint16_t *p) {
    for (; *p; s++, p++) {
        uint16_t a = *s, b = *p;
        if (a >= 'a' && a <= 'z') a -= 32;
        if (b >= 'a' && b <= 'z') b -= 32;
        if (!a || a != b) return false;
    }
    return true;
}
/* LVM_FINDITEM */
static int rt_lv_find(RtList *l, int start, const uint8_t *fi, bool wide) {
    if (!fi) return -1;
    uint32_t flags = rt_cc_u32(fi, 0);
    uint64_t hwnd = l->b.hwnd;
    if (!l->items) {
        /* owner data: the parent searches (LVN_ODFINDITEM), with the string in its own form */
        uint8_t nm[72];
        memset(nm, 0, sizeof(nm));
        rt_cc_set32(nm, 24, (uint32_t)start);
        memcpy(nm + 32, fi, 40);
        void *tmp = NULL;
        if ((flags & (RT_LVFI_STRING | RT_LVFI_PARTIAL | RT_LVFI_SUBSTRING)) && rt_cc_u64(fi, 8) && wide != l->b.unicode) {
            uint16_t *s = rt_cc_str(rt_cc_u64(fi, 8), wide);
            tmp = l->b.unicode ? (void *)s : (void *)rt_gui_w2a(s, -1);
            if (tmp != s) free(s);
            rt_cc_set64(nm, 32 + 8, (uint64_t)(uintptr_t)tmp);
        }
        int r = (int)(int64_t)rt_cc_notify(&l->b, RT_LVN_ODFINDITEM(l->b.unicode), nm);
        free(tmp);
        return r;
    }
    bool by_text = (flags & (RT_LVFI_STRING | RT_LVFI_PARTIAL | RT_LVFI_SUBSTRING)) != 0;
    bool prefix = (flags & (RT_LVFI_PARTIAL | RT_LVFI_SUBSTRING)) != 0;
    if (!(flags & RT_LVFI_PARAM) && !by_text) return -1; /* shortcut: LVFI_NEARESTXY finds nothing, search by position once icon views have positions */
    uint16_t *key = by_text ? rt_cc_str(rt_cc_u64(fi, 8), wide) : NULL;
    uint64_t want = rt_cc_u64(fi, 16);
    int n = l->count, first = RT_MAX(start + 1, 0), found = -1;
    int span = (flags & RT_LVFI_WRAP) ? n : n - first;
    for (int k = 0; k < span && found < 0; k++) {
        int i = (first + k) % RT_MAX(n, 1);
        if (rt_lv_get(hwnd) != l || i >= l->count) break;
        if (flags & RT_LVFI_PARAM) { if (l->items[i]->lparam == want) found = i; continue; }
        uint16_t *s = rt_lv_text(l, i, 0);
        if (prefix ? rt_lv_prefix(s, key) : rt_wcsicmp16(s, key) == 0) found = i;
        free(s);
    }
    free(key);
    return found;
}

/* LVM_SORTITEMS (compare lParams) and LVM_SORTITEMSEX (compare indexes, which name the
   items' places before the sort): a stable merge sort, as the app's comparison may treat
   items as equal. */
static bool rt_lv_sort(RtList *l, uint64_t fn, uint64_t data, bool ex) {
    if (!l->items || !fn) return false;
    uint64_t hwnd = l->b.hwnd;
    int n = l->count;
    if (n < 2) return true;
    int *a = (int *)rt_gui_xalloc(sizeof(int) * (size_t)n), *t = (int *)rt_gui_xalloc(sizeof(int) * (size_t)n);
    RtLvItem **snap = (RtLvItem **)rt_gui_xalloc(sizeof(RtLvItem *) * (size_t)n);
    memcpy(snap, l->items, sizeof(RtLvItem *) * (size_t)n);
    for (int i = 0; i < n; i++) a[i] = i;
    bool ok = true;
    for (int w = 1; w < n && ok; w *= 2) {
        for (int lo = 0; lo < n && ok; lo += 2 * w) {
            int mid = RT_MIN(lo + w, n), hi = RT_MIN(lo + 2 * w, n), i = lo, j = mid, k = lo;
            while (i < mid && j < hi) {
                uint64_t args[3] = { ex ? (uint64_t)a[i] : snap[a[i]]->lparam, ex ? (uint64_t)a[j] : snap[a[j]]->lparam, data };
                int cmp = (int)(int32_t)rt_gui_call(fn, 3, args);
                if (rt_lv_get(hwnd) != l || l->count != n) { ok = false; break; } /* the list changed under the sort */
                t[k++] = cmp > 0 ? a[j++] : a[i++];
            }
            if (!ok) break;
            while (i < mid) t[k++] = a[i++];
            while (j < hi) t[k++] = a[j++];
        }
        if (ok) memcpy(a, t, sizeof(int) * (size_t)n);
    }
    if (ok) {
        RtLvItem *mark = l->mark >= 0 ? snap[l->mark] : NULL;
        for (int i = 0; i < n; i++) l->items[i] = snap[a[i]];
        l->focus = l->mark = -1;
        for (int i = 0; i < n; i++) {
            if (l->items[i]->state & RT_LVIS_FOCUSED) l->focus = i;
            if (l->items[i] == mark) l->mark = i;
        }
        rt_cc_invalidate(hwnd);
    }
    free(a); free(t); free(snap);
    return ok;
}

/* ---- the header's notifications ----
   The header talks to the list view in Unicode. The list view handles what concerns it and
   passes every header notification on to its own parent, in the parent's character set. */
static uint64_t rt_lv_forward(RtList *l, uint8_t *nm) {
    uint64_t to = l->b.notify;
    if (!to || !rt_wnd(to)) return 0;
    uint32_t code = rt_cc_u32(nm, 16);
    int32_t ic = (int32_t)code;
    uint64_t id = rt_cc_u64(nm, 8);
    if (l->b.unicode || ic > -320 || ic < -339) return rt_msg_send(to, WM_NOTIFY, id, (uint64_t)(uintptr_t)nm, true);
    if (code == RT_HDN_GETDISPINFO(true)) {
        uint8_t a[56];
        memcpy(a, nm, sizeof(a));
        char *buf = (char *)rt_gui_xalloc(780);
        rt_cc_set32(a, 16, RT_HDN_GETDISPINFO(false));
        rt_cc_set64(a, 32, (uint64_t)(uintptr_t)buf);
        rt_cc_set32(a, 40, 780);
        uint64_t r = rt_msg_send(to, WM_NOTIFY, id, (uint64_t)(uintptr_t)a, true);
        if (rt_cc_u32(a, 28) & RT_HDI_TEXT) {
            uint16_t *s = rt_cc_str(rt_cc_u64(a, 32), false);
            rt_cc_copy_out(rt_cc_u64(nm, 32), rt_cc_i32(nm, 40), s, true);
            free(s);
        }
        rt_cc_set32(nm, 28, rt_cc_u32(a, 28));
        rt_cc_set32(nm, 44, rt_cc_u32(a, 44));
        rt_cc_set64(nm, 48, rt_cc_u64(a, 48));
        free(buf);
        return r;
    }
    /* NMHEADER: the A code, and the item's text in ANSI */
    uint8_t a[40], hdi[72];
    memcpy(a, nm, sizeof(a));
    rt_cc_set32(a, 16, code + 20);
    char *txt = NULL;
    const uint8_t *src = (const uint8_t *)(uintptr_t)rt_cc_u64(nm, 32);
    if (src) {
        memcpy(hdi, src, sizeof(hdi));
        rt_cc_set64(a, 32, (uint64_t)(uintptr_t)hdi);
        uint64_t p = rt_cc_u64(hdi, 8);
        if ((rt_cc_u32(hdi, 0) & RT_HDI_TEXT) && p && p != RT_TEXTCALLBACK) {
            txt = rt_gui_w2a((const uint16_t *)(uintptr_t)p, -1);
            rt_cc_set64(hdi, 8, (uint64_t)(uintptr_t)txt);
            rt_cc_set32(hdi, 24, (uint32_t)strlen(txt) + 1);
        }
    }
    uint64_t r = rt_msg_send(to, WM_NOTIFY, id, (uint64_t)(uintptr_t)a, true);
    free(txt);
    return r;
}
static uint64_t rt_lv_header_notify(RtList *l, uint8_t *nm) {
    uint64_t hwnd = l->b.hwnd;
    uint32_t code = rt_cc_u32(nm, 16);
    int item = rt_cc_i32(nm, 24);
    if (code == RT_HDN_ITEMCLICK(true)) {
        rt_lv_nmlv(l, RT_LVN_COLUMNCLICK, -1, item, 0, 0, 0, 0, 0, 0);
        if (rt_lv_get(hwnd) != l) return 0;
    } else if (code == RT_HDN_DIVIDERDBLCLICK(true) && item >= 0 && item < rt_lv_ncols(l)) {
        rt_lv_set_col_width(l, item, -1);
        if (rt_lv_get(hwnd) != l) return 0;
    }
    uint64_t r = rt_lv_forward(l, nm);
    if (code == RT_HDN_ITEMCHANGED(true) && rt_lv_get(hwnd) == l) { rt_lv_update_scroll(l); rt_cc_invalidate(hwnd); }
    return r;
}

/* ---- painting ---- */
static uint64_t rt_lv_cd(RtList *l, uint8_t *cd, uint32_t stage, uint64_t hdc, RtRect rc, int item, int sub, uint32_t istate, uint64_t lparam, uint32_t fg, uint32_t bk) {
    memset(cd, 0, 136);
    rt_cc_set32(cd, 24, stage);
    rt_cc_set64(cd, 32, hdc);
    rt_rect_write(cd + 40, rc);
    rt_cc_set64(cd, 56, (uint64_t)(int64_t)item);
    rt_cc_set32(cd, 64, istate);
    rt_cc_set64(cd, 72, lparam);
    rt_cc_set32(cd, 80, fg);
    rt_cc_set32(cd, 84, bk);
    rt_cc_set32(cd, 88, (uint32_t)sub);
    return rt_cc_notify(&l->b, RT_NM_CUSTOMDRAW, cd);
}

/* Draw item i. Returns false when the list went away. */
static bool rt_lv_paint_item(RtList *l, uint64_t hdc, int i, uint64_t cdr, RtRect clip, uint32_t dfg, uint32_t dtbk) {
    uint64_t hwnd = l->b.hwnd;
    RtLvItem *it = l->items ? l->items[i] : NULL;
    RtRect c = rt_cc_client(hwnd);
    bool report = rt_lv_report(l);
    if (report) {
        /* rows outside the area being painted need no texts */
        int y = l->hdr_h + (i - l->top) * l->row_h;
        if (y >= clip.b || y + l->row_h <= clip.t) return true;
    }
    RtLvInfo inf;
    if (!rt_lv_info(l, i, 0, RT_LVIF_TEXT | RT_LVIF_IMAGE | RT_LVIF_PARAM | RT_LVIF_INDENT, &inf)) { free(inf.text); return rt_lv_get(hwnd) == l; }
    RtLvRects r;
    rt_lv_layout(l, i, rt_lv_label_w(l, hdc, inf.text), inf.indent, &r);
    RtRect span = report ? rt_rect(0, r.bounds.t, c.r, r.bounds.b) : r.bounds;
    if (rt_rect_empty(rt_rect_isect(span, clip))) { free(inf.text); return true; }
    uint32_t style = rt_lv_style(l), st = rt_lv_st(l, i);
    uint32_t istate = ((st & RT_LVIS_SELECTED) ? RT_CDIS_SELECTED : 0) | (((st & RT_LVIS_FOCUSED) && l->focused) ? RT_CDIS_FOCUS : 0);
    uint32_t fg = dfg, tbk = dtbk;
    uint8_t cd[136];
    uint64_t idr = 0;
    if (cdr & RT_CDRF_NOTIFYITEMDRAW) {
        idr = rt_lv_cd(l, cd, RT_CDDS_ITEMPREPAINT, hdc, r.bounds, i, 0, istate, inf.lparam, fg, tbk);
        if (!rt_lv_same(l, hwnd, i, it)) { free(inf.text); return rt_lv_get(hwnd) == l; }
        fg = rt_cc_u32(cd, 80); tbk = rt_cc_u32(cd, 84); istate = rt_cc_u32(cd, 64);
        if (idr & RT_CDRF_SKIPDEFAULT) { free(inf.text); return true; }
    }
    if (report && (style & RT_LVS_OWNERDRAWFIXED)) {
        /* DRAWITEMSTRUCT, as for the header */
        uint8_t dis[64];
        memset(dis, 0, sizeof(dis));
        rt_cc_set32(dis, 0, 102); /* ODT_LISTVIEW */
        rt_cc_set32(dis, 4, (uint32_t)rt_cc_id(hwnd));
        rt_cc_set32(dis, 8, (uint32_t)i);
        rt_cc_set32(dis, 12, 1); /* ODA_DRAWENTIRE */
        rt_cc_set32(dis, 16, ((st & RT_LVIS_SELECTED) ? 1u : 0u) | (((st & RT_LVIS_FOCUSED) && l->focused) ? 0x10u : 0u));
        rt_cc_set64(dis, 24, hwnd);
        rt_cc_set64(dis, 32, hdc);
        rt_rect_write(dis + 40, r.bounds);
        rt_cc_set64(dis, 56, inf.lparam);
        free(inf.text);
        if (l->b.notify && rt_wnd(l->b.notify)) rt_msg_send(l->b.notify, WM_DRAWITEM, rt_cc_id(hwnd), (uint64_t)(uintptr_t)dis, true);
        return rt_lv_get(hwnd) == l;
    }
    bool selected = ((istate & RT_CDIS_SELECTED) && (l->focused || (style & RT_LVS_SHOWSELALWAYS))) || (st & RT_LVIS_DROPHILITED);
    bool active = l->focused || (st & RT_LVIS_DROPHILITED);
    uint32_t hbk = rt_sys_color(active ? RT_COLOR_HIGHLIGHT : RT_COLOR_BTNFACE), hfg = rt_sys_color(active ? RT_COLOR_HIGHLIGHTTEXT : RT_COLOR_BTNTEXT);
    bool full = report && (l->ex_style & RT_LVS_EX_FULLROWSELECT);
    /* state image or check box */
    RtImageList *sl = rt_il(l->himl_state), *il = rt_il(rt_lv_himl(l));
    int si = (int)((st & RT_LVIS_STATEIMAGEMASK) >> 12);
    if (sl && si) rt_il_draw(l->himl_state, si - 1, hdc, r.state.l, r.state.t + (l->row_h - sl->cy) / 2, 0, 0, RT_CLR_NONE, RT_CLR_DEFAULT, RT_ILD_TRANSPARENT);
    else if (!sl && (l->ex_style & RT_LVS_EX_CHECKBOXES)) rt_cc_checkbox(hdc, r.state, si == 2);
    if (il && inf.image >= 0)
        rt_il_draw(rt_lv_himl(l), inf.image, hdc, r.icon.l, r.icon.t + (l->row_h - il->cy) / 2, 0, 0, RT_CLR_NONE, RT_CLR_DEFAULT,
                   RT_ILD_TRANSPARENT | (st & RT_LVIS_OVERLAYMASK) | ((selected && active) || (st & RT_LVIS_CUT) ? RT_ILD_BLEND50 : 0));
    int ncols = report ? rt_lv_ncols(l) : 1;
    RtHeader *h = report ? rt_hd_get(l->header) : NULL;
    for (int k = 0; k < RT_MAX(ncols, 1); k++) {
        int col = (h && k < h->n) ? h->ord[k] : 0;
        if (report && col >= ncols) continue;
        RtRect cell = r.label;
        if (col > 0) {
            int x0, x1;
            if (!rt_lv_col_span(l, col, &x0, &x1)) continue;
            cell = rt_rect(x0, r.bounds.t, x1, r.bounds.b);
        }
        if (cell.r <= clip.l || cell.l >= clip.r || rt_rect_empty(cell)) continue;
        uint32_t cfg = fg, cbk = tbk;
        uint64_t sdr = 0;
        if (report && (idr & RT_CDRF_NOTIFYSUBITEMDRAW)) {
            sdr = rt_lv_cd(l, cd, RT_CDDS_ITEMPREPAINT | RT_CDDS_SUBITEM, hdc, cell, i, col, istate, inf.lparam, fg, tbk);
            if (!rt_lv_same(l, hwnd, i, it)) { free(inf.text); return rt_lv_get(hwnd) == l; }
            cfg = rt_cc_u32(cd, 80); cbk = rt_cc_u32(cd, 84);
            if (sdr & RT_CDRF_SKIPDEFAULT) continue;
        }
        uint16_t *s = col == 0 ? rt_gui_wdup(inf.text, -1) : rt_lv_text(l, i, col);
        if (!rt_lv_same(l, hwnd, i, it)) { free(s); free(inf.text); return rt_lv_get(hwnd) == l; }
        bool hl = selected && (col == 0 || full);
        RtRect back = col == 0 && !full ? r.text : cell;
        if (hl) rt_cc_fill(hdc, back, hbk);
        else if (cbk != RT_CLR_NONE && cbk != RT_CLR_DEFAULT && cbk != l->bk) rt_cc_fill(hdc, col == 0 ? r.text : cell, cbk);
        uint32_t just = col == 0 ? 0 : (l->cols[col].fmt & RT_HDF_JUSTIFYMASK);
        RtRect tr = col == 0 ? rt_rect(r.label.l + 2, cell.t, r.label.r - 2, cell.b) : rt_rect(cell.l + 6, cell.t, cell.r - 6, cell.b);
        uint32_t fmt = RT_DT_SINGLELINE | RT_DT_VCENTER | RT_DT_NOPREFIX | RT_DT_END_ELLIPSIS |
                       (just == RT_HDF_RIGHT ? RT_DT_RIGHT : just == RT_HDF_CENTER ? RT_DT_CENTER : 0);
        rt_cc_text(hdc, s, -1, tr, fmt, hl ? hfg : (cfg == RT_CLR_DEFAULT ? dfg : cfg));
        free(s);
        if (sdr & RT_CDRF_NOTIFYPOSTPAINT) {
            rt_lv_cd(l, cd, RT_CDDS_ITEMPOSTPAINT | RT_CDDS_SUBITEM, hdc, cell, i, col, istate, inf.lparam, cfg, cbk);
            if (!rt_lv_same(l, hwnd, i, it)) { free(inf.text); return rt_lv_get(hwnd) == l; }
        }
        h = report ? rt_hd_get(l->header) : NULL;
    }
    free(inf.text);
    if ((st & RT_LVIS_FOCUSED) && l->focused) rt_cc_focus_rect(hdc, full ? rt_lv_sel_rect(l, &r) : r.text);
    if (idr & RT_CDRF_NOTIFYPOSTPAINT) rt_lv_cd(l, cd, RT_CDDS_ITEMPOSTPAINT, hdc, r.bounds, i, 0, istate, inf.lparam, fg, tbk);
    return rt_lv_get(hwnd) == l;
}

static void rt_lv_paint(RtList *l, uint64_t hdc, RtRect clip) {
    uint64_t hwnd = l->b.hwnd;
    RtRect c = rt_cc_client(hwnd);
    RtWnd *w = rt_wnd(hwnd);
    bool enabled = w && !(w->style & WS_DISABLED);
    uint32_t dfg = l->fg == RT_CLR_DEFAULT ? rt_sys_color(enabled ? RT_COLOR_WINDOWTEXT : RT_COLOR_GRAYTEXT) : l->fg;
    uint32_t dtbk = l->text_bk == RT_CLR_DEFAULT ? l->bk : l->text_bk;
    if (l->bk != RT_CLR_NONE) rt_cc_fill(hdc, clip, enabled ? l->bk : rt_sys_color(RT_COLOR_BTNFACE));
    uint8_t cd[136];
    uint64_t cdr = rt_lv_cd(l, cd, RT_CDDS_PREPAINT, hdc, c, 0, 0, 0, 0, dfg, dtbk);
    if (rt_lv_get(hwnd) != l || (cdr & RT_CDRF_SKIPDEFAULT)) return;
    int first, last;
    if (rt_lv_report(l)) { first = l->top; last = l->top + rt_lv_per_page(l); }
    else { int per = rt_lv_per_col(l); first = l->top * per; last = (l->top + rt_lv_vis_cols(l) + 1) * per - 1; }
    last = RT_MIN(last, l->count - 1);
    if (!l->items && first <= last) {
        /* NMLVCACHEHINT: the owner-data items about to be drawn */
        uint8_t nm[32];
        memset(nm, 0, sizeof(nm));
        rt_cc_set32(nm, 24, (uint32_t)first);
        rt_cc_set32(nm, 28, (uint32_t)last);
        rt_cc_notify(&l->b, RT_LVN_ODCACHEHINT, nm);
        if (rt_lv_get(hwnd) != l) return;
    }
    for (int i = first; i <= last && i < l->count; i++)
        if (!rt_lv_paint_item(l, hdc, i, cdr, clip, dfg, dtbk)) return;
    if (rt_lv_report(l) && (l->ex_style & RT_LVS_EX_GRIDLINES)) {
        uint32_t gc = rt_sys_color(RT_COLOR_BTNFACE);
        int n = rt_lv_ncols(l), right = rt_lv_total(l) - l->xoff;
        for (int col = 0; col < n; col++) {
            int x0, x1;
            if (rt_lv_col_span(l, col, &x0, &x1)) rt_cc_vline(hdc, x1 - 1, l->hdr_h, c.b, gc);
        }
        for (int y = l->hdr_h + l->row_h - 1; y < c.b; y += l->row_h) rt_cc_hline(hdc, -l->xoff, right, y, gc);
    }
    if (cdr & RT_CDRF_NOTIFYPOSTPAINT) rt_lv_cd(l, cd, RT_CDDS_POSTPAINT, hdc, c, 0, 0, 0, 0, dfg, dtbk);
}

/* ---- label editing ----
   As in the tree view: a child "EDIT" window over the label, Enter ends the edit, Escape
   cancels it, and losing the focus ends it. */
RT_BUILTIN_WNDPROC(rt_lv_edit_proc)
static uint64_t rt_lv_edit_proc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    uint64_t lv = rt_cc_parent(hwnd);
    RtList *l = rt_lv_get(lv);
    if (!l || l->edit != hwnd) return rt_def_window_proc(hwnd, msg, wp, lp, true);
    uint64_t orig = l->edit_proc;
    bool ou = l->edit_unicode;
    if (msg == WM_GETDLGCODE) return RT_DLGC_WANTALLKEYS | rt_call_proc_conv(orig, ou, hwnd, msg, wp, lp, true);
    if (msg == WM_KEYDOWN && (wp == RT_VK_RETURN || wp == RT_VK_ESCAPE)) { rt_lv_end_edit(l, wp == RT_VK_ESCAPE); return 0; }
    if (msg == WM_CHAR && (wp == '\r' || wp == 27)) return 0;
    if (msg == WM_KILLFOCUS) {
        uint64_t r = rt_call_proc_conv(orig, ou, hwnd, msg, wp, lp, true);
        if (rt_lv_get(lv) == l && l->edit == hwnd) rt_lv_end_edit(l, false);
        return r;
    }
    return rt_call_proc_conv(orig, ou, hwnd, msg, wp, lp, true);
}
/* NMLVDISPINFO for label editing; *tmp holds the text in the parent's form. */
static void rt_lv_edit_info(RtList *l, int i, uint8_t *nm, const uint16_t *text, void **tmp) {
    memset(nm, 0, 112);
    uint8_t *v = nm + 24;
    *tmp = NULL;
    rt_cc_set32(v, 0, RT_LVIF_PARAM | RT_LVIF_STATE | (text ? RT_LVIF_TEXT : 0));
    rt_cc_set32(v, 4, (uint32_t)i);
    rt_cc_set32(v, 12, rt_lv_st(l, i));
    rt_cc_set32(v, 16, 0xFFFFFFFFu);
    if (text) {
        *tmp = l->b.unicode ? (void *)rt_gui_wdup(text, -1) : (void *)rt_gui_w2a(text, -1);
        rt_cc_set64(v, 24, (uint64_t)(uintptr_t)*tmp);
        rt_cc_set32(v, 32, (uint32_t)rt_wcslen16(text) + 1);
    }
    if (l->items) rt_cc_set64(v, 40, l->items[i]->lparam);
}
static uint64_t rt_lv_edit_label(RtList *l, int i) {
    uint64_t hwnd = l->b.hwnd;
    if (l->edit) { rt_lv_end_edit(l, true); if (rt_lv_get(hwnd) != l) return 0; }
    if (i < 0 || i >= l->count) return 0;
    RtLvItem *it = l->items ? l->items[i] : NULL;
    rt_lv_ensure_visible(l, i, false);
    uint16_t *s = rt_lv_text(l, i, 0);
    if (!rt_lv_same(l, hwnd, i, it)) { free(s); return 0; }
    uint8_t nm[112];
    void *tmp;
    rt_lv_edit_info(l, i, nm, s, &tmp);
    uint64_t veto = rt_cc_notify(&l->b, RT_LVN_BEGINLABELEDIT(l->b.unicode), nm);
    free(tmp);
    if (veto || !rt_lv_same(l, hwnd, i, it)) { free(s); return 0; }
    RtLvRects r;
    rt_lv_rects(l, i, 0, &r);
    RtWnd *lw = rt_wnd(hwnd);
    RtRect lr = rt_lv_report(l) ? r.label : r.text;
    uint64_t e = rt_wnd_create(0, (const uint16_t *)u"EDIT", 0, s, WS_CHILD | WS_BORDER | 0x80u /* ES_AUTOHSCROLL */,
                               lr.l, lr.t, RT_MAX(lr.r - lr.l, 40), l->row_h, hwnd, 1, lw ? lw->hinst : 0, 0, true,
                               (uint64_t)(uintptr_t)u"EDIT", (uint64_t)(uintptr_t)s);
    free(s);
    if (!e || rt_lv_get(hwnd) != l) return 0; /* no EDIT class: the label stays as it is */
    RtWnd *ew = rt_wnd(e);
    l->edit = e;
    l->edit_item = i;
    l->edit_proc = ew->proc;
    l->edit_unicode = ew->unicode;
    rt_wnd_set_long(e, GWL_WNDPROC, rt_builtin_proc_addr(rt_lv_edit_proc, rt_lv_edit_proc_entry), 8, true);
    rt_msg_send(e, WM_SETFONT, rt_cc_font(hwnd), 0, true);
    rt_msg_send(e, 0x00B1u /* EM_SETSEL */, 0, (uint64_t)-1, true);
    rt_wnd_show(rt_wnd(e), 5);
    rt_wnd_set_focus(e);
    return e;
}
static bool rt_lv_end_edit(RtList *l, bool cancel) {
    uint64_t e = l->edit, hwnd = l->b.hwnd;
    if (!e) return false;
    int i = l->edit_item;
    uint16_t *s = NULL;
    if (rt_wnd(e) && !cancel) {
        /* read while the editor is still attached, so the wrapper passes the read to the EDIT control */
        int n = (int)rt_msg_send(e, WM_GETTEXTLENGTH, 0, 0, true);
        s = (uint16_t *)rt_gui_xalloc((size_t)(n + 2) * 2);
        rt_msg_send(e, WM_GETTEXT, (uint64_t)(n + 1), (uint64_t)(uintptr_t)s, true);
    }
    if (rt_lv_get(hwnd) != l || l->edit != e) { free(s); return false; }
    l->edit = 0;
    l->edit_item = -1;
    bool ok = false;
    if (rt_lv_get(hwnd) == l && i >= 0 && i < l->count) {
        RtLvItem *it = l->items ? l->items[i] : NULL;
        uint8_t nm[112];
        void *tmp;
        rt_lv_edit_info(l, i, nm, s, &tmp);
        uint64_t r = rt_cc_notify(&l->b, RT_LVN_ENDLABELEDIT(l->b.unicode), nm);
        free(tmp);
        if (r && s && it && rt_lv_same(l, hwnd, i, it) && it->sub[0] != RT_LV_CB) {
            uint8_t lvi[88];
            memset(lvi, 0, sizeof(lvi));
            rt_cc_set64(lvi, 24, (uint64_t)(uintptr_t)s);
            ok = rt_lv_set_item(l, i, 0, RT_LVIF_TEXT, lvi, true);
        }
    }
    free(s);
    if (rt_wnd(e)) rt_wnd_destroy(e);
    if (rt_lv_get(hwnd) == l) rt_cc_invalidate(hwnd);
    return ok;
}

/* ---- keyboard ---- */
static void rt_lv_key(RtList *l, uint32_t vk) {
    uint64_t hwnd = l->b.hwnd;
    uint8_t nm[32];
    memset(nm, 0, sizeof(nm));
    rt_cc_set16(nm, 24, (uint16_t)vk);
    rt_cc_notify(&l->b, RT_LVN_KEYDOWN, nm);
    if (rt_lv_get(hwnd) != l || !l->count) return;
    bool shift = rt_key_state(RT_VK_SHIFT) < 0, ctrl = rt_key_state(RT_VK_CONTROL) < 0;
    bool multi = !(rt_lv_style(l) & RT_LVS_SINGLESEL), report = rt_lv_report(l);
    int cur = l->focus, n = l->count, target = -1;
    int page = report ? rt_lv_per_page(l) : rt_lv_per_col(l);
    switch (vk) {
    case RT_VK_UP: target = cur < 0 ? 0 : cur - 1; break;
    case RT_VK_DOWN: target = cur < 0 ? 0 : cur + 1; break;
    case RT_VK_HOME: target = 0; break;
    case RT_VK_END: target = n - 1; break;
    case RT_VK_PRIOR: target = cur < 0 ? 0 : cur - RT_MAX(page - 1, 1); break;
    case RT_VK_NEXT: target = cur < 0 ? 0 : cur + RT_MAX(page - 1, 1); break;
    case RT_VK_LEFT: case RT_VK_RIGHT:
        if (report) { rt_lv_scroll_to(l, l->top, l->xoff + (vk == RT_VK_LEFT ? -10 : 10)); return; }
        target = cur < 0 ? 0 : cur + (vk == RT_VK_LEFT ? -page : page);
        break;
    case RT_VK_SPACE:
        if (cur < 0) return;
        if (l->ex_style & RT_LVS_EX_CHECKBOXES) {
            uint32_t si = (rt_lv_st(l, cur) & RT_LVIS_STATEIMAGEMASK) >> 12;
            rt_lv_set_state(l, cur, (si == 2 ? 1u : 2u) << 12, RT_LVIS_STATEIMAGEMASK);
        } else if (ctrl && multi) rt_lv_set_state(l, cur, rt_lv_st(l, cur) ^ RT_LVIS_SELECTED, RT_LVIS_SELECTED);
        else if (!(rt_lv_st(l, cur) & RT_LVIS_SELECTED)) rt_lv_set_state(l, cur, RT_LVIS_SELECTED, RT_LVIS_SELECTED);
        if (rt_lv_get(hwnd) == l) l->mark = cur;
        return;
    case RT_VK_RETURN:
        rt_cc_notify_simple(&l->b, RT_NM_RETURN);
        if (rt_lv_get(hwnd) == l && l->focus >= 0) rt_lv_nmia(l, RT_LVN_ITEMACTIVATE, l->focus, 0, 0, 0);
        return;
    case RT_VK_F2:
        if (cur >= 0 && (rt_lv_style(l) & RT_LVS_EDITLABELS)) rt_lv_edit_label(l, cur);
        return;
    default: return;
    }
    target = RT_MAX(0, RT_MIN(target, n - 1));
    if (shift && multi) rt_lv_select_range(l, target, ctrl);
    else if (ctrl && multi) rt_lv_set_state(l, target, RT_LVIS_FOCUSED, RT_LVIS_FOCUSED);
    else rt_lv_select_only(l, target);
    if (rt_lv_get(hwnd) == l) rt_lv_ensure_visible(l, target, false);
}
/* Typing selects the next item whose label starts with what was typed in the last second. */
static void rt_lv_char(RtList *l, uint16_t ch) {
    if (ch < 32 || !l->count) return;
    if (!l->items) return; /* shortcut: owner-data lists don't search as you type, send LVN_ODFINDITEM when apps need it */
    uint32_t now = rt_msg_now();
    if (now - l->search_time > 1000) l->nsearch = 0;
    l->search_time = now;
    if (l->nsearch < 63) l->search[l->nsearch++] = ch;
    l->search[l->nsearch] = 0;
    uint64_t hwnd = l->b.hwnd;
    int start = RT_MAX(l->focus, 0), first = l->nsearch == 1 ? start + 1 : start;
    for (int k = 0; k < l->count; k++) {
        int i = (first + k) % l->count;
        uint16_t *s = rt_lv_text(l, i, 0);
        bool match = rt_lv_prefix(s, l->search);
        free(s);
        if (rt_lv_get(hwnd) != l) return;
        if (match) { rt_lv_select_only(l, i); if (rt_lv_get(hwnd) == l) rt_lv_ensure_visible(l, i, false); return; }
    }
}

/* ---- the window procedure ---- */
static void rt_lv_free(void *p) {
    RtList *l = (RtList *)p;
    for (int i = 0; l->items && i < l->count; i++) rt_lv_item_free(l->items[i]);
    free(l->items);
    free(l->odstate);
    free(l->cols);
    free(l);
}

static void rt_lv_set_view(RtList *l, uint32_t view) {
    if (l->edit) rt_lv_end_edit(l, true);
    l->view = view;
    l->top = l->xoff = 0;
    rt_lv_measure(l);
    rt_lv_layout_header(l);
    rt_lv_update_scroll(l);
    rt_cc_invalidate(l->b.hwnd);
}
static void rt_lv_set_ex_style(RtList *l, uint32_t mask, uint32_t val) {
    uint32_t old = l->ex_style;
    if (!mask) mask = 0xFFFFFFFFu;
    l->ex_style = (old & ~mask) | (val & mask);
    if ((l->ex_style & ~old & RT_LVS_EX_CHECKBOXES) && l->items) {
        /* check boxes appear unchecked on every item */
        for (int i = 0; i < l->count; i++)
            if (!(l->items[i]->state & RT_LVIS_STATEIMAGEMASK)) l->items[i]->state |= 1u << 12;
    }
    if ((old & ~l->ex_style & RT_LVS_EX_CHECKBOXES) && l->items)
        for (int i = 0; i < l->count; i++) l->items[i]->state &= ~RT_LVIS_STATEIMAGEMASK;
    RtWnd *hw = rt_wnd(l->header);
    if (hw && ((old ^ l->ex_style) & RT_LVS_EX_HEADERDRAGDROP)) {
        /* shortcut: HDS_DRAGDROP is set but the header doesn't drag items, reorder on drop when apps need it */
        if (l->ex_style & RT_LVS_EX_HEADERDRAGDROP) hw->style |= RT_HDS_DRAGDROP; else hw->style &= ~RT_HDS_DRAGDROP;
    }
    rt_lv_measure(l);
    rt_lv_update_scroll(l);
    rt_cc_invalidate(l->b.hwnd);
}

/* Mouse down: selection changes now, NM_CLICK comes with the button up. A plain click on an
   item that is already selected keeps the other selected items until the button comes up,
   so dragging them stays possible. */
static void rt_lv_mouse_down(RtList *l, uint32_t msg, uint64_t wp, int x, int y) {
    uint64_t hwnd = l->b.hwnd;
    if (l->edit) { rt_lv_end_edit(l, false); if (rt_lv_get(hwnd) != l) return; }
    rt_wnd_set_focus(hwnd);
    if (rt_lv_get(hwnd) != l) return;
    uint32_t f;
    int sub;
    int i = rt_lv_hit(l, x, y, &f, &sub, false);
    bool left = msg == WM_LBUTTONDOWN;
    l->ldown = left;
    l->rdown = !left;
    l->dragging = false;
    l->down_x = x; l->down_y = y;
    l->down_item = i;
    l->defer_sel = -1;
    l->down_was_focus = i >= 0 && i == l->focus && (rt_lv_st(l, i) & RT_LVIS_SELECTED);
    bool multi = !(rt_lv_style(l) & RT_LVS_SINGLESEL);
    uint32_t mods = (uint32_t)wp & (RT_MK_SHIFT | RT_MK_CONTROL);
    if (left && i >= 0 && (f & RT_LVHT_ONITEMSTATEICON) && (l->ex_style & RT_LVS_EX_CHECKBOXES)) {
        uint32_t si = (rt_lv_st(l, i) & RT_LVIS_STATEIMAGEMASK) >> 12;
        rt_lv_set_state(l, i, (si == 2 ? 1u : 2u) << 12, RT_LVIS_STATEIMAGEMASK);
        if (rt_lv_get(hwnd) == l) l->ldown = false;
        return;
    }
    if (!left) {
        if (i >= 0 && !(rt_lv_st(l, i) & RT_LVIS_SELECTED)) rt_lv_select_only(l, i);
        else if (i < 0) rt_lv_deselect_all(l, -1);
    } else if (i < 0) {
        if (!mods) rt_lv_deselect_all(l, -1);
    } else if (!multi) rt_lv_select_only(l, i);
    else if (mods & RT_MK_SHIFT) rt_lv_select_range(l, i, (mods & RT_MK_CONTROL) != 0);
    else if (mods & RT_MK_CONTROL) {
        uint32_t st = rt_lv_st(l, i);
        rt_lv_set_state(l, i, (st ^ RT_LVIS_SELECTED) | RT_LVIS_FOCUSED, RT_LVIS_SELECTED | RT_LVIS_FOCUSED);
        if (rt_lv_get(hwnd) == l) l->mark = i;
    } else if (rt_lv_st(l, i) & RT_LVIS_SELECTED) {
        l->defer_sel = i;
        rt_lv_set_state(l, i, RT_LVIS_FOCUSED, RT_LVIS_FOCUSED);
    } else rt_lv_select_only(l, i);
    if (rt_lv_get(hwnd) == l && (l->ldown || l->rdown)) rt_wnd_set_capture(hwnd);
}

RT_BUILTIN_WNDPROC(rt_lv_proc)
static uint64_t rt_lv_proc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) return 0;
    RtList *l = (RtList *)w->ctl;
    if (msg == WM_NCCREATE) {
        l = (RtList *)rt_gui_xalloc(sizeof(RtList));
        l->b.hwnd = hwnd;
        l->focus = l->mark = l->hot = l->edit_item = l->down_item = l->defer_sel = -1;
        l->bk = rt_sys_color(RT_COLOR_WINDOW);
        l->fg = RT_CLR_DEFAULT;
        l->text_bk = RT_CLR_DEFAULT;
        l->row_h = 16;
        l->list_dirty = true;
        if (!(w->style & RT_LVS_OWNERDATA)) l->items = (RtLvItem **)rt_gui_xalloc(sizeof(RtLvItem *) * 16);
        else l->odstate = (uint8_t *)rt_gui_xalloc(16);
        l->cap = 16;
        w->ctl = l;
        w->ctl_free = rt_lv_free;
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    }
    if (!l) return rt_def_window_proc(hwnd, msg, wp, lp, true);
    uint64_t res = 0;
    if (rt_cc_base_msg(&l->b, msg, wp, lp, &res)) {
        if (msg == WM_SETFONT) {
            if (rt_wnd(l->header)) rt_msg_send(l->header, WM_SETFONT, wp, lp, true);
            if (rt_lv_get(hwnd) == l) { rt_lv_measure(l); rt_lv_layout_header(l); rt_lv_update_scroll(l); }
        }
        return res;
    }
    bool wide = true;
    switch (msg) {
    case WM_CREATE: {
        rt_cc_base_init(&l->b, hwnd, lp);
        l->view = w->style & RT_LVS_TYPEMASK;
        uint32_t hs = WS_CHILD | ((w->style & RT_LVS_NOSORTHEADER) ? 0 : RT_HDS_BUTTONS) | ((w->style & RT_LVS_NOCOLUMNHEADER) ? RT_HDS_HIDDEN : 0);
        l->header = rt_wnd_create(0, (const uint16_t *)u"SysHeader32", 0, (const uint16_t *)u"", hs, 0, 0, 0, 0, hwnd, 0, w->hinst, 0, true,
                                  (uint64_t)(uintptr_t)u"SysHeader32", (uint64_t)(uintptr_t)u"");
        if (rt_lv_get(hwnd) != l) return (uint64_t)-1;
        if (!l->header) return (uint64_t)-1; /* creation fails without its header, as on Windows */
        rt_lv_measure(l);
        rt_lv_layout_header(l);
        rt_lv_update_scroll(l);
        return 0;
    }
    case WM_DESTROY: {
        rt_lv_delete_all(l, true);
        l = rt_lv_get(hwnd);
        if (!l || (rt_lv_style(l) & RT_LVS_SHAREIMAGELISTS)) return 0;
        /* the list view owns its image lists unless LVS_SHAREIMAGELISTS is set */
        uint64_t h[3] = {l->himl_normal, l->himl_small, l->himl_state};
        l->himl_normal = l->himl_small = l->himl_state = 0;
        for (int k = 0; k < 3; k++)
            if (h[k] && (k == 0 || h[k] != h[0]) && (k < 2 || h[k] != h[1])) rt_il_destroy(h[k]);
        return 0;
    }
    case WM_SIZE:
        rt_lv_layout_header(l);
        rt_lv_update_scroll(l);
        l->list_dirty = true;
        rt_cc_invalidate(hwnd);
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: case WM_PRINTCLIENT: {
        RtCcPaint p;
        if (rt_cc_paint_begin(hwnd, msg, wp, &p)) {
            rt_lv_paint(l, p.hdc, p.paint);
            rt_cc_paint_end(hwnd, &p);
        }
        return 0;
    }
    case WM_GETDLGCODE: return RT_DLGC_WANTARROWS | RT_DLGC_WANTCHARS;
    case WM_SETFOCUS: case WM_KILLFOCUS:
        l->focused = msg == WM_SETFOCUS;
        rt_cc_invalidate(hwnd);
        rt_cc_notify_simple(&l->b, msg == WM_SETFOCUS ? RT_NM_SETFOCUS : RT_NM_KILLFOCUS);
        return 0;
    case WM_ENABLE: case WM_SYSCOLORCHANGE: rt_cc_invalidate(hwnd); return 0;
    case WM_KEYDOWN: rt_lv_key(l, (uint32_t)wp); return 0;
    case WM_CHAR: rt_lv_char(l, (uint16_t)wp); return 0;
    case WM_LBUTTONDOWN: case WM_RBUTTONDOWN:
        rt_lv_mouse_down(l, msg, wp, RT_GET_X_LPARAM(lp), RT_GET_Y_LPARAM(lp));
        return 0;
    case WM_MOUSEMOVE:
        if ((l->ldown || l->rdown) && !l->dragging && l->down_item >= 0) {
            int x = RT_GET_X_LPARAM(lp), y = RT_GET_Y_LPARAM(lp);
            if (abs(x - l->down_x) > 4 || abs(y - l->down_y) > 4) {
                bool right = l->rdown;
                l->dragging = true;
                l->ldown = l->rdown = false;
                l->defer_sel = -1;
                if (g_capture == hwnd) rt_wnd_set_capture(0);
                if (l->down_item < l->count)
                    rt_lv_nmlv(l, right ? RT_LVN_BEGINRDRAG : RT_LVN_BEGINDRAG, l->down_item, 0, 0, 0, 0, l->down_x, l->down_y,
                               l->items ? l->items[l->down_item]->lparam : 0);
            }
        }
        return 0;
    case WM_LBUTTONUP: case WM_RBUTTONUP: {
        bool was = msg == WM_LBUTTONUP ? l->ldown : l->rdown;
        if (msg == WM_LBUTTONUP) l->ldown = false; else l->rdown = false;
        if (g_capture == hwnd) rt_wnd_set_capture(0);
        if (!was || l->dragging) return 0;
        int x = RT_GET_X_LPARAM(lp), y = RT_GET_Y_LPARAM(lp), sub;
        uint32_t f;
        int i = rt_lv_hit(l, x, y, &f, &sub, false);
        int defer = l->defer_sel;
        bool edit = l->down_was_focus && i >= 0 && i == l->down_item && (f & RT_LVHT_ONITEMLABEL) && (rt_lv_style(l) & RT_LVS_EDITLABELS);
        l->defer_sel = -1;
        rt_lv_nmia(l, msg == WM_LBUTTONUP ? RT_NM_CLICK : RT_NM_RCLICK, i, sub, x, y);
        if (rt_lv_get(hwnd) != l) return 0;
        if (msg == WM_RBUTTONUP) {
            int sx = x, sy = y;
            rt_wnd_client_to_screen(rt_wnd(hwnd), &sx, &sy);
            rt_msg_send(hwnd, WM_CONTEXTMENU, hwnd, RT_MAKELONG(sx, sy), true);
            return 0;
        }
        if (defer >= 0 && defer == i) rt_lv_select_only(l, defer);
        /* shortcut: a second click on the focused label edits it at once, wait out the double-click time when apps double-click labels */
        if (edit && rt_lv_get(hwnd) == l) rt_lv_edit_label(l, i);
        return 0;
    }
    case WM_LBUTTONDBLCLK: case WM_RBUTTONDBLCLK: {
        int x = RT_GET_X_LPARAM(lp), y = RT_GET_Y_LPARAM(lp), sub;
        uint32_t f;
        int i = rt_lv_hit(l, x, y, &f, &sub, false);
        rt_lv_nmia(l, msg == WM_LBUTTONDBLCLK ? RT_NM_DBLCLK : RT_NM_RDBLCLK, i, sub, x, y);
        if (msg == WM_LBUTTONDBLCLK && i >= 0 && rt_lv_get(hwnd) == l && i < l->count) rt_lv_nmia(l, RT_LVN_ITEMACTIVATE, i, sub, x, y);
        return 0;
    }
    case WM_CAPTURECHANGED:
        if (lp != hwnd) l->ldown = l->rdown = false;
        return 0;
    case WM_VSCROLL: case WM_HSCROLL: {
        bool report = rt_lv_report(l);
        if (msg == WM_VSCROLL && !report) return 0;
        RtRect c = rt_cc_client(hwnd);
        /* report rows scroll by rows, report columns by pixels, list view by columns */
        bool px = report && msg == WM_HSCROLL;
        int pos = px ? l->xoff : l->top;
        int line = px ? 10 : 1, page = px ? c.r : report ? rt_lv_per_page(l) : rt_lv_vis_cols(l);
        switch (RT_LOWORD(wp)) {
        case 0: pos -= line; break;               /* SB_LINEUP */
        case 1: pos += line; break;               /* SB_LINEDOWN */
        case 2: pos -= page; break;               /* SB_PAGEUP */
        case 3: pos += page; break;               /* SB_PAGEDOWN */
        case 4: case 5: pos = RT_HIWORD(wp); break; /* SB_THUMBPOSITION, SB_THUMBTRACK */
        case 6: pos = 0; break;                   /* SB_TOP */
        case 7: pos = 0x7FFFFFFF; break;          /* SB_BOTTOM */
        default: return 0;
        }
        if (px) rt_lv_scroll_to(l, l->top, pos); else rt_lv_scroll_to(l, pos, l->xoff);
        return 0;
    }
    case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL: {
        int notches = (int16_t)RT_HIWORD(wp) / 120;
        if (msg == WM_MOUSEHWHEEL) notches = -notches;
        if (rt_lv_report(l) && msg == WM_MOUSEWHEEL) rt_lv_scroll_to(l, l->top - notches * 3, l->xoff);
        else if (rt_lv_report(l)) rt_lv_scroll_to(l, l->top, l->xoff - notches * 30);
        else rt_lv_scroll_to(l, l->top - notches, 0);
        return 0;
    }
    case WM_STYLECHANGED:
        if ((int64_t)wp == GWL_STYLE && lp) {
            uint32_t o = rt_cc_u32((const void *)(uintptr_t)lp, 0), n = rt_cc_u32((const void *)(uintptr_t)lp, 4);
            RtWnd *hw = rt_wnd(l->header);
            if (hw) {
                if (n & RT_LVS_NOSORTHEADER) hw->style &= ~RT_HDS_BUTTONS; else hw->style |= RT_HDS_BUTTONS;
                if (n & RT_LVS_NOCOLUMNHEADER) hw->style |= RT_HDS_HIDDEN; else hw->style &= ~RT_HDS_HIDDEN;
            }
            if ((o ^ n) & RT_LVS_TYPEMASK) { rt_lv_set_view(l, n & RT_LVS_TYPEMASK); return 0; }
            rt_lv_layout_header(l);
            rt_lv_update_scroll(l);
        }
        rt_cc_invalidate(hwnd);
        return 0;
    case WM_NOTIFY: {
        uint8_t *nm = (uint8_t *)(uintptr_t)lp;
        if (nm && l->header && rt_cc_u64(nm, 0) == l->header) return rt_lv_header_notify(l, nm);
        return 0;
    }

    /* ---- LVM_* ---- */
    case 0x1000u: return l->bk; /* LVM_GETBKCOLOR */
    case 0x1001u: l->bk = (uint32_t)lp; rt_cc_invalidate(hwnd); return 1; /* LVM_SETBKCOLOR */
    case 0x1002u: return wp == 0 ? l->himl_normal : wp == 1 ? l->himl_small : wp == 2 ? l->himl_state : 0; /* LVM_GETIMAGELIST */
    case 0x1003u: { /* LVM_SETIMAGELIST */
        uint64_t *slot = wp == 0 ? &l->himl_normal : wp == 1 ? &l->himl_small : wp == 2 ? &l->himl_state : NULL;
        if (!slot) return 0;
        uint64_t old = *slot;
        *slot = lp;
        rt_lv_measure(l);
        rt_lv_update_scroll(l);
        rt_cc_invalidate(hwnd);
        return old;
    }
    case 0x1004u: return (uint64_t)l->count; /* LVM_GETITEMCOUNT */
    case 0x1005u: wide = false; /* fall through: LVM_GETITEMA */
    case 0x104Bu: return rt_lv_get_item(l, (uint8_t *)(uintptr_t)lp, wide, NULL); /* LVM_GETITEMW */
    case 0x1006u: wide = false; /* fall through: LVM_SETITEMA */
    case 0x104Cu: { /* LVM_SETITEMW */
        const uint8_t *lvi = (const uint8_t *)(uintptr_t)lp;
        if (!lvi) return 0;
        return rt_lv_set_item(l, rt_cc_i32(lvi, 4), rt_cc_i32(lvi, 8), rt_cc_u32(lvi, 0), lvi, wide);
    }
    case 0x1007u: wide = false; /* fall through: LVM_INSERTITEMA */
    case 0x104Du: return (uint64_t)(int64_t)rt_lv_insert(l, (const uint8_t *)(uintptr_t)lp, wide); /* LVM_INSERTITEMW */
    case 0x1008u: return rt_lv_delete(l, (int)wp); /* LVM_DELETEITEM */
    case 0x1009u: return rt_lv_delete_all(l, false); /* LVM_DELETEALLITEMS */
    /* shortcut: the callback mask is only stored and the list keeps those states itself, ask the parent for them when apps rely on it */
    case 0x100Au: return l->cb_mask; /* LVM_GETCALLBACKMASK */
    case 0x100Bu: l->cb_mask = (uint32_t)wp; return 1; /* LVM_SETCALLBACKMASK */
    case 0x100Cu: return (uint64_t)(int64_t)rt_lv_next(l, (int)wp, (uint32_t)lp); /* LVM_GETNEXTITEM */
    case 0x100Du: wide = false; /* fall through: LVM_FINDITEMA */
    case 0x1053u: return (uint64_t)(int64_t)rt_lv_find(l, (int)wp, (const uint8_t *)(uintptr_t)lp, wide); /* LVM_FINDITEMW */
    case 0x100Eu: { /* LVM_GETITEMRECT: rect.left in is the LVIR_ code */
        if (!lp || (int)wp < 0 || (int)wp >= l->count) return 0;
        int code = rt_cc_i32((const void *)(uintptr_t)lp, 0);
        RtLvRects r;
        rt_lv_rects(l, (int)wp, 0, &r);
        RtRect out;
        switch (code) {
        case RT_LVIR_BOUNDS: out = r.bounds; break;
        case RT_LVIR_ICON: out = r.icon; break;
        case RT_LVIR_LABEL: out = rt_lv_report(l) ? r.label : r.text; break;
        case RT_LVIR_SELECTBOUNDS: out = rt_lv_sel_rect(l, &r); break;
        default: return 0;
        }
        rt_rect_write((void *)(uintptr_t)lp, out);
        return 1;
    }
    case 0x1010u: { /* LVM_GETITEMPOSITION */
        if (!lp || (int)wp < 0 || (int)wp >= l->count) return 0;
        RtLvRects r;
        rt_lv_rects(l, (int)wp, 0, &r);
        rt_cc_set32((void *)(uintptr_t)lp, 0, (uint32_t)r.bounds.l);
        rt_cc_set32((void *)(uintptr_t)lp, 4, (uint32_t)r.bounds.t);
        return 1;
    }
    case 0x1011u: wide = false; /* fall through: LVM_GETSTRINGWIDTHA */
    case 0x1057u: { /* LVM_GETSTRINGWIDTHW */
        if (!lp) return 0;
        uint16_t *s = rt_cc_str(lp, wide);
        int tw = rt_cc_font_width(rt_cc_font(hwnd), s, -1);
        free(s);
        return (uint64_t)tw;
    }
    case 0x1012u: case 0x1039u: { /* LVM_HITTEST, LVM_SUBITEMHITTEST */
        uint8_t *ht = (uint8_t *)(uintptr_t)lp;
        if (!ht) return (uint64_t)-1;
        uint32_t f;
        int sub;
        int i = rt_lv_hit(l, rt_cc_i32(ht, 0), rt_cc_i32(ht, 4), &f, &sub, msg == 0x1039u);
        rt_cc_set32(ht, 8, f);
        rt_cc_set32(ht, 12, (uint32_t)i);
        if (msg == 0x1039u) rt_cc_set32(ht, 16, (uint32_t)(i >= 0 ? sub : -1));
        return (uint64_t)(int64_t)i;
    }
    case 0x1013u: /* LVM_ENSUREVISIBLE */
        if ((int)wp < 0 || (int)wp >= l->count) return 0;
        rt_lv_ensure_visible(l, (int)wp, lp != 0);
        return 1;
    case 0x1014u: { /* LVM_SCROLL(dx, dy) */
        int dx = (int)wp, dy = (int)lp;
        if (rt_lv_report(l)) {
            /* whole rows: dy rounds to the nearest row */
            int rows = (dy + (dy >= 0 ? l->row_h / 2 : -l->row_h / 2)) / l->row_h;
            rt_lv_scroll_to(l, l->top + rows, l->xoff + dx);
        } else {
            if (dy) return 0;
            /* list view scrolls by whole columns: dx pixels rounded up to columns */
            int cx = RT_MAX(rt_lv_list_cx(l), 1);
            int cols = dx > 0 ? (dx + cx - 1) / cx : dx < 0 ? -((-dx + cx - 1) / cx) : 0;
            rt_lv_scroll_to(l, l->top + cols, 0);
        }
        return 1;
    }
    case 0x1015u: /* LVM_REDRAWITEMS */
        for (int i = RT_MAX((int)wp, 0); i <= (int)lp && i < l->count; i++) rt_lv_invalidate_item(l, i);
        return 1;
    case 0x1016u: return 1; /* LVM_ARRANGE: list and report views are always arranged */
    case 0x1017u: case 0x1076u: return rt_lv_edit_label(l, (int)wp); /* LVM_EDITLABELA/W */
    case 0x1018u: return l->edit; /* LVM_GETEDITCONTROL */
    case 0x10B3u: rt_lv_end_edit(l, true); return 0; /* LVM_CANCELEDITLABEL */
    case 0x1019u: wide = false; /* fall through: LVM_GETCOLUMNA */
    case 0x105Fu: return rt_lv_get_col(l, (int)wp, (uint8_t *)(uintptr_t)lp, wide); /* LVM_GETCOLUMNW */
    case 0x101Au: wide = false; /* fall through: LVM_SETCOLUMNA */
    case 0x1060u: return rt_lv_set_col(l, (int)wp, (const uint8_t *)(uintptr_t)lp, wide); /* LVM_SETCOLUMNW */
    case 0x101Bu: wide = false; /* fall through: LVM_INSERTCOLUMNA */
    case 0x1061u: return (uint64_t)(int64_t)rt_lv_insert_col(l, (int)wp, (const uint8_t *)(uintptr_t)lp, wide); /* LVM_INSERTCOLUMNW */
    case 0x101Cu: return rt_lv_delete_col(l, (int)wp); /* LVM_DELETECOLUMN */
    case 0x101Du: { /* LVM_GETCOLUMNWIDTH */
        if (l->view == RT_LV_VIEW_LIST) return (uint64_t)rt_lv_list_cx(l);
        RtHeader *h = rt_hd_get(l->header);
        if (!rt_lv_report(l) || !h || (int)wp < 0 || (int)wp >= rt_lv_ncols(l)) return 0;
        return (uint64_t)h->items[wp].cxy;
    }
    case 0x101Eu: return rt_lv_set_col_width(l, (int)wp, (int)(int16_t)RT_LOWORD(lp)); /* LVM_SETCOLUMNWIDTH */
    case 0x101Fu: return l->header; /* LVM_GETHEADER */
    case 0x1021u: g_last_error = 120; return 0; /* LVM_CREATEDRAGIMAGE; shortcut: no drag images, build one from the item's row when an app needs it */
    case 0x1023u: return l->fg; /* LVM_GETTEXTCOLOR */
    case 0x1024u: l->fg = (uint32_t)lp; rt_cc_invalidate(hwnd); return 1; /* LVM_SETTEXTCOLOR */
    case 0x1025u: return l->text_bk; /* LVM_GETTEXTBKCOLOR */
    case 0x1026u: l->text_bk = (uint32_t)lp; rt_cc_invalidate(hwnd); return 1; /* LVM_SETTEXTBKCOLOR */
    case 0x1027u: return (uint64_t)(rt_lv_report(l) ? l->top : l->top * rt_lv_per_col(l)); /* LVM_GETTOPINDEX */
    case 0x1028u: return (uint64_t)(rt_lv_report(l) ? rt_lv_per_page(l) : rt_lv_per_col(l) * rt_lv_vis_cols(l)); /* LVM_GETCOUNTPERPAGE */
    case 0x1029u: /* LVM_GETORIGIN: list and report views have none */
        if (lp) { rt_cc_set32((void *)(uintptr_t)lp, 0, 0); rt_cc_set32((void *)(uintptr_t)lp, 4, 0); }
        return 0;
    case 0x102Au: rt_lv_invalidate_item(l, (int)wp); return 1; /* LVM_UPDATE */
    case 0x102Bu: { /* LVM_SETITEMSTATE */
        const uint8_t *lvi = (const uint8_t *)(uintptr_t)lp;
        if (!lvi) return 0;
        uint32_t st = rt_cc_u32(lvi, 12), sm = rt_cc_u32(lvi, 16);
        if ((int)wp == -1) return rt_lv_set_state_all(l, st, sm);
        return rt_lv_set_state(l, (int)wp, st, sm);
    }
    case 0x102Cu: return ((int)wp >= 0 && (int)wp < l->count) ? (rt_lv_st(l, (int)wp) & (uint32_t)lp) : 0; /* LVM_GETITEMSTATE */
    case 0x102Du: wide = false; /* fall through: LVM_GETITEMTEXTA */
    case 0x1073u: { /* LVM_GETITEMTEXTW */
        uint8_t *lvi = (uint8_t *)(uintptr_t)lp;
        if (!lvi) return 0;
        rt_cc_set32(lvi, 0, RT_LVIF_TEXT);
        rt_cc_set32(lvi, 4, (uint32_t)wp);
        int n = 0;
        if (!rt_lv_get_item(l, lvi, wide, &n)) { rt_cc_copy_out(rt_cc_u64(lvi, 24), rt_cc_i32(lvi, 32), NULL, wide); return 0; }
        return (uint64_t)n;
    }
    case 0x102Eu: wide = false; /* fall through: LVM_SETITEMTEXTA */
    case 0x1074u: { /* LVM_SETITEMTEXTW */
        const uint8_t *lvi = (const uint8_t *)(uintptr_t)lp;
        if (!lvi || !l->items) return 0;
        return rt_lv_set_item(l, (int)wp, rt_cc_i32(lvi, 8), RT_LVIF_TEXT, lvi, wide);
    }
    case 0x102Fu: { /* LVM_SETITEMCOUNT */
        int n = (int)wp;
        if (n < 0) return 0;
        if (l->items) return rt_lv_reserve(l, n);
        if (!rt_lv_reserve(l, n)) { g_last_error = 8; return 0; }
        if (n > l->count) memset(l->odstate + l->count, 0, (size_t)(n - l->count));
        l->count = n;
        if (l->focus >= n) l->focus = -1;
        if (l->mark >= n) l->mark = -1;
        if (l->hot >= n) l->hot = -1;
        if (l->edit && l->edit_item >= n) rt_lv_end_edit(l, true);
        if (rt_lv_get(hwnd) != l) return 1;
        l->list_dirty = true;
        rt_lv_update_scroll(l);
        rt_cc_invalidate(hwnd);
        return 1;
    }
    case 0x1030u: return rt_lv_sort(l, lp, wp, false); /* LVM_SORTITEMS(lParamSort, compare) */
    case 0x1051u: return rt_lv_sort(l, lp, wp, true); /* LVM_SORTITEMSEX */
    case 0x1032u: return (uint64_t)rt_lv_selcount(l); /* LVM_GETSELECTEDCOUNT */
    case 0x1034u: case 0x1075u: { /* LVM_GETISEARCHSTRINGA/W */
        if (!l->nsearch || rt_msg_now() - l->search_time > 1000) return 0;
        if (lp) rt_cc_copy_out(lp, msg == 0x1075u ? l->nsearch + 1 : l->nsearch * 3 + 1, l->search, msg == 0x1075u);
        return (uint64_t)l->nsearch;
    }
    case 0x1036u: { uint32_t o = l->ex_style; rt_lv_set_ex_style(l, (uint32_t)wp, (uint32_t)lp); return o; } /* LVM_SETEXTENDEDLISTVIEWSTYLE */
    case 0x1037u: return l->ex_style; /* LVM_GETEXTENDEDLISTVIEWSTYLE */
    case 0x1038u: { /* LVM_GETSUBITEMRECT: rect.top is the column, rect.left the LVIR_ code */
        uint8_t *rc = (uint8_t *)(uintptr_t)lp;
        if (!rc || (int)wp < 0 || (int)wp >= l->count) return 0;
        int sub = rt_cc_i32(rc, 4), code = rt_cc_i32(rc, 0);
        RtLvRects r;
        rt_lv_rects(l, (int)wp, 0, &r);
        RtRect out;
        if (sub == 0) {
            /* column 0's bounds are the whole row, as on Windows */
            out = code == RT_LVIR_ICON ? r.icon : code == RT_LVIR_LABEL ? (rt_lv_report(l) ? r.label : r.text) : r.bounds;
        } else {
            int x0, x1;
            if (!rt_lv_report(l) || sub < 0 || sub >= rt_lv_ncols(l) || !rt_lv_col_span(l, sub, &x0, &x1)) return 0;
            out = rt_rect(x0, r.bounds.t, x1, r.bounds.b);
            if (code == RT_LVIR_ICON) out.r = out.l; /* no subitem images */
        }
        rt_rect_write(rc, out);
        return 1;
    }
    case 0x103Au: { /* LVM_SETCOLUMNORDERARRAY */
        RtHeader *h = rt_hd_get(l->header);
        if (!h) return 0;
        uint64_t r = rt_msg_send(l->header, 0x1212u, wp, lp, true);
        rt_cc_invalidate(hwnd);
        return r;
    }
    case 0x103Bu: return rt_hd_get(l->header) ? rt_msg_send(l->header, 0x1211u, wp, lp, true) : 0; /* LVM_GETCOLUMNORDERARRAY */
    case 0x103Cu: { int o = l->hot; l->hot = (int)wp; return (uint64_t)(int64_t)o; } /* LVM_SETHOTITEM */
    case 0x103Du: return (uint64_t)(int64_t)l->hot; /* LVM_GETHOTITEM */
    case 0x1042u: return (uint64_t)(int64_t)l->mark; /* LVM_GETSELECTIONMARK */
    case 0x1043u: { int o = l->mark; l->mark = (int)lp; return (uint64_t)(int64_t)o; } /* LVM_SETSELECTIONMARK */
    case 0x108Eu: /* LVM_SETVIEW */
        if (wp > RT_LV_VIEW_LIST) return (uint64_t)-1; /* tile view isn't supported */
        if (wp != l->view) rt_lv_set_view(l, (uint32_t)wp);
        return 1;
    case 0x108Fu: return l->view; /* LVM_GETVIEW */
    case 0x10B6u: { /* LVM_ISITEMVISIBLE */
        if ((int)wp < 0 || (int)wp >= l->count) return 0;
        RtLvRects r;
        rt_lv_rects(l, (int)wp, 0, &r);
        RtRect c = rt_cc_client(hwnd);
        c.t = l->hdr_h;
        return !rt_rect_empty(rt_rect_isect(r.bounds, c));
    }
    default:
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    }
}

static void rt_cc_register_list(void) {
    rt_cc_register_header();
    rt_cc_register((const uint16_t *)u"SysListView32", rt_lv_proc, rt_lv_proc_entry, CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW, 0);
}
