/* x86 adapters for VirtualProtect, VirtualAllocEx, ResumeThread and GetOverlappedResult: each
 * pops its own stdcall arguments and returns what the 32-bit memory and I/O model can honestly
 * report. Also: committing a reserved range again after committing its first page, and
 * GetApplicationRestartSettings with a buffer on the stack (its size is passed by pointer). */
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

/* VirtualAllocEx in this process allocates guest memory; the dynamic code policy refuses an
   executable one, and another process's handle is refused. */
__attribute__((noinline)) int alloc_ex(int x) {
    volatile int keep = x;
    char *p = VirtualAllocEx(GetCurrentProcess(), NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (p) p[0] = 'w';
    int rw = p && p[0] == 'w' && VirtualFree(p, 0, MEM_RELEASE);
    SetLastError(0);
    int exec = !VirtualAllocEx(GetCurrentProcess(), NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE) && GetLastError() == ERROR_DYNAMIC_CODE_BLOCKED;
    SetLastError(0);
    int other = !VirtualAllocEx((HANDLE)(ULONG_PTR)0x1234, NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE) && GetLastError() == ERROR_ACCESS_DENIED;
    return keep * 1000 + rw * 100 + exec * 10 + other;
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

__attribute__((noinline)) int recommit(int x) {
    volatile int keep = x;
    char *p = VirtualAlloc(NULL, 0x2000, MEM_RESERVE, PAGE_READWRITE);
    BOOL first = VirtualAlloc(p, 0x1000, MEM_COMMIT, PAGE_READWRITE) == p;
    BOOL both = VirtualAlloc(p, 0x2000, MEM_COMMIT, PAGE_READWRITE) == p;
    MEMORY_BASIC_INFORMATION mbi;
    BOOL one = VirtualQuery(p, &mbi, sizeof(mbi)) == sizeof(mbi) && mbi.State == MEM_COMMIT
               && mbi.RegionSize == 0x2000;
    p[0x1fff] = 1;
    return keep * 1000 + first * 100 + both * 10 + one;
}

__attribute__((noinline)) int restart(int x) {
    volatile int keep = x;
    WCHAR cmd[64];
    DWORD n = 64, flags = 0;
    HRESULT hr = GetApplicationRestartSettings(GetCurrentProcess(), cmd, &n, &flags);
    return keep * 10 + (hr == (HRESULT)0x80070490);
}

void WINAPI entry(void) {
    ws("protect=");
    wi(protect(3));
    ws(" alloc_ex=");
    wi(alloc_ex(8));
    ws(" resume=");
    wi(resume(4));
    ws(" overlapped=");
    wi(overlapped(5));
    ws(" recommit=");
    wi(recommit(6));
    ws(" restart=");
    wi(restart(7));
    ws("\n");
    ExitProcess(0);
}
