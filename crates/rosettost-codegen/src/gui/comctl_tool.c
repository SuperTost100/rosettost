/* ============================ comctl32: toolbar and rebar ============================
   ToolbarWindow32 keeps an array of buttons and lays them out in rows: separators are their
   iBitmap wide (8 by default), other buttons share one size (TB_SETBUTTONSIZE, grown to fit
   the image, the text and the padding) unless BTNS_AUTOSIZE or TBIF_SIZE gives them their
   own. Images come from image lists (TB_SETIMAGELIST, or the toolbar's own list that
   TB_ADDBITMAP fills), text from the string pool (TB_ADDSTRING) or the button. The mouse is
   handled without a modal loop: a button is pressed on WM_LBUTTONDOWN and fires WM_COMMAND
   on WM_LBUTTONUP inside it, as on Windows.

   ReBarWindow32 lays its bands out in rows, left to right: a new row starts at RBBS_BREAK
   or when a band's minimum width does not fit. A band is its header (gripper, image, text)
   and then its child window, which becomes the rebar's child. The last band of a row takes
   the space left over.

   Both controls size themselves to their parent's width (TB_AUTOSIZE and WM_SIZE for the
   toolbar, every layout for the rebar) unless CCS_NORESIZE, and draw a two-pixel divider in
   the non-client area above the client unless CCS_NODIVIDER, as comctl32 does. */

/* ---- toolbar constants ---- */
#define RT_TBSTYLE_TOOLTIPS 0x100u
#define RT_TBSTYLE_WRAPABLE 0x200u
#define RT_TBSTYLE_FLAT 0x800u
#define RT_TBSTYLE_LIST 0x1000u
#define RT_TBSTYLE_TRANSPARENT 0x8000u
#define RT_BTNS_SEP 0x1u
#define RT_BTNS_CHECK 0x2u
#define RT_BTNS_GROUP 0x4u
#define RT_BTNS_DROPDOWN 0x8u
#define RT_BTNS_AUTOSIZE 0x10u
#define RT_BTNS_NOPREFIX 0x20u
#define RT_BTNS_SHOWTEXT 0x40u
#define RT_BTNS_WHOLEDROPDOWN 0x80u
#define RT_TBSTATE_CHECKED 0x1u
#define RT_TBSTATE_PRESSED 0x2u
#define RT_TBSTATE_ENABLED 0x4u
#define RT_TBSTATE_HIDDEN 0x8u
#define RT_TBSTATE_INDETERMINATE 0x10u
#define RT_TBSTATE_WRAP 0x20u
#define RT_TBSTATE_MARKED 0x80u
#define RT_TBIF_IMAGE 0x1u
#define RT_TBIF_TEXT 0x2u
#define RT_TBIF_STATE 0x4u
#define RT_TBIF_STYLE 0x8u
#define RT_TBIF_LPARAM 0x10u
#define RT_TBIF_COMMAND 0x20u
#define RT_TBIF_SIZE 0x40u
#define RT_TBIF_BYINDEX 0x80000000u
#define RT_TBSTYLE_EX_DRAWDDARROWS 0x1u
#define RT_TBSTYLE_EX_MIXEDBUTTONS 0x8u
#define RT_TBDDRET_TREATPRESSED 2u
#define RT_HICF_OTHER 0x0u
#define RT_HICF_MOUSE 0x1u
#define RT_HICF_ENTERING 0x10u
#define RT_HICF_LEAVING 0x20u
#define RT_TBNF_IMAGE 0x1u
#define RT_TBNF_DI_SETITEM 0x10000000u
#define RT_I_IMAGENONE (-2)
#define RT_HINST_COMMCTRL ((uint64_t)-1)

/* notifications: one code, or A and W */
#define RT_TBN_BEGINDRAG ((uint32_t)-701)
#define RT_TBN_ENDDRAG ((uint32_t)-702)
#define RT_TBN_DROPDOWN ((uint32_t)-710)
#define RT_TBN_HOTITEMCHANGE ((uint32_t)-713)
#define RT_TBN_DELETINGBUTTON ((uint32_t)-715)
#define RT_TBN_GETDISPINFO(u) ((u) ? (uint32_t)-717 : (uint32_t)-716)
#define RT_TBN_GETINFOTIP(u) ((u) ? (uint32_t)-719 : (uint32_t)-718)
#define RT_TTN_GETDISPINFO(u) ((u) ? (uint32_t)-530 : (uint32_t)-520)

#define RT_TB_NIL 4           /* image lists of each kind, by TB_SETIMAGELIST's wParam */
#define RT_TB_SEP_W 8
#define RT_TB_DDARROW_W 11
#define RT_TB_LIST_GAP 4

/* Structures (Win64):
   TBBUTTON { iBitmap 0, idCommand 4, fsState 8, fsStyle 9, (6 bytes padding), dwData 16,
     iString 24 } 32 bytes.
   TBBUTTONINFO { cbSize 0, dwMask 4, idCommand 8, iImage 12, fsState 16, fsStyle 17, cx 18,
     lParam 24, pszText 32, cchText 40 } 48 bytes.
   TBADDBITMAP { hInst 0, nID 8 } 16 bytes.
   NMTOOLBAR { hdr, iItem 24, tbButton 32, cchText 64, pszText 72, rcButton 80 } 96 bytes.
   NMTBHOTITEM { hdr, idOld 24, idNew 28, dwFlags 32 } 40 bytes.
   NMTBGETINFOTIP { hdr, pszText 24, cchTextMax 32, iItem 36, lParam 40 } 48 bytes.
   NMTBDISPINFO { hdr, dwMask 24, idCommand 28, lParam 32, iImage 40, pszText 48,
     cchText 56 } 64 bytes.
   NMMOUSE { hdr, dwItemSpec 24, dwItemData 32, pt 40, dwHitInfo 48 } 56 bytes.
   NMTTDISPINFOA { hdr, lpszText 24, szText[80] 32, hinst 112, uFlags 120, lParam 128 } and
   NMTTDISPINFOW { hdr, lpszText 24, szText[80] 32, hinst 192, uFlags 200, lParam 208 }.
   TTTOOLINFOW { cbSize 0, uFlags 4, hwnd 8, uId 16, rect 24, hinst 40, lpszText 48,
     lParam 56, lpReserved 64 } 72 bytes. */

typedef struct {
    int image;            /* iBitmap: MAKELONG(index, list), I_IMAGECALLBACK, I_IMAGENONE; a separator's width */
    int id;
    uint8_t state, style;
    uint64_t data;
    uint64_t istr;        /* iString as given */
    uint16_t *text;       /* the button's own text, when iString was a string */
    int cx;               /* TBIF_SIZE, 0 for the computed width */
    int w;                /* width from the last layout */
    RtRect rc;
} RtTbBtn;

typedef struct {
    RtCcBase b;
    RtTbBtn *btn;
    int n, cap;
    uint16_t **str;       /* the string pool */
    int nstr, capstr;
    uint64_t himl[RT_TB_NIL], hot_il[RT_TB_NIL], dis_il[RT_TB_NIL];
    uint64_t own_il;      /* the list TB_ADDBITMAP created */
    struct RtTbBmp { uint64_t hinst, id; int index; } *bmps; /* TB_ADDBITMAP sources, so one is added once */
    int nbmps;
    int bmp_cx, bmp_cy, set_cx, set_cy, pad_cx, pad_cy;
    int btn_w, btn_h;     /* the shared button size */
    int indent, rows, max_text_rows;
    int cont_w, height;   /* right edge of the buttons, client height they need */
    uint32_t ex_style;
    int struct_size;
    int hot, down, drop;  /* hot, pressed and dropped-down button indexes, or -1 */
    bool down_inside;
    bool in_size;
    uint64_t tooltips;
    bool own_tips;
    uint8_t tip[1024];    /* tooltip text handed out through NMTTDISPINFO */
} RtToolbar;

static RtToolbar *rt_tb_get(uint64_t hwnd) {
    RtWnd *w = rt_wnd(hwnd);
    return w ? (RtToolbar *)w->ctl : NULL;
}
static uint32_t rt_tb_style(RtToolbar *t) { RtWnd *w = rt_wnd(t->b.hwnd); return w ? w->style : 0; }
static int rt_tb_index(RtToolbar *t, int id) {
    for (int i = 0; i < t->n; i++) if (t->btn[i].id == id) return i;
    return -1;
}
static bool rt_tb_enabled(RtToolbar *t, const RtTbBtn *b) {
    RtWnd *w = rt_wnd(t->b.hwnd);
    return (b->state & RT_TBSTATE_ENABLED) && w && !(w->style & WS_DISABLED);
}
static const uint16_t *rt_tb_text(RtToolbar *t, const RtTbBtn *b) {
    if (b->text) return b->text;
    if (RT_IS_INTRES(b->istr) && (int)b->istr < t->nstr) return t->str[b->istr];
    return NULL;
}
static bool rt_tb_shows_text(RtToolbar *t, const RtTbBtn *b, uint32_t st) {
    const uint16_t *s = rt_tb_text(t, b);
    if (!s || !s[0] || t->max_text_rows <= 0 || (b->style & RT_BTNS_SEP)) return false;
    if ((st & RT_TBSTYLE_LIST) && (t->ex_style & RT_TBSTYLE_EX_MIXEDBUTTONS)) return (b->style & RT_BTNS_SHOWTEXT) != 0;
    return true;
}
static bool rt_tb_split(RtToolbar *t, const RtTbBtn *b) {
    return (b->style & RT_BTNS_DROPDOWN) && (t->ex_style & RT_TBSTYLE_EX_DRAWDDARROWS);
}
static bool rt_tb_has_arrow(RtToolbar *t, const RtTbBtn *b) { return rt_tb_split(t, b) || (b->style & RT_BTNS_WHOLEDROPDOWN); }

/* ---- layout ---- */
static void rt_tb_update_tips(RtToolbar *t);

/* The width a button needs for its image and text. */
static int rt_tb_need_w(RtToolbar *t, const RtTbBtn *b, uint32_t st, int tw) {
    int iw = rt_il(t->himl[0]) ? t->bmp_cx : 0;
    if (st & RT_TBSTYLE_LIST) {
        if (b->image == RT_I_IMAGENONE) iw = 0;
        return iw + (tw ? (iw ? RT_TB_LIST_GAP : 0) + tw : 0) + t->pad_cx;
    }
    return RT_MAX(iw, tw) + t->pad_cx;
}

/* Lay the buttons out for a client `width` (-1: the current one). */
static void rt_tb_layout(RtToolbar *t, int width) {
    uint32_t st = rt_tb_style(t);
    bool list = (st & RT_TBSTYLE_LIST) != 0, vert = (st & RT_CCS_VERT) != 0;
    if (width < 0) width = rt_cc_client(t->b.hwnd).r;
    /* text widths, and the shared size */
    uint64_t hdc = rt_gdi_create_compatible_dc(0);
    int th = 0;
    if (hdc) {
        rt_gdi_select(hdc, rt_cc_font(t->b.hwnd));
        rt_cc_text_size(hdc, (const uint16_t *)u"Xy", 2, NULL, &th);
    }
    bool images = rt_il(t->himl[0]) != NULL, any_text = false;
    int uw = 0;
    for (int i = 0; i < t->n; i++) {
        RtTbBtn *b = &t->btn[i];
        int tw = 0;
        if (rt_tb_shows_text(t, b, st)) {
            any_text = true;
            if (hdc) rt_cc_text_size(hdc, rt_tb_text(t, b), -1, &tw, NULL);
        }
        b->w = rt_tb_need_w(t, b, st, tw);
        if (!(b->style & (RT_BTNS_SEP | RT_BTNS_AUTOSIZE)) && !b->cx) uw = RT_MAX(uw, b->w);
    }
    if (hdc) { rt_gdi_lock(); rt_dc_free(hdc); rt_gdi_unlock(); }
    int ih = images ? t->bmp_cy : 0;
    int need_h = list ? RT_MAX(ih, any_text ? th : 0) + t->pad_cy : ih + (any_text ? th + 1 : 0) + t->pad_cy;
    t->btn_w = RT_MAX(t->set_cx, uw);
    t->btn_h = RT_MAX(t->set_cy, need_h);
    for (int i = 0; i < t->n; i++) {
        RtTbBtn *b = &t->btn[i];
        if (b->style & RT_BTNS_SEP) b->w = b->image > 0 ? b->image : RT_TB_SEP_W;
        else if (b->cx) b->w = b->cx;
        else b->w = ((b->style & RT_BTNS_AUTOSIZE) ? b->w : t->btn_w) + (rt_tb_has_arrow(t, b) ? RT_TB_DDARROW_W : 0);
    }
    /* rows */
    /* shortcut: wrapping by width does not set TBSTATE_WRAP on the buttons, set it when an app reads the flag back */
    int top = (st & RT_TBSTYLE_FLAT) ? 0 : 2;
    int x = t->indent, y = top, rowh = 0, rows = 0, last = -1, maxr = 0, maxb = 0;
    for (int i = 0; i < t->n; i++) {
        RtTbBtn *b = &t->btn[i];
        if (b->state & RT_TBSTATE_HIDDEN) { b->rc = rt_rect(0, 0, 0, 0); continue; }
        int w = b->w, h = t->btn_h;
        if (vert && (b->style & RT_BTNS_SEP)) { h = w; w = t->btn_w; } /* a horizontal separator */
        if (last >= 0 && (vert || (t->btn[last].state & RT_TBSTATE_WRAP) || ((st & RT_TBSTYLE_WRAPABLE) && x + w > width && x > t->indent))) {
            x = t->indent; y += rowh; rowh = 0; rows++;
        }
        if (last < 0) rows = 1;
        b->rc = rt_rect(x, y, x + w, y + h);
        x += w;
        rowh = RT_MAX(rowh, h);
        maxr = RT_MAX(maxr, x); maxb = RT_MAX(maxb, y + h);
        last = i;
    }
    t->rows = RT_MAX(rows, 1);
    t->cont_w = maxr;
    t->height = (last >= 0 ? maxb : top + t->btn_h) + 2;
    rt_tb_update_tips(t);
}

/* TB_AUTOSIZE and WM_SIZE: the parent's width at its top (or bottom), the height the rows need. */
static void rt_tb_autosize(RtToolbar *t) {
    uint64_t hwnd = t->b.hwnd;
    RtWnd *w = rt_wnd(hwnd);
    if (!w) return;
    uint32_t st = w->style;
    RtWnd *pw = rt_wnd(rt_cc_parent(hwnd));
    if ((st & RT_CCS_NORESIZE) || !pw || !rt_wnd_is_child(w)) { rt_tb_layout(t, -1); return; }
    RtRect pc = rt_cc_client(pw->hwnd);
    int ncx = (w->wr.r - w->wr.l) - (w->cr.r - w->cr.l), ncy = (w->wr.b - w->wr.t) - (w->cr.b - w->cr.t);
    bool vert = (st & RT_CCS_VERT) != 0, noalign = (st & RT_CCS_NOPARENTALIGN) != 0;
    int x = 0, y = 0, cx, cy;
    uint32_t align = st & RT_CCS_BOTTOM;
    if (vert) {
        rt_tb_layout(t, -1);
        cx = t->cont_w + 2 + ncx; cy = noalign ? w->wr.b - w->wr.t : pc.b;
        if (align == RT_CCS_BOTTOM) x = pc.r - cx; /* CCS_RIGHT */
    } else {
        cx = noalign ? w->wr.r - w->wr.l : pc.r;
        rt_tb_layout(t, cx - ncx);
        cy = t->height + ncy;
        if (align == RT_CCS_BOTTOM) y = pc.b - cy;
        else if (align == RT_CCS_NOMOVEY) y = w->wr.t;
    }
    uint32_t fl = SWP_NOZORDER | SWP_NOACTIVATE | (noalign ? SWP_NOMOVE : 0);
    t->in_size = true;
    rt_wnd_set_pos(w, 0, x, y, cx, cy, fl);
    t = rt_tb_get(hwnd);
    if (!t) return;
    t->in_size = false;
    rt_tb_layout(t, -1);
}

static void rt_tb_changed(RtToolbar *t) { rt_tb_layout(t, -1); rt_cc_invalidate(t->b.hwnd); }

/* The visible button at (x, y), separators included, or -1. */
static int rt_tb_hit(RtToolbar *t, int x, int y) {
    for (int i = 0; i < t->n; i++) if (!(t->btn[i].state & RT_TBSTATE_HIDDEN) && rt_rect_has(t->btn[i].rc, x, y)) return i;
    return -1;
}
static int rt_tb_hit_button(RtToolbar *t, int x, int y) {
    int i = rt_tb_hit(t, x, y);
    return (i >= 0 && !(t->btn[i].style & RT_BTNS_SEP)) ? i : -1;
}

/* ---- tooltips ----
   With TBSTYLE_TOOLTIPS the toolbar creates a tooltip control, when the class exists, with
   one callback tool per button (uId is the command id). The tooltip's TTN_GETDISPINFO is
   answered with the parent's TBN_GETINFOTIP, else the parent's own TTN_GETDISPINFO, else the
   button's text when the button does not show it. */
static void rt_tb_tool(RtToolbar *t, uint32_t msg, const RtTbBtn *b) {
    if (!t->tooltips || !rt_wnd(t->tooltips) || (b->style & RT_BTNS_SEP)) return;
    uint8_t ti[72];
    memset(ti, 0, sizeof(ti));
    rt_cc_set32(ti, 0, 72);
    rt_cc_set32(ti, 4, 0x10u); /* TTF_SUBCLASS: the tooltip sees the toolbar's mouse messages */
    rt_cc_set64(ti, 8, t->b.hwnd);
    rt_cc_set64(ti, 16, (uint64_t)(int64_t)b->id);
    rt_rect_write(ti + 24, b->rc);
    rt_cc_set64(ti, 48, RT_TEXTCALLBACK);
    rt_msg_send(t->tooltips, msg, 0, (uint64_t)(uintptr_t)ti, true);
}
/* Move button `i`'s tool from command id `old_id` to its current id. */
static void rt_tb_retool(RtToolbar *t, int i, int old_id) {
    if (t->btn[i].id == old_id) return;
    RtTbBtn prev = t->btn[i];
    prev.id = old_id;
    rt_tb_tool(t, 0x433u /* TTM_DELTOOLW */, &prev);
    rt_tb_tool(t, 0x432u /* TTM_ADDTOOLW */, &t->btn[i]);
}
static void rt_tb_update_tips(RtToolbar *t) {
    if (!t->own_tips) return;
    for (int i = 0; i < t->n; i++) rt_tb_tool(t, 0x434u /* TTM_NEWTOOLRECTW */, &t->btn[i]);
}
static void rt_tb_make_tips(RtToolbar *t) {
    uint32_t saved = g_last_error;
    uint64_t hwnd = t->b.hwnd;
    RtWnd *w = rt_wnd(hwnd);
    uint64_t tt = rt_wnd_create(0, (const uint16_t *)u"tooltips_class32", 0, NULL, WS_POPUP | 0x1u /* TTS_ALWAYSTIP */,
                                0, 0, 0, 0, t->b.hwnd, 0, w ? w->hinst : 0, 0, true, (uint64_t)(uintptr_t)u"tooltips_class32", 0);
    g_last_error = saved; /* no tooltip class: the toolbar works without tips */
    if (!(t = rt_tb_get(hwnd)) || !tt) return;
    t->tooltips = tt;
    t->own_tips = true;
    uint8_t nm[32];
    memset(nm, 0, sizeof(nm));
    rt_cc_set64(nm, 24, tt);
    rt_cc_notify(&t->b, RT_NM_TOOLTIPSCREATED, nm);
}

/* The text a tooltip asks for, written to `nm` (its NMTTDISPINFO, `wide` or ANSI). */
static void rt_tb_tooltip_text(RtToolbar *t, uint8_t *nm, bool wide) {
    uint64_t hwnd = t->b.hwnd;
    int id = (int)rt_cc_u64(nm, 8);
    int i = rt_tb_index(t, id);
    uint64_t data = i >= 0 ? t->btn[i].data : 0;
    bool pw = t->b.unicode;
    uint16_t *tip = NULL;
    /* TBN_GETINFOTIP */
    uint8_t gi[48], buf[1024];
    memset(gi, 0, sizeof(gi));
    memset(buf, 0, sizeof(buf));
    rt_cc_set64(gi, 24, (uint64_t)(uintptr_t)buf);
    rt_cc_set32(gi, 32, pw ? 512 : 1024);
    rt_cc_set32(gi, 36, (uint32_t)id);
    rt_cc_set64(gi, 40, data);
    rt_cc_notify(&t->b, RT_TBN_GETINFOTIP(pw), gi);
    if (!(t = rt_tb_get(hwnd))) return;
    uint64_t p = rt_cc_u64(gi, 24);
    if (p) { tip = rt_cc_str(p, pw); if (!tip[0]) { free(tip); tip = NULL; } }
    /* the parent's TTN_GETDISPINFO, in its character set */
    if (!tip && t->b.notify && rt_wnd(t->b.notify)) {
        uint8_t di[216];
        memset(di, 0, sizeof(di));
        memcpy(di, nm, 24);
        rt_cc_set32(di, 16, RT_TTN_GETDISPINFO(pw));
        int hi = pw ? 192 : 112, src_hi = wide ? 192 : 112;
        rt_cc_set64(di, 24, (uint64_t)(uintptr_t)(di + 32));
        rt_cc_set32(di, hi + 8, rt_cc_u32(nm, src_hi + 8));
        rt_cc_set64(di, hi + 16, rt_cc_u64(nm, src_hi + 16));
        rt_msg_send(t->b.notify, WM_NOTIFY, (uint64_t)id, (uint64_t)(uintptr_t)di, true);
        if (!(t = rt_tb_get(hwnd))) return;
        uint64_t s = rt_cc_u64(di, 24), hinst = rt_cc_u64(di, hi);
        if (s && RT_IS_INTRES(s)) tip = hinst ? rt_cc_load_string(hinst, (uint32_t)s) : NULL;
        else if (s && s != RT_TEXTCALLBACK) tip = rt_cc_str(s, pw);
        if (tip && !tip[0]) { free(tip); tip = NULL; }
        i = rt_tb_index(t, id);
    }
    /* the button's text, when it does not show */
    if (!tip && i >= 0 && rt_tb_text(t, &t->btn[i]) && !rt_tb_shows_text(t, &t->btn[i], rt_tb_style(t)))
        tip = rt_gui_wdup(rt_tb_text(t, &t->btn[i]), -1);
    memset(t->tip, 0, sizeof(t->tip));
    if (tip) rt_cc_copy_out((uint64_t)(uintptr_t)t->tip, wide ? 512 : 1024, tip, wide);
    free(tip);
    rt_cc_set64(nm, 24, (uint64_t)(uintptr_t)t->tip);
    rt_cc_set64(nm, wide ? 192 : 112, 0);
}

/* ---- buttons ---- */
static void rt_tb_fill_tbbutton(const RtTbBtn *b, uint8_t *p) {
    memset(p, 0, 32);
    rt_cc_set32(p, 0, (uint32_t)b->image);
    rt_cc_set32(p, 4, (uint32_t)b->id);
    p[8] = b->state;
    p[9] = b->style;
    rt_cc_set64(p, 16, b->data);
    rt_cc_set64(p, 24, b->istr);
}
/* A notification with NMTOOLBAR about button `i` (-1: none). */
static uint64_t rt_tb_notify_tb(RtToolbar *t, uint32_t code, int i) {
    uint8_t nm[96];
    memset(nm, 0, sizeof(nm));
    if (i >= 0 && i < t->n) {
        rt_cc_set32(nm, 24, (uint32_t)t->btn[i].id);
        rt_tb_fill_tbbutton(&t->btn[i], nm + 32);
        rt_rect_write(nm + 80, t->btn[i].rc);
    } else rt_cc_set32(nm, 24, (uint32_t)-1);
    return rt_cc_notify(&t->b, code, nm);
}

/* TB_ADDBUTTONS and TB_INSERTBUTTON: `count` TBBUTTONs of TB_BUTTONSTRUCTSIZE bytes. */
static bool rt_tb_insert(RtToolbar *t, int at, int count, const uint8_t *src, bool wide) {
    if (!src || count < 0) return false;
    if (at < 0 || at > t->n) at = t->n;
    if (t->n + count > t->cap) {
        int cap = RT_MAX(t->n + count, t->cap * 2 + 8);
        RtTbBtn *nb = (RtTbBtn *)realloc(t->btn, sizeof(RtTbBtn) * (size_t)cap);
        if (!nb) { g_last_error = 8; return false; }
        t->btn = nb; t->cap = cap;
    }
    memmove(t->btn + at + count, t->btn + at, sizeof(RtTbBtn) * (size_t)(t->n - at));
    int stride = t->struct_size > 0 ? t->struct_size : 32;
    for (int k = 0; k < count; k++) {
        const uint8_t *p = src + (size_t)k * (size_t)stride;
        RtTbBtn *b = &t->btn[at + k];
        memset(b, 0, sizeof(*b));
        b->image = rt_cc_i32(p, 0);
        b->id = rt_cc_i32(p, 4);
        b->state = p[8];
        b->style = p[9];
        b->data = stride >= 24 ? rt_cc_u64(p, 16) : 0;
        b->istr = stride >= 32 ? rt_cc_u64(p, 24) : (uint64_t)-1;
        if (!RT_IS_INTRES(b->istr) && b->istr != (uint64_t)-1) b->text = rt_cc_str(b->istr, wide);
    }
    t->n += count;
    for (int k = 0; k < count; k++) rt_tb_tool(t, 0x432u /* TTM_ADDTOOLW */, &t->btn[at + k]);
    if (t->hot >= at) t->hot += count;
    if (t->down >= at) t->down += count;
    rt_tb_changed(t);
    return true;
}

static bool rt_tb_delete(RtToolbar *t, int i) {
    if (i < 0 || i >= t->n) return false;
    uint64_t hwnd = t->b.hwnd;
    rt_tb_notify_tb(t, RT_TBN_DELETINGBUTTON, i);
    if (!(t = rt_tb_get(hwnd)) || i >= t->n) return false;
    rt_tb_tool(t, 0x433u /* TTM_DELTOOLW */, &t->btn[i]);
    free(t->btn[i].text);
    memmove(t->btn + i, t->btn + i + 1, sizeof(RtTbBtn) * (size_t)(t->n - i - 1));
    t->n--;
    if (t->hot == i) t->hot = -1; else if (t->hot > i) t->hot--;
    if (t->down == i) t->down = -1; else if (t->down > i) t->down--;
    rt_tb_changed(t);
    return true;
}

/* The buttons of `i`'s group: the run of BTNS_GROUP buttons around it. */
static void rt_tb_group(RtToolbar *t, int i, int *first, int *last) {
    int a = i, z = i;
    while (a > 0 && (t->btn[a - 1].style & (RT_BTNS_GROUP | RT_BTNS_SEP)) == RT_BTNS_GROUP) a--;
    while (z + 1 < t->n && (t->btn[z + 1].style & (RT_BTNS_GROUP | RT_BTNS_SEP)) == RT_BTNS_GROUP) z++;
    *first = a; *last = z;
}
static void rt_tb_set_state(RtToolbar *t, int i, uint8_t st) {
    RtTbBtn *b = &t->btn[i];
    uint8_t old = b->state;
    b->state = st;
    if (!(st & RT_TBSTATE_ENABLED) && t->hot == i) t->hot = -1;
    if ((old ^ st) & (RT_TBSTATE_HIDDEN | RT_TBSTATE_WRAP)) rt_tb_changed(t);
    else if (old != st) rt_cc_invalidate_rect(t->b.hwnd, b->rc);
}
static void rt_tb_check(RtToolbar *t, int i, bool on) {
    uint8_t st = t->btn[i].state;
    if (on && (t->btn[i].style & RT_BTNS_GROUP)) {
        int a, z;
        rt_tb_group(t, i, &a, &z);
        for (int k = a; k <= z; k++) if (k != i && (t->btn[k].state & RT_TBSTATE_CHECKED)) rt_tb_set_state(t, k, t->btn[k].state & ~RT_TBSTATE_CHECKED);
    }
    rt_tb_set_state(t, i, on ? (st | RT_TBSTATE_CHECKED) : (st & ~RT_TBSTATE_CHECKED));
}

/* TB_SETSTATE-style messages on the button with command `id`. */
static uint64_t rt_tb_state_msg(RtToolbar *t, int id, uint8_t bit, bool on) {
    int i = rt_tb_index(t, id);
    if (i < 0) return 0;
    if (bit == RT_TBSTATE_CHECKED) { rt_tb_check(t, i, on); return 1; }
    rt_tb_set_state(t, i, on ? (t->btn[i].state | bit) : (t->btn[i].state & ~bit));
    return 1;
}

/* TB_GETBUTTONINFO and TB_SETBUTTONINFO. Returns the button's index or -1. */
static int rt_tb_button_info(RtToolbar *t, uint64_t wp, uint8_t *bi, bool wide, bool set) {
    if (!bi || rt_cc_u32(bi, 0) < 48) return -1;
    uint32_t m = rt_cc_u32(bi, 4);
    int i = (m & RT_TBIF_BYINDEX) ? (int)wp : rt_tb_index(t, (int)wp);
    if (i < 0 || i >= t->n) return -1;
    RtTbBtn *b = &t->btn[i];
    if (set) {
        if (m & RT_TBIF_COMMAND) { int old = b->id; b->id = rt_cc_i32(bi, 8); rt_tb_retool(t, i, old); }
        if (m & RT_TBIF_IMAGE) b->image = rt_cc_i32(bi, 12);
        if (m & RT_TBIF_STATE) b->state = bi[16];
        if (m & RT_TBIF_STYLE) b->style = bi[17];
        if (m & RT_TBIF_SIZE) b->cx = rt_cc_u16(bi, 18);
        if (m & RT_TBIF_LPARAM) b->data = rt_cc_u64(bi, 24);
        if (m & RT_TBIF_TEXT) {
            free(b->text);
            b->istr = rt_cc_u64(bi, 32);
            b->text = rt_cc_str(b->istr, wide);
        }
        if (!(b->state & RT_TBSTATE_ENABLED) && t->hot == i) t->hot = -1;
        rt_tb_changed(t);
    } else {
        if (m & RT_TBIF_COMMAND) rt_cc_set32(bi, 8, (uint32_t)b->id);
        if (m & RT_TBIF_IMAGE) rt_cc_set32(bi, 12, (uint32_t)b->image);
        if (m & RT_TBIF_STATE) bi[16] = b->state;
        if (m & RT_TBIF_STYLE) bi[17] = b->style;
        if (m & RT_TBIF_SIZE) rt_cc_set16(bi, 18, (uint16_t)(b->rc.r - b->rc.l));
        if (m & RT_TBIF_LPARAM) rt_cc_set64(bi, 24, b->data);
        if (m & RT_TBIF_TEXT) rt_cc_copy_out(rt_cc_u64(bi, 32), rt_cc_i32(bi, 40), rt_tb_text(t, b), wide);
    }
    return i;
}

/* TB_ADDSTRING: from a double-NUL-terminated list, or a string resource whose first
   character separates the items ("/New/Open//"). Returns the first new index or -1. */
static int rt_tb_add_one_string(RtToolbar *t, const uint16_t *s, int n) {
    if (t->nstr == t->capstr) {
        int cap = t->capstr ? t->capstr * 2 : 16;
        uint16_t **ns = (uint16_t **)realloc(t->str, sizeof(uint16_t *) * (size_t)cap);
        if (!ns) return -1;
        t->str = ns; t->capstr = cap;
    }
    t->str[t->nstr] = rt_gui_wdup(s, n);
    return t->nstr++;
}
static int rt_tb_add_strings(RtToolbar *t, uint64_t hinst, uint64_t lp, bool wide) {
    int first = t->nstr;
    if (hinst) {
        uint16_t *s = rt_cc_load_string(hinst, (uint32_t)RT_LOWORD(lp));
        if (!s) { g_last_error = 1814; return -1; } /* ERROR_RESOURCE_NAME_NOT_FOUND */
        uint16_t sep = s[0];
        const uint16_t *p = s + 1;
        while (*p) {
            const uint16_t *e = p;
            while (*e && *e != sep) e++;
            if (e == p) break; /* the closing pair of separators */
            rt_tb_add_one_string(t, p, (int)(e - p));
            p = *e ? e + 1 : e;
        }
        free(s);
    } else {
        if (!lp) return -1;
        for (uint64_t p = lp;;) {
            uint16_t *s = rt_cc_str(p, wide);
            size_t n = rt_wcslen16(s);
            size_t bytes = wide ? (n + 1) * 2 : strlen((const char *)(uintptr_t)p) + 1;
            if (!n) { free(s); break; }
            rt_tb_add_one_string(t, s, (int)n);
            free(s);
            p += bytes;
        }
    }
    rt_tb_changed(t);
    return t->nstr > first ? first : -1;
}

/* ---- bitmaps ---- */
/* CreateMappedBitmap's work: a bitmap resource as a DIB section, its color table mapped
   through `map` (COLORMAP pairs { from, to }), or the classic button colors when map is NULL. */
static uint64_t rt_cc_mapped_bitmap(uint64_t hinst, uint64_t id, const uint8_t *map, int nmap) {
    uint8_t *data;
    uint32_t size;
    if (!rt_gui_find_res(hinst, 2, NULL, id, &data, &size)) return 0; /* RT_BITMAP */
    RtDibInfo di;
    if (size < 12 || !rt_dib_parse(data, 0, &di)) { g_last_error = 1812; return 0; } /* ERROR_RESOURCE_DATA_NOT_FOUND */
    int esz = di.hdr == 12 ? 3 : 4;
    size_t pal = (size_t)di.hdr + (di.comp == 3 && di.hdr == 40 ? 12 : 0);
    size_t bits = pal + (size_t)di.npal * (size_t)esz;
    size_t nbits = (size_t)di.stride * (size_t)di.h;
    if (bits + nbits > size) { g_last_error = 1812; return 0; }
    uint32_t defmap[8] = { 0x000000, rt_sys_color(RT_COLOR_BTNTEXT), 0x808080, rt_sys_color(RT_COLOR_BTNSHADOW),
                           0xC0C0C0, rt_sys_color(RT_COLOR_BTNFACE), 0xFFFFFF, rt_sys_color(RT_COLOR_BTNHIGHLIGHT) };
    if (!map) { map = (const uint8_t *)defmap; nmap = 4; }
    uint8_t *bi = (uint8_t *)rt_gui_xalloc(bits);
    memcpy(bi, data, bits);
    for (int i = 0; i < di.npal; i++) {
        uint8_t *q = bi + pal + (size_t)i * (size_t)esz;
        uint32_t cr = (uint32_t)q[2] | ((uint32_t)q[1] << 8) | ((uint32_t)q[0] << 16);
        for (int k = 0; k < nmap; k++) {
            if ((rt_cc_u32(map, 8 * k) & 0xFFFFFFu) != cr) continue;
            uint32_t to = rt_cc_u32(map, 8 * k + 4);
            q[0] = (uint8_t)(to >> 16); q[1] = (uint8_t)(to >> 8); q[2] = (uint8_t)to;
            break;
        }
    }
    uint64_t pbits = 0;
    uint64_t hbm = rt_gdi_create_dib_section(0, bi, 0, &pbits, 0, 0);
    free(bi);
    if (!hbm) return 0;
    memcpy((void *)(uintptr_t)pbits, data + bits, nbits);
    rt_gdi_lock();
    RtBitmap *b = rt_bmp_get(hbm);
    if (b) rt_dib_section_pull(b);
    rt_gdi_unlock();
    return hbm;
}

/* TB_ADDBITMAP: `count` images from a bitmap handle or resource into image list 0 (the
   toolbar's own list when it has none). The button face color is transparent, as the
   classic button bitmaps CreateMappedBitmap maps expect. Returns the first index or -1. */
static int rt_tb_add_bitmap(RtToolbar *t, int count, const uint8_t *ab) {
    if (!ab) return -1;
    uint64_t hinst = rt_cc_u64(ab, 0), nid = rt_cc_u64(ab, 8);
    /* shortcut: comctl32's own button bitmaps (IDB_STD_*, IDB_VIEW_*, IDB_HIST_*) are not shipped and
       adding them fails as for a missing resource, draw stand-ins when apps rely on them */
    if (hinst == RT_HINST_COMMCTRL) { g_last_error = 1813; return -1; }
    for (int i = 0; i < t->nbmps; i++) if (t->bmps[i].hinst == hinst && t->bmps[i].id == nid) return t->bmps[i].index;
    uint64_t hbm = hinst ? rt_cc_mapped_bitmap(hinst, nid, NULL, 0) : nid;
    if (!hbm) return -1;
    if (!rt_il(t->himl[0])) {
        if (!rt_il(t->own_il)) t->own_il = rt_il_create(RT_MAX(t->bmp_cx, 1), RT_MAX(t->bmp_cy, 1), RT_ILC_COLOR32 | RT_ILC_MASK, 4, 4);
        t->himl[0] = t->own_il;
    }
    RtImageList *il = rt_il(t->himl[0]);
    int first = il ? il->n : -1;
    int got = il ? rt_il_add_bitmap(t->himl[0], hbm, 0, true, rt_sys_color(RT_COLOR_BTNFACE), -1) : -1;
    if (hinst) rt_gdi_delete(hbm);
    if (got < 0) return -1;
    /* the list grows by exactly `count`, so the next bitmap's images start where apps expect */
    pthread_mutex_lock(&g_il_mu);
    if (count > 0 && il->n > first + count) il->n = first + count;
    else if (count > 0 && il->n < first + count && rt_il_reserve(il, first + count)) {
        size_t cell = (size_t)il->cx * (size_t)il->cy;
        memset(il->px + cell * (size_t)il->n, 0, cell * (size_t)(first + count - il->n) * 4);
        memset(il->mask + cell * (size_t)il->n, 1, cell * (size_t)(first + count - il->n));
        il->n = first + count;
    }
    rt_il_drop_bitmaps(il);
    pthread_mutex_unlock(&g_il_mu);
    struct RtTbBmp *nb = (struct RtTbBmp *)realloc(t->bmps, sizeof(*nb) * (size_t)(t->nbmps + 1));
    if (nb) { t->bmps = nb; nb[t->nbmps].hinst = hinst; nb[t->nbmps].id = nid; nb[t->nbmps].index = first; t->nbmps++; }
    rt_tb_changed(t);
    return first;
}

/* ---- painting ---- */
/* The image to draw for button `i`, asking the parent for I_IMAGECALLBACK. */
static int rt_tb_image(RtToolbar *t, int i) {
    RtTbBtn *b = &t->btn[i];
    if (b->image != RT_I_IMAGECALLBACK) return b->image;
    uint8_t nm[64];
    memset(nm, 0, sizeof(nm));
    rt_cc_set32(nm, 24, RT_TBNF_IMAGE);
    rt_cc_set32(nm, 28, (uint32_t)b->id);
    rt_cc_set64(nm, 32, b->data);
    rt_cc_set32(nm, 40, (uint32_t)RT_I_IMAGECALLBACK);
    uint64_t hwnd = t->b.hwnd;
    rt_cc_notify(&t->b, RT_TBN_GETDISPINFO(t->b.unicode), nm);
    if (!(t = rt_tb_get(hwnd)) || i >= t->n) return RT_I_IMAGENONE;
    int img = rt_cc_i32(nm, 40);
    if (rt_cc_u32(nm, 24) & RT_TBNF_DI_SETITEM) t->btn[i].image = img;
    return img;
}

/* The classic disabled image: the dark pixels in the highlight color one pixel down and
   right, then in the shadow color. */
static void rt_tb_emboss(uint64_t himl, int idx, uint64_t hdc, int x, int y) {
    RtImageList *il = rt_il(himl);
    if (!il || idx < 0 || idx >= il->n) return;
    int w = il->cx + 1, h = il->cy + 1;
    uint32_t *out = (uint32_t *)rt_gui_xalloc((size_t)w * (size_t)h * 4);
    uint32_t hi = 0xFF000000u | rt_cr_to_px(rt_sys_color(RT_COLOR_BTNHIGHLIGHT));
    uint32_t sh = 0xFF000000u | rt_cr_to_px(rt_sys_color(RT_COLOR_BTNSHADOW));
    size_t cell = (size_t)il->cx * (size_t)il->cy;
    const uint32_t *src = il->px + cell * (size_t)idx;
    const uint8_t *m = il->mask + cell * (size_t)idx;
    for (int pass = 0; pass < 2; pass++) {
        for (int yy = 0; yy < il->cy; yy++) {
            for (int xx = 0; xx < il->cx; xx++) {
                size_t o = (size_t)yy * (size_t)il->cx + (size_t)xx;
                uint32_t v = src[o];
                if (m[o] || (v >> 24) < 128) continue;
                uint32_t lum = (((v >> 16) & 255u) * 30u + ((v >> 8) & 255u) * 59u + (v & 255u) * 11u) / 100u;
                if (lum >= 192u) continue;
                if (pass == 0) out[(size_t)(yy + 1) * (size_t)w + (size_t)xx + 1] = hi;
                else out[(size_t)yy * (size_t)w + (size_t)xx] = sh;
            }
        }
    }
    rt_cc_blend(hdc, x, y, out, w, h);
    free(out);
}

/* A checked button's face: the button face and highlight colors in a checkerboard. */
static void rt_tb_dither(uint64_t hdc, RtRect r) {
    if (rt_rect_empty(r)) return;
    int w = r.r - r.l, h = r.b - r.t;
    uint32_t *px = (uint32_t *)rt_gui_xalloc((size_t)w * (size_t)h * 4);
    uint32_t a = 0xFF000000u | rt_cr_to_px(rt_sys_color(RT_COLOR_BTNFACE));
    uint32_t b = 0xFF000000u | rt_cr_to_px(rt_sys_color(RT_COLOR_BTNHIGHLIGHT));
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) px[(size_t)y * (size_t)w + (size_t)x] = ((r.l + x + r.t + y) & 1) ? b : a;
    rt_cc_blend(hdc, r.l, r.t, px, w, h);
    free(px);
}

static void rt_tb_draw_button(RtToolbar *t, int i, uint64_t hdc) {
    uint32_t st = rt_tb_style(t);
    bool flat = (st & RT_TBSTYLE_FLAT) != 0, list = (st & RT_TBSTYLE_LIST) != 0;
    RtTbBtn *b = &t->btn[i];
    RtRect r = b->rc;
    if (b->style & RT_BTNS_SEP) {
        if (!flat) return;
        if (st & RT_CCS_VERT) {
            int y = (r.t + r.b) / 2 - 1;
            rt_cc_hline(hdc, r.l + 2, r.r - 2, y, rt_sys_color(RT_COLOR_BTNSHADOW));
            rt_cc_hline(hdc, r.l + 2, r.r - 2, y + 1, rt_sys_color(RT_COLOR_BTNHIGHLIGHT));
        } else {
            int x = (r.l + r.r) / 2 - 1;
            rt_cc_vline(hdc, x, r.t + 2, r.b - 2, rt_sys_color(RT_COLOR_BTNSHADOW));
            rt_cc_vline(hdc, x + 1, r.t + 2, r.b - 2, rt_sys_color(RT_COLOR_BTNHIGHLIGHT));
        }
        return;
    }
    bool enabled = rt_tb_enabled(t, b);
    bool pressed = (b->state & RT_TBSTATE_PRESSED) != 0, checked = (b->state & RT_TBSTATE_CHECKED) != 0;
    bool hot = i == t->hot && enabled, dropped = i == t->drop;
    bool split = rt_tb_split(t, b);
    RtRect br = r, ar = rt_rect(0, 0, 0, 0);
    if (split) { ar = rt_rect(r.r - RT_TB_DDARROW_W, r.t, r.r, r.b); br.r = ar.l; }
    bool sunk = pressed || checked || (dropped && !split);
    /* face and edges */
    if (checked && !pressed) rt_tb_dither(hdc, rt_rect(br.l + 1, br.t + 1, br.r - 1, br.b - 1));
    RtRect e = br;
    if (flat) {
        if (sunk) rt_draw_edge(hdc, &e, 0x2u /* BDR_SUNKENOUTER */, 0xFu);
        else if (hot) rt_draw_edge(hdc, &e, 0x4u /* BDR_RAISEDINNER */, 0xFu);
    } else rt_draw_edge(hdc, &e, sunk ? 0xAu : 0x5u, 0xFu);
    if (split) {
        e = ar;
        if (flat) {
            if (dropped || pressed) rt_draw_edge(hdc, &e, 0x2u, 0xFu);
            else if (hot) rt_draw_edge(hdc, &e, 0x4u, 0xFu);
        } else rt_draw_edge(hdc, &e, (dropped || pressed) ? 0xAu : 0x5u, 0xFu);
    }
    int d = sunk ? 1 : 0;
    RtRect ca = rt_rect_offset(br, d, d);
    if (b->style & RT_BTNS_WHOLEDROPDOWN) { ar = rt_rect(ca.r - RT_TB_DDARROW_W, ca.t, ca.r, ca.b); ca.r = ar.l; }
    uint32_t arrow_cr = rt_sys_color(enabled ? RT_COLOR_BTNTEXT : RT_COLOR_GRAYTEXT);
    if (split || (b->style & RT_BTNS_WHOLEDROPDOWN)) rt_cc_arrow(hdc, rt_rect_offset(ar, split && (dropped || pressed) ? 1 : 0, split && (dropped || pressed) ? 1 : 0), 1, arrow_cr);
    /* image */
    uint64_t hwnd = t->b.hwnd;
    bool text = rt_tb_shows_text(t, b, st);
    RtImageList *il0 = rt_il(t->himl[0]);
    int img = il0 ? rt_tb_image(t, i) : RT_I_IMAGENONE;
    if (!(t = rt_tb_get(hwnd)) || i >= t->n) return;
    b = &t->btn[i];
    int ix = ca.l, iy = ca.t, iw = il0 ? t->bmp_cx : 0, ih = il0 ? t->bmp_cy : 0;
    if (list) { ix = ca.l + t->pad_cx / 2; iy = ca.t + (ca.b - ca.t - ih) / 2; }
    else { ix = ca.l + (ca.r - ca.l - iw) / 2; iy = text ? ca.t + t->pad_cy / 2 : ca.t + (ca.b - ca.t - ih) / 2; }
    if (il0 && img >= 0) {
        int list_i = (int)RT_HIWORD(img), idx = (int)RT_LOWORD(img);
        /* shortcut: image lists past RT_TB_NIL are not kept, raise RT_TB_NIL when an app uses more */
        uint64_t norm = list_i < RT_TB_NIL ? t->himl[list_i] : 0;
        uint64_t use = norm;
        bool emboss = false;
        if (!enabled || (b->state & RT_TBSTATE_INDETERMINATE)) {
            if (list_i < RT_TB_NIL && rt_il(t->dis_il[list_i])) use = t->dis_il[list_i];
            else emboss = true;
        } else if (hot && list_i < RT_TB_NIL && rt_il(t->hot_il[list_i])) use = t->hot_il[list_i];
        if (emboss) rt_tb_emboss(norm, idx, hdc, ix, iy);
        else if (rt_il(use)) rt_il_draw(use, idx, hdc, ix, iy, 0, 0, RT_CLR_NONE, RT_CLR_DEFAULT, RT_ILD_TRANSPARENT);
    }
    /* text */
    if (text) {
        const uint16_t *s = rt_tb_text(t, b);
        uint32_t fmt = RT_DT_SINGLELINE | RT_DT_END_ELLIPSIS | ((b->style & RT_BTNS_NOPREFIX) ? RT_DT_NOPREFIX : 0);
        RtRect tr;
        if (!il0) { tr = rt_rect(ca.l + 1, ca.t, ca.r - 1, ca.b); fmt |= RT_DT_CENTER | RT_DT_VCENTER; }
        else if (list) { int tx = (b->image == RT_I_IMAGENONE) ? ca.l + t->pad_cx / 2 : ix + iw + RT_TB_LIST_GAP; tr = rt_rect(tx, ca.t, ca.r - 2, ca.b); fmt |= RT_DT_VCENTER; }
        else { tr = rt_rect(ca.l + 1, iy + ih + 1, ca.r - 1, ca.b - 1); fmt |= RT_DT_CENTER; }
        if (enabled) rt_cc_text(hdc, s, -1, tr, fmt, rt_sys_color(RT_COLOR_BTNTEXT));
        else {
            rt_cc_text(hdc, s, -1, rt_rect_offset(tr, 1, 1), fmt, rt_sys_color(RT_COLOR_BTNHIGHLIGHT));
            rt_cc_text(hdc, s, -1, tr, fmt, rt_sys_color(RT_COLOR_BTNSHADOW));
        }
    }
}

/* shortcut: no NM_CUSTOMDRAW (the toolbar always draws itself), add NMTBCUSTOMDRAW (160 bytes)
   when an app owner-draws its buttons */
static void rt_tb_paint(RtToolbar *t, uint64_t hdc, RtRect clip) {
    uint64_t hwnd = t->b.hwnd;
    for (int i = 0; i < t->n; i++) {
        if ((t->btn[i].state & RT_TBSTATE_HIDDEN) || rt_rect_empty(rt_rect_isect(t->btn[i].rc, clip))) continue;
        rt_tb_draw_button(t, i, hdc);
        if (!(t = rt_tb_get(hwnd))) return;
    }
}

/* ---- the divider and border both bars draw outside the client area ---- */
static void rt_bar_nccalc(uint64_t hwnd, uint64_t wp, uint64_t lp) {
    rt_def_window_proc(hwnd, WM_NCCALCSIZE, wp, lp, true);
    RtWnd *w = rt_wnd(hwnd);
    if (w && lp && !(w->style & RT_CCS_NODIVIDER)) {
        RtRect r = rt_rect_read((const void *)(uintptr_t)lp);
        r.t = RT_MIN(r.t + 2, r.b);
        rt_rect_write((void *)(uintptr_t)lp, r);
    }
}
static void rt_bar_ncpaint(uint64_t hwnd, uint64_t wp) {
    rt_def_window_proc(hwnd, WM_NCPAINT, wp, 0, true);
    RtWnd *w = rt_wnd(hwnd);
    if (!w || (w->style & RT_CCS_NODIVIDER)) return;
    uint64_t hdc = rt_wnd_get_dc(hwnd, true, NULL, false);
    if (!hdc) return;
    int y = w->cr.t - w->wr.t - 2, x0 = w->cr.l - w->wr.l, x1 = w->cr.r - w->wr.l;
    rt_cc_hline(hdc, x0, x1, y, rt_sys_color(RT_COLOR_BTNSHADOW));
    rt_cc_hline(hdc, x0, x1, y + 1, rt_sys_color(RT_COLOR_BTNHIGHLIGHT));
    rt_wnd_release_dc(hwnd, hdc);
}

/* ---- mouse ---- */
static void rt_tb_set_hot(RtToolbar *t, int i, uint32_t reason) {
    if (i == t->hot) return;
    uint64_t hwnd = t->b.hwnd;
    uint8_t nm[40];
    memset(nm, 0, sizeof(nm));
    rt_cc_set32(nm, 24, t->hot >= 0 ? (uint32_t)t->btn[t->hot].id : 0);
    rt_cc_set32(nm, 28, i >= 0 ? (uint32_t)t->btn[i].id : 0);
    rt_cc_set32(nm, 32, reason | (t->hot < 0 ? RT_HICF_ENTERING : 0) | (i < 0 ? RT_HICF_LEAVING : 0));
    if (rt_cc_notify(&t->b, RT_TBN_HOTITEMCHANGE, nm)) return; /* the parent keeps the old hot item */
    if (!(t = rt_tb_get(hwnd))) return;
    if (t->hot >= 0 && t->hot < t->n) rt_cc_invalidate_rect(hwnd, t->btn[t->hot].rc);
    t->hot = i < t->n ? i : -1;
    if (t->hot >= 0) rt_cc_invalidate_rect(hwnd, t->btn[t->hot].rc);
}

/* NM_CLICK / NM_RCLICK with NMMOUSE for the button at (x, y). */
static uint64_t rt_tb_notify_mouse(RtToolbar *t, uint32_t code, int x, int y) {
    int i = rt_tb_hit_button(t, x, y);
    uint8_t nm[56];
    memset(nm, 0, sizeof(nm));
    rt_cc_set64(nm, 24, i >= 0 ? (uint64_t)(int64_t)t->btn[i].id : (uint64_t)-1);
    rt_cc_set64(nm, 32, i >= 0 ? t->btn[i].data : 0);
    rt_cc_set32(nm, 40, (uint32_t)x);
    rt_cc_set32(nm, 44, (uint32_t)y);
    rt_cc_set64(nm, 48, (uint64_t)(int64_t)i);
    return rt_cc_notify(&t->b, code, nm);
}

static void rt_tb_lbutton_down(RtToolbar *t, int x, int y) {
    uint64_t hwnd = t->b.hwnd;
    int i = rt_tb_hit_button(t, x, y);
    if (i < 0 || !rt_tb_enabled(t, &t->btn[i])) return;
    RtTbBtn *b = &t->btn[i];
    bool on_arrow = rt_tb_split(t, b) && x >= b->rc.r - RT_TB_DDARROW_W;
    if (on_arrow || (b->style & RT_BTNS_WHOLEDROPDOWN) || ((b->style & RT_BTNS_DROPDOWN) && !rt_tb_split(t, b))) {
        /* the parent shows its menu while the button looks pressed */
        t->drop = i;
        rt_cc_invalidate_rect(hwnd, b->rc);
        uint64_t r = rt_tb_notify_tb(t, RT_TBN_DROPDOWN, i);
        if (!(t = rt_tb_get(hwnd))) return;
        t->drop = -1;
        if (i < t->n) rt_cc_invalidate_rect(hwnd, t->btn[i].rc);
        if (r != RT_TBDDRET_TREATPRESSED || i >= t->n) return;
    }
    t->down = i;
    t->down_inside = true;
    t->btn[i].state |= RT_TBSTATE_PRESSED;
    rt_cc_invalidate_rect(hwnd, t->btn[i].rc);
    rt_wnd_set_capture(hwnd);
    rt_tb_notify_tb(t, RT_TBN_BEGINDRAG, i);
}

static void rt_tb_lbutton_up(RtToolbar *t, int x, int y) {
    uint64_t hwnd = t->b.hwnd;
    int d = t->down, cmd = 0;
    bool fire = false;
    if (d >= 0 && d < t->n) {
        RtTbBtn *b = &t->btn[d];
        b->state &= ~RT_TBSTATE_PRESSED;
        if (rt_tb_hit_button(t, x, y) == d && rt_tb_enabled(t, b)) {
            if (b->style & RT_BTNS_CHECK) rt_tb_check(t, d, (b->style & RT_BTNS_GROUP) ? true : !(b->state & RT_TBSTATE_CHECKED));
            fire = true;
            cmd = t->btn[d].id;
        }
        rt_cc_invalidate_rect(hwnd, t->btn[d].rc);
        t->down = -1;
        if (g_capture == hwnd) rt_wnd_set_capture(0);
        if (!(t = rt_tb_get(hwnd))) return;
        rt_tb_notify_tb(t, RT_TBN_ENDDRAG, d);
        if (!(t = rt_tb_get(hwnd))) return;
    }
    /* NM_CLICK comes first, for any click, and a nonzero answer keeps the command from being sent */
    if (rt_tb_notify_mouse(t, RT_NM_CLICK, x, y) || !fire) return;
    if (!(t = rt_tb_get(hwnd))) return;
    if (t->b.notify && rt_wnd(t->b.notify)) rt_msg_send(t->b.notify, WM_COMMAND, (uint16_t)cmd, hwnd, true);
}

static void rt_tb_mouse_move(RtToolbar *t, int x, int y) {
    uint64_t hwnd = t->b.hwnd;
    if (t->down >= 0 && t->down < t->n) {
        /* a pressed button pops out while the pointer is off it */
        RtTbBtn *b = &t->btn[t->down];
        bool inside = rt_rect_has(b->rc, x, y);
        if (inside != t->down_inside) {
            t->down_inside = inside;
            if (inside) b->state |= RT_TBSTATE_PRESSED; else b->state &= ~RT_TBSTATE_PRESSED;
            rt_cc_invalidate_rect(hwnd, b->rc);
        }
        return;
    }
    if (!(rt_tb_style(t) & RT_TBSTYLE_FLAT)) return;
    int i = rt_tb_hit_button(t, x, y);
    if (i >= 0 && !rt_tb_enabled(t, &t->btn[i])) i = -1;
    rt_tb_set_hot(t, i, RT_HICF_MOUSE);
    if ((t = rt_tb_get(hwnd)) && t->hot >= 0) { g_mouse_tracking = hwnd; g_mouse_tracking_flags = 0x2u; /* TME_LEAVE */ }
}

/* ---- the toolbar's window procedure ---- */
static void rt_tb_free(void *p) {
    RtToolbar *t = (RtToolbar *)p;
    for (int i = 0; i < t->n; i++) free(t->btn[i].text);
    for (int i = 0; i < t->nstr; i++) free(t->str[i]);
    free(t->btn);
    free(t->str);
    free(t->bmps);
    if (rt_il(t->own_il)) rt_il_destroy(t->own_il);
    free(t);
}

RT_BUILTIN_WNDPROC(rt_tb_proc)
static uint64_t rt_tb_proc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) return 0;
    RtToolbar *t = (RtToolbar *)w->ctl;
    if (msg == WM_NCCREATE) {
        t = (RtToolbar *)rt_gui_xalloc(sizeof(RtToolbar));
        t->b.hwnd = hwnd;
        t->bmp_cx = 16; t->bmp_cy = 15;
        t->set_cx = 24; t->set_cy = 22;
        t->pad_cx = 7; t->pad_cy = 6;
        t->max_text_rows = 1;
        t->struct_size = 32;
        t->hot = t->down = t->drop = -1;
        w->ctl = t;
        w->ctl_free = rt_tb_free;
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    }
    if (!t) return rt_def_window_proc(hwnd, msg, wp, lp, true);
    uint64_t res = 0;
    if (rt_cc_base_msg(&t->b, msg, wp, lp, &res)) {
        if (msg == WM_SETFONT) rt_tb_changed(t);
        return res;
    }
    bool wide = true;
    int x = RT_GET_X_LPARAM(lp), y = RT_GET_Y_LPARAM(lp);
    switch (msg) {
    case WM_CREATE:
        rt_cc_base_init(&t->b, hwnd, lp);
        if (w->style & RT_TBSTYLE_TOOLTIPS) rt_tb_make_tips(t);
        if ((t = rt_tb_get(hwnd))) rt_tb_layout(t, -1);
        return 0;
    case WM_DESTROY:
        if (t->own_tips && rt_wnd(t->tooltips)) rt_wnd_destroy(t->tooltips);
        t = rt_tb_get(hwnd);
        if (t) t->tooltips = 0;
        return 0;
    case WM_NCCALCSIZE: rt_bar_nccalc(hwnd, wp, lp); return 0;
    case WM_NCPAINT: rt_bar_ncpaint(hwnd, wp); return 0;
    case WM_SIZE:
        if (!t->in_size && !(w->style & RT_CCS_NORESIZE)) rt_tb_autosize(t);
        else rt_tb_layout(t, -1);
        rt_cc_invalidate(hwnd);
        return 0;
    case WM_ERASEBKGND:
        if (w->style & RT_TBSTYLE_TRANSPARENT) {
            /* the parent's background shows through: it erases this area in its coordinates */
            RtWnd *pw = rt_wnd(rt_cc_parent(hwnd));
            if (!pw || !wp) return 0;
            rt_gdi_lock();
            RtDC *dc = rt_dc_get(wp);
            int dx = w->cr.l, dy = w->cr.t;
            if (dc) { dc->st.win_org_x += dx; dc->st.win_org_y += dy; rt_dc_invalidate_clip(dc); }
            rt_gdi_unlock();
            uint64_t r = rt_msg_send(pw->hwnd, WM_ERASEBKGND, wp, 0, true);
            rt_gdi_lock();
            if ((dc = rt_dc_get(wp))) { dc->st.win_org_x -= dx; dc->st.win_org_y -= dy; rt_dc_invalidate_clip(dc); }
            rt_gdi_unlock();
            return r;
        }
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    case WM_PAINT: case WM_PRINTCLIENT: {
        RtCcPaint p;
        if (rt_cc_paint_begin(hwnd, msg, wp, &p)) {
            rt_tb_paint(t, p.hdc, p.paint);
            rt_cc_paint_end(hwnd, &p);
        }
        return 0;
    }
    case WM_ENABLE: case WM_SYSCOLORCHANGE: rt_cc_invalidate(hwnd); return 0;
    case WM_STYLECHANGED: rt_tb_changed(t); return 0;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: rt_tb_lbutton_down(t, x, y); return 0;
    case WM_LBUTTONUP: rt_tb_lbutton_up(t, x, y); return 0;
    case WM_MOUSEMOVE: rt_tb_mouse_move(t, x, y); return 0;
    case WM_MOUSELEAVE:
        if (g_mouse_tracking == hwnd) g_mouse_tracking = 0;
        if (t->down < 0) rt_tb_set_hot(t, -1, RT_HICF_MOUSE);
        return 0;
    case WM_CAPTURECHANGED:
        if (lp != hwnd && t->down >= 0) {
            if (t->down < t->n) { t->btn[t->down].state &= ~RT_TBSTATE_PRESSED; rt_cc_invalidate_rect(hwnd, t->btn[t->down].rc); }
            t->down = -1;
        }
        return 0;
    case WM_RBUTTONUP:
        if (rt_tb_notify_mouse(t, RT_NM_RCLICK, x, y)) return 0;
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    case WM_NOTIFY: {
        const uint8_t *nm = (const uint8_t *)(uintptr_t)lp;
        uint32_t code = nm ? rt_cc_u32(nm, 16) : 0;
        if (code == RT_TTN_GETDISPINFO(true) || code == RT_TTN_GETDISPINFO(false)) rt_tb_tooltip_text(t, (uint8_t *)(uintptr_t)lp, code == RT_TTN_GETDISPINFO(true));
        return 0;
    }

    /* ---- TB_* ---- */
    case 0x0414u: wide = false; /* fall through: TB_ADDBUTTONSA */
    case 0x0444u: return rt_tb_insert(t, -1, (int)wp, (const uint8_t *)(uintptr_t)lp, wide); /* TB_ADDBUTTONSW */
    case 0x0415u: wide = false; /* fall through: TB_INSERTBUTTONA */
    case 0x0443u: return rt_tb_insert(t, (int)wp, 1, (const uint8_t *)(uintptr_t)lp, wide); /* TB_INSERTBUTTONW */
    case 0x0416u: return rt_tb_delete(t, (int)wp); /* TB_DELETEBUTTON */
    case 0x0417u: { /* TB_GETBUTTON */
        if ((int)wp < 0 || (int)wp >= t->n || !lp) return 0;
        rt_tb_fill_tbbutton(&t->btn[wp], (uint8_t *)(uintptr_t)lp);
        return 1;
    }
    case 0x0418u: return (uint64_t)t->n; /* TB_BUTTONCOUNT */
    case 0x0419u: return (uint64_t)(int64_t)rt_tb_index(t, (int)wp); /* TB_COMMANDTOINDEX */
    case 0x041Eu: t->struct_size = (int)wp; return 0; /* TB_BUTTONSTRUCTSIZE */
    case 0x0401u: return rt_tb_state_msg(t, (int)wp, RT_TBSTATE_ENABLED, RT_LOWORD(lp) != 0); /* TB_ENABLEBUTTON */
    case 0x0402u: return rt_tb_state_msg(t, (int)wp, RT_TBSTATE_CHECKED, RT_LOWORD(lp) != 0); /* TB_CHECKBUTTON */
    case 0x0403u: return rt_tb_state_msg(t, (int)wp, RT_TBSTATE_PRESSED, RT_LOWORD(lp) != 0); /* TB_PRESSBUTTON */
    case 0x0404u: return rt_tb_state_msg(t, (int)wp, RT_TBSTATE_HIDDEN, RT_LOWORD(lp) != 0); /* TB_HIDEBUTTON */
    case 0x0405u: return rt_tb_state_msg(t, (int)wp, RT_TBSTATE_INDETERMINATE, RT_LOWORD(lp) != 0); /* TB_INDETERMINATE */
    case 0x0406u: return rt_tb_state_msg(t, (int)wp, RT_TBSTATE_MARKED, RT_LOWORD(lp) != 0); /* TB_MARKBUTTON */
    case 0x0409u: case 0x040Au: case 0x040Bu: case 0x040Cu: case 0x040Du: case 0x040Eu: { /* TB_ISBUTTON* */
        static const uint8_t bits[6] = { RT_TBSTATE_ENABLED, RT_TBSTATE_CHECKED, RT_TBSTATE_PRESSED, RT_TBSTATE_HIDDEN, RT_TBSTATE_INDETERMINATE, RT_TBSTATE_MARKED };
        int i = rt_tb_index(t, (int)wp);
        return i < 0 ? (uint64_t)-1 : (uint64_t)(t->btn[i].state & bits[msg - 0x0409u]);
    }
    case 0x0411u: { /* TB_SETSTATE */
        int i = rt_tb_index(t, (int)wp);
        if (i < 0) return 0;
        rt_tb_set_state(t, i, (uint8_t)RT_LOWORD(lp));
        return 1;
    }
    case 0x0412u: { int i = rt_tb_index(t, (int)wp); return i < 0 ? (uint64_t)-1 : t->btn[i].state; } /* TB_GETSTATE */
    case 0x0413u: return (uint64_t)(int64_t)rt_tb_add_bitmap(t, (int)wp, (const uint8_t *)(uintptr_t)lp); /* TB_ADDBITMAP */
    case 0x041Cu: wide = false; /* fall through: TB_ADDSTRINGA */
    case 0x044Du: return (uint64_t)(int64_t)rt_tb_add_strings(t, wp, lp, wide); /* TB_ADDSTRINGW */
    case 0x0441u: wide = false; /* fall through: TB_GETBUTTONINFOA */
    case 0x043Fu: return (uint64_t)(int64_t)rt_tb_button_info(t, wp, (uint8_t *)(uintptr_t)lp, wide, false); /* TB_GETBUTTONINFOW */
    case 0x0442u: wide = false; /* fall through: TB_SETBUTTONINFOA */
    case 0x0440u: return rt_tb_button_info(t, wp, (uint8_t *)(uintptr_t)lp, wide, true) >= 0; /* TB_SETBUTTONINFOW */
    case 0x042Du: wide = false; /* fall through: TB_GETBUTTONTEXTA */
    case 0x044Bu: { /* TB_GETBUTTONTEXTW */
        int i = rt_tb_index(t, (int)wp);
        if (i < 0) return (uint64_t)-1;
        const uint16_t *s = rt_tb_text(t, &t->btn[i]);
        if (!s) s = (const uint16_t *)u"";
        if (lp) return (uint64_t)rt_cc_copy_out(lp, 0x7FFFFFFF, s, wide);
        if (wide) return rt_wcslen16(s);
        char *a = rt_gui_w2a(s, -1);
        size_t n = strlen(a);
        free(a);
        return n;
    }
    case 0x0430u: { /* TB_SETIMAGELIST */
        if (wp >= RT_TB_NIL) return 0;
        uint64_t old = t->himl[wp];
        t->himl[wp] = lp;
        if (wp == 0 && lp != old) t->nbmps = 0; /* TB_ADDBITMAP's cache holds indexes into the old list */
        RtImageList *il = rt_il(lp);
        if (wp == 0 && il) { t->bmp_cx = il->cx; t->bmp_cy = il->cy; }
        rt_tb_changed(t);
        return old;
    }
    case 0x0431u: return wp < RT_TB_NIL ? t->himl[wp] : 0; /* TB_GETIMAGELIST */
    case 0x0434u: { if (wp >= RT_TB_NIL) return 0; uint64_t o = t->hot_il[wp]; t->hot_il[wp] = lp; rt_cc_invalidate(hwnd); return o; } /* TB_SETHOTIMAGELIST */
    case 0x0435u: return wp < RT_TB_NIL ? t->hot_il[wp] : 0; /* TB_GETHOTIMAGELIST */
    case 0x0436u: { if (wp >= RT_TB_NIL) return 0; uint64_t o = t->dis_il[wp]; t->dis_il[wp] = lp; rt_cc_invalidate(hwnd); return o; } /* TB_SETDISABLEDIMAGELIST */
    case 0x0437u: return wp < RT_TB_NIL ? t->dis_il[wp] : 0; /* TB_GETDISABLEDIMAGELIST */
    case 0x0432u: /* TB_LOADIMAGES: only comctl32's own bitmaps, which are not shipped (see TB_ADDBITMAP) */
        g_last_error = 1813;
        return 0;
    case 0x0420u: { /* TB_SETBITMAPSIZE */
        int cx = (int16_t)RT_LOWORD(lp), cy = (int16_t)RT_HIWORD(lp);
        t->bmp_cx = RT_MAX(cx, 0); t->bmp_cy = RT_MAX(cy, 0);
        RtImageList *il = rt_il(t->own_il);
        if (il && il->n == 0 && t->bmp_cx > 0 && t->bmp_cy > 0) {
            /* the toolbar's own empty list takes the new size */
            bool cur = t->himl[0] == t->own_il;
            rt_il_destroy(t->own_il);
            t->own_il = rt_il_create(t->bmp_cx, t->bmp_cy, RT_ILC_COLOR32 | RT_ILC_MASK, 4, 4);
            if (cur) t->himl[0] = t->own_il;
        }
        rt_tb_changed(t);
        return 1;
    }
    case 0x041Fu: { /* TB_SETBUTTONSIZE */
        int cx = (int16_t)RT_LOWORD(lp), cy = (int16_t)RT_HIWORD(lp);
        t->set_cx = cx > 0 ? cx : 24;
        t->set_cy = cy > 0 ? cy : 22;
        rt_tb_changed(t);
        return 1;
    }
    case 0x043Au: return RT_MAKELONG(t->btn_w, t->btn_h); /* TB_GETBUTTONSIZE */
    case 0x0421u: rt_tb_autosize(t); if ((t = rt_tb_get(hwnd))) rt_cc_invalidate(hwnd); return 0; /* TB_AUTOSIZE */
    case 0x041Du: /* TB_GETITEMRECT */
        if ((int)wp < 0 || (int)wp >= t->n || !lp || (t->btn[wp].state & RT_TBSTATE_HIDDEN)) return 0;
        rt_rect_write((void *)(uintptr_t)lp, t->btn[wp].rc);
        return 1;
    case 0x0433u: { /* TB_GETRECT */
        int i = rt_tb_index(t, (int)wp);
        if (i < 0 || !lp) return 0;
        rt_rect_write((void *)(uintptr_t)lp, t->btn[i].rc);
        return 1;
    }
    case 0x0445u: { /* TB_HITTEST: a button's index, a separator's as -index, -1 for none */
        if (!lp) return (uint64_t)-1;
        int32_t pt[2];
        memcpy(pt, (const void *)(uintptr_t)lp, 8);
        int i = rt_tb_hit(t, pt[0], pt[1]);
        if (i < 0) return (uint64_t)-1;
        return (uint64_t)(int64_t)((t->btn[i].style & RT_BTNS_SEP) ? -i : i);
    }
    case 0x0454u: { uint32_t o = t->ex_style; t->ex_style = wp ? ((t->ex_style & ~(uint32_t)wp) | ((uint32_t)lp & (uint32_t)wp)) : (uint32_t)lp; rt_tb_changed(t); return o; } /* TB_SETEXTENDEDSTYLE */
    case 0x0455u: return t->ex_style; /* TB_GETEXTENDEDSTYLE */
    case 0x0428u: return (uint64_t)t->rows; /* TB_GETROWS */
    case 0x0427u: { /* TB_SETROWS: wraps the visible buttons into rows of equal count */
        /* shortcut: fLarger is ignored and separators count as buttons, follow comctl32's row search when an app needs exact rows */
        int want = RT_MAX((int)RT_LOWORD(wp), 1), nv = 0, k = 0;
        for (int i = 0; i < t->n; i++) if (!(t->btn[i].state & RT_TBSTATE_HIDDEN)) nv++;
        int per = RT_MAX((nv + want - 1) / want, 1);
        for (int i = 0; i < t->n; i++) {
            t->btn[i].state &= ~RT_TBSTATE_WRAP;
            if (t->btn[i].state & RT_TBSTATE_HIDDEN) continue;
            if (++k % per == 0 && k < nv) t->btn[i].state |= RT_TBSTATE_WRAP;
        }
        rt_tb_changed(t);
        if (lp) rt_rect_write((void *)(uintptr_t)lp, rt_rect(0, 0, t->cont_w, t->height));
        return 0;
    }
    case 0x042Fu: t->indent = (int)wp; rt_tb_changed(t); return 1; /* TB_SETINDENT */
    case 0x0425u: { uint64_t o = t->b.notify; t->b.notify = wp; return o; } /* TB_SETPARENT */
    case 0x0423u: return t->tooltips; /* TB_GETTOOLTIPS */
    case 0x0424u: t->tooltips = wp; t->own_tips = false; return 0; /* TB_SETTOOLTIPS */
    case 0x043Cu: /* TB_SETMAXTEXTROWS */
        /* shortcut: button text is one line however many rows are allowed (0 still hides it), wrap it when an app asks for more */
        t->max_text_rows = (int)wp;
        rt_tb_changed(t);
        return 1;
    case 0x0463u: { /* TB_GETIDEALSIZE */
        if (!lp) return 0;
        if (wp) rt_cc_set32((void *)(uintptr_t)lp, 4, (uint32_t)(t->rows * t->btn_h));
        else {
            int sum = t->indent;
            for (int i = 0; i < t->n; i++) if (!(t->btn[i].state & RT_TBSTATE_HIDDEN)) sum += t->btn[i].w;
            rt_cc_set32((void *)(uintptr_t)lp, 0, (uint32_t)sum);
        }
        return 1;
    }
    case 0x0453u: { /* TB_GETMAXSIZE */
        if (!lp) return 0;
        int b = 0;
        for (int i = 0; i < t->n; i++) if (!(t->btn[i].state & RT_TBSTATE_HIDDEN)) b = RT_MAX(b, t->btn[i].rc.b);
        rt_cc_set32((void *)(uintptr_t)lp, 0, (uint32_t)t->cont_w);
        rt_cc_set32((void *)(uintptr_t)lp, 4, (uint32_t)b);
        return 1;
    }
    case 0x0456u: return RT_MAKELONG(t->pad_cx, t->pad_cy); /* TB_GETPADDING */
    case 0x0457u: { uint32_t o = RT_MAKELONG(t->pad_cx, t->pad_cy); t->pad_cx = RT_LOWORD(lp); t->pad_cy = RT_HIWORD(lp); rt_tb_changed(t); return o; } /* TB_SETPADDING */
    case 0x0447u: return (uint64_t)(int64_t)t->hot; /* TB_GETHOTITEM */
    case 0x0448u: { /* TB_SETHOTITEM */
        int old = t->hot, i = (int)wp;
        if (!(rt_tb_style(t) & RT_TBSTYLE_FLAT)) return (uint64_t)-1;
        if (i < 0 || i >= t->n || (t->btn[i].style & RT_BTNS_SEP) || !rt_tb_enabled(t, &t->btn[i])) i = -1;
        rt_tb_set_hot(t, i, RT_HICF_OTHER);
        return (uint64_t)(int64_t)old;
    }
    case 0x042Cu: { int i = rt_tb_index(t, (int)wp); return i < 0 ? (uint64_t)-1 : (uint64_t)(int64_t)t->btn[i].image; } /* TB_GETBITMAP */
    case 0x042Bu: { /* TB_CHANGEBITMAP */
        int i = rt_tb_index(t, (int)wp);
        if (i < 0) return 0;
        t->btn[i].image = (int)lp;
        rt_cc_invalidate_rect(hwnd, t->btn[i].rc);
        return 1;
    }
    case 0x042Au: { /* TB_SETCMDID */
        if ((int)wp < 0 || (int)wp >= t->n) return 0;
        int old = t->btn[wp].id;
        t->btn[wp].id = (int)lp;
        rt_tb_retool(t, (int)wp, old);
        return 1;
    }
    case 0x0439u: return w->style; /* TB_GETSTYLE */
    case 0x0438u: w->style = (uint32_t)lp; rt_tb_changed(t); return 0; /* TB_SETSTYLE */
    case 0x041Bu: /* TB_CUSTOMIZE */
        /* shortcut: there is no customize dialog, so TB_CUSTOMIZE fails without TBN_BEGINADJUST,
           build the dialog (and TBN_GETBUTTONINFO in the parent's character set) when an app needs it */
        g_last_error = 120;
        return 0;
    default:
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    }
}

/* CreateToolbarEx(hwnd, ws, wID, nBitmaps, hBMInst, wBMID, lpButtons, iNumButtons, dxButton,
   dyButton, dxBitmap, dyBitmap, uStructSize). Sizes as comctl32 sets them: a zero or negative
   bitmap size is 16 x 16, and the button size (when given) goes to TB_SETBITMAPSIZE as well,
   which Windows does too. */
RT_GUI_API(rt_api_create_toolbar_ex) {
    uint64_t parent = GA(0), hbinst = GA(4), bmid = GA(5), btns = GA(6);
    int nbmp = GI(3), nbtn = GI(7), dxb = GI(8), dyb = GI(9), dxm = GI(10), dym = GI(11);
    RtWnd *pw = rt_wnd(parent);
    uint64_t h = rt_wnd_create(0, (const uint16_t *)u"ToolbarWindow32", 0, NULL, GU(1) | WS_CHILD, 0, 0, 100, 30, parent, GA(2),
                               pw ? pw->hinst : 0, 0, true, (uint64_t)(uintptr_t)u"ToolbarWindow32", 0);
    if (!h) { GRET(0); return; }
    rt_msg_send(h, 0x041Eu, GA(12), 0, true); /* TB_BUTTONSTRUCTSIZE */
    if (dxm <= 0 || dym <= 0) dxm = dym = 16;
    rt_msg_send(h, 0x0420u, 0, RT_MAKELONG(dxm, dym), true); /* TB_SETBITMAPSIZE */
    if (dxb < 0) dxb = dxm;
    if (dyb < 0) dyb = dym;
    if (dxb && dyb) rt_msg_send(h, 0x0420u, 0, RT_MAKELONG(dxb, dyb), true);
    if (nbmp > 0 || hbinst == RT_HINST_COMMCTRL) {
        uint8_t ab[16];
        rt_cc_set64(ab, 0, hbinst);
        rt_cc_set64(ab, 8, bmid);
        rt_msg_send(h, 0x0413u, (uint64_t)nbmp, (uint64_t)(uintptr_t)ab, true); /* TB_ADDBITMAP */
    }
    if (nbtn > 0 && btns) rt_msg_send(h, 0x0444u, (uint64_t)nbtn, btns, true); /* TB_ADDBUTTONSW, as comctl32 sends it */
    GRET(h);
}

/* CreateMappedBitmap(hInstance, idBitmap, wFlags, lpColorMap, iNumMaps). CMB_MASKED changes
   nothing, as in comctl32. */
RT_GUI_API(rt_api_create_mapped_bitmap) {
    const uint8_t *map = (const uint8_t *)GP(3);
    int nmap = GI(4);
    GRET(rt_cc_mapped_bitmap(GA(0), GA(1), (map && nmap > 0) ? map : NULL, nmap));
}

/* ============================ the rebar ============================
   REBARBANDINFO (Win64): cbSize 0, fMask 4, fStyle 8, clrFore 12, clrBack 16, lpText 24,
   cch 32, iImage 36, hwndChild 40, cxMinChild 48, cyMinChild 52, cx 56, hbmBack 64, wID 72
   (REBARBANDINFO_V3_SIZE 76), then cyChild 76, cyMaxChild 80, cyIntegral 84, cxIdeal 88,
   lParam 96, cxHeader 104 (V6 size 108), then rcChevronLocation 108, uChevronState 124
   (Vista, 128).
   REBARINFO { cbSize, fMask 4, himl 8 } 16. NMREBARCHILDSIZE { hdr, uBand 24, wID 28,
   rcChild 32, rcBand 48 } 64. NMREBAR { hdr, dwMask 24, uBand 28, fStyle 32, wID 36,
   lParam 40 } 48. RBHITTESTINFO { pt 0, flags 8, iBand 12 } 16. */

#define RT_RBS_VARHEIGHT 0x200u
#define RT_RBS_BANDBORDERS 0x400u
#define RT_RBBS_BREAK 0x1u
#define RT_RBBS_FIXEDSIZE 0x2u
#define RT_RBBS_CHILDEDGE 0x4u
#define RT_RBBS_HIDDEN 0x8u
#define RT_RBBS_VARIABLEHEIGHT 0x40u
#define RT_RBBS_GRIPPERALWAYS 0x80u
#define RT_RBBS_NOGRIPPER 0x100u
#define RT_RBBS_HIDETITLE 0x400u
#define RT_RBBIM_STYLE 0x1u
#define RT_RBBIM_COLORS 0x2u
#define RT_RBBIM_TEXT 0x4u
#define RT_RBBIM_IMAGE 0x8u
#define RT_RBBIM_CHILD 0x10u
#define RT_RBBIM_CHILDSIZE 0x20u
#define RT_RBBIM_SIZE 0x40u
#define RT_RBBIM_BACKGROUND 0x80u
#define RT_RBBIM_ID 0x100u
#define RT_RBBIM_IDEALSIZE 0x200u
#define RT_RBBIM_LPARAM 0x400u
#define RT_RBBIM_HEADERSIZE 0x800u
#define RT_RBBIM_CHEVRONLOCATION 0x1000u
#define RT_RBBIM_CHEVRONSTATE 0x2000u
#define RT_RBHT_NOWHERE 1u
#define RT_RBHT_CAPTION 2u
#define RT_RBHT_CLIENT 3u
#define RT_RBHT_GRABBER 4u
#define RT_RBN_HEIGHTCHANGE ((uint32_t)-831)
#define RT_RBN_DELETINGBAND ((uint32_t)-837)
#define RT_RBN_DELETEDBAND ((uint32_t)-838)
#define RT_RBN_CHILDSIZE ((uint32_t)-839)

#define RT_RB_GRIPPER_W 9     /* 2 before the 3-pixel grip, 4 after it */
#define RT_RB_POST_CHILD 4
#define RT_RB_SEP 2           /* RBS_BANDBORDERS lines between bands and rows */

typedef struct {
    uint32_t style, fg, bk;
    uint16_t *text;
    int image;
    uint64_t child;
    int cx_min, cy_min, cx, cy_child, cy_max, cy_integral, cx_ideal, cx_header;
    bool header_set;
    uint64_t hbm_back, lparam;
    uint32_t id;
    RtRect chevron;
    uint32_t chevron_state;
    /* layout */
    int header, minw, h, row;
    RtRect rc, rc_child;
} RtRbBand;

typedef struct {
    RtCcBase b;
    RtRbBand *band;
    int n, cap;
    uint64_t himl, tooltips;
    uint32_t bk, fg;
    int rows, height;
    bool in_size;
} RtRebar;

static RtRebar *rt_rb_get(uint64_t hwnd) {
    RtWnd *w = rt_wnd(hwnd);
    return w ? (RtRebar *)w->ctl : NULL;
}
static uint32_t rt_rb_style(RtRebar *r) { RtWnd *w = rt_wnd(r->b.hwnd); return w ? w->style : 0; }
static bool rt_rb_visible(const RtRbBand *bd) { return !(bd->style & RT_RBBS_HIDDEN); }
static bool rt_rb_gripper(RtRebar *r, const RtRbBand *bd) {
    if (bd->style & RT_RBBS_NOGRIPPER) return false;
    if (bd->style & RT_RBBS_GRIPPERALWAYS) return true;
    if (bd->style & RT_RBBS_FIXEDSIZE) return false;
    int nv = 0;
    for (int i = 0; i < r->n; i++) if (rt_rb_visible(&r->band[i])) nv++;
    return nv > 1;
}
static uint32_t rt_rb_color(uint32_t cr, uint32_t bar, int sys) {
    if (cr != RT_CLR_NONE && cr != RT_CLR_DEFAULT) return cr;
    return (bar != RT_CLR_NONE && bar != RT_CLR_DEFAULT) ? bar : rt_sys_color(sys);
}

/* Header widths, minimum widths and heights of every band. */
static void rt_rb_measure(RtRebar *r) {
    uint64_t hdc = rt_gdi_create_compatible_dc(0);
    int th = 0;
    if (hdc) { rt_gdi_select(hdc, rt_cc_font(r->b.hwnd)); rt_cc_text_size(hdc, (const uint16_t *)u"Xy", 2, NULL, &th); }
    RtImageList *il = rt_il(r->himl);
    for (int i = 0; i < r->n; i++) {
        RtRbBand *bd = &r->band[i];
        bool grip = rt_rb_gripper(r, bd), img = il && bd->image >= 0;
        bool text = bd->text && bd->text[0] && !(bd->style & RT_RBBS_HIDETITLE);
        int h = grip ? RT_RB_GRIPPER_W : 0;
        if (img) h += il->cx + 2;
        if (text) { int tw = 0; if (hdc) rt_cc_text_size(hdc, bd->text, -1, &tw, NULL); h += tw + 4; }
        if (!grip && (img || text)) h += 4;
        bd->header = bd->header_set ? bd->cx_header : h;
        bd->minw = bd->header + bd->cx_min + (bd->child ? RT_RB_POST_CHILD : 0);
        int ch = 0;
        if (bd->child) {
            ch = bd->cy_min;
            if (bd->style & RT_RBBS_VARIABLEHEIGHT) ch = RT_MIN(RT_MAX(bd->cy_min, bd->cy_child), RT_MAX(bd->cy_max, bd->cy_min));
        }
        int bh = ch + ((bd->style & RT_RBBS_CHILDEDGE) ? 4 : 0);
        if (text) bh = RT_MAX(bh, th);
        if (img) bh = RT_MAX(bh, il->cy);
        bd->h = RT_MAX(bh, 4);
    }
    if (hdc) { rt_gdi_lock(); rt_dc_free(hdc); rt_gdi_unlock(); }
}

/* Lay the bands out for a client `width`: rows, band rectangles, child rectangles. */
static void rt_rb_layout(RtRebar *r, int width) {
    rt_rb_measure(r);
    uint32_t st = rt_rb_style(r);
    int sep = (st & RT_RBS_BANDBORDERS) ? RT_RB_SEP : 0;
    /* rows: a break, or a band whose minimum does not fit */
    int row = -1, x = 0, tallest = 0;
    for (int i = 0; i < r->n; i++) {
        RtRbBand *bd = &r->band[i];
        bd->row = -1;
        if (!rt_rb_visible(bd)) { bd->rc = bd->rc_child = rt_rect(0, 0, 0, 0); continue; }
        if (row < 0 || (bd->style & RT_RBBS_BREAK) || x + sep + bd->minw > width) { row++; x = 0; }
        else x += sep;
        bd->row = row;
        x += bd->minw;
        tallest = RT_MAX(tallest, bd->h);
    }
    r->rows = row + 1;
    int y = 0;
    for (int k = 0; k < r->rows; k++) {
        int idx[256], cnt = 0, rowh = 0;
        for (int i = 0; i < r->n && cnt < 256; i++) if (r->band[i].row == k) { idx[cnt++] = i; rowh = RT_MAX(rowh, r->band[i].h); }
        if (!(st & RT_RBS_VARHEIGHT)) rowh = tallest;
        int avail = width - sep * (cnt - 1), sum = 0, want[256];
        for (int j = 0; j < cnt; j++) { RtRbBand *bd = &r->band[idx[j]]; want[j] = RT_MAX(bd->minw, bd->cx); sum += want[j]; }
        /* shrink the resizable bands first, and fixed-size ones only if the row still does not fit */
        for (int pass = 0; pass < 2; pass++)
            for (int j = cnt - 1; j >= 0 && sum > avail; j--) {
                if (pass == 0 && (r->band[idx[j]].style & RT_RBBS_FIXEDSIZE)) continue;
                int cut = RT_MIN(sum - avail, want[j] - r->band[idx[j]].minw);
                want[j] -= cut; sum -= cut;
            }
        for (int j = cnt - 1; j >= 0 && sum < avail; j--) {
            if (r->band[idx[j]].style & RT_RBBS_FIXEDSIZE) continue;
            want[j] += avail - sum; sum = avail;
        }
        x = 0;
        for (int j = 0; j < cnt; j++) {
            RtRbBand *bd = &r->band[idx[j]];
            bd->rc = rt_rect(x, y, x + want[j], y + rowh);
            int ch = bd->cy_min;
            if (bd->style & RT_RBBS_VARIABLEHEIGHT) ch = RT_MIN(rowh - ((bd->style & RT_RBBS_CHILDEDGE) ? 4 : 0), RT_MAX(bd->cy_max, bd->cy_min));
            ch = RT_MAX(RT_MIN(ch, rowh), 0);
            int cl = x + bd->header, cr = RT_MAX(bd->rc.r - RT_RB_POST_CHILD, cl), ct = y + (rowh - ch) / 2;
            bd->rc_child = rt_rect(cl, ct, cr, ct + ch);
            x += want[j] + sep;
        }
        y += rowh + (k + 1 < r->rows ? sep : 0);
    }
    r->height = y;
}

/* Move the children into their bands, with RBN_CHILDSIZE first. Hidden bands hide theirs. */
static void rt_rb_place_children(RtRebar *r) {
    uint64_t hwnd = r->b.hwnd;
    for (int i = 0; i < r->n; i++) {
        RtRbBand *bd = &r->band[i];
        RtWnd *cw = rt_wnd(bd->child);
        if (!cw || cw->parent != hwnd) continue;
        if (!rt_rb_visible(bd)) { if (cw->style & WS_VISIBLE) rt_wnd_show(cw, 0); if (!(r = rt_rb_get(hwnd))) return; continue; }
        uint8_t nm[64];
        memset(nm, 0, sizeof(nm));
        rt_cc_set32(nm, 24, (uint32_t)i);
        rt_cc_set32(nm, 28, bd->id);
        rt_rect_write(nm + 32, bd->rc_child);
        rt_rect_write(nm + 48, rt_rect(bd->rc.l + bd->header, bd->rc.t, bd->rc.r, bd->rc.b));
        int n = r->n;
        uint64_t child = bd->child;
        rt_cc_notify(&r->b, RT_RBN_CHILDSIZE, nm);
        if (!(r = rt_rb_get(hwnd)) || r->n != n) return;
        bd = &r->band[i];
        if (bd->child != child || !(cw = rt_wnd(child))) continue;
        RtRect c = rt_rect_read(nm + 32);
        bd->rc_child = c;
        rt_wnd_set_pos(cw, 0, c.l, c.t, c.r - c.l, c.b - c.t, SWP_NOZORDER | SWP_NOACTIVATE);
        if (!(r = rt_rb_get(hwnd)) || r->n != n) return;
    }
}

/* Layout, the rebar's own size (the parent's width unless CCS_NORESIZE), the children, and
   RBN_HEIGHTCHANGE when the bar's height changed. */
static void rt_rb_update(RtRebar *r) {
    uint64_t hwnd = r->b.hwnd;
    RtWnd *w = rt_wnd(hwnd);
    if (!w) return;
    uint32_t st = w->style;
    int old_h = r->height;
    RtWnd *pw = rt_wnd(rt_cc_parent(hwnd));
    int ncx = (w->wr.r - w->wr.l) - (w->cr.r - w->cr.l), ncy = (w->wr.b - w->wr.t) - (w->cr.b - w->cr.t);
    /* shortcut: CCS_VERT rebars are laid out horizontally, add vertical bands when an app uses them */
    if (!(st & RT_CCS_NORESIZE) && pw && rt_wnd_is_child(w)) {
        RtRect pc = rt_cc_client(pw->hwnd);
        bool noalign = (st & RT_CCS_NOPARENTALIGN) != 0;
        int cx = noalign ? w->wr.r - w->wr.l : pc.r;
        rt_rb_layout(r, cx - ncx);
        int cy = r->height + ncy, y = 0;
        if ((st & RT_CCS_BOTTOM) == RT_CCS_BOTTOM) y = pc.b - cy;
        else if ((st & RT_CCS_BOTTOM) == RT_CCS_NOMOVEY) y = w->wr.t;
        r->in_size = true;
        rt_wnd_set_pos(w, 0, 0, y, cx, cy, SWP_NOZORDER | SWP_NOACTIVATE | (noalign ? SWP_NOMOVE : 0));
        if (!(r = rt_rb_get(hwnd))) return;
        r->in_size = false;
    } else rt_rb_layout(r, rt_cc_client(hwnd).r);
    rt_rb_place_children(r);
    if (!(r = rt_rb_get(hwnd))) return;
    if ((w = rt_wnd(hwnd))) rt_wnd_invalidate(w, NULL, true, true);
    if (r->height != old_h) rt_cc_notify_simple(&r->b, RT_RBN_HEIGHTCHANGE);
}

static void rt_rb_paint(RtRebar *r, uint64_t hdc, RtRect clip) {
    uint32_t st = rt_rb_style(r);
    rt_cc_fill(hdc, clip, rt_rb_color(r->bk, RT_CLR_NONE, RT_COLOR_BTNFACE));
    RtRect c = rt_cc_client(r->b.hwnd);
    RtImageList *il = rt_il(r->himl);
    uint32_t shadow = rt_sys_color(RT_COLOR_BTNSHADOW), light = rt_sys_color(RT_COLOR_BTNHIGHLIGHT);
    /* shortcut: band background bitmaps (RBBIM_BACKGROUND) are kept but not drawn, tile hbmBack when an app sets one */
    for (int i = 0; i < r->n; i++) {
        RtRbBand *bd = &r->band[i];
        if (!rt_rb_visible(bd)) continue;
        RtRect b = bd->rc;
        rt_cc_fill(hdc, b, rt_rb_color(bd->bk, r->bk, RT_COLOR_BTNFACE));
        int x = b.l;
        if (rt_rb_gripper(r, bd)) {
            RtRect g = rt_rect(b.l + 2, b.t + 2, b.l + 5, b.b - 2);
            rt_draw_edge(hdc, &g, 0x4u /* BDR_RAISEDINNER */, 0x80Fu /* BF_RECT | BF_MIDDLE */);
            x += RT_RB_GRIPPER_W;
        } else if ((il && bd->image >= 0) || (bd->text && bd->text[0])) x += 4;
        if (il && bd->image >= 0) {
            rt_il_draw(r->himl, bd->image, hdc, x, b.t + (b.b - b.t - il->cy) / 2, 0, 0, RT_CLR_NONE, RT_CLR_DEFAULT, RT_ILD_TRANSPARENT);
            x += il->cx + 2;
        }
        if (bd->text && bd->text[0] && !(bd->style & RT_RBBS_HIDETITLE))
            rt_cc_text(hdc, bd->text, -1, rt_rect(x, b.t, b.l + bd->header, b.b), RT_DT_SINGLELINE | RT_DT_VCENTER | RT_DT_NOPREFIX,
                       rt_rb_color(bd->fg, r->fg, RT_COLOR_BTNTEXT));
        if (bd->style & RT_RBBS_CHILDEDGE) {
            RtRect e = rt_rect(bd->rc_child.l - 2, bd->rc_child.t - 2, bd->rc_child.r + 2, bd->rc_child.b + 2);
            rt_draw_edge(hdc, &e, 0x6u /* EDGE_ETCHED */, 0xFu);
        }
        if (st & RT_RBS_BANDBORDERS) {
            bool last_in_row = true;
            for (int j = i + 1; j < r->n; j++) if (r->band[j].row == bd->row) { last_in_row = false; break; }
            if (!last_in_row) { rt_cc_vline(hdc, b.r, b.t, b.b, shadow); rt_cc_vline(hdc, b.r + 1, b.t, b.b, light); }
            if (bd->row + 1 < r->rows) { rt_cc_hline(hdc, c.l, c.r, b.b, shadow); rt_cc_hline(hdc, c.l, c.r, b.b + 1, light); }
        }
    }
}

/* Read the fields of REBARBANDINFO `bi` (cbSize `sz`) that its mask names into `bd`. */
static void rt_rb_apply(RtRebar *r, RtRbBand *bd, const uint8_t *bi, uint32_t sz, bool wide) {
    uint32_t m = rt_cc_u32(bi, 4);
    if (m & RT_RBBIM_STYLE) bd->style = rt_cc_u32(bi, 8);
    if (m & RT_RBBIM_COLORS) { bd->fg = rt_cc_u32(bi, 12); bd->bk = rt_cc_u32(bi, 16); }
    if (m & RT_RBBIM_TEXT) { free(bd->text); uint64_t p = rt_cc_u64(bi, 24); bd->text = p ? rt_cc_str(p, wide) : NULL; }
    if (m & RT_RBBIM_IMAGE) bd->image = rt_cc_i32(bi, 36);
    if (m & RT_RBBIM_CHILD) {
        uint64_t nc = rt_cc_u64(bi, 40);
        RtWnd *old = rt_wnd(bd->child);
        if (old && bd->child != nc) rt_wnd_show(old, 0); /* the band lets go of its old child */
        bd->child = 0;
        RtWnd *cw = rt_wnd(nc);
        if (cw && nc != r->b.hwnd) {
            if (!rt_wnd_is_child(cw) || cw->parent != r->b.hwnd) rt_wnd_set_parent(cw, r->b.hwnd);
            bd->child = nc;
            if (rt_rb_visible(bd) && (cw = rt_wnd(nc))) rt_wnd_show(cw, 4); /* SW_SHOWNOACTIVATE */
        }
    }
    if (m & RT_RBBIM_CHILDSIZE) {
        bd->cx_min = rt_cc_i32(bi, 48);
        bd->cy_min = rt_cc_i32(bi, 52);
        if (sz >= 108) {
            bd->cy_child = rt_cc_i32(bi, 76);
            bd->cy_max = rt_cc_i32(bi, 80);
            bd->cy_integral = rt_cc_i32(bi, 84); /* shortcut: rows do not snap to cyIntegral steps, add it with band sizing by drag */
        } else bd->cy_child = bd->cy_min;
    }
    if (m & RT_RBBIM_SIZE) bd->cx = rt_cc_i32(bi, 56);
    if (m & RT_RBBIM_BACKGROUND) bd->hbm_back = rt_cc_u64(bi, 64);
    if (m & RT_RBBIM_ID) bd->id = rt_cc_u32(bi, 72);
    if (sz >= 108) {
        if (m & RT_RBBIM_IDEALSIZE) bd->cx_ideal = rt_cc_i32(bi, 88);
        if (m & RT_RBBIM_LPARAM) bd->lparam = rt_cc_u64(bi, 96);
        if (m & RT_RBBIM_HEADERSIZE) { bd->cx_header = rt_cc_i32(bi, 104); bd->header_set = true; }
    }
    if (sz >= 128) {
        /* shortcut: chevrons are kept but not drawn and RBN_CHEVRONPUSHED is never sent, draw them when an app uses RBBS_USECHEVRON */
        if (m & RT_RBBIM_CHEVRONLOCATION) bd->chevron = rt_rect_read(bi + 108);
        if (m & RT_RBBIM_CHEVRONSTATE) bd->chevron_state = rt_cc_u32(bi, 124);
    }
}
static void rt_rb_fill_info(const RtRbBand *bd, uint8_t *bi, uint32_t sz, bool wide) {
    uint32_t m = rt_cc_u32(bi, 4);
    if (m & RT_RBBIM_STYLE) rt_cc_set32(bi, 8, bd->style);
    if (m & RT_RBBIM_COLORS) { rt_cc_set32(bi, 12, bd->fg); rt_cc_set32(bi, 16, bd->bk); }
    if (m & RT_RBBIM_TEXT) rt_cc_copy_out(rt_cc_u64(bi, 24), rt_cc_i32(bi, 32), bd->text, wide);
    if (m & RT_RBBIM_IMAGE) rt_cc_set32(bi, 36, (uint32_t)bd->image);
    if (m & RT_RBBIM_CHILD) rt_cc_set64(bi, 40, bd->child);
    if (m & RT_RBBIM_CHILDSIZE) {
        rt_cc_set32(bi, 48, (uint32_t)bd->cx_min);
        rt_cc_set32(bi, 52, (uint32_t)bd->cy_min);
        if (sz >= 108) { rt_cc_set32(bi, 76, (uint32_t)bd->cy_child); rt_cc_set32(bi, 80, (uint32_t)bd->cy_max); rt_cc_set32(bi, 84, (uint32_t)bd->cy_integral); }
    }
    if (m & RT_RBBIM_SIZE) rt_cc_set32(bi, 56, (uint32_t)bd->cx);
    if (m & RT_RBBIM_BACKGROUND) rt_cc_set64(bi, 64, bd->hbm_back);
    if (m & RT_RBBIM_ID) rt_cc_set32(bi, 72, bd->id);
    if (sz >= 108) {
        if (m & RT_RBBIM_IDEALSIZE) rt_cc_set32(bi, 88, (uint32_t)bd->cx_ideal);
        if (m & RT_RBBIM_LPARAM) rt_cc_set64(bi, 96, bd->lparam);
        if (m & RT_RBBIM_HEADERSIZE) rt_cc_set32(bi, 104, (uint32_t)bd->header);
    }
    if (sz >= 128) {
        if (m & RT_RBBIM_CHEVRONLOCATION) rt_rect_write(bi + 108, bd->chevron);
        if (m & RT_RBBIM_CHEVRONSTATE) rt_cc_set32(bi, 124, bd->chevron_state);
    }
}

static bool rt_rb_insert(RtRebar *r, int at, const uint8_t *bi, bool wide) {
    uint32_t sz = bi ? rt_cc_u32(bi, 0) : 0;
    if (sz < 76) { g_last_error = 87; return false; } /* below REBARBANDINFO_V3_SIZE */
    if (at < 0 || at > r->n) at = r->n;
    if (r->n == r->cap) {
        int cap = r->cap ? r->cap * 2 : 8;
        RtRbBand *nb = (RtRbBand *)realloc(r->band, sizeof(RtRbBand) * (size_t)cap);
        if (!nb) { g_last_error = 8; return false; }
        r->band = nb; r->cap = cap;
    }
    memmove(r->band + at + 1, r->band + at, sizeof(RtRbBand) * (size_t)(r->n - at));
    RtRbBand *bd = &r->band[at];
    memset(bd, 0, sizeof(*bd));
    bd->fg = r->fg; bd->bk = r->bk;
    bd->image = -1;
    bd->cy_max = 0x7FFFFFFF;
    bd->row = -1;
    r->n++;
    rt_rb_apply(r, bd, bi, sz, wide);
    rt_rb_update(r);
    return true;
}

static bool rt_rb_delete(RtRebar *r, int i) {
    if (i < 0 || i >= r->n) return false;
    uint64_t hwnd = r->b.hwnd;
    uint8_t nm[48];
    memset(nm, 0, sizeof(nm));
    rt_cc_set32(nm, 28, (uint32_t)i);
    rt_cc_set32(nm, 32, r->band[i].style);
    rt_cc_set32(nm, 36, r->band[i].id);
    rt_cc_set64(nm, 40, r->band[i].lparam);
    rt_cc_set32(nm, 24, 0x7u); /* RBNM_ID | RBNM_STYLE | RBNM_LPARAM */
    rt_cc_notify(&r->b, RT_RBN_DELETINGBAND, nm);
    if (!(r = rt_rb_get(hwnd)) || i >= r->n) return false;
    RtWnd *cw = rt_wnd(r->band[i].child);
    if (cw) rt_wnd_show(cw, 0); /* the child stays the rebar's, hidden, as in comctl32 */
    if (!(r = rt_rb_get(hwnd)) || i >= r->n) return false;
    free(r->band[i].text);
    memmove(r->band + i, r->band + i + 1, sizeof(RtRbBand) * (size_t)(r->n - i - 1));
    r->n--;
    memset(nm, 0, sizeof(nm));
    rt_cc_set32(nm, 28, (uint32_t)-1);
    rt_cc_notify(&r->b, RT_RBN_DELETEDBAND, nm);
    if ((r = rt_rb_get(hwnd))) rt_rb_update(r);
    return true;
}

static void rt_rb_free(void *p) {
    RtRebar *r = (RtRebar *)p;
    for (int i = 0; i < r->n; i++) free(r->band[i].text);
    free(r->band);
    free(r);
}

RT_BUILTIN_WNDPROC(rt_rb_proc)
static uint64_t rt_rb_proc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) return 0;
    RtRebar *r = (RtRebar *)w->ctl;
    if (msg == WM_NCCREATE) {
        r = (RtRebar *)rt_gui_xalloc(sizeof(RtRebar));
        r->b.hwnd = hwnd;
        r->bk = r->fg = RT_CLR_NONE;
        w->ctl = r;
        w->ctl_free = rt_rb_free;
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    }
    if (!r) return rt_def_window_proc(hwnd, msg, wp, lp, true);
    /* children created inside the rebar get the parent's character set from it */
    if (msg == WM_NOTIFYFORMAT && lp == 3 /* NF_QUERY */) return r->b.unicode ? 2 : 1;
    uint64_t res = 0;
    if (rt_cc_base_msg(&r->b, msg, wp, lp, &res)) {
        if (msg == WM_SETFONT) rt_rb_update(r);
        return res;
    }
    bool wide = true;
    switch (msg) {
    case WM_CREATE:
        rt_cc_base_init(&r->b, hwnd, lp);
        return 0;
    case WM_NCCALCSIZE: rt_bar_nccalc(hwnd, wp, lp); return 0;
    case WM_NCPAINT: rt_bar_ncpaint(hwnd, wp); return 0;
    case WM_SIZE:
        if (!r->in_size) rt_rb_update(r);
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: case WM_PRINTCLIENT: {
        RtCcPaint p;
        if (rt_cc_paint_begin(hwnd, msg, wp, &p)) {
            rt_rb_paint(r, p.hdc, p.paint);
            rt_cc_paint_end(hwnd, &p);
        }
        return 0;
    }
    case WM_SYSCOLORCHANGE: rt_cc_invalidate(hwnd); return 0;
    case WM_STYLECHANGED: rt_rb_update(r); return 0;
    case WM_COMMAND: case WM_NOTIFY: case WM_DRAWITEM: case WM_MEASUREITEM:
        /* the bands' children talk to the rebar's parent */
        return (r->b.notify && rt_wnd(r->b.notify)) ? rt_msg_send(r->b.notify, msg, wp, lp, true) : 0;
    /* shortcut: bands are not moved or sized by dragging their grippers (no RBN_BEGINDRAG), add the
       mouse tracking when an app lets users rearrange its bands */

    /* ---- RB_* ---- */
    case 0x0401u: wide = false; /* fall through: RB_INSERTBANDA */
    case 0x040Au: return rt_rb_insert(r, (int)wp, (const uint8_t *)(uintptr_t)lp, wide); /* RB_INSERTBANDW */
    case 0x0402u: return rt_rb_delete(r, (int)wp); /* RB_DELETEBAND */
    case 0x040Cu: return (uint64_t)r->n; /* RB_GETBANDCOUNT */
    case 0x040Du: return (uint64_t)r->rows; /* RB_GETROWCOUNT */
    case 0x040Eu: { /* RB_GETROWHEIGHT */
        if ((int)wp < 0 || (int)wp >= r->n || r->band[wp].row < 0) return 0;
        return (uint64_t)(r->band[wp].rc.b - r->band[wp].rc.t);
    }
    case 0x041Bu: return (uint64_t)r->height; /* RB_GETBARHEIGHT */
    case 0x0409u: /* RB_GETRECT */
        if ((int)wp < 0 || (int)wp >= r->n || !lp) return 0;
        rt_rect_write((void *)(uintptr_t)lp, r->band[wp].rc);
        return 1;
    case 0x0410u: { /* RB_IDTOINDEX */
        for (int i = 0; i < r->n; i++) if (r->band[i].id == (uint32_t)wp) return (uint64_t)i;
        return (uint64_t)-1;
    }
    case 0x0406u: wide = false; /* fall through: RB_SETBANDINFOA */
    case 0x040Bu: { /* RB_SETBANDINFOW */
        const uint8_t *bi = (const uint8_t *)(uintptr_t)lp;
        uint32_t sz = bi ? rt_cc_u32(bi, 0) : 0;
        if ((int)wp < 0 || (int)wp >= r->n || sz < 76) return 0;
        bool was_hidden = !rt_rb_visible(&r->band[wp]);
        rt_rb_apply(r, &r->band[wp], bi, sz, wide);
        /* a band shown again shows its child, as RB_SHOWBAND does */
        RtWnd *cw = was_hidden && rt_rb_visible(&r->band[wp]) ? rt_wnd(r->band[wp].child) : NULL;
        if (cw && cw->parent == hwnd) rt_wnd_show(cw, 4);
        if ((r = rt_rb_get(hwnd))) rt_rb_update(r);
        return 1;
    }
    case 0x0405u: case 0x041Du: wide = false; /* fall through: RB_GETBANDINFO (pre-IE4), RB_GETBANDINFOA */
    case 0x041Cu: { /* RB_GETBANDINFOW */
        uint8_t *bi = (uint8_t *)(uintptr_t)lp;
        uint32_t sz = bi ? rt_cc_u32(bi, 0) : 0;
        if ((int)wp < 0 || (int)wp >= r->n || sz < 76) return 0;
        rt_rb_fill_info(&r->band[wp], bi, sz, wide);
        return 1;
    }
    case 0x0423u: { /* RB_SHOWBAND */
        if ((int)wp < 0 || (int)wp >= r->n) return 0;
        if (lp) r->band[wp].style &= ~RT_RBBS_HIDDEN; else r->band[wp].style |= RT_RBBS_HIDDEN;
        RtWnd *cw = lp ? rt_wnd(r->band[wp].child) : NULL;
        if (cw && cw->parent == hwnd) rt_wnd_show(cw, 4);
        if ((r = rt_rb_get(hwnd))) rt_rb_update(r);
        return 1;
    }
    case 0x041Fu: case 0x041Eu: { /* RB_MAXIMIZEBAND, RB_MINIMIZEBAND */
        if ((int)wp < 0 || (int)wp >= r->n || r->band[wp].row < 0) return 0;
        RtRbBand *bd = &r->band[wp];
        if (msg == 0x041Eu) bd->cx = bd->minw;
        else {
            /* the others in its row go to their minimum, and this band takes the rest (or its ideal width) */
            for (int i = 0; i < r->n; i++) if (i != (int)wp && r->band[i].row == bd->row) r->band[i].cx = r->band[i].minw;
            bd->cx = (lp && bd->cx_ideal > 0) ? bd->header + bd->cx_ideal + (bd->child ? RT_RB_POST_CHILD : 0) : 0x7FFF;
        }
        rt_rb_update(r);
        return 0;
    }
    case 0x0404u: { /* RB_SETBARINFO */
        const uint8_t *ri = (const uint8_t *)(uintptr_t)lp;
        if (!ri || rt_cc_u32(ri, 0) < 16) return 0;
        if (rt_cc_u32(ri, 4) & 1u) r->himl = rt_cc_u64(ri, 8); /* RBIM_IMAGELIST */
        rt_rb_update(r);
        return 1;
    }
    case 0x0403u: { /* RB_GETBARINFO */
        uint8_t *ri = (uint8_t *)(uintptr_t)lp;
        if (!ri || rt_cc_u32(ri, 0) < 16) return 0;
        if (rt_cc_u32(ri, 4) & 1u) rt_cc_set64(ri, 8, r->himl);
        return 1;
    }
    case 0x0408u: { /* RB_HITTEST */
        uint8_t *ht = (uint8_t *)(uintptr_t)lp;
        if (!ht) return (uint64_t)-1;
        int x = rt_cc_i32(ht, 0), y = rt_cc_i32(ht, 4);
        for (int i = 0; i < r->n; i++) {
            RtRbBand *bd = &r->band[i];
            if (!rt_rb_visible(bd) || !rt_rect_has(bd->rc, x, y)) continue;
            uint32_t f = RT_RBHT_CLIENT;
            if (rt_rb_gripper(r, bd) && x < bd->rc.l + RT_RB_GRIPPER_W) f = RT_RBHT_GRABBER;
            else if (x < bd->rc.l + bd->header) f = RT_RBHT_CAPTION;
            rt_cc_set32(ht, 8, f);
            rt_cc_set32(ht, 12, (uint32_t)i);
            return (uint64_t)i;
        }
        rt_cc_set32(ht, 8, RT_RBHT_NOWHERE);
        rt_cc_set32(ht, 12, (uint32_t)-1);
        return (uint64_t)-1;
    }
    case 0x0417u: { /* RB_SIZETORECT */
        /* shortcut: a rebar without CCS_NORESIZE keeps its parent's width and rows are not added or
           removed to fill the rectangle, add that when an app relies on RB_SIZETORECT */
        const uint8_t *rc = (const uint8_t *)(uintptr_t)lp;
        if (!rc) return 0;
        RtRect want = rt_rect_read(rc);
        int old_h = r->height, old_rows = r->rows;
        if (w->style & RT_CCS_NORESIZE) rt_wnd_set_pos(w, 0, 0, 0, want.r - want.l, want.b - want.t, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        else rt_rb_update(r);
        if (!(r = rt_rb_get(hwnd))) return 0;
        return r->height != old_h || r->rows != old_rows;
    }
    case 0x0413u: { uint32_t o = r->bk; r->bk = (uint32_t)lp; rt_wnd_invalidate(w, NULL, true, true); return o; } /* RB_SETBKCOLOR */
    case 0x0414u: return r->bk; /* RB_GETBKCOLOR */
    case 0x0415u: { uint32_t o = r->fg; r->fg = (uint32_t)lp; rt_wnd_invalidate(w, NULL, true, true); return o; } /* RB_SETTEXTCOLOR */
    case 0x0416u: return r->fg; /* RB_GETTEXTCOLOR */
    case 0x0407u: { uint64_t o = r->b.notify; r->b.notify = wp; return o; } /* RB_SETPARENT */
    case 0x0411u: return r->tooltips; /* RB_GETTOOLTIPS */
    case 0x0412u: r->tooltips = wp; return 0; /* RB_SETTOOLTIPS */
    default:
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    }
}

static void rt_cc_register_tool(void) {
    rt_cc_register((const uint16_t *)u"ToolbarWindow32", rt_tb_proc, rt_tb_proc_entry, CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW, RT_COLOR_BTNFACE + 1);
    rt_cc_register((const uint16_t *)u"ReBarWindow32", rt_rb_proc, rt_rb_proc_entry, CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW, RT_COLOR_BTNFACE + 1);
}
