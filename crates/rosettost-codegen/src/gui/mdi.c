/* ============================ The multiple-document interface ============================
   The MDICLIENT system class, DefFrameProc, DefMDIChildProc, TranslateMDISysAccel and
   CreateMDIWindow, following Windows' documented behaviour, with Wine's user32 and its message
   tests as the reference for the details the documentation leaves out.

   An MDI client is a built-in child window of the frame. Its children are ordinary child
   windows with WS_EX_MDICHILD, so on the Mac they are drawn inside the frame's NSWindow and a
   maximized child fills the client area. The client keeps them in creation order, which is the
   order of their IDs (idFirstChild on) and of the window menu's "&1 Title" items, and it keeps
   which child is active and which is maximized.

   A child becomes active through WM_CHILDACTIVATE (SetWindowPos without SWP_NOACTIVATE, which
   DefMDIChildProc turns into an activation), WM_SETFOCUS or WM_MDIACTIVATE. The client then
   sends, as Windows does: WM_NCACTIVATE(FALSE) and WM_MDIACTIVATE to the old child,
   WM_NCACTIVATE(TRUE) and the focus to the new one when the frame is the active window, and
   WM_MDIACTIVATE to the new one. A child's maximized state is followed through the WM_SIZE
   that DefMDIChildProc sees, as on Windows, and carried over when another child becomes
   active. */

#define WM_MDICREATE 0x0220u
#define WM_MDIDESTROY 0x0221u
#define WM_MDIACTIVATE 0x0222u
#define WM_MDIRESTORE 0x0223u
#define WM_MDINEXT 0x0224u
#define WM_MDIMAXIMIZE 0x0225u
#define WM_MDITILE 0x0226u
#define WM_MDICASCADE 0x0227u
#define WM_MDIICONARRANGE 0x0228u
#define WM_MDIGETACTIVE 0x0229u
#define WM_MDISETMENU 0x0230u
#define WM_MDIREFRESHMENU 0x0234u
#define MDIS_ALLCHILDSTYLES 0x0001u
#define MDITILE_HORIZONTAL 0x0001u
#define MDITILE_SKIPDISABLED 0x0002u
#define WS_MINIMIZEBOX 0x00020000u
#define WS_MAXIMIZEBOX 0x00010000u
#define RT_SC_SIZE 0xF000u
#define RT_SC_MOVE 0xF010u
#define RT_SC_MINIMIZE 0xF020u
#define RT_SC_MAXIMIZE 0xF030u
#define RT_SC_NEXTWINDOW 0xF040u
#define RT_SC_PREVWINDOW 0xF050u
#define RT_SC_CLOSE 0xF060u
#define RT_SC_KEYMENU 0xF100u
#define RT_SC_RESTORE 0xF120u
#define RT_MDI_MORE_LIMIT 9      /* window menu items before "More Windows..." */
#define RT_MDI_ICON_W 160         /* SM_CXMINIMIZED */
#define RT_MDI_ICON_H 24          /* SM_CYMINIMIZED */

typedef struct {
    uint64_t hwnd;            /* the client */
    uint64_t win_menu;        /* CLIENTCREATESTRUCT.hWindowMenu, or WM_MDISETMENU's */
    uint64_t frame_menu;      /* the frame's menu bar as the client last set it */
    uint32_t first_id;        /* CLIENTCREATESTRUCT.idFirstChild */
    uint64_t *kids;           /* the children, in creation order */
    int nkids, cap;
    int total;                /* children ever created, for the cascade of default positions */
    uint64_t active, maxed, activating;
    uint16_t *frame_title;    /* the frame's own title, without the maximized child's */
} RtMdi;

static void rt_mdi_free(void *p) {
    RtMdi *m = (RtMdi *)p;
    if (!m) return;
    free(m->kids);
    free(m->frame_title);
    free(m);
}
/* The MDI state of `client`, or NULL when it is no MDI client. */
static RtMdi *rt_mdi_of(uint64_t client) {
    RtWnd *w = rt_wnd(client);
    return (w && w->ctl && w->ctl_free == rt_mdi_free) ? (RtMdi *)w->ctl : NULL;
}
static uint64_t rt_mdi_frame(const RtMdi *m) {
    RtWnd *w = rt_wnd(m->hwnd);
    return w && rt_wnd_is_child(w) ? w->parent : 0;
}
static int rt_mdi_index(const RtMdi *m, uint64_t h) {
    for (int i = 0; i < m->nkids; i++) if (m->kids[i] == h) return i;
    return -1;
}
static void rt_mdi_add(RtMdi *m, uint64_t h) {
    if (!h || rt_mdi_index(m, h) >= 0) return;
    if (m->nkids == m->cap) {
        m->cap = m->cap ? m->cap * 2 : 8;
        uint64_t *n = (uint64_t *)rt_gui_xalloc(sizeof(uint64_t) * (size_t)m->cap);
        if (m->nkids) memcpy(n, m->kids, sizeof(uint64_t) * (size_t)m->nkids);
        free(m->kids);
        m->kids = n;
    }
    m->kids[m->nkids++] = h;
    m->total++;
}
static void rt_mdi_remove(RtMdi *m, uint64_t h) {
    int i = rt_mdi_index(m, h);
    if (i < 0) return;
    memmove(m->kids + i, m->kids + i + 1, sizeof(uint64_t) * (size_t)(m->nkids - i - 1));
    m->nkids--;
    if (m->active == h) m->active = 0;
    if (m->maxed == h) m->maxed = 0;
}
/* Drop children that are gone without telling the client (a guest procedure that never
   passed WM_DESTROY on). */
static void rt_mdi_prune(RtMdi *m) {
    int n = 0;
    for (int i = 0; i < m->nkids; i++) if (rt_wnd(m->kids[i])) m->kids[n++] = m->kids[i];
    m->nkids = n;
    if (m->active && !rt_wnd(m->active)) m->active = 0;
    if (m->maxed && !rt_wnd(m->maxed)) m->maxed = 0;
}

/* The child after `from` (0: the active one) in the client's z-order, wrapping around, that
   is visible, enabled and has none of `skip`'s styles; with `next` false, the last such child,
   which is the bottom one. */
static uint64_t rt_mdi_next(RtMdi *m, uint64_t from, bool next, uint32_t skip) {
    uint64_t list[512];
    int n = rt_wnd_children(m->hwnd, list, 512, false);
    if (!from) from = m->active;
    int at = 0;
    while (at < n && list[at] != from) at++;
    uint64_t last = 0;
    for (int k = 1; k <= n; k++) {
        int i = at < n ? (at + k) % n : k - 1;
        if (at < n && i == at) break;
        RtWnd *c = rt_wnd(list[i]);
        if (!c || !(c->exstyle & WS_EX_MDICHILD) || c->owner || c->destroying || c->in_destroy) continue;
        if ((c->style & (skip | WS_DISABLED | WS_VISIBLE)) != WS_VISIBLE) continue;
        last = c->hwnd;
        if (next) break;
    }
    return last;
}

/* ---- the window menu ---- */
static void rt_mdi_refresh_menu(RtMdi *m) {
    RtMenu *mn = rt_menu(m->win_menu);
    if (!mn) return;
    rt_mdi_prune(m);
    /* The children's items follow a separator whose next item has idFirstChild: remove them
       all, as Windows does, then list the visible children again. */
    for (int i = 0; i + 1 < mn->n; i++) {
        RtMenuItem *sep = &mn->items[i], *first = &mn->items[i + 1];
        if (!(sep->type & MF_SEPARATOR) || (first->type & MF_POPUP) || first->id != m->first_id) continue;
        for (int k = i; k < mn->n; k++) free(mn->items[k].text);
        mn->n = i;
        break;
    }
    RtWnd *cw = rt_wnd(m->hwnd);
    if (!cw || cw->in_destroy) return;
    int visible = 0;
    for (int i = 0; i < m->nkids; i++) {
        RtWnd *c = rt_wnd(m->kids[i]);
        if (!c || c->in_destroy || !(c->style & WS_VISIBLE)) continue;
        uint32_t id = m->first_id + (uint32_t)visible;
        if (visible == RT_MDI_MORE_LIMIT) {
            /* shortcut: "More Windows..." is listed but opens no dialog to pick the others
               from; add the dialog when an app has more than nine documents open. */
            rt_menu_insert(mn, -1, MF_STRING, id, (const uint16_t *)u"&More Windows...");
            break;
        }
        if (!visible) rt_menu_insert(mn, -1, MF_SEPARATOR, 0, NULL);
        visible++;
        c->id = id;
        size_t tn = rt_wcslen16(c->text);
        uint16_t *t = (uint16_t *)rt_gui_xalloc((tn + 4) * 2);
        t[0] = '&'; t[1] = (uint16_t)('0' + visible); t[2] = ' ';
        memcpy(t + 3, c->text, tn * 2);
        rt_menu_insert(mn, -1, MF_STRING | (c->hwnd == m->active ? MF_CHECKED : 0), id, t);
        free(t);
    }
}
static uint64_t rt_mdi_child_by_id(RtMdi *m, uint32_t id) {
    rt_mdi_prune(m);
    for (int i = 0; i < m->nkids; i++) {
        RtWnd *c = rt_wnd(m->kids[i]);
        if (c && (c->style & WS_VISIBLE) && c->id == id) return c->hwnd;
    }
    return 0;
}

/* ---- the frame's title ----
   "Frame - [Child]" while a child is maximized. `title` is a new title for the frame itself;
   NULL keeps the one the client remembers. */
static void rt_mdi_update_frame_text(RtMdi *m, const uint16_t *title) {
    RtWnd *f = rt_wnd(rt_mdi_frame(m));
    if (!f) return;
    if (title || !m->frame_title) {
        uint16_t *t = rt_gui_wdup(title ? title : f->text, -1);
        free(m->frame_title);
        m->frame_title = t;
    }
    RtWnd *c = rt_wnd(m->maxed);
    size_t fn = rt_wcslen16(m->frame_title), cn = c ? rt_wcslen16(c->text) : 0;
    uint16_t *buf = (uint16_t *)rt_gui_xalloc((fn + cn + 8) * 2);
    memcpy(buf, m->frame_title, fn * 2);
    if (cn) {
        static const uint16_t open[] = { ' ', '-', ' ', '[' };
        memcpy(buf + fn, open, sizeof(open));
        memcpy(buf + fn + 4, c->text, cn * 2);
        buf[fn + 4 + cn] = ']';
    }
    rt_def_window_proc(f->hwnd, WM_SETTEXT, 0, (uint64_t)(uintptr_t)buf, true);
    free(buf);
}

/* shortcut: Windows puts a maximized child's system-menu icon and its minimize, restore and
   close buttons into the frame's menu bar. The Mac menu bar has no place for them, so the
   frame's menu stays as it is; the child is restored and closed through the window menu,
   Ctrl+F4 and the app's own commands. Add buttons to the frame when an app has no other way. */

/* ---- activation ---- */
static void rt_mdi_child_activate(RtMdi *m, uint64_t child);

/* Make `to` the top child, carrying a maximized state over from the active child. With
   `activate` the SetWindowPos activates it (through WM_CHILDACTIVATE). */
static void rt_mdi_switch(RtMdi *m, uint64_t to, bool activate) {
    uint64_t client = m->hwnd, prev = m->active;
    RtWnd *tw = rt_wnd(to);
    if (!tw || to == prev) return;
    RtWnd *pw = rt_wnd(prev);
    if (pw && pw->maximized) {
        rt_wnd_show(pw, 9);                                 /* SW_RESTORE */
        tw = rt_wnd(to);
        if (!tw) return;
        rt_wnd_set_pos(tw, 0, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | (activate ? 0 : SWP_NOACTIVATE));
        tw = rt_wnd(to);
        if (!tw || !rt_mdi_of(client)) return;
        rt_wnd_show(tw, 3);                                 /* SW_MAXIMIZE */
        tw = rt_wnd(to);
        if (!tw || !rt_mdi_of(client)) return;
    }
    rt_wnd_set_pos(tw, 0, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | (activate ? 0 : SWP_NOACTIVATE));
}

static void rt_mdi_child_activate(RtMdi *m, uint64_t child) {
    if (m->active == child || (child && m->activating == child)) return;
    uint64_t client = m->hwnd;
    RtWnd *cw = rt_wnd(client);
    if (!cw || cw->in_destroy) return;
    RtWnd *top = rt_wnd_top(cw);
    bool frame_active = top && g_active == top->hwnd;
    uint64_t prev = m->active;
    m->activating = child;
    if (prev && rt_wnd(prev)) {
        rt_msg_send(prev, WM_NCACTIVATE, 0, 0, true);
        rt_msg_send(prev, WM_MDIACTIVATE, prev, child, true);
    }
    if ((m = rt_mdi_of(client)) == NULL) return;
    if (child) rt_mdi_switch(m, child, false);
    if ((m = rt_mdi_of(client)) == NULL) return;
    m->activating = 0;
    m->active = child && rt_wnd(child) ? child : 0;
    rt_mdi_refresh_menu(m);
    if (frame_active) {
        if (m->active) rt_msg_send(m->active, WM_NCACTIVATE, 1, 0, true);
        /* The client hands the focus on to the active child. When the focus is on the client
           already, SetFocus does nothing, so the client gets the WM_SETFOCUS anyway, as on
           Windows. */
        uint64_t old = g_focus;
        rt_wnd_set_focus(client);
        if (old == client && rt_wnd(client)) rt_msg_send(client, WM_SETFOCUS, client, 0, true);
    }
    if ((m = rt_mdi_of(client)) == NULL) return;
    if (m->active) rt_msg_send(m->active, WM_MDIACTIVATE, prev, m->active, true);
}

/* A child leaves the client: the next child becomes active, or none. With `destroy` the
   client destroys the child too (WM_MDIDESTROY). */
static void rt_mdi_destroy_child(RtMdi *m, uint64_t child, bool destroy) {
    uint64_t client = m->hwnd;
    if (rt_mdi_index(m, child) < 0) { if (destroy && rt_wnd(child)) rt_wnd_destroy(child); return; }
    RtWnd *cw = rt_wnd(client);
    if (child == m->active && cw && !cw->in_destroy) {
        uint64_t next = rt_mdi_next(m, child, true, 0);
        if (next) rt_mdi_switch(m, next, true);
        else {
            RtWnd *c = rt_wnd(child);
            if (c) rt_wnd_show(c, 0);
            if ((m = rt_mdi_of(client)) == NULL) return;
            if (child == m->maxed) { m->maxed = 0; rt_mdi_update_frame_text(m, NULL); }
            rt_mdi_child_activate(m, 0);
        }
        if ((m = rt_mdi_of(client)) == NULL) return;
    }
    rt_mdi_remove(m, child);
    if (destroy) {
        rt_msg_send(client, WM_MDIREFRESHMENU, 0, 0, true);
        if (rt_wnd(child)) rt_wnd_destroy(child);
    } else {
        rt_mdi_refresh_menu(m);
    }
}

/* DestroyWindow on an MDI child (wnd.c), before it goes: the client lets go of it. */
static void rt_mdi_child_destroying(uint64_t hwnd) {
    RtWnd *w = rt_wnd(hwnd);
    RtMdi *m = w && rt_wnd_is_child(w) ? rt_mdi_of(w->parent) : NULL;
    if (m) rt_mdi_destroy_child(m, hwnd, false);
}

/* ---- sizes ---- */
/* The window rectangle that makes `c`'s client area the client's: its borders outside. */
static RtRect rt_mdi_full_rect(RtWnd *c, int cx, int cy) {
    int b = rt_wnd_border(c->style, c->exstyle);
    return rt_rect(-b, -b, cx + b, cy + b);
}

/* The first default position and size for a child (index `n` of a cascade): staggered by a
   title bar's height, as many steps as fit in a third of the client's height. */
static void rt_mdi_default_pos(RtMdi *m, int n, int *x, int *y, int *cx, int *cy) {
    RtWnd *cw = rt_wnd(m->hwnd);
    int w = cw ? cw->cr.r - cw->cr.l : 0, h = cw ? cw->cr.b - cw->cr.t : 0;
    int step = rt_sys_metric(4) + rt_sys_metric(33) - 1; /* SM_CYCAPTION + SM_CYFRAME - 1 */
    if (step < 1) step = 1;
    int steps = h / (3 * step);
    *cx = w - steps * step;
    *cy = h - steps * step;
    *x = *y = step * (n % (steps + 1));
}

/* Minimized children sit along the bottom of the client, left to right, rows going up. */
static void rt_mdi_arrange_icons(uint64_t client) {
    RtWnd *cw = rt_wnd(client);
    if (!cw) return;
    int w = cw->cr.r - cw->cr.l, h = cw->cr.b - cw->cr.t;
    int per_row = RT_MAX(1, w / RT_MDI_ICON_W);
    uint64_t list[512];
    int n = rt_wnd_children(client, list, 512, false), slot = 0;
    for (int i = n - 1; i >= 0; i--) {
        RtWnd *c = rt_wnd(list[i]);
        if (!c || !c->minimized || !(c->style & WS_VISIBLE)) continue;
        int x = (slot % per_row) * RT_MDI_ICON_W, y = h - (slot / per_row + 1) * RT_MDI_ICON_H;
        slot++;
        rt_wnd_set_pos(c, 0, x, y, RT_MDI_ICON_W, RT_MDI_ICON_H, SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

static int rt_mdi_arrangeable(RtMdi *m, uint64_t *out, int max, bool skip_disabled, bool *icons) {
    uint64_t list[512];
    int n = rt_wnd_children(m->hwnd, list, 512, false), k = 0;
    *icons = false;
    for (int i = 0; i < n && k < max; i++) {
        RtWnd *c = rt_wnd(list[i]);
        if (!c || !rt_wnd_visible(c) || c->owner || !(c->exstyle & WS_EX_MDICHILD)) continue;
        if (c->minimized) { *icons = true; continue; }
        if (skip_disabled && (c->style & WS_DISABLED)) continue;
        out[k++] = c->hwnd;
    }
    return k;
}

static uint64_t rt_mdi_cascade(RtMdi *m, uint64_t wp) {
    uint64_t client = m->hwnd;
    if (m->maxed) rt_msg_send(client, WM_MDIRESTORE, m->maxed, 0, true);
    if ((m = rt_mdi_of(client)) == NULL) return 0;
    uint64_t kids[512]; bool icons;
    int n = rt_mdi_arrangeable(m, kids, 512, (wp & MDITILE_SKIPDISABLED) != 0, &icons);
    /* the bottom child first, so the top one ends up in front, furthest down the cascade */
    for (int i = n - 1, k = 0; i >= 0; i--, k++) {
        RtWnd *c = rt_wnd(kids[i]);
        if (!c) continue;
        int x, y, cx, cy;
        rt_mdi_default_pos(m, k, &x, &y, &cx, &cy);
        rt_wnd_set_pos(c, 0, x, y, cx, cy, SWP_NOZORDER | SWP_NOACTIVATE | ((c->style & WS_THICKFRAME) ? 0 : SWP_NOSIZE));
        if ((m = rt_mdi_of(client)) == NULL) return 0;
    }
    if (icons) rt_mdi_arrange_icons(client);
    return n > 0;
}

/* Tiling: rows of floor(sqrt(n)) windows side by side in columns, the last column taking what
   is left; MDITILE_HORIZONTAL swaps rows and columns. */
static uint64_t rt_mdi_tile(RtMdi *m, uint64_t wp) {
    uint64_t client = m->hwnd;
    if (m->maxed) rt_msg_send(client, WM_MDIRESTORE, m->maxed, 0, true);
    if ((m = rt_mdi_of(client)) == NULL) return 0;
    uint64_t kids[512]; bool icons;
    int n = rt_mdi_arrangeable(m, kids, 512, (wp & MDITILE_SKIPDISABLED) != 0, &icons);
    if (!n) return 0;
    RtWnd *cw = rt_wnd(client);
    if (!cw) return 0;
    int w = cw->cr.r - cw->cr.l, h = cw->cr.b - cw->cr.t;
    if (icons && h > 3 * RT_MDI_ICON_H) h -= RT_MDI_ICON_H;
    int per = 1;
    while ((per + 1) * (per + 1) <= n) per++;               /* windows per column */
    int lines = n / per;                                     /* columns */
    bool horiz = (wp & MDITILE_HORIZONTAL) != 0;
    int along = horiz ? h : w, across = horiz ? w : h;
    int placed = 0;
    for (int col = 0; col < lines && placed < n; col++) {
        int in_col = col == lines - 1 ? n - placed : per;
        int size_a = along / lines, size_c = across / in_col;
        for (int r = 0; r < in_col; r++, placed++) {
            RtWnd *c = rt_wnd(kids[placed]);
            if (!c) continue;
            int a = col * size_a, b = r * size_c;
            int x = horiz ? b : a, y = horiz ? a : b, cx = horiz ? size_c : size_a, cy = horiz ? size_a : size_c;
            rt_wnd_set_pos(c, 0, x, y, cx, cy, SWP_NOZORDER | SWP_NOACTIVATE | ((c->style & WS_THICKFRAME) ? 0 : SWP_NOSIZE));
            if (!rt_mdi_of(client)) return 0;
        }
    }
    if (icons) rt_mdi_arrange_icons(client);
    return 1;
}

/* ---- WM_MDISETMENU ---- */
static uint64_t rt_mdi_set_menu(RtMdi *m, uint64_t frame_menu, uint64_t win_menu) {
    if ((frame_menu && !rt_menu(frame_menu)) || (win_menu && !rt_menu(win_menu))) return 0;
    if (frame_menu && frame_menu == m->frame_menu) return frame_menu;
    if (win_menu && win_menu != m->win_menu) {
        /* the children move from the old window menu to the new one */
        int n = m->nkids;
        m->nkids = 0;
        rt_mdi_refresh_menu(m);
        m->nkids = n;
        m->win_menu = win_menu;
        rt_mdi_refresh_menu(m);
    }
    if (frame_menu) {
        RtWnd *f = rt_wnd(rt_mdi_frame(m));
        if (f && !rt_wnd_is_child(f)) { f->hmenu = frame_menu; rt_platform_set_menu(f); }
        uint64_t old = m->frame_menu;
        m->frame_menu = frame_menu;
        return old;
    }
    return 0;
}

/* ---- creating children ----
   CreateWindowEx with WS_EX_MDICHILD (wnd.c), WM_MDICREATE and CreateMDIWindow all land here.
   The child gets the MDI styles and the next ID, CW_USEDEFAULT becomes the next cascade
   position, and its WM_CREATE carries an MDICREATESTRUCT of the original arguments whose
   lParam is the creation parameter. */
#ifdef RT_ARCH_X86
static uint32_t rt_x86_nhmod(uint64_t v); /* x86.c */
#endif
static uint64_t rt_mdi_create_child(uint32_t exstyle, const uint16_t *cls_name, uint16_t cls_atom, const uint16_t *title,
                                    uint32_t style, int32_t x, int32_t y, int32_t cx, int32_t cy, uint64_t client, uint64_t menu,
                                    uint64_t hinst, uint64_t param, bool unicode, uint64_t raw_cls, uint64_t raw_title) {
    RtMdi *m = rt_mdi_of(client);
    RtWnd *cw = rt_wnd(client);
    if (!m || !cw) { g_last_error = 87; return 0; }
    uint32_t given_style = style;
    int32_t gx = x, gy = y, gcx = cx, gcy = cy;
    if (cw->style & MDIS_ALLCHILDSTYLES) {
        if (style & WS_POPUP) { g_last_error = 87; return 0; }
        style |= WS_CHILD | WS_CLIPSIBLINGS;
    } else {
        /* Without MDIS_ALLCHILDSTYLES a child is always visible and has the overlapped
           window's frame; that style is how MFC creates its children hidden. */
        style &= ~WS_POPUP;
        style |= WS_CHILD | WS_CLIPSIBLINGS | WS_VISIBLE | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
    }
    /* A visible new child restores the maximized one. */
    uint64_t top = rt_wnd_get_rel(client, 5); /* GW_CHILD */
    RtWnd *tw = rt_wnd(top);
    if (tw && (style & WS_VISIBLE) && tw->maximized) rt_wnd_show(tw, 1); /* SW_SHOWNORMAL */
    if ((m = rt_mdi_of(client)) == NULL) return 0;
    int dx, dy, dcx, dcy;
    rt_mdi_default_pos(m, m->total, &dx, &dy, &dcx, &dcy);
    if (!(style & WS_POPUP)) menu = m->first_id + (uint32_t)m->nkids;
    if (x == RT_CW_USEDEFAULT) { x = dx; y = dy; }
    if (cx == RT_CW_USEDEFAULT || !cx) cx = dcx;
    if (cy == RT_CW_USEDEFAULT || !cy) cy = dcy;
#ifdef RT_ARCH_X86
    /* An x86 guest reads the MDICREATESTRUCT in its own layout, so it is built in that layout
       in the guest's memory (the glue allocates from it) and reaches the guest by truncation. */
    uint32_t *mcs = (uint32_t *)rt_gui_xalloc(36);
    mcs[0] = (uint32_t)raw_cls; mcs[1] = (uint32_t)raw_title; mcs[2] = rt_x86_nhmod(hinst);
    mcs[3] = (uint32_t)gx; mcs[4] = (uint32_t)gy; mcs[5] = (uint32_t)gcx; mcs[6] = (uint32_t)gcy;
    mcs[7] = given_style; mcs[8] = (uint32_t)param;
#else
    uint8_t *mcs = (uint8_t *)rt_gui_xalloc(56);
    memcpy(mcs, &raw_cls, 8); memcpy(mcs + 8, &raw_title, 8); memcpy(mcs + 16, &hinst, 8);
    memcpy(mcs + 24, &gx, 4); memcpy(mcs + 28, &gy, 4); memcpy(mcs + 32, &gcx, 4); memcpy(mcs + 36, &gcy, 4);
    memcpy(mcs + 40, &given_style, 4); memcpy(mcs + 48, &param, 8);
#endif
    uint64_t h = rt_wnd_create_one(exstyle | WS_EX_MDICHILD, cls_name, cls_atom, title, style, x, y, cx, cy, client, menu, hinst,
                                   (uint64_t)(uintptr_t)mcs, unicode, raw_cls, raw_title);
    free(mcs);
    if (!h) return 0;
    if ((m = rt_mdi_of(client)) == NULL) return h;
    rt_mdi_add(m, h); /* the client's WM_PARENTNOTIFY added it already, unless WS_EX_NOPARENTNOTIFY */
    RtWnd *w = rt_wnd(h);
    if (w && (w->style & WS_VISIBLE)) {
        rt_msg_send(client, WM_MDIREFRESHMENU, 0, 0, true);
        /* ShowWindow doesn't activate a child; this does */
        w = rt_wnd(h);
        if (w) rt_wnd_set_pos(w, 0, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    }
    return rt_wnd(h) ? h : 0;
}

/* ---- the MDICLIENT window procedure ---- */
/* CLIENTCREATESTRUCT { HANDLE hWindowMenu; UINT idFirstChild; }: an x86 guest's is in its
   32-bit layout at a guest address. */
static void rt_mdi_read_ccs(uint64_t p, uint64_t *menu, uint32_t *first) {
    *menu = 0; *first = 0;
    if (!p) return;
#ifdef RT_ARCH_X86
    if ((uint32_t)p < RT_X86_NULL_GUARD) return;
    const uint8_t *g = (const uint8_t *)rt_x86_ptr((uint32_t)p, 8);
    uint32_t mv; memcpy(&mv, g, 4); memcpy(first, g + 4, 4);
    *menu = (uint64_t)(int64_t)(int32_t)mv;
#else
    memcpy(menu, (const void *)(uintptr_t)p, 8);
    memcpy(first, (const uint8_t *)(uintptr_t)p + 8, 4);
#endif
}

RT_BUILTIN_WNDPROC(rt_mdi_client_proc)
static uint64_t rt_mdi_client_proc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) return 0;
    if (msg == WM_NCCREATE) {
        if (!w->ctl) {
            RtMdi *m = (RtMdi *)rt_gui_xalloc(sizeof(RtMdi));
            m->hwnd = hwnd;
            w->ctl = m;
            w->ctl_free = rt_mdi_free;
        }
        /* shortcut: the client never shows scroll bars for children outside it (Windows
           shows them when a child sticks out); add them with WM_MDICALCCHILDSCROLL when an
           app's documents can't be reached otherwise. */
        w->style &= ~(WS_HSCROLL | WS_VSCROLL);
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    }
    RtMdi *m = rt_mdi_of(hwnd);
    if (!m) return rt_def_window_proc(hwnd, msg, wp, lp, true);
    switch (msg) {
    case WM_CREATE: {
        uint64_t params = 0;
        if (lp) memcpy(&params, (const void *)(uintptr_t)lp, 8);
        rt_mdi_read_ccs(params, &m->win_menu, &m->first_id);
        RtWnd *f = rt_wnd(w->parent);
        m->frame_menu = f && !rt_wnd_is_child(f) ? f->hmenu : 0;
        return 0;
    }
    case WM_DESTROY: {
        /* the children's items leave the window menu */
        int n = m->nkids;
        m->nkids = 0;
        rt_mdi_refresh_menu(m);
        m->nkids = n;
        return 0;
    }
    case WM_PARENTNOTIFY:
        if (RT_LOWORD(wp) == WM_CREATE) {
            RtWnd *c = rt_wnd(lp);
            if (c && (c->exstyle & WS_EX_MDICHILD)) rt_mdi_add(m, lp);
        } else if (RT_LOWORD(wp) == WM_LBUTTONDOWN || RT_LOWORD(wp) == WM_RBUTTONDOWN || RT_LOWORD(wp) == WM_MBUTTONDOWN) {
            /* a click in a child makes it the active one */
            uint64_t c = rt_wnd_child_at(w, RT_GET_X_LPARAM(lp), RT_GET_Y_LPARAM(lp), true, false, false);
            RtWnd *cw = rt_wnd(c);
            if (cw && c != m->active && (cw->exstyle & WS_EX_MDICHILD)) rt_wnd_set_pos(cw, 0, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        }
        return 0;
    case WM_MDICREATE: {
        if (!lp) return 0;
        const uint8_t *mc = (const uint8_t *)(uintptr_t)lp;
        uint64_t cls, title, owner, param; int32_t v[4]; uint32_t style;
        memcpy(&cls, mc, 8); memcpy(&title, mc + 8, 8); memcpy(&owner, mc + 16, 8);
        memcpy(v, mc + 24, 16); memcpy(&style, mc + 40, 4); memcpy(&param, mc + 48, 8);
        const uint16_t *wt = title && !RT_IS_INTRES(title) ? (const uint16_t *)(uintptr_t)title : NULL;
        if (RT_IS_INTRES(cls)) return rt_mdi_create_child(WS_EX_MDICHILD, (const uint16_t *)u"", (uint16_t)cls, wt, style, v[0], v[1], v[2], v[3], hwnd, 0, owner, param, true, cls, title);
        return rt_mdi_create_child(WS_EX_MDICHILD, (const uint16_t *)(uintptr_t)cls, 0, wt, style, v[0], v[1], v[2], v[3], hwnd, 0, owner, param, true, cls, title);
    }
    case WM_MDIDESTROY:
        rt_mdi_destroy_child(m, wp, true);
        return 0;
    case WM_MDIACTIVATE:
        if (rt_mdi_index(m, wp) >= 0) rt_mdi_switch(m, wp, true);
        return 0;
    case WM_MDIGETACTIVE: {
        rt_mdi_prune(m);
        RtWnd *a = rt_wnd(m->active);
        if (lp) { int32_t z = a && a->maximized ? 1 : 0; memcpy((void *)(uintptr_t)lp, &z, 4); }
        return m->active;
    }
    case WM_MDINEXT: {
        rt_mdi_prune(m);
        uint64_t from = wp ? wp : m->active;
        uint64_t next = rt_mdi_next(m, from, lp == 0, 0);
        if (next && next != from) rt_mdi_switch(m, next, true);
        /* forward: the old child goes behind all the others */
        RtWnd *fw = rt_wnd(from);
        if (!lp && fw && rt_mdi_of(hwnd)) rt_wnd_set_pos(fw, 1, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE); /* HWND_BOTTOM */
        return 0;
    }
    case WM_MDIMAXIMIZE: { RtWnd *c = rt_wnd(wp); if (c) rt_wnd_show(c, 3); return 0; }
    case WM_MDIRESTORE: if (rt_wnd(wp)) rt_msg_send(wp, WM_SYSCOMMAND, RT_SC_RESTORE, 0, true); return 0;
    case WM_MDICASCADE: return rt_mdi_cascade(m, wp);
    case WM_MDITILE: return rt_mdi_tile(m, wp);
    case WM_MDIICONARRANGE: rt_mdi_arrange_icons(hwnd); return 0;
    case WM_MDISETMENU: return rt_mdi_set_menu(m, wp, lp);
    case WM_MDIREFRESHMENU: rt_mdi_refresh_menu(m); return m->frame_menu;
    case WM_SETFOCUS: {
        RtWnd *a = rt_wnd(m->active);
        if (a && !a->minimized) rt_wnd_set_focus(a->hwnd);
        return 0;
    }
    case WM_NCACTIVATE:
        if (m->active && rt_wnd(m->active)) rt_msg_send(m->active, WM_NCACTIVATE, wp, lp, true);
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    case WM_SIZE: {
        /* a maximized child follows the client's size */
        RtWnd *a = rt_wnd(m->maxed);
        if (a && a->maximized) {
            RtRect r = rt_mdi_full_rect(a, RT_LOWORD(lp), RT_HIWORD(lp));
            rt_wnd_set_pos(a, 0, r.l, r.t, r.r - r.l, r.b - r.t, SWP_NOZORDER | SWP_NOACTIVATE);
        }
        return 0;
    }
    default:
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    }
}

static void rt_mdi_register_classes(void) {
    uint64_t proc = rt_builtin_proc_addr(rt_mdi_client_proc, rt_mdi_client_proc_entry);
    /* COLOR_APPWORKSPACE + 1 behind the children */
    rt_class_register((const uint16_t *)u"MDIClient", 0, CS_GLOBALCLASS, proc, true, 0, 2 * RT_GUEST_PTR_SIZE, 0, 0,
                      0x05000000ULL | 32512, 13, 0, NULL, 0, true);
}

/* ---- DefFrameProc ---- */
static uint64_t rt_def_frame_proc(uint64_t hwnd, uint64_t client, uint32_t msg, uint64_t wp, uint64_t lp, bool unicode) {
    RtMdi *m = rt_mdi_of(client);
    if (!m) return rt_def_window_proc(hwnd, msg, wp, lp, unicode);
    switch (msg) {
    case WM_COMMAND: {
        uint32_t id = RT_LOWORD(wp);
        rt_mdi_prune(m);
        if (id >= m->first_id && id < m->first_id + (uint32_t)m->nkids) {
            /* a child chosen in the window menu */
            uint64_t c = id - m->first_id == RT_MDI_MORE_LIMIT ? 0 : rt_mdi_child_by_id(m, id);
            if (c) rt_msg_send(client, WM_MDIACTIVATE, c, 0, true);
            return 0;
        }
        /* the system commands of a maximized child, whose menu Windows merges into the frame's */
        if ((id & 0xF00Fu) == 0xF000u && m->maxed && rt_wnd(m->maxed)) {
            switch (id) {
            case RT_SC_CLOSE: case RT_SC_SIZE: case RT_SC_MOVE: case RT_SC_MINIMIZE: case RT_SC_MAXIMIZE:
            case RT_SC_NEXTWINDOW: case RT_SC_PREVWINDOW: case RT_SC_RESTORE:
                return rt_msg_send(m->maxed, WM_SYSCOMMAND, wp, lp, true);
            default: break;
            }
        }
        break;
    }
    case WM_NCACTIVATE:
        rt_msg_send(client, WM_NCACTIVATE, wp, lp, true);
        break;
    case WM_SETTEXT: {
        uint16_t *t = unicode ? rt_gui_wdup((const uint16_t *)(uintptr_t)lp, -1) : rt_gui_a2w((const char *)(uintptr_t)lp, -1);
        rt_mdi_update_frame_text(m, t ? t : (const uint16_t *)u"");
        free(t);
        return 1;
    }
    case WM_SETFOCUS:
        rt_wnd_set_focus(client);
        break;
    case WM_SIZE: {
        RtWnd *cw = rt_wnd(client);
        if (cw) rt_wnd_set_pos(cw, 0, 0, 0, RT_LOWORD(lp), RT_HIWORD(lp), SWP_NOZORDER | SWP_NOACTIVATE);
        break;
    }
    case WM_MENUCHAR:
        /* Alt+- opens the active child's system menu */
        if (RT_LOWORD(wp) == '-' && m->active && rt_wnd(m->active)) {
            /* shortcut: SC_KEYMENU opens nothing, as children have no system menu on the Mac;
               the key is still consumed, as on Windows. */
            rt_msg_send(m->active, WM_SYSCOMMAND, RT_SC_KEYMENU, '-', true);
            return RT_MAKELONG(0, 1); /* MNC_CLOSE */
        }
        break;
    default:
        break;
    }
    return rt_def_window_proc(hwnd, msg, wp, lp, unicode);
}
RT_GUI_API(rt_api_def_frame_proc_a) { GRET(rt_def_frame_proc(GA(0), GA(1), GU(2), GA(3), GA(4), false)); }
RT_GUI_API(rt_api_def_frame_proc_w) { GRET(rt_def_frame_proc(GA(0), GA(1), GU(2), GA(3), GA(4), true)); }

/* ---- DefMDIChildProc ---- */
/* SC_CLOSE is allowed: no CS_NOCLOSE, and the system menu's Close item, when the app has a
   system menu for the child, is enabled. */
static bool rt_mdi_close_enabled(uint64_t hwnd) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w || (g_classes[w->cls].style & CS_NOCLOSE)) return false;
    RtMenuItem *it = rt_menu_find(rt_menu(rt_sysmenu_of(hwnd)), RT_SC_CLOSE, false, NULL, NULL);
    return !it || !(it->state & (MF_GRAYED | MF_DISABLED));
}

static uint64_t rt_def_mdi_child_proc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp, bool unicode) {
    RtWnd *w = rt_wnd(hwnd);
    uint64_t client = w && rt_wnd_is_child(w) ? w->parent : 0;
    RtMdi *m = rt_mdi_of(client);
    if (!m) return rt_def_window_proc(hwnd, msg, wp, lp, unicode);
    switch (msg) {
    case WM_SETTEXT:
        rt_def_window_proc(hwnd, msg, wp, lp, unicode);
        if ((m = rt_mdi_of(client)) == NULL) return 1;
        if (m->maxed == hwnd) rt_mdi_update_frame_text(m, NULL);
        rt_mdi_refresh_menu(m);
        return 1;
    case WM_GETMINMAXINFO: {
        RtWnd *cw = rt_wnd(client);
        if (lp && cw) {
            RtRect r = rt_mdi_full_rect(w, cw->cr.r - cw->cr.l, cw->cr.b - cw->cr.t);
            int32_t v[4] = { r.r - r.l, r.b - r.t, r.l, r.t }; /* ptMaxSize, ptMaxPosition */
            memcpy((uint8_t *)(uintptr_t)lp + 8, v, 16);
        }
        return 0;
    }
    case WM_MENUCHAR:
        /* children have no menu bar: the frame's gets the key */
        return rt_msg_send(rt_mdi_frame(m), WM_MENUCHAR, wp, lp, unicode);
    case WM_CLOSE:
        rt_msg_send(client, WM_MDIDESTROY, hwnd, 0, true);
        return 0;
    case WM_SETFOCUS:
        if (m->active != hwnd) rt_mdi_child_activate(m, hwnd);
        break;
    case WM_CHILDACTIVATE:
        if (rt_wnd_visible(w)) rt_mdi_child_activate(m, hwnd);
        return 0;
    case WM_SYSCOMMAND:
        switch (wp & 0xFFF0u) {
        case RT_SC_MOVE:
            if (m->maxed == hwnd) return 0;
            break;
        case RT_SC_MAXIMIZE:
            if (m->maxed == hwnd) return rt_msg_send(rt_mdi_frame(m), msg, wp, lp, unicode);
            break;
        case RT_SC_NEXTWINDOW:
            rt_msg_send(client, WM_MDINEXT, m->active, 0, true);
            return 0;
        case RT_SC_PREVWINDOW:
            rt_msg_send(client, WM_MDINEXT, m->active, 1, true);
            return 0;
        case RT_SC_CLOSE:
            /* DefWindowProc posts WM_CLOSE here; Windows sends it, so the child is gone when
               TranslateMDISysAccel's Ctrl+F4 returns */
            if (!rt_mdi_close_enabled(hwnd)) return 0;
            rt_msg_send(hwnd, WM_CLOSE, 0, 0, unicode);
            return 0;
        default:
            break;
        }
        break;
    case WM_SIZE: {
        /* the one place a child's maximized state changes */
        if (m->maxed == hwnd && wp != 2) { m->maxed = 0; rt_mdi_update_frame_text(m, NULL); }
        if (wp == 2 && m->maxed != hwnd) { /* SIZE_MAXIMIZED */
            RtWnd *old = rt_wnd(m->maxed);
            if (old) rt_wnd_show(old, 4); /* SW_SHOWNOACTIVATE restores it */
            if ((m = rt_mdi_of(client)) == NULL) break;
            m->maxed = hwnd;
            rt_mdi_update_frame_text(m, NULL);
        }
        if (wp == 1) { /* SIZE_MINIMIZED: the next child that isn't minimized becomes active */
            uint64_t to = rt_mdi_next(m, hwnd, true, WS_MINIMIZE);
            rt_msg_send(to ? to : hwnd, WM_CHILDACTIVATE, 0, 0, true);
        }
        break;
    }
    case WM_DESTROY:
        /* it leaves the window menu */
        if (rt_mdi_index(m, hwnd) >= 0) {
            RtWnd *cw = rt_wnd(client);
            if (cw && !cw->in_destroy) rt_mdi_destroy_child(m, hwnd, false);
            else rt_mdi_remove(m, hwnd);
        }
        if ((m = rt_mdi_of(client)) != NULL) rt_mdi_refresh_menu(m);
        break;
    default:
        break;
    }
    return rt_def_window_proc(hwnd, msg, wp, lp, unicode);
}
RT_GUI_API(rt_api_def_mdi_child_proc_a) { GRET(rt_def_mdi_child_proc(GA(0), GU(1), GA(2), GA(3), false)); }
RT_GUI_API(rt_api_def_mdi_child_proc_w) { GRET(rt_def_mdi_child_proc(GA(0), GU(1), GA(2), GA(3), true)); }

/* ---- TranslateMDISysAccel ----
   Ctrl+F4 closes the active child; Ctrl+F6 and Ctrl+Tab go to another child, with Shift the
   other way. As on Windows, Ctrl+F6 sends SC_PREVWINDOW and Ctrl+Shift+F6 SC_NEXTWINDOW. */
static bool rt_translate_mdi_sys_accel(uint64_t client, const uint8_t *msg) {
    if (!msg) return false;
    uint32_t mm; uint64_t wp;
    memcpy(&mm, msg + 8, 4); memcpy(&wp, msg + 16, 8);
    if (mm != WM_KEYDOWN && mm != WM_SYSKEYDOWN) return false;
    RtMdi *m = rt_mdi_of(client);
    if (!m) return false;
    rt_mdi_prune(m);
    RtWnd *a = rt_wnd(m->active);
    if (!a || (a->style & WS_DISABLED)) return false;
    if (!(rt_key_state(0x11) & 0x8000) || (rt_key_state(0x12) & 0x8000)) return false; /* Ctrl without Alt */
    uint64_t cmd;
    switch ((uint32_t)wp) {
    case 0x75: case 0x09: /* VK_F6, VK_TAB */
        cmd = (rt_key_state(0x10) & 0x8000) ? RT_SC_NEXTWINDOW : RT_SC_PREVWINDOW;
        break;
    case 0x73: /* VK_F4 */
        if (!rt_mdi_close_enabled(a->hwnd)) return false;
        cmd = RT_SC_CLOSE;
        break;
    default:
        return false;
    }
    rt_msg_send(a->hwnd, WM_SYSCOMMAND, cmd, wp, true);
    return true;
}
RT_GUI_API(rt_api_translate_mdi_sys_accel) { GRET(rt_translate_mdi_sys_accel(GA(0), GP(1))); }

/* ---- CreateMDIWindow ---- */
static uint64_t rt_create_mdi_window(CpuState *c, bool wide) {
    uint64_t cls = GA(0), title = GA(1);
    uint16_t *wcls = rt_arg_wstr(cls, wide);
    uint16_t *wtitle = (title && !RT_IS_INTRES(title)) ? rt_arg_wstr(title, wide) : NULL;
    uint64_t h = rt_wnd_create(WS_EX_MDICHILD, wcls ? wcls : (const uint16_t *)u"", wcls ? 0 : (uint16_t)cls, wtitle, GU(2),
                               GI(3), GI(4), GI(5), GI(6), GA(7), 0, GA(8), GA(9), wide, cls, title);
    free(wcls); free(wtitle);
    return h;
}
RT_GUI_API(rt_api_create_mdi_window_a) { GRET(rt_create_mdi_window(c, false)); }
RT_GUI_API(rt_api_create_mdi_window_w) { GRET(rt_create_mdi_window(c, true)); }
