/* Known-answer cases for the x86 (32-bit) lifter: SSE through SSE4.2, AES-NI, PCLMULQDQ, SHA,
 * POPCNT/LZCNT/BMI1/BMI2/ADX/MOVBE/CRC32, RCL/RCR, ENTER, AAM/AAD/SALC and the x87 (FXAM,
 * FSCALE, FPREM, FPREM1, FXTRACT, the transcendental instructions, FNSTENV/FLDENV,
 * FNSAVE/FRSTOR, FXSAVE/FXRSTOR and control-word rounding).
 *
 * crates/rosettost-cli/tests/e2e_x86_semantics.rs builds it with i686-w64-mingw32-gcc, lifts it
 * with --host-binary, runs it and compares every line with x86sem_cases.expected, the output of
 * this file built natively with gcc -m32 and run on an x86-64 CPU (the test shows the command).
 * The transcendental x87 lines are compared with the host C library instead
 * (x86sem_x87_host.c). The AES, SHA and CRC32C results are the published test vectors, and the
 * carry-less products are checked against a scalar reference here in the fixture.
 */
#include <immintrin.h>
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
typedef union {
    u8 b[16];
    u16 w[8];
    u32 d[4];
    u64 q[2];
    float f[4];
    double df[2];
} __attribute__((aligned(16))) V;

static char g_buf[32768];
static unsigned g_len;

static void put(const char *s) {
    while (*s) g_buf[g_len++] = *s++;
}
static void put_hex(u64 v, int digits) {
    for (int i = digits - 1; i >= 0; i--) g_buf[g_len++] = "0123456789abcdef"[(v >> (4 * i)) & 15];
}
static void line_v(const char *name, const V *v) {
    put(name);
    put("=");
    for (int i = 15; i >= 0; i--) put_hex(v->b[i], 2);
    put("\n");
}
static void line_u(const char *name, u64 v, int digits) {
    put(name);
    put("=");
    put_hex(v, digits);
    put("\n");
}
static void line_80(const char *name, const u8 *p) {
    put(name);
    put("=");
    for (int i = 9; i >= 0; i--) put_hex(p[i], 2);
    put("\n");
}

/* Flags the instructions under test define: OF SF ZF PF CF. */
#define FLAGS_ALL 0x8C5u

static V A = {.b = {0x81, 0xa6, 0xcb, 0xf0, 0x15, 0x3a, 0x5f, 0x84, 0xa9, 0xce, 0xf3, 0x18, 0x3d, 0x62, 0x87, 0xac}};
static V B = {.b = {0x2c, 0x87, 0xe2, 0x3d, 0x98, 0xf3, 0x4e, 0xa9, 0x04, 0x5f, 0xba, 0x15, 0x70, 0xcb, 0x26, 0x81}};
static V M = {.b = {0x80, 0x00, 0xff, 0x7f, 0x81, 0x01, 0x00, 0x80, 0xc0, 0x40, 0x00, 0xff, 0x80, 0x80, 0x00, 0x01}};
static V CNT = {.q = {5, 0}};
/* 1.5, -2.25, a quiet NaN with a payload, 1e10 / 0.75, +inf, 2.0, a negative NaN */
static V FA = {.d = {0x3fc00000u, 0xc0100000u, 0x7fc12345u, 0x501502f9u}};
static V FB = {.d = {0x3f400000u, 0x7f800000u, 0x40000000u, 0xffc54321u}};
/* 1.5, a NaN / -0.1, 7.0 / 2.5, -2.5 */
static V DA = {.q = {0x3ff8000000000000ULL, 0x7ff8000000012345ULL}};
static V DB = {.q = {0xbfb999999999999aULL, 0x401c000000000000ULL}};
static V DC = {.q = {0x4004000000000000ULL, 0xc004000000000000ULL}};
/* 7, -9, INT_MAX, INT_MIN as integers; 2.5f, -2.5f, 1e10f, -0.5f as floats */
static V IA = {.d = {7u, 0xfffffff7u, 0x7fffffffu, 0x80000000u}};
static V FC = {.d = {0x40200000u, 0xc0200000u, 0x501502f9u, 0xbf000000u}};
/* "hello world" needle search */
static V S1 = {.b = "hello world, wo"};
static V S2 = {.b = "wor"};

/* xmm0 = *a, xmm1 = *b, then `ins`, then print xmm0. %2 is *b in memory. */
#define X2(name, ins, a, b)                                                                   \
    do {                                                                                      \
        V r_;                                                                                 \
        __asm__ volatile("movdqu %1, %%xmm0\n\tmovdqu %2, %%xmm1\n\t" ins "\n\tmovdqu %%xmm0, %0" \
                         : "=m"(r_)                                                           \
                         : "m"(a), "m"(b)                                                     \
                         : "xmm0", "xmm1", "eax", "ecx", "cc", "memory");                    \
        line_v(name, &r_);                                                                    \
    } while (0)
/* Same, but prints eax and the flags the instruction defines (masked by `mask`). */
#define XG(name, ins, a, b, mask)                                                             \
    do {                                                                                      \
        u32 r_, f_;                                                                           \
        __asm__ volatile("movdqu %2, %%xmm0\n\tmovdqu %3, %%xmm1\n\tmovl $0x5a5a5a5a, %%eax\n\t" \
                         "movl $0x77, %%ecx\n\t" ins "\n\tpushfl\n\tpopl %1\n\tmovl %%eax, %0"     \
                         : "=r"(r_), "=r"(f_)                                                 \
                         : "m"(a), "m"(b)                                                     \
                         : "xmm0", "xmm1", "eax", "ecx", "cc", "memory");                    \
        put(name);                                                                            \
        put("=");                                                                             \
        put_hex(r_, 8);                                                                       \
        put(" f=");                                                                           \
        put_hex(f_ & (mask), 3);                                                              \
        put("\n");                                                                            \
    } while (0)

static void sse_integer(void) {
    X2("paddb", "paddb %%xmm1, %%xmm0", A, B);
    X2("paddw", "paddw %%xmm1, %%xmm0", A, B);
    X2("paddd", "paddd %%xmm1, %%xmm0", A, B);
    X2("paddd_m", "paddd %2, %%xmm0", A, B);
    X2("paddq", "paddq %%xmm1, %%xmm0", A, B);
    X2("psubb", "psubb %%xmm1, %%xmm0", A, B);
    X2("psubw", "psubw %%xmm1, %%xmm0", A, B);
    X2("psubd", "psubd %%xmm1, %%xmm0", A, B);
    X2("psubq", "psubq %2, %%xmm0", A, B);
    X2("paddsb", "paddsb %%xmm1, %%xmm0", A, B);
    X2("paddsw", "paddsw %%xmm1, %%xmm0", A, B);
    X2("paddusb", "paddusb %%xmm1, %%xmm0", A, B);
    X2("paddusw", "paddusw %%xmm1, %%xmm0", A, B);
    X2("psubsb", "psubsb %%xmm1, %%xmm0", A, B);
    X2("psubsw", "psubsw %%xmm1, %%xmm0", A, B);
    X2("psubusb", "psubusb %%xmm1, %%xmm0", A, B);
    X2("psubusw", "psubusw %%xmm1, %%xmm0", A, B);
    X2("pmullw", "pmullw %%xmm1, %%xmm0", A, B);
    X2("pmulhw", "pmulhw %%xmm1, %%xmm0", A, B);
    X2("pmulhuw", "pmulhuw %%xmm1, %%xmm0", A, B);
    X2("pmuludq", "pmuludq %%xmm1, %%xmm0", A, B);
    X2("pmaddwd", "pmaddwd %%xmm1, %%xmm0", A, B);
    X2("pavgb", "pavgb %%xmm1, %%xmm0", A, B);
    X2("pavgw", "pavgw %%xmm1, %%xmm0", A, B);
    X2("pminub", "pminub %%xmm1, %%xmm0", A, B);
    X2("pmaxub", "pmaxub %%xmm1, %%xmm0", A, B);
    X2("pminsw", "pminsw %%xmm1, %%xmm0", A, B);
    X2("pmaxsw", "pmaxsw %%xmm1, %%xmm0", A, B);
    X2("psadbw", "psadbw %%xmm1, %%xmm0", A, B);
    X2("pcmpeqb", "pcmpeqb %%xmm1, %%xmm0", A, M);
    X2("pcmpeqw", "pcmpeqw %%xmm0, %%xmm0", A, B);
    X2("pcmpeqd", "pcmpeqd %%xmm1, %%xmm0", B, B);
    X2("pcmpeqq", "pcmpeqq %%xmm1, %%xmm0", A, B);
    X2("pcmpgtb", "pcmpgtb %%xmm1, %%xmm0", A, B);
    X2("pcmpgtw", "pcmpgtw %%xmm1, %%xmm0", A, B);
    X2("pcmpgtd", "pcmpgtd %%xmm1, %%xmm0", A, B);
    X2("pcmpgtq", "pcmpgtq %%xmm1, %%xmm0", A, B);
    X2("pand", "pand %%xmm1, %%xmm0", A, B);
    X2("pandn", "pandn %%xmm1, %%xmm0", A, B);
    X2("por", "por %%xmm1, %%xmm0", A, B);
    X2("pxor", "pxor %2, %%xmm0", A, B);
    X2("packsswb", "packsswb %%xmm1, %%xmm0", A, B);
    X2("packssdw", "packssdw %%xmm1, %%xmm0", A, B);
    X2("packuswb", "packuswb %%xmm1, %%xmm0", A, B);
    X2("packusdw", "packusdw %%xmm1, %%xmm0", A, B);
    X2("punpcklbw", "punpcklbw %%xmm1, %%xmm0", A, B);
    X2("punpcklwd", "punpcklwd %%xmm1, %%xmm0", A, B);
    X2("punpckldq", "punpckldq %%xmm1, %%xmm0", A, B);
    X2("punpcklqdq", "punpcklqdq %%xmm1, %%xmm0", A, B);
    X2("punpckhbw", "punpckhbw %%xmm1, %%xmm0", A, B);
    X2("punpckhwd", "punpckhwd %%xmm1, %%xmm0", A, B);
    X2("punpckhdq", "punpckhdq %%xmm1, %%xmm0", A, B);
    X2("punpckhqdq", "punpckhqdq %2, %%xmm0", A, B);
    X2("pshufd", "pshufd $0x1b, %%xmm1, %%xmm0", A, B);
    X2("pshufd_m", "pshufd $0x4e, %2, %%xmm0", A, B);
    X2("pshuflw", "pshuflw $0xb1, %%xmm1, %%xmm0", A, B);
    X2("pshufhw", "pshufhw $0x4e, %%xmm1, %%xmm0", A, B);
    X2("pslldq", "pslldq $3, %%xmm0", A, B);
    X2("psrldq", "psrldq $5, %%xmm0", A, B);
    X2("psrldq16", "psrldq $16, %%xmm0", A, B);
    X2("psllw", "psllw $3, %%xmm0", A, B);
    X2("psllw17", "psllw $17, %%xmm0", A, B);
    X2("pslld", "pslld $9, %%xmm0", A, B);
    X2("psllq", "psllq $33, %%xmm0", A, B);
    X2("psrlw", "psrlw $3, %%xmm0", A, B);
    X2("psrld", "psrld $31, %%xmm0", A, B);
    X2("psrlq", "psrlq $1, %%xmm0", A, B);
    X2("psraw", "psraw $5, %%xmm0", A, B);
    X2("psrad", "psrad $40, %%xmm0", A, B);
    X2("psllw_x", "psllw %%xmm1, %%xmm0", A, CNT);
    X2("psrld_x", "psrld %%xmm1, %%xmm0", A, CNT);
    X2("psrlq_m", "psrlq %2, %%xmm0", A, CNT);
    X2("psraw_x", "psraw %%xmm1, %%xmm0", A, CNT);
    X2("psllq_big", "psllq %%xmm1, %%xmm0", A, B);
    /* SSSE3 */
    X2("pshufb", "pshufb %%xmm1, %%xmm0", A, B);
    X2("pshufb_m", "pshufb %2, %%xmm0", A, M);
    X2("palignr", "palignr $5, %%xmm1, %%xmm0", A, B);
    X2("palignr_m", "palignr $12, %2, %%xmm0", A, B);
    X2("palignr20", "palignr $20, %%xmm1, %%xmm0", A, B);
    X2("phaddw", "phaddw %%xmm1, %%xmm0", A, B);
    X2("phaddd", "phaddd %%xmm1, %%xmm0", A, B);
    X2("phaddsw", "phaddsw %%xmm1, %%xmm0", A, B);
    X2("phsubw", "phsubw %%xmm1, %%xmm0", A, B);
    X2("phsubd", "phsubd %%xmm1, %%xmm0", A, B);
    X2("pmaddubsw", "pmaddubsw %%xmm1, %%xmm0", A, B);
    X2("pmulhrsw", "pmulhrsw %%xmm1, %%xmm0", A, B);
    X2("psignb", "psignb %%xmm1, %%xmm0", A, M);
    X2("psignw", "psignw %%xmm1, %%xmm0", A, B);
    X2("psignd", "psignd %%xmm1, %%xmm0", A, B);
    X2("pabsb", "pabsb %%xmm1, %%xmm0", A, A);
    X2("pabsw", "pabsw %%xmm1, %%xmm0", A, B);
    X2("pabsd", "pabsd %2, %%xmm0", A, B);
    /* SSE4.1 */
    X2("pmaxud", "pmaxud %%xmm1, %%xmm0", A, B);
    X2("pmaxud_m", "pmaxud %2, %%xmm0", A, B);
    X2("pminud", "pminud %%xmm1, %%xmm0", A, B);
    X2("pmaxsd", "pmaxsd %%xmm1, %%xmm0", A, B);
    X2("pminsd", "pminsd %%xmm1, %%xmm0", A, B);
    X2("pmaxsb", "pmaxsb %%xmm1, %%xmm0", A, B);
    X2("pminsb", "pminsb %%xmm1, %%xmm0", A, B);
    X2("pmaxuw", "pmaxuw %%xmm1, %%xmm0", A, B);
    X2("pminuw", "pminuw %%xmm1, %%xmm0", A, B);
    X2("pmulld", "pmulld %%xmm1, %%xmm0", A, B);
    X2("pmuldq", "pmuldq %%xmm1, %%xmm0", A, B);
    X2("pblendw", "pblendw $0xa5, %%xmm1, %%xmm0", A, B);
    X2("blendps", "blendps $5, %%xmm1, %%xmm0", A, B);
    X2("blendpd", "blendpd $1, %2, %%xmm0", A, B);
    X2("mpsadbw", "mpsadbw $5, %%xmm1, %%xmm0", A, B);
    X2("phminposuw", "phminposuw %%xmm1, %%xmm0", A, B);
    X2("pmovzxbw", "pmovzxbw %%xmm1, %%xmm0", A, B);
    X2("pmovsxbw", "pmovsxbw %%xmm1, %%xmm0", A, B);
    X2("pmovzxwd", "pmovzxwd %2, %%xmm0", A, B);
    X2("pmovsxwd", "pmovsxwd %%xmm1, %%xmm0", A, B);
    X2("pmovsxbd", "pmovsxbd %%xmm1, %%xmm0", A, B);
    X2("pmovzxdq", "pmovzxdq %%xmm1, %%xmm0", A, B);
    X2("pmovsxdq", "pmovsxdq %%xmm1, %%xmm0", A, B);
    X2("pinsrb", "movl $0x1234abcd, %%eax\n\tpinsrb $11, %%eax, %%xmm0", A, B);
    X2("pinsrw", "movl $0x1234abcd, %%eax\n\tpinsrw $5, %%eax, %%xmm0", A, B);
    X2("pinsrd", "movl $0x1234abcd, %%eax\n\tpinsrd $1, %%eax, %%xmm0", A, B);
    X2("pinsrd_m", "pinsrd $3, %2, %%xmm0", A, B);
    XG("pextrb", "pextrb $9, %%xmm0, %%eax", A, B, 0);
    XG("pextrw", "pextrw $3, %%xmm0, %%eax", A, B, 0);
    XG("pextrd", "pextrd $2, %%xmm0, %%eax", A, B, 0);
    XG("extractps", "extractps $3, %%xmm0, %%eax", A, B, 0);
    XG("pmovmskb", "pmovmskb %%xmm0, %%eax", A, B, 0);
    XG("ptest", "ptest %%xmm1, %%xmm0", A, B, FLAGS_ALL);
    XG("ptest_z", "pandn %%xmm1, %%xmm0\n\tptest %%xmm1, %%xmm0", B, B, FLAGS_ALL);
    /* SSE4.2 string compares: equal-ordered substring search, then equal-any. */
    XG("pcmpistri", "movdqu %3, %%xmm1\n\tmovdqu %2, %%xmm0\n\tpcmpistri $0x0c, %%xmm0, %%xmm1\n\tmovl %%ecx, %%eax", S1, S2,
       FLAGS_ALL);
    XG("pcmpistri_any", "pcmpistri $0x00, %%xmm1, %%xmm0\n\tmovl %%ecx, %%eax", S1, S2, FLAGS_ALL);
    X2("pcmpistrm", "pcmpistrm $0x40, %%xmm1, %%xmm0", S1, S2);
    XG("pcmpestri", "movl $11, %%eax\n\tmovl $3, %%edx\n\tpcmpestri $0x0c, %%xmm1, %%xmm0\n\tmovl %%ecx, %%eax", S1, S2,
       FLAGS_ALL);
}

static void sse_moves(void) {
    X2("movd_in", "movl $0xdeadbeef, %%eax\n\tmovd %%eax, %%xmm0", A, B);
    XG("movd_out", "movd %%xmm1, %%eax", A, B, 0);
    X2("movd_m", "movd %2, %%xmm0", A, B);
    X2("movq_m", "movq %2, %%xmm0", A, B);
    X2("movq_r", "movq %%xmm1, %%xmm0", A, B);
    X2("movss_r", "movss %%xmm1, %%xmm0", A, B);
    X2("movss_m", "movss %2, %%xmm0", A, B);
    X2("movsd_r", "movsd %%xmm1, %%xmm0", A, B);
    X2("movsd_m", "movsd %2, %%xmm0", A, B);
    X2("movlpd_m", "movlpd %2, %%xmm0", A, B);
    X2("movhpd_m", "movhpd %2, %%xmm0", A, B);
    X2("movlps_m", "movlps %2, %%xmm0", A, B);
    X2("movhps_m", "movhps %2, %%xmm0", A, B);
    X2("movlhps", "movlhps %%xmm1, %%xmm0", A, B);
    X2("movhlps", "movhlps %%xmm1, %%xmm0", A, B);
    X2("movaps_m", "movaps %2, %%xmm0", A, B);
    X2("movdqa", "movdqa %%xmm1, %%xmm0", A, B);
    V st;
    st = A;
    __asm__ volatile("movdqu %1, %%xmm1\n\tmovlps %%xmm1, %0" : "+m"(st) : "m"(B) : "xmm1");
    line_v("movlps_st", &st);
    st = A;
    __asm__ volatile("movdqu %1, %%xmm1\n\tmovhpd %%xmm1, %0" : "+m"(st) : "m"(B) : "xmm1");
    line_v("movhpd_st", &st);
    st = A;
    __asm__ volatile("movdqu %1, %%xmm1\n\tmovss %%xmm1, %0" : "+m"(st) : "m"(B) : "xmm1");
    line_v("movss_st", &st);
    st = A;
    __asm__ volatile("movdqu %1, %%xmm1\n\tmovq %%xmm1, %0" : "+m"(st) : "m"(B) : "xmm1");
    line_v("movq_st", &st);
    st = A;
    __asm__ volatile("movdqu %1, %%xmm1\n\tpextrw $6, %%xmm1, %0" : "+m"(st.w[3]) : "m"(B) : "xmm1");
    line_v("pextrw_st", &st);
    u32 nt = 0;
    __asm__ volatile("movl $0x600df00d, %%eax\n\tmovnti %%eax, %0" : "=m"(nt) : : "eax");
    line_u("movnti", nt, 8);
}

static void sse_float(void) {
    X2("addps", "addps %%xmm1, %%xmm0", FA, FB);
    X2("subps", "subps %%xmm1, %%xmm0", FA, FB);
    X2("mulps", "mulps %2, %%xmm0", FA, FB);
    X2("divps", "divps %%xmm1, %%xmm0", FA, FB);
    X2("minps", "minps %%xmm1, %%xmm0", FA, FB);
    X2("maxps", "maxps %%xmm1, %%xmm0", FA, FB);
    X2("sqrtps", "sqrtps %%xmm1, %%xmm0", FA, FA);
    X2("cmpeqps", "cmpps $0, %%xmm1, %%xmm0", FA, FB);
    X2("cmpltps", "cmpps $1, %%xmm1, %%xmm0", FA, FB);
    X2("cmpunordps", "cmpps $3, %%xmm1, %%xmm0", FA, FB);
    X2("cmpnleps", "cmpps $6, %%xmm1, %%xmm0", FA, FB);
    X2("andnps", "andnps %%xmm1, %%xmm0", FA, FB);
    X2("xorps", "xorps %%xmm1, %%xmm0", FA, FB);
    X2("shufps", "shufps $0x9c, %%xmm1, %%xmm0", FA, FB);
    X2("unpcklps", "unpcklps %%xmm1, %%xmm0", FA, FB);
    X2("unpckhps", "unpckhps %%xmm1, %%xmm0", FA, FB);
    X2("haddps", "haddps %%xmm1, %%xmm0", FA, FB);
    X2("hsubps", "hsubps %%xmm1, %%xmm0", FA, FB);
    X2("addsubps", "addsubps %%xmm1, %%xmm0", FA, FB);
    X2("roundps", "roundps $1, %%xmm1, %%xmm0", FA, FC);
    X2("dpps", "dpps $0xf1, %%xmm1, %%xmm0", FC, FC);
    X2("insertps", "insertps $0x5d, %%xmm1, %%xmm0", FA, FB);
    X2("insertps_m", "insertps $0x90, %2, %%xmm0", FA, FB);
    X2("cvtdq2ps", "cvtdq2ps %%xmm1, %%xmm0", FA, IA);
    X2("cvtps2dq", "cvtps2dq %%xmm1, %%xmm0", FA, FC);
    X2("cvttps2dq", "cvttps2dq %%xmm1, %%xmm0", FA, FC);
    X2("cvtps2pd", "cvtps2pd %%xmm1, %%xmm0", FA, FC);
    X2("addpd", "addpd %%xmm1, %%xmm0", DA, DB);
    X2("subpd", "subpd %2, %%xmm0", DA, DB);
    X2("mulpd", "mulpd %%xmm1, %%xmm0", DA, DB);
    X2("divpd", "divpd %%xmm1, %%xmm0", DA, DB);
    X2("minpd", "minpd %%xmm1, %%xmm0", DA, DB);
    X2("maxpd", "maxpd %%xmm1, %%xmm0", DB, DA);
    X2("sqrtpd", "sqrtpd %%xmm1, %%xmm0", DA, DB);
    X2("cmplepd", "cmppd $2, %%xmm1, %%xmm0", DA, DB);
    X2("andpd", "andpd %%xmm1, %%xmm0", DA, DB);
    X2("shufpd", "shufpd $1, %%xmm1, %%xmm0", DA, DB);
    X2("unpcklpd", "unpcklpd %%xmm1, %%xmm0", DA, DB);
    X2("unpckhpd", "unpckhpd %%xmm1, %%xmm0", DA, DB);
    X2("haddpd", "haddpd %%xmm1, %%xmm0", DB, DC);
    X2("addsubpd", "addsubpd %%xmm1, %%xmm0", DB, DC);
    X2("dppd", "dppd $0x31, %%xmm1, %%xmm0", DB, DC);
    X2("roundpd", "roundpd $2, %%xmm1, %%xmm0", DA, DC);
    X2("cvtpd2ps", "cvtpd2ps %%xmm1, %%xmm0", DA, DB);
    X2("cvtpd2dq", "cvtpd2dq %%xmm1, %%xmm0", DA, DC);
    X2("cvttpd2dq", "cvttpd2dq %%xmm1, %%xmm0", DA, DA);
    X2("cvtdq2pd", "cvtdq2pd %%xmm1, %%xmm0", DA, IA);
    X2("addss", "addss %%xmm1, %%xmm0", FA, FB);
    X2("subss_m", "subss %2, %%xmm0", FA, FB);
    X2("mulss", "mulss %%xmm1, %%xmm0", FA, FB);
    X2("divss", "divss %%xmm1, %%xmm0", FB, FA);
    X2("minss", "minss %%xmm1, %%xmm0", FA, FB);
    X2("maxss", "maxss %%xmm1, %%xmm0", FA, FB);
    X2("sqrtss", "sqrtss %%xmm1, %%xmm0", FA, FB);
    X2("cmpltss", "cmpss $1, %%xmm1, %%xmm0", FB, FA);
    X2("addsd", "addsd %%xmm1, %%xmm0", DA, DB);
    X2("subsd", "subsd %%xmm1, %%xmm0", DA, DB);
    X2("mulsd_m", "mulsd %2, %%xmm0", DA, DB);
    X2("divsd", "divsd %%xmm1, %%xmm0", DA, DB);
    X2("minsd", "minsd %%xmm1, %%xmm0", DA, DB);
    X2("maxsd", "maxsd %%xmm1, %%xmm0", DA, DB);
    X2("sqrtsd", "sqrtsd %%xmm1, %%xmm0", DA, DC);
    X2("cmplesd", "cmpsd $2, %%xmm1, %%xmm0", DB, DA);
    X2("cvtss2sd", "cvtss2sd %%xmm1, %%xmm0", DA, FA);
    X2("cvtsd2ss", "cvtsd2ss %%xmm1, %%xmm0", FA, DB);
    X2("roundsd", "roundsd $3, %%xmm1, %%xmm0", DA, DC);
    X2("roundss", "roundss $0, %2, %%xmm0", FA, FC);
    X2("cvtsi2sd", "movl $-12345, %%eax\n\tcvtsi2sd %%eax, %%xmm0", DA, DB);
    X2("cvtsi2ss_m", "cvtsi2ss %2, %%xmm0", FA, IA);
    XG("cvtsd2si", "cvtsd2si %%xmm1, %%eax", DA, DC, 0);
    XG("cvttsd2si_m", "cvttsd2si %3, %%eax", DA, DB, 0);
    XG("cvtsd2si_nan", "cvtsd2si %%xmm0, %%eax\n\tshufpd $1, %%xmm0, %%xmm0\n\tcvtsd2si %%xmm0, %%eax", DA, DB, 0);
    XG("cvtss2si", "cvtss2si %%xmm1, %%eax", DA, FC, 0);
    XG("cvttss2si_m", "cvttss2si %3, %%eax", DA, FC, 0);
    XG("movmskps", "movmskps %%xmm0, %%eax", FB, FB, 0);
    XG("movmskpd", "movmskpd %%xmm0, %%eax", DB, DB, 0);
    XG("ucomisd_lt", "ucomisd %%xmm1, %%xmm0", DB, DA, FLAGS_ALL);
    XG("ucomisd_gt", "ucomisd %%xmm1, %%xmm0", DA, DB, FLAGS_ALL);
    XG("ucomisd_eq", "ucomisd %%xmm0, %%xmm0", DA, DB, FLAGS_ALL);
    XG("comisd_un", "shufpd $1, %%xmm0, %%xmm0\n\tcomisd %%xmm1, %%xmm0", DA, DB, FLAGS_ALL);
    XG("ucomiss_m", "ucomiss %3, %%xmm0", FA, FB, FLAGS_ALL);
    XG("comiss", "comiss %%xmm1, %%xmm0", FB, FA, FLAGS_ALL);
    /* MXCSR rounding: round down, then convert 2.5 and -2.5. */
    u32 csr_before = 0, csr_down = 0, lo = 0, hi = 0, csr_m = 0x3f80;
    __asm__ volatile("stmxcsr %0" : "=m"(csr_before));
    __asm__ volatile("ldmxcsr %4\n\tstmxcsr %0\n\tmovdqu %5, %%xmm1\n\tcvtsd2si %%xmm1, %1\n\tshufpd $1, %%xmm1, %%xmm1\n\t"
                     "cvtsd2si %%xmm1, %2\n\tldmxcsr %3"
                     : "=m"(csr_down), "=r"(lo), "=r"(hi)
                     : "m"(csr_before), "m"(csr_m), "m"(DC)
                     : "xmm1");
    /* The sticky exception flags (bits 5:0) are not modelled. */
    line_u("stmxcsr", csr_before & ~0x3fu, 8);
    line_u("mxcsr_down", csr_down, 8);
    line_u("cvt_down", ((u64)hi << 32) | lo, 16);
}

/* --- AES-NI: FIPS-197 appendix C.1 (AES-128) --- */
#define KEXP(k, rcon)                                                                         \
    do {                                                                                      \
        __m128i t_ = _mm_aeskeygenassist_si128(k, rcon);                                      \
        t_ = _mm_shuffle_epi32(t_, 0xff);                                                     \
        k = _mm_xor_si128(k, _mm_slli_si128(k, 4));                                           \
        k = _mm_xor_si128(k, _mm_slli_si128(k, 4));                                           \
        k = _mm_xor_si128(k, _mm_slli_si128(k, 4));                                           \
        k = _mm_xor_si128(k, t_);                                                             \
    } while (0)

static void aes(void) {
    static const u8 key[16] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
                               0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f};
    static const u8 pt[16] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
                              0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
    __m128i rk[11];
    __m128i k = _mm_loadu_si128((const __m128i *)key);
    rk[0] = k;
    KEXP(k, 0x01); rk[1] = k;
    KEXP(k, 0x02); rk[2] = k;
    KEXP(k, 0x04); rk[3] = k;
    KEXP(k, 0x08); rk[4] = k;
    KEXP(k, 0x10); rk[5] = k;
    KEXP(k, 0x20); rk[6] = k;
    KEXP(k, 0x40); rk[7] = k;
    KEXP(k, 0x80); rk[8] = k;
    KEXP(k, 0x1b); rk[9] = k;
    KEXP(k, 0x36); rk[10] = k;
    __m128i s = _mm_xor_si128(_mm_loadu_si128((const __m128i *)pt), rk[0]);
    for (int i = 1; i < 10; i++) s = _mm_aesenc_si128(s, rk[i]);
    s = _mm_aesenclast_si128(s, rk[10]);
    V ct, back;
    _mm_storeu_si128((__m128i *)ct.b, s);
    s = _mm_xor_si128(s, rk[10]);
    for (int i = 9; i > 0; i--) s = _mm_aesdec_si128(s, _mm_aesimc_si128(rk[i]));
    s = _mm_aesdeclast_si128(s, rk[0]);
    _mm_storeu_si128((__m128i *)back.b, s);
    /* Printed in memory byte order, the way the standard writes the vectors. */
    put("aes128_ct=");
    for (int i = 0; i < 16; i++) put_hex(ct.b[i], 2);
    put("\naes128_pt=");
    for (int i = 0; i < 16; i++) put_hex(back.b[i], 2);
    put("\n");
    X2("aesenc", "aesenc %%xmm1, %%xmm0", A, B);
    X2("aesenc_m", "aesenc %2, %%xmm0", A, B);
    X2("aesenclast", "aesenclast %%xmm1, %%xmm0", A, B);
    X2("aesdec", "aesdec %%xmm1, %%xmm0", A, B);
    X2("aesdeclast", "aesdeclast %2, %%xmm0", A, B);
    X2("aesimc", "aesimc %%xmm1, %%xmm0", A, B);
    X2("aeskeygenassist", "aeskeygenassist $0x1b, %%xmm1, %%xmm0", A, B);
}

/* --- PCLMULQDQ against a scalar carry-less multiply --- */
static void clmul_ref(u64 a, u64 b, u64 out[2]) {
    out[0] = out[1] = 0;
    for (int i = 0; i < 64; i++) {
        if ((b >> i) & 1) {
            out[0] ^= a << i;
            if (i) out[1] ^= a >> (64 - i);
        }
    }
}

static void clmul(void) {
    V r[4];
    __asm__ volatile("movdqu %4, %%xmm0\n\tpclmulqdq $0x00, %5, %%xmm0\n\tmovdqu %%xmm0, %0\n\t"
                     "movdqu %4, %%xmm0\n\tpclmulqdq $0x01, %5, %%xmm0\n\tmovdqu %%xmm0, %1\n\t"
                     "movdqu %4, %%xmm0\n\tmovdqu %5, %%xmm1\n\tpclmulqdq $0x10, %%xmm1, %%xmm0\n\tmovdqu %%xmm0, %2\n\t"
                     "movdqu %4, %%xmm0\n\tpclmulqdq $0x11, %%xmm1, %%xmm0\n\tmovdqu %%xmm0, %3"
                     : "=m"(r[0]), "=m"(r[1]), "=m"(r[2]), "=m"(r[3])
                     : "m"(A), "m"(B)
                     : "xmm0", "xmm1");
    static const char *names[4] = {"pclmul00", "pclmul01", "pclmul10", "pclmul11"};
    int ok = 1;
    for (int i = 0; i < 4; i++) {
        u64 ref[2];
        clmul_ref(A.q[i & 1], B.q[i >> 1], ref);
        ok &= ref[0] == r[i].q[0] && ref[1] == r[i].q[1];
        line_v(names[i], &r[i]);
    }
    line_u("pclmul_matches_ref", ok, 1);
}

/* --- SHA-1 and SHA-256 of "abc", one block --- */
#define SHA1_GROUP(i, f)                                                                      \
    do {                                                                                      \
        if ((i) > 0) e = _mm_sha1nexte_epu32(prev, w[(i) & 3]);                               \
        prev = abcd;                                                                          \
        abcd = _mm_sha1rnds4_epu32(abcd, e, f);                                               \
        if ((i) < 16) {                                                                       \
            /* w[i + 4] = msg2(msg1(w[i], w[i + 1]) ^ w[i + 2], w[i + 3]) */                  \
            __m128i n_ = _mm_xor_si128(_mm_sha1msg1_epu32(w[(i) & 3], w[((i) + 1) & 3]), w[((i) + 2) & 3]); \
            w[(i) & 3] = _mm_sha1msg2_epu32(n_, w[((i) + 3) & 3]);                            \
        }                                                                                     \
    } while (0)

static void sha1(void) {
    u8 msg[64];
    for (int i = 0; i < 64; i++) msg[i] = 0;
    msg[0] = 'a'; msg[1] = 'b'; msg[2] = 'c'; msg[3] = 0x80; msg[63] = 24;
    static const u32 h0[5] = {0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u, 0xc3d2e1f0u};
    const __m128i mask = _mm_set_epi64x(0x0001020304050607ULL, 0x08090a0b0c0d0e0fULL);
    __m128i abcd = _mm_shuffle_epi32(_mm_loadu_si128((const __m128i *)h0), 0x1b);
    __m128i e0 = _mm_set_epi32((int)h0[4], 0, 0, 0);
    __m128i abcd_save = abcd, w[4], prev = abcd, e;
    for (int i = 0; i < 4; i++) w[i] = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)(msg + 16 * i)), mask);
    e = _mm_add_epi32(e0, w[0]);
    SHA1_GROUP(0, 0); SHA1_GROUP(1, 0); SHA1_GROUP(2, 0); SHA1_GROUP(3, 0); SHA1_GROUP(4, 0);
    SHA1_GROUP(5, 1); SHA1_GROUP(6, 1); SHA1_GROUP(7, 1); SHA1_GROUP(8, 1); SHA1_GROUP(9, 1);
    SHA1_GROUP(10, 2); SHA1_GROUP(11, 2); SHA1_GROUP(12, 2); SHA1_GROUP(13, 2); SHA1_GROUP(14, 2);
    SHA1_GROUP(15, 3); SHA1_GROUP(16, 3); SHA1_GROUP(17, 3); SHA1_GROUP(18, 3); SHA1_GROUP(19, 3);
    e0 = _mm_sha1nexte_epu32(prev, e0);
    abcd = _mm_shuffle_epi32(_mm_add_epi32(abcd, abcd_save), 0x1b);
    V out;
    _mm_storeu_si128((__m128i *)out.b, abcd);
    put("sha1_abc=");
    for (int i = 0; i < 4; i++) put_hex(out.d[i], 8);
    put_hex((u32)_mm_extract_epi32(e0, 3), 8);
    put("\n");
}

static void sha256(void) {
    static const u32 k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    static const u32 h0[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                              0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    u8 msg[64];
    for (int i = 0; i < 64; i++) msg[i] = 0;
    msg[0] = 'a'; msg[1] = 'b'; msg[2] = 'c'; msg[3] = 0x80; msg[63] = 24;
    const __m128i mask = _mm_set_epi64x(0x0c0d0e0f08090a0bULL, 0x0405060700010203ULL);
    __m128i tmp = _mm_shuffle_epi32(_mm_loadu_si128((const __m128i *)&h0[0]), 0xb1);  /* CDAB */
    __m128i st1 = _mm_shuffle_epi32(_mm_loadu_si128((const __m128i *)&h0[4]), 0x1b); /* EFGH */
    __m128i st0 = _mm_alignr_epi8(tmp, st1, 8);                                       /* ABEF */
    st1 = _mm_blend_epi16(st1, tmp, 0xf0);                                            /* CDGH */
    __m128i save0 = st0, save1 = st1, w[4];
    for (int i = 0; i < 4; i++) w[i] = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)(msg + 16 * i)), mask);
    for (int g = 0; g < 16; g++) {
        if (g >= 4) {
            /* w[g] = msg2(msg1(w[g - 4], w[g - 3]) + alignr(w[g - 1], w[g - 2], 4), w[g - 1]) */
            __m128i n = _mm_add_epi32(_mm_sha256msg1_epu32(w[g & 3], w[(g + 1) & 3]),
                                      _mm_alignr_epi8(w[(g + 3) & 3], w[(g + 2) & 3], 4));
            w[g & 3] = _mm_sha256msg2_epu32(n, w[(g + 3) & 3]);
        }
        __m128i m = _mm_add_epi32(w[g & 3], _mm_loadu_si128((const __m128i *)&k[4 * g]));
        st1 = _mm_sha256rnds2_epu32(st1, st0, m);
        st0 = _mm_sha256rnds2_epu32(st0, st1, _mm_shuffle_epi32(m, 0x0e));
    }
    st0 = _mm_add_epi32(st0, save0);
    st1 = _mm_add_epi32(st1, save1);
    tmp = _mm_shuffle_epi32(st0, 0x1b);    /* FEBA */
    st1 = _mm_shuffle_epi32(st1, 0xb1);    /* DCHG */
    st0 = _mm_blend_epi16(tmp, st1, 0xf0); /* DCBA */
    st1 = _mm_alignr_epi8(st1, tmp, 8);    /* ABEF */
    V lo, hi;
    _mm_storeu_si128((__m128i *)lo.b, st0);
    _mm_storeu_si128((__m128i *)hi.b, st1);
    put("sha256_abc=");
    for (int i = 0; i < 4; i++) put_hex(lo.d[i], 8);
    for (int i = 0; i < 4; i++) put_hex(hi.d[i], 8);
    put("\n");
}

static void sha_single(void) {
    X2("sha1rnds4_0", "sha1rnds4 $0, %%xmm1, %%xmm0", A, B);
    X2("sha1rnds4_3", "sha1rnds4 $3, %2, %%xmm0", A, B);
    X2("sha1nexte", "sha1nexte %%xmm1, %%xmm0", A, B);
    X2("sha1msg1", "sha1msg1 %%xmm1, %%xmm0", A, B);
    X2("sha1msg2", "sha1msg2 %%xmm1, %%xmm0", A, B);
    X2("sha256msg1", "sha256msg1 %%xmm1, %%xmm0", A, B);
    X2("sha256msg2", "sha256msg2 %2, %%xmm0", A, B);
    V r;
    __asm__ volatile("movdqu %1, %%xmm2\n\tmovdqu %2, %%xmm1\n\tmovdqu %3, %%xmm0\n\tsha256rnds2 %%xmm0, %%xmm1, %%xmm2\n\t"
                     "movdqu %%xmm2, %0"
                     : "=m"(r)
                     : "m"(A), "m"(B), "m"(M)
                     : "xmm0", "xmm1", "xmm2");
    line_v("sha256rnds2", &r);
}

/* --- CRC32C ("123456789" is 0xe3069283) and the scalar bit instructions --- */
static void crc(void) {
    static const char s[] = "123456789";
    u32 c8 = 0xffffffffu, c32 = 0xffffffffu;
    for (int i = 0; i < 9; i++) __asm__("crc32b %1, %0" : "+r"(c8) : "rm"((u8)s[i]));
    u32 w0, w1;
    __builtin_memcpy(&w0, s, 4);
    __builtin_memcpy(&w1, s + 4, 4);
    __asm__("crc32l %1, %0" : "+r"(c32) : "rm"(w0));
    __asm__("crc32l %1, %0" : "+r"(c32) : "m"(w1));
    __asm__("crc32b %1, %0" : "+r"(c32) : "rm"((u8)s[8]));
    u32 c16 = 0x12345678u;
    __asm__("crc32w %1, %0" : "+r"(c16) : "rm"((u16)0xbeef));
    line_u("crc32c_bytes", ~c8, 8);
    line_u("crc32c_dwords", ~c32, 8);
    line_u("crc32w", c16, 8);
}


#define CF 0x001u
#define PF 0x004u
#define ZF 0x040u
#define SF 0x080u
#define OF 0x800u

/* eax after `ins` (ecx = v, edx = d, eax = 0x5a5a5a5a before it) and the flags in `mask`. */
#define G1(name, idx, ins, v, d, mask)                                                        \
    do {                                                                                      \
        u32 r_, f_;                                                                           \
        __asm__ volatile("movl %2, %%ecx\n\tmovl %3, %%edx\n\tmovl $0x5a5a5a5a, %%eax\n\t" ins "\n\t" \
                         "pushfl\n\tpopl %1"                                                  \
                         : "=&a"(r_), "=&r"(f_)                                               \
                         : "g"((u32)(v)), "g"((u32)(d))                                       \
                         : "ecx", "edx", "esi", "cc");                                        \
        put(name);                                                                            \
        if ((idx) >= 0) put_hex((u32)(idx), 1);                                               \
        put("=");                                                                             \
        put_hex(r_, 8);                                                                       \
        put(" f=");                                                                           \
        put_hex(f_ & (mask), 3);                                                              \
        put("\n");                                                                            \
    } while (0)

static void scalar_bits(void) {
    static const u32 vals[5] = {0, 1, 0x80000000u, 0x00f0f000u, 0xffffffffu};
    for (int i = 0; i < 5; i++) {
        u32 v = vals[i];
        G1("tzcnt", i, "tzcnt %%ecx, %%eax", v, 0, CF | ZF);
        G1("lzcnt", i, "lzcnt %%ecx, %%eax", v, 0, CF | ZF);
        G1("popcnt", i, "popcnt %%ecx, %%eax", v, 0, OF | SF | ZF | PF | CF);
        G1("tzcntw", i, "tzcntw %%cx, %%ax", v >> 8, 0, CF | ZF);
        G1("lzcntw", i, "lzcntw %%cx, %%ax", v >> 8, 0, CF | ZF);
        G1("blsr", i, "blsr %%ecx, %%eax", v, 0, OF | SF | ZF | CF);
        G1("blsi", i, "blsi %%ecx, %%eax", v, 0, OF | SF | ZF | CF);
        G1("blsmsk", i, "blsmsk %%ecx, %%eax", v, 0, OF | SF | ZF | CF);
    }
    G1("andn", -1, "andn %%ecx, %%edx, %%eax", 0xf0f0ff00u, 0x0ff00ff0u, OF | SF | ZF | CF);
    G1("andn_z", -1, "andn %%ecx, %%edx, %%eax", 0x0ff00ff0u, 0x0ff00ff0u, OF | SF | ZF | CF);
    G1("bextr", -1, "bextr %%edx, %%ecx, %%eax", 0x12345678u, 0x0804u, OF | ZF | CF);
    G1("bextr_far", -1, "bextr %%edx, %%ecx, %%eax", 0x12345678u, 0x0828u, OF | ZF | CF);
    G1("bzhi", -1, "bzhi %%edx, %%ecx, %%eax", 0xffffffffu, 5, OF | SF | ZF | CF);
    G1("bzhi_far", -1, "bzhi %%edx, %%ecx, %%eax", 0x87654321u, 40, OF | SF | ZF | CF);
    G1("pdep", -1, "pdep %%edx, %%ecx, %%eax", 0x000000b5u, 0xf0f0f00fu, 0);
    G1("pext", -1, "pext %%edx, %%ecx, %%eax", 0x12345678u, 0xff00f00fu, 0);
    G1("rorx", -1, "rorx $7, %%ecx, %%eax", 0x12345678u, 0, 0);
    G1("sarx", -1, "sarx %%edx, %%ecx, %%eax", 0x87654321u, 35, 0);
    G1("shlx", -1, "shlx %%edx, %%ecx, %%eax", 0x87654321u, 35, 0);
    G1("shrx", -1, "shrx %%edx, %%ecx, %%eax", 0x87654321u, 35, 0);
    G1("mulx_hi", -1, "mulx %%ecx, %%esi, %%eax", 0xfedcba98u, 0x9abcdef1u, 0);
    G1("mulx_lo", -1, "mulx %%ecx, %%eax, %%esi", 0xfedcba98u, 0x9abcdef1u, 0);
    G1("adcx", -1, "stc\n\tmovl $0xffffffff, %%eax\n\tadcx %%ecx, %%eax", 0, 0, CF | OF);
    G1("adox", -1, "movl $0x7fffffff, %%edx\n\taddl $1, %%edx\n\tadox %%ecx, %%eax", 0xa5a5a5a5u, 0, CF | OF);
    G1("cmc_set", -1, "clc\n\tcmc", 0, 0, CF);
    G1("cmc_clear", -1, "stc\n\tcmc", 0, 0, CF);
    G1("salc_cf", -1, "stc\n\t.byte 0xd6", 0, 0, 0);
    G1("salc_nc", -1, "clc\n\t.byte 0xd6", 0, 0, 0);
    G1("aam", -1, "movl $0x12345657, %%eax\n\taam", 0, 0, SF | ZF | PF);
    G1("aam16", -1, "movl $0x123456fe, %%eax\n\t.byte 0xd4, 0x10", 0, 0, SF | ZF | PF);
    G1("aad", -1, "movl $0x12340807, %%eax\n\taad", 0, 0, SF | ZF | PF);
    G1("aad16", -1, "movl $0x12340f0f, %%eax\n\t.byte 0xd5, 0x10", 0, 0, SF | ZF | PF);
    G1("aad_zero", -1, "movl $0x12340000, %%eax\n\taad", 0, 0, SF | ZF | PF);
    u32 be = 0x11223344u, be_out = 0;
    u16 be16 = 0xa1b2;
    u32 ld = 0, ldw = 0x5a5a5a5au;
    __asm__ volatile("movbe %2, %0\n\tmovl $0xcafef00d, %%eax\n\tmovbe %%eax, %1\n\tmovbew %3, %%ax\n\tmovl %%eax, %4"
                     : "=r"(ld), "=m"(be_out), "+m"(be), "+m"(be16), "=m"(ldw)
                     :
                     : "eax");
    line_u("movbe_ld", ld, 8);
    line_u("movbe_st", be_out, 8);
    line_u("movbew_ld", ldw, 8);
}

/* RCL and RCR on 8, 16 and 32 bits for every count 0-33 and both carries in, hashed: the
   result (upper bits included) and CF, plus OF where it is defined (a count of 1). */
static u32 fnv(u32 h, u32 v) {
    for (int i = 0; i < 4; i++) h = (h ^ ((v >> (8 * i)) & 0xff)) * 16777619u;
    return h;
}
#define RC_SWEEP(name, ins, value)                                                            \
    do {                                                                                      \
        u32 h_ = 2166136261u;                                                                 \
        for (u32 cin = 0; cin < 2; cin++)                                                     \
            for (u32 n = 0; n < 34; n++) {                                                    \
                u32 r_, f_;                                                                   \
                __asm__ volatile("movl %2, %%eax\n\tmovl %3, %%ecx\n\tbtl $0, %4\n\t" ins "\n\tpushfl\n\tpopl %1" \
                                 : "=&a"(r_), "=&r"(f_)                                       \
                                 : "g"((u32)(value)), "g"(n), "r"(cin)                        \
                                 : "ecx", "cc");                                              \
                h_ = fnv(fnv(h_, r_), f_ & (CF | ((n & 31) == 1 ? OF : 0)));                  \
            }                                                                                 \
        line_u(name, h_, 8);                                                                  \
    } while (0)

static void rotate_carry(void) {
    RC_SWEEP("rclb_sweep", "rclb %%cl, %%al", 0x123456a5u);
    RC_SWEEP("rcrb_sweep", "rcrb %%cl, %%al", 0x123456a5u);
    RC_SWEEP("rclw_sweep", "rclw %%cl, %%ax", 0x1234b00du);
    RC_SWEEP("rcrw_sweep", "rcrw %%cl, %%ax", 0x1234b00du);
    RC_SWEEP("rcll_sweep", "rcll %%cl, %%eax", 0x8000c001u);
    RC_SWEEP("rcrl_sweep", "rcrl %%cl, %%eax", 0x8000c001u);
    G1("rcr1", -1, "movl $0x80000001, %%eax\n\tstc\n\trcrl $1, %%eax", 0, 0, CF | OF);
    G1("rcl1", -1, "movl $0x40000001, %%eax\n\tclc\n\trcll $1, %%eax", 0, 0, CF | OF);
    G1("rcr_al_cl", -1, "movl $0x12345681, %%eax\n\tmovb $3, %%cl\n\tstc\n\trcrb %%cl, %%al", 0, 0, CF);
    G1("rcl9", -1, "movl $0x12345681, %%eax\n\tmovb $9, %%cl\n\tclc\n\trclb %%cl, %%al", 0, 0, CF);
    /* The shrd-style 64-bit shift MSVC emits: shr edx, 1; rcr eax, 1 */
    G1("shr_rcr", -1, "movl $0x00000003, %%edx\n\tmovl $0x00000002, %%eax\n\tshrl $1, %%edx\n\trcrl $1, %%eax", 0, 0, CF);
    u32 mem = 0x80000001u, f;
    __asm__ volatile("stc\n\trcrl $1, %0\n\trcll $3, %0\n\tpushfl\n\tpopl %1" : "+m"(mem), "=r"(f) : : "cc");
    put("rc_mem=");
    put_hex(mem, 8);
    put(" f=");
    put_hex(f & CF, 3);
    put("\n");
}

/* ENTER with nesting levels 0, 1 and 3 on a fake frame: EBP's and ESP's distance from the old
   ESP, the saved EBP (relative to the fake frame), then the `level - 1` frame pointers copied
   from the fake frame and the new frame pointer (relative to the old ESP). */
static u32 g_frame[8] = {0x11111111u, 0x22222222u, 0x33333333u, 0x44444444u, 0, 0, 0, 0};
#define ENTER_CASE(name, ins, level)                                                          \
    do {                                                                                      \
        u32 o_[7];                                                                            \
        __asm__ volatile("pushl %%ebp\n\tmovl %1, %%ebp\n\tmovl %%esp, %%esi\n\t" ins "\n\t"  \
                         "movl %%ebp, %%eax\n\tsubl %%esi, %%eax\n\tmovl %%eax, 0(%0)\n\t"    \
                         "movl %%esp, %%eax\n\tsubl %%esi, %%eax\n\tmovl %%eax, 4(%0)\n\t"    \
                         "movl 0(%%ebp), %%eax\n\tsubl %1, %%eax\n\tmovl %%eax, 8(%0)\n\t"    \
                         "movl -4(%%ebp), %%eax\n\tmovl %%eax, 12(%0)\n\t"                     \
                         "movl -8(%%ebp), %%eax\n\tmovl %%eax, 16(%0)\n\t"                     \
                         "movl -12(%%ebp), %%eax\n\tmovl %%eax, 20(%0)\n\tmovl %%esi, 24(%0)\n\t" \
                         "leave\n\tpopl %%ebp"                                                \
                         :                                                                    \
                         : "b"(o_), "D"(&g_frame[4])                                          \
                         : "eax", "esi", "memory");                                           \
        put(name);                                                                            \
        put("=");                                                                             \
        if ((level) > 0) o_[2 + (level)] -= o_[6];                                            \
        for (int i_ = 0; i_ < 3 + (level); i_++) {                                            \
            put_hex(o_[i_], 8);                                                               \
            put(i_ < 2 + (level) ? " " : "\n");                                               \
        }                                                                                     \
    } while (0)

static void enter(void) {
    ENTER_CASE("enter0", "enter $16, $0", 0);
    ENTER_CASE("enter1", "enter $8, $1", 1);
    ENTER_CASE("enter3", "enter $12, $3", 3);
}

/* --- x87 --- */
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
static void line_sw(const char *name, u16 sw, u16 mask) {
    put(name);
    put("_sw=");
    put_hex(sw & mask, 4);
    put("\n");
}
#define C0 0x0100u
#define C1 0x0200u
#define C2 0x0400u
#define C3 0x4000u

/* ST0 = a, ST1 = b; run ins (which keeps two values), print ST0 (80 bits) and the status word
   bits in `mask`. */
#define F2(name, ins, x, y, mask)                                                             \
    do {                                                                                      \
        T80 r_;                                                                               \
        u16 sw_;                                                                              \
        __asm__ volatile("fldt %3\n\tfldt %2\n\t" ins "\n\tfnstsw %%ax\n\tfstpt %0\n\tfstp %%st(0)" \
                         : "=m"(r_), "=a"(sw_)                                                \
                         : "m"(x), "m"(y)                                                     \
                         : "cc");                                                             \
        line_80(name, r_.b);                                                                  \
        line_sw(name, sw_, mask);                                                             \
    } while (0)
/* Same for an instruction that pops (one value left). */
#define F2P(name, ins, x, y)                                                                  \
    do {                                                                                      \
        double r_;                                                                            \
        __asm__ volatile("fldt %2\n\tfldt %1\n\t" ins "\n\tfstpl %0" : "=m"(r_) : "m"(x), "m"(y)); \
        u64 u_;                                                                               \
        __builtin_memcpy(&u_, &r_, 8);                                                        \
        line_u(name, u_, 16);                                                                 \
    } while (0)
/* One operand in ST0; print ST0 rounded to double and C2. */
#define F1(name, ins, a)                                                                      \
    do {                                                                                      \
        double r_;                                                                            \
        u16 sw_;                                                                              \
        __asm__ volatile("fldt %2\n\t" ins "\n\tfnstsw %%ax\n\tfstpl %0" : "=m"(r_), "=a"(sw_) : "m"(a)); \
        u64 u_;                                                                               \
        __builtin_memcpy(&u_, &r_, 8);                                                        \
        line_u(name, u_, 16);                                                                 \
        line_sw(name, sw_, C2);                                                               \
    } while (0)
/* One operand; the instruction pushes a second value. Prints ST0 and ST1 rounded to double. */
#define F1PUSH(name, ins, a)                                                                  \
    do {                                                                                      \
        double r0_, r1_;                                                                      \
        __asm__ volatile("fldt %2\n\t" ins "\n\tfstpl %0\n\tfstpl %1" : "=m"(r0_), "=m"(r1_) : "m"(a)); \
        u64 u0_, u1_;                                                                         \
        __builtin_memcpy(&u0_, &r0_, 8);                                                      \
        __builtin_memcpy(&u1_, &r1_, 8);                                                      \
        put(name);                                                                            \
        put("=");                                                                             \
        put_hex(u0_, 16);                                                                     \
        put(" ");                                                                             \
        put_hex(u1_, 16);                                                                     \
        put("\n");                                                                            \
    } while (0)

static void x87(void) {
    __asm__ volatile("fninit");
    static const long double l17 = 17.0L, l5 = 5.0L, lm17 = -17.0L, lm5 = -5.0L, l18 = 18.0L, l7_5 = 7.5L, l2 = 2.0L,
                             l2_5 = 2.5L, l1 = 1.0L, l5_5 = 5.5L, lbig = 1e30L, l3 = 3.0L, l1_5 = 1.5L, l3_7 = 3.7L,
                             lm1 = -1.0L, lm2_9 = -2.9L, l0 = 0.0L, l20000 = 20000.0L, lm20000 = -20000.0L, l12 = 12.0L, lm0_375 = -0.375L,
                             l0_5 = 0.5L, lm1e5 = -1e5L, l1e19 = 1e19L, l0_7 = 0.7L, l0_6 = 0.6L, lm2 = -2.0L,
                             l0_3 = 0.3L, lm0_75 = -0.75L, l10 = 10.0L, l0_01 = 0.01L;
    T80 classes[10] = {
        mk80(0x8000000000000000ULL, 0x3fff), /* +1 */
        mk80(0, 0x8000),                     /* -0 */
        mk80(0x8000000000000000ULL, 0x7fff), /* +inf */
        mk80(0x8000000000000000ULL, 0xffff), /* -inf */
        mk80(0xc000000000000001ULL, 0x7fff), /* quiet NaN */
        mk80(1, 0x0000),                     /* +denormal */
        mk80(0x10, 0x8000),                  /* -denormal */
        mk80(0xffffffffffffffffULL, 0x7ffe), /* largest */
        mk80(0x8000000000000000ULL, 0x0001), /* smallest normal */
        mk80(0, 0x0000),                     /* +0 */
    };
    for (int i = 0; i < 10; i++) {
        u16 sw;
        __asm__ volatile("fldt %1\n\tfxam\n\tfnstsw %0\n\tfstp %%st(0)" : "=a"(sw) : "m"(classes[i]));
        put("fxam");
        put_hex((u32)i, 1);
        put("=");
        put_hex(sw & (C3 | C2 | C1 | C0), 4);
        put("\n");
    }
    /* FPREM and FPREM1: remainder and the quotient bits in C0 C3 C1. */
    F2("fprem_17_5", "fprem", l17, l5, C3 | C2 | C1 | C0);
    F2("fprem_m17_5", "fprem", lm17, l5, C3 | C2 | C1 | C0);
    F2("fprem_17_m5", "fprem", l17, lm5, C3 | C2 | C1 | C0);
    F2("fprem_5_5_2", "fprem", l5_5, l2, C3 | C2 | C1 | C0);
    F2("fprem1_17_5", "fprem1", l17, l5, C3 | C2 | C1 | C0);
    F2("fprem1_18_5", "fprem1", l18, l5, C3 | C2 | C1 | C0);
    F2("fprem1_7_5_2", "fprem1", l7_5, l2, C3 | C2 | C1 | C0);
    F2("fprem1_2_5_1", "fprem1", l2_5, l1, C3 | C2 | C1 | C0);
    F2("fprem_by_0", "fprem", l17, l0, C2);
    /* A large exponent difference takes several FPREM steps on the CPU; loop until C2 clears.
       The quotient bits of the last step are implementation-defined, so only C2 is compared. */
    F2("fprem_loop", "1:\n\tfprem\n\tfnstsw %%ax\n\tsahf\n\tjp 1b", lbig, l3, C2);
    F2("fprem1_loop", "1:\n\tfprem1\n\tfnstsw %%ax\n\tsahf\n\tjp 1b", lbig, l3, C2);
    /* FSCALE is exact. */
    F2("fscale_up", "fscale", l1_5, l3_7, 0);
    F2("fscale_down", "fscale", lm1, lm2_9, 0);
    F2("fscale_zero", "fscale", l3, l0, 0);
    F2("fscale_overflow", "fscale", l1, l20000, 0);
    F2("fscale_underflow", "fscale", l1, lm20000, 0);
    /* FXTRACT: significand in ST0, exponent in ST1. */
    F1PUSH("fxtract_12", "fxtract", l12);
    F1PUSH("fxtract_m0_375", "fxtract", lm0_375);
    /* Transcendental results, rounded to double. */
    F1("fsin_0_5", "fsin", l0_5);
    F1("fsin_3", "fsin", l3);
    F1("fsin_m1e5", "fsin", lm1e5);
    F1("fsin_1e19", "fsin", l1e19);
    F1("fcos_0_5", "fcos", l0_5);
    F1("fcos_2", "fcos", l2);
    F1("fcos_1e19", "fcos", l1e19);
    F1PUSH("fsincos_0_7", "fsincos", l0_7);
    F1PUSH("fptan_0_6", "fptan", l0_6);
    F2P("fpatan_1_m2", "fpatan", lm2, l1);
    F1("f2xm1_0_3", "f2xm1", l0_3);
    F1("f2xm1_m0_75", "f2xm1", lm0_75);
    F2P("fyl2x_10_0_5", "fyl2x", l10, l0_5);
    F2P("fyl2xp1_0_01_2", "fyl2xp1", l0_01, l2);
    /* Exact 64-bit integers and 80-bit values through the stack. */
    static const long long big[2] = {0x7fffffffffffffffLL, (long long)0x8000000000000001ULL};
    long long back[2];
    __asm__ volatile("fildll %2\n\tfistpll %0\n\tfildll %3\n\tfistpll %1"
                     : "=m"(back[0]), "=m"(back[1])
                     : "m"(big[0]), "m"(big[1]));
    line_u("fild_fistp_max", (u64)back[0], 16);
    line_u("fild_fistp_min1", (u64)back[1], 16);
    T80 fine = mk80(0x8000000000000001ULL, 0x3fff), fine_out;
    __asm__ volatile("fldt %1\n\tfstpt %0" : "=m"(fine_out) : "m"(fine));
    line_80("fld_fstp_m80", fine_out.b);
    /* Control-word rounding: arithmetic, FST m64, FIST and FRNDINT. */
    static const u16 cws[4] = {0x037f, 0x077f, 0x0b7f, 0x0f7f}; /* nearest, down, up, chop */
    T80 tiny = mk80(0x8000000000000000ULL, 0x3fff - 70);     /* 2^-70 */
    T80 fine60 = mk80(0x8000000000000010ULL, 0x3fff);         /* 1 + 2^-59 */
    static const long double l2_5n = -2.5L;
    for (int i = 0; i < 4; i++) {
        T80 sum;
        double d;
        int ip, in;
        long double rnd;
        __asm__ volatile("fldcw %5\n\tfld1\n\tfldt %6\n\tfaddp\n\tfstpt %0\n\tfldt %7\n\tfstpl %1\n\t"
                         "fldt %8\n\tfistpl %2\n\tfldt %9\n\tfistpl %3\n\tfldt %8\n\tfrndint\n\tfstpt %4\n\tfninit"
                         : "=m"(sum), "=m"(d), "=m"(ip), "=m"(in), "=m"(rnd)
                         : "m"(cws[i]), "m"(tiny), "m"(fine60), "m"(l2_5), "m"(l2_5n));
        u64 du;
        __builtin_memcpy(&du, &d, 8);
        put("rc");
        put_hex((u32)i, 1);
        put("_add=");
        for (int j = 9; j >= 0; j--) put_hex(sum.b[j], 2);
        put(" fst64=");
        put_hex(du, 16);
        put(" fist=");
        put_hex((u32)ip, 8);
        put(",");
        put_hex((u32)in, 8);
        put(" frndint=");
        for (int j = 9; j >= 0; j--) put_hex(((const u8 *)&rnd)[j], 2);
        put("\n");
    }
    /* FNSTENV and FLDENV: control word, status word (TOP = 6) and a rounding mode loaded back. */
    u32 env[7];
    u16 cw_after;
    int rounded;
    static const long double l2_2 = 2.2L;
    __asm__ volatile("fninit\n\tfld1\n\tfldz\n\tfnstenv %0\n\tfstp %%st(0)\n\tfstp %%st(0)" : "=m"(env));
    line_u("fnstenv_cw", env[0] & 0xffff, 4);
    line_u("fnstenv_sw", env[1] & 0xffff, 4);
    env[0] = (env[0] & 0xffff0000u) | 0x0b7f;
    __asm__ volatile("fldenv %2\n\tfldt %3\n\tfistpl %0\n\tfnstcw %1\n\tfninit"
                     : "=m"(rounded), "=m"(cw_after)
                     : "m"(env), "m"(l2_2));
    line_u("fldenv_fistp", (u32)rounded, 8);
    line_u("fldenv_cw", cw_after, 4);
    /* FNSAVE leaves the FPU initialized; FRSTOR brings both values back. */
    static u8 save[108];
    static const long double l3_25 = 3.25L, lm7_5 = -7.5L;
    u16 cw_saved, sw_saved, sw_back;
    double v0, v1;
    __asm__ volatile("fninit\n\tfldt %6\n\tfldt %7\n\tfnsave %0\n\tfnstcw %1\n\tfnstsw %2\n\tfrstor %0\n\tfstpl %3\n\t"
                     "fstpl %4\n\tfnstsw %5"
                     : "+m"(save), "=m"(cw_saved), "=m"(sw_saved), "=m"(v0), "=m"(v1), "=m"(sw_back)
                     : "m"(l3_25), "m"(lm7_5));
    u64 v0u, v1u;
    __builtin_memcpy(&v0u, &v0, 8);
    __builtin_memcpy(&v1u, &v1, 8);
    line_u("fnsave_cw", cw_saved, 4);
    line_u("fnsave_sw", sw_saved & 0x3800, 4);
    line_80("fnsave_st0", save + 28);
    line_u("frstor_st0", v0u, 16);
    line_u("frstor_st1", v1u, 16);
    line_u("frstor_sw", sw_back & 0x3800, 4);
    /* FXSAVE and FXRSTOR: x87 and XMM state through a 512-byte image. */
    static u8 fx[512] __attribute__((aligned(16)));
    static const long double l1_75 = 1.75L;
    double st_back;
    V xmm_back;
    __asm__ volatile("fninit\n\tfldt %3\n\tmovdqu %4, %%xmm1\n\tfxsave %0\n\tfstp %%st(0)\n\tfldz\n\tpxor %%xmm1, %%xmm1\n\t"
                     "fxrstor %0\n\tfstpl %1\n\tmovdqu %%xmm1, %2"
                     : "+m"(fx), "=m"(st_back), "=m"(xmm_back)
                     : "m"(l1_75), "m"(A)
                     : "xmm1");
    u64 stu;
    __builtin_memcpy(&stu, &st_back, 8);
    line_u("fxsave_cw", fx[0] | (fx[1] << 8), 4);
    line_u("fxsave_sw", (fx[2] | (fx[3] << 8)) & 0x3800, 4);
    line_u("fxsave_mxcsr", (fx[24] | (fx[25] << 8) | ((u32)fx[26] << 16) | ((u32)fx[27] << 24)) & ~0x3fu, 8);
    line_80("fxsave_st0", fx + 32);
    line_v("fxsave_xmm1", (const V *)(fx + 176));
    line_u("fxrstor_st0", stu, 16);
    line_v("fxrstor_xmm1", &xmm_back);
    __asm__ volatile("fninit");
}

static void run(void) {
    sse_integer();
    sse_moves();
    sse_float();
    aes();
    clmul();
    sha1();
    sha256();
    sha_single();
    crc();
    scalar_bits();
    rotate_carry();
    enter();
    x87();
    out_bytes(g_buf, g_len);
}

#ifdef _WIN32
void WINAPI entry(void) {
    run();
    ExitProcess(0);
}
#else
int main(void) {
    run();
    return 0;
}
#endif
