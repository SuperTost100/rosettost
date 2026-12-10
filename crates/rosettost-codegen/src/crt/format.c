
/* ---- the Windows printf engine ----
   Formats into a growable buffer of bytes (narrow) or UTF-16 units (wide); callers then apply
   each function's truncation and return-value rules. Arguments are 8-byte guest slots (see
   rt_crt_va_start); a va_list is the address of the next slot.
   Microsoft size prefixes: h, hh, l (32-bit for integers, wide for c/s), ll, L, I (pointer
   size), I32, I64, j, z, t, w (wide). %s is the function's own width, %S the other one, %hs and
   %ls/%ws pick one; %Z prints ANSI_STRING/UNICODE_STRING. %n is refused unless
   _set_printf_count_output enabled it. Floating-point conversions go through the host's snprintf
   one at a time. */
#define RT_PF_WIDE 0x1u        /* the format and output are UTF-16 */
#define RT_PF_LEGACY_WIDE 0x2u /* in wide functions %s means wchar_t* (Microsoft's legacy rule) */
#define RT_PF_MSVCRT 0x4u      /* msvcrt.dll output: three-digit exponents, 1.#INF */
#define RT_PF_POSITIONAL 0x8u  /* %1$d style arguments (the _p functions) */
#define RT_PF_EXP3 0x10u       /* three-digit exponents only */

static int g_crt_printf_count_output = 0;
static int g_crt_output_format = 0; /* _TWO_DIGIT_EXPONENT = 1 */

typedef struct { uint8_t *buf; size_t len, cap; bool wide; bool oom; } RtOut;

static void rt_out_reserve(RtOut *o, size_t more) {
    size_t unit = o->wide ? 2 : 1;
    if (o->oom || o->len + more + 1 <= o->cap) return;
    size_t cap = o->cap ? o->cap : 256;
    while (cap < o->len + more + 1) cap *= 2;
    uint8_t *n = (uint8_t *)realloc(o->buf, cap * unit);
    if (!n) { o->oom = true; return; }
    o->buf = n;
    o->cap = cap;
}
static void rt_out_unit(RtOut *o, uint32_t u) {
    rt_out_reserve(o, 1);
    if (o->oom) return;
    if (o->wide) ((uint16_t *)o->buf)[o->len++] = (uint16_t)u;
    else o->buf[o->len++] = (uint8_t)u;
}
static void rt_out_repeat(RtOut *o, uint32_t u, size_t n) { while (n--) rt_out_unit(o, u); }
/* ASCII or UTF-8 bytes into the output (decoded to UTF-16 for wide output). */
static void rt_out_bytes(RtOut *o, const char *s, size_t n) {
    if (!o->wide) {
        rt_out_reserve(o, n);
        if (o->oom) return;
        memcpy(o->buf + o->len, s, n);
        o->len += n;
        return;
    }
    size_t i = 0;
    while (i < n) {
        uint32_t cp;
        size_t r = rt_crt_utf8_decode((const unsigned char *)s + i, n - i, &cp);
        if (r == 0 || r == (size_t)-2) { cp = (uint8_t)s[i]; r = 1; }
        if (cp >= 0x10000) { cp -= 0x10000; rt_out_unit(o, 0xD800 + (cp >> 10)); rt_out_unit(o, 0xDC00 + (cp & 0x3FF)); }
        else rt_out_unit(o, cp);
        i += r;
    }
}
/* UTF-16 units into the output (encoded to UTF-8 for narrow output). */
static void rt_out_wunits(RtOut *o, const uint16_t *s, size_t n) {
    if (o->wide) { for (size_t i = 0; i < n; i++) rt_out_unit(o, s[i]); return; }
    for (size_t i = 0; i < n; i++) {
        uint32_t cp = s[i];
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < n && s[i + 1] >= 0xDC00 && s[i + 1] <= 0xDFFF) {
            cp = 0x10000u + (((cp - 0xD800u) << 10) | (s[i + 1] - 0xDC00u));
            i++;
        } else if (cp >= 0xD800 && cp <= 0xDFFF) cp = 0xFFFD;
        char b[4];
        size_t k = rt_crt_utf8_encode(cp, b);
        rt_out_bytes(o, b, k);
    }
}
/* Units a string of the output's kind would take, for width padding. */
static size_t rt_out_measure_bytes(bool wide_out, const char *s, size_t n) {
    if (!wide_out) return n;
    return rt_utf8_to_utf16_n(s, (int)n, NULL, 0);
}
static size_t rt_out_measure_wunits(bool wide_out, const uint16_t *s, size_t n) {
    if (wide_out) return n;
    size_t total = 0;
    for (size_t i = 0; i < n; i++) {
        uint32_t cp = s[i];
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < n && s[i + 1] >= 0xDC00 && s[i + 1] <= 0xDFFF) { total += 4; i++; }
        else total += (cp < 0x80) ? 1 : (cp < 0x800) ? 2 : 3;
    }
    return total;
}

typedef struct { RtVaSrc src; uint64_t next; } RtVa;
#ifdef RT_ARCH_X86
/* x86 guests: 4-byte slots, 8 bytes for 64-bit integers and doubles; pointers are guest
   addresses. `next` is a byte offset. */
#define RT_PTR_BITS 32
static uint64_t rt_va_arg_n(RtVa *v, int pos, unsigned bytes) {
    /* shortcut: positional arguments (the _p functions) need each argument's size, which only a
       pass over the whole format knows; add that pass if an x86 app uses %1$d. */
    if (pos > 0) rt_trap("positional printf arguments are not supported for x86 guests yet");
    uint32_t at = v->src.a + (uint32_t)v->next;
    v->next += bytes;
    return bytes == 8 ? rd64_x86(at) : rd32_x86(at);
}
static uint64_t rt_va_ptr(RtVa *v, int pos) {
    uint32_t g = (uint32_t)rt_va_arg_n(v, pos, 4);
    return g ? (uint64_t)(uintptr_t)rt_x86_host(g) : 0;
}
#else
#define RT_PTR_BITS 64
static uint64_t rt_va_arg_n(RtVa *v, int pos, unsigned bytes) {
    (void)bytes; /* every argument is an 8-byte slot */
    if (pos > 0) return rt_va_slot(&v->src, (uint64_t)(pos - 1));
    return rt_va_slot(&v->src, v->next++);
}
static uint64_t rt_va_ptr(RtVa *v, int pos) { return rt_va_arg_n(v, pos, 8); }
#endif
/* An int-sized argument (and anything that is promoted to int). */
#define rt_va_arg(v, pos) rt_va_arg_n((v), (pos), 4)

static inline uint32_t rt_fmt_unit(const void *f, size_t i, bool wide) {
    return wide ? ((const uint16_t *)f)[i] : ((const uint8_t *)f)[i];
}
/* Whether a %c/%s (or %C/%S) argument is wide: l/w say wide, h says narrow; otherwise %c/%s
   follow the function (wide only under the legacy rule) and %C/%S are the opposite. */
static bool rt_fmt_wide_arg(uint32_t conv, int strw, bool wide_fn, unsigned legacy) {
    if (strw == 1) return true;
    if (strw == -1) return false;
    bool own = wide_fn && legacy;
    return (conv == 'C' || conv == 'S') ? !own : own;
}

/* Pads `body_len` units of content to `width`: left- or right-justified with spaces, or zero
   padding inserted after the sign/prefix (`prefix_len` units already in the output). */
typedef struct { bool left, plus, space, alt, zero; int width, prec; } RtSpec;

static void rt_fmt_emit_padded(RtOut *o, const RtSpec *sp, const char *prefix, const char *body, size_t body_len, bool allow_zero) {
    size_t plen = strlen(prefix);
    size_t total = plen + body_len;
    size_t pad = (sp->width > 0 && (size_t)sp->width > total) ? (size_t)sp->width - total : 0;
    if (!sp->left && !(sp->zero && allow_zero)) rt_out_repeat(o, ' ', pad);
    rt_out_bytes(o, prefix, plen);
    if (!sp->left && sp->zero && allow_zero) rt_out_repeat(o, '0', pad);
    rt_out_bytes(o, body, body_len);
    if (sp->left) rt_out_repeat(o, ' ', pad);
}

static void rt_fmt_integer(RtOut *o, const RtSpec *sp, uint32_t conv, uint64_t raw, int bits, bool is_signed) {
    uint64_t v = raw;
    if (bits == 8) v = is_signed ? (uint64_t)(int64_t)(int8_t)raw : (uint8_t)raw;
    else if (bits == 16) v = is_signed ? (uint64_t)(int64_t)(int16_t)raw : (uint16_t)raw;
    else if (bits == 32) v = is_signed ? (uint64_t)(int64_t)(int32_t)raw : (uint32_t)raw;
    bool neg = is_signed && (int64_t)v < 0;
    uint64_t mag = neg ? (uint64_t)0 - v : v;
    unsigned base = (conv == 'o') ? 8 : (conv == 'x' || conv == 'X' || conv == 'p') ? 16 : 10;
    const char *digits = (conv == 'X' || conv == 'p') ? "0123456789ABCDEF" : "0123456789abcdef";
    char tmp[80];
    size_t n = 0;
    while (mag) { tmp[n++] = digits[mag % base]; mag /= base; }
    int prec = (conv == 'p') ? RT_PTR_BITS / 4 : sp->prec; /* every digit of a pointer */
    size_t want = (prec < 0) ? (n ? n : 1) : (size_t)prec;
    if (prec == 0 && n == 0) want = 0;
    if (conv == 'o' && sp->alt && n >= want) want = n + 1; /* '#' with o: a leading 0 */
    size_t zeros = want > n ? want - n : 0;
    char prefix[4] = { 0 };
    if (neg) strcpy(prefix, "-");
    else if (is_signed && sp->plus) strcpy(prefix, "+");
    else if (is_signed && sp->space) strcpy(prefix, " ");
    if (sp->alt && raw != 0 && (conv == 'x' || conv == 'X')) strcat(prefix, conv == 'x' ? "0x" : "0X");
    size_t plen = strlen(prefix);
    size_t total = plen + zeros + n;
    size_t pad = (sp->width > 0 && (size_t)sp->width > total) ? (size_t)sp->width - total : 0;
    /* '0' is ignored when a precision is given, as in C. */
    bool zero_pad = sp->zero && !sp->left && (sp->prec < 0 || conv == 'p');
    if (!sp->left && !zero_pad) rt_out_repeat(o, ' ', pad);
    rt_out_bytes(o, prefix, plen);
    if (zero_pad) rt_out_repeat(o, '0', pad);
    rt_out_repeat(o, '0', zeros);
    while (n) rt_out_unit(o, (uint8_t)tmp[--n]);
    if (sp->left) rt_out_repeat(o, ' ', pad);
}

/* Windows special values: UCRT prints inf/nan (-nan(ind) for the default NaN); msvcrt.dll prints
   1.#INF, 1.#QNAN, 1.#SNAN and -1.#IND padded to the precision. */
static bool rt_fmt_special(RtOut *o, const RtSpec *sp, uint32_t conv, double d, unsigned flags) {
    if (!isinf(d) && !isnan(d)) return false;
    bool upper = (conv == 'F' || conv == 'E' || conv == 'G' || conv == 'A');
    bool neg = signbit(d) != 0;
    uint64_t bitsv; memcpy(&bitsv, &d, 8);
    bool quiet = (bitsv & 0x0008000000000000ULL) != 0;
    bool ind = isnan(d) && neg && (bitsv & 0x0007FFFFFFFFFFFFULL) == 0 && quiet;
    char body[64];
    char prefix[2] = { 0 };
    if (neg) prefix[0] = '-';
    else if (sp->plus) prefix[0] = '+';
    else if (sp->space) prefix[0] = ' ';
    if (flags & RT_PF_MSVCRT) {
        const char *tag = isinf(d) ? "#INF" : ind ? "#IND" : quiet ? "#QNAN" : "#SNAN";
        int prec = sp->prec < 0 ? 6 : sp->prec;
        size_t k = (size_t)snprintf(body, sizeof(body), "1.%s", tag);
        if (conv == 'f' || conv == 'F' || conv == 'e' || conv == 'E') {
            while ((int)(k - 2) < prec && k < 40) body[k++] = '0';
            body[k] = 0;
            if (conv == 'e' || conv == 'E') k += (size_t)snprintf(body + k, sizeof(body) - k, "%c+000", conv);
        }
        rt_fmt_emit_padded(o, sp, prefix, body, strlen(body), false);
        return true;
    }
    const char *txt = isinf(d) ? "inf" : ind ? "nan(ind)" : quiet ? "nan" : "nan(snan)";
    size_t k = 0;
    for (; txt[k]; k++) body[k] = upper ? (char)toupper((unsigned char)txt[k]) : txt[k];
    body[k] = 0;
    rt_fmt_emit_padded(o, sp, prefix, body, k, false);
    return true;
}

/* msvcrt.dll converts a double to 17 significant decimal digits and then rounds that digit
   string half up to the requested precision, so digits past the 17th print as '0' and 2.5 prints
   as "3" with %.0f. The UCRT and the host print the exact binary value, rounded half to even. */
typedef struct { char d[24]; int nd; int exp; } RtDec17; /* value = d[0].d[1..] x 10^exp */
static void rt_dec17(double a, RtDec17 *r) {
    char t[48];
    snprintf(t, sizeof(t), "%.16e", a);
    r->nd = 0;
    const char *p = t;
    for (; *p && *p != 'e'; p++) if (*p >= '0' && *p <= '9') r->d[r->nd++] = *p;
    r->exp = (a == 0.0) ? 0 : atoi(p + 1);
}
/* Round to `keep` significant digits, half up. Returns a malloc'd digit string of *len digits and
   its exponent; a value that rounds to zero gives "0". */
static char *rt_dec_round(const RtDec17 *in, long keep, int *exp, size_t *len) {
    size_t n = keep < 1 ? 1 : (size_t)keep;
    char *d = (char *)malloc(n + 2);
    if (!d) return NULL;
    *exp = in->exp;
    *len = n;
    if (keep <= 0) {
        bool up = keep == 0 && in->d[0] >= '5';
        d[0] = up ? '1' : '0';
        d[1] = 0;
        if (up) *exp = in->exp + 1;
        return d;
    }
    for (size_t i = 0; i < n; i++) d[i] = (long)i < in->nd ? in->d[i] : '0';
    if (keep < in->nd && in->d[keep] >= '5') {
        long i = (long)n - 1;
        while (i >= 0 && d[i] == '9') d[i--] = '0';
        if (i >= 0) d[i]++;
        else { memmove(d + 1, d, n); d[0] = '1'; *exp += 1; }
    }
    d[n] = 0;
    return d;
}
/* Appends the fixed-point form of digits `d` (exponent `e`) with `prec` decimals. */
static void rt_dec_fixed(RtOut *o, const char *d, size_t len, int e, long prec, bool alt) {
    if (e < 0) rt_out_unit(o, '0');
    else for (long q = 0; q <= e; q++) rt_out_unit(o, (size_t)q < len ? (uint8_t)d[q] : '0');
    if (prec > 0 || alt) rt_out_unit(o, '.');
    for (long k = 1; k <= prec; k++) {
        long idx = (long)e + k;
        rt_out_unit(o, (idx >= 0 && (size_t)idx < len) ? (uint8_t)d[idx] : '0');
    }
}
static void rt_dec_exp(RtOut *o, const char *d, size_t len, int e, long prec, bool alt, char ech, bool three) {
    rt_out_unit(o, (uint8_t)d[0]);
    if (prec > 0 || alt) rt_out_unit(o, '.');
    for (long k = 1; k <= prec; k++) rt_out_unit(o, (size_t)k < len ? (uint8_t)d[k] : '0');
    char x[16];
    int ae = e < 0 ? -e : e;
    snprintf(x, sizeof(x), "%c%c%0*d", ech, e < 0 ? '-' : '+', three ? 3 : 2, ae);
    rt_out_bytes(o, x, strlen(x));
}
/* The body (no sign) of an msvcrt %e/%f/%g conversion of |a|, into `body`. */
static bool rt_fmt_msvcrt_body(RtOut *body, uint32_t conv, double a, long prec, bool alt, bool three) {
    RtDec17 dec;
    rt_dec17(a, &dec);
    int e;
    size_t len;
    char *d;
    char lc = (char)(conv | 0x20);
    char ech = (conv == 'E' || conv == 'G') ? 'E' : 'e';
    if (lc == 'f') {
        d = rt_dec_round(&dec, (long)dec.exp + 1 + prec, &e, &len);
        if (!d) return false;
        rt_dec_fixed(body, d, len, e, prec, alt);
    } else if (lc == 'e') {
        d = rt_dec_round(&dec, prec + 1, &e, &len);
        if (!d) return false;
        rt_dec_exp(body, d, len, e, prec, alt, ech, three);
    } else {
        long P = prec == 0 ? 1 : prec;
        d = rt_dec_round(&dec, P, &e, &len);
        if (!d) return false;
        if (a == 0.0) e = 0;
        size_t start = body->len;
        if (e < -4 || e >= P) rt_dec_exp(body, d, len, e, P - 1, alt, ech, three);
        else rt_dec_fixed(body, d, len, e, P - 1 - e, alt);
        if (!alt) {
            /* %g drops trailing zeros of the fraction, and the point when nothing follows it. */
            uint8_t *b = body->buf + start;
            size_t blen = body->len - start;
            size_t epos = blen;
            for (size_t i = 0; i < blen; i++) if (b[i] == 'e' || b[i] == 'E') { epos = i; break; }
            bool has_dot = memchr(b, '.', epos) != NULL;
            if (has_dot) {
                size_t cut = epos;
                while (cut > 0 && b[cut - 1] == '0') cut--;
                if (cut > 0 && b[cut - 1] == '.') cut--;
                memmove(b + cut, b + epos, blen - epos);
                body->len = start + cut + (blen - epos);
            }
        }
    }
    free(d);
    return !body->oom;
}

static void rt_fmt_float(RtOut *o, const RtSpec *sp, uint32_t conv, double d, unsigned flags) {
    if (rt_fmt_special(o, sp, conv, d, flags)) return;
    /* Exponent digits: msvcrt always shows three, the UCRT two unless asked for three. */
    bool three = (flags & (RT_PF_MSVCRT | RT_PF_EXP3)) && !(g_crt_output_format & 1);
    long prec = sp->prec;
    /* Windows prints %a with all 13 hex digits of a double unless told otherwise. */
    if (prec < 0) prec = (conv == 'a' || conv == 'A') ? 13 : 6;
    char prefix[4] = { 0 };
    if (signbit(d)) prefix[0] = '-';
    else if (sp->plus) prefix[0] = '+';
    else if (sp->space) prefix[0] = ' ';
    RtOut body = { 0 };
    body.wide = false;
    if ((flags & RT_PF_MSVCRT) && conv != 'a' && conv != 'A') {
        if (!rt_fmt_msvcrt_body(&body, conv, fabs(d), prec, sp->alt, three)) { o->oom = true; free(body.buf); return; }
    } else {
        char f[16];
        size_t k = 0;
        f[k++] = '%';
        if (sp->alt) f[k++] = '#';
        f[k++] = '.';
        f[k++] = '*';
        f[k++] = (char)conv;
        f[k] = 0;
        int ip = prec > INT32_MAX ? INT32_MAX : (int)prec;
        int n = snprintf(NULL, 0, f, ip, fabs(d));
        if (n < 0) { o->oom = true; return; }
        rt_out_reserve(&body, (size_t)n + 1);
        if (body.oom) { o->oom = true; free(body.buf); return; }
        snprintf((char *)body.buf, (size_t)n + 1, f, ip, fabs(d));
        body.len = (size_t)n;
        if (three && conv != 'a' && conv != 'A') {
            uint8_t *e = memchr(body.buf, 'e', body.len);
            if (!e) e = memchr(body.buf, 'E', body.len);
            if (e && (e[1] == '+' || e[1] == '-') && (size_t)(body.buf + body.len - (e + 2)) == 2) {
                rt_out_reserve(&body, 1);
                e = memchr(body.buf, 'e', body.len);
                if (!e) e = memchr(body.buf, 'E', body.len);
                memmove(e + 3, e + 2, 3);
                e[2] = '0';
                body.len++;
            }
        }
    }
    const char *b = (const char *)body.buf;
    size_t blen = body.len;
    if ((conv == 'a' || conv == 'A') && blen >= 2 && b[0] == '0' && (b[1] == 'x' || b[1] == 'X')) {
        size_t pl = strlen(prefix);
        prefix[pl] = b[0]; prefix[pl + 1] = b[1]; prefix[pl + 2] = 0;
        b += 2;
        blen -= 2;
    }
    rt_fmt_emit_padded(o, sp, prefix, b, blen, true);
    free(body.buf);
}

/* One counted string (ANSI_STRING or UNICODE_STRING) for %Z. */
static void rt_fmt_counted(RtOut *o, const RtSpec *sp, uint64_t p, bool wide_str) {
#ifdef RT_ARCH_X86
    uint64_t buf = p ? (uint64_t)(uintptr_t)rt_x86_host(rd32(p + 4)) : 0; /* Buffer at +4 */
#else
    uint64_t buf = p ? rd64(p + 8) : 0;
#endif
    if (!p || !buf) { rt_fmt_emit_padded(o, sp, "", "(null)", 6, false); return; }
    uint16_t len = rd16(p);
    if (wide_str) {
        size_t n = len / 2;
        size_t w = rt_out_measure_wunits(o->wide, (const uint16_t *)(uintptr_t)buf, n);
        size_t pad = (sp->width > 0 && (size_t)sp->width > w) ? (size_t)sp->width - w : 0;
        if (!sp->left) rt_out_repeat(o, ' ', pad);
        rt_out_wunits(o, (const uint16_t *)(uintptr_t)buf, n);
        if (sp->left) rt_out_repeat(o, ' ', pad);
    } else {
        rt_fmt_emit_padded(o, sp, "", (const char *)(uintptr_t)buf, len, false);
    }
}

/* Returns the number of units produced, or -1 (errno set) for an invalid format. */
static int rt_crt_format(RtOut *o, const void *fmt, unsigned flags, RtVaSrc va_base) {
    bool wide = (flags & RT_PF_WIDE) != 0;
    o->wide = wide;
    RtVa va = { va_base, 0 };
    if (!fmt) { rt_crt_fail(RT_WEINVAL); return -1; }
    for (size_t i = 0;;) {
        uint32_t ch = rt_fmt_unit(fmt, i, wide);
        if (!ch) break;
        if (ch != '%') { rt_out_unit(o, ch); i++; continue; }
        i++;
        if (rt_fmt_unit(fmt, i, wide) == '%') { rt_out_unit(o, '%'); i++; continue; }
        RtSpec sp = { false, false, false, false, false, 0, -1 };
        int argpos = 0;
        /* positional argument "n$" */
        if (flags & RT_PF_POSITIONAL) {
            size_t j = i; int nnum = 0;
            while (rt_fmt_unit(fmt, j, wide) >= '0' && rt_fmt_unit(fmt, j, wide) <= '9') { nnum = nnum * 10 + (int)(rt_fmt_unit(fmt, j, wide) - '0'); j++; }
            if (j > i && rt_fmt_unit(fmt, j, wide) == '$') { argpos = nnum; i = j + 1; }
        }
        for (;;) {
            uint32_t f = rt_fmt_unit(fmt, i, wide);
            if (f == '-') sp.left = true;
            else if (f == '+') sp.plus = true;
            else if (f == ' ') sp.space = true;
            else if (f == '#') sp.alt = true;
            else if (f == '0') sp.zero = true;
            else break;
            i++;
        }
        if (rt_fmt_unit(fmt, i, wide) == '*') {
            i++;
            int wpos = 0;
            if (flags & RT_PF_POSITIONAL) {
                size_t j = i; int nnum = 0;
                while (rt_fmt_unit(fmt, j, wide) >= '0' && rt_fmt_unit(fmt, j, wide) <= '9') { nnum = nnum * 10 + (int)(rt_fmt_unit(fmt, j, wide) - '0'); j++; }
                if (j > i && rt_fmt_unit(fmt, j, wide) == '$') { wpos = nnum; i = j + 1; }
            }
            int w = (int)(int32_t)(uint32_t)rt_va_arg(&va, wpos);
            if (w < 0) { sp.left = true; w = (w == INT_MIN) ? INT_MAX : -w; }
            sp.width = w;
        } else {
            while (rt_fmt_unit(fmt, i, wide) >= '0' && rt_fmt_unit(fmt, i, wide) <= '9') {
                sp.width = sp.width * 10 + (int)(rt_fmt_unit(fmt, i, wide) - '0');
                if (sp.width > 1000000) { rt_crt_fail(RT_WEINVAL); return -1; }
                i++;
            }
        }
        if (rt_fmt_unit(fmt, i, wide) == '.') {
            i++;
            sp.prec = 0;
            if (rt_fmt_unit(fmt, i, wide) == '*') {
                i++;
                int ppos = 0;
                if (flags & RT_PF_POSITIONAL) {
                    size_t j = i; int nnum = 0;
                    while (rt_fmt_unit(fmt, j, wide) >= '0' && rt_fmt_unit(fmt, j, wide) <= '9') { nnum = nnum * 10 + (int)(rt_fmt_unit(fmt, j, wide) - '0'); j++; }
                    if (j > i && rt_fmt_unit(fmt, j, wide) == '$') { ppos = nnum; i = j + 1; }
                }
                int p = (int)(int32_t)(uint32_t)rt_va_arg(&va, ppos);
                sp.prec = p < 0 ? -1 : p;
            } else {
                while (rt_fmt_unit(fmt, i, wide) >= '0' && rt_fmt_unit(fmt, i, wide) <= '9') {
                    sp.prec = sp.prec * 10 + (int)(rt_fmt_unit(fmt, i, wide) - '0');
                    if (sp.prec > 1000000) { rt_crt_fail(RT_WEINVAL); return -1; }
                    i++;
                }
            }
        }
        /* size prefix */
        int bits = 32;          /* integer width */
        int strw = 0;           /* -1 narrow, 1 wide, 0 the function's default */
        uint32_t s0 = rt_fmt_unit(fmt, i, wide);
        if (s0 == 'h') {
            i++;
            if (rt_fmt_unit(fmt, i, wide) == 'h') { i++; bits = 8; } else bits = 16;
            strw = -1;
        } else if (s0 == 'l') {
            i++;
            if (rt_fmt_unit(fmt, i, wide) == 'l') { i++; bits = 64; } else { bits = 32; strw = 1; }
        } else if (s0 == 'L') { i++; bits = 64; }
        else if (s0 == 'w') { i++; strw = 1; }
        else if (s0 == 'j') { i++; bits = 64; }
        else if (s0 == 'z' || s0 == 't') { i++; bits = RT_PTR_BITS; }
        else if (s0 == 'I') {
            i++;
            if (rt_fmt_unit(fmt, i, wide) == '6' && rt_fmt_unit(fmt, i + 1, wide) == '4') { i += 2; bits = 64; }
            else if (rt_fmt_unit(fmt, i, wide) == '3' && rt_fmt_unit(fmt, i + 1, wide) == '2') { i += 2; bits = 32; }
            else bits = RT_PTR_BITS;
        } else if (s0 == 'T') { i++; strw = wide ? 1 : -1; }
        uint32_t conv = rt_fmt_unit(fmt, i, wide);
        if (!conv) { rt_crt_fail(RT_WEINVAL); return -1; }
        i++;
        switch (conv) {
        case 'd': case 'i':
            rt_fmt_integer(o, &sp, 'd', rt_va_arg_n(&va, argpos, bits == 64 ? 8 : 4), bits, true);
            break;
        case 'u': case 'o': case 'x': case 'X':
            rt_fmt_integer(o, &sp, conv, rt_va_arg_n(&va, argpos, bits == 64 ? 8 : 4), bits, false);
            break;
        case 'p':
            rt_fmt_integer(o, &sp, 'p', rt_va_arg_n(&va, argpos, RT_PTR_BITS / 8), RT_PTR_BITS, false);
            break;
        case 'e': case 'E': case 'f': case 'F': case 'g': case 'G': case 'a': case 'A': {
            uint64_t raw = rt_va_arg_n(&va, argpos, 8);
            double d;
            memcpy(&d, &raw, 8);
            rt_fmt_float(o, &sp, conv, d, flags);
            break;
        }
        case 'c': case 'C': {
            uint64_t raw = rt_va_arg(&va, argpos);
            bool wc = rt_fmt_wide_arg(conv, strw, wide, flags & RT_PF_LEGACY_WIDE);
            size_t w = 1;
            uint16_t unit = (uint16_t)raw;
            char byte = (char)raw;
            if (wc) w = rt_out_measure_wunits(wide, &unit, 1);
            size_t pad = (sp.width > 0 && (size_t)sp.width > w) ? (size_t)sp.width - w : 0;
            if (!sp.left) rt_out_repeat(o, sp.zero ? '0' : ' ', pad);
            if (wc) rt_out_wunits(o, &unit, 1);
            else if (wide) rt_out_unit(o, (uint8_t)byte); /* a byte is the character of the same value */
            else rt_out_unit(o, (uint8_t)byte);
            if (sp.left) rt_out_repeat(o, ' ', pad);
            break;
        }
        case 's': case 'S': {
            uint64_t p = rt_va_ptr(&va, argpos);
            bool ws = rt_fmt_wide_arg(conv, strw, wide, flags & RT_PF_LEGACY_WIDE);
            if (ws) {
                static const uint16_t wnull[] = { '(', 'n', 'u', 'l', 'l', ')', 0 };
                const uint16_t *s = p ? (const uint16_t *)(uintptr_t)p : wnull;
                size_t n = 0;
                while ((sp.prec < 0 || n < (size_t)sp.prec) && s[n]) n++;
                size_t w = rt_out_measure_wunits(wide, s, n);
                size_t pad = (sp.width > 0 && (size_t)sp.width > w) ? (size_t)sp.width - w : 0;
                if (!sp.left) rt_out_repeat(o, sp.zero ? '0' : ' ', pad);
                rt_out_wunits(o, s, n);
                if (sp.left) rt_out_repeat(o, ' ', pad);
            } else {
                const char *s = p ? (const char *)(uintptr_t)p : "(null)";
                size_t n = 0;
                while ((sp.prec < 0 || n < (size_t)sp.prec) && s[n]) n++;
                size_t w = rt_out_measure_bytes(wide, s, n);
                size_t pad = (sp.width > 0 && (size_t)sp.width > w) ? (size_t)sp.width - w : 0;
                if (!sp.left) rt_out_repeat(o, sp.zero ? '0' : ' ', pad);
                rt_out_bytes(o, s, n);
                if (sp.left) rt_out_repeat(o, ' ', pad);
            }
            break;
        }
        case 'Z': {
            uint64_t p = rt_va_ptr(&va, argpos);
            rt_fmt_counted(o, &sp, p, strw == 1);
            break;
        }
        case 'n': {
            uint64_t p = rt_va_ptr(&va, argpos);
            if (!g_crt_printf_count_output || !p) { rt_crt_fail(RT_WEINVAL); return -1; }
            uint64_t cnt = o->len;
            if (bits == 8) wr8(p, (uint8_t)cnt);
            else if (bits == 16) wr16(p, (uint16_t)cnt);
            else if (bits == 64) wr64(p, cnt);
            else wr32(p, (uint32_t)cnt);
            break;
        }
        default:
            rt_crt_fail(RT_WEINVAL);
            return -1;
        }
        if (o->oom) { rt_crt_fail(RT_WENOMEM); return -1; }
    }
    if (o->oom) { rt_crt_fail(RT_WENOMEM); return -1; }
    if (o->len > INT32_MAX) { rt_crt_fail(RT_WEINVAL); return -1; }
    return (int)o->len;
}

/* printf to a guest stream. Returns characters written or -1. */
static int rt_crt_vfprintf(CpuState *c, uint64_t stream, const void *fmt, unsigned flags, RtVaSrc va) {
    (void)c;
    int idx = rt_crt_stream_index(stream);
    if (idx < 0 || !fmt) { rt_crt_fail(RT_WEINVAL); return -1; }
    RtOut o = { 0 };
    int n = rt_crt_format(&o, fmt, flags, va);
    if (n >= 0) {
        FILE *fp = g_crt_streams[idx].fp;
        bool ok;
        if (flags & RT_PF_WIDE) ok = rt_crt_putws_n(idx, (const uint16_t *)o.buf, o.len);
        else ok = o.len == 0 || fwrite(o.buf, 1, o.len, fp) == o.len;
        if (!ok) { rt_crt_fail_host(errno ? errno : EIO); n = -1; }
        rt_crt_sync_flags(stream);
    }
    free(o.buf);
    return n;
}

/* Truncation rules of the string forms (from the UCRT's __stdio_common_vsprintf options):
   STANDARD (C99 snprintf): write min(len, count-1) + NUL, return the full length.
   LEGACY (_snprintf/_vsnprintf): fits: NUL and length; exactly count: no NUL, length;
   longer: count units, no NUL, -1.
   neither: too long: truncate with NUL at count-1, return -1 (or -2 when count > 0 per UCRT). */
#define RT_SP_STANDARD 1
#define RT_SP_LEGACY 2
#define RT_SP_PLAIN 3
static int rt_crt_vsnprintf(void *buf, size_t count, const void *fmt, unsigned flags, RtVaSrc va, int rule) {
    size_t unit = (flags & RT_PF_WIDE) ? 2 : 1;
    if (!fmt || (!buf && count)) { rt_crt_fail(RT_WEINVAL); return -1; }
    RtOut o = { 0 };
    int n = rt_crt_format(&o, fmt, flags, va);
    if (n < 0) { if (buf && count) memset(buf, 0, unit); free(o.buf); return -1; }
    size_t len = (size_t)n;
    if (!buf) { free(o.buf); return n; }
    int ret = n;
    if (len < count) {
        memcpy(buf, o.buf, len * unit);
        memset((uint8_t *)buf + len * unit, 0, unit);
    } else if (rule == RT_SP_LEGACY) {
        memcpy(buf, o.buf, count * unit);
        ret = (len == count) ? n : -1;
    } else {
        if (count) {
            memcpy(buf, o.buf, (count - 1) * unit);
            memset((uint8_t *)buf + (count - 1) * unit, 0, unit);
        }
        ret = (rule == RT_SP_STANDARD) ? n : (count ? -2 : -1);
    }
    free(o.buf);
    return ret;
}
/* sprintf_s / __stdio_common_vsprintf_s: the result must fit with its NUL, otherwise the buffer
   gets an empty string and the call fails with ERANGE. */
static int rt_crt_vsprintf_s(CpuState *c, void *buf, size_t count, const void *fmt, unsigned flags, RtVaSrc va) {
    size_t unit = (flags & RT_PF_WIDE) ? 2 : 1;
    if (!fmt || !buf || count == 0) { rt_crt_invalid_param(c, RT_WEINVAL); return -1; }
    RtOut o = { 0 };
    int n = rt_crt_format(&o, fmt, flags, va);
    if (n < 0) { memset(buf, 0, unit); free(o.buf); return -1; }
    if ((size_t)n >= count) {
        memset(buf, 0, unit);
        free(o.buf);
        rt_crt_invalid_param(c, RT_WERANGE);
        return -1;
    }
    memcpy(buf, o.buf, (size_t)n * unit);
    memset((uint8_t *)buf + (size_t)n * unit, 0, unit);
    free(o.buf);
    return n;
}
/* _snprintf_s / __stdio_common_vsnprintf_s(buf, size, max, ...): max == _TRUNCATE copies what
   fits and returns -1 when it had to truncate; otherwise up to `max` units are copied, and
   output that does not fit in `size` fails with ERANGE and an empty buffer. */
static int rt_crt_vsnprintf_s(CpuState *c, void *buf, size_t size, size_t max, const void *fmt, unsigned flags, RtVaSrc va) {
    size_t unit = (flags & RT_PF_WIDE) ? 2 : 1;
    if (!fmt || ((!buf || size == 0) && !(size == 0 && max == 0 && !buf))) { rt_crt_invalid_param(c, RT_WEINVAL); return -1; }
    if (!buf) return 0;
    RtOut o = { 0 };
    int n = rt_crt_format(&o, fmt, flags, va);
    if (n < 0) { memset(buf, 0, unit); free(o.buf); return -1; }
    size_t len = (size_t)n;
    int ret = n;
    if (max == (size_t)-1) {
        size_t take = len < size ? len : size - 1;
        memcpy(buf, o.buf, take * unit);
        memset((uint8_t *)buf + take * unit, 0, unit);
        if (take < len) ret = -1;
    } else {
        size_t take = len < max ? len : max;
        if (take >= size) {
            memset(buf, 0, unit);
            free(o.buf);
            rt_crt_invalid_param(c, RT_WERANGE);
            return -1;
        }
        memcpy(buf, o.buf, take * unit);
        memset((uint8_t *)buf + take * unit, 0, unit);
        if (take < len) ret = -1;
    }
    free(o.buf);
    return ret;
}
/* _sprintf_p / __stdio_common_vsprintf_p (positional): NULL with count 0 returns the length
   (how _scprintf_p is built); otherwise output that doesn't fit is cut with a terminator and the
   call returns -1. A buffer with count 0 has no room for the terminator: EINVAL. */
static int rt_crt_vsprintf_p(void *buf, size_t count, const void *fmt, unsigned flags, RtVaSrc va) {
    size_t unit = (flags & RT_PF_WIDE) ? 2 : 1;
    if (!fmt || (!buf && count) || (buf && !count)) { rt_crt_fail(RT_WEINVAL); return -1; }
    RtOut o = { 0 };
    int n = rt_crt_format(&o, fmt, flags | RT_PF_POSITIONAL, va);
    if (n < 0 || !buf) { if (buf && count) memset(buf, 0, unit); free(o.buf); return n; }
    int ret = n;
    size_t take = (size_t)n;
    if (take >= count) { take = count - 1; ret = -1; }
    memcpy(buf, o.buf, take * unit);
    memset((uint8_t *)buf + take * unit, 0, unit);
    free(o.buf);
    return ret;
}

/* Translate __stdio_common_* option bits into engine flags. */
static unsigned rt_crt_ucrt_pflags(uint64_t options, bool wide) {
    unsigned f = wide ? RT_PF_WIDE : 0;
    if (options & 0x4) f |= RT_PF_LEGACY_WIDE;
    if (options & 0x8) f |= RT_PF_MSVCRT;
    if (options & 0x10) f |= RT_PF_EXP3;
    return f;
}

/* ---- the scanf engine ---- */
typedef struct {
    const uint8_t *s; size_t len, pos; /* string input (len in units) */
    int fidx;                          /* stream input when >= 0 */
    bool wide;                         /* input units are UTF-16 */
    size_t consumed;
    bool eof;
} RtIn;
static int rt_in_get(RtIn *in) {
    int u;
    if (in->fidx >= 0) {
        if (in->wide) u = rt_crt_getwc_unit(in->fidx);
        else u = fgetc(g_crt_streams[in->fidx].fp);
        if (u == EOF || u < 0) { in->eof = true; return -1; }
    } else {
        if (in->pos >= in->len) { in->eof = true; return -1; }
        u = in->wide ? ((const uint16_t *)in->s)[in->pos] : in->s[in->pos];
        if (u == 0) { in->eof = true; return -1; }
        in->pos++;
    }
    in->consumed++;
    return u;
}
static void rt_in_unget(RtIn *in, int u) {
    if (u < 0) return;
    in->consumed--;
    if (in->fidx >= 0) {
        if (in->wide) rt_crt_ungetwc(in->fidx, u);
        else ungetc(u, g_crt_streams[in->fidx].fp);
    } else in->pos--;
}
static bool rt_scan_space(int u) { return u == ' ' || (u >= 9 && u <= 13); }

#define RT_SF_WIDE 0x1u        /* the format is UTF-16 */
#define RT_SF_SECURE 0x2u      /* %s %c %[ take a buffer size */
#define RT_SF_LEGACY_WIDE 0x4u /* in wide functions %s %c %[ store wchar_t */

/* Store `n` units collected as UTF-16/bytes into a guest buffer of the requested width. */
static void rt_scan_store_text(uint64_t dst, const uint32_t *units, size_t n, bool dst_wide, bool src_wide, bool terminate) {
    if (dst_wide) {
        size_t k = 0;
        if (src_wide) { for (size_t i = 0; i < n; i++) wr16(dst + 2u * k++, (uint16_t)units[i]); }
        else {
            /* UTF-8 bytes to UTF-16 */
            char *tmp = (char *)malloc(n + 1);
            if (!tmp) return;
            for (size_t i = 0; i < n; i++) tmp[i] = (char)units[i];
            tmp[n] = 0;
            size_t need = rt_utf8_to_utf16_n(tmp, (int)n, NULL, 0);
            uint16_t *w = (uint16_t *)malloc((need + 1) * 2);
            if (w) { rt_utf8_to_utf16_n(tmp, (int)n, w, need); for (size_t i = 0; i < need; i++) wr16(dst + 2u * k++, w[i]); free(w); }
            free(tmp);
        }
        if (terminate) wr16(dst + 2u * k, 0);
    } else {
        size_t k = 0;
        if (!src_wide) { for (size_t i = 0; i < n; i++) wr8(dst + k++, (uint8_t)units[i]); }
        else {
            for (size_t i = 0; i < n; i++) {
                uint32_t cp = units[i];
                if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < n) { cp = 0x10000u + (((cp - 0xD800u) << 10) | (units[i + 1] - 0xDC00u)); i++; }
                char b[4];
                size_t m = rt_crt_utf8_encode(cp, b);
                for (size_t j = 0; j < m; j++) wr8(dst + k++, (uint8_t)b[j]);
            }
        }
        if (terminate) wr8(dst + k, 0);
    }
}
/* Bytes a stored text conversion needs, for the secure forms' size check (in elements). */
static size_t rt_scan_text_need(const uint32_t *units, size_t n, bool dst_wide, bool src_wide) {
    if (dst_wide == src_wide) return n;
    if (dst_wide) {
        char *tmp = (char *)malloc(n + 1);
        if (!tmp) return SIZE_MAX;
        for (size_t i = 0; i < n; i++) tmp[i] = (char)units[i];
        size_t k = rt_utf8_to_utf16_n(tmp, (int)n, NULL, 0);
        free(tmp);
        return k;
    }
    size_t k = 0;
    for (size_t i = 0; i < n; i++) k += units[i] < 0x80 ? 1 : units[i] < 0x800 ? 2 : 3;
    return k;
}

static int rt_crt_scan(RtIn *in, const void *fmt, unsigned flags, RtVaSrc va_base) {
    bool wf = (flags & RT_SF_WIDE) != 0;
    RtVa va = { va_base, 0 };
    int assigned = 0;
    bool any_conversion = false;
    if (!fmt) { rt_crt_fail(RT_WEINVAL); return -1; }
    uint32_t *buf = NULL;
    size_t bcap = 0;
    for (size_t i = 0;;) {
        uint32_t f = rt_fmt_unit(fmt, i, wf);
        if (!f) break;
        if (rt_scan_space((int)f)) {
            while (rt_scan_space((int)rt_fmt_unit(fmt, i, wf))) i++;
            int u;
            while ((u = rt_in_get(in)) >= 0 && rt_scan_space(u)) {}
            rt_in_unget(in, u);
            continue;
        }
        if (f != '%') {
            int u = rt_in_get(in);
            if (u != (int)f) { rt_in_unget(in, u); if (u < 0 && !any_conversion) { free(buf); return -1; } break; }
            i++;
            continue;
        }
        i++;
        if (rt_fmt_unit(fmt, i, wf) == '%') {
            int u;
            while ((u = rt_in_get(in)) >= 0 && rt_scan_space(u)) {}
            if (u != '%') { rt_in_unget(in, u); if (u < 0 && !any_conversion) { free(buf); return -1; } break; }
            i++;
            continue;
        }
        bool suppress = false;
        if (rt_fmt_unit(fmt, i, wf) == '*') { suppress = true; i++; }
        size_t width = 0;
        while (rt_fmt_unit(fmt, i, wf) >= '0' && rt_fmt_unit(fmt, i, wf) <= '9') { width = width * 10 + (rt_fmt_unit(fmt, i, wf) - '0'); i++; }
        int bits = 32, strw = 0;
        bool dbl = false;
        uint32_t s0 = rt_fmt_unit(fmt, i, wf);
        if (s0 == 'h') { i++; if (rt_fmt_unit(fmt, i, wf) == 'h') { i++; bits = 8; } else bits = 16; strw = -1; }
        else if (s0 == 'l') { i++; if (rt_fmt_unit(fmt, i, wf) == 'l') { i++; bits = 64; } else { dbl = true; strw = 1; } }
        else if (s0 == 'L') { i++; bits = 64; dbl = true; }
        else if (s0 == 'w') { i++; strw = 1; }
        else if (s0 == 'j') { i++; bits = 64; }
        else if (s0 == 'z' || s0 == 't') { i++; bits = RT_PTR_BITS; }
        else if (s0 == 'I') {
            i++;
            if (rt_fmt_unit(fmt, i, wf) == '6' && rt_fmt_unit(fmt, i + 1, wf) == '4') { i += 2; bits = 64; }
            else if (rt_fmt_unit(fmt, i, wf) == '3' && rt_fmt_unit(fmt, i + 1, wf) == '2') { i += 2; bits = 32; }
            else bits = RT_PTR_BITS;
        }
        uint32_t conv = rt_fmt_unit(fmt, i, wf);
        if (!conv) break;
        i++;
        if (conv == 'n') {
            if (!suppress) {
                uint64_t p = rt_va_ptr(&va, 0);
                if (bits == 8) wr8(p, (uint8_t)in->consumed);
                else if (bits == 16) wr16(p, (uint16_t)in->consumed);
                else if (bits == 64) wr64(p, in->consumed);
                else wr32(p, (uint32_t)in->consumed);
            }
            continue;
        }
        /* Everything but %c and %[ skips leading white space. */
        if (conv != 'c' && conv != 'C' && conv != '[') {
            int u;
            while ((u = rt_in_get(in)) >= 0 && rt_scan_space(u)) {}
            rt_in_unget(in, u);
        }
        size_t got = 0;
        #define RT_SCAN_PUSH(u) do { if (got + 1 >= bcap) { bcap = bcap ? bcap * 2 : 128; uint32_t *nb = (uint32_t *)realloc(buf, bcap * 4); if (!nb) { free(buf); rt_crt_fail(RT_WENOMEM); return -1; } buf = nb; } buf[got++] = (uint32_t)(u); } while (0)
        if (conv == 'c' || conv == 'C' || conv == 's' || conv == 'S' || conv == '[') {
            bool dst_wide = rt_fmt_wide_arg(conv == '[' ? 's' : conv, strw, wf, flags & RT_SF_LEGACY_WIDE);
            bool negate = false;
            uint8_t set[65536 / 8];
            if (conv == '[') {
                memset(set, 0, sizeof(set));
                if (rt_fmt_unit(fmt, i, wf) == '^') { negate = true; i++; }
                bool first = true;
                uint32_t prev = 0;
                for (;;) {
                    uint32_t u = rt_fmt_unit(fmt, i, wf);
                    if (!u) { free(buf); return assigned ? assigned : (any_conversion ? 0 : -1); }
                    if (u == ']' && !first) { i++; break; }
                    if (u == '-' && !first && rt_fmt_unit(fmt, i + 1, wf) != ']' && rt_fmt_unit(fmt, i + 1, wf) != 0) {
                        uint32_t hi = rt_fmt_unit(fmt, i + 1, wf);
                        uint32_t lo = prev;
                        if (lo > hi) { uint32_t t = lo; lo = hi; hi = t; }
                        for (uint32_t k = lo; k <= hi && k < 65536; k++) set[k >> 3] |= (uint8_t)(1u << (k & 7));
                        i += 2;
                        first = false;
                        continue;
                    }
                    if (u < 65536) set[u >> 3] |= (uint8_t)(1u << (u & 7));
                    prev = u;
                    first = false;
                    i++;
                }
            }
            size_t limit = width ? width : ((conv == 'c' || conv == 'C') ? 1 : SIZE_MAX);
            while (got < limit) {
                int u = rt_in_get(in);
                if (u < 0) break;
                bool take;
                if (conv == 'c' || conv == 'C') take = true;
                else if (conv == '[') { bool in_set = u < 65536 && (set[u >> 3] & (1u << (u & 7))); take = negate ? !in_set : in_set; }
                else take = !rt_scan_space(u);
                if (!take) { rt_in_unget(in, u); break; }
                RT_SCAN_PUSH(u);
            }
            if (got == 0 || ((conv == 'c' || conv == 'C') && got < limit && width)) {
                if (got == 0) { if (in->eof && !any_conversion) { free(buf); return -1; } break; }
            }
            any_conversion = true;
            if (!suppress) {
                uint64_t p = rt_va_ptr(&va, 0);
                bool term = !(conv == 'c' || conv == 'C');
                if (flags & RT_SF_SECURE) {
                    uint32_t cap = (uint32_t)rt_va_arg(&va, 0);
                    size_t need = rt_scan_text_need(buf, got, dst_wide, in->wide) + (term ? 1 : 0);
                    if (need > cap) {
                        if (cap && p) { if (dst_wide) wr16(p, 0); else wr8(p, 0); }
                        rt_crt_fail(RT_WENOMEM);
                        break;
                    }
                }
                if (!p) { rt_crt_fail(RT_WEINVAL); break; }
                rt_scan_store_text(p, buf, got, dst_wide, in->wide, term);
                assigned++;
            }
            continue;
        }
        if (conv == 'd' || conv == 'i' || conv == 'u' || conv == 'o' || conv == 'x' || conv == 'X' || conv == 'p') {
            size_t limit = width ? width : SIZE_MAX;
            int base = (conv == 'd' || conv == 'u') ? 10 : (conv == 'o') ? 8 : (conv == 'i') ? 0 : 16;
            if (conv == 'p') bits = RT_PTR_BITS;
            /* u is the next character, already read; n counts accepted ones. Nothing is read once
               the field width is used up (-2), so a pipe that has sent the whole field never
               blocks the call. */
            size_t n = 0;
            #define RT_NEXT() ((n < limit) ? rt_in_get(in) : -2)
            int u = RT_NEXT();
            bool neg = false;
            if (u == '-' || u == '+') { neg = (u == '-'); n++; u = RT_NEXT(); }
            bool any = false;
            if (u == '0') {
                any = true; n++;
                u = RT_NEXT();
                if ((u == 'x' || u == 'X') && (base == 0 || base == 16)) { base = 16; n++; any = false; u = RT_NEXT(); }
                else if (base == 0) base = 8;
            } else if (base == 0) base = 10;
            uint64_t v = 0;
            while (u >= 0) {
                int d;
                if (u >= '0' && u <= '9') d = u - '0';
                else if ((u | 0x20) >= 'a' && (u | 0x20) <= 'z') d = (u | 0x20) - 'a' + 10;
                else break;
                if (d >= base) break;
                v = v * (uint64_t)base + (uint64_t)d;
                any = true;
                n++;
                u = RT_NEXT();
            }
            #undef RT_NEXT
            if (u >= 0) rt_in_unget(in, u);
            if (!any) { if (in->eof && !any_conversion) { free(buf); return -1; } break; }
            any_conversion = true;
            if (neg) v = (uint64_t)0 - v;
            if (!suppress) {
                uint64_t p = rt_va_ptr(&va, 0);
                if (bits == 8) wr8(p, (uint8_t)v);
                else if (bits == 16) wr16(p, (uint16_t)v);
                else if (bits == 64) wr64(p, v);
                else wr32(p, (uint32_t)v);
                assigned++;
            }
            continue;
        }
        if (conv == 'e' || conv == 'E' || conv == 'f' || conv == 'F' || conv == 'g' || conv == 'G' || conv == 'a' || conv == 'A') {
            size_t limit = width ? width : 500;
            if (limit > 500) limit = 500;
            char tok[512];
            size_t n = 0;
            int u = rt_in_get(in);
            #define RT_TAKE() do { tok[n++] = (char)u; u = (n < limit) ? rt_in_get(in) : -2; } while (0)
            if (u == '+' || u == '-') RT_TAKE();
            bool hex = false;
            if (u == 'i' || u == 'I' || u == 'n' || u == 'N') {
                const char *word = (u == 'i' || u == 'I') ? "infinity" : "nan";
                size_t k = 0;
                while (u >= 0 && word[k] && tolower(u) == word[k]) { RT_TAKE(); k++; if (k == 3 && word[0] == 'i' && tolower(u) != 'i') break; }
                if (word[0] == 'n' && u == '(') { do RT_TAKE(); while (u >= 0 && u != ')' && n < limit); if (u == ')') RT_TAKE(); }
            } else {
                if (u == '0') { RT_TAKE(); if (u == 'x' || u == 'X') { hex = true; RT_TAKE(); } }
                while (u >= 0 && (isdigit(u) || (hex && isxdigit(u)))) RT_TAKE();
                if (u == '.') { RT_TAKE(); while (u >= 0 && (isdigit(u) || (hex && isxdigit(u)))) RT_TAKE(); }
                if (u >= 0 && ((!hex && (u == 'e' || u == 'E')) || (hex && (u == 'p' || u == 'P')))) {
                    RT_TAKE();
                    if (u == '+' || u == '-') RT_TAKE();
                    while (u >= 0 && isdigit(u)) RT_TAKE();
                }
            }
            #undef RT_TAKE
            if (u != -2) rt_in_unget(in, u);
            tok[n] = 0;
            char *end;
            double d = strtod(tok, &end);
            if (n == 0 || end == tok) { if (in->eof && !any_conversion) { free(buf); return -1; } break; }
            any_conversion = true;
            if (!suppress) {
                uint64_t p = rt_va_ptr(&va, 0);
                if (dbl) { memcpy((void *)(uintptr_t)p, &d, 8); }
                else { float fv = (float)d; memcpy((void *)(uintptr_t)p, &fv, 4); }
                assigned++;
            }
            continue;
        }
        #undef RT_SCAN_PUSH
        break; /* unknown conversion */
    }
    free(buf);
    return assigned;
}
static int rt_crt_sscanf(const void *s, size_t len, bool wide, const void *fmt, unsigned flags, RtVaSrc va) {
    if (!s || !fmt) { rt_crt_fail(RT_WEINVAL); return -1; }
    RtIn in = { (const uint8_t *)s, len, 0, -1, wide, 0, false };
    return rt_crt_scan(&in, fmt, flags, va);
}
static int rt_crt_fscanf(uint64_t stream, const void *fmt, unsigned flags, RtVaSrc va) {
    int idx = rt_crt_stream_index(stream);
    if (idx < 0 || !fmt) { rt_crt_fail(RT_WEINVAL); return -1; }
    RtIn in = { NULL, 0, 0, idx, (flags & RT_SF_WIDE) != 0, 0, false };
    int r = rt_crt_scan(&in, fmt, flags, va);
    rt_crt_sync_flags(stream);
    return r;
}
static unsigned rt_crt_ucrt_sflags(uint64_t options, bool wide) {
    unsigned f = wide ? RT_SF_WIDE : 0;
    if (options & 0x1) f |= RT_SF_SECURE;
    if (options & 0x2) f |= RT_SF_LEGACY_WIDE;
    return f;
}
