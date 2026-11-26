/* Ordinary C used for differential testing of the ARM64 lifter.
 *
 * The test builds this file twice: as a Windows ARM64 PE (clang -O2, then
 * lifted by rosettost) and natively with the host gcc. Both builds must print
 * the same bytes. The code avoids undefined behaviour and anything whose
 * result depends on the ABI (no `long`, no out-of-range float conversions),
 * so any difference points at the lifter. */

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;
typedef signed char i8;
typedef short i16;
typedef int i32;
typedef long long i64;

#ifdef _WIN32
typedef void *HANDLE;
__declspec(dllimport) HANDLE __stdcall GetStdHandle(u32);
__declspec(dllimport) int __stdcall WriteFile(HANDLE, const void *, u32, u32 *, void *);
__declspec(dllimport) void __stdcall ExitProcess(u32);
static HANDLE g_out;
static void out_write(const char *s, u32 n) {
    u32 w;
    WriteFile(g_out, s, n, &w, 0);
}
/* -nostdlib: clang may still emit calls to these for large copies. */
void *memcpy(void *d, const void *s, u64 n) {
    u8 *dp = d;
    const u8 *sp = s;
    while (n--) *dp++ = *sp++;
    return d;
}
void *memset(void *d, int v, u64 n) {
    u8 *dp = d;
    while (n--) *dp++ = (u8)v;
    return d;
}
#define PLATFORM_INIT() (g_out = GetStdHandle((u32)-11))
#define PLATFORM_EXIT(code) ExitProcess(code)
#else
#include <unistd.h>
static void out_write(const char *s, u32 n) {
    ssize_t r = write(1, s, n);
    (void)r;
}
#define PLATFORM_INIT() ((void)0)
#define PLATFORM_EXIT(code) _exit(code)
#endif

static char g_buf[4096];
static u32 g_len;

static void flush(void) {
    out_write(g_buf, g_len);
    g_len = 0;
}
static void put_c(char ch) {
    if (g_len == sizeof(g_buf)) flush();
    g_buf[g_len++] = ch;
}
static void put_s(const char *s) {
    while (*s) put_c(*s++);
}
static void put_u(u64 v) {
    char tmp[24];
    int i = 0;
    do {
        tmp[i++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    while (i) put_c(tmp[--i]);
}
static void put_i(i64 v) {
    if (v < 0) {
        put_c('-');
        put_u(0 - (u64)v);
    } else {
        put_u((u64)v);
    }
}
static void put_x(u64 v) {
    static const char digits[] = "0123456789abcdef";
    put_s("0x");
    for (int i = 60; i >= 0; i -= 4) put_c(digits[(v >> i) & 15]);
}
static void put_kv(const char *k, u64 v) {
    put_s(k);
    put_c('=');
    put_x(v);
    put_c('\n');
}
static u64 dbits(double d) {
    union { double d; u64 u; } x;
    x.d = d;
    return x.u;
}
static u32 fbits(float f) {
    union { float f; u32 u; } x;
    x.f = f;
    return x.u;
}

static u64 g_rng = 0x9E3779B97F4A7C15ULL;
static u64 rng(void) {
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return g_rng;
}

/* ---- integer printing and division by constants ---- */
__attribute__((noinline)) static void test_integers(void) {
    static const i64 vals[] = {0, 1, -1, 7, -7, 1234567890123LL, -987654321987LL,
                               9223372036854775807LL, -9223372036854775807LL - 1};
    for (u32 i = 0; i < sizeof(vals) / sizeof(vals[0]); i++) {
        put_i(vals[i]);
        put_c(' ');
        put_i(vals[i] / 3);
        put_c(' ');
        put_i(vals[i] % 1000);
        put_c(' ');
        put_u((u64)vals[i] / 7);
        put_c(' ');
        put_u((u32)vals[i] / 10u);
        put_c('\n');
    }
    u64 acc = 0;
    for (u32 i = 0; i < 1000; i++) {
        u64 r = rng();
        acc += r / 1000003u + (r % 97u) + (u32)r / 5u + (u64)((i64)r / -13);
    }
    put_kv("divacc", acc);
}

/* ---- sorting with a comparator function pointer ---- */
typedef int (*cmp_fn)(const void *, const void *);
struct rec {
    i32 key;
    u32 id;
    double weight;
};
static void swap_bytes(u8 *a, u8 *b, u64 size) {
    while (size--) {
        u8 t = *a;
        *a++ = *b;
        *b++ = t;
    }
}
__attribute__((noinline)) static void my_qsort(void *base, u64 n, u64 size, cmp_fn cmp) {
    u8 *b = base;
    while (n > 1) {
        u64 pivot = n / 2;
        swap_bytes(b + pivot * size, b + (n - 1) * size, size);
        u64 store = 0;
        for (u64 i = 0; i + 1 < n; i++) {
            if (cmp(b + i * size, b + (n - 1) * size) < 0) {
                swap_bytes(b + i * size, b + store * size, size);
                store++;
            }
        }
        swap_bytes(b + store * size, b + (n - 1) * size, size);
        /* recurse on the smaller half, loop on the larger one */
        if (store < n - store - 1) {
            my_qsort(b, store, size, cmp);
            b += (store + 1) * size;
            n = n - store - 1;
        } else {
            my_qsort(b + (store + 1) * size, n - store - 1, size, cmp);
            n = store;
        }
    }
}
static int cmp_i32(const void *a, const void *b) {
    i32 x = *(const i32 *)a, y = *(const i32 *)b;
    return (x > y) - (x < y);
}
static int cmp_rec(const void *a, const void *b) {
    const struct rec *x = a, *y = b;
    if (x->weight < y->weight) return -1;
    if (x->weight > y->weight) return 1;
    return (x->id > y->id) - (x->id < y->id);
}
__attribute__((noinline)) static void test_sort(void) {
    i32 arr[200];
    for (int i = 0; i < 200; i++) arr[i] = (i32)(rng() % 2001) - 1000;
    my_qsort(arr, 200, sizeof(arr[0]), cmp_i32);
    u64 h = 0;
    int sorted = 1;
    for (int i = 0; i < 200; i++) {
        h = h * 31 + (u32)arr[i];
        if (i && arr[i - 1] > arr[i]) sorted = 0;
    }
    put_kv("sort_hash", h);
    put_kv("sorted", (u64)sorted);
    put_i(arr[0]);
    put_c(' ');
    put_i(arr[199]);
    put_c('\n');

    struct rec recs[40];
    for (u32 i = 0; i < 40; i++) {
        recs[i].key = (i32)i;
        recs[i].id = (u32)(rng() & 0xFFFF);
        recs[i].weight = (double)(i32)(rng() % 50) * 0.25;
    }
    my_qsort(recs, 40, sizeof(recs[0]), cmp_rec);
    for (u32 i = 0; i < 40; i += 8) {
        put_i(recs[i].key);
        put_c(':');
        put_x(dbits(recs[i].weight));
        put_c(' ');
    }
    put_c('\n');
}

/* ---- switch statements with jump tables ---- */
static volatile i32 g_state;
__attribute__((noinline)) static void bump(i32 v) { g_state ^= v; }
__attribute__((noinline)) static i32 big_switch(i32 x) {
    i32 r;
    switch (x) {
    case 0: r = 17; bump(1); break;
    case 1: r = g_state * 3; break;
    case 2: r = 99; bump(2); break;
    case 3: r = g_state + 41; break;
    case 4: r = -5; bump(4); break;
    case 5: r = g_state << 2; break;
    case 6: r = 1234; bump(8); break;
    case 7: r = g_state - 777; break;
    case 8: r = 64; bump(16); break;
    case 9: r = g_state ^ 0x5A5A; break;
    case 10: r = 3; bump(32); break;
    case 11: r = g_state | 0x100; break;
    case 12: r = 72; bump(64); break;
    case 13: r = g_state & 0xFF; break;
    case 14: r = 8; bump(128); break;
    case 15: r = g_state * g_state; break;
    case 16: r = 555; bump(256); break;
    case 17: r = g_state >> 1; break;
    case 18: r = 12; bump(512); break;
    case 19: r = g_state + 1000000; break;
    case 20: r = 31; bump(1024); break;
    case 21: r = -g_state; break;
    case 22: r = 2; bump(2048); break;
    case 23: r = g_state * 7 + 1; break;
    default: r = -1; break;
    }
    return r;
}
/* Starts at 100, so the index is rebased before the table lookup. */
__attribute__((noinline)) static i32 offset_switch(i32 x) {
    switch (x) {
    case 100: bump(3); return 1;
    case 101: bump(5); return 4;
    case 102: bump(7); return 9;
    case 103: bump(11); return 16;
    case 104: bump(13); return 25;
    case 105: bump(17); return 36;
    case 106: bump(19); return 49;
    case 107: bump(23); return 64;
    case 108: bump(29); return 81;
    case 109: bump(31); return 100;
    case 110: bump(37); return 121;
    case 111: bump(41); return 144;
    default: return 0;
    }
}
/* The default case is marked likely, so clang falls through into it and reaches the table
 * through a taken `cmp w0, #23; b.ls dispatch` instead of `b.hi default`. */
__attribute__((noinline)) static u32 likely_default_switch(i32 x) {
    switch (__builtin_expect(x, 1000)) {
    case 0: bump(0x10000); return 3;
    case 1: return (u32)g_state * 5u;
    case 2: bump(0x20000); return 11;
    case 3: return (u32)g_state + 17u;
    case 4: bump(0x40000); return 29;
    case 5: return (u32)g_state ^ 0xA5u;
    case 6: bump(0x80000); return 41;
    case 7: return (u32)g_state - 3u;
    case 8: bump(0x100000); return 53;
    case 9: return (u32)g_state | 0x800u;
    case 10: bump(0x200000); return 67;
    case 11: return (u32)g_state & 0x3Fu;
    case 12: bump(0x400000); return 79;
    case 13: return (u32)g_state * 9u;
    case 14: bump(0x800000); return 97;
    case 15: return (u32)g_state >> 3;
    case 16: bump(0x1000000); return 101;
    case 17: return (u32)g_state + 999u;
    case 18: bump(0x2000000); return 113;
    case 19: return (u32)g_state * 3u + 1u;
    case 20: bump(0x4000000); return 127;
    case 21: return 0u - (u32)g_state;
    case 22: bump(0x8000000); return 131;
    case 23: return (u32)g_state << 1;
    default: bump(0x10000000); return 7;
    }
}
__attribute__((noinline)) static void test_switch(void) {
    g_state = 5;
    u64 acc = 0;
    for (i32 i = -2; i < 30; i++) acc = acc * 3 + (u64)big_switch(i);
    for (i32 i = 95; i < 115; i++) acc = acc * 5 + (u64)offset_switch(i);
    for (i32 i = -3; i < 28; i++) acc = acc * 7 + likely_default_switch(i);
    put_kv("switch_acc", acc);
    put_kv("switch_state", (u64)(u32)g_state);
}

/* ---- double and float math ---- */
static volatile double g_vd[8] = {3.5, -1.25, 0.1, 1e300, -2.5, 7.0, 1e-310, 0.0};
static volatile float g_vf[4] = {1.5f, -0.75f, 3.3f, 1e30f};
__attribute__((noinline)) static double poly(double x) {
    return ((x * 0.5 + 1.25) * x - 3.0) * x + 0.125;
}
__attribute__((noinline)) static void test_float(void) {
    double a = g_vd[0], b = g_vd[1], c = g_vd[2], big = g_vd[3], m = g_vd[4];
    put_kv("fmul", dbits(a * b));
    put_kv("fdiv", dbits(a / c));
    put_kv("fadd", dbits(a + c));
    put_kv("fsub", dbits(b - c));
    put_kv("fsqrt", dbits(__builtin_sqrt(a * 7.0)));
    put_kv("fneg", dbits(-c));
    put_kv("fabs", dbits(__builtin_fabs(b)));
    put_kv("fma", dbits(__builtin_fma(a, c, b)));
    put_kv("poly", dbits(poly(c)));
    put_kv("big2", dbits(big * big));
    put_kv("subn", dbits(g_vd[6] * 0.5));
    put_kv("floor", dbits(__builtin_floor(m)));
    put_kv("ceil", dbits(__builtin_ceil(m)));
    put_kv("trunc", dbits(__builtin_trunc(m)));
    put_kv("round", dbits(__builtin_round(m)));
    put_kv("to_i64", (u64)(i64)(m * 1000.0));
    put_kv("to_u64", (u64)(a * 1e15));
    put_kv("to_i32", (u64)(u32)(i32)(b * 100.0));
    put_kv("from_i64", dbits((double)(i64)-123456789012345LL));
    put_kv("from_u64", dbits((double)(u64)0xF000000000000001ULL));
    put_kv("from_i32", dbits((double)(i32)g_state));
    put_kv("f2d", dbits((double)g_vf[2]));
    put_kv("d2f", fbits((float)c));
    put_kv("fsum", fbits(g_vf[0] * g_vf[1] + g_vf[2]));
    put_kv("fbig", fbits(g_vf[3] * 1e10f));
    put_kv("f_to_i", (u64)(i64)(g_vf[2] * 10.0f));
    put_kv("min", dbits(a < b ? a : b));
    put_kv("max", dbits(a > b ? a : b));
    u32 cmpmask = 0;
    for (int i = 0; i < 8; i++) {
        for (int j = 0; j < 8; j++) {
            double x = g_vd[i], y = g_vd[j];
            cmpmask = cmpmask * 7 + (x < y) + 2 * (x <= y) + 4 * (x == y);
        }
    }
    put_kv("cmpmask", cmpmask);

    double s = 0.0;
    for (int i = 1; i <= 2000; i++) s += 1.0 / ((double)i * (double)i);
    put_kv("basel", dbits(s));
    double x = 2.0;
    for (int i = 0; i < 6; i++) x = 0.5 * (x + 2.0 / x);
    put_kv("newton", dbits(x));
    float fs = 0.0f;
    for (int i = 0; i < 100; i++) fs += (float)i * 0.01f;
    put_kv("fseries", fbits(fs));
}

/* ---- struct copies ---- */
struct big {
    i64 a[6];
    double d[2];
    u8 tag[16];
};
__attribute__((noinline)) static void copy_big(struct big *dst, const struct big *src) { *dst = *src; }
__attribute__((noinline)) static struct big make_big(i64 seed) {
    struct big b;
    for (int i = 0; i < 6; i++) b.a[i] = seed * (i + 1);
    b.d[0] = (double)seed * 0.5;
    b.d[1] = (double)seed * -0.25;
    for (int i = 0; i < 16; i++) b.tag[i] = (u8)(seed + i * 3);
    return b;
}
__attribute__((noinline)) static u64 sum_big(struct big b) {
    u64 h = 0;
    for (int i = 0; i < 6; i++) h = h * 131 + (u64)b.a[i];
    h ^= dbits(b.d[0]) ^ (dbits(b.d[1]) >> 1);
    for (int i = 0; i < 16; i++) h = h * 7 + b.tag[i];
    return h;
}
__attribute__((noinline)) static void test_structs(void) {
    struct big x = make_big(1234567);
    struct big y;
    copy_big(&y, &x);
    x.a[2] = 0;
    struct big z = y;
    z.tag[5] = 0xEE;
    struct big arr[3] = {x, y, z};
    u64 h = sum_big(arr[0]) ^ (sum_big(arr[1]) << 1) ^ (sum_big(arr[2]) << 2);
    put_kv("structs", h);
}

/* ---- loops the vectorizer turns into SIMD ---- */
static i32 va[256], vb[256], vc[256];
static u8 bytes[512];
static i16 shorts[256];
static float fa[128], fb[128], fc[128];
static u64 wide[64];
__attribute__((noinline)) static void vec_madd(i32 *restrict d, const i32 *restrict a, const i32 *restrict b, int n) {
    for (int i = 0; i < n; i++) d[i] = a[i] * b[i] + (a[i] ^ 0x55);
}
__attribute__((noinline)) static i32 vec_sum(const i32 *a, int n) {
    i32 s = 0;
    for (int i = 0; i < n; i++) s += a[i];
    return s;
}
__attribute__((noinline)) static u32 vec_count(const u8 *p, int n, u8 needle) {
    u32 c = 0;
    for (int i = 0; i < n; i++) c += (p[i] == needle);
    return c;
}
__attribute__((noinline)) static u8 vec_max(const u8 *p, int n) {
    u8 m = 0;
    for (int i = 0; i < n; i++) m = p[i] > m ? p[i] : m;
    return m;
}
__attribute__((noinline)) static i32 vec_wsum(const i16 *p, int n) {
    i32 s = 0;
    for (int i = 0; i < n; i++) s += p[i];
    return s;
}
__attribute__((noinline)) static void vec_fma(float *restrict d, const float *restrict a, const float *restrict b, int n) {
    for (int i = 0; i < n; i++) d[i] = a[i] * 2.5f + b[i];
}
__attribute__((noinline)) static void vec_shift(u64 *p, int n) {
    for (int i = 0; i < n; i++) p[i] = (p[i] >> 3) ^ (p[i] << 5);
}
__attribute__((noinline)) static void vec_clamp(i32 *p, int n) {
    for (int i = 0; i < n; i++) p[i] = p[i] < -100 ? -100 : (p[i] > 100 ? 100 : p[i]);
}
__attribute__((noinline)) static void test_vectors(void) {
    for (int i = 0; i < 256; i++) {
        va[i] = (i32)(rng() & 0xFFFF) - 0x8000;
        vb[i] = (i32)(rng() % 1000);
        shorts[i] = (i16)rng();
    }
    for (int i = 0; i < 512; i++) bytes[i] = (u8)(rng() % 37);
    for (int i = 0; i < 128; i++) {
        fa[i] = (float)(i32)(rng() % 1000) * 0.125f;
        fb[i] = (float)i * -0.5f;
    }
    for (int i = 0; i < 64; i++) wide[i] = rng();
    vec_madd(vc, va, vb, 253);
    put_kv("vsum", (u32)vec_sum(vc, 253));
    put_kv("vcount", vec_count(bytes, 509, 7));
    put_kv("vmax", vec_max(bytes, 511));
    put_kv("vwsum", (u32)vec_wsum(shorts, 250));
    vec_fma(fc, fa, fb, 127);
    u64 h = 0;
    for (int i = 0; i < 128; i++) h = h * 33 + fbits(fc[i]);
    put_kv("vfma", h);
    vec_shift(wide, 61);
    h = 0;
    for (int i = 0; i < 64; i++) h ^= wide[i] + (u64)i;
    put_kv("vshift", h);
    vec_clamp(va, 256);
    put_kv("vclamp", (u32)vec_sum(va, 256));
}

/* ---- 128-bit arithmetic, bit tricks, conditional compares ---- */
__attribute__((noinline)) static u64 mul_hi(u64 a, u64 b) { return (u64)(((unsigned __int128)a * b) >> 64); }
__attribute__((noinline)) static i64 smul_hi(i64 a, i64 b) { return (i64)(((__int128)a * b) >> 64); }
__attribute__((noinline)) static u64 add128_hi(u64 alo, u64 ahi, u64 blo, u64 bhi) {
    unsigned __int128 a = ((unsigned __int128)ahi << 64) | alo;
    unsigned __int128 b = ((unsigned __int128)bhi << 64) | blo;
    return (u64)((a + b) >> 64) ^ (u64)((a - b) >> 64);
}
__attribute__((noinline)) static int in_box(int x, int y) { return (x > 3 && y < 5) || (x == -1 && y != 9); }
__attribute__((noinline)) static void test_bits(void) {
    u64 h = 0;
    for (int i = 0; i < 64; i++) {
        u64 r = rng() | 1;
        h = h * 3 + mul_hi(r, 0xDEADBEEFCAFEBABEULL) + (u64)smul_hi((i64)r, -77777777777LL);
        h ^= add128_hi(r, ~r, r * 3, i);
        h += (u64)__builtin_clzll(r) + (u64)__builtin_ctzll(r) + (u64)__builtin_popcountll(r);
        h += (u64)__builtin_clz((u32)(r >> 7) | 1) + __builtin_bswap64(r) + __builtin_bswap32((u32)r);
        h += (u64)__builtin_popcount((u32)r) + ((r >> 13) | (r << 51));
    }
    put_kv("bits", h);
    u32 m = 0;
    for (int x = -3; x < 8; x++)
        for (int y = 0; y < 11; y++) m = m * 2 + (u32)in_box(x, y) + (m >> 31);
    put_kv("ccmp", m);
}

/* ---- atomics ---- */
static i64 g_counter;
static i32 g_flag;
__attribute__((noinline)) static void test_atomics(void) {
    for (int i = 0; i < 100; i++) __atomic_fetch_add(&g_counter, i, __ATOMIC_SEQ_CST);
    i64 old = __atomic_exchange_n(&g_counter, 7, __ATOMIC_ACQ_REL);
    i32 expected = 0;
    int ok1 = __atomic_compare_exchange_n(&g_flag, &expected, 5, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    expected = 0;
    int ok2 = __atomic_compare_exchange_n(&g_flag, &expected, 9, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    i32 prev_or = __atomic_fetch_or(&g_flag, 0x30, __ATOMIC_RELAXED);
    i32 prev_and = __atomic_fetch_and(&g_flag, 0x1F, __ATOMIC_RELEASE);
    i64 sub = __atomic_sub_fetch(&g_counter, 3, __ATOMIC_SEQ_CST);
    put_kv("atomic_old", (u64)old);
    put_kv("atomic_cas", (u64)(ok1 * 100 + ok2 * 10 + expected));
    put_kv("atomic_bits", ((u64)(u32)prev_or << 32) | (u32)prev_and);
    put_kv("atomic_final", ((u64)sub << 32) | (u32)__atomic_load_n(&g_flag, __ATOMIC_ACQUIRE));
}

#ifdef _WIN32
void entry(void)
#else
int main(void)
#endif
{
    PLATFORM_INIT();
    put_s("a64rev program\n");
    test_integers();
    test_sort();
    test_switch();
    test_float();
    test_structs();
    test_vectors();
    test_bits();
    test_atomics();
    put_s("done\n");
    flush();
    PLATFORM_EXIT(0);
#ifndef _WIN32
    return 0;
#endif
}
