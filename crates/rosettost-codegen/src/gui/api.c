/* ============================ user32 lowerings ============================ */


/* ---- classes ---- */
static uint16_t rt_register_class_mem(const uint8_t *wc, bool ex, bool wide) {
    if (!wc) { g_last_error = 87; return 0; }
    uint32_t style; uint64_t proc, hinst, icon, cursor, brush, menu, name, icon_sm = 0; int32_t cls_extra, wnd_extra;
    int o = ex ? 4 : 0;
    memcpy(&style, wc + o, 4);
    memcpy(&proc, wc + 8, 8); memcpy(&cls_extra, wc + 16, 4); memcpy(&wnd_extra, wc + 20, 4);
    memcpy(&hinst, wc + 24, 8); memcpy(&icon, wc + 32, 8); memcpy(&cursor, wc + 40, 8); memcpy(&brush, wc + 48, 8);
    memcpy(&menu, wc + 56, 8); memcpy(&name, wc + 64, 8);
    if (ex) memcpy(&icon_sm, wc + 72, 8);
    if (!name) { g_last_error = 87; return 0; }
    uint16_t *wname = rt_arg_wstr(name, wide);
    uint16_t *wmenu = rt_arg_wstr(menu, wide);
    uint16_t a = rt_class_register(wname ? wname : (const uint16_t *)u"", wname ? 0 : (uint16_t)name, style, proc, wide, cls_extra, wnd_extra,
                                   hinst, icon, cursor, brush, wmenu ? 0 : menu, wmenu, icon_sm, false);
    free(wname); free(wmenu);
    return a;
}
RT_GUI_API(rt_api_register_class_a) { GRET(rt_register_class_mem(GP(0), false, false)); }
RT_GUI_API(rt_api_register_class_w) { GRET(rt_register_class_mem(GP(0), false, true)); }
RT_GUI_API(rt_api_register_class_ex_a) { GRET(rt_register_class_mem(GP(0), true, false)); }
RT_GUI_API(rt_api_register_class_ex_w) { GRET(rt_register_class_mem(GP(0), true, true)); }

static bool rt_unregister_class(uint64_t name, uint64_t hinst, bool wide) {
    uint16_t *w = rt_arg_wstr(name, wide);
    rt_builtin_classes_ready();
    rt_wnd_lock();
    RtClass *k = rt_class_find(w ? w : (const uint16_t *)u"", w ? 0 : (uint16_t)name, hinst);
    free(w);
    if (!k || k->builtin) { rt_wnd_unlock(); g_last_error = 1411; return false; } /* ERROR_CLASS_DOES_NOT_EXIST */
    for (int i = 0; g_wnds && i < RT_MAX_WINDOWS; i++) if (g_wnds[i].used && g_wnds[i].cls == (int)(k - g_classes)) { rt_wnd_unlock(); g_last_error = 1412; return false; } /* ERROR_CLASS_HAS_WINDOWS */
    free(k->extra); free(k->menu_name_w);
    k->used = false;
    rt_wnd_unlock();
    return true;
}
RT_GUI_API(rt_api_unregister_class_a) { GRET(rt_unregister_class(GA(0), GA(1), false)); }
RT_GUI_API(rt_api_unregister_class_w) { GRET(rt_unregister_class(GA(0), GA(1), true)); }

static uint64_t rt_get_class_info(uint64_t hinst, uint64_t name, uint8_t *out, bool ex, bool wide) {
    uint16_t *w = rt_arg_wstr(name, wide);
    RtClass *k = rt_class_find(w ? w : (const uint16_t *)u"", w ? 0 : (uint16_t)name, hinst);
    free(w);
    if (!k || !out) { g_last_error = 1411; return 0; }
    int o = ex ? 4 : 0;
    memcpy(out + o, &k->style, 4);
    memcpy(out + 8, &k->proc, 8); memcpy(out + 16, &k->cls_extra, 4); memcpy(out + 20, &k->wnd_extra, 4);
    memcpy(out + 24, &k->hinst, 8); memcpy(out + 32, &k->icon, 8); memcpy(out + 40, &k->cursor, 8); memcpy(out + 48, &k->brush, 8);
    uint64_t mn = 0; memcpy(out + 56, &mn, 8);
    memcpy(out + 64, &name, 8);
    if (ex) memcpy(out + 72, &k->icon_sm, 8);
    return k->atom;
}
RT_GUI_API(rt_api_get_class_info_a) { GRET(rt_get_class_info(GA(0), GA(1), GP(2), false, false) != 0); }
RT_GUI_API(rt_api_get_class_info_w) { GRET(rt_get_class_info(GA(0), GA(1), GP(2), false, true) != 0); }
RT_GUI_API(rt_api_get_class_info_ex_a) { GRET(rt_get_class_info(GA(0), GA(1), GP(2), true, false)); }
RT_GUI_API(rt_api_get_class_info_ex_w) { GRET(rt_get_class_info(GA(0), GA(1), GP(2), true, true)); }

RT_GUI_API(rt_api_get_class_name_a) {
    RtWnd *w = rt_wnd(GA(0));
    if (!w) { g_last_error = 1400; GRET(0); return; }
    GRET(rt_gui_copy_a((char *)GP(1), GI(2), g_classes[w->cls].name));
}
RT_GUI_API(rt_api_get_class_name_w) {
    RtWnd *w = rt_wnd(GA(0));
    if (!w) { g_last_error = 1400; GRET(0); return; }
    GRET(rt_gui_copy_w((uint16_t *)GP(1), GI(2), g_classes[w->cls].name));
}

/* GetClassLong(Ptr) indices */
static uint64_t rt_class_long(uint64_t hwnd, int idx, bool set, uint64_t val, int size) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) { g_last_error = 1400; return 0; }
    RtClass *k = &g_classes[w->cls];
    uint64_t old = 0;
    if (idx >= 0) {
        if (idx + size > k->cls_extra) { g_last_error = 1413; return 0; }
        memcpy(&old, k->extra + idx, (size_t)size);
        if (set) memcpy(k->extra + idx, &val, (size_t)size);
        return old;
    }
    uint64_t *f = NULL;
    uint32_t *f32 = NULL;
    switch (idx) {
    case -10: f = &k->brush; break;      /* GCLP_HBRBACKGROUND */
    case -12: f = &k->cursor; break;     /* GCLP_HCURSOR */
    case -14: f = &k->icon; break;       /* GCLP_HICON */
    case -34: f = &k->icon_sm; break;    /* GCLP_HICONSM */
    case -16: f = &k->hinst; break;      /* GCLP_HMODULE */
    case -24: f = &k->proc; break;       /* GCLP_WNDPROC */
    case -8: f = &k->menu_name; break;   /* GCLP_MENUNAME */
    case -26: f32 = &k->style; break;    /* GCL_STYLE */
    case -20: return set ? 0 : (uint64_t)k->cls_extra; /* GCL_CBCLSEXTRA */
    case -18: return set ? 0 : (uint64_t)k->wnd_extra; /* GCL_CBWNDEXTRA */
    case -32: return k->atom;            /* GCW_ATOM */
    default: g_last_error = 1413; return 0;
    }
    if (f) { old = *f; if (set) *f = val; }
    else { old = *f32; if (set) *f32 = (uint32_t)val; }
    return old;
}
RT_GUI_API(rt_api_get_class_long_ptr) { GRET(rt_class_long(GA(0), GI(1), false, 0, 8)); }
RT_GUI_API(rt_api_set_class_long_ptr) { GRET(rt_class_long(GA(0), GI(1), true, GA(2), 8)); }
RT_GUI_API(rt_api_get_class_long) { GRET((uint32_t)rt_class_long(GA(0), GI(1), false, 0, 4)); }
RT_GUI_API(rt_api_set_class_long) { GRET((uint32_t)rt_class_long(GA(0), GI(1), true, GU(2), 4)); }

/* ---- windows ---- */
static uint64_t rt_create_window_args(CpuState *c, bool wide) {
    uint32_t ex = GU(0);
    uint64_t cls = GA(1), title = GA(2);
    uint16_t *wcls = rt_arg_wstr(cls, wide);
    uint16_t *wtitle = (title && !RT_IS_INTRES(title)) ? rt_arg_wstr(title, wide) : NULL;
    uint64_t h = rt_wnd_create(ex, wcls ? wcls : (const uint16_t *)u"", wcls ? 0 : (uint16_t)cls, wtitle, GU(3),
                               GI(4), GI(5), GI(6), GI(7), GA(8), GA(9), GA(10), GA(11), wide, cls, title);
    free(wcls); free(wtitle);
    return h;
}
RT_GUI_API(rt_api_create_window_ex_a) { GRET(rt_create_window_args(c, false)); }
RT_GUI_API(rt_api_create_window_ex_w) { GRET(rt_create_window_args(c, true)); }
RT_GUI_API(rt_api_destroy_window) { GRET(rt_wnd_destroy(GA(0))); }

RT_GUI_API(rt_api_show_window) {
    RtWnd *w = rt_wnd(GA(0));
    if (!w) { g_last_error = 1400; GRET(0); return; }
    GRET(rt_wnd_show(w, GI(1)));
}
/* ShowWindowAsync: another thread's window gets the command as a private sent message, so
   this thread doesn't wait for that thread to read its queue. */
RT_GUI_API(rt_api_show_window_async) {
    RtWnd *w = rt_wnd(GA(0));
    if (!w) { g_last_error = 1400; GRET(0); return; }
    if (w->tid != rt_myq()->tid) { GRET(rt_msg_send_notify(GA(0), RT_WM_SHOW_ASYNC, (uint64_t)(uint32_t)GI(1), 0, true, 0, 0)); return; }
    rt_wnd_show(w, GI(1));
    GRET(1);
}
RT_GUI_API(rt_api_update_window) {
    RtWnd *w = rt_wnd(GA(0));
    if (!w) { g_last_error = 1400; GRET(0); return; }
    rt_wnd_update_now(GA(0), true);
    GRET(1);
}
RT_GUI_API(rt_api_move_window) {
    RtWnd *w = rt_wnd(GA(0));
    if (!w) { g_last_error = 1400; GRET(0); return; }
    rt_wnd_set_pos(w, 0, GI(1), GI(2), GI(3), GI(4), SWP_NOZORDER | SWP_NOACTIVATE | (GI(5) ? 0 : SWP_NOREDRAW));
    GRET(1);
}
RT_GUI_API(rt_api_set_window_pos) {
    RtWnd *w = rt_wnd(GA(0));
    if (!w) { g_last_error = 1400; GRET(0); return; }
    rt_wnd_set_pos(w, GA(1), GI(2), GI(3), GI(4), GI(5), GU(6));
    GRET(1);
}
/* BeginDeferWindowPos / DeferWindowPos / EndDeferWindowPos: applied one by one at the end. */
typedef struct { int n, cap; struct { uint64_t hwnd, after; int x, y, cx, cy; uint32_t flags; } *e; } RtDefer;
RT_GUI_API(rt_api_begin_defer_window_pos) {
    RtDefer *d = (RtDefer *)rt_gui_xalloc(sizeof(RtDefer));
    d->cap = RT_MAX(4, GI(0));
    d->e = rt_gui_xalloc(sizeof(*d->e) * (size_t)d->cap);
    GRET((uint64_t)(uintptr_t)d);
}
RT_GUI_API(rt_api_defer_window_pos) {
    RtDefer *d = (RtDefer *)GP(0);
    if (!d || !rt_wnd(GA(1))) { g_last_error = 1400; GRET(0); return; }
    if (d->n == d->cap) {
        /* Windows frees the batch when it can't grow it; the caller then drops it. */
        void *e = d->cap <= INT32_MAX / 2 ? realloc(d->e, sizeof(*d->e) * (size_t)d->cap * 2) : NULL;
        if (!e) { free(d->e); free(d); g_last_error = 8; GRET(0); return; } /* ERROR_NOT_ENOUGH_MEMORY */
        d->e = e; d->cap *= 2;
    }
    d->e[d->n].hwnd = GA(1); d->e[d->n].after = GA(2); d->e[d->n].x = GI(3); d->e[d->n].y = GI(4);
    d->e[d->n].cx = GI(5); d->e[d->n].cy = GI(6); d->e[d->n].flags = GU(7);
    d->n++;
    GRET(GA(0));
}
RT_GUI_API(rt_api_end_defer_window_pos) {
    RtDefer *d = (RtDefer *)GP(0);
    if (!d) { g_last_error = 87; GRET(0); return; }
    for (int i = 0; i < d->n; i++) { RtWnd *w = rt_wnd(d->e[i].hwnd); if (w) rt_wnd_set_pos(w, d->e[i].after, d->e[i].x, d->e[i].y, d->e[i].cx, d->e[i].cy, d->e[i].flags); }
    free(d->e); free(d);
    GRET(1);
}
RT_GUI_API(rt_api_bring_window_to_top) {
    RtWnd *w = rt_wnd(GA(0));
    if (!w) { g_last_error = 1400; GRET(0); return; }
    rt_wnd_set_pos(w, 0, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    GRET(1);
}

RT_GUI_API(rt_api_get_window_rect) {
    RtWnd *w = rt_wnd(GA(0));
    if (!w || !GP(1)) { g_last_error = w ? 87 : 1400; GRET(0); return; }
    RtRect r = w->wr;
    if (rt_wnd_is_child(w)) {
        int x = 0, y = 0;
        RtWnd *p = rt_wnd(w->parent);
        if (p) rt_wnd_client_to_screen(p, &x, &y);
        r = rt_rect_offset(r, x, y);
    }
    rt_rect_write(GP(1), r);
    GRET(1);
}
RT_GUI_API(rt_api_get_client_rect) {
    RtWnd *w = rt_wnd(GA(0));
    if (!w || !GP(1)) { g_last_error = w ? 87 : 1400; GRET(0); return; }
    rt_rect_write(GP(1), rt_rect(0, 0, w->cr.r - w->cr.l, w->cr.b - w->cr.t));
    GRET(1);
}
static bool rt_adjust_window_rect(uint8_t *rc, uint32_t style, bool menu, uint32_t ex) {
    (void)menu; /* the menu bar is the Mac's, outside the window */
    if (!rc) { g_last_error = 87; return false; }
    RtRect r = rt_rect_read(rc);
    if (style & WS_CHILD) {
        int b = rt_wnd_border(style, ex);
        r = rt_rect(r.l - b, r.t - b - rt_wnd_child_caption(style, ex), r.r + b, r.b + b);
    } else {
        r.t -= rt_gui_caption_height(style | ((style & WS_POPUP) ? 0 : WS_CAPTION), ex);
    }
    if (style & WS_VSCROLL) r.r += 17;
    if (style & WS_HSCROLL) r.b += 17;
    rt_rect_write(rc, r);
    return true;
}
RT_GUI_API(rt_api_adjust_window_rect) { GRET(rt_adjust_window_rect(GP(0), GU(1), GI(2) != 0, 0)); }
RT_GUI_API(rt_api_adjust_window_rect_ex) { GRET(rt_adjust_window_rect(GP(0), GU(1), GI(2) != 0, GU(3))); }
RT_GUI_API(rt_api_adjust_window_rect_ex_for_dpi) { GRET(rt_adjust_window_rect(GP(0), GU(1), GI(2) != 0, GU(3))); }

static bool rt_client_to_screen_pt(uint64_t hwnd, int32_t *pt, int sign) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w || !pt) { g_last_error = 1400; return false; }
    int x = 0, y = 0;
    rt_wnd_client_to_screen(w, &x, &y);
    pt[0] += sign * x; pt[1] += sign * y;
    return true;
}
RT_GUI_API(rt_api_client_to_screen) { GRET(rt_client_to_screen_pt(GA(0), (int32_t *)GP(1), 1)); }
RT_GUI_API(rt_api_screen_to_client) { GRET(rt_client_to_screen_pt(GA(0), (int32_t *)GP(1), -1)); }
RT_GUI_API(rt_api_map_window_points) {
    int fx = 0, fy = 0, tx = 0, ty = 0;
    RtWnd *a = rt_wnd(GA(0)), *b = rt_wnd(GA(1));
    if (GA(0) && !a) { g_last_error = 1400; GRET(0); return; }
    if (GA(1) && !b) { g_last_error = 1400; GRET(0); return; }
    if (a) rt_wnd_client_to_screen(a, &fx, &fy);
    if (b) rt_wnd_client_to_screen(b, &tx, &ty);
    int dx = fx - tx, dy = fy - ty;
    int32_t *p = (int32_t *)GP(2);
    for (uint32_t i = 0; p && i < GU(3); i++) { p[2 * i] += dx; p[2 * i + 1] += dy; }
    g_last_error = 0;
    GRET(RT_MAKELONG(dx, dy));
}

RT_GUI_API(rt_api_get_parent) {
    RtWnd *w = rt_wnd(GA(0));
    if (!w) { g_last_error = 1400; GRET(0); return; }
    GRET(rt_wnd_is_child(w) ? w->parent : w->owner);
}
RT_GUI_API(rt_api_get_ancestor) {
    RtWnd *w = rt_wnd(GA(0));
    if (!w) { g_last_error = 1400; GRET(0); return; }
    uint32_t flags = GU(1);
    if (flags == 1) GRET(rt_wnd_is_child(w) ? w->parent : g_desktop_hwnd);   /* GA_PARENT */
    else if (flags == 2) { RtWnd *t = rt_wnd_top(w); GRET(t ? t->hwnd : 0); } /* GA_ROOT */
    else { RtWnd *t = rt_wnd_top(w); int g = 0; while (t && t->owner && rt_wnd(t->owner) && g++ < 32) t = rt_wnd(t->owner); GRET(t ? t->hwnd : 0); } /* GA_ROOTOWNER */
}
/* SetParent's work: `np` (0 or the desktop for none) becomes the parent. Returns the old one. */
static uint64_t rt_wnd_set_parent(RtWnd *w, uint64_t np) {
    uint64_t old = rt_wnd_is_child(w) ? w->parent : g_desktop_hwnd;
    rt_wnd_lock();
    rt_wnd_unlink(w);
    if (np && np != g_desktop_hwnd) { w->parent = np; w->style |= WS_CHILD; w->style &= ~WS_POPUP; }
    else { w->parent = 0; w->style &= ~WS_CHILD; }
    rt_wnd_link(w, -1);
    rt_wnd_unlock();
    rt_wnd_invalidate(w, NULL, true, true);
    return old;
}
RT_GUI_API(rt_api_set_parent) {
    RtWnd *w = rt_wnd(GA(0));
    uint64_t np = GA(1);
    if (!w || (np && np != g_desktop_hwnd && !rt_wnd(np))) { g_last_error = 1400; GRET(0); return; }
    /* the window can't become a child of itself or of one of its descendants */
    for (RtWnd *p = rt_wnd(np); p; p = rt_wnd_is_child(p) ? rt_wnd(p->parent) : NULL)
        if (p == w) { g_last_error = 87; GRET(0); return; }
    GRET(rt_wnd_set_parent(w, np));
}
RT_GUI_API(rt_api_get_window) { GRET(rt_wnd_get_rel(GA(0), GI(1))); }
RT_GUI_API(rt_api_get_top_window) {
    if (!GA(0)) { uint64_t t[1]; GRET(rt_wnd_toplevels(t, 1) ? t[0] : 0); return; }
    GRET(rt_wnd_get_rel(GA(0), 5));
}
RT_GUI_API(rt_api_get_next_window) { GRET(rt_wnd_get_rel(GA(0), GU(1) == 2 ? 2 : 3)); }
RT_GUI_API(rt_api_get_desktop_window) { GRET(g_desktop_hwnd); }
RT_GUI_API(rt_api_get_shell_window) { GRET(0); }
RT_GUI_API(rt_api_is_window) { GRET(rt_wnd(GA(0)) != NULL || (GA(0) && GA(0) == g_desktop_hwnd)); }
RT_GUI_API(rt_api_is_window_visible) { RtWnd *w = rt_wnd(GA(0)); GRET(w && rt_wnd_visible(w) ? 1 : (w && (w->style & WS_VISIBLE) && w->minimized && !rt_wnd_is_child(w))); }
/* the style too: a window created with WS_MINIMIZE is iconic before it is first shown */
RT_GUI_API(rt_api_is_iconic) { RtWnd *w = rt_wnd(GA(0)); GRET(w && (w->minimized || (w->style & WS_MINIMIZE))); }
RT_GUI_API(rt_api_is_zoomed) { RtWnd *w = rt_wnd(GA(0)); GRET(w && w->maximized); }
RT_GUI_API(rt_api_is_window_enabled) { RtWnd *w = rt_wnd(GA(0)); GRET(w && !(w->style & WS_DISABLED)); }
RT_GUI_API(rt_api_is_window_unicode) { RtWnd *w = rt_wnd(GA(0)); GRET(w && w->unicode); }
RT_GUI_API(rt_api_is_child) { GRET(GA(0) != GA(1) && rt_wnd(GA(1)) && rt_wnd_is_descendant(GA(1), GA(0)) && rt_wnd_is_child(rt_wnd(GA(1)))); }
RT_GUI_API(rt_api_enable_window) {
    RtWnd *w = rt_wnd(GA(0));
    if (!w) { g_last_error = 1400; GRET(0); return; }
    bool was_disabled = (w->style & WS_DISABLED) != 0;
    bool enable = GI(1) != 0;
    if (enable == was_disabled) {
        if (enable) w->style &= ~WS_DISABLED; else w->style |= WS_DISABLED;
        if (!enable && g_focus && rt_wnd_is_descendant(g_focus, GA(0))) rt_wnd_set_focus(0);
        if (!enable && g_capture == GA(0)) g_capture = 0;
        rt_msg_send(GA(0), WM_ENABLE, enable, 0, true);
        w = rt_wnd(GA(0));
        if (w) rt_wnd_invalidate(w, NULL, true, false);
    }
    GRET(was_disabled);
}

RT_GUI_API(rt_api_get_window_long_ptr_a) { GRET(rt_wnd_get_long(GA(0), GI(1), 8, false)); }
RT_GUI_API(rt_api_get_window_long_ptr_w) { GRET(rt_wnd_get_long(GA(0), GI(1), 8, true)); }
RT_GUI_API(rt_api_set_window_long_ptr_a) { GRET(rt_wnd_set_long(GA(0), GI(1), GA(2), 8, false)); }
RT_GUI_API(rt_api_set_window_long_ptr_w) { GRET(rt_wnd_set_long(GA(0), GI(1), GA(2), 8, true)); }
RT_GUI_API(rt_api_get_window_long_a) { GRET((uint32_t)rt_wnd_get_long(GA(0), GI(1), 4, false)); }
RT_GUI_API(rt_api_get_window_long_w) { GRET((uint32_t)rt_wnd_get_long(GA(0), GI(1), 4, true)); }
RT_GUI_API(rt_api_set_window_long_a) { GRET((uint32_t)rt_wnd_set_long(GA(0), GI(1), (uint64_t)(int64_t)GI(2), 4, false)); }
RT_GUI_API(rt_api_set_window_long_w) { GRET((uint32_t)rt_wnd_set_long(GA(0), GI(1), (uint64_t)(int64_t)GI(2), 4, true)); }
RT_GUI_API(rt_api_get_window_word) { GRET((uint16_t)rt_wnd_get_long(GA(0), GI(1), 2, true)); }
RT_GUI_API(rt_api_set_window_word) { GRET((uint16_t)rt_wnd_set_long(GA(0), GI(1), (uint16_t)GA(2), 2, true)); }
RT_GUI_API(rt_api_get_dlg_ctrl_id) {
    RtWnd *w = rt_wnd(GA(0));
    if (!w) { g_last_error = 1400; GRET(0); return; }
    GRET(rt_wnd_is_child(w) ? (uint32_t)w->id : 0);
}
RT_GUI_API(rt_api_get_window_thread_process_id) {
    RtWnd *w = rt_wnd(GA(0));
    if (!w) { g_last_error = 1400; GRET(0); return; }
    if (GP(1)) { uint32_t pid = (uint32_t)getpid(); memcpy(GP(1), &pid, 4); }
    GRET(w->tid);
}

/* Text: through WM_SETTEXT / WM_GETTEXT, as on Windows (controls answer them themselves). */
RT_GUI_API(rt_api_set_window_text_a) { GRET(rt_msg_send(GA(0), WM_SETTEXT, 0, GA(1), false)); }
RT_GUI_API(rt_api_set_window_text_w) { GRET(rt_msg_send(GA(0), WM_SETTEXT, 0, GA(1), true)); }
RT_GUI_API(rt_api_get_window_text_a) {
    if (!rt_wnd(GA(0))) { g_last_error = 1400; if (GP(1) && GI(2) > 0) *(char *)GP(1) = 0; GRET(0); return; }
    if (!GP(1) || GI(2) <= 0) { GRET(0); return; }
    GRET(rt_msg_send(GA(0), WM_GETTEXT, (uint64_t)GI(2), GA(1), false));
}
RT_GUI_API(rt_api_get_window_text_w) {
    if (!rt_wnd(GA(0))) { g_last_error = 1400; if (GP(1) && GI(2) > 0) *(uint16_t *)GP(1) = 0; GRET(0); return; }
    if (!GP(1) || GI(2) <= 0) { GRET(0); return; }
    GRET(rt_msg_send(GA(0), WM_GETTEXT, (uint64_t)GI(2), GA(1), true));
}
RT_GUI_API(rt_api_get_window_text_length_a) { GRET(rt_msg_send(GA(0), WM_GETTEXTLENGTH, 0, 0, false)); }
RT_GUI_API(rt_api_get_window_text_length_w) { GRET(rt_msg_send(GA(0), WM_GETTEXTLENGTH, 0, 0, true)); }
RT_GUI_API(rt_api_internal_get_window_text) { RtWnd *w = rt_wnd(GA(0)); GRET(w ? rt_gui_copy_w((uint16_t *)GP(1), GI(2), w->text) : 0); }

/* FindWindow(Ex) */
static uint64_t rt_find_window(uint64_t parent, uint64_t after, uint64_t cls, uint64_t title, bool wide) {
    uint16_t *wc = rt_arg_wstr(cls, wide), *wt = rt_arg_wstr(title, wide);
    uint64_t list[2048];
    int n = parent && parent != g_desktop_hwnd ? rt_wnd_children(parent, list, 2048, false) : rt_wnd_toplevels(list, 2048);
    int start = 0;
    if (after) { for (int i = 0; i < n; i++) if (list[i] == after) { start = i + 1; break; } }
    uint64_t r = 0;
    for (int i = start; i < n && !r; i++) {
        RtWnd *w = rt_wnd(list[i]);
        if (!w) continue;
        RtClass *k = &g_classes[w->cls];
        if (cls && (wc ? rt_wcsicmp16(k->name, wc) != 0 : k->atom != (uint16_t)cls)) continue;
        if (title && wt && rt_wcsicmp16(w->text, wt) != 0) continue;
        r = list[i];
    }
    free(wc); free(wt);
    if (!r) g_last_error = 1400;
    return r;
}
RT_GUI_API(rt_api_find_window_a) { GRET(rt_find_window(0, 0, GA(0), GA(1), false)); }
RT_GUI_API(rt_api_find_window_w) { GRET(rt_find_window(0, 0, GA(0), GA(1), true)); }
RT_GUI_API(rt_api_find_window_ex_a) { GRET(rt_find_window(GA(0), GA(1), GA(2), GA(3), false)); }
RT_GUI_API(rt_api_find_window_ex_w) { GRET(rt_find_window(GA(0), GA(1), GA(2), GA(3), true)); }

RT_GUI_API(rt_api_enum_windows) {
    uint64_t list[2048];
    int n = rt_wnd_toplevels(list, 2048);
    uint64_t fn = GA(0), lp = GA(1);
    for (int i = 0; i < n; i++) if (rt_wnd(list[i]) && !rt_gui_call2(fn, list[i], lp)) break;
    GRET(1);
}
RT_GUI_API(rt_api_enum_child_windows) {
    uint64_t *list = (uint64_t *)rt_gui_xalloc(sizeof(uint64_t) * 8192);
    int n = GA(0) ? rt_wnd_children(GA(0), list, 8192, true) : rt_wnd_toplevels(list, 8192);
    uint64_t fn = GA(1), lp = GA(2);
    for (int i = 0; i < n; i++) if (rt_wnd(list[i]) && !rt_gui_call2(fn, list[i], lp)) break;
    free(list);
    GRET(1);
}
RT_GUI_API(rt_api_enum_thread_windows) {
    uint64_t list[2048];
    int n = rt_wnd_toplevels(list, 2048);
    uint32_t tid = GU(0);
    bool any = false;
    for (int i = 0; i < n; i++) {
        RtWnd *w = rt_wnd(list[i]);
        if (!w || w->tid != tid) continue;
        any = true;
        if (!rt_gui_call2(GA(1), list[i], GA(2))) break;
    }
    GRET(any);
}

/* properties */
static uint64_t rt_prop_arg(uint64_t p, bool wide, uint16_t **owned) {
    *owned = NULL;
    if (RT_IS_INTRES(p)) return p;
    *owned = rt_arg_wstr(p, wide);
    return 0;
}
RT_GUI_API(rt_api_set_prop_a) { uint16_t *n; uint64_t a = rt_prop_arg(GA(1), false, &n); if (n) { uint16_t at = rt_global_atom_add(n); if (at) a = at; } GRET(rt_prop_set(GA(0), n, (uint16_t)a, GA(2))); free(n); }
RT_GUI_API(rt_api_set_prop_w) { uint16_t *n; uint64_t a = rt_prop_arg(GA(1), true, &n); if (n) { uint16_t at = rt_global_atom_add(n); if (at) a = at; } GRET(rt_prop_set(GA(0), n, (uint16_t)a, GA(2))); free(n); }
RT_GUI_API(rt_api_get_prop_a) { uint16_t *n; uint64_t a = rt_prop_arg(GA(1), false, &n); GRET(rt_prop_get(GA(0), n, (uint16_t)a, false)); free(n); }
RT_GUI_API(rt_api_get_prop_w) { uint16_t *n; uint64_t a = rt_prop_arg(GA(1), true, &n); GRET(rt_prop_get(GA(0), n, (uint16_t)a, false)); free(n); }
RT_GUI_API(rt_api_remove_prop_a) { uint16_t *n; uint64_t a = rt_prop_arg(GA(1), false, &n); GRET(rt_prop_get(GA(0), n, (uint16_t)a, true)); free(n); }
RT_GUI_API(rt_api_remove_prop_w) { uint16_t *n; uint64_t a = rt_prop_arg(GA(1), true, &n); GRET(rt_prop_get(GA(0), n, (uint16_t)a, true)); free(n); }
/* EnumProps(hwnd, func) and EnumPropsEx(hwnd, func, lParam): the callback gets each property
   once, a string property by name and an integer atom as the atom, and stops the walk by
   returning FALSE. The properties are copied first, so the callback may remove them. Returns the
   callback's last result, or -1 for a window without properties.
   shortcut: the callback gets host strings, so x86 guests have no adapter for these yet. */
typedef struct { uint16_t atom; uint16_t *name; uint64_t data; } RtPropCopy;
static int32_t rt_enum_props(uint64_t hwnd, uint64_t fn, bool ex, uint64_t lparam, bool wide) {
    rt_wnd_lock();
    RtWnd *w = rt_wnd(hwnd);
    if (!w) { rt_wnd_unlock(); g_last_error = 1400; return -1; }
    int n = 0;
    for (RtProp *p = w->props; p; p = p->next) n++;
    RtPropCopy *items = n ? (RtPropCopy *)rt_gui_xalloc((size_t)n * sizeof(RtPropCopy)) : NULL;
    int k = 0;
    for (RtProp *p = w->props; p; p = p->next, k++) {
        items[k].atom = p->atom;
        items[k].name = p->name ? rt_gui_wdup(p->name, -1) : NULL;
        items[k].data = p->data;
    }
    rt_wnd_unlock();
    int32_t r = -1;
    for (int i = 0; i < n; i++) {
        uint16_t buf[256];
        const uint16_t *name = items[i].name;
        if (!name && items[i].atom >= 0xC000 && rt_global_atom_name(items[i].atom, buf, 256) > 0) name = buf;
        char *narrow = (name && !wide) ? rt_gui_w2a(name, -1) : NULL;
        uint64_t sarg = !name ? (uint64_t)items[i].atom : wide ? (uint64_t)(uintptr_t)name : (uint64_t)(uintptr_t)narrow;
        uint64_t args[4] = { hwnd, sarg, items[i].data, lparam };
        r = (int32_t)rt_gui_call(fn, ex ? 4 : 3, args);
        free(narrow);
        if (!r) break;
    }
    for (int i = 0; i < n; i++) free(items[i].name);
    free(items);
    return r;
}
RT_GUI_API(rt_api_enum_props_a) { GRETI(rt_enum_props(GA(0), GA(1), false, 0, false)); }
RT_GUI_API(rt_api_enum_props_w) { GRETI(rt_enum_props(GA(0), GA(1), false, 0, true)); }
RT_GUI_API(rt_api_enum_props_ex_a) { GRETI(rt_enum_props(GA(0), GA(1), true, GA(2), false)); }
RT_GUI_API(rt_api_enum_props_ex_w) { GRETI(rt_enum_props(GA(0), GA(1), true, GA(2), true)); }

/* WINDOWPLACEMENT */
RT_GUI_API(rt_api_get_window_placement) {
    RtWnd *w = rt_wnd(GA(0));
    uint8_t *p = GP(1);
    if (!w || !p) { g_last_error = w ? 87 : 1400; GRET(0); return; }
    uint32_t len = 44, flags = 0, show = w->minimized ? 2 : w->maximized ? 3 : ((w->style & WS_VISIBLE) ? 1 : 0);
    memcpy(p, &len, 4); memcpy(p + 4, &flags, 4); memcpy(p + 8, &show, 4);
    int32_t pts[4] = { -1, -1, -1, -1 };
    memcpy(p + 12, pts, 16);
    RtRect n = (w->maximized && !rt_rect_empty(w->normal_rect)) ? w->normal_rect : w->wr;
    rt_rect_write(p + 28, n);
    GRET(1);
}
RT_GUI_API(rt_api_set_window_placement) {
    RtWnd *w = rt_wnd(GA(0));
    const uint8_t *p = GP(1);
    if (!w || !p) { g_last_error = w ? 87 : 1400; GRET(0); return; }
    uint32_t show; memcpy(&show, p + 8, 4);
    RtRect n = rt_rect_read(p + 28);
    w->normal_rect = n;
    if (show != 3) rt_wnd_set_pos(w, 0, n.l, n.t, n.r - n.l, n.b - n.t, SWP_NOZORDER | SWP_NOACTIVATE);
    if (show) rt_wnd_show(w, (int)show);
    /* maximizing saved the current rectangle as the one to restore; the placement's wins */
    if (show == 3 && (w = rt_wnd(GA(0))) != NULL) w->normal_rect = n;
    GRET(1);
}

/* The deepest visible window at screen point (x, y), or 0. */
static uint64_t rt_window_from_point(int32_t x, int32_t y) {
    uint64_t tops[512]; int n = rt_wnd_toplevels(tops, 512);
    uint64_t r = 0;
    for (int i = 0; i < n && !r; i++) {
        RtWnd *w = rt_wnd(tops[i]);
        if (!w || !rt_wnd_visible(w) || !rt_rect_has(w->wr, x, y)) continue;
        uint64_t cur = tops[i];
        for (int g = 0; g < 64; g++) {
            RtWnd *cw = rt_wnd(cur);
            int cx = 0, cy = 0; rt_wnd_client_to_screen(cw, &cx, &cy);
            uint64_t ch = rt_wnd_child_at(cw, x - cx, y - cy, true, false, false);
            if (!ch) break;
            cur = ch;
        }
        r = cur;
    }
    return r;
}
RT_GUI_API(rt_api_window_from_point) { GRET(rt_window_from_point((int32_t)(GA(0) & 0xFFFFFFFFu), (int32_t)(GA(0) >> 32))); }
static uint64_t rt_child_from_point(uint64_t parent, int32_t x, int32_t y, uint32_t flags) {
    RtWnd *w = rt_wnd(parent);
    if (!w) return 0;
    if (!rt_rect_has(rt_rect(0, 0, w->cr.r - w->cr.l, w->cr.b - w->cr.t), x, y)) return 0;
    uint64_t c = rt_wnd_child_at(w, x, y, (flags & 1u) != 0, (flags & 2u) != 0, (flags & 4u) != 0);
    return c ? c : parent;
}
RT_GUI_API(rt_api_child_window_from_point) { GRET(rt_child_from_point(GA(0), (int32_t)(GA(1) & 0xFFFFFFFFu), (int32_t)(GA(1) >> 32), 0)); }
RT_GUI_API(rt_api_child_window_from_point_ex) { GRET(rt_child_from_point(GA(0), (int32_t)(GA(1) & 0xFFFFFFFFu), (int32_t)(GA(1) >> 32), GU(2))); }
RT_GUI_API(rt_api_real_child_window_from_point) { GRET(rt_child_from_point(GA(0), (int32_t)(GA(1) & 0xFFFFFFFFu), (int32_t)(GA(1) >> 32), 1)); }

RT_GUI_API(rt_api_call_window_proc_a) {
    uint64_t proc = GA(0);
    RtWnd *w = rt_wnd(GA(1));
    bool pu = w ? w->unicode : false;
    /* the procedure's character set: a builtin is Unicode; a guest procedure is taken as the
       window's (SetWindowLongPtrA/W record it) */
    if (rt_builtin_proc_fn(proc)) pu = true;
    else pu = false;
    GRET(rt_call_proc_conv(proc, pu, GA(1), GU(2), GA(3), GA(4), false));
}
RT_GUI_API(rt_api_call_window_proc_w) {
    uint64_t proc = GA(0);
    bool pu = rt_builtin_proc_fn(proc) ? true : true;
    GRET(rt_call_proc_conv(proc, pu, GA(1), GU(2), GA(3), GA(4), true));
}
RT_GUI_API(rt_api_def_window_proc_a) { GRET(rt_def_window_proc(GA(0), GU(1), GA(2), GA(3), false)); }
RT_GUI_API(rt_api_def_window_proc_w) { GRET(rt_def_window_proc(GA(0), GU(1), GA(2), GA(3), true)); }

RT_GUI_API(rt_api_flash_window) { GRET(rt_wnd(GA(0)) && GA(0) == g_active); }
RT_GUI_API(rt_api_flash_window_ex) {
#ifdef __APPLE__
    if (!rt_gui_headless()) dispatch_async(dispatch_get_main_queue(), ^{ [NSApp requestUserAttention:NSInformationalRequest]; });
#endif
    GRET(0);
}
RT_GUI_API(rt_api_get_last_active_popup) { GRET(GA(0)); }
RT_GUI_API(rt_api_lock_window_update) { GRET(1); }
RT_GUI_API(rt_api_set_window_rgn) {
    /* shortcut: window shapes are not applied; the window stays rectangular. Upgrade with an
       NSWindow mask when an app depends on its shape. */
    /* the system owns the region only when the call succeeds */
    if (!rt_wnd(GA(0))) { g_last_error = 1400; GRET(0); return; }
    if (GA(1)) rt_gdi_delete(GA(1));
    GRET(1);
}
RT_GUI_API(rt_api_get_window_rgn) { GRET(0); /* ERROR: no region set */ }
RT_GUI_API(rt_api_set_layered_window_attributes) {
#ifdef __APPLE__
    RtWnd *w = rt_wnd(GA(0));
    if (w && w->ns_window && (GU(3) & 2u)) {
        double a = (uint8_t)GU(2) / 255.0;
        void *nw = w->ns_window;
        dispatch_async(dispatch_get_main_queue(), ^{ [(__bridge NSWindow *)nw setAlphaValue:a]; });
    }
#endif
    GRET(rt_wnd(GA(0)) != NULL);
}

/* ---- messages ---- */
RT_GUI_API(rt_api_get_message) {
    uint8_t *m = GP(0);
    if (!m) { g_last_error = 87; c->rax = (uint64_t)-1LL; return; }
    if (GA(1) && GA(1) != (uint64_t)-1 && !rt_wnd(GA(1))) { g_last_error = 1400; c->rax = (uint64_t)-1LL; return; }
    GRET(rt_get_message(m, GA(1), GU(2), GU(3)) ? 1 : 0);
}
RT_GUI_API(rt_api_peek_message) {
    uint8_t *m = GP(0);
    if (!m) { g_last_error = 87; GRET(0); return; }
    GRET(rt_peek_message(m, GA(1), GU(2), GU(3), GU(4)));
}
RT_GUI_API(rt_api_translate_message) { GRET(rt_translate_message(GP(0))); }
RT_GUI_API(rt_api_dispatch_message_a) { GRET(rt_dispatch_message(GP(0), false)); }
RT_GUI_API(rt_api_dispatch_message_w) { GRET(rt_dispatch_message(GP(0), true)); }
RT_GUI_API(rt_api_send_message_a) { GRET(rt_msg_send(GA(0), GU(1), GA(2), GA(3), false)); }
RT_GUI_API(rt_api_send_message_w) { GRET(rt_msg_send(GA(0), GU(1), GA(2), GA(3), true)); }
static uint64_t rt_send_timeout(CpuState *c, bool wide) {
    bool to = false;
    uint32_t ms = GU(5);
    uint64_t r = rt_msg_send_ex(GA(0), GU(1), GA(2), GA(3), wide, ms ? ms : 1, &to, (GU(4) & 0x1u) != 0); /* SMTO_BLOCK */
    if (GP(6)) memcpy(GP(6), &r, 8);
    return (to || (!rt_wnd(GA(0)) && GA(0) != 0xFFFFu)) ? 0 : 1;
}
RT_GUI_API(rt_api_send_message_timeout_a) { GRET(rt_send_timeout(c, false)); }
RT_GUI_API(rt_api_send_message_timeout_w) { GRET(rt_send_timeout(c, true)); }
RT_GUI_API(rt_api_send_notify_message_a) { GRET(rt_msg_send_notify(GA(0), GU(1), GA(2), GA(3), false, 0, 0)); }
RT_GUI_API(rt_api_send_notify_message_w) { GRET(rt_msg_send_notify(GA(0), GU(1), GA(2), GA(3), true, 0, 0)); }
RT_GUI_API(rt_api_send_message_callback_a) { GRET(rt_msg_send_notify(GA(0), GU(1), GA(2), GA(3), false, GA(4), GA(5))); }
RT_GUI_API(rt_api_send_message_callback_w) { GRET(rt_msg_send_notify(GA(0), GU(1), GA(2), GA(3), true, GA(4), GA(5))); }
RT_GUI_API(rt_api_post_message) {
    uint32_t m = GU(1);
    if (rt_msg_sync_only(m)) { GRET(0); return; }
    GRET(rt_msg_post(GA(0), m, GA(2), GA(3)));
}
/* SetWindowCompositionAttribute(hwnd, WINDOWCOMPOSITIONATTRIBDATA *): { Attrib, pvData, cbData }.
   Windows draw the classic light way, so asking for light colours (WCA_USEDARKMODECOLORS 26 with
   FALSE) is what happens already; anything else fails with ERROR_NOT_SUPPORTED. */
RT_GUI_API(rt_api_set_window_composition_attribute) {
    uint8_t *d = GP(1);
    if (!rt_wnd(GA(0))) { g_last_error = 1400; GRET(0); return; }
    if (!d) { g_last_error = 87; GRET(0); return; }
    uint32_t attr, cb; uint64_t pv;
    memcpy(&attr, d, 4); memcpy(&pv, d + 8, 8); memcpy(&cb, d + 16, 4);
    uint32_t on = 0;
    if (pv && cb >= 4) memcpy(&on, (void *)(uintptr_t)pv, 4);
    if (attr == 26 && pv && cb >= 4 && !on) { GRET(1); return; }
    g_last_error = 50; GRET(0);
}
/* LockSetForegroundWindow(uLockCode): LSFW_LOCK 1 or LSFW_UNLOCK 2. No other process can take the
   foreground from a converted app, so there is nothing to lock out. */
RT_GUI_API(rt_api_lock_set_foreground_window) {
    if (GU(0) != 1u && GU(0) != 2u) { g_last_error = 87; GRET(0); return; }
    GRET(1);
}
RT_GUI_API(rt_api_post_thread_message) {
    if (rt_msg_sync_only(GU(1))) { GRET(0); return; }
    RtQueue *q = rt_queue_of(GU(0), false);
    if (!q) { g_last_error = 1444; GRET(0); return; } /* ERROR_INVALID_THREAD_ID */
    GRET(rt_msg_post_to(q, 0, GU(1), GA(2), GA(3), false));
}
/* CallMsgFilter(MSG *, nCode): the thread's WH_SYSMSGFILTER hooks, then its WH_MSGFILTER hooks.
   TRUE when one of them handled the message. */
RT_GUI_API(rt_api_call_msg_filter) {
    uint64_t m = GA(0);
    int code = GI(1);
    if (rt_hook_any(6) && rt_hook_call(6, code, 0, m, NULL, NULL)) { GRET(1); return; }
    GRET(rt_hook_any(-1) && rt_hook_call(-1, code, 0, m, NULL, NULL) ? 1 : 0);
}

/* ---- window station ----
   The process runs in one window station, WinSta0, whose handle GetProcessWindowStation
   returns; GetUserObjectInformation describes it. It is visible (WSF_VISIBLE) when there is a
   window server to show windows on: not in a headless run, and not in a process outside the
   logged-in user's graphical session (one started over SSH, say). A program that checks before
   showing a message box (as the C runtime does) then writes to the console. */
static bool rt_gui_window_server(void) {
#ifdef __APPLE__
    if (rt_gui_headless()) return false;
    static int s = -1;
    if (s < 0) {
        CFDictionaryRef d = CGSessionCopyCurrentDictionary();
        s = d != NULL;
        if (d) CFRelease(d);
    }
    return s == 1;
#else
    return false;
#endif
}
#define RT_HWINSTA 0x7F000C04u
#define RT_HDESK 0x7F000C08u /* the desktop "Default" in WinSta0, every thread's */
RT_GUI_API(rt_api_get_process_window_station) { GRET(RT_HWINSTA); }
/* GetThreadDesktop(tid) for the calling thread, the main thread or a CreateThread thread that
   has not ended.
   shortcut: another thread made outside CreateThread counts only for itself; track those
   threads when a program asks about one. */
RT_GUI_API(rt_api_get_thread_desktop) {
    uint32_t tid = GU(0);
    bool live = tid && (tid == (uint32_t)rt_thread_id() || tid == g_main_tid);
#ifdef RT_MAX_THREADS
    pthread_mutex_lock(&g_threads_mu);
    for (size_t i = 0; tid && i < RT_MAX_THREADS && !live; i++)
        live = g_threads[i].in_use && !g_threads[i].finished && g_threads[i].win_tid == tid;
    pthread_mutex_unlock(&g_threads_mu);
#endif
    if (!live) { g_last_error = 87; GRET(0); return; }
    GRET(RT_HDESK);
}
/* GetUserObjectInformation(hObj, nIndex, pvInfo, nLength, lpnLengthNeeded) */
static uint64_t rt_user_object_info(uint64_t h, int index, uint8_t *out, uint32_t len, uint8_t *needed, bool wide) {
    bool desk = (uint32_t)h == RT_HDESK;
    if (((uint32_t)h != RT_HWINSTA && !desk) || (h >> 32)) { g_last_error = 6; return 0; } /* ERROR_INVALID_HANDLE */
    uint8_t buf[64];
    uint32_t n;
    const char *text = NULL;
    switch (index) {
    case 1: { /* UOI_FLAGS: USEROBJECTFLAGS { fInherit, fReserved, dwFlags } */
        uint32_t f[3] = { 0, 0, rt_gui_window_server() ? 1u : 0u }; /* WSF_VISIBLE */
        memcpy(buf, f, 12); n = 12;
        break;
    }
    case 2: text = desk ? "Default" : "WinSta0"; break;       /* UOI_NAME */
    case 3: text = desk ? "Desktop" : "WindowStation"; break; /* UOI_TYPE */
    case 4: n = 0; break;                  /* UOI_USER_SID: no user is tied to it */
    default: g_last_error = 87; return 0;
    }
    if (text) {
        size_t k = strlen(text) + 1;
        if (wide) { for (size_t i = 0; i < k; i++) { uint16_t u = (uint8_t)text[i]; memcpy(buf + 2 * i, &u, 2); } n = (uint32_t)(2 * k); }
        else { memcpy(buf, text, k); n = (uint32_t)k; }
    }
    if (needed) memcpy(needed, &n, 4);
    if (n > len || (n && !out)) { g_last_error = 122; return 0; } /* ERROR_INSUFFICIENT_BUFFER */
    if (n) memcpy(out, buf, n);
    return 1;
}
RT_GUI_API(rt_api_get_user_object_information_a) { GRET(rt_user_object_info(GA(0), GI(1), GP(2), GU(3), GP(4), false)); }
RT_GUI_API(rt_api_get_user_object_information_w) { GRET(rt_user_object_info(GA(0), GI(1), GP(2), GU(3), GP(4), true)); }

/* EnumDisplayDevices(lpDevice, iDevNum, DISPLAY_DEVICE *, dwFlags): one adapter, \\.\DISPLAY1
   (the one monitor GetMonitorInfo reports), with one monitor on it. DISPLAY_DEVICE: cb,
   DeviceName[32], DeviceString[128], StateFlags, DeviceID[128], DeviceKey[128] in characters of
   the A or W width; cb has to reach StateFlags, and the IDs are filled when it covers them.
   EDD_GET_DEVICE_INTERFACE_NAME (1) asks for the device interface path in DeviceID instead. */
static bool rt_enum_display_devices(uint64_t device, uint32_t index, uint8_t *dd, uint32_t edd_flags, bool wide) {
    if (!dd) { g_last_error = 87; return false; }
    size_t u = wide ? 2 : 1;
    uint32_t cb; memcpy(&cb, dd, 4);
    size_t off_name = 4, off_str = off_name + 32 * u, off_flags = off_str + 128 * u, off_id = off_flags + 4, off_key = off_id + 128 * u, full = off_key + 128 * u;
    if (cb < off_flags + 4) { g_last_error = 87; return false; }
    char adapter[64] = "";
    if (device) {
        if (wide) { uint16_t *w = rt_arg_wstr(device, true); char *a = rt_gui_w2a(w ? w : (const uint16_t *)u"", -1); snprintf(adapter, sizeof(adapter), "%s", a); free(a); free(w); }
        else snprintf(adapter, sizeof(adapter), "%s", (const char *)(uintptr_t)device);
    }
    const char *name, *desc, *id, *key;
    uint32_t flags;
    if (!adapter[0]) {
        if (index != 0) return false;
        name = "\\\\.\\DISPLAY1"; desc = "Rosettost Display Adapter"; flags = 0x1u | 0x4u; /* ATTACHED_TO_DESKTOP, PRIMARY_DEVICE */
        id = (edd_flags & 1u) ? "\\\\?\\PCI#VEN_0000&DEV_0000#0&0#{5b45201d-f2f2-4f3b-85bb-30ff1f953599}" : "PCI\\VEN_0000&DEV_0000"; key = "\\Registry\\Machine\\System\\CurrentControlSet\\Control\\Video\\{00000000-0000-0000-0000-000000000000}\\0000";
    } else if (strcasecmp(adapter, "\\\\.\\DISPLAY1") == 0) {
        if (index != 0) return false;
        name = "\\\\.\\DISPLAY1\\Monitor0"; desc = "Generic PnP Monitor"; flags = 0x1u | 0x2u; /* DISPLAY_DEVICE_ACTIVE, ATTACHED */
        id = (edd_flags & 1u) ? "\\\\?\\DISPLAY#Default_Monitor#1&0&UID0#{e6f07b5f-ee97-4a90-b076-33f57bf4eaa7}" : "MONITOR\\Default_Monitor"; key = "\\Registry\\Machine\\System\\CurrentControlSet\\Control\\Class\\{4d36e96e-e325-11ce-bfc1-08002be10318}\\0000";
    } else {
        return false;
    }
    const char *const fields[4] = { name, desc, id, key };
    const size_t offs[4] = { off_name, off_str, off_id, off_key }, caps[4] = { 32, 128, 128, 128 };
    for (int f = 0; f < 4; f++) {
        if (f >= 2 && cb < full) break;
        uint8_t *dst = dd + offs[f];
        memset(dst, 0, caps[f] * u);
        for (size_t i = 0; fields[f][i] && i + 1 < caps[f]; i++) {
            if (wide) { uint16_t c16 = (uint8_t)fields[f][i]; memcpy(dst + 2 * i, &c16, 2); } else dst[i] = (uint8_t)fields[f][i];
        }
    }
    memcpy(dd + off_flags, &flags, 4);
    return true;
}
RT_GUI_API(rt_api_enum_display_devices_a) { GRET(rt_enum_display_devices(GA(0), GU(1), GP(2), GU(3), false)); }
RT_GUI_API(rt_api_enum_display_devices_w) { GRET(rt_enum_display_devices(GA(0), GU(1), GP(2), GU(3), true)); }
RT_GUI_API(rt_api_post_quit_message) {
    RtQueue *q = rt_myq();
    pthread_mutex_lock(&g_q_mu);
    q->quit = true; q->quit_code = GI(0);
    rt_queue_wake_locked(q, 0x8u);
    pthread_mutex_unlock(&g_q_mu);
    GRET(0);
}
RT_GUI_API(rt_api_get_message_time) { GRET(rt_myq()->msg_time); }
RT_GUI_API(rt_api_get_message_pos) { RtQueue *q = rt_myq(); GRET(RT_MAKELONG(q->msg_x, q->msg_y)); }
RT_GUI_API(rt_api_get_message_extra_info) { GRET(rt_myq()->extra_info); }
RT_GUI_API(rt_api_set_message_extra_info) { RtQueue *q = rt_myq(); uint64_t o = q->extra_info; q->extra_info = GA(0); GRET(o); }
RT_GUI_API(rt_api_in_send_message) { GRET(rt_myq()->cur_sent != NULL); }
RT_GUI_API(rt_api_in_send_message_ex) { RtQueue *q = rt_myq(); GRET(q->cur_sent ? q->cur_ismex : 0u); /* ISMEX_NOSEND 0 */ }
RT_GUI_API(rt_api_reply_message) { GRET(rt_reply_message(GA(0))); }
RT_GUI_API(rt_api_wait_message) { rt_wait_message(); GRET(1); }
RT_GUI_API(rt_api_get_queue_status) { GRET(rt_queue_status(GU(0))); }
RT_GUI_API(rt_api_get_input_state) { GRET(((rt_queue_status(0x7u) >> 16) & 0x7u) != 0); }
RT_GUI_API(rt_api_register_window_message_a) {
    uint16_t *w = rt_arg_wstr(GA(0), false);
    GRET(w ? rt_global_atom_add(w) : 0);
    free(w);
}
RT_GUI_API(rt_api_register_window_message_w) {
    uint16_t *w = rt_arg_wstr(GA(0), true);
    GRET(w ? rt_global_atom_add(w) : 0);
    free(w);
}

/* MsgWaitForMultipleObjects[Ex]: the queue counts as handle n, so it returns WAIT_OBJECT_0 + n
   when no handle is signaled and the queue holds input that `wake_mask` selects; otherwise it
   behaves like WaitForMultipleObjectsEx. With MWMO_WAITALL it returns once every object is
   signaled and input is queued, and takes no signal before then. Input counts when it is new
   since the queue was last read, or with MWMO_INPUTAVAILABLE when any is queued.
   shortcut: waits in slices of at most 15 ms and checks the queue between them. Upgrade by
   waking the kernel-object wait when a message is queued. */
static uint32_t rt_win_msg_wait(CpuState *c, uint32_t n, const uint64_t *hs, bool wait_all, uint32_t ms, uint32_t wake_mask, uint32_t flags) {
    bool alertable = (flags & 2u) != 0;
    uint64_t deadline = rt_deadline_after_ms(ms);
    if (n > 63) { g_last_error = 87; return RT_WAIT_FAILED; } /* MAXIMUM_WAIT_OBJECTS - 1: the queue takes the last slot */
    if (wait_all && !rt_ko_wait_valid(n, hs, true)) return RT_WAIT_FAILED;
    RtQueue *q = rt_myq();
    for (;;) {
        rt_queue_deliver_sent(q);
        if (q->is_main && rt_platform_active()) rt_platform_pump(0);
        /* The queue and the handles are checked after every slice, the last one included, so
           input or a timer that comes due just before the deadline still counts. */
        bool input = rt_gui_queue_has_input(wake_mask, (flags & 4u) != 0); /* MWMO_INPUTAVAILABLE */
        uint32_t r;
        if (!wait_all) {
            r = rt_ko_wait(c, n, hs, false, 0, alertable); /* signaled handles come first */
            if (r != RT_WAIT_TIMEOUT) return r;
            if (input) return n;
        } else if (input) {
            if (n == 0) return 0;
            r = rt_ko_wait(c, n, hs, true, 0, alertable); /* takes every signal, or none */
            if (r != RT_WAIT_TIMEOUT) return r;
        }
        uint64_t now = rt_monotonic_ns();
        if (now >= deadline) {
            /* Wait-all without input took no look at the handles, so run a queued APC here. */
            if (wait_all && !input && alertable) return rt_ko_wait(c, 0, NULL, false, 0, true);
            return RT_WAIT_TIMEOUT;
        }
        uint64_t left_ms = (deadline - now + 999999ULL) / 1000000ULL;
        uint32_t slice = left_ms > 15 ? 15 : (uint32_t)left_ms;
        /* Wait-all only sleeps here: waiting on its handles would take their signals before
           any input has arrived. */
        r = wait_all ? rt_ko_wait(c, 0, NULL, false, slice, alertable) : rt_ko_wait(c, n, hs, false, slice, alertable);
        if (r != RT_WAIT_TIMEOUT) return r;
    }
}
RT_GUI_API(rt_api_msg_wait_for_multiple_objects) {
    GRET(rt_win_msg_wait(c, GU(0), (const uint64_t *)GP(1), GU(2) != 0, GU(3), GU(4), 0));
}
RT_GUI_API(rt_api_msg_wait_for_multiple_objects_ex) {
    GRET(rt_win_msg_wait(c, GU(0), (const uint64_t *)GP(1), (GU(4) & 1u) != 0, GU(2), GU(3), GU(4)));
}

/* timers */
RT_GUI_API(rt_api_set_timer) { GRET(rt_timer_set(GA(0), GA(1), GU(2), GA(3), false)); }
RT_GUI_API(rt_api_kill_timer) { GRET(rt_timer_kill(GA(0), GA(1), false)); }
RT_GUI_API(rt_api_set_coalescable_timer) { GRET(rt_timer_set(GA(0), GA(1), GU(2), GA(3), false)); }

/* hooks */
RT_GUI_API(rt_api_set_windows_hook_ex_a) { GRET(rt_hook_set(GI(0), GA(1), GA(2), GU(3), false)); }
RT_GUI_API(rt_api_set_windows_hook_ex_w) { GRET(rt_hook_set(GI(0), GA(1), GA(2), GU(3), true)); }
RT_GUI_API(rt_api_unhook_windows_hook_ex) { GRET(rt_hook_unset(GA(0))); }
/* CallNextHookEx(hhk, nCode, wParam, lParam): Win32 ignores hhk, so inside a hook procedure
   the next hook is the one after the procedure running on this thread; the handle only
   matters outside one. */
RT_GUI_API(rt_api_call_next_hook_ex) {
    RtHook *cur = g_hook_ctx ? g_hook_ctx->hook : NULL;
    if (!cur) {
        pthread_mutex_lock(&g_q_mu);
        for (RtHook *h = g_hooks; h; h = h->next) if (h->handle == GA(0)) cur = h;
        pthread_mutex_unlock(&g_q_mu);
    }
    if (!cur) { GRET(0); return; }
#ifdef RT_ARCH_X86
    uint64_t r;
    if (rt_x86_call_next_hook(cur, GI(1), GA(2), GA(3), &r)) { GRET(r); return; }
#endif
    GRET(rt_hook_call(cur->type, GI(1), GA(2), GA(3), cur, NULL));
}

/* ---- painting ---- */
RT_GUI_API(rt_api_begin_paint) { GRET(rt_wnd_begin_paint(GA(0), GP(1))); }
RT_GUI_API(rt_api_end_paint) { rt_wnd_end_paint(GA(0), GP(1)); GRET(1); }
RT_GUI_API(rt_api_get_dc) { GRET(rt_wnd_get_dc(GA(0), false, NULL, false)); }
RT_GUI_API(rt_api_get_window_dc) { GRET(rt_wnd_get_dc(GA(0), true, NULL, false)); }
RT_GUI_API(rt_api_get_dc_ex) {
    /* DCX_WINDOW 1, DCX_INTERSECTRGN 0x80, DCX_EXCLUDERGN 0x40 */
    uint32_t fl = GU(2);
    RtRgn clip; rt_rgn_init(&clip);
    bool use = false;
    if ((fl & 0xC0u) && GA(1)) {
        rt_gdi_lock();
        RtGdiObj *o = rt_gdi_get(GA(1), RT_GO_REGION);
        if (o) { rt_rgn_copy(&clip, &o->rgn); use = true; }
        rt_gdi_unlock();
    }
    uint64_t h = rt_wnd_get_dc(GA(0), (fl & 1u) != 0, (use && (fl & 0x80u)) ? &clip : NULL, false);
    if (h && use && (fl & 0x40u)) {
        rt_gdi_lock();
        RtDC *dc = rt_dc_get(h);
        if (dc) { rt_rgn_sub(&dc->vis, &clip); rt_dc_invalidate_clip(dc); }
        rt_gdi_unlock();
    }
    rt_rgn_free(&clip);
    GRET(h);
}
RT_GUI_API(rt_api_release_dc) { GRET(rt_wnd_release_dc(GA(0), GA(1))); }

static bool g_selftest_worker_flag_set = false;
static void rt_note_worker_invalidate(RtWnd *w) {
#ifdef __APPLE__
    if (w && w->tid != (uint32_t)rt_thread_id() && rt_gui_selftest()) { g_selftest_worker_invalidated = true; g_selftest_worker_flag_set = true; }
#else
    (void)w;
#endif
}
RT_GUI_API(rt_api_invalidate_rect) {
    RtWnd *w = rt_wnd(GA(0));
    if (!GA(0)) { uint64_t t[512]; int n = rt_wnd_toplevels(t, 512); for (int i = 0; i < n; i++) rt_wnd_invalidate(rt_wnd(t[i]), NULL, GI(2) != 0, true); GRET(1); return; }
    if (!w) { g_last_error = 1400; GRET(0); return; }
    RtRect r;
    if (GP(1)) r = rt_rect_read(GP(1));
    rt_note_worker_invalidate(w);
    rt_wnd_invalidate(w, GP(1) ? &r : NULL, GI(2) != 0, false);
    GRET(1);
}
RT_GUI_API(rt_api_invalidate_rgn) {
    RtWnd *w = rt_wnd(GA(0));
    if (!w) { g_last_error = 1400; GRET(0); return; }
    if (!GA(1)) { rt_wnd_invalidate(w, NULL, GI(2) != 0, false); GRET(1); return; }
    rt_gdi_lock();
    RtGdiObj *o = rt_gdi_get(GA(1), RT_GO_REGION);
    RtRgn copy; rt_rgn_init(&copy);
    if (o) rt_rgn_copy(&copy, &o->rgn);
    rt_gdi_unlock();
    for (int i = 0; i < copy.n; i++) rt_wnd_invalidate(w, &copy.r[i], GI(2) != 0, false);
    rt_rgn_free(&copy);
    GRET(1);
}
RT_GUI_API(rt_api_validate_rect) {
    RtWnd *w = rt_wnd(GA(0));
    if (!w) { g_last_error = 1400; GRET(0); return; }
    RtRect r;
    if (GP(1)) r = rt_rect_read(GP(1));
    rt_wnd_validate(w, GP(1) ? &r : NULL);
    GRET(1);
}
RT_GUI_API(rt_api_validate_rgn) {
    RtWnd *w = rt_wnd(GA(0));
    if (!w) { g_last_error = 1400; GRET(0); return; }
    if (!GA(1)) { rt_wnd_validate(w, NULL); GRET(1); return; }
    rt_gdi_lock();
    RtGdiObj *o = rt_gdi_get(GA(1), RT_GO_REGION);
    if (o) { rt_wnd_lock(); rt_rgn_sub(&w->upd, &o->rgn); rt_wnd_unlock(); }
    rt_gdi_unlock();
    GRET(1);
}
RT_GUI_API(rt_api_get_update_rect) {
    RtWnd *w = rt_wnd(GA(0));
    if (!w) { g_last_error = 1400; GRET(0); return; }
    RtRect b = rt_rgn_bounds(&w->upd);
    if (GP(1)) rt_rect_write(GP(1), b);
    if (GI(2) && w->upd.n) {
        /* erase now, as Windows does for bErase */
        if (w->upd_erase) {
            uint64_t hdc = rt_wnd_get_dc(GA(0), false, &w->upd, false);
            if (hdc) {
                /* Cleared first, so an erase the handler asks for (outside this DC's clip)
                   stays pending; put back when the handler didn't erase. */
                w->upd_erase = false;
                bool erased = rt_msg_send(GA(0), WM_ERASEBKGND, hdc, 0, true) != 0;
                w = rt_wnd(GA(0));
                if (w && !erased) w->upd_erase = true;
                rt_wnd_release_dc(GA(0), hdc);
                if (!w) { GRET(0); return; }
            }
        }
    }
    GRET(w->upd.n > 0);
}
RT_GUI_API(rt_api_get_update_rgn) {
    RtWnd *w = rt_wnd(GA(0));
    if (!w) { g_last_error = 1400; GRET(0); return; }
    rt_gdi_lock();
    RtGdiObj *o = rt_gdi_get(GA(1), RT_GO_REGION);
    int k = 0;
    if (o) { rt_rgn_copy(&o->rgn, &w->upd); k = rt_rgn_kind(&o->rgn); }
    rt_gdi_unlock();
    GRET(k);
}
RT_GUI_API(rt_api_redraw_window) {
    RtWnd *w = rt_wnd(GA(0));
    uint32_t fl = GU(3);
    if (!GA(0)) { uint64_t t[1]; if (rt_wnd_toplevels(t, 1)) w = rt_wnd(t[0]); }
    if (!w) { g_last_error = 1400; GRET(0); return; }
    bool children = (fl & 0x80u) != 0; /* RDW_ALLCHILDREN */
    if (fl & 0x1u) {  /* RDW_INVALIDATE */
        RtRect r;
        if (GP(1)) { r = rt_rect_read(GP(1)); rt_wnd_invalidate(w, &r, (fl & 0x4u) != 0, children); }
        else if (GA(2)) {
            rt_gdi_lock(); RtGdiObj *o = rt_gdi_get(GA(2), RT_GO_REGION); RtRgn cp; rt_rgn_init(&cp); if (o) rt_rgn_copy(&cp, &o->rgn); rt_gdi_unlock();
            for (int i = 0; i < cp.n; i++) rt_wnd_invalidate(w, &cp.r[i], (fl & 0x4u) != 0, children);
            rt_rgn_free(&cp);
        } else rt_wnd_invalidate(w, NULL, (fl & 0x4u) != 0, children);
        if (fl & 0x400u) w->upd_frame = true; /* RDW_FRAME */
    }
    if (fl & 0x2u) w->internal_paint = true; /* RDW_INTERNALPAINT */
    if (fl & 0x8u) { /* RDW_VALIDATE */
        RtRect r;
        if (GP(1)) { r = rt_rect_read(GP(1)); rt_wnd_validate(w, &r); } else rt_wnd_validate(w, NULL);
        if (fl & 0x800u) w->upd_frame = false;
    }
    if (fl & 0x100u) rt_wnd_update_now(w->hwnd, children || !(fl & 0x40u)); /* RDW_UPDATENOW */
    else if (fl & 0x200u) { /* RDW_ERASENOW */
        if (w->upd_frame) { w->upd_frame = false; rt_msg_send(w->hwnd, WM_NCPAINT, 1, 0, true); }
    }
    GRET(1);
}

/* ScrollWindowEx: move the client area's pixels and invalidate what they uncovered. */
static int rt_scroll_window(uint64_t hwnd, int dx, int dy, const RtRect *scroll, const RtRect *clip, uint64_t hrgn, uint8_t *upd_out, uint32_t flags) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) { g_last_error = 1400; return 0; }
    RtRect client = rt_rect(0, 0, w->cr.r - w->cr.l, w->cr.b - w->cr.t);
    RtRect src = scroll ? rt_rect_isect(*scroll, client) : client;
    RtRect cl = clip ? rt_rect_isect(*clip, client) : client;
    uint64_t hdc = rt_wnd_get_dc(hwnd, false, NULL, false);
    if (!hdc) return 0;
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(hdc);
    RtRgn moved; rt_rgn_init(&moved);
    if (dc) {
        /* clip the copy to `cl`; the source is the scroll rectangle */
        rt_rgn_and_rect(&dc->vis, cl);
        rt_dc_invalidate_clip(dc);
        RtRect dst = rt_rect_isect(rt_rect_offset(src, dx, dy), cl);
        if (!rt_rect_empty(dst)) rt_gdi_stretch_blt(dc, dst.l, dst.t, dst.r - dst.l, dst.b - dst.t, dc, dst.l - dx, dst.t - dy, dst.r - dst.l, dst.b - dst.t, 0x00CC0020u);
        rt_rgn_set_rect(&moved, dst);
    }
    rt_gdi_unlock();
    rt_wnd_release_dc(hwnd, hdc);
    /* uncovered: the scroll area (clipped) minus where pixels landed */
    RtRgn unc; rt_rgn_init(&unc);
    rt_rgn_set_rect(&unc, rt_rect_isect(src, cl));
    rt_rgn_sub(&unc, &moved);
    /* the pending update region scrolls with the pixels */
    rt_wnd_lock();
    if (w->upd.n) {
        RtRgn shifted; rt_rgn_init(&shifted); rt_rgn_copy(&shifted, &w->upd);
        RtRgn inside; rt_rgn_init(&inside); rt_rgn_copy(&inside, &shifted); rt_rgn_and_rect(&inside, src);
        rt_rgn_sub(&w->upd, &inside);
        rt_rgn_offset(&inside, dx, dy);
        rt_rgn_and_rect(&inside, cl);
        rt_rgn_add(&w->upd, &inside);
        rt_rgn_free(&shifted); rt_rgn_free(&inside);
    }
    rt_wnd_unlock();
    if (flags & 0x1u) { /* SW_SCROLLCHILDREN */
        uint64_t kids[512]; int n = rt_wnd_children(hwnd, kids, 512, false);
        for (int i = 0; i < n; i++) {
            RtWnd *k = rt_wnd(kids[i]);
            if (k && (!scroll || !rt_rect_empty(rt_rect_isect(k->wr, src))))
                rt_wnd_set_pos(k, 0, k->wr.l + dx, k->wr.t + dy, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW);
        }
    }
    if (flags & 0x2u) for (int i = 0; i < unc.n; i++) rt_wnd_invalidate(w, &unc.r[i], (flags & 0x4u) != 0, false); /* SW_INVALIDATE, SW_ERASE */
    if (hrgn) { rt_gdi_lock(); RtGdiObj *o = rt_gdi_get(hrgn, RT_GO_REGION); if (o) rt_rgn_copy(&o->rgn, &unc); rt_gdi_unlock(); }
    if (upd_out) rt_rect_write(upd_out, rt_rgn_bounds(&unc));
    int k = rt_rgn_kind(&unc);
    rt_rgn_free(&unc); rt_rgn_free(&moved);
    return k;
}
RT_GUI_API(rt_api_scroll_window_ex) {
    RtRect s, cl;
    if (GP(3)) s = rt_rect_read(GP(3));
    if (GP(4)) cl = rt_rect_read(GP(4));
    GRET(rt_scroll_window(GA(0), GI(1), GI(2), GP(3) ? &s : NULL, GP(4) ? &cl : NULL, GA(5), GP(6), GU(7)));
}
RT_GUI_API(rt_api_scroll_window) {
    RtRect s, cl;
    if (GP(3)) s = rt_rect_read(GP(3));
    if (GP(4)) cl = rt_rect_read(GP(4));
    /* ScrollWindow scrolls children too when the whole client area moves */
    GRET(rt_scroll_window(GA(0), GI(1), GI(2), GP(3) ? &s : NULL, GP(4) ? &cl : NULL, 0, NULL, 0x2u | (GP(3) ? 0 : 0x1u)) != 0);
}
RT_GUI_API(rt_api_scroll_dc) {
    /* ScrollDC(hdc, dx, dy, lprcScroll, lprcClip, hrgnUpdate, lprcUpdate) */
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(GA(0));
    if (!dc) { rt_gdi_unlock(); g_last_error = 6; GRET(0); return; }
    RtRect s = GP(3) ? rt_rect_read(GP(3)) : rt_rect(0, 0, dc->dev_w, dc->dev_h);
    RtRect cl = GP(4) ? rt_rect_read(GP(4)) : s;
    RtRect dst = rt_rect_isect(rt_rect_offset(s, GI(1), GI(2)), cl);
    if (!rt_rect_empty(dst)) rt_gdi_stretch_blt(dc, dst.l, dst.t, dst.r - dst.l, dst.b - dst.t, dc, dst.l - GI(1), dst.t - GI(2), dst.r - dst.l, dst.b - dst.t, 0x00CC0020u);
    RtRgn unc; rt_rgn_init(&unc); rt_rgn_set_rect(&unc, rt_rect_isect(s, cl)); rt_rgn_sub_rect(&unc, dst);
    if (GA(5)) { RtGdiObj *o = rt_gdi_get(GA(5), RT_GO_REGION); if (o) rt_rgn_copy(&o->rgn, &unc); }
    if (GP(6)) rt_rect_write(GP(6), rt_rgn_bounds(&unc));
    rt_rgn_free(&unc);
    rt_gdi_unlock();
    GRET(1);
}

RT_GUI_API(rt_api_fill_rect) { GRET(GP(1) ? rt_gdi_fill_rect(GA(0), rt_rect_read(GP(1)), GA(2)) : 0); }
RT_GUI_API(rt_api_frame_rect) {
    if (!GP(1)) { GRET(0); return; }
    RtRect r = rt_rect_read(GP(1));
    if (rt_rect_empty(r)) { GRET(1); return; }
    rt_gdi_fill_rect(GA(0), rt_rect(r.l, r.t, r.r, r.t + 1), GA(2));
    rt_gdi_fill_rect(GA(0), rt_rect(r.l, r.b - 1, r.r, r.b), GA(2));
    rt_gdi_fill_rect(GA(0), rt_rect(r.l, r.t, r.l + 1, r.b), GA(2));
    rt_gdi_fill_rect(GA(0), rt_rect(r.r - 1, r.t, r.r, r.b), GA(2));
    GRET(1);
}
static bool rt_gdi_invert_rect(uint64_t hdc, RtRect r) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(hdc);
    if (!dc) { rt_gdi_unlock(); g_last_error = 6; return false; }
    RtBitmap *dib = rt_dc_dib_begin(dc);
    RtRect d = rt_rect(rt_dc_lx(dc, r.l), rt_dc_ly(dc, r.t), rt_dc_lx(dc, r.r), rt_dc_ly(dc, r.b));
    rt_fill_px_color(dc, rt_dc_dev_to_px(dc, d), 0, 6); /* R2_NOT */
    rt_dc_dib_end(dib);
    rt_gdi_unlock();
    return true;
}
RT_GUI_API(rt_api_invert_rect) { GRET(GP(1) ? rt_gdi_invert_rect(GA(0), rt_rect_read(GP(1))) : 0); }
RT_GUI_API(rt_api_draw_focus_rect) {
    if (!GP(1)) { GRET(0); return; }
    RtRect r = rt_rect_read(GP(1));
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(GA(0));
    if (!dc) { rt_gdi_unlock(); GRET(0); return; }
    /* a dotted rectangle drawn with XOR, so a second call removes it */
    for (int x = r.l; x < r.r; x++) {
        if (((x - r.l) & 1) == 0) {
            rt_fill_px_color(dc, rt_dc_dev_to_px(dc, rt_rect(rt_dc_lx(dc, x), rt_dc_ly(dc, r.t), rt_dc_lx(dc, x) + 1, rt_dc_ly(dc, r.t) + 1)), 0, 6);
            if (r.b - 1 > r.t) rt_fill_px_color(dc, rt_dc_dev_to_px(dc, rt_rect(rt_dc_lx(dc, x), rt_dc_ly(dc, r.b - 1), rt_dc_lx(dc, x) + 1, rt_dc_ly(dc, r.b - 1) + 1)), 0, 6);
        }
    }
    for (int y = r.t + 1; y < r.b - 1; y++) {
        if (((y - r.t) & 1) == 0) {
            rt_fill_px_color(dc, rt_dc_dev_to_px(dc, rt_rect(rt_dc_lx(dc, r.l), rt_dc_ly(dc, y), rt_dc_lx(dc, r.l) + 1, rt_dc_ly(dc, y) + 1)), 0, 6);
            if (r.r - 1 > r.l) rt_fill_px_color(dc, rt_dc_dev_to_px(dc, rt_rect(rt_dc_lx(dc, r.r - 1), rt_dc_ly(dc, y), rt_dc_lx(dc, r.r - 1) + 1, rt_dc_ly(dc, y) + 1)), 0, 6);
        }
    }
    rt_gdi_unlock();
    GRET(1);
}

/* DrawEdge: the classic 3D borders. */
static void rt_fill_sys(uint64_t hdc, RtRect r, int color) { if (!rt_rect_empty(r)) rt_gdi_fill_rect(hdc, r, rt_gui_sys_color_brush(color)); }
static bool rt_draw_edge(uint64_t hdc, RtRect *rc, uint32_t edge, uint32_t flags) {
    RtRect r = *rc;
    /* BDR_RAISEDOUTER 1, SUNKENOUTER 2, RAISEDINNER 4, SUNKENINNER 8 */
    int ol_tl = -1, ol_br = -1, il_tl = -1, il_br = -1;
    bool soft = (flags & 0x1000u) != 0, flat = (flags & 0x4000u) != 0, mono = (flags & 0x8000u) != 0;
    if (edge & 1u) { ol_tl = soft ? 20 : 22; ol_br = 21; }
    else if (edge & 2u) { ol_tl = soft ? 16 : 16; ol_br = 20; }
    if (edge & 4u) { il_tl = soft ? 22 : 20; il_br = 16; }
    else if (edge & 8u) { il_tl = soft ? 21 : 21; il_br = 22; }
    if (flat || mono) { ol_tl = ol_br = mono ? 6 : 16; il_tl = il_br = (edge & 0xCu) ? (mono ? 5 : 15) : -1; }
    /* BF_LEFT 1, TOP 2, RIGHT 4, BOTTOM 8, BF_MIDDLE 0x800, BF_ADJUST 0x2000 */
    for (int pass = 0; pass < 2; pass++) {
        int tl = pass ? il_tl : ol_tl, br = pass ? il_br : ol_br;
        if (tl < 0 && br < 0) continue;
        if (rt_rect_empty(r)) break;
        if ((flags & 2u) && tl >= 0) rt_fill_sys(hdc, rt_rect(r.l, r.t, r.r, r.t + 1), tl);
        if ((flags & 1u) && tl >= 0) rt_fill_sys(hdc, rt_rect(r.l, r.t, r.l + 1, r.b), tl);
        if ((flags & 8u) && br >= 0) rt_fill_sys(hdc, rt_rect(r.l, r.b - 1, r.r, r.b), br);
        if ((flags & 4u) && br >= 0) rt_fill_sys(hdc, rt_rect(r.r - 1, r.t, r.r, r.b), br);
        if (flags & 1u) r.l++;
        if (flags & 2u) r.t++;
        if (flags & 4u) r.r--;
        if (flags & 8u) r.b--;
    }
    if (flags & 0x800u) rt_fill_sys(hdc, r, (flags & 0x8000u) ? 5 : 15);
    if (flags & 0x2000u) *rc = r;
    return true;
}
RT_GUI_API(rt_api_draw_edge) {
    if (!GP(1)) { GRET(0); return; }
    RtRect r = rt_rect_read(GP(1));
    GRET(rt_draw_edge(GA(0), &r, GU(2), GU(3)));
    if (GU(3) & 0x2000u) rt_rect_write(GP(1), r);
}

RT_GUI_API(rt_api_draw_text_a) {
    if (!GP(1) || !GP(3)) { GRET(0); return; }
    uint16_t *w = rt_gui_a2w((const char *)GP(1), GI(2));
    RtRect r = rt_rect_read(GP(3));
    int h = rt_gdi_draw_text(GA(0), w, -1, &r, GU(4), 0);
    if (GU(4) & RT_DT_CALCRECT) rt_rect_write(GP(3), r);
    free(w);
    GRET(h);
}
RT_GUI_API(rt_api_draw_text_w) {
    if (!GP(1) || !GP(3)) { GRET(0); return; }
    RtRect r = rt_rect_read(GP(3));
    int h = rt_gdi_draw_text(GA(0), (const uint16_t *)GP(1), GI(2), &r, GU(4), 0);
    if (GU(4) & RT_DT_CALCRECT) rt_rect_write(GP(3), r);
    GRET(h);
}
static int rt_draw_text_ex(CpuState *c, bool wide) {
    if (!GP(1) || !GP(3)) return 0;
    const uint8_t *params = GP(5); /* DRAWTEXTPARAMS: cbSize, iTabLength, iLeftMargin, iRightMargin, uiLengthDrawn */
    int tab = 0, lm = 0, rm = 0;
    if (params) { memcpy(&tab, params + 4, 4); memcpy(&lm, params + 8, 4); memcpy(&rm, params + 12, 4); }
    RtRect r = rt_rect_read(GP(3));
    RtRect inner = rt_rect(r.l + lm, r.t, r.r - rm, r.b);
    uint16_t *w = wide ? NULL : rt_gui_a2w((const char *)GP(1), GI(2));
    int h = rt_gdi_draw_text(GA(0), wide ? (const uint16_t *)GP(1) : w, wide ? GI(2) : -1, &inner, GU(4) | ((tab ? RT_DT_TABSTOP : 0)), tab);
    if (GU(4) & RT_DT_CALCRECT) { r.r = inner.r + rm; r.b = inner.b; rt_rect_write(GP(3), r); }
    if (params) { uint32_t n = wide ? (uint32_t)(GI(2) < 0 ? rt_wcslen16((const uint16_t *)GP(1)) : (size_t)GI(2)) : (uint32_t)rt_wcslen16(w); memcpy((uint8_t *)GP(5) + 16, &n, 4); }
    free(w);
    return h;
}
RT_GUI_API(rt_api_draw_text_ex_a) { GRET(rt_draw_text_ex(c, false)); }
RT_GUI_API(rt_api_draw_text_ex_w) { GRET(rt_draw_text_ex(c, true)); }

/* ---- RECT helpers ---- */
RT_GUI_API(rt_api_set_rect) { if (!GP(0)) { GRET(0); return; } rt_rect_write(GP(0), rt_rect(GI(1), GI(2), GI(3), GI(4))); GRET(1); }
RT_GUI_API(rt_api_set_rect_empty) { if (!GP(0)) { GRET(0); return; } rt_rect_write(GP(0), rt_rect(0, 0, 0, 0)); GRET(1); }
RT_GUI_API(rt_api_copy_rect) { if (!GP(0) || !GP(1)) { GRET(0); return; } memmove(GP(0), GP(1), 16); GRET(1); }
RT_GUI_API(rt_api_inflate_rect) { if (!GP(0)) { GRET(0); return; } RtRect r = rt_rect_read(GP(0)); rt_rect_write(GP(0), rt_rect(r.l - GI(1), r.t - GI(2), r.r + GI(1), r.b + GI(2))); GRET(1); }
RT_GUI_API(rt_api_offset_rect) { if (!GP(0)) { GRET(0); return; } rt_rect_write(GP(0), rt_rect_offset(rt_rect_read(GP(0)), GI(1), GI(2))); GRET(1); }
RT_GUI_API(rt_api_intersect_rect) {
    if (!GP(0) || !GP(1) || !GP(2)) { GRET(0); return; }
    RtRect a = rt_rect_read(GP(1)), b = rt_rect_read(GP(2));
    RtRect r = (rt_rect_empty(a) || rt_rect_empty(b)) ? rt_rect(0, 0, 0, 0) : rt_rect_isect(a, b);
    rt_rect_write(GP(0), r);
    GRET(!rt_rect_empty(r));
}
RT_GUI_API(rt_api_union_rect) {
    if (!GP(0) || !GP(1) || !GP(2)) { GRET(0); return; }
    RtRect r = rt_rect_union(rt_rect_read(GP(1)), rt_rect_read(GP(2)));
    if (rt_rect_empty(r)) r = rt_rect(0, 0, 0, 0);
    rt_rect_write(GP(0), r);
    GRET(!rt_rect_empty(r));
}
RT_GUI_API(rt_api_subtract_rect) {
    if (!GP(0) || !GP(1) || !GP(2)) { GRET(0); return; }
    RtRect a = rt_rect_read(GP(1)), b = rt_rect_read(GP(2));
    RtRect r = a;
    RtRect i = rt_rect_isect(a, b);
    if (!rt_rect_empty(i)) {
        if (i.t <= a.t && i.b >= a.b) { if (i.l <= a.l) r.l = i.r; else if (i.r >= a.r) r.r = i.l; }
        if (i.l <= a.l && i.r >= a.r) { if (i.t <= a.t) r.t = i.b; else if (i.b >= a.b) r.b = i.t; }
    }
    if (rt_rect_empty(r)) r = rt_rect(0, 0, 0, 0);
    rt_rect_write(GP(0), r);
    GRET(!rt_rect_empty(r));
}
RT_GUI_API(rt_api_equal_rect) { GRET(GP(0) && GP(1) && memcmp(GP(0), GP(1), 16) == 0); }
RT_GUI_API(rt_api_is_rect_empty) { GRET(!GP(0) || rt_rect_empty(rt_rect_read(GP(0)))); }
RT_GUI_API(rt_api_pt_in_rect) { GRET(GP(0) && rt_rect_has(rt_rect_read(GP(0)), (int32_t)(GA(1) & 0xFFFFFFFFu), (int32_t)(GA(1) >> 32))); }

/* ---- focus and input ---- */
RT_GUI_API(rt_api_set_focus) {
    uint64_t h = GA(0);
    if (h && !rt_wnd(h)) { g_last_error = 1400; GRET(0); return; }
    uint64_t old = g_focus;
    rt_wnd_set_focus(h);
    GRET(old);
}
RT_GUI_API(rt_api_get_focus) { GRET(g_focus); }
RT_GUI_API(rt_api_get_active_window) { GRET(g_active); }
RT_GUI_API(rt_api_set_active_window) {
    uint64_t old = g_active;
    if (!rt_wnd(GA(0))) { g_last_error = 1400; GRET(0); return; }
    rt_wnd_activate(GA(0), false);
    GRET(old);
}
RT_GUI_API(rt_api_get_foreground_window) { GRET(g_active ? g_active : g_foreground); }
RT_GUI_API(rt_api_set_foreground_window) {
    RtWnd *w = rt_wnd(GA(0));
    if (!w) { GRET(0); return; }
    rt_wnd_activate(GA(0), false);
#ifdef __APPLE__
    if (!rt_gui_headless() && rt_ns_may_activate()) dispatch_async(dispatch_get_main_queue(), ^{ [NSApp activateIgnoringOtherApps:YES]; });
#endif
    GRET(1);
}
RT_GUI_API(rt_api_allow_set_foreground_window) { GRET(1); }
RT_GUI_API(rt_api_set_capture) { uint64_t old = g_capture; rt_wnd_set_capture(GA(0)); GRET(old); }
RT_GUI_API(rt_api_release_capture) { if (g_capture) rt_wnd_set_capture(0); GRET(1); }
RT_GUI_API(rt_api_get_capture) { GRET(g_capture); }
RT_GUI_API(rt_api_get_key_state) { GRETI(rt_key_state(GI(0))); }
RT_GUI_API(rt_api_get_async_key_state) {
    uint8_t s = g_keys_async[GI(0) & 0xFF];
    GRETI((int16_t)((s & 0x80) ? 0x8000 : 0));
}
RT_GUI_API(rt_api_get_keyboard_state) { if (!GP(0)) { GRET(0); return; } memcpy(GP(0), g_keys, 256); GRET(1); }
RT_GUI_API(rt_api_set_keyboard_state) { if (!GP(0)) { GRET(0); return; } memcpy(g_keys, GP(0), 256); GRET(1); }
RT_GUI_API(rt_api_get_keyboard_layout) { GRET(0x04090409ULL); }
RT_GUI_API(rt_api_get_keyboard_layout_list) { if (GI(0) > 0 && GP(1)) { uint64_t h = 0x04090409ULL; memcpy(GP(1), &h, 8); } GRET(1); }
RT_GUI_API(rt_api_get_keyboard_type) { GRET(GI(0) == 0 ? 4 : GI(0) == 2 ? 12 : 0); }
RT_GUI_API(rt_api_activate_keyboard_layout) { GRET(0x04090409ULL); }
static int rt_to_unicode(uint32_t vk, uint32_t scan, const uint8_t *state, uint16_t *buf, int cap) {
    uint8_t st[256];
    memcpy(st, state ? state : g_keys, 256);
    bool dead = false;
    uint16_t tmp[8];
    int n = rt_vk_to_unicode(vk, scan, st, tmp, 8, &dead);
    if (scan & 0x8000u) return 0; /* key up */
    int k = RT_MIN(n, cap);
    for (int i = 0; i < k; i++) buf[i] = tmp[i];
    return dead ? -1 : k;
}
RT_GUI_API(rt_api_to_unicode_ex) { GRET((uint64_t)(int64_t)rt_to_unicode(GU(0), GU(1), GP(2), (uint16_t *)GP(3), GI(4))); }
RT_GUI_API(rt_api_to_unicode) { GRET((uint64_t)(int64_t)rt_to_unicode(GU(0), GU(1), GP(2), (uint16_t *)GP(3), GI(4))); }
static int rt_to_ascii(CpuState *c) {
    uint16_t w[4];
    int n = rt_to_unicode(GU(0), GU(1), GP(2), w, 2);
    uint8_t *out = GP(3);
    if (!out) return 0;
    int k = 0;
    for (int i = 0; i < (n < 0 ? 1 : n) && k < 2; i++) out[k++] = (uint8_t)(w[i] < 0x100 ? w[i] : '?');
    return n < 0 ? -1 : k;
}
RT_GUI_API(rt_api_to_ascii_ex) { GRET((uint64_t)(int64_t)rt_to_ascii(c)); }
RT_GUI_API(rt_api_to_ascii) { GRET((uint64_t)(int64_t)rt_to_ascii(c)); }
/* MapVirtualKey(Ex) types: MAPVK_VK_TO_VSC 0, VSC_TO_VK 1, VK_TO_CHAR 2, VSC_TO_VK_EX 3 */
static uint32_t rt_map_vk(uint32_t code, uint32_t type) {
    static const uint8_t vk2scan[256] = {
        [0x08] = 0x0E, [0x09] = 0x0F, [0x0D] = 0x1C, [0x10] = 0x2A, [0x11] = 0x1D, [0x12] = 0x38, [0x13] = 0x45, [0x14] = 0x3A,
        [0x1B] = 0x01, [0x20] = 0x39, [0x21] = 0x49, [0x22] = 0x51, [0x23] = 0x4F, [0x24] = 0x47, [0x25] = 0x4B, [0x26] = 0x48,
        [0x27] = 0x4D, [0x28] = 0x50, [0x2D] = 0x52, [0x2E] = 0x53,
        ['0'] = 0x0B, ['1'] = 0x02, ['2'] = 0x03, ['3'] = 0x04, ['4'] = 0x05, ['5'] = 0x06, ['6'] = 0x07, ['7'] = 0x08, ['8'] = 0x09, ['9'] = 0x0A,
        ['A'] = 0x1E, ['B'] = 0x30, ['C'] = 0x2E, ['D'] = 0x20, ['E'] = 0x12, ['F'] = 0x21, ['G'] = 0x22, ['H'] = 0x23, ['I'] = 0x17,
        ['J'] = 0x24, ['K'] = 0x25, ['L'] = 0x26, ['M'] = 0x32, ['N'] = 0x31, ['O'] = 0x18, ['P'] = 0x19, ['Q'] = 0x10, ['R'] = 0x13,
        ['S'] = 0x1F, ['T'] = 0x14, ['U'] = 0x16, ['V'] = 0x2F, ['W'] = 0x11, ['X'] = 0x2D, ['Y'] = 0x15, ['Z'] = 0x2C,
        [0x60] = 0x52, [0x61] = 0x4F, [0x62] = 0x50, [0x63] = 0x51, [0x64] = 0x4B, [0x65] = 0x4C, [0x66] = 0x4D, [0x67] = 0x47, [0x68] = 0x48, [0x69] = 0x49,
        [0x6A] = 0x37, [0x6B] = 0x4E, [0x6D] = 0x4A, [0x6E] = 0x53, [0x6F] = 0x35,
        [0x70] = 0x3B, [0x71] = 0x3C, [0x72] = 0x3D, [0x73] = 0x3E, [0x74] = 0x3F, [0x75] = 0x40, [0x76] = 0x41, [0x77] = 0x42, [0x78] = 0x43, [0x79] = 0x44, [0x7A] = 0x57, [0x7B] = 0x58,
        [0x90] = 0x45, [0x91] = 0x46, [0xA0] = 0x2A, [0xA1] = 0x36, [0xA2] = 0x1D, [0xA3] = 0x1D, [0xA4] = 0x38, [0xA5] = 0x38,
        [0xBA] = 0x27, [0xBB] = 0x0D, [0xBC] = 0x33, [0xBD] = 0x0C, [0xBE] = 0x34, [0xBF] = 0x35, [0xC0] = 0x29, [0xDB] = 0x1A, [0xDC] = 0x2B, [0xDD] = 0x1B, [0xDE] = 0x28,
    };
    switch (type) {
    case 0: case 4: return vk2scan[code & 0xFF];
    case 1: case 3: for (int i = 0; i < 256; i++) if (vk2scan[i] == (code & 0xFF) && i != 0x10 && i != 0x11 && i != 0x12 && !(i >= 0x60 && i <= 0x6F)) return (uint32_t)i; return 0;
    case 2: {
        if (code >= 'A' && code <= 'Z') return code;
        if (code >= '0' && code <= '9') return code;
        uint16_t w[4]; bool dead = false; uint8_t st[256]; memset(st, 0, sizeof(st));
        int n = rt_vk_to_unicode(code, 0, st, w, 4, &dead);
        return n > 0 ? (w[0] | (dead ? 0x80000000u : 0)) : 0;
    }
    default: return 0;
    }
}
RT_GUI_API(rt_api_map_virtual_key) { GRET(rt_map_vk(GU(0), GU(1))); }
RT_GUI_API(rt_api_map_virtual_key_ex) { GRET(rt_map_vk(GU(0), GU(1))); }
static int16_t rt_vk_scan(uint16_t ch) {
    if (ch >= 'a' && ch <= 'z') return (int16_t)(ch - 32);
    if (ch >= 'A' && ch <= 'Z') return (int16_t)(ch | 0x100);
    if (ch >= '0' && ch <= '9') return (int16_t)ch;
    static const struct { char c; uint16_t v; } t[] = {
        {' ', 0x20}, {'\r', 0x0D}, {'\t', 0x09}, {'\b', 0x08}, {0x1B, 0x1B}, {'-', 0xBD}, {'_', 0x1BD}, {'=', 0xBB}, {'+', 0x1BB},
        {'[', 0xDB}, {'{', 0x1DB}, {']', 0xDD}, {'}', 0x1DD}, {'\\', 0xDC}, {'|', 0x1DC}, {';', 0xBA}, {':', 0x1BA}, {'\'', 0xDE}, {'"', 0x1DE},
        {',', 0xBC}, {'<', 0x1BC}, {'.', 0xBE}, {'>', 0x1BE}, {'/', 0xBF}, {'?', 0x1BF}, {'`', 0xC0}, {'~', 0x1C0},
        {'!', 0x131}, {'@', 0x132}, {'#', 0x133}, {'$', 0x134}, {'%', 0x135}, {'^', 0x136}, {'&', 0x137}, {'*', 0x138}, {'(', 0x139}, {')', 0x130},
    };
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) if ((uint16_t)(unsigned char)t[i].c == ch) return (int16_t)t[i].v;
    return -1;
}
RT_GUI_API(rt_api_vk_key_scan_a) { GRETI(rt_vk_scan((uint8_t)GU(0))); }
RT_GUI_API(rt_api_vk_key_scan_w) { GRETI(rt_vk_scan((uint16_t)GU(0))); }
RT_GUI_API(rt_api_vk_key_scan_ex_a) { GRETI(rt_vk_scan((uint8_t)GU(0))); }
RT_GUI_API(rt_api_vk_key_scan_ex_w) { GRETI(rt_vk_scan((uint16_t)GU(0))); }
static int rt_key_name(uint32_t lp, uint16_t *buf, int cap) {
    uint32_t scan = (lp >> 16) & 0xFF;
    bool ext = (lp >> 24) & 1;
    static const struct { uint8_t s; bool e; const char *n; } t[] = {
        {0x01, 0, "Esc"}, {0x0E, 0, "Backspace"}, {0x0F, 0, "Tab"}, {0x1C, 0, "Enter"}, {0x1C, 1, "Num Enter"}, {0x1D, 0, "Ctrl"}, {0x1D, 1, "Right Ctrl"},
        {0x2A, 0, "Shift"}, {0x36, 0, "Right Shift"}, {0x38, 0, "Alt"}, {0x38, 1, "Right Alt"}, {0x39, 0, "Space"}, {0x3A, 0, "Caps Lock"},
        {0x3B, 0, "F1"}, {0x3C, 0, "F2"}, {0x3D, 0, "F3"}, {0x3E, 0, "F4"}, {0x3F, 0, "F5"}, {0x40, 0, "F6"}, {0x41, 0, "F7"}, {0x42, 0, "F8"},
        {0x43, 0, "F9"}, {0x44, 0, "F10"}, {0x57, 0, "F11"}, {0x58, 0, "F12"}, {0x47, 1, "Home"}, {0x48, 1, "Up"}, {0x49, 1, "Page Up"},
        {0x4B, 1, "Left"}, {0x4D, 1, "Right"}, {0x4F, 1, "End"}, {0x50, 1, "Down"}, {0x51, 1, "Page Down"}, {0x52, 1, "Insert"}, {0x53, 1, "Delete"},
    };
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) if (t[i].s == scan && t[i].e == ext) {
        uint16_t *w = rt_gui_a2w(t[i].n, -1); int n = rt_gui_copy_w(buf, cap, w); free(w); return n;
    }
    uint32_t vk = rt_map_vk(scan, 1);
    if (vk >= 'A' && vk <= 'Z') { uint16_t w[2] = { (uint16_t)vk, 0 }; return rt_gui_copy_w(buf, cap, w); }
    if (vk >= '0' && vk <= '9') { uint16_t w[2] = { (uint16_t)vk, 0 }; return rt_gui_copy_w(buf, cap, w); }
    uint32_t ch = rt_map_vk(vk, 2) & 0xFFFF;
    if (ch) { uint16_t w[2] = { (uint16_t)ch, 0 }; return rt_gui_copy_w(buf, cap, w); }
    return 0;
}
RT_GUI_API(rt_api_get_key_name_text_w) { GRET(rt_key_name(GU(0), (uint16_t *)GP(1), GI(2))); }
RT_GUI_API(rt_api_get_key_name_text_a) {
    uint16_t w[64]; int n = rt_key_name(GU(0), w, 64);
    if (n <= 0) { if (GP(1) && GI(2) > 0) *(char *)GP(1) = 0; GRET(0); return; } /* no name: w is unset */
    GRET(rt_gui_copy_a((char *)GP(1), GI(2), w));
}

/* The cursor position in screen coordinates, read from the window server when there is one. */
static void rt_cursor_pos(int32_t pt[2]) {
#ifdef __APPLE__
    if (!rt_gui_headless()) {
        NSPoint p = [NSEvent mouseLocation];
        NSRect a = rt_ns_area();
        g_cursor_x = (int32_t)floor(p.x - a.origin.x);
        g_cursor_y = (int32_t)floor((a.origin.y + a.size.height) - p.y);
    }
#endif
    pt[0] = g_cursor_x; pt[1] = g_cursor_y;
}
RT_GUI_API(rt_api_get_cursor_pos) {
    if (!GP(0)) { g_last_error = 87; GRET(0); return; }
    int32_t pt[2];
    rt_cursor_pos(pt);
    memcpy(GP(0), pt, 8);
    GRET(1);
}
/* GetCursorInfo(CURSORINFO *): cbSize, flags, hCursor, ptScreenPos. cbSize must be the
   structure's size: 24 bytes, or 20 for an x86 guest, whose HCURSOR has 4. */
RT_GUI_API(rt_api_get_cursor_info) {
    uint8_t *ci = GP(0);
#ifdef RT_ARCH_X86
    const uint32_t size = 20, hc_size = 4;
#else
    const uint32_t size = 24, hc_size = 8;
#endif
    uint32_t cb = 0;
    if (ci) memcpy(&cb, ci, 4);
    if (!ci || cb != size) { g_last_error = 87; GRET(0); return; }
    /* CURSOR_SHOWING: the display count allows it and a cursor is set (SetCursor(NULL) hides
       it). hCursor is the selected cursor either way. */
    uint32_t flags = (g_cursor_show >= 0 && g_cursor_cur) ? 1u : 0u;
    uint64_t hc = g_cursor_cur;
    int32_t pt[2];
    rt_cursor_pos(pt);
    memcpy(ci + 4, &flags, 4);
    memcpy(ci + 8, &hc, hc_size);
    memcpy(ci + 8 + hc_size, pt, 8);
    GRET(1);
}
RT_GUI_API(rt_api_get_physical_cursor_pos) { rt_api_get_cursor_pos(c); }
RT_GUI_API(rt_api_set_cursor_pos) {
    g_cursor_x = GI(0); g_cursor_y = GI(1);
#ifdef __APPLE__
    if (!rt_gui_headless()) {
        NSRect a = rt_ns_area();
        NSScreen *s0 = [[NSScreen screens] count] ? [NSScreen screens][0] : nil;
        double full_h = s0 ? [s0 frame].size.height : a.size.height;
        CGPoint p = CGPointMake(a.origin.x + GI(0), full_h - (a.origin.y + a.size.height) + GI(1));
        CGWarpMouseCursorPosition(p);
    }
#endif
    GRET(1);
}
RT_GUI_API(rt_api_get_cursor) { GRET(g_cursor_cur); }
RT_GUI_API(rt_api_set_cursor) {
    uint64_t old = g_cursor_cur;
    g_cursor_cur = GA(0);
    rt_platform_set_cursor(GA(0));
    GRET(old);
}
RT_GUI_API(rt_api_show_cursor) {
    g_cursor_show += GI(0) ? 1 : -1;
#ifdef __APPLE__
    if (!rt_gui_headless()) { if (GI(0)) [NSCursor unhide]; else [NSCursor hide]; }
#endif
    GRETI(g_cursor_show);
}
RT_GUI_API(rt_api_clip_cursor) { GRET(1); }
RT_GUI_API(rt_api_get_clip_cursor) { if (GP(0)) { RtRect s; rt_screen_rect(&s); rt_rect_write(GP(0), s); } GRET(1); }
RT_GUI_API(rt_api_track_mouse_event) {
    uint8_t *t = GP(0); /* TRACKMOUSEEVENT: cbSize, dwFlags, hwndTrack, dwHoverTime */
    if (!t) { GRET(0); return; }
    uint32_t fl; uint64_t h;
    memcpy(&fl, t + 4, 4); memcpy(&h, t + 8, 8);
    if (fl & 0x40000000u) { /* TME_QUERY */
        uint32_t cur = g_mouse_tracking ? g_mouse_tracking_flags : 0;
        memcpy(t + 4, &cur, 4);
        memcpy(t + 8, &g_mouse_tracking, 8);
        GRET(1);
        return;
    }
    if (fl & 0x80000000u) { if (g_mouse_tracking == h) g_mouse_tracking = 0; } /* TME_CANCEL */
    else if (rt_wnd(h)) { g_mouse_tracking = h; g_mouse_tracking_flags = fl; }
    GRET(1);
}

/* the caret */
RT_GUI_API(rt_api_create_caret) {
    RtWnd *w = rt_wnd(GA(0));
    if (!w) { g_last_error = 1400; GRET(0); return; }
    GRET(rt_caret_create(GA(0), GA(1), GI(2), GI(3)));
}
RT_GUI_API(rt_api_destroy_caret) { GRET(rt_caret_destroy()); }
RT_GUI_API(rt_api_set_caret_pos) { GRET(rt_caret_set_pos(GI(0), GI(1))); }
RT_GUI_API(rt_api_get_caret_pos) {
    if (!GP(0)) { GRET(0); return; }
    int32_t pt[2] = { g_caret.x, g_caret.y };
    memcpy(GP(0), pt, 8);
    GRET(1);
}
RT_GUI_API(rt_api_show_caret) { GRET(rt_caret_show(GA(0), true)); }
RT_GUI_API(rt_api_hide_caret) { GRET(rt_caret_show(GA(0), false)); }
RT_GUI_API(rt_api_get_caret_blink_time) { GRET(g_caret.blink_ms); }
RT_GUI_API(rt_api_set_caret_blink_time) { g_caret.blink_ms = GU(0) ? GU(0) : 530; GRET(1); }
RT_GUI_API(rt_api_get_double_click_time) {
#ifdef __APPLE__
    if (!rt_gui_headless()) { GRET((uint32_t)lround([NSEvent doubleClickInterval] * 1000.0)); return; }
#endif
    GRET(500);
}
RT_GUI_API(rt_api_message_beep) { rt_platform_beep(); GRET(1); }

/* ---- system ---- */
RT_GUI_API(rt_api_get_system_metrics) { GRETI(rt_sys_metric(GI(0))); }
RT_GUI_API(rt_api_get_system_metrics_for_dpi) { GRETI(rt_sys_metric(GI(0))); }
RT_GUI_API(rt_api_get_sys_color) { GRET(rt_sys_color(GI(0))); }
RT_GUI_API(rt_api_get_sys_color_brush) { GRET(rt_gui_sys_color_brush(GI(0))); }
RT_GUI_API(rt_api_set_sys_colors) { GRET(1); }
RT_GUI_API(rt_api_get_dpi_for_window) { GRET(rt_wnd(GA(0)) ? 96 : 0); }
RT_GUI_API(rt_api_get_dpi_for_system) { GRET(96); }
RT_GUI_API(rt_api_set_process_dpi_aware) { GRET(1); }
RT_GUI_API(rt_api_is_process_dpi_aware) { GRET(1); }
RT_GUI_API(rt_api_set_process_dpi_awareness_context) { GRET(1); }
RT_GUI_API(rt_api_set_thread_dpi_awareness_context) { GRET((uint64_t)-1LL); }
RT_GUI_API(rt_api_get_thread_dpi_awareness_context) { GRET((uint64_t)-1LL); }
RT_GUI_API(rt_api_get_window_dpi_awareness_context) { GRET((uint64_t)-1LL); }
RT_GUI_API(rt_api_get_awareness_from_dpi_awareness_context) { GRET(1); }
RT_GUI_API(rt_api_are_dpi_awareness_contexts_equal) { GRET(GA(0) == GA(1)); }

/* NONCLIENTMETRICSW (504 bytes with iPaddedBorderWidth): message, menu, caption, status fonts */
static void rt_fill_logfont(uint8_t *lf, int height, int weight, bool wide) {
    uint8_t w[92]; memset(w, 0, sizeof(w));
    int32_t h = height; memcpy(w, &h, 4); memcpy(w + 16, &weight, 4); w[23] = 1;
    static const char face[] = "Segoe UI";
    for (int i = 0; face[i]; i++) { uint16_t ch = (uint16_t)face[i]; memcpy(w + 28 + 2 * i, &ch, 2); }
    if (wide) memcpy(lf, w, 92); else rt_logfont_w2a(w, lf);
}
static bool rt_spi(uint32_t action, uint32_t uparam, uint8_t *pv, bool wide) {
    switch (action) {
    case 0x0030: { RtRect r; rt_screen_work_area(&r); if (pv) rt_rect_write(pv, r); return true; } /* SPI_GETWORKAREA */
    case 0x0029: { /* SPI_GETNONCLIENTMETRICS */
        if (!pv) return false;
        int lf = wide ? 92 : 60;
        uint32_t cb; memcpy(&cb, pv, 4);
        int32_t m[5] = { 1, 17, 17, rt_gui_caption_height(WS_CAPTION, 0), 25 };
        memcpy(pv + 4, m, 20);
        int off = 24;
        rt_fill_logfont(pv + off, -12, 400, wide); off += lf;          /* lfCaptionFont */
        int32_t sm[2] = { 20, 20 }; memcpy(pv + off, sm, 8); off += 8;
        rt_fill_logfont(pv + off, -12, 400, wide); off += lf;          /* lfSmCaptionFont */
        int32_t mm[2] = { 19, 19 }; memcpy(pv + off, mm, 8); off += 8;
        rt_fill_logfont(pv + off, -12, 400, wide); off += lf;          /* lfMenuFont */
        rt_fill_logfont(pv + off, -12, 400, wide); off += lf;          /* lfStatusFont */
        rt_fill_logfont(pv + off, -12, 400, wide); off += lf;          /* lfMessageFont */
        if ((int)cb >= off + 4) { int32_t pad = 0; memcpy(pv + off, &pad, 4); }
        return true;
    }
    case 0x001F: rt_fill_logfont(pv, -12, 400, wide); return pv != NULL; /* SPI_GETICONTITLELOGFONT */
    case 0x0068: if (pv) { uint32_t v = 3; memcpy(pv, &v, 4); } return pv != NULL; /* SPI_GETWHEELSCROLLLINES */
    case 0x006C: if (pv) { uint32_t v = 3; memcpy(pv, &v, 4); } return pv != NULL; /* SPI_GETWHEELSCROLLCHARS */
    case 0x000A: if (pv) { uint32_t v = 31; memcpy(pv, &v, 4); } return pv != NULL; /* SPI_GETKEYBOARDSPEED */
    case 0x0016: if (pv) { uint32_t v = 1; memcpy(pv, &v, 4); } return pv != NULL; /* SPI_GETKEYBOARDDELAY */
    case 0x0048: if (pv) { uint32_t v = 0; memcpy(pv, &v, 4); } return pv != NULL; /* SPI_GETSCREENSAVEACTIVE etc */
    case 0x004A: if (pv) { uint32_t v = 1; memcpy(pv, &v, 4); } return pv != NULL; /* SPI_GETFONTSMOOTHING */
    case 0x200A: if (pv) { uint32_t v = 2; memcpy(pv, &v, 4); } return pv != NULL; /* SPI_GETFONTSMOOTHINGTYPE: ClearType */
    case 0x100A: case 0x1012: case 0x1018: case 0x1042: case 0x1022: case 0x100E: case 0x1044: /* animations, selection fades, drop shadow, client area animation... */
        if (pv) { uint32_t v = 0; memcpy(pv, &v, 4); } return pv != NULL;
    case 0x0062: if (pv) { uint32_t v = 4; memcpy(pv, &v, 4); } return pv != NULL; /* SPI_GETMOUSEHOVERWIDTH */
    case 0x0064: if (pv) { uint32_t v = 4; memcpy(pv, &v, 4); } return pv != NULL; /* SPI_GETMOUSEHOVERHEIGHT */
    case 0x0066: if (pv) { uint32_t v = 400; memcpy(pv, &v, 4); } return pv != NULL; /* SPI_GETMOUSEHOVERTIME */
    case 0x1000: if (pv) { uint32_t v = 0; memcpy(pv, &v, 4); } return pv != NULL; /* SPI_GETACTIVEWINDOWTRACKING */
    case 0x0026: if (pv) { uint32_t v = 0; memcpy(pv, &v, 4); } return pv != NULL; /* SPI_GETDRAGFULLWINDOWS */
    case 0x1016: case 0x1004: case 0x1008: if (pv) { uint32_t v = 0; memcpy(pv, &v, 4); } return pv != NULL;
    case 0x0042: if (pv) { uint32_t v = 0; memcpy(pv + 4, &v, 4); } return pv != NULL; /* SPI_GETHIGHCONTRAST: off */
    case 0x0070: if (pv) { uint32_t v = 10; memcpy(pv, &v, 4); } return pv != NULL; /* SPI_GETMOUSESPEED */
    case 0x200E: if (pv) { uint32_t v = 1400; memcpy(pv, &v, 4); } return pv != NULL; /* SPI_GETFONTSMOOTHINGCONTRAST */
    case 0x2006: if (pv) { uint32_t v = 0; memcpy(pv, &v, 4); } return pv != NULL; /* SPI_GETFOCUSBORDERWIDTH... */
    default:
        (void)uparam;
        if (action >= 0x0001 && action <= 0x2100 && (action & 1) == 0 && pv && action != 0x0030) { /* a SET: accept and ignore */ return true; }
        if (pv) { uint32_t v = 0; memcpy(pv, &v, 4); }
        return pv != NULL;
    }
}
RT_GUI_API(rt_api_system_parameters_info_a) { GRET(rt_spi(GU(0), GU(1), GP(2), false)); }
RT_GUI_API(rt_api_system_parameters_info_w) { GRET(rt_spi(GU(0), GU(1), GP(2), true)); }
RT_GUI_API(rt_api_system_parameters_info_for_dpi) { GRET(rt_spi(GU(0), GU(1), GP(2), true)); }

/* monitors: one, the main screen */
#define RT_HMONITOR 0x00012340ULL
RT_GUI_API(rt_api_monitor_from_window) { GRET(RT_HMONITOR); }
RT_GUI_API(rt_api_monitor_from_point) { GRET(RT_HMONITOR); }
RT_GUI_API(rt_api_monitor_from_rect) { GRET(RT_HMONITOR); }
static bool rt_monitor_info(uint64_t h, uint8_t *mi, bool wide) {
    if (h != RT_HMONITOR || !mi) { g_last_error = 87; return false; }
    uint32_t cb; memcpy(&cb, mi, 4);
    RtRect scr, work; rt_screen_rect(&scr); rt_screen_work_area(&work);
    rt_rect_write(mi + 4, scr); rt_rect_write(mi + 20, work);
    uint32_t flags = 1; memcpy(mi + 36, &flags, 4); /* MONITORINFOF_PRIMARY */
    if (cb >= 40 + 32) {
        if (wide) { const uint16_t name[] = u"\\\\.\\DISPLAY1"; memcpy(mi + 40, name, sizeof(name)); }
        else memcpy(mi + 40, "\\\\.\\DISPLAY1", 13);
    }
    return true;
}
RT_GUI_API(rt_api_get_monitor_info_a) { GRET(rt_monitor_info(GA(0), GP(1), false)); }
RT_GUI_API(rt_api_get_monitor_info_w) { GRET(rt_monitor_info(GA(0), GP(1), true)); }
RT_GUI_API(rt_api_enum_display_monitors) {
    RtRect scr; rt_screen_rect(&scr);
    uint8_t r[16]; rt_rect_write(r, scr);
    uint64_t args[4] = { RT_HMONITOR, 0, (uint64_t)(uintptr_t)r, GA(3) };
    const uint32_t sizes[4] = { 0, 0, 16, 0 };
    rt_gui_call_mem(GA(2), 4, args, 1u << 2, sizes);
    GRET(1);
}

/* ---- clipboard ---- */
RT_GUI_API(rt_api_open_clipboard) { GRET(rt_clip_open(GA(0))); }
RT_GUI_API(rt_api_close_clipboard) { GRET(rt_clip_close()); }
RT_GUI_API(rt_api_empty_clipboard) { GRET(rt_clip_empty()); }
RT_GUI_API(rt_api_get_clipboard_data) { GRET(rt_clip_get(GU(0))); }
RT_GUI_API(rt_api_set_clipboard_data) { GRET(rt_clip_set(GU(0), GA(1))); }
RT_GUI_API(rt_api_is_clipboard_format_available) { GRET(rt_clip_available(GU(0))); }
RT_GUI_API(rt_api_get_clipboard_owner) { GRET(g_clip_owner); }
RT_GUI_API(rt_api_get_open_clipboard_window) { GRET(g_clip_is_open ? g_clip_open : 0); }
RT_GUI_API(rt_api_get_clipboard_sequence_number) { GRET((uint32_t)g_clip_seq); }
RT_GUI_API(rt_api_count_clipboard_formats) { uint32_t fmts[35]; GRET(rt_clip_formats(fmts)); }
RT_GUI_API(rt_api_enum_clipboard_formats) {
    uint32_t prev = GU(0);
    uint32_t fmts[35];
    int n = rt_clip_formats(fmts);
    if (!prev) { g_last_error = 0; GRET(n ? fmts[0] : 0); return; }
    for (int i = 0; i + 1 < n; i++) if (fmts[i] == prev) { GRET(fmts[i + 1]); return; }
    g_last_error = 0;
    GRET(0);
}
RT_GUI_API(rt_api_register_clipboard_format_a) { uint16_t *w = rt_arg_wstr(GA(0), false); GRET(w ? rt_global_atom_add(w) : 0); free(w); }
RT_GUI_API(rt_api_register_clipboard_format_w) { uint16_t *w = rt_arg_wstr(GA(0), true); GRET(w ? rt_global_atom_add(w) : 0); free(w); }
RT_GUI_API(rt_api_get_clipboard_format_name_a) { uint16_t buf[256]; int n = rt_global_atom_name((uint16_t)GU(0), buf, 256); GRET(n ? rt_gui_copy_a((char *)GP(1), GI(2), buf) : 0); }
RT_GUI_API(rt_api_get_clipboard_format_name_w) { GRET(rt_global_atom_name((uint16_t)GU(0), (uint16_t *)GP(1), GI(2))); }
RT_GUI_API(rt_api_add_clipboard_format_listener) { GRET(rt_wnd(GA(0)) != NULL); }
RT_GUI_API(rt_api_remove_clipboard_format_listener) { GRET(1); }
RT_GUI_API(rt_api_set_clipboard_viewer) { GRET(0); }
RT_GUI_API(rt_api_change_clipboard_chain) { GRET(0); }

/* ---- characters ---- */
RT_GUI_API(rt_api_char_next_a) {
    const uint8_t *p = GP(0);
    if (!p || !*p) { GRET(GA(0)); return; }
    p++;
    while ((*p & 0xC0) == 0x80) p++;
    GRET((uint64_t)(uintptr_t)p);
}
RT_GUI_API(rt_api_char_next_w) {
    const uint16_t *p = GP(0);
    if (!p || !*p) { GRET(GA(0)); return; }
    if (*p >= 0xD800 && *p < 0xDC00 && p[1] >= 0xDC00 && p[1] < 0xE000) p++;
    GRET((uint64_t)(uintptr_t)(p + 1));
}
RT_GUI_API(rt_api_char_prev_a) {
    const uint8_t *s = GP(0), *p = GP(1);
    if (!p || p <= s) { GRET(GA(0)); return; }
    p--;
    while (p > s && (*p & 0xC0) == 0x80) p--;
    GRET((uint64_t)(uintptr_t)p);
}
RT_GUI_API(rt_api_char_prev_w) {
    const uint16_t *s = GP(0), *p = GP(1);
    if (!p || p <= s) { GRET(GA(0)); return; }
    p--;
    if (p > s && *p >= 0xDC00 && *p < 0xE000 && p[-1] >= 0xD800 && p[-1] < 0xDC00) p--;
    GRET((uint64_t)(uintptr_t)p);
}
RT_GUI_API(rt_api_is_char_alpha_w) { GRET(iswalpha((wint_t)(uint16_t)GU(0)) != 0); }
RT_GUI_API(rt_api_is_char_alpha_a) { uint8_t ch = (uint8_t)GU(0); GRET((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z')); }
RT_GUI_API(rt_api_is_char_alpha_numeric_w) { GRET(iswalnum((wint_t)(uint16_t)GU(0)) != 0); }
RT_GUI_API(rt_api_is_char_alpha_numeric_a) { uint8_t ch = (uint8_t)GU(0); GRET((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9')); }
RT_GUI_API(rt_api_is_char_upper_w) { GRET(iswupper((wint_t)(uint16_t)GU(0)) != 0); }
RT_GUI_API(rt_api_is_char_lower_w) { GRET(iswlower((wint_t)(uint16_t)GU(0)) != 0); }
RT_GUI_API(rt_api_is_char_upper_a) { uint8_t ch = (uint8_t)GU(0); GRET(ch >= 'A' && ch <= 'Z'); }
RT_GUI_API(rt_api_is_char_lower_a) { uint8_t ch = (uint8_t)GU(0); GRET(ch >= 'a' && ch <= 'z'); }

/* ---- icons and cursors ---- */
/* System cursors (IDC_*) are 0x05000000 | id; system icons (IDI_*) 0x06000000 | id; icons and
   cursors from resources are 0x07000000 | slot (res.c). */
static uint64_t rt_load_icon_res(uint64_t hinst, const uint16_t *name, uint16_t id, bool cursor, int cx, int cy); /* res.c */
static uint64_t rt_load_cursor_icon(uint64_t hinst, uint64_t name, bool wide, bool cursor) {
    if (!name) { g_last_error = 87; return 0; }
    if ((!hinst || hinst == g_image_base) && RT_IS_INTRES(name) && name >= 32512 && name <= 32662) {
        if (!hinst || !rt_load_icon_res(hinst, NULL, (uint16_t)name, cursor, 0, 0))
            return (cursor ? 0x05000000ULL : 0x06000000ULL) | (uint16_t)name;
    }
    uint16_t *w = rt_arg_wstr(name, wide);
    uint32_t saved = g_last_error;
    g_last_error = 0;
    uint64_t h = rt_load_icon_res(hinst, w, w ? 0 : (uint16_t)name, cursor, 0, 0);
    free(w);
    /* keep the loader's own error; a resource that isn't there is 1813 */
    if (!h && !g_last_error) g_last_error = 1813;
    else if (h) g_last_error = saved;
    return h;
}
RT_GUI_API(rt_api_load_cursor_a) { GRET(rt_load_cursor_icon(GA(0), GA(1), false, true)); }
RT_GUI_API(rt_api_load_cursor_w) { GRET(rt_load_cursor_icon(GA(0), GA(1), true, true)); }
RT_GUI_API(rt_api_load_icon_a) { GRET(rt_load_cursor_icon(GA(0), GA(1), false, false)); }
RT_GUI_API(rt_api_load_icon_w) { GRET(rt_load_cursor_icon(GA(0), GA(1), true, false)); }
/* Copy bitmap `b` (handle hb) scaled into bitmap `n` (handle hn), both locked by the caller.
   The DCs are memory DCs holding the bitmaps, so a copy into a monochrome bitmap converts
   colors as a blit does: the source DC's background color (white) becomes white, the rest
   black. */
static void rt_copy_bitmap_pixels(uint64_t hb, RtBitmap *b, uint64_t hn, RtBitmap *n) {
    RtDC s, d; memset(&s, 0, sizeof(s)); memset(&d, 0, sizeof(d));
    s.kind = d.kind = RT_DC_MEMORY; s.surf = b->surf; d.surf = n->surf;
    rt_dc_state_default(&s.st); rt_dc_state_default(&d.st);
    s.st.bitmap = hb; d.st.bitmap = hn;
    rt_rgn_init(&d.vis); rt_rgn_set_rect(&d.vis, rt_rect(0, 0, n->w, n->h)); rt_rgn_init(&d.eff); rt_rgn_init(&s.vis); rt_rgn_init(&s.eff);
    if (b->dib) rt_dib_section_pull(b);
    rt_gdi_stretch_blt(&d, 0, 0, n->w, n->h, &s, 0, 0, b->w, b->h, 0x00CC0020u);
    if (n->dib) rt_dib_section_push(n);
    rt_rgn_free(&d.vis); rt_rgn_free(&d.eff); rt_rgn_free(&s.vis); rt_rgn_free(&s.eff);
}

/* CopyImage of a bitmap. LR_CREATEDIBSECTION makes a DIB section, in the source's own format
   when the source is one (same-size copies keep the bits exactly, alpha included) and 32 bits
   per pixel otherwise; LR_MONOCHROME a monochrome bitmap; anything else a device-dependent
   bitmap. LR_COPYRETURNORG returns the source when it already fits, and LR_COPYDELETEORG
   deletes it after copying. */
#define RT_LR_COPYRETURNORG 0x4u /* RT_LR_MONOCHROME and RT_LR_CREATEDIBSECTION are in res.c */
#define RT_LR_COPYDELETEORG 0x8u
static uint64_t rt_copy_bitmap(uint64_t hsrc, int cx, int cy, uint32_t flags) {
    rt_gdi_lock();
    RtBitmap *b = rt_bmp_get(hsrc);
    if (!b) { rt_gdi_unlock(); g_last_error = 6; return 0; }
    int w = cx ? cx : b->w, h = cy ? cy : b->h;
    bool mono = (flags & RT_LR_MONOCHROME) != 0, dib = !mono && (flags & RT_LR_CREATEDIBSECTION);
    if ((flags & RT_LR_COPYRETURNORG) && w == b->w && h == b->h && (!mono || b->bpp == 1) && (!dib || b->dib)) {
        rt_gdi_unlock();
        return hsrc;
    }
    uint64_t nb;
    if (dib) {
        uint8_t bi[40 + 1024]; memset(bi, 0, sizeof(bi));
        uint32_t hs = 40; uint16_t planes = 1, bpp = 32; int32_t height = h;
        if (b->dib) {
            memcpy(bi, b->bih, 40);
            int32_t sh; memcpy(&sh, b->bih + 8, 4);
            if (sh < 0) height = -h;
            bpp = (uint16_t)b->bpp;
            uint32_t comp; memcpy(&comp, b->bih + 16, 4);
            if (comp == 3) memcpy(bi + 40, b->masks, 12);
            else if (b->bpp <= 8) { uint32_t used = (uint32_t)b->ncolors; memcpy(bi + 32, &used, 4); memcpy(bi + 40, b->colors, 4 * (size_t)b->ncolors); }
        }
        memcpy(bi, &hs, 4); memcpy(bi + 4, &w, 4); memcpy(bi + 8, &height, 4); memcpy(bi + 12, &planes, 2); memcpy(bi + 14, &bpp, 2);
        memset(bi + 20, 0, 4); /* biSizeImage */
        rt_gdi_unlock();
        uint64_t bits = 0;
        nb = rt_gdi_create_dib_section(0, bi, 0, &bits, 0, 0);
        if (!nb) return 0;
        rt_gdi_lock();
        b = rt_bmp_get(hsrc);
    } else {
        nb = rt_bmp_new_ddb(w, h, mono || b->bpp == 1 ? 1 : 32);
        if (!nb) { rt_gdi_unlock(); return 0; } /* the original stays, LR_COPYDELETEORG or not */
    }
    RtBitmap *n = rt_bmp_get(nb);
    if (n && b) {
        if (n->dib && b->dib && n->w == b->w && n->h == b->h && n->bpp == b->bpp && n->width_bytes == b->width_bytes)
            memcpy(n->bits, b->bits, (size_t)n->width_bytes * (size_t)n->h);
        else rt_copy_bitmap_pixels(hsrc, b, nb, n);
    }
    rt_gdi_unlock();
    if (flags & RT_LR_COPYDELETEORG) rt_gdi_delete(hsrc);
    return nb;
}

RT_GUI_API(rt_api_copy_image) {
    /* CopyImage(h, type, cx, cy, flags): icons and cursors are copied by res.c */
    if (GU(1) == 1 || GU(1) == 2) { GRET(rt_icon_copy_image(GA(0), GI(2), GI(3), GU(4))); return; }
    if (GU(1) != 0) { g_last_error = 87; GRET(0); return; }
    GRET(rt_copy_bitmap(GA(0), GI(2), GI(3), GU(4)));
}

/* ---- dialog item helpers (messages to a child by its control ID) ---- */
static uint64_t rt_dlg_item(uint64_t hdlg, int id) {
    rt_wnd_lock();
    RtWnd *w = rt_wnd(hdlg);
    uint64_t r = 0;
    for (int c = w ? w->first_child : -1; c >= 0; c = g_wnds[c].next_sibling) if ((int)(uint32_t)g_wnds[c].id == id) { r = g_wnds[c].hwnd; break; }
    rt_wnd_unlock();
    if (!r) g_last_error = w ? 1421 : 1400; /* ERROR_CONTROL_ID_NOT_FOUND */
    return r;
}
RT_GUI_API(rt_api_get_dlg_item) { GRET(rt_dlg_item(GA(0), GI(1))); }
RT_GUI_API(rt_api_send_dlg_item_message_a) { uint64_t h = rt_dlg_item(GA(0), GI(1)); GRET(h ? rt_msg_send(h, GU(2), GA(3), GA(4), false) : 0); }
RT_GUI_API(rt_api_send_dlg_item_message_w) { uint64_t h = rt_dlg_item(GA(0), GI(1)); GRET(h ? rt_msg_send(h, GU(2), GA(3), GA(4), true) : 0); }
RT_GUI_API(rt_api_set_dlg_item_text_a) { uint64_t h = rt_dlg_item(GA(0), GI(1)); GRET(h ? rt_msg_send(h, WM_SETTEXT, 0, GA(2), false) : 0); }
RT_GUI_API(rt_api_set_dlg_item_text_w) { uint64_t h = rt_dlg_item(GA(0), GI(1)); GRET(h ? rt_msg_send(h, WM_SETTEXT, 0, GA(2), true) : 0); }
RT_GUI_API(rt_api_get_dlg_item_text_a) {
    uint64_t h = rt_dlg_item(GA(0), GI(1));
    if (!h) { if (GP(2) && GI(3) > 0) *(char *)GP(2) = 0; GRET(0); return; }
    GRET(rt_msg_send(h, WM_GETTEXT, (uint64_t)GI(3), GA(2), false));
}
RT_GUI_API(rt_api_get_dlg_item_text_w) {
    uint64_t h = rt_dlg_item(GA(0), GI(1));
    if (!h) { if (GP(2) && GI(3) > 0) *(uint16_t *)GP(2) = 0; GRET(0); return; }
    GRET(rt_msg_send(h, WM_GETTEXT, (uint64_t)GI(3), GA(2), true));
}
RT_GUI_API(rt_api_set_dlg_item_int) {
    char buf[24];
    if (GI(3)) snprintf(buf, sizeof(buf), "%d", GI(2)); else snprintf(buf, sizeof(buf), "%u", GU(2));
    uint64_t h = rt_dlg_item(GA(0), GI(1));
    GRET(h ? rt_msg_send(h, WM_SETTEXT, 0, (uint64_t)(uintptr_t)buf, false) : 0);
}
RT_GUI_API(rt_api_get_dlg_item_int) {
    /* GetDlgItemInt(hdlg, id, BOOL *translated, signed) */
    uint64_t h = rt_dlg_item(GA(0), GI(1));
    int32_t ok = 0;
    uint32_t v = 0;
    if (h) {
        char buf[64] = "";
        rt_msg_send(h, WM_GETTEXT, sizeof(buf), (uint64_t)(uintptr_t)buf, false);
        const char *p = buf;
        while (*p == ' ' || *p == '\t') p++;
        bool neg = false;
        if (GI(3) && *p == '-') { neg = true; p++; }
        if (*p >= '0' && *p <= '9') {
            uint64_t acc = 0;
            while (*p >= '0' && *p <= '9' && acc <= 0xFFFFFFFFu) acc = acc * 10 + (uint64_t)(*p++ - '0');
            while (*p == ' ' || *p == '\t') p++;
            bool range = GI(3) ? acc <= (neg ? 0x80000000u : 0x7FFFFFFFu) : acc <= 0xFFFFFFFFu;
            if (!*p && range) { ok = 1; v = neg ? (uint32_t)(-(int64_t)acc) : (uint32_t)acc; }
        }
    }
    if (GP(2)) memcpy(GP(2), &ok, 4);
    GRET(ok ? v : 0);
}
RT_GUI_API(rt_api_check_dlg_button) { uint64_t h = rt_dlg_item(GA(0), GI(1)); if (h) rt_msg_send(h, BM_SETCHECK, GU(2), 0, true); GRET(h != 0); }
RT_GUI_API(rt_api_is_dlg_button_checked) { uint64_t h = rt_dlg_item(GA(0), GI(1)); GRET(h ? rt_msg_send(h, BM_GETCHECK, 0, 0, true) : 0); }
RT_GUI_API(rt_api_check_radio_button) {
    for (int id = GI(1); id <= GI(2); id++) {
        uint64_t h = rt_dlg_item(GA(0), id);
        if (h) rt_msg_send(h, BM_SETCHECK, id == GI(3) ? 1 : 0, 0, true);
    }
    GRET(1);
}
