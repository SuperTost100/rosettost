/* What an MSVC C runtime provides for static TLS (its tlssup.c), for fixtures built with clang
   for *-pc-windows-msvc and linked with lld-link /nodefaultlib. Include it once per image: the
   exe and each DLL get their own _tls_index and TLS directory. Also declares the few kernel32
   functions the TLS fixtures call. */
#include <stddef.h>
#include <stdint.h>

#define WINAPI __stdcall
typedef unsigned long DWORD;
typedef void *HANDLE;
typedef int BOOL;
typedef void(WINAPI *TLS_CALLBACK)(void *module, DWORD reason, void *reserved);
typedef DWORD(WINAPI *THREAD_START)(void *param);

__declspec(dllimport) HANDLE WINAPI GetStdHandle(DWORD which);
__declspec(dllimport) BOOL WINAPI WriteFile(HANDLE h, const void *buf, DWORD n, DWORD *written, void *ov);
__declspec(dllimport) void WINAPI ExitProcess(unsigned code);
#ifndef TLS_NO_THREADS
__declspec(dllimport) HANDLE WINAPI CreateThread(void *attrs, size_t stack, THREAD_START start,
                                                 void *param, DWORD flags, DWORD *tid);
__declspec(dllimport) DWORD WINAPI WaitForSingleObject(HANDLE h, DWORD ms);
__declspec(dllimport) BOOL WINAPI CloseHandle(HANDLE h);
__declspec(dllimport) void WINAPI ExitThread(DWORD code);
__declspec(dllimport) void WINAPI Sleep(DWORD ms);
__declspec(dllimport) BOOL WINAPI DisableThreadLibraryCalls(void *module);
#endif

#define DLL_PROCESS_DETACH 0
#define DLL_PROCESS_ATTACH 1
#define DLL_THREAD_ATTACH 2
#define DLL_THREAD_DETACH 3

#if defined(__i386__)
/* MSVC's x86 TLS code reads fs:[__tls_array]: TEB.ThreadLocalStoragePointer is at 0x2C. */
__asm__(".globl __tls_array\n.set __tls_array, 0x2c");
#endif

/* The loader overwrites this with the image's TLS index; the odd start value shows it did. */
DWORD _tls_index = 0x5A5A5A5Au;

__attribute__((section(".tls"))) char _tls_start = 0;
__attribute__((section(".tls$ZZZ"))) char _tls_end = 0;
__attribute__((section(".CRT$XLA"))) TLS_CALLBACK __xl_a = 0;
__attribute__((section(".CRT$XLZ"))) TLS_CALLBACK __xl_z = 0;

/* Zero bytes the loader appends to each thread's copy of the template. */
#define TLS_ZERO_FILL 64u

struct tls_directory {
    uintptr_t start, end, index, callbacks;
    DWORD zero_fill, characteristics;
};
const struct tls_directory _tls_used = {
    (uintptr_t)&_tls_start, (uintptr_t)&_tls_end, (uintptr_t)&_tls_index,
    (uintptr_t)(&__xl_a + 1), TLS_ZERO_FILL, 0,
};

/* TEB.ThreadLocalStoragePointer of the running thread. */
__attribute__((unused)) static void **tls_array(void) {
    void **p;
#if defined(__aarch64__)
    __asm__ volatile("ldr %0, [x18, #0x58]" : "=r"(p));
#elif defined(__x86_64__)
    __asm__ volatile("movq %%gs:0x58, %0" : "=r"(p));
#else
    __asm__ volatile("movl %%fs:0x2c, %0" : "=r"(p));
#endif
    return p;
}

/* This image's block for the running thread, and its zero fill after the template. */
__attribute__((unused)) static unsigned char *tls_block(void) { return (unsigned char *)tls_array()[_tls_index]; }
__attribute__((unused)) static volatile unsigned char *tls_zero_fill(void) {
    return tls_block() + (size_t)(&_tls_end - &_tls_start);
}

static HANDLE g_out;
static DWORD g_fails;

__attribute__((unused)) static DWORD slen(const char *s) { DWORD n = 0; while (s[n]) n++; return n; }
__attribute__((unused)) static void put(const char *s) {
    DWORD w;
    if (!g_out) g_out = GetStdHandle((DWORD)-11); /* STD_OUTPUT_HANDLE, also before the entry point */
    WriteFile(g_out, s, slen(s), &w, 0);
}
__attribute__((unused)) static void put_num(unsigned long long v) {
    char b[24];
    int i = 23;
    b[i] = 0;
    do { b[--i] = (char)('0' + v % 10); v /= 10; } while (v);
    put(b + i);
}
__attribute__((unused)) static void check(const char *name, int ok, unsigned long long got) {
    put(ok ? "ok " : "FAIL ");
    put(name);
    if (!ok) { put(" got "); put_num(got); }
    put("\n");
    if (!ok) g_fails++;
}
