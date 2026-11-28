#include <windows.h>

/* Never set: the AVX-512 path below is lifted but never executed, like the CPUID-gated
   SIMD paths in real binaries. `inspect` must still count it as an unsupported site. */
static volatile int g_use_avx512 = 0;

static __attribute__((noinline)) void avx512_path(void) {
    __asm__ volatile("vpermb %%ymm1, %%ymm2, %%ymm0" ::: "xmm0", "xmm1", "xmm2");
}

void entry(void) {
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (g_use_avx512) avx512_path();
    DWORD written = 0;
    WriteFile(out, "avx512_gate=skipped\n", 20, &written, NULL);
    ExitProcess(0);
}
