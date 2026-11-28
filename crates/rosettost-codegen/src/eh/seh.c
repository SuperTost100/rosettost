/* ===================== Windows structured exceptions (x64 guests) =====================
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

/* Windows x64 CONTEXT (0x4d0 bytes). Gpr[] is in the unwind-code register order. */
typedef struct { uint64_t lo, hi; } RtM128;
typedef struct RtCtx {
    uint64_t PHome[6];
    uint32_t ContextFlags, MxCsr;
    uint16_t SegCs, SegDs, SegEs, SegFs, SegGs, SegSs;
    uint32_t EFlags;
    uint64_t Dr[6];
    uint64_t Gpr[16]; /* rax rcx rdx rbx rsp rbp rsi rdi r8-r15 */
    uint64_t Rip;
    uint16_t ControlWord, StatusWord;
    uint8_t TagWord, Reserved1;
    uint16_t ErrorOpcode;
    uint32_t ErrorOffset;
    uint16_t ErrorSelector, Reserved2;
    uint32_t DataOffset;
    uint16_t DataSelector, Reserved3;
    uint32_t FltMxCsr, FltMxCsrMask;
    RtM128 FloatRegisters[8];
    RtM128 Xmm[16];
    uint8_t Reserved4[96];
    RtM128 VectorRegister[26];
    uint64_t VectorControl, DebugControl, LastBranchToRip, LastBranchFromRip, LastExceptionToRip, LastExceptionFromRip;
} RtCtx;
_Static_assert(sizeof(RtCtx) == 0x4d0, "CONTEXT size");
_Static_assert(__builtin_offsetof(RtCtx, Gpr) == 0x78, "CONTEXT.Rax");
_Static_assert(__builtin_offsetof(RtCtx, Rip) == 0xf8, "CONTEXT.Rip");
_Static_assert(__builtin_offsetof(RtCtx, Xmm) == 0x1a0, "CONTEXT.Xmm0");
#define RT_RSP(x) ((x)->Gpr[4])

typedef struct RtExcRec {
    uint32_t ExceptionCode, ExceptionFlags;
    uint64_t ExceptionRecord;
    uint64_t ExceptionAddress;
    uint32_t NumberParameters, Pad;
    uint64_t ExceptionInformation[15];
} RtExcRec;
_Static_assert(sizeof(RtExcRec) == 0x98, "EXCEPTION_RECORD size");

typedef struct RtDispCtx {
    uint64_t ControlPc, ImageBase, FunctionEntry, EstablisherFrame, TargetIp;
    uint64_t ContextRecord, LanguageHandler, HandlerData, HistoryTable;
    uint32_t ScopeIndex, Fill0;
} RtDispCtx;
_Static_assert(sizeof(RtDispCtx) == 0x50, "DISPATCHER_CONTEXT size");

#define RT_P2U(p) ((uint64_t)(uintptr_t)(p))
#define RT_U2P(T, v) ((T *)(uintptr_t)(v))

_Thread_local RtEhFrame *rt_eh_top = NULL;
_Thread_local uint64_t rt_eh_ret = 0;

/* The return address the dispatcher pushes when it calls guest code. It is never executed:
   lifted code returns to its C caller. */
static const uint8_t g_eh_sentinel_byte = 0xcc;
#define RT_EH_SENTINEL RT_P2U(&g_eh_sentinel_byte)

enum { RT_EH_CALL_PLAIN, RT_EH_CALL_EXCEPTION, RT_EH_CALL_UNWIND, RT_EH_CALL_CONSOLIDATE };
typedef struct RtEhCall {
    struct RtEhCall *outer;
    uint64_t slot;            /* guest address of the pushed sentinel */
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

/* ROSETTOST_TRACE_EH=1 prints every frame the dispatcher and the unwinder walk, and every resume. */
static int g_eh_trace = -1;
static int rt_eh_tracing(void) {
    if (g_eh_trace < 0) g_eh_trace = getenv("ROSETTOST_TRACE_EH") != NULL;
    return g_eh_trace;
}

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

static uint64_t rt_eh_search_table(uint64_t table, uint32_t n, uint64_t base, uint64_t pc) {
    if (pc < base) return 0;
    uint64_t rva = pc - base;
    uint32_t lo = 0, hi = n;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        uint64_t e = table + 12u * (uint64_t)mid;
        if (rva < rd32(e)) hi = mid;
        else if (rva >= rd32(e + 4)) lo = mid + 1;
        else {
            uint32_t unwind = rd32(e + 8);
            /* An odd UnwindData points at the primary RUNTIME_FUNCTION of a shared range. */
            return (unwind & 1u) ? base + (unwind & ~1u) : e;
        }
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
        if (!m.pdata_rva || m.pdata_size < 12) return 0;
        return rt_eh_search_table(m.base + m.pdata_rva, m.pdata_size / 12u, m.base, pc);
    }
    uint64_t hit = 0;
    pthread_mutex_lock(&g_eh_dyn_mu);
    for (RtEhDynTable *t = g_eh_dyn_tables; t && !hit; t = t->next) {
        for (uint32_t i = 0; i < t->count; i++) {
            uint64_t e = t->table + 12u * (uint64_t)i;
            if (pc >= t->base + rd32(e) && pc < t->base + rd32(e + 4)) { hit = e; *image_base = t->base; break; }
        }
    }
    pthread_mutex_unlock(&g_eh_dyn_mu);
    return hit;
}

static int rt_eh_in_guest(uint64_t pc) {
    RtEhMod m;
    return rt_eh_module_at(pc, &m);
}

/* ---- RtlVirtualUnwind: the x64 UNWIND_INFO interpreter (Windows algorithm) ---- */
enum { UWOP_PUSH_NONVOL, UWOP_ALLOC_LARGE, UWOP_ALLOC_SMALL, UWOP_SET_FPREG, UWOP_SAVE_NONVOL,
       UWOP_SAVE_NONVOL_FAR, UWOP_EPILOG, UWOP_SPARE, UWOP_SAVE_XMM128, UWOP_SAVE_XMM128_FAR,
       UWOP_PUSH_MACHFRAME };

static void rt_eh_set_gpr(RtCtx *x, uint64_t ptrs, unsigned reg, uint64_t addr) {
    x->Gpr[reg & 15] = rd64(addr);
    if (ptrs) wr64(ptrs + 0x80 + 8u * (reg & 15), addr); /* KNONVOLATILE_CONTEXT_POINTERS.IntegerContext */
}
static void rt_eh_set_xmm(RtCtx *x, uint64_t ptrs, unsigned reg, uint64_t addr) {
    memcpy(&x->Xmm[reg & 15], (const void *)(uintptr_t)addr, 16);
    if (ptrs) wr64(ptrs + 8u * (reg & 15), addr); /* FloatingContext */
}

static unsigned rt_eh_opcode_slots(uint16_t code) {
    switch ((code >> 8) & 0xf) {
    case UWOP_ALLOC_LARGE: return ((code >> 12) & 0xf) ? 3 : 2;
    case UWOP_SAVE_NONVOL: case UWOP_SAVE_XMM128: case UWOP_EPILOG: return 2;
    case UWOP_SAVE_NONVOL_FAR: case UWOP_SAVE_XMM128_FAR: return 3;
    default: return 1;
    }
}

/* Whether a jmp at pc ends an epilog: an indirect jump (FF /4, a tail call through the IAT or
   a pointer) or a direct one leaving the function. *inside gets a direct jump's target when
   it stays in the function (a jump to shared epilog code). */
static int rt_eh_epilog_jump(uint64_t pc, uint64_t base, uint64_t fe, uint64_t *inside) {
    uint8_t op = rd8(pc);
    uint64_t target;
    *inside = 0;
    if (op == 0xff) return ((rd8(pc + 1) >> 3) & 7) == 4;
    if (op == 0xe9) target = pc + 5 + (uint64_t)(int64_t)(int32_t)rd32(pc + 1);
    else if (op == 0xeb) target = pc + 2 + (uint64_t)(int64_t)(int8_t)rd8(pc + 1);
    else return 0;
    if (target - base >= rd32(fe) && target - base < rd32(fe + 4)) {
        *inside = target;
        return 0;
    }
    return 1;
}

/* Whether pc is in an epilog: an optional `add rsp, n` or `lea rsp, [reg+n]`, pops of 8-byte
   registers, then ret or a tail jump (a jmp within the function continues to more of the
   same). The x64 ABI allows a jump out of a function only at the end of an epilog. */
static int rt_eh_in_epilog(uint64_t pc, uint64_t base, uint64_t fe) {
    uint8_t b0 = rd8(pc);
    if ((b0 & 0xf8) == 0x48) {
        uint8_t b1 = rd8(pc + 1), b2 = rd8(pc + 2);
        switch (b1) {
        case 0x81: if (b0 == 0x48 && b2 == 0xc4) { pc += 7; break; } return 0;
        case 0x83: if (b0 == 0x48 && b2 == 0xc4) { pc += 4; break; } return 0;
        case 0x8d:
            if (b0 & 0x06) return 0;
            if (((b2 >> 3) & 7) != 4) return 0;
            if ((b2 & 7) == 4) return 0;
            if ((b2 >> 6) == 1) { pc += 4; break; }
            if ((b2 >> 6) == 2) { pc += 7; break; }
            return 0;
        default: break;
        }
    }
    for (int n = 0; n < 64; n++) {
        uint8_t op = rd8(pc);
        uint64_t inside;
        if ((op & 0xf0) == 0x40) { pc++; op = rd8(pc); }
        switch (op) {
        case 0x58: case 0x59: case 0x5a: case 0x5b: case 0x5c: case 0x5d: case 0x5e: case 0x5f:
            pc++;
            continue;
        case 0xc2: case 0xc3: return 1;
        case 0xf3: return rd8(pc + 1) == 0xc3;
        case 0xe9: case 0xeb: case 0xff:
            if (rt_eh_epilog_jump(pc, base, fe, &inside)) return 1;
            if (!inside) return 0;
            pc = inside;
            continue;
        default: return 0;
        }
    }
    return 0;
}

static void rt_eh_run_epilog(uint64_t pc, uint64_t base, uint64_t fe, RtCtx *x, uint64_t ptrs) {
    for (int n = 0; n < 64; n++) {
        uint8_t rex = 0, op = rd8(pc);
        uint64_t inside;
        if ((op & 0xf0) == 0x40) { rex = op & 0x0f; pc++; op = rd8(pc); }
        switch (op) {
        case 0x58: case 0x59: case 0x5a: case 0x5b: case 0x5c: case 0x5d: case 0x5e: case 0x5f:
            rt_eh_set_gpr(x, ptrs, (unsigned)(op - 0x58) + (rex & 1u) * 8u, RT_RSP(x));
            RT_RSP(x) += 8;
            pc++;
            continue;
        case 0x81:
            RT_RSP(x) += (uint64_t)(int64_t)(int32_t)rd32(pc + 2);
            pc += 6;
            continue;
        case 0x83:
            RT_RSP(x) += (uint64_t)(int64_t)(int8_t)rd8(pc + 2);
            pc += 3;
            continue;
        case 0x8d: {
            uint8_t modrm = rd8(pc + 1);
            uint64_t r = x->Gpr[(modrm & 7u) + (rex & 1u) * 8u];
            if ((modrm >> 6) == 1) { RT_RSP(x) = r + (uint64_t)(int64_t)(int8_t)rd8(pc + 2); pc += 3; }
            else { RT_RSP(x) = r + (uint64_t)(int64_t)(int32_t)rd32(pc + 2); pc += 6; }
            continue;
        }
        case 0xc2:
            x->Rip = rd64(RT_RSP(x));
            RT_RSP(x) += 8 + rd16(pc + 1);
            return;
        case 0xc3: case 0xf3:
            x->Rip = rd64(RT_RSP(x));
            RT_RSP(x) += 8;
            return;
        case 0xe9: case 0xeb: case 0xff:
            if (!rt_eh_epilog_jump(pc, base, fe, &inside) && inside) {
                pc = inside;
                continue;
            }
            /* A tail call: the frame is gone and the return address is on top. */
            x->Rip = rd64(RT_RSP(x));
            RT_RSP(x) += 8;
            return;
        default: return;
        }
    }
}

/* Unwinds one frame of the function `fe` (a RUNTIME_FUNCTION at a guest address) at `pc` in
   module `base`: `x` becomes the caller's context. Returns the language handler of type `type`
   (UNW_FLAG_EHANDLER or UHANDLER) and its data, or 0. */
static uint64_t rt_eh_virtual_unwind_fn(uint32_t type, uint64_t base, uint64_t pc, uint64_t fe, RtCtx *x,
                                        uint64_t *handler_data, uint64_t *frame_out, uint64_t ptrs) {
    uint64_t frame = RT_RSP(x);
    uint32_t prolog_off = 0xffffffffu;
    int mach_frame = 0;
    uint8_t flags = 0;
    uint64_t info = 0, hdata = 0;
    *frame_out = frame;
    for (int depth = 0; depth < 32; depth++) {
        info = base + rd32(fe + 8);
        uint8_t vf = rd8(info), prolog = rd8(info + 1), count = rd8(info + 2), fr = rd8(info + 3);
        flags = vf >> 3;
        hdata = info + 4 + 2u * (uint64_t)((count + 1u) & ~1u);
        if ((vf & 7) != 1 && (vf & 7) != 2) return 0;
        if (fr & 0xf) frame = x->Gpr[fr & 0xf] - (uint64_t)(fr >> 4) * 16u;
        uint64_t begin = base + rd32(fe);
        if (pc >= begin && pc < begin + prolog) {
            prolog_off = (uint32_t)(pc - begin);
        } else {
            prolog_off = 0xffffffffu;
            if (count && rt_eh_in_epilog(pc, base, fe)) {
                rt_eh_run_epilog(pc, base, fe, x, ptrs);
                *frame_out = frame;
                return 0;
            }
        }
        for (unsigned i = 0; i < count; i += rt_eh_opcode_slots(rd16(info + 4 + 2u * i))) {
            uint16_t code = rd16(info + 4 + 2u * i);
            unsigned off = code & 0xff, op = (code >> 8) & 0xf, opinfo = (code >> 12) & 0xf;
            uint64_t arg = info + 4 + 2u * (i + 1);
            if (prolog_off < off) continue;
            switch (op) {
            case UWOP_PUSH_NONVOL:
                rt_eh_set_gpr(x, ptrs, opinfo, RT_RSP(x));
                RT_RSP(x) += 8;
                break;
            case UWOP_ALLOC_LARGE:
                RT_RSP(x) += opinfo ? (uint64_t)rd32(arg) : (uint64_t)rd16(arg) * 8u;
                break;
            case UWOP_ALLOC_SMALL:
                RT_RSP(x) += (uint64_t)(opinfo + 1) * 8u;
                break;
            case UWOP_SET_FPREG:
                RT_RSP(x) = *frame_out = frame;
                break;
            case UWOP_SAVE_NONVOL:
                rt_eh_set_gpr(x, ptrs, opinfo, frame + (uint64_t)rd16(arg) * 8u);
                break;
            case UWOP_SAVE_NONVOL_FAR:
                rt_eh_set_gpr(x, ptrs, opinfo, frame + rd32(arg));
                break;
            case UWOP_SAVE_XMM128:
                rt_eh_set_xmm(x, ptrs, opinfo, frame + (uint64_t)rd16(arg) * 16u);
                break;
            case UWOP_SAVE_XMM128_FAR:
                rt_eh_set_xmm(x, ptrs, opinfo, frame + rd32(arg));
                break;
            case UWOP_PUSH_MACHFRAME:
                if (opinfo) RT_RSP(x) += 8;
                x->Rip = rd64(RT_RSP(x));
                RT_RSP(x) = rd64(RT_RSP(x) + 24);
                mach_frame = 1;
                break;
            default: /* UWOP_EPILOG (version 2) carries no unwind effect here */
                break;
            }
        }
        if (!(flags & RT_UNW_FLAG_CHAININFO)) break;
        fe = hdata; /* the chained RUNTIME_FUNCTION */
    }
    if (!mach_frame) {
        x->Rip = rd64(RT_RSP(x));
        RT_RSP(x) += 8;
    }
    if (!(flags & type)) return 0;
    if (prolog_off != 0xffffffffu) return 0;
    if (handler_data) *handler_data = hdata + 4;
    return base + rd32(hdata);
}

/* ---- calls into guest code from native code ---- */
static RtEhCall *rt_eh_find_call(uint64_t rsp_after_return) {
    for (RtEhCall *k = g_eh_calls; k; k = k->outer)
        if (k->slot + 8 == rsp_after_return) return k;
    return NULL;
}

/* Calls guest `fn(a0..a3)` below the guest stack pointer of `c` and returns rax. `k` describes
   the call for unwinding (its kind and ctx are set by the caller). */
static uint64_t rt_eh_call(CpuState *c, uint64_t fn, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, RtEhCall *k) {
    CpuState cb = *c;
    cb.rsp = ((c->rsp - 0x80u) & ~0xFULL) - 0x20u;
    cb.rcx = a0; cb.rdx = a1; cb.r8 = a2; cb.r9 = a3;
    cb.df = 0;
    k->slot = cb.rsp - 8;
    if (k->ctx) { k->saved = *k->ctx; k->ctx = &k->saved; }
    k->outer = g_eh_calls;
    g_eh_calls = k;
    rt_call_indirect(&cb, fn, RT_EH_SENTINEL);
    g_eh_calls = k->outer;
    return cb.rax;
}

/* ---- contexts ---- */
static void rt_eh_capture(const CpuState *c, uint64_t rip, RtCtx *x) {
    memset(x, 0, sizeof(*x));
    x->ContextFlags = 0x10000Fu; /* CONTEXT_FULL | CONTEXT_SEGMENTS */
    x->MxCsr = x->FltMxCsr = rt_mxcsr;
    x->FltMxCsrMask = 0xFFFFu;
    x->ControlWord = rt_x87_fpcw;
    x->SegCs = 0x33; x->SegDs = x->SegEs = x->SegSs = x->SegGs = 0x2b; x->SegFs = 0x53;
    x->EFlags = (uint32_t)rt_rflags(c);
    x->Gpr[0] = c->rax; x->Gpr[1] = c->rcx; x->Gpr[2] = c->rdx; x->Gpr[3] = c->rbx;
    x->Gpr[4] = c->rsp; x->Gpr[5] = c->rbp; x->Gpr[6] = c->rsi; x->Gpr[7] = c->rdi;
    x->Gpr[8] = c->r8; x->Gpr[9] = c->r9; x->Gpr[10] = c->r10; x->Gpr[11] = c->r11;
    x->Gpr[12] = c->r12; x->Gpr[13] = c->r13; x->Gpr[14] = c->r14; x->Gpr[15] = c->r15;
    x->Rip = rip;
    memcpy(x->Xmm, c->xmm, sizeof(x->Xmm));
}

static void rt_eh_load(CpuState *c, const RtCtx *x) {
    c->rax = x->Gpr[0]; c->rcx = x->Gpr[1]; c->rdx = x->Gpr[2]; c->rbx = x->Gpr[3];
    c->rsp = x->Gpr[4]; c->rbp = x->Gpr[5]; c->rsi = x->Gpr[6]; c->rdi = x->Gpr[7];
    c->r8 = x->Gpr[8]; c->r9 = x->Gpr[9]; c->r10 = x->Gpr[10]; c->r11 = x->Gpr[11];
    c->r12 = x->Gpr[12]; c->r13 = x->Gpr[13]; c->r14 = x->Gpr[14]; c->r15 = x->Gpr[15];
    rt_set_rflags(c, x->EFlags);
    memcpy(c->xmm, x->Xmm, sizeof(x->Xmm));
    if (rt_mxcsr != x->MxCsr) {
        unsigned rc = (x->MxCsr >> 13) & 3u;
        rt_mxcsr = x->MxCsr;
        fesetround(rc == 0 ? FE_TONEAREST : rc == 1 ? FE_DOWNWARD : rc == 2 ? FE_UPWARD : FE_TOWARDZERO);
    }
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

/* Continue at ctx in the live lifted frame whose guest frame holds ctx->Rsp. */
__attribute__((noreturn)) static void rt_eh_jump(const RtCtx *ctx) {
    RtEhFrame *f = rt_eh_top;
    while (f && f->entry_rsp <= RT_RSP(ctx)) f = f->outer;
    if (!f) {
        char at[160];
        rt_eh_describe(ctx->Rip, at, sizeof(at));
        fflush(stdout);
        fprintf(stderr, "[rosettost trap] an exception handler continues at %s, but no live function can resume there\n", at);
        rt_run_exit_hook();
        _exit(125);
    }
    if (rt_eh_tracing()) {
        char at[160];
        rt_eh_describe(ctx->Rip, at, sizeof(at));
        fprintf(stderr, "[eh] resume at %s rsp=0x%llx\n", at, (unsigned long long)RT_RSP(ctx));
    }
    rt_eh_load(f->cpu, ctx);
    const void *limit = f->low ? f->low : (const void *)f;
    rt_eh_drop_native_below(limit);
#ifdef RT_CRT_GLUE
    rt_sj_drop_below(limit);
#endif
    f->resume = ctx->Rip;
    _longjmp(f->jb, 1); /* pairs with the _setjmp in the lifted function */
}

void rt_eh_no_resume_label(RtEhFrame *f, uint32_t fn_rva) {
    char at[160];
    rt_eh_describe(f->resume, at, sizeof(at));
    fflush(stdout);
    fprintf(stderr, "[rosettost trap] an exception handler continues at %s, which lifted function fn_%x has no resume point for\n", at, fn_rva);
    rt_run_exit_hook();
    _exit(125);
}

/* Continue at ctx. `here` is the guest return address of the call into the runtime: when ctx is
   that call's own context, the lowering just returns with the registers loaded. */
static void rt_eh_resume(CpuState *c, uint64_t here, const RtCtx *ctx) {
    if (here && ctx->Rip == here && RT_RSP(ctx) == c->rsp) {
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
    uint64_t pc = ctx->Rip, sp = RT_RSP(ctx);
    int r = rt_eh_unwind_frame_inner(type, d, ctx, call);
    if (rt_eh_tracing()) {
        char at[160];
        rt_eh_describe(pc, at, sizeof(at));
        fprintf(stderr, "[eh] %s frame pc=%s rsp=0x%llx -> est=0x%llx handler=0x%llx call=%d next pc=0x%llx rsp=0x%llx\n",
                type == RT_UNW_FLAG_UHANDLER ? "unwind" : type == RT_UNW_FLAG_EHANDLER ? "search" : "walk", at,
                (unsigned long long)sp, (unsigned long long)d->EstablisherFrame, (unsigned long long)d->LanguageHandler,
                *call ? (*call)->kind : -1, (unsigned long long)ctx->Rip, (unsigned long long)RT_RSP(ctx));
    }
    return r;
}
static int rt_eh_unwind_frame_inner(uint32_t type, RtDispCtx *d, RtCtx *ctx, RtEhCall **call) {
    *call = NULL;
    d->ImageBase = 0;
    d->ScopeIndex = 0;
    d->ControlPc = ctx->Rip;
    d->FunctionEntry = 0;
    d->LanguageHandler = 0;
    d->HandlerData = 0;
    /* The entry point and thread start routines return to 0.
       shortcut: so do guest callbacks the other glue calls (qsort comparators, window
       procedures, atexit handlers): an exception thrown in one counts as unhandled there instead
       of unwinding into the guest code that called the API. Give rt_crt_call_guest and the GUI
       glue a sentinel frame like rt_eh_call's once an app needs exceptions to cross them. */
    if (ctx->Rip == 0) return 0;
    if (ctx->Rip == RT_EH_SENTINEL) {
        RtEhCall *k = rt_eh_find_call(RT_RSP(ctx));
        if (!k) return 0;
        *call = k;
        d->EstablisherFrame = RT_RSP(ctx);
        *ctx = *k->ctx;
        return 1;
    }
    uint64_t base = 0, fe = rt_eh_lookup(ctx->Rip, &base);
    if (fe) {
        d->FunctionEntry = fe;
        d->ImageBase = base;
        d->LanguageHandler = rt_eh_virtual_unwind_fn(type, base, ctx->Rip, fe, ctx, &d->HandlerData, &d->EstablisherFrame, 0);
        return 1;
    }
    if (!rt_eh_in_guest(ctx->Rip)) return 0;
    /* A leaf function: only the return address is on the stack. */
    d->EstablisherFrame = RT_RSP(ctx);
    ctx->Rip = rd64(RT_RSP(ctx));
    RT_RSP(ctx) += 8;
    return 1;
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
   rax = retval. With end_frame 0 (an exit unwind) it unwinds the whole stack and returns. */
static void rt_eh_unwind_ex(CpuState *c, uint64_t here, uint64_t end_frame, uint64_t target_ip, RtExcRec *rec,
                            uint64_t retval, RtCtx *context, uint64_t history) {
    _Alignas(16) RtCtx local_ctx, new_ctx;
    RtExcRec local_rec;
    RtDispCtx d;
    RtEhCall *k;
    if (!context) context = &local_ctx;
    rt_eh_capture(c, here, context);
    new_ctx = *context;
    if (!rec) {
        memset(&local_rec, 0, sizeof(local_rec));
        local_rec.ExceptionCode = RT_STATUS_UNWIND;
        local_rec.ExceptionAddress = context->Rip;
        rec = &local_rec;
    }
    rec->ExceptionFlags |= RT_EH_UNWINDING | (end_frame ? 0u : RT_EH_EXIT_UNWIND);
    memset(&d, 0, sizeof(d));
    d.EstablisherFrame = RT_RSP(context);
    d.TargetIp = target_ip;
    d.ContextRecord = RT_P2U(context);
    d.HistoryTable = history;
    for (int n = 0; n < 1000000; n++) {
        if (!rt_eh_unwind_frame(RT_UNW_FLAG_UHANDLER, &d, &new_ctx, &k)) break;
        if (k) {
            if (k->kind == RT_EH_CALL_UNWIND) {
                /* An unwind started inside a termination handler: carry on from the frame whose
                   handler is running, as ntdll's collided-unwind handler does. */
                uint64_t frame;
                rt_eh_copy_dispatch(&d, k->disp);
                *context = new_ctx = *RT_U2P(RtCtx, d.ContextRecord);
                d.ContextRecord = RT_P2U(context);
                if (d.FunctionEntry) rt_eh_virtual_unwind_fn(0, d.ImageBase, d.ControlPc, d.FunctionEntry, &new_ctx, NULL, &frame, 0);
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
            uint32_t disp = rt_eh_call_handler(c, RT_EH_CALL_UNWIND, rec, RT_U2P(RtCtx, d.ContextRecord), &d, context);
            if (disp == RT_EXC_COLLIDED) {
                uint64_t frame;
                *context = new_ctx = *RT_U2P(RtCtx, d.ContextRecord);
                d.ContextRecord = RT_P2U(context);
                if (d.FunctionEntry) rt_eh_virtual_unwind_fn(0, d.ImageBase, d.ControlPc, d.FunctionEntry, &new_ctx, NULL, &frame, 0);
                rec->ExceptionFlags |= RT_EH_COLLIDED_UNWIND;
                goto unwind_done;
            }
            if (disp != RT_EXC_CONTINUE_SEARCH) rt_eh_raise_status(c, here, RT_STATUS_INVALID_DISPOSITION, rec);
            rec->ExceptionFlags &= ~RT_EH_COLLIDED_UNWIND;
        }
        if (end_frame && d.EstablisherFrame == end_frame) {
            context->Gpr[0] = retval;
            context->Rip = target_ip;
            rt_eh_restore(c, here, context, rec);
            return;
        }
        *context = new_ctx;
    }
    if (end_frame) {
        /* The target frame is not on the stack. */
        rt_eh_raise_status(c, here, RT_STATUS_INVALID_UNWIND_TARGET, rec);
    }
}

/* ---- vectored handlers and the top-level filter ---- */
/* A registration stays in its list while a dispatch is calling it (refs counts the list's
   own reference plus the calls in progress), so removing a handler from inside another one is
   safe, and a removed handler is not called afterwards. */
typedef struct RtEhVeh { struct RtEhVeh *next; uint64_t fn; uint32_t refs; uint32_t removed; } RtEhVeh;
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
    RtDispCtx d;
    RtEhCall *k;
    uint64_t nested_frame = 0;
    uint8_t history[0xd8];
    memset(history, 0, sizeof(history));
    memset(&d, 0, sizeof(d));
    d.ContextRecord = RT_P2U(&context);
    d.HistoryTable = RT_P2U(history);
    for (int n = 0; n < 1000000; n++) {
        if (!rt_eh_unwind_frame(RT_UNW_FLAG_EHANDLER, &d, &context, &k)) return 0;
        if (k) {
            if (k->kind == RT_EH_CALL_EXCEPTION) {
                /* Raised inside a handler of another dispatch: a nested exception. */
                rec->ExceptionFlags |= RT_EH_NESTED_CALL;
                if (k->disp->EstablisherFrame > nested_frame) nested_frame = k->disp->EstablisherFrame;
                continue;
            }
            if (k->kind == RT_EH_CALL_UNWIND) {
                uint64_t frame;
                rt_eh_copy_dispatch(&d, k->disp);
                context = *RT_U2P(RtCtx, d.ContextRecord);
                d.ContextRecord = RT_P2U(&context);
                if (d.FunctionEntry) rt_eh_virtual_unwind_fn(0, d.ImageBase, d.ControlPc, d.FunctionEntry, &context, NULL, &frame, 0);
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
                uint64_t frame;
                context = *RT_U2P(RtCtx, d.ContextRecord);
                d.ContextRecord = RT_P2U(&context);
                if (d.FunctionEntry) rt_eh_virtual_unwind_fn(0, d.ImageBase, d.ControlPc, d.FunctionEntry, &context, NULL, &frame, 0);
                goto unwind_done;
            }
            default:
                rt_eh_raise_status(c, here, RT_STATUS_INVALID_DISPOSITION, rec);
            }
        }
    }
    return 0;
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
        if (r == -1) return;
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
    rt_eh_dispatch(c, here, rec, &ctx);
    rt_eh_resume(c, here, &ctx);
}

static void rt_eh_raise_status(CpuState *c, uint64_t here, uint32_t status, RtExcRec *nested) {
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
    return ctx.Rip;
}

void rt_eh_fast_fail(CpuState *c, uint64_t rip) {
    char at[160];
    rt_eh_describe(rip, at, sizeof(at));
    fflush(stdout);
    fprintf(stderr, "[rosettost] fast fail (code %llu) at %s\n", (unsigned long long)(uint32_t)c->rcx, at);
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
        uint64_t jb = rec->ExceptionInformation[0];
        ctx->Gpr[3] = rd64(jb + 0x08); ctx->Gpr[4] = rd64(jb + 0x10); ctx->Gpr[5] = rd64(jb + 0x18);
        ctx->Gpr[6] = rd64(jb + 0x20); ctx->Gpr[7] = rd64(jb + 0x28); ctx->Gpr[12] = rd64(jb + 0x30);
        ctx->Gpr[13] = rd64(jb + 0x38); ctx->Gpr[14] = rd64(jb + 0x40); ctx->Gpr[15] = rd64(jb + 0x48);
        ctx->Rip = rd64(jb + 0x50);
        ctx->MxCsr = rd32(jb + 0x58);
        memcpy(&ctx->Xmm[6], (const void *)(uintptr_t)(jb + 0x60), 10 * 16);
    } else if (rec && rec->ExceptionCode == RT_STATUS_UNWIND_CONSOLIDATE && rec->NumberParameters >= 1) {
        uint64_t cb = rec->ExceptionInformation[0];
        if (rt_eh_tracing()) fprintf(stderr, "[eh] consolidate callback 0x%llx\n", (unsigned long long)cb);
        if (cb == RT_P2U(&g_eh_native_consolidate_tag)) {
            ctx->Rip = rt_eh_native_consolidate(c, rec, ctx);
        } else {
            RtEhCall k;
            memset(&k, 0, sizeof(k));
            k.kind = RT_EH_CALL_CONSOLIDATE;
            k.ctx = ctx;
            ctx->Rip = rt_eh_call(c, cb, RT_P2U(rec), 0, 0, 0, &k);
        }
    }
    rt_eh_resume(c, here, ctx);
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

/* ---- the API lowerings ---- */
#define RT_EH_ARG(i) ((i) < 4 ? ((i) == 0 ? c->rcx : (i) == 1 ? c->rdx : (i) == 2 ? c->r8 : c->r9) : rd64(c->rsp + 8u * (uint64_t)(i)))

static void rt_eh_api_capture_context(CpuState *c) {
    uint64_t here = rt_eh_ret;
    if (c->rcx) rt_eh_capture(c, here, RT_U2P(RtCtx, c->rcx));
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
        RtEhCall *k = rt_eh_find_call(RT_RSP(ctx));
        frame = RT_RSP(ctx);
        if (k) *ctx = *k->ctx;
        else { ctx->Rip = 0; }
    } else {
        handler = rt_eh_virtual_unwind_fn(type, base, pc, fe, ctx, &hdata, &frame, ptrs);
    }
    if (data_out) wr64(data_out, handler ? hdata : 0);
    if (frame_out) wr64(frame_out, frame);
    c->rax = handler;
}
static void rt_eh_api_unwind_ex(CpuState *c) {
    uint64_t here = rt_eh_ret;
    rt_eh_unwind_ex(c, here, c->rcx, c->rdx, RT_U2P(RtExcRec, c->r8), c->r9, RT_U2P(RtCtx, RT_EH_ARG(4)), RT_EH_ARG(5));
}
static void rt_eh_api_unwind(CpuState *c) {
    uint64_t here = rt_eh_ret;
    rt_eh_unwind_ex(c, here, c->rcx, c->rdx, RT_U2P(RtExcRec, c->r8), c->r9, NULL, 0);
}
static void rt_eh_api_restore_context(CpuState *c) {
    uint64_t here = rt_eh_ret;
    RtCtx *ctx = RT_U2P(RtCtx, c->rcx);
    rt_eh_restore(c, here, ctx, RT_U2P(RtExcRec, c->rdx));
}
static void rt_eh_api_rtl_raise_exception(CpuState *c) {
    uint64_t here = rt_eh_ret;
    RtExcRec *rec = RT_U2P(RtExcRec, c->rcx);
    if (!rec) return;
    rec->ExceptionAddress = here;
    rt_eh_raise(c, here, rec);
}
static void rt_eh_api_raise_exception(CpuState *c) {
    uint64_t here = rt_eh_ret;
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
    uint64_t here = rt_eh_ret;
    uint32_t skip = (uint32_t)c->rcx, want = (uint32_t)c->rdx, got = 0;
    uint64_t out = c->r8, hash_out = c->r9, hash = 0;
    _Alignas(16) RtCtx ctx;
    RtDispCtx d;
    RtEhCall *k;
    rt_eh_capture(c, here, &ctx);
    memset(&d, 0, sizeof(d));
    for (uint32_t i = 0; got < want && i < 4096; i++) {
        if (ctx.Rip == 0) break;
        if (ctx.Rip != RT_EH_SENTINEL) {
            if (i >= skip) { wr64(out + 8u * got, ctx.Rip); hash += ctx.Rip; got++; }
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
    uint64_t here = rt_eh_ret;
    RtExcRec r;
    memset(&r, 0, sizeof(r));
    r.ExceptionCode = RT_STATUS_BREAKPOINT;
    r.ExceptionAddress = here;
    r.NumberParameters = 1;
    rt_eh_raise(c, here, &r);
}
