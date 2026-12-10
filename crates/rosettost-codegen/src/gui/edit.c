/* ============================ EDIT ============================
   Single-line and multiline edit controls. The text is UTF-16 with CR LF line breaks, as an
   app reads it back with WM_GETTEXT. A multiline control without ES_AUTOHSCROLL wraps words at
   its formatting rectangle. Selections, the caret, the clipboard, one level of undo and the
   EM_* messages and EN_* notifications follow the classic (pre-comctl v6) edit control. */

#define ES_LEFT 0x0u
#define ES_CENTER 0x1u
#define ES_RIGHT 0x2u
#define ES_MULTILINE 0x4u
#define ES_UPPERCASE 0x8u
#define ES_LOWERCASE 0x10u
#define ES_PASSWORD 0x20u
#define ES_AUTOVSCROLL 0x40u
#define ES_AUTOHSCROLL 0x80u
#define ES_NOHIDESEL 0x100u
#define ES_OEMCONVERT 0x400u
#define ES_READONLY 0x800u
#define ES_WANTRETURN 0x1000u
#define ES_NUMBER 0x2000u
#define EN_SETFOCUS 0x0100
#define EN_KILLFOCUS 0x0200
#define EN_CHANGE 0x0300
#define EN_UPDATE 0x0400
#define EN_ERRSPACE 0x0500
#define EN_MAXTEXT 0x0501
#define EN_HSCROLL 0x0601
#define EN_VSCROLL 0x0602

typedef struct { int start, len; } RtEditLine; /* len without the line break */

typedef struct {
    uint16_t *text; int len, cap;
    int anchor, caret;            /* selection: anchor .. caret */
    int limit;
    uint16_t pw_char;
    bool modified, readonly_unused;
    int first_line;               /* multiline: top visible line */
    int x_off;                    /* horizontal scroll in pixels */
    RtEditLine *lines; int nlines, lcap;
    bool lines_dirty;
    int margin_l, margin_r;
    RtRect fmt;                   /* formatting rectangle, client coordinates */
    bool fmt_set;
    uint16_t *undo; int undo_len, undo_anchor, undo_caret; bool can_undo;
    bool tracking;
    int tabs[32]; int ntabs;
    bool has_focus;
    int line_h, ave_w;
    uint16_t *cue;
    uint64_t word_break_proc;
} RtEdit;

static bool rt_edit_multi(RtWnd *w) { return (w->style & ES_MULTILINE) != 0; }

static void rt_edit_metrics(RtWnd *w, RtEdit *e) {
    uint64_t hdc = rt_wnd_get_dc(w->hwnd, false, NULL, false);
    if (!hdc) { e->line_h = 16; e->ave_w = 7; return; }
    rt_gdi_select(hdc, rt_ctl_font(w));
    e->line_h = rt_hdc_font_height(hdc);
    uint8_t tm[60]; rt_gdi_text_metrics(hdc, tm, true);
    int32_t ave; memcpy(&ave, tm + 20, 4);
    e->ave_w = ave > 0 ? ave : 7;
    rt_wnd_release_dc(w->hwnd, hdc);
}
static RtRect rt_edit_fmt(RtWnd *w, RtEdit *e) {
    if (e->fmt_set) return e->fmt;
    RtRect c = rt_rect(0, 0, w->cr.r - w->cr.l, w->cr.b - w->cr.t);
    int top = 0;
    if (!rt_edit_multi(w) && !(w->exstyle & WS_EX_CLIENTEDGE) && (w->style & WS_BORDER) == 0) top = 0;
    if (!rt_edit_multi(w)) {
        /* single line: vertically the line at the top, as Windows does */
        top = (w->style & WS_BORDER) ? 1 : 0;
    }
    return rt_rect(c.l + e->margin_l, c.t + top, c.r - e->margin_r, c.b);
}

/* Character widths with the control's font (password characters when ES_PASSWORD). */
static uint64_t rt_edit_dc(RtWnd *w) {
    uint64_t hdc = rt_wnd_get_dc(w->hwnd, false, NULL, false);
    if (hdc) rt_gdi_select(hdc, rt_ctl_font(w));
    return hdc;
}
static int rt_edit_text_w(RtWnd *w, RtEdit *e, uint64_t hdc, int start, int n) {
    if (n <= 0) return 0;
    if (w->style & ES_PASSWORD) {
        uint16_t pc = e->pw_char ? e->pw_char : '*';
        return n * rt_hdc_text_width(hdc, &pc, 1);
    }
    /* expand tabs for multiline controls */
    if (rt_edit_multi(w)) {
        int x = 0, seg = start;
        int tab = (e->ntabs ? e->tabs[0] : 32) * e->ave_w / 4;
        if (tab <= 0) tab = 8 * e->ave_w;
        for (int i = start; i < start + n; i++) {
            if (e->text[i] == '\t') {
                x += rt_hdc_text_width(hdc, e->text + seg, i - seg);
                x = (x / tab + 1) * tab;
                seg = i + 1;
            }
        }
        return x + rt_hdc_text_width(hdc, e->text + seg, start + n - seg);
    }
    return rt_hdc_text_width(hdc, e->text + start, n);
}

/* Break the text into lines (hard breaks, and word wrap for multiline without ES_AUTOHSCROLL). */
static void rt_edit_layout(RtWnd *w, RtEdit *e) {
    if (!e->lines_dirty) return;
    e->nlines = 0;
    bool wrap = rt_edit_multi(w) && !(w->style & ES_AUTOHSCROLL);
    RtRect f = rt_edit_fmt(w, e);
    int width = f.r - f.l;
    uint64_t hdc = wrap ? rt_edit_dc(w) : 0;
    int pos = 0;
    for (;;) {
        int end = pos;
        if (rt_edit_multi(w)) while (end < e->len && !(e->text[end] == '\r' || e->text[end] == '\n')) end++;
        else end = e->len;
        int ls = pos;
        do {
            int le = end;
            if (wrap && hdc && width > 0) {
                /* the longest prefix that fits, broken after a space */
                int k = ls, last_space = -1;
                while (k < end) {
                    if (rt_edit_text_w(w, e, hdc, ls, k - ls + 1) > width && k > ls) break;
                    if (e->text[k] == ' ' || e->text[k] == '\t') last_space = k;
                    k++;
                }
                le = k;
                if (k < end && last_space >= ls) le = last_space + 1;
            }
            if (e->nlines == e->lcap) { e->lcap = e->lcap ? e->lcap * 2 : 16; e->lines = (RtEditLine *)realloc(e->lines, sizeof(RtEditLine) * (size_t)e->lcap); }
            e->lines[e->nlines].start = ls; e->lines[e->nlines].len = le - ls;
            e->nlines++;
            ls = le;
        } while (ls < end);
        if (end >= e->len) break;
        /* skip the line break (CR LF, CR, LF; a soft "CR CR LF" counts as one break) */
        if (e->text[end] == '\r' && end + 1 < e->len && e->text[end + 1] == '\n') end += 2;
        else if (e->text[end] == '\r' && end + 2 < e->len && e->text[end + 1] == '\r' && e->text[end + 2] == '\n') end += 3;
        else end += 1;
        pos = end;
        if (pos >= e->len) {
            if (e->nlines == e->lcap) { e->lcap = e->lcap ? e->lcap * 2 : 16; e->lines = (RtEditLine *)realloc(e->lines, sizeof(RtEditLine) * (size_t)e->lcap); }
            e->lines[e->nlines].start = pos; e->lines[e->nlines].len = 0; e->nlines++;
            break;
        }
    }
    if (hdc) rt_wnd_release_dc(w->hwnd, hdc);
    if (!e->nlines) { e->lines = e->lines ? e->lines : (RtEditLine *)rt_gui_xalloc(sizeof(RtEditLine) * 4); e->lcap = e->lcap ? e->lcap : 4; e->lines[0].start = 0; e->lines[0].len = 0; e->nlines = 1; }
    e->lines_dirty = false;
}
static int rt_edit_line_of(RtEdit *e, int ch) {
    for (int i = e->nlines - 1; i >= 0; i--) if (ch >= e->lines[i].start) return i;
    return 0;
}
static int rt_edit_visible_lines(RtWnd *w, RtEdit *e) {
    RtRect f = rt_edit_fmt(w, e);
    return RT_MAX(1, (f.b - f.t) / RT_MAX(1, e->line_h));
}

/* Pixel position of character `ch` (client coordinates). */
static void rt_edit_pos(RtWnd *w, RtEdit *e, uint64_t hdc, int ch, int *x, int *y) {
    rt_edit_layout(w, e);
    RtRect f = rt_edit_fmt(w, e);
    int li = rt_edit_line_of(e, ch);
    RtEditLine *l = &e->lines[li];
    int col = RT_MIN(ch - l->start, l->len);
    int lw = rt_edit_text_w(w, e, hdc, l->start, l->len);
    int base = f.l;
    uint32_t align = w->style & 3u;
    if (align == ES_CENTER) base = f.l + (f.r - f.l - lw) / 2;
    else if (align == ES_RIGHT) base = f.r - lw - 1;
    *x = base + rt_edit_text_w(w, e, hdc, l->start, col) - e->x_off;
    *y = f.t + (li - e->first_line) * e->line_h;
}
/* The character nearest client point (x, y). */
static int rt_edit_hit(RtWnd *w, RtEdit *e, uint64_t hdc, int x, int y) {
    rt_edit_layout(w, e);
    RtRect f = rt_edit_fmt(w, e);
    int li = rt_edit_multi(w) ? e->first_line + (y - f.t) / RT_MAX(1, e->line_h) : 0;
    if (y < f.t && rt_edit_multi(w)) li = e->first_line - 1;
    li = RT_MAX(0, RT_MIN(li, e->nlines - 1));
    RtEditLine *l = &e->lines[li];
    int lw = rt_edit_text_w(w, e, hdc, l->start, l->len);
    int base = f.l;
    uint32_t align = w->style & 3u;
    if (align == ES_CENTER) base = f.l + (f.r - f.l - lw) / 2;
    else if (align == ES_RIGHT) base = f.r - lw - 1;
    int px = x + e->x_off - base;
    int best = 0, prev = 0;
    for (int k = 1; k <= l->len; k++) {
        int cw = rt_edit_text_w(w, e, hdc, l->start, k);
        if (px < (prev + cw) / 2) break;
        best = k;
        prev = cw;
    }
    return l->start + best;
}

static void rt_edit_update_scrollbars(RtWnd *w, RtEdit *e) {
    if (!rt_edit_multi(w)) return;
    if (w->style & WS_VSCROLL) {
        uint8_t si[28] = { 0 }; uint32_t m = SIF_RANGE | SIF_PAGE | SIF_POS;
        int32_t mn = 0, mx = e->nlines - 1, pos = e->first_line; uint32_t page = (uint32_t)rt_edit_visible_lines(w, e);
        memcpy(si + 4, &m, 4); memcpy(si + 8, &mn, 4); memcpy(si + 12, &mx, 4); memcpy(si + 16, &page, 4); memcpy(si + 20, &pos, 4);
        RtScroll *s = &w->sb[SB_VERT];
        s->min = mn; s->max = mx; s->page = (int)page; s->pos = pos;
        if (s->page > s->max - s->min + 1) s->page = s->max - s->min + 1;
        s->disabled = s->max - s->min + 1 <= s->page;
        rt_wnd_redraw_frame(w);
    }
}

/* Keep the caret visible: adjust first_line and x_off. */
static void rt_edit_scroll_caret(RtWnd *w, RtEdit *e) {
    uint64_t hdc = rt_edit_dc(w);
    if (!hdc) return;
    rt_edit_layout(w, e);
    RtRect f = rt_edit_fmt(w, e);
    int li = rt_edit_line_of(e, e->caret);
    int vis = rt_edit_visible_lines(w, e);
    int old_first = e->first_line, old_x = e->x_off;
    if (rt_edit_multi(w)) {
        if (li < e->first_line) e->first_line = li;
        if (li >= e->first_line + vis) e->first_line = li - vis + 1;
    }
    if (!rt_edit_multi(w) || (w->style & ES_AUTOHSCROLL)) {
        int x, y; rt_edit_pos(w, e, hdc, e->caret, &x, &y);
        int width = f.r - f.l;
        if (x < f.l) e->x_off -= (f.l - x) + width / 4;
        else if (x >= f.r) e->x_off += (x - f.r) + 1 + width / 4;
        if (e->x_off < 0) e->x_off = 0;
    }
    rt_wnd_release_dc(w->hwnd, hdc);
    if (e->first_line != old_first || e->x_off != old_x) {
        rt_wnd_invalidate(w, NULL, true, false);
        rt_edit_update_scrollbars(w, e);
        bool hs = e->x_off != old_x;
        if (e->first_line != old_first) {
            uint64_t hwnd = w->hwnd;
            rt_ctl_notify(w, EN_VSCROLL);
            if (!(w = rt_wnd(hwnd)) || w->ctl != e) return; /* the handler destroyed the edit */
        }
        if (hs) rt_ctl_notify(w, EN_HSCROLL);
    }
}
static void rt_edit_place_caret(RtWnd *w, RtEdit *e) {
    if (!e->has_focus || g_caret.hwnd != w->hwnd) return;
    uint64_t hdc = rt_edit_dc(w);
    if (!hdc) return;
    int x, y;
    rt_edit_pos(w, e, hdc, e->caret, &x, &y);
    rt_wnd_release_dc(w->hwnd, hdc);
    rt_caret_set_pos(x, y);
}

static void rt_edit_paint(RtWnd *w, RtEdit *e, uint64_t hdc) {
    rt_edit_layout(w, e);
    RtRect c = rt_rect(0, 0, w->cr.r - w->cr.l, w->cr.b - w->cr.t);
    bool ro = (w->style & ES_READONLY) || (w->style & WS_DISABLED);
    uint64_t br = rt_ctl_color(w, hdc, ro ? WM_CTLCOLORSTATIC : WM_CTLCOLOREDIT);
    rt_gdi_fill_rect(hdc, c, br);
    uint64_t of = rt_gdi_select(hdc, rt_ctl_font(w));
    if (w->style & WS_DISABLED) rt_hdc_text_color(hdc, rt_sys_color(17));
    RtRect f = rt_edit_fmt(w, e);
    int s0 = RT_MIN(e->anchor, e->caret), s1 = RT_MAX(e->anchor, e->caret);
    bool show_sel = s1 > s0 && (e->has_focus || (w->style & ES_NOHIDESEL));
    uint32_t tc = rt_hdc_text_color(hdc, 0); rt_hdc_text_color(hdc, tc);
    uint32_t bk = rt_hdc_bk_color(hdc, 0); rt_hdc_bk_color(hdc, bk);
    int vis = rt_edit_visible_lines(w, e) + 1;
    if (e->len == 0 && e->cue && !e->has_focus) {
        rt_hdc_text_color(hdc, rt_sys_color(17));
        rt_hdc_bk_mode(hdc, 1);
        RtRect r = f;
        rt_gdi_draw_text(hdc, e->cue, -1, &r, RT_DT_SINGLELINE | RT_DT_NOPREFIX, 0);
    }
    for (int li = e->first_line; li < e->nlines && li < e->first_line + vis; li++) {
        RtEditLine *l = &e->lines[li];
        int x, y;
        rt_edit_pos(w, e, hdc, l->start, &x, &y);
        if (y >= c.b) break;
        /* draw the line in up to three runs: before, inside and after the selection */
        int runs[4] = { l->start, RT_MAX(l->start, RT_MIN(s0, l->start + l->len)), RT_MAX(l->start, RT_MIN(s1, l->start + l->len)), l->start + l->len };
        for (int k = 0; k < 3; k++) {
            int a = runs[k], b = runs[k + 1];
            if (b <= a) continue;
            bool sel = show_sel && k == 1;
            int xa = x + rt_edit_text_w(w, e, hdc, l->start, a - l->start);
            int wa = rt_edit_text_w(w, e, hdc, a, b - a);
            RtRect rr = rt_rect(xa, y, xa + wa, y + e->line_h);
            rt_hdc_text_color(hdc, sel ? rt_sys_color(14) : tc);
            rt_hdc_bk_color(hdc, sel ? rt_sys_color(13) : bk);
            rt_hdc_bk_mode(hdc, sel ? 2 : 1);
            RtRect clipr = rt_rect_isect(rr, rt_rect(f.l, f.t, f.r, RT_MIN(f.b, c.b)));
            if (rt_rect_empty(clipr)) continue;
            if (w->style & ES_PASSWORD) {
                uint16_t pc = e->pw_char ? e->pw_char : '*';
                uint16_t *buf = (uint16_t *)rt_gui_xalloc(sizeof(uint16_t) * (size_t)(b - a));
                for (int i = 0; i < b - a; i++) buf[i] = pc;
                rt_gdi_ext_text_out(hdc, xa, y, (sel ? 2u : 0u) | 4u, &clipr, buf, b - a, NULL);
                free(buf);
            } else if (rt_edit_multi(w)) {
                /* tabs: draw segments between them */
                int seg = a, px = xa;
                for (int i = a; i <= b; i++) {
                    if (i == b || e->text[i] == '\t') {
                        if (i > seg) rt_gdi_ext_text_out(hdc, px, y, (sel ? 2u : 0u) | 4u, &clipr, e->text + seg, i - seg, NULL);
                        if (i < b) {
                            int nx = x + rt_edit_text_w(w, e, hdc, l->start, i + 1 - l->start);
                            if (sel) rt_hdc_fill_color(hdc, rt_rect_isect(rt_rect(x + rt_edit_text_w(w, e, hdc, l->start, i - l->start), y, nx, y + e->line_h), clipr), rt_sys_color(13));
                            px = nx;
                        }
                        seg = i + 1;
                    }
                }
            } else {
                rt_gdi_ext_text_out(hdc, xa, y, (sel ? 2u : 0u) | 4u, &clipr, e->text + a, b - a, NULL);
            }
        }
        if (show_sel && rt_edit_multi(w) && s0 <= l->start + l->len && s1 > l->start + l->len && li + 1 < e->nlines) {
            /* a selected line break shows as a little block */
            int xe = x + rt_edit_text_w(w, e, hdc, l->start, l->len);
            rt_hdc_fill_color(hdc, rt_rect_isect(rt_rect(xe, y, xe + e->ave_w / 2, y + e->line_h), f), rt_sys_color(13));
        }
    }
    rt_hdc_text_color(hdc, tc); rt_hdc_bk_color(hdc, bk);
    rt_gdi_select(hdc, of);
}

static void rt_edit_save_undo(RtEdit *e) {
    free(e->undo);
    e->undo = rt_gui_wdup(e->text, e->len);
    e->undo_len = e->len; e->undo_anchor = e->anchor; e->undo_caret = e->caret;
    e->can_undo = true;
}
static void rt_edit_grow(RtEdit *e, int need) {
    if (need + 1 <= e->cap) return;
    int cap = RT_MAX(need + 1, e->cap * 2);
    uint16_t *n = (uint16_t *)realloc(e->text, sizeof(uint16_t) * (size_t)cap);
    if (!n) rt_trap("out of memory in an edit control");
    e->text = n; e->cap = cap;
}
/* Replace the selection with `s` (n units). Returns false (EN_MAXTEXT) when over the limit. */
static bool rt_edit_replace(RtWnd *w, RtEdit *e, const uint16_t *s, int n, bool notify, bool undoable) {
    int s0 = RT_MIN(e->anchor, e->caret), s1 = RT_MAX(e->anchor, e->caret);
    uint16_t *ins = (uint16_t *)rt_gui_xalloc(sizeof(uint16_t) * (size_t)(n + 1));
    int k = 0;
    for (int i = 0; i < n; i++) {
        uint16_t ch = s[i];
        if (!rt_edit_multi(w) && (ch == '\r' || ch == '\n')) break; /* a single-line control keeps the first line */
        if (w->style & ES_UPPERCASE) ch = (uint16_t)towupper(ch);
        else if (w->style & ES_LOWERCASE) ch = (uint16_t)towlower(ch);
        ins[k++] = ch;
    }
    int room = e->limit - (e->len - (s1 - s0));
    bool over = false;
    if (k > room) { k = RT_MAX(room, 0); over = true; }
    if (undoable) rt_edit_save_undo(e);
    rt_edit_grow(e, e->len - (s1 - s0) + k);
    memmove(e->text + s0 + k, e->text + s1, sizeof(uint16_t) * (size_t)(e->len - s1));
    memcpy(e->text + s0, ins, sizeof(uint16_t) * (size_t)k);
    e->len = e->len - (s1 - s0) + k;
    e->text[e->len] = 0;
    e->anchor = e->caret = s0 + k;
    e->lines_dirty = true;
    e->modified = true;
    free(ins);
    if (notify) rt_ctl_notify(w, EN_UPDATE);
    rt_wnd_invalidate(w, NULL, true, false);
    rt_edit_layout(w, e);
    rt_edit_update_scrollbars(w, e);
    rt_edit_scroll_caret(w, e);
    rt_edit_place_caret(w, e);
    if (notify) rt_ctl_notify(w, EN_CHANGE);
    if (over) rt_ctl_notify(w, EN_MAXTEXT);
    return !over;
}
static void rt_edit_set_text(RtWnd *w, RtEdit *e, const uint16_t *s) {
    int n = s ? (int)rt_wcslen16(s) : 0;
    e->anchor = 0; e->caret = e->len;
    int saved = e->limit; e->limit = 0x7FFFFFFF;
    rt_edit_replace(w, e, s ? s : (const uint16_t *)u"", n, false, false);
    e->limit = saved;
    e->anchor = e->caret = 0;
    e->first_line = 0; e->x_off = 0;
    e->modified = false; e->can_undo = false;
    rt_edit_update_scrollbars(w, e); /* replacing may have scrolled down; the bar follows the reset */
    rt_edit_scroll_caret(w, e);
    rt_edit_place_caret(w, e);
}
static void rt_edit_set_sel(RtWnd *w, RtEdit *e, int a, int c) {
    if (a < 0) { a = c = e->caret; }      /* -1: no selection, caret stays */
    if (a > e->len) a = e->len;
    if (c < 0 || c > e->len) c = e->len;
    if (a == e->anchor && c == e->caret) return;
    e->anchor = a; e->caret = c;
    rt_wnd_invalidate(w, NULL, false, false);
    rt_edit_place_caret(w, e);
}
static bool rt_edit_is_word(uint16_t c) { return iswalnum(c) || c == '_'; }
static int rt_edit_word_left(RtEdit *e, int p) {
    while (p > 0 && !rt_edit_is_word(e->text[p - 1])) p--;
    while (p > 0 && rt_edit_is_word(e->text[p - 1])) p--;
    return p;
}
static int rt_edit_word_right(RtEdit *e, int p) {
    while (p < e->len && rt_edit_is_word(e->text[p])) p++;
    while (p < e->len && !rt_edit_is_word(e->text[p])) p++;
    return p;
}
static void rt_edit_copy(RtWnd *w, RtEdit *e) {
    int s0 = RT_MIN(e->anchor, e->caret), s1 = RT_MAX(e->anchor, e->caret);
    if (s1 <= s0 || (w->style & ES_PASSWORD)) return;
    if (!rt_clip_open(w->hwnd)) return;
    rt_clip_empty();
    uint64_t h = rt_gui_global_alloc((size_t)(s1 - s0 + 1) * 2);
    uint16_t *p = (uint16_t *)rt_gui_global_lock(h, NULL);
    if (p) { memcpy(p, e->text + s0, sizeof(uint16_t) * (size_t)(s1 - s0)); p[s1 - s0] = 0; }
    rt_clip_set(13, h);
    rt_clip_close();
}
static void rt_edit_paste(RtWnd *w, RtEdit *e) {
    if (w->style & ES_READONLY) return;
    if (!rt_clip_open(w->hwnd)) return;
    uint64_t h = rt_clip_get(13);
    uint16_t *p = h ? (uint16_t *)rt_gui_global_lock(h, NULL) : NULL;
    if (p) {
        int n = (int)rt_wcslen16(p);
        if (w->style & ES_NUMBER) { bool digits = true; for (int i = 0; i < n; i++) if (p[i] < '0' || p[i] > '9') digits = false; if (!digits) { rt_clip_close(); rt_platform_beep(); return; } }
        uint16_t *cp = rt_gui_wdup(p, n);
        rt_clip_close();
        rt_edit_replace(w, e, cp, n, true, true);
        free(cp);
        return;
    }
    rt_clip_close();
}

static void rt_edit_move(RtWnd *w, RtEdit *e, int pos, bool extend) {
    pos = RT_MAX(0, RT_MIN(pos, e->len));
    rt_edit_set_sel(w, e, extend ? e->anchor : pos, pos);
    rt_edit_scroll_caret(w, e);
    rt_edit_place_caret(w, e);
}

static uint64_t rt_edit_key(RtWnd *w, RtEdit *e, uint32_t vk) {
    bool shift = (rt_key_state(0x10) & 0x8000) != 0, ctrl = (rt_key_state(0x11) & 0x8000) != 0;
    rt_edit_layout(w, e);
    int li = rt_edit_line_of(e, e->caret);
    RtEditLine *l = &e->lines[li];
    switch (vk) {
    case 0x25: /* VK_LEFT */
        if (!shift && e->anchor != e->caret) { rt_edit_move(w, e, RT_MIN(e->anchor, e->caret), false); break; }
        rt_edit_move(w, e, ctrl ? rt_edit_word_left(e, e->caret) : (e->caret > 0 && e->caret >= 2 && e->text[e->caret - 1] == '\n' && e->text[e->caret - 2] == '\r') ? e->caret - 2 : e->caret - 1, shift);
        break;
    case 0x27: /* VK_RIGHT */
        if (!shift && e->anchor != e->caret) { rt_edit_move(w, e, RT_MAX(e->anchor, e->caret), false); break; }
        rt_edit_move(w, e, ctrl ? rt_edit_word_right(e, e->caret) : (e->caret < e->len && e->text[e->caret] == '\r' && e->caret + 1 < e->len && e->text[e->caret + 1] == '\n') ? e->caret + 2 : e->caret + 1, shift);
        break;
    case 0x24: rt_edit_move(w, e, ctrl ? 0 : l->start, shift); break; /* VK_HOME */
    case 0x23: rt_edit_move(w, e, ctrl ? e->len : l->start + l->len, shift); break; /* VK_END */
    case 0x26: case 0x28: case 0x21: case 0x22: { /* up, down, page up, page down */
        if (!rt_edit_multi(w)) {
            if (vk == 0x26 || vk == 0x21) rt_edit_move(w, e, 0, shift); else rt_edit_move(w, e, e->len, shift);
            break;
        }
        uint64_t hdc = rt_edit_dc(w);
        int x, y; rt_edit_pos(w, e, hdc, e->caret, &x, &y);
        int step = (vk == 0x26 || vk == 0x28) ? 1 : RT_MAX(1, rt_edit_visible_lines(w, e) - 1);
        int nl = (vk == 0x26 || vk == 0x21) ? li - step : li + step;
        nl = RT_MAX(0, RT_MIN(nl, e->nlines - 1));
        if (vk == 0x21 || vk == 0x22) { e->first_line = RT_MAX(0, RT_MIN(e->first_line + ((vk == 0x21) ? -step : step), e->nlines - 1)); rt_wnd_invalidate(w, NULL, true, false); }
        RtRect f = rt_edit_fmt(w, e);
        int target = rt_edit_hit(w, e, hdc, x, f.t + (nl - e->first_line) * e->line_h + e->line_h / 2);
        if (hdc) rt_wnd_release_dc(w->hwnd, hdc);
        rt_edit_move(w, e, target, shift);
        break;
    }
    case 0x2E: /* VK_DELETE */
        if (w->style & ES_READONLY) break;
        if (shift && e->anchor != e->caret) { rt_edit_copy(w, e); rt_edit_replace(w, e, (const uint16_t *)u"", 0, true, true); break; }
        if (e->anchor == e->caret) {
            if (e->caret >= e->len) break;
            int n = (e->text[e->caret] == '\r' && e->caret + 1 < e->len && e->text[e->caret + 1] == '\n') ? 2 : 1;
            if (ctrl) n = rt_edit_word_right(e, e->caret) - e->caret;
            e->caret += n;
        }
        rt_edit_replace(w, e, (const uint16_t *)u"", 0, true, true);
        break;
    case 0x2D: /* VK_INSERT */
        if (ctrl) rt_edit_copy(w, e);
        else if (shift) rt_edit_paste(w, e);
        break;
    default: return 1;
    }
    return 0;
}

static void rt_edit_char(RtWnd *w, RtEdit *e, uint16_t ch) {
    bool ro = (w->style & ES_READONLY) != 0;
    switch (ch) {
    case 0x01: rt_edit_set_sel(w, e, 0, e->len); return;                 /* Ctrl+A */
    case 0x03: rt_edit_copy(w, e); return;                               /* Ctrl+C */
    case 0x16: if (!ro) rt_edit_paste(w, e); return;                     /* Ctrl+V */
    case 0x18: if (!ro) { rt_edit_copy(w, e); rt_edit_replace(w, e, (const uint16_t *)u"", 0, true, true); } return; /* Ctrl+X */
    case 0x1A: if (!ro && e->can_undo) rt_msg_send(w->hwnd, WM_UNDO, 0, 0, true); return; /* Ctrl+Z */
    case 0x08: /* backspace */
        if (ro) return;
        if (e->anchor == e->caret) {
            if (e->caret == 0) return;
            int n = (e->caret >= 2 && e->text[e->caret - 1] == '\n' && e->text[e->caret - 2] == '\r') ? 2 : 1;
            e->anchor = e->caret - n;
        }
        rt_edit_replace(w, e, (const uint16_t *)u"", 0, true, true);
        return;
    case 0x7F: /* Ctrl+Backspace: delete the word before the caret */
        if (ro) return;
        if (e->anchor == e->caret) e->anchor = rt_edit_word_left(e, e->caret);
        rt_edit_replace(w, e, (const uint16_t *)u"", 0, true, true);
        return;
    case '\r': case '\n':
        if (!rt_edit_multi(w) || ro) return;
        rt_edit_replace(w, e, (const uint16_t *)u"\r\n", 2, true, true);
        return;
    case 0x1B: return;
    case '\t':
        if (!rt_edit_multi(w) || ro) return;
        break;
    default:
        if (ch < 0x20 || ro) return;
        if ((w->style & ES_NUMBER) && (ch < '0' || ch > '9')) { rt_platform_beep(); return; }
        break;
    }
    rt_edit_replace(w, e, &ch, 1, true, true);
}

RT_BUILTIN_WNDPROC(rt_edit_proc)
static uint64_t rt_edit_proc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) return 0;
    RtEdit *e = (RtEdit *)w->ctl;
    if (!e && msg != WM_NCCREATE) return rt_def_window_proc(hwnd, msg, wp, lp, true);
    switch (msg) {
    case WM_NCCREATE: {
        e = (RtEdit *)rt_gui_xalloc(sizeof(RtEdit));
        e->cap = 16; e->text = (uint16_t *)rt_gui_xalloc(sizeof(uint16_t) * 16);
        e->limit = 0x7FFF; /* 32,767 until EM_SETLIMITTEXT, multiline or not */
        e->lines_dirty = true;
        e->margin_l = e->margin_r = (w->exstyle & WS_EX_CLIENTEDGE) || (w->style & WS_BORDER) ? 1 : 0;
        if (w->style & ES_PASSWORD) e->pw_char = '*';
        w->ctl = e;
        w->ctl_free = NULL;
        /* a single-line edit is drawn with a sunken border when created with WS_BORDER */
        if ((w->style & WS_BORDER) && !rt_edit_multi(w)) { w->style &= ~WS_BORDER; w->exstyle |= WS_EX_CLIENTEDGE; }
        uint64_t r = rt_def_window_proc(hwnd, msg, wp, lp, true);
        w = rt_wnd(hwnd);
        rt_edit_metrics(w, e);
        if (w->text && w->text[0]) rt_edit_set_text(w, e, w->text);
        return r;
    }
    case WM_NCDESTROY:
        free(e->text); free(e->lines); free(e->undo); free(e->cue); free(e);
        w->ctl = NULL;
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    case WM_SIZE: e->lines_dirty = true; rt_edit_layout(w, e); rt_edit_update_scrollbars(w, e); rt_edit_scroll_caret(w, e); rt_wnd_invalidate(w, NULL, true, false); return 0;
    case WM_PAINT: {
        uint8_t ps[72];
        uint64_t hdc = wp ? wp : rt_wnd_begin_paint(hwnd, ps);
        if (hdc) { rt_edit_paint(w, e, hdc); if (!wp) rt_wnd_end_paint(hwnd, ps); }
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_SETFONT: w->font = wp; rt_edit_metrics(w, e); e->lines_dirty = true; rt_edit_layout(w, e); if (lp) rt_wnd_invalidate(w, NULL, true, false); return 0;
    case WM_GETFONT: return w->font;
    case WM_SETTEXT: {
        rt_edit_set_text(w, e, (const uint16_t *)(uintptr_t)lp);
        free(w->text); w->text = rt_gui_wdup(e->text, e->len);
        if (!rt_edit_multi(w)) rt_ctl_notify(w, EN_CHANGE);
        return 1;
    }
    case WM_GETTEXT: return (uint64_t)rt_gui_copy_w((uint16_t *)(uintptr_t)lp, (int)wp, e->text);
    case WM_GETTEXTLENGTH: return (uint64_t)e->len;
    case WM_GETDLGCODE: {
        uint64_t code = DLGC_WANTCHARS | DLGC_HASSETSEL | DLGC_WANTARROWS;
        if (rt_edit_multi(w)) code |= DLGC_WANTALLKEYS;
        const uint8_t *m = (const uint8_t *)(uintptr_t)lp;
        if (m && rt_edit_multi(w)) {
            uint32_t mm; uint64_t mw; memcpy(&mm, m + 8, 4); memcpy(&mw, m + 16, 8);
            if (mm == WM_KEYDOWN && mw == 0x1B) code &= ~DLGC_WANTALLKEYS; /* Esc goes to the dialog */
            if (mm == WM_KEYDOWN && mw == 0x0D && !(w->style & ES_WANTRETURN)) code &= ~DLGC_WANTALLKEYS;
        }
        return code;
    }
    case WM_SETFOCUS: {
        e->has_focus = true;
        rt_caret_create(hwnd, 0, 1, e->line_h);
        rt_edit_place_caret(w, e);
        rt_caret_show(hwnd, true);
        rt_wnd_invalidate(w, NULL, false, false);
        rt_ctl_notify(w, EN_SETFOCUS);
        return 0;
    }
    case WM_KILLFOCUS:
        e->has_focus = false;
        if (g_caret.hwnd == hwnd) rt_caret_destroy();
        if (e->anchor != e->caret) rt_wnd_invalidate(w, NULL, false, false);
        if (e->len == 0 && e->cue) rt_wnd_invalidate(w, NULL, true, false);
        rt_ctl_notify(w, EN_KILLFOCUS);
        return 0;
    case WM_CHAR: rt_edit_char(w, e, (uint16_t)wp); return 0;
    case WM_KEYDOWN: return rt_edit_key(w, e, (uint32_t)wp) ? rt_def_window_proc(hwnd, msg, wp, lp, true) : 0;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: {
        if (!e->has_focus) rt_wnd_set_focus(hwnd);
        w = rt_wnd(hwnd); if (!w) return 0;
        uint64_t hdc = rt_edit_dc(w);
        int p = rt_edit_hit(w, e, hdc, RT_GET_X_LPARAM(lp), RT_GET_Y_LPARAM(lp));
        if (hdc) rt_wnd_release_dc(hwnd, hdc);
        if (msg == WM_LBUTTONDBLCLK) { rt_edit_set_sel(w, e, rt_edit_word_left(e, p + (p < e->len && rt_edit_is_word(e->text[p]) ? 1 : 0)), p); int r = p; while (r < e->len && rt_edit_is_word(e->text[r])) r++; rt_edit_set_sel(w, e, e->anchor, r); return 0; }
        bool shift = (wp & 0x4u) != 0;
        rt_edit_set_sel(w, e, shift ? e->anchor : p, p);
        rt_edit_scroll_caret(w, e);
        e->tracking = true;
        rt_wnd_set_capture(hwnd);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (e->tracking) {
            uint64_t hdc = rt_edit_dc(w);
            int p = rt_edit_hit(w, e, hdc, RT_GET_X_LPARAM(lp), RT_GET_Y_LPARAM(lp));
            if (hdc) rt_wnd_release_dc(hwnd, hdc);
            rt_edit_set_sel(w, e, e->anchor, p);
            rt_edit_scroll_caret(w, e);
        }
        return 0;
    case WM_LBUTTONUP:
        if (e->tracking) { e->tracking = false; if (g_capture == hwnd) rt_wnd_set_capture(0); }
        return 0;
    case WM_CAPTURECHANGED: e->tracking = false; return 0;
    case WM_SETCURSOR:
        if (RT_LOWORD(lp) == 1) { rt_platform_set_cursor(0x05000000ULL | 32513u); return 1; } /* IDC_IBEAM */
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    case WM_VSCROLL: {
        int code = RT_LOWORD(wp), vis = rt_edit_visible_lines(w, e), nf = e->first_line;
        switch (code) {
        case 0: nf--; break; case 1: nf++; break; case 2: nf -= vis; break; case 3: nf += vis; break;
        case 4: case 5: nf = RT_HIWORD(wp); break; case 6: nf = 0; break; case 7: nf = e->nlines; break;
        default: return 0;
        }
        nf = RT_MAX(0, RT_MIN(nf, e->nlines - vis));
        if (nf < 0) nf = 0;
        if (nf != e->first_line) { e->first_line = nf; rt_wnd_invalidate(w, NULL, true, false); rt_edit_update_scrollbars(w, e); rt_edit_place_caret(w, e); rt_ctl_notify(w, EN_VSCROLL); }
        return 0;
    }
    case WM_MOUSEWHEEL: {
        if (!rt_edit_multi(w)) return 0;
        int d = (int16_t)RT_HIWORD(wp);
        int lines = -d / 40;
        if (!lines) lines = d > 0 ? -1 : 1;
        for (int i = 0; i < abs(lines); i++) rt_edit_proc(hwnd, WM_VSCROLL, lines < 0 ? 0 : 1, 0);
        return 0;
    }
    case WM_COPY: rt_edit_copy(w, e); return 0;
    case WM_CUT: if (!(w->style & ES_READONLY)) { rt_edit_copy(w, e); rt_edit_replace(w, e, (const uint16_t *)u"", 0, true, true); } return 0;
    case WM_PASTE: rt_edit_paste(w, e); return 0;
    case WM_CLEAR: if (!(w->style & ES_READONLY)) rt_edit_replace(w, e, (const uint16_t *)u"", 0, true, true); return 0;
    case WM_UNDO: case 0x00C7: { /* EM_UNDO */
        if (!e->can_undo) return 0;
        uint16_t *cur = rt_gui_wdup(e->text, e->len);
        int cl = e->len, ca = e->anchor, cc = e->caret;
        rt_edit_grow(e, e->undo_len);
        memcpy(e->text, e->undo, sizeof(uint16_t) * (size_t)e->undo_len);
        e->len = e->undo_len; e->text[e->len] = 0;
        e->anchor = e->undo_anchor; e->caret = e->undo_caret;
        free(e->undo); e->undo = cur; e->undo_len = cl; e->undo_anchor = ca; e->undo_caret = cc;
        e->lines_dirty = true; e->modified = true;
        rt_wnd_invalidate(w, NULL, true, false);
        rt_edit_layout(w, e); rt_edit_update_scrollbars(w, e); rt_edit_scroll_caret(w, e); rt_edit_place_caret(w, e);
        rt_ctl_notify(w, EN_CHANGE);
        return 1;
    }
    case WM_ENABLE: rt_wnd_invalidate(w, NULL, true, false); return 0;
    /* EM_* */
    case 0x00B0: { /* EM_GETSEL */
        uint32_t s0 = (uint32_t)RT_MIN(e->anchor, e->caret), s1 = (uint32_t)RT_MAX(e->anchor, e->caret);
        if (wp) memcpy((void *)(uintptr_t)wp, &s0, 4);
        if (lp) memcpy((void *)(uintptr_t)lp, &s1, 4);
        if (s0 > 0xFFFFu || s1 > 0xFFFFu) return (uint64_t)-1; /* offsets past 64K don't fit */
        return RT_MAKELONG(s0, s1);
    }
    case 0x00B1: { /* EM_SETSEL */
        int a = (int)(int32_t)wp, b = (int)(int32_t)lp;
        if (a == -1) { rt_edit_set_sel(w, e, e->caret, e->caret); return 0; }
        if (b < 0) b = e->len;
        if (a < 0) a = e->len;
        a = RT_MIN(a, e->len); b = RT_MIN(b, e->len);
        rt_edit_set_sel(w, e, a, b);
        return 0;
    }
    case 0x00B2: { /* EM_GETRECT */
        if (lp) rt_rect_write((void *)(uintptr_t)lp, rt_edit_fmt(w, e));
        return 0;
    }
    case 0x00B3: case 0x00B4: /* EM_SETRECT, EM_SETRECTNP */
        if (lp) { e->fmt = rt_rect_read((const void *)(uintptr_t)lp); e->fmt_set = true; }
        else e->fmt_set = false;
        e->lines_dirty = true;
        if (msg == 0x00B3) rt_wnd_invalidate(w, NULL, true, false);
        return 0;
    case 0x00B5: { /* EM_SCROLL */
        if (!rt_edit_multi(w)) return 0;
        int old = e->first_line;
        rt_edit_proc(hwnd, WM_VSCROLL, wp, 0);
        return RT_MAKELONG(e->first_line - old, 1);
    }
    case 0x00B6: { /* EM_LINESCROLL */
        if (!rt_edit_multi(w)) return 0;
        e->first_line = RT_MAX(0, RT_MIN(e->first_line + (int)(int32_t)lp, e->nlines - 1));
        e->x_off = RT_MAX(0, e->x_off + (int)(int32_t)wp * e->ave_w);
        rt_wnd_invalidate(w, NULL, true, false); rt_edit_update_scrollbars(w, e); rt_edit_place_caret(w, e);
        return 1;
    }
    case 0x00B7: rt_edit_scroll_caret(w, e); rt_edit_place_caret(w, e); return 1; /* EM_SCROLLCARET */
    case 0x00B8: return e->modified; /* EM_GETMODIFY */
    case 0x00B9: e->modified = wp != 0; return 0; /* EM_SETMODIFY */
    case 0x00BA: rt_edit_layout(w, e); return (uint64_t)(rt_edit_multi(w) ? e->nlines : 1); /* EM_GETLINECOUNT */
    case 0x00BB: { /* EM_LINEINDEX */
        rt_edit_layout(w, e);
        int li = (int)(int32_t)wp;
        if (li == -1) li = rt_edit_line_of(e, e->caret);
        if (li < 0 || li >= e->nlines) return (uint64_t)-1;
        return (uint64_t)e->lines[li].start;
    }
    case 0x00BD: case 0x00C8: return 0; /* EM_SETHANDLE, EM_FMTLINES */
    case 0x00BC: return 0; /* EM_GETHANDLE: shortcut: no local-memory text handle; apps get 0 and use WM_GETTEXT */
    case 0x00BF: return (uint64_t)(int64_t)(-1); /* EM_GETTHUMB */
    case 0x00C1: { /* EM_LINELENGTH */
        rt_edit_layout(w, e);
        int ch = (int)(int32_t)wp;
        if (ch < 0) {
            int s0 = RT_MIN(e->anchor, e->caret), s1 = RT_MAX(e->anchor, e->caret);
            if (s0 == s1) return (uint64_t)e->lines[rt_edit_line_of(e, s0)].len;
            int l0 = rt_edit_line_of(e, s0), l1 = rt_edit_line_of(e, s1);
            return (uint64_t)((s0 - e->lines[l0].start) + (e->lines[l1].start + e->lines[l1].len - s1));
        }
        if (ch > e->len) ch = e->len;
        return (uint64_t)e->lines[rt_edit_line_of(e, ch)].len;
    }
    case 0x00C2: rt_edit_replace(w, e, lp ? (const uint16_t *)(uintptr_t)lp : (const uint16_t *)u"", lp ? (int)rt_wcslen16((const uint16_t *)(uintptr_t)lp) : 0, true, wp != 0); return 0; /* EM_REPLACESEL */
    case 0x00C4: { /* EM_GETLINE: the buffer's first WORD holds its size */
        rt_edit_layout(w, e);
        int li = rt_edit_multi(w) ? (int)wp : 0;
        uint16_t *buf = (uint16_t *)(uintptr_t)lp;
        if (!buf || li < 0 || li >= e->nlines) return 0;
        int cap = buf[0];
        int n = RT_MIN(cap, e->lines[li].len);
        memcpy(buf, e->text + e->lines[li].start, sizeof(uint16_t) * (size_t)n);
        if (n < cap) buf[n] = 0;
        return (uint64_t)n;
    }
    case 0x00C5: e->limit = wp ? (int)RT_MIN(wp, 0x7FFFFFFEu) : 0x7FFFFFFE; return 0; /* EM_LIMITTEXT / EM_SETLIMITTEXT */
    case 0x00D5: return (uint64_t)e->limit; /* EM_GETLIMITTEXT */
    case 0x00C6: return e->can_undo; /* EM_CANUNDO */
    case 0x00C9: { /* EM_LINEFROMCHAR */
        rt_edit_layout(w, e);
        int ch = (int)(int32_t)wp;
        if (ch < 0) ch = RT_MIN(e->anchor, e->caret);
        return (uint64_t)rt_edit_line_of(e, RT_MIN(ch, e->len));
    }
    case 0x00CB: { /* EM_SETTABSTOPS */
        e->ntabs = RT_MIN((int)wp, 32);
        const int32_t *t = (const int32_t *)(uintptr_t)lp;
        for (int i = 0; i < e->ntabs && t; i++) e->tabs[i] = t[i];
        if (e->ntabs == 1 && !t) e->ntabs = 0;
        e->lines_dirty = true;
        return 1;
    }
    case 0x00CC: /* EM_SETPASSWORDCHAR: a character turns ES_PASSWORD on, zero turns it off */
        e->pw_char = (uint16_t)wp;
        if (!rt_edit_multi(w)) { if (wp) w->style |= ES_PASSWORD; else w->style &= ~ES_PASSWORD; }
        e->lines_dirty = true; rt_edit_layout(w, e); rt_edit_scroll_caret(w, e);
        /* the scroll notification's handler may have destroyed the edit */
        if (!(w = rt_wnd(hwnd)) || w->ctl != e) return 0;
        rt_edit_place_caret(w, e);
        rt_wnd_invalidate(w, NULL, true, false);
        return 0;
    case 0x00CD: e->can_undo = false; free(e->undo); e->undo = NULL; return 0; /* EM_EMPTYUNDOBUFFER */
    case 0x00CE: return (uint64_t)e->first_line; /* EM_GETFIRSTVISIBLELINE */
    case 0x00CF: if (wp) w->style |= ES_READONLY; else w->style &= ~ES_READONLY; rt_wnd_invalidate(w, NULL, true, false); return 1; /* EM_SETREADONLY */
    case 0x00D0: e->word_break_proc = lp; return 0; /* EM_SETWORDBREAKPROC */
    case 0x00D1: return e->word_break_proc; /* EM_GETWORDBREAKPROC */
    case 0x00D2: return e->pw_char; /* EM_GETPASSWORDCHAR */
    case 0x00D3: { /* EM_SETMARGINS: EC_LEFTMARGIN 1, EC_RIGHTMARGIN 2, EC_USEFONTINFO 0xFFFF */
        if (wp == 0xFFFFu) { e->margin_l = e->margin_r = e->ave_w / 2; }
        else {
            if (wp & 1u) e->margin_l = (int16_t)RT_LOWORD(lp) == -1 ? e->ave_w / 2 : RT_LOWORD(lp);
            if (wp & 2u) e->margin_r = (int16_t)RT_HIWORD(lp) == -1 ? e->ave_w / 2 : RT_HIWORD(lp);
        }
        e->lines_dirty = true;
        rt_wnd_invalidate(w, NULL, true, false);
        return 0;
    }
    case 0x00D4: return RT_MAKELONG(e->margin_l, e->margin_r); /* EM_GETMARGINS */
    case 0x00D6: { /* EM_POSFROMCHAR */
        int ch = (int)wp;
        if (ch < 0 || ch > e->len) return (uint64_t)-1;
        uint64_t hdc = rt_edit_dc(w);
        int x, y; rt_edit_pos(w, e, hdc, ch, &x, &y);
        if (hdc) rt_wnd_release_dc(hwnd, hdc);
        return RT_MAKELONG((int16_t)x, (int16_t)y);
    }
    case 0x00D7: { /* EM_CHARFROMPOS */
        uint64_t hdc = rt_edit_dc(w);
        int p = rt_edit_hit(w, e, hdc, RT_GET_X_LPARAM(lp), RT_GET_Y_LPARAM(lp));
        if (hdc) rt_wnd_release_dc(hwnd, hdc);
        return RT_MAKELONG(p, rt_edit_line_of(e, p));
    }
    case 0x1501: { free(e->cue); e->cue = lp ? rt_gui_wdup((const uint16_t *)(uintptr_t)lp, -1) : NULL; rt_wnd_invalidate(w, NULL, true, false); return 1; } /* EM_SETCUEBANNER */
    case 0x1502: { if (!e->cue || !wp) return 0; rt_gui_copy_w((uint16_t *)(uintptr_t)wp, (int)lp, e->cue); return 1; } /* EM_GETCUEBANNER */
    default: break;
    }
    return rt_def_window_proc(hwnd, msg, wp, lp, true);
}
