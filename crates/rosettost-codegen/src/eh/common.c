/* ============ Windows exceptions: what every architecture's runtime shares ============
   Exception flags, dispositions and status codes, the vectored handler lists, the top-level
   filter, tracing (ROSETTOST_TRACE_EH=1) and the report of host faults. seh.c (x64, ARM64)
   or seh_x86.c follows. */

#define RT_EH_NONCONTINUABLE 0x01u
#define RT_EH_UNWINDING 0x02u
#define RT_EH_EXIT_UNWIND 0x04u
#define RT_EH_STACK_INVALID 0x08u
#define RT_EH_NESTED_CALL 0x10u
#define RT_EH_TARGET_UNWIND 0x20u
#define RT_EH_COLLIDED_UNWIND 0x40u

#define RT_EXC_CONTINUE_EXECUTION 0
#define RT_EXC_CONTINUE_SEARCH 1
#define RT_EXC_NESTED 2
#define RT_EXC_COLLIDED 3

#define RT_STATUS_LONGJUMP 0x80000026u
#define RT_STATUS_UNWIND_CONSOLIDATE 0x80000029u
#define RT_STATUS_BREAKPOINT 0x80000003u
#define RT_STATUS_ACCESS_VIOLATION 0xC0000005u
#define RT_STATUS_NONCONTINUABLE 0xC0000025u
#define RT_STATUS_INVALID_DISPOSITION 0xC0000026u
#define RT_STATUS_UNWIND 0xC0000027u
#define RT_STATUS_INVALID_UNWIND_TARGET 0xC0000029u
#define RT_STATUS_STACK_BUFFER_OVERRUN 0xC0000409u
#define RT_CXX_EXCEPTION 0xE06D7363u

#define RT_UNW_FLAG_EHANDLER 1u
#define RT_UNW_FLAG_UHANDLER 2u
#define RT_UNW_FLAG_CHAININFO 4u

#define RT_P2U(p) ((uint64_t)(uintptr_t)(p))
#define RT_U2P(T, v) ((T *)(uintptr_t)(v))

_Thread_local RtEhFrame *rt_eh_top = NULL;
_Thread_local uint64_t rt_eh_ret = 0;
_Thread_local uint64_t rt_eh_resume_pc = 0;

/* ROSETTOST_TRACE_EH=1 prints every frame the dispatcher and the unwinder walk, and every resume. */
static int g_eh_trace = -1;
static int rt_eh_tracing(void) {
    if (g_eh_trace < 0) g_eh_trace = getenv("ROSETTOST_TRACE_EH") != NULL;
    return g_eh_trace;
}

/* ---- vectored handlers and the top-level filter ---- */
/* A registration stays in its list while a dispatch is calling it (refs counts the list's
   own reference plus the calls in progress), so removing a handler from inside another one is
   safe, and a removed handler is not called afterwards. */
/* id: the handle x86 guests get (32 bits); 64-bit guests get the entry's address. */
typedef struct RtEhVeh { struct RtEhVeh *next; uint64_t fn; uint32_t refs; uint32_t removed; uint32_t id; } RtEhVeh;
static RtEhVeh *g_eh_veh = NULL, *g_eh_vch = NULL;
static pthread_mutex_t g_eh_veh_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_eh_top_filter = 0;

static uint64_t rt_eh_add_vectored(RtEhVeh **list, uint32_t first, uint64_t fn) {
    RtEhVeh *v = (RtEhVeh *)calloc(1, sizeof(RtEhVeh));
    if (!v) return 0;
    v->fn = fn;
    v->refs = 1;
    pthread_mutex_lock(&g_eh_veh_mu);
    if (first || !*list) { v->next = *list; *list = v; }
    else { RtEhVeh *t = *list; while (t->next) t = t->next; t->next = v; }
    pthread_mutex_unlock(&g_eh_veh_mu);
    return RT_P2U(v);
}
/* Drops one reference (with the mutex held); the last one unlinks and frees the entry. */
static void rt_eh_veh_unref(RtEhVeh **list, RtEhVeh *v) {
    if (--v->refs) return;
    for (RtEhVeh **pp = list; *pp; pp = &(*pp)->next)
        if (*pp == v) { *pp = v->next; break; }
    free(v);
}
static uint32_t rt_eh_remove_vectored(RtEhVeh **list, uint64_t h) {
    uint32_t found = 0;
    pthread_mutex_lock(&g_eh_veh_mu);
    for (RtEhVeh *v = *list; v; v = v->next) {
        if (RT_P2U(v) == h && !v->removed) {
            v->removed = 1;
            rt_eh_veh_unref(list, v);
            found = 1;
            break;
        }
    }
    pthread_mutex_unlock(&g_eh_veh_mu);
    return found;
}

static const char *rt_eh_code_text(uint32_t code) {
    switch (code) {
    case RT_STATUS_ACCESS_VIOLATION: return "access violation";
    case 0xC0000094u: return "guest integer divide error: division by zero";
    case 0xC0000095u: return "guest integer divide error: integer overflow";
    case RT_STATUS_BREAKPOINT: return "breakpoint";
    case 0xC000001Du: return "illegal instruction";
    case 0xC0000096u: return "privileged instruction";
    case 0xC00000FDu: return "stack overflow";
    case RT_STATUS_NONCONTINUABLE: return "a handler continued a noncontinuable exception";
    case RT_STATUS_INVALID_DISPOSITION: return "a handler returned an invalid disposition";
    case RT_STATUS_INVALID_UNWIND_TARGET: return "unwind to a frame that is not on the stack";
    case RT_STATUS_STACK_BUFFER_OVERRUN: return "fast fail";
    case 0xC0000420u: return "assertion failure";
    case RT_CXX_EXCEPTION: return "C++ exception";
    case 0x20474343u: return "GCC C++ exception";
    default: return "exception";
    }
}

/* ---- host faults ----
   shortcut: a SIGSEGV or SIGBUS inside lifted code has no precise guest instruction (the C
   compiler may keep guest registers in host registers), so it is reported as an unhandled
   EXCEPTION_ACCESS_VIOLATION instead of being dispatched to guest handlers. Dispatch it once the
   lifter can map host fault addresses back to guest instructions. */
static void rt_eh_fault_signal(int sig, siginfo_t *info, void *uap) {
    (void)uap;
    char buf[256];
    int n = snprintf(buf, sizeof(buf), "[rosettost] unhandled exception 0x%08X (access violation: %s at host address %p, signal %d)\n",
                     RT_STATUS_ACCESS_VIOLATION, sig == SIGBUS ? "bus error" : "invalid memory access",
                     info ? info->si_addr : NULL, sig);
    if (n > 0) { ssize_t w = write(2, buf, (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1); (void)w; }
    uint64_t fa = info ? (uint64_t)(uintptr_t)info->si_addr : 0;
    if (g_image_moved_size && fa >= g_image_moved_from && fa - g_image_moved_from <= g_image_moved_size) {
        char m[400];
        int k = snprintf(m, sizeof(m), "[rosettost] 0x%llx is RVA 0x%llx of the image at the base it was linked for (0x%llx). The image has no relocations and loads at 0x%llx instead because that range wasn't free, and the translator didn't find this pointer to move it.\n",
                         (unsigned long long)fa, (unsigned long long)(fa - g_image_moved_from), (unsigned long long)g_image_moved_from, (unsigned long long)g_image_base);
        if (k > 0) { ssize_t w = write(2, m, (size_t)k < sizeof(m) ? (size_t)k : sizeof(m) - 1); (void)w; }
    }
    rt_run_exit_hook();
    _exit((int)RT_STATUS_ACCESS_VIOLATION);
}
static void rt_eh_install_fault_handler(void) {
    if (getenv("ROSETTOST_TRACE_CRASH")) return; /* rt_install_crash_handler prints a backtrace instead */
    static uint8_t alt[64 * 1024];
    stack_t ss;
    memset(&ss, 0, sizeof(ss));
    ss.ss_sp = alt;
    ss.ss_size = sizeof(alt);
    sigaltstack(&ss, NULL);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = rt_eh_fault_signal;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
}

