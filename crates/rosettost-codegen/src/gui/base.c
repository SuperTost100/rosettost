/* ============================ Win32 GUI: shared foundation ============================
   The GUI glue lowers user32, gdi32, comctl32, comdlg32 and the GUI parts of shell32, imm32 and
   uxtheme onto a window manager of its own. Every HWND is a Rosettost window. A top-level window
   is an NSWindow on macOS; child windows, standard controls and comctl32 controls live inside it
   and are drawn by window procedures, built in or the guest's, through GDI. GDI draws with a
   software rasterizer into backing surfaces in the Windows pixel layout, so raster operations,
   GetPixel and drawing outside WM_PAINT behave as on Windows. Text goes through CoreText.

   Files, in emission order:
     base.c     arguments, guest callbacks, native entry points, strings, rectangles, regions
     gdi.c      surfaces, device contexts, GDI objects, the rasterizer, bitmaps and DIBs
     text.c     fonts, text metrics and text drawing (CoreText on macOS)
     wnd.c      classes, windows, positions, styles, properties, enumeration
     msg.c      message queues, sending and posting, painting, timers, hooks, input state
     cocoa.c    NSApplication, NSWindow and event translation (macOS only)
     ...        menus, resources, dialogs, MDI, controls, comctl32, common dialogs, shell, imm32

   Lowerings are defined with the RT_GUI_API macro below; the code generator only emits
   bodies for symbols the GUI glue does not define. Logical units are pixels at 96 DPI, which
   are points on macOS; surfaces that back windows carry the screen's backing scale.

   32-bit x86 guests use the same lowerings through adapters: x86.c (emitted after the x86
   runtime) converts their stack arguments, their structures and the window messages that
   cross between guest procedures and the glue. Below, RT_ARCH_X86 marks the few places where
   the glue itself has to know: calls into guest code, native entry addresses and the
   pointer-sized slots of a dialog's extra bytes. */

#define RT_GUI_GLUE 1

/* ---- Win64 arguments as a lowering sees them ----
   c->rsp points at the caller's 32-byte home area, so argument i (i >= 4) is at c->rsp + 8*i.
   ARM64 guests reach the same layout through rt_arm64_call_api. */
static inline uint64_t rt_gui_arg(CpuState *c, int i) {
    switch (i) {
    case 0: return c->rcx;
    case 1: return c->rdx;
    case 2: return c->r8;
    case 3: return c->r9;
    default:
#ifdef RT_ARCH_ARM64
        if (i >= 8) return rd64(c->sp + 8u * (uint64_t)(i - 8));
#endif
        return rd64(c->rsp + 8u * (uint64_t)i);
    }
}
#define GA(i) rt_gui_arg(c, (i))
#define GP(i) ((void *)(uintptr_t)rt_gui_arg(c, (i)))
#define GI(i) ((int32_t)(uint32_t)rt_gui_arg(c, (i)))
#define GU(i) ((uint32_t)rt_gui_arg(c, (i)))
#define GRET(v) (c->rax = (uint64_t)(v))
#define GRETI(v) (c->rax = (uint64_t)(int64_t)(int32_t)(v))
/* Float argument i (of the first four) of a Win64 call. */
static inline double rt_gui_argf(CpuState *c, int i) {
#ifdef RT_ARCH_ARM64
    (void)c; (void)i;
    return 0.0; /* shortcut: no GUI lowering takes float arguments yet; read d0-d3 when one does */
#else
    double d; memcpy(&d, c->xmm[i], 8); return d;
#endif
}

/* The guest CPU state of the lowering running on this thread. Callbacks into the guest (window
   procedures, enumeration callbacks, hooks, timers) run on that guest stack below its stack
   pointer, so the guest sees one ordinary stack, and they nest the same way. */
static _Thread_local CpuState *g_gui_cpu = NULL;

/* ROSETTOST_GUI_TRACE=api also prints every GUI API call with its first four arguments. */
static bool g_gui_api_trace;
__attribute__((constructor)) static void rt_gui_api_trace_init(void) {
    const char *e = getenv("ROSETTOST_GUI_TRACE");
    g_gui_api_trace = e && strcmp(e, "api") == 0;
}
static void rt_gui_api_trace(const char *name, CpuState *c) {
    fprintf(stderr, "[rosettost api] %s(%llx, %llx, %llx, %llx)\n", name + 7, (unsigned long long)c->rcx, (unsigned long long)c->rdx,
            (unsigned long long)c->r8, (unsigned long long)c->r9);
}
#define RT_GUI_API(name) \
    static void name##_impl(CpuState *c); \
    void name(CpuState *c) { \
        if (g_gui_api_trace) rt_gui_api_trace(#name, c); \
        CpuState *rt_saved_cpu = g_gui_cpu; g_gui_cpu = c; name##_impl(c); g_gui_cpu = rt_saved_cpu; \
    } \
    static void name##_impl(CpuState *c)

/* ---- native entry points ----
   Built-in window procedures and other functions the guest may receive as pointers (and call
   directly, or hand back through CallWindowProc or SetWindowLongPtr) get guest-callable
   addresses: bytes of g_gui_native_slots. rt_call_indirect calls rt_gui_native_entry for an
   address it doesn't know, and that runs the native function with the guest's CpuState.
   An x86 guest can only hold 32-bit addresses, so for it the entries are the guest addresses
   RT_X86_GUI_NATIVE_VA + i, a range nothing is mapped at, and x86.c's rt_x86_gui_native_call
   runs them. */
typedef void (*RtGuiNativeFn)(CpuState *c);
#define RT_GUI_MAX_NATIVE 256
#ifdef RT_ARCH_X86
#define RT_X86_GUI_NATIVE_VA 0x7FFF1000u
#define RT_GUI_NATIVE_BASE ((uint64_t)RT_X86_GUI_NATIVE_VA)
#else
static uint8_t g_gui_native_slots[RT_GUI_MAX_NATIVE];
#define RT_GUI_NATIVE_BASE ((uint64_t)(uintptr_t)g_gui_native_slots)
#endif
static RtGuiNativeFn g_gui_native_fns[RT_GUI_MAX_NATIVE];
static int g_gui_native_count = 0;
static pthread_mutex_t g_gui_native_mu = PTHREAD_MUTEX_INITIALIZER;

static uint64_t rt_gui_native_addr(RtGuiNativeFn fn) {
    uint64_t r = 0;
    pthread_mutex_lock(&g_gui_native_mu);
    for (int i = 0; i < g_gui_native_count && !r; i++)
        if (g_gui_native_fns[i] == fn) r = RT_GUI_NATIVE_BASE + (uint64_t)i;
    if (!r && g_gui_native_count < RT_GUI_MAX_NATIVE) {
        g_gui_native_fns[g_gui_native_count] = fn;
        r = RT_GUI_NATIVE_BASE + (uint64_t)g_gui_native_count;
        __atomic_store_n(&g_gui_native_count, g_gui_native_count + 1, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&g_gui_native_mu);
    if (!r) rt_trap("too many native GUI entry points");
    return r;
}

/* The native function at guest address `va`, or NULL. Called by rt_call_indirect. Native
   entries are RT_GUI_API functions, so they read Win64 arguments and set g_gui_cpu. */
static RtGuiNativeFn rt_gui_native_entry(uint64_t va) {
    uint64_t base = RT_GUI_NATIVE_BASE;
    if (va < base || va >= base + RT_GUI_MAX_NATIVE) return NULL;
    int i = (int)(va - base);
    return i < __atomic_load_n(&g_gui_native_count, __ATOMIC_ACQUIRE) ? g_gui_native_fns[i] : NULL;
}

void rt_call_indirect(CpuState *c, uint64_t target, uint64_t ret_va);

#ifdef RT_ARCH_X86
/* x86.c: guest message procedures (window, dialog and subclass procedures) called with a
   message whose pointers and structures are converted to the 32-bit layout, and guest
   callbacks whose pointer arguments are copied into guest memory. */
static uint64_t rt_x86_call_msgproc(uint64_t proc, int nargs, const uint64_t *args, bool unicode);
static uint64_t rt_x86_gui_call(uint64_t fn, int nargs, const uint64_t *args);
static uint64_t rt_x86_gui_call_mem(uint64_t fn, int nargs, uint64_t *args, uint32_t ptrs, const uint32_t *sizes);
static uint64_t rt_x86_gui_call_struct(uint64_t fn, const char *desc, uint64_t n);
static uint64_t rt_x86_call_hook(uint64_t proc, int type, int code, uint64_t wp, uint64_t lp);
struct RtHook;
static bool rt_x86_call_next_hook(struct RtHook *cur, int code, uint64_t wp, uint64_t lp, uint64_t *res);
#endif

/* Call guest (or native-entry) function `fn` with up to 14 integer arguments. */
static uint64_t rt_gui_call(uint64_t fn, int nargs, const uint64_t *args) {
    if (fn == 0) return 0;
#ifdef RT_ARCH_X86
    return rt_x86_gui_call(fn, nargs, args);
#endif
    CpuState *c = g_gui_cpu;
    CpuState cb;
    void *stk = NULL;
    const size_t stk_size = 1024 * 1024;
    uint64_t top;
    if (c) {
        cb = *c;
#ifdef RT_ARCH_ARM64
        top = c->sp;
#else
        top = c->rsp;
#endif
    } else {
        /* No guest code on this thread's stack (an AppKit callback outside any lowering). */
        memset(&cb, 0, sizeof(cb));
        stk = mmap(NULL, stk_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (stk == MAP_FAILED) rt_trap("no memory for a guest callback stack");
        top = (uint64_t)(uintptr_t)stk + stk_size - 0x100u;
    }
    RtGuiNativeFn nf = rt_gui_native_entry(fn);
#ifdef RT_ARCH_ARM64
    cb.sp = (top - 0x200u - 8u * (uint64_t)(nargs > 8 ? nargs - 8 : 0)) & ~0xFULL;
    if (!c) cb.x[18] = rt_teb_base();
    for (int i = 0; i < 8; i++) cb.x[i] = (i < nargs) ? args[i] : 0;
    for (int i = 8; i < nargs; i++) wr64(cb.sp + 8u * (uint64_t)(i - 8), args[i]);
    cb.x[30] = 0;
    uint64_t ret;
    if (nf) {
        rt_arm64_call_api(&cb, nf); /* native entries read Win64-style arguments */
        ret = cb.rax;
    } else {
        rt_call_indirect(&cb, fn, 0ULL);
        ret = cb.x[0];
    }
#else
    int stack_args = nargs > 4 ? nargs - 4 : 0;
    cb.rsp = ((top - 0x200u - 8u * (uint64_t)stack_args) & ~0xFULL) - 0x20u;
    cb.rcx = nargs > 0 ? args[0] : 0;
    cb.rdx = nargs > 1 ? args[1] : 0;
    cb.r8 = nargs > 2 ? args[2] : 0;
    cb.r9 = nargs > 3 ? args[3] : 0;
    for (int i = 4; i < nargs; i++) wr64(cb.rsp + 8u * (uint64_t)i, args[i]);
    uint64_t ret;
    if (nf) {
        nf(&cb); /* an RT_GUI_API function: it sets g_gui_cpu itself */
        ret = cb.rax;
    } else {
        rt_call_indirect(&cb, fn, 0ULL);
        ret = cb.rax;
    }
#endif
    if (stk) munmap(stk, stk_size);
    return ret;
}
static uint64_t rt_gui_call4(uint64_t fn, uint64_t a, uint64_t b, uint64_t cc, uint64_t d) {
    uint64_t args[4] = { a, b, cc, d };
    return rt_gui_call(fn, 4, args);
}
static uint64_t rt_gui_call2(uint64_t fn, uint64_t a, uint64_t b) {
    uint64_t args[2] = { a, b };
    return rt_gui_call(fn, 2, args);
}
/* Call a callback whose arguments marked in `ptrs` (a bit per argument) point to sizes[i] bytes
   of the glue's own memory, such as a structure on its stack: an x86 guest gets copies of them
   in its address space, and the glue gets back what it changed. */
static uint64_t rt_gui_call_mem(uint64_t fn, int nargs, uint64_t *args, uint32_t ptrs, const uint32_t *sizes) {
#ifdef RT_ARCH_X86
    return rt_x86_gui_call_mem(fn, nargs, args, ptrs, sizes);
#else
    (void)ptrs; (void)sizes;
    return rt_gui_call(fn, nargs, args);
#endif
}
/* Call a message procedure: args are hwnd, msg, wParam, lParam and, for a subclass procedure,
   its id and reference data. `unicode` is the character set of the text in the message. */
static uint64_t rt_gui_call_msgproc(uint64_t fn, int nargs, const uint64_t *args, bool unicode) {
#ifdef RT_ARCH_X86
    if (!rt_gui_native_entry(fn)) return rt_x86_call_msgproc(fn, nargs, args, unicode);
#endif
    (void)unicode;
    return rt_gui_call(fn, nargs, args);
}

/* ---- pointer-sized values in a dialog's extra bytes ----
   DWLP_MSGRESULT, DWLP_DLGPROC and DWLP_USER are slots 0, 1 and 2 of the guest's pointer
   size: 8 bytes for 64-bit guests, 4 for x86 ones, whose SetWindowLong(DWL_DLGPROC = 4)
   writes exactly there. */
#ifdef RT_ARCH_X86
#define RT_GUEST_PTR_SIZE 4
#else
#define RT_GUEST_PTR_SIZE 8
#endif

/* ---- small helpers ---- */
#define RT_MIN(a, b) ((a) < (b) ? (a) : (b))
#define RT_MAX(a, b) ((a) > (b) ? (a) : (b))
#define RT_LOWORD(v) ((uint16_t)((uint64_t)(v) & 0xFFFFu))
#define RT_HIWORD(v) ((uint16_t)(((uint64_t)(v) >> 16) & 0xFFFFu))
#define RT_MAKELONG(lo, hi) ((uint32_t)(((uint32_t)(uint16_t)(lo)) | ((uint32_t)(uint16_t)(hi) << 16)))
#define RT_GET_X_LPARAM(lp) ((int32_t)(int16_t)RT_LOWORD(lp))
#define RT_GET_Y_LPARAM(lp) ((int32_t)(int16_t)RT_HIWORD(lp))
/* MAKEINTRESOURCE / MAKEINTATOM values are below 0x10000. */
#define RT_IS_INTRES(p) (((uint64_t)(p) >> 16) == 0)

/* free as a function pointer (a control's ctl_free): naming `free` directly would bypass the
   x86 guests' allocator, which the glue's free is a macro for. */
static void rt_gui_free(void *p) { free(p); }

static void *rt_gui_xalloc(size_t n) {
    void *p = calloc(1, n ? n : 1);
    if (!p) rt_trap("out of memory in the GUI glue");
    return p;
}

static size_t rt_wcslen16(const uint16_t *s) { size_t n = 0; if (s) while (s[n]) n++; return n; }

/* A newly allocated UTF-16 copy of `s` (UTF-8, the ANSI code page), `n` bytes or up to NUL. */
static uint16_t *rt_gui_a2w(const char *s, int n) {
    if (!s) return NULL;
    size_t len = n < 0 ? strlen(s) : (size_t)n;
    size_t need = rt_utf8_to_utf16_n(s, (int)len, NULL, 0);
    uint16_t *w = (uint16_t *)rt_gui_xalloc((need + 1) * 2);
    rt_utf8_to_utf16_n(s, (int)len, w, need + 1);
    w[need] = 0;
    return w;
}
/* A newly allocated UTF-8 copy of `w`, `n` code units or up to NUL. */
static char *rt_gui_w2a(const uint16_t *w, int n) {
    if (!w) return NULL;
    size_t len = n < 0 ? rt_wcslen16(w) : (size_t)n;
    size_t cap = len * 3 + 1;
    char *s = (char *)rt_gui_xalloc(cap);
    size_t out = 0;
    rt_utf16_to_utf8_n(w, (int)len, s, cap, &out);
    s[out] = '\0';
    return s;
}
static uint16_t *rt_gui_wdup(const uint16_t *w, int n) {
    if (!w) return NULL;
    size_t len = n < 0 ? rt_wcslen16(w) : (size_t)n;
    uint16_t *r = (uint16_t *)rt_gui_xalloc((len + 1) * 2);
    memcpy(r, w, len * 2);
    r[len] = 0;
    return r;
}
static int rt_wcsicmp16(const uint16_t *a, const uint16_t *b) {
    for (;; a++, b++) {
        uint16_t x = *a, y = *b;
        if (x >= 'a' && x <= 'z') x -= 32;
        if (y >= 'a' && y <= 'z') y -= 32;
        if (x != y || !x) return (int)x - (int)y;
    }
}
/* Copy `src` into a guest UTF-16 buffer of `cap` units with NUL, as GetWindowTextW does.
   Returns the units copied, without the NUL. */
static int rt_gui_copy_w(uint16_t *dst, int cap, const uint16_t *src) {
    if (!dst || cap <= 0) return 0;
    int n = (int)rt_wcslen16(src);
    if (n > cap - 1) n = cap - 1;
    if (n > 0) memcpy(dst, src, (size_t)n * 2);
    dst[n] = 0;
    return n;
}
/* Same for a guest ANSI (UTF-8) buffer: never splits a UTF-8 sequence. Returns bytes. */
static int rt_gui_copy_a(char *dst, int cap, const uint16_t *src) {
    if (!dst || cap <= 0) return 0;
    char *s = rt_gui_w2a(src, -1);
    int n = (int)strlen(s);
    if (n > cap - 1) {
        n = cap - 1;
        while (n > 0 && ((unsigned char)s[n] & 0xC0u) == 0x80u) n--;
    }
    memcpy(dst, s, (size_t)n);
    dst[n] = 0;
    free(s);
    return n;
}

/* A string argument that may also be an integer resource ID or atom: a UTF-16 copy (caller
   frees), or NULL for an integer. */
static uint16_t *rt_arg_wstr(uint64_t p, bool wide) {
    if (!p || RT_IS_INTRES(p)) return NULL;
    return wide ? rt_gui_wdup((const uint16_t *)(uintptr_t)p, -1) : rt_gui_a2w((const char *)(uintptr_t)p, -1);
}

/* ---- rectangles (Windows RECT: left, top, right, bottom; right and bottom exclusive) ---- */
typedef struct { int32_t l, t, r, b; } RtRect;
static inline RtRect rt_rect(int32_t l, int32_t t, int32_t r, int32_t b) { RtRect x = { l, t, r, b }; return x; }
static inline bool rt_rect_empty(RtRect a) { return a.r <= a.l || a.b <= a.t; }
static inline RtRect rt_rect_isect(RtRect a, RtRect b) {
    RtRect r = { RT_MAX(a.l, b.l), RT_MAX(a.t, b.t), RT_MIN(a.r, b.r), RT_MIN(a.b, b.b) };
    if (rt_rect_empty(r)) r = rt_rect(0, 0, 0, 0);
    return r;
}
static inline RtRect rt_rect_union(RtRect a, RtRect b) {
    if (rt_rect_empty(a)) return b;
    if (rt_rect_empty(b)) return a;
    return rt_rect(RT_MIN(a.l, b.l), RT_MIN(a.t, b.t), RT_MAX(a.r, b.r), RT_MAX(a.b, b.b));
}
static inline RtRect rt_rect_offset(RtRect a, int32_t dx, int32_t dy) { return rt_rect(a.l + dx, a.t + dy, a.r + dx, a.b + dy); }
static inline bool rt_rect_has(RtRect a, int32_t x, int32_t y) { return x >= a.l && x < a.r && y >= a.t && y < a.b; }
static inline RtRect rt_rect_read(const void *p) { RtRect r; memcpy(&r, p, 16); return r; }
static inline void rt_rect_write(void *p, RtRect r) { if (p) memcpy(p, &r, 16); }

/* ---- regions: sets of disjoint rectangles ----
   Small and simple: operations split rectangles directly, which is fine for the update and
   clip regions apps build (a few dozen rectangles). */
typedef struct { int n, cap; RtRect *r; } RtRgn;
static void rt_rgn_init(RtRgn *g) { g->n = 0; g->cap = 0; g->r = NULL; }
static void rt_rgn_free(RtRgn *g) { free(g->r); rt_rgn_init(g); }
static void rt_rgn_push(RtRgn *g, RtRect a) {
    if (rt_rect_empty(a)) return;
    if (g->n == g->cap) {
        g->cap = g->cap ? g->cap * 2 : 8;
        RtRect *nr = (RtRect *)realloc(g->r, (size_t)g->cap * sizeof(RtRect));
        if (!nr) rt_trap("out of memory in a region");
        g->r = nr;
    }
    g->r[g->n++] = a;
}
static RtRect rt_rgn_bounds(const RtRgn *g) {
    RtRect b = rt_rect(0, 0, 0, 0);
    for (int i = 0; i < g->n; i++) b = rt_rect_union(b, g->r[i]);
    return b;
}
static void rt_rgn_set_rect(RtRgn *g, RtRect a) { g->n = 0; rt_rgn_push(g, a); }
static void rt_rgn_copy(RtRgn *dst, const RtRgn *src) {
    dst->n = 0;
    for (int i = 0; i < src->n; i++) rt_rgn_push(dst, src->r[i]);
}
/* Append a - b (at most four rectangles) to out. */
static void rt_rect_sub_into(RtRgn *out, RtRect a, RtRect b) {
    RtRect i = rt_rect_isect(a, b);
    if (rt_rect_empty(i)) { rt_rgn_push(out, a); return; }
    rt_rgn_push(out, rt_rect(a.l, a.t, a.r, i.t));       /* above */
    rt_rgn_push(out, rt_rect(a.l, i.b, a.r, a.b));       /* below */
    rt_rgn_push(out, rt_rect(a.l, i.t, i.l, i.b));       /* left */
    rt_rgn_push(out, rt_rect(i.r, i.t, a.r, i.b));       /* right */
}
static void rt_rgn_sub_rect(RtRgn *g, RtRect b) {
    if (rt_rect_empty(b) || g->n == 0) return;
    RtRgn out; rt_rgn_init(&out);
    for (int i = 0; i < g->n; i++) rt_rect_sub_into(&out, g->r[i], b);
    free(g->r);
    *g = out;
}
static void rt_rgn_sub(RtRgn *g, const RtRgn *b) { for (int i = 0; i < b->n; i++) rt_rgn_sub_rect(g, b->r[i]); }
static void rt_rgn_add_rect(RtRgn *g, RtRect a) {
    if (rt_rect_empty(a)) return;
    /* Keep the rectangles disjoint: add only the parts of `a` not already covered. */
    RtRgn piece; rt_rgn_init(&piece);
    rt_rgn_push(&piece, a);
    for (int i = 0; i < g->n && piece.n; i++) rt_rgn_sub_rect(&piece, g->r[i]);
    for (int i = 0; i < piece.n; i++) rt_rgn_push(g, piece.r[i]);
    rt_rgn_free(&piece);
}
static void rt_rgn_add(RtRgn *g, const RtRgn *b) { for (int i = 0; i < b->n; i++) rt_rgn_add_rect(g, b->r[i]); }
static void rt_rgn_and_rect(RtRgn *g, RtRect a) {
    int k = 0;
    for (int i = 0; i < g->n; i++) {
        RtRect x = rt_rect_isect(g->r[i], a);
        if (!rt_rect_empty(x)) g->r[k++] = x;
    }
    g->n = k;
}
static void rt_rgn_and(RtRgn *g, const RtRgn *b) {
    RtRgn out; rt_rgn_init(&out);
    for (int i = 0; i < g->n; i++)
        for (int j = 0; j < b->n; j++) rt_rgn_push(&out, rt_rect_isect(g->r[i], b->r[j]));
    free(g->r);
    *g = out;
}
static void rt_rgn_xor(RtRgn *g, const RtRgn *b) {
    RtRgn a_minus_b; rt_rgn_init(&a_minus_b); rt_rgn_copy(&a_minus_b, g); rt_rgn_sub(&a_minus_b, b);
    RtRgn b_minus_a; rt_rgn_init(&b_minus_a); rt_rgn_copy(&b_minus_a, b); rt_rgn_sub(&b_minus_a, g);
    rt_rgn_free(g);
    *g = a_minus_b;
    rt_rgn_add(g, &b_minus_a);
    rt_rgn_free(&b_minus_a);
}
static void rt_rgn_offset(RtRgn *g, int32_t dx, int32_t dy) { for (int i = 0; i < g->n; i++) g->r[i] = rt_rect_offset(g->r[i], dx, dy); }
static bool rt_rgn_has(const RtRgn *g, int32_t x, int32_t y) {
    for (int i = 0; i < g->n; i++) if (rt_rect_has(g->r[i], x, y)) return true;
    return false;
}
static bool rt_rgn_hits_rect(const RtRgn *g, RtRect a) {
    for (int i = 0; i < g->n; i++) if (!rt_rect_empty(rt_rect_isect(g->r[i], a))) return true;
    return false;
}
/* Windows region complexity: NULLREGION 1, SIMPLEREGION 2, COMPLEXREGION 3. */
static int rt_rgn_kind(const RtRgn *g) { return g->n == 0 ? 1 : g->n == 1 ? 2 : 3; }

/* ---- colors ---- */
/* COLORREF 0x00BBGGRR -> surface pixel 0x00RRGGBB (BGRA bytes in memory, as a 32bpp DIB). */
static inline uint32_t rt_cr_to_px(uint32_t cr) { return ((cr & 0xFFu) << 16) | (cr & 0xFF00u) | ((cr >> 16) & 0xFFu); }
static inline uint32_t rt_px_to_cr(uint32_t px) { return ((px >> 16) & 0xFFu) | (px & 0xFF00u) | ((px & 0xFFu) << 16); }

/* ---- logging ---- */
static bool rt_gui_trace_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("ROSETTOST_GUI_TRACE"); on = (e && *e && strcmp(e, "0") != 0) ? 1 : 0; }
    return on == 1;
}
#define RT_GUI_TRACE(...) do { if (rt_gui_trace_on()) { fprintf(stderr, "[rosettost gui] " __VA_ARGS__); fputc('\n', stderr); } } while (0)
