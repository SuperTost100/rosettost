/* ============================ gdi32 and msimg32 lowerings ============================ */

/* ---- objects ---- */
RT_GUI_API(rt_api_get_stock_object) { GRET(rt_gdi_stock(GI(0))); }
RT_GUI_API(rt_api_create_solid_brush) { rt_gdi_lock(); uint64_t h = rt_gdi_new_brush(0, GU(0), 0); rt_gdi_unlock(); GRET(h); }
RT_GUI_API(rt_api_create_hatch_brush) { rt_gdi_lock(); uint64_t h = rt_gdi_new_brush(2, GU(1), GI(0)); rt_gdi_unlock(); GRET(h); }
static uint64_t rt_brush_from_bitmap(uint64_t hbm) {
    rt_gdi_lock();
    RtBitmap *b = rt_bmp_get(hbm);
    if (!b) { rt_gdi_unlock(); g_last_error = 6; return 0; }
    if (b->dib) rt_dib_section_pull(b);
    RtSurf *p = rt_surf_new(b->w, b->h, 1);
    int sc = b->surf->scale;
    for (int y = 0; y < b->h; y++) for (int x = 0; x < b->w; x++) rt_surf_row(p, y)[x] = rt_surf_row(b->surf, y * sc)[x * sc] & 0xFFFFFFu;
    uint64_t h = rt_gdi_new_brush(3, 0, 0);
    RtGdiObj *o = rt_gdi_get(h, RT_GO_BRUSH);
    if (o) { o->u.brush.pat = p; o->u.brush.pat_mono = b->bpp == 1; } else rt_surf_free(p);
    rt_gdi_unlock();
    return h;
}
RT_GUI_API(rt_api_create_pattern_brush) { GRET(rt_brush_from_bitmap(GA(0))); }
static uint64_t rt_brush_from_dib(const uint8_t *bi, uint32_t usage) {
    RtDibInfo di;
    if (!rt_dib_parse(bi, usage, &di)) { g_last_error = 87; return 0; }
    int hdr = di.hdr + (di.comp == 3 && di.hdr == 40 ? 12 : 0) + (di.bpp <= 8 ? di.npal * (usage == 1 ? 2 : di.hdr == 12 ? 3 : 4) : 0); /* RGBTRIPLE after a BITMAPCOREHEADER */
    const uint8_t *bits = bi + hdr;
    RtSurf *p = rt_surf_new(di.w, di.h, 1);
    for (int y = 0; y < di.h; y++) for (int x = 0; x < di.w; x++) rt_surf_row(p, y)[x] = rt_dib_get(&di, bits, x, y);
    rt_gdi_lock();
    uint64_t h = rt_gdi_new_brush(5, 0, 0);
    RtGdiObj *o = rt_gdi_get(h, RT_GO_BRUSH);
    if (o) o->u.brush.pat = p; else rt_surf_free(p);
    rt_gdi_unlock();
    return h;
}
RT_GUI_API(rt_api_create_dib_pattern_brush_pt) { GRET(rt_brush_from_dib(GP(0), GU(1))); }
RT_GUI_API(rt_api_create_brush_indirect) {
    const uint8_t *lb = GP(0); /* LOGBRUSH: lbStyle, lbColor, lbHatch (ULONG_PTR at 8) */
    if (!lb) { g_last_error = 87; GRET(0); return; }
    uint32_t style, color; uint64_t hatch;
    memcpy(&style, lb, 4); memcpy(&color, lb + 4, 4); memcpy(&hatch, lb + 8, 8);
    if (style == 3) { GRET(rt_brush_from_bitmap(hatch)); return; }            /* BS_PATTERN */
    if (style == 6) { GRET(rt_brush_from_dib((const uint8_t *)(uintptr_t)hatch, color)); return; } /* BS_DIBPATTERNPT */
    rt_gdi_lock(); uint64_t h = rt_gdi_new_brush(style == 1 ? 1 : style == 2 ? 2 : 0, color, (int)hatch); rt_gdi_unlock();
    GRET(h);
}
RT_GUI_API(rt_api_create_pen) { rt_gdi_lock(); uint64_t h = rt_gdi_new_pen(GU(0), GI(1), GU(2)); rt_gdi_unlock(); GRET(h); }
RT_GUI_API(rt_api_create_pen_indirect) {
    const uint8_t *lp = GP(0); /* LOGPEN: style, POINT width, color */
    if (!lp) { g_last_error = 87; GRET(0); return; }
    uint32_t style, color; int32_t w;
    memcpy(&style, lp, 4); memcpy(&w, lp + 4, 4); memcpy(&color, lp + 12, 4);
    rt_gdi_lock(); uint64_t h = rt_gdi_new_pen(style, w, color); rt_gdi_unlock();
    GRET(h);
}
RT_GUI_API(rt_api_ext_create_pen) {
    const uint8_t *lb = GP(2);
    uint32_t color = 0;
    if (lb) memcpy(&color, lb + 4, 4);
    rt_gdi_lock();
    uint64_t h = rt_gdi_new_pen(GU(0), (int)GU(1), color);
    RtGdiObj *o = rt_gdi_get(h, RT_GO_PEN);
    if (o) { o->u.pen.ext = true; o->type = RT_GO_EXTPEN; }
    rt_gdi_unlock();
    GRET(h);
}
RT_GUI_API(rt_api_select_object) { GRET(rt_gdi_select(GA(0), GA(1))); }
RT_GUI_API(rt_api_delete_object) { GRET(rt_gdi_delete(GA(0))); }
RT_GUI_API(rt_api_get_object_type) {
    rt_gdi_lock();
    RtGdiObj *o = rt_gdi_get(GA(0), 0);
    uint32_t t = o ? o->type : 0;
    rt_gdi_unlock();
    if (!t) g_last_error = 6;
    GRET(t);
}
static int rt_get_object(uint64_t h, int cb, uint8_t *out, bool wide) {
    rt_gdi_lock();
    RtGdiObj *o = rt_gdi_get(h, 0);
    int r = 0;
    if (!o) { rt_gdi_unlock(); g_last_error = 6; return 0; }
    switch (o->type) {
    case RT_GO_PEN: {
        if (!out) { r = 16; break; }
        if (cb < 16) break;
        uint32_t st = o->u.pen.style; int32_t w[2] = { o->u.pen.width, 0 };
        memcpy(out, &st, 4); memcpy(out + 4, w, 8); memcpy(out + 12, &o->u.pen.color, 4);
        r = 16;
        break;
    }
    case RT_GO_EXTPEN: {
        if (!out) { r = 28; break; }
        if (cb < 24) break;
        uint32_t st = o->u.pen.style, w = (uint32_t)o->u.pen.width, bs = 0, cnt = 0; uint64_t hatch = 0;
        memcpy(out, &st, 4); memcpy(out + 4, &w, 4); memcpy(out + 8, &bs, 4); memcpy(out + 12, &o->u.pen.color, 4);
        memcpy(out + 16, &hatch, 8); if (cb >= 28) memcpy(out + 24, &cnt, 4);
        r = 28;
        break;
    }
    case RT_GO_BRUSH: {
        if (!out) { r = 16; break; }
        if (cb < 16) break;
        uint32_t st = (uint32_t)(o->u.brush.style == 5 ? 5 : o->u.brush.style); uint64_t hatch = (uint64_t)o->u.brush.hatch;
        memcpy(out, &st, 4); memcpy(out + 4, &o->u.brush.color, 4); memcpy(out + 8, &hatch, 8);
        r = 16;
        break;
    }
    case RT_GO_FONT: {
        int need = wide ? 92 : 60;
        if (!out) { r = need; break; }
        if (wide) memcpy(out, o->font->lf, (size_t)RT_MIN(cb, 92));
        else { uint8_t a[60]; rt_logfont_w2a(o->font->lf, a); memcpy(out, a, (size_t)RT_MIN(cb, 60)); }
        r = RT_MIN(cb, need);
        break;
    }
    case RT_GO_BITMAP: r = rt_gdi_get_object_bitmap(&o->u.bmp, cb, out); break;
    case RT_GO_PAL: if (out && cb >= 2) { uint16_t n = (uint16_t)o->u.pal.n; memcpy(out, &n, 2); } r = 2; break;
    default: r = 0; break;
    }
    rt_gdi_unlock();
    return r;
}
RT_GUI_API(rt_api_get_object_a) { GRET(rt_get_object(GA(0), GI(1), GP(2), false)); }
RT_GUI_API(rt_api_get_object_w) { GRET(rt_get_object(GA(0), GI(1), GP(2), true)); }
RT_GUI_API(rt_api_get_current_object) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(GA(0));
    uint64_t r = 0;
    if (dc) switch (GU(1)) {
        case 1: case 11: r = dc->st.pen; break;
        case 2: r = dc->st.brush; break;
        case 5: r = dc->st.palette; break;
        case 6: r = dc->st.font; break;
        case 7: r = dc->st.bitmap; break;
        default: break;
    }
    rt_gdi_unlock();
    GRET(r);
}
RT_GUI_API(rt_api_unrealize_object) { GRET(1); }
RT_GUI_API(rt_api_gdi_flush) { GRET(1); }
RT_GUI_API(rt_api_gdi_set_batch_limit) { GRET(20); }

/* ---- DCs ---- */
RT_GUI_API(rt_api_create_compatible_dc) { GRET(rt_gdi_create_compatible_dc(GA(0))); }
RT_GUI_API(rt_api_delete_dc) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(GA(0));
    if (!dc) { rt_gdi_unlock(); g_last_error = 6; GRET(0); return; }
    rt_dc_free(GA(0));
    rt_gdi_unlock();
    GRET(1);
}
static uint64_t rt_create_dc(uint64_t driver, bool wide) {
    /* "DISPLAY" gives a screen DC; printers have no DC here. */
    char d[64] = "";
    if (driver) {
        if (wide) rt_gui_copy_a(d, sizeof(d), (const uint16_t *)(uintptr_t)driver);
        else snprintf(d, sizeof(d), "%s", (const char *)(uintptr_t)driver);
    }
    if (strcasecmp(d, "DISPLAY") != 0) { g_last_error = 1801; return 0; } /* ERROR_INVALID_PRINTER_NAME */
    uint64_t h = rt_wnd_get_dc(0, false, NULL, false);
    /* the screen DC, but not one obtained for a window: WindowFromDC gives NULL */
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(h);
    if (dc) dc->hwnd = 0;
    rt_gdi_unlock();
    return h;
}
RT_GUI_API(rt_api_create_dc_a) { GRET(rt_create_dc(GA(0), false)); }
RT_GUI_API(rt_api_create_dc_w) { GRET(rt_create_dc(GA(0), true)); }
RT_GUI_API(rt_api_save_dc) { rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); int r = dc ? rt_gdi_save_dc(dc) : 0; rt_gdi_unlock(); GRET(r); }
RT_GUI_API(rt_api_restore_dc) { rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); bool r = dc && rt_gdi_restore_dc(dc, GI(1)); rt_gdi_unlock(); GRET(r); }
RT_GUI_API(rt_api_get_device_caps) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(GA(0));
    bool mono = dc && rt_dc_is_mono(dc);
    rt_gdi_unlock();
    if (!dc) { GRET(0); return; }
    RtRect scr; rt_screen_rect(&scr);
    int w = scr.r - scr.l, h = scr.b - scr.t;
    int v;
    switch (GI(1)) {
    case 0: v = 0x4000; break;                  /* DRIVERVERSION */
    case 2: v = 1; break;                       /* TECHNOLOGY: DT_RASDISPLAY */
    case 4: v = w * 254 / 960; break;           /* HORZSIZE (mm) */
    case 6: v = h * 254 / 960; break;           /* VERTSIZE */
    case 8: v = w; break;                       /* HORZRES */
    case 10: v = h; break;                      /* VERTRES */
    case 12: v = mono ? 1 : 32; break;          /* BITSPIXEL */
    case 14: v = 1; break;                      /* PLANES */
    case 16: v = 0; break;                      /* NUMBRUSHES */
    case 18: v = 0; break;                      /* NUMPENS */
    case 22: v = 0; break;                      /* NUMFONTS */
    case 24: v = mono ? 2 : -1; break;          /* NUMCOLORS */
    case 26: v = 0; break;                      /* PDEVICESIZE */
    case 28: v = 0x7FF; break;                  /* CURVECAPS */
    case 30: v = 0xFE; break;                   /* LINECAPS */
    case 32: v = 0xFF; break;                   /* POLYGONALCAPS */
    case 34: v = 0x7807; break;                 /* TEXTCAPS */
    case 36: v = 1; break;                      /* CLIPCAPS: CP_RECTANGLE */
    case 38: v = 0x7E99; break;                 /* RASTERCAPS: BITBLT, BITMAP64, DI_BITMAP, DIBTODEV, STRETCHBLT, STRETCHDIB... */
    case 40: v = 36; break;                     /* ASPECTX */
    case 42: v = 36; break;                     /* ASPECTY */
    case 44: v = 51; break;                     /* ASPECTXY */
    case 88: case 90: v = 96; break;            /* LOGPIXELSX, LOGPIXELSY */
    case 104: v = 0; break;                     /* SIZEPALETTE */
    case 106: v = 20; break;                    /* NUMRESERVED */
    case 108: v = 24; break;                    /* COLORRES */
    case 116: v = 60; break;                    /* VREFRESH */
    case 117: v = h * g_gui_scale; break;       /* DESKTOPVERTRES */
    case 118: v = w * g_gui_scale; break;       /* DESKTOPHORZRES */
    case 119: v = 0; break;                     /* BLTALIGNMENT */
    case 120: v = 0x7F; break;                  /* SHADEBLENDCAPS */
    case 121: v = 0x1; break;                   /* COLORMGMTCAPS */
    default: v = 0; break;
    }
    GRETI(v);
}
RT_GUI_API(rt_api_get_dc_org_ex) { if (GP(1)) memset(GP(1), 0, 8); GRET(1); }
RT_GUI_API(rt_api_window_from_dc) { rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); uint64_t r = dc ? dc->hwnd : 0; rt_gdi_unlock(); GRET(r); }

/* ---- attributes ---- */
RT_GUI_API(rt_api_set_text_color) { rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); uint32_t o = 0xFFFFFFFFu; if (dc) { o = dc->st.text_color; dc->st.text_color = GU(1) & 0xFFFFFFu; } rt_gdi_unlock(); GRET(o); }
RT_GUI_API(rt_api_get_text_color) { rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); uint32_t o = dc ? dc->st.text_color : 0xFFFFFFFFu; rt_gdi_unlock(); GRET(o); }
RT_GUI_API(rt_api_set_bk_color) { rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); uint32_t o = 0xFFFFFFFFu; if (dc) { o = dc->st.bk_color; dc->st.bk_color = GU(1) & 0xFFFFFFu; } rt_gdi_unlock(); GRET(o); }
RT_GUI_API(rt_api_get_bk_color) { rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); uint32_t o = dc ? dc->st.bk_color : 0xFFFFFFFFu; rt_gdi_unlock(); GRET(o); }
RT_GUI_API(rt_api_set_bk_mode) { rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); uint64_t o = 0; if (dc) { o = (uint64_t)dc->st.bk_mode; dc->st.bk_mode = (int)GA(1); } else g_last_error = 6; rt_gdi_unlock(); GRET(o); }
RT_GUI_API(rt_api_get_bk_mode) { rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); uint64_t o = dc ? (uint64_t)dc->st.bk_mode : 0; rt_gdi_unlock(); GRET(o); }
RT_GUI_API(rt_api_set_rop2) { rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); uint64_t o = 0; if (dc) { o = (uint64_t)dc->st.rop2; dc->st.rop2 = (int)GA(1); } else g_last_error = 6; rt_gdi_unlock(); GRET(o); }
RT_GUI_API(rt_api_get_rop2) { rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); uint64_t o = dc ? (uint64_t)dc->st.rop2 : 0; rt_gdi_unlock(); GRET(o); }
RT_GUI_API(rt_api_set_poly_fill_mode) { rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); uint64_t o = 0; if (dc) { o = (uint64_t)dc->st.poly_fill; dc->st.poly_fill = (int)GA(1); } else g_last_error = 6; rt_gdi_unlock(); GRET(o); }
RT_GUI_API(rt_api_get_poly_fill_mode) { rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); uint64_t o = dc ? (uint64_t)dc->st.poly_fill : 0; rt_gdi_unlock(); GRET(o); }
RT_GUI_API(rt_api_set_stretch_blt_mode) { rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); uint64_t o = 0; if (dc) { o = (uint64_t)dc->st.stretch_mode; dc->st.stretch_mode = (int)GA(1); } else g_last_error = 6; rt_gdi_unlock(); GRET(o); }
RT_GUI_API(rt_api_get_stretch_blt_mode) { rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); uint64_t o = dc ? (uint64_t)dc->st.stretch_mode : 0; rt_gdi_unlock(); GRET(o); }
RT_GUI_API(rt_api_set_text_align) { rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); uint64_t o = 0; if (dc) { o = (uint64_t)dc->st.text_align; dc->st.text_align = (uint32_t)GA(1); } else g_last_error = 6; rt_gdi_unlock(); GRET(o); }
RT_GUI_API(rt_api_get_text_align) { rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); uint64_t o = dc ? (uint64_t)dc->st.text_align : 0; rt_gdi_unlock(); GRET(o); }
RT_GUI_API(rt_api_set_text_character_extra) { rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); uint64_t o = 0; if (dc) { o = (uint64_t)dc->st.char_extra; dc->st.char_extra = (int32_t)GA(1); } else g_last_error = 6; rt_gdi_unlock(); GRET(o); }
RT_GUI_API(rt_api_get_text_character_extra) { rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); uint64_t o = dc ? (uint64_t)dc->st.char_extra : 0; rt_gdi_unlock(); GRET(o); }
RT_GUI_API(rt_api_set_graphics_mode) { rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); uint64_t o = 0; if (dc) { o = (uint64_t)dc->st.gfx_mode; dc->st.gfx_mode = (int)GA(1); } else g_last_error = 6; rt_gdi_unlock(); GRET(o); }
RT_GUI_API(rt_api_get_graphics_mode) { rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); uint64_t o = dc ? (uint64_t)dc->st.gfx_mode : 0; rt_gdi_unlock(); GRET(o); }
RT_GUI_API(rt_api_set_arc_direction) { rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); uint64_t o = 0; if (dc) { o = (uint64_t)dc->st.arc_dir; dc->st.arc_dir = (int)GA(1); } else g_last_error = 6; rt_gdi_unlock(); GRET(o); }
RT_GUI_API(rt_api_get_arc_direction) { rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); uint64_t o = dc ? (uint64_t)dc->st.arc_dir : 0; rt_gdi_unlock(); GRET(o); }
RT_GUI_API(rt_api_set_layout) { rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); uint64_t o = 0; if (dc) { o = (uint64_t)dc->st.layout; dc->st.layout = (uint32_t)GA(1); } else g_last_error = 6; rt_gdi_unlock(); GRET(o); }
RT_GUI_API(rt_api_get_layout) { rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); uint64_t o = dc ? (uint64_t)dc->st.layout : 0; rt_gdi_unlock(); GRET(o); }
RT_GUI_API(rt_api_set_dc_brush_color) { rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); uint32_t o = 0xFFFFFFFFu; if (dc) { o = dc->st.dc_brush_color; dc->st.dc_brush_color = GU(1); } rt_gdi_unlock(); GRET(o); }
RT_GUI_API(rt_api_set_dc_pen_color) { rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); uint32_t o = 0xFFFFFFFFu; if (dc) { o = dc->st.dc_pen_color; dc->st.dc_pen_color = GU(1); } rt_gdi_unlock(); GRET(o); }
RT_GUI_API(rt_api_get_dc_brush_color) { rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); uint32_t o = dc ? dc->st.dc_brush_color : 0xFFFFFFFFu; rt_gdi_unlock(); GRET(o); }
RT_GUI_API(rt_api_get_dc_pen_color) { rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); uint32_t o = dc ? dc->st.dc_pen_color : 0xFFFFFFFFu; rt_gdi_unlock(); GRET(o); }
RT_GUI_API(rt_api_set_map_mode) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(GA(0));
    int o = 0;
    if (dc) {
        o = dc->st.map_mode;
        int m = GI(1);
        dc->st.map_mode = m;
        /* metric modes: device pixels per logical unit at 96 DPI, y up */
        switch (m) {
        case 1: dc->st.win_ext_x = dc->st.win_ext_y = dc->st.vp_ext_x = dc->st.vp_ext_y = 1; break; /* MM_TEXT */
        case 2: dc->st.win_ext_x = 254; dc->st.win_ext_y = 254; dc->st.vp_ext_x = 96; dc->st.vp_ext_y = -96; break;    /* MM_LOMETRIC 0.1 mm */
        case 3: dc->st.win_ext_x = 2540; dc->st.win_ext_y = 2540; dc->st.vp_ext_x = 96; dc->st.vp_ext_y = -96; break;  /* MM_HIMETRIC */
        case 4: dc->st.win_ext_x = 100; dc->st.win_ext_y = 100; dc->st.vp_ext_x = 96; dc->st.vp_ext_y = -96; break;    /* MM_LOENGLISH */
        case 5: dc->st.win_ext_x = 1000; dc->st.win_ext_y = 1000; dc->st.vp_ext_x = 96; dc->st.vp_ext_y = -96; break;  /* MM_HIENGLISH */
        case 6: dc->st.win_ext_x = 1440; dc->st.win_ext_y = 1440; dc->st.vp_ext_x = 96; dc->st.vp_ext_y = -96; break;  /* MM_TWIPS */
        default: break; /* MM_ISOTROPIC, MM_ANISOTROPIC keep the extents */
        }
    }
    rt_gdi_unlock();
    GRET(o);
}
RT_GUI_API(rt_api_get_map_mode) { rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); int o = dc ? dc->st.map_mode : 0; rt_gdi_unlock(); GRET(o); }
static bool rt_dc_pair(CpuState *c, int which, bool set, bool offset) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(GA(0));
    if (!dc) { rt_gdi_unlock(); g_last_error = 6; return false; }
    int32_t *f;
    switch (which) {
    case 0: f = &dc->st.vp_org_x; break;
    case 1: f = &dc->st.win_org_x; break;
    case 2: f = &dc->st.vp_ext_x; break;
    case 3: f = &dc->st.win_ext_x; break;
    default: f = &dc->st.brush_org_x; break;
    }
    int32_t *fy = f + 1;
    if (which == 4) fy = &dc->st.brush_org_y;
    if (which == 0) fy = &dc->st.vp_org_y;
    if (which == 1) fy = &dc->st.win_org_y;
    if (which == 2) fy = &dc->st.vp_ext_y;
    if (which == 3) fy = &dc->st.win_ext_y;
    uint8_t *out = set ? GP(3) : GP(1);
    if (out) { int32_t p[2] = { *f, *fy }; memcpy(out, p, 8); }
    if (set) {
        bool ext = which == 2 || which == 3;
        if (ext && dc->st.map_mode != 7 && dc->st.map_mode != 8) { rt_gdi_unlock(); return true; } /* extents only change in MM_ISOTROPIC / MM_ANISOTROPIC */
        if (ext && (GI(1) == 0 || GI(2) == 0)) { rt_gdi_unlock(); return false; }
        if (offset) { *f += GI(1); *fy += GI(2); } else { *f = GI(1); *fy = GI(2); }
        rt_dc_invalidate_clip(dc);
    }
    rt_gdi_unlock();
    return true;
}
RT_GUI_API(rt_api_set_viewport_org_ex) { GRET(rt_dc_pair(c, 0, true, false)); }
RT_GUI_API(rt_api_get_viewport_org_ex) { GRET(rt_dc_pair(c, 0, false, false)); }
RT_GUI_API(rt_api_offset_viewport_org_ex) { GRET(rt_dc_pair(c, 0, true, true)); }
RT_GUI_API(rt_api_set_window_org_ex) { GRET(rt_dc_pair(c, 1, true, false)); }
RT_GUI_API(rt_api_get_window_org_ex) { GRET(rt_dc_pair(c, 1, false, false)); }
RT_GUI_API(rt_api_offset_window_org_ex) { GRET(rt_dc_pair(c, 1, true, true)); }
RT_GUI_API(rt_api_set_viewport_ext_ex) { GRET(rt_dc_pair(c, 2, true, false)); }
RT_GUI_API(rt_api_get_viewport_ext_ex) { GRET(rt_dc_pair(c, 2, false, false)); }
RT_GUI_API(rt_api_set_window_ext_ex) { GRET(rt_dc_pair(c, 3, true, false)); }
RT_GUI_API(rt_api_get_window_ext_ex) { GRET(rt_dc_pair(c, 3, false, false)); }
RT_GUI_API(rt_api_set_brush_org_ex) { GRET(rt_dc_pair(c, 4, true, false)); }
RT_GUI_API(rt_api_get_brush_org_ex) { GRET(rt_dc_pair(c, 4, false, false)); }
static bool rt_dp_lp(CpuState *c, bool to_logical) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(GA(0));
    int32_t *p = (int32_t *)GP(1);
    if (!dc || !p) { rt_gdi_unlock(); return false; }
    for (int i = 0; i < GI(2); i++) {
        if (to_logical) { p[2 * i] = rt_dc_dx_to_l(dc, p[2 * i]); p[2 * i + 1] = rt_dc_dy_to_l(dc, p[2 * i + 1]); }
        else { p[2 * i] = rt_dc_lx(dc, p[2 * i]); p[2 * i + 1] = rt_dc_ly(dc, p[2 * i + 1]); }
    }
    rt_gdi_unlock();
    return true;
}
RT_GUI_API(rt_api_dp_to_lp) { GRET(rt_dp_lp(c, true)); }
RT_GUI_API(rt_api_lp_to_dp) { GRET(rt_dp_lp(c, false)); }
RT_GUI_API(rt_api_set_world_transform) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(GA(0));
    const float *x = (const float *)GP(1);
    bool ok = dc && x && dc->st.gfx_mode == 2;
    if (ok) { memcpy(dc->st.xform, x, 24); rt_dc_invalidate_clip(dc); }
    rt_gdi_unlock();
    GRET(ok);
}
RT_GUI_API(rt_api_get_world_transform) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(GA(0));
    if (dc && GP(1)) memcpy(GP(1), dc->st.xform, 24);
    rt_gdi_unlock();
    GRET(dc != NULL);
}
RT_GUI_API(rt_api_modify_world_transform) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(GA(0));
    bool ok = dc && dc->st.gfx_mode == 2;
    if (ok) {
        if (GU(2) == 1) { float id[6] = { 1, 0, 0, 1, 0, 0 }; memcpy(dc->st.xform, id, 24); } /* MWT_IDENTITY */
        else if (GP(1)) {
            float a[6], b[6], r[6];
            memcpy(a, GP(1), 24); memcpy(b, dc->st.xform, 24);
            if (GU(2) == 3) { float t[6]; memcpy(t, a, 24); memcpy(a, b, 24); memcpy(b, t, 24); } /* MWT_RIGHTMULTIPLY */
            r[0] = a[0] * b[0] + a[1] * b[2]; r[1] = a[0] * b[1] + a[1] * b[3];
            r[2] = a[2] * b[0] + a[3] * b[2]; r[3] = a[2] * b[1] + a[3] * b[3];
            r[4] = a[4] * b[0] + a[5] * b[2] + b[4]; r[5] = a[4] * b[1] + a[5] * b[3] + b[5];
            memcpy(dc->st.xform, r, 24);
        }
        rt_dc_invalidate_clip(dc);
    }
    rt_gdi_unlock();
    GRET(ok);
}
RT_GUI_API(rt_api_get_current_position_ex) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(GA(0));
    if (dc && GP(1)) { int32_t p[2] = { dc->st.cur_x, dc->st.cur_y }; memcpy(GP(1), p, 8); }
    rt_gdi_unlock();
    GRET(dc != NULL);
}

/* ---- drawing ---- */
#define RT_GDI_BEGIN(fail) rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); if (!dc) { rt_gdi_unlock(); g_last_error = 6; GRET(fail); return; } RtBitmap *dib = rt_dc_dib_begin(dc)
#define RT_GDI_END() rt_dc_dib_end(dib); rt_gdi_unlock()

RT_GUI_API(rt_api_move_to_ex) {
    RT_GDI_BEGIN(0);
    if (GP(3)) { int32_t p[2] = { dc->st.cur_x, dc->st.cur_y }; memcpy(GP(3), p, 8); }
    dc->st.cur_x = GI(1); dc->st.cur_y = GI(2);
    RT_GDI_END();
    GRET(1);
}
RT_GUI_API(rt_api_line_to) {
    RT_GDI_BEGIN(0);
    int32_t xy[4] = { rt_dc_lx(dc, dc->st.cur_x), rt_dc_ly(dc, dc->st.cur_y), rt_dc_lx(dc, GI(1)), rt_dc_ly(dc, GI(2)) };
    rt_stroke_poly(dc, xy, 2, false);
    dc->st.cur_x = GI(1); dc->st.cur_y = GI(2);
    RT_GDI_END();
    GRET(1);
}
static void rt_poly_dev(RtDC *dc, const int32_t *pts, int n, int32_t *out) {
    for (int i = 0; i < n; i++) { out[2 * i] = rt_dc_lx(dc, pts[2 * i]); out[2 * i + 1] = rt_dc_ly(dc, pts[2 * i + 1]); }
}
RT_GUI_API(rt_api_polyline) {
    int n = GI(2);
    if (n < 2 || !GP(1)) { GRET(0); return; }
    RT_GDI_BEGIN(0);
    int32_t *d = (int32_t *)rt_gui_xalloc(sizeof(int32_t) * 2 * (size_t)n);
    rt_poly_dev(dc, (const int32_t *)GP(1), n, d);
    rt_stroke_poly(dc, d, n, false);
    free(d);
    RT_GDI_END();
    GRET(1);
}
RT_GUI_API(rt_api_polyline_to) {
    int n = GI(2);
    if (n < 1 || !GP(1)) { GRET(0); return; }
    RT_GDI_BEGIN(0);
    int32_t *d = (int32_t *)rt_gui_xalloc(sizeof(int32_t) * 2 * (size_t)(n + 1));
    d[0] = rt_dc_lx(dc, dc->st.cur_x); d[1] = rt_dc_ly(dc, dc->st.cur_y);
    rt_poly_dev(dc, (const int32_t *)GP(1), n, d + 2);
    rt_stroke_poly(dc, d, n + 1, false);
    const int32_t *p = (const int32_t *)GP(1);
    dc->st.cur_x = p[2 * (n - 1)]; dc->st.cur_y = p[2 * (n - 1) + 1];
    free(d);
    RT_GDI_END();
    GRET(1);
}
RT_GUI_API(rt_api_poly_polyline) {
    const int32_t *pts = (const int32_t *)GP(1);
    const uint32_t *cnt = (const uint32_t *)GP(2);
    if (!pts || !cnt) { GRET(0); return; }
    RT_GDI_BEGIN(0);
    size_t off = 0;
    for (uint32_t k = 0; k < GU(3); k++) {
        int n = (int)cnt[k];
        int32_t *d = (int32_t *)rt_gui_xalloc(sizeof(int32_t) * 2 * (size_t)RT_MAX(n, 1));
        rt_poly_dev(dc, pts + 2 * off, n, d);
        rt_stroke_poly(dc, d, n, false);
        free(d);
        off += (size_t)n;
    }
    RT_GDI_END();
    GRET(1);
}
static void rt_fill_and_stroke(RtDC *dc, const int32_t *pts, const int *counts, int npolys) {
    int total = 0;
    for (int k = 0; k < npolys; k++) total += counts[k];
    RtPtF *pf = (RtPtF *)rt_gui_xalloc(sizeof(RtPtF) * (size_t)RT_MAX(total, 1));
    int32_t *dev = (int32_t *)rt_gui_xalloc(sizeof(int32_t) * 2 * (size_t)RT_MAX(total, 1));
    rt_poly_dev(dc, pts, total, dev);
    /* pixel centers inside the polygon through vertex pixel centers */
    for (int i = 0; i < total; i++) pf[i] = rt_dc_dev_ptf(dc, dev[2 * i] + 0.5, dev[2 * i + 1] + 0.5);
    RtPaint br = rt_dc_brush_paint(dc);
    rt_fill_polys(dc, pf, counts, npolys, dc->st.poly_fill == 2, &br, dc->st.rop2);
    int off = 0;
    for (int k = 0; k < npolys; k++) { rt_stroke_poly(dc, dev + 2 * off, counts[k], true); off += counts[k]; }
    free(pf); free(dev);
}
RT_GUI_API(rt_api_polygon) {
    int n = GI(2);
    if (n < 2 || !GP(1)) { GRET(0); return; }
    RT_GDI_BEGIN(0);
    rt_fill_and_stroke(dc, (const int32_t *)GP(1), &n, 1);
    RT_GDI_END();
    GRET(1);
}
RT_GUI_API(rt_api_poly_polygon) {
    const int32_t *pts = (const int32_t *)GP(1);
    const int32_t *cnt = (const int32_t *)GP(2);
    int np = GI(3);
    if (!pts || !cnt || np <= 0) { GRET(0); return; }
    RT_GDI_BEGIN(0);
    rt_fill_and_stroke(dc, pts, (const int *)cnt, np);
    RT_GDI_END();
    GRET(1);
}
RT_GUI_API(rt_api_rectangle) { RT_GDI_BEGIN(0); rt_gdi_rectangle(dc, GI(1), GI(2), GI(3), GI(4)); RT_GDI_END(); GRET(1); }
RT_GUI_API(rt_api_ellipse) { RT_GDI_BEGIN(0); rt_gdi_ellipse(dc, GI(1), GI(2), GI(3), GI(4)); RT_GDI_END(); GRET(1); }
RT_GUI_API(rt_api_round_rect) {
    RT_GDI_BEGIN(0);
    int l = GI(1), t = GI(2), r = GI(3), b = GI(4), ew = RT_MIN(GI(5), r - l), eh = RT_MIN(GI(6), b - t);
    if (ew <= 1 || eh <= 1) { rt_gdi_rectangle(dc, l, t, r, b); RT_GDI_END(); GRET(1); return; }
    /* a polygon of four quarter ellipses */
    int seg = 12, n = 0;
    int32_t pts[2 * 4 * 13];
    double rx = ew / 2.0, ry = eh / 2.0;
    double cx[4] = { r - rx, l + rx, l + rx, r - rx }, cy[4] = { t + ry, t + ry, b - ry, b - ry };
    for (int q = 0; q < 4; q++) for (int i = 0; i <= seg; i++) {
        double a = (q * 90.0 + i * 90.0 / seg) * M_PI / 180.0;
        pts[2 * n] = (int32_t)lround(cx[q] + cos(a) * rx - (q == 0 || q == 3 ? 1 : 0));
        pts[2 * n + 1] = (int32_t)lround(cy[q] - sin(a) * ry - (q >= 2 ? 1 : 0));
        n++;
    }
    rt_fill_and_stroke(dc, pts, &n, 1);
    RT_GDI_END();
    GRET(1);
}
/* Arc, Pie and Chord: the ellipse in [l, r) x [t, b), from the radial through (x1, y1) to
   the one through (x2, y2), counterclockwise. */
static void rt_arc_shape(RtDC *dc, CpuState *c, int kind) {
    int l = GI(1), t = GI(2), r = GI(3), b = GI(4);
    double cx = (l + r) / 2.0, cy = (t + b) / 2.0, rx = (r - l) / 2.0, ry = (b - t) / 2.0;
    double a1 = atan2(-(GI(6) - cy) * rx, (GI(5) - cx) * ry), a2 = atan2(-(GI(8) - cy) * rx, (GI(7) - cx) * ry);
    if (dc->st.arc_dir == 2) { double tmp = a1; a1 = a2; a2 = tmp; } /* AD_CLOCKWISE */
    while (a2 <= a1) a2 += 2 * M_PI;
    int seg = (int)RT_MAX(8.0, (a2 - a1) * (rx + ry) / 4.0);
    if (seg > 500) seg = 500;
    int32_t *pts = (int32_t *)rt_gui_xalloc(sizeof(int32_t) * 2 * (size_t)(seg + 3));
    int n = 0;
    for (int i = 0; i <= seg; i++) {
        double a = a1 + (a2 - a1) * i / seg;
        pts[2 * n] = (int32_t)lround(cx + cos(a) * rx); pts[2 * n + 1] = (int32_t)lround(cy - sin(a) * ry); n++;
    }
    if (kind == 0) {
        int32_t *dev = (int32_t *)rt_gui_xalloc(sizeof(int32_t) * 2 * (size_t)n);
        rt_poly_dev(dc, pts, n, dev);
        rt_stroke_poly(dc, dev, n, false);
        free(dev);
    } else {
        if (kind == 1) { pts[2 * n] = (int32_t)lround(cx); pts[2 * n + 1] = (int32_t)lround(cy); n++; }
        rt_fill_and_stroke(dc, pts, &n, 1);
    }
    free(pts);
}
RT_GUI_API(rt_api_arc) { RT_GDI_BEGIN(0); rt_arc_shape(dc, c, 0); RT_GDI_END(); GRET(1); }
RT_GUI_API(rt_api_pie) { RT_GDI_BEGIN(0); rt_arc_shape(dc, c, 1); RT_GDI_END(); GRET(1); }
RT_GUI_API(rt_api_chord) { RT_GDI_BEGIN(0); rt_arc_shape(dc, c, 2); RT_GDI_END(); GRET(1); }
RT_GUI_API(rt_api_get_pixel) { GRET(rt_gdi_get_pixel(GA(0), GI(1), GI(2))); }
RT_GUI_API(rt_api_set_pixel) {
    rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); RtBitmap *dib = dc ? rt_dc_dib_begin(dc) : NULL; rt_gdi_unlock();
    uint32_t r = rt_gdi_set_pixel(GA(0), GI(1), GI(2), GU(3));
    rt_gdi_lock(); rt_dc_dib_end(dib); rt_gdi_unlock();
    GRET(r);
}
RT_GUI_API(rt_api_set_pixel_v) {
    rt_gdi_lock(); RtDC *dc = rt_dc_get(GA(0)); RtBitmap *dib = dc ? rt_dc_dib_begin(dc) : NULL; rt_gdi_unlock();
    uint32_t r = rt_gdi_set_pixel(GA(0), GI(1), GI(2), GU(3));
    rt_gdi_lock(); rt_dc_dib_end(dib); rt_gdi_unlock();
    GRET(r != 0xFFFFFFFFu);
}
RT_GUI_API(rt_api_get_nearest_color) { GRET(GU(1) & 0xFFFFFFu); }
RT_GUI_API(rt_api_flood_fill) { GRET(0); }
RT_GUI_API(rt_api_ext_flood_fill) { GRET(0); }

/* ---- blits ---- */
RT_GUI_API(rt_api_bit_blt) {
    rt_gdi_lock();
    RtDC *d = rt_dc_get(GA(0)), *s = GA(5) ? rt_dc_get(GA(5)) : NULL;
    if (!d || (GA(5) && !s)) { rt_gdi_unlock(); g_last_error = 6; GRET(0); return; }
    RtBitmap *bd = rt_dc_dib_begin(d), *bs = (s && s != d) ? rt_dc_dib_begin(s) : NULL;
    int x = GI(1), y = GI(2), w = GI(3), h = GI(4);
    RtRect dd = rt_rect(rt_dc_lx(d, x), rt_dc_ly(d, y), rt_dc_lx(d, x + w), rt_dc_ly(d, y + h));
    int sx = GI(6), sy = GI(7);
    RtRect ss = s ? rt_rect(rt_dc_lx(s, sx), rt_dc_ly(s, sy), rt_dc_lx(s, sx + w), rt_dc_ly(s, sy + h)) : rt_rect(0, 0, 0, 0);
    bool ok = rt_gdi_stretch_blt(d, dd.l, dd.t, dd.r - dd.l, dd.b - dd.t, s, ss.l, ss.t, ss.r - ss.l, ss.b - ss.t, GU(8));
    rt_dc_dib_end(bs); rt_dc_dib_end(bd);
    rt_gdi_unlock();
    GRET(ok);
}
/* DrawState(hdc, hbrFore, lpOutputFunc, lData, wData, x, y, cx, cy, uFlags): text (DST_TEXT 1,
   DST_PREFIXTEXT 2), an icon (DST_ICON 3) or a bitmap (DST_BITMAP 4), normal or DSS_DISABLED,
   which embosses text in the 3D highlight and shadow colors. The LCL's TBitBtn draws its
   caption with it.
   shortcut: DST_COMPLEX (an output callback), DSS_MONO, DSS_UNION, DSS_RIGHT and disabled icons
   and bitmaps are drawn as normal or not at all; add them when an app draws with them. */
static bool rt_draw_state_text(uint64_t hdc, const uint16_t *s, int n, RtRect r, uint32_t dt, bool disabled) {
    if (!disabled) return rt_gdi_draw_text(hdc, s, n, &r, dt, 0) != 0;
    /* Windows draws a disabled image into a cx by cy bitmap and blits it twice, so each pass
       is clipped to its own image rectangle. */
    dt &= ~RT_DT_NOCLIP;
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(hdc);
    if (!dc) { rt_gdi_unlock(); g_last_error = 6; return false; }
    uint32_t old_color = dc->st.text_color;
    int old_mode = dc->st.bk_mode;
    dc->st.text_color = rt_sys_color(20); /* COLOR_3DHILIGHT, one pixel down and right */
    dc->st.bk_mode = 1;                   /* TRANSPARENT */
    rt_gdi_unlock();
    RtRect lit = rt_rect(r.l + 1, r.t + 1, r.r + 1, r.b + 1);
    rt_gdi_draw_text(hdc, s, n, &lit, dt, 0);
    rt_gdi_lock();
    if ((dc = rt_dc_get(hdc)) != NULL) dc->st.text_color = rt_sys_color(16); /* COLOR_3DSHADOW */
    rt_gdi_unlock();
    bool ok = rt_gdi_draw_text(hdc, s, n, &r, dt, 0) != 0;
    rt_gdi_lock();
    if ((dc = rt_dc_get(hdc)) != NULL) { dc->st.text_color = old_color; dc->st.bk_mode = old_mode; }
    rt_gdi_unlock();
    return ok;
}
static bool rt_draw_state_bitmap(uint64_t hdc, uint64_t hbmp, int x, int y, int cx, int cy) {
    uint8_t bm[32];
    if (rt_get_object(hbmp, (int)sizeof(bm), bm, true) <= 0) { g_last_error = 6; return false; }
    int32_t bw, bh;
    memcpy(&bw, bm + 4, 4);
    memcpy(&bh, bm + 8, 4);
    if (cx <= 0) cx = bw;
    if (cy <= 0) cy = bh < 0 ? -bh : bh;
    uint64_t mem = rt_gdi_create_compatible_dc(hdc);
    if (!mem) return false;
    uint64_t old = rt_gdi_select(mem, hbmp);
    if (!old) { /* the bitmap is selected into another DC */
        rt_gdi_lock();
        rt_dc_free(mem);
        rt_gdi_unlock();
        return false;
    }
    rt_gdi_lock();
    RtDC *d = rt_dc_get(hdc), *s = rt_dc_get(mem);
    bool ok = false;
    if (d && s) {
        RtBitmap *bd = rt_dc_dib_begin(d), *bs = rt_dc_dib_begin(s);
        RtRect dd = rt_rect(rt_dc_lx(d, x), rt_dc_ly(d, y), rt_dc_lx(d, x + cx), rt_dc_ly(d, y + cy));
        ok = rt_gdi_stretch_blt(d, dd.l, dd.t, dd.r - dd.l, dd.b - dd.t, s, 0, 0, cx, cy, 0x00CC0020u); /* SRCCOPY */
        rt_dc_dib_end(bs);
        rt_dc_dib_end(bd);
    }
    rt_gdi_unlock();
    rt_gdi_select(mem, old);
    rt_gdi_lock();
    rt_dc_free(mem);
    rt_gdi_unlock();
    return ok;
}
static bool rt_draw_state(CpuState *c, bool wide) {
    uint64_t hdc = GA(0), ldata = GA(3), wdata = GA(4);
    int x = GI(5), y = GI(6), cx = GI(7), cy = GI(8);
    uint32_t flags = GU(9), type = flags & 0xFu;
    bool disabled = (flags & 0x20u) != 0; /* DSS_DISABLED */
    if (type == 1 || type == 2) {
        if (!ldata) { g_last_error = 87; return false; }
        int n = wdata ? (int)wdata : -1;
        uint16_t *conv = wide ? NULL : rt_gui_a2w((const char *)(uintptr_t)ldata, n);
        const uint16_t *s = wide ? (const uint16_t *)(uintptr_t)ldata : conv;
        uint32_t dt = RT_DT_NOCLIP | (type == 1 ? RT_DT_NOPREFIX : 0) | ((flags & 0x200u) ? RT_DT_HIDEPREFIX : 0) |
                      ((flags & 0x400u) ? RT_DT_PREFIXONLY : 0);
        RtRect r = rt_rect(x, y, x + (cx > 0 ? cx : 0x7FFF), y + (cy > 0 ? cy : 0x7FFF));
        bool ok = rt_draw_state_text(hdc, s, wide ? n : -1, r, dt, disabled);
        free(conv);
        return ok;
    }
    if (type == 3) return rt_icon_draw(hdc, x, y, ldata, cx, cy, 0, RT_DI_MASK | RT_DI_IMAGE);
    if (type == 4) return rt_draw_state_bitmap(hdc, ldata, x, y, cx, cy);
    g_last_error = 120; /* ERROR_CALL_NOT_IMPLEMENTED: DST_COMPLEX */
    return false;
}
RT_GUI_API(rt_api_draw_state_w) { GRET(rt_draw_state(c, true)); }
RT_GUI_API(rt_api_draw_state_a) { GRET(rt_draw_state(c, false)); }
RT_GUI_API(rt_api_stretch_blt) {
    rt_gdi_lock();
    RtDC *d = rt_dc_get(GA(0)), *s = GA(5) ? rt_dc_get(GA(5)) : NULL;
    if (!d || (GA(5) && !s)) { rt_gdi_unlock(); g_last_error = 6; GRET(0); return; }
    RtBitmap *bd = rt_dc_dib_begin(d), *bs = (s && s != d) ? rt_dc_dib_begin(s) : NULL;
    RtRect dd = rt_rect(rt_dc_lx(d, GI(1)), rt_dc_ly(d, GI(2)), rt_dc_lx(d, GI(1) + GI(3)), rt_dc_ly(d, GI(2) + GI(4)));
    RtRect ss = s ? rt_rect(rt_dc_lx(s, GI(6)), rt_dc_ly(s, GI(7)), rt_dc_lx(s, GI(6) + GI(8)), rt_dc_ly(s, GI(7) + GI(9))) : rt_rect(0, 0, 0, 0);
    bool ok = rt_gdi_stretch_blt(d, dd.l, dd.t, dd.r - dd.l, dd.b - dd.t, s, ss.l, ss.t, ss.r - ss.l, ss.b - ss.t, GU(10));
    rt_dc_dib_end(bs); rt_dc_dib_end(bd);
    rt_gdi_unlock();
    GRET(ok);
}
RT_GUI_API(rt_api_pat_blt) {
    RT_GDI_BEGIN(0);
    int x = GI(1), y = GI(2), w = GI(3), h = GI(4);
    RtRect dd = rt_rect(rt_dc_lx(dc, x), rt_dc_ly(dc, y), rt_dc_lx(dc, x + w), rt_dc_ly(dc, y + h));
    bool ok = rt_gdi_stretch_blt(dc, dd.l, dd.t, dd.r - dd.l, dd.b - dd.t, NULL, 0, 0, 0, 0, GU(5));
    RT_GDI_END();
    GRET(ok);
}
RT_GUI_API(rt_api_mask_blt) {
    /* MaskBlt(hdcDest, x, y, w, h, hdcSrc, xs, ys, hbmMask, xm, ym, rop): foreground ROP where
       the mask is 1, background ROP (high byte of the high word) where it is 0. */
    rt_gdi_lock();
    RtDC *d = rt_dc_get(GA(0)), *s = GA(5) ? rt_dc_get(GA(5)) : NULL;
    RtBitmap *m = GA(8) ? rt_bmp_get(GA(8)) : NULL;
    if (!d) { rt_gdi_unlock(); g_last_error = 6; GRET(0); return; }
    uint32_t rop = GU(11);
    uint32_t fg = rop & 0x00FF0000u, bg = (rop >> 8) & 0x00FF0000u;
    int x = GI(1), y = GI(2), w = GI(3), h = GI(4);
    if (!m) {
        bool ok = rt_gdi_stretch_blt(d, rt_dc_lx(d, x), rt_dc_ly(d, y), w, h, s, GI(6), GI(7), w, h, fg | 0x20u);
        rt_gdi_unlock(); GRET(ok); return;
    }
    for (int yy = 0; yy < h; yy++) for (int xx = 0; xx < w; xx++) {
        int mx = GI(9) + xx, my = GI(10) + yy;
        bool bit = mx >= 0 && my >= 0 && mx < m->w && my < m->h && (rt_surf_row(m->surf, my)[mx] & 0xFFFFFFu);
        rt_gdi_stretch_blt(d, rt_dc_lx(d, x + xx), rt_dc_ly(d, y + yy), 1, 1, s, GI(6) + xx, GI(7) + yy, 1, 1, (bit ? fg : bg) | 0x20u);
    }
    rt_gdi_unlock();
    GRET(1);
}
RT_GUI_API(rt_api_alpha_blend) { GRET(rt_gdi_alpha_blend(GA(0), GI(1), GI(2), GI(3), GI(4), GA(5), GI(6), GI(7), GI(8), GI(9), GU(10))); }
RT_GUI_API(rt_api_transparent_blt) { GRET(rt_gdi_transparent_blt(GA(0), GI(1), GI(2), GI(3), GI(4), GA(5), GI(6), GI(7), GI(8), GI(9), GU(10))); }
RT_GUI_API(rt_api_gradient_fill) {
    /* GradientFill(hdc, TRIVERTEX *, n, mesh, nmesh, mode): rectangles (GRADIENT_FILL_RECT_H 0, _V 1) */
    const uint8_t *v = GP(1);
    const uint32_t *mesh = (const uint32_t *)GP(3);
    uint32_t mode = GU(5);
    if (!v || !mesh || mode > 1) { GRET(0); return; } /* triangles: shortcut, not drawn */
    RT_GDI_BEGIN(0);
    for (uint32_t k = 0; k < GU(4); k++) {
        const uint8_t *a = v + 16 * mesh[2 * k], *b = v + 16 * mesh[2 * k + 1];
        int32_t ax, ay, bx, by; uint16_t ac[3], bc[3];
        memcpy(&ax, a, 4); memcpy(&ay, a + 4, 4); memcpy(ac, a + 8, 6);
        memcpy(&bx, b, 4); memcpy(&by, b + 4, 4); memcpy(bc, b + 8, 6);
        int l = RT_MIN(ax, bx), r = RT_MAX(ax, bx), t = RT_MIN(ay, by), bt = RT_MAX(ay, by);
        int steps = mode == 0 ? r - l : bt - t;
        for (int i = 0; i < steps; i++) {
            double f = steps > 1 ? (double)i / (steps - 1) : 0.0;
            uint32_t rr = (uint32_t)((ac[0] + (bc[0] - ac[0]) * f) / 256.0), gg = (uint32_t)((ac[1] + (bc[1] - ac[1]) * f) / 256.0), bb = (uint32_t)((ac[2] + (bc[2] - ac[2]) * f) / 256.0);
            RtRect rc = mode == 0 ? rt_rect(l + i, t, l + i + 1, bt) : rt_rect(l, t + i, r, t + i + 1);
            RtRect d2 = rt_rect(rt_dc_lx(dc, rc.l), rt_dc_ly(dc, rc.t), rt_dc_lx(dc, rc.r), rt_dc_ly(dc, rc.b));
            rt_fill_px_color(dc, rt_dc_dev_to_px(dc, d2), (rr << 16) | (gg << 8) | bb, 13);
        }
    }
    RT_GDI_END();
    GRET(1);
}

/* ---- bitmaps ---- */
RT_GUI_API(rt_api_create_compatible_bitmap) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(GA(0));
    if (!dc) { rt_gdi_unlock(); g_last_error = 6; GRET(0); return; }
    bool mono = rt_dc_is_mono(dc);
    uint64_t h = rt_bmp_new_ddb(GI(1), GI(2), mono ? 1 : 32);
    rt_gdi_unlock();
    GRET(h);
}
RT_GUI_API(rt_api_create_discardable_bitmap) { rt_api_create_compatible_bitmap(c); }
static uint64_t rt_create_bitmap(int w, int h, int planes, int bpp, const uint8_t *bits) {
    if (planes != 1 && bpp == 1) { g_last_error = 87; return 0; }
    rt_gdi_lock();
    int b = (bpp == 1) ? 1 : 32;
    uint64_t hb = rt_bmp_new_ddb(w, h, b);
    RtBitmap *bm = rt_bmp_get(hb);
    if (bm && bits) {
        /* device-dependent bits: rows padded to 16 bits, top-down */
        int wb = ((w * bpp + 15) / 16) * 2;
        RtDibInfo di; memset(&di, 0, sizeof(di));
        di.w = w; di.h = h; di.bpp = bpp; di.top_down = true; di.stride = wb;
        di.npal = 2; di.pal[0] = 0; di.pal[1] = 0xFFFFFFu;
        if (bpp == 16) { di.masks[0] = 0xF800; di.masks[1] = 0x07E0; di.masks[2] = 0x1F; di.comp = 3; }
        if (bpp == 1 || bpp == 16 || bpp == 24 || bpp == 32) rt_bmp_set_from_dib(bm, &di, bits, 0, h);
    }
    rt_gdi_unlock();
    return hb;
}
RT_GUI_API(rt_api_create_bitmap) { GRET(rt_create_bitmap(GI(0), GI(1), (int)GU(2), (int)GU(3), GP(4))); }
RT_GUI_API(rt_api_create_bitmap_indirect) {
    const uint8_t *bm = GP(0);
    if (!bm) { g_last_error = 87; GRET(0); return; }
    int32_t w, h; uint16_t planes, bpp; uint64_t bits;
    memcpy(&w, bm + 4, 4); memcpy(&h, bm + 8, 4); memcpy(&planes, bm + 16, 2); memcpy(&bpp, bm + 18, 2); memcpy(&bits, bm + 24, 8);
    GRET(rt_create_bitmap(w, h, planes, bpp, (const uint8_t *)(uintptr_t)bits));
}
RT_GUI_API(rt_api_create_dib_section) { GRET(rt_gdi_create_dib_section(GA(0), GP(1), GU(2), (uint64_t *)GP(3), GA(4), GU(5))); }
RT_GUI_API(rt_api_create_dibitmap) {
    /* CreateDIBitmap(hdc, BITMAPINFOHEADER *, CBM_INIT, bits, BITMAPINFO *, usage) */
    const uint8_t *bih = GP(1);
    if (!bih) { g_last_error = 87; GRET(0); return; }
    int32_t w, h; memcpy(&w, bih + 4, 4); memcpy(&h, bih + 8, 4);
    uint16_t bpp; memcpy(&bpp, bih + 14, 2);
    rt_gdi_lock();
    RtDC *dc = GA(0) ? rt_dc_get(GA(0)) : NULL;
    bool mono = bpp == 1 && (!dc || rt_dc_is_mono(dc));
    uint64_t hb = rt_bmp_new_ddb(w, h < 0 ? -h : h, mono ? 1 : 32);
    rt_gdi_unlock();
    if (hb && (GU(2) & 4u) && GP(3) && GP(4)) rt_gdi_set_dibits(hb, 0, (uint32_t)(h < 0 ? -h : h), GP(3), GP(4), GU(5));
    GRET(hb);
}
RT_GUI_API(rt_api_get_dibits) { GRET(rt_gdi_get_dibits(GA(0), GA(1), GU(2), GU(3), GP(4), GP(5), GU(6))); }
RT_GUI_API(rt_api_set_dibits) { GRET(rt_gdi_set_dibits(GA(1), GU(2), GU(3), GP(4), GP(5), GU(6))); }
RT_GUI_API(rt_api_stretch_dibits) {
    GRET(rt_gdi_stretch_dibits(GA(0), GI(1), GI(2), GI(3), GI(4), GI(5), GI(6), GI(7), GI(8), GP(9), GP(10), GU(11), GU(12)));
}
RT_GUI_API(rt_api_set_dibits_to_device) {
    /* SetDIBitsToDevice(hdc, xd, yd, w, h, xs, ys, start, lines, bits, bmi, usage) */
    RtDibInfo di;
    if (!rt_dib_parse(GP(10), GU(11), &di) || !GP(9)) { g_last_error = 87; GRET(0); return; }
    uint32_t start = GU(7), lines = GU(8);
    if (start == 0 && lines >= (uint32_t)di.h) {
        GRET(rt_gdi_stretch_dibits(GA(0), GI(1), GI(2), GI(3), GI(4), GI(5), GI(6), GI(3), GI(4), GP(9), GP(10), GU(11), 0x00CC0020u) ? lines : 0);
        return;
    }
    /* banded: the bits hold scan lines [start, start + lines) of the full image */
    RtSurf *tmp = rt_surf_new(di.w, di.h, 1);
    RtDibInfo dk = di; dk.h = (int)lines; dk.top_down = true;
    for (uint32_t k = 0; k < lines; k++) {
        int scan = (int)(start + k);
        if (scan >= di.h) break;
        int y = di.top_down ? scan : di.h - 1 - scan;
        for (int x = 0; x < di.w; x++) rt_surf_row(tmp, y)[x] = rt_dib_get(&dk, GP(9), x, (int)k);
    }
    /* Only the band's rows go to the device: the source rectangle (top-down rows) cut to them. */
    int last = (int)RT_MIN((uint64_t)start + lines, (uint64_t)di.h);
    int b0 = di.top_down ? (int)start : di.h - last, b1 = di.top_down ? last : di.h - (int)start;
    int32_t sy = di.top_down ? GI(6) : di.h - GI(6) - GI(4);
    int y0 = RT_MAX(sy, b0), y1 = RT_MIN(sy + GI(4), b1);
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(GA(0));
    if (dc && y1 > y0) {
        RtBitmap *dib = rt_dc_dib_begin(dc);
        RtDC src; memset(&src, 0, sizeof(src)); src.kind = RT_DC_INFO; src.surf = tmp; rt_dc_state_default(&src.st);
        int32_t yd = GI(2) + (y0 - sy);
        RtRect dd = rt_rect(rt_dc_lx(dc, GI(1)), rt_dc_ly(dc, yd), rt_dc_lx(dc, GI(1) + GI(3)), rt_dc_ly(dc, yd + (y1 - y0)));
        rt_gdi_stretch_blt(dc, dd.l, dd.t, dd.r - dd.l, dd.b - dd.t, &src, GI(5), y0, GI(3), y1 - y0, 0x00CC0020u);
        rt_dc_dib_end(dib);
    }
    rt_gdi_unlock();
    rt_surf_free(tmp);
    GRET(dc ? lines : 0);
}
RT_GUI_API(rt_api_get_bitmap_bits) {
    /* device-dependent layout: 32bpp BGRX rows (1bpp rows padded to 16 bits for monochrome) */
    rt_gdi_lock();
    RtBitmap *b = rt_bmp_get(GA(0));
    if (!b || !GP(2)) { rt_gdi_unlock(); GRET(0); return; }
    int wb = b->width_bytes;
    int64_t want = (int64_t)GI(1), total = (int64_t)wb * b->h, n = want < total ? want : total;
    uint8_t *out = GP(2);
    int sc = b->surf->scale;
    for (int64_t i = 0; i < n; i++) out[i] = 0;
    for (int y = 0; y < b->h; y++) for (int x = 0; x < b->w; x++) {
        uint32_t v = rt_surf_row(b->surf, y * sc)[x * sc] & 0xFFFFFFu;
        if (b->bpp == 1) { int64_t o = (int64_t)y * wb + x / 8; if (o < n && v) out[o] |= (uint8_t)(0x80u >> (x & 7)); }
        else { int64_t o = (int64_t)y * wb + 4 * x; if (o + 4 <= n) memcpy(out + o, &v, 4); }
    }
    rt_gdi_unlock();
    GRET((uint64_t)n);
}
RT_GUI_API(rt_api_set_bitmap_bits) {
    rt_gdi_lock();
    RtBitmap *b = rt_bmp_get(GA(0));
    if (!b || !GP(2)) { rt_gdi_unlock(); GRET(0); return; }
    RtDibInfo di; memset(&di, 0, sizeof(di));
    di.w = b->w; di.h = b->h; di.bpp = b->bpp == 1 ? 1 : 32; di.top_down = true; di.stride = b->width_bytes;
    di.npal = 2; di.pal[0] = 0; di.pal[1] = 0xFFFFFFu;
    int lines = (int)RT_MIN((int64_t)b->h, (int64_t)GU(1) / RT_MAX(1, b->width_bytes));
    rt_bmp_set_from_dib(b, &di, GP(2), 0, lines);
    rt_gdi_unlock();
    GRET(GU(1));
}
/* The dimensions are only stored (in 0.1 mm), as on Windows. */
RT_GUI_API(rt_api_get_bitmap_dimension_ex) {
    rt_gdi_lock();
    RtBitmap *b = rt_bmp_get(GA(0));
    if (b && GP(1)) memcpy(GP(1), b->dimension, 8);
    rt_gdi_unlock();
    GRET(b != NULL);
}
RT_GUI_API(rt_api_set_bitmap_dimension_ex) {
    rt_gdi_lock();
    RtBitmap *b = rt_bmp_get(GA(0));
    if (b) {
        if (GP(3)) memcpy(GP(3), b->dimension, 8);
        b->dimension[0] = GI(1); b->dimension[1] = GI(2);
    }
    rt_gdi_unlock();
    GRET(b != NULL);
}

/* ---- regions ---- */
static uint64_t rt_rgn_new(RtRect r) {
    rt_gdi_lock();
    RtGdiObj *o;
    uint64_t h = rt_gdi_alloc(RT_GO_REGION, &o);
    if (o) { if (r.l > r.r) { int32_t t = r.l; r.l = r.r; r.r = t; } if (r.t > r.b) { int32_t t = r.t; r.t = r.b; r.b = t; } rt_rgn_set_rect(&o->rgn, r); }
    rt_gdi_unlock();
    return h;
}
RT_GUI_API(rt_api_create_rect_rgn) { GRET(rt_rgn_new(rt_rect(GI(0), GI(1), GI(2), GI(3)))); }
RT_GUI_API(rt_api_create_rect_rgn_indirect) { GRET(GP(0) ? rt_rgn_new(rt_rect_read(GP(0))) : 0); }
/* Ellipses and round rectangles as one band of rectangles per pixel row. */
static uint64_t rt_rgn_ellipse(int l, int t, int r, int b, int ew, int eh, bool round) {
    uint64_t h = rt_rgn_new(rt_rect(0, 0, 0, 0));
    if (r < l) { int x = l; l = r; r = x; }
    if (b < t) { int x = t; t = b; b = x; }
    rt_gdi_lock();
    RtGdiObj *o = rt_gdi_get(h, RT_GO_REGION);
    if (o) {
        o->rgn.n = 0;
        double rx = round ? ew / 2.0 : (r - l) / 2.0, ry = round ? eh / 2.0 : (b - t) / 2.0;
        for (int y = t; y < b; y++) {
            double cy = y + 0.5, dx;
            double top_c = t + ry, bot_c = b - ry;
            if (cy < top_c) dx = rx * sqrt(RT_MAX(0.0, 1.0 - ((top_c - cy) / ry) * ((top_c - cy) / ry)));
            else if (cy > bot_c) dx = rx * sqrt(RT_MAX(0.0, 1.0 - ((cy - bot_c) / ry) * ((cy - bot_c) / ry)));
            else dx = rx;
            int x0 = (int)lround(l + rx - dx), x1 = (int)lround(r - rx + dx);
            if (x1 > x0) rt_rgn_push(&o->rgn, rt_rect(x0, y, x1, y + 1));
        }
    }
    rt_gdi_unlock();
    return h;
}
RT_GUI_API(rt_api_create_elliptic_rgn) { GRET(rt_rgn_ellipse(GI(0), GI(1), GI(2), GI(3), 0, 0, false)); }
RT_GUI_API(rt_api_create_elliptic_rgn_indirect) { if (!GP(0)) { GRET(0); return; } RtRect r = rt_rect_read(GP(0)); GRET(rt_rgn_ellipse(r.l, r.t, r.r, r.b, 0, 0, false)); }
RT_GUI_API(rt_api_create_round_rect_rgn) { GRET(rt_rgn_ellipse(GI(0), GI(1), GI(2), GI(3), RT_MAX(1, GI(4)), RT_MAX(1, GI(5)), true)); }
RT_GUI_API(rt_api_create_polygon_rgn) {
    const int32_t *p = (const int32_t *)GP(0);
    int n = GI(1);
    uint64_t h = rt_rgn_new(rt_rect(0, 0, 0, 0));
    if (!p || n < 3) { GRET(h); return; }
    int ymin = p[1], ymax = p[1];
    for (int i = 0; i < n; i++) { ymin = RT_MIN(ymin, p[2 * i + 1]); ymax = RT_MAX(ymax, p[2 * i + 1]); }
    rt_gdi_lock();
    RtGdiObj *o = rt_gdi_get(h, RT_GO_REGION);
    double *xs = (double *)rt_gui_xalloc(sizeof(double) * (size_t)n);
    for (int y = ymin; o && y < ymax; y++) {
        double cy = y + 0.5; int nx = 0;
        for (int i = 0; i < n; i++) {
            double ax = p[2 * i], ay = p[2 * i + 1], bx = p[2 * ((i + 1) % n)], by = p[2 * ((i + 1) % n) + 1];
            if (ay == by) continue;
            if ((cy >= ay && cy < by) || (cy >= by && cy < ay)) xs[nx++] = ax + (cy - ay) * (bx - ax) / (by - ay);
        }
        qsort(xs, (size_t)nx, sizeof(double), rt_cmp_double);
        for (int i = 0; i + 1 < nx; i += 2) rt_rgn_add_rect(&o->rgn, rt_rect((int)ceil(xs[i] - 0.5), y, (int)ceil(xs[i + 1] - 0.5), y + 1));
    }
    free(xs);
    rt_gdi_unlock();
    GRET(h);
}
RT_GUI_API(rt_api_combine_rgn) {
    rt_gdi_lock();
    RtGdiObj *d = rt_gdi_get(GA(0), RT_GO_REGION), *a = rt_gdi_get(GA(1), RT_GO_REGION), *b = rt_gdi_get(GA(2), RT_GO_REGION);
    int mode = GI(3);
    if (!d || !a || (mode != 5 && !b)) { rt_gdi_unlock(); GRET(0); return; } /* ERROR */
    RtRgn r; rt_rgn_init(&r); rt_rgn_copy(&r, &a->rgn);
    switch (mode) {
    case 1: rt_rgn_and(&r, &b->rgn); break;
    case 2: rt_rgn_add(&r, &b->rgn); break;
    case 3: rt_rgn_xor(&r, &b->rgn); break;
    case 4: rt_rgn_sub(&r, &b->rgn); break;
    default: break;
    }
    rt_rgn_copy(&d->rgn, &r);
    rt_rgn_free(&r);
    int k = rt_rgn_kind(&d->rgn);
    rt_gdi_unlock();
    GRET(k);
}
RT_GUI_API(rt_api_set_rect_rgn) {
    rt_gdi_lock();
    RtGdiObj *o = rt_gdi_get(GA(0), RT_GO_REGION);
    if (o) rt_rgn_set_rect(&o->rgn, rt_rect(GI(1), GI(2), GI(3), GI(4)));
    rt_gdi_unlock();
    GRET(o != NULL);
}
RT_GUI_API(rt_api_offset_rgn) {
    rt_gdi_lock();
    RtGdiObj *o = rt_gdi_get(GA(0), RT_GO_REGION);
    int k = 0;
    if (o) { rt_rgn_offset(&o->rgn, GI(1), GI(2)); k = rt_rgn_kind(&o->rgn); }
    rt_gdi_unlock();
    GRET(k);
}
RT_GUI_API(rt_api_get_rgn_box) {
    rt_gdi_lock();
    RtGdiObj *o = rt_gdi_get(GA(0), RT_GO_REGION);
    int k = 0;
    if (o && GP(1)) { rt_rect_write(GP(1), rt_rgn_bounds(&o->rgn)); k = rt_rgn_kind(&o->rgn); }
    rt_gdi_unlock();
    GRET(k);
}
RT_GUI_API(rt_api_pt_in_region) {
    rt_gdi_lock();
    RtGdiObj *o = rt_gdi_get(GA(0), RT_GO_REGION);
    bool r = o && rt_rgn_has(&o->rgn, GI(1), GI(2));
    rt_gdi_unlock();
    GRET(r);
}
RT_GUI_API(rt_api_rect_in_region) {
    rt_gdi_lock();
    RtGdiObj *o = rt_gdi_get(GA(0), RT_GO_REGION);
    bool r = o && GP(1) && rt_rgn_hits_rect(&o->rgn, rt_rect_read(GP(1)));
    rt_gdi_unlock();
    GRET(r);
}
RT_GUI_API(rt_api_equal_rgn) {
    rt_gdi_lock();
    RtGdiObj *a = rt_gdi_get(GA(0), RT_GO_REGION), *b = rt_gdi_get(GA(1), RT_GO_REGION);
    bool eq = false;
    if (a && b) {
        RtRgn x; rt_rgn_init(&x); rt_rgn_copy(&x, &a->rgn); rt_rgn_xor(&x, &b->rgn);
        eq = x.n == 0;
        rt_rgn_free(&x);
    }
    rt_gdi_unlock();
    GRET(eq);
}
RT_GUI_API(rt_api_get_region_data) {
    /* RGNDATA: RGNDATAHEADER (32 bytes: dwSize, iType, nCount, nRgnSize, rcBound) + RECTs */
    rt_gdi_lock();
    RtGdiObj *o = rt_gdi_get(GA(0), RT_GO_REGION);
    if (!o) { rt_gdi_unlock(); GRET(0); return; }
    uint32_t need = 32 + 16u * (uint32_t)o->rgn.n;
    uint8_t *out = GP(2);
    if (out && GU(1) >= need) {
        uint32_t h[4] = { 32, 1, (uint32_t)o->rgn.n, 16u * (uint32_t)o->rgn.n };
        memcpy(out, h, 16);
        rt_rect_write(out + 16, rt_rgn_bounds(&o->rgn));
        for (int i = 0; i < o->rgn.n; i++) rt_rect_write(out + 32 + 16 * i, o->rgn.r[i]);
    }
    rt_gdi_unlock();
    GRET(need);
}
RT_GUI_API(rt_api_ext_create_region) {
    const uint8_t *d = GP(2);
    if (!d) { GRET(0); return; }
    uint32_t n; memcpy(&n, d + 8, 4);
    uint64_t h = rt_rgn_new(rt_rect(0, 0, 0, 0));
    rt_gdi_lock();
    RtGdiObj *o = rt_gdi_get(h, RT_GO_REGION);
    for (uint32_t i = 0; o && i < n; i++) rt_rgn_add_rect(&o->rgn, rt_rect_read(d + 32 + 16 * i));
    rt_gdi_unlock();
    GRET(h);
}
static bool rt_paint_rgn(uint64_t hdc, uint64_t hrgn, uint64_t hbr, int mode) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(hdc);
    RtGdiObj *o = rt_gdi_get(hrgn, RT_GO_REGION);
    if (!dc || !o) { rt_gdi_unlock(); return false; }
    RtRgn cp; rt_rgn_init(&cp); rt_rgn_copy(&cp, &o->rgn);
    uint64_t br = hbr ? hbr : dc->st.brush;
    rt_gdi_unlock();
    for (int i = 0; i < cp.n; i++) {
        if (mode == 1) rt_gdi_invert_rect(hdc, cp.r[i]);
        else rt_gdi_fill_rect(hdc, cp.r[i], br);
    }
    rt_rgn_free(&cp);
    return true;
}
RT_GUI_API(rt_api_fill_rgn) { GRET(rt_paint_rgn(GA(0), GA(1), GA(2), 0)); }
RT_GUI_API(rt_api_paint_rgn) { GRET(rt_paint_rgn(GA(0), GA(1), 0, 0)); }
RT_GUI_API(rt_api_invert_rgn) { GRET(rt_paint_rgn(GA(0), GA(1), 0, 1)); }
RT_GUI_API(rt_api_frame_rgn) {
    /* frame: the region minus itself shrunk by (w, h) */
    rt_gdi_lock();
    RtGdiObj *o = rt_gdi_get(GA(1), RT_GO_REGION);
    if (!o) { rt_gdi_unlock(); GRET(0); return; }
    RtRgn inner; rt_rgn_init(&inner);
    for (int i = 0; i < o->rgn.n; i++) { RtRect r = o->rgn.r[i]; rt_rgn_push(&inner, rt_rect(r.l + GI(3), r.t + GI(4), r.r - GI(3), r.b - GI(4))); }
    RtRgn fr; rt_rgn_init(&fr); rt_rgn_copy(&fr, &o->rgn); rt_rgn_sub(&fr, &inner);
    rt_gdi_unlock();
    for (int i = 0; i < fr.n; i++) rt_gdi_fill_rect(GA(0), fr.r[i], GA(2));
    rt_rgn_free(&fr); rt_rgn_free(&inner);
    GRET(1);
}

/* clipping */
RT_GUI_API(rt_api_select_clip_rgn) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(GA(0));
    if (!dc) { rt_gdi_unlock(); GRET(0); return; }
    if (!GA(1)) { dc->st.has_clip = false; dc->st.clip.n = 0; rt_dc_invalidate_clip(dc); rt_gdi_unlock(); GRET(2); return; }
    RtGdiObj *o = rt_gdi_get(GA(1), RT_GO_REGION);
    int k = o ? rt_gdi_combine_clip(dc, &o->rgn, 5) : 0;
    rt_gdi_unlock();
    GRET(k);
}
RT_GUI_API(rt_api_ext_select_clip_rgn) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(GA(0));
    if (!dc) { rt_gdi_unlock(); GRET(0); return; }
    int mode = GI(2);
    if (!GA(1)) {
        if (mode != 5) { rt_gdi_unlock(); GRET(0); return; }
        dc->st.has_clip = false; dc->st.clip.n = 0; rt_dc_invalidate_clip(dc); rt_gdi_unlock(); GRET(2); return;
    }
    RtGdiObj *o = rt_gdi_get(GA(1), RT_GO_REGION);
    int k = o ? rt_gdi_combine_clip(dc, &o->rgn, mode) : 0;
    rt_gdi_unlock();
    GRET(k);
}
static int rt_clip_rect_op(CpuState *c, int mode) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(GA(0));
    if (!dc) { rt_gdi_unlock(); return 0; }
    RtRect d = rt_rect(rt_dc_lx(dc, GI(1)), rt_dc_ly(dc, GI(2)), rt_dc_lx(dc, GI(3)), rt_dc_ly(dc, GI(4)));
    if (d.l > d.r) { int32_t t = d.l; d.l = d.r; d.r = t; }
    if (d.t > d.b) { int32_t t = d.t; d.t = d.b; d.b = t; }
    RtRgn r; rt_rgn_init(&r); rt_rgn_set_rect(&r, d);
    if (mode == 1 && !dc->st.has_clip) mode = 5; /* IntersectClipRect without a clip takes the rectangle */
    int k = rt_gdi_combine_clip(dc, &r, mode);
    rt_rgn_free(&r);
    rt_gdi_unlock();
    return k;
}
RT_GUI_API(rt_api_intersect_clip_rect) { GRET(rt_clip_rect_op(c, 1)); }
RT_GUI_API(rt_api_exclude_clip_rect) { GRET(rt_clip_rect_op(c, 4)); }
RT_GUI_API(rt_api_offset_clip_rgn) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(GA(0));
    int k = 0;
    if (dc) {
        if (dc->st.has_clip) { rt_rgn_offset(&dc->st.clip, GI(1), GI(2)); rt_dc_invalidate_clip(dc); }
        RtRect b; k = rt_gdi_clip_box(dc, &b);
    }
    rt_gdi_unlock();
    GRET(k);
}
RT_GUI_API(rt_api_get_clip_box) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(GA(0));
    int k = 0;
    if (dc && GP(1)) { RtRect b; k = rt_gdi_clip_box(dc, &b); rt_rect_write(GP(1), b); }
    rt_gdi_unlock();
    GRET(k);
}
RT_GUI_API(rt_api_get_clip_rgn) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(GA(0));
    RtGdiObj *o = rt_gdi_get(GA(1), RT_GO_REGION);
    int r = -1;
    if (dc && o) { if (dc->st.has_clip) { rt_rgn_copy(&o->rgn, &dc->st.clip); r = 1; } else r = 0; }
    rt_gdi_unlock();
    GRETI(r);
}
RT_GUI_API(rt_api_get_random_rgn) {
    /* SYSRGN (4): the DC's visible region, in screen coordinates for window DCs as on Windows
       NT. CLIPRGN (1): the clip region the app selected, as GetClipRgn gives it, or 0 when there
       is none. The others stay in device units. */
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(GA(0));
    RtGdiObj *o = rt_gdi_get(GA(1), RT_GO_REGION);
    int r = -1;
    if (dc && o && GI(2) == 1) {
        r = dc->st.has_clip ? 1 : 0;
        if (r) rt_rgn_copy(&o->rgn, &dc->st.clip);
    } else if (dc && o) {
        rt_rgn_copy(&o->rgn, &dc->vis);
        RtWnd *w = dc->hwnd ? rt_wnd(dc->hwnd) : NULL;
        if (GI(2) == 4 && w) {
            /* the device origin on screen: the client area's, or the window's for GetWindowDC */
            int x = 0, y = 0;
            if (dc->whole_window) {
                RtWnd *p = w->parent ? rt_wnd(w->parent) : NULL;
                if (p) rt_wnd_client_to_screen(p, &x, &y);
                x += w->wr.l; y += w->wr.t;
            } else rt_wnd_client_to_screen(w, &x, &y);
            rt_rgn_offset(&o->rgn, x, y);
        }
        r = 1;
    }
    rt_gdi_unlock();
    GRETI(r);
}
RT_GUI_API(rt_api_pt_visible) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(GA(0));
    bool v = false;
    if (dc) { int32_t x = rt_dc_lx(dc, GI(1)), y = rt_dc_ly(dc, GI(2)); v = rt_rgn_has(&dc->vis, x, y) && (!dc->st.has_clip || rt_rgn_has(&dc->st.clip, x, y)); }
    rt_gdi_unlock();
    GRET(v);
}
RT_GUI_API(rt_api_rect_visible) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(GA(0));
    bool v = false;
    if (dc && GP(1)) {
        RtRect r = rt_rect_read(GP(1));
        RtRect d = rt_rect(rt_dc_lx(dc, r.l), rt_dc_ly(dc, r.t), rt_dc_lx(dc, r.r), rt_dc_ly(dc, r.b));
        RtRgn x; rt_rgn_init(&x); rt_rgn_copy(&x, &dc->vis); if (dc->st.has_clip) rt_rgn_and(&x, &dc->st.clip);
        v = rt_rgn_hits_rect(&x, d);
        rt_rgn_free(&x);
    }
    rt_gdi_unlock();
    GRET(v);
}

/* ---- palettes (the screen is true color: palettes only hold entries) ---- */
RT_GUI_API(rt_api_create_palette) {
    const uint8_t *lp = GP(0); /* LOGPALETTE: palVersion, palNumEntries, PALETTEENTRY[] */
    if (!lp) { GRET(0); return; }
    uint16_t n; memcpy(&n, lp + 2, 2);
    rt_gdi_lock();
    RtGdiObj *o;
    uint64_t h = rt_gdi_alloc(RT_GO_PAL, &o);
    if (o) { o->u.pal.n = RT_MIN(n, 256); for (int i = 0; i < o->u.pal.n; i++) memcpy(&o->u.pal.entries[i], lp + 4 + 4 * i, 4); }
    rt_gdi_unlock();
    GRET(h);
}
RT_GUI_API(rt_api_create_halftone_palette) { GRET(rt_gdi_stock(15)); }
RT_GUI_API(rt_api_select_palette) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(GA(0));
    uint64_t old = 0;
    if (dc && rt_gdi_get(GA(1), RT_GO_PAL)) { old = dc->st.palette; dc->st.palette = GA(1); }
    rt_gdi_unlock();
    GRET(old);
}
RT_GUI_API(rt_api_realize_palette) { GRET(0); }
RT_GUI_API(rt_api_set_palette_entries) {
    rt_gdi_lock();
    RtGdiObj *o = rt_gdi_get(GA(0), RT_GO_PAL);
    uint32_t start = GU(1), n = GU(2), done = 0;
    /* only entries the palette already has: SetPaletteEntries never grows it */
    if (o && GP(3)) for (uint32_t i = 0; i < n && start + i < (uint32_t)o->u.pal.n; i++, done++) memcpy(&o->u.pal.entries[start + i], (uint8_t *)GP(3) + 4 * i, 4);
    rt_gdi_unlock();
    GRET(done);
}
RT_GUI_API(rt_api_get_palette_entries) {
    rt_gdi_lock();
    RtGdiObj *o = rt_gdi_get(GA(0), RT_GO_PAL);
    uint32_t start = GU(1), n = GU(2), done = 0;
    if (o && !GP(3)) { rt_gdi_unlock(); GRET(o->u.pal.n); return; }
    if (o) for (uint32_t i = 0; i < n && (int)(start + i) < o->u.pal.n; i++, done++) memcpy((uint8_t *)GP(3) + 4 * i, &o->u.pal.entries[start + i], 4);
    rt_gdi_unlock();
    GRET(done);
}
RT_GUI_API(rt_api_get_system_palette_entries) { GRET(0); }
RT_GUI_API(rt_api_update_colors) { GRET(1); }
RT_GUI_API(rt_api_get_nearest_palette_index) { GRET(0); }

/* ---- fonts and text ---- */
RT_GUI_API(rt_api_create_font_indirect_w) { GRET(GP(0) ? rt_font_create(GP(0)) : 0); }
RT_GUI_API(rt_api_create_font_indirect_a) {
    if (!GP(0)) { GRET(0); return; }
    uint8_t w[92]; rt_logfont_a2w(GP(0), w);
    GRET(rt_font_create(w));
}
RT_GUI_API(rt_api_create_font_indirect_ex_w) { GRET(GP(0) ? rt_font_create(GP(0)) : 0); }
static uint64_t rt_create_font_args(CpuState *c, bool wide) {
    uint8_t lf[92]; memset(lf, 0, sizeof(lf));
    int32_t v[5] = { GI(0), GI(1), GI(2), GI(3), GI(4) };
    memcpy(lf, v, 20);
    lf[20] = (uint8_t)GU(5); lf[21] = (uint8_t)GU(6); lf[22] = (uint8_t)GU(7); lf[23] = (uint8_t)GU(8);
    lf[24] = (uint8_t)GU(9); lf[25] = (uint8_t)GU(10); lf[26] = (uint8_t)GU(11); lf[27] = (uint8_t)GU(12);
    uint64_t face = GA(13);
    if (face) {
        uint16_t *w = wide ? rt_gui_wdup((const uint16_t *)(uintptr_t)face, -1) : rt_gui_a2w((const char *)(uintptr_t)face, -1);
        size_t n = RT_MIN(rt_wcslen16(w), (size_t)31);
        memcpy(lf + 28, w, n * 2);
        free(w);
    }
    return rt_font_create(lf);
}
RT_GUI_API(rt_api_create_font_a) { GRET(rt_create_font_args(c, false)); }
RT_GUI_API(rt_api_create_font_w) { GRET(rt_create_font_args(c, true)); }

RT_GUI_API(rt_api_text_out_a) {
    uint16_t *w = rt_gui_a2w((const char *)GP(3), GI(4));
    GRET(rt_gdi_ext_text_out(GA(0), GI(1), GI(2), 0, NULL, w, (int)rt_wcslen16(w), NULL));
    free(w);
}
RT_GUI_API(rt_api_text_out_w) { GRET(rt_gdi_ext_text_out(GA(0), GI(1), GI(2), 0, NULL, (const uint16_t *)GP(3), GI(4), NULL)); }
RT_GUI_API(rt_api_ext_text_out_w) {
    RtRect r; if (GP(4)) r = rt_rect_read(GP(4));
    GRET(rt_gdi_ext_text_out(GA(0), GI(1), GI(2), GU(3), GP(4) ? &r : NULL, (const uint16_t *)GP(5), (int)GU(6), (const int32_t *)GP(7)));
}
RT_GUI_API(rt_api_ext_text_out_a) {
    /* The advances in lpDx are per byte; spread them over the characters the bytes form. */
    RtRect r; if (GP(4)) r = rt_rect_read(GP(4));
    const char *s = (const char *)GP(5);
    int nb = (int)GU(6);
    uint16_t *w = s ? rt_gui_a2w(s, nb) : NULL;
    int nw = w ? (int)rt_wcslen16(w) : 0;
    int32_t *dx = NULL;
    const int32_t *sdx = (const int32_t *)GP(7);
    if (sdx && s) {
        /* with ETO_PDY each byte has an (x, y) pair, and so does each character */
        int per = (GU(3) & 0x2000u) ? 2 : 1;
        dx = (int32_t *)rt_gui_xalloc(sizeof(int32_t) * (size_t)(nw + 1) * (size_t)per);
        int bi = 0, wi = 0;
        while (bi < nb && wi < nw) {
            unsigned char b = (unsigned char)s[bi];
            int len = b < 0x80 ? 1 : (b & 0xE0) == 0xC0 ? 2 : (b & 0xF0) == 0xE0 ? 3 : 4;
            for (int j = 0; j < per; j++) {
                int32_t sum = 0;
                for (int k = 0; k < len && bi + k < nb; k++) sum += sdx[(bi + k) * per + j];
                dx[wi * per + j] = sum;
            }
            if (len == 4 && wi + 1 < nw) { wi++; for (int j = 0; j < per; j++) dx[wi * per + j] = 0; }
            bi += len; wi++;
        }
    }
    GRET(rt_gdi_ext_text_out(GA(0), GI(1), GI(2), GU(3), GP(4) ? &r : NULL, w, nw, dx));
    free(w); free(dx);
}
RT_GUI_API(rt_api_poly_text_out_w) { GRET(1); }
RT_GUI_API(rt_api_get_text_extent_point32_w) {
    int32_t cx, cy;
    bool ok = rt_gdi_text_extent(GA(0), (const uint16_t *)GP(1), GI(2), &cx, &cy);
    if (ok && GP(3)) { int32_t s[2] = { cx, cy }; memcpy(GP(3), s, 8); }
    GRET(ok);
}
RT_GUI_API(rt_api_get_text_extent_point32_a) {
    uint16_t *w = rt_gui_a2w((const char *)GP(1), GI(2));
    int32_t cx, cy;
    bool ok = rt_gdi_text_extent(GA(0), w, (int)rt_wcslen16(w), &cx, &cy);
    if (ok && GP(3)) { int32_t s[2] = { cx, cy }; memcpy(GP(3), s, 8); }
    free(w);
    GRET(ok);
}
RT_GUI_API(rt_api_get_text_extent_point_w) { rt_api_get_text_extent_point32_w(c); }
RT_GUI_API(rt_api_get_text_extent_point_a) { rt_api_get_text_extent_point32_a(c); }
/* GetTextExtentExPointW(hdc, str, n, maxExtent, lpnFit, lpnDx, size) */
static bool rt_text_extent_ex(uint64_t hdc, const uint16_t *s, int n, int max, int32_t *fit, int32_t *dx, int32_t *size) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(hdc);
    if (!dc || n < 0) { rt_gdi_unlock(); return false; }
    RtFontObj *f = rt_dc_font(dc);
    int *adv = (int *)rt_gui_xalloc(sizeof(int) * (size_t)(n + 1));
    int total = f ? rt_text_advances(f, s, n, dc->st.char_extra, adv) : 0;
    int acc = 0, k = 0;
    for (int i = 0; i < n; i++) {
        acc += adv[i];
        if (dx) dx[i] = acc;
        if (acc <= max || max < 0) k = i + 1;
    }
    if (fit) *fit = k;
    if (size) { size[0] = total; size[1] = f ? f->height : 0; }
    free(adv);
    rt_gdi_unlock();
    return true;
}
RT_GUI_API(rt_api_get_text_extent_ex_point_w) { GRET(rt_text_extent_ex(GA(0), (const uint16_t *)GP(1), GI(2), GI(3), (int32_t *)GP(4), (int32_t *)GP(5), (int32_t *)GP(6))); }
RT_GUI_API(rt_api_get_text_extent_ex_point_a) {
    /* the fit count and positions are in bytes */
    const char *s = (const char *)GP(1);
    int nb = GI(2);
    uint16_t *w = rt_gui_a2w(s, nb);
    int nw = (int)rt_wcslen16(w);
    int32_t *wdx = (int32_t *)rt_gui_xalloc(sizeof(int32_t) * (size_t)(nw + 1));
    int32_t wfit = 0;
    bool ok = rt_text_extent_ex(GA(0), w, nw, GI(3), &wfit, wdx, (int32_t *)GP(6));
    int32_t *bdx = (int32_t *)GP(5);
    int bi = 0, bfit = 0;
    for (int wi = 0; wi < nw && bi < nb; wi++) {
        unsigned char b = (unsigned char)s[bi];
        int len = b < 0x80 ? 1 : (b & 0xE0) == 0xC0 ? 2 : (b & 0xF0) == 0xE0 ? 3 : 4;
        for (int k = 0; k < len && bi + k < nb; k++) if (bdx) bdx[bi + k] = wdx[wi];
        if (wi < wfit) bfit = bi + len;
        if (len == 4) wi++;
        bi += len;
    }
    if (GP(4)) memcpy(GP(4), &bfit, 4);
    free(w); free(wdx);
    GRET(ok);
}
RT_GUI_API(rt_api_get_text_metrics_w) { GRET(rt_gdi_text_metrics(GA(0), GP(1), true)); }
RT_GUI_API(rt_api_get_text_metrics_a) { GRET(rt_gdi_text_metrics(GA(0), GP(1), false)); }
static bool rt_char_widths(uint64_t hdc, uint32_t first, uint32_t last, void *out, int kind) {
    /* kind 0: int widths, 1: ABC ints, 2: ABC floats, 3: float widths */
    if (!out || last < first) { g_last_error = 87; return false; }
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(hdc);
    if (!dc) { rt_gdi_unlock(); g_last_error = 6; return false; }
    RtFontObj *f = rt_dc_font(dc);
    for (uint32_t ch = first; ch <= last; ch++) {
        int a = f ? rt_font_glyph(f, ch).adv : 0;
        size_t i = ch - first;
        if (kind == 0) { int32_t v = a; memcpy((uint8_t *)out + 4 * i, &v, 4); }
        else if (kind == 1) { int32_t v[3] = { 0, a, 0 }; memcpy((uint8_t *)out + 12 * i, v, 12); }
        else if (kind == 2) { float v[3] = { 0, (float)a, 0 }; memcpy((uint8_t *)out + 12 * i, v, 12); }
        else { float v = (float)a; memcpy((uint8_t *)out + 4 * i, &v, 4); }
    }
    rt_gdi_unlock();
    return true;
}
RT_GUI_API(rt_api_get_char_width32_w) { GRET(rt_char_widths(GA(0), GU(1), GU(2), GP(3), 0)); }
RT_GUI_API(rt_api_get_char_width32_a) { GRET(rt_char_widths(GA(0), GU(1), GU(2), GP(3), 0)); }
RT_GUI_API(rt_api_get_char_width_w) { GRET(rt_char_widths(GA(0), GU(1), GU(2), GP(3), 0)); }
RT_GUI_API(rt_api_get_char_width_a) { GRET(rt_char_widths(GA(0), GU(1), GU(2), GP(3), 0)); }
RT_GUI_API(rt_api_get_char_width_float_w) { GRET(rt_char_widths(GA(0), GU(1), GU(2), GP(3), 3)); }
RT_GUI_API(rt_api_get_char_width_float_a) { GRET(rt_char_widths(GA(0), GU(1), GU(2), GP(3), 3)); }
RT_GUI_API(rt_api_get_char_abc_widths_w) { GRET(rt_char_widths(GA(0), GU(1), GU(2), GP(3), 1)); }
RT_GUI_API(rt_api_get_char_abc_widths_a) { GRET(rt_char_widths(GA(0), GU(1), GU(2), GP(3), 1)); }
RT_GUI_API(rt_api_get_char_abc_widths_float_w) { GRET(rt_char_widths(GA(0), GU(1), GU(2), GP(3), 2)); }
RT_GUI_API(rt_api_get_char_abc_widths_float_a) { GRET(rt_char_widths(GA(0), GU(1), GU(2), GP(3), 2)); }
/* GetCharABCWidthsI(hdc, giFirst, cgi, pgi, pabc): cgi glyphs, from pgi or giFirst on; our
   glyph indices are the characters. */
RT_GUI_API(rt_api_get_char_abc_widths_i) {
    uint32_t first = GU(1), n = GU(2);
    const uint8_t *gi = GP(3);
    uint8_t *out = GP(4);
    if (!out) { g_last_error = 87; GRET(0); return; }
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(GA(0));
    if (!dc) { rt_gdi_unlock(); g_last_error = 6; GRET(0); return; }
    RtFontObj *f = rt_dc_font(dc);
    for (uint32_t i = 0; i < n; i++) {
        uint16_t g16 = 0;
        if (gi) memcpy(&g16, gi + 2 * (size_t)i, 2);
        int32_t v[3] = { 0, f ? rt_font_glyph(f, gi ? g16 : first + i).adv : 0, 0 };
        memcpy(out + 12 * (size_t)i, v, 12);
    }
    rt_gdi_unlock();
    GRET(1);
}
/* GetCharacterPlacementW: one glyph per character, our glyph "indices" being the characters
   (ExtTextOut with ETO_GLYPH_INDEX takes them back). */
/* `ansi`: `res` is a GCP_RESULTSA, whose lpOutString takes the bytes of `ansi` (one per character:
   shortcut: assumes a single-byte code page; upgrade by mapping characters back to their bytes). */
static uint32_t rt_char_placement(uint64_t hdc, const uint16_t *s, int n, uint8_t *res, const char *ansi) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(hdc);
    if (!dc || n < 0) { rt_gdi_unlock(); return 0; }
    RtFontObj *f = rt_dc_font(dc);
    int total = 0;
    /* GCP_RESULTSW: lStructSize 0, lpOutString 8, lpOrder 16, lpDx 24, lpCaretPos 32, lpClass 40, lpGlyphs 48, nGlyphs 56, nMaxFit 60 */
    uint64_t out_s = 0, order = 0, dx = 0, caret = 0, cls = 0, glyphs = 0; uint32_t ng = (uint32_t)n;
    if (res) {
        memcpy(&out_s, res + 8, 8); memcpy(&order, res + 16, 8); memcpy(&dx, res + 24, 8); memcpy(&caret, res + 32, 8);
        memcpy(&cls, res + 40, 8); memcpy(&glyphs, res + 48, 8); memcpy(&ng, res + 56, 4);
    }
    int lim = res ? (int)RT_MIN((uint32_t)n, ng) : n;
    for (int i = 0; i < n; i++) {
        int a = f ? rt_font_glyph(f, s[i]).adv : 0;
        if (i < lim) {
            if (out_s && ansi) ((char *)(uintptr_t)out_s)[i] = ansi[i];
            else if (out_s) ((uint16_t *)(uintptr_t)out_s)[i] = s[i];
            if (order) ((uint32_t *)(uintptr_t)order)[i] = (uint32_t)i;
            if (dx) ((int32_t *)(uintptr_t)dx)[i] = a;
            if (caret) ((int32_t *)(uintptr_t)caret)[i] = total;
            if (cls) ((uint8_t *)(uintptr_t)cls)[i] = 0;
            if (glyphs) ((uint16_t *)(uintptr_t)glyphs)[i] = s[i];
        }
        total += a;
    }
    if (res) { uint32_t g = (uint32_t)lim; memcpy(res + 56, &g, 4); int32_t mf = lim; memcpy(res + 60, &mf, 4); }
    int h = f ? f->height : 0;
    rt_gdi_unlock();
    return RT_MAKELONG(total, h);
}
/* GetCharacterPlacement(hdc, lpString, nCount, nMaxExtent, lpResults, dwFlags) */
RT_GUI_API(rt_api_get_character_placement_w) { GRET(rt_char_placement(GA(0), (const uint16_t *)GP(1), GI(2), GP(4), NULL)); }
RT_GUI_API(rt_api_get_character_placement_a) {
    uint16_t *w = rt_gui_a2w((const char *)GP(1), GI(2));
    int n = (int)rt_wcslen16(w);
    GRET(rt_char_placement(GA(0), w, n, GP(4), (const char *)GP(1)));
    free(w);
}
RT_GUI_API(rt_api_get_glyph_indices_w) {
    const uint16_t *s = (const uint16_t *)GP(1);
    uint16_t *out = (uint16_t *)GP(3);
    if (!s || !out) { GRET((uint32_t)-1); return; }
    for (int i = 0; i < GI(2); i++) out[i] = s[i];
    GRET((uint32_t)GI(2));
}
RT_GUI_API(rt_api_get_text_face_w) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(GA(0));
    RtFontObj *f = dc ? rt_dc_font(dc) : NULL;
    int n = 0;
    if (f) { if (GP(2)) n = rt_gui_copy_w((uint16_t *)GP(2), GI(1), f->face); else n = (int)rt_wcslen16(f->face) + 1; }
    rt_gdi_unlock();
    GRET(n);
}
RT_GUI_API(rt_api_get_text_face_a) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(GA(0));
    RtFontObj *f = dc ? rt_dc_font(dc) : NULL;
    int n = 0;
    if (f) { if (GP(2)) n = rt_gui_copy_a((char *)GP(2), GI(1), f->face); else { char *a = rt_gui_w2a(f->face, -1); n = (int)strlen(a) + 1; free(a); } }
    rt_gdi_unlock();
    GRET(n);
}
RT_GUI_API(rt_api_get_text_charset) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(GA(0));
    RtFontObj *f = dc ? rt_dc_font(dc) : NULL;
    int cs = f ? (f->charset == 1 ? 0 : f->charset) : 0;
    rt_gdi_unlock();
    GRET(cs);
}
RT_GUI_API(rt_api_get_text_charset_info) { if (GP(1)) memset(GP(1), 0, 24); rt_api_get_text_charset(c); }
/* GetOutlineTextMetrics: not provided (the font has no OUTLINETEXTMETRIC here); callers fall
   back to GetTextMetrics, as for raster fonts on Windows. */
RT_GUI_API(rt_api_get_outline_text_metrics_a) { g_last_error = 87; GRET(0); }
RT_GUI_API(rt_api_get_outline_text_metrics_w) { g_last_error = 87; GRET(0); }
RT_GUI_API(rt_api_get_kerning_pairs_w) { GRET(0); }
RT_GUI_API(rt_api_get_font_unicode_ranges) { GRET(0); }
RT_GUI_API(rt_api_get_font_data) { g_last_error = 87; GRET((uint32_t)-1); } /* GDI_ERROR: no font tables */
/* shortcut: GetGlyphOutline has no CoreText outline extraction behind it and fails with
   GDI_ERROR for every format; build GLYPHMETRICS and the bitmap or curve data from CTFont paths
   when a program draws text through it. */
RT_GUI_API(rt_api_get_glyph_outline_w) { g_last_error = 87; GRET((uint32_t)-1); }
RT_GUI_API(rt_api_get_glyph_outline_a) { g_last_error = 87; GRET((uint32_t)-1); }
RT_GUI_API(rt_api_get_font_language_info) { GRET(0); }
/* TranslateCharsetInfo(src, CHARSETINFO *, flags): TCI_SRCCHARSET 1, TCI_SRCCODEPAGE 2 */
RT_GUI_API(rt_api_translate_charset_info) {
    static const struct { uint32_t cs, cp; } t[] = {
        {0, 1252}, {238, 1250}, {204, 1251}, {161, 1253}, {162, 1254}, {177, 1255}, {178, 1256}, {186, 1257}, {163, 1258},
        {222, 874}, {128, 932}, {134, 936}, {129, 949}, {136, 950}, {130, 1361}, {255, 437}, {2, 42},
    };
    uint8_t *out = GP(1);
    uint32_t src = (uint32_t)(GA(0) & 0xFFFFFFFFu), flags = GU(2);
    if (!out) { GRET(0); return; }
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        if ((flags == 1 && t[i].cs == src) || (flags == 2 && t[i].cp == src)) {
            memset(out, 0, 24);
            memcpy(out, &t[i].cs, 4); memcpy(out + 4, &t[i].cp, 4);
            uint32_t fs = 1u << (i < 16 ? i : 0);
            memcpy(out + 16, &fs, 4);
            GRET(1);
            return;
        }
    }
    GRET(0);
}
/* EnumFontFamiliesEx(hdc, LOGFONT *, proc, lParam, flags): one call per family on this Mac
   (or the one asked for), with ENUMLOGFONTEX and NEWTEXTMETRICEX. */
static uint64_t rt_enum_fonts(CpuState *c, bool wide, bool ex) {
    uint64_t proc = ex ? GA(2) : GA(2), lp = GA(3);
    uint16_t want[32] = { 0 };
    if (ex && GP(1)) {
        if (wide) memcpy(want, (uint8_t *)GP(1) + 28, 64);
        else { uint8_t w[92]; rt_logfont_a2w(GP(1), w); memcpy(want, w + 28, 64); }
    } else if (!ex && GA(1)) {
        uint16_t *w = rt_arg_wstr(GA(1), wide);
        if (w) { size_t n = RT_MIN(rt_wcslen16(w), (size_t)31); memcpy(want, w, n * 2); free(w); }
    }
    want[31] = 0;
    uint16_t (*names)[32] = NULL;
    int n = rt_font_family_names(&names);
    static const char *base[] = { "Arial", "Courier New", "Tahoma", "Times New Roman", "Verdana", "Segoe UI", "MS Shell Dlg", "Consolas", "Lucida Console" };
    int nb = (int)(sizeof(base) / sizeof(base[0]));
    uint64_t r = 1;
    for (int i = 0; i < n + nb && r; i++) {
        uint16_t face[32]; memset(face, 0, sizeof(face));
        if (i < nb) { for (int k = 0; base[i][k]; k++) face[k] = (uint16_t)(unsigned char)base[i][k]; }
        else memcpy(face, names[i - nb], 64);
        if (i >= nb) { bool dup = false; for (int k = 0; k < nb; k++) if (rt_face_is(face, base[k])) dup = true; if (dup) continue; }
        if (want[0] && rt_wcsicmp16(face, want) != 0) continue;
        /* ENUMLOGFONTEXW: LOGFONTW, elfFullName[64], elfStyle[32], elfScript[32] (380 bytes) */
        uint8_t elf[380]; memset(elf, 0, sizeof(elf));
        int32_t h = -12; memcpy(elf, &h, 4); int32_t wt = 400; memcpy(elf + 16, &wt, 4);
        elf[23] = 0; elf[27] = 0;
        memcpy(elf + 28, face, 62);
        memcpy(elf + 92, face, 62);
        /* NEWTEXTMETRICEXW */
        uint8_t ntm[96]; memset(ntm, 0, sizeof(ntm));
        int32_t tm[11] = { 16, 13, 3, 4, 0, 7, 14, 400, 0, 96, 96 }; memcpy(ntm, tm, 44);
        ntm[55] = 0x06; /* TrueType, vector */
        uint32_t type = 4; /* TRUETYPE_FONTTYPE */
        uint8_t abuf[380];
        void *arg_elf = elf;
        if (!wide) {
            memset(abuf, 0, sizeof(abuf));
            rt_logfont_w2a(elf, abuf);
            uint16_t fn[64]; memcpy(fn, face, 64);
            rt_gui_copy_a((char *)abuf + 60, 64, fn);
            arg_elf = abuf;
        }
        uint64_t args[4] = { (uint64_t)(uintptr_t)arg_elf, (uint64_t)(uintptr_t)ntm, type, lp };
        const uint32_t sizes[4] = { (uint32_t)sizeof(elf), (uint32_t)sizeof(ntm), 0, 0 };
        r = rt_gui_call_mem(proc, 4, args, 3u, sizes);
    }
    free(names);
    return r;
}
RT_GUI_API(rt_api_enum_font_families_ex_w) { GRET(rt_enum_fonts(c, true, true)); }
RT_GUI_API(rt_api_enum_font_families_ex_a) { GRET(rt_enum_fonts(c, false, true)); }
RT_GUI_API(rt_api_enum_font_families_w) { GRET(rt_enum_fonts(c, true, false)); }
RT_GUI_API(rt_api_enum_font_families_a) { GRET(rt_enum_fonts(c, false, false)); }
RT_GUI_API(rt_api_enum_fonts_w) { GRET(rt_enum_fonts(c, true, false)); }
RT_GUI_API(rt_api_enum_fonts_a) { GRET(rt_enum_fonts(c, false, false)); }
/* Fonts the app brings stay unknown to CoreText here. */
RT_GUI_API(rt_api_add_font_resource_ex_w) { GRET(0); }
RT_GUI_API(rt_api_add_font_resource_w) { GRET(0); }
RT_GUI_API(rt_api_remove_font_resource_ex_w) { GRET(0); }
RT_GUI_API(rt_api_add_font_mem_resource_ex) { if (GP(3)) memset(GP(3), 0, 4); g_last_error = 87; GRET(0); }
RT_GUI_API(rt_api_remove_font_mem_resource_ex) { GRET(0); }

/* GetDIBColorTable / SetDIBColorTable(hdc, start, count, RGBQUAD *): the color table of the DIB
   section selected into a memory DC. Returns the entries copied; 0 when the DC has no DIB with
   a color table. A changed table shows on the next GDI read of the bitmap. */
static uint32_t rt_dib_color_table(uint64_t hdc, uint32_t start, uint32_t count, uint8_t *rgb, bool set) {
    if (!rgb) { g_last_error = 87; return 0; }
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(hdc);
    RtBitmap *b = dc && dc->kind == RT_DC_MEMORY ? rt_bmp_get(dc->st.bitmap) : NULL;
    uint32_t n = 0;
    if (b && b->dib && b->bpp <= 8 && start < (uint32_t)b->ncolors) {
        n = RT_MIN(count, (uint32_t)b->ncolors - start);
        if (set) memcpy(b->colors + start, rgb, (size_t)n * 4); /* the bits keep their indices */
        else memcpy(rgb, b->colors + start, (size_t)n * 4);
    }
    rt_gdi_unlock();
    if (!n) g_last_error = 6;
    return n;
}
RT_GUI_API(rt_api_get_dib_color_table) { GRET(rt_dib_color_table(GA(0), GU(1), GU(2), (uint8_t *)GP(3), false)); }
RT_GUI_API(rt_api_set_dib_color_table) { GRET(rt_dib_color_table(GA(0), GU(1), GU(2), (uint8_t *)GP(3), true)); }
