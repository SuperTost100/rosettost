/* Delay-loaded imports, built with clang for x86_64-pc-windows-msvc and linked with
   lld-link /delayload:KERNEL32.dll /delayload:tls_dll.dll. Every call into kernel32 and into
   the companion DLL goes through a delay IAT slot, which the translator resolves at startup like
   a normal import, so __delayLoadHelper2 (provided here, as the CRT's delayimp.lib would) must
   never run. puts and exit come from msvcrt as normal imports. Prints "delay_import=ok". */
#include <stdint.h>

#define WINAPI __stdcall
typedef unsigned long DWORD;
typedef void *HANDLE;
typedef int BOOL;

__declspec(dllimport) HANDLE WINAPI GetStdHandle(DWORD which);
__declspec(dllimport) BOOL WINAPI WriteFile(HANDLE h, const void *buf, DWORD n, DWORD *written, void *ov);
__declspec(dllimport) DWORD WINAPI GetCurrentProcessId(void);
__declspec(dllimport) void WINAPI SetLastError(DWORD e);
__declspec(dllimport) DWORD WINAPI GetLastError(void);
__declspec(dllimport) DWORD dll_tls_get(void);
__declspec(dllimport) void dll_tls_add(DWORD v);
__declspec(dllimport) int puts(const char *s);
__declspec(dllimport) void exit(int code);

void *WINAPI __delayLoadHelper2(const void *descriptor, void **iat_slot) {
    (void)descriptor;
    (void)iat_slot;
    puts("delay_helper_reached");
    exit(99);
    return 0;
}

static DWORD g_fails;
static void check(const char *name, int ok) {
    const char *tag = ok ? "ok " : "FAIL ";
    DWORD n = 0, w;
    while (tag[n]) n++;
    WriteFile(GetStdHandle((DWORD)-11), tag, n, &w, 0);
    n = 0;
    while (name[n]) n++;
    WriteFile(GetStdHandle((DWORD)-11), name, n, &w, 0);
    WriteFile(GetStdHandle((DWORD)-11), "\n", 1, &w, 0);
    if (!ok) g_fails++;
}

void entry(void) {
    check("delayed_system_call", GetCurrentProcessId() != 0);
    SetLastError(1234);
    check("delayed_last_error", GetLastError() == 1234);
    check("delayed_dll_call", dll_tls_get() == 7);
    dll_tls_add(5);
    check("delayed_dll_state", dll_tls_get() == 12);
    puts(g_fails ? "delay_import=fail" : "delay_import=ok");
    exit(g_fails ? 1 : 0);
}
