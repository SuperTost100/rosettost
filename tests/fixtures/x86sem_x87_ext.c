/* Known-answer cases for the x86 lifter's software x87 extended precision (RtF80 in
 * rosettost-codegen's x86_bridge): rounding of FADD, FSUB, FMUL, FDIV and FSQRT in every
 * rounding mode and precision control, denormal, underflow and overflow results, FST m32 and
 * m64, FIST and FILD limits, FXAM on unsupported encodings, NaN propagation, FPREM and FPREM1
 * quotient bits, FSCALE and FXTRACT on denormals, and the IE and ZE exception flags.
 *
 * crates/rosettost-cli/tests/e2e_x86_semantics.rs builds it with i686-w64-mingw32-gcc, lifts it
 * with --host-binary, runs it and compares every line with x86sem_x87_ext.expected, the output
 * of this file built natively and run on an x86-64 CPU:
 *
 *     gcc -m32 -O2 -fno-pie -no-pie tests/fixtures/x86sem_x87_ext.c -o x87ext && ./x87ext
 */
#ifdef _WIN32
#include <windows.h>
static void out_bytes(const char *s, unsigned n) {
    DWORD w = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, n, &w, NULL);
}
/* -nostdlib: GCC may still emit calls to these for struct copies. */
void *memcpy(void *d, const void *s, __SIZE_TYPE__ n) {
    volatile unsigned char *dp = d;
    const unsigned char *sp = s;
    while (n--) *dp++ = *sp++;
    return d;
}
void *memset(void *d, int v, __SIZE_TYPE__ n) {
    volatile unsigned char *dp = d;
    while (n--) *dp++ = (unsigned char)v;
    return d;
}
#else
#include <unistd.h>
static void out_bytes(const char *s, unsigned n) { (void)!write(1, s, n); }
#endif

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;

static char g_buf[16384];
static unsigned g_len;

static void put(const char *s) {
    while (*s) g_buf[g_len++] = *s++;
}
static void put_hex(u64 v, int digits) {
    for (int i = digits - 1; i >= 0; i--) g_buf[g_len++] = "0123456789abcdef"[(v >> (4 * i)) & 15];
}

typedef struct {
    u8 b[10];
} T80;
static T80 mk80(u64 mant, u16 se) {
    T80 t;
    for (int i = 0; i < 8; i++) t.b[i] = (u8)(mant >> (8 * i));
    t.b[8] = (u8)se;
    t.b[9] = (u8)(se >> 8);
    return t;
}
static void put80(const T80 *t) {
    for (int i = 9; i >= 0; i--) put_hex(t->b[i], 2);
}
static void line(const char *name, const T80 *r, u16 sw) {
    put(name);
    put("=");
    put80(r);
    put(" sw=");
    put_hex(sw, 4);
    put("\n");
}

#define C0 0x0100u
#define C1 0x0200u
#define C2 0x0400u
#define C3 0x4000u
#define IE 0x0001u
#define ZE 0x0004u
/* The status word bits printed: the condition codes and the two exception flags RtF80 sets. */
#define SW_MASK (C3 | C2 | C1 | C0 | IE | ZE)

/* With control word cw, ST0 = x and ST1 = y: run ins, print ST0 (80 bits) and the status
   word bits in SW_MASK. */
#define OP(name, cwv, ins, x, y)                                                                  \
    do {                                                                                          \
        T80 r_, x_ = (x), y_ = (y);                                                               \
        u16 sw_, cw_ = (cwv);                                                                     \
        __asm__ volatile("fninit\n\tfldcw %2\n\tfldt %4\n\tfldt %3\n\t" ins "\n\tfnstsw %%ax\n\t" \
                         "fstpt %0\n\tfninit"                                                     \
                         : "=m"(r_), "=a"(sw_)                                                    \
                         : "m"(cw_), "m"(x_), "m"(y_)                                             \
                         : "cc");                                                                 \
        line(name, &r_, sw_ & SW_MASK);                                                           \
    } while (0)

#define CW_NEAR 0x037Fu
#define CW_DOWN 0x077Fu
#define CW_UP 0x0B7Fu
#define CW_CHOP 0x0F7Fu
#define PC53 0x0200u /* precision control 53 bits: cw & ~0x0100 */
#define PC24 0x0000u
static const u16 RC[4] = {CW_NEAR, CW_DOWN, CW_UP, CW_CHOP};
static const char *const RC_NAME[4] = {"near", "down", "up", "chop"};

/* Runs operation `which` (0 add, 1 sub, 2 mul, 3 div, 4 sqrt) in all four rounding modes. */
static void op4(const char *name, int which, T80 x, T80 y, u16 pc_bits) {
    for (int i = 0; i < 4; i++) {
        char nm[48];
        unsigned n = 0;
        for (const char *s = name; *s; s++) nm[n++] = *s;
        nm[n++] = '_';
        for (const char *s = RC_NAME[i]; *s; s++) nm[n++] = *s;
        nm[n] = 0;
        u16 cw = (u16)((RC[i] & ~0x0300u) | pc_bits);
        switch (which) {
        case 0: OP(nm, cw, "faddp", x, y); break;
        case 1: OP(nm, cw, "fsub %%st(1), %%st", x, y); break;
        case 2: OP(nm, cw, "fmulp", x, y); break;
        case 3: OP(nm, cw, "fdiv %%st(1), %%st", x, y); break;
        default: OP(nm, cw, "fsqrt", x, y); break;
        }
    }
}

/* FST m32 and m64 of x with control word cw; C1 and IE after the m64 store. */
static void fst(const char *name, u16 cw, T80 x) {
    float f;
    double d;
    u16 sw;
    __asm__ volatile("fninit\n\tfldcw %3\n\tfldt %4\n\tfsts %0\n\tfstpl %1\n\tfnstsw %%ax\n\tfninit"
                     : "=m"(f), "=m"(d), "=a"(sw)
                     : "m"(cw), "m"(x));
    u32 fu;
    u64 du;
    __builtin_memcpy(&fu, &f, 4);
    __builtin_memcpy(&du, &d, 8);
    put(name);
    put("=");
    put_hex(fu, 8);
    put(" ");
    put_hex(du, 16);
    put(" sw=");
    put_hex(sw & (C1 | IE), 4);
    put("\n");
}

/* FISTP m16, m32 and m64 of x with control word cw; C1 after the m64 store, IE of all three. */
static void fist(const char *name, u16 cw, T80 x) {
    u16 w, sw;
    u32 l;
    u64 q;
    __asm__ volatile("fninit\n\tfldcw %4\n\tfldt %5\n\tfistps %0\n\tfldt %5\n\tfistpl %1\n\tfldt %5\n\t"
                     "fistpll %2\n\tfnstsw %%ax\n\tfninit"
                     : "=m"(w), "=m"(l), "=m"(q), "=a"(sw)
                     : "m"(cw), "m"(x));
    put(name);
    put("=");
    put_hex(w, 4);
    put(" ");
    put_hex(l, 8);
    put(" ");
    put_hex(q, 16);
    put(" sw=");
    put_hex(sw & (C1 | IE), 4);
    put("\n");
}

static void run(void) {
    const T80 one = mk80(0x8000000000000000ULL, 0x3fff), three = mk80(0xc000000000000000ULL, 0x4000),
              two = mk80(0x8000000000000000ULL, 0x4000), mone = mk80(0x8000000000000000ULL, 0xbfff),
              zero = mk80(0, 0), mzero = mk80(0, 0x8000),
              one_ulp = mk80(0x8000000000000001ULL, 0x3fff),     /* 1 + 2^-63 */
              all_ones = mk80(0xffffffffffffffffULL, 0x3fff),    /* 2 - 2^-63 */
              tiny70 = mk80(0x8000000000000000ULL, 0x3fff - 70), /* 2^-70 */
              half = mk80(0x8000000000000000ULL, 0x3ffe),
              min_norm = mk80(0x8000000000000000ULL, 0x0001),
              min_norm_odd = mk80(0xc000000000000001ULL, 0x0001),
              max = mk80(0xffffffffffffffffULL, 0x7ffe),
              denorm = mk80(0x0000000000000003ULL, 0x0000),
              unnormal = mk80(0x4000000000000000ULL, 0x3fff),
              qnan_small = mk80(0xc000000000000001ULL, 0x7fff),
              qnan_big = mk80(0xc000000000000100ULL, 0x7fff),
              snan_big = mk80(0x8000000000001000ULL, 0x7fff),
              snan_small = mk80(0x8000000000000010ULL, 0x7fff);

    /* Rounding of each operation in every mode, at 64, 53 and 24 bits. */
    op4("div_1_3", 3, one, three, 0x0300u);
    op4("div_1_3_pc53", 3, one, three, PC53);
    op4("div_1_3_pc24", 3, one, three, PC24);
    op4("div_2_m3", 3, two, mk80(0xc000000000000000ULL, 0xc000), 0x0300u);
    op4("sqrt_2", 4, two, one, 0x0300u);
    op4("sqrt_3_pc53", 4, three, one, PC53);
    op4("mul_ulp_ulp", 2, one_ulp, one_ulp, 0x0300u);
    op4("mul_ones_ones", 2, all_ones, all_ones, 0x0300u);
    op4("mul_ones_ones_pc53", 2, all_ones, all_ones, PC53);
    op4("sub_1_tiny70", 1, one, tiny70, 0x0300u);
    op4("add_ulp_pc53", 0, one_ulp, mk80(0x8000000000000400ULL, 0x3fbf), PC53);
    op4("add_ulp_pc24", 0, one_ulp, mk80(0x8000000000000000ULL, 0x3fff - 24), PC24);
    op4("add_zero_pc24", 0, all_ones, zero, PC24);
    /* Exact cancellation: +0, or -0 when rounding down. */
    op4("sub_cancel", 1, one_ulp, one_ulp, 0x0300u);
    op4("sub_ulp_1", 1, one_ulp, one, 0x0300u);
    /* Denormal and underflowing results, and overflow. */
    op4("mul_min_half", 2, min_norm, half, 0x0300u);
    op4("mul_minodd_half", 2, min_norm_odd, half, 0x0300u);
    op4("mul_min_min", 2, min_norm, min_norm, 0x0300u);
    op4("mul_max_2", 2, max, two, 0x0300u);
    op4("mul_max_2_pc53", 2, max, two, PC53);
    OP("add_denorm_denorm", CW_NEAR, "faddp", denorm, denorm);
    OP("div_denorm_min", CW_NEAR, "fdiv %%st(1), %%st", denorm, min_norm);
    OP("div_min_max", CW_NEAR, "fdiv %%st(1), %%st", min_norm, max);
    /* Invalid operations and division by zero. */
    OP("div_1_0", CW_NEAR, "fdiv %%st(1), %%st", one, zero);
    OP("div_m1_0", CW_NEAR, "fdiv %%st(1), %%st", mone, zero);
    OP("div_0_0", CW_NEAR, "fdiv %%st(1), %%st", zero, zero);
    OP("sqrt_m1", CW_NEAR, "fsqrt", mone, one);
    OP("sqrt_m0", CW_NEAR, "fsqrt", mzero, one);
    OP("add_unnormal", CW_NEAR, "faddp", unnormal, one);
    OP("mul_0_inf", CW_NEAR, "fmulp", zero, mk80(0x8000000000000000ULL, 0x7fff));
    /* NaN propagation: the QNaN operand, else the larger significand, quieted. */
    OP("nan_q_1", CW_NEAR, "faddp", qnan_small, one);
    OP("nan_1_q", CW_NEAR, "faddp", one, qnan_small);
    OP("nan_qs_qb", CW_NEAR, "faddp", qnan_small, qnan_big);
    OP("nan_qb_qs", CW_NEAR, "faddp", qnan_big, qnan_small);
    OP("nan_qs_sb", CW_NEAR, "faddp", qnan_small, snan_big);
    OP("nan_sb_qs", CW_NEAR, "faddp", snan_big, qnan_small);
    OP("nan_ss_sb", CW_NEAR, "faddp", snan_small, snan_big);
    OP("nan_s_1", CW_NEAR, "faddp", snan_small, one);
    /* FXAM on encodings the x87 rejects and on a pseudo-denormal. */
    OP("fxam_unnormal", CW_NEAR, "fxam", unnormal, one);
    OP("fxam_m_unnormal", CW_NEAR, "fxam", mk80(0x4000000000000000ULL, 0xbfff), one);
    OP("fxam_pseudo_denormal", CW_NEAR, "fxam", mk80(0x8000000000000000ULL, 0x0000), one);
    OP("fxam_pseudo_inf", CW_NEAR, "fxam", mk80(0, 0x7fff), one);
    OP("fxam_pseudo_nan", CW_NEAR, "fxam", mk80(0x4000000000000000ULL, 0x7fff), one);
    OP("fxam_snan", CW_NEAR, "fxam", snan_small, one);
    /* Comparisons: -0 equals +0, NaN is unordered. */
    OP("fcom_m0_0", CW_NEAR, "fcom %%st(1)", mzero, zero);
    OP("fcom_1_ulp", CW_NEAR, "fcom %%st(1)", one, one_ulp);
    OP("fcom_ulp_1", CW_NEAR, "fcom %%st(1)", one_ulp, one);
    OP("fucom_nan", CW_NEAR, "fucom %%st(1)", qnan_small, one);
    OP("ftst_denorm", CW_NEAR, "ftst", mk80(0x10, 0x8000), one);
    /* FPREM and FPREM1: quotient bits, the nearest quotient one further from zero. */
    OP("fprem1_3_4", CW_NEAR, "fprem1", three, mk80(0x8000000000000000ULL, 0x4001));
    OP("fprem1_5_2", CW_NEAR, "fprem1", mk80(0xa000000000000000ULL, 0x4001), two);
    OP("fprem_m7_5_2", CW_NEAR, "fprem", mk80(0xf000000000000000ULL, 0xc001), two);
    OP("fprem_ulp_1", CW_NEAR, "fprem", one_ulp, one);
    OP("fprem_ones_ulp", CW_NEAR, "fprem", mk80(0xffffffffffffffffULL, 0x403d), one_ulp);
    OP("fprem_denorm", CW_NEAR, "fprem", mk80(0xb000000000000000ULL, 0x0005), mk80(0x7, 0));
    /* FSCALE: a truncated scale and a denormal result rounded in two modes. */
    OP("fscale_2_9", CW_NEAR, "fscale", one, mk80(0xb999999999999800ULL, 0x4000));
    OP("fscale_m0_5", CW_NEAR, "fscale", three, mk80(0x8000000000000000ULL, 0xbffe));
    OP("fscale_denorm", CW_NEAR, "fscale", one_ulp, mk80(0x8034000000000000ULL, 0xc00d));
    OP("fscale_round_up", CW_UP, "fscale", one_ulp, mk80(0x8034000000000000ULL, 0xc00d));
    /* FXTRACT of a denormal: its true exponent and a normalized significand. */
    OP("fxtract_denorm_sig", CW_NEAR, "fxtract", denorm, one);
    OP("fxtract_denorm_exp", CW_NEAR, "fxtract\n\tfstp %%st(0)", denorm, one);
    OP("fxtract_0", CW_NEAR, "fxtract\n\tfstp %%st(0)", mzero, one);
    /* FRNDINT of a value just above a tie and of a denormal rounded up. */
    OP("frndint_tie_even", CW_NEAR, "frndint", mk80(0xa000000000000000ULL, 0x4000), one);
    OP("frndint_near_tie", CW_NEAR, "frndint", mk80(0xa000000000000001ULL, 0x4000), one);
    OP("frndint_denorm_up", CW_UP, "frndint", denorm, one);
    OP("frndint_m_denorm_up", CW_UP, "frndint", mk80(0x3, 0x8000), one);

    /* FST m32 and m64 in every mode: a value between floats, a float denormal, a double
       denormal and an overflow. */
    const T80 between = mk80(0x8000000200000001ULL, 0x3fff); /* 1 + 2^-30 + 2^-63 */
    const T80 f_den = mk80(0xc000000000000001ULL, 0x3fff - 140);
    const T80 d_den = mk80(0xa000000000000000ULL, 0x3fff - 1070);
    const T80 huge = mk80(0x8000000000000000ULL, 0x3fff + 1100);
    const T80 m_between = mk80(0x8000000200000001ULL, 0xbfff);
    const T80 *vals[5] = {&between, &f_den, &d_den, &huge, &m_between};
    const char *const vnames[5] = {"fst_between", "fst_fden", "fst_dden", "fst_huge", "fst_mbetween"};
    for (int v = 0; v < 5; v++) {
        for (int i = 0; i < 4; i++) {
            char nm[48];
            unsigned n = 0;
            for (const char *s = vnames[v]; *s; s++) nm[n++] = *s;
            nm[n++] = '_';
            for (const char *s = RC_NAME[i]; *s; s++) nm[n++] = *s;
            nm[n] = 0;
            fst(nm, RC[i], *vals[v]);
        }
    }
    fst("fst_snan", CW_NEAR, snan_small);
    fst("fst_unnormal", CW_NEAR, unnormal);

    /* FIST limits: ties, 2^31 - 0.5, -2^63, 2^63 and a NaN. */
    fist("fist_2_5", CW_NEAR, mk80(0xa000000000000000ULL, 0x4000));
    fist("fist_m3_5", CW_NEAR, mk80(0xe000000000000000ULL, 0xc000));
    fist("fist_2p31_m_half_near", CW_NEAR, mk80(0xffffffff00000000ULL, 0x401d));
    fist("fist_2p31_m_half_chop", CW_CHOP, mk80(0xffffffff00000000ULL, 0x401d));
    fist("fist_m32768_5_up", CW_UP, mk80(0x8000800000000000ULL, 0xc00e));
    fist("fist_m2p63", CW_NEAR, mk80(0x8000000000000000ULL, 0xc03e));
    fist("fist_2p63", CW_NEAR, mk80(0x8000000000000000ULL, 0x403e));
    fist("fist_qnan", CW_NEAR, qnan_small);
    fist("fist_m_tiny_down", CW_DOWN, mk80(0x8000000000000000ULL, 0xbf00));

    /* FILD m16, m32 and m64 of their most negative values, and FLD of an f32 SNaN and an f64
       denormal. */
    {
        static const short w = -32768;
        static const int l = (int)0x80000000u;
        static const long long q = (long long)0x8000000000000000ULL;
        static const u32 snan32 = 0x7f800001u;
        static const u64 den64 = 0x0000000000000003ULL;
        T80 r[5];
        u16 sw;
        __asm__ volatile("fninit\n\tfilds %6\n\tfstpt %0\n\tfildl %7\n\tfstpt %1\n\tfildll %8\n\tfstpt %2\n\t"
                         "flds %9\n\tfstpt %3\n\tfldl %10\n\tfstpt %4\n\tfnstsw %%ax\n\tfninit"
                         : "=m"(r[0]), "=m"(r[1]), "=m"(r[2]), "=m"(r[3]), "=m"(r[4]), "=a"(sw)
                         : "m"(w), "m"(l), "m"(q), "m"(snan32), "m"(den64));
        line("fild_m16_min", &r[0], 0);
        line("fild_m32_min", &r[1], 0);
        line("fild_m64_min", &r[2], 0);
        line("fld_f32_snan", &r[3], sw & IE);
        line("fld_f64_denorm", &r[4], 0);
    }
}

#ifdef _WIN32
void WINAPI entry(void) {
    run();
    out_bytes(g_buf, g_len);
    ExitProcess(0);
}
#else
int main(void) {
    run();
    out_bytes(g_buf, g_len);
    return 0;
}
#endif
