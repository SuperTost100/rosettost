#include <windows.h>

/* GCC -O2 moves blocks that only lead to a cold function into the function's `.cold`
   partition, outside its .pdata range. Here that is the switch default, so the jump table
   entries for the missing case values 1 and 5 point outside the function, before and between
   the real cases. */
static volatile int g_cases[8] = {0, 2, 3, 4, 6, 7, 8, 9};
static volatile int g_acc = 0;

__attribute__((cold, noreturn, noinline)) static void bad_case(void) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), "switch_cold=bad\n", 16, &written, NULL);
    ExitProcess(3);
}

__attribute__((noinline)) static void run_case(int x) {
    switch (x) {
    case 0: g_acc += 11; break;
    case 2: g_acc ^= 23; break;
    case 3: g_acc = g_acc * 3 + 5; break;
    case 4: g_acc -= 7; break;
    case 6: g_acc = (g_acc << 1) + 1; break;
    case 7: g_acc += 41; break;
    case 8: g_acc ^= 19; break;
    case 9: g_acc += 100; break;
    default: bad_case();
    }
}

void entry(void) {
    for (int i = 0; i < 8; i++) run_case(g_cases[i]);
    /* 0: 11, 2: 11^23=28, 3: 89, 4: 82, 6: 165, 7: 206, 8: 206^19=221, 9: 321 */
    DWORD written = 0;
    if (g_acc == 321) WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), "switch_cold=321\n", 16, &written, NULL);
    ExitProcess(g_acc == 321 ? 0 : 1);
}
