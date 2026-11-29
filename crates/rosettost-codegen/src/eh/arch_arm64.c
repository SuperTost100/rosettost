/* ===================== ARM64 specifics of the exception runtime =====================
   The ARM64 CONTEXT and DISPATCHER_CONTEXT, the 8-byte .pdata records, and RtlVirtualUnwind's
   interpreter for .xdata unwind codes and packed unwind data (the formats of Microsoft's
   "ARM64 exception handling" document). seh.c builds the dispatcher on them.

   Differences from x64 that the dispatcher keeps:
   - The establisher frame of a function is its stack pointer at entry (sp after unwinding it).
   - A context whose Pc is a return address has CONTEXT_UNWOUND_TO_CALL, and the frame's
     function is looked up at Pc - 4 (the call), so a call that ends a function still finds it.
     DISPATCHER_CONTEXT.ControlPcIsUnwound tells language handlers the same.
   - Funclets (filters, __finally blocks, catch blocks, destructors) run with the nonvolatile
     registers of the frame they belong to (DISPATCHER_CONTEXT.NonVolatileRegisters: x19-x28
     and fp of the frame before it is unwound). */

typedef struct { uint64_t lo, hi; } RtM128;
typedef struct RtCtx {
    uint32_t ContextFlags, Cpsr;
    uint64_t X[31]; /* x0-x28, fp (x29), lr (x30) */
    uint64_t Sp, Pc;
    RtM128 V[32];
    uint32_t Fpcr, Fpsr;
    uint32_t Bcr[8];
    uint64_t Bvr[8];
    uint32_t Wcr[2];
    uint64_t Wvr[2];
} RtCtx;
_Static_assert(sizeof(RtCtx) == 0x390, "ARM64 CONTEXT size");
_Static_assert(__builtin_offsetof(RtCtx, Sp) == 0x100, "CONTEXT.Sp");
_Static_assert(__builtin_offsetof(RtCtx, V) == 0x110, "CONTEXT.V");
_Static_assert(__builtin_offsetof(RtCtx, Fpcr) == 0x310, "CONTEXT.Fpcr");
#define RT_EH_SP(x) ((x)->Sp)
#define RT_EH_PC(x) ((x)->Pc)
#define RT_EH_RETV(x) ((x)->X[0])
#define RT_EH_CSP(c) ((c)->sp)
#define RT_EH_CRET(c) ((c)->x[0])
/* Lifted code links x30 before every call, an API call included. */
#define RT_EH_HERE(c) ((c)->x[30])
#define RT_EH_CTX_UNWOUND 0x20000000u /* CONTEXT_UNWOUND_TO_CALL */
#define RT_EH_CTX_MARK_CALL(x) ((x)->ContextFlags |= RT_EH_CTX_UNWOUND)
/* rt_arm64_call_api passes x0-x3 in rcx..r9 and x4-x7, then the stack arguments, at rsp + 8 * i. */
#define RT_EH_ARG(i) ((i) < 4 ? ((i) == 0 ? c->rcx : (i) == 1 ? c->rdx : (i) == 2 ? c->r8 : c->r9) : rd64(c->rsp + 8u * (uint64_t)(i)))
#define RT_EH_FASTFAIL_CODE(c) ((c)->x[0])

typedef struct RtDispCtx {
    uint64_t ControlPc, ImageBase, FunctionEntry, EstablisherFrame, TargetIp;
    uint64_t ContextRecord, LanguageHandler, HandlerData, HistoryTable;
    uint32_t ScopeIndex;
    uint8_t ControlPcIsUnwound, Fill0[3];
    uint64_t NonVolatileRegisters;
} RtDispCtx;
_Static_assert(sizeof(RtDispCtx) == 0x58, "ARM64 DISPATCHER_CONTEXT size");
#define RT_EH_SET_NONVOL(d, ctx) ((d)->NonVolatileRegisters = RT_P2U(&(ctx)->X[19]))
#define RT_EH_D_NONVOL(d) ((const uint64_t *)(uintptr_t)(d)->NonVolatileRegisters)

/* ---- .pdata: { BeginAddress, UnwindData } ----
   UnwindData's low two bits: 0 = .xdata RVA, 1 and 2 = packed unwind data, 3 = a link to the
   .pdata record of the function a jump island belongs to. */
#define RT_EH_PDATA_ENTRY 8u
static uint32_t rt_a64_fn_len(uint64_t base, uint64_t e) {
    uint32_t u = rd32(e + 4);
    if ((u & 3u) == 3u) return 0;
    if (u & 3u) return ((u >> 2) & 0x7FFu) * 4u;
    return (rd32(base + u) & 0x3FFFFu) * 4u;
}
static uint64_t rt_eh_search_table(uint64_t table, uint32_t n, uint64_t base, uint64_t pc) {
    if (pc < base || !n) return 0;
    uint64_t rva = pc - base;
    uint32_t lo = 0, hi = n;
    while (lo < hi) { /* the first entry starting after rva */
        uint32_t mid = lo + (hi - lo) / 2;
        if (rd32(table + 8u * (uint64_t)mid) <= rva) lo = mid + 1;
        else hi = mid;
    }
    if (!lo) return 0;
    uint64_t e = table + 8u * (uint64_t)(lo - 1);
    /* A link record covers its jump island, up to the next record. */
    if ((rd32(e + 4) & 3u) == 3u) return e;
    return rva - rd32(e) < rt_a64_fn_len(base, e) ? e : 0;
}
static int rt_eh_entry_holds(uint64_t e, uint64_t base, uint64_t pc) {
    return pc >= base + rd32(e) && pc - (base + rd32(e)) < rt_a64_fn_len(base, e);
}

/* ---- the unwind code interpreter ---- */
static unsigned rt_a64_code_len(uint8_t b) {
    if (b < 0xc0) return 1;
    if (b < 0xe0) return 2;
    switch (b) {
    case 0xe0: return 4;
    case 0xe2: return 2;
    case 0xe7: return 3;
    case 0xf8: return 2;
    case 0xf9: return 3;
    case 0xfa: return 4;
    case 0xfb: return 5;
    default: return 1;
    }
}
/* The number of instructions a code sequence describes: up to end or end_c, without the custom
   stack codes (which describe no instruction). */
static unsigned rt_a64_seq_len(const uint8_t *p, const uint8_t *end) {
    unsigned n = 0;
    while (p < end && *p != 0xe4 && *p != 0xe5) {
        if ((*p & 0xf8) != 0xe8) n++;
        p += rt_a64_code_len(*p);
    }
    return n;
}
/* Restores `count` registers saved from x[reg] (or d[reg]) up, `pos` 8-byte slots above sp; a
   negative pos is a pre-indexed save that also allocated -pos slots. KNONVOLATILE_CONTEXT_POINTERS
   on ARM64: x19-x28, fp, lr, then d8-d15. */
static void rt_a64_restore_x(RtCtx *x, uint64_t ptrs, unsigned reg, unsigned count, int pos) {
    uint64_t at = x->Sp + 8u * (uint64_t)(pos > 0 ? pos : 0);
    for (unsigned i = 0; i < count && reg + i < 31; i++) {
        x->X[reg + i] = rd64(at + 8u * i);
        if (ptrs && reg + i >= 19) wr64(ptrs + 8u * (reg + i - 19), at + 8u * i);
    }
    if (pos < 0) x->Sp += 8u * (uint64_t)(-pos);
}
static void rt_a64_restore_d(RtCtx *x, uint64_t ptrs, unsigned reg, unsigned count, int pos) {
    uint64_t at = x->Sp + 8u * (uint64_t)(pos > 0 ? pos : 0);
    for (unsigned i = 0; i < count && reg + i < 32; i++) {
        x->V[reg + i].lo = rd64(at + 8u * i);
        if (ptrs && reg + i >= 8 && reg + i <= 15) wr64(ptrs + 0x60u + 8u * (reg + i - 8), at + 8u * i);
    }
    if (pos < 0) x->Sp += 8u * (uint64_t)(-pos);
}

/* Undoes the operations the codes in [p, end) describe, after skipping the first `skip`
   (already undone, or not yet done). *from_lr is cleared when a code set Pc itself. */
static void rt_a64_run_codes(const uint8_t *p, const uint8_t *end, RtCtx *x, uint64_t ptrs, unsigned skip, int *from_lr) {
    unsigned save_next = 2;
    while (p < end && skip && *p != 0xe4) {
        p += rt_a64_code_len(*p);
        skip--;
    }
    while (p < end) {
        uint8_t b = *p;
        unsigned n = rt_a64_code_len(b);
        if (p + n > end) break;
        uint32_t v = 0;
        for (unsigned i = 0; i < n && i < 4; i++) v = (v << 8) | p[i];
        p += n;
        if (b < 0x20) x->Sp += 16u * (v & 0x1fu);                                     /* alloc_s */
        else if (b < 0x40) rt_a64_restore_x(x, ptrs, 19, save_next, -(int)(v & 0x1fu)); /* save_r19r20_x */
        else if (b < 0x80) rt_a64_restore_x(x, ptrs, 29, 2, (int)(v & 0x3fu));         /* save_fplr */
        else if (b < 0xc0) rt_a64_restore_x(x, ptrs, 29, 2, -(int)(v & 0x3fu) - 1);    /* save_fplr_x */
        else if (b < 0xc8) x->Sp += 16u * (v & 0x7ffu);                                /* alloc_m */
        else if (b < 0xcc) rt_a64_restore_x(x, ptrs, 19 + ((v >> 6) & 0xfu), save_next, (int)(v & 0x3fu));     /* save_regp */
        else if (b < 0xd0) rt_a64_restore_x(x, ptrs, 19 + ((v >> 6) & 0xfu), save_next, -(int)(v & 0x3fu) - 1); /* save_regp_x */
        else if (b < 0xd4) rt_a64_restore_x(x, ptrs, 19 + ((v >> 6) & 0xfu), 1, (int)(v & 0x3fu));             /* save_reg */
        else if (b < 0xd6) rt_a64_restore_x(x, ptrs, 19 + ((v >> 5) & 0xfu), 1, -(int)(v & 0x1fu) - 1);        /* save_reg_x */
        else if (b < 0xd8) {                                                                                    /* save_lrpair */
            rt_a64_restore_x(x, ptrs, 19 + 2u * ((v >> 6) & 7u), 1, (int)(v & 0x3fu));
            rt_a64_restore_x(x, ptrs, 30, 1, (int)(v & 0x3fu) + 1);
        }
        else if (b < 0xda) rt_a64_restore_d(x, ptrs, 8 + ((v >> 6) & 7u), save_next, (int)(v & 0x3fu));        /* save_fregp */
        else if (b < 0xdc) rt_a64_restore_d(x, ptrs, 8 + ((v >> 6) & 7u), save_next, -(int)(v & 0x3fu) - 1);   /* save_fregp_x */
        else if (b < 0xde) rt_a64_restore_d(x, ptrs, 8 + ((v >> 6) & 7u), 1, (int)(v & 0x3fu));                /* save_freg */
        else if (b == 0xde) rt_a64_restore_d(x, ptrs, 8 + ((v >> 5) & 7u), 1, -(int)(v & 0x1fu) - 1);          /* save_freg_x */
        else if (b == 0xe0) x->Sp += 16u * (v & 0xffffffu);                            /* alloc_l */
        else if (b == 0xe1) x->Sp = x->X[29];                                          /* set_fp */
        else if (b == 0xe2) x->Sp = x->X[29] - 8u * (v & 0xffu);                       /* add_fp */
        else if (b == 0xe3) {}                                                         /* nop */
        else if (b == 0xe4) break;                                                     /* end */
        else if (b == 0xe5) continue; /* end_c: the codes up to end are the parent region's prolog */
        else if (b == 0xe6) { save_next += 2; continue; }                              /* save_next */
        else if (b == 0xe7) {                                                          /* save_any_reg */
            unsigned b1 = (v >> 8) & 0xffu, b2 = v & 0xffu;
            unsigned pair = (b1 >> 6) & 1u, neg = (b1 >> 5) & 1u, reg = b1 & 0x1fu, kind = b2 >> 6, o = b2 & 0x3fu;
            if ((b1 & 0x80u) || kind == 3) rt_trap("ARM64 unwind code save_zreg/save_preg (SVE) is not supported");
            unsigned count = pair ? (save_next > 2 ? save_next : 2) : 1;
            /* A pre-indexed save moves sp by o + 1 units of 16 (as LLVM writes and reads it). */
            uint64_t off = neg ? 16u * (o + 1u) : (kind == 2 || pair) ? 16u * o : 8u * o;
            uint64_t at = neg ? x->Sp : x->Sp + off;
            for (unsigned i = 0; i < count; i++) {
                if (kind == 0 && reg + i < 31) x->X[reg + i] = rd64(at + 8u * i);
                else if (kind == 1 && reg + i < 32) x->V[reg + i].lo = rd64(at + 8u * i);
                else if (kind == 2 && reg + i < 32) memcpy(&x->V[reg + i], (const void *)(uintptr_t)(at + 16u * i), 16);
            }
            if (neg) x->Sp += off;
        }
        else if (b == 0xe9) {                                                          /* MSFT_OP_MACHINE_FRAME */
            x->Pc = rd64(x->Sp + 8);
            x->Sp = rd64(x->Sp);
            x->ContextFlags &= ~RT_EH_CTX_UNWOUND;
            *from_lr = 0;
        }
        else if (b == 0xea) {                                                          /* MSFT_OP_CONTEXT */
            memcpy(x, (const void *)(uintptr_t)x->Sp, sizeof(*x));
            *from_lr = 0;
        }
        else if (b == 0xec) x->ContextFlags &= ~RT_EH_CTX_UNWOUND;                        /* MSFT_OP_CLEAR_UNWOUND_TO_CALL */
        else if (b == 0xfc) {} /* pac_sign_lr: lifted code never signs lr (PAC instructions run as hints) */
        else {
            char msg[96];
            snprintf(msg, sizeof(msg), "ARM64 unwind code 0x%02x is not supported", b);
            rt_trap(msg);
        }
        save_next = 2;
    }
}

/* A function with an .xdata record. Returns the language handler when pc is in the body. */
static uint64_t rt_a64_unwind_xdata(uint64_t base, uint64_t pc, uint64_t fe, RtCtx *x, uint64_t *hdata, uint64_t ptrs,
                                    int *from_lr, int body) {
    uint64_t info = base + rd32(fe + 4);
    uint32_t h = rd32(info);
    uint32_t fnlen = h & 0x3ffffu, has_x = (h >> 20) & 1u, e = (h >> 21) & 1u;
    uint32_t epilogs = (h >> 22) & 0x1fu, words = (h >> 27) & 0x1fu;
    uint64_t p = info + 4;
    if (!epilogs && !words) {
        uint32_t ext = rd32(p);
        epilogs = ext & 0xffffu;
        words = (ext >> 16) & 0xffu;
        p += 4;
    }
    uint64_t scopes = p;
    if (!e) p += 4u * (uint64_t)epilogs;
    const uint8_t *codes = (const uint8_t *)(uintptr_t)p, *end = codes + 4u * words;
    uint32_t off = (uint32_t)((pc - base - rd32(fe)) / 4u);
    if (!body) {
        unsigned plen = rt_a64_seq_len(codes, end);
        if (off < plen) { /* in the prolog: only the first `off` instructions ran */
            rt_a64_run_codes(codes, end, x, ptrs, plen - off, from_lr);
            return 0;
        }
        if (!e) {
            for (uint32_t i = 0; i < epilogs; i++) {
                uint32_t s = rd32(scopes + 4u * i), start = s & 0x3ffffu, idx = s >> 22;
                if (off < start) break;
                if (idx >= 4u * words) continue;
                unsigned elen = rt_a64_seq_len(codes + idx, end);
                if (off - start <= elen) { /* in this epilog (its ret included) */
                    rt_a64_run_codes(codes + idx, end, x, ptrs, off - start, from_lr);
                    return 0;
                }
            }
        } else if (epilogs < 4u * words) {
            unsigned elen = rt_a64_seq_len(codes + epilogs, end) + 1; /* and the ret */
            if (fnlen >= elen && off >= fnlen - elen && off < fnlen) {
                rt_a64_run_codes(codes + epilogs, end, x, ptrs, off - (fnlen - elen), from_lr);
                return 0;
            }
        }
    }
    rt_a64_run_codes(codes, end, x, ptrs, 0, from_lr);
    if (!has_x) return 0;
    *hdata = p + 4u * words + 4u;
    return base + rd32(p + 4u * words);
}

/* Packed unwind data: the canonical prolog the fields describe, turned into unwind codes. */
typedef struct { uint8_t b[4]; uint8_t n; uint8_t in_epilog; } RtA64Code;
static void rt_a64_push(RtA64Code *list, unsigned *count, uint32_t v, unsigned n, int in_epilog) {
    if (*count >= 32) return;
    RtA64Code *k = &list[(*count)++];
    k->n = (uint8_t)n;
    k->in_epilog = (uint8_t)in_epilog;
    for (unsigned i = 0; i < n; i++) k->b[i] = (uint8_t)(v >> (8u * (n - 1 - i)));
}
static void rt_a64_push_alloc(RtA64Code *list, unsigned *count, uint32_t bytes) {
    uint32_t units = bytes / 16u;
    if (units < 32) rt_a64_push(list, count, units, 1, 1);
    else rt_a64_push(list, count, 0xc000u | (units & 0x7ffu), 2, 1);
}
static void rt_a64_unwind_packed(uint64_t base, uint64_t pc, uint64_t fe, RtCtx *x, uint64_t ptrs, int body) {
    uint32_t w = rd32(fe + 4);
    uint32_t flag = w & 3u, fnlen = (w >> 2) & 0x7ffu, regf = (w >> 13) & 7u, regi = (w >> 16) & 0xfu;
    uint32_t hm = (w >> 20) & 1u, cr = (w >> 21) & 3u, famsz = ((w >> 23) & 0x1ffu) * 16u;
    uint32_t intsz = regi * 8u + (cr == 1 ? 8u : 0u), fpsz = regf ? (regf + 1u) * 8u : 0u;
    uint32_t savsz = (intsz + fpsz + 64u * hm + 15u) & ~15u;
    uint32_t locsz = famsz > savsz ? famsz - savsz : 0;
    RtA64Code pro[32];
    unsigned np = 0;
    int allocated = 0; /* the first save is pre-indexed and allocates the save area */
    if (cr == 2) rt_a64_push(pro, &np, 0xfc, 1, 1); /* pacibsp */
    for (uint32_t k = 0; 2u * k < regi; k++) {
        uint32_t r = 2u * k;
        int pair = r + 1 < regi;
        if (pair) {
            if (!allocated) rt_a64_push(pro, &np, 0xcc00u | (savsz / 8u - 1u), 2, 1);           /* save_regp_x */
            else rt_a64_push(pro, &np, 0xc800u | (r << 6) | r, 2, 1);                          /* save_regp */
        } else if (cr == 1) {
            /* The last odd register shares its slot pair with lr. */
            if (!allocated) rt_a64_push_alloc(pro, &np, savsz);
            rt_a64_push(pro, &np, 0xd600u | ((r / 2u) << 6) | r, 2, 1);                       /* save_lrpair */
        } else {
            if (!allocated) rt_a64_push(pro, &np, 0xd400u | (savsz / 8u - 1u), 2, 1);           /* save_reg_x */
            else rt_a64_push(pro, &np, 0xd000u | (r << 6) | r, 2, 1);                          /* save_reg */
        }
        allocated = 1;
    }
    if (cr == 1 && regi % 2u == 0) {
        if (!allocated) rt_a64_push(pro, &np, 0xd400u | (11u << 5) | (savsz / 8u - 1u), 2, 1);  /* str lr,[sp,#-savsz]! */
        else rt_a64_push(pro, &np, 0xd000u | (11u << 6) | regi, 2, 1);                         /* str lr,[sp,#intsz-8] */
        allocated = 1;
    }
    if (regf) {
        uint32_t nf = regf + 1u, z0 = intsz / 8u;
        for (uint32_t k = 0; 2u * k < nf; k++) {
            uint32_t r = 2u * k;
            int pair = r + 1 < nf;
            if (!allocated) rt_a64_push(pro, &np, (pair ? 0xda00u : 0xde00u) | (savsz / 8u - 1u), 2, 1);
            else rt_a64_push(pro, &np, (pair ? 0xd800u : 0xdc00u) | (r << 6) | (z0 + r), 2, 1);
            allocated = 1;
        }
    }
    if (hm) for (int i = 0; i < 4; i++) rt_a64_push(pro, &np, 0xe3, 1, 0); /* homing x0-x7: no unwind effect */
    if (!allocated && savsz) rt_a64_push_alloc(pro, &np, savsz);
    if (cr == 2 || cr == 3) {
        if (locsz <= 512) {
            rt_a64_push(pro, &np, 0x80u | ((locsz ? locsz : 16u) / 8u - 1u), 1, 1); /* save_fplr_x */
        } else {
            if (locsz > 4080) { rt_a64_push_alloc(pro, &np, 4080); rt_a64_push_alloc(pro, &np, locsz - 4080); }
            else rt_a64_push_alloc(pro, &np, locsz);
            rt_a64_push(pro, &np, 0x40, 1, 1); /* save_fplr */
        }
        rt_a64_push(pro, &np, 0xe1, 1, 0); /* set_fp: the epilog has no mov sp, x29 */
    } else if (locsz) {
        if (locsz > 4080) { rt_a64_push_alloc(pro, &np, 4080); rt_a64_push_alloc(pro, &np, locsz - 4080); }
        else rt_a64_push_alloc(pro, &np, locsz);
    }
    /* The unwind codes are the prolog reversed. */
    uint8_t all[136], epi[136];
    unsigned na = 0, ne = 0, nepi = 0;
    for (unsigned i = np; i-- > 0;) {
        for (unsigned j = 0; j < pro[i].n; j++) all[na++] = pro[i].b[j];
        if (pro[i].in_epilog) {
            for (unsigned j = 0; j < pro[i].n; j++) epi[ne++] = pro[i].b[j];
            nepi++;
        }
    }
    all[na++] = 0xe4;
    epi[ne++] = 0xe4;
    int from_lr = 1;
    if (!body && flag == 1) {
        uint32_t off = (uint32_t)((pc - base - rd32(fe)) / 4u);
        if (off < np) {
            rt_a64_run_codes(all, all + na, x, ptrs, np - off, &from_lr);
            return;
        }
        if (fnlen >= nepi + 1 && off >= fnlen - (nepi + 1) && off < fnlen) {
            rt_a64_run_codes(epi, epi + ne, x, ptrs, off - (fnlen - (nepi + 1)), &from_lr);
            return;
        }
    }
    rt_a64_run_codes(all, all + na, x, ptrs, 0, &from_lr);
}

/* RtlVirtualUnwind: `x` becomes the caller's context; returns the language handler and its data
   when pc is in the function's body. */
static uint64_t rt_eh_virtual_unwind_fn(uint32_t type, uint64_t base, uint64_t pc, uint64_t fe, RtCtx *x,
                                        uint64_t *handler_data, uint64_t *frame_out, uint64_t ptrs) {
    (void)type; /* ARM64 has one handler for both passes */
    uint64_t handler = 0, hdata = 0;
    int from_lr = 1, body = 0;
    for (int i = 0; i < 8 && (rd32(fe + 4) & 3u) == 3u; i++) {
        fe = base + (rd32(fe + 4) & ~3u); /* a jump island: the body of the linked function */
        body = 1;
    }
    if (rd32(fe + 4) & 3u) rt_a64_unwind_packed(base, pc, fe, x, ptrs, body);
    else handler = rt_a64_unwind_xdata(base, pc, fe, x, &hdata, ptrs, &from_lr, body);
    if (from_lr) {
        x->Pc = x->X[30];
        x->ContextFlags |= RT_EH_CTX_UNWOUND;
    }
    if (handler_data) *handler_data = handler ? hdata : 0;
    *frame_out = x->Sp;
    return handler;
}

/* ---- guest state ---- */
static void rt_eh_capture(const CpuState *c, uint64_t pc, RtCtx *x) {
    memset(x, 0, sizeof(*x));
    x->ContextFlags = 0x00400007u; /* CONTEXT_ARM64 | CONTROL | INTEGER | FLOATING_POINT */
    x->Cpsr = (uint32_t)rt_a64_get_nzcv(c);
    for (int i = 0; i < 31; i++) x->X[i] = c->x[i];
    x->Sp = c->sp;
    x->Pc = pc;
    memcpy(x->V, rt_a64_v, sizeof(x->V));
    x->Fpcr = (uint32_t)rt_a64_fpcr;
    x->Fpsr = (uint32_t)rt_a64_get_fpsr();
}
/* Writes a captured context to a CONTEXT the guest owns. Windows writes ContextFlags through
   Fpsr and leaves the debug registers alone. */
static void rt_eh_store_ctx(RtCtx *dst, const RtCtx *src) {
    memcpy(dst, src, __builtin_offsetof(RtCtx, Bcr));
}
static void rt_eh_load(CpuState *c, const RtCtx *x) {
    for (int i = 0; i < 31; i++) c->x[i] = x->X[i];
    c->sp = x->Sp;
    rt_a64_set_nzcv(c, x->Cpsr);
    memcpy(rt_a64_v, x->V, sizeof(x->V));
    if ((uint32_t)rt_a64_fpcr != x->Fpcr) rt_a64_set_fpcr(x->Fpcr);
    rt_a64_set_fpsr(x->Fpsr);
    c->rax = x->X[0]; /* an API lowering's caller reads x0 from rax */
}

/* Sets up `cb` (a copy of c) to call guest code with x0-x3 = a0..a3 below c's stack, and returns
   the stack pointer the call returns with. `nonvol` (x19-x28, fp) is the frame a funclet runs in. */
static uint64_t rt_eh_arch_prepare_call(CpuState *cb, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, const uint64_t *nonvol) {
    cb->sp = (cb->sp - 0x80u) & ~0xFULL;
    if (nonvol) for (int i = 0; i < 11; i++) cb->x[19 + i] = nonvol[i];
    cb->x[0] = a0; cb->x[1] = a1; cb->x[2] = a2; cb->x[3] = a3;
    return cb->sp;
}

/* A function without .pdata saves nothing: its caller continues at lr. */
static void rt_eh_unwind_leaf(RtCtx *ctx) {
    ctx->Pc = ctx->X[30];
    ctx->ContextFlags |= RT_EH_CTX_UNWOUND;
}
static uint64_t rt_eh_lookup_pc(RtDispCtx *d, const RtCtx *ctx) {
    d->ControlPcIsUnwound = (ctx->ContextFlags & RT_EH_CTX_UNWOUND) != 0;
    return ctx->Pc - (d->ControlPcIsUnwound ? 4u : 0u);
}
static void rt_eh_reunwind(const RtDispCtx *d, RtCtx *ctx) {
    uint64_t frame;
    if (d->FunctionEntry)
        rt_eh_virtual_unwind_fn(0, d->ImageBase, d->ControlPc - (d->ControlPcIsUnwound ? 4u : 0u), d->FunctionEntry, ctx, NULL, &frame, 0);
}
/* STATUS_LONGJUMP: the registers of an MSVC ARM64 _JUMP_BUFFER
   { Frame, Reserved, X19-X28, Fp, Lr, Sp, Fpcr, Fpsr, D8-D15 }. */
static void rt_eh_load_jmp_buf(RtCtx *ctx, uint64_t jb) {
    for (int i = 0; i < 10; i++) ctx->X[19 + i] = rd64(jb + 0x10 + 8u * i);
    ctx->X[29] = rd64(jb + 0x60);
    ctx->X[30] = rd64(jb + 0x68);
    ctx->Sp = rd64(jb + 0x70);
    ctx->Fpcr = rd32(jb + 0x78);
    ctx->Fpsr = rd32(jb + 0x7c);
    for (int i = 0; i < 8; i++) ctx->V[8 + i].lo = rd64(jb + 0x80 + 8u * i);
    ctx->Pc = ctx->X[30];
}
