/* Companion DLL for tls_static.c (-DWITH_DLL): its own static TLS, TLS index and DllMain that
   counts the thread notifications it gets. */
#include "tls_support.h"

__declspec(thread) DWORD t_dll_value = 7;

static DWORD g_attaches, g_detaches;
static DWORD g_disable_result = 2;

BOOL WINAPI DllMain(void *module, DWORD reason, void *reserved) {
    (void)reserved;
    /* A DLL with static TLS can't turn its thread notifications off. */
    if (reason == DLL_PROCESS_ATTACH) g_disable_result = DisableThreadLibraryCalls(module);
    if (reason == DLL_THREAD_ATTACH) g_attaches++;
    if (reason == DLL_THREAD_DETACH) g_detaches++;
    return 1;
}

__declspec(dllexport) DWORD dll_tls_index(void) { return _tls_index; }
__declspec(dllexport) DWORD dll_tls_get(void) { return t_dll_value; }
__declspec(dllexport) void dll_tls_add(DWORD v) { t_dll_value += v; }
__declspec(dllexport) DWORD dll_thread_attaches(void) { return g_attaches; }
__declspec(dllexport) DWORD dll_thread_detaches(void) { return g_detaches; }
__declspec(dllexport) DWORD dll_disable_result(void) { return g_disable_result; }
