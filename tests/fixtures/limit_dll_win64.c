/* A companion DLL that is Go code (-DGO_DLL: it carries Go's build information record) or
   packed (-DPACKED_DLL: its entry point is in a UPX1 section), and the program that imports it
   (-DHOST). Rosettost must refuse the program with the packed DLL and name the DLL, and
   translate the one with the Go DLL resumable. */
#include <windows.h>

#ifdef HOST
__declspec(dllimport) int limit_value(void);
void entry(void) {
    ExitProcess((UINT)limit_value());
}
#else
#ifdef GO_DLL
__attribute__((used, aligned(16))) static const char go_buildinfo[32] = "\xff Go buildinf:\x08\x02";
#define ENTRY_SECTION
#else
#define ENTRY_SECTION __attribute__((section("UPX1")))
#endif
__declspec(dllexport) int limit_value(void) { return 3; }
ENTRY_SECTION BOOL WINAPI dll_entry(HINSTANCE h, DWORD reason, LPVOID reserved) {
    (void)h; (void)reason; (void)reserved;
    return TRUE;
}
#endif
