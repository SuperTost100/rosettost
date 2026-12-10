//! The user32 calls console programs make that the GUI glue doesn't lower: the wsprintf
//! formatter, the code-page forms of character stepping, and WaitForInputIdle. The GUI glue in
//! `gui_glue.rs` owns the rest of user32 and shell32, including the window questions and the
//! known folders console programs ask about.

/// wsprintf. Emitted with the system information glue.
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
        for (size_t i = 0; n < max_units && w[i]; i++) {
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
    while (n < max_units && b[i]) {
        uint32_t cp = b[i];
        size_t k = 1;
        /* The second byte's range rules out overlong forms (after E0 and F0), the surrogates
           (after ED) and code points past U+10FFFF (after F4). Only a lead byte reads further,
           so %.8S of eight ASCII bytes never touches a ninth. */
        uint8_t b1 = cp >= 0xC2 ? b[i + 1] : 0;
        bool b1_ok = b1 >= (cp == 0xE0 ? 0xA0 : cp == 0xF0 ? 0x90 : 0x80) && b1 <= (cp == 0xED ? 0x9F : cp == 0xF4 ? 0x8F : 0xBF);
        if (cp >= 0xC2 && cp <= 0xDF && b1_ok) { cp = ((cp & 0x1F) << 6) | (b1 & 0x3F); k = 2; }
        else if (cp >= 0xE0 && cp <= 0xEF && b1_ok && (b[i + 2] & 0xC0) == 0x80) {
            cp = ((cp & 0x0F) << 12) | ((b[i + 1] & 0x3Fu) << 6) | (b[i + 2] & 0x3F); k = 3;
        } else if (cp >= 0xF0 && cp <= 0xF4 && b1_ok && (b[i + 2] & 0xC0) == 0x80 && (b[i + 3] & 0xC0) == 0x80) {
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
   type prints its letter and formatting goes on after it (glue_console_apps_win64.c checks
   that "a%qb" gives "aqb"). A precision limits the characters a string gives. For a string in
   the output's own encoding that also limits what is read, so %.8s never reads a ninth; a
   string in the other encoding can be read further, as %.1S reads both bytes of a two-byte
   UTF-8 character to give its one UTF-16 unit. Returns the characters written without the
   terminator. */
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
        default: rt_ws_put(&o, ch); break;
        }
    }
    if (wide) { memcpy(dst, buf16, o.n * 2u); ((uint16_t *)dst)[o.n] = 0; }
    else { memcpy(dst, buf16, o.n); ((uint8_t *)dst)[o.n] = 0; }
    return (int)o.n;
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
        // CharPrevExA(CodePage, lpStart, lpCurrentChar, dwFlags) and CharNextExA(CodePage,
        // lpCurrentChar, dwFlags). The ANSI code page is UTF-8 here, which is no DBCS code page,
        // so user32 steps one byte, as it does for CP_UTF8 on Windows. CharPrevExA never goes
        // before lpStart and CharNextExA stops at the NUL.
        "rt_api_char_prev_ex_a" => {
            "uint64_t _s = c->rdx, _p = c->r8; c->rax = (_p > _s) ? _p - 1u : _s;"
        }
        "rt_api_char_next_ex_a" => "uint64_t _p = c->rdx; c->rax = (_p && rd8(_p)) ? _p + 1u : _p;",
        // WaitForInputIdle(hProcess, dwMilliseconds): child processes are native programs with
        // no Windows message queue, and for those user32 returns 0 at once.
        "rt_api_wait_for_input_idle" => {
            "uint64_t _h = c->rcx; if (_h == ~0ULL) { c->rax = 0; return; } pthread_mutex_lock(&g_ko_mu); RtKObj *_o = rt_ko_get_locked(_h); bool _ok = _o && _o->type == RT_KO_PROCESS; pthread_mutex_unlock(&g_ko_mu); if (!_ok) { g_last_error = 6; c->rax = 0xFFFFFFFFu; return; } c->rax = 0;"
        }
        _ => return None,
    })
}
