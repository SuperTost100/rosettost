/* ===================== vcruntime's language handlers (x64 guests) =====================
   /MD apps import these from vcruntime140.dll; /MT apps and MinGW apps carry their own as guest
   code, which runs on the primitives above. The data structures are MSVC's (ehdata.h): scope
   tables for __try, FuncInfo for C++ (magic 0x19930520-22), ThrowInfo for throw. Guest code
   these handlers call (filters, __finally blocks, catch funclets, destructors) runs through
   rt_eh_call, so an exception leaving it unwinds into the frame that was being handled. */

#define RT_EH_EXECUTE_HANDLER 1

/* __C_specific_handler(rec, frame, ctx, dispatch): __try/__except/__finally. */
static uint32_t rt_eh_c_specific(CpuState *c, uint64_t here, RtExcRec *rec, uint64_t frame, RtCtx *ctx, RtDispCtx *d) {
    _Alignas(16) RtCtx self;
    rt_eh_capture(c, here, &self);
    uint64_t base = d->ImageBase, table = d->HandlerData;
    uint32_t count = rd32(table);
    uint64_t pc = d->ControlPc - base;
    if (!(rec->ExceptionFlags & (RT_EH_UNWINDING | RT_EH_EXIT_UNWIND))) {
        for (uint32_t i = d->ScopeIndex; i < count; i++) {
            uint64_t e = table + 4 + 16u * (uint64_t)i;
            uint32_t begin = rd32(e), end = rd32(e + 4), handler = rd32(e + 8), target = rd32(e + 12);
            if (pc < begin || pc >= end || target == 0) continue;
            int32_t verdict = RT_EH_EXECUTE_HANDLER;
            if (handler != RT_EH_EXECUTE_HANDLER) {
                uint64_t ptrs[2] = { RT_P2U(rec), RT_P2U(ctx) };
                RtEhCall k;
                memset(&k, 0, sizeof(k));
                k.kind = RT_EH_CALL_PLAIN;
                k.ctx = &self;
                verdict = (int32_t)(uint32_t)rt_eh_call(c, base + handler, RT_P2U(ptrs), frame, 0, 0, &k);
            }
            if (verdict < 0) return RT_EXC_CONTINUE_EXECUTION;
            if (verdict > 0) {
                /* The __except block runs with the exception code in eax. */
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
        RtEhCall k;
        memset(&k, 0, sizeof(k));
        k.kind = RT_EH_CALL_PLAIN;
        k.ctx = &self;
        rt_eh_call(c, base + handler, 1, frame, 0, 0, &k);
    }
    return RT_EXC_CONTINUE_SEARCH;
}

/* ---- C++ (FuncInfo, __CxxFrameHandler3 and its older aliases) ---- */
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

static int rt_eh_is_cxx(const RtExcRec *rec) {
    if (rec->ExceptionCode != RT_CXX_EXCEPTION || rec->NumberParameters < 3) return 0;
    uint64_t m = rec->ExceptionInformation[0];
    return m == RT_EH_MAGIC1 || m == RT_EH_MAGIC2 || m == RT_EH_MAGIC3 || m == RT_EH_PURE_MAGIC;
}

/* A catch block running on this thread: the exception it caught and where its try lives. */
typedef struct RtCxxCatch {
    struct RtCxxCatch *outer;
    uint64_t establisher, func_info;
    uint32_t try_index;
    RtExcRec *rec;    /* the C++ exception being handled (for `throw;`) */
    RtCtx *ctx;       /* its context (__current_exception_context) */
    uint64_t saved_exc, saved_ctx; /* the CRT's current exception before this catch began */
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

static int rt_cxx_state_from_ip(uint64_t base, uint64_t fi, uint64_t ip) {
    uint32_t n = rd32(fi + 20);
    uint64_t map = base + rd32(fi + 24);
    int state = -1;
    for (uint32_t i = 0; i < n; i++) {
        if (ip < base + rd32(map + 8u * i)) break;
        state = (int32_t)rd32(map + 8u * i + 4);
    }
    return state;
}

/* The function frame a catch funclet works on: funclets keep the parent's establisher frame at
   dispFrame of their own. *in_try gets the try block whose catch the funclet is, or -1. */
static uint64_t rt_cxx_establisher(uint64_t frame, const RtDispCtx *d, uint64_t fi, int *in_try) {
    uint64_t base = d->ImageBase;
    int state = rt_cxx_state_from_ip(base, fi, d->ControlPc);
    uint32_t ntry = rd32(fi + 12);
    uint64_t tmap = base + rd32(fi + 16);
    uint32_t begin = d->FunctionEntry ? rd32(d->FunctionEntry) : 0;
    *in_try = -1;
    for (uint32_t i = ntry; i > 0; i--) {
        uint64_t t = tmap + 20u * (i - 1);
        int high = (int32_t)rd32(t + 4), chigh = (int32_t)rd32(t + 8);
        if (state <= high || state > chigh) continue;
        uint32_t nc = rd32(t + 12);
        uint64_t hs = base + rd32(t + 16);
        for (uint32_t h = 0; h < nc; h++) {
            if (rd32(hs + 20u * h + 12) == begin) {
                *in_try = (int)(i - 1);
                return rd64(frame + (uint64_t)(int64_t)(int32_t)rd32(hs + 20u * h + 16));
            }
        }
    }
    return frame;
}

static uint64_t rt_cxx_unwind_help(uint64_t est, uint64_t fi) {
    int32_t disp = (int32_t)rd32(fi + 28);
    return disp ? est + (uint64_t)(int64_t)disp : 0;
}
static int rt_cxx_current_state(uint64_t est, const RtDispCtx *d, uint64_t fi) {
    uint64_t uh = rt_cxx_unwind_help(est, fi);
    if (!uh || (int32_t)rd32(uh) == -2) return rt_cxx_state_from_ip(d->ImageBase, fi, d->ControlPc);
    return (int32_t)rd32(uh);
}
static void rt_cxx_set_state(uint64_t est, uint64_t fi, int state) {
    uint64_t uh = rt_cxx_unwind_help(est, fi);
    if (uh) wr32(uh, (uint32_t)state);
}

/* __FrameUnwindToState: destroy the objects of the states from `cur` down to above `target`.
   `track` keeps the parent frame's unwind help in step (not for a catch funclet's own states).
   A C++ exception leaving a destructor here ends the process, as in vcruntime. */
static void rt_cxx_unwind_to_state(CpuState *c, uint64_t est, const RtDispCtx *d, uint64_t fi, int cur, int target, int track, const RtCtx *self) {
    uint64_t base = d->ImageBase, umap = base + rd32(fi + 8);
    int max = (int32_t)rd32(fi + 4);
    g_cxx_uncaught++;
    while (cur != -1 && cur > target) {
        if (cur < 0 || cur >= max) {
            fflush(stdout);
            fprintf(stderr, "[rosettost] corrupt C++ unwind state %d\n", cur);
            rt_eh_cxx_terminate(c);
        }
        int next = (int32_t)rd32(umap + 8u * (uint64_t)cur);
        uint32_t action = rd32(umap + 8u * (uint64_t)cur + 4);
        if (action) {
            if (track) rt_cxx_set_state(est, fi, next);
            RtEhCall k;
            memset(&k, 0, sizeof(k));
            k.kind = RT_EH_CALL_PLAIN;
            k.ctx = self;
            k.cxx_terminates = 1;
            rt_eh_call(c, base + action, base + action, est, 0, 0, &k);
        }
        cur = next;
    }
    g_cxx_uncaught--;
    if (track) rt_cxx_set_state(est, fi, cur);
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
static int rt_cxx_type_match(uint64_t base, uint64_t ht, uint64_t throw_base, uint64_t ct, uint64_t ti) {
    uint32_t adj = rd32(ht), dtype = rd32(ht + 4);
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
static void rt_cxx_build_catch_object(CpuState *c, const RtExcRec *rec, uint64_t est, uint64_t ht, uint64_t ct, const RtCtx *self) {
    uint32_t adj = rd32(ht);
    int32_t disp = (int32_t)rd32(ht + 8);
    if (rd32(ht + 4) == 0 || disp == 0) return;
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

/* An exception left a running catch block: it ends, and the object it caught is destroyed
   unless that same object is what is being thrown on. The destructor runs on the guest stack
   of the unwind (c), below everything still in use. */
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
   continuation address the funclet gave. */
static uint64_t rt_eh_native_consolidate(CpuState *c, RtExcRec *crec, RtCtx *target_ctx) {
    uint64_t est = crec->ExceptionInformation[1], funclet = crec->ExceptionInformation[2];
    RtCxxCatch cc;
    memset(&cc, 0, sizeof(cc));
    cc.establisher = est;
    cc.func_info = crec->ExceptionInformation[5];
    cc.try_index = (uint32_t)crec->ExceptionInformation[9];
    cc.rec = RT_U2P(RtExcRec, crec->ExceptionInformation[6]);
    cc.ctx = RT_U2P(RtCtx, crec->ExceptionInformation[4]);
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
    k.on_unwind = rt_cxx_catch_left;
    k.arg = &cc;
    uint64_t cont = rt_eh_call(c, funclet, funclet, est, 0, 0, &k);
    rt_cxx_catch_end(&cc);
    /* The parent frame continues after the try: its state comes from the IP map again. A try
       inside another catch block leaves the parent's state to that catch. */
    if (!crec->ExceptionInformation[7]) rt_cxx_set_state(est, cc.func_info, -2);
    _Alignas(16) RtCtx self;
    rt_eh_capture(c, 0, &self);
    if (!rt_cxx_object_held(cc.rec)) rt_cxx_destroy_object(c, cc.rec, &self);
    return cont;
}

/* CatchIt: build the catch object, then unwind to the frame and run the catch block through
   the consolidation callback. Does not return. */
static void rt_cxx_catch_it(CpuState *c, uint64_t here, const RtExcRec *rec, RtCtx *ctx, RtDispCtx *d, uint64_t fi,
                            uint64_t frame, uint64_t est, uint64_t ht, uint64_t ct, uint32_t try_index, int in_catch,
                            const RtCtx *self) {
    uint64_t base = d->ImageBase, tmap = base + rd32(fi + 16);
    if (rt_eh_tracing()) {
        uint32_t dtype = rd32(ht + 4);
        fprintf(stderr, "[eh] catch in try %u: handler type %s, adjectives 0x%x\n", try_index,
                dtype ? (const char *)(uintptr_t)(base + dtype + 16) : "...", rd32(ht));
    }
    if (ct) rt_cxx_build_catch_object(c, rec, est, ht, ct, self);
    RtExcRec cr;
    memset(&cr, 0, sizeof(cr));
    cr.ExceptionCode = RT_STATUS_UNWIND_CONSOLIDATE;
    cr.ExceptionFlags = RT_EH_NONCONTINUABLE;
    cr.NumberParameters = 10;
    cr.ExceptionInformation[0] = RT_P2U(&g_eh_native_consolidate_tag);
    cr.ExceptionInformation[1] = est;
    cr.ExceptionInformation[2] = base + rd32(ht + 12);
    cr.ExceptionInformation[3] = rd32(tmap + 20u * try_index); /* unwind the parent to tryLow */
    cr.ExceptionInformation[4] = RT_P2U(ctx);
    cr.ExceptionInformation[5] = fi;
    cr.ExceptionInformation[6] = RT_P2U(rec);
    cr.ExceptionInformation[7] = (uint64_t)in_catch;
    cr.ExceptionInformation[8] = RT_EH_CONSOLIDATE_MARK;
    cr.ExceptionInformation[9] = try_index;
    rt_eh_unwind_ex(c, here, frame, d->ControlPc, &cr, 0, NULL, d->HistoryTable);
}

/* Whether try block `t` of this frame is the one a running catch belongs to, or nested in it:
   an exception thrown from a catch block is not caught by its own try. */
static int rt_cxx_try_busy(uint64_t est, uint64_t fi, uint64_t tmap, uint32_t t) {
    int low = (int32_t)rd32(tmap + 20u * t), chigh = (int32_t)rd32(tmap + 20u * t + 8);
    for (RtCxxCatch *cc = g_cxx_catches; cc; cc = cc->outer) {
        if (cc->establisher != est || cc->func_info != fi) continue;
        int blow = (int32_t)rd32(tmap + 20u * cc->try_index), bchigh = (int32_t)rd32(tmap + 20u * cc->try_index + 8);
        if (low >= blow && chigh <= bchigh) return 1;
    }
    return 0;
}

static uint32_t rt_cxx_frame_handler3(CpuState *c, uint64_t here, RtExcRec *rec, uint64_t frame, RtCtx *ctx, RtDispCtx *d) {
    _Alignas(16) RtCtx self;
    rt_eh_capture(c, here, &self);
    uint64_t base = d->ImageBase, fi = base + rd32(d->HandlerData);
    uint32_t magic = rd32(fi);
    if (magic < RT_EH_MAGIC1 || magic > RT_EH_MAGIC3) return RT_EXC_CONTINUE_SEARCH;
    uint32_t ehflags = magic >= RT_EH_MAGIC3 ? rd32(fi + 36) : 0;
    /* /EHs code handles only C++ exceptions: no destructors or catch(...) for SEH. The unwind
       to a catch block carries the C++ exception in its consolidation record. */
    if ((ehflags & RT_FI_EHS) && !rt_eh_is_cxx(rt_cxx_inflight(rec))) return RT_EXC_CONTINUE_SEARCH;
    int in_try = -1;
    uint64_t est = rt_cxx_establisher(frame, d, fi, &in_try);
    uint64_t tmap = base + rd32(fi + 16);
    uint32_t ntry = rd32(fi + 12);

    if (rec->ExceptionFlags & (RT_EH_UNWINDING | RT_EH_EXIT_UNWIND)) {
        if ((int32_t)rd32(fi + 4) == 0) return RT_EXC_CONTINUE_SEARCH;
        int target = -1;
        if ((rec->ExceptionFlags & RT_EH_TARGET_UNWIND) && rec->ExceptionCode == RT_STATUS_UNWIND_CONSOLIDATE
            && rec->ExceptionInformation[8] == RT_EH_CONSOLIDATE_MARK) {
            target = (int)(int64_t)rec->ExceptionInformation[3];
        } else if ((rec->ExceptionFlags & RT_EH_TARGET_UNWIND) && rec->ExceptionCode == RT_STATUS_LONGJUMP) {
            target = rt_cxx_state_from_ip(base, fi, d->TargetIp);
        } else if (in_try >= 0) {
            target = (int32_t)rd32(tmap + 20u * (uint32_t)in_try + 4); /* leaving a catch block: down to tryHigh */
        }
        /* A catch funclet's own states come from its IP; the parent's from its unwind help. */
        int cur = in_try >= 0 ? rt_cxx_state_from_ip(base, fi, d->ControlPc) : rt_cxx_current_state(est, d, fi);
        rt_cxx_unwind_to_state(c, est, d, fi, cur, target, in_try < 0, &self);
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
    if (ntry) {
        int state = in_try >= 0 ? rt_cxx_state_from_ip(base, fi, d->ControlPc) : rt_cxx_current_state(est, d, fi);
        if (rt_eh_tracing())
            fprintf(stderr, "[eh] C++ frame 0x%llx: state %d, %u try blocks, in catch of try %d\n",
                    (unsigned long long)(d->ControlPc - base), state, ntry, in_try);
        for (uint32_t t = 0; t < ntry; t++) {
            uint64_t te = tmap + 20u * t;
            int low = (int32_t)rd32(te), high = (int32_t)rd32(te + 4);
            if (state < low || state > high) continue;
            if (in_try >= 0) {
                uint64_t outer = tmap + 20u * (uint32_t)in_try;
                if (low <= (int32_t)rd32(outer + 4) || high > (int32_t)rd32(outer + 8)) continue;
            } else if (rt_cxx_try_busy(est, fi, tmap, t)) {
                continue;
            }
            uint32_t nc = rd32(te + 12);
            uint64_t hs = base + rd32(te + 16);
            for (uint32_t h = 0; h < nc; h++) {
                uint64_t ht = hs + 20u * h;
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
                        rt_cxx_catch_it(c, here, thrown, ctx, d, fi, frame, est, ht, rd32(ht + 4) ? ct : 0, t, in_try >= 0, &self);
                    }
                } else if (rd32(ht + 4) == 0 && !(rd32(ht) & RT_HT_STD_DOTDOT)) {
                    /* catch(...) compiled with /EHa catches structured exceptions too. */
                    found_any = 1;
                    rt_cxx_catch_it(c, here, thrown, ctx, d, fi, frame, est, ht, 0, t, in_try >= 0, &self);
                }
            }
        }
    }
    if (!found_any && (ehflags & RT_FI_NOEXCEPT) && rt_eh_is_cxx(thrown) && in_try < 0) rt_eh_cxx_terminate(c);
    return RT_EXC_CONTINUE_SEARCH;
}

/* _CxxThrowException(object, ThrowInfo). A null ThrowInfo is `throw;`. */
static void rt_eh_api_cxx_throw(CpuState *c) {
    uint64_t here = rt_eh_ret;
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
    uint64_t here = rt_eh_ret;
    c->rax = rt_eh_c_specific(c, here, RT_U2P(RtExcRec, c->rcx), c->rdx, RT_U2P(RtCtx, c->r8), RT_U2P(RtDispCtx, c->r9));
}
static void rt_eh_api_cxx_frame_handler3(CpuState *c) {
    uint64_t here = rt_eh_ret;
    c->rax = rt_cxx_frame_handler3(c, here, RT_U2P(RtExcRec, c->rcx), c->rdx, RT_U2P(RtCtx, c->r8), RT_U2P(RtDispCtx, c->r9));
}
/* _local_unwind(frame, target): run the __finally blocks between here and target in this
   frame, then continue at target. */
static void rt_eh_api_local_unwind(CpuState *c) {
    uint64_t here = rt_eh_ret;
    rt_eh_unwind_ex(c, here, c->rcx, c->rdx, NULL, 0, NULL, 0);
}
static void rt_eh_api_uncaught_exceptions(CpuState *c) { c->rax = (uint64_t)(uint32_t)g_cxx_uncaught; }
