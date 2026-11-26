#include <stdint.h>
#include <windows.h>

static int g_init_magic = 0;

__declspec(dllexport) int g_exported_counter = 41;

__declspec(dllexport) int helper_add(int a, int b) {
    return a + b;
}

__declspec(dllexport) int helper_read_magic(void) {
    return g_init_magic;
}

__declspec(dllexport) int helper_bump_counter(int delta) {
    g_exported_counter += delta;
    return g_exported_counter;
}

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpReserved) {
    (void)hinstDLL;
    (void)lpReserved;
    if (fdwReason == DLL_PROCESS_ATTACH) {
        g_init_magic = 0x1337;
    }
    return TRUE;
}
