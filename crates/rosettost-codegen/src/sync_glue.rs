//! Kernel objects (events, mutexes, semaphores, waitable timers and the process objects the
//! process glue adds), the handle table they share, WaitForSingleObject / WaitForMultipleObjects
//! over every waitable handle, APCs, condition variables, InitOnce, WaitOnAddress and the
//! thread pool work items.

/// Kernel object table and waits. Emitted before the threading glue, which calls
/// `rt_ko_thread_exited` when a thread ends.
pub const GLUE_KOBJ_C: &str = r#"
#include <poll.h>
#include <sched.h>

/* Monotonic deadlines: UINT64_MAX means wait forever. */
static uint64_t rt_deadline_after_ms(uint32_t ms) {
    if (ms == 0xFFFFFFFFu) return UINT64_MAX;
    return rt_monotonic_ns() + (uint64_t)ms * 1000000ULL;
}

/* Wait on cv until woken or the monotonic deadline passes. Spurious wakeups are possible, so
   callers re-check their condition. */
static void rt_cond_wait_until(pthread_cond_t *cv, pthread_mutex_t *mu, uint64_t deadline) {
    if (deadline == UINT64_MAX) { pthread_cond_wait(cv, mu); return; }
    uint64_t now = rt_monotonic_ns();
    if (now >= deadline) return;
    uint64_t rel = deadline - now;
#ifdef __APPLE__
    struct timespec ts = { (time_t)(rel / 1000000000ULL), (long)(rel % 1000000000ULL) };
    pthread_cond_timedwait_relative_np(cv, mu, &ts);
#else
    struct timespec ts;
#if defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 30))
    clock_gettime(CLOCK_MONOTONIC, &ts);
#else
    clock_gettime(CLOCK_REALTIME, &ts);
#endif
    uint64_t ns = (uint64_t)ts.tv_nsec + rel % 1000000000ULL;
    ts.tv_sec += (time_t)(rel / 1000000000ULL + ns / 1000000000ULL);
    ts.tv_nsec = (long)(ns % 1000000000ULL);
#if defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 30))
    pthread_cond_clockwait(cv, mu, CLOCK_MONOTONIC, &ts);
#else
    pthread_cond_timedwait(cv, mu, &ts);
#endif
#endif
}

/* Run a guest function with up to four integer arguments as a nested call on the caller's guest
   stack (below the caller's frame, like a real call), and return its integer result. */
static uint64_t rt_guest_call4(CpuState *c, uint64_t fn, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3) {
#if defined(RT_ARCH_X86)
    /* x86: 32-bit stack arguments; arena pointers the lowering passes become guest addresses. */
    (void)c;
    uint32_t args[4] = { rt_x86_to_guest(a0), rt_x86_to_guest(a1), rt_x86_to_guest(a2), rt_x86_to_guest(a3) };
    return rt_x86_guest_call(rt_x86_to_guest(fn), 4, args);
#else
    CpuState cb = *c;
#ifdef RT_ARCH_ARM64
    cb.sp = (c->sp - 0x100ULL) & ~0xFULL;
    cb.x[0] = a0; cb.x[1] = a1; cb.x[2] = a2; cb.x[3] = a3;
    rt_call_indirect(&cb, fn, 0ULL);
    return cb.x[0];
#else
    cb.rsp = ((c->rsp - 0x100ULL) & ~0xFULL) - 0x20ULL;
    cb.rcx = a0; cb.rdx = a1; cb.r8 = a2; cb.r9 = a3;
    rt_call_indirect(&cb, fn, 0ULL);
    return cb.rax;
#endif
#endif
}

#define RT_HANDLE_KOBJ_OFFSET 0x400000ULL
#define RT_MAX_KHANDLES 8192
/* Handles are multiples of 4 and the kernel ignores their two low bits, as on Windows: an
   OVERLAPPED's hEvent uses bit 0 to ask for no completion port packet. */
#define RT_KH_IN_RANGE(h) ((h) >= RT_HANDLE_KOBJ_OFFSET && (h) < RT_HANDLE_KOBJ_OFFSET + 4ULL * RT_MAX_KHANDLES)
#define RT_KH_SLOT(h) ((size_t)(((h) - RT_HANDLE_KOBJ_OFFSET) >> 2))
#define RT_MAX_KOBJS 4096
#define RT_PSEUDO_PROCESS (~0ULL)
#define RT_PSEUDO_THREAD ((uint64_t)-2LL)
enum { RT_KO_FREE = 0, RT_KO_EVENT, RT_KO_MUTEX, RT_KO_SEMAPHORE, RT_KO_TIMER, RT_KO_PROCESS,
       RT_KO_THREAD_REF, RT_KO_TOKEN, RT_KO_OTHER, RT_KO_IOCP, RT_KO_JOB };

typedef struct {
    uint8_t type;
    bool manual_reset;
    bool signaled;
    bool abandoned;        /* mutex whose owner thread ended without releasing it */
    uint32_t refs;         /* handles plus internal references */
    uint32_t owner_tid;    /* mutex owner, 0 when free */
    uint32_t recursion;
    int32_t count, max_count;
    uint32_t pulse_gen;    /* PulseEvent releases the threads waiting at that moment */
    uint32_t pulse_tokens; /* auto-reset pulse: one waiter */
    /* waitable timer */
    bool timer_armed;
    uint64_t due_ns;
    uint32_t period_ms;
    uint64_t apc_fn, apc_arg;
    uint32_t apc_tid;
    /* process and thread references */
    int pid;
    bool foreign;          /* a process that is not our child: poll whether it still runs */
    uint32_t tid;
    uint32_t exit_code;
    void *ext;             /* type-specific data */
    void (*ext_free)(void *);
    char *name;
} RtKObj;

static RtKObj g_kobjs[RT_MAX_KOBJS];
static int32_t g_khandle_obj[RT_MAX_KHANDLES]; /* object index + 1, 0 when free */
static uint8_t g_khandle_flags[RT_MAX_KHANDLES];
static uint32_t g_khandle_access[RT_MAX_KHANDLES]; /* granted rights; handles start with all of them */
/* What a handle to a shared object stands for: a child's process and primary thread handles
   name the same process object, but only the thread handle can be resumed. */
#define RT_KH_KIND_PRIMARY_THREAD 1u
static uint8_t g_khandle_kind[RT_MAX_KHANDLES];
static pthread_mutex_t g_ko_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_ko_cv = PTHREAD_COND_INITIALIZER;
static uint32_t g_ko_armed_timers = 0;

static bool rt_ko_close(uint64_t h);
#ifdef RT_HAVE_THREADS
static int rt_thread_handle_state(uint64_t h, uint32_t *code, uint32_t *tid);
static int rt_thread_handle_index(uint64_t h);
static bool rt_thread_handle_addref(uint64_t h);
static uint64_t rt_thread_current_handle(void);
#endif

static void rt_ko_broadcast_locked(void) { pthread_cond_broadcast(&g_ko_cv); }
static void rt_ko_broadcast(void) {
    pthread_mutex_lock(&g_ko_mu);
    rt_ko_broadcast_locked();
    pthread_mutex_unlock(&g_ko_mu);
}

static RtKObj *rt_ko_get_locked(uint64_t h) {
    if (!RT_KH_IN_RANGE(h)) return NULL;
    int32_t o = g_khandle_obj[RT_KH_SLOT(h)];
    return o > 0 ? &g_kobjs[o - 1] : NULL;
}

static uint64_t rt_ko_add_handle_locked(RtKObj *o) {
    for (size_t i = 0; i < RT_MAX_KHANDLES; i++) {
        if (g_khandle_obj[i] == 0) {
            g_khandle_obj[i] = (int32_t)(o - g_kobjs) + 1;
            g_khandle_flags[i] = 0;
            g_khandle_kind[i] = 0;
            g_khandle_access[i] = 0x1FFFFFu;
            o->refs++;
            return RT_HANDLE_KOBJ_OFFSET + 4ULL * i;
        }
    }
    g_last_error = 4; /* ERROR_TOO_MANY_OPEN_FILES */
    return 0;
}

/* The rights a handle was opened with (pseudo handles and non-object handles have all). */
static uint32_t rt_ko_handle_access(uint64_t h) {
    if (!RT_KH_IN_RANGE(h)) return 0x1FFFFFu;
    pthread_mutex_lock(&g_ko_mu);
    uint32_t a = g_khandle_obj[RT_KH_SLOT(h)] ? g_khandle_access[RT_KH_SLOT(h)] : 0x1FFFFFu;
    pthread_mutex_unlock(&g_ko_mu);
    return a;
}

static void rt_ko_unref_locked(RtKObj *o) {
    if (o->refs > 0) o->refs--;
    if (o->refs > 0) return;
    if (o->type == RT_KO_TIMER && o->timer_armed && g_ko_armed_timers > 0) g_ko_armed_timers--;
    if (o->ext_free && o->ext) o->ext_free(o->ext);
    free(o->name);
    memset(o, 0, sizeof(*o));
}

/* Object names live in one namespace for every type. "Local\" is the default namespace;
   "Global\" names stay distinct. shortcut: names are visible inside this process only, since
   there is no cross-process object manager; back them with shared memory if apps need that. */
static const char *rt_ko_strip_ns(const char *name) {
    if (name && strncmp(name, "Local\\", 6) == 0) return name + 6;
    return name;
}

/* A new object with one handle, or (for a name already in use) a new handle to the existing
   object: *existed is set and ERROR_ALREADY_EXISTS reported, or ERROR_INVALID_HANDLE when the
   existing object has another type. Returns the handle and stores the object in *out. */
static uint64_t rt_ko_create_locked(uint8_t type, const char *name, RtKObj **out, bool *existed) {
    if (existed) *existed = false;
    name = rt_ko_strip_ns(name);
    if (name && *name) {
        for (size_t i = 0; i < RT_MAX_KOBJS; i++) {
            if (g_kobjs[i].type != RT_KO_FREE && g_kobjs[i].name && strcmp(g_kobjs[i].name, name) == 0) {
                if (g_kobjs[i].type != type) { g_last_error = 6; return 0; }
                uint64_t h = rt_ko_add_handle_locked(&g_kobjs[i]);
                if (!h) return 0;
                if (existed) *existed = true;
                if (out) *out = &g_kobjs[i];
                g_last_error = 183; /* ERROR_ALREADY_EXISTS */
                return h;
            }
        }
    }
    for (size_t i = 0; i < RT_MAX_KOBJS; i++) {
        if (g_kobjs[i].type == RT_KO_FREE) {
            RtKObj *o = &g_kobjs[i];
            memset(o, 0, sizeof(*o));
            o->type = type;
            if (name && *name) o->name = strdup(name);
            uint64_t h = rt_ko_add_handle_locked(o);
            if (!h) { free(o->name); memset(o, 0, sizeof(*o)); return 0; }
            if (out) *out = o;
            g_last_error = 0;
            return h;
        }
    }
    g_last_error = 8; /* ERROR_NOT_ENOUGH_MEMORY */
    return 0;
}

static uint64_t rt_ko_create(uint8_t type, const char *name, RtKObj **out, bool *existed) {
#if defined(RT_HANDLE_FD_OFFSET)
    rt_register_typed_closer(rt_ko_close);
#endif
    pthread_mutex_lock(&g_ko_mu);
    uint64_t h = rt_ko_create_locked(type, name, out, existed);
    pthread_mutex_unlock(&g_ko_mu);
    return h;
}

/* OpenEvent / OpenMutex / OpenSemaphore / OpenWaitableTimer. */
static uint64_t rt_ko_open(uint8_t type, const char *name) {
    if (!name) { g_last_error = 87; return 0; }
    name = rt_ko_strip_ns(name);
    uint64_t h = 0;
    pthread_mutex_lock(&g_ko_mu);
    g_last_error = 2; /* ERROR_FILE_NOT_FOUND */
    for (size_t i = 0; i < RT_MAX_KOBJS; i++) {
        if (g_kobjs[i].type != RT_KO_FREE && g_kobjs[i].name && strcmp(g_kobjs[i].name, name) == 0) {
            if (g_kobjs[i].type != type) { g_last_error = 6; break; }
            h = rt_ko_add_handle_locked(&g_kobjs[i]);
            if (h) g_last_error = 0;
            break;
        }
    }
    pthread_mutex_unlock(&g_ko_mu);
    return h;
}

/* Called (with g_ko_mu held) when the last handle to a job object closes; set by the process
   glue, which applies JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE. Returns true when this process is a
   member of the job and has to end too. */
static bool (*g_rt_job_closed_hook)(RtKObj *o) = NULL;
/* SuspendThread / ResumeThread on the primary thread handle of a child process (which names the
   process object); set by the process glue. Returns -2 for other handles. */
static int64_t (*g_rt_proc_thread_hook)(uint64_t h, bool suspend) = NULL;

static bool rt_ko_close(uint64_t h) {
    if (!RT_KH_IN_RANGE(h)) return false;
    pthread_mutex_lock(&g_ko_mu);
    size_t i = RT_KH_SLOT(h);
    int32_t o = g_khandle_obj[i];
    if (o <= 0) { pthread_mutex_unlock(&g_ko_mu); return false; }
    g_khandle_obj[i] = 0;
    bool end_self = false;
    if (g_kobjs[o - 1].type == RT_KO_JOB && g_rt_job_closed_hook) {
        bool more = false;
        for (size_t k = 0; k < RT_MAX_KHANDLES && !more; k++) more = g_khandle_obj[k] == o;
        if (!more) end_self = g_rt_job_closed_hook(&g_kobjs[o - 1]);
    }
    rt_ko_unref_locked(&g_kobjs[o - 1]);
    if (end_self) { pthread_mutex_unlock(&g_ko_mu); rt_run_exit_hook(); _exit(0); } /* a kill-on-close job ends its members, this process too */
    pthread_mutex_unlock(&g_ko_mu);
    return true;
}

/* Convert a UTF-16 object name for the A-variant helpers. */
static const char *rt_ko_name_w(const uint16_t *wname, char *buf, size_t cap, bool *ok) {
    *ok = true;
    if (!wname) return NULL;
    if (!rt_utf16_to_utf8(wname, buf, cap)) { *ok = false; g_last_error = 206; return NULL; }
    return buf;
}

#if defined(RT_HANDLE_FD_OFFSET)
static void rt_iocp_post_for_fd(int fd, const uint8_t *ov, uint64_t status, uint64_t bytes);
/* An OVERLAPPED that completed synchronously signals its event (hEvent at offset 24; its low bit
   asks for no completion port packet) and, on success, queues a packet when the descriptor is
   associated with a port and FILE_SKIP_COMPLETION_PORT_ON_SUCCESS is not set, as on Windows.
   A synchronous failure queues nothing. */
static void rt_ko_ov_complete(int fd, void *ov) {
    uint64_t ev = 0, status = 0, bytes = 0;
    memcpy(&ev, (uint8_t*)ov + 24, 8);
    memcpy(&status, ov, 8);
    memcpy(&bytes, (uint8_t*)ov + 8, 8);
    bool no_port = (ev & 1ULL) != 0;
    ev &= ~1ULL;
    if (ev) {
        pthread_mutex_lock(&g_ko_mu);
        RtKObj *o = rt_ko_get_locked(ev);
        if (o && o->type == RT_KO_EVENT) { o->signaled = true; rt_ko_broadcast_locked(); }
        pthread_mutex_unlock(&g_ko_mu);
    }
    if (!no_port && status == 0 && fd >= 0 && fd < 4096 && !(g_fd_iocp_modes[fd] & 1u)) rt_iocp_post_for_fd(fd, (const uint8_t*)ov, 0, bytes);
}
static void rt_iocp_retain(uint64_t port);
static void rt_iocp_release(uint64_t port);
__attribute__((constructor)) static void rt_kobj_glue_init(void) {
    g_rt_ov_complete_hook = rt_ko_ov_complete;
    g_rt_iocp_retain_hook = rt_iocp_retain;
    g_rt_iocp_release_hook = rt_iocp_release;
}
#endif

/* --- APC queue --- */
typedef struct { bool used; uint32_t tid; uint64_t fn; uint64_t a[3]; } RtApc;
#define RT_MAX_APCS 256
static RtApc g_apcs[RT_MAX_APCS];

static bool rt_apc_queue_locked(uint32_t tid, uint64_t fn, uint64_t a0, uint64_t a1, uint64_t a2) {
    for (size_t i = 0; i < RT_MAX_APCS; i++) {
        if (!g_apcs[i].used) {
            g_apcs[i].used = true; g_apcs[i].tid = tid; g_apcs[i].fn = fn;
            g_apcs[i].a[0] = a0; g_apcs[i].a[1] = a1; g_apcs[i].a[2] = a2;
            rt_ko_broadcast_locked();
            return true;
        }
    }
    g_last_error = 8;
    return false;
}

static bool rt_apc_pending_locked(uint32_t tid) {
    for (size_t i = 0; i < RT_MAX_APCS; i++) if (g_apcs[i].used && g_apcs[i].tid == tid) return true;
    return false;
}

/* Run (outside the lock) every APC queued for the calling thread, oldest first. */
static void rt_apc_run_all(CpuState *c) {
    uint32_t tid = (uint32_t)rt_thread_id();
    for (;;) {
        RtApc apc; apc.used = false;
        pthread_mutex_lock(&g_ko_mu);
        for (size_t i = 0; i < RT_MAX_APCS; i++) {
            if (g_apcs[i].used && g_apcs[i].tid == tid) { apc = g_apcs[i]; g_apcs[i].used = false; break; }
        }
        pthread_mutex_unlock(&g_ko_mu);
        if (!apc.used) return;
        rt_guest_call4(c, apc.fn, apc.a[0], apc.a[1], apc.a[2], 0);
    }
}

/* Fire due waitable timers: signal them, queue their completion routines, re-arm periodic ones. */
static void rt_ko_update_timers_locked(uint64_t now) {
    if (g_ko_armed_timers == 0) return;
    for (size_t i = 0; i < RT_MAX_KOBJS; i++) {
        RtKObj *o = &g_kobjs[i];
        if (o->type != RT_KO_TIMER || !o->timer_armed || o->due_ns > now) continue;
        o->signaled = true;
        if (o->apc_fn) {
            uint64_t ft = 0;
            struct timeval tv; gettimeofday(&tv, NULL);
            ft = ((uint64_t)tv.tv_sec + 11644473600ULL) * 10000000ULL + (uint64_t)tv.tv_usec * 10ULL;
            rt_apc_queue_locked(o->apc_tid, o->apc_fn, o->apc_arg, ft & 0xFFFFFFFFULL, ft >> 32);
        }
        if (o->period_ms) {
            uint64_t step = (uint64_t)o->period_ms * 1000000ULL;
            while (o->due_ns <= now) o->due_ns += step;
        } else {
            o->timer_armed = false;
            if (g_ko_armed_timers > 0) g_ko_armed_timers--;
        }
        rt_ko_broadcast_locked();
    }
}

/* Thread ended: mutexes it owned become abandoned, and waiters on it wake. */
static void rt_ko_thread_exited(uint32_t tid) {
    pthread_mutex_lock(&g_ko_mu);
    for (size_t i = 0; i < RT_MAX_KOBJS; i++) {
        RtKObj *o = &g_kobjs[i];
        if (o->type == RT_KO_MUTEX && o->owner_tid == tid) {
            o->owner_tid = 0; o->recursion = 0; o->abandoned = true;
        }
    }
    for (size_t i = 0; i < RT_MAX_APCS; i++) if (g_apcs[i].used && g_apcs[i].tid == tid) g_apcs[i].used = false;
    rt_ko_broadcast_locked();
    pthread_mutex_unlock(&g_ko_mu);
}

/* --- Waits --- */
enum { RT_W_OBJ, RT_W_THREAD, RT_W_FD, RT_W_NEVER };
typedef struct { int kind; RtKObj *obj; uint64_t h; int fd; uint32_t pulse_seen; } RtWaitItem;

/* Whether item i is signaled now; for a mutex, whether this thread may take it. */
static bool rt_wait_item_ready_locked(RtWaitItem *it, uint32_t me) {
    switch (it->kind) {
    case RT_W_OBJ: {
        RtKObj *o = it->obj;
        switch (o->type) {
        case RT_KO_EVENT:
            if (o->signaled) return true;
            return o->pulse_gen != it->pulse_seen && (o->manual_reset || o->pulse_tokens > 0);
        case RT_KO_MUTEX: return o->owner_tid == 0 || o->owner_tid == me;
        case RT_KO_SEMAPHORE: return o->count > 0;
        case RT_KO_TIMER: return o->signaled;
        case RT_KO_PROCESS:
            if (!o->signaled && o->foreign && o->pid > 0 && kill(o->pid, 0) != 0 && errno == ESRCH) o->signaled = true;
            return o->signaled;
        default: return false;
        }
    }
#ifdef RT_HAVE_THREADS
    case RT_W_THREAD: return rt_thread_handle_state(it->h, NULL, NULL) == 1;
#endif
    case RT_W_FD: {
        struct pollfd p = { it->fd, POLLIN, 0 };
        return poll(&p, 1, 0) > 0;
    }
    default: return false;
    }
}

/* Take the signal: auto-reset events and timers clear, semaphores count down, mutexes are owned.
   Returns true when a mutex was abandoned. */
static bool rt_wait_item_acquire_locked(RtWaitItem *it, uint32_t me) {
    if (it->kind != RT_W_OBJ) return false;
    RtKObj *o = it->obj;
    switch (o->type) {
    case RT_KO_EVENT:
        if (o->signaled) { if (!o->manual_reset) o->signaled = false; }
        else if (!o->manual_reset && o->pulse_tokens > 0) o->pulse_tokens--;
        return false;
    case RT_KO_MUTEX: {
        bool ab = o->abandoned;
        o->abandoned = false;
        o->owner_tid = me;
        o->recursion++;
        return ab;
    }
    case RT_KO_SEMAPHORE: o->count--; return false;
    case RT_KO_TIMER: if (!o->manual_reset) o->signaled = false; return false;
    default: return false;
    }
}

/* Resolve a handle for waiting. Returns false (ERROR_INVALID_HANDLE) for handles that cannot be
   waited on. */
static bool rt_wait_resolve_locked(uint64_t h, RtWaitItem *it) {
    memset(it, 0, sizeof(*it));
    it->h = h;
    if (h == RT_PSEUDO_PROCESS || h == RT_PSEUDO_THREAD) { it->kind = RT_W_NEVER; return true; }
    RtKObj *o = rt_ko_get_locked(h);
    if (o) {
        if (o->type == RT_KO_TOKEN || o->type == RT_KO_OTHER) return false;
        it->kind = (o->type == RT_KO_THREAD_REF) ? RT_W_NEVER : RT_W_OBJ;
        it->obj = o;
        it->pulse_seen = o->pulse_gen;
        return true;
    }
#ifdef RT_HAVE_THREADS
    if (rt_thread_handle_index(h) >= 0) {
        if (rt_thread_handle_state(h, NULL, NULL) < 0) return false;
        it->kind = RT_W_THREAD;
        return true;
    }
#endif
#if defined(RT_HANDLE_FD_OFFSET)
    int fd = rt_handle_to_fd(h);
    if (fd >= 0) {
        struct stat st;
        if (fstat(fd, &st) != 0) return false;
        int fl = fcntl(fd, F_GETFL);
        bool reads = fl >= 0 && (fl & O_ACCMODE) != O_WRONLY;
        /* Pipes, sockets and terminals are signaled when input is waiting; other files always. */
        if (reads && (S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode) || S_ISCHR(st.st_mode))) {
            it->kind = RT_W_FD; it->fd = fd;
        } else {
            it->kind = RT_W_FD; it->fd = -1; /* always signaled */
        }
        return true;
    }
#endif
    return false;
}

#define RT_WAIT_FAILED 0xFFFFFFFFu
#define RT_WAIT_TIMEOUT 258u
#define RT_WAIT_IO_COMPLETION 0xC0u

/* Resolve the handles of a wait into `items`, or set the Win32 error and return false. */
static bool rt_ko_wait_items_locked(uint32_t n, const uint64_t *hs, bool wait_all, RtWaitItem *items) {
    if (n > 64 || (n > 0 && !hs)) { g_last_error = 87; return false; }
    for (uint32_t i = 0; i < n; i++) {
        if (!rt_wait_resolve_locked(hs[i], &items[i])) { g_last_error = 6; return false; }
        if (wait_all) {
            for (uint32_t j = 0; j < i; j++) {
                bool same = (items[j].obj && items[j].obj == items[i].obj) || items[j].h == items[i].h;
                if (same) { g_last_error = 87; return false; }
            }
        }
    }
    return true;
}

/* Whether a wait on these handles would be accepted, without waiting or taking any signal. */
static bool rt_ko_wait_valid(uint32_t n, const uint64_t *hs, bool wait_all) {
    RtWaitItem items[64];
    pthread_mutex_lock(&g_ko_mu);
    bool ok = rt_ko_wait_items_locked(n, hs, wait_all, items);
    pthread_mutex_unlock(&g_ko_mu);
    return ok;
}

/* WaitForMultipleObjectsEx over every waitable handle type. n == 0 is a plain (alertable) sleep. */
static uint32_t rt_ko_wait(CpuState *c, uint32_t n, const uint64_t *hs, bool wait_all, uint32_t ms, bool alertable) {
    uint64_t deadline = rt_deadline_after_ms(ms);
    uint32_t me = (uint32_t)rt_thread_id();
    RtWaitItem items[64];
    pthread_mutex_lock(&g_ko_mu);
    if (!rt_ko_wait_items_locked(n, hs, wait_all, items)) {
        pthread_mutex_unlock(&g_ko_mu);
        return RT_WAIT_FAILED;
    }
    for (;;) {
        uint64_t now = rt_monotonic_ns();
        rt_ko_update_timers_locked(now);
        if (alertable && rt_apc_pending_locked(me)) {
            pthread_mutex_unlock(&g_ko_mu);
            rt_apc_run_all(c);
            return RT_WAIT_IO_COMPLETION;
        }
        bool polled = false; /* fd handles and foreign processes need polling */
        if (wait_all && n > 0) {
            bool all = true;
            for (uint32_t i = 0; i < n; i++) {
                if (items[i].kind == RT_W_FD || (items[i].obj && items[i].obj->foreign)) polled = true;
                if (!(items[i].kind == RT_W_FD && items[i].fd < 0) && !rt_wait_item_ready_locked(&items[i], me)) all = false;
            }
            if (all) {
                uint32_t ret = 0;
                for (uint32_t i = 0; i < n; i++) {
                    if (rt_wait_item_acquire_locked(&items[i], me) && ret == 0) ret = 0x80u + i;
                }
                pthread_mutex_unlock(&g_ko_mu);
                return ret;
            }
        } else {
            for (uint32_t i = 0; i < n; i++) {
                if (items[i].kind == RT_W_FD || (items[i].obj && items[i].obj->foreign)) polled = true;
                bool ready = (items[i].kind == RT_W_FD && items[i].fd < 0) || rt_wait_item_ready_locked(&items[i], me);
                if (ready) {
                    bool abandoned = rt_wait_item_acquire_locked(&items[i], me);
                    pthread_mutex_unlock(&g_ko_mu);
                    return (abandoned ? 0x80u : 0u) + i;
                }
            }
        }
        if (now >= deadline) { pthread_mutex_unlock(&g_ko_mu); return RT_WAIT_TIMEOUT; }
        uint64_t wake = deadline;
        if (polled && wake > now + 10000000ULL) wake = now + 10000000ULL;
        if (g_ko_armed_timers > 0) {
            for (size_t i = 0; i < RT_MAX_KOBJS; i++) {
                RtKObj *o = &g_kobjs[i];
                if (o->type == RT_KO_TIMER && o->timer_armed && o->due_ns < wake) wake = o->due_ns;
            }
        }
        rt_cond_wait_until(&g_ko_cv, &g_ko_mu, wake);
    }
}

/* --- Events, mutexes, semaphores, timers --- */
/* Creators set a new object's state under the same lock that publishes its name, so another
   thread that opens the name never sees it half made. */
static void rt_ko_begin_create(void) {
#if defined(RT_HANDLE_FD_OFFSET)
    rt_register_typed_closer(rt_ko_close);
#endif
    pthread_mutex_lock(&g_ko_mu);
}

static uint64_t rt_win_create_event(const char *name, bool manual, bool initial) {
    RtKObj *o = NULL; bool existed = false;
    rt_ko_begin_create();
    uint64_t h = rt_ko_create_locked(RT_KO_EVENT, name, &o, &existed);
    if (h && !existed) { o->manual_reset = manual; o->signaled = initial; }
    pthread_mutex_unlock(&g_ko_mu);
    return h;
}

static uint64_t rt_win_event_op(uint64_t h, int op) {
    pthread_mutex_lock(&g_ko_mu);
    RtKObj *o = rt_ko_get_locked(h);
    if (!o || o->type != RT_KO_EVENT) { pthread_mutex_unlock(&g_ko_mu); g_last_error = 6; return 0; }
    if (op == 0) { o->signaled = true; rt_ko_broadcast_locked(); }      /* SetEvent */
    else if (op == 1) { o->signaled = false; }                          /* ResetEvent */
    else {                                                              /* PulseEvent */
        o->signaled = false; o->pulse_gen++; o->pulse_tokens = 1; rt_ko_broadcast_locked();
    }
    pthread_mutex_unlock(&g_ko_mu);
    return 1;
}

static uint64_t rt_win_create_mutex(const char *name, bool initial_owner) {
    RtKObj *o = NULL; bool existed = false;
    uint32_t me = (uint32_t)rt_thread_id();
    rt_ko_begin_create();
    uint64_t h = rt_ko_create_locked(RT_KO_MUTEX, name, &o, &existed);
    if (h && !existed && initial_owner) { o->owner_tid = me; o->recursion = 1; }
    pthread_mutex_unlock(&g_ko_mu);
    return h;
}

static uint64_t rt_win_release_mutex(uint64_t h) {
    pthread_mutex_lock(&g_ko_mu);
    RtKObj *o = rt_ko_get_locked(h);
    if (!o || o->type != RT_KO_MUTEX) { pthread_mutex_unlock(&g_ko_mu); g_last_error = 6; return 0; }
    if (o->owner_tid != (uint32_t)rt_thread_id() || o->recursion == 0) {
        pthread_mutex_unlock(&g_ko_mu); g_last_error = 288; return 0; /* ERROR_NOT_OWNER */
    }
    if (--o->recursion == 0) { o->owner_tid = 0; rt_ko_broadcast_locked(); }
    pthread_mutex_unlock(&g_ko_mu);
    return 1;
}

static uint64_t rt_win_create_semaphore(const char *name, int32_t initial, int32_t max) {
    if (max <= 0 || initial < 0 || initial > max) { g_last_error = 87; return 0; }
    RtKObj *o = NULL; bool existed = false;
    rt_ko_begin_create();
    uint64_t h = rt_ko_create_locked(RT_KO_SEMAPHORE, name, &o, &existed);
    if (h && !existed) { o->count = initial; o->max_count = max; }
    pthread_mutex_unlock(&g_ko_mu);
    return h;
}

static uint64_t rt_win_release_semaphore(uint64_t h, int32_t n, int32_t *prev) {
    pthread_mutex_lock(&g_ko_mu);
    RtKObj *o = rt_ko_get_locked(h);
    if (!o || o->type != RT_KO_SEMAPHORE) { pthread_mutex_unlock(&g_ko_mu); g_last_error = 6; return 0; }
    if (n <= 0) { pthread_mutex_unlock(&g_ko_mu); g_last_error = 87; return 0; }
    if ((int64_t)o->count + n > (int64_t)o->max_count) {
        pthread_mutex_unlock(&g_ko_mu); g_last_error = 298; return 0; /* ERROR_TOO_MANY_POSTS */
    }
    if (prev) *prev = o->count;
    o->count += n;
    rt_ko_broadcast_locked();
    pthread_mutex_unlock(&g_ko_mu);
    return 1;
}

static uint64_t rt_win_create_waitable_timer(const char *name, bool manual) {
    RtKObj *o = NULL; bool existed = false;
    rt_ko_begin_create();
    uint64_t h = rt_ko_create_locked(RT_KO_TIMER, name, &o, &existed);
    if (h && !existed) o->manual_reset = manual;
    pthread_mutex_unlock(&g_ko_mu);
    return h;
}

/* SetWaitableTimer: due < 0 is relative (100 ns units), due >= 0 an absolute UTC FILETIME. */
static uint64_t rt_win_set_waitable_timer(uint64_t h, const int64_t *due, int32_t period, uint64_t fn, uint64_t arg, bool resume) {
    if (!due || period < 0) { g_last_error = 87; return 0; }
    uint64_t now = rt_monotonic_ns();
    uint64_t due_ns;
    if (*due < 0) {
        due_ns = now + (uint64_t)(-*due) * 100ULL;
    } else {
        struct timeval tv; gettimeofday(&tv, NULL);
        int64_t now_ft = (int64_t)(((uint64_t)tv.tv_sec + 11644473600ULL) * 10000000ULL + (uint64_t)tv.tv_usec * 10ULL);
        due_ns = (*due > now_ft) ? now + (uint64_t)(*due - now_ft) * 100ULL : now;
    }
    pthread_mutex_lock(&g_ko_mu);
    RtKObj *o = rt_ko_get_locked(h);
    if (!o || o->type != RT_KO_TIMER) { pthread_mutex_unlock(&g_ko_mu); g_last_error = 6; return 0; }
    if (!o->timer_armed) g_ko_armed_timers++;
    o->timer_armed = true;
    o->signaled = false;
    o->due_ns = due_ns;
    o->period_ms = (uint32_t)period;
    o->apc_fn = fn; o->apc_arg = arg; o->apc_tid = (uint32_t)rt_thread_id();
    rt_ko_broadcast_locked();
    pthread_mutex_unlock(&g_ko_mu);
    /* Waking the Mac from sleep for a timer is not possible: Windows reports this the same way. */
    g_last_error = resume ? 50u : 0u; /* ERROR_NOT_SUPPORTED, with success */
    return 1;
}

static uint64_t rt_win_cancel_waitable_timer(uint64_t h) {
    pthread_mutex_lock(&g_ko_mu);
    RtKObj *o = rt_ko_get_locked(h);
    if (!o || o->type != RT_KO_TIMER) { pthread_mutex_unlock(&g_ko_mu); g_last_error = 6; return 0; }
    if (o->timer_armed && g_ko_armed_timers > 0) g_ko_armed_timers--;
    o->timer_armed = false;
    pthread_mutex_unlock(&g_ko_mu);
    return 1;
}

/* SignalObjectAndWait: signal an event, mutex or semaphore, then wait on another handle. */
static uint64_t rt_win_signal_and_wait(CpuState *c, uint64_t sig, uint64_t wait_h, uint32_t ms, bool alertable) {
    pthread_mutex_lock(&g_ko_mu);
    RtKObj *o = rt_ko_get_locked(sig);
    uint8_t ty = o ? o->type : 0;
    pthread_mutex_unlock(&g_ko_mu);
    uint64_t ok = 0;
    if (ty == RT_KO_EVENT) ok = rt_win_event_op(sig, 0);
    else if (ty == RT_KO_MUTEX) ok = rt_win_release_mutex(sig);
    else if (ty == RT_KO_SEMAPHORE) ok = rt_win_release_semaphore(sig, 1, NULL);
    else { g_last_error = 6; return RT_WAIT_FAILED; }
    if (!ok) return RT_WAIT_FAILED;
    return rt_ko_wait(c, 1, &wait_h, false, ms, alertable);
}

static uint64_t rt_win_sleep_ex(CpuState *c, uint32_t ms, bool alertable) {
    if (!alertable) { rt_win_sleep(ms); return 0; }
    uint32_t r = rt_ko_wait(c, 0, NULL, false, ms, true);
    return r == RT_WAIT_IO_COMPLETION ? RT_WAIT_IO_COMPLETION : 0;
}

/* The Windows thread ID a thread handle names, or 0. */
static uint32_t rt_handle_thread_id(uint64_t h) {
    if (h == RT_PSEUDO_THREAD) return (uint32_t)rt_thread_id();
    uint32_t tid = 0;
    pthread_mutex_lock(&g_ko_mu);
    RtKObj *o = rt_ko_get_locked(h);
    if (o && o->type == RT_KO_THREAD_REF) tid = o->tid;
    pthread_mutex_unlock(&g_ko_mu);
    if (tid) return tid;
#ifdef RT_HAVE_THREADS
    if (rt_thread_handle_state(h, NULL, &tid) >= 0) return tid;
#endif
    return 0;
}

static uint64_t rt_win_queue_user_apc(uint64_t fn, uint64_t thread, uint64_t data) {
    uint32_t tid = rt_handle_thread_id(thread);
    if (!fn || !tid) { g_last_error = 6; return 0; }
    pthread_mutex_lock(&g_ko_mu);
    bool ok = rt_apc_queue_locked(tid, fn, data, 0, 0);
    pthread_mutex_unlock(&g_ko_mu);
    return ok ? 1 : 0;
}

/* --- Handle duplication and flags --- */
static bool rt_is_self_process(uint64_t h) {
    if (h == RT_PSEUDO_PROCESS) return true;
    bool self = false;
    pthread_mutex_lock(&g_ko_mu);
    RtKObj *o = rt_ko_get_locked(h);
    if (o && o->type == RT_KO_PROCESS && o->pid == (int)getpid()) self = true;
    pthread_mutex_unlock(&g_ko_mu);
    return self;
}

/* A real handle to this process (what DuplicateHandle makes of GetCurrentProcess()). */
static uint64_t rt_ko_self_process_handle(void) {
    RtKObj *o = NULL;
    uint64_t h = rt_ko_create(RT_KO_PROCESS, NULL, &o, NULL);
    if (h) { pthread_mutex_lock(&g_ko_mu); o->pid = (int)getpid(); pthread_mutex_unlock(&g_ko_mu); }
    return h;
}

static uint64_t rt_win_duplicate_handle_any(uint64_t src_proc, uint64_t src, uint64_t dst_proc, uint64_t *dst, uint32_t options) {
    if (!rt_is_self_process(src_proc) || (dst && !rt_is_self_process(dst_proc))) {
        g_last_error = 50; return 0; /* ERROR_NOT_SUPPORTED: handles cannot cross processes */
    }
    uint64_t out = 0;
    bool close_src = (options & 1u) != 0; /* DUPLICATE_CLOSE_SOURCE */
    if (src == RT_PSEUDO_PROCESS) {
        out = rt_ko_self_process_handle();
    } else if (src == RT_PSEUDO_THREAD) {
#ifdef RT_HAVE_THREADS
        out = rt_thread_current_handle();
#endif
        if (!out) {
            RtKObj *o = NULL;
            out = rt_ko_create(RT_KO_THREAD_REF, NULL, &o, NULL);
            if (out) { pthread_mutex_lock(&g_ko_mu); o->tid = (uint32_t)rt_thread_id(); pthread_mutex_unlock(&g_ko_mu); }
        }
    } else {
        pthread_mutex_lock(&g_ko_mu);
        RtKObj *o = rt_ko_get_locked(src);
        if (o) out = rt_ko_add_handle_locked(o);
        if (out) { g_khandle_access[RT_KH_SLOT(out)] = g_khandle_access[RT_KH_SLOT(src)]; g_khandle_kind[RT_KH_SLOT(out)] = g_khandle_kind[RT_KH_SLOT(src)]; } /* same access and kind */
        pthread_mutex_unlock(&g_ko_mu);
        if (!o) {
#ifdef RT_HAVE_THREADS
            if (rt_thread_handle_addref(src)) out = src;
#endif
#if defined(RT_HANDLE_FD_OFFSET)
            if (!out && rt_handle_to_fd(src) >= 0) {
                if (close_src && dst) { *dst = src; return 1; } /* moving a descriptor keeps it */
                rt_win_duplicate_handle(src, &out);
            }
#endif
            if (!out) { g_last_error = 6; return 0; }
        }
    }
    if (!out) return 0;
    if (close_src) rt_win_close_handle(src);
    if (dst) *dst = out; else rt_win_close_handle(out);
    return 1;
}

/* HANDLE_FLAG_INHERIT (1) and HANDLE_FLAG_PROTECT_FROM_CLOSE (2). For a descriptor handle the
   inherit flag is the descriptor's close-on-exec flag, which decides what a child started with
   bInheritHandles gets; the other handles record it. */
static uint8_t g_fd_handle_flags[4096];
static uint64_t rt_win_handle_info(uint64_t h, bool set, uint32_t mask, uint32_t flags, uint32_t *out) {
    uint8_t *slot = NULL;
    pthread_mutex_lock(&g_ko_mu);
    if (rt_ko_get_locked(h)) slot = &g_khandle_flags[RT_KH_SLOT(h)];
#if defined(RT_HANDLE_FD_OFFSET)
    if (!slot) { int fd = rt_handle_to_fd(h); if (fd >= 0 && fd < 4096) slot = &g_fd_handle_flags[fd]; }
#endif
#if defined(RT_HANDLE_MAP_OFFSET)
    if (!slot && h >= RT_HANDLE_MAP_OFFSET && h < RT_HANDLE_MAP_OFFSET + RT_MAX_FILE_MAPS && g_file_maps[h - RT_HANDLE_MAP_OFFSET].in_use)
        slot = &g_map_handle_flags[h - RT_HANDLE_MAP_OFFSET];
#endif
#ifdef RT_HAVE_THREADS
    static uint8_t thread_flags[1024];
    int ti = rt_thread_handle_index(h);
    if (!slot && ti >= 0 && ti < 1024) slot = &thread_flags[ti];
#endif
    if (!slot) { pthread_mutex_unlock(&g_ko_mu); g_last_error = 6; return 0; }
    if (set) *slot = (uint8_t)((*slot & ~mask) | (flags & mask & 3u));
    else if (out) *out = *slot;
#if defined(RT_HANDLE_FD_OFFSET)
    int hfd = rt_handle_to_fd(h);
    if (hfd >= 0 && slot == &g_fd_handle_flags[hfd]) {
        if (set && (mask & 1u)) rt_fd_set_inherit(hfd, (flags & 1u) != 0);
        if (!set && out) *out = (*out & ~1u) | (rt_fd_inheritable(hfd) ? 1u : 0u);
    }
#endif
    pthread_mutex_unlock(&g_ko_mu);
    return 1;
}

/* --- Condition variables --- */
typedef struct { pthread_mutex_t m; pthread_cond_t cv; uint64_t seq; } RtCondVar;

static RtCondVar *rt_condvar(void *slot) {
#ifdef RT_ARCH_X86
    /* CONDITION_VARIABLE is 4 bytes on x86: the guest address of the arena object. */
    uint32_t g = __atomic_load_n((uint32_t*)slot, __ATOMIC_ACQUIRE);
    if (g) return (RtCondVar*)rt_x86_host(g);
#else
    RtCondVar *cv = NULL;
    __atomic_load((RtCondVar**)slot, &cv, __ATOMIC_ACQUIRE);
    if (cv) return cv;
#endif
    RtCondVar *fresh = (RtCondVar*)calloc(1, sizeof(RtCondVar));
    pthread_mutex_init(&fresh->m, NULL);
    pthread_cond_init(&fresh->cv, NULL);
#ifdef RT_ARCH_X86
    uint32_t want = 0;
    if (__atomic_compare_exchange_n((uint32_t*)slot, &want, rt_x86_va_of(fresh), false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return fresh;
    RtCondVar *expected = (RtCondVar*)rt_x86_host(want);
#else
    RtCondVar *expected = NULL;
    if (__atomic_compare_exchange_n((RtCondVar**)slot, &expected, fresh, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return fresh;
#endif
    pthread_mutex_destroy(&fresh->m); pthread_cond_destroy(&fresh->cv); free(fresh);
    return expected;
}

/* kind 0: critical section; 1: SRW exclusive; 2: SRW shared. */
static uint64_t rt_win_sleep_cv(void *slot, void *lock, int kind, uint32_t ms) {
    if (!slot || !lock) { g_last_error = 87; return 0; }
    RtCondVar *cv = rt_condvar(slot);
    uint64_t deadline = rt_deadline_after_ms(ms);
    pthread_mutex_lock(&cv->m);
    uint64_t seq = cv->seq;
    if (kind == 0) rt_win_leave_cs(lock); else rt_win_release_srw(lock);
    while (cv->seq == seq && rt_monotonic_ns() < deadline) rt_cond_wait_until(&cv->cv, &cv->m, deadline);
    bool woken = cv->seq != seq;
    pthread_mutex_unlock(&cv->m);
    if (kind == 0) rt_win_enter_cs(lock);
    else if (kind == 1) rt_win_acquire_srw(lock);
    else pthread_rwlock_rdlock(rt_ensure_srw(lock));
    if (!woken) { g_last_error = 1460; return 0; } /* ERROR_TIMEOUT */
    return 1;
}

static void rt_win_wake_cv(void *slot, bool all) {
    if (!slot) return;
    RtCondVar *cv = rt_condvar(slot);
    pthread_mutex_lock(&cv->m);
    cv->seq++;
    if (all) pthread_cond_broadcast(&cv->cv); else pthread_cond_signal(&cv->cv);
    pthread_mutex_unlock(&cv->m);
}

/* --- InitOnce: the slot holds 0 (not started), 1 (running) or ctx | 2 (done). --- */
static pthread_mutex_t g_once_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_once_cv = PTHREAD_COND_INITIALIZER;

static uint64_t rt_win_init_once_begin(void *slot, uint32_t flags, uint32_t *pending, uint64_t *ctx) {
    if (!slot || !pending || (flags & ~3u)) { g_last_error = 87; return 0; }
    if (flags & 2u) { g_last_error = 50; return 0; } /* INIT_ONCE_ASYNC is not supported */
    uint64_t *st = (uint64_t*)slot;
    pthread_mutex_lock(&g_once_mu);
    for (;;) {
        uint64_t v = __atomic_load_n(st, __ATOMIC_ACQUIRE);
        if ((v & 3u) == 2u) {
            *pending = 0;
            if (ctx) *ctx = v & ~3ULL;
            pthread_mutex_unlock(&g_once_mu);
            return 1;
        }
        if (flags & 1u) { pthread_mutex_unlock(&g_once_mu); g_last_error = 31; return 0; } /* CHECK_ONLY */
        if (v == 0) {
            __atomic_store_n(st, 1ULL, __ATOMIC_RELEASE);
            *pending = 1;
            pthread_mutex_unlock(&g_once_mu);
            return 1;
        }
        pthread_cond_wait(&g_once_cv, &g_once_mu);
    }
}

static uint64_t rt_win_init_once_complete(void *slot, uint32_t flags, uint64_t ctx) {
    if (!slot || (ctx & 3u)) { g_last_error = 87; return 0; }
    uint64_t *st = (uint64_t*)slot;
    pthread_mutex_lock(&g_once_mu);
    if (__atomic_load_n(st, __ATOMIC_ACQUIRE) != 1) { pthread_mutex_unlock(&g_once_mu); g_last_error = 87; return 0; }
    __atomic_store_n(st, (flags & 4u) ? 0ULL : (ctx | 2ULL), __ATOMIC_RELEASE); /* INIT_ONCE_INIT_FAILED */
    pthread_cond_broadcast(&g_once_cv);
    pthread_mutex_unlock(&g_once_mu);
    return 1;
}

static uint64_t rt_win_init_once_execute(CpuState *c, void *slot, uint64_t fn, uint64_t param, uint64_t *ctx_out) {
    uint32_t pending = 0; uint64_t ctx = 0;
    if (!rt_win_init_once_begin(slot, 0, &pending, &ctx)) return 0;
    if (pending) {
        uint64_t ctx_slot = 0;
        uint64_t ok = (uint32_t)rt_guest_call4(c, fn, (uint64_t)(uintptr_t)slot, param, (uint64_t)(uintptr_t)&ctx_slot, 0);
        if (!ok) { rt_win_init_once_complete(slot, 4u, 0); return 0; }
        ctx = ctx_slot & ~3ULL;
        rt_win_init_once_complete(slot, 0, ctx);
    }
    if (ctx_out) *ctx_out = ctx;
    return 1;
}

/* --- WaitOnAddress: hashed buckets of condition variables --- */
typedef struct { pthread_mutex_t m; pthread_cond_t cv; } RtAddrBucket;
static RtAddrBucket g_addr_buckets[64];
static pthread_once_t g_addr_once = PTHREAD_ONCE_INIT;
static void rt_addr_init(void) {
    for (int i = 0; i < 64; i++) { pthread_mutex_init(&g_addr_buckets[i].m, NULL); pthread_cond_init(&g_addr_buckets[i].cv, NULL); }
}
static RtAddrBucket *rt_addr_bucket(const void *addr) {
    pthread_once(&g_addr_once, rt_addr_init);
    uintptr_t a = (uintptr_t)addr;
    return &g_addr_buckets[((a >> 3) ^ (a >> 9)) & 63u];
}

static uint64_t rt_win_wait_on_address(volatile void *addr, const void *cmp, size_t size, uint32_t ms) {
    if (!addr || !cmp || !(size == 1 || size == 2 || size == 4 || size == 8)) { g_last_error = 87; return 0; }
    RtAddrBucket *b = rt_addr_bucket((const void*)addr);
    uint64_t deadline = rt_deadline_after_ms(ms);
    pthread_mutex_lock(&b->m);
    if (memcmp((const void*)addr, cmp, size) != 0) { pthread_mutex_unlock(&b->m); return 1; }
    rt_cond_wait_until(&b->cv, &b->m, deadline);
    bool timed_out = rt_monotonic_ns() >= deadline && memcmp((const void*)addr, cmp, size) == 0;
    pthread_mutex_unlock(&b->m);
    if (timed_out) { g_last_error = 1460; return 0; } /* ERROR_TIMEOUT */
    return 1;
}

static void rt_win_wake_by_address(const void *addr) {
    if (!addr) return;
    RtAddrBucket *b = rt_addr_bucket(addr);
    pthread_mutex_lock(&b->m);
    pthread_cond_broadcast(&b->cv); /* waiters re-check their value, as Windows callers must */
    pthread_mutex_unlock(&b->m);
}

/* --- SList extras (the list itself is in the sync glue) --- */
static uint64_t rt_win_pop_slist(void *head) {
    if (!head) return 0;
    pthread_mutex_lock(&g_slist_mu);
    uint64_t first = 0; memcpy(&first, head, 8);
    if (first) { uint64_t next = 0; memcpy(&next, (void*)(uintptr_t)first, 8); memcpy(head, &next, 8); }
    pthread_mutex_unlock(&g_slist_mu);
    return first;
}
static uint64_t rt_win_depth_slist(void *head) {
    if (!head) return 0;
    pthread_mutex_lock(&g_slist_mu);
    uint64_t n = 0, p = 0; memcpy(&p, head, 8);
    while (p && n < 0xFFFF) { n++; memcpy(&p, (void*)(uintptr_t)p, 8); }
    pthread_mutex_unlock(&g_slist_mu);
    return n;
}

#if defined(RT_HANDLE_FD_OFFSET)
/* --- I/O completion ports: a queue of packets {bytes, key, OVERLAPPED*, status} --- */
static uint32_t rt_ntstatus_to_win32(uint64_t st);
typedef struct { uint64_t key, ov, status; uint32_t bytes; } RtIocpPacket;
typedef struct { RtIocpPacket *q; size_t head, len, cap; } RtIocp;

static void rt_iocp_free(void *p) {
    RtIocp *io = (RtIocp*)p;
    free(io->q);
    free(io);
}

static RtKObj *rt_iocp_get_locked(uint64_t h) {
    RtKObj *o = rt_ko_get_locked(h);
    return (o && o->type == RT_KO_IOCP) ? o : NULL;
}

static bool rt_iocp_push_locked(RtKObj *o, uint64_t key, uint64_t ov, uint64_t status, uint32_t bytes) {
    RtIocp *io = (RtIocp*)o->ext;
    if (io->len == io->cap) {
        size_t cap = io->cap ? io->cap * 2 : 64;
        RtIocpPacket *q = (RtIocpPacket*)malloc(cap * sizeof(RtIocpPacket));
        if (!q) return false;
        for (size_t i = 0; i < io->len; i++) q[i] = io->q[(io->head + i) % io->cap];
        free(io->q);
        io->q = q; io->head = 0; io->cap = cap;
    }
    io->q[(io->head + io->len) % io->cap] = (RtIocpPacket){ key, ov, status, bytes };
    io->len++;
    rt_ko_broadcast_locked();
    return true;
}

/* Queues the packet of an overlapped operation on `fd` that completed with `status`, when the
   descriptor is associated with a port. */
static void rt_iocp_post_for_fd(int fd, const uint8_t *ov, uint64_t status, uint64_t bytes) {
    if (fd < 0 || fd >= 4096) return;
    pthread_mutex_lock(&g_ko_mu);
    /* The association holds the port object itself, so a port whose handles are all closed
       still gets its packets, and a new port that reuses the handle number gets none. */
    RtKObj *o = (RtKObj*)(uintptr_t)g_fd_iocp_port[fd];
    if (o && o->type == RT_KO_IOCP) rt_iocp_push_locked(o, g_fd_iocp_key[fd], (uint64_t)(uintptr_t)ov, status, (uint32_t)bytes);
    pthread_mutex_unlock(&g_ko_mu);
}

static void rt_iocp_retain(uint64_t port) {
    pthread_mutex_lock(&g_ko_mu);
    ((RtKObj*)(uintptr_t)port)->refs++;
    pthread_mutex_unlock(&g_ko_mu);
}

static void rt_iocp_release(uint64_t port) {
    pthread_mutex_lock(&g_ko_mu);
    rt_ko_unref_locked((RtKObj*)(uintptr_t)port);
    pthread_mutex_unlock(&g_ko_mu);
}

/* CreateIoCompletionPort(file, port, key, threads): a new port when `port` is NULL, and the file
   (unless INVALID_HANDLE_VALUE) associated with the port under `key`. */
static uint64_t rt_win_create_io_completion_port(uint64_t file, uint64_t port, uint64_t key) {
    int fd = -1;
    if (file != RT_INVALID_HANDLE) {
        fd = rt_handle_to_fd(file);
        /* shortcut: only file, pipe and socket handles (descriptors) can be associated; widen
           this if an app associates another handle type. */
        if (fd < 0 || fd >= 4096) { g_last_error = 6; return 0; }
        if (g_fd_iocp_port[fd]) { g_last_error = 87; return 0; } /* already associated */
    } else if (port) {
        g_last_error = 87; return 0;
    }
    uint64_t h = port;
    RtKObj *o = NULL;
    if (!port) {
        RtIocp *io = (RtIocp*)calloc(1, sizeof(RtIocp));
        if (!io) { g_last_error = 8; return 0; }
        h = rt_ko_create(RT_KO_IOCP, NULL, &o, NULL);
        if (!h) { free(io); return 0; }
        pthread_mutex_lock(&g_ko_mu);
        o->ext = io; o->ext_free = rt_iocp_free;
        pthread_mutex_unlock(&g_ko_mu);
    } else {
        pthread_mutex_lock(&g_ko_mu);
        o = rt_iocp_get_locked(port);
        pthread_mutex_unlock(&g_ko_mu);
        if (!o) { g_last_error = 6; return 0; }
    }
    if (fd >= 0) {
        pthread_mutex_lock(&g_ko_mu);
        o->refs++; /* released when the descriptor closes */
        pthread_mutex_unlock(&g_ko_mu);
        g_fd_iocp_key[fd] = key;
        g_fd_iocp_port[fd] = (uint64_t)(uintptr_t)o;
    }
    g_last_error = 0;
    return h;
}

static uint64_t rt_win_post_queued_completion_status(uint64_t port, uint32_t bytes, uint64_t key, uint64_t ov) {
    pthread_mutex_lock(&g_ko_mu);
    RtKObj *o = rt_iocp_get_locked(port);
    bool ok = o && rt_iocp_push_locked(o, key, ov, 0, bytes);
    pthread_mutex_unlock(&g_ko_mu);
    if (!ok) { g_last_error = o ? 8 : 6; return 0; }
    return 1;
}

/* Dequeues up to `max` packets into `out`, waiting up to `ms`. Returns the count, or 0 with the
   Win32 error set: WAIT_TIMEOUT, WAIT_IO_COMPLETION after running APCs (alertable), or
   ERROR_ABANDONED_WAIT_0 when the port was closed. */
static uint32_t rt_iocp_dequeue(CpuState *c, uint64_t port, RtIocpPacket *out, uint32_t max, uint32_t ms, bool alertable) {
    uint64_t deadline = rt_deadline_after_ms(ms);
    uint32_t me = (uint32_t)rt_thread_id();
    pthread_mutex_lock(&g_ko_mu);
    RtKObj *o = rt_iocp_get_locked(port);
    if (!o) { pthread_mutex_unlock(&g_ko_mu); g_last_error = 6; return 0; }
    o->refs++; /* the object outlives a CloseHandle while this thread waits */
    uint32_t n = 0;
    for (;;) {
        if (rt_ko_get_locked(port) != o) { g_last_error = 735; break; } /* ERROR_ABANDONED_WAIT_0 */
        RtIocp *io = (RtIocp*)o->ext;
        while (n < max && io->len > 0) {
            out[n++] = io->q[io->head];
            io->head = (io->head + 1) % io->cap;
            io->len--;
        }
        if (n > 0) break;
        if (alertable && rt_apc_pending_locked(me)) {
            rt_ko_unref_locked(o);
            pthread_mutex_unlock(&g_ko_mu);
            rt_apc_run_all(c);
            g_last_error = RT_WAIT_IO_COMPLETION;
            return 0;
        }
        if (rt_monotonic_ns() >= deadline) { g_last_error = RT_WAIT_TIMEOUT; break; }
        rt_cond_wait_until(&g_ko_cv, &g_ko_mu, deadline);
    }
    rt_ko_unref_locked(o);
    pthread_mutex_unlock(&g_ko_mu);
    return n;
}

/* GetQueuedCompletionStatus: TRUE for a packet of a successful operation; FALSE with the packet
   filled in and the operation's error for a failed one; FALSE with *ov = NULL when nothing came. */
static uint64_t rt_win_get_queued_completion_status(CpuState *c, uint64_t port, uint32_t *bytes, uint64_t *key, uint64_t *ov, uint32_t ms) {
    if (!bytes || !key || !ov) { g_last_error = 998; return 0; }
    RtIocpPacket p;
    if (rt_iocp_dequeue(c, port, &p, 1, ms, false) == 0) { *ov = 0; return 0; }
    *bytes = p.bytes; *key = p.key; *ov = p.ov;
    if (p.status != 0) { g_last_error = rt_ntstatus_to_win32((uint32_t)p.status); return 0; }
    return 1;
}

/* GetQueuedCompletionStatusEx: OVERLAPPED_ENTRY is {key, OVERLAPPED*, Internal, bytes}. */
static uint64_t rt_win_get_queued_completion_status_ex(CpuState *c, uint64_t port, uint8_t *entries, uint32_t max, uint32_t *removed, uint32_t ms, bool alertable) {
    if (!entries || !removed || max == 0) { g_last_error = 87; return 0; }
    RtIocpPacket p[64];
    uint32_t n = rt_iocp_dequeue(c, port, p, max < 64 ? max : 64, ms, alertable);
    *removed = n;
    for (uint32_t i = 0; i < n; i++) {
        uint8_t *e = entries + (size_t)i * 32;
        uint64_t b = p[i].bytes;
        memcpy(e, &p[i].key, 8); memcpy(e + 8, &p[i].ov, 8); memcpy(e + 16, &p[i].status, 8); memcpy(e + 24, &b, 8);
    }
    return n > 0 ? 1 : 0;
}

/* SetFileCompletionNotificationModes: FILE_SKIP_COMPLETION_PORT_ON_SUCCESS (1) and
   FILE_SKIP_SET_EVENT_ON_HANDLE (2). */
static uint64_t rt_win_set_file_completion_notification_modes(uint64_t h, uint32_t flags) {
    int fd = rt_handle_to_fd(h);
    if (fd < 0 || fd >= 4096) { g_last_error = 6; return 0; }
    if (flags & ~3u) { g_last_error = 87; return 0; }
    g_fd_iocp_modes[fd] |= (uint8_t)flags; /* a mode can't be turned off again */
    return 1;
}

#endif

/* CompareObjectHandles: whether two handles name the same kernel object. Kernel objects compare
   by object. Two descriptors are the same object when they share their open file description,
   which POSIX cannot ask directly. shortcut: descriptors compare by file identity, access mode
   and offset, so two separate opens of one file at the same offset compare equal; use kcmp on
   Linux or F_GETPATH plus a probe on macOS if an app depends on that. */
static uint64_t rt_win_compare_object_handles(uint64_t a, uint64_t b) {
    if (a == b) return 1;
    pthread_mutex_lock(&g_ko_mu);
    RtKObj *oa = rt_ko_get_locked(a), *ob = rt_ko_get_locked(b);
    pthread_mutex_unlock(&g_ko_mu);
    if (oa || ob) return oa == ob;
#if defined(RT_HANDLE_FD_OFFSET)
    int fa = rt_handle_to_fd(a), fb = rt_handle_to_fd(b);
    struct stat sa, sb;
    if (fa < 0 || fb < 0 || fstat(fa, &sa) != 0 || fstat(fb, &sb) != 0) return 0;
    if (sa.st_dev != sb.st_dev || sa.st_ino != sb.st_ino) return 0;
    if ((fcntl(fa, F_GETFL) & O_ACCMODE) != (fcntl(fb, F_GETFL) & O_ACCMODE)) return 0;
    return lseek(fa, 0, SEEK_CUR) == lseek(fb, 0, SEEK_CUR);
#else
    return 0;
#endif
}
"#;

/// Thread pool work items, emitted after the threading glue they start threads with.
pub const GLUE_THREADPOOL_C: &str = r#"
typedef struct {
    uint64_t magic;
    uint64_t fn, ctx;
    uint32_t pending;
    bool closed;
    bool one_shot; /* TrySubmitThreadpoolCallback: (instance, ctx) callback, freed after one run */
    pthread_mutex_t m;
    pthread_cond_t cv;
} RtTpWork;
#define RT_TP_MAGIC 0x52545450574F524BULL

static void rt_tp_free_if_done_locked(RtTpWork *w, bool *freed) {
    *freed = false;
    if (w->closed && w->pending == 0) { *freed = true; }
}

static void rt_tp_work_done(void *p) {
    RtTpWork *w = (RtTpWork*)p;
    pthread_mutex_lock(&w->m);
    if (w->pending > 0) w->pending--;
    pthread_cond_broadcast(&w->cv);
    bool freed = false;
    rt_tp_free_if_done_locked(w, &freed);
    pthread_mutex_unlock(&w->m);
    if (freed) { w->magic = 0; pthread_mutex_destroy(&w->m); pthread_cond_destroy(&w->cv); free(w); }
}

static RtTpWork *rt_tp_work(uint64_t h) {
    RtTpWork *w = (RtTpWork*)(uintptr_t)h;
    return (w && w->magic == RT_TP_MAGIC) ? w : NULL;
}

static uint64_t rt_win_create_tp_work(uint64_t fn, uint64_t ctx, bool one_shot) {
    if (!fn) { g_last_error = 87; return 0; }
    RtTpWork *w = (RtTpWork*)calloc(1, sizeof(RtTpWork));
    if (!w) { g_last_error = 8; return 0; }
    w->magic = RT_TP_MAGIC; w->fn = fn; w->ctx = ctx; w->one_shot = one_shot;
    pthread_mutex_init(&w->m, NULL);
    pthread_cond_init(&w->cv, NULL);
    return (uint64_t)(uintptr_t)w;
}

/* Each submission runs the callback (instance, context, work) on its own thread. The instance
   is the work object itself, which callbacks only pass back to the thread pool. */
static bool rt_win_submit_tp_work(uint64_t h) {
    RtTpWork *w = rt_tp_work(h);
    if (!w) return false;
    pthread_mutex_lock(&w->m);
    w->pending++;
    pthread_mutex_unlock(&w->m);
    uint64_t th = rt_win_create_thread_ex(w->fn, h, w->ctx, w->one_shot ? 0 : h, 0, rt_tp_work_done, w, NULL);
    if (!th) { rt_tp_work_done(w); return false; }
    rt_close_thread_handle(th);
    return true;
}

static void rt_win_wait_tp_work(uint64_t h) {
    RtTpWork *w = rt_tp_work(h);
    if (!w) return;
    pthread_mutex_lock(&w->m);
    while (w->pending > 0) pthread_cond_wait(&w->cv, &w->m);
    pthread_mutex_unlock(&w->m);
}

static void rt_win_close_tp_work(uint64_t h) {
    RtTpWork *w = rt_tp_work(h);
    if (!w) return;
    pthread_mutex_lock(&w->m);
    w->closed = true;
    bool freed = false;
    rt_tp_free_if_done_locked(w, &freed);
    pthread_mutex_unlock(&w->m);
    if (freed) { w->magic = 0; pthread_mutex_destroy(&w->m); pthread_cond_destroy(&w->cv); free(w); }
}
"#;

/// Lowering bodies for the sync family.
pub fn api_body(sym: &str) -> Option<&'static str> {
    Some(match sym {
        "rt_api_create_event_a" => {
            "c->rax = rt_win_create_event((const char*)(uintptr_t)c->r9, (uint32_t)c->rdx != 0, (uint32_t)c->r8 != 0);"
        }
        "rt_api_create_event_w" => {
            "char _n[512]; bool _ok; const char *_name = rt_ko_name_w((const uint16_t*)(uintptr_t)c->r9, _n, sizeof(_n), &_ok); c->rax = _ok ? rt_win_create_event(_name, (uint32_t)c->rdx != 0, (uint32_t)c->r8 != 0) : 0;"
        }
        "rt_api_create_event_ex_a" => {
            "uint32_t _f = (uint32_t)c->r8; c->rax = rt_win_create_event((const char*)(uintptr_t)c->rdx, (_f & 1u) != 0, (_f & 2u) != 0);"
        }
        "rt_api_create_event_ex_w" => {
            "char _n[512]; bool _ok; const char *_name = rt_ko_name_w((const uint16_t*)(uintptr_t)c->rdx, _n, sizeof(_n), &_ok); uint32_t _f = (uint32_t)c->r8; c->rax = _ok ? rt_win_create_event(_name, (_f & 1u) != 0, (_f & 2u) != 0) : 0;"
        }
        "rt_api_open_event_a" => "c->rax = rt_ko_open(RT_KO_EVENT, (const char*)(uintptr_t)c->r8);",
        "rt_api_open_event_w" => {
            "char _n[512]; bool _ok; const char *_name = rt_ko_name_w((const uint16_t*)(uintptr_t)c->r8, _n, sizeof(_n), &_ok); c->rax = _ok ? rt_ko_open(RT_KO_EVENT, _name) : 0;"
        }
        "rt_api_set_event" => "c->rax = rt_win_event_op(c->rcx, 0);",
        "rt_api_reset_event" => "c->rax = rt_win_event_op(c->rcx, 1);",
        "rt_api_pulse_event" => "c->rax = rt_win_event_op(c->rcx, 2);",
        "rt_api_create_mutex_a" => {
            "c->rax = rt_win_create_mutex((const char*)(uintptr_t)c->r8, (uint32_t)c->rdx != 0);"
        }
        "rt_api_create_mutex_w" => {
            "char _n[512]; bool _ok; const char *_name = rt_ko_name_w((const uint16_t*)(uintptr_t)c->r8, _n, sizeof(_n), &_ok); c->rax = _ok ? rt_win_create_mutex(_name, (uint32_t)c->rdx != 0) : 0;"
        }
        "rt_api_create_mutex_ex_a" => {
            "c->rax = rt_win_create_mutex((const char*)(uintptr_t)c->rdx, ((uint32_t)c->r8 & 1u) != 0);"
        }
        "rt_api_create_mutex_ex_w" => {
            "char _n[512]; bool _ok; const char *_name = rt_ko_name_w((const uint16_t*)(uintptr_t)c->rdx, _n, sizeof(_n), &_ok); c->rax = _ok ? rt_win_create_mutex(_name, ((uint32_t)c->r8 & 1u) != 0) : 0;"
        }
        "rt_api_open_mutex_a" => "c->rax = rt_ko_open(RT_KO_MUTEX, (const char*)(uintptr_t)c->r8);",
        "rt_api_open_mutex_w" => {
            "char _n[512]; bool _ok; const char *_name = rt_ko_name_w((const uint16_t*)(uintptr_t)c->r8, _n, sizeof(_n), &_ok); c->rax = _ok ? rt_ko_open(RT_KO_MUTEX, _name) : 0;"
        }
        "rt_api_release_mutex" => "c->rax = rt_win_release_mutex(c->rcx);",
        "rt_api_create_semaphore_a" => {
            "c->rax = rt_win_create_semaphore((const char*)(uintptr_t)c->r9, (int32_t)(uint32_t)c->rdx, (int32_t)(uint32_t)c->r8);"
        }
        "rt_api_create_semaphore_w" => {
            "char _n[512]; bool _ok; const char *_name = rt_ko_name_w((const uint16_t*)(uintptr_t)c->r9, _n, sizeof(_n), &_ok); c->rax = _ok ? rt_win_create_semaphore(_name, (int32_t)(uint32_t)c->rdx, (int32_t)(uint32_t)c->r8) : 0;"
        }
        "rt_api_create_semaphore_ex_a" => {
            "c->rax = rt_win_create_semaphore((const char*)(uintptr_t)c->r9, (int32_t)(uint32_t)c->rdx, (int32_t)(uint32_t)c->r8);"
        }
        "rt_api_create_semaphore_ex_w" => {
            "char _n[512]; bool _ok; const char *_name = rt_ko_name_w((const uint16_t*)(uintptr_t)c->r9, _n, sizeof(_n), &_ok); c->rax = _ok ? rt_win_create_semaphore(_name, (int32_t)(uint32_t)c->rdx, (int32_t)(uint32_t)c->r8) : 0;"
        }
        "rt_api_open_semaphore_a" => {
            "c->rax = rt_ko_open(RT_KO_SEMAPHORE, (const char*)(uintptr_t)c->r8);"
        }
        "rt_api_open_semaphore_w" => {
            "char _n[512]; bool _ok; const char *_name = rt_ko_name_w((const uint16_t*)(uintptr_t)c->r8, _n, sizeof(_n), &_ok); c->rax = _ok ? rt_ko_open(RT_KO_SEMAPHORE, _name) : 0;"
        }
        "rt_api_release_semaphore" => {
            "c->rax = rt_win_release_semaphore(c->rcx, (int32_t)(uint32_t)c->rdx, (int32_t*)(uintptr_t)c->r8);"
        }
        "rt_api_create_waitable_timer_a" => {
            "c->rax = rt_win_create_waitable_timer((const char*)(uintptr_t)c->r8, (uint32_t)c->rdx != 0);"
        }
        "rt_api_create_waitable_timer_w" => {
            "char _n[512]; bool _ok; const char *_name = rt_ko_name_w((const uint16_t*)(uintptr_t)c->r8, _n, sizeof(_n), &_ok); c->rax = _ok ? rt_win_create_waitable_timer(_name, (uint32_t)c->rdx != 0) : 0;"
        }
        "rt_api_create_waitable_timer_ex_a" => {
            "c->rax = rt_win_create_waitable_timer((const char*)(uintptr_t)c->rdx, ((uint32_t)c->r8 & 1u) != 0);"
        }
        "rt_api_create_waitable_timer_ex_w" => {
            "char _n[512]; bool _ok; const char *_name = rt_ko_name_w((const uint16_t*)(uintptr_t)c->rdx, _n, sizeof(_n), &_ok); c->rax = _ok ? rt_win_create_waitable_timer(_name, ((uint32_t)c->r8 & 1u) != 0) : 0;"
        }
        "rt_api_open_waitable_timer_w" => {
            "char _n[512]; bool _ok; const char *_name = rt_ko_name_w((const uint16_t*)(uintptr_t)c->r8, _n, sizeof(_n), &_ok); c->rax = _ok ? rt_ko_open(RT_KO_TIMER, _name) : 0;"
        }
        "rt_api_set_waitable_timer" => {
            "c->rax = rt_win_set_waitable_timer(c->rcx, (const int64_t*)(uintptr_t)c->rdx, (int32_t)(uint32_t)c->r8, c->r9, rd64(c->rsp + 0x20), (uint32_t)rd64(c->rsp + 0x28) != 0);"
        }
        "rt_api_set_waitable_timer_ex" => {
            "c->rax = rt_win_set_waitable_timer(c->rcx, (const int64_t*)(uintptr_t)c->rdx, (int32_t)(uint32_t)c->r8, c->r9, rd64(c->rsp + 0x20), false);"
        }
        "rt_api_cancel_waitable_timer" => "c->rax = rt_win_cancel_waitable_timer(c->rcx);",
        "rt_api_wait_for_single_object" => {
            "uint64_t _h = c->rcx; c->rax = rt_ko_wait(c, 1, &_h, false, (uint32_t)c->rdx, false);"
        }
        "rt_api_wait_for_single_object_ex" => {
            "uint64_t _h = c->rcx; c->rax = rt_ko_wait(c, 1, &_h, false, (uint32_t)c->rdx, (uint32_t)c->r8 != 0);"
        }
        "rt_api_wait_for_multiple_objects" => {
            "uint32_t _n = (uint32_t)c->rcx; c->rax = (_n == 0) ? (g_last_error = 87, 0xFFFFFFFFu) : rt_ko_wait(c, _n, (const uint64_t*)(uintptr_t)c->rdx, (uint32_t)c->r8 != 0, (uint32_t)c->r9, false);"
        }
        "rt_api_wait_for_multiple_objects_ex" => {
            "uint32_t _n = (uint32_t)c->rcx; c->rax = (_n == 0) ? (g_last_error = 87, 0xFFFFFFFFu) : rt_ko_wait(c, _n, (const uint64_t*)(uintptr_t)c->rdx, (uint32_t)c->r8 != 0, (uint32_t)c->r9, (uint32_t)rd64(c->rsp + 0x20) != 0);"
        }
        "rt_api_create_io_completion_port" => {
            "c->rax = rt_win_create_io_completion_port(c->rcx, c->rdx, c->r8);"
        }
        "rt_api_post_queued_completion_status" => {
            "c->rax = rt_win_post_queued_completion_status(c->rcx, (uint32_t)c->rdx, c->r8, c->r9);"
        }
        "rt_api_get_queued_completion_status" => {
            "c->rax = rt_win_get_queued_completion_status(c, c->rcx, (uint32_t*)(uintptr_t)c->rdx, (uint64_t*)(uintptr_t)c->r8, (uint64_t*)(uintptr_t)c->r9, (uint32_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_get_queued_completion_status_ex" => {
            "c->rax = rt_win_get_queued_completion_status_ex(c, c->rcx, (uint8_t*)(uintptr_t)c->rdx, (uint32_t)c->r8, (uint32_t*)(uintptr_t)c->r9, (uint32_t)rd64(c->rsp + 0x20), (uint32_t)rd64(c->rsp + 0x28) != 0);"
        }
        "rt_api_set_file_completion_notification_modes" => {
            "c->rax = rt_win_set_file_completion_notification_modes(c->rcx, (uint32_t)c->rdx);"
        }
        "rt_api_signal_object_and_wait" => {
            "c->rax = rt_win_signal_and_wait(c, c->rcx, c->rdx, (uint32_t)c->r8, (uint32_t)c->r9 != 0);"
        }
        "rt_api_sleep_ex" => {
            "c->rax = rt_win_sleep_ex(c, (uint32_t)c->rcx, (uint32_t)c->rdx != 0);"
        }
        "rt_api_queue_user_apc" => "c->rax = rt_win_queue_user_apc(c->rcx, c->rdx, c->r8);",
        // DuplicateHandle(hSourceProcess, hSource, hTargetProcess, lpTarget, dwDesiredAccess,
        // bInheritHandle at [rsp+0x28], dwOptions at [rsp+0x30]).
        "rt_api_compare_object_handles" => {
            "c->rax = rt_win_compare_object_handles(c->rcx, c->rdx);"
        }
        "rt_api_duplicate_handle" => {
            "c->rax = rt_win_duplicate_handle_any(c->rcx, c->rdx, c->r8, (uint64_t*)(uintptr_t)c->r9, (uint32_t)rd64(c->rsp + 0x30)); if (c->rax && c->r9) rt_win_handle_info(rd64(c->r9), true, 1u, (uint32_t)rd64(c->rsp + 0x28) ? 1u : 0u, NULL);"
        }
        "rt_api_set_handle_information" => {
            "c->rax = rt_win_handle_info(c->rcx, true, (uint32_t)c->rdx, (uint32_t)c->r8, NULL);"
        }
        "rt_api_get_handle_information" => {
            "c->rax = c->rdx ? rt_win_handle_info(c->rcx, false, 0, 0, (uint32_t*)(uintptr_t)c->rdx) : (g_last_error = 998, 0);"
        }
        "rt_api_init_condition_variable" => {
            "if (c->rcx) { uint64_t _z = 0; memcpy((void*)(uintptr_t)c->rcx, &_z, RT_PTR_SLOT); }"
        }
        "rt_api_sleep_condition_variable_cs" => {
            "c->rax = rt_win_sleep_cv((void*)(uintptr_t)c->rcx, (void*)(uintptr_t)c->rdx, 0, (uint32_t)c->r8);"
        }
        "rt_api_sleep_condition_variable_srw" => {
            "c->rax = rt_win_sleep_cv((void*)(uintptr_t)c->rcx, (void*)(uintptr_t)c->rdx, ((uint32_t)c->r9 & 1u) ? 2 : 1, (uint32_t)c->r8);"
        }
        "rt_api_wake_condition_variable" => "rt_win_wake_cv((void*)(uintptr_t)c->rcx, false);",
        "rt_api_wake_all_condition_variable" => "rt_win_wake_cv((void*)(uintptr_t)c->rcx, true);",
        "rt_api_acquire_srw_shared" => {
            "if (c->rcx) pthread_rwlock_rdlock(rt_ensure_srw((void*)(uintptr_t)c->rcx));"
        }
        "rt_api_try_acquire_srw_shared" => {
            "c->rax = (c->rcx && pthread_rwlock_tryrdlock(rt_ensure_srw((void*)(uintptr_t)c->rcx)) == 0) ? 1 : 0;"
        }
        "rt_api_release_srw_shared" => {
            "if (c->rcx) pthread_rwlock_unlock(rt_ensure_srw((void*)(uintptr_t)c->rcx));"
        }
        "rt_api_set_cs_spin_count" => "c->rax = 0;",
        "rt_api_init_once_initialize" => "if (c->rcx) wr64(c->rcx, 0);",
        "rt_api_init_once_begin" => {
            "c->rax = rt_win_init_once_begin((void*)(uintptr_t)c->rcx, (uint32_t)c->rdx, (uint32_t*)(uintptr_t)c->r8, (uint64_t*)(uintptr_t)c->r9);"
        }
        "rt_api_init_once_complete" => {
            "c->rax = rt_win_init_once_complete((void*)(uintptr_t)c->rcx, (uint32_t)c->rdx, c->r8);"
        }
        "rt_api_init_once_execute" => {
            "c->rax = rt_win_init_once_execute(c, (void*)(uintptr_t)c->rcx, c->rdx, c->r8, (uint64_t*)(uintptr_t)c->r9);"
        }
        "rt_api_wait_on_address" => {
            "c->rax = rt_win_wait_on_address((volatile void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, (size_t)c->r8, (uint32_t)c->r9);"
        }
        "rt_api_wake_by_address" => "rt_win_wake_by_address((const void*)(uintptr_t)c->rcx);",
        "rt_api_interlocked_increment" => {
            "c->rax = (uint32_t)__atomic_add_fetch((int32_t*)(uintptr_t)c->rcx, 1, __ATOMIC_SEQ_CST);"
        }
        "rt_api_interlocked_decrement" => {
            "c->rax = (uint32_t)__atomic_sub_fetch((int32_t*)(uintptr_t)c->rcx, 1, __ATOMIC_SEQ_CST);"
        }
        "rt_api_interlocked_exchange" => {
            "c->rax = (uint32_t)__atomic_exchange_n((int32_t*)(uintptr_t)c->rcx, (int32_t)(uint32_t)c->rdx, __ATOMIC_SEQ_CST);"
        }
        "rt_api_interlocked_exchange_add" => {
            "c->rax = (uint32_t)__atomic_fetch_add((int32_t*)(uintptr_t)c->rcx, (int32_t)(uint32_t)c->rdx, __ATOMIC_SEQ_CST);"
        }
        "rt_api_interlocked_compare_exchange" => {
            "int32_t _exp = (int32_t)(uint32_t)c->r8; __atomic_compare_exchange_n((int32_t*)(uintptr_t)c->rcx, &_exp, (int32_t)(uint32_t)c->rdx, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); c->rax = (uint32_t)_exp;"
        }
        "rt_api_interlocked_compare_exchange64" => {
            "int64_t _exp = (int64_t)c->r8; __atomic_compare_exchange_n((int64_t*)(uintptr_t)c->rcx, &_exp, (int64_t)c->rdx, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); c->rax = (uint64_t)_exp;"
        }
        "rt_api_pop_slist" => "c->rax = rt_win_pop_slist((void*)(uintptr_t)c->rcx);",
        "rt_api_query_depth_slist" => "c->rax = rt_win_depth_slist((void*)(uintptr_t)c->rcx);",
        "rt_api_first_entry_slist" => "c->rax = c->rcx ? rd64(c->rcx) : 0;",
        // --- Threads and the thread pool ---
        "rt_api_create_thread" => {
            "c->rax = rt_win_create_thread_ex(c->r8, c->r9, 0, 0, (uint32_t)rd64(c->rsp + 0x20), NULL, NULL, (uint32_t*)(uintptr_t)rd64(c->rsp + 0x28));"
        }
        "rt_api_create_remote_thread" => {
            "if (!rt_is_self_process(c->rcx)) { g_last_error = 5; c->rax = 0; } else { c->rax = rt_win_create_thread_ex(c->r9, rd64(c->rsp + 0x20), 0, 0, (uint32_t)rd64(c->rsp + 0x28), NULL, NULL, (uint32_t*)(uintptr_t)rd64(c->rsp + 0x30)); }"
        }
        "rt_api_resume_thread" => {
            "int64_t _p = -2; if (g_rt_proc_thread_hook) _p = g_rt_proc_thread_hook(c->rcx, false); if (_p == -2) { _p = (c->rcx == RT_PSEUDO_THREAD) ? 0 : rt_thread_resume(c->rcx); if (_p < 0) g_last_error = 6; } c->rax = _p < 0 ? 0xFFFFFFFFu : (uint64_t)_p;"
        }
        "rt_api_get_exit_code_thread" => {
            "uint32_t _code = 0; int _st = (c->rcx == RT_PSEUDO_THREAD) ? 0 : rt_thread_handle_state(c->rcx, &_code, NULL); if (_st < 0 && rt_handle_thread_id(c->rcx)) _st = 0; if (_st < 0 || !c->rdx) { g_last_error = 6; c->rax = 0; } else { wr32(c->rdx, _st == 1 ? _code : 259u); c->rax = 1; }"
        }
        "rt_api_get_thread_id" => {
            "uint32_t _t = rt_handle_thread_id(c->rcx); if (!_t) g_last_error = 6; c->rax = _t;"
        }
        "rt_api_open_thread" => {
            "uint32_t _tid = (uint32_t)c->r8; uint64_t _h = rt_thread_open_by_tid(_tid); if (!_h && _tid == (uint32_t)rt_thread_id()) { RtKObj *_o = NULL; _h = rt_ko_create(RT_KO_THREAD_REF, NULL, &_o, NULL); if (_h) { pthread_mutex_lock(&g_ko_mu); _o->tid = _tid; pthread_mutex_unlock(&g_ko_mu); } } if (!_h) g_last_error = 87; c->rax = _h;"
        }
        "rt_api_switch_to_thread" => "sched_yield(); c->rax = 1;",
        "rt_api_set_thread_priority" => {
            "static _Thread_local int32_t _self_prio = 0; int32_t _p = (int32_t)(uint32_t)c->rdx; bool _valid = (_p >= -2 && _p <= 2) || _p == -15 || _p == 15 || _p == 0x10000 || _p == 0x20000; if (!_valid) { g_last_error = 87; c->rax = 0; } else if (c->rcx == RT_PSEUDO_THREAD) { if (_p < 0x10000) _self_prio = _p; c->rax = 1; } else if (_p >= 0x10000) { g_last_error = 87; c->rax = 0; } else { c->rax = rt_thread_priority(c->rcx, true, &_p) ? 1 : (g_last_error = 6, 0); } (void)_self_prio;"
        }
        "rt_api_get_thread_priority" => {
            "int32_t _p = 0; if (c->rcx == RT_PSEUDO_THREAD || rt_thread_priority(c->rcx, false, &_p)) c->rax = (uint32_t)_p; else { g_last_error = 6; c->rax = 0x7FFFFFFFu; }"
        }
        "rt_api_set_thread_stack_guarantee" => "g_last_error = 120; c->rax = 0;",
        "rt_api_terminate_thread" | "rt_api_get_thread_context" | "rt_api_set_thread_context" => {
            "g_last_error = 50; c->rax = 0;"
        }
        // Only a child's primary thread can be suspended; threads of this process can't be
        // stopped at an arbitrary point.
        "rt_api_suspend_thread" => {
            "int64_t _p = g_rt_proc_thread_hook ? g_rt_proc_thread_hook(c->rcx, true) : -2; if (_p == -2) { g_last_error = 50; _p = -1; } c->rax = _p < 0 ? 0xFFFFFFFFu : (uint64_t)_p;"
        }
        "rt_api_create_threadpool_work" => "c->rax = rt_win_create_tp_work(c->rcx, c->rdx, false);",
        "rt_api_submit_threadpool_work" => "rt_win_submit_tp_work(c->rcx);",
        "rt_api_try_submit_threadpool_callback" => {
            "uint64_t _w = rt_win_create_tp_work(c->rcx, c->rdx, true); c->rax = 0; if (_w) { c->rax = rt_win_submit_tp_work(_w) ? 1 : 0; rt_win_close_tp_work(_w); }"
        }
        "rt_api_wait_threadpool_work" => "rt_win_wait_tp_work(c->rcx);",
        "rt_api_close_threadpool_work" => "rt_win_close_tp_work(c->rcx);",
        "rt_api_noop_void" => "",
        _ => return None,
    })
}
