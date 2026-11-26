/* --allow-stubs: a cdecl C-runtime stub keeps working, a stdcall stub with an unknown argument
 * count traps instead of guessing how much stack to pop. */
#include <windows.h>

int __cdecl _getpid(void);

static void ws(const char *s) {
    DWORD n = 0, w = 0;
    while (s[n]) n++;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, n, &w, NULL);
}

void WINAPI entry(void) {
    ws(_getpid() == 0 ? "crt_stub=0\n" : "crt_stub=?\n");
    DWORD_PTR proc = 0, sys = 0;
    GetProcessAffinityMask(GetCurrentProcess(), &proc, &sys);
    ws("survived\n");
    ExitProcess(0);
}
