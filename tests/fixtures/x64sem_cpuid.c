/* Prints the CPUID leaves and XCR0 that guest CPU dispatch reads. Lifted by
 * crates/rosettost-cli/tests/e2e_x64_semantics.rs, which checks the exact values. */
#include <windows.h>

static char buf[512];
static int pos;

static void put_str(const char *s) {
    while (*s) buf[pos++] = *s++;
}
static void put_hex(unsigned v) {
    for (int s = 28; s >= 0; s -= 4) buf[pos++] = "0123456789abcdef"[(v >> s) & 15];
}
static void cpuid(unsigned leaf, unsigned sub, unsigned r[4]) {
    __asm__ volatile("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(leaf), "c"(sub));
}

void entry(void) {
    unsigned r[4];
    cpuid(0, 0, r);
    put_str("max=");
    if (r[0] >= 10) buf[pos++] = (char)('0' + r[0] / 10);
    buf[pos++] = (char)('0' + r[0] % 10);
    put_str(" vendor=");
    unsigned v[3] = {r[1], r[3], r[2]};
    for (int i = 0; i < 12; i++) buf[pos++] = (char)(v[i / 4] >> (8 * (i % 4)));
    cpuid(1, 0, r);
    put_str("\nleaf1.ecx=");
    put_hex(r[2]);
    put_str(" leaf1.edx=");
    put_hex(r[3]);
    cpuid(7, 0, r);
    put_str("\nleaf7.ebx=");
    put_hex(r[1]);
    put_str(" leaf7.ecx=");
    put_hex(r[2]);
    put_str(" leaf7.edx=");
    put_hex(r[3]);
    cpuid(0x80000001u, 0, r);
    put_str("\next.ecx=");
    put_hex(r[2]);
    put_str(" ext.edx=");
    put_hex(r[3]);
    unsigned lo, hi;
    __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    put_str("\nxcr0=");
    put_hex(lo);
    put_str("\n");
    DWORD w;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), buf, pos, &w, NULL);
    ExitProcess(0);
}
