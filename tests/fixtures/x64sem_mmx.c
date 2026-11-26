/* `movd mm0, ecx` writes a register Rosettost does not model. The lifted program must stop
 * with a trap instead of silently writing rax (which used to print 7 here instead of 1234). */
#include <windows.h>

void entry(void) {
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    unsigned long long r;
    __asm__ volatile("mov $1234, %%rax\n mov $7, %%ecx\n movd %%ecx, %%mm0\n emms\n mov %%rax, %0"
                     : "=r"(r)::"rax", "rcx", "mm0");
    char buf[24];
    int n = 0;
    char tmp[24];
    do {
        tmp[n++] = (char)('0' + r % 10);
        r /= 10;
    } while (r);
    for (int i = 0; i < n; i++) buf[i] = tmp[n - 1 - i];
    buf[n++] = '\n';
    DWORD w;
    WriteFile(out, buf, n, &w, NULL);
    ExitProcess(0);
}
