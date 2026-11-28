/* ============== vcruntime's language handlers (x64 and ARM64 guests) ==============
   /MD apps import these from vcruntime140.dll (and vcruntime140_1.dll for __CxxFrameHandler4);
   /MT apps and MinGW apps carry their own as guest code, which runs on the primitives above.
   The data structures are MSVC's (ehdata.h, ehdata4.h): scope tables for __try, FuncInfo for
   C++ (magic 0x19930520-22) and its compressed FuncInfo4 form, ThrowInfo for throw. Guest code
   these handlers call (filters, __finally blocks, catch funclets, destructors) runs through
   rt_eh_call, so an exception leaving it unwinds into the frame that was being handled. */

#define RT_EH_EXECUTE_HANDLER 1

/* Calls a funclet of a frame (a filter, __finally block, catch block or unwind action) with
   (a0, frame). ARM64 funclets run with the frame's nonvolatile registers and get its fp as the
   frame argument, as ntdll and vcruntime call them there. */
static uint64_t rt_eh_call_funclet(CpuState *c, uint64_t fn, uint64_t a0, uint64_t frame, const uint64_t *nonvol,
                                   const RtCtx *self, int cxx_terminates) {
    RtEhCall k;
    memset(&k, 0, sizeof(k));
    k.kind = RT_EH_CALL_PLAIN;
    k.ctx = self;
    k.nonvol = nonvol;
    k.cxx_terminates = cxx_terminates;
#ifdef RT_ARCH_ARM64
    if (nonvol) frame = nonvol[10];
#endif
    return rt_eh_call(c, fn, a0, frame, 0, 0, &k);
}
/* The pc of the frame a language handler looks up scopes and states with: on ARM64 a return
   address stands for its call instruction. */
static uint64_t rt_eh_control_pc(const RtDispCtx *d) {
#ifdef RT_ARCH_ARM64
    return d->ControlPc - (d->ControlPcIsUnwound ? 4u : 0u);
#else
    return d->ControlPc;
#endif
}

/* __C_specific_handler(rec, frame, ctx, dispatch): __try/__except/__finally. */
static uint32_t rt_eh_c_specific(CpuState *c, uint64_t here, RtExcRec *rec, uint64_t frame, RtCtx *ctx, RtDispCtx *d) {
    _Alignas(16) RtCtx self;
    rt_eh_capture(c, here, &self);
    uint64_t base = d->ImageBase, table = d->HandlerData;
    uint32_t count = rd32(table);
    uint64_t pc = rt_eh_control_pc(d) - base;
    const uint64_t *nonvol = RT_EH_D_NONVOL(d);
    if (!(rec->ExceptionFlags & (RT_EH_UNWINDING | RT_EH_EXIT_UNWIND))) {
        for (uint32_t i = d->ScopeIndex; i < count; i++) {
            uint64_t e = table + 4 + 16u * (uint64_t)i;
            uint32_t begin = rd32(e), end = rd32(e + 4), handler = rd32(e + 8), target = rd32(e + 12);
            if (pc < begin || pc >= end || target == 0) continue;
            int32_t verdict = RT_EH_EXECUTE_HANDLER;
            if (handler != RT_EH_EXECUTE_HANDLER) {
                uint64_t ptrs[2] = { RT_P2U(rec), RT_P2U(ctx) };
                verdict = (int32_t)(uint32_t)rt_eh_call_funclet(c, base + handler, RT_P2U(ptrs), frame, nonvol, &self, 0);
            }
            if (verdict < 0) return RT_EXC_CONTINUE_EXECUTION;
            if (verdict > 0) {
                /* The __except block runs with the exception code in eax (x0). */
                rt_eh_unwind_ex(c, here, frame, base + target, rec, rec->ExceptionCode, RT_U2P(RtCtx, d->ContextRecord), d->HistoryTable);
            }
        }
        return RT_EXC_CONTINUE_SEARCH;
    }
    uint64_t target_pc = d->TargetIp - base;
    for (uint32_t i = d->ScopeIndex; i < count; i++) {
        uint64_t e = table + 4 + 16u * (uint64_t)i;
        uint32_t begin = rd32(e), end = rd32(e + 4), handler = rd32(e + 8), target = rd32(e + 12);
        if (pc < begin || pc >= end) continue;
        if (rec->ExceptionFlags & RT_EH_TARGET_UNWIND) {
            /* Unwinding to a label inside this scope (a local unwind), or to this scope's own
               __except block: the scopes from here on enclose the target and stay. */
            if (target_pc >= begin && target_pc < end) break;
            if (target != 0 && target_pc == target) break;
        }
        if (target != 0) continue;
        d->ScopeIndex = i + 1;
        rt_eh_call_funclet(c, base + handler, 1, frame, nonvol, &self, 0);
    }
    return RT_EXC_CONTINUE_SEARCH;
}

/* ---- C++: __CxxFrameHandler3 (FuncInfo) and __CxxFrameHandler4 (FuncInfo4) ----
   Both formats are read into one RtCxxInfo; the handler works on that. */
#define RT_EH_MAGIC1 0x19930520u
#define RT_EH_MAGIC2 0x19930521u
#define RT_EH_MAGIC3 0x19930522u
#define RT_EH_PURE_MAGIC 0x01994000u
#define RT_FI_EHS 1u
#define RT_FI_NOEXCEPT 4u
#define RT_HT_CONST 0x1u
#define RT_HT_VOLATILE 0x2u
#define RT_HT_UNALIGNED 0x4u
#define RT_HT_REFERENCE 0x8u
#define RT_HT_STD_DOTDOT 0x40u
#define RT_CT_SIMPLE 0x1u
#define RT_CT_BYREF_ONLY 0x2u
#define RT_CT_HAS_VB 0x4u
#define RT_TI_CONST 0x1u
#define RT_TI_VOLATILE 0x2u
#define RT_TI_UNALIGNED 0x4u
/* The marker in ExceptionInformation[8] of the consolidation records this handler makes. */
#define RT_EH_CONSOLIDATE_MARK 0x52544548u

/* An unwind map entry: the state to continue at and what leaving this state runs. */
enum { RT_UW_NONE, RT_UW_DTOR_OBJ, RT_UW_DTOR_PTR, RT_UW_FUNCLET };
typedef struct { int32_t to_state; uint32_t type, action; int32_t object; } RtCxxUw;
/* A catch handler. `handler` is the funclet's RVA; `cont` the continuation RVAs FuncInfo4 can
   keep for it (the funclet then returns an index into them). */
typedef struct { uint32_t adjectives, type, handler, ncont, cont[2]; int32_t catch_obj, disp_frame; } RtCxxHt;
typedef struct { int32_t low, high, catch_high; uint32_t nh; RtCxxHt *h; } RtCxxTry;
typedef struct RtCxxInfo {
    struct RtCxxInfo *next;
    uint64_t fi;                /* the FuncInfo or FuncInfo4 */
    uint32_t fn_begin;          /* the function (or funclet) RVA it was read for: FuncInfo4 IPs are relative */
    int fh4;
    uint32_t ehflags;           /* RT_FI_EHS, RT_FI_NOEXCEPT */
    int32_t max_state;
    RtCxxUw *uw;
    uint32_t ntry;
    RtCxxTry *tries;
    uint32_t nip;
    uint32_t *ip;               /* ascending RVAs and the state from each one on */
    int32_t *ip_state;
    int32_t unwind_help;        /* FuncInfo: the state slot's offset from the establisher frame, 0 for none */
    int is_catch;               /* FuncInfo4 of a catch funclet: the parent frame is at catch_disp_frame */
    int32_t catch_disp_frame;
} RtCxxInfo;
static RtCxxInfo *g_cxx_infos = NULL;
static pthread_mutex_t g_cxx_infos_mu = PTHREAD_MUTEX_INITIALIZER;

static void *rt_cxx_alloc(size_t n, size_t size) {
    void *p = calloc(n ? n : 1, size);
    if (!p) rt_trap("out of memory reading C++ exception tables");
    return p;
}

/* FuncInfo (ehdata.h), image-relative. */
static RtCxxInfo *rt_cxx_read_fh3(uint64_t base, uint64_t fi) {
    uint32_t magic = rd32(fi);
    if (magic < RT_EH_MAGIC1 || magic > RT_EH_MAGIC3) return NULL;
    RtCxxInfo *ci = (RtCxxInfo *)rt_cxx_alloc(1, sizeof(RtCxxInfo));
    ci->ehflags = magic >= RT_EH_MAGIC3 ? rd32(fi + 36) : 0;
    ci->max_state = (int32_t)rd32(fi + 4);
    if (ci->max_state < 0) ci->max_state = 0;
    uint64_t umap = base + rd32(fi + 8);
    ci->uw = (RtCxxUw *)rt_cxx_alloc((size_t)ci->max_state, sizeof(RtCxxUw));
    for (int32_t s = 0; s < ci->max_state; s++) {
        ci->uw[s].to_state = (int32_t)rd32(umap + 8u * (uint64_t)s);
        ci->uw[s].action = rd32(umap + 8u * (uint64_t)s + 4);
        ci->uw[s].type = ci->uw[s].action ? RT_UW_FUNCLET : RT_UW_NONE;
    }
    ci->ntry = rd32(fi + 12);
    uint64_t tmap = base + rd32(fi + 16);
    ci->tries = (RtCxxTry *)rt_cxx_alloc(ci->ntry, sizeof(RtCxxTry));
    for (uint32_t t = 0; t < ci->ntry; t++) {
        uint64_t te = tmap + 20u * t;
        RtCxxTry *tr = &ci->tries[t];
        tr->low = (int32_t)rd32(te);
        tr->high = (int32_t)rd32(te + 4);
        tr->catch_high = (int32_t)rd32(te + 8);
        tr->nh = rd32(te + 12);
        uint64_t hs = base + rd32(te + 16);
        tr->h = (RtCxxHt *)rt_cxx_alloc(tr->nh, sizeof(RtCxxHt));
        for (uint32_t h = 0; h < tr->nh; h++) {
            uint64_t he = hs + 20u * h;
            tr->h[h].adjectives = rd32(he);
            tr->h[h].type = rd32(he + 4);
            tr->h[h].catch_obj = (int32_t)rd32(he + 8);
            tr->h[h].handler = rd32(he + 12);
            tr->h[h].disp_frame = (int32_t)rd32(he + 16);
        }
    }
    ci->nip = rd32(fi + 20);
    uint64_t map = base + rd32(fi + 24);
    ci->ip = (uint32_t *)rt_cxx_alloc(ci->nip, sizeof(uint32_t));
    ci->ip_state = (int32_t *)rt_cxx_alloc(ci->nip, sizeof(int32_t));
    for (uint32_t i = 0; i < ci->nip; i++) {
        ci->ip[i] = rd32(map + 8u * i);
        ci->ip_state[i] = (int32_t)rd32(map + 8u * i + 4);
    }
    ci->unwind_help = (int32_t)rd32(fi + 28);
    return ci;
}

/* FuncInfo4's compressed unsigned: the low bits of the first byte give the length (1 to 5
   bytes); the value is the little-endian number above them (vcruntime's ReadUnsigned). */
static uint32_t rt_fh4_uint(uint64_t *p) {
    uint8_t first = rd8(*p);
    unsigned len = (first & 0x0f) == 0x0f ? 5 : (first & 1) == 0 ? 1 : (first & 3) == 1 ? 2 : (first & 7) == 3 ? 3 : 4;
    uint32_t v;
    if (len == 5) {
        v = rd32(*p + 1);
    } else {
        uint64_t raw = 0;
        for (unsigned i = 0; i < len; i++) raw |= (uint64_t)rd8(*p + i) << (8 * i);
        v = (uint32_t)(raw >> len);
    }
    *p += len;
    return v;
}
static int32_t rt_fh4_int(uint64_t *p) {
    int32_t v = (int32_t)rd32(*p);
    *p += 4;
    return v;
}

/* FuncInfo4 (ehdata4.h): a header byte, then the fields it announces. */
static RtCxxInfo *rt_cxx_read_fh4(uint64_t base, uint64_t fi, uint32_t fn_begin) {
    uint64_t p = fi;
    uint8_t header = rd8(p++);
    RtCxxInfo *ci = (RtCxxInfo *)rt_cxx_alloc(1, sizeof(RtCxxInfo));
    ci->fh4 = 1;
    ci->fn_begin = fn_begin;
    ci->is_catch = header & 0x01;
    if (header & 0x20) ci->ehflags |= RT_FI_EHS;
    if (header & 0x40) ci->ehflags |= RT_FI_NOEXCEPT;
    if (header & 0x04) rt_fh4_uint(&p); /* BBT flags */
    uint32_t umap_rva = (header & 0x08) ? (uint32_t)rt_fh4_int(&p) : 0;
    uint32_t tmap_rva = (header & 0x10) ? (uint32_t)rt_fh4_int(&p) : 0;
    uint32_t ipmap_rva = (uint32_t)rt_fh4_int(&p);
    if (ci->is_catch) ci->catch_disp_frame = (int32_t)rt_fh4_uint(&p);

    /* The unwind map: entries of { next offset << 2 | type, action, object }. An entry's next
       state is the entry `next offset` bytes before it; none before the first one is -1. */
    if (umap_rva) {
        uint64_t q = base + umap_rva;
        uint32_t n = rt_fh4_uint(&q);
        uint64_t start = q;
        uint32_t *at = (uint32_t *)rt_cxx_alloc(n, sizeof(uint32_t));
        uint32_t *next = (uint32_t *)rt_cxx_alloc(n, sizeof(uint32_t));
        ci->max_state = (int32_t)n;
        ci->uw = (RtCxxUw *)rt_cxx_alloc(n, sizeof(RtCxxUw));
        for (uint32_t s = 0; s < n; s++) {
            at[s] = (uint32_t)(q - start);
            uint32_t v = rt_fh4_uint(&q);
            next[s] = v >> 2;
            ci->uw[s].type = v & 3u;
            if (ci->uw[s].type != RT_UW_NONE) ci->uw[s].action = (uint32_t)rt_fh4_int(&q);
            if (ci->uw[s].type == RT_UW_DTOR_OBJ || ci->uw[s].type == RT_UW_DTOR_PTR) ci->uw[s].object = (int32_t)rt_fh4_uint(&q);
        }
        for (uint32_t s = 0; s < n; s++) {
            ci->uw[s].to_state = -1;
            if (next[s] > at[s]) continue;
            uint32_t target = at[s] - next[s];
            for (uint32_t t = 0; t < s; t++)
                if (at[t] == target) { ci->uw[s].to_state = (int32_t)t; break; }
        }
        free(at);
        free(next);
    }

    if (tmap_rva) {
        uint64_t q = base + tmap_rva;
        ci->ntry = rt_fh4_uint(&q);
        ci->tries = (RtCxxTry *)rt_cxx_alloc(ci->ntry, sizeof(RtCxxTry));
        for (uint32_t t = 0; t < ci->ntry; t++) {
            RtCxxTry *tr = &ci->tries[t];
            tr->low = (int32_t)rt_fh4_uint(&q);
            tr->high = (int32_t)rt_fh4_uint(&q);
            tr->catch_high = (int32_t)rt_fh4_uint(&q);
            uint64_t h = base + (uint32_t)rt_fh4_int(&q);
            tr->nh = rt_fh4_uint(&h);
            tr->h = (RtCxxHt *)rt_cxx_alloc(tr->nh, sizeof(RtCxxHt));
            for (uint32_t i = 0; i < tr->nh; i++) {
                RtCxxHt *ht = &tr->h[i];
                uint8_t hh = rd8(h++);
                if (hh & 0x01) ht->adjectives = rt_fh4_uint(&h);
                if (hh & 0x02) ht->type = (uint32_t)rt_fh4_int(&h);
                if (hh & 0x04) ht->catch_obj = (int32_t)rt_fh4_uint(&h);
                ht->handler = (uint32_t)rt_fh4_int(&h);
                ht->ncont = (hh >> 4) & 3u;
                if (ht->ncont > 2) ht->ncont = 2;
                for (uint32_t k = 0; k < ht->ncont; k++)
                    ht->cont[k] = (hh & 0x08) ? (uint32_t)rt_fh4_int(&h) : fn_begin + rt_fh4_uint(&h);
            }
        }
    }

    /* The IP map: entries of { IP delta, state + 1 }, IPs relative to the function. Separated
       code has a table of { segment RVA, IP map } instead.
       shortcut: ARM64 deltas are read in bytes, as x64's are (checked against MSVC's x64
       tables only); confirm with an MSVC-built ARM64 /MD binary when one is at hand. */
    uint64_t q = base + ipmap_rva;
    uint32_t ip_base = fn_begin;
    if (header & 0x02) {
        uint32_t nseg = rt_fh4_uint(&q);
        uint64_t seg = q, found = 0;
        for (uint32_t i = 0; i < nseg && !found; i++) {
            if (rd32(seg + 8u * i) == fn_begin) found = base + rd32(seg + 8u * i + 4);
        }
        if (!found) return ci;
        q = found;
    }
    ci->nip = rt_fh4_uint(&q);
    ci->ip = (uint32_t *)rt_cxx_alloc(ci->nip, sizeof(uint32_t));
    ci->ip_state = (int32_t *)rt_cxx_alloc(ci->nip, sizeof(int32_t));
    uint32_t ip = ip_base;
    for (uint32_t i = 0; i < ci->nip; i++) {
        ip += rt_fh4_uint(&q);
        ci->ip[i] = ip;
        ci->ip_state[i] = (int32_t)rt_fh4_uint(&q) - 1;
    }
    return ci;
}

/* The decoded FuncInfo (fh4 = 0) or FuncInfo4 at `fi`, read once and kept. */
static const RtCxxInfo *rt_cxx_info(uint64_t base, uint64_t fi, uint32_t fn_begin, int fh4) {
    pthread_mutex_lock(&g_cxx_infos_mu);
    RtCxxInfo *ci = g_cxx_infos;
    while (ci && !(ci->fi == fi && ci->fh4 == fh4 && (!fh4 || ci->fn_begin == fn_begin))) ci = ci->next;
    if (!ci) {
        ci = fh4 ? rt_cxx_read_fh4(base, fi, fn_begin) : rt_cxx_read_fh3(base, fi);
        if (ci) {
            ci->fi = fi;
            ci->fn_begin = fn_begin;
            ci->next = g_cxx_infos;
            g_cxx_infos = ci;
        }
    }
    pthread_mutex_unlock(&g_cxx_infos_mu);
    return ci;
}

static int rt_eh_is_cxx(const RtExcRec *rec) {
    if (rec->ExceptionCode != RT_CXX_EXCEPTION || rec->NumberParameters < 3) return 0;
    uint64_t m = rec->ExceptionInformation[0];
    return m == RT_EH_MAGIC1 || m == RT_EH_MAGIC2 || m == RT_EH_MAGIC3 || m == RT_EH_PURE_MAGIC;
}

/* A catch block running on this thread: the exception it caught and where its try lives. */
typedef struct RtCxxCatch {
    struct RtCxxCatch *outer;
    uint64_t establisher, func_info;
    uint64_t funclet;  /* the catch funclet's address */
    const RtEhCall *call; /* the call running it: its stack pointer is the funclet's frame */
    uint32_t try_index;
    RtExcRec *rec;    /* the C++ exception being handled (for `throw;`) */
    RtCtx *ctx;       /* its context (__current_exception_context) */
    uint64_t saved_exc, saved_ctx; /* the CRT's current exception before this catch began */
    uint64_t nonvol[11]; /* ARM64: the parent frame's x19-x28 and fp, which the catch block runs with */
} RtCxxCatch;
static _Thread_local RtCxxCatch *g_cxx_catches = NULL;
static _Thread_local int g_cxx_uncaught = 0;

static void rt_eh_cxx_type_name(const RtExcRec *rec, char *out, size_t n) {
    snprintf(out, n, "unknown type");
    if (!rt_eh_is_cxx(rec)) return;
    uint64_t ti = rec->ExceptionInformation[2];
    uint64_t base = rec->NumberParameters >= 4 ? rec->ExceptionInformation[3] : 0;
    if (!ti || !base || !rd32(ti + 12)) return;
    uint64_t cta = base + rd32(ti + 12);
    if ((int32_t)rd32(cta) <= 0) return;
    uint64_t ct = base + rd32(cta + 4);
    uint32_t td = rd32(ct + 4);
    if (!td) return;
    const char *mangled = (const char *)(uintptr_t)(base + td + 16);
#ifdef RT_CRT_GLUE
    char *nice = rt_crt_undecorate_type(mangled);
    if (nice) { snprintf(out, n, "%s", nice); free(nice); return; }
#endif
    snprintf(out, n, "%s", mangled);
}

/* std::terminate: vcruntime's terminate() with the CRT, else what it ends in (abort). */
static void rt_eh_cxx_terminate(CpuState *c) {
    (void)c;
    fflush(stdout);
    fprintf(stderr, "terminate() called\n");
#ifdef RT_CRT_GLUE
    rt_crt_abort(c);
#endif
    rt_run_exit_hook();
    _exit(3);
}

static int rt_cxx_state_from_ip(const RtCxxInfo *ci, uint64_t rva) {
    int state = -1;
    for (uint32_t i = 0; i < ci->nip; i++) {
        if (rva < ci->ip[i]) break;
        state = ci->ip_state[i];
    }
    return state;
}

/* The function frame a catch funclet works on. On x64 funclets keep the parent's establisher
   frame at dispFrame of their own; on ARM64 (no such slot) it is the frame of the running catch
   this funclet is. *in_try gets the try block whose catch the funclet is, or -1, and *nonvol
   the registers that frame's funclets run with. */
static uint64_t rt_cxx_establisher(uint64_t frame, const RtDispCtx *d, const RtCxxInfo *ci, int *in_try,
                                   const uint64_t **nonvol) {
    uint64_t base = d->ImageBase;
    int state = rt_cxx_state_from_ip(ci, rt_eh_control_pc(d) - base);
    uint32_t begin = d->FunctionEntry ? rd32(d->FunctionEntry) : 0;
    *in_try = -1;
    *nonvol = RT_EH_D_NONVOL(d);
    for (uint32_t i = ci->ntry; i > 0; i--) {
        const RtCxxTry *t = &ci->tries[i - 1];
        if (state <= t->high || state > t->catch_high) continue;
        for (uint32_t h = 0; h < t->nh; h++) {
            if (t->h[h].handler != begin) continue;
            *in_try = (int)(i - 1);
#ifdef RT_ARCH_ARM64
            for (RtCxxCatch *cc = g_cxx_catches; cc; cc = cc->outer) {
                /* Recursion runs the same funclet for several frames: the call that
                   runs this one is the one whose stack pointer is its frame. */
                if (cc->funclet == base + begin && cc->call && cc->call->ret_sp == frame) {
                    *nonvol = cc->nonvol;
                    return cc->establisher;
                }
            }
            return frame;
#else
            return rd64(frame + (uint64_t)(int64_t)(ci->is_catch ? ci->catch_disp_frame : t->h[h].disp_frame));
#endif
        }
    }
    return frame;
}

static uint64_t rt_cxx_unwind_help(uint64_t est, const RtCxxInfo *ci) {
    return ci->unwind_help ? est + (uint64_t)(int64_t)ci->unwind_help : 0;
}
/* The state of a function frame. FuncInfo keeps it in the unwind help slot while a catch block
   runs; FuncInfo4 has no slot, so a frame whose catch block runs is at its try's low state. */
static int rt_cxx_current_state(uint64_t est, const RtDispCtx *d, const RtCxxInfo *ci, uint64_t fi) {
    uint64_t uh = rt_cxx_unwind_help(est, ci);
    if (uh) {
        if ((int32_t)rd32(uh) == -2) return rt_cxx_state_from_ip(ci, rt_eh_control_pc(d) - d->ImageBase);
        return (int32_t)rd32(uh);
    }
    for (RtCxxCatch *cc = g_cxx_catches; cc; cc = cc->outer)
        if (cc->establisher == est && cc->func_info == fi && cc->try_index < ci->ntry) return ci->tries[cc->try_index].low;
    return rt_cxx_state_from_ip(ci, rt_eh_control_pc(d) - d->ImageBase);
}
static void rt_cxx_set_state(uint64_t est, const RtCxxInfo *ci, int state) {
    uint64_t uh = rt_cxx_unwind_help(est, ci);
    if (uh) wr32(uh, (uint32_t)state);
}

/* __FrameUnwindToState: destroy the objects of the states from `cur` down to above `target`.
   `track` keeps the parent frame's unwind help in step (not for a catch funclet's own states).
   A C++ exception leaving a destructor here ends the process, as in vcruntime. */
static void rt_cxx_unwind_to_state(CpuState *c, uint64_t base, uint64_t est, const RtCxxInfo *ci, int cur, int target,
                                   int track, const uint64_t *nonvol, const RtCtx *self) {
    g_cxx_uncaught++;
    while (cur != -1 && cur > target) {
        if (cur < 0 || cur >= ci->max_state) {
            fflush(stdout);
            fprintf(stderr, "[rosettost] corrupt C++ unwind state %d\n", cur);
            rt_eh_cxx_terminate(c);
        }
        const RtCxxUw *u = &ci->uw[cur];
        int next = u->to_state;
        if (u->type != RT_UW_NONE) {
            if (track) rt_cxx_set_state(est, ci, next);
            if (u->type == RT_UW_FUNCLET) {
                rt_eh_call_funclet(c, base + u->action, base + u->action, est, nonvol, self, 1);
            } else {
                /* FuncInfo4 names the destructor and the object (or a pointer to it) directly. */
                uint64_t obj = est + (uint64_t)(int64_t)u->object;
                if (u->type == RT_UW_DTOR_PTR) obj = rd64(obj);
                RtEhCall k;
                memset(&k, 0, sizeof(k));
                k.kind = RT_EH_CALL_PLAIN;
                k.ctx = self;
                k.cxx_terminates = 1;
                rt_eh_call(c, base + u->action, obj, 0, 0, 0, &k);
            }
        }
        cur = next;
    }
    g_cxx_uncaught--;
    if (track) rt_cxx_set_state(est, ci, cur);
}

static uint64_t rt_cxx_adjust(uint64_t p, uint64_t ct) {
    int32_t mdisp = (int32_t)rd32(ct + 8), pdisp = (int32_t)rd32(ct + 12), vdisp = (int32_t)rd32(ct + 16);
    uint64_t r = p + (uint64_t)(int64_t)mdisp;
    if (pdisp >= 0) {
        uint64_t vbtable = rd64(p + (uint64_t)(int64_t)pdisp);
        r += (uint64_t)(int64_t)(int32_t)rd32(vbtable + (uint64_t)(int64_t)vdisp);
        r += (uint64_t)(int64_t)pdisp;
    }
    return r;
}

/* Whether the handler type `ht` catches the thrown type `ct` (TypeMatch). */
static int rt_cxx_type_match(uint64_t base, const RtCxxHt *ht, uint64_t throw_base, uint64_t ct, uint64_t ti) {
    uint32_t adj = ht->adjectives, dtype = ht->type;
    if (dtype == 0 || (adj & RT_HT_STD_DOTDOT)) return 1;
    uint64_t want = base + dtype, have = throw_base + rd32(ct + 4);
    if (want != have && strcmp((const char *)(uintptr_t)(want + 16), (const char *)(uintptr_t)(have + 16)) != 0) return 0;
    uint32_t props = rd32(ct), tattr = rd32(ti);
    if ((props & RT_CT_BYREF_ONLY) && !(adj & RT_HT_REFERENCE)) return 0;
    if ((tattr & RT_TI_CONST) && !(adj & RT_HT_CONST)) return 0;
    if ((tattr & RT_TI_UNALIGNED) && !(adj & RT_HT_UNALIGNED)) return 0;
    if ((tattr & RT_TI_VOLATILE) && !(adj & RT_HT_VOLATILE)) return 0;
    return 1;
}

/* BuildCatchObject: the catch parameter, in the parent frame at dispCatchObj. */
static void rt_cxx_build_catch_object(CpuState *c, const RtExcRec *rec, uint64_t est, const RtCxxHt *ht, uint64_t ct, const RtCtx *self) {
    uint32_t adj = ht->adjectives;
    int32_t disp = ht->catch_obj;
    if (ht->type == 0 || disp == 0) return;
    uint64_t obj = rec->ExceptionInformation[1], throw_base = rec->ExceptionInformation[3];
    uint64_t dst = est + (uint64_t)(int64_t)disp;
    uint32_t props = rd32(ct), size = rd32(ct + 20), copy = rd32(ct + 24);
    if (adj & RT_HT_REFERENCE) {
        wr64(dst, rt_cxx_adjust(obj, ct));
    } else if (props & RT_CT_SIMPLE) {
        memmove((void *)(uintptr_t)dst, (const void *)(uintptr_t)obj, size);
        if (size == 8 && rd64(dst)) wr64(dst, rt_cxx_adjust(rd64(dst), ct));
    } else if (!copy) {
        memmove((void *)(uintptr_t)dst, (const void *)(uintptr_t)rt_cxx_adjust(obj, ct), size);
    } else {
        RtEhCall k;
        memset(&k, 0, sizeof(k));
        k.kind = RT_EH_CALL_PLAIN;
        k.ctx = self;
        k.cxx_terminates = 1;
        rt_eh_call(c, throw_base + copy, dst, rt_cxx_adjust(obj, ct), (props & RT_CT_HAS_VB) ? 1 : 0, 0, &k);
    }
}

/* Destroys a caught C++ exception object. A structured exception caught by catch(...) has no
   object: its parameters are the application's data. */
static void rt_cxx_destroy_object(CpuState *c, const RtExcRec *rec, const RtCtx *self) {
    if (!rt_eh_is_cxx(rec)) return;
    uint64_t obj = rec->ExceptionInformation[1], ti = rec->ExceptionInformation[2];
    uint64_t base = rec->NumberParameters >= 4 ? rec->ExceptionInformation[3] : 0;
    if (!obj || !ti || !rd32(ti + 4)) return;
    RtEhCall k;
    memset(&k, 0, sizeof(k));
    k.kind = RT_EH_CALL_PLAIN;
    k.ctx = self;
    k.cxx_terminates = 1;
    rt_eh_call(c, base + rd32(ti + 4), obj, 0, 0, 0, &k);
}

/* The record the exception in flight was thrown with: a consolidation record of ours points
   at it. */
static const RtExcRec *rt_cxx_inflight(const RtExcRec *rec) {
    /* vcruntime's own consolidation records (static /MT code) keep it in the same slot. */
    if (rec->ExceptionCode == RT_STATUS_UNWIND_CONSOLIDATE && rec->NumberParameters >= 7
        && rec->ExceptionInformation[6])
        return RT_U2P(const RtExcRec, rec->ExceptionInformation[6]);
    return rec;
}

/* Whether a running catch block still holds the exception object of `rec`: after `throw;` a
   nested catch gets the same object as the catch it is nested in. */
static int rt_cxx_object_held(const RtExcRec *rec) {
    if (!rt_eh_is_cxx(rec)) return 0;
    for (RtCxxCatch *cc = g_cxx_catches; cc; cc = cc->outer)
        if (rt_eh_is_cxx(cc->rec) && cc->rec->ExceptionInformation[1] == rec->ExceptionInformation[1]) return 1;
    return 0;
}

static void rt_cxx_catch_end(RtCxxCatch *cc) {
    for (RtCxxCatch **pp = &g_cxx_catches; *pp; pp = &(*pp)->outer)
        if (*pp == cc) { *pp = cc->outer; break; }
#ifdef RT_CRT_GLUE
    g_crt_cur_exception = cc->saved_exc;
    g_crt_cur_exception_ctx = cc->saved_ctx;
#endif
}

/* An exception left a running catch block: it ends, and the object it caught is destroyed
   unless that same object is what is being thrown on. The destructor runs on the guest stack
   of the unwind (c), below everything still in use. */
static void rt_cxx_catch_left(CpuState *c, RtEhCall *k, RtExcRec *rec) {
    RtCxxCatch *cc = (RtCxxCatch *)k->arg;
    rt_cxx_catch_end(cc);
    const RtExcRec *now = rt_cxx_inflight(rec);
    if (rt_eh_is_cxx(now) && rt_eh_is_cxx(cc->rec) && now->ExceptionInformation[1] == cc->rec->ExceptionInformation[1]) return;
    if (rt_cxx_object_held(cc->rec)) return;
    rt_cxx_destroy_object(c, cc->rec, k->ctx);
}

/* The consolidation callback: runs the catch funclet below the current guest stack (the thrown
   object still lives in the thrower's frame), then destroys the object. Returns the
   continuation address the funclet gave (FuncInfo4: an index into the handler's continuation
   addresses, when it has them). */
static uint64_t rt_eh_native_consolidate(CpuState *c, RtExcRec *crec, RtCtx *target_ctx) {
    uint64_t est = crec->ExceptionInformation[1], funclet = crec->ExceptionInformation[2];
    const RtCxxHt *ht = RT_U2P(const RtCxxHt, crec->ExceptionInformation[10]);
    uint64_t base = crec->ExceptionInformation[11];
    const RtCxxInfo *ci = RT_U2P(const RtCxxInfo, crec->ExceptionInformation[12]);
    RtCxxCatch cc;
    memset(&cc, 0, sizeof(cc));
    cc.establisher = est;
    cc.func_info = crec->ExceptionInformation[5];
    cc.funclet = funclet;
    cc.try_index = (uint32_t)crec->ExceptionInformation[9];
    cc.rec = RT_U2P(RtExcRec, crec->ExceptionInformation[6]);
    cc.ctx = RT_U2P(RtCtx, crec->ExceptionInformation[4]);
#ifdef RT_ARCH_ARM64
    memcpy(cc.nonvol, &target_ctx->X[19], sizeof(cc.nonvol));
    const uint64_t *nonvol = cc.nonvol;
#else
    const uint64_t *nonvol = NULL;
#endif
    cc.outer = g_cxx_catches;
    g_cxx_catches = &cc;
#ifdef RT_CRT_GLUE
    cc.saved_exc = g_crt_cur_exception;
    cc.saved_ctx = g_crt_cur_exception_ctx;
    g_crt_cur_exception = RT_P2U(cc.rec);
    g_crt_cur_exception_ctx = RT_P2U(cc.ctx);
#endif
    RtEhCall k;
    memset(&k, 0, sizeof(k));
    k.kind = RT_EH_CALL_CONSOLIDATE;
    k.ctx = target_ctx;
    k.nonvol = nonvol;
    k.on_unwind = rt_cxx_catch_left;
    k.arg = &cc;
    cc.call = &k;
    uint64_t frame_arg = est;
#ifdef RT_ARCH_ARM64
    frame_arg = nonvol[10];
#endif
    uint64_t cont = rt_eh_call(c, funclet, funclet, frame_arg, 0, 0, &k);
    if (ht->ncont && cont < ht->ncont) cont = base + ht->cont[cont];
    rt_cxx_catch_end(&cc);
    /* The parent frame continues after the try: its state comes from the IP map again. A try
       inside another catch block leaves the parent's state to that catch. */
    if (!crec->ExceptionInformation[7]) rt_cxx_set_state(est, ci, -2);
    _Alignas(16) RtCtx self;
    rt_eh_capture(c, 0, &self);
    if (!rt_cxx_object_held(cc.rec)) rt_cxx_destroy_object(c, cc.rec, &self);
    return cont;
}

/* CatchIt: build the catch object, then unwind to the frame and run the catch block through
   the consolidation callback. Does not return. */
static void rt_cxx_catch_it(CpuState *c, uint64_t here, const RtExcRec *rec, RtCtx *ctx, RtDispCtx *d, const RtCxxInfo *ci,
                            uint64_t fi, uint64_t frame, uint64_t est, const RtCxxHt *ht, uint64_t ct, uint32_t try_index,
                            int in_catch, const RtCtx *self) {
    uint64_t base = d->ImageBase;
    if (rt_eh_tracing()) {
        fprintf(stderr, "[eh] catch in try %u: handler type %s, adjectives 0x%x\n", try_index,
                ht->type ? (const char *)(uintptr_t)(base + ht->type + 16) : "...", ht->adjectives);
    }
    if (ct) rt_cxx_build_catch_object(c, rec, est, ht, ct, self);
    RtExcRec cr;
    memset(&cr, 0, sizeof(cr));
    cr.ExceptionCode = RT_STATUS_UNWIND_CONSOLIDATE;
    cr.ExceptionFlags = RT_EH_NONCONTINUABLE;
    cr.NumberParameters = 13;
    cr.ExceptionInformation[0] = RT_P2U(&g_eh_native_consolidate_tag);
    cr.ExceptionInformation[1] = est;
    cr.ExceptionInformation[2] = base + ht->handler;
    cr.ExceptionInformation[3] = (uint64_t)(int64_t)ci->tries[try_index].low; /* unwind the parent to tryLow */
    cr.ExceptionInformation[4] = RT_P2U(ctx);
    cr.ExceptionInformation[5] = fi;
    cr.ExceptionInformation[6] = RT_P2U(rec);
    cr.ExceptionInformation[7] = (uint64_t)in_catch;
    cr.ExceptionInformation[8] = RT_EH_CONSOLIDATE_MARK;
    cr.ExceptionInformation[9] = try_index;
    cr.ExceptionInformation[10] = RT_P2U(ht);
    cr.ExceptionInformation[11] = base;
    cr.ExceptionInformation[12] = RT_P2U(ci);
    rt_eh_unwind_ex(c, here, frame, d->ControlPc, &cr, 0, NULL, d->HistoryTable);
}

/* Whether try block `t` of this frame is the one a running catch belongs to, or nested in it:
   an exception thrown from a catch block is not caught by its own try. */
static int rt_cxx_try_busy(uint64_t est, uint64_t fi, const RtCxxInfo *ci, uint32_t t) {
    int low = ci->tries[t].low, chigh = ci->tries[t].catch_high;
    for (RtCxxCatch *cc = g_cxx_catches; cc; cc = cc->outer) {
        if (cc->establisher != est || cc->func_info != fi || cc->try_index >= ci->ntry) continue;
        if (low >= ci->tries[cc->try_index].low && chigh <= ci->tries[cc->try_index].catch_high) return 1;
    }
    return 0;
}

/* __InternalCxxFrameHandler for both formats. */
static uint32_t rt_cxx_frame_handler(CpuState *c, uint64_t here, RtExcRec *rec, uint64_t frame, RtCtx *ctx, RtDispCtx *d,
                                     const RtCxxInfo *ci, uint64_t fi) {
    _Alignas(16) RtCtx self;
    rt_eh_capture(c, here, &self);
    uint64_t base = d->ImageBase;
    /* /EHs code handles only C++ exceptions: no destructors or catch(...) for SEH. The unwind
       to a catch block carries the C++ exception in its consolidation record. */
    if ((ci->ehflags & RT_FI_EHS) && !rt_eh_is_cxx(rt_cxx_inflight(rec))) return RT_EXC_CONTINUE_SEARCH;
    int in_try = -1;
    const uint64_t *nonvol = NULL;
    uint64_t est = rt_cxx_establisher(frame, d, ci, &in_try, &nonvol);
    uint64_t pc_rva = rt_eh_control_pc(d) - base;

    if (rec->ExceptionFlags & (RT_EH_UNWINDING | RT_EH_EXIT_UNWIND)) {
        if (ci->max_state == 0) return RT_EXC_CONTINUE_SEARCH;
        int target = -1;
        if ((rec->ExceptionFlags & RT_EH_TARGET_UNWIND) && rec->ExceptionCode == RT_STATUS_UNWIND_CONSOLIDATE
            && rec->ExceptionInformation[8] == RT_EH_CONSOLIDATE_MARK) {
            target = (int)(int64_t)rec->ExceptionInformation[3];
        } else if ((rec->ExceptionFlags & RT_EH_TARGET_UNWIND) && rec->ExceptionCode == RT_STATUS_LONGJUMP) {
            target = rt_cxx_state_from_ip(ci, d->TargetIp - base);
        } else if (in_try >= 0) {
            target = ci->tries[in_try].high; /* leaving a catch block: down to tryHigh */
        }
        /* A catch funclet's own states come from its IP; the parent's from its unwind help. */
        int cur = in_try >= 0 ? rt_cxx_state_from_ip(ci, pc_rva) : rt_cxx_current_state(est, d, ci, fi);
        rt_cxx_unwind_to_state(c, base, est, ci, cur, target, in_try < 0, nonvol, &self);
        return RT_EXC_CONTINUE_SEARCH;
    }

    const RtExcRec *thrown = rec;
    if (rt_eh_is_cxx(rec) && rec->ExceptionInformation[1] == 0 && rec->ExceptionInformation[2] == 0) {
        /* `throw;`: the exception of the innermost running catch block. */
        if (!g_cxx_catches) return RT_EXC_CONTINUE_SEARCH;
        thrown = g_cxx_catches->rec;
        ctx = g_cxx_catches->ctx;
    }
    int found_any = 0;
    if (ci->ntry) {
        int state = in_try >= 0 ? rt_cxx_state_from_ip(ci, pc_rva) : rt_cxx_current_state(est, d, ci, fi);
        if (rt_eh_tracing())
            fprintf(stderr, "[eh] C++ frame 0x%llx: state %d, %u try blocks, in catch of try %d\n",
                    (unsigned long long)pc_rva, state, ci->ntry, in_try);
        for (uint32_t t = 0; t < ci->ntry; t++) {
            const RtCxxTry *te = &ci->tries[t];
            if (state < te->low || state > te->high) continue;
            if (in_try >= 0) {
                const RtCxxTry *outer = &ci->tries[in_try];
                if (te->low <= outer->high || te->high > outer->catch_high) continue;
            } else if (rt_cxx_try_busy(est, fi, ci, t)) {
                continue;
            }
            for (uint32_t h = 0; h < te->nh; h++) {
                const RtCxxHt *ht = &te->h[h];
                if (rt_eh_is_cxx(thrown)) {
                    uint64_t ti = thrown->ExceptionInformation[2];
                    uint64_t tb = thrown->NumberParameters >= 4 ? thrown->ExceptionInformation[3] : 0;
                    if (!ti || !tb) continue;
                    uint64_t cta = tb + rd32(ti + 12);
                    int32_t n = (int32_t)rd32(cta);
                    for (int32_t i = 0; i < n; i++) {
                        uint64_t ct = tb + rd32(cta + 4 + 4u * (uint32_t)i);
                        if (!rt_cxx_type_match(base, ht, tb, ct, ti)) continue;
                        found_any = 1;
                        rt_cxx_catch_it(c, here, thrown, ctx, d, ci, fi, frame, est, ht, ht->type ? ct : 0, t, in_try >= 0, &self);
                    }
                } else if (ht->type == 0 && !(ht->adjectives & RT_HT_STD_DOTDOT)) {
                    /* catch(...) compiled with /EHa catches structured exceptions too. */
                    found_any = 1;
                    rt_cxx_catch_it(c, here, thrown, ctx, d, ci, fi, frame, est, ht, 0, t, in_try >= 0, &self);
                }
            }
        }
    }
    if (!found_any && (ci->ehflags & RT_FI_NOEXCEPT) && rt_eh_is_cxx(thrown) && in_try < 0) rt_eh_cxx_terminate(c);
    return RT_EXC_CONTINUE_SEARCH;
}

/* _CxxThrowException(object, ThrowInfo). A null ThrowInfo is `throw;`. */
static void rt_eh_api_cxx_throw(CpuState *c) {
    uint64_t here = RT_EH_HERE(c);
    RtExcRec r;
    memset(&r, 0, sizeof(r));
    r.ExceptionCode = RT_CXX_EXCEPTION;
    r.ExceptionFlags = RT_EH_NONCONTINUABLE;
    r.ExceptionAddress = here;
    r.NumberParameters = 4;
    r.ExceptionInformation[0] = RT_EH_MAGIC1;
    r.ExceptionInformation[1] = c->rcx;
    r.ExceptionInformation[2] = c->rdx;
    RtEhMod m;
    if (c->rdx && rt_eh_module_at(c->rdx, &m)) r.ExceptionInformation[3] = m.base;
    if (c->rdx && (rd32(c->rdx) & 0x8u)) r.ExceptionInformation[0] = RT_EH_PURE_MAGIC;
    rt_eh_raise(c, here, &r);
}

static void rt_eh_api_c_specific_handler(CpuState *c) {
    uint64_t here = RT_EH_HERE(c);
    c->rax = rt_eh_c_specific(c, here, RT_U2P(RtExcRec, c->rcx), c->rdx, RT_U2P(RtCtx, c->r8), RT_U2P(RtDispCtx, c->r9));
}
/* __CxxFrameHandler3(rec, frame, ctx, dispatch): the handler data holds the FuncInfo's RVA. */
static void rt_eh_api_cxx_frame_handler3(CpuState *c) {
    uint64_t here = RT_EH_HERE(c);
    RtDispCtx *d = RT_U2P(RtDispCtx, c->r9);
    uint64_t fi = d->ImageBase + rd32(d->HandlerData);
    const RtCxxInfo *ci = rt_cxx_info(d->ImageBase, fi, 0, 0);
    c->rax = ci ? rt_cxx_frame_handler(c, here, RT_U2P(RtExcRec, c->rcx), c->rdx, RT_U2P(RtCtx, c->r8), d, ci, fi)
                : RT_EXC_CONTINUE_SEARCH;
}
/* __CxxFrameHandler4 (vcruntime140_1.dll on x64): the handler data holds the FuncInfo4's RVA,
   whose IP map is relative to the function the dispatcher is in. */
static void rt_eh_api_cxx_frame_handler4(CpuState *c) {
    uint64_t here = RT_EH_HERE(c);
    RtDispCtx *d = RT_U2P(RtDispCtx, c->r9);
    uint64_t fi = d->ImageBase + rd32(d->HandlerData);
    const RtCxxInfo *ci = rt_cxx_info(d->ImageBase, fi, d->FunctionEntry ? rd32(d->FunctionEntry) : 0, 1);
    c->rax = rt_cxx_frame_handler(c, here, RT_U2P(RtExcRec, c->rcx), c->rdx, RT_U2P(RtCtx, c->r8), d, ci, fi);
}
/* _local_unwind(frame, target): run the __finally blocks between here and target in this
   frame, then continue at target. */
static void rt_eh_api_local_unwind(CpuState *c) {
    uint64_t here = RT_EH_HERE(c);
    rt_eh_unwind_ex(c, here, c->rcx, c->rdx, NULL, 0, NULL, 0);
}
static void rt_eh_api_uncaught_exceptions(CpuState *c) { c->rax = (uint64_t)(uint32_t)g_cxx_uncaught; }
