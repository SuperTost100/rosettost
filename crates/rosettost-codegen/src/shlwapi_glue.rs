//! shlwapi.dll path and string helpers and the api-ms-win-core-path (PathCch*) calls. They work on
//! Windows path strings, so most need no host call; PathFileExists and PathIsDirectory map the
//! path with `rt_map_win_path` (C:\ is the Mac root) and stat it.

pub const GLUE_SHLWAPI_C: &str = r##"
/* --- shlwapi: code units --- */
/* The A and W forms share one implementation over code units: w picks UTF-16 (uint16_t) or ANSI
   bytes, so the A forms keep the caller's bytes and return pointers into them unchanged. */
extern char **environ;
#define RT_MAX_PATH 260u
#define RT_CU(s, i) (w ? (uint32_t)((const uint16_t*)(const void*)(s))[i] : (uint32_t)((const uint8_t*)(const void*)(s))[i])
#define RT_SETCU(s, i, v) do { if (w) ((uint16_t*)(void*)(s))[i] = (uint16_t)(v); else ((uint8_t*)(void*)(s))[i] = (uint8_t)(v); } while (0)
#define RT_AT(s, i) ((void*)((uint8_t*)(uintptr_t)(s) + (size_t)(i) * (w ? 2u : 1u)))
#define RT_NPOS ((size_t)-1)
#ifdef RT_HAVE_HEAP
/* LocalAlloc'd results (StrDup, PathAlloc*), so LocalFree releases them. */
#define RT_SHL_ALLOC(n) ((void*)(uintptr_t)rt_win_heap_alloc(8u, (n)))
#define RT_SHL_FREE(p) rt_win_heap_free(p)
/* CoTaskMemAlloc'd results (SHStrDup), so CoTaskMemFree releases them. */
#define RT_SHL_TASK_ALLOC(n) ((void*)(uintptr_t)rt_win_heap_alloc(0, (n)))
#else
#define RT_SHL_TASK_ALLOC(n) calloc(1, (n))
/* Without the heap glue the app imports no LocalFree, so plain calloc is enough. */
#define RT_SHL_ALLOC(n) calloc(1, (n))
#define RT_SHL_FREE(p) free(p)
#endif
#define RT_E_INVALIDARG 0x80070057u
#define RT_E_OUTOFMEMORY 0x8007000Eu
#define RT_E_INSUFFICIENT 0x8007007Au /* HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER) */
#define RT_E_RANGE 0x800700CEu        /* HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE) */
#define RT_E_POINTER 0x80004003u
#define RT_E_FAIL 0x80004005u
#define RT_E_NOTIMPL 0x80004001u
#define RT_PCC_MAX 0x8000u

static size_t rt_shl_len(const void *s, bool w) { size_t n = 0; if (s) while (RT_CU(s, n)) n++; return n; }
static void rt_shl_move(void *dst, size_t di, const void *src, size_t si, size_t n, bool w) {
    if (n) memmove(RT_AT(dst, di), RT_AT(src, si), n * (w ? 2u : 1u));
}
static uint64_t rt_shl_ptr(const void *s, size_t i, bool w) { return (!s || i == RT_NPOS) ? 0 : (uint64_t)(uintptr_t)RT_AT(s, i); }

/* Simple lower-casing. ANSI strings fold ASCII letters only, since their bytes may be UTF-8. */
static uint32_t rt_shl_lower(uint32_t c, bool w) {
    if (c >= 'A' && c <= 'Z') return c + 32u;
    if (!w) return c;
    if (c >= 0xC0u && c <= 0xDEu && c != 0xD7u) return c + 32u;
    if (c >= 0x100u && c < 0x180u && !(c & 1u)) return c + 1u;
    if (c >= 0x391u && c <= 0x3A9u && c != 0x3A2u) return c + 32u;
    if (c >= 0x410u && c <= 0x42Fu) return c + 32u;
    if (c >= 0x400u && c <= 0x40Fu) return c + 80u;
    return c;
}

/* Compares at most n code units: letters first without case, then lower case before upper case
   at the first case difference, as the en-US collation does.
   shortcut: Windows collates with CompareString, so punctuation and accented letters can sort
   differently; switch to a real collation when the locale glue gets one. NULL reads as "". */
static int rt_shl_cmp(const void *a, const void *b, size_t n, bool ci, bool w) {
    static const uint16_t empty = 0;
    if (!a) a = &empty;
    if (!b) b = &empty;
    int tie = 0;
    for (size_t i = 0; i < n; i++) {
        uint32_t x = RT_CU(a, i), y = RT_CU(b, i);
        uint32_t lx = rt_shl_lower(x, w), ly = rt_shl_lower(y, w);
        if (lx != ly) return lx < ly ? -1 : 1;
        if (!x) break;
        if (!ci && !tie && x != y) tie = x > y ? -1 : 1; /* 'a' (0x61) sorts before 'A' (0x41) */
    }
    return tie;
}

static size_t rt_shl_chr(const void *s, uint32_t ch, bool ci, bool w) {
    if (!s || !ch) return RT_NPOS;
    uint32_t want = ci ? rt_shl_lower(ch, w) : ch;
    for (size_t i = 0; RT_CU(s, i); i++) {
        uint32_t x = RT_CU(s, i);
        if ((ci ? rt_shl_lower(x, w) : x) == want) return i;
    }
    return RT_NPOS;
}

static size_t rt_shl_str(const void *s, const void *find, bool ci, bool w) {
    if (!s || !find || !RT_CU(find, 0)) return RT_NPOS;
    for (size_t i = 0; RT_CU(s, i); i++) {
        size_t j = 0;
        for (; RT_CU(find, j); j++) {
            uint32_t x = RT_CU(s, i + j), y = RT_CU(find, j);
            if (ci ? rt_shl_lower(x, w) != rt_shl_lower(y, w) : x != y) break;
        }
        if (!RT_CU(find, j)) return i;
    }
    return RT_NPOS;
}

/* Copies a string shorter than MAX_PATH. Longer ones fail rather than being cut short. */
static bool rt_shl_copy_max(void *dst, const void *src, bool w) {
    size_t n = rt_shl_len(src, w);
    if (n >= RT_MAX_PATH) return false;
    rt_shl_move(dst, 0, src, 0, n, w);
    RT_SETCU(dst, n, 0);
    return true;
}

/* --- shlwapi: path classification --- */
static bool rt_shl_is_unc(const void *p, bool w) {
    if (!p || RT_CU(p, 0) != '\\' || RT_CU(p, 1) != '\\') return false;
    if (RT_CU(p, 2) != '?') return true;
    /* \\?\UNC\server is UNC, \\?\C:\ is not. */
    return RT_CU(p, 3) == '\\' && rt_shl_lower(RT_CU(p, 4), false) == 'u' && rt_shl_lower(RT_CU(p, 5), false) == 'n' && rt_shl_lower(RT_CU(p, 6), false) == 'c' && RT_CU(p, 7) == '\\';
}

/* "\\server\share" with nothing after the share. */
static bool rt_shl_is_unc_server_share(const void *p, bool w) {
    if (!p || RT_CU(p, 0) != '\\' || RT_CU(p, 1) != '\\') return false;
    bool seen = false;
    for (size_t i = 2; RT_CU(p, i); i++) if (RT_CU(p, i) == '\\') { if (seen) return false; seen = true; }
    return seen;
}

/* "\", "X:\", "\\server" and "\\server\share" are roots. */
static bool rt_shl_is_root(const void *p, bool w) {
    if (!p || !RT_CU(p, 0)) return false;
    if (RT_CU(p, 0) == '\\') {
        if (!RT_CU(p, 1)) return true;
        if (RT_CU(p, 1) != '\\') return false;
        bool seen = false;
        for (size_t i = 2; RT_CU(p, i); i++) if (RT_CU(p, i) == '\\') { if (seen) return false; seen = true; }
        return true;
    }
    return RT_CU(p, 1) == ':' && RT_CU(p, 2) == '\\' && RT_CU(p, 3) == 0;
}

static bool rt_shl_is_relative(const void *p, bool w) {
    if (!p || !RT_CU(p, 0)) return true;
    return !(RT_CU(p, 0) == '\\' || RT_CU(p, 1) == ':');
}

static int rt_shl_drive_number(const void *p, bool w) {
    if (!p) return -1;
    size_t o = (RT_CU(p, 0) == '\\' && RT_CU(p, 1) == '\\' && RT_CU(p, 2) == '?' && RT_CU(p, 3) == '\\') ? 4 : 0;
    uint32_t d = RT_CU(p, o);
    if (!d || RT_CU(p, o + 1) != ':') return -1;
    d = rt_shl_lower(d, false);
    return (d >= 'a' && d <= 'z') ? (int)(d - 'a') : -1;
}

/* The last "." of the last component, or the terminator. A space or "\" ends a candidate. */
static size_t rt_shl_find_ext(const void *p, bool w) {
    size_t i = 0, dot = RT_NPOS;
    for (; RT_CU(p, i); i++) {
        uint32_t ch = RT_CU(p, i);
        if (ch == '\\' || ch == ' ') dot = RT_NPOS;
        else if (ch == '.') dot = i;
    }
    return dot == RT_NPOS ? i : dot;
}

/* The character after the last separator that is followed by more name. */
static size_t rt_shl_find_file(const void *p, bool w) {
    size_t last = 0;
    for (size_t i = 0; RT_CU(p, i); i++) {
        uint32_t ch = RT_CU(p, i), nx = RT_CU(p, i + 1);
        if ((ch == '\\' || ch == '/' || ch == ':') && nx && nx != '\\' && nx != '/') last = i + 1;
    }
    return last;
}

static size_t rt_shl_next_component(const void *p, size_t i, bool w) {
    size_t j = i;
    while (RT_CU(p, j) && RT_CU(p, j) != '\\') j++;
    if (!RT_CU(p, j)) return j;
    if (RT_CU(p, j + 1) == '\\') j++;
    return j + 1;
}

/* "\\server\share\" or "X:\": the first character after the root, or RT_NPOS. */
static size_t rt_shl_skip_root(const void *p, bool w) {
    if (!p || !RT_CU(p, 0)) return RT_NPOS;
    if (RT_CU(p, 0) == '\\' && RT_CU(p, 1) == '\\') {
        size_t i = 2;
        while (RT_CU(p, i) && RT_CU(p, i) != '\\') i++;
        if (!RT_CU(p, i)) return RT_NPOS;
        i++;
        while (RT_CU(p, i) && RT_CU(p, i) != '\\') i++;
        return RT_CU(p, i) ? i + 1 : RT_NPOS;
    }
    if (RT_CU(p, 1) == ':' && RT_CU(p, 2) == '\\') return 3;
    return RT_NPOS;
}

/* --- shlwapi: path editing --- */
static bool rt_shl_remove_file_spec(void *p, bool w) {
    if (!p) return false;
    size_t i = 0, spec = 0;
    if (RT_CU(p, i) == '\\') spec = ++i;
    if (RT_CU(p, i) == '\\') spec = ++i; /* skip the UNC "\\" */
    while (RT_CU(p, i)) {
        uint32_t ch = RT_CU(p, i);
        if (ch == '\\') spec = i;
        else if (ch == ':') { spec = ++i; if (RT_CU(p, i) == '\\') spec++; } /* keep "X:\" */
        if (!RT_CU(p, i)) break;
        i++;
    }
    if (!RT_CU(p, spec)) return false;
    RT_SETCU(p, spec, 0);
    return true;
}

static bool rt_shl_strip_to_root(void *p, bool w) {
    if (!p) return false;
    while (!rt_shl_is_root(p, w)) if (!rt_shl_remove_file_spec(p, w)) return false;
    return true;
}

static void rt_shl_strip_path(void *p, bool w) {
    if (!p) return;
    size_t f = rt_shl_find_file(p, w);
    if (f) rt_shl_move(p, 0, p, f, rt_shl_len(RT_AT(p, f), w) + 1, w);
}

static bool rt_shl_rename_ext(void *p, const void *ext, bool w) {
    if (!p || !ext) return false;
    size_t e = rt_shl_find_ext(p, w), n = rt_shl_len(ext, w);
    if (e + n >= RT_MAX_PATH) return false;
    rt_shl_move(p, e, ext, 0, n + 1, w);
    return true;
}

/* Pointer to the new terminator, or NULL when the result would not fit in MAX_PATH. */
static uint64_t rt_shl_add_backslash(void *p, bool w) {
    size_t n;
    if (!p || (n = rt_shl_len(p, w)) >= RT_MAX_PATH) return 0;
    if (n && RT_CU(p, n - 1) != '\\') {
        if (n + 1 >= RT_MAX_PATH) return 0;
        RT_SETCU(p, n, '\\');
        RT_SETCU(p, n + 1, 0);
        n++;
    }
    return rt_shl_ptr(p, n, w);
}

/* Pointer to the removed backslash (now the terminator) or to the last character. */
static uint64_t rt_shl_remove_backslash(void *p, bool w) {
    if (!p) return 0;
    size_t n = rt_shl_len(p, w), last = n ? n - 1 : 0;
    if (!rt_shl_is_root(p, w) && RT_CU(p, last) == '\\') RT_SETCU(p, last, 0);
    return rt_shl_ptr(p, last, w);
}

/* PathCanonicalize: drops ".\" and resolves "..\" the way shlwapi does (".." never removes a
   UNC server or climbs above "X:\"), and gives a naked "X:" its backslash. */
static bool rt_shl_canonicalize(void *dest, const void *path, bool w) {
    if (dest) RT_SETCU(dest, 0, 0);
    if (!dest || !path) { g_last_error = 87; return false; }
    size_t plen = rt_shl_len(path, w);
    if (!plen) { RT_SETCU(dest, 0, '\\'); RT_SETCU(dest, 1, 0); return true; }
    void *buf = malloc((plen + 2) * (w ? 2u : 1u));
    if (!buf) { g_last_error = 8; return false; }
    size_t s = 0, d = 0;
    if (RT_CU(path, 0) == '\\') {
        RT_SETCU(buf, d++, RT_CU(path, s++));
    } else if (RT_CU(path, 1) == ':') {
        RT_SETCU(buf, d++, RT_CU(path, s++));
        RT_SETCU(buf, d++, RT_CU(path, s++));
        if (RT_CU(path, s) == '\\') RT_SETCU(buf, d++, RT_CU(path, s++));
    }
    while (RT_CU(path, s)) {
        uint32_t ch = RT_CU(path, s), n1 = RT_CU(path, s + 1);
        if (ch == '.' && n1 == '\\' && (s == 0 || RT_CU(path, s - 1) == '\\' || RT_CU(path, s - 1) == ':')) {
            s += 2; /* ".\" */
        } else if (ch == '.' && n1 == '.' && (d == 0 || RT_CU(buf, d - 1) == '\\')) {
            if (d != 0) {
                RT_SETCU(buf, d, 0);
                if (d > 1 && RT_CU(buf, d - 1) == '\\' && (RT_CU(buf, d - 2) != '\\' || d > 2)) {
                    if (RT_CU(buf, d - 2) == ':' && (d > 3 || (d == 3 && RT_CU(buf, 0) == ':'))) {
                        d -= 2;
                        while (d > 0 && RT_CU(buf, d) != '\\') d--;
                        if (RT_CU(buf, d) == '\\') d++; else d = 0;
                    } else if (RT_CU(buf, d - 2) != ':' && !rt_shl_is_unc_server_share(buf, w)) {
                        d -= 2;
                    }
                }
                while (d > 0 && RT_CU(buf, d) != '\\') d--;
                if (d == 0) {
                    RT_SETCU(buf, d++, '\\');
                    if (RT_CU(path, s + 2)) s++; /* the separator after ".." */
                }
            }
            s += 2;
        } else {
            RT_SETCU(buf, d++, ch);
            s++;
        }
    }
    if (d == 2 && RT_CU(buf, 1) == ':') RT_SETCU(buf, d++, '\\');
    RT_SETCU(buf, d, 0);
    if (d >= RT_MAX_PATH) { free(buf); g_last_error = 206; return false; }
    rt_shl_move(dest, 0, buf, 0, d + 1, w);
    free(buf);
    return true;
}

/* PathCombine: an absolute file wins, "\file" keeps only the directory's root, and the result is
   canonicalized. Results of MAX_PATH or more fail with an empty destination. */
static uint64_t rt_shl_combine(void *dest, const void *dir, const void *file, bool w) {
    uint16_t tmp[RT_MAX_PATH + 2];
    if (!dest) return 0;
    if (!dir && !file) { RT_SETCU(dest, 0, 0); return 0; }
    bool both = false, strip = false;
    if ((!file || !RT_CU(file, 0)) && dir) {
        if (!rt_shl_copy_max(tmp, dir, w)) goto fail;
    } else if (!dir || !RT_CU(dir, 0) || !rt_shl_is_relative(file, w)) {
        if (!dir || !RT_CU(dir, 0) || RT_CU(file, 0) != '\\' || rt_shl_is_unc(file, w)) {
            if (!rt_shl_copy_max(tmp, file, w)) goto fail;
        } else {
            both = strip = true;
        }
    } else {
        both = true;
    }
    if (both) {
        size_t fi = 0;
        if (!rt_shl_copy_max(tmp, dir, w)) goto fail;
        if (strip) { rt_shl_strip_to_root(tmp, w); fi = 1; }
        if (!rt_shl_add_backslash(tmp, w)) goto fail;
        size_t tl = rt_shl_len(tmp, w), fl = rt_shl_len(RT_AT(file, fi), w);
        if (tl + fl >= RT_MAX_PATH) goto fail;
        rt_shl_move(tmp, tl, file, fi, fl + 1, w);
    }
    if (!rt_shl_canonicalize(dest, tmp, w)) goto fail;
    return (uint64_t)(uintptr_t)dest;
fail:
    RT_SETCU(dest, 0, 0);
    return 0;
}

static bool rt_shl_append(void *p, const void *more, bool w) {
    if (!p || !more) return false;
    size_t i = 0;
    if (!rt_shl_is_unc(more, w)) while (RT_CU(more, i) == '\\') i++;
    return rt_shl_combine(p, p, RT_AT(more, i), w) != 0;
}

/* Length of the common leading path of a and b, in whole components ("C:" counts as "C:\"). */
static int rt_shl_common_prefix(const void *a, const void *b, void *out, bool w) {
    if (out) RT_SETCU(out, 0, 0);
    if (!a || !b) return 0;
    size_t i = 0, len = 0;
    if (rt_shl_is_unc(a, w)) {
        if (!rt_shl_is_unc(b, w)) return 0;
        i = 2;
    } else if (rt_shl_is_unc(b, w)) {
        return 0;
    }
    for (;; i++) {
        uint32_t x = RT_CU(a, i), y = RT_CU(b, i);
        if ((!x || x == '\\') && (!y || y == '\\')) len = i;
        if (!x || rt_shl_lower(x, w) != rt_shl_lower(y, w)) break;
    }
    if (len == 2) len++; /* as Windows does: "C:" becomes "C:\" */
    if (len && out) { rt_shl_move(out, 0, a, 0, len, w); RT_SETCU(out, len, 0); }
    return (int)len;
}

static bool rt_shl_quote_spaces(void *p, bool w) {
    if (!p || rt_shl_chr(p, ' ', false, w) == RT_NPOS) return false;
    size_t n = rt_shl_len(p, w) + 1;
    if (n + 2 >= RT_MAX_PATH) return false;
    rt_shl_move(p, 1, p, 0, n, w);
    RT_SETCU(p, 0, '"');
    RT_SETCU(p, n, '"');
    RT_SETCU(p, n + 1, 0);
    return true;
}

static bool rt_shl_unquote_spaces(void *p, bool w) {
    if (!p || RT_CU(p, 0) != '"') return false;
    size_t n = rt_shl_len(p, w);
    if (n < 2 || RT_CU(p, n - 1) != '"') return false;
    rt_shl_move(p, 0, p, 1, n - 2, w);
    RT_SETCU(p, n - 2, 0);
    return true;
}

/* One ";"-separated pattern: "*" and "?" with case-insensitive letters, over the whole path. */
static bool rt_shl_match_one(const void *name, size_t ni, const void *mask, size_t mi, bool w) {
    while (RT_CU(name, ni) && RT_CU(mask, mi) && RT_CU(mask, mi) != ';') {
        if (RT_CU(mask, mi) == '*') {
            do {
                if (rt_shl_match_one(name, ni, mask, mi + 1, w)) return true;
            } while (RT_CU(name, ni++));
            return false;
        }
        uint32_t m = RT_CU(mask, mi);
        if (m != '?' && rt_shl_lower(m, w) != rt_shl_lower(RT_CU(name, ni), w)) return false;
        ni++;
        mi++;
    }
    if (!RT_CU(name, ni)) {
        while (RT_CU(mask, mi) == '*') mi++;
        if (!RT_CU(mask, mi) || RT_CU(mask, mi) == ';') return true;
    }
    return false;
}

static bool rt_shl_match_spec(const void *path, const void *mask, bool w) {
    if (!path || !mask) return false;
    if (RT_CU(mask, 0) == '*' && RT_CU(mask, 1) == '.' && RT_CU(mask, 2) == '*' && !RT_CU(mask, 3)) return true;
    size_t mi = 0;
    while (RT_CU(mask, mi)) {
        while (RT_CU(mask, mi) == ' ') mi++;
        if (rt_shl_match_one(path, 0, mask, mi, w)) return true;
        while (RT_CU(mask, mi) && RT_CU(mask, mi) != ';') mi++;
        if (RT_CU(mask, mi) == ';') mi++;
    }
    return false;
}

/* --- shlwapi: W-only path helpers --- */
/* PathRelativePathTo: "..\" for each level from the common root up to `from`, then the rest of
   `to` (with its file name when `to` is a file). */
static bool rt_shl_relative_path_to(uint16_t *out, const uint16_t *from, uint32_t attr_from, const uint16_t *to, uint32_t attr_to) {
    const bool w = true;
    uint16_t f[RT_MAX_PATH], t[RT_MAX_PATH];
    if (!out || !from || !to) return false;
    out[0] = 0;
    if (!rt_shl_copy_max(f, from, w) || !rt_shl_copy_max(t, to, w)) return false;
    if (!(attr_from & 0x10u)) rt_shl_remove_file_spec(f, w);
    if (!(attr_to & 0x10u)) rt_shl_remove_file_spec(t, w);
    int common = rt_shl_common_prefix(f, t, NULL, w);
    if (common <= 0) return false;
    size_t fi = (size_t)common, o = 0;
    if (!f[fi]) { out[0] = '.'; out[1] = 0; o = 1; }
    if (f[fi] == '\\') fi++;
    while (f[fi]) {
        fi = rt_shl_next_component(f, fi, w);
        size_t add = f[fi] ? 3 : 2;
        if (o + add >= RT_MAX_PATH) { out[0] = 0; return false; }
        out[o++] = '.'; out[o++] = '.';
        if (add == 3) out[o++] = '\\';
        out[o] = 0;
    }
    size_t ti = (size_t)common, tl = rt_shl_len(to, w);
    if (ti <= tl && to[ti] && to[ti - 1]) {
        if (to[ti] != '\\') ti--;
        if (o + (tl - ti) >= RT_MAX_PATH) { out[0] = 0; return false; }
        memcpy(out + o, to + ti, (tl - ti + 1) * 2);
    }
    return true;
}

/* PathCompactPathEx: fits a path into cch characters (terminator included) with "...". */
static bool rt_shl_compact_path(uint16_t *dst, const uint16_t *path, uint32_t cch) {
    static const uint16_t dots[4] = { '.', '.', '.', 0 };
    if (!path || !dst) return false;
    dst[0] = 0;
    if (cch < 2) return true;
    size_t len = rt_shl_len(path, true) + 1; /* with the terminator */
    if (len <= cch) { memcpy(dst, path, len * 2); return true; }
    const uint16_t *file = path + rt_shl_find_file(path, true);
    size_t file_len = (size_t)(path + len - file);
    if (file_len == len) {
        /* No folder: cut the name and end it with "...". */
        if (cch <= 4) { size_t i = 0; while (i + 1 < cch) dst[i++] = '.'; dst[i] = 0; return true; }
        cch -= 4;
        memcpy(dst, file, cch * 2);
        memcpy(dst + cch, dots, 8);
        return true;
    }
    file--; /* start the name with its separator */
    file_len++;
    if (file_len + 3 > cch) {
        /* Even the name does not fit: "...\na...". */
        if (cch <= 4) { size_t i = 0; while (i + 1 < cch) dst[i++] = '.'; dst[i] = 0; return true; }
        memcpy(dst, dots, 6);
        size_t o = 3;
        cch -= 4;
        dst[o++] = *file++;
        if (cch <= 4) { while (cch-- > 1) dst[o++] = '.'; dst[o] = 0; return true; }
        cch -= 4;
        memcpy(dst + o, file, cch * 2);
        memcpy(dst + o + cch, dots, 8);
        return true;
    }
    size_t keep = cch - file_len - 3;
    memcpy(dst, path, keep * 2);
    memcpy(dst + keep, dots, 6);
    memcpy(dst + keep + 3, file, file_len * 2);
    return true;
}

static const char *rt_shl_getenv_ci(const char *name) {
    const char *v = getenv(name);
    if (v || !environ) return v;
    size_t n = strlen(name);
    for (char **e = environ; *e; e++) if (strncasecmp(*e, name, n) == 0 && (*e)[n] == '=') return *e + n + 1;
    return NULL;
}

/* PathUnExpandEnvStrings: replaces the longest leading folder that one of the shell's variables
   names. Host-style values ("/Users/you") are compared in their C:\ form. FALSE when none
   matches or the buffer is too small. */
static bool rt_shl_unexpand_env(const uint16_t *path, uint16_t *buf, uint32_t cap) {
    static const char *const vars[] = { "ALLUSERSPROFILE", "APPDATA", "ProgramFiles", "SystemRoot", "SystemDrive", "USERPROFILE" };
    if (!path || !buf) { g_last_error = 87; return false; }
    char p8[2048], win[2048];
    if (!rt_utf16_to_utf8(path, p8, sizeof(p8))) return false;
    size_t best = 0;
    int pick = -1;
    for (int i = 0; i < (int)(sizeof(vars) / sizeof(vars[0])); i++) {
        const char *v = rt_shl_getenv_ci(vars[i]);
        if (!v || !*v) continue;
        if (v[0] == '/') { if (!rt_host_to_win_path(v, win, sizeof(win))) continue; }
        else snprintf(win, sizeof(win), "%s", v);
        size_t n = strlen(win);
        while (n > 3 && win[n - 1] == '\\') n--;
        if (n > best && strncasecmp(p8, win, n) == 0 && (p8[n] == 0 || p8[n] == '\\' || win[n - 1] == '\\')) { best = n; pick = i; }
    }
    if (pick < 0) return false;
    char out[2100];
    snprintf(out, sizeof(out), "%%%s%%%s", vars[pick], p8 + best);
    size_t need = rt_utf8_to_utf16_n(out, -1, NULL, 0);
    if (need > cap) return false;
    rt_utf8_to_utf16_n(out, -1, buf, cap);
    return true;
}

/* --- URLs --- */
static int rt_shl_hex(uint32_t c) {
    if (c >= '0' && c <= '9') return (int)(c - '0');
    c |= 0x20u;
    return (c >= 'a' && c <= 'f') ? (int)(c - 'a' + 10) : -1;
}
static int rt_shl_pct(const uint16_t *s, size_t i) {
    if (s[i] != '%') return -1;
    int h = rt_shl_hex(s[i + 1]);
    if (h < 0) return -1;
    int l = rt_shl_hex(s[i + 2]);
    return l < 0 ? -1 : h * 16 + l;
}
static bool rt_shl_ieq_lit(const uint16_t *s, const char *lit) {
    for (size_t i = 0; lit[i]; i++) if (rt_shl_lower(s[i], false) != rt_shl_lower((uint8_t)lit[i], false)) return false;
    return true;
}
static size_t rt_shl_put_unit(uint16_t *out, size_t o, uint32_t cp) {
    if (cp > 0xFFFFu) { cp -= 0x10000u; out[o++] = (uint16_t)(0xD800u + (cp >> 10)); out[o++] = (uint16_t)(0xDC00u + (cp & 0x3FFu)); }
    else out[o++] = (uint16_t)cp;
    return o;
}

/* Decodes %XX escapes into out (which holds at least the input's length). utf8 joins the bytes
   of a UTF-8 sequence into one character; otherwise each %XX is one character. stop_extra
   leaves everything from the first "#" or "?" as written. */
static size_t rt_shl_unescape(const uint16_t *s, uint16_t *out, bool utf8, bool stop_extra) {
    size_t o = 0;
    bool stop = false;
    for (size_t i = 0; s[i];) {
        if (stop_extra && (s[i] == '#' || s[i] == '?')) stop = true;
        int b = stop ? -1 : rt_shl_pct(s, i);
        if (b < 0) { out[o++] = s[i++]; continue; }
        uint32_t cp = (uint32_t)b;
        size_t used = 3;
        if (utf8 && b >= 0xC2 && b <= 0xF4) {
            int need = b >= 0xF0 ? 3 : b >= 0xE0 ? 2 : 1, k = 0;
            uint32_t v = (uint32_t)b & (b >= 0xF0 ? 0x07u : b >= 0xE0 ? 0x0Fu : 0x1Fu);
            for (; k < need; k++) {
                int cb = rt_shl_pct(s, i + 3 + 3 * (size_t)k);
                if (cb < 0 || (cb & 0xC0) != 0x80) break;
                v = (v << 6) | ((uint32_t)cb & 0x3Fu);
            }
            uint32_t min = need == 3 ? 0x10000u : need == 2 ? 0x800u : 0x80u;
            if (k == need && v >= min && v <= 0x10FFFFu && !(v >= 0xD800u && v <= 0xDFFFu)) { cp = v; used = 3 + 3 * (size_t)need; }
        }
        i += used;
        o = rt_shl_put_unit(out, o, cp);
    }
    out[o] = 0;
    return o;
}

static uint32_t rt_shl_url_unescape(uint16_t *url, uint16_t *out, uint32_t *pcch, uint32_t flags) {
    bool inplace = (flags & 0x00100000u) != 0;
    if (!url || (!inplace && (!out || !pcch))) return RT_E_INVALIDARG;
    size_t n = rt_shl_len(url, true);
    uint16_t *tmp = (uint16_t*)malloc((n + 1) * 2);
    if (!tmp) return RT_E_OUTOFMEMORY;
    size_t len = rt_shl_unescape(url, tmp, (flags & 0x00040000u) != 0, (flags & 0x02000000u) != 0);
    uint32_t hr = 0;
    if (inplace) memcpy(url, tmp, (len + 1) * 2);
    else if (len < *pcch) { memcpy(out, tmp, (len + 1) * 2); *pcch = (uint32_t)len; }
    else { *pcch = (uint32_t)(len + 1); hr = RT_E_POINTER; }
    free(tmp);
    return hr;
}

static bool rt_shl_url_unsafe(uint32_t ch, uint32_t flags, bool slash, bool question, bool hash) {
    if (flags & 0x04000000u) return ch == ' ';           /* URL_ESCAPE_SPACES_ONLY */
    if ((flags & 0x1000u) && ch == '%') return true;      /* URL_ESCAPE_PERCENT */
    if ((flags & 0x40000u) && ch >= 0x80u) return true;   /* URL_ESCAPE_AS_UTF8 */
    if (ch <= 31u || (ch >= 127u && ch <= 255u)) return true;
    switch (ch) {
    case ' ': case '<': case '>': case '"': case '{': case '}': case '|': case '\\':
    case '^': case ']': case '[': case '`': case '&':
        return true;
    case '/': return slash;
    case '?': return question;
    case '#': return hash;
    default: return false;
    }
}

/* UrlEscape: %XX for unsafe characters. file: URLs get forward slashes and "///"; http(s) URLs
   get forward slashes. URL_ESCAPE_SEGMENT_ONLY also escapes "/", "?" and "#", and
   URL_DONT_ESCAPE_EXTRA_INFO leaves the query and fragment alone. */
static uint32_t rt_shl_url_escape(const uint16_t *url, uint16_t *out, uint32_t *pcch, uint32_t flags) {
    static const char hexd[] = "0123456789ABCDEF";
    if (!url || !out || !pcch || !*pcch) return RT_E_INVALIDARG;
    bool seg = (flags & 0x2000u) != 0;
    bool esc_slash = seg, esc_q = seg, esc_hash = seg, stop_hash = false, stop_q = false, bash = false, collapse = false;
    size_t scheme = 0;
    if (!seg) {
        if (flags & 0x02000000u) stop_hash = stop_q = true;
        size_t k = 0;
        while (url[k] && (rt_shl_lower(url[k], false) - 'a' < 26u || (url[k] >= '0' && url[k] <= '9') || url[k] == '+' || url[k] == '-' || url[k] == '.')) k++;
        if (k >= 2 && url[k] == ':' && rt_shl_lower(url[0], false) - 'a' < 26u) {
            scheme = k;
            if (k == 4 && rt_shl_ieq_lit(url, "file")) { bash = collapse = esc_hash = true; stop_hash = false; }
            else if ((k == 4 && rt_shl_ieq_lit(url, "http")) || (k == 5 && rt_shl_ieq_lit(url, "https"))) bash = true;
        }
    }
    size_t n = rt_shl_len(url, true);
    uint16_t *tmp = (uint16_t*)malloc((n * 9 + 4) * 2);
    if (!tmp) return RT_E_OUTOFMEMORY;
    size_t o = 0;
    bool stop = false;
    for (size_t i = 0; url[i];) {
        if (collapse && i == scheme + 1) {
            size_t sl = 0;
            while (url[i] == '/' || url[i] == '\\') { sl++; i++; }
            if (sl == 2 && rt_shl_ieq_lit(url + i, "localhost") && (url[i + 9] == '/' || url[i + 9] == '\\')) { i += 10; sl = 3; }
            size_t put = (sl == 1 || sl == 3) ? 3 : sl == 0 ? 0 : 2;
            for (size_t k = 0; k < put; k++) tmp[o++] = '/';
            if (sl) continue;
        }
        uint32_t ch = url[i];
        size_t used = 1;
        if (ch == '#' && stop_hash) stop = true;
        if (ch == '?' && stop_q) stop = true;
        if (ch == '\\' && bash && !stop) ch = '/';
        if (!stop && rt_shl_url_unsafe(ch, flags, esc_slash, esc_q, esc_hash)) {
            uint8_t bytes[4];
            size_t nb = 0;
            if ((flags & 0x40000u) && ch >= 0x80u) {
                uint32_t cp = ch;
                if (cp >= 0xD800u && cp <= 0xDBFFu && url[i + 1] >= 0xDC00u && url[i + 1] <= 0xDFFFu) { cp = 0x10000u + ((cp - 0xD800u) << 10) + (url[i + 1] - 0xDC00u); used = 2; }
                else if (cp >= 0xD800u && cp <= 0xDFFFu) cp = 0xFFFDu;
                if (cp < 0x800u) { bytes[0] = (uint8_t)(0xC0u | (cp >> 6)); bytes[1] = (uint8_t)(0x80u | (cp & 0x3Fu)); nb = 2; }
                else if (cp < 0x10000u) { bytes[0] = (uint8_t)(0xE0u | (cp >> 12)); bytes[1] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu)); bytes[2] = (uint8_t)(0x80u | (cp & 0x3Fu)); nb = 3; }
                else { bytes[0] = (uint8_t)(0xF0u | (cp >> 18)); bytes[1] = (uint8_t)(0x80u | ((cp >> 12) & 0x3Fu)); bytes[2] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu)); bytes[3] = (uint8_t)(0x80u | (cp & 0x3Fu)); nb = 4; }
            } else {
                bytes[0] = (uint8_t)ch;
                nb = 1;
            }
            for (size_t k = 0; k < nb; k++) { tmp[o++] = '%'; tmp[o++] = (uint16_t)hexd[bytes[k] >> 4]; tmp[o++] = (uint16_t)hexd[bytes[k] & 0xFu]; }
        } else {
            tmp[o++] = (uint16_t)ch;
        }
        i += used;
    }
    tmp[o] = 0;
    uint32_t hr = 0;
    if (o < *pcch) { memcpy(out, tmp, (o + 1) * 2); *pcch = (uint32_t)o; }
    else { *pcch = (uint32_t)(o + 1); hr = RT_E_POINTER; }
    free(tmp);
    return hr;
}

/* PathCreateFromUrl: file:///C:/dir/a%20b.txt is C:\dir\a b.txt, file://localhost/C:/x is C:\x,
   file://server/share/x is \\server\share\x. Escapes decode as UTF-8 where they form it. */
static uint32_t rt_shl_path_from_url(const uint16_t *url, uint16_t *path, uint32_t *pcch) {
    if (!url || !path || !pcch || !*pcch) return RT_E_INVALIDARG;
    if (!rt_shl_ieq_lit(url, "file:")) return RT_E_INVALIDARG;
    const uint16_t *p = url + 5;
    size_t sl = 0;
    while (p[sl] == '/' || p[sl] == '\\') sl++;
    bool unc = false;
    const uint16_t *rest = p + sl;
    if (sl == 2) {
        const uint16_t *h = p + 2;
        size_t hl = 0;
        while (h[hl] && h[hl] != '/' && h[hl] != '\\') hl++;
        if (hl == 9 && rt_shl_ieq_lit(h, "localhost")) rest = h[hl] ? h + hl + 1 : h + hl;
        else if (!(hl == 2 && rt_shl_lower(h[0], false) - 'a' < 26u && (h[1] == ':' || h[1] == '|'))) unc = true;
    } else if (sl >= 4) {
        unc = true;
    }
    size_t n = rt_shl_len(rest, true);
    uint16_t *raw = (uint16_t*)malloc((n + 4) * 2), *dec = (uint16_t*)malloc((n + 4) * 2);
    if (!raw || !dec) { free(raw); free(dec); return RT_E_OUTOFMEMORY; }
    size_t o = 0;
    if (unc) { raw[o++] = '\\'; raw[o++] = '\\'; }
    else if (!(rest[0] && rt_shl_lower(rest[0], false) - 'a' < 26u && (rest[1] == ':' || rest[1] == '|')) && sl >= 1) raw[o++] = '\\';
    memcpy(raw + o, rest, (n + 1) * 2);
    if (!unc && rt_shl_lower(raw[0], false) - 'a' < 26u && raw[1] == '|') raw[1] = ':';
    size_t len = rt_shl_unescape(raw, dec, true, false);
    for (size_t i = 0; i < len; i++) if (dec[i] == '/') dec[i] = '\\';
    uint32_t hr = 0;
    if (len + 1 > *pcch) { *pcch = (uint32_t)(len + 1); hr = RT_E_POINTER; }
    else { memcpy(path, dec, (len + 1) * 2); *pcch = (uint32_t)len; }
    free(raw);
    free(dec);
    return hr;
}

/* --- shlwapi: strings --- */
static uint64_t rt_shl_dup(const void *s, bool w) {
    size_t unit = w ? 2u : 1u, n = s ? rt_shl_len(s, w) : 0;
    void *p = RT_SHL_ALLOC((n + 1) * unit);
    if (!p) return 0;
    if (s) memcpy(p, s, (n + 1) * unit);
    return (uint64_t)(uintptr_t)p;
}

/* StrCpyN: at most count - 1 characters, always terminated when count > 0. */
static void rt_shl_cpyn(void *dst, const void *src, int count, bool w) {
    size_t i = 0;
    if (src) while (count > 1 && RT_CU(src, i)) { RT_SETCU(dst, i, RT_CU(src, i)); i++; count--; }
    if (count) RT_SETCU(dst, i, 0);
}

static uint64_t rt_shl_cat_buff(void *dst, const void *src, int cap, bool w) {
    if (!dst) return 0;
    size_t n = rt_shl_len(dst, w);
    if (cap - (int)n > 0) rt_shl_cpyn(RT_AT(dst, n), src, cap - (int)n, w);
    return (uint64_t)(uintptr_t)dst;
}

static bool rt_shl_trim(void *s, const void *set, bool w) {
    if (!s || !RT_CU(s, 0)) return false;
    bool changed = false;
    size_t start = 0;
    while (RT_CU(s, start) && rt_shl_chr(set, RT_CU(s, start), false, w) != RT_NPOS) start++;
    size_t n = rt_shl_len(RT_AT(s, start), w);
    if (start) { rt_shl_move(s, 0, s, start, n + 1, w); changed = true; }
    size_t end = n;
    while (end > 0 && rt_shl_chr(set, RT_CU(s, end - 1), false, w) != RT_NPOS) end--;
    if (end != n) { RT_SETCU(s, end, 0); changed = true; }
    return changed;
}

static uint64_t rt_shl_rchr(const void *s, const void *end, uint32_t ch, bool w) {
    if (!s) return 0;
    size_t n = end ? (size_t)((const uint8_t*)end - (const uint8_t*)s) / (w ? 2u : 1u) : rt_shl_len(s, w), hit = RT_NPOS;
    for (size_t i = 0; i < n && RT_CU(s, i); i++) if (RT_CU(s, i) == ch) hit = i;
    return rt_shl_ptr(s, hit, w);
}

/* StrFormatByteSize: "532 bytes", then three significant digits truncated, not rounded, as
   Explorer shows them ("1.20 KB" for 1234 bytes, "999 KB", "0.97 MB"). */
static void rt_shl_byte_size_ex(int64_t v, bool round, char *out, size_t cap);
static void rt_shl_byte_size(int64_t v, char *out, size_t cap) { rt_shl_byte_size_ex(v, false, out, cap); }
/* StrFormatByteSize's layout with the digits it drops truncated or, with `round`, rounded to the
   last digit shown (StrFormatByteSizeEx's SFBS_FLAGS_ROUND_TO_NEAREST_DISPLAYED_DIGIT). */
static void rt_shl_byte_size_ex(int64_t v, bool round, char *out, size_t cap) {
    if (v < 1024) { snprintf(out, cap, "%lld bytes", (long long)v); return; }
    static const char units[] = "KMGTPE";
    uint64_t b = (uint64_t)v;
    int u = 0, dec = 2;
    for (;; u++) {
        unsigned __int128 unit = (unsigned __int128)1 << (10 * (u + 1));
        if (u == 5) { dec = 2; break; }
        if (b < 10 * unit) { dec = 2; break; }
        if (b < 100 * unit) { dec = 1; break; }
        if (b < 1000 * unit) { dec = 0; break; }
    }
    uint64_t scale = dec == 2 ? 100u : dec == 1 ? 10u : 1u;
    unsigned __int128 scaled = (unsigned __int128)b * scale;
    if (round) scaled += (unsigned __int128)1 << (10 * (u + 1) - 1);
    uint64_t q = (uint64_t)(scaled >> (10 * (u + 1)));
    if (dec) snprintf(out, cap, "%llu.%0*llu %cB", (unsigned long long)(q / scale), dec, (unsigned long long)(q % scale), units[u]);
    else snprintf(out, cap, "%llu %cB", (unsigned long long)q, units[u]);
}

static uint64_t rt_shl_format_byte_size(int64_t v, void *buf, uint32_t cap, bool w) {
    if (!buf || !cap) return (uint64_t)(uintptr_t)buf;
    char s[64];
    rt_shl_byte_size(v, s, sizeof(s));
    size_t n = strlen(s);
    if (n + 1 > cap) n = cap - 1;
    for (size_t i = 0; i < n; i++) RT_SETCU(buf, i, (uint8_t)s[i]);
    RT_SETCU(buf, n, 0);
    return (uint64_t)(uintptr_t)buf;
}

/* StrRetToBufW over the Win64 STRRET: uType at 0, the union (pOleStr, uOffset, cStr[260]) at 8.
   STRRET_WSTR strings are freed, as CoTaskMemFree would. */
static uint32_t rt_shl_strret_to_buf(uint8_t *sr, const uint8_t *pidl, uint16_t *dst, uint32_t len) {
    if (!dst || !len) return RT_E_FAIL;
    dst[0] = 0;
    if (!sr) return RT_E_FAIL;
    uint32_t type;
    memcpy(&type, sr, 4);
    const char *ansi = NULL;
    if (type == 0) { /* STRRET_WSTR */
        uint64_t ole;
        memcpy(&ole, sr + 8, 8);
        uint16_t *ws = (uint16_t*)(uintptr_t)ole;
        if (!ws) return RT_E_FAIL;
        size_t n = rt_shl_len(ws, true), take = n < len - 1 ? n : len - 1;
        memcpy(dst, ws, take * 2);
        dst[take] = 0;
        RT_SHL_FREE(ws);
        memset(sr + 8, 0, 8);
        if (len <= n) { dst[0] = 0; return RT_E_INSUFFICIENT; }
        return 0;
    } else if (type == 1) { /* STRRET_OFFSET: ANSI text inside the item ID list */
        uint32_t off;
        memcpy(&off, sr + 8, 4);
        if (!pidl) return 0;
        ansi = (const char*)pidl + off;
    } else if (type == 2) { /* STRRET_CSTR */
        ansi = (const char*)sr + 8;
    } else {
        return RT_E_NOTIMPL;
    }
    char tmp[262];
    snprintf(tmp, sizeof(tmp), "%.*s", 260, ansi);
    size_t need = rt_utf8_to_utf16_n(tmp, -1, NULL, 0);
    rt_utf8_to_utf16_n(tmp, -1, dst, len);
    if (need > len) dst[len - 1] = 0;
    return 0;
}

/* --- shlwapi: colors on the 0..240 HLS scale --- */
static void rt_shl_rgb_to_hls(uint32_t rgb, uint16_t *ph, uint16_t *pl, uint16_t *ps) {
    int r = (int)(rgb & 0xFFu), g = (int)((rgb >> 8) & 0xFFu), b = (int)((rgb >> 16) & 0xFFu);
    int mx = r > g ? (r > b ? r : b) : (g > b ? g : b), mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
    int l = ((mx + mn) * 240 + 255) / 510, h, s;
    if (mx == mn) {
        s = 0;
        h = 160; /* undefined hue: Windows reports 160 */
    } else {
        int d = mx - mn;
        if (l <= 120) s = ((mx + mn) / 2 + d * 240) / (mx + mn);
        else s = ((510 - mx - mn) / 2 + d * 240) / (510 - mx - mn);
        int rn = (d / 2 + mx * 40 - r * 40) / d, gn = (d / 2 + mx * 40 - g * 40) / d, bn = (d / 2 + mx * 40 - b * 40) / d;
        if (r == mx) h = bn - gn;
        else if (g == mx) h = 80 + rn - bn;
        else h = 160 + gn - rn;
        if (h < 0) h += 240;
        else if (h > 240) h -= 240;
    }
    if (ph) *ph = (uint16_t)h;
    if (pl) *pl = (uint16_t)l;
    if (ps) *ps = (uint16_t)s;
}

static int rt_shl_hue(int hue, int m1, int m2) {
    if (hue > 240) hue -= 240;
    else if (hue < 0) hue += 240;
    if (hue < 40) return m1 + ((m2 - m1) * hue + 20) / 40;
    if (hue < 120) return m2;
    if (hue < 160) return m1 + ((m2 - m1) * (160 - hue) + 20) / 40;
    return m1;
}

static uint32_t rt_shl_hls_to_rgb(uint16_t h, uint16_t l, uint16_t s) {
    if (!s) { uint32_t v = (uint32_t)(l * 255u / 240u) & 0xFFu; return v | (v << 8) | (v << 16); }
    int m2 = l > 120 ? s + l - (s * l + 120) / 240 : ((s + 240) * l + 120) / 240;
    int m1 = l * 2 - m2;
    uint32_t r = (uint32_t)((rt_shl_hue(h + 80, m1, m2) * 255 + 120) / 240) & 0xFFu;
    uint32_t g = (uint32_t)((rt_shl_hue(h, m1, m2) * 255 + 120) / 240) & 0xFFu;
    uint32_t b = (uint32_t)((rt_shl_hue(h - 80, m1, m2) * 255 + 120) / 240) & 0xFFu;
    return r | (g << 8) | (b << 16);
}

/* ColorAdjustLuma: n is tenths of a percent of the luminance range, or with scale of the
   distance to white (n > 0) or black (n < 0). */
static uint32_t rt_shl_adjust_luma(uint32_t rgb, int n, bool scale) {
    if (!n) return rgb & 0xFFFFFFu;
    uint16_t h, l, s;
    rt_shl_rgb_to_hls(rgb, &h, &l, &s);
    int nl = l;
    if (scale) nl += n > 0 ? (240 - l) * n / 1000 : l * n / 1000;
    else nl += n * 240 / 1000;
    if (nl < 0) nl = 0;
    if (nl > 240) nl = 240;
    return rt_shl_hls_to_rgb(h, (uint16_t)nl, s);
}

/* --- PathCch (api-ms-win-core-path), UTF-16 only --- */
static size_t rt_wl(const uint16_t *s) { return rt_shl_len(s, true); }
static bool rt_pcc_alpha(uint32_t c) { return rt_shl_lower(c, false) - 'a' < 26u; }
static bool rt_pcc_unc_prefixed(const uint16_t *p) { return rt_shl_ieq_lit(p, "\\\\?\\UNC\\"); }
static bool rt_pcc_disk_prefixed(const uint16_t *p) { return rt_shl_ieq_lit(p, "\\\\?\\") && rt_pcc_alpha(p[4]) && p[5] == ':'; }
/* shortcut: the GUID in \\?\Volume{...} is not validated digit by digit, only its length. */
static bool rt_pcc_volume_prefixed(const uint16_t *p) {
    if (!rt_shl_ieq_lit(p, "\\\\?\\Volume{")) return false;
    for (size_t i = 11; i < 47; i++) if (!p[i]) return false;
    return p[47] == '}';
}
static bool rt_pcc_drive(const uint16_t *p) { return rt_pcc_alpha(p[0]) && p[1] == ':'; }
static bool rt_pcc_plain_unc(const uint16_t *p) { return p[0] == '\\' && p[1] == '\\' && p[2] != '?'; }

/* The last character of the path's root, or NULL when it has none. */
static const uint16_t *rt_pcc_root_end(const uint16_t *p) {
    if (rt_pcc_volume_prefixed(p)) return p[48] == '\\' ? p + 48 : p + 47;
    if (rt_pcc_unc_prefixed(p)) return p + 7;
    if (rt_pcc_disk_prefixed(p)) return p[6] == '\\' ? p + 6 : p + 5;
    if (p[0] == '\\' && p[1] == '\\') return p + 1;
    if (p[0] == '\\') return p;
    if (rt_pcc_drive(p)) return p[2] == '\\' ? p + 2 : p + 1;
    return NULL;
}

static bool rt_pcc_next_segment(const uint16_t *next, const uint16_t **seg) {
    while (*next && *next != '\\') next++;
    if (*next == '\\') { *seg = next + 1; return true; }
    *seg = next;
    return false;
}

static uint32_t rt_pcc_strip_prefix(uint16_t *path, size_t size) {
    if (!path || !size || size > RT_PCC_MAX) return RT_E_INVALIDARG;
    if (rt_pcc_unc_prefixed(path)) {
        size_t n = rt_wl(path + 8);
        if (size < n + 3) return RT_E_INVALIDARG;
        memmove(path + 2, path + 8, (n + 1) * 2); /* \\?\UNC\a -> \\a */
        return 0;
    }
    if (rt_pcc_disk_prefixed(path)) {
        size_t n = rt_wl(path + 4);
        if (size < n + 1) return RT_E_INVALIDARG;
        memmove(path, path + 4, (n + 1) * 2); /* \\?\C:\ -> C:\ */
        return 0;
    }
    return 1;
}

static uint32_t rt_pcc_skip_root(const uint16_t *path, const uint16_t **root_end) {
    if (!path || !path[0] || !root_end || (rt_shl_ieq_lit(path, "\\\\?") && !rt_pcc_volume_prefixed(path) && !rt_pcc_unc_prefixed(path) && !rt_pcc_disk_prefixed(path)))
        return RT_E_INVALIDARG;
    *root_end = rt_pcc_root_end(path);
    if (*root_end) {
        (*root_end)++;
        if (rt_pcc_unc_prefixed(path)) {
            rt_pcc_next_segment(*root_end, root_end);
            rt_pcc_next_segment(*root_end, root_end);
        } else if (rt_pcc_plain_unc(path)) {
            rt_pcc_next_segment(*root_end, root_end); /* the server */
            if (**root_end != '\\') rt_pcc_next_segment(*root_end, root_end); /* the share, unless empty */
        }
    }
    return *root_end ? 0 : RT_E_INVALIDARG;
}

static bool rt_pcc_is_root(const uint16_t *path) {
    if (!path || !*path) return false;
    const uint16_t *re = rt_pcc_root_end(path), *next;
    if (!re) return false;
    if (rt_pcc_unc_prefixed(path) || rt_pcc_plain_unc(path)) {
        next = re + 1;
        if (!*next) return true;
        if (rt_pcc_next_segment(next, &next) && !*next) return false; /* "\\server\" */
        if (!*next) return true;                                     /* "\\server" */
        next++;
        return !rt_pcc_next_segment(next, &next) && !*next;          /* "\\server\share" */
    }
    return *re == '\\' && !re[1];
}

static uint32_t rt_pcc_add_backslash_ex(uint16_t *path, size_t size, uint16_t **end, size_t *remaining) {
    if (end) *end = NULL;
    if (remaining) *remaining = 0;
    if (!path) return RT_E_INVALIDARG;
    size_t len = rt_wl(path);
    bool need = size && len && path[len - 1] != '\\';
    if (len >= (need ? size - 1 : size)) return RT_E_INSUFFICIENT;
    if (need) { path[len++] = '\\'; path[len] = 0; }
    if (end) *end = path + len;
    if (remaining) *remaining = size - len;
    return need ? 0 : 1;
}

static uint32_t rt_pcc_remove_backslash_ex(uint16_t *path, size_t size, uint16_t **end, size_t *free_size) {
    if (!path || !size || !end || !free_size) {
        if (end) *end = NULL;
        if (free_size) *free_size = 0;
        return RT_E_INVALIDARG;
    }
    size_t len = 0;
    while (len < size && path[len]) len++;
    if (len == size) return RT_E_INVALIDARG; /* not terminated inside the buffer */
    const uint16_t *re = rt_pcc_root_end(path);
    if (len > 0 && path[len - 1] == '\\') {
        *end = path + len - 1;
        *free_size = size - len + 1;
        if (path + len - 1 == re) return 1; /* the root's own backslash stays */
        path[len - 1] = 0;
        return 0;
    }
    *end = path + len;
    *free_size = size - len;
    return 1;
}

static uint32_t rt_pcc_find_extension(const uint16_t *path, size_t size, const uint16_t **ext) {
    if (!ext) return RT_E_INVALIDARG;
    *ext = NULL;
    if (!path || !size || size > RT_PCC_MAX) return RT_E_INVALIDARG;
    const uint16_t *dot = NULL;
    size_t count = 0;
    for (; *path; path++) {
        if (*path == '\\' || *path == ' ') dot = NULL;
        else if (*path == '.') dot = path;
        if (++count == size) return RT_E_INVALIDARG;
    }
    *ext = dot ? dot : path;
    return 0;
}

static uint32_t rt_pcc_remove_extension(uint16_t *path, size_t size) {
    if (!path || !size || size > RT_PCC_MAX) return RT_E_INVALIDARG;
    const uint16_t *ext;
    uint32_t hr = rt_pcc_find_extension(path, size, &ext);
    if (hr) return hr;
    uint16_t *next = path + (ext - path);
    while ((size_t)(next - path) < size && *next) *next++ = 0;
    return next == ext ? 1 : 0;
}

static uint32_t rt_pcc_add_extension(uint16_t *path, size_t size, const uint16_t *ext) {
    if (!path || !size || size > RT_PCC_MAX || !ext) return RT_E_INVALIDARG;
    for (const uint16_t *e = ext; *e; e++) if ((*e == '.' && e > ext) || *e == ' ' || *e == '\\') return RT_E_INVALIDARG;
    bool has_dot = ext[0] == '.';
    const uint16_t *cur;
    uint32_t hr = rt_pcc_find_extension(path, size, &cur);
    if (hr) return hr;
    if (*cur) return 1; /* already has one */
    size_t plen = rt_wl(path), elen = rt_wl(ext), dot = has_dot ? 0 : 1;
    if (plen + dot + elen + 1 > size) return RT_E_INSUFFICIENT;
    if (!ext[0] || (ext[0] == '.' && !ext[1])) return 0;
    if (!has_dot) path[plen++] = '.';
    memcpy(path + plen, ext, (elen + 1) * 2);
    return 0;
}

static uint32_t rt_pcc_rename_extension(uint16_t *path, size_t size, const uint16_t *ext) {
    uint32_t hr = rt_pcc_remove_extension(path, size);
    if (hr & 0x80000000u) return hr;
    hr = rt_pcc_add_extension(path, size, ext);
    return (hr & 0x80000000u) ? hr : 0;
}

static uint32_t rt_pcc_remove_file_spec(uint16_t *path, size_t size) {
    if (!path || !size || size > RT_PCC_MAX) return RT_E_INVALIDARG;
    if (rt_pcc_is_root(path)) return 1;
    const uint16_t *re = NULL;
    rt_pcc_skip_root(path, &re);
    /* The backslash after a UNC share belongs to the file part here. */
    if (re && re > path && re[-1] == '\\' && (rt_pcc_unc_prefixed(path) || rt_pcc_plain_unc(path))) re--;
    size_t len = rt_wl(path), root = re ? (size_t)(re - path) : 0, i = len;
    while (i > 0 && (!re || i - 1 >= root)) {
        if (i - 1 >= size) return RT_E_INVALIDARG;
        uint16_t ch = path[i - 1];
        path[--i] = 0;
        if (ch == '\\') break;
    }
    return i != len ? 0 : 1;
}

static uint32_t rt_pcc_strip_to_root(uint16_t *path, size_t size) {
    if (!path || !*path || !size || size > RT_PCC_MAX) return RT_E_INVALIDARG;
    const uint16_t *re;
    bool unc = rt_pcc_unc_prefixed(path);
    if (unc || rt_pcc_plain_unc(path)) {
        /* \\server\share\x -> \\server\share: two segments past the prefix stay. */
        re = unc ? path + 8 : path + 3;
        if (!rt_pcc_next_segment(re, &re)) return 1;
        if (!rt_pcc_next_segment(re, &re)) return 1;
        if ((size_t)(re - path) >= size) return RT_E_INVALIDARG;
        path[re - path - 1] = 0;
        return 0;
    }
    if (rt_pcc_skip_root(path, &re) != 0) return RT_E_INVALIDARG;
    if ((size_t)(re - path) >= size) return RT_E_INVALIDARG;
    if (!*re) return 1;
    path[re - path] = 0;
    return 0;
}

/* PathAllocCanonicalize: resolves "." and ".." segments (never above the root), drops trailing
   dots, removes \\?\ from disk and UNC paths that fit in MAX_PATH and puts it back on long disk
   paths. flags are the PATHCCH_* bits. */
static uint32_t rt_pcc_alloc_canonicalize(const uint16_t *in, uint32_t flags, uint16_t **out) {
    if (!in || !out || ((flags & 2u) && (flags & 4u)) || ((flags & 6u) && !(flags & 1u)) || ((flags & 0x10u) && (flags & 1u))) {
        if (out) *out = NULL;
        return RT_E_INVALIDARG;
    }
    size_t length = rt_wl(in);
    if ((length + 1 > RT_MAX_PATH && !(flags & 0x11u)) || length + 1 > RT_PCC_MAX) { *out = NULL; return RT_E_RANGE; }
    if (flags & 0x10u) flags |= 0x08u; /* ENSURE_IS_EXTENDED_LENGTH_PATH implies DO_NOT_NORMALIZE_SEGMENTS */
    size_t bsize = length + 6;
    uint16_t *buffer = (uint16_t*)RT_SHL_ALLOC(bsize * 2);
    if (!buffer) { *out = NULL; return RT_E_OUTOFMEMORY; }
    memset(buffer, 0, bsize * 2);
    const uint16_t *src = in;
    uint16_t *dst = buffer;
    const uint16_t *re_in = rt_pcc_root_end(in);
    uint16_t *root_end = re_in ? buffer + (re_in - in) : NULL;
    if (root_end) {
        size_t n = (size_t)(root_end - buffer) + 1;
        memcpy(dst, src, n * 2);
        src += n;
        if (rt_pcc_strip_prefix(dst, bsize) == 0) {
            if (rt_pcc_alpha(dst[0]) && dst[1] == ':' && dst[2] != '\\') { dst[2] = '\\'; dst[3] = 0; }
            dst = buffer + rt_wl(buffer);
            root_end = dst;
        } else {
            dst += n;
        }
    }
    while (*src) {
        if (src[0] == '.') {
            if (src[1] == '.') {
                if (dst > buffer && dst[-1] == '*') { *dst++ = *src++; continue; } /* keep "*." */
                if ((src[2] != '\\' && src[2]) || (dst > buffer && dst[-1] != '\\')) { *dst++ = *src++; *dst++ = *src++; continue; }
                if (dst > buffer && dst[-1] == '\\' && (!root_end || dst - 1 > root_end)) {
                    *--dst = 0; /* the separator before "..", then the segment before it */
                    while (dst > buffer) {
                        if (dst[-1] == '\\') { *--dst = 0; break; }
                        *--dst = 0;
                    }
                } else if (src[2] == '\\') {
                    src++;
                }
                src += 2;
            } else {
                if ((src[1] != '\\' && src[1]) || (dst > buffer && dst[-1] != '\\')) { *dst++ = *src++; continue; }
                if (dst > buffer && dst[-1] == '\\' && (!root_end || dst - 1 > root_end)) dst--;
                else if (src[1] == '\\') src++;
                src++;
            }
            if (rt_pcc_alpha(buffer[0]) && buffer[1] == ':' && buffer[2] != '\\') {
                root_end = buffer + 2; /* complete "X:" to "X:\" */
                dst = buffer + 3;
                buffer[2] = '\\';
                if (src[0] == '\\') src++;
            }
        } else {
            *dst++ = *src++;
        }
    }
    *dst = 0;
    if (!(flags & 0x08u)) {
        while (dst > buffer && dst[-1] == '.') {
            if (dst - 1 > buffer && dst[-2] == '*') break;
            if (dst - 1 > buffer && dst[-2] == ':' && dst - 2 == buffer + 1) *--dst = '\\';
            else *--dst = 0;
        }
    }
    if (!*buffer) { buffer[0] = '\\'; buffer[1] = 0; }
    length = rt_wl(buffer);
    if (((length + 1 > RT_MAX_PATH && rt_pcc_drive(buffer)) || (rt_pcc_drive(buffer) && (flags & 0x10u))) && !(flags & 2u) && length + 5 <= bsize) {
        memmove(buffer + 4, buffer, (length + 1) * 2);
        buffer[0] = '\\'; buffer[1] = '\\'; buffer[2] = '?'; buffer[3] = '\\';
    }
    if (flags & 0x20u) rt_pcc_add_backslash_ex(buffer, bsize, NULL, NULL);
    *out = buffer;
    return 0;
}

static uint32_t rt_pcc_canonicalize_ex(uint16_t *out, size_t size, const uint16_t *in, uint32_t flags) {
    if (!size || !out) return RT_E_INVALIDARG;
    uint16_t *buffer;
    uint32_t hr = rt_pcc_alloc_canonicalize(in, flags, &buffer);
    if (hr) return hr;
    size_t length = rt_wl(buffer);
    if (size < length + 1) {
        hr = (length > RT_MAX_PATH - 4 && !(in[0] == '\\' || (rt_pcc_alpha(in[0]) && in[1] == ':' && in[2] == '\\'))) ? RT_E_RANGE : RT_E_INSUFFICIENT;
    } else {
        memcpy(out, buffer, (length + 1) * 2);
        if (rt_pcc_alpha(out[0]) && out[1] == ':' && !out[2] && size > 3) { out[2] = '\\'; out[3] = 0; }
    }
    RT_SHL_FREE(buffer);
    return hr;
}

static uint32_t rt_pcc_canonicalize(uint16_t *out, size_t size, const uint16_t *in) {
    if (in && rt_wl(in) > RT_MAX_PATH - 4 && !(rt_pcc_alpha(in[0]) && in[1] == ':' && in[2] == '\\')) return RT_E_RANGE;
    return rt_pcc_canonicalize_ex(out, size, in, 0);
}

static uint32_t rt_pcc_alloc_combine(const uint16_t *p1, const uint16_t *p2, uint32_t flags, uint16_t **out) {
    if ((!p1 && !p2) || !out) { if (out) *out = NULL; return RT_E_INVALIDARG; }
    if (!p1 || !p2) return rt_pcc_alloc_canonicalize(p1 ? p1 : p2, flags, out);
    bool add_bs = false;
    if (rt_pcc_drive(p2) || (p2[0] == '\\' && p2[1] == '\\')) {
        /* A fully qualified second path replaces the first. */
        p1 = p2;
        p2 = NULL;
        add_bs = (rt_pcc_drive(p1) && !p1[2]) || (rt_pcc_disk_prefixed(p1) && !p1[6]);
    }
    size_t l1 = rt_wl(p1), l2 = p2 ? rt_wl(p2) : 0, cl = l1 + l2 + 2;
    uint16_t *comb = (uint16_t*)calloc(cl, 2);
    if (!comb) { *out = NULL; return RT_E_OUTOFMEMORY; }
    memcpy(comb, p1, (l1 + 1) * 2);
    rt_pcc_strip_prefix(comb, cl);
    if (add_bs) rt_pcc_add_backslash_ex(comb, cl, NULL, NULL);
    if (p2 && p2[0]) {
        if (p2[0] == '\\' && p2[1] != '\\') { rt_pcc_strip_to_root(comb, cl); p2++; }
        rt_pcc_add_backslash_ex(comb, cl, NULL, NULL);
        size_t cur = rt_wl(comb), more = rt_wl(p2);
        if (cur + more < cl) memcpy(comb + cur, p2, (more + 1) * 2);
    }
    uint32_t hr = rt_pcc_alloc_canonicalize(comb, flags, out);
    free(comb);
    return hr;
}

static uint32_t rt_pcc_combine_ex(uint16_t *out, size_t size, const uint16_t *p1, const uint16_t *p2, uint32_t flags) {
    if (!out || !size || size > RT_PCC_MAX) return RT_E_INVALIDARG;
    uint16_t *buffer;
    uint32_t hr = rt_pcc_alloc_combine(p1, p2, flags, &buffer);
    if (hr) { out[0] = 0; return hr; }
    size_t length = rt_wl(buffer);
    if (length + 1 > size) { hr = RT_E_INSUFFICIENT; out[0] = 0; }
    else memcpy(out, buffer, (length + 1) * 2);
    RT_SHL_FREE(buffer);
    return hr;
}

static uint32_t rt_pcc_append_ex(uint16_t *path, size_t size, const uint16_t *more, uint32_t flags) {
    if (!path || !size || size > RT_PCC_MAX) return RT_E_INVALIDARG;
    uint16_t *result = (uint16_t*)malloc(size * 2);
    if (!result) return RT_E_OUTOFMEMORY;
    if (more && more[0] == '\\' && more[1] != '\\') more++; /* appending "\x" adds x, not the root */
    uint32_t hr = rt_pcc_combine_ex(result, size, path, more, flags);
    if (!(hr & 0x80000000u)) memcpy(path, result, (rt_wl(result) + 1) * 2);
    free(result);
    return hr;
}

/* --- StrToIntEx, StrSpn, StrCSpn, StrCmpLogicalW, StrCmpIC --- */
/* StrToIntEx(pszString, dwFlags, piRet): leading spaces, a sign, then decimal digits, or with
   STIF_SUPPORT_HEX (1) "0x" and hex digits, where the sign is ignored. FALSE (and 0) when no
   digit follows. */
static uint64_t rt_shl_str_to_int_ex(const void *s, uint32_t flags, int32_t *out, bool w) {
    if (out) *out = 0;
    if (!s || !out) return 0;
    size_t i = 0;
    while (RT_CU(s, i) == ' ' || RT_CU(s, i) == '\t') i++;
    bool neg = false;
    if (RT_CU(s, i) == '-' || RT_CU(s, i) == '+') { neg = RT_CU(s, i) == '-'; i++; }
    uint32_t v = 0;
    bool any = false;
    bool hex = (flags & 1u) && RT_CU(s, i) == '0' && (RT_CU(s, i + 1) == 'x' || RT_CU(s, i + 1) == 'X');
    if (hex) {
        for (i += 2;; i++) {
            uint32_t c = RT_CU(s, i), d;
            if (c >= '0' && c <= '9') d = c - '0';
            else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
            else break;
            v = v * 16u + d; any = true;
        }
    } else {
        for (; RT_CU(s, i) >= '0' && RT_CU(s, i) <= '9'; i++) { v = v * 10u + (RT_CU(s, i) - '0'); any = true; }
    }
    if (!any) return 0;
    *out = (int32_t)(neg && !hex ? 0u - v : v); /* the sign is ignored for hexadecimal */
    return 1;
}
/* StrSpn / StrCSpn: the length of the prefix made of (or free of) the characters in `set`. */
static uint64_t rt_shl_span(const void *s, const void *set, bool in, bool w) {
    if (!s || !set) return 0;
    size_t n = 0, sl = rt_shl_len(set, w);
    for (; RT_CU(s, n); n++) {
        bool hit = false;
        for (size_t k = 0; k < sl && !hit; k++) hit = RT_CU(set, k) == RT_CU(s, n);
        if (hit != in) break;
    }
    return n;
}
/* StrCmpLogicalW: digit runs compare by value (shorter numbers first, then more leading zeros
   last), the rest without case, as Explorer sorts names. */
static int32_t rt_shl_cmp_logical(const uint16_t *a, const uint16_t *b) {
    static const uint16_t empty = 0;
    if (!a) a = &empty;
    if (!b) b = &empty;
    while (*a && *b) {
        bool da = *a >= '0' && *a <= '9', db = *b >= '0' && *b <= '9';
        if (da && db) {
            const uint16_t *sa = a, *sb = b;
            while (*sa == '0') sa++;
            while (*sb == '0') sb++;
            const uint16_t *ea = sa, *eb = sb;
            while (*ea >= '0' && *ea <= '9') ea++;
            while (*eb >= '0' && *eb <= '9') eb++;
            if (ea - sa != eb - sb) return ea - sa < eb - sb ? -1 : 1;
            for (; sa < ea; sa++, sb++) if (*sa != *sb) return *sa < *sb ? -1 : 1;
            a = ea; b = eb;
            continue;
        }
        uint32_t ca = rt_shl_lower(*a, true), cb = rt_shl_lower(*b, true);
        if (ca != cb) return ca < cb ? -1 : 1;
        a++; b++;
    }
    return *a ? 1 : *b ? -1 : 0;
}
/* StrCmpICA/W: an ordinal comparison without case, folded by rt_shl_lower (ASCII letters for
   StrCmpICA, also Latin-1, Latin Extended-A, Greek and Cyrillic for StrCmpICW); no locale. The
   result is the difference of the first unequal lowered characters, as Microsoft's page says. */
static int32_t rt_shl_cmp_ic(const void *a, const void *b, bool w) {
    static const uint16_t empty = 0;
    if (!a) a = &empty;
    if (!b) b = &empty;
    for (size_t i = 0;; i++) {
        uint32_t ca = rt_shl_lower(RT_CU(a, i), w), cb = rt_shl_lower(RT_CU(b, i), w);
        if (ca != cb) return (int32_t)ca - (int32_t)cb;
        if (!ca) return 0;
    }
}

/* --- SHStrDup, UrlCreateFromPath, UrlIs --- */
/* SHStrDup(psz, ppwsz): a CoTaskMemAlloc'd UTF-16 copy. */
static uint32_t rt_shl_sh_str_dup(const void *s, uint64_t *out, bool w) {
    if (!out) return RT_E_INVALIDARG;
    *out = 0;
    if (!s) return RT_E_INVALIDARG;
    size_t n;
    uint16_t *src16 = NULL;
    if (w) n = rt_shl_len(s, true);
    else {
        n = rt_utf8_to_utf16_n((const char*)s, -1, NULL, 0);
        src16 = (uint16_t*)calloc(n + 1, 2);
        if (!src16) return RT_E_OUTOFMEMORY;
        rt_utf8_to_utf16_n((const char*)s, -1, src16, n + 1);
        n = n ? n - 1 : 0;
    }
    uint16_t *d = (uint16_t*)RT_SHL_TASK_ALLOC((n + 1) * 2);
    if (!d) { free(src16); return RT_E_OUTOFMEMORY; }
    memcpy(d, w ? s : (const void*)src16, n * 2);
    d[n] = 0;
    free(src16);
    *out = (uint64_t)(uintptr_t)d;
    return 0;
}
/* UrlCreateFromPath(pszPath, pszUrl, pcchUrl, dwFlags): "file:", then "///" before a drive
   letter, then the path, all through UrlEscape with URL_ESCAPE_PERCENT. So
   "C:\a b\c" becomes "file:///C:/a%20b/c", "\a" becomes "file:///a", the relative "a\b" becomes
   "file:a/b" and "\\host\share" becomes "file://host/share". Characters above U+00FF stay as
   they are. A path that already is a URL comes back as it is, with S_FALSE. *pcchUrl takes the
   length without the NUL, or the size needed with E_POINTER when the buffer is too small. The
   ANSI form escapes the UTF-16 text and converts the URL back to UTF-8. */
static uint32_t rt_shl_url_from_path(const void *path, void *url, uint32_t *cch, bool w) {
    if (!path || !url || !cch) return RT_E_INVALIDARG;
    size_t n = rt_shl_len(path, w);
    size_t colon = 0;
    while (colon < n && RT_CU(path, colon) != ':' && RT_CU(path, colon) != '\\' && RT_CU(path, colon) != '/') colon++;
    if (colon >= 2 && colon < n && RT_CU(path, colon) == ':') { /* already a URL (scheme:) */
        if (*cch <= n) { *cch = (uint32_t)n + 1; return RT_E_POINTER; }
        memcpy(url, path, (n + 1) * (w ? 2u : 1u));
        *cch = (uint32_t)n;
        return 1;
    }
    size_t wn = w ? n : rt_utf8_to_utf16_n((const char*)path, (int)n, NULL, 0);
    uint16_t *src = (uint16_t*)malloc((wn + 9) * 2);
    if (!src) return RT_E_OUTOFMEMORY;
    static const char file[] = "file:///";
    uint32_t c0 = rt_shl_lower(RT_CU(path, 0), false);
    size_t o = (c0 - 'a' < 26u && RT_CU(path, 1) == ':') ? 8 : 5;
    for (size_t k = 0; k < o; k++) src[k] = (uint16_t)file[k];
    if (w) memcpy(src + o, path, n * 2);
    else rt_utf8_to_utf16_n((const char*)path, (int)n, src + o, wn);
    src[o + wn] = 0;
    uint32_t hr;
    if (w) hr = rt_shl_url_escape(src, (uint16_t*)url, cch, 0x1000u); /* URL_ESCAPE_PERCENT */
    else {
        uint32_t cap = (uint32_t)((o + wn) * 9 + 4); /* what UrlEscape can write, at most 9 units per unit */
        uint16_t *esc = (uint16_t*)malloc((size_t)cap * 2);
        char *u8 = (char*)malloc((size_t)cap * 3 + 1);
        size_t len = 0;
        hr = (esc && u8) ? rt_shl_url_escape(src, esc, &cap, 0x1000u) : RT_E_OUTOFMEMORY;
        if (!(hr & 0x80000000u)) {
            rt_utf16_to_utf8_n(esc, -1, u8, (size_t)cap * 3 + 1, &len);
            if (*cch <= len) { *cch = (uint32_t)len + 1; hr = RT_E_POINTER; }
            else { memcpy(url, u8, len + 1); *cch = (uint32_t)len; }
        }
        free(esc);
        free(u8);
    }
    free(src);
    return hr;
}
/* UrlIs(pszUrl, UrlIs): URLIS_URL 0 (has a scheme), URLIS_OPAQUE 1 (a scheme without "//", such
   as mailto:), URLIS_NOHISTORY 2, URLIS_FILEURL 3, URLIS_APPLIABLE 4, URLIS_DIRECTORY 5 (ends with
   a slash), URLIS_HASQUERY 6. */
static uint64_t rt_shl_url_is(const void *u, uint32_t what, bool w) {
    if (!u) return 0;
    size_t n = rt_shl_len(u, w), colon = 0;
    while (colon < n && RT_CU(u, colon) != ':') {
        uint32_t c = RT_CU(u, colon);
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.')) break;
        colon++;
    }
    bool scheme = colon >= 2 && colon < n && RT_CU(u, colon) == ':';
    switch (what) {
    case 0: return scheme;
    case 1: return scheme && !(RT_CU(u, colon + 1) == '/' && RT_CU(u, colon + 2) == '/');
    case 3: return scheme && colon == 4 && rt_shl_lower(RT_CU(u, 0), w) == 'f' && rt_shl_lower(RT_CU(u, 1), w) == 'i'
                && rt_shl_lower(RT_CU(u, 2), w) == 'l' && rt_shl_lower(RT_CU(u, 3), w) == 'e';
    case 5: return n && (RT_CU(u, n - 1) == '/' || RT_CU(u, n - 1) == '\\');
    case 6: for (size_t i = 0; i < n; i++) if (RT_CU(u, i) == '?') return 1; return 0;
    default: return 0;
    }
}
"##;

/// The C body of each shlwapi and PathCch lowering.
pub fn api_body(sym: &str) -> Option<&'static str> {
    Some(match sym {
        // File system checks.
        "rt_api_path_file_exists_a" => {
            "const char *_p = (const char*)(uintptr_t)c->rcx; char _h[2048]; struct stat _st; c->rax = (_p && *_p && rt_map_existing(_p, _h, sizeof(_h), &_st)) ? 1 : 0;"
        }
        "rt_api_path_file_exists_w" => {
            "RT_W2U(_p, c->rcx, 0); char _h[2048]; struct stat _st; c->rax = (_p && *_p && rt_map_existing(_p, _h, sizeof(_h), &_st)) ? 1 : 0;"
        }
        "rt_api_path_is_directory_a" => {
            "const char *_p = (const char*)(uintptr_t)c->rcx; char _h[2048]; struct stat _st; c->rax = (_p && *_p && rt_map_existing(_p, _h, sizeof(_h), &_st) && stat(_h, &_st) == 0 && S_ISDIR(_st.st_mode)) ? 0x10u : 0;"
        }
        "rt_api_path_is_directory_w" => {
            "RT_W2U(_p, c->rcx, 0); char _h[2048]; struct stat _st; c->rax = (_p && *_p && rt_map_existing(_p, _h, sizeof(_h), &_st) && stat(_h, &_st) == 0 && S_ISDIR(_st.st_mode)) ? 0x10u : 0;"
        }
        // Finding parts of a path.
        "rt_api_path_find_extension_a" => {
            "const void *_p = (const void*)(uintptr_t)c->rcx; c->rax = _p ? rt_shl_ptr(_p, rt_shl_find_ext(_p, false), false) : 0;"
        }
        "rt_api_path_find_extension_w" => {
            "const void *_p = (const void*)(uintptr_t)c->rcx; c->rax = _p ? rt_shl_ptr(_p, rt_shl_find_ext(_p, true), true) : 0;"
        }
        "rt_api_path_find_file_name_a" => {
            "const void *_p = (const void*)(uintptr_t)c->rcx; c->rax = _p ? rt_shl_ptr(_p, rt_shl_find_file(_p, false), false) : 0;"
        }
        "rt_api_path_find_file_name_w" => {
            "const void *_p = (const void*)(uintptr_t)c->rcx; c->rax = _p ? rt_shl_ptr(_p, rt_shl_find_file(_p, true), true) : 0;"
        }
        "rt_api_path_find_next_component_a" => {
            "const void *_p = (const void*)(uintptr_t)c->rcx; c->rax = (_p && *(const char*)_p) ? rt_shl_ptr(_p, rt_shl_next_component(_p, 0, false), false) : 0;"
        }
        "rt_api_path_find_next_component_w" => {
            "const uint16_t *_p = (const uint16_t*)(uintptr_t)c->rcx; c->rax = (_p && *_p) ? rt_shl_ptr(_p, rt_shl_next_component(_p, 0, true), true) : 0;"
        }
        "rt_api_path_skip_root_a" => {
            "const void *_p = (const void*)(uintptr_t)c->rcx; c->rax = rt_shl_ptr(_p, rt_shl_skip_root(_p, false), false);"
        }
        "rt_api_path_skip_root_w" => {
            "const void *_p = (const void*)(uintptr_t)c->rcx; c->rax = rt_shl_ptr(_p, rt_shl_skip_root(_p, true), true);"
        }
        "rt_api_path_get_drive_number_a" => {
            "c->rax = (uint32_t)rt_shl_drive_number((const void*)(uintptr_t)c->rcx, false);"
        }
        "rt_api_path_get_drive_number_w" => {
            "c->rax = (uint32_t)rt_shl_drive_number((const void*)(uintptr_t)c->rcx, true);"
        }
        // Classification.
        "rt_api_path_is_relative_a" => {
            "c->rax = rt_shl_is_relative((const void*)(uintptr_t)c->rcx, false) ? 1 : 0;"
        }
        "rt_api_path_is_relative_w" => {
            "c->rax = rt_shl_is_relative((const void*)(uintptr_t)c->rcx, true) ? 1 : 0;"
        }
        "rt_api_path_is_root_a" => {
            "c->rax = rt_shl_is_root((const void*)(uintptr_t)c->rcx, false) ? 1 : 0;"
        }
        "rt_api_path_is_root_w" => {
            "c->rax = rt_shl_is_root((const void*)(uintptr_t)c->rcx, true) ? 1 : 0;"
        }
        "rt_api_path_is_unc_a" => {
            "c->rax = rt_shl_is_unc((const void*)(uintptr_t)c->rcx, false) ? 1 : 0;"
        }
        "rt_api_path_is_unc_w" => {
            "c->rax = rt_shl_is_unc((const void*)(uintptr_t)c->rcx, true) ? 1 : 0;"
        }
        "rt_api_path_is_unc_server_share_a" => {
            "c->rax = rt_shl_is_unc_server_share((const void*)(uintptr_t)c->rcx, false) ? 1 : 0;"
        }
        "rt_api_path_is_unc_server_share_w" => {
            "c->rax = rt_shl_is_unc_server_share((const void*)(uintptr_t)c->rcx, true) ? 1 : 0;"
        }
        // Only C: exists and it is local, so only UNC paths are network paths.
        "rt_api_path_is_network_path_a" => {
            "const char *_p = (const char*)(uintptr_t)c->rcx; c->rax = (_p && _p[0] == '\\\\' && _p[1] == '\\\\') ? 1 : 0;"
        }
        "rt_api_path_is_network_path_w" => {
            "const uint16_t *_p = (const uint16_t*)(uintptr_t)c->rcx; c->rax = (_p && _p[0] == '\\\\' && _p[1] == '\\\\') ? 1 : 0;"
        }
        "rt_api_path_is_prefix_a" => {
            "const void *_x = (const void*)(uintptr_t)c->rcx, *_p = (const void*)(uintptr_t)c->rdx; c->rax = (_x && _p && rt_shl_common_prefix(_p, _x, NULL, false) == (int)rt_shl_len(_x, false)) ? 1 : 0;"
        }
        "rt_api_path_is_prefix_w" => {
            "const void *_x = (const void*)(uintptr_t)c->rcx, *_p = (const void*)(uintptr_t)c->rdx; c->rax = (_x && _p && rt_shl_common_prefix(_p, _x, NULL, true) == (int)rt_shl_len(_x, true)) ? 1 : 0;"
        }
        "rt_api_path_common_prefix_a" => {
            "c->rax = (uint32_t)rt_shl_common_prefix((const void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, (void*)(uintptr_t)c->r8, false);"
        }
        "rt_api_path_common_prefix_w" => {
            "c->rax = (uint32_t)rt_shl_common_prefix((const void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, (void*)(uintptr_t)c->r8, true);"
        }
        "rt_api_path_match_spec_a" => {
            "c->rax = rt_shl_match_spec((const void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, false) ? 1 : 0;"
        }
        "rt_api_path_match_spec_w" => {
            "c->rax = rt_shl_match_spec((const void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, true) ? 1 : 0;"
        }
        // Editing in place.
        "rt_api_path_remove_file_spec_a" => {
            "c->rax = rt_shl_remove_file_spec((void*)(uintptr_t)c->rcx, false) ? 1 : 0;"
        }
        "rt_api_path_remove_file_spec_w" => {
            "c->rax = rt_shl_remove_file_spec((void*)(uintptr_t)c->rcx, true) ? 1 : 0;"
        }
        "rt_api_path_remove_extension_a" => {
            "void *_p = (void*)(uintptr_t)c->rcx; if (_p) ((char*)_p)[rt_shl_find_ext(_p, false)] = 0;"
        }
        "rt_api_path_remove_extension_w" => {
            "void *_p = (void*)(uintptr_t)c->rcx; if (_p) ((uint16_t*)_p)[rt_shl_find_ext(_p, true)] = 0;"
        }
        "rt_api_path_rename_extension_a" => {
            "c->rax = rt_shl_rename_ext((void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, false) ? 1 : 0;"
        }
        "rt_api_path_rename_extension_w" => {
            "c->rax = rt_shl_rename_ext((void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, true) ? 1 : 0;"
        }
        "rt_api_path_add_backslash_a" => {
            "c->rax = rt_shl_add_backslash((void*)(uintptr_t)c->rcx, false);"
        }
        "rt_api_path_add_backslash_w" => {
            "c->rax = rt_shl_add_backslash((void*)(uintptr_t)c->rcx, true);"
        }
        "rt_api_path_remove_backslash_a" => {
            "c->rax = rt_shl_remove_backslash((void*)(uintptr_t)c->rcx, false);"
        }
        "rt_api_path_remove_backslash_w" => {
            "c->rax = rt_shl_remove_backslash((void*)(uintptr_t)c->rcx, true);"
        }
        "rt_api_path_strip_path_a" => "rt_shl_strip_path((void*)(uintptr_t)c->rcx, false);",
        "rt_api_path_strip_path_w" => "rt_shl_strip_path((void*)(uintptr_t)c->rcx, true);",
        "rt_api_path_strip_to_root_a" => {
            "c->rax = rt_shl_strip_to_root((void*)(uintptr_t)c->rcx, false) ? 1 : 0;"
        }
        "rt_api_path_strip_to_root_w" => {
            "c->rax = rt_shl_strip_to_root((void*)(uintptr_t)c->rcx, true) ? 1 : 0;"
        }
        "rt_api_path_quote_spaces_a" => {
            "c->rax = rt_shl_quote_spaces((void*)(uintptr_t)c->rcx, false) ? 1 : 0;"
        }
        "rt_api_path_quote_spaces_w" => {
            "c->rax = rt_shl_quote_spaces((void*)(uintptr_t)c->rcx, true) ? 1 : 0;"
        }
        "rt_api_path_unquote_spaces_a" => {
            "c->rax = rt_shl_unquote_spaces((void*)(uintptr_t)c->rcx, false) ? 1 : 0;"
        }
        "rt_api_path_unquote_spaces_w" => {
            "c->rax = rt_shl_unquote_spaces((void*)(uintptr_t)c->rcx, true) ? 1 : 0;"
        }
        "rt_api_path_append_a" => {
            "c->rax = rt_shl_append((void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, false) ? 1 : 0;"
        }
        "rt_api_path_append_w" => {
            "c->rax = rt_shl_append((void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, true) ? 1 : 0;"
        }
        "rt_api_path_combine_a" => {
            "c->rax = rt_shl_combine((void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, (const void*)(uintptr_t)c->r8, false);"
        }
        "rt_api_path_combine_w" => {
            "c->rax = rt_shl_combine((void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, (const void*)(uintptr_t)c->r8, true);"
        }
        "rt_api_path_canonicalize_a" => {
            "c->rax = rt_shl_canonicalize((void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, false) ? 1 : 0;"
        }
        "rt_api_path_canonicalize_w" => {
            "c->rax = rt_shl_canonicalize((void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, true) ? 1 : 0;"
        }
        "rt_api_path_relative_path_to_w" => {
            "c->rax = rt_shl_relative_path_to((uint16_t*)(uintptr_t)c->rcx, (const uint16_t*)(uintptr_t)c->rdx, (uint32_t)c->r8, (const uint16_t*)(uintptr_t)c->r9, (uint32_t)rd64(c->rsp + 0x20)) ? 1 : 0;"
        }
        "rt_api_path_compact_path_ex_w" => {
            "c->rax = rt_shl_compact_path((uint16_t*)(uintptr_t)c->rcx, (const uint16_t*)(uintptr_t)c->rdx, (uint32_t)c->r8) ? 1 : 0;"
        }
        "rt_api_path_unexpand_env_strings_w" => {
            "c->rax = rt_shl_unexpand_env((const uint16_t*)(uintptr_t)c->rcx, (uint16_t*)(uintptr_t)c->rdx, (uint32_t)c->r8) ? 1 : 0;"
        }
        "rt_api_path_create_from_url_w" => {
            "c->rax = rt_shl_path_from_url((const uint16_t*)(uintptr_t)c->rcx, (uint16_t*)(uintptr_t)c->rdx, (uint32_t*)(uintptr_t)c->r8);"
        }
        "rt_api_url_escape_w" => {
            "c->rax = rt_shl_url_escape((const uint16_t*)(uintptr_t)c->rcx, (uint16_t*)(uintptr_t)c->rdx, (uint32_t*)(uintptr_t)c->r8, (uint32_t)c->r9);"
        }
        "rt_api_url_unescape_w" => {
            "c->rax = rt_shl_url_unescape((uint16_t*)(uintptr_t)c->rcx, (uint16_t*)(uintptr_t)c->rdx, (uint32_t*)(uintptr_t)c->r8, (uint32_t)c->r9);"
        }
        // Strings.
        "rt_api_str_cmp_w" => {
            "c->rax = (uint32_t)rt_shl_cmp((const void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, RT_NPOS, false, true);"
        }
        "rt_api_str_cmp_i_w" => {
            "c->rax = (uint32_t)rt_shl_cmp((const void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, RT_NPOS, true, true);"
        }
        "rt_api_str_cmp_n_a" => {
            "int _n = (int)(uint32_t)c->r8; c->rax = (uint32_t)rt_shl_cmp((const void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, _n > 0 ? (size_t)_n : 0, false, false);"
        }
        "rt_api_str_cmp_n_w" => {
            "int _n = (int)(uint32_t)c->r8; c->rax = (uint32_t)rt_shl_cmp((const void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, _n > 0 ? (size_t)_n : 0, false, true);"
        }
        "rt_api_str_cmp_ni_a" => {
            "int _n = (int)(uint32_t)c->r8; c->rax = (uint32_t)rt_shl_cmp((const void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, _n > 0 ? (size_t)_n : 0, true, false);"
        }
        "rt_api_str_cmp_ni_w" => {
            "int _n = (int)(uint32_t)c->r8; c->rax = (uint32_t)rt_shl_cmp((const void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, _n > 0 ? (size_t)_n : 0, true, true);"
        }
        // shortcut: StrChrA compares single bytes, so a DBCS lead/trail pair never matches; fine
        // while ANSI is UTF-8 here, revisit with real code page support.
        "rt_api_str_chr_a" => {
            "const void *_s = (const void*)(uintptr_t)c->rcx; uint32_t _ch = (uint16_t)c->rdx; c->rax = _ch > 0xFFu ? 0 : rt_shl_ptr(_s, rt_shl_chr(_s, _ch, false, false), false);"
        }
        "rt_api_str_chr_w" => {
            "const void *_s = (const void*)(uintptr_t)c->rcx; c->rax = rt_shl_ptr(_s, rt_shl_chr(_s, (uint16_t)c->rdx, false, true), true);"
        }
        "rt_api_str_chr_i_a" => {
            "const void *_s = (const void*)(uintptr_t)c->rcx; uint32_t _ch = (uint16_t)c->rdx; c->rax = _ch > 0xFFu ? 0 : rt_shl_ptr(_s, rt_shl_chr(_s, _ch, true, false), false);"
        }
        "rt_api_str_chr_i_w" => {
            "const void *_s = (const void*)(uintptr_t)c->rcx; c->rax = rt_shl_ptr(_s, rt_shl_chr(_s, (uint16_t)c->rdx, true, true), true);"
        }
        "rt_api_str_rchr_a" => {
            "c->rax = rt_shl_rchr((const void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, (uint8_t)c->r8, false);"
        }
        "rt_api_str_rchr_w" => {
            "c->rax = rt_shl_rchr((const void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, (uint16_t)c->r8, true);"
        }
        "rt_api_str_str_a" => {
            "const void *_s = (const void*)(uintptr_t)c->rcx; c->rax = rt_shl_ptr(_s, rt_shl_str(_s, (const void*)(uintptr_t)c->rdx, false, false), false);"
        }
        "rt_api_str_str_w" => {
            "const void *_s = (const void*)(uintptr_t)c->rcx; c->rax = rt_shl_ptr(_s, rt_shl_str(_s, (const void*)(uintptr_t)c->rdx, false, true), true);"
        }
        "rt_api_str_str_i_a" => {
            "const void *_s = (const void*)(uintptr_t)c->rcx; c->rax = rt_shl_ptr(_s, rt_shl_str(_s, (const void*)(uintptr_t)c->rdx, true, false), false);"
        }
        "rt_api_str_str_i_w" => {
            "const void *_s = (const void*)(uintptr_t)c->rcx; c->rax = rt_shl_ptr(_s, rt_shl_str(_s, (const void*)(uintptr_t)c->rdx, true, true), true);"
        }
        "rt_api_str_dup_a" => "c->rax = rt_shl_dup((const void*)(uintptr_t)c->rcx, false);",
        "rt_api_str_dup_w" => "c->rax = rt_shl_dup((const void*)(uintptr_t)c->rcx, true);",
        // StrToIntExA/W(pszString, dwFlags, piRet), StrToIntA/W(lpSrc)
        "rt_api_str_to_int_ex_a" => {
            "c->rax = rt_shl_str_to_int_ex((const void*)(uintptr_t)c->rcx, (uint32_t)c->rdx, (int32_t*)(uintptr_t)c->r8, false);"
        }
        "rt_api_str_to_int_ex_w" => {
            "c->rax = rt_shl_str_to_int_ex((const void*)(uintptr_t)c->rcx, (uint32_t)c->rdx, (int32_t*)(uintptr_t)c->r8, true);"
        }
        "rt_api_str_to_int_a" => {
            "int32_t _v = 0; rt_shl_str_to_int_ex((const void*)(uintptr_t)c->rcx, 0, &_v, false); c->rax = (uint32_t)_v;"
        }
        "rt_api_str_to_int_w" => {
            "int32_t _v = 0; rt_shl_str_to_int_ex((const void*)(uintptr_t)c->rcx, 0, &_v, true); c->rax = (uint32_t)_v;"
        }
        "rt_api_str_spn_a" => {
            "c->rax = rt_shl_span((const void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, true, false);"
        }
        "rt_api_str_spn_w" => {
            "c->rax = rt_shl_span((const void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, true, true);"
        }
        "rt_api_str_cspn_a" => {
            "c->rax = rt_shl_span((const void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, false, false);"
        }
        "rt_api_str_cspn_w" => {
            "c->rax = rt_shl_span((const void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, false, true);"
        }
        "rt_api_str_cmp_logical_w" => {
            "c->rax = (uint32_t)rt_shl_cmp_logical((const uint16_t*)(uintptr_t)c->rcx, (const uint16_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_str_cmp_ic_a" => {
            "c->rax = (uint32_t)rt_shl_cmp_ic((const void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, false);"
        }
        "rt_api_str_cmp_ic_w" => {
            "c->rax = (uint32_t)rt_shl_cmp_ic((const void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, true);"
        }
        "rt_api_sh_str_dup_a" => {
            "c->rax = rt_shl_sh_str_dup((const void*)(uintptr_t)c->rcx, (uint64_t*)(uintptr_t)c->rdx, false);"
        }
        "rt_api_sh_str_dup_w" => {
            "c->rax = rt_shl_sh_str_dup((const void*)(uintptr_t)c->rcx, (uint64_t*)(uintptr_t)c->rdx, true);"
        }
        // UrlCreateFromPathA/W(pszPath, pszUrl, pcchUrl, dwFlags), UrlIsA/W(pszUrl, UrlIs)
        "rt_api_url_create_from_path_a" => {
            "c->rax = rt_shl_url_from_path((const void*)(uintptr_t)c->rcx, (void*)(uintptr_t)c->rdx, (uint32_t*)(uintptr_t)c->r8, false);"
        }
        "rt_api_url_create_from_path_w" => {
            "c->rax = rt_shl_url_from_path((const void*)(uintptr_t)c->rcx, (void*)(uintptr_t)c->rdx, (uint32_t*)(uintptr_t)c->r8, true);"
        }
        "rt_api_url_is_a" => {
            "c->rax = rt_shl_url_is((const void*)(uintptr_t)c->rcx, (uint32_t)c->rdx, false);"
        }
        "rt_api_url_is_w" => {
            "c->rax = rt_shl_url_is((const void*)(uintptr_t)c->rcx, (uint32_t)c->rdx, true);"
        }
        // StrFormatByteSizeEx(ull, flags, pszBuf, cchBuf): SFBS_FLAGS_ROUND_TO_NEAREST_DISPLAYED_DIGIT 1,
        // SFBS_FLAGS_TRUNCATE_UNDISPLAYED_DECIMAL_DIGITS 2.
        "rt_api_str_format_byte_size_ex" => {
            "uint32_t _f = (uint32_t)c->rdx; uint16_t *_b = (uint16_t*)(uintptr_t)c->r8; uint32_t _cap = (uint32_t)c->r9; if ((_f != 1u && _f != 2u) || !_b || !_cap) { c->rax = RT_E_INVALIDARG; return; } char _s[64]; rt_shl_byte_size_ex((int64_t)c->rcx, _f == 1u, _s, sizeof(_s)); size_t _n = strlen(_s); if (_n + 1 > _cap) { _b[0] = 0; c->rax = RT_E_INSUFFICIENT; return; } for (size_t _i = 0; _i <= _n; _i++) _b[_i] = (uint8_t)_s[_i]; c->rax = 0;"
        }
        "rt_api_str_cpy_w" => {
            "uint16_t *_d = (uint16_t*)(uintptr_t)c->rcx; const uint16_t *_s = (const uint16_t*)(uintptr_t)c->rdx; if (_d && _s) memmove(_d, _s, (rt_shl_len(_s, true) + 1) * 2); c->rax = (uint64_t)(uintptr_t)_d;"
        }
        "rt_api_str_cpy_n_w" => {
            "uint16_t *_d = (uint16_t*)(uintptr_t)c->rcx; if (_d) rt_shl_cpyn(_d, (const void*)(uintptr_t)c->rdx, (int)(uint32_t)c->r8, true); c->rax = (uint64_t)(uintptr_t)_d;"
        }
        "rt_api_str_cat_w" => {
            "uint16_t *_d = (uint16_t*)(uintptr_t)c->rcx; const uint16_t *_s = (const uint16_t*)(uintptr_t)c->rdx; if (_d && _s) memmove(_d + rt_shl_len(_d, true), _s, (rt_shl_len(_s, true) + 1) * 2); c->rax = (uint64_t)(uintptr_t)_d;"
        }
        "rt_api_str_n_cat_a" => {
            "char *_d = (char*)(uintptr_t)c->rcx; if (_d) rt_shl_cpyn(_d + strlen(_d), (const void*)(uintptr_t)c->rdx, (int)(uint32_t)c->r8, false); c->rax = (uint64_t)(uintptr_t)_d;"
        }
        "rt_api_str_n_cat_w" => {
            "uint16_t *_d = (uint16_t*)(uintptr_t)c->rcx; if (_d) rt_shl_cpyn(_d + rt_shl_len(_d, true), (const void*)(uintptr_t)c->rdx, (int)(uint32_t)c->r8, true); c->rax = (uint64_t)(uintptr_t)_d;"
        }
        "rt_api_str_cat_buff_a" => {
            "c->rax = rt_shl_cat_buff((void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, (int)(uint32_t)c->r8, false);"
        }
        "rt_api_str_cat_buff_w" => {
            "c->rax = rt_shl_cat_buff((void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, (int)(uint32_t)c->r8, true);"
        }
        "rt_api_str_trim_a" => {
            "c->rax = rt_shl_trim((void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, false) ? 1 : 0;"
        }
        "rt_api_str_trim_w" => {
            "c->rax = rt_shl_trim((void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, true) ? 1 : 0;"
        }
        "rt_api_str_format_byte_size_a" => {
            "c->rax = rt_shl_format_byte_size((int64_t)(uint32_t)c->rcx, (void*)(uintptr_t)c->rdx, (uint32_t)c->r8, false);"
        }
        "rt_api_str_format_byte_size64_a" => {
            "c->rax = rt_shl_format_byte_size((int64_t)c->rcx, (void*)(uintptr_t)c->rdx, (uint32_t)c->r8, false);"
        }
        "rt_api_str_format_byte_size_w" => {
            "c->rax = rt_shl_format_byte_size((int64_t)c->rcx, (void*)(uintptr_t)c->rdx, (uint32_t)c->r8, true);"
        }
        "rt_api_str_ret_to_buf_w" => {
            "c->rax = rt_shl_strret_to_buf((uint8_t*)(uintptr_t)c->rcx, (const uint8_t*)(uintptr_t)c->rdx, (uint16_t*)(uintptr_t)c->r8, (uint32_t)c->r9);"
        }
        // Colors.
        "rt_api_color_rgb_to_hls" => {
            "rt_shl_rgb_to_hls((uint32_t)c->rcx, (uint16_t*)(uintptr_t)c->rdx, (uint16_t*)(uintptr_t)c->r8, (uint16_t*)(uintptr_t)c->r9);"
        }
        "rt_api_color_hls_to_rgb" => {
            "c->rax = rt_shl_hls_to_rgb((uint16_t)c->rcx, (uint16_t)c->rdx, (uint16_t)c->r8);"
        }
        "rt_api_color_adjust_luma" => {
            "c->rax = rt_shl_adjust_luma((uint32_t)c->rcx, (int)(uint32_t)c->rdx, (uint32_t)c->r8 != 0);"
        }
        // PathCch.
        "rt_api_path_cch_combine_ex" => {
            "c->rax = rt_pcc_combine_ex((uint16_t*)(uintptr_t)c->rcx, (size_t)c->rdx, (const uint16_t*)(uintptr_t)c->r8, (const uint16_t*)(uintptr_t)c->r9, (uint32_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_path_cch_combine" => {
            "c->rax = rt_pcc_combine_ex((uint16_t*)(uintptr_t)c->rcx, (size_t)c->rdx, (const uint16_t*)(uintptr_t)c->r8, (const uint16_t*)(uintptr_t)c->r9, 0);"
        }
        "rt_api_path_cch_append_ex" => {
            "c->rax = rt_pcc_append_ex((uint16_t*)(uintptr_t)c->rcx, (size_t)c->rdx, (const uint16_t*)(uintptr_t)c->r8, (uint32_t)c->r9);"
        }
        "rt_api_path_cch_append" => {
            "c->rax = rt_pcc_append_ex((uint16_t*)(uintptr_t)c->rcx, (size_t)c->rdx, (const uint16_t*)(uintptr_t)c->r8, 0);"
        }
        "rt_api_path_cch_add_backslash_ex" => {
            "c->rax = rt_pcc_add_backslash_ex((uint16_t*)(uintptr_t)c->rcx, (size_t)c->rdx, (uint16_t**)(uintptr_t)c->r8, (size_t*)(uintptr_t)c->r9);"
        }
        "rt_api_path_cch_add_backslash" => {
            "c->rax = rt_pcc_add_backslash_ex((uint16_t*)(uintptr_t)c->rcx, (size_t)c->rdx, NULL, NULL);"
        }
        "rt_api_path_cch_remove_backslash_ex" => {
            "c->rax = rt_pcc_remove_backslash_ex((uint16_t*)(uintptr_t)c->rcx, (size_t)c->rdx, (uint16_t**)(uintptr_t)c->r8, (size_t*)(uintptr_t)c->r9);"
        }
        "rt_api_path_cch_remove_backslash" => {
            "uint16_t *_e; size_t _f; c->rax = rt_pcc_remove_backslash_ex((uint16_t*)(uintptr_t)c->rcx, (size_t)c->rdx, &_e, &_f);"
        }
        "rt_api_path_cch_remove_file_spec" => {
            "c->rax = rt_pcc_remove_file_spec((uint16_t*)(uintptr_t)c->rcx, (size_t)c->rdx);"
        }
        "rt_api_path_cch_find_extension" => {
            "c->rax = rt_pcc_find_extension((const uint16_t*)(uintptr_t)c->rcx, (size_t)c->rdx, (const uint16_t**)(uintptr_t)c->r8);"
        }
        "rt_api_path_cch_add_extension" => {
            "c->rax = rt_pcc_add_extension((uint16_t*)(uintptr_t)c->rcx, (size_t)c->rdx, (const uint16_t*)(uintptr_t)c->r8);"
        }
        "rt_api_path_cch_remove_extension" => {
            "c->rax = rt_pcc_remove_extension((uint16_t*)(uintptr_t)c->rcx, (size_t)c->rdx);"
        }
        "rt_api_path_cch_rename_extension" => {
            "c->rax = rt_pcc_rename_extension((uint16_t*)(uintptr_t)c->rcx, (size_t)c->rdx, (const uint16_t*)(uintptr_t)c->r8);"
        }
        "rt_api_path_cch_canonicalize_ex" => {
            "c->rax = rt_pcc_canonicalize_ex((uint16_t*)(uintptr_t)c->rcx, (size_t)c->rdx, (const uint16_t*)(uintptr_t)c->r8, (uint32_t)c->r9);"
        }
        "rt_api_path_cch_canonicalize" => {
            "c->rax = rt_pcc_canonicalize((uint16_t*)(uintptr_t)c->rcx, (size_t)c->rdx, (const uint16_t*)(uintptr_t)c->r8);"
        }
        "rt_api_path_cch_skip_root" => {
            "c->rax = rt_pcc_skip_root((const uint16_t*)(uintptr_t)c->rcx, (const uint16_t**)(uintptr_t)c->rdx);"
        }
        "rt_api_path_cch_strip_to_root" => {
            "c->rax = rt_pcc_strip_to_root((uint16_t*)(uintptr_t)c->rcx, (size_t)c->rdx);"
        }
        "rt_api_path_cch_strip_prefix" => {
            "c->rax = rt_pcc_strip_prefix((uint16_t*)(uintptr_t)c->rcx, (size_t)c->rdx);"
        }
        "rt_api_path_cch_is_root" => {
            "c->rax = rt_pcc_is_root((const uint16_t*)(uintptr_t)c->rcx) ? 1 : 0;"
        }
        "rt_api_path_alloc_combine" => {
            "c->rax = rt_pcc_alloc_combine((const uint16_t*)(uintptr_t)c->rcx, (const uint16_t*)(uintptr_t)c->rdx, (uint32_t)c->r8, (uint16_t**)(uintptr_t)c->r9);"
        }
        "rt_api_path_alloc_canonicalize" => {
            "c->rax = rt_pcc_alloc_canonicalize((const uint16_t*)(uintptr_t)c->rcx, (uint32_t)c->rdx, (uint16_t**)(uintptr_t)c->r8);"
        }
        _ => return None,
    })
}
