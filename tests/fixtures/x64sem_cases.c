/* Differential x64 semantics cases for the Rosettost lifter.
 *
 * Built twice by crates/rosettost-cli/tests/e2e_x64_semantics.rs: as a Win64 exe that
 * Rosettost lifts, and as a native x86-64 program. Both builds must print the same lines,
 * so every case runs exactly the same instructions on the real CPU and in the lifted code.
 * Each case returns one 64-bit value; flags are packed into it with setcc where they matter.
 */
#ifdef _WIN32
#include <windows.h>
static HANDLE out;
static void emit(const char *buf, int n) {
    DWORD w;
    WriteFile(out, buf, n, &w, NULL);
}
#else
#include <pthread.h>
#include <unistd.h>
static void emit(const char *buf, int n) { (void)!write(1, buf, n); }
#endif

typedef unsigned long long u64;

static void put_hex(const char *name, u64 v) {
    char buf[96];
    int i = 0;
    while (name[i]) {
        buf[i] = name[i];
        i++;
    }
    buf[i++] = '=';
    for (int s = 60; s >= 0; s -= 4) buf[i++] = "0123456789abcdef"[(v >> s) & 15];
    buf[i++] = '\n';
    emit(buf, i);
}

/* Sets OF=1 and CF=1, so a multiply that forgets to clear them is caught. */
#define SET_OF_CF "mov $0x7f, %%r11b\n add $1, %%r11b\n stc\n"

/* ---- 1. cmovcc with a 32-bit destination always zero-extends ---- */
__attribute__((noinline)) static u64 cmov32_false(void) {
    u64 r;
    __asm__ volatile("movabs $0xFFFFFFFF00000001, %%rax\n xor %%ecx, %%ecx\n test %%ecx, %%ecx\n"
                     " cmovne %%ecx, %%eax\n mov %%rax, %0"
                     : "=r"(r)::"rax", "rcx", "cc");
    return r;
}
__attribute__((noinline)) static u64 cmov32_true(void) {
    u64 r;
    __asm__ volatile("movabs $0xFFFFFFFF00000001, %%rax\n mov $5, %%ecx\n xor %%edx, %%edx\n"
                     " test %%edx, %%edx\n cmove %%ecx, %%eax\n mov %%rax, %0"
                     : "=r"(r)::"rax", "rcx", "rdx", "cc");
    return r;
}
__attribute__((noinline)) static u64 cmov32_mem_false(const unsigned *p) {
    u64 r;
    __asm__ volatile("movabs $0xFFFFFFFF00000002, %%rax\n xor %%ecx, %%ecx\n test %%ecx, %%ecx\n"
                     " cmovne (%1), %%eax\n mov %%rax, %0"
                     : "=r"(r)
                     : "r"(p)
                     : "rax", "rcx", "cc", "memory");
    return r;
}

/* ---- 4. one-operand mul/imul, 8 and 16 bit ---- */
/* Result: AX | DX << 16 | CF << 48 | OF << 56. */
#define MUL_CASE(fn, setup, insn, flags_init)                                                \
    __attribute__((noinline)) static u64 fn(void) {                                          \
        u64 r;                                                                               \
        __asm__ volatile(setup flags_init insn "\n" PACK_CF_OF_PRE                            \
                         "movzwl %%ax, %%eax\n movzwl %%dx, %%edx\n shl $16, %%rdx\n"         \
                         " or %%rdx, %%rax\n" PACK_CF_OF_POST "mov %%rax, %0"                  \
                         : "=r"(r)::"rax", "rcx", "rdx", "r9", "r10", "r11", "cc");           \
        return r;                                                                            \
    }
#define PACK_CF_OF_PRE "setc %%r9b\n seto %%r10b\n movzbq %%r9b, %%r9\n movzbq %%r10b, %%r10\n"
#define PACK_CF_OF_POST "shl $48, %%r9\n shl $56, %%r10\n or %%r9, %%rax\n or %%r10, %%rax\n"
#define CLEAR_OF_CF "xor %%r11d, %%r11d\n"

MUL_CASE(mul8_nooverflow, "mov $0x0110, %%eax\n mov $0x7777, %%edx\n mov $3, %%ecx\n", "mul %%cl", SET_OF_CF)
MUL_CASE(mul8_overflow, "mov $0x01C8, %%eax\n mov $0x7777, %%edx\n mov $3, %%ecx\n", "mul %%cl", CLEAR_OF_CF)
MUL_CASE(imul8_negative, "mov $0x01FE, %%eax\n mov $0x7777, %%edx\n mov $3, %%ecx\n", "imul %%cl", SET_OF_CF)
MUL_CASE(imul8_overflow, "mov $0x0164, %%eax\n mov $0x7777, %%edx\n mov $3, %%ecx\n", "imul %%cl", CLEAR_OF_CF)
MUL_CASE(imul8_neg_overflow, "mov $0x019C, %%eax\n mov $0x7777, %%edx\n mov $2, %%ecx\n", "imul %%cl", CLEAR_OF_CF)
MUL_CASE(mul16_overflow, "mov $0x8000, %%eax\n mov $0x7777, %%edx\n mov $4, %%ecx\n", "mul %%cx", CLEAR_OF_CF)
MUL_CASE(mul16_nooverflow, "mov $0x0100, %%eax\n mov $0x7777, %%edx\n mov $4, %%ecx\n", "mul %%cx", SET_OF_CF)
MUL_CASE(imul16_overflow, "mov $0x4000, %%eax\n mov $0x7777, %%edx\n mov $2, %%ecx\n", "imul %%cx", CLEAR_OF_CF)
MUL_CASE(imul16_nooverflow, "mov $0xFFFE, %%eax\n mov $0x7777, %%edx\n mov $3, %%ecx\n", "imul %%cx", SET_OF_CF)

/* ---- 5. push evaluates its source before rsp moves ---- */
__attribute__((noinline)) static u64 push_rsp_relative(void) {
    u64 r;
    __asm__ volatile("push $7\n push $9\n pushq 8(%%rsp)\n pop %%rax\n add $16, %%rsp\n mov %%rax, %0"
                     : "=r"(r)::"rax", "memory");
    return r;
}
__attribute__((noinline)) static u64 push_rsp_itself(void) {
    u64 r;
    __asm__ volatile("mov %%rsp, %%rcx\n push %%rsp\n pop %%rax\n sub %%rcx, %%rax\n mov %%rax, %0"
                     : "=r"(r)::"rax", "rcx", "memory");
    return r;
}

/* A 16-bit pop moves rsp by 2, like the 16-bit push before it. Result: rsp delta << 16 | ax. */
__attribute__((noinline)) static u64 pushw_popw(void) {
    u64 r;
    __asm__ volatile("mov %%rsp, %%rcx\n xor %%eax, %%eax\n pushw $0x1234\n popw %%ax\n mov %%rsp, %%rdx\n"
                     " sub %%rcx, %%rdx\n mov %%rcx, %%rsp\n shl $16, %%rdx\n or %%rdx, %%rax\n mov %%rax, %0"
                     : "=r"(r)::"rax", "rcx", "rdx", "memory");
    return r;
}

/* Segment selectors read with mov: SS (0x2b) and CS (0x33) are the same in 64-bit Windows and
   Linux processes. A 32-bit read zero-extends; a 16-bit one keeps the rest of the register. */
__attribute__((noinline)) static u64 mov_from_sreg(void) {
    u64 r;
    __asm__ volatile("mov $-1, %%rax\n mov %%ss, %%eax\n mov $0x1111222233334444, %%rdx\n mov %%cs, %%dx\n"
                     " shl $16, %%rax\n xor %%rdx, %%rax\n mov %%rax, %0"
                     : "=r"(r)::"rax", "rdx");
    return r;
}

/* ---- 6. bt/bts/btr/btc on memory address a bit string ---- */
/* Result: CF | dword0 << 8 | dword1 << 32 (dwords read back after the instruction). */
#define BT_CASE(fn, insn, off)                                                              \
    __attribute__((noinline)) static u64 fn(void) {                                         \
        volatile unsigned bits[4] = {0x100, 0x100, 0, 0};                                   \
        u64 cf;                                                                             \
        __asm__ volatile("mov $" #off ", %%rdx\n xor %%eax, %%eax\n " insn "\n setc %%al\n"   \
                         " mov %%rax, %0"                                                   \
                         : "=r"(cf)                                                         \
                         : "r"(&bits[1])                                                    \
                         : "rax", "rdx", "cc", "memory");                                   \
        return cf | ((u64)bits[0] << 8) | ((u64)bits[1] << 32) | ((u64)bits[2] << 40);      \
    }
BT_CASE(bt32_mem_pos, "btl %%edx, (%1)", 40)
BT_CASE(bt32_mem_neg, "btl %%edx, (%1)", -24)
BT_CASE(bt64_mem_pos, "btq %%rdx, (%1)", 72)
BT_CASE(bt16_mem_pos, "btw %%dx, (%1)", 24)
BT_CASE(bts32_mem_pos, "btsl %%edx, (%1)", 33)
BT_CASE(btr32_mem_neg, "btrl %%edx, (%1)", -24)
BT_CASE(btc64_mem_pos, "btcq %%rdx, (%1)", 64)
BT_CASE(lock_bts32_mem, "lock btsl %%edx, (%1)", 34)
BT_CASE(lock_btr32_mem, "lock btrl %%edx, (%1)", 8)
BT_CASE(lock_btc32_mem, "lock btcl %%edx, (%1)", 40)
BT_CASE(lock_bts32_imm, "lock btsl $3, (%1)", 0)
BT_CASE(bt32_reg_masks, "mov $0x100, %%ecx\n btl %%edx, %%ecx", 40)

/* ---- 2, 3 and 7. float -> int conversions and MXCSR ---- */
static const double dvals[] = {2.5, 3.5, -2.5, 2.7, -2.7, 2.1, 3e9, -2147483647.9, 1e19, -1e19, __builtin_nan(""), __builtin_inf()};
static const float fvals[] = {2.5f, 1.5f, 3e9f, -2.5f};

#define CVT_CASE(fn, insn)                                                              \
    __attribute__((noinline)) static u64 fn(const void *p) {                            \
        u64 r;                                                                          \
        __asm__ volatile("movabs $0x5555555555555555, %%rax\n " insn " (%1), %%" CVT_DST \
                         "\n mov %%rax, %0"                                             \
                         : "=r"(r)                                                      \
                         : "r"(p)                                                       \
                         : "rax", "memory");                                            \
        return r;                                                                       \
    }
#define CVT_DST "rax"
CVT_CASE(cvtsd2si64, "cvtsd2si")
CVT_CASE(cvttsd2si64, "cvttsd2si")
CVT_CASE(cvtss2si64, "cvtss2si")
CVT_CASE(cvttss2si64, "cvttss2si")
#undef CVT_DST
#define CVT_DST "eax"
CVT_CASE(cvtsd2si32, "cvtsd2si")
CVT_CASE(cvttsd2si32, "cvttsd2si")
CVT_CASE(cvtss2si32, "cvtss2si")
CVT_CASE(cvttss2si32, "cvttss2si")
#undef CVT_DST

__attribute__((noinline)) static void set_mxcsr(unsigned v) {
    __asm__ volatile("ldmxcsr %0" ::"m"(v));
}
__attribute__((noinline)) static u64 get_mxcsr(void) {
    unsigned v;
    __asm__ volatile("stmxcsr %0" : "=m"(v));
    return v;
}
/* 1.0 + 2^-60 is inexact: round-up gives the next double after 1.0. */
__attribute__((noinline)) static u64 addsd_bits(void) {
    static const double one = 1.0, tiny = 0x1p-60;
    u64 r;
    __asm__ volatile("movsd (%1), %%xmm0\n addsd (%2), %%xmm0\n movq %%xmm0, %0"
                     : "=r"(r)
                     : "r"(&one), "r"(&tiny)
                     : "xmm0", "memory");
    return r;
}

/* Same sum with immediate operands, so the lifted C hands clang constants it could fold. */
__attribute__((noinline)) static u64 addsd_imm_bits(void) {
    u64 r;
    __asm__ volatile("movabs $0x3FF0000000000000, %%rax\n movq %%rax, %%xmm0\n movabs $0x3C30000000000000, %%rax\n"
                     " movq %%rax, %%xmm1\n addsd %%xmm1, %%xmm0\n movq %%xmm0, %0"
                     : "=r"(r)::"rax", "xmm0", "xmm1");
    return r;
}

/* A new thread starts with the default MXCSR (0x1F80) whatever its creator set. Linux threads
   inherit the creator's MXCSR, so the native build resets it to match Windows. */
static u64 thread_out[2];
#ifdef _WIN32
static DWORD WINAPI mxcsr_worker(LPVOID p) {
    (void)p;
    thread_out[0] = get_mxcsr() & 0xFFC0;
    thread_out[1] = addsd_bits();
    return 0;
}
static void run_mxcsr_thread(void) {
    HANDLE h = CreateThread(NULL, 0, mxcsr_worker, NULL, 0, NULL);
    WaitForSingleObject(h, INFINITE);
    CloseHandle(h);
}
#else
static void *mxcsr_worker(void *p) {
    set_mxcsr(0x1F80);
    thread_out[0] = get_mxcsr() & 0xFFC0;
    thread_out[1] = addsd_bits();
    return p;
}
static void run_mxcsr_thread(void) {
    pthread_t t;
    pthread_create(&t, NULL, mxcsr_worker, NULL);
    pthread_join(t, NULL);
}
#endif

/* ---- 9. SSE gaps found in sqlite3.exe, plus a few x87 instructions ---- */
static const double pd_a[2] = {2.7, -3.9};
static const double pd_big[2] = {1e10, 0.0};
static const double pd_b[2] = {1.5, 0.25};

/* Low and high 64 bits of xmm0 after `insn` with xmm0 = *a and xmm1 = *b. */
#define XMM_CASE(fn, insn)                                                                 \
    __attribute__((noinline)) static void fn(const void *a, const void *b, u64 *lo, u64 *hi) { \
        u64 l, h;                                                                          \
        __asm__ volatile("movdqu (%2), %%xmm0\n movdqu (%3), %%xmm1\n " insn "\n"            \
                         " movq %%xmm0, %0\n movhlps %%xmm0, %%xmm0\n movq %%xmm0, %1"       \
                         : "=r"(l), "=r"(h)                                                \
                         : "r"(a), "r"(b)                                                  \
                         : "xmm0", "xmm1", "memory");                                      \
        *lo = l;                                                                           \
        *hi = h;                                                                           \
    }
XMM_CASE(x_cvttpd2dq, "cvttpd2dq %%xmm0, %%xmm0")
XMM_CASE(x_cvttpd2dq_mem, "cvttpd2dq (%3), %%xmm0")
XMM_CASE(x_cvtdq2pd, "cvtdq2pd %%xmm1, %%xmm0")
XMM_CASE(x_mulpd, "mulpd %%xmm1, %%xmm0")
XMM_CASE(x_addpd, "addpd %%xmm1, %%xmm0")
XMM_CASE(x_subpd, "subpd %%xmm1, %%xmm0")
XMM_CASE(x_divpd, "divpd %%xmm1, %%xmm0")
XMM_CASE(x_roundsd_nearest, "roundsd $0, %%xmm1, %%xmm0")
XMM_CASE(x_roundsd_floor, "roundsd $9, %%xmm1, %%xmm0")
XMM_CASE(x_roundsd_ceil, "roundsd $0xa, %%xmm1, %%xmm0")
XMM_CASE(x_roundsd_trunc, "roundsd $0xb, %%xmm1, %%xmm0")
XMM_CASE(x_roundsd_mxcsr, "roundsd $4, %%xmm1, %%xmm0")
XMM_CASE(x_roundss_floor, "roundss $9, %%xmm1, %%xmm0")
XMM_CASE(x_cmpeqsd, "cmpeqsd %%xmm1, %%xmm0")
XMM_CASE(x_cmpltsd, "cmpltsd %%xmm1, %%xmm0")
XMM_CASE(x_cmplesd, "cmplesd %%xmm1, %%xmm0")
XMM_CASE(x_cmpunordsd, "cmpunordsd %%xmm1, %%xmm0")
XMM_CASE(x_cmpneqsd, "cmpneqsd %%xmm1, %%xmm0")
XMM_CASE(x_cmpnltsd, "cmpnltsd %%xmm1, %%xmm0")
XMM_CASE(x_cmpnlesd, "cmpnlesd %%xmm1, %%xmm0")
XMM_CASE(x_cmpordsd, "cmpordsd %%xmm1, %%xmm0")
XMM_CASE(x_cmpltsd_mem, "cmpltsd (%3), %%xmm0")
XMM_CASE(x_cmpless, "cmpless %%xmm1, %%xmm0")
XMM_CASE(x_pmovsxdq, "pmovsxdq %%xmm1, %%xmm0")
XMM_CASE(x_pmovsxdq_mem, "pmovsxdq (%3), %%xmm0")
XMM_CASE(x_pinsrb, "mov $0xAB, %%eax\n pinsrb $15, %%eax, %%xmm0\n pinsrb $2, (%3), %%xmm0")

static void put_xmm(const char *name, void (*fn)(const void *, const void *, u64 *, u64 *),
                    const void *a, const void *b) {
    u64 lo, hi;
    char n[64];
    int i = 0;
    while (name[i]) {
        n[i] = name[i];
        i++;
    }
    fn(a, b, &lo, &hi);
    n[i] = '.';
    n[i + 1] = 'l';
    n[i + 2] = 'o';
    n[i + 3] = 0;
    put_hex(n, lo);
    n[i + 1] = 'h';
    n[i + 2] = 'i';
    put_hex(n, hi);
}

/* The MSVC CRT fmod fallback: x87 fprem loop. Returns the remainder bits; *sw gets the
   status word (TOP, C2 and the invalid-operation flag) seen by the final fnstsw. */
__attribute__((noinline)) static u64 x87_fmod(const double *x, const double *y, u64 *sw) {
    double rem, junk;
    unsigned short s;
    __asm__ volatile("fldl (%4)\n fldl (%3)\n fnclex\n"
                     "1: fprem\n fnstsw %%ax\n mov %%ax, %2\n and $0x400, %%ax\n cmp $0x400, %%ax\n je 1b\n"
                     " fstpl %0\n fstpl %1"
                     : "=m"(rem), "=m"(junk), "=m"(s)
                     : "r"(x), "r"(y)
                     : "rax", "cc", "memory");
    *sw = s & 0x3C01;
    u64 bits;
    __builtin_memcpy(&bits, &rem, 8);
    return bits;
}

/* The x87 stack outlives a call: the caller loads 1.25 and the callee stores it. */
__asm__(".text\n.p2align 4\nx87_store_top:\n fstpl (%rcx)\n ret\n");
__attribute__((noinline)) static u64 x87_across_call(void) {
    static const double v = 1.25;
    u64 d = 0;
    __asm__ volatile("mov %0, %%rcx\n fldl (%1)\n call x87_store_top" ::"r"(&d), "r"(&v) : "rcx", "memory");
    return d;
}

/* fstp m32 rounds with the x87 control word (round to nearest), not with MXCSR.RC.
   1 + 2^-30 is between two floats: nearest gives 1.0f, round-up the next float. */
__attribute__((noinline)) static u64 x87_fstps_bits(void) {
    static const double v = 1.0 + 0x1p-30;
    unsigned f;
    __asm__ volatile("fldl (%1)\n fstps %0" : "=m"(f) : "r"(&v) : "memory");
    return f;
}

/* ---- setc into the low byte of a register inside a carry chain ----
   Multi-precision code (perl's bignum code) keeps each carry with setc and adds it back. clang
   18's x86 backend crashed on the lifted form while the lifter wrote the byte by masking the
   whole register. */
__attribute__((noinline)) static u64 setc_carry_chain(u64 a, u64 b, u64 *hi) {
    u64 r, h;
    __asm__ volatile(
        "mov %[a], %%r9\n mov %[b], %%rax\n mov %[b], %%r14\n mov %[a], %%r10\n"
        "add %%rax, %%r9\n"
        "movzx %%r10b, %%r10d\n setc %%r14b\n add %%rax, %%r9\n movzx %%r14b, %%r14d\n"
        "setc %%al\n add %%r14, %%r9\n movzx %%al, %%eax\n setc %%r10b\n"
        "xor %%ecx, %%ecx\n or %%r10d, %%eax\n mov %%r9, %[r]\n mov %%rax, %[h]\n"
        : [r] "=&r"(r), [h] "=&r"(h)
        : [a] "r"(a), [b] "r"(b)
        : "rax", "rcx", "r9", "r10", "r14", "cc");
    *hi = h;
    return r;
}

static void run(void) {
    static const unsigned one_word = 0x12345678;
    for (int i = 0; i < 3; i++) {
        static const u64 ca[3] = {0xFFFFFFFFFFFFFFFFull, 0x8000000000000000ull, 0x123456789abcdef0ull};
        static const u64 cb[3] = {0xFFFFFFFFFFFFFFFFull, 0x8000000000000001ull, 0x0fedcba987654321ull};
        u64 h;
        u64 r = setc_carry_chain(ca[i], cb[i], &h);
        put_hex("setc_carry_chain.lo", r);
        put_hex("setc_carry_chain.hi", h);
    }
    put_hex("cmov32_false", cmov32_false());
    put_hex("cmov32_true", cmov32_true());
    put_hex("cmov32_mem_false", cmov32_mem_false(&one_word));

    put_hex("mul8_nooverflow", mul8_nooverflow());
    put_hex("mul8_overflow", mul8_overflow());
    put_hex("imul8_negative", imul8_negative());
    put_hex("imul8_overflow", imul8_overflow());
    put_hex("imul8_neg_overflow", imul8_neg_overflow());
    put_hex("mul16_overflow", mul16_overflow());
    put_hex("mul16_nooverflow", mul16_nooverflow());
    put_hex("imul16_overflow", imul16_overflow());
    put_hex("imul16_nooverflow", imul16_nooverflow());

    put_hex("push_rsp_relative", push_rsp_relative());
    put_hex("push_rsp_itself", push_rsp_itself());

    put_hex("bt32_mem_pos", bt32_mem_pos());
    put_hex("bt32_mem_neg", bt32_mem_neg());
    put_hex("bt64_mem_pos", bt64_mem_pos());
    put_hex("bt16_mem_pos", bt16_mem_pos());
    put_hex("bts32_mem_pos", bts32_mem_pos());
    put_hex("btr32_mem_neg", btr32_mem_neg());
    put_hex("btc64_mem_pos", btc64_mem_pos());
    put_hex("lock_bts32_mem", lock_bts32_mem());
    put_hex("lock_btr32_mem", lock_btr32_mem());
    put_hex("lock_btc32_mem", lock_btc32_mem());
    put_hex("lock_bts32_imm", lock_bts32_imm());
    put_hex("bt32_reg_masks", bt32_reg_masks());

    static const char *dnames[] = {"2.5", "3.5", "-2.5", "2.7", "-2.7", "2.1", "3e9", "-2147483647.9", "1e19", "-1e19", "nan", "inf"};
    static const unsigned modes[] = {0x1F80, 0x3F80, 0x5F80, 0x7F80};
    static const char *mode_names[] = {"nearest", "down", "up", "zero"};
    for (int m = 0; m < 4; m++) {
        set_mxcsr(modes[m]);
        char name[64];
        for (int i = 0; i < 12; i++) {
            static const struct {
                const char *op;
                u64 (*fn)(const void *);
            } ops[] = {{"cvtsd2si64", cvtsd2si64}, {"cvttsd2si64", cvttsd2si64}, {"cvtsd2si32", cvtsd2si32}, {"cvttsd2si32", cvttsd2si32}};
            for (int k = 0; k < 4; k++) {
                int p = 0;
                for (const char *s = ops[k].op; *s; s++) name[p++] = *s;
                name[p++] = '.';
                for (const char *s = mode_names[m]; *s; s++) name[p++] = *s;
                name[p++] = '(';
                for (const char *s = dnames[i]; *s; s++) name[p++] = *s;
                name[p++] = ')';
                name[p] = 0;
                put_hex(name, ops[k].fn(&dvals[i]));
            }
        }
        for (int i = 0; i < 4; i++) {
            static const struct {
                const char *op;
                u64 (*fn)(const void *);
            } ops[] = {{"cvtss2si64", cvtss2si64}, {"cvttss2si64", cvttss2si64}, {"cvtss2si32", cvtss2si32}, {"cvttss2si32", cvttss2si32}};
            for (int k = 0; k < 4; k++) {
                int p = 0;
                for (const char *s = ops[k].op; *s; s++) name[p++] = *s;
                name[p++] = '.';
                for (const char *s = mode_names[m]; *s; s++) name[p++] = *s;
                name[p++] = '[';
                name[p++] = (char)('0' + i);
                name[p++] = ']';
                name[p] = 0;
                put_hex(name, ops[k].fn(&fvals[i]));
            }
        }
        int p = 0;
        for (const char *s = "stmxcsr."; *s; s++) name[p++] = *s;
        for (const char *s = mode_names[m]; *s; s++) name[p++] = *s;
        name[p] = 0;
        /* Only the control bits: the sticky exception flags depend on what ran before. */
        put_hex(name, get_mxcsr() & 0xFFC0);
        p = 0;
        for (const char *s = "addsd."; *s; s++) name[p++] = *s;
        for (const char *s = mode_names[m]; *s; s++) name[p++] = *s;
        name[p] = 0;
        put_hex(name, addsd_bits());
        p = 0;
        for (const char *s = "addsd_imm."; *s; s++) name[p++] = *s;
        for (const char *s = mode_names[m]; *s; s++) name[p++] = *s;
        name[p] = 0;
        put_hex(name, addsd_imm_bits());
        p = 0;
        for (const char *s = "x87_fstps."; *s; s++) name[p++] = *s;
        for (const char *s = mode_names[m]; *s; s++) name[p++] = *s;
        name[p] = 0;
        put_hex(name, x87_fstps_bits());
        static const double halves[2] = {-2.5, 0.0};
        p = 0;
        for (const char *s = "roundsd_mxcsr."; *s; s++) name[p++] = *s;
        for (const char *s = mode_names[m]; *s; s++) name[p++] = *s;
        name[p] = 0;
        put_xmm(name, x_roundsd_mxcsr, pd_a, halves);
    }
    set_mxcsr(0x5F80);
    run_mxcsr_thread();
    put_hex("thread.stmxcsr", thread_out[0]);
    put_hex("thread.addsd", thread_out[1]);
    put_hex("thread.parent_addsd", addsd_bits());
    set_mxcsr(0x1F80);

    put_hex("pushw_popw", pushw_popw());
    put_hex("mov_from_sreg", mov_from_sreg());
    put_hex("x87_across_call", x87_across_call());

    put_xmm("cvttpd2dq", x_cvttpd2dq, pd_a, pd_b);
    put_xmm("cvttpd2dq_big_nan", x_cvttpd2dq, pd_big, pd_b);
    put_xmm("cvttpd2dq_mem", x_cvttpd2dq_mem, pd_b, pd_a);
    static const int ints[4] = {-7, 12, 99, 100};
    put_xmm("cvtdq2pd", x_cvtdq2pd, pd_a, ints);
    put_xmm("mulpd", x_mulpd, pd_a, pd_b);
    put_xmm("addpd", x_addpd, pd_a, pd_b);
    put_xmm("subpd", x_subpd, pd_a, pd_b);
    put_xmm("divpd", x_divpd, pd_a, pd_b);
    static const double r_in[2] = {-2.5, 7.0};
    static const double r_in2[2] = {2.5, 7.0};
    put_xmm("roundsd_nearest", x_roundsd_nearest, pd_a, r_in);
    put_xmm("roundsd_nearest2", x_roundsd_nearest, pd_a, r_in2);
    put_xmm("roundsd_floor", x_roundsd_floor, pd_a, r_in);
    put_xmm("roundsd_ceil", x_roundsd_ceil, pd_a, r_in);
    put_xmm("roundsd_trunc", x_roundsd_trunc, pd_a, r_in);
    static const float rf_a[4] = {1.0f, 2.0f, 3.0f, 4.0f};
    static const float rf_b[4] = {-2.5f, 9.0f, 9.0f, 9.0f};
    put_xmm("roundss_floor", x_roundss_floor, rf_a, rf_b);

    static const double c_one[2] = {1.0, 5.0}, c_two[2] = {2.0, 6.0};
    static const double c_nan[2] = {__builtin_nan(""), 7.0};
    static const double *const pairs[][2] = {{c_one, c_two}, {c_two, c_one}, {c_two, c_two}, {c_nan, c_one}};
    static const char *const pair_names[] = {"1v2", "2v1", "2v2", "nanv1"};
    static const struct {
        const char *op;
        void (*fn)(const void *, const void *, u64 *, u64 *);
    } cmps[] = {{"cmpeqsd", x_cmpeqsd}, {"cmpltsd", x_cmpltsd}, {"cmplesd", x_cmplesd}, {"cmpunordsd", x_cmpunordsd}, {"cmpneqsd", x_cmpneqsd}, {"cmpnltsd", x_cmpnltsd}, {"cmpnlesd", x_cmpnlesd}, {"cmpordsd", x_cmpordsd}, {"cmpltsd_mem", x_cmpltsd_mem}};
    for (int k = 0; k < 9; k++) {
        for (int j = 0; j < 4; j++) {
            char name[48];
            int p = 0;
            for (const char *s = cmps[k].op; *s; s++) name[p++] = *s;
            name[p++] = '.';
            for (const char *s = pair_names[j]; *s; s++) name[p++] = *s;
            name[p] = 0;
            put_xmm(name, cmps[k].fn, pairs[j][0], pairs[j][1]);
        }
    }
    static const float cf_a[4] = {1.0f, 2.0f, 3.0f, 4.0f}, cf_b[4] = {1.0f, 0.0f, 0.0f, 0.0f};
    put_xmm("cmpless", x_cmpless, cf_a, cf_b);

    static const int sx[4] = {-1, 5, 0x7FFFFFFF, -9};
    put_xmm("pmovsxdq", x_pmovsxdq, pd_a, sx);
    put_xmm("pmovsxdq_mem", x_pmovsxdq_mem, pd_a, sx);
    put_xmm("pinsrb", x_pinsrb, pd_a, sx);

    static const double fx[] = {1e300, -7.5, 10.0, 5.0, __builtin_inf(), __builtin_nan("5"), 2.0, -__builtin_nan("5"), __builtin_nan("5"), __builtin_inf(), __builtin_nan("5")};
    static const double fy[] = {3.0, 2.0, 2.5, 0.0, 2.0, 2.0, -__builtin_nan("7"), 2.0, __builtin_nan("9"), __builtin_nan("7"), 0.0};
    static const char *const fnames[] = {"x87_fmod(1e300,3)", "x87_fmod(-7.5,2)", "x87_fmod(10,2.5)", "x87_fmod(5,0)", "x87_fmod(inf,2)", "x87_fmod(nan5,2)", "x87_fmod(2,-nan7)", "x87_fmod(-nan5,2)", "x87_fmod(nan5,nan9)", "x87_fmod(inf,nan7)", "x87_fmod(nan5,0)"};
    for (int i = 0; i < 11; i++) {
        u64 sw;
        u64 v = x87_fmod(&fx[i], &fy[i], &sw);
        put_hex(fnames[i], v);
        char name[48];
        int p = 0;
        for (const char *s = fnames[i]; *s; s++) name[p++] = *s;
        for (const char *s = ".sw"; *s; s++) name[p++] = *s;
        name[p] = 0;
        put_hex(name, sw);
    }
}

#ifdef _WIN32
void entry(void) {
    out = GetStdHandle(STD_OUTPUT_HANDLE);
    run();
    ExitProcess(0);
}
#else
int main(void) {
    run();
    return 0;
}
#endif
