/* ============================ comctl32: tree view (SysTreeView32) ============================
   Items form a tree under an invisible root. The rows on screen are the items whose
   ancestors are all expanded, in order; `top` is the first row shown. Notifications follow
   Windows: TVM_EXPAND notifies only until an item has been expanded once (the TVIS_EXPANDEDONCE
   rule in Microsoft's TVM_EXPAND remarks), user expansion always notifies, selecting a hidden
   item expands its parents, deleting the selection moves it to the next sibling, else the
   parent, else the previous sibling (gui_comctl_win64.c checks all but the last two
   fallbacks).

   Item handles are table indexes above RT_TV_HBASE, so stale or foreign handles are
   rejected instead of dereferenced.
   shortcut: every row is one item height (TVIF_INTEGRAL is stored, not laid out), there is
   no horizontal scrolling, and TVS_SINGLEEXPAND does not fold the other branches; add them
   when an app's tree depends on them.

   Layout (as classic comctl32): every level is `indent` pixels wide; with TVS_LINESATROOT
   root items get a level for their lines and buttons; then the state image, the image and
   the label, whose rectangle is the text plus 2 pixels on each side. */

#define RT_TVS_HASBUTTONS 0x1u
#define RT_TVS_HASLINES 0x2u
#define RT_TVS_LINESATROOT 0x4u
#define RT_TVS_EDITLABELS 0x8u
#define RT_TVS_DISABLEDRAGDROP 0x10u
#define RT_TVS_SHOWSELALWAYS 0x20u
#define RT_TVS_CHECKBOXES 0x100u
#define RT_TVS_TRACKSELECT 0x200u
#define RT_TVS_SINGLEEXPAND 0x400u
#define RT_TVS_FULLROWSELECT 0x1000u
#define RT_TVS_NOSCROLL 0x2000u
#define RT_TVS_NONEVENHEIGHT 0x4000u

#define RT_TVIF_TEXT 0x1u
#define RT_TVIF_IMAGE 0x2u
#define RT_TVIF_PARAM 0x4u
#define RT_TVIF_STATE 0x8u
#define RT_TVIF_HANDLE 0x10u
#define RT_TVIF_SELECTEDIMAGE 0x20u
#define RT_TVIF_CHILDREN 0x40u
#define RT_TVIF_INTEGRAL 0x80u
#define RT_TVIF_EXPANDEDIMAGE 0x200u
#define RT_TVIF_DI_SETITEM 0x1000u

#define RT_TVIS_SELECTED 0x2u
#define RT_TVIS_CUT 0x4u
#define RT_TVIS_DROPHILITED 0x8u
#define RT_TVIS_BOLD 0x10u
#define RT_TVIS_EXPANDED 0x20u
#define RT_TVIS_EXPANDEDONCE 0x40u
#define RT_TVIS_EXPANDPARTIAL 0x80u
#define RT_TVIS_OVERLAYMASK 0xF00u
#define RT_TVIS_STATEIMAGEMASK 0xF000u

#define RT_TVI_ROOT ((uint64_t)(int64_t)-0x10000)
#define RT_TVI_FIRST ((uint64_t)(int64_t)-0x0FFFF)
#define RT_TVI_LAST ((uint64_t)(int64_t)-0x0FFFE)
#define RT_TVI_SORT ((uint64_t)(int64_t)-0x0FFFD)

#define RT_TVE_COLLAPSE 0x1u
#define RT_TVE_EXPAND 0x2u
#define RT_TVE_TOGGLE 0x3u
#define RT_TVE_EXPANDPARTIAL 0x4000u
#define RT_TVE_COLLAPSERESET 0x8000u

#define RT_TVGN_ROOT 0x0u
#define RT_TVGN_NEXT 0x1u
#define RT_TVGN_PREVIOUS 0x2u
#define RT_TVGN_PARENT 0x3u
#define RT_TVGN_CHILD 0x4u
#define RT_TVGN_FIRSTVISIBLE 0x5u
#define RT_TVGN_NEXTVISIBLE 0x6u
#define RT_TVGN_PREVIOUSVISIBLE 0x7u
#define RT_TVGN_DROPHILITE 0x8u
#define RT_TVGN_CARET 0x9u
#define RT_TVGN_LASTVISIBLE 0xAu
#define RT_TVGN_NEXTSELECTED 0xBu

#define RT_TVC_UNKNOWN 0u
#define RT_TVC_BYMOUSE 1u
#define RT_TVC_BYKEYBOARD 2u

#define RT_TVHT_NOWHERE 0x1u
#define RT_TVHT_ONITEMICON 0x2u
#define RT_TVHT_ONITEMLABEL 0x4u
#define RT_TVHT_ONITEMINDENT 0x8u
#define RT_TVHT_ONITEMBUTTON 0x10u
#define RT_TVHT_ONITEMRIGHT 0x20u
#define RT_TVHT_ONITEMSTATEICON 0x40u
#define RT_TVHT_ABOVE 0x100u
#define RT_TVHT_BELOW 0x200u
#define RT_TVHT_TORIGHT 0x400u
#define RT_TVHT_TOLEFT 0x800u
#define RT_TVHT_ONITEM (RT_TVHT_ONITEMICON | RT_TVHT_ONITEMLABEL | RT_TVHT_ONITEMSTATEICON)

/* notifications: A, W */
#define RT_TVN_SELCHANGING(u) ((u) ? (uint32_t)-450 : (uint32_t)-401)
#define RT_TVN_SELCHANGED(u) ((u) ? (uint32_t)-451 : (uint32_t)-402)
#define RT_TVN_GETDISPINFO(u) ((u) ? (uint32_t)-452 : (uint32_t)-403)
#define RT_TVN_SETDISPINFO(u) ((u) ? (uint32_t)-453 : (uint32_t)-404)
#define RT_TVN_ITEMEXPANDING(u) ((u) ? (uint32_t)-454 : (uint32_t)-405)
#define RT_TVN_ITEMEXPANDED(u) ((u) ? (uint32_t)-455 : (uint32_t)-406)
#define RT_TVN_BEGINDRAG(u) ((u) ? (uint32_t)-456 : (uint32_t)-407)
#define RT_TVN_BEGINRDRAG(u) ((u) ? (uint32_t)-457 : (uint32_t)-408)
#define RT_TVN_DELETEITEM(u) ((u) ? (uint32_t)-458 : (uint32_t)-409)
#define RT_TVN_BEGINLABELEDIT(u) ((u) ? (uint32_t)-459 : (uint32_t)-410)
#define RT_TVN_ENDLABELEDIT(u) ((u) ? (uint32_t)-460 : (uint32_t)-411)
#define RT_TVN_KEYDOWN ((uint32_t)-412)

#define RT_TV_HBASE 0x7E000000ULL
#define RT_I_IMAGECALLBACK (-1)
#define RT_I_CHILDRENCALLBACK (-1)
#define RT_I_CHILDRENAUTO (-2)

typedef struct RtTvItem {
    struct RtTvItem *parent, *first, *last, *next, *prev;
    uint64_t handle;
    uint16_t *text;          /* NULL for LPSTR_TEXTCALLBACK */
    int image, sel_image, exp_image;
    int children;            /* cChildren as given, or RT_I_CHILDRENAUTO */
    uint32_t state;
    uint64_t lparam;
    int integral;
    int depth;               /* root items are 0 */
} RtTvItem;

typedef struct {
    RtCcBase b;
    RtTvItem root;
    RtTvItem **tab;          /* handle table */
    int ntab, captab, free_hint;
    int count;
    RtTvItem *sel, *drop, *insert_mark;
    RtTvItem **rows;         /* the items on rows, rebuilt when the tree or expansion changes */
    int nrows, caprows;
    bool rows_dirty;
    int top;                 /* first row shown */
    int indent;
    int item_h;
    bool item_h_set;
    uint64_t himl, himl_state;
    uint32_t bk, text_color, line_color, insert_color;
    bool focused;
    uint32_t ex_style;
    uint64_t tooltips;
    /* mouse */
    bool ldown, rdown, dragging;
    int down_x, down_y;
    RtTvItem *down_item;
    uint32_t down_hit;
    /* incremental search */
    uint16_t search[64];
    int nsearch;
    uint32_t search_time;
    /* label editing */
    uint64_t edit;
    RtTvItem *edit_item;
    uint64_t edit_proc;
    bool edit_unicode;
    uint64_t bold_font, bold_of;
} RtTree;

static RtTree *rt_tv_get(uint64_t hwnd) {
    RtWnd *w = rt_wnd(hwnd);
    return w ? (RtTree *)w->ctl : NULL;
}

/* ---- items and handles ---- */
static RtTvItem *rt_tv_item(RtTree *t, uint64_t h) {
    if (h == RT_TVI_ROOT) return &t->root;
    if (h < RT_TV_HBASE || h >= RT_TV_HBASE + (uint64_t)t->ntab) return NULL;
    return t->tab[h - RT_TV_HBASE];
}
static uint64_t rt_tv_h(const RtTvItem *it) { return it ? it->handle : 0; }

static RtTvItem *rt_tv_new_item(RtTree *t) {
    int slot = -1;
    for (int i = t->free_hint; i < t->ntab; i++) if (!t->tab[i]) { slot = i; break; }
    if (slot < 0) {
        if (t->ntab == t->captab) {
            int cap = t->captab ? t->captab * 2 : 64;
            RtTvItem **n = (RtTvItem **)realloc(t->tab, sizeof(RtTvItem *) * (size_t)cap);
            if (!n) return NULL;
            t->tab = n; t->captab = cap;
        }
        slot = t->ntab++;
    }
    RtTvItem *it = (RtTvItem *)calloc(1, sizeof(RtTvItem));
    if (!it) return NULL;
    t->tab[slot] = it;
    t->free_hint = slot + 1;
    it->handle = RT_TV_HBASE + (uint64_t)slot;
    it->children = RT_I_CHILDRENAUTO;
    it->integral = 1;
    t->count++;
    return it;
}

static bool rt_tv_is_ancestor(const RtTvItem *anc, const RtTvItem *it) {
    for (const RtTvItem *p = it; p; p = p->parent) if (p == anc) return true;
    return false;
}

static void rt_tv_unlink(RtTvItem *it) {
    RtTvItem *p = it->parent;
    if (!p) return;
    if (it->prev) it->prev->next = it->next; else p->first = it->next;
    if (it->next) it->next->prev = it->prev; else p->last = it->prev;
    it->next = it->prev = NULL;
}
/* Insert `it` under `p` after `after` (NULL: first). */
static void rt_tv_link(RtTvItem *p, RtTvItem *it, RtTvItem *after) {
    it->parent = p;
    it->depth = p->parent ? p->depth + 1 : 0;
    if (!after) {
        it->prev = NULL; it->next = p->first;
        if (p->first) p->first->prev = it; else p->last = it;
        p->first = it;
    } else {
        it->prev = after; it->next = after->next;
        if (after->next) after->next->prev = it; else p->last = it;
        after->next = it;
    }
}

/* ---- the rows ---- */
static void rt_tv_rows_add(RtTree *t, RtTvItem *it) {
    for (RtTvItem *c = it->first; c; c = c->next) {
        if (t->nrows == t->caprows) {
            t->caprows = t->caprows ? t->caprows * 2 : 64;
            t->rows = (RtTvItem **)realloc(t->rows, sizeof(RtTvItem *) * (size_t)t->caprows);
            if (!t->rows) rt_trap("out of memory in a tree view");
        }
        t->rows[t->nrows++] = c;
        if (c->state & RT_TVIS_EXPANDED) rt_tv_rows_add(t, c);
    }
}
static void rt_tv_rows(RtTree *t) {
    if (!t->rows_dirty) return;
    t->nrows = 0;
    rt_tv_rows_add(t, &t->root);
    t->rows_dirty = false;
}
/* Row of `it`, or -1 when a parent is collapsed. */
static int rt_tv_row_of(RtTree *t, const RtTvItem *it) {
    rt_tv_rows(t);
    for (int i = 0; i < t->nrows; i++) if (t->rows[i] == it) return i;
    return -1;
}
static int rt_tv_page(RtTree *t) {
    RtRect c = rt_cc_client(t->b.hwnd);
    int n = (c.b - c.t) / RT_MAX(t->item_h, 1);
    return RT_MAX(n, 1);
}

/* Keep `top` in range and the vertical scroll bar's state in step with it. */
static void rt_tv_update_scroll(RtTree *t) {
    rt_tv_rows(t);
    int page = rt_tv_page(t);
    int max_top = RT_MAX(0, t->nrows - page);
    if (t->top > max_top) t->top = max_top;
    if (t->top < 0) t->top = 0;
    RtWnd *w = rt_wnd(t->b.hwnd);
    if (w && (w->style & WS_VSCROLL)) {
        RtScroll *s = &w->sb[1];
        s->min = 0; s->max = RT_MAX(t->nrows - 1, 0); s->page = page; s->pos = t->top;
        w->upd_frame = true;
    }
}
static void rt_tv_scroll_to(RtTree *t, int top) {
    int old = t->top;
    t->top = top;
    rt_tv_update_scroll(t);
    if (t->top != old) rt_cc_invalidate(t->b.hwnd);
}

/* ---- metrics ---- */
static void rt_tv_measure(RtTree *t) {
    if (t->item_h_set) return;
    int h = rt_cc_font_height(rt_cc_font(t->b.hwnd)) + 3;
    RtImageList *il = rt_il(t->himl);
    if (il && il->cy > h) h = il->cy;
    RtImageList *sl = rt_il(t->himl_state);
    if (sl && sl->cy > h) h = sl->cy;
    RtWnd *w = rt_wnd(t->b.hwnd);
    if (w && !(w->style & RT_TVS_NONEVENHEIGHT)) h &= ~1;
    t->item_h = RT_MAX(h, 1);
}
static uint32_t rt_tv_style(RtTree *t) { RtWnd *w = rt_wnd(t->b.hwnd); return w ? w->style : 0; }

/* Text of an item, asking the parent for callback text. Caller frees. */
static uint64_t rt_tv_dispinfo(RtTree *t, RtTvItem *it, uint32_t mask, uint8_t *nm, void **buf_out);
static uint16_t *rt_tv_text(RtTree *t, RtTvItem *it) {
    if (it->text) return rt_gui_wdup(it->text, -1);
    uint8_t nm[80];
    void *buf = NULL;
    rt_tv_dispinfo(t, it, RT_TVIF_TEXT, nm, &buf);
    uint64_t p = rt_cc_u64(nm, 24 + 24);
    uint16_t *s = rt_cc_str(p, t->b.unicode);
    free(buf);
    return s;
}
static int rt_tv_image(RtTree *t, RtTvItem *it, bool selected) {
    int img = (selected && it->sel_image != RT_I_IMAGECALLBACK) ? it->sel_image : it->image;
    bool cb = selected ? it->sel_image == RT_I_IMAGECALLBACK : it->image == RT_I_IMAGECALLBACK;
    if (!cb) return img;
    uint8_t nm[80];
    rt_tv_dispinfo(t, it, selected ? RT_TVIF_SELECTEDIMAGE : RT_TVIF_IMAGE, nm, NULL);
    return rt_cc_i32(nm, 24 + (selected ? 40 : 36));
}
static bool rt_tv_has_children(RtTree *t, RtTvItem *it) {
    if (it->children == RT_I_CHILDRENAUTO) return it->first != NULL;
    if (it->children == RT_I_CHILDRENCALLBACK) {
        uint8_t nm[80];
        rt_tv_dispinfo(t, it, RT_TVIF_CHILDREN, nm, NULL);
        return rt_cc_i32(nm, 24 + 44) != 0;
    }
    return it->children != 0;
}

/* Horizontal positions of an item's parts. */
typedef struct { int line_x, state_x, image_x, text_x, text_r; bool has_line; } RtTvParts;
static int rt_tv_state_w(RtTree *t) {
    RtImageList *sl = rt_il(t->himl_state);
    if (sl) return sl->cx;
    return (rt_tv_style(t) & RT_TVS_CHECKBOXES) ? 16 : 0;
}
static RtTvParts rt_tv_parts(RtTree *t, RtTvItem *it, uint64_t hdc) {
    RtTvParts p;
    uint32_t st = rt_tv_style(t);
    int level = it->depth + (((st & RT_TVS_LINESATROOT) && (st & (RT_TVS_HASLINES | RT_TVS_HASBUTTONS))) ? 1 : 0);
    p.has_line = level > 0;
    p.line_x = (level - 1) * t->indent + t->indent / 2;
    p.state_x = level * t->indent;
    int sw = ((it->state & RT_TVIS_STATEIMAGEMASK) || (st & RT_TVS_CHECKBOXES)) ? rt_tv_state_w(t) : 0;
    p.image_x = p.state_x + sw;
    RtImageList *il = rt_il(t->himl);
    p.text_x = p.image_x + (il ? il->cx + 3 : 0);
    uint16_t *s = rt_tv_text(t, it);
    int tw;
    if (hdc) rt_cc_text_size(hdc, s, -1, &tw, NULL);
    else tw = rt_cc_font_width((it->state & RT_TVIS_BOLD) && t->bold_font ? t->bold_font : rt_cc_font(t->b.hwnd), s, -1);
    free(s);
    p.text_r = p.text_x + tw + 4;
    return p;
}
static RtRect rt_tv_row_rect(RtTree *t, int row) {
    RtRect c = rt_cc_client(t->b.hwnd);
    int y = (row - t->top) * t->item_h;
    return rt_rect(0, y, c.r, y + t->item_h);
}

/* ---- notifications ----
   NMTREEVIEW: hdr 0, action 24, itemOld 32, itemNew 88 (TVITEM: mask 0, hItem 8, state 16,
   stateMask 20, pszText 24, cchTextMax 32, iImage 36, iSelectedImage 40, cChildren 44,
   lParam 48), ptDrag 144; 152 bytes. */
static void rt_tv_fill_item(RtTree *t, uint8_t *tvi, RtTvItem *it, uint32_t mask, void **text_out) {
    memset(tvi, 0, 56);
    if (!it) return;
    rt_cc_set32(tvi, 0, mask);
    rt_cc_set64(tvi, 8, it->handle);
    rt_cc_set32(tvi, 16, it->state);
    rt_cc_set32(tvi, 20, 0xFFFFu);
    rt_cc_set32(tvi, 36, (uint32_t)it->image);
    rt_cc_set32(tvi, 40, (uint32_t)it->sel_image);
    rt_cc_set32(tvi, 44, (uint32_t)(it->children == RT_I_CHILDRENAUTO ? (it->first ? 1 : 0) : it->children));
    rt_cc_set64(tvi, 48, it->lparam);
    if ((mask & RT_TVIF_TEXT) && text_out) {
        if (!it->text) rt_cc_set64(tvi, 24, RT_TEXTCALLBACK);
        else if (t->b.unicode) { *text_out = rt_gui_wdup(it->text, -1); rt_cc_set64(tvi, 24, (uint64_t)(uintptr_t)*text_out); }
        else { *text_out = rt_gui_w2a(it->text, -1); rt_cc_set64(tvi, 24, (uint64_t)(uintptr_t)*text_out); }
    }
}
static uint64_t rt_tv_notify_tv(RtTree *t, uint32_t code, uint32_t action, uint32_t mask, RtTvItem *old, RtTvItem *nw, int x, int y) {
    uint8_t nm[152];
    memset(nm, 0, sizeof(nm));
    void *t1 = NULL, *t2 = NULL;
    rt_cc_set32(nm, 24, action);
    rt_tv_fill_item(t, nm + 32, old, mask, &t1);
    rt_tv_fill_item(t, nm + 88, nw, mask, &t2);
    rt_cc_set32(nm, 144, (uint32_t)x);
    rt_cc_set32(nm, 148, (uint32_t)y);
    uint64_t r = rt_cc_notify(&t->b, code, nm);
    free(t1); free(t2);
    return r;
}
/* TVN_GETDISPINFO for `mask`. `nm` (80 bytes: hdr, TVITEM at 24) gets the answer; for
   text, the buffer handed to the parent goes to *buf_out for the caller to free. */
static uint64_t rt_tv_dispinfo(RtTree *t, RtTvItem *it, uint32_t mask, uint8_t *nm, void **buf_out) {
    memset(nm, 0, 80);
    uint8_t *tvi = nm + 24;
    rt_cc_set32(tvi, 0, mask);
    rt_cc_set64(tvi, 8, it->handle);
    rt_cc_set32(tvi, 16, it->state);
    rt_cc_set64(tvi, 48, it->lparam);
    rt_cc_set32(tvi, 36, (uint32_t)it->image);
    rt_cc_set32(tvi, 40, (uint32_t)it->sel_image);
    void *buf = NULL;
    if (mask & RT_TVIF_TEXT) {
        buf = rt_gui_xalloc(520);
        rt_cc_set64(tvi, 24, (uint64_t)(uintptr_t)buf);
        rt_cc_set32(tvi, 32, 260);
    }
    uint64_t r = rt_cc_notify(&t->b, RT_TVN_GETDISPINFO(t->b.unicode), nm);
    uint32_t got = rt_cc_u32(tvi, 0);
    if (got & RT_TVIF_DI_SETITEM) {
        /* the parent asks the control to keep the answer */
        if ((mask & RT_TVIF_TEXT) && rt_cc_u64(tvi, 24)) { free(it->text); it->text = rt_cc_str(rt_cc_u64(tvi, 24), t->b.unicode); }
        if (mask & RT_TVIF_IMAGE) it->image = rt_cc_i32(tvi, 36);
        if (mask & RT_TVIF_SELECTEDIMAGE) it->sel_image = rt_cc_i32(tvi, 40);
        if (mask & RT_TVIF_CHILDREN) it->children = rt_cc_i32(tvi, 44);
    }
    if (buf_out) *buf_out = buf; else free(buf);
    return r;
}

/* ---- deleting ---- */
static void rt_tv_free_item(RtTree *t, RtTvItem *it) {
    if (t->sel == it) t->sel = NULL;
    if (t->drop == it) t->drop = NULL;
    if (t->insert_mark == it) t->insert_mark = NULL;
    if (t->down_item == it) t->down_item = NULL;
    if (t->edit_item == it) t->edit_item = NULL;
    int slot = (int)(it->handle - RT_TV_HBASE);
    if (slot >= 0 && slot < t->ntab) { t->tab[slot] = NULL; if (slot < t->free_hint) t->free_hint = slot; }
    free(it->text);
    free(it);
    t->count--;
}
/* Delete the children of `it`, the deepest first, each with TVN_DELETEITEM. */
static void rt_tv_delete_children(RtTree *t, RtTvItem *it, bool notify);
static void rt_tv_delete_one(RtTree *t, RtTvItem *it, bool notify) {
    rt_tv_delete_children(t, it, notify);
    if (notify) rt_tv_notify_tv(t, RT_TVN_DELETEITEM(t->b.unicode), RT_TVC_UNKNOWN, RT_TVIF_HANDLE | RT_TVIF_PARAM, it, NULL, 0, 0);
    rt_tv_unlink(it);
    t->rows_dirty = true; /* the row cache must not hand a later TVN_DELETEITEM handler the freed item */
    rt_tv_free_item(t, it);
}
static void rt_tv_delete_children(RtTree *t, RtTvItem *it, bool notify) {
    while (it->first) rt_tv_delete_one(t, it->first, notify);
}

/* ---- selection and expansion ---- */
static bool rt_tv_select(RtTree *t, RtTvItem *it, uint32_t cause);
static bool rt_tv_ensure_visible(RtTree *t, RtTvItem *it, bool *expanded);

/* TVM_EXPAND and user expansion. `user`: always notify. Returns TRUE as TVM_EXPAND does. */
static bool rt_tv_expand(RtTree *t, RtTvItem *it, uint32_t code, bool user) {
    if (!it || it == &t->root) return false;
    uint32_t action = code & 3u;
    if (action == RT_TVE_TOGGLE) action = (it->state & RT_TVIS_EXPANDED) ? RT_TVE_COLLAPSE : RT_TVE_EXPAND;
    bool notify = user || !(it->state & RT_TVIS_EXPANDEDONCE);
    uint64_t h = it->handle;
    if (action == RT_TVE_COLLAPSE) {
        if (!(it->state & RT_TVIS_EXPANDED)) return false;
        if (notify && rt_tv_notify_tv(t, RT_TVN_ITEMEXPANDING(t->b.unicode), RT_TVE_COLLAPSE, RT_TVIF_HANDLE | RT_TVIF_STATE | RT_TVIF_PARAM, NULL, it, 0, 0)) return false;
        if (rt_tv_item(t, h) != it) return false;
        it->state &= ~RT_TVIS_EXPANDED;
        if (code & RT_TVE_COLLAPSERESET) { it->state &= ~RT_TVIS_EXPANDEDONCE; rt_tv_delete_children(t, it, true); }
        t->rows_dirty = true;
        /* a selection inside the collapsed part moves to the item */
        if (t->sel && t->sel != it && rt_tv_is_ancestor(it, t->sel)) rt_tv_select(t, it, RT_TVC_UNKNOWN);
        if (rt_tv_item(t, h) != it) return true;
        rt_tv_update_scroll(t);
        rt_cc_invalidate(t->b.hwnd);
        if (notify) rt_tv_notify_tv(t, RT_TVN_ITEMEXPANDED(t->b.unicode), RT_TVE_COLLAPSE, RT_TVIF_HANDLE | RT_TVIF_STATE | RT_TVIF_PARAM, NULL, it, 0, 0);
        return true;
    }
    if (action != RT_TVE_EXPAND) return false;
    if (!rt_tv_has_children(t, it)) return false;
    if ((it->state & RT_TVIS_EXPANDED) && !(code & RT_TVE_EXPANDPARTIAL)) return true;
    if (notify && rt_tv_notify_tv(t, RT_TVN_ITEMEXPANDING(t->b.unicode), RT_TVE_EXPAND, RT_TVIF_HANDLE | RT_TVIF_STATE | RT_TVIF_PARAM, NULL, it, 0, 0)) return false;
    if (rt_tv_item(t, h) != it || !it->first) return false;
    it->state |= RT_TVIS_EXPANDED;
    if (code & RT_TVE_EXPANDPARTIAL) it->state |= RT_TVIS_EXPANDPARTIAL; else it->state &= ~RT_TVIS_EXPANDPARTIAL;
    t->rows_dirty = true;
    rt_tv_update_scroll(t);
    rt_cc_invalidate(t->b.hwnd);
    if (notify) {
        it->state |= RT_TVIS_EXPANDEDONCE;
        rt_tv_notify_tv(t, RT_TVN_ITEMEXPANDED(t->b.unicode), RT_TVE_EXPAND, RT_TVIF_HANDLE | RT_TVIF_STATE | RT_TVIF_PARAM, NULL, it, 0, 0);
    }
    return true;
}

/* Expand the parents of `it` and scroll it into view. Returns whether it scrolled. */
static bool rt_tv_ensure_visible(RtTree *t, RtTvItem *it, bool *expanded) {
    if (!it || it == &t->root) return false;
    uint64_t h = it->handle;
    RtTvItem *chain[256];
    int n = 0;
    for (RtTvItem *p = it->parent; p && p != &t->root && n < 256; p = p->parent) chain[n++] = p;
    for (int i = n - 1; i >= 0; i--) {
        if (!(chain[i]->state & RT_TVIS_EXPANDED)) {
            rt_tv_expand(t, chain[i], RT_TVE_EXPAND, true);
            if (expanded) *expanded = true;
            if (rt_tv_item(t, h) != it) return false;
        }
    }
    int row = rt_tv_row_of(t, it);
    if (row < 0) return false;
    int page = rt_tv_page(t), top = t->top;
    if (row < top) top = row;
    else if (row >= top + page) top = row - page + 1;
    if (top == t->top) return false;
    rt_tv_scroll_to(t, top);
    return true;
}

static void rt_tv_invalidate_item(RtTree *t, RtTvItem *it) {
    int row = it ? rt_tv_row_of(t, it) : -1;
    if (row >= 0) rt_cc_invalidate_rect(t->b.hwnd, rt_tv_row_rect(t, row));
}

/* Move the caret (the selection) to `it` (NULL: none), with TVN_SELCHANGING/ED. */
static bool rt_tv_select(RtTree *t, RtTvItem *it, uint32_t cause) {
    RtTvItem *old = t->sel;
    if (old == it) { if (it) rt_tv_ensure_visible(t, it, NULL); return true; }
    uint64_t hold = rt_tv_h(old), hnew = rt_tv_h(it);
    uint32_t mask = RT_TVIF_TEXT | RT_TVIF_HANDLE | RT_TVIF_STATE | RT_TVIF_PARAM;
    if (rt_tv_notify_tv(t, RT_TVN_SELCHANGING(t->b.unicode), cause, mask, old, it, 0, 0)) return false;
    /* the parent may have deleted either item meanwhile */
    old = hold ? rt_tv_item(t, hold) : NULL;
    it = hnew ? rt_tv_item(t, hnew) : NULL;
    if (hnew && !it) return false;
    if (old) { old->state &= ~RT_TVIS_SELECTED; rt_tv_invalidate_item(t, old); }
    t->sel = it;
    if (it) { it->state |= RT_TVIS_SELECTED; rt_tv_ensure_visible(t, it, NULL); rt_tv_invalidate_item(t, it); }
    old = hold ? rt_tv_item(t, hold) : NULL;
    it = hnew ? rt_tv_item(t, hnew) : NULL;
    rt_tv_notify_tv(t, RT_TVN_SELCHANGED(t->b.unicode), cause, mask, old, it, 0, 0);
    return true;
}

/* TVM_GETNEXTITEM */
static RtTvItem *rt_tv_next(RtTree *t, RtTvItem *it, uint32_t code) {
    rt_tv_rows(t);
    switch (code & 0xFFu) {
    case RT_TVGN_ROOT: return t->root.first;
    case RT_TVGN_CARET: return t->sel;
    case RT_TVGN_DROPHILITE: return t->drop;
    case RT_TVGN_FIRSTVISIBLE: return t->top < t->nrows ? t->rows[t->top] : NULL;
    case RT_TVGN_LASTVISIBLE: return t->nrows ? t->rows[t->nrows - 1] : NULL;
    case RT_TVGN_NEXTSELECTED: {
        /* single selection: the caret is the only selected item */
        if (!it || it == &t->root) return t->sel;
        return NULL;
    }
    default: break;
    }
    if (!it) {
        if ((code & 0xFFu) == RT_TVGN_CHILD) return t->root.first;
        return NULL;
    }
    switch (code & 0xFFu) {
    case RT_TVGN_NEXT: return it == &t->root ? NULL : it->next;
    case RT_TVGN_PREVIOUS: return it == &t->root ? NULL : it->prev;
    case RT_TVGN_PARENT: return (it == &t->root || it->parent == &t->root) ? NULL : it->parent;
    case RT_TVGN_CHILD: return it->first;
    case RT_TVGN_NEXTVISIBLE: case RT_TVGN_PREVIOUSVISIBLE: {
        int row = rt_tv_row_of(t, it);
        if (row < 0) return NULL;
        row += (code & 0xFFu) == RT_TVGN_NEXTVISIBLE ? 1 : -1;
        return (row >= 0 && row < t->nrows) ? t->rows[row] : NULL;
    }
    default: return NULL;
    }
}

/* ---- TVM_INSERTITEM, GETITEM, SETITEM ---- */
static int rt_tv_cmp_text(RtTree *t, RtTvItem *a, const uint16_t *b) {
    uint16_t *s = rt_tv_text(t, a);
    int r = rt_wcsicmp16(s, b);
    free(s);
    return r;
}

/* Apply the fields of TVITEM(EX) `tvi` that `mask` names. */
static void rt_tv_apply(RtTree *t, RtTvItem *it, const uint8_t *tvi, uint32_t mask, bool wide, bool ex) {
    if (mask & RT_TVIF_TEXT) {
        uint64_t p = rt_cc_u64(tvi, 24);
        free(it->text);
        it->text = p == RT_TEXTCALLBACK ? NULL : rt_cc_str(p, wide);
    }
    if (mask & RT_TVIF_IMAGE) it->image = rt_cc_i32(tvi, 36);
    if (mask & RT_TVIF_SELECTEDIMAGE) it->sel_image = rt_cc_i32(tvi, 40);
    if (mask & RT_TVIF_CHILDREN) it->children = rt_cc_i32(tvi, 44);
    if (mask & RT_TVIF_PARAM) it->lparam = rt_cc_u64(tvi, 48);
    if (mask & RT_TVIF_STATE) {
        uint32_t sm = rt_cc_u32(tvi, 20), sv = rt_cc_u32(tvi, 16);
        /* selection goes through TVM_SELECTITEM; SETITEM changes the other bits */
        sm &= ~(uint32_t)RT_TVIS_SELECTED;
        uint32_t ns = (it->state & ~sm) | (sv & sm);
        if ((ns ^ it->state) & RT_TVIS_EXPANDED) t->rows_dirty = true;
        it->state = ns;
    }
    if (ex && (mask & RT_TVIF_INTEGRAL)) it->integral = RT_MAX(1, rt_cc_i32(tvi, 56));
    if (ex && (mask & RT_TVIF_EXPANDEDIMAGE)) it->exp_image = rt_cc_i32(tvi, 72);
}

static uint64_t rt_tv_insert(RtTree *t, const uint8_t *tis, bool wide) {
    if (!tis) return 0;
    uint64_t hp = rt_cc_u64(tis, 0), ha = rt_cc_u64(tis, 8);
    const uint8_t *tvi = tis + 16;
    RtTvItem *p = (!hp || hp == RT_TVI_ROOT) ? &t->root : rt_tv_item(t, hp);
    if (!p) return 0;
    RtTvItem *after = NULL;
    uint32_t mask = rt_cc_u32(tvi, 0);
    RtTvItem *it = rt_tv_new_item(t);
    if (!it) { g_last_error = 8; return 0; }
    it->parent = p;
    rt_tv_apply(t, it, tvi, mask & ~(uint32_t)RT_TVIF_STATE, wide, true);
    if (mask & RT_TVIF_STATE) {
        uint32_t sm = rt_cc_u32(tvi, 20), sv = rt_cc_u32(tvi, 16);
        it->state = sv & sm & ~(uint32_t)RT_TVIS_SELECTED;
    }
    if (!(mask & RT_TVIF_TEXT)) it->text = rt_gui_wdup((const uint16_t *)u"", 0);
    if (ha == RT_TVI_FIRST) after = NULL;
    else if (ha == RT_TVI_SORT) {
        after = NULL;
        uint16_t *key = rt_tv_text(t, it);
        for (RtTvItem *c = p->first; c; c = c->next) {
            if (rt_tv_cmp_text(t, c, key) > 0) break;
            after = c;
        }
        free(key);
    } else if (ha == RT_TVI_LAST || !ha || ha == RT_TVI_ROOT) after = p->last;
    else {
        RtTvItem *a = rt_tv_item(t, ha);
        /* a sibling under another parent: Windows appends */
        after = (a && a->parent == p) ? a : p->last;
    }
    rt_tv_link(p, it, after);
    t->rows_dirty = true;
    rt_tv_update_scroll(t);
    if (p == &t->root || rt_tv_row_of(t, p) >= 0) rt_cc_invalidate(t->b.hwnd);
    return it->handle;
}

/* TVM_GETITEM(EX): fills what the mask asks for. */
static bool rt_tv_get_item(RtTree *t, uint8_t *tvi, bool wide) {
    if (!tvi) return false;
    RtTvItem *it = rt_tv_item(t, rt_cc_u64(tvi, 8));
    if (!it || it == &t->root) return false;
    uint32_t mask = rt_cc_u32(tvi, 0);
    if (mask & RT_TVIF_TEXT) {
        uint64_t buf = rt_cc_u64(tvi, 24);
        int cap = rt_cc_i32(tvi, 32);
        if (!it->text) {
            /* callback text: ask the parent, as Windows does */
            uint16_t *s = rt_tv_text(t, it);
            rt_cc_copy_out(buf, cap, s, wide);
            free(s);
        } else rt_cc_copy_out(buf, cap, it->text, wide);
    }
    if (mask & RT_TVIF_IMAGE) rt_cc_set32(tvi, 36, (uint32_t)it->image);
    if (mask & RT_TVIF_SELECTEDIMAGE) rt_cc_set32(tvi, 40, (uint32_t)it->sel_image);
    if (mask & RT_TVIF_CHILDREN) rt_cc_set32(tvi, 44, (uint32_t)(it->children == RT_I_CHILDRENAUTO ? (it->first ? 1 : 0) : it->children));
    if (mask & RT_TVIF_PARAM) rt_cc_set64(tvi, 48, it->lparam);
    if (mask & RT_TVIF_STATE) rt_cc_set32(tvi, 16, it->state & rt_cc_u32(tvi, 20));
    if (mask & RT_TVIF_INTEGRAL) rt_cc_set32(tvi, 56, (uint32_t)it->integral);
    if (mask & RT_TVIF_EXPANDEDIMAGE) rt_cc_set32(tvi, 72, (uint32_t)it->exp_image);
    return true;
}
static bool rt_tv_set_item(RtTree *t, const uint8_t *tvi, bool wide) {
    if (!tvi) return false;
    RtTvItem *it = rt_tv_item(t, rt_cc_u64(tvi, 8));
    if (!it || it == &t->root) return false;
    rt_tv_apply(t, it, tvi, rt_cc_u32(tvi, 0), wide, true);
    rt_tv_update_scroll(t);
    rt_cc_invalidate(t->b.hwnd);
    return true;
}

/* ---- hit testing ---- */
static RtTvItem *rt_tv_hit(RtTree *t, int x, int y, uint32_t *flags) {
    RtRect c = rt_cc_client(t->b.hwnd);
    uint32_t f = 0;
    if (x < 0) f |= RT_TVHT_TOLEFT; else if (x >= c.r) f |= RT_TVHT_TORIGHT;
    if (y < 0) f |= RT_TVHT_ABOVE; else if (y >= c.b) f |= RT_TVHT_BELOW;
    if (f) { *flags = f; return NULL; }
    rt_tv_rows(t);
    int row = t->top + y / RT_MAX(t->item_h, 1);
    if (row >= t->nrows) { *flags = RT_TVHT_NOWHERE; return NULL; }
    RtTvItem *it = t->rows[row];
    RtTvParts p = rt_tv_parts(t, it, 0);
    /* the item's own level column is its button, the columns left of it are indent */
    if (x < p.state_x - t->indent) f = RT_TVHT_ONITEMINDENT;
    else if (x < p.state_x) f = RT_TVHT_ONITEMBUTTON;
    else if (x < p.image_x) f = RT_TVHT_ONITEMSTATEICON;
    else if (x < p.text_x) f = RT_TVHT_ONITEMICON;
    else if (x < p.text_r) f = RT_TVHT_ONITEMLABEL;
    else f = RT_TVHT_ONITEMRIGHT;
    *flags = f;
    return it;
}

/* ---- painting ---- */
static void rt_tv_dot_v(uint64_t hdc, int x, int y0, int y1, uint32_t cr) {
    for (int y = y0; y < y1; y++) if (((x + y) & 1) == 0) rt_cc_fill(hdc, rt_rect(x, y, x + 1, y + 1), cr);
}
static void rt_tv_dot_h(uint64_t hdc, int x0, int x1, int y, uint32_t cr) {
    for (int x = x0; x < x1; x++) if (((x + y) & 1) == 0) rt_cc_fill(hdc, rt_rect(x, y, x + 1, y + 1), cr);
}
/* The dotted focus rectangle, drawn with XOR like DrawFocusRect. */
static void rt_cc_focus_rect(uint64_t hdc, RtRect r) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(hdc);
    if (!dc) { rt_gdi_unlock(); return; }
    for (int x = r.l; x < r.r; x += 2) {
        rt_fill_px_color(dc, rt_dc_dev_to_px(dc, rt_rect(rt_dc_lx(dc, x), rt_dc_ly(dc, r.t), rt_dc_lx(dc, x + 1), rt_dc_ly(dc, r.t + 1))), 0, 6);
        if (r.b - 1 > r.t) rt_fill_px_color(dc, rt_dc_dev_to_px(dc, rt_rect(rt_dc_lx(dc, x), rt_dc_ly(dc, r.b - 1), rt_dc_lx(dc, x + 1), rt_dc_ly(dc, r.b))), 0, 6);
    }
    for (int y = r.t + 2; y < r.b - 1; y += 2) {
        rt_fill_px_color(dc, rt_dc_dev_to_px(dc, rt_rect(rt_dc_lx(dc, r.l), rt_dc_ly(dc, y), rt_dc_lx(dc, r.l + 1), rt_dc_ly(dc, y + 1))), 0, 6);
        if (r.r - 1 > r.l) rt_fill_px_color(dc, rt_dc_dev_to_px(dc, rt_rect(rt_dc_lx(dc, r.r - 1), rt_dc_ly(dc, y), rt_dc_lx(dc, r.r), rt_dc_ly(dc, y + 1))), 0, 6);
    }
    rt_gdi_unlock();
}
/* A check box for TVS_CHECKBOXES (state 1 unchecked, 2 checked). */
static void rt_cc_checkbox(uint64_t hdc, RtRect r, bool checked) {
    int s = RT_MIN(13, RT_MIN(r.r - r.l, r.b - r.t));
    RtRect b = rt_rect(r.l + (r.r - r.l - s) / 2, r.t + (r.b - r.t - s) / 2, 0, 0);
    b.r = b.l + s; b.b = b.t + s;
    rt_cc_fill_sys(hdc, b, RT_COLOR_WINDOW);
    rt_cc_frame(hdc, b, rt_sys_color(RT_COLOR_BTNSHADOW));
    if (checked) {
        uint32_t cr = rt_sys_color(RT_COLOR_WINDOWTEXT);
        for (int i = 0; i < 7; i++) {
            int x = b.l + 3 + i, y = (i < 3) ? b.t + 5 + i : b.t + 9 - (i - 2);
            rt_cc_vline(hdc, x, y, y + 3, cr);
        }
    }
}
static uint64_t rt_tv_bold_font(RtTree *t) {
    uint64_t f = rt_cc_font(t->b.hwnd);
    if (t->bold_font && t->bold_of == f) return t->bold_font;
    if (t->bold_font) rt_gdi_delete(t->bold_font);
    t->bold_font = 0;
    rt_gdi_lock();
    RtGdiObj *o = rt_gdi_get(f, RT_GO_FONT);
    uint8_t lf[92];
    bool ok = o && o->font;
    if (ok) memcpy(lf, o->font->lf, 92);
    rt_gdi_unlock();
    if (!ok) return f;
    int32_t weight = 700;
    memcpy(lf + 16, &weight, 4);
    t->bold_font = rt_font_create(lf);
    t->bold_of = f;
    return t->bold_font ? t->bold_font : f;
}

/* NMTVCUSTOMDRAW: NMCUSTOMDRAW (hdr, dwDrawStage 24, hdc 32, rc 40, dwItemSpec 56,
   uItemState 64, lItemlParam 72), clrText 80, clrTextBk 84, iLevel 88; 96 bytes. */
static uint64_t rt_tv_custom_draw(RtTree *t, uint8_t *cd, uint32_t stage, uint64_t hdc, RtRect rc, RtTvItem *it, uint32_t istate, uint32_t fg, uint32_t bk) {
    memset(cd, 0, 96);
    rt_cc_set32(cd, 80, fg);
    rt_cc_set32(cd, 84, bk);
    rt_cc_set32(cd, 24, stage);
    rt_cc_set64(cd, 32, hdc);
    rt_rect_write(cd + 40, rc);
    if (it) {
        rt_cc_set64(cd, 56, it->handle);
        rt_cc_set32(cd, 64, istate);
        rt_cc_set64(cd, 72, it->lparam);
        rt_cc_set32(cd, 88, (uint32_t)it->depth);
    }
    return rt_cc_notify(&t->b, RT_NM_CUSTOMDRAW, cd);
}

static void rt_tv_paint(RtTree *t, uint64_t hdc, RtRect clip) {
    rt_tv_rows(t);
    RtRect c = rt_cc_client(t->b.hwnd);
    uint32_t st = rt_tv_style(t);
    RtWnd *w = rt_wnd(t->b.hwnd);
    bool enabled = w && !(w->style & WS_DISABLED);
    uint32_t bk = t->bk != RT_CLR_NONE ? t->bk : rt_sys_color(enabled ? RT_COLOR_WINDOW : RT_COLOR_BTNFACE);
    uint32_t fg = t->text_color != RT_CLR_NONE ? t->text_color : rt_sys_color(enabled ? RT_COLOR_WINDOWTEXT : RT_COLOR_GRAYTEXT);
    uint32_t line = t->line_color != RT_CLR_DEFAULT ? t->line_color : rt_sys_color(RT_COLOR_GRAYTEXT);
    uint8_t cd[96];
    uint64_t cdr = rt_tv_custom_draw(t, cd, RT_CDDS_PREPAINT, hdc, c, NULL, 0, fg, bk);
    if (cdr & RT_CDRF_SKIPDEFAULT) return;
    rt_cc_fill(hdc, clip, bk);
    RtImageList *il = rt_il(t->himl), *sl = rt_il(t->himl_state);
    for (int row = t->top; row < t->nrows; row++) {
        RtRect rr = rt_tv_row_rect(t, row);
        if (rr.t >= c.b) break;
        if (rr.b <= clip.t || rr.t >= clip.b) continue;
        uint64_t h = t->rows[row]->handle;
        RtTvItem *it = t->rows[row];
        bool selected = (it == t->sel && (t->focused || (st & RT_TVS_SHOWSELALWAYS))) || (it->state & RT_TVIS_DROPHILITED);
        uint32_t istate = (it == t->sel ? RT_CDIS_SELECTED : 0) | ((it == t->sel && t->focused) ? RT_CDIS_FOCUS : 0);
        uint32_t tfg = fg, tbk = bk;
        bool hilite = false;
        if (selected) {
            hilite = true;
            if (t->focused || (it->state & RT_TVIS_DROPHILITED)) { tbk = rt_sys_color(RT_COLOR_HIGHLIGHT); tfg = rt_sys_color(RT_COLOR_HIGHLIGHTTEXT); }
            else { tbk = rt_sys_color(RT_COLOR_BTNFACE); tfg = rt_sys_color(RT_COLOR_BTNTEXT); }
        }
        uint64_t idr = 0;
        if (cdr & RT_CDRF_NOTIFYITEMDRAW) {
            idr = rt_tv_custom_draw(t, cd, RT_CDDS_ITEMPREPAINT, hdc, rr, it, istate, tfg, tbk);
            if (rt_tv_item(t, h) != it) break;
            tfg = rt_cc_u32(cd, 80); tbk = rt_cc_u32(cd, 84);
            if (idr & RT_CDRF_SKIPDEFAULT) continue;
        }
        RtTvParts p = rt_tv_parts(t, it, hdc);
        int mid = rr.t + t->item_h / 2;
        /* lines */
        if (st & RT_TVS_HASLINES) {
            if (p.has_line) {
                bool first_root = !it->prev && it->parent == &t->root;
                rt_tv_dot_v(hdc, p.line_x, first_root ? mid : rr.t, it->next ? rr.b : mid + 1, line);
                rt_tv_dot_h(hdc, p.line_x, p.state_x, mid, line);
            }
            int lx = p.line_x;
            for (RtTvItem *a = it->parent; a && a != &t->root; a = a->parent) {
                lx -= t->indent;
                bool a_line = a->depth + (((st & RT_TVS_LINESATROOT) && (st & (RT_TVS_HASLINES | RT_TVS_HASBUTTONS))) ? 1 : 0) > 0;
                if (a->next && a_line) rt_tv_dot_v(hdc, lx, rr.t, rr.b, line);
            }
        }
        /* button */
        if ((st & RT_TVS_HASBUTTONS) && p.has_line && rt_tv_has_children(t, it)) {
            if (rt_tv_item(t, h) != it) break;
            RtRect b = rt_rect(p.line_x - 4, mid - 4, p.line_x + 5, mid + 5);
            rt_cc_fill(hdc, b, bk);
            rt_cc_frame(hdc, b, rt_sys_color(RT_COLOR_BTNSHADOW));
            uint32_t pc = rt_sys_color(RT_COLOR_WINDOWTEXT);
            rt_cc_hline(hdc, b.l + 2, b.r - 2, mid, pc);
            if (!(it->state & RT_TVIS_EXPANDED)) rt_cc_vline(hdc, p.line_x, b.t + 2, b.b - 2, pc);
        }
        /* state image or check box */
        int si = (int)((it->state & RT_TVIS_STATEIMAGEMASK) >> 12);
        if (sl && si) rt_il_draw(t->himl_state, si, hdc, p.state_x, rr.t + (t->item_h - sl->cy) / 2, 0, 0, RT_CLR_NONE, RT_CLR_DEFAULT, RT_ILD_TRANSPARENT);
        else if (!sl && (st & RT_TVS_CHECKBOXES)) rt_cc_checkbox(hdc, rt_rect(p.state_x, rr.t, p.image_x, rr.b), si == 2);
        /* image */
        if (il) {
            int img = rt_tv_image(t, it, it == t->sel);
            if (rt_tv_item(t, h) != it) break;
            uint32_t ov = it->state & RT_TVIS_OVERLAYMASK;
            if (img >= 0) rt_il_draw(t->himl, img, hdc, p.image_x, rr.t + (t->item_h - il->cy) / 2, 0, 0, RT_CLR_NONE, RT_CLR_DEFAULT,
                                     RT_ILD_TRANSPARENT | ov | ((it->state & RT_TVIS_CUT) ? RT_ILD_BLEND50 : 0));
        }
        /* label */
        RtRect tr = rt_rect(p.text_x, rr.t, p.text_r, rr.b);
        if ((st & RT_TVS_FULLROWSELECT) && !(st & RT_TVS_HASLINES)) tr.r = c.r;
        if (hilite || (cdr & RT_CDRF_NOTIFYITEMDRAW)) { if (tbk != RT_CLR_NONE && tbk != RT_CLR_DEFAULT) rt_cc_fill(hdc, tr, tbk); }
        uint16_t *s = rt_tv_text(t, it);
        if (rt_tv_item(t, h) != it) { free(s); break; }
        if (it->state & RT_TVIS_BOLD) rt_gdi_select(hdc, rt_tv_bold_font(t));
        rt_cc_text(hdc, s, -1, rt_rect(tr.l + 2, tr.t, tr.r, tr.b), RT_DT_SINGLELINE | RT_DT_VCENTER | RT_DT_NOPREFIX, tfg);
        if (it->state & RT_TVIS_BOLD) rt_gdi_select(hdc, rt_cc_font(t->b.hwnd));
        free(s);
        if (it == t->sel && t->focused) rt_cc_focus_rect(hdc, tr);
        if (idr & RT_CDRF_NOTIFYPOSTPAINT) rt_tv_custom_draw(t, cd, RT_CDDS_ITEMPOSTPAINT, hdc, rr, it, istate, tfg, tbk);
    }
    if (t->insert_mark) {
        int row = rt_tv_row_of(t, t->insert_mark);
        if (row >= 0) {
            RtRect rr = rt_tv_row_rect(t, row);
            RtTvParts p = rt_tv_parts(t, t->insert_mark, hdc);
            rt_cc_fill(hdc, rt_rect(p.text_x, rr.b - 1, p.text_r, rr.b + 1), t->insert_color);
        }
    }
    if (cdr & RT_CDRF_NOTIFYPOSTPAINT) rt_tv_custom_draw(t, cd, RT_CDDS_POSTPAINT, hdc, c, NULL, 0, fg, bk);
}

/* ---- label editing ----
   The edit control is a child "EDIT" window; Enter ends the edit, Escape cancels it, and
   losing the focus ends it, as on Windows. The tree reads the keys through a subclass of
   the edit's window procedure. */
static bool rt_tv_end_edit(RtTree *t, bool cancel);
RT_BUILTIN_WNDPROC(rt_tv_edit_proc)
static uint64_t rt_tv_edit_proc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    uint64_t tree = rt_cc_parent(hwnd);
    RtTree *t = rt_tv_get(tree);
    if (!t || t->edit != hwnd) return rt_def_window_proc(hwnd, msg, wp, lp, true);
    uint64_t orig = t->edit_proc;
    bool ou = t->edit_unicode;
    if (msg == WM_GETDLGCODE) return RT_DLGC_WANTALLKEYS | rt_call_proc_conv(orig, ou, hwnd, msg, wp, lp, true);
    if (msg == WM_KEYDOWN && (wp == RT_VK_RETURN || wp == RT_VK_ESCAPE)) { rt_tv_end_edit(t, wp == RT_VK_ESCAPE); return 0; }
    if (msg == WM_CHAR && (wp == '\r' || wp == 27)) return 0;
    if (msg == WM_KILLFOCUS) {
        uint64_t r = rt_call_proc_conv(orig, ou, hwnd, msg, wp, lp, true);
        if (rt_tv_get(tree) == t && t->edit == hwnd) rt_tv_end_edit(t, false);
        return r;
    }
    return rt_call_proc_conv(orig, ou, hwnd, msg, wp, lp, true);
}
/* NMTVDISPINFO for label editing: hdr, TVITEM at 24 with the text. */
static uint64_t rt_tv_edit_label(RtTree *t, RtTvItem *it) {
    if (!it || it == &t->root) return 0;
    if (t->edit) rt_tv_end_edit(t, true);
    uint64_t h = it->handle;
    rt_tv_ensure_visible(t, it, NULL);
    if (rt_tv_item(t, h) != it) return 0;
    uint8_t nm[80];
    memset(nm, 0, sizeof(nm));
    void *txt = NULL;
    rt_tv_fill_item(t, nm + 24, it, RT_TVIF_HANDLE | RT_TVIF_PARAM | RT_TVIF_STATE | RT_TVIF_TEXT, &txt);
    uint64_t veto = rt_cc_notify(&t->b, RT_TVN_BEGINLABELEDIT(t->b.unicode), nm);
    free(txt);
    if (veto || rt_tv_item(t, h) != it) return 0;
    int row = rt_tv_row_of(t, it);
    if (row < 0) return 0;
    RtRect rr = rt_tv_row_rect(t, row);
    RtTvParts p = rt_tv_parts(t, it, 0);
    uint16_t *s = rt_tv_text(t, it);
    RtWnd *tw = rt_wnd(t->b.hwnd);
    RtRect c = rt_cc_client(t->b.hwnd);
    uint64_t e = rt_wnd_create(0, (const uint16_t *)u"EDIT", 0, s, WS_CHILD | WS_BORDER | 0x80u /* ES_AUTOHSCROLL */,
                               p.text_x, rr.t, RT_MAX(c.r - p.text_x, 40), t->item_h, t->b.hwnd, 1, tw ? tw->hinst : 0, 0, true,
                               (uint64_t)(uintptr_t)u"EDIT", (uint64_t)(uintptr_t)s);
    free(s);
    if (!e) return 0; /* no EDIT class: the label stays as it is */
    RtWnd *ew = rt_wnd(e);
    t->edit = e;
    t->edit_item = it;
    t->edit_proc = ew->proc;
    t->edit_unicode = ew->unicode;
    rt_wnd_set_long(e, GWL_WNDPROC, rt_builtin_proc_addr(rt_tv_edit_proc, rt_tv_edit_proc_entry), 8, true);
    rt_msg_send(e, WM_SETFONT, rt_cc_font(t->b.hwnd), 0, true);
    rt_msg_send(e, 0x00B1u /* EM_SETSEL */, 0, (uint64_t)-1, true);
    rt_wnd_show(rt_wnd(e), 5);
    rt_wnd_set_focus(e);
    return e;
}
static bool rt_tv_end_edit(RtTree *t, bool cancel) {
    uint64_t e = t->edit;
    if (!e) return false;
    RtTvItem *it = t->edit_item;
    t->edit = 0;
    t->edit_item = NULL;
    uint16_t *s = NULL;
    RtWnd *ew = rt_wnd(e);
    if (ew && !cancel) {
        int n = (int)rt_msg_send(e, WM_GETTEXTLENGTH, 0, 0, true);
        s = (uint16_t *)rt_gui_xalloc((size_t)(n + 2) * 2);
        rt_msg_send(e, WM_GETTEXT, (uint64_t)(n + 1), (uint64_t)(uintptr_t)s, true);
    }
    bool ok = false;
    if (it) {
        uint64_t h = it->handle;
        uint8_t nm[80];
        memset(nm, 0, sizeof(nm));
        rt_tv_fill_item(t, nm + 24, it, RT_TVIF_HANDLE | RT_TVIF_PARAM | RT_TVIF_STATE, NULL);
        void *txt = NULL;
        if (s) {
            rt_cc_set32(nm + 24, 0, RT_TVIF_HANDLE | RT_TVIF_PARAM | RT_TVIF_STATE | RT_TVIF_TEXT);
            txt = t->b.unicode ? (void *)rt_gui_wdup(s, -1) : (void *)rt_gui_w2a(s, -1);
            rt_cc_set64(nm + 24, 24, (uint64_t)(uintptr_t)txt);
            rt_cc_set32(nm + 24, 32, (uint32_t)rt_wcslen16(s) + 1);
        }
        uint64_t r = rt_cc_notify(&t->b, RT_TVN_ENDLABELEDIT(t->b.unicode), nm);
        it = rt_tv_item(t, h);
        if (r && s && it && it->text) { free(it->text); it->text = rt_gui_wdup(s, -1); ok = true; rt_tv_invalidate_item(t, it); }
        free(txt);
    }
    free(s);
    if (rt_wnd(e)) rt_wnd_destroy(e);
    rt_cc_invalidate(t->b.hwnd);
    return ok;
}

/* ---- input ---- */
static void rt_tv_key(RtTree *t, uint32_t vk) {
    rt_tv_rows(t);
    /* TVN_KEYDOWN: NMTVKEYDOWN { hdr, wVKey 24, flags 28 } */
    uint8_t nm[32];
    memset(nm, 0, sizeof(nm));
    rt_cc_set16(nm, 24, (uint16_t)vk);
    rt_cc_notify(&t->b, RT_TVN_KEYDOWN, nm);
    if (!rt_tv_get(t->b.hwnd)) return;
    RtTvItem *s = t->sel;
    int row = s ? rt_tv_row_of(t, s) : -1;
    RtTvItem *target = NULL;
    int page = rt_tv_page(t);
    switch (vk) {
    case RT_VK_UP: target = row > 0 ? t->rows[row - 1] : (row < 0 && t->nrows ? t->rows[0] : NULL); break;
    case RT_VK_DOWN: target = (row + 1 < t->nrows) ? t->rows[row + 1] : NULL; break;
    case RT_VK_HOME: target = t->nrows ? t->rows[0] : NULL; break;
    case RT_VK_END: target = t->nrows ? t->rows[t->nrows - 1] : NULL; break;
    case RT_VK_PRIOR: if (t->nrows) target = t->rows[RT_MAX(0, row - (page - 1))]; break;
    case RT_VK_NEXT: if (t->nrows) target = t->rows[RT_MIN(t->nrows - 1, RT_MAX(row, 0) + (page - 1))]; break;
    case RT_VK_LEFT:
        if (!s) break;
        if (s->state & RT_TVIS_EXPANDED) rt_tv_expand(t, s, RT_TVE_COLLAPSE, true);
        else if (s->parent != &t->root) target = s->parent;
        break;
    case RT_VK_RIGHT:
        if (!s) break;
        if (!(s->state & RT_TVIS_EXPANDED)) { if (rt_tv_has_children(t, s)) rt_tv_expand(t, s, RT_TVE_EXPAND, true); }
        else target = s->first;
        break;
    case RT_VK_ADD: if (s && !(s->state & RT_TVIS_EXPANDED)) rt_tv_expand(t, s, RT_TVE_EXPAND, true); break;
    case RT_VK_SUBTRACT: if (s && (s->state & RT_TVIS_EXPANDED)) rt_tv_expand(t, s, RT_TVE_COLLAPSE, true); break;
    case RT_VK_MULTIPLY:
        if (s) {
            /* expand the whole subtree */
            uint64_t stack[512]; int n = 0;
            stack[n++] = s->handle;
            while (n) {
                RtTvItem *x = rt_tv_item(t, stack[--n]);
                if (!x) continue;
                rt_tv_expand(t, x, RT_TVE_EXPAND, true);
                x = rt_tv_item(t, x->handle);
                if (!x) continue;
                for (RtTvItem *ch = x->first; ch && n < 512; ch = ch->next) stack[n++] = ch->handle;
            }
        }
        break;
    case RT_VK_RETURN: rt_cc_notify_simple(&t->b, RT_NM_RETURN); break;
    case RT_VK_F2: if (s && (rt_tv_style(t) & RT_TVS_EDITLABELS)) rt_tv_edit_label(t, s); break;
    case RT_VK_SPACE:
        if (s && (rt_tv_style(t) & RT_TVS_CHECKBOXES)) {
            uint32_t si = (s->state & RT_TVIS_STATEIMAGEMASK) >> 12;
            s->state = (s->state & ~RT_TVIS_STATEIMAGEMASK) | ((si == 2 ? 1u : 2u) << 12);
            rt_tv_invalidate_item(t, s);
        }
        break;
    default: break;
    }
    if (target && rt_tv_get(t->b.hwnd) == t) rt_tv_select(t, target, RT_TVC_BYKEYBOARD);
}

static void rt_tv_char(RtTree *t, uint16_t ch) {
    if (ch < 32) return;
    uint32_t now = rt_msg_now();
    if (now - t->search_time > 1000) t->nsearch = 0;
    t->search_time = now;
    if (t->nsearch < 63) t->search[t->nsearch++] = ch;
    t->search[t->nsearch] = 0;
    rt_tv_rows(t);
    if (!t->nrows) return;
    int start = t->sel ? rt_tv_row_of(t, t->sel) : 0;
    if (start < 0) start = 0;
    /* a single new letter moves on from the selection; a longer prefix may stay on it */
    int first = t->nsearch == 1 ? start + 1 : start;
    for (int k = 0; k < t->nrows; k++) {
        RtTvItem *it = t->rows[(first + k) % t->nrows];
        uint16_t *s = rt_tv_text(t, it);
        bool match = true;
        for (int i = 0; i < t->nsearch && match; i++) {
            uint16_t a = s[i], b = t->search[i];
            if (a >= 'a' && a <= 'z') a -= 32;
            if (b >= 'a' && b <= 'z') b -= 32;
            match = a && a == b;
        }
        free(s);
        if (match) { rt_tv_select(t, it, RT_TVC_BYKEYBOARD); return; }
    }
}

/* ---- the window procedure ---- */
static void rt_tv_free(void *p) {
    RtTree *t = (RtTree *)p;
    /* items left after WM_DESTROY (none normally) */
    for (int i = 0; i < t->ntab; i++) if (t->tab[i]) { free(t->tab[i]->text); free(t->tab[i]); }
    free(t->tab);
    free(t->rows);
    if (t->bold_font) rt_gdi_delete(t->bold_font);
    free(t);
}

RT_BUILTIN_WNDPROC(rt_tv_proc)
static uint64_t rt_tv_proc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) return 0;
    RtTree *t = (RtTree *)w->ctl;
    if (msg == WM_NCCREATE) {
        t = (RtTree *)rt_gui_xalloc(sizeof(RtTree));
        t->b.hwnd = hwnd;
        t->root.handle = RT_TVI_ROOT;
        t->root.state = RT_TVIS_EXPANDED;
        t->root.depth = -1;
        t->indent = 19;
        t->bk = RT_CLR_NONE; t->text_color = RT_CLR_NONE; t->line_color = RT_CLR_DEFAULT; t->insert_color = 0;
        t->rows_dirty = true;
        w->ctl = t;
        w->ctl_free = rt_tv_free;
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    }
    if (!t) return rt_def_window_proc(hwnd, msg, wp, lp, true);
    uint64_t res = 0;
    if (rt_cc_base_msg(&t->b, msg, wp, lp, &res)) {
        if (msg == WM_SETFONT) { if (!t->item_h_set) rt_tv_measure(t); rt_tv_update_scroll(t); }
        return res;
    }
    bool wide = true;
    switch (msg) {
    case WM_CREATE:
        rt_cc_base_init(&t->b, hwnd, lp);
        rt_tv_measure(t);
        rt_tv_update_scroll(t);
        return 0;
    case WM_DESTROY:
        if (t->edit) rt_tv_end_edit(t, true);
        t = rt_tv_get(hwnd);
        if (t) rt_tv_delete_children(t, &t->root, true);
        return 0;
    case WM_SIZE:
        rt_tv_update_scroll(t);
        rt_cc_invalidate(hwnd);
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: case WM_PRINTCLIENT: {
        RtCcPaint p;
        if (rt_cc_paint_begin(hwnd, msg, wp, &p)) {
            rt_tv_paint(t, p.hdc, p.paint);
            rt_cc_paint_end(hwnd, &p);
        }
        return 0;
    }
    case WM_GETDLGCODE: return RT_DLGC_WANTARROWS | RT_DLGC_WANTCHARS;
    case WM_SETFOCUS:
        t->focused = true;
        if (!t->sel) {
            rt_tv_rows(t);
            if (t->top < t->nrows) rt_tv_select(t, t->rows[t->top], RT_TVC_UNKNOWN);
            t = rt_tv_get(hwnd);
            if (!t) return 0;
        }
        rt_tv_invalidate_item(t, t->sel);
        rt_cc_notify_simple(&t->b, RT_NM_SETFOCUS);
        return 0;
    case WM_KILLFOCUS:
        t->focused = false;
        rt_tv_invalidate_item(t, t->sel);
        rt_cc_notify_simple(&t->b, RT_NM_KILLFOCUS);
        return 0;
    case WM_ENABLE: rt_cc_invalidate(hwnd); return 0;
    case WM_KEYDOWN: rt_tv_key(t, (uint32_t)wp); return 0;
    case WM_CHAR: rt_tv_char(t, (uint16_t)wp); return 0;
    case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: {
        int x = RT_GET_X_LPARAM(lp), y = RT_GET_Y_LPARAM(lp);
        uint32_t hit;
        RtTvItem *it = rt_tv_hit(t, x, y, &hit);
        if (t->edit) rt_tv_end_edit(t, false);
        if (msg == WM_LBUTTONDOWN && it && hit == RT_TVHT_ONITEMBUTTON) {
            rt_tv_expand(t, it, RT_TVE_TOGGLE, true);
            if (rt_wnd(hwnd)) rt_wnd_set_focus(hwnd);
            return 0;
        }
        if (msg == WM_LBUTTONDOWN && it && hit == RT_TVHT_ONITEMSTATEICON && (rt_tv_style(t) & RT_TVS_CHECKBOXES)) {
            uint32_t si = (it->state & RT_TVIS_STATEIMAGEMASK) >> 12;
            it->state = (it->state & ~RT_TVIS_STATEIMAGEMASK) | ((si == 2 ? 1u : 2u) << 12);
            rt_tv_invalidate_item(t, it);
        }
        /* The click is decided when the button comes up (or a drag starts), as the tree's
           mouse tracking does on Windows. */
        t->ldown = msg == WM_LBUTTONDOWN;
        t->rdown = msg == WM_RBUTTONDOWN;
        t->dragging = false;
        t->down_x = x; t->down_y = y;
        t->down_item = it;
        t->down_hit = hit;
        rt_wnd_set_capture(hwnd);
        if (msg == WM_LBUTTONDOWN) rt_wnd_set_focus(hwnd);
        return 0;
    }
    case WM_MOUSEMOVE: {
        if ((t->ldown || t->rdown) && !t->dragging && t->down_item && (t->down_hit & RT_TVHT_ONITEM) && !(rt_tv_style(t) & RT_TVS_DISABLEDRAGDROP)) {
            int x = RT_GET_X_LPARAM(lp), y = RT_GET_Y_LPARAM(lp);
            if (abs(x - t->down_x) > 4 || abs(y - t->down_y) > 4) {
                t->dragging = true;
                bool right = t->rdown;
                t->ldown = t->rdown = false;
                if (g_capture == hwnd) rt_wnd_set_capture(0);
                rt_tv_notify_tv(t, right ? RT_TVN_BEGINRDRAG(t->b.unicode) : RT_TVN_BEGINDRAG(t->b.unicode), RT_TVC_BYMOUSE,
                                RT_TVIF_HANDLE | RT_TVIF_PARAM | RT_TVIF_STATE, NULL, t->down_item, t->down_x, t->down_y);
            }
        }
        return 0;
    }
    case WM_LBUTTONUP: case WM_RBUTTONUP: {
        bool was = msg == WM_LBUTTONUP ? t->ldown : t->rdown;
        if (msg == WM_LBUTTONUP) t->ldown = false; else t->rdown = false;
        if (g_capture == hwnd) rt_wnd_set_capture(0);
        if (!was || t->dragging) return 0;
        uint64_t h = t->down_item ? t->down_item->handle : 0;
        uint32_t hit = t->down_hit;
        bool was_sel = t->down_item && t->down_item == t->sel;
        if (rt_cc_notify_simple(&t->b, msg == WM_LBUTTONUP ? RT_NM_CLICK : RT_NM_RCLICK)) return 0;
        t = rt_tv_get(hwnd);
        if (!t || !h) return 0;
        RtTvItem *it = rt_tv_item(t, h);
        if (!it) return 0;
        if (msg == WM_RBUTTONUP) {
            /* a right click shows the item as the drop target while the parent handles it */
            if (rt_wnd(hwnd)) {
                int sx = t->down_x, sy = t->down_y;
                rt_wnd_client_to_screen(rt_wnd(hwnd), &sx, &sy);
                rt_msg_send(hwnd, WM_CONTEXTMENU, hwnd, RT_MAKELONG(sx, sy), true);
            }
            return 0;
        }
        if (hit & (RT_TVHT_ONITEMICON | RT_TVHT_ONITEMLABEL | RT_TVHT_ONITEMRIGHT | RT_TVHT_ONITEMINDENT | RT_TVHT_ONITEMSTATEICON)) {
            if (was_sel && (hit & RT_TVHT_ONITEMLABEL) && (rt_tv_style(t) & RT_TVS_EDITLABELS)) rt_tv_edit_label(t, it);
            else rt_tv_select(t, it, RT_TVC_BYMOUSE);
        }
        return 0;
    }
    case WM_LBUTTONDBLCLK: case WM_RBUTTONDBLCLK: {
        int x = RT_GET_X_LPARAM(lp), y = RT_GET_Y_LPARAM(lp);
        uint32_t hit;
        RtTvItem *it = rt_tv_hit(t, x, y, &hit);
        uint64_t h = it ? it->handle : 0;
        if (rt_cc_notify_simple(&t->b, msg == WM_LBUTTONDBLCLK ? RT_NM_DBLCLK : RT_NM_RDBLCLK)) return 0;
        t = rt_tv_get(hwnd);
        if (!t || msg != WM_LBUTTONDBLCLK || !h || !(it = rt_tv_item(t, h))) return 0;
        if (hit & (RT_TVHT_ONITEM | RT_TVHT_ONITEMBUTTON)) rt_tv_expand(t, it, RT_TVE_TOGGLE, true);
        return 0;
    }
    case WM_CAPTURECHANGED:
        if (lp != hwnd) t->ldown = t->rdown = false;
        return 0;
    case WM_VSCROLL: {
        int page = rt_tv_page(t), top = t->top;
        switch (RT_LOWORD(wp)) {
        case 0: top--; break;                 /* SB_LINEUP */
        case 1: top++; break;                 /* SB_LINEDOWN */
        case 2: top -= page; break;           /* SB_PAGEUP */
        case 3: top += page; break;           /* SB_PAGEDOWN */
        case 4: case 5: top = RT_HIWORD(wp); break; /* SB_THUMBPOSITION, SB_THUMBTRACK */
        case 6: top = 0; break;               /* SB_TOP */
        case 7: top = t->nrows; break;        /* SB_BOTTOM */
        default: return 0;
        }
        rt_tv_scroll_to(t, top);
        return 0;
    }
    case WM_MOUSEWHEEL: {
        int delta = (int16_t)RT_HIWORD(wp);
        rt_tv_scroll_to(t, t->top - delta / 120 * 3);
        return 0;
    }
    case WM_STYLECHANGED:
        rt_tv_measure(t);
        rt_tv_update_scroll(t);
        rt_cc_invalidate(hwnd);
        return 0;
    case WM_SYSCOLORCHANGE: rt_cc_invalidate(hwnd); return 0;

    /* ---- TVM_* ---- */
    case 0x1100u: wide = false; /* fall through: TVM_INSERTITEMA */
    case 0x1132u: return rt_tv_insert(t, (const uint8_t *)(uintptr_t)lp, wide); /* TVM_INSERTITEMW */
    case 0x1101u: { /* TVM_DELETEITEM */
        RtTvItem *it = (!lp || lp == RT_TVI_ROOT) ? &t->root : rt_tv_item(t, lp);
        if (!it) return 0;
        RtTvItem *ns = NULL;
        if (t->sel && (it == t->sel || rt_tv_is_ancestor(it, t->sel)) && it != &t->root) {
            ns = it->next ? it->next : (it->parent != &t->root ? it->parent : it->prev);
        }
        uint64_t hns = ns ? ns->handle : 0;
        if (t->edit && t->edit_item && rt_tv_is_ancestor(it, t->edit_item)) rt_tv_end_edit(t, true);
        if (it == &t->root) rt_tv_delete_children(t, it, true);
        else rt_tv_delete_one(t, it, true);
        t = rt_tv_get(hwnd);
        if (!t) return 1;
        t->rows_dirty = true;
        if (!t->sel && hns && rt_tv_item(t, hns)) rt_tv_select(t, rt_tv_item(t, hns), RT_TVC_UNKNOWN);
        t = rt_tv_get(hwnd);
        if (!t) return 1;
        rt_tv_update_scroll(t);
        rt_cc_invalidate(hwnd);
        return 1;
    }
    case 0x1102u: return rt_tv_expand(t, rt_tv_item(t, lp), (uint32_t)wp, false); /* TVM_EXPAND */
    case 0x1104u: { /* TVM_GETITEMRECT: *(HTREEITEM *)lp in, RECT out */
        if (!lp) return 0;
        RtTvItem *it = rt_tv_item(t, rt_cc_u64((const void *)(uintptr_t)lp, 0));
        if (!it || it == &t->root) return 0;
        int row = rt_tv_row_of(t, it);
        if (row < 0) return 0;
        RtRect r = rt_tv_row_rect(t, row);
        if (wp) { RtTvParts p = rt_tv_parts(t, it, 0); r.l = p.text_x; r.r = p.text_r; }
        rt_rect_write((void *)(uintptr_t)lp, r);
        return 1;
    }
    case 0x1105u: return (uint64_t)t->count; /* TVM_GETCOUNT */
    case 0x1106u: return (uint64_t)t->indent; /* TVM_GETINDENT */
    case 0x1107u: /* TVM_SETINDENT */
        t->indent = RT_MAX((int)wp, 5);
        rt_cc_invalidate(hwnd);
        return 0;
    case 0x1108u: return wp == 2 ? t->himl_state : wp == 0 ? t->himl : 0; /* TVM_GETIMAGELIST */
    case 0x1109u: { /* TVM_SETIMAGELIST */
        uint64_t old;
        if (wp == 0) { old = t->himl; t->himl = lp; }
        else if (wp == 2) { old = t->himl_state; t->himl_state = lp; }
        else return 0;
        rt_tv_measure(t);
        rt_tv_update_scroll(t);
        rt_cc_invalidate(hwnd);
        return old;
    }
    case 0x110Au: { /* TVM_GETNEXTITEM */
        RtTvItem *it = lp ? rt_tv_item(t, lp) : NULL;
        if (lp && !it) return 0;
        return rt_tv_h(rt_tv_next(t, it, (uint32_t)wp));
    }
    case 0x110Bu: { /* TVM_SELECTITEM */
        RtTvItem *it = lp ? rt_tv_item(t, lp) : NULL;
        if (lp && (!it || it == &t->root)) return 0;
        switch (wp & 0xFFu) {
        case RT_TVGN_CARET: return rt_tv_select(t, it, RT_TVC_UNKNOWN);
        case RT_TVGN_DROPHILITE:
            if (t->drop) { t->drop->state &= ~RT_TVIS_DROPHILITED; rt_tv_invalidate_item(t, t->drop); }
            t->drop = it;
            if (it) { it->state |= RT_TVIS_DROPHILITED; rt_tv_invalidate_item(t, it); }
            return 1;
        case RT_TVGN_FIRSTVISIBLE: {
            if (!it) return 0;
            rt_tv_ensure_visible(t, it, NULL);
            int row = rt_tv_row_of(t, it);
            if (row < 0) return 0;
            rt_tv_scroll_to(t, row);
            return 1;
        }
        default: return 0;
        }
    }
    case 0x110Cu: wide = false; /* fall through: TVM_GETITEMA */
    case 0x113Eu: return rt_tv_get_item(t, (uint8_t *)(uintptr_t)lp, wide); /* TVM_GETITEMW */
    case 0x110Du: wide = false; /* fall through: TVM_SETITEMA */
    case 0x113Fu: return rt_tv_set_item(t, (const uint8_t *)(uintptr_t)lp, wide); /* TVM_SETITEMW */
    case 0x110Eu: case 0x1141u: return rt_tv_edit_label(t, rt_tv_item(t, lp)); /* TVM_EDITLABELA/W */
    case 0x110Fu: return t->edit; /* TVM_GETEDITCONTROL */
    case 0x1110u: { /* TVM_GETVISIBLECOUNT */
        RtRect c = rt_cc_client(hwnd);
        return (uint64_t)((c.b - c.t) / RT_MAX(t->item_h, 1));
    }
    case 0x1111u: { /* TVM_HITTEST: TVHITTESTINFO { pt 0, flags 8, hItem 16 } */
        uint8_t *ht = (uint8_t *)(uintptr_t)lp;
        if (!ht) return 0;
        uint32_t f;
        RtTvItem *it = rt_tv_hit(t, rt_cc_i32(ht, 0), rt_cc_i32(ht, 4), &f);
        rt_cc_set32(ht, 8, f);
        rt_cc_set64(ht, 16, rt_tv_h(it));
        return rt_tv_h(it);
    }
    case 0x1112u: /* TVM_CREATEDRAGIMAGE
        shortcut: no drag images (fails with ERROR_CALL_NOT_IMPLEMENTED), build one from the item's row when an app drags tree items */
        g_last_error = 120;
        return 0;
    case 0x1113u: case 0x1115u: { /* TVM_SORTCHILDREN, TVM_SORTCHILDRENCB */
        uint64_t hp = msg == 0x1113u ? lp : (lp ? rt_cc_u64((const void *)(uintptr_t)lp, 0) : 0);
        uint64_t cb = (msg == 0x1115u && lp) ? rt_cc_u64((const void *)(uintptr_t)lp, 8) : 0;
        uint64_t data = (msg == 0x1115u && lp) ? rt_cc_u64((const void *)(uintptr_t)lp, 16) : 0;
        if (msg == 0x1115u && !cb) return 0;
        RtTvItem *p = (!hp || hp == RT_TVI_ROOT) ? &t->root : rt_tv_item(t, hp);
        if (!p) return 0;
        /* insertion sort keeps equal items in order, as comctl32's sort does */
        RtTvItem *stack[256]; int n = 0;
        stack[n++] = p;
        while (n) {
            RtTvItem *q = stack[--n];
            RtTvItem *sorted = NULL, *c = q->first;
            q->first = q->last = NULL;
            while (c) {
                RtTvItem *nx = c->next;
                RtTvItem *after = NULL;
                for (RtTvItem *s = sorted; s; s = s->next) {
                    int cmp;
                    if (cb) cmp = (int)(int32_t)rt_gui_call(cb, 3, (uint64_t[]){ s->lparam, c->lparam, data });
                    else { uint16_t *a = rt_tv_text(t, s), *bb = rt_tv_text(t, c); cmp = rt_wcsicmp16(a, bb); free(a); free(bb); }
                    if (cmp > 0) break;
                    after = s;
                }
                c->next = c->prev = NULL;
                q->first = sorted;
                rt_tv_link(q, c, after);
                sorted = q->first;
                c = nx;
            }
            if (wp) for (RtTvItem *x = q->first; x && n < 256; x = x->next) if (x->first) stack[n++] = x;
        }
        t->rows_dirty = true;
        rt_cc_invalidate(hwnd);
        return 1;
    }
    case 0x1114u: { /* TVM_ENSUREVISIBLE */
        RtTvItem *it = rt_tv_item(t, lp);
        if (!it || it == &t->root) return 0;
        bool expanded = false;
        bool scrolled = rt_tv_ensure_visible(t, it, &expanded);
        return scrolled && !expanded;
    }
    case 0x1116u: return rt_tv_end_edit(t, wp != 0); /* TVM_ENDEDITLABELNOW */
    case 0x1117u: case 0x1140u: { /* TVM_GETISEARCHSTRINGA/W */
        if (!t->nsearch || rt_msg_now() - t->search_time > 1000) return 0;
        if (lp) rt_cc_copy_out(lp, msg == 0x1140u ? t->nsearch + 1 : t->nsearch * 3 + 1, t->search, msg == 0x1140u);
        return (uint64_t)t->nsearch;
    }
    case 0x1118u: { uint64_t o = t->tooltips; t->tooltips = wp; return o; } /* TVM_SETTOOLTIPS */
    case 0x1119u: return t->tooltips; /* TVM_GETTOOLTIPS */
    case 0x111Au: { /* TVM_SETINSERTMARK(fAfter, hItem) */
        t->insert_mark = lp ? rt_tv_item(t, lp) : NULL;
        rt_cc_invalidate(hwnd);
        return 1;
    }
    case 0x111Bu: { /* TVM_SETITEMHEIGHT */
        int old = t->item_h;
        if ((int)wp == -1) { t->item_h_set = false; rt_tv_measure(t); }
        else {
            int h = RT_MAX((int)wp, 1);
            if (!(rt_tv_style(t) & RT_TVS_NONEVENHEIGHT)) h &= ~1;
            t->item_h = RT_MAX(h, 1);
            t->item_h_set = true;
        }
        rt_tv_update_scroll(t);
        rt_cc_invalidate(hwnd);
        return (uint64_t)old;
    }
    case 0x111Cu: return (uint64_t)t->item_h; /* TVM_GETITEMHEIGHT */
    case 0x111Du: case RT_CCM_SETBKCOLOR: { uint32_t o = t->bk; t->bk = (uint32_t)lp == RT_CLR_DEFAULT ? RT_CLR_NONE : (uint32_t)lp; rt_cc_invalidate(hwnd); return o == RT_CLR_NONE ? (uint64_t)-1 : o; }
    case 0x111Eu: { uint32_t o = t->text_color; t->text_color = (uint32_t)lp == RT_CLR_DEFAULT ? RT_CLR_NONE : (uint32_t)lp; rt_cc_invalidate(hwnd); return o == RT_CLR_NONE ? (uint64_t)-1 : o; }
    case 0x111Fu: return t->bk == RT_CLR_NONE ? (uint64_t)-1 : t->bk;          /* TVM_GETBKCOLOR */
    case 0x1120u: return t->text_color == RT_CLR_NONE ? (uint64_t)-1 : t->text_color; /* TVM_GETTEXTCOLOR */
    case 0x1121u: return 0; /* TVM_SETSCROLLTIME */
    case 0x1122u: return 0; /* TVM_GETSCROLLTIME */
    case 0x1125u: { uint32_t o = t->insert_color; t->insert_color = (uint32_t)lp; return o; } /* TVM_SETINSERTMARKCOLOR */
    case 0x1126u: return t->insert_color; /* TVM_GETINSERTMARKCOLOR */
    case 0x1127u: { RtTvItem *it = rt_tv_item(t, wp); return (it && it != &t->root) ? (it->state & (uint32_t)lp) : 0; } /* TVM_GETITEMSTATE */
    case 0x1128u: { uint32_t o = t->line_color; t->line_color = (uint32_t)lp; rt_cc_invalidate(hwnd); return o; } /* TVM_SETLINECOLOR */
    case 0x1129u: return t->line_color; /* TVM_GETLINECOLOR */
    case 0x112Cu: { uint32_t o = t->ex_style; t->ex_style = (t->ex_style & ~(uint32_t)wp) | ((uint32_t)lp & (uint32_t)wp); if (!wp) t->ex_style = (uint32_t)lp; return o; } /* TVM_SETEXTENDEDSTYLE */
    case 0x112Du: return t->ex_style; /* TVM_GETEXTENDEDSTYLE */
    case 0x1146u: return t->sel ? 1 : 0; /* TVM_GETSELECTEDCOUNT */
    default:
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    }
}

static void rt_cc_register_tree(void) {
    rt_cc_register((const uint16_t *)u"SysTreeView32", rt_tv_proc, rt_tv_proc_entry, CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW, 0);
}
