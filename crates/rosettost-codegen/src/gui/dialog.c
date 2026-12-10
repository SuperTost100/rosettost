/* ============================ Dialogs ============================
   Dialogs are built from DLGTEMPLATE / DLGTEMPLATEEX resources or memory templates, in dialog
   units of the dialog's font. The dialog window class (#32770) is DefDlgProc, which calls the
   dialog procedure first and does the default processing when it returns FALSE. Modal dialogs
   disable their owner and run their own message loop with IsDialogMessage, which gives the
   keyboard interface: Tab and Shift+Tab, arrow keys within groups, Enter for the default
   button, Esc for IDCANCEL and mnemonics. */

#define DS_ABSALIGN 0x01u
#define DS_SYSMODAL 0x02u
#define DS_LOCALEDIT 0x20u
#define DS_SETFONT 0x40u
#define DS_MODALFRAME 0x80u
#define DS_NOIDLEMSG 0x100u
#define DS_SETFOREGROUND 0x200u
#define DS_3DLOOK 0x0004u
#define DS_FIXEDSYS 0x0008u
#define DS_NOFAILCREATE 0x0010u
#define DS_CONTROL 0x0400u
#define DS_CENTER 0x0800u
#define DS_CENTERMOUSE 0x1000u
#define DS_CONTEXTHELP 0x2000u
#define DS_SHELLFONT (DS_SETFONT | DS_FIXEDSYS)
#define DM_GETDEFID (WM_USER + 0)
#define DM_SETDEFID (WM_USER + 1)
#define DM_REPOSITION (WM_USER + 2)
#define DC_HASDEFID 0x534Bu
#define WM_NEXTDLGCTL 0x0028u
#define IDOK 1
#define IDCANCEL 2

typedef struct {
    uint64_t font;
    bool own_font;
    uint64_t saved_focus;
    uint32_t defid;
    bool proc_unicode;
    bool modal;
    bool ended;
    uint64_t result;
    int base_x, base_y;
    bool in_init;
} RtDialog;

/* The dialog state of a window that uses DefDlgProc (created lazily). */
static RtDialog *rt_dlg(RtWnd *w) {
    if (!w) return NULL;
    if (!w->is_dialog) return NULL;
    if (!w->ctl) { RtDialog *d = (RtDialog *)rt_gui_xalloc(sizeof(RtDialog)); d->defid = IDOK; w->ctl = d; w->ctl_free = rt_gui_free; }
    return (RtDialog *)w->ctl;
}

/* Dialog base units of a font: the average width of the alphabet and the cell height. */
static void rt_dlg_base_units(uint64_t hfont, int *bx, int *by) {
    uint64_t hdc = rt_wnd_get_dc(0, false, NULL, false);
    rt_gdi_select(hdc, hfont ? hfont : rt_gdi_stock(13));
    static const uint16_t abc[] = u"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    int32_t cx = 0, cy = 0;
    rt_gdi_text_extent(hdc, abc, 52, &cx, &cy);
    *bx = (cx / 26 + 1) / 2;
    *by = cy;
    if (*bx <= 0) *bx = 6;
    if (*by <= 0) *by = 13;
    rt_wnd_release_dc(0, hdc);
}

/* ---- navigation ---- */
static bool rt_dlg_tabbable(RtWnd *c) { return c && (c->style & WS_VISIBLE) && !(c->style & WS_DISABLED) && (c->style & WS_TABSTOP); }
static bool rt_dlg_usable(RtWnd *c) { return c && (c->style & WS_VISIBLE) && !(c->style & WS_DISABLED); }

/* The children of `hdlg` in z-order, descending into WS_EX_CONTROLPARENT children. */
static int rt_dlg_controls(uint64_t hdlg, uint64_t *out, int max) {
    int n = 0;
    uint64_t kids[1024];
    int k = rt_wnd_children(hdlg, kids, 1024, false);
    for (int i = 0; i < k && n < max; i++) {
        RtWnd *c = rt_wnd(kids[i]);
        if (!c) continue;
        if ((c->exstyle & WS_EX_CONTROLPARENT) && (c->style & WS_VISIBLE) && !(c->style & WS_DISABLED)) n += rt_dlg_controls(kids[i], out + n, max - n);
        else out[n++] = kids[i];
    }
    return n;
}

static uint64_t rt_dlg_next_tab(uint64_t hdlg, uint64_t hctl, bool prev) {
    uint64_t list[1024];
    int n = rt_dlg_controls(hdlg, list, 1024);
    if (!n) return 0;
    int at = -1;
    for (int i = 0; i < n; i++) if (list[i] == hctl) at = i;
    for (int k = 1; k <= n; k++) {
        int i = at < 0 ? (prev ? n - k : k - 1) : ((at + (prev ? -k : k)) % n + n) % n;
        if (rt_dlg_tabbable(rt_wnd(list[i]))) return list[i];
    }
    return hctl;
}

/* GetNextDlgGroupItem: the next (or previous) control of hctl's group, wrapping within it. */
static uint64_t rt_dlg_next_group_item(uint64_t hdlg, uint64_t hctl, bool prev) {
    uint64_t list[1024];
    int n = rt_dlg_controls(hdlg, list, 1024);
    if (!n) return 0;
    int at = -1;
    for (int i = 0; i < n; i++) if (list[i] == hctl) at = i;
    if (at < 0) return list[0];
    /* the group: from the last WS_GROUP at or before `at` to before the next WS_GROUP */
    int start = at;
    while (start > 0 && !(rt_wnd(list[start]) && (rt_wnd(list[start])->style & WS_GROUP))) start--;
    int end = at + 1;
    while (end < n && !(rt_wnd(list[end]) && (rt_wnd(list[end])->style & WS_GROUP))) end++;
    int len = end - start;
    for (int k = 1; k <= len; k++) {
        int i = start + (((at - start) + (prev ? -k : k)) % len + len) % len;
        if (rt_dlg_usable(rt_wnd(list[i]))) return list[i];
    }
    return hctl;
}

static uint64_t rt_dlg_default_button(uint64_t hdlg) {
    RtWnd *d = rt_wnd(hdlg);
    RtDialog *dl = rt_dlg(d);
    return dl ? rt_dlg_item(hdlg, (int)dl->defid) : 0;
}

/* Move the focus to `hctl` in dialog `hdlg`: a default push button that gets the focus
   becomes the default, and an edit control gets its text selected. */
static void rt_dlg_set_focus(uint64_t hdlg, uint64_t hctl) {
    RtWnd *c = rt_wnd(hctl);
    if (!c) return;
    uint64_t code = rt_msg_send(hctl, WM_GETDLGCODE, 0, 0, true);
    rt_wnd_set_focus(hctl);
    if (code & DLGC_HASSETSEL) rt_msg_send(hctl, 0x00B1, 0, (uint64_t)-1, true); /* EM_SETSEL all */
    /* the default button follows the focus between push buttons */
    RtDialog *dl = rt_dlg(rt_wnd(hdlg));
    if (dl) {
        uint64_t def = rt_dlg_item(hdlg, (int)dl->defid);
        if (code & (DLGC_DEFPUSHBUTTON | DLGC_UNDEFPUSHBUTTON)) {
            if (def && def != hctl) rt_msg_send(def, BM_SETSTYLE, BS_PUSHBUTTON, 1, true);
            rt_msg_send(hctl, BM_SETSTYLE, BS_DEFPUSHBUTTON, 1, true);
        } else if (def) {
            RtWnd *dw = rt_wnd(def);
            if (dw && (dw->style & BS_TYPEMASK) == BS_PUSHBUTTON) rt_msg_send(def, BM_SETSTYLE, BS_DEFPUSHBUTTON, 1, true);
            /* other push buttons lose the default look */
            uint64_t list[1024]; int n = rt_dlg_controls(hdlg, list, 1024);
            for (int i = 0; i < n; i++) {
                if (list[i] == def) continue;
                RtWnd *bw = rt_wnd(list[i]);
                if (bw && rt_builtin_proc_fn(bw->proc) == rt_button_proc && (bw->style & BS_TYPEMASK) == BS_DEFPUSHBUTTON) rt_msg_send(list[i], BM_SETSTYLE, BS_PUSHBUTTON, 1, true);
            }
        }
    }
}

/* ---- DefDlgProc ---- */
/* Slot `i` of the dialog's DWLP_ values (see RT_GUEST_PTR_SIZE), sign-extended like LONG_PTR. */
static uint64_t rt_dlg_slot(RtWnd *w, int i) {
    if (!w || w->nextra < (i + 1) * RT_GUEST_PTR_SIZE) return 0;
    if (RT_GUEST_PTR_SIZE == 4) { int32_t v; memcpy(&v, w->extra + 4 * i, 4); return (uint64_t)(int64_t)v; }
    uint64_t v; memcpy(&v, w->extra + 8 * i, 8); return v;
}
static void rt_dlg_set_slot(RtWnd *w, int i, uint64_t v) {
    if (w && w->nextra >= (i + 1) * RT_GUEST_PTR_SIZE) memcpy(w->extra + RT_GUEST_PTR_SIZE * i, &v, RT_GUEST_PTR_SIZE);
}
static uint64_t rt_dlg_msgresult(RtWnd *w) { return rt_dlg_slot(w, 0); }
static uint64_t rt_dlg_proc_of(RtWnd *w) { return rt_dlg_slot(w, 1); }

static uint64_t rt_defdlg(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp, bool unicode) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) return 0;
    w->is_dialog = true;
    RtDialog *dl = rt_dlg(w);
    uint64_t proc = rt_dlg_proc_of(w);
    if (proc) {
        rt_dlg_set_slot(w, 0, 0);
        uint64_t r = rt_call_proc_conv(proc, dl ? dl->proc_unicode : unicode, hwnd, msg, wp, lp, unicode);
        w = rt_wnd(hwnd);
        if (!w) return r;
        if ((uint32_t)r) {
            switch (msg) {
            case WM_CTLCOLORMSGBOX: case WM_CTLCOLOREDIT: case WM_CTLCOLORLISTBOX: case WM_CTLCOLORBTN:
            case WM_CTLCOLORDLG: case WM_CTLCOLORSCROLLBAR: case WM_CTLCOLORSTATIC:
            case WM_COMPAREITEM: case WM_VKEYTOITEM: case WM_CHARTOITEM: case 0x0037: /* WM_QUERYDRAGICON */
            case WM_INITDIALOG:
                return r;
            default:
                return rt_dlg_msgresult(w);
            }
        }
    }
    dl = rt_dlg(w);
    switch (msg) {
    case WM_ERASEBKGND: {
        uint64_t br = rt_msg_send(hwnd, WM_CTLCOLORDLG, wp, hwnd, true);
        if (!br) br = rt_gui_sys_color_brush(15);
        rt_gdi_fill_rect(wp, rt_rect(0, 0, w->cr.r - w->cr.l, w->cr.b - w->cr.t), br);
        return 1;
    }
    case WM_CTLCOLORMSGBOX: case WM_CTLCOLOREDIT: case WM_CTLCOLORLISTBOX: case WM_CTLCOLORBTN:
    case WM_CTLCOLORDLG: case WM_CTLCOLORSCROLLBAR: case WM_CTLCOLORSTATIC:
        return rt_def_ctlcolor(msg, wp);
    case WM_SETFONT: if (dl) { dl->font = wp; rt_dlg_base_units(wp, &dl->base_x, &dl->base_y); } return 0;
    case WM_GETFONT: return dl ? dl->font : 0;
    case WM_SHOWWINDOW:
        if (!wp && dl && g_focus && rt_wnd_is_descendant(g_focus, hwnd)) dl->saved_focus = g_focus;
        return rt_def_window_proc(hwnd, msg, wp, lp, unicode);
    case WM_ACTIVATE:
        if (RT_LOWORD(wp) == 0) { if (dl && g_focus && rt_wnd_is_descendant(g_focus, hwnd)) dl->saved_focus = g_focus; }
        else if (dl) {
            uint64_t f = (dl->saved_focus && rt_wnd(dl->saved_focus)) ? dl->saved_focus : rt_dlg_next_tab(hwnd, 0, false);
            if (f) rt_dlg_set_focus(hwnd, f); else rt_wnd_set_focus(hwnd);
        }
        return 0;
    case WM_SETFOCUS:
        if (dl) {
            uint64_t f = (dl->saved_focus && rt_wnd(dl->saved_focus)) ? dl->saved_focus : rt_dlg_next_tab(hwnd, 0, false);
            if (f && f != hwnd) rt_dlg_set_focus(hwnd, f);
        }
        return 0;
    case WM_CLOSE: {
        uint64_t cancel = rt_dlg_item(hwnd, IDCANCEL);
        RtWnd *cw = rt_wnd(cancel);
        if (cw && (cw->style & WS_DISABLED)) { rt_platform_beep(); return 0; }
        rt_msg_post(hwnd, WM_COMMAND, RT_MAKELONG(IDCANCEL, 0), cancel);
        return 0;
    }
    case WM_NEXTDLGCTL: {
        uint64_t target;
        if (lp) target = wp;
        else target = rt_dlg_next_tab(hwnd, g_focus && rt_wnd_is_descendant(g_focus, hwnd) ? g_focus : 0, wp != 0);
        if (target && rt_wnd(target)) rt_dlg_set_focus(hwnd, target);
        return 0;
    }
    case DM_GETDEFID: {
        uint64_t def = dl ? rt_dlg_item(hwnd, (int)dl->defid) : 0;
        return (dl && def) ? RT_MAKELONG(dl->defid, DC_HASDEFID) : 0;
    }
    case DM_SETDEFID: {
        if (!dl) return 0;
        uint64_t old = rt_dlg_item(hwnd, (int)dl->defid);
        if (old) { RtWnd *ow = rt_wnd(old); if (ow && (ow->style & BS_TYPEMASK) == BS_DEFPUSHBUTTON) rt_msg_send(old, BM_SETSTYLE, BS_PUSHBUTTON, 1, true); }
        /* the button's procedure may have destroyed the dialog */
        if (!(w = rt_wnd(hwnd)) || !(dl = rt_dlg(w))) return 0;
        dl->defid = (uint32_t)wp;
        uint64_t nw = rt_dlg_item(hwnd, (int)wp);
        if (nw) { RtWnd *nn = rt_wnd(nw); if (nn && (nn->style & BS_TYPEMASK) == BS_PUSHBUTTON) rt_msg_send(nw, BM_SETSTYLE, BS_DEFPUSHBUTTON, 1, true); }
        return 1;
    }
    case DM_REPOSITION: return 0;
    case WM_NCDESTROY:
        if (dl && dl->own_font && dl->font) rt_gdi_delete(dl->font);
        return rt_def_window_proc(hwnd, msg, wp, lp, unicode);
    case WM_GETDLGCODE: return 0;
    case WM_INITDIALOG: return 0;
    default: return rt_def_window_proc(hwnd, msg, wp, lp, unicode);
    }
}

RT_BUILTIN_WNDPROC(rt_dialog_proc)
static uint64_t rt_dialog_proc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) { return rt_defdlg(hwnd, msg, wp, lp, true); }

RT_GUI_API(rt_api_def_dlg_proc_a) { GRET(rt_defdlg(GA(0), GU(1), GA(2), GA(3), false)); }
RT_GUI_API(rt_api_def_dlg_proc_w) { GRET(rt_defdlg(GA(0), GU(1), GA(2), GA(3), true)); }

/* ---- templates ---- */
/* A "sz_Or_Ord" field: 0x0000 none, 0xFFFF + ordinal, or a NUL-terminated string. */
static const uint8_t *rt_dlg_sz_or_ord(const uint8_t *p, uint16_t *ord, const uint16_t **str) {
    uint16_t v; memcpy(&v, p, 2);
    *ord = 0; *str = NULL;
    if (v == 0) return p + 2;
    if (v == 0xFFFF) { memcpy(ord, p + 2, 2); return p + 4; }
    *str = (const uint16_t *)(const void *)p;
    size_t n = 0; while (((const uint16_t *)(const void *)p)[n]) n++;
    return p + 2 * (n + 1);
}
static const uint8_t *rt_align4(const uint8_t *p, const uint8_t *base) { return base + (((size_t)(p - base) + 3) & ~(size_t)3); }

static uint64_t rt_dlg_create(uint64_t hinst, const uint8_t *tmpl, uint64_t owner, uint64_t dlgproc, uint64_t param, bool unicode, bool modal) {
    if (!tmpl) { g_last_error = 87; return 0; }
    const uint8_t *p = tmpl;
    uint16_t ver, sig; memcpy(&ver, p, 2); memcpy(&sig, p + 2, 2);
    bool ex = ver == 1 && sig == 0xFFFF;
    uint32_t style, exstyle; uint16_t count; int16_t x, y, cx, cy;
    if (ex) {
        memcpy(&exstyle, p + 8, 4); memcpy(&style, p + 12, 4); memcpy(&count, p + 16, 2);
        memcpy(&x, p + 18, 2); memcpy(&y, p + 20, 2); memcpy(&cx, p + 22, 2); memcpy(&cy, p + 24, 2);
        p += 26;
    } else {
        memcpy(&style, p, 4); memcpy(&exstyle, p + 4, 4); memcpy(&count, p + 8, 2);
        memcpy(&x, p + 10, 2); memcpy(&y, p + 12, 2); memcpy(&cx, p + 14, 2); memcpy(&cy, p + 16, 2);
        p += 18;
    }
    uint16_t menu_ord, cls_ord, dummy; const uint16_t *menu_s, *cls_s, *title, *face = NULL;
    p = rt_dlg_sz_or_ord(p, &menu_ord, &menu_s);
    p = rt_dlg_sz_or_ord(p, &cls_ord, &cls_s);
    p = rt_dlg_sz_or_ord(p, &dummy, &title);
    uint16_t pt = 0, weight = 400; uint8_t italic = 0, charset = 1;
    if (style & DS_SETFONT) {
        memcpy(&pt, p, 2); p += 2;
        if (ex) { memcpy(&weight, p, 2); italic = p[2]; charset = p[3]; p += 4; }
        uint16_t fo; p = rt_dlg_sz_or_ord(p, &fo, &face);
    }
    /* the font */
    uint64_t font = 0;
    bool own_font = false;
    if (style & DS_SETFONT) {
        uint8_t lf[92]; memset(lf, 0, sizeof(lf));
        int32_t h = pt == 0x7FFF ? -12 : -(int32_t)((pt * 96 + 36) / 72);
        int32_t wt = weight ? weight : 400;
        memcpy(lf, &h, 4); memcpy(lf + 16, &wt, 4); lf[20] = italic; lf[23] = charset;
        if (face) { size_t n = RT_MIN(rt_wcslen16(face), (size_t)31); memcpy(lf + 28, face, n * 2); }
        font = rt_font_create(lf);
        own_font = true;
    }
    int bx, by;
    rt_dlg_base_units(font, &bx, &by);
#define RT_DLU_X(v) (((int)(v) * bx + 2) / 4)
#define RT_DLU_Y(v) (((int)(v) * by + 4) / 8)
    /* the window */
    RtRect rc = rt_rect(0, 0, RT_DLU_X(cx), RT_DLU_Y(cy));
    uint32_t wstyle = style & ~(WS_VISIBLE | 0xFFFFu);
    if (style & DS_CONTROL) { wstyle |= WS_CHILD; wstyle &= ~(WS_POPUP | WS_CAPTION | WS_SYSMENU); exstyle |= WS_EX_CONTROLPARENT; }
    uint32_t wex = exstyle | ((style & DS_MODALFRAME) ? WS_EX_DLGMODALFRAME : 0);
    uint8_t r16[16]; rt_rect_write(r16, rc);
    rt_adjust_window_rect(r16, wstyle, false, wex);
    rc = rt_rect_read(r16);
    int px = RT_DLU_X(x), py = RT_DLU_Y(y);
    RtWnd *ow = rt_wnd(owner);
    if (!(style & DS_ABSALIGN) && ow && !(wstyle & WS_CHILD)) { int ox = 0, oy = 0; rt_wnd_client_to_screen(ow, &ox, &oy); px += ox; py += oy; }
    int ww = rc.r - rc.l, wh = rc.b - rc.t;
    if ((style & (DS_CENTER | DS_CENTERMOUSE)) && !(wstyle & WS_CHILD)) {
        RtRect area; rt_screen_work_area(&area);
        RtRect ref = area;
        if (ow && !(style & DS_CENTERMOUSE)) { RtWnd *ot = rt_wnd_top(ow); if (ot && (ot->style & WS_VISIBLE)) ref = ot->wr; }
        px = (ref.l + ref.r - ww) / 2; py = (ref.t + ref.b - wh) / 2;
        if (style & DS_CENTERMOUSE) { px = g_cursor_x - ww / 2; py = g_cursor_y - wh / 2; }
        px = RT_MAX(area.l, RT_MIN(px, area.r - ww)); py = RT_MAX(area.t, RT_MIN(py, area.b - wh));
    } else if (!(wstyle & WS_CHILD)) {
        RtRect area; rt_screen_work_area(&area);
        px = RT_MAX(area.l, RT_MIN(px, area.r - ww)); py = RT_MAX(area.t, RT_MIN(py, area.b - wh));
    } else {
        px += rc.l; py += rc.t;
    }
    const uint16_t dialog_class[] = u"#32770";
    uint64_t hmenu = 0;
    if (menu_ord || menu_s) hmenu = rt_menu_load(hinst, menu_s ? (uint64_t)(uintptr_t)menu_s : menu_ord, true);
    uint64_t hdlg = rt_wnd_create(wex, cls_s ? cls_s : (cls_ord ? NULL : dialog_class), cls_ord, title, wstyle,
                                  px, py, ww, wh, owner, hmenu, hinst, param, unicode, 0, 0);
    RtWnd *dw = rt_wnd(hdlg);
    if (!dw) { if (own_font) rt_gdi_delete(font); return 0; }
    dw->is_dialog = true;
    RtDialog *dl = rt_dlg(dw);
    rt_dlg_set_slot(dw, 1, dlgproc);
    dl->proc_unicode = unicode;
    dl->modal = modal;
    dl->font = font; dl->own_font = own_font;
    dl->base_x = bx; dl->base_y = by;
    if (font) rt_msg_send(hdlg, WM_SETFONT, font, 0, true);
    /* the controls */
    for (uint16_t i = 0; i < count; i++) {
        p = rt_align4(p, tmpl);
        uint32_t cs, cex; int16_t ix, iy, icx, icy; uint32_t id;
        if (ex) {
            memcpy(&cex, p + 4, 4); memcpy(&cs, p + 8, 4);
            memcpy(&ix, p + 12, 2); memcpy(&iy, p + 14, 2); memcpy(&icx, p + 16, 2); memcpy(&icy, p + 18, 2);
            memcpy(&id, p + 20, 4);
            p += 24;
        } else {
            memcpy(&cs, p, 4); memcpy(&cex, p + 4, 4);
            memcpy(&ix, p + 8, 2); memcpy(&iy, p + 10, 2); memcpy(&icx, p + 12, 2); memcpy(&icy, p + 14, 2);
            uint16_t id16; memcpy(&id16, p + 16, 2); id = id16;
            p += 18;
        }
        uint16_t c_ord, t_ord; const uint16_t *c_s, *t_s;
        p = rt_dlg_sz_or_ord(p, &c_ord, &c_s);
        p = rt_dlg_sz_or_ord(p, &t_ord, &t_s);
        uint16_t extra; memcpy(&extra, p, 2); p += 2;
        const uint8_t *data = extra ? p : NULL;
        /* DLGITEMTEMPLATEEX counts the bytes after the size word; DLGITEMTEMPLATE counts the
           size word too */
        p += ex ? extra : (extra > 2 ? extra - 2 : 0);
        static const char *atoms[6] = { "Button", "Edit", "Static", "ListBox", "ScrollBar", "ComboBox" };
        uint16_t cname[64];
        const uint16_t *cls = c_s;
        if (!cls && c_ord >= 0x80 && c_ord <= 0x85) {
            const char *a = atoms[c_ord - 0x80];
            int k = 0; for (; a[k]; k++) cname[k] = (uint16_t)a[k];
            cname[k] = 0;
            cls = cname;
        }
        /* an ordinal title is a resource ID (icons, bitmaps): pass it as "\xFFFF" + ID */
        uint16_t ord_title[3] = { 0xFFFF, t_ord, 0 };
        const uint16_t *ctitle = t_s ? t_s : (t_ord ? ord_title : NULL);
        /* WM_NCCREATE and WM_CREATE get the class and title in CREATESTRUCT */
        uint64_t raw_cls = cls ? (uint64_t)(uintptr_t)cls : c_ord;
        uint64_t hctl = rt_wnd_create(cex | WS_EX_NOPARENTNOTIFY, cls ? cls : (const uint16_t *)u"", cls ? 0 : c_ord, ctitle, cs | WS_CHILD,
                                      RT_DLU_X(ix), RT_DLU_Y(iy), RT_DLU_X(icx), RT_DLU_Y(icy), hdlg, id, hinst,
                                      (uint64_t)(uintptr_t)data, true, raw_cls, (uint64_t)(uintptr_t)ctitle);
        if (!hctl) {
            if (style & DS_NOFAILCREATE) continue;
            /* without DS_NOFAILCREATE the whole dialog fails, as on Windows */
            uint32_t err = g_last_error;
            RT_GUI_TRACE("dialog control %u (class %s) failed to create", (unsigned)id, cls ? "named" : "atom");
            rt_wnd_destroy(hdlg);
            g_last_error = err;
            return 0;
        }
        if (font) rt_msg_send(hctl, WM_SETFONT, font, 0, true);
        /* the first default push button is the dialog's default */
        RtWnd *cw = rt_wnd(hctl);
        if (cw && cls && rt_wcsicmp16(cls, (const uint16_t *)u"Button") == 0 && (cs & BS_TYPEMASK) == BS_DEFPUSHBUTTON) dl->defid = id;
        if (!rt_wnd(hdlg)) return 0;
    }
#undef RT_DLU_X
#undef RT_DLU_Y
    dw = rt_wnd(hdlg);
    if (!dw) return 0;
    dl = rt_dlg(dw);
    uint64_t first = rt_dlg_next_tab(hdlg, 0, false);
    dl->in_init = true;
    uint64_t r = rt_msg_send(hdlg, WM_INITDIALOG, first, param, true);
    dw = rt_wnd(hdlg);
    if (!dw) return 0;
    dl = rt_dlg(dw);
    dl->in_init = false;
    if (r && first && rt_wnd(first)) { dl->saved_focus = first; if (g_focus != first) rt_dlg_set_focus(hdlg, first); }
    else if (g_focus && rt_wnd_is_descendant(g_focus, hdlg)) dl->saved_focus = g_focus;
    if ((style & WS_VISIBLE) && !dl->ended) rt_wnd_show(dw, (wstyle & WS_CHILD) ? 5 : 1);
    return hdlg;
}

/* IsDialogMessage */
static bool rt_is_dialog_message(uint64_t hdlg, const uint8_t *m) {
    RtWnd *d = rt_wnd(hdlg);
    if (!d || !m) return false;
    uint64_t hwnd, wp, lp; uint32_t msg;
    memcpy(&hwnd, m, 8); memcpy(&msg, m + 8, 4); memcpy(&wp, m + 16, 8); memcpy(&lp, m + 24, 8);
    if (hwnd != hdlg && !rt_wnd_is_descendant(hwnd, hdlg)) return false;
    if (rt_hook_any(-1)) { if (rt_hook_call(-1, 0, 0, (uint64_t)(uintptr_t)m, NULL, NULL)) return true; } /* WH_MSGFILTER MSGF_DIALOGBOX */
    uint64_t code = hwnd != hdlg ? rt_msg_send(hwnd, WM_GETDLGCODE, wp, (uint64_t)(uintptr_t)m, true) : 0;
    if (msg == WM_KEYDOWN) {
        switch (wp) {
        case 0x09: /* VK_TAB */
            if (code & (DLGC_WANTTAB | DLGC_WANTMESSAGE)) break;
            {
                bool shift = (rt_key_state(0x10) & 0x8000) != 0;
                uint64_t n = rt_dlg_next_tab(hdlg, g_focus && rt_wnd_is_descendant(g_focus, hdlg) ? g_focus : 0, shift);
                if (n) rt_dlg_set_focus(hdlg, n);
                /* the keyboard is in use: show focus rectangles */
                RtWnd *top = rt_wnd_top(d); if (top) top->ui_state &= ~1u;
                return true;
            }
        case 0x25: case 0x26: case 0x27: case 0x28: /* arrows */
            if (code & (DLGC_WANTARROWS | DLGC_WANTMESSAGE)) break;
            {
                bool prev = wp == 0x25 || wp == 0x26;
                uint64_t n = rt_dlg_next_group_item(hdlg, hwnd, prev);
                if (n && n != hwnd) {
                    rt_dlg_set_focus(hdlg, n);
                    uint64_t nc = rt_msg_send(n, WM_GETDLGCODE, 0, 0, true);
                    RtWnd *nw = rt_wnd(n);
                    if ((nc & DLGC_RADIOBUTTON) && nw && (nw->style & BS_TYPEMASK) == BS_AUTORADIOBUTTON) rt_msg_send(n, BM_CLICK, 0, 0, true);
                }
                return true;
            }
        case 0x0D: { /* VK_RETURN */
            if (code & (DLGC_WANTALLKEYS | DLGC_WANTMESSAGE)) break;
            uint64_t id = IDOK, btn = 0;
            if (code & DLGC_DEFPUSHBUTTON) { RtWnd *bw = rt_wnd(hwnd); id = bw ? (uint32_t)bw->id : IDOK; btn = hwnd; }
            else {
                uint64_t def = rt_msg_send(hdlg, DM_GETDEFID, 0, 0, true);
                if (RT_HIWORD(def) == DC_HASDEFID) id = RT_LOWORD(def);
                btn = rt_dlg_item(hdlg, (int)id);
            }
            RtWnd *bw = rt_wnd(btn);
            if (bw && (bw->style & WS_DISABLED)) { rt_platform_beep(); return true; }
            rt_msg_send(hdlg, WM_COMMAND, RT_MAKELONG(id, 0), btn, true);
            return true;
        }
        case 0x1B: { /* VK_ESCAPE */
            if (code & (DLGC_WANTALLKEYS | DLGC_WANTMESSAGE)) break;
            uint64_t btn = rt_dlg_item(hdlg, IDCANCEL);
            RtWnd *bw = rt_wnd(btn);
            if (bw && (bw->style & WS_DISABLED)) { rt_platform_beep(); return true; } /* as Enter on a disabled button */
            rt_msg_send(hdlg, WM_COMMAND, RT_MAKELONG(IDCANCEL, 0), btn, true);
            return true;
        }
        default: break;
        }
    }
    if (msg == WM_SYSCHAR || (msg == WM_CHAR && !(code & (DLGC_WANTCHARS | DLGC_WANTMESSAGE)))) {
        /* a mnemonic: the control whose text has "&<char>" */
        uint16_t ch = (uint16_t)towupper((wint_t)(uint16_t)wp);
        uint64_t list[1024]; int n = rt_dlg_controls(hdlg, list, 1024);
        int start = 0;
        for (int i = 0; i < n; i++) if (list[i] == g_focus) start = i + 1;
        for (int k = 0; k < n; k++) {
            int i = (start + k) % n;
            RtWnd *cw = rt_wnd(list[i]);
            if (!rt_dlg_usable(cw) || !cw->text) continue;
            uint64_t cc = rt_msg_send(list[i], WM_GETDLGCODE, 0, 0, true);
            if ((cc & DLGC_STATIC) && rt_builtin_proc_fn(cw->proc) == rt_static_proc && (cw->style & SS_NOPREFIX)) continue;
            bool hit = false;
            for (const uint16_t *t = cw->text; *t; t++) {
                if (*t == '&') { if (t[1] == '&') { t++; continue; } if (t[1] && towupper(t[1]) == ch) hit = true; break; }
            }
            if (!hit) continue;
            if (cc & DLGC_STATIC) {
                /* a label: focus the next control that takes focus */
                uint64_t nx = rt_dlg_next_tab(hdlg, list[i], false);
                if (nx) rt_dlg_set_focus(hdlg, nx);
            } else if (cc & DLGC_BUTTON) {
                rt_dlg_set_focus(hdlg, list[i]);
                RtWnd *bw = rt_wnd(list[i]);
                uint32_t t = bw ? (bw->style & BS_TYPEMASK) : 0;
                if (t != BS_GROUPBOX) rt_msg_send(list[i], BM_CLICK, 0, 0, true);
            } else {
                rt_dlg_set_focus(hdlg, list[i]);
            }
            return true;
        }
        if (msg == WM_SYSCHAR) return false;
    }
    rt_translate_message(m);
    rt_dispatch_message(m, true);
    return true;
}

/* The modal loop of DialogBox. */
static uint64_t rt_dlg_modal(uint64_t hdlg, uint64_t owner) {
    RtWnd *d = rt_wnd(hdlg);
    if (!d) return (uint64_t)-1;
    RtWnd *ow = rt_wnd(owner);
    uint64_t top_owner = ow ? rt_wnd_top(ow)->hwnd : 0;
    bool owner_was_enabled = false;
    if (top_owner) {
        RtWnd *t = rt_wnd(top_owner);
        owner_was_enabled = t && !(t->style & WS_DISABLED);
        if (owner_was_enabled) { t->style |= WS_DISABLED; rt_msg_send(top_owner, WM_ENABLE, 0, 0, true); }
    }
    RtDialog *dl = rt_dlg(d);
    if (dl && !dl->ended && !(d->style & WS_VISIBLE)) rt_wnd_show(d, 1);
    d = rt_wnd(hdlg);
    if (d && !d->is_dialog) d->is_dialog = true;
    uint8_t m[48];
    while ((d = rt_wnd(hdlg)) && (dl = rt_dlg(d)) && !dl->ended) {
        if (!rt_get_message(m, 0, 0, 0)) {
            /* WM_QUIT: repost it for the outer loop, end the dialog */
            uint64_t code; memcpy(&code, m + 16, 8);
            RtQueue *q = rt_myq();
            pthread_mutex_lock(&g_q_mu); q->quit = true; q->quit_code = (int)code; pthread_mutex_unlock(&g_q_mu);
            break;
        }
        if (!rt_is_dialog_message(hdlg, m)) { rt_translate_message(m); rt_dispatch_message(m, true); }
    }
    uint64_t result = (d && dl) ? dl->result : 0;
    if (top_owner && owner_was_enabled) {
        RtWnd *t = rt_wnd(top_owner);
        if (t) { t->style &= ~WS_DISABLED; rt_msg_send(top_owner, WM_ENABLE, 1, 0, true); }
    }
    if (rt_wnd(hdlg)) rt_wnd_destroy(hdlg);
    if (top_owner && rt_wnd(top_owner)) rt_wnd_activate(top_owner, false);
    return result;
}

/* Find a dialog template resource. */
static const uint8_t *rt_dlg_template(uint64_t hinst, uint64_t name, bool wide) {
    uint16_t *w = rt_arg_wstr(name, wide);
    uint8_t *d; uint32_t sz;
    bool ok = rt_gui_find_res(hinst, 5, w, w ? 0 : name, &d, &sz); /* RT_DIALOG */
    free(w);
    if (!ok) { g_last_error = 1814; return NULL; } /* ERROR_RESOURCE_NAME_NOT_FOUND */
    return d;
}

RT_GUI_API(rt_api_create_dialog_param_a) { const uint8_t *t = rt_dlg_template(GA(0), GA(1), false); GRET(t ? rt_dlg_create(GA(0), t, GA(2), GA(3), GA(4), false, false) : 0); }
RT_GUI_API(rt_api_create_dialog_param_w) { const uint8_t *t = rt_dlg_template(GA(0), GA(1), true); GRET(t ? rt_dlg_create(GA(0), t, GA(2), GA(3), GA(4), true, false) : 0); }
RT_GUI_API(rt_api_create_dialog_indirect_param_a) { GRET(rt_dlg_create(GA(0), GP(1), GA(2), GA(3), GA(4), false, false)); }
RT_GUI_API(rt_api_create_dialog_indirect_param_w) { GRET(rt_dlg_create(GA(0), GP(1), GA(2), GA(3), GA(4), true, false)); }
static uint64_t rt_dialog_box(uint64_t hinst, const uint8_t *t, uint64_t owner, uint64_t proc, uint64_t param, bool wide) {
    if (!t) return (uint64_t)-1;
    if (owner && !rt_wnd(owner)) { g_last_error = 1400; return (uint64_t)-1; }
    uint64_t h = rt_dlg_create(hinst, t, owner, proc, param, wide, true);
    if (!h) return (uint64_t)-1;
    return rt_dlg_modal(h, owner);
}
RT_GUI_API(rt_api_dialog_box_param_a) { GRET(rt_dialog_box(GA(0), rt_dlg_template(GA(0), GA(1), false), GA(2), GA(3), GA(4), false)); }
RT_GUI_API(rt_api_dialog_box_param_w) { GRET(rt_dialog_box(GA(0), rt_dlg_template(GA(0), GA(1), true), GA(2), GA(3), GA(4), true)); }
RT_GUI_API(rt_api_dialog_box_indirect_param_a) { GRET(rt_dialog_box(GA(0), GP(1), GA(2), GA(3), GA(4), false)); }
RT_GUI_API(rt_api_dialog_box_indirect_param_w) { GRET(rt_dialog_box(GA(0), GP(1), GA(2), GA(3), GA(4), true)); }
RT_GUI_API(rt_api_end_dialog) {
    RtWnd *w = rt_wnd(GA(0));
    if (!w) { g_last_error = 1400; GRET(0); return; }
    w->is_dialog = true;
    RtDialog *dl = rt_dlg(w);
    dl->ended = true;
    dl->result = GA(1);
    if (dl->modal) {
        /* hide now; the modal loop destroys it */
        rt_wnd_show(w, 0);
    }
    /* wake the loop */
    rt_msg_post(GA(0), WM_NULL, 0, 0);
    GRET(1);
}
RT_GUI_API(rt_api_is_dialog_message_a) { GRET(rt_is_dialog_message(GA(0), GP(1))); }
RT_GUI_API(rt_api_is_dialog_message_w) { GRET(rt_is_dialog_message(GA(0), GP(1))); }
RT_GUI_API(rt_api_get_next_dlg_tab_item) { GRET(rt_dlg_next_tab(GA(0), GA(1), GI(2) != 0)); }
RT_GUI_API(rt_api_get_next_dlg_group_item) { GRET(rt_dlg_next_group_item(GA(0), GA(1), GI(2) != 0)); }
RT_GUI_API(rt_api_map_dialog_rect) {
    RtWnd *w = rt_wnd(GA(0));
    RtDialog *dl = w && w->is_dialog ? rt_dlg(w) : NULL;
    if (!dl || !GP(1)) { g_last_error = 1400; GRET(0); return; }
    RtRect r = rt_rect_read(GP(1));
    r = rt_rect((r.l * dl->base_x + 2) / 4, (r.t * dl->base_y + 4) / 8, (r.r * dl->base_x + 2) / 4, (r.b * dl->base_y + 4) / 8);
    rt_rect_write(GP(1), r);
    GRET(1);
}
RT_GUI_API(rt_api_get_dialog_base_units) {
    int bx, by;
    rt_dlg_base_units(rt_gdi_stock(13), &bx, &by);
    GRET(RT_MAKELONG(bx, by));
}

/* ---- built-in classes ---- */
static void rt_comctl_register_classes(void); /* comctl.c */
static void rt_mdi_register_classes(void);    /* mdi.c */
static void rt_builtin_classes_init(void) {
    struct { const char *name; RtWndProcC fn; RtGuiNativeFn entry; uint32_t style; int extra; uint16_t cursor; uint16_t atom; } k[] = {
        { "Button", rt_button_proc, rt_button_proc_entry, CS_DBLCLKS | CS_PARENTDC | CS_HREDRAW | CS_VREDRAW, 8, 32512, 0 },
        { "Static", rt_static_proc, rt_static_proc_entry, CS_DBLCLKS | CS_PARENTDC, 8, 32512, 0 },
        { "Edit", rt_edit_proc, rt_edit_proc_entry, CS_DBLCLKS | CS_PARENTDC, 8, 32513, 0 },
        { "ListBox", rt_listbox_proc, rt_listbox_proc_entry, CS_DBLCLKS | CS_PARENTDC, 8, 32512, 0 },
        { "ComboLBox", rt_listbox_proc, rt_listbox_proc_entry, CS_DBLCLKS | CS_SAVEBITS, 8, 32512, 0 },
        { "ComboBox", rt_combobox_proc, rt_combobox_proc_entry, CS_DBLCLKS | CS_PARENTDC | CS_HREDRAW | CS_VREDRAW, 8, 32512, 0 },
        { "ScrollBar", rt_scrollbar_proc, rt_scrollbar_proc_entry, CS_DBLCLKS | CS_PARENTDC | CS_HREDRAW | CS_VREDRAW, 8, 32512, 0 },
        { "#32770", rt_dialog_proc, rt_dialog_proc_entry, CS_SAVEBITS | CS_DBLCLKS, 30, 32512, 32770 },
    };
    for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); i++) {
        uint16_t name[32];
        int n = 0; for (; k[i].name[n]; n++) name[n] = (uint16_t)k[i].name[n];
        name[n] = 0;
        uint64_t proc = rt_builtin_proc_addr(k[i].fn, k[i].entry);
        rt_class_register(name, k[i].atom, k[i].style | CS_GLOBALCLASS, proc, true, 0, k[i].extra, 0, 0,
                          0x05000000ULL | k[i].cursor, 0, 0, NULL, 0, true);
        if (k[i].atom) {
            /* "#32770" by name too */
            for (int c = 0; c < RT_MAX_CLASSES; c++) if (g_classes[c].used && g_classes[c].atom == k[i].atom) { memcpy(g_classes[c].name, name, sizeof(uint16_t) * (size_t)(n + 1)); }
        }
    }
    rt_mdi_register_classes();
    rt_comctl_register_classes(); /* comctl32's classes exist as soon as the app runs */
}
