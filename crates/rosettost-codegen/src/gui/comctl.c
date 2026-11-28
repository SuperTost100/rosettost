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

/* All comctl32 classes. Called with the other built-in classes (rt_builtin_classes_init), so
   they exist before any window is created, as they do in a process that links comctl32. */
static void rt_comctl_register_classes(void) {
    rt_cc_register_tree();
}

static void rt_cc_ensure_classes(void) { pthread_once(&g_builtin_once, rt_builtin_classes_init); }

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
        r = rt_gui_call(e->proc, 6, args);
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

/* SetWindowSubclass(hwnd, proc, id, ref) */
RT_GUI_API(rt_api_set_window_subclass) {
    uint64_t hwnd = GA(0), proc = GA(1), id = GA(2), ref = GA(3);
    RtWnd *w = rt_wnd(hwnd);
    if (!w || !proc) { g_last_error = w ? 87 : 1400; GRET(0); return; }
    if (w->tid != (uint32_t)rt_thread_id()) { g_last_error = 5; GRET(0); return; } /* other threads' windows can't be subclassed */
    RtSubInfo *si = rt_sub_info(hwnd);
    if (!si) {
        si = (RtSubInfo *)rt_gui_xalloc(sizeof(RtSubInfo));
        si->hwnd = hwnd;
        si->orig_proc = w->proc;
        si->orig_unicode = w->unicode;
        if (!rt_prop_set(hwnd, k_subclass_prop, 0, (uint64_t)(uintptr_t)si)) { free(si); GRET(0); return; }
        rt_wnd_set_long(hwnd, GWL_WNDPROC, rt_sub_addr(), 8, true);
    }
    for (RtSubEntry *e = si->top; e; e = e->next) {
        if (!e->removed && e->proc == proc && e->id == id) { e->ref = ref; GRET(1); return; }
    }
    RtSubEntry *e = (RtSubEntry *)rt_gui_xalloc(sizeof(RtSubEntry));
    e->proc = proc; e->id = id; e->ref = ref;
    e->next = si->top;
    si->top = e;
    GRET(1);
}
/* GetWindowSubclass(hwnd, proc, id, *ref) */
RT_GUI_API(rt_api_get_window_subclass) {
    RtSubInfo *si = rt_wnd(GA(0)) ? rt_sub_info(GA(0)) : NULL;
    if (si) {
        for (RtSubEntry *e = si->top; e; e = e->next) {
            if (!e->removed && e->proc == GA(1) && e->id == GA(2)) {
                if (GP(3)) wr64(GA(3), e->ref);
                GRET(1);
                return;
            }
        }
    }
    if (GP(3)) wr64(GA(3), 0);
    GRET(0);
}
/* RemoveWindowSubclass(hwnd, proc, id) */
RT_GUI_API(rt_api_remove_window_subclass) {
    RtSubInfo *si = rt_wnd(GA(0)) ? rt_sub_info(GA(0)) : NULL;
    if (!si) { GRET(0); return; }
    bool found = false;
    for (RtSubEntry *e = si->top; e && !found; e = e->next) {
        if (!e->removed && e->proc == GA(1) && e->id == GA(2)) { e->removed = true; found = true; }
    }
    if (found) rt_sub_maybe_uninstall(si);
    GRET(found);
}
/* DefSubclassProc(hwnd, msg, wp, lp): the next procedure down the stack. */
RT_GUI_API(rt_api_def_subclass_proc) {
    uint64_t hwnd = GA(0);
    RtSubInfo *si = rt_wnd(hwnd) ? rt_sub_info(hwnd) : NULL;
    if (!si || !si->running || si->at_orig) {
        /* Not inside a subclass procedure of this window: the default procedure. */
        GRET(rt_def_window_proc(hwnd, GU(1), GA(2), GA(3), true));
        return;
    }
    GRET(rt_sub_run(si, si->cur ? si->cur->next : NULL, hwnd, GU(1), GA(2), GA(3)));
}
