/* ============================ ole32: OLE initialization and drag and drop ============================
   RegisterDragDrop keeps the window's IDropTarget (a guest COM object) and registers the
   window's content view for dragged files and text. When something is dragged over the window
   from Finder or another app, cocoa.c asks here first: the window under the pointer, or its
   nearest ancestor with a drop target, gets DragEnter, DragOver, DragLeave and Drop through the
   guest's vtable, with an IDataObject that offers the pasteboard as CF_HDROP, CF_UNICODETEXT
   and CF_TEXT. Windows without one fall back to WM_DROPFILES (shell.c).

   DoDragDrop runs the drag loop of Windows over this app's own windows: until the source's
   QueryContinueDrag says to drop or cancel, it follows the mouse, calls the drop targets under
   it with the source's data object and asks the source for feedback. Mouse and keyboard input
   during the drag is consumed by the loop, as on Windows.
   shortcut: DoDragDrop only reaches this app's windows; dragging out to Finder or other apps
   needs an NSDraggingSession started from the mouse-down event */

#define RT_DRAGDROP_E_NOTREGISTERED 0x80040100u
#define RT_DRAGDROP_E_ALREADYREGISTERED 0x80040101u
#define RT_DRAGDROP_E_INVALIDHWND 0x80040102u
#define RT_DRAGDROP_S_DROP 0x00040100u
#define RT_DRAGDROP_S_CANCEL 0x00040101u
#define RT_DRAGDROP_S_USEDEFAULTCURSORS 0x00040102u
#define RT_DV_E_FORMATETC 0x80040064u
#define RT_DV_E_TYMED 0x80040069u
#define RT_DV_E_DVASPECT 0x8004006Bu
#define RT_DATA_S_SAMEFORMATETC 0x00040130u
#define RT_OLE_E_ADVISENOTSUPPORTED 0x80040003u

/* ---- OleInitialize ---- */
static _Thread_local uint32_t g_ole_inits;

/* OleInitialize(pvReserved): COM in a single-threaded apartment, then OLE on top. S_FALSE when
   the thread already initialized OLE. */
RT_GUI_API(rt_api_ole_initialize) {
    if (GA(0)) { GRET(RT_E_INVALIDARG_HR); return; }
    uint32_t hr = rt_co_initialize_ex(2u); /* COINIT_APARTMENTTHREADED */
    if (hr == 0x80010106u) { GRET(hr); return; } /* RPC_E_CHANGED_MODE: the thread is in the MTA */
    GRET(g_ole_inits++ ? RT_S_FALSE_HR : hr);
}
RT_GUI_API(rt_api_ole_uninitialize) {
    if (!g_ole_inits) return;
    g_ole_inits--;
    rt_co_uninitialize(c);
}

/* ---- drop target registrations ---- */
typedef struct { uint64_t hwnd, target; } RtOleDrop;
#define RT_MAX_OLE_DROPS 256
static RtOleDrop g_ole_drops[RT_MAX_OLE_DROPS];
static int g_ole_ndrops = 0;
static pthread_mutex_t g_ole_drop_mu = PTHREAD_MUTEX_INITIALIZER;

/* Calls method `slot` of guest COM object `obj` with up to four more arguments. */
static uint64_t rt_com_vcall(uint64_t obj, int slot, int nargs, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4) {
    if (!obj) return RT_E_POINTER_HR;
    uint64_t vtbl = rd64(obj);
    uint64_t fn = rd64(vtbl + 8u * (uint64_t)slot);
    uint64_t args[5] = { obj, a1, a2, a3, a4 };
    return (uint32_t)rt_gui_call(fn, nargs + 1, args);
}

static uint64_t rt_ole_target_of(uint64_t hwnd) {
    uint64_t t = 0;
    pthread_mutex_lock(&g_ole_drop_mu);
    for (int i = 0; i < g_ole_ndrops; i++) if (g_ole_drops[i].hwnd == hwnd) t = g_ole_drops[i].target;
    pthread_mutex_unlock(&g_ole_drop_mu);
    return t;
}

/* The window that takes a drop at screen point (x, y): the window there or its nearest
   ancestor with a drop target. 0 when none. */
static uint64_t rt_ole_drop_window_at(int32_t x, int32_t y, uint64_t *target) {
    for (uint64_t h = rt_window_from_point(x, y); h;) {
        RtWnd *w = rt_wnd(h);
        if (!w) break;
        uint64_t t = rt_ole_target_of(h);
        if (t) { *target = t; return h; }
        h = rt_wnd_is_child(w) ? w->parent : 0;
    }
    *target = 0;
    return 0;
}

#ifdef __APPLE__
static void rt_ole_platform_register(uint64_t hwnd) {
    RtWnd *w = rt_wnd(hwnd);
    RtWnd *top = w ? rt_wnd_top(w) : NULL;
    if (!top || !top->ns_view) return;
    uint64_t th = top->hwnd;
    void (^doit)(void) = ^{
        RtWnd *tw = rt_wnd(th);
        if (tw && tw->ns_view) [(__bridge NSView *)tw->ns_view registerForDraggedTypes:@[ NSPasteboardTypeFileURL, NSPasteboardTypeString ]];
    };
    if ([NSThread isMainThread]) doit(); else dispatch_async(dispatch_get_main_queue(), doit);
}
#else
static void rt_ole_platform_register(uint64_t hwnd) { (void)hwnd; }
#endif

/* RegisterDragDrop(hwnd, IDropTarget *): needs OleInitialize on the thread (CoInitialize alone
   gives E_OUTOFMEMORY, as on Windows). The registration holds a reference to the target. */
RT_GUI_API(rt_api_register_drag_drop) {
    uint64_t hwnd = GA(0), target = GA(1);
    if (!g_ole_inits) { GRET(RT_E_OUTOFMEMORY_HR); return; }
    if (!target) { GRET(RT_E_INVALIDARG_HR); return; }
    if (!rt_wnd(hwnd)) { GRET(RT_DRAGDROP_E_INVALIDHWND); return; }
    pthread_mutex_lock(&g_ole_drop_mu);
    bool dup = false;
    for (int i = 0; i < g_ole_ndrops; i++) if (g_ole_drops[i].hwnd == hwnd) dup = true;
    bool full = g_ole_ndrops == RT_MAX_OLE_DROPS;
    if (!dup && !full) { g_ole_drops[g_ole_ndrops].hwnd = hwnd; g_ole_drops[g_ole_ndrops].target = target; g_ole_ndrops++; }
    pthread_mutex_unlock(&g_ole_drop_mu);
    if (dup) { GRET(RT_DRAGDROP_E_ALREADYREGISTERED); return; }
    if (full) { GRET(RT_E_OUTOFMEMORY_HR); return; }
    rt_com_vcall(target, 1, 0, 0, 0, 0, 0); /* AddRef */
    rt_ole_platform_register(hwnd);
    GRET(RT_S_OK_HR);
}
/* RevokeDragDrop(hwnd): drops the registration and its reference. */
RT_GUI_API(rt_api_revoke_drag_drop) {
    uint64_t hwnd = GA(0), target = 0;
    pthread_mutex_lock(&g_ole_drop_mu);
    for (int i = 0; i < g_ole_ndrops; i++)
        if (g_ole_drops[i].hwnd == hwnd) { target = g_ole_drops[i].target; g_ole_drops[i] = g_ole_drops[--g_ole_ndrops]; break; }
    pthread_mutex_unlock(&g_ole_drop_mu);
    if (!target) { GRET(rt_wnd(hwnd) ? RT_DRAGDROP_E_NOTREGISTERED : RT_DRAGDROP_E_INVALIDHWND); return; }
    rt_com_vcall(target, 2, 0, 0, 0, 0, 0); /* Release */
    GRET(RT_S_OK_HR);
}

/* ReleaseStgMedium(STGMEDIUM *): tymed at 0, the handle or pointer at 8, pUnkForRelease at 16.
   As ole32 does: a stream or storage is always released and a TYMED_FILE name always freed;
   the other media (GlobalFree, DeleteObject, DeleteEnhMetaFile, and DeleteFile of the file)
   are freed only when no pUnkForRelease owns them, which is then released. */
RT_GUI_API(rt_api_release_stg_medium) {
    uint8_t *m = GP(0);
    if (!m) return;
    uint32_t tymed; uint64_t h, unk;
    memcpy(&tymed, m, 4); memcpy(&h, m + 8, 8); memcpy(&unk, m + 16, 8);
    if (h) {
        switch (tymed) {
        case 1: if (!unk) rt_gui_global_free(h); break;                  /* TYMED_HGLOBAL */
        case 2: {                                                        /* TYMED_FILE */
            /* the name is always freed; the file is deleted only when nobody owns it */
            if (!unk) {
                char *a = rt_gui_w2a((const uint16_t *)(uintptr_t)h, -1);
                char host[2048];
                if (rt_map_win_path(a, host, sizeof(host))) unlink(host);
                free(a);
            }
            rt_win_heap_free((void *)(uintptr_t)h);
            break;
        }
        case 4: case 8: rt_com_vcall(h, 2, 0, 0, 0, 0, 0); break;         /* TYMED_ISTREAM, TYMED_ISTORAGE: always released */
        case 16: case 64: if (!unk) rt_gdi_delete(h); break;       /* TYMED_GDI, TYMED_ENHMF */
        case 32: if (!unk) rt_gui_global_free(h); break;                 /* TYMED_MFPICT: the METAFILEPICT block */
        default: break;
        }
    }
    if (unk) rt_com_vcall(unk, 2, 0, 0, 0, 0, 0);
    uint32_t none = 0;
    uint64_t z = 0;
    memcpy(m, &none, 4); memcpy(m + 8, &z, 8); memcpy(m + 16, &z, 8);
}

/* ---- IDataObject over dragged files and text ---- */
typedef struct {
    uint64_t vtbl;
    uint32_t refs;
    char **files; int nfiles;  /* host paths */
    uint16_t *text;            /* UTF-16 */
} RtOleData;
typedef struct {
    uint64_t vtbl;
    uint32_t refs;
    uint16_t fmts[4]; int n, pos;
} RtOleFmtEnum;
static uint64_t g_oledata_vtbl[12], g_olefmt_vtbl[7];

static int rt_oledata_formats(const RtOleData *d, uint16_t *out) {
    int n = 0;
    if (d->nfiles) out[n++] = 15; /* CF_HDROP */
    if (d->text) { out[n++] = 13; out[n++] = 1; } /* CF_UNICODETEXT, CF_TEXT */
    return n;
}
/* FORMATETC: cfFormat (WORD) 0, ptd 8, dwAspect 16, lindex 20, tymed 24. */
static uint32_t rt_oledata_check(const RtOleData *d, const uint8_t *fe) {
    if (!fe) return RT_E_INVALIDARG_HR;
    uint16_t cf; uint32_t aspect, tymed;
    memcpy(&cf, fe, 2); memcpy(&aspect, fe + 16, 4); memcpy(&tymed, fe + 24, 4);
    uint16_t fmts[4];
    int n = rt_oledata_formats(d, fmts);
    bool known = false;
    for (int i = 0; i < n; i++) if (fmts[i] == cf) known = true;
    if (!known) return RT_DV_E_FORMATETC;
    if (aspect != 1u) return RT_DV_E_DVASPECT;      /* DVASPECT_CONTENT */
    if (!(tymed & 1u)) return RT_DV_E_TYMED;        /* TYMED_HGLOBAL */
    return RT_S_OK_HR;
}
RT_GUI_API(rt_oledata_query_interface) {
    bool ok = rt_iid_ole(GP(1), 0) || rt_iid_ole(GP(1), 0x0000010Eu); /* IUnknown, IDataObject */
    if (ok) __atomic_add_fetch(&((RtOleData *)GP(0))->refs, 1, __ATOMIC_SEQ_CST);
    rt_com_out(GP(2), ok ? GA(0) : 0);
    GRET(ok ? RT_S_OK_HR : RT_E_NOINTERFACE_HR);
}
RT_GUI_API(rt_oledata_add_ref) { GRET(__atomic_add_fetch(&((RtOleData *)GP(0))->refs, 1, __ATOMIC_SEQ_CST)); }
static uint32_t rt_oledata_unref(RtOleData *d) {
    uint32_t r = __atomic_sub_fetch(&d->refs, 1, __ATOMIC_SEQ_CST);
    if (r == 0) { for (int i = 0; i < d->nfiles; i++) free(d->files[i]); free(d->files); free(d->text); free(d); }
    return r;
}
RT_GUI_API(rt_oledata_release) { GRET(rt_oledata_unref(GP(0))); }
/* GetData(FORMATETC *, STGMEDIUM *): a new HGLOBAL each time, for the caller to release. */
RT_GUI_API(rt_oledata_get_data) {
    RtOleData *d = GP(0);
    const uint8_t *fe = GP(1);
    uint8_t *sm = GP(2);
    if (!sm) { GRET(RT_E_INVALIDARG_HR); return; }
    memset(sm, 0, 24);
    uint32_t hr = rt_oledata_check(d, fe);
    if (hr) { GRET(hr); return; }
    uint16_t cf; memcpy(&cf, fe, 2);
    uint64_t h = 0;
    if (cf == 15) h = rt_hdrop_new((const char *const *)d->files, d->nfiles, 0, 0, false);
    else if (cf == 13) {
        size_t n = rt_wcslen16(d->text);
        h = rt_gui_global_alloc((n + 1) * 2);
        uint8_t *p = h ? (uint8_t *)rt_gui_global_lock(h, NULL) : NULL;
        if (p) memcpy(p, d->text, (n + 1) * 2);
    } else {
        char *a = rt_gui_w2a(d->text, -1);
        size_t n = strlen(a);
        h = rt_gui_global_alloc(n + 1);
        uint8_t *p = h ? (uint8_t *)rt_gui_global_lock(h, NULL) : NULL;
        if (p) memcpy(p, a, n + 1);
        free(a);
    }
    if (!h) { GRET(RT_E_OUTOFMEMORY_HR); return; }
    uint32_t tymed = 1;
    memcpy(sm, &tymed, 4);
    memcpy(sm + 8, &h, 8);
    GRET(RT_S_OK_HR);
}
RT_GUI_API(rt_oledata_get_data_here) { GRET(RT_DV_E_FORMATETC); } /* the data lives only in new HGLOBALs */
RT_GUI_API(rt_oledata_query_get_data) { GRET(rt_oledata_check(GP(0), GP(1))); }
RT_GUI_API(rt_oledata_get_canonical_format_etc) {
    uint8_t *out = GP(2);
    if (!out) { GRET(RT_E_INVALIDARG_HR); return; }
    if (GP(1)) memcpy(out, GP(1), 32);
    uint64_t z = 0; memcpy(out + 8, &z, 8);
    GRET(RT_DATA_S_SAMEFORMATETC);
}
RT_GUI_API(rt_oledata_set_data) { GRET(RT_E_NOTIMPL_HR); } /* a drop's data is read-only */
static uint64_t rt_olefmt_new(const uint16_t *fmts, int n, int pos);
RT_GUI_API(rt_oledata_enum_format_etc) {
    RtOleData *d = GP(0);
    if (!GP(2)) { GRET(RT_E_INVALIDARG_HR); return; }
    rt_com_out(GP(2), 0);
    if (GU(1) != 1u) { GRET(RT_E_NOTIMPL_HR); return; } /* only DATADIR_GET */
    uint16_t fmts[4];
    int n = rt_oledata_formats(d, fmts);
    rt_com_out(GP(2), rt_olefmt_new(fmts, n, 0));
    GRET(RT_S_OK_HR);
}
RT_GUI_API(rt_oledata_no_advise) { GRET(RT_OLE_E_ADVISENOTSUPPORTED); }

RT_GUI_API(rt_olefmt_query_interface) {
    bool ok = rt_iid_ole(GP(1), 0) || rt_iid_ole(GP(1), 0x00000103u); /* IEnumFORMATETC */
    if (ok) __atomic_add_fetch(&((RtOleFmtEnum *)GP(0))->refs, 1, __ATOMIC_SEQ_CST);
    rt_com_out(GP(2), ok ? GA(0) : 0);
    GRET(ok ? RT_S_OK_HR : RT_E_NOINTERFACE_HR);
}
RT_GUI_API(rt_olefmt_add_ref) { GRET(__atomic_add_fetch(&((RtOleFmtEnum *)GP(0))->refs, 1, __ATOMIC_SEQ_CST)); }
RT_GUI_API(rt_olefmt_release) {
    RtOleFmtEnum *e = GP(0);
    uint32_t r = __atomic_sub_fetch(&e->refs, 1, __ATOMIC_SEQ_CST);
    if (r == 0) free(e);
    GRET(r);
}
RT_GUI_API(rt_olefmt_next) {
    RtOleFmtEnum *e = GP(0);
    uint32_t want = GU(1), got = 0;
    uint8_t *out = GP(2);
    if (!out || (want > 1 && !GP(3))) { GRET(RT_E_INVALIDARG_HR); return; }
    while (got < want && e->pos < e->n) {
        uint8_t *fe = out + 32u * got;
        memset(fe, 0, 32);
        uint32_t aspect = 1, tymed = 1;
        int32_t lindex = -1;
        memcpy(fe, &e->fmts[e->pos], 2); memcpy(fe + 16, &aspect, 4); memcpy(fe + 20, &lindex, 4); memcpy(fe + 24, &tymed, 4);
        e->pos++;
        got++;
    }
    if (GP(3)) memcpy(GP(3), &got, 4);
    GRET(got == want ? RT_S_OK_HR : RT_S_FALSE_HR);
}
RT_GUI_API(rt_olefmt_skip) {
    RtOleFmtEnum *e = GP(0);
    uint32_t k = GU(1), left = (uint32_t)(e->n - e->pos);
    e->pos += (int)RT_MIN(left, k);
    GRET(left >= k ? RT_S_OK_HR : RT_S_FALSE_HR);
}
RT_GUI_API(rt_olefmt_reset) { ((RtOleFmtEnum *)GP(0))->pos = 0; GRET(RT_S_OK_HR); }
RT_GUI_API(rt_olefmt_clone) {
    RtOleFmtEnum *e = GP(0);
    if (!GP(1)) { GRET(RT_E_INVALIDARG_HR); return; }
    rt_com_out(GP(1), rt_olefmt_new(e->fmts, e->n, e->pos));
    GRET(RT_S_OK_HR);
}

static pthread_once_t g_oledata_once = PTHREAD_ONCE_INIT;
static void rt_oledata_init(void) {
    RtGuiNativeFn d[12] = { rt_oledata_query_interface, rt_oledata_add_ref, rt_oledata_release, rt_oledata_get_data,
                            rt_oledata_get_data_here, rt_oledata_query_get_data, rt_oledata_get_canonical_format_etc,
                            rt_oledata_set_data, rt_oledata_enum_format_etc, rt_oledata_no_advise /* DAdvise */,
                            rt_oledata_no_advise /* DUnadvise */, rt_oledata_no_advise /* EnumDAdvise */ };
    rt_com_vtbl(g_oledata_vtbl, d, 12);
    RtGuiNativeFn f[7] = { rt_olefmt_query_interface, rt_olefmt_add_ref, rt_olefmt_release, rt_olefmt_next, rt_olefmt_skip, rt_olefmt_reset, rt_olefmt_clone };
    rt_com_vtbl(g_olefmt_vtbl, f, 7);
}
static uint64_t rt_olefmt_new(const uint16_t *fmts, int n, int pos) {
    pthread_once(&g_oledata_once, rt_oledata_init);
    RtOleFmtEnum *e = (RtOleFmtEnum *)rt_gui_xalloc(sizeof(RtOleFmtEnum));
    e->vtbl = (uint64_t)(uintptr_t)g_olefmt_vtbl;
    e->refs = 1;
    e->n = RT_MIN(n, 4);
    e->pos = pos;
    memcpy(e->fmts, fmts, sizeof(uint16_t) * (size_t)e->n);
    return (uint64_t)(uintptr_t)e;
}
/* A data object holding copies of `files` (host paths) and `text`. */
static uint64_t rt_oledata_new(const char *const *files, int nfiles, const uint16_t *text) {
    pthread_once(&g_oledata_once, rt_oledata_init);
    RtOleData *d = (RtOleData *)rt_gui_xalloc(sizeof(RtOleData));
    d->vtbl = (uint64_t)(uintptr_t)g_oledata_vtbl;
    d->refs = 1;
    if (nfiles > 0) {
        d->files = (char **)rt_gui_xalloc(sizeof(char *) * (size_t)nfiles);
        for (int i = 0; i < nfiles; i++) d->files[i] = strdup(files[i]);
        d->nfiles = nfiles;
    }
    if (text) d->text = rt_gui_wdup(text, -1);
    return (uint64_t)(uintptr_t)d;
}

/* ---- calling drop targets ---- */
/* IDropTarget: DragEnter 3 (data, keys, POINTL, &effect), DragOver 4 (keys, POINTL, &effect),
   DragLeave 5, Drop 6 (data, keys, POINTL, &effect). A POINTL travels in one register. */
static uint64_t rt_ole_pointl(int32_t x, int32_t y) { return (uint64_t)(uint32_t)x | ((uint64_t)(uint32_t)y << 32); }
static uint32_t rt_ole_target_enter(uint64_t t, uint64_t data, uint32_t keys, int32_t x, int32_t y, uint32_t ok) {
    uint32_t eff = ok;
    uint32_t hr = (uint32_t)rt_com_vcall(t, 3, 4, data, keys, rt_ole_pointl(x, y), (uint64_t)(uintptr_t)&eff);
    return hr ? 0 : (eff & ok);
}
static uint32_t rt_ole_target_over(uint64_t t, uint32_t keys, int32_t x, int32_t y, uint32_t ok) {
    uint32_t eff = ok;
    uint32_t hr = (uint32_t)rt_com_vcall(t, 4, 3, keys, rt_ole_pointl(x, y), (uint64_t)(uintptr_t)&eff, 0);
    return hr ? 0 : (eff & ok);
}
static void rt_ole_target_leave(uint64_t t) { rt_com_vcall(t, 5, 0, 0, 0, 0, 0); }
/* The drag holds its own reference to the target it talks to, from DragEnter until it leaves
   or drops: the target may revoke its registration (and the registration's reference) inside
   one of its own calls. */
static uint64_t rt_ole_target_hold(uint64_t t) { if (t) rt_com_vcall(t, 1, 0, 0, 0, 0, 0); return t; }
static void rt_ole_target_unhold(uint64_t t) { if (t) rt_com_vcall(t, 2, 0, 0, 0, 0, 0); }
static uint32_t rt_ole_target_drop(uint64_t t, uint64_t data, uint32_t keys, int32_t x, int32_t y, uint32_t ok) {
    uint32_t eff = ok;
    uint32_t hr = (uint32_t)rt_com_vcall(t, 6, 4, data, keys, rt_ole_pointl(x, y), (uint64_t)(uintptr_t)&eff);
    return hr ? 0 : (eff & ok);
}

/* ---- DoDragDrop ---- */
/* MK_* flags of the mouse buttons and modifier keys now. */
static uint32_t rt_ole_key_state(void) {
    uint32_t k = rt_mouse_key_flags();
    if (g_keys_async[0x12] & 0x80) k |= 0x20u; /* MK_ALT */
    return k;
}
static void rt_ole_cursor_now(void) {
#ifdef __APPLE__
    if (!rt_gui_headless() && g_ns_ready) {
        NSPoint p = [NSEvent mouseLocation];
        NSRect a = rt_ns_area();
        g_cursor_x = (int32_t)floor(p.x - a.origin.x);
        g_cursor_y = (int32_t)floor((a.origin.y + a.size.height) - p.y);
    }
#endif
}

/* DoDragDrop(IDataObject *, IDropSource *, dwOKEffects, pdwEffect) */
RT_GUI_API(rt_api_do_drag_drop) {
    uint64_t data = GA(0), source = GA(1);
    uint32_t ok_effects = GU(2);
    uint32_t *pdw = GP(3);
    if (!data || !source || !pdw) { GRET(RT_E_INVALIDARG_HR); return; }
    *pdw = 0;
    uint64_t cur_hwnd = 0, cur_target = 0;
    uint32_t effect = 0, hr = RT_DRAGDROP_S_CANCEL;
    bool escape = false;
    for (;;) {
        /* the loop takes the input that arrived: Escape cancels, the rest is dropped */
        uint8_t m[48];
        while (rt_peek_message(m, 0, WM_KEYDOWN, 0x0109u /* WM_KEYLAST */, 1)) {
            uint32_t msg; uint64_t wp;
            memcpy(&msg, m + 8, 4); memcpy(&wp, m + 16, 8);
            if (msg == WM_KEYDOWN && wp == 0x1B) escape = true;
        }
        while (rt_peek_message(m, 0, WM_MOUSEMOVE, 0x020Eu, 1)) {}
        rt_ole_cursor_now();
        if (g_keys_async[0x1B] & 0x80) escape = true;
        uint32_t keys = rt_ole_key_state();
        int32_t x = g_cursor_x, y = g_cursor_y;
        uint32_t q = (uint32_t)rt_com_vcall(source, 3, 2, escape ? 1 : 0, keys, 0, 0); /* QueryContinueDrag */
        uint64_t target = 0;
        uint64_t hwnd = rt_ole_drop_window_at(x, y, &target);
        if (q == RT_S_OK_HR || q == RT_DRAGDROP_S_DROP) {
            if (hwnd != cur_hwnd || target != cur_target) {
                if (cur_target) { rt_ole_target_leave(cur_target); rt_ole_target_unhold(cur_target); }
                cur_hwnd = hwnd;
                cur_target = rt_ole_target_hold(target);
                effect = cur_target ? rt_ole_target_enter(cur_target, data, keys, x, y, ok_effects) : 0;
            } else if (cur_target) {
                effect = rt_ole_target_over(cur_target, keys, x, y, ok_effects);
            } else effect = 0;
        }
        if (q == RT_S_OK_HR) {
            rt_com_vcall(source, 4, 1, effect, 0, 0, 0); /* GiveFeedback: the default cursors are AppKit's */
            uint64_t deadline = rt_monotonic_ns() + 50000000ULL;
            if (!rt_platform_pump(deadline)) {
                struct timespec ts = { 0, 10000000L };
                nanosleep(&ts, NULL);
            }
            continue;
        }
        if (q == RT_DRAGDROP_S_DROP) {
            if (cur_target && effect) { effect = rt_ole_target_drop(cur_target, data, keys, x, y, ok_effects); hr = RT_DRAGDROP_S_DROP; }
            else { if (cur_target) rt_ole_target_leave(cur_target); effect = 0; hr = RT_DRAGDROP_S_DROP; }
            rt_ole_target_unhold(cur_target);
        } else {
            /* DRAGDROP_S_CANCEL, or a failure the source reports */
            if (cur_target) rt_ole_target_leave(cur_target);
            rt_ole_target_unhold(cur_target);
            effect = 0;
            hr = q == RT_DRAGDROP_S_CANCEL ? RT_DRAGDROP_S_CANCEL : q;
        }
        break;
    }
    *pdw = effect;
    GRET(hr);
}

/* ---- drags from AppKit (cocoa.c) ---- */
#ifdef __APPLE__
typedef struct { uint64_t hwnd, target, data; uint32_t effect; } RtOleAppKitDrag;
static RtOleAppKitDrag g_ole_drag;

static uint32_t rt_ole_effects_from_ns(NSDragOperation op) {
    uint32_t e = 0;
    if (op & NSDragOperationCopy) e |= 1u;                          /* DROPEFFECT_COPY */
    if (op & (NSDragOperationMove | NSDragOperationGeneric)) e |= 2u; /* DROPEFFECT_MOVE */
    if (op & NSDragOperationLink) e |= 4u;                          /* DROPEFFECT_LINK */
    return e;
}
static NSDragOperation rt_ole_ns_from_effect(uint32_t e) {
    if (e & 1u) return NSDragOperationCopy;
    if (e & 2u) return NSDragOperationMove;
    if (e & 4u) return NSDragOperationLink;
    return NSDragOperationNone;
}
/* Option is the Mac's copy key, as Ctrl is on Windows, so it reads as MK_CONTROL. */
static uint32_t rt_ole_keys_from_ns(void) {
    NSEventModifierFlags f = [NSEvent modifierFlags];
    uint32_t k = 0x1u; /* MK_LBUTTON: a drag holds the button */
    if (f & NSEventModifierFlagShift) k |= 0x4u;
    if (f & NSEventModifierFlagOption) k |= 0x8u;
    if (f & NSEventModifierFlagCommand) k |= 0x20u; /* MK_ALT */
    return k;
}
static uint64_t rt_ole_data_from_pasteboard(NSPasteboard *pb) {
    NSArray<NSURL *> *urls = [pb readObjectsForClasses:@[ [NSURL class] ] options:@{ NSPasteboardURLReadingFileURLsOnlyKey: @YES }];
    const char *paths[256];
    int n = 0;
    for (NSURL *u in urls) { if (n < 256 && [u fileSystemRepresentation]) paths[n++] = [u fileSystemRepresentation]; }
    NSString *s = n ? nil : [pb stringForType:NSPasteboardTypeString];
    uint16_t *text = NULL;
    if (s) {
        NSUInteger len = [s length];
        text = (uint16_t *)rt_gui_xalloc((len + 1) * 2);
        [s getCharacters:(unichar *)text range:NSMakeRange(0, len)];
        text[len] = 0;
    }
    if (!n && !text) return 0;
    uint64_t d = rt_oledata_new(paths, n, text);
    free(text);
    return d;
}
static void rt_ole_drag_end(void) {
    if (g_ole_drag.data) rt_oledata_unref((RtOleData *)(uintptr_t)g_ole_drag.data);
    rt_ole_target_unhold(g_ole_drag.target);
    memset(&g_ole_drag, 0, sizeof(g_ole_drag));
}

/* A drag from AppKit over top-level window `top` at content view point p: kind 0 entered,
   1 updated, 2 exited, 3 dropped. Returns false when no OLE drop target is under the point, so
   the WM_DROPFILES path handles it. */
static bool rt_ole_appkit_drag(uint64_t top, int kind, NSPoint p, id<NSDraggingInfo> info, NSDragOperation *op) {
    *op = NSDragOperationNone;
    /* A new drag starts clean: a window destroyed during the last one may never have seen its
       exit, which would leave that drag's data and target here. */
    if (kind == 0 && (g_ole_drag.data || g_ole_drag.target)) {
        if (g_ole_drag.target) rt_ole_target_leave(g_ole_drag.target);
        rt_ole_drag_end();
    }
    RtWnd *t = rt_wnd(top);
    if (!t || t->tid != (uint32_t)rt_thread_id()) return false; /* shortcut: only windows of the main thread take OLE drops */
    int32_t x = t->wr.l + (int32_t)floor(p.x), y = t->wr.t + t->caption_h + (int32_t)floor(p.y);
    if (kind == 2) {
        bool had = g_ole_drag.target != 0;
        if (had) rt_ole_target_leave(g_ole_drag.target);
        rt_ole_drag_end();
        return had;
    }
    uint64_t target = 0;
    uint64_t hwnd = rt_ole_drop_window_at(x, y, &target);
    uint32_t ok = rt_ole_effects_from_ns([info draggingSourceOperationMask]);
    uint32_t keys = rt_ole_keys_from_ns();
    if (!g_ole_drag.data) g_ole_drag.data = rt_ole_data_from_pasteboard([info draggingPasteboard]);
    if (!g_ole_drag.data) return false;
    if (hwnd != g_ole_drag.hwnd || target != g_ole_drag.target) {
        if (g_ole_drag.target) { rt_ole_target_leave(g_ole_drag.target); rt_ole_target_unhold(g_ole_drag.target); }
        g_ole_drag.hwnd = hwnd;
        g_ole_drag.target = rt_ole_target_hold(target);
        g_ole_drag.effect = target ? rt_ole_target_enter(target, g_ole_drag.data, keys, x, y, ok) : 0;
    } else if (target && kind == 1) {
        g_ole_drag.effect = rt_ole_target_over(target, keys, x, y, ok);
    }
    if (!target) {
        if (kind == 3) rt_ole_drag_end();
        return false;
    }
    if (kind == 3) {
        uint32_t e = g_ole_drag.effect ? rt_ole_target_drop(target, g_ole_drag.data, keys & ~0x1u, x, y, ok) : 0;
        if (!g_ole_drag.effect) rt_ole_target_leave(target);
        rt_ole_drag_end();
        *op = rt_ole_ns_from_effect(e);
        return true;
    }
    *op = rt_ole_ns_from_effect(g_ole_drag.effect);
    return true;
}
#endif
