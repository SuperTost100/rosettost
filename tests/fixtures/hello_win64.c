#include <windows.h>

static int fib(int n) {
    if (n <= 1) return n;
    int a = 0, b = 1;
    for (int i = 2; i <= n; i++) {
        int next = a + b;
        a = b;
        b = next;
    }
    return b;
}

static void write_str(HANDLE h, const char *s) {
    DWORD len = 0;
    while (s[len]) len++;
    DWORD written = 0;
    WriteFile(h, s, len, &written, NULL);
}

static void write_u64(HANDLE h, unsigned long long v) {
    char buf[32];
    int i = 0;
    if (v == 0) {
        buf[i++] = '0';
    } else {
        while (v > 0) {
            buf[i++] = (char)('0' + (v % 10));
            v /= 10;
        }
    }
    char rev[32];
    for (int j = 0; j < i; j++) rev[j] = buf[i - 1 - j];
    DWORD written = 0;
    WriteFile(h, rev, (DWORD)i, &written, NULL);
}

void entry(void) {
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    write_str(out, "Hello from Windows x64 via Rosettost!\n");

    int f10 = fib(10); /* 55 */
    write_str(out, "fib(10)=");
    write_u64(out, (unsigned long long)f10);
    write_str(out, "\n");

    ULONGLONG t0 = GetTickCount64();
    Sleep(5);
    ULONGLONG t1 = GetTickCount64();
    if (t1 >= t0) {
        write_str(out, "timer=ok\n");
    }

    DWORD pid = GetCurrentProcessId();
    if (pid > 0) {
        write_str(out, "pid=ok\n");
    }

    ExitProcess((UINT)(f10 - 55));
}
