/* Guest memory-safety cases for the x86 bridge. Build with -DCASE=n; every case except 5 must trap
 * with "[rosettost trap] x86 out-of-bounds memory access" instead of touching host memory;
 * case 5 must not copy past the end of the guest heap. */
#include <windows.h>

void *__cdecl memset(void *, int, unsigned);
unsigned __cdecl strlen(const char *);

static void ws(const char *s) {
    DWORD n = 0, w = 0;
    while (s[n]) n++;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, n, &w, NULL);
}

void WINAPI entry(void) {
#if CASE == 1
    /* WriteFile reading 2 MiB from 16 bytes below the arena end. */
    HANDLE f = CreateFileA("leak.bin", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD w = 0;
    WriteFile(f, (void *)0x03FFFFF0, 0x200000, &w, NULL);
    CloseHandle(f);
#elif CASE == 2
    /* memset 48 MiB from a 16-byte heap block. */
    char *p = (char *)HeapAlloc(GetProcessHeap(), 0, 16);
    memset(p, 0x41, 0x03000000);
#elif CASE == 3
    /* strlen of a string that runs into the arena end without a terminator. */
    volatile char *end = (volatile char *)0x03FFFFF0;
    for (int i = 0; i < 16; i++) end[i] = 'A';
    if (strlen((const char *)end) > 0) ws("strlen returned\n");
#elif CASE == 4
    /* Store through a near-NULL pointer. */
    *(volatile int *)0x100 = 1;
#elif CASE == 6
    /* WriteFile from an address above the arena: the size check must not wrap around. */
    HANDLE f = CreateFileA("leak.bin", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD w = 0;
    WriteFile(f, (void *)0x10000000, 0x1000, &w, NULL);
    CloseHandle(f);
#elif CASE == 7
    /* A corrupted block size that leaves the free-list walk 8 bytes below the heap break: the
     * walk must stop there instead of handing out a block past the break (and past the heap). */
    HANDLE h = GetProcessHeap();
    HeapAlloc(h, 0, 0x01000000);
    char *p = (char *)HeapAlloc(h, 0, 32);
    char *q = (char *)HeapAlloc(h, 0, 16);
    ((volatile DWORD *)p)[-4] = (DWORD)(q + 8 - p); /* p's size: next header at break - 8 */
    ((volatile DWORD *)q)[2] = 0x01800000;          /* fake header's size */
    ((volatile DWORD *)q)[3] = 0;                   /* fake header's in_use */
    unsigned n = 0x017FFF00;
    char *r = (char *)HeapAlloc(h, HEAP_ZERO_MEMORY, n);
    ws(!r || (unsigned)r + n <= 0x03800000u ? "heap_walk_ok\n" : "heap_walk_escaped\n");
    ExitProcess(0);
#elif CASE == 5
    /* HeapReAlloc trusting a corrupted block header whose size runs past the arena end. */
    HANDLE h = GetProcessHeap();
    char *a = (char *)HeapAlloc(h, 0, 0x1100000);
    char *b = (char *)HeapAlloc(h, 0, 16);
    HeapFree(h, 0, a);
    ((volatile DWORD *)b)[-4] = 0x1000000;
    volatile char *c = (volatile char *)HeapReAlloc(h, 0, b, 0x1000010);
    if (!c) {
        ws("realloc_null\n");
        ExitProcess(0);
    }
    /* c reuses the untouched (zeroed) block a. The copy may only cover b's bytes up to the heap
     * end (0x03800000); anything past that offset came from the stack or from host memory. */
    char dirty = 0;
    for (unsigned i = 0x03800000u - (unsigned)b; i < 0x1000000u; i++) dirty |= c[i];
    ws(dirty ? "realloc_overread\n" : "realloc_ok\n");
    ExitProcess(0);
#endif
    ws("survived\n");
    ExitProcess(0);
}
