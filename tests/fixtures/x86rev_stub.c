/* --allow-stubs: a cdecl C-runtime stub keeps working, a stdcall stub with an unknown argument
 * count traps instead of guessing how much stack to pop. */
#include <windows.h>
#include <malloc.h>

/* Neither import has an x86 lowering, so --allow-stubs stubs both. */

static void ws(const char *s) {
    DWORD n = 0, w = 0;
    while (s[n]) n++;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, n, &w, NULL);
}

void WINAPI entry(void) {
    ws(_heapwalk(NULL) == 0 ? "crt_stub=0\n" : "crt_stub=?\n");
    FILETIME idle, kernel, user;
    GetSystemTimes(&idle, &kernel, &user);
    ws("survived\n");
    ExitProcess(0);
}
