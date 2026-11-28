/* Shared helpers for the glue_* runtime fixtures. They link without a C library, so string and
   memory helpers are written out here. Each check prints "ok <name>" or "FAIL <name>". */
#include <windows.h>

static HANDLE g_out;
static DWORD g_fails;

/* GCC may call memset and memcpy for struct initializers and copies even without a C library
   (GCC 16 does in glue_paths_win64.c), so the fixtures define them. The volatile pointers keep
   GCC from turning these loops back into calls to themselves. */
void *memset(void *d, int v, size_t n) { volatile unsigned char *p = d; while (n--) *p++ = (unsigned char)v; return d; }
void *memcpy(void *d, const void *s, size_t n) {
    volatile unsigned char *p = d; const unsigned char *q = s;
    while (n--) *p++ = *q++;
    return d;
}
static void zero(void *p, DWORD n) { volatile char *c = (volatile char *)p; while (n--) *c++ = 0; }
static DWORD slen(const char *s) { DWORD n = 0; while (s[n]) n++; return n; }
static int seq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
static int wseq(const WCHAR *a, const WCHAR *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
static int wstarts(const WCHAR *s, const WCHAR *prefix) { while (*prefix) if (*s++ != *prefix++) return 0; return 1; }
static int contains(const char *s, const char *needle) {
    for (; *s; s++) { const char *a = s, *b = needle; while (*b && *a == *b) { a++; b++; } if (!*b) return 1; }
    return 0;
}

static void put(const char *s) { DWORD w; WriteFile(g_out, s, slen(s), &w, NULL); }
static void put_num(unsigned long long v) {
    char b[24]; int i = 23; b[i] = 0;
    do { b[--i] = (char)('0' + v % 10); v /= 10; } while (v);
    put(b + i);
}
static void check(const char *name, int ok) {
    put(ok ? "ok " : "FAIL "); put(name); put("\n");
    if (!ok) g_fails++;
}
/* Like check, but prints the value it got when the check fails. */
static void check_num(const char *name, int ok, unsigned long long got) {
    check(name, ok);
    if (!ok) { put("  got "); put_num(got); put("\n"); }
}
static void finish(const char *tag) {
    put(tag); put(g_fails ? "=fail\n" : "=ok\n");
    ExitProcess(g_fails ? 1 : 0);
}
