/* Divisions the CPU raises #DE for. Built once per case with -DCASE=n by
 * crates/rosettost-cli/tests/e2e_x64_semantics.rs: the lifted program must stop with the
 * guest divide-error trap (not a host SIGFPE, and not a wrong result) after printing "before". */
#include <windows.h>

#ifndef CASE
#define CASE 0
#endif

static void put(const char *s, int n) {
    DWORD w;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, n, &w, NULL);
}

void entry(void) {
    put("before\n", 7);
#if CASE == 0
    /* 16-bit idiv: DX:AX = -2^31 by -1 overflows even a 32-bit quotient. */
    __asm__ volatile("mov $0x8000, %%dx\n xor %%ax, %%ax\n mov $-1, %%cx\n idiv %%cx" ::: "rax", "rcx", "rdx");
#elif CASE == 1
    __asm__ volatile("mov $0x80000000, %%eax\n cdq\n mov $-1, %%ecx\n idiv %%ecx" ::: "rax", "rcx", "rdx");
#elif CASE == 2
    __asm__ volatile("mov $5, %%eax\n xor %%edx, %%edx\n xor %%ecx, %%ecx\n div %%rcx" ::: "rax", "rcx", "rdx");
#elif CASE == 3
    __asm__ volatile("mov $1, %%rax\n ror $1, %%rax\n cqo\n mov $-1, %%rcx\n idiv %%rcx" ::: "rax", "rcx", "rdx");
#else
    /* 32-bit div whose quotient does not fit: EDX >= divisor. */
    __asm__ volatile("mov $7, %%edx\n xor %%eax, %%eax\n mov $7, %%ecx\n div %%ecx" ::: "rax", "rcx", "rdx");
#endif
    put("after\n", 6);
    ExitProcess(0);
}
