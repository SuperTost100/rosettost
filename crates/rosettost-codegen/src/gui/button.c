/* ============================ BUTTON and STATIC ============================ */

#define BS_PUSHBUTTON 0x0u
#define BS_DEFPUSHBUTTON 0x1u
#define BS_CHECKBOX 0x2u
#define BS_AUTOCHECKBOX 0x3u
#define BS_RADIOBUTTON 0x4u
#define BS_3STATE 0x5u
#define BS_AUTO3STATE 0x6u
#define BS_GROUPBOX 0x7u
#define BS_USERBUTTON 0x8u
#define BS_AUTORADIOBUTTON 0x9u
#define BS_PUSHBOX 0xAu
#define BS_OWNERDRAW 0xBu
#define BS_SPLITBUTTON 0xCu
#define BS_DEFSPLITBUTTON 0xDu
#define BS_COMMANDLINK 0xEu
#define BS_TYPEMASK 0xFu
#define BS_LEFTTEXT 0x20u
#define BS_ICON 0x40u
#define BS_BITMAP 0x80u
#define BS_LEFT 0x100u
#define BS_RIGHT 0x200u
#define BS_CENTER 0x300u
#define BS_TOP 0x400u
#define BS_BOTTOM 0x800u
#define BS_VCENTER 0xC00u
#define BS_PUSHLIKE 0x1000u
#define BS_MULTILINE 0x2000u
#define BS_NOTIFY 0x4000u
#define BS_FLAT 0x8000u

#define BM_GETCHECK 0x00F0u
#define BM_SETCHECK 0x00F1u
#define BM_GETSTATE 0x00F2u
#define BM_SETSTATE 0x00F3u
#define BM_SETSTYLE 0x00F4u
#define BM_CLICK 0x00F5u
#define BM_GETIMAGE 0x00F6u
#define BM_SETIMAGE 0x00F7u
#define BM_SETDONTCLICK 0x00F8u
#define BST_CHECKED 0x1u
#define BST_INDETERMINATE 0x2u
#define BST_PUSHED 0x4u
#define BST_FOCUS 0x8u
#define BN_CLICKED 0
#define BN_PAINT 1
#define BN_HILITE 2
#define BN_UNHILITE 3
#define BN_DISABLE 4
#define BN_DOUBLECLICKED 5
#define BN_SETFOCUS 6
#define BN_KILLFOCUS 7
#define DLGC_WANTARROWS 0x0001u
#define DLGC_WANTTAB 0x0002u
#define DLGC_WANTALLKEYS 0x0004u
#define DLGC_WANTMESSAGE 0x0004u
#define DLGC_HASSETSEL 0x0008u
#define DLGC_DEFPUSHBUTTON 0x0010u
#define DLGC_UNDEFPUSHBUTTON 0x0020u
#define DLGC_RADIOBUTTON 0x0040u
#define DLGC_WANTCHARS 0x0080u
#define DLGC_STATIC 0x0100u
#define DLGC_BUTTON 0x2000u
/* ODT_*, ODA_*, ODS_* for WM_DRAWITEM */
#define ODT_MENU 1
#define ODT_LISTBOX 2
#define ODT_COMBOBOX 3
#define ODT_BUTTON 4
#define ODT_STATIC 5
#define ODA_DRAWENTIRE 1
#define ODA_SELECT 2
#define ODA_FOCUS 4
#define ODS_SELECTED 0x1u
#define ODS_GRAYED 0x2u
#define ODS_DISABLED 0x4u
#define ODS_CHECKED 0x8u
#define ODS_FOCUS 0x10u
#define ODS_DEFAULT 0x20u
#define ODS_COMBOBOXEDIT 0x1000u
#define ODS_NOACCEL 0x100u
#define ODS_NOFOCUSRECT 0x200u

typedef struct { uint32_t state; uint64_t image; uint32_t image_type; bool tracking; } RtButton;

/* Send WM_DRAWITEM for an owner-drawn control or item to its parent. DRAWITEMSTRUCT (64 bytes):
   CtlType 0, CtlID 4, itemID 8, itemAction 12, itemState 16, hwndItem 24, hDC 32, rcItem 40,
   itemData 56. */
static uint64_t rt_ctl_draw_item(RtWnd *w, uint32_t type, uint32_t item, uint32_t action, uint32_t state, uint64_t hdc, RtRect rc, uint64_t data) {
    if (!w || !rt_wnd_is_child(w)) return 0;
    uint8_t dis[64]; memset(dis, 0, sizeof(dis));
    uint32_t id = (uint32_t)w->id;
    memcpy(dis, &type, 4); memcpy(dis + 4, &id, 4); memcpy(dis + 8, &item, 4); memcpy(dis + 12, &action, 4);
    memcpy(dis + 16, &state, 4); memcpy(dis + 24, &w->hwnd, 8); memcpy(dis + 32, &hdc, 8);
    rt_rect_write(dis + 40, rc); memcpy(dis + 56, &data, 8);
    return rt_msg_send(w->parent, WM_DRAWITEM, id, (uint64_t)(uintptr_t)dis, true);
}

static bool rt_ui_hide_focus(RtWnd *w) {
    RtWnd *top = rt_wnd_top(w);
    return top && (top->ui_state & 1u);
}
static bool rt_ui_hide_accel(RtWnd *w) {
    RtWnd *top = rt_wnd_top(w);
    return top && (top->ui_state & 2u);
}

/* The text of a button or static with mnemonics, drawn in `r`. */
static void rt_ctl_draw_label(RtWnd *w, uint64_t hdc, RtRect r, uint32_t dt, bool disabled) {
    uint32_t fl = dt | (rt_ui_hide_accel(w) ? RT_DT_HIDEPREFIX : 0);
    rt_hdc_bk_mode(hdc, 1);
    if (disabled) {
        uint32_t o = rt_hdc_text_color(hdc, rt_sys_color(20));
        RtRect r1 = rt_rect_offset(r, 1, 1);
        rt_gdi_draw_text(hdc, w->text, -1, &r1, fl, 0);
        rt_hdc_text_color(hdc, rt_sys_color(16));
        rt_gdi_draw_text(hdc, w->text, -1, &r, fl, 0);
        rt_hdc_text_color(hdc, o);
    } else rt_gdi_draw_text(hdc, w->text, -1, &r, fl, 0);
}

static void rt_button_paint(RtWnd *w, uint64_t hdc) {
    RtButton *b = (RtButton *)w->ctl;
    uint32_t type = w->style & BS_TYPEMASK;
    RtRect r = rt_rect(0, 0, w->cr.r - w->cr.l, w->cr.b - w->cr.t);
    bool disabled = (w->style & WS_DISABLED) != 0;
    bool focus = (b->state & BST_FOCUS) && !rt_ui_hide_focus(w);
    bool pushed = (b->state & BST_PUSHED) != 0;
    uint64_t old_font = rt_gdi_select(hdc, rt_ctl_font(w));
    if (type == BS_OWNERDRAW) {
        uint32_t st = (pushed ? ODS_SELECTED : 0) | (disabled ? ODS_DISABLED : 0) | (focus ? ODS_FOCUS : 0);
        uint64_t br = rt_ctl_color(w, hdc, WM_CTLCOLORBTN);
        rt_gdi_fill_rect(hdc, r, br);
        rt_ctl_draw_item(w, ODT_BUTTON, 0, ODA_DRAWENTIRE, st, hdc, r, 0);
        rt_gdi_select(hdc, old_font);
        return;
    }
    bool push_like = type == BS_PUSHBUTTON || type == BS_DEFPUSHBUTTON || type == BS_PUSHBOX || type == BS_SPLITBUTTON ||
                     type == BS_DEFSPLITBUTTON || type == BS_COMMANDLINK || type == BS_USERBUTTON || (w->style & BS_PUSHLIKE);
    if (push_like) {
        bool checked = (w->style & BS_PUSHLIKE) && (b->state & (BST_CHECKED | BST_INDETERMINATE));
        rt_ctl_color(w, hdc, WM_CTLCOLORBTN);
        rt_hdc_fill_color(hdc, r, rt_sys_color(15));
        bool def = type == BS_DEFPUSHBUTTON || type == BS_DEFSPLITBUTTON;
        RtRect e = r;
        if (def) {
            rt_hdc_fill_color(hdc, rt_rect(e.l, e.t, e.r, e.t + 1), rt_sys_color(6));
            rt_hdc_fill_color(hdc, rt_rect(e.l, e.b - 1, e.r, e.b), rt_sys_color(6));
            rt_hdc_fill_color(hdc, rt_rect(e.l, e.t, e.l + 1, e.b), rt_sys_color(6));
            rt_hdc_fill_color(hdc, rt_rect(e.r - 1, e.t, e.r, e.b), rt_sys_color(6));
            e = rt_rect(e.l + 1, e.t + 1, e.r - 1, e.b - 1);
        }
        if (pushed || checked) {
            if (w->style & BS_FLAT) rt_draw_edge(hdc, &e, 0xAu, 0xFu | 0x4000u | 0x2000u);
            else {
                rt_hdc_fill_color(hdc, rt_rect(e.l, e.t, e.r, e.t + 1), rt_sys_color(16));
                rt_hdc_fill_color(hdc, rt_rect(e.l, e.b - 1, e.r, e.b), rt_sys_color(16));
                rt_hdc_fill_color(hdc, rt_rect(e.l, e.t, e.l + 1, e.b), rt_sys_color(16));
                rt_hdc_fill_color(hdc, rt_rect(e.r - 1, e.t, e.r, e.b), rt_sys_color(16));
                e = rt_rect(e.l + 1, e.t + 1, e.r - 1, e.b - 1);
                if (checked && !pushed) rt_hdc_fill_color(hdc, e, rt_sys_color(22));
            }
        } else {
            rt_draw_edge(hdc, &e, (w->style & BS_FLAT) ? 0x2u : 0x5u, 0xFu | 0x2000u | ((w->style & BS_FLAT) ? 0x4000u : 0));
        }
        RtRect tr = rt_rect(e.l + 2, e.t + 1, e.r - 2, e.b - 1);
        if (pushed) tr = rt_rect_offset(tr, 1, 1);
        uint32_t h = (w->style & BS_CENTER) == BS_LEFT ? 0 : (w->style & BS_CENTER) == BS_RIGHT ? RT_DT_RIGHT : RT_DT_CENTER;
        if (b->image && ((w->style & (BS_ICON | BS_BITMAP)) || b->image_type <= 1)) {
            /* image buttons: the image centered (icons go through DrawIconEx when resources provide it) */
            if (b->image_type == 0) {
                rt_gdi_lock();
                RtBitmap *bm = rt_bmp_get(b->image);
                int bw = bm ? bm->w : 0, bh = bm ? bm->h : 0;
                rt_gdi_unlock();
                if (bw && bh) {
                    uint64_t mdc = rt_gdi_create_compatible_dc(hdc);
                    uint64_t ob = rt_gdi_select(mdc, b->image);
                    rt_gdi_lock();
                    RtDC *d = rt_dc_get(hdc), *s = rt_dc_get(mdc);
                    int x = (tr.l + tr.r - bw) / 2, y = (tr.t + tr.b - bh) / 2;
                    if (d && s) rt_gdi_stretch_blt(d, rt_dc_lx(d, x), rt_dc_ly(d, y), bw, bh, s, 0, 0, bw, bh, 0x00CC0020u);
                    rt_gdi_unlock();
                    rt_gdi_select(mdc, ob);
                    rt_gdi_lock(); rt_dc_free(mdc); rt_gdi_unlock();
                }
            }
        }
        if (!(w->style & (BS_ICON | BS_BITMAP))) {
            uint32_t dt = h | ((w->style & BS_MULTILINE) ? RT_DT_WORDBREAK : (RT_DT_SINGLELINE | RT_DT_VCENTER));
            if (w->style & BS_MULTILINE) {
                RtRect calc = tr; rt_gdi_draw_text(hdc, w->text, -1, &calc, dt | RT_DT_CALCRECT, 0);
                int th = calc.b - calc.t;
                tr.t = (tr.t + tr.b - th) / 2; tr.b = tr.t + th;
            }
            rt_hdc_text_color(hdc, rt_sys_color(18));
            rt_ctl_draw_label(w, hdc, tr, dt, disabled);
        }
        if (focus) {
            RtRect fr = rt_rect(e.l + 2, e.t + 2, e.r - 2, e.b - 2);
            /* dotted focus rectangle */
            for (int x = fr.l; x < fr.r; x += 2) { rt_gdi_invert_rect(hdc, rt_rect(x, fr.t, x + 1, fr.t + 1)); rt_gdi_invert_rect(hdc, rt_rect(x, fr.b - 1, x + 1, fr.b)); }
            for (int y = fr.t + 2; y < fr.b - 1; y += 2) { rt_gdi_invert_rect(hdc, rt_rect(fr.l, y, fr.l + 1, y + 1)); rt_gdi_invert_rect(hdc, rt_rect(fr.r - 1, y, fr.r, y + 1)); }
        }
        rt_gdi_select(hdc, old_font);
        return;
    }
    if (type == BS_GROUPBOX) {
        uint64_t br = rt_ctl_color(w, hdc, WM_CTLCOLORSTATIC);
        (void)br;
        int fh = rt_hdc_font_height(hdc);
        int ty = fh / 2;
        RtRect fr = rt_rect(r.l, r.t + ty, r.r, r.b);
        rt_draw_edge(hdc, &fr, 0x6u, 0xFu); /* EDGE_ETCHED */
        if (w->text && w->text[0]) {
            RtRect calc = rt_rect(0, 0, 0, 0);
            rt_gdi_draw_text(hdc, w->text, -1, &calc, RT_DT_SINGLELINE | RT_DT_CALCRECT, 0);
            int tw = calc.r - calc.l;
            int x0 = (w->style & BS_CENTER) == BS_CENTER ? (r.r - tw) / 2 : (w->style & BS_CENTER) == BS_RIGHT ? r.r - tw - 8 : 8;
            RtRect tr = rt_rect(x0 - 2, r.t, x0 + tw + 2, r.t + fh);
            uint32_t bk = rt_hdc_bk_color(hdc, 0); rt_hdc_bk_color(hdc, bk);
            rt_hdc_fill_color(hdc, tr, bk);
            RtRect t2 = rt_rect(x0, r.t, x0 + tw + 1, r.t + fh);
            rt_ctl_draw_label(w, hdc, t2, RT_DT_SINGLELINE, disabled);
        }
        rt_gdi_select(hdc, old_font);
        return;
    }
    /* check boxes and radio buttons */
    uint64_t br = rt_ctl_color(w, hdc, WM_CTLCOLORSTATIC);
    rt_gdi_fill_rect(hdc, r, br);
    int box = 13;
    bool left_text = (w->style & BS_LEFTTEXT) != 0;
    int by = (w->style & BS_VCENTER) == BS_TOP ? r.t : (w->style & BS_VCENTER) == BS_BOTTOM ? r.b - box : (r.t + r.b - box) / 2;
    int bx = left_text ? r.r - box : r.l;
    RtRect bxr = rt_rect(bx, by, bx + box, by + box);
    bool radio = type == BS_RADIOBUTTON || type == BS_AUTORADIOBUTTON;
    uint32_t face = (pushed || disabled) ? rt_sys_color(15) : rt_sys_color(5);
    if (!radio) {
        RtRect e = bxr;
        rt_draw_edge(hdc, &e, 0xAu, 0xFu | 0x2000u);
        rt_hdc_fill_color(hdc, e, face);
        uint32_t mark = disabled ? rt_sys_color(17) : rt_sys_color(8);
        if (b->state & BST_CHECKED) {
            /* the check mark: seven columns three pixels tall, down then up */
            for (int i = 0; i < 7; i++) {
                int yy = e.t + (i < 3 ? 4 + i : 8 - i);
                rt_hdc_fill_color(hdc, rt_rect(e.l + 1 + i, yy, e.l + 2 + i, yy + 3), mark);
            }
        } else if (b->state & BST_INDETERMINATE) {
            rt_hdc_fill_color(hdc, rt_rect(e.l + 2, e.t + 2, e.r - 2, e.b - 2), rt_sys_color(16));
        }
    } else {
        /* a circle: sunken ring, face, and a dot when checked */
        static const char *ring[13] = {
            "....ssss.....", "..ss....ss...", ".s.ddddd..s..", ".sd.......h..", "s.d.......lh.", "s.d.......lh.",
            "s.d.......lh.", "s.d.......lh.", ".sd......lh..", ".s.lllllll.h.", "..hh.....hh..", "....hhhhh....", ".............",
        };
        for (int yy = 0; yy < 13; yy++) for (int xx = 0; xx < 13; xx++) {
            char ch = ring[yy][xx];
            uint32_t col;
            int dx = xx - 5, dy = yy - 5;
            bool inside = dx * dx + dy * dy <= 18;
            if (ch == 's') col = rt_sys_color(16); else if (ch == 'd') col = rt_sys_color(21); else if (ch == 'h') col = rt_sys_color(20); else if (ch == 'l') col = rt_sys_color(22);
            else if (inside) col = face; else continue;
            rt_hdc_fill_color(hdc, rt_rect(bx + xx, by + yy, bx + xx + 1, by + yy + 1), col);
        }
        if (b->state & BST_CHECKED) {
            uint32_t mark = disabled ? rt_sys_color(17) : rt_sys_color(8);
            rt_hdc_fill_color(hdc, rt_rect(bx + 4, by + 3, bx + 7, by + 8), mark);
            rt_hdc_fill_color(hdc, rt_rect(bx + 3, by + 4, bx + 8, by + 7), mark);
        }
    }
    RtRect tr = left_text ? rt_rect(r.l, r.t, bx - 4, r.b) : rt_rect(bx + box + 4, r.t, r.r, r.b);
    uint32_t dt = ((w->style & BS_CENTER) == BS_CENTER ? RT_DT_CENTER : (w->style & BS_CENTER) == BS_RIGHT ? RT_DT_RIGHT : 0) |
                  ((w->style & BS_MULTILINE) ? RT_DT_WORDBREAK : (RT_DT_SINGLELINE | RT_DT_VCENTER));
    rt_ctl_draw_label(w, hdc, tr, dt, disabled);
    if (focus && w->text && w->text[0]) {
        RtRect calc = tr;
        rt_gdi_draw_text(hdc, w->text, -1, &calc, dt | RT_DT_CALCRECT, 0);
        int th = calc.b - calc.t;
        RtRect fr = rt_rect(tr.l - 1, (tr.t + tr.b - th) / 2 - 1, RT_MIN(tr.l + (calc.r - calc.l) + 1, tr.r), (tr.t + tr.b + th) / 2 + 1);
        for (int x = fr.l; x < fr.r; x += 2) { rt_gdi_invert_rect(hdc, rt_rect(x, fr.t, x + 1, fr.t + 1)); rt_gdi_invert_rect(hdc, rt_rect(x, fr.b - 1, x + 1, fr.b)); }
        for (int y = fr.t + 2; y < fr.b - 1; y += 2) { rt_gdi_invert_rect(hdc, rt_rect(fr.l, y, fr.l + 1, y + 1)); rt_gdi_invert_rect(hdc, rt_rect(fr.r - 1, y, fr.r, y + 1)); }
    }
    rt_gdi_select(hdc, old_font);
}

static bool rt_is_radio(RtWnd *w) { uint32_t t = w->style & BS_TYPEMASK; return t == BS_RADIOBUTTON || t == BS_AUTORADIOBUTTON; }
static int rt_dlg_controls(uint64_t hdlg, uint64_t *out, int max); /* dialog.c */
static uint64_t rt_button_proc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp);

/* A click: toggle auto buttons, then BN_CLICKED. */
static void rt_button_click(RtWnd *w) {
    uint64_t hwnd = w->hwnd;
    RtButton *b = (RtButton *)w->ctl;
    uint32_t type = w->style & BS_TYPEMASK;
    if (type == BS_AUTOCHECKBOX) { b->state ^= BST_CHECKED; rt_wnd_invalidate(w, NULL, false, false); }
    else if (type == BS_AUTO3STATE) {
        uint32_t c = b->state & 3u; c = c == 0 ? 1 : c == 1 ? 2 : 0;
        b->state = (b->state & ~3u) | c; rt_wnd_invalidate(w, NULL, false, false);
    } else if (type == BS_AUTORADIOBUTTON) {
        /* check this one and make it the group's tab stop; clear the other auto radio buttons of
           the group, disabled or hidden ones too, as BM_SETCHECK would */
        if (rt_wnd_is_child(w)) {
            uint64_t list[1024];
            int n = rt_dlg_controls(w->parent, list, 1024), at = -1;
            for (int i = 0; i < n; i++) if (list[i] == hwnd) at = i;
            if (at >= 0) {
                int start = at, end = at + 1;
                while (start > 0 && !(rt_wnd(list[start]) && (rt_wnd(list[start])->style & WS_GROUP))) start--;
                while (end < n && !(rt_wnd(list[end]) && (rt_wnd(list[end])->style & WS_GROUP))) end++;
                for (int i = start; i < end; i++) {
                    RtWnd *nw = i == at ? NULL : rt_wnd(list[i]);
                    /* a button by its class: other controls' style bits can match BS_AUTORADIOBUTTON */
                    if (!nw || rt_builtin_proc_fn(g_classes[nw->cls].proc) != rt_button_proc) continue;
                    if ((nw->style & BS_TYPEMASK) != BS_AUTORADIOBUTTON || !nw->ctl) continue;
                    RtButton *nb = (RtButton *)nw->ctl;
                    if (nb->state & BST_CHECKED) { nb->state &= ~BST_CHECKED; rt_wnd_invalidate(nw, NULL, false, false); }
                    nw->style &= ~WS_TABSTOP;
                }
            }
        }
        w = rt_wnd(hwnd);
        if (!w) return;
        b = (RtButton *)w->ctl;
        w->style |= WS_TABSTOP;
        if (!(b->state & BST_CHECKED)) { b->state |= BST_CHECKED; rt_wnd_invalidate(w, NULL, false, false); }
    }
    w = rt_wnd(hwnd);
    if (w) rt_ctl_notify(w, BN_CLICKED);
}

RT_BUILTIN_WNDPROC(rt_button_proc)
static uint64_t rt_button_proc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) return 0;
    RtButton *b = (RtButton *)w->ctl;
    if (!b && msg != WM_NCCREATE) return rt_def_window_proc(hwnd, msg, wp, lp, true);
    uint32_t type = w->style & BS_TYPEMASK;
    switch (msg) {
    case WM_NCCREATE:
        if (!w->ctl) { w->ctl = rt_gui_xalloc(sizeof(RtButton)); w->ctl_free = rt_gui_free; }
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    case WM_PAINT: {
        uint8_t ps[72];
        uint64_t hdc = wp ? wp : rt_wnd_begin_paint(hwnd, ps);
        if (hdc) { rt_button_paint(w, hdc); if (!wp) rt_wnd_end_paint(hwnd, ps); }
        return 0;
    }
    case WM_PRINTCLIENT: rt_button_paint(w, wp); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_GETDLGCODE: {
        if (type == BS_GROUPBOX) return DLGC_STATIC;
        if (rt_is_radio(w)) return DLGC_BUTTON | DLGC_RADIOBUTTON;
        if (type == BS_DEFPUSHBUTTON || type == BS_DEFSPLITBUTTON) return DLGC_BUTTON | DLGC_DEFPUSHBUTTON;
        if (type == BS_PUSHBUTTON || type == BS_SPLITBUTTON || type == BS_COMMANDLINK || type == BS_USERBUTTON || type == BS_OWNERDRAW) return DLGC_BUTTON | DLGC_UNDEFPUSHBUTTON;
        return DLGC_BUTTON;
    }
    case WM_SETFONT: w->font = wp; if (lp) rt_wnd_invalidate(w, NULL, true, false); return 0;
    case WM_GETFONT: return w->font;
    case WM_SETTEXT: { uint64_t r = rt_def_window_proc(hwnd, msg, wp, lp, true); rt_wnd_invalidate(w, NULL, true, false); return r; }
    case WM_ENABLE: rt_wnd_invalidate(w, NULL, true, false); return 0;
    case WM_SETFOCUS:
        b->state |= BST_FOCUS;
        rt_wnd_invalidate(w, NULL, false, false);
        if (w->style & BS_NOTIFY) rt_ctl_notify(w, BN_SETFOCUS);
        return 0;
    case WM_KILLFOCUS:
        b->state &= ~BST_FOCUS;
        if (b->state & BST_PUSHED) { b->state &= ~BST_PUSHED; b->tracking = false; if (g_capture == hwnd) rt_wnd_set_capture(0); }
        rt_wnd_invalidate(w, NULL, false, false);
        if (w->style & BS_NOTIFY) rt_ctl_notify(w, BN_KILLFOCUS);
        return 0;
    case WM_LBUTTONDBLCLK:
        if (rt_is_radio(w) || type == BS_OWNERDRAW || (w->style & BS_NOTIFY)) { rt_ctl_notify(w, BN_DOUBLECLICKED); if (type != BS_OWNERDRAW && !rt_is_radio(w)) return 0; }
        /* fall through: a double click is also a press */
    case WM_LBUTTONDOWN:
        if (type == BS_GROUPBOX) return 0;
        rt_wnd_set_focus(hwnd);
        w = rt_wnd(hwnd); if (!w) return 0;
        b = (RtButton *)w->ctl;
        b->state |= BST_PUSHED; b->tracking = true;
        rt_wnd_set_capture(hwnd);
        rt_wnd_invalidate(w, NULL, false, false);
        rt_wnd_update_now(hwnd, false);
        return 0;
    case WM_MOUSEMOVE:
        if (b->tracking) {
            bool in = rt_rect_has(rt_rect(0, 0, w->cr.r - w->cr.l, w->cr.b - w->cr.t), RT_GET_X_LPARAM(lp), RT_GET_Y_LPARAM(lp));
            bool was = (b->state & BST_PUSHED) != 0;
            if (in != was) { if (in) b->state |= BST_PUSHED; else b->state &= ~BST_PUSHED; rt_wnd_invalidate(w, NULL, false, false); }
        }
        return 0;
    case WM_LBUTTONUP:
        if (b->tracking) {
            bool in = rt_rect_has(rt_rect(0, 0, w->cr.r - w->cr.l, w->cr.b - w->cr.t), RT_GET_X_LPARAM(lp), RT_GET_Y_LPARAM(lp));
            b->tracking = false;
            b->state &= ~BST_PUSHED;
            if (g_capture == hwnd) rt_wnd_set_capture(0);
            rt_wnd_invalidate(w, NULL, false, false);
            if (in) rt_button_click(w);
        }
        return 0;
    case WM_CAPTURECHANGED:
        if (b->tracking && lp != hwnd) { b->tracking = false; b->state &= ~BST_PUSHED; rt_wnd_invalidate(w, NULL, false, false); }
        return 0;
    case WM_KEYDOWN:
        if (wp == 0x20 && type != BS_GROUPBOX) { /* VK_SPACE */
            if (!(b->state & BST_PUSHED)) { b->state |= BST_PUSHED; rt_wnd_invalidate(w, NULL, false, false); }
            return 0;
        }
        if (rt_is_radio(w) || type == BS_AUTOCHECKBOX || type == BS_CHECKBOX) break;
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    case WM_KEYUP:
        if (wp == 0x20 && (b->state & BST_PUSHED)) {
            b->state &= ~BST_PUSHED;
            rt_wnd_invalidate(w, NULL, false, false);
            rt_button_click(w);
            return 0;
        }
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    case BM_CLICK:
        /* as a click with the mouse: pressed, then released */
        if (!(w->style & WS_DISABLED)) {
            b->state |= BST_PUSHED; rt_wnd_invalidate(w, NULL, false, false);
            b->state &= ~BST_PUSHED;
            rt_button_click(w);
        }
        return 0;
    case BM_GETCHECK: return b->state & 3u;
    case BM_SETCHECK: {
        uint32_t c = (uint32_t)wp & 3u;
        if (type != BS_3STATE && type != BS_AUTO3STATE && c == BST_INDETERMINATE) c = BST_CHECKED;
        if (type == BS_PUSHBUTTON || type == BS_DEFPUSHBUTTON || type == BS_GROUPBOX || type == BS_OWNERDRAW) {
            if (!(w->style & BS_PUSHLIKE)) return 0;
        }
        if ((b->state & 3u) != c) { b->state = (b->state & ~3u) | c; rt_wnd_invalidate(w, NULL, false, false); }
        /* a checked radio button becomes the group's tab stop, as in dialogs */
        if (rt_is_radio(w)) { if (c) w->style |= WS_TABSTOP; else w->style &= ~WS_TABSTOP; }
        return 0;
    }
    case BM_GETSTATE: return b->state;
    case BM_SETSTATE: {
        bool p = wp != 0;
        if (p != ((b->state & BST_PUSHED) != 0)) { if (p) b->state |= BST_PUSHED; else b->state &= ~BST_PUSHED; rt_wnd_invalidate(w, NULL, false, false); }
        return 0;
    }
    case BM_SETSTYLE:
        w->style = (w->style & 0xFFFF0000u) | ((uint32_t)wp & 0xFFFFu);
        if (lp) rt_wnd_invalidate(w, NULL, true, false);
        return 0;
    case BM_GETIMAGE: return b->image;
    case BM_SETIMAGE: { uint64_t o = b->image; b->image = lp; b->image_type = (uint32_t)wp; rt_wnd_invalidate(w, NULL, true, false); return o; }
    case BM_SETDONTCLICK: return 0;
    case WM_NCHITTEST: if (type == BS_GROUPBOX) return (uint64_t)-1; /* HTTRANSPARENT */ return rt_def_window_proc(hwnd, msg, wp, lp, true);
    default: break;
    }
    return rt_def_window_proc(hwnd, msg, wp, lp, true);
}

/* ---- STATIC ---- */
#define SS_LEFT 0x0u
#define SS_CENTER 0x1u
#define SS_RIGHT 0x2u
#define SS_ICON 0x3u
#define SS_BLACKRECT 0x4u
#define SS_GRAYRECT 0x5u
#define SS_WHITERECT 0x6u
#define SS_BLACKFRAME 0x7u
#define SS_GRAYFRAME 0x8u
#define SS_WHITEFRAME 0x9u
#define SS_USERITEM 0xAu
#define SS_SIMPLE 0xBu
#define SS_LEFTNOWORDWRAP 0xCu
#define SS_OWNERDRAW 0xDu
#define SS_BITMAP 0xEu
#define SS_ENHMETAFILE 0xFu
#define SS_ETCHEDHORZ 0x10u
#define SS_ETCHEDVERT 0x11u
#define SS_ETCHEDFRAME 0x12u
#define SS_TYPEMASK 0x1Fu
#define SS_REALSIZECONTROL 0x40u
#define SS_NOPREFIX 0x80u
#define SS_NOTIFY 0x100u
#define SS_CENTERIMAGE 0x200u
#define SS_RIGHTJUST 0x400u
#define SS_REALSIZEIMAGE 0x800u
#define SS_SUNKEN 0x1000u
#define SS_EDITCONTROL 0x2000u
#define SS_ENDELLIPSIS 0x4000u
#define SS_PATHELLIPSIS 0x8000u
#define SS_WORDELLIPSIS 0xC000u
#define STM_SETICON 0x0170u
#define STM_GETICON 0x0171u
#define STM_SETIMAGE 0x0172u
#define STM_GETIMAGE 0x0173u

typedef struct { uint64_t image; uint32_t image_type; } RtStatic;

static uint64_t rt_load_icon_res(uint64_t hinst, const uint16_t *name, uint16_t id, bool cursor, int cx, int cy); /* resources */

static bool rt_draw_icon_ex(uint64_t hdc, int x, int y, uint64_t hicon, int cx, int cy); /* resources.c (or a stub) */

static void rt_static_paint(RtWnd *w, uint64_t hdc) {
    RtStatic *s = (RtStatic *)w->ctl;
    uint32_t type = w->style & SS_TYPEMASK;
    RtRect r = rt_rect(0, 0, w->cr.r - w->cr.l, w->cr.b - w->cr.t);
    bool disabled = (w->style & WS_DISABLED) != 0;
    uint64_t old_font = rt_gdi_select(hdc, rt_ctl_font(w));
    switch (type) {
    case SS_BLACKRECT: rt_hdc_fill_color(hdc, r, rt_sys_color(6)); break;
    case SS_GRAYRECT: rt_hdc_fill_color(hdc, r, rt_sys_color(16)); break;
    case SS_WHITERECT: rt_hdc_fill_color(hdc, r, rt_sys_color(20)); break;
    case SS_BLACKFRAME: case SS_GRAYFRAME: case SS_WHITEFRAME: {
        uint32_t col = rt_sys_color(type == SS_BLACKFRAME ? 6 : type == SS_GRAYFRAME ? 16 : 20);
        rt_hdc_fill_color(hdc, rt_rect(r.l, r.t, r.r, r.t + 1), col); rt_hdc_fill_color(hdc, rt_rect(r.l, r.b - 1, r.r, r.b), col);
        rt_hdc_fill_color(hdc, rt_rect(r.l, r.t, r.l + 1, r.b), col); rt_hdc_fill_color(hdc, rt_rect(r.r - 1, r.t, r.r, r.b), col);
        break;
    }
    case SS_ETCHEDHORZ: { RtRect e = rt_rect(r.l, r.t, r.r, r.t + 2); rt_draw_edge(hdc, &e, 0x6u, 0x2u | 0x8u); break; }
    case SS_ETCHEDVERT: { RtRect e = rt_rect(r.l, r.t, r.l + 2, r.b); rt_draw_edge(hdc, &e, 0x6u, 0x1u | 0x4u); break; }
    case SS_ETCHEDFRAME: { RtRect e = r; rt_draw_edge(hdc, &e, 0x6u, 0xFu); break; }
    case SS_OWNERDRAW: rt_ctl_draw_item(w, ODT_STATIC, 0, ODA_DRAWENTIRE, disabled ? ODS_DISABLED : 0, hdc, r, 0); break;
    case SS_ICON: case SS_BITMAP: {
        uint64_t br = rt_ctl_color(w, hdc, WM_CTLCOLORSTATIC);
        rt_gdi_fill_rect(hdc, r, br);
        if (!s->image) break;
        if (type == SS_ICON) {
            int sz = (w->style & SS_REALSIZEIMAGE) ? 32 : RT_MIN(r.r - r.l, r.b - r.t);
            if (sz <= 0) sz = 32;
            int x = (w->style & SS_CENTERIMAGE) ? (r.r - sz) / 2 : 0, y = (w->style & SS_CENTERIMAGE) ? (r.b - sz) / 2 : 0;
            rt_draw_icon_ex(hdc, x, y, s->image, sz, sz);
        } else {
            rt_gdi_lock();
            RtBitmap *bm = rt_bmp_get(s->image);
            int bw = bm ? bm->w : 0, bh = bm ? bm->h : 0;
            rt_gdi_unlock();
            if (bw && bh) {
                uint64_t mdc = rt_gdi_create_compatible_dc(hdc);
                uint64_t ob = rt_gdi_select(mdc, s->image);
                rt_gdi_lock();
                RtDC *d = rt_dc_get(hdc), *sd = rt_dc_get(mdc);
                int x = (w->style & SS_CENTERIMAGE) ? (r.r - bw) / 2 : 0, y = (w->style & SS_CENTERIMAGE) ? (r.b - bh) / 2 : 0;
                if (d && sd) rt_gdi_stretch_blt(d, rt_dc_lx(d, x), rt_dc_ly(d, y), bw, bh, sd, 0, 0, bw, bh, 0x00CC0020u);
                rt_gdi_unlock();
                rt_gdi_select(mdc, ob);
                rt_gdi_lock(); rt_dc_free(mdc); rt_gdi_unlock();
            }
        }
        break;
    }
    default: {
        uint64_t br = rt_ctl_color(w, hdc, WM_CTLCOLORSTATIC);
        rt_gdi_fill_rect(hdc, r, br);
        uint32_t dt = (w->style & SS_NOPREFIX) ? RT_DT_NOPREFIX : 0;
        if (type == SS_CENTER) dt |= RT_DT_CENTER | RT_DT_WORDBREAK;
        else if (type == SS_RIGHT) dt |= RT_DT_RIGHT | RT_DT_WORDBREAK;
        else if (type == SS_LEFT) dt |= RT_DT_WORDBREAK;
        else dt |= RT_DT_SINGLELINE;
        if (w->style & SS_CENTERIMAGE) dt |= RT_DT_SINGLELINE | RT_DT_VCENTER;
        if ((w->style & SS_WORDELLIPSIS) == SS_ENDELLIPSIS) dt |= RT_DT_END_ELLIPSIS | RT_DT_SINGLELINE;
        else if ((w->style & SS_WORDELLIPSIS) == SS_PATHELLIPSIS) dt |= RT_DT_PATH_ELLIPSIS | RT_DT_SINGLELINE;
        else if ((w->style & SS_WORDELLIPSIS) == SS_WORDELLIPSIS) dt |= RT_DT_WORD_ELLIPSIS | RT_DT_SINGLELINE;
        if (dt & RT_DT_SINGLELINE) dt &= ~RT_DT_WORDBREAK;
        rt_ctl_draw_label(w, hdc, r, dt | RT_DT_EXPANDTABS, disabled);
        break;
    }
    }
    if (w->style & SS_SUNKEN) { RtRect e = r; rt_draw_edge(hdc, &e, 0x2u, 0xFu); }
    rt_gdi_select(hdc, old_font);
}

RT_BUILTIN_WNDPROC(rt_static_proc)
static uint64_t rt_static_proc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) return 0;
    RtStatic *s = (RtStatic *)w->ctl;
    if (!s && msg != WM_NCCREATE) return rt_def_window_proc(hwnd, msg, wp, lp, true);
    uint32_t type = w->style & SS_TYPEMASK;
    switch (msg) {
    case WM_NCCREATE: {
        if (!w->ctl) { w->ctl = rt_gui_xalloc(sizeof(RtStatic)); w->ctl_free = rt_gui_free; }
        uint64_t r = rt_def_window_proc(hwnd, msg, wp, lp, true);
        s = (RtStatic *)w->ctl;
        /* SS_ICON / SS_BITMAP: the window text names the resource ("#id" or a name) */
        if ((type == SS_ICON || type == SS_BITMAP) && lp) {
            uint64_t name; memcpy(&name, (const uint8_t *)(uintptr_t)lp + 56, 8);
            uint64_t hinst; memcpy(&hinst, (const uint8_t *)(uintptr_t)lp + 8, 8);
            uint16_t id = 0;
            if (w->text && w->text[0] == 0xFFFF) id = w->text[1];
            else if (w->text && w->text[0] == '#') { for (const uint16_t *p = w->text + 1; *p >= '0' && *p <= '9'; p++) id = (uint16_t)(id * 10 + (*p - '0')); }
            if (type == SS_ICON && (id || (w->text && w->text[0]))) s->image = rt_load_icon_res(hinst, id ? NULL : w->text, id, false, 0, 0);
            (void)name;
        }
        return r;
    }
    case WM_PAINT: {
        uint8_t ps[72];
        uint64_t hdc = wp ? wp : rt_wnd_begin_paint(hwnd, ps);
        if (hdc) { rt_static_paint(w, hdc); if (!wp) rt_wnd_end_paint(hwnd, ps); }
        return 0;
    }
    case WM_PRINTCLIENT: rt_static_paint(w, wp); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_NCHITTEST: return (w->style & SS_NOTIFY) ? 1 : (uint64_t)-1; /* HTCLIENT / HTTRANSPARENT */
    case WM_LBUTTONDOWN: case WM_NCLBUTTONDOWN: if (w->style & SS_NOTIFY) rt_ctl_notify(w, 0); return 0;          /* STN_CLICKED */
    case WM_LBUTTONDBLCLK: case WM_NCLBUTTONDBLCLK: if (w->style & SS_NOTIFY) rt_ctl_notify(w, 1); return 0;      /* STN_DBLCLK */
    case WM_ENABLE: rt_wnd_invalidate(w, NULL, true, false); if (w->style & SS_NOTIFY) rt_ctl_notify(w, wp ? 2 : 3); return 0;
    case WM_GETDLGCODE: return DLGC_STATIC;
    case WM_SETFONT: w->font = wp; if (lp) rt_wnd_invalidate(w, NULL, true, false); return 0;
    case WM_GETFONT: return w->font;
    case WM_SETTEXT: {
        if (type == SS_ICON || type == SS_BITMAP) return 1;
        uint64_t r = rt_def_window_proc(hwnd, msg, wp, lp, true);
        rt_wnd_invalidate(w, NULL, true, false);
        return r;
    }
    case STM_SETICON: { uint64_t o = s->image; s->image = wp; s->image_type = 1; rt_wnd_invalidate(w, NULL, true, false); return o; }
    case STM_GETICON: return s->image_type == 1 ? s->image : 0;
    case STM_SETIMAGE: { uint64_t o = s->image; s->image = lp; s->image_type = (uint32_t)wp; rt_wnd_invalidate(w, NULL, true, false); return o; }
    case STM_GETIMAGE: return s->image_type == (uint32_t)wp ? s->image : 0;
    default: break;
    }
    return rt_def_window_proc(hwnd, msg, wp, lp, true);
}
