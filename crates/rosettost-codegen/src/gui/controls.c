/* ============================ Standard controls: shared parts and scroll bars ============================
   The standard control classes (BUTTON, STATIC, EDIT, LISTBOX, COMBOBOX, ComboLBox, SCROLLBAR
   and the dialog class #32770) are built-in window procedures that draw with GDI the classic
   Windows way and talk to their parents with the documented WM_COMMAND, WM_CTLCOLOR*,
   WM_DRAWITEM and WM_xSCROLL messages, so subclassing and owner drawing work as on Windows. */

#define RT_GUI_HAVE_CONTROLS 1

static bool rt_draw_edge(uint64_t hdc, RtRect *rc, uint32_t edge, uint32_t flags); /* api.c */
static bool rt_gdi_invert_rect(uint64_t hdc, RtRect r);                            /* api.c */
static uint64_t rt_dlg_item(uint64_t hdlg, int id);                               /* api.c */
static bool rt_adjust_window_rect(uint8_t *rc, uint32_t style, bool menu, uint32_t ex); /* api.c */

/* ---- small GDI helpers on HDCs ---- */
static uint32_t rt_hdc_text_color(uint64_t hdc, uint32_t cr) {
    rt_gdi_lock(); RtDC *dc = rt_dc_get(hdc); uint32_t o = 0; if (dc) { o = dc->st.text_color; dc->st.text_color = cr & 0xFFFFFFu; } rt_gdi_unlock(); return o;
}
static uint32_t rt_hdc_bk_color(uint64_t hdc, uint32_t cr) {
    rt_gdi_lock(); RtDC *dc = rt_dc_get(hdc); uint32_t o = 0; if (dc) { o = dc->st.bk_color; dc->st.bk_color = cr & 0xFFFFFFu; } rt_gdi_unlock(); return o;
}
static int rt_hdc_bk_mode(uint64_t hdc, int m) {
    rt_gdi_lock(); RtDC *dc = rt_dc_get(hdc); int o = 0; if (dc) { o = dc->st.bk_mode; dc->st.bk_mode = m; } rt_gdi_unlock(); return o;
}
static int rt_hdc_font_height(uint64_t hdc) {
    rt_gdi_lock(); RtDC *dc = rt_dc_get(hdc); RtFontObj *f = dc ? rt_dc_font(dc) : NULL; int h = f ? f->height : 16; rt_gdi_unlock(); return h;
}
static int rt_hdc_text_width(uint64_t hdc, const uint16_t *s, int n) {
    int32_t cx = 0, cy = 0;
    rt_gdi_text_extent(hdc, s, n, &cx, &cy);
    return cx;
}
static void rt_hdc_line(uint64_t hdc, int x0, int y0, int x1, int y1, uint32_t cr) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(hdc);
    if (dc) {
        RtPenInfo pen; memset(&pen, 0, sizeof(pen));
        pen.cosmetic = true; pen.width_px = dc->surf ? dc->surf->scale : 1; pen.width_log = 1; pen.color = rt_cr_to_px(cr);
        int phase = 0;
        rt_draw_cosmetic_line(dc, rt_dc_lx(dc, x0), rt_dc_ly(dc, y0), rt_dc_lx(dc, x1), rt_dc_ly(dc, y1), &pen, &phase, false);
    }
    rt_gdi_unlock();
}
static void rt_hdc_fill_color(uint64_t hdc, RtRect r, uint32_t cr) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(hdc);
    if (dc) rt_fill_px_color(dc, rt_dc_dev_to_px(dc, rt_rect(rt_dc_lx(dc, r.l), rt_dc_ly(dc, r.t), rt_dc_lx(dc, r.r), rt_dc_ly(dc, r.b))), rt_cr_to_px(cr), 13);
    rt_gdi_unlock();
}

/* The font a control draws with: its WM_SETFONT font, else SYSTEM_FONT. */
static uint64_t rt_ctl_font(RtWnd *w) {
    if (w && w->font) {
        rt_gdi_lock(); bool ok = rt_gdi_get(w->font, RT_GO_FONT) != NULL; rt_gdi_unlock();
        if (ok) return w->font;
    }
    return rt_gdi_stock(13);
}
static int rt_font_handle_height(uint64_t hfont) {
    rt_gdi_lock();
    RtGdiObj *o = rt_gdi_get(hfont, RT_GO_FONT);
    int h = (o && o->font) ? o->font->height : 16;
    rt_gdi_unlock();
    return h;
}

/* WM_COMMAND notification to the parent. */
static void rt_ctl_notify(RtWnd *w, uint16_t code) {
    if (!w || !rt_wnd_is_child(w)) return;
    rt_msg_send(w->parent, WM_COMMAND, RT_MAKELONG((uint16_t)w->id, code), w->hwnd, true);
}

/* WM_CTLCOLOR* from the parent: the brush to erase with; the DC gets the colors. */
static uint64_t rt_ctl_color(RtWnd *w, uint64_t hdc, uint32_t msg) {
    uint64_t br = 0;
    if (w && rt_wnd_is_child(w)) br = rt_msg_send(w->parent, msg, hdc, w->hwnd, true);
    if (!br) br = rt_def_ctlcolor(msg, hdc);
    return br;
}

/* DefWindowProc's WM_CTLCOLOR*: window colors for edits and list boxes, button face for the
   rest. */
static uint64_t rt_def_ctlcolor(uint32_t msg, uint64_t hdc) {
    bool window = msg == WM_CTLCOLOREDIT || msg == WM_CTLCOLORLISTBOX;
    rt_hdc_text_color(hdc, rt_sys_color(8));
    rt_hdc_bk_color(hdc, rt_sys_color(window ? 5 : 15));
    if (msg == WM_CTLCOLORSCROLLBAR) { rt_hdc_bk_color(hdc, 0xFFFFFFu); return rt_gui_sys_color_brush(0); }
    return rt_gui_sys_color_brush(window ? 5 : 15);
}

/* ---- scroll bars ----
   A window with WS_HSCROLL or WS_VSCROLL draws its bars in its non-client area (WM_NCPAINT's
   default) and tracks them in DefWindowProc's WM_NCLBUTTONDOWN, sending WM_HSCROLL/WM_VSCROLL to
   itself. The SCROLLBAR class draws the same bar as its client area and notifies its parent. */
#define SB_HORZ 0
#define SB_VERT 1
#define SB_CTL 2
#define SB_BOTH 3
#define SIF_RANGE 0x1u
#define SIF_PAGE 0x2u
#define SIF_POS 0x4u
#define SIF_DISABLENOSCROLL 0x8u
#define SIF_TRACKPOS 0x10u
#define RT_SB_W 17

typedef struct { RtScroll s; bool vert; int hot; int pressed; } RtScrollCtl;
/* The scroll bar's ctl_free, which also marks a window whose ctl is an RtScrollCtl (a
   superclassed SCROLLBAR included). */
static void rt_scrollctl_free(void *p) { free(p); }

static RtScroll *rt_scroll_of(RtWnd *w, int bar) {
    if (!w) return NULL;
    if (bar == SB_CTL) {
        /* only the built-in scroll bar keeps its state here; other controls' state is their own */
        if (w->ctl_free != rt_scrollctl_free) return NULL;
        RtScrollCtl *sc = (RtScrollCtl *)w->ctl;
        return sc ? &sc->s : NULL;
    }
    if (bar != SB_HORZ && bar != SB_VERT) return NULL;
    return &w->sb[bar];
}
static int rt_scroll_max_pos(const RtScroll *s) { return s->max - RT_MAX(s->page - 1, 0); }

/* Bar geometry inside rectangle `r` (window coordinates): arrows, track, thumb. */
typedef struct { RtRect up, down, track, thumb; bool vert; bool has_thumb; } RtSbGeom;
static RtSbGeom rt_sb_geom(RtRect r, bool vert, const RtScroll *s) {
    RtSbGeom g; memset(&g, 0, sizeof(g));
    g.vert = vert;
    int len = vert ? r.b - r.t : r.r - r.l, th = vert ? r.r - r.l : r.b - r.t;
    int arrow = RT_MIN(th, len / 2);
    if (vert) { g.up = rt_rect(r.l, r.t, r.r, r.t + arrow); g.down = rt_rect(r.l, r.b - arrow, r.r, r.b); g.track = rt_rect(r.l, r.t + arrow, r.r, r.b - arrow); }
    else { g.up = rt_rect(r.l, r.t, r.l + arrow, r.b); g.down = rt_rect(r.r - arrow, r.t, r.r, r.b); g.track = rt_rect(r.l + arrow, r.t, r.r - arrow, r.b); }
    int tl = vert ? g.track.b - g.track.t : g.track.r - g.track.l;
    int range = s->max - s->min + 1;
    if (range <= 0 || tl < 8 || s->disabled || (s->page && s->page >= range)) return g;
    int tsz = s->page ? (int)((int64_t)tl * s->page / range) : th;
    tsz = RT_MAX(tsz, RT_MIN(8, tl));
    if (tsz > tl) tsz = tl;
    int span = rt_scroll_max_pos(s) - s->min;
    int off = span > 0 ? (int)((int64_t)(tl - tsz) * (s->pos - s->min) / span) : 0;
    off = RT_MAX(0, RT_MIN(off, tl - tsz));
    if (vert) g.thumb = rt_rect(r.l, g.track.t + off, r.r, g.track.t + off + tsz);
    else g.thumb = rt_rect(g.track.l + off, r.t, g.track.l + off + tsz, r.b);
    g.has_thumb = true;
    return g;
}
static void rt_sb_draw_arrow(uint64_t hdc, RtRect r, int dir, bool enabled, bool pressed) {
    rt_hdc_fill_color(hdc, r, pressed ? 0xC4C4C4u : rt_sys_color(15));
    if (!pressed) { RtRect e = r; rt_draw_edge(hdc, &e, 0x5u, 0xFu); }
    else { RtRect e = r; rt_draw_edge(hdc, &e, 0xAu, 0xFu | 0x4000u); }
    /* a small triangle; dir 0 up, 1 down, 2 left, 3 right */
    int cx = (r.l + r.r) / 2 + (pressed ? 1 : 0), cy = (r.t + r.b) / 2 + (pressed ? 1 : 0);
    uint32_t col = enabled ? 0x000000u : rt_sys_color(17);
    for (int i = 0; i < 4; i++) {
        switch (dir) {
        case 0: rt_hdc_fill_color(hdc, rt_rect(cx - i, cy - 2 + i, cx + i + 1, cy - 1 + i), col); break;
        case 1: rt_hdc_fill_color(hdc, rt_rect(cx - 3 + i, cy - 1 + i, cx + 4 - i, cy + i), col); break;
        case 2: rt_hdc_fill_color(hdc, rt_rect(cx - 2 + i, cy - i, cx - 1 + i, cy + i + 1), col); break;
        default: rt_hdc_fill_color(hdc, rt_rect(cx - 1 + i, cy - 3 + i, cx + i, cy + 4 - i), col); break;
        }
    }
}
static void rt_sb_draw(uint64_t hdc, RtRect r, bool vert, const RtScroll *s, int pressed) {
    RtSbGeom g = rt_sb_geom(r, vert, s);
    bool en = !s->disabled && s->max > s->min && !(s->page && s->page > s->max - s->min);
    rt_sb_draw_arrow(hdc, g.up, vert ? 0 : 2, en && !(s->arrows_disabled & 1u), pressed == 1);
    rt_sb_draw_arrow(hdc, g.down, vert ? 1 : 3, en && !(s->arrows_disabled & 2u), pressed == 2);
    /* track: the classic checker of button face and highlight */
    rt_hdc_fill_color(hdc, g.track, 0xE6E6E6u);
    if (pressed == 3 || pressed == 4) {
        RtRect half = g.track;
        if (g.has_thumb) { if (vert) { if (pressed == 3) half.b = g.thumb.t; else half.t = g.thumb.b; } else { if (pressed == 3) half.r = g.thumb.l; else half.l = g.thumb.r; } }
        rt_hdc_fill_color(hdc, half, 0x808080u);
    }
    if (g.has_thumb && en) {
        rt_hdc_fill_color(hdc, g.thumb, rt_sys_color(15));
        RtRect e = g.thumb; rt_draw_edge(hdc, &e, 0x5u, 0xFu);
    }
}

/* The scroll bar rectangles of a window, in window coordinates. */
static bool rt_wnd_sb_rect(RtWnd *w, int bar, RtRect *out) {
    if (bar == SB_VERT && !(w->style & WS_VSCROLL)) return false;
    if (bar == SB_HORZ && !(w->style & WS_HSCROLL)) return false;
    /* client rectangle in window coordinates */
    int cl = w->cr.l - w->wr.l, ct = w->cr.t - w->wr.t, cr = cl + (w->cr.r - w->cr.l), cb = ct + (w->cr.b - w->cr.t);
    if (bar == SB_VERT) *out = rt_rect(cr, ct, cr + RT_SB_W, cb);
    else *out = rt_rect(cl, cb, cr, cb + RT_SB_W);
    return true;
}

/* ---- the title bar and sizing border of a child window (geometry and hit codes: wnd.c) ---- */
static bool rt_dfc_caption(uint64_t hdc, RtRect r, uint32_t st); /* user2.c */

/* The system command of a title-bar button (HTCLOSE, HTMAXBUTTON, HTMINBUTTON), or 0 while
   that button is disabled. */
static uint32_t rt_child_caption_cmd(RtWnd *w, int hit) {
    switch (hit) {
    case 20: return rt_sysmenu_item_enabled(w->hwnd, 0xF060u) ? 0xF060u : 0;             /* SC_CLOSE */
    case 9: return !(w->style & WS_MAXIMIZEBOX) ? 0 : w->maximized ? 0xF120u : 0xF030u; /* SC_RESTORE, SC_MAXIMIZE */
    case 8: return !(w->style & WS_MINIMIZEBOX) ? 0 : w->minimized ? 0xF120u : 0xF020u; /* SC_RESTORE, SC_MINIMIZE */
    default: return 0;
    }
}
/* Paint the bar into `hdc`, a window DC of `w`, with the button whose hit code is `pushed`
   drawn pressed: COLOR_ACTIVECAPTION and COLOR_CAPTIONTEXT while WM_NCACTIVATE said active,
   COLOR_INACTIVECAPTION and COLOR_INACTIVECAPTIONTEXT otherwise. */
static void rt_child_caption_paint(RtWnd *w, uint64_t hdc, int pushed) {
    RtCaption g;
    if (!rt_wnd_caption_geom(w, &g)) return;
    bool on = w->nc_active;
    rt_hdc_fill_color(hdc, g.bar, rt_sys_color(on ? 2 : 3));
    if (w->text && w->text[0] && !rt_rect_empty(g.text)) {
        uint64_t font = rt_gdi_select(hdc, rt_gdi_stock(17)); /* DEFAULT_GUI_FONT */
        int mode = rt_hdc_bk_mode(hdc, 1);                     /* TRANSPARENT */
        uint32_t col = rt_hdc_text_color(hdc, rt_sys_color(on ? 9 : 19));
        RtRect tr = g.text;
        rt_gdi_draw_text(hdc, w->text, -1, &tr, RT_DT_SINGLELINE | RT_DT_VCENTER | RT_DT_NOPREFIX | RT_DT_END_ELLIPSIS, 0);
        rt_hdc_text_color(hdc, col);
        rt_hdc_bk_mode(hdc, mode);
        if (font) rt_gdi_select(hdc, font);
    }
    /* DFC_CAPTION glyphs: DFCS_CAPTIONCLOSE 0, MIN 1, MAX 2, RESTORE 3; DFCS_INACTIVE 0x100, DFCS_PUSHED 0x200 */
    struct { bool shown; RtRect r; int hit; uint32_t glyph; } b[3] = {
        { g.has_close, g.close, 20, 0 },
        { g.has_boxes, g.max, 9, w->maximized ? 3u : 2u },
        { g.has_boxes, g.min, 8, w->minimized ? 3u : 1u },
    };
    for (int i = 0; i < 3; i++) {
        if (!b[i].shown) continue;
        uint32_t st = b[i].glyph | (rt_child_caption_cmd(w, b[i].hit) ? 0 : 0x100u) | (pushed == b[i].hit ? 0x200u : 0);
        rt_dfc_caption(hdc, b[i].r, st);
    }
}
static void rt_child_caption_redraw(uint64_t hwnd, int pushed) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w || !rt_wnd_visible(w)) return;
    uint64_t hdc = rt_wnd_get_dc(hwnd, true, NULL, false);
    if (!hdc) return;
    rt_child_caption_paint(w, hdc, pushed);
    rt_wnd_release_dc(hwnd, hdc);
}

/* The next mouse message, or key-down, of a modal non-client loop on `hwnd`, which holds the
   capture: its message, wParam and the screen point the cursor was at when it was posted.
   Other messages are dispatched, as in Windows' move and size loop, so a key-up or a posted
   message can't keep the loop from waiting for input. False once the window or its capture
   is gone, and on WM_QUIT, which goes back on the queue for the outer message loop. */
static bool rt_nc_loop_next(uint64_t hwnd, uint32_t *msg, uint64_t *wp, int *x, int *y) {
    RtQueue *q = rt_myq();
    for (;;) {
        if (!rt_wnd(hwnd) || g_capture != hwnd) return false;
        uint8_t m[48];
        if (!rt_peek_once(q, m, 0, 0, 0, RT_PM_REMOVE)) { rt_queue_wait(q, UINT64_MAX, 0, 0, 0); continue; }
        memcpy(msg, m + 8, 4); memcpy(wp, m + 16, 8);
        if (*msg == WM_QUIT) {
            pthread_mutex_lock(&g_q_mu); q->quit = true; q->quit_code = (int)*wp; pthread_mutex_unlock(&g_q_mu);
            return false;
        }
        rt_input_key_update(*msg, *wp);
        bool mouse = (*msg >= WM_MOUSEMOVE && *msg <= WM_MBUTTONDBLCLK) || (*msg >= WM_NCMOUSEMOVE && *msg <= 0x00A9u);
        if (!mouse && *msg != WM_KEYDOWN) { rt_translate_message(m); rt_dispatch_message(m, true); continue; }
        /* a message another thread sent, delivered by the peek, may have closed the window */
        if (!rt_wnd(hwnd) || g_capture != hwnd) return false;
        int32_t px, py;
        memcpy(&px, m + 36, 4); memcpy(&py, m + 40, 4);
        *x = px; *y = py;
        return true;
    }
}
static void rt_nc_loop_release(uint64_t hwnd, uint64_t old_capture) {
    if (g_capture == hwnd) rt_wnd_set_capture(old_capture && rt_wnd(old_capture) ? old_capture : 0);
}

/* SC_MOVE and SC_SIZE on a child window (DefWindowProc's WM_SYSCOMMAND): the window follows the
   mouse until the left button goes up, and Escape puts it back. `how` is 0 to move, otherwise
   the WMSZ_* edge (1 left, 2 right, 3 top, 4 top left, 5 top right, 6 bottom, 7 bottom left,
   8 bottom right); (x0, y0) is the screen point the drag starts from. The size stays within
   WM_GETMINMAXINFO's tracking sizes.
   shortcut: no WM_MOVING or WM_SIZING; send them when an app adjusts its documents' rectangles
   while they are dragged. */
static void rt_child_frame_track(RtWnd *w, int how, int x0, int y0) {
    uint64_t hwnd = w->hwnd, old_capture = g_capture;
    RtRect start = w->wr;
    /* MINMAXINFO: ptMinTrackSize at 24, ptMaxTrackSize at 32 (SM_CXMINTRACK ... SM_CYMAXTRACK) */
    int32_t mmi[10] = { 0, 0, 0, 0, 0, 0, rt_sys_metric(34), rt_sys_metric(35), rt_sys_metric(59), rt_sys_metric(60) };
    if (how) {
        rt_msg_send(hwnd, WM_GETMINMAXINFO, 0, (uint64_t)(uintptr_t)mmi, true);
        if (!rt_wnd(hwnd)) return;
    }
    rt_msg_send(hwnd, WM_ENTERSIZEMOVE, 0, 0, true);
    if (!rt_wnd(hwnd)) return;
    rt_wnd_set_capture(hwnd);
    bool left = how == 1 || how == 4 || how == 7, right = how == 2 || how == 5 || how == 8;
    bool top = how >= 3 && how <= 5, bottom = how >= 6;
    uint32_t msg; uint64_t wp; int x, y;
    RtRect r = start;
    while (rt_nc_loop_next(hwnd, &msg, &wp, &x, &y)) {
        if (msg == WM_KEYDOWN) {
            if (wp != 0x1Bu) continue; /* VK_ESCAPE */
            r = start;
        } else if (msg == WM_MOUSEMOVE || msg == WM_NCMOUSEMOVE || msg == WM_LBUTTONUP || msg == WM_NCLBUTTONUP) {
            int dx = x - x0, dy = y - y0;
            r = start;
            if (!how) r = rt_rect_offset(start, dx, dy);
            if (left) r.l += dx;
            if (right) r.r += dx;
            if (top) r.t += dy;
            if (bottom) r.b += dy;
            if (how) {
                int cw = RT_MAX(mmi[6], RT_MIN(r.r - r.l, mmi[8])), ch = RT_MAX(mmi[7], RT_MIN(r.b - r.t, mmi[9]));
                if (left) r.l = r.r - cw; else r.r = r.l + cw;
                if (top) r.t = r.b - ch; else r.b = r.t + ch;
            }
        } else continue;
        RtWnd *cw = rt_wnd(hwnd);
        if (cw && (r.l != cw->wr.l || r.t != cw->wr.t || r.r != cw->wr.r || r.b != cw->wr.b))
            rt_wnd_set_pos(cw, 0, r.l, r.t, r.r - r.l, r.b - r.t, SWP_NOZORDER | SWP_NOACTIVATE);
        if (msg == WM_KEYDOWN || msg == WM_LBUTTONUP || msg == WM_NCLBUTTONUP) break;
    }
    rt_nc_loop_release(hwnd, old_capture);
    if (rt_wnd(hwnd)) rt_msg_send(hwnd, WM_EXITSIZEMOVE, 0, 0, true);
}

/* A title-bar button pressed: drawn pressed while the mouse is over it, until the left button
   goes up. True when it went up over the button. */
static bool rt_child_button_track(RtWnd *w, int hit) {
    uint64_t hwnd = w->hwnd, old_capture = g_capture;
    rt_wnd_set_capture(hwnd);
    bool over = true, up = false;
    rt_child_caption_redraw(hwnd, hit);
    uint32_t msg; uint64_t wp; int x, y;
    while (rt_nc_loop_next(hwnd, &msg, &wp, &x, &y)) {
        if (msg == WM_KEYDOWN) { if (wp == 0x1Bu) { over = false; break; } continue; }
        RtWnd *cw = rt_wnd(hwnd);
        int sx = 0, sy = 0;
        rt_wnd_client_to_screen(cw, &sx, &sy);
        bool now = rt_wnd_child_nc_hit(cw, x - sx + (cw->cr.l - cw->wr.l), y - sy + (cw->cr.t - cw->wr.t)) == hit;
        if (now != over) { over = now; rt_child_caption_redraw(hwnd, over ? hit : 0); }
        if (msg == WM_LBUTTONUP || msg == WM_NCLBUTTONUP) { up = true; break; }
    }
    rt_nc_loop_release(hwnd, old_capture);
    rt_child_caption_redraw(hwnd, 0);
    return up && over && rt_wnd(hwnd);
}

/* DefWindowProc's WM_NCLBUTTONDOWN and WM_NCLBUTTONDBLCLK on a child's title bar or sizing
   border. A press brings the window to the top and activates it (WM_CHILDACTIVATE, which an
   MDI document acts on); then the caption drags it, a border sizes it and a button sends its
   command when released over it, all as WM_SYSCOMMAND. A double click on the caption
   maximizes, or restores a maximized or minimized window. False for other hit codes. */
static bool rt_child_nc_mouse(RtWnd *w, uint32_t msg, int hit, uint64_t lp) {
    uint64_t hwnd = w->hwnd;
    bool caption = hit == 2 || hit == 8 || hit == 9 || hit == 20, border = hit >= 10 && hit <= 17;
    if (!caption && !border) return false;
    rt_wnd_set_pos(w, 0, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE); /* HWND_TOP */
    if (!(w = rt_wnd(hwnd))) return true;
    if (msg == WM_NCLBUTTONDBLCLK) {
        if (hit == 2 && (w->style & WS_MAXIMIZEBOX)) rt_msg_send(hwnd, WM_SYSCOMMAND, (w->maximized || w->minimized) ? 0xF120u : 0xF030u, lp, true);
        return true;
    }
    if (hit == 2) rt_msg_send(hwnd, WM_SYSCOMMAND, 0xF012u, lp, true);                    /* SC_MOVE | HTCAPTION */
    else if (border) rt_msg_send(hwnd, WM_SYSCOMMAND, 0xF000u + (uint32_t)(hit - 9), lp, true); /* SC_SIZE | WMSZ_* */
    else {
        uint32_t cmd = rt_child_caption_cmd(w, hit);
        if (cmd && rt_child_button_track(w, hit)) rt_msg_send(hwnd, WM_SYSCOMMAND, cmd, lp, true);
    }
    return true;
}

static void rt_def_scroll_paint(RtWnd *w) {
    if (!w) return;
    bool any = (w->style & (WS_VSCROLL | WS_HSCROLL)) != 0;
    int b = rt_wnd_is_child(w) ? rt_wnd_border(w->style, w->exstyle) : 0;
    if (!any && !b) return;
    uint64_t hdc = rt_wnd_get_dc(w->hwnd, true, NULL, false);
    if (!hdc) return;
    if (b) {
        RtRect r = rt_rect(0, 0, w->wr.r - w->wr.l, w->wr.b - w->wr.t);
        if (w->exstyle & WS_EX_CLIENTEDGE) { rt_draw_edge(hdc, &r, 0xAu, 0x200Fu); }        /* EDGE_SUNKEN, BF_RECT | BF_ADJUST */
        if (w->exstyle & WS_EX_STATICEDGE) { rt_draw_edge(hdc, &r, 0x2u, 0x200Fu); }        /* BDR_SUNKENOUTER */
        if ((w->style & WS_CAPTION) == WS_DLGFRAME || (w->exstyle & WS_EX_DLGMODALFRAME)) { rt_draw_edge(hdc, &r, 0x5u, 0x200Fu); rt_draw_edge(hdc, &r, 0x0u, 0x200Fu); }
        else if (w->style & WS_BORDER) {
            rt_hdc_fill_color(hdc, rt_rect(r.l, r.t, r.r, r.t + 1), rt_sys_color(6));
            rt_hdc_fill_color(hdc, rt_rect(r.l, r.b - 1, r.r, r.b), rt_sys_color(6));
            rt_hdc_fill_color(hdc, rt_rect(r.l, r.t, r.l + 1, r.b), rt_sys_color(6));
            rt_hdc_fill_color(hdc, rt_rect(r.r - 1, r.t, r.r, r.b), rt_sys_color(6));
            r = rt_rect(r.l + 1, r.t + 1, r.r - 1, r.b - 1);
        }
        if ((w->style & WS_THICKFRAME) && rt_wnd_is_child(w)) {
            /* the sizing border: COLOR_ACTIVEBORDER or COLOR_INACTIVEBORDER */
            uint32_t c = rt_sys_color(w->nc_active ? 10 : 11);
            rt_hdc_fill_color(hdc, rt_rect(r.l, r.t, r.r, r.t + 3), c);
            rt_hdc_fill_color(hdc, rt_rect(r.l, r.b - 3, r.r, r.b), c);
            rt_hdc_fill_color(hdc, rt_rect(r.l, r.t, r.l + 3, r.b), c);
            rt_hdc_fill_color(hdc, rt_rect(r.r - 3, r.t, r.r, r.b), c);
        }
        rt_child_caption_paint(w, hdc, 0);
    }
    RtRect sr;
    if (rt_wnd_sb_rect(w, SB_VERT, &sr)) rt_sb_draw(hdc, sr, true, &w->sb[SB_VERT], 0);
    if (rt_wnd_sb_rect(w, SB_HORZ, &sr)) rt_sb_draw(hdc, sr, false, &w->sb[SB_HORZ], 0);
    if ((w->style & WS_VSCROLL) && (w->style & WS_HSCROLL)) {
        int cl = w->cr.l - w->wr.l + (w->cr.r - w->cr.l), ct = w->cr.t - w->wr.t + (w->cr.b - w->cr.t);
        rt_hdc_fill_color(hdc, rt_rect(cl, ct, cl + RT_SB_W, ct + RT_SB_W), rt_sys_color(15));
    }
    rt_wnd_release_dc(w->hwnd, hdc);
}

/* Redraw just the scroll bars. */
static void rt_wnd_redraw_frame(RtWnd *w) { if (w && rt_wnd_visible(w)) rt_def_scroll_paint(w); }

/* SetScrollInfo on a window bar or a SCROLLBAR control. Returns the new position. */
static int rt_scroll_set(uint64_t hwnd, int bar, const uint8_t *si, bool redraw) {
    RtWnd *w = rt_wnd(hwnd);
    RtScroll *s = rt_scroll_of(w, bar);
    if (!s || !si) { g_last_error = w ? 87 : 1400; return 0; }
    uint32_t mask; memcpy(&mask, si + 4, 4);
    int32_t mn, mx, pos; uint32_t page;
    memcpy(&mn, si + 8, 4); memcpy(&mx, si + 12, 4); memcpy(&page, si + 16, 4); memcpy(&pos, si + 20, 4);
    if (mask & SIF_RANGE) { s->min = mn; s->max = mx; }
    if (mask & SIF_PAGE) s->page = (int)RT_MIN(page, 0x7FFFFFFFu);
    int64_t span = (int64_t)s->max - s->min + 1;
    if (s->page > span) s->page = (int)RT_MAX(span, 0);
    if (s->page < 0) s->page = 0;
    if (mask & SIF_POS) s->pos = pos;
    if (s->pos < s->min) s->pos = s->min;
    if (s->pos > rt_scroll_max_pos(s)) s->pos = RT_MAX(s->min, rt_scroll_max_pos(s));
    if (bar != SB_CTL && (mask & (SIF_RANGE | SIF_PAGE))) {
        /* A window bar shows only while the range exceeds the page, unless DISABLENOSCROLL. */
        bool need = s->max > s->min && (!s->page || s->page <= s->max - s->min);
        uint32_t flag = bar == SB_VERT ? WS_VSCROLL : WS_HSCROLL;
        bool has = (w->style & flag) != 0;
        if (mask & SIF_DISABLENOSCROLL) { s->disabled = !need; need = true; }
        else s->disabled = false;
        if (need != has) {
            if (need) w->style |= flag; else w->style &= ~flag;
            rt_wnd_set_pos(w, 0, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
            w = rt_wnd(hwnd);
            if (!w) return 0;
            s = rt_scroll_of(w, bar);
        }
    }
    if (redraw) {
        if (bar == SB_CTL) rt_wnd_invalidate(w, NULL, false, false);
        else rt_wnd_redraw_frame(w);
    }
    return s->pos;
}
static bool rt_scroll_get(uint64_t hwnd, int bar, uint8_t *si) {
    RtWnd *w = rt_wnd(hwnd);
    RtScroll *s = rt_scroll_of(w, bar);
    if (!s || !si) { g_last_error = w ? 87 : 1400; return false; }
    uint32_t mask; memcpy(&mask, si + 4, 4);
    if (mask & SIF_RANGE) { memcpy(si + 8, &s->min, 4); memcpy(si + 12, &s->max, 4); }
    if (mask & SIF_PAGE) { uint32_t p = (uint32_t)s->page; memcpy(si + 16, &p, 4); }
    if (mask & SIF_POS) memcpy(si + 20, &s->pos, 4);
    if (mask & SIF_TRACKPOS) memcpy(si + 24, &s->track, 4);
    /* Windows fails when the bar has never had a range */
    if (bar != SB_CTL && s->min == 0 && s->max == 0 && !(w->style & (bar == SB_VERT ? WS_VSCROLL : WS_HSCROLL))) { g_last_error = 1447; return false; } /* ERROR_NO_SCROLLBARS */
    return true;
}

/* The modal tracking loop of a scroll bar: arrows repeat, the thumb drags, until the button
   goes up. `area` is the bar in coordinates of `coord_hwnd`'s window (non-client) or client
   (SB_CTL) area; WM_xSCROLL goes to `target` with `ctl_lp` as lParam. */
static void rt_scroll_track(RtWnd *w, int bar, RtRect area, int start_x, int start_y, uint64_t target, uint64_t ctl_lp) {
    uint64_t hwnd = w->hwnd;
    RtScroll *s = rt_scroll_of(w, bar);
    if (!s) return;
    bool vert = bar == SB_VERT || (bar == SB_CTL && ((RtScrollCtl *)w->ctl)->vert);
    uint32_t smsg = vert ? WM_VSCROLL : WM_HSCROLL;
    RtSbGeom g = rt_sb_geom(area, vert, s);
    int part; /* 1 up arrow, 2 down arrow, 3 page up, 4 page down, 5 thumb */
    if (rt_rect_has(g.up, start_x, start_y)) part = 1;
    else if (rt_rect_has(g.down, start_x, start_y)) part = 2;
    else if (g.has_thumb && rt_rect_has(g.thumb, start_x, start_y)) part = 5;
    else if (g.has_thumb && (vert ? start_y < g.thumb.t : start_x < g.thumb.l)) part = 3;
    else if (g.has_thumb) part = 4;
    else return;
    if (s->disabled) return;
    if ((part == 1 && (s->arrows_disabled & 1u)) || (part == 2 && (s->arrows_disabled & 2u))) return; /* ESB_DISABLE_LTUP / _RTDN */
    if (part == 5) s->track = s->pos; /* a release without a move reports the thumb where it was */
    int thumb_grab = vert ? start_y - g.thumb.t : start_x - g.thumb.l;
    uint64_t old_capture = g_capture;
    rt_wnd_set_capture(hwnd);
    int code = part == 1 ? 0 : part == 2 ? 1 : part == 3 ? 2 : part == 4 ? 3 : 5; /* SB_LINEUP, LINEDOWN, PAGEUP, PAGEDOWN, THUMBTRACK */
    uint64_t next = rt_monotonic_ns() + 400000000ULL;
    if (part != 5) rt_msg_send(target, smsg, (uint64_t)code, ctl_lp, true);
    int x = start_x, y = start_y;
    RtQueue *q = rt_myq();
    for (;;) {
        w = rt_wnd(hwnd);
        if (!w || g_capture != hwnd) break;
        s = rt_scroll_of(w, bar);
        if (!s) break;
        /* redraw the bar pressed */
        uint64_t hdc = rt_wnd_get_dc(hwnd, bar != SB_CTL, NULL, false);
        if (hdc) { rt_sb_draw(hdc, area, vert, s, part == 5 ? 0 : part); rt_wnd_release_dc(hwnd, hdc); }
        uint8_t m[48];
        rt_caret_tick();
        if (rt_peek_once(q, m, 0, 0, 0, RT_PM_REMOVE)) {
            uint32_t msg; uint64_t lp, mh; memcpy(&mh, m, 8); memcpy(&msg, m + 8, 4); memcpy(&lp, m + 24, 8);
            if (msg == WM_QUIT) {
                /* for the outer loop, as a modal loop does */
                uint64_t code; memcpy(&code, m + 16, 8);
                pthread_mutex_lock(&g_q_mu); q->quit = true; q->quit_code = (int)code; pthread_mutex_unlock(&g_q_mu);
                break;
            }
            uint64_t mwp; memcpy(&mwp, m + 16, 8);
            rt_input_key_update(msg, mwp);
            /* Messages other than the mouse's go to their windows, translated as a message loop
               would, so none stays queued and ends every wait at once. */
            if (!((msg >= WM_MOUSEMOVE && msg <= WM_MBUTTONDBLCLK) || (msg >= WM_NCMOUSEMOVE && msg <= 0x00A9u))) {
                rt_translate_message(m);
                rt_dispatch_message(m, true);
                continue;
            }
            /* positions of mouse messages are client coordinates of the capture window */
            RtWnd *cw = rt_wnd(mh);
            int px = RT_GET_X_LPARAM(lp), py = RT_GET_Y_LPARAM(lp);
            if (msg >= WM_NCMOUSEMOVE && msg <= 0xA9u) { int sx = 0, sy = 0; if (cw) rt_wnd_client_to_screen(cw, &sx, &sy); px -= sx; py -= sy; }
            if (bar != SB_CTL && cw) { px += cw->cr.l - cw->wr.l; py += cw->cr.t - cw->wr.t; }
            x = px; y = py;
            if (msg == WM_LBUTTONUP || msg == WM_NCLBUTTONUP) break;
            if (part == 5 && (msg == WM_MOUSEMOVE || msg == WM_NCMOUSEMOVE)) {
                RtSbGeom g2 = rt_sb_geom(area, vert, s);
                int tl = vert ? g2.track.b - g2.track.t : g2.track.r - g2.track.l;
                int tsz = vert ? g2.thumb.b - g2.thumb.t : g2.thumb.r - g2.thumb.l;
                int off = (vert ? y - g2.track.t : x - g2.track.l) - thumb_grab;
                int span = rt_scroll_max_pos(s) - s->min;
                int np = tl - tsz > 0 ? s->min + (int)((int64_t)off * span / (tl - tsz)) : s->min;
                np = RT_MAX(s->min, RT_MIN(np, rt_scroll_max_pos(s)));
                if (np != s->track) {
                    s->track = np;
                    rt_msg_send(target, smsg, RT_MAKELONG(5, (uint16_t)np), ctl_lp, true); /* SB_THUMBTRACK */
                }
            }
            continue;
        }
        uint64_t now = rt_monotonic_ns();
        if (part != 5 && now >= next) {
            RtSbGeom g2 = rt_sb_geom(area, vert, s);
            bool still = (part == 1 && rt_rect_has(g2.up, x, y)) || (part == 2 && rt_rect_has(g2.down, x, y)) ||
                         (part == 3 && g2.has_thumb && (vert ? y < g2.thumb.t : x < g2.thumb.l) && rt_rect_has(g2.track, x, y)) ||
                         (part == 4 && g2.has_thumb && (vert ? y >= g2.thumb.b : x >= g2.thumb.r) && rt_rect_has(g2.track, x, y));
            if (still) rt_msg_send(target, smsg, (uint64_t)code, ctl_lp, true);
            next = now + 50000000ULL;
        }
        /* a held thumb only moves with the mouse; arrows and the track repeat */
        rt_queue_wait(q, part == 5 ? UINT64_MAX : next, 0, 0, 0);
    }
    w = rt_wnd(hwnd);
    s = w ? rt_scroll_of(w, bar) : NULL;
    if (s && part == 5) rt_msg_send(target, smsg, RT_MAKELONG(4, (uint16_t)s->track), ctl_lp, true); /* SB_THUMBPOSITION */
    rt_msg_send(target, smsg, 8, ctl_lp, true); /* SB_ENDSCROLL */
    if (g_capture == hwnd) rt_wnd_set_capture(old_capture && rt_wnd(old_capture) ? old_capture : 0);
    w = rt_wnd(hwnd);
    if (w) {
        if (bar == SB_CTL) rt_wnd_invalidate(w, NULL, false, false);
        else rt_wnd_redraw_frame(w);
    }
}

/* DefWindowProc's non-client mouse handling: a child's title bar and border, the scroll bars. */
static uint64_t rt_def_nc_mouse(RtWnd *w, uint32_t msg, uint64_t wp, uint64_t lp) {
    if (msg != WM_NCLBUTTONDOWN && msg != WM_NCLBUTTONDBLCLK) return 0;
    if (rt_wnd_is_child(w) && rt_child_nc_mouse(w, msg, (int)wp, lp)) return 0;
    int bar = wp == 7 ? SB_VERT : wp == 6 ? SB_HORZ : -1;
    if (bar < 0) {
        if (wp == 2 && !rt_wnd_is_child(w)) { /* HTCAPTION on a top-level popup without a title bar: nothing to drag here */ }
        return 0;
    }
    RtRect area;
    if (!rt_wnd_sb_rect(w, bar, &area)) return 0;
    int sx = 0, sy = 0;
    rt_wnd_client_to_screen(w, &sx, &sy);
    int x = RT_GET_X_LPARAM(lp) - sx + (w->cr.l - w->wr.l), y = RT_GET_Y_LPARAM(lp) - sy + (w->cr.t - w->wr.t);
    rt_scroll_track(w, bar, area, x, y, w->hwnd, 0);
    return 0;
}

/* The SCROLLBAR class. */
RT_BUILTIN_WNDPROC(rt_scrollbar_proc)
static uint64_t rt_scrollbar_proc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) return 0;
    RtScrollCtl *sc = (RtScrollCtl *)w->ctl;
    switch (msg) {
    case WM_NCCREATE:
        if (!sc) { sc = (RtScrollCtl *)rt_gui_xalloc(sizeof(RtScrollCtl)); sc->vert = (w->style & 1u) != 0; sc->s.max = 100; w->ctl = sc; w->ctl_free = rt_scrollctl_free; }
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    case WM_PAINT: {
        uint8_t ps[72];
        uint64_t hdc = rt_wnd_begin_paint(hwnd, ps);
        if (hdc) {
            if (w->style & 0x10u) { /* SBS_SIZEGRIP / SBS_SIZEBOX */
                rt_hdc_fill_color(hdc, rt_rect(0, 0, w->cr.r - w->cr.l, w->cr.b - w->cr.t), rt_sys_color(15));
            } else {
                rt_ctl_color(w, hdc, WM_CTLCOLORSCROLLBAR);
                rt_sb_draw(hdc, rt_rect(0, 0, w->cr.r - w->cr.l, w->cr.b - w->cr.t), sc->vert, &sc->s, 0);
            }
            rt_wnd_end_paint(hwnd, ps);
        }
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: {
        if (w->style & 0x10u) return 0;
        if (!(w->style & WS_DISABLED)) rt_scroll_track(w, SB_CTL, rt_rect(0, 0, w->cr.r - w->cr.l, w->cr.b - w->cr.t), RT_GET_X_LPARAM(lp), RT_GET_Y_LPARAM(lp), rt_wnd_is_child(w) ? w->parent : hwnd, hwnd);
        return 0;
    }
    case WM_KEYDOWN: {
        int code = -1;
        switch (wp) { case 0x26: case 0x25: code = 0; break; case 0x28: case 0x27: code = 1; break; case 0x21: code = 2; break; case 0x22: code = 3; break; case 0x24: code = 6; break; case 0x23: code = 7; break; default: break; }
        if (code >= 0 && rt_wnd_is_child(w)) { rt_msg_send(w->parent, sc->vert ? WM_VSCROLL : WM_HSCROLL, (uint64_t)code, hwnd, true); rt_msg_send(w->parent, sc->vert ? WM_VSCROLL : WM_HSCROLL, 8, hwnd, true); }
        return 0;
    }
    case WM_GETDLGCODE: return 0x1u; /* DLGC_WANTARROWS */
    case WM_ENABLE: sc->s.disabled = !wp; rt_wnd_invalidate(w, NULL, true, false); return 0;
    case 0x00E0: { int o = sc->s.pos; uint8_t si[28] = { 0 }; uint32_t m = SIF_POS; memcpy(si + 4, &m, 4); int32_t p = (int32_t)wp; memcpy(si + 20, &p, 4); rt_scroll_set(hwnd, SB_CTL, si, lp != 0); return (uint64_t)(int64_t)o; } /* SBM_SETPOS */
    case 0x00E1: return (uint64_t)(int64_t)sc->s.pos; /* SBM_GETPOS */
    case 0x00E2: case 0x00E6: { /* SBM_SETRANGE, SBM_SETRANGEREDRAW */
        int o = sc->s.pos; uint8_t si[28] = { 0 }; uint32_t m = SIF_RANGE; memcpy(si + 4, &m, 4);
        int32_t a = (int32_t)wp, b = (int32_t)lp; memcpy(si + 8, &a, 4); memcpy(si + 12, &b, 4);
        rt_scroll_set(hwnd, SB_CTL, si, msg == 0x00E6);
        return (uint64_t)(int64_t)(sc->s.pos != o ? o : 0);
    }
    case 0x00E3: if (wp) memcpy((void *)(uintptr_t)wp, &sc->s.min, 4); if (lp) memcpy((void *)(uintptr_t)lp, &sc->s.max, 4); return 0; /* SBM_GETRANGE */
    case 0x00E4: sc->s.arrows_disabled = (uint32_t)wp; rt_wnd_invalidate(w, NULL, true, false); return 1; /* SBM_ENABLE_ARROWS */
    case 0x00E9: return (uint64_t)(int64_t)rt_scroll_set(hwnd, SB_CTL, (const uint8_t *)(uintptr_t)lp, wp != 0); /* SBM_SETSCROLLINFO */
    case 0x00EA: return rt_scroll_get(hwnd, SB_CTL, (uint8_t *)(uintptr_t)lp); /* SBM_GETSCROLLINFO */
    case 0x00EB: { /* SBM_GETSCROLLBARINFO */
        uint8_t *p = (uint8_t *)(uintptr_t)lp;
        if (!p) return 0;
        int sx = 0, sy = 0; rt_wnd_client_to_screen(w, &sx, &sy);
        rt_rect_write(p + 4, rt_rect(sx, sy, sx + (w->cr.r - w->cr.l), sy + (w->cr.b - w->cr.t)));
        return 1;
    }
    default: return rt_def_window_proc(hwnd, msg, wp, lp, true);
    }
}

/* ---- scroll bar lowerings ---- */
/* SB_CTL on a control other than the built-in scroll bar goes through its SBM_* messages. */
static bool rt_scroll_custom_ctl(uint64_t hwnd, int bar) { RtWnd *w = rt_wnd(hwnd); return bar == SB_CTL && w && !rt_scroll_of(w, SB_CTL); }
RT_GUI_API(rt_api_set_scroll_info) {
    if (rt_scroll_custom_ctl(GA(0), GI(1))) { GRETI((int)rt_msg_send(GA(0), 0x00E9, GI(3) != 0, GA(2), true)); return; } /* SBM_SETSCROLLINFO */
    GRETI(rt_scroll_set(GA(0), GI(1), GP(2), GI(3) != 0));
}
RT_GUI_API(rt_api_get_scroll_info) {
    if (rt_scroll_custom_ctl(GA(0), GI(1))) { GRET(rt_msg_send(GA(0), 0x00EA, 0, GA(2), true) != 0); return; } /* SBM_GETSCROLLINFO */
    GRET(rt_scroll_get(GA(0), GI(1), GP(2)));
}
RT_GUI_API(rt_api_set_scroll_pos) {
    RtWnd *w = rt_wnd(GA(0));
    RtScroll *s = rt_scroll_of(w, GI(1));
    if (!s) { g_last_error = w ? 87 : 1400; GRET(0); return; }
    int old = s->pos;
    uint8_t si[28] = { 0 }; uint32_t m = SIF_POS; memcpy(si + 4, &m, 4); int32_t p = GI(2); memcpy(si + 20, &p, 4);
    rt_scroll_set(GA(0), GI(1), si, GI(3) != 0);
    GRETI(old);
}
RT_GUI_API(rt_api_get_scroll_pos) {
    RtWnd *w = rt_wnd(GA(0));
    RtScroll *s = rt_scroll_of(w, GI(1));
    if (!s) { g_last_error = w ? 87 : 1400; GRET(0); return; }
    GRETI(s->pos);
}
RT_GUI_API(rt_api_set_scroll_range) {
    uint8_t si[28] = { 0 }; uint32_t m = SIF_RANGE; memcpy(si + 4, &m, 4);
    int32_t a = GI(2), b = GI(3); memcpy(si + 8, &a, 4); memcpy(si + 12, &b, 4);
    RtWnd *w = rt_wnd(GA(0));
    if (!rt_scroll_of(w, GI(1))) { g_last_error = w ? 87 : 1400; GRET(0); return; }
    rt_scroll_set(GA(0), GI(1), si, GI(4) != 0);
    GRET(1);
}
RT_GUI_API(rt_api_get_scroll_range) {
    RtWnd *w = rt_wnd(GA(0));
    RtScroll *s = rt_scroll_of(w, GI(1));
    if (!s) { g_last_error = w ? 87 : 1400; GRET(0); return; }
    if (GP(2)) memcpy(GP(2), &s->min, 4);
    if (GP(3)) memcpy(GP(3), &s->max, 4);
    GRET(1);
}
RT_GUI_API(rt_api_show_scroll_bar) {
    RtWnd *w = rt_wnd(GA(0));
    if (!w) { g_last_error = 1400; GRET(0); return; }
    int bar = GI(1);
    if (bar == SB_CTL) { rt_wnd_show(w, GI(2) ? 5 : 0); GRET(1); return; }
    uint32_t flags = bar == SB_BOTH ? (WS_VSCROLL | WS_HSCROLL) : bar == SB_VERT ? WS_VSCROLL : WS_HSCROLL;
    uint32_t ns = GI(2) ? (w->style | flags) : (w->style & ~flags);
    if (ns != w->style) {
        w->style = ns;
        rt_wnd_set_pos(w, 0, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }
    GRET(1);
}
RT_GUI_API(rt_api_enable_scroll_bar) {
    RtWnd *w = rt_wnd(GA(0));
    if (!w) { g_last_error = 1400; GRET(0); return; }
    uint32_t arrows = GU(2); /* ESB_ENABLE_BOTH 0, DISABLE_LTUP 1, DISABLE_RTDN 2, DISABLE_BOTH 3 */
    int bar = GI(1);
    for (int b = 0; b < 3; b++) {
        if (!(bar == b || (bar == SB_BOTH && b < 2))) continue;
        RtScroll *s = rt_scroll_of(w, b);
        if (s) { s->arrows_disabled = arrows; s->disabled = arrows == 3; }
    }
    if (bar == SB_CTL) rt_wnd_invalidate(w, NULL, true, false); else rt_wnd_redraw_frame(w);
    GRET(1);
}
RT_GUI_API(rt_api_get_scroll_bar_info) {
    /* SCROLLBARINFO: cbSize, rcScrollBar (screen), dxyLineButton, xyThumbTop, xyThumbBottom, reserved, rgstate[6] */
    RtWnd *w = rt_wnd(GA(0));
    uint8_t *p = GP(2);
    if (!w || !p) { g_last_error = w ? 87 : 1400; GRET(0); return; }
    int32_t id = GI(1); /* OBJID_VSCROLL -5, OBJID_HSCROLL -6, OBJID_CLIENT -4 */
    int bar = id == -5 ? SB_VERT : id == -6 ? SB_HORZ : SB_CTL;
    RtScroll *s = rt_scroll_of(w, bar);
    RtRect area;
    memset(p + 4, 0, 56);
    if (bar == SB_CTL) area = rt_rect(0, 0, w->cr.r - w->cr.l, w->cr.b - w->cr.t);
    else if (!rt_wnd_sb_rect(w, bar, &area)) { uint32_t st = 0x8000u; memcpy(p + 36, &st, 4); GRET(1); return; } /* STATE_SYSTEM_INVISIBLE */
    int sx = 0, sy = 0; rt_wnd_client_to_screen(w, &sx, &sy);
    if (bar != SB_CTL) { sx -= w->cr.l - w->wr.l; sy -= w->cr.t - w->wr.t; }
    rt_rect_write(p + 4, rt_rect_offset(area, sx, sy));
    bool vert = bar == SB_VERT || (bar == SB_CTL && s && ((RtScrollCtl *)w->ctl)->vert);
    RtSbGeom g = rt_sb_geom(area, vert, s ? s : &w->sb[0]);
    int32_t line = RT_SB_W, tt = vert ? g.thumb.t - area.t : g.thumb.l - area.l, tb = vert ? g.thumb.b - area.t : g.thumb.r - area.l;
    memcpy(p + 20, &line, 4); memcpy(p + 24, &tt, 4); memcpy(p + 28, &tb, 4);
    GRET(1);
}
