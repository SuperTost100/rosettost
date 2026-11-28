/* The main thread ends with ExitThread while a worker keeps running, as some GUI and service
   apps do. Windows sends DLL_THREAD_DETACH for the main thread too (although it never got
   DLL_THREAD_ATTACH), to the DLLs and to the exe's TLS callbacks, while the main thread's TLS
   block is still there. Built with tls_dll.c; the worker prints "tls_main_exit=ok". */
#include "tls_support.h"

__declspec(dllimport) DWORD dll_thread_detaches(void);

__declspec(thread) DWORD t_value = 5;

static volatile DWORD g_main_detached, g_detach_saw_value, g_dll_detaches_seen;

static void WINAPI on_tls(void *module, DWORD reason, void *reserved) {
    (void)module;
    (void)reserved;
    if (reason == DLL_THREAD_DETACH && t_value == 6) {
        g_detach_saw_value = t_value;
        g_dll_detaches_seen = dll_thread_detaches();
        g_main_detached = 1;
    }
}
__attribute__((section(".CRT$XLB"), used)) TLS_CALLBACK g_tls_callback = on_tls;

static DWORD WINAPI worker(void *param) {
    (void)param;
    for (int i = 0; i < 5000 && !g_main_detached; i++) Sleep(1);
    check("main_thread_detach_callback", g_main_detached == 1, g_main_detached);
    check("main_thread_detach_saw_its_block", g_detach_saw_value == 6, g_detach_saw_value);
    check("main_thread_detach_dll_first", g_dll_detaches_seen == 1, g_dll_detaches_seen);
    put(g_fails ? "tls_main_exit=fail\n" : "tls_main_exit=ok\n");
    ExitProcess(g_fails ? 1 : 0);
    return 0;
}

void entry(void) {
    t_value = 6; /* only the main thread's block holds 6 */
    CloseHandle(CreateThread(0, 0, worker, 0, 0, 0));
    ExitThread(0);
}
