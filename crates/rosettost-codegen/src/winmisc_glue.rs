//! kernel32, advapi32 and dnsapi calls outside the core families that ImageMagick and aria2
//! import: the legacy thread pool (`QueueUserWorkItem`, `RegisterWaitForSingleObject`), the
//! processor topology (`GetLogicalProcessorInformationEx`), the event log on syslog, and
//! `DnsQuery_A` over the host resolver. Each part is emitted with the feature its catalog
//! entries name.

/// The legacy thread pool. Emitted with the threading glue.
pub const GLUE_WINMISC_THREADPOOL_C: &str = r##"
/* --- QueueUserWorkItem, RegisterWaitForSingleObject --- */
/* QueueUserWorkItem(Function, Context, Flags): Function(Context) runs on a thread of its own,
   which the pool would otherwise provide. */
static uint64_t rt_win_queue_user_work_item(uint64_t fn, uint64_t ctx) {
    if (!fn) { g_last_error = 87; return 0; }
    uint64_t th = rt_win_create_thread_ex(fn, ctx, 0, 0, 0, NULL, NULL, NULL);
    if (!th) return 0;
    rt_close_thread_handle(th);
    return 1;
}

/* A registered wait: a worker thread waits on the object (or the cancel event) and calls
   Callback(Context, TimerOrWaitFired) after each wait, once with WT_EXECUTEONLYONCE. */
typedef struct {
    uint64_t magic;
    uint64_t obj, fn, ctx, cancel;
    uint32_t ms, flags;
    pthread_mutex_t mu;
    bool in_callback, finished, unregistered;
} RtRegWait;
#define RT_REG_WAIT_MAGIC 0x5254524547574149ULL

static void rt_reg_wait_free(RtRegWait *w) {
    w->magic = 0;
    rt_win_close_handle(w->cancel);
    pthread_mutex_destroy(&w->mu);
    free(w);
}

static uint64_t rt_reg_wait_worker(void *arg, uint64_t stack_top) {
    RtRegWait *w = (RtRegWait*)arg;
    uint64_t hs[2] = { w->obj, w->cancel };
    for (;;) {
        uint32_t r = rt_ko_wait(NULL, 2, hs, false, w->ms, false);
        if (r != 0 && r != RT_WAIT_TIMEOUT) break; /* cancelled, or the object went away */
        pthread_mutex_lock(&w->mu);
        if (w->unregistered) { pthread_mutex_unlock(&w->mu); break; }
        w->in_callback = true;
        pthread_mutex_unlock(&w->mu);
        uint64_t args[2] = { w->ctx, r == RT_WAIT_TIMEOUT ? 1u : 0u };
        (void)rt_guest_call_at(NULL, stack_top, w->fn, 2, args);
        pthread_mutex_lock(&w->mu);
        w->in_callback = false;
        bool stop = w->unregistered || (w->flags & 0x8u); /* WT_EXECUTEONLYONCE */
        pthread_mutex_unlock(&w->mu);
        if (stop) break;
    }
    pthread_mutex_lock(&w->mu);
    w->finished = true;
    bool free_now = w->unregistered;
    pthread_mutex_unlock(&w->mu);
    if (free_now) rt_reg_wait_free(w);
    return 0;
}

/* RegisterWaitForSingleObject(phNewWaitObject, hObject, Callback, Context, dwMilliseconds,
   dwFlags). The wait handle is the RtRegWait. */
static uint64_t rt_win_register_wait(uint64_t out, uint64_t obj, uint64_t fn, uint64_t ctx, uint32_t ms, uint32_t flags) {
    if (!out || !fn) { g_last_error = 87; return 0; }
    /* An object nothing can wait on fails here, as Windows does, instead of in the worker. */
    if (!rt_ko_wait_valid(1, &obj, false)) { g_last_error = 6; return 0; }
    RtRegWait *w = (RtRegWait*)calloc(1, sizeof(RtRegWait));
    if (!w) { g_last_error = 8; return 0; }
    w->magic = RT_REG_WAIT_MAGIC;
    w->obj = obj; w->fn = fn; w->ctx = ctx; w->ms = ms; w->flags = flags;
    pthread_mutex_init(&w->mu, NULL);
    w->cancel = rt_win_create_event(NULL, true, false);
    if (!w->cancel) { pthread_mutex_destroy(&w->mu); free(w); return 0; }
    uint64_t th = rt_win_create_native_thread(rt_reg_wait_worker, w);
    if (!th) { rt_reg_wait_free(w); return 0; }
    rt_close_thread_handle(th);
    wr64(out, (uint64_t)(uintptr_t)w);
    return 1;
}

/* UnregisterWait(WaitHandle): stops the wait. While a callback is still running it fails with
   ERROR_IO_PENDING, as Windows documents, and the wait ends after the callback returns. */
static uint64_t rt_win_unregister_wait(uint64_t h) {
    RtRegWait *w = (RtRegWait*)(uintptr_t)h;
    if (!w || w->magic != RT_REG_WAIT_MAGIC) { g_last_error = 6; return 0; }
    pthread_mutex_lock(&w->mu);
    w->unregistered = true;
    bool running = w->in_callback, finished = w->finished;
    /* Signal the worker before letting go of the lock: once it sees `unregistered` it frees w. */
    if (!finished) rt_win_event_op(w->cancel, 0);
    pthread_mutex_unlock(&w->mu);
    if (finished) { rt_reg_wait_free(w); return 1; }
    if (running) { g_last_error = 997; return 0; } /* ERROR_IO_PENDING */
    return 1;
}

/* NotifyRouteChange2(Family, Callback, CallerContext, InitialNotification, NotificationHandle).
   shortcut: only the initial notification (MibInitialNotification, on a thread of its own) is
   sent; later route changes are not watched. Watch the routing socket if an app needs them. */
typedef struct { uint64_t magic, fn, ctx; bool initial; pthread_mutex_t mu; pthread_cond_t cv; bool done; } RtMibNotify;
#define RT_MIB_NOTIFY_MAGIC 0x52544D49424E4F54ULL
static uint64_t rt_mib_notify_worker(void *arg, uint64_t stack_top) {
    RtMibNotify *m = (RtMibNotify*)arg;
    uint64_t args[3] = { m->ctx, 0, 3u /* MibInitialNotification */ };
    (void)rt_guest_call_at(NULL, stack_top, m->fn, 3, args);
    pthread_mutex_lock(&m->mu);
    m->done = true;
    pthread_cond_broadcast(&m->cv);
    pthread_mutex_unlock(&m->mu);
    return 0;
}
static uint32_t rt_win_notify_route_change2(int32_t wfam, uint64_t fn, uint64_t ctx, uint32_t initial, uint64_t out) {
    if ((wfam != 0 && wfam != 2 && wfam != 23) || !fn || !out) return 87u; /* AF_UNSPEC, AF_INET, AF_INET6 */
    RtMibNotify *m = (RtMibNotify*)calloc(1, sizeof(RtMibNotify));
    if (!m) return 8u;
    m->magic = RT_MIB_NOTIFY_MAGIC; m->fn = fn; m->ctx = ctx; m->initial = initial != 0; m->done = !initial;
    pthread_mutex_init(&m->mu, NULL);
    pthread_cond_init(&m->cv, NULL);
    if (initial) {
        uint64_t th = rt_win_create_native_thread(rt_mib_notify_worker, m);
        if (!th) { pthread_mutex_destroy(&m->mu); pthread_cond_destroy(&m->cv); free(m); return 8u; }
        rt_close_thread_handle(th);
    }
    wr64(out, (uint64_t)(uintptr_t)m);
    return 0;
}
/* CancelMibChangeNotify2(NotificationHandle): waits for a running callback, as Windows does. */
static uint32_t rt_win_cancel_mib_notify2(uint64_t h) {
    RtMibNotify *m = (RtMibNotify*)(uintptr_t)h;
    if (!m || m->magic != RT_MIB_NOTIFY_MAGIC) return 87u;
    pthread_mutex_lock(&m->mu);
    while (!m->done) pthread_cond_wait(&m->cv, &m->mu);
    pthread_mutex_unlock(&m->mu);
    m->magic = 0;
    pthread_mutex_destroy(&m->mu);
    pthread_cond_destroy(&m->cv);
    free(m);
    return 0;
}
"##;

/// The processor topology. Emitted with the system information glue.
pub const GLUE_WINMISC_SYSINFO_C: &str = r##"
/* --- GetLogicalProcessorInformationEx --- */
#define RT_TOPO_MAX 64
typedef struct { uint8_t level, assoc; uint16_t line; uint32_t size, type; uint64_t mask; } RtTopoCache;
typedef struct {
    int ncpu, ncores, npkgs, ncaches;
    uint64_t core_mask[RT_TOPO_MAX], pkg_mask[RT_TOPO_MAX];
    uint8_t core_class[RT_TOPO_MAX]; /* EfficiencyClass: higher is faster */
    RtTopoCache cache[RT_TOPO_MAX];
} RtTopo;

#ifndef __APPLE__
static long rt_topo_read_long(const char *path, long dflt) {
    FILE *f = fopen(path, "r");
    if (!f) return dflt;
    long v = dflt;
    if (fscanf(f, "%ld", &v) != 1) v = dflt;
    fclose(f);
    return v;
}
static bool rt_topo_read_str(const char *path, char *out, size_t cap) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool ok = fgets(out, (int)cap, f) != NULL;
    fclose(f);
    if (ok) out[strcspn(out, "\n")] = 0;
    return ok;
}
/* A cpulist such as "0-3,8" as a mask of the first 64 processors. */
static uint64_t rt_topo_cpulist(const char *s) {
    uint64_t m = 0;
    while (*s) {
        char *end;
        long a = strtol(s, &end, 10), b = a;
        if (end == s) break;
        if (*end == '-') { s = end + 1; b = strtol(s, &end, 10); }
        for (long i = a; i <= b && i < 64; i++) if (i >= 0) m |= 1ULL << i;
        s = *end == ',' ? end + 1 : end;
        if (*end != ',') break;
    }
    return m;
}
#endif

/* The host's processors, cores, packages and caches, from sysfs on Linux and sysctl on macOS.
   Only the first 64 processors (one processor group) are described. */
static void rt_topo_read(RtTopo *t) {
    memset(t, 0, sizeof(*t));
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    t->ncpu = n < 1 ? 1 : n > RT_TOPO_MAX ? RT_TOPO_MAX : (int)n;
    uint64_t all = t->ncpu >= 64 ? ~0ULL : ((1ULL << t->ncpu) - 1);
#ifdef __APPLE__
    /* Apple Silicon has one thread per core. shortcut: the L2 is reported as shared by every
       processor, where each performance level has its own; read hw.perflevelN.* to split it. */
    for (int i = 0; i < t->ncpu; i++) t->core_mask[t->ncores++] = 1ULL << i;
    /* Hybrid chips: the efficiency cores get EfficiencyClass 0 and the performance cores 1, as
       Windows ranks hybrid cores. The performance cores come last. */
    int perf = 0; size_t plen = sizeof(perf);
    if (sysctlbyname("hw.perflevel0.physicalcpu", &perf, &plen, NULL, 0) == 0 && perf > 0 && perf < t->ncores)
        for (int i = t->ncores - perf; i < t->ncores; i++) t->core_class[i] = 1;
    t->pkg_mask[t->npkgs++] = all;
    int64_t line = 0, l1i = 0, l1d = 0, l2 = 0;
    size_t len = sizeof(int64_t);
    sysctlbyname("hw.cachelinesize", &line, &len, NULL, 0); len = sizeof(int64_t);
    sysctlbyname("hw.l1icachesize", &l1i, &len, NULL, 0); len = sizeof(int64_t);
    sysctlbyname("hw.l1dcachesize", &l1d, &len, NULL, 0); len = sizeof(int64_t);
    sysctlbyname("hw.l2cachesize", &l2, &len, NULL, 0);
    for (int i = 0; i < t->ncpu && t->ncaches + 2 <= RT_TOPO_MAX; i++) {
        if (l1d) t->cache[t->ncaches++] = (RtTopoCache){ 1, 8, (uint16_t)line, (uint32_t)l1d, 2, 1ULL << i };
        if (l1i) t->cache[t->ncaches++] = (RtTopoCache){ 1, 8, (uint16_t)line, (uint32_t)l1i, 1, 1ULL << i };
    }
    if (l2 && t->ncaches < RT_TOPO_MAX) t->cache[t->ncaches++] = (RtTopoCache){ 2, 16, (uint16_t)line, (uint32_t)l2, 0, all };
#else
    long core_key[RT_TOPO_MAX], pkg_key[RT_TOPO_MAX];
    for (int i = 0; i < t->ncpu; i++) {
        char p[128];
        snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/topology/physical_package_id", i);
        long pkg = rt_topo_read_long(p, 0);
        snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/topology/core_id", i);
        long core = rt_topo_read_long(p, i);
        long key = pkg * 100000 + core;
        int c = 0;
        while (c < t->ncores && core_key[c] != key) c++;
        if (c == t->ncores) { core_key[c] = key; t->core_mask[c] = 0; t->ncores++; }
        t->core_mask[c] |= 1ULL << i;
        int k = 0;
        while (k < t->npkgs && pkg_key[k] != pkg) k++;
        if (k == t->npkgs) { pkg_key[k] = pkg; t->pkg_mask[k] = 0; t->npkgs++; }
        t->pkg_mask[k] |= 1ULL << i;
        for (int idx = 0; idx < 8; idx++) {
            char base[96], s[64];
            snprintf(base, sizeof(base), "/sys/devices/system/cpu/cpu%d/cache/index%d", i, idx);
            snprintf(p, sizeof(p), "%s/level", base);
            long level = rt_topo_read_long(p, -1);
            if (level < 0) break;
            snprintf(p, sizeof(p), "%s/type", base);
            uint32_t type = 0;
            if (rt_topo_read_str(p, s, sizeof(s))) type = !strcmp(s, "Data") ? 2u : !strcmp(s, "Instruction") ? 1u : 0u;
            snprintf(p, sizeof(p), "%s/shared_cpu_list", base);
            uint64_t mask = rt_topo_read_str(p, s, sizeof(s)) ? rt_topo_cpulist(s) : (1ULL << i);
            bool seen = false;
            for (int j = 0; j < t->ncaches; j++)
                if (t->cache[j].level == level && t->cache[j].type == type && t->cache[j].mask == mask) seen = true;
            if (seen || t->ncaches >= RT_TOPO_MAX) continue;
            snprintf(p, sizeof(p), "%s/size", base);
            long size = 0;
            if (rt_topo_read_str(p, s, sizeof(s))) {
                char *end; size = strtol(s, &end, 10);
                if (*end == 'K') size *= 1024; else if (*end == 'M') size *= 1024 * 1024;
            }
            snprintf(p, sizeof(p), "%s/coherency_line_size", base);
            long line = rt_topo_read_long(p, 64);
            snprintf(p, sizeof(p), "%s/ways_of_associativity", base);
            long ways = rt_topo_read_long(p, 0);
            t->cache[t->ncaches++] = (RtTopoCache){ (uint8_t)level, (uint8_t)(ways > 254 || ways == 0 ? 0xFF : ways),
                                                    (uint16_t)line, (uint32_t)size, type, mask };
        }
    }
#endif
}

static int rt_popcount64(uint64_t m) { int n = 0; while (m) { m &= m - 1; n++; } return n; }

/* Appends one SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX record (Relationship, Size, then the
   relationship's structure) when it fits; always counts its size. */
static void rt_slpi_put(uint8_t *buf, uint32_t cap, uint32_t *used, uint32_t rel, const uint8_t *body, uint32_t body_len) {
    uint32_t size = 8u + body_len;
    if (buf && *used + size <= cap) {
        memcpy(buf + *used, &rel, 4);
        memcpy(buf + *used + 4, &size, 4);
        memcpy(buf + *used + 8, body, body_len);
    }
    *used += size;
}

/* GetLogicalProcessorInformationEx(RelationshipType, Buffer, ReturnedLength): records for
   RelationProcessorCore (0), RelationNumaNode (1), RelationCache (2), RelationProcessorPackage
   (3), RelationGroup (4) or all of them (RelationAll, 0xFFFF); a buffer that is too small gets
   ERROR_INSUFFICIENT_BUFFER and the length needed. */
static uint64_t rt_win_get_lpi_ex(uint32_t rel, uint8_t *buf, uint32_t *len) {
    if (!len || (rel > 4u && rel != 0xFFFFu)) { g_last_error = 87; return 0; }
    RtTopo t;
    rt_topo_read(&t);
    uint64_t all = t.ncpu >= 64 ? ~0ULL : ((1ULL << t.ncpu) - 1);
    uint32_t cap = *len, used = 0;
    bool any = rel == 0xFFFFu;
    uint8_t b[80];
    if (any || rel == 0u) {
        for (int i = 0; i < t.ncores; i++) {
            memset(b, 0, sizeof(b));
            b[0] = rt_popcount64(t.core_mask[i]) > 1 ? 1u : 0u; /* LTP_PC_SMT */
            b[1] = t.core_class[i];                          /* EfficiencyClass */
            uint16_t one = 1; memcpy(b + 22, &one, 2);      /* GroupCount */
            memcpy(b + 24, &t.core_mask[i], 8);              /* GroupMask[0].Mask, Group 0 */
            rt_slpi_put(buf, cap, &used, 0u, b, 40);
        }
    }
    if (any || rel == 2u) {
        for (int i = 0; i < t.ncaches; i++) {
            const RtTopoCache *k = &t.cache[i];
            memset(b, 0, sizeof(b));
            b[0] = k->level; b[1] = k->assoc;
            memcpy(b + 2, &k->line, 2); memcpy(b + 4, &k->size, 4); memcpy(b + 8, &k->type, 4);
            uint16_t one = 1; memcpy(b + 30, &one, 2);      /* GroupCount */
            memcpy(b + 32, &k->mask, 8);
            rt_slpi_put(buf, cap, &used, 2u, b, 48);
        }
    }
    if (any || rel == 3u) {
        for (int i = 0; i < t.npkgs; i++) {
            memset(b, 0, sizeof(b));
            uint16_t one = 1; memcpy(b + 22, &one, 2);
            memcpy(b + 24, &t.pkg_mask[i], 8);
            rt_slpi_put(buf, cap, &used, 3u, b, 40);
        }
    }
    if (any || rel == 1u) {
        memset(b, 0, sizeof(b));                             /* NodeNumber 0 */
        uint16_t one = 1; memcpy(b + 22, &one, 2);
        memcpy(b + 24, &all, 8);
        rt_slpi_put(buf, cap, &used, 1u, b, 40);
    }
    if (any || rel == 4u) {
        memset(b, 0, sizeof(b));
        uint16_t one = 1; memcpy(b, &one, 2); memcpy(b + 2, &one, 2); /* Maximum/ActiveGroupCount */
        b[24] = (uint8_t)t.ncpu; b[25] = (uint8_t)t.ncpu;    /* Maximum/ActiveProcessorCount */
        memcpy(b + 64, &all, 8);                             /* ActiveProcessorMask */
        rt_slpi_put(buf, cap, &used, 4u, b, 72);
    }
    *len = used;
    if (!buf || used > cap) { g_last_error = 122; return 0; }
    return 1;
}
"##;

/// The event log. Emitted with the security glue (advapi32).
pub const GLUE_WINMISC_EVENTLOG_C: &str = r##"
/* --- RegisterEventSource, ReportEvent: the event log on syslog --- */
#include <syslog.h>
typedef struct { uint64_t magic; char source[128]; } RtEventSource;
#define RT_EVENT_SOURCE_MAGIC 0x5254455654535243ULL

/* RegisterEventSourceA(lpUNCServerName, lpSourceName). Only the local machine's log exists:
   another server is RPC_S_SERVER_UNAVAILABLE. */
static uint64_t rt_win_register_event_source(const char *server, const char *source) {
    if (server && *server) { g_last_error = 1722; return 0; }
    RtEventSource *s = (RtEventSource*)calloc(1, sizeof(RtEventSource));
    if (!s) { g_last_error = 8; return 0; }
    s->magic = RT_EVENT_SOURCE_MAGIC;
    snprintf(s->source, sizeof(s->source), "%s", source && *source ? source : "Application");
    return (uint64_t)(uintptr_t)s;
}

static uint64_t rt_win_deregister_event_source(uint64_t h) {
    RtEventSource *s = (RtEventSource*)(uintptr_t)h;
    if (!s || s->magic != RT_EVENT_SOURCE_MAGIC) { g_last_error = 6; return 0; }
    s->magic = 0;
    free(s);
    return 1;
}

/* ReportEventA(hEventLog, wType, wCategory, dwEventID, lpUserSid, wNumStrings, dwDataSize,
   lpStrings, lpRawData): one syslog message "<source>[<event id>]: <strings>" at the priority
   matching the event type. The raw data is not logged. */
static uint64_t rt_win_report_event(uint64_t h, uint32_t type, uint32_t id, uint32_t nstr, const uint64_t *strs) {
    RtEventSource *s = (RtEventSource*)(uintptr_t)h;
    if (!s || s->magic != RT_EVENT_SOURCE_MAGIC) { g_last_error = 6; return 0; }
    if (nstr && !strs) { g_last_error = 87; return 0; }
    char msg[2048];
    size_t o = 0;
    msg[0] = 0;
    for (uint32_t i = 0; i < nstr && o + 2 < sizeof(msg); i++) {
        const char *str = (const char*)(uintptr_t)strs[i];
        int w = snprintf(msg + o, sizeof(msg) - o, "%s%s", i ? " " : "", str ? str : "");
        if (w < 0) break;
        o += (size_t)w;
        if (o >= sizeof(msg)) o = sizeof(msg) - 1;
    }
    /* EVENTLOG_ERROR_TYPE 1, WARNING 2, INFORMATION 4, AUDIT_SUCCESS 8, AUDIT_FAILURE 16 */
    int prio = (type & 0x11u) ? LOG_ERR : (type & 0x2u) ? LOG_WARNING : LOG_INFO;
    syslog(LOG_USER | prio, "%s[%u]: %s", s->source, (unsigned)(id & 0xFFFFu), msg);
    return 1;
}
"##;

/// `DnsQuery_A` and `DnsFree`. Emitted with the Winsock glue.
pub const GLUE_WINMISC_DNS_C: &str = r##"
/* --- DnsQuery_A over getaddrinfo --- */
/* DNS_RECORDA on x64: pNext 0, pName 8, wType 16, wDataLength 18, Flags 20, dwTtl 24,
   dwReserved 28, Data 32 (IP4_ADDRESS or IP6_ADDRESS). The name is stored after the record and
   the whole list is freed by DnsFree(list, DnsFreeRecordList). */
#define RT_DNS_REC_SIZE 64u
/* Query options getaddrinfo can honor, because they only relax what the answer may come from:
   ACCEPT_TRUNCATED_RESPONSE, BYPASS_CACHE, NO_NETBT, NO_MULTICAST, TREAT_AS_FQDN, ADDRCONFIG,
   DONT_RESET_TTL_VALUES, DISABLE_IDN_ENCODING and APPEND_MULTILABEL. The others (no hosts
   file, wire or cache only, TCP only, no recursion, DNSSEC, the raw message) ask for a source
   or a transport the host resolver doesn't let a caller pick, so they fail with
   ERROR_NOT_SUPPORTED instead of answering from the wrong place. */
#define RT_DNS_HONORED_OPTIONS (0x1u | 0x8u | 0x80u | 0x800u | 0x1000u | 0x2000u | 0x100000u | 0x200000u | 0x800000u)
static uint32_t rt_dns_query_a(const char *name, uint32_t type, uint32_t options, uint64_t *out) {
    if (!name || !out) return 87u;
    *out = 0;
    if (options & ~RT_DNS_HONORED_OPTIONS) return 50u;
    /* shortcut: only A (1) and AAAA (28) records come from the host resolver, through
       getaddrinfo, with a TTL of 0. Other types (MX, TXT, SRV) need res_query and libresolv;
       until then they fail with ERROR_NOT_SUPPORTED. */
    if (type != 1u && type != 28u) return 50u;
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = type == 1u ? AF_INET : AF_INET6;
    hints.ai_socktype = SOCK_STREAM;
    if (options & 0x2000u) hints.ai_flags |= AI_ADDRCONFIG; /* DNS_QUERY_ADDRCONFIG */
    int rc = getaddrinfo(name, NULL, &hints, &res);
    if (rc != 0) {
        if (rc == EAI_NONAME) return 9003u;   /* DNS_ERROR_RCODE_NAME_ERROR */
#ifdef EAI_NODATA
        if (rc == EAI_NODATA) return 9501u;   /* DNS_INFO_NO_RECORDS */
#endif
        if (rc == EAI_AGAIN) return 9002u;    /* DNS_ERROR_RCODE_SERVER_FAILURE */
        if (rc == EAI_MEMORY) return 14u;     /* ERROR_OUTOFMEMORY */
        return 9501u;
    }
    size_t nlen = strlen(name) + 1;
    uint8_t *head = NULL, *tail = NULL;
    for (struct addrinfo *a = res; a; a = a->ai_next) {
        if (a->ai_family != hints.ai_family) continue;
        uint8_t *r = (uint8_t*)calloc(1, RT_DNS_REC_SIZE + nlen);
        if (!r) break;
        char *rn = (char*)(r + RT_DNS_REC_SIZE);
        memcpy(rn, name, nlen);
        uint64_t np = (uint64_t)(uintptr_t)rn;
        memcpy(r + 8, &np, 8);
        uint16_t t16 = (uint16_t)type, dl = type == 1u ? 4u : 16u;
        memcpy(r + 16, &t16, 2);
        memcpy(r + 18, &dl, 2);
        uint32_t flags = 1u | (3u << 3); /* DnsSectionAnswer, DnsCharSetAnsi */
        memcpy(r + 20, &flags, 4);
        if (type == 1u) memcpy(r + 32, &((struct sockaddr_in*)(void*)a->ai_addr)->sin_addr, 4);
        else memcpy(r + 32, &((struct sockaddr_in6*)(void*)a->ai_addr)->sin6_addr, 16);
        if (tail) { uint64_t p = (uint64_t)(uintptr_t)r; memcpy(tail, &p, 8); } else head = r;
        tail = r;
    }
    freeaddrinfo(res);
    if (!head) return 9501u;
    *out = (uint64_t)(uintptr_t)head;
    return 0;
}

/* DnsFree(pData, FreeType): DnsFreeFlat (0) frees one block, DnsFreeRecordList (1) a list. */
static void rt_dns_free(uint64_t p, uint32_t type) {
    while (p) {
        uint64_t next = 0;
        if (type == 1u) memcpy(&next, (void*)(uintptr_t)p, 8);
        free((void*)(uintptr_t)p);
        p = next;
    }
}
"##;

/// Lowering bodies.
pub fn api_body(sym: &str) -> Option<&'static str> {
    Some(match sym {
        // SetFileValidData(hFile, ValidDataLength) needs SE_MANAGE_VOLUME_NAME, which the
        // token never holds (as for a normal Windows user).
        "rt_api_set_file_valid_data" => {
            "if (rt_handle_to_fd(c->rcx) < 0) { g_last_error = 6; c->rax = 0; } else { g_last_error = 1314; c->rax = 0; } /* ERROR_PRIVILEGE_NOT_HELD */"
        }
        // GetIpForwardTable2(Family, Table). shortcut: no routing table reader exists (a routing
        // socket dump on macOS, /proc/net/route on Linux), so this reports ERROR_NOT_SUPPORTED.
        "rt_api_get_ip_forward_table2" => "if (c->rdx) wr64(c->rdx, 0); c->rax = 50u;",
        "rt_api_get_adapters_addresses" => {
            "c->rax = rt_win_get_adapters_addresses((int32_t)c->rcx, (uint32_t)c->rdx, (uint8_t*)(uintptr_t)c->r9, (uint32_t*)(uintptr_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_get_unicast_ip_address_table" => {
            "c->rax = rt_win_get_unicast_table((int32_t)(uint16_t)c->rcx, (uint8_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_get_best_route2" => {
            "c->rax = rt_win_get_best_route2((const uint64_t*)(uintptr_t)c->rcx, (uint32_t)c->rdx, (const uint8_t*)(uintptr_t)c->r8, (const uint8_t*)(uintptr_t)c->r9, (uint8_t*)(uintptr_t)rd64(c->rsp + 0x28), (uint8_t*)(uintptr_t)rd64(c->rsp + 0x30));"
        }
        "rt_api_notify_route_change2" => {
            "c->rax = rt_win_notify_route_change2((int32_t)(uint16_t)c->rcx, c->rdx, c->r8, (uint8_t)c->r9, rd64(c->rsp + 0x20));"
        }
        "rt_api_cancel_mib_change_notify2" => "c->rax = rt_win_cancel_mib_notify2(c->rcx);",
        "rt_api_queue_user_work_item" => "c->rax = rt_win_queue_user_work_item(c->rcx, c->rdx);",
        "rt_api_register_wait_for_single_object" => {
            "c->rax = rt_win_register_wait(c->rcx, c->rdx, c->r8, c->r9, (uint32_t)rd64(c->rsp + 0x20), (uint32_t)rd64(c->rsp + 0x28));"
        }
        "rt_api_unregister_wait" => "c->rax = rt_win_unregister_wait(c->rcx);",
        "rt_api_get_logical_processor_information_ex" => {
            "c->rax = rt_win_get_lpi_ex((uint32_t)c->rcx, (uint8_t*)(uintptr_t)c->rdx, (uint32_t*)(uintptr_t)c->r8);"
        }
        "rt_api_register_event_source_a" => {
            "c->rax = rt_win_register_event_source((const char*)(uintptr_t)c->rcx, (const char*)(uintptr_t)c->rdx);"
        }
        "rt_api_deregister_event_source" => "c->rax = rt_win_deregister_event_source(c->rcx);",
        "rt_api_report_event_a" => {
            "c->rax = rt_win_report_event(c->rcx, (uint16_t)c->rdx, (uint32_t)c->r9, (uint16_t)rd64(c->rsp + 0x28), (const uint64_t*)(uintptr_t)rd64(c->rsp + 0x38));"
        }
        "rt_api_dns_query_a" => {
            "c->rax = rt_dns_query_a((const char*)(uintptr_t)c->rcx, (uint16_t)c->rdx, (uint32_t)c->r8, (uint64_t*)(uintptr_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_dns_free" => "rt_dns_free(c->rcx, (uint32_t)c->rdx);",
        // GetModuleHandleExA(dwFlags, lpModuleName, phModule): with
        // GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS (4) the name is an address in the module.
        "rt_api_get_module_handle_ex_a" => {
            "uint16_t _w[520]; const uint16_t *_n = (const uint16_t*)(uintptr_t)c->rdx; \
             if (c->rdx && !((uint32_t)c->rcx & 4u)) { if (!rt_utf8_to_utf16_n((const char*)(uintptr_t)c->rdx, -1, _w, 520)) { g_last_error = 206; c->rax = 0; return; } _n = _w; } \
             c->rax = rt_win_get_module_handle_ex_w((uint32_t)c->rcx, _n, (uint64_t*)(uintptr_t)c->r8);"
        }
        // CreateDirectoryExW(lpTemplateDirectory, lpNewDirectory, lpSecurityAttributes): the
        // template must exist. shortcut: its attributes (compression, encryption) are not
        // copied; the host has no equivalents for most of them.
        "rt_api_create_directory_ex_w" => {
            "char _t[2048], _m[2048]; if (!c->rcx || !rt_utf16_to_utf8((const uint16_t*)(uintptr_t)c->rcx, _t, sizeof(_t)) || !rt_map_win_path(_t, _m, sizeof(_m))) { g_last_error = 3; c->rax = 0; return; } \
             struct stat _st; if (stat(_m, &_st) != 0 || !S_ISDIR(_st.st_mode)) { g_last_error = 3; c->rax = 0; return; } \
             c->rax = rt_win_create_directory_w((const uint16_t*)(uintptr_t)c->rdx);"
        }
        // CreateFile2(lpFileName, dwDesiredAccess, dwShareMode, dwCreationDisposition,
        // pCreateExParams): CreateFileW with the attributes and flags of the extended
        // parameters (dwSize, dwFileAttributes, dwFileFlags, ...).
        "rt_api_create_file2" => {
            "uint32_t _fa = 0; uint64_t _p = rd64(c->rsp + 0x20); \
             if (_p) { if (rd32(_p) < 24u) { g_last_error = 87; c->rax = ~0ULL; return; } _fa = rd32(_p + 4) | rd32(_p + 8); } \
             c->rax = rt_win_create_file_ex_w((const uint16_t*)(uintptr_t)c->rcx, (uint32_t)c->rdx, (uint32_t)c->r8, (uint32_t)c->r9, _fa); \
             /* lpSecurityAttributes at 16; its bInheritHandle at 16, as CreateFileW reads it */ \
             if (_p && rd64(_p + 16) && rd32(rd64(_p + 16) + 16) && rt_handle_to_fd(c->rax) >= 0) rt_fd_set_inherit(rt_handle_to_fd(c->rax), true);"
        }
        // HeapQueryInformation(HeapHandle, HeapInformationClass, HeapInformation,
        // HeapInformationLength, ReturnLength): HeapCompatibilityInformation (0) is 2, the
        // low-fragmentation heap every Windows heap uses. The other classes can only be set.
        "rt_api_heap_query_information" => {
            "if ((uint32_t)c->rdx != 0u) { g_last_error = 87; c->rax = 0; return; } if (rd64(c->rsp + 0x20)) wr64(rd64(c->rsp + 0x20), 4); \
             if (!c->r8 || (uint64_t)c->r9 < 4u) { g_last_error = 122; c->rax = 0; return; } wr32(c->r8, 2u); c->rax = 1;"
        }
        // GetSecurityDescriptorGroup(pSecurityDescriptor, pGroup, lpbGroupDefaulted).
        "rt_api_get_security_descriptor_group" => {
            "const uint8_t *_sd = (const uint8_t*)(uintptr_t)c->rcx; if (!_sd || _sd[0] != 1 || !c->rdx) { g_last_error = 1338; c->rax = 0; } else { wr64(c->rdx, rt_sd_field(_sd, 1)); if (c->r8) wr32(c->r8, (rd16(c->rcx + 2) & 2u) ? 1 : 0); c->rax = 1; }"
        }
        // RegLoadMUIStringW(hKey, pszValue, pszOutBuf, cbOutBuf, pcbData, Flags, pszDirectory):
        // a REG_SZ or REG_EXPAND_SZ value. shortcut: an indirect "@file,-id" string would load
        // the string resource of that DLL, which isn't loaded here: ERROR_FILE_NOT_FOUND.
        "rt_api_reg_load_mui_string_w" => {
            "c->rax = rt_win_reg_load_mui_string_w(c->rcx, (const uint16_t*)(uintptr_t)c->rdx, (uint16_t*)(uintptr_t)c->r8, (uint32_t)c->r9, (uint32_t*)(uintptr_t)rd64(c->rsp + 0x20), (uint32_t)rd64(c->rsp + 0x28));"
        }
        _ => return None,
    })
}

/// `RegLoadMUIStringW` over the registry glue. Emitted with it.
pub const GLUE_WINMISC_REGISTRY_C: &str = r##"
static uint32_t rt_win_reg_load_mui_string_w(uint64_t hkey, const uint16_t *value, uint16_t *out, uint32_t cb_out, uint32_t *cb_data, uint32_t flags) {
    if (flags & ~1u) return 87u;
    if ((flags & 1u) && cb_data) return 87u; /* REG_MUI_STRING_TRUNCATE takes no pcbData */
    if (cb_out & 1u) return 87u;
    uint32_t type = 0, cb = 0;
    uint32_t rc = (uint32_t)rt_win_reg_query_value_w(hkey, value, &type, NULL, &cb);
    if (rc != 0) return rc;
    if (type != 1u && type != 2u) return 2u; /* not REG_SZ or REG_EXPAND_SZ */
    uint16_t *s = (uint16_t*)calloc(1, (size_t)cb + 2);
    if (!s) return 14u;
    rc = (uint32_t)rt_win_reg_query_value_w(hkey, value, &type, (uint8_t*)s, &cb);
    if (rc != 0) { free(s); return rc; }
    if (s[0] == '@') { free(s); return 2u; }
    size_t n = 0;
    while (n < cb / 2u && s[n]) n++;
    uint32_t need = (uint32_t)(n + 1) * 2u;
    if (cb_data) *cb_data = need;
    if (!out || cb_out < need) {
        if ((flags & 1u) && out && cb_out >= 2u) {
            size_t k = cb_out / 2u - 1u;
            memcpy(out, s, k * 2u); out[k] = 0;
            free(s);
            return 0;
        }
        free(s);
        return 234u; /* ERROR_MORE_DATA */
    }
    memcpy(out, s, n * 2u); out[n] = 0;
    free(s);
    return 0;
}
"##;
