use crate::x86_custom as x86_crt_custom;
use rosettost_ir::{X86Arg, X86Ret, X86Sig};
use std::fmt::Write as _;

pub const X86_HEADER_H: &str = r#"
/* The guest address space: 2 GiB like a Win32 process, reserved up front and backed by lazily
   zero-filled pages, so only memory the guest touches costs RAM. From the bottom: the NULL
   guard, the TEB, the image (at RT_X86_IMG_VA, emitted per module), the heap from the next
   64 KiB boundary after the image up to RT_X86_HEAP_END, the 16 MiB main-thread stack, then the
   API sentinel addresses. rosettost-ir's X86_* constants describe the same layout. */
#define RT_X86_ARENA_SIZE   0x80000000u
#define RT_X86_NULL_GUARD   0x00010000u /* guest addresses below this trap like an unmapped NULL page */
#define RT_X86_MAIN_TEB_VA  0x00010000u /* the main thread's TEB; other threads get theirs from the heap */
#define RT_X86_PEB_VA       0x00011000u
#define RT_X86_STACK_SIZE   0x01000000u
#define RT_X86_STACK_TOP    0x7FFDFF00u
#define RT_X86_HEAP_END     (RT_X86_STACK_TOP + 0x100u - RT_X86_STACK_SIZE)
#define RT_X86_SENTINEL_VA  0x7FFE0000u
#define RT_X86_SENTINEL_MAX 0x00010000u

extern uint8_t *g_x86_mem;
extern uint32_t g_x86_img_va;
/* GetCommandLineA/W as guest strings. */
extern uint32_t g_x86_cmdline_a_va, g_x86_cmdline_w_va;
/* This thread's TEB (the base of FS:), its own for every guest thread. */
extern _Thread_local uint32_t g_x86_teb;
#define RT_X86_TEB_VA g_x86_teb

static inline __attribute__((noreturn)) void rt_x86_oob(uint32_t va, uint64_t sz) {
    fprintf(stderr, "[rosettost trap] x86 out-of-bounds memory access at 0x%08x (size %llu)\n", va, (unsigned long long)sz);
    /* ROSETTOST_TRACE_CRASH=1 adds the native stack, whose fn_<rva> frames name the guest code */
    if (getenv("ROSETTOST_TRACE_CRASH")) { void *bt[48]; backtrace_symbols_fd(bt, backtrace(bt, 48), 2); }
    _exit(125);
}
/* div/idiv raised #DE (1: zero divisor, 2: quotient too large). x86 guests can't dispatch
   exceptions yet, so the app stops with the exception Windows would raise. */
static inline __attribute__((noreturn)) void rt_x86_divide_fault(unsigned kind, uint32_t rva) {
    fprintf(stderr, "[rosettost trap] x86 guest raised %s at RVA 0x%x; x86 exception handling is not supported yet\n",
            kind == 1 ? "EXCEPTION_INT_DIVIDE_BY_ZERO (0xC0000094)" : "EXCEPTION_INT_OVERFLOW (0xC0000095)", rva);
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

/* --- x87 register stack (x86 guests) ---
   ST(i) are RtF80 values: the x87's 80-bit extended format exactly as it sits in memory (a
   64-bit significand with an explicit integer bit, then the sign and a 15-bit exponent). The
   arithmetic on them is done in software by the rt_x87l_* functions in the x86 runtime, so
   every host gets the x87's precision: an Apple Silicon long double is only a double. The
   status word (condition codes and exception bits), the control word and the top of the stack
   are rt_x87_sw, rt_x87_fpcw and rt_x87_top, shared with the x64 helpers. Arithmetic and FSQRT
   round with the control word's rounding mode and precision control; FRNDINT, FIST, FST and
   FSCALE with its rounding mode, and those set C1 when they round a result up.
   shortcut: of the exception flags only invalid operation (IE) and divide by zero (ZE) are set,
   none of them trap, the transcendental instructions leave C1 alone, and the tag word is not
   modelled (every register reads as valid); add the other flags if a guest checks for
   precision, underflow or overflow, and tags if a guest relies on FXAM reporting empty
   registers. */
typedef struct {
    uint64_t m;  /* significand, the integer bit at bit 63 */
    uint16_t se; /* sign at bit 15, biased exponent below it */
} RtF80;
#define RT_F80(se, m) ((RtF80){(uint64_t)(m), (uint16_t)(se)})
/* The x87 "real indefinite", the result of an invalid operation. */
#define RT_X87L_INDEF RT_F80(0xFFFFu, 0xC000000000000000ULL)
typedef struct {
    RtF80 st[8];
} RtX87;
extern _Thread_local RtX87 g_x87;
extern _Thread_local unsigned rt_x87_top;
extern _Thread_local uint16_t rt_x87_sw;
extern _Thread_local uint16_t rt_x87_fpcw;
extern _Thread_local uint32_t rt_mxcsr;
#define RT_ST(i) g_x87.st[(rt_x87_top + (unsigned)(i)) & 7u]
static inline void rt_x87_push(RtF80 v) { rt_x87_top = (rt_x87_top - 1u) & 7u; g_x87.st[rt_x87_top] = v; }
static inline RtF80 rt_x87_pop(void) { RtF80 v = g_x87.st[rt_x87_top]; rt_x87_top = (rt_x87_top + 1u) & 7u; return v; }
/* 80-bit values at host address a (FLD and FSTP m80, FSAVE, FXSAVE), bit for bit. */
static inline RtF80 rt_x87l_from80(uint64_t a) {
    RtF80 v;
    memcpy(&v.m, (const void *)(uintptr_t)a, 8); memcpy(&v.se, (const void *)(uintptr_t)(a + 8), 2);
    return v;
}
static inline void rt_x87l_to80(uint64_t a, RtF80 v) {
    memcpy((void *)(uintptr_t)a, &v.m, 8); memcpy((void *)(uintptr_t)(a + 8), &v.se, 2);
}
/* FILD: every 64-bit integer is exact. */
static inline RtF80 rt_x87l_from_i64(int64_t v) {
    if (v == 0) return RT_F80(0, 0);
    uint64_t m = v < 0 ? 0 - (uint64_t)v : (uint64_t)v;
    int z = __builtin_clzll(m);
    return RT_F80((v < 0 ? 0x8000u : 0u) | (unsigned)(16383 + 63 - z), m << z);
}
/* op: 0 add, 1 sub, 2 mul, 3 div. */
RtF80 rt_x87l_arith(RtF80 a, RtF80 b, int op);
RtF80 rt_x87l_sqrt(RtF80 a);
/* FRNDINT. */
RtF80 rt_x87l_rint(RtF80 v);
/* FIST, FISTP and FISTTP (trunc = 1): out-of-range values and NaN store the integer indefinite. */
uint64_t rt_x87l_to_int(RtF80 v, int bits, int trunc);
/* FLD m32 and m64 (exact) and FST m32 and m64 (rounded with the control word's mode). */
RtF80 rt_x87l_from_f32(float f);
RtF80 rt_x87l_from_f64(double d);
float rt_x87l_to_f32(RtF80 v);
double rt_x87l_to_f64(RtF80 v);
/* -1, 0 or 1 as a < b, a == b or a > b; 2 when unordered. */
int rt_x87l_cmp(RtF80 a, RtF80 b);
/* FCOM, FUCOM, FICOM, FTST: C3 C2 C0 = 000 greater, 001 less, 100 equal, 111 unordered. */
void rt_x87l_compare(RtF80 a, RtF80 b);
/* FXAM: C1 is the sign, C3 C2 C0 the class. */
void rt_x87l_fxam(RtF80 v);
void rt_x87l_fprem(void);
void rt_x87l_fprem1(void);
/* FSCALE: a * 2^trunc(b). */
RtF80 rt_x87l_scale(RtF80 a, RtF80 b);
void rt_x87l_fxtract(void);
void rt_x87l_fsin(void);
void rt_x87l_fcos(void);
void rt_x87l_fsincos(void);
void rt_x87l_fptan(void);
void rt_x87l_fpatan(void);
void rt_x87l_fyl2x(void);
void rt_x87l_fyl2xp1(void);
void rt_x87l_f2xm1(void);
/* ZF/PF/CF as set by FCOMI and FUCOMI: unordered = 111, less = 001, equal = 100, greater = 000. */
static inline void rt_x86_fcmp_flags(CpuState *c, RtF80 a, RtF80 b) {
    int r = rt_x87l_cmp(a, b);
    c->zf = r == 2 || r == 0; c->pf = r == 2; c->cf = r == 2 || r < 0;
    c->of = 0; c->sf = 0;
}

/* FXSAVE and FXRSTOR in the 32-bit layout: x87 control and status words at 0 and 2, the
   abridged tag byte at 4, MXCSR and its mask at 24 and 28, ST0-ST7 at 32 (16 bytes each) and
   XMM0-XMM7 at 160.
   shortcut: x87 tags read as all valid and the last-instruction pointers as zero; track them
   if a guest inspects a saved image instead of only restoring it. */
static inline void rt_x86_fxsave(CpuState *c, uint32_t va) {
    uint8_t *p = (uint8_t *)rt_x86_ptr(va, 288);
    uint16_t fsw = (uint16_t)((rt_x87_sw & ~0x3800u) | ((rt_x87_top & 7u) << 11));
    uint32_t mx[2] = {rt_mxcsr, 0xFFFFu};
    memset(p, 0, 24); memset(p + 32, 0, 128);
    memcpy(p, &rt_x87_fpcw, 2); memcpy(p + 2, &fsw, 2); p[4] = 0xFF;
    memcpy(p + 24, mx, 8);
    for (int i = 0; i < 8; i++) rt_x87l_to80((uint64_t)(uintptr_t)(p + 32 + 16 * i), RT_ST(i));
    for (int i = 0; i < 8; i++) memcpy(p + 160 + 16 * i, c->xmm[i], 16);
}
static inline void rt_x86_fxrstor(CpuState *c, uint32_t va) {
    const uint8_t *p = (const uint8_t *)rt_x86_ptr(va, 288);
    uint16_t fsw; uint32_t mx;
    memcpy(&rt_x87_fpcw, p, 2); memcpy(&fsw, p + 2, 2); memcpy(&mx, p + 24, 4);
    rt_x87_sw = (uint16_t)(fsw & ~0x3800u); rt_x87_top = (fsw >> 11) & 7u;
    for (int i = 0; i < 8; i++) RT_ST(i) = rt_x87l_from80((uint64_t)(uintptr_t)(p + 32 + 16 * i));
    for (int i = 0; i < 8; i++) memcpy(c->xmm[i], p + 160 + 16 * i, 16);
    unsigned rc = (mx >> 13) & 3u;
    rt_mxcsr = mx;
    fesetround(rc == 0 ? FE_TONEAREST : rc == 1 ? FE_DOWNWARD : rc == 2 ? FE_UPWARD : FE_TOWARDZERO);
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
/* CPUID reports exactly what the x86 lifter implements, so CPU dispatch in the guest (CRT
   memcpy, codecs, crypto) only picks paths that are translated: the x87, CMOV, CMPXCHG8B,
   FXSAVE, SSE through SSE4.2, POPCNT, LZCNT, BMI1, BMI2, ADX, MOVBE, AES-NI, PCLMULQDQ and
   SHA. MMX, AVX and XSAVE are not lifted for x86 guests, so they are off and OSXSAVE is
   clear. */
static inline void rt_x86_cpuid(CpuState *c) {
    uint32_t leaf = (uint32_t)c->rax, sub = (uint32_t)c->rcx, a = 0, b = 0, cx = 0, d = 0;
    switch (leaf) {
    case 0: a = 7; b = 0x756E6547u; d = 0x49656E69u; cx = 0x6C65746Eu; break; /* GenuineIntel */
    case 1:
        a = 0x000706A1u; b = 0x00000800u; /* family 6, 64-byte CLFLUSH line */
        /* SSE3 PCLMULQDQ SSSE3 SSE4.1 SSE4.2 MOVBE POPCNT AES */
        cx = (1u << 0) | (1u << 1) | (1u << 9) | (1u << 19) | (1u << 20) | (1u << 22) | (1u << 23) | (1u << 25);
        /* FPU TSC CX8 CMOV CLFSH FXSR SSE SSE2 and system bits; MMX is not lifted, so it is off. */
        d = 0x070BFBFFu;
        break;
    case 7:
        if (sub == 0) b = (1u << 3) | (1u << 8) | (1u << 19) | (1u << 29); /* BMI1 BMI2 ADX SHA */
        break;
    case 0x80000000u: a = 0x80000004u; break;
    case 0x80000001u: cx = 0x00000121u; d = 0x00100000u; break; /* LAHF LZCNT PREFETCHW, NX */
    case 0x80000002u: a = 0x65736f52u; b = 0x736f7474u; cx = 0x72742074u; d = 0x6c736e61u; break;
    case 0x80000003u: a = 0x64657461u; b = 0x36387820u; cx = 0x55504320u; break; /* "Rosettost translated x86 CPU" */
    default: break;
    }
    c->rax = a; c->rbx = b; c->rcx = cx; c->rdx = d;
}
/* XCR0: only x87 and SSE state, as there is no AVX. */
static inline void rt_x86_xgetbv(CpuState *c) {
    c->rax = (uint32_t)c->rcx == 0 ? 3u : 0u;
    c->rdx = 0;
}
static inline uint64_t rt_x86_rdtsc(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

/* Bytes the call site pops after an indirect call to `t`: for an API sentinel, the stdcall
   arguments its adapter leaves on the stack (g_x86_sentinel_pop has one entry per import,
   including the ones GetProcAddress hands out, and 0xFFFFFFFF for an unknown count); nothing
   for guest code. */
extern const uint32_t g_x86_sentinel_pop[];
extern const uint32_t g_x86_sentinel_npop;
static inline uint32_t rt_x86_import_pop(uint32_t t) {
    uint32_t i = t - RT_X86_SENTINEL_VA;
    if (t < RT_X86_SENTINEL_VA || i >= g_x86_sentinel_npop) return 0;
    uint32_t p = g_x86_sentinel_pop[i];
    if (p == 0xFFFFFFFFu) {
        fprintf(stderr, "[rosettost trap] x86 call to a stdcall import with unknown argument count (import %u)\n", i);
        _exit(125);
    }
    return p;
}

/* ---- guest and host addresses ----
   The native lowerings take host pointers. A guest address `va` is the host pointer
   g_x86_mem + va, so a lowering may only hand the guest memory that lies inside the arena:
   every allocation the glue makes for the guest comes from the arena (see the malloc macros
   below), and the adapters turn arena pointers back into guest addresses. */
static inline bool rt_x86_in_arena(uint64_t p) {
    uint64_t base = (uint64_t)(uintptr_t)g_x86_mem;
    return g_x86_mem && p >= base && p < base + RT_X86_ARENA_SIZE;
}
/* Guest address of an arena host pointer (0 for NULL). */
static inline uint32_t rt_x86_va_of(const void *p) {
    return p ? (uint32_t)((const uint8_t *)p - g_x86_mem) : 0u;
}
/* Host pointer for a guest address (NULL for 0); traps outside the arena or below the NULL guard. */
static inline void *rt_x86_host(uint32_t va) { return va ? rt_x86_ptr(va, 0) : NULL; }
/* A 64-bit value the native side hands the guest as a 32-bit slot: arena pointers become guest
   addresses, everything else (handles, sizes, -1) keeps its low 32 bits. */
static inline uint32_t rt_x86_to_guest(uint64_t v) {
    return rt_x86_in_arena(v) ? (uint32_t)(v - (uint64_t)(uintptr_t)g_x86_mem) : (uint32_t)v;
}

/* The guest stack pointer of the API call in progress on this thread (0 while guest code runs),
   so callbacks the lowering makes run on the guest stack below the caller's arguments. */
extern _Thread_local uint32_t g_x86_cb_esp;
/* Guest address of the first variable argument of the C runtime call in progress. */
extern _Thread_local uint32_t g_x86_va;
/* Calls guest function `fn` with `n` 32-bit stack arguments and returns EAX. */
uint32_t rt_x86_guest_call(uint32_t fn, int n, const uint32_t *args);
/* Pointer results: arena pointers become guest addresses, API sentinels their guest sentinel,
   the kernel32 pseudo-module its x86 value; anything else that isn't a 32-bit value traps. */
uint32_t rt_x86_ptr_out(uint64_t v);
uint64_t rt_x86_hmod_in(uint32_t va);
/* Guest address of a per-thread arena buffer of `n` bytes, kept in *slot between calls. */
uint32_t rt_x86_tls_buf(uint32_t *slot, uint32_t *cap, uint32_t n);

/* ---- the guest heap ----
   rt_x86_alloc and friends work on guest addresses; the host-pointer versions back the glue's
   malloc family, so everything the glue allocates is reachable by the guest. free and realloc
   of a pointer outside the arena (memory libc allocated itself, such as getline's buffers) go
   to the host allocator. */
uint32_t rt_x86_alloc(size_t n, bool zero);
uint32_t rt_x86_free(uint32_t va);
uint32_t rt_x86_size(uint32_t va);
uint32_t rt_x86_realloc(uint32_t va, size_t n, bool zero);
/* Page-granular memory for VirtualAlloc, thread stacks and file views: `align` is a power of
   two of at least 4 KiB, and the pages come back zeroed. */
uint32_t rt_x86_pages_alloc(size_t len, uint32_t align, uint32_t type);
void rt_x86_pages_free(uint32_t va, size_t len);
void *rt_x86_hmalloc(size_t n);
void *rt_x86_hcalloc(size_t a, size_t b);
void *rt_x86_hrealloc(void *p, size_t n);
void rt_x86_hfree(void *p);
char *rt_x86_hstrdup(const char *s);
char *rt_x86_hstrndup(const char *s, size_t n);
int rt_x86_hmemalign(void **out, size_t align, size_t n);
void *rt_x86_haligned(size_t align, size_t n);
size_t rt_x86_hsize(const void *p);
#ifdef __APPLE__
#include <malloc/malloc.h>
#else
#include <malloc.h>
#endif
#define malloc(n) rt_x86_hmalloc(n)
#define calloc(a, b) rt_x86_hcalloc((a), (b))
#define realloc(p, n) rt_x86_hrealloc((p), (n))
#define free(p) rt_x86_hfree(p)
#define strdup(s) rt_x86_hstrdup(s)
#define strndup(s, n) rt_x86_hstrndup((s), (n))
#define posix_memalign(o, a, n) rt_x86_hmemalign((o), (a), (n))
#define aligned_alloc(a, n) rt_x86_haligned((a), (n))
#define malloc_size(p) rt_x86_hsize(p)
#define malloc_usable_size(p) rt_x86_hsize(p)

/* x86 guest threads get a stack and a TEB of their own in the arena; rt_x86_thread_enter makes
   them this thread's and returns the initial ESP. */
typedef struct { uint32_t teb, stack; } RtX86Thread;
bool rt_x86_thread_enter(RtX86Thread *t, uint32_t tid, uint32_t *esp_out);
void rt_x86_thread_leave(RtX86Thread *t);

/* The kernel32 pseudo-module handle (RT_KERNEL32_MOD_HANDLE natively) as an x86 guest sees it. */
#define RT_X86_K32_HMOD 0x7FFF0000u
/* The handles LoadLibrary gives the system DLLs with lowered APIs (RT_SYSMOD_HANDLE_BASE + i
   natively) as an x86 guest sees them: RT_X86_SYSMOD_VA + i, addresses nothing is mapped at. */
#define RT_X86_SYSMOD_VA 0x7FFF0100u
#define RT_X86_SYSMOD_NATIVE 0x5359534D00000000ULL
"#;

pub const X86_RUNTIME_C: &str = r#"
uint8_t *g_x86_mem = NULL;
uint32_t g_x86_img_va = RT_X86_IMG_VA;
_Thread_local RtX87 g_x87;
_Thread_local uint32_t g_x86_eflags_hi;
_Thread_local uint32_t g_x86_teb = RT_X86_MAIN_TEB_VA;
_Thread_local uint32_t g_x86_cb_esp = 0;
_Thread_local uint32_t g_x86_va = 0;
uint32_t g_x86_cmdline_a_va = 0;
uint32_t g_x86_cmdline_w_va = 0;

/* --- x87 extended precision in software (the RtF80 helpers declared in the header) ---
   Values are unpacked to a sign, an int exponent and a 64-bit significand, worked on exactly
   in 128-bit integers and rounded once by rt_f80_pack, the way the x87 rounds its results. */
typedef unsigned __int128 rt_u128;

enum { RT_F80_ZERO, RT_F80_FINITE, RT_F80_INF, RT_F80_NAN, RT_F80_BAD };

/* The rounding mode (0 nearest, 1 down, 2 up, 3 toward zero) and the significand bits (24, 53
   or 64) the control word selects. */
static unsigned rt_f80_rc(void) { return (rt_x87_fpcw >> 10) & 3u; }
static int rt_f80_pc(void) {
    unsigned pc = (rt_x87_fpcw >> 8) & 3u;
    return pc == 0 ? 24 : pc == 2 ? 53 : 64;
}

/* The kind of v. For a finite nonzero value, also its significand shifted so bit 63 is set
   and the matching biased exponent, below 1 for denormals: v = *sig * 2^(*e - 16383 - 63).
   Pseudo-denormals (exponent 0, integer bit set) are finite like denormals; unnormals,
   pseudo-infinities and pseudo-NaNs are encodings the x87 rejects (RT_F80_BAD). */
static int rt_f80_kind(RtF80 v, int32_t *e, uint64_t *sig) {
    int32_t x = v.se & 0x7FFF;
    uint64_t m = v.m;
    *e = 0; *sig = 0;
    if (x == 0x7FFF) {
        if (!(m >> 63)) return RT_F80_BAD;
        return (m << 1) ? RT_F80_NAN : RT_F80_INF;
    }
    if (x == 0) {
        if (m == 0) return RT_F80_ZERO;
        x = 1; /* denormals have exponent 1's scale */
    } else if (!(m >> 63)) {
        return RT_F80_BAD;
    }
    int z = __builtin_clzll(m);
    *e = x - z; *sig = m << z;
    return RT_F80_FINITE;
}

static RtF80 rt_f80_inf(int neg) { return RT_F80((neg ? 0x8000u : 0u) | 0x7FFFu, 0x8000000000000000ULL); }
static RtF80 rt_f80_zero(int neg) { return RT_F80(neg ? 0x8000u : 0u, 0); }
/* An invalid operation: the IE flag and the indefinite. */
static RtF80 rt_f80_invalid(void) { rt_x87_sw |= 1u; return RT_X87L_INDEF; }

/* The result when a or b is a NaN. An SNaN raises the invalid exception. The result is the
   QNaN operand; between two NaNs of the same kind, the larger significand, or the positive one
   on a tie. It is always quieted. */
static RtF80 rt_f80_nan(RtF80 a, RtF80 b) {
    int32_t e; uint64_t s;
    int na = rt_f80_kind(a, &e, &s) == RT_F80_NAN, nb = rt_f80_kind(b, &e, &s) == RT_F80_NAN;
    int sa = na && !(a.m & 0x4000000000000000ULL), sb = nb && !(b.m & 0x4000000000000000ULL);
    if (sa || sb) rt_x87_sw |= 1u;
    RtF80 r;
    if (!nb) r = a;
    else if (!na) r = b;
    else if (sa != sb) r = sa ? b : a;
    else if (a.m != b.m) r = a.m > b.m ? a : b;
    else r = (a.se & 0x8000u) ? b : a;
    r.m |= 0x4000000000000000ULL;
    return r;
}

/* Sets *r and returns 1 when an unsupported encoding or a NaN decides the result of a two
   operand instruction. */
static int rt_f80_special2(RtF80 a, RtF80 b, int ka, int kb, RtF80 *r) {
    if (ka == RT_F80_BAD || kb == RT_F80_BAD) { *r = rt_f80_invalid(); return 1; }
    if (ka == RT_F80_NAN || kb == RT_F80_NAN) { *r = rt_f80_nan(a, b); return 1; }
    return 0;
}

/* w / 2^sh rounded to an integer with mode rc, for a value of sign neg. When the magnitude
   was rounded up, C1 is set, as the x87 reports it; callers clear C1 first. */
static rt_u128 rt_f80_shr_round(rt_u128 w, int32_t sh, int neg, unsigned rc) {
    if (sh <= 0) return w;
    rt_u128 q, rem, half;
    if (sh > 128) { q = 0; rem = w != 0; half = 2; } /* all of w is below half a unit */
    else if (sh == 128) { q = 0; rem = w; half = (rt_u128)1 << 127; }
    else { q = w >> sh; rem = w & (((rt_u128)1 << sh) - 1); half = (rt_u128)1 << (sh - 1); }
    int inc;
    switch (rc) {
    case 0: inc = rem > half || (rem == half && (q & 1)); break;
    case 1: inc = neg && rem != 0; break;
    case 2: inc = !neg && rem != 0; break;
    default: inc = 0; break;
    }
    if (inc) rt_x87_sw |= 0x0200u;
    return q + (rt_u128)inc;
}

/* The x87 value for sign neg and the exact value s * 2^(e - 16383 - 127), rounded to p
   significand bits with mode rc. Tiny results become denormals and huge ones infinity or the
   largest finite value, as the masked underflow and overflow responses give. */
static RtF80 rt_f80_pack(int neg, int32_t e, rt_u128 s, int p, unsigned rc) {
    uint16_t sign = neg ? 0x8000u : 0u;
    if (s == 0) return RT_F80(sign, 0);
    uint64_t hi = (uint64_t)(s >> 64);
    int z = hi ? __builtin_clzll(hi) : 64 + __builtin_clzll((uint64_t)s);
    s <<= z; e -= z;
    int32_t sh = 128 - p;
    int tiny = e < 1;
    if (tiny) { sh += 1 - e > 200 ? 200 : 1 - e; e = 1; }
    rt_u128 r = rt_f80_shr_round(s, sh, neg, rc);
    if (!tiny && (r >> p)) { r >>= 1; e += 1; } /* rounding carried into a new top bit */
    if (e >= 0x7FFF) {
        /* Rounding to infinity is rounding up; rounding to the largest value never is. */
        int to_inf = rc == 0 || (rc == 1 && neg) || (rc == 2 && !neg);
        rt_x87_sw = (uint16_t)((rt_x87_sw & ~0x0200u) | (to_inf ? 0x0200u : 0u));
        return to_inf ? rt_f80_inf(neg) : RT_F80(sign | 0x7FFEu, ~0ULL << (64 - p));
    }
    uint64_t m = (uint64_t)r << (64 - p);
    /* A tiny result that rounded up to the integer bit is the smallest normal. */
    if (tiny) return RT_F80(sign | (m >> 63 ? 1u : 0u), m);
    return RT_F80(sign | (uint16_t)e, m);
}

RtF80 rt_x87l_arith(RtF80 a, RtF80 b, int op) {
    int32_t ea, eb; uint64_t ma, mb; RtF80 r;
    rt_x87_sw &= (uint16_t)~0x0200u;
    int ka = rt_f80_kind(a, &ea, &ma), kb = rt_f80_kind(b, &eb, &mb);
    if (rt_f80_special2(a, b, ka, kb, &r)) return r;
    int na = a.se >> 15, nb = b.se >> 15, p = rt_f80_pc();
    unsigned rc = rt_f80_rc();
    if (op <= 1) {
        if (op == 1) { nb ^= 1; b.se ^= 0x8000u; }
        if (ka == RT_F80_INF || kb == RT_F80_INF) {
            if (ka == kb && na != nb) return rt_f80_invalid(); /* inf - inf */
            return ka == RT_F80_INF ? a : b;
        }
        if (ka == RT_F80_ZERO && kb == RT_F80_ZERO) return rt_f80_zero(na == nb ? na : rc == 1);
        /* x + 0 is x, still rounded to the precision control. */
        if (ka == RT_F80_ZERO) return rt_f80_pack(nb, eb, (rt_u128)mb << 64, p, rc);
        if (kb == RT_F80_ZERO) return rt_f80_pack(na, ea, (rt_u128)ma << 64, p, rc);
        if (ea < eb || (ea == eb && ma < mb)) {
            int32_t te = ea; ea = eb; eb = te;
            uint64_t tm = ma; ma = mb; mb = tm;
            int tn = na; na = nb; nb = tn;
        }
        /* Significands at bit 126, the smaller one shifted right with the bits it loses kept
           as a sticky bit 0; 63 guard bits make that exact enough for every rounding. */
        rt_u128 x = (rt_u128)ma << 63, y = (rt_u128)mb << 63;
        int32_t d = ea - eb;
        if (d >= 127) y = 1;
        else if (d > 0) y = (y >> d) | ((y & (((rt_u128)1 << d) - 1)) != 0);
        if (na == nb) return rt_f80_pack(na, ea + 1, x + y, p, rc);
        if (x == y) return rt_f80_zero(rc == 1);
        return rt_f80_pack(na, ea + 1, x - y, p, rc);
    }
    int n = na ^ nb;
    if (op == 2) {
        if (ka == RT_F80_INF || kb == RT_F80_INF) {
            if (ka == RT_F80_ZERO || kb == RT_F80_ZERO) return rt_f80_invalid(); /* 0 * inf */
            return rt_f80_inf(n);
        }
        if (ka == RT_F80_ZERO || kb == RT_F80_ZERO) return rt_f80_zero(n);
        return rt_f80_pack(n, ea + eb - 16383 + 1, (rt_u128)ma * mb, p, rc);
    }
    if (ka == RT_F80_INF) return kb == RT_F80_INF ? rt_f80_invalid() : rt_f80_inf(n);
    if (kb == RT_F80_INF) return rt_f80_zero(n);
    if (kb == RT_F80_ZERO) {
        if (ka == RT_F80_ZERO) return rt_f80_invalid(); /* 0 / 0 */
        rt_x87_sw |= 4u;
        return rt_f80_inf(n);
    }
    if (ka == RT_F80_ZERO) return rt_f80_zero(n);
    /* 128 quotient bits, ma * 2^127 / mb, in two 64-bit steps; a nonzero final remainder is
       the sticky bit. */
    rt_u128 num = (rt_u128)ma << 63;
    uint64_t q1 = (uint64_t)(num / mb);
    rt_u128 num2 = (num % mb) << 64;
    uint64_t q2 = (uint64_t)(num2 / mb);
    rt_u128 q = ((rt_u128)q1 << 64) | q2 | (rt_u128)((num2 % mb) != 0);
    return rt_f80_pack(n, ea - eb + 16383, q, p, rc);
}

RtF80 rt_x87l_sqrt(RtF80 a) {
    int32_t e; uint64_t m;
    rt_x87_sw &= (uint16_t)~0x0200u;
    int k = rt_f80_kind(a, &e, &m);
    if (k == RT_F80_BAD) return rt_f80_invalid();
    if (k == RT_F80_NAN) return rt_f80_nan(a, a);
    if (k == RT_F80_ZERO) return a; /* sqrt(-0) is -0 */
    if (a.se >> 15) return rt_f80_invalid();
    if (k == RT_F80_INF) return a;
    /* a = n * 2^(u - sh) with an even power, n in [2^126, 2^128), so its integer square root r
       has 64 bits. The remainder n - r^2 tells whether the rest of the root is above one half
       (more than r) and whether it is zero. */
    int32_t u = e - 16383, sh = (u & 1) ? 127 : 126;
    rt_u128 n = (rt_u128)m << (sh - 63);
    uint64_t r = 0;
    for (int i = 63; i >= 0; i--) {
        uint64_t t = r | (1ULL << i);
        if ((rt_u128)t * t <= n) r = t;
    }
    rt_u128 rem = n - (rt_u128)r * r;
    rt_u128 s = ((rt_u128)r << 64) | (rem > r ? (3ULL << 62) : rem != 0 ? 1u : 0u);
    return rt_f80_pack(0, (u - sh) / 2 + 16383 + 63, s, rt_f80_pc(), rt_f80_rc());
}

/* v rounded to an integer with mode rc. */
static RtF80 rt_f80_round_int(RtF80 v, unsigned rc) {
    int32_t e; uint64_t m;
    rt_x87_sw &= (uint16_t)~0x0200u;
    int k = rt_f80_kind(v, &e, &m);
    if (k == RT_F80_BAD) return rt_f80_invalid();
    if (k == RT_F80_NAN) return rt_f80_nan(v, v);
    int32_t u = e - 16383;
    if (k != RT_F80_FINITE || u >= 63) return v;
    int neg = v.se >> 15;
    rt_u128 i = rt_f80_shr_round(m, 63 - u, neg, rc);
    return rt_f80_pack(neg, 16383 + 127, i, 64, 0); /* exact: i has at most 64 bits */
}
RtF80 rt_x87l_rint(RtF80 v) { return rt_f80_round_int(v, rt_f80_rc()); }

uint64_t rt_x87l_to_int(RtF80 v, int bits, int trunc) {
    uint64_t indef = 1ULL << (bits - 1);
    int32_t e; uint64_t m;
    rt_x87_sw &= (uint16_t)~0x0200u;
    int k = rt_f80_kind(v, &e, &m);
    if (k == RT_F80_ZERO) return 0;
    int32_t u = e - 16383;
    if (k != RT_F80_FINITE || u > 63) { rt_x87_sw |= 1u; return indef; }
    int neg = v.se >> 15;
    rt_u128 i = rt_f80_shr_round(m, 63 - u, neg, trunc ? 3u : rt_f80_rc());
    if (neg ? i > indef : i >= indef) { rt_x87_sw |= 1u; return indef; }
    return neg ? 0 - (uint64_t)i : (uint64_t)i;
}

/* An IEEE binary value (fbits fraction bits, ebits exponent bits) as an x87 value, exactly. An
   SNaN raises the invalid exception and loads quieted. */
static RtF80 rt_f80_from_ieee(uint64_t u, int fbits, int ebits) {
    uint16_t sign = ((u >> (fbits + ebits)) & 1u) ? 0x8000u : 0u;
    int32_t x = (int32_t)((u >> fbits) & ((1u << ebits) - 1u)), bias = (1 << (ebits - 1)) - 1;
    uint64_t f = u & ((1ULL << fbits) - 1);
    if (x == (1 << ebits) - 1) {
        if (!f) return RT_F80(sign | 0x7FFFu, 0x8000000000000000ULL);
        uint64_t m = 0x8000000000000000ULL | (f << (63 - fbits));
        if (!(m & 0x4000000000000000ULL)) { rt_x87_sw |= 1u; m |= 0x4000000000000000ULL; }
        return RT_F80(sign | 0x7FFFu, m);
    }
    if (x == 0) {
        if (!f) return RT_F80(sign, 0);
        x = 1;
    } else {
        f |= 1ULL << fbits;
    }
    int z = __builtin_clzll(f); /* the value is f * 2^(x - bias - fbits) */
    return RT_F80(sign | (uint16_t)(x - bias - fbits + 16383 + 63 - z), f << z);
}
RtF80 rt_x87l_from_f32(float f) { uint32_t u; memcpy(&u, &f, 4); return rt_f80_from_ieee(u, 23, 8); }
RtF80 rt_x87l_from_f64(double d) { uint64_t u; memcpy(&u, &d, 8); return rt_f80_from_ieee(u, 52, 11); }

/* v rounded to an IEEE binary format with mode rc, as its bit pattern. */
static uint64_t rt_f80_to_ieee(RtF80 v, int fbits, int ebits, unsigned rc) {
    int32_t e; uint64_t m;
    rt_x87_sw &= (uint16_t)~0x0200u;
    int k = rt_f80_kind(v, &e, &m), neg = v.se >> 15;
    int32_t emax = (1 << ebits) - 1, bias = (1 << (ebits - 1)) - 1;
    uint64_t sign = (uint64_t)neg << (fbits + ebits), inf = (uint64_t)emax << fbits;
    if (k == RT_F80_BAD) { rt_x87_sw |= 1u; v = RT_X87L_INDEF; sign = 1ULL << (fbits + ebits); k = RT_F80_NAN; }
    if (k == RT_F80_ZERO) return sign;
    if (k == RT_F80_INF) return sign | inf;
    if (k == RT_F80_NAN) {
        if (!(v.m & 0x4000000000000000ULL)) rt_x87_sw |= 1u;
        return sign | inf | (1ULL << (fbits - 1)) | ((v.m >> (63 - fbits)) & ((1ULL << fbits) - 1));
    }
    int32_t be = e - 16383 + bias, sh = 63 - fbits;
    if (be < 1) { sh += 1 - be > 200 ? 200 : 1 - be; be = 1; }
    if (be < emax) {
        /* r has the integer bit at bit fbits for a normal result, so adding (be - 1) << fbits
           gives the encoding; a rounding carry moves into the exponent by itself, and a
           denormal that rounds up becomes the smallest normal. */
        uint64_t bits = (uint64_t)rt_f80_shr_round(m, sh, neg, rc) + ((uint64_t)(be - 1) << fbits);
        if ((bits >> fbits) < (uint64_t)emax) return sign | bits;
    }
    int to_inf = rc == 0 || (rc == 1 && neg) || (rc == 2 && !neg);
    rt_x87_sw = (uint16_t)((rt_x87_sw & ~0x0200u) | (to_inf ? 0x0200u : 0u));
    return sign | (to_inf ? inf : inf - 1);
}
float rt_x87l_to_f32(RtF80 v) {
    uint32_t u = (uint32_t)rt_f80_to_ieee(v, 23, 8, rt_f80_rc());
    float f; memcpy(&f, &u, 4);
    return f;
}
double rt_x87l_to_f64(RtF80 v) {
    uint64_t u = rt_f80_to_ieee(v, 52, 11, rt_f80_rc());
    double d; memcpy(&d, &u, 8);
    return d;
}

int rt_x87l_cmp(RtF80 a, RtF80 b) {
    int32_t ea, eb; uint64_t ma, mb;
    int ka = rt_f80_kind(a, &ea, &ma), kb = rt_f80_kind(b, &eb, &mb);
    if (ka >= RT_F80_NAN || kb >= RT_F80_NAN) return 2;
    if (ka == RT_F80_ZERO && kb == RT_F80_ZERO) return 0;
    int na = a.se >> 15, nb = b.se >> 15;
    if (na != nb) return na ? -1 : 1;
    /* Same sign: order the magnitudes, zero < finite < infinity. */
    int c = ka != kb ? (ka < kb ? -1 : 1)
          : ka != RT_F80_FINITE ? 0
          : ea != eb ? (ea < eb ? -1 : 1)
          : ma != mb ? (ma < mb ? -1 : 1) : 0;
    return na ? -c : c;
}
void rt_x87l_compare(RtF80 a, RtF80 b) {
    int c = rt_x87l_cmp(a, b);
    rt_x87_sw = (uint16_t)((rt_x87_sw & ~0x4700u) | (c == 2 ? 0x4500u : c < 0 ? 0x0100u : c == 0 ? 0x4000u : 0u));
}
void rt_x87l_fxam(RtF80 v) {
    int32_t e; uint64_t m;
    unsigned cls;
    switch (rt_f80_kind(v, &e, &m)) {
    case RT_F80_ZERO: cls = 0x4000u; break;                               /* C3 */
    case RT_F80_FINITE: cls = (v.se & 0x7FFF) ? 0x0400u : 0x4400u; break; /* normal C2, denormal C3 C2 */
    case RT_F80_INF: cls = 0x0500u; break;                                /* C2 C0 */
    case RT_F80_NAN: cls = 0x0100u; break;                                /* C0 */
    default: cls = 0; break;                                              /* unsupported */
    }
    rt_x87_sw = (uint16_t)((rt_x87_sw & ~0x4700u) | cls | ((v.se & 0x8000u) ? 0x0200u : 0u));
}

/* FPREM (truncated quotient, ieee = 0) and FPREM1 (nearest quotient, ieee = 1) of ST0 by ST1,
   exactly. When the exponents differ by less than 64 the remainder is complete: C2 is clear and
   the low three bits of the quotient are in C0, C3 and C1. Otherwise ST0 is only reduced by
   ST1 * 2^(D - N) with D the exponent difference, and C2 is set so the guest loops.
   shortcut: N is 32 + D % 32, inside the 32 to 63 the Intel manual allows, but CPUs pick their
   own N, so the partial remainders between steps can differ from a real CPU's (the final one
   is the same); match a specific CPU if a guest depends on the intermediate values. */
static void rt_x87l_prem(int ieee) {
    RtF80 a = RT_ST(0), b = RT_ST(1), r;
    int32_t ea, eb; uint64_t ma, mb;
    int ka = rt_f80_kind(a, &ea, &ma), kb = rt_f80_kind(b, &eb, &mb);
    rt_x87_sw &= (uint16_t)~0x4700u;
    if (rt_f80_special2(a, b, ka, kb, &r)) { RT_ST(0) = r; return; }
    if (kb == RT_F80_ZERO || ka == RT_F80_INF) { RT_ST(0) = rt_f80_invalid(); return; }
    if (ka == RT_F80_ZERO || kb == RT_F80_INF) return; /* ST0 stays, quotient 0 */
    int na = a.se >> 15;
    int32_t d = ea - eb;
    if (d >= 64) {
        int n = 32 + d % 32;
        RT_ST(0) = rt_f80_pack(na, ea - n + 64, ((rt_u128)ma << n) % mb, 64, 0);
        rt_x87_sw |= 0x0400u;
        return;
    }
    rt_u128 rem;
    int32_t re;
    uint64_t q = 0;
    if (d >= 0) {
        rt_u128 x = (rt_u128)ma << d;
        q = (uint64_t)(x / mb); rem = x % mb; re = eb + 64;
        /* The nearest quotient is one further from zero, which flips the remainder's sign. */
        if (ieee && (2 * rem > mb || (2 * rem == mb && (q & 1)))) { rem = mb - rem; q++; na ^= 1; }
    } else {
        rem = ma; re = ea + 64;
        if (ieee && d == -1 && ma > mb) { rem = 2 * (rt_u128)mb - ma; q = 1; na ^= 1; }
    }
    RT_ST(0) = rt_f80_pack(na, re, rem, 64, 0);
    rt_x87_sw |= (uint16_t)(((q & 4u) ? 0x0100u : 0) | ((q & 2u) ? 0x4000u : 0) | ((q & 1u) ? 0x0200u : 0));
}
void rt_x87l_fprem(void) { rt_x87l_prem(0); }
void rt_x87l_fprem1(void) { rt_x87l_prem(1); }

RtF80 rt_x87l_scale(RtF80 a, RtF80 b) {
    int32_t ea, eb; uint64_t ma, mb; RtF80 r;
    rt_x87_sw &= (uint16_t)~0x0200u;
    int ka = rt_f80_kind(a, &ea, &ma), kb = rt_f80_kind(b, &eb, &mb);
    if (rt_f80_special2(a, b, ka, kb, &r)) return r;
    int nb = b.se >> 15;
    if (kb == RT_F80_INF) {
        if (nb ? ka == RT_F80_INF : ka == RT_F80_ZERO) return rt_f80_invalid();
        return nb ? rt_f80_zero(a.se >> 15) : rt_f80_inf(a.se >> 15);
    }
    if (ka != RT_F80_FINITE) return a;
    /* trunc(b); past 2^18 every result overflows or underflows anyway. */
    int32_t u = eb - 16383, n = 0;
    if (kb == RT_F80_FINITE && u >= 0) n = u > 17 ? (1 << 18) : (int32_t)(mb >> (63 - u));
    if (nb) n = -n;
    return rt_f80_pack(a.se >> 15, ea + n, (rt_u128)ma << 64, 64, rt_f80_rc());
}

/* FXTRACT: ST0 becomes the unbiased exponent, then the significand (in [1, 2)) is pushed. */
void rt_x87l_fxtract(void) {
    RtF80 v = RT_ST(0), e, s;
    int32_t x; uint64_t m;
    switch (rt_f80_kind(v, &x, &m)) {
    case RT_F80_BAD: e = s = rt_f80_invalid(); break;
    case RT_F80_NAN: e = s = rt_f80_nan(v, v); break;
    case RT_F80_INF: e = rt_f80_inf(0); s = v; break;
    case RT_F80_ZERO: e = rt_f80_inf(1); s = v; rt_x87_sw |= 4u; break; /* divide by zero */
    default: e = rt_x87l_from_i64(x - 16383); s = RT_F80((v.se & 0x8000u) | 16383u, m); break;
    }
    RT_ST(0) = e;
    rt_x87_push(s);
}

/* The transcendental instructions are computed by the host C library on host long doubles: on
   an x86-64 host that is the 80-bit format itself and the x87 does the work.
   shortcut: on a host whose long double is a double (Apple Silicon) operands and results are
   rounded to double, so results have double precision and operands beyond double's range
   overflow; compute them on RtF80 if a guest needs more. */
#if __LDBL_MANT_DIG__ == 64
static long double rt_x87l_host(RtF80 v) {
    long double h = 0;
    memcpy(&h, &v.m, 8); memcpy((char *)&h + 8, &v.se, 2);
    return h;
}
static RtF80 rt_x87l_unhost(long double h) {
    RtF80 v;
    memcpy(&v.m, &h, 8); memcpy(&v.se, (const char *)&h + 8, 2);
    return v;
}
#elif __LDBL_MANT_DIG__ == 53
static long double rt_x87l_host(RtF80 v) {
    uint16_t sw = rt_x87_sw;
    uint64_t u = rt_f80_to_ieee(v, 52, 11, 0);
    rt_x87_sw = sw; /* the conversion is not an x87 instruction: keep C1 and the flags */
    double d; memcpy(&d, &u, 8);
    return d;
}
static RtF80 rt_x87l_unhost(long double h) { return rt_x87l_from_f64((double)h); }
#else
#error "x86 guests need a host long double with a 64-bit or 53-bit significand"
#endif
static int rt_x87l_finite(RtF80 v) {
    int32_t e; uint64_t m;
    int k = rt_f80_kind(v, &e, &m);
    return k == RT_F80_ZERO || k == RT_F80_FINITE;
}
/* FSIN, FCOS, FSINCOS and FPTAN leave an operand of 2^63 or more in magnitude in place and
   set C2; an infinite operand is an invalid operation. */
static int rt_x87l_trig_in_range(RtF80 v) {
    int32_t e; uint64_t m;
    int k = rt_f80_kind(v, &e, &m);
    rt_x87_sw &= (uint16_t)~0x0400u;
    if (k == RT_F80_FINITE && e - 16383 >= 63) { rt_x87_sw |= 0x0400u; return 0; }
    if (k == RT_F80_INF) rt_x87_sw |= 1u;
    return 1;
}
/* The result for an operand that is not finite: a NaN quieted, otherwise the indefinite. */
static RtF80 rt_x87l_trig_bad(RtF80 v) {
    int32_t e; uint64_t m;
    return rt_f80_kind(v, &e, &m) == RT_F80_NAN ? rt_f80_nan(v, v) : rt_f80_invalid();
}
void rt_x87l_fsin(void) {
    RtF80 v = RT_ST(0);
    if (rt_x87l_trig_in_range(v)) RT_ST(0) = rt_x87l_finite(v) ? rt_x87l_unhost(__builtin_sinl(rt_x87l_host(v))) : rt_x87l_trig_bad(v);
}
void rt_x87l_fcos(void) {
    RtF80 v = RT_ST(0);
    if (rt_x87l_trig_in_range(v)) RT_ST(0) = rt_x87l_finite(v) ? rt_x87l_unhost(__builtin_cosl(rt_x87l_host(v))) : rt_x87l_trig_bad(v);
}
void rt_x87l_fsincos(void) {
    RtF80 v = RT_ST(0);
    if (!rt_x87l_trig_in_range(v)) return;
    if (!rt_x87l_finite(v)) {
        RT_ST(0) = rt_x87l_trig_bad(v);
        rt_x87_push(RT_ST(0));
        return;
    }
    long double h = rt_x87l_host(v);
    RT_ST(0) = rt_x87l_unhost(__builtin_sinl(h));
    rt_x87_push(rt_x87l_unhost(__builtin_cosl(h)));
}
/* FPTAN pushes 1.0 after the tangent, or the NaN again when the tangent is a NaN. */
void rt_x87l_fptan(void) {
    RtF80 v = RT_ST(0);
    if (!rt_x87l_trig_in_range(v)) return;
    RtF80 t = rt_x87l_finite(v) ? rt_x87l_unhost(__builtin_tanl(rt_x87l_host(v))) : rt_x87l_trig_bad(v);
    int32_t e; uint64_t m;
    RT_ST(0) = t;
    rt_x87_push(rt_f80_kind(t, &e, &m) == RT_F80_NAN ? t : RT_F80(0x3FFFu, 0x8000000000000000ULL));
}
/* ST1 = r, the host result of op(ST1, ST0), then pop. An invalid operation (log of a negative
   number, 0 * infinity) gives the indefinite. */
static void rt_x87l_binary_pop(long double r) {
    RtF80 x = RT_ST(0), y = RT_ST(1), out;
    int32_t e; uint64_t m;
    int kx = rt_f80_kind(x, &e, &m), ky = rt_f80_kind(y, &e, &m);
    if (!rt_f80_special2(x, y, kx, ky, &out)) out = r != r ? rt_f80_invalid() : rt_x87l_unhost(r);
    (void)rt_x87_pop();
    RT_ST(0) = out;
}
void rt_x87l_fpatan(void) { rt_x87l_binary_pop(__builtin_atan2l(rt_x87l_host(RT_ST(1)), rt_x87l_host(RT_ST(0)))); }
void rt_x87l_fyl2x(void) { rt_x87l_binary_pop(rt_x87l_host(RT_ST(1)) * __builtin_log2l(rt_x87l_host(RT_ST(0)))); }
void rt_x87l_fyl2xp1(void) {
    rt_x87l_binary_pop(rt_x87l_host(RT_ST(1)) * (__builtin_log1pl(rt_x87l_host(RT_ST(0))) * 1.44269504088896340735992468100189214L));
}
/* F2XM1: 2^ST0 - 1. */
void rt_x87l_f2xm1(void) {
    RtF80 v = RT_ST(0);
    int32_t e; uint64_t m;
    int k = rt_f80_kind(v, &e, &m);
    if (k == RT_F80_BAD) RT_ST(0) = rt_f80_invalid();
    else if (k == RT_F80_NAN) RT_ST(0) = rt_f80_nan(v, v);
    else RT_ST(0) = rt_x87l_unhost(__builtin_expm1l(rt_x87l_host(v) * 0.693147180559945309417232121458176568L));
}

/* Bytes reserved after the arena with no access, so a lowering that writes past the end of a
   guest buffer whose size it can't know (sprintf, strcpy) faults instead of reaching host
   memory. */
#define RT_X86_GUARD_SIZE 0x10000000u

/* ---- pages: free ranges of the heap area and the regions VirtualQuery reports ----
   Both tables live in host memory, so the guest can't corrupt them. */
typedef struct { uint32_t va, len; } RtX86Range;
typedef struct {
    uint32_t va, len;      /* page-aligned */
    uint32_t base;         /* AllocationBase */
    uint32_t state;        /* MEM_COMMIT 0x1000 or MEM_RESERVE 0x2000 */
    uint32_t type;         /* MEM_PRIVATE 0x20000, MEM_MAPPED 0x40000, MEM_IMAGE 0x1000000 */
} RtX86Region;
/* Allocations VirtualAlloc made (only those may be VirtualFree'd), marked in the type's low bit. */
#define RT_X86_VA_OWNED 1u
static RtX86Range *g_x86_free_ranges = NULL;
static size_t g_x86_nfree = 0, g_x86_capfree = 0;
static RtX86Region *g_x86_regions = NULL;
static size_t g_x86_nregions = 0, g_x86_capregions = 0;
static pthread_mutex_t g_x86_pages_mu = PTHREAD_MUTEX_INITIALIZER;
static uint32_t g_x86_heap_va = 0;
static uint64_t g_x86_free_bytes = 0;

static void *rt_x86_grow(void *arr, size_t *cap, size_t elem) {
    size_t ncap = *cap ? *cap * 2 : 256;
    void *n = (realloc)(arr, ncap * elem);
    if (!n) rt_trap("out of host memory for the x86 page tables");
    *cap = ncap;
    return n;
}

/* Index of the first free range starting at or after va. */
static size_t rt_x86_free_lower(uint32_t va) {
    size_t lo = 0, hi = g_x86_nfree;
    while (lo < hi) { size_t mid = (lo + hi) / 2; if (g_x86_free_ranges[mid].va < va) lo = mid + 1; else hi = mid; }
    return lo;
}
static void rt_x86_free_insert(uint32_t va, uint32_t len) {
    size_t i = rt_x86_free_lower(va);
    bool merge_prev = i > 0 && g_x86_free_ranges[i - 1].va + g_x86_free_ranges[i - 1].len == va;
    bool merge_next = i < g_x86_nfree && va + len == g_x86_free_ranges[i].va;
    if (merge_prev && merge_next) {
        g_x86_free_ranges[i - 1].len += len + g_x86_free_ranges[i].len;
        memmove(&g_x86_free_ranges[i], &g_x86_free_ranges[i + 1], (g_x86_nfree - i - 1) * sizeof(RtX86Range));
        g_x86_nfree--;
    } else if (merge_prev) {
        g_x86_free_ranges[i - 1].len += len;
    } else if (merge_next) {
        g_x86_free_ranges[i].va = va;
        g_x86_free_ranges[i].len += len;
    } else {
        if (g_x86_nfree == g_x86_capfree) g_x86_free_ranges = (RtX86Range *)rt_x86_grow(g_x86_free_ranges, &g_x86_capfree, sizeof(RtX86Range));
        memmove(&g_x86_free_ranges[i + 1], &g_x86_free_ranges[i], (g_x86_nfree - i) * sizeof(RtX86Range));
        g_x86_free_ranges[i].va = va;
        g_x86_free_ranges[i].len = len;
        g_x86_nfree++;
    }
}
/* Takes [va, va+len) out of free range i, which contains it. */
static void rt_x86_free_take(size_t i, uint32_t va, uint32_t len) {
    RtX86Range r = g_x86_free_ranges[i];
    uint32_t before = va - r.va, after = (r.va + r.len) - (va + len);
    if (before && after) {
        g_x86_free_ranges[i].len = before;
        if (g_x86_nfree == g_x86_capfree) g_x86_free_ranges = (RtX86Range *)rt_x86_grow(g_x86_free_ranges, &g_x86_capfree, sizeof(RtX86Range));
        memmove(&g_x86_free_ranges[i + 2], &g_x86_free_ranges[i + 1], (g_x86_nfree - i - 1) * sizeof(RtX86Range));
        g_x86_free_ranges[i + 1].va = va + len;
        g_x86_free_ranges[i + 1].len = after;
        g_x86_nfree++;
    } else if (before) {
        g_x86_free_ranges[i].len = before;
    } else if (after) {
        g_x86_free_ranges[i].va = va + len;
        g_x86_free_ranges[i].len = after;
    } else {
        memmove(&g_x86_free_ranges[i], &g_x86_free_ranges[i + 1], (g_x86_nfree - i - 1) * sizeof(RtX86Range));
        g_x86_nfree--;
    }
}

static size_t rt_x86_region_lower(uint32_t va) {
    size_t lo = 0, hi = g_x86_nregions;
    while (lo < hi) { size_t mid = (lo + hi) / 2; if (g_x86_regions[mid].va < va) lo = mid + 1; else hi = mid; }
    return lo;
}
static void rt_x86_region_add(uint32_t va, uint32_t len, uint32_t base, uint32_t state, uint32_t type) {
    size_t i = rt_x86_region_lower(va);
    if (g_x86_nregions == g_x86_capregions) g_x86_regions = (RtX86Region *)rt_x86_grow(g_x86_regions, &g_x86_capregions, sizeof(RtX86Region));
    memmove(&g_x86_regions[i + 1], &g_x86_regions[i], (g_x86_nregions - i) * sizeof(RtX86Region));
    RtX86Region r = { va, len, base, state, type };
    g_x86_regions[i] = r;
    g_x86_nregions++;
}
/* The region containing va, or -1. */
static long rt_x86_region_find(uint32_t va) {
    size_t i = rt_x86_region_lower(va + 1u);
    if (i == 0) return -1;
    RtX86Region *r = &g_x86_regions[i - 1];
    return (va >= r->va && va - r->va < r->len) ? (long)(i - 1) : -1;
}
/* Removes every region of the allocation that starts at base. */
static void rt_x86_region_drop_alloc(uint32_t base) {
    size_t w = 0;
    for (size_t i = 0; i < g_x86_nregions; i++) if (g_x86_regions[i].base != base) g_x86_regions[w++] = g_x86_regions[i];
    g_x86_nregions = w;
}
/* Gives [va, va+len) (inside one allocation) the state `state`, splitting regions as needed,
   then merges neighbours of the same allocation and state. */
static void rt_x86_region_set_state(uint32_t va, uint32_t len, uint32_t state) {
    uint32_t end = va + len;
    for (size_t i = 0; i < g_x86_nregions; i++) {
        RtX86Region r = g_x86_regions[i];
        uint32_t rend = r.va + r.len;
        if (rend <= va || r.va >= end || r.state == state) continue;
        uint32_t a = r.va > va ? r.va : va, b = rend < end ? rend : end;
        /* Split r into [r.va, a), [a, b) and [b, rend). */
        g_x86_regions[i].len = a - r.va;
        if (b < rend) rt_x86_region_add(b, rend - b, r.base, r.state, r.type);
        rt_x86_region_add(a, b - a, r.base, state, r.type);
    }
    size_t w = 0;
    for (size_t i = 0; i < g_x86_nregions; i++) {
        RtX86Region r = g_x86_regions[i];
        if (r.len == 0) continue;
        if (w && g_x86_regions[w - 1].base == r.base && g_x86_regions[w - 1].state == r.state
            && g_x86_regions[w - 1].va + g_x86_regions[w - 1].len == r.va) { g_x86_regions[w - 1].len += r.len; continue; }
        g_x86_regions[w++] = r;
    }
    g_x86_nregions = w;
}

/* Puts fresh zero pages under [va, va+len), so freed memory gives its RAM back. */
static uint32_t g_x86_host_page = 4096u;
/* Fresh mmap pages replace the whole host pages inside [va, va+len), which gives their RAM back;
   the partial host pages at either end (4 KiB guest pages on a 16 KiB-page host) are cleared in
   place, because remapping them would also erase their neighbours. */
static void rt_x86_zero_pages(uint32_t va, uint32_t len) {
    uint32_t hp = g_x86_host_page;
    uint32_t lo = (va + hp - 1u) & ~(hp - 1u), hi = (va + len) & ~(hp - 1u);
    if (len >= 0x10000u && hi > lo) {
        int flags = MAP_PRIVATE | MAP_ANON | MAP_FIXED;
#ifdef MAP_NORESERVE
        flags |= MAP_NORESERVE;
#endif
        if (mmap(g_x86_mem + lo, hi - lo, PROT_READ | PROT_WRITE, flags, -1, 0) != MAP_FAILED) {
            memset(g_x86_mem + va, 0, lo - va);
            memset(g_x86_mem + hi, 0, va + len - hi);
            return;
        }
    }
    memset(g_x86_mem + va, 0, len);
}

static uint32_t rt_x86_pages_alloc_locked(size_t len, uint32_t align, uint32_t type) {
    if (len == 0 || len > RT_X86_ARENA_SIZE) return 0;
    uint32_t n = (uint32_t)((len + 0xFFFu) & ~(size_t)0xFFFu);
    for (size_t i = 0; i < g_x86_nfree; i++) {
        RtX86Range r = g_x86_free_ranges[i];
        uint64_t start = ((uint64_t)r.va + align - 1u) & ~(uint64_t)(align - 1u);
        if (start + n > (uint64_t)r.va + r.len) continue;
        rt_x86_free_take(i, (uint32_t)start, n);
        rt_x86_region_add((uint32_t)start, n, (uint32_t)start, 0x1000u, type);
        g_x86_free_bytes -= n;
        return (uint32_t)start;
    }
    return 0;
}
uint32_t rt_x86_pages_alloc(size_t len, uint32_t align, uint32_t type) {
    pthread_mutex_lock(&g_x86_pages_mu);
    uint32_t va = rt_x86_pages_alloc_locked(len, align, type);
    pthread_mutex_unlock(&g_x86_pages_mu);
    return va;
}
/* Reserves exactly [va, va+len) when it is free (VirtualAlloc at an address). */
static uint32_t rt_x86_pages_alloc_at(uint32_t va, size_t len, uint32_t type) {
    uint32_t n = (uint32_t)((len + 0xFFFu) & ~(size_t)0xFFFu);
    pthread_mutex_lock(&g_x86_pages_mu);
    size_t i = rt_x86_free_lower(va + 1u);
    if (i > 0) {
        RtX86Range r = g_x86_free_ranges[i - 1];
        if (va >= r.va && (uint64_t)va + n <= (uint64_t)r.va + r.len) {
            rt_x86_free_take(i - 1, va, n);
            rt_x86_region_add(va, n, va, 0x1000u, type);
            g_x86_free_bytes -= n;
            pthread_mutex_unlock(&g_x86_pages_mu);
            return va;
        }
    }
    pthread_mutex_unlock(&g_x86_pages_mu);
    return 0;
}
void rt_x86_pages_free(uint32_t va, size_t len) {
    uint32_t n = (uint32_t)((len + 0xFFFu) & ~(size_t)0xFFFu);
    pthread_mutex_lock(&g_x86_pages_mu);
    long ri = rt_x86_region_find(va);
    bool mapped = ri >= 0 && (g_x86_regions[ri].type & 0x40000u);
    pthread_mutex_unlock(&g_x86_pages_mu);
    /* A file view is replaced by fresh pages; zeroing it in place would write to the file. */
    if (mapped) {
        n = (n + g_x86_host_page - 1u) & ~(g_x86_host_page - 1u);
        int flags = MAP_PRIVATE | MAP_ANON | MAP_FIXED;
#ifdef MAP_NORESERVE
        flags |= MAP_NORESERVE;
#endif
        if (mmap(g_x86_mem + va, n, PROT_READ | PROT_WRITE, flags, -1, 0) == MAP_FAILED) rt_trap("cannot unmap an x86 file view");
    } else {
        rt_x86_zero_pages(va, n);
    }
    pthread_mutex_lock(&g_x86_pages_mu);
    rt_x86_region_drop_alloc(va);
    rt_x86_free_insert(va, n);
    g_x86_free_bytes += n;
    pthread_mutex_unlock(&g_x86_pages_mu);
}
/* Size of the allocation that starts at va, or 0. */
static uint32_t rt_x86_alloc_extent(uint32_t va) {
    uint32_t n = 0;
    pthread_mutex_lock(&g_x86_pages_mu);
    for (size_t i = 0; i < g_x86_nregions; i++) if (g_x86_regions[i].base == va) n += g_x86_regions[i].len;
    pthread_mutex_unlock(&g_x86_pages_mu);
    return n;
}


/* ---- VirtualAlloc, VirtualFree and VirtualQuery over the guest address space ---- */
static uint32_t rt_x86_virtual_alloc(uint32_t addr, uint32_t size, uint32_t type) {
    if (type & 0x20000000u) { g_last_error = 1314; return 0; } /* MEM_LARGE_PAGES needs a privilege */
    if (type & 0x80000u) { if (!addr) { g_last_error = 87; return 0; } return addr & ~0xFFFu; } /* MEM_RESET */
    if (!(type & 0x3000u) || size == 0) { g_last_error = 87; return 0; }
    uint32_t owned = 0x20000u | RT_X86_VA_OWNED;
    if (!addr || (type & 0x2000u)) {
        uint32_t va;
        uint64_t end = ((uint64_t)addr + size + 0xFFFu) & ~(uint64_t)0xFFFu;
        if (!addr) va = rt_x86_pages_alloc(size, 0x10000u, owned);
        else va = (end <= RT_X86_ARENA_SIZE) ? rt_x86_pages_alloc_at(addr & ~0xFFFFu, (size_t)(end - (addr & ~0xFFFFu)), owned) : 0;
        if (!va) { g_last_error = addr ? 487u : 8u; return 0; }
        if (!(type & 0x1000u)) {
            pthread_mutex_lock(&g_x86_pages_mu);
            rt_x86_region_set_state(va, addr ? (uint32_t)(end - va) : (size + 0xFFFu) & ~0xFFFu, 0x2000u);
            pthread_mutex_unlock(&g_x86_pages_mu);
        }
        return va; /* a reservation starts at the 64 KiB boundary at or below addr */
    }
    /* MEM_COMMIT inside an existing reservation: the pages are already there, and zero. */
    uint32_t lo = addr & ~0xFFFu;
    uint64_t hi = ((uint64_t)addr + size + 0xFFFu) & ~(uint64_t)0xFFFu;
    pthread_mutex_lock(&g_x86_pages_mu);
    long r = rt_x86_region_find(lo);
    bool ok = r >= 0 && (g_x86_regions[r].type & RT_X86_VA_OWNED);
    if (ok) {
        uint32_t base = g_x86_regions[r].base, ext = 0;
        for (size_t i = 0; i < g_x86_nregions; i++) if (g_x86_regions[i].base == base) ext += g_x86_regions[i].len;
        ok = hi <= (uint64_t)base + ext;
        if (ok) rt_x86_region_set_state(lo, (uint32_t)(hi - lo), 0x1000u);
    }
    pthread_mutex_unlock(&g_x86_pages_mu);
    if (!ok) { g_last_error = 487; return 0; }
    return lo;
}

static uint32_t rt_x86_virtual_free(uint32_t addr, uint32_t size, uint32_t type) {
    pthread_mutex_lock(&g_x86_pages_mu);
    long r = rt_x86_region_find(addr & ~0xFFFu);
    bool owned = r >= 0 && (g_x86_regions[r].type & RT_X86_VA_OWNED);
    uint32_t base = owned ? g_x86_regions[r].base : 0, ext = 0;
    for (size_t i = 0; owned && i < g_x86_nregions; i++) if (g_x86_regions[i].base == base) ext += g_x86_regions[i].len;
    pthread_mutex_unlock(&g_x86_pages_mu);
    if (type == 0x8000u) { /* MEM_RELEASE: the whole reservation, by its base, with size 0 */
        if (size != 0) { g_last_error = 87; return 0; }
        if (!owned || addr != base) { g_last_error = 487; return 0; }
        rt_x86_pages_free(base, ext);
        return 1;
    }
    if (type == 0x4000u) { /* MEM_DECOMMIT: back to reserved, and zero when committed again */
        if (!owned) { g_last_error = 487; return 0; }
        uint32_t lo = addr & ~0xFFFu;
        uint64_t hi = size ? (((uint64_t)addr + size + 0xFFFu) & ~(uint64_t)0xFFFu) : (uint64_t)base + ext;
        if (hi > (uint64_t)base + ext) { g_last_error = 487; return 0; }
        rt_x86_zero_pages(lo, (uint32_t)(hi - lo));
        pthread_mutex_lock(&g_x86_pages_mu);
        rt_x86_region_set_state(lo, (uint32_t)(hi - lo), 0x2000u);
        pthread_mutex_unlock(&g_x86_pages_mu);
        return 1;
    }
    g_last_error = 87;
    return 0;
}

/* MEMORY_BASIC_INFORMATION (28 bytes on x86). Committed memory reads as PAGE_READWRITE, which is
   what the arena really is (see VirtualProtect). */
static uint32_t rt_x86_virtual_query(uint32_t va, uint32_t out_va, uint32_t len) {
    if (len < 28u) { g_last_error = 24; return 0; }
    if (va >= RT_X86_SENTINEL_VA) { g_last_error = 87; return 0; }
    uint32_t page = va & ~0xFFFu, mbi[7] = { page, 0, 0, 0, 0, 0, 0 };
    pthread_mutex_lock(&g_x86_pages_mu);
    long r = rt_x86_region_find(page);
    if (r >= 0) {
        RtX86Region g = g_x86_regions[r];
        mbi[1] = g.base; mbi[2] = 0x04u; mbi[3] = g.va + g.len - page; mbi[4] = g.state;
        mbi[5] = g.state == 0x1000u ? 0x04u : 0u; mbi[6] = g.type & ~RT_X86_VA_OWNED;
    } else {
        size_t i = rt_x86_region_lower(page);
        uint32_t next = i < g_x86_nregions ? g_x86_regions[i].va : RT_X86_SENTINEL_VA;
        mbi[3] = next - page; mbi[4] = 0x10000u; mbi[5] = 0x01u; /* MEM_FREE, PAGE_NOACCESS */
    }
    pthread_mutex_unlock(&g_x86_pages_mu);
    memcpy(rt_x86_ptr(out_va, 28), mbi, 28);
    return 28;
}

/* ---- malloc: size classes carved from 64 KiB page runs, larger blocks get pages of their own ----
   Every block has a 16-byte header before it: the class (or the page count) and a magic word.
   Free blocks of a class form a list through their first word. Headers and links live in
   guest-writable memory, so each one is checked before use; a bad link drops the list. */
#define RT_X86_HMAGIC 0x5A11B10Cu
#define RT_X86_HMAGIC_BIG 0x1A46EB10u
#define RT_X86_HMAGIC_FREE 0xF4EEB10Cu
#define RT_X86_HMAGIC_ALIGNED 0xA11A11A1u
#define RT_X86_SMALL_MAX 32768u
static const uint32_t g_x86_class_size[] = {
    16, 32, 48, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 448, 512, 640, 768, 896, 1024,
    1280, 1536, 1792, 2048, 2560, 3072, 3584, 4096, 5120, 6144, 7168, 8192, 10240, 12288, 14336,
    16384, 20480, 24576, 28672, 32768,
};
#define RT_X86_NCLASS (sizeof(g_x86_class_size) / sizeof(g_x86_class_size[0]))
static uint32_t g_x86_class_head[RT_X86_NCLASS];
static pthread_mutex_t g_x86_heap_mu = PTHREAD_MUTEX_INITIALIZER;

static unsigned rt_x86_class_of(size_t n) {
    unsigned lo = 0, hi = RT_X86_NCLASS - 1;
    while (lo < hi) { unsigned mid = (lo + hi) / 2; if (g_x86_class_size[mid] < n) lo = mid + 1; else hi = mid; }
    return lo;
}
static bool rt_x86_heap_block_ok(uint32_t va) {
    return va >= g_x86_heap_va + 16u && va < RT_X86_HEAP_END && (va & 15u) == 0;
}

uint32_t rt_x86_alloc(size_t n, bool zero) {
    if (n == 0) n = 1;
    if (n > RT_X86_ARENA_SIZE) return 0;
    if (n > RT_X86_SMALL_MAX) {
        uint32_t pages = rt_x86_pages_alloc(n + 16u, 0x1000u, 0x20000u);
        if (!pages) return 0;
        uint32_t hdr[4] = { (uint32_t)((n + 16u + 0xFFFu) >> 12), RT_X86_HMAGIC_BIG, (uint32_t)n, 0 };
        memcpy(g_x86_mem + pages, hdr, 16);
        return pages + 16u; /* fresh pages are already zero */
    }
    unsigned k = rt_x86_class_of(n);
    uint32_t bsz = g_x86_class_size[k] + 16u;
    pthread_mutex_lock(&g_x86_heap_mu);
    uint32_t va = g_x86_class_head[k];
    if (va && !rt_x86_heap_block_ok(va)) va = g_x86_class_head[k] = 0;
    bool fresh = false;
    if (!va) {
        uint32_t chunk = bsz * 16u > 0x10000u ? (bsz * 16u + 0xFFFFu) & ~0xFFFFu : 0x10000u;
        uint32_t run = rt_x86_pages_alloc(chunk, 0x1000u, 0x20000u);
        if (!run) { pthread_mutex_unlock(&g_x86_heap_mu); return 0; }
        /* Thread the run's blocks onto the free list; the first one is handed out now. */
        uint32_t count = chunk / bsz;
        for (uint32_t i = count; i-- > 1;) {
            uint32_t b = run + i * bsz + 16u;
            uint32_t hdr[4] = { k, RT_X86_HMAGIC_FREE, 0, 0 };
            memcpy(g_x86_mem + b - 16u, hdr, 16);
            memcpy(g_x86_mem + b, &g_x86_class_head[k], 4);
            g_x86_class_head[k] = b;
        }
        va = run + 16u;
        fresh = true;
    } else {
        uint32_t next; memcpy(&next, g_x86_mem + va, 4);
        g_x86_class_head[k] = (next == 0 || rt_x86_heap_block_ok(next)) ? next : 0;
    }
    uint32_t hdr[4] = { k, RT_X86_HMAGIC, (uint32_t)n, 0 };
    memcpy(g_x86_mem + va - 16u, hdr, 16);
    pthread_mutex_unlock(&g_x86_heap_mu);
    if (zero && !fresh) memset(g_x86_mem + va, 0, g_x86_class_size[k]); /* fresh runs are zero */
    return va;
}

/* Usable size of a live heap block, or 0 for anything else. */
static uint32_t rt_x86_block_cap(uint32_t va, uint32_t *magic_out) {
    if (!rt_x86_heap_block_ok(va)) return 0;
    uint32_t hdr[4]; memcpy(hdr, g_x86_mem + va - 16u, 16);
    if (magic_out) *magic_out = hdr[1];
    if (hdr[1] == RT_X86_HMAGIC && hdr[0] < RT_X86_NCLASS) return g_x86_class_size[hdr[0]];
    if (hdr[1] == RT_X86_HMAGIC_BIG && hdr[0] && hdr[0] <= (RT_X86_HEAP_END - va + 16u) >> 12) return (hdr[0] << 12) - 16u;
    return 0;
}

/* The real block behind an aligned block's header, or 0. */
static uint32_t rt_x86_aligned_base(uint32_t va) {
    if (!rt_x86_heap_block_ok(va)) return 0;
    uint32_t hdr[4]; memcpy(hdr, g_x86_mem + va - 16u, 16);
    return (hdr[1] == RT_X86_HMAGIC_ALIGNED && hdr[0] < va && va - hdr[0] <= 0x10000u) ? hdr[0] : 0;
}

uint32_t rt_x86_free(uint32_t va) {
    uint32_t raw = rt_x86_aligned_base(va);
    if (raw) { memset(g_x86_mem + va - 16u, 0, 16); return rt_x86_free(raw); }
    uint32_t magic = 0;
    uint32_t cap = rt_x86_block_cap(va, &magic);
    if (!cap) return 1;
    if (magic == RT_X86_HMAGIC_BIG) {
        uint32_t pages; memcpy(&pages, g_x86_mem + va - 16u, 4);
        memset(g_x86_mem + va - 16u, 0, 16);
        rt_x86_pages_free(va - 16u, (size_t)pages << 12);
        return 1;
    }
    pthread_mutex_lock(&g_x86_heap_mu);
    uint32_t k; memcpy(&k, g_x86_mem + va - 16u, 4);
    uint32_t hdr[4] = { k, RT_X86_HMAGIC_FREE, 0, 0 };
    memcpy(g_x86_mem + va - 16u, hdr, 16);
    memcpy(g_x86_mem + va, &g_x86_class_head[k], 4);
    g_x86_class_head[k] = va;
    pthread_mutex_unlock(&g_x86_heap_mu);
    return 1;
}

uint32_t rt_x86_size(uint32_t va) {
    if (rt_x86_aligned_base(va)) { uint32_t req; memcpy(&req, g_x86_mem + va - 8u, 4); return req; }
    uint32_t cap = rt_x86_block_cap(va, NULL);
    if (!cap) return 0xFFFFFFFFu;
    uint32_t req; memcpy(&req, g_x86_mem + va - 8u, 4);
    return req <= cap ? req : cap;
}

uint32_t rt_x86_realloc(uint32_t va, size_t n, bool zero) {
    if (va == 0) return rt_x86_alloc(n, zero);
    if (rt_x86_aligned_base(va)) { /* the new block need not keep the alignment, as with realloc */
        uint32_t old = rt_x86_size(va), nv = rt_x86_alloc(n, zero);
        if (!nv) return 0;
        memcpy(g_x86_mem + nv, g_x86_mem + va, old < n ? old : n);
        rt_x86_free(va);
        return nv;
    }
    uint32_t cap = rt_x86_block_cap(va, NULL);
    if (!cap) return 0;
    uint32_t old = rt_x86_size(va);
    if (n && n <= cap) {
        if (zero && n > old) memset(g_x86_mem + va + old, 0, n - old);
        uint32_t req = (uint32_t)n; memcpy(g_x86_mem + va - 8u, &req, 4);
        return va;
    }
    uint32_t nv = rt_x86_alloc(n, zero);
    if (!nv) return 0;
    memcpy(g_x86_mem + nv, g_x86_mem + va, old < n ? old : n);
    rt_x86_free(va);
    return nv;
}

/* The glue's malloc family (see the macros in the header). */
void *rt_x86_hmalloc(size_t n) { uint32_t va = rt_x86_alloc(n, false); return va ? g_x86_mem + va : NULL; }
void *rt_x86_hcalloc(size_t a, size_t b) {
    if (a && b > SIZE_MAX / a) return NULL;
    uint32_t va = rt_x86_alloc(a * b, true);
    return va ? g_x86_mem + va : NULL;
}
void rt_x86_hfree(void *p) {
    if (!p) return;
    if (rt_x86_in_arena((uint64_t)(uintptr_t)p)) rt_x86_free(rt_x86_va_of(p));
    else (free)(p);
}
void *rt_x86_hrealloc(void *p, size_t n) {
    if (p && !rt_x86_in_arena((uint64_t)(uintptr_t)p)) return (realloc)(p, n);
    if (p && n == 0) { rt_x86_hfree(p); return NULL; }
    uint32_t va = rt_x86_realloc(rt_x86_va_of(p), n, false);
    return va ? g_x86_mem + va : NULL;
}
char *rt_x86_hstrdup(const char *s) {
    size_t n = strlen(s) + 1;
    char *d = (char *)rt_x86_hmalloc(n);
    if (d) memcpy(d, s, n);
    return d;
}
char *rt_x86_hstrndup(const char *s, size_t n) {
    size_t len = strnlen(s, n);
    char *d = (char *)rt_x86_hmalloc(len + 1);
    if (d) { memcpy(d, s, len); d[len] = 0; }
    return d;
}
size_t rt_x86_hsize(const void *p) {
    if (!p) return 0;
    if (!rt_x86_in_arena((uint64_t)(uintptr_t)p)) {
#ifdef __APPLE__
        return (malloc_size)(p);
#else
        return (malloc_usable_size)((void *)p);
#endif
    }
    uint32_t s = rt_x86_size(rt_x86_va_of(p));
    return s == 0xFFFFFFFFu ? 0 : s;
}
/* Aligned blocks (posix_memalign, aligned_alloc): over-allocate, and put a header just below
   the result that names the real block, so free and the size query find it. */
void *rt_x86_haligned(size_t align, size_t n) {
    if (align <= 16) return rt_x86_hmalloc(n);
    if (align & (align - 1) || n > RT_X86_ARENA_SIZE || align > RT_X86_ARENA_SIZE) return NULL;
    uint8_t *raw = (uint8_t *)rt_x86_hmalloc(n + align + 16u);
    if (!raw) return NULL;
    uintptr_t a = ((uintptr_t)(raw + 16u) + align - 1u) & ~(uintptr_t)(align - 1u);
    uint32_t hdr[4] = { rt_x86_va_of(raw), RT_X86_HMAGIC_ALIGNED, (uint32_t)n, 0 };
    memcpy((void *)(a - 16u), hdr, 16);
    return (void *)a;
}
int rt_x86_hmemalign(void **out, size_t align, size_t n) {
    void *p = rt_x86_haligned(align, n);
    if (!p) return ENOMEM;
    *out = p;
    return 0;
}

/* Reserves the arena and places the heap after the image. Runs first in main, before anything
   allocates. */
static bool rt_x86_arena_init(void) {
    int flags = MAP_PRIVATE | MAP_ANON;
#ifdef MAP_NORESERVE
    flags |= MAP_NORESERVE;
#endif
    /* The base is 4 GiB aligned: a host pointer aligned to any power of two up to 2 GiB is a
       guest address with the same alignment (_aligned_malloc, posix_memalign), and the low
       32 bits of a host pointer into the arena are its guest address, so a 64-bit value the
       glue hands an x86 guest (an LPARAM, a heap block in a structure) only needs truncating. */
    const uint64_t align = 0x100000000ULL;
    size_t total = (size_t)RT_X86_ARENA_SIZE + RT_X86_GUARD_SIZE;
    size_t span = total + (size_t)align;
    uint8_t *raw = (uint8_t *)mmap(NULL, span, PROT_NONE, flags, -1, 0);
    if (raw == MAP_FAILED) { perror("mmap x86 arena"); return false; }
    uint8_t *mem = (uint8_t *)(((uintptr_t)raw + align - 1u) & ~(uintptr_t)(align - 1u));
    if (mem > raw) munmap(raw, (size_t)(mem - raw));
    if (raw + span > mem + total) munmap(mem + total, (size_t)(raw + span - (mem + total)));
    long hp = sysconf(_SC_PAGESIZE);
    if (hp > 4096 && hp <= 0x10000 && (hp & (hp - 1)) == 0) g_x86_host_page = (uint32_t)hp;
    if (mprotect((uint8_t *)mem + RT_X86_NULL_GUARD, (size_t)RT_X86_ARENA_SIZE - RT_X86_NULL_GUARD, PROT_READ | PROT_WRITE) != 0) {
        perror("mprotect x86 arena");
        return false;
    }
    g_x86_mem = (uint8_t*)mem;
    uint64_t img_end = (uint64_t)g_x86_img_va + g_pe_image_size;
    if (g_x86_img_va < RT_X86_MAIN_TEB_VA + 0x10000u || img_end + 0x100000u > RT_X86_HEAP_END) {
        fprintf(stderr, "x86 image does not fit in the guest address space\n");
        return false;
    }
    if (g_api_sentinel_count > RT_X86_SENTINEL_MAX) {
        fprintf(stderr, "x86 image has too many imports\n");
        return false;
    }
    g_x86_heap_va = (uint32_t)((img_end + 0xFFFFu) & ~(uint64_t)0xFFFFu);
    rt_x86_free_insert(g_x86_heap_va, RT_X86_HEAP_END - g_x86_heap_va);
    g_x86_free_bytes = RT_X86_HEAP_END - g_x86_heap_va;
    uint32_t img_pages = (uint32_t)((g_pe_image_size + 0xFFFu) & ~(size_t)0xFFFu);
    rt_x86_region_add(RT_X86_MAIN_TEB_VA, 0x2000u, RT_X86_MAIN_TEB_VA, 0x1000u, 0x20000u);
    rt_x86_region_add(g_x86_img_va, img_pages, g_x86_img_va, 0x1000u, 0x1000000u);
    rt_x86_region_add(RT_X86_HEAP_END, RT_X86_STACK_SIZE, RT_X86_HEAP_END, 0x1000u, 0x20000u);
    return true;
}

/* Fills a TEB and, for the main thread, the PEB. */
static void rt_x86_teb_fill(uint32_t teb, uint32_t stack_lo, uint32_t stack_hi, uint32_t tid) {
    wr32_x86(teb + 0x00u, 0xFFFFFFFFu);      /* ExceptionList: end of the SEH chain */
    wr32_x86(teb + 0x04u, stack_hi);         /* StackBase */
    wr32_x86(teb + 0x08u, stack_lo);         /* StackLimit */
    wr32_x86(teb + 0x18u, teb);              /* Self */
    wr32_x86(teb + 0x20u, (uint32_t)getpid());
    wr32_x86(teb + 0x24u, tid);
    wr32_x86(teb + 0x30u, RT_X86_PEB_VA);
}
static void rt_x86_peb_fill(void) {
    wr32_x86(RT_X86_PEB_VA + 0x08u, g_x86_img_va); /* ImageBaseAddress */
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    wr32_x86(RT_X86_PEB_VA + 0x64u, cpus > 0 ? (uint32_t)cpus : 1u);
    wr32_x86(RT_X86_PEB_VA + 0xA4u, 10u);    /* OSMajorVersion, as GetVersionEx reports */
    wr32_x86(RT_X86_PEB_VA + 0xA8u, 0u);
    wr16_x86(RT_X86_PEB_VA + 0xACu, 19045u);
    wr32_x86(RT_X86_PEB_VA + 0xB0u, 2u);     /* VER_PLATFORM_WIN32_NT */
    /* ProcessParameters, which the static UCRT reads when the process ends: an empty
       RTL_USER_PROCESS_PARAMETERS (0x2A0 bytes on x86) in the rest of the PEB's page, with its
       lengths and PROCESS_PARAMETERS_NORMALIZED.
       shortcut: the strings and standard handles in it are empty; fill them in if a guest reads
       its command line or image path from here instead of calling the APIs. */
    uint32_t pp = RT_X86_PEB_VA + 0x800u;
    wr32_x86(pp, 0x2A0u); wr32_x86(pp + 4u, 0x2A0u); wr32_x86(pp + 8u, 1u);
    wr32_x86(RT_X86_PEB_VA + 0x10u, pp);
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
/* A string of `len` units, or NUL-terminated when len is negative (MultiByteToWideChar). */
static inline uint64_t rt_x86_strn(uint32_t va, unsigned unit, int32_t len) {
    return len < 0 ? rt_x86_str(va, unit) : rt_x86_buf(va, (uint64_t)(uint32_t)len * unit);
}
/* A resource or procedure name: a string, or an integer atom below 0x10000 passed as is. */
static inline uint64_t rt_x86_str_or_atom(uint32_t va, unsigned unit) {
    return va < 0x10000u ? (uint64_t)va : rt_x86_str(va, unit);
}
/* A guest pointer whose extent the lowering knows (a freed block, a SID): its start must be
   inside the arena, and the guard pages catch a read past the end of the arena. */
static inline uint64_t rt_x86_addr(uint32_t va) {
    if (va == 0) return 0;
    if (va < RT_X86_NULL_GUARD || va >= RT_X86_ARENA_SIZE) rt_x86_oob(va, 1);
    return (uint64_t)(uintptr_t)(g_x86_mem + va);
}
/* A guest address read from guest memory as a host pointer, or NULL when it isn't one. */
static inline uint64_t rt_x86_host_or_null(uint32_t va) {
    return (va >= RT_X86_NULL_GUARD && va < RT_X86_ARENA_SIZE) ? (uint64_t)(uintptr_t)(g_x86_mem + va) : 0;
}
/* A handle that is a pointer to a native object (find handles): translated like a pointer,
   while INVALID_HANDLE_VALUE and small values keep their meaning. */
static inline uint64_t rt_x86_hp_in(uint32_t v) {
    if (v >= RT_X86_NULL_GUARD && v < RT_X86_ARENA_SIZE) return (uint64_t)(uintptr_t)(g_x86_mem + v);
    return (uint64_t)(int64_t)(int32_t)v;
}
uint64_t rt_x86_hmod_in(uint32_t va) {
    if (va == RT_X86_K32_HMOD) return 0x4B45524E454C3332ULL; /* RT_KERNEL32_MOD_HANDLE */
    if (va >= RT_X86_SYSMOD_VA && va < RT_X86_SYSMOD_VA + 0x100u) return RT_X86_SYSMOD_NATIVE + (va - RT_X86_SYSMOD_VA);
    return va ? rt_x86_addr(va) : 0;
}
uint32_t rt_x86_ptr_out(uint64_t v) {
    if (rt_x86_in_arena(v)) return (uint32_t)(v - (uint64_t)(uintptr_t)g_x86_mem);
    uint64_t sent = (uint64_t)(uintptr_t)g_api_sentinels;
    if (g_api_sentinel_count && v >= sent && v < sent + g_api_sentinel_count) return RT_X86_SENTINEL_VA + (uint32_t)(v - sent);
    if (v == 0x4B45524E454C3332ULL) return RT_X86_K32_HMOD;
    if (v >= RT_X86_SYSMOD_NATIVE && v < RT_X86_SYSMOD_NATIVE + 0x100u) return RT_X86_SYSMOD_VA + (uint32_t)(v - RT_X86_SYSMOD_NATIVE);
    if ((v >> 32) == 0 || (v >> 32) == 0xFFFFFFFFu) return (uint32_t)v;
    fprintf(stderr, "[rosettost trap] a lowering returned host pointer 0x%llx to an x86 guest\n", (unsigned long long)v);
    _exit(125);
}

/* Per-thread copies of static results (strerror, localtime, inet_ntoa): msvcrt keeps them per
   thread too. shortcut: the buffers of a thread that ends are not freed; free them in the
   thread teardown if an app starts many threads that call these functions. */
uint32_t rt_x86_tls_buf(uint32_t *slot, uint32_t *cap, uint32_t n) {
    if (*slot && *cap >= n) return *slot;
    if (*slot) rt_x86_free(*slot);
    *slot = rt_x86_alloc(n < 64u ? 64u : n, true);
    *cap = *slot ? (n < 64u ? 64u : n) : 0;
    if (!*slot) rt_trap("out of guest memory for a static result buffer");
    return *slot;
}
/* Copies a static host string result into the per-thread buffer; arena results pass through. */
static uint32_t rt_x86_static_str(uint32_t *slot, uint32_t *cap, uint64_t p, unsigned unit) {
    if (!p) return 0;
    if (rt_x86_in_arena(p)) return rt_x86_va_of((const void *)(uintptr_t)p);
    size_t n = 0;
    if (unit == 1) n = strlen((const char *)(uintptr_t)p) + 1;
    else { const uint16_t *w = (const uint16_t *)(uintptr_t)p; while (w[n]) n++; n = (n + 1) * 2; }
    uint32_t va = rt_x86_tls_buf(slot, cap, (uint32_t)n);
    memcpy(g_x86_mem + va, (const void *)(uintptr_t)p, n);
    return va;
}
static uint32_t rt_x86_static_buf(uint32_t *slot, uint32_t *cap, uint64_t p, uint32_t n) {
    if (!p) return 0;
    if (rt_x86_in_arena(p)) return rt_x86_va_of((const void *)(uintptr_t)p);
    uint32_t va = rt_x86_tls_buf(slot, cap, n);
    memcpy(g_x86_mem + va, (const void *)(uintptr_t)p, n);
    return va;
}

/* Runs guest code as fn(args...) with 32-bit stack arguments: below the caller's arguments when
   a lowering is running on this thread, else on a private stack. The callee's own convention
   (cdecl or stdcall) doesn't matter, because this frame is thrown away afterwards. */
uint32_t rt_x86_guest_call(uint32_t fn, int n, const uint32_t *args) {
    if (!fn) return 0;
    const uint32_t private_size = 0x40000u;
    uint32_t top = g_x86_cb_esp, stk = 0;
    if (!top) {
        stk = rt_x86_pages_alloc(private_size, 0x1000u, 0x20000u);
        if (!stk) rt_trap("out of guest memory for a callback stack");
        top = stk + private_size;
    }
    /* Leave room below the caller's arguments, and align the arguments like a GCC call site. */
    uint32_t sp = ((top - 0x40u - 4u * (uint32_t)n) & ~0xFu);
    for (int i = 0; i < n; i++) wr32_x86(sp + 4u * (uint32_t)i, args[i]);
    CpuState cb; memset(&cb, 0, sizeof(cb));
    cb.rsp = sp;
    uint32_t saved = g_x86_cb_esp;
    g_x86_cb_esp = 0;
    rt_call_indirect(&cb, fn, 0ULL);
    g_x86_cb_esp = saved;
    if (stk) rt_x86_pages_free(stk, private_size);
    return (uint32_t)cb.rax;
}

/* ---- structures whose x86 layout differs, converted at the boundary ----
   Each converter pair turns the guest structure at `va` into the native one in `n` (returning
   the pointer the lowering gets) and back. */

/* SECURITY_ATTRIBUTES: 12 bytes on x86, 24 natively (bInheritHandle at +16). */
static inline uint64_t rt_x86_sa_in(uint32_t va, uint8_t n[24]) {
    if (!va) return 0;
    memset(n, 0, 24);
    uint32_t len = 24u; memcpy(n, &len, 4);
    uint64_t sd = rt_x86_addr(rd32_x86(va + 4u)); memcpy(n + 8, &sd, 8);
    uint32_t inh = rd32_x86(va + 8u); memcpy(n + 16, &inh, 4);
    return (uint64_t)(uintptr_t)n;
}

/* OVERLAPPED: 20 bytes on x86 (InternalHigh at +4, Offset at +8, hEvent at +16), 32 natively. */
static inline uint64_t rt_x86_overlapped_in(uint32_t va, uint8_t native[32]) {
    if (!va) return 0;
    const uint8_t *g = (const uint8_t*)(uintptr_t)rt_x86_buf(va, 20);
    memset(native, 0, 32);
    memcpy(native + 16, g + 8, 8);
    uint64_t ev = (uint64_t)(int64_t)(int32_t)rd32_x86(va + 16u);
    memcpy(native + 24, &ev, 8);
    return (uint64_t)(uintptr_t)native;
}
static inline void rt_x86_overlapped_out(uint32_t va, const uint8_t native[32]) {
    if (!va) return;
    memcpy(rt_x86_ptr(va, 4), native, 4);
    memcpy(rt_x86_ptr(va + 4u, 4), native + 8, 4);
}

/* STARTUPINFOA/W (CreateProcess): 68 bytes on x86, 104 natively. */
#define RT_X86_CV_NSIZE_sia 104
#define RT_X86_CV_NSIZE_siw 104
static uint64_t rt_x86_si_in(uint32_t va, uint8_t *n, unsigned unit) {
    memset(n, 0, 104);
    uint32_t cb = 104u; memcpy(n, &cb, 4);
    static const int ptr_off[3][2] = { { 4, 8 }, { 8, 16 }, { 12, 24 } };
    for (int i = 0; i < 3; i++) { uint64_t p = rt_x86_str(rd32_x86(va + (uint32_t)ptr_off[i][0]), unit); memcpy(n + ptr_off[i][1], &p, 8); }
    memcpy(n + 32, rt_x86_ptr(va + 16u, 36), 36); /* dwX .. cbReserved2 */
    uint64_t r2 = rt_x86_addr(rd32_x86(va + 52u)); memcpy(n + 72, &r2, 8);
    for (int i = 0; i < 3; i++) {
        uint64_t h = (uint64_t)(int64_t)(int32_t)rd32_x86(va + 56u + 4u * (uint32_t)i);
        memcpy(n + 80 + 8 * i, &h, 8);
    }
    return (uint64_t)(uintptr_t)n;
}
static uint64_t rt_x86_cv_sia_in(uint32_t va, uint8_t *n) { return va ? rt_x86_si_in(va, n, 1) : 0; }
static uint64_t rt_x86_cv_siw_in(uint32_t va, uint8_t *n) { return va ? rt_x86_si_in(va, n, 2) : 0; }
static void rt_x86_cv_sia_out(const uint8_t *n, uint32_t va) { (void)n; (void)va; }
static void rt_x86_cv_siw_out(const uint8_t *n, uint32_t va) { (void)n; (void)va; }

/* PROCESS_INFORMATION: two handles and two IDs, 16 bytes on x86, 24 natively. */
#define RT_X86_CV_NSIZE_pi 24
static uint64_t rt_x86_cv_pi_in(uint32_t va, uint8_t *n) {
    if (!va) return 0;
    rt_x86_ptr(va, 16);
    memset(n, 0, 24);
    return (uint64_t)(uintptr_t)n;
}
static void rt_x86_cv_pi_out(const uint8_t *n, uint32_t va) {
    uint64_t hp, ht; uint32_t ids[2];
    memcpy(&hp, n, 8); memcpy(&ht, n + 8, 8); memcpy(ids, n + 16, 8);
    wr32_x86(va, (uint32_t)hp); wr32_x86(va + 4u, (uint32_t)ht);
    wr32_x86(va + 8u, ids[0]); wr32_x86(va + 12u, ids[1]);
}

/* PROCESSENTRY32(W): th32DefaultHeapID is pointer-sized, so the x86 structure is 296 bytes
   (556 wide) and the native one 304 (568). */
#define RT_X86_CV_NSIZE_pe32 304
#define RT_X86_CV_NSIZE_pe32w 568
static uint64_t rt_x86_pe32_in(uint32_t va, uint8_t *n, uint32_t gsz, uint32_t nsz) {
    if (!va) return 0;
    uint32_t sz = rd32_x86(va);
    memset(n, 0, nsz);
    uint32_t want = sz >= gsz ? nsz : sz; memcpy(n, &want, 4);
    return (uint64_t)(uintptr_t)n;
}
static void rt_x86_pe32_out(const uint8_t *n, uint32_t va, uint32_t name_bytes) {
    uint8_t *g = (uint8_t *)rt_x86_ptr(va, 36u + name_bytes);
    memcpy(g + 4, n + 4, 8);                 /* cntUsage, th32ProcessID */
    uint64_t heap; memcpy(&heap, n + 16, 8);
    uint32_t heap32 = (uint32_t)heap; memcpy(g + 12, &heap32, 4);
    memcpy(g + 16, n + 24, 20);              /* th32ModuleID .. dwFlags */
    memcpy(g + 36, n + 44, name_bytes);      /* szExeFile */
}
static uint64_t rt_x86_cv_pe32_in(uint32_t va, uint8_t *n) { return rt_x86_pe32_in(va, n, 296u, 304u); }
static void rt_x86_cv_pe32_out(const uint8_t *n, uint32_t va) { rt_x86_pe32_out(n, va, 260u); }
static uint64_t rt_x86_cv_pe32w_in(uint32_t va, uint8_t *n) { return rt_x86_pe32_in(va, n, 556u, 568u); }
static void rt_x86_cv_pe32w_out(const uint8_t *n, uint32_t va) { rt_x86_pe32_out(n, va, 520u); }

/* fd_set: SOCKET is pointer-sized, so 4 + 64 * 4 bytes on x86 and 8 + 64 * 8 natively. */
#define RT_X86_CV_NSIZE_fdset 520
static uint64_t rt_x86_cv_fdset_in(uint32_t va, uint8_t *n) {
    if (!va) return 0;
    uint32_t count = rd32_x86(va);
    if (count > 64u) count = 64u;
    memset(n, 0, 520);
    memcpy(n, &count, 4);
    for (uint32_t i = 0; i < count; i++) { uint64_t s = rd32_x86(va + 4u + 4u * i); memcpy(n + 8 + 8 * i, &s, 8); }
    return (uint64_t)(uintptr_t)n;
}
static void rt_x86_cv_fdset_out(const uint8_t *n, uint32_t va) {
    uint32_t count; memcpy(&count, n, 4);
    if (count > 64u) count = 64u;
    wr32_x86(va, count);
    for (uint32_t i = 0; i < count; i++) { uint64_t s; memcpy(&s, n + 8 + 8 * i, 8); wr32_x86(va + 4u + 4u * i, (uint32_t)s); }
}

/* WSADATA: the x86 layout puts the two strings first (400 bytes), the native one after
   iMaxSockets, iMaxUdpDg and lpVendorInfo (408). */
#define RT_X86_CV_NSIZE_wsadata 408
static uint64_t rt_x86_cv_wsadata_in(uint32_t va, uint8_t *n) {
    if (!va) return 0;
    rt_x86_ptr(va, 400);
    memset(n, 0, 408);
    return (uint64_t)(uintptr_t)n;
}
static void rt_x86_cv_wsadata_out(const uint8_t *n, uint32_t va) {
    uint8_t *g = (uint8_t *)rt_x86_ptr(va, 400);
    memset(g, 0, 400);
    memcpy(g, n, 4);                /* wVersion, wHighVersion */
    memcpy(g + 4, n + 16, 257);     /* szDescription */
    memcpy(g + 261, n + 273, 129);  /* szSystemStatus */
    memcpy(g + 390, n + 4, 4);      /* iMaxSockets, iMaxUdpDg */
}

/* MEMORYSTATUS: SIZE_T fields, 32 bytes on x86. As on Windows, values above 4 GiB read as
   0xFFFFFFFF, and the virtual sizes describe the guest's 2 GiB address space. */
#define RT_X86_CV_NSIZE_memstatus 56
static uint64_t rt_x86_cv_memstatus_in(uint32_t va, uint8_t *n) {
    if (!va) return 0;
    rt_x86_ptr(va, 32);
    memset(n, 0, 56);
    uint32_t len = 56u; memcpy(n, &len, 4);
    return (uint64_t)(uintptr_t)n;
}
static void rt_x86_cv_memstatus_out(const uint8_t *n, uint32_t va) {
    uint32_t g[8];
    memcpy(&g[0], n, 4);
    g[0] = 32u;
    memcpy(&g[1], n + 4, 4);
    for (int i = 0; i < 4; i++) { uint64_t v; memcpy(&v, n + 8 + 8 * i, 8); g[2 + i] = v > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)v; }
    g[6] = 0x7FFE0000u;
    pthread_mutex_lock(&g_x86_pages_mu);
    g[7] = (uint32_t)g_x86_free_bytes;
    pthread_mutex_unlock(&g_x86_pages_mu);
    memcpy(rt_x86_ptr(va, 32), g, 32);
}

/* Absolute SECURITY_DESCRIPTOR: four pointers, 20 bytes on x86 and 40 natively. A self-relative
   one (SE_SELF_RELATIVE) holds offsets and is the same on both, so it passes unchanged. */
#define RT_X86_CV_NSIZE_sd 40
static uint64_t rt_x86_cv_sd_in(uint32_t va, uint8_t *n) {
    if (!va) return 0;
    uint16_t control = rd16_x86(va + 2u);
    if (control & 0x8000u) return rt_x86_addr(va);
    memset(n, 0, 40);
    memcpy(n, rt_x86_ptr(va, 20), 4);
    for (int i = 0; i < 4; i++) { uint64_t p = rt_x86_addr(rd32_x86(va + 4u + 4u * (uint32_t)i)); memcpy(n + 8 + 8 * i, &p, 8); }
    return (uint64_t)(uintptr_t)n;
}
static void rt_x86_cv_sd_out(const uint8_t *n, uint32_t va) {
    uint8_t *g = (uint8_t *)rt_x86_ptr(va, 20);
    memcpy(g, n, 4);
    for (int i = 0; i < 4; i++) { uint64_t p; memcpy(&p, n + 8 + 8 * i, 8); uint32_t gv = rt_x86_to_guest(p); memcpy(g + 4 + 4 * i, &gv, 4); }
}
/* InitializeSecurityDescriptor writes a fresh absolute descriptor and reads nothing. */
#define RT_X86_CV_NSIZE_sdinit 40
static uint64_t rt_x86_cv_sdinit_in(uint32_t va, uint8_t *n) {
    if (!va) return 0;
    rt_x86_ptr(va, 20);
    memset(n, 0, 40);
    return (uint64_t)(uintptr_t)n;
}
static void rt_x86_cv_sdinit_out(const uint8_t *n, uint32_t va) { rt_x86_cv_sd_out(n, va); }

/* NULL-terminated arrays of string pointers (argv and envp for _spawn and _exec), copied into
   a host array of host pointers that the caller frees with the host free. */
static uint64_t rt_x86_argv_in(uint32_t va, unsigned unit) {
    if (!va) return 0;
    size_t n = 0;
    while (rd32_x86(va + 4u * (uint32_t)n)) { if (++n > 65536u) rt_x86_oob(va, 4u * n); }
    uint64_t *host = (uint64_t *)(calloc)(n + 1, sizeof(uint64_t));
    if (!host) rt_trap("out of host memory for an argument vector");
    for (size_t i = 0; i < n; i++) host[i] = rt_x86_str(rd32_x86(va + 4u * (uint32_t)i), unit);
    return (uint64_t)(uintptr_t)host;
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
    uint32_t saved = g_x86_cb_esp;
    g_x86_cb_esp = esp;
    api_fn(&w);
    g_x86_cb_esp = saved;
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

/* ---- x86 guest threads: a stack and a TEB of their own in the arena ---- */
#define RT_X86_THREAD_STACK (4u * 1024u * 1024u)
bool rt_x86_thread_enter(RtX86Thread *t, uint32_t tid, uint32_t *esp_out) {
    t->stack = rt_x86_pages_alloc(RT_X86_THREAD_STACK, 0x10000u, 0x20000u);
    t->teb = rt_x86_pages_alloc(0x1000u, 0x1000u, 0x20000u);
    if (!t->stack || !t->teb) return false;
    g_x86_teb = t->teb;
    rt_x86_teb_fill(t->teb, t->stack, t->stack + RT_X86_THREAD_STACK, tid);
    *esp_out = t->stack + RT_X86_THREAD_STACK - 0x100u;
    return true;
}
void rt_x86_thread_leave(RtX86Thread *t) {
    g_x86_teb = RT_X86_MAIN_TEB_VA;
    if (t->stack) rt_x86_pages_free(t->stack, RT_X86_THREAD_STACK);
    if (t->teb) rt_x86_pages_free(t->teb, 0x1000u);
    t->stack = t->teb = 0;
}
"#;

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
    if let Some(body) = custom_adapter(sym) {
        writeln!(out, "void x86_{sym}(CpuState *c) {{\n{body}}}\n").unwrap();
        return;
    }
    if rosettost_ir::eh_x86_noop(sym) {
        // Unwinding helpers have nothing to do for x86 guests yet: return 0, and the call
        // site pops the arguments.
        writeln!(out, "void x86_{sym}(CpuState *c) {{ c->rax = 0; }}\n").unwrap();
        return;
    }
    if sym.starts_with(rosettost_ir::CRT_DATA_PREFIX) {
        // Data exports get an address in their IAT slot; reaching this means a call through it.
        writeln!(
            out,
            "void x86_{sym}(CpuState *c) {{ (void)c; rt_trap(\"a CRT data export was called as a function\"); }}\n"
        )
        .unwrap();
        return;
    }
    match rosettost_ir::x86_signature(sym) {
        // Written by hand in the GUI glue (gui/x86.c).
        Some(sig) if sig.glue => {}
        Some(sig) => emit_from_signature(out, sym, &sig),
        None => writeln!(
            out,
            "void x86_{sym}(CpuState *c) {{ (void)c; rt_trap(\"missing x86 adapter for {sym}\"); }}\n"
        )
        .unwrap(),
    }
}

/// Generates an adapter from its signature (see `rosettost_ir::x86_abi`).
fn emit_from_signature(out: &mut String, sym: &str, sig: &X86Sig) {
    let n = sig.args.len();
    // Byte offset of each argument on the guest stack.
    let mut offs = Vec::with_capacity(n);
    let mut off = 0u32;
    for a in &sig.args {
        offs.push(off);
        off += a.slot_bytes();
    }
    let fixed = sig.args.iter().filter(|a| **a != X86Arg::Varargs).count();
    writeln!(out, "void x86_{sym}(CpuState *c) {{").unwrap();
    writeln!(out, "    uint32_t esp = (uint32_t)c->rsp;").unwrap();
    // a[k] is argument k's first 4-byte slot (the size expressions read it), hi[k] the second.
    writeln!(
        out,
        "    uint32_t a[{}] = {{0}}, hi[{}] = {{0}};",
        n.max(1),
        n.max(1)
    )
    .unwrap();
    writeln!(out, "    (void)a; (void)hi;").unwrap();
    for (k, arg) in sig.args.iter().enumerate() {
        if *arg == X86Arg::Varargs {
            continue;
        }
        writeln!(out, "    a[{k}] = rd32_x86(esp + {}u);", offs[k]).unwrap();
        if arg.slot_bytes() == 8 {
            writeln!(out, "    hi[{k}] = rd32_x86(esp + {}u);", offs[k] + 4).unwrap();
        }
    }
    writeln!(out, "    CpuState w; memset(&w, 0, sizeof(w));").unwrap();
    writeln!(out, "    uint64_t v[16] = {{0}};").unwrap();
    let mut post: Vec<String> = Vec::new();
    for (k, arg) in sig.args.iter().enumerate() {
        let e = match arg {
            X86Arg::U32 | X86Arg::Callback | X86Arg::VaList => format!("(uint64_t)a[{k}]"),
            X86Arg::I32 | X86Arg::Handle => format!("(uint64_t)(int64_t)(int32_t)a[{k}]"),
            X86Arg::PtrHandle => format!("rt_x86_hp_in(a[{k}])"),
            X86Arg::U64 => format!("(uint64_t)a[{k}] | ((uint64_t)hi[{k}] << 32)"),
            X86Arg::F64 => {
                let bits = format!("((uint64_t)a[{k}] | ((uint64_t)hi[{k}] << 32))");
                if k < 4 {
                    writeln!(
                        out,
                        "    {{ uint64_t _b = {bits}; memcpy(w.xmm[{k}], &_b, 8); }}"
                    )
                    .unwrap();
                }
                bits
            }
            X86Arg::F32 => {
                if k < 4 {
                    writeln!(out, "    memcpy(w.xmm[{k}], &a[{k}], 4);").unwrap();
                }
                format!("(uint64_t)a[{k}]")
            }
            X86Arg::Addr => format!("rt_x86_addr(a[{k}])"),
            X86Arg::Fixed(sz) => format!("rt_x86_buf(a[{k}], {sz}u)"),
            X86Arg::SizedBy(i, u) => format!("rt_x86_buf(a[{k}], (uint64_t)a[{i}] * {u}u)"),
            X86Arg::SizedByRef(i, u) => {
                format!("rt_x86_buf(a[{k}], a[{i}] ? (uint64_t)rd32_x86(a[{i}]) * {u}u : 0u)")
            }
            X86Arg::SizedExpr(expr) => format!("rt_x86_buf(a[{k}], (uint64_t)({expr}))"),
            X86Arg::Str(u) => format!("rt_x86_str(a[{k}], {u}u)"),
            X86Arg::StrLen(u, i) => format!("rt_x86_strn(a[{k}], {u}u, (int32_t)a[{i}])"),
            X86Arg::StrOrAtom(u) => format!("rt_x86_str_or_atom(a[{k}], {u}u)"),
            X86Arg::Module => format!("rt_x86_hmod_in(a[{k}])"),
            X86Arg::OutHandle | X86Arg::OutSize | X86Arg::OutPtr | X86Arg::OutOnlyPtr => {
                let init = match arg {
                    X86Arg::OutHandle => format!("(uint64_t)(int64_t)(int32_t)rd32_x86(a[{k}])"),
                    X86Arg::OutSize => format!("(uint64_t)rd32_x86(a[{k}])"),
                    // An in-out slot may hold garbage the lowering never reads (strtok_s's context
                    // on the first call): anything that isn't a guest address passes as NULL.
                    X86Arg::OutPtr => format!("rt_x86_host_or_null(rd32_x86(a[{k}]))"),
                    _ => format!("((void)rt_x86_ptr(a[{k}], 4), 0)"),
                };
                writeln!(out, "    uint64_t t{k} = a[{k}] ? {init} : 0;").unwrap();
                let back = if matches!(arg, X86Arg::OutPtr | X86Arg::OutOnlyPtr) {
                    format!("rt_x86_ptr_out(t{k})")
                } else {
                    format!("rt_x86_to_guest(t{k})")
                };
                post.push(format!("    if (a[{k}]) wr32_x86(a[{k}], {back});"));
                format!("a[{k}] ? (uint64_t)(uintptr_t)&t{k} : 0")
            }
            X86Arg::HandleArray(i) => {
                writeln!(
                    out,
                    "    uint64_t t{k}[64]; uint32_t n{k} = a[{i}] < 64u ? a[{i}] : 64u;"
                )
                .unwrap();
                writeln!(
                    out,
                    "    for (uint32_t _j = 0; a[{k}] && _j < n{k}; _j++) t{k}[_j] = (uint64_t)(int64_t)(int32_t)rd32_x86(a[{k}] + 4u * _j);"
                )
                .unwrap();
                // More than MAXIMUM_WAIT_OBJECTS: the lowering rejects the count itself.
                format!("a[{k}] ? (uint64_t)(uintptr_t)t{k} : 0")
            }
            X86Arg::Argv(u) => {
                writeln!(out, "    uint64_t t{k} = rt_x86_argv_in(a[{k}], {u}u);").unwrap();
                post.push(format!("    (free)((void *)(uintptr_t)t{k});"));
                format!("t{k}")
            }
            X86Arg::SecAttrs => {
                writeln!(out, "    uint8_t t{k}[24];").unwrap();
                format!("rt_x86_sa_in(a[{k}], t{k})")
            }
            X86Arg::Overlapped => {
                writeln!(out, "    uint8_t t{k}[32];").unwrap();
                post.push(format!("    rt_x86_overlapped_out(a[{k}], t{k});"));
                format!("rt_x86_overlapped_in(a[{k}], t{k})")
            }
            X86Arg::Struct(name) => {
                writeln!(
                    out,
                    "    uint8_t t{k}[RT_X86_CV_NSIZE_{name}]; uint64_t n{k} = rt_x86_cv_{name}_in(a[{k}], t{k});"
                )
                .unwrap();
                post.push(format!(
                    "    if (a[{k}] && n{k} == (uint64_t)(uintptr_t)t{k}) rt_x86_cv_{name}_out(t{k}, a[{k}]);"
                ));
                format!("n{k}")
            }
            // The message thunk converts both parameters when it meets lParam.
            X86Arg::MsgWParam => continue,
            X86Arg::MsgLParam => {
                writeln!(
                    out,
                    "    RtX86Msg m{k}; rt_x86_msg_in(&m{k}, a[{}], a[{}], a[{}], a[{k}]);",
                    k - 3,
                    k - 2,
                    k - 1
                )
                .unwrap();
                writeln!(out, "    v[{}] = m{k}.n[0];", k - 1).unwrap();
                post.push(format!("    rt_x86_msg_in_done(&m{k});"));
                format!("m{k}.n[1]")
            }
            X86Arg::Varargs => {
                // Lowerings with optional arguments (_open's mode) read them by position, so
                // the slots after the fixed arguments fill the next native positions too.
                let base = sig.arg_bytes();
                writeln!(out, "    g_x86_va = esp + {base}u;").unwrap();
                for (j, pos) in (fixed..16).enumerate() {
                    writeln!(
                        out,
                        "    v[{pos}] = rd32_x86(esp + {}u);",
                        base + 4 * j as u32
                    )
                    .unwrap();
                }
                continue;
            }
        };
        writeln!(out, "    v[{k}] = {e};").unwrap();
    }
    writeln!(
        out,
        "    w.rcx = v[0]; w.rdx = v[1]; w.r8 = v[2]; w.r9 = v[3]; w.rsp = (uint64_t)(uintptr_t)v;"
    )
    .unwrap();
    writeln!(
        out,
        "    uint32_t _saved_esp = g_x86_cb_esp; g_x86_cb_esp = esp;"
    )
    .unwrap();
    writeln!(out, "    {sym}(&w);").unwrap();
    writeln!(out, "    g_x86_cb_esp = _saved_esp;").unwrap();
    for p in post {
        writeln!(out, "{p}").unwrap();
    }
    let ret = match &sig.ret {
        X86Ret::Void | X86Ret::U32 | X86Ret::I32 | X86Ret::Handle => {
            "c->rax = (uint32_t)w.rax;".to_string()
        }
        X86Ret::PtrHandle | X86Ret::Ptr | X86Ret::Module => {
            "c->rax = rt_x86_ptr_out(w.rax);".to_string()
        }
        X86Ret::U64 => "c->rax = (uint32_t)w.rax; c->rdx = (uint32_t)(w.rax >> 32);".to_string(),
        X86Ret::F64 => {
            "{ double _d; memcpy(&_d, w.xmm[0], 8); rt_x87_push(rt_x87l_from_f64(_d)); }"
                .to_string()
        }
        X86Ret::F32 => {
            "{ float _f; memcpy(&_f, w.xmm[0], 4); rt_x87_push(rt_x87l_from_f32(_f)); }".to_string()
        }
        X86Ret::StaticStr(u) => format!(
            "static _Thread_local uint32_t _buf, _cap; c->rax = rt_x86_static_str(&_buf, &_cap, w.rax, {u}u);"
        ),
        X86Ret::StaticBuf(n) => format!(
            "static _Thread_local uint32_t _buf, _cap; c->rax = rt_x86_static_buf(&_buf, &_cap, w.rax, {n}u);"
        ),
    };
    writeln!(out, "    {ret}").unwrap();
    writeln!(
        out,
        "    c->rsp = (uint32_t)(esp + {}u);\n}}\n",
        sig.pop_bytes()
    )
    .unwrap();
}

/// Hand-written adapters (`rosettost_ir::X86_CUSTOM_ADAPTERS`): the body of
/// `void x86_<sym>(CpuState *c)`.
fn custom_adapter(sym: &str) -> Option<String> {
    let body: String = match sym {
        "rt_api_virtual_alloc" => "    uint32_t esp = (uint32_t)c->rsp;\n    uint32_t addr = rd32_x86(esp), sz = rd32_x86(esp + 4u), type = rd32_x86(esp + 8u);\n    c->rsp = (uint32_t)(esp + 16u);\n    c->rax = rt_x86_virtual_alloc(addr, sz, type);\n".into(),
        "rt_api_virtual_free" => "    uint32_t esp = (uint32_t)c->rsp;\n    uint32_t addr = rd32_x86(esp), sz = rd32_x86(esp + 4u), type = rd32_x86(esp + 8u);\n    c->rsp = (uint32_t)(esp + 12u);\n    c->rax = rt_x86_virtual_free(addr, sz, type);\n".into(),
        // shortcut: x86 guest memory is one read-write arena, so the call checks its arguments
        // and reports PAGE_READWRITE without changing anything; track per-page protection here
        // if a 32-bit app depends on a read-only page faulting.
        "rt_api_virtual_protect" => "    uint32_t esp = (uint32_t)c->rsp;\n    uint32_t va = rd32_x86(esp), sz = rd32_x86(esp + 4u), old_va = rd32_x86(esp + 12u);\n    c->rsp = (uint32_t)(esp + 16u);\n    if (va < RT_X86_NULL_GUARD || va >= RT_X86_ARENA_SIZE || sz > RT_X86_ARENA_SIZE - va) { g_last_error = 487; c->rax = 0; return; }\n    if (!old_va) { g_last_error = 998; c->rax = 0; return; }\n    wr32_x86(old_va, 0x04u); c->rax = 1;\n".into(),
        "rt_api_virtual_query" => "    uint32_t esp = (uint32_t)c->rsp;\n    uint32_t va = rd32_x86(esp), out_va = rd32_x86(esp + 4u), len = rd32_x86(esp + 8u);\n    c->rsp = (uint32_t)(esp + 12u);\n    c->rax = rt_x86_virtual_query(va, out_va, len);\n".into(),
        // The guest's 20-byte OVERLAPPED holds Internal at +0 and InternalHigh at +4. A pending
        // operation (an overlapped ConnectNamedPipe) completes into it, so a wait polls it.
        "rt_api_get_overlapped_result" => "    uint32_t esp = (uint32_t)c->rsp;\n    uint32_t h = rd32_x86(esp), ov_va = rd32_x86(esp + 4u), n_va = rd32_x86(esp + 8u), wait = rd32_x86(esp + 12u);\n    c->rsp = (uint32_t)(esp + 16u);\n    (void)h;\n    if (!ov_va) { g_last_error = 87; c->rax = 0; return; }\n    uint32_t *st_p = (uint32_t *)rt_x86_ptr(ov_va, 8);\n    for (;;) {\n        uint32_t st = __atomic_load_n(st_p, __ATOMIC_ACQUIRE);\n        if (st != 0x103u) {\n            if (n_va) wr32_x86(n_va, rd32_x86(ov_va + 4u));\n            if (st == 0) { c->rax = 1; return; }\n            g_last_error = rt_ntstatus_to_win32(st); c->rax = 0; return;\n        }\n        if (!wait) { g_last_error = 996; c->rax = 0; return; }\n        rt_win_sleep(1);\n    }\n".into(),
        // shortcut: x86 guests can't dispatch exceptions yet (their fs:[0] handler chains are
        // not modelled), so RaiseException ends the process the way an unhandled exception
        // does, naming the code; dispatch to the guest's handlers once x86 SEH is supported.
        "rt_api_eh_raise_exception" => "    uint32_t esp = (uint32_t)c->rsp;\n    fprintf(stderr, \"[rosettost trap] x86 guest raised exception 0x%08x (flags 0x%x); x86 exception dispatch is not supported yet\\n\", rd32_x86(esp), rd32_x86(esp + 4u));\n    _exit(125);\n".into(),
        "rt_api_get_command_line_a" => "    c->rax = g_x86_cmdline_a_va;\n".into(),
        "rt_api_get_command_line_w" => "    c->rax = g_x86_cmdline_w_va;\n".into(),
        // Win32 x86 SYSTEM_INFO is 36 bytes (not 48 bytes as on Win64).
        "rt_api_get_system_info" | "rt_api_get_native_system_info" => "    uint32_t esp = (uint32_t)c->rsp; uint32_t dst_va = rd32_x86(esp); c->rsp = (uint32_t)(esp + 4u);\n    if (!dst_va) return;\n    uint8_t *dst = (uint8_t*)rt_x86_ptr(dst_va, 36); memset(dst, 0, 36);\n    uint32_t page = 4096u; uint32_t cpus = (uint32_t)sysconf(_SC_NPROCESSORS_ONLN); if (!cpus) cpus = 1;\n    uint32_t min_a = 0x10000u, max_a = 0x7FFEFFFFu, gran = 0x10000u, proc_ty = 586u, mask = cpus >= 32u ? 0xFFFFFFFFu : ((1u << cpus) - 1u);\n    uint16_t level = 6, rev = 0x3A09;\n    memcpy(dst + 4, &page, 4); memcpy(dst + 8, &min_a, 4); memcpy(dst + 12, &max_a, 4); memcpy(dst + 16, &mask, 4);\n    memcpy(dst + 20, &cpus, 4); memcpy(dst + 24, &proc_ty, 4); memcpy(dst + 28, &gran, 4); memcpy(dst + 32, &level, 2); memcpy(dst + 34, &rev, 2);\n".into(),
        // Win32 x86 STARTUPINFO is 68 bytes (not 104 bytes as on Win64).
        "rt_api_get_startup_info_a" | "rt_api_get_startup_info_w" => "    uint32_t esp = (uint32_t)c->rsp; uint32_t dst_va = rd32_x86(esp); c->rsp = (uint32_t)(esp + 4u);\n    if (!dst_va) return;\n    uint8_t *dst = (uint8_t*)rt_x86_ptr(dst_va, 68); memset(dst, 0, 68);\n    uint32_t cb = 68u; memcpy(dst, &cb, 4);\n".into(),
        "rt_api_reg_create_key_ex_a" | "rt_api_reg_create_key_ex_w" => {
            let w = sym.ends_with("_w");
            let (helper, ty, unit) = if w {
                ("rt_win_reg_create_key_w", "const uint16_t*", 2)
            } else {
                ("rt_win_reg_create_key_a", "const char*", 1)
            };
            format!("    uint32_t esp = (uint32_t)c->rsp;\n    uint64_t hk = (uint64_t)rd32_x86(esp + 0u);\n    uint32_t sub_va = rd32_x86(esp + 4u), sam = rd32_x86(esp + 20u), out_va = rd32_x86(esp + 28u), disp_va = rd32_x86(esp + 32u);\n    uint64_t res_hk = 0; uint32_t disp = 0;\n    uint64_t st = {helper}(hk, ({ty})(uintptr_t)rt_x86_str(sub_va, {unit}u), sam, &res_hk, disp_va ? &disp : NULL);\n    if (st == 0 && out_va) wr32_x86(out_va, (uint32_t)res_hk);\n    if (st == 0 && disp_va) wr32_x86(disp_va, disp);\n    c->rsp = (uint32_t)(esp + 36u); c->rax = (uint32_t)st;\n")
        }
        "rt_api_reg_open_key_ex_a" | "rt_api_reg_open_key_ex_w" => {
            let w = sym.ends_with("_w");
            let (helper, ty, unit) = if w {
                ("rt_win_reg_open_key_w", "const uint16_t*", 2)
            } else {
                ("rt_win_reg_open_key_a", "const char*", 1)
            };
            format!("    uint32_t esp = (uint32_t)c->rsp;\n    uint64_t hk = (uint64_t)rd32_x86(esp + 0u);\n    uint32_t sub_va = rd32_x86(esp + 4u), sam = rd32_x86(esp + 12u), out_va = rd32_x86(esp + 16u);\n    uint64_t res_hk = 0;\n    uint64_t st = {helper}(hk, ({ty})(uintptr_t)rt_x86_str(sub_va, {unit}u), sam, &res_hk);\n    if (st == 0 && out_va) wr32_x86(out_va, (uint32_t)res_hk);\n    c->rsp = (uint32_t)(esp + 20u); c->rax = (uint32_t)st;\n")
        }
        _ => return x86_crt_custom::custom_adapter(sym),
    };
    Some(body)
}
