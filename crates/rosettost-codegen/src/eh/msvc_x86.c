/* ============ The C runtime's x86 language handlers (msvcrt.dll, vcruntime140.dll) ============
   /MD apps import these; /MT and MinGW apps carry their own as guest code, which runs on the
   primitives above. The data structures are MSVC's x86 ones, with absolute pointers:

   - __try: the function's registration is an EH3 record { Next, Handler, ScopeTable, TryLevel }
     with the saved stack pointer at -8 and EXCEPTION_POINTERS* at -4; its frame pointer is the
     record + 0x10. Scope table entries are { EnclosingLevel, Filter, Handler }: a null filter
     makes the handler a __finally block. _except_handler4 XORs the table address with the
     security cookie and puts four cookie offsets before the entries.
   - C++: the registration is { Next, Handler, State } with the saved stack pointer at -4; the
     frame pointer funclets get is the record + 12. The handler is a thunk loading FuncInfo
     into eax. Catch funclets return the address to continue at. */

/* Calls an __except filter, __finally block, catch funclet or unwind action of a frame: no
   arguments, ebp = the frame pointer it expects. */
static uint32_t rt_x86_call_funclet(CpuState *w, uint32_t fn, uint32_t ebp, int kind, uint32_t frame, RtX86Guard *g) {
    return rt_x86_eh_call(w, fn, NULL, 0, ebp, 0, kind, frame, g);
}

/* ---- __try / __except / __finally ---- */
/* Runs the __finally blocks of the scopes above `stop` (the -1 or -2 top level for all of them),
   lowering the try level as it goes (_local_unwind2, _local_unwind4). */
static void rt_x86_local_unwind(CpuState *w, uint32_t reg, uint32_t table, uint32_t entries, uint32_t top, uint32_t stop) {
    (void)table;
    uint32_t ebp = reg + 0x10u;
    for (int n = 0; n < 1000000; n++) {
        uint32_t level = rd32_x86(reg + 12);
        if (level == top || level == stop) break;
        uint32_t e = entries + 12u * level;
        wr32_x86(reg + 12, rd32_x86(e));
        if (!rd32_x86(e + 4)) rt_x86_call_funclet(w, rd32_x86(e + 8), ebp, RT_X86_GUARD_NONE, 0, NULL);
    }
}

/* _except_handler3/_except_handler4: `entries` is the scope table's first entry, `top` the
   outermost try level (-1 for EH3, -2 for EH4). */
static uint32_t rt_x86_except_handler(CpuState *c, uint32_t rec, uint32_t reg, uint32_t ctx, uint32_t entries, uint32_t top) {
    CpuState w = *c;
    w.df = 0;
    uint32_t ebp = reg + 0x10u;
    if (RT_XR(rec, RT_XR_FLAGS) & (RT_EH_UNWINDING | RT_EH_EXIT_UNWIND)) {
        rt_x86_local_unwind(&w, reg, 0, entries, top, top);
        return RT_EXC_CONTINUE_SEARCH;
    }
    /* GetExceptionInformation reads EXCEPTION_POINTERS through the frame. */
    uint32_t ptrs = rt_x86_alloca(&w, 16);
    wr32_x86(ptrs, rec);
    wr32_x86(ptrs + 4, ctx);
    wr32_x86(reg - 4, ptrs);
    for (uint32_t level = rd32_x86(reg + 12), n = 0; level != top && n < 100000; n++) {
        uint32_t e = entries + 12u * level, filter = rd32_x86(e + 4);
        if (filter) {
            int32_t verdict = (int32_t)rt_x86_call_funclet(&w, filter, ebp, RT_X86_GUARD_NONE, 0, NULL);
            if (rt_eh_tracing()) fprintf(stderr, "[eh] scope %u of 0x%08x: filter 0x%08x says %d\n", level, reg, filter, verdict);
            if (verdict < 0) return RT_EXC_CONTINUE_EXECUTION;
            if (verdict > 0) {
                /* _global_unwind2, then the inner __finally blocks of this frame, then the
                   __except block with the frame's own stack pointer. */
                rt_x86_unwind(&w, 0, reg, rec, 0, 0);
                rt_x86_local_unwind(&w, reg, 0, entries, top, level);
                wr32_x86(reg + 12, rd32_x86(e));
                uint32_t x = rt_x86_alloca(&w, RT_XC_SIZE + 16u);
                rt_x86_capture(&w, rd32_x86(e + 8), rd32_x86(reg - 8), x);
                wr32_x86(x + RT_XC_EBP, ebp);
                wr32_x86(x + RT_XC_EAX, RT_XR(rec, RT_XR_CODE));
                rt_x86_jump(x, 0);
            }
        }
        level = rd32_x86(e);
    }
    return RT_EXC_CONTINUE_SEARCH;
}

/* _except_handler3(rec, reg, ctx, dispatch), cdecl. */
static void rt_eh_x86_api_except_handler3(CpuState *c) {
    uint32_t rec = RT_X86_ARG(0), reg = RT_X86_ARG(1), ctx = RT_X86_ARG(2);
    c->rax = rt_x86_except_handler(c, rec, reg, ctx, rd32_x86(reg + 8), RT_X86_CHAIN_END);
}
/* _except_handler4_common(cookie*, cookie_check, rec, reg, ctx, dispatch), cdecl. The scope
   table is XORed with the cookie; after its four cookie offsets come the entries.
   shortcut: the GS and EH cookies the table names are not checked (vcruntime calls
   __security_check_cookie on them first); check them if an app needs the overrun report. */
static void rt_eh_x86_api_except_handler4_common(CpuState *c) {
    uint32_t cookie = rd32_x86(RT_X86_ARG(0)), rec = RT_X86_ARG(2), reg = RT_X86_ARG(3), ctx = RT_X86_ARG(4);
    uint32_t table = rd32_x86(reg + 8) ^ cookie;
    c->rax = rt_x86_except_handler(c, rec, reg, ctx, table + 16u, 0xFFFFFFFEu);
}
/* _global_unwind2(reg), cdecl: RtlUnwind to reg, returning to the caller. */
static void rt_eh_x86_api_global_unwind2(CpuState *c) {
    rt_x86_unwind(c, (uint32_t)rt_eh_ret, RT_X86_ARG(0), 0, 0, 1);
}
/* _local_unwind2(reg, stop), cdecl. */
static void rt_eh_x86_api_local_unwind2(CpuState *c) {
    CpuState w = *c;
    uint32_t reg = RT_X86_ARG(0);
    rt_x86_local_unwind(&w, reg, 0, rd32_x86(reg + 8), RT_X86_CHAIN_END, RT_X86_ARG(1));
}
/* _local_unwind4(cookie*, reg, stop), cdecl. */
static void rt_eh_x86_api_local_unwind4(CpuState *c) {
    CpuState w = *c;
    uint32_t cookie = rd32_x86(RT_X86_ARG(0)), reg = RT_X86_ARG(1);
    rt_x86_local_unwind(&w, reg, 0, (rd32_x86(reg + 8) ^ cookie) + 16u, 0xFFFFFFFEu, RT_X86_ARG(2));
}

/* ---- C++ (__CxxFrameHandler, __CxxFrameHandler3, _CxxThrowException) ---- */
#define RT_EH_MAGIC1 0x19930520u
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

static int rt_x86_is_cxx(uint32_t rec) {
    if (RT_XR(rec, RT_XR_CODE) != RT_CXX_EXCEPTION || RT_XR(rec, RT_XR_NPARAMS) < 3) return 0;
    uint32_t m = RT_XR(rec, RT_XR_INFO);
    return (m >= RT_EH_MAGIC1 && m <= RT_EH_MAGIC3) || m == RT_EH_PURE_MAGIC;
}
#define RT_X86_OBJ(rec) RT_XR(rec, RT_XR_INFO + 4)
#define RT_X86_TI(rec) RT_XR(rec, RT_XR_INFO + 8)

static void rt_x86_cxx_type_name(uint32_t rec, char *out, size_t n) {
    snprintf(out, n, "unknown type");
    if (!rt_x86_is_cxx(rec) || !RT_X86_TI(rec)) return;
    uint32_t cta = rd32_x86(RT_X86_TI(rec) + 12);
    if (!cta || (int32_t)rd32_x86(cta) <= 0) return;
    uint32_t td = rd32_x86(rd32_x86(cta + 4) + 4);
    if (!td) return;
    const char *mangled = (const char *)rt_x86_ptr(td + 8, 1);
#ifdef RT_CRT_GLUE
    char *nice = rt_crt_undecorate_type(mangled);
    if (nice) { snprintf(out, n, "%s", nice); free(nice); return; }
#endif
    snprintf(out, n, "%s", mangled);
}

static void rt_x86_cxx_terminate(CpuState *c) {
    (void)c;
    fflush(stdout);
    fprintf(stderr, "terminate() called\n");
#ifdef RT_CRT_GLUE
    rt_crt_abort(c);
#endif
    rt_run_exit_hook();
    _exit(3);
}

/* A catch block running on this thread. */
typedef struct RtX86Catch {
    struct RtX86Catch *outer;
    uint32_t rn, rec;            /* the frame's registration and the exception it caught */
    uint32_t saved_exc, saved_ctx; /* the current exception before this catch began */
    /* The frame's saved stack pointer before the catch block began: catch funclets store
       their own there (for continuations of try blocks inside them). */
    uint32_t saved_esp;
    uint32_t try_entry;   /* the try block it belongs to */
    RtX86Guard *guard;    /* the guard record linked for it */
    int keep;             /* an unwind for a catch nested in this block is passing: stay */
} RtX86Catch;
static _Thread_local RtX86Catch *g_x86_catches = NULL;

/* __current_exception and __current_exception_context: a per-thread guest slot pair with the
   EXCEPTION_RECORD and CONTEXT of the running catch block. */
static _Thread_local uint32_t g_x86_cur_exc = 0;
static uint32_t rt_x86_cur_exc_slot(void) {
    if (!g_x86_cur_exc) g_x86_cur_exc = rt_x86_alloc(8, true);
    if (!g_x86_cur_exc) rt_trap("out of guest memory for the current exception");
    return g_x86_cur_exc;
}

static int rt_x86_object_held(uint32_t rec) {
    if (!rt_x86_is_cxx(rec)) return 0;
    for (RtX86Catch *cc = g_x86_catches; cc; cc = cc->outer)
        if (rt_x86_is_cxx(cc->rec) && RT_X86_OBJ(cc->rec) == RT_X86_OBJ(rec)) return 1;
    return 0;
}
/* Destroys a caught exception object (thiscall destructor). A structured exception caught by
   catch(...) has none. */
static void rt_x86_destroy_object(CpuState *w, uint32_t rec) {
    if (!rt_x86_is_cxx(rec) || !RT_X86_OBJ(rec) || !RT_X86_TI(rec)) return;
    uint32_t dtor = rd32_x86(RT_X86_TI(rec) + 4);
    if (!dtor) return;
    RtX86Guard g;
    memset(&g, 0, sizeof(g));
    rt_x86_eh_call(w, dtor, NULL, 0, 0, RT_X86_OBJ(rec), RT_X86_GUARD_TERMINATE, 0, &g);
}
static void rt_x86_catch_end(RtX86Catch *cc) {
    for (RtX86Catch **pp = &g_x86_catches; *pp; pp = &(*pp)->outer)
        if (*pp == cc) { *pp = cc->outer; break; }
    uint32_t slot = rt_x86_cur_exc_slot();
    wr32_x86(slot, cc->saved_exc);
    wr32_x86(slot + 4, cc->saved_ctx);
    wr32_x86(cc->rn - 4, cc->saved_esp);
}
/* An exception left a running catch block: it ends, and its object is destroyed unless that
   object is what is thrown on (`throw;`) or another catch still holds it. */
static void rt_x86_catch_left(CpuState *w, RtX86Guard *g, uint32_t rec) {
    RtX86Catch *cc = (RtX86Catch *)g->arg;
    if (cc->keep) return;
    rt_x86_catch_end(cc);
    if (rt_x86_is_cxx(rec) && rt_x86_is_cxx(cc->rec) && RT_X86_OBJ(rec) == RT_X86_OBJ(cc->rec)) return;
    if (rt_x86_object_held(cc->rec)) return;
    rt_x86_destroy_object(w, cc->rec);
}

/* __FrameUnwindToState: run the unwind actions from the frame's state down to `target`. */
static void rt_x86_unwind_to_state(CpuState *w, uint32_t rn, uint32_t fi, int target) {
    int cur = (int32_t)rd32_x86(rn + 8), max = (int32_t)rd32_x86(fi + 4);
    uint32_t umap = rd32_x86(fi + 8);
    while (cur != -1 && cur > target) {
        if (cur < 0 || cur >= max) {
            fflush(stdout);
            fprintf(stderr, "[rosettost] corrupt C++ unwind state %d\n", cur);
            rt_x86_cxx_terminate(w);
        }
        int next = (int32_t)rd32_x86(umap + 8u * (uint32_t)cur);
        uint32_t action = rd32_x86(umap + 8u * (uint32_t)cur + 4);
        wr32_x86(rn + 8, (uint32_t)next);
        if (action) {
            RtX86Guard g;
            memset(&g, 0, sizeof(g));
            rt_x86_call_funclet(w, action, rn + 12u, RT_X86_GUARD_TERMINATE, 0, &g);
        }
        cur = next;
    }
    wr32_x86(rn + 8, (uint32_t)cur);
}

static uint32_t rt_x86_adjust(uint32_t p, uint32_t ct) {
    int32_t mdisp = (int32_t)rd32_x86(ct + 8), pdisp = (int32_t)rd32_x86(ct + 12), vdisp = (int32_t)rd32_x86(ct + 16);
    uint32_t r = p + (uint32_t)mdisp;
    if (pdisp >= 0) {
        uint32_t vbtable = rd32_x86(p + (uint32_t)pdisp);
        r += rd32_x86(vbtable + (uint32_t)vdisp) + (uint32_t)pdisp;
    }
    return r;
}
/* Whether the handler type `ht` { adjectives, TypeDescriptor*, catch object, funclet } catches
   the thrown CatchableType `ct`. TypeDescriptors keep their decorated name at +8. */
static int rt_x86_type_match(uint32_t ht, uint32_t ct, uint32_t ti) {
    uint32_t adj = rd32_x86(ht), want = rd32_x86(ht + 4);
    if (want == 0 || (adj & RT_HT_STD_DOTDOT)) return 1;
    uint32_t have = rd32_x86(ct + 4);
    if (want != have && strcmp((const char *)rt_x86_ptr(want + 8, 1), (const char *)rt_x86_ptr(have + 8, 1)) != 0) return 0;
    uint32_t props = rd32_x86(ct), tattr = rd32_x86(ti);
    if ((props & RT_CT_BYREF_ONLY) && !(adj & RT_HT_REFERENCE)) return 0;
    if ((tattr & RT_TI_CONST) && !(adj & RT_HT_CONST)) return 0;
    if ((tattr & RT_TI_UNALIGNED) && !(adj & RT_HT_UNALIGNED)) return 0;
    if ((tattr & RT_TI_VOLATILE) && !(adj & RT_HT_VOLATILE)) return 0;
    return 1;
}
static void rt_x86_build_catch_object(CpuState *w, uint32_t rec, uint32_t rn, uint32_t ht, uint32_t ct) {
    uint32_t adj = rd32_x86(ht);
    int32_t disp = (int32_t)rd32_x86(ht + 8);
    if (!rd32_x86(ht + 4) || disp == 0) return;
    uint32_t obj = RT_X86_OBJ(rec), dst = rn + 12u + (uint32_t)disp;
    uint32_t props = rd32_x86(ct), size = rd32_x86(ct + 20), copy = rd32_x86(ct + 24);
    if (adj & RT_HT_REFERENCE) {
        wr32_x86(dst, rt_x86_adjust(obj, ct));
    } else if (props & RT_CT_SIMPLE) {
        memmove(rt_x86_ptr(dst, size), rt_x86_ptr(obj, size), size);
        if (size == 4 && rd32_x86(dst)) wr32_x86(dst, rt_x86_adjust(rd32_x86(dst), ct));
    } else if (!copy) {
        memmove(rt_x86_ptr(dst, size), rt_x86_ptr(rt_x86_adjust(obj, ct), size), size);
    } else {
        /* The copy constructor is thiscall: ECX = the new object, then the source (and 1 for a
           class with virtual bases). */
        uint32_t args[2] = { rt_x86_adjust(obj, ct), 1 };
        RtX86Guard g;
        memset(&g, 0, sizeof(g));
        rt_x86_eh_call(w, copy, args, (props & RT_CT_HAS_VB) ? 2 : 1, 0, dst, RT_X86_GUARD_TERMINATE, 0, &g);
    }
}

/* CatchIt: unwind the frames above rn, then this frame's own objects down to the try, run the
   catch funclet and continue where it says, with the frame's stack pointer. Does not return.
   The unwind carries `thrown`: for `throw;` that is the rethrown exception's own record, as in
   vcruntime, so the catch block it leaves keeps the object alive. */
__attribute__((noreturn)) static void rt_x86_catch_it(CpuState *w, uint32_t thrown, uint32_t ctx, uint32_t rn,
                                                      uint32_t fi, uint32_t te, uint32_t ht, uint32_t ct) {
    if (rt_eh_tracing()) fprintf(stderr, "[eh] catch at registration 0x%08x, handler 0x%08x\n", rn, rd32_x86(ht + 12));
    if (ct) rt_x86_build_catch_object(w, thrown, rn, ht, ct);
    /* A try block inside a running catch block of this frame: that catch block goes on (the
       continuation is in it), so the unwind must not end it. */
    RtX86Catch *encl = NULL;
    for (RtX86Catch *o = g_x86_catches; o; o = o->outer) {
        if (o->rn != rn) continue;
        int low = (int32_t)rd32_x86(te), high = (int32_t)rd32_x86(te + 4);
        if (low > (int32_t)rd32_x86(o->try_entry + 4) && high <= (int32_t)rd32_x86(o->try_entry + 8)) { encl = o; break; }
    }
    if (encl) encl->keep = 1;
    rt_x86_unwind(w, 0, rn, thrown, 0, 0);
    if (encl) {
        /* The unwind unlinked the enclosing catch block's guard: link it again, so an
           exception leaving the nested catch ends the enclosing one too. */
        encl->keep = 0;
        rt_x86_set_fs0(encl->guard->va);
    }
    rt_x86_unwind_to_state(w, rn, fi, (int32_t)rd32_x86(te));
    wr32_x86(rn + 8, rd32_x86(te + 4) + 1u); /* the catch block's state: past tryHigh */
    uint32_t slot = rt_x86_cur_exc_slot();
    RtX86Catch cc = { g_x86_catches, rn, thrown, rd32_x86(slot), rd32_x86(slot + 4), rd32_x86(rn - 4), te, NULL, 0 };
    g_x86_catches = &cc;
    wr32_x86(slot, thrown);
    wr32_x86(slot + 4, ctx);
    RtX86Guard g;
    memset(&g, 0, sizeof(g));
    g.on_unwind = rt_x86_catch_left;
    g.arg = &cc;
    cc.guard = &g;
    uint32_t cont = rt_x86_call_funclet(w, rd32_x86(ht + 12), rn + 12u, RT_X86_GUARD_CATCH, rn, &g);
    rt_x86_catch_end(&cc);
    if (!rt_x86_object_held(thrown)) rt_x86_destroy_object(w, thrown);
    /* _JumpToContinuation: the frame's registration heads the chain again, behind the guard
       of the catch block the continuation is in. */
    rt_x86_set_fs0(encl ? encl->guard->va : rn);
    CpuState v = *w;
    uint32_t x = rt_x86_alloca(&v, RT_XC_SIZE + 16u);
    rt_x86_capture(w, cont, rd32_x86(rn - 4), x);
    wr32_x86(x + RT_XC_EBP, rn + 12u);
    rt_x86_jump(x, 0);
}

/* __InternalCxxFrameHandler for x86 FuncInfo { magic, maxState, unwindMap, nTryBlocks,
   tryBlockMap, nIPMapEntries, ipMap, esTypeList, EHFlags }. */
static uint32_t rt_x86_cxx_frame_handler(CpuState *c, uint32_t rec, uint32_t rn, uint32_t ctx, uint32_t fi) {
    CpuState w = *c;
    w.df = 0;
    uint32_t magic = rd32_x86(fi);
    if (magic < RT_EH_MAGIC1 || magic > RT_EH_MAGIC3) return RT_EXC_CONTINUE_SEARCH;
    uint32_t ehflags = magic >= RT_EH_MAGIC3 ? rd32_x86(fi + 32) : 0;
    if ((ehflags & RT_FI_EHS) && !rt_x86_is_cxx(rec)) return RT_EXC_CONTINUE_SEARCH;
    if (RT_XR(rec, RT_XR_FLAGS) & (RT_EH_UNWINDING | RT_EH_EXIT_UNWIND)) {
        if (rd32_x86(fi + 4)) rt_x86_unwind_to_state(&w, rn, fi, -1);
        return RT_EXC_CONTINUE_SEARCH;
    }
    uint32_t thrown = rec;
    if (rt_x86_is_cxx(rec) && RT_X86_OBJ(rec) == 0 && RT_X86_TI(rec) == 0) {
        /* `throw;`: the exception of the innermost running catch block. */
        if (!g_x86_catches) return RT_EXC_CONTINUE_SEARCH;
        thrown = g_x86_catches->rec;
    }
    int state = (int32_t)rd32_x86(rn + 8), found_any = 0;
    uint32_t ntry = rd32_x86(fi + 12), tmap = rd32_x86(fi + 16);
    if (rt_eh_tracing()) fprintf(stderr, "[eh] C++ frame 0x%08x: state %d, %u try blocks\n", rn, state, ntry);
    for (uint32_t t = 0; t < ntry; t++) {
        uint32_t te = tmap + 20u * t;
        int low = (int32_t)rd32_x86(te), high = (int32_t)rd32_x86(te + 4);
        if (state < low || state > high) continue;
        uint32_t nc = rd32_x86(te + 12), hs = rd32_x86(te + 16);
        for (uint32_t h = 0; h < nc; h++) {
            uint32_t ht = hs + 16u * h;
            if (rt_x86_is_cxx(thrown)) {
                uint32_t ti = RT_X86_TI(thrown);
                if (!ti) continue;
                uint32_t cta = rd32_x86(ti + 12);
                int32_t n = (int32_t)rd32_x86(cta);
                for (int32_t i = 0; i < n; i++) {
                    uint32_t ct = rd32_x86(cta + 4u + 4u * (uint32_t)i);
                    if (!rt_x86_type_match(ht, ct, ti)) continue;
                    found_any = 1;
                    rt_x86_catch_it(&w, thrown, ctx, rn, fi, te, ht, rd32_x86(ht + 4) ? ct : 0);
                }
            } else if (rd32_x86(ht + 4) == 0 && !(rd32_x86(ht) & RT_HT_STD_DOTDOT)) {
                found_any = 1; /* catch(...) under /EHa catches structured exceptions too */
                rt_x86_catch_it(&w, thrown, ctx, rn, fi, te, ht, 0);
            }
        }
    }
    if (!found_any && (ehflags & RT_FI_NOEXCEPT) && rt_x86_is_cxx(thrown)) rt_x86_cxx_terminate(&w);
    return RT_EXC_CONTINUE_SEARCH;
}
/* __CxxFrameHandler(rec, rn, ctx, dispatch), cdecl, with eax = FuncInfo. */
static void rt_eh_x86_api_cxx_frame_handler(CpuState *c) {
    c->rax = rt_x86_cxx_frame_handler(c, RT_X86_ARG(0), RT_X86_ARG(1), RT_X86_ARG(2), (uint32_t)c->rax);
}
/* _CxxThrowException(object, ThrowInfo), stdcall. A null ThrowInfo is `throw;`. */
static void rt_eh_x86_api_cxx_throw(CpuState *c) {
    uint32_t here = (uint32_t)rt_eh_ret, obj = RT_X86_ARG(0), ti = RT_X86_ARG(1);
    c->rsp = (uint32_t)(c->rsp + 8u);
    uint32_t info[3] = { RT_EH_MAGIC1, obj, ti };
    if (ti && (rd32_x86(ti) & 0x8u)) info[0] = RT_EH_PURE_MAGIC;
    rt_x86_raise(c, here, RT_CXX_EXCEPTION, RT_EH_NONCONTINUABLE, 0, 3, info);
}
