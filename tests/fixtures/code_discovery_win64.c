/* Function discovery traps that real binaries hit.
 *
 * 1. Data inside .text. `text_blob` is ASCII in the code section (like MSVC's merged .rdata),
 *    referenced through a pointer in .data (a DIR64 relocation) and a RIP-relative LEA.
 *    Decoded as code, "lmno" is insb/insd/outsb/outsd.
 * 2. Switch tables placed back to back. `switch_unbounded` has no bounds check before its
 *    jump, and `switch_masked` bounds its index with `and`. Reading either table past its
 *    end gives targets 8 bytes before the real cases, where `in al, dx` filler sits.
 *
 * 3. `switch_checked` checks a second argument right before its dispatch. That compare is not
 *    the table's bound, so all four cases must stay reachable.
 * 4. `byte_bump` is only reached through a function pointer and contains `add [rax], al`, the
 *    two-zero-byte instruction that also shows up in padding. It must still be lifted.
 *
 * Lifting must find no unsupported instruction in any of them, and they must still work.
 * Built by crates/rosettost-cli/tests/e2e_win64.rs.
 */
#include <windows.h>

__asm__(".text\n"
        ".globl text_blob\n"
        "text_blob:\n"
        ".ascii \"lmno PowerShell Script lmnolmno\"\n"
        ".byte 0xe4, 0x12, 0xec, 0xee, 0xfa, 0xf4, 0\n"

        /* rcx: case of the first table, rdx: case of the second (both 0 or 1). */
        ".globl switch_unbounded\n"
        "switch_unbounded:\n"
        "  lea t1(%rip), %r9\n"
        "  movslq (%r9,%rcx,4), %rax\n"
        "  add %r9, %rax\n"
        "  jmp *%rax\n"
        "u_case0:\n"
        "  mov $10, %eax\n"
        "  ret\n"
        "u_case1:\n"
        "  lea t2(%rip), %r9\n"
        "  movslq (%r9,%rdx,4), %rax\n"
        "  add %r9, %rax\n"
        "  jmp *%rax\n"
        "  .byte 0xec, 0xec, 0xec, 0xec, 0xec, 0xec, 0xec, 0xec\n"
        "u_case2:\n"
        "  mov $20, %eax\n"
        "  ret\n"
        "  .byte 0xec, 0xec, 0xec, 0xec, 0xec, 0xec, 0xec, 0xec\n"
        "u_case3:\n"
        "  mov $30, %eax\n"
        "  ret\n"

        ".globl switch_masked\n"
        "switch_masked:\n"
        "  and $1, %ecx\n"
        "  lea t3(%rip), %r9\n"
        "  movslq (%r9,%rcx,4), %rax\n"
        "  add %r9, %rax\n"
        "  jmp *%rax\n"
        "m_case0:\n"
        "  mov $40, %eax\n"
        "  ret\n"
        "m_case1:\n"
        "  mov $50, %eax\n"
        "  ret\n"
        "  .byte 0xec, 0xec, 0xec, 0xec, 0xec, 0xec, 0xec, 0xec\n"
        "m_other0:\n"
        "  mov $60, %eax\n"
        "  ret\n"
        "  .byte 0xec, 0xec, 0xec, 0xec, 0xec, 0xec, 0xec, 0xec\n"
        "m_other1:\n"
        "  mov $70, %eax\n"
        "  ret\n"

        /* rcx: case 0-3, rdx: mode 0 or 1. */
        ".globl switch_checked\n"
        "switch_checked:\n"
        "  cmp $3, %rcx\n"
        "  ja c_bad\n"
        "  cmp $1, %rdx\n"
        "  ja c_bad\n"
        "  lea t5(%rip), %r9\n"
        "  movslq (%r9,%rcx,4), %rax\n"
        "  add %r9, %rax\n"
        "  jmp *%rax\n"
        "c_case0:\n"
        "  mov $20, %eax\n"
        "  ret\n"
        "c_case1:\n"
        "  mov $21, %eax\n"
        "  ret\n"
        "c_case2:\n"
        "  mov $22, %eax\n"
        "  ret\n"
        "c_case3:\n"
        "  mov $23, %eax\n"
        "  ret\n"
        "c_bad:\n"
        "  mov $99, %eax\n"
        "  ret\n"

        /* rcx points at a byte whose address ends in 0x05: adds 5 to it. */
        ".globl byte_bump\n"
        "byte_bump:\n"
        "  mov %rcx, %rax\n"
        "  add %al, (%rax)\n"
        "  ret\n"

        ".data\n"
        ".balign 256\n"
        ".globl bump_buf\n"
        "bump_buf: .byte 0, 0, 0, 0, 0, 10\n"

        ".section .rdata,\"dr\"\n"
        ".p2align 2\n"
        "t1: .long u_case0 - t1, u_case1 - t1\n"
        "t2: .long u_case2 - t2, u_case3 - t2\n"
        "t3: .long m_case0 - t3, m_case1 - t3\n"
        /* A table nothing uses: m_other0 and m_other1 are only reached by reading past t3. */
        "t4: .long m_other0 - t4, m_other1 - t4\n"
        "t5: .long c_case0 - t5, c_case1 - t5, c_case2 - t5, c_case3 - t5\n"
        ".text\n");

extern const char text_blob[];
long long switch_unbounded(long long a, long long b);
long long switch_masked(long long a);
long long switch_checked(long long a, long long mode);
void byte_bump(unsigned char *p);
extern unsigned char bump_buf[];

void (*volatile g_bump)(unsigned char *) = byte_bump;

const char *volatile g_blob_ptr = text_blob;

static void put(HANDLE out, const char *s, int n) {
    DWORD w;
    WriteFile(out, s, n, &w, NULL);
}

void entry(void) {
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    put(out, text_blob, 4);
    char buf[64];
    int n = 0;
    long long r[5] = {switch_unbounded(0, 0), switch_unbounded(1, 0), switch_unbounded(1, 1),
                      switch_masked(0), switch_masked(3)};
    for (int i = 0; i < 5; i++) {
        buf[n++] = (char)('0' + r[i] / 10);
        buf[n++] = ' ';
    }
    /* Both references to the blob must still see the bytes. */
    buf[n++] = g_blob_ptr[0];
    buf[n++] = text_blob[3];
    buf[n++] = (char)('0' + switch_checked(3, 0) - 20);
    buf[n++] = (char)('0' + switch_checked(2, 1) - 20);
    g_bump(&bump_buf[5]);
    buf[n++] = (char)('0' + bump_buf[5] - 10);
    buf[n++] = '\n';
    put(out, buf, n);
    ExitProcess(0);
}
