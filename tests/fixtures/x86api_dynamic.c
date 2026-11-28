/* An x86 program that resolves stdcall APIs with GetProcAddress instead of importing them. The
   sentinel GetProcAddress returns has to pop the stdcall arguments, as the API would, so ESP is
   the same before and after each call. lstrlenA shares the C runtime's strlen lowering, whose
   adapter leaves its arguments; Sleep's adapter pops its own. */
#include <windows.h>
#include <stdio.h>

typedef int(WINAPI *LenFn)(LPCSTR);
typedef void(WINAPI *SleepFn)(DWORD);

static __attribute__((noinline)) int esp_delta_len(LenFn f, int *n) {
    unsigned before, after;
    __asm__ volatile("movl %%esp, %0" : "=r"(before));
    *n = f("abcd");
    __asm__ volatile("movl %%esp, %0" : "=r"(after));
    return (int)(before - after);
}

static __attribute__((noinline)) int esp_delta_sleep(SleepFn f) {
    unsigned before, after;
    __asm__ volatile("movl %%esp, %0" : "=r"(before));
    f(0);
    __asm__ volatile("movl %%esp, %0" : "=r"(after));
    return (int)(before - after);
}

int main(void) {
    HMODULE k = GetModuleHandleA("kernel32.dll");
    LenFn len = (LenFn)GetProcAddress(k, "lstrlenA");
    SleepFn sl = (SleepFn)GetProcAddress(k, "Sleep");
    int n = 0;
    int d1 = len ? esp_delta_len(len, &n) : 99;
    int d2 = sl ? esp_delta_sleep(sl) : 99;
    printf("lstrlenA=%d esp=%d sleep_esp=%d\n", n, d1, d2);
    return 0;
}
