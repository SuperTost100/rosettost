
/* ---- character classes: the Windows C locale table ----
   _UPPER 0x1, _LOWER 0x2, _DIGIT 0x4, _SPACE 0x8, _PUNCT 0x10, _CONTROL 0x20, _BLANK 0x40,
   _HEX 0x80, _ALPHA 0x100 (with _UPPER or _LOWER). Index 0 is EOF, so _pctype = &table[1].
   Bytes 128-255 have no class in the C locale. */
#ifdef RT_ARCH_X86
/* In the arena, so x86 guests can read the tables through _pctype and _mbctype. */
#define g_crt_ctype (g_x86_crt->ctype)
#define g_crt_mbctype (g_x86_crt->mbctype)
static uint16_t *g_crt_pctype = NULL;
static uint16_t *g_crt_pwctype = NULL;
#else
static uint16_t g_crt_ctype[257];
static uint16_t *g_crt_pctype = g_crt_ctype + 1;
static uint16_t *g_crt_pwctype = g_crt_ctype + 1;
static uint8_t g_crt_mbctype[257];
#endif
static void rt_crt_init_ctype(void) {
#ifdef RT_ARCH_X86
    g_crt_pctype = g_crt_pwctype = g_crt_ctype + 1;
#endif
    for (int ch = 0; ch < 256; ch++) {
        uint16_t m = 0;
        if (ch < 128) {
            if (ch >= 'A' && ch <= 'Z') m |= 0x101;
            if (ch >= 'a' && ch <= 'z') m |= 0x102;
            if (ch >= '0' && ch <= '9') m |= 0x4;
            if ((ch >= 9 && ch <= 13) || ch == ' ') m |= 0x8;
            if (ch >= 0x21 && ch <= 0x7E && !((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9'))) m |= 0x10;
            if (ch < 0x20 || ch == 0x7F) m |= 0x20;
            if (ch == ' ') m |= 0x40; /* _BLANK is the space character only */
            if ((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F')) m |= 0x80;
        }
        g_crt_ctype[ch + 1] = m;
    }
    g_crt_ctype[0] = 0;
}
static int rt_crt_isctype(int ch, int mask) {
    if (ch < -1 || ch > 255) return 0;
    return g_crt_ctype[ch + 1] & mask;
}
static int rt_crt_toupper(int ch) { return (ch >= 'a' && ch <= 'z') ? ch - 32 : ch; }
static int rt_crt_tolower(int ch) { return (ch >= 'A' && ch <= 'Z') ? ch + 32 : ch; }

/* Wide classes: the C table for ASCII and the host's Unicode tables above it, since Windows
   classifies all of Unicode in every locale. Case mapping is ASCII-only in the C locale, as in the
   UCRT, and Unicode in a UTF-8 locale. */
#ifdef RT_ARCH_X86
#define g_crt_mb_cur_max (g_x86_crt->mb_cur_max) /* 1 in the C locale, 4 in a UTF-8 locale */
#else
static int g_crt_mb_cur_max = 1; /* 1 in the C locale, 4 in a UTF-8 locale */
#endif
static locale_t g_crt_utf8_loc = (locale_t)0;
static pthread_once_t g_crt_utf8_loc_once = PTHREAD_ONCE_INIT;
static void rt_crt_utf8_loc_init(void) {
    const char *names[] = { "C.UTF-8", "en_US.UTF-8", "C.utf8", "UTF-8" };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]) && !g_crt_utf8_loc; i++)
        g_crt_utf8_loc = newlocale(LC_CTYPE_MASK, names[i], (locale_t)0);
}
static int rt_crt_iswctype(uint32_t wc, int mask) {
    if (wc == 0xFFFF) return 0;
    if (wc < 128) return g_crt_ctype[wc + 1] & mask;
    pthread_once(&g_crt_utf8_loc_once, rt_crt_utf8_loc_init);
    int m = 0;
    if (wc >= 0x80 && wc < 0xA0) return (mask & 0x20);
    if (g_crt_utf8_loc) {
        locale_t l = g_crt_utf8_loc;
        if (iswupper_l((wint_t)wc, l)) m |= 0x101;
        if (iswlower_l((wint_t)wc, l)) m |= 0x102;
        if (iswalpha_l((wint_t)wc, l)) m |= 0x100;
        if (iswdigit_l((wint_t)wc, l)) m |= 0x4;
        if (iswspace_l((wint_t)wc, l)) m |= 0x8;
        if (iswpunct_l((wint_t)wc, l)) m |= 0x10;
        if (iswcntrl_l((wint_t)wc, l)) m |= 0x20;
        if (iswblank_l((wint_t)wc, l)) m |= 0x40;
    }
    if (wc == 0xA0) m |= 0x48;
    return m & mask;
}
static uint32_t rt_crt_towupper(uint32_t wc) {
    if (wc < 128) return (uint32_t)rt_crt_toupper((int)wc);
    if (wc == 0xFFFF || g_crt_mb_cur_max == 1) return wc;
    pthread_once(&g_crt_utf8_loc_once, rt_crt_utf8_loc_init);
    if (!g_crt_utf8_loc) return wc;
    uint32_t r = (uint32_t)towupper_l((wint_t)wc, g_crt_utf8_loc);
    return r > 0xFFFF ? wc : r;
}
static uint32_t rt_crt_towlower(uint32_t wc) {
    if (wc < 128) return (uint32_t)rt_crt_tolower((int)wc);
    if (wc == 0xFFFF || g_crt_mb_cur_max == 1) return wc;
    pthread_once(&g_crt_utf8_loc_once, rt_crt_utf8_loc_init);
    if (!g_crt_utf8_loc) return wc;
    uint32_t r = (uint32_t)towlower_l((wint_t)wc, g_crt_utf8_loc);
    return r > 0xFFFF ? wc : r;
}

/* ---- locale: "C" and UTF-8 locales ----
   The CRT starts in "C". setlocale accepts "C"/"POSIX", "" (the user's locale, taken as UTF-8)
   and any name ending in ".UTF-8"/".utf8"; other locales fail and return NULL. A UTF-8 locale
   makes multibyte text UTF-8 (the code page GetACP reports); the decimal point is always ".". */
static char g_crt_locale_name[128] = "C";
static bool rt_crt_is_utf8_name(const char *s) {
    const char *dot = strrchr(s, '.');
    return dot && (strcasecmp(dot, ".utf8") == 0 || strcasecmp(dot, ".utf-8") == 0);
}
static const char *rt_crt_setlocale(int cat, const char *name) {
    if (cat < 0 || cat > 5) { rt_crt_fail(RT_WEINVAL); return NULL; }
    if (!name) return g_crt_locale_name;
    const char *result;
    if (strcmp(name, "C") == 0 || strcmp(name, "POSIX") == 0) result = "C";
    else if (name[0] == 0 || strcasecmp(name, ".utf8") == 0 || strcasecmp(name, ".utf-8") == 0) result = "English_United States.utf8";
    else if (rt_crt_is_utf8_name(name)) result = name;
    else return NULL;
    /* shortcut: categories are not tracked separately; any category change sets the whole
       locale, which matters only for apps that mix C and UTF-8 per category. */
    snprintf(g_crt_locale_name, sizeof(g_crt_locale_name), "%s", result);
    g_crt_mb_cur_max = strcmp(result, "C") == 0 ? 1 : 4;
    return g_crt_locale_name;
}
static uint8_t g_crt_lconv[152];
static char g_crt_lconv_charmax[2] = { 127, 0 };
static uint16_t g_crt_lconv_wdot[2] = { '.', 0 };
static uint16_t g_crt_lconv_wempty[1] = { 0 };
static uint64_t rt_crt_localeconv(void) {
    /* struct lconv: 10 char* fields, 8 char fields, then 8 wchar_t* fields. */
    static const char *const strs[10] = { ".", "", "", "", "", "", "", "", "", "" };
    for (int i = 0; i < 10; i++) { uint64_t p = (uint64_t)(uintptr_t)strs[i]; memcpy(g_crt_lconv + i * 8, &p, 8); }
    memset(g_crt_lconv + 80, 127, 8);
    for (int i = 0; i < 8; i++) {
        uint64_t p = (uint64_t)(uintptr_t)(i == 0 ? g_crt_lconv_wdot : g_crt_lconv_wempty);
        memcpy(g_crt_lconv + 88 + i * 8, &p, 8);
    }
    (void)g_crt_lconv_charmax;
    return (uint64_t)(uintptr_t)g_crt_lconv;
}

/* ---- multibyte <-> wide (UTF-16) ----
   In the C locale (MB_CUR_MAX 1) a byte is the character of the same value and characters above
   255 don't convert, as on Windows. In a UTF-8 locale the multibyte form is UTF-8. Windows
   mbstate_t is 8 bytes; a pending low surrogate or partial UTF-8 bytes are kept there. */
static bool rt_crt_mb_utf8(void) { return g_crt_mb_cur_max > 1; }
typedef struct { uint32_t wchar; uint16_t bytes; uint16_t state; } RtCrtMbState;
static _Thread_local RtCrtMbState g_crt_mbstate_internal[4];

/* mbrtowc: returns bytes used, 0 for NUL, (size_t)-1 invalid (EILSEQ), -2 incomplete, -3 when it
   returned the second half of a surrogate pair from the state. */
static size_t rt_crt_mbrtowc(uint16_t *pwc, const unsigned char *s, size_t n, RtCrtMbState *st) {
    if (st->state == 1) { /* a low surrogate is waiting */
        if (pwc) *pwc = (uint16_t)st->wchar;
        st->state = 0; st->wchar = 0;
        return (size_t)-3;
    }
    if (!s) { st->state = 0; st->bytes = 0; st->wchar = 0; return 0; }
    if (n == 0) return (size_t)-2;
    if (!rt_crt_mb_utf8()) {
        if (pwc) *pwc = s[0];
        return s[0] ? 1 : 0;
    }
    /* Bytes saved from an earlier incomplete call come first. */
    unsigned char buf[4];
    size_t have = 0;
    if (st->state == 2) {
        have = st->bytes & 0xFF;
        for (size_t i = 0; i < have; i++) buf[i] = (unsigned char)(st->wchar >> (8 * i));
    }
    size_t take = 0;
    while (have < 4 && take < n) {
        buf[have++] = s[take++];
        uint32_t cp;
        size_t r = rt_crt_utf8_decode(buf, have, &cp);
        if (r == (size_t)-2) continue;
        st->state = 0; st->bytes = 0; st->wchar = 0;
        if (r == 0) { rt_crt_fail(RT_WEILSEQ); return (size_t)-1; }
        if (cp >= 0x10000) {
            cp -= 0x10000;
            if (pwc) *pwc = (uint16_t)(0xD800 + (cp >> 10));
            st->state = 1;
            st->wchar = 0xDC00 + (cp & 0x3FF);
        } else if (pwc) {
            *pwc = (uint16_t)cp;
        }
        return cp == 0 ? 0 : take;
    }
    if (have >= 4) { st->state = 0; rt_crt_fail(RT_WEILSEQ); return (size_t)-1; }
    st->state = 2;
    st->bytes = (uint16_t)have;
    st->wchar = 0;
    for (size_t i = 0; i < have; i++) st->wchar |= (uint32_t)buf[i] << (8 * i);
    return (size_t)-2;
}
/* wcrtomb: a high surrogate is held in the state until its low half arrives. */
static size_t rt_crt_wcrtomb(char *s, uint16_t wc, RtCrtMbState *st) {
    char tmp[8];
    if (!s) { s = tmp; wc = 0; }
    if (!rt_crt_mb_utf8()) {
        if (wc > 255) { rt_crt_fail(RT_WEILSEQ); return (size_t)-1; }
        s[0] = (char)wc;
        return 1;
    }
    if (wc >= 0xD800 && wc <= 0xDBFF) { st->state = 3; st->wchar = wc; return 0; }
    uint32_t cp = wc;
    if (wc >= 0xDC00 && wc <= 0xDFFF) {
        if (st->state != 3) { rt_crt_fail(RT_WEILSEQ); return (size_t)-1; }
        cp = 0x10000u + (((st->wchar - 0xD800u) << 10) | (wc - 0xDC00u));
    } else if (st->state == 3) {
        st->state = 0;
        rt_crt_fail(RT_WEILSEQ);
        return (size_t)-1;
    }
    st->state = 0; st->wchar = 0;
    return rt_crt_utf8_encode(cp, s);
}
/* mbstowcs(dst, src, n): convert up to n units; dst NULL counts. Returns (size_t)-1 on bad input. */
static size_t rt_crt_mbstowcs(uint16_t *dst, const char *src, size_t n) {
    if (!src) { rt_crt_fail(RT_WEINVAL); return (size_t)-1; }
    const unsigned char *s = (const unsigned char *)src;
    size_t len = strlen(src), i = 0, out = 0;
    if (!rt_crt_mb_utf8()) {
        for (; i < len && (!dst || out < n); i++, out++) if (dst) dst[out] = s[i];
        if (dst && out < n) dst[out] = 0;
        return out;
    }
    while (i < len && (!dst || out < n)) {
        uint32_t cp;
        size_t r = rt_crt_utf8_decode(s + i, len - i, &cp);
        if (r == 0 || r == (size_t)-2) { rt_crt_fail(RT_WEILSEQ); return (size_t)-1; }
        if (cp >= 0x10000) {
            if (dst && out + 2 > n) break;
            cp -= 0x10000;
            if (dst) { dst[out] = (uint16_t)(0xD800 + (cp >> 10)); dst[out + 1] = (uint16_t)(0xDC00 + (cp & 0x3FF)); }
            out += 2;
        } else {
            if (dst) dst[out] = (uint16_t)cp;
            out++;
        }
        i += r;
    }
    if (dst && out < n) dst[out] = 0;
    return out;
}
/* wcstombs(dst, src, n): up to n bytes, never splitting a character; dst NULL counts. */
static size_t rt_crt_wcstombs(char *dst, const uint16_t *src, size_t n) {
    if (!src) { rt_crt_fail(RT_WEINVAL); return (size_t)-1; }
    size_t out = 0;
    if (!rt_crt_mb_utf8()) {
        for (size_t i = 0; src[i] && (!dst || out < n); i++, out++) {
            if (src[i] > 255) { rt_crt_fail(RT_WEILSEQ); return (size_t)-1; }
            if (dst) dst[out] = (char)src[i];
        }
        if (dst && out < n) dst[out] = 0;
        return out;
    }
    for (size_t i = 0; src[i]; i++) {
        uint32_t cp = src[i];
        if (cp >= 0xD800 && cp <= 0xDBFF && src[i + 1] >= 0xDC00 && src[i + 1] <= 0xDFFF) {
            cp = 0x10000u + (((cp - 0xD800u) << 10) | (src[i + 1] - 0xDC00u));
            i++;
        } else if (cp >= 0xD800 && cp <= 0xDFFF) {
            rt_crt_fail(RT_WEILSEQ);
            return (size_t)-1;
        }
        char buf[4];
        size_t k = rt_crt_utf8_encode(cp, buf);
        if (dst) {
            if (out + k > n) break;
            memcpy(dst + out, buf, k);
        }
        out += k;
    }
    if (dst && out < n) dst[out] = 0;
    return out;
}

/* ---- integer parsing (strtol family) on narrow or wide text ---- */
static inline uint32_t rt_crt_unit(const void *s, size_t i, bool wide) {
    return wide ? ((const uint16_t *)s)[i] : ((const unsigned char *)s)[i];
}
static bool rt_crt_isspace_unit(uint32_t u) { return u == ' ' || (u >= 9 && u <= 13); }
/* Parse an integer like Windows strtol/strtoul/_strtoi64/_strtoui64: `bits` is 32 or 64 and
   `is_signed` picks the signed range. On overflow the result clamps and errno is ERANGE; the
   unsigned forms negate a leading '-' in their own width. Returns the units consumed in *used
   (0 when nothing parsed). */
static uint64_t rt_crt_parse_int(const void *s, bool wide, int base, bool is_signed, int bits, size_t *used) {
    size_t i = 0;
    *used = 0;
    if (!s || base < 0 || base == 1 || base > 36) { rt_crt_fail(RT_WEINVAL); return 0; }
    while (rt_crt_isspace_unit(rt_crt_unit(s, i, wide))) i++;
    bool neg = false;
    uint32_t u = rt_crt_unit(s, i, wide);
    if (u == '-' || u == '+') { neg = (u == '-'); i++; }
    if ((base == 0 || base == 16) && rt_crt_unit(s, i, wide) == '0' && (rt_crt_unit(s, i + 1, wide) | 0x20) == 'x') {
        uint32_t d = rt_crt_unit(s, i + 2, wide);
        bool hex = (d >= '0' && d <= '9') || ((d | 0x20) >= 'a' && (d | 0x20) <= 'f');
        if (hex) { i += 2; base = 16; }
        else if (base == 0) base = 8;
    } else if (base == 0) {
        base = (rt_crt_unit(s, i, wide) == '0') ? 8 : 10;
    }
    uint64_t limit = (bits == 64) ? (is_signed ? (neg ? (uint64_t)INT64_MAX + 1u : (uint64_t)INT64_MAX) : UINT64_MAX)
                                  : (is_signed ? (neg ? 0x80000000ULL : 0x7FFFFFFFULL) : 0xFFFFFFFFULL);
    uint64_t val = 0;
    bool any = false, over = false;
    for (;; i++) {
        uint32_t ch = rt_crt_unit(s, i, wide);
        int d;
        if (ch >= '0' && ch <= '9') d = (int)(ch - '0');
        else if ((ch | 0x20) >= 'a' && (ch | 0x20) <= 'z') d = (int)((ch | 0x20) - 'a') + 10;
        else break;
        if (d >= base) break;
        any = true;
        if (!over) {
            if (val > (limit - (uint64_t)d) / (uint64_t)base) over = true;
            else val = val * (uint64_t)base + (uint64_t)d;
        }
    }
    if (!any) return 0;
    *used = i;
    if (over) {
        rt_crt_fail(RT_WERANGE);
        if (is_signed) return neg ? (bits == 64 ? (uint64_t)INT64_MIN : (uint64_t)(int64_t)INT32_MIN)
                                  : (bits == 64 ? (uint64_t)INT64_MAX : 0x7FFFFFFFULL);
        return bits == 64 ? UINT64_MAX : 0xFFFFFFFFULL;
    }
    if (is_signed) {
        int64_t sv = neg ? -(int64_t)val : (int64_t)val;
        if (neg && val == (uint64_t)INT64_MAX + 1u) sv = INT64_MIN;
        return (uint64_t)sv;
    }
    if (neg) val = (bits == 64) ? (uint64_t)(-(int64_t)val) : (uint64_t)(uint32_t)(-(int64_t)val);
    return val;
}
/* Wrapper that also stores the end pointer (in units of the input). */
static uint64_t rt_crt_strtoi(const void *s, uint64_t endp, int base, bool is_signed, int bits, bool wide) {
    size_t used;
    uint64_t v = rt_crt_parse_int(s, wide, base, is_signed, bits, &used);
    if (endp) wr64(endp, (uint64_t)(uintptr_t)s + used * (wide ? 2u : 1u));
    return v;
}
/* strtod on narrow or wide input; Windows accepts inf, nan and hexadecimal floats too. Narrow
   text is parsed in place; wide text is narrowed up to its first non-ASCII unit, which strtod
   would stop at anyway. */
static double rt_crt_strtod(const void *s, uint64_t endp, bool wide) {
    if (!s) { rt_crt_fail(RT_WEINVAL); return 0.0; }
    char *buf = (char *)s;
    if (wide) {
        size_t n = 0;
        while (rt_crt_unit(s, n, true) && rt_crt_unit(s, n, true) <= 0x7F) n++;
        buf = (char *)malloc(n + 1);
        if (!buf) { rt_crt_fail(RT_WENOMEM); if (endp) wr64(endp, (uint64_t)(uintptr_t)s); return 0.0; }
        for (size_t i = 0; i < n; i++) buf[i] = (char)rt_crt_unit(s, i, true);
        buf[n] = 0;
    }
    char *end;
    errno = 0;
    double v = strtod(buf, &end);
    if (errno == ERANGE) rt_crt_fail(RT_WERANGE);
    if (endp) wr64(endp, (uint64_t)(uintptr_t)s + (size_t)(end - buf) * (wide ? 2u : 1u));
    if (wide) free(buf);
    return v;
}

/* _itoa family: digits in `radix` (2-36), lowercase; only radix 10 shows a sign. */
static size_t rt_crt_utoa(uint64_t v, bool neg, unsigned radix, char *out) {
    char tmp[72];
    size_t n = 0;
    do { unsigned d = (unsigned)(v % radix); tmp[n++] = (char)(d < 10 ? '0' + d : 'a' + d - 10); v /= radix; } while (v);
    size_t k = 0;
    if (neg) out[k++] = '-';
    while (n) out[k++] = tmp[--n];
    out[k] = 0;
    return k;
}
static int rt_crt_xtoa(uint64_t v, bool is_signed, int bits, void *buf, size_t cap, unsigned radix, bool wide, bool secure) {
    if (!buf || (secure && cap == 0) || radix < 2 || radix > 36) { rt_crt_fail(RT_WEINVAL); return RT_WEINVAL; }
    bool neg = false;
    if (bits == 32) v = (uint32_t)v;
    if (is_signed && radix == 10) {
        int64_t sv = (bits == 32) ? (int64_t)(int32_t)(uint32_t)v : (int64_t)v;
        if (sv < 0) { neg = true; v = (uint64_t)0 - (uint64_t)sv; }
    }
    char tmp[72];
    size_t n = rt_crt_utoa(v, neg, radix, tmp);
    if (secure && n + 1 > cap) {
        if (wide) ((uint16_t *)buf)[0] = 0; else ((char *)buf)[0] = 0;
        rt_crt_fail(RT_WERANGE);
        return RT_WERANGE;
    }
    if (wide) { for (size_t i = 0; i <= n; i++) ((uint16_t *)buf)[i] = (uint8_t)tmp[i]; }
    else memcpy(buf, tmp, n + 1);
    return 0;
}

/* ---- wide string helpers on UTF-16 units ---- */
static int rt_crt_wcsncmp(const uint16_t *a, const uint16_t *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
        if (!a[i]) return 0;
    }
    return 0;
}
static int rt_crt_wcsnicmp(const uint16_t *a, const uint16_t *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        uint32_t x = rt_crt_towlower(a[i]), y = rt_crt_towlower(b[i]);
        if (x != y) return x < y ? -1 : 1;
        if (!x) return 0;
    }
    return 0;
}
static const uint16_t *rt_crt_wcschr(const uint16_t *s, uint16_t ch) {
    for (;; s++) { if (*s == ch) return s; if (!*s) return NULL; }
}
static const uint16_t *rt_crt_wcsrchr(const uint16_t *s, uint16_t ch) {
    const uint16_t *last = NULL;
    for (;; s++) { if (*s == ch) last = s; if (!*s) return last; }
}
static const uint16_t *rt_crt_wcsstr(const uint16_t *h, const uint16_t *n) {
    size_t nl = rt_crt_wcslen(n);
    if (!nl) return h;
    for (; *h; h++) if (*h == *n && rt_crt_wcsncmp(h, n, nl) == 0) return h;
    return NULL;
}
static size_t rt_crt_wcsspn(const uint16_t *s, const uint16_t *set, bool accept) {
    size_t i = 0;
    for (; s[i]; i++) {
        bool in = rt_crt_wcschr(set, s[i]) != NULL && s[i] != 0;
        if (in != accept) break;
    }
    return i;
}
static uint16_t *rt_crt_wcsdup(const uint16_t *s) {
    if (!s) return NULL;
    size_t n = rt_crt_wcslen(s) + 1;
    uint16_t *d = (uint16_t *)malloc(n * 2);
    if (d) memcpy(d, s, n * 2);
    else rt_crt_fail(RT_WENOMEM);
    return d;
}
/* strtok-style tokenizer for both widths; *ctx keeps the position. */
static void *rt_crt_tok(void *s, const void *delim, uint64_t *ctx, bool wide) {
    size_t unit = wide ? 2 : 1;
    uint8_t *p = s ? (uint8_t *)s : (uint8_t *)(uintptr_t)*ctx;
    if (!p || !delim) return NULL;
    #define RT_TOK_U(ptr) (wide ? *(uint16_t *)(ptr) : *(uint8_t *)(ptr))
    #define RT_TOK_IN(ch) ({ bool _in = false; for (size_t _k = 0; rt_crt_unit(delim, _k, wide); _k++) if (rt_crt_unit(delim, _k, wide) == (ch)) { _in = true; break; } _in; })
    while (RT_TOK_U(p) && RT_TOK_IN(RT_TOK_U(p))) p += unit;
    if (!RT_TOK_U(p)) { *ctx = (uint64_t)(uintptr_t)p; return NULL; }
    uint8_t *start = p;
    while (RT_TOK_U(p) && !RT_TOK_IN(RT_TOK_U(p))) p += unit;
    if (RT_TOK_U(p)) {
        if (wide) *(uint16_t *)p = 0; else *p = 0;
        p += unit;
    }
    *ctx = (uint64_t)(uintptr_t)p;
    #undef RT_TOK_U
    #undef RT_TOK_IN
    return start;
}
static _Thread_local uint64_t g_crt_strtok_ctx = 0;
static _Thread_local uint64_t g_crt_wcstok_ctx = 0;

/* Bounds-checked copies (strcpy_s family) for both widths. Returns errno values. */
static int rt_crt_copy_s(void *dst, size_t cap, const void *src, size_t count, bool wide, bool append, bool truncate_ok) {
    size_t unit = wide ? 2 : 1;
    #define RT_CS_GET(p, i) (wide ? ((const uint16_t *)(p))[i] : ((const uint8_t *)(p))[i])
    #define RT_CS_SET(p, i, v) do { if (wide) ((uint16_t *)(p))[i] = (uint16_t)(v); else ((uint8_t *)(p))[i] = (uint8_t)(v); } while (0)
    if (!dst || cap == 0) { rt_crt_fail(RT_WEINVAL); return RT_WEINVAL; }
    if (!src) { RT_CS_SET(dst, 0, 0); rt_crt_fail(RT_WEINVAL); return RT_WEINVAL; }
    size_t start = 0;
    if (append) {
        while (start < cap && RT_CS_GET(dst, start)) start++;
        if (start == cap) { RT_CS_SET(dst, 0, 0); rt_crt_fail(RT_WEINVAL); return RT_WEINVAL; }
    }
    size_t i = 0;
    while (i < count && RT_CS_GET(src, i)) {
        if (start + i + 1 >= cap) {
            if (truncate_ok) { RT_CS_SET(dst, cap - 1, 0); return RT_WSTRUNCATE; }
            RT_CS_SET(dst, 0, 0);
            rt_crt_fail(RT_WERANGE);
            return RT_WERANGE;
        }
        RT_CS_SET(dst, start + i, RT_CS_GET(src, i));
        i++;
    }
    RT_CS_SET(dst, start + i, 0);
    (void)unit;
    #undef RT_CS_GET
    #undef RT_CS_SET
    return 0;
}
