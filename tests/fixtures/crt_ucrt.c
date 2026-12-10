/* The UCRT as an MSVC /MD app sees it, built by clang for x86_64- and aarch64-pc-windows-msvc
   without the Windows SDK: every import is declared here and resolved through crt_ucrt_*.def.
   It does what vcruntime's startup does (_configure_narrow_argv, _initterm, _crt_atexit, exit)
   and checks the __stdio_common_* option rules, UCRT number formatting, scanf, math with
   errno, qsort callbacks, the environment, locale and vcruntime's type_info and exception
   helpers. The harness runs it with one argument, "arg1", and expects exit code 3. */
#include <stdarg.h>

typedef unsigned long long size_t;
typedef long long intptr_t;
typedef unsigned short wchar_t;
typedef struct { void *placeholder; } FILE;

#define IMP __declspec(dllimport)
IMP int _configure_narrow_argv(int mode);
IMP int _initialize_narrow_environment(void);
IMP int *__p___argc(void);
IMP char ***__p___argv(void);
IMP char ***__p__environ(void);
typedef void (*Pvfv)(void);
typedef int (*Pifv)(void);
IMP void _initterm(Pvfv *begin, Pvfv *end);
IMP int _initterm_e(Pifv *begin, Pifv *end);
IMP int _crt_atexit(Pvfv fn);
IMP void exit(int code);
IMP int *_errno(void);
typedef void (*InvalidParamHandler)(const wchar_t *, const wchar_t *, const wchar_t *, unsigned, intptr_t);
IMP InvalidParamHandler _set_invalid_parameter_handler(InvalidParamHandler h);
IMP FILE *__acrt_iob_func(unsigned i);
IMP int __stdio_common_vfprintf(unsigned long long opt, FILE *f, const char *fmt, void *loc, va_list ap);
IMP int __stdio_common_vsprintf(unsigned long long opt, char *buf, size_t n, const char *fmt, void *loc, va_list ap);
IMP int __stdio_common_vsprintf_s(unsigned long long opt, char *buf, size_t n, const char *fmt, void *loc, va_list ap);
IMP int __stdio_common_vsnprintf_s(unsigned long long opt, char *buf, size_t n, size_t max, const char *fmt, void *loc, va_list ap);
IMP int __stdio_common_vswprintf(unsigned long long opt, wchar_t *buf, size_t n, const wchar_t *fmt, void *loc, va_list ap);
IMP int __stdio_common_vsprintf_p(unsigned long long opt, char *buf, size_t n, const char *fmt, void *loc, va_list ap);
IMP int mbstowcs_s(size_t *ret, wchar_t *dst, size_t size, const char *src, size_t count);
IMP int __stdio_common_vsscanf(unsigned long long opt, const char *buf, size_t n, const char *fmt, void *loc, va_list ap);
IMP int sprintf(char *buf, const char *fmt, ...); /* msvcrt.dll: a direct variadic call */
IMP int fflush(FILE *f);
IMP int fputs(const char *s, FILE *f);
IMP int strcmp(const char *a, const char *b);
IMP size_t strlen(const char *s);
IMP int memcmp(const void *a, const void *b, size_t n);
IMP void *memset(void *d, int c, size_t n);
IMP char *getenv(const char *name);
IMP int _dupenv_s(char **buf, size_t *len, const char *name);
IMP void free(void *p);
IMP double strtod(const char *s, char **end);
IMP long strtol(const char *s, char **end, int base);
IMP long long _strtoi64(const char *s, char **end, int base);
IMP double pow(double x, double y);
IMP double sqrt(double x);
IMP double log(double x);
IMP double frexp(double x, int *e);
IMP double ldexp(double x, int e);
IMP double modf(double x, double *ip);
IMP double fmod(double x, double y);
IMP double floor(double x);
IMP double atan2(double y, double x);
IMP long lround(double x);
IMP float sinf(float x);
IMP float sqrtf(float x);
IMP double fma(double x, double y, double z);
IMP short _dclass(double x);
IMP double _jn(int n, double x);
IMP void qsort(void *base, size_t n, size_t size, int (*cmp)(const void *, const void *));
IMP char *setlocale(int cat, const char *name);
IMP size_t mbstowcs(wchar_t *dst, const char *src, size_t n);
IMP size_t mbsrtowcs(wchar_t *dst, const char **src, size_t n, void *state);
IMP size_t wcsrtombs(char *dst, const wchar_t **src, size_t n, void *state);
IMP int ___mb_cur_max_func(void);
IMP long long _time64(long long *t);
IMP int _gmtime64_s(int *tm, const long long *t);
IMP int __std_type_info_compare(const void *a, const void *b);
IMP const char *__std_type_info_name(void *data, void *list);
typedef struct { const char *what; char do_free; } ExceptionData;
IMP void __std_exception_copy(const ExceptionData *from, ExceptionData *to);
IMP void __std_exception_destroy(ExceptionData *data);

int _fltused = 0; /* clang's MSVC target references it when a function uses floating point */

static int g_fails;
static FILE *out(void) { return __acrt_iob_func(1); }
static void check(const char *name, int ok) {
    fputs(ok ? "ok " : "FAIL ", out());
    fputs(name, out());
    fputs("\n", out());
    if (!ok) g_fails++;
}
static int same(const char *a, const char *b) { return strcmp(a, b) == 0; }
static int wsame(const wchar_t *a, const wchar_t *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

/* The inline printf wrappers of the UCRT headers, with their option bits. */
#define LEGACY_NULL 1ull
#define STANDARD 2ull
#define LEGACY_WIDE 4ull
#define THREE_DIGIT 0x10ull
static int printf_(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    int r = __stdio_common_vfprintf(LEGACY_WIDE, out(), fmt, 0, ap);
    va_end(ap); return r;
}
static int vsp(unsigned long long opt, char *buf, size_t n, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    int r = __stdio_common_vsprintf(opt, buf, n, fmt, 0, ap);
    va_end(ap); return r;
}
static int vsp_s(char *buf, size_t n, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    int r = __stdio_common_vsprintf_s(0, buf, n, fmt, 0, ap);
    va_end(ap); return r;
}
static int vsnp_s(char *buf, size_t n, size_t max, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    int r = __stdio_common_vsnprintf_s(0, buf, n, max, fmt, 0, ap);
    va_end(ap); return r;
}
static int vswp(unsigned long long opt, wchar_t *buf, size_t n, const wchar_t *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    int r = __stdio_common_vswprintf(opt, buf, n, fmt, 0, ap);
    va_end(ap); return r;
}
/* _vscprintf_p in the UCRT headers: a positional length query with no buffer. */
static int vscp_p(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    int r = __stdio_common_vsprintf_p(STANDARD, 0, 0, fmt, 0, ap);
    va_end(ap); return r;
}
static int vsp_p(char *buf, size_t n, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    int r = __stdio_common_vsprintf_p(0, buf, n, fmt, 0, ap);
    va_end(ap); return r;
}
static int vss(unsigned long long opt, const char *in, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    int r = __stdio_common_vsscanf(opt, in, (size_t)-1, fmt, 0, ap);
    va_end(ap); return r;
}

static int g_init;
static void init_a(void) { g_init += 1; }
static void init_b(void) { g_init += 10; }
static int init_ok(void) { g_init += 100; return 0; }
static int init_fail(void) { return 5; }
static int init_never(void) { g_init += 1000; return 0; }
static int g_invalid;
static void on_invalid(const wchar_t *e, const wchar_t *f, const wchar_t *file, unsigned line, intptr_t r) {
    (void)e; (void)f; (void)file; (void)line; (void)r;
    g_invalid++;
}
static void at_exit(void) { fputs("ucrt atexit ran\n", out()); }
static int cmp_int(const void *a, const void *b) {
    int x = *(const int *)a, y = *(const int *)b;
    return (x > y) - (x < y);
}

int entry(void) {
    char b[128];
    wchar_t w[64];

    check("_configure_narrow_argv", _configure_narrow_argv(2) == 0);
    check("_initialize_narrow_environment", _initialize_narrow_environment() == 0);
    check("argc", *__p___argc() == 2);
    check("argv[1]", same((*__p___argv())[1], "arg1"));
    check("environ", *__p__environ() != 0);
    Pvfv inits[] = { init_a, 0, init_b };
    _initterm(inits, inits + 3);
    check("_initterm calls each entry", g_init == 11);
    Pifv inits_e[] = { init_ok, init_fail, init_never };
    check("_initterm_e stops at the first failure", _initterm_e(inits_e, inits_e + 3) == 5 && g_init == 111);
    check("_crt_atexit", _crt_atexit(at_exit) == 0);

    /* __stdio_common_vsprintf option rules */
    memset(b, 'X', sizeof(b));
    check("standard snprintf truncates", vsp(STANDARD, b, 5, "%s", "abcdefgh") == 8 && same(b, "abcd"));
    check("standard snprintf counts", vsp(STANDARD, 0, 0, "%d", 123456) == 6);
    memset(b, 'X', sizeof(b));
    check("legacy exact fit has no terminator", vsp(LEGACY_NULL, b, 3, "%s", "abc") == 3 && memcmp(b, "abcX", 4) == 0);
    check("legacy overflow", vsp(LEGACY_NULL, b, 2, "%s", "abc") == -1);
    _set_invalid_parameter_handler(on_invalid);
    memset(b, 'X', sizeof(b));
    check("vsprintf_s too small", vsp_s(b, 4, "%s", "abcd") == -1 && b[0] == 0 && g_invalid == 1 && *_errno() == 34);
    check("vsprintf_s fits", vsp_s(b, 5, "%s", "abcd") == 4 && same(b, "abcd"));
    check("vsnprintf_s _TRUNCATE", vsnp_s(b, 6, (size_t)-1, "%s", "abcdefgh") == -1 && same(b, "abcde"));

    /* UCRT number formatting */
    vsp(STANDARD, b, sizeof(b), "%e|%g|%G", 12345.678, 1e6, 1e-10);
    check("two-digit exponents", same(b, "1.234568e+04|1e+06|1E-10"));
    vsp(STANDARD | THREE_DIGIT, b, sizeof(b), "%e", 12345.678);
    check("three-digit exponent option", same(b, "1.234568e+004"));
    vsp(STANDARD, b, sizeof(b), "%a|%.2a", 1.0, 1.5);
    check("hex floats", same(b, "0x1.0000000000000p+0|0x1.80p+0"));
    {
        unsigned long long ib = 0xFFF8000000000000ull, qb = 0x7FF8000000000000ull;
        double ind, q, inf = 1e308 * 10.0;
        __builtin_memcpy(&ind, &ib, 8);
        __builtin_memcpy(&q, &qb, 8);
        vsp(STANDARD, b, sizeof(b), "%f|%F|%f|%f|%5.1f", inf, inf, ind, q, -inf);
        check("inf and nan", same(b, "inf|INF|-nan(ind)|nan| -inf"));
    }
    vsp(STANDARD, b, sizeof(b), "%lld|%zu|%llx|%-4d|%p", -9000000000ll, (size_t)42, 0xabcdefull, 7, (void *)0x10);
    check("integers", same(b, "-9000000000|42|abcdef|7   |0000000000000010"));
    check("positional arguments need the _p functions", vsp(STANDARD, b, sizeof(b), "%2$s %1$s", "world", "hello") == -1);

    /* A direct variadic call with more arguments than registers: 34 arguments, 26 of them on the
       stack on ARM64. */
    sprintf(b, "%d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d",
            1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28,
            29, 30, 31, 32);
    check("variadic call with stack arguments",
          same(b, "1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31 32"));
    check("positional length query", vscp_p("%2$s-%1$s", "ab", "cde") == 6);
    check("positional printf", vsp_p(b, sizeof(b), "%2$s-%1$s", "ab", "cde") == 6 && same(b, "cde-ab"));
    memset(b, 'X', sizeof(b));
    check("positional printf rejects a zero count", vsp_p(b, 0, "%1$s", "hello") == -1 && b[0] == 'X' && b[1] == 'X');

    /* Wide: the legacy option makes %s wide, the ISO rule makes it narrow. */
    check("wide legacy %s", vswp(LEGACY_WIDE, w, 64, L"%s=%d", L"wide", 5) == 6 && wsame(w, L"wide=5"));
    check("wide ISO %s", vswp(0, w, 64, L"%s|%ls", "narrow", L"wide") == 11 && wsame(w, L"narrow|wide"));

    /* scanf */
    {
        int n = 0;
        char word[8], tiny[2] = { 'z', 'z' };
        check("vsscanf", vss(0, "12 abc", "%d %s", &n, word) == 2 && n == 12 && same(word, "abc"));
        check("secure vsscanf", vss(1, "abc def", "%s %s", word, 8u, tiny, 2u) == 1 && same(word, "abc") && tiny[0] == 0);
    }

    /* numbers and math (math goes through the libm with Windows errno) */
    {
        char *end;
        check("strtod", strtod("2.5e1x", &end) == 25.0);
        check("strtod end", *end == 'x');
        {
            static char spaced[600];
            memset(spaced, ' ', 512);
            spaced[512] = '1';
            spaced[513] = 0;
            check("strtod after 512 spaces", strtod(spaced, &end) == 1.0 && end == spaced + 513);
        }
        check("strtol", strtol("-77", 0, 10) == -77);
        check("_strtoi64", _strtoi64("-9000000000", 0, 10) == -9000000000ll);
        check("pow", pow(2.0, 10.0) == 1024.0);
        *_errno() = 0;
        double r = sqrt(-1.0);
        check("sqrt(-1) sets EDOM", r != r && *_errno() == 33);
        *_errno() = 0;
        log(0.0);
        check("log(0) sets ERANGE", *_errno() == 34);
        int e = 0;
        check("frexp", frexp(12.0, &e) == 0.75);
        check("frexp exponent", e == 4);
        check("ldexp", ldexp(0.75, 4) == 12.0);
        double ip = 0;
        check("modf", modf(3.25, &ip) == 0.25);
        check("modf integer part", ip == 3.0);
        check("fmod", fmod(7.5, 2.0) == 1.5);
        check("floor", floor(-1.5) == -2.0);
        check("atan2", atan2(1.0, 1.0) > 0.785);
        check("lround", lround(2.5) == 3 && lround(-2.5) == -3);
        check("sqrtf", sqrtf(16.0f) == 4.0f);
        check("sinf", sinf(0.0f) == 0.0f);
        check("fma", fma(2.0, 3.0, 1.0) == 7.0);
        check("_dclass", _dclass(1e308 * 10.0) == 1 && _dclass(0.0) == 0 && _dclass(1.0) == -1);
        check("_jn", _jn(0, 0.0) == 1.0);
    }

    {
        int v[] = { 9, -1, 4, 0, 7, 3, 3, -8, 12, 5 };
        qsort(v, 10, sizeof(int), cmp_int);
        int ok = 1;
        for (int i = 1; i < 10; i++) ok &= v[i - 1] <= v[i];
        check("qsort with a guest comparator", ok && v[0] == -8 && v[9] == 12);
    }

    check("getenv", getenv("CRT_UCRT_VAR") && same(getenv("CRT_UCRT_VAR"), "ucrt-value"));
    {
        char *dup = 0;
        size_t len = 0;
        check("_dupenv_s", _dupenv_s(&dup, &len, "crt_ucrt_var") == 0 && dup && same(dup, "ucrt-value") && len == 11);
        free(dup);
    }
    check("UTF-8 locale", setlocale(0, ".UTF8") != 0 && ___mb_cur_max_func() == 4);
    check("UTF-8 mbstowcs", mbstowcs(w, "\xc3\xa9t\xc3\xa9", 64) == 3 && w[0] == 0xE9);
    {
        /* The restartable forms stop before a character that does not fit and leave the source
           pointing at it; only reaching the terminator clears it. */
        static const wchar_t ws[] = { 'A', 0x20AC, 0 };
        const wchar_t *wp = ws;
        char nb[4] = { 'X', 'X', 'X', 'X' };
        check("wcsrtombs stops before a character that does not fit", wcsrtombs(nb, &wp, 2, 0) == 1 && nb[0] == 'A' && wp == ws + 1);
        check("wcsrtombs resumes", wcsrtombs(nb, &wp, 4, 0) == 3 && wp == 0 && (unsigned char)nb[0] == 0xE2);
        static const char ms[] = "A\xf0\x9f\x98\x80";
        const char *mp = ms;
        wchar_t wb[3] = { 1, 1, 1 };
        check("mbsrtowcs stops before a surrogate pair that does not fit", mbsrtowcs(wb, &mp, 2, 0) == 1 && wb[0] == 'A' && mp == ms + 1);
        check("mbsrtowcs resumes", mbsrtowcs(wb, &mp, 3, 0) == 2 && mp == 0 && wb[0] == 0xD83D && wb[1] == 0xDE00);
        mp = "AB";
        check("mbsrtowcs fills the buffer", mbsrtowcs(wb, &mp, 1, 0) == 1 && wb[0] == 'A' && mp != 0 && *mp == 'B');
    }
    {
        size_t got = 0;
        check("mbstowcs_s rejects a zero-size buffer", mbstowcs_s(&got, w, 0, "abc", (size_t)-1) == 22);
    }
    {
        long long t = _time64(0);
        int tm[9];
        long long epoch = 86400;
        check("_time64", t > 1700000000ll);
        check("_gmtime64_s", _gmtime64_s(tm, &epoch) == 0 && tm[3] == 2 && tm[4] == 0 && tm[5] == 70);
    }

    /* vcruntime: type_info names and exception objects */
    {
        /* type_info is { vftable, __std_type_info_data { undecorated, decorated[] } }. */
        static struct { void *vft; const char *undecorated; char decorated[24]; } ta = { 0, 0, ".?AVwidget@ui@@" },
            tb = { 0, 0, ".?AVwidget@ui@@" }, tc = { 0, 0, ".?AUother@@" };
        check("type_info compare", __std_type_info_compare(&ta.undecorated, &tb.undecorated) == 0 &&
                                   __std_type_info_compare(&ta.undecorated, &tc.undecorated) != 0);
        check("type_info name", same(__std_type_info_name(&ta.undecorated, 0), "class ui::widget") &&
                                same(__std_type_info_name(&tc.undecorated, 0), "struct other"));
        ExceptionData from = { "boom", 1 }, to = { 0, 0 };
        __std_exception_copy(&from, &to);
        check("exception copy", to.what && to.what != from.what && same(to.what, "boom") && to.do_free == 1);
        __std_exception_destroy(&to);
        check("exception destroy", to.what == 0 && to.do_free == 0);
    }

    check("printf through __stdio_common_vfprintf", printf_("ucrt %s %d\n", "printf", 42) == 15);
    fputs(g_fails ? "crt_ucrt=fail\n" : "crt_ucrt=ok\n", out());
    fflush(out());
    exit(g_fails ? 1 : 3);
    return 0;
}
