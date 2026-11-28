#include <windows.h>

void entry(void) {
    /* SetSystemPowerState (putting the machine to sleep) is deliberately not lowered: it tests the
       pre-flight audit and --allow-stubs. */
    SetSystemPowerState(TRUE, FALSE);
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD written = 0;
    WriteFile(out, "after_stub=ok\n", 14, &written, NULL);
    ExitProcess(0);
}
