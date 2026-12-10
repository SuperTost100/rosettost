/* ============================ comctl32: status bar, progress bar, trackbar, up-down ============================ */

/* ---- status bar (msctls_statusbar32) ----
   Parts end at the right edges SB_SETPARTS gives (-1: the window's right edge), with a
   2-pixel gap between them; text is split at tabs into left, centered and right pieces.
   Unless CCS_NORESIZE, the bar keeps itself at the bottom (or top, CCS_TOP) of its parent,
   full width, whenever it gets WM_SIZE, as apps expect.
   shortcut: SB_SETICON icons are kept but not drawn, and SB_SETTIPTEXT tips are kept but
   not shown; draw them once icons have pixels (resources.c) and the bar owns a tooltip. */
#define RT_SBT_OWNERDRAW 0x1000u
#define RT_SBT_NOBORDERS 0x100u
#define RT_SBT_POPOUT 0x200u
#define RT_SBT_NOTABPARSING 0x800u
#define RT_SBARS_SIZEGRIP 0x100u
#define RT_SB_SIMPLEID 255

typedef struct { uint16_t *text; uint64_t raw; uint32_t type; int right; uint64_t icon; uint16_t *tip; } RtSbPart;
typedef struct {
    RtCcBase b;
    RtSbPart parts[256];
    int nparts;
    RtSbPart simple;
    bool is_simple;
    int min_h;
    uint32_t bk;
} RtStatus;

static RtStatus *rt_sb_get(uint64_t hwnd) { RtWnd *w = rt_wnd(hwnd); return w ? (RtStatus *)w->ctl : NULL; }
static int rt_sb_height(RtStatus *s) {
    int h = rt_cc_font_height(rt_cc_font(s->b.hwnd)) + 4;
    if (h < s->min_h) h = s->min_h;
    return h + 2 + 2; /* the borders above and below */
}
static RtRect rt_sb_part_rect(RtStatus *s, int i) {
    RtRect c = rt_cc_client(s->b.hwnd);
    if (s->is_simple || i == RT_SB_SIMPLEID) return rt_rect(0, 2, c.r, c.b);
    int l = 0;
    for (int k = 0; k < i; k++) {
        int r = s->parts[k].right < 0 ? c.r : s->parts[k].right;
        l = r + 2;
    }
    int r = s->parts[i].right < 0 ? c.r : s->parts[i].right;
    return rt_rect(l, 2, RT_MAX(r, l), c.b);
}
/* Keep the bar along the parent's bottom (or top) edge, full width. */
static void rt_sb_layout(RtStatus *s) {
    RtWnd *w = rt_wnd(s->b.hwnd);
    if (!w || (w->style & RT_CCS_NORESIZE) || !rt_wnd_is_child(w)) return;
    RtRect pc = rt_cc_client(w->parent);
    int h = rt_sb_height(s);
    bool top = (w->style & 3u) == RT_CCS_TOP;
    int y = (w->style & RT_CCS_NOPARENTALIGN) ? w->wr.t : (top ? 0 : pc.b - h);
    rt_wnd_set_pos(w, 0, 0, y, pc.r, h, SWP_NOZORDER | SWP_NOACTIVATE);
}
static void rt_sb_draw_part(RtStatus *s, uint64_t hdc, RtSbPart *p, int index, RtRect r) {
    if (!(p->type & RT_SBT_NOBORDERS)) {
        RtRect e = r;
        rt_draw_edge(hdc, &e, (p->type & RT_SBT_POPOUT) ? 0x4u /* BDR_RAISEDINNER */ : 0x2u /* BDR_SUNKENOUTER */, 0xFu);
    }
    RtRect in = rt_rect(r.l + 1, r.t + 1, r.r - 1, r.b - 1);
    if (p->type & RT_SBT_OWNERDRAW) {
        /* DRAWITEMSTRUCT: CtlType 0, CtlID 4, itemID 8, itemAction 12, itemState 16,
           hwndItem 24, hDC 32, rcItem 40, itemData 56 */
        uint8_t dis[64];
        memset(dis, 0, sizeof(dis));
        rt_cc_set32(dis, 4, (uint32_t)rt_cc_id(s->b.hwnd));
        rt_cc_set32(dis, 8, (uint32_t)index);
        rt_cc_set64(dis, 24, s->b.hwnd);
        rt_cc_set64(dis, 32, hdc);
        rt_rect_write(dis + 40, in);
        rt_cc_set64(dis, 56, p->raw);
        rt_msg_send(s->b.notify, WM_DRAWITEM, rt_cc_id(s->b.hwnd), (uint64_t)(uintptr_t)dis, true);
        return;
    }
    if (!p->text) return;
    RtRect tr = rt_rect(in.l + 2, in.t, in.r - 2, in.b);
    uint32_t cr = rt_sys_color(RT_COLOR_BTNTEXT);
    uint32_t fmt = RT_DT_SINGLELINE | RT_DT_VCENTER | RT_DT_NOPREFIX;
    if (p->type & RT_SBT_NOTABPARSING) { rt_cc_text(hdc, p->text, -1, tr, fmt, cr); return; }
    /* text, then tab-separated centered and right-aligned pieces */
    const uint16_t *t = p->text;
    int piece = 0;
    while (*t && piece < 3) {
        int n = 0;
        while (t[n] && t[n] != '\t') n++;
        rt_cc_text(hdc, t, n, tr, fmt | (piece == 1 ? RT_DT_CENTER : piece == 2 ? RT_DT_RIGHT : 0), cr);
        t += n;
        if (*t == '\t') t++;
        piece++;
    }
}
static void rt_sb_paint(RtStatus *s, uint64_t hdc) {
    RtRect c = rt_cc_client(s->b.hwnd);
    rt_cc_fill(hdc, c, s->bk != RT_CLR_NONE ? s->bk : rt_sys_color(RT_COLOR_BTNFACE));
    if (s->is_simple) rt_sb_draw_part(s, hdc, &s->simple, RT_SB_SIMPLEID, rt_sb_part_rect(s, RT_SB_SIMPLEID));
    else for (int i = 0; i < s->nparts; i++) {
        RtRect r = rt_sb_part_rect(s, i);
        if (!rt_rect_empty(r)) rt_sb_draw_part(s, hdc, &s->parts[i], i, r);
    }
    RtWnd *w = rt_wnd(s->b.hwnd);
    if (w && (w->style & RT_SBARS_SIZEGRIP)) {
        /* the classic grip: three diagonal ridges in the corner */
        for (int k = 0; k < 3; k++) {
            for (int i = 0; i < 12 - 4 * k; i++) {
                int x = c.r - 2 - i, y = c.b - 12 + 4 * k + i;
                if (y < c.t) continue;
                rt_cc_fill(hdc, rt_rect(x, y, x + 1, y + 1), rt_sys_color(RT_COLOR_BTNHIGHLIGHT));
                rt_cc_fill(hdc, rt_rect(x + 1, y, x + 3, y + 1), rt_sys_color(RT_COLOR_BTNSHADOW));
            }
        }
    }
}
static uint64_t rt_sb_set_text(RtStatus *s, uint64_t wp, uint64_t lp, bool wide) {
    int i = (int)(wp & 0xFFu);
    RtSbPart *p = i == RT_SB_SIMPLEID ? &s->simple : (i < s->nparts ? &s->parts[i] : NULL);
    if (!p) return 0;
    p->type = (uint32_t)(wp & 0xFF00u);
    p->raw = lp;
    free(p->text);
    p->text = (p->type & RT_SBT_OWNERDRAW) ? NULL : rt_cc_str(lp, wide);
    rt_cc_invalidate_rect(s->b.hwnd, rt_sb_part_rect(s, i));
    return 1;
}
static uint64_t rt_sb_get_text(RtStatus *s, uint64_t wp, uint64_t lp, bool wide, bool len_only) {
    int i = (int)(wp & 0xFFu);
    RtSbPart *p = i == RT_SB_SIMPLEID ? &s->simple : (i < s->nparts ? &s->parts[i] : NULL);
    if (!p) return 0;
    if (p->type & RT_SBT_OWNERDRAW) return len_only ? RT_MAKELONG(0, p->type) : p->raw; /* SB_GETTEXT: the owner-draw data itself */
    int n;
    if (wide) n = (int)rt_wcslen16(p->text);
    else { char *a = rt_gui_w2a(p->text ? p->text : (const uint16_t *)u"", -1); n = (int)strlen(a); free(a); }
    if (!len_only && lp) {
        /* no size is given: the buffer must hold the whole text */
        if (wide) rt_gui_copy_w((uint16_t *)(uintptr_t)lp, n + 1, p->text ? p->text : (const uint16_t *)u"");
        else rt_gui_copy_a((char *)(uintptr_t)lp, n + 1, p->text ? p->text : (const uint16_t *)u"");
    }
    return RT_MAKELONG(n, p->type);
}
static void rt_sb_free(void *v) {
    RtStatus *s = (RtStatus *)v;
    for (int i = 0; i < 256; i++) { free(s->parts[i].text); free(s->parts[i].tip); }
    free(s->simple.text);
    free(s);
}
/* NMMOUSE: hdr, dwItemSpec 24, dwItemData 32, pt 40, dwHitInfo 48 */
static uint64_t rt_sb_mouse_notify(RtStatus *s, uint32_t code, uint64_t lp) {
    int x = RT_GET_X_LPARAM(lp), y = RT_GET_Y_LPARAM(lp);
    uint8_t nm[56];
    memset(nm, 0, sizeof(nm));
    uint64_t part = s->is_simple ? RT_SB_SIMPLEID : (uint64_t)-1;
    for (int i = 0; !s->is_simple && i < s->nparts; i++) if (rt_rect_has(rt_sb_part_rect(s, i), x, y)) { part = (uint64_t)i; break; }
    rt_cc_set64(nm, 24, part);
    rt_cc_set32(nm, 40, (uint32_t)x);
    rt_cc_set32(nm, 44, (uint32_t)y);
    return rt_cc_notify(&s->b, code, nm);
}

RT_BUILTIN_WNDPROC(rt_sb_proc)
static uint64_t rt_sb_proc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) return 0;
    RtStatus *s = (RtStatus *)w->ctl;
    if (msg == WM_NCCREATE) {
        s = (RtStatus *)rt_gui_xalloc(sizeof(RtStatus));
        s->b.hwnd = hwnd;
        s->nparts = 1;
        s->parts[0].right = -1;
        s->bk = RT_CLR_NONE;
        w->ctl = s;
        w->ctl_free = rt_sb_free;
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    }
    if (!s) return rt_def_window_proc(hwnd, msg, wp, lp, true);
    uint64_t res;
    if (rt_cc_base_msg(&s->b, msg, wp, lp, &res)) {
        if (msg == WM_SETFONT) rt_sb_layout(s);
        return res;
    }
    bool wide = true;
    switch (msg) {
    case WM_CREATE: {
        rt_cc_base_init(&s->b, hwnd, lp);
        /* the window text is the first part's text */
        free(s->parts[0].text);
        s->parts[0].text = rt_gui_wdup(w->text, -1);
        rt_sb_layout(s);
        return 0;
    }
    case WM_SETTEXT: rt_def_window_proc(hwnd, msg, wp, lp, true); return rt_sb_set_text(s, 0, lp, true);
    case WM_SIZE: rt_sb_layout(s); rt_cc_invalidate(hwnd); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: case WM_PRINTCLIENT: {
        RtCcPaint p;
        if (rt_cc_paint_begin(hwnd, msg, wp, &p)) { rt_sb_paint(s, p.hdc); rt_cc_paint_end(hwnd, &p); }
        return 0;
    }
    case WM_NCHITTEST: {
        /* the size grip sizes the parent */
        if (w->style & RT_SBARS_SIZEGRIP) {
            int x = RT_GET_X_LPARAM(lp), y = RT_GET_Y_LPARAM(lp);
            int ox = 0, oy = 0;
            rt_wnd_client_to_screen(w, &ox, &oy);
            RtRect c = rt_cc_client(hwnd);
            if (x - ox >= c.r - c.b && y - oy >= 0) return 17; /* HTBOTTOMRIGHT */
        }
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    }
    case WM_LBUTTONUP: rt_sb_mouse_notify(s, RT_NM_CLICK, lp); return 0;
    case WM_LBUTTONDBLCLK: rt_sb_mouse_notify(s, RT_NM_DBLCLK, lp); return 0;
    case WM_RBUTTONUP: rt_sb_mouse_notify(s, RT_NM_RCLICK, lp); return 0;
    case WM_RBUTTONDBLCLK: rt_sb_mouse_notify(s, RT_NM_RDBLCLK, lp); return 0;
    case 0x401u: wide = false; /* fall through: SB_SETTEXTA */
    case 0x40Bu: return rt_sb_set_text(s, wp, lp, wide); /* SB_SETTEXTW */
    case 0x402u: wide = false; /* fall through: SB_GETTEXTA */
    case 0x40Du: return rt_sb_get_text(s, wp, lp, wide, false); /* SB_GETTEXTW */
    case 0x403u: return rt_sb_get_text(s, wp, 0, false, true); /* SB_GETTEXTLENGTHA */
    case 0x40Cu: return rt_sb_get_text(s, wp, 0, true, true); /* SB_GETTEXTLENGTHW */
    case 0x404u: { /* SB_SETPARTS(n, rights) */
        int n = (int)wp;
        if (n <= 0 || n > 256 || !lp) return 0;
        const int32_t *r = (const int32_t *)(uintptr_t)lp;
        for (int i = n; i < s->nparts; i++) { free(s->parts[i].text); free(s->parts[i].tip); memset(&s->parts[i], 0, sizeof(RtSbPart)); }
        for (int i = 0; i < n; i++) s->parts[i].right = r[i];
        s->nparts = n;
        rt_cc_invalidate(hwnd);
        return 1;
    }
    case 0x406u: { /* SB_GETPARTS(n, rights) */
        if (lp) {
            int32_t *r = (int32_t *)(uintptr_t)lp;
            for (int i = 0; i < RT_MIN((int)wp, s->nparts); i++) r[i] = s->parts[i].right;
        }
        return (uint64_t)s->nparts;
    }
    case 0x407u: { /* SB_GETBORDERS: horizontal, vertical, between parts */
        if (!lp) return 0;
        int32_t *b = (int32_t *)(uintptr_t)lp;
        b[0] = 0; b[1] = 2; b[2] = 2;
        return 1;
    }
    case 0x408u: s->min_h = (int)wp; return 0; /* SB_SETMINHEIGHT: takes effect at the next WM_SIZE */
    case 0x409u: { /* SB_SIMPLE */
        bool was = s->is_simple;
        s->is_simple = wp != 0;
        if (was != s->is_simple) {
            rt_cc_invalidate(hwnd);
            rt_cc_notify_simple(&s->b, (uint32_t)-880); /* SBN_SIMPLEMODECHANGE */
        }
        return 0;
    }
    case 0x40Au: { /* SB_GETRECT */
        int i = (int)wp;
        if (!lp || (!s->is_simple && (i < 0 || i >= s->nparts))) return 0;
        rt_rect_write((void *)(uintptr_t)lp, rt_sb_part_rect(s, s->is_simple ? RT_SB_SIMPLEID : i));
        return 1;
    }
    case 0x40Eu: return s->is_simple; /* SB_ISSIMPLE */
    case 0x40Fu: { /* SB_SETICON */
        int i = (int)(int64_t)wp;
        if (i == -1) s->simple.icon = lp;
        else if (i >= 0 && i < s->nparts) s->parts[i].icon = lp;
        else return 0;
        rt_cc_invalidate(hwnd);
        return 1;
    }
    case 0x414u: { int i = (int)(int64_t)wp; return i == -1 ? s->simple.icon : (i >= 0 && i < s->nparts) ? s->parts[i].icon : 0; } /* SB_GETICON */
    case 0x410u: case 0x411u: { /* SB_SETTIPTEXTA/W */
        int i = (int)wp;
        if (i < 0 || i >= s->nparts) return 0;
        free(s->parts[i].tip);
        s->parts[i].tip = rt_cc_str(lp, msg == 0x411u);
        return 0;
    }
    case 0x412u: case 0x413u: { /* SB_GETTIPTEXTA/W(MAKEWPARAM(part, size), buffer) */
        int i = RT_LOWORD(wp), cap = RT_HIWORD(wp);
        if (i < s->nparts && lp) rt_cc_copy_out(lp, cap, s->parts[i].tip ? s->parts[i].tip : (const uint16_t *)u"", msg == 0x413u);
        return 0;
    }
    case RT_CCM_SETBKCOLOR: { uint32_t o = s->bk; s->bk = (uint32_t)lp == RT_CLR_DEFAULT ? RT_CLR_NONE : (uint32_t)lp; rt_cc_invalidate(hwnd); return o == RT_CLR_NONE ? RT_CLR_DEFAULT : o; }
    default: return rt_def_window_proc(hwnd, msg, wp, lp, true);
    }
}

/* CreateStatusWindowA/W(style, text, parent, id) */
static uint64_t rt_create_status(CpuState *c, bool wide) {
    uint16_t *t = rt_cc_str(GA(1), wide);
    RtWnd *pw = rt_wnd(GA(2));
    uint64_t h = rt_wnd_create(0, (const uint16_t *)u"msctls_statusbar32", 0, t, GU(0), RT_CW_USEDEFAULT, RT_CW_USEDEFAULT, RT_CW_USEDEFAULT, RT_CW_USEDEFAULT,
                               GA(2), (uint64_t)GU(3), pw ? pw->hinst : 0, 0, true, (uint64_t)(uintptr_t)u"msctls_statusbar32", (uint64_t)(uintptr_t)t);
    free(t);
    return h;
}
RT_GUI_API(rt_api_create_status_window_a) { GRET(rt_create_status(c, false)); }
RT_GUI_API(rt_api_create_status_window_w) { GRET(rt_create_status(c, true)); }
/* DrawStatusTextA/W(hdc, rect, text, flags): one status bar part. */
static void rt_draw_status_text(CpuState *c, bool wide) {
    if (!GP(1)) return;
    RtRect r = rt_rect_read(GP(1));
    RtSbPart p;
    memset(&p, 0, sizeof(p));
    p.type = GU(3);
    p.text = rt_cc_str(GA(2), wide);
    RtStatus s;
    memset(&s, 0, sizeof(s));
    uint64_t old = rt_gdi_select(GA(0), rt_font_stock(17));
    rt_cc_fill_sys(GA(0), r, RT_COLOR_BTNFACE);
    rt_sb_draw_part(&s, GA(0), &p, 0, r);
    if (old) rt_gdi_select(GA(0), old);
    free(p.text);
}
RT_GUI_API(rt_api_draw_status_text_a) { rt_draw_status_text(c, false); GRET(0); }
RT_GUI_API(rt_api_draw_status_text_w) { rt_draw_status_text(c, true); GRET(0); }

/* ---- progress bar (msctls_progress32) ----
   Classic look: a sunken border, then the filled part in COLOR_HIGHLIGHT as blocks two
   thirds as wide as the bar is tall with 2-pixel gaps, or one smooth bar with PBS_SMOOTH. */
#define RT_PBS_SMOOTH 0x1u
#define RT_PBS_VERTICAL 0x4u
#define RT_PBS_MARQUEE 0x8u

typedef struct {
    RtCcBase b;
    int lo, hi, pos, step;
    uint32_t bar, bk;
    int state;
    bool marquee;
    int marquee_pos;
} RtProgress;

static void rt_pb_free(void *p) { free(p); }
static void rt_pb_paint(RtProgress *p, uint64_t hdc) {
    RtRect c = rt_cc_client(p->b.hwnd);
    RtWnd *w = rt_wnd(p->b.hwnd);
    uint32_t st = w ? w->style : 0;
    RtRect e = c;
    rt_draw_edge(hdc, &e, 0x2u /* BDR_SUNKENOUTER */, 0xFu | 0x2000u /* BF_RECT | BF_ADJUST */);
    rt_cc_fill(hdc, e, p->bk != RT_CLR_DEFAULT ? p->bk : rt_sys_color(RT_COLOR_BTNFACE));
    RtRect in = rt_rect(e.l + 1, e.t + 1, e.r - 1, e.b - 1);
    if (rt_rect_empty(in)) return;
    uint32_t bar = p->bar != RT_CLR_DEFAULT ? p->bar : rt_sys_color(RT_COLOR_HIGHLIGHT);
    if (p->state == 2) bar = 0x0000FFu;      /* PBST_ERROR: red */
    else if (p->state == 3) bar = 0x00FFFFu; /* PBST_PAUSED: yellow */
    bool vert = (st & RT_PBS_VERTICAL) != 0;
    int len = vert ? in.b - in.t : in.r - in.l;
    int from = 0, to;
    if ((st & RT_PBS_MARQUEE) && p->marquee) {
        int block = len / 5;
        from = p->marquee_pos % (len + block) - block;
        to = from + block;
    } else {
        int64_t range = (int64_t)p->hi - p->lo; /* PBM_SETRANGE32 takes the whole int range */
        to = range > 0 ? (int)(((int64_t)p->pos - p->lo) * len / range) : 0;
    }
    from = RT_MAX(from, 0);
    to = RT_MIN(to, len);
    if (to <= from) return;
    if (st & RT_PBS_SMOOTH) {
        if (vert) rt_cc_fill(hdc, rt_rect(in.l, in.b - to, in.r, in.b - from), bar);
        else rt_cc_fill(hdc, rt_rect(in.l + from, in.t, in.l + to, in.b), bar);
        return;
    }
    int thick = vert ? in.r - in.l : in.b - in.t;
    int chunk = RT_MAX(thick * 2 / 3, 1), step = chunk + 2;
    for (int x = from - from % step; x < to; x += step) {
        int a = RT_MAX(x, from), z = RT_MIN(x + chunk, to);
        if (z <= a) continue;
        if (vert) rt_cc_fill(hdc, rt_rect(in.l, in.b - z, in.r, in.b - a), bar);
        else rt_cc_fill(hdc, rt_rect(in.l + a, in.t, in.l + z, in.b), bar);
    }
}
static int rt_pb_clamp(RtProgress *p, int v) { return v < p->lo ? p->lo : v > p->hi ? p->hi : v; }

RT_BUILTIN_WNDPROC(rt_pb_proc)
static uint64_t rt_pb_proc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) return 0;
    RtProgress *p = (RtProgress *)w->ctl;
    if (msg == WM_NCCREATE) {
        p = (RtProgress *)rt_gui_xalloc(sizeof(RtProgress));
        p->b.hwnd = hwnd;
        p->hi = 100; p->step = 10;
        p->bar = RT_CLR_DEFAULT; p->bk = RT_CLR_DEFAULT;
        p->state = 1;
        w->ctl = p;
        w->ctl_free = rt_pb_free;
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    }
    if (!p) return rt_def_window_proc(hwnd, msg, wp, lp, true);
    uint64_t res;
    if (rt_cc_base_msg(&p->b, msg, wp, lp, &res)) return res;
    switch (msg) {
    case WM_CREATE: rt_cc_base_init(&p->b, hwnd, lp); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: case WM_PRINTCLIENT: {
        RtCcPaint pp;
        if (rt_cc_paint_begin(hwnd, msg, wp, &pp)) { rt_pb_paint(p, pp.hdc); rt_cc_paint_end(hwnd, &pp); }
        return 0;
    }
    case WM_TIMER:
        if (wp == 1 && p->marquee) { p->marquee_pos += 5; rt_cc_invalidate(hwnd); }
        return 0;
    case WM_DESTROY: if (p->marquee) rt_timer_kill(hwnd, 1, false); return 0;
    case 0x401u: { /* PBM_SETRANGE(0, MAKELPARAM(lo, hi)) */
        uint64_t old = RT_MAKELONG(p->lo, p->hi);
        p->lo = RT_LOWORD(lp); p->hi = RT_HIWORD(lp);
        if (p->hi <= p->lo) p->hi = p->lo + 1;
        p->pos = rt_pb_clamp(p, p->pos);
        rt_cc_invalidate(hwnd);
        return old;
    }
    case 0x406u: { /* PBM_SETRANGE32(lo, hi) */
        uint64_t old = RT_MAKELONG(p->lo, p->hi);
        p->lo = (int)wp; p->hi = (int)lp;
        if (p->hi <= p->lo) p->hi = p->lo + 1;
        p->pos = rt_pb_clamp(p, p->pos);
        rt_cc_invalidate(hwnd);
        return old;
    }
    case 0x402u: { int old = p->pos; p->pos = rt_pb_clamp(p, (int)wp); if (p->pos != old) rt_cc_invalidate(hwnd); return (uint64_t)(uint32_t)old; } /* PBM_SETPOS */
    case 0x403u: { int old = p->pos; int64_t np = (int64_t)p->pos + (int)wp; p->pos = np < p->lo ? p->lo : np > p->hi ? p->hi : (int)np; rt_cc_invalidate(hwnd); return (uint64_t)(uint32_t)old; } /* PBM_DELTAPOS */
    case 0x404u: { int old = p->step; p->step = (int)wp; return (uint64_t)(uint32_t)old; } /* PBM_SETSTEP */
    case 0x405u: { /* PBM_STEPIT: past the end starts over from the beginning */
        int old = p->pos;
        int64_t np = (int64_t)p->pos + p->step, span = RT_MAX((int64_t)p->hi - p->lo, 1);
        if (np > p->hi) np = p->lo + (np - p->hi) % span;
        else if (np < p->lo) np = p->hi - (p->lo - np) % span;
        p->pos = (int)np;
        rt_cc_invalidate(hwnd);
        return (uint64_t)(uint32_t)old;
    }
    case 0x407u: /* PBM_GETRANGE(fWhichLow, PBRANGE *) */
        if (lp) { int32_t *r = (int32_t *)(uintptr_t)lp; r[0] = p->lo; r[1] = p->hi; }
        return (uint64_t)(uint32_t)(wp ? p->lo : p->hi);
    case 0x408u: return (uint64_t)(uint32_t)p->pos; /* PBM_GETPOS */
    case 0x409u: { uint32_t o = p->bar; p->bar = (uint32_t)lp; rt_cc_invalidate(hwnd); return o; } /* PBM_SETBARCOLOR */
    case RT_CCM_SETBKCOLOR: { uint32_t o = p->bk; p->bk = (uint32_t)lp; rt_cc_invalidate(hwnd); return o; }
    case 0x40Au: /* PBM_SETMARQUEE(fStart, ms) */
        if (!(w->style & RT_PBS_MARQUEE)) return 0;
        p->marquee = wp != 0;
        if (p->marquee) rt_timer_set(hwnd, 1, lp ? (uint32_t)lp : 30, 0, false);
        else rt_timer_kill(hwnd, 1, false);
        rt_cc_invalidate(hwnd);
        return 1;
    case 0x40Du: return (uint64_t)(uint32_t)p->step; /* PBM_GETSTEP */
    case 0x40Eu: return p->bk;  /* PBM_GETBKCOLOR */
    case 0x40Fu: return p->bar; /* PBM_GETBARCOLOR */
    case 0x410u: { /* PBM_SETSTATE: PBST_NORMAL 1, ERROR 2, PAUSED 3 */
        int old = p->state;
        if (wp < 1 || wp > 3) return 0;
        p->state = (int)wp;
        rt_cc_invalidate(hwnd);
        return (uint64_t)old;
    }
    case 0x411u: return (uint64_t)p->state; /* PBM_GETSTATE */
    default: return rt_def_window_proc(hwnd, msg, wp, lp, true);
    }
}

/* ---- trackbar (msctls_trackbar32) ----
   The channel runs between margins as wide as half the thumb plus 8 pixels; the thumb (11 by
   21 pixels horizontally) centers on the position. Changes reach the parent as WM_HSCROLL /
   WM_VSCROLL with TB_* codes and the trackbar as lParam, as on Windows. */
#define RT_TBS_AUTOTICKS 0x1u
#define RT_TBS_VERT 0x2u
#define RT_TBS_TOP 0x4u
#define RT_TBS_BOTH 0x8u
#define RT_TBS_NOTICKS 0x10u
#define RT_TBS_ENABLESELRANGE 0x20u
#define RT_TBS_FIXEDLENGTH 0x40u
#define RT_TBS_NOTHUMB 0x80u
#define RT_TBS_REVERSED 0x200u
#define RT_TBS_DOWNISLEFT 0x400u
#define RT_TB_LINEUP 0u
#define RT_TB_LINEDOWN 1u
#define RT_TB_PAGEUP 2u
#define RT_TB_PAGEDOWN 3u
#define RT_TB_THUMBPOSITION 4u
#define RT_TB_THUMBTRACK 5u
#define RT_TB_TOP 6u
#define RT_TB_BOTTOM 7u
#define RT_TB_ENDTRACK 8u

typedef struct {
    RtCcBase b;
    int lo, hi, pos, line, page, freq;
    int sel_lo, sel_hi;
    int *tics; int ntics, captics;
    int thumb_len;
    bool dragging, focused;
    int drag_off;
    uint64_t tooltips, buddy_l, buddy_r;
} RtTrack;

static void rt_trk_free(void *v) { RtTrack *t = (RtTrack *)v; free(t->tics); free(t); }
static bool rt_trk_vert(RtTrack *t) { RtWnd *w = rt_wnd(t->b.hwnd); return w && (w->style & RT_TBS_VERT); }
static uint32_t rt_trk_style(RtTrack *t) { RtWnd *w = rt_wnd(t->b.hwnd); return w ? w->style : 0; }
/* Channel rectangle in client coordinates. */
static RtRect rt_trk_channel(RtTrack *t) {
    RtRect c = rt_cc_client(t->b.hwnd);
    int tw = t->thumb_len / 2 + 1;   /* thumb width along the channel */
    int m = tw / 2 + 8;
    uint32_t st = rt_trk_style(t);
    int off = (st & (RT_TBS_TOP | RT_TBS_BOTH)) && !(st & RT_TBS_NOTICKS) ? 8 : 0;
    /* 6 pixels across: a 2-pixel sunken edge around the window-colored inside */
    if (rt_trk_vert(t)) return rt_rect(off + t->thumb_len / 2 - 3, m, off + t->thumb_len / 2 + 3, RT_MAX(c.b - m, m + 1));
    return rt_rect(m, off + t->thumb_len / 2 - 3, RT_MAX(c.r - m, m + 1), off + t->thumb_len / 2 + 3);
}
static int rt_trk_pos_to_px(RtTrack *t, int pos) {
    RtRect ch = rt_trk_channel(t);
    bool v = rt_trk_vert(t);
    int a = v ? ch.t : ch.l, z = v ? ch.b : ch.r;
    int range = t->hi - t->lo;
    int off = range > 0 ? (int)((int64_t)(pos - t->lo) * (z - a - 1) / range) : 0;
    if (rt_trk_style(t) & RT_TBS_REVERSED) off = (z - a - 1) - off;
    return a + off;
}
static int rt_trk_px_to_pos(RtTrack *t, int px) {
    RtRect ch = rt_trk_channel(t);
    bool v = rt_trk_vert(t);
    int a = v ? ch.t : ch.l, z = v ? ch.b : ch.r;
    int span = RT_MAX(z - a - 1, 1);
    int off = RT_MIN(RT_MAX(px - a, 0), span);
    if (rt_trk_style(t) & RT_TBS_REVERSED) off = span - off;
    return t->lo + (int)(((int64_t)off * (t->hi - t->lo) + span / 2) / span);
}
static RtRect rt_trk_thumb(RtTrack *t) {
    int c = rt_trk_pos_to_px(t, t->pos);
    int tw = t->thumb_len / 2 + 1;
    RtRect ch = rt_trk_channel(t);
    if (rt_trk_vert(t)) { int mid = (ch.l + ch.r) / 2; return rt_rect(mid - t->thumb_len / 2, c - tw / 2, mid - t->thumb_len / 2 + t->thumb_len, c - tw / 2 + tw); }
    int mid = (ch.t + ch.b) / 2;
    return rt_rect(c - tw / 2, mid - t->thumb_len / 2, c - tw / 2 + tw, mid - t->thumb_len / 2 + t->thumb_len);
}
static void rt_trk_paint(RtTrack *t, uint64_t hdc) {
    RtRect c = rt_cc_client(t->b.hwnd);
    uint32_t st = rt_trk_style(t);
    rt_cc_fill_sys(hdc, c, RT_COLOR_BTNFACE);
    RtRect ch = rt_trk_channel(t);
    RtRect e = ch;
    rt_draw_edge(hdc, &e, 0xAu /* EDGE_SUNKEN */, 0xFu | 0x2000u);
    rt_cc_fill_sys(hdc, e, RT_COLOR_WINDOW);
    if ((st & RT_TBS_ENABLESELRANGE) && t->sel_hi > t->sel_lo) {
        int a = rt_trk_pos_to_px(t, t->sel_lo), z = rt_trk_pos_to_px(t, t->sel_hi);
        if (z < a) { int x = a; a = z; z = x; }
        if (rt_trk_vert(t)) rt_cc_fill_sys(hdc, rt_rect(e.l, a, e.r, z + 1), RT_COLOR_HIGHLIGHT);
        else rt_cc_fill_sys(hdc, rt_rect(a, e.t, z + 1, e.b), RT_COLOR_HIGHLIGHT);
    }
    RtRect th = rt_trk_thumb(t);
    if (!(st & RT_TBS_NOTICKS)) {
        uint32_t cr = rt_sys_color(RT_COLOR_BTNTEXT);
        int below = rt_trk_vert(t) ? th.r + 2 : th.b + 2, above = rt_trk_vert(t) ? th.l - 5 : th.t - 5;
        for (int pass = 0; pass < 2; pass++) {
            bool top_side = pass == 1;
            if (top_side && !(st & (RT_TBS_TOP | RT_TBS_BOTH))) continue;
            if (!top_side && (st & RT_TBS_TOP) && !(st & RT_TBS_BOTH)) continue;
            int at = top_side ? above : below;
            /* the ends always, the tic marks in between */
            int marks[2] = { t->lo, t->hi };
            for (int k = 0; k < 2; k++) {
                int px = rt_trk_pos_to_px(t, marks[k]);
                if (rt_trk_vert(t)) rt_cc_hline(hdc, at, at + 4, px, cr); else rt_cc_vline(hdc, px, at, at + 4, cr);
            }
            if (st & RT_TBS_AUTOTICKS) {
                for (int v = t->lo + t->freq; t->freq > 0 && v < t->hi; v += t->freq) {
                    int px = rt_trk_pos_to_px(t, v);
                    if (rt_trk_vert(t)) rt_cc_hline(hdc, at, at + 3, px, cr); else rt_cc_vline(hdc, px, at, at + 3, cr);
                }
            }
            for (int k = 0; k < t->ntics; k++) {
                int px = rt_trk_pos_to_px(t, t->tics[k]);
                if (rt_trk_vert(t)) rt_cc_hline(hdc, at, at + 3, px, cr); else rt_cc_vline(hdc, px, at, at + 3, cr);
            }
        }
    }
    if (!(st & RT_TBS_NOTHUMB)) rt_cc_button_face(hdc, th, t->dragging);
    if (t->focused) rt_cc_focus_rect(hdc, c);
}
static void rt_trk_notify(RtTrack *t, uint32_t code, int pos) {
    uint32_t m = rt_trk_vert(t) ? WM_VSCROLL : WM_HSCROLL;
    if (t->b.notify && rt_wnd(t->b.notify)) rt_msg_send(t->b.notify, m, RT_MAKELONG(code, pos), t->b.hwnd, true);
}
static void rt_trk_set_pos(RtTrack *t, int pos) {
    if (pos < t->lo) pos = t->lo;
    if (pos > t->hi) pos = t->hi;
    if (pos == t->pos) return;
    t->pos = pos;
    rt_cc_invalidate(t->b.hwnd);
}
static void rt_trk_move(RtTrack *t, uint32_t code) {
    int p = t->pos;
    switch (code) {
    case RT_TB_LINEUP: p -= t->line; break;
    case RT_TB_LINEDOWN: p += t->line; break;
    case RT_TB_PAGEUP: p -= t->page; break;
    case RT_TB_PAGEDOWN: p += t->page; break;
    case RT_TB_TOP: p = t->lo; break;
    case RT_TB_BOTTOM: p = t->hi; break;
    default: break;
    }
    rt_trk_set_pos(t, p);
    rt_trk_notify(t, code, 0);
}
static void rt_trk_place_buddies(RtTrack *t) {
    RtWnd *w = rt_wnd(t->b.hwnd);
    if (!w) return;
    bool v = rt_trk_vert(t);
    for (int k = 0; k < 2; k++) {
        RtWnd *bw = rt_wnd(k ? t->buddy_r : t->buddy_l);
        if (!bw || bw->parent != w->parent) continue;
        int bwid = bw->wr.r - bw->wr.l, bh = bw->wr.b - bw->wr.t;
        int x, y;
        if (v) { x = (w->wr.l + w->wr.r - bwid) / 2; y = k ? w->wr.b : w->wr.t - bh; }
        else { x = k ? w->wr.r : w->wr.l - bwid; y = (w->wr.t + w->wr.b - bh) / 2; }
        rt_wnd_set_pos(bw, 0, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

RT_BUILTIN_WNDPROC(rt_trk_proc)
static uint64_t rt_trk_proc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) return 0;
    RtTrack *t = (RtTrack *)w->ctl;
    if (msg == WM_NCCREATE) {
        t = (RtTrack *)rt_gui_xalloc(sizeof(RtTrack));
        t->b.hwnd = hwnd;
        t->hi = 100; t->line = 1; t->page = 20; t->freq = 1;
        t->thumb_len = 21;
        w->ctl = t;
        w->ctl_free = rt_trk_free;
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    }
    if (!t) return rt_def_window_proc(hwnd, msg, wp, lp, true);
    uint64_t res;
    if (rt_cc_base_msg(&t->b, msg, wp, lp, &res)) return res;
    switch (msg) {
    case WM_CREATE: rt_cc_base_init(&t->b, hwnd, lp); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: case WM_PRINTCLIENT: {
        RtCcPaint p;
        if (rt_cc_paint_begin(hwnd, msg, wp, &p)) { rt_trk_paint(t, p.hdc); rt_cc_paint_end(hwnd, &p); }
        return 0;
    }
    case WM_GETDLGCODE: return RT_DLGC_WANTARROWS;
    case WM_SETFOCUS: t->focused = true; rt_cc_invalidate(hwnd); return 0;
    case WM_KILLFOCUS: t->focused = false; rt_cc_invalidate(hwnd); return 0;
    case WM_KEYDOWN: {
        bool rev = (w->style & RT_TBS_DOWNISLEFT) != 0;
        switch (wp) {
        case RT_VK_LEFT: case RT_VK_UP: rt_trk_move(t, (wp == RT_VK_UP && rev) ? RT_TB_LINEDOWN : RT_TB_LINEUP); break;
        case RT_VK_RIGHT: case RT_VK_DOWN: rt_trk_move(t, (wp == RT_VK_DOWN && rev) ? RT_TB_LINEUP : RT_TB_LINEDOWN); break;
        case RT_VK_PRIOR: rt_trk_move(t, RT_TB_PAGEUP); break;
        case RT_VK_NEXT: rt_trk_move(t, RT_TB_PAGEDOWN); break;
        case RT_VK_HOME: rt_trk_move(t, RT_TB_TOP); break;
        case RT_VK_END: rt_trk_move(t, RT_TB_BOTTOM); break;
        default: break;
        }
        return 0;
    }
    case WM_KEYUP:
        if (wp == RT_VK_LEFT || wp == RT_VK_RIGHT || wp == RT_VK_UP || wp == RT_VK_DOWN || wp == RT_VK_PRIOR || wp == RT_VK_NEXT || wp == RT_VK_HOME || wp == RT_VK_END)
            rt_trk_notify(t, RT_TB_ENDTRACK, 0);
        return 0;
    case WM_LBUTTONDOWN: {
        int x = RT_GET_X_LPARAM(lp), y = RT_GET_Y_LPARAM(lp);
        rt_wnd_set_focus(hwnd);
        RtRect th = rt_trk_thumb(t);
        int along = rt_trk_vert(t) ? y : x;
        if (rt_rect_has(th, x, y)) {
            t->dragging = true;
            t->drag_off = along - rt_trk_pos_to_px(t, t->pos);
            rt_wnd_set_capture(hwnd);
            rt_cc_invalidate(hwnd);
        } else {
            /* a click beside the thumb pages toward the click */
            int c = rt_trk_pos_to_px(t, t->pos);
            bool after = along > c;
            if (rt_trk_style(t) & RT_TBS_REVERSED) after = !after;
            rt_trk_move(t, after ? RT_TB_PAGEDOWN : RT_TB_PAGEUP);
            rt_wnd_set_capture(hwnd);
        }
        return 0;
    }
    case WM_MOUSEMOVE:
        if (t->dragging) {
            int along = rt_trk_vert(t) ? RT_GET_Y_LPARAM(lp) : RT_GET_X_LPARAM(lp);
            int np = rt_trk_px_to_pos(t, along - t->drag_off);
            if (np != t->pos) { rt_trk_set_pos(t, np); rt_trk_notify(t, RT_TB_THUMBTRACK, t->pos); }
        }
        return 0;
    case WM_LBUTTONUP: {
        bool was = t->dragging;
        t->dragging = false; /* first, so the WM_CAPTURECHANGED below finds nothing to cancel */
        if (g_capture == hwnd) rt_wnd_set_capture(0);
        if (was) {
            rt_trk_notify(t, RT_TB_THUMBPOSITION, t->pos);
            rt_cc_invalidate(hwnd);
        }
        rt_trk_notify(t, RT_TB_ENDTRACK, 0);
    }
        return 0;
    case WM_CAPTURECHANGED: if (lp != hwnd && t->dragging) { t->dragging = false; rt_cc_invalidate(hwnd); } return 0;
    case WM_MOUSEWHEEL: {
        int d = (int16_t)RT_HIWORD(wp) / 120;
        for (int i = 0; i < (d < 0 ? -d : d) && i < 20; i++) rt_trk_move(t, d > 0 ? RT_TB_LINEUP : RT_TB_LINEDOWN);
        return 0;
    }
    case WM_SIZE: case WM_STYLECHANGED: rt_cc_invalidate(hwnd); return 0;
    case WM_WINDOWPOSCHANGED: rt_def_window_proc(hwnd, msg, wp, lp, true); rt_trk_place_buddies(t); return 0;
    case 0x400u: return (uint64_t)(uint32_t)t->pos; /* TBM_GETPOS */
    case 0x401u: return (uint64_t)(uint32_t)t->lo;  /* TBM_GETRANGEMIN */
    case 0x402u: return (uint64_t)(uint32_t)t->hi;  /* TBM_GETRANGEMAX */
    case 0x403u: return ((int)wp >= 0 && (int)wp < t->ntics) ? (uint64_t)(uint32_t)t->tics[wp] : (uint64_t)-1; /* TBM_GETTIC */
    case 0x404u: { /* TBM_SETTIC */
        int v = (int)lp;
        if (v <= t->lo || v >= t->hi) return 0;
        if (t->ntics == t->captics) { t->captics = t->captics ? t->captics * 2 : 8; t->tics = (int *)realloc(t->tics, sizeof(int) * (size_t)t->captics); }
        t->tics[t->ntics++] = v;
        rt_cc_invalidate(hwnd);
        return 1;
    }
    case 0x405u: rt_trk_set_pos(t, (int)lp); return 0; /* TBM_SETPOS */
    case 0x422u: rt_trk_set_pos(t, (int)lp); rt_trk_notify(t, RT_TB_THUMBPOSITION, t->pos); return 0; /* TBM_SETPOSNOTIFY */
    case 0x406u: t->lo = (int16_t)RT_LOWORD(lp); t->hi = (int16_t)RT_HIWORD(lp); goto range;   /* TBM_SETRANGE */
    case 0x407u: t->lo = (int)lp; goto range;  /* TBM_SETRANGEMIN */
    case 0x408u: t->hi = (int)lp; goto range;  /* TBM_SETRANGEMAX */
    range:
        if (t->hi < t->lo) { int x = t->hi; t->hi = t->lo; t->lo = x; }
        t->page = RT_MAX((t->hi - t->lo) / 5, 1);
        if (t->pos < t->lo) t->pos = t->lo;
        if (t->pos > t->hi) t->pos = t->hi;
        if (wp) rt_cc_invalidate(hwnd);
        return 0;
    case 0x409u: t->ntics = 0; if (wp) rt_cc_invalidate(hwnd); return 0; /* TBM_CLEARTICS */
    case 0x40Au: t->sel_lo = (int16_t)RT_LOWORD(lp); t->sel_hi = (int16_t)RT_HIWORD(lp); if (wp) rt_cc_invalidate(hwnd); return 0; /* TBM_SETSEL */
    case 0x40Bu: t->sel_lo = (int)lp; if (wp) rt_cc_invalidate(hwnd); return 0; /* TBM_SETSELSTART */
    case 0x40Cu: t->sel_hi = (int)lp; if (wp) rt_cc_invalidate(hwnd); return 0; /* TBM_SETSELEND */
    case 0x40Eu: return (uint64_t)(uintptr_t)t->tics; /* TBM_GETPTICS */
    case 0x40Fu: return ((int)wp >= 0 && (int)wp < t->ntics) ? (uint64_t)(uint32_t)rt_trk_pos_to_px(t, t->tics[wp]) : (uint64_t)-1; /* TBM_GETTICPOS */
    case 0x410u: /* TBM_GETNUMTICS: the two ends and the marks between */
        if (w->style & RT_TBS_NOTICKS) return 0;
        if (w->style & RT_TBS_AUTOTICKS) return (uint64_t)(t->freq > 0 ? (t->hi - t->lo - 1) / t->freq + 2 : 2);
        return (uint64_t)(t->ntics + 2);
    case 0x411u: return (uint64_t)(uint32_t)t->sel_lo; /* TBM_GETSELSTART */
    case 0x412u: return (uint64_t)(uint32_t)t->sel_hi; /* TBM_GETSELEND */
    case 0x413u: t->sel_lo = t->sel_hi = 0; if (wp) rt_cc_invalidate(hwnd); return 0; /* TBM_CLEARSEL */
    case 0x414u: t->freq = RT_MAX((int)wp, 1); rt_cc_invalidate(hwnd); return 0; /* TBM_SETTICFREQ */
    case 0x415u: { int o = t->page; t->page = (int)lp == -1 ? RT_MAX((t->hi - t->lo) / 5, 1) : (int)lp; return (uint64_t)(uint32_t)o; } /* TBM_SETPAGESIZE */
    case 0x416u: return (uint64_t)(uint32_t)t->page; /* TBM_GETPAGESIZE */
    case 0x417u: { int o = t->line; t->line = (int)lp; return (uint64_t)(uint32_t)o; } /* TBM_SETLINESIZE */
    case 0x418u: return (uint64_t)(uint32_t)t->line; /* TBM_GETLINESIZE */
    case 0x419u: if (lp) rt_rect_write((void *)(uintptr_t)lp, rt_trk_thumb(t)); return 0; /* TBM_GETTHUMBRECT */
    case 0x41Au: if (lp) rt_rect_write((void *)(uintptr_t)lp, rt_trk_channel(t)); return 0; /* TBM_GETCHANNELRECT */
    case 0x41Bu: if (w->style & RT_TBS_FIXEDLENGTH) { t->thumb_len = RT_MAX((int)wp, 4); rt_cc_invalidate(hwnd); } return 0; /* TBM_SETTHUMBLENGTH */
    case 0x41Cu: return (uint64_t)t->thumb_len; /* TBM_GETTHUMBLENGTH */
    case 0x41Du: t->tooltips = wp; return 0; /* TBM_SETTOOLTIPS */
    case 0x41Eu: return t->tooltips; /* TBM_GETTOOLTIPS */
    case 0x41Fu: return 0; /* TBM_SETTIPSIDE */
    case 0x420u: { /* TBM_SETBUDDY(fLocation, hwnd): TRUE left/above, FALSE right/below */
        uint64_t o = wp ? t->buddy_l : t->buddy_r;
        if (wp) t->buddy_l = lp; else t->buddy_r = lp;
        rt_trk_place_buddies(t);
        return o;
    }
    case 0x421u: return wp ? t->buddy_l : t->buddy_r; /* TBM_GETBUDDY */
    default: return rt_def_window_proc(hwnd, msg, wp, lp, true);
    }
}

/* ---- up-down control (msctls_updown32) ----
   The default range runs from 100 down to 0, so the up arrow lowers the value, as on
   Windows. Each step asks the parent with UDN_DELTAPOS (which may cancel or change the
   step), then reports the new position as WM_VSCROLL / WM_HSCROLL SB_THUMBPOSITION and,
   when the button comes up, SB_ENDSCROLL. With UDS_SETBUDDYINT the buddy shows the number;
   with UDS_ARROWKEYS the buddy's arrow keys step it, through a subclass of the buddy. */
#define RT_UDS_WRAP 0x1u
#define RT_UDS_SETBUDDYINT 0x2u
#define RT_UDS_ALIGNRIGHT 0x4u
#define RT_UDS_ALIGNLEFT 0x8u
#define RT_UDS_AUTOBUDDY 0x10u
#define RT_UDS_ARROWKEYS 0x20u
#define RT_UDS_HORZ 0x40u
#define RT_UDS_NOTHOUSANDS 0x80u
#define RT_UDN_DELTAPOS ((uint32_t)-722)

typedef struct {
    RtCcBase b;
    int lo, hi, pos, base;
    uint64_t buddy;
    struct { uint32_t secs, inc; } accel[8];
    int naccel;
    int pressed;        /* 0 none, 1 up/right, 2 down/left */
    uint32_t press_time;
} RtUpDown;

static void rt_ud_free(void *v) { free(v); }
static RtUpDown *rt_ud_get(uint64_t hwnd) { RtWnd *w = rt_wnd(hwnd); return w ? (RtUpDown *)w->ctl : NULL; }

/* The buddy's text for `v`: decimal with thousands separators, or 0x-prefixed hex. */
static void rt_ud_format(RtUpDown *u, int v, uint16_t *out, int cap) {
    char tmp[32];
    RtWnd *w = rt_wnd(u->b.hwnd);
    if (u->base == 16) snprintf(tmp, sizeof(tmp), "0x%04X", (unsigned)v);
    else if (w && !(w->style & RT_UDS_NOTHOUSANDS)) {
        char digits[24];
        snprintf(digits, sizeof(digits), "%d", v < 0 ? -v : v);
        int n = (int)strlen(digits), k = 0;
        if (v < 0) tmp[k++] = '-';
        for (int i = 0; i < n; i++) {
            tmp[k++] = digits[i];
            if ((n - i - 1) % 3 == 0 && i != n - 1) tmp[k++] = ',';
        }
        tmp[k] = 0;
    } else snprintf(tmp, sizeof(tmp), "%d", v);
    int i = 0;
    for (; tmp[i] && i < cap - 1; i++) out[i] = (uint16_t)(unsigned char)tmp[i];
    out[i] = 0;
}
/* Read the buddy's number; false when its text is not one. */
static bool rt_ud_read_buddy(RtUpDown *u, int *v) {
    RtWnd *w = rt_wnd(u->b.hwnd);
    *v = u->pos; /* no buddy number: the stored position */
    if (!w || !(w->style & RT_UDS_SETBUDDYINT) || !rt_wnd(u->buddy)) return true;
    uint16_t buf[64];
    int n = (int)rt_msg_send(u->buddy, WM_GETTEXT, 64, (uint64_t)(uintptr_t)buf, true);
    buf[RT_MAX(RT_MIN(n, 63), 0)] = 0;
    int i = 0, sign = 1;
    long long val = 0;
    bool any = false;
    while (buf[i] == ' ') i++;
    if (buf[i] == '-') { sign = -1; i++; }
    if (u->base == 16) {
        if (buf[i] == '0' && (buf[i + 1] == 'x' || buf[i + 1] == 'X')) i += 2;
        for (; buf[i]; i++) {
            int d = (buf[i] >= '0' && buf[i] <= '9') ? buf[i] - '0' : (buf[i] >= 'a' && buf[i] <= 'f') ? buf[i] - 'a' + 10 : (buf[i] >= 'A' && buf[i] <= 'F') ? buf[i] - 'A' + 10 : -1;
            if (d < 0) return false;
            val = val * 16 + d; any = true;
        }
    } else {
        for (; buf[i]; i++) {
            if (buf[i] == ',') continue;
            if (buf[i] < '0' || buf[i] > '9') return false;
            val = val * 10 + (buf[i] - '0'); any = true;
        }
    }
    if (!any) return false;
    *v = (int)(val * sign);
    return true;
}
static void rt_ud_show(RtUpDown *u) {
    RtWnd *w = rt_wnd(u->b.hwnd);
    if (!w || !(w->style & RT_UDS_SETBUDDYINT) || !rt_wnd(u->buddy)) return;
    uint16_t buf[40];
    rt_ud_format(u, u->pos, buf, 40);
    rt_msg_send(u->buddy, WM_SETTEXT, 0, (uint64_t)(uintptr_t)buf, true);
}
static int rt_ud_lo(RtUpDown *u) { return RT_MIN(u->lo, u->hi); }
static int rt_ud_hi(RtUpDown *u) { return RT_MAX(u->lo, u->hi); }
/* One step: `up` is the up (or right) arrow. */
static void rt_ud_step(RtUpDown *u, bool up) {
    RtWnd *w = rt_wnd(u->b.hwnd);
    if (!w) return;
    int cur = u->pos;
    int v;
    if (rt_ud_read_buddy(u, &v)) cur = v;
    int inc = u->naccel ? (int)u->accel[0].inc : 1;
    uint32_t held = (rt_msg_now() - u->press_time) / 1000u;
    for (int i = 0; i < u->naccel; i++) if (held >= u->accel[i].secs) inc = (int)u->accel[i].inc;
    int delta = up ? inc : -inc;
    if (u->lo > u->hi) delta = -delta; /* a range from high to low */
    uint8_t nm[32];
    memset(nm, 0, sizeof(nm));
    rt_cc_set32(nm, 24, (uint32_t)cur);
    rt_cc_set32(nm, 28, (uint32_t)delta);
    if (rt_cc_notify(&u->b, RT_UDN_DELTAPOS, nm)) return;
    if (!(u = rt_ud_get(w->hwnd))) return;
    delta = rt_cc_i32(nm, 28);
    int np = cur + delta;
    int lo = rt_ud_lo(u), hi = rt_ud_hi(u);
    if (np > hi) np = (w->style & RT_UDS_WRAP) ? lo : hi;
    if (np < lo) np = (w->style & RT_UDS_WRAP) ? hi : lo;
    u->pos = np;
    rt_ud_show(u);
    uint32_t m = (w->style & RT_UDS_HORZ) ? WM_HSCROLL : WM_VSCROLL;
    if (u->b.notify && rt_wnd(u->b.notify)) rt_msg_send(u->b.notify, m, RT_MAKELONG(4 /* SB_THUMBPOSITION */, (uint16_t)np), u->b.hwnd, true);
}

RT_CC_SUBCLASSPROC(rt_ud_buddy_proc)
static uint64_t rt_ud_buddy_proc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp, uint64_t id, uint64_t ref) {
    (void)id;
    uint64_t ud = ref;
    RtUpDown *u = rt_ud_get(ud);
    if (u && u->buddy == hwnd && msg == WM_KEYDOWN && (wp == RT_VK_UP || wp == RT_VK_DOWN)) {
        RtWnd *w = rt_wnd(ud);
        if (w && (w->style & RT_UDS_ARROWKEYS)) { rt_ud_step(u, wp == RT_VK_UP); return 0; }
    }
    if (u && u->buddy == hwnd && msg == WM_KEYUP && (wp == RT_VK_UP || wp == RT_VK_DOWN)) {
        RtWnd *w = rt_wnd(ud);
        if (w && (w->style & RT_UDS_ARROWKEYS)) {
            uint32_t m = (w->style & RT_UDS_HORZ) ? WM_HSCROLL : WM_VSCROLL;
            rt_msg_send(u->b.notify, m, RT_MAKELONG(8 /* SB_ENDSCROLL */, (uint16_t)u->pos), ud, true);
            return 0;
        }
    }
    return rt_cc_def_subclass(hwnd, msg, wp, lp);
}
static uint64_t rt_ud_buddy_addr(void) { return rt_gui_native_addr(rt_ud_buddy_proc_entry); }

static uint64_t rt_ud_set_buddy(RtUpDown *u, uint64_t buddy) {
    uint64_t old = u->buddy;
    if (old && rt_wnd(old)) rt_cc_remove_subclass(old, rt_ud_buddy_addr(), 1);
    u->buddy = rt_wnd(buddy) ? buddy : 0;
    RtWnd *w = rt_wnd(u->b.hwnd);
    if (!w || !u->buddy) return old;
    rt_cc_set_subclass(u->buddy, rt_ud_buddy_addr(), 1, u->b.hwnd);
    if (w->style & (RT_UDS_ALIGNRIGHT | RT_UDS_ALIGNLEFT)) {
        /* sit at the buddy's edge, as tall as it, and take our width from it */
        RtWnd *bw = rt_wnd(u->buddy);
        int width = w->wr.r - w->wr.l;
        if (width <= 0) width = 16;
        RtRect br = bw->wr;
        bool right = (w->style & RT_UDS_ALIGNRIGHT) != 0;
        int x = right ? br.r - width : br.l;
        rt_wnd_set_pos(bw, 0, right ? br.l : br.l + width, br.t, br.r - br.l - width, br.b - br.t, SWP_NOZORDER | SWP_NOACTIVATE);
        rt_wnd_set_pos(w, 0, x, br.t, width, br.b - br.t, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    rt_ud_show(u);
    return old;
}
static void rt_ud_paint(RtUpDown *u, uint64_t hdc) {
    RtRect c = rt_cc_client(u->b.hwnd);
    RtWnd *w = rt_wnd(u->b.hwnd);
    bool horz = w && (w->style & RT_UDS_HORZ);
    RtRect a, b; /* a: up (or right), b: down (or left) */
    if (horz) { int m = (c.l + c.r) / 2; b = rt_rect(c.l, c.t, m, c.b); a = rt_rect(m, c.t, c.r, c.b); }
    else { int m = (c.t + c.b) / 2; a = rt_rect(c.l, c.t, c.r, m); b = rt_rect(c.l, m, c.r, c.b); }
    bool enabled = w && !(w->style & WS_DISABLED);
    uint32_t cr = rt_sys_color(enabled ? RT_COLOR_BTNTEXT : RT_COLOR_GRAYTEXT);
    rt_cc_button_face(hdc, a, u->pressed == 1);
    rt_cc_button_face(hdc, b, u->pressed == 2);
    rt_cc_arrow(hdc, a, horz ? 3 : 0, cr);
    rt_cc_arrow(hdc, b, horz ? 2 : 1, cr);
}

RT_BUILTIN_WNDPROC(rt_ud_proc)
static uint64_t rt_ud_proc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) return 0;
    RtUpDown *u = (RtUpDown *)w->ctl;
    if (msg == WM_NCCREATE) {
        u = (RtUpDown *)rt_gui_xalloc(sizeof(RtUpDown));
        u->b.hwnd = hwnd;
        u->lo = 100; u->hi = 0; u->base = 10;
        w->ctl = u;
        w->ctl_free = rt_ud_free;
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    }
    if (!u) return rt_def_window_proc(hwnd, msg, wp, lp, true);
    uint64_t res;
    if (rt_cc_base_msg(&u->b, msg, wp, lp, &res)) return res;
    switch (msg) {
    case WM_CREATE:
        rt_cc_base_init(&u->b, hwnd, lp);
        if (w->style & RT_UDS_AUTOBUDDY) {
            /* the window just before it in the z-order (created before it) */
            uint64_t prev = w->prev_sibling >= 0 ? g_wnds[w->prev_sibling].hwnd : 0;
            if (!prev && w->next_sibling >= 0) prev = g_wnds[w->next_sibling].hwnd;
            if (prev) rt_ud_set_buddy(u, prev);
        }
        return 0;
    case WM_DESTROY:
        if (u->buddy && rt_wnd(u->buddy)) rt_cc_remove_subclass(u->buddy, rt_ud_buddy_addr(), 1);
        rt_timer_kill(hwnd, 1, false);
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: case WM_PRINTCLIENT: {
        RtCcPaint p;
        if (rt_cc_paint_begin(hwnd, msg, wp, &p)) { rt_ud_paint(u, p.hdc); rt_cc_paint_end(hwnd, &p); }
        return 0;
    }
    case WM_LBUTTONDOWN: {
        int x = RT_GET_X_LPARAM(lp), y = RT_GET_Y_LPARAM(lp);
        RtRect c = rt_cc_client(hwnd);
        bool up = (w->style & RT_UDS_HORZ) ? x >= (c.l + c.r) / 2 : y < (c.t + c.b) / 2;
        u->pressed = up ? 1 : 2;
        u->press_time = rt_msg_now();
        rt_wnd_set_capture(hwnd);
        rt_cc_invalidate(hwnd);
        if (u->buddy && rt_wnd(u->buddy)) rt_wnd_set_focus(u->buddy);
        rt_ud_step(u, up);
        /* holding the button repeats the step */
        if ((u = rt_ud_get(hwnd)) && u->pressed) rt_timer_set(hwnd, 1, 400, 0, false);
        return 0;
    }
    case WM_TIMER:
        if (wp == 1 && u->pressed) { rt_timer_set(hwnd, 1, 80, 0, false); rt_ud_step(u, u->pressed == 1); }
        return 0;
    case WM_LBUTTONUP: case WM_CAPTURECHANGED:
        if (msg == WM_CAPTURECHANGED && lp == hwnd) return 0;
        if (u->pressed) {
            u->pressed = 0;
            rt_timer_kill(hwnd, 1, false);
            rt_cc_invalidate(hwnd);
            uint32_t m = (w->style & RT_UDS_HORZ) ? WM_HSCROLL : WM_VSCROLL;
            if (u->b.notify && rt_wnd(u->b.notify)) rt_msg_send(u->b.notify, m, RT_MAKELONG(8 /* SB_ENDSCROLL */, (uint16_t)u->pos), hwnd, true);
        }
        if (msg == WM_LBUTTONUP && g_capture == hwnd) rt_wnd_set_capture(0);
        return 0;
    case WM_KEYDOWN:
        if ((w->style & RT_UDS_ARROWKEYS) && (wp == RT_VK_UP || wp == RT_VK_DOWN)) rt_ud_step(u, wp == RT_VK_UP);
        return 0;
    case 0x465u: u->hi = (int16_t)RT_LOWORD(lp); u->lo = (int16_t)RT_HIWORD(lp); return 0; /* UDM_SETRANGE(0, MAKELONG(upper, lower)) */
    case 0x466u: return RT_MAKELONG(u->hi, u->lo); /* UDM_GETRANGE */
    case 0x46Fu: u->lo = (int)wp; u->hi = (int)lp; return 0; /* UDM_SETRANGE32(lower, upper) */
    case 0x470u: if (wp) wr32(wp, (uint32_t)u->lo); if (lp) wr32(lp, (uint32_t)u->hi); return 0; /* UDM_GETRANGE32 */
    case 0x467u: case 0x471u: { /* UDM_SETPOS (LOWORD), UDM_SETPOS32 */
        int v = msg == 0x467u ? (int16_t)RT_LOWORD(lp) : (int)lp;
        int old = u->pos;
        int cur;
        if (rt_ud_read_buddy(u, &cur)) old = (w->style & RT_UDS_SETBUDDYINT) && rt_wnd(u->buddy) ? cur : old;
        if (v < rt_ud_lo(u)) v = rt_ud_lo(u);
        if (v > rt_ud_hi(u)) v = rt_ud_hi(u);
        u->pos = v;
        rt_ud_show(u);
        return msg == 0x467u ? (uint64_t)(uint16_t)old : (uint64_t)(uint32_t)old;
    }
    case 0x468u: { /* UDM_GETPOS: HIWORD nonzero when the buddy's text is not a number */
        int v = u->pos;
        if (!rt_ud_read_buddy(u, &v)) return RT_MAKELONG(u->pos, 1);
        u->pos = v;
        return RT_MAKELONG(v, 0);
    }
    case 0x472u: { /* UDM_GETPOS32(0, BOOL *error) */
        int v = u->pos;
        bool ok = rt_ud_read_buddy(u, &v);
        if (lp) wr32(lp, ok ? 0u : 1u);
        if (ok) u->pos = v;
        return (uint64_t)(uint32_t)u->pos;
    }
    case 0x469u: return rt_ud_set_buddy(u, wp); /* UDM_SETBUDDY */
    case 0x46Au: return u->buddy; /* UDM_GETBUDDY */
    case 0x46Bu: { /* UDM_SETACCEL(n, UDACCEL *) */
        if (!lp || wp == 0) return 0;
        u->naccel = (int)RT_MIN(wp, 8);
        for (int i = 0; i < u->naccel; i++) { u->accel[i].secs = rd32(lp + 8u * (uint64_t)i); u->accel[i].inc = rd32(lp + 8u * (uint64_t)i + 4); }
        return 1;
    }
    case 0x46Cu: { /* UDM_GETACCEL(n, UDACCEL *) */
        int n = u->naccel ? u->naccel : 1;
        for (int i = 0; lp && i < RT_MIN((int)wp, n); i++) {
            wr32(lp + 8u * (uint64_t)i, u->naccel ? u->accel[i].secs : 0);
            wr32(lp + 8u * (uint64_t)i + 4, u->naccel ? u->accel[i].inc : 1);
        }
        return (uint64_t)n;
    }
    case 0x46Du: { /* UDM_SETBASE: 10 or 16 */
        if (wp != 10 && wp != 16) return 0;
        int old = u->base;
        u->base = (int)wp;
        rt_ud_show(u);
        return (uint64_t)old;
    }
    case 0x46Eu: return (uint64_t)u->base; /* UDM_GETBASE */
    default: return rt_def_window_proc(hwnd, msg, wp, lp, true);
    }
}

/* CreateUpDownControl(style, x, y, cx, cy, parent, id, hinst, buddy, upper, lower, pos) */
RT_GUI_API(rt_api_create_up_down_control) {
    uint64_t h = rt_wnd_create(0, (const uint16_t *)u"msctls_updown32", 0, NULL, GU(0), GI(1), GI(2), GI(3), GI(4), GA(5), (uint64_t)GU(6), GA(7), 0, true,
                               (uint64_t)(uintptr_t)u"msctls_updown32", 0);
    if (!h) { GRET(0); return; }
    rt_msg_send(h, 0x46Fu, (uint64_t)(int64_t)GI(10), (uint64_t)(int64_t)GI(9), true); /* UDM_SETRANGE32 */
    if (GA(8)) rt_msg_send(h, 0x469u, GA(8), 0, true);
    rt_msg_send(h, 0x471u, 0, (uint64_t)(int64_t)GI(11), true);
    GRET(h);
}

static void rt_cc_register_bars(void) {
    rt_cc_register((const uint16_t *)u"msctls_statusbar32", rt_sb_proc, rt_sb_proc_entry, CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW, 0);
    rt_cc_register((const uint16_t *)u"msctls_progress32", rt_pb_proc, rt_pb_proc_entry, CS_HREDRAW | CS_VREDRAW, 0);
    rt_cc_register((const uint16_t *)u"msctls_trackbar32", rt_trk_proc, rt_trk_proc_entry, CS_DBLCLKS, 0);
    rt_cc_register((const uint16_t *)u"msctls_updown32", rt_ud_proc, rt_ud_proc_entry, CS_HREDRAW | CS_VREDRAW, 0);
}
