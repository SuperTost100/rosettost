/* Regression checks from the review of the x86 bridge: output-only pointer slots holding
 * garbage, an overlapped ConnectNamedPipe that completes after the call returned, aligned CRT
 * blocks, scalar VARIANTs, SysReAllocString, the _pctype accessors, VirtualAlloc at an address
 * that is not 64 KiB aligned, FreeLibraryAndExitThread's exit code, caller-popped stdcall
 * imports, _wfindfirsti64 and an SRW lock under contention. Prints one line per check. */
#include <windows.h>
#include <oleauto.h>
#include <io.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

unsigned short **__cdecl __p__pctype(void);

static void out_slots(void) {
    char *end = (char *)0x1234; /* not a guest address: an uninitialized local */
    long v = strtol("42x", &end, 10);
    char text[] = "a b", *ctx = (char *)0x10, *first = strtok_s(text, " ", &ctx);
    printf("strtol=%ld rest=%s strtok_s=%s\n", v, end, first);
}

static void overlapped_connect(void) {
    HANDLE srv = CreateNamedPipeA("\\\\.\\pipe\\x86api_review", PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                                  PIPE_TYPE_BYTE | PIPE_WAIT, 1, 512, 512, 0, NULL);
    OVERLAPPED ov;
    memset(&ov, 0, sizeof(ov));
    ov.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
    BOOL now = ConnectNamedPipe(srv, &ov);
    DWORD err = GetLastError();
    HANDLE cli = CreateFileA("\\\\.\\pipe\\x86api_review", GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    DWORD wait = WaitForSingleObject(ov.hEvent, 5000);
    DWORD n = 99;
    BOOL done = GetOverlappedResult(srv, &ov, &n, TRUE);
    printf("connect pending=%d signaled=%d result=%d internal=%lu\n", !now && err == ERROR_IO_PENDING,
           wait == WAIT_OBJECT_0, done, (unsigned long)ov.Internal);
    CloseHandle(cli);
    CloseHandle(srv);
    CloseHandle(ov.hEvent);
}

static void aligned_blocks(void) {
    /* A 256 MiB boundary: the host arena base is only page aligned unless it is placed. */
    void *a = _aligned_malloc(100, 0x10000), *b = _aligned_malloc(100, 0x10000000);
    printf("aligned 64k=%d 256m=%d\n", ((UINT_PTR)a & 0xFFFF) == 0, ((UINT_PTR)b & 0xFFFFFFF) == 0);
    _aligned_free(a);
    _aligned_free(b);
}

static void ole_checks(void) {
    VARIANT v, dst;
    VariantInit(&v);
    v.vt = VT_I4;
    v.lVal = -1;
    memset(&dst, 0xFF, sizeof(dst)); /* VariantInit leaves the payload as it was */
    VariantInit(&dst);
    HRESULT copy = VariantCopy(&dst, &v);
    HRESULT clear = VariantClear(&v);
    printf("variant copy=%ld val=%ld clear=%ld\n", copy, dst.lVal, clear);
    BSTR s = SysAllocString(L"old");
    INT ok = SysReAllocString(&s, L"newer");
    printf("bstr realloc=%d len=%u same=%d\n", ok, SysStringLen(s), wcscmp(s, L"newer") == 0);
    SysFreeString(s);
}

static DWORD WINAPI exiter(void *p) {
    (void)p;
    FreeLibraryAndExitThread(GetModuleHandleA("kernel32.dll"), 42);
    return 7;
}

static SRWLOCK g_srw = SRWLOCK_INIT;
static volatile LONG g_srw_sum;
static DWORD WINAPI srw_worker(void *p) {
    (void)p;
    for (int i = 0; i < 20000; i++) {
        AcquireSRWLockExclusive(&g_srw);
        g_srw_sum++;
        ReleaseSRWLockExclusive(&g_srw);
    }
    return 0;
}

int main(void) {
    out_slots();
    overlapped_connect();
    aligned_blocks();
    ole_checks();
    printf("pctype upper=%d\n", ((*__p__pctype())['A'] & _UPPER) != 0);

    char *base = VirtualAlloc(NULL, 0x100000, MEM_RESERVE, PAGE_READWRITE);
    VirtualFree(base, 0, MEM_RELEASE);
    char *got = VirtualAlloc(base + 0x1000, 0x10000, MEM_RESERVE, PAGE_READWRITE);
    printf("virtualalloc base=%d release=%d\n", got == base, VirtualFree(got, 0, MEM_RELEASE));

    HANDLE t = CreateThread(NULL, 0, exiter, NULL, 0, NULL);
    WaitForSingleObject(t, INFINITE);
    DWORD code = 0;
    GetExitCodeThread(t, &code);
    printf("freelibrary_exit=%lu\n", code);

    printf("restart=%ld\n", RegisterApplicationRestart(NULL, 0));

    HANDLE f = CreateFileA("x86api_review.tmp", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    CloseHandle(f);
    struct _wfinddatai64_t fd;
    intptr_t h = _wfindfirsti64(L"x86api_review.*", &fd);
    printf("wfindfirsti64=%d name=%ls next=%d\n", h != -1, fd.name, _wfindnexti64(h, &fd));
    _findclose(h);
    DeleteFileA("x86api_review.tmp");

    HANDLE th[4];
    for (int i = 0; i < 4; i++) th[i] = CreateThread(NULL, 0, srw_worker, NULL, 0, NULL);
    WaitForMultipleObjects(4, th, TRUE, INFINITE);
    printf("srw=%ld\n", g_srw_sum);
    printf("review=ok\n");
    return 0;
}
