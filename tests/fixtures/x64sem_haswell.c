/* Compiler-generated AVX2/FMA/BMI2 code, as apps built with -march=haswell ship it.
 *
 * Built by crates/rosettost-cli/tests/e2e_x64_semantics.rs with -O3 -march=haswell as a Win64
 * exe (lifted) and as a native program; both must print the same results. The kernels are
 * the loops GCC vectorizes: reductions, saxpy, byte scans, conversions, shuffles, gathers.
 */
#ifdef _WIN32
#include <windows.h>
static void emit(const char *buf, int n) {
    DWORD w;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), buf, n, &w, NULL);
}
void *memcpy(void *d, const void *s, unsigned long long n) {
    volatile unsigned char *dp = d;
    const unsigned char *sp = s;
    while (n--) *dp++ = *sp++;
    return d;
}
void *memset(void *d, int v, unsigned long long n) {
    volatile unsigned char *dp = d;
    while (n--) *dp++ = (unsigned char)v;
    return d;
}
#else
#include <unistd.h>
static void emit(const char *buf, int n) { (void)!write(1, buf, n); }
#endif

typedef unsigned long long u64;
typedef unsigned int u32;
typedef unsigned char u8;

#define N 1000
static int ia[N], ib[N];
static float fa[N], fb[N], fc[N];
static double da[N], db[N];
static u8 bytes[4096];
static short sa[N];
static u32 idx[N];

static void put(const char *name, u64 v) {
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
static u64 bits_f(float f) {
    u32 u;
    __builtin_memcpy(&u, &f, 4);
    return u;
}
static u64 bits_d(double d) {
    u64 u;
    __builtin_memcpy(&u, &d, 8);
    return u;
}

static u64 seed = 12345;
static u32 rnd(void) {
    seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
    return (u32)(seed >> 33);
}

__attribute__((noinline)) static int sum_int(const int *a, int n) {
    int s = 0;
    for (int i = 0; i < n; i++) s += a[i];
    return s;
}
__attribute__((noinline)) static int max_int(const int *a, int n) {
    int m = a[0];
    for (int i = 1; i < n; i++) m = a[i] > m ? a[i] : m;
    return m;
}
__attribute__((noinline)) static u64 mul_add(const int *a, const int *b, int n) {
    long long s = 0;
    for (int i = 0; i < n; i++) s += (long long)a[i] * b[i];
    return (u64)s;
}
__attribute__((noinline)) static void saxpy(float *y, const float *x, float k, int n) {
    for (int i = 0; i < n; i++) y[i] = __builtin_fmaf(k, x[i], y[i]);
}
__attribute__((noinline)) static double dot(const double *a, const double *b, int n) {
    double s0 = 0, s1 = 0, s2 = 0, s3 = 0;
    for (int i = 0; i + 3 < n; i += 4) {
        s0 = __builtin_fma(a[i], b[i], s0);
        s1 = __builtin_fma(a[i + 1], b[i + 1], s1);
        s2 = __builtin_fma(a[i + 2], b[i + 2], s2);
        s3 = __builtin_fma(a[i + 3], b[i + 3], s3);
    }
    return (s0 + s1) + (s2 + s3);
}
__attribute__((noinline)) static float sum_sqrt(const float *a, int n) {
    float s = 0;
    for (int i = 0; i < n; i++) s += __builtin_sqrtf(a[i] < 0 ? -a[i] : a[i]);
    return s;
}
__attribute__((noinline)) static int count_byte(const u8 *p, int n, u8 c) {
    int k = 0;
    for (int i = 0; i < n; i++) k += p[i] == c;
    return k;
}
__attribute__((noinline)) static void to_upper(u8 *p, int n) {
    for (int i = 0; i < n; i++) p[i] = (p[i] >= 'a' && p[i] <= 'z') ? (u8)(p[i] - 32) : p[i];
}
__attribute__((noinline)) static u64 hash_bytes(const u8 *p, int n) {
    u64 h = 1469598103934665603ULL;
    for (int i = 0; i < n; i++) h = (h ^ p[i]) * 1099511628211ULL;
    return h;
}
__attribute__((noinline)) static int f2i_sum(const float *a, int n) {
    int s = 0;
    for (int i = 0; i < n; i++) s += (int)(a[i] * 3.5f);
    return s;
}
__attribute__((noinline)) static void i2f(float *o, const int *a, int n) {
    for (int i = 0; i < n; i++) o[i] = (float)a[i] * 0.25f;
}
__attribute__((noinline)) static int gather_sum(const int *a, const u32 *ix, int n) {
    int s = 0;
    for (int i = 0; i < n; i++) s += a[ix[i]];
    return s;
}
__attribute__((noinline)) static int short_dot(const short *a, int n) {
    int s = 0;
    for (int i = 0; i < n; i++) s += a[i] * a[n - 1 - i];
    return s;
}
__attribute__((noinline)) static u64 shifts(u64 x, int n) {
    u64 r = 0;
    for (int i = 0; i < n; i++) r += (x << (i & 63)) ^ (x >> ((i * 7) & 63)) ^ (u64)((long long)x >> (i & 31));
    return r;
}
__attribute__((noinline)) static u64 bitcounts(const u32 *a, int n) {
    u64 r = 0;
    for (int i = 0; i < n; i++) r += (u64)__builtin_popcount(a[i]) * 3 + (u64)__builtin_ctz(a[i] | 1024u) + (u64)__builtin_clz(a[i] | 1);
    return r;
}
__attribute__((noinline)) static void insertion_sort(int *a, int n) {
    for (int i = 1; i < n; i++) {
        int v = a[i], j = i - 1;
        while (j >= 0 && a[j] > v) {
            a[j + 1] = a[j];
            j--;
        }
        a[j + 1] = v;
    }
}
__attribute__((noinline)) static void matmul(float *c, const float *a, const float *b, int n) {
    for (int i = 0; i < n; i++)
        for (int j = 0; j < n; j++) {
            float s = 0;
            for (int k = 0; k < n; k++) s = __builtin_fmaf(a[i * n + k], b[k * n + j], s);
            c[i * n + j] = s;
        }
}
__attribute__((noinline)) static u64 div_by_consts(const u32 *a, int n) {
    u64 r = 0;
    for (int i = 0; i < n; i++) r += a[i] / 7 + a[i] % 13 + (u64)((int)a[i] / -9);
    return r;
}
__attribute__((noinline)) static double minmax_d(const double *a, int n) {
    double lo = a[0], hi = a[0];
    for (int i = 1; i < n; i++) {
        lo = a[i] < lo ? a[i] : lo;
        hi = a[i] > hi ? a[i] : hi;
    }
    return hi - lo;
}

static void run(void) {
    for (int i = 0; i < N; i++) {
        ia[i] = (int)rnd() - (1 << 30);
        ib[i] = (int)(rnd() % 2001) - 1000;
        fa[i] = (float)((int)(rnd() % 200001) - 100000) / 64.0f;
        fb[i] = (float)(rnd() % 1000) / 7.0f;
        da[i] = (double)((int)(rnd() % 2000001) - 1000000) / 1024.0;
        db[i] = (double)(rnd() % 100000) / 3.0;
        sa[i] = (short)rnd();
        idx[i] = rnd() % N;
    }
    for (int i = 0; i < 4096; i++) bytes[i] = (u8)(" abcdefghijklmnopqrstuvwxyz,.ABC\n"[rnd() % 33]);

    put("sum_int", (u64)(u32)sum_int(ia, N));
    put("max_int", (u64)(u32)max_int(ia, N));
    put("mul_add", mul_add(ia, ib, N));
    saxpy(fb, fa, 1.75f, N);
    put("saxpy", bits_f(fb[0]) ^ (bits_f(fb[N / 2]) << 32) ^ bits_f(fb[N - 1]));
    put("dot", bits_d(dot(da, db, N)));
    put("sum_sqrt", bits_f(sum_sqrt(fa, N)));
    put("count_byte", (u64)count_byte(bytes, 4096, 'e'));
    to_upper(bytes, 4096);
    put("hash_upper", hash_bytes(bytes, 4096));
    put("f2i_sum", (u64)(u32)f2i_sum(fa, N));
    i2f(fc, ia, N);
    put("i2f", bits_f(fc[3]) ^ (bits_f(fc[N - 3]) << 32));
    put("gather_sum", (u64)(u32)gather_sum(ia, idx, N));
    put("short_dot", (u64)(u32)short_dot(sa, N));
    put("shifts", shifts(0x123456789abcdef1ULL, 200));
    put("bitcounts", bitcounts(idx, N));
    put("div_consts", div_by_consts((const u32 *)ia, N));
    put("minmax_d", bits_d(minmax_d(da, N)));
    static float m1[16 * 16], m2[16 * 16], m3[16 * 16];
    for (int i = 0; i < 256; i++) {
        m1[i] = fa[i] / 100.0f;
        m2[i] = fb[i] / 100.0f;
    }
    matmul(m3, m1, m2, 16);
    u64 h = 0;
    for (int i = 0; i < 256; i++) h = h * 31 + bits_f(m3[i]);
    put("matmul", h);
    insertion_sort(ib, N);
    put("sorted", (u64)(u32)ib[0] ^ ((u64)(u32)ib[N / 2] << 16) ^ ((u64)(u32)ib[N - 1] << 32));
}

#ifdef _WIN32
void entry(void) {
    run();
    ExitProcess(0);
}
#else
int main(void) {
    run();
    return 0;
}
#endif
