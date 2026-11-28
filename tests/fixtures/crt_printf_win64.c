/* msvcrt printf family: every conversion and size prefix against the strings msvcrt.dll prints,
   the return and truncation rules of sprintf, _snprintf, _scprintf, sprintf_s and _snprintf_s,
   wide formatting, and output to stdout/stderr. Built with -fno-builtin so GCC can't fold the
   calls with its own printf rules. */
#include "crt_common.h"
#include <stdarg.h>
#include <math.h>
#include <limits.h>
#include <stdint.h>

static char b[512];

#define FMT(name, want, ...)                                                                  \
    do {                                                                                      \
        int r_ = sprintf(b, __VA_ARGS__);                                                     \
        check_str(name, b, want);                                                             \
        check_int(name " length", r_, (long long)strlen(want));                               \
    } while (0)

static int call_vsnprintf(char *buf, size_t n, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = _vsnprintf(buf, n, fmt, ap);
    va_end(ap);
    return r;
}
static int call_vfprintf(FILE *f, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vfprintf(f, fmt, ap);
    va_end(ap);
    return r;
}

typedef struct { unsigned short Length, MaximumLength; char *Buffer; } AnsiString;

int main(void) {
    FMT("int conversions", "42|-42|3000000000|-2147483648", "%d|%i|%u|%d", 42, -42, 3000000000u, INT_MIN);
    FMT("flags and width", "   42|42   |00042|+42| 42|-0042", "%5d|%-5d|%05d|%+d|% d|%+05d", 42, 42, 42, 42, 42, -42);
    FMT("hex and octal", "ff|FF|0xff|0XFF|010|10|0", "%x|%X|%#x|%#X|%#o|%o|%#x", 255, 255, 255, 255, 8, 8, 0);
    FMT("integer precision", "007||  5|+007  ", "%.3d|%.0d|%3.1d|%-+6.3d", 7, 0, 5, 7);
    FMT("h and hh", "4464|44|65535|1", "%hd|%hhd|%hu|%hhu", 70000, 300, -1, 257);
    FMT("long is 32-bit", "-5|4294967295|1", "%ld|%lu|%ld", -5L, 0xFFFFFFFFul, (long long)0x100000001LL);
    FMT("I64 and ll", "-9000000000|123456789012|123456789ab|-1|18446744073709551615|000abcde",
        "%I64d|%lld|%I64x|%I32d|%I64u|%08I64x", -9000000000LL, 123456789012LL, 0x123456789abLL, -1,
        18446744073709551615ULL, 0xabcdeLL);
    FMT("size_t prefixes", "5000000000|7|-3", "%zu|%Iu|%Id", (size_t)5000000000ULL, (size_t)7, (ptrdiff_t)-3);
    FMT("chars", "A|  B|C  |:", "%c|%3c|%-3c|%c", 'A', 'B', 'C', 0x263A);
    FMT("strings", "hello|     hello|hello     |he|    h", "%s|%10s|%-10s|%.2s|%5.1s", "hello", "hello", "hello", "hello", "hello");
    FMT("wide strings in narrow printf", "wide|w2|w3|n4|x", "%S|%ls|%ws|%hs|%C", L"wide", L"w2", L"w3", "n4", L'x');
    FMT("null strings", "(null)|(null)", "%s|%S", (char *)NULL, (wchar_t *)NULL);
    FMT("pointers", "0000000000001234|ABCDEF1234567890", "%p|%p", (void *)0x1234, (void *)0xABCDEF1234567890ULL);
    FMT("fixed", "3.141590|3.14|     3.142|3.1       |+3.1|3|3.", "%f|%.2f|%10.3f|%-10.1f|%+.1f|%.0f|%#.0f",
        3.14159, 3.14159, 3.14159, 3.14159, 3.14159, 2.6, 3.0);
    FMT("exponent has three digits", "1.234568e+004|1.234568E+004|1.23e-004|0.000000e+000",
        "%e|%E|%.2e|%e", 12345.678, 12345.678, 0.000123, 0.0);
    FMT("general", "0.0001|100000|1e+006|1E-010|123.456|1.00000", "%g|%g|%g|%G|%g|%#g",
        0.0001, 100000.0, 1000000.0, 1e-10, 123.456, 1.0);
    FMT("percent", "  2.3%|%d", "%5.1f%%|%%d", 2.27);
    FMT("star width and precision", "   7|7   |3.14|   abc", "%*d|%-*d|%.*f|%*.*s", 4, 7, 4, 7, 2, 3.14159, 6, 3, "abcdef");
    FMT("zero padded float", "-003.50|+3.5e+000", "%07.2f|%+.1e", -3.5, 3.5);
    {
        double inf = INFINITY, ninf = -INFINITY, qnan;
        unsigned long long qbits = 0x7FF8000000000000ULL, ind_bits = 0xFFF8000000000000ULL;
        double ind;
        memcpy(&qnan, &qbits, 8);
        memcpy(&ind, &ind_bits, 8);
        FMT("msvcrt infinities and NaNs", "1.#INF00|-1.#INF00|1.#QNAN0|-1.#IND00", "%f|%f|%f|%f", inf, ninf, qnan, ind);
    }
    {
        AnsiString s = { 3, 4, "abcd" };
        FMT("counted string", "abc", "%Z", &s);
    }

    /* msvcrt converts to 17 significant digits, rounds that half up and pads with zeros. */
    FMT("msvcrt rounds half up", "3|0.3|-3|4e+000", "%.0f|%.1f|%.0f|%.0e", 2.5, 0.25, -2.5, 3.5);
    FMT("msvcrt prints 17 significant digits", "0.10000000000000001000|99999999999999992000000",
        "%.20f|%.0f", 0.1, 1e23);
    FMT("msvcrt %g", "1.234e-005|1e+023|0.10000000000000001|100", "%g|%g|%.17g|%g", 0.00001234, 1e23, 0.1, 100.0);
    {
        /* Precision is not capped. */
        int r = sprintf(b, "%.100d", 7);
        check_int("%.100d length", r, 100);
        check("%.100d digits", b[0] == '0' && b[98] == '0' && b[99] == '7' && b[100] == 0);
        r = sprintf(b, "%.400f", 1.0);
        check_int("%.400f length", r, 402);
        check("%.400f digits", b[0] == '1' && b[1] == '.' && b[401] == '0');
    }

    /* %n is refused by default, as in the Microsoft CRTs since Visual Studio 2005. */
    {
        int n = 77;
        int r = sprintf(b, "ab%n", &n);
        check_int("%n is refused", r, -1);
        check_int("%n stores nothing", n, 77);
        check_int("%n sets EINVAL", errno, EINVAL);
    }

    /* _snprintf: no terminator when the output exactly fills the buffer, -1 when it overflows. */
    {
        memset(b, 'X', sizeof(b));
        check_int("_snprintf fits", _snprintf(b, 5, "%s", "abc"), 3);
        check_str("_snprintf fits text", b, "abc");
        memset(b, 'X', sizeof(b));
        check_int("_snprintf exact", _snprintf(b, 3, "%s", "abc"), 3);
        check("_snprintf exact has no terminator", memcmp(b, "abcX", 4) == 0);
        memset(b, 'X', sizeof(b));
        check_int("_snprintf overflow", _snprintf(b, 2, "%s", "abc"), -1);
        check("_snprintf overflow keeps count bytes", memcmp(b, "abX", 3) == 0);
        memset(b, 'X', sizeof(b));
        check_int("_vsnprintf overflow", call_vsnprintf(b, 4, "%d", 123456), -1);
        check("_vsnprintf overflow keeps count bytes", memcmp(b, "1234X", 5) == 0);
        check_int("_scprintf counts", _scprintf("%d-%s", 12345, "xy"), 8);
    }

    /* _snprintf_s: _TRUNCATE truncates; a count that doesn't fit the buffer fails with an empty
       buffer. (MinGW builds sprintf_s and _set_invalid_parameter_handler itself for msvcrt.dll,
       so the UCRT fixture covers those.) */
    {
        memset(b, 'X', sizeof(b));
        int r = _snprintf_s(b, 4, 6, "%s", "abcdef");
        check_int("_snprintf_s too small", r, -1);
        check_int("_snprintf_s too small empties", b[0], 0);
        check_int("_snprintf_s sets ERANGE", errno, ERANGE);
        check_int("_snprintf_s _TRUNCATE", _snprintf_s(b, 10, _TRUNCATE, "%s", "abcdefghijkl"), -1);
        check_str("_snprintf_s _TRUNCATE text", b, "abcdefghi");
        check_int("_snprintf_s count", _snprintf_s(b, 10, 3, "%s", "abcdef"), -1);
        check_str("_snprintf_s count text", b, "abc");
        check_int("_snprintf_s fits", _snprintf_s(b, 10, 8, "%s", "abc"), 3);
        check_str("_snprintf_s fits text", b, "abc");
    }

    /* Wide formatting: %s and %c are wide in wide functions, %S and %C narrow. */
    {
        wchar_t w[128];
        int r = _snwprintf(w, 128, L"%s|%S|%d|%c|%C|%hs|%ls|%5.1f", L"wide", "narrow", 5, L'w', 'n', "h", L"l", 2.27);
        check("_snwprintf text", wsame(w, L"wide|narrow|5|w|n|h|l|  2.3"));
        check_int("_snwprintf length", r, 27);
        check_int("_snwprintf overflow", _snwprintf(w, 3, L"%s", L"abcdef"), -1);
        check_int("_scwprintf counts", _scwprintf(L"%d", 123), 3);
    }

    /* Streams: the harness checks these lines on stdout and stderr. */
    check_int("printf returns the length", printf("printf-out %d\n", 7), 13);
    check_int("vfprintf to stderr", call_vfprintf(stderr, "to-stderr %s\n", "ok"), 13);
    check_int("fprintf to stdout", fprintf(stdout, "fprintf-out %03d\n", 5), 16);
    fflush(stdout);
    wprintf(L"wide-out %s %d\n", L"café €", 9);
    fflush(stdout);
    return finish("crt_printf");
}
