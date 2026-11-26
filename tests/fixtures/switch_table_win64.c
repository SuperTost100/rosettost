#include <windows.h>

static volatile int g_cases[8] = {0, 1, 2, 3, 4, 5, 6, 7};
static volatile int g_acc = 0;

/* Distinct side-effecting case bodies force MinGW -O2 to emit a real indirect jump table. */
static void run_case(int x) {
    switch (x) {
    case 0: g_acc += 11; break;
    case 1: g_acc ^= 23; break;
    case 2: g_acc = g_acc * 3 + 5; break;
    case 3: g_acc -= 7; break;
    case 4: g_acc = (g_acc << 1) + 1; break;
    case 5: g_acc += 41; break;
    case 6: g_acc ^= 19; break;
    case 7: g_acc += 100; break;
    default: g_acc = -999; break;
    }
}

void entry(void) {
    for (int i = 0; i < 8; i++) {
        run_case(g_cases[i]);
    }
    /* Compute expected value:
       0: 11, 1: 11^23=28, 2: 28*3+5=89, 3: 82, 4: 165, 5: 206, 6: 206^19=221, 7: 321 */
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD written = 0;
    if (g_acc == 321) {
        WriteFile(out, "switch_table=321\n", 17, &written, NULL);
        ExitProcess(0);
    }
    WriteFile(out, "switch_table=fail\n", 18, &written, NULL);
    ExitProcess(1);
}
