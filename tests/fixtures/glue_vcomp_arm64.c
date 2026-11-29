/* vcomp140.dll calls in their Windows ARM64 form: _vcomp_for_static_init takes nine arguments,
   so `lastchunk` travels on the stack, and a _vcomp_fork with six region arguments passes the
   last of them on the stack too. The double of _vcomp_reduction_r8 arrives in d0. Built with
   clang for aarch64-pc-windows-msvc, without Windows headers. The e2e test runs it with
   OMP_NUM_THREADS=4. Prints "ok <check>" or "FAIL <check>". */
typedef unsigned int u32;
typedef long long i64;
typedef unsigned long long u64;
typedef void *HANDLE;

__declspec(dllimport) HANDLE __stdcall GetStdHandle(u32 n);
__declspec(dllimport) int __stdcall WriteFile(HANDLE h, const void *buf, u32 n, u32 *written, void *ov);
__declspec(dllimport) void __stdcall ExitProcess(u32 code);

__declspec(dllimport) void _vcomp_fork(int ifval, int nargs, void *wrapper, ...);
__declspec(dllimport) void _vcomp_barrier(void);
__declspec(dllimport) void _vcomp_for_static_init(int first, int last, int step, int chunk, unsigned *loops, int *begin, int *end, int *next, int *lastchunk);
__declspec(dllimport) void _vcomp_for_static_init_i8(i64 first, i64 last, i64 step, i64 chunk, u64 *loops, i64 *begin, i64 *end, i64 *next, i64 *lastchunk);
__declspec(dllimport) void _vcomp_for_dynamic_init(unsigned flags, unsigned first, unsigned last, int step, unsigned chunk);
__declspec(dllimport) int _vcomp_for_dynamic_next(unsigned *begin, unsigned *end);
__declspec(dllimport) void _vcomp_reduction_r8(unsigned flags, double *dest, double val);
__declspec(dllimport) void _vcomp_atomic_add_i4(int *dest, int val);
__declspec(dllimport) int omp_get_thread_num(void);
__declspec(dllimport) int omp_get_num_threads(void);

static HANDLE g_out;
static int g_fails;
static u32 slen(const char *s) { u32 n = 0; while (s[n]) n++; return n; }
static void put(const char *s) { u32 w; WriteFile(g_out, s, slen(s), &w, 0); }
static void check(const char *name, int ok) {
    put(ok ? "ok " : "FAIL "); put(name); put("\n");
    if (!ok) g_fails++;
}

#define N 1000
static int g_hits[N];
static int all_hit_once(void) {
    int ok = 1;
    for (int i = 0; i < N; i++) { if (g_hits[i] != 1) ok = 0; g_hits[i] = 0; }
    return ok;
}

static int g_args_seen, g_team;
static void region_args(int *a, int *b, int *c, int *d, int *e, int *f) {
    if (*a == 1 && *b == 2 && *c == 3 && *d == 4 && *e == 5 && *f == 6) _vcomp_atomic_add_i4(&g_args_seen, 1);
    if (omp_get_thread_num() == 0) g_team = omp_get_num_threads();
}

static int g_lastchunk_ok;
static void region_static_chunk(int *hits) {
    unsigned loops; int b, e, next, last = -1;
    _vcomp_for_static_init(0, N - 1, 1, 7, &loops, &b, &e, &next, &last);
    if (last == 994) _vcomp_atomic_add_i4(&g_lastchunk_ok, 1); /* the first iteration of the last chunk */
    for (unsigned l = 0; l < loops; l++, b += next, e += next) {
        int stop = e < N - 1 ? e : N - 1;
        for (int i = b; i <= stop; i++) _vcomp_atomic_add_i4(&hits[i], 1);
    }
}
static void region_static_chunk_i8(int *hits) {
    u64 loops; i64 b, e, next, last = -1;
    _vcomp_for_static_init_i8(0, N - 1, 1, 5, &loops, &b, &e, &next, &last);
    if (last == 995) _vcomp_atomic_add_i4(&g_lastchunk_ok, 1);
    for (u64 l = 0; l < loops; l++, b += next, e += next) {
        i64 stop = e < N - 1 ? e : N - 1;
        for (i64 i = b; i <= stop; i++) _vcomp_atomic_add_i4(&hits[i], 1);
    }
}
static void region_dynamic(int *hits) {
    unsigned b, e;
    _vcomp_for_dynamic_init(0x42, 0, N - 1, 1, 3);
    while (_vcomp_for_dynamic_next(&b, &e)) for (unsigned i = b; i <= e; i++) _vcomp_atomic_add_i4(&hits[i], 1);
}
static double g_sum;
static void region_reduction(double *sum) { _vcomp_reduction_r8(0x100, sum, 1.5 * (omp_get_thread_num() + 1)); }

void entry(void) {
    g_out = GetStdHandle((u32)-11);
    int a = 1, b = 2, c = 3, d = 4, e = 5, f = 6;
    _vcomp_fork(1, 6, region_args, &a, &b, &c, &d, &e, &f);
    check("fork_stack_argument", g_args_seen == 4 && g_team == 4);
    g_lastchunk_ok = 0;
    _vcomp_fork(1, 1, region_static_chunk, g_hits);
    check("static_chunked_nine_args", all_hit_once() && g_lastchunk_ok == 4);
    g_lastchunk_ok = 0;
    _vcomp_fork(1, 1, region_static_chunk_i8, g_hits);
    check("static_chunked_i8_nine_args", all_hit_once() && g_lastchunk_ok == 4);
    _vcomp_fork(1, 1, region_dynamic, g_hits);
    check("dynamic", all_hit_once());
    _vcomp_fork(1, 1, region_reduction, &g_sum);
    check("reduction_r8_in_d0", g_sum == 1.5 + 3.0 + 4.5 + 6.0);
    put(g_fails ? "glue_vcomp_arm64=fail\n" : "glue_vcomp_arm64=ok\n");
    ExitProcess(g_fails ? 1 : 0);
}
