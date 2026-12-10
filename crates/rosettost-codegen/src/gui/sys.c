/* ============================ System metrics, colors, atoms, clipboard ============================
   Metrics describe the frames Rosettost really draws: top-level windows have the NSWindow
   title bar and no visible border, so SM_CXFRAME and friends are 0 and AdjustWindowRect adds
   only the title bar (the menu bar is the Mac's, outside the window). The screen is 96 DPI;
   Retina backing scales apply below GDI. */

static int rt_sys_metric(int i) {
    RtRect scr, work;
    rt_screen_rect(&scr);
    rt_screen_work_area(&work);
    switch (i) {
    case 0: return scr.r - scr.l;          /* SM_CXSCREEN */
    case 1: return scr.b - scr.t;          /* SM_CYSCREEN */
    case 2: return 17;                     /* SM_CXVSCROLL */
    case 3: return 17;                     /* SM_CYHSCROLL */
    case 4: return rt_gui_caption_height(WS_CAPTION, 0); /* SM_CYCAPTION */
    case 5: case 6: return 1;              /* SM_CXBORDER, SM_CYBORDER */
    case 7: case 8: return 0;              /* SM_CXDLGFRAME, SM_CYDLGFRAME (SM_CXFIXEDFRAME) */
    case 9: return 17;                     /* SM_CYVTHUMB */
    case 10: return 17;                    /* SM_CXHTHUMB */
    case 11: case 12: return 32;           /* SM_CXICON, SM_CYICON */
    case 13: case 14: return 32;           /* SM_CXCURSOR, SM_CYCURSOR */
    case 15: return 20;                    /* SM_CYMENU */
    case 16: return work.r - work.l;       /* SM_CXFULLSCREEN */
    case 17: return work.b - work.t - rt_gui_caption_height(WS_CAPTION, 0); /* SM_CYFULLSCREEN */
    case 19: return 1;                     /* SM_MOUSEPRESENT */
    case 20: return 17;                    /* SM_CYVSCROLL */
    case 21: return 17;                    /* SM_CXHSCROLL */
    case 23: return 0;                     /* SM_SWAPBUTTON */
    case 28: return 112;                   /* SM_CXMIN */
    case 29: return 27;                    /* SM_CYMIN */
    case 30: case 31: return 25;           /* SM_CXSIZE, SM_CYSIZE */
    case 32: case 33: return 0;            /* SM_CXFRAME, SM_CYFRAME */
    case 34: return 112;                   /* SM_CXMINTRACK */
    case 35: return 27;                    /* SM_CYMINTRACK */
    case 36: case 37: return 4;            /* SM_CXDOUBLECLK, SM_CYDOUBLECLK */
    case 38: case 39: return 75;           /* SM_CXICONSPACING */
    case 41: return 0;                     /* SM_PENWINDOWS */
    case 42: return 0;                     /* SM_DBCSENABLED */
    case 43: return 3;                     /* SM_CMOUSEBUTTONS */
    case 45: case 46: return 2;            /* SM_CXEDGE, SM_CYEDGE */
    case 49: case 50: return 16;           /* SM_CXSMICON, SM_CYSMICON */
    case 51: return 20;                    /* SM_CYSMCAPTION */
    case 52: case 53: return 20;           /* SM_CXSMSIZE */
    case 54: case 55: return 19;           /* SM_CXMENUSIZE */
    case 56: return 8;                     /* SM_ARRANGE */
    case 59: return work.r - work.l;       /* SM_CXMAXTRACK */
    case 60: return work.b - work.t;       /* SM_CYMAXTRACK */
    case 61: return work.r - work.l;       /* SM_CXMAXIMIZED */
    case 62: return work.b - work.t;       /* SM_CYMAXIMIZED */
    case 63: return 3;                     /* SM_NETWORK */
    case 67: return 0;                     /* SM_CLEANBOOT */
    case 68: case 69: return 4;            /* SM_CXDRAG, SM_CYDRAG */
    case 70: return 0;                     /* SM_SHOWSOUNDS */
    case 71: case 72: return 13;           /* SM_CXMENUCHECK */
    case 73: return 0;                     /* SM_SLOWMACHINE */
    case 74: return 0;                     /* SM_MIDEASTENABLED */
    case 75: return 1;                     /* SM_MOUSEWHEELPRESENT */
    case 76: return scr.l;                 /* SM_XVIRTUALSCREEN */
    case 77: return scr.t;                 /* SM_YVIRTUALSCREEN */
    case 78: return scr.r - scr.l;         /* SM_CXVIRTUALSCREEN */
    case 79: return scr.b - scr.t;         /* SM_CYVIRTUALSCREEN */
    case 80: return 1;                     /* SM_CMONITORS */
    case 81: return 1;                     /* SM_SAMEDISPLAYFORMAT */
    case 82: return 0;                     /* SM_IMMENABLED */
    case 83: case 84: return 1;            /* SM_CXFOCUSBORDER */
    case 86: return 0;                     /* SM_TABLETPC */
    case 87: return 0;                     /* SM_MEDIACENTER */
    case 92: return 0;                     /* SM_CXPADDEDBORDER */
    case 0x1000: return 0;                 /* SM_REMOTESESSION */
    default: return 0;
    }
}

/* Classic Windows 10 system colors (COLORREF), indexed by COLOR_*. */
static const uint32_t k_sys_colors[31] = {
    0xC8C8C8, /* 0 COLOR_SCROLLBAR */       0x000000, /* 1 COLOR_BACKGROUND */
    0xD1B499, /* 2 COLOR_ACTIVECAPTION */   0xDBCDBF, /* 3 COLOR_INACTIVECAPTION */
    0xF0F0F0, /* 4 COLOR_MENU */            0xFFFFFF, /* 5 COLOR_WINDOW */
    0x646464, /* 6 COLOR_WINDOWFRAME */     0x000000, /* 7 COLOR_MENUTEXT */
    0x000000, /* 8 COLOR_WINDOWTEXT */      0x000000, /* 9 COLOR_CAPTIONTEXT */
    0xB4B4B4, /* 10 COLOR_ACTIVEBORDER */   0xFCF7F4, /* 11 COLOR_INACTIVEBORDER */
    0xABABAB, /* 12 COLOR_APPWORKSPACE */   0xD77800, /* 13 COLOR_HIGHLIGHT */
    0xFFFFFF, /* 14 COLOR_HIGHLIGHTTEXT */  0xF0F0F0, /* 15 COLOR_BTNFACE */
    0xA0A0A0, /* 16 COLOR_BTNSHADOW */      0x6D6D6D, /* 17 COLOR_GRAYTEXT */
    0x000000, /* 18 COLOR_BTNTEXT */        0x000000, /* 19 COLOR_INACTIVECAPTIONTEXT */
    0xFFFFFF, /* 20 COLOR_BTNHIGHLIGHT */   0x696969, /* 21 COLOR_3DDKSHADOW */
    0xE3E3E3, /* 22 COLOR_3DLIGHT */        0x000000, /* 23 COLOR_INFOTEXT */
    0xE1FFFF, /* 24 COLOR_INFOBK */         0x000000, /* 25 (unused) */
    0xCC6600, /* 26 COLOR_HOTLIGHT */       0xEAD1B9, /* 27 COLOR_GRADIENTACTIVECAPTION */
    0xF2E4D7, /* 28 COLOR_GRADIENTINACTIVECAPTION */ 0xFF9933, /* 29 COLOR_MENUHILIGHT */
    0xF0F0F0, /* 30 COLOR_MENUBAR */
};
static uint32_t rt_sys_color(int i) { return (i >= 0 && i < 31) ? k_sys_colors[i] : 0; }

static uint64_t g_sys_brushes[31];
static pthread_mutex_t g_sys_brush_mu = PTHREAD_MUTEX_INITIALIZER;
/* GetSysColorBrush: shared brushes that DeleteObject leaves alone. */
static uint64_t rt_gui_sys_color_brush(int i) {
    if (i < 0 || i >= 31) return 0;
    pthread_mutex_lock(&g_sys_brush_mu);
    if (!g_sys_brushes[i]) {
        rt_gdi_lock();
        g_sys_brushes[i] = rt_gdi_new_brush(0, k_sys_colors[i], 0);
        RtGdiObj *o = rt_gdi_get(g_sys_brushes[i], RT_GO_BRUSH);
        if (o) o->stock = true;
        rt_gdi_unlock();
    }
    uint64_t r = g_sys_brushes[i];
    pthread_mutex_unlock(&g_sys_brush_mu);
    return r;
}

/* ---- atoms ----
   Global atoms, registered window messages and clipboard formats share the global atom
   table of the system information glue, as on Windows. Names are UTF-8 there. */
static uint16_t rt_global_atom_add(const uint16_t *name) {
    if (!name || !*name) { g_last_error = 87; return 0; }
    char *a = rt_gui_w2a(name, -1);
    uint16_t r = (uint16_t)rt_win_atom(a, 0);
    free(a);
    return r;
}
static uint16_t rt_global_atom_find(const uint16_t *name) {
    if (!name || !*name) return 0;
    char *a = rt_gui_w2a(name, -1);
    uint32_t saved = g_last_error;
    uint16_t r = (uint16_t)rt_win_atom(a, 1);
    g_last_error = saved;
    free(a);
    return r;
}
static int rt_global_atom_name(uint16_t atom, uint16_t *buf, int cap) {
    char tmp[300];
    if (atom < 0xC000) snprintf(tmp, sizeof(tmp), "#%u", atom);
    else {
        pthread_mutex_lock(&g_atom_mu);
        int i = atom - 0xC000;
        bool ok = i < 0x4000 && g_atoms[i].refs;
        if (ok) snprintf(tmp, sizeof(tmp), "%s", g_atoms[i].name);
        pthread_mutex_unlock(&g_atom_mu);
        if (!ok) { g_last_error = 6; return 0; }
    }
    uint16_t *w = rt_gui_a2w(tmp, -1);
    int n = rt_gui_copy_w(buf, cap, w);
    free(w);
    return n;
}

/* GMEM_MOVEABLE blocks from the heap glue (the handle is the block). */
static uint64_t rt_gui_global_alloc(size_t n) { return rt_win_global_alloc(0x42u, n ? n : 1); }
static void *rt_gui_global_lock(uint64_t h, size_t *size) {
    if (!h) return NULL;
    if (size) *size = rt_win_heap_size((void *)(uintptr_t)h);
    return (void *)(uintptr_t)h;
}
static void rt_gui_global_free(uint64_t h) { if (h) rt_win_heap_free((void *)(uintptr_t)h); }

/* ---- clipboard ----
   The Windows clipboard maps onto the general NSPasteboard: CF_UNICODETEXT, CF_TEXT and
   CF_OEMTEXT are its plain text (UTF-16 or UTF-8, converted on the way), other formats stay
   within this process. Data handed to SetClipboardData is an HGLOBAL; GetClipboardData
   returns one the clipboard owns. */
static uint64_t g_clip_owner = 0, g_clip_open = 0;
static bool g_clip_is_open = false;
static uint32_t g_clip_open_tid = 0;
typedef struct { uint32_t fmt; uint64_t hmem; } RtClipItem;
static RtClipItem g_clip_items[32];
static int g_clip_n = 0;
static uint64_t g_clip_seq = 1;
/* Text handles converted for GetClipboardData (CF_TEXT, CF_OEMTEXT, CF_UNICODETEXT), kept until
   the clipboard's contents change. Stale ones a caller may still hold wait in g_clip_old until the
   clipboard is emptied or opened again. */
static uint64_t g_clip_synth[3];
static uint64_t *g_clip_old; static int g_clip_nold;
static pthread_mutex_t g_clip_mu = PTHREAD_MUTEX_INITIALIZER;
static int rt_clip_synth_slot(uint32_t fmt) { return fmt == 1 ? 0 : fmt == 7 ? 1 : fmt == 13 ? 2 : -1; }
static void rt_clip_drop_synth(void) {
    for (int i = 0; i < 3; i++) if (g_clip_synth[i]) { rt_gui_global_free(g_clip_synth[i]); g_clip_synth[i] = 0; }
    for (int i = 0; i < g_clip_nold; i++) rt_gui_global_free(g_clip_old[i]);
    free(g_clip_old); g_clip_old = NULL; g_clip_nold = 0;
}
/* New text in `fmt` makes the converted handles stale. Setting a format ends only that format's
   handle (GetClipboardData), so the other formats' handles stay valid at least until EmptyClipboard or
   CloseClipboard. */
static void rt_clip_retire_synth(uint32_t fmt) {
    for (int i = 0; i < 3; i++) if (g_clip_synth[i]) {
        uint64_t *o = i == rt_clip_synth_slot(fmt) ? NULL : (uint64_t *)realloc(g_clip_old, sizeof(uint64_t) * (size_t)(g_clip_nold + 1));
        if (o) { g_clip_old = o; g_clip_old[g_clip_nold++] = g_clip_synth[i]; }
        else rt_gui_global_free(g_clip_synth[i]);
        g_clip_synth[i] = 0;
    }
}
static int64_t g_clip_seen_change = -1;


#ifdef __APPLE__
/* The clipboard is the general pasteboard. ROSETTOST_TEST_PASTEBOARD=<name> uses a private
   named pasteboard instead, so tests don't overwrite the user's clipboard. */
static NSPasteboard *rt_pb(void) {
    const char *name = getenv("ROSETTOST_TEST_PASTEBOARD");
    if (name && *name) return [NSPasteboard pasteboardWithName:[NSString stringWithUTF8String:name]];
    return [NSPasteboard generalPasteboard];
}
static NSInteger rt_pb_change(void) { return rt_gui_headless() ? 0 : [rt_pb() changeCount]; }
#endif
/* Text on the Mac pasteboard as UTF-16 (caller frees), or NULL. */
static uint16_t *rt_pb_get_text(void) {
#ifdef __APPLE__
    if (rt_gui_headless()) return NULL;
    NSString *s = [rt_pb() stringForType:NSPasteboardTypeString];
    if (!s) return NULL;
    /* Windows text uses CR LF line ends */
    s = [[s stringByReplacingOccurrencesOfString:@"\r\n" withString:@"\n"] stringByReplacingOccurrencesOfString:@"\n" withString:@"\r\n"];
    NSUInteger n = [s length];
    uint16_t *w = (uint16_t *)rt_gui_xalloc((n + 1) * 2);
    [s getCharacters:(unichar *)w range:NSMakeRange(0, n)];
    w[n] = 0;
    return w;
#else
    return NULL;
#endif
}
static void rt_pb_set_text(const uint16_t *w, size_t n) {
#ifdef __APPLE__
    if (rt_gui_headless()) return;
    NSString *s = [NSString stringWithCharacters:(const unichar *)w length:n];
    s = [s stringByReplacingOccurrencesOfString:@"\r\n" withString:@"\n"];
    NSPasteboard *pb = rt_pb();
    [pb clearContents];
    [pb setString:s forType:NSPasteboardTypeString];
    g_clip_seen_change = (int64_t)[pb changeCount];
#else
    (void)w; (void)n;
#endif
}

static bool rt_clip_open(uint64_t hwnd) {
    pthread_mutex_lock(&g_clip_mu);
    if (g_clip_is_open && g_clip_open_tid != (uint32_t)rt_thread_id()) { pthread_mutex_unlock(&g_clip_mu); g_last_error = 5; return false; }
    g_clip_is_open = true; g_clip_open = hwnd; g_clip_open_tid = (uint32_t)rt_thread_id();
    pthread_mutex_unlock(&g_clip_mu);
    rt_clip_drop_synth(); /* the pasteboard may have changed since the last session */
#ifdef __APPLE__
    /* Another app changed the pasteboard: our private formats are stale. */
    NSInteger ch = rt_pb_change();
    if (g_clip_seen_change >= 0 && ch != g_clip_seen_change) {
        for (int i = 0; i < g_clip_n; i++) rt_gui_global_free(g_clip_items[i].hmem);
        g_clip_n = 0;
        g_clip_owner = 0;
    }
    g_clip_seen_change = ch;
#endif
    return true;
}
static bool rt_clip_close(void) {
    pthread_mutex_lock(&g_clip_mu);
    /* only the thread that opened the clipboard closes it */
    bool ok = g_clip_is_open && g_clip_open_tid == (uint32_t)rt_thread_id();
    if (ok) g_clip_is_open = false;
    pthread_mutex_unlock(&g_clip_mu);
    if (!ok) g_last_error = 1418; /* ERROR_CLIPBOARD_NOT_OPEN */
    return ok;
}
static bool rt_clip_empty(void) {
    if (!g_clip_is_open) { g_last_error = 1418; return false; }
    if (g_clip_owner && g_clip_owner != g_clip_open && rt_wnd(g_clip_owner)) rt_msg_send(g_clip_owner, WM_DESTROYCLIPBOARD, 0, 0, true);
    for (int i = 0; i < g_clip_n; i++) rt_gui_global_free(g_clip_items[i].hmem);
    g_clip_n = 0;
    rt_clip_drop_synth();
    g_clip_owner = g_clip_open;
    g_clip_seq++;
#ifdef __APPLE__
    if (!rt_gui_headless()) { [rt_pb() clearContents]; g_clip_seen_change = rt_pb_change(); }
#endif
    return true;
}
static uint64_t rt_clip_set(uint32_t fmt, uint64_t hmem) {
    if (!g_clip_is_open) { g_last_error = 1418; return 0; }
    int at = -1;
    for (int i = 0; i < g_clip_n; i++) if (g_clip_items[i].fmt == fmt) at = i;
    if (at < 0) {
        if (g_clip_n >= 32) { g_last_error = 8; return 0; } /* table full: the caller keeps the memory */
        at = g_clip_n++;
    } else rt_gui_global_free(g_clip_items[at].hmem);
    g_clip_items[at].fmt = fmt; g_clip_items[at].hmem = hmem;
    if (rt_clip_synth_slot(fmt) >= 0) rt_clip_retire_synth(fmt);
    g_clip_seq++;
    if (hmem && (fmt == 13 || fmt == 1 || fmt == 7)) {
        size_t sz = 0;
        void *p = rt_gui_global_lock(hmem, &sz);
        if (p) {
            if (fmt == 13) { size_t n = 0; const uint16_t *w = (const uint16_t *)p; while (n * 2 + 1 < sz && w[n]) n++; rt_pb_set_text(w, n); }
            else { uint16_t *w = rt_gui_a2w((const char *)p, (int)strnlen((const char *)p, sz)); rt_pb_set_text(w, rt_wcslen16(w)); free(w); }
        }
    }
    return hmem ? hmem : 1;
}
static uint64_t rt_clip_get(uint32_t fmt);
/* The text of a local CF_UNICODETEXT, CF_TEXT or CF_OEMTEXT item, as UTF-16 (malloc'd). An item
   the owner renders only on request is rendered first. */
static uint16_t *rt_clip_local_text(void) {
    static const uint32_t order[3] = { 13, 1, 7 };
    for (int k = 0; k < 3; k++) for (int i = 0; i < g_clip_n; i++) {
        if (g_clip_items[i].fmt != order[k]) continue;
        uint64_t h = g_clip_items[i].hmem ? g_clip_items[i].hmem : rt_clip_get(order[k]);
        if (!h) continue;
        size_t sz = 0;
        const void *p = rt_gui_global_lock(h, &sz);
        if (!p) continue;
        if (order[k] == 13) { size_t n = 0; const uint16_t *w = (const uint16_t *)p; while (n * 2 + 1 < sz && w[n]) n++; return rt_gui_wdup(w, (int)n); }
        return rt_gui_a2w((const char *)p, (int)strnlen((const char *)p, sz));
    }
    return NULL;
}
static uint64_t rt_clip_get(uint32_t fmt) {
    if (!g_clip_is_open) { g_last_error = 1418; return 0; }
    for (int i = 0; i < g_clip_n; i++) if (g_clip_items[i].fmt == fmt) {
        if (!g_clip_items[i].hmem && g_clip_owner && rt_wnd(g_clip_owner)) {
            /* delayed rendering */
            rt_msg_send(g_clip_owner, WM_RENDERFORMAT, fmt, 0, true);
            for (int k = 0; k < g_clip_n; k++) if (g_clip_items[k].fmt == fmt) return g_clip_items[k].hmem;
        }
        return g_clip_items[i].hmem;
    }
    int slot = rt_clip_synth_slot(fmt);
    if (slot >= 0) {
        if (g_clip_synth[slot]) return g_clip_synth[slot];
        uint16_t *w = rt_clip_local_text();
        if (!w) w = rt_pb_get_text();
        if (!w) { g_last_error = 0; return 0; }
        size_t n = rt_wcslen16(w);
        uint64_t h;
        if (fmt == 13) {
            h = rt_gui_global_alloc((n + 1) * 2);
            void *p = rt_gui_global_lock(h, NULL);
            if (p) memcpy(p, w, (n + 1) * 2);
        } else {
            char *a = rt_gui_w2a(w, (int)n);
            size_t an = strlen(a);
            h = rt_gui_global_alloc(an + 1);
            void *p = rt_gui_global_lock(h, NULL);
            if (p) memcpy(p, a, an + 1);
            free(a);
        }
        free(w);
        g_clip_synth[slot] = h;
        return h;
    }
    g_last_error = 0;
    return 0;
}
/* The formats on the clipboard, each once, in EnumClipboardFormats order: the ones set, then the
   text formats converted from them. `fmts` holds 35. Returns the count. */
static bool rt_clip_available(uint32_t fmt);
static int rt_clip_formats(uint32_t *fmts) {
    int n = 0;
    for (int i = 0; i < g_clip_n; i++) fmts[n++] = g_clip_items[i].fmt;
    if (rt_clip_available(13)) {
        static const uint32_t text[3] = { 13, 1, 7 };
        for (int k = 0; k < 3; k++) {
            bool has = false;
            for (int i = 0; i < n; i++) if (fmts[i] == text[k]) has = true;
            if (!has) fmts[n++] = text[k];
        }
    }
    return n;
}
static bool rt_clip_available(uint32_t fmt) {
    for (int i = 0; i < g_clip_n; i++) if (g_clip_items[i].fmt == fmt) return true;
    if (fmt == 13 || fmt == 1 || fmt == 7) {
        for (int i = 0; i < g_clip_n; i++) if (g_clip_items[i].fmt == 13 || g_clip_items[i].fmt == 1 || g_clip_items[i].fmt == 7) return true;
#ifdef __APPLE__
        if (!rt_gui_headless()) return [rt_pb() stringForType:NSPasteboardTypeString] != nil;
#endif
    }
    return false;
}
