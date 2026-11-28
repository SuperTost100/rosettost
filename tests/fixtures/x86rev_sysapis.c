/* x86 adapters for VirtualProtect, ResumeThread and GetOverlappedResult: each pops its own
 * stdcall arguments and returns what the 32-bit memory and I/O model can honestly report. */
#define _WIN32_WINNT 0x0600
#include <windows.h>

static void ws(const char *s) {
    DWORD n = 0, w = 0;
    while (s[n]) n++;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, n, &w, NULL);
}
static void wi(int v) {
    char b[16];
    int i = 15;
    b[i] = 0;
    unsigned u = v < 0 ? -(unsigned)v : (unsigned)v;
    do { b[--i] = (char)('0' + u % 10); u /= 10; } while (u);
    if (v < 0) b[--i] = '-';
    ws(b + i);
}

static char g_page[64];

__attribute__((noinline)) int protect(int x) {
    volatile int keep = x;
    DWORD old = 0;
    BOOL ok = VirtualProtect(g_page, sizeof(g_page), PAGE_READONLY, &old);
    BOOL no_old = VirtualProtect(g_page, sizeof(g_page), PAGE_READWRITE, NULL);
    g_page[0] = 'w'; /* the x86 arena stays writable */
    return keep * 1000 + ok * 100 + (old == PAGE_READWRITE) * 10 + (!no_old && GetLastError() == ERROR_NOACCESS);
}

__attribute__((noinline)) int resume(int x) {
    volatile int keep = x;
    DWORD prev = ResumeThread(GetCurrentThread());
    return keep * 10 + (prev == 0);
}

__attribute__((noinline)) int overlapped(int x) {
    volatile int keep = x;
    HANDLE f = CreateFileA("ov.txt", GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD put = 0, got = 0, done = 0;
    WriteFile(f, "hello", 5, &put, NULL);
    char buf[8] = {0};
    OVERLAPPED ov;
    for (unsigned i = 0; i < sizeof(ov); i++) ((char *)&ov)[i] = 0;
    ov.Offset = 1;
    BOOL rd = ReadFile(f, buf, 4, &got, &ov);
    BOOL res = GetOverlappedResult(f, &ov, &done, TRUE);
    CloseHandle(f);
    DeleteFileA("ov.txt");
    return keep * 1000 + rd * 100 + res * 10 + (done == 4 && buf[0] == 'e' && buf[3] == 'o');
}

void WINAPI entry(void) {
    ws("protect=");
    wi(protect(3));
    ws(" resume=");
    wi(resume(4));
    ws(" overlapped=");
    wi(overlapped(5));
    ws("\n");
    ExitProcess(0);
}
