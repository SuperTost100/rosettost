/* Shared helpers for the crt_* fixtures. They link MinGW's full C runtime startup against
   msvcrt.dll and print "ok <check>" or "FAIL <check>" per check, then "<tag>=ok" or "<tag>=fail".
   Reporting uses fputs, so a broken printf shows up as failed checks rather than no output. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <errno.h>

/* MinGW's startup resets the x87 FPU with fninit, which the x64 lifter does not translate yet.
   A no-op _fpreset keeps these fixtures about the C runtime. */
void _fpreset(void) {}

static int g_fails;

static void check(const char *name, int ok) {
    fputs(ok ? "ok " : "FAIL ", stdout);
    fputs(name, stdout);
    fputs("\n", stdout);
    if (!ok) g_fails++;
}
static void check_str(const char *name, const char *got, const char *want) {
    int ok = got && strcmp(got, want) == 0;
    check(name, ok);
    if (!ok) {
        fputs("  got  [", stdout); fputs(got ? got : "(null)", stdout);
        fputs("]\n  want [", stdout); fputs(want, stdout); fputs("]\n", stdout);
    }
}
static void put_int(long long v) {
    char b[32]; int i = 31; int neg = v < 0; unsigned long long u = neg ? 0ULL - (unsigned long long)v : (unsigned long long)v;
    b[i] = 0;
    do { b[--i] = (char)('0' + u % 10); u /= 10; } while (u);
    if (neg) b[--i] = '-';
    fputs(b + i, stdout);
}
static void check_int(const char *name, long long got, long long want) {
    check(name, got == want);
    if (got != want) { fputs("  got ", stdout); put_int(got); fputs(" want ", stdout); put_int(want); fputs("\n", stdout); }
}
static int wsame(const wchar_t *a, const wchar_t *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}
static int finish(const char *tag) {
    fputs(tag, stdout);
    fputs(g_fails ? "=fail\n" : "=ok\n", stdout);
    fflush(stdout);
    return g_fails ? 1 : 0;
}
