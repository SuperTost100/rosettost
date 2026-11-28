//! The user32 and shell32 calls console programs make: the wsprintf formatter, character
//! stepping, the known folders, and the questions about windows a console program asks (is there
//! a foreground window, a mouse capture, a clipboard owner, queued input?). The window questions
//! read the GUI glue's own window table, so a program that does create windows gets answers
//! about those.
//!
//! The GUI work in `gui_glue.rs` owns user32 and shell32. These lowerings stay apart from it and
//! small, so that work can absorb them.

/// wsprintf and the known folders. Emitted with the system information glue, after the OLE
/// glue whose task allocator SHGetKnownFolderPath returns its string from.
pub const GLUE_CONSOLE_SYS_C: &str = r##"
/* --- user32 wsprintf --- */
/* The arguments of a wsprintf call: Win64 passes them in 8-byte slots after the format, x86
   guests in 4-byte stack slots, and a va_list (wvsprintf) is the address of the next slot. */
#ifdef RT_ARCH_X86
typedef struct { uint32_t a; } RtWsVa;
static RtWsVa rt_ws_va_start(CpuState *c, int first) { (void)c; (void)first; RtWsVa v = { g_x86_va }; return v; }
static RtWsVa rt_ws_va_list(uint64_t ap) { RtWsVa v = { (uint32_t)ap }; return v; }
static uint64_t rt_ws_next(RtWsVa *v) { uint32_t x = rd32_x86(v->a); v->a += 4u; return x; }
static uint64_t rt_ws_next64(RtWsVa *v) { uint64_t lo = rt_ws_next(v); return lo | (rt_ws_next(v) << 32); }
static const void *rt_ws_ptr(uint64_t v) { return rt_x86_host((uint32_t)v); }
#define RT_WS_PTR_DIGITS 8
#else
typedef struct { uint64_t a, na, b, k; } RtWsVa;
static RtWsVa rt_ws_va_start(CpuState *c, int first) {
    wr64(c->rsp + 0x00, c->rcx);
    wr64(c->rsp + 0x08, c->rdx);
    wr64(c->rsp + 0x10, c->r8);
    wr64(c->rsp + 0x18, c->r9);
#ifdef RT_ARCH_ARM64
    /* x0-x7 sit in the call frame rt_arm64_call_api built, the rest on the guest stack. */
    if (first >= 8) { RtWsVa v = { c->sp + 8u * (uint64_t)(first - 8), UINT64_MAX, 0, 0 }; return v; }
    RtWsVa v = { c->rsp + 8u * (uint64_t)first, (uint64_t)(8 - first), c->sp, 0 };
    return v;
#else
    RtWsVa v = { c->rsp + 8u * (uint64_t)first, UINT64_MAX, 0, 0 };
    return v;
#endif
}
static RtWsVa rt_ws_va_list(uint64_t ap) { RtWsVa v = { ap, UINT64_MAX, 0, 0 }; return v; }
static uint64_t rt_ws_next(RtWsVa *v) {
    uint64_t k = v->k++;
    return k < v->na ? rd64(v->a + 8u * k) : rd64(v->b + 8u * (k - v->na));
}
static uint64_t rt_ws_next64(RtWsVa *v) { return rt_ws_next(v); }
static const void *rt_ws_ptr(uint64_t v) { return (const void *)(uintptr_t)v; }
#define RT_WS_PTR_DIGITS 16
#endif

/* wsprintf writes at most 1024 characters, the terminator included. */
#define RT_WS_MAX 1024u
typedef struct { void *buf; bool wide; size_t n; } RtWsOut;
static void rt_ws_put(RtWsOut *o, uint32_t u) {
    if (o->n >= RT_WS_MAX - 1u) return;
    if (o->wide) ((uint16_t *)o->buf)[o->n++] = (uint16_t)u;
    else ((uint8_t *)o->buf)[o->n++] = (uint8_t)u;
}
static void rt_ws_pad(RtWsOut *o, uint32_t u, size_t count) { while (count--) rt_ws_put(o, u); }
static uint32_t rt_ws_fmt(const void *f, size_t i, bool wide) {
    return wide ? ((const uint16_t *)f)[i] : ((const uint8_t *)f)[i];
}

/* Text of a %s or %c argument in the output's unit (UTF-16 for wide output, ANSI, which is
   UTF-8 here, for narrow output). */
static size_t rt_ws_text(const void *s, bool s_wide, bool out_wide, size_t max_units, uint16_t *tmp) {
    size_t n = 0;
    if (s_wide == out_wide) {
        const uint16_t *w = (const uint16_t *)s;
        const uint8_t *b = (const uint8_t *)s;
        while (n < max_units && (s_wide ? w[n] : b[n])) { tmp[n] = s_wide ? w[n] : b[n]; n++; }
        return n;
    }
    if (s_wide) {
        /* UTF-16 into UTF-8 bytes. */
        const uint16_t *w = (const uint16_t *)s;
        for (size_t i = 0; w[i] && n < max_units; i++) {
            uint32_t cp = w[i];
            if (cp >= 0xD800 && cp <= 0xDBFF && w[i + 1] >= 0xDC00 && w[i + 1] <= 0xDFFF) {
                cp = 0x10000u + ((cp - 0xD800u) << 10) + (w[i + 1] - 0xDC00u);
                i++;
            } else if (cp >= 0xD800 && cp <= 0xDFFF) cp = '?';
            uint8_t b[4]; size_t k;
            if (cp < 0x80) { b[0] = (uint8_t)cp; k = 1; }
            else if (cp < 0x800) { b[0] = (uint8_t)(0xC0 | (cp >> 6)); b[1] = (uint8_t)(0x80 | (cp & 0x3F)); k = 2; }
            else if (cp < 0x10000) { b[0] = (uint8_t)(0xE0 | (cp >> 12)); b[1] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F)); b[2] = (uint8_t)(0x80 | (cp & 0x3F)); k = 3; }
            else { b[0] = (uint8_t)(0xF0 | (cp >> 18)); b[1] = (uint8_t)(0x80 | ((cp >> 12) & 0x3F)); b[2] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F)); b[3] = (uint8_t)(0x80 | (cp & 0x3F)); k = 4; }
            if (n + k > max_units) break;
            for (size_t j = 0; j < k; j++) tmp[n++] = b[j];
        }
        return n;
    }
    /* ANSI (UTF-8) bytes into UTF-16 units; a byte that starts no valid sequence stands for itself. */
    const uint8_t *b = (const uint8_t *)s;
    size_t i = 0;
    while (b[i] && n < max_units) {
        uint32_t cp = b[i];
        size_t k = 1;
        if (cp >= 0xC2 && cp <= 0xDF && (b[i + 1] & 0xC0) == 0x80) { cp = ((cp & 0x1F) << 6) | (b[i + 1] & 0x3F); k = 2; }
        else if (cp >= 0xE0 && cp <= 0xEF && (b[i + 1] & 0xC0) == 0x80 && (b[i + 2] & 0xC0) == 0x80) {
            cp = ((cp & 0x0F) << 12) | ((b[i + 1] & 0x3Fu) << 6) | (b[i + 2] & 0x3F); k = 3;
        } else if (cp >= 0xF0 && cp <= 0xF4 && (b[i + 1] & 0xC0) == 0x80 && (b[i + 2] & 0xC0) == 0x80 && (b[i + 3] & 0xC0) == 0x80) {
            cp = ((cp & 0x07) << 18) | ((b[i + 1] & 0x3Fu) << 12) | ((b[i + 2] & 0x3Fu) << 6) | (b[i + 3] & 0x3F); k = 4;
        }
        if (cp >= 0x10000) {
            if (n + 2 > max_units) break;
            cp -= 0x10000;
            tmp[n++] = (uint16_t)(0xD800 + (cp >> 10));
            tmp[n++] = (uint16_t)(0xDC00 + (cp & 0x3FF));
        } else tmp[n++] = (uint16_t)cp;
        i += k;
    }
    return n;
}

/* The user32 wsprintf format rules: %[-][#][0][width][.precision][h|l|w|I64]type with the types
   c C d i u x X s S p and %%; no floating point and no '*'. In the narrow functions %s and %c
   take narrow arguments and %S and %C wide ones, the other way round in the wide functions, and
   h or l/w picks one explicitly. %p prints the pointer as zero-padded upper-case hex. An unknown
   type prints nothing, as user32 does. Returns the characters written without the terminator. */
static int rt_wsprintf_core(void *dst, bool wide, const void *fmt, RtWsVa va) {
    /* Narrow output collects bytes in the same buffer. */
    uint16_t buf16[RT_WS_MAX];
    RtWsOut o = { buf16, wide, 0 };
    uint16_t tmp[RT_WS_MAX];
    size_t i = 0;
    for (;;) {
        uint32_t ch = rt_ws_fmt(fmt, i, wide);
        if (!ch) break;
        i++;
        if (ch != '%') { rt_ws_put(&o, ch); continue; }
        bool left = false, alt = false, zero = false;
        for (;; i++) {
            ch = rt_ws_fmt(fmt, i, wide);
            if (ch == '-') left = true;
            else if (ch == '#') alt = true;
            else if (ch == '0') zero = true;
            else break;
        }
        size_t width = 0;
        while (ch >= '0' && ch <= '9') { if (width < RT_WS_MAX) width = width * 10 + (ch - '0'); ch = rt_ws_fmt(fmt, ++i, wide); }
        long prec = -1;
        if (ch == '.') {
            prec = 0;
            ch = rt_ws_fmt(fmt, ++i, wide);
            while (ch >= '0' && ch <= '9') { if (prec < (long)RT_WS_MAX) prec = prec * 10 + (long)(ch - '0'); ch = rt_ws_fmt(fmt, ++i, wide); }
        }
        int size = 0; /* 'h', 'l' (also w) or 64 */
        if (ch == 'h') { size = 'h'; ch = rt_ws_fmt(fmt, ++i, wide); }
        else if (ch == 'l' || ch == 'w') { size = 'l'; ch = rt_ws_fmt(fmt, ++i, wide); }
        else if (ch == 'I' && rt_ws_fmt(fmt, i + 1, wide) == '6' && rt_ws_fmt(fmt, i + 2, wide) == '4') { size = 64; i += 3; ch = rt_ws_fmt(fmt, i, wide); }
        if (!ch) break;
        i++;
        switch (ch) {
        case '%': rt_ws_put(&o, '%'); break;
        case 'c': case 'C': {
            bool arg_wide = size == 'h' ? false : size == 'l' ? true : ((ch == 'C') != wide);
            uint64_t v = rt_ws_next(&va);
            size_t n;
            if (arg_wide) { uint16_t s[2] = { (uint16_t)v, 0 }; n = rt_ws_text(s, true, wide, RT_WS_MAX, tmp); }
            else { uint8_t s[2] = { (uint8_t)v, 0 }; n = rt_ws_text(s, false, wide, RT_WS_MAX, tmp); }
            if (!left && width > n) rt_ws_pad(&o, ' ', width - n);
            for (size_t k = 0; k < n; k++) rt_ws_put(&o, tmp[k]);
            if (left && width > n) rt_ws_pad(&o, ' ', width - n);
            break;
        }
        case 's': case 'S': {
            bool arg_wide = size == 'h' ? false : size == 'l' ? true : ((ch == 'S') != wide);
            const void *s = rt_ws_ptr(rt_ws_next(&va));
            size_t max = prec >= 0 ? (size_t)prec : RT_WS_MAX;
            if (max > RT_WS_MAX) max = RT_WS_MAX;
            size_t n = s ? rt_ws_text(s, arg_wide, wide, max, tmp) : rt_ws_text("(null)", false, wide, max, tmp);
            if (!left && width > n) rt_ws_pad(&o, ' ', width - n);
            for (size_t k = 0; k < n; k++) rt_ws_put(&o, tmp[k]);
            if (left && width > n) rt_ws_pad(&o, ' ', width - n);
            break;
        }
        case 'd': case 'i': case 'u': case 'x': case 'X': case 'p': {
            uint64_t raw;
            bool neg = false;
            if (ch == 'p') {
                raw = RT_WS_PTR_DIGITS == 16 ? rt_ws_next64(&va) : (uint32_t)rt_ws_next(&va);
                ch = 'X'; zero = true; if (width < RT_WS_PTR_DIGITS) width = RT_WS_PTR_DIGITS; left = false;
            } else if (size == 64) raw = rt_ws_next64(&va);
            else raw = (uint32_t)rt_ws_next(&va);
            if (size == 'h') raw = (ch == 'd' || ch == 'i') ? (uint64_t)(int64_t)(int16_t)raw : (uint16_t)raw;
            if (ch == 'd' || ch == 'i') {
                int64_t sv = size == 64 ? (int64_t)raw : (size == 'h' ? (int64_t)raw : (int64_t)(int32_t)(uint32_t)raw);
                if (sv < 0) { neg = true; raw = (uint64_t)0 - (uint64_t)sv; } else raw = (uint64_t)sv;
            }
            char digits[24];
            size_t nd = 0;
            unsigned base = (ch == 'x' || ch == 'X') ? 16u : 10u;
            const char *set = ch == 'X' ? "0123456789ABCDEF" : "0123456789abcdef";
            do { digits[nd++] = set[raw % base]; raw /= base; } while (raw);
            size_t zeros = (prec >= 0 && (size_t)prec > nd) ? (size_t)prec - nd : 0;
            const char *prefix = neg ? "-" : (alt && base == 16u) ? (ch == 'X' ? "0X" : "0x") : "";
            size_t plen = strlen(prefix);
            size_t body = plen + zeros + nd;
            if (zero && !left && width > body) { zeros += width - body; body = width; }
            if (!left && width > body) rt_ws_pad(&o, ' ', width - body);
            for (size_t k = 0; k < plen; k++) rt_ws_put(&o, (uint8_t)prefix[k]);
            rt_ws_pad(&o, '0', zeros);
            while (nd) rt_ws_put(&o, (uint8_t)digits[--nd]);
            if (left && width > body) rt_ws_pad(&o, ' ', width - body);
            break;
        }
        default: break;
        }
    }
    if (wide) { memcpy(dst, buf16, o.n * 2u); ((uint16_t *)dst)[o.n] = 0; }
    else { memcpy(dst, buf16, o.n); ((uint8_t *)dst)[o.n] = 0; }
    return (int)o.n;
}

/* --- shell32 known folders --- */
/* The Mac and Linux folders behind the Windows known folders and CSIDLs, as host paths. */
enum { RT_KF_NONE, RT_KF_PROFILE, RT_KF_ROAMING, RT_KF_LOCAL, RT_KF_DOCUMENTS, RT_KF_DOWNLOADS,
       RT_KF_DESKTOP, RT_KF_MUSIC, RT_KF_PICTURES, RT_KF_VIDEOS, RT_KF_PROGRAM_DATA, RT_KF_WINDOWS,
       RT_KF_SYSTEM, RT_KF_PROGRAM_FILES, RT_KF_FONTS, RT_KF_PUBLIC, RT_KF_USER_PROFILES, RT_KF_TEMPLATES };

static bool rt_kf_host_path(int kf, char *out, size_t cap) {
    const char *home = getenv("HOME");
    if (!home || !*home) home = "/";
    const char *xdg = NULL;
    switch (kf) {
    case RT_KF_PROFILE: snprintf(out, cap, "%s", home); return true;
#ifdef __APPLE__
    case RT_KF_ROAMING: case RT_KF_LOCAL: snprintf(out, cap, "%s/Library/Application Support", home); return true;
    case RT_KF_VIDEOS: snprintf(out, cap, "%s/Movies", home); return true;
    case RT_KF_PROGRAM_DATA: snprintf(out, cap, "/Library/Application Support"); return true;
    case RT_KF_PROGRAM_FILES: snprintf(out, cap, "/Applications"); return true;
    case RT_KF_FONTS: snprintf(out, cap, "/System/Library/Fonts"); return true;
    case RT_KF_PUBLIC: snprintf(out, cap, "/Users/Shared"); return true;
    case RT_KF_TEMPLATES: return false;
#else
    case RT_KF_ROAMING:
        xdg = getenv("XDG_CONFIG_HOME");
        if (xdg && xdg[0] == '/') snprintf(out, cap, "%s", xdg); else snprintf(out, cap, "%s/.config", home);
        return true;
    case RT_KF_LOCAL:
        xdg = getenv("XDG_DATA_HOME");
        if (xdg && xdg[0] == '/') snprintf(out, cap, "%s", xdg); else snprintf(out, cap, "%s/.local/share", home);
        return true;
    case RT_KF_VIDEOS: snprintf(out, cap, "%s/Videos", home); return true;
    case RT_KF_PROGRAM_DATA: snprintf(out, cap, "/usr/share"); return true;
    case RT_KF_PROGRAM_FILES: snprintf(out, cap, "/opt"); return true;
    case RT_KF_FONTS: snprintf(out, cap, "/usr/share/fonts"); return true;
    case RT_KF_PUBLIC: return false;
    case RT_KF_TEMPLATES: snprintf(out, cap, "%s/Templates", home); return true;
#endif
    case RT_KF_DOCUMENTS: snprintf(out, cap, "%s/Documents", home); return true;
    case RT_KF_DOWNLOADS: snprintf(out, cap, "%s/Downloads", home); return true;
    case RT_KF_DESKTOP: snprintf(out, cap, "%s/Desktop", home); return true;
    case RT_KF_MUSIC: snprintf(out, cap, "%s/Music", home); return true;
    case RT_KF_PICTURES: snprintf(out, cap, "%s/Pictures", home); return true;
    /* GetWindowsDirectory and GetSystemDirectory answer C:\usr and C:\usr\lib. */
    case RT_KF_WINDOWS: snprintf(out, cap, "/usr"); return true;
    case RT_KF_SYSTEM: snprintf(out, cap, "/usr/lib"); return true;
    case RT_KF_USER_PROFILES: {
        snprintf(out, cap, "%s", home);
        char *s = strrchr(out, '/');
        if (s && s != out) *s = '\0'; else snprintf(out, cap, "/");
        return true;
    }
    default: return false;
    }
}

static int rt_kf_from_guid(const uint8_t *g) {
    static const struct { uint32_t d1; uint16_t d2, d3; uint8_t d4[8]; int kf; } map[] = {
        { 0x5e6c858fu, 0x0e22, 0x4760, { 0x9a, 0xfe, 0xea, 0x33, 0x17, 0xb6, 0x71, 0x73 }, RT_KF_PROFILE },
        { 0x3eb685dbu, 0x65f9, 0x4cf6, { 0xa0, 0x3a, 0xe3, 0xef, 0x65, 0x72, 0x9f, 0x3d }, RT_KF_ROAMING },
        { 0xf1b32785u, 0x6fba, 0x4fcf, { 0x9d, 0x55, 0x7b, 0x8e, 0x7f, 0x15, 0x70, 0x91 }, RT_KF_LOCAL },
        { 0xa520a1a4u, 0x1780, 0x4ff6, { 0xbd, 0x18, 0x16, 0x73, 0x43, 0xc5, 0xaf, 0x16 }, RT_KF_LOCAL }, /* LocalAppDataLow */
        { 0xfdd39ad0u, 0x238f, 0x46af, { 0xad, 0xb4, 0x6c, 0x85, 0x48, 0x03, 0x69, 0xc7 }, RT_KF_DOCUMENTS },
        { 0x374de290u, 0x123f, 0x4565, { 0x91, 0x64, 0x39, 0xc4, 0x92, 0x5e, 0x46, 0x7b }, RT_KF_DOWNLOADS },
        { 0xb4bfcc3au, 0xdb2c, 0x424c, { 0xb0, 0x29, 0x7f, 0xe9, 0x9a, 0x87, 0xc6, 0x41 }, RT_KF_DESKTOP },
        { 0x4bd8d571u, 0x6d19, 0x48d3, { 0xbe, 0x97, 0x42, 0x22, 0x20, 0x08, 0x0e, 0x43 }, RT_KF_MUSIC },
        { 0x33e28130u, 0x4e1e, 0x4676, { 0x83, 0x5a, 0x98, 0x39, 0x5c, 0x3b, 0xc3, 0xbb }, RT_KF_PICTURES },
        { 0x18989b1du, 0x99b5, 0x455b, { 0x84, 0x1c, 0xab, 0x7c, 0x74, 0xe4, 0xdd, 0xfc }, RT_KF_VIDEOS },
        { 0x62ab5d82u, 0xfdc1, 0x4dc3, { 0xa9, 0xdd, 0x07, 0x0d, 0x1d, 0x49, 0x5d, 0x97 }, RT_KF_PROGRAM_DATA },
        { 0xf38bf404u, 0x1d43, 0x42f2, { 0x93, 0x05, 0x67, 0xde, 0x0b, 0x28, 0xfc, 0x23 }, RT_KF_WINDOWS },
        { 0x1ac14e77u, 0x02e7, 0x4e5d, { 0xb7, 0x44, 0x2e, 0xb1, 0xae, 0x51, 0x98, 0xb7 }, RT_KF_SYSTEM },
        { 0x905e63b6u, 0xc1bf, 0x494e, { 0xb2, 0x9c, 0x65, 0xb7, 0x32, 0xd3, 0xd2, 0x1a }, RT_KF_PROGRAM_FILES },
        { 0x6d809377u, 0x6af0, 0x444b, { 0x89, 0x57, 0xa3, 0x77, 0x3f, 0x02, 0x20, 0x0e }, RT_KF_PROGRAM_FILES }, /* X64 */
        { 0x7c5a40efu, 0xa0fb, 0x4bfc, { 0x87, 0x4a, 0xc0, 0xf2, 0xe0, 0xb9, 0xfa, 0x8e }, RT_KF_PROGRAM_FILES }, /* X86 */
        { 0xfd228cb7u, 0xae11, 0x4ae3, { 0x86, 0x4c, 0x16, 0xf3, 0x91, 0x0a, 0xb8, 0xfe }, RT_KF_FONTS },
        { 0xdfdf76a2u, 0xc82a, 0x4d63, { 0x90, 0x6a, 0x56, 0x44, 0xac, 0x45, 0x73, 0x85 }, RT_KF_PUBLIC },
        { 0x0762d272u, 0xc50a, 0x4bb0, { 0xa3, 0x82, 0x69, 0x7d, 0xcd, 0x72, 0x9b, 0x80 }, RT_KF_USER_PROFILES },
        { 0xa63293e8u, 0x664e, 0x48db, { 0xa0, 0x79, 0xdf, 0x75, 0x9e, 0x05, 0x09, 0xf7 }, RT_KF_TEMPLATES },
    };
    uint32_t d1; uint16_t d2, d3;
    memcpy(&d1, g, 4); memcpy(&d2, g + 4, 2); memcpy(&d3, g + 6, 2);
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++)
        if (map[i].d1 == d1 && map[i].d2 == d2 && map[i].d3 == d3 && memcmp(map[i].d4, g + 8, 8) == 0) return map[i].kf;
    return RT_KF_NONE;
}

static int rt_kf_from_csidl(uint32_t csidl) {
    switch (csidl & 0xFFu) {
    case 0x00: case 0x10: return RT_KF_DESKTOP;     /* CSIDL_DESKTOP, CSIDL_DESKTOPDIRECTORY */
    case 0x05: return RT_KF_DOCUMENTS;              /* CSIDL_PERSONAL */
    case 0x0d: return RT_KF_MUSIC;
    case 0x0e: return RT_KF_VIDEOS;
    case 0x14: return RT_KF_FONTS;
    case 0x15: return RT_KF_TEMPLATES;
    case 0x1a: return RT_KF_ROAMING;                /* CSIDL_APPDATA */
    case 0x1c: return RT_KF_LOCAL;                  /* CSIDL_LOCAL_APPDATA */
    case 0x23: return RT_KF_PROGRAM_DATA;           /* CSIDL_COMMON_APPDATA */
    case 0x24: return RT_KF_WINDOWS;
    case 0x25: case 0x29: return RT_KF_SYSTEM;      /* CSIDL_SYSTEM, CSIDL_SYSTEMX86 */
    case 0x26: case 0x2a: return RT_KF_PROGRAM_FILES;
    case 0x27: return RT_KF_PICTURES;
    case 0x28: return RT_KF_PROFILE;
    default: return RT_KF_NONE;
    }
}

/* mkdir -p for KF_FLAG_CREATE and CSIDL_FLAG_CREATE. */
static bool rt_kf_mkdirs(const char *path) {
    char p[2048];
    snprintf(p, sizeof(p), "%s", path);
    for (char *s = p + 1; *s; s++) {
        if (*s != '/') continue;
        *s = '\0';
        if (mkdir(p, 0755) != 0 && errno != EEXIST) return false;
        *s = '/';
    }
    return mkdir(p, 0755) == 0 || errno == EEXIST;
}

/* The folder in Windows form, checked (or created) as the flags ask. 0 or an HRESULT. */
static uint32_t rt_kf_resolve(int kf, bool create, bool verify, char *win, size_t cap) {
    char host[2048];
    if (kf == RT_KF_NONE || !rt_kf_host_path(kf, host, sizeof(host))) return 0x80070057u; /* E_INVALIDARG */
    struct stat st;
    if (stat(host, &st) != 0 || !S_ISDIR(st.st_mode)) {
        if (create) { if (!rt_kf_mkdirs(host)) return 0x80070000u | (rt_errno_to_win32(errno) & 0xFFFFu); }
        else if (verify) return 0x80070002u; /* HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) */
    }
    if (!rt_host_to_win_path(host, win, cap)) return 0x800700CEu; /* ERROR_FILENAME_EXCED_RANGE */
    return 0;
}

/* SHGetKnownFolderPath(rfid, dwFlags, hToken, ppszPath): the path in a CoTaskMemAlloc'd string.
   hToken names a user, and this machine has one, so any token answers for the current user.
   KF_FLAG_CREATE 0x8000 creates the folder; without KF_FLAG_DONT_VERIFY 0x4000 a missing
   folder fails. *ppszPath is NULL on failure. out_slot is a native 8-byte slot (the x86 adapter
   converts it). */
static uint32_t rt_sh_known_folder_path(const uint8_t *guid, uint32_t flags, uint8_t *out_slot) {
    if (!out_slot) return 0x80070057u;
    memset(out_slot, 0, 8);
    if (!guid) return 0x80070057u;
    char win[2048];
    uint32_t hr = rt_kf_resolve(rt_kf_from_guid(guid), (flags & 0x8000u) != 0, (flags & 0x4000u) == 0, win, sizeof(win));
    if (hr) return hr;
    size_t need = rt_utf8_to_utf16_n(win, -1, NULL, 0);
    uint64_t p = RT_OLE_ALLOC(need * 2u);
    if (!p) return 0x8007000Eu; /* E_OUTOFMEMORY */
    rt_utf8_to_utf16_n(win, -1, (uint16_t *)(uintptr_t)p, need);
    memcpy(out_slot, &p, 8);
    return 0;
}

/* SHGetFolderPath(hwnd, csidl, hToken, dwFlags, pszPath): MAX_PATH characters into pszPath.
   S_FALSE when the CSIDL is valid but the folder does not exist, E_INVALIDARG for an unknown
   CSIDL; CSIDL_FLAG_CREATE (0x8000 in csidl) creates it. */
static uint32_t rt_sh_folder_path(uint32_t csidl, void *buf, bool wide) {
    if (!buf) return 0x80070057u;
    char win[2048];
    uint32_t hr = rt_kf_resolve(rt_kf_from_csidl(csidl), (csidl & 0x8000u) != 0, true, win, sizeof(win));
    if (hr == 0x80070002u) return 1u; /* S_FALSE */
    if (hr) return hr;
    if (wide) {
        size_t need = rt_utf8_to_utf16_n(win, -1, NULL, 0);
        if (need > 260) return 0x800700CEu;
        rt_utf8_to_utf16_n(win, -1, (uint16_t *)buf, 260);
    } else {
        size_t n = strlen(win);
        if (n >= 260) return 0x800700CEu;
        memcpy(buf, win, n + 1);
    }
    return 0;
}
"##;

/// The window questions. Emitted after the GUI glue, whose window table they read.
pub const GLUE_CONSOLE_GUI_C: &str = r##"
/* --- user32 window questions --- */
/* GetWindowLongPtr values the GUI glue keeps no field for, per window slot: GWLP_USERDATA,
   GWL_EXSTYLE and the extra window bytes. `gen` ties an entry to the window that owned the slot.
   shortcut: GWL_EXSTYLE starts at 0 because the GUI glue doesn't record CreateWindowEx's
   extended style, and the extra bytes accept any offset in the first 64 because the class's
   cbWndExtra isn't recorded either; read both from the window when the GUI glue keeps them. */
#define RT_CUI_EXTRA_BYTES 64
typedef struct { uint32_t gen; bool used; uint64_t userdata; uint32_t exstyle; uint8_t extra[RT_CUI_EXTRA_BYTES]; } RtCuiWndExtra;
static RtCuiWndExtra g_cui_wnd_extra[RT_MAX_WINDOWS];

/* The live window `hwnd` with the GUI lock held, or NULL (lock released) and
   ERROR_INVALID_WINDOW_HANDLE. */
static RtWindow *rt_cui_window_locked(uint64_t hwnd) {
    if (hwnd < RT_HANDLE_HWND_OFFSET || hwnd >= RT_HANDLE_HWND_OFFSET + RT_MAX_WINDOWS) { g_last_error = 1400; return NULL; }
    rt_gui_lock();
    RtWindow *w = &g_windows[hwnd - RT_HANDLE_HWND_OFFSET];
    if (!w->in_use) { rt_gui_unlock(); g_last_error = 1400; return NULL; }
    RtCuiWndExtra *x = &g_cui_wnd_extra[hwnd - RT_HANDLE_HWND_OFFSET];
    if (!x->used || x->gen != w->gen) { memset(x, 0, sizeof(*x)); x->used = true; x->gen = w->gen; }
    return w;
}

/* GWLP_HINSTANCE: the module whose code the window procedure is, as the guest sees module
   handles (a guest address on x86).
   shortcut: Windows returns the hInstance passed to CreateWindowEx, which the GUI glue doesn't
   record; the procedure's module is that instance unless a program creates windows for another
   module. Return the recorded instance once the window table keeps it. */
static uint64_t rt_cui_instance_of(uint64_t proc) {
    size_t n = sizeof(g_mod_meta) / sizeof(g_mod_meta[0]);
#ifdef RT_ARCH_X86
    uint64_t base = g_x86_img_va;
#else
    uint64_t base = g_image_base;
#endif
    uint32_t off = 0;
    if (proc >= base && proc - base < g_pe_image_size) {
        uint64_t rel = proc - base;
        for (size_t i = 0; i < n; i++) if (g_mod_meta[i].rva_offset <= rel && g_mod_meta[i].rva_offset >= off) off = g_mod_meta[i].rva_offset;
    }
    return base + off;
}

/* GetWindowLong(Ptr) and SetWindowLong(Ptr). `ptr_sized` is false for the LONG variants, which
   on 64-bit Windows refuse the pointer indexes (GWLP_WNDPROC, GWLP_HINSTANCE, GWLP_HWNDPARENT)
   and return the low 32 bits of the others. A successful set leaves the last error alone. */
static uint64_t rt_cui_window_long(uint64_t hwnd, int32_t index, bool set, uint64_t value, bool ptr_sized) {
#ifndef RT_ARCH_X86
    if (!ptr_sized && (index == -4 || index == -6 || index == -8)) { g_last_error = 1413; return 0; } /* ERROR_INVALID_INDEX */
#endif
    if (!ptr_sized) value = (uint64_t)(int64_t)(int32_t)value;
    RtWindow *w = rt_cui_window_locked(hwnd);
    if (!w) return 0;
    RtCuiWndExtra *x = &g_cui_wnd_extra[hwnd - RT_HANDLE_HWND_OFFSET];
    uint64_t old = 0;
    bool ok = true;
    switch (index) {
    case -4:  old = w->wndproc_va; if (set) w->wndproc_va = value; break;              /* GWLP_WNDPROC */
    case -6:  old = rt_cui_instance_of(w->wndproc_va); break;                           /* GWLP_HINSTANCE */
    case -8:  old = w->parent_hwnd; break;                                              /* GWLP_HWNDPARENT */
    case -12: old = w->control_id; if (set) w->control_id = value; break;               /* GWLP_ID */
    case -16: old = w->style; if (set) w->style = (uint32_t)value; break;               /* GWL_STYLE */
    case -20: old = x->exstyle; if (set) x->exstyle = (uint32_t)value; break;           /* GWL_EXSTYLE */
    case -21: old = x->userdata; if (set) x->userdata = value; break;                   /* GWLP_USERDATA */
    default: {
        size_t width = ptr_sized ? RT_PTR_SLOT : 4u;
        if (index < 0 || (size_t)index + width > RT_CUI_EXTRA_BYTES) { ok = false; break; }
        memcpy(&old, x->extra + index, width);
        if (set) memcpy(x->extra + index, &value, width);
        break;
    }
    }
    rt_gui_unlock();
    if (!ok) { g_last_error = 1413; return 0; }
    if (!ptr_sized) old = (uint64_t)(int64_t)(int32_t)old;
#ifdef RT_ARCH_X86
    old = (uint32_t)old;
#endif
    return old;
}

/* Class name `name` (narrow, wide, or an atom below 0x10000) as UTF-8; false for a bad name. */
static bool rt_cui_class_name(uint64_t name, bool wide, char *out, size_t cap) {
    if (name < 0x10000u) {
        if (name == 0 || name > RT_MAX_WND_CLASSES || !g_wnd_classes[name - 1].in_use) return false;
        snprintf(out, cap, "%s", g_wnd_classes[name - 1].name);
        return true;
    }
    if (wide) return rt_utf16_to_utf8((const uint16_t *)(uintptr_t)name, out, cap);
    snprintf(out, cap, "%s", (const char *)(uintptr_t)name);
    return true;
}

/* UnregisterClass(lpClassName, hInstance): ERROR_CLASS_DOES_NOT_EXIST for an unknown class and
   ERROR_CLASS_HAS_WINDOWS while a window of the class exists. */
static uint64_t rt_cui_unregister_class(uint64_t name, bool wide) {
    char cls[128];
    rt_gui_lock();
    bool known = rt_cui_class_name(name, wide, cls, sizeof(cls));
    int slot = -1;
    for (int i = 0; known && i < RT_MAX_WND_CLASSES && slot < 0; i++)
        if (g_wnd_classes[i].in_use && strcasecmp(g_wnd_classes[i].name, cls) == 0) slot = i;
    if (slot < 0) { rt_gui_unlock(); g_last_error = 1411; return 0; }
    for (int i = 0; i < RT_MAX_WINDOWS; i++) {
        if (g_windows[i].in_use && strcasecmp(g_windows[i].class_name, cls) == 0) { rt_gui_unlock(); g_last_error = 1412; return 0; }
    }
    g_wnd_classes[slot].in_use = false;
    rt_gui_unlock();
    return 1;
}

/* FindWindow(lpClassName, lpWindowName): the first top-level window of this program whose class
   and title match, ignoring case; a NULL argument matches any. Other programs' windows are not
   visible to a converted app. */
static uint64_t rt_cui_find_window(uint64_t cls_arg, uint64_t title_arg, bool wide) {
    char cls[128], title[1024];
    bool want_cls = cls_arg != 0, want_title = title_arg != 0;
    rt_gui_lock();
    if (want_cls && !rt_cui_class_name(cls_arg, wide, cls, sizeof(cls))) { rt_gui_unlock(); g_last_error = 1411; return 0; }
    if (want_title) {
        if (wide) { if (!rt_utf16_to_utf8((const uint16_t *)(uintptr_t)title_arg, title, sizeof(title))) { rt_gui_unlock(); return 0; } }
        else snprintf(title, sizeof(title), "%s", (const char *)(uintptr_t)title_arg);
    }
    uint64_t found = 0;
    for (int i = 0; i < RT_MAX_WINDOWS && !found; i++) {
        RtWindow *w = &g_windows[i];
        if (!w->in_use || w->parent_hwnd != 0) continue;
        if (want_cls && strcasecmp(w->class_name, cls) != 0) continue;
        if (want_title && strcasecmp(w->title, title) != 0) continue;
        found = w->hwnd;
    }
    rt_gui_unlock();
    return found;
}

/* GetForegroundWindow: the top-level window holding the keyboard focus, if it is one of ours. */
static uint64_t rt_cui_foreground_window(void) {
    rt_gui_lock();
    uint64_t h = g_focused_hwnd;
    for (int depth = 0; h && depth < RT_MAX_WINDOWS; depth++) {
        if (h < RT_HANDLE_HWND_OFFSET || h >= RT_HANDLE_HWND_OFFSET + RT_MAX_WINDOWS) { h = 0; break; }
        RtWindow *w = &g_windows[h - RT_HANDLE_HWND_OFFSET];
        if (!w->in_use) { h = 0; break; }
        if (!w->parent_hwnd) break;
        h = w->parent_hwnd;
    }
    rt_gui_unlock();
    return h;
}

/* GetQueueStatus(flags): HIWORD has the QS_* kinds of input in the queue now, LOWORD the ones
   that arrived since the last call. shortcut: "arrived since the last call" is approximated as
   "queued now but not reported by the previous call", and GetMessage/PeekMessage don't reset
   it; track arrivals in the GUI queue if a program depends on the exact low word. */
static _Thread_local uint32_t g_cui_last_qs = 0;
static uint64_t rt_cui_queue_status(uint32_t flags) {
    uint32_t now = 0;
    pthread_mutex_lock(&g_msg_mu);
    for (int i = 0; i < g_msg_count; i++) {
        uint32_t m = g_msg_queue[i].msg;
        if (m >= 0x100u && m <= 0x109u) now |= 0x1u;          /* QS_KEY */
        else if (m == 0x200u) now |= 0x2u;                    /* QS_MOUSEMOVE */
        else if (m >= 0x201u && m <= 0x20Eu) now |= 0x4u;     /* QS_MOUSEBUTTON */
        else if (m == 0x113u) now |= 0x10u;                   /* QS_TIMER */
        else if (m == 0x0Fu) now |= 0x20u;                    /* QS_PAINT */
        else if (m == 0x312u) now |= 0x80u;                   /* QS_HOTKEY */
        else now |= 0x8u;                                     /* QS_POSTMESSAGE */
    }
    pthread_mutex_unlock(&g_msg_mu);
    rt_gui_lock();
    for (int i = 0; i < RT_MAX_WINDOWS; i++) if (g_windows[i].in_use && g_windows[i].needs_paint) now |= 0x20u;
    rt_gui_unlock();
    uint32_t fresh = now & ~g_cui_last_qs;
    g_cui_last_qs = now;
    return ((uint64_t)(now & flags) << 16) | (fresh & flags);
}

/* GetCursorPos: the mouse position in Windows screen coordinates (origin at the top left of the
   main display). Without a window server (headless or Linux) there is no cursor, and the call
   fails with ERROR_ACCESS_DENIED as it does on a Windows desktop the process can't read. */
static uint64_t rt_cui_cursor_pos(uint8_t *pt) {
    if (!pt) { g_last_error = 87; return 0; }
#ifdef __APPLE__
    if (!rt_gui_is_headless()) {
        CGEventRef e = CGEventCreate(NULL);
        if (e) {
            CGPoint p = CGEventGetLocation(e);
            CFRelease(e);
            int32_t xy[2] = { rt_gui_round(p.x), rt_gui_round(p.y) };
            memcpy(pt, xy, 8);
            return 1;
        }
    }
#endif
    g_last_error = 5;
    return 0;
}

/* MessageBeep(uType): the system alert sound, or a terminal bell without a window server. FALSE
   when neither is possible. */
static uint64_t rt_cui_message_beep(void) {
#ifdef __APPLE__
    if (!rt_gui_is_headless()) { NSBeep(); return 1; }
#endif
    int fd = open("/dev/tty", O_WRONLY | O_NOCTTY);
    if (fd < 0) { g_last_error = 50; return 0; }
    ssize_t w = write(fd, "\a", 1);
    close(fd);
    if (w != 1) { g_last_error = 50; return 0; }
    return 1;
}
"##;

/// Lowering bodies.
pub fn api_body(sym: &str) -> Option<&'static str> {
    Some(match sym {
        // wsprintfA/W(lpOut, lpFmt, ...) are cdecl; wvsprintfA/W(lpOut, lpFmt, arglist).
        "rt_api_wsprintf_a" => {
            "if (!c->rcx || !c->rdx) { g_last_error = 87; c->rax = 0; return; } c->rax = (uint64_t)(int64_t)rt_wsprintf_core((void*)(uintptr_t)c->rcx, false, (const void*)(uintptr_t)c->rdx, rt_ws_va_start(c, 2));"
        }
        "rt_api_wsprintf_w" => {
            "if (!c->rcx || !c->rdx) { g_last_error = 87; c->rax = 0; return; } c->rax = (uint64_t)(int64_t)rt_wsprintf_core((void*)(uintptr_t)c->rcx, true, (const void*)(uintptr_t)c->rdx, rt_ws_va_start(c, 2));"
        }
        "rt_api_wvsprintf_a" => {
            "if (!c->rcx || !c->rdx) { g_last_error = 87; c->rax = 0; return; } c->rax = (uint64_t)(int64_t)rt_wsprintf_core((void*)(uintptr_t)c->rcx, false, (const void*)(uintptr_t)c->rdx, rt_ws_va_list(c->r8));"
        }
        "rt_api_wvsprintf_w" => {
            "if (!c->rcx || !c->rdx) { g_last_error = 87; c->rax = 0; return; } c->rax = (uint64_t)(int64_t)rt_wsprintf_core((void*)(uintptr_t)c->rcx, true, (const void*)(uintptr_t)c->rdx, rt_ws_va_list(c->r8));"
        }
        // CharPrevExA(CodePage, lpStart, lpCurrentChar, dwFlags), CharPrevA(lpStart, lpCurrent),
        // CharNextA(lpsz), CharNextExA(CodePage, lpCurrentChar, dwFlags). The ANSI code page is
        // UTF-8 here, which is no DBCS code page, so user32 steps one byte, as it does for
        // CP_UTF8 on Windows. CharPrev never goes before lpStart and CharNext stops at the NUL.
        "rt_api_char_prev_ex_a" => {
            "uint64_t _s = c->rdx, _p = c->r8; c->rax = (_p > _s) ? _p - 1u : _s;"
        }
        "rt_api_char_prev_a" => "c->rax = (c->rdx > c->rcx) ? c->rdx - 1u : c->rcx;",
        "rt_api_char_prev_w" => "c->rax = (c->rdx > c->rcx) ? c->rdx - 2u : c->rcx;",
        "rt_api_char_next_a" => "uint64_t _p = c->rcx; c->rax = (_p && rd8(_p)) ? _p + 1u : _p;",
        "rt_api_char_next_ex_a" => "uint64_t _p = c->rdx; c->rax = (_p && rd8(_p)) ? _p + 1u : _p;",
        "rt_api_char_next_w" => "uint64_t _p = c->rcx; c->rax = (_p && rd16(_p)) ? _p + 2u : _p;",
        // Window questions with no windows to answer about: no mouse capture (the GUI glue
        // doesn't capture), and no clipboard owner (converted apps don't own the clipboard).
        "rt_api_get_capture" | "rt_api_get_clipboard_owner" => "c->rax = 0;",
        "rt_api_get_foreground_window" => "c->rax = rt_cui_foreground_window();",
        "rt_api_get_queue_status" => "c->rax = rt_cui_queue_status((uint32_t)c->rcx);",
        "rt_api_get_cursor_pos" => "c->rax = rt_cui_cursor_pos((uint8_t*)(uintptr_t)c->rcx);",
        "rt_api_find_window_a" => "c->rax = rt_cui_find_window(c->rcx, c->rdx, false);",
        "rt_api_find_window_w" => "c->rax = rt_cui_find_window(c->rcx, c->rdx, true);",
        "rt_api_get_window_long_ptr" => {
            "c->rax = rt_cui_window_long(c->rcx, (int32_t)(uint32_t)c->rdx, false, 0, true);"
        }
        "rt_api_set_window_long_ptr" => {
            "c->rax = rt_cui_window_long(c->rcx, (int32_t)(uint32_t)c->rdx, true, c->r8, true);"
        }
        "rt_api_get_window_long" => {
            "c->rax = (uint32_t)rt_cui_window_long(c->rcx, (int32_t)(uint32_t)c->rdx, false, 0, false);"
        }
        "rt_api_set_window_long" => {
            "c->rax = (uint32_t)rt_cui_window_long(c->rcx, (int32_t)(uint32_t)c->rdx, true, c->r8, false);"
        }
        "rt_api_unregister_class_a" => "c->rax = rt_cui_unregister_class(c->rcx, false);",
        "rt_api_unregister_class_w" => "c->rax = rt_cui_unregister_class(c->rcx, true);",
        "rt_api_message_beep" => "c->rax = rt_cui_message_beep();",
        // WaitForInputIdle(hProcess, dwMilliseconds): child processes are native programs with
        // no Windows message queue, and for those user32 returns 0 at once.
        "rt_api_wait_for_input_idle" => {
            "uint64_t _h = c->rcx; if (_h == ~0ULL) { c->rax = 0; return; } pthread_mutex_lock(&g_ko_mu); RtKObj *_o = rt_ko_get_locked(_h); bool _ok = _o && _o->type == RT_KO_PROCESS; pthread_mutex_unlock(&g_ko_mu); if (!_ok) { g_last_error = 6; c->rax = 0xFFFFFFFFu; return; } c->rax = 0;"
        }
        // SHGetKnownFolderPath(rfid, dwFlags, hToken, ppszPath).
        "rt_api_sh_get_known_folder_path" => {
            "c->rax = rt_sh_known_folder_path((const uint8_t*)(uintptr_t)c->rcx, (uint32_t)c->rdx, (uint8_t*)(uintptr_t)c->r9);"
        }
        // SHGetFolderPathA/W(hwnd, csidl, hToken, dwFlags, pszPath at [rsp+0x20]).
        "rt_api_sh_get_folder_path_a" => {
            "c->rax = rt_sh_folder_path((uint32_t)c->rdx, (void*)(uintptr_t)rd64(c->rsp + 0x20), false);"
        }
        "rt_api_sh_get_folder_path_w" => {
            "c->rax = rt_sh_folder_path((uint32_t)c->rdx, (void*)(uintptr_t)rd64(c->rsp + 0x20), true);"
        }
        _ => return None,
    })
}
