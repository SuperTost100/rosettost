#include <stdint.h>
#include <windows.h>

static int fib(int n) {
    if (n <= 1) return n;
    return fib(n - 1) + fib(n - 2);
}

static void write_str(HANDLE h, const char *s) {
    DWORD len = 0;
    while (s[len]) len++;
    DWORD w = 0;
    WriteFile(h, s, len, &w, NULL);
}

static void write_int(HANDLE h, int v) {
    char buf[16];
    int i = 0;
    if (v == 0) buf[i++] = '0';
    else {
        char rev[16]; int r = 0;
        while (v > 0) { rev[r++] = (char)('0' + (v % 10)); v /= 10; }
        while (r > 0) buf[i++] = rev[--r];
    }
    buf[i] = '\0';
    write_str(h, buf);
}

void WINAPI entry(void) {
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    int f = fib(10);

    HANDLE heap = GetProcessHeap();
    char *buf = (char*)HeapAlloc(heap, HEAP_ZERO_MEMORY, 64);
    if (!buf) ExitProcess(1);
    buf[0] = 'x'; buf[1] = '8'; buf[2] = '6'; buf[3] = '_'; buf[4] = 'o'; buf[5] = 'k'; buf[6] = '\0';

    HKEY hk = NULL;
    DWORD disp = 0;
    if (RegCreateKeyExA(HKEY_CURRENT_USER, "Software\\RosettostX86", 0, NULL, 0, KEY_ALL_ACCESS, NULL, &hk, &disp) != ERROR_SUCCESS) {
        ExitProcess(2);
    }
    DWORD val = 321;
    if (RegSetValueExA(hk, "Mode", 0, REG_DWORD, (const BYTE*)&val, sizeof(val)) != ERROR_SUCCESS) ExitProcess(3);
    DWORD got = 0, cb = sizeof(got);
    if (RegQueryValueExA(hk, "Mode", NULL, NULL, (BYTE*)&got, &cb) != ERROR_SUCCESS || got != 321) ExitProcess(4);
    RegCloseKey(hk);

    write_str(out, "win32_x86=");
    write_str(out, buf);
    write_str(out, " fib10=");
    write_int(out, f);
    write_str(out, " reg=");
    write_int(out, (int)got);
    write_str(out, "\n");

    HeapFree(heap, 0, buf);
    ExitProcess(0);
}
