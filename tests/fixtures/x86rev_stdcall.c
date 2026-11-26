/* stdcall imports whose x86 adapter is shared with other APIs (rt_api_return_*, rt_api_crt_*):
 * the call site must pop their arguments, for direct, indirect and tail calls alike. */
#define _WIN32_WINNT 0x0600
#include <windows.h>

static void ws(const char *s) {
    DWORD n = 0, w = 0;
    while (s[n]) n++;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, n, &w, NULL);
}
static void wi(int v) {
    char b[16];
    int i = 15;
    b[i] = 0;
    unsigned u = v < 0 ? -(unsigned)v : (unsigned)v;
    do { b[--i] = (char)('0' + u % 10); u /= 10; } while (u);
    if (v < 0) b[--i] = '-';
    ws(b + i);
}

__attribute__((noinline)) int f(int x) {
    volatile int loc = x * 3;
    SetUnhandledExceptionFilter(NULL);
    IsValidCodePage(65001);
    return loc + 1;
}
__attribute__((noinline)) int g(int x) {
    volatile int keep = x + 100;
    int r = f(x);
    return r + keep;
}
/* Indirect call through a pointer loaded from the IAT. */
__attribute__((noinline)) int via_ptr(BOOL(WINAPI *volatile p)(UINT), int x) {
    volatile int keep = x;
    int ok = p(65001);
    return keep * 10 + ok;
}
/* Tail call: gcc emits `jmp [__imp__IsValidCodePage@4]`. */
__attribute__((noinline)) BOOL WINAPI tail(UINT cp) { return IsValidCodePage(cp); }
__attribute__((noinline)) int via_tail(int x) {
    volatile int keep = x;
    int ok = tail(65001);
    return keep * 10 + ok;
}
__attribute__((noinline)) int lstr(const char *s) {
    volatile int keep = 5;
    int n = lstrlenA(s);
    return keep * 10 + n;
}

/* HeapCreate and FlsAlloc share zero-argument adapters with GetProcessHeap and TlsAlloc. */
__attribute__((noinline)) int heaps(int x) {
    volatile int keep = x;
    HANDLE h = HeapCreate(0, 0, 0);
    DWORD slot = FlsAlloc(NULL);
    return keep * 10 + (h != NULL) + (slot != FLS_OUT_OF_INDEXES);
}

void WINAPI entry(void) {
    ws("seh2=");
    wi(g(10));
    ws(" ptr=");
    wi(via_ptr(IsValidCodePage, 7));
    ws(" tail=");
    wi(via_tail(8));
    ws(" lstrlen=");
    wi(lstr("abcd"));
    ws(" heap=");
    wi(heaps(9));
    /* GetCurrentProcess is 0xFFFFFFFF in the guest; TerminateProcess must exit with 7. */
    ws(" terminate=7\n");
    TerminateProcess(GetCurrentProcess(), 7);
    ws("terminate returned\n");
    ExitProcess(0);
}
