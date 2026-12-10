/* ============================ MessageBox ============================
   In a GUI app MessageBox is a modal dialog like Windows': the owner is disabled and the
   message loop keeps running (timers, painting, other threads' windows). It has the icon, the
   word-wrapped text and the buttons the style asks for. ROSETTOST_HEADLESS_MSGBOX prints the
   text and returns the default answer, as the alert version does, for automated runs. */

#define MB_TYPEMASK 0x0Fu
#define MB_ICONMASK 0xF0u
#define MB_DEFMASK 0xF00u
#define MB_ICONHAND 0x10u
#define MB_ICONQUESTION 0x20u
#define MB_ICONEXCLAMATION 0x30u
#define MB_ICONASTERISK 0x40u
#define MB_USERICON 0x80u
#define MB_SYSTEMMODAL 0x1000u
#define MB_TASKMODAL 0x2000u
#define MB_HELP 0x4000u
#define MB_SETFOREGROUND 0x10000u
#define MB_TOPMOST 0x40000u
#define MB_RIGHT 0x80000u

static void rt_fill_logfont(uint8_t *lf, int height, int weight, bool wide); /* api.c */

typedef struct { uint32_t style; int ids[4]; int nbtn; bool has_cancel; uint64_t icon_hinst; uint64_t icon_name; uint64_t help_ctx, help_cb; } RtMsgBox;

static void rt_msgbox_buttons(uint32_t style, int *ids, int *n) {
    switch (style & MB_TYPEMASK) {
    case 1: ids[0] = 1; ids[1] = 2; *n = 2; break;                   /* MB_OKCANCEL */
    case 2: ids[0] = 3; ids[1] = 4; ids[2] = 5; *n = 3; break;       /* MB_ABORTRETRYIGNORE */
    case 3: ids[0] = 6; ids[1] = 7; ids[2] = 2; *n = 3; break;       /* MB_YESNOCANCEL */
    case 4: ids[0] = 6; ids[1] = 7; *n = 2; break;                   /* MB_YESNO */
    case 5: ids[0] = 4; ids[1] = 2; *n = 2; break;                   /* MB_RETRYCANCEL */
    case 6: ids[0] = 2; ids[1] = 10; ids[2] = 11; *n = 3; break;     /* MB_CANCELTRYCONTINUE */
    default: ids[0] = 1; *n = 1; break;                              /* MB_OK */
    }
}
static const char *rt_msgbox_label(int id) {
    switch (id) {
    case 1: return "OK"; case 2: return "Cancel"; case 3: return "&Abort"; case 4: return "&Retry"; case 5: return "&Ignore";
    case 6: return "&Yes"; case 7: return "&No"; case 9: return "Help"; case 10: return "&Try Again"; case 11: return "&Continue";
    default: return "";
    }
}

/* The icon, drawn the Windows way: a red circle with a cross, a yellow triangle with an
   exclamation mark, or a blue circle with "i" or "?". */
static void rt_msgbox_draw_icon(uint64_t hdc, RtRect r, uint32_t kind) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(hdc);
    if (!dc) { rt_gdi_unlock(); return; }
    RtPaint p; memset(&p, 0, sizeof(p)); p.kind = 1; p.scale = dc->surf ? dc->surf->scale : 1;
    if (kind == MB_ICONEXCLAMATION) {
        p.color = 0xFFCC00u;
        RtPtF tri[3] = { rt_dc_dev_ptf(dc, (r.l + r.r) / 2.0, r.t + 1), rt_dc_dev_ptf(dc, r.r - 1, r.b - 2), rt_dc_dev_ptf(dc, r.l + 1, r.b - 2) };
        int n = 3;
        rt_fill_polys(dc, tri, &n, 1, false, &p, 13);
    } else {
        p.color = kind == MB_ICONHAND ? 0xE81123u : 0x1C6FD3u;
        RtPtF pts[64];
        int n = rt_ellipse_pts(dc, r.l, r.t, r.r, r.b, pts, 64);
        rt_fill_polys(dc, pts, &n, 1, false, &p, 13);
    }
    rt_gdi_unlock();
    const uint16_t *glyph = kind == MB_ICONHAND ? (const uint16_t *)u"×" : kind == MB_ICONQUESTION ? (const uint16_t *)u"?" : kind == MB_ICONEXCLAMATION ? (const uint16_t *)u"!" : (const uint16_t *)u"i";
    uint8_t lf[92]; memset(lf, 0, sizeof(lf));
    int32_t h = -(r.b - r.t) * (kind == MB_ICONHAND ? 4 : 3) / 5; int32_t wt = 700;
    memcpy(lf, &h, 4); memcpy(lf + 16, &wt, 4);
    const uint16_t face[] = u"Arial"; memcpy(lf + 28, face, sizeof(face));
    uint64_t f = rt_font_create(lf);
    uint64_t of = rt_gdi_select(hdc, f);
    rt_hdc_bk_mode(hdc, 1);
    rt_hdc_text_color(hdc, kind == MB_ICONEXCLAMATION ? 0x000000u : 0xFFFFFFu);
    RtRect tr = r;
    if (kind == MB_ICONEXCLAMATION) tr.t += (r.b - r.t) / 8;
    rt_gdi_draw_text(hdc, glyph, -1, &tr, RT_DT_CENTER | RT_DT_VCENTER | RT_DT_SINGLELINE | RT_DT_NOPREFIX, 0);
    rt_gdi_select(hdc, of);
    rt_gdi_delete(f);
}

RT_GUI_API(rt_msgbox_dlgproc) {
    uint64_t hwnd = GA(0), wp = GA(2), lp = GA(3);
    uint32_t msg = GU(1);
    RtWnd *w = rt_wnd(hwnd);
    RtMsgBox *mb = w ? (RtMsgBox *)(uintptr_t)w->userdata : NULL;
    if (!mb) { GRET(0); return; }
    switch (msg) {
    case WM_INITDIALOG: GRET(1); return;
    case WM_CTLCOLORSTATIC:
        /* the text and the icon sit on the white message area */
        rt_hdc_bk_color(wp, 0xFFFFFFu);
        rt_hdc_text_color(wp, 0x000000u);
        GRET(rt_gdi_stock(0));
        return;
    case WM_DRAWITEM: {
        const uint8_t *dis = (const uint8_t *)(uintptr_t)lp;
        uint64_t hdc; memcpy(&hdc, dis + 32, 8);
        RtRect r = rt_rect_read(dis + 40);
        rt_msgbox_draw_icon(hdc, r, mb->style & MB_ICONMASK);
        GRET(1);
        return;
    }
    case WM_COMMAND: {
        int id = RT_LOWORD(wp);
        if (id == 2 && !mb->has_cancel) {
            /* Esc and the close box: IDOK for an OK button with at most Help beside it, nothing otherwise */
            if (mb->ids[0] == 1 && (mb->nbtn == 1 || (mb->nbtn == 2 && mb->ids[1] == 9))) id = 1; else { GRET(1); return; }
        }
        for (int i = 0; i < mb->nbtn; i++) if (mb->ids[i] == id) { RtWnd *dw = rt_wnd(hwnd); if (dw) { RtDialog *dl = rt_dlg(dw); dl->ended = true; dl->result = (uint64_t)id; rt_wnd_show(dw, 0); rt_msg_post(hwnd, WM_NULL, 0, 0); } }
        if (id == 9) {
            /* HELPINFO: cbSize, iContextType (HELPINFO_WINDOW), iCtrlId, hItemHandle 16, dwContextId 24, MousePos 32 */
            uint8_t hi[40]; memset(hi, 0, sizeof(hi));
            uint32_t cb = sizeof(hi), type = 1, ctl = 9;
            memcpy(hi, &cb, 4); memcpy(hi + 4, &type, 4); memcpy(hi + 8, &ctl, 4); memcpy(hi + 16, &hwnd, 8); memcpy(hi + 24, &mb->help_ctx, 8);
            int32_t pt[2] = { (int32_t)g_cursor_x, (int32_t)g_cursor_y }; memcpy(hi + 32, pt, 8);
            RtWnd *dw = rt_wnd(hwnd);
            if (mb->help_cb) { /* MessageBoxIndirect's callback */
#ifdef RT_ARCH_X86
                rt_x86_gui_call_struct(mb->help_cb, "Sddhzdd", (uint64_t)(uintptr_t)hi); /* the WM_HELP layout */
#else
                uint64_t a = (uint64_t)(uintptr_t)hi;
                rt_gui_call(mb->help_cb, 1, &a);
#endif
            }
            else if (dw && dw->owner) rt_msg_send(dw->owner, WM_HELP, 0, (uint64_t)(uintptr_t)hi, true);
        }
        GRET(1);
        return;
    }
    default: GRET(0); return;
    }
}

static int rt_msgbox_help(uint64_t owner, const uint16_t *text, const uint16_t *caption, uint32_t style, uint64_t icon_hinst, uint64_t icon_name, uint64_t help_ctx, uint64_t help_cb) {
    if (getenv("ROSETTOST_HEADLESS_MSGBOX")) {
        char *t = rt_gui_w2a(text ? text : (const uint16_t *)u"", -1);
        char *cap = caption ? rt_gui_w2a(caption, -1) : NULL;
        printf("[MessageBox] %s: %s\n", cap ? cap : "Error", t); fflush(stdout);
        free(t); free(cap);
        int ids[4], n; rt_msgbox_buttons(style, ids, &n);
        int def = (int)((style & MB_DEFMASK) >> 8);
        return ids[def < n ? def : 0];
    }
    if (owner && !rt_wnd(owner)) owner = 0;
    RtMsgBox mb; memset(&mb, 0, sizeof(mb));
    mb.style = style; mb.icon_hinst = icon_hinst; mb.icon_name = icon_name; mb.help_ctx = help_ctx; mb.help_cb = help_cb;
    rt_msgbox_buttons(style, mb.ids, &mb.nbtn);
    if (style & MB_HELP) mb.ids[mb.nbtn++] = 9;
    for (int i = 0; i < mb.nbtn; i++) if (mb.ids[i] == 2) mb.has_cancel = true;
    /* measure */
    uint64_t font = 0;
    {
        uint8_t lf[92]; rt_fill_logfont(lf, -12, 400, true);
        font = rt_font_create(lf);
    }
    uint64_t hdc = rt_wnd_get_dc(0, false, NULL, false);
    rt_gdi_select(hdc, font);
    int fh = rt_hdc_font_height(hdc);
    RtRect tr = rt_rect(0, 0, 400, 0);
    rt_gdi_draw_text(hdc, text ? text : (const uint16_t *)u"", -1, &tr, RT_DT_WORDBREAK | RT_DT_CALCRECT | RT_DT_EXPANDTABS | RT_DT_NOPREFIX, 0);
    int bw = 75, bh = 23, gap = 10;
    int btn_text_max = 0;
    for (int i = 0; i < mb.nbtn; i++) {
        uint16_t *lw = rt_gui_a2w(rt_msgbox_label(mb.ids[i]), -1);
        RtRect lr = rt_rect(0, 0, 0, 0);
        rt_gdi_draw_text(hdc, lw, -1, &lr, RT_DT_SINGLELINE | RT_DT_CALCRECT, 0);
        btn_text_max = RT_MAX(btn_text_max, lr.r - lr.l);
        free(lw);
    }
    rt_wnd_release_dc(0, hdc);
    bw = RT_MAX(bw, btn_text_max + 20);
    bool icon = (style & MB_ICONMASK) != 0;
    int icon_sz = 32, margin = 24;
    int text_x = margin + (icon ? icon_sz + 16 : 0);
    int text_w = RT_MAX(tr.r - tr.l, 1), text_h = RT_MAX(tr.b - tr.t, fh);
    int top_h = RT_MAX(text_h, icon ? icon_sz : 0);
    int buttons_w = mb.nbtn * bw + (mb.nbtn - 1) * gap;
    int cw = RT_MAX(text_x + text_w + margin, buttons_w + 2 * 12);
    int band = bh + 2 * 11;
    int ch = margin + top_h + margin + band;
    /* the window: the dialog class with a caption */
    uint32_t wstyle = WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | WS_CLIPCHILDREN;
    uint8_t r16[16]; rt_rect_write(r16, rt_rect(0, 0, cw, ch));
    rt_adjust_window_rect(r16, wstyle, false, WS_EX_DLGMODALFRAME);
    RtRect wr = rt_rect_read(r16);
    int ww = wr.r - wr.l, wh = wr.b - wr.t;
    RtRect area; rt_screen_work_area(&area);
    RtRect ref = area;
    RtWnd *ow = rt_wnd(owner);
    RtWnd *otop = ow ? rt_wnd_top(ow) : NULL;
    if (otop && (otop->style & WS_VISIBLE)) ref = otop->wr;
    int x = (ref.l + ref.r - ww) / 2, y = (ref.t + ref.b - wh) / 2;
    x = RT_MAX(area.l, RT_MIN(x, area.r - ww)); y = RT_MAX(area.t, RT_MIN(y, area.b - wh));
    const uint16_t cls[] = u"#32770";
    uint64_t hdlg = rt_wnd_create(WS_EX_DLGMODALFRAME | ((style & (MB_TOPMOST | MB_SYSTEMMODAL)) ? WS_EX_TOPMOST : 0), cls, 0,
                                  caption ? caption : (const uint16_t *)u"Error", wstyle, x, y, ww, wh, otop ? otop->hwnd : 0, 0, 0, 0, true, 0, 0);
    RtWnd *dw = rt_wnd(hdlg);
    if (!dw) { rt_gdi_delete(font); return 0; }
    dw->is_dialog = true;
    RtDialog *dl = rt_dlg(dw);
    uint64_t proc = rt_gui_native_addr(rt_msgbox_dlgproc);
    rt_dlg_set_slot(dw, 1, proc);
    dl->proc_unicode = true;
    dl->modal = true;
    dl->font = font; dl->own_font = true;
    dw->userdata = (uint64_t)(uintptr_t)&mb;
    /* the white message area above the button band, as Windows draws it */
    const uint16_t st[] = u"Static";
    uint64_t white = rt_wnd_create(0, st, 0, NULL, WS_CHILD | WS_VISIBLE | SS_WHITERECT, 0, 0, cw, ch - band, hdlg, 0xFFFF, 0, 0, true, 0, 0);
    (void)white;
    if (icon) rt_wnd_create(0, st, 0, NULL, WS_CHILD | WS_VISIBLE | SS_OWNERDRAW, margin, margin + (top_h - icon_sz) / 2, icon_sz, icon_sz, hdlg, 20, 0, 0, true, 0, 0);
    uint64_t ht = rt_wnd_create(0, st, 0, text, WS_CHILD | WS_VISIBLE | SS_NOPREFIX | SS_LEFT, text_x, margin + (top_h - text_h) / 2, text_w + 2, text_h, hdlg, 0xFFFF, 0, 0, true, 0, 0);
    if (ht) { rt_msg_send(ht, WM_SETFONT, font, 0, true); RtWnd *tw = rt_wnd(ht); if (tw) tw->userdata = 1; }
    int bx = cw - 12 - buttons_w, by = ch - band + 11;
    int def = (int)((style & MB_DEFMASK) >> 8);
    if (def >= mb.nbtn) def = 0;
    uint64_t defbtn = 0;
    for (int i = 0; i < mb.nbtn; i++) {
        uint16_t *lw = rt_gui_a2w(rt_msgbox_label(mb.ids[i]), -1);
        uint64_t hb = rt_wnd_create(0, (const uint16_t *)u"Button", 0, lw, WS_CHILD | WS_VISIBLE | WS_TABSTOP | (i == 0 ? WS_GROUP : 0) | (i == def ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON),
                                    bx + i * (bw + gap), by, bw, bh, hdlg, (uint64_t)mb.ids[i], 0, 0, true, 0, 0);
        free(lw);
        if (hb) rt_msg_send(hb, WM_SETFONT, font, 0, true);
        if (i == def) defbtn = hb;
    }
    dl->defid = (uint32_t)mb.ids[def];
    dl->saved_focus = defbtn;
    if (style & MB_SETFOREGROUND) rt_wnd_activate(hdlg, false);
    rt_platform_beep();
    rt_wnd_show(dw, 1);
    if (defbtn) rt_dlg_set_focus(hdlg, defbtn);
    int r = (int)rt_dlg_modal(hdlg, otop ? otop->hwnd : 0);
    return r;
}

static int rt_msgbox(uint64_t owner, const uint16_t *text, const uint16_t *caption, uint32_t style, uint64_t icon_hinst, uint64_t icon_name) {
    return rt_msgbox_help(owner, text, caption, style, icon_hinst, icon_name, 0, 0);
}

/* Overrides of the alert MessageBox (used when the app has windows). */
RT_GUI_API(rt_api_message_box_a) {
    uint16_t *t = rt_arg_wstr(GA(1), false), *cap = rt_arg_wstr(GA(2), false);
    GRET(rt_msgbox(GA(0), t, cap, GU(3), 0, 0));
    free(t); free(cap);
}
RT_GUI_API(rt_api_message_box_w) { GRET(rt_msgbox(GA(0), (const uint16_t *)GP(1), (const uint16_t *)GP(2), GU(3), 0, 0)); }
RT_GUI_API(rt_api_message_box_ex_a) {
    uint16_t *t = rt_arg_wstr(GA(1), false), *cap = rt_arg_wstr(GA(2), false);
    GRET(rt_msgbox(GA(0), t, cap, GU(3), 0, 0));
    free(t); free(cap);
}
RT_GUI_API(rt_api_message_box_ex_w) { GRET(rt_msgbox(GA(0), (const uint16_t *)GP(1), (const uint16_t *)GP(2), GU(3), 0, 0)); }
/* MSGBOXPARAMS: cbSize 0, hwndOwner 8, hInstance 16, lpszText 24, lpszCaption 32, dwStyle 40,
   lpszIcon 48, dwContextHelpId 56, lpfnMsgBoxCallback 64, dwLanguageId 72 */
static int rt_msgbox_indirect(const uint8_t *p, bool wide) {
    if (!p) { g_last_error = 87; return 0; }
    uint64_t owner, hinst, text, cap, icon; uint32_t style;
    memcpy(&owner, p + 8, 8); memcpy(&hinst, p + 16, 8); memcpy(&text, p + 24, 8); memcpy(&cap, p + 32, 8);
    memcpy(&style, p + 40, 4); memcpy(&icon, p + 48, 8);
    uint64_t help_ctx, help_cb; memcpy(&help_ctx, p + 56, 8); memcpy(&help_cb, p + 64, 8);
    uint16_t *t = rt_arg_wstr(text, wide), *c = rt_arg_wstr(cap, wide);
    if (style & MB_USERICON) style = (style & ~MB_ICONMASK) | MB_ICONASTERISK; /* shortcut: a user icon shows the information icon; draw the resource icon once DrawIconEx can */
    int r = rt_msgbox_help(owner, t, c, style, hinst, icon, help_ctx, help_cb);
    free(t); free(c);
    return r;
}
RT_GUI_API(rt_api_message_box_indirect_a) { GRET(rt_msgbox_indirect(GP(0), false)); }
RT_GUI_API(rt_api_message_box_indirect_w) { GRET(rt_msgbox_indirect(GP(0), true)); }
