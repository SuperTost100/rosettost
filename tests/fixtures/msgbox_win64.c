#include <windows.h>

void entry(void) {
    int r = MessageBoxW(NULL, L"Hello native macOS from Windows x64!", L"Rosettost GUI", MB_OK);
    ExitProcess(r == IDOK ? 0 : 1);
}
