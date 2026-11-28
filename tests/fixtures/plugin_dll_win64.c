/* A plugin that nothing imports: plugin_host_win64.c loads it by name with LoadLibraryExW, the
   way Python loads its .pyd extension modules, so `--load-dll` has to name it. Its DllMain
   turns off thread notifications, and the host checks that a new thread sends it none. */
#include <windows.h>

static volatile LONG g_thread_attaches = 0;
static volatile LONG g_process_attached = 0;

__declspec(dllexport) int plugin_answer(int x) { return x * 2 + g_process_attached; }
__declspec(dllexport) LONG plugin_thread_attaches(void) { return g_thread_attaches; }

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        g_process_attached = 1;
        if (!DisableThreadLibraryCalls(self)) return FALSE;
    } else if (reason == DLL_THREAD_ATTACH) {
        InterlockedIncrement(&g_thread_attaches);
    }
    return TRUE;
}
