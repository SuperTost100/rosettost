/* Writes machine code into memory, makes it executable and calls it, as a JIT compiler does.
   Natively it exits with 42. Translated, there is no translation of that code, so the program
   must stop with Rosettost's explanation instead of crashing somewhere else. */
#include <windows.h>

void entry(void) {
    static const unsigned char code[] = { 0xB8, 0x2A, 0x00, 0x00, 0x00, 0xC3 }; /* mov eax, 42; ret */
    volatile unsigned char *p = (volatile unsigned char *)VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!p) ExitProcess(1);
    for (int i = 0; i < (int)sizeof(code); i++) p[i] = code[i];
    DWORD old;
    if (!VirtualProtect((void *)p, 4096, PAGE_EXECUTE_READ, &old)) ExitProcess(2);
    FlushInstructionCache(GetCurrentProcess(), (void *)p, sizeof(code));
    int (*volatile fn)(void) = (int (*)(void))p;
    ExitProcess((UINT)fn());
}
