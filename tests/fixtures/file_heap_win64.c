#include <windows.h>

typedef int (*op_fn)(int, int);

static int add_scaled(int a, int b) {
    return a * 3 + b;
}

static void write_str(HANDLE h, const char *s) {
    DWORD len = 0;
    while (s[len]) len++;
    DWORD written = 0;
    WriteFile(h, s, len, &written, NULL);
}

void entry(void) {
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);

    /* Test indirect call through a function pointer. */
    volatile op_fn fn = add_scaled;
    int computed = fn(7, 4); /* 25 */
    if (computed != 25) {
        write_str(out, "indirect_fail\n");
        ExitProcess(2);
    }

    /* Test HeapAlloc + HeapFree. */
    HANDLE heap = GetProcessHeap();
    char *buf = (char *)HeapAlloc(heap, HEAP_ZERO_MEMORY, 128);
    if (!buf) ExitProcess(3);

    /* Read target path from environment variable set by test runner. */
    char path[256];
    DWORD env_len = GetEnvironmentVariableA("ROSETTOST_TEST_FILE", path, sizeof(path));
    if (env_len == 0) {
        write_str(out, "env_missing\n");
        ExitProcess(4);
    }

    /* CreateFileA exercises 5th+ Win64 stack arguments (CREATE_ALWAYS = 2). */
    HANDLE f = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        write_str(out, "create_fail\n");
        ExitProcess(5);
    }
    const char *payload = "Rosettost-Win64-FileIO-OK";
    DWORD written = 0;
    WriteFile(f, payload, 25, &written, NULL);
    CloseHandle(f);

    /* Re-open, verify GetFileSize + ReadFile. */
    HANDLE rf = CreateFileA(path, GENERIC_READ, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (rf == INVALID_HANDLE_VALUE) ExitProcess(6);
    DWORD fsize = GetFileSize(rf, NULL);
    DWORD got = 0;
    ReadFile(rf, buf, 64, &got, NULL);
    CloseHandle(rf);

    if (fsize != 25 || got != 25 || buf[0] != 'R' || buf[24] != 'K') {
        write_str(out, "read_mismatch\n");
        ExitProcess(7);
    }

    HeapFree(heap, 0, buf);
    DeleteFileA(path);

    write_str(out, "file_heap_indirect=ok\n");
    ExitProcess(0);
}
