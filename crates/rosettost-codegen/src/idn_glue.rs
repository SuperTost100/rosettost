//! Internationalized domain names: `IdnToAscii`, `IdnToUnicode` and `IdnToNameprepUnicode`
//! (normaliz.dll, and kernel32.dll, which exports them too). Labels go through the UTS #46
//! mapping and NFC, then Punycode (RFC 3492) with the `xn--` prefix, with the Windows flags,
//! limits and error codes. The Unicode data is generated into `idn/tables.c` by
//! `tools/gen_idna_tables.py`.

/// The IDN glue: the generated tables, then the conversion code.
pub const GLUE_IDN_C: &str = concat!(
    include_str!("idn/tables.c"),
    r#"
/* --- IDN (normaliz.dll) ---
   Windows 8 and later implement IDNA2008 with the UTS #46 mapping. Behaviour the documentation
   leaves open is inferred, and marked "inferred" below:
   - The deviation characters use transitional processing, as IDNA2003 did: ß becomes "ss", final
     sigma becomes sigma, ZWJ and ZWNJ are dropped (inferred). A decoded xn-- label may still hold
     them, as UTS #46 allows.
   - ASCII labels are lower-cased by the mapping like every other character (inferred).
   - Characters UTS #46 keeps only for IDNA2003 compatibility (NV8 and XV8: emoji and other
     symbols) are refused, as IDNA2008 refuses them (inferred).
   - Without IDN_USE_STD3_ASCII_RULES, ASCII punctuation such as '_' or '*' is allowed in labels,
     as the documentation says some local networks allow it in computer names.
   - An empty string, an empty label other than a final root label ("example.com."), a label over
     63 characters and an IdnToAscii result over 255 characters fail with ERROR_INVALID_NAME
     (inferred from the DNS limits). IdnToUnicode applies the same limits to its ASCII input.
   - IdnToUnicode refuses non-ASCII input with ERROR_INVALID_NAME: the documentation says the
     input must be ASCII (inferred error code). */
enum {
    RT_IDN_T_VALID, RT_IDN_T_MARK, RT_IDN_T_IGNORED, RT_IDN_T_DISALLOWED, RT_IDN_T_UNASSIGNED,
    RT_IDN_T_STD3_VALID, RT_IDN_T_DEVIATION, RT_IDN_T_DELTA, RT_IDN_T_ALT, RT_IDN_T_POOL
};
#define RT_IDN_ALLOW_UNASSIGNED 0x1u
#define RT_IDN_STD3 0x2u
#define RT_IDN_EMAIL 0x4u
#define RT_IDN_RAW 0x8u
enum { RT_IDN_TO_ASCII, RT_IDN_TO_UNICODE, RT_IDN_NAMEPREP };

typedef struct { uint32_t *v; size_t n, cap; bool oom; } RtIdnBuf;

static void rt_idn_push(RtIdnBuf *b, uint32_t c) {
    if (b->n == b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 64;
        uint32_t *v = (uint32_t*)realloc(b->v, cap * sizeof *v);
        if (!v) { b->oom = true; return; }
        b->v = v; b->cap = cap;
    }
    b->v[b->n++] = c;
}
static void rt_idn_push_n(RtIdnBuf *b, const uint32_t *s, size_t n) { for (size_t i = 0; i < n; i++) rt_idn_push(b, s[i]); }
static void rt_idn_free(RtIdnBuf *b) { free(b->v); b->v = NULL; b->n = b->cap = 0; }

/* The g_idn_map run holding cp: its info word, and its first code point in *start. */
static uint32_t rt_idn_info(uint32_t cp, uint32_t *start) {
    size_t lo = 0, hi = RT_IDN_MAP_N;
    while (hi - lo > 1) { size_t mid = (lo + hi) / 2; if (g_idn_map[2 * mid] <= cp) lo = mid; else hi = mid; }
    *start = g_idn_map[2 * lo];
    return g_idn_map[2 * lo + 1];
}
static unsigned rt_idn_type(uint32_t cp) {
    uint32_t start, info = rt_idn_info(cp, &start);
    unsigned t = info & 15u;
    return (t == RT_IDN_T_ALT && ((cp - start) & 1u)) ? RT_IDN_T_VALID : t;
}

/* Appends the UTS #46 mapping of cp to out. False when cp is disallowed under these flags. */
static bool rt_idn_map_cp(uint32_t cp, uint32_t flags, RtIdnBuf *out) {
    uint32_t start, info = rt_idn_info(cp, &start);
    unsigned t = info & 15u;
    if (t == RT_IDN_T_ALT && ((cp - start) & 1u)) t = RT_IDN_T_VALID;
    if ((info & 16u) && (flags & RT_IDN_STD3)) return false; /* maps to ASCII STD3 refuses */
    switch (t) {
    case RT_IDN_T_VALID: case RT_IDN_T_MARK: rt_idn_push(out, cp); return true;
    case RT_IDN_T_STD3_VALID: if (flags & RT_IDN_STD3) return false; rt_idn_push(out, cp); return true;
    case RT_IDN_T_IGNORED: return true;
    case RT_IDN_T_UNASSIGNED: if (!(flags & RT_IDN_ALLOW_UNASSIGNED)) return false; rt_idn_push(out, cp); return true;
    case RT_IDN_T_DELTA: case RT_IDN_T_ALT: rt_idn_push(out, cp + (uint32_t)((int32_t)info >> 8)); return true;
    case RT_IDN_T_POOL: case RT_IDN_T_DEVIATION: {
        uint32_t idx = info >> 14, n = (info >> 8) & 63u;
        if (t == RT_IDN_T_POOL) idx += (cp - start) * n;
        rt_idn_push_n(out, g_idn_pool + idx, n);
        return true;
    }
    default: return false;
    }
}

/* --- NFC --- */
static uint8_t rt_idn_ccc(uint32_t cp) {
    if (cp < 0x300u) return 0;
    size_t lo = 0, hi = RT_IDN_CCC_N;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (g_idn_ccc[2 * mid] > cp) hi = mid;
        else if ((g_idn_ccc[2 * mid + 1] >> 8) < cp) lo = mid + 1;
        else return (uint8_t)g_idn_ccc[2 * mid + 1];
    }
    return 0;
}
static const uint32_t *rt_idn_decomp_of(uint32_t cp) {
    size_t lo = 0, hi = RT_IDN_DECOMP_N;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (g_idn_decomp[3 * mid] < cp) lo = mid + 1; else if (g_idn_decomp[3 * mid] > cp) hi = mid; else return g_idn_decomp + 3 * mid;
    }
    return NULL;
}
static void rt_idn_decompose(uint32_t cp, RtIdnBuf *out) {
    if (cp - 0xAC00u < 11172u) { /* Hangul syllable */
        uint32_t s = cp - 0xAC00u;
        rt_idn_push(out, 0x1100u + s / 588u);
        rt_idn_push(out, 0x1161u + (s % 588u) / 28u);
        if (s % 28u) rt_idn_push(out, 0x11A7u + s % 28u);
        return;
    }
    const uint32_t *d = rt_idn_decomp_of(cp);
    if (!d) { rt_idn_push(out, cp); return; }
    rt_idn_decompose(d[1], out);
    if (d[2] & 0x7FFFFFFFu) rt_idn_decompose(d[2] & 0x7FFFFFFFu, out);
}
/* The primary composite of a + b, or 0. */
static uint32_t rt_idn_compose_pair(uint32_t a, uint32_t b) {
    if (a - 0x1100u < 19u && b - 0x1161u < 21u) return 0xAC00u + ((a - 0x1100u) * 21u + (b - 0x1161u)) * 28u;
    if (a - 0xAC00u < 11172u && (a - 0xAC00u) % 28u == 0 && b - 0x11A8u < 27u) return a + (b - 0x11A7u);
    for (size_t i = 0; i < RT_IDN_DECOMP_N; i++) {
        const uint32_t *d = g_idn_decomp + 3 * i;
        if (d[1] == a && d[2] == (b | 0x80000000u)) return d[0];
    }
    return 0;
}
/* Replaces b with its NFC form. */
static void rt_idn_nfc(RtIdnBuf *b) {
    RtIdnBuf d = {0};
    for (size_t i = 0; i < b->n; i++) rt_idn_decompose(b->v[i], &d);
    if (d.oom) { b->oom = true; rt_idn_free(&d); return; }
    for (size_t i = 1; i < d.n; i++) { /* canonical ordering */
        uint8_t c = rt_idn_ccc(d.v[i]);
        for (size_t j = i; c && j > 0 && rt_idn_ccc(d.v[j - 1]) > c; j--) { uint32_t t = d.v[j]; d.v[j] = d.v[j - 1]; d.v[j - 1] = t; }
    }
    size_t w = 0;
    if (d.n) {
        size_t starter = 0;
        bool have_starter = rt_idn_ccc(d.v[0]) == 0;
        int last = have_starter ? 0 : 256;
        w = 1;
        for (size_t i = 1; i < d.n; i++) {
            uint32_t ch = d.v[i];
            int cc = rt_idn_ccc(ch);
            uint32_t comp = have_starter ? rt_idn_compose_pair(d.v[starter], ch) : 0;
            /* ch composes unless a character of the same or a higher class, or any starter,
               stands between it and the starter. */
            if (comp && (last < cc || last == 0)) { d.v[starter] = comp; continue; }
            if (cc == 0) { starter = w; have_starter = true; }
            last = cc;
            d.v[w++] = ch;
        }
    }
    d.n = w;
    rt_idn_free(b);
    *b = d;
}

/* --- Punycode (RFC 3492) --- */
static uint32_t rt_puny_adapt(uint32_t delta, uint32_t points, bool first) {
    delta = first ? delta / 700u : delta / 2u;
    delta += delta / points;
    uint32_t k = 0;
    while (delta > 455u) { delta /= 35u; k += 36u; } /* ((base - tmin) * tmax) / 2 */
    return k + 36u * delta / (delta + 38u);
}
static uint32_t rt_puny_digit(uint32_t d) { return d < 26u ? 'a' + d : '0' + d - 26u; }
static uint32_t rt_puny_t(uint32_t k, uint32_t bias) { return k <= bias ? 1u : k >= bias + 26u ? 26u : k - bias; }

static bool rt_puny_encode(const uint32_t *in, size_t n, RtIdnBuf *out) {
    uint32_t b = 0;
    for (size_t i = 0; i < n; i++) if (in[i] < 0x80u) { rt_idn_push(out, in[i]); b++; }
    if (b) rt_idn_push(out, '-');
    uint32_t cp = 128, delta = 0, bias = 72, h = b;
    while (h < n) {
        uint32_t m = UINT32_MAX;
        for (size_t i = 0; i < n; i++) if (in[i] >= cp && in[i] < m) m = in[i];
        if (m - cp > (UINT32_MAX - delta) / (h + 1u)) return false;
        delta += (m - cp) * (h + 1u);
        cp = m;
        for (size_t i = 0; i < n; i++) {
            if (in[i] < cp && ++delta == 0) return false;
            if (in[i] != cp) continue;
            uint32_t q = delta;
            for (uint32_t k = 36;; k += 36) {
                uint32_t t = rt_puny_t(k, bias);
                if (q < t) break;
                rt_idn_push(out, rt_puny_digit(t + (q - t) % (36u - t)));
                q = (q - t) / (36u - t);
            }
            rt_idn_push(out, rt_puny_digit(q));
            bias = rt_puny_adapt(delta, h + 1u, h == b);
            delta = 0;
            h++;
        }
        delta++;
        cp++;
    }
    return true;
}

static bool rt_puny_decode(const uint32_t *in, size_t n, RtIdnBuf *out) {
    size_t b = 0;
    for (size_t i = 0; i < n; i++) if (in[i] == '-') b = i;
    for (size_t i = 0; i < b; i++) { if (in[i] >= 0x80u) return false; rt_idn_push(out, in[i]); }
    uint32_t cp = 128, i = 0, bias = 72;
    for (size_t pos = b ? b + 1 : 0; pos < n;) {
        uint32_t oldi = i, w = 1;
        for (uint32_t k = 36;; k += 36) {
            if (pos >= n) return false;
            uint32_t c = in[pos++], digit;
            if (c - '0' < 10u) digit = c - '0' + 26u;
            else if (c - 'A' < 26u) digit = c - 'A';
            else if (c - 'a' < 26u) digit = c - 'a';
            else return false;
            if (digit > (UINT32_MAX - i) / w) return false;
            i += digit * w;
            uint32_t t = rt_puny_t(k, bias);
            if (digit < t) break;
            if (w > UINT32_MAX / (36u - t)) return false;
            w *= 36u - t;
        }
        uint32_t len = (uint32_t)out->n + 1u;
        bias = rt_puny_adapt(i - oldi, len, oldi == 0);
        if (i / len > UINT32_MAX - cp) return false;
        cp += i / len;
        i %= len;
        if (cp > 0x10FFFFu || cp - 0xD800u < 0x800u || cp < 0x80u) return false;
        rt_idn_push(out, 0);
        if (out->oom) return false;
        memmove(out->v + i + 1, out->v + i, (out->n - 1 - i) * sizeof(uint32_t));
        out->v[i++] = cp;
    }
    return !out->oom;
}

/* --- Labels --- */
static bool rt_idn_is_dot(uint32_t c) { return c == '.' || c == 0x3002u || c == 0xFF0Eu || c == 0xFF61u; }
static bool rt_idn_ascii(const uint32_t *v, size_t n) { for (size_t i = 0; i < n; i++) if (v[i] >= 0x80u) return false; return true; }
static bool rt_idn_has_ace_prefix(const uint32_t *v, size_t n) {
    return n >= 4 && (v[0] | 0x20u) == 'x' && (v[1] | 0x20u) == 'n' && v[2] == '-' && v[3] == '-';
}

/* The UTS #46 validity criteria for one label. decoded: the label came from an xn-- label, so
   the deviation characters are valid in it. */
static bool rt_idn_valid_label(const uint32_t *v, size_t n, uint32_t flags, bool decoded) {
    if (!n) return true;
    if (rt_idn_type(v[0]) == RT_IDN_T_MARK) return false;
    /* IDN_USE_STD3_ASCII_RULES: the label cannot begin or end with a hyphen. shortcut: the rule
       against "--" in the third and fourth positions (UTS #46 CheckHyphens) is not applied, as
       IDNA2003 did not; apply it if Windows turns out to. */
    if ((flags & RT_IDN_STD3) && (v[0] == '-' || v[n - 1] == '-')) return false;
    for (size_t i = 0; i < n; i++) {
        if (v[i] <= 0x20u || v[i] == 0x7Fu) return false; /* a mapping to a space (U+00A0) */
        switch (rt_idn_type(v[i])) {
        case RT_IDN_T_VALID: case RT_IDN_T_MARK: break;
        case RT_IDN_T_STD3_VALID: if (flags & RT_IDN_STD3) return false; break;
        case RT_IDN_T_UNASSIGNED: if (!(flags & RT_IDN_ALLOW_UNASSIGNED)) return false; break;
        case RT_IDN_T_DEVIATION:
            if (!decoded) return false;
            /* shortcut: CONTEXTJ only checks for a preceding virama; the ZWNJ joining-type rule
               needs the Arabic joining data, so ZWNJ without a virama is refused. */
            if ((v[i] == 0x200Cu || v[i] == 0x200Du) && (i == 0 || rt_idn_ccc(v[i - 1]) != 9)) return false;
            break;
        default: return false;
        }
    }
    /* shortcut: the IDNA2008 CONTEXTO rules (middle dot between two l, Greek keraia, Hebrew
       punctuation, katakana middle dot, Arabic-Indic digit mixing) are not checked, as UTS #46
       does not check them either; add script data if Windows is found to refuse those labels. */
    return true;
}

/* --- The bidi rule (RFC 5893) --- */
enum { RT_BIDI_L, RT_BIDI_R, RT_BIDI_AL, RT_BIDI_AN, RT_BIDI_EN, RT_BIDI_ES, RT_BIDI_CS, RT_BIDI_ET, RT_BIDI_ON, RT_BIDI_BN, RT_BIDI_NSM, RT_BIDI_OTHER };
static unsigned rt_idn_bidi_class(uint32_t cp) {
    size_t lo = 0, hi = RT_IDN_BIDI_N;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (g_idn_bidi[2 * mid] > cp) hi = mid;
        else if ((g_idn_bidi[2 * mid + 1] >> 8) < cp) lo = mid + 1;
        else return g_idn_bidi[2 * mid + 1] & 0xFFu;
    }
    return RT_BIDI_L;
}
static bool rt_idn_bidi_rtl(unsigned c) { return c == RT_BIDI_R || c == RT_BIDI_AL || c == RT_BIDI_AN; }
static bool rt_idn_bidi_label_ok(const uint32_t *v, size_t n) {
    if (!n) return true;
    unsigned first = rt_idn_bidi_class(v[0]);
    size_t e = n;
    while (e > 0 && rt_idn_bidi_class(v[e - 1]) == RT_BIDI_NSM) e--;
    if (e == 0) return false;
    unsigned last = rt_idn_bidi_class(v[e - 1]);
    if (first == RT_BIDI_R || first == RT_BIDI_AL) {
        bool en = false, an = false;
        for (size_t i = 0; i < n; i++) {
            unsigned c = rt_idn_bidi_class(v[i]);
            if (c == RT_BIDI_L || c == RT_BIDI_OTHER) return false;
            en |= c == RT_BIDI_EN;
            an |= c == RT_BIDI_AN;
        }
        return !(en && an) && (last == RT_BIDI_R || last == RT_BIDI_AL || last == RT_BIDI_EN || last == RT_BIDI_AN);
    }
    if (first != RT_BIDI_L) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned c = rt_idn_bidi_class(v[i]);
        if (rt_idn_bidi_rtl(c) || c == RT_BIDI_OTHER) return false;
    }
    return last == RT_BIDI_L || last == RT_BIDI_EN;
}
/* A domain with a right-to-left character (R, AL or AN) anywhere must pass the bidi rule in
   every label. u holds the Unicode labels separated by '.'. */
static bool rt_idn_bidi_ok(const uint32_t *u, size_t n) {
    bool bidi = false;
    for (size_t i = 0; i < n && !bidi; i++) bidi = rt_idn_bidi_rtl(rt_idn_bidi_class(u[i]));
    if (!bidi) return true;
    for (size_t a = 0; a < n;) {
        size_t e = a;
        while (e < n && u[e] != '.') e++;
        if (!rt_idn_bidi_label_ok(u + a, e - a)) return false;
        a = e + 1;
    }
    return true;
}

/* Converts the domain in in[0..n) into out. mode is RT_IDN_TO_ASCII, RT_IDN_TO_UNICODE or
   RT_IDN_NAMEPREP. Returns 0 or the Win32 error. */
static uint32_t rt_idn_domain(int mode, uint32_t flags, const uint32_t *in, size_t n, RtIdnBuf *out) {
    RtIdnBuf m = {0}, lab = {0}, uni = {0}; /* uni: the Unicode labels, for the bidi rule */
    uint32_t err = 0;
    if (flags & RT_IDN_RAW) {
        rt_idn_push_n(&m, in, n);
    } else {
        for (size_t i = 0; i < n && !err; i++) if (!rt_idn_map_cp(in[i], flags, &m)) err = 123;
        if (!err) rt_idn_nfc(&m);
    }
    if (!err && m.n == 0) err = 123;
    for (size_t a = 0; !err && a <= m.n;) {
        size_t e = a;
        while (e < m.n && !rt_idn_is_dot(m.v[e])) e++;
        const uint32_t *v = m.v + a;
        size_t len = e - a, before = out->n;
        if (len == 0) {
            if (e < m.n || a == 0) err = 123; /* only the root label after a final dot may be empty */
            break;
        }
        lab.n = 0;
        /* xn-- labels are decoded and checked, except by nameprep and by a raw IdnToAscii. */
        bool ace = rt_idn_has_ace_prefix(v, len)
            && (mode == RT_IDN_TO_UNICODE || (mode == RT_IDN_TO_ASCII && !(flags & RT_IDN_RAW)));
        if (ace) {
            if (!rt_puny_decode(v + 4, len - 4, &lab)) err = 123;
            else if (!(flags & RT_IDN_RAW)) {
                /* A decoded label must be non-empty, non-ASCII, valid and already in NFC. */
                RtIdnBuf chk = {0};
                rt_idn_push_n(&chk, lab.v, lab.n);
                rt_idn_nfc(&chk);
                bool same = !chk.oom && chk.n == lab.n && (lab.n == 0 || memcmp(chk.v, lab.v, lab.n * sizeof(uint32_t)) == 0);
                rt_idn_free(&chk);
                if (!same || lab.n == 0 || rt_idn_ascii(lab.v, lab.n) || !rt_idn_valid_label(lab.v, lab.n, flags, true)) err = 123;
            }
            if (!err) {
                if (mode == RT_IDN_TO_ASCII) rt_idn_push_n(out, v, len);
                else rt_idn_push_n(out, lab.v, lab.n);
                rt_idn_push_n(&uni, lab.v, lab.n);
            }
        } else if (!(flags & RT_IDN_RAW) && !rt_idn_valid_label(v, len, flags, false)) {
            err = 123;
        } else if (mode == RT_IDN_TO_ASCII && !rt_idn_ascii(v, len)) {
            rt_idn_push(out, 'x'); rt_idn_push(out, 'n'); rt_idn_push(out, '-'); rt_idn_push(out, '-');
            if (!rt_puny_encode(v, len, out)) err = 123;
        } else {
            rt_idn_push_n(out, v, len);
        }
        if (!ace) rt_idn_push_n(&uni, v, len);
        if (!err && mode == RT_IDN_TO_ASCII && out->n - before > 63) err = 123;
        if (!err && e < m.n) { rt_idn_push(out, '.'); rt_idn_push(&uni, '.'); }
        a = e + 1;
    }
    if (!err && (m.oom || lab.oom || uni.oom || out->oom)) err = 8;
    if (!err && !(flags & RT_IDN_RAW) && !rt_idn_bidi_ok(uni.v, uni.n)) err = 123;
    rt_idn_free(&m);
    rt_idn_free(&lab);
    rt_idn_free(&uni);
    return err;
}

/* IdnToAscii / IdnToUnicode / IdnToNameprepUnicode over host pointers. */
static uint64_t rt_win_idn(int mode, uint32_t flags, const uint16_t *src, int32_t slen, uint16_t *dst, int32_t dlen) {
    if (flags & ~0xFu) { g_last_error = 1004; return 0; }
    if (!src || slen == 0 || slen < -1 || dlen < 0) { g_last_error = 87; return 0; }
    size_t n = 0;
    bool nul = false;
    if (slen < 0) { while (src[n]) n++; nul = true; }
    else { n = (size_t)slen; if (src[n - 1] == 0) { nul = true; n--; } }

    RtIdnBuf in = {0}, out = {0};
    uint32_t err = 0;
    for (size_t i = 0; i < n && !err; i++) {
        uint32_t c = src[i];
        if (c - 0xD800u < 0x400u && i + 1 < n && src[i + 1] - 0xDC00u < 0x400u) {
            c = 0x10000u + ((c - 0xD800u) << 10) + (src[i + 1] - 0xDC00u);
            i++;
        } else if (c - 0xD800u < 0x800u) {
            err = 1113; /* ERROR_NO_UNICODE_TRANSLATION: an unpaired surrogate */
            break;
        }
        /* NUL inside the string, controls, space and DEL always fail, STD3 rules or not. */
        if (c <= 0x20u || c == 0x7Fu) err = 123;
        if (mode == RT_IDN_TO_UNICODE && c >= 0x80u) err = 123;
        rt_idn_push(&in, c);
    }
    if (!err && in.n == 0) err = 123;
    if (!err && mode == RT_IDN_TO_UNICODE) {
        /* The DNS limits on the ASCII form: 63 characters a label, 255 in all (inferred). */
        size_t run = 0;
        for (size_t i = 0; i < in.n && !err; i++) { if (in.v[i] == '.') run = 0; else if (++run > 63) err = 123; }
        if (in.n > 255) err = 123;
    }
    size_t dom = 0;
    if (!err && (flags & RT_IDN_EMAIL)) {
        /* shortcut: the local part before the last '@' is passed through when it is ASCII and
           refused otherwise; the EAI algorithmic fallback for non-ASCII local parts is not done. */
        for (size_t i = 0; i < in.n; i++) if (in.v[i] == '@') dom = i + 1;
        if (mode == RT_IDN_TO_ASCII && !rt_idn_ascii(in.v, dom)) err = 123;
        rt_idn_push_n(&out, in.v, dom);
    }
    if (!err) err = rt_idn_domain(mode, flags, in.v + dom, in.n - dom, &out);
    size_t units = 0;
    for (size_t i = 0; i < out.n; i++) units += out.v[i] > 0xFFFFu ? 2 : 1;
    if (!err && mode == RT_IDN_TO_ASCII && units > 255) err = 123;
    uint64_t ret = 0;
    if (err) {
        g_last_error = err;
    } else {
        size_t total = units + (nul ? 1 : 0);
        if (total > INT32_MAX) {
            g_last_error = 123;
        } else if (dlen == 0) {
            ret = total;
        } else if (!dst || (size_t)dlen < total) {
            g_last_error = 122;
        } else {
            size_t w = 0;
            for (size_t i = 0; i < out.n; i++) {
                uint32_t c = out.v[i];
                if (c > 0xFFFFu) { c -= 0x10000u; dst[w++] = (uint16_t)(0xD800u + (c >> 10)); dst[w++] = (uint16_t)(0xDC00u + (c & 0x3FFu)); }
                else dst[w++] = (uint16_t)c;
            }
            if (nul) dst[w++] = 0;
            ret = w;
        }
    }
    rt_idn_free(&in);
    rt_idn_free(&out);
    return ret;
}
"#
);

/// Lowering bodies for the IDN calls: (flags, input, input length, output, output size).
pub fn api_body(sym: &str) -> Option<&'static str> {
    Some(match sym {
        "rt_api_idn_to_ascii" => {
            "c->rax = rt_win_idn(RT_IDN_TO_ASCII, (uint32_t)c->rcx, (const uint16_t*)(uintptr_t)c->rdx, (int32_t)(uint32_t)c->r8, (uint16_t*)(uintptr_t)c->r9, (int32_t)(uint32_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_idn_to_unicode" => {
            "c->rax = rt_win_idn(RT_IDN_TO_UNICODE, (uint32_t)c->rcx, (const uint16_t*)(uintptr_t)c->rdx, (int32_t)(uint32_t)c->r8, (uint16_t*)(uintptr_t)c->r9, (int32_t)(uint32_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_idn_to_nameprep_unicode" => {
            "c->rax = rt_win_idn(RT_IDN_NAMEPREP, (uint32_t)c->rcx, (const uint16_t*)(uintptr_t)c->rdx, (int32_t)(uint32_t)c->r8, (uint16_t*)(uintptr_t)c->r9, (int32_t)(uint32_t)rd64(c->rsp + 0x20));"
        }
        _ => return None,
    })
}
