/* ============================ comctl32: tooltips and the tab control ============================ */

/* ---- tooltips (tooltips_class32) ----
   A tool is a rectangle of a window (or a whole window, TTF_IDISHWND) with a text: a string,
   a string resource, or LPSTR_TEXTCALLBACK, which asks the tool's window with
   TTN_GETDISPINFO in the form that window wants (WM_NOTIFYFORMAT, asked per tool, as
   Windows does). Mouse messages reach the tooltip through TTM_RELAYEVENT or, with
   TTF_SUBCLASS, a subclass of the tool's window. The tip shows after the initial delay and
   hides after the autopop delay; TTM_TRACKACTIVATE shows it at TTM_TRACKPOSITION. TTN_SHOW
   and TTN_POP go to the tool's window. */
#define RT_TTF_IDISHWND 0x1u
#define RT_TTF_CENTERTIP 0x2u
#define RT_TTF_SUBCLASS 0x10u
#define RT_TTF_TRACK 0x20u
#define RT_TTF_ABSOLUTE 0x80u
#define RT_TTF_TRANSPARENT 0x100u
#define RT_TTF_DI_SETITEM 0x8000u
#define RT_TTS_ALWAYSTIP 0x1u
#define RT_TTS_NOPREFIX 0x2u
#define RT_TTN_GETDISPINFO(u) ((u) ? (uint32_t)-530 : (uint32_t)-520)
#define RT_TTN_SHOW ((uint32_t)-521)
#define RT_TTN_POP ((uint32_t)-522)

typedef struct {
    uint32_t flags;
    uint64_t hwnd, id;
    RtRect rect;
    uint64_t hinst;
    uint16_t *text;         /* NULL: callback */
    uint64_t lparam;
    bool unicode;           /* the tool window's notification format */
} RtTool;

typedef struct {
    RtCcBase b;
    RtTool *tools;
    int n, cap;
    bool active;
    int hot;                /* tool under the mouse, waiting for the delay; -1 none */
    int cur;                /* tool shown or tracked; -1 none */
    bool shown, tracking;
    int track_x, track_y;
    uint32_t delay[4];      /* TTDT_AUTOMATIC (unused), RESHOW, AUTOPOP, INITIAL */
    uint32_t bk, fg;
    int max_w;
    RtRect margin;
    uint16_t *title;
    int title_icon;
    uint16_t *shown_text;
    uint32_t last_pop;
} RtTips;

static RtTips *rt_tt_get(uint64_t hwnd) { RtWnd *w = rt_wnd(hwnd); return w ? (RtTips *)w->ctl : NULL; }
static void rt_tt_free(void *v) {
    RtTips *t = (RtTips *)v;
    for (int i = 0; i < t->n; i++) free(t->tools[i].text);
    free(t->tools); free(t->title); free(t->shown_text);
    free(t);
}
static uint64_t rt_tt_window_of(const RtTool *tool) { return (tool->flags & RT_TTF_IDISHWND) ? tool->id : tool->hwnd; }

/* TTTOOLINFO: cbSize 0, uFlags 4, hwnd 8, uId 16, rect 24, hinst 40, lpszText 48, lParam 56
   (V2 and later), lpReserved 64 (V3). */
static int rt_tt_find(RtTips *t, const uint8_t *ti) {
    if (!ti) return -1;
    uint64_t hwnd = rt_cc_u64(ti, 8), id = rt_cc_u64(ti, 16);
    for (int i = 0; i < t->n; i++) if (t->tools[i].hwnd == hwnd && t->tools[i].id == id) return i;
    return -1;
}

RT_CC_SUBCLASSPROC(rt_tt_tool_subclass)
static uint64_t rt_tt_subclass_addr(void) { return rt_gui_native_addr(rt_tt_tool_subclass_entry); }

static void rt_tt_set_text(RtTool *tool, uint64_t p, uint64_t hinst, bool wide) {
    free(tool->text);
    tool->text = NULL;
    if (p == RT_TEXTCALLBACK) return;
    tool->text = rt_cc_text_arg(hinst, p, wide);
}

/* The tool's text now, asking its window when it is a callback. Caller frees. */
static uint16_t *rt_tt_text(RtTips *t, int i) {
    RtTool *tool = &t->tools[i];
    if (tool->text) return rt_gui_wdup(tool->text, -1);
    /* NMTTDISPINFOA: hdr, lpszText 24, szText[80] 32, hinst 112, uFlags 120, lParam 128
       NMTTDISPINFOW: hdr, lpszText 24, szText[80] 32, hinst 192, uFlags 200, lParam 208 */
    bool u = tool->unicode;
    uint8_t nm[216];
    memset(nm, 0, sizeof(nm));
    rt_cc_set64(nm, 0, t->b.hwnd);
    rt_cc_set64(nm, 8, tool->id);
    rt_cc_set32(nm, 16, RT_TTN_GETDISPINFO(u));
    rt_cc_set64(nm, 24, (uint64_t)(uintptr_t)(nm + 32));
    rt_cc_set32(nm, u ? 200 : 120, tool->flags);
    rt_cc_set64(nm, u ? 208 : 128, tool->lparam);
    uint64_t target = tool->hwnd;
    if (target && rt_wnd(target)) rt_msg_send(target, WM_NOTIFY, tool->id, (uint64_t)(uintptr_t)nm, true);
    if (!(t = rt_tt_get(t->b.hwnd)) || i >= t->n) return rt_gui_wdup((const uint16_t *)u"", 0);
    tool = &t->tools[i];
    uint64_t p = rt_cc_u64(nm, 24);
    uint64_t hinst = rt_cc_u64(nm, u ? 192 : 112);
    uint16_t *s;
    if (p && RT_IS_INTRES(p)) s = rt_cc_text_arg(hinst, p, u);
    else if (p == (uint64_t)(uintptr_t)(nm + 32)) s = u ? rt_gui_wdup((const uint16_t *)(nm + 32), 80) : rt_gui_a2w((const char *)(nm + 32), (int)strnlen((const char *)(nm + 32), 80));
    else s = rt_cc_str(p, u);
    if (rt_cc_u32(nm, u ? 200 : 120) & RT_TTF_DI_SETITEM) { free(tool->text); tool->text = rt_gui_wdup(s, -1); }
    return s;
}

static void rt_tt_fill_info(RtTips *t, int i, uint8_t *ti, bool wide) {
    RtTool *tool = &t->tools[i];
    uint32_t size = rt_cc_u32(ti, 0);
    rt_cc_set32(ti, 4, tool->flags);
    rt_cc_set64(ti, 8, tool->hwnd);
    rt_cc_set64(ti, 16, tool->id);
    rt_rect_write(ti + 24, tool->rect);
    rt_cc_set64(ti, 40, tool->hinst);
    uint64_t buf = rt_cc_u64(ti, 48);
    if (!tool->text) rt_cc_set64(ti, 48, RT_TEXTCALLBACK);
    else if (buf && buf != RT_TEXTCALLBACK && !RT_IS_INTRES(buf)) rt_cc_copy_out(buf, 80, tool->text, wide); /* comctl32 assumes an 80-character buffer */
    if (size >= 64) rt_cc_set64(ti, 56, tool->lparam);
}

/* Size of the tip window for `s`. */
static void rt_tt_measure(RtTips *t, const uint16_t *s, int *cx, int *cy) {
    uint64_t hdc = rt_gdi_create_compatible_dc(0);
    rt_gdi_select(hdc, rt_cc_font(t->b.hwnd));
    RtRect r = rt_rect(0, 0, t->max_w > 0 ? t->max_w : 10000, 0);
    RtWnd *w = rt_wnd(t->b.hwnd);
    uint32_t fmt = RT_DT_CALCRECT | RT_DT_EXPANDTABS | (t->max_w > 0 ? RT_DT_WORDBREAK : RT_DT_SINGLELINE) | ((w && (w->style & RT_TTS_NOPREFIX)) ? RT_DT_NOPREFIX : 0);
    rt_gdi_draw_text(hdc, s, -1, &r, fmt, 0);
    if (t->title) { /* the title line, drawn in the same font, may be the wider one */
        RtRect tr = rt_rect(0, 0, 10000, 0);
        rt_gdi_draw_text(hdc, t->title, -1, &tr, RT_DT_CALCRECT | RT_DT_SINGLELINE | RT_DT_NOPREFIX, 0);
        if (tr.r - tr.l > r.r - r.l) r.r = r.l + (tr.r - tr.l);
    }
    rt_gdi_lock(); rt_dc_free(hdc); rt_gdi_unlock();
    int title_h = t->title ? rt_cc_font_height(rt_cc_font(t->b.hwnd)) + 2 : 0;
    int pad = 1 + 2; /* the border and the text margin */
    *cx = (r.r - r.l) + 2 * pad + t->margin.l + t->margin.r;
    *cy = (r.b - r.t) + title_h + 2 * pad + t->margin.t + t->margin.b;
}

/* New text for the tool on show: draw it and fit the tip to it where it is. */
static void rt_tt_refresh(RtTips *t, int i) {
    uint64_t hwnd = t->b.hwnd;
    uint16_t *s = rt_tt_text(t, i);
    if (!(t = rt_tt_get(hwnd)) || !t->shown || t->cur != i) { free(s); return; }
    free(t->shown_text);
    t->shown_text = s;
    int cx, cy;
    rt_tt_measure(t, s, &cx, &cy);
    RtWnd *w = rt_wnd(hwnd);
    if (w) rt_wnd_set_pos(w, 0, 0, 0, cx, cy, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    rt_cc_invalidate(hwnd);
}

static void rt_tt_hide(RtTips *t) {
    rt_timer_kill(t->b.hwnd, 2, false);
    if (!t->shown) return;
    int cur = t->cur;
    t->shown = false;
    t->cur = -1;
    t->last_pop = rt_msg_now();
    RtWnd *w = rt_wnd(t->b.hwnd);
    if (w) rt_wnd_show(w, 0);
    if (cur >= 0 && cur < t->n) {
        uint8_t nm[24];
        rt_cc_set64(nm, 0, t->b.hwnd); rt_cc_set64(nm, 8, t->tools[cur].id); rt_cc_set32(nm, 16, RT_TTN_POP); rt_cc_set32(nm, 20, 0);
        if (rt_wnd(t->tools[cur].hwnd)) rt_msg_send(t->tools[cur].hwnd, WM_NOTIFY, t->tools[cur].id, (uint64_t)(uintptr_t)nm, true);
    }
}

/* Show tool `i` at screen (x, y); `track`: TTM_TRACKACTIVATE placement. */
static void rt_tt_show(RtTips *t, int i, int x, int y, bool track) {
    uint64_t hwnd = t->b.hwnd;
    uint16_t *s = rt_tt_text(t, i);
    if (!(t = rt_tt_get(hwnd)) || i >= t->n) { free(s); return; }
    if (!s[0] && !track) { free(s); return; } /* nothing to say */
    free(t->shown_text);
    t->shown_text = s;
    t->cur = i;
    int cx, cy;
    rt_tt_measure(t, s, &cx, &cy);
    RtTool *tool = &t->tools[i];
    uint8_t nm[24];
    rt_cc_set64(nm, 0, hwnd); rt_cc_set64(nm, 8, tool->id); rt_cc_set32(nm, 16, RT_TTN_SHOW); rt_cc_set32(nm, 20, 0);
    uint64_t placed = rt_wnd(tool->hwnd) ? rt_msg_send(tool->hwnd, WM_NOTIFY, tool->id, (uint64_t)(uintptr_t)nm, true) : 0;
    if (!(t = rt_tt_get(hwnd))) return;
    RtWnd *w = rt_wnd(hwnd);
    if (!w) return;
    if (!placed) {
        if (!track && (t->tools[i].flags & RT_TTF_CENTERTIP)) {
            /* centered below the tool */
            RtWnd *tw = rt_wnd(rt_tt_window_of(&t->tools[i]));
            if (tw) {
                RtRect r = (t->tools[i].flags & RT_TTF_IDISHWND) ? rt_cc_client(tw->hwnd) : t->tools[i].rect;
                int ox = r.l, oy = r.b;
                rt_wnd_client_to_screen(tw, &ox, &oy);
                x = ox + (r.r - r.l - cx) / 2;
                y = oy + 2;
            }
        } else if (!track || !(t->tools[i].flags & RT_TTF_ABSOLUTE)) {
            if (!track) y += 20; /* below the cursor */
        }
        rt_wnd_set_pos(w, (uint64_t)-1, x, y, cx, cy, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    } else rt_wnd_set_pos(w, (uint64_t)-1, 0, 0, cx, cy, SWP_NOMOVE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    if (!(t = rt_tt_get(hwnd))) return;
    t->shown = true;
    rt_cc_invalidate(hwnd);
    if (!track) rt_timer_set(hwnd, 2, t->delay[2], 0, false);
}

/* The tool at client point (x, y) of window `hwnd`, or -1. */
static int rt_tt_hit(RtTips *t, uint64_t hwnd, int x, int y) {
    for (int i = 0; i < t->n; i++)
        if (!(t->tools[i].flags & RT_TTF_IDISHWND) && t->tools[i].hwnd == hwnd && rt_rect_has(t->tools[i].rect, x, y)) return i;
    for (int i = 0; i < t->n; i++)
        if ((t->tools[i].flags & RT_TTF_IDISHWND) && t->tools[i].id == hwnd) return i;
    return -1;
}

static bool rt_tt_may_show(RtTips *t, int i) {
    RtWnd *w = rt_wnd(t->b.hwnd);
    if (!t->active || !w) return false;
    if (w->style & RT_TTS_ALWAYSTIP) return true;
    RtWnd *tw = rt_wnd(rt_tt_window_of(&t->tools[i]));
    RtWnd *top = tw ? rt_wnd_top(tw) : NULL;
    return top && top->hwnd == g_active;
}

/* A mouse message of a tool window (TTM_RELAYEVENT or the subclass). */
static void rt_tt_relay(RtTips *t, uint64_t hwnd, uint32_t msg, uint64_t lp) {
    if (t->tracking) return;
    switch (msg) {
    case WM_MOUSEMOVE: {
        int i = rt_tt_hit(t, hwnd, RT_GET_X_LPARAM(lp), RT_GET_Y_LPARAM(lp));
        if (i < 0 || !rt_tt_may_show(t, i)) { t->hot = -1; rt_timer_kill(t->b.hwnd, 1, false); rt_tt_hide(t); return; }
        if (t->shown && t->cur == i) return;
        if (t->hot == i) return;
        bool reshow = t->shown || rt_msg_now() - t->last_pop < t->delay[1] * 2;
        rt_tt_hide(t);
        t->hot = i;
        rt_timer_set(t->b.hwnd, 1, reshow ? t->delay[1] : t->delay[3], 0, false);
        return;
    }
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_MBUTTONDOWN: case WM_MBUTTONUP:
    case WM_NCMOUSEMOVE: case WM_MOUSELEAVE:
        t->hot = -1;
        rt_timer_kill(t->b.hwnd, 1, false);
        rt_tt_hide(t);
        return;
    default: return;
    }
}

static uint64_t rt_tt_tool_subclass(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp, uint64_t id, uint64_t ref) {
    (void)id;
    RtTips *t = rt_tt_get(ref);
    if (t && ((msg >= WM_MOUSEMOVE && msg <= WM_MBUTTONDBLCLK) || msg == WM_NCMOUSEMOVE || msg == WM_MOUSELEAVE)) rt_tt_relay(t, hwnd, msg, lp);
    return rt_cc_def_subclass(hwnd, msg, wp, lp);
}

static void rt_tt_unsubclass(RtTips *t, RtTool *tool) {
    if (!(tool->flags & RT_TTF_SUBCLASS)) return;
    uint64_t win = rt_tt_window_of(tool);
    for (int k = 0; k < t->n; k++) if (&t->tools[k] != tool && (t->tools[k].flags & RT_TTF_SUBCLASS) && rt_tt_window_of(&t->tools[k]) == win) return;
    if (rt_wnd(win)) rt_cc_remove_subclass(win, rt_tt_subclass_addr(), t->b.hwnd);
}

static uint64_t rt_tt_add(RtTips *t, const uint8_t *ti, bool wide) {
    if (!ti || rt_cc_u32(ti, 0) < 56) return 0;
    if (rt_tt_find(t, ti) >= 0) return 0;
    if (t->n == t->cap) {
        t->cap = t->cap ? t->cap * 2 : 8;
        t->tools = (RtTool *)realloc(t->tools, sizeof(RtTool) * (size_t)t->cap);
        if (!t->tools) rt_trap("out of memory in a tooltip");
    }
    RtTool *tool = &t->tools[t->n];
    memset(tool, 0, sizeof(*tool));
    tool->flags = rt_cc_u32(ti, 4);
    tool->hwnd = rt_cc_u64(ti, 8);
    tool->id = rt_cc_u64(ti, 16);
    tool->rect = rt_rect_read(ti + 24);
    tool->hinst = rt_cc_u64(ti, 40);
    if (rt_cc_u32(ti, 0) >= 64) tool->lparam = rt_cc_u64(ti, 56);
    rt_tt_set_text(tool, rt_cc_u64(ti, 48), tool->hinst, wide);
    tool->unicode = rt_cc_query_format(t->b.hwnd, tool->hwnd);
    t->n++;
    if (tool->flags & RT_TTF_SUBCLASS) {
        uint64_t win = rt_tt_window_of(tool);
        if (rt_wnd(win)) rt_cc_set_subclass(win, rt_tt_subclass_addr(), t->b.hwnd, t->b.hwnd);
    }
    return 1;
}
static void rt_tt_delete(RtTips *t, int i) {
    if (t->cur == i) rt_tt_hide(t);
    if (t->hot == i) { t->hot = -1; rt_timer_kill(t->b.hwnd, 1, false); }
    RtTool tool = t->tools[i];
    memmove(&t->tools[i], &t->tools[i + 1], sizeof(RtTool) * (size_t)(t->n - i - 1));
    t->n--;
    t->tools[t->n] = tool; /* so the subclass check below doesn't see it */
    rt_tt_unsubclass(t, &t->tools[t->n]);
    free(tool.text);
    if (t->cur > i) t->cur--;
    if (t->hot > i) t->hot--;
}
static void rt_tt_default_delays(RtTips *t, uint32_t initial) {
    t->delay[3] = initial;
    t->delay[1] = initial / 5;
    t->delay[2] = initial * 10;
}

static void rt_tt_paint(RtTips *t, uint64_t hdc) {
    RtRect c = rt_cc_client(t->b.hwnd);
    rt_cc_fill(hdc, c, t->bk != RT_CLR_DEFAULT ? t->bk : rt_sys_color(RT_COLOR_INFOBK));
    rt_cc_frame(hdc, c, rt_sys_color(RT_COLOR_WINDOWFRAME));
    if (!t->shown_text) return;
    uint32_t fg = t->fg != RT_CLR_DEFAULT ? t->fg : rt_sys_color(RT_COLOR_INFOTEXT);
    RtRect r = rt_rect(c.l + 3 + t->margin.l, c.t + 3 + t->margin.t, c.r - 3 - t->margin.r, c.b - 3 - t->margin.b);
    if (t->title) {
        int h = rt_cc_font_height(rt_cc_font(t->b.hwnd));
        rt_cc_text(hdc, t->title, -1, rt_rect(r.l, r.t, r.r, r.t + h), RT_DT_SINGLELINE | RT_DT_NOPREFIX, fg);
        r.t += h + 2;
    }
    RtWnd *w = rt_wnd(t->b.hwnd);
    uint32_t fmt = RT_DT_EXPANDTABS | (t->max_w > 0 ? RT_DT_WORDBREAK : RT_DT_SINGLELINE) | ((w && (w->style & RT_TTS_NOPREFIX)) ? RT_DT_NOPREFIX : 0);
    rt_cc_text(hdc, t->shown_text, -1, r, fmt, fg);
}

RT_BUILTIN_WNDPROC(rt_tt_proc)
static uint64_t rt_tt_proc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) return 0;
    RtTips *t = (RtTips *)w->ctl;
    if (msg == WM_NCCREATE) {
        t = (RtTips *)rt_gui_xalloc(sizeof(RtTips));
        t->b.hwnd = hwnd;
        t->active = true;
        t->hot = t->cur = -1;
        t->bk = t->fg = RT_CLR_DEFAULT;
        t->max_w = -1;
        rt_tt_default_delays(t, 500);
        w->ctl = t;
        w->ctl_free = rt_tt_free;
        w->exstyle |= WS_EX_TOOLWINDOW; /* tooltips are tool windows */
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    }
    if (!t) return rt_def_window_proc(hwnd, msg, wp, lp, true);
    uint64_t res;
    if (rt_cc_base_msg(&t->b, msg, wp, lp, &res)) return res;
    bool wide = true;
    switch (msg) {
    case WM_CREATE: rt_cc_base_init(&t->b, hwnd, lp); return 0;
    case WM_DESTROY:
        while (t->n) rt_tt_delete(t, t->n - 1);
        rt_timer_kill(hwnd, 1, false);
        rt_timer_kill(hwnd, 2, false);
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: case WM_PRINTCLIENT: {
        RtCcPaint p;
        if (rt_cc_paint_begin(hwnd, msg, wp, &p)) { rt_tt_paint(t, p.hdc); rt_cc_paint_end(hwnd, &p); }
        return 0;
    }
    case WM_NCHITTEST: return (uint64_t)-1; /* HTTRANSPARENT: clicks go through the tip */
    case WM_MOUSEACTIVATE: return 3;        /* MA_NOACTIVATE */
    case WM_MOUSEMOVE: case WM_LBUTTONDOWN: if (!t->tracking) rt_tt_hide(t); return 0;
    case WM_TIMER:
        if (wp == 1) {
            rt_timer_kill(hwnd, 1, false);
            if (t->hot >= 0 && t->hot < t->n && rt_tt_may_show(t, t->hot)) {
                int32_t x, y;
                rt_cc_cursor_pos(&x, &y);
                rt_tt_show(t, t->hot, x, y, false);
                if ((t = rt_tt_get(hwnd))) t->hot = -1;
            }
        } else if (wp == 2) rt_tt_hide(t);
        return 0;
    case 0x401u: /* TTM_ACTIVATE */
        t->active = wp != 0;
        if (!t->active) { t->hot = -1; rt_timer_kill(hwnd, 1, false); rt_tt_hide(t); }
        return 0;
    case 0x403u: { /* TTM_SETDELAYTIME(which, ms) */
        int ms = (int16_t)RT_LOWORD(lp);
        if (wp == 0) rt_tt_default_delays(t, ms < 0 ? 500 : (uint32_t)ms);
        else if (wp <= 3) t->delay[wp] = ms < 0 ? (wp == 1 ? 100u : wp == 2 ? 5000u : 500u) : (uint32_t)ms;
        return 0;
    }
    case 0x415u: return wp <= 3 ? (uint64_t)t->delay[wp == 0 ? 2 : wp] : 0; /* TTM_GETDELAYTIME */
    case 0x404u: wide = false; /* fall through: TTM_ADDTOOLA */
    case 0x432u: return rt_tt_add(t, (const uint8_t *)(uintptr_t)lp, wide); /* TTM_ADDTOOLW */
    case 0x405u: case 0x433u: { /* TTM_DELTOOLA/W */
        int i = rt_tt_find(t, (const uint8_t *)(uintptr_t)lp);
        if (i >= 0) rt_tt_delete(t, i);
        return 0;
    }
    case 0x406u: case 0x434u: { /* TTM_NEWTOOLRECTA/W */
        int i = rt_tt_find(t, (const uint8_t *)(uintptr_t)lp);
        if (i >= 0) t->tools[i].rect = rt_rect_read((const uint8_t *)(uintptr_t)lp + 24);
        return 0;
    }
    case 0x407u: { /* TTM_RELAYEVENT(0, MSG *) */
        const uint8_t *m = (const uint8_t *)(uintptr_t)lp;
        if (m) rt_tt_relay(t, rt_cc_u64(m, 0), rt_cc_u32(m, 8), rt_cc_u64(m, 24));
        return 0;
    }
    case 0x408u: wide = false; /* fall through: TTM_GETTOOLINFOA */
    case 0x435u: { /* TTM_GETTOOLINFOW */
        int i = rt_tt_find(t, (const uint8_t *)(uintptr_t)lp);
        if (i < 0) return 0;
        rt_tt_fill_info(t, i, (uint8_t *)(uintptr_t)lp, wide);
        return 1;
    }
    case 0x409u: wide = false; /* fall through: TTM_SETTOOLINFOA */
    case 0x436u: { /* TTM_SETTOOLINFOW */
        const uint8_t *ti = (const uint8_t *)(uintptr_t)lp;
        int i = rt_tt_find(t, ti);
        if (i < 0) return 0;
        RtTool *tool = &t->tools[i];
        tool->flags = rt_cc_u32(ti, 4);
        tool->rect = rt_rect_read(ti + 24);
        tool->hinst = rt_cc_u64(ti, 40);
        if (rt_cc_u32(ti, 0) >= 64) tool->lparam = rt_cc_u64(ti, 56);
        rt_tt_set_text(tool, rt_cc_u64(ti, 48), tool->hinst, wide);
        if (t->shown && t->cur == i) rt_tt_refresh(t, i);
        return 0;
    }
    case 0x40Au: wide = false; /* fall through: TTM_HITTESTA */
    case 0x437u: { /* TTM_HITTESTW: TTHITTESTINFO { hwnd 0, pt 8, ti 16 } */
        uint8_t *ht = (uint8_t *)(uintptr_t)lp;
        if (!ht) return 0;
        int i = rt_tt_hit(t, rt_cc_u64(ht, 0), rt_cc_i32(ht, 8), rt_cc_i32(ht, 12));
        if (i < 0) return 0;
        uint8_t *ti = ht + 16;
        if (rt_cc_u32(ti, 0) >= 56) rt_tt_fill_info(t, i, ti, wide);
        return 1;
    }
    case 0x40Bu: wide = false; /* fall through: TTM_GETTEXTA(cch, ti) */
    case 0x438u: { /* TTM_GETTEXTW */
        uint8_t *ti = (uint8_t *)(uintptr_t)lp;
        int i = rt_tt_find(t, ti);
        if (i < 0 || !rt_cc_u64(ti, 48)) return 0;
        uint16_t *s = rt_tt_text(t, i);
        rt_cc_copy_out(rt_cc_u64(ti, 48), wp ? (int)wp : 80, s, wide);
        free(s);
        return 0;
    }
    case 0x40Cu: wide = false; /* fall through: TTM_UPDATETIPTEXTA */
    case 0x439u: { /* TTM_UPDATETIPTEXTW */
        const uint8_t *ti = (const uint8_t *)(uintptr_t)lp;
        int i = rt_tt_find(t, ti);
        if (i < 0) return 0;
        t->tools[i].hinst = rt_cc_u64(ti, 40);
        rt_tt_set_text(&t->tools[i], rt_cc_u64(ti, 48), t->tools[i].hinst, wide);
        if (t->shown && t->cur == i) rt_tt_refresh(t, i);
        return 0;
    }
    case 0x40Du: return (uint64_t)t->n; /* TTM_GETTOOLCOUNT */
    case 0x40Eu: wide = false; /* fall through: TTM_ENUMTOOLSA */
    case 0x43Au: { /* TTM_ENUMTOOLSW(index, ti) */
        if ((int)wp < 0 || (int)wp >= t->n || !lp) return 0;
        rt_tt_fill_info(t, (int)wp, (uint8_t *)(uintptr_t)lp, wide);
        return 1;
    }
    case 0x40Fu: wide = false; /* fall through: TTM_GETCURRENTTOOLA */
    case 0x43Bu: { /* TTM_GETCURRENTTOOLW */
        if (t->cur < 0 || !t->shown) return 0;
        if (lp) rt_tt_fill_info(t, t->cur, (uint8_t *)(uintptr_t)lp, wide);
        return 1;
    }
    case 0x410u: { /* TTM_WINDOWFROMPOINT(0, POINT *) */
        if (!lp) return 0;
        CpuState tmp;
        memset(&tmp, 0, sizeof(tmp));
        tmp.rcx = (uint64_t)rd32(lp) | ((uint64_t)rd32(lp + 4) << 32);
        rt_api_window_from_point(&tmp);
        return tmp.rax;
    }
    case 0x411u: { /* TTM_TRACKACTIVATE(fActivate, ti) */
        int i = rt_tt_find(t, (const uint8_t *)(uintptr_t)lp);
        if (wp) {
            if (i < 0 || !(t->tools[i].flags & RT_TTF_TRACK)) return 0;
            t->tracking = true;
            t->hot = -1; /* a hover in progress must not replace the tracking tool */
            rt_timer_kill(hwnd, 1, false);
            rt_tt_show(t, i, t->track_x, t->track_y, true);
        } else if (t->tracking) {
            t->tracking = false;
            rt_tt_hide(t);
        }
        return 0;
    }
    case 0x412u: /* TTM_TRACKPOSITION(0, MAKELONG(x, y)) */
        t->track_x = RT_GET_X_LPARAM(lp); t->track_y = RT_GET_Y_LPARAM(lp);
        if (t->tracking && t->shown) rt_wnd_set_pos(w, 0, t->track_x, t->track_y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    case 0x413u: t->bk = (uint32_t)wp; rt_cc_invalidate(hwnd); return 0; /* TTM_SETTIPBKCOLOR */
    case 0x414u: t->fg = (uint32_t)wp; rt_cc_invalidate(hwnd); return 0; /* TTM_SETTIPTEXTCOLOR */
    case 0x416u: return t->bk != RT_CLR_DEFAULT ? t->bk : rt_sys_color(RT_COLOR_INFOBK);   /* TTM_GETTIPBKCOLOR */
    case 0x417u: return t->fg != RT_CLR_DEFAULT ? t->fg : rt_sys_color(RT_COLOR_INFOTEXT); /* TTM_GETTIPTEXTCOLOR */
    case 0x418u: { int o = t->max_w; t->max_w = (int)lp; return (uint64_t)(int64_t)o; } /* TTM_SETMAXTIPWIDTH */
    case 0x419u: return (uint64_t)(int64_t)t->max_w; /* TTM_GETMAXTIPWIDTH */
    case 0x41Au: if (lp) t->margin = rt_rect_read((const void *)(uintptr_t)lp); return 0; /* TTM_SETMARGIN */
    case 0x41Bu: if (lp) rt_rect_write((void *)(uintptr_t)lp, t->margin); return 0; /* TTM_GETMARGIN */
    case 0x41Cu: t->hot = -1; rt_timer_kill(hwnd, 1, false); t->tracking = false; rt_tt_hide(t); return 0; /* TTM_POP */
    case 0x41Du: rt_cc_invalidate(hwnd); return 0; /* TTM_UPDATE */
    case 0x41Eu: { /* TTM_GETBUBBLESIZE(0, ti) */
        int i = rt_tt_find(t, (const uint8_t *)(uintptr_t)lp);
        if (i < 0) return 0;
        uint16_t *s = rt_tt_text(t, i);
        int cx = 0, cy = 0;
        if ((t = rt_tt_get(hwnd))) rt_tt_measure(t, s, &cx, &cy);
        free(s);
        return RT_MAKELONG(cx, cy);
    }
    case 0x41Fu: { /* TTM_ADJUSTRECT(fLarger, rect): text rectangle <-> window rectangle */
        if (!lp) return 0;
        RtRect r = rt_rect_read((const void *)(uintptr_t)lp);
        int s = wp ? 1 : -1;
        r.l -= s * (3 + t->margin.l); r.t -= s * (3 + t->margin.t);
        r.r += s * (3 + t->margin.r); r.b += s * (3 + t->margin.b);
        rt_rect_write((void *)(uintptr_t)lp, r);
        return 1;
    }
    case 0x420u: case 0x421u: /* TTM_SETTITLEA/W(icon, title) */
        free(t->title);
        t->title = (lp && !RT_IS_INTRES(lp)) ? rt_cc_str(lp, msg == 0x421u) : NULL;
        t->title_icon = (int)wp;
        if (t->title && !t->title[0]) { free(t->title); t->title = NULL; }
        return 1;
    case 0x423u: { /* TTM_GETTITLE(0, TTGETTITLE { dwSize 0, uTitleBitmap 4, cch 8, pszTitle 16 }) */
        uint8_t *g = (uint8_t *)(uintptr_t)lp;
        if (!g) return 0;
        rt_cc_set32(g, 4, (uint32_t)t->title_icon);
        if (rt_cc_u64(g, 16)) rt_cc_copy_out(rt_cc_u64(g, 16), (int)rt_cc_u32(g, 8), t->title ? t->title : (const uint16_t *)u"", true);
        return 0;
    }
    case 0x422u: { /* TTM_POPUP: show the tool under the cursor now */
        int32_t x, y;
        rt_cc_cursor_pos(&x, &y);
        for (int i = 0; i < t->n; i++) {
            RtWnd *tw = rt_wnd(rt_tt_window_of(&t->tools[i]));
            if (!tw) continue;
            int ox = 0, oy = 0;
            rt_wnd_client_to_screen(tw, &ox, &oy);
            if (rt_tt_hit(t, tw->hwnd, x - ox, y - oy) == i) { rt_tt_show(t, i, x, y, false); return 0; }
        }
        return 0;
    }
    default: return rt_def_window_proc(hwnd, msg, wp, lp, true);
    }
}

/* ---- tab control (SysTabControl32) ----
   Tabs sit in rows along the top (TCS_BOTTOM: the bottom), each as wide as its image and
   text plus padding (TCS_FIXEDWIDTH: one width); the selected tab is drawn 2 pixels larger,
   joined to the display area's raised border. Selection by mouse or keyboard asks the
   parent with TCN_SELCHANGING and reports TCN_SELCHANGE; TCM_SETCURSEL does neither, as on
   Windows.
   shortcut: a single-line control with more tabs than fit clips them instead of showing
   scroll arrows, and multiline rows keep their order; add both when an app needs them. */
#define RT_TCS_BOTTOM 0x2u
#define RT_TCS_MULTILINE 0x200u
#define RT_TCS_BUTTONS 0x100u
#define RT_TCS_FLATBUTTONS 0x8u
#define RT_TCS_FIXEDWIDTH 0x400u
#define RT_TCS_FOCUSNEVER 0x8000u
#define RT_TCS_OWNERDRAWFIXED 0x2000u
#define RT_TCIF_TEXT 0x1u
#define RT_TCIF_IMAGE 0x2u
#define RT_TCIF_PARAM 0x8u
#define RT_TCIF_STATE 0x10u
#define RT_TCN_KEYDOWN ((uint32_t)-550)
#define RT_TCN_SELCHANGE ((uint32_t)-551)
#define RT_TCN_SELCHANGING ((uint32_t)-552)
#define RT_TCN_FOCUSCHANGE ((uint32_t)-554)

typedef struct { uint16_t *text; int image; uint32_t state; uint8_t *extra; RtRect rect; int row; } RtTabItem;
typedef struct {
    RtCcBase b;
    RtTabItem *items;
    int n, cap;
    int cur, focus;
    uint64_t himl, tooltips;
    int extra;
    int fixed_w, fixed_h, pad_x, pad_y, min_w;
    int rows, item_h;
    bool focused;
    uint32_t ex_style;
} RtTabs;

static RtTabs *rt_tab_get(uint64_t hwnd) { RtWnd *w = rt_wnd(hwnd); return w ? (RtTabs *)w->ctl : NULL; }
static uint32_t rt_tab_style(RtTabs *t) { RtWnd *w = rt_wnd(t->b.hwnd); return w ? w->style : 0; }
static void rt_tab_free(void *v) {
    RtTabs *t = (RtTabs *)v;
    for (int i = 0; i < t->n; i++) { free(t->items[i].text); free(t->items[i].extra); }
    free(t->items);
    free(t);
}

/* Place the tabs. */
static void rt_tab_layout(RtTabs *t) {
    RtRect c = rt_cc_client(t->b.hwnd);
    uint32_t st = rt_tab_style(t);
    uint64_t font = rt_cc_font(t->b.hwnd);
    RtImageList *il = rt_il(t->himl);
    int fh = rt_cc_font_height(font);
    t->item_h = t->fixed_h > 0 ? t->fixed_h : RT_MAX(fh, il ? il->cy : 0) + 2 * t->pad_y + 2;
    int x = 2, row = 0;
    for (int i = 0; i < t->n; i++) {
        int w;
        if ((st & RT_TCS_FIXEDWIDTH) && t->fixed_w > 0) w = t->fixed_w;
        else {
            w = rt_cc_font_width(font, t->items[i].text, -1) + 2 * t->pad_x;
            if (il && t->items[i].image >= 0) w += il->cx + t->pad_x;
        }
        if (t->min_w > 0 && w < t->min_w) w = t->min_w;
        if ((st & RT_TCS_MULTILINE) && x > 2 && x + w > c.r - 2) { x = 2; row++; }
        t->items[i].row = row;
        t->items[i].rect = rt_rect(x, 0, x + w, t->item_h);
        x += w + ((st & RT_TCS_BUTTONS) ? 3 : 0);
    }
    t->rows = t->n ? row + 1 : 0;
    /* row 0 is the one next to the display area */
    for (int i = 0; i < t->n; i++) {
        int r = t->items[i].row;
        if (st & RT_TCS_BOTTOM) { int y = c.b - 2 - (r + 1) * t->item_h; t->items[i].rect.t = y; t->items[i].rect.b = y + t->item_h; }
        else { int y = 2 + (t->rows - 1 - r) * t->item_h; t->items[i].rect.t = y; t->items[i].rect.b = y + t->item_h; }
    }
}
static int rt_tab_hit(RtTabs *t, int x, int y, uint32_t *flags) {
    rt_tab_layout(t);
    for (int i = 0; i < t->n; i++) {
        if (!rt_rect_has(t->items[i].rect, x, y)) continue;
        RtImageList *il = rt_il(t->himl);
        bool on_icon = il && t->items[i].image >= 0 && x < t->items[i].rect.l + t->pad_x + il->cx;
        if (flags) *flags = on_icon ? 2u /* TCHT_ONITEMICON */ : 4u /* TCHT_ONITEMLABEL */;
        return i;
    }
    if (flags) *flags = 1; /* TCHT_NOWHERE */
    return -1;
}
/* Change the selection as the user does, with notifications. */
static void rt_tab_user_select(RtTabs *t, int i) {
    if (i < 0 || i >= t->n || i == t->cur) return;
    uint64_t hwnd = t->b.hwnd;
    if (rt_cc_notify_simple(&t->b, RT_TCN_SELCHANGING)) return;
    if (!(t = rt_tab_get(hwnd)) || i >= t->n) return;
    t->cur = i;
    t->focus = i;
    rt_cc_invalidate(hwnd);
    rt_cc_notify_simple(&t->b, RT_TCN_SELCHANGE);
}
static RtRect rt_tab_display(RtTabs *t) {
    RtRect c = rt_cc_client(t->b.hwnd);
    int h = t->rows * t->item_h;
    if (rt_tab_style(t) & RT_TCS_BOTTOM) c.b -= h; else c.t += h;
    return c;
}
static void rt_tab_draw_item(RtTabs *t, uint64_t hdc, int i, bool selected) {
    RtTabItem *it = &t->items[i];
    uint32_t st = rt_tab_style(t);
    RtRect r = it->rect;
    if (selected && !(st & RT_TCS_BUTTONS)) { r.l -= 2; r.r += 2; if (st & RT_TCS_BOTTOM) r.b += 2; else r.t -= 2; }
    if (st & RT_TCS_BUTTONS) {
        bool down = selected || (it->state & 1u); /* TCIS_BUTTONPRESSED */
        if (!(st & RT_TCS_FLATBUTTONS) || down) rt_cc_button_face(hdc, r, down);
        else rt_cc_fill_sys(hdc, r, RT_COLOR_BTNFACE);
    } else {
        uint32_t hi = rt_sys_color(RT_COLOR_BTNHIGHLIGHT), sh = rt_sys_color(RT_COLOR_BTNSHADOW), dk = rt_sys_color(RT_COLOR_3DDKSHADOW);
        bool bottom = (st & RT_TCS_BOTTOM) != 0;
        RtRect body = selected ? (bottom ? rt_rect(r.l, r.t - 2, r.r, r.b) : rt_rect(r.l, r.t, r.r, r.b + 2)) : r;
        rt_cc_fill_sys(hdc, body, RT_COLOR_BTNFACE);
        if (!bottom) {
            rt_cc_vline(hdc, r.l, r.t + 2, body.b, hi);
            rt_cc_hline(hdc, r.l + 2, r.r - 2, r.t, hi);
            rt_cc_fill(hdc, rt_rect(r.l + 1, r.t + 1, r.l + 2, r.t + 2), hi);
            rt_cc_vline(hdc, r.r - 2, r.t + 2, body.b, sh);
            rt_cc_vline(hdc, r.r - 1, r.t + 2, body.b, dk);
            rt_cc_fill(hdc, rt_rect(r.r - 2, r.t + 1, r.r - 1, r.t + 2), dk);
        } else {
            rt_cc_vline(hdc, r.l, body.t, r.b - 2, hi);
            rt_cc_hline(hdc, r.l + 2, r.r - 2, r.b - 1, dk);
            rt_cc_hline(hdc, r.l + 2, r.r - 2, r.b - 2, sh);
            rt_cc_vline(hdc, r.r - 2, body.t, r.b - 2, sh);
            rt_cc_vline(hdc, r.r - 1, body.t, r.b - 2, dk);
        }
    }
    if (it->state & 2u) rt_cc_fill_sys(hdc, rt_rect(r.l + 2, r.t + 2, r.r - 2, r.b - 1), RT_COLOR_HIGHLIGHT); /* TCIS_HIGHLIGHTED */
    if (st & RT_TCS_OWNERDRAWFIXED) {
        uint8_t dis[64];
        memset(dis, 0, sizeof(dis));
        rt_cc_set32(dis, 0, 101); /* ODT_TAB */
        rt_cc_set32(dis, 4, (uint32_t)rt_cc_id(t->b.hwnd));
        rt_cc_set32(dis, 8, (uint32_t)i);
        rt_cc_set32(dis, 12, 1);  /* ODA_DRAWENTIRE */
        rt_cc_set32(dis, 16, selected ? 1u : 0u); /* ODS_SELECTED */
        rt_cc_set64(dis, 24, t->b.hwnd);
        rt_cc_set64(dis, 32, hdc);
        rt_rect_write(dis + 40, rt_rect(r.l + 2, r.t + 2, r.r - 2, r.b - 1));
        uint64_t data = 0;
        if (it->extra) memcpy(&data, it->extra, (size_t)RT_MIN(t->extra, 8));
        rt_cc_set64(dis, 56, data);
        rt_msg_send(t->b.notify, WM_DRAWITEM, rt_cc_id(t->b.hwnd), (uint64_t)(uintptr_t)dis, true);
        return;
    }
    RtImageList *il = rt_il(t->himl);
    int x = r.l + t->pad_x;
    if (il && it->image >= 0) {
        rt_il_draw(t->himl, it->image, hdc, x, (r.t + r.b - il->cy) / 2, 0, 0, RT_CLR_NONE, RT_CLR_DEFAULT, RT_ILD_TRANSPARENT);
        x += il->cx + t->pad_x;
    }
    RtWnd *w = rt_wnd(t->b.hwnd);
    bool enabled = w && !(w->style & WS_DISABLED);
    uint32_t fmt = RT_DT_SINGLELINE | RT_DT_VCENTER | ((il && it->image >= 0) ? 0 : RT_DT_CENTER);
    RtRect tr = rt_rect((il && it->image >= 0) ? x : r.l, r.t, r.r, r.b);
    rt_cc_text(hdc, it->text, -1, tr, fmt, rt_sys_color(enabled ? RT_COLOR_BTNTEXT : RT_COLOR_GRAYTEXT));
    if (selected && t->focused && !(st & RT_TCS_FOCUSNEVER)) rt_cc_focus_rect(hdc, rt_rect(r.l + 3, r.t + 3, r.r - 3, r.b - 2));
}
static void rt_tab_paint(RtTabs *t, uint64_t hdc) {
    rt_tab_layout(t);
    RtRect c = rt_cc_client(t->b.hwnd);
    uint32_t st = rt_tab_style(t);
    rt_cc_fill_sys(hdc, c, RT_COLOR_BTNFACE);
    if (!(st & RT_TCS_BUTTONS)) {
        RtRect d = rt_tab_display(t);
        rt_draw_edge(hdc, &d, 0x5u /* EDGE_RAISED */, 0xFu | 0x1000u /* BF_RECT | BF_SOFT */);
    }
    for (int i = 0; i < t->n; i++) if (i != t->cur) rt_tab_draw_item(t, hdc, i, false);
    if (t->cur >= 0 && t->cur < t->n) rt_tab_draw_item(t, hdc, t->cur, true);
}

/* TCITEM: mask 0, dwState 4, dwStateMask 8, pszText 16, cchTextMax 24, iImage 28, then the
   item's extra bytes (lParam, 8 bytes, by default) at 32. */
static void rt_tab_apply(RtTabs *t, RtTabItem *it, const uint8_t *ti, bool wide) {
    uint32_t mask = rt_cc_u32(ti, 0);
    if (mask & RT_TCIF_TEXT) { free(it->text); it->text = rt_cc_str(rt_cc_u64(ti, 16), wide); }
    if (mask & RT_TCIF_IMAGE) it->image = rt_cc_i32(ti, 28);
    if (mask & RT_TCIF_PARAM) memcpy(it->extra, ti + 32, (size_t)t->extra);
    if (mask & RT_TCIF_STATE) { uint32_t sm = rt_cc_u32(ti, 8); it->state = (it->state & ~sm) | (rt_cc_u32(ti, 4) & sm); }
}

RT_BUILTIN_WNDPROC(rt_tab_proc)
static uint64_t rt_tab_proc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) return 0;
    RtTabs *t = (RtTabs *)w->ctl;
    if (msg == WM_NCCREATE) {
        t = (RtTabs *)rt_gui_xalloc(sizeof(RtTabs));
        t->b.hwnd = hwnd;
        t->cur = t->focus = -1;
        t->extra = 8;
        t->pad_x = 6; t->pad_y = 3; t->min_w = -1;
        w->ctl = t;
        w->ctl_free = rt_tab_free;
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    }
    if (!t) return rt_def_window_proc(hwnd, msg, wp, lp, true);
    uint64_t res;
    if (rt_cc_base_msg(&t->b, msg, wp, lp, &res)) return res;
    bool wide = true;
    switch (msg) {
    case WM_CREATE: rt_cc_base_init(&t->b, hwnd, lp); rt_tab_layout(t); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: case WM_STYLECHANGED: rt_tab_layout(t); rt_cc_invalidate(hwnd); return 0;
    case WM_PAINT: case WM_PRINTCLIENT: {
        RtCcPaint p;
        if (rt_cc_paint_begin(hwnd, msg, wp, &p)) { rt_tab_paint(t, p.hdc); rt_cc_paint_end(hwnd, &p); }
        return 0;
    }
    case WM_GETDLGCODE: return RT_DLGC_WANTARROWS | RT_DLGC_WANTCHARS;
    case WM_SETFOCUS: t->focused = true; rt_cc_invalidate(hwnd); return 0;
    case WM_KILLFOCUS: t->focused = false; rt_cc_invalidate(hwnd); return 0;
    case WM_LBUTTONDOWN: {
        int i = rt_tab_hit(t, RT_GET_X_LPARAM(lp), RT_GET_Y_LPARAM(lp), NULL);
        if (!(w->style & RT_TCS_FOCUSNEVER)) rt_wnd_set_focus(hwnd);
        if ((t = rt_tab_get(hwnd)) && i >= 0) rt_tab_user_select(t, i);
        return 0;
    }
    case WM_LBUTTONUP: rt_cc_notify_simple(&t->b, RT_NM_CLICK); return 0;
    case WM_RBUTTONUP: rt_cc_notify_simple(&t->b, RT_NM_RCLICK); return 0;
    case WM_KEYDOWN: {
        /* NMTCKEYDOWN: hdr, wVKey 24, flags 28 */
        uint8_t nm[32];
        memset(nm, 0, sizeof(nm));
        rt_cc_set16(nm, 24, (uint16_t)wp);
        rt_cc_set32(nm, 28, (uint32_t)(lp >> 16));
        rt_cc_notify(&t->b, RT_TCN_KEYDOWN, nm);
        if (!(t = rt_tab_get(hwnd))) return 0;
        int i = t->cur;
        if (wp == RT_VK_LEFT || wp == RT_VK_UP) i--;
        else if (wp == RT_VK_RIGHT || wp == RT_VK_DOWN) i++;
        else if (wp == RT_VK_HOME) i = 0;
        else if (wp == RT_VK_END) i = t->n - 1;
        else return 0;
        rt_tab_user_select(t, i);
        return 0;
    }
    case 0x1302u: return t->himl; /* TCM_GETIMAGELIST */
    case 0x1303u: { uint64_t o = t->himl; t->himl = lp; rt_tab_layout(t); rt_cc_invalidate(hwnd); return o; } /* TCM_SETIMAGELIST */
    case 0x1304u: return (uint64_t)t->n; /* TCM_GETITEMCOUNT */
    case 0x1305u: wide = false; /* fall through: TCM_GETITEMA */
    case 0x133Cu: { /* TCM_GETITEMW */
        uint8_t *ti = (uint8_t *)(uintptr_t)lp;
        int i = (int)wp;
        if (!ti || i < 0 || i >= t->n) return 0;
        RtTabItem *it = &t->items[i];
        uint32_t mask = rt_cc_u32(ti, 0);
        if (mask & RT_TCIF_TEXT) rt_cc_copy_out(rt_cc_u64(ti, 16), rt_cc_i32(ti, 24), it->text, wide);
        if (mask & RT_TCIF_IMAGE) rt_cc_set32(ti, 28, (uint32_t)it->image);
        if (mask & RT_TCIF_PARAM) memcpy(ti + 32, it->extra, (size_t)t->extra);
        if (mask & RT_TCIF_STATE) rt_cc_set32(ti, 4, it->state & rt_cc_u32(ti, 8));
        return 1;
    }
    case 0x1306u: wide = false; /* fall through: TCM_SETITEMA */
    case 0x133Du: { /* TCM_SETITEMW */
        int i = (int)wp;
        if (!lp || i < 0 || i >= t->n) return 0;
        rt_tab_apply(t, &t->items[i], (const uint8_t *)(uintptr_t)lp, wide);
        rt_tab_layout(t);
        rt_cc_invalidate(hwnd);
        return 1;
    }
    case 0x1307u: wide = false; /* fall through: TCM_INSERTITEMA */
    case 0x133Eu: { /* TCM_INSERTITEMW */
        int i = (int)wp;
        if (!lp || i < 0) return (uint64_t)-1;
        if (i > t->n) i = t->n;
        if (t->n == t->cap) {
            t->cap = t->cap ? t->cap * 2 : 8;
            t->items = (RtTabItem *)realloc(t->items, sizeof(RtTabItem) * (size_t)t->cap);
            if (!t->items) rt_trap("out of memory in a tab control");
        }
        memmove(&t->items[i + 1], &t->items[i], sizeof(RtTabItem) * (size_t)(t->n - i));
        RtTabItem *it = &t->items[i];
        memset(it, 0, sizeof(*it));
        it->image = -1;
        it->extra = (uint8_t *)rt_gui_xalloc((size_t)RT_MAX(t->extra, 1));
        it->text = rt_gui_wdup((const uint16_t *)u"", 0);
        rt_tab_apply(t, it, (const uint8_t *)(uintptr_t)lp, wide);
        t->n++;
        if (t->n == 1) t->cur = t->focus = 0; /* the first tab is selected */
        else { if (i <= t->cur) t->cur++; if (i <= t->focus) t->focus++; }
        rt_tab_layout(t);
        rt_cc_invalidate(hwnd);
        return (uint64_t)i;
    }
    case 0x1308u: { /* TCM_DELETEITEM */
        int i = (int)wp;
        if (i < 0 || i >= t->n) return 0;
        free(t->items[i].text); free(t->items[i].extra);
        memmove(&t->items[i], &t->items[i + 1], sizeof(RtTabItem) * (size_t)(t->n - i - 1));
        t->n--;
        if (t->cur == i) t->cur = -1; else if (t->cur > i) t->cur--;
        if (t->focus == i) t->focus = -1; else if (t->focus > i) t->focus--;
        rt_tab_layout(t);
        rt_cc_invalidate(hwnd);
        return 1;
    }
    case 0x1309u: /* TCM_DELETEALLITEMS */
        for (int i = 0; i < t->n; i++) { free(t->items[i].text); free(t->items[i].extra); }
        t->n = 0; t->cur = t->focus = -1;
        rt_tab_layout(t);
        rt_cc_invalidate(hwnd);
        return 1;
    case 0x130Au: { /* TCM_GETITEMRECT */
        int i = (int)wp;
        if (!lp || i < 0 || i >= t->n) return 0;
        rt_tab_layout(t);
        rt_rect_write((void *)(uintptr_t)lp, t->items[i].rect);
        return 1;
    }
    case 0x130Bu: return (uint64_t)(int64_t)t->cur; /* TCM_GETCURSEL */
    case 0x130Cu: { /* TCM_SETCURSEL: no notifications */
        int i = (int)wp, old = t->cur;
        if (i < 0 || i >= t->n) return (uint64_t)-1;
        t->cur = t->focus = i;
        rt_cc_invalidate(hwnd);
        return (uint64_t)(int64_t)old;
    }
    case 0x130Du: { /* TCM_HITTEST: TCHITTESTINFO { pt 0, flags 8 } */
        uint8_t *ht = (uint8_t *)(uintptr_t)lp;
        if (!ht) return (uint64_t)-1;
        uint32_t f;
        int i = rt_tab_hit(t, rt_cc_i32(ht, 0), rt_cc_i32(ht, 4), &f);
        rt_cc_set32(ht, 8, f);
        return (uint64_t)(int64_t)i;
    }
    case 0x130Eu: /* TCM_SETITEMEXTRA: only before the first item */
        if (t->n || (int)wp < 0) return 0;
        t->extra = (int)wp;
        return 1;
    case 0x1328u: { /* TCM_ADJUSTRECT(fLarger, rect) */
        if (!lp) return 0;
        rt_tab_layout(t);
        RtRect r = rt_rect_read((const void *)(uintptr_t)lp);
        int h = t->rows * t->item_h;
        bool bottom = (w->style & RT_TCS_BOTTOM) != 0;
        if (wp) { if (bottom) r.b += h; else r.t -= h; r.l -= 4; r.t -= 4; r.r += 4; r.b += 4; }
        else { if (bottom) r.b -= h; else r.t += h; r.l += 4; r.t += 4; r.r -= 4; r.b -= 4; }
        rt_rect_write((void *)(uintptr_t)lp, r);
        return 0;
    }
    case 0x1329u: { /* TCM_SETITEMSIZE(0, MAKELPARAM(cx, cy)) */
        uint64_t old = RT_MAKELONG(t->fixed_w, t->item_h);
        t->fixed_w = RT_LOWORD(lp);
        if (RT_HIWORD(lp)) t->fixed_h = RT_HIWORD(lp);
        rt_tab_layout(t);
        rt_cc_invalidate(hwnd);
        return old;
    }
    case 0x132Au: { /* TCM_REMOVEIMAGE: tabs using later images shift down */
        int k = (int)wp;
        if (!rt_il_remove(t->himl, k)) return 0;
        for (int i = 0; i < t->n; i++) { if (t->items[i].image == k) t->items[i].image = -1; else if (t->items[i].image > k) t->items[i].image--; }
        rt_cc_invalidate(hwnd);
        return 0;
    }
    case 0x132Bu: t->pad_x = RT_LOWORD(lp); t->pad_y = RT_HIWORD(lp); rt_tab_layout(t); rt_cc_invalidate(hwnd); return 0; /* TCM_SETPADDING */
    case 0x132Cu: rt_tab_layout(t); return (uint64_t)t->rows; /* TCM_GETROWCOUNT */
    case 0x132Du: return t->tooltips; /* TCM_GETTOOLTIPS */
    case 0x132Eu: t->tooltips = wp; return 0; /* TCM_SETTOOLTIPS */
    case 0x132Fu: return (uint64_t)(int64_t)t->focus; /* TCM_GETCURFOCUS */
    case 0x1330u: { /* TCM_SETCURFOCUS: without TCS_BUTTONS it selects, with notifications */
        int i = (int)wp;
        if (i < -1 || i >= t->n) return 0;
        if (w->style & RT_TCS_BUTTONS) { t->focus = i; rt_cc_notify_simple(&t->b, RT_TCN_FOCUSCHANGE); }
        else rt_tab_user_select(t, i);
        rt_cc_invalidate(hwnd);
        return 0;
    }
    case 0x1331u: { int o = t->min_w; t->min_w = (int)lp; rt_tab_layout(t); rt_cc_invalidate(hwnd); return (uint64_t)(int64_t)o; } /* TCM_SETMINTABWIDTH */
    case 0x1332u: /* TCM_DESELECTALL(fExcludeFocus) */
        for (int i = 0; i < t->n; i++) if (!(wp && i == t->focus)) t->items[i].state &= ~1u;
        rt_cc_invalidate(hwnd);
        return 0;
    case 0x1333u: { /* TCM_HIGHLIGHTITEM(index, fHighlight) */
        int i = (int)wp;
        if (i < 0 || i >= t->n) return 0;
        if (RT_LOWORD(lp)) t->items[i].state |= 2u; else t->items[i].state &= ~2u;
        rt_cc_invalidate(hwnd);
        return 1;
    }
    case 0x1334u: { uint32_t o = t->ex_style; t->ex_style = wp ? ((t->ex_style & ~(uint32_t)wp) | ((uint32_t)lp & (uint32_t)wp)) : (uint32_t)lp; return o; } /* TCM_SETEXTENDEDSTYLE */
    case 0x1335u: return t->ex_style; /* TCM_GETEXTENDEDSTYLE */
    default: return rt_def_window_proc(hwnd, msg, wp, lp, true);
    }
}

static void rt_cc_register_tips(void) {
    rt_cc_register((const uint16_t *)u"tooltips_class32", rt_tt_proc, rt_tt_proc_entry, CS_DBLCLKS | CS_SAVEBITS, 0);
    rt_cc_register((const uint16_t *)u"SysTabControl32", rt_tab_proc, rt_tab_proc_entry, CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW, 0);
}
