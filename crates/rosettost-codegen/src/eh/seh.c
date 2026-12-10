/* ============ Windows structured exceptions (x64 and ARM64 guests) ============
   The ntdll primitives on guest state. Guest frames live on the guest stack exactly as on
   Windows (lifted code keeps the real return addresses and saved registers there), so the
   modules' .pdata unwinds them with the Windows algorithm. Dispatch and unwinding follow
   ntdll: vectored handlers, then frame handlers found by virtual unwinding (first pass), then
   RtlUnwindEx calling termination handlers (second pass) and resuming the target frame.

   The native code in between (this dispatcher, the vcruntime handlers below) has no frames on
   the guest stack. When it calls guest code it pushes RT_EH_SENTINEL as the return address and
   records the call (RtEhCall): unwinding through that address continues in the context the
   native code was called from, with the nested and collided-unwind rules the corresponding
   ntdll frames have on Windows. */


typedef struct RtExcRec {
    uint32_t ExceptionCode, ExceptionFlags;
    uint64_t ExceptionRecord;
    uint64_t ExceptionAddress;
    uint32_t NumberParameters, Pad;
    uint64_t ExceptionInformation[15];
} RtExcRec;
_Static_assert(sizeof(RtExcRec) == 0x98, "EXCEPTION_RECORD size");



/* @ARCH@ (eh_glue.rs puts arch_x64.c or arch_arm64.c here: CONTEXT, .pdata, unwinder) */


/* The return address the dispatcher pushes when it calls guest code. It is never executed:
   lifted code returns to its C caller. */
static const uint8_t g_eh_sentinel_byte = 0xcc;
#define RT_EH_SENTINEL RT_P2U(&g_eh_sentinel_byte)

enum { RT_EH_CALL_PLAIN, RT_EH_CALL_EXCEPTION, RT_EH_CALL_UNWIND, RT_EH_CALL_CONSOLIDATE };
typedef struct RtEhCall {
    struct RtEhCall *outer;
    uint64_t ret_sp;          /* the guest stack pointer when the call returns to the sentinel */
    const uint64_t *nonvol;   /* ARM64: x19-x28 and fp to call with (the frame's own), or null */
    int kind;
    const RtCtx *ctx;         /* where unwinding past this call continues */
    RtDispCtx *disp;          /* exception: the dispatch; unwind: the unwind (collided unwinds copy it) */
    /* Runs when the second pass unwinds through this call (a C++ catch block left by an exception). */
    void (*on_unwind)(CpuState *c, struct RtEhCall *k, RtExcRec *rec);
    void *arg;
    int cxx_terminates;       /* a C++ exception leaving this call ends the process (destructors) */
    /* rt_eh_call keeps its own copy of *ctx: guest code may reuse the buffer it came from
       (GCC passes the exception's CONTEXT to RtlUnwindEx as scratch space). */
    RtCtx saved;
} RtEhCall;
static _Thread_local RtEhCall *g_eh_calls = NULL;


/* ---- modules and .pdata ---- */
typedef struct { uint64_t base; uint32_t size; uint32_t pdata_rva, pdata_size; int index; } RtEhMod;
typedef struct RtEhDynTable { struct RtEhDynTable *next; uint64_t table; uint32_t count; uint64_t base; } RtEhDynTable;
static RtEhDynTable *g_eh_dyn_tables = NULL;
static pthread_mutex_t g_eh_dyn_mu = PTHREAD_MUTEX_INITIALIZER;
static const uint32_t g_eh_fake_entry[3] = { 0, 0, 0 };

static int rt_eh_module_at(uint64_t pc, RtEhMod *m) {
    for (int i = 0; g_mod_meta[i].preferred_base != 0; i++) {
        uint64_t base = g_image_base + g_mod_meta[i].rva_offset;
        uint64_t nt = base + rd32(base + 0x3c);
        uint64_t opt = nt + 0x18;
        uint32_t size = rd32(opt + 0x38);
        if (pc < base || pc - base >= size) continue;
        m->base = base;
        m->size = size;
        m->index = i;
        m->pdata_rva = 0;
        m->pdata_size = 0;
        if (rd16(opt) == 0x20b && rd32(opt + 0x6c) > 3) {
            m->pdata_rva = rd32(opt + 0x70 + 3 * 8);
            m->pdata_size = rd32(opt + 0x70 + 3 * 8 + 4);
        }
        return 1;
    }
    return 0;
}


/* RtlLookupFunctionEntry over the loaded guest modules and RtlAddFunctionTable tables. */
static uint64_t rt_eh_lookup(uint64_t pc, uint64_t *image_base) {
    RtEhMod m;
    *image_base = 0;
    if (pc == RT_EH_SENTINEL) return RT_P2U(g_eh_fake_entry);
    if (rt_eh_module_at(pc, &m)) {
        *image_base = m.base;
        if (!m.pdata_rva || m.pdata_size < RT_EH_PDATA_ENTRY) return 0;
        return rt_eh_search_table(m.base + m.pdata_rva, m.pdata_size / RT_EH_PDATA_ENTRY, m.base, pc);
    }
    uint64_t hit = 0;
    pthread_mutex_lock(&g_eh_dyn_mu);
    for (RtEhDynTable *t = g_eh_dyn_tables; t && !hit; t = t->next) {
        for (uint32_t i = 0; i < t->count; i++) {
            uint64_t e = t->table + RT_EH_PDATA_ENTRY * (uint64_t)i;
            if (rt_eh_entry_holds(e, t->base, pc)) { hit = e; *image_base = t->base; break; }
        }
    }
    pthread_mutex_unlock(&g_eh_dyn_mu);
    return hit;
}

static int rt_eh_in_guest(uint64_t pc) {
    RtEhMod m;
    return rt_eh_module_at(pc, &m);
}


/* ---- calls into guest code from native code ---- */
static RtEhCall *rt_eh_find_call(uint64_t rsp_after_return) {
    for (RtEhCall *k = g_eh_calls; k; k = k->outer)
        if (k->ret_sp == rsp_after_return) return k;
    return NULL;
}

/* Calls guest `fn(a0..a3)` below the guest stack pointer of `c` and returns rax. `k` describes
   the call for unwinding (its kind and ctx are set by the caller). */
static uint64_t rt_eh_call(CpuState *c, uint64_t fn, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, RtEhCall *k) {
    CpuState cb = *c;
    k->ret_sp = rt_eh_arch_prepare_call(&cb, a0, a1, a2, a3, k->nonvol);
    if (k->ctx) { k->saved = *k->ctx; k->ctx = &k->saved; }
    k->outer = g_eh_calls;
    g_eh_calls = k;
    rt_call_indirect(&cb, fn, RT_EH_SENTINEL);
    g_eh_calls = k->outer;
    return RT_EH_CRET(&cb);
}

/* ---- resuming guest code ---- */
#ifdef RT_CRT_GLUE
static void rt_sj_drop_below(const void *limit);
#endif

/* Forget every frame record deeper on the native stack than `limit`: their C frames are gone. */
void rt_eh_drop_native_below(const void *limit) {
    while (rt_eh_top && (rt_eh_top->low ? rt_eh_top->low : (const void *)rt_eh_top) < limit) rt_eh_top = rt_eh_top->outer;
    while (g_eh_calls && (const void *)g_eh_calls < limit) g_eh_calls = g_eh_calls->outer;
}

void rt_eh_frame_unlink(RtEhFrame *f) {
    for (RtEhFrame **pp = &rt_eh_top; *pp; pp = &(*pp)->outer)
        if (*pp == f) { *pp = f->outer; return; }
}

static const char *rt_eh_mod_name(int i);

static void rt_eh_describe(uint64_t va, char *buf, size_t n) {
    RtEhMod m;
    if (rt_eh_module_at(va, &m)) snprintf(buf, n, "0x%llx (%s+0x%llx)", (unsigned long long)va, rt_eh_mod_name(m.index), (unsigned long long)(va - m.base));
    else snprintf(buf, n, "0x%llx", (unsigned long long)va);
}

/* Continue at ctx in the live lifted frame whose guest frame holds ctx's stack pointer. */
__attribute__((noreturn)) static void rt_eh_jump(const RtCtx *ctx) {
    RtEhFrame *f = rt_eh_top;
    while (f && f->entry_rsp <= RT_EH_SP(ctx)) f = f->outer;
    if (!f) {
        char at[160];
        rt_eh_describe(RT_EH_PC(ctx), at, sizeof(at));
        fflush(stdout);
        fprintf(stderr, "[rosettost trap] an exception handler continues at %s, but no live function can resume there\n", at);
        rt_run_exit_hook();
        _exit(125);
    }
    if (rt_eh_tracing()) {
        char at[160];
        rt_eh_describe(RT_EH_PC(ctx), at, sizeof(at));
        fprintf(stderr, "[eh] resume at %s rsp=0x%llx\n", at, (unsigned long long)RT_EH_SP(ctx));
    }
    rt_eh_load(f->cpu, ctx);
    const void *limit = f->low ? f->low : (const void *)f;
    rt_eh_drop_native_below(limit);
#ifdef RT_CRT_GLUE
    rt_sj_drop_below(limit);
#endif
#ifdef RT_ARCH_ARM64
    rt_a64_sj_drop_below(limit);
#endif
    rt_eh_resume_pc = RT_EH_PC(ctx);
    _longjmp(f->jb, 1); /* pairs with the _setjmp in the lifted function */
}

void rt_eh_no_resume_label(RtEhFrame *f, uint32_t fn_rva) {
    char at[160];
    (void)f;
    rt_eh_describe(rt_eh_resume_pc, at, sizeof(at));
    fflush(stdout);
    fprintf(stderr, "[rosettost trap] an exception handler continues at %s, which lifted function fn_%x has no resume point for\n", at, fn_rva);
    rt_run_exit_hook();
    _exit(125);
}

/* Continue at ctx. `here` is the guest return address of the call into the runtime: when ctx is
   that call's own context, the lowering just returns with the registers loaded. */
static void rt_eh_resume(CpuState *c, uint64_t here, const RtCtx *ctx) {
    if (here && RT_EH_PC(ctx) == here && RT_EH_SP(ctx) == RT_EH_CSP(c)) {
        rt_eh_load(c, ctx);
        return;
    }
    rt_eh_jump(ctx);
}

void rt_eh_continue_at(CpuState *c, uint64_t rip) {
    _Alignas(16) RtCtx x;
    rt_eh_capture(c, rip, &x);
    rt_eh_jump(&x);
}

/* ---- virtual unwinding across native calls ----
   Fills the DISPATCHER_CONTEXT fields of the frame at ctx and moves ctx to its caller. Returns
   0 at the bottom of the guest stack. *call is set when the frame is a native call record. */
static int rt_eh_unwind_frame_inner(uint32_t type, RtDispCtx *d, RtCtx *ctx, RtEhCall **call);
static int rt_eh_unwind_frame(uint32_t type, RtDispCtx *d, RtCtx *ctx, RtEhCall **call) {
    uint64_t pc = RT_EH_PC(ctx), sp = RT_EH_SP(ctx);
    int r = rt_eh_unwind_frame_inner(type, d, ctx, call);
    if (rt_eh_tracing()) {
        char at[160];
        rt_eh_describe(pc, at, sizeof(at));
        fprintf(stderr, "[eh] %s frame pc=%s rsp=0x%llx -> est=0x%llx handler=0x%llx call=%d next pc=0x%llx rsp=0x%llx\n",
                type == RT_UNW_FLAG_UHANDLER ? "unwind" : type == RT_UNW_FLAG_EHANDLER ? "search" : "walk", at,
                (unsigned long long)sp, (unsigned long long)d->EstablisherFrame, (unsigned long long)d->LanguageHandler,
                *call ? (*call)->kind : -1, (unsigned long long)RT_EH_PC(ctx), (unsigned long long)RT_EH_SP(ctx));
    }
    return r;
}
static int rt_eh_unwind_frame_inner(uint32_t type, RtDispCtx *d, RtCtx *ctx, RtEhCall **call) {
    *call = NULL;
    d->ImageBase = 0;
    d->ScopeIndex = 0;
    d->ControlPc = RT_EH_PC(ctx);
    d->FunctionEntry = 0;
    d->LanguageHandler = 0;
    d->HandlerData = 0;
    /* The entry point and thread start routines return to 0.
       shortcut: so do guest callbacks the other glue calls (qsort comparators, window
       procedures, atexit handlers): an exception thrown in one counts as unhandled there instead
       of unwinding into the guest code that called the API. Give rt_crt_call_guest and the GUI
       glue a sentinel frame like rt_eh_call's once an app needs exceptions to cross them. */
    if (RT_EH_PC(ctx) == 0) return 0;
    if (RT_EH_PC(ctx) == RT_EH_SENTINEL) {
        RtEhCall *k = rt_eh_find_call(RT_EH_SP(ctx));
        if (!k) return 0;
        *call = k;
        d->EstablisherFrame = RT_EH_SP(ctx);
        *ctx = *k->ctx;
        return 1;
    }
    uint64_t pc = rt_eh_lookup_pc(d, ctx);
    uint64_t base = 0, fe = rt_eh_lookup(pc, &base);
    if (fe) {
        d->FunctionEntry = fe;
        d->ImageBase = base;
        d->LanguageHandler = rt_eh_virtual_unwind_fn(type, base, pc, fe, ctx, &d->HandlerData, &d->EstablisherFrame, 0);
        return 1;
    }
    if (!rt_eh_in_guest(pc)) return 0;
    /* A leaf function: its caller's context is one return away. */
    uint64_t sp = RT_EH_SP(ctx), old_pc = RT_EH_PC(ctx);
    d->EstablisherFrame = sp;
    rt_eh_unwind_leaf(ctx);
    return !(RT_EH_PC(ctx) == old_pc && RT_EH_SP(ctx) == sp);
}

/* Copies a dispatcher context for a collided unwind: everything but TargetIp. */
static void rt_eh_copy_dispatch(RtDispCtx *d, const RtDispCtx *from) {
    uint64_t target = d->TargetIp;
    *d = *from;
    d->TargetIp = target;
}

static uint32_t rt_eh_call_handler(CpuState *c, int kind, RtExcRec *rec, RtCtx *handler_ctx, RtDispCtx *d, const RtCtx *cont) {
    RtEhCall k;
    memset(&k, 0, sizeof(k));
    k.kind = kind;
    k.ctx = cont;
    k.disp = d;
    return (uint32_t)rt_eh_call(c, d->LanguageHandler, RT_P2U(rec), d->EstablisherFrame, RT_P2U(handler_ctx), RT_P2U(d), &k);
}

/* ---- second pass: RtlUnwindEx ---- */
__attribute__((noreturn)) static void rt_eh_raise_status(CpuState *c, uint64_t here, uint32_t status, RtExcRec *nested);
static void rt_eh_restore(CpuState *c, uint64_t here, RtCtx *ctx, RtExcRec *rec);
static void rt_eh_cxx_terminate(CpuState *c);

/* Unwinds from the caller of the runtime (registers in c, return address `here`) to
   `end_frame`, calling the termination handlers on the way, then continues at target_ip with
   rax = retval. With end_frame 0 (an exit unwind) it unwinds the whole stack and returns.
   `scratch` is the caller's CONTEXT. The unwind works in a local one, and the handlers get the
   caller's, into which it stores only the part Windows writes (Free Pascal passes a buffer
   shorter than a CONTEXT) before each call and from which it takes their changes back. */
static void rt_eh_unwind_ex(CpuState *c, uint64_t here, uint64_t end_frame, uint64_t target_ip, RtExcRec *rec,
                            uint64_t retval, RtCtx *scratch, uint64_t history) {
    _Alignas(16) RtCtx local_ctx, new_ctx;
    RtExcRec local_rec;
    RtDispCtx d;
    RtEhCall *k;
    RtCtx *context = &local_ctx;
    rt_eh_capture(c, here, context);
    RT_EH_CTX_MARK_CALL(context);
    new_ctx = *context;
    if (!rec) {
        memset(&local_rec, 0, sizeof(local_rec));
        local_rec.ExceptionCode = RT_STATUS_UNWIND;
        local_rec.ExceptionAddress = RT_EH_PC(context);
        rec = &local_rec;
    }
    rec->ExceptionFlags |= RT_EH_UNWINDING | (end_frame ? 0u : RT_EH_EXIT_UNWIND);
    memset(&d, 0, sizeof(d));
    d.EstablisherFrame = RT_EH_SP(context);
    d.TargetIp = target_ip;
    RtCtx *handler_ctx = scratch ? scratch : context;
    d.ContextRecord = RT_P2U(handler_ctx);
    d.HistoryTable = history;
    for (int n = 0; n < 1000000; n++) {
        if (!rt_eh_unwind_frame(RT_UNW_FLAG_UHANDLER, &d, &new_ctx, &k)) break;
        if (k) {
            if (k->kind == RT_EH_CALL_UNWIND) {
                /* An unwind started inside a termination handler: carry on from the frame whose
                   handler is running, as ntdll's collided-unwind handler does. */
                rt_eh_copy_dispatch(&d, k->disp);
                *context = new_ctx = *RT_U2P(RtCtx, d.ContextRecord);
                d.ContextRecord = RT_P2U(handler_ctx);
                rt_eh_reunwind(&d, &new_ctx);
                rec->ExceptionFlags |= RT_EH_COLLIDED_UNWIND;
                goto unwind_done;
            }
            if (k->on_unwind) k->on_unwind(c, k, rec);
            *context = new_ctx;
            continue;
        }
    unwind_done:
        if (!d.EstablisherFrame) break;
        if (d.EstablisherFrame & 7) {
            rec->ExceptionFlags |= RT_EH_STACK_INVALID;
            break;
        }
        if (d.LanguageHandler) {
            if (end_frame && d.EstablisherFrame > end_frame) rt_eh_raise_status(c, here, RT_STATUS_INVALID_UNWIND_TARGET, rec);
            if (d.EstablisherFrame == end_frame) rec->ExceptionFlags |= RT_EH_TARGET_UNWIND;
            if (scratch) rt_eh_store_ctx(scratch, context);
            RT_EH_SET_NONVOL(&d, handler_ctx);
            uint32_t disp = rt_eh_call_handler(c, RT_EH_CALL_UNWIND, rec, handler_ctx, &d, context);
            if (disp == RT_EXC_COLLIDED) {
                *context = new_ctx = *RT_U2P(RtCtx, d.ContextRecord);
                d.ContextRecord = RT_P2U(handler_ctx);
                rt_eh_reunwind(&d, &new_ctx);
                rec->ExceptionFlags |= RT_EH_COLLIDED_UNWIND;
                goto unwind_done;
            }
            if (disp != RT_EXC_CONTINUE_SEARCH) rt_eh_raise_status(c, here, RT_STATUS_INVALID_DISPOSITION, rec);
            rec->ExceptionFlags &= ~RT_EH_COLLIDED_UNWIND;
            if (scratch) rt_eh_store_ctx(context, scratch);
        }
        if (end_frame && d.EstablisherFrame == end_frame) {
            RT_EH_RETV(context) = retval;
            RT_EH_PC(context) = target_ip;
#ifdef RT_ARCH_ARM64
            /* vcruntime's ARM64 consolidation records ask for the target frame's nonvolatile
               registers (the catch funclet runs with them) by leaving -1 in slot 10. */
            if (rec->ExceptionCode == RT_STATUS_UNWIND_CONSOLIDATE && rec->NumberParameters > 10
                && rec->ExceptionInformation[10] == UINT64_MAX)
                rec->ExceptionInformation[10] = RT_P2U(&context->X[19]);
#endif
            if (scratch) rt_eh_store_ctx(scratch, context);
            rt_eh_restore(c, here, context, rec);
            return;
        }
        *context = new_ctx;
    }
    if (scratch) rt_eh_store_ctx(scratch, context);
    if (end_frame) {
        /* The target frame is not on the stack. */
        rt_eh_raise_status(c, here, RT_STATUS_INVALID_UNWIND_TARGET, rec);
    }
}

/* Calls the handlers of a list until one returns EXCEPTION_CONTINUE_EXECUTION (-1).
   shortcut: a handler that leaves by unwinding (it throws and an outer frame catches) keeps
   its reference, so a later removal of it never frees the entry; count calls per thread if
   an app churns through such handlers. */
static int rt_eh_call_vectored(CpuState *c, RtEhVeh **list, RtExcRec *rec, RtCtx *ctx) {
    uint64_t ptrs[2] = { RT_P2U(rec), RT_P2U(ctx) };
    int handled = 0;
    pthread_mutex_lock(&g_eh_veh_mu);
    RtEhVeh *v = *list;
    while (v && !handled) {
        if (v->removed) { v = v->next; continue; }
        v->refs++;
        uint64_t fn = v->fn;
        pthread_mutex_unlock(&g_eh_veh_mu);
        RtEhCall k;
        memset(&k, 0, sizeof(k));
        k.kind = RT_EH_CALL_PLAIN;
        k.ctx = ctx;
        handled = (int32_t)(uint32_t)rt_eh_call(c, fn, RT_P2U(ptrs), 0, 0, 0, &k) == -1;
        pthread_mutex_lock(&g_eh_veh_mu);
        RtEhVeh *next = v->next;
        rt_eh_veh_unref(list, v);
        v = next;
    }
    pthread_mutex_unlock(&g_eh_veh_mu);
    return handled;
}

/* ---- first pass: RtlDispatchException ---- */
/* Returns 1 when a handler continues execution (ctx may have changed), 0 when no frame handles
   the exception. Handlers that handle it unwind and never return here. */
static int rt_eh_dispatch_frames(CpuState *c, uint64_t here, RtExcRec *rec, RtCtx *orig) {
    _Alignas(16) RtCtx context = *orig;
#ifdef RT_ARCH_ARM64
    /* The frame's own registers, before unwinding it: what its funclets run with. */
    _Alignas(16) RtCtx prev;
#endif
    RtDispCtx d;
    RtEhCall *k;
    uint64_t nested_frame = 0;
    uint8_t history[0xd8];
    memset(history, 0, sizeof(history));
    memset(&d, 0, sizeof(d));
    d.ContextRecord = RT_P2U(&context);
    d.HistoryTable = RT_P2U(history);
    for (int n = 0; n < 1000000; n++) {
#ifdef RT_ARCH_ARM64
        prev = context;
#endif
        if (!rt_eh_unwind_frame(RT_UNW_FLAG_EHANDLER, &d, &context, &k)) return 0;
        if (k) {
            if (k->kind == RT_EH_CALL_EXCEPTION) {
                /* Raised inside a handler of another dispatch: a nested exception. */
                rec->ExceptionFlags |= RT_EH_NESTED_CALL;
                if (k->disp->EstablisherFrame > nested_frame) nested_frame = k->disp->EstablisherFrame;
                continue;
            }
            if (k->kind == RT_EH_CALL_UNWIND) {
                rt_eh_copy_dispatch(&d, k->disp);
                context = *RT_U2P(RtCtx, d.ContextRecord);
                d.ContextRecord = RT_P2U(&context);
#ifdef RT_ARCH_ARM64
                prev = context;
#endif
                rt_eh_reunwind(&d, &context);
                goto unwind_done;
            }
            if (k->cxx_terminates && rec->ExceptionCode == RT_CXX_EXCEPTION) rt_eh_cxx_terminate(c);
            continue;
        }
    unwind_done:
        if (!d.EstablisherFrame) return 0;
        if (d.EstablisherFrame & 7) {
            rec->ExceptionFlags |= RT_EH_STACK_INVALID;
            return 0;
        }
        if (d.LanguageHandler) {
#ifdef RT_ARCH_ARM64
            d.NonVolatileRegisters = RT_P2U(&prev.X[19]);
#endif
            uint32_t disp = rt_eh_call_handler(c, RT_EH_CALL_EXCEPTION, rec, orig, &d, orig);
            if (nested_frame == d.EstablisherFrame) {
                rec->ExceptionFlags &= ~RT_EH_NESTED_CALL;
                nested_frame = 0;
            }
            switch (disp) {
            case RT_EXC_CONTINUE_EXECUTION:
                if (rec->ExceptionFlags & RT_EH_NONCONTINUABLE) rt_eh_raise_status(c, here, RT_STATUS_NONCONTINUABLE, rec);
                return 1;
            case RT_EXC_CONTINUE_SEARCH:
                break;
            case RT_EXC_NESTED:
                rec->ExceptionFlags |= RT_EH_NESTED_CALL;
                if (d.EstablisherFrame > nested_frame) nested_frame = d.EstablisherFrame;
                break;
            case RT_EXC_COLLIDED: {
                context = *RT_U2P(RtCtx, d.ContextRecord);
                d.ContextRecord = RT_P2U(&context);
#ifdef RT_ARCH_ARM64
                prev = context;
#endif
                rt_eh_reunwind(&d, &context);
                goto unwind_done;
            }
            default:
                rt_eh_raise_status(c, here, RT_STATUS_INVALID_DISPOSITION, rec);
            }
        }
    }
    return 0;
}


static void rt_eh_cxx_type_name(const RtExcRec *rec, char *out, size_t n);

/* Prints what Windows Error Reporting would show and ends the process with the exception code. */
__attribute__((noreturn)) static void rt_eh_die(const RtExcRec *rec) {
    char at[160], extra[320] = "";
    rt_eh_describe(rec->ExceptionAddress, at, sizeof(at));
    if (rec->ExceptionCode == RT_STATUS_ACCESS_VIOLATION && rec->NumberParameters >= 2) {
        uint64_t kind = rec->ExceptionInformation[0];
        snprintf(extra, sizeof(extra), ": %s 0x%llx", kind == 1 ? "writing" : kind == 8 ? "executing" : "reading",
                 (unsigned long long)rec->ExceptionInformation[1]);
    } else if (rec->ExceptionCode == RT_CXX_EXCEPTION) {
        char name[256];
        rt_eh_cxx_type_name(rec, name, sizeof(name));
        snprintf(extra, sizeof(extra), " of type %s", name);
    }
    fflush(stdout);
    fprintf(stderr, "[rosettost] unhandled exception 0x%08X (%s%s) at %s\n", rec->ExceptionCode,
            rt_eh_code_text(rec->ExceptionCode), extra, at);
    rt_run_exit_hook();
    _exit((int)rec->ExceptionCode);
}

/* No frame handled the exception. Windows calls UnhandledExceptionFilter from the thread's
   outermost frame: the guest's top-level filter decides to continue (-1), to end the process
   after unwinding the stack (1), or to let Windows Error Reporting end it (0). Returns only
   when execution continues. */
static void rt_eh_unhandled(CpuState *c, uint64_t here, RtExcRec *rec, RtCtx *ctx) {
    uint64_t filter = __atomic_load_n(&g_eh_top_filter, __ATOMIC_ACQUIRE);
    if (filter) {
        uint64_t ptrs[2] = { RT_P2U(rec), RT_P2U(ctx) };
        RtEhCall k;
        memset(&k, 0, sizeof(k));
        k.kind = RT_EH_CALL_PLAIN;
        k.ctx = ctx;
        int32_t r = (int32_t)(uint32_t)rt_eh_call(c, filter, RT_P2U(ptrs), 0, 0, 0, &k);
        if (r == -1) {
            /* RaiseException's documentation: any attempt to continue a noncontinuable
               exception raises STATUS_NONCONTINUABLE_EXCEPTION, the top-level filter's too. */
            if (rec->ExceptionFlags & RT_EH_NONCONTINUABLE) rt_eh_raise_status(c, here, RT_STATUS_NONCONTINUABLE, rec);
            return;
        }
        if (r == 1) {
            /* The outermost __except handler: unwind every frame, then ExitProcess. */
            uint32_t code = rec->ExceptionCode;
            rt_eh_unwind_ex(c, here, 0, 0, rec, 0, NULL, 0);
            rt_detach_dlls();
            fflush(NULL);
            rt_run_exit_hook();
            _exit((int)code);
        }
    }
    rt_eh_die(rec);
}

/* RtlDispatchException plus what follows it: vectored handlers, frame handlers, vectored
   continue handlers, the top-level filter. Returns when execution continues at ctx. */
static void rt_eh_dispatch(CpuState *c, uint64_t here, RtExcRec *rec, RtCtx *ctx) {
    int handled = rt_eh_call_vectored(c, &g_eh_veh, rec, ctx);
    /* RaiseException's documentation: any attempt to continue a noncontinuable exception
       raises STATUS_NONCONTINUABLE_EXCEPTION, a vectored handler's included. */
    if (handled && (rec->ExceptionFlags & RT_EH_NONCONTINUABLE)) rt_eh_raise_status(c, here, RT_STATUS_NONCONTINUABLE, rec);
    if (!handled) handled = rt_eh_dispatch_frames(c, here, rec, ctx);
    if (!handled) {
        rt_eh_unhandled(c, here, rec, ctx);
        return;
    }
    rt_eh_call_vectored(c, &g_eh_vch, rec, ctx);
}

/* Raises `rec` from the caller of the runtime and continues where a handler says. */
static void rt_eh_raise(CpuState *c, uint64_t here, RtExcRec *rec) {
    _Alignas(16) RtCtx ctx;
    rt_eh_capture(c, here, &ctx);
    RT_EH_CTX_MARK_CALL(&ctx);
    rt_eh_dispatch(c, here, rec, &ctx);
    rt_eh_resume(c, here, &ctx);
}

static void rt_eh_raise_status(CpuState *c, uint64_t here, uint32_t status, RtExcRec *nested) {
    /* A handler continued STATUS_NONCONTINUABLE_EXCEPTION itself: raising it again would reach
       the same handler forever, so the process ends with that status. */
    if (status == RT_STATUS_NONCONTINUABLE && nested && nested->ExceptionCode == RT_STATUS_NONCONTINUABLE) rt_eh_die(nested);
    RtExcRec r;
    memset(&r, 0, sizeof(r));
    r.ExceptionCode = status;
    r.ExceptionFlags = RT_EH_NONCONTINUABLE;
    r.ExceptionRecord = RT_P2U(nested);
    r.ExceptionAddress = here;
    rt_eh_raise(c, here, &r);
    rt_eh_die(&r); /* a handler continued a noncontinuable exception */
}

uint64_t rt_eh_raise_fault(CpuState *c, uint32_t code, uint64_t rip, uint32_t nparams, uint64_t p0, uint64_t p1) {
    RtExcRec r;
    _Alignas(16) RtCtx ctx;
    memset(&r, 0, sizeof(r));
    r.ExceptionCode = code;
    r.ExceptionAddress = rip;
    r.NumberParameters = nparams;
    r.ExceptionInformation[0] = p0;
    r.ExceptionInformation[1] = p1;
    rt_eh_capture(c, rip, &ctx);
    rt_eh_dispatch(c, 0, &r, &ctx);
    rt_eh_load(c, &ctx);
    return RT_EH_PC(&ctx);
}

void rt_eh_fast_fail(CpuState *c, uint64_t rip) {
    char at[160];
    rt_eh_describe(rip, at, sizeof(at));
    fflush(stdout);
    fprintf(stderr, "[rosettost] fast fail (code %llu) at %s\n", (unsigned long long)(uint32_t)RT_EH_FASTFAIL_CODE(c), at);
    if (rt_eh_tracing()) {
        _Alignas(16) RtCtx x;
        RtDispCtx d;
        RtEhCall *k;
        rt_eh_capture(c, rip, &x);
        memset(&d, 0, sizeof(d));
        for (int i = 0; i < 64 && rt_eh_unwind_frame(0, &d, &x, &k); i++) {}
    }
    rt_run_exit_hook();
    _exit((int)RT_STATUS_STACK_BUFFER_OVERRUN);
}

/* RtlRestoreContext: setjmp buffers and consolidation callbacks, then continue at ctx. */
static uint64_t rt_eh_native_consolidate(CpuState *c, RtExcRec *rec, RtCtx *ctx);
static uint64_t g_eh_native_consolidate_tag;
static void rt_eh_restore(CpuState *c, uint64_t here, RtCtx *ctx, RtExcRec *rec) {
    if (rec && rec->ExceptionCode == RT_STATUS_LONGJUMP && rec->NumberParameters >= 1) {
        /* A statically linked longjmp (MSVC /MT) unwinds with STATUS_LONGJUMP and its jmp_buf.
           shortcut: continuing at the setjmp call's return address needs a resume point there,
           and the lifter does not recognise statically linked setjmp code yet, so this stops
           with a message. Teach the lifter MSVC's setjmp when an app needs it. */
        rt_eh_load_jmp_buf(ctx, rec->ExceptionInformation[0]);
    } else if (rec && rec->ExceptionCode == RT_STATUS_UNWIND_CONSOLIDATE && rec->NumberParameters >= 1) {
        uint64_t cb = rec->ExceptionInformation[0];
        if (rt_eh_tracing()) fprintf(stderr, "[eh] consolidate callback 0x%llx\n", (unsigned long long)cb);
        if (cb == RT_P2U(&g_eh_native_consolidate_tag)) {
            RT_EH_PC(ctx) = rt_eh_native_consolidate(c, rec, ctx);
        } else {
            RtEhCall k;
            memset(&k, 0, sizeof(k));
            k.kind = RT_EH_CALL_CONSOLIDATE;
            k.ctx = ctx;
            RT_EH_PC(ctx) = rt_eh_call(c, cb, RT_P2U(rec), 0, 0, 0, &k);
        }
    }
    rt_eh_resume(c, here, ctx);
}

/* ---- the API lowerings ---- */
static void rt_eh_api_capture_context(CpuState *c) {
    uint64_t here = RT_EH_HERE(c);
    if (!c->rcx) return;
    RtCtx full;
    rt_eh_capture(c, here, &full);
    rt_eh_store_ctx(RT_U2P(RtCtx, c->rcx), &full);
}
static void rt_eh_api_lookup_function_entry(CpuState *c) {
    uint64_t base = 0, fe = rt_eh_lookup(c->rcx, &base);
    if (c->rdx) wr64(c->rdx, base);
    c->rax = fe;
}
static void rt_eh_api_pc_to_file_header(CpuState *c) {
    RtEhMod m;
    uint64_t base = rt_eh_module_at(c->rcx, &m) ? m.base : 0;
    if (c->rdx) wr64(c->rdx, base);
    c->rax = base;
}
static void rt_eh_api_virtual_unwind(CpuState *c) {
    uint32_t type = (uint32_t)c->rcx;
    uint64_t base = c->rdx, pc = c->r8, fe = c->r9;
    RtCtx *ctx = RT_U2P(RtCtx, RT_EH_ARG(4));
    uint64_t data_out = RT_EH_ARG(5), frame_out = RT_EH_ARG(6), ptrs = RT_EH_ARG(7);
    uint64_t hdata = 0, frame = 0, handler = 0;
    if (pc == RT_EH_SENTINEL || fe == RT_P2U(g_eh_fake_entry)) {
        /* The frame of a native call: continue in the context it was made from. */
        RtEhCall *k = rt_eh_find_call(RT_EH_SP(ctx));
        frame = RT_EH_SP(ctx);
        if (k) *ctx = *k->ctx;
        else { RT_EH_PC(ctx) = 0; }
    } else {
        handler = rt_eh_virtual_unwind_fn(type, base, pc, fe, ctx, &hdata, &frame, ptrs);
    }
    if (data_out) wr64(data_out, handler ? hdata : 0);
    if (frame_out) wr64(frame_out, frame);
    c->rax = handler;
}
static void rt_eh_api_unwind_ex(CpuState *c) {
    uint64_t here = RT_EH_HERE(c);
    rt_eh_unwind_ex(c, here, c->rcx, c->rdx, RT_U2P(RtExcRec, c->r8), c->r9, RT_U2P(RtCtx, RT_EH_ARG(4)), RT_EH_ARG(5));
}
static void rt_eh_api_unwind(CpuState *c) {
    uint64_t here = RT_EH_HERE(c);
    rt_eh_unwind_ex(c, here, c->rcx, c->rdx, RT_U2P(RtExcRec, c->r8), c->r9, NULL, 0);
}
static void rt_eh_api_restore_context(CpuState *c) {
    uint64_t here = RT_EH_HERE(c);
    RtCtx *ctx = RT_U2P(RtCtx, c->rcx);
    rt_eh_restore(c, here, ctx, RT_U2P(RtExcRec, c->rdx));
}
static void rt_eh_api_rtl_raise_exception(CpuState *c) {
    uint64_t here = RT_EH_HERE(c);
    RtExcRec *rec = RT_U2P(RtExcRec, c->rcx);
    if (!rec) return;
    rec->ExceptionAddress = here;
    rt_eh_raise(c, here, rec);
}
static void rt_eh_api_raise_exception(CpuState *c) {
    uint64_t here = RT_EH_HERE(c);
    RtExcRec r;
    memset(&r, 0, sizeof(r));
    r.ExceptionCode = (uint32_t)c->rcx;
    r.ExceptionFlags = (uint32_t)c->rdx & RT_EH_NONCONTINUABLE;
    r.ExceptionAddress = here;
    uint32_t n = (uint32_t)c->r8;
    if (c->r9 && n) {
        if (n > 15) n = 15;
        r.NumberParameters = n;
        memcpy(r.ExceptionInformation, (const void *)(uintptr_t)c->r9, 8u * n);
    }
    rt_eh_raise(c, here, &r);
}
static void rt_eh_api_add_function_table(CpuState *c) {
    RtEhDynTable *t = (RtEhDynTable *)calloc(1, sizeof(RtEhDynTable));
    if (!t || !c->rcx) { free(t); c->rax = 0; return; }
    t->table = c->rcx; t->count = (uint32_t)c->rdx; t->base = c->r8;
    pthread_mutex_lock(&g_eh_dyn_mu);
    t->next = g_eh_dyn_tables;
    g_eh_dyn_tables = t;
    pthread_mutex_unlock(&g_eh_dyn_mu);
    c->rax = 1;
}
static void rt_eh_api_delete_function_table(CpuState *c) {
    c->rax = 0;
    pthread_mutex_lock(&g_eh_dyn_mu);
    for (RtEhDynTable **pp = &g_eh_dyn_tables; *pp; pp = &(*pp)->next) {
        if ((*pp)->table == c->rcx) { RtEhDynTable *t = *pp; *pp = t->next; free(t); c->rax = 1; break; }
    }
    pthread_mutex_unlock(&g_eh_dyn_mu);
}
static void rt_eh_api_capture_stack_back_trace(CpuState *c) {
    uint64_t here = RT_EH_HERE(c);
    uint32_t skip = (uint32_t)c->rcx, want = (uint32_t)c->rdx, got = 0;
    uint64_t out = c->r8, hash_out = c->r9, hash = 0;
    _Alignas(16) RtCtx ctx;
    RtDispCtx d;
    RtEhCall *k;
    rt_eh_capture(c, here, &ctx);
    RT_EH_CTX_MARK_CALL(&ctx);
    memset(&d, 0, sizeof(d));
    for (uint32_t i = 0; got < want && i < 4096; i++) {
        if (RT_EH_PC(&ctx) == 0) break;
        if (RT_EH_PC(&ctx) != RT_EH_SENTINEL) {
            if (i >= skip) { wr64(out + 8u * got, RT_EH_PC(&ctx)); hash += RT_EH_PC(&ctx); got++; }
        } else {
            i--;
        }
        if (!rt_eh_unwind_frame(0, &d, &ctx, &k)) break;
    }
    if (hash_out) wr32(hash_out, (uint32_t)hash);
    c->rax = got;
}
static void rt_eh_api_set_unhandled_filter(CpuState *c) {
    c->rax = __atomic_exchange_n(&g_eh_top_filter, c->rcx, __ATOMIC_ACQ_REL);
}
/* UnhandledExceptionFilter(EXCEPTION_POINTERS*): the top-level filter's verdict, or, when it
   has none, what Windows Error Reporting does: report and end the process. */
static void rt_eh_api_unhandled_filter(CpuState *c) {
    uint64_t ptrs = c->rcx, filter = __atomic_load_n(&g_eh_top_filter, __ATOMIC_ACQUIRE);
    if (filter) {
        RtEhCall k;
        _Alignas(16) RtCtx here_ctx;
        rt_eh_capture(c, 0, &here_ctx);
        memset(&k, 0, sizeof(k));
        k.kind = RT_EH_CALL_PLAIN;
        k.ctx = ptrs ? RT_U2P(RtCtx, rd64(ptrs + 8)) : &here_ctx;
        int32_t r = (int32_t)(uint32_t)rt_eh_call(c, filter, ptrs, 0, 0, 0, &k);
        if (r != 0) { c->rax = (uint64_t)(int64_t)r; return; }
    }
    if (ptrs && rd64(ptrs)) rt_eh_die(RT_U2P(RtExcRec, rd64(ptrs)));
    c->rax = 1;
}
static void rt_eh_api_debug_break(CpuState *c) {
    uint64_t here = RT_EH_HERE(c);
    RtExcRec r;
    memset(&r, 0, sizeof(r));
    r.ExceptionCode = RT_STATUS_BREAKPOINT;
    r.ExceptionAddress = here;
    r.NumberParameters = 1;
    rt_eh_raise(c, here, &r);
}
