/* An x86 program that resolves stdcall APIs with GetProcAddress instead of importing them. The
   sentinel GetProcAddress returns has to pop the stdcall arguments, as the API would, so ESP is
   the same before and after each call. lstrlenA shares the C runtime's strlen lowering, whose
   adapter leaves its arguments; SetLastError's adapter pops its own. Neither is imported, so
   only the GetProcAddress name discovery reaches them. */
#include <windows.h>
#include <stdio.h>

typedef int(WINAPI *LenFn)(LPCSTR);
typedef void(WINAPI *SetErrFn)(DWORD);

static __attribute__((noinline)) int esp_delta_len(LenFn f, int *n) {
    unsigned before, after;
    __asm__ volatile("movl %%esp, %0" : "=r"(before));
    *n = f("abcd");
    __asm__ volatile("movl %%esp, %0" : "=r"(after));
    return (int)(before - after);
}

static __attribute__((noinline)) int esp_delta_set_error(SetErrFn f) {
    unsigned before, after;
    __asm__ volatile("movl %%esp, %0" : "=r"(before));
    f(1234);
    __asm__ volatile("movl %%esp, %0" : "=r"(after));
    return (int)(before - after);
}

int main(void) {
    HMODULE k = GetModuleHandleA("kernel32.dll");
    LenFn len = (LenFn)GetProcAddress(k, "lstrlenA");
    SetErrFn sl = (SetErrFn)GetProcAddress(k, "SetLastError");
    if (!len || !sl) {
        printf("missing lstrlenA=%d SetLastError=%d\n", len != NULL, sl != NULL);
        return 2;
    }
    int n = 0;
    int d1 = esp_delta_len(len, &n);
    int d2 = esp_delta_set_error(sl);
    DWORD err = GetLastError();
    printf("lstrlenA=%d esp=%d set_error=%lu esp=%d\n", n, d1, err, d2);
    /* A system DLL other than kernel32 has a module handle of its own, which an x86 guest
       must get as a 32-bit value it can pass back: msvcrt is imported, ws2_32 only named. */
    HMODULE crt = GetModuleHandleA("msvcrt.dll");
    HMODULE ws = LoadLibraryA("ws2_32.dll");
    typedef int(WINAPI *StartupFn)(WORD, void *);
    StartupFn startup = ws ? (StartupFn)GetProcAddress(ws, "WSAStartup") : NULL;
    static char wsa[512];
    int ws_ok = crt && ws && crt != ws && crt != k && startup && startup(0x0202, wsa) == 0
                && GetModuleHandleA("ws2_32") == ws && GetProcAddress(ws, "lstrlenA") == NULL;
    printf("system_dll_handles=%s\n", ws_ok ? "ok" : "fail");
    return d1 == 0 && d2 == 0 && err == 1234 && ws_ok ? 0 : 1;
}
