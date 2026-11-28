//! vcomp140.dll, the MSVC OpenMP runtime, on pthreads. MSVC outlines each `#pragma omp parallel`
//! body into a wrapper function and calls `_vcomp_fork(if, nargs, wrapper, args...)`; the
//! runtime runs the wrapper on every thread of a team (the calling thread is thread 0) and the
//! wrapper asks the runtime for its share of each loop. The semantics follow the documented
//! OpenMP 2.0 behaviour and the observed vcomp ABI (as Wine's vcomp also implements it): static
//! schedules split the iterations evenly with the remainder on the first threads, dynamic and
//! guided schedules hand out chunks under one lock, and team threads stay in a pool for the next
//! parallel region.
//!
//! The team threads are guest threads (TEB, guest stack, DLL thread notifications) made with
//! `rt_win_create_native_thread`, so wrappers see the same environment as on Windows. x86 guests
//! have no adapters for these calls yet, so they stay unsupported there (the glue still compiles
//! for x86 modules).

pub const GLUE_VCOMP_C: &str = r##"
/* --- vcomp140.dll (OpenMP) --- */
#define RT_OMP_DYN_STATIC 0x01u
#define RT_OMP_DYN_CHUNKED 0x02u
#define RT_OMP_DYN_GUIDED 0x03u
#define RT_OMP_DYN_INCREMENT 0x40u

/* State shared by the threads of one team for one worksharing construct. The dynamic loop
   bounds are kept in 64 bits for both the 32-bit and the _i8 entry points; the 32-bit ones
   compute in 32 bits and truncate what they hand out, so the results match 32-bit arithmetic. */
typedef struct {
    uint32_t single;
    uint32_t dynamic;
    uint64_t dyn_first, dyn_last, dyn_iterations, dyn_chunksize;
    int64_t dyn_step;
} RtOmpTask;

typedef struct {
    pthread_cond_t cv;
    int num_threads, finished_threads;
    int nargs;
    uint64_t wrapper;
    const uint64_t *args;
    uint32_t barrier;
    int barrier_count;
} RtOmpTeam;

typedef struct RtOmpThread {
    RtOmpTeam *team;
    RtOmpTask *task;
    int thread_num;
    bool parallel;
    int fork_threads; /* the num_threads clause for the next fork (_vcomp_set_num_threads) */
    uint32_t single, dynamic, dynamic_type;
    uint64_t dynamic_begin, dynamic_end;
    /* pool workers */
    struct RtOmpThread *next_idle;
    pthread_cond_t cv;
} RtOmpThread;

/* One lock guards every team, task and the idle pool, as in vcomp. */
static pthread_mutex_t g_omp_mu = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local RtOmpThread *g_omp_cur;
static RtOmpThread *g_omp_idle;
static int g_omp_num_threads, g_omp_num_procs;
static bool g_omp_nested;
static pthread_once_t g_omp_once = PTHREAD_ONCE_INIT;

/* The team size defaults to the processor count, which GetSystemInfo also reports, and
   OMP_NUM_THREADS overrides it as the Visual C++ runtime documents. */
static void rt_omp_init_once(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    g_omp_num_procs = n > 0 ? (int)n : 1;
    g_omp_num_threads = g_omp_num_procs;
    const char *env = getenv("OMP_NUM_THREADS");
    if (env && *env) {
        char *end = NULL;
        long v = strtol(env, &end, 10);
        if (end != env && v >= 1 && v <= 4096) g_omp_num_threads = (int)v;
    }
}

/* This thread's OpenMP state; outside a parallel region it is a team of one. */
static RtOmpThread *rt_omp_thread(void) {
    pthread_once(&g_omp_once, rt_omp_init_once);
    if (g_omp_cur) return g_omp_cur;
    /* Thread-local, so a short-lived thread that only asks omp_get_max_threads leaks nothing. */
    static _Thread_local struct { RtOmpThread thread; RtOmpTask task; } d;
    memset(&d, 0, sizeof(d));
    d.thread.task = &d.task;
    d.thread.single = 1;
    d.thread.dynamic = 1;
    g_omp_cur = &d.thread;
    return g_omp_cur;
}

static int rt_omp_team_size(const RtOmpThread *t) { return t->team ? t->team->num_threads : 1; }

/* Calls the outlined region `fn(args...)` on the guest stack below `stack_top`, from the forking
   thread's registers (`base`) or from zeroed ones for a pool worker. Wrappers take pointer-sized
   arguments only, passed like any other x64 or ARM64 call. */
static void rt_omp_call_wrapper(const CpuState *base, uint64_t stack_top, uint64_t fn, int nargs, const uint64_t *args) {
    (void)rt_guest_call_at(base, stack_top, fn, nargs, args);
}

/* A pool worker: runs the wrapper of each team it joins, then waits on its own condition for
   the next one. A worker idle for 5 seconds ends, as vcomp's do. */
static uint64_t rt_omp_worker(void *arg, uint64_t stack_top) {
    RtOmpThread *t = (RtOmpThread*)arg;
    g_omp_cur = t;
    pthread_mutex_lock(&g_omp_mu);
    for (;;) {
        RtOmpTeam *team = t->team;
        if (team) {
            pthread_mutex_unlock(&g_omp_mu);
            rt_omp_call_wrapper(NULL, stack_top, team->wrapper, team->nargs, team->args);
            pthread_mutex_lock(&g_omp_mu);
            t->team = NULL;
            t->next_idle = g_omp_idle;
            g_omp_idle = t;
            if (++team->finished_threads >= team->num_threads) pthread_cond_broadcast(&team->cv);
            continue;
        }
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec += 5;
        int rc = 0;
        while (!t->team && rc == 0) rc = pthread_cond_timedwait(&t->cv, &g_omp_mu, &ts);
        if (!t->team) break; /* timed out idle */
    }
    /* Leave the idle pool. */
    for (RtOmpThread **p = &g_omp_idle; *p; p = &(*p)->next_idle) {
        if (*p == t) { *p = t->next_idle; break; }
    }
    pthread_mutex_unlock(&g_omp_mu);
    pthread_cond_destroy(&t->cv);
    free(t);
    g_omp_cur = NULL;
    return 0;
}

static void rt_omp_join_team(RtOmpThread *w, RtOmpTeam *team, RtOmpTask *task, bool parallel) {
    w->team = team;
    w->task = task;
    w->thread_num = team->num_threads++;
    w->parallel = parallel;
    w->fork_threads = 0;
    w->single = 1;
    w->dynamic = 1;
    w->dynamic_type = 0;
}

/* _vcomp_fork(ifval, nargs, wrapper, ...). */
static void rt_omp_fork(CpuState *c, uint32_t ifval, int nargs, uint64_t wrapper, const uint64_t *args) {
    RtOmpThread *prev = rt_omp_thread();
    if (prev->parallel && !g_omp_nested) ifval = 0; /* nested regions run serially by default */
    int want = !ifval ? 1 : prev->fork_threads ? prev->fork_threads : g_omp_num_threads;

    RtOmpTeam team;
    memset(&team, 0, sizeof(team));
    pthread_cond_init(&team.cv, NULL);
    team.num_threads = 1;
    team.nargs = nargs;
    team.wrapper = wrapper;
    team.args = args;
    RtOmpTask task;
    memset(&task, 0, sizeof(task));
    RtOmpThread self;
    memset(&self, 0, sizeof(self));
    self.team = &team;
    self.task = &task;
    self.parallel = ifval || prev->parallel;
    self.single = 1;
    self.dynamic = 1;

    if (want > 1) {
        pthread_mutex_lock(&g_omp_mu);
        while (team.num_threads < want && g_omp_idle) {
            RtOmpThread *w = g_omp_idle;
            g_omp_idle = w->next_idle;
            w->next_idle = NULL;
            rt_omp_join_team(w, &team, &task, self.parallel);
            pthread_cond_signal(&w->cv);
        }
        while (team.num_threads < want) {
            RtOmpThread *w = calloc(1, sizeof(RtOmpThread));
            if (!w) break;
            pthread_cond_init(&w->cv, NULL);
            int num = team.num_threads;
            rt_omp_join_team(w, &team, &task, self.parallel);
            uint64_t h = rt_win_create_native_thread(rt_omp_worker, w);
            if (!h) {
                /* Run with the threads made so far, as vcomp does when CreateThread fails. */
                team.num_threads = num;
                pthread_cond_destroy(&w->cv);
                free(w);
                break;
            }
            rt_close_thread_handle(h);
        }
        pthread_mutex_unlock(&g_omp_mu);
    }

    g_omp_cur = &self;
#ifdef RT_ARCH_ARM64
    uint64_t top = c->sp;
#else
    uint64_t top = c->rsp;
#endif
    rt_omp_call_wrapper(c, top, wrapper, nargs, args);
    g_omp_cur = prev;
    prev->fork_threads = 0;

    if (team.num_threads > 1) {
        pthread_mutex_lock(&g_omp_mu);
        team.finished_threads++;
        while (team.finished_threads < team.num_threads) pthread_cond_wait(&team.cv, &g_omp_mu);
        pthread_mutex_unlock(&g_omp_mu);
    }
    pthread_cond_destroy(&team.cv);
}

/* The variadic arguments of _vcomp_fork: argument `i` of the call (0-based). */
static uint64_t rt_omp_fork_arg(CpuState *c, int i) {
#ifdef RT_ARCH_ARM64
    return i < 8 ? c->x[i] : rd64(c->sp + 8u * (uint64_t)(i - 8));
#else
    switch (i) {
    case 0: return c->rcx;
    case 1: return c->rdx;
    case 2: return c->r8;
    case 3: return c->r9;
    default: return rd64(c->rsp + 8u * (uint64_t)i);
    }
#endif
}

static void rt_omp_fork_call(CpuState *c) {
    uint32_t ifval = (uint32_t)rt_omp_fork_arg(c, 0);
    int nargs = (int)(int32_t)(uint32_t)rt_omp_fork_arg(c, 1);
    uint64_t wrapper = rt_omp_fork_arg(c, 2);
    if (nargs < 0) nargs = 0;
    if (nargs > 4096) rt_trap("_vcomp_fork: implausible argument count");
    uint64_t small[16];
    uint64_t *args = nargs <= 16 ? small : malloc(sizeof(uint64_t) * (size_t)nargs);
    if (!args) rt_trap("out of memory for _vcomp_fork arguments");
    for (int i = 0; i < nargs; i++) args[i] = rt_omp_fork_arg(c, 3 + i);
    rt_omp_fork(c, ifval, nargs, wrapper, args);
    if (args != small) free(args);
}

static void rt_omp_barrier(void) {
    RtOmpTeam *team = rt_omp_thread()->team;
    if (!team) return;
    pthread_mutex_lock(&g_omp_mu);
    if (++team->barrier_count >= team->num_threads) {
        team->barrier++;
        team->barrier_count = 0;
        pthread_cond_broadcast(&team->cv);
    } else {
        uint32_t gen = team->barrier;
        while (team->barrier == gen) pthread_cond_wait(&team->cv, &g_omp_mu);
    }
    pthread_mutex_unlock(&g_omp_mu);
}

/* The first thread of the team to reach a `single` construct runs it. */
static int rt_omp_single_begin(void) {
    RtOmpThread *t = rt_omp_thread();
    int ret = 0;
    pthread_mutex_lock(&g_omp_mu);
    t->single++;
    if ((int32_t)(t->single - t->task->single) > 0) { t->task->single = t->single; ret = 1; }
    pthread_mutex_unlock(&g_omp_mu);
    return ret;
}

/* schedule(static) without a chunk size: one contiguous block per thread, the remainder going
   one iteration each to the first threads. `bits` is 32 or 64; begin and end are written as
   that width. */
static void rt_omp_static_simple(uint64_t first, uint64_t last, int64_t step, bool increment,
                                 uint64_t begin_p, uint64_t end_p, int bits) {
    RtOmpThread *t = rt_omp_thread();
    uint64_t mask = bits == 32 ? 0xFFFFFFFFULL : ~0ULL;
    uint64_t n = (uint64_t)rt_omp_team_size(t), num = (uint64_t)t->thread_num;
    uint64_t b, e;
    if (n == 1) { b = first; e = last; }
    else if (step <= 0) { b = 0; e = increment ? ~0ULL : 1; }
    else {
        uint64_t iterations;
        if (increment) iterations = 1 + ((last - first) & mask) / (uint64_t)step;
        else { iterations = 1 + ((first - last) & mask) / (uint64_t)step; step = -step; }
        iterations &= mask;
        uint64_t per = iterations / n, rem = iterations - per * n;
        if (num < rem) per++;
        else if (per) first += rem * (uint64_t)step;
        else { per = 0; }
        if (!per) { b = first; e = first - (uint64_t)step; }
        else { b = first + per * num * (uint64_t)step; e = b + (per - 1) * (uint64_t)step; }
    }
    if (bits == 32) { wr32(begin_p, (uint32_t)b); wr32(end_p, (uint32_t)e); }
    else { wr64(begin_p, b); wr64(end_p, e); }
}

/* schedule(static, chunk): thread k runs chunks k, k + n, k + 2n, ...; the caller loops
   *loops times from *begin..*end, adding *next to both each time. */
static void rt_omp_static_init(int64_t first, int64_t last, int64_t step, int64_t chunk, uint64_t loops_p,
                               uint64_t begin_p, uint64_t end_p, uint64_t next_p, uint64_t lastchunk_p, int bits) {
    RtOmpThread *t = rt_omp_thread();
    int n = rt_omp_team_size(t), num = t->thread_num;
    uint64_t mask = bits == 32 ? 0xFFFFFFFFULL : ~0ULL;
    bool have_begin = begin_p != 0;
    uint64_t loops = 0;
    int64_t b = 0, e = 0, nx = 0, lc = 0;
    bool write_rest = true;
    if (n == 1 && chunk != 1) { loops = 1; b = first; e = last; nx = 0; lc = first; }
    else if (first == last) {
        loops = num == 0;
        if (num != 0) write_rest = false;
        else { b = first; e = last; nx = 0; lc = first; }
    } else if (step <= 0) { loops = 0; write_rest = false; }
    else {
        uint64_t iterations;
        if (first < last) iterations = 1 + (((uint64_t)last - (uint64_t)first) & mask) / (uint64_t)step;
        else { iterations = 1 + (((uint64_t)first - (uint64_t)last) & mask) / (uint64_t)step; step = -step; }
        iterations &= mask;
        if (chunk < 1) chunk = 1;
        uint64_t chunks = iterations / (uint64_t)chunk + (iterations % (uint64_t)chunk != 0);
        uint64_t per = chunks / (uint64_t)n, rem = chunks - per * (uint64_t)n;
        loops = per + ((uint64_t)num < rem);
        b = first + (int64_t)num * chunk * step;
        e = b + (chunk - 1) * step;
        nx = chunk * (int64_t)n * step;
        lc = first + (int64_t)(chunks - 1) * chunk * step;
    }
    if (bits == 32) {
        wr32(loops_p, (uint32_t)loops);
        if (!write_rest) return;
        if (have_begin) wr32(begin_p, (uint32_t)b);
        wr32(end_p, (uint32_t)e);
        wr32(next_p, (uint32_t)nx);
        if (have_begin) wr32(lastchunk_p, (uint32_t)lc);
    } else {
        wr64(loops_p, loops);
        if (!write_rest) return;
        if (have_begin) wr64(begin_p, (uint64_t)b);
        wr64(end_p, (uint64_t)e);
        wr64(next_p, (uint64_t)nx);
        if (have_begin) wr64(lastchunk_p, (uint64_t)lc);
    }
}

/* schedule(dynamic | guided | runtime): flags hold the kind and RT_OMP_DYN_INCREMENT. */
static void rt_omp_dynamic_init(uint32_t flags, uint64_t first, uint64_t last, int64_t step, uint64_t chunk, int bits) {
    RtOmpThread *t = rt_omp_thread();
    RtOmpTask *task = t->task;
    uint64_t mask = bits == 32 ? 0xFFFFFFFFULL : ~0ULL;
    uint64_t n = (uint64_t)rt_omp_team_size(t), num = (uint64_t)t->thread_num;
    uint32_t type = flags & ~RT_OMP_DYN_INCREMENT;
    if (step <= 0) { t->dynamic_type = 0; return; }
    uint64_t iterations;
    if (flags & RT_OMP_DYN_INCREMENT) iterations = 1 + ((last - first) & mask) / (uint64_t)step;
    else { iterations = 1 + ((first - last) & mask) / (uint64_t)step; step = -step; }
    iterations &= mask;
    if (type == RT_OMP_DYN_STATIC) {
        uint64_t per = iterations / n, rem = iterations - per * n;
        if (num < rem) per++;
        else if (per) first += rem * (uint64_t)step;
        else { t->dynamic_type = 0; return; }
        t->dynamic_type = RT_OMP_DYN_STATIC;
        t->dynamic_begin = (first + per * num * (uint64_t)step) & mask;
        t->dynamic_end = (t->dynamic_begin + (per - 1) * (uint64_t)step) & mask;
        return;
    }
    /* Any other kind is handed out as guided, the closest documented schedule. */
    if (type != RT_OMP_DYN_CHUNKED && type != RT_OMP_DYN_GUIDED) type = RT_OMP_DYN_GUIDED;
    pthread_mutex_lock(&g_omp_mu);
    t->dynamic++;
    t->dynamic_type = type;
    if ((int32_t)(t->dynamic - task->dynamic) > 0) {
        task->dynamic = t->dynamic;
        task->dyn_first = first & mask;
        task->dyn_last = last & mask;
        task->dyn_iterations = iterations;
        task->dyn_step = step;
        task->dyn_chunksize = chunk & mask;
    }
    pthread_mutex_unlock(&g_omp_mu);
}

/* The next chunk of a dynamic loop for this thread: 1 with *begin..*end set, or 0 when done. */
static int rt_omp_dynamic_next(uint64_t begin_p, uint64_t end_p, int bits) {
    RtOmpThread *t = rt_omp_thread();
    RtOmpTask *task = t->task;
    uint64_t mask = bits == 32 ? 0xFFFFFFFFULL : ~0ULL;
    uint64_t b = 0, e = 0;
    int ret = 0;
    if (t->dynamic_type == RT_OMP_DYN_STATIC) {
        b = t->dynamic_begin; e = t->dynamic_end;
        t->dynamic_type = 0;
        ret = 1;
    } else if (t->dynamic_type == RT_OMP_DYN_CHUNKED || t->dynamic_type == RT_OMP_DYN_GUIDED) {
        uint64_t n = (uint64_t)rt_omp_team_size(t);
        pthread_mutex_lock(&g_omp_mu);
        if (t->dynamic == task->dynamic && task->dyn_iterations != 0) {
            uint64_t it = task->dyn_iterations < task->dyn_chunksize ? task->dyn_iterations : task->dyn_chunksize;
            if (t->dynamic_type == RT_OMP_DYN_GUIDED && task->dyn_iterations > n * task->dyn_chunksize)
                it = (task->dyn_iterations + n - 1) / n;
            if (it == 0) it = 1; /* a chunk size of 0 still makes progress */
            b = task->dyn_first;
            e = (task->dyn_first + (it - 1) * (uint64_t)task->dyn_step) & mask;
            task->dyn_iterations -= it;
            task->dyn_first = (task->dyn_first + it * (uint64_t)task->dyn_step) & mask;
            if (!task->dyn_iterations) e = task->dyn_last;
            ret = 1;
        }
        pthread_mutex_unlock(&g_omp_mu);
    }
    if (ret) {
        if (bits == 32) { wr32(begin_p, (uint32_t)b); wr32(end_p, (uint32_t)e); }
        else { wr64(begin_p, b); wr64(end_p, e); }
    }
    return ret;
}

/* reduction(op: double): the op is in bits 8-11 of flags. vcomp maps the operators that make no
   sense for doubles (&, |, ^) to logical or, and anything past || to ||. */
static void rt_omp_reduction_r8(uint32_t flags, uint64_t dest, double val) {
    uint32_t op = (flags >> 8) & 0xFu;
    if (op > 7) op = 7;
    uint64_t *p = (uint64_t*)(uintptr_t)dest;
    uint64_t old = __atomic_load_n(p, __ATOMIC_RELAXED), nv;
    do {
        double cur, r;
        memcpy(&cur, &old, 8);
        switch (op) {
        case 0: case 1: r = cur + val; break;
        case 2: r = cur * val; break;
        case 6: r = (cur != 0.0 && val != 0.0) ? 1.0 : 0.0; break;
        default: r = (cur != 0.0 || val != 0.0) ? 1.0 : 0.0; break;
        }
        memcpy(&nv, &r, 8);
    } while (!__atomic_compare_exchange_n(p, &old, nv, true, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED));
}

/* Critical sections and OpenMP locks: the guest slot holds a pointer to one of these. */
typedef struct { pthread_mutex_t mu; } RtOmpLock;
static RtOmpLock *rt_omp_lock_new(bool recursive) {
    RtOmpLock *l = malloc(sizeof(RtOmpLock));
    if (!l) rt_trap("out of memory for an OpenMP lock");
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    /* omp_lock_t is not nestable: setting it twice on one thread is an error vcomp reports,
       which an error-checking mutex detects. */
    pthread_mutexattr_settype(&a, recursive ? PTHREAD_MUTEX_RECURSIVE : PTHREAD_MUTEX_ERRORCHECK);
    pthread_mutex_init(&l->mu, &a);
    pthread_mutexattr_destroy(&a);
    return l;
}
/* _vcomp_enter_critsect(CRITICAL_SECTION **slot): the first thread in creates the lock. */
static void rt_omp_enter_critsect(uint64_t slot) {
    if (!slot) return;
    uint64_t *p = (uint64_t*)(uintptr_t)slot;
    uint64_t cur = __atomic_load_n(p, __ATOMIC_ACQUIRE);
    if (!cur) {
        RtOmpLock *l = rt_omp_lock_new(true);
        uint64_t want = (uint64_t)(uintptr_t)l, expected = 0;
        if (__atomic_compare_exchange_n(p, &expected, want, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) cur = want;
        else { pthread_mutex_destroy(&l->mu); free(l); cur = expected; }
    }
    pthread_mutex_lock(&((RtOmpLock*)(uintptr_t)cur)->mu);
}
static void rt_omp_leave_critsect(uint64_t lock) {
    if (lock) pthread_mutex_unlock(&((RtOmpLock*)(uintptr_t)lock)->mu);
}
static void rt_omp_set_lock(uint64_t slot) {
    RtOmpLock *l = slot ? (RtOmpLock*)(uintptr_t)rd64(slot) : NULL;
    if (!l) return;
    if (pthread_mutex_lock(&l->mu) == EDEADLK) rt_trap("omp_set_lock called while holding the lock");
}
static void rt_omp_unset_lock(uint64_t slot) {
    RtOmpLock *l = slot ? (RtOmpLock*)(uintptr_t)rd64(slot) : NULL;
    if (l) pthread_mutex_unlock(&l->mu);
}
static void rt_omp_destroy_lock(uint64_t slot) {
    RtOmpLock *l = slot ? (RtOmpLock*)(uintptr_t)rd64(slot) : NULL;
    if (!l) return;
    pthread_mutex_destroy(&l->mu);
    free(l);
}

#ifdef RT_ARCH_ARM64
/* Arguments past x7 are on the stack (the nine-argument static loop initializers pass
   `lastchunk` there). */
#define RT_OMP_ARG(i) rt_omp_fork_arg(c, (i))
/* The first floating-point argument: d0 on ARM64, the third argument's xmm2 on x64. */
#define RT_OMP_DBL_ARG3 (rt_a64_v[0].f64[0])
#else
#define RT_OMP_ARG(i) rt_omp_fork_arg(c, (i))
static inline double rt_omp_xmm_double(const CpuState *c, int i) { double d; memcpy(&d, c->xmm[i], 8); return d; }
#define RT_OMP_DBL_ARG3 rt_omp_xmm_double(c, 2)
#endif
#define RT_OMP_RET(v) do { uint64_t _v = (uint64_t)(v); c->rax = _v; } while (0)
"##;

/// Lowering bodies for vcomp140.dll. Arguments are read by position: x64 and ARM64 pass the
/// first integer arguments in registers and the rest on the stack.
pub fn api_body(sym: &str) -> Option<&'static str> {
    let body = match sym {
        "rt_api_vcomp_fork" => "rt_omp_fork_call(c);",
        "rt_api_vcomp_barrier" => "rt_omp_barrier();",
        "rt_api_vcomp_single_begin" => "RT_OMP_RET(rt_omp_single_begin());",
        "rt_api_vcomp_nothing" => "",
        "rt_api_vcomp_set_num_threads" => {
            "int n = (int)(int32_t)(uint32_t)RT_OMP_ARG(0); if (n >= 1) rt_omp_thread()->fork_threads = n;"
        }
        "rt_api_vcomp_for_static_simple_init" => {
            "rt_omp_static_simple((uint32_t)RT_OMP_ARG(0), (uint32_t)RT_OMP_ARG(1), (int32_t)(uint32_t)RT_OMP_ARG(2), (uint32_t)RT_OMP_ARG(3) != 0, RT_OMP_ARG(4), RT_OMP_ARG(5), 32);"
        }
        "rt_api_vcomp_for_static_simple_init_i8" => {
            "rt_omp_static_simple(RT_OMP_ARG(0), RT_OMP_ARG(1), (int64_t)RT_OMP_ARG(2), (uint32_t)RT_OMP_ARG(3) != 0, RT_OMP_ARG(4), RT_OMP_ARG(5), 64);"
        }
        "rt_api_vcomp_for_static_init" => {
            "rt_omp_static_init((int32_t)(uint32_t)RT_OMP_ARG(0), (int32_t)(uint32_t)RT_OMP_ARG(1), (int32_t)(uint32_t)RT_OMP_ARG(2), (int32_t)(uint32_t)RT_OMP_ARG(3), RT_OMP_ARG(4), RT_OMP_ARG(5), RT_OMP_ARG(6), RT_OMP_ARG(7), RT_OMP_ARG(8), 32);"
        }
        "rt_api_vcomp_for_static_init_i8" => {
            "rt_omp_static_init((int64_t)RT_OMP_ARG(0), (int64_t)RT_OMP_ARG(1), (int64_t)RT_OMP_ARG(2), (int64_t)RT_OMP_ARG(3), RT_OMP_ARG(4), RT_OMP_ARG(5), RT_OMP_ARG(6), RT_OMP_ARG(7), RT_OMP_ARG(8), 64);"
        }
        "rt_api_vcomp_for_dynamic_init" => {
            "rt_omp_dynamic_init((uint32_t)RT_OMP_ARG(0), (uint32_t)RT_OMP_ARG(1), (uint32_t)RT_OMP_ARG(2), (int32_t)(uint32_t)RT_OMP_ARG(3), (uint32_t)RT_OMP_ARG(4), 32);"
        }
        "rt_api_vcomp_for_dynamic_init_i8" => {
            "rt_omp_dynamic_init((uint32_t)RT_OMP_ARG(0), RT_OMP_ARG(1), RT_OMP_ARG(2), (int64_t)RT_OMP_ARG(3), RT_OMP_ARG(4), 64);"
        }
        "rt_api_vcomp_for_dynamic_next" => {
            "RT_OMP_RET(rt_omp_dynamic_next(RT_OMP_ARG(0), RT_OMP_ARG(1), 32));"
        }
        "rt_api_vcomp_for_dynamic_next_i8" => {
            "RT_OMP_RET(rt_omp_dynamic_next(RT_OMP_ARG(0), RT_OMP_ARG(1), 64));"
        }
        "rt_api_vcomp_reduction_r8" => {
            "rt_omp_reduction_r8((uint32_t)RT_OMP_ARG(0), RT_OMP_ARG(1), RT_OMP_DBL_ARG3);"
        }
        "rt_api_vcomp_atomic_add_i4" => {
            "if (RT_OMP_ARG(0)) __atomic_fetch_add((int32_t*)(uintptr_t)RT_OMP_ARG(0), (int32_t)(uint32_t)RT_OMP_ARG(1), __ATOMIC_SEQ_CST);"
        }
        "rt_api_vcomp_atomic_add_i8" => {
            "if (RT_OMP_ARG(0)) __atomic_fetch_add((int64_t*)(uintptr_t)RT_OMP_ARG(0), (int64_t)RT_OMP_ARG(1), __ATOMIC_SEQ_CST);"
        }
        "rt_api_vcomp_enter_critsect" => "rt_omp_enter_critsect(RT_OMP_ARG(0));",
        "rt_api_vcomp_leave_critsect" => "rt_omp_leave_critsect(RT_OMP_ARG(0));",
        "rt_api_omp_get_thread_num" => "RT_OMP_RET((uint32_t)rt_omp_thread()->thread_num);",
        "rt_api_omp_get_num_threads" => "RT_OMP_RET((uint32_t)rt_omp_team_size(rt_omp_thread()));",
        "rt_api_omp_get_max_threads" => "rt_omp_thread(); RT_OMP_RET((uint32_t)g_omp_num_threads);",
        "rt_api_omp_get_num_procs" => "rt_omp_thread(); RT_OMP_RET((uint32_t)g_omp_num_procs);",
        "rt_api_omp_in_parallel" => "RT_OMP_RET(rt_omp_thread()->parallel ? 1u : 0u);",
        "rt_api_omp_set_nested" => "rt_omp_thread(); g_omp_nested = (uint32_t)RT_OMP_ARG(0) != 0;",
        "rt_api_omp_set_num_threads" => {
            "rt_omp_thread(); int n = (int)(int32_t)(uint32_t)RT_OMP_ARG(0); if (n >= 1) g_omp_num_threads = n;"
        }
        "rt_api_omp_init_lock" => {
            "if (RT_OMP_ARG(0)) wr64(RT_OMP_ARG(0), (uint64_t)(uintptr_t)rt_omp_lock_new(false));"
        }
        "rt_api_omp_destroy_lock" => "rt_omp_destroy_lock(RT_OMP_ARG(0));",
        "rt_api_omp_set_lock" => "rt_omp_set_lock(RT_OMP_ARG(0));",
        "rt_api_omp_unset_lock" => "rt_omp_unset_lock(RT_OMP_ARG(0));",
        _ => return None,
    };
    Some(body)
}
