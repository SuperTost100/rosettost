/* x86 div/idiv faults and lifter checks: "zero" divides by zero, "overflow" divides INT_MIN by
 * -1, anything else divides normally. fence() and segment() exist for the lifter checks: a
 * fence must order host memory, and a segment register operand has no CpuState field. */
#include <stdio.h>
#include <string.h>

__attribute__((noinline)) int divide(int a, int b) { return a / b; }
__attribute__((noinline)) unsigned udivide(unsigned a, unsigned b) { return a / b; }

__attribute__((noinline, used)) void fence(volatile int *p) {
    *p = 1;
    __builtin_ia32_mfence();
    *p = 2;
}
__attribute__((noinline, used)) unsigned short segment(void) {
    unsigned short ds;
    __asm__ volatile("movw %%ds, %0" : "=r"(ds));
    return ds;
}

int main(int argc, char **argv) {
    volatile int zero = 0, minus_one = -1, min = -2147483647 - 1;
    if (argc > 1 && strcmp(argv[1], "zero") == 0) printf("%d\n", divide(7, zero));
    if (argc > 1 && strcmp(argv[1], "overflow") == 0) printf("%d\n", divide(min, minus_one));
    if (argc > 1 && strcmp(argv[1], "segment") == 0) printf("%u\n", segment());
    volatile int flag = 0;
    fence(&flag);
    printf("div=%d udiv=%u flag=%d\n", divide(-7, 2), udivide(4000000000u, 3), flag);
    return 0;
}
