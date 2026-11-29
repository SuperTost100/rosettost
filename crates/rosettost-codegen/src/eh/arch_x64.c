/* ===================== x64 specifics of the exception runtime =====================
   The CONTEXT and DISPATCHER_CONTEXT layouts, the .pdata format and the UNWIND_INFO
   interpreter, and how native code captures, loads and calls guest state. seh.c builds the
   dispatcher on them. */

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
#define RT_EH_SP(x) ((x)->Gpr[4])
#define RT_EH_PC(x) ((x)->Rip)
#define RT_EH_RETV(x) ((x)->Gpr[0])
/* The guest stack pointer in CpuState, the return value of a guest call, and the guest return
   address of the current call to an exception lowering. */
#define RT_EH_CSP(c) ((c)->rsp)
#define RT_EH_CRET(c) ((c)->rax)
#define RT_EH_HERE(c) (rt_eh_ret)
/* x64 contexts carry no flag saying that Rip is a return address. */
#define RT_EH_CTX_MARK_CALL(x) ((void)(x))
#define RT_EH_ARG(i) ((i) < 4 ? ((i) == 0 ? c->rcx : (i) == 1 ? c->rdx : (i) == 2 ? c->r8 : c->r9) : rd64(c->rsp + 8u * (uint64_t)(i)))

typedef struct RtDispCtx {
    uint64_t ControlPc, ImageBase, FunctionEntry, EstablisherFrame, TargetIp;
    uint64_t ContextRecord, LanguageHandler, HandlerData, HistoryTable;
    uint32_t ScopeIndex, Fill0;
} RtDispCtx;
_Static_assert(sizeof(RtDispCtx) == 0x50, "DISPATCHER_CONTEXT size");

/* ---- .pdata: RUNTIME_FUNCTION { BeginAddress, EndAddress, UnwindData } ---- */
#define RT_EH_PDATA_ENTRY 12u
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
static int rt_eh_entry_holds(uint64_t e, uint64_t base, uint64_t pc) {
    return pc >= base + rd32(e) && pc < base + rd32(e + 4);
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
            rt_eh_set_gpr(x, ptrs, (unsigned)(op - 0x58) + (rex & 1u) * 8u, RT_EH_SP(x));
            RT_EH_SP(x) += 8;
            pc++;
            continue;
        case 0x81:
            RT_EH_SP(x) += (uint64_t)(int64_t)(int32_t)rd32(pc + 2);
            pc += 6;
            continue;
        case 0x83:
            RT_EH_SP(x) += (uint64_t)(int64_t)(int8_t)rd8(pc + 2);
            pc += 3;
            continue;
        case 0x8d: {
            uint8_t modrm = rd8(pc + 1);
            uint64_t r = x->Gpr[(modrm & 7u) + (rex & 1u) * 8u];
            if ((modrm >> 6) == 1) { RT_EH_SP(x) = r + (uint64_t)(int64_t)(int8_t)rd8(pc + 2); pc += 3; }
            else { RT_EH_SP(x) = r + (uint64_t)(int64_t)(int32_t)rd32(pc + 2); pc += 6; }
            continue;
        }
        case 0xc2:
            x->Rip = rd64(RT_EH_SP(x));
            RT_EH_SP(x) += 8 + rd16(pc + 1);
            return;
        case 0xc3: case 0xf3:
            x->Rip = rd64(RT_EH_SP(x));
            RT_EH_SP(x) += 8;
            return;
        case 0xe9: case 0xeb: case 0xff:
            if (!rt_eh_epilog_jump(pc, base, fe, &inside) && inside) {
                pc = inside;
                continue;
            }
            /* A tail call: the frame is gone and the return address is on top. */
            x->Rip = rd64(RT_EH_SP(x));
            RT_EH_SP(x) += 8;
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
    uint64_t frame = RT_EH_SP(x);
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
                rt_eh_set_gpr(x, ptrs, opinfo, RT_EH_SP(x));
                RT_EH_SP(x) += 8;
                break;
            case UWOP_ALLOC_LARGE:
                RT_EH_SP(x) += opinfo ? (uint64_t)rd32(arg) : (uint64_t)rd16(arg) * 8u;
                break;
            case UWOP_ALLOC_SMALL:
                RT_EH_SP(x) += (uint64_t)(opinfo + 1) * 8u;
                break;
            case UWOP_SET_FPREG:
                RT_EH_SP(x) = *frame_out = frame;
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
                if (opinfo) RT_EH_SP(x) += 8;
                x->Rip = rd64(RT_EH_SP(x));
                RT_EH_SP(x) = rd64(RT_EH_SP(x) + 24);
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
        x->Rip = rd64(RT_EH_SP(x));
        RT_EH_SP(x) += 8;
    }
    if (!(flags & type)) return 0;
    if (prolog_off != 0xffffffffu) return 0;
    if (handler_data) *handler_data = hdata + 4;
    return base + rd32(hdata);
}

/* ---- guest state ---- */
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

/* Writes a captured context to a CONTEXT the guest owns. Windows writes ContextFlags through the
   end of the XMM save area (0x30 to 0x300) but not the debug registers (0x48 to 0x78), the home
   area or the AVX part. Free Pascal passes buffers that end before the AVX part, so writing the
   whole CONTEXT overwrote its stack frame. */
static void rt_eh_store_ctx(RtCtx *dst, const RtCtx *src) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    memcpy(d + 0x30, s + 0x30, 0x48 - 0x30);
    memcpy(d + 0x78, s + 0x78, 0x300 - 0x78);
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

/* Sets up `cb` (a copy of c) to call guest code with a0..a3 below c's stack, and returns the
   stack pointer the call returns with. */
static uint64_t rt_eh_arch_prepare_call(CpuState *cb, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, const uint64_t *nonvol) {
    (void)nonvol;
    cb->rsp = ((cb->rsp - 0x80u) & ~0xFULL) - 0x20u;
    cb->rcx = a0; cb->rdx = a1; cb->r8 = a2; cb->r9 = a3;
    cb->df = 0;
    return cb->rsp;
}

/* The caller of a function without unwind data: only the return address is on the stack. */
static void rt_eh_unwind_leaf(RtCtx *ctx) {
    ctx->Rip = rd64(RT_EH_SP(ctx));
    RT_EH_SP(ctx) += 8;
}
/* The pc to look the frame's function up with. */
static uint64_t rt_eh_lookup_pc(RtDispCtx *d, const RtCtx *ctx) {
    (void)d;
    return ctx->Rip;
}
/* Unwinds the frame `d` describes again from its own context (a collided unwind). */
static void rt_eh_reunwind(const RtDispCtx *d, RtCtx *ctx) {
    uint64_t frame;
    if (d->FunctionEntry) rt_eh_virtual_unwind_fn(0, d->ImageBase, d->ControlPc, d->FunctionEntry, ctx, NULL, &frame, 0);
}

#define RT_EH_FASTFAIL_CODE(c) ((c)->rcx)
/* Funclets get the frame's nonvolatile registers only on ARM64. */
#define RT_EH_SET_NONVOL(d, ctx) ((void)(d), (void)(ctx))
#define RT_EH_D_NONVOL(d) ((const uint64_t *)0)
/* STATUS_LONGJUMP: the registers of an MSVC x64 _JUMP_BUFFER. */
static void rt_eh_load_jmp_buf(RtCtx *ctx, uint64_t jb) {
    ctx->Gpr[3] = rd64(jb + 0x08); ctx->Gpr[4] = rd64(jb + 0x10); ctx->Gpr[5] = rd64(jb + 0x18);
    ctx->Gpr[6] = rd64(jb + 0x20); ctx->Gpr[7] = rd64(jb + 0x28); ctx->Gpr[12] = rd64(jb + 0x30);
    ctx->Gpr[13] = rd64(jb + 0x38); ctx->Gpr[14] = rd64(jb + 0x40); ctx->Gpr[15] = rd64(jb + 0x48);
    ctx->Rip = rd64(jb + 0x50);
    ctx->MxCsr = rd32(jb + 0x58);
    memcpy(&ctx->Xmm[6], (const void *)(uintptr_t)(jb + 0x60), 10 * 16);
}
