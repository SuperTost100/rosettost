/* msvcrt scanf family: conversions, widths, scansets, suppression, %n, size prefixes, the
   return values for matching and input failures, wide input, and scanf on stdin (the harness
   feeds "77 stdin-word"). */
#include "crt_common.h"
#include <math.h>
#include <io.h>
#include <fcntl.h>
#include <process.h>
#include <windows.h>

static volatile int g_watchdog_done;
static unsigned __stdcall watchdog(void *arg) {
    (void)arg;
    for (int i = 0; i < 100 && !g_watchdog_done; i++) Sleep(100);
    if (!g_watchdog_done) {
        fputs("FAIL fscanf blocked past its field width\n", stdout);
        fflush(stdout);
        ExitProcess(1);
    }
    return 0;
}

int main(void) {
    int a = 0, b2 = 0, c = 0, d = 0, n = 0;
    double e = 0;
    char s[64], s2[64];
    char ch = 0;

    check_int("mixed conversions", sscanf("42 -7 0x1f 077 3.5 hello world", "%d %i %i %i %lf %s %c", &a, &b2, &c, &d, &e, s, &ch), 7);
    check("mixed values", a == 42 && b2 == -7 && c == 31 && d == 63 && e == 3.5 && strcmp(s, "hello") == 0 && ch == 'w');

    n = -1;
    check_int("scanset and number", sscanf("abc123def", "%[a-z]%d%s", s, &a, s2), 3);
    check("scanset values", strcmp(s, "abc") == 0 && a == 123 && strcmp(s2, "def") == 0);
    check_int("widths", sscanf("  12345", "%3d%d", &a, &b2), 2);
    check("width values", a == 123 && b2 == 45);
    check_int("literals and %n", sscanf("x=10,y=20", "x=%d,y=%d%n", &a, &b2, &n), 2);
    check("literal values", a == 10 && b2 == 20 && n == 9);
    check_int("empty input is EOF", sscanf("", "%d", &a), -1);
    check_int("blank input is EOF", sscanf("   ", "%d", &a), -1);
    check_int("matching failure", sscanf("abc", "%d", &a), 0);
    check_int("input ends early", sscanf("12", "%d %d", &a, &b2), 1);
    check_int("suppressed field", sscanf("10 20", "%*d %d", &a), 1);
    check_int("suppressed value", a, 20);
    check_int("negated scanset", sscanf("[abc]", "[%[^]]]", s), 1);
    check_str("negated scanset value", s, "abc");
    check_int("range scanset", sscanf("deadBEEF!", "%[a-fA-F]", s), 1);
    check_str("range scanset value", s, "deadBEEF");

    {
        float f = 0;
        double d1 = 0, d2 = 0;
        check_int("floats", sscanf("1e3 -2.5e-2 inf", "%f %lf %lf", &f, &d1, &d2), 3);
        check("float values", f == 1000.0f && d1 == -0.025 && isinf(d2));
    }
    {
        unsigned u = 0;
        unsigned long long u64 = 0;
        signed char c8 = 0;
        short h = 0;
        check_int("size prefixes", sscanf("ff 18446744073709551615 -1 -300", "%x %I64u %hhd %hd", &u, &u64, &c8, &h), 4);
        check("size prefix values", u == 255 && u64 == 18446744073709551615ULL && c8 == -1 && h == -300);
    }
    {
        long l = 0;
        long long ll = 0;
        check_int("l and ll", sscanf("-2147483648 -9000000000", "%ld %lld", &l, &ll), 2);
        check("l and ll values", l == -2147483647L - 1 && ll == -9000000000LL);
    }
    {
        char c3[4] = { 'x', 'x', 'x', 'x' };
        check_int("%c width", sscanf("abc", "%3c", c3), 1);
        check("%c width stores no terminator", memcmp(c3, "abcx", 4) == 0);
    }
    {
        char big[8], small[2] = { 'z', 'z' };
        int r = sscanf_s("abc def", "%s %s", big, (unsigned)sizeof(big), small, (unsigned)sizeof(small));
        check_int("sscanf_s stops at a small buffer", r, 1);
        check("sscanf_s values", strcmp(big, "abc") == 0 && small[0] == 0);
    }
    {
        int wa = 0;
        wchar_t ws[32], wc = 0;
        check_int("swscanf", swscanf(L"12 wide W", L"%d %s %c", &wa, ws, &wc), 3);
        check("swscanf values", wa == 12 && wsame(ws, L"wide") && wc == L'W');
        char ns[16];
        check_int("swscanf %S stores narrow", swscanf(L"né", L"%S", ns), 1);
        check_str("swscanf %S value", ns, "n\xc3\xa9");
    }
    {
        FILE *f = fopen("crt_scanf_input.txt", "w+");
        check("fopen scratch file", f != NULL);
        if (f) {
            fputs("3 apples 4.5\n", f);
            rewind(f);
            int cnt = 0;
            double w = 0;
            check_int("fscanf", fscanf(f, "%d %s %lf", &cnt, s, &w), 3);
            check("fscanf values", cnt == 3 && strcmp(s, "apples") == 0 && w == 4.5);
            check_int("fscanf at end is EOF", fscanf(f, "%d", &cnt), -1);
            fclose(f);
            remove("crt_scanf_input.txt");
        }
    }
    {
        /* A field width ends the read: with "12" in a pipe whose writer stays open, %2d must not
           wait for a third byte. The watchdog turns a hang into a failure. */
        _beginthreadex(NULL, 0, watchdog, NULL, 0, NULL);
        int fds[2];
        check_int("_pipe", _pipe(fds, 64, _O_BINARY), 0);
        _write(fds[1], "12", 2);
        FILE *r = _fdopen(fds[0], "rb");
        int v = 0;
        check_int("fscanf stops at the field width", r ? fscanf(r, "%2d", &v) : -9, 1);
        check_int("fscanf width value", v, 12);
        g_watchdog_done = 1;
        _close(fds[1]);
        if (r) fclose(r);
    }
    check_int("scanf from stdin", scanf("%d %s", &a, s), 2);
    check("scanf values", a == 77 && strcmp(s, "stdin-word") == 0);
    return finish("crt_scanf");
}
