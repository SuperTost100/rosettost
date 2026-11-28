/* The DLL plugin_a_win64.c imports. Both are named with --load-dll, from different folders. */
#include <windows.h>

__declspec(dllexport) int b_value(void) { return 40; }

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID reserved) {
    (void)self; (void)reason; (void)reserved;
    return TRUE;
}
