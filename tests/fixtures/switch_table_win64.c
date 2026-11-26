#include <windows.h>

static volatile int g_cases[10] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};

static int eval_case(int x) {
    switch (x) {
    case 0: return 11;
    case 1: return 23;
    case 2: return 37;
    case 3: return 41;
    case 4: return 53;
    case 5: return 67;
    case 6: return 71;
    case 7: return 83;
    case 8: return 97;
    case 9: return 101;
    default: return -1;
    }
}

void entry(void) {
    int sum = 0;
    for (int i = 0; i < 10; i++) {
        sum += eval_case(g_cases[i]);
    }
    /* Expected: 11+23+37+41+53+67+71+83+97+101 = 584 */
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD written = 0;
    if (sum == 584) {
        WriteFile(out, "switch_table=584\n", 17, &written, NULL);
        ExitProcess(0);
    }
    WriteFile(out, "switch_table=fail\n", 18, &written, NULL);
    ExitProcess(1);
}
