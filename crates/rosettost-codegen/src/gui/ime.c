/* ============================ imm32, uxtheme and dwmapi ============================
   imm32: input methods run through AppKit's NSTextInputClient on the window's content view,
   which sends committed text as WM_IME_CHAR (cocoa.c). The composition itself stays inside the
   input method's own window, so an input context here holds what the app sets (composition and
   candidate positions, the font, associations) and reports no composition string.

   uxtheme: no visual styles. OpenThemeData returns NULL, so apps and controls draw the classic
   look, and the calls that need a theme handle fail with E_HANDLE.

   dwmapi: AppKit composes the screen and draws the window frames, and there is no DWM glass to
   extend, so composition reads as disabled. Attributes that only tune the frame's appearance are
   accepted, and dark mode gives the title bar the dark appearance. */

/* ---- imm32 ---- */
typedef struct {
    bool used;
    uint8_t comp_form[28];       /* COMPOSITIONFORM */
    uint8_t cand_form[4][32];    /* CANDIDATEFORM per index */
    uint8_t font[92];            /* LOGFONTW */
    bool have_font;
} RtImc;
#define RT_IMC_BASE 0x0B000000ULL
#define RT_MAX_IMC 256
static RtImc g_imc[RT_MAX_IMC];
static struct { uint64_t hwnd, himc; } g_imc_assoc[1024];
static int g_imc_nassoc = 0;
static pthread_mutex_t g_imc_mu = PTHREAD_MUTEX_INITIALIZER;
#define RT_IMC_DEFAULT (RT_IMC_BASE | 1u)

static RtImc *rt_imc_get(uint64_t h) {
    if ((h & ~0xFFFFULL) != RT_IMC_BASE) return NULL;
    uint32_t i = (uint32_t)(h & 0xFFFFu);
    if (i == 1) g_imc[1].used = true; /* the default context always exists */
    return (i > 0 && i < RT_MAX_IMC && g_imc[i].used) ? &g_imc[i] : NULL;
}
static int rt_imc_assoc_find(uint64_t hwnd) {
    for (int i = 0; i < g_imc_nassoc; i++) if (g_imc_assoc[i].hwnd == hwnd) return i;
    return -1;
}
/* The context of `hwnd` (0 when the app took it away). Caller holds g_imc_mu. */
static uint64_t rt_imc_of(uint64_t hwnd) {
    int i = rt_imc_assoc_find(hwnd);
    if (i >= 0 && rt_wnd(hwnd)) return g_imc_assoc[i].himc;
    return RT_IMC_DEFAULT;
}
static void rt_imc_set(uint64_t hwnd, uint64_t himc, bool to_default) {
    int i = rt_imc_assoc_find(hwnd);
    if (to_default) { if (i >= 0) g_imc_assoc[i] = g_imc_assoc[--g_imc_nassoc]; return; }
    if (i < 0) {
        /* drop associations of windows that are gone before growing */
        for (int k = 0; k < g_imc_nassoc;) { if (!rt_wnd(g_imc_assoc[k].hwnd)) g_imc_assoc[k] = g_imc_assoc[--g_imc_nassoc]; else k++; }
        if (g_imc_nassoc >= 1024) return;
        i = g_imc_nassoc++;
        g_imc_assoc[i].hwnd = hwnd;
    }
    g_imc_assoc[i].himc = himc;
}

/* Whether the Mac's current input source is an input method (not a plain keyboard layout). */
static bool rt_ime_active(void) {
#ifdef __APPLE__
    if (rt_gui_headless()) return false;
    __block bool on = false;
    void (^q)(void) = ^{
        TISInputSourceRef src = TISCopyCurrentKeyboardInputSource();
        if (!src) return;
        CFStringRef type = (CFStringRef)TISGetInputSourceProperty(src, kTISPropertyInputSourceType);
        on = type && (CFEqual(type, kTISTypeKeyboardInputMode) || CFEqual(type, kTISTypeKeyboardInputMethodModeEnabled));
        CFRelease(src);
    };
    if ([NSThread isMainThread]) q(); else dispatch_sync(dispatch_get_main_queue(), q);
    return on;
#else
    return false;
#endif
}

RT_GUI_API(rt_api_imm_get_context) {
    if (!rt_wnd(GA(0))) { g_last_error = 1400; GRET(0); return; }
    pthread_mutex_lock(&g_imc_mu);
    uint64_t h = rt_imc_of(GA(0));
    pthread_mutex_unlock(&g_imc_mu);
    GRET(h);
}
RT_GUI_API(rt_api_imm_release_context) { GRET(1); }
/* ImmAssociateContext(hwnd, himc): the previous context. */
RT_GUI_API(rt_api_imm_associate_context) {
    if (!rt_wnd(GA(0)) || (GA(1) && !rt_imc_get(GA(1)))) { g_last_error = 87; GRET(0); return; }
    pthread_mutex_lock(&g_imc_mu);
    uint64_t prev = rt_imc_of(GA(0));
    rt_imc_set(GA(0), GA(1), false);
    pthread_mutex_unlock(&g_imc_mu);
    GRET(prev);
}
/* ImmAssociateContextEx(hwnd, himc, flags): IACE_CHILDREN 1, IACE_DEFAULT 0x10, IACE_IGNORENOCONTEXT 0x20. */
RT_GUI_API(rt_api_imm_associate_context_ex) {
    uint32_t flags = GU(2);
    if (!rt_wnd(GA(0)) || (GA(1) && !(flags & 0x10u) && !rt_imc_get(GA(1)))) { g_last_error = 87; GRET(0); return; }
    uint64_t list[512];
    int n = 0;
    list[n++] = GA(0);
    if (flags & 1u) n += rt_wnd_children(GA(0), list + 1, 511, true);
    pthread_mutex_lock(&g_imc_mu);
    for (int i = 0; i < n; i++) {
        if ((flags & 0x20u) && rt_imc_of(list[i]) == 0) continue;
        rt_imc_set(list[i], GA(1), (flags & 0x10u) != 0);
    }
    pthread_mutex_unlock(&g_imc_mu);
    GRET(1);
}
RT_GUI_API(rt_api_imm_create_context) {
    pthread_mutex_lock(&g_imc_mu);
    uint64_t h = 0;
    for (int i = 2; i < RT_MAX_IMC && !h; i++) if (!g_imc[i].used) { memset(&g_imc[i], 0, sizeof(g_imc[i])); g_imc[i].used = true; h = RT_IMC_BASE | (uint64_t)i; }
    pthread_mutex_unlock(&g_imc_mu);
    if (!h) g_last_error = 8;
    GRET(h);
}
RT_GUI_API(rt_api_imm_destroy_context) {
    pthread_mutex_lock(&g_imc_mu);
    RtImc *m = rt_imc_get(GA(0));
    bool ok = m && GA(0) != RT_IMC_DEFAULT; /* the default context cannot be destroyed */
    if (ok) {
        m->used = false;
        for (int i = 0; i < g_imc_nassoc; i++) if (g_imc_assoc[i].himc == GA(0)) g_imc_assoc[i].himc = RT_IMC_DEFAULT;
    }
    pthread_mutex_unlock(&g_imc_mu);
    if (!ok) g_last_error = 87;
    GRET(ok);
}
/* No composition string is ever held by the app: 0 bytes, or IMM_ERROR_GENERAL for a bad context. */
RT_GUI_API(rt_api_imm_get_composition_string) {
    pthread_mutex_lock(&g_imc_mu);
    bool ok = rt_imc_get(GA(0)) != NULL;
    pthread_mutex_unlock(&g_imc_mu);
    GRETI(ok ? 0 : -2);
}
/* The composition belongs to the input method's window, so the app cannot replace it. */
RT_GUI_API(rt_api_imm_set_composition_string) { g_last_error = 50; GRET(0); }
static bool rt_imc_copy(uint64_t himc, void *dst, const void *src_ptr, size_t n, int which, uint32_t index, bool set) {
    if (!src_ptr) return false;
    pthread_mutex_lock(&g_imc_mu);
    RtImc *m = rt_imc_get(himc);
    bool ok = m != NULL && index < 4;
    if (ok) {
        uint8_t *field = which == 0 ? m->comp_form : which == 1 ? m->cand_form[index] : m->font;
        if (set) { memcpy(field, src_ptr, n); if (which == 2) m->have_font = true; }
        else { if (which == 2 && !m->have_font) ok = false; else memcpy(dst, field, n); }
    }
    pthread_mutex_unlock(&g_imc_mu);
    return ok;
}
RT_GUI_API(rt_api_imm_set_composition_window) { GRET(rt_imc_copy(GA(0), NULL, GP(1), 28, 0, 0, true)); }
RT_GUI_API(rt_api_imm_get_composition_window) { GRET(rt_imc_copy(GA(0), GP(1), GP(1), 28, 0, 0, false)); }
RT_GUI_API(rt_api_imm_set_candidate_window) {
    const uint8_t *cf = GP(1);
    uint32_t idx = cf ? rd32((uint64_t)(uintptr_t)cf) : 4;
    GRET(rt_imc_copy(GA(0), NULL, cf, 32, 1, idx, true));
}
RT_GUI_API(rt_api_imm_get_candidate_window) { GRET(rt_imc_copy(GA(0), GP(2), GP(2), 32, 1, GU(1), false)); }
RT_GUI_API(rt_api_imm_set_composition_font_w) { GRET(rt_imc_copy(GA(0), NULL, GP(1), 92, 2, 0, true)); }
RT_GUI_API(rt_api_imm_get_composition_font_w) { GRET(rt_imc_copy(GA(0), GP(1), GP(1), 92, 2, 0, false)); }
/* The A forms keep a LOGFONTW: the face name converted, the rest copied. */
RT_GUI_API(rt_api_imm_set_composition_font_a) {
    const uint8_t *a = GP(1);
    if (!a) { GRET(0); return; }
    uint8_t w[92]; memset(w, 0, sizeof(w));
    memcpy(w, a, 28);
    uint16_t *face = rt_gui_a2w((const char *)(a + 28), (int)strnlen((const char *)(a + 28), 32));
    rt_gui_copy_w((uint16_t *)(w + 28), 32, face);
    free(face);
    GRET(rt_imc_copy(GA(0), NULL, w, 92, 2, 0, true));
}
RT_GUI_API(rt_api_imm_get_composition_font_a) {
    uint8_t *a = GP(1), w[92];
    if (!a || !rt_imc_copy(GA(0), w, w, 92, 2, 0, false)) { GRET(0); return; }
    memcpy(a, w, 28);
    uint16_t face[33]; memcpy(face, w + 28, 64); face[32] = 0;
    rt_gui_copy_a((char *)(a + 28), 32, face);
    GRET(1);
}
RT_GUI_API(rt_api_imm_get_open_status) {
    pthread_mutex_lock(&g_imc_mu);
    bool ok = rt_imc_get(GA(0)) != NULL;
    pthread_mutex_unlock(&g_imc_mu);
    GRET(ok && rt_ime_active());
}
/* The input method is turned on and off with the Mac's input menu; an app can only ask for the
   state it already has. */
RT_GUI_API(rt_api_imm_set_open_status) {
    pthread_mutex_lock(&g_imc_mu);
    bool ok = rt_imc_get(GA(0)) != NULL;
    pthread_mutex_unlock(&g_imc_mu);
    if (ok && (GI(1) != 0) == rt_ime_active()) { GRET(1); return; }
    g_last_error = ok ? 50 : 87;
    GRET(0);
}
/* ImmNotifyIME(himc, action, index, value): NI_COMPOSITIONSTR (0x15) with CPS_CANCEL (4) drops
   the input method's marked text; completing, closing candidates and the like have nothing
   held by the app to act on and succeed. */
RT_GUI_API(rt_api_imm_notify_ime) {
    uint32_t action = GU(1), index = GU(2);
    pthread_mutex_lock(&g_imc_mu);
    bool ok = rt_imc_get(GA(0)) != NULL;
    pthread_mutex_unlock(&g_imc_mu);
    if (!ok) { GRET(0); return; }
    if (action == 0x15u && index == 4u) {
#ifdef __APPLE__
        if (!rt_gui_headless()) dispatch_async(dispatch_get_main_queue(), ^{ [[NSTextInputContext currentInputContext] discardMarkedText]; });
#endif
        GRET(1);
        return;
    }
    GRET(action == 0x15u || action == 0x11u); /* NI_COMPOSITIONSTR, NI_CLOSECANDIDATE */
}
RT_GUI_API(rt_api_imm_is_ime) { GRET(rt_ime_active()); }
/* There is no separate default IME window: input methods talk to the content view. */
RT_GUI_API(rt_api_imm_get_default_ime_wnd) { GRET(0); }
RT_GUI_API(rt_api_imm_escape) { GRET(0); }

/* ---- uxtheme ---- */
#define RT_E_HANDLE_HR 0x80070006u
RT_GUI_API(rt_api_open_theme_data) { g_last_error = 1168; GRET(0); } /* ERROR_NOT_FOUND: no theme for any class */
RT_GUI_API(rt_api_close_theme_data) { GRET(RT_E_HANDLE_HR); }
RT_GUI_API(rt_api_is_theme_active) { GRET(0); }
RT_GUI_API(rt_api_is_app_themed) { GRET(0); }
RT_GUI_API(rt_api_is_composition_active) { GRET(0); }
/* The dark-mode exports Windows 10 1809 and later have only by ordinal (104, 106, 132, 133, 135,
   136, 137; 49 is OpenNcThemeData). Windows here run in the light app mode and draw the classic
   light way, so dark mode is never in use: an app may ask for it (AllowDarkModeForWindow,
   SetPreferredAppMode remember the request) but ShouldAppsUseDarkMode says no. */
static int g_preferred_app_mode = 0; /* PreferredAppMode: Default */
#define RT_MAX_DARK_WINDOWS 64
static uint64_t g_dark_allowed[RT_MAX_DARK_WINDOWS];
RT_GUI_API(rt_api_should_apps_use_dark_mode) { GRET(0); }
RT_GUI_API(rt_api_refresh_immersive_color_policy_state) { (void)c; }
RT_GUI_API(rt_api_get_is_immersive_color_using_high_contrast) { GRET(0); }
RT_GUI_API(rt_api_flush_menu_themes) { (void)c; }
RT_GUI_API(rt_api_set_preferred_app_mode) {
    int old = g_preferred_app_mode;
    if (GU(0) <= 4u) g_preferred_app_mode = (int)GU(0); /* Default, AllowDark, ForceDark, ForceLight, Max */
    GRETI(old);
}
/* AllowDarkModeForWindow(hwnd, allow): remembered per window for IsDarkModeAllowedForWindow. */
RT_GUI_API(rt_api_allow_dark_mode_for_window) {
    uint64_t h = GA(0);
    if (!rt_wnd(h)) { g_last_error = 1400; GRET(0); return; }
    int free_slot = -1, at = -1;
    rt_wnd_lock();
    for (int i = 0; i < RT_MAX_DARK_WINDOWS; i++) {
        if (g_dark_allowed[i] == h) at = i;
        else if (free_slot < 0 && (!g_dark_allowed[i] || !rt_wnd(g_dark_allowed[i]))) free_slot = i;
    }
    if (GI(1) && at < 0 && free_slot >= 0) g_dark_allowed[free_slot] = h;
    if (!GI(1) && at >= 0) g_dark_allowed[at] = 0;
    rt_wnd_unlock();
    GRET(1);
}
RT_GUI_API(rt_api_is_dark_mode_allowed_for_window) {
    uint64_t h = GA(0);
    bool r = false;
    rt_wnd_lock();
    for (int i = 0; i < RT_MAX_DARK_WINDOWS && !r; i++) r = h && g_dark_allowed[i] == h;
    rt_wnd_unlock();
    GRET(r);
}
RT_GUI_API(rt_api_get_window_theme) { GRET(0); }
/* SetWindowTheme turns visual styles on or off for a window; without them, every window
   already draws the classic way. */
RT_GUI_API(rt_api_set_window_theme) { GRET(rt_wnd(GA(0)) ? 0u : RT_E_INVALIDARG_HR); }
RT_GUI_API(rt_api_enable_theme_dialog_texture) { GRET(rt_wnd(GA(0)) ? 0u : RT_E_INVALIDARG_HR); }
/* With no theme handle, the system colors, brushes and metrics. */
RT_GUI_API(rt_api_get_theme_sys_color) { GRET(rt_sys_color(GI(1))); }
RT_GUI_API(rt_api_get_theme_sys_color_brush) { GRET(rt_gui_sys_color_brush(GI(1))); }
RT_GUI_API(rt_api_get_theme_sys_size) { GRETI(rt_sys_metric(GI(1))); }
/* Every call that reads or draws a part of a theme. */
RT_GUI_API(rt_api_theme_no_handle) { GRET(RT_E_HANDLE_HR); }
RT_GUI_API(rt_api_theme_part_bool_false) { GRET(0); }
/* DrawThemeParentBackground(hwnd, hdc, rect): the parent paints its background (WM_ERASEBKGND,
   then WM_PRINTCLIENT) into `hdc`, moved so the child's position lines up. */
RT_GUI_API(rt_api_draw_theme_parent_background) {
    RtWnd *w = rt_wnd(GA(0));
    if (!w || !rt_wnd_is_child(w)) { GRET(RT_E_FAIL_HR); return; }
    uint64_t parent = w->parent, hdc = GA(1);
    int dx = w->wr.l, dy = w->wr.t;
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(hdc);
    if (!dc) { rt_gdi_unlock(); GRET(RT_E_HANDLE_HR); return; }
    dc->st.vp_org_x -= dx; dc->st.vp_org_y -= dy;
    rt_gdi_unlock();
    rt_msg_send(parent, WM_ERASEBKGND, hdc, 0, true);
    rt_msg_send(parent, WM_PRINTCLIENT, hdc, 4u, true); /* PRF_CLIENT */
    rt_gdi_lock();
    if ((dc = rt_dc_get(hdc))) { dc->st.vp_org_x += dx; dc->st.vp_org_y += dy; }
    rt_gdi_unlock();
    GRET(0);
}
/* Buffered animation: none is ever running, so apps paint the final frame themselves. */
RT_GUI_API(rt_api_begin_buffered_animation) {
    /* (hwnd, hdc, from, to, format, params, HDC *from, HDC *to) */
    uint64_t zero = 0;
    if (GP(6)) memcpy(GP(6), &zero, 8);
    if (GP(7)) memcpy(GP(7), &zero, 8);
    GRET(0);
}
RT_GUI_API(rt_api_end_buffered_animation) { GRET(RT_E_INVALIDARG_HR); }
RT_GUI_API(rt_api_buffered_paint_render_animation) { GRET(0); }
RT_GUI_API(rt_api_buffered_paint_stop_all_animations) { GRET(0); }
RT_GUI_API(rt_api_buffered_paint_init) { GRET(0); }

/* ---- dwmapi ---- */
#define RT_DWM_E_COMPOSITIONDISABLED 0x80263001u
RT_GUI_API(rt_api_dwm_is_composition_enabled) {
    if (!GP(0)) { GRET(RT_E_INVALIDARG_HR); return; }
    int32_t f = 0;
    memcpy(GP(0), &f, 4);
    GRET(0);
}
RT_GUI_API(rt_api_dwm_extend_frame_into_client_area) { GRET(rt_wnd(GA(0)) ? RT_DWM_E_COMPOSITIONDISABLED : RT_E_HANDLE_HR); }
RT_GUI_API(rt_api_dwm_get_colorization_color) { GRET(RT_DWM_E_COMPOSITIONDISABLED); }
/* DwmGetWindowAttribute(hwnd, attr, pv, cb) */
RT_GUI_API(rt_api_dwm_get_window_attribute) {
    RtWnd *w = rt_wnd(GA(0));
    uint32_t attr = GU(1), cb = GU(3);
    uint8_t *pv = GP(2);
    if (!w) { GRET(RT_E_HANDLE_HR); return; }
    if (!pv) { GRET(RT_E_INVALIDARG_HR); return; }
    switch (attr) {
    case 1: case 14: { /* DWMWA_NCRENDERING_ENABLED, DWMWA_CLOAKED */
        if (cb != 4) break;
        uint32_t z = 0; memcpy(pv, &z, 4);
        GRET(0); return;
    }
    case 9: { /* DWMWA_EXTENDED_FRAME_BOUNDS: the window rectangle on screen */
        if (cb != 16) break;
        RtRect r = w->wr;
        if (rt_wnd_is_child(w)) { int ox = 0, oy = 0; RtWnd *p = rt_wnd(w->parent); if (p) rt_wnd_client_to_screen(p, &ox, &oy); r = rt_rect_offset(r, ox, oy); }
        rt_rect_write(pv, r);
        GRET(0); return;
    }
    default: break;
    }
    GRET(RT_E_INVALIDARG_HR);
}
/* DwmSetWindowAttribute(hwnd, attr, pv, cb) */
RT_GUI_API(rt_api_dwm_set_window_attribute) {
    RtWnd *w = rt_wnd(GA(0));
    uint32_t attr = GU(1), cb = GU(3);
    const uint8_t *pv = GP(2);
    if (!w) { GRET(RT_E_HANDLE_HR); return; }
    if (!pv || cb != 4) { GRET(RT_E_INVALIDARG_HR); return; }
    switch (attr) {
    case 19: case 20: { /* DWMWA_USE_IMMERSIVE_DARK_MODE (and its pre-20H1 number) */
#ifdef __APPLE__
        RtWnd *top = rt_wnd_top(w);
        bool dark = rd32((uint64_t)(uintptr_t)pv) != 0;
        if (top && top->ns_window) {
            uint64_t hwnd = top->hwnd;
            dispatch_async(dispatch_get_main_queue(), ^{
                RtWnd *tw = rt_wnd(hwnd);
                if (tw && tw->ns_window) [(__bridge NSWindow *)tw->ns_window setAppearance:[NSAppearance appearanceNamed:dark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua]];
            });
        }
#endif
        GRET(0); return;
    }
    /* hints about how the frame is drawn, which AppKit's frame does not take */
    case 2: case 3: case 4: case 6: case 7: case 8: case 10: case 11: case 12: case 15: case 16: case 17:
    case 33: case 34: case 35: case 36: case 38:
        GRET(0); return;
    default:
        GRET(RT_E_INVALIDARG_HR); return;
    }
}
