//! vcomp140.dll, the MSVC OpenMP runtime, on pthreads. MSVC outlines the body of each
//! `#pragma omp parallel` into a function and calls `_vcomp_fork(if, nargs, body, args...)`.
//! Every thread of the team runs the body, the calling thread as thread 0, and the body asks the
//! runtime for its share of each worksharing loop. The behaviour follows the OpenMP 2.0
//! specification that MSVC implements (Microsoft's "OpenMP in Visual C++" documentation):
//!
//! - Static schedules without a chunk give each thread one contiguous block, the blocks differing
//!   in size by at most one iteration. With a chunk, thread `t` runs chunks `t`, `t + T`, ...
//! - Dynamic schedules hand out chunks from a shared counter with an atomic add; guided ones
//!   shrink the chunk with the work left (half of the remaining share of each thread, never below
//!   the requested chunk).
//! - `single` goes to the first thread that reaches it, decided by one compare-and-swap.
//! - Barriers are sense-reversing: the last thread to arrive flips the team's sense.
//! - A nested region runs on a team of one unless nesting is on (`omp_set_nested`,
//!   `OMP_NESTED`), and the team size comes from the `num_threads` clause, then
//!   `omp_set_num_threads`, then `OMP_NUM_THREADS`, then the processor count.
//!
//! Workers are guest threads (TEB, guest stack, DLL thread notifications) made with
//! `rt_win_create_native_thread`. They stay parked between regions and are reused. x86 guests
//! have no adapters for these calls yet, so they stay unsupported there (the glue still compiles
//! for x86 modules).

pub const GLUE_VCOMP_C: &str = r##"
/* --- vcomp140.dll (OpenMP) --- */
/* _vcomp_for_dynamic_init flags: the schedule kind, and bit 6 for a loop that counts up. */
#define RT_OMP_KIND_STATIC 1u
#define RT_OMP_KIND_DYNAMIC 2u
#define RT_OMP_KIND_GUIDED 3u
#define RT_OMP_COUNTS_UP 0x40u

/* A worksharing loop as the runtime sees it: `count` iterations, iteration i having the value
   origin + i * delta in the loop variable's width (`mask`). */
typedef struct { uint64_t origin; int64_t delta; uint64_t count; uint64_t mask; } RtOmpRange;

/* A loop shared out on demand (dynamic and guided schedules). Each member counts the loops it
   enters, so the n-th loop of a region is the same object for every member; the first member to
   enter it creates it, and the last one to find it empty frees it. */
typedef struct RtOmpShared {
    struct RtOmpShared *next;
    uint32_t ordinal;
    uint32_t kind;
    RtOmpRange range;
    uint64_t min_chunk;
    uint64_t claimed;   /* iterations handed out so far, updated atomically */
    int drained;        /* members that found the loop empty */
} RtOmpShared;

typedef struct RtOmpTeam {
    int size;
    uint64_t body;
    int nargs;
    const uint64_t *args;
    pthread_mutex_t lock;     /* the shared loop list, the barrier sleep and the join */
    pthread_cond_t wake;
    int outstanding;          /* workers still running the body */
    int barrier_count;        /* members that have reached the current barrier */
    bool barrier_sense;
    uint32_t singles_taken;   /* single constructs claimed, updated with compare-and-swap */
    RtOmpShared *shared;
} RtOmpTeam;

/* One thread's place in its current team, with the ICVs it carries into nested regions. */
typedef struct RtOmpMember {
    RtOmpTeam *team;
    int index;
    int nthreads;             /* nthreads-var: the team size this thread asks for */
    int clause_threads;       /* num_threads clause for the next region only, 0 for none */
    int active_levels;        /* enclosing parallel regions with more than one thread */
    bool sense;               /* this member's barrier sense */
    uint32_t singles_seen, loops_seen;
    RtOmpShared *current;     /* the dynamic loop this member is in */
    bool static_pending;      /* schedule(static) through the dynamic interface */
    uint64_t static_begin, static_end;
} RtOmpMember;

static pthread_once_t g_omp_once = PTHREAD_ONCE_INIT;
static int g_omp_procs, g_omp_default_threads;
static bool g_omp_nested;

static bool rt_omp_env_true(const char *v) {
    return v && (!strcasecmp(v, "true") || !strcmp(v, "1") || !strcasecmp(v, "yes"));
}
/* The ICV defaults: the processor count (what GetSystemInfo reports), OMP_NUM_THREADS and
   OMP_NESTED as Microsoft documents them for its runtime. */
static void rt_omp_setup(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    g_omp_procs = n > 0 ? (int)n : 1;
    g_omp_default_threads = g_omp_procs;
    const char *env = getenv("OMP_NUM_THREADS");
    if (env && *env) {
        char *end = NULL;
        long v = strtol(env, &end, 10);
        if (end != env && v >= 1 && v <= 4096) g_omp_default_threads = (int)v;
    }
    g_omp_nested = rt_omp_env_true(getenv("OMP_NESTED"));
}

/* Outside any region a thread is the only member of a team of its own, kept in thread-local
   storage, so nothing is allocated for threads that only query the runtime. */
static _Thread_local RtOmpMember *g_omp_self;
static _Thread_local RtOmpTeam g_omp_solo_team;
static _Thread_local RtOmpMember g_omp_solo_member;
static _Thread_local bool g_omp_solo_ready;

static RtOmpMember *rt_omp_me(void) {
    pthread_once(&g_omp_once, rt_omp_setup);
    if (g_omp_self) return g_omp_self;
    if (!g_omp_solo_ready) {
        memset(&g_omp_solo_team, 0, sizeof(g_omp_solo_team));
        g_omp_solo_team.size = 1;
        pthread_mutex_init(&g_omp_solo_team.lock, NULL);
        pthread_cond_init(&g_omp_solo_team.wake, NULL);
        memset(&g_omp_solo_member, 0, sizeof(g_omp_solo_member));
        g_omp_solo_member.team = &g_omp_solo_team;
        g_omp_solo_member.nthreads = g_omp_default_threads;
        g_omp_solo_ready = true;
    }
    g_omp_self = &g_omp_solo_member;
    return g_omp_self;
}

/* --- the worker pool --- */
typedef struct RtOmpWorker {
    struct RtOmpWorker *link;
    pthread_mutex_t lock;
    pthread_cond_t ready;
    RtOmpTeam *team;          /* the job: run this team's body as member `index` */
    int index;
    int nthreads, active_levels;
    bool busy;
} RtOmpWorker;
static pthread_mutex_t g_omp_pool_lock = PTHREAD_MUTEX_INITIALIZER;
static RtOmpWorker *g_omp_pool;

static void rt_omp_member_init(RtOmpMember *m, RtOmpTeam *team, int index, int nthreads, int active_levels) {
    memset(m, 0, sizeof(*m));
    m->team = team;
    m->index = index;
    m->nthreads = nthreads;
    m->active_levels = active_levels;
}

static uint64_t rt_omp_worker_main(void *arg, uint64_t stack_top) {
    RtOmpWorker *w = (RtOmpWorker*)arg;
    pthread_once(&g_omp_once, rt_omp_setup);
    for (;;) {
        pthread_mutex_lock(&w->lock);
        while (!w->team) pthread_cond_wait(&w->ready, &w->lock);
        RtOmpTeam *team = w->team;
        RtOmpMember me;
        rt_omp_member_init(&me, team, w->index, w->nthreads, w->active_levels);
        pthread_mutex_unlock(&w->lock);
        g_omp_self = &me;
        (void)rt_guest_call_at(NULL, stack_top, team->body, team->nargs, team->args);
        g_omp_self = NULL;
        pthread_mutex_lock(&w->lock);
        w->team = NULL;
        pthread_mutex_unlock(&w->lock);
        pthread_mutex_lock(&g_omp_pool_lock);
        w->busy = false;
        pthread_mutex_unlock(&g_omp_pool_lock);
        pthread_mutex_lock(&team->lock);
        if (--team->outstanding == 0) pthread_cond_broadcast(&team->wake);
        pthread_mutex_unlock(&team->lock);
    }
    return 0;
}

/* An idle worker, marked busy, or a new one; NULL when no thread can be made. */
static RtOmpWorker *rt_omp_hire(void) {
    pthread_mutex_lock(&g_omp_pool_lock);
    for (RtOmpWorker *w = g_omp_pool; w; w = w->link) {
        if (!w->busy) { w->busy = true; pthread_mutex_unlock(&g_omp_pool_lock); return w; }
    }
    RtOmpWorker *w = (RtOmpWorker*)calloc(1, sizeof(RtOmpWorker));
    if (w) {
        pthread_mutex_init(&w->lock, NULL);
        pthread_cond_init(&w->ready, NULL);
        w->busy = true;
        uint64_t h = rt_win_create_native_thread(rt_omp_worker_main, w);
        if (h) {
            rt_close_thread_handle(h);
            w->link = g_omp_pool;
            g_omp_pool = w;
        } else {
            pthread_mutex_destroy(&w->lock);
            pthread_cond_destroy(&w->ready);
            free(w);
            w = NULL;
        }
    }
    pthread_mutex_unlock(&g_omp_pool_lock);
    return w;
}

/* --- parallel regions --- */
static void rt_omp_parallel(CpuState *c, bool if_clause, uint64_t body, int nargs, const uint64_t *args) {
    RtOmpMember *outer = rt_omp_me();
    int want = outer->clause_threads ? outer->clause_threads : outer->nthreads;
    outer->clause_threads = 0; /* the clause covers this region only */
    if (!if_clause || (outer->active_levels > 0 && !g_omp_nested) || want < 1) want = 1;

    RtOmpTeam team;
    memset(&team, 0, sizeof(team));
    pthread_mutex_init(&team.lock, NULL);
    pthread_cond_init(&team.wake, NULL);
    team.body = body;
    team.nargs = nargs;
    team.args = args;
    team.size = 1;
    int levels = outer->active_levels + (want > 1 ? 1 : 0);

    /* Hire the workers first, so the team size is final before anyone runs the body. */
    RtOmpWorker *crew[256];
    int hired = 0;
    while (hired + 1 < want && hired < (int)(sizeof(crew) / sizeof(crew[0]))) {
        RtOmpWorker *w = rt_omp_hire();
        if (!w) break; /* run with the threads there are */
        crew[hired++] = w;
    }
    team.size = 1 + hired;
    if (team.size == 1) levels = outer->active_levels;
    team.outstanding = hired;
    for (int i = 0; i < hired; i++) {
        RtOmpWorker *w = crew[i];
        pthread_mutex_lock(&w->lock);
        w->index = i + 1;
        w->nthreads = outer->nthreads;
        w->active_levels = levels;
        w->team = &team;
        pthread_cond_signal(&w->ready);
        pthread_mutex_unlock(&w->lock);
    }

    RtOmpMember master;
    rt_omp_member_init(&master, &team, 0, outer->nthreads, levels);
    g_omp_self = &master;
#ifdef RT_ARCH_ARM64
    uint64_t top = c->sp;
#else
    uint64_t top = c->rsp;
#endif
    (void)rt_guest_call_at(c, top, body, nargs, args);
    g_omp_self = outer;

    /* The end of the region joins the team. */
    pthread_mutex_lock(&team.lock);
    while (team.outstanding > 0) pthread_cond_wait(&team.wake, &team.lock);
    pthread_mutex_unlock(&team.lock);
    for (RtOmpShared *s = team.shared; s; ) { RtOmpShared *n = s->next; free(s); s = n; }
    pthread_mutex_destroy(&team.lock);
    pthread_cond_destroy(&team.wake);
}

/* Argument `i` (0-based) of the lowered call: x64 passes four in registers and the rest at
   rsp + 8 * i, ARM64 passes eight in x0-x7 and the rest from sp. */
static uint64_t rt_omp_arg(CpuState *c, int i) {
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

/* _vcomp_fork(if, nargs, body, ...): the body's arguments follow `body` in the variadic part. */
static void rt_omp_fork_call(CpuState *c) {
    bool if_clause = (uint32_t)rt_omp_arg(c, 0) != 0;
    int nargs = (int)(int32_t)(uint32_t)rt_omp_arg(c, 1);
    uint64_t body = rt_omp_arg(c, 2);
    if (nargs < 0) nargs = 0;
    if (nargs > 4096) rt_trap("_vcomp_fork: implausible argument count");
    uint64_t inline_args[16];
    uint64_t *args = nargs <= 16 ? inline_args : (uint64_t*)malloc(sizeof(uint64_t) * (size_t)nargs);
    if (!args) rt_trap("out of memory for _vcomp_fork arguments");
    for (int i = 0; i < nargs; i++) args[i] = rt_omp_arg(c, 3 + i);
    rt_omp_parallel(c, if_clause, body, nargs, args);
    if (args != inline_args) free(args);
}

/* A sense-reversing barrier: each member flips its own sense on arrival; the last to arrive
   resets the count and publishes the new sense, which releases the others. */
static void rt_omp_barrier(void) {
    RtOmpMember *m = rt_omp_me();
    RtOmpTeam *t = m->team;
    if (t->size <= 1) return;
    m->sense = !m->sense;
    pthread_mutex_lock(&t->lock);
    if (++t->barrier_count == t->size) {
        t->barrier_count = 0;
        t->barrier_sense = m->sense;
        pthread_cond_broadcast(&t->wake);
    } else {
        while (t->barrier_sense != m->sense) pthread_cond_wait(&t->wake, &t->lock);
    }
    pthread_mutex_unlock(&t->lock);
}

/* single: member's k-th single construct goes to whoever moves the team's count from k - 1 to k
   first. Everyone passes the constructs in the same order, so each one is claimed once. */
static int rt_omp_single_begin(void) {
    RtOmpMember *m = rt_omp_me();
    uint32_t k = ++m->singles_seen;
    uint32_t expected = k - 1;
    return __atomic_compare_exchange_n(&m->team->singles_taken, &expected, k, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) ? 1 : 0;
}

/* --- worksharing loops --- */
/* The range of a loop from first, last and step. A positive step counts toward `last` from
   `first` in the direction `up` gives; a negative one counts down. step 0 has no iterations. */
static RtOmpRange rt_omp_range(uint64_t first, uint64_t last, int64_t step, bool up, int bits) {
    RtOmpRange r;
    r.mask = bits == 32 ? 0xFFFFFFFFULL : ~0ULL;
    r.origin = first & r.mask;
    r.count = 0;
    r.delta = 0;
    if (step == 0) return r;
    uint64_t mag = step < 0 ? (uint64_t)0 - (uint64_t)step : (uint64_t)step;
    if (step < 0) up = false;
    uint64_t span = (up ? last - first : first - last) & r.mask;
    r.count = span / mag + 1;
    r.delta = up ? (int64_t)mag : -(int64_t)mag;
    return r;
}
static uint64_t rt_omp_value(const RtOmpRange *r, uint64_t i) { return (r->origin + i * (uint64_t)r->delta) & r->mask; }

/* Member `t` of `n` takes the t-th of n blocks whose sizes differ by at most one: the first
   count % n blocks have one iteration more. *len is 0 when the block is empty. */
static uint64_t rt_omp_block(uint64_t count, uint64_t n, uint64_t t, uint64_t *len) {
    uint64_t base = count / n, extra = count % n;
    *len = base + (t < extra ? 1 : 0);
    return t * base + (t < extra ? t : extra);
}

static void rt_omp_store(uint64_t at, uint64_t v, int bits) {
    if (!at) return;
    if (bits == 32) wr32(at, (uint32_t)v); else wr64(at, v);
}

/* The bounds of a block as the compiled loop reads them; an empty block ends one step before it
   begins, so `for (i = begin; i <= end; i += step)` (or >= counting down) runs no iteration. */
static void rt_omp_block_bounds(const RtOmpRange *r, uint64_t start, uint64_t len, uint64_t *begin, uint64_t *end) {
    *begin = rt_omp_value(r, start);
    *end = len ? rt_omp_value(r, start + len - 1) : (*begin - (uint64_t)r->delta) & r->mask;
}

/* _vcomp_for_static_simple_init(first, last, step, up, &begin, &end): schedule(static). */
static void rt_omp_static_block(uint64_t first, uint64_t last, int64_t step, bool up, uint64_t begin_at, uint64_t end_at, int bits) {
    RtOmpMember *m = rt_omp_me();
    RtOmpRange r = rt_omp_range(first, last, step, up, bits);
    uint64_t len = 0, start = r.count ? rt_omp_block(r.count, (uint64_t)m->team->size, (uint64_t)m->index, &len) : 0;
    if (!r.delta) r.delta = 1; /* step 0: report an empty block that still reads as one */
    uint64_t b, e;
    rt_omp_block_bounds(&r, start, len, &b, &e);
    rt_omp_store(begin_at, b, bits);
    rt_omp_store(end_at, e, bits);
}

/* _vcomp_for_static_init(first, last, step, chunk, &loops, &begin, &end, &next, &lastchunk):
   schedule(static, chunk). The member runs *loops chunks: the first from *begin to *end, each
   following one *next further on. *lastchunk is where the loop's final chunk starts. The
   direction comes from first and last, as MSVC passes the step's size. */
static void rt_omp_static_chunks(int64_t first, int64_t last, int64_t step, int64_t chunk, uint64_t loops_at, uint64_t begin_at,
                                 uint64_t end_at, uint64_t next_at, uint64_t lastchunk_at, int bits) {
    RtOmpMember *m = rt_omp_me();
    RtOmpRange r = rt_omp_range((uint64_t)first, (uint64_t)last, step, first <= last, bits);
    uint64_t n = (uint64_t)m->team->size, t = (uint64_t)m->index;
    uint64_t size = chunk < 1 ? 1 : (uint64_t)chunk;
    uint64_t chunks = r.count ? (r.count - 1) / size + 1 : 0;
    uint64_t mine = chunks > t ? (chunks - t - 1) / n + 1 : 0;
    if (!r.delta) r.delta = 1;
    uint64_t start = t * size;
    uint64_t b = rt_omp_value(&r, start), e = (b + (size - 1) * (uint64_t)r.delta) & r.mask;
    if (bits == 32) rt_omp_store(loops_at, mine & 0xFFFFFFFFu, 32); else rt_omp_store(loops_at, mine, 64);
    rt_omp_store(begin_at, b, bits);
    rt_omp_store(end_at, e, bits);
    rt_omp_store(next_at, (n * size * (uint64_t)r.delta) & r.mask, bits);
    rt_omp_store(lastchunk_at, rt_omp_value(&r, chunks ? (chunks - 1) * size : 0), bits);
}

/* _vcomp_for_dynamic_init(flags, first, last, step, chunk): the schedule kind is in the low
   bits of flags. schedule(static) through this interface is the member's block, handed out by
   the first _vcomp_for_dynamic_next. Kinds other than static and guided share out like
   schedule(dynamic). */
static void rt_omp_dynamic_init(uint32_t flags, uint64_t first, uint64_t last, int64_t step, uint64_t chunk, int bits) {
    RtOmpMember *m = rt_omp_me();
    RtOmpTeam *t = m->team;
    RtOmpRange r = rt_omp_range(first, last, step, (flags & RT_OMP_COUNTS_UP) != 0, bits);
    uint32_t kind = flags & ~RT_OMP_COUNTS_UP;
    m->current = NULL;
    m->static_pending = false;
    if (kind == RT_OMP_KIND_STATIC) {
        uint64_t len = 0, start = r.count ? rt_omp_block(r.count, (uint64_t)t->size, (uint64_t)m->index, &len) : 0;
        if (len) {
            rt_omp_block_bounds(&r, start, len, &m->static_begin, &m->static_end);
            m->static_pending = true;
        }
        return;
    }
    uint32_t ordinal = ++m->loops_seen;
    pthread_mutex_lock(&t->lock);
    RtOmpShared *s = t->shared;
    while (s && s->ordinal != ordinal) s = s->next;
    if (!s) {
        s = (RtOmpShared*)calloc(1, sizeof(RtOmpShared));
        if (!s) rt_trap("out of memory for an OpenMP loop");
        s->ordinal = ordinal;
        s->kind = kind == RT_OMP_KIND_GUIDED ? RT_OMP_KIND_GUIDED : RT_OMP_KIND_DYNAMIC;
        s->range = r;
        s->min_chunk = chunk & r.mask ? chunk & r.mask : 1;
        s->next = t->shared;
        t->shared = s;
    }
    pthread_mutex_unlock(&t->lock);
    m->current = s;
}

/* Takes the next chunk of the member's loop: returns 1 with its bounds stored, or 0 when the
   loop has no iterations left, after which the member leaves it. */
static int rt_omp_dynamic_next(uint64_t begin_at, uint64_t end_at, int bits) {
    RtOmpMember *m = rt_omp_me();
    if (m->static_pending) {
        m->static_pending = false;
        rt_omp_store(begin_at, m->static_begin, bits);
        rt_omp_store(end_at, m->static_end, bits);
        return 1;
    }
    RtOmpShared *s = m->current;
    if (!s) return 0;
    uint64_t total = s->range.count, start, len;
    if (s->kind == RT_OMP_KIND_DYNAMIC) {
        start = __atomic_fetch_add(&s->claimed, s->min_chunk, __ATOMIC_RELAXED);
        len = start < total ? (total - start < s->min_chunk ? total - start : s->min_chunk) : 0;
    } else {
        /* guided: half of each member's share of what is left, at least the requested chunk */
        uint64_t n2 = 2u * (uint64_t)m->team->size;
        start = __atomic_load_n(&s->claimed, __ATOMIC_RELAXED);
        do {
            if (start >= total) { len = 0; break; }
            uint64_t left = total - start;
            len = (left + n2 - 1) / n2;
            if (len < s->min_chunk) len = s->min_chunk;
            if (len > left) len = left;
        } while (!__atomic_compare_exchange_n(&s->claimed, &start, start + len, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED));
    }
    if (len == 0) {
        /* The last member to find the loop empty unlinks and frees it. */
        RtOmpTeam *t = m->team;
        m->current = NULL;
        pthread_mutex_lock(&t->lock);
        if (++s->drained == t->size) {
            for (RtOmpShared **p = &t->shared; *p; p = &(*p)->next) if (*p == s) { *p = s->next; break; }
            free(s);
        }
        pthread_mutex_unlock(&t->lock);
        return 0;
    }
    uint64_t b, e;
    rt_omp_block_bounds(&s->range, start, len, &b, &e);
    rt_omp_store(begin_at, b, bits);
    rt_omp_store(end_at, e, bits);
    return 1;
}

/* --- reductions and atomics --- */
/* _vcomp_reduction_r8(flags, &shared, value): combines a member's partial result into the
   shared variable. The operator is in bits 8-11 of flags: 0 and 1 add (OpenMP combines `-`
   partial results by adding them), 2 multiplies, 6 is `&&` and 7 is `||`. C has no bitwise
   operators on doubles, so the remaining codes can't come from a valid program. */
static void rt_omp_reduce_r8(uint32_t flags, uint64_t dest, double val) {
    uint32_t op = (flags >> 8) & 0xFu;
    if (op == 3 || op == 4 || op == 5 || op > 7) rt_trap("_vcomp_reduction_r8: operator code not valid for a double");
    uint64_t *slot = (uint64_t*)(uintptr_t)dest;
    uint64_t seen = __atomic_load_n(slot, __ATOMIC_RELAXED), want;
    do {
        double cur, out;
        memcpy(&cur, &seen, 8);
        if (op == 2) out = cur * val;
        else if (op == 6) out = (cur != 0.0 && val != 0.0) ? 1.0 : 0.0;
        else if (op == 7) out = (cur != 0.0 || val != 0.0) ? 1.0 : 0.0;
        else out = cur + val;
        memcpy(&want, &out, 8);
    } while (!__atomic_compare_exchange_n(slot, &seen, want, true, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED));
}

/* --- critical sections and locks: the guest slot holds a pointer to one of these --- */
typedef struct { pthread_mutex_t mutex; } RtOmpMutex;
static RtOmpMutex *rt_omp_mutex_new(int type) {
    RtOmpMutex *l = (RtOmpMutex*)malloc(sizeof(RtOmpMutex));
    if (!l) rt_trap("out of memory for an OpenMP lock");
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, type);
    pthread_mutex_init(&l->mutex, &a);
    pthread_mutexattr_destroy(&a);
    return l;
}
/* _vcomp_enter_critsect(&slot): a named or unnamed `critical` has one static pointer, NULL
   until some thread enters. Concurrent first entries race to install their lock and the loser
   frees its own. Critical sections may be re-entered by their owner, as CRITICAL_SECTION can. */
static void rt_omp_critical_enter(uint64_t slot_at) {
    if (!slot_at) return;
    uint64_t *slot = (uint64_t*)(uintptr_t)slot_at;
    uint64_t have = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
    if (!have) {
        RtOmpMutex *mine = rt_omp_mutex_new(PTHREAD_MUTEX_RECURSIVE);
        uint64_t mine_v = (uint64_t)(uintptr_t)mine;
        if (__atomic_compare_exchange_n(slot, &have, mine_v, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) have = mine_v;
        else { pthread_mutex_destroy(&mine->mutex); free(mine); }
    }
    pthread_mutex_lock(&((RtOmpMutex*)(uintptr_t)have)->mutex);
}
static void rt_omp_critical_leave(uint64_t lock) {
    if (lock) pthread_mutex_unlock(&((RtOmpMutex*)(uintptr_t)lock)->mutex);
}
/* omp_lock_t is not nestable: setting it again on the owning thread is a program error, which
   an error-checking mutex reports. */
static RtOmpMutex *rt_omp_lock_of(uint64_t slot_at) { return slot_at ? (RtOmpMutex*)(uintptr_t)rd64(slot_at) : NULL; }
static void rt_omp_lock_set(uint64_t slot_at) {
    RtOmpMutex *l = rt_omp_lock_of(slot_at);
    if (l && pthread_mutex_lock(&l->mutex) == EDEADLK) rt_trap("omp_set_lock called by the thread that holds the lock");
}
static void rt_omp_lock_unset(uint64_t slot_at) {
    RtOmpMutex *l = rt_omp_lock_of(slot_at);
    if (l) pthread_mutex_unlock(&l->mutex);
}
static void rt_omp_lock_destroy(uint64_t slot_at) {
    RtOmpMutex *l = rt_omp_lock_of(slot_at);
    if (!l) return;
    pthread_mutex_destroy(&l->mutex);
    free(l);
    wr64(slot_at, 0);
}

#define RT_OMP_ARG(i) rt_omp_arg(c, (i))
#ifdef RT_ARCH_ARM64
/* The first floating-point argument: d0 on ARM64, the third argument's xmm2 on x64. */
#define RT_OMP_DBL_ARG3 (rt_a64_v[0].f64[0])
#else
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
            "int n = (int)(int32_t)(uint32_t)RT_OMP_ARG(0); if (n >= 1) rt_omp_me()->clause_threads = n;"
        }
        "rt_api_vcomp_for_static_simple_init" => {
            "rt_omp_static_block((uint32_t)RT_OMP_ARG(0), (uint32_t)RT_OMP_ARG(1), (int32_t)(uint32_t)RT_OMP_ARG(2), (uint32_t)RT_OMP_ARG(3) != 0, RT_OMP_ARG(4), RT_OMP_ARG(5), 32);"
        }
        "rt_api_vcomp_for_static_simple_init_i8" => {
            "rt_omp_static_block(RT_OMP_ARG(0), RT_OMP_ARG(1), (int64_t)RT_OMP_ARG(2), (uint32_t)RT_OMP_ARG(3) != 0, RT_OMP_ARG(4), RT_OMP_ARG(5), 64);"
        }
        "rt_api_vcomp_for_static_init" => {
            "rt_omp_static_chunks((int32_t)(uint32_t)RT_OMP_ARG(0), (int32_t)(uint32_t)RT_OMP_ARG(1), (int32_t)(uint32_t)RT_OMP_ARG(2), (int32_t)(uint32_t)RT_OMP_ARG(3), RT_OMP_ARG(4), RT_OMP_ARG(5), RT_OMP_ARG(6), RT_OMP_ARG(7), RT_OMP_ARG(8), 32);"
        }
        "rt_api_vcomp_for_static_init_i8" => {
            "rt_omp_static_chunks((int64_t)RT_OMP_ARG(0), (int64_t)RT_OMP_ARG(1), (int64_t)RT_OMP_ARG(2), (int64_t)RT_OMP_ARG(3), RT_OMP_ARG(4), RT_OMP_ARG(5), RT_OMP_ARG(6), RT_OMP_ARG(7), RT_OMP_ARG(8), 64);"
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
            "rt_omp_reduce_r8((uint32_t)RT_OMP_ARG(0), RT_OMP_ARG(1), RT_OMP_DBL_ARG3);"
        }
        "rt_api_vcomp_atomic_add_i4" => {
            "if (RT_OMP_ARG(0)) __atomic_fetch_add((int32_t*)(uintptr_t)RT_OMP_ARG(0), (int32_t)(uint32_t)RT_OMP_ARG(1), __ATOMIC_SEQ_CST);"
        }
        "rt_api_vcomp_atomic_add_i8" => {
            "if (RT_OMP_ARG(0)) __atomic_fetch_add((int64_t*)(uintptr_t)RT_OMP_ARG(0), (int64_t)RT_OMP_ARG(1), __ATOMIC_SEQ_CST);"
        }
        "rt_api_vcomp_enter_critsect" => "rt_omp_critical_enter(RT_OMP_ARG(0));",
        "rt_api_vcomp_leave_critsect" => "rt_omp_critical_leave(RT_OMP_ARG(0));",
        "rt_api_omp_get_thread_num" => "RT_OMP_RET((uint32_t)rt_omp_me()->index);",
        "rt_api_omp_get_num_threads" => "RT_OMP_RET((uint32_t)rt_omp_me()->team->size);",
        "rt_api_omp_get_max_threads" => "RT_OMP_RET((uint32_t)rt_omp_me()->nthreads);",
        "rt_api_omp_get_num_procs" => "rt_omp_me(); RT_OMP_RET((uint32_t)g_omp_procs);",
        "rt_api_omp_in_parallel" => "RT_OMP_RET(rt_omp_me()->active_levels > 0 ? 1u : 0u);",
        "rt_api_omp_set_nested" => "rt_omp_me(); g_omp_nested = (uint32_t)RT_OMP_ARG(0) != 0;",
        "rt_api_omp_set_num_threads" => {
            "int n = (int)(int32_t)(uint32_t)RT_OMP_ARG(0); if (n >= 1) rt_omp_me()->nthreads = n;"
        }
        "rt_api_omp_init_lock" => {
            "if (RT_OMP_ARG(0)) wr64(RT_OMP_ARG(0), (uint64_t)(uintptr_t)rt_omp_mutex_new(PTHREAD_MUTEX_ERRORCHECK));"
        }
        "rt_api_omp_destroy_lock" => "rt_omp_lock_destroy(RT_OMP_ARG(0));",
        "rt_api_omp_set_lock" => "rt_omp_lock_set(RT_OMP_ARG(0));",
        "rt_api_omp_unset_lock" => "rt_omp_lock_unset(RT_OMP_ARG(0));",
        _ => return None,
    };
    Some(body)
}
