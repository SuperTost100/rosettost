/* A plugin that imports plugin_b_win64.c's DLL, which sits in another folder. */
#include <windows.h>

__declspec(dllimport) int b_value(void);
__declspec(dllexport) int a_value(void) { return b_value() + 2; }

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID reserved) {
    (void)self; (void)reason; (void)reserved;
    return TRUE;
}
