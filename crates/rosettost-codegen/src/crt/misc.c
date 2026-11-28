
/* ---- helpers for individual lowerings ---- */
#ifdef RT_ARCH_X86
#define g_crt_nerr (g_x86_crt->nerr)
#define g_crt_huge (g_x86_crt->huge)

/* The x86 copies of the CRT's tables: _sys_errlist as guest pointers to arena strings, the
   _tzname pair, the _pctype pointers and the strings localeconv returns. */
static void rt_x86_crt_init_tables(void) {
    g_x86_crt->nerr = RT_CRT_NERR;
    if (!g_x86_crt->tzname_std[0]) snprintf(g_x86_crt->tzname_std, sizeof(g_x86_crt->tzname_std), "UTC");
    if (!g_x86_crt->tzname_dst[0]) snprintf(g_x86_crt->tzname_dst, sizeof(g_x86_crt->tzname_dst), "UTC");
    g_x86_crt->tzname[0] = rt_x86_va_of(g_x86_crt->tzname_std);
    g_x86_crt->tzname[1] = rt_x86_va_of(g_x86_crt->tzname_dst);
    g_x86_crt->pctype = rt_x86_va_of(g_crt_pctype);
    g_x86_crt->pwctype = rt_x86_va_of(g_crt_pwctype);
    uint32_t list = rt_x86_alloc(4u * RT_CRT_NERR, true);
    for (int i = 0; list && i < RT_CRT_NERR; i++) wr32_x86(list + 4u * (uint32_t)i, rt_x86_va_of(strdup(g_crt_errlist[i])));
    g_x86_crt->errlist = list;
}

/* localeconv: the x86 struct lconv (10 char*, 8 chars, 8 wchar_t*), per thread like msvcrt's,
   with its strings after it. */
static uint32_t rt_x86_crt_localeconv(void) {
    static _Thread_local uint32_t buf, cap;
    uint32_t va = rt_x86_tls_buf(&buf, &cap, 128u);
    uint32_t dot = va + 104u, empty = va + 106u, wdot = va + 108u, wempty = va + 112u;
    wr8_x86(dot, '.'); wr8_x86(dot + 1u, 0); wr8_x86(empty, 0);
    wr16_x86(wdot, '.'); wr16_x86(wdot + 2u, 0); wr16_x86(wempty, 0);
    for (uint32_t i = 0; i < 10; i++) wr32_x86(va + 4u * i, i == 0 ? dot : empty);
    memset(rt_x86_ptr(va + 40u, 8), 127, 8);
    for (uint32_t i = 0; i < 8; i++) wr32_x86(va + 48u + 4u * i, i == 0 ? wdot : wempty);
    return va;
}

/* msvcrt __dllonexit(fn, &begin, &end): the DLL's own table of 4-byte entries. */
static uint32_t rt_x86_crt_dllonexit(uint32_t fn, uint32_t pbegin, uint32_t pend) {
    if (!pbegin || !pend) return 0;
    pthread_mutex_lock(&g_crt_atexit_mu);
    uint32_t begin = rd32_x86(pbegin), end = rd32_x86(pend);
    uint32_t n = (begin && end >= begin) ? (end - begin) / 4u : 0;
    uint32_t nt = rt_x86_realloc(begin, 4u * (n + 1), false);
    if (!nt) { pthread_mutex_unlock(&g_crt_atexit_mu); return 0; }
    wr32_x86(nt + 4u * n, fn);
    wr32_x86(pbegin, nt);
    wr32_x86(pend, nt + 4u * (n + 1));
    pthread_mutex_unlock(&g_crt_atexit_mu);
    return fn;
}

/* UCRT _onexit_table_t {first, last, end} of 4-byte guest pointers. */
static uint32_t rt_x86_crt_onexit_init(uint32_t t) {
    if (!t) return (uint32_t)-1;
    wr32_x86(t, 0); wr32_x86(t + 4u, 0); wr32_x86(t + 8u, 0);
    return 0;
}
static uint32_t rt_x86_crt_onexit_push(uint32_t t, uint32_t fn) {
    if (!t) return (uint32_t)-1;
    pthread_mutex_lock(&g_crt_atexit_mu);
    uint32_t first = rd32_x86(t), last = rd32_x86(t + 4u), end = rd32_x86(t + 8u);
    if (last == end) {
        uint32_t n = first ? (last - first) / 4u : 0, cap = n ? n * 2u : 32u;
        uint32_t g = rt_x86_realloc(first, 4u * cap, false);
        if (!g) { pthread_mutex_unlock(&g_crt_atexit_mu); return (uint32_t)-1; }
        first = g; last = g + 4u * n; end = g + 4u * cap;
    }
    wr32_x86(last, fn);
    wr32_x86(t, first); wr32_x86(t + 4u, last + 4u); wr32_x86(t + 8u, end);
    pthread_mutex_unlock(&g_crt_atexit_mu);
    return 0;
}
static uint32_t rt_x86_crt_onexit_run(uint32_t t) {
    if (!t) return (uint32_t)-1;
    for (;;) {
        pthread_mutex_lock(&g_crt_atexit_mu);
        uint32_t first = rd32_x86(t), last = rd32_x86(t + 4u);
        if (!first || last <= first) { pthread_mutex_unlock(&g_crt_atexit_mu); break; }
        last -= 4u;
        uint32_t fn = rd32_x86(last);
        wr32_x86(t + 4u, last);
        pthread_mutex_unlock(&g_crt_atexit_mu);
        if (fn) rt_x86_guest_call(fn, 0, NULL);
    }
    pthread_mutex_lock(&g_crt_atexit_mu);
    rt_x86_free(rd32_x86(t));
    wr32_x86(t, 0); wr32_x86(t + 4u, 0); wr32_x86(t + 8u, 0);
    pthread_mutex_unlock(&g_crt_atexit_mu);
    return 0;
}
#else
static const int g_crt_nerr = RT_CRT_NERR;
static const double g_crt_huge = HUGE_VAL;
#endif

/* Windows math functions report domain errors as EDOM and pole/overflow errors as ERANGE. The
   host libm raises the matching FP exception flags, which the caller cleared before the call;
   the guest's earlier flags are put back afterwards. */
static void rt_crt_math_errno(int before) {
    int e = fetestexcept(FE_INVALID | FE_DIVBYZERO | FE_OVERFLOW);
    if (e & FE_INVALID) g_crt_errno = RT_WEDOM;
    else if (e & (FE_DIVBYZERO | FE_OVERFLOW)) g_crt_errno = RT_WERANGE;
    if (before) feraiseexcept(before);
}
/* lround/lrint return a 32-bit long; out-of-range values give LONG_MIN-style 0x80000000. */
static void rt_crt_math_long(CpuState *c, double r) {
    if (isnan(r) || r >= 2147483648.0 || r < -2147483648.0) { g_crt_errno = RT_WEDOM; RT_RETI(INT32_MIN); return; }
    RT_RETI((int32_t)r);
}
static void rt_crt_math_llong(CpuState *c, double r) {
    if (isnan(r) || r >= 9223372036854775808.0 || r < -9223372036854775808.0) { g_crt_errno = RT_WEDOM; RT_RET((uint64_t)INT64_MIN); return; }
    RT_RET((uint64_t)(int64_t)r);
}
/* UCRT fpclassify values: FP_INFINITE 1, FP_NAN 2, FP_NORMAL -1, FP_SUBNORMAL -2, FP_ZERO 0. */
static int rt_crt_dclass(double d) {
    switch (fpclassify(d)) {
    case FP_INFINITE: return 1;
    case FP_NAN: return 2;
    case FP_NORMAL: return -1;
    case FP_SUBNORMAL: return -2;
    default: return 0;
    }
}
/* _fpclass bits: SNAN 1, QNAN 2, NINF 4, NN 8, ND 0x10, NZ 0x20, PZ 0x40, PD 0x80, PN 0x100, PINF 0x200. */
static int rt_crt_fpclass(double d) {
    bool neg = signbit(d) != 0;
    switch (fpclassify(d)) {
    case FP_NAN: { uint64_t b; memcpy(&b, &d, 8); return (b & 0x0008000000000000ULL) ? 2 : 1; }
    case FP_INFINITE: return neg ? 4 : 0x200;
    case FP_NORMAL: return neg ? 8 : 0x100;
    case FP_SUBNORMAL: return neg ? 0x10 : 0x80;
    default: return neg ? 0x20 : 0x40;
    }
}

/* ASCII case-insensitive compare, as _stricmp does in the C locale. */
static int rt_crt_strnicmp(const char *a, const char *b, size_t n) {
    if (!a || !b) { rt_crt_fail(RT_WEINVAL); return INT32_MAX; }
    for (size_t i = 0; i < n; i++) {
        int x = rt_crt_tolower((unsigned char)a[i]), y = rt_crt_tolower((unsigned char)b[i]);
        if (x != y) return x - y;
        if (!x) return 0;
    }
    return 0;
}

static uint32_t rt_crt_wctype_mask(const char *name) {
    static const struct { const char *n; uint32_t m; } t[] = {
        { "alnum", 0x107 }, { "alpha", 0x103 }, { "blank", 0x40 }, { "cntrl", 0x20 }, { "digit", 0x4 },
        { "graph", 0x117 }, { "lower", 0x2 }, { "print", 0x157 }, { "punct", 0x10 }, { "space", 0x8 },
        { "upper", 0x1 }, { "xdigit", 0x80 },
    };
    if (!name) return 0;
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) if (strcmp(name, t[i].n) == 0) return t[i].m;
    return 0;
}

static const char *rt_crt_check_locale_name(const char *name) {
    if (strcmp(name, "C") == 0 || strcmp(name, "POSIX") == 0 || name[0] == 0 || rt_crt_is_utf8_name(name) ||
        strcasecmp(name, ".utf8") == 0 || strcasecmp(name, ".utf-8") == 0) return name;
    return NULL;
}

/* For mbsrtowcs/wcsrtombs: how much input produced `units` (`bytes`) of output. */
static size_t rt_crt_mb_prefix_bytes(const char *s, size_t units) {
    if (!rt_crt_mb_utf8()) return units;
    size_t i = 0, u = 0, len = strlen(s);
    while (i < len && u < units) {
        uint32_t cp;
        size_t r = rt_crt_utf8_decode((const unsigned char *)s + i, len - i, &cp);
        if (r == 0 || r == (size_t)-2) break;
        u += (cp >= 0x10000) ? 2 : 1;
        i += r;
    }
    return i;
}
static size_t rt_crt_wc_prefix_units(const uint16_t *s, size_t bytes) {
    if (!rt_crt_mb_utf8()) return bytes;
    size_t i = 0, b = 0;
    while (s[i] && b < bytes) {
        uint32_t cp = s[i];
        size_t step = 1;
        if (cp >= 0xD800 && cp <= 0xDBFF && s[i + 1] >= 0xDC00 && s[i + 1] <= 0xDFFF) { step = 2; cp = 0x10000; }
        b += (cp < 0x80) ? 1 : (cp < 0x800) ? 2 : (cp < 0x10000) ? 3 : 4;
        i += step;
    }
    return i;
}

/* _ecvt (fixed = false: `nd` significant digits) and _fcvt (fixed = true: `nd` digits after the
   point). The result holds only digits; *dec is the position of the decimal point. */
static char *rt_crt_cvt(double v, int nd, uint64_t decp, uint64_t signp, bool fixed, char *out, size_t cap) {
    if (!decp || !signp) { rt_crt_fail(RT_WEINVAL); return NULL; }
    int sign = signbit(v) ? 1 : 0;
    double a = fabs(v);
    char tmp[400];
    int dec = 0;
    if (!isfinite(a)) {
        snprintf(out, cap, "%s", isinf(a) ? "1#INF" : "1#QNAN");
        wr32(decp, 1); wr32(signp, (uint32_t)sign);
        return out;
    }
    if (nd > 340) nd = 340;
    if (!fixed) {
        if (nd < 1) nd = 1;
        snprintf(tmp, sizeof(tmp), "%.*e", nd - 1, a);
        char *e = strchr(tmp, 'e');
        int ex = e ? atoi(e + 1) : 0;
        size_t k = 0;
        for (char *p = tmp; p < e; p++) if (*p != '.') out[k++] = *p;
        out[k] = 0;
        dec = (a == 0.0) ? 0 : ex + 1;
    } else {
        if (nd < 0) nd = 0;
        snprintf(tmp, sizeof(tmp), "%.*f", nd, a);
        char *dot = strchr(tmp, '.');
        int int_len = dot ? (int)(dot - tmp) : (int)strlen(tmp);
        size_t k = 0;
        for (char *p = tmp; *p; p++) if (*p != '.') out[k++] = *p;
        out[k] = 0;
        /* drop leading zeros, moving the decimal point with them */
        size_t z = 0;
        while (out[z] == '0' && out[z + 1]) z++;
        if (z) { memmove(out, out + z, strlen(out + z) + 1); }
        dec = int_len - (int)z;
        if (a == 0.0) { dec = 0; }
    }
    wr32(decp, (uint32_t)dec);
    wr32(signp, (uint32_t)sign);
    return out;
}
/* _gcvt: like %g with `digits` significant digits; msvcrt keeps a trailing '.' ("1."). */
static int rt_crt_gcvt(double v, int digits, char *buf, size_t cap) {
    if (!buf || cap == 0) { rt_crt_fail(RT_WEINVAL); return RT_WEINVAL; }
    if (digits < 1) digits = 1;
    if (digits > 340) digits = 340;
    char tmp[400];
    snprintf(tmp, sizeof(tmp), "%.*g", digits, v);
    if (isfinite(v) && !strchr(tmp, '.') && !strchr(tmp, 'e')) strcat(tmp, ".");
    char *e = strchr(tmp, 'e');
    if (e && (e[1] == '+' || e[1] == '-') && strlen(e + 2) == 2) { memmove(e + 3, e + 2, 3); e[2] = '0'; }
    size_t n = strlen(tmp);
    if (n + 1 > cap) { buf[0] = 0; rt_crt_fail(RT_WERANGE); return RT_WERANGE; }
    memcpy(buf, tmp, n + 1);
    return 0;
}

/* _searchenv(file, var, out): the file in the current directory, else in each folder of the
   environment variable (separated by ';'). `out` gets a full Windows path or an empty string. */
static void rt_crt_searchenv(const char *file, const char *var, char *out) {
    if (!out) return;
    out[0] = 0;
    if (!file || !var) { rt_crt_fail(RT_WEINVAL); return; }
    char host[2048];
    struct stat st;
    if (rt_crt_map_path(file, host, sizeof(host)) && stat(host, &st) == 0) {
        rt_crt_fullpath(out, file, 260);
        return;
    }
    const char *list = rt_crt_getenv(var);
    if (!list) { rt_crt_fail(RT_WENOENT); return; }
    const char *p = list;
    while (*p) {
        const char *end = strchr(p, ';');
        size_t n = end ? (size_t)(end - p) : strlen(p);
        if (n > 0 && n < 1800) {
            char cand[2048];
            snprintf(cand, sizeof(cand), "%.*s%s%s", (int)n, p, (p[n - 1] == '\\' || p[n - 1] == '/') ? "" : "\\", file);
            if (rt_crt_map_path(cand, host, sizeof(host)) && stat(host, &st) == 0) { rt_crt_fullpath(out, cand, 260); return; }
        }
        if (!end) break;
        p = end + 1;
    }
    rt_crt_fail(RT_WENOENT);
}

/* _popen runs the command with /bin/sh, the host's command interpreter. */
static uint64_t rt_crt_popen(const char *cmd, const char *mode) {
    if (!cmd || !mode) { rt_crt_fail(RT_WEINVAL); return 0; }
    char m[3] = { 0 };
    for (const char *p = mode; *p; p++) if (*p == 'r' || *p == 'w') { m[0] = *p; break; }
    if (!m[0]) { rt_crt_fail(RT_WEINVAL); return 0; }
    int idx = rt_crt_reserve_stream();
    if (idx < 0) return 0;
    fflush(NULL);
    FILE *fp = popen(cmd, m);
    if (!fp) { rt_crt_fail_host(errno); rt_crt_release_stream(idx); return 0; }
    rt_crt_install_stream(idx, fp, m[0] == 'r' ? RT_IOREAD : RT_IOWRT);
    return rt_crt_stream_ptr(idx);
}
static int rt_crt_pclose(uint64_t g) {
    int i = rt_crt_stream_index(g);
    if (i < 0) { rt_crt_fail(RT_WEINVAL); return -1; }
    FILE *fp = g_crt_streams[i].fp;
    pthread_mutex_lock(&g_crt_streams_mu);
    g_crt_streams[i].in_use = false;
    g_crt_streams[i].fp = NULL;
    pthread_mutex_unlock(&g_crt_streams_mu);
    int st = pclose(fp);
    if (st == -1) { rt_crt_fail_host(errno); return -1; }
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/* _tempnam(dir, prefix): in %TMP% if set, else `dir`, else the host temp folder. */
static char *rt_crt_tempnam(const char *dir, const char *prefix) {
    char host[2048];
    const char *tmp = rt_crt_getenv("TMP");
    bool ok = false;
    struct stat st;
    if (tmp && *tmp && rt_crt_map_path(tmp, host, sizeof(host)) && stat(host, &st) == 0 && S_ISDIR(st.st_mode)) ok = true;
    if (!ok && dir && *dir && rt_crt_map_path(dir, host, sizeof(host)) && stat(host, &st) == 0 && S_ISDIR(st.st_mode)) ok = true;
    if (!ok) snprintf(host, sizeof(host), "%s", rt_crt_tmp_dir());
    rt_crt_strip_slash(host);
    char out[2048];
    if (!rt_crt_make_temp_name(host, prefix ? prefix : "", out, sizeof(out))) return NULL;
    return strdup(out);
}

/* Wide _splitpath/_makepath through the narrow forms (UTF-8), checking sizes in UTF-16 units. */
static int rt_crt_put_wpart(uint16_t *dst, size_t cap, const char *src) {
    if (!dst) return 0;
    size_t need = rt_utf8_to_utf16_n(src, -1, NULL, 0);
    if (need > cap) return RT_WERANGE;
    rt_utf8_to_utf16_n(src, -1, dst, need);
    return 0;
}
static int rt_crt_wsplitpath(const uint16_t *wpath, uint16_t *drive, size_t dcap, uint16_t *dir, size_t dircap,
                             uint16_t *fname, size_t fcap, uint16_t *ext, size_t ecap) {
    char *p = rt_crt_w2u(wpath);
    if (!p) { rt_crt_fail(RT_WEINVAL); return RT_WEINVAL; }
    size_t big = strlen(p) * 3 + 8;
    char *bd = (char *)malloc(big), *bdir = (char *)malloc(big), *bf = (char *)malloc(big), *be = (char *)malloc(big);
    int rc = RT_WENOMEM;
    if (bd && bdir && bf && be) {
        RtCrtSplitCaps caps = { big, big, big, big };
        rc = rt_crt_splitpath(p, bd, bdir, bf, be, caps);
        if (rc == 0) {
            rc = rt_crt_put_wpart(drive, dcap, bd);
            if (!rc) rc = rt_crt_put_wpart(dir, dircap, bdir);
            if (!rc) rc = rt_crt_put_wpart(fname, fcap, bf);
            if (!rc) rc = rt_crt_put_wpart(ext, ecap, be);
            if (rc) {
                if (drive && dcap) drive[0] = 0;
                if (dir && dircap) dir[0] = 0;
                if (fname && fcap) fname[0] = 0;
                if (ext && ecap) ext[0] = 0;
                rt_crt_fail(rc);
            }
        }
    }
    free(bd); free(bdir); free(bf); free(be); free(p);
    return rc;
}
static int rt_crt_wmakepath(uint16_t *out, size_t cap, const uint16_t *drive, const uint16_t *dir, const uint16_t *fname, const uint16_t *ext) {
    char *d = rt_crt_w2u(drive), *di = rt_crt_w2u(dir), *f = rt_crt_w2u(fname), *e = rt_crt_w2u(ext);
    char tmp[4096];
    int rc = rt_crt_makepath(tmp, sizeof(tmp), d, di, f, e);
    free(d); free(di); free(f); free(e);
    if (rc) { if (out && cap) out[0] = 0; return rc; }
    if (!out) { rt_crt_fail(RT_WEINVAL); return RT_WEINVAL; }
    rc = rt_crt_put_wpart(out, cap, tmp);
    if (rc) { if (cap) out[0] = 0; rt_crt_fail(rc); }
    return rc;
}

/* _CxxThrowException(object, ThrowInfo): name the thrown type, then stop. ThrowInfo holds image
   RVAs: { attributes, unwind, forward_compat, catchable_type_array }; the array's first entry
   is the thrown type's CatchableType, whose TypeDescriptor carries the decorated name at +16. */
static void rt_crt_cxx_throw(uint64_t obj, uint64_t info) {
    (void)obj;
    char name[256] = "unknown type";
#ifdef RT_ARCH_X86
    /* x86 ThrowInfo holds absolute guest addresses: CatchableTypeArray at +12, each
       CatchableType's TypeDescriptor at +4, and the decorated name at +8 in it. */
    uint32_t cta = info ? rd32(info + 12) : 0;
    uint32_t ct = (cta && rd32_x86(cta) > 0) ? rd32_x86(cta + 4) : 0;
    uint32_t td = ct ? rd32_x86(ct + 4) : 0;
    if (td) {
        const char *dec = (const char *)rt_x86_ptr(td + 8u, 1);
        char *n = rt_crt_undecorate_type(dec);
        if (n) { snprintf(name, sizeof(name), "%s", n); free(n); }
        /* Integral exception values (HRESULTs, error codes) are worth showing. */
        if (obj && (!strcmp(dec, ".H") || !strcmp(dec, ".I") || !strcmp(dec, ".J") || !strcmp(dec, ".K")))
            snprintf(name + strlen(name), sizeof(name) - strlen(name), " 0x%08x", rd32(obj));
    }
    uint64_t base = 0;
#else
    uint64_t base = info ? rt_find_module_by_address(info) : 0;
#endif
    if (base) {
        uint32_t cta = rd32(info + 12);
        if (cta) {
            uint64_t arr = base + cta;
            if (rd32(arr) > 0) {
                uint64_t ct = base + rd32(arr + 4);
                uint32_t td = rd32(ct + 4);
                if (td) {
                    char *n = rt_crt_undecorate_type((const char *)(uintptr_t)(base + td + 16));
                    if (n) { snprintf(name, sizeof(name), "%s", n); free(n); }
                }
            }
        }
    }
    fflush(stdout);
    fprintf(stderr, "[rosettost trap] the app threw a C++ exception (%s); C++ exceptions are not supported yet\n", name);
    rt_run_exit_hook();
    _exit(125);
}

/* The argument list of _spawnl / _execl and friends: NULL-terminated string pointers from
   variable argument `first` on, copied (wide ones as UTF-8); with envp_out, the environment
   array that follows the NULL, copied too. Free both with rt_crt_free_strv. */
static char **rt_crt_va_argv(CpuState *c, int first, bool wide, char ***envp_out) {
    RtVa v = { rt_crt_va_start(c, first), 0 };
    size_t n = 0, cap = 8;
    char **out = (char **)calloc(cap, sizeof(char *));
    for (;;) {
        uint64_t p = rt_va_ptr(&v, 0);
        if (!p || !out) break;
        if (n + 2 > cap) { cap *= 2; char **g = (char **)realloc(out, cap * sizeof(char *)); if (!g) break; out = g; }
        out[n++] = wide ? rt_crt_w2u((const uint16_t *)(uintptr_t)p) : strdup((const char *)(uintptr_t)p);
    }
    if (out) out[n] = NULL;
    if (envp_out) {
        uint64_t e = rt_va_ptr(&v, 0);
        size_t k = 0;
#ifdef RT_ARCH_X86
#define RT_ENV_AT(i) (uint64_t)(uintptr_t)rt_x86_host(rd32(e + 4u * (i)))
#else
#define RT_ENV_AT(i) rd64(e + 8u * (i))
#endif
        if (e) while (RT_ENV_AT(k)) k++;
        char **env = e ? (char **)calloc(k + 1, sizeof(char *)) : NULL;
        for (size_t i = 0; env && i < k; i++) {
            uint64_t s = RT_ENV_AT(i);
            env[i] = wide ? rt_crt_w2u((const uint16_t *)(uintptr_t)s) : strdup((const char *)(uintptr_t)s);
        }
#undef RT_ENV_AT
        *envp_out = env;
    }
    return out;
}
static void rt_crt_free_strv(char **v) {
    for (size_t i = 0; v && v[i]; i++) free(v[i]);
    free(v);
}
