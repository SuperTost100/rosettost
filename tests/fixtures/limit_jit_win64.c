/* Writes machine code into memory, makes it executable and calls it, as a JIT compiler does.
   Natively, without a dynamic code policy, every mode exits with 42. Translated programs run
   under Windows' dynamic code policy (ProhibitDynamicCode):
   - by default the code goes into VirtualAlloc memory and VirtualProtect makes it executable,
     which fails with ERROR_DYNAMIC_CODE_BLOCKED, so the program exits with 3;
   - with "alloc" VirtualAlloc asks for PAGE_EXECUTE_READWRITE at once, which fails the same way;
   - with "mapping" the code goes into a view of a section mapped with FILE_MAP_EXECUTE, which the
     policy leaves alone, so the call must stop with Rosettost's explanation instead of crashing
     somewhere else.
   The same source also builds as a 32-bit x86 program. */
#include <windows.h>

static int contains(const char *s, const char *needle) {
    for (; *s; s++) { const char *a = s, *b = needle; while (*b && *a == *b) { a++; b++; } if (!*b) return 1; }
    return 0;
}

void entry(void) {
    static const unsigned char code[] = { 0xB8, 0x2A, 0x00, 0x00, 0x00, 0xC3 }; /* mov eax, 42; ret */
    const char *cmd = GetCommandLineA();
    volatile unsigned char *p;
    if (contains(cmd, " mapping")) {
        HANDLE sec = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_EXECUTE_READWRITE, 0, 4096, NULL);
        p = sec ? (volatile unsigned char *)MapViewOfFile(sec, FILE_MAP_WRITE | FILE_MAP_EXECUTE, 0, 0, 4096) : NULL;
        if (!p) ExitProcess(1);
    } else if (contains(cmd, " alloc")) {
        p = (volatile unsigned char *)VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        if (!p) ExitProcess(GetLastError() == ERROR_DYNAMIC_CODE_BLOCKED ? 3 : 1);
    } else {
        p = (volatile unsigned char *)VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!p) ExitProcess(1);
    }
    for (int i = 0; i < (int)sizeof(code); i++) p[i] = code[i];
    if (!contains(cmd, " mapping")) {
        DWORD old;
        if (!VirtualProtect((void *)p, 4096, PAGE_EXECUTE_READ, &old)) ExitProcess(GetLastError() == ERROR_DYNAMIC_CODE_BLOCKED ? 3 : 2);
    }
    FlushInstructionCache(GetCurrentProcess(), (void *)p, sizeof(code));
    int (*volatile fn)(void) = (int (*)(void))p;
    ExitProcess((UINT)fn());
}
