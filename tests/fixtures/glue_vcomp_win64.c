/* vcomp140.dll, the MSVC OpenMP runtime, called the way MSVC's outlined parallel regions call
   it: _vcomp_fork runs a wrapper on every thread of a team and the wrapper asks for its share of
   each loop. The e2e test runs this with OMP_NUM_THREADS=4. Prints "ok <check>" per check. */
#include "glue_common.h"

typedef long long i64;
typedef unsigned long long u64;

__declspec(dllimport) void _vcomp_fork(int ifval, int nargs, void *wrapper, ...);
__declspec(dllimport) void _vcomp_barrier(void);
__declspec(dllimport) int _vcomp_single_begin(int flags);
__declspec(dllimport) void _vcomp_single_end(void);
__declspec(dllimport) void _vcomp_set_num_threads(int n);
__declspec(dllimport) void _vcomp_for_static_simple_init(unsigned first, unsigned last, int step, int increment, unsigned *begin, unsigned *end);
__declspec(dllimport) void _vcomp_for_static_simple_init_i8(u64 first, u64 last, i64 step, int increment, u64 *begin, u64 *end);
__declspec(dllimport) void _vcomp_for_static_init(int first, int last, int step, int chunk, unsigned *loops, int *begin, int *end, int *next, int *lastchunk);
__declspec(dllimport) void _vcomp_for_static_init_i8(i64 first, i64 last, i64 step, i64 chunk, u64 *loops, i64 *begin, i64 *end, i64 *next, i64 *lastchunk);
__declspec(dllimport) void _vcomp_for_static_end(void);
__declspec(dllimport) void _vcomp_for_dynamic_init(unsigned flags, unsigned first, unsigned last, int step, unsigned chunk);
__declspec(dllimport) void _vcomp_for_dynamic_init_i8(unsigned flags, u64 first, u64 last, i64 step, u64 chunk);
__declspec(dllimport) int _vcomp_for_dynamic_next(unsigned *begin, unsigned *end);
__declspec(dllimport) int _vcomp_for_dynamic_next_i8(u64 *begin, u64 *end);
__declspec(dllimport) void _vcomp_reduction_r8(unsigned flags, double *dest, double val);
__declspec(dllimport) void _vcomp_atomic_add_i4(int *dest, int val);
__declspec(dllimport) void _vcomp_atomic_add_i8(i64 *dest, i64 val);
__declspec(dllimport) void _vcomp_enter_critsect(void **cs);
__declspec(dllimport) void _vcomp_leave_critsect(void *cs);
__declspec(dllimport) int omp_get_thread_num(void);
__declspec(dllimport) int omp_get_num_threads(void);
__declspec(dllimport) int omp_get_max_threads(void);
__declspec(dllimport) void omp_set_nested(int nested);
__declspec(dllimport) void omp_init_lock(void **lock);
__declspec(dllimport) void omp_destroy_lock(void **lock);
__declspec(dllimport) void omp_set_lock(void **lock);
__declspec(dllimport) void omp_unset_lock(void **lock);

#define N 1000
static int g_hits[N];
static int g_team, g_threads_seen;
static DWORD g_tids[64];
static int g_nums[64];

/* --- fork: six arguments (two on the stack), thread numbers and thread ids --- */
static void region_args(int *a, int *b, int *c, int *d, int *e, int *f) {
    int me = omp_get_thread_num();
    if (me < 64) { g_nums[me] = 1; g_tids[me] = GetCurrentThreadId(); }
    if (*a == 1 && *b == 2 && *c == 3 && *d == 4 && *e == 5 && *f == 6) _vcomp_atomic_add_i4(&g_threads_seen, 1);
    if (me == 0) g_team = omp_get_num_threads();
}

/* --- worksharing loops: every iteration exactly once --- */
static void region_static_simple(int *hits) {
    unsigned b, e;
    _vcomp_for_static_simple_init(0, N - 1, 1, 1, &b, &e);
    for (unsigned i = b; i <= e && i < N; i++) _vcomp_atomic_add_i4(&hits[i], 1);
    _vcomp_for_static_end();
    _vcomp_barrier();
}
static void region_static_simple_down(int *hits) {
    unsigned b, e;
    /* for (i = N - 1; i >= 0; i -= 3): iterations N-1, N-4, ... */
    _vcomp_for_static_simple_init(N - 1, 0, 3, 0, &b, &e);
    if ((int)b >= (int)e) for (int i = (int)b; i >= (int)e; i -= 3) _vcomp_atomic_add_i4(&hits[i], 1);
    _vcomp_for_static_end();
}
static void region_static_simple_i8(int *hits) {
    u64 b, e;
    _vcomp_for_static_simple_init_i8(0, N - 1, 1, 1, &b, &e);
    for (u64 i = b; i <= e && i < N; i++) _vcomp_atomic_add_i4(&hits[i], 1);
}
static void region_static_chunk(int *hits) {
    unsigned loops; int b, e, next, last;
    _vcomp_for_static_init(0, N - 1, 1, 7, &loops, &b, &e, &next, &last);
    for (unsigned l = 0; l < loops; l++, b += next, e += next) {
        int stop = e < N - 1 ? e : N - 1;
        for (int i = b; i <= stop; i++) _vcomp_atomic_add_i4(&hits[i], 1);
    }
    _vcomp_for_static_end();
}
static void region_static_chunk_i8(int *hits) {
    u64 loops; i64 b, e, next, last;
    _vcomp_for_static_init_i8(0, N - 1, 1, 5, &loops, &b, &e, &next, &last);
    for (u64 l = 0; l < loops; l++, b += next, e += next) {
        i64 stop = e < N - 1 ? e : N - 1;
        for (i64 i = b; i <= stop; i++) _vcomp_atomic_add_i4(&hits[i], 1);
    }
}
static void region_dynamic(int *hits, unsigned *flags) {
    unsigned b, e;
    _vcomp_for_dynamic_init(*flags, 0, N - 1, 1, 3);
    while (_vcomp_for_dynamic_next(&b, &e)) for (unsigned i = b; i <= e; i++) _vcomp_atomic_add_i4(&hits[i], 1);
}
static void region_dynamic_i8(int *hits, unsigned *flags) {
    u64 b, e;
    _vcomp_for_dynamic_init_i8(*flags, 0, N - 1, 1, 4);
    while (_vcomp_for_dynamic_next_i8(&b, &e)) for (u64 i = b; i <= e; i++) _vcomp_atomic_add_i4(&hits[i], 1);
}

static int all_hit_once(void) {
    int ok = 1;
    for (int i = 0; i < N; i++) { if (g_hits[i] != 1) ok = 0; g_hits[i] = 0; }
    return ok;
}
static int every_third_hit_once(void) {
    int ok = 1;
    for (int i = 0; i < N; i++) {
        int want = ((N - 1 - i) % 3 == 0) ? 1 : 0;
        if (g_hits[i] != want) ok = 0;
        g_hits[i] = 0;
    }
    return ok;
}

/* --- barrier, single, reduction, critical sections, locks --- */
static volatile int g_phase[64];
static int g_barrier_ok, g_single_count;
static void region_barrier(void) {
    int me = omp_get_thread_num(), n = omp_get_num_threads();
    g_phase[me] = 1;
    _vcomp_barrier();
    int all = 1;
    for (int i = 0; i < n; i++) if (g_phase[i] != 1) all = 0;
    if (all) _vcomp_atomic_add_i4(&g_barrier_ok, 1);
    _vcomp_barrier();
    for (int k = 0; k < 3; k++) {
        if (_vcomp_single_begin(0)) _vcomp_atomic_add_i4(&g_single_count, 1);
        _vcomp_single_end();
        _vcomp_barrier();
    }
}

static double g_sum;
static void region_reduction(double *sum) {
    double mine = 1.5 * (omp_get_thread_num() + 1);
    _vcomp_reduction_r8(0x100, sum, mine); /* op 1: + */
}

static void *g_cs;
static void *g_lock;
static volatile int g_counter, g_lock_counter;
static i64 g_big;
static void region_critical(void) {
    for (int i = 0; i < 2000; i++) {
        _vcomp_enter_critsect(&g_cs);
        g_counter = g_counter + 1;
        _vcomp_leave_critsect(g_cs);
        omp_set_lock(&g_lock);
        g_lock_counter = g_lock_counter + 1;
        omp_unset_lock(&g_lock);
        _vcomp_atomic_add_i8(&g_big, 0x100000000LL);
    }
}

/* --- nesting and team sizes --- */
static int g_inner_team, g_inner_nested;
static void region_inner(int *out) { if (omp_get_thread_num() == 0) *out = omp_get_num_threads(); }
static void region_outer(void) {
    if (omp_get_thread_num() == 0) _vcomp_fork(1, 1, region_inner, &g_inner_team);
}
static void region_outer_nested(void) {
    if (omp_get_thread_num() == 0) _vcomp_fork(1, 1, region_inner, &g_inner_nested);
}
static int g_size;
static void region_size(void) { if (omp_get_thread_num() == 0) g_size = omp_get_num_threads(); }

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    check_num("max_threads_from_env", omp_get_max_threads() == 4, (unsigned)omp_get_max_threads());
    check("serial_thread_num", omp_get_thread_num() == 0 && omp_get_num_threads() == 1);

    int a = 1, b = 2, c = 3, d = 4, e = 5, f = 6;
    _vcomp_fork(1, 6, region_args, &a, &b, &c, &d, &e, &f);
    check_num("fork_team_size", g_team == 4, (unsigned)g_team);
    check_num("fork_args_on_every_thread", g_threads_seen == 4, (unsigned)g_threads_seen);
    int distinct = g_nums[0] && g_nums[1] && g_nums[2] && g_nums[3];
    for (int i = 0; i < 4; i++) for (int j = i + 1; j < 4; j++) if (g_tids[i] == g_tids[j]) distinct = 0;
    check("fork_distinct_threads", distinct && g_tids[0] == GetCurrentThreadId());
    check("serial_again_after_fork", omp_get_num_threads() == 1);

    _vcomp_fork(1, 1, region_static_simple, g_hits);
    check("static_simple", all_hit_once());
    _vcomp_fork(1, 1, region_static_simple_down, g_hits);
    check("static_simple_decrement", every_third_hit_once());
    _vcomp_fork(1, 1, region_static_simple_i8, g_hits);
    check("static_simple_i8", all_hit_once());
    _vcomp_fork(1, 1, region_static_chunk, g_hits);
    check("static_chunked", all_hit_once());
    _vcomp_fork(1, 1, region_static_chunk_i8, g_hits);
    check("static_chunked_i8", all_hit_once());
    unsigned dyn = 0x42, guided = 0x43, stat = 0x41;
    _vcomp_fork(1, 2, region_dynamic, g_hits, &dyn);
    check("dynamic", all_hit_once());
    _vcomp_fork(1, 2, region_dynamic, g_hits, &guided);
    check("guided", all_hit_once());
    _vcomp_fork(1, 2, region_dynamic, g_hits, &stat);
    check("dynamic_static", all_hit_once());
    _vcomp_fork(1, 2, region_dynamic_i8, g_hits, &dyn);
    check("dynamic_i8", all_hit_once());
    /* Serial (ifval 0): the whole loop goes to the one thread. */
    _vcomp_fork(0, 2, region_dynamic, g_hits, &guided);
    check("dynamic_serial", all_hit_once());

    _vcomp_fork(1, 0, region_barrier);
    check_num("barrier", g_barrier_ok == 4, (unsigned)g_barrier_ok);
    check_num("single_once_per_construct", g_single_count == 3, (unsigned)g_single_count);

    _vcomp_fork(1, 1, region_reduction, &g_sum);
    check("reduction_r8", g_sum == 1.5 + 3.0 + 4.5 + 6.0);

    omp_init_lock(&g_lock);
    _vcomp_fork(1, 0, region_critical);
    omp_destroy_lock(&g_lock);
    check_num("critical_section", g_counter == 8000, (unsigned)g_counter);
    check_num("omp_lock", g_lock_counter == 8000, (unsigned)g_lock_counter);
    check("atomic_add_i8", g_big == 8000LL * 0x100000000LL);

    _vcomp_fork(1, 0, region_outer);
    check_num("nested_runs_serially", g_inner_team == 1, (unsigned)g_inner_team);
    omp_set_nested(1);
    _vcomp_fork(1, 0, region_outer_nested);
    omp_set_nested(0);
    check_num("nested_when_enabled", g_inner_nested == 4, (unsigned)g_inner_nested);

    _vcomp_set_num_threads(2);
    _vcomp_fork(1, 0, region_size);
    check_num("num_threads_clause", g_size == 2, (unsigned)g_size);
    _vcomp_fork(1, 0, region_size);
    check_num("num_threads_clause_once", g_size == 4, (unsigned)g_size);
    _vcomp_fork(0, 0, region_size);
    check_num("if_false_runs_serially", g_size == 1, (unsigned)g_size);

    finish("glue_vcomp");
}
