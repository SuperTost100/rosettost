#include <windows.h>

/* Never set: the far calls and jumps below are lifted but never executed, like the bytes a
   decoder reaches when it runs into data. Their 6- and 10-byte far-pointer operands must
   become runtime traps that `inspect` counts, not code that fails to compile. */
static volatile int g_take_far = 0;

/* call fword ptr [rbp-0x17] (m16:32) */
static __attribute__((noinline)) void far_call32(void) { __asm__ volatile(".byte 0xff, 0x5d, 0xe9"); }
/* rex.w call tbyte ptr [rbp-0x17] (m16:64) */
static __attribute__((noinline)) void far_call64(void) { __asm__ volatile(".byte 0x48, 0xff, 0x5d, 0xe9"); }
/* jmp fword ptr [rbp-0x17] (m16:32) */
static __attribute__((noinline)) void far_jmp32(void) { __asm__ volatile(".byte 0xff, 0x6d, 0xe9"); }

void entry(void) {
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (g_take_far) { far_call32(); far_call64(); far_jmp32(); }
    DWORD written = 0;
    WriteFile(out, "far_gate=skipped\n", 17, &written, NULL);
    ExitProcess(0);
}
