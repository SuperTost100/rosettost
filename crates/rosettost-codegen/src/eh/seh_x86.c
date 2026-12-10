/* ===================== Windows structured exceptions (x86 guests) =====================
   x86 SEH is a chain of EXCEPTION_REGISTRATION_RECORDs { Next, Handler } on the guest stack,
   headed by fs:[0] (TEB.ExceptionList). RaiseException walks the chain and calls each handler
   (the first pass); a handler that takes the exception calls RtlUnwind, which calls the
   handlers above its own record again with EH_UNWINDING and unlinks them (the second pass),
   and then continues in its function itself. EXCEPTION_RECORDs, CONTEXTs and dispatcher
   contexts live in guest memory below the guest stack pointer, with 32-bit pointers, as on
   Windows.

   Native code that calls a guest handler links a guard record of its own for the call (its
   Handler is RT_X86_EH_GUARD_VA, never called), as ntdll's ExecuteHandler does: a dispatch
   that meets one knows the exception was raised inside a handler (a nested exception), and an
   unwind that meets one started inside a termination handler (a collided unwind). Guards also
   mark C++ catch blocks and destructors the runtime runs.

   Lifted functions that an exception continues in (an __except block, a catch continuation, a
   GCC landing pad) keep an RtEhFrame with the list of addresses they can resume at; continuing
   in a live frame picks the innermost one that resumes at the address and whose stack frame
   holds the target context. */

#define RT_X86_EH_GUARD_VA (RT_X86_SENTINEL_VA + RT_X86_SENTINEL_MAX - 0x10u)
#define RT_X86_EH_RET_VA (RT_X86_SENTINEL_VA + RT_X86_SENTINEL_MAX - 0x20u)
#define RT_X86_CHAIN_END 0xFFFFFFFFu
#define RT_STATUS_BAD_STACK 0xC0000028u

/* EXCEPTION_RECORD (0x50 bytes) */
#define RT_XR_CODE 0x00u
#define RT_XR_FLAGS 0x04u
#define RT_XR_RECORD 0x08u
#define RT_XR_ADDRESS 0x0Cu
#define RT_XR_NPARAMS 0x10u
#define RT_XR_INFO 0x14u
#define RT_XR_SIZE 0x50u
/* CONTEXT (0x2cc bytes) */
#define RT_XC_FLAGS 0x00u
#define RT_XC_FCW 0x1Cu
#define RT_XC_GS 0x8Cu
#define RT_XC_FS 0x90u
#define RT_XC_ES 0x94u
#define RT_XC_DS 0x98u
#define RT_XC_EDI 0x9Cu
#define RT_XC_ESI 0xA0u
#define RT_XC_EBX 0xA4u
#define RT_XC_EDX 0xA8u
#define RT_XC_ECX 0xACu
#define RT_XC_EAX 0xB0u
#define RT_XC_EBP 0xB4u
#define RT_XC_EIP 0xB8u
#define RT_XC_CS 0xBCu
#define RT_XC_EFLAGS 0xC0u
#define RT_XC_ESP 0xC4u
#define RT_XC_SS 0xC8u
#define RT_XC_EXT 0xCCu /* FXSAVE area: MXCSR at +24, xmm0-7 at +160 */
#define RT_XC_SIZE 0x2CCu

static uint32_t rt_x86_fs0(void) { return rd32_x86(RT_X86_TEB_VA); }
static void rt_x86_set_fs0(uint32_t v) { wr32_x86(RT_X86_TEB_VA, v); }
#define RT_XR(rec, off) rd32_x86((rec) + (off))

/* ---- guard records ---- */
enum { RT_X86_GUARD_NONE, RT_X86_GUARD_EXCEPTION, RT_X86_GUARD_UNWIND, RT_X86_GUARD_CATCH, RT_X86_GUARD_TERMINATE };
typedef struct RtX86Guard {
    struct RtX86Guard *outer;
    uint32_t va;    /* the guard record on the guest stack */
    int kind;
    uint32_t frame; /* exception and unwind: the registration whose handler runs */
    /* catch: runs when an unwind passes the catch block (an exception left it) */
    void (*on_unwind)(CpuState *c, struct RtX86Guard *g, uint32_t rec);
    void *arg;
} RtX86Guard;
static _Thread_local RtX86Guard *g_x86_guards = NULL;
static RtX86Guard *rt_x86_find_guard(uint32_t va) {
    for (RtX86Guard *g = g_x86_guards; g; g = g->outer)
        if (g->va == va) return g;
    return NULL;
}

/* ---- modules ---- */
static const char *rt_eh_mod_name(int i);
static int rt_x86_module_at(uint32_t va, uint32_t *base_out, int *index) {
    for (int i = 0; g_mod_meta[i].preferred_base != 0; i++) {
        uint32_t base = g_x86_img_va + g_mod_meta[i].rva_offset;
        uint32_t size = rd32_x86(base + rd32_x86(base + 0x3c) + 0x18 + 0x38);
        if (va < base || va - base >= size) continue;
        if (base_out) *base_out = base;
        if (index) *index = i;
        return 1;
    }
    return 0;
}
static void rt_x86_describe(uint32_t va, char *buf, size_t n) {
    uint32_t base;
    int i;
    if (rt_x86_module_at(va, &base, &i)) snprintf(buf, n, "0x%08x (%s+0x%x)", va, rt_eh_mod_name(i), va - base);
    else snprintf(buf, n, "0x%08x", va);
}

/* ---- contexts ---- */
static void rt_x86_capture(CpuState *c, uint32_t eip, uint32_t esp, uint32_t x) {
    memset(rt_x86_ptr(x, RT_XC_SIZE), 0, RT_XC_SIZE);
    wr32_x86(x + RT_XC_FLAGS, 0x1002Fu); /* CONTEXT_FULL | FLOATING_POINT | EXTENDED_REGISTERS */
    wr32_x86(x + RT_XC_FCW, rt_x87_fpcw);
    wr32_x86(x + RT_XC_GS, 0x2b); wr32_x86(x + RT_XC_FS, 0x53); wr32_x86(x + RT_XC_ES, 0x2b);
    wr32_x86(x + RT_XC_DS, 0x2b); wr32_x86(x + RT_XC_CS, 0x23); wr32_x86(x + RT_XC_SS, 0x2b);
    wr32_x86(x + RT_XC_EDI, (uint32_t)c->rdi); wr32_x86(x + RT_XC_ESI, (uint32_t)c->rsi);
    wr32_x86(x + RT_XC_EBX, (uint32_t)c->rbx); wr32_x86(x + RT_XC_EDX, (uint32_t)c->rdx);
    wr32_x86(x + RT_XC_ECX, (uint32_t)c->rcx); wr32_x86(x + RT_XC_EAX, (uint32_t)c->rax);
    wr32_x86(x + RT_XC_EBP, (uint32_t)c->rbp); wr32_x86(x + RT_XC_EIP, eip);
    wr32_x86(x + RT_XC_EFLAGS, rt_x86_eflags(c)); wr32_x86(x + RT_XC_ESP, esp);
    wr16_x86(x + RT_XC_EXT, rt_x87_fpcw);
    wr32_x86(x + RT_XC_EXT + 24, rt_mxcsr);
    memcpy(rt_x86_ptr(x + RT_XC_EXT + 160, 128), c->xmm, 128);
}
static void rt_x86_load(CpuState *c, uint32_t x) {
    c->rdi = rd32_x86(x + RT_XC_EDI); c->rsi = rd32_x86(x + RT_XC_ESI);
    c->rbx = rd32_x86(x + RT_XC_EBX); c->rdx = rd32_x86(x + RT_XC_EDX);
    c->rcx = rd32_x86(x + RT_XC_ECX); c->rax = rd32_x86(x + RT_XC_EAX);
    c->rbp = rd32_x86(x + RT_XC_EBP); c->rsp = rd32_x86(x + RT_XC_ESP);
    rt_x86_set_eflags(c, rd32_x86(x + RT_XC_EFLAGS));
    memcpy(c->xmm, rt_x86_ptr(x + RT_XC_EXT + 160, 128), 128);
    uint32_t mx = rd32_x86(x + RT_XC_EXT + 24);
    if (mx != rt_mxcsr) {
        unsigned rc = (mx >> 13) & 3u;
        rt_mxcsr = mx;
        fesetround(rc == 0 ? FE_TONEAREST : rc == 1 ? FE_DOWNWARD : rc == 2 ? FE_UPWARD : FE_TOWARDZERO);
    }
}

/* Guest stack space below w's stack pointer, 16-byte aligned. */
static uint32_t rt_x86_alloca(CpuState *w, uint32_t size) {
    w->rsp = ((uint32_t)w->rsp - size) & ~15u;
    return (uint32_t)w->rsp;
}

/* Calls guest `fn` with the 4-byte arguments `args` below w's stack (any convention: the
   stack pointer is restored here), with ebp and ecx as given (0: keep w's). A guard of `kind`
   (not NONE) is linked into the chain for the call. Returns eax. */
static uint32_t rt_x86_eh_call(CpuState *w, uint32_t fn, const uint32_t *args, int n, uint32_t ebp, uint32_t ecx,
                               int kind, uint32_t frame, RtX86Guard *g) {
    CpuState cb = *w;
    uint32_t sp = ((uint32_t)w->rsp - 0x40u) & ~15u;
    if (kind != RT_X86_GUARD_NONE) {
        sp -= 16u;
        wr32_x86(sp, rt_x86_fs0());
        wr32_x86(sp + 4, RT_X86_EH_GUARD_VA);
        g->va = sp;
        g->kind = kind;
        g->frame = frame;
        g->outer = g_x86_guards;
        g_x86_guards = g;
        rt_x86_set_fs0(sp);
    }
    sp -= 4u * (uint32_t)n;
    for (int i = 0; i < n; i++) wr32_x86(sp + 4u * (uint32_t)i, args[i]);
    cb.rsp = sp;
    if (ebp) cb.rbp = ebp;
    if (ecx) cb.rcx = ecx;
    cb.df = 0;
    rt_call_indirect(&cb, fn, RT_X86_EH_RET_VA);
    if (kind != RT_X86_GUARD_NONE) {
        g_x86_guards = g->outer;
        rt_x86_set_fs0(rd32_x86(g->va));
    }
    return (uint32_t)cb.rax;
}

/* ---- resuming guest code ---- */
#ifdef RT_CRT_GLUE
static void rt_sj_drop_below(const void *limit);
#endif

void rt_eh_drop_native_below(const void *limit) {
    while (rt_eh_top && (rt_eh_top->low ? rt_eh_top->low : (const void *)rt_eh_top) < limit) rt_eh_top = rt_eh_top->outer;
    while (g_x86_guards && (const void *)g_x86_guards < limit) g_x86_guards = g_x86_guards->outer;
}
void rt_eh_frame_unlink(RtEhFrame *f) {
    for (RtEhFrame **pp = &rt_eh_top; *pp; pp = &(*pp)->outer)
        if (*pp == f) { *pp = f->outer; return; }
}
void rt_eh_no_resume_label(RtEhFrame *f, uint32_t fn_rva) {
    char at[160];
    (void)f;
    rt_x86_describe((uint32_t)rt_eh_resume_pc, at, sizeof(at));
    fflush(stdout);
    fprintf(stderr, "[rosettost trap] an exception handler continues at %s, which lifted function fn_%x has no resume point for\n", at, fn_rva);
    rt_run_exit_hook();
    _exit(125);
}
static int rt_x86_frame_resumes_at(const RtEhFrame *f, uint32_t eip) {
    uint32_t rva = eip - (uint32_t)f->mod_base;
    for (uint32_t i = 0; i < f->ntargets; i++)
        if (f->targets[i] == rva) return 1;
    return 0;
}
/* The innermost live frame that resumes at eip and whose guest frame holds `key` (the
   target's stack or frame pointer). A function entered by a jump (GCC's .cold parts) shares its
   parent's frame: its stack pointer at entry can be the target's. */
static RtEhFrame *rt_x86_live_frame(uint32_t eip, uint32_t key) {
    for (RtEhFrame *f = rt_eh_top; f; f = f->outer)
        if ((uint32_t)f->entry_rsp >= key && rt_x86_frame_resumes_at(f, eip)) return f;
    return NULL;
}
/* Continue at the guest context ctx in its live frame. `by_ebp` finds the frame by the frame
   pointer: code that jumps to an __except block sets ebp but not yet esp. */
__attribute__((noreturn)) static void rt_x86_jump(uint32_t ctx, int by_ebp) {
    uint32_t eip = rd32_x86(ctx + RT_XC_EIP), esp = rd32_x86(ctx + RT_XC_ESP), ebp = rd32_x86(ctx + RT_XC_EBP);
    RtEhFrame *f = rt_x86_live_frame(eip, by_ebp && ebp > esp ? ebp : esp);
    if (!f) {
        char at[160];
        rt_x86_describe(eip, at, sizeof(at));
        fflush(stdout);
        fprintf(stderr, "[rosettost trap] an exception handler continues at %s, but no live function can resume there\n", at);
        rt_run_exit_hook();
        _exit(125);
    }
    if (rt_eh_tracing()) {
        char at[160];
        rt_x86_describe(eip, at, sizeof(at));
        fprintf(stderr, "[eh] resume at %s esp=0x%08x ebp=0x%08x\n", at, esp, ebp);
    }
    rt_x86_load(f->cpu, ctx);
    const void *limit = f->low ? f->low : (const void *)f;
    rt_eh_drop_native_below(limit);
#ifdef RT_CRT_GLUE
    rt_sj_drop_below(limit);
#endif
    rt_eh_resume_pc = eip;
    _longjmp(f->jb, 1);
}
/* Continue at ctx. When ctx is the state the exception lowering returns with (eip is its
   return address `here` and esp the stack pointer after it), just load it and return. */
static void rt_x86_resume(CpuState *c, uint32_t here, uint32_t ctx) {
    if (here && rd32_x86(ctx + RT_XC_EIP) == here && rd32_x86(ctx + RT_XC_ESP) == (uint32_t)c->rsp) {
        rt_x86_load(c, ctx);
        return;
    }
    rt_x86_jump(ctx, 0);
}
/* Continue at `eip` with the registers in c (a jump or a return into a live frame). Returns
   when no live frame resumes there. */
static void rt_x86_continue_with(CpuState *c, uint32_t eip, int by_ebp) {
    CpuState w = *c;
    uint32_t x = rt_x86_alloca(&w, RT_XC_SIZE + 16u);
    rt_x86_capture(c, eip, (uint32_t)c->rsp, x);
    uint32_t esp = (uint32_t)c->rsp, ebp = (uint32_t)c->rbp;
    if (rt_x86_live_frame(eip, by_ebp && ebp > esp ? ebp : esp)) rt_x86_jump(x, by_ebp);
}
void rt_eh_continue_at(CpuState *c, uint64_t rip) {
    rt_x86_continue_with(c, (uint32_t)rip, 0);
    CpuState w = *c;
    uint32_t x = rt_x86_alloca(&w, RT_XC_SIZE + 16u);
    rt_x86_capture(c, (uint32_t)rip, (uint32_t)c->rsp, x);
    rt_x86_jump(x, 0); /* reports that nothing resumes there */
}
/* An indirect jump to `target` that is not a function start: guest code transferring to an
   __except block or a catch continuation (static CRTs do it with `jmp eax`). */
void rt_eh_x86_jump_into(CpuState *c, uint32_t target) { rt_x86_continue_with(c, target, 1); }
/* A `ret` after the stack pointer was loaded from a register (__builtin_eh_return in GCC's
   unwinder): the return address is a landing pad in a live frame, or a plain return. */
void rt_eh_x86_return_to(CpuState *c, uint32_t target) {
    if (rt_eh_tracing()) fprintf(stderr, "[eh] return to 0x%08x esp=0x%08x\n", target, (uint32_t)c->rsp);
    rt_x86_continue_with(c, target, 0);
}

/* ---- dispatch ---- */
__attribute__((noreturn)) static void rt_x86_raise_status(CpuState *w, uint32_t status, uint32_t nested_rec);
static void rt_x86_cxx_terminate(CpuState *c);
static int rt_x86_is_cxx(uint32_t rec);

/* Vectored handlers (stdcall, EXCEPTION_POINTERS *): 1 when one continues execution. */
static int rt_x86_call_vectored(CpuState *w, RtEhVeh **list, uint32_t rec, uint32_t ctx) {
    CpuState v = *w;
    uint32_t ptrs = rt_x86_alloca(&v, 16);
    wr32_x86(ptrs, rec);
    wr32_x86(ptrs + 4, ctx);
    int handled = 0;
    pthread_mutex_lock(&g_eh_veh_mu);
    RtEhVeh *e = *list;
    while (e && !handled) {
        if (e->removed) { e = e->next; continue; }
        e->refs++;
        uint32_t fn = (uint32_t)e->fn;
        pthread_mutex_unlock(&g_eh_veh_mu);
        handled = (int32_t)rt_x86_eh_call(&v, fn, &ptrs, 1, 0, 0, RT_X86_GUARD_NONE, 0, NULL) == -1;
        pthread_mutex_lock(&g_eh_veh_mu);
        RtEhVeh *next = e->next;
        rt_eh_veh_unref(list, e);
        e = next;
    }
    pthread_mutex_unlock(&g_eh_veh_mu);
    return handled;
}

/* RtlDispatchException: 1 when a handler continues execution (ctx may have changed). */
static int rt_x86_dispatch_frames(CpuState *w, uint32_t rec, uint32_t ctx) {
    uint32_t nested = 0, reg = rt_x86_fs0();
    uint32_t lo = rd32_x86(RT_X86_TEB_VA + 8), hi = rd32_x86(RT_X86_TEB_VA + 4);
    uint32_t dc = rt_x86_alloca(w, 16);
    for (int n = 0; reg != RT_X86_CHAIN_END && n < 1000000; n++) {
        if ((reg & 3u) || reg < lo || reg + 8u > hi) {
            wr32_x86(rec + RT_XR_FLAGS, RT_XR(rec, RT_XR_FLAGS) | RT_EH_STACK_INVALID);
            return 0;
        }
        uint32_t handler = rd32_x86(reg + 4);
        if (rt_eh_tracing()) {
            char at[160];
            rt_x86_describe(handler, at, sizeof(at));
            fprintf(stderr, "[eh] search frame 0x%08x handler %s\n", reg, at);
        }
        if (handler == RT_X86_EH_GUARD_VA) {
            RtX86Guard *g = rt_x86_find_guard(reg);
            if (g && g->kind == RT_X86_GUARD_EXCEPTION) {
                /* Raised inside a handler of another dispatch: a nested exception. */
                wr32_x86(rec + RT_XR_FLAGS, RT_XR(rec, RT_XR_FLAGS) | RT_EH_NESTED_CALL);
                if (g->frame > nested) nested = g->frame;
            } else if (g && g->kind == RT_X86_GUARD_TERMINATE && rt_x86_is_cxx(rec)) {
                rt_x86_cxx_terminate(w); /* a C++ exception leaving a destructor the runtime runs */
            }
            reg = rd32_x86(reg);
            continue;
        }
        /* shortcut: the image's SAFESEH table (its list of valid handlers) is not checked, so a
           handler Windows would refuse runs; check it if an app relies on the refusal. */
        RtX86Guard g;
        memset(&g, 0, sizeof(g));
        uint32_t args[4] = { rec, reg, ctx, dc };
        wr32_x86(dc, 0);
        uint32_t disp = rt_x86_eh_call(w, handler, args, 4, 0, 0, RT_X86_GUARD_EXCEPTION, reg, &g);
        if (nested == reg) {
            wr32_x86(rec + RT_XR_FLAGS, RT_XR(rec, RT_XR_FLAGS) & ~RT_EH_NESTED_CALL);
            nested = 0;
        }
        switch (disp) {
        case RT_EXC_CONTINUE_EXECUTION:
            if (RT_XR(rec, RT_XR_FLAGS) & RT_EH_NONCONTINUABLE) rt_x86_raise_status(w, RT_STATUS_NONCONTINUABLE, rec);
            return 1;
        case RT_EXC_CONTINUE_SEARCH:
            break;
        case RT_EXC_NESTED: {
            uint32_t f = rd32_x86(dc);
            wr32_x86(rec + RT_XR_FLAGS, RT_XR(rec, RT_XR_FLAGS) | RT_EH_NESTED_CALL);
            if (f > nested) nested = f;
            break;
        }
        default:
            rt_x86_raise_status(w, RT_STATUS_INVALID_DISPOSITION, rec);
        }
        reg = rd32_x86(reg);
    }
    return 0;
}

static void rt_x86_cxx_type_name(uint32_t rec, char *out, size_t n);
__attribute__((noreturn)) static void rt_x86_die(uint32_t rec) {
    char at[160], extra[320] = "";
    uint32_t code = RT_XR(rec, RT_XR_CODE);
    rt_x86_describe(RT_XR(rec, RT_XR_ADDRESS), at, sizeof(at));
    if (code == RT_STATUS_ACCESS_VIOLATION && RT_XR(rec, RT_XR_NPARAMS) >= 2) {
        uint32_t kind = RT_XR(rec, RT_XR_INFO);
        snprintf(extra, sizeof(extra), ": %s 0x%x", kind == 1 ? "writing" : kind == 8 ? "executing" : "reading", RT_XR(rec, RT_XR_INFO + 4));
    } else if (code == RT_CXX_EXCEPTION) {
        char name[256];
        rt_x86_cxx_type_name(rec, name, sizeof(name));
        snprintf(extra, sizeof(extra), " of type %s", name);
    }
    fflush(stdout);
    fprintf(stderr, "[rosettost] unhandled exception 0x%08X (%s%s) at %s\n", code, rt_eh_code_text(code), extra, at);
    rt_run_exit_hook();
    _exit((int)code);
}

static void rt_x86_unwind(CpuState *c, uint32_t here, uint32_t target, uint32_t rec_in, uint32_t retval, int resume);

/* No frame handled the exception: the top-level filter decides, as UnhandledExceptionFilter
   does. Returns when execution continues. */
static void rt_x86_unhandled(CpuState *w, uint32_t rec, uint32_t ctx) {
    uint32_t filter = (uint32_t)__atomic_load_n(&g_eh_top_filter, __ATOMIC_ACQUIRE);
    if (filter) {
        CpuState v = *w;
        uint32_t ptrs = rt_x86_alloca(&v, 16);
        wr32_x86(ptrs, rec);
        wr32_x86(ptrs + 4, ctx);
        int32_t r = (int32_t)rt_x86_eh_call(&v, filter, &ptrs, 1, 0, 0, RT_X86_GUARD_NONE, 0, NULL);
        if (r == -1) {
            /* RaiseException's documentation: any attempt to continue a noncontinuable
               exception raises STATUS_NONCONTINUABLE_EXCEPTION, the top-level filter's too. */
            if (RT_XR(rec, RT_XR_FLAGS) & RT_EH_NONCONTINUABLE) rt_x86_raise_status(w, RT_STATUS_NONCONTINUABLE, rec);
            return;
        }
        if (r == 1) {
            uint32_t code = RT_XR(rec, RT_XR_CODE);
            rt_x86_unwind(&v, 0, 0, rec, 0, 0);
            rt_detach_dlls();
            fflush(NULL);
            rt_run_exit_hook();
            _exit((int)code);
        }
    }
    rt_x86_die(rec);
}

/* Dispatches the guest record `rec` with context `ctx`; returns when execution continues at
   ctx. */
static void rt_x86_dispatch(CpuState *w, uint32_t rec, uint32_t ctx) {
    int handled = rt_x86_call_vectored(w, &g_eh_veh, rec, ctx);
    /* RaiseException's documentation: any attempt to continue a noncontinuable exception
       raises STATUS_NONCONTINUABLE_EXCEPTION, a vectored handler's included. */
    if (handled && (RT_XR(rec, RT_XR_FLAGS) & RT_EH_NONCONTINUABLE)) rt_x86_raise_status(w, RT_STATUS_NONCONTINUABLE, rec);
    if (!handled) handled = rt_x86_dispatch_frames(w, rec, ctx);
    if (!handled) {
        rt_x86_unhandled(w, rec, ctx);
        return;
    }
    rt_x86_call_vectored(w, &g_eh_vch, rec, ctx);
}

/* Raises an exception from the caller of an exception lowering: `here` is its return address
   and c->rsp the stack pointer after it returns. info has nparams 4-byte parameters. */
static void rt_x86_raise(CpuState *c, uint32_t here, uint32_t code, uint32_t flags, uint32_t nested,
                         uint32_t nparams, const uint32_t *info) {
    CpuState w = *c;
    uint32_t ctx = rt_x86_alloca(&w, RT_XC_SIZE + 16u);
    uint32_t rec = rt_x86_alloca(&w, RT_XR_SIZE);
    memset(rt_x86_ptr(rec, RT_XR_SIZE), 0, RT_XR_SIZE);
    if (nparams > 15) nparams = 15;
    wr32_x86(rec + RT_XR_CODE, code);
    wr32_x86(rec + RT_XR_FLAGS, flags);
    wr32_x86(rec + RT_XR_RECORD, nested);
    wr32_x86(rec + RT_XR_ADDRESS, here);
    wr32_x86(rec + RT_XR_NPARAMS, nparams);
    for (uint32_t i = 0; i < nparams; i++) wr32_x86(rec + RT_XR_INFO + 4u * i, info[i]);
    rt_x86_capture(c, here, (uint32_t)c->rsp, ctx);
    rt_x86_dispatch(&w, rec, ctx);
    rt_x86_resume(c, here, ctx);
}
/* RtlRaiseException with a record in guest memory: a copy is dispatched, as the original may
   be on a stack the handlers reuse. */
static void rt_x86_raise_record(CpuState *c, uint32_t here, uint32_t rec_in) {
    uint32_t info[15];
    uint32_t n = RT_XR(rec_in, RT_XR_NPARAMS);
    if (n > 15) n = 15;
    for (uint32_t i = 0; i < n; i++) info[i] = RT_XR(rec_in, RT_XR_INFO + 4u * i);
    rt_x86_raise(c, here, RT_XR(rec_in, RT_XR_CODE), RT_XR(rec_in, RT_XR_FLAGS), RT_XR(rec_in, RT_XR_RECORD), n, info);
}
/* Raises a noncontinuable status (an invalid disposition or unwind target) from the runtime. */
__attribute__((noreturn)) static void rt_x86_raise_status(CpuState *w, uint32_t status, uint32_t nested_rec) {
    /* A handler continued STATUS_NONCONTINUABLE_EXCEPTION itself: raising it again would reach
       the same handler forever, so the process ends with that status. */
    if (status == RT_STATUS_NONCONTINUABLE && nested_rec && RT_XR(nested_rec, RT_XR_CODE) == RT_STATUS_NONCONTINUABLE) rt_x86_die(nested_rec);
    CpuState v = *w;
    uint32_t ctx = rt_x86_alloca(&v, RT_XC_SIZE + 16u);
    uint32_t rec = rt_x86_alloca(&v, RT_XR_SIZE);
    memset(rt_x86_ptr(rec, RT_XR_SIZE), 0, RT_XR_SIZE);
    wr32_x86(rec + RT_XR_CODE, status);
    wr32_x86(rec + RT_XR_FLAGS, RT_EH_NONCONTINUABLE);
    wr32_x86(rec + RT_XR_RECORD, nested_rec);
    rt_x86_capture(w, 0, (uint32_t)w->rsp, ctx);
    rt_x86_dispatch(&v, rec, ctx);
    rt_x86_die(rec); /* a handler continued a noncontinuable exception */
}

uint64_t rt_eh_raise_fault(CpuState *c, uint32_t code, uint64_t rip, uint32_t nparams, uint64_t p0, uint64_t p1) {
    CpuState w = *c;
    uint32_t ctx = rt_x86_alloca(&w, RT_XC_SIZE + 16u);
    uint32_t rec = rt_x86_alloca(&w, RT_XR_SIZE);
    memset(rt_x86_ptr(rec, RT_XR_SIZE), 0, RT_XR_SIZE);
    wr32_x86(rec + RT_XR_CODE, code);
    wr32_x86(rec + RT_XR_ADDRESS, (uint32_t)rip);
    wr32_x86(rec + RT_XR_NPARAMS, nparams);
    wr32_x86(rec + RT_XR_INFO, (uint32_t)p0);
    wr32_x86(rec + RT_XR_INFO + 4, (uint32_t)p1);
    rt_x86_capture(c, (uint32_t)rip, (uint32_t)c->rsp, ctx);
    rt_x86_dispatch(&w, rec, ctx);
    rt_x86_load(c, ctx);
    return rd32_x86(ctx + RT_XC_EIP);
}
void rt_eh_fast_fail(CpuState *c, uint64_t rip) {
    char at[160];
    rt_x86_describe((uint32_t)rip, at, sizeof(at));
    fflush(stdout);
    fprintf(stderr, "[rosettost] fast fail (code %u) at %s\n", (uint32_t)c->rcx, at);
    rt_run_exit_hook();
    _exit((int)RT_STATUS_STACK_BUFFER_OVERRUN);
}

/* ---- RtlUnwind ----
   Calls the handlers from fs:[0] up to the registration `target` (0: all of them) with
   EH_UNWINDING, unlinking each, then continues in the caller (`resume`) with eax = retval.
   `here` is the caller's return address and c->rsp its stack pointer after the call. */
static void rt_x86_unwind(CpuState *c, uint32_t here, uint32_t target, uint32_t rec_in, uint32_t retval, int resume) {
    CpuState w = *c;
    uint32_t ctx = rt_x86_alloca(&w, RT_XC_SIZE + 16u);
    uint32_t rec = rec_in;
    if (!rec) {
        rec = rt_x86_alloca(&w, RT_XR_SIZE);
        memset(rt_x86_ptr(rec, RT_XR_SIZE), 0, RT_XR_SIZE);
        wr32_x86(rec + RT_XR_CODE, RT_STATUS_UNWIND);
        wr32_x86(rec + RT_XR_ADDRESS, here);
    }
    uint32_t dc = rt_x86_alloca(&w, 16);
    rt_x86_capture(c, here, (uint32_t)c->rsp, ctx);
    wr32_x86(ctx + RT_XC_EAX, retval);
    wr32_x86(rec + RT_XR_FLAGS, RT_XR(rec, RT_XR_FLAGS) | RT_EH_UNWINDING | (target ? 0u : RT_EH_EXIT_UNWIND));
    uint32_t lo = rd32_x86(RT_X86_TEB_VA + 8), hi = rd32_x86(RT_X86_TEB_VA + 4);
    uint32_t reg = rt_x86_fs0();
    for (int n = 0; reg != RT_X86_CHAIN_END && reg != target && n < 1000000; n++) {
        if (target && reg > target) rt_x86_raise_status(&w, RT_STATUS_INVALID_UNWIND_TARGET, rec);
        if ((reg & 3u) || reg < lo || reg + 8u > hi) rt_x86_raise_status(&w, RT_STATUS_BAD_STACK, rec);
        uint32_t handler = rd32_x86(reg + 4);
        if (rt_eh_tracing()) fprintf(stderr, "[eh] unwind frame 0x%08x handler 0x%08x\n", reg, handler);
        if (handler == RT_X86_EH_GUARD_VA) {
            RtX86Guard *g = rt_x86_find_guard(reg);
            if (g && g->kind == RT_X86_GUARD_UNWIND) {
                /* This unwind started in a termination handler of another one: carry on from the
                   registration that one was at, as ntdll's collided-unwind handler does. */
                reg = g->frame;
            } else if (g && g->kind == RT_X86_GUARD_CATCH && g->on_unwind) {
                g->on_unwind(&w, g, rec);
            }
        } else {
            RtX86Guard g;
            memset(&g, 0, sizeof(g));
            uint32_t args[4] = { rec, reg, ctx, dc };
            wr32_x86(dc, 0);
            uint32_t disp = rt_x86_eh_call(&w, handler, args, 4, 0, 0, RT_X86_GUARD_UNWIND, reg, &g);
            if (disp == RT_EXC_COLLIDED) reg = rd32_x86(dc);
            else if (disp != RT_EXC_CONTINUE_SEARCH) rt_x86_raise_status(&w, RT_STATUS_INVALID_DISPOSITION, rec);
        }
        uint32_t next = rd32_x86(reg);
        rt_x86_set_fs0(next);
        reg = next;
    }
    if (resume) rt_x86_resume(c, here, ctx);
}

/* ---- the API lowerings (custom x86 adapters call these) ---- */
#ifdef RT_CRT_GLUE
/* longjmp(buf, val), cdecl. Windows' x86 longjmp unwinds the SEH chain back to the registration
   that was current at setjmp (as _global_unwind2 does), so the __finally blocks and destructors
   of the frames it leaves run and fs:[0] points at a live record again.
   shortcut: the setjmp frame's own scopes are not unwound to the try level setjmp saw (MSVC's
   _setjmp3 records it); do that if an app longjmps out of a __try in the function that called
   setjmp. */
static void rt_eh_x86_api_longjmp(CpuState *c) {
    uint32_t buf = rd32_x86((uint32_t)c->rsp), fs0 = 0;
    int val = (int)rd32_x86((uint32_t)c->rsp + 4u);
    uint64_t key = (uint64_t)(uintptr_t)rt_x86_host(buf);
    if (rt_sj_saved_fs0(key, &fs0) && rt_x86_fs0() != fs0) rt_x86_unwind(c, 0, fs0, 0, 0, 0);
    rt_sj_longjmp(key, val);
}
#endif
/* The stdcall lowerings pop their arguments first: the context they raise from is the state
   their caller returns to. */
#define RT_X86_ARG(i) rd32_x86((uint32_t)c->rsp + 4u * (uint32_t)(i))
static void rt_eh_x86_api_raise_exception(CpuState *c) {
    uint32_t here = (uint32_t)rt_eh_ret;
    uint32_t code = RT_X86_ARG(0), flags = RT_X86_ARG(1) & RT_EH_NONCONTINUABLE, n = RT_X86_ARG(2), args = RT_X86_ARG(3);
    c->rsp = (uint32_t)(c->rsp + 16u);
    uint32_t info[15];
    if (!args) n = 0;
    if (n > 15) n = 15;
    for (uint32_t i = 0; i < n; i++) info[i] = rd32_x86(args + 4u * i);
    rt_x86_raise(c, here, code, flags, 0, n, info);
}
static void rt_eh_x86_api_rtl_raise_exception(CpuState *c) {
    uint32_t here = (uint32_t)rt_eh_ret, rec = RT_X86_ARG(0);
    c->rsp = (uint32_t)(c->rsp + 4u);
    if (rec) rt_x86_raise_record(c, here, rec);
}
/* RtlUnwind(TargetFrame, TargetIp, ExceptionRecord, ReturnValue): x86 RtlUnwind returns to its
   caller; TargetIp is not used. */
static void rt_eh_x86_api_unwind(CpuState *c) {
    uint32_t here = (uint32_t)rt_eh_ret;
    uint32_t target = RT_X86_ARG(0), rec = RT_X86_ARG(2), retval = RT_X86_ARG(3);
    c->rsp = (uint32_t)(c->rsp + 16u);
    rt_x86_unwind(c, here, target, rec, retval, 1);
}
static void rt_eh_x86_api_capture_context(CpuState *c) {
    uint32_t here = (uint32_t)rt_eh_ret, ctx = RT_X86_ARG(0);
    c->rsp = (uint32_t)(c->rsp + 4u);
    if (ctx) rt_x86_capture(c, here, (uint32_t)c->rsp, ctx);
}
static void rt_eh_x86_api_restore_context(CpuState *c) {
    uint32_t ctx = RT_X86_ARG(0);
    c->rsp = (uint32_t)(c->rsp + 8u);
    if (ctx) rt_x86_jump(ctx, 0);
}
static void rt_eh_x86_api_debug_break(CpuState *c) {
    uint32_t here = (uint32_t)rt_eh_ret, zero = 0;
    rt_x86_raise(c, here, RT_STATUS_BREAKPOINT, 0, 0, 1, &zero);
}
static void rt_eh_x86_api_pc_to_file_header(CpuState *c) {
    uint32_t pc = RT_X86_ARG(0), out = RT_X86_ARG(1), base = 0;
    c->rsp = (uint32_t)(c->rsp + 8u);
    if (!rt_x86_module_at(pc, &base, NULL)) base = 0;
    if (out) wr32_x86(out, base);
    c->rax = base;
}
/* RtlCaptureStackBackTrace(skip, count, frames, hash): the ebp chain, as x86 Windows walks it. */
static void rt_eh_x86_api_capture_stack_back_trace(CpuState *c) {
    uint32_t skip = RT_X86_ARG(0), want = RT_X86_ARG(1), out = RT_X86_ARG(2), hash_out = RT_X86_ARG(3);
    c->rsp = (uint32_t)(c->rsp + 16u);
    uint32_t got = 0, hash = 0, i = 0, ebp = (uint32_t)c->rbp, pc = (uint32_t)rt_eh_ret;
    uint32_t lo = (uint32_t)c->rsp, hi = rd32_x86(RT_X86_TEB_VA + 4);
    while (got < want && pc && i < 4096) {
        if (i++ >= skip) { wr32_x86(out + 4u * got, pc); hash += pc; got++; }
        if (ebp < lo || ebp + 8u > hi || (ebp & 3u)) break;
        pc = rd32_x86(ebp + 4);
        lo = ebp + 8u;
        ebp = rd32_x86(ebp);
    }
    if (hash_out) wr32_x86(hash_out, hash);
    c->rax = got;
}
static void rt_eh_x86_api_set_unhandled_filter(CpuState *c) {
    uint32_t f = RT_X86_ARG(0);
    c->rsp = (uint32_t)(c->rsp + 4u);
    c->rax = (uint32_t)__atomic_exchange_n(&g_eh_top_filter, (uint64_t)f, __ATOMIC_ACQ_REL);
}
/* UnhandledExceptionFilter(EXCEPTION_POINTERS *) */
static void rt_eh_x86_api_unhandled_filter(CpuState *c) {
    uint32_t ptrs = RT_X86_ARG(0);
    c->rsp = (uint32_t)(c->rsp + 4u);
    uint32_t filter = (uint32_t)__atomic_load_n(&g_eh_top_filter, __ATOMIC_ACQUIRE);
    if (filter) {
        int32_t r = (int32_t)rt_x86_eh_call(c, filter, &ptrs, 1, 0, 0, RT_X86_GUARD_NONE, 0, NULL);
        if (r != 0) { c->rax = (uint32_t)r; return; }
    }
    if (ptrs && rd32_x86(ptrs)) rt_x86_die(rd32_x86(ptrs));
    c->rax = 1;
}
/* x86 vectored handler registrations get a 32-bit handle: an id kept in the entry. */
static uint32_t g_x86_veh_next_id = 0x00010000u;
static void rt_eh_x86_api_add_vectored(CpuState *c, RtEhVeh **list) {
    uint32_t first = RT_X86_ARG(0), fn = RT_X86_ARG(1);
    c->rsp = (uint32_t)(c->rsp + 8u);
    RtEhVeh *v = RT_U2P(RtEhVeh, rt_eh_add_vectored(list, first, fn));
    c->rax = 0;
    if (v) {
        pthread_mutex_lock(&g_eh_veh_mu);
        v->id = g_x86_veh_next_id++;
        c->rax = v->id;
        pthread_mutex_unlock(&g_eh_veh_mu);
    }
}
static void rt_eh_x86_api_remove_vectored(CpuState *c, RtEhVeh **list) {
    uint32_t h = RT_X86_ARG(0);
    c->rsp = (uint32_t)(c->rsp + 4u);
    uint64_t found = 0;
    pthread_mutex_lock(&g_eh_veh_mu);
    for (RtEhVeh *v = *list; v; v = v->next)
        if (v->id == h && !v->removed) { found = RT_P2U(v); break; }
    pthread_mutex_unlock(&g_eh_veh_mu);
    c->rax = found ? rt_eh_remove_vectored(list, found) : 0;
}
