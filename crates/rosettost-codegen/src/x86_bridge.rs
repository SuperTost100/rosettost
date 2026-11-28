use std::fmt::Write as _;

pub const X86_HEADER_H: &str = r#"
/* The guest address space: 2 GiB like a Win32 process, reserved up front and backed by lazily
   zero-filled pages, so only memory the guest touches costs RAM. From the bottom: the NULL
   guard, the TEB, the image (at RT_X86_IMG_VA, emitted per module), the heap from the next
   64 KiB boundary after the image up to RT_X86_HEAP_END, the 16 MiB main-thread stack, then the
   API sentinel addresses. rosettost-ir's X86_* constants describe the same layout. */
#define RT_X86_ARENA_SIZE   0x80000000u
#define RT_X86_NULL_GUARD   0x00010000u /* guest addresses below this trap like an unmapped NULL page */
#define RT_X86_TEB_VA       0x00010000u
#define RT_X86_STACK_SIZE   0x01000000u
#define RT_X86_STACK_TOP    0x7FFDFF00u
#define RT_X86_HEAP_END     (RT_X86_STACK_TOP + 0x100u - RT_X86_STACK_SIZE)
#define RT_X86_SENTINEL_VA  0x7FFE0000u
#define RT_X86_SENTINEL_MAX 0x00010000u

extern uint8_t *g_x86_mem;
extern uint32_t g_x86_img_va;

static inline __attribute__((noreturn)) void rt_x86_oob(uint32_t va, uint64_t sz) {
    fprintf(stderr, "[rosettost trap] x86 out-of-bounds memory access at 0x%08x (size %llu)\n", va, (unsigned long long)sz);
    _exit(125);
}
/* Every guest access goes through here: the whole range must lie inside the arena and above the NULL guard. */
static inline void *rt_x86_ptr(uint32_t va, size_t sz) {
    if (va < RT_X86_NULL_GUARD || (uint64_t)va + (uint64_t)sz > RT_X86_ARENA_SIZE) rt_x86_oob(va, sz);
    return (void*)(g_x86_mem + va);
}
static inline uint8_t rd8_x86(uint32_t a) { uint8_t v; memcpy(&v, rt_x86_ptr(a, 1), 1); return v; }
static inline uint16_t rd16_x86(uint32_t a) { uint16_t v; memcpy(&v, rt_x86_ptr(a, 2), 2); return v; }
static inline uint32_t rd32_x86(uint32_t a) { uint32_t v; memcpy(&v, rt_x86_ptr(a, 4), 4); return v; }
static inline uint64_t rd64_x86(uint32_t a) { uint64_t v; memcpy(&v, rt_x86_ptr(a, 8), 8); return v; }
static inline void wr8_x86(uint32_t a, uint8_t v) { memcpy(rt_x86_ptr(a, 1), &v, 1); }
static inline void wr16_x86(uint32_t a, uint16_t v) { memcpy(rt_x86_ptr(a, 2), &v, 2); }
static inline void wr32_x86(uint32_t a, uint32_t v) { memcpy(rt_x86_ptr(a, 4), &v, 4); }
static inline void wr64_x86(uint32_t a, uint64_t v) { memcpy(rt_x86_ptr(a, 8), &v, 8); }

/* --- SSE scalar helpers (XMM0-7 live in CpuState.xmm) --- */
static inline float rt_x86_rdf32(uint32_t a) { float f; memcpy(&f, rt_x86_ptr(a, 4), 4); return f; }
static inline double rt_x86_rdf64(uint32_t a) { double d; memcpy(&d, rt_x86_ptr(a, 8), 8); return d; }
static inline void rt_x86_wrf32(uint32_t a, float f) { memcpy(rt_x86_ptr(a, 4), &f, 4); }
static inline void rt_x86_wrf64(uint32_t a, double d) { memcpy(rt_x86_ptr(a, 8), &d, 8); }
static inline void rt_xmm_set_f32(uint8_t r[16], float f) { memcpy(r, &f, 4); }
static inline void rt_xmm_set_f64(uint8_t r[16], double d) { memcpy(r, &d, 8); }
/* ZF/PF/CF as set by UCOMISD, COMISD and FCOMI: unordered = 111, less = 001, equal = 100, greater = 000. */
static inline void rt_x86_fcmp_flags(CpuState *c, long double a, long double b) {
    bool unordered = (a != a) || (b != b);
    c->zf = unordered || a == b; c->pf = unordered; c->cf = unordered || a < b;
    c->of = 0; c->sf = 0;
}
/* Float to integer: NaN and out-of-range values give the x86 "integer indefinite" value. */
static inline uint32_t rt_x86_f2i32(long double v) {
    return (v > -2147483649.0L && v < 2147483648.0L) ? (uint32_t)(int32_t)v : 0x80000000u;
}
static inline uint16_t rt_x86_f2i16(long double v) {
    return (v > -32769.0L && v < 32768.0L) ? (uint16_t)(int16_t)v : 0x8000u;
}
static inline uint64_t rt_x86_f2i64(long double v) {
    return (v >= -9223372036854775808.0L && v < 9223372036854775808.0L) ? (uint64_t)(int64_t)v : 0x8000000000000000ULL;
}

/* --- x87 register stack (per thread, like the guest's FPU) --- */
typedef struct {
    long double st[8];
    uint32_t top;  /* physical index of ST(0) */
    uint16_t cw_x; /* control word XOR 0x037F, so the zeroed state is the FNINIT default */
    uint16_t cc;   /* C0-C3 condition bits of the status word */
} RtX87;
extern _Thread_local RtX87 g_x87;
#define RT_ST(i) g_x87.st[(g_x87.top + (uint32_t)(i)) & 7u]
static inline void rt_x87_push(long double v) { g_x87.top = (g_x87.top - 1u) & 7u; g_x87.st[g_x87.top] = v; }
static inline long double rt_x87_pop(void) { long double v = g_x87.st[g_x87.top]; g_x87.top = (g_x87.top + 1u) & 7u; return v; }
static inline uint16_t rt_x87_cw(void) { return (uint16_t)(g_x87.cw_x ^ 0x037Fu); }
static inline void rt_x87_set_cw(uint16_t cw) { g_x87.cw_x = (uint16_t)(cw ^ 0x037Fu); }
static inline uint16_t rt_x86_fpu_sw(void) { return (uint16_t)(g_x87.cc | ((g_x87.top & 7u) << 11)); }
static inline void rt_x87_init(void) { g_x87.top = 0; g_x87.cc = 0; g_x87.cw_x = 0; }
/* Rounds to an integer with the control word's rounding mode (FIST, FRNDINT). */
static inline long double rt_x87_round(long double v) {
    switch ((rt_x87_cw() >> 10) & 3u) {
    case 0: return __builtin_rintl(v);
    case 1: return __builtin_floorl(v);
    case 2: return __builtin_ceill(v);
    default: return __builtin_truncl(v);
    }
}
/* FCOM/FUCOM/FTST condition bits: C3 C2 C0 = 000 greater, 001 less, 100 equal, 111 unordered. */
static inline void rt_x87_fcom(long double a, long double b) {
    uint16_t cc = (a > b) ? 0x0000u : (a < b) ? 0x0100u : (a == b) ? 0x4000u : 0x4500u;
    g_x87.cc = (uint16_t)((g_x87.cc & ~0x4700u) | cc);
}
/* 80-bit extended values in guest memory (FLD/FSTP TBYTE), converted portably. */
static inline long double rt_x86_rdf80(uint32_t a) {
    const uint8_t *p = (const uint8_t*)rt_x86_ptr(a, 10);
    uint64_t mant; uint16_t se; memcpy(&mant, p, 8); memcpy(&se, p + 8, 2);
    int exp = se & 0x7FFF;
    long double v;
    if (exp == 0x7FFF) v = (mant << 1) ? __builtin_nanl("") : __builtin_infl();
    else v = __builtin_ldexpl((long double)mant, (exp ? exp : 1) - 16383 - 63);
    return (se & 0x8000u) ? -v : v;
}
static inline void rt_x86_wrf80(uint32_t a, long double v) {
    uint64_t mant = 0; uint16_t se = __builtin_signbit(v) ? 0x8000u : 0u;
    if (v != v) { mant = 0xC000000000000000ULL; se |= 0x7FFFu; }
    else if (__builtin_isinf(v)) { mant = 0x8000000000000000ULL; se |= 0x7FFFu; }
    else if (v != 0) {
        int e; long double f = __builtin_frexpl(__builtin_fabsl(v), &e); /* f in [0.5, 1) */
        mant = (uint64_t)__builtin_ldexpl(f, 64);
        se |= (uint16_t)(e - 1 + 16383);
    }
    uint8_t *p = (uint8_t*)rt_x86_ptr(a, 10);
    memcpy(p, &mant, 8); memcpy(p + 8, &se, 2);
}

/* --- EFLAGS, CPUID, RDTSC --- */
extern _Thread_local uint32_t g_x86_eflags_hi; /* AC and ID bits, kept so CPUID detection by toggling ID works */
static inline uint32_t rt_x86_eflags(CpuState *c) {
    return 0x202u | c->cf | ((uint32_t)c->pf << 2) | ((uint32_t)c->zf << 6) | ((uint32_t)c->sf << 7)
        | ((uint32_t)c->df << 10) | ((uint32_t)c->of << 11) | g_x86_eflags_hi;
}
static inline void rt_x86_set_eflags(CpuState *c, uint32_t f) {
    c->cf = f & 1u; c->pf = (f >> 2) & 1u; c->zf = (f >> 6) & 1u; c->sf = (f >> 7) & 1u;
    c->df = (f >> 10) & 1u; c->of = (f >> 11) & 1u;
    g_x86_eflags_hi = f & 0x240000u;
}
/* Reports a family-6 CPU with only what the lifter implements: FPU, TSC, CX8, CMOV. No MMX/SSE bits,
   so runtime-dispatching code stays on scalar paths. */
static inline void rt_x86_cpuid(CpuState *c) {
    uint32_t leaf = (uint32_t)c->rax, a = 0, b = 0, cx = 0, d = 0;
    if (leaf == 0) { a = 1; b = 0x756E6547u; d = 0x49656E69u; cx = 0x6C65746Eu; } /* "GenuineIntel" */
    else if (leaf == 1) { a = 0x00000633u; d = (1u << 0) | (1u << 4) | (1u << 8) | (1u << 15); }
    else if (leaf >= 0x80000000u) { a = 0x80000000u; }
    c->rax = a; c->rbx = b; c->rcx = cx; c->rdx = d;
}
static inline uint64_t rt_x86_rdtsc(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

/* Bytes the call site pops after an indirect call to API sentinel `t`. `tbl` holds {IAT RVA, bytes}
   pairs for this module's stdcall imports whose adapter leaves the arguments on the stack;
   0xFFFFFFFF marks an import whose argument count is unknown. */
static inline uint32_t rt_x86_import_pop(uint32_t t, uint32_t mod_va, const uint32_t *tbl, size_t n) {
    for (size_t i = 0; i + 1 < n; i += 2) {
        if (rd32_x86(mod_va + tbl[i]) != t) continue;
        if (tbl[i + 1] == 0xFFFFFFFFu) {
            fprintf(stderr, "[rosettost trap] x86 call to a stdcall import with unknown argument count (IAT RVA 0x%x)\n", tbl[i]);
            _exit(125);
        }
        return tbl[i + 1];
    }
    return 0;
}
"#;

pub const X86_RUNTIME_C: &str = r#"
uint8_t *g_x86_mem = NULL;
uint32_t g_x86_img_va = RT_X86_IMG_VA;
_Thread_local RtX87 g_x87;
_Thread_local uint32_t g_x86_eflags_hi;
static uint32_t g_x86_cmdline_a_va = 0;
static uint32_t g_x86_cmdline_w_va = 0;

typedef struct {
    uint32_t size;
    uint32_t in_use;
    uint32_t pad0;
    uint32_t pad1;
} RtX86HeapHdr;

/* Start of the heap (set by rt_x86_arena_init) and its break, which only grows. */
static uint32_t g_x86_heap_va = 0;
static uint32_t g_x86_heap_brk = 0;
static pthread_mutex_t g_x86_heap_mu = PTHREAD_MUTEX_INITIALIZER;

/* Reserves the arena and places the heap after the image. */
static bool rt_x86_arena_init(void) {
    int flags = MAP_PRIVATE | MAP_ANON;
#ifdef MAP_NORESERVE
    flags |= MAP_NORESERVE;
#endif
    void *mem = mmap(NULL, (size_t)RT_X86_ARENA_SIZE, PROT_READ | PROT_WRITE, flags, -1, 0);
    if (mem == MAP_FAILED) { perror("mmap x86 arena"); return false; }
    g_x86_mem = (uint8_t*)mem;
    uint64_t img_end = (uint64_t)g_x86_img_va + g_pe_image_size;
    if (g_x86_img_va < RT_X86_TEB_VA + 0x10000u || img_end + 0x100000u > RT_X86_HEAP_END) {
        fprintf(stderr, "x86 image does not fit in the guest address space\n");
        return false;
    }
    if (g_api_sentinel_count > RT_X86_SENTINEL_MAX) {
        fprintf(stderr, "x86 image has too many imports\n");
        return false;
    }
    g_x86_heap_va = (uint32_t)((img_end + 0xFFFFu) & ~(uint64_t)0xFFFFu);
    g_x86_heap_brk = g_x86_heap_va;
    return true;
}

static uint32_t rt_x86_alloc(size_t n, bool zero) {
    if (n == 0) n = 1;
    const size_t max_payload = (size_t)(RT_X86_HEAP_END - g_x86_heap_va - 32u);
    if (n > max_payload) return 0;
    size_t aligned = (n + 15u) & ~(size_t)15u;
    if (aligned > max_payload) return 0;
    pthread_mutex_lock(&g_x86_heap_mu);
    uint32_t cur = g_x86_heap_va;
    while (cur < g_x86_heap_brk) {
        RtX86HeapHdr *h = (RtX86HeapHdr*)(g_x86_mem + cur);
        /* Headers sit in guest-writable memory: stop at one whose size leaves the heap. A corrupted
           size can also leave cur less than a header below brk, where brk - cur - 16 would wrap. */
        if (g_x86_heap_brk - cur < 16u || h->size > g_x86_heap_brk - cur - 16u) break;
        if (!h->in_use && h->size >= aligned) {
            h->in_use = 1;
            uint32_t va = cur + 16u;
            if (zero) memset(g_x86_mem + va, 0, aligned);
            pthread_mutex_unlock(&g_x86_heap_mu);
            return va;
        }
        cur += 16u + h->size;
    }
    if ((uint64_t)g_x86_heap_brk + 16u + (uint64_t)aligned > RT_X86_HEAP_END) {
        pthread_mutex_unlock(&g_x86_heap_mu);
        return 0;
    }
    uint32_t block = g_x86_heap_brk;
    RtX86HeapHdr *h = (RtX86HeapHdr*)(g_x86_mem + block);
    h->size = (uint32_t)aligned;
    h->in_use = 1;
    g_x86_heap_brk = block + 16u + (uint32_t)aligned;
    uint32_t va = block + 16u;
    /* Memory past the old break was never handed out, so it still holds mmap's zero pages:
       skipping the memset keeps a large VirtualAlloc reservation from using RAM up front. */
    (void)zero;
    pthread_mutex_unlock(&g_x86_heap_mu);
    return va;
}

static uint32_t rt_x86_free(uint32_t va) {
    if (va < g_x86_heap_va + 16u || va >= g_x86_heap_brk) return 1;
    pthread_mutex_lock(&g_x86_heap_mu);
    RtX86HeapHdr *h = (RtX86HeapHdr*)(g_x86_mem + va - 16u);
    h->in_use = 0;
    pthread_mutex_unlock(&g_x86_heap_mu);
    return 1;
}

static uint32_t rt_x86_size(uint32_t va) {
    if (va < g_x86_heap_va + 16u || va >= g_x86_heap_brk) return 0xFFFFFFFFu;
    RtX86HeapHdr *h = (RtX86HeapHdr*)(g_x86_mem + va - 16u);
    return h->size;
}

static uint32_t rt_x86_realloc(uint32_t va, size_t n, bool zero) {
    if (va == 0) return rt_x86_alloc(n, zero);
    uint32_t old_sz = rt_x86_size(va);
    if (old_sz == 0xFFFFFFFFu) return 0;
    if (n <= old_sz) return va;
    /* The header is guest-writable: never copy past the end of the heap. */
    if (old_sz > RT_X86_HEAP_END - va) old_sz = RT_X86_HEAP_END - va;
    uint32_t nv = rt_x86_alloc(n, zero);
    if (!nv) return 0;
    memcpy(g_x86_mem + nv, g_x86_mem + va, old_sz);
    rt_x86_free(va);
    return nv;
}

/* Host pointer for a guest buffer argument of `sz` bytes. Guest NULL stays NULL; any other
   address must have all `sz` bytes inside the arena, or the process traps. */
static inline uint64_t rt_x86_buf(uint32_t va, uint64_t sz) {
    if (va == 0) return 0;
    /* Check va first: for va past the arena end, ARENA_SIZE - va would wrap to a huge value. */
    if (va < RT_X86_NULL_GUARD || va > RT_X86_ARENA_SIZE || sz > (uint64_t)RT_X86_ARENA_SIZE - va) rt_x86_oob(va, sz);
    return (uint64_t)(uintptr_t)(g_x86_mem + va);
}

/* Bytes spanned by a guest string of `unit`-byte characters, terminator included, capped at
   `max` bytes. Traps when the string runs past the end of the arena before either limit. */
static inline uint64_t rt_x86_strspan(uint32_t va, unsigned unit, uint64_t max) {
    if (va == 0) return 0;
    if (va < RT_X86_NULL_GUARD || va >= RT_X86_ARENA_SIZE) rt_x86_oob(va, unit);
    uint64_t avail = (uint64_t)RT_X86_ARENA_SIZE - va;
    uint64_t lim = max < avail ? max : avail;
    const uint8_t *p = g_x86_mem + va;
    if (unit == 1) {
        const uint8_t *z = memchr(p, 0, (size_t)lim);
        if (z) return (uint64_t)(z - p) + 1u;
    } else {
        for (uint64_t i = 0; i + 2u <= lim; i += 2u) {
            if ((p[i] | p[i + 1]) == 0) return i + 2u;
        }
    }
    if (max <= avail) return max;
    rt_x86_oob(va, avail + 1u);
}

/* Host pointer for a NUL-terminated guest string argument (unit 1 = char, 2 = WCHAR). */
static inline uint64_t rt_x86_str(uint32_t va, unsigned unit) {
    rt_x86_strspan(va, unit, UINT64_MAX);
    return va ? (uint64_t)(uintptr_t)(g_x86_mem + va) : 0;
}

/* The native file lowerings expect the 32-byte Win64 OVERLAPPED (Offset at +16, InternalHigh at +8);
   the guest passes the 20-byte Win32 one (InternalHigh at +4, Offset at +8). */
static inline uint64_t rt_x86_overlapped_in(uint32_t va, uint8_t native[32]) {
    if (!va) return 0;
    const uint8_t *g = (const uint8_t*)(uintptr_t)rt_x86_buf(va, 20);
    memset(native, 0, 32);
    memcpy(native + 16, g + 8, 8);
    return (uint64_t)(uintptr_t)native;
}
static inline void rt_x86_overlapped_out(uint32_t va, const uint8_t native[32]) {
    if (!va) return;
    memcpy(rt_x86_ptr(va, 4), native, 4);
    memcpy(rt_x86_ptr(va + 4u, 4), native + 8, 4);
}

/* Calls a shared native lowering with already-translated arguments (Win64 register/stack layout),
   then pops `pop_bytes` of guest stack arguments.
   ret_kind: 0 = 32-bit int/handle in EAX, 1 = 64-bit int in EDX:EAX, 2 = return arg0 guest ptr in EAX */
static void rt_x86_call_native(
    CpuState *c,
    void (*api_fn)(CpuState *),
    const uint64_t args[12],
    uint32_t pop_bytes,
    int ret_kind,
    uint32_t raw0
) {
    uint64_t frame[16];
    memset(frame, 0, sizeof(frame));
    CpuState w;
    memset(&w, 0, sizeof(w));
    uint32_t esp = (uint32_t)c->rsp;
    w.rcx = args[0]; w.rdx = args[1]; w.r8 = args[2]; w.r9 = args[3];
    for (int i = 4; i < 12; i++) frame[i] = args[i];
    w.rsp = (uint64_t)(uintptr_t)frame;
    api_fn(&w);
    c->rsp = (uint64_t)(uint32_t)(esp + pop_bytes);
    if (ret_kind == 1) {
        c->rax = (uint64_t)(uint32_t)w.rax;
        c->rdx = (uint64_t)(uint32_t)(w.rax >> 32);
    } else if (ret_kind == 2) {
        c->rax = (uint64_t)raw0;
    } else {
        c->rax = (uint64_t)(uint32_t)w.rax;
    }
}
"#;

/// How an x86 adapter passes one 32-bit stack argument to the native lowering. Every pointer kind
/// names the exact byte range the native code touches, so the adapter can check all of it.
#[derive(Clone, Copy)]
enum Arg {
    /// Plain value, zero-extended.
    Val,
    /// Plain value, sign-extended.
    SVal,
    /// Pointer to a fixed-size buffer.
    Fixed(u32),
    /// Pointer to a buffer of `args[k] * unit` bytes.
    Sized(usize, u32),
    /// Pointer to a buffer whose byte size is the DWORD that `args[k]` points to.
    SizedByRef(usize),
    /// NUL-terminated string of `unit`-byte characters.
    Str(u32),
    /// Byte string read up to its NUL or `args[k]` bytes, whichever comes first (strncmp).
    StrMax(usize),
    /// Destination as long as the string at `args[k]`, terminator included (strcpy).
    StrDest(usize),
    /// Win32 OVERLAPPED, translated to and from the native layout.
    Overlapped,
}

/// Argument layout, popped bytes (0 = cdecl, or a caller-popped stdcall stand-in) and return kind
/// of each import that goes through `rt_x86_call_native`.
fn bridge_spec(sym: &str) -> Option<(&'static [Arg], u32, u32)> {
    use Arg::*;
    Some(match sym {
        "rt_api_exit_process"
        | "rt_api_sleep"
        | "rt_api_set_last_error"
        | "rt_api_close_handle"
        | "rt_api_get_file_type"
        | "rt_api_flush_file_buffers"
        | "rt_api_set_end_of_file"
        | "rt_api_reg_close_key"
        | "rt_api_tls_free"
        | "rt_api_is_valid_code_page" => (&[Val], 4, 0),
        "rt_api_get_std_handle" => (&[SVal], 4, 0),
        // GetCurrentThread is 0xFFFFFFFE in the guest.
        "rt_api_resume_thread" => (&[SVal], 4, 0),
        "rt_api_get_tick_count64" => (&[], 0, 1),
        // rt_api_return_* stand in for stdcall APIs with different argument counts, so they pop
        // nothing and the lifter pops the import's arguments at the call site.
        "rt_api_get_tick_count"
        | "rt_api_get_current_process_id"
        | "rt_api_get_current_thread_id"
        | "rt_api_get_current_process"
        | "rt_api_get_current_thread"
        | "rt_api_get_last_error"
        | "rt_api_get_process_heap"
        | "rt_api_get_utf8_cp"
        | "rt_api_get_default_lcid"
        | "rt_api_tls_alloc"
        | "rt_api_return_zero"
        | "rt_api_return_one" => (&[], 0, 0),
        // The exception lowerings are no-ops returning 0 on x86 (see rosettost_ir::eh_x86_noop).
        s if rosettost_ir::eh_x86_noop(s) => (&[], 0, 0),
        "rt_api_write_file" | "rt_api_read_file" => {
            (&[Val, Sized(2, 1), Val, Fixed(4), Overlapped], 20, 0)
        }
        "rt_api_write_console_w" | "rt_api_read_console_w" => {
            (&[Val, Sized(2, 2), Val, Fixed(4), Val], 20, 0)
        }
        "rt_api_create_file_a" => (&[Str(1), Val, Val, Val, Val, Val, Val], 28, 0),
        "rt_api_create_file_w" => (&[Str(2), Val, Val, Val, Val, Val, Val], 28, 0),
        "rt_api_delete_file_a"
        | "rt_api_output_debug_a"
        | "rt_api_set_current_directory_a"
        | "rt_api_get_file_attributes_a"
        | "rt_api_remove_directory_a"
        | "rt_api_get_drive_type_a" => (&[Str(1)], 4, 0),
        "rt_api_delete_file_w"
        | "rt_api_get_file_attributes_w"
        | "rt_api_output_debug_w"
        | "rt_api_set_current_directory_w"
        | "rt_api_remove_directory_w"
        | "rt_api_get_drive_type_w" => (&[Str(2)], 4, 0),
        "rt_api_set_file_attributes_a" => (&[Str(1), Val], 8, 0),
        "rt_api_set_file_attributes_w" => (&[Str(2), Val], 8, 0),
        "rt_api_get_console_cp" | "rt_api_get_console_output_cp" | "rt_api_get_version" => {
            (&[], 0, 0)
        }
        "rt_api_set_console_cp" | "rt_api_set_console_output_cp" => (&[Val], 4, 0),
        "rt_api_mul_div" => (&[SVal, SVal, SVal], 12, 0),
        "rt_api_create_directory_a" => (&[Str(1), Val], 8, 0),
        "rt_api_create_directory_w" => (&[Str(2), Val], 8, 0),
        "rt_api_get_file_size" => (&[Val, Fixed(4)], 8, 0),
        "rt_api_set_file_pointer" => (&[Val, SVal, Fixed(4), Val], 16, 0),
        // GetCurrentProcess gives the guest 0xFFFFFFFF; sign-extend it so the native side sees ~0.
        "rt_api_terminate_process" => (&[SVal, Val], 8, 0),
        "rt_api_set_std_handle" => (&[Val, Val], 8, 0),
        "rt_api_query_performance_counter"
        | "rt_api_query_performance_frequency"
        | "rt_api_get_system_time_as_file_time" => (&[Fixed(8)], 4, 0),
        "rt_api_get_system_time" => (&[Fixed(16)], 4, 0),
        "rt_api_message_box_a" => (&[Val, Str(1), Str(1), Val], 16, 0),
        "rt_api_message_box_w" => (&[Val, Str(2), Str(2), Val], 16, 0),
        "rt_api_get_current_directory_a" => (&[Val, Sized(0, 1)], 8, 0),
        "rt_api_get_current_directory_w" => (&[Val, Sized(0, 2)], 8, 0),
        "rt_api_get_environment_variable_a" => (&[Str(1), Sized(2, 1), Val], 12, 0),
        "rt_api_reg_query_value_ex_a" => (
            &[Val, Str(1), Val, Fixed(4), SizedByRef(5), Fixed(4)],
            24,
            0,
        ),
        "rt_api_reg_query_value_ex_w" => (
            &[Val, Str(2), Val, Fixed(4), SizedByRef(5), Fixed(4)],
            24,
            0,
        ),
        "rt_api_reg_set_value_ex_a" => (&[Val, Str(1), Val, Val, Sized(5, 1), Val], 24, 0),
        "rt_api_reg_set_value_ex_w" => (&[Val, Str(2), Val, Val, Sized(5, 1), Val], 24, 0),
        "rt_api_reg_delete_value_a" | "rt_api_reg_delete_key_a" => (&[Val, Str(1)], 8, 0),
        "rt_api_reg_delete_value_w" | "rt_api_reg_delete_key_w" => (&[Val, Str(2)], 8, 0),
        // C runtime: cdecl, the caller pops.
        "rt_api_crt_strlen" | "rt_api_crt_puts" | "rt_api_crt_atoi" => (&[Str(1)], 0, 0),
        "rt_api_crt_putchar" | "rt_api_crt_exit" => (&[Val], 0, 0),
        "rt_api_crt_abort" => (&[], 0, 0),
        "rt_api_crt_strcmp" => (&[Str(1), Str(1)], 0, 0),
        "rt_api_crt_strncmp" => (&[StrMax(2), StrMax(2), Val], 0, 0),
        "rt_api_crt_strcpy" => (&[StrDest(1), Str(1)], 0, 2),
        "rt_api_crt_memcpy" | "rt_api_crt_memmove" => (&[Sized(2, 1), Sized(2, 1), Val], 0, 2),
        "rt_api_crt_memcmp" => (&[Sized(2, 1), Sized(2, 1), Val], 0, 0),
        "rt_api_crt_memset" => (&[Sized(2, 1), Val, Val], 0, 2),
        _ => return None,
    })
}

/// C expression that turns guest stack argument `a[i]` into the native argument.
fn arg_expr(i: usize, arg: Arg) -> String {
    match arg {
        Arg::Val => format!("(uint64_t)a[{i}]"),
        Arg::SVal => format!("(uint64_t)(int64_t)(int32_t)a[{i}]"),
        Arg::Fixed(n) => format!("rt_x86_buf(a[{i}], {n}u)"),
        Arg::Sized(k, unit) => format!("rt_x86_buf(a[{i}], (uint64_t)a[{k}] * {unit}u)"),
        Arg::SizedByRef(k) => format!("rt_x86_buf(a[{i}], a[{k}] ? rd32_x86(a[{k}]) : 0u)"),
        Arg::Str(unit) => format!("rt_x86_str(a[{i}], {unit}u)"),
        Arg::StrMax(k) => {
            format!("rt_x86_buf(a[{i}], rt_x86_strspan(a[{i}], 1u, (uint64_t)a[{k}]))")
        }
        Arg::StrDest(k) => format!("rt_x86_buf(a[{i}], rt_x86_strspan(a[{k}], 1u, UINT64_MAX))"),
        Arg::Overlapped => format!("rt_x86_overlapped_in(a[{i}], ov)"),
    }
}

/// Emits a 32-bit x86 (`stdcall` / `cdecl`) adapter `void x86_<sym>(CpuState *c)`
/// bridging guest 32-bit stack arguments + guest pointers directly to the shared native macOS lowering.
pub fn emit_x86_api_wrapper(out: &mut String, sym: &str, is_stub: bool) {
    if is_stub {
        writeln!(
            out,
            "void x86_{sym}(CpuState *c) {{\n    {sym}(c);\n    c->rax = (uint32_t)c->rax;\n}}\n"
        )
        .unwrap();
        return;
    }

    match sym {
        "rt_api_heap_alloc" => {
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{\n    uint32_t esp = (uint32_t)c->rsp;\n    uint32_t flags = rd32_x86(esp + 4u), sz = rd32_x86(esp + 8u);\n    c->rsp = (uint32_t)(esp + 12u);\n    c->rax = rt_x86_alloc(sz, (flags & 8u) != 0);\n}}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_heap_realloc" => {
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{\n    uint32_t esp = (uint32_t)c->rsp;\n    uint32_t flags = rd32_x86(esp + 4u), ptr = rd32_x86(esp + 8u), sz = rd32_x86(esp + 12u);\n    c->rsp = (uint32_t)(esp + 16u);\n    c->rax = rt_x86_realloc(ptr, sz, (flags & 8u) != 0);\n}}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_heap_free" => {
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{\n    uint32_t esp = (uint32_t)c->rsp;\n    uint32_t ptr = rd32_x86(esp + 8u);\n    c->rsp = (uint32_t)(esp + 12u);\n    c->rax = rt_x86_free(ptr);\n}}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_heap_size" => {
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{\n    uint32_t esp = (uint32_t)c->rsp;\n    uint32_t ptr = rd32_x86(esp + 8u);\n    c->rsp = (uint32_t)(esp + 12u);\n    c->rax = rt_x86_size(ptr);\n}}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_virtual_alloc" => {
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{\n    uint32_t esp = (uint32_t)c->rsp;\n    uint32_t sz = rd32_x86(esp + 4u);\n    c->rsp = (uint32_t)(esp + 16u);\n    c->rax = rt_x86_alloc(sz ? sz : 4096u, true);\n}}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_virtual_free" => {
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{\n    uint32_t esp = (uint32_t)c->rsp;\n    uint32_t ptr = rd32_x86(esp + 0u);\n    c->rsp = (uint32_t)(esp + 12u);\n    c->rax = rt_x86_free(ptr);\n}}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_virtual_protect" => {
            // shortcut: x86 guest memory is one read-write arena, so the call checks its arguments
            // and reports PAGE_READWRITE without changing anything; track per-page protection here
            // if a 32-bit app depends on a read-only page faulting.
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{\n    uint32_t esp = (uint32_t)c->rsp;\n    uint32_t va = rd32_x86(esp), sz = rd32_x86(esp + 4u), old_va = rd32_x86(esp + 12u);\n    c->rsp = (uint32_t)(esp + 16u);\n    if (va < RT_X86_NULL_GUARD || va >= RT_X86_ARENA_SIZE || sz > RT_X86_ARENA_SIZE - va) {{ g_last_error = 487; c->rax = 0; return; }}\n    if (!old_va) {{ g_last_error = 998; c->rax = 0; return; }}\n    wr32_x86(old_va, 0x04u); c->rax = 1;\n}}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_get_overlapped_result" => {
            // The guest's 20-byte OVERLAPPED holds Internal at +0 and InternalHigh at +4.
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{\n    uint32_t esp = (uint32_t)c->rsp;\n    uint32_t h = rd32_x86(esp), ov_va = rd32_x86(esp + 4u), n_va = rd32_x86(esp + 8u), wait = rd32_x86(esp + 12u);\n    c->rsp = (uint32_t)(esp + 16u);\n    uint8_t ov[32]; memset(ov, 0, sizeof(ov));\n    if (ov_va) {{ uint64_t st = rd32_x86(ov_va), n = rd32_x86(ov_va + 4u); memcpy(ov, &st, 8); memcpy(ov + 8, &n, 8); }}\n    c->rax = (uint32_t)rt_win_overlapped_result((uint64_t)(int64_t)(int32_t)h, ov_va ? ov : NULL, (uint32_t*)(uintptr_t)rt_x86_buf(n_va, 4), wait != 0);\n}}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_crt_malloc" => {
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{ c->rax = rt_x86_alloc(rd32_x86((uint32_t)c->rsp), false); }}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_crt_calloc" => {
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{ uint32_t esp = (uint32_t)c->rsp; size_t a = rd32_x86(esp), b = rd32_x86(esp + 4u); if (a != 0 && b > (size_t)-1 / a) {{ c->rax = 0; return; }} c->rax = rt_x86_alloc(a * b, true); }}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_crt_realloc" => {
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{ uint32_t esp = (uint32_t)c->rsp; c->rax = rt_x86_realloc(rd32_x86(esp), rd32_x86(esp + 4u), false); }}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_crt_free" => {
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{ rt_x86_free(rd32_x86((uint32_t)c->rsp)); }}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_get_command_line_a" => {
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{ c->rax = g_x86_cmdline_a_va; }}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_get_command_line_w" => {
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{ c->rax = g_x86_cmdline_w_va; }}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_get_system_info" => {
            // Win32 x86 SYSTEM_INFO is 36 bytes (not 48 bytes as on Win64).
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{\n\
    uint32_t esp = (uint32_t)c->rsp; uint32_t dst_va = rd32_x86(esp); c->rsp = (uint32_t)(esp + 4u);\n\
    if (!dst_va) return;\n\
    uint8_t *dst = (uint8_t*)rt_x86_ptr(dst_va, 36); memset(dst, 0, 36);\n\
    uint32_t page = (uint32_t)sysconf(_SC_PAGESIZE); uint32_t cpus = (uint32_t)sysconf(_SC_NPROCESSORS_ONLN); if (!cpus) cpus = 1;\n\
    uint32_t min_a = 0x10000u, max_a = 0x7FFEFFFFu, gran = 0x10000u, proc_ty = 586u;\n\
    memcpy(dst + 4, &page, 4); memcpy(dst + 8, &min_a, 4); memcpy(dst + 12, &max_a, 4);\n\
    memcpy(dst + 20, &cpus, 4); memcpy(dst + 24, &proc_ty, 4); memcpy(dst + 28, &gran, 4);\n}}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_get_startup_info_w" => {
            // Win32 x86 STARTUPINFOW is 68 bytes (not 104 bytes as on Win64).
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{\n\
    uint32_t esp = (uint32_t)c->rsp; uint32_t dst_va = rd32_x86(esp); c->rsp = (uint32_t)(esp + 4u);\n\
    if (!dst_va) return;\n\
    uint8_t *dst = (uint8_t*)rt_x86_ptr(dst_va, 68); memset(dst, 0, 68);\n\
    uint32_t cb = 68u; memcpy(dst, &cb, 4);\n}}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_get_module_handle_a" | "rt_api_get_module_handle_w" => {
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{ uint32_t esp = (uint32_t)c->rsp; uint32_t p = rd32_x86(esp); c->rsp = (uint32_t)(esp + 4u); c->rax = (p == 0u) ? g_x86_img_va : 0u; }}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_reg_create_key_ex_a" | "rt_api_reg_create_key_ex_w" => {
            let helper = if sym.ends_with("_w") {
                "rt_win_reg_create_key_w"
            } else {
                "rt_win_reg_create_key_a"
            };
            let (ptr_ty, unit) = if sym.ends_with("_w") {
                ("const uint16_t*", 2)
            } else {
                ("const char*", 1)
            };
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{\n\
    uint32_t esp = (uint32_t)c->rsp;\n\
    uint64_t hk = (uint64_t)rd32_x86(esp + 0u);\n\
    uint32_t sub_va = rd32_x86(esp + 4u), sam = rd32_x86(esp + 20u), out_va = rd32_x86(esp + 28u), disp_va = rd32_x86(esp + 32u);\n\
    uint64_t res_hk = 0; uint32_t disp = 0;\n\
    uint64_t st = {helper}(hk, ({ptr_ty})(uintptr_t)rt_x86_str(sub_va, {unit}u), sam, &res_hk, disp_va ? &disp : NULL);\n\
    if (st == 0 && out_va) wr32_x86(out_va, (uint32_t)res_hk);\n\
    if (st == 0 && disp_va) wr32_x86(disp_va, disp);\n\
    c->rsp = (uint32_t)(esp + 36u); c->rax = (uint32_t)st;\n}}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_reg_open_key_ex_a" | "rt_api_reg_open_key_ex_w" => {
            let helper = if sym.ends_with("_w") {
                "rt_win_reg_open_key_w"
            } else {
                "rt_win_reg_open_key_a"
            };
            let (ptr_ty, unit) = if sym.ends_with("_w") {
                ("const uint16_t*", 2)
            } else {
                ("const char*", 1)
            };
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{\n\
    uint32_t esp = (uint32_t)c->rsp;\n\
    uint64_t hk = (uint64_t)rd32_x86(esp + 0u);\n\
    uint32_t sub_va = rd32_x86(esp + 4u), sam = rd32_x86(esp + 12u), out_va = rd32_x86(esp + 16u);\n\
    uint64_t res_hk = 0;\n\
    uint64_t st = {helper}(hk, ({ptr_ty})(uintptr_t)rt_x86_str(sub_va, {unit}u), sam, &res_hk);\n\
    if (st == 0 && out_va) wr32_x86(out_va, (uint32_t)res_hk);\n\
    c->rsp = (uint32_t)(esp + 20u); c->rax = (uint32_t)st;\n}}\n"
            )
            .unwrap();
            return;
        }
        _ => {}
    }

    let Some((args, pop, ret_kind)) = bridge_spec(sym) else {
        writeln!(
            out,
            "void x86_{sym}(CpuState *c) {{ (void)c; rt_trap(\"missing x86 adapter for {sym}\"); }}\n"
        )
        .unwrap();
        return;
    };
    let argc = args.len();
    writeln!(out, "void x86_{sym}(CpuState *c) {{").unwrap();
    writeln!(
        out,
        "    uint32_t esp = (uint32_t)c->rsp, a[{}];",
        argc.max(1)
    )
    .unwrap();
    writeln!(out, "    uint64_t v[12] = {{0}};").unwrap();
    let overlapped = args.iter().position(|a| matches!(a, Arg::Overlapped));
    if overlapped.is_some() {
        writeln!(out, "    uint8_t ov[32];").unwrap();
    }
    writeln!(
        out,
        "    for (int i = 0; i < {argc}; i++) a[i] = rd32_x86(esp + 4u * (uint32_t)i);"
    )
    .unwrap();
    for (i, &arg) in args.iter().enumerate() {
        writeln!(out, "    v[{i}] = {};", arg_expr(i, arg)).unwrap();
    }
    let raw0 = if argc > 0 { "a[0]" } else { "0u" };
    writeln!(
        out,
        "    rt_x86_call_native(c, {sym}, v, {pop}u, {ret_kind}, {raw0});"
    )
    .unwrap();
    if let Some(i) = overlapped {
        writeln!(out, "    rt_x86_overlapped_out(a[{i}], ov);").unwrap();
    }
    writeln!(out, "}}\n").unwrap();
}
