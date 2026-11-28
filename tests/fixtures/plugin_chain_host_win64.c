/* Loads plugin_a.dll by name; it imports plugin_b.dll from another folder. */
#include <windows.h>

void entry(void) {
    HMODULE a = LoadLibraryA("plugin_a.dll");
    typedef int (*ValueFn)(void);
    ValueFn f = a ? (ValueFn)GetProcAddress(a, "a_value") : NULL;
    const char *msg = (f && f() == 42) ? "chain=42\n" : "chain=fail\n";
    DWORD n = 0, len = 0;
    while (msg[len]) len++;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), msg, len, &n, NULL);
    ExitProcess(0);
}
