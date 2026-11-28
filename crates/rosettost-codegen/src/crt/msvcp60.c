/* ===================== msvcp60.dll: the Visual C++ 6 std::string =====================
   VC6 apps call msvcp60's explicit instantiation of basic_string<char> but inline the small
   members (c_str, size, the npos and _Nullstr reads), so the object keeps VC6's x64 layout:
     +0  allocator<char> (an empty class, 1 byte, padded)
     +8  char *_Ptr      (NULL for a string that never had a buffer)
     +16 size_t _Len
     +24 size_t _Res     (capacity, not counting the NUL)
   A buffer is _Res + 2 bytes from operator new: _Ptr[-1] is a reference count, then the text and
   its NUL. Copies share a buffer copy-on-write: the count is the number of extra owners, and 255
   (_FROZEN) marks a buffer handed out through operator[], which is never shared again.
   The logic follows VC6's <xstring> (_Tidy, _Copy, _Grow, _Split, _Freeze). Buffers come from
   malloc, which is what the guest's operator new and delete are lowered to, so the guest's own
   inlined code can free them. These run for 64-bit guests only: x86 guests mangle the exports
   differently and never import them. */

typedef struct RtVc6Str {
    uint8_t alloc; /* allocator<char>: empty, never read or written */
    uint8_t pad_[7];
    char *ptr;
    uint64_t len;
    uint64_t res;
} RtVc6Str;
_Static_assert(sizeof(RtVc6Str) == 32, "VC6 basic_string<char> is 32 bytes on x64");

#define RT_VC6_NPOS UINT64_MAX
#define RT_VC6_FROZEN 255u
#define RT_VC6_MIN_SIZE 31u /* VC6 rounds capacities up to at least this: _MIN_SIZE */
#define RT_VC6_MAX_SIZE (UINT64_MAX - 2) /* max_size(): allocator max_size minus two */

/* The data exports npos and _Nullstr's static empty string. */
static const uint64_t g_msvcp60_npos = RT_VC6_NPOS;
static const char g_msvcp60_nullstr = 0;

/* shortcut: VC6 throws length_error (_Xlen) and out_of_range (_Xran) here, and Rosettost can't
   throw a C++ exception from a lowering yet, so the app stops with a message instead. Upgrade
   when lowerings can raise guest C++ exceptions through the eh runtime. */
static void rt_vc6_xlen(void) { rt_trap("std::string: string too long (msvcp60 would throw length_error)"); }
static void rt_vc6_xran(void) { rt_trap("std::string: position out of range (msvcp60 would throw out_of_range)"); }

static inline uint8_t *rt_vc6_ref(const RtVc6Str *s) { return (uint8_t *)s->ptr - 1; }
/* A buffer with other owners: neither unshared (0) nor frozen. */
static inline bool rt_vc6_shared(const RtVc6Str *s) {
    return s->ptr && *rt_vc6_ref(s) != 0 && *rt_vc6_ref(s) != RT_VC6_FROZEN;
}
static inline const char *rt_vc6_cstr(const RtVc6Str *s) { return s->ptr ? s->ptr : &g_msvcp60_nullstr; }

static void rt_vc6_tidy(RtVc6Str *s, bool built) {
    if (built && s->ptr) {
        uint8_t *r = rt_vc6_ref(s);
        if (*r == 0 || *r == RT_VC6_FROZEN) free(r);
        else --*r;
    }
    s->ptr = NULL;
    s->len = 0;
    s->res = 0;
}

static void rt_vc6_eos(RtVc6Str *s, uint64_t n) {
    s->len = n;
    s->ptr[n] = 0;
}

/* Moves the text into a new unshared buffer of capacity n (rounded up to _MIN_SIZE). */
static void rt_vc6_copy(RtVc6Str *s, uint64_t n) {
    uint64_t ns = n | RT_VC6_MIN_SIZE;
    if (RT_VC6_MAX_SIZE < ns) ns = n;
    char *b = malloc(ns + 2);
    if (!b) { /* VC6 retries with the exact size when the rounded-up allocation fails */
        ns = n;
        b = malloc(ns + 2);
        if (!b) rt_trap("std::string: out of memory (std::bad_alloc can't be thrown yet)");
    }
    uint64_t keep = s->len > ns ? ns : s->len;
    if (keep) memcpy(b + 1, s->ptr, keep);
    rt_vc6_tidy(s, true);
    s->ptr = b + 1;
    b[0] = 0;
    s->res = ns;
    rt_vc6_eos(s, keep);
}

/* Makes room for n characters. Returns false when the string is now empty (no copy needed).
   trim lets a small or too-short buffer be replaced instead of kept. */
static bool rt_vc6_grow(RtVc6Str *s, uint64_t n, bool trim) {
    if (RT_VC6_MAX_SIZE < n) rt_vc6_xlen();
    if (rt_vc6_shared(s)) {
        if (n == 0) {
            --*rt_vc6_ref(s);
            rt_vc6_tidy(s, false);
            return false;
        }
        rt_vc6_copy(s, n);
        return true;
    }
    if (n == 0) {
        if (trim) rt_vc6_tidy(s, true);
        else if (s->ptr) rt_vc6_eos(s, 0);
        return false;
    }
    if (trim && (RT_VC6_MIN_SIZE < s->res || s->res < n)) {
        rt_vc6_tidy(s, true);
        rt_vc6_copy(s, n);
    } else if (!trim && s->res < n) {
        rt_vc6_copy(s, n);
    }
    return true;
}

/* VC6 reads the source after _Grow, which may free it when the source is the string's own
   text (s = s.c_str() + 1, s += s.c_str()). Copying such a source first gives the result the
   caller meant instead of reading freed memory. Returns the copy to free, or NULL. */
static char *rt_vc6_detach_src(const RtVc6Str *s, const char **src, uint64_t n) {
    if (!s->ptr || !n || *src < s->ptr - 1 || *src > s->ptr + s->res) return NULL;
    char *t = malloc(n);
    if (!t) rt_trap("std::string: out of memory (std::bad_alloc can't be thrown yet)");
    memcpy(t, *src, n);
    *src = t;
    return t;
}

static void rt_vc6_assign_ptr(RtVc6Str *s, const char *src, uint64_t n) {
    char *t = rt_vc6_detach_src(s, &src, n);
    if (rt_vc6_grow(s, n, true)) {
        memcpy(s->ptr, src, n);
        rt_vc6_eos(s, n);
    }
    free(t);
}

static void rt_vc6_assign_fill(RtVc6Str *s, uint64_t n, char ch) {
    if (n == RT_VC6_NPOS) rt_vc6_xlen();
    if (rt_vc6_grow(s, n, true)) {
        memset(s->ptr, ch, n);
        rt_vc6_eos(s, n);
    }
}

/* Gives the string its own buffer when it shares one, before it is changed in place. */
static void rt_vc6_split(RtVc6Str *s) {
    if (rt_vc6_shared(s)) {
        /* VC6 re-reads the text with strlen; keeping the length also keeps embedded NULs. The
           other owners keep the old buffer alive. */
        char *old = s->ptr;
        uint64_t n = s->len;
        rt_vc6_tidy(s, true);
        rt_vc6_assign_ptr(s, old, n);
    }
}

static void rt_vc6_erase(RtVc6Str *s, uint64_t p0, uint64_t m) {
    if (s->len < p0) rt_vc6_xran();
    rt_vc6_split(s);
    if (s->len - p0 < m) m = s->len - p0;
    if (m) {
        memmove(s->ptr + p0, s->ptr + p0 + m, s->len - p0 - m);
        uint64_t n = s->len - m;
        if (rt_vc6_grow(s, n, false)) rt_vc6_eos(s, n);
    }
}

static void rt_vc6_assign_sub(RtVc6Str *s, const RtVc6Str *x, uint64_t p, uint64_t m) {
    if (x->len < p) rt_vc6_xran();
    uint64_t n = x->len - p;
    if (m < n) n = m;
    if (s == x) {
        rt_vc6_erase(s, p + n, RT_VC6_NPOS);
        rt_vc6_erase(s, 0, p);
    } else if (n && n == x->len && *rt_vc6_ref(x) < RT_VC6_FROZEN - 1) {
        /* The whole string: share its buffer (allocators always compare equal). */
        rt_vc6_tidy(s, true);
        s->ptr = x->ptr;
        s->len = x->len;
        s->res = x->res;
        ++*rt_vc6_ref(s);
    } else if (rt_vc6_grow(s, n, true)) {
        memcpy(s->ptr, rt_vc6_cstr(x) + p, n);
        rt_vc6_eos(s, n);
    }
}

static void rt_vc6_append_ptr(RtVc6Str *s, const char *src, uint64_t m) {
    if (RT_VC6_NPOS - s->len <= m) rt_vc6_xlen();
    uint64_t n = s->len + m;
    char *t = rt_vc6_detach_src(s, &src, m);
    if (m && rt_vc6_grow(s, n, false)) {
        memcpy(s->ptr + s->len, src, m);
        rt_vc6_eos(s, n);
    }
    free(t);
}

static void rt_vc6_append_fill(RtVc6Str *s, uint64_t m, char ch) {
    if (RT_VC6_NPOS - s->len <= m) rt_vc6_xlen();
    uint64_t n = s->len + m;
    if (m && rt_vc6_grow(s, n, false)) {
        memset(s->ptr + s->len, ch, m);
        rt_vc6_eos(s, n);
    }
}

static void rt_vc6_insert(RtVc6Str *s, uint64_t p0, const char *src, uint64_t m) {
    if (s->len < p0) rt_vc6_xran();
    if (RT_VC6_NPOS - s->len <= m) rt_vc6_xlen();
    uint64_t n = s->len + m;
    char *t = rt_vc6_detach_src(s, &src, m);
    if (m && rt_vc6_grow(s, n, false)) {
        memmove(s->ptr + p0 + m, s->ptr + p0, s->len - p0);
        memcpy(s->ptr + p0, src, m);
        rt_vc6_eos(s, n);
    }
    free(t);
}

/* operator[]: past the end (or with no buffer) it returns the shared empty string, as VC6 does.
   Otherwise the buffer is unshared and frozen, since the caller may write through the result. */
static char *rt_vc6_at(RtVc6Str *s, uint64_t p0) {
    if (p0 > s->len || !s->ptr) return (char *)&g_msvcp60_nullstr;
    if (rt_vc6_shared(s)) rt_vc6_grow(s, s->len, false);
    if (!s->ptr) return (char *)&g_msvcp60_nullstr;
    *rt_vc6_ref(s) = RT_VC6_FROZEN;
    return s->ptr + p0;
}

static uint64_t rt_vc6_find(const RtVc6Str *s, const char *pat, uint64_t p) {
    uint64_t n = strlen(pat);
    if (n == 0 && p <= s->len) return p;
    if (p < s->len && n <= s->len - p) {
        const char *base = s->ptr, *end = s->ptr + s->len - n + 1;
        for (const char *v = base + p; v < end; v++) {
            const char *u = memchr(v, pat[0], (size_t)(end - v));
            if (!u) break;
            if (memcmp(u, pat, n) == 0) return (uint64_t)(u - base);
            v = u;
        }
    }
    return RT_VC6_NPOS;
}

/* compare(0, _Len, s, m): memcmp on the common prefix, then the shorter string is smaller. */
static int rt_vc6_compare(const RtVc6Str *s, const char *r, uint64_t m) {
    uint64_t n = s->len < m ? s->len : m;
    int ans = n ? memcmp(s->ptr, r, n) : 0;
    return ans != 0 ? ans : s->len < m ? -1 : s->len == m ? 0 : 1;
}

/* std::_Lockit: msvcp60's single global lock, held while a _Lockit object lives. It is
   recursive, like the Win32 critical section it wraps. */
static pthread_mutex_t g_msvcp60_lock;
static pthread_once_t g_msvcp60_lock_once = PTHREAD_ONCE_INIT;
static void rt_msvcp60_lock_init(void) {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&g_msvcp60_lock, &a);
    pthread_mutexattr_destroy(&a);
}
static void rt_msvcp60_lock(bool take) {
    pthread_once(&g_msvcp60_lock_once, rt_msvcp60_lock_init);
    if (take) pthread_mutex_lock(&g_msvcp60_lock);
    else pthread_mutex_unlock(&g_msvcp60_lock);
}
