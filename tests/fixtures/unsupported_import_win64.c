#include <windows.h>

void entry(void) {
    /* Beep is intentionally not mapped in v0.0.1-dev to test pre-flight audit and --allow-stubs. */
    Beep(440, 10);
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD written = 0;
    WriteFile(out, "after_stub=ok\n", 14, &written, NULL);
    ExitProcess(0);
}
