/* ============================ user32 extras: frame controls, owned popups, synthetic input ============================
   DrawFrameControl draws the classic parts with the DrawEdge colors the standard controls use.
   The menu bar lives in the Mac menu bar, so GetMenuBarInfo reports a bar of zero height at the
   top of the client area, which matches what AdjustWindowRect and the client rectangle say.
   There is no printer device context (PrintDlg reports no default printer), so the document
   and page calls fail the way they fail for a display device context. */

/* ---- DrawFrameControl ---- */
#define RT_DFC_CAPTION 1u
#define RT_DFC_MENU 2u
#define RT_DFC_SCROLL 3u
#define RT_DFC_BUTTON 4u
#define RT_DFC_POPUPMENU 5u
#define RT_DFCS_INACTIVE 0x0100u
#define RT_DFCS_PUSHED 0x0200u
#define RT_DFCS_CHECKED 0x0400u
#define RT_DFCS_TRANSPARENT 0x0800u
#define RT_DFCS_ADJUSTRECT 0x2000u
#define RT_DFCS_FLAT 0x4000u
#define RT_DFCS_MONO 0x8000u

static void rt_dfc_px(uint64_t hdc, int x, int y, uint32_t cr) { rt_hdc_fill_color(hdc, rt_rect(x, y, x + 1, y + 1), cr); }

/* The largest square centered in r. */
static RtRect rt_dfc_square(RtRect r) {
    int w = r.r - r.l, h = r.b - r.t, s = RT_MIN(w, h);
    int l = r.l + (w - s) / 2, t = r.t + (h - s) / 2;
    return rt_rect(l, t, l + s, t + s);
}

/* The check mark of the standard check box, scaled to a box of side s at (x, y). */
static void rt_dfc_check_mark(uint64_t hdc, RtRect box, uint32_t cr) {
    int s = box.r - box.l;
    if (s < 4) return;
    /* the 13-pixel mark: seven columns three pixels tall, down then up */
    for (int i = 0; i < 7; i++) {
        int yy = i < 3 ? 4 + i : 8 - i;
        int x0 = box.l + (1 + i) * s / 11, x1 = box.l + (2 + i) * s / 11;
        int y0 = box.t + yy * s / 11, y1 = box.t + (yy + 3) * s / 11;
        rt_hdc_fill_color(hdc, rt_rect(x0, y0, RT_MAX(x1, x0 + 1), RT_MAX(y1, y0 + 1)), cr);
    }
}

static bool rt_dfc_button(uint64_t hdc, RtRect *rc, uint32_t st) {
    RtRect r = *rc;
    uint32_t kind = st & 0xFFu;
    bool inactive = (st & RT_DFCS_INACTIVE) != 0, pushed = (st & RT_DFCS_PUSHED) != 0, checked = (st & RT_DFCS_CHECKED) != 0;
    if (kind & 0x10u) { /* DFCS_BUTTONPUSH */
        uint32_t edge = (pushed || checked || (st & RT_DFCS_FLAT)) ? 0xAu : 0x5u; /* EDGE_SUNKEN : EDGE_RAISED */
        uint32_t flags = 0xFu | ((st & RT_DFCS_FLAT) ? 0x4000u : 0x1000u) | ((st & RT_DFCS_MONO) ? 0x8000u : 0);
        if (checked) {
            RtRect e = r;
            rt_draw_edge(hdc, &e, edge, flags | 0x2000u);
            /* the checked face: a dither of the highlight and face colors */
            for (int y = e.t; y < e.b; y++)
                for (int x = e.l; x < e.r; x++) rt_dfc_px(hdc, x, y, ((x + y) & 1) ? rt_sys_color(20) : rt_sys_color(15));
        } else {
            RtRect e = r;
            rt_draw_edge(hdc, &e, edge, flags | 0x800u);
        }
        if (st & RT_DFCS_ADJUSTRECT) *rc = rt_rect(r.l + 2, r.t + 2, r.r - 2, r.b - 2);
        return true;
    }
    RtRect box = rt_dfc_square(r);
    uint32_t face = (pushed || inactive) ? rt_sys_color(15) : rt_sys_color(5);
    uint32_t mark = inactive ? rt_sys_color(17) : rt_sys_color(8);
    if (kind & 0x4u || kind == 0x1u || kind == 0x2u) { /* DFCS_BUTTONRADIO, RADIOIMAGE, RADIOMASK */
        int s = box.r - box.l;
        double cx = box.l + s / 2.0, cy = box.t + s / 2.0, rad = s / 2.0;
        for (int y = box.t; y < box.b; y++) {
            for (int x = box.l; x < box.r; x++) {
                double dx = x + 0.5 - cx, dy = y + 0.5 - cy, d = sqrt(dx * dx + dy * dy);
                if (d > rad) { if (kind == 0x2u) rt_dfc_px(hdc, x, y, 0xFFFFFFu); continue; }
                if (kind == 0x2u) { rt_dfc_px(hdc, x, y, 0x000000u); continue; } /* the mask: black inside */
                bool upper_left = dx + dy < 0;
                uint32_t col;
                if (d > rad - 1.0) col = upper_left ? rt_sys_color(16) : rt_sys_color(20);
                else if (d > rad - 2.0) col = upper_left ? rt_sys_color(21) : rt_sys_color(22);
                else col = face;
                if (checked && d <= rad / 3.0 + 0.5) col = mark;
                rt_dfc_px(hdc, x, y, col);
            }
        }
        return true;
    }
    /* DFCS_BUTTONCHECK (0) and DFCS_BUTTON3STATE (8) */
    RtRect e = box;
    if (st & (RT_DFCS_FLAT | RT_DFCS_MONO)) rt_draw_edge(hdc, &e, 0xAu, 0xFu | 0x4000u | 0x2000u);
    else rt_draw_edge(hdc, &e, 0xAu, 0xFu | 0x2000u);
    if (kind & 0x8u && checked) {
        for (int y = e.t; y < e.b; y++)
            for (int x = e.l; x < e.r; x++) rt_dfc_px(hdc, x, y, ((x + y) & 1) ? rt_sys_color(20) : rt_sys_color(15));
        rt_dfc_check_mark(hdc, e, rt_sys_color(16));
        return true;
    }
    rt_hdc_fill_color(hdc, e, face);
    if (checked) rt_dfc_check_mark(hdc, e, mark);
    return true;
}

/* A caption button glyph in a raised square: close, minimize, maximize, restore, help. */
static bool rt_dfc_caption(uint64_t hdc, RtRect r, uint32_t st) {
    uint32_t kind = st & 0xFFu;
    if (kind > 4u) return false;
    bool pushed = (st & RT_DFCS_PUSHED) != 0, inactive = (st & RT_DFCS_INACTIVE) != 0;
    RtRect e = r;
    rt_draw_edge(hdc, &e, pushed ? 0xAu : 0x5u, 0xFu | 0x800u | 0x2000u | ((st & RT_DFCS_FLAT) ? 0x4000u : 0));
    int w = e.r - e.l, h = e.b - e.t, s = RT_MIN(w, h) * 2 / 3;
    if (s < 3) return true;
    int x0 = e.l + (w - s) / 2 + (pushed ? 1 : 0), y0 = e.t + (h - s) / 2 + (pushed ? 1 : 0);
    for (int pass = inactive ? 0 : 1; pass < 2; pass++) {
        /* inactive glyphs are gray with a white shadow one pixel down and right */
        int ox = pass ? 0 : 1;
        uint32_t col = pass ? (inactive ? rt_sys_color(16) : rt_sys_color(18)) : rt_sys_color(20);
        int gx = x0 + ox, gy = y0 + ox;
        switch (kind) {
        case 0: /* close: an X two pixels thick */
            for (int i = 0; i < s; i++) {
                rt_hdc_fill_color(hdc, rt_rect(gx + i, gy + i, gx + RT_MIN(i + 2, s), gy + i + 1), col);
                rt_hdc_fill_color(hdc, rt_rect(gx + RT_MAX(s - i - 2, 0), gy + i, gx + s - i, gy + i + 1), col);
            }
            break;
        case 1: /* minimize: a bar at the bottom */
            rt_hdc_fill_color(hdc, rt_rect(gx, gy + s - 2, gx + s, gy + s), col);
            break;
        case 2: /* maximize: a box with a thick top */
            rt_hdc_fill_color(hdc, rt_rect(gx, gy, gx + s, gy + 2), col);
            rt_hdc_fill_color(hdc, rt_rect(gx, gy, gx + 1, gy + s), col);
            rt_hdc_fill_color(hdc, rt_rect(gx + s - 1, gy, gx + s, gy + s), col);
            rt_hdc_fill_color(hdc, rt_rect(gx, gy + s - 1, gx + s, gy + s), col);
            break;
        case 3: { /* restore: two overlapping boxes */
            int b = s * 2 / 3;
            for (int k = 0; k < 2; k++) {
                int bx = gx + (k ? 0 : s - b), by = gy + (k ? s - b : 0);
                rt_hdc_fill_color(hdc, rt_rect(bx, by, bx + b, by + 2), col);
                rt_hdc_fill_color(hdc, rt_rect(bx, by, bx + 1, by + b), col);
                rt_hdc_fill_color(hdc, rt_rect(bx + b - 1, by, bx + b, by + b), col);
                rt_hdc_fill_color(hdc, rt_rect(bx, by + b - 1, bx + b, by + b), col);
            }
            break;
        }
        default: { /* help: a question mark */
            int m = gx + s / 2;
            rt_hdc_fill_color(hdc, rt_rect(gx + s / 4, gy, gx + s * 3 / 4, gy + 2), col);
            rt_hdc_fill_color(hdc, rt_rect(gx + s * 3 / 4 - 1, gy, gx + s * 3 / 4 + 1, gy + s / 2), col);
            rt_hdc_fill_color(hdc, rt_rect(m - 1, gy + s / 2 - 1, gx + s * 3 / 4 + 1, gy + s / 2 + 1), col);
            rt_hdc_fill_color(hdc, rt_rect(m - 1, gy + s / 2, m + 1, gy + s * 3 / 4), col);
            rt_hdc_fill_color(hdc, rt_rect(m - 1, gy + s - 2, m + 1, gy + s), col);
            break;
        }
        }
    }
    return true;
}

/* Menu marks: black shapes on white, for use as masks (DFC_MENU), or in the text color with
   the background left alone (DFC_POPUPMENU). */
static bool rt_dfc_menu(uint64_t hdc, RtRect r, uint32_t st, bool popup) {
    uint32_t kind = st & 0xFFu;
    if (kind != 0 && kind != 1 && kind != 2 && kind != 4) return false;
    uint32_t col = 0x000000u;
    if (popup) { col = rt_hdc_text_color(hdc, 0); rt_hdc_text_color(hdc, col); }
    else rt_hdc_fill_color(hdc, r, 0xFFFFFFu);
    RtRect b = rt_dfc_square(r);
    int s = b.r - b.l;
    if (s < 3) return true;
    switch (kind) {
    case 0: case 4: { /* DFCS_MENUARROW (right), DFCS_MENUARROWRIGHT (left, for right-to-left menus) */
        int hh = s / 2, cy = b.t + s / 2;
        for (int i = 0; i < hh; i++) {
            int x = kind == 0 ? b.l + s / 4 + i : b.r - s / 4 - i - 1;
            rt_hdc_fill_color(hdc, rt_rect(x, cy - (hh - 1 - i), x + 1, cy + (hh - i)), col);
        }
        break;
    }
    case 1: rt_dfc_check_mark(hdc, b, col); break; /* DFCS_MENUCHECK */
    default: { /* DFCS_MENUBULLET: a dot a third of the box wide */
        double cx = b.l + s / 2.0, cy = b.t + s / 2.0, rad = s / 6.0 + 0.5;
        for (int y = b.t; y < b.b; y++)
            for (int x = b.l; x < b.r; x++) {
                double dx = x + 0.5 - cx, dy = y + 0.5 - cy;
                if (dx * dx + dy * dy <= rad * rad) rt_dfc_px(hdc, x, y, col);
            }
        break;
    }
    }
    return true;
}

static bool rt_dfc_scroll(uint64_t hdc, RtRect r, uint32_t st) {
    uint32_t kind = st & 0xFFu;
    bool enabled = !(st & RT_DFCS_INACTIVE), pushed = (st & RT_DFCS_PUSHED) != 0;
    switch (kind) {
    case 0: case 1: case 2: case 3: /* DFCS_SCROLLUP, DOWN, LEFT, RIGHT */
        rt_sb_draw_arrow(hdc, r, (int)kind, enabled, pushed);
        return true;
    case 5: /* DFCS_SCROLLCOMBOBOX: a down arrow */
        rt_sb_draw_arrow(hdc, r, 1, enabled, pushed);
        return true;
    case 8: case 0x10: { /* DFCS_SCROLLSIZEGRIP, DFCS_SCROLLSIZEGRIPRIGHT: diagonal ridges in a corner */
        if (!(st & RT_DFCS_TRANSPARENT)) rt_hdc_fill_color(hdc, r, rt_sys_color(15));
        int s = RT_MIN(r.r - r.l, r.b - r.t);
        bool mirrored = kind == 0x10; /* the grip in the bottom-left corner, for right-to-left windows */
        for (int d = 1; d < s; d++) {
            int phase = d % 4; /* from the corner out: a gap, a highlight line, two shadow lines */
            if (phase == 0) continue;
            uint32_t col = phase == 1 ? rt_sys_color(20) : rt_sys_color(16);
            for (int k = 0; k < d; k++) {
                int x = mirrored ? r.l + (d - 1 - k) : r.r - d + k;
                rt_dfc_px(hdc, x, r.b - 1 - k, col);
            }
        }
        return true;
    }
    default: return false;
    }
}

/* DrawFrameControl(hdc, rect, type, state) */
RT_GUI_API(rt_api_draw_frame_control) {
    uint64_t hdc = GA(0);
    if (!GP(1)) { g_last_error = 87; GRET(0); return; }
    rt_gdi_lock();
    bool is_dc = rt_dc_get(hdc) != NULL;
    rt_gdi_unlock();
    if (!is_dc) { g_last_error = 6; GRET(0); return; }
    RtRect r = rt_rect_read(GP(1));
    uint32_t type = GU(2), st = GU(3);
    bool ok;
    switch (type) {
    case RT_DFC_BUTTON: ok = rt_dfc_button(hdc, &r, st); if (ok && (st & RT_DFCS_ADJUSTRECT)) rt_rect_write(GP(1), r); break;
    case RT_DFC_CAPTION: ok = rt_dfc_caption(hdc, r, st); break;
    case RT_DFC_MENU: ok = rt_dfc_menu(hdc, r, st, false); break;
    case RT_DFC_POPUPMENU: ok = rt_dfc_menu(hdc, r, st, true); break;
    case RT_DFC_SCROLL: ok = rt_dfc_scroll(hdc, r, st); break;
    default: ok = false; break;
    }
    GRET(ok ? 1 : 0);
}

/* DrawAnimatedRects(hwnd, idAni, from, to): Windows has drawn nothing here since desktop
   composition, and AppKit animates minimizing and restoring itself. */
RT_GUI_API(rt_api_draw_animated_rects) {
    if (GA(0) && !rt_wnd(GA(0))) { g_last_error = 1400; GRET(0); return; }
    if (!GP(2) || !GP(3)) { g_last_error = 87; GRET(0); return; }
    GRET(1);
}

/* ---- GetMenuBarInfo ---- */
/* MENUBARINFO: cbSize, rcBar (16), hMenu at 24, hwndMenu at 32, fBarFocused and fFocused bits at 40. */
RT_GUI_API(rt_api_get_menu_bar_info) {
    uint64_t hwnd = GA(0);
    int32_t obj = GI(1), item = GI(2);
    uint8_t *mbi = GP(3);
    RtWnd *w = rt_wnd(hwnd);
    if (!w) { g_last_error = 1400; GRET(0); return; }
    uint32_t cb = 0;
    if (mbi) memcpy(&cb, mbi, 4);
    if (!mbi || cb != 48) { g_last_error = 87; GRET(0); return; }
    uint64_t hmenu = 0;
    if (obj == -3) hmenu = rt_wnd_is_child(w) ? 0 : w->hmenu;     /* OBJID_MENU */
    else if (obj == -1) hmenu = rt_get_system_menu(hwnd, false);  /* OBJID_SYSMENU */
    else { g_last_error = 1401; GRET(0); return; } /* OBJID_CLIENT names a popup menu window; popups are NSMenus here */
    RtMenu *m = hmenu ? rt_menu(hmenu) : NULL;
    if (!m) { g_last_error = 1401; GRET(0); return; } /* ERROR_INVALID_MENU_HANDLE */
    if (item < 0 || item > m->n) { g_last_error = 87; GRET(0); return; }
    /* shortcut: the items show in the Mac menu bar and have no rectangle in the window, so
       idItem > 0 fails like GetMenuItemRect; give them rectangles if menus ever draw in-window */
    if (item > 0) { g_last_error = 1456; GRET(0); return; }
    /* The bar takes no room in the window: a zero-height rectangle along the client top. */
    int ox = 0, oy = 0;
    rt_wnd_client_to_screen(w, &ox, &oy);
    RtRect bar = rt_rect(ox, oy, ox + (w->cr.r - w->cr.l), oy);
    if (obj == -1) bar = rt_rect(w->wr.l, w->wr.t, w->wr.l, w->wr.t);
    rt_rect_write(mbi + 4, bar);
    uint64_t zero = 0;
    memcpy(mbi + 24, &hmenu, 8);
    memcpy(mbi + 32, &zero, 8);
    uint32_t bits = 0;
    memcpy(mbi + 40, &bits, 4);
    GRET(1);
}

/* ---- ShowOwnedPopups ----
   Hiding sends each visible popup owned by the window WM_SHOWWINDOW(FALSE, SW_PARENTCLOSING)
   and remembers it; showing sends WM_SHOWWINDOW(TRUE, SW_PARENTOPENING) to the remembered
   ones only. DefWindowProc does the hiding and showing, so a window procedure can refuse. */
#define RT_MAX_OWNED_HIDDEN 256
static uint64_t g_owned_hidden[RT_MAX_OWNED_HIDDEN];
static int g_owned_hidden_n = 0;
static pthread_mutex_t g_owned_hidden_mu = PTHREAD_MUTEX_INITIALIZER;

RT_GUI_API(rt_api_show_owned_popups) {
    uint64_t owner = GA(0);
    bool show = GI(1) != 0;
    if (!rt_wnd(owner)) { g_last_error = 1400; GRET(0); return; }
    uint64_t tops[512];
    int n = rt_wnd_toplevels(tops, 512);
    /* forget the hidden popups that have been destroyed since */
    pthread_mutex_lock(&g_owned_hidden_mu);
    for (int k = 0; k < g_owned_hidden_n;) {
        if (!rt_wnd(g_owned_hidden[k])) g_owned_hidden[k] = g_owned_hidden[--g_owned_hidden_n];
        else k++;
    }
    pthread_mutex_unlock(&g_owned_hidden_mu);
    for (int i = 0; i < n; i++) {
        RtWnd *w = rt_wnd(tops[i]);
        if (!w || w->owner != owner || !(w->style & WS_POPUP)) continue;
        if (show) {
            bool was_hidden = false;
            pthread_mutex_lock(&g_owned_hidden_mu);
            for (int k = 0; k < g_owned_hidden_n; k++)
                if (g_owned_hidden[k] == tops[i]) { g_owned_hidden[k] = g_owned_hidden[--g_owned_hidden_n]; was_hidden = true; break; }
            pthread_mutex_unlock(&g_owned_hidden_mu);
            if (was_hidden) rt_msg_send(tops[i], WM_SHOWWINDOW, 1, 3, true); /* SW_PARENTOPENING */
        } else if (rt_wnd_visible(w)) {
            rt_msg_send(tops[i], WM_SHOWWINDOW, 0, 1, true); /* SW_PARENTCLOSING */
            /* remember it only if it did hide: a popup may decline */
            w = rt_wnd(tops[i]);
            if (!w || rt_wnd_visible(w)) continue;
            pthread_mutex_lock(&g_owned_hidden_mu);
            bool known = false;
            for (int k = 0; k < g_owned_hidden_n; k++) if (g_owned_hidden[k] == tops[i]) known = true;
            if (!known && g_owned_hidden_n < RT_MAX_OWNED_HIDDEN) g_owned_hidden[g_owned_hidden_n++] = tops[i];
            pthread_mutex_unlock(&g_owned_hidden_mu);
        }
    }
    GRET(1);
}

/* ChangeWindowMessageFilterEx(hwnd, msg, action, CHANGEFILTERSTRUCT *): the filter keeps
   lower-integrity processes from sending messages. There are no integrity levels on a Mac, so
   every message already reaches the window; the call checks its arguments and reports
   MSGFLTINFO_NONE. */
RT_GUI_API(rt_api_change_window_message_filter_ex) {
    if (!rt_wnd(GA(0))) { g_last_error = 1400; GRET(0); return; }
    uint32_t action = GU(2);
    uint8_t *cfs = GP(3);
    if (action > 2u) { g_last_error = 87; GRET(0); return; } /* MSGFLT_RESET, ALLOW, DISALLOW */
    if (cfs) {
        uint32_t cb; memcpy(&cb, cfs, 4);
        if (cb != 8) { g_last_error = 87; GRET(0); return; }
        uint32_t none = 0; memcpy(cfs + 4, &none, 4);
    }
    GRET(1);
}

/* NotifyWinEvent(event, hwnd, idObject, idChild): accessibility events go to WinEvent hooks.
   No app here can set one (SetWinEventHook is not lowered) and VoiceOver does not read Windows
   events, so nobody listens. */
RT_GUI_API(rt_api_notify_win_event) {}

/* ---- mouse_event: input synthesized into this app's own windows ----
   The event moves the cursor and goes to the window under it (or the one with the capture), as
   if the mouse had done it. Relative motion is in pixels, without pointer acceleration;
   absolute coordinates are 0-65535 across the primary screen. */
static void rt_synth_mouse_msg(uint32_t msg, uint64_t wp_hi) {
    int32_t x = g_cursor_x, y = g_cursor_y;
    uint64_t target = g_capture && rt_wnd(g_capture) ? g_capture : rt_window_from_point(x, y);
    RtWnd *w = rt_wnd(target);
    if (!w) return;
    int hit = 1; /* HTCLIENT */
    if (!g_capture) hit = (int)(int64_t)rt_msg_send(target, WM_NCHITTEST, 0, RT_MAKELONG(x, y), true);
    if (hit == -1) return; /* HTTRANSPARENT: nothing below in this app takes it */
    uint64_t keys = rt_mouse_key_flags();
    if (msg == WM_MOUSEWHEEL || msg == WM_MOUSEHWHEEL) { rt_msg_post_input(target, msg, RT_MAKELONG(keys, wp_hi), RT_MAKELONG(x, y)); return; }
    if (hit == 1 || g_capture) {
        int cx = 0, cy = 0;
        rt_wnd_client_to_screen(w, &cx, &cy);
        rt_msg_post_input(target, msg, keys | (wp_hi << 16), RT_MAKELONG(x - cx, y - cy));
    } else {
        /* WM_NCMOUSEMOVE..: the hit-test code, and for the X buttons which one in the high word */
        uint64_t nwp = (uint64_t)(uint16_t)hit | (msg >= WM_XBUTTONDOWN && msg <= 0x020Du /* WM_XBUTTONDBLCLK */ ? wp_hi << 16 : 0);
        rt_msg_post_input(target, msg - WM_MOUSEMOVE + 0x00A0u, nwp, RT_MAKELONG(x, y));
    }
}
RT_GUI_API(rt_api_mouse_event) {
    uint32_t f = GU(0);
    int32_t dx = GI(1), dy = GI(2);
    uint32_t data = GU(3);
    if (f & 0x0001u) { /* MOUSEEVENTF_MOVE */
        RtRect scr; rt_screen_rect(&scr);
        if (f & 0x8000u) { /* MOUSEEVENTF_ABSOLUTE */
            g_cursor_x = scr.l + (int32_t)(((int64_t)dx * (scr.r - scr.l)) / 65536);
            g_cursor_y = scr.t + (int32_t)(((int64_t)dy * (scr.b - scr.t)) / 65536);
        } else {
            g_cursor_x = RT_MAX(scr.l, RT_MIN(scr.r - 1, g_cursor_x + dx));
            g_cursor_y = RT_MAX(scr.t, RT_MIN(scr.b - 1, g_cursor_y + dy));
        }
#ifdef __APPLE__
        if (!rt_gui_headless()) {
            NSRect a = rt_ns_area();
            NSScreen *s0 = [[NSScreen screens] count] ? [NSScreen screens][0] : nil;
            double full_h = s0 ? [s0 frame].size.height : a.size.height;
            CGWarpMouseCursorPosition(CGPointMake(a.origin.x + g_cursor_x, full_h - (a.origin.y + a.size.height) + g_cursor_y));
        }
#endif
        rt_synth_mouse_msg(WM_MOUSEMOVE, 0);
    }
    static const struct { uint32_t flag, vk, msg; bool down; } buttons[] = {
        { 0x0002u, 1, WM_LBUTTONDOWN, true }, { 0x0004u, 1, WM_LBUTTONUP, false },
        { 0x0008u, 2, WM_RBUTTONDOWN, true }, { 0x0010u, 2, WM_RBUTTONUP, false },
        { 0x0020u, 4, WM_MBUTTONDOWN, true }, { 0x0040u, 4, WM_MBUTTONUP, false },
    };
    for (size_t i = 0; i < sizeof(buttons) / sizeof(buttons[0]); i++) {
        if (!(f & buttons[i].flag)) continue;
        rt_key_set(buttons[i].vk, buttons[i].down);
        rt_synth_mouse_msg(buttons[i].msg, 0);
    }
    if (f & 0x0180u) { /* MOUSEEVENTF_XDOWN, XUP: XBUTTON1 or XBUTTON2 in dwData */
        bool down = (f & 0x0080u) != 0;
        if (data & 1u) { rt_key_set(5, down); rt_synth_mouse_msg(down ? 0x020Bu : 0x020Cu, 1); }
        if (data & 2u) { rt_key_set(6, down); rt_synth_mouse_msg(down ? 0x020Bu : 0x020Cu, 2); }
    }
    if (f & 0x0800u) rt_synth_mouse_msg(WM_MOUSEWHEEL, (uint16_t)(int16_t)(int32_t)data);  /* MOUSEEVENTF_WHEEL */
    if (f & 0x1000u) rt_synth_mouse_msg(WM_MOUSEHWHEEL, (uint16_t)(int16_t)(int32_t)data); /* MOUSEEVENTF_HWHEEL */
}

/* ---- printing ----
   StartDoc, StartPage, EndPage and EndDoc need a printer device context. None can exist here
   (PrintDlg and PrintDlgEx report PDERR_NODEFAULTPRN), so every DC they get is a display or
   memory DC, which has no document to start: SP_ERROR, with ERROR_INVALID_HANDLE for a handle
   that is not a DC and ERROR_NOT_SUPPORTED for one that is.
   shortcut: printing fails; print through NSPrintOperation from a printer DC that records
   GDI calls if apps need it */
static int rt_print_fail(uint64_t hdc) {
    rt_gdi_lock();
    bool is_dc = rt_dc_get(hdc) != NULL;
    rt_gdi_unlock();
    g_last_error = is_dc ? 50u : 6u;
    return -1; /* SP_ERROR */
}
RT_GUI_API(rt_api_start_doc) { GRETI(rt_print_fail(GA(0))); }
RT_GUI_API(rt_api_start_page) { GRETI(rt_print_fail(GA(0))); }
RT_GUI_API(rt_api_end_page) { GRETI(rt_print_fail(GA(0))); }
RT_GUI_API(rt_api_end_doc) { GRETI(rt_print_fail(GA(0))); }

/* GetWindowInfo(hwnd, WINDOWINFO *): the window and client rectangles in screen coordinates,
   the styles, whether the window is active, its border sizes and its class atom */
RT_GUI_API(rt_api_get_window_info) {
    RtWnd *w = rt_wnd(GA(0));
    uint8_t *wi = (uint8_t *)GP(1);
    if (!w || !wi) { g_last_error = w ? 87 : 1400; GRET(0); return; }
    uint32_t cb; memcpy(&cb, wi, 4);
    if (cb != 60) { g_last_error = 87; GRET(0); return; }
    CpuState t = *c;
    t.rcx = GA(0); t.rdx = (uint64_t)(uintptr_t)(wi + 4);
    rt_api_get_window_rect(&t);
    int32_t pt[4] = { 0, 0, w->cr.r - w->cr.l, w->cr.b - w->cr.t };
    rt_client_to_screen_pt(GA(0), pt, 1);
    rt_client_to_screen_pt(GA(0), pt + 2, 1);
    memcpy(wi + 20, pt, 16);
    uint32_t status = g_active == GA(0) ? 1u : 0u; /* WS_ACTIVECAPTION */
    int32_t wr[4]; memcpy(wr, wi + 4, 16);
    uint32_t bx = (uint32_t)RT_MAX(0, pt[0] - wr[0]), by = (uint32_t)RT_MAX(0, wr[3] - pt[3]);
    uint16_t atom = g_classes[w->cls].atom, ver = 0x0500;
    memcpy(wi + 36, &w->style, 4); memcpy(wi + 40, &w->exstyle, 4); memcpy(wi + 44, &status, 4);
    memcpy(wi + 48, &bx, 4); memcpy(wi + 52, &by, 4); memcpy(wi + 56, &atom, 2); memcpy(wi + 58, &ver, 2);
    GRET(1);
}

/* SendInput(count, INPUT *inputs, cbSize): keyboard input goes to the focus window's queue as
   if typed, KEYEVENTF_UNICODE characters as WM_CHAR.
   shortcut: mouse and hardware input are not injected; SendInput stops at the first such
   event and reports how many it inserted, with ERROR_NOT_SUPPORTED. Inject them into the
   window under the cursor when an app needs it. */
RT_GUI_API(rt_api_send_input) {
    uint32_t n = GU(0), cb = GU(2);
    const uint8_t *in = (const uint8_t *)GP(1);
    if (!in || cb != 40) { g_last_error = 87; GRET(0); return; }
    uint32_t done = 0;
    /* Alt as this batch leaves it: g_keys changes only when the app reads the queued keys */
    bool alt = (g_keys[0x12] & 0x80) != 0;
    for (; done < n; done++) {
        const uint8_t *e = in + 40u * done;
        uint32_t type; memcpy(&type, e, 4);
        if (type != 1) { g_last_error = 50; break; } /* INPUT_KEYBOARD only */
        uint16_t vk, scan; uint32_t flags;
        memcpy(&vk, e + 8, 2); memcpy(&scan, e + 10, 2); memcpy(&flags, e + 12, 4);
        uint64_t target = g_focus ? g_focus : g_active;
        if (!target) continue; /* no window has the keyboard: the input goes nowhere */
        bool up = (flags & 2u) != 0; /* KEYEVENTF_KEYUP */
        if (flags & 4u) { /* KEYEVENTF_UNICODE */
            if (!up) rt_msg_post_input(target, WM_CHAR, scan, 1);
            continue;
        }
        uint64_t lp = 1u | ((uint64_t)(scan & 0xFFu) << 16) | ((flags & 1u) ? (1u << 24) : 0) | (up ? 0xC0000000u : 0);
        bool is_alt = vk == 0x12 || vk == 0xA4 || vk == 0xA5; /* VK_MENU, VK_LMENU, VK_RMENU */
        bool sys = alt && !is_alt;
        if (is_alt) alt = !up;
        uint32_t msg = up ? (sys ? WM_SYSKEYUP : WM_KEYUP) : (sys ? WM_SYSKEYDOWN : WM_KEYDOWN);
        rt_msg_post_input(target, msg, vk, lp);
    }
    GRET(done);
}

/* The OEM and ANSI code pages are both UTF-8 here (GetOEMCP and GetACP return 65001), so
   converting between them copies. */
RT_GUI_API(rt_api_oem_to_char_a) {
    if (!GP(0) || !GP(1)) { g_last_error = 87; GRET(0); return; }
    if (GP(0) != GP(1)) memmove(GP(1), GP(0), strlen((const char *)GP(0)) + 1);
    GRET(1);
}
RT_GUI_API(rt_api_oem_to_char_buff_a) {
    if (!GP(0) || !GP(1)) { g_last_error = 87; GRET(0); return; }
    if (GP(0) != GP(1)) memmove(GP(1), GP(0), GU(2));
    GRET(1);
}
/* CharToOemBuffW(src, dst, cch): cch characters to a buffer of cch bytes. UTF-8 needs more
   than a byte for characters past ASCII, so a character that doesn't fit becomes '?', which is
   also what an OEM code page writes for a character it lacks. */
RT_GUI_API(rt_api_char_to_oem_buff_w) {
    const uint16_t *s = (const uint16_t *)GP(0);
    char *d = (char *)GP(1);
    uint32_t n = GU(2);
    if (!s || !d) { g_last_error = 87; GRET(0); return; }
    uint32_t o = 0;
    for (uint32_t i = 0; i < n && o < n; i++) {
        uint32_t ch = s[i];
        char u8[4]; int k;
        if (ch < 0x80) { u8[0] = (char)ch; k = 1; }
        else if (ch < 0x800) { u8[0] = (char)(0xC0 | (ch >> 6)); u8[1] = (char)(0x80 | (ch & 0x3F)); k = 2; }
        else if (ch >= 0xD800 && ch < 0xE000) { u8[0] = '?'; k = 1; }
        else { u8[0] = (char)(0xE0 | (ch >> 12)); u8[1] = (char)(0x80 | ((ch >> 6) & 0x3F)); u8[2] = (char)(0x80 | (ch & 0x3F)); k = 3; }
        if (o + (uint32_t)k > n) { u8[0] = '?'; k = 1; }
        memcpy(d + o, u8, (size_t)k);
        o += (uint32_t)k;
    }
    GRET(1);
}
RT_GUI_API(rt_api_char_to_oem_a) {
    if (!GP(0) || !GP(1)) { g_last_error = 87; GRET(0); return; }
    if (GP(0) != GP(1)) memmove(GP(1), GP(0), strlen((const char *)GP(0)) + 1);
    GRET(1);
}
