/* Float math, float<->int conversions, string instructions and 64-bit division for the x86 lifter.
 * Built twice by e2e_x86_review.rs: as an i686 PE (lifted by rosettost) and natively with gcc -m32.
 * Both builds must print the same line. */
#ifdef _WIN32
#include <windows.h>
static void out_bytes(const char *s, unsigned n) {
    DWORD w = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, n, &w, NULL);
}
#else
#include <unistd.h>
static void out_bytes(const char *s, unsigned n) { (void)!write(1, s, n); }
#endif

#define NOINLINE __attribute__((noinline))

static char g_buf[1024];
static unsigned g_len;

static void put(const char *s) {
    while (*s) g_buf[g_len++] = *s++;
}
static void put_i(long long v) {
    char b[24];
    int i = 23;
    b[i] = 0;
    unsigned long long u = v < 0 ? -(unsigned long long)v : (unsigned long long)v;
    do { b[--i] = (char)('0' + u % 10); u /= 10; } while (u);
    if (v < 0) b[--i] = '-';
    put(b + i);
}
static void kv(const char *k, long long v) {
    put(k);
    put("=");
    put_i(v);
    put(" ");
}

volatile double g_a = 3.5, g_b = -1.25, g_zero = 0.0, g_big = 1e10, g_neg = -7.9, g_tenth = 0.1;
volatile float g_fa = 2.75f, g_fb = 0.5f;
volatile int g_ia = -7;
volatile long long g_la = -123456789012345LL, g_lb = 1000;
volatile unsigned long long g_ua = 0xFFFFFFFFFFULL;
volatile long double g_ld = 1.5L;

NOINLINE float f_mul(float x, float y) { return x * y + 1.0f; }
NOINLINE double d_poly(double x) { return ((x * 2.0 - 1.5) * x + 0.25) / 4.0; }
NOINLINE double d_mix(double a, double b, double c, double d) { return (a * b - c * d) / (a + d); }
NOINLINE double d_sqrt(double x) { return __builtin_sqrt(x); }
NOINLINE int d_to_i(double x) { return (int)x; }
NOINLINE long long d_to_ll(double x) { return (long long)x; }
NOINLINE unsigned d_to_u(double x) { return (unsigned)x; }
NOINLINE double i_to_d(int x) { return x; }
NOINLINE double ll_to_d(long long x) { return (double)x; }
NOINLINE double ull_to_d(unsigned long long x) { return (double)x; }
NOINLINE float d_to_f(double x) { return (float)x; }
NOINLINE double d_min(double x, double y) { return x < y ? x : y; }
NOINLINE double d_negabs(double x) { return -__builtin_fabs(x); }
NOINLINE int d_cmp(double x, double y) {
    return (x < y) | ((x == y) << 1) | ((x > y) << 2) | ((x != y) << 3);
}
NOINLINE long double ld_ops(long double x) { return x * 3 - 0.5L; }

static long long scaled(double v) { return (long long)(v * 1000000.0); }

/* FCOM ST(0) compares ST(0) with itself ("equal", C3 set), and FXCH ST(0) is a no-op; neither may
   use ST(1). Returns the C3/C2/C0 bits after the compare, times 10, plus the value left in ST(0). */
static int asm_fcom_fxch_st0(void) {
    unsigned short sw;
    double top;
    __asm__ volatile("fld1\n\tfldz\n\tfcom %%st(0)\n\tfnstsw %%ax\n\tfxch %%st(0)\n\tfstpl %1\n\tfstp %%st(0)"
                     : "=a"(sw), "=m"(top)
                     :
                     : "cc");
    return ((sw & 0x4500) >> 8) * 10 + (int)top;
}

/* --- String instructions (inline asm, so both builds run the same instructions) --- */
static unsigned asm_strlen(const char *s) {
    unsigned n;
    __asm__ volatile("cld\n\txorl %%eax, %%eax\n\tmovl $-1, %%ecx\n\trepne scasb\n\tnotl %%ecx\n\tdecl %%ecx"
                     : "=&c"(n), "+D"(s)
                     :
                     : "eax", "memory", "cc");
    return n;
}
/* -1/0/1 like memcmp, times 100, plus the bytes REPE CMPSB left unexamined. */
static int asm_memcmp(const char *a, const char *b, unsigned n) {
    int r;
    __asm__ volatile("cld\n\txorl %%eax, %%eax\n\ttestl %%ecx, %%ecx\n\trepe cmpsb\n\tseta %%al\n\tsbbl $0, %%eax"
                     : "=&a"(r), "+S"(a), "+D"(b), "+c"(n)
                     :
                     : "memory", "cc");
    return r * 100 + (int)n;
}
/* Compares word arrays backwards (DF=1); returns the words left when the first difference was hit. */
static unsigned asm_cmps_back(const unsigned short *a, const unsigned short *b, unsigned n) {
    const unsigned short *ea = a + n - 1, *eb = b + n - 1;
    __asm__ volatile("std\n\trepe cmpsw\n\tcld" : "+S"(ea), "+D"(eb), "+c"(n) : : "memory", "cc");
    return n;
}
static unsigned asm_lodsum(const unsigned char *p, unsigned n) {
    unsigned sum = 0;
    __asm__ volatile("cld\n1:\n\tlodsb\n\tmovzbl %%al, %%eax\n\taddl %%eax, %0\n\tloop 1b"
                     : "+r"(sum), "+S"(p), "+c"(n)
                     :
                     : "eax", "memory", "cc");
    return sum;
}
static unsigned asm_lodsw_lodsd(const void *p) {
    unsigned w, d;
    __asm__ volatile("cld\n\tlodsw\n\tmovzwl %%ax, %0\n\tlodsl\n\tmovl %%eax, %1"
                     : "=&r"(w), "=&r"(d), "+S"(p)
                     :
                     : "eax", "memory", "cc");
    return w + d;
}
/* Index of `v` in `arr` via REPNE SCASD, or n if absent. */
static unsigned asm_scasd(const unsigned *arr, unsigned n, unsigned v) {
    unsigned left = n;
    __asm__ volatile("cld\n\trepne scasl\n\tjne 1f\n\tincl %%ecx\n\tjmp 2f\n1:\n\txorl %%ecx, %%ecx\n2:"
                     : "+c"(left), "+D"(arr)
                     : "a"(v)
                     : "memory", "cc");
    return n - left;
}

/* --- Integer odds and ends --- */
static int asm_cx8(volatile unsigned long long *p, unsigned long long expect, unsigned long long desired,
                   unsigned long long *seen) {
    unsigned lo = (unsigned)expect, hi = (unsigned)(expect >> 32);
    unsigned char ok;
    __asm__ volatile("lock cmpxchg8b %1\n\tsete %0"
                     : "=q"(ok), "+m"(*p), "+a"(lo), "+d"(hi)
                     : "b"((unsigned)desired), "c"((unsigned)(desired >> 32))
                     : "memory", "cc");
    *seen = ((unsigned long long)hi << 32) | lo;
    return ok;
}
static unsigned asm_pushfd(void) {
    unsigned f;
    __asm__ volatile("xorl %0, %0\n\tstc\n\tpushfl\n\tpopl %0" : "=&r"(f) : : "cc");
    return f & 0x8C5u; /* OF SF ZF PF CF */
}
static unsigned asm_popfd(void) {
    unsigned char o, s, z, cf;
    __asm__ volatile("pushl $0x8C3\n\tpopfl\n\tseto %0\n\tsets %1\n\tsetz %2\n\tsetc %3"
                     : "=q"(o), "=q"(s), "=q"(z), "=q"(cf)
                     :
                     : "cc");
    return (unsigned)o * 1000 + s * 100 + z * 10 + cf;
}
static unsigned asm_id_toggle(void) {
    unsigned before, after;
    __asm__ volatile("pushfl\n\tpopl %0\n\tmovl %0, %1\n\txorl $0x200000, %1\n\tpushl %1\n\tpopfl\n\tpushfl\n\tpopl %1\n\tpushl %0\n\tpopfl"
                     : "=&r"(before), "=&r"(after)
                     :
                     : "cc");
    return ((before ^ after) >> 21) & 1u;
}
static unsigned asm_lahf_sahf(void) {
    unsigned ah;
    unsigned char s, z, cf;
    __asm__ volatile("xorl %%eax, %%eax\n\tstc\n\tlahf\n\tmovzbl %%ah, %0" : "=r"(ah) : : "eax", "cc");
    __asm__ volatile("movb $0xC1, %%ah\n\tsahf\n\tsets %0\n\tsetz %1\n\tsetc %2"
                     : "=q"(s), "=q"(z), "=q"(cf)
                     :
                     : "eax", "cc");
    return (ah & 0xEFu) * 1000 + s * 100 + z * 10 + cf;
}
static int asm_cwd(short v) {
    unsigned short dx;
    __asm__ volatile("cwtd" : "=d"(dx) : "a"(v) : "cc");
    return dx;
}
static unsigned asm_cpuid_ok(void) {
    unsigned a, b, c, d, max;
    __asm__ volatile("cpuid" : "=a"(max), "=b"(b), "=c"(c), "=d"(d) : "a"(0u));
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1u));
    return max >= 1 && (d & 1u) && (d & (1u << 4)) && (d & (1u << 8)) && (d & (1u << 15));
}
static unsigned asm_rdtsc_ok(void) {
    unsigned lo1, hi1, lo2, hi2;
    __asm__ volatile("rdtsc" : "=a"(lo1), "=d"(hi1));
    __asm__ volatile("rdtsc" : "=a"(lo2), "=d"(hi2));
    unsigned long long t1 = ((unsigned long long)hi1 << 32) | lo1, t2 = ((unsigned long long)hi2 << 32) | lo2;
    return t1 != 0 && t2 >= t1;
}
static int asm_fisttp(double v) {
    int r;
    unsigned short cw = 0x037F; /* round to nearest: FISTTP must truncate anyway */
    __asm__ volatile("fldcw %2\n\tfldl %1\n\tfisttpl %0" : "=m"(r) : "m"(v), "m"(cw));
    return r;
}

static void run(void) {
    kv("fmul", (long long)(f_mul(g_fa, g_fb) * 1000));
    kv("poly", scaled(d_poly(g_a)));
    kv("mix", scaled(d_mix(g_a, g_b, g_tenth, 2.0)));
    kv("sqrt", scaled(d_sqrt(2.0 * g_a)));
    kv("toi", d_to_i(g_neg));
    kv("toi_big", d_to_i(g_big));
    kv("toll", d_to_ll(g_la * 1.0));
    kv("tou", d_to_u(3e9 + g_zero));
    kv("itod", scaled(i_to_d(g_ia)));
    kv("lltod", (long long)ll_to_d(g_la));
    kv("ulltod", (long long)ull_to_d(g_ua));
    kv("tof", (long long)(d_to_f(g_tenth) * 1e9));
    kv("min", scaled(d_min(g_a, g_b)));
    kv("negabs", scaled(d_negabs(g_b)));
    kv("cmp", d_cmp(g_a, g_b) * 100 + d_cmp(g_b, g_b) * 10 + d_cmp(g_zero / g_zero, g_a));
    kv("ld", (long long)(ld_ops(g_ld) * 1000));
    kv("div", g_la / g_lb);
    kv("mod", g_la % g_lb);
    kv("udiv", (long long)(g_ua / (g_ua >> 9)));
    kv("shr", (long long)(g_ua >> (int)(g_lb % 7)));
    kv("strlen", asm_strlen("hello world"));
    kv("memcmp", asm_memcmp("abcdef", "abcdxf", 6) * 1000 + asm_memcmp("abd", "abc", 3) * 10 +
                     asm_memcmp("same", "same", 4));
    static const unsigned short wa[5] = {1, 2, 3, 4, 5}, wb[5] = {1, 9, 3, 4, 5};
    kv("cmpsw_back", asm_cmps_back(wa, wb, 5));
    kv("lodsb", asm_lodsum((const unsigned char *)"\x01\x02\x03\xff", 4));
    static const unsigned char wd[6] = {0x34, 0x12, 0x78, 0x56, 0x34, 0x12};
    kv("lodswd", asm_lodsw_lodsd(wd));
    static const unsigned arr[6] = {10, 20, 30, 40, 50, 60};
    kv("scasd", asm_scasd(arr, 6, 40) * 10 + asm_scasd(arr, 6, 7));
    volatile unsigned long long cell = 0x1122334455667788ULL;
    unsigned long long seen = 0;
    int ok1 = asm_cx8(&cell, 0x1122334455667788ULL, 0xAABBCCDD00112233ULL, &seen);
    int ok2 = asm_cx8(&cell, 5, 6, &seen);
    kv("cx8", ok1 * 10 + ok2);
    kv("cx8_seen", (long long)(seen >> 32));
    kv("pushfd", asm_pushfd());
    kv("popfd", asm_popfd());
    kv("id", asm_id_toggle());
    kv("lahf", asm_lahf_sahf());
    kv("cwd", asm_cwd(-5) * 10 + asm_cwd(5));
    kv("cpuid", asm_cpuid_ok());
    kv("rdtsc", asm_rdtsc_ok());
    kv("fisttp", asm_fisttp(-2.75 + g_zero));
    kv("fcom_st0", asm_fcom_fxch_st0());
    g_buf[g_len - 1] = '\n';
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
