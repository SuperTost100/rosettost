#include <windows.h>

static volatile LONG g_count = 0;

static DWORD WINAPI worker(void *arg) {
    (void)arg;
    for (int i = 0; i < 50000; i++) {
        InterlockedIncrement(&g_count);
    }
    return 0;
}

static DWORD WINAPI sleeper(void *arg) {
    (void)arg;
    Sleep(80);
    return 0;
}

void entry(void) {
    HANDLE a = CreateThread(NULL, 0, worker, NULL, 0, NULL);
    HANDLE b = CreateThread(NULL, 0, worker, NULL, 0, NULL);
    if (!a || !b) ExitProcess(1);
    if (WaitForSingleObject(a, INFINITE) != WAIT_OBJECT_0) ExitProcess(2);
    /* Repeat wait on completed handle must still succeed until CloseHandle. */
    if (WaitForSingleObject(a, 0) != WAIT_OBJECT_0) ExitProcess(3);
    if (WaitForSingleObject(b, INFINITE) != WAIT_OBJECT_0) ExitProcess(4);
    CloseHandle(a);
    CloseHandle(b);
    if (g_count != 100000) ExitProcess(5);

    /* Finite timeout on sleeping thread must return WAIT_TIMEOUT (258). */
    HANDLE s = CreateThread(NULL, 0, sleeper, NULL, 0, NULL);
    if (!s) ExitProcess(6);
    if (WaitForSingleObject(s, 5) != WAIT_TIMEOUT) ExitProcess(7);
    if (WaitForSingleObject(s, INFINITE) != WAIT_OBJECT_0) ExitProcess(8);
    CloseHandle(s);

    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD written = 0;
    WriteFile(out, "threads_atomic=100000\n", 22, &written, NULL);
    ExitProcess(0);
}
