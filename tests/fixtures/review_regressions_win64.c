#include <windows.h>

void entry(void) {
    /* 1. TerminateProcess with invalid handle must fail instead of exiting. */
    if (TerminateProcess(NULL, 42) != 0) ExitProcess(10);

    /* 2. Two-operand imul overflow check. */
    volatile int a = 0x40000000;
    volatile int b = 4;
    int prod = 0;
    if (!__builtin_mul_overflow(a, b, &prod)) ExitProcess(11);

    /* 3. File sharing check before O_TRUNC + Win32 error codes. */
    char path[256];
    if (GetEnvironmentVariableA("ROSETTOST_SHARE_FILE", path, sizeof(path)) == 0) ExitProcess(12);
    HANDLE h1 = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h1 == INVALID_HANDLE_VALUE) ExitProcess(13);
    DWORD written = 0;
    if (!WriteFile(h1, "safe", 4, &written, NULL) || written != 4) ExitProcess(14);

    /* Conflicting second open must fail with ERROR_SHARING_VIOLATION (32) and NOT truncate. */
    HANDLE h2 = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h2 != INVALID_HANDLE_VALUE) ExitProcess(15);
    if (GetLastError() != 32) ExitProcess(16);
    if (GetFileSize(h1, NULL) != 4) ExitProcess(17);
    CloseHandle(h1);

    /* CREATE_NEW on existing file must fail with ERROR_FILE_EXISTS (80). */
    HANDLE h3 = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h3 != INVALID_HANDLE_VALUE) ExitProcess(18);
    if (GetLastError() != 80) ExitProcess(19);
    DeleteFileA(path);

    /* 4. VirtualAlloc + VirtualFree(ptr, 0, MEM_RELEASE). */
    void *mem = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!mem) ExitProcess(20);
    if (!VirtualFree(mem, 0, MEM_RELEASE)) ExitProcess(21);

    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, "review_regressions=ok\n", 22, &written, NULL);
    ExitProcess(0);
}
