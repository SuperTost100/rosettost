/* ============================ Windows: classes, the window tree, procedures ============================ */

/* ---- messages used by the glue ---- */
#define WM_NULL 0x0000u
#define WM_CREATE 0x0001u
#define WM_DESTROY 0x0002u
#define WM_MOVE 0x0003u
#define WM_SIZE 0x0005u
#define WM_ACTIVATE 0x0006u
#define WM_SETFOCUS 0x0007u
#define WM_KILLFOCUS 0x0008u
#define WM_ENABLE 0x000Au
#define WM_SETREDRAW 0x000Bu
#define WM_SETTEXT 0x000Cu
#define WM_GETTEXT 0x000Du
#define WM_GETTEXTLENGTH 0x000Eu
#define WM_PAINT 0x000Fu
#define WM_CLOSE 0x0010u
#define WM_QUERYENDSESSION 0x0011u
#define WM_QUIT 0x0012u
#define WM_ERASEBKGND 0x0014u
#define WM_SYSCOLORCHANGE 0x0015u
#define WM_SHOWWINDOW 0x0018u
#define WM_SETTINGCHANGE 0x001Au
#define WM_ACTIVATEAPP 0x001Cu
#define WM_CANCELMODE 0x001Fu
#define WM_SETCURSOR 0x0020u
#define WM_MOUSEACTIVATE 0x0021u
#define WM_CHILDACTIVATE 0x0022u
#define WM_GETMINMAXINFO 0x0024u
#define WM_DRAWITEM 0x002Bu
#define WM_MEASUREITEM 0x002Cu
#define WM_DELETEITEM 0x002Du
#define WM_VKEYTOITEM 0x002Eu
#define WM_CHARTOITEM 0x002Fu
#define WM_SETFONT 0x0030u
#define WM_GETFONT 0x0031u
#define WM_COMPAREITEM 0x0039u
#define WM_WINDOWPOSCHANGING 0x0046u
#define WM_WINDOWPOSCHANGED 0x0047u
#define WM_NOTIFY 0x004Eu
#define WM_INPUTLANGCHANGE 0x0051u
#define WM_HELP 0x0053u
#define WM_NOTIFYFORMAT 0x0055u
#define WM_CONTEXTMENU 0x007Bu
#define WM_STYLECHANGING 0x007Cu
#define WM_STYLECHANGED 0x007Du
#define WM_DISPLAYCHANGE 0x007Eu
#define WM_GETICON 0x007Fu
#define WM_SETICON 0x0080u
#define WM_NCCREATE 0x0081u
#define WM_NCDESTROY 0x0082u
#define WM_NCCALCSIZE 0x0083u
#define WM_NCHITTEST 0x0084u
#define WM_NCPAINT 0x0085u
#define WM_NCACTIVATE 0x0086u
#define WM_GETDLGCODE 0x0087u
#define WM_NCMOUSEMOVE 0x00A0u
#define WM_NCLBUTTONDOWN 0x00A1u
#define WM_NCLBUTTONUP 0x00A2u
#define WM_NCLBUTTONDBLCLK 0x00A3u
#define WM_KEYDOWN 0x0100u
#define WM_KEYUP 0x0101u
#define WM_CHAR 0x0102u
#define WM_DEADCHAR 0x0103u
#define WM_SYSKEYDOWN 0x0104u
#define WM_SYSKEYUP 0x0105u
#define WM_SYSCHAR 0x0106u
#define WM_SYSDEADCHAR 0x0107u
#define WM_UNICHAR 0x0109u
#define WM_IME_STARTCOMPOSITION 0x010Du
#define WM_IME_ENDCOMPOSITION 0x010Eu
#define WM_IME_COMPOSITION 0x010Fu
#define WM_INITDIALOG 0x0110u
#define WM_COMMAND 0x0111u
#define WM_SYSCOMMAND 0x0112u
#define WM_TIMER 0x0113u
#define WM_HSCROLL 0x0114u
#define WM_VSCROLL 0x0115u
#define WM_INITMENU 0x0116u
#define WM_INITMENUPOPUP 0x0117u
#define WM_MENUSELECT 0x011Fu
#define WM_MENUCHAR 0x0120u
#define WM_ENTERIDLE 0x0121u
#define WM_UNINITMENUPOPUP 0x0125u
#define WM_CHANGEUISTATE 0x0127u
#define WM_UPDATEUISTATE 0x0128u
#define WM_QUERYUISTATE 0x0129u
#define WM_CTLCOLORMSGBOX 0x0132u
#define WM_CTLCOLOREDIT 0x0133u
#define WM_CTLCOLORLISTBOX 0x0134u
#define WM_CTLCOLORBTN 0x0135u
#define WM_CTLCOLORDLG 0x0136u
#define WM_CTLCOLORSCROLLBAR 0x0137u
#define WM_CTLCOLORSTATIC 0x0138u
#define WM_MOUSEMOVE 0x0200u
#define WM_LBUTTONDOWN 0x0201u
#define WM_LBUTTONUP 0x0202u
#define WM_LBUTTONDBLCLK 0x0203u
#define WM_RBUTTONDOWN 0x0204u
#define WM_RBUTTONUP 0x0205u
#define WM_RBUTTONDBLCLK 0x0206u
#define WM_MBUTTONDOWN 0x0207u
#define WM_MBUTTONUP 0x0208u
#define WM_MBUTTONDBLCLK 0x0209u
#define WM_MOUSEWHEEL 0x020Au
#define WM_XBUTTONDOWN 0x020Bu
#define WM_XBUTTONUP 0x020Cu
#define WM_MOUSEHWHEEL 0x020Eu
#define WM_PARENTNOTIFY 0x0210u
#define WM_ENTERMENULOOP 0x0211u
#define WM_EXITMENULOOP 0x0212u
#define WM_SIZING 0x0214u
#define WM_CAPTURECHANGED 0x0215u
#define WM_MOVING 0x0216u
#define WM_ENTERSIZEMOVE 0x0231u
#define WM_EXITSIZEMOVE 0x0232u
#define WM_DROPFILES 0x0233u
#define WM_IME_SETCONTEXT 0x0281u
#define WM_IME_NOTIFY 0x0282u
#define WM_IME_CHAR 0x0286u
#define WM_MOUSEHOVER 0x02A1u
#define WM_MOUSELEAVE 0x02A3u
#define WM_DPICHANGED 0x02E0u
#define WM_CUT 0x0300u
#define WM_COPY 0x0301u
#define WM_PASTE 0x0302u
#define WM_CLEAR 0x0303u
#define WM_UNDO 0x0304u
#define WM_RENDERFORMAT 0x0305u
#define WM_RENDERALLFORMATS 0x0306u
#define WM_DESTROYCLIPBOARD 0x0307u
#define WM_PRINTCLIENT 0x0318u
#define WM_THEMECHANGED 0x031Au
#define WM_USER 0x0400u
#define WM_APP 0x8000u

/* styles */
#define WS_OVERLAPPED 0x00000000u
#define WS_TABSTOP 0x00010000u
#define WS_GROUP 0x00020000u
#define WS_THICKFRAME 0x00040000u
#define WS_SYSMENU 0x00080000u
#define WS_MINIMIZEBOX 0x00020000u
#define WS_MAXIMIZEBOX 0x00010000u
#define WS_HSCROLL 0x00100000u
#define WS_VSCROLL 0x00200000u
#define WS_DLGFRAME 0x00400000u
#define WS_BORDER 0x00800000u
#define WS_CAPTION 0x00C00000u
#define WS_MAXIMIZE 0x01000000u
#define WS_CLIPCHILDREN 0x02000000u
#define WS_CLIPSIBLINGS 0x04000000u
#define WS_DISABLED 0x08000000u
#define WS_VISIBLE 0x10000000u
#define WS_MINIMIZE 0x20000000u
#define WS_CHILD 0x40000000u
#define WS_POPUP 0x80000000u
#define WS_EX_DLGMODALFRAME 0x00000001u
#define WS_EX_NOPARENTNOTIFY 0x00000004u
#define WS_EX_TOPMOST 0x00000008u
#define WS_EX_ACCEPTFILES 0x00000010u
#define WS_EX_TRANSPARENT 0x00000020u
#define WS_EX_MDICHILD 0x00000040u
#define WS_EX_TOOLWINDOW 0x00000080u
#define WS_EX_WINDOWEDGE 0x00000100u
#define WS_EX_CLIENTEDGE 0x00000200u
#define WS_EX_CONTEXTHELP 0x00000400u
#define WS_EX_STATICEDGE 0x00020000u
#define WS_EX_APPWINDOW 0x00040000u
#define WS_EX_LAYERED 0x00080000u
#define WS_EX_CONTROLPARENT 0x00010000u
#define WS_EX_NOACTIVATE 0x08000000u
#define CS_VREDRAW 0x0001u
#define CS_HREDRAW 0x0002u
#define CS_DBLCLKS 0x0008u
#define CS_OWNDC 0x0020u
#define CS_CLASSDC 0x0040u
#define CS_PARENTDC 0x0080u
#define CS_NOCLOSE 0x0200u
#define CS_SAVEBITS 0x0800u
#define CS_GLOBALCLASS 0x4000u
#define CS_DROPSHADOW 0x00020000u

#define RT_CW_USEDEFAULT ((int32_t)0x80000000)

/* ---- builtin window procedures ----
   A builtin procedure is a C function. Its guest-visible address is a native entry point, so
   guests can subclass a builtin control and call the original through CallWindowProc or
   directly. */
typedef uint64_t (*RtWndProcC)(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp);
#define RT_MAX_BUILTIN_PROCS 64
static struct { uint64_t addr; RtWndProcC fn; } g_builtin_procs[RT_MAX_BUILTIN_PROCS];
static int g_nbuiltin_procs = 0;

#define RT_BUILTIN_WNDPROC(cname) \
    static uint64_t cname(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp); \
    RT_GUI_API(cname##_entry) { GRET(cname(GA(0), GU(1), GA(2), GA(3))); }

static uint64_t rt_builtin_proc_addr(RtWndProcC fn, RtGuiNativeFn entry) {
    for (int i = 0; i < g_nbuiltin_procs; i++) if (g_builtin_procs[i].fn == fn) return g_builtin_procs[i].addr;
    uint64_t a = rt_gui_native_addr(entry);
    if (g_nbuiltin_procs < RT_MAX_BUILTIN_PROCS) { g_builtin_procs[g_nbuiltin_procs].addr = a; g_builtin_procs[g_nbuiltin_procs].fn = fn; g_nbuiltin_procs++; }
    return a;
}
static RtWndProcC rt_builtin_proc_fn(uint64_t addr) {
    for (int i = 0; i < g_nbuiltin_procs; i++) if (g_builtin_procs[i].addr == addr) return g_builtin_procs[i].fn;
    return NULL;
}

/* ---- classes ---- */
#define RT_CLASS_NAME_MAX 256 /* WNDCLASS: lpszClassName is at most 256 characters */
typedef struct {
    bool used;
    uint16_t atom;
    uint16_t name[RT_CLASS_NAME_MAX + 1];
    uint32_t style;
    uint64_t proc;
    bool unicode;
    int cls_extra, wnd_extra;
    uint64_t hinst, icon, cursor, brush, icon_sm;
    uint64_t menu_name;     /* integer id or a pointer to our copy */
    uint16_t *menu_name_w;
    uint8_t *extra;
    bool builtin;
    bool global;
} RtClass;

#define RT_MAX_CLASSES 256
static RtClass g_classes[RT_MAX_CLASSES];
static uint16_t g_next_atom = 0xC000;

/* Guards the window and class tables. Recursive. Never held while calling a window procedure
   or waiting for another thread. */
static pthread_mutex_t g_wnd_mu;
static pthread_once_t g_wnd_once = PTHREAD_ONCE_INIT;
static void rt_wnd_mu_init(void) {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&g_wnd_mu, &a);
    pthread_mutexattr_destroy(&a);
}
static void rt_wnd_lock(void) { pthread_once(&g_wnd_once, rt_wnd_mu_init); pthread_mutex_lock(&g_wnd_mu); }
static void rt_wnd_unlock(void) { pthread_mutex_unlock(&g_wnd_mu); }

static void rt_builtin_classes_init(void); /* controls.c */
static pthread_once_t g_builtin_once = PTHREAD_ONCE_INIT;
/* Registers the built-in classes once. The registration takes the window lock, so callers that
   hold the lock call this before taking it: another thread may be running the registration
   and waiting for that lock. */
static void rt_builtin_classes_ready(void) { pthread_once(&g_builtin_once, rt_builtin_classes_init); }

/* Find a class by name (UTF-16) or atom; `hinst` 0 matches any instance. */
static RtClass *rt_class_find(const uint16_t *name, uint16_t atom, uint64_t hinst) {
    rt_builtin_classes_ready();
    RtClass *any = NULL;
    for (int i = 0; i < RT_MAX_CLASSES; i++) {
        RtClass *k = &g_classes[i];
        if (!k->used) continue;
        if (atom ? k->atom != atom : rt_wcsicmp16(k->name, name) != 0) continue;
        if (!hinst || k->hinst == hinst || k->builtin || k->global) return k;
        any = k;
    }
    (void)any;
    /* Windows finds an application's local class for any of its modules' instances. */
    return any;
}

/* RegisterClassEx with a WNDCLASSEX already in our form. Returns the atom. */
static uint16_t rt_class_register(const uint16_t *name, uint16_t int_atom, uint32_t style, uint64_t proc, bool unicode,
                                  int cls_extra, int wnd_extra, uint64_t hinst, uint64_t icon, uint64_t cursor, uint64_t brush,
                                  uint64_t menu_name, const uint16_t *menu_name_w, uint64_t icon_sm, bool builtin) {
    if (!int_atom && rt_wcslen16(name) > RT_CLASS_NAME_MAX) { g_last_error = 87; return 0; } /* ERROR_INVALID_PARAMETER */
    rt_wnd_lock();
    for (int i = 0; i < RT_MAX_CLASSES; i++) {
        RtClass *k = &g_classes[i];
        if (k->used && !k->builtin && (int_atom ? k->atom == int_atom : rt_wcsicmp16(k->name, name) == 0) && k->hinst == hinst) {
            rt_wnd_unlock();
            g_last_error = 1410; /* ERROR_CLASS_ALREADY_EXISTS */
            return 0;
        }
    }
    for (int i = 0; i < RT_MAX_CLASSES; i++) {
        RtClass *k = &g_classes[i];
        if (k->used) continue;
        memset(k, 0, sizeof(*k));
        k->used = true;
        if (int_atom) k->atom = int_atom;
        else {
            memcpy(k->name, name, rt_wcslen16(name) * 2);
            k->atom = g_next_atom++;
        }
        k->style = style; k->proc = proc; k->unicode = unicode;
        k->cls_extra = cls_extra < 0 ? 0 : cls_extra; k->wnd_extra = wnd_extra < 0 ? 0 : wnd_extra;
        k->hinst = hinst; k->icon = icon; k->cursor = cursor; k->brush = brush; k->icon_sm = icon_sm;
        k->menu_name = menu_name;
        k->menu_name_w = menu_name_w ? rt_gui_wdup(menu_name_w, -1) : NULL;
        if (k->menu_name_w) k->menu_name = (uint64_t)(uintptr_t)k->menu_name_w;
        k->extra = k->cls_extra ? (uint8_t *)rt_gui_xalloc((size_t)k->cls_extra) : NULL;
        k->builtin = builtin;
        k->global = (style & CS_GLOBALCLASS) != 0;
        uint16_t a = k->atom;
        rt_wnd_unlock();
        return a;
    }
    rt_wnd_unlock();
    g_last_error = 8;
    return 0;
}

/* ---- windows ---- */
typedef struct RtProp { uint16_t *name; uint16_t atom; uint64_t data; struct RtProp *next; } RtProp;

typedef struct {
    int min, max, page, pos, track;
    bool shown, disabled;
    uint32_t arrows_disabled; /* ESB_DISABLE_* */
} RtScroll;

typedef struct RtWnd {
    bool used;
    uint16_t gen;
    uint64_t hwnd;
    int cls;
    uint64_t proc;
    bool unicode;
    uint64_t parent, owner;
    int first_child, next_sibling, prev_sibling; /* z-order, first is the top */
    uint32_t style, exstyle;
    uint64_t id;            /* child id, or the menu of a top-level window */
    uint64_t hinst;
    uint64_t userdata;
    uint8_t *extra;
    int nextra;
    RtRect wr;              /* window rectangle: parent client coordinates, screen for top-level */
    RtRect cr;              /* client rectangle in the same coordinates */
    uint16_t *text;
    uint32_t tid;
    RtRgn upd;              /* update region, client coordinates */
    bool upd_erase, upd_frame, internal_paint;
    bool need_size;         /* overlapped window not shown yet: WM_SIZE and WM_MOVE still owed */
    RtProp *props;
    bool created, destroying, in_destroy;
    RtScroll sb[2];         /* SB_HORZ, SB_VERT of the non-client scroll bars */
    void *ctl;              /* builtin control state */
    void (*ctl_free)(void *);
    uint64_t font;          /* WM_SETFONT on builtin controls */
    uint64_t icon_big, icon_small;
    uint64_t context_help;
    int show_cmd;
    bool minimized, maximized;
    bool nc_active;         /* WM_NCACTIVATE's default: a child's title bar is drawn active */
    bool message_only;      /* created with HWND_MESSAGE: never shown, not a top-level window */
    RtRect normal_rect;
    bool redraw_off;        /* WM_SETREDRAW FALSE */
    /* dialogs */
    bool is_dialog;
    uint64_t dlg_result;
    bool dlg_ended;
    uint64_t dlg_def_id;
    /* top-level windows */
    RtSurf *surf;
    int caption_h;          /* height of the title bar, outside the surface */
    uint64_t hmenu;
#ifdef __APPLE__
    void *ns_window, *ns_view, *ns_delegate;
#endif
    uint32_t ui_state;      /* UISF_HIDEFOCUS 1, UISF_HIDEACCEL 2 */
    uint64_t capture_tag;
    bool dark_allowed;      /* AllowDarkModeForWindow */
} RtWnd;

#define RT_HWND_BASE 0x01000000ULL
#define RT_MAX_WINDOWS 8192
static RtWnd *g_wnds; /* RT_MAX_WINDOWS slots */
static int g_first_top = -1; /* z-order of top-level windows */
static const uint64_t g_desktop_hwnd = 0x00010010ULL; /* GetDesktopWindow: a handle no real window has */

static void rt_wnd_tables_init(void) {
    if (!g_wnds) g_wnds = (RtWnd *)rt_gui_xalloc(sizeof(RtWnd) * RT_MAX_WINDOWS);
}
static inline int rt_hwnd_idx(uint64_t h) {
    if ((h & ~0xFFFFFFULL) != RT_HWND_BASE) return -1;
    int idx = (int)(h & 0xFFFFu);
    return idx < RT_MAX_WINDOWS ? idx : -1;
}
/* The window for `h`, or NULL. Caller may hold the window lock; works without it for reads
   of stable fields. */
static RtWnd *rt_wnd(uint64_t h) {
    if (!g_wnds) return NULL;
    int i = rt_hwnd_idx(h);
    if (i < 0) return NULL;
    RtWnd *w = &g_wnds[i];
    if (!w->used || w->hwnd != h) return NULL;
    return w;
}
static RtWnd *rt_wnd_at(int i) { return (i >= 0 && i < RT_MAX_WINDOWS && g_wnds[i].used) ? &g_wnds[i] : NULL; }
static int rt_wnd_index(const RtWnd *w) { return (int)(w - g_wnds); }

static bool rt_wnd_is_child(const RtWnd *w) { return (w->style & WS_CHILD) != 0 && w->parent; }

/* Unlink `w` from its sibling list. Caller holds the lock. */
static void rt_wnd_unlink(RtWnd *w) {
    int i = rt_wnd_index(w);
    RtWnd *p = rt_wnd(w->parent);
    int *head = (p && rt_wnd_is_child(w)) ? &p->first_child : &g_first_top;
    if (w->prev_sibling >= 0) g_wnds[w->prev_sibling].next_sibling = w->next_sibling;
    else if (*head == i) *head = w->next_sibling;
    if (w->next_sibling >= 0) g_wnds[w->next_sibling].prev_sibling = w->prev_sibling;
    w->prev_sibling = w->next_sibling = -1;
}
/* Whether `w` is in its sibling list. Caller holds the lock. */
static bool rt_wnd_linked(RtWnd *w) {
    RtWnd *p = rt_wnd(w->parent);
    int *head = (p && rt_wnd_is_child(w)) ? &p->first_child : &g_first_top;
    return w->prev_sibling >= 0 || *head == rt_wnd_index(w);
}
/* Insert `w` after sibling `after` (-1: at the top; -2: at the bottom), taking it out of the
   list first when it is in it already. */
static void rt_wnd_link(RtWnd *w, int after) {
    if (rt_wnd_linked(w)) rt_wnd_unlink(w);
    int i = rt_wnd_index(w);
    RtWnd *p = rt_wnd(w->parent);
    int *head = (p && rt_wnd_is_child(w)) ? &p->first_child : &g_first_top;
    if (after == -1 || *head < 0) {
        w->prev_sibling = -1;
        w->next_sibling = *head;
        if (*head >= 0) g_wnds[*head].prev_sibling = i;
        *head = i;
        return;
    }
    if (after == -2) {
        int last = *head;
        while (g_wnds[last].next_sibling >= 0) last = g_wnds[last].next_sibling;
        after = last;
    }
    RtWnd *a = &g_wnds[after];
    w->prev_sibling = after;
    w->next_sibling = a->next_sibling;
    if (a->next_sibling >= 0) g_wnds[a->next_sibling].prev_sibling = i;
    a->next_sibling = i;
}

/* The top-level window that contains `w` (itself for a top-level window). */
static RtWnd *rt_wnd_top(RtWnd *w) {
    int guard = 0;
    while (w && rt_wnd_is_child(w) && guard++ < 64) {
        RtWnd *p = rt_wnd(w->parent);
        if (!p) break;
        w = p;
    }
    return w;
}

/* Offset of `w`'s client origin from its top-level window's surface origin (the top-left of
   the area below the title bar), in logical pixels. */
static void rt_wnd_client_origin_in_top(RtWnd *w, int *ox, int *oy) {
    int x = 0, y = 0, guard = 0;
    RtWnd *c = w;
    while (c && rt_wnd_is_child(c) && guard++ < 64) {
        x += c->cr.l; y += c->cr.t;        /* c's client origin in its parent's client area */
        c = rt_wnd(c->parent);
    }
    if (c) { x += c->cr.l - c->wr.l; y += c->cr.t - (c->wr.t + c->caption_h); }
    *ox = x; *oy = y;
}
/* Same for the window rectangle's top-left. */
static void rt_wnd_window_origin_in_top(RtWnd *w, int *ox, int *oy) {
    int cx, cy;
    rt_wnd_client_origin_in_top(w, &cx, &cy);
    *ox = cx - (w->cr.l - w->wr.l);
    *oy = cy - (w->cr.t - w->wr.t);
}

/* Screen position of `w`'s client origin. */
static void rt_wnd_client_to_screen(RtWnd *w, int *x, int *y) {
    int sx = 0, sy = 0, guard = 0;
    RtWnd *c = w;
    sx = c->cr.l; sy = c->cr.t;
    while (c && rt_wnd_is_child(c) && guard++ < 64) {
        RtWnd *p = rt_wnd(c->parent);
        if (!p) break;
        sx += p->cr.l; sy += p->cr.t;
        c = p;
    }
    *x += sx; *y += sy;
}

/* Whether `w` and all its parents are visible. */
static bool rt_wnd_visible(RtWnd *w) {
    int guard = 0;
    while (w && guard++ < 64) {
        if (!(w->style & WS_VISIBLE)) return false;
        if (!rt_wnd_is_child(w)) return !w->minimized;
        w = rt_wnd(w->parent);
    }
    return w != NULL;
}

/* Whether `a` is `b` or a descendant of `b`. */
static bool rt_wnd_is_descendant(uint64_t a, uint64_t b) {
    RtWnd *w = rt_wnd(a);
    int guard = 0;
    while (w && guard++ < 64) {
        if (w->hwnd == b) return true;
        if (!rt_wnd_is_child(w)) return false;
        w = rt_wnd(w->parent);
    }
    return false;
}

/* ---- window procedure calls ----
   Messages are sent in their Unicode form or their ANSI form; when the receiving procedure
   uses the other, the text in the message is converted (the ANSI code page is UTF-8). */
static uint64_t rt_wnd_begin_paint(uint64_t hwnd, uint8_t *ps); /* msg.c */
static void rt_wnd_end_paint(uint64_t hwnd, const uint8_t *ps);

static uint64_t rt_def_window_proc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp, bool unicode);

static bool rt_msg_has_text_lp(RtWnd *w, uint32_t msg);
/* `unicode`: the character set of the text in the message, which is the procedure's. */
static uint64_t rt_call_proc_raw(uint64_t proc, uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp, bool unicode) {
    RtWndProcC fn = rt_builtin_proc_fn(proc);
    if (fn) return fn(hwnd, msg, wp, lp);
    uint64_t args[4] = { hwnd, (uint64_t)msg, wp, lp };
    return rt_gui_call_msgproc(proc, 4, args, unicode);
}

/* Hook for WH_CALLWNDPROC / WH_CALLWNDPROCRET (msg.c). */
static void rt_hook_callwndproc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp, bool unicode);
static void rt_hook_callwndprocret(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp, uint64_t res, bool unicode);

/* Whether `msg` reads the text of a built-in list box or combo box that keeps strings. */
static bool rt_wnd_string_list(RtWnd *w, uint32_t msg) {
    if (!w) return false;
    const RtClass *k = &g_classes[w->cls];
    if (!k->builtin) return false;
    if (msg == 0x0189 || msg == 0x018A) {
        if (rt_wcsicmp16(k->name, (const uint16_t *)u"ListBox") && rt_wcsicmp16(k->name, (const uint16_t *)u"ComboLBox")) return false;
        return !((w->style & 0x30u) && !(w->style & 0x40u)); /* LBS_OWNERDRAW* without LBS_HASSTRINGS: item data */
    }
    if (rt_wcsicmp16(k->name, (const uint16_t *)u"ComboBox")) return false;
    return !((w->style & 0x30u) && !(w->style & 0x200u)); /* CBS_OWNERDRAW* without CBS_HASSTRINGS */
}

/* Call procedure `proc` (whose character set is `proc_unicode`) with a message in the
   `msg_unicode` form. */
static uint64_t rt_call_proc_conv(uint64_t proc, bool proc_unicode, uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp, bool msg_unicode) {
    if (!proc) return 0;
    if (proc_unicode == msg_unicode) return rt_call_proc_raw(proc, hwnd, msg, wp, lp, proc_unicode);
    RtWnd *w = rt_wnd(hwnd);
    switch (msg) {
    case WM_CHAR: case WM_DEADCHAR: case WM_SYSCHAR: case WM_SYSDEADCHAR: case WM_IME_CHAR: {
        if (msg_unicode) {
            /* UTF-16 unit -> UTF-8 bytes, one message per byte. Surrogate halves are passed
               through as they are. */
            uint16_t u = (uint16_t)wp;
            if (u < 0x80) return rt_call_proc_raw(proc, hwnd, msg, u, lp, proc_unicode);
            if (u >= 0xD800 && u < 0xE000) return rt_call_proc_raw(proc, hwnd, msg, '?', lp, proc_unicode);
            char b[4]; uint16_t one[2] = { u, 0 };
            size_t n = 0; rt_utf16_to_utf8_n(one, 1, b, sizeof(b), &n);
            uint64_t r = 0;
            for (size_t i = 0; i < n; i++) r = rt_call_proc_raw(proc, hwnd, msg, (uint8_t)b[i], lp, proc_unicode);
            return r;
        }
        /* ANSI byte -> UTF-16: lead bytes of UTF-8 sequences are collected per window. */
        static _Thread_local uint8_t pend[4]; static _Thread_local int npend = 0, need = 0;
        uint8_t ch = (uint8_t)wp;
        if (ch < 0x80) { npend = 0; return rt_call_proc_raw(proc, hwnd, msg, ch, lp, proc_unicode); }
        if ((ch & 0xC0) == 0xC0) { pend[0] = ch; npend = 1; need = (ch & 0xF0) == 0xF0 ? 4 : (ch & 0xE0) == 0xE0 ? 3 : 2; return 0; }
        if (npend > 0 && npend < 4) {
            pend[npend++] = ch;
            if (npend == need) {
                uint16_t u[3]; size_t n = rt_utf8_to_utf16_n((const char *)pend, need, u, 2);
                npend = 0;
                uint64_t r = 0;
                for (size_t i = 0; i < n && i < 2; i++) r = rt_call_proc_raw(proc, hwnd, msg, u[i], lp, proc_unicode);
                return r;
            }
        }
        return 0;
    }
    case WM_SETTEXT: case WM_SETTINGCHANGE: {
        if (!lp) return rt_call_proc_raw(proc, hwnd, msg, wp, lp, proc_unicode);
        if (msg_unicode) {
            char *a = rt_gui_w2a((const uint16_t *)(uintptr_t)lp, -1);
            uint64_t r = rt_call_proc_raw(proc, hwnd, msg, wp, (uint64_t)(uintptr_t)a, proc_unicode);
            free(a);
            return r;
        }
        uint16_t *u = rt_gui_a2w((const char *)(uintptr_t)lp, -1);
        uint64_t r = rt_call_proc_raw(proc, hwnd, msg, wp, (uint64_t)(uintptr_t)u, proc_unicode);
        free(u);
        return r;
    }
    case WM_GETTEXT: {
        int cap = (int)wp;
        if (cap <= 0 || !lp) return rt_call_proc_raw(proc, hwnd, msg, wp, lp, proc_unicode);
        if (msg_unicode) {
            /* the receiver writes ANSI, the caller wants UTF-16 */
            char *tmp = (char *)rt_gui_xalloc((size_t)cap * 3 + 4);
            rt_call_proc_raw(proc, hwnd, msg, (uint64_t)cap * 3 + 3, (uint64_t)(uintptr_t)tmp, proc_unicode);
            uint16_t *u = rt_gui_a2w(tmp, -1);
            int n = rt_gui_copy_w((uint16_t *)(uintptr_t)lp, cap, u);
            free(u); free(tmp);
            return (uint64_t)n;
        }
        uint16_t *tmp = (uint16_t *)rt_gui_xalloc((size_t)cap * 2 + 2);
        rt_call_proc_raw(proc, hwnd, msg, (uint64_t)cap, (uint64_t)(uintptr_t)tmp, proc_unicode);
        int n = rt_gui_copy_a((char *)(uintptr_t)lp, cap, tmp);
        free(tmp);
        return (uint64_t)n;
    }
    case 0x0189: case 0x018A: case 0x0148: case 0x0149: { /* LB_GETTEXT, LB_GETTEXTLEN, CB_GETLBTEXT, CB_GETLBTEXTLEN */
        if (msg_unicode || !proc_unicode || !rt_wnd_string_list(w, msg)) break;
        /* an ANSI caller of a UTF-16 list: the text comes back as UTF-8, its length in bytes */
        bool lb = msg == 0x0189 || msg == 0x018A;
        uint32_t lenmsg = lb ? 0x018Au : 0x0149u, getmsg = lb ? 0x0189u : 0x0148u;
        int64_t n = (int64_t)rt_call_proc_raw(proc, hwnd, lenmsg, wp, 0, proc_unicode);
        if (n < 0) return (uint64_t)n; /* LB_ERR / CB_ERR */
        uint16_t *tmp = (uint16_t *)rt_gui_xalloc(((size_t)n + 1) * 2);
        int64_t got = (int64_t)rt_call_proc_raw(proc, hwnd, getmsg, wp, (uint64_t)(uintptr_t)tmp, proc_unicode);
        if (got < 0) { free(tmp); return (uint64_t)got; }
        tmp[RT_MIN(got, n)] = 0;
        char *a = rt_gui_w2a(tmp, -1);
        size_t an = strlen(a);
        if (msg == getmsg && lp) memcpy((void *)(uintptr_t)lp, a, an + 1);
        free(a); free(tmp);
        return (uint64_t)an;
    }
    case WM_GETTEXTLENGTH: {
        uint64_t n = rt_call_proc_raw(proc, hwnd, msg, wp, lp, proc_unicode);
        /* lengths may differ between the two forms; Windows allows overestimates here */
        return msg_unicode ? n : n * 3;
    }
    case 0x0220u: { /* WM_MDICREATE: MDICREATESTRUCT szClass at 0, szTitle at 8 */
        if (!lp) return rt_call_proc_raw(proc, hwnd, msg, wp, lp, proc_unicode);
        uint8_t mc[56];
        memcpy(mc, (const void *)(uintptr_t)lp, 56);
        void *conv[2] = { NULL, NULL };
        for (int i = 0; i < 2; i++) {
            uint64_t v; memcpy(&v, mc + 8 * i, 8);
            if (!v || RT_IS_INTRES(v)) continue;
            conv[i] = msg_unicode ? (void *)rt_gui_w2a((const uint16_t *)(uintptr_t)v, -1) : (void *)rt_gui_a2w((const char *)(uintptr_t)v, -1);
            v = (uint64_t)(uintptr_t)conv[i]; memcpy(mc + 8 * i, &v, 8);
        }
        uint64_t r = rt_call_proc_raw(proc, hwnd, msg, wp, (uint64_t)(uintptr_t)mc, proc_unicode);
        free(conv[0]); free(conv[1]);
        return r;
    }
    case WM_NCCREATE: case WM_CREATE: {
        /* CREATESTRUCT: lpszName at 56, lpszClass at 64 */
        if (!lp) return rt_call_proc_raw(proc, hwnd, msg, wp, lp, proc_unicode);
        uint8_t cs[80];
        memcpy(cs, (const void *)(uintptr_t)lp, 80);
        uint64_t name, cls;
        memcpy(&name, cs + 56, 8); memcpy(&cls, cs + 64, 8);
        void *n2 = NULL, *c2 = NULL;
        if (name && !RT_IS_INTRES(name)) n2 = msg_unicode ? (void *)rt_gui_w2a((const uint16_t *)(uintptr_t)name, -1) : (void *)rt_gui_a2w((const char *)(uintptr_t)name, -1);
        if (cls && !RT_IS_INTRES(cls)) c2 = msg_unicode ? (void *)rt_gui_w2a((const uint16_t *)(uintptr_t)cls, -1) : (void *)rt_gui_a2w((const char *)(uintptr_t)cls, -1);
        uint64_t nn = n2 ? (uint64_t)(uintptr_t)n2 : name, cc = c2 ? (uint64_t)(uintptr_t)c2 : cls;
        memcpy(cs + 56, &nn, 8); memcpy(cs + 64, &cc, 8);
        uint64_t r = rt_call_proc_raw(proc, hwnd, msg, wp, (uint64_t)(uintptr_t)cs, proc_unicode);
        /* The procedure may change the CREATESTRUCT (its style fields); copy those back. */
        memcpy((void *)(uintptr_t)lp, cs, 56);
        free(n2); free(c2);
        return r;
    }
    default:
        break;
    }
    if (w && rt_msg_has_text_lp(w, msg) && lp) {
        if (msg_unicode) {
            char *a = rt_gui_w2a((const uint16_t *)(uintptr_t)lp, -1);
            uint64_t r = rt_call_proc_raw(proc, hwnd, msg, wp, (uint64_t)(uintptr_t)a, proc_unicode);
            free(a);
            return r;
        }
        uint16_t *u = rt_gui_a2w((const char *)(uintptr_t)lp, -1);
        uint64_t r = rt_call_proc_raw(proc, hwnd, msg, wp, (uint64_t)(uintptr_t)u, proc_unicode);
        free(u);
        return r;
    }
    return rt_call_proc_raw(proc, hwnd, msg, wp, lp, proc_unicode);
}

/* Messages to builtin controls whose lParam is a string in the sender's character set. */
static bool rt_ctl_string_msg(RtWnd *w, uint32_t msg); /* controls.c */
static bool rt_msg_has_text_lp(RtWnd *w, uint32_t msg) { return rt_ctl_string_msg(w, msg); }

/* Deliver a message to the window's procedure on this thread. */
/* Messages the glue sends itself, from AppKit's main thread to the thread that owns a
   window. They never reach the window procedure or hooks. */
#define RT_WM_PRIVATE_FIRST 0x7FFE0000u
#define RT_WM_PRIVATE_LAST 0x7FFEFFFFu
static bool rt_platform_private_msg(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp); /* cocoa.c */
#define RT_WM_SHOW_ASYNC 0x7FFE0011u /* ShowWindowAsync for another thread's window: wp is the command */
static bool rt_wnd_show(RtWnd *w, int cmd);
static void rt_wnd_update_now(uint64_t hwnd, bool children); /* msg.c */

static uint64_t rt_wnd_deliver(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp, bool msg_unicode) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) return 0;
    if (msg == 0x7FFE0010u) { rt_wnd_update_now(hwnd, wp != 0); return 0; } /* RT_WM_UPDATE_NOW (msg.c) */
    if (msg == RT_WM_SHOW_ASYNC) return rt_wnd_show(w, (int)wp);
    if (msg >= RT_WM_PRIVATE_FIRST && msg <= RT_WM_PRIVATE_LAST) return rt_platform_private_msg(hwnd, msg, wp, lp);
    uint64_t proc = w->proc;
    bool pu = w->unicode;
    rt_hook_callwndproc(hwnd, msg, wp, lp, msg_unicode);
    uint64_t r;
    if (!proc) r = rt_def_window_proc(hwnd, msg, wp, lp, msg_unicode);
    else r = rt_call_proc_conv(proc, pu, hwnd, msg, wp, lp, msg_unicode);
    rt_hook_callwndprocret(hwnd, msg, wp, lp, r, msg_unicode);
    return r;
}

/* ---- creation ---- */
static void rt_wnd_free_slot(RtWnd *w) {
    for (RtProp *p = w->props; p;) { RtProp *n = p->next; free(p->name); free(p); p = n; }
    if (w->ctl && w->ctl_free) w->ctl_free(w->ctl);
    free(w->text);
    free(w->extra);
    rt_rgn_free(&w->upd);
    w->used = false;
}


static uint64_t rt_msg_send(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp, bool unicode); /* msg.c */
static void rt_wnd_invalidate(RtWnd *w, const RtRect *rc, bool erase, bool children);
static void rt_wnd_update_vis_all(void);
static void rt_wnd_set_pos(RtWnd *w, uint64_t after, int x, int y, int cx, int cy, uint32_t flags);
static bool rt_wnd_show(RtWnd *w, int cmd);
static void rt_wnd_ncalc(RtWnd *w);
static uint64_t rt_hook_cbt(int code, uint64_t wp, uint64_t lp);
static void rt_input_window_gone(uint64_t hwnd);  /* msg.c */
static uint64_t rt_wnd_destroy(uint64_t hwnd);
static void rt_platform_create(RtWnd *w);        /* cocoa.c */
static void rt_platform_destroy(RtWnd *w);
static void rt_platform_show(RtWnd *w, bool show, bool activate);
static void rt_platform_set_frame(RtWnd *w);
static void rt_platform_set_title(RtWnd *w);
static void rt_platform_set_menu(RtWnd *w);
static void rt_timers_window_gone(uint64_t hwnd); /* msg.c */
static void rt_menu_window_gone(uint64_t hwnd);  /* menu.c */
static uint64_t rt_menu_load_for_class(RtClass *k, uint64_t hinst); /* menu.c */
static int rt_gui_caption_height(uint32_t style, uint32_t exstyle); /* sys.c */
static void rt_screen_work_area(RtRect *r); /* sys.c */

/* Non-client border sizes of a child window style (left/top/right/bottom). */
static int rt_wnd_border(uint32_t style, uint32_t exstyle) {
    int b = 0;
    if (exstyle & WS_EX_CLIENTEDGE) b += 2;
    if (exstyle & WS_EX_STATICEDGE) b += 1;
    if ((style & WS_CAPTION) == WS_DLGFRAME || (exstyle & WS_EX_DLGMODALFRAME)) b += 3;
    else if (style & WS_BORDER) b += 1;
    if ((style & WS_THICKFRAME) && (style & WS_CHILD)) b += 3;
    return b;
}

/* ---- title bars of child windows ----
   A top-level window's title bar is the NSWindow's. A child with WS_CAPTION (an MDI document)
   draws its own inside its non-client area, below the top border and as tall as SM_CYCAPTION:
   the title on the left, then from the right the close button (with WS_SYSMENU), maximize and
   minimize (with WS_MINIMIZEBOX or WS_MAXIMIZEBOX; the one whose style is missing is drawn
   disabled). DefWindowProc's WM_NCHITTEST uses rt_wnd_child_nc_hit below; controls.c paints
   the bar and runs its mouse handling.
   shortcut: no system-menu icon at the left of the bar (HTSYSMENU) and no gradient; draw them
   when an app's documents need that menu from the mouse.
   shortcut: a minimized document keeps its SM_CYMINIMIZED height, so its bar and buttons are
   shorter than SM_CYCAPTION; make icons the caption's height plus the borders when those
   buttons prove too small to hit. */
static int rt_wnd_child_caption(uint32_t style, uint32_t exstyle) {
    if ((style & WS_CAPTION) != WS_CAPTION || !(style & WS_CHILD)) return 0;
    return (exstyle & WS_EX_TOOLWINDOW) ? 20 : rt_gui_caption_height(WS_CAPTION, 0); /* SM_CYSMCAPTION, SM_CYCAPTION */
}
/* The bar and its parts in window coordinates (the window's top-left is 0,0). */
typedef struct { RtRect bar, text, close, max, min; bool has_close, has_boxes; } RtCaption;
static bool rt_wnd_caption_geom(const RtWnd *w, RtCaption *g) {
    memset(g, 0, sizeof *g);
    int cap = rt_wnd_is_child(w) ? rt_wnd_child_caption(w->style, w->exstyle) : 0;
    if (!cap) return false;
    int b = rt_wnd_border(w->style, w->exstyle), ww = w->wr.r - w->wr.l, wh = w->wr.b - w->wr.t;
    g->bar = rt_rect(b, b, ww - b, RT_MIN(b + cap, wh - b));
    if (rt_rect_empty(g->bar)) return false;
    /* buttons two pixels inside the bar, a little wider than tall; minimize touches maximize */
    int bh = RT_MAX(0, g->bar.b - g->bar.t - 4), bw = bh + 2, t = g->bar.t + 2, right = g->bar.r - 2;
    g->has_close = (w->style & WS_SYSMENU) != 0;
    g->has_boxes = g->has_close && (w->style & (WS_MINIMIZEBOX | WS_MAXIMIZEBOX)) && !(w->exstyle & WS_EX_TOOLWINDOW);
    if (g->has_close) { g->close = rt_rect(right - bw, t, right, t + bh); right = g->close.l - 2; }
    if (g->has_boxes) {
        g->max = rt_rect(right - bw, t, right, t + bh);
        g->min = rt_rect(g->max.l - bw, t, g->max.l, t + bh);
        right = g->min.l - 2;
    }
    g->text = rt_rect(g->bar.l + 2, g->bar.t, RT_MAX(g->bar.l + 2, right), g->bar.b);
    return true;
}
/* The hit-test code at (x, y), window coordinates, in a child's title bar or sizing border:
   HTCAPTION, HTMINBUTTON, HTMAXBUTTON, HTCLOSE, HTLEFT ... HTBOTTOMRIGHT; 0 elsewhere. The
   corners take the border's first 16 pixels past the frame along each edge. */
static int rt_wnd_child_nc_hit(const RtWnd *w, int x, int y) {
    RtCaption g;
    if (rt_wnd_caption_geom(w, &g)) {
        if (g.has_close && rt_rect_has(g.close, x, y)) return 20;  /* HTCLOSE */
        if (g.has_boxes && rt_rect_has(g.max, x, y)) return 9;     /* HTMAXBUTTON */
        if (g.has_boxes && rt_rect_has(g.min, x, y)) return 8;     /* HTMINBUTTON */
        if (rt_rect_has(g.bar, x, y)) return 2;                    /* HTCAPTION */
    }
    if (!rt_wnd_is_child(w) || !(w->style & WS_THICKFRAME) || w->minimized || w->maximized) return 0;
    int b = rt_wnd_border(w->style, w->exstyle), ww = w->wr.r - w->wr.l, wh = w->wr.b - w->wr.t, corner = b + 16;
    bool l = x < b, r = x >= ww - b, t = y < b, bo = y >= wh - b;
    if (!l && !r && !t && !bo) return 0;
    if (l || r) { if (y < corner) t = true; else if (y >= wh - corner) bo = true; }
    if (t || bo) { if (x < corner) l = true; else if (x >= ww - corner) r = true; }
    if (t) return l ? 13 : r ? 14 : 12;  /* HTTOPLEFT, HTTOPRIGHT, HTTOP */
    if (bo) return l ? 16 : r ? 17 : 15; /* HTBOTTOMLEFT, HTBOTTOMRIGHT, HTBOTTOM */
    return l ? 10 : 11;                  /* HTLEFT, HTRIGHT */
}

/* Recompute the client rectangle from the window rectangle, as WM_NCCALCSIZE's default does:
   borders, the title bar (top-level: outside the surface) and the scroll bars. */
static void rt_wnd_default_client(RtWnd *w, RtRect *cr) {
    RtRect r = w->wr;
    if (rt_wnd_is_child(w) || !w->caption_h) {
        int b = rt_wnd_is_child(w) ? rt_wnd_border(w->style, w->exstyle) : 0;
        r = rt_rect(r.l + b, r.t + b, r.r - b, r.b - b);
    }
    r.t += rt_wnd_is_child(w) ? rt_wnd_child_caption(w->style, w->exstyle) : w->caption_h;
    if ((w->style & WS_VSCROLL)) r.r -= 17;
    if ((w->style & WS_HSCROLL)) r.b -= 17;
    if (r.r < r.l) r.r = r.l;
    if (r.b < r.t) r.b = r.t;
    *cr = r;
}

static void rt_wnd_child_maximize(RtWnd *w, bool show);
/* MDI children (mdi.c): created through their client, told before DestroyWindow takes them. */
static uint64_t rt_mdi_create_child(uint32_t exstyle, const uint16_t *cls_name, uint16_t cls_atom, const uint16_t *title,
                                    uint32_t style, int32_t x, int32_t y, int32_t cx, int32_t cy, uint64_t client, uint64_t menu,
                                    uint64_t hinst, uint64_t param, bool unicode, uint64_t raw_cls, uint64_t raw_title);
static void rt_mdi_child_destroying(uint64_t hwnd);
static void rt_mdi_child_shown(uint64_t hwnd);

static uint64_t rt_wnd_create_one(uint32_t exstyle, const uint16_t *cls_name, uint16_t cls_atom, const uint16_t *title,
                                  uint32_t style, int32_t x, int32_t y, int32_t cx, int32_t cy, uint64_t parent, uint64_t menu,
                                  uint64_t hinst, uint64_t param, bool unicode, uint64_t raw_cls, uint64_t raw_title) {
    rt_builtin_classes_ready();
    rt_wnd_lock();
    rt_wnd_tables_init();
    RtClass *k = rt_class_find(cls_name, cls_atom, hinst);
    if (!k) { rt_wnd_unlock(); g_last_error = 1407; return 0; } /* ERROR_CANNOT_FIND_WND_CLASS */
    RtWnd *pw = NULL;
    /* HWND_MESSAGE (-3): a message-only window, which only receives messages */
    bool msg_only = parent == (uint64_t)-3 || parent == 0xFFFFFFFDu;
    if (msg_only) { parent = 0; style &= ~WS_CHILD; }
    if (parent && parent != g_desktop_hwnd) {
        pw = rt_wnd(parent);
        if (!pw) { rt_wnd_unlock(); g_last_error = 1400; return 0; } /* ERROR_INVALID_WINDOW_HANDLE */
    }
    if ((style & WS_CHILD) && !pw) { rt_wnd_unlock(); g_last_error = 1406; return 0; } /* ERROR_TLW_WITH_WSCHILD */
    int idx = -1;
    for (int i = 1; i < RT_MAX_WINDOWS; i++) if (!g_wnds[i].used) { idx = i; break; }
    if (idx < 0) { rt_wnd_unlock(); g_last_error = 1158; return 0; } /* ERROR_NO_MORE_USER_HANDLES */
    RtWnd *w = &g_wnds[idx];
    uint16_t gen = (uint16_t)(w->gen + 1);
    memset(w, 0, sizeof(*w));
    w->gen = gen ? gen : 1;
    w->hwnd = RT_HWND_BASE | ((uint64_t)(w->gen & 0xFFu) << 16) | (uint64_t)idx;
    w->used = true;
    w->cls = (int)(k - g_classes);
    w->proc = k->proc;
    w->unicode = k->unicode;
    w->style = style & ~WS_VISIBLE;
    w->exstyle = exstyle;
    w->hinst = hinst;
    w->tid = (uint32_t)rt_thread_id();
    w->first_child = w->next_sibling = w->prev_sibling = -1;
    w->nextra = k->wnd_extra;
    w->extra = w->nextra ? (uint8_t *)rt_gui_xalloc((size_t)w->nextra) : NULL;
    rt_rgn_init(&w->upd);
    w->text = title ? rt_gui_wdup(title, -1) : rt_gui_wdup((const uint16_t *)u"", 0);
    if (style & WS_CHILD) { w->parent = parent; w->id = menu; }
    else {
        /* A top-level window's parent argument is its owner (the top-level ancestor). */
        RtWnd *ow = pw ? rt_wnd_top(pw) : NULL;
        w->owner = ow ? ow->hwnd : 0;
        w->parent = 0;
        w->hmenu = menu;
        if (!(style & WS_POPUP)) w->style |= WS_CLIPSIBLINGS | WS_CAPTION; /* overlapped windows always have a caption */
    }
    if (!(style & WS_CHILD) && !w->hmenu && k->menu_name) w->hmenu = rt_menu_load_for_class(k, hinst);
    w->message_only = msg_only;
    if (msg_only) w->style &= ~(uint32_t)(WS_CAPTION | WS_CLIPSIBLINGS);
    w->caption_h = (style & WS_CHILD) || msg_only ? 0 : rt_gui_caption_height(w->style, exstyle);
    /* default positions */
    if (!(style & WS_CHILD)) {
        RtRect work; rt_screen_work_area(&work);
        static int cascade = 0;
        if (x == RT_CW_USEDEFAULT) { x = work.l + 40 + (cascade % 8) * 26; y = work.t + 30 + (cascade % 8) * 26; cascade++; }
        if (cx == RT_CW_USEDEFAULT) {
            cx = (work.r - work.l) * 3 / 4; cy = (work.b - work.t) * 3 / 4;
        }
        if (cy == RT_CW_USEDEFAULT) cy = (work.b - work.t) * 3 / 4;
    } else {
        if (x == RT_CW_USEDEFAULT) { x = 0; y = 0; }
        if (cx == RT_CW_USEDEFAULT) { cx = 0; cy = 0; }
    }
    if (cx < 0) cx = 0;
    if (cy < 0) cy = 0;
    w->wr = rt_rect(x, y, x + cx, y + cy);
    rt_wnd_default_client(w, &w->cr);
    /* A new top-level window goes on top. A new child goes at the bottom, so siblings stay in
       creation order, which is the tab order of a dialog, and only once WM_NCCREATE succeeded,
       as on Windows: until then its parent's child list doesn't show it (MFC's frames lay out
       their children from WM_SIZE, which a splitter's WM_NCCREATE causes). Message-only
       windows aren't in the z-order. */
    if (!msg_only && !(style & WS_CHILD)) rt_wnd_link(w, -1);
    uint64_t hwnd = w->hwnd;
    rt_wnd_unlock();

    /* WH_CBT HCBT_CREATEWND: a CBT_CREATEWND { CREATESTRUCT *, hwndInsertAfter } */
    uint8_t cs[80]; memset(cs, 0, sizeof(cs));
    uint64_t vals[12] = { param, hinst, menu, parent };
    memcpy(cs, vals, 32);
    int32_t cyi = cy, cxi = cx, yi = y, xi = x;
    memcpy(cs + 32, &cyi, 4); memcpy(cs + 36, &cxi, 4); memcpy(cs + 40, &yi, 4); memcpy(cs + 44, &xi, 4);
    memcpy(cs + 48, &style, 4);
    memcpy(cs + 56, &raw_title, 8); memcpy(cs + 64, &raw_cls, 8);
    memcpy(cs + 72, &exstyle, 4);
    uint8_t cbt[16]; uint64_t csp = (uint64_t)(uintptr_t)cs; memcpy(cbt, &csp, 8); memset(cbt + 8, 0, 8);
    if (rt_hook_cbt(3, hwnd, (uint64_t)(uintptr_t)cbt)) { /* HCBT_CREATEWND vetoed */
        rt_wnd_lock(); w = rt_wnd(hwnd); if (w) { rt_wnd_unlink(w); rt_wnd_free_slot(w); } rt_wnd_unlock();
        return 0;
    }

    /* WM_GETMINMAXINFO for resizable top-level windows */
    if (!(style & WS_CHILD) && (style & (WS_THICKFRAME | WS_CAPTION))) {
        uint8_t mmi[40]; memset(mmi, 0, sizeof(mmi));
        RtRect work; rt_screen_work_area(&work);
        int32_t v[10] = { 0, 0, work.r - work.l, work.b - work.t, 0, 0, 112, 27, work.r - work.l + 16, work.b - work.t + 16 };
        memcpy(mmi, v, 40);
        rt_msg_send(hwnd, WM_GETMINMAXINFO, 0, (uint64_t)(uintptr_t)mmi, true);
    }
    if (!rt_wnd(hwnd)) return 0;
    if (!msg_only) rt_platform_create(rt_wnd(hwnd));
    /* WM_NCCREATE, WM_NCCALCSIZE, WM_CREATE */
    uint64_t r = rt_msg_send(hwnd, WM_NCCREATE, 0, (uint64_t)(uintptr_t)cs, unicode);
    if (!rt_wnd(hwnd)) return 0;
    if (!r) {
        /* NCCREATE failed: the window goes without WM_DESTROY, as on Windows. */
        if (rt_wnd(hwnd)) rt_msg_send(hwnd, WM_NCDESTROY, 0, 0, true);
        rt_wnd_lock();
        w = rt_wnd(hwnd);
        if (w) { rt_platform_destroy(w); rt_wnd_unlink(w); rt_wnd_free_slot(w); }
        rt_wnd_unlock();
        g_last_error = 1400;
        return 0;
    }
    if (!msg_only && (style & WS_CHILD)) {
        rt_wnd_lock();
        w = rt_wnd(hwnd);
        /* unless its WM_NCCREATE put it in already (SetWindowPos with a z-order, SetParent) */
        if (w && !w->destroying && !rt_wnd_linked(w)) rt_wnd_link(w, -2);
        rt_wnd_unlock();
    }
    w = rt_wnd(hwnd);
    rt_wnd_ncalc(w);
    if (!rt_wnd(hwnd)) return 0;
    w->created = true;
    r = rt_msg_send(hwnd, WM_CREATE, 0, (uint64_t)(uintptr_t)cs, unicode);
    if ((int64_t)r == -1 || !rt_wnd(hwnd)) {
        if (rt_wnd(hwnd)) rt_wnd_destroy(hwnd);
        g_last_error = 1400;
        return 0;
    }
    w = rt_wnd(hwnd);
    /* WM_SIZE and WM_MOVE. An overlapped window gets them from its first ShowWindow instead, as
       on Windows; apps such as PuTTY attach their state to the window only after CreateWindow. */
    if (!(w->style & (WS_CHILD | WS_POPUP))) w->need_size = true;
    else if (!(w->style & WS_MINIMIZE)) {
        rt_msg_send(hwnd, WM_SIZE, 0, RT_MAKELONG(w->cr.r - w->cr.l, w->cr.b - w->cr.t), true);
        w = rt_wnd(hwnd);
        if (!w) return 0;
        int mx = w->cr.l, my = w->cr.t;
        rt_msg_send(hwnd, WM_MOVE, 0, RT_MAKELONG(mx, my), true);
    }
    w = rt_wnd(hwnd);
    if (!w) return 0;
    if (rt_wnd_is_child(w) && !(w->exstyle & WS_EX_NOPARENTNOTIFY)) {
        rt_msg_send(w->parent, WM_PARENTNOTIFY, RT_MAKELONG(WM_CREATE, (uint16_t)w->id), hwnd, true);
    }
    w = rt_wnd(hwnd);
    if (!w) return 0;
    if (rt_wnd_is_child(w) && (style & WS_MAXIMIZE)) {
        /* a child created maximized fills its parent's client area, shown or not */
        rt_wnd_child_maximize(w, (style & WS_VISIBLE) != 0);
    } else if (style & WS_VISIBLE) {
        int cmd = (style & WS_MAXIMIZE) ? 3 : (style & WS_MINIMIZE) ? 6 : 1;
        rt_wnd_show(w, rt_wnd_is_child(w) ? 5 : cmd);
    }
    return hwnd;
}

/* CreateWindowEx: windows with WS_EX_MDICHILD are made by their MDI client. */
static uint64_t rt_wnd_create(uint32_t exstyle, const uint16_t *cls_name, uint16_t cls_atom, const uint16_t *title,
                              uint32_t style, int32_t x, int32_t y, int32_t cx, int32_t cy, uint64_t parent, uint64_t menu,
                              uint64_t hinst, uint64_t param, bool unicode, uint64_t raw_cls, uint64_t raw_title) {
    if (exstyle & WS_EX_MDICHILD)
        return rt_mdi_create_child(exstyle, cls_name, cls_atom, title, style, x, y, cx, cy, parent, menu, hinst, param, unicode, raw_cls, raw_title);
    return rt_wnd_create_one(exstyle, cls_name, cls_atom, title, style, x, y, cx, cy, parent, menu, hinst, param, unicode, raw_cls, raw_title);
}

/* WM_NCCALCSIZE with the default computation and the window procedure's changes. */
static void rt_wnd_ncalc(RtWnd *w) {
    if (!w) return;
    uint64_t hwnd = w->hwnd;
    RtRect def;
    rt_wnd_default_client(w, &def);
    uint8_t p[16 * 3 + 8];
    memset(p, 0, sizeof(p));
    rt_rect_write(p, w->wr);
    rt_msg_send(hwnd, WM_NCCALCSIZE, 0, (uint64_t)(uintptr_t)p, true);
    w = rt_wnd(hwnd);
    if (!w) return;
    RtRect got = rt_rect_read(p);
    /* DefWindowProc fills in `def`; a procedure that handles the message writes its own. */
    w->cr = got;
    if (w->cr.r < w->cr.l) w->cr.r = w->cr.l;
    if (w->cr.b < w->cr.t) w->cr.b = w->cr.t;
}

/* ---- destruction ---- */
static void rt_wnd_destroy_rec(uint64_t hwnd) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w || w->in_destroy) return;
    w->in_destroy = true;
    rt_msg_send(hwnd, WM_DESTROY, 0, 0, true);
    /* children, top of the z-order first */
    for (;;) {
        rt_wnd_lock();
        w = rt_wnd(hwnd);
        int c = w ? w->first_child : -1;
        uint64_t ch = 0;
        while (c >= 0) { if (!g_wnds[c].in_destroy) { ch = g_wnds[c].hwnd; break; } c = g_wnds[c].next_sibling; }
        rt_wnd_unlock();
        if (!ch) break;
        rt_wnd_destroy_rec(ch);
    }
    rt_msg_send(hwnd, WM_NCDESTROY, 0, 0, true);
    rt_wnd_lock();
    w = rt_wnd(hwnd);
    if (w) {
        rt_input_window_gone(hwnd);
        rt_timers_window_gone(hwnd);
        rt_menu_window_gone(hwnd);
        rt_platform_destroy(w);
        rt_wnd_unlink(w);
        /* children still linked (destroyed above) are already free */
        rt_wnd_free_slot(w);
    }
    rt_wnd_unlock();
}

static uint64_t rt_wnd_destroy(uint64_t hwnd) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) { g_last_error = 1400; return 0; }
    if (w->destroying) return 1;
    if (rt_hook_cbt(4, hwnd, 0)) return 0; /* HCBT_DESTROYWND */
    w->destroying = true;
    if (w->exstyle & WS_EX_MDICHILD) {
        rt_mdi_child_destroying(hwnd);
        if (!rt_wnd(hwnd)) return 1;
    }
    /* Owned windows go first. */
    for (;;) {
        uint64_t owned = 0;
        rt_wnd_lock();
        for (int i = 0; i < RT_MAX_WINDOWS && !owned; i++) if (g_wnds[i].used && g_wnds[i].owner == hwnd && !g_wnds[i].destroying) owned = g_wnds[i].hwnd;
        rt_wnd_unlock();
        if (!owned) break;
        if (!rt_wnd_destroy(owned) && rt_wnd(owned)) {
            /* A WH_CBT hook kept the owned window: the owner stays too, and may be destroyed
               again later. */
            w = rt_wnd(hwnd);
            if (w) { w->destroying = false; return 0; }
            return 1;
        }
    }
    w = rt_wnd(hwnd);
    if (!w) return 1;
    if (w->style & WS_VISIBLE) rt_wnd_set_pos(w, 0, 0, 0, 0, 0, 0x80u | 0x1u | 0x2u | 0x4u | 0x10u); /* SWP_HIDEWINDOW */
    w = rt_wnd(hwnd);
    if (w && rt_wnd_is_child(w) && !(w->exstyle & WS_EX_NOPARENTNOTIFY)) {
        rt_msg_send(w->parent, WM_PARENTNOTIFY, RT_MAKELONG(WM_DESTROY, (uint16_t)w->id), hwnd, true);
    }
    rt_wnd_destroy_rec(hwnd);
    return 1;
}

/* ---- positions ---- */
/* WINDOWPOS: hwnd, hwndInsertAfter, x, y, cx, cy, flags (40 bytes) */
#define SWP_NOSIZE 0x0001u
#define SWP_NOMOVE 0x0002u
#define SWP_NOZORDER 0x0004u
#define SWP_NOREDRAW 0x0008u
#define SWP_NOACTIVATE 0x0010u
#define SWP_FRAMECHANGED 0x0020u
#define SWP_SHOWWINDOW 0x0040u
#define SWP_HIDEWINDOW 0x0080u
#define SWP_NOCOPYBITS 0x0100u
#define SWP_NOOWNERZORDER 0x0200u
#define SWP_NOSENDCHANGING 0x0400u
#define SWP_STATECHANGED 0x8000u

static void rt_wnd_activate(uint64_t hwnd, bool mouse); /* msg.c */
static void rt_wnd_focus_after_hide(RtWnd *w);         /* msg.c */

static void rt_wnd_set_pos(RtWnd *w, uint64_t after, int x, int y, int cx, int cy, uint32_t flags) {
    if (!w) return;
    uint64_t hwnd = w->hwnd;
    if (flags & SWP_SHOWWINDOW && (w->style & WS_VISIBLE)) flags &= ~SWP_SHOWWINDOW;
    if (flags & SWP_HIDEWINDOW && !(w->style & WS_VISIBLE)) flags &= ~SWP_HIDEWINDOW;
    if (!(flags & SWP_NOSIZE)) { if (cx < 0) cx = 0; if (cy < 0) cy = 0; }
    uint8_t wp[40]; memset(wp, 0, sizeof(wp));
    int32_t v[5];
    memcpy(wp, &hwnd, 8); memcpy(wp + 8, &after, 8);
    v[0] = (flags & SWP_NOMOVE) ? w->wr.l : x;
    v[1] = (flags & SWP_NOMOVE) ? w->wr.t : y;
    v[2] = (flags & SWP_NOSIZE) ? w->wr.r - w->wr.l : cx;
    v[3] = (flags & SWP_NOSIZE) ? w->wr.b - w->wr.t : cy;
    v[4] = (int32_t)flags;
    memcpy(wp + 16, v, 20);
    if (!(flags & SWP_NOSENDCHANGING)) {
        rt_msg_send(hwnd, WM_WINDOWPOSCHANGING, 0, (uint64_t)(uintptr_t)wp, true);
        w = rt_wnd(hwnd);
        if (!w) return;
        memcpy(v, wp + 16, 20);
        memcpy(&after, wp + 8, 8);
        flags = (uint32_t)v[4];
    }
    RtRect old_wr = w->wr, old_cr = w->cr;
    bool moved = !(flags & SWP_NOMOVE) && (v[0] != w->wr.l || v[1] != w->wr.t);
    bool sized = !(flags & SWP_NOSIZE) && (v[2] != w->wr.r - w->wr.l || v[3] != w->wr.b - w->wr.t);
    rt_wnd_lock();
    if (!(flags & SWP_NOMOVE) || !(flags & SWP_NOSIZE)) {
        int nx = (flags & SWP_NOMOVE) ? w->wr.l : v[0], ny = (flags & SWP_NOMOVE) ? w->wr.t : v[1];
        int ncx = (flags & SWP_NOSIZE) ? w->wr.r - w->wr.l : v[2], ncy = (flags & SWP_NOSIZE) ? w->wr.b - w->wr.t : v[3];
        w->wr = rt_rect(nx, ny, nx + ncx, ny + ncy);
        int dx = w->wr.l - old_wr.l, dy = w->wr.t - old_wr.t;
        w->cr = rt_rect_offset(old_cr, dx, dy);
    }
    if (!(flags & SWP_NOZORDER) && !w->message_only) { /* message-only windows stay out of the z-order */
        /* HWND_TOP 0, HWND_BOTTOM 1, HWND_TOPMOST -1, HWND_NOTOPMOST -2 */
        if (after == (uint64_t)-1) w->exstyle |= WS_EX_TOPMOST;
        else if (after == (uint64_t)-2) w->exstyle &= ~WS_EX_TOPMOST;
        rt_wnd_unlink(w);
        RtWnd *aw = rt_wnd(after);
        if (after == 1) rt_wnd_link(w, -2);
        else if (aw && aw->parent == w->parent && aw != w) rt_wnd_link(w, rt_wnd_index(aw));
        else rt_wnd_link(w, -1);
    }
    rt_wnd_unlock();
    if (sized || moved || (flags & SWP_FRAMECHANGED)) {
        rt_wnd_ncalc(w);
        w = rt_wnd(hwnd);
        if (!w) return;
    }
    if (flags & SWP_SHOWWINDOW) w->style |= WS_VISIBLE;
    if (flags & SWP_HIDEWINDOW) w->style &= ~WS_VISIBLE;
    if ((flags & (SWP_SHOWWINDOW | SWP_HIDEWINDOW)) && (w->exstyle & WS_EX_MDICHILD)) {
        rt_mdi_child_shown(hwnd); /* the window menu lists visible documents */
        w = rt_wnd(hwnd);
        if (!w) return;
    }
    if (!rt_wnd_is_child(w)) {
        rt_platform_set_frame(w);
        /* SWP_STATECHANGED: minimized or restored, which AppKit has to follow even when the
           window was visible before and stays visible */
        if (flags & (SWP_SHOWWINDOW | SWP_HIDEWINDOW | SWP_STATECHANGED)) rt_platform_show(w, (w->style & WS_VISIBLE) != 0, !(flags & SWP_NOACTIVATE));
    }
    /* repaint */
    if (!(flags & SWP_NOREDRAW)) {
        RtClass *k = &g_classes[w->cls];
        bool redraw_all = sized && (k->style & (CS_HREDRAW | CS_VREDRAW));
        if (flags & (SWP_SHOWWINDOW | SWP_FRAMECHANGED) || redraw_all || moved) rt_wnd_invalidate(w, NULL, true, true);
        else if (sized) {
            /* new parts of the client area */
            RtRect c = rt_rect(0, 0, w->cr.r - w->cr.l, w->cr.b - w->cr.t);
            int ow = old_cr.r - old_cr.l, oh = old_cr.b - old_cr.t;
            RtRect right = rt_rect(ow, 0, c.r, c.b), bottom = rt_rect(0, oh, c.r, c.b);
            if (!rt_rect_empty(right)) rt_wnd_invalidate(w, &right, true, true);
            if (!rt_rect_empty(bottom)) rt_wnd_invalidate(w, &bottom, true, true);
            w->upd_frame = true;
        }
        if (rt_wnd_is_child(w) && (moved || sized || (flags & SWP_HIDEWINDOW))) {
            /* the area the child left in its parent (old_wr is in the parent's client coordinates) */
            RtWnd *p = rt_wnd(w->parent);
            if (p) rt_wnd_invalidate(p, &old_wr, true, true);
        }
    }
    if (flags & SWP_HIDEWINDOW) rt_wnd_focus_after_hide(w);
    if ((flags & SWP_SHOWWINDOW) && !rt_wnd_is_child(w) && !(flags & SWP_NOACTIVATE)) rt_wnd_activate(hwnd, false);
    /* A child "activated" by SetWindowPos gets WM_CHILDACTIVATE, which DefMDIChildProc acts on. */
    if (rt_wnd_is_child(w) && !(flags & (SWP_NOACTIVATE | SWP_HIDEWINDOW))) {
        rt_msg_send(hwnd, WM_CHILDACTIVATE, 0, 0, true);
        w = rt_wnd(hwnd);
        if (!w) return;
    }
    /* WM_WINDOWPOSCHANGED; its default sends WM_MOVE and WM_SIZE */
    v[0] = w->wr.l; v[1] = w->wr.t; v[2] = w->wr.r - w->wr.l; v[3] = w->wr.b - w->wr.t;
    uint32_t nf = flags;
    if (!moved) nf |= SWP_NOMOVE;
    if (!sized) nf |= SWP_NOSIZE;
    v[4] = (int32_t)nf;
    memcpy(wp + 16, v, 20);
    if (!(nf & SWP_NOMOVE) || !(nf & SWP_NOSIZE) || (flags & (SWP_SHOWWINDOW | SWP_HIDEWINDOW | SWP_FRAMECHANGED)) || !(flags & SWP_NOZORDER))
        rt_msg_send(hwnd, WM_WINDOWPOSCHANGED, 0, (uint64_t)(uintptr_t)wp, true);
}

static bool rt_wnd_show_cmd(RtWnd *w, int cmd);
/* ShowWindow commands. Returns whether the window was visible before. */
static bool rt_wnd_show(RtWnd *w, int cmd) {
    if (!w) return false;
    uint64_t hwnd = w->hwnd;
    bool was = rt_wnd_show_cmd(w, cmd);
    w = rt_wnd(hwnd);
    if (w && w->need_size) {
        /* the WM_SIZE and WM_MOVE that CreateWindow held back */
        w->need_size = false;
        uint64_t type = (w->style & WS_MAXIMIZE) ? 2 : (w->style & WS_MINIMIZE) ? 1 : 0;
        uint64_t size = type == 1 ? 0 : RT_MAKELONG(w->cr.r - w->cr.l, w->cr.b - w->cr.t);
        int mx = w->cr.l, my = w->cr.t;
        rt_msg_send(hwnd, WM_SIZE, type, size, true);
        if (rt_wnd(hwnd)) rt_msg_send(hwnd, WM_MOVE, 0, RT_MAKELONG(mx, my), true);
    }
    return was;
}
/* Minimize, or end the minimized state, and tell the window procedure with WM_SIZE as Windows
   does. Runs on the window's own thread: ShowWindow calls it there, and AppKit's minimize
   button and Dock reach it through rt_platform_private_msg. Returns whether anything changed,
   so a minimize the guest started doesn't send a second WM_SIZE when AppKit reports it. */
static bool rt_wnd_set_minimized(RtWnd *w, bool on) {
    if (!w || w->minimized == on) return false;
    uint64_t hwnd = w->hwnd;
    w->minimized = on;
    if (on) { w->maximized = false; w->style = (w->style | WS_MINIMIZE) & ~WS_MAXIMIZE; }
    else w->style &= ~WS_MINIMIZE;
    rt_msg_send(hwnd, WM_SIZE, on ? 1 : 0, on ? 0 : RT_MAKELONG(w->cr.r - w->cr.l, w->cr.b - w->cr.t), true);
    w = rt_wnd(hwnd);
    if (w && !on) rt_wnd_invalidate(w, NULL, true, true);
    return true;
}

/* ---- maximized and minimized child windows ----
   A maximized child fills its parent's client area with its borders outside it, or what
   WM_GETMINMAXINFO makes of that (DefMDIChildProc keeps the default); a minimized one is a
   small bar at the bottom of the parent. Both remember the rectangle to restore. */
static void rt_wnd_child_maximize(RtWnd *w, bool show) {
    uint64_t hwnd = w->hwnd;
    RtWnd *p = rt_wnd(w->parent);
    int pw = p ? p->cr.r - p->cr.l : 0, ph = p ? p->cr.b - p->cr.t : 0;
    int b = rt_wnd_border(w->style, w->exstyle), cap = rt_wnd_child_caption(w->style, w->exstyle);
    /* MINMAXINFO: ptReserved, ptMaxSize, ptMaxPosition, ptMinTrackSize, ptMaxTrackSize; the
       borders and the title bar go outside the parent's client area */
    int32_t mmi[10] = { 0, 0, pw + 2 * b, ph + 2 * b + cap, -b, -b - cap, 0, 0, pw + 2 * b, ph + 2 * b + cap };
    rt_msg_send(hwnd, WM_GETMINMAXINFO, 0, (uint64_t)(uintptr_t)mmi, true);
    w = rt_wnd(hwnd);
    if (!w) return;
    if (!w->maximized && !w->minimized) w->normal_rect = w->wr;
    w->maximized = true; w->minimized = false;
    w->style = (w->style | WS_MAXIMIZE) & ~WS_MINIMIZE;
    /* Showing maximized activates a child (WM_CHILDACTIVATE), unlike a plain SW_SHOW. */
    uint32_t fl = SWP_NOZORDER | SWP_FRAMECHANGED | SWP_STATECHANGED | (show ? SWP_SHOWWINDOW : SWP_NOACTIVATE);
    rt_wnd_set_pos(w, 0, mmi[4], mmi[5], mmi[2], mmi[3], fl);
}
static void rt_wnd_child_minimize(RtWnd *w) {
    uint64_t hwnd = w->hwnd;
    if (!w->maximized && !w->minimized) w->normal_rect = w->wr;
    w->minimized = true; w->maximized = false;
    w->style = (w->style | WS_MINIMIZE) & ~WS_MAXIMIZE;
    /* the first free place along the parent's bottom edge, left to right */
    RtWnd *p = rt_wnd(w->parent);
    int pw = p ? p->cr.r - p->cr.l : 0, ph = p ? p->cr.b - p->cr.t : 0;
    const int iw = 160, ih = 24; /* SM_CXMINIMIZED, SM_CYMINIMIZED */
    int per_row = RT_MAX(1, pw / iw), slot = 0;
    for (bool taken = true; taken && slot < 256; ) {
        taken = false;
        RtRect r = rt_rect((slot % per_row) * iw, ph - (slot / per_row + 1) * ih, 0, 0);
        rt_wnd_lock();
        for (int c = p ? p->first_child : -1; c >= 0; c = g_wnds[c].next_sibling)
            if (g_wnds[c].hwnd != hwnd && g_wnds[c].minimized && g_wnds[c].wr.l == r.l && g_wnds[c].wr.t == r.t) taken = true;
        rt_wnd_unlock();
        if (taken) slot++;
    }
    rt_wnd_set_pos(w, 0, (slot % per_row) * iw, ph - (slot / per_row + 1) * ih, iw, ih,
                   SWP_NOZORDER | SWP_SHOWWINDOW | SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_STATECHANGED);
}
static void rt_wnd_child_restore(RtWnd *w, bool activate) {
    w->maximized = w->minimized = false;
    w->style &= ~(uint32_t)(WS_MAXIMIZE | WS_MINIMIZE);
    RtRect n = rt_rect_empty(w->normal_rect) ? w->wr : w->normal_rect;
    rt_wnd_set_pos(w, 0, n.l, n.t, n.r - n.l, n.b - n.t,
                   SWP_NOZORDER | SWP_SHOWWINDOW | SWP_FRAMECHANGED | SWP_STATECHANGED | (activate ? 0 : SWP_NOACTIVATE));
}

static bool rt_wnd_show_cmd(RtWnd *w, int cmd) {
    if (!w) return false;
    uint64_t hwnd = w->hwnd;
    bool was = (w->style & WS_VISIBLE) != 0;
    bool show = cmd != 0; /* SW_HIDE */
    if (show != was) {
        rt_msg_send(hwnd, WM_SHOWWINDOW, show, 0, true);
        w = rt_wnd(hwnd);
        if (!w) return was;
    }
    if (rt_wnd_is_child(w)) {
        switch (cmd) {
        case 2: case 6: case 7: rt_wnd_child_minimize(w); return was;
        case 3:
            if (!(w->maximized && was)) rt_wnd_child_maximize(w, true);
            return was;
        case 1: case 4: case 9: /* SW_SHOWNORMAL, SW_SHOWNOACTIVATE and SW_RESTORE restore it */
            if (w->maximized || w->minimized) { rt_wnd_child_restore(w, cmd != 4); return was; }
            break;
        default: break;
        }
    }
    uint32_t flags = SWP_NOSIZE | SWP_NOMOVE | SWP_NOZORDER;
    switch (cmd) {
    case 0: flags |= SWP_HIDEWINDOW | SWP_NOACTIVATE; break;
    case 2: case 6: case 7: /* minimize */
        flags |= SWP_SHOWWINDOW | SWP_NOACTIVATE;
        if (rt_wnd_set_minimized(w, true)) flags |= SWP_STATECHANGED;
        w = rt_wnd(hwnd);
        if (!w) return was;
        break;
    case 3: { /* maximize */
        RtRect work; rt_screen_work_area(&work);
        if (!rt_wnd_is_child(w)) {
            if (!w->maximized) w->normal_rect = w->wr;
            w->maximized = true; w->minimized = false; w->style |= WS_MAXIMIZE; w->style &= ~WS_MINIMIZE;
            rt_wnd_set_pos(w, 0, work.l, work.t, work.r - work.l, work.b - work.t, SWP_NOZORDER | SWP_SHOWWINDOW | 0x8000u);
            rt_msg_send(hwnd, WM_SIZE, 2, RT_MAKELONG(w->cr.r - w->cr.l, w->cr.b - w->cr.t), true);
            return was;
        }
        flags |= SWP_SHOWWINDOW;
        break;
    }
    case 4: case 8: flags |= SWP_SHOWWINDOW | SWP_NOACTIVATE; break;  /* SW_SHOWNOACTIVATE, SW_SHOWNA */
    case 9: /* restore */
        if (w->maximized && !rt_wnd_is_child(w)) {
            w->maximized = false; w->style &= ~WS_MAXIMIZE;
            RtRect n = w->normal_rect;
            if (!rt_rect_empty(n)) { rt_wnd_set_pos(w, 0, n.l, n.t, n.r - n.l, n.b - n.t, SWP_NOZORDER | SWP_SHOWWINDOW); return was; }
        }
        if (!rt_wnd_is_child(w)) {
            if (rt_wnd_set_minimized(w, false)) flags |= SWP_STATECHANGED;
            w = rt_wnd(hwnd);
            if (!w) return was;
        }
        flags |= SWP_SHOWWINDOW;
        break;
    default: flags |= SWP_SHOWWINDOW; break;
    }
    if (rt_wnd_is_child(w)) flags |= SWP_NOACTIVATE;
    rt_wnd_set_pos(w, 0, 0, 0, 0, 0, flags);
    return was;
}

/* ---- the default window procedure ---- */
static void rt_wnd_set_text(RtWnd *w, const uint16_t *t) {
    free(w->text);
    w->text = rt_gui_wdup(t ? t : (const uint16_t *)u"", -1);
    if (!rt_wnd_is_child(w)) rt_platform_set_title(w);
}

static uint64_t rt_class_brush(RtWnd *w) { return g_classes[w->cls].brush; }
static uint64_t rt_gui_default_erase(uint64_t hwnd, uint64_t hdc); /* msg.c */
static uint64_t rt_def_nc_hittest(RtWnd *w, int x, int y);       /* msg.c */
static uint64_t rt_def_set_cursor(RtWnd *w, uint64_t lp);         /* msg.c */
static void rt_def_scroll_paint(RtWnd *w);                        /* controls.c */
static uint64_t rt_def_ctlcolor(uint32_t msg, uint64_t hdc);      /* controls.c */
static uint64_t rt_def_sys_command(RtWnd *w, uint64_t wp, uint64_t lp); /* msg.c */
static uint64_t rt_def_key(RtWnd *w, uint32_t msg, uint64_t wp, uint64_t lp); /* msg.c */
static uint64_t rt_def_nc_mouse(RtWnd *w, uint32_t msg, uint64_t wp, uint64_t lp); /* controls.c: scroll bars */

static uint64_t rt_def_window_proc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp, bool unicode) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) return 0;
    switch (msg) {
    case WM_NCCREATE: {
        /* stores the window text from the CREATESTRUCT */
        if (lp) {
            uint64_t name; memcpy(&name, (const uint8_t *)(uintptr_t)lp + 56, 8);
            if (name && !RT_IS_INTRES(name)) {
                if (unicode) rt_wnd_set_text(w, (const uint16_t *)(uintptr_t)name);
                else { uint16_t *u = rt_gui_a2w((const char *)(uintptr_t)name, -1); rt_wnd_set_text(w, u); free(u); }
            }
        }
        return 1;
    }
    case WM_NCCALCSIZE: {
        if (lp) { RtRect cr; rt_wnd_default_client(w, &cr); rt_rect_write((void *)(uintptr_t)lp, cr); }
        return 0;
    }
    case WM_SETTEXT:
        if (unicode) rt_wnd_set_text(w, (const uint16_t *)(uintptr_t)lp);
        else { uint16_t *u = rt_gui_a2w((const char *)(uintptr_t)lp, -1); rt_wnd_set_text(w, u); free(u); }
        if (rt_wnd_is_child(w) && (w->style & WS_CAPTION) == WS_CAPTION) w->upd_frame = true;
        return 1;
    case WM_GETTEXT:
        if (unicode) return (uint64_t)rt_gui_copy_w((uint16_t *)(uintptr_t)lp, (int)wp, w->text);
        return (uint64_t)rt_gui_copy_a((char *)(uintptr_t)lp, (int)wp, w->text);
    case WM_GETTEXTLENGTH:
        if (unicode) return rt_wcslen16(w->text);
        { char *a = rt_gui_w2a(w->text, -1); size_t n = strlen(a); free(a); return n; }
    case WM_CLOSE: rt_wnd_destroy(hwnd); return 0;
    case WM_ERASEBKGND: return rt_gui_default_erase(hwnd, wp);
    case WM_PAINT: {
        /* BeginPaint and EndPaint: this erases the background and validates the window */
        uint8_t ps[72];
        if (rt_wnd_begin_paint(hwnd, ps)) rt_wnd_end_paint(hwnd, ps);
        return 0;
    }
    case WM_NCPAINT:
        rt_def_scroll_paint(w);
        return 0;
    case WM_NCACTIVATE:
        /* a child's own title bar changes color now (a top-level one is AppKit's) */
        w->nc_active = wp != 0;
        if (rt_wnd_is_child(w) && rt_wnd_child_caption(w->style, w->exstyle) && rt_wnd_visible(w)) rt_def_scroll_paint(w);
        return 1;
    case WM_WINDOWPOSCHANGED: {
        const uint8_t *p = (const uint8_t *)(uintptr_t)lp;
        uint32_t fl = 0; if (p) memcpy(&fl, p + 32, 4);
        if (!(fl & SWP_NOMOVE)) {
            int mx = w->cr.l, my = w->cr.t;
            rt_msg_send(hwnd, WM_MOVE, 0, RT_MAKELONG(mx, my), true);
        }
        w = rt_wnd(hwnd);
        if (w && (!(fl & SWP_NOSIZE) || (fl & SWP_FRAMECHANGED))) {
            uint64_t type = w->maximized ? 2 : w->minimized ? 1 : 0;
            rt_msg_send(hwnd, WM_SIZE, type, RT_MAKELONG(w->cr.r - w->cr.l, w->cr.b - w->cr.t), true);
        }
        return 0;
    }
    case WM_NCHITTEST: return rt_def_nc_hittest(w, RT_GET_X_LPARAM(lp), RT_GET_Y_LPARAM(lp));
    case WM_SETCURSOR: return rt_def_set_cursor(w, lp);
    case WM_MOUSEACTIVATE: {
        if (rt_wnd_is_child(w)) {
            uint64_t r = rt_msg_send(w->parent, WM_MOUSEACTIVATE, wp, lp, unicode);
            if (r) return r;
        }
        return 1; /* MA_ACTIVATE */
    }
    case WM_CTLCOLORMSGBOX: case WM_CTLCOLOREDIT: case WM_CTLCOLORLISTBOX: case WM_CTLCOLORBTN:
    case WM_CTLCOLORDLG: case WM_CTLCOLORSCROLLBAR: case WM_CTLCOLORSTATIC:
        return rt_def_ctlcolor(msg, wp);
    case WM_SYSCOMMAND: return rt_def_sys_command(w, wp, lp);
    case WM_KEYDOWN: case WM_KEYUP: case WM_SYSKEYDOWN: case WM_SYSKEYUP: case WM_SYSCHAR:
        return rt_def_key(w, msg, wp, lp);
    case WM_NCLBUTTONDOWN: case WM_NCLBUTTONUP: case WM_NCLBUTTONDBLCLK: case WM_NCMOUSEMOVE:
        return rt_def_nc_mouse(w, msg, wp, lp);
    case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
        if (rt_wnd_is_child(w)) return rt_msg_send(w->parent, msg, wp, lp, unicode);
        return 0;
    case WM_CONTEXTMENU:
        if (rt_wnd_is_child(w)) return rt_msg_send(w->parent, msg, wp, lp, unicode);
        return 0;
    case WM_GETICON: return wp == 0 ? w->icon_small : w->icon_big;
    case WM_SETICON: { uint64_t old = wp == 0 ? w->icon_small : w->icon_big; if (wp == 0) w->icon_small = lp; else w->icon_big = lp; return old; }
    case WM_SETREDRAW:
        w->redraw_off = !wp;
        if (wp) rt_wnd_invalidate(w, NULL, true, true);
        return 0;
    case WM_SHOWWINDOW:
        /* With a reason in lParam (SW_PARENTCLOSING 1, SW_PARENTOPENING 3, from ShowOwnedPopups)
           an owned popup hides or shows itself; from ShowWindow (lParam 0) nothing more happens. */
        if (lp && w->owner && ((w->style & WS_VISIBLE) != 0) != (wp != 0)) rt_wnd_show(w, wp ? 4 : 0); /* SW_SHOWNOACTIVATE */
        return 0;
    case WM_QUERYENDSESSION: return 1;
    case WM_NOTIFYFORMAT: return w->unicode ? 2 : 1; /* NFR_UNICODE / NFR_ANSI */
    case WM_QUERYUISTATE: return w->ui_state;
    case WM_CHANGEUISTATE: case WM_UPDATEUISTATE: {
        uint16_t action = RT_LOWORD(wp), bits = RT_HIWORD(wp);
        if (action == 1) w->ui_state |= bits; else if (action == 2) w->ui_state &= ~(uint32_t)bits;
        return 0;
    }
    case WM_PRINTCLIENT: return 0;
    case 0x0317u: { /* WM_PRINT: draw the window into the DC in wParam */
        uint32_t fl = (uint32_t)lp;
        if ((fl & 0x1u) && !(w->style & WS_VISIBLE)) return 0;                /* PRF_CHECKVISIBLE */
        if (fl & 0x8u) rt_msg_send(hwnd, WM_ERASEBKGND, wp, 0, true);        /* PRF_ERASEBKGND */
        if (fl & 0x4u) rt_msg_send(hwnd, WM_PRINTCLIENT, wp, fl, true);      /* PRF_CLIENT */
        if (fl & 0x10u) {                                                     /* PRF_CHILDREN */
            /* bottom of the z-order first, each with the DC moved to its client origin */
            uint64_t kids[256]; RtRect at[256], box[256]; int n = 0;
            rt_wnd_lock();
            RtWnd *pw = rt_wnd(hwnd);
            for (int k = pw ? pw->first_child : -1; k >= 0 && n < 256; k = g_wnds[k].next_sibling) {
                if (!(g_wnds[k].style & WS_VISIBLE)) continue;
                kids[n] = g_wnds[k].hwnd; at[n] = g_wnds[k].cr; box[n] = g_wnds[k].wr; n++;
            }
            rt_wnd_unlock();
            for (int k = n - 1; k >= 0; k--) {
                rt_gdi_lock();
                RtDC *dc = rt_dc_get(wp);
                int saved = dc ? rt_gdi_save_dc(dc) : 0;
                if (dc) {
                    /* each child draws only inside its own rectangle, in device units */
                    RtRect r = rt_rect_offset(box[k], dc->st.vp_org_x, dc->st.vp_org_y);
                    if (dc->st.has_clip) rt_rgn_and_rect(&dc->st.clip, r);
                    else { rt_rgn_set_rect(&dc->st.clip, r); dc->st.has_clip = true; }
                    rt_dc_invalidate_clip(dc);
                    dc->st.vp_org_x += at[k].l; dc->st.vp_org_y += at[k].t;
                }
                rt_gdi_unlock();
                if (!saved) break;
                rt_msg_send(kids[k], 0x0317u, wp, fl, true);
                rt_gdi_lock();
                dc = rt_dc_get(wp);
                if (dc) rt_gdi_restore_dc(dc, saved);
                rt_gdi_unlock();
            }
        }
        /* shortcut: PRF_NONCLIENT and PRF_OWNED draw nothing (no frame, scroll bars or owned
           windows in the copy); draw the non-client area here when an app prints windows that
           have one. */
        return 0;
    }
    case WM_GETFONT: return 0;
    case WM_DROPFILES: return 0;
    case WM_HELP:
        if (rt_wnd_is_child(w)) return rt_msg_send(w->parent, msg, wp, lp, unicode);
        return 0;
    case WM_IME_SETCONTEXT: case WM_IME_NOTIFY: case WM_IME_STARTCOMPOSITION: case WM_IME_ENDCOMPOSITION: case WM_IME_COMPOSITION:
        return 0;
    case WM_IME_CHAR:
        rt_msg_send(hwnd, WM_CHAR, wp, lp, unicode);
        return 0;
    default:
        return 0;
    }
}

/* ---- window longs ---- */
#define GWL_WNDPROC (-4)
#define GWL_HINSTANCE (-6)
#define GWL_HWNDPARENT (-8)
#define GWL_STYLE (-16)
#define GWL_EXSTYLE (-20)
#define GWL_USERDATA (-21)
#define GWL_ID (-12)
#define DWL_MSGRESULT 0
#define DWL_DLGPROC 8
#define DWL_USER 16

/* 64-bit user32 keeps pointer-sized values out of GetWindowLong and SetWindowLong: the window
   procedure, the instance and the parent fail with ERROR_INVALID_INDEX there. */
static bool rt_wnd_long_index_bad(int idx, int size) {
#ifdef RT_ARCH_X86
    (void)idx; (void)size;
    return false;
#else
    return size == 4 && (idx == GWL_WNDPROC || idx == GWL_HINSTANCE || idx == GWL_HWNDPARENT);
#endif
}
static uint64_t rt_wnd_get_long(uint64_t hwnd, int idx, int size, bool unicode) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) { g_last_error = 1400; return 0; }
    if (rt_wnd_long_index_bad(idx, size)) { g_last_error = 1413; return 0; }
    if (idx >= 0) {
        if (idx + size > w->nextra) { g_last_error = 1413; return 0; } /* ERROR_INVALID_INDEX */
        uint64_t v = 0; memcpy(&v, w->extra + idx, (size_t)size);
        if (size == 4) v = (uint64_t)(int64_t)(int32_t)v;
        return v;
    }
    switch (idx) {
    case GWL_WNDPROC: (void)unicode; return w->proc;
    case GWL_HINSTANCE: return w->hinst;
    case GWL_HWNDPARENT: return rt_wnd_is_child(w) ? w->parent : w->owner;
    case GWL_STYLE: return w->style;
    case GWL_EXSTYLE: return w->exstyle;
    case GWL_USERDATA: return w->userdata;
    case GWL_ID: return rt_wnd_is_child(w) ? w->id : w->hmenu;
    default: g_last_error = 1413; return 0;
    }
}

static uint64_t rt_wnd_set_long(uint64_t hwnd, int idx, uint64_t val, int size, bool unicode) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) { g_last_error = 1400; return 0; }
    if (rt_wnd_long_index_bad(idx, size)) { g_last_error = 1413; return 0; }
    uint64_t old = 0;
    if (idx >= 0) {
        if (idx + size > w->nextra) { g_last_error = 1413; return 0; }
        memcpy(&old, w->extra + idx, (size_t)size);
        memcpy(w->extra + idx, &val, (size_t)size);
        if (size == 4) old = (uint64_t)(int64_t)(int32_t)old;
        g_last_error = 0;
        return old;
    }
    g_last_error = 0;
    switch (idx) {
    case GWL_WNDPROC:
        old = w->proc;
        w->proc = val;
        w->unicode = unicode;
        return old;
    case GWL_HINSTANCE: old = w->hinst; w->hinst = val; return old;
    case GWL_HWNDPARENT:
        if (rt_wnd_is_child(w)) { old = w->parent; return old; } /* use SetParent for children */
        old = w->owner; w->owner = val; return old;
    case GWL_STYLE: case GWL_EXSTYLE: {
        bool ex = idx == GWL_EXSTYLE;
        uint8_t ss[8]; uint32_t o32 = ex ? w->exstyle : w->style, n32 = (uint32_t)val;
        memcpy(ss, &o32, 4); memcpy(ss + 4, &n32, 4);
        rt_msg_send(hwnd, WM_STYLECHANGING, (uint64_t)(int64_t)idx, (uint64_t)(uintptr_t)ss, true);
        w = rt_wnd(hwnd);
        if (!w) return 0;
        memcpy(&n32, ss + 4, 4);
        old = o32;
        if (ex) w->exstyle = n32;
        else {
            /* WS_VISIBLE changes go through the style directly, as on Windows */
            w->style = n32;
        }
        rt_msg_send(hwnd, WM_STYLECHANGED, (uint64_t)(int64_t)idx, (uint64_t)(uintptr_t)ss, true);
        if (!rt_wnd_is_child(w)) rt_platform_set_frame(w);
        return old;
    }
    case GWL_USERDATA: old = w->userdata; w->userdata = val; return old;
    case GWL_ID:
        if (rt_wnd_is_child(w)) { old = w->id; w->id = val; } else { old = w->hmenu; w->hmenu = val; }
        return old;
    default: g_last_error = 1413; return 0;
    }
}

/* ---- properties ---- */
static RtProp *rt_prop_find(RtWnd *w, const uint16_t *name, uint16_t atom) {
    for (RtProp *p = w->props; p; p = p->next) {
        if (atom ? p->atom == atom : (p->name && rt_wcsicmp16(p->name, name) == 0)) return p;
    }
    return NULL;
}
static uint16_t rt_global_atom_find(const uint16_t *name); /* sys.c */
static bool rt_prop_set(uint64_t hwnd, const uint16_t *name, uint16_t atom, uint64_t data) {
    rt_wnd_lock();
    RtWnd *w = rt_wnd(hwnd);
    if (!w) { rt_wnd_unlock(); g_last_error = 1400; return false; }
    if (!atom && name) atom = rt_global_atom_find(name);
    RtProp *p = rt_prop_find(w, name, atom);
    if (!p) {
        p = (RtProp *)rt_gui_xalloc(sizeof(RtProp));
        p->atom = atom;
        if (!atom) p->name = rt_gui_wdup(name, -1);
        p->next = w->props;
        w->props = p;
    }
    p->data = data;
    rt_wnd_unlock();
    return true;
}
static uint64_t rt_prop_get(uint64_t hwnd, const uint16_t *name, uint16_t atom, bool remove) {
    rt_wnd_lock();
    RtWnd *w = rt_wnd(hwnd);
    if (!w) { rt_wnd_unlock(); return 0; }
    if (!atom && name) atom = rt_global_atom_find(name);
    uint64_t r = 0;
    RtProp **pp = &w->props;
    while (*pp) {
        RtProp *p = *pp;
        if (atom ? p->atom == atom : (p->name && rt_wcsicmp16(p->name, name) == 0)) {
            r = p->data;
            if (remove) { *pp = p->next; free(p->name); free(p); }
            break;
        }
        pp = &p->next;
    }
    rt_wnd_unlock();
    return r;
}

/* ---- enumeration ---- */
/* Snapshot of HWNDs, so callbacks may create or destroy windows. */
static int rt_wnd_children(uint64_t parent, uint64_t *out, int max, bool recursive) {
    int n = 0;
    rt_wnd_lock();
    RtWnd *p = rt_wnd(parent);
    int c = p ? p->first_child : -1;
    while (c >= 0 && n < max) {
        out[n++] = g_wnds[c].hwnd;
        if (recursive && g_wnds[c].first_child >= 0) {
            rt_wnd_unlock();
            n += rt_wnd_children(g_wnds[c].hwnd, out + n, max - n, true);
            rt_wnd_lock();
        }
        c = g_wnds[c].next_sibling;
    }
    rt_wnd_unlock();
    return n;
}
static int rt_wnd_toplevels(uint64_t *out, int max) {
    int n = 0;
    rt_wnd_lock();
    for (int c = g_first_top; c >= 0 && n < max; c = g_wnds[c].next_sibling) out[n++] = g_wnds[c].hwnd;
    rt_wnd_unlock();
    return n;
}

/* GetWindow */
static uint64_t rt_wnd_get_rel(uint64_t hwnd, int cmd) {
    rt_wnd_lock();
    RtWnd *w = rt_wnd(hwnd);
    uint64_t r = 0;
    if (!w) { rt_wnd_unlock(); g_last_error = 1400; return 0; }
    int head = rt_wnd_is_child(w) ? (rt_wnd(w->parent) ? rt_wnd(w->parent)->first_child : -1) : g_first_top;
    switch (cmd) {
    case 0: r = head >= 0 ? g_wnds[head].hwnd : 0; break;                              /* GW_HWNDFIRST */
    case 1: { int i = head; while (i >= 0 && g_wnds[i].next_sibling >= 0) i = g_wnds[i].next_sibling; r = i >= 0 ? g_wnds[i].hwnd : 0; break; } /* LAST */
    case 2: r = w->next_sibling >= 0 ? g_wnds[w->next_sibling].hwnd : 0; break;        /* GW_HWNDNEXT */
    case 3: r = w->prev_sibling >= 0 ? g_wnds[w->prev_sibling].hwnd : 0; break;        /* GW_HWNDPREV */
    case 4: r = w->owner; break;                                                        /* GW_OWNER */
    case 5: r = w->first_child >= 0 ? g_wnds[w->first_child].hwnd : 0; break;          /* GW_CHILD */
    case 6: {                                                                           /* GW_ENABLEDPOPUP */
        for (int i = 0; i < RT_MAX_WINDOWS && !r; i++) if (g_wnds[i].used && g_wnds[i].owner == hwnd && (g_wnds[i].style & WS_VISIBLE) && !(g_wnds[i].style & WS_DISABLED)) r = g_wnds[i].hwnd;
        break;
    }
    default: g_last_error = 87; break;
    }
    rt_wnd_unlock();
    return r;
}

/* The deepest visible, enabled-or-not child of `w` containing client point (x, y). */
static uint64_t rt_wnd_child_at(RtWnd *w, int x, int y, bool skip_invisible, bool skip_disabled, bool skip_transparent) {
    rt_wnd_lock();
    uint64_t r = 0;
    for (int c = w->first_child; c >= 0; c = g_wnds[c].next_sibling) {
        RtWnd *ch = &g_wnds[c];
        if (skip_invisible && !(ch->style & WS_VISIBLE)) continue;
        if (skip_disabled && (ch->style & WS_DISABLED)) continue;
        if (skip_transparent && (ch->exstyle & WS_EX_TRANSPARENT)) continue;
        if (rt_rect_has(ch->wr, x, y)) { r = ch->hwnd; break; }
    }
    rt_wnd_unlock();
    return r;
}
