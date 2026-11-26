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
    if (fdwReason == DLL_PROCESS_ATTACH) {
        if (lpReserved == NULL) return FALSE;
        g_init_magic = 0x1337;
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        DWORD written = 0;
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), "detach=ok\n", 10, &written, NULL);
    }
    return TRUE;
}
