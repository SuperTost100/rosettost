/* ============================ comctl32: shared pieces ============================
   The common controls are built-in window classes like the standard controls: each is a C
   window procedure (RT_BUILTIN_WNDPROC) keeping its state in RtWnd.ctl, drawn the classic
   Windows way through GDI with the system colors. Controls talk to their parent with
   WM_NOTIFY. Which structures they send (ANSI or Unicode) follows the parent's answer to
   WM_NOTIFYFORMAT, asked when the control is created and again on NF_REQUERY, and
   CCM_SETUNICODEFORMAT, as on Windows.

   Files:
     comctl.c            this file: notifications, drawing helpers, InitCommonControls,
                         window subclassing (SetWindowSubclass and friends)
     comctl_imagelist.c  image lists
     comctl_tree.c       the tree view
     comctl_bars.c       status bar, progress bar, trackbar, up-down control
     comctl_tips.c       tooltips and the tab control
     comctl_list.c       header and list view
     comctl_tool.c       toolbar and rebar

   Structure layouts are the Win64 ones: pointers and handles are 8 bytes, so NMHDR is
   { hwndFrom 0, idFrom 8, code 16 } and 24 bytes long. */

/* ---- notification codes ---- */
#define RT_NM_OUTOFMEMORY ((uint32_t)-1)
#define RT_NM_CLICK ((uint32_t)-2)
#define RT_NM_DBLCLK ((uint32_t)-3)
#define RT_NM_RETURN ((uint32_t)-4)
#define RT_NM_RCLICK ((uint32_t)-5)
#define RT_NM_RDBLCLK ((uint32_t)-6)
#define RT_NM_SETFOCUS ((uint32_t)-7)
#define RT_NM_KILLFOCUS ((uint32_t)-8)
#define RT_NM_CUSTOMDRAW ((uint32_t)-12)
#define RT_NM_HOVER ((uint32_t)-13)
#define RT_NM_KEYDOWN ((uint32_t)-15)
#define RT_NM_RELEASEDCAPTURE ((uint32_t)-16)
#define RT_NM_CHAR ((uint32_t)-18)
#define RT_NM_TOOLTIPSCREATED ((uint32_t)-19)

/* custom draw */
#define RT_CDDS_PREPAINT 0x1u
#define RT_CDDS_POSTPAINT 0x2u
#define RT_CDDS_PREERASE 0x3u
#define RT_CDDS_ITEM 0x10000u
#define RT_CDDS_ITEMPREPAINT (RT_CDDS_ITEM | RT_CDDS_PREPAINT)
#define RT_CDDS_ITEMPOSTPAINT (RT_CDDS_ITEM | RT_CDDS_POSTPAINT)
#define RT_CDDS_SUBITEM 0x20000u
#define RT_CDRF_DODEFAULT 0x0u
#define RT_CDRF_NEWFONT 0x2u
#define RT_CDRF_SKIPDEFAULT 0x4u
#define RT_CDRF_NOTIFYPOSTPAINT 0x10u
#define RT_CDRF_NOTIFYITEMDRAW 0x20u
#define RT_CDRF_NOTIFYSUBITEMDRAW 0x20u
#define RT_CDIS_SELECTED 0x1u
#define RT_CDIS_GRAYED 0x2u
#define RT_CDIS_DISABLED 0x4u
#define RT_CDIS_CHECKED 0x8u
#define RT_CDIS_FOCUS 0x10u
#define RT_CDIS_DEFAULT 0x20u
#define RT_CDIS_HOT 0x40u

/* common control messages */
#define RT_CCM_SETBKCOLOR 0x2001u
#define RT_CCM_SETCOLORSCHEME 0x2002u
#define RT_CCM_GETCOLORSCHEME 0x2003u
#define RT_CCM_GETDROPTARGET 0x2004u
#define RT_CCM_SETUNICODEFORMAT 0x2005u
#define RT_CCM_GETUNICODEFORMAT 0x2006u
#define RT_CCM_SETVERSION 0x2007u
#define RT_CCM_GETVERSION 0x2008u
#define RT_CCM_SETNOTIFYWINDOW 0x2009u
#define RT_CCM_SETWINDOWTHEME 0x200Bu
#define RT_CCM_DPISCALE 0x200Cu

/* common control styles (CCS_*) */
#define RT_CCS_TOP 0x1u
#define RT_CCS_NOMOVEY 0x2u
#define RT_CCS_BOTTOM 0x3u
#define RT_CCS_NORESIZE 0x4u
#define RT_CCS_NOPARENTALIGN 0x8u
#define RT_CCS_ADJUSTABLE 0x20u
#define RT_CCS_NODIVIDER 0x40u
#define RT_CCS_VERT 0x80u

#define RT_CLR_NONE 0xFFFFFFFFu
#define RT_CLR_DEFAULT 0xFF000000u

/* system color indexes */
#define RT_COLOR_WINDOW 5
#define RT_COLOR_WINDOWFRAME 6
#define RT_COLOR_WINDOWTEXT 8
#define RT_COLOR_HIGHLIGHT 13
#define RT_COLOR_HIGHLIGHTTEXT 14
#define RT_COLOR_BTNFACE 15
#define RT_COLOR_BTNSHADOW 16
#define RT_COLOR_GRAYTEXT 17
#define RT_COLOR_BTNTEXT 18
#define RT_COLOR_BTNHIGHLIGHT 20
#define RT_COLOR_3DDKSHADOW 21
#define RT_COLOR_3DLIGHT 22
#define RT_COLOR_INFOTEXT 23
#define RT_COLOR_INFOBK 24
#define RT_COLOR_HOTLIGHT 26

/* virtual keys */
#define RT_VK_BACK 0x08u
#define RT_VK_TAB 0x09u
#define RT_VK_RETURN 0x0Du
#define RT_VK_SHIFT 0x10u
#define RT_VK_CONTROL 0x11u
#define RT_VK_ESCAPE 0x1Bu
#define RT_VK_SPACE 0x20u
#define RT_VK_PRIOR 0x21u
#define RT_VK_NEXT 0x22u
#define RT_VK_END 0x23u
#define RT_VK_HOME 0x24u
#define RT_VK_LEFT 0x25u
#define RT_VK_UP 0x26u
#define RT_VK_RIGHT 0x27u
#define RT_VK_DOWN 0x28u
#define RT_VK_DELETE 0x2Eu
#define RT_VK_MULTIPLY 0x6Au
#define RT_VK_ADD 0x6Bu
#define RT_VK_SUBTRACT 0x6Du
#define RT_VK_F2 0x71u

/* WM_GETDLGCODE results */
#define RT_DLGC_WANTARROWS 0x1u
#define RT_DLGC_WANTTAB 0x2u
#define RT_DLGC_WANTALLKEYS 0x4u
#define RT_DLGC_WANTCHARS 0x80u

#define RT_IDC_ARROW (0x05000000ULL | 32512u)

/* ---- little-endian structure access ---- */
static inline uint32_t rt_cc_u32(const void *p, int off) { uint32_t v; memcpy(&v, (const uint8_t *)p + off, 4); return v; }
static inline int32_t rt_cc_i32(const void *p, int off) { int32_t v; memcpy(&v, (const uint8_t *)p + off, 4); return v; }
static inline uint64_t rt_cc_u64(const void *p, int off) { uint64_t v; memcpy(&v, (const uint8_t *)p + off, 8); return v; }
static inline uint16_t rt_cc_u16(const void *p, int off) { uint16_t v; memcpy(&v, (const uint8_t *)p + off, 2); return v; }
static inline void rt_cc_set32(void *p, int off, uint32_t v) { memcpy((uint8_t *)p + off, &v, 4); }
static inline void rt_cc_set64(void *p, int off, uint64_t v) { memcpy((uint8_t *)p + off, &v, 8); }
static inline void rt_cc_set16(void *p, int off, uint16_t v) { memcpy((uint8_t *)p + off, &v, 2); }

/* LPSTR_TEXTCALLBACK */
#define RT_TEXTCALLBACK ((uint64_t)-1)

/* A guest string argument in either character set: a UTF-16 copy (caller frees), an empty
   string for NULL. */
static uint16_t *rt_cc_str(uint64_t p, bool wide) {
    if (!p || p == RT_TEXTCALLBACK) return rt_gui_wdup((const uint16_t *)u"", 0);
    return wide ? rt_gui_wdup((const uint16_t *)(uintptr_t)p, -1) : rt_gui_a2w((const char *)(uintptr_t)p, -1);
}
/* Copy `src` into a guest buffer of `cap` characters in either character set. */
static int rt_cc_copy_out(uint64_t dst, int cap, const uint16_t *src, bool wide) {
    if (!dst || cap <= 0) return 0;
    if (!src) src = (const uint16_t *)u"";
    return wide ? rt_gui_copy_w((uint16_t *)(uintptr_t)dst, cap, src) : rt_gui_copy_a((char *)(uintptr_t)dst, cap, src);
}
static bool rt_cc_wcseq(const uint16_t *a, const uint16_t *b) {
    if (!a || !b) return a == b;
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

/* ---- state every control keeps ---- */
typedef struct {
    uint64_t hwnd;
    uint64_t notify;        /* window that gets WM_NOTIFY: the parent at creation */
    bool unicode;           /* notifications in their W form */
    int version;            /* CCM_SETVERSION */
    bool redraw;            /* WM_SETREDRAW */
} RtCcBase;

/* Whether `parent` wants Unicode notifications from control `hwnd`. */
static bool rt_cc_query_format(uint64_t hwnd, uint64_t parent) {
    if (!parent || !rt_wnd(parent)) return true;
    return rt_msg_send(parent, WM_NOTIFYFORMAT, hwnd, 3 /* NF_QUERY */, true) == 2; /* NFR_UNICODE */
}

/* Fill in the base from WM_NCCREATE / WM_CREATE's CREATESTRUCT. */
static void rt_cc_base_init(RtCcBase *b, uint64_t hwnd, uint64_t lp) {
    b->hwnd = hwnd;
    b->notify = lp ? rt_cc_u64((const void *)(uintptr_t)lp, 24) : 0; /* CREATESTRUCT.hwndParent */
    if (!b->notify) { RtWnd *w = rt_wnd(hwnd); if (w) b->notify = rt_wnd_is_child(w) ? w->parent : w->owner; }
    b->unicode = rt_cc_query_format(hwnd, b->notify);
    b->version = 6;
    b->redraw = true;
}

/* The control's id, as WM_NOTIFY's wParam and NMHDR.idFrom carry it. */
static uint64_t rt_cc_id(uint64_t hwnd) {
    RtWnd *w = rt_wnd(hwnd);
    return (w && rt_wnd_is_child(w)) ? w->id : 0;
}

/* Send WM_NOTIFY with structure `nm` (NMHDR first). Returns the parent's result. */
static uint64_t rt_cc_notify(RtCcBase *b, uint32_t code, void *nm) {
    uint64_t id = rt_cc_id(b->hwnd);
    rt_cc_set64(nm, 0, b->hwnd);
    rt_cc_set64(nm, 8, id);
    rt_cc_set32(nm, 16, code);
    rt_cc_set32(nm, 20, 0);
    if (!b->notify || !rt_wnd(b->notify)) return 0;
    return rt_msg_send(b->notify, WM_NOTIFY, id, (uint64_t)(uintptr_t)nm, true);
}
static uint64_t rt_cc_notify_simple(RtCcBase *b, uint32_t code) {
    uint8_t nm[24];
    return rt_cc_notify(b, code, nm);
}
/* WM_COMMAND to the parent, as controls send it for notifications that predate WM_NOTIFY. */
static void rt_cc_command(RtCcBase *b, uint32_t code) {
    if (b->notify && rt_wnd(b->notify))
        rt_msg_send(b->notify, WM_COMMAND, RT_MAKELONG((uint16_t)rt_cc_id(b->hwnd), code), b->hwnd, true);
}

/* Messages every common control answers the same way. Returns true when it handled `msg`. */
static bool rt_cc_base_msg(RtCcBase *b, uint32_t msg, uint64_t wp, uint64_t lp, uint64_t *res) {
    RtWnd *w = rt_wnd(b->hwnd);
    switch (msg) {
    case WM_NOTIFYFORMAT:
        if (lp == 4) { /* NF_REQUERY: ask the parent again */
            b->unicode = rt_cc_query_format(b->hwnd, b->notify);
            *res = b->unicode ? 2 : 1;
        } else *res = 2; /* the control itself is Unicode */
        return true;
    case RT_CCM_SETUNICODEFORMAT: *res = b->unicode; b->unicode = wp != 0; return true;
    case RT_CCM_GETUNICODEFORMAT: *res = b->unicode; return true;
    case RT_CCM_SETVERSION: {
        int old = b->version;
        if ((int)wp > 6) { *res = (uint64_t)-1; return true; } /* versions above 6 are rejected */
        b->version = (int)wp;
        *res = (uint64_t)old;
        return true;
    }
    case RT_CCM_GETVERSION: *res = (uint64_t)b->version; return true;
    case RT_CCM_SETNOTIFYWINDOW: *res = b->notify; b->notify = wp; return true;
    case RT_CCM_SETWINDOWTHEME: *res = 0; return true;
    case RT_CCM_DPISCALE: *res = 0; return true;
    case WM_SETFONT:
        if (w) { w->font = wp; if (lp) rt_wnd_invalidate(w, NULL, true, false); }
        *res = 0;
        return true;
    case WM_GETFONT: *res = w ? w->font : 0; return true;
    case WM_SETREDRAW:
        b->redraw = wp != 0;
        if (w) { w->redraw_off = !wp; if (wp) rt_wnd_invalidate(w, NULL, true, true); }
        *res = 0;
        return true;
    default:
        return false;
    }
}

/* The control's font: WM_SETFONT's, or DEFAULT_GUI_FONT. */
static uint64_t rt_cc_font(uint64_t hwnd) {
    RtWnd *w = rt_wnd(hwnd);
    if (w && w->font && rt_gdi_get(w->font, RT_GO_FONT)) return w->font;
    return rt_font_stock(17);
}

static void rt_cc_invalidate(uint64_t hwnd) { RtWnd *w = rt_wnd(hwnd); if (w) rt_wnd_invalidate(w, NULL, true, false); }
static void rt_cc_invalidate_rect(uint64_t hwnd, RtRect r) { RtWnd *w = rt_wnd(hwnd); if (w) rt_wnd_invalidate(w, &r, true, false); }
static RtRect rt_cc_client(uint64_t hwnd) {
    RtWnd *w = rt_wnd(hwnd);
    return w ? rt_rect(0, 0, w->cr.r - w->cr.l, w->cr.b - w->cr.t) : rt_rect(0, 0, 0, 0);
}
static uint64_t rt_cc_parent(uint64_t hwnd) {
    RtWnd *w = rt_wnd(hwnd);
    return w ? (rt_wnd_is_child(w) ? w->parent : w->owner) : 0;
}

/* ---- painting ----
   A control paints in WM_PAINT (into the given DC when wParam has one, as common controls
   allow) and in WM_PRINTCLIENT. The DC's state is saved around the control's drawing. */
typedef struct { uint64_t hdc; bool own; uint8_t ps[72]; int saved; RtRect paint; } RtCcPaint;

static bool rt_cc_paint_begin(uint64_t hwnd, uint32_t msg, uint64_t wp, RtCcPaint *p) {
    memset(p, 0, sizeof(*p));
    if (msg == WM_PAINT && !wp) {
        p->hdc = rt_wnd_begin_paint(hwnd, p->ps);
        p->own = true;
        p->paint = rt_rect_read(p->ps + 12);
    } else {
        p->hdc = wp;
        p->paint = rt_cc_client(hwnd);
    }
    if (!p->hdc) return false;
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(p->hdc);
    if (dc) p->saved = rt_gdi_save_dc(dc);
    rt_gdi_unlock();
    rt_gdi_select(p->hdc, rt_cc_font(hwnd));
    return true;
}
static void rt_cc_paint_end(uint64_t hwnd, RtCcPaint *p) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(p->hdc);
    if (dc && p->saved) { rt_gdi_restore_dc(dc, p->saved); rt_dc_invalidate_clip(dc); }
    rt_gdi_unlock();
    if (p->own) rt_wnd_end_paint(hwnd, p->ps);
}

/* Fill with a COLORREF. */
static void rt_cc_fill(uint64_t hdc, RtRect r, uint32_t cr) {
    if (rt_rect_empty(r)) return;
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(hdc);
    if (!dc) { rt_gdi_unlock(); return; }
    RtBitmap *dib = rt_dc_dib_begin(dc);
    RtRect d = rt_rect(rt_dc_lx(dc, r.l), rt_dc_ly(dc, r.t), rt_dc_lx(dc, r.r), rt_dc_ly(dc, r.b));
    rt_fill_px_color(dc, rt_dc_dev_to_px(dc, d), rt_cr_to_px(cr), 13);
    rt_dc_dib_end(dib);
    rt_gdi_unlock();
}
static void rt_cc_fill_sys(uint64_t hdc, RtRect r, int color) { rt_cc_fill(hdc, r, rt_sys_color(color)); }
/* A one-pixel frame. */
static void rt_cc_frame(uint64_t hdc, RtRect r, uint32_t cr) {
    if (rt_rect_empty(r)) return;
    rt_cc_fill(hdc, rt_rect(r.l, r.t, r.r, r.t + 1), cr);
    rt_cc_fill(hdc, rt_rect(r.l, r.b - 1, r.r, r.b), cr);
    rt_cc_fill(hdc, rt_rect(r.l, r.t, r.l + 1, r.b), cr);
    rt_cc_fill(hdc, rt_rect(r.r - 1, r.t, r.r, r.b), cr);
}
static void rt_cc_hline(uint64_t hdc, int x0, int x1, int y, uint32_t cr) { rt_cc_fill(hdc, rt_rect(x0, y, x1, y + 1), cr); }
static void rt_cc_vline(uint64_t hdc, int x, int y0, int y1, uint32_t cr) { rt_cc_fill(hdc, rt_rect(x, y0, x + 1, y1), cr); }

/* Text in a rectangle with DrawText flags, in color `cr` on a transparent background. */
static int rt_cc_text(uint64_t hdc, const uint16_t *s, int n, RtRect r, uint32_t fmt, uint32_t cr) {
    if (!s) return 0;
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(hdc);
    if (dc) { dc->st.text_color = cr & 0xFFFFFFu; dc->st.bk_mode = 1; /* TRANSPARENT */ }
    rt_gdi_unlock();
    return rt_gdi_draw_text(hdc, s, n, &r, fmt, 0);
}
/* Width and height of `s` in the DC's font. */
static void rt_cc_text_size(uint64_t hdc, const uint16_t *s, int n, int *cx, int *cy) {
    int32_t w = 0, h = 0;
    if (n < 0) n = (int)rt_wcslen16(s);
    rt_gdi_text_extent(hdc, s ? s : (const uint16_t *)u"", s ? n : 0, &w, &h);
    if (cx) *cx = w;
    if (cy) *cy = h;
}
/* Text height of a font, through a scratch DC. */
static int rt_cc_font_height(uint64_t font) {
    uint64_t hdc = rt_gdi_create_compatible_dc(0);
    if (!hdc) return 16;
    rt_gdi_select(hdc, font);
    int h = 0;
    rt_cc_text_size(hdc, (const uint16_t *)u"Xy", 2, NULL, &h);
    rt_gdi_lock(); rt_dc_free(hdc); rt_gdi_unlock();
    return h > 0 ? h : 16;
}
/* Text width in a font, through a scratch DC. */
static int rt_cc_font_width(uint64_t font, const uint16_t *s, int n) {
    uint64_t hdc = rt_gdi_create_compatible_dc(0);
    if (!hdc) return 0;
    rt_gdi_select(hdc, font);
    int w = 0;
    rt_cc_text_size(hdc, s, n, &w, NULL);
    rt_gdi_lock(); rt_dc_free(hdc); rt_gdi_unlock();
    return w;
}

/* Composite a w x h block of 0xAARRGGBB pixels at logical (x, y): alpha 255 replaces the
   destination, 0 leaves it, values between blend. Honors the DC's mapping, clip and
   backing scale. */
static void rt_cc_blend(uint64_t hdc, int x, int y, const uint32_t *argb, int w, int h) {
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(hdc);
    if (!dc || !dc->surf || w <= 0 || h <= 0) { rt_gdi_unlock(); return; }
    RtBitmap *dib = rt_dc_dib_begin(dc);
    const RtRgn *eff = rt_dc_eff(dc);
    RtSurf *s = dc->surf;
    bool mono = rt_dc_is_mono(dc);
    bool locked = s->hwnd != 0;
    if (locked) pthread_mutex_lock(&s->mu);
    RtRect all = rt_rect(0, 0, 0, 0);
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            uint32_t v = argb[(size_t)j * (size_t)w + (size_t)i];
            uint32_t a = v >> 24;
            if (!a) continue;
            int dx = rt_dc_lx(dc, x + i), dy = rt_dc_ly(dc, y + j);
            RtRect px = rt_dc_dev_to_px(dc, rt_rect(dx, dy, rt_dc_lx(dc, x + i + 1), rt_dc_ly(dc, y + j + 1)));
            for (int k = 0; k < eff->n; k++) {
                RtRect r = rt_rect_isect(px, eff->r[k]);
                if (rt_rect_empty(r)) continue;
                for (int py = r.t; py < r.b; py++) {
                    uint32_t *row = rt_surf_row(s, py);
                    for (int pxx = r.l; pxx < r.r; pxx++) {
                        uint32_t out = v & 0xFFFFFFu;
                        if (a < 255) {
                            uint32_t d = row[pxx];
                            uint32_t rr = (((v >> 16) & 255u) * a + ((d >> 16) & 255u) * (255u - a)) / 255u;
                            uint32_t gg = (((v >> 8) & 255u) * a + ((d >> 8) & 255u) * (255u - a)) / 255u;
                            uint32_t bb = ((v & 255u) * a + (d & 255u) * (255u - a)) / 255u;
                            out = (rr << 16) | (gg << 8) | bb;
                        }
                        if (mono) out = out ? 0xFFFFFFu : 0;
                        row[pxx] = out;
                    }
                }
                all = rt_rect_union(all, r);
            }
        }
    }
    if (!rt_rect_empty(all)) rt_dc_damage(dc, all);
    if (locked) pthread_mutex_unlock(&s->mu);
    rt_dc_dib_end(dib);
    rt_gdi_unlock();
}

/* A classic 3D button face: raised (or sunken when pressed). */
static void rt_cc_button_face(uint64_t hdc, RtRect r, bool pressed) {
    rt_cc_fill_sys(hdc, r, RT_COLOR_BTNFACE);
    RtRect e = r;
    rt_draw_edge(hdc, &e, pressed ? 0xAu /* EDGE_SUNKEN */ : 0x5u /* EDGE_RAISED */, 0xFu /* BF_RECT */);
}
/* A small filled triangle pointing `dir` (0 up, 1 down, 2 left, 3 right) centered in `r`. */
static void rt_cc_arrow(uint64_t hdc, RtRect r, int dir, uint32_t cr) {
    int cx = (r.l + r.r) / 2, cy = (r.t + r.b) / 2;
    int size = RT_MAX(2, RT_MIN(r.r - r.l, r.b - r.t) / 4);
    for (int i = 0; i < size; i++) {
        switch (dir) {
        case 0: rt_cc_hline(hdc, cx - i, cx + i + 1, cy - size / 2 + i, cr); break;
        case 1: rt_cc_hline(hdc, cx - i, cx + i + 1, cy + size / 2 - i, cr); break;
        case 2: rt_cc_vline(hdc, cx - size / 2 + i, cy - i, cy + i + 1, cr); break;
        default: rt_cc_vline(hdc, cx + size / 2 - i, cy - i, cy + i + 1, cr); break;
        }
    }
}

/* Register a built-in comctl32 class. Runs once, inside rt_builtin_classes_init, so it must
   not look classes up (rt_class_find would wait on that same initialization). */
static void rt_cc_register(const uint16_t *name, RtWndProcC fn, RtGuiNativeFn entry, uint32_t style, uint64_t brush) {
    uint64_t proc = rt_builtin_proc_addr(fn, entry);
    rt_class_register(name, 0, style | CS_GLOBALCLASS, proc, true, 0, 0, 0, 0, RT_IDC_ARROW, brush, 0, NULL, 0, true);
}

/* ---- InitCommonControls ---- */
static void rt_cc_register_tree(void);
static void rt_cc_register_bars(void);
static void rt_cc_register_tips(void);
static void rt_cc_register_list(void);
static void rt_cc_register_tool(void);

/* All comctl32 classes. Called with the other built-in classes (rt_builtin_classes_init), so
   they exist before any window is created, as they do in a process that links comctl32. */
static void rt_comctl_register_classes(void) {
    rt_cc_register_tree();
    rt_cc_register_bars();
    rt_cc_register_tips();
    rt_cc_register_list();
    rt_cc_register_tool();
}

static void rt_cc_ensure_classes(void) { pthread_once(&g_builtin_once, rt_builtin_classes_init); }

/* InitMUILanguage(uiLang): the language comctl32 takes its own strings in. They are en-US here,
   whatever is asked for. */
RT_GUI_API(rt_api_init_mui_language) { (void)c; }
RT_GUI_API(rt_api_init_common_controls) { rt_cc_ensure_classes(); GRET(0); }
/* INITCOMMONCONTROLSEX { dwSize = 8, dwICC }. */
RT_GUI_API(rt_api_init_common_controls_ex) {
    const uint8_t *icc = GP(0);
    if (!icc || rt_cc_u32(icc, 0) != 8) { g_last_error = 87; GRET(0); return; }
    rt_cc_ensure_classes();
    GRET(1);
}

/* GetEffectiveClientRect(hwnd, rc, info): the client area minus the visible controls whose
   ids follow nonzero pairs { 1 or 0, id } in `info` after its first pair. */
RT_GUI_API(rt_api_get_effective_client_rect) {
    RtWnd *w = rt_wnd(GA(0));
    if (!w || !GP(1)) { GRET(0); return; }
    RtRect r = rt_cc_client(GA(0));
    const int32_t *info = (const int32_t *)GP(2);
    if (info) {
        for (int i = 2; info[i] || info[i + 1]; i += 2) {
            if (!info[i]) continue;
            RtWnd *ch = NULL;
            uint64_t kids[512];
            int n = rt_wnd_children(GA(0), kids, 512, false);
            for (int k = 0; k < n; k++) { RtWnd *x = rt_wnd(kids[k]); if (x && (int32_t)x->id == info[i + 1]) { ch = x; break; } }
            if (!ch || !(ch->style & WS_VISIBLE)) continue;
            /* subtract the control's rectangle when it spans a whole edge */
            RtRect c = ch->wr;
            if (c.t <= r.t && c.b > r.t && c.l <= r.l && c.r >= r.r) r.t = c.b;
            else if (c.b >= r.b && c.t < r.b && c.l <= r.l && c.r >= r.r) r.b = c.t;
            else if (c.l <= r.l && c.r > r.l && c.t <= r.t && c.b >= r.b) r.l = c.r;
            else if (c.r >= r.r && c.l < r.r && c.t <= r.t && c.b >= r.b) r.r = c.l;
        }
    }
    rt_rect_write(GP(1), r);
    GRET(0);
}

/* ---- window subclassing ----
   SetWindowSubclass keeps a stack of (procedure, id, reference data) per window in the
   "CC32SubclassInfo" property, as comctl32 does, and points the window procedure at one
   native procedure that runs the stack: the newest subclass first, each passing on with
   DefSubclassProc, the window's original procedure last. Messages travel the stack in
   their Unicode form; the original procedure gets them in its own character set. */
typedef struct RtSubEntry {
    uint64_t proc, id, ref;
    bool removed;
    struct RtSubEntry *next; /* the one installed before it */
} RtSubEntry;
typedef struct {
    uint64_t hwnd;
    uint64_t orig_proc;
    bool orig_unicode;
    RtSubEntry *top;
    RtSubEntry *cur;   /* entry whose procedure runs now, so DefSubclassProc knows what is next */
    bool at_orig;      /* the original procedure runs now */
    int running;       /* nesting depth of the stack procedure */
} RtSubInfo;

static const uint16_t k_subclass_prop[] = { 'C','C','3','2','S','u','b','c','l','a','s','s','I','n','f','o',0 };

static RtSubInfo *rt_sub_info(uint64_t hwnd) {
    return (RtSubInfo *)(uintptr_t)rt_prop_get(hwnd, k_subclass_prop, 0, false);
}

RT_BUILTIN_WNDPROC(rt_cc_subclass_wndproc)

static uint64_t rt_sub_addr(void) { return rt_builtin_proc_addr(rt_cc_subclass_wndproc, rt_cc_subclass_wndproc_entry); }

/* Free removed entries once nothing runs. */
static void rt_sub_compact(RtSubInfo *si) {
    if (si->running) return;
    RtSubEntry **pp = &si->top;
    while (*pp) {
        RtSubEntry *e = *pp;
        if (e->removed) { *pp = e->next; free(e); }
        else pp = &e->next;
    }
}
/* Take the stack down when its last entry is gone: the original procedure comes back if the
   window still uses ours. */
static void rt_sub_maybe_uninstall(RtSubInfo *si) {
    rt_sub_compact(si);
    if (si->running || si->top) return;
    RtWnd *w = rt_wnd(si->hwnd);
    if (w && w->proc == rt_sub_addr()) rt_wnd_set_long(si->hwnd, GWL_WNDPROC, si->orig_proc, 8, si->orig_unicode);
    rt_prop_get(si->hwnd, k_subclass_prop, 0, true);
    free(si);
}

/* Run the stack from the first live entry at or below `e`. */
static uint64_t rt_sub_run(RtSubInfo *si, RtSubEntry *e, uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    while (e && e->removed) e = e->next;
    RtSubEntry *saved = si->cur;
    bool saved_orig = si->at_orig;
    uint64_t r;
    if (e) {
        si->cur = e;
        si->at_orig = false;
        uint64_t args[6] = { hwnd, msg, wp, lp, e->id, e->ref };
        r = rt_gui_call_msgproc(e->proc, 6, args, true);
    } else {
        si->at_orig = true;
        r = rt_call_proc_conv(si->orig_proc, si->orig_unicode, hwnd, msg, wp, lp, true);
    }
    si->cur = saved;
    si->at_orig = saved_orig;
    return r;
}

static uint64_t rt_cc_subclass_wndproc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    RtSubInfo *si = rt_sub_info(hwnd);
    if (!si) return rt_def_window_proc(hwnd, msg, wp, lp, true);
    si->running++;
    uint64_t r = rt_sub_run(si, si->top, hwnd, msg, wp, lp);
    si->running--;
    if (msg == WM_NCDESTROY) {
        /* The window is going: every subclass goes with it. */
        for (RtSubEntry *e = si->top; e; e = e->next) e->removed = true;
    }
    rt_sub_maybe_uninstall(si);
    return r;
}

/* SetWindowSubclass for the glue's own controls too: `proc` is a guest address or a native
   entry (RT_CC_SUBCLASSPROC). */
static bool rt_cc_set_subclass(uint64_t hwnd, uint64_t proc, uint64_t id, uint64_t ref) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w || !proc) { g_last_error = w ? 87 : 1400; return false; }
    if (w->tid != (uint32_t)rt_thread_id()) { g_last_error = 5; return false; } /* other threads' windows can't be subclassed */
    RtSubInfo *si = rt_sub_info(hwnd);
    if (!si) {
        si = (RtSubInfo *)rt_gui_xalloc(sizeof(RtSubInfo));
        si->hwnd = hwnd;
        si->orig_proc = w->proc;
        si->orig_unicode = w->unicode;
        if (!rt_prop_set(hwnd, k_subclass_prop, 0, (uint64_t)(uintptr_t)si)) { free(si); return false; }
        rt_wnd_set_long(hwnd, GWL_WNDPROC, rt_sub_addr(), 8, true);
    }
    for (RtSubEntry *e = si->top; e; e = e->next) {
        if (!e->removed && e->proc == proc && e->id == id) { e->ref = ref; return true; }
    }
    RtSubEntry *e = (RtSubEntry *)rt_gui_xalloc(sizeof(RtSubEntry));
    e->proc = proc; e->id = id; e->ref = ref;
    e->next = si->top;
    si->top = e;
    return true;
}
static bool rt_cc_get_subclass(uint64_t hwnd, uint64_t proc, uint64_t id, uint64_t *ref) {
    RtSubInfo *si = rt_wnd(hwnd) ? rt_sub_info(hwnd) : NULL;
    if (si) {
        for (RtSubEntry *e = si->top; e; e = e->next) {
            if (!e->removed && e->proc == proc && e->id == id) { if (ref) *ref = e->ref; return true; }
        }
    }
    if (ref) *ref = 0;
    return false;
}
static bool rt_cc_remove_subclass(uint64_t hwnd, uint64_t proc, uint64_t id) {
    RtSubInfo *si = rt_wnd(hwnd) ? rt_sub_info(hwnd) : NULL;
    if (!si) return false;
    bool found = false;
    for (RtSubEntry *e = si->top; e && !found; e = e->next) {
        if (!e->removed && e->proc == proc && e->id == id) { e->removed = true; found = true; }
    }
    if (found) rt_sub_maybe_uninstall(si);
    return found;
}
/* DefSubclassProc: the next procedure down the stack. */
static uint64_t rt_cc_def_subclass(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    RtSubInfo *si = rt_wnd(hwnd) ? rt_sub_info(hwnd) : NULL;
    /* Not inside a subclass procedure of this window: the default procedure. */
    if (!si || !si->running || si->at_orig) return rt_def_window_proc(hwnd, msg, wp, lp, true);
    return rt_sub_run(si, si->cur ? si->cur->next : NULL, hwnd, msg, wp, lp);
}

/* A subclass procedure written in C: `name` gets a native entry the stack can call. */
#define RT_CC_SUBCLASSPROC(name) \
    static uint64_t name(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp, uint64_t id, uint64_t ref); \
    RT_GUI_API(name##_entry) { GRET(name(GA(0), GU(1), GA(2), GA(3), GA(4), GA(5))); }

RT_GUI_API(rt_api_set_window_subclass) { GRET(rt_cc_set_subclass(GA(0), GA(1), GA(2), GA(3))); }
RT_GUI_API(rt_api_get_window_subclass) {
    uint64_t ref = 0;
    bool ok = rt_cc_get_subclass(GA(0), GA(1), GA(2), &ref);
    if (GP(3)) wr64(GA(3), ref);
    GRET(ok);
}
RT_GUI_API(rt_api_remove_window_subclass) { GRET(rt_cc_remove_subclass(GA(0), GA(1), GA(2))); }
RT_GUI_API(rt_api_def_subclass_proc) { GRET(rt_cc_def_subclass(GA(0), GU(1), GA(2), GA(3))); }

/* A string resource (RT_STRING) as a new UTF-16 string, or NULL. */
static uint16_t *rt_cc_load_string(uint64_t hinst, uint32_t id) {
    uint8_t *data; uint32_t size;
    if (!rt_resource_find(hinst, 6, (uint64_t)(id / 16u + 1u), 0, &data, &size)) return NULL;
    uint32_t off = 0;
    for (uint32_t i = 0; i < 16; i++) {
        if (off + 2 > size) return NULL;
        uint16_t n = rt_cc_u16(data, (int)off);
        off += 2;
        if (i == id % 16u) {
            if (!n || off + 2u * n > size) return NULL; /* an empty string is no string, as LoadString says */
            return rt_gui_wdup((const uint16_t *)(data + off), n);
        }
        off += 2u * n;
    }
    return NULL;
}
/* A text argument that may be a string resource id: copies it as UTF-16 (caller frees). */
static uint16_t *rt_cc_text_arg(uint64_t hinst, uint64_t p, bool wide) {
    if (p && p != RT_TEXTCALLBACK && RT_IS_INTRES(p)) {
        uint16_t *s = rt_cc_load_string(hinst, (uint32_t)p);
        return s ? s : rt_gui_wdup((const uint16_t *)u"", 0);
    }
    return rt_cc_str(p, wide);
}

/* ---- drag lists: MakeDragList, LBItemFromPt, DrawInsert ----
   MakeDragList subclasses a list box. A left press asks the parent with DL_BEGINDRAG
   (sent as the registered DRAGLISTMSGSTRING message, wParam the control id, lParam a
   DRAGLISTINFO { uNotification 0, hWnd 8, ptCursor 16 } in screen coordinates); when the
   parent accepts, mouse moves and a timer report DL_DRAGGING (the answer picks the cursor),
   release reports DL_DROPPED, and a right press or Escape DL_CANCELDRAG, as comctl32 does.
   The press still reaches the list box, so it selects the item. */
#define RT_DL_BEGINDRAG 0x485u
#define RT_DL_DRAGGING 0x486u
#define RT_DL_DROPPED 0x487u
#define RT_DL_CANCELDRAG 0x488u
#define RT_LB_GETTOPINDEX 0x18Eu
#define RT_LB_SETTOPINDEX 0x197u
#define RT_LB_GETITEMRECT 0x198u

typedef struct { bool dragging; uint64_t cursor; } RtDragList;
static uint32_t g_draglist_msg;

static void rt_cc_cursor_pos(int32_t *x, int32_t *y) {
#ifdef __APPLE__
    if (!rt_gui_headless()) {
        NSPoint p = [NSEvent mouseLocation];
        NSRect a = rt_ns_area();
        g_cursor_x = (int32_t)floor(p.x - a.origin.x);
        g_cursor_y = (int32_t)floor((a.origin.y + a.size.height) - p.y);
    }
#endif
    *x = g_cursor_x;
    *y = g_cursor_y;
}
static uint64_t rt_dl_notify(uint64_t lb, uint32_t code) {
    uint8_t dli[24];
    memset(dli, 0, sizeof(dli));
    rt_cc_set32(dli, 0, code);
    rt_cc_set64(dli, 8, lb);
    int32_t x, y;
    rt_cc_cursor_pos(&x, &y);
    rt_cc_set32(dli, 16, (uint32_t)x);
    rt_cc_set32(dli, 20, (uint32_t)y);
    uint64_t parent = rt_cc_parent(lb);
    if (!parent) return 0;
    return rt_msg_send(parent, g_draglist_msg, rt_cc_id(lb), (uint64_t)(uintptr_t)dli, true);
}
static void rt_dl_end(uint64_t lb, RtDragList *d) {
    d->dragging = false;
    rt_timer_kill(lb, 0x7DA0, false);
    if (g_capture == lb) rt_wnd_set_capture(0);
}

RT_CC_SUBCLASSPROC(rt_dl_proc)
static uint64_t rt_dl_proc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp, uint64_t id, uint64_t ref) {
    (void)id;
    RtDragList *d = (RtDragList *)(uintptr_t)ref;
    switch (msg) {
    case WM_LBUTTONDOWN:
        rt_wnd_set_focus(hwnd);
        d->dragging = rt_dl_notify(hwnd, RT_DL_BEGINDRAG) != 0;
        if (d->dragging) {
            rt_wnd_set_capture(hwnd);
            rt_timer_set(hwnd, 0x7DA0, 200, 0, false);
        }
        break; /* the list box still gets the press */
    case WM_KEYDOWN: case WM_RBUTTONDOWN:
        if (d->dragging && (msg == WM_RBUTTONDOWN || wp == RT_VK_ESCAPE)) {
            rt_dl_end(hwnd, d);
            rt_dl_notify(hwnd, RT_DL_CANCELDRAG);
            return 0;
        }
        break;
    case WM_MOUSEMOVE: case WM_TIMER:
        if (msg == WM_TIMER && wp != 0x7DA0) break;
        if (d->dragging) {
            uint64_t cur = rt_dl_notify(hwnd, RT_DL_DRAGGING);
            /* DL_STOPCURSOR 1, DL_COPYCURSOR 2, DL_MOVECURSOR 3
               shortcut: the copy and move cursors are the arrow; ship comctl32's cursors when an app shows them */
            uint64_t hc = cur == 1 ? (0x05000000ULL | 32648u) : RT_IDC_ARROW;
            if (cur && hc != d->cursor) { d->cursor = hc; g_cursor_cur = hc; rt_platform_set_cursor(hc); }
            return 0;
        }
        break;
    case WM_LBUTTONUP:
        if (d->dragging) {
            rt_dl_end(hwnd, d);
            rt_dl_notify(hwnd, RT_DL_DROPPED);
        }
        break;
    case WM_CAPTURECHANGED:
        if (d->dragging && lp != hwnd) { rt_dl_end(hwnd, d); rt_dl_notify(hwnd, RT_DL_CANCELDRAG); }
        break;
    case WM_SETCURSOR:
        if (d->dragging) return 1;
        break;
    case WM_GETDLGCODE:
        return RT_DLGC_WANTALLKEYS; /* so dialogs pass Escape on */
    case WM_NCDESTROY: {
        uint64_t r = rt_cc_def_subclass(hwnd, msg, wp, lp);
        rt_cc_remove_subclass(hwnd, rt_gui_native_addr(rt_dl_proc_entry), 0);
        free(d);
        return r;
    }
    default: break;
    }
    return rt_cc_def_subclass(hwnd, msg, wp, lp);
}

/* MakeDragList(hwndLB) */
RT_GUI_API(rt_api_make_drag_list) {
    uint64_t lb = GA(0);
    if (!rt_wnd(lb)) { g_last_error = 1400; GRET(0); return; }
    if (!g_draglist_msg) {
        static const uint16_t name[] = { 'c','o','m','m','c','t','r','l','_','D','r','a','g','L','i','s','t','M','s','g',0 };
        g_draglist_msg = rt_global_atom_add(name);
    }
    uint64_t proc = rt_gui_native_addr(rt_dl_proc_entry);
    if (rt_cc_get_subclass(lb, proc, 0, NULL)) { GRET(1); return; }
    RtDragList *d = (RtDragList *)rt_gui_xalloc(sizeof(RtDragList));
    if (!rt_cc_set_subclass(lb, proc, 0, (uint64_t)(uintptr_t)d)) { free(d); GRET(0); return; }
    GRET(1);
}

/* LBItemFromPt(hwndLB, pt, bAutoScroll): the item under screen point `pt`, or -1. Outside
   the list, above or below it, it scrolls one item every 200 ms when asked to. */
RT_GUI_API(rt_api_lb_item_from_pt) {
    uint64_t lb = GA(0);
    RtWnd *w = rt_wnd(lb);
    if (!w) { GRETI(-1); return; }
    /* POINT is passed by value in one register: x low, y high */
    int32_t x = (int32_t)(uint32_t)GA(1), y = (int32_t)(uint32_t)(GA(1) >> 32);
    int ox = 0, oy = 0;
    rt_wnd_client_to_screen(w, &ox, &oy);
    x -= ox; y -= oy;
    RtRect cl = rt_cc_client(lb);
    int idx = (int)(int32_t)rt_msg_send(lb, RT_LB_GETTOPINDEX, 0, 0, true);
    if (rt_rect_has(cl, x, y)) {
        for (int guard = 0; guard < 100000; guard++, idx++) {
            uint8_t r[16];
            if ((int32_t)rt_msg_send(lb, RT_LB_GETITEMRECT, (uint64_t)idx, (uint64_t)(uintptr_t)r, true) == -1) { GRETI(-1); return; }
            if (rt_rect_has(rt_rect_read(r), x, y)) { GRETI(idx); return; }
        }
        GRETI(-1);
        return;
    }
    if (!GI(2) || x < cl.l || x >= cl.r) { GRETI(-1); return; }
    static uint32_t last_scroll;
    uint32_t now = rt_msg_now();
    if (now - last_scroll >= 200) {
        last_scroll = now;
        rt_msg_send(lb, RT_LB_SETTOPINDEX, (uint64_t)(int64_t)(y < 0 ? idx - 1 : idx + 1), 0, true);
    }
    GRETI(-1);
}

/* DrawInsert(hwndParent, hwndLB, nItem): the insert arrow left of the list box, pointing at
   the top of item nItem, in the parent's client area; -1 takes it away. comctl32 draws an
   icon there; this draws the same black arrow with GDI. */
static struct { uint64_t parent; RtRect r; bool shown; } g_dl_insert;
RT_GUI_API(rt_api_draw_insert) {
    uint64_t parent = GA(0), lb = GA(1);
    int item = GI(2);
    RtWnd *pw = rt_wnd(parent), *lw = rt_wnd(lb);
    if (!pw || !lw) { GRET(0); return; }
    RtRect r = rt_rect(0, 0, 0, 0);
    bool show = false;
    if (item >= 0) {
        uint8_t ir[16];
        if ((int32_t)rt_msg_send(lb, RT_LB_GETITEMRECT, (uint64_t)item, (uint64_t)(uintptr_t)ir, true) != -1) {
            RtRect it = rt_rect_read(ir);
            /* list box client -> parent client */
            int lx = 0, ly = 0, px = 0, py = 0;
            rt_wnd_client_to_screen(lw, &lx, &ly);
            rt_wnd_client_to_screen(pw, &px, &py);
            int top = it.t + ly - py;
            int left = lx - (lw->cr.l - lw->wr.l) - px; /* the list box's outer left edge */
            r = rt_rect(left - 17, top - 7, left - 17 + 32, top - 7 + 32);
            show = true;
        }
    }
    if (g_dl_insert.shown && (g_dl_insert.parent != parent || !show || memcmp(&g_dl_insert.r, &r, sizeof(r)) != 0)) {
        RtWnd *ow = rt_wnd(g_dl_insert.parent);
        if (ow) { rt_wnd_invalidate(ow, &g_dl_insert.r, true, false); rt_wnd_update_now(g_dl_insert.parent, false); }
        g_dl_insert.shown = false;
    }
    if (show) {
        uint64_t hdc = rt_wnd_get_dc(parent, false, NULL, false);
        if (hdc) {
            uint32_t k = rt_sys_color(RT_COLOR_WINDOWTEXT);
            int tip = r.l + 15, cy = r.t + 7;
            for (int i = 0; i < 6; i++) rt_cc_vline(hdc, tip - i, cy - i, cy + i + 1, k);  /* the head */
            rt_cc_fill(hdc, rt_rect(r.l + 2, cy - 1, tip - 5, cy + 2), k);                   /* the shaft */
            rt_wnd_release_dc(parent, hdc);
        }
        g_dl_insert.parent = parent;
        g_dl_insert.r = r;
        g_dl_insert.shown = true;
    }
    GRET(0);
}

/* ---- icons at a size ----
   LoadIconMetric(hinst, name, LIM_SMALL 0 / LIM_LARGE 1, HICON *) and
   LoadIconWithScaleDown(hinst, name, cx, cy, HICON *) return an HRESULT. */
static uint32_t rt_cc_hresult_from_last_error(void) {
    uint32_t e = g_last_error ? g_last_error : 1813; /* ERROR_RESOURCE_TYPE_NOT_FOUND */
    return 0x80070000u | (e & 0xFFFFu);
}
static uint64_t rt_cc_load_icon_sized(uint64_t hinst, uint64_t name, int cx, int cy, uint64_t out) {
    if (!out) return 0x80070057u; /* E_INVALIDARG */
    wr64(out, 0);
    if (!name) return 0x80070057u;
    uint64_t h;
    if ((!hinst || hinst == g_image_base) && RT_IS_INTRES(name) && name >= 32512 && name <= 32662) h = rt_load_cursor_icon(hinst, name, true, false);
    else {
        uint16_t *w = rt_arg_wstr(name, true);
        h = rt_load_icon_res(hinst, w, w ? 0 : (uint16_t)name, false, cx, cy);
        free(w);
    }
    if (!h) return rt_cc_hresult_from_last_error();
    wr64(out, h);
    return 0;
}
RT_GUI_API(rt_api_load_icon_metric) {
    int s = GI(2) ? 32 : 16;
    GRET(rt_cc_load_icon_sized(GA(0), GA(1), s, s, GA(3)));
}
RT_GUI_API(rt_api_load_icon_with_scale_down) { GRET(rt_cc_load_icon_sized(GA(0), GA(1), GI(2), GI(3), GA(4))); }

/* ---- task dialogs ----
   shortcut: TaskDialog and TaskDialogIndirect fail with E_NOTIMPL (no dialog appears, and
   the button out-parameters are left zero); build them on the dialog manager's
   DialogBoxIndirect once it is merged. */
/* TaskDialog(hwnd, hinst, title, instruction, content, buttons, icon, *pnButton) */
RT_GUI_API(rt_api_task_dialog) {
    if (GA(7)) wr32(GA(7), 0);
    g_last_error = 120;
    GRET(0x80004001u); /* E_NOTIMPL */
}
/* TaskDialogIndirect(config, *pnButton, *pnRadioButton, *pfVerificationFlagChecked) */
RT_GUI_API(rt_api_task_dialog_indirect) {
    if (GA(1)) wr32(GA(1), 0);
    if (GA(2)) wr32(GA(2), 0);
    if (GA(3)) wr32(GA(3), 0);
    g_last_error = 120;
    GRET(0x80004001u); /* E_NOTIMPL */
}

/* ---- property sheet pages ----
   CreatePropertySheetPage copies the PROPSHEETPAGE (dwSize bytes) and calls its callback
   with PSPCB_ADDREF, DestroyPropertySheetPage with PSPCB_RELEASE, as comctl32 does.
   PROPSHEETPAGE: dwSize 0, dwFlags 4, ..., pfnCallback 56.
   shortcut: PropertySheet itself fails (-1) until the dialog manager can host the pages;
   build it on CreateDialogIndirectParam with a tab control once that is merged. */
#define RT_PSP_USECALLBACK 0x80u
typedef struct { uint32_t magic; uint32_t size; uint8_t *copy; } RtPsPage;
static uint64_t rt_cc_create_page(uint64_t ppsp) {
    const uint8_t *p = (const uint8_t *)(uintptr_t)ppsp;
    if (!p) { g_last_error = 87; return 0; }
    uint32_t size = rt_cc_u32(p, 0);
    if (size < 64 || size > 4096) { g_last_error = 87; return 0; }
    RtPsPage *pg = (RtPsPage *)rt_gui_xalloc(sizeof(RtPsPage));
    pg->magic = 0x50535047u;
    pg->size = size;
    pg->copy = (uint8_t *)rt_gui_xalloc(size);
    memcpy(pg->copy, p, size);
    if ((rt_cc_u32(p, 4) & RT_PSP_USECALLBACK) && rt_cc_u64(p, 56)) {
        uint64_t args[3] = { 0, 0 /* PSPCB_ADDREF */, (uint64_t)(uintptr_t)pg->copy };
        rt_gui_call(rt_cc_u64(p, 56), 3, args);
    }
    return (uint64_t)(uintptr_t)pg;
}
RT_GUI_API(rt_api_create_property_sheet_page) { GRET(rt_cc_create_page(GA(0))); }
RT_GUI_API(rt_api_destroy_property_sheet_page) {
    RtPsPage *pg = (RtPsPage *)GP(0);
    if (!pg || pg->magic != 0x50535047u) { g_last_error = 6; GRET(0); return; }
    if ((rt_cc_u32(pg->copy, 4) & RT_PSP_USECALLBACK) && rt_cc_u64(pg->copy, 56)) {
        uint64_t args[3] = { 0, 1 /* PSPCB_RELEASE */, (uint64_t)(uintptr_t)pg->copy };
        rt_gui_call(rt_cc_u64(pg->copy, 56), 3, args);
    }
    pg->magic = 0;
    free(pg->copy);
    free(pg);
    GRET(1);
}
RT_GUI_API(rt_api_property_sheet) {
    g_last_error = 120;
    GRET((uint64_t)-1);
}
