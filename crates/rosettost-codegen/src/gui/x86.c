/* ============================ x86 guests: the 32-bit side of the GUI glue ============================
   Emitted only for 32-bit x86 guests, after the x86 runtime. The lowerings stay the Win64 ones;
   this file connects them to a guest whose pointers are 32-bit addresses in its arena and whose
   structures have 4-byte pointers and handles:

   - every API gets an adapter generated from its signature in rosettost-ir's x86_gui_sigs.in.
     Structure arguments (`t:<name>`) are converted by the RT_X86_GUI_CV converters below, the
     wParam and lParam of a message (`mw`, `ml`) by rt_x86_msg_in, and the few APIs that need
     more are RT_X86_GUI_ADAPTER functions at the end of this file;
   - messages the glue delivers to 32-bit window, dialog and subclass procedures go through
     rt_x86_call_msgproc, which gives the guest 32-bit copies of the structures they point to
     and copies back what the guest changed; hooks and other callbacks likewise;
   - built-in window procedures handed to the guest have guest addresses (see base.c), which
     rt_x86_gui_native_call runs when guest code calls one directly.

   The arena base is 4 GiB aligned (x86_bridge.rs), so the low 32 bits of a host pointer into
   the arena are its guest address. The glue allocates from the arena on x86, so its heap
   blocks (window text, controls' item text, converted strings) reach the guest by truncation;
   only memory outside the arena, the glue's stack and constants, is copied for the guest. */

/* ---- scratch memory for one call into the guest ----
   Copies the guest gets for the duration of a callback. Allocated from the arena (the glue's
   calloc), released by mark, so nested callbacks free only their own. */
static _Thread_local void **g_x86_scr;
static _Thread_local int g_x86_scr_n, g_x86_scr_cap;
static int rt_x86_scr_mark(void) { return g_x86_scr_n; }
static void *rt_x86_scr_alloc(size_t n) {
    if (g_x86_scr_n == g_x86_scr_cap) {
        int cap = g_x86_scr_cap ? g_x86_scr_cap * 2 : 16;
        void **nv = (void **)realloc(g_x86_scr, (size_t)cap * sizeof(void *));
        if (!nv) rt_trap("out of memory for x86 callback copies");
        g_x86_scr = nv; g_x86_scr_cap = cap;
    }
    void *p = rt_gui_xalloc(n);
    g_x86_scr[g_x86_scr_n++] = p;
    return p;
}
static void rt_x86_scr_release(int mark) {
    while (g_x86_scr_n > mark) free(g_x86_scr[--g_x86_scr_n]);
}

static bool rt_x86_is_host_ptr(uint64_t v) {
    /* not a guest-sized value and not in the arena: the glue's stack, its constants, AppKit */
    uint32_t hi = (uint32_t)(v >> 32);
    return hi != 0 && hi != 0xFFFFFFFFu && !rt_x86_in_arena(v);
}
static void rt_x86_warn_host_ptr(const char *what, uint32_t code) {
    static _Atomic int warned;
    if (warned++ < 8)
        fprintf(stderr, "[rosettost gui] x86: %s 0x%x points outside the guest's memory; the guest gets NULL\n", what, code);
}

/* A guest value read as a native pointer: guest addresses become host pointers; NULL, atoms
   and resource ids (below 64 KiB) and values like LPSTR_TEXTCALLBACK (-1) keep their meaning. */
static uint64_t rt_x86_gptr(uint32_t v) {
    if (v >= RT_X86_NULL_GUARD && v < RT_X86_ARENA_SIZE) return (uint64_t)(uintptr_t)(g_x86_mem + v);
    return (uint64_t)(int64_t)(int32_t)v;
}
/* A guest HINSTANCE: the image, a system DLL's handle (kernel32's, or kernel32's plus
   0x100 * (index + 1) for the others), or a value kept as it is (HINST_COMMCTRL is -1). */
static uint64_t rt_x86_ghmod(uint32_t v) {
    uint32_t d = v - RT_X86_K32_HMOD;
    if (v >= RT_X86_K32_HMOD && d < 0x10000u && d % 0x100u == 0) return rt_x86_hmod_in(v);
    return rt_x86_gptr(v);
}
static uint32_t rt_x86_nhmod(uint64_t v) {
    if (rt_x86_is_host_ptr(v)) return rt_x86_ptr_out(v); /* the pseudo-modules */
    return (uint32_t)v;
}

/* Bytes in a NUL-terminated string of `unit`-byte characters, terminator included. */
static size_t rt_x86_strbytes(const void *p, unsigned unit) {
    if (unit == 1) return strlen((const char *)p) + 1;
    return (rt_wcslen16((const uint16_t *)p) + 1) * 2;
}
/* A native string pointer as a guest address: arena strings by truncation, others copied into
   scratch when `scratch` allows it. */
static uint32_t rt_x86_str_out(uint64_t v, unsigned unit, bool scratch) {
    if (!rt_x86_is_host_ptr(v)) return (uint32_t)v;
    if (!scratch) { rt_x86_warn_host_ptr("a string in a structure", 0); return 0; }
    size_t n = rt_x86_strbytes((const void *)(uintptr_t)v, unit);
    void *c = rt_x86_scr_alloc(n);
    memcpy(c, (const void *)(uintptr_t)v, n);
    return rt_x86_va_of(c);
}

/* ---- structure layouts ----
   A descriptor lists a structure's fields with one letter each, so both layouts and the
   conversion follow from it:
     b w d q   1, 2, 4 and 8-byte values, copied (a count after the letter repeats it: d4 is a RECT)
     h         a handle: 4 bytes in the guest, 8 natively, sign-extended (HWND, HDC, HTREEITEM)
     z l       an unsigned (WPARAM, ULONG_PTR) / signed (LPARAM, LONG_PTR) pointer-sized value
     p         a data pointer: guest addresses become host pointers and back
     s u t     a narrow / UTF-16 / the call's character set string pointer: like p, and copied
               for the guest when it lies outside the arena
     o         a string pointer or an integer atom or resource id
     c         a code address (window procedure, hook): passed as it is
     m         an HINSTANCE
     S         a DWORD holding the structure's size (cbSize): each side gets its own
     ( ... )   a nested structure, aligned and padded as a whole
     [ ... ]   a nested structure packed to 1-byte alignment (#pragma pack(1))
   Fields are aligned to their size in both layouts (MSVC's default packing), and so is the
   structure's end. */
typedef struct { uint32_t gsize, nsize, galign, nalign; } RtX86Lay;

static unsigned rt_x86_count(const char **d) {
    unsigned n = 0;
    while (**d >= '0' && **d <= '9') n = n * 10 + (unsigned)(*(*d)++ - '0');
    return n ? n : 1;
}
static void rt_x86_field_size(char k, uint32_t *g, uint32_t *n) {
    switch (k) {
    case 'b': *g = *n = 1; return;
    case 'w': *g = *n = 2; return;
    case 'd': case 'S': *g = *n = 4; return;
    case 'q': *g = *n = 8; return;
    default: *g = 4; *n = 8; return; /* pointer-sized */
    }
}
static uint32_t rt_x86_align(uint32_t v, uint32_t a) { return (v + a - 1u) & ~(a - 1u); }

/* Layout of the fields from *d up to the closing bracket (or the end), *d left after it. */
static RtX86Lay rt_x86_layout(const char **d, bool packed) {
    RtX86Lay L = { 0, 0, 1, 1 };
    while (**d && **d != ')' && **d != ']') {
        char k = *(*d)++;
        RtX86Lay f;
        if (k == ' ') continue;
        if (k == '(' || k == '[') {
            f = rt_x86_layout(d, k == '[');
            if (**d) (*d)++;
            unsigned n = rt_x86_count(d);
            f.gsize *= n; f.nsize *= n;
        } else {
            unsigned n = rt_x86_count(d);
            uint32_t g, nn; rt_x86_field_size(k, &g, &nn);
            f.galign = g; f.nalign = nn; f.gsize = g * n; f.nsize = nn * n;
        }
        if (packed) f.galign = f.nalign = 1;
        L.gsize = rt_x86_align(L.gsize, f.galign) + f.gsize;
        L.nsize = rt_x86_align(L.nsize, f.nalign) + f.nsize;
        if (f.galign > L.galign) L.galign = f.galign;
        if (f.nalign > L.nalign) L.nalign = f.nalign;
    }
    L.gsize = rt_x86_align(L.gsize, L.galign);
    L.nsize = rt_x86_align(L.nsize, L.nalign);
    return L;
}
static RtX86Lay rt_x86_desc_layout(const char *d) { return rt_x86_layout(&d, false); }

enum { RT_X86_G2N, RT_X86_N2G };
typedef struct {
    int dir;
    bool unicode;      /* the character set of `t` and `o` strings */
    bool scratch;      /* N2G: strings outside the arena may be copied into scratch */
    const uint8_t *orig;   /* the destination as it was handed over: only fields whose source
                              differs from it are converted (NULL: all fields) */
    const uint8_t *src_orig;
    RtX86Lay top;
} RtX86Cv;

/* Convert one field `k` between guest bytes g and native bytes n. */
static void rt_x86_cv_field(RtX86Cv *cv, char k, uint8_t *g, uint8_t *n) {
    if (cv->dir == RT_X86_G2N) {
        uint32_t v; memcpy(&v, g, 4);
        uint64_t o;
        switch (k) {
        case 'b': n[0] = g[0]; return;
        case 'w': memcpy(n, g, 2); return;
        case 'd': memcpy(n, g, 4); return;
        case 'q': memcpy(n, g, 8); return;
        case 'S': { uint32_t s = cv->top.nsize; memcpy(n, &s, 4); return; }
        case 'h': case 'l': o = (uint64_t)(int64_t)(int32_t)v; break;
        case 'z': case 'c': o = v; break;
        case 'm': o = rt_x86_ghmod(v); break;
        default: o = rt_x86_gptr(v); break; /* p s u t o */
        }
        memcpy(n, &o, 8);
        return;
    }
    uint64_t v; memcpy(&v, n, k == 'b' ? 1 : k == 'w' ? 2 : (k == 'd' || k == 'S') ? 4 : 8);
    uint32_t o;
    switch (k) {
    case 'b': g[0] = n[0]; return;
    case 'w': memcpy(g, n, 2); return;
    case 'd': memcpy(g, n, 4); return;
    case 'q': memcpy(g, n, 8); return;
    case 'S': o = cv->top.gsize; break;
    case 'm': o = rt_x86_nhmod(v); break;
    case 'h': case 'l': case 'z': case 'c': o = (uint32_t)v; break;
    case 's': o = rt_x86_str_out(v, 1, cv->scratch); break;
    case 'u': o = rt_x86_str_out(v, 2, cv->scratch); break;
    case 't': o = rt_x86_str_out(v, cv->unicode ? 2u : 1u, cv->scratch); break;
    case 'o': o = (v >> 16) == 0 ? (uint32_t)v : rt_x86_str_out(v, cv->unicode ? 2u : 1u, cv->scratch); break;
    default: /* p */
        if (rt_x86_is_host_ptr(v)) { rt_x86_warn_host_ptr("a pointer in a structure", 0); o = 0; }
        else o = (uint32_t)v;
        break;
    }
    memcpy(g, &o, 4);
}

/* Walk the fields from *d, converting guest bytes g and native bytes n. */
static void rt_x86_cv_walk(RtX86Cv *cv, const char **d, bool packed, uint8_t *g, uint8_t *n) {
    uint32_t go = 0, no = 0;
    while (**d && **d != ')' && **d != ']') {
        char k = *(*d)++;
        if (k == ' ') continue;
        if (k == '(' || k == '[') {
            const char *body = *d;
            RtX86Lay f = rt_x86_layout(d, k == '[');
            if (**d) (*d)++;
            unsigned cnt = rt_x86_count(d);
            if (packed) f.galign = f.nalign = 1;
            go = rt_x86_align(go, f.galign); no = rt_x86_align(no, f.nalign);
            for (unsigned i = 0; i < cnt; i++) {
                const char *b = body;
                rt_x86_cv_walk(cv, &b, k == '[', g + go, n + no);
                go += f.gsize; no += f.nsize;
            }
            continue;
        }
        unsigned cnt = rt_x86_count(d);
        uint32_t gs, ns; rt_x86_field_size(k, &gs, &ns);
        if (!packed) { go = rt_x86_align(go, gs); no = rt_x86_align(no, ns); }
        for (unsigned i = 0; i < cnt; i++) {
            bool skip = false;
            if (cv->src_orig) {
                /* convert only what the other side changed */
                const uint8_t *src = cv->dir == RT_X86_G2N ? g + go : n + no;
                const uint8_t *was = cv->src_orig + (cv->dir == RT_X86_G2N ? (size_t)(g + go - cv->orig) : (size_t)(n + no - cv->orig));
                skip = memcmp(src, was, cv->dir == RT_X86_G2N ? gs : ns) == 0;
            }
            if (!skip) rt_x86_cv_field(cv, k, g + go, n + no);
            go += gs; no += ns;
        }
    }
}
/* Convert a whole structure. `src_orig` (optional) is a copy of the source as the other side
   got it: fields equal to it are left alone in the destination. */
static void rt_x86_cv_struct(const char *desc, int dir, uint8_t *g, uint8_t *n, const uint8_t *src_orig, bool unicode, bool scratch) {
    RtX86Cv cv = { dir, unicode, scratch, dir == RT_X86_G2N ? g : n, src_orig, rt_x86_desc_layout(desc) };
    const char *d = desc;
    rt_x86_cv_walk(&cv, &d, false, g, n);
}

/* ---- structure arguments of the generated adapters (`t:<name>`) ----
   The native buffer is twice the native size: its second half keeps the converted input, so
   the way back writes only the fields the lowering changed. */
enum { RT_X86_IN = 1, RT_X86_OUT = 2, RT_X86_INOUT = 3 };
static uint64_t rt_x86_api_struct_in(const char *desc, uint32_t nsize, int dir, bool unicode, uint32_t va, uint8_t *n) {
    if (!va) return 0;
    RtX86Lay L = rt_x86_desc_layout(desc);
    if (L.nsize != nsize) rt_trap("x86 GUI structure descriptor and size disagree");
    uint8_t *g = (uint8_t *)(uintptr_t)rt_x86_buf(va, L.gsize);
    memset(n, 0, 2 * (size_t)nsize);
    if (dir & RT_X86_IN) rt_x86_cv_struct(desc, RT_X86_G2N, g, n, NULL, unicode, false);
    else {
        /* output only: the size fields still tell the lowering which version it fills */
        const char *d = desc;
        if (*d == 'S') { uint32_t s = nsize; memcpy(n, &s, 4); }
    }
    memcpy(n + nsize, n, nsize);
    return (uint64_t)(uintptr_t)n;
}
static void rt_x86_api_struct_out(const char *desc, uint32_t nsize, int dir, bool unicode, const uint8_t *n, uint32_t va) {
    if (!(dir & RT_X86_OUT)) return;
    RtX86Lay L = rt_x86_desc_layout(desc);
    uint8_t *g = (uint8_t *)(uintptr_t)rt_x86_buf(va, L.gsize);
    /* in-out: only what changed; output only: everything */
    rt_x86_cv_struct(desc, RT_X86_N2G, g, (uint8_t *)n, (dir & RT_X86_IN) ? n + nsize : NULL, unicode, false);
}
#define RT_X86_GUI_CV(name, desc, nsize, dir, unicode) \
    enum { RT_X86_CV_NSIZE_##name = 2 * (nsize) }; \
    static const char rt_x86_desc_##name[] = desc; \
    static uint64_t rt_x86_cv_##name##_in(uint32_t va, uint8_t *n) { return rt_x86_api_struct_in(desc, nsize, dir, unicode, va, n); } \
    static void rt_x86_cv_##name##_out(const uint8_t *n, uint32_t va) { rt_x86_api_struct_out(desc, nsize, dir, unicode, n, va); }

/* The structures, with their Win64 size. A codegen test checks both sizes against the MinGW
   headers. */
#define RT_X86_D_MSG "hdzlddd"
#define RT_X86_D_WNDCLASS "dcddmhhhoo"
#define RT_X86_D_WNDCLASSEX "SdcddmhhhooH"
#define RT_X86_D_PAINTSTRUCT "hdd4ddb32"
#define RT_X86_D_CREATESTRUCT "pmhhd4dtod"
#define RT_X86_D_WINDOWPOS "hhd5"
#define RT_X86_D_NMHDR "(hzd)"
#define RT_X86_D_TVITEM_A "dhddsd4l"
#define RT_X86_D_TVITEM_W "dhddud4l"
#define RT_X86_D_TVITEMEX_A "dhddsd4lddhdd"
#define RT_X86_D_TVITEMEX_W "dhddud4lddhdd"
#define RT_X86_D_LVITEM_A "d5sddldddppd"
#define RT_X86_D_LVITEM_W "d5uddldddppd"
#define RT_X86_D_LVCOLUMN_A "d3sd7"
#define RT_X86_D_LVCOLUMN_W "d3ud7"
#define RT_X86_D_NMCUSTOMDRAW RT_X86_D_NMHDR "dhd4zdl"
#define RT_X86_D_OFN_A "Shmssddpdpdssdwwslcopdd"
#define RT_X86_D_OFN_W "Shmuuddpdpduudwwulcopdd"
#define RT_X86_D_MENUITEMINFO "Sd4hhhzpdh"
#define RT_X86_D_BITMAP "d4wwp"

RT_X86_GUI_CV(msgout, RT_X86_D_MSG, 48, RT_X86_OUT, false)
RT_X86_GUI_CV(msgin, RT_X86_D_MSG, 48, RT_X86_IN, false)
RT_X86_GUI_CV(msgio, RT_X86_D_MSG, 48, RT_X86_INOUT, false)
RT_X86_GUI_CV(wca, RT_X86_D_WNDCLASS, 72, RT_X86_IN, false)
RT_X86_GUI_CV(wcw, RT_X86_D_WNDCLASS, 72, RT_X86_IN, true)
RT_X86_GUI_CV(wcxa, RT_X86_D_WNDCLASSEX, 80, RT_X86_IN, false)
RT_X86_GUI_CV(wcxw, RT_X86_D_WNDCLASSEX, 80, RT_X86_IN, true)
RT_X86_GUI_CV(wcouta, RT_X86_D_WNDCLASS, 72, RT_X86_OUT, false)
RT_X86_GUI_CV(wcoutw, RT_X86_D_WNDCLASS, 72, RT_X86_OUT, true)
RT_X86_GUI_CV(wcxouta, RT_X86_D_WNDCLASSEX, 80, RT_X86_INOUT, false)
RT_X86_GUI_CV(wcxoutw, RT_X86_D_WNDCLASSEX, 80, RT_X86_INOUT, true)
RT_X86_GUI_CV(psout, RT_X86_D_PAINTSTRUCT, 72, RT_X86_OUT, false)
RT_X86_GUI_CV(psin, RT_X86_D_PAINTSTRUCT, 72, RT_X86_IN, false)
RT_X86_GUI_CV(mbpa, "Shmssdozcd", 80, RT_X86_IN, false)
RT_X86_GUI_CV(mbpw, "Shmuudozcd", 80, RT_X86_IN, true)
RT_X86_GUI_CV(ofna, RT_X86_D_OFN_A, 152, RT_X86_INOUT, false)
RT_X86_GUI_CV(ofnw, RT_X86_D_OFN_W, 152, RT_X86_INOUT, true)
RT_X86_GUI_CV(cfa, "Shhpdddlcomsw2dd", 104, RT_X86_INOUT, false)
RT_X86_GUI_CV(cfw, "Shhpdddlcomuw2dd", 104, RT_X86_INOUT, true)
RT_X86_GUI_CV(cc, "Shhdpdlco", 72, RT_X86_INOUT, false)
RT_X86_GUI_CV(miia, RT_X86_D_MENUITEMINFO, 80, RT_X86_INOUT, false)
RT_X86_GUI_CV(miiw, RT_X86_D_MENUITEMINFO, 80, RT_X86_INOUT, true)
RT_X86_GUI_CV(flashw, "Shd3", 32, RT_X86_IN, false)
RT_X86_GUI_CV(iconinfo, "d3hh", 32, RT_X86_OUT, false)
RT_X86_GUI_CV(iconinfoin, "d3hh", 32, RT_X86_IN, false)
RT_X86_GUI_CV(gcpw, "Sp6dd", 64, RT_X86_INOUT, true)
RT_X86_GUI_CV(bitmapin, RT_X86_D_BITMAP, 32, RT_X86_IN, false)
RT_X86_GUI_CV(logbrush, "ddz", 16, RT_X86_IN, false)
RT_X86_GUI_CV(tbbuttons, "ddbbzl", 32, RT_X86_IN, false)

/* ---- window messages ----
   What a message's wParam or lParam points to, so it can cross between the guest's 32-bit
   view and the glue's. */
enum {
    RT_XL_VAL,     /* a value (or no pointer the receiver follows) */
    RT_XL_STRUCT,  /* a structure with a descriptor */
    RT_XL_STR,     /* a string in the message's character set */
    RT_XL_BUF,     /* a text buffer of wParam characters the receiver fills */
    RT_XL_RAW,     /* `size` bytes laid out the same on both sides */
    RT_XL_PTR,     /* memory laid out the same, of a size the message doesn't give */
    RT_XL_NCCALC,  /* NCCALCSIZE_PARAMS and the WINDOWPOS it points to */
    RT_XL_ARRAY,   /* `size` structures with descriptor `desc`, one after the other */
    RT_XL_ITEMRECT, /* TVM_GETITEMRECT: a HTREEITEM in, the RECT over it out */
};
typedef struct { uint8_t kind, dir; uint8_t unicode; uint32_t size; const char *desc; } RtX86MsgLay;
static RtX86MsgLay rt_x86_lay(uint8_t kind, uint8_t dir, uint32_t size, const char *desc) {
    RtX86MsgLay l = { kind, dir, 0, size, desc };
    return l;
}
#define RT_XLV rt_x86_lay(RT_XL_VAL, 0, 0, NULL)
#define RT_XLS(desc, dir) rt_x86_lay(RT_XL_STRUCT, (dir), 0, (desc))
#define RT_XLR(n, dir) rt_x86_lay(RT_XL_RAW, (dir), (n), NULL)
#define RT_XLP rt_x86_lay(RT_XL_PTR, RT_X86_INOUT, 0, NULL)
#define RT_XLT rt_x86_lay(RT_XL_STR, RT_X86_IN, 0, NULL)

/* The built-in control family of a window, for messages above WM_USER whose meaning depends
   on the class. */
enum { RT_XC_NONE, RT_XC_TREE, RT_XC_LIST, RT_XC_HEADER, RT_XC_TAB, RT_XC_TOOLBAR, RT_XC_STATUS,
       RT_XC_TIPS, RT_XC_UPDOWN, RT_XC_PROGRESS, RT_XC_TRACKBAR, RT_XC_REBAR, RT_XC_RICHEDIT };
static bool rt_x86_name_is(const uint16_t *n, const char *s) {
    for (; *s; n++, s++) {
        uint16_t a = *n, b = (uint8_t)*s;
        if (a >= 'a' && a <= 'z') a -= 32;
        if (b >= 'a' && b <= 'z') b -= 32;
        if (a != b) return false;
    }
    return *n == 0;
}
static int rt_x86_ctl_of(uint64_t hwnd) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w || w->cls < 0) return RT_XC_NONE;
    const uint16_t *n = g_classes[w->cls].name;
    static const struct { const char *name; int kind; } k[] = {
        { "SysTreeView32", RT_XC_TREE }, { "SysListView32", RT_XC_LIST }, { "SysHeader32", RT_XC_HEADER },
        { "SysTabControl32", RT_XC_TAB }, { "ToolbarWindow32", RT_XC_TOOLBAR }, { "msctls_statusbar32", RT_XC_STATUS },
        { "tooltips_class32", RT_XC_TIPS }, { "msctls_updown32", RT_XC_UPDOWN }, { "msctls_progress32", RT_XC_PROGRESS },
        { "msctls_trackbar32", RT_XC_TRACKBAR }, { "ReBarWindow32", RT_XC_REBAR }, { "RichEdit20W", RT_XC_RICHEDIT },
        { "RichEdit20A", RT_XC_RICHEDIT }, { "RICHEDIT50W", RT_XC_RICHEDIT },
    };
    for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); i++) if (rt_x86_name_is(n, k[i].name)) return k[i].kind;
    return RT_XC_NONE;
}

/* The structure a WM_NOTIFY with `code` from window `from` carries. Unknown codes get their
   NMHDR converted and nothing after it. */
static const char *rt_x86_notify_desc(uint32_t code, uint64_t from) {
    int32_t c = (int32_t)code;
    int k = rt_x86_ctl_of(from);
    switch (c) {
    /* tree view: NMTREEVIEW, NMTVDISPINFO, NMTVKEYDOWN, NMTVGETINFOTIP */
    case -401: case -402: case -405: case -406: case -407: case -408: case -409:
        return RT_X86_D_NMHDR "d(" RT_X86_D_TVITEM_A ")(" RT_X86_D_TVITEM_A ")dd";
    case -450: case -451: case -454: case -455: case -456: case -457: case -458: case -415:
        return RT_X86_D_NMHDR "d(" RT_X86_D_TVITEM_W ")(" RT_X86_D_TVITEM_W ")dd";
    case -403: case -404: case -410: case -411: return RT_X86_D_NMHDR "(" RT_X86_D_TVITEM_A ")";
    case -452: case -453: case -459: case -460: return RT_X86_D_NMHDR "(" RT_X86_D_TVITEM_W ")";
    case -412: return "[" RT_X86_D_NMHDR "wd]";
    case -413: return RT_X86_D_NMHDR "sdhl";
    case -414: return RT_X86_D_NMHDR "udhl";
    /* list view: NMLISTVIEW, NMITEMACTIVATE, NMLVDISPINFO, NMLVKEYDOWN, NMLVFINDITEM,
       NMLVCACHEHINT, NMLVGETINFOTIP, NMLVSCROLL */
    case -100: case -101: case -102: case -103: case -104: case -108: case -109: case -111: case -121:
        return RT_X86_D_NMHDR "d7l";
    case -114: return RT_X86_D_NMHDR "d7ld";
    case -105: case -106: case -150: case -151: return RT_X86_D_NMHDR "(" RT_X86_D_LVITEM_A ")";
    case -175: case -176: case -177: case -178: return RT_X86_D_NMHDR "(" RT_X86_D_LVITEM_W ")";
    case -155: return "[" RT_X86_D_NMHDR "wd]";
    case -152: return RT_X86_D_NMHDR "d(dslddd)";
    case -179: return RT_X86_D_NMHDR "d(dulddd)";
    case -113: case -180: case -181: return RT_X86_D_NMHDR "dd";
    case -157: return RT_X86_D_NMHDR "dsdddl";
    case -158: return RT_X86_D_NMHDR "dudddl";
    /* tab control: NMTCKEYDOWN */
    case -550: return "[" RT_X86_D_NMHDR "wd]";
    /* tooltips: NMTTDISPINFO */
    case -520: return RT_X86_D_NMHDR "sb80mdl";
    case -530: return RT_X86_D_NMHDR "uw80mdl";
    /* toolbar: NMTOOLBAR, NMTBHOTITEM, NMTBDISPINFO, NMTBGETINFOTIP; up-down: NMUPDOWN
       (UDN_DELTAPOS has TBN_SAVE's code) */
    case -700: case -701: case -702: case -706: case -707: case -710: case -714: case -715:
        return RT_X86_D_NMHDR "d(ddbbzl)dsd4";
    case -720: return RT_X86_D_NMHDR "d(ddbbzl)dud4";
    case -713: return RT_X86_D_NMHDR "ddd";
    case -716: return RT_X86_D_NMHDR "ddzdsd";
    case -717: return RT_X86_D_NMHDR "ddzdud";
    case -718: return RT_X86_D_NMHDR "sddl";
    case -719: return RT_X86_D_NMHDR "uddl";
    case -722: return k == RT_XC_UPDOWN ? RT_X86_D_NMHDR "dd" : RT_X86_D_NMHDR;
    /* generic codes, whose structure depends on the control */
    case -2: case -3: case -5: case -6: case -17:
        if (k == RT_XC_LIST) return RT_X86_D_NMHDR "d7ld"; /* NMITEMACTIVATE */
        if (k == RT_XC_TOOLBAR || k == RT_XC_STATUS) return RT_X86_D_NMHDR "zzddl"; /* NMMOUSE */
        return RT_X86_D_NMHDR;
    case -12: /* NM_CUSTOMDRAW */
        if (k == RT_XC_TREE) return RT_X86_D_NMCUSTOMDRAW "ddd";
        if (k == RT_XC_LIST) return RT_X86_D_NMCUSTOMDRAW "d9d4d";
        if (k == RT_XC_TOOLBAR) return RT_X86_D_NMCUSTOMDRAW "hhhd6d4ddd";
        return RT_X86_D_NMCUSTOMDRAW;
    case -15: return RT_X86_D_NMHDR "dd";   /* NM_KEYDOWN: NMKEY */
    case -18: return RT_X86_D_NMHDR "ddd";  /* NM_CHAR: NMCHAR */
    case -19: return RT_X86_D_NMHDR "h";    /* NM_TOOLTIPSCREATED */
    default: break;
    }
    return RT_X86_D_NMHDR;
}

/* The layout of lParam (lp = true) or wParam of `msg` sent to `hwnd`. For WM_NOTIFY the
   caller fills in the structure from the code. */
static RtX86MsgLay rt_x86_msg_layout(uint64_t hwnd, uint32_t msg, uint64_t wp, bool lp, bool unicode) {
    RtX86MsgLay l = RT_XLV;
    l.unicode = unicode;
    if (!lp) {
        switch (msg) {
        case 0x00B0u: case 0x0140u: /* EM_GETSEL, CB_GETEDITSEL: DWORD *start */
        case 0x00E3u: /* SBM_GETRANGE: int *min */
            l = RT_XLR(4, RT_X86_OUT); break;
        default: break;
        }
        l.unicode = unicode;
        return l;
    }
    switch (msg) {
    case WM_CREATE: case WM_NCCREATE: l = RT_XLS(RT_X86_D_CREATESTRUCT, RT_X86_INOUT); break;
    case WM_NCCALCSIZE: l = wp ? rt_x86_lay(RT_XL_NCCALC, RT_X86_INOUT, 0, NULL) : RT_XLR(16, RT_X86_INOUT); break;
    case WM_WINDOWPOSCHANGING: case WM_WINDOWPOSCHANGED: l = RT_XLS(RT_X86_D_WINDOWPOS, RT_X86_INOUT); break;
    case WM_GETMINMAXINFO: l = RT_XLR(40, RT_X86_INOUT); break;
    case WM_SIZING: case WM_MOVING: case WM_DPICHANGED: l = RT_XLR(16, RT_X86_INOUT); break;
    case WM_STYLECHANGING: case WM_STYLECHANGED: l = RT_XLR(8, RT_X86_INOUT); break;
    case WM_SETTEXT: case WM_SETTINGCHANGE: case 0x001Bu /* WM_DEVMODECHANGE */: l = RT_XLT; break;
    case WM_GETTEXT: l = rt_x86_lay(RT_XL_BUF, RT_X86_OUT, 0, NULL); break;
    case WM_DRAWITEM: l = RT_XLS("d5hhd4z", RT_X86_IN); break;
    case WM_MEASUREITEM: l = RT_XLS("d5z", RT_X86_INOUT); break;
    case WM_DELETEITEM: l = RT_XLS("d3hz", RT_X86_IN); break;
    case WM_COMPAREITEM: l = RT_XLS("ddhdzdzd", RT_X86_IN); break;
    case WM_HELP: l = RT_XLS("Sddhzdd", RT_X86_IN); break;
    case WM_GETDLGCODE: l = RT_XLS(RT_X86_D_MSG, RT_X86_IN); break;
    case 0x004Au /* WM_COPYDATA */: l = RT_XLS("zdp", RT_X86_IN); break;
    case WM_NOTIFY: l = RT_XLS(RT_X86_D_NMHDR, RT_X86_INOUT); break;
    case 0x0220u: l = RT_XLS("otmd5l", RT_X86_IN); break; /* WM_MDICREATE: MDICREATESTRUCT */
    case 0x0229u: l = RT_XLR(4, RT_X86_OUT); break; /* WM_MDIGETACTIVE: BOOL *maximized */
    /* edit controls */
    case 0x00B0u: case 0x0140u: case 0x00E3u: l = RT_XLR(4, RT_X86_OUT); break; /* EM_GETSEL, CB_GETEDITSEL, SBM_GETRANGE: *end */
    case 0x00B2u: l = RT_XLR(16, RT_X86_OUT); break; /* EM_GETRECT */
    case 0x00B3u: case 0x00B4u: l = RT_XLR(16, RT_X86_IN); break; /* EM_SETRECT(NP) */
    case 0x00C2u: l = RT_XLT; break; /* EM_REPLACESEL */
    case 0x00C4u: l = RT_XLP; break; /* EM_GETLINE: buffer sized by its first WORD */
    case 0x00CBu: l = RT_XLP; break; /* EM_SETTABSTOPS */
    /* list boxes and combo boxes: strings, or item data in owner-drawn lists without strings
       (translated either way: truncating gives the value back) */
    case 0x0180u: case 0x0181u: case 0x018Cu: case 0x018Fu: case 0x01A2u: /* LB_ADD/INSERT/SELECT/FIND/FINDSTRINGEXACT */
    case 0x0143u: case 0x014Au: case 0x014Cu: case 0x014Du: case 0x0158u: /* CB_ add, insert, find, select, findexact */
    case 0x018Du: case 0x0145u: case 0x0196u: /* LB_DIR, CB_DIR, LB_ADDFILE */
        l = RT_XLP; break;
    case 0x0189u: case 0x0148u: l = RT_XLP; break; /* LB_GETTEXT, CB_GETLBTEXT: buffer */
    case 0x0191u: case 0x0192u: l = RT_XLP; break; /* LB_GETSELITEMS, LB_SETTABSTOPS: int arrays */
    case 0x0198u: case 0x0152u: l = RT_XLR(16, RT_X86_OUT); break; /* LB_GETITEMRECT, CB_GETDROPPEDCONTROLRECT */
    case 0x0164u: l = RT_XLS("Sd4d4dhhh", RT_X86_INOUT); break; /* CB_GETCOMBOBOXINFO */
    /* scroll bars */
    case 0x00E9u: l = RT_XLR(28, RT_X86_IN); break; /* SBM_SETSCROLLINFO */
    case 0x00EAu: l = RT_XLR(28, RT_X86_INOUT); break; /* SBM_GETSCROLLINFO */
    case 0x00EBu: l = RT_XLR(60, RT_X86_INOUT); break; /* SBM_GETSCROLLBARINFO */
    default: break;
    }
    if (msg == g_draglist_msg && g_draglist_msg) l = RT_XLS("dh(dd)", RT_X86_IN);
    if (msg >= WM_USER && msg < 0x8000u) {
        switch (rt_x86_ctl_of(hwnd)) {
        case RT_XC_TREE:
            switch (msg) {
            case 0x1100u: l = RT_XLS("hh(" RT_X86_D_TVITEMEX_A ")", RT_X86_IN); break; /* TVM_INSERTITEMA */
            case 0x1132u: l = RT_XLS("hh(" RT_X86_D_TVITEMEX_W ")", RT_X86_IN); break;
            case 0x110Cu: case 0x110Du: l = RT_XLS(RT_X86_D_TVITEMEX_A, RT_X86_INOUT); break; /* TVM_GET/SETITEMA */
            case 0x113Eu: case 0x113Fu: l = RT_XLS(RT_X86_D_TVITEMEX_W, RT_X86_INOUT); break;
            case 0x1104u: l = rt_x86_lay(RT_XL_ITEMRECT, RT_X86_INOUT, 16, NULL); break; /* TVM_GETITEMRECT */
            case 0x1111u: l = RT_XLS("dddh", RT_X86_INOUT); break; /* TVM_HITTEST: TVHITTESTINFO */
            case 0x1115u: l = RT_XLS("hcl", RT_X86_IN); break; /* TVM_SORTCHILDRENCB: TVSORTCB */
            case 0x1117u: case 0x1140u: l = RT_XLP; break; /* TVM_GETISEARCHSTRING */
            default: break;
            }
            break;
        case RT_XC_LIST:
            switch (msg) {
            case 0x1005u: case 0x1006u: case 0x1007u: case 0x102Du: case 0x102Eu: /* LVM_GET/SET/INSERTITEMA, GETITEMTEXTA, SETITEMTEXTA */
                l = RT_XLS(RT_X86_D_LVITEM_A, msg == 0x1005u || msg == 0x102Du ? RT_X86_INOUT : RT_X86_IN); break;
            case 0x104Bu: case 0x104Cu: case 0x104Du: case 0x1073u: case 0x1074u:
                l = RT_XLS(RT_X86_D_LVITEM_W, msg == 0x104Bu || msg == 0x1073u ? RT_X86_INOUT : RT_X86_IN); break;
            case 0x1019u: case 0x101Au: case 0x101Bu: /* LVM_GET/SET/INSERTCOLUMNA */
                l = RT_XLS(RT_X86_D_LVCOLUMN_A, msg == 0x1019u ? RT_X86_INOUT : RT_X86_IN); break;
            case 0x105Fu: case 0x1060u: case 0x1061u:
                l = RT_XLS(RT_X86_D_LVCOLUMN_W, msg == 0x105Fu ? RT_X86_INOUT : RT_X86_IN); break;
            case 0x100Du: l = RT_XLS("dslddd", RT_X86_IN); break; /* LVM_FINDITEMA: LVFINDINFO */
            case 0x1053u: l = RT_XLS("dulddd", RT_X86_IN); break;
            case 0x1012u: case 0x1039u: l = RT_XLR(24, RT_X86_INOUT); break; /* LVM_HITTEST, SUBITEMHITTEST */
            case 0x100Eu: case 0x1038u: case 0x1010u: case 0x1029u: l = RT_XLR(16, RT_X86_INOUT); break; /* item/subitem rect, position, view rect */
            case 0x102Bu: case 0x103Bu: case 0x103Au: l = RT_XLP; break; /* LVM_SORTITEMS... column order arrays */
            case 0x1011u: case 0x1057u: l = RT_XLT; break; /* LVM_GETSTRINGWIDTHA/W */
            default: break;
            }
            break;
        case RT_XC_TAB:
            switch (msg) {
            case 0x1305u: case 0x1306u: case 0x1307u: l = RT_XLS("d3sddl", msg == 0x1305u ? RT_X86_INOUT : RT_X86_IN); break; /* TCM_GET/SET/INSERTITEMA */
            case 0x133Cu: case 0x133Du: case 0x133Eu: l = RT_XLS("d3uddl", msg == 0x133Cu ? RT_X86_INOUT : RT_X86_IN); break;
            case 0x130Au: case 0x1328u: l = RT_XLR(16, RT_X86_INOUT); break; /* TCM_GETITEMRECT, ADJUSTRECT */
            case 0x130Du: l = RT_XLR(12, RT_X86_INOUT); break; /* TCM_HITTEST */
            default: break;
            }
            break;
        case RT_XC_TOOLBAR:
            switch (msg) {
            case WM_USER + 20: case WM_USER + 68: /* TB_ADDBUTTONSA/W: wParam TBBUTTONs */
                l = rt_x86_lay(RT_XL_ARRAY, RT_X86_IN, (uint32_t)wp, "ddbbzl"); break;
            case WM_USER + 21: case WM_USER + 67: l = RT_XLS("ddbbzl", RT_X86_IN); break; /* TB_INSERTBUTTONA/W: one TBBUTTON */
            case WM_USER + 23: l = RT_XLS("ddbbzl", RT_X86_OUT); break; /* TB_GETBUTTON */
            case WM_USER + 19: l = RT_XLS("mz", RT_X86_IN); break; /* TB_ADDBITMAP: TBADDBITMAP */
            case WM_USER + 29: case WM_USER + 51: case WM_USER + 99: l = RT_XLR(16, RT_X86_OUT); break; /* TB_GETITEMRECT, GETRECT, GETITEMDROPDOWNRECT */
            case WM_USER + 28: case WM_USER + 76: l = RT_XLP; break; /* TB_ADDSTRINGA/W */
            case WM_USER + 65: case WM_USER + 63: l = RT_XLS("Sddddhddsd", msg == WM_USER + 65 ? RT_X86_INOUT : RT_X86_IN); break; /* TB_GET/SETBUTTONINFOW */
            case WM_USER + 69: l = RT_XLR(8, RT_X86_IN); break; /* TB_HITTEST */
            default: break;
            }
            break;
        case RT_XC_STATUS:
            switch (msg) {
            case WM_USER + 1: case WM_USER + 11: l = RT_XLT; break; /* SB_SETTEXTA/W */
            case WM_USER + 2: case WM_USER + 13: l = RT_XLP; break; /* SB_GETTEXTA/W */
            case WM_USER + 4: case WM_USER + 6: l = RT_XLP; break; /* SB_SETPARTS, SB_GETPARTS */
            case WM_USER + 7: l = RT_XLP; break; /* SB_GETBORDERS */
            case WM_USER + 10: l = RT_XLR(16, RT_X86_OUT); break; /* SB_GETRECT */
            case WM_USER + 16: case WM_USER + 17: l = RT_XLT; break; /* SB_SETTIPTEXTA/W */
            default: break;
            }
            break;
        case RT_XC_TIPS:
            switch (msg) {
            case WM_USER + 4: case WM_USER + 5: case WM_USER + 8: case WM_USER + 9: case WM_USER + 10: case WM_USER + 11: case WM_USER + 12:
            case WM_USER + 13: case WM_USER + 14: case WM_USER + 50: case WM_USER + 51: case WM_USER + 52: case WM_USER + 53: case WM_USER + 54:
            case WM_USER + 56: case WM_USER + 57: case WM_USER + 58: case WM_USER + 59: {
                /* the TTM_ messages that take a TTTOOLINFO */
                bool w = msg >= WM_USER + 50;
                l = RT_XLS(w ? "Sdhzd4mulp" : "Sdhzd4mslp", RT_X86_INOUT);
                break;
            }
            default: break;
            }
            break;
        case RT_XC_UPDOWN:
            if (msg == WM_USER + 108 || msg == WM_USER + 107) l = RT_XLP; /* UDM_GETRANGE32 / SETACCEL: *int, UDACCEL[] */
            break;
        case RT_XC_TRACKBAR:
            if (msg == WM_USER + 25 || msg == WM_USER + 26) l = RT_XLR(16, RT_X86_OUT); /* TBM_GETTHUMBRECT, GETCHANNELRECT */
            break;
        default: break;
        }
    }
    l.unicode = unicode;
    return l;
}

/* ---- messages from the guest into the glue ---- */
#define RT_X86_MSG_BUF 512
typedef struct {
    uint32_t msg;
    uint32_t g[2];         /* the guest's wParam, lParam */
    uint64_t n[2];         /* what the glue gets */
    RtX86MsgLay lay[2];
    const char *desc[2];
    uint8_t buf[2][2 * RT_X86_MSG_BUF];  /* native copy, then the converted input */
    uint8_t *heap[2];      /* an array too large for buf, freed by rt_x86_msg_in_done */
} RtX86Msg;

static void rt_x86_msg_in_one(RtX86Msg *m, int i) {
    uint32_t v = m->g[i];
    RtX86MsgLay *l = &m->lay[i];
    m->n[i] = i ? (uint64_t)(int64_t)(int32_t)v : (uint64_t)v;
    m->desc[i] = NULL;
    m->heap[i] = NULL;
    if (l->kind == RT_XL_VAL || v < RT_X86_NULL_GUARD || v >= RT_X86_ARENA_SIZE) return;
    uint8_t *nb = m->buf[i];
    switch (l->kind) {
    case RT_XL_ARRAY: {
        /* each guest record to a native one, at the native stride */
        RtX86Lay L = rt_x86_desc_layout(l->desc);
        uint8_t *g = (uint8_t *)(uintptr_t)rt_x86_buf(v, (uint64_t)L.gsize * l->size); /* all inside the arena */
        uint64_t total = (uint64_t)L.nsize * l->size;
        if (total > RT_X86_MSG_BUF) nb = m->heap[i] = (uint8_t *)rt_gui_xalloc((size_t)total);
        else memset(nb, 0, (size_t)total);
        for (uint32_t k = 0; k < l->size; k++)
            rt_x86_cv_struct(l->desc, RT_X86_G2N, g + (size_t)k * L.gsize, nb + (size_t)k * L.nsize, NULL, l->unicode, false);
        m->n[i] = (uint64_t)(uintptr_t)nb;
        return;
    }
    case RT_XL_ITEMRECT: {
        /* the guest's 4-byte handle widened to the native one; the native RECT is laid out
           like the guest's */
        memset(nb, 0, 16);
        uint64_t item = (uint64_t)(int64_t)(int32_t)rd32_x86(v);
        memcpy(nb, &item, 8);
        memcpy(nb + RT_X86_MSG_BUF, nb, 16);
        m->n[i] = (uint64_t)(uintptr_t)nb;
        return;
    }
    case RT_XL_STRUCT: {
        const char *d = l->desc;
        if (m->msg == WM_NOTIFY && i == 1) {
            uint32_t from = rd32_x86(v), code = rd32_x86(v + 8u);
            d = rt_x86_notify_desc(code, (uint64_t)(int64_t)(int32_t)from);
        }
        RtX86Lay L = rt_x86_desc_layout(d);
        if (L.nsize > RT_X86_MSG_BUF) rt_trap("x86 message structure too large");
        uint8_t *g = (uint8_t *)(uintptr_t)rt_x86_buf(v, L.gsize);
        memset(nb, 0, L.nsize);
        rt_x86_cv_struct(d, RT_X86_G2N, g, nb, NULL, l->unicode, false);
        memcpy(nb + RT_X86_MSG_BUF, nb, L.nsize);
        m->desc[i] = d;
        m->n[i] = (uint64_t)(uintptr_t)nb;
        return;
    }
    case RT_XL_NCCALC: {
        /* NCCALCSIZE_PARAMS { RECT rgrc[3]; WINDOWPOS *lppos }: 52 bytes in the guest, 56
           natively; the WINDOWPOS follows it in the same buffer */
        uint8_t *g = (uint8_t *)rt_x86_ptr(v, 52);
        memset(nb, 0, 96);
        memcpy(nb, g, 48);
        uint32_t wpos; memcpy(&wpos, g + 48, 4);
        if (wpos) {
            rt_x86_cv_struct(RT_X86_D_WINDOWPOS, RT_X86_G2N, (uint8_t *)rt_x86_ptr(wpos, 28), nb + 56, NULL, false, false);
            uint64_t np = (uint64_t)(uintptr_t)(nb + 56); memcpy(nb + 48, &np, 8);
        }
        memcpy(nb + RT_X86_MSG_BUF, nb, 96);
        m->n[i] = (uint64_t)(uintptr_t)nb;
        return;
    }
    default:
        /* the same layout: the guest's memory is the glue's */
        m->n[i] = (uint64_t)(uintptr_t)(g_x86_mem + v);
        return;
    }
}
static void rt_x86_msg_in(RtX86Msg *m, uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp) {
    m->msg = msg;
    m->g[0] = wp; m->g[1] = lp;
    uint64_t h = (uint64_t)(int64_t)(int32_t)hwnd;
    m->lay[0] = rt_x86_msg_layout(h, msg, wp, false, false);
    m->lay[1] = rt_x86_msg_layout(h, msg, wp, true, false);
    rt_x86_msg_in_one(m, 0);
    rt_x86_msg_in_one(m, 1);
    /* TB_BUTTONSTRUCTSIZE: the guest's 20-byte TBBUTTON arrives as the native 32-byte one */
    if (msg == WM_USER + 30 && wp == 20 && rt_x86_ctl_of(h) == RT_XC_TOOLBAR) m->n[0] = 32;
}
/* After the glue handled the message: what it wrote goes back into the guest's structures. */
static void rt_x86_msg_in_done(RtX86Msg *m) {
    for (int i = 0; i < 2; i++) {
        RtX86MsgLay *l = &m->lay[i];
        uint8_t *nb = m->buf[i];
        free(m->heap[i]);
        m->heap[i] = NULL;
        if (!(l->dir & RT_X86_OUT)) continue;
        uint32_t v = m->g[i];
        if (l->kind == RT_XL_ITEMRECT && m->n[i] == (uint64_t)(uintptr_t)nb) {
            /* the RECT, unless the receiver wrote nothing */
            if (memcmp(nb, nb + RT_X86_MSG_BUF, 16) != 0) memcpy(rt_x86_ptr(v, 16), nb, 16);
            continue;
        }
        if (l->kind == RT_XL_STRUCT && m->desc[i]) {
            RtX86Lay L = rt_x86_desc_layout(m->desc[i]);
            rt_x86_cv_struct(m->desc[i], RT_X86_N2G, (uint8_t *)rt_x86_ptr(v, L.gsize), nb, nb + RT_X86_MSG_BUF, l->unicode, false);
        } else if (l->kind == RT_XL_NCCALC && m->n[i] == (uint64_t)(uintptr_t)nb) {
            uint8_t *g = (uint8_t *)rt_x86_ptr(v, 52);
            memcpy(g, nb, 48);
            uint32_t wpos; memcpy(&wpos, g + 48, 4);
            if (wpos) rt_x86_cv_struct(RT_X86_D_WINDOWPOS, RT_X86_N2G, (uint8_t *)rt_x86_ptr(wpos, 28), nb + 56, nb + RT_X86_MSG_BUF + 56, false, false);
        }
    }
}

/* ---- messages from the glue to guest procedures ---- */
typedef struct {
    uint64_t n;           /* the glue's value */
    uint32_t g;           /* what the guest gets */
    RtX86MsgLay lay;
    const char *desc;
    uint8_t *gcopy, *gorig;  /* the guest's copy and how it looked before the call */
    uint32_t gsize;
} RtX86Out;

static void rt_x86_msg_out_one(RtX86Out *o, uint32_t msg, bool is_lp) {
    uint64_t v = o->n;
    o->g = (uint32_t)v;
    o->desc = NULL; o->gcopy = NULL;
    RtX86MsgLay *l = &o->lay;
    if (l->kind == RT_XL_VAL || v == 0 || (v >> 16) == 0) return;
    switch (l->kind) {
    case RT_XL_ARRAY: {
        if (!rt_x86_is_host_ptr(v) && !rt_x86_in_arena(v)) return;
        RtX86Lay L = rt_x86_desc_layout(l->desc);
        uint8_t *g = (uint8_t *)rt_x86_scr_alloc((size_t)L.gsize * l->size);
        for (uint32_t k = 0; k < l->size; k++)
            rt_x86_cv_struct(l->desc, RT_X86_N2G, g + (size_t)k * L.gsize, (uint8_t *)(uintptr_t)v + (size_t)k * L.nsize, NULL, l->unicode, true);
        o->gsize = L.gsize * l->size;
        o->gcopy = g;
        o->g = rt_x86_va_of(g);
        return;
    }
    case RT_XL_STRUCT: case RT_XL_NCCALC: {
        /* a guest-sized value (a message the guest posted) is not the glue's structure */
        if (!rt_x86_is_host_ptr(v) && !rt_x86_in_arena(v)) return;
        const char *d = l->desc;
        if (msg == WM_NOTIFY && is_lp) {
            uint64_t from; uint32_t code;
            memcpy(&from, (const void *)(uintptr_t)v, 8); memcpy(&code, (const uint8_t *)(uintptr_t)v + 16, 4);
            d = rt_x86_notify_desc(code, from);
        }
        if (l->kind == RT_XL_NCCALC) {
            /* RECT rgrc[3] and the WINDOWPOS right after the guest's 52 bytes */
            uint8_t *g = (uint8_t *)rt_x86_scr_alloc(52 + 28), *n = (uint8_t *)(uintptr_t)v;
            memcpy(g, n, 48);
            uint64_t np; memcpy(&np, n + 48, 8);
            uint32_t gp = 0;
            if (np) { rt_x86_cv_struct(RT_X86_D_WINDOWPOS, RT_X86_N2G, g + 52, (uint8_t *)(uintptr_t)np, NULL, false, true); gp = rt_x86_va_of(g + 52); }
            memcpy(g + 48, &gp, 4);
            o->gsize = 52 + 28;
            o->gcopy = g;
        } else {
            RtX86Lay L = rt_x86_desc_layout(d);
            uint8_t *g = (uint8_t *)rt_x86_scr_alloc(L.gsize);
            rt_x86_cv_struct(d, RT_X86_N2G, g, (uint8_t *)(uintptr_t)v, NULL, l->unicode, true);
            o->gsize = L.gsize;
            o->gcopy = g;
            o->desc = d;
        }
        if (l->dir & RT_X86_OUT) {
            o->gorig = (uint8_t *)rt_x86_scr_alloc(o->gsize);
            memcpy(o->gorig, o->gcopy, o->gsize);
        }
        o->g = rt_x86_va_of(o->gcopy);
        return;
    }
    default: break;
    }
    if (!rt_x86_is_host_ptr(v)) return; /* in the arena: the low 32 bits are its guest address */
    size_t n = 0;
    switch (l->kind) {
    case RT_XL_STR: n = rt_x86_strbytes((const void *)(uintptr_t)v, l->unicode ? 2u : 1u); break;
    case RT_XL_RAW: case RT_XL_ITEMRECT: n = l->size; break; /* ITEMRECT: the handle's low half is the guest's */
    case RT_XL_BUF: n = 0; break;
    default: rt_x86_warn_host_ptr("message", msg); o->g = 0; return;
    }
    if (l->kind == RT_XL_BUF) return; /* sized by wParam: rt_x86_call_msgproc copies it */
    uint8_t *g = (uint8_t *)rt_x86_scr_alloc(n);
    memcpy(g, (const void *)(uintptr_t)v, n);
    o->gcopy = g; o->gsize = (uint32_t)n;
    o->g = rt_x86_va_of(g);
}
static void rt_x86_msg_out_back(RtX86Out *o) {
    if (!o->gcopy || !(o->lay.dir & RT_X86_OUT)) return;
    uint8_t *n = (uint8_t *)(uintptr_t)o->n;
    if (o->lay.kind == RT_XL_STRUCT && o->desc) {
        rt_x86_cv_struct(o->desc, RT_X86_G2N, o->gcopy, n, o->gorig, o->lay.unicode, false);
    } else if (o->lay.kind == RT_XL_NCCALC) {
        memcpy(n, o->gcopy, 48);
        uint64_t np; memcpy(&np, n + 48, 8);
        if (np) rt_x86_cv_struct(RT_X86_D_WINDOWPOS, RT_X86_G2N, o->gcopy + 52, (uint8_t *)(uintptr_t)np, o->gorig + 52, false, false);
    } else if (o->lay.kind == RT_XL_RAW || o->lay.kind == RT_XL_ITEMRECT) {
        memcpy(n, o->gcopy, o->gsize);
    }
}

/* Calls guest message procedure `proc` with hwnd, msg, wParam, lParam (and, for subclass
   procedures, two more values). */
static uint64_t rt_x86_call_msgproc(uint64_t proc, int nargs, const uint64_t *args, bool unicode) {
    int mark = rt_x86_scr_mark();
    uint32_t msg = (uint32_t)args[1];
    RtX86Out o[2];
    for (int i = 0; i < 2; i++) {
        o[i].n = args[2 + i];
        o[i].lay = rt_x86_msg_layout(args[0], msg, args[2], i == 1, unicode);
        rt_x86_msg_out_one(&o[i], msg, i == 1);
    }
    /* WM_GETTEXT into a buffer outside the arena: the guest fills a copy */
    uint8_t *textbuf = NULL;
    if (o[1].lay.kind == RT_XL_BUF && rt_x86_is_host_ptr(o[1].n)) {
        size_t n = (size_t)(uint32_t)args[2] * (unicode ? 2u : 1u);
        textbuf = (uint8_t *)rt_x86_scr_alloc(n ? n : 1);
        o[1].g = rt_x86_va_of(textbuf);
    }
    uint32_t a[8];
    a[0] = (uint32_t)args[0]; a[1] = msg; a[2] = o[0].g; a[3] = o[1].g;
    for (int i = 4; i < nargs && i < 8; i++) a[i] = (uint32_t)args[i];
    uint32_t r = rt_x86_guest_call((uint32_t)proc, nargs < 8 ? nargs : 8, a);
    for (int i = 0; i < 2; i++) rt_x86_msg_out_back(&o[i]);
    if (textbuf) memcpy((void *)(uintptr_t)o[1].n, textbuf, (size_t)(uint32_t)args[2] * (unicode ? 2u : 1u));
    rt_x86_scr_release(mark);
    return (uint64_t)(int64_t)(int32_t)r;
}

/* Other guest callbacks (enumeration procedures, timer procedures, compare functions): values
   and arena pointers pass as their low 32 bits; a built-in entry runs natively. */
static uint64_t rt_x86_gui_call(uint64_t fn, int nargs, const uint64_t *args) {
    RtGuiNativeFn nf = rt_gui_native_entry(fn);
    if (nf) {
        CpuState cb; memset(&cb, 0, sizeof(cb));
        uint64_t frame[16]; memset(frame, 0, sizeof(frame));
        cb.rcx = nargs > 0 ? args[0] : 0; cb.rdx = nargs > 1 ? args[1] : 0;
        cb.r8 = nargs > 2 ? args[2] : 0; cb.r9 = nargs > 3 ? args[3] : 0;
        for (int i = 4; i < nargs && i < 16; i++) frame[i] = args[i];
        cb.rsp = (uint64_t)(uintptr_t)frame;
        nf(&cb);
        return cb.rax;
    }
    uint32_t a[16];
    for (int i = 0; i < nargs && i < 16; i++) {
        if (rt_x86_is_host_ptr(args[i])) rt_x86_warn_host_ptr("a callback argument", (uint32_t)i);
        a[i] = (uint32_t)args[i];
    }
    return (uint64_t)(int64_t)(int32_t)rt_x86_guest_call((uint32_t)fn, nargs < 16 ? nargs : 16, a);
}
/* A callback whose arguments `ptrs` (a bit per argument) point to `sizes[i]` bytes, which an x86
   guest gets copies of (and the glue gets back what it changed). */
static uint64_t rt_x86_gui_call_mem(uint64_t fn, int nargs, uint64_t *args, uint32_t ptrs, const uint32_t *sizes) {
    int mark = rt_x86_scr_mark();
    uint8_t *copy[16] = { 0 };
    uint64_t orig[16];
    for (int i = 0; i < nargs && i < 16; i++) {
        orig[i] = args[i];
        if (!((ptrs >> i) & 1u) || !args[i] || !rt_x86_is_host_ptr(args[i])) continue;
        copy[i] = (uint8_t *)rt_x86_scr_alloc(sizes[i]);
        memcpy(copy[i], (const void *)(uintptr_t)args[i], sizes[i]);
        args[i] = (uint64_t)(uintptr_t)copy[i];
    }
    uint64_t r = rt_x86_gui_call(fn, nargs, args);
    for (int i = 0; i < nargs && i < 16; i++) {
        if (copy[i]) memcpy((void *)(uintptr_t)orig[i], copy[i], sizes[i]);
        args[i] = orig[i];
    }
    rt_x86_scr_release(mark);
    return r;
}

/* A callback whose one argument points to the native structure `desc` describes (the HELPINFO of
   MessageBoxIndirect's help callback): an x86 guest gets it in its own 32-bit layout. */
static uint64_t rt_x86_gui_call_struct(uint64_t fn, const char *desc, uint64_t n) {
    if (!n || rt_gui_native_entry(fn) || !rt_x86_is_host_ptr(n)) return rt_x86_gui_call(fn, 1, &n);
    int mark = rt_x86_scr_mark();
    uint8_t *g = (uint8_t *)rt_x86_scr_alloc(rt_x86_desc_layout(desc).gsize);
    rt_x86_cv_struct(desc, RT_X86_N2G, g, (uint8_t *)(uintptr_t)n, NULL, true, true);
    uint32_t a = rt_x86_va_of(g);
    uint32_t r = rt_x86_guest_call((uint32_t)fn, 1, &a);
    rt_x86_scr_release(mark);
    return (uint64_t)(int64_t)(int32_t)r;
}

/* A WH_CBT hook's HCBT_CREATEWND: lParam is a CBT_CREATEWND { CREATESTRUCT *lpcs;
   HWND hwndInsertAfter }, both of which the hook may change. */
static uint64_t rt_x86_call_cbt_create(uint64_t proc, int code, uint64_t wp, uint64_t lp) {
    int mark = rt_x86_scr_mark();
    uint8_t *n = (uint8_t *)(uintptr_t)lp, *g = (uint8_t *)rt_x86_scr_alloc(8 + 48), *gorig = (uint8_t *)rt_x86_scr_alloc(48);
    uint64_t ncs, after; memcpy(&ncs, n, 8); memcpy(&after, n + 8, 8);
    uint32_t gcs = 0, ga = (uint32_t)after;
    if (ncs) {
        rt_x86_cv_struct(RT_X86_D_CREATESTRUCT, RT_X86_N2G, g + 8, (uint8_t *)(uintptr_t)ncs, NULL, true, true);
        gcs = rt_x86_va_of(g + 8);
        memcpy(gorig, g + 8, 48);
    }
    memcpy(g, &gcs, 4); memcpy(g + 4, &ga, 4);
    uint32_t a[3] = { (uint32_t)code, (uint32_t)wp, rt_x86_va_of(g) };
    uint32_t r = rt_x86_guest_call((uint32_t)proc, 3, a);
    if (ncs) rt_x86_cv_struct(RT_X86_D_CREATESTRUCT, RT_X86_G2N, g + 8, (uint8_t *)(uintptr_t)ncs, gorig, true, false);
    memcpy(&ga, g + 4, 4);
    after = (uint64_t)(int64_t)(int32_t)ga;
    memcpy(n + 8, &after, 8);
    rt_x86_scr_release(mark);
    return (uint64_t)(int64_t)(int32_t)r;
}
/* Hook procedures: lParam's structure depends on the hook type (and, for WH_CBT, the code). */
static uint64_t rt_x86_call_hook(uint64_t proc, int type, int code, uint64_t wp, uint64_t lp) {
    const char *d = NULL;
    int dir = RT_X86_IN;
    switch (type) {
    case 3: case -1: case 6: d = RT_X86_D_MSG; dir = RT_X86_INOUT; break; /* WH_GETMESSAGE, WH_MSGFILTER, WH_SYSMSGFILTER */
    case 4: d = "lzdh"; break;      /* WH_CALLWNDPROC: CWPSTRUCT */
    case 12: d = "llzdh"; break;    /* WH_CALLWNDPROCRET: CWPRETSTRUCT */
    case 7: d = "ddhdz"; break;     /* WH_MOUSE: MOUSEHOOKSTRUCT */
    case 13: d = "d4z"; break;      /* WH_KEYBOARD_LL: KBDLLHOOKSTRUCT */
    case 14: d = "d5z"; break;      /* WH_MOUSE_LL: MSLLHOOKSTRUCT */
    case 5:                         /* WH_CBT */
        switch (code) {
        case 0: d = "d4"; dir = RT_X86_INOUT; break; /* HCBT_MOVESIZE: RECT */
        case 3: if (lp && (rt_x86_is_host_ptr(lp) || rt_x86_in_arena(lp))) return rt_x86_call_cbt_create(proc, code, wp, lp); break;
        case 5: d = "dh"; break;    /* HCBT_ACTIVATE: CBTACTIVATESTRUCT */
        case 6: d = "ddhdz"; break; /* HCBT_CLICKSKIPPED: MOUSEHOOKSTRUCT */
        default: break;
        }
        break;
    default: break;
    }
    if (!d || !lp || !(rt_x86_is_host_ptr(lp) || rt_x86_in_arena(lp))) {
        uint64_t args[3] = { (uint64_t)(int64_t)code, wp, lp };
        return rt_x86_gui_call(proc, 3, args);
    }
    int mark = rt_x86_scr_mark();
    RtX86Lay L = rt_x86_desc_layout(d);
    uint8_t *g = (uint8_t *)rt_x86_scr_alloc(L.gsize), *gorig = (uint8_t *)rt_x86_scr_alloc(L.gsize);
    rt_x86_cv_struct(d, RT_X86_N2G, g, (uint8_t *)(uintptr_t)lp, NULL, true, true);
    memcpy(gorig, g, L.gsize);
    if (g_hook_ctx && g_hook_ctx->native_lp == lp) {
        g_hook_ctx->desc = d; g_hook_ctx->guest = g; g_hook_ctx->guest_orig = gorig; g_hook_ctx->guest_va = rt_x86_va_of(g);
    }
    uint32_t a[3] = { (uint32_t)code, (uint32_t)wp, rt_x86_va_of(g) };
    uint32_t r = rt_x86_guest_call((uint32_t)proc, 3, a);
    if (dir & RT_X86_OUT) rt_x86_cv_struct(d, RT_X86_G2N, g, (uint8_t *)(uintptr_t)lp, gorig, true, false);
    rt_x86_scr_release(mark);
    return (uint64_t)(int64_t)(int32_t)r;
}

/* CallNextHookEx from an x86 hook procedure that passes on the lParam it got: that is the guest
   copy of the native structure, so the procedure's edits go into the native one, the next hook
   runs on it, and its edits come back into the guest copy. False when lParam is something else,
   which then passes through unchanged. */
static bool rt_x86_call_next_hook(RtHook *cur, int code, uint64_t wp, uint64_t lp, uint64_t *res) {
    RtHookCtx *ctx = g_hook_ctx;
    if (!ctx || !ctx->desc || (uint32_t)lp != ctx->guest_va) return false;
    RtX86Lay L = rt_x86_desc_layout(ctx->desc);
    uint8_t *n = (uint8_t *)(uintptr_t)ctx->native_lp;
    rt_x86_cv_struct(ctx->desc, RT_X86_G2N, ctx->guest, n, ctx->guest_orig, true, false);
    *res = rt_hook_call(cur->type, code, wp, ctx->native_lp, cur, NULL);
    rt_x86_cv_struct(ctx->desc, RT_X86_N2G, ctx->guest, n, NULL, true, true);
    memcpy(ctx->guest_orig, ctx->guest, L.gsize);
    return true;
}

/* ---- guest calls to built-in window procedures ----
   rt_call_indirect comes here for an address in the native entry range: the guest called a
   procedure it got from GetWindowLong(GWL_WNDPROC) or GetClassInfo directly, as a 32-bit
   stdcall WNDPROC. */
static void rt_x86_gui_native_call(CpuState *c, uint32_t va, bool tail) {
    RtGuiNativeFn nf = rt_gui_native_entry(va);
    if (!nf) rt_trap("x86 call to an unknown native GUI entry point");
    if (!rt_builtin_proc_fn(va) && va != rt_gui_native_addr(rt_dialog_proc_entry))
        rt_trap("x86 guest called a native GUI entry point that is not a window procedure");
    if (tail) c->rsp = (uint32_t)(c->rsp + 4u);
    uint32_t esp = (uint32_t)c->rsp;
    uint32_t hwnd = rd32_x86(esp), msg = rd32_x86(esp + 4u), wp = rd32_x86(esp + 8u), lp = rd32_x86(esp + 12u);
    RtX86Msg m;
    rt_x86_msg_in(&m, hwnd, msg, wp, lp);
    CpuState w; memset(&w, 0, sizeof(w));
    uint64_t frame[8]; memset(frame, 0, sizeof(frame));
    w.rcx = (uint64_t)(int64_t)(int32_t)hwnd; w.rdx = msg; w.r8 = m.n[0]; w.r9 = m.n[1];
    w.rsp = (uint64_t)(uintptr_t)frame;
    uint32_t saved = g_x86_cb_esp; g_x86_cb_esp = esp;
    nf(&w);
    g_x86_cb_esp = saved;
    rt_x86_msg_in_done(&m);
    c->rax = (uint32_t)w.rax;
    c->rsp = (uint32_t)(esp + 16u);
}

/* ---- hand-written adapters (`!:` signatures) ---- */
#define RT_X86_GUI_ADAPTER(sym) void x86_##sym(CpuState *c)
/* Runs lowering `fn` with Win64 arguments `v` on behalf of the guest call at `esp`. */
static uint64_t rt_x86_run(void (*fn)(CpuState *), const uint64_t *v, int n, uint32_t esp) {
    CpuState w; memset(&w, 0, sizeof(w));
    uint64_t frame[16]; memset(frame, 0, sizeof(frame));
    for (int i = 0; i < n && i < 16; i++) frame[i] = v[i];
    w.rcx = frame[0]; w.rdx = frame[1]; w.r8 = frame[2]; w.r9 = frame[3];
    w.rsp = (uint64_t)(uintptr_t)frame;
    uint32_t saved = g_x86_cb_esp; g_x86_cb_esp = esp;
    fn(&w);
    g_x86_cb_esp = saved;
    return w.rax;
}

/* AppendMenu, InsertMenu, ModifyMenu: the item is a string unless MF_BITMAP or MF_OWNERDRAW
   makes it a bitmap handle or the application's data. */
static uint64_t rt_x86_menu_item(uint32_t flags, uint32_t item) {
    if (flags & (0x4u /* MF_BITMAP */ | 0x100u /* MF_OWNERDRAW */)) return item;
    return item ? (uint64_t)(uintptr_t)rt_x86_str(item, 1) : 0;
}
static uint64_t rt_x86_menu_item_w(uint32_t flags, uint32_t item) {
    if (flags & (0x4u | 0x100u)) return item;
    return item ? (uint64_t)(uintptr_t)rt_x86_str(item, 2) : 0;
}
#define RT_X86_GUI_ADAPTER_MENU_APPEND(sym, item_fn) \
    RT_X86_GUI_ADAPTER(sym) { \
        uint32_t esp = (uint32_t)c->rsp; \
        uint32_t f = rd32_x86(esp + 4u); \
        uint64_t v[4] = { (uint64_t)(int64_t)(int32_t)rd32_x86(esp), f, rd32_x86(esp + 8u), item_fn(f, rd32_x86(esp + 12u)) }; \
        c->rax = (uint32_t)rt_x86_run(sym, v, 4, esp); \
        c->rsp = (uint32_t)(esp + 16u); \
    }
#define RT_X86_GUI_ADAPTER_MENU_INSERT(sym, item_fn) \
    RT_X86_GUI_ADAPTER(sym) { \
        uint32_t esp = (uint32_t)c->rsp; \
        uint32_t f = rd32_x86(esp + 8u); \
        uint64_t v[5] = { (uint64_t)(int64_t)(int32_t)rd32_x86(esp), rd32_x86(esp + 4u), f, rd32_x86(esp + 12u), item_fn(f, rd32_x86(esp + 16u)) }; \
        c->rax = (uint32_t)rt_x86_run(sym, v, 5, esp); \
        c->rsp = (uint32_t)(esp + 20u); \
    }
RT_X86_GUI_ADAPTER_MENU_APPEND(rt_api_append_menu_a, rt_x86_menu_item)
RT_X86_GUI_ADAPTER_MENU_APPEND(rt_api_append_menu_w, rt_x86_menu_item_w)
RT_X86_GUI_ADAPTER_MENU_INSERT(rt_api_insert_menu_a, rt_x86_menu_item)
RT_X86_GUI_ADAPTER_MENU_INSERT(rt_api_insert_menu_w, rt_x86_menu_item_w)
RT_X86_GUI_ADAPTER_MENU_INSERT(rt_api_modify_menu_a, rt_x86_menu_item)
RT_X86_GUI_ADAPTER_MENU_INSERT(rt_api_modify_menu_w, rt_x86_menu_item_w)

/* SendDlgItemMessage(hDlg, id, msg, wParam, lParam): the message is converted for the control
   it goes to. */
#define RT_X86_GUI_ADAPTER_SEND_DLG_ITEM(sym) \
    RT_X86_GUI_ADAPTER(sym) { \
        uint32_t esp = (uint32_t)c->rsp; \
        uint32_t dlg = rd32_x86(esp), id = rd32_x86(esp + 4u), msg = rd32_x86(esp + 8u); \
        uint64_t item = rt_dlg_item((uint64_t)(int64_t)(int32_t)dlg, (int)id); \
        RtX86Msg m; \
        rt_x86_msg_in(&m, (uint32_t)item, msg, rd32_x86(esp + 12u), rd32_x86(esp + 16u)); \
        uint64_t v[5] = { (uint64_t)(int64_t)(int32_t)dlg, (uint64_t)(int64_t)(int32_t)id, msg, m.n[0], m.n[1] }; \
        c->rax = (uint32_t)rt_x86_run(sym, v, 5, esp); \
        rt_x86_msg_in_done(&m); \
        c->rsp = (uint32_t)(esp + 20u); \
    }
RT_X86_GUI_ADAPTER_SEND_DLG_ITEM(rt_api_send_dlg_item_message_a)
RT_X86_GUI_ADAPTER_SEND_DLG_ITEM(rt_api_send_dlg_item_message_w)

/* GetObject(h, cb, buf): bitmaps (BITMAP, DIBSECTION), brushes (LOGBRUSH) and extended pens
   (EXTLOGPEN) hold pointer-sized fields; fonts, pens and palettes have one layout. */
#define RT_X86_D_DIBSECTION "(" RT_X86_D_BITMAP ")d10d3hd"
static void rt_x86_get_object(CpuState *c, void (*fn)(CpuState *)) {
    uint32_t esp = (uint32_t)c->rsp;
    uint32_t h = rd32_x86(esp), cb = rd32_x86(esp + 4u), buf = rd32_x86(esp + 8u);
    c->rsp = (uint32_t)(esp + 12u);
    uint64_t hh = (uint64_t)(int64_t)(int32_t)h;
    uint64_t tv[1] = { hh };
    uint32_t type = (uint32_t)rt_x86_run(rt_api_get_object_type, tv, 1, esp);
    const char *d = NULL;
    uint32_t gsz = 0, nsz = 0;
    if (type == 7u) {        /* OBJ_BITMAP */
        bool dib = cb >= 84u || (!buf && cb == 0);
        d = dib ? RT_X86_D_DIBSECTION : RT_X86_D_BITMAP;
        gsz = dib ? 84u : 24u; nsz = dib ? 104u : 32u;
    } else if (type == 2u) { /* OBJ_BRUSH */
        d = "ddz"; gsz = 12u; nsz = 16u;
    } else if (type == 11u) { /* OBJ_EXTPEN: four DWORDs, elpHatch, elpNumEntries, the style entries */
        d = "d4zd"; gsz = 24u; nsz = 32u;
    }
    if (!d) {
        uint64_t v[3] = { hh, cb, buf ? (uint64_t)(uintptr_t)rt_x86_buf(buf, cb) : 0 };
        c->rax = (uint32_t)rt_x86_run(fn, v, 3, esp);
        return;
    }
    uint8_t n[512]; memset(n, 0, sizeof(n));
    uint64_t v[3] = { hh, sizeof(n), (uint64_t)(uintptr_t)n };
    uint32_t got = (uint32_t)rt_x86_run(fn, v, 3, esp);
    if (!got) { c->rax = 0; return; }
    if (type == 7u && got < nsz) { d = RT_X86_D_BITMAP; gsz = 24u; nsz = 32u; } /* not a DIB section */
    uint32_t extra = got > nsz ? got - nsz : 0;  /* EXTLOGPEN style entries, as they are */
    if (type == 11u && nsz == 32u) extra = got > 28u ? got - 28u : 0;
    uint32_t want = gsz + extra;
    if (!buf) { c->rax = want; return; }
    if (cb < gsz) { g_last_error = 87; c->rax = 0; return; }
    uint8_t g[512]; memset(g, 0, sizeof(g));
    rt_x86_cv_struct(d, RT_X86_N2G, g, n, NULL, false, false);
    if (extra) memcpy(g + gsz, n + (type == 11u ? 28u : nsz), extra);
    if (type == 11u) gsz = 24u;
    uint32_t outn = want < cb ? want : cb;
    memcpy(rt_x86_ptr(buf, outn), g, outn);
    c->rax = outn;
}
RT_X86_GUI_ADAPTER(rt_api_get_object_a) { rt_x86_get_object(c, rt_api_get_object_a); }
RT_X86_GUI_ADAPTER(rt_api_get_object_w) { rt_x86_get_object(c, rt_api_get_object_w); }

/* LoadStringW(hinst, id, buf, 0) stores a read-only pointer to the resource string in buf: a
   4-byte guest address for an x86 guest, where the lowering writes 8 bytes. */
RT_X86_GUI_ADAPTER(rt_api_load_string_w) {
    uint32_t esp = (uint32_t)c->rsp;
    uint32_t buf = rd32_x86(esp + 8u);
    int32_t cap = (int32_t)rd32_x86(esp + 12u);
    c->rsp = (uint32_t)(esp + 16u);
    uint64_t slot = 0;
    uint64_t v[4] = { rt_x86_hmod_in(rd32_x86(esp)), rd32_x86(esp + 4u), 0, (uint64_t)(int64_t)cap };
    if (buf) v[2] = cap == 0 ? (uint64_t)(uintptr_t)&slot : rt_x86_buf(buf, cap > 0 ? (uint64_t)cap * 2u : 0u);
    c->rax = (uint32_t)rt_x86_run(rt_api_load_string_w, v, 4, esp);
    if (buf && cap == 0) wr32_x86(buf, slot ? rt_x86_ptr_out(slot) : 0u);
}
