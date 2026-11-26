#include <windows.h>

/* Never set: the AVX2 path below is lifted but never executed, like the CPUID-gated
   SIMD paths in real binaries. `inspect` must still count it as an unsupported site. */
static volatile int g_use_avx2 = 0;

static __attribute__((noinline)) void avx2_path(void) {
    __asm__ volatile("vpermq $0x1b, %%ymm1, %%ymm0" ::: "xmm0", "xmm1");
}

void entry(void) {
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (g_use_avx2) avx2_path();
    DWORD written = 0;
    WriteFile(out, "avx2_gate=skipped\n", 18, &written, NULL);
    ExitProcess(0);
}
