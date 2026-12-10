/* ============================ The multiple-document interface ============================
   An MDI application has a frame window, one MDICLIENT child that fills the frame's client
   area, and document windows that are children of the client. The pieces, as Microsoft's
   documentation describes them ("About the Multiple Document Interface" and the reference
   pages of each function and message):

   - the MDIClient class: its procedure keeps the list of document windows and answers the
     WM_MDI* messages (create, destroy, activate, next, maximize, restore, tile, cascade,
     arrange icons, get active, set and refresh the window menu).
   - DefFrameProc, the default procedure of the frame: it sizes the client, hands the focus to
     it, routes window-menu commands, and shows a maximized document's title in its own.
   - DefMDIChildProc, the default procedure of a document window: activation, the system
     commands, maximize and restore, closing through WM_MDIDESTROY.
   - TranslateMDISysAccel (Ctrl+F4, Ctrl+F6, Ctrl+Shift+F6) and CreateMDIWindow.

   Each client's state is an RtMdi in its RtWnd's `ctl`, recognised by its ctl_free function,
   so a client still works after the app subclasses it (MFC does). Documents are kept in ID
   order: kids[i] has the ID idFirstChild + i, and IDs close up when one goes. The z-order is
   the window tree's. tests/fixtures/gui_mdi_win64.c checks the behaviour, including the order
   of the activation messages.

   shortcut: the maximized document's system-menu icon and its minimize, restore and close
   buttons are not merged into the frame's menu bar (the Mac menu bar) and Alt+- opens no
   document system menu, add them when an app depends on those buttons.
   shortcut: the window menu lists the first nine documents and has no "More Windows..." item
   or dialog, add both when an app opens more than nine at once.
   shortcut: the client shows no scroll bars for documents outside its area (it drops
   WS_HSCROLL and WS_VSCROLL, as Windows hides them while everything fits), add them when an
   app relies on scrolling the client. */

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
#define MDITILE_VERTICAL 0x0000u
#define MDITILE_HORIZONTAL 0x0001u
#define MDITILE_SKIPDISABLED 0x0002u

#define SC_SIZE 0xF000u
#define SC_MINIMIZE 0xF020u
#define SC_MAXIMIZE 0xF030u
#define SC_NEXTWINDOW 0xF040u
#define SC_PREVWINDOW 0xF050u
#define SC_CLOSE 0xF060u
#define SC_RESTORE 0xF120u

#define SW_MAXIMIZE 3
#define SW_SHOWNOACTIVATE 4
#define SW_MINIMIZE 6
#define SW_SHOWMINNOACTIVE 7
#define SW_RESTORE 9

#define SIZE_MINIMIZED 1u
#define SIZE_MAXIMIZED 2u

#define VK_TAB 0x09u
#define VK_SHIFT 0x10u
#define VK_CONTROL 0x11u
#define VK_MENU 0x12u
#define VK_F4 0x73u
#define VK_F6 0x75u

/* Cascade step and the size of a minimized document (wnd.c's SM_CXMINIMIZED, SM_CYMINIMIZED). */
#define RT_MDI_STEP 24
#define RT_MDI_ICON_W 160
#define RT_MDI_ICON_H 24
/* Documents the window menu lists. */
#define RT_MDI_MENU_MAX 9

#ifdef RT_ARCH_X86
static uint32_t rt_x86_nhmod(uint64_t v); /* x86.c */
#endif

typedef struct {
    uint64_t hwnd;          /* the client */
    uint64_t win_menu;      /* CLIENTCREATESTRUCT.hWindowMenu, or the one WM_MDISETMENU gave */
    uint64_t listed_in;     /* the menu that holds our separator and items now, or 0 */
    uint32_t listed_ids[RT_MDI_MENU_MAX]; /* the commands of those items */
    int nlisted;
    uint32_t first_id;      /* CLIENTCREATESTRUCT.idFirstChild */
    uint64_t active;
    uint64_t *kids;         /* documents in ID order */
    int nkids, cap;
    uint16_t *frame_title;  /* the frame's own title while it shows a maximized document's */
    int next_default;       /* how many documents took a default position */
} RtMdi;

static void rt_mdi_free(void *p) {
    RtMdi *st = (RtMdi *)p;
    if (!st) return;
    free(st->kids);
    free(st->frame_title);
    free(st);
}

/* The state of client `client`, or NULL when it is not an MDI client. */
static RtMdi *rt_mdi_of(uint64_t client) {
    RtWnd *w = rt_wnd(client);
    return (w && w->ctl && w->ctl_free == rt_mdi_free) ? (RtMdi *)w->ctl : NULL;
}
static int rt_mdi_slot(const RtMdi *st, uint64_t child) {
    for (int i = 0; i < st->nkids; i++) if (st->kids[i] == child) return i;
    return -1;
}
/* The client of document `child`, when it is one of its documents. */
static RtMdi *rt_mdi_of_child(uint64_t child) {
    RtWnd *w = rt_wnd(child);
    RtMdi *st = w && rt_wnd_is_child(w) ? rt_mdi_of(w->parent) : NULL;
    return st && rt_mdi_slot(st, child) >= 0 ? st : NULL;
}
static RtWnd *rt_mdi_frame(const RtMdi *st) {
    RtWnd *c = rt_wnd(st->hwnd);
    return c && rt_wnd_is_child(c) ? rt_wnd(c->parent) : NULL;
}
static bool rt_mdi_zoomed(uint64_t h) { RtWnd *w = rt_wnd(h); return w && w->maximized; }

static void rt_mdi_renumber(RtMdi *st) {
    for (int i = 0; i < st->nkids; i++) {
        RtWnd *w = rt_wnd(st->kids[i]);
        if (w) w->id = st->first_id + (uint32_t)i;
    }
}

/* The documents in z-order, top first, leaving out hidden ones and those being destroyed
   (and disabled ones when `skip_disabled`). Returns the count. */
static int rt_mdi_zorder(RtMdi *st, uint64_t *out, int max, bool skip_disabled) {
    int n = 0;
    rt_wnd_lock();
    RtWnd *c = rt_wnd(st->hwnd);
    for (int i = c ? c->first_child : -1; i >= 0 && n < max; i = g_wnds[i].next_sibling) {
        RtWnd *k = &g_wnds[i];
        if (!(k->style & WS_VISIBLE) || k->destroying || rt_mdi_slot(st, k->hwnd) < 0) continue;
        if (skip_disabled && (k->style & WS_DISABLED)) continue;
        out[n++] = k->hwnd;
    }
    rt_wnd_unlock();
    return n;
}

/* ---- the window menu ----
   After the app's own items: a separator, then "&1 Title" ... for the visible documents, the
   active one checked, with the documents' IDs as commands. The items are found again by those
   commands and the separator as the item just before the first of them, so items the app adds
   after the list don't keep a separator of ours behind. */
static bool rt_mdi_listed(const RtMdi *st, uint64_t id) {
    for (int i = 0; i < st->nlisted; i++) if (st->listed_ids[i] == id) return true;
    return false;
}
static void rt_mdi_menu_unlist(RtMdi *st) {
    RtMenu *m = rt_menu(st->listed_in);
    st->listed_in = 0;
    if (m) {
        int first = -1;
        for (int i = m->n - 1; i >= 0; i--) {
            RtMenuItem *it = &m->items[i];
            if ((it->type & (MF_POPUP | MF_SEPARATOR)) || !rt_mdi_listed(st, it->id)) continue;
            free(it->text);
            memmove(m->items + i, m->items + i + 1, sizeof(RtMenuItem) * (size_t)(m->n - i - 1));
            m->n--;
            first = i;
        }
        if (first > 0 && (m->items[first - 1].type & MF_SEPARATOR)) {
            free(m->items[first - 1].text);
            memmove(m->items + first - 1, m->items + first, sizeof(RtMenuItem) * (size_t)(m->n - first));
            m->n--;
        }
    }
    st->nlisted = 0;
}
static void rt_mdi_menu_list(RtMdi *st) {
    rt_mdi_menu_unlist(st);
    RtMenu *m = rt_menu(st->win_menu);
    for (int i = 0; m && i < st->nkids && st->nlisted < RT_MDI_MENU_MAX; i++) {
        RtWnd *k = rt_wnd(st->kids[i]);
        if (!k || !(k->style & WS_VISIBLE)) continue;
        if (!st->nlisted) rt_menu_insert(m, -1, MF_SEPARATOR, 0, NULL);
        const uint16_t *title = k->text ? k->text : (const uint16_t *)u"";
        size_t n = rt_wcslen16(title);
        uint16_t *t = (uint16_t *)rt_gui_xalloc((n + 4) * 2);
        t[0] = '&'; t[1] = (uint16_t)('1' + st->nlisted); t[2] = ' ';
        memcpy(t + 3, title, n * 2);
        uint32_t id = st->first_id + (uint32_t)i;
        rt_menu_insert(m, -1, MF_STRING | (st->kids[i] == st->active ? MF_CHECKED : 0), id, t);
        free(t);
        st->listed_ids[st->nlisted++] = id;
        st->listed_in = st->win_menu;
    }
    RtWnd *f = rt_mdi_frame(st);
    if (f) rt_platform_menus_changed(f->hwnd);
}

/* ---- the frame's title ----
   While the active document is maximized the frame reads "Frame - [Document]", and the
   frame's own title is kept aside until then (DefFrameProc's WM_SETTEXT replaces it). */
static void rt_mdi_sync_title(RtMdi *st) {
    RtWnd *f = rt_mdi_frame(st);
    if (!f) return;
    RtWnd *a = rt_wnd(st->active);
    if (!a || !a->maximized) {
        if (st->frame_title) {
            uint16_t *t = st->frame_title;
            st->frame_title = NULL;
            rt_wnd_set_text(f, t);
            free(t);
        }
        return;
    }
    if (!st->frame_title) st->frame_title = rt_gui_wdup(f->text ? f->text : (const uint16_t *)u"", -1);
    size_t nb = rt_wcslen16(st->frame_title), nd = rt_wcslen16(a->text);
    uint16_t *t = (uint16_t *)rt_gui_xalloc((nb + nd + 6) * 2);
    memcpy(t, st->frame_title, nb * 2);
    static const uint16_t open[] = { ' ', '-', ' ', '[' };
    memcpy(t + nb, open, sizeof open);
    if (nd) memcpy(t + nb + 4, a->text, nd * 2);
    t[nb + 4 + nd] = ']';
    rt_wnd_set_text(f, t);
    free(t);
}

/* ---- activation ----
   The order Windows uses: the old document gets WM_NCACTIVATE(FALSE) and WM_MDIACTIVATE, the
   new one comes to the top and gets WM_NCACTIVATE(TRUE), the focus (when the frame is the
   active window), then WM_MDIACTIVATE. A maximized state moves to the new document. */
static bool rt_mdi_is_active(uint64_t client, uint64_t child) {
    RtMdi *st = rt_mdi_of(client);
    return st && st->active == child && rt_wnd(child);
}
static void rt_mdi_activate(uint64_t client, uint64_t child) {
    RtMdi *st = rt_mdi_of(client);
    if (!st || st->active == child) return;
    if (child && rt_mdi_slot(st, child) < 0) return;
    uint64_t old = st->active;
    RtWnd *ow = rt_wnd(old);
    bool carry = ow && child && ow->maximized && !ow->destroying; /* a closing one passes it on itself */
    st->active = child;
    if (old && rt_wnd(old)) {
        rt_msg_send(old, WM_NCACTIVATE, 0, 0, true);
        if (rt_wnd(old)) rt_msg_send(old, WM_MDIACTIVATE, old, child, true);
    }
    st = rt_mdi_of(client);
    if (!st || st->active != child) return; /* the handlers activated something else */
    RtWnd *top = rt_wnd_top(rt_wnd(client));
    bool frame_active = top && top->hwnd == g_active;
    if (!child) {
        if (g_focus && old && rt_wnd_is_descendant(g_focus, old)) rt_wnd_set_focus(client);
    } else {
        if (carry) {
            if (rt_wnd(old)) rt_wnd_show(rt_wnd(old), SW_SHOWNOACTIVATE); /* restores it */
            if (rt_wnd(child) && !rt_mdi_zoomed(child)) rt_wnd_show(rt_wnd(child), SW_MAXIMIZE);
        }
        RtWnd *cw = rt_wnd(child);
        if (!cw) return;
        /* After each callback: when it activated another document, that activation did the
           rest, and going on would take the focus back from it. */
        rt_wnd_set_pos(cw, 0, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE); /* HWND_TOP */
        if (!rt_mdi_is_active(client, child)) return;
        rt_msg_send(child, WM_NCACTIVATE, 1, 0, true);
        if (!rt_mdi_is_active(client, child)) return;
        if (frame_active) rt_wnd_set_focus(child);
        if (!rt_mdi_is_active(client, child)) return;
        rt_msg_send(child, WM_MDIACTIVATE, old, child, true);
    }
    st = rt_mdi_of(client);
    if (!st) return;
    rt_mdi_menu_list(st);
    rt_mdi_sync_title(st);
}

/* WM_MDINEXT: forward activates the document below `from` and sends `from` to the bottom;
   backward activates the one above it, which for the top document is the bottom one. */
static void rt_mdi_next(uint64_t client, uint64_t from, bool backward) {
    RtMdi *st = rt_mdi_of(client);
    if (!st) return;
    uint64_t z[256];
    int n = rt_mdi_zorder(st, z, 256, true);
    if (n < 2) return;
    if (!from) from = st->active;
    int at = 0;
    for (int i = 0; i < n; i++) if (z[i] == from) at = i;
    from = z[at];
    uint64_t to = z[backward ? (at + n - 1) % n : (at + 1) % n];
    rt_mdi_activate(client, to);
    if (!backward && rt_wnd(from) && rt_mdi_of(client) && rt_mdi_of(client)->active == to)
        rt_wnd_set_pos(rt_wnd(from), 1, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE); /* HWND_BOTTOM */
}

/* ---- creating and destroying documents ---- */

/* The MDICREATESTRUCT a document's WM_NCCREATE and WM_CREATE find in lpCreateParams, in the
   guest's layout: Win64 has pointers at 0, 8 and 16, the five ints from 24 and lParam at 48
   (56 bytes), and x86 has nine 4-byte fields. Freed by the caller. */
static void *rt_mdi_create_params(uint64_t cls, uint64_t title, uint64_t hinst, int32_t x, int32_t y, int32_t cx, int32_t cy,
                                  uint32_t style, uint64_t lparam) {
#ifdef RT_ARCH_X86
    /* the glue's heap is in the guest's arena, so this and the strings reach it by address */
    uint32_t v[9] = {
        RT_IS_INTRES(cls) || rt_x86_in_arena(cls) ? rt_x86_to_guest(cls) : 0,
        RT_IS_INTRES(title) || rt_x86_in_arena(title) ? rt_x86_to_guest(title) : 0,
        rt_x86_nhmod(hinst), (uint32_t)x, (uint32_t)y, (uint32_t)cx, (uint32_t)cy, style, (uint32_t)lparam,
    };
    uint8_t *p = (uint8_t *)rt_gui_xalloc(sizeof v);
    memcpy(p, v, sizeof v);
#else
    uint8_t *p = (uint8_t *)rt_gui_xalloc(56);
    uint64_t ptrs[3] = { cls, title, hinst };
    int32_t ints[5] = { x, y, cx, cy, (int32_t)style };
    memcpy(p, ptrs, 24);
    memcpy(p + 24, ints, 20);
    memcpy(p + 48, &lparam, 8);
#endif
    return p;
}

/* A new document of client `client`: from WM_MDICREATE, CreateMDIWindow and CreateWindowEx
   with WS_EX_MDICHILD (wnd.c). `param` becomes MDICREATESTRUCT.lParam. Strings are in the
   `unicode` character set, as for rt_wnd_create. */
static uint64_t rt_mdi_create_child(uint32_t exstyle, const uint16_t *cls_name, uint16_t cls_atom, const uint16_t *title,
                                    uint32_t style, int32_t x, int32_t y, int32_t cx, int32_t cy, uint64_t client, uint64_t menu,
                                    uint64_t hinst, uint64_t param, bool unicode, uint64_t raw_cls, uint64_t raw_title) {
    RtMdi *st = rt_mdi_of(client);
    RtWnd *cw = rt_wnd(client);
    if (!st || !cw) /* not an MDI client: an ordinary child */
        return rt_wnd_create_one(exstyle, cls_name, cls_atom, title, style, x, y, cx, cy, client, menu, hinst, param, unicode, raw_cls, raw_title);
    /* the creation callbacks see what the caller asked for (CW_USEDEFAULT, its own style) */
    void *mcs = rt_mdi_create_params(raw_cls, raw_title, hinst, x, y, cx, cy, style, param);
    /* MDICREATESTRUCT.style: any style under MDIS_ALLCHILDSTYLES, otherwise an overlapped,
       visible child with only these four taken from the caller */
    if (cw->style & MDIS_ALLCHILDSTYLES) style = (style & ~WS_POPUP) | WS_CHILD;
    else
        style = WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN | WS_SYSMENU | WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX
              | WS_MAXIMIZEBOX | (style & (WS_MINIMIZE | WS_MAXIMIZE | WS_HSCROLL | WS_VSCROLL));
    bool visible = (style & WS_VISIBLE) != 0;
    /* default places cascade from the top-left, and the default size is 3/4 of the client */
    int pw = cw->cr.r - cw->cr.l, ph = cw->cr.b - cw->cr.t;
    if (cx == RT_CW_USEDEFAULT) { cx = pw * 3 / 4; cy = ph * 3 / 4; }
    if (cy == RT_CW_USEDEFAULT) cy = ph * 3 / 4;
    if (x == RT_CW_USEDEFAULT) {
        int room = RT_MIN(pw - cx, ph - cy) / RT_MDI_STEP;
        int k = st->next_default++ % RT_MAX(1, room + 1);
        x = y = k * RT_MDI_STEP;
    }
    uint64_t id = st->first_id + (uint32_t)st->nkids;
    /* created hidden, then shown, so showing it activates it (WM_CHILDACTIVATE) once it is
       listed. One created with WS_MAXIMIZE is maximized hidden by rt_wnd_create_one */
    uint64_t h = rt_wnd_create_one(exstyle | WS_EX_MDICHILD, cls_name, cls_atom, title, style & ~WS_VISIBLE, x, y, cx, cy, client,
                                   id, hinst, (uint64_t)(uintptr_t)mcs, unicode, raw_cls, raw_title);
    free(mcs);
    st = rt_mdi_of(client);
    if (!h || !st) return h;
    if (st->nkids == st->cap) {
        st->cap = st->cap ? st->cap * 2 : 8;
        uint64_t *nk = (uint64_t *)realloc(st->kids, sizeof(uint64_t) * (size_t)st->cap);
        if (!nk) rt_trap("out of memory for MDI children");
        st->kids = nk;
    }
    st->kids[st->nkids++] = h;
    rt_mdi_renumber(st); /* a document created during this one's WM_CREATE took the ID first */
    rt_mdi_menu_list(st);
    if (visible && rt_wnd(h) && (style & WS_MINIMIZE)) {
        /* shown as an icon, and active only when there is no other document (as minimizing
           the active one hands the activation on, see DefMDIChildProc's WM_SIZE) */
        rt_wnd_show(rt_wnd(h), SW_SHOWMINNOACTIVE);
        st = rt_mdi_of(client);
        if (st && !st->active && rt_wnd(h)) rt_mdi_activate(client, h);
    } else if (visible && rt_wnd(h)) {
        uint64_t before = st->active;
        rt_wnd_set_pos(rt_wnd(h), 0, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_SHOWWINDOW);
        /* a procedure that keeps WM_CHILDACTIVATE from DefMDIChildProc still gets activated,
           but not over a document its activation callbacks switched to */
        st = rt_mdi_of(client);
        if (st && st->active == before && rt_wnd(h)) rt_mdi_activate(client, h);
    }
    return rt_wnd(h) ? h : 0;
}

/* DestroyWindow on a document (wnd.c), before it goes: it leaves the list and the menu, the
   next document in z-order becomes active, maximized if this one was. The closing document is
   still the active one during the handover, so it gets its deactivation messages and the next
   one's WM_MDIACTIVATE names it. */
static void rt_mdi_child_destroying(uint64_t hwnd) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w || !rt_wnd_is_child(w)) return;
    uint64_t client = w->parent;
    RtMdi *st = rt_mdi_of(client);
    int i = st ? rt_mdi_slot(st, hwnd) : -1;
    if (i < 0) return;
    bool was_active = st->active == hwnd, was_zoomed = was_active && w->maximized;
    memmove(st->kids + i, st->kids + i + 1, sizeof(uint64_t) * (size_t)(st->nkids - i - 1));
    st->nkids--;
    rt_mdi_renumber(st);
    if (was_active) {
        uint64_t z[1];
        uint64_t next = rt_mdi_zorder(st, z, 1, false) == 1 ? z[0] : 0;
        rt_mdi_activate(client, next);
        st = rt_mdi_of(client);
        if (next && was_zoomed && st && st->active == next && rt_wnd(next) && !rt_mdi_zoomed(next)) rt_wnd_show(rt_wnd(next), SW_MAXIMIZE);
        if (st && st->active == hwnd) { st->active = 0; rt_mdi_sync_title(st); } /* a callback kept it */
    }
    st = rt_mdi_of(client);
    if (st) rt_mdi_menu_list(st);
}

/* ShowWindow or SetWindowPos showed or hid a document (wnd.c): the window menu lists the
   visible ones, and hiding the active one activates the next visible one, or none. */
static void rt_mdi_child_shown(uint64_t hwnd) {
    RtMdi *st = rt_mdi_of_child(hwnd);
    RtWnd *w = rt_wnd(hwnd);
    if (st && w && st->active == hwnd && !(w->style & WS_VISIBLE)) {
        uint64_t z[1], client = st->hwnd;
        rt_mdi_activate(client, rt_mdi_zorder(st, z, 1, false) == 1 ? z[0] : 0);
        st = rt_mdi_of(client);
    }
    if (st) rt_mdi_menu_list(st);
}

/* ---- arranging ---- */

/* WM_MDITILE: the documents share the client area, which leaves a row for minimized ones.
   Up to three go side by side (MDITILE_VERTICAL) or one above the other (MDITILE_HORIZONTAL);
   more make a grid of ceil(sqrt(n)) columns (or rows) whose last ones take the remainder. */
static bool rt_mdi_tile(uint64_t client, uint32_t how) {
    RtMdi *st = rt_mdi_of(client);
    if (!st) return false;
    if (st->active && rt_mdi_zoomed(st->active)) rt_wnd_show(rt_wnd(st->active), SW_SHOWNOACTIVATE);
    st = rt_mdi_of(client);
    if (!st) return false;
    uint64_t z[256], kids[256];
    int nz = rt_mdi_zorder(st, z, 256, (how & MDITILE_SKIPDISABLED) != 0), n = 0;
    bool icons = false;
    for (int i = 0; i < nz; i++) {
        if (rt_wnd(z[i]) && rt_wnd(z[i])->minimized) icons = true;
        else kids[n++] = z[i];
    }
    if (n == 0) return false;
    RtWnd *cw = rt_wnd(client);
    if (!cw) return false;
    int aw = cw->cr.r - cw->cr.l, ah = cw->cr.b - cw->cr.t - (icons ? RT_MDI_ICON_H : 0);
    bool rows = (how & MDITILE_HORIZONTAL) != 0;
    int groups = n;
    if (n > 3) { groups = 1; while (groups * groups < n) groups++; }
    int across = rows ? ah : aw, along = rows ? aw : ah; /* groups split `across`, members `along` */
    for (int g = 0, k = 0; g < groups; g++) {
        int members = n / groups + (g >= groups - n % groups ? 1 : 0);
        int a0 = across * g / groups, a1 = across * (g + 1) / groups;
        for (int m = 0; m < members && k < n; m++, k++) {
            int b0 = along * m / members, b1 = along * (m + 1) / members;
            RtWnd *kw = rt_wnd(kids[k]);
            if (!kw) continue;
            if (kw->maximized) rt_wnd_show(kw, SW_SHOWNOACTIVATE);
            if (!(kw = rt_wnd(kids[k]))) continue;
            if (rows) rt_wnd_set_pos(kw, 0, b0, a0, b1 - b0, a1 - a0, SWP_NOZORDER | SWP_NOACTIVATE);
            else rt_wnd_set_pos(kw, 0, a0, b0, a1 - a0, b1 - b0, SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }
    return true;
}

/* WM_MDICASCADE: the documents at 3/4 of the client's size, stepping down and right from the
   bottom of the z-order, so the active one ends on top at the furthest step. The steps start
   over where the next window would leave the client. */
static bool rt_mdi_cascade(uint64_t client, uint32_t how) {
    RtMdi *st = rt_mdi_of(client);
    if (!st) return false;
    if (st->active && rt_mdi_zoomed(st->active)) rt_wnd_show(rt_wnd(st->active), SW_SHOWNOACTIVATE);
    st = rt_mdi_of(client);
    if (!st) return false;
    uint64_t z[256];
    int n = rt_mdi_zorder(st, z, 256, (how & MDITILE_SKIPDISABLED) != 0);
    RtWnd *cw = rt_wnd(client);
    if (!cw) return false;
    int pw = cw->cr.r - cw->cr.l, ph = cw->cr.b - cw->cr.t;
    int cx = pw * 3 / 4, cy = ph * 3 / 4;
    int wrap = RT_MAX(1, RT_MIN(pw - cx, ph - cy) / RT_MDI_STEP + 1);
    int placed = 0;
    for (int i = n - 1; i >= 0; i--) {
        RtWnd *kw = rt_wnd(z[i]);
        if (!kw || kw->minimized) continue;
        int at = (placed++ % wrap) * RT_MDI_STEP;
        rt_wnd_set_pos(kw, 0, at, at, cx, cy, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    return placed > 0;
}

/* WM_MDIICONARRANGE: minimized documents in a row along the bottom, in ID order. */
static void rt_mdi_arrange_icons(uint64_t client) {
    RtMdi *st = rt_mdi_of(client);
    RtWnd *cw = rt_wnd(client);
    if (!st || !cw) return;
    int pw = cw->cr.r - cw->cr.l, ph = cw->cr.b - cw->cr.t;
    int per_row = RT_MAX(1, pw / RT_MDI_ICON_W), slot = 0;
    uint64_t kids[256];
    int n = RT_MIN(st->nkids, 256);
    memcpy(kids, st->kids, sizeof(uint64_t) * (size_t)n);
    for (int i = 0; i < n; i++) {
        RtWnd *kw = rt_wnd(kids[i]);
        if (!kw || !kw->minimized) continue;
        int x = (slot % per_row) * RT_MDI_ICON_W, y = ph - (slot / per_row + 1) * RT_MDI_ICON_H;
        slot++;
        rt_wnd_set_pos(kw, 0, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

/* ---- the MDIClient window procedure ---- */
RT_BUILTIN_WNDPROC(rt_mdi_client_proc)
static uint64_t rt_mdi_client_proc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) return 0;
    RtMdi *st = rt_mdi_of(hwnd);
    if (!st && msg != WM_NCCREATE) return rt_def_window_proc(hwnd, msg, wp, lp, true);
    switch (msg) {
    case WM_NCCREATE: {
        /* lpCreateParams: CLIENTCREATESTRUCT { HANDLE hWindowMenu; UINT idFirstChild; } */
        st = (RtMdi *)rt_gui_xalloc(sizeof(RtMdi));
        st->hwnd = hwnd;
        uint64_t ccs = 0;
        if (lp) memcpy(&ccs, (const uint8_t *)(uintptr_t)lp, 8);
        if (ccs) {
#ifdef RT_ARCH_X86
            /* a 32-bit guest's own structure: two 4-byte fields */
            const uint8_t *p = (const uint8_t *)rt_x86_host((uint32_t)ccs);
            int32_t menu; memcpy(&menu, p, 4); memcpy(&st->first_id, p + 4, 4);
            st->win_menu = (uint64_t)(int64_t)menu;
#else
            const uint8_t *p = (const uint8_t *)(uintptr_t)ccs;
            memcpy(&st->win_menu, p, 8); memcpy(&st->first_id, p + 8, 4);
#endif
        }
        if (w->ctl && w->ctl_free) w->ctl_free(w->ctl);
        w->ctl = st;
        w->ctl_free = rt_mdi_free;
        w->style &= ~(uint32_t)(WS_HSCROLL | WS_VSCROLL); /* see the shortcut at the top */
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    }
    case WM_DESTROY:
        rt_mdi_menu_unlist(st);
        return 0;
    case WM_MDICREATE: {
        /* MDICREATESTRUCT (Unicode here: rt_call_proc_conv converts an ANSI one) */
        const uint8_t *m = (const uint8_t *)(uintptr_t)lp;
        if (!m) return 0;
        uint64_t cls, title, hinst, lparam; int32_t v[5];
        memcpy(&cls, m, 8); memcpy(&title, m + 8, 8); memcpy(&hinst, m + 16, 8);
        memcpy(v, m + 24, 20); memcpy(&lparam, m + 48, 8);
        const uint16_t *wcls = RT_IS_INTRES(cls) ? (const uint16_t *)u"" : (const uint16_t *)(uintptr_t)cls;
        const uint16_t *wtitle = RT_IS_INTRES(title) ? NULL : (const uint16_t *)(uintptr_t)title;
        return rt_mdi_create_child(WS_EX_MDICHILD, wcls, RT_IS_INTRES(cls) ? (uint16_t)cls : 0, wtitle, (uint32_t)v[4], v[0], v[1], v[2],
                                   v[3], hwnd, 0, hinst, lparam, true, cls, title);
    }
    case WM_MDIDESTROY:
        if (rt_mdi_slot(st, wp) >= 0) rt_wnd_destroy(wp);
        return 0;
    case WM_MDIACTIVATE: {
        RtWnd *k = rt_wnd(wp);
        if (!k || rt_mdi_slot(st, wp) < 0) return 0;
        if (k->minimized) rt_wnd_show(k, SW_RESTORE);
        rt_mdi_activate(hwnd, wp);
        return 0;
    }
    case WM_MDIGETACTIVE:
        if (lp) { uint32_t z = rt_mdi_zoomed(st->active) ? 1u : 0u; memcpy((void *)(uintptr_t)lp, &z, 4); }
        return st->active;
    case WM_MDINEXT:
        rt_mdi_next(hwnd, wp, lp != 0);
        return 0;
    case WM_MDIMAXIMIZE:
        if (rt_mdi_slot(st, wp) >= 0 && rt_wnd(wp)) rt_wnd_show(rt_wnd(wp), SW_MAXIMIZE);
        return 0;
    case WM_MDIRESTORE:
        if (rt_mdi_slot(st, wp) >= 0 && rt_wnd(wp)) rt_wnd_show(rt_wnd(wp), SW_RESTORE);
        return 0;
    case WM_MDITILE: return rt_mdi_tile(hwnd, (uint32_t)wp);
    case WM_MDICASCADE: return rt_mdi_cascade(hwnd, (uint32_t)wp);
    case WM_MDIICONARRANGE: rt_mdi_arrange_icons(hwnd); return 0;
    case WM_MDISETMENU: {
        /* wParam: the new frame menu, lParam: the new window menu; NULL keeps either */
        RtWnd *f = rt_mdi_frame(st);
        uint64_t old = f ? f->hmenu : 0;
        if (wp && f) { f->hmenu = wp; rt_platform_set_menu(f); }
        if (lp) { rt_mdi_menu_unlist(st); st->win_menu = lp; }
        rt_mdi_menu_list(st);
        return old;
    }
    case WM_MDIREFRESHMENU: {
        rt_mdi_menu_list(st);
        RtWnd *f = rt_mdi_frame(st);
        return f ? f->hmenu : 0;
    }
    case WM_SETFOCUS: {
        /* the focus goes on to the active document */
        RtWnd *a = rt_wnd(st->active);
        if (a && !a->minimized && (a->style & WS_VISIBLE)) rt_wnd_set_focus(st->active);
        return 0;
    }
    case WM_SIZE: {
        /* a maximized document keeps filling the client */
        RtWnd *a = rt_wnd(st->active);
        if (a && a->maximized) rt_wnd_child_maximize(a, false);
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    }
    case WM_PARENTNOTIFY: {
        /* a button pressed in a document activates it (lParam: the point in client coordinates) */
        uint16_t ev = RT_LOWORD(wp);
        if (ev == WM_LBUTTONDOWN || ev == WM_RBUTTONDOWN || ev == WM_MBUTTONDOWN || ev == WM_XBUTTONDOWN) {
            uint64_t hit = rt_wnd_child_at(w, RT_GET_X_LPARAM(lp), RT_GET_Y_LPARAM(lp), true, false, false);
            if (hit && hit != st->active && rt_mdi_slot(st, hit) >= 0) rt_mdi_activate(hwnd, hit);
        }
        return 0;
    }
    default:
        return rt_def_window_proc(hwnd, msg, wp, lp, true);
    }
}

static void rt_mdi_register_classes(void) {
    uint64_t proc = rt_builtin_proc_addr(rt_mdi_client_proc, rt_mdi_client_proc_entry);
    /* the background is COLOR_APPWORKSPACE (a COLOR_* index + 1 as the brush) */
    rt_class_register((const uint16_t *)u"MDIClient", 0, CS_DBLCLKS | CS_GLOBALCLASS, proc, true, 0, 0, 0, 0, 0x05000000ULL | 32512u,
                      12 + 1, 0, NULL, 0, true);
}

/* ---- DefFrameProc ---- */
static uint64_t rt_def_frame_proc(uint64_t hwnd, uint64_t client, uint32_t msg, uint64_t wp, uint64_t lp, bool unicode) {
    RtMdi *st = rt_mdi_of(client);
    if (!st) return rt_def_window_proc(hwnd, msg, wp, lp, unicode); /* no client yet, as during creation */
    switch (msg) {
    case WM_COMMAND: {
        uint32_t id = RT_LOWORD(wp);
        /* a window-menu item (no control in lParam) activates its document */
        if (!lp && id >= st->first_id && id < st->first_id + (uint32_t)st->nkids) {
            rt_msg_send(client, WM_MDIACTIVATE, st->kids[id - st->first_id], 0, true);
            return 0;
        }
        /* a system command (from the maximized document's merged system menu on Windows) */
        if (id >= SC_SIZE && st->active && rt_mdi_zoomed(st->active)) return rt_msg_send(st->active, WM_SYSCOMMAND, wp, lp, true);
        break;
    }
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) {
            RtWnd *cw = rt_wnd(client);
            if (cw) rt_wnd_set_pos(cw, 0, 0, 0, RT_LOWORD(lp), RT_HIWORD(lp), SWP_NOZORDER | SWP_NOACTIVATE);
        }
        return 0;
    case WM_SETFOCUS:
        rt_wnd_set_focus(client);
        return 0;
    case WM_NCACTIVATE:
        if (st->active && rt_wnd(st->active)) rt_msg_send(st->active, WM_NCACTIVATE, wp, lp, true);
        break;
    case WM_SETTEXT:
        if (st->frame_title) {
            /* the frame's own title changes and the document's stays appended */
            uint16_t *t = unicode ? rt_gui_wdup(lp ? (const uint16_t *)(uintptr_t)lp : (const uint16_t *)u"", -1)
                                  : rt_gui_a2w(lp ? (const char *)(uintptr_t)lp : "", -1);
            free(st->frame_title);
            st->frame_title = t;
            rt_mdi_sync_title(st);
            return 1;
        }
        break;
    case WM_SYSCOMMAND:
        if ((wp & 0xFFF0u) == SC_NEXTWINDOW || (wp & 0xFFF0u) == SC_PREVWINDOW) {
            rt_msg_send(client, WM_MDINEXT, 0, (wp & 0xFFF0u) == SC_PREVWINDOW, true);
            return 0;
        }
        break;
    case WM_MENUCHAR:
        /* shortcut: Alt+- doesn't open the active document's system menu (there is none, see
           the top of this file) and the key is ignored like any other, add it with that menu */
        break;
    default:
        break;
    }
    return rt_def_window_proc(hwnd, msg, wp, lp, unicode);
}
RT_GUI_API(rt_api_def_frame_proc_a) { GRET(rt_def_frame_proc(GA(0), GA(1), GU(2), GA(3), GA(4), false)); }
RT_GUI_API(rt_api_def_frame_proc_w) { GRET(rt_def_frame_proc(GA(0), GA(1), GU(2), GA(3), GA(4), true)); }

/* ---- DefMDIChildProc ---- */
static uint64_t rt_def_mdi_child_proc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp, bool unicode) {
    RtWnd *w = rt_wnd(hwnd);
    RtMdi *st = w && rt_wnd_is_child(w) ? rt_mdi_of(w->parent) : NULL;
    if (!st) return rt_def_window_proc(hwnd, msg, wp, lp, unicode);
    uint64_t client = st->hwnd;
    switch (msg) {
    case WM_SETTEXT: {
        uint64_t r = rt_def_window_proc(hwnd, msg, wp, lp, unicode);
        if ((st = rt_mdi_of(client)) && rt_mdi_slot(st, hwnd) >= 0) {
            rt_mdi_menu_list(st);
            if (st->active == hwnd) rt_mdi_sync_title(st);
        }
        return r;
    }
    case WM_GETMINMAXINFO: {
        /* maximized: the client area filled, the borders and the title bar outside it */
        RtWnd *cw = rt_wnd(client);
        if (lp && cw) {
            int b = rt_wnd_border(w->style, w->exstyle), cap = rt_wnd_child_caption(w->style, w->exstyle);
            int32_t v[4] = { cw->cr.r - cw->cr.l + 2 * b, cw->cr.b - cw->cr.t + 2 * b + cap, -b, -b - cap };
            memcpy((uint8_t *)(uintptr_t)lp + 8, v, 16);  /* ptMaxSize, ptMaxPosition */
            memcpy((uint8_t *)(uintptr_t)lp + 32, v, 8);  /* ptMaxTrackSize */
        }
        return 0;
    }
    case WM_SETFOCUS: case WM_CHILDACTIVATE:
        if (st->active != hwnd) rt_mdi_activate(client, hwnd);
        return 0;
    case WM_SIZE: {
        /* the frame's title follows the active document's maximized state, and a minimized
           active document hands the activation to the next one in z-order that isn't */
        uint64_t r = rt_def_window_proc(hwnd, msg, wp, lp, unicode);
        if (!(st = rt_mdi_of(client)) || st->active != hwnd) return r;
        if (wp == SIZE_MINIMIZED) {
            uint64_t z[256];
            int n = rt_mdi_zorder(st, z, 256, true);
            for (int i = 0; i < n; i++) {
                RtWnd *k = rt_wnd(z[i]);
                if (z[i] == hwnd || !k || k->minimized) continue;
                rt_mdi_activate(client, z[i]);
                break;
            }
            if (!(st = rt_mdi_of(client)) || st->active != hwnd) return r;
        }
        rt_mdi_sync_title(st);
        return r;
    }
    case WM_SYSCOMMAND:
        switch ((uint32_t)wp & 0xFFF0u) {
        case SC_CLOSE: rt_msg_send(hwnd, WM_CLOSE, 0, 0, true); return 0;
        case SC_MAXIMIZE: rt_msg_send(client, WM_MDIMAXIMIZE, hwnd, 0, true); return 0;
        case SC_RESTORE: rt_msg_send(client, WM_MDIRESTORE, hwnd, 0, true); return 0;
        case SC_MINIMIZE: rt_wnd_show(w, SW_MINIMIZE); return 0;
        case SC_NEXTWINDOW: rt_msg_send(client, WM_MDINEXT, hwnd, 0, true); return 0;
        case SC_PREVWINDOW: rt_msg_send(client, WM_MDINEXT, hwnd, 1, true); return 0;
        default: break;
        }
        break;
    case WM_CLOSE:
        rt_msg_send(client, WM_MDIDESTROY, hwnd, 0, true);
        return 0;
    case WM_MENUCHAR: {
        /* passed on to the frame */
        RtWnd *f = rt_mdi_frame(st);
        return f ? rt_msg_send(f->hwnd, WM_MENUCHAR, wp, lp, unicode) : 0;
    }
    default:
        break;
    }
    return rt_def_window_proc(hwnd, msg, wp, lp, unicode);
}
RT_GUI_API(rt_api_def_mdi_child_proc_a) { GRET(rt_def_mdi_child_proc(GA(0), GU(1), GA(2), GA(3), false)); }
RT_GUI_API(rt_api_def_mdi_child_proc_w) { GRET(rt_def_mdi_child_proc(GA(0), GU(1), GA(2), GA(3), true)); }

/* ---- TranslateMDISysAccel ----
   On a key-down with Ctrl held and Alt not: Ctrl+F4 closes the active document, Ctrl+F6 goes
   to the next and Ctrl+Shift+F6 to the previous, as WM_SYSCOMMAND to the active document. */
RT_GUI_API(rt_api_translate_mdi_sys_accel) {
    const uint8_t *m = GP(1);
    RtMdi *st = rt_mdi_of(GA(0));
    if (!m || !st || !st->active) { GRET(0); return; }
    uint32_t msg; uint64_t vk;
    memcpy(&msg, m + 8, 4); memcpy(&vk, m + 16, 8);
    if (msg != WM_KEYDOWN && msg != WM_SYSKEYDOWN) { GRET(0); return; }
    if (!(rt_key_state(VK_CONTROL) & 0x8000) || (rt_key_state(VK_MENU) & 0x8000)) { GRET(0); return; }
    RtWnd *a = rt_wnd(st->active);
    if (!a || (a->style & WS_DISABLED)) { GRET(0); return; }
    uint32_t sc;
    /* like any accelerator of a menu item, not while the document's Close item is disabled */
    if (vk == VK_F4 && !rt_sysmenu_item_enabled(st->active, SC_CLOSE)) { GRET(0); return; }
    if (vk == VK_F4) sc = SC_CLOSE;
    else if (vk == VK_F6) sc = (rt_key_state(VK_SHIFT) & 0x8000) ? SC_PREVWINDOW : SC_NEXTWINDOW;
    else { GRET(0); return; }
    rt_msg_send(st->active, WM_SYSCOMMAND, sc, vk, true);
    GRET(1);
}

/* ---- CreateMDIWindow(class, title, style, x, y, cx, cy, client, instance, lParam) ---- */
static uint64_t rt_create_mdi_window(CpuState *c, bool wide) {
    uint64_t cls = GA(0), title = GA(1);
    if (!rt_mdi_of(GA(7))) { g_last_error = 1400; return 0; }
    uint16_t *wcls = rt_arg_wstr(cls, wide), *wtitle = rt_arg_wstr(title, wide);
    uint64_t h = rt_mdi_create_child(WS_EX_MDICHILD, wcls ? wcls : (const uint16_t *)u"", wcls ? 0 : (uint16_t)cls, wtitle, GU(2), GI(3),
                                     GI(4), GI(5), GI(6), GA(7), 0, GA(8), GA(9), wide, cls, title);
    free(wcls); free(wtitle);
    return h;
}
RT_GUI_API(rt_api_create_mdi_window_a) { GRET(rt_create_mdi_window(c, false)); }
RT_GUI_API(rt_api_create_mdi_window_w) { GRET(rt_create_mdi_window(c, true)); }
