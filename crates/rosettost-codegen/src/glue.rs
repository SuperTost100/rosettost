pub const CPU_AND_HELPERS_H: &str = r#"
/* Bytes in a guest pointer-sized slot (SRWLOCK, CONDITION_VARIABLE). */
#ifdef RT_ARCH_X86
#define RT_PTR_SLOT 4
#else
#define RT_PTR_SLOT 8
#endif
typedef struct CpuState {
    uint64_t rax, rcx, rdx, rbx, rsp, rbp, rsi, rdi;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint8_t cf, zf, sf, of, pf, df;
    uint8_t xmm[16][16];
    uint64_t x[31];
    uint64_t sp;
    uint8_t ymmh[16][16]; /* bits 255:128 of ymm0-ymm15 (x64 AVX) */
#ifdef RT_RESUMABLE
    /* A lifted function entered at its start with the native stack below this returns its own
       address instead, which unwinds the C frames to the nearest native caller (rt_run_guest). */
    uintptr_t host_floor;
#endif
} CpuState;

/* KUSER_SHARED_DATA (kuser_glue.rs). Windows maps it at 0x7FFE0000, which on macOS is inside the
   main binary's __PAGEZERO, so guest registers keep the Windows address and a load inside the
   page reads the runtime's copy through rt_kuser_read instead. 32-bit guests have their own
   address space and no page there.
   shortcut: only these integer loads see the page; a vector, x87 or atomic load of it faults.
   Route those through rt_kuser_read too if an app needs it. */
#define RT_KUSER_VA 0x7FFE0000ULL
__attribute__((cold)) uint64_t rt_kuser_read(uint64_t a, uint32_t size);
#ifdef RT_ARCH_X86
#define RT_KUSER_HIT(a) 0
#else
#define RT_KUSER_HIT(a) __builtin_expect((a) - RT_KUSER_VA < 0x1000ULL, 0)
#endif
uint64_t rt_processor_feature(uint32_t pf);
uint64_t rt_tick_count_ms(void);

/* rdN_raw: a load the lifter knows is outside the page (the stack, the module's own image). */
static inline uint8_t rd8_raw(uint64_t a) { uint8_t v; memcpy(&v, (const void*)(uintptr_t)a, 1); return v; }
static inline uint16_t rd16_raw(uint64_t a) { uint16_t v; memcpy(&v, (const void*)(uintptr_t)a, 2); return v; }
static inline uint32_t rd32_raw(uint64_t a) { uint32_t v; memcpy(&v, (const void*)(uintptr_t)a, 4); return v; }
static inline uint64_t rd64_raw(uint64_t a) { uint64_t v; memcpy(&v, (const void*)(uintptr_t)a, 8); return v; }
static inline uint8_t rd8(uint64_t a) { return RT_KUSER_HIT(a) ? (uint8_t)rt_kuser_read(a, 1) : rd8_raw(a); }
static inline uint16_t rd16(uint64_t a) { return RT_KUSER_HIT(a) ? (uint16_t)rt_kuser_read(a, 2) : rd16_raw(a); }
static inline uint32_t rd32(uint64_t a) { return RT_KUSER_HIT(a) ? (uint32_t)rt_kuser_read(a, 4) : rd32_raw(a); }
static inline uint64_t rd64(uint64_t a) { return RT_KUSER_HIT(a) ? rt_kuser_read(a, 8) : rd64_raw(a); }
static inline void wr8(uint64_t a, uint8_t v) { memcpy((void*)(uintptr_t)a, &v, 1); }
static inline void wr16(uint64_t a, uint16_t v) { memcpy((void*)(uintptr_t)a, &v, 2); }
static inline void wr32(uint64_t a, uint32_t v) { memcpy((void*)(uintptr_t)a, &v, 4); }
static inline void wr64(uint64_t a, uint64_t v) { memcpy((void*)(uintptr_t)a, &v, 8); }

static inline double rt_xmm_f64(const uint8_t reg[16]) { double d; memcpy(&d, reg, 8); return d; }
static inline double rt_rd_f64(uint64_t a) { double d; memcpy(&d, (const void*)(uintptr_t)a, 8); return d; }
static inline float rt_xmm_f32(const uint8_t reg[16]) { float f; memcpy(&f, reg, 4); return f; }
static inline float rt_rd_f32(uint64_t a) { float f; memcpy(&f, (const void*)(uintptr_t)a, 4); return f; }

static inline uint8_t rt_parity(uint8_t b) { return (uint8_t)((__builtin_popcount((unsigned)b) & 1) == 0); }

#define DEFINE_ARITH(BITS, UTYPE, STYPE) \
static inline uint64_t rt_add##BITS(CpuState *c, uint64_t a_in, uint64_t b_in) { \
    UTYPE a = (UTYPE)a_in, b = (UTYPE)b_in; \
    UTYPE r = (UTYPE)(a + b); \
    c->cf = (r < a); c->zf = (r == 0); c->sf = ((STYPE)r < 0); \
    c->of = (((~(a ^ b) & (a ^ r)) >> (BITS - 1)) & 1); \
    c->pf = rt_parity((uint8_t)r); \
    return (uint64_t)r; \
} \
static inline uint64_t rt_adc##BITS(CpuState *c, uint64_t a_in, uint64_t b_in) { \
    UTYPE a = (UTYPE)a_in, b = (UTYPE)b_in, carry = (UTYPE)c->cf; \
    UTYPE r = (UTYPE)(a + b + carry); \
    c->cf = carry ? (r <= a) : (r < a); c->zf = (r == 0); c->sf = ((STYPE)r < 0); \
    c->of = (((~(a ^ b) & (a ^ r)) >> (BITS - 1)) & 1); \
    c->pf = rt_parity((uint8_t)r); \
    return (uint64_t)r; \
} \
static inline uint64_t rt_sub##BITS(CpuState *c, uint64_t a_in, uint64_t b_in) { \
    UTYPE a = (UTYPE)a_in, b = (UTYPE)b_in; \
    UTYPE r = (UTYPE)(a - b); \
    c->cf = (a < b); c->zf = (r == 0); c->sf = ((STYPE)r < 0); \
    c->of = ((((a ^ b) & (a ^ r)) >> (BITS - 1)) & 1); \
    c->pf = rt_parity((uint8_t)r); \
    return (uint64_t)r; \
} \
static inline uint64_t rt_sbb##BITS(CpuState *c, uint64_t a_in, uint64_t b_in) { \
    UTYPE a = (UTYPE)a_in, b = (UTYPE)b_in, borrow = (UTYPE)c->cf; \
    UTYPE r = (UTYPE)(a - b - borrow); \
    c->cf = borrow ? (a <= b) : (a < b); c->zf = (r == 0); c->sf = ((STYPE)r < 0); \
    c->of = ((((a ^ b) & (a ^ r)) >> (BITS - 1)) & 1); \
    c->pf = rt_parity((uint8_t)r); \
    return (uint64_t)r; \
} \
static inline uint64_t rt_logic##BITS(CpuState *c, uint64_t r_in) { \
    UTYPE r = (UTYPE)r_in; \
    c->cf = 0; c->of = 0; c->zf = (r == 0); c->sf = ((STYPE)r < 0); \
    c->pf = rt_parity((uint8_t)r); \
    return (uint64_t)r; \
} \
static inline uint64_t rt_shl##BITS(CpuState *c, uint64_t a_in, uint64_t cnt_in) { \
    UTYPE a = (UTYPE)a_in; \
    unsigned cnt = (unsigned)(cnt_in & (BITS == 64 ? 63u : 31u)); \
    if (cnt == 0) return (uint64_t)a; \
    UTYPE r = (cnt >= BITS) ? 0 : (UTYPE)(a << cnt); \
    c->cf = (cnt <= BITS) ? (uint8_t)((a >> (BITS - cnt)) & 1u) : 0; \
    c->zf = (r == 0); c->sf = ((STYPE)r < 0); c->pf = rt_parity((uint8_t)r); \
    if (cnt == 1) c->of = (uint8_t)((((r >> (BITS - 1)) & 1u) ^ c->cf) != 0); \
    return (uint64_t)r; \
} \
static inline uint64_t rt_shr##BITS(CpuState *c, uint64_t a_in, uint64_t cnt_in) { \
    UTYPE a = (UTYPE)a_in; \
    unsigned cnt = (unsigned)(cnt_in & (BITS == 64 ? 63u : 31u)); \
    if (cnt == 0) return (uint64_t)a; \
    UTYPE r = (cnt >= BITS) ? 0 : (UTYPE)(a >> cnt); \
    c->cf = (cnt <= BITS) ? (uint8_t)((a >> (cnt - 1)) & 1u) : 0; \
    c->zf = (r == 0); c->sf = ((STYPE)r < 0); c->pf = rt_parity((uint8_t)r); \
    if (cnt == 1) c->of = (uint8_t)((a >> (BITS - 1)) & 1u); \
    return (uint64_t)r; \
} \
static inline uint64_t rt_sar##BITS(CpuState *c, uint64_t a_in, uint64_t cnt_in) { \
    STYPE a = (STYPE)(UTYPE)a_in; \
    unsigned cnt = (unsigned)(cnt_in & (BITS == 64 ? 63u : 31u)); \
    if (cnt == 0) return (uint64_t)(UTYPE)a; \
    STYPE r = (cnt >= BITS) ? (a < 0 ? (STYPE)-1 : 0) : (STYPE)(a >> cnt); \
    c->cf = (cnt <= BITS) ? (uint8_t)(((UTYPE)a >> (cnt - 1)) & 1u) : (a < 0); \
    c->zf = (r == 0); c->sf = (r < 0); c->pf = rt_parity((uint8_t)r); \
    if (cnt == 1) c->of = 0; \
    return (uint64_t)(UTYPE)r; \
} \
static inline uint64_t rt_rol##BITS(CpuState *c, uint64_t a_in, uint64_t cnt_in) { \
    UTYPE a = (UTYPE)a_in; \
    unsigned cnt = (unsigned)(cnt_in & (BITS - 1)); \
    if (cnt == 0) return (uint64_t)a; \
    UTYPE r = (UTYPE)((a << cnt) | (a >> (BITS - cnt))); \
    c->cf = (uint8_t)(r & 1u); \
    return (uint64_t)r; \
} \
static inline uint64_t rt_ror##BITS(CpuState *c, uint64_t a_in, uint64_t cnt_in) { \
    UTYPE a = (UTYPE)a_in; \
    unsigned cnt = (unsigned)(cnt_in & (BITS - 1)); \
    if (cnt == 0) return (uint64_t)a; \
    UTYPE r = (UTYPE)((a >> cnt) | (a << (BITS - cnt))); \
    c->cf = (uint8_t)((r >> (BITS - 1)) & 1u); \
    return (uint64_t)r; \
}

DEFINE_ARITH(8, uint8_t, int8_t)
DEFINE_ARITH(16, uint16_t, int16_t)
DEFINE_ARITH(32, uint32_t, int32_t)
DEFINE_ARITH(64, uint64_t, int64_t)

static inline uint64_t rt_shld32(CpuState *c, uint64_t d_in, uint64_t s_in, uint64_t cnt_in) {
    unsigned cnt = (unsigned)(cnt_in & 31u);
    uint32_t d = (uint32_t)d_in, s = (uint32_t)s_in;
    if (cnt == 0) return d;
    uint32_t r = (d << cnt) | (s >> (32 - cnt));
    c->cf = (uint8_t)((d >> (32 - cnt)) & 1u);
    c->zf = (r == 0); c->sf = ((int32_t)r < 0); c->pf = rt_parity((uint8_t)r);
    return r;
}
static inline uint64_t rt_shrd32(CpuState *c, uint64_t d_in, uint64_t s_in, uint64_t cnt_in) {
    unsigned cnt = (unsigned)(cnt_in & 31u);
    uint32_t d = (uint32_t)d_in, s = (uint32_t)s_in;
    if (cnt == 0) return d;
    uint32_t r = (d >> cnt) | (s << (32 - cnt));
    c->cf = (uint8_t)((d >> (cnt - 1)) & 1u);
    c->zf = (r == 0); c->sf = ((int32_t)r < 0); c->pf = rt_parity((uint8_t)r);
    return r;
}
static inline uint64_t rt_shld64(CpuState *c, uint64_t d, uint64_t s, uint64_t cnt_in) {
    unsigned cnt = (unsigned)(cnt_in & 63u);
    if (cnt == 0) return d;
    uint64_t r = (d << cnt) | (s >> (64 - cnt));
    c->cf = (uint8_t)((d >> (64 - cnt)) & 1u);
    c->zf = (r == 0); c->sf = ((int64_t)r < 0); c->pf = rt_parity((uint8_t)r);
    return r;
}
static inline uint64_t rt_shrd64(CpuState *c, uint64_t d, uint64_t s, uint64_t cnt_in) {
    unsigned cnt = (unsigned)(cnt_in & 63u);
    if (cnt == 0) return d;
    uint64_t r = (d >> cnt) | (s << (64 - cnt));
    c->cf = (uint8_t)((d >> (cnt - 1)) & 1u);
    c->zf = (r == 0); c->sf = ((int64_t)r < 0); c->pf = rt_parity((uint8_t)r);
    return r;
}
static inline uint64_t rt_shld16(CpuState *c, uint64_t d_in, uint64_t s_in, uint64_t cnt_in) {
    unsigned cnt = (unsigned)(cnt_in & 31u);
    uint16_t d = (uint16_t)d_in, s = (uint16_t)s_in;
    if (cnt == 0) return d;
    if (cnt > 16) return d;
    uint16_t r = (cnt == 16) ? s : (uint16_t)((d << cnt) | (s >> (16 - cnt)));
    c->cf = (uint8_t)((d >> (16 - cnt)) & 1u);
    c->zf = (r == 0); c->sf = ((int16_t)r < 0); c->pf = rt_parity((uint8_t)r);
    return r;
}
static inline uint64_t rt_shrd16(CpuState *c, uint64_t d_in, uint64_t s_in, uint64_t cnt_in) {
    unsigned cnt = (unsigned)(cnt_in & 31u);
    uint16_t d = (uint16_t)d_in, s = (uint16_t)s_in;
    if (cnt == 0) return d;
    if (cnt > 16) return d;
    uint16_t r = (cnt == 16) ? s : (uint16_t)((d >> cnt) | (s << (16 - cnt)));
    c->cf = (uint8_t)((d >> (cnt - 1)) & 1u);
    c->zf = (r == 0); c->sf = ((int16_t)r < 0); c->pf = rt_parity((uint8_t)r);
    return r;
}

static inline void rt_ucomisd(CpuState *c, double a, double b) {
    if (a != a || b != b) { c->zf = 1; c->pf = 1; c->cf = 1; }
    else if (a > b) { c->zf = 0; c->pf = 0; c->cf = 0; }
    else if (a < b) { c->zf = 0; c->pf = 0; c->cf = 1; }
    else { c->zf = 1; c->pf = 0; c->cf = 0; }
    c->of = 0; c->sf = 0;
}

static inline uint32_t rt_xmm_pmovmskb(const uint8_t v[16]) {
    uint32_t m = 0;
    for (int i = 0; i < 16; i++) if (v[i] & 0x80u) m |= (1u << i);
    return m;
}
static inline void rt_xmm_pcmpeqw(uint8_t dst[16], const uint8_t src[16]) {
    uint16_t a[8], b[8]; memcpy(a, dst, 16); memcpy(b, src, 16);
    for (int i = 0; i < 8; i++) a[i] = (a[i] == b[i]) ? 0xFFFFu : 0u;
    memcpy(dst, a, 16);
}
static inline void rt_xmm_pcmpeqd(uint8_t dst[16], const uint8_t src[16]) {
    uint32_t a[4], b[4]; memcpy(a, dst, 16); memcpy(b, src, 16);
    for (int i = 0; i < 4; i++) a[i] = (a[i] == b[i]) ? 0xFFFFFFFFu : 0u;
    memcpy(dst, a, 16);
}
static inline void rt_xmm_pshufd(uint8_t dst[16], const uint8_t src[16], uint8_t imm) {
    uint32_t s[4], r[4]; memcpy(s, src, 16);
    for (int i = 0; i < 4; i++) r[i] = s[(imm >> (2 * i)) & 3];
    memcpy(dst, r, 16);
}
static inline void rt_xmm_pshuflw(uint8_t dst[16], const uint8_t src[16], uint8_t imm) {
    uint16_t s[8], r[8]; memcpy(s, src, 16); memcpy(r, src, 16);
    for (int i = 0; i < 4; i++) r[i] = s[(imm >> (2 * i)) & 3];
    memcpy(dst, r, 16);
}
static inline void rt_xmm_pshufhw(uint8_t dst[16], const uint8_t src[16], uint8_t imm) {
    uint16_t s[8], r[8]; memcpy(s, src, 16); memcpy(r, src, 16);
    for (int i = 0; i < 4; i++) r[4 + i] = s[4 + ((imm >> (2 * i)) & 3)];
    memcpy(dst, r, 16);
}
static inline void rt_xmm_packuswb(uint8_t dst[16], const uint8_t src[16]) {
    int16_t a[8], b[8]; memcpy(a, dst, 16); memcpy(b, src, 16);
    for (int i = 0; i < 8; i++) dst[i] = (a[i] < 0) ? 0 : (a[i] > 255 ? 255 : (uint8_t)a[i]);
    for (int i = 0; i < 8; i++) dst[8 + i] = (b[i] < 0) ? 0 : (b[i] > 255 ? 255 : (uint8_t)b[i]);
}

/* --- ARM64 helper operations --- */
static inline uint64_t rt_arm64_adds32(CpuState *c, uint64_t a_in, uint64_t b_in) {
    uint32_t a = (uint32_t)a_in, b = (uint32_t)b_in, r = a + b;
    c->cf = (r < a); c->zf = (r == 0); c->sf = ((int32_t)r < 0);
    c->of = (((~(a ^ b) & (a ^ r)) >> 31) & 1u);
    return (uint64_t)r;
}
static inline uint64_t rt_arm64_adds64(CpuState *c, uint64_t a, uint64_t b) {
    uint64_t r = a + b;
    c->cf = (r < a); c->zf = (r == 0); c->sf = ((int64_t)r < 0);
    c->of = (((~(a ^ b) & (a ^ r)) >> 63) & 1u);
    return r;
}
static inline uint64_t rt_arm64_subs32(CpuState *c, uint64_t a_in, uint64_t b_in) {
    uint32_t a = (uint32_t)a_in, b = (uint32_t)b_in, r = a - b;
    c->cf = (a >= b); c->zf = (r == 0); c->sf = ((int32_t)r < 0);
    c->of = ((((a ^ b) & (a ^ r)) >> 31) & 1u);
    return (uint64_t)r;
}
static inline uint64_t rt_arm64_subs64(CpuState *c, uint64_t a, uint64_t b) {
    uint64_t r = a - b;
    c->cf = (a >= b); c->zf = (r == 0); c->sf = ((int64_t)r < 0);
    c->of = ((((a ^ b) & (a ^ r)) >> 63) & 1u);
    return r;
}
static inline uint64_t rt_arm64_ror(unsigned bits, uint64_t v, uint64_t amt) {
    unsigned s = (unsigned)(amt & (bits - 1));
    if (s == 0) return (bits == 32) ? (uint32_t)v : v;
    if (bits == 32) { uint32_t u = (uint32_t)v; return (uint32_t)((u >> s) | (u << (32 - s))); }
    return (v >> s) | (v << (64 - s));
}
static inline uint64_t rt_arm64_bfm(unsigned opc, unsigned bits, uint64_t dst, uint64_t src, unsigned immr, unsigned imms) {
    uint64_t reg_mask = (bits == 64) ? ~0ULL : 0xFFFFFFFFULL;
    src &= reg_mask; dst &= reg_mask;
    if (imms >= immr) {
        unsigned width = imms - immr + 1;
        uint64_t wmask = (width >= 64) ? ~0ULL : ((1ULL << width) - 1ULL);
        uint64_t field = (src >> immr) & wmask;
        if (opc == 0) { /* SBFM */
            if (width < 64 && (field & (1ULL << (width - 1)))) field |= ~wmask;
            return field & reg_mask;
        } else if (opc == 2) { /* UBFM */
            return field & reg_mask;
        } else { /* BFM */
            return ((dst & ~wmask) | field) & reg_mask;
        }
    } else {
        unsigned lsb = bits - immr;
        unsigned width = imms + 1;
        uint64_t wmask = (width >= 64) ? ~0ULL : ((1ULL << width) - 1ULL);
        uint64_t field = (src & wmask) << lsb;
        if (opc == 0) { /* SBFM */
            uint64_t top = lsb + width;
            if (top < 64 && (src & (1ULL << (width - 1)))) field |= (~0ULL << top);
            return field & reg_mask;
        } else if (opc == 2) { /* UBFM */
            return field & reg_mask;
        } else { /* BFM */
            return ((dst & ~(wmask << lsb)) | field) & reg_mask;
        }
    }
}
static inline void rt_arm64_call_api(CpuState *c, void (*api_fn)(CpuState *)) {
    uint64_t frame[12];
    memset(frame, 0, sizeof(frame));
    c->rcx = c->x[0]; c->rdx = c->x[1]; c->r8 = c->x[2]; c->r9 = c->x[3];
    frame[4] = c->x[4]; frame[5] = c->x[5]; frame[6] = c->x[6]; frame[7] = c->x[7];
    if (c->sp != 0) {
        for (int i = 0; i < 4; i++) frame[8 + i] = rd64(c->sp + (uint64_t)(i * 8));
    }
    c->rsp = (uint64_t)(uintptr_t)frame;
    api_fn(c);
    c->x[0] = c->rax;
}
"#;

pub const CORE_RUNTIME_C: &str = r#"
uint64_t g_image_base = 0;
/* An image without relocations that couldn't load at its preferred base: the range it was
   linked for (see rt_map_at_preferred_base). */
uint64_t g_image_moved_from = 0, g_image_moved_size = 0;
/* The x64 TEB is 0x1838 bytes; TlsSlots is at 0x1480 and TlsExpansionSlots at 0x1780. */
static _Thread_local uint8_t g_teb_buf[0x1838] __attribute__((aligned(16)));
typedef uint32_t __attribute__((may_alias)) rt_teb_u32;
typedef uint64_t __attribute__((may_alias)) rt_teb_u64;
#ifdef RT_ARCH_X86
static _Thread_local uint32_t g_last_error = 0;
#else
/* GetLastError's value is TEB.LastErrorValue, which code also reads directly (the Go runtime
   reads gs:[0x30] + 0x68 after each system call). */
#define g_last_error (*(rt_teb_u32 *)(void *)(g_teb_buf + 0x68))
#endif
static uint8_t g_peb_buf[1024];
static uint8_t g_proc_params_buf[1024];
/* TEB.ThreadLocalStoragePointer for images without a TLS directory: one zeroed block. */
static _Thread_local uint8_t g_static_tls_slot[4096];
static _Thread_local uint64_t g_static_tls_ptrs[16];
/* This thread's static TLS array (one block per module TLS index), set by the loader glue. */
static _Thread_local uint64_t *g_tls_vector = NULL;
/* Loader glue (loader_glue.rs), defined further down. */
static uint64_t *rt_tls_vector_for_thread(void);
static void rt_loader_thread_attach(uint64_t stack_top);
static void rt_loader_thread_detach(uint64_t stack_top);
static void rt_loader_exit_thread(void);
static void rt_detach_dlls(void);
/* Undoes process-wide host changes (the terminal mode set by SetConsoleMode) before the process
   ends through a path that skips atexit: ExitProcess, TerminateProcess and fatal signals. */
static void (*volatile g_rt_exit_hook)(void) = NULL;
/* Ends the processes of kill-on-close job objects, whose handles close with this process. */
static void (*volatile g_rt_job_exit_hook)(void) = NULL;
static void rt_run_exit_hook(void) {
    void (*fn)(void) = g_rt_exit_hook;
    if (fn) fn();
    void (*jobs)(void) = g_rt_job_exit_hook;
    if (jobs) jobs();
}

static uint32_t rt_errno_to_win32(int err) {
    switch (err) {
    case 0: return 0;
    case ENOENT: return 2;
    case ENOTDIR: return 267;
    case EACCES: case EPERM: case EISDIR: return 5;
    case EBADF: return 6;
    case ENOMEM: return 8;
    case EEXIST: return 80;
    case EINVAL: return 87;
    case ENAMETOOLONG: return 206;
    case ENOSPC: return 112;
    case EROFS: return 19;
    case EPIPE: return 109; /* ERROR_BROKEN_PIPE */
    case ENOTEMPTY: return 145; /* ERROR_DIR_NOT_EMPTY */
    case EXDEV: return 17;      /* ERROR_NOT_SAME_DEVICE */
    case ELOOP: return 1921;    /* ERROR_CANT_RESOLVE_FILENAME */
    case EBUSY: return 170;     /* ERROR_BUSY */
    case EMFILE: case ENFILE: return 4; /* ERROR_TOO_MANY_OPEN_FILES */
    case EFBIG: return 223;     /* ERROR_FILE_TOO_LARGE */
    case ETXTBSY: return 32;    /* ERROR_SHARING_VIOLATION */
    default: return 31;
    }
}

static void rt_win_sleep(uint32_t ms) {
    if (ms == 0xFFFFFFFFu) { for (;;) pause(); }
    struct timespec req, rem;
    req.tv_sec = (time_t)(ms / 1000u);
    req.tv_nsec = (long)((uint64_t)(ms % 1000u) * 1000000ULL);
    while (nanosleep(&req, &rem) == -1 && errno == EINTR) req = rem;
}

/* TlsAlloc indices 0..63 live in TEB.TlsSlots and the next 1024 in the array TEB.TlsExpansionSlots
   points to, as on Windows, so code that reads gs:[0x1480 + 8 * index] directly (the Go runtime
   keeps its g there) agrees with TlsGetValue. TlsFree clears the index in every thread, so it
   starts at zero everywhere when TlsAlloc hands it out again; this list of the threads' TEBs is
   for that.
   shortcut: a thread started while 1024 others are alive isn't listed, so TlsFree leaves its
   value there; make the list grow if a program runs that many threads. */
#define RT_TLS_SLOTS 64u
#define RT_TLS_EXPANSION 1024u
#define RT_TLS_THREADS 1024
static _Thread_local uint64_t g_tls_expansion[RT_TLS_EXPANSION];
static _Thread_local bool g_tls_listed = false;
static uint8_t *g_tls_tebs[RT_TLS_THREADS];
static uint64_t *g_tls_expansions[RT_TLS_THREADS];
static pthread_mutex_t g_tls_tebs_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_key_t g_tls_exit_key;
static pthread_once_t g_tls_exit_once = PTHREAD_ONCE_INIT;
static void rt_tls_thread_gone(void *teb) {
    pthread_mutex_lock(&g_tls_tebs_mu);
    for (int i = 0; i < RT_TLS_THREADS; i++)
        if (g_tls_tebs[i] == teb) { g_tls_tebs[i] = NULL; g_tls_expansions[i] = NULL; break; }
    pthread_mutex_unlock(&g_tls_tebs_mu);
}
static void rt_tls_exit_key_init(void) { pthread_key_create(&g_tls_exit_key, rt_tls_thread_gone); }
static void rt_tls_list_thread(void) {
    g_tls_listed = true;
    uint64_t exp = (uint64_t)(uintptr_t)g_tls_expansion;
    memcpy(g_teb_buf + 0x1780, &exp, 8);
    pthread_once(&g_tls_exit_once, rt_tls_exit_key_init);
    pthread_mutex_lock(&g_tls_tebs_mu);
    for (int i = 0; i < RT_TLS_THREADS; i++)
        if (!g_tls_tebs[i]) { g_tls_tebs[i] = g_teb_buf; g_tls_expansions[i] = g_tls_expansion; break; }
    pthread_mutex_unlock(&g_tls_tebs_mu);
    pthread_setspecific(g_tls_exit_key, g_teb_buf);
}
/* The value of TLS index idx in this thread. */
__attribute__((unused)) static rt_teb_u64 *rt_tls_cell(uint32_t idx) {
    if (__builtin_expect(!g_tls_listed, 0)) rt_tls_list_thread();
    return idx < RT_TLS_SLOTS ? (rt_teb_u64 *)(void *)(g_teb_buf + 0x1480 + 8u * idx) : &g_tls_expansion[idx - RT_TLS_SLOTS];
}
/* TlsFree: clear index idx in every thread. */
__attribute__((unused)) static void rt_tls_clear_everywhere(uint32_t idx) {
    pthread_mutex_lock(&g_tls_tebs_mu);
    for (int i = 0; i < RT_TLS_THREADS; i++) {
        if (!g_tls_tebs[i]) continue;
        if (idx < RT_TLS_SLOTS) memset(g_tls_tebs[i] + 0x1480 + 8u * idx, 0, 8);
        else g_tls_expansions[i][idx - RT_TLS_SLOTS] = 0;
    }
    pthread_mutex_unlock(&g_tls_tebs_mu);
}

uint64_t rt_teb_base(void) {
    if (__builtin_expect(!g_tls_listed, 0)) rt_tls_list_thread();
    uint64_t self = (uint64_t)(uintptr_t)g_teb_buf;
    uint64_t peb = (uint64_t)(uintptr_t)g_peb_buf;
    uint64_t params = (uint64_t)(uintptr_t)g_proc_params_buf;
    uint64_t *vec = g_tls_vector;
    if (__builtin_expect(vec == NULL, 0)) vec = rt_tls_vector_for_thread();
    if (vec == NULL) {
        g_static_tls_ptrs[0] = (uint64_t)(uintptr_t)g_static_tls_slot;
        vec = g_static_tls_ptrs;
    }
    uint64_t tls_arr = (uint64_t)(uintptr_t)vec;
    memcpy(g_peb_buf + 0x10, &g_image_base, 8);
    memcpy(g_peb_buf + 0x20, &params, 8);
    memcpy(g_teb_buf + 0x30, &self, 8);
    memcpy(g_teb_buf + 0x58, &tls_arr, 8);
    memcpy(g_teb_buf + 0x60, &peb, 8);
    return self;
}

/* Guest stacks (the main thread's and each CreateThread thread's). VirtualQuery reports one as
   a single reservation, as Windows does, and the thread's TEB holds its StackBase (+0x08) and
   StackLimit (+0x10). 64-bit guests only: x86 TEBs live in the arena. */
#define RT_MAX_STACKS 1024
static uint64_t g_stacks[RT_MAX_STACKS][2];
static pthread_mutex_t g_stacks_mu = PTHREAD_MUTEX_INITIALIZER;
__attribute__((unused)) static void rt_stack_register(uint64_t lo, uint64_t hi) {
    pthread_mutex_lock(&g_stacks_mu);
    for (size_t i = 0; i < RT_MAX_STACKS; i++) {
        if (!g_stacks[i][1]) { g_stacks[i][0] = lo; g_stacks[i][1] = hi; break; }
    }
    pthread_mutex_unlock(&g_stacks_mu);
    /* Not through rt_teb_base: before DLL_THREAD_ATTACH it would give the thread a second set of
       TLS blocks. */
    memcpy(g_teb_buf + 0x08, &hi, 8);
    memcpy(g_teb_buf + 0x10, &lo, 8);
}
__attribute__((unused)) static void rt_stack_unregister(uint64_t lo) {
    pthread_mutex_lock(&g_stacks_mu);
    for (size_t i = 0; i < RT_MAX_STACKS; i++) {
        if (g_stacks[i][1] && g_stacks[i][0] == lo) { g_stacks[i][0] = g_stacks[i][1] = 0; break; }
    }
    pthread_mutex_unlock(&g_stacks_mu);
}
/* The registered stack holding `a`, as [*lo, *hi). */
__attribute__((unused)) static bool rt_stack_find(uint64_t a, uint64_t *lo, uint64_t *hi) {
    bool found = false;
    pthread_mutex_lock(&g_stacks_mu);
    for (size_t i = 0; i < RT_MAX_STACKS && !found; i++) {
        if (g_stacks[i][1] && a >= g_stacks[i][0] && a < g_stacks[i][1]) { *lo = g_stacks[i][0]; *hi = g_stacks[i][1]; found = true; }
    }
    pthread_mutex_unlock(&g_stacks_mu);
    return found;
}

void rt_trap(const char *msg) {
    fprintf(stderr, "[rosettost trap] %s\n", msg);
    /* ROSETTOST_TRACE_CRASH=1 adds the native stack, whose fn_<rva> frames name the guest code */
    if (getenv("ROSETTOST_TRACE_CRASH")) { void *bt[48]; backtrace_symbols_fd(bt, backtrace(bt, 48), 2); }
    _exit(125);
}

/* Explains a call or jump to an address outside every translated module, when a glue family
   knows what the memory there is: returns true after printing why the program can't go on.
   Set by the virtual memory glue (slot 0) and the file mapping glue (slot 1). */
static bool (*g_rt_foreign_code_hooks[2])(uint64_t addr, char *msg, size_t cap) = { NULL, NULL };
__attribute__((unused)) static void rt_foreign_code_check(uint64_t addr) {
    char msg[320];
    for (int i = 0; i < 2; i++)
        if (g_rt_foreign_code_hooks[i] && g_rt_foreign_code_hooks[i](addr, msg, sizeof(msg))) rt_trap(msg);
}
__attribute__((unused)) static void rt_generated_code_msg(uint64_t addr, char *msg, size_t cap) {
    snprintf(msg, cap, "the program called code at 0x%llx that it wrote into executable memory while running, as a JIT compiler does. "
                       "Rosettost translates a program's code before it runs, so code made at run time can't run.", (unsigned long long)addr);
}

/* Windows' dynamic code policy (ProcessDynamicCodePolicy with ProhibitDynamicCode), which every
   translated program runs under: code made at run time has no translation, so VirtualAlloc,
   VirtualAllocEx and VirtualProtect refuse executable protections with
   ERROR_DYNAMIC_CODE_BLOCKED, as on Windows, and JIT compilers (PCRE2's, V8's) fall back to
   interpreting. The first refusal is noted on stderr. */
__attribute__((unused)) static bool rt_protect_is_executable(uint32_t protect) { return (protect & 0xF0u) != 0; }
__attribute__((unused)) static uint64_t rt_dynamic_code_blocked(void) {
    static int noted = 0;
    if (!__atomic_exchange_n(&noted, 1, __ATOMIC_SEQ_CST))
        fprintf(stderr, "[rosettost] note: the program asked for executable memory, which Windows' dynamic code policy "
                        "(ProhibitDynamicCode) refuses; Rosettost applies it because code made at run time can't run\n");
    g_last_error = 1655; /* ERROR_DYNAMIC_CODE_BLOCKED */
    return 0;
}

static void rt_segv_handler(int sig, siginfo_t *info, void *uap) {
    rt_run_exit_hook();
    (void)uap;
    fprintf(stderr, "[rosettost signal %d] fault_addr=%p image_base=0x%llx\n",
            sig, info ? info->si_addr : NULL, (unsigned long long)g_image_base);
    void *bt[24];
    int n = backtrace(bt, 24);
    backtrace_symbols_fd(bt, n, 2);
    _exit(128 + sig);
}

static void rt_install_crash_handler(void) {
    if (!getenv("ROSETTOST_TRACE_CRASH")) return;
    struct sigaction sa; memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = rt_segv_handler;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
}

uint64_t rt_monotonic_ns(void) {
#ifdef __APPLE__
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
#endif
}

/* Windows thread IDs are small DWORDs. Threads made by CreateThread get theirs at creation, so
   the ID returned to the creator matches GetCurrentThreadId inside the thread; other threads get
   one the first time they ask. */
static uint32_t g_next_thread_id = 0;
static _Thread_local uint32_t g_cur_thread_id = 0;

static uint32_t rt_alloc_thread_id(void) {
    return __atomic_add_fetch(&g_next_thread_id, 1u, __ATOMIC_RELAXED) * 4u;
}

static uint64_t rt_thread_id(void) {
    if (g_cur_thread_id == 0) g_cur_thread_id = rt_alloc_thread_id();
    return g_cur_thread_id;
}

static void rt_win_get_system_time_as_ft(uint64_t *out) {
    if (!out) return;
    struct timeval tv; gettimeofday(&tv, NULL);
    *out = ((uint64_t)tv.tv_sec + 11644473600ULL) * 10000000ULL + (uint64_t)tv.tv_usec * 10ULL;
}

static void rt_tm_to_systime(const struct tm *tm, uint16_t ms, uint16_t st[8]) {
    st[0] = (uint16_t)(tm->tm_year + 1900);
    st[1] = (uint16_t)(tm->tm_mon + 1);
    st[2] = (uint16_t)tm->tm_wday;
    st[3] = (uint16_t)tm->tm_mday;
    st[4] = (uint16_t)tm->tm_hour;
    st[5] = (uint16_t)tm->tm_min;
    st[6] = (uint16_t)tm->tm_sec;
    st[7] = ms;
}

static void rt_win_get_system_time(uint16_t st[8]) {
    if (!st) return;
    struct timeval tv; gettimeofday(&tv, NULL);
    struct tm tm; gmtime_r(&tv.tv_sec, &tm);
    rt_tm_to_systime(&tm, (uint16_t)(tv.tv_usec / 1000), st);
}

static uint64_t rt_win_systime_to_ft(const uint16_t st[8], uint64_t *ft) {
    if (!st || !ft) return 0;
    struct tm tm; memset(&tm, 0, sizeof(tm));
    tm.tm_year = (int)st[0] - 1900; tm.tm_mon = (int)st[1] - 1; tm.tm_mday = (int)st[3];
    tm.tm_hour = (int)st[4]; tm.tm_min = (int)st[5]; tm.tm_sec = (int)st[6];
    time_t secs = timegm(&tm);
    *ft = ((uint64_t)secs + 11644473600ULL) * 10000000ULL + (uint64_t)st[7] * 10000ULL;
    return 1;
}

static uint64_t rt_win_ft_to_systime(const uint64_t *ft, uint16_t st[8]) {
    if (!ft || !st) return 0;
    uint64_t v = *ft;
    time_t secs = (time_t)((v / 10000000ULL) - 11644473600ULL);
    uint16_t ms = (uint16_t)((v % 10000000ULL) / 10000ULL);
    struct tm tm; gmtime_r(&secs, &tm);
    rt_tm_to_systime(&tm, ms, st);
    return 1;
}

static uint64_t rt_win_systime_to_local(const uint16_t utc[8], uint16_t local[8]) {
    uint64_t ft = 0;
    if (!rt_win_systime_to_ft(utc, &ft)) return 0;
    time_t secs = (time_t)((ft / 10000000ULL) - 11644473600ULL);
    struct tm tm; localtime_r(&secs, &tm);
    rt_tm_to_systime(&tm, utc[7], local);
    return 1;
}

static uint64_t rt_win_get_tz_info(void *buf) {
    if (!buf) return 0xFFFFFFFFULL;
    memset(buf, 0, 172);
    time_t now = time(NULL); struct tm tm; localtime_r(&now, &tm);
    int32_t bias = (int32_t)(-(tm.tm_gmtoff / 60));
    memcpy(buf, &bias, 4);
    return tm.tm_isdst > 0 ? 2ULL : 1ULL;
}

static void rt_win_get_system_info(void *buf) {
    if (!buf) return;
    memset(buf, 0, 48);
#ifdef RT_ARCH_ARM64
    uint16_t arch = 12; /* PROCESSOR_ARCHITECTURE_ARM64 */
    uint32_t ptype = 0;
#else
    uint16_t arch = 9; /* PROCESSOR_ARCHITECTURE_AMD64 */
    uint32_t ptype = 8664; /* PROCESSOR_AMD_X8664 */
#endif
    uint32_t page = 4096; /* Windows' page, whatever the host's (16 KiB on Apple Silicon) */
    uint32_t ncpu = (uint32_t)sysconf(_SC_NPROCESSORS_ONLN);
    uint32_t gran = 65536;
    uint64_t min_addr = 0x10000ULL, max_addr = 0x7FFFFFFEFFFFULL;
    uint64_t mask = ncpu >= 64 ? ~0ULL : ((1ULL << ncpu) - 1ULL);
    memcpy((uint8_t*)buf + 0, &arch, 2);
    memcpy((uint8_t*)buf + 4, &page, 4);
    memcpy((uint8_t*)buf + 8, &min_addr, 8);
    memcpy((uint8_t*)buf + 16, &max_addr, 8);
    memcpy((uint8_t*)buf + 24, &mask, 8);
    memcpy((uint8_t*)buf + 32, &ncpu, 4);
    memcpy((uint8_t*)buf + 36, &ptype, 4);
    memcpy((uint8_t*)buf + 40, &gran, 4);
}
"#;

pub const GLUE_UTF16_C: &str = r#"
static bool rt_utf16_to_utf8_n(const uint16_t *src, int src_len, char *dst, size_t dst_cap, size_t *out_len) {
    if (dst_cap == 0) return false;
    if (!src) { dst[0] = '\0'; if (out_len) *out_len = 0; return true; }
    size_t j = 0;
    for (size_t i = 0; (src_len < 0 ? src[i] != 0 : (int)i < src_len); i++) {
        uint32_t cp = src[i];
        if (cp >= 0xD800u && cp <= 0xDBFFu) {
            bool has_next = (src_len < 0) ? (src[i + 1] != 0) : ((int)(i + 1) < src_len);
            if (has_next && src[i + 1] >= 0xDC00u && src[i + 1] <= 0xDFFFu) {
                cp = 0x10000u + (((cp - 0xD800u) << 10) | (src[i + 1] - 0xDC00u));
                i++;
            } else { cp = 0xFFFDu; }
        } else if (cp >= 0xDC00u && cp <= 0xDFFFu) { cp = 0xFFFDu; }
        size_t need = (cp < 0x80u) ? 1 : (cp < 0x800u) ? 2 : (cp < 0x10000u) ? 3 : 4;
        if (j + need >= dst_cap) { dst[0] = '\0'; return false; }
        if (cp < 0x80u) dst[j++] = (char)cp;
        else if (cp < 0x800u) { dst[j++] = (char)(0xC0u | (cp >> 6)); dst[j++] = (char)(0x80u | (cp & 0x3Fu)); }
        else if (cp < 0x10000u) { dst[j++] = (char)(0xE0u | (cp >> 12)); dst[j++] = (char)(0x80u | ((cp >> 6) & 0x3Fu)); dst[j++] = (char)(0x80u | (cp & 0x3Fu)); }
        else { dst[j++] = (char)(0xF0u | (cp >> 18)); dst[j++] = (char)(0x80u | ((cp >> 12) & 0x3Fu)); dst[j++] = (char)(0x80u | ((cp >> 6) & 0x3Fu)); dst[j++] = (char)(0x80u | (cp & 0x3Fu)); }
    }
    dst[j] = '\0';
    if (out_len) *out_len = j;
    return true;
}

static bool rt_utf16_to_utf8(const uint16_t *src, char *dst, size_t dst_cap) {
    return rt_utf16_to_utf8_n(src, -1, dst, dst_cap, NULL);
}

static size_t rt_utf8_to_utf16_n(const char *src, int src_len, uint16_t *dst, size_t dst_cap) {
    if (!src) return 0;
    size_t slen = (src_len < 0) ? (strlen(src) + 1) : (size_t)src_len;
    size_t i = 0, out = 0;
    while (i < slen) {
        uint8_t b0 = (uint8_t)src[i];
        uint32_t cp;
        if (b0 < 0x80u) { cp = b0; i += 1; }
        else if ((b0 & 0xE0u) == 0xC0u && i + 1 < slen) { cp = ((uint32_t)(b0 & 0x1Fu) << 6) | ((uint8_t)src[i+1] & 0x3Fu); i += 2; }
        else if ((b0 & 0xF0u) == 0xE0u && i + 2 < slen) { cp = ((uint32_t)(b0 & 0x0Fu) << 12) | (((uint8_t)src[i+1] & 0x3Fu) << 6) | ((uint8_t)src[i+2] & 0x3Fu); i += 3; }
        else if ((b0 & 0xF8u) == 0xF0u && i + 3 < slen) { cp = ((uint32_t)(b0 & 0x07u) << 18) | (((uint8_t)src[i+1] & 0x3Fu) << 12) | (((uint8_t)src[i+2] & 0x3Fu) << 6) | ((uint8_t)src[i+3] & 0x3Fu); i += 4; }
        else { cp = b0; i += 1; }
        if (cp <= 0xFFFFu) {
            if (dst && out < dst_cap) dst[out] = (uint16_t)cp;
            out++;
        } else {
            cp -= 0x10000u;
            if (dst && out + 1 < dst_cap) { dst[out] = (uint16_t)(0xD800u + (cp >> 10)); dst[out+1] = (uint16_t)(0xDC00u + (cp & 0x3FFu)); }
            out += 2;
        }
    }
    return out;
}
"#;

pub const GLUE_PATH_MAP_C: &str = r#"
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

/* Windows path ("C:\a\b") form of an absolute host path ("/a/b"). */
static bool rt_host_to_win_path(const char *host, char *out, size_t cap) {
    size_t n = strlen(host);
    if (n == 0 || host[0] != '/' || n + 3 > cap) return false;
    out[0] = 'C';
    out[1] = ':';
    for (size_t i = 0; i < n; i++) out[2 + i] = (host[i] == '/') ? '\\' : host[i];
    out[2 + n] = '\0';
    return true;
}

/* The guest sees the Mac's own file system as drive C:, whose root is the host root "/". So
   C:\Users\you\Documents is /Users/you/Documents, and an app reads and writes the same files
   as any other Mac app, with the user's own permissions. The current directory is kept as a
   normalized Windows path ("C:\" or "C:\dir\sub"). It starts as the host working directory, and
   SetCurrentDirectory changes both. */
static char g_win_cwd[2048] = "C:\\";
static pthread_mutex_t g_win_cwd_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t g_win_cwd_once = PTHREAD_ONCE_INIT;

static void rt_init_win_cwd(void) {
    char host[2048];
    if (getcwd(host, sizeof(host))) rt_host_to_win_path(host, g_win_cwd, sizeof(g_win_cwd));
}

static void rt_win_cwd_copy(char *out, size_t cap) {
    pthread_once(&g_win_cwd_once, rt_init_win_cwd);
    pthread_mutex_lock(&g_win_cwd_mu);
    snprintf(out, cap, "%s", g_win_cwd);
    pthread_mutex_unlock(&g_win_cwd_mu);
}

static bool rt_is_path_sep(char ch) { return ch == '\\' || ch == '/'; }

/* Resolve a Win32 path against the current directory into normalized "C:\a\b" form, the way
   GetFullPathName does: "/" and "\" both separate, "." is dropped and ".." removes the previous
   component but never climbs above C:\. Paths on other drives and network shares fail. */
static bool rt_win_full_path(const char *in, char *out, size_t out_cap) {
    if (!in || out_cap < 4) { g_last_error = 87; return false; }
    if (rt_is_path_sep(in[0]) && rt_is_path_sep(in[1]) && (in[2] == '?' || in[2] == '.') && rt_is_path_sep(in[3])) {
        in += 4; /* \\?\ and \\.\ prefixes */
        if (strncasecmp(in, "UNC", 3) == 0 && rt_is_path_sep(in[3])) { g_last_error = 53; return false; }
    } else if (in[0] == '\\' && in[1] == '?' && in[2] == '?' && in[3] == '\\') {
        in += 4; /* \??\ prefix */
    }
    if (rt_is_path_sep(in[0]) && rt_is_path_sep(in[1])) { g_last_error = 53; return false; } /* ERROR_BAD_NETPATH */

    const char *p = in;
    bool absolute = false;
    if (isalpha((unsigned char)p[0]) && p[1] == ':') {
        if (toupper((unsigned char)p[0]) != 'C') { g_last_error = 3; return false; } /* ERROR_PATH_NOT_FOUND */
        p += 2;
        absolute = rt_is_path_sep(p[0]); /* "C:name" is relative to the current directory on C: */
    } else if (rt_is_path_sep(p[0])) {
        absolute = true; /* "\name" starts at the root of the current drive */
    }

    /* buf holds "C:" followed by one "\component" per directory level. */
    char buf[2048];
    size_t len = 2;
    memcpy(buf, "C:", 2);
    if (!absolute) {
        rt_win_cwd_copy(buf, sizeof(buf));
        size_t cwd_len = strlen(buf);
        len = (cwd_len == 3) ? 2 : cwd_len; /* drop the root's trailing backslash */
    }
    while (*p) {
        while (rt_is_path_sep(*p)) p++;
        const char *start = p;
        while (*p && !rt_is_path_sep(*p)) p++;
        size_t n = (size_t)(p - start);
        if (n == 0 || (n == 1 && start[0] == '.')) continue;
        if (n == 2 && start[0] == '.' && start[1] == '.') {
            while (len > 2 && buf[len - 1] != '\\') len--;
            if (len > 2) len--;
            continue;
        }
        if (len + 1 + n >= sizeof(buf)) { g_last_error = 206; return false; }
        buf[len++] = '\\';
        memcpy(buf + len, start, n);
        len += n;
    }
    size_t in_len = strlen(in);
    bool trailing_sep = in_len > 0 && rt_is_path_sep(in[in_len - 1]);
    /* The loop can leave len at sizeof(buf) - 1, so check room for the separator and the terminator. */
    size_t final_len = len + ((len == 2 || trailing_sep) ? 1 : 0);
    if (final_len >= sizeof(buf) || final_len >= out_cap) { g_last_error = 206; return false; }
    if (final_len > len) buf[len++] = '\\';
    buf[len] = '\0';
    memcpy(out, buf, len + 1);
    return true;
}

/* GetModuleFileName reports the real location of the executable (or of the original .exe under
   `rosettost run`) in Windows form, so apps find the files that sit beside them. */
static char g_host_exe[2048];
static pthread_once_t g_host_exe_once = PTHREAD_ONCE_INIT;

static void rt_find_host_exe(void) {
    char raw[2048] = "";
    const char *guest = getenv("ROSETTOST_GUEST_EXE_PATH");
    if (guest && *guest) {
        snprintf(raw, sizeof(raw), "%s", guest);
    } else {
#ifdef __APPLE__
        uint32_t sz = sizeof(raw);
        if (_NSGetExecutablePath(raw, &sz) != 0) raw[0] = '\0';
#else
        ssize_t n = readlink("/proc/self/exe", raw, sizeof(raw) - 1);
        raw[n > 0 ? n : 0] = '\0';
#endif
    }
    char *resolved = raw[0] ? realpath(raw, NULL) : NULL;
    snprintf(g_host_exe, sizeof(g_host_exe), "%s", resolved ? resolved : raw);
    free(resolved);
}

static void rt_win_exe_path(char *out, size_t cap) {
    pthread_once(&g_host_exe_once, rt_find_host_exe);
    if (!rt_host_to_win_path(g_host_exe, out, cap)) snprintf(out, cap, "C:\\%s.exe", g_app_name);
}

/* The native executable this process runs, even under `rosettost run`, where
   GetModuleFileName names the .exe it was translated from. */
static bool rt_native_self_exe(char *out, size_t cap) {
    char raw[2048] = "";
#ifdef __APPLE__
    uint32_t sz = sizeof(raw);
    if (_NSGetExecutablePath(raw, &sz) != 0) return false;
#else
    ssize_t n = readlink("/proc/self/exe", raw, sizeof(raw) - 1);
    if (n <= 0) return false;
    raw[n] = '\0';
#endif
    char *resolved = realpath(raw, NULL);
    snprintf(out, cap, "%s", resolved ? resolved : raw);
    free(resolved);
    return true;
}

/* A program to start that is this program (the .exe it was translated from, or its native
   executable) starts the native executable: busybox and other programs run themselves for
   pipelines and subshells, and their .exe is a Windows binary the host can't run. Writes the
   native path to `out`. */
static bool rt_self_program(const char *host_path, char *out, size_t cap) {
    pthread_once(&g_host_exe_once, rt_find_host_exe);
    char native[2048];
    if (!host_path || !rt_native_self_exe(native, sizeof(native))) return false;
    char *real = realpath(host_path, NULL);
    if (!real) return false;
    bool self = strcmp(real, g_host_exe) == 0 || strcmp(real, native) == 0;
    free(real);
    if (self) snprintf(out, cap, "%s", native);
    return self;
}

/* Map a Win32 path to the host path it names: C:\ is "/", so only the separators change. */
static bool rt_map_win_path(const char *win_path, char *out, size_t out_cap) {
    if (!win_path || out_cap == 0) { g_last_error = 87; return false; }
    char full[2048];
    if (!rt_win_full_path(win_path, full, sizeof(full))) return false;
    size_t n = strlen(full) - 2; /* everything after "C:", starting with the root separator */
    if (n > 1 && full[n + 1] == '\\') n--; /* no trailing separator except on the root */
    if (n + 1 > out_cap) { g_last_error = 206; return false; }
    for (size_t i = 0; i < n; i++) out[i] = (full[2 + i] == '\\') ? '/' : full[2 + i];
    out[n] = '\0';
    return true;
}

/* --- PATH in its two forms ---
   The guest sees PATH as Windows apps expect it, folders in C:\ form separated by ';'
   ("C:\usr\bin;C:\bin"), while the host environment keeps the Mac form ("/usr/bin:/bin") for
   native children and native libraries. These convert a whole list. An empty host entry (the
   current directory) becomes ".", a relative one keeps its place with '\' separators, and a
   Windows entry that names no host folder (another drive, a network share) is dropped. Both
   return a malloc'd string. */
static char *rt_path_list_to_win(const char *host) {
    size_t cap = strlen(host) * 2 + 16, o = 0;
    char *out = (char *)malloc(cap);
    if (!out) return NULL;
    const char *s = host;
    for (;;) {
        const char *e = strchr(s, ':');
        size_t l = e ? (size_t)(e - s) : strlen(s);
        char part[2048], win[2048];
        if (l < sizeof(part)) {
            memcpy(part, s, l); part[l] = '\0';
            if (l == 0) snprintf(win, sizeof(win), ".");
            else if (!rt_host_to_win_path(part, win, sizeof(win))) {
                for (size_t i = 0; i <= l; i++) win[i] = part[i] == '/' ? '\\' : part[i];
            }
            size_t wl = strlen(win);
            if (o + wl + 2 > cap) { cap = (o + wl + 2) * 2; char *n = (char *)realloc(out, cap); if (!n) { free(out); return NULL; } out = n; }
            if (o) out[o++] = ';';
            memcpy(out + o, win, wl); o += wl;
        }
        if (!e) break;
        s = e + 1;
    }
    out[o] = '\0';
    return out;
}

/* Whether a PATH value the guest wrote is a Windows list. A value with neither ';', '\' nor a
   drive letter but with ':' is already in host form (a portable program copied it from the host),
   so it is kept as it is. */
static bool rt_path_list_is_win(const char *v) {
    if (strchr(v, ';') || strchr(v, '\\')) return true;
    if (isalpha((unsigned char)v[0]) && v[1] == ':') return true;
    return strchr(v, ':') == NULL;
}

static char *rt_path_list_to_host(const char *win) {
    if (!rt_path_list_is_win(win)) return strdup(win);
    uint32_t saved_error = g_last_error;
    size_t cap = strlen(win) + 16, o = 0;
    char *out = (char *)malloc(cap);
    if (!out) return NULL;
    const char *s = win;
    for (;;) {
        const char *e = strchr(s, ';');
        size_t l = e ? (size_t)(e - s) : strlen(s);
        char part[2048], host[2048];
        if (l >= 2 && s[0] == '"' && s[l - 1] == '"') { s++; l -= 2; } /* "C:\Program Files\x" */
        bool ok = false;
        if (l > 0 && l < sizeof(part)) {
            memcpy(part, s, l); part[l] = '\0';
            bool rooted = rt_is_path_sep(part[0]) || (isalpha((unsigned char)part[0]) && part[1] == ':');
            if (rooted) ok = rt_map_win_path(part, host, sizeof(host));
            else { for (size_t i = 0; i <= l; i++) host[i] = part[i] == '\\' ? '/' : part[i]; ok = true; }
            if (ok && strchr(host, ':')) ok = false; /* a host folder with ':' can't be listed */
        }
        if (ok) {
            size_t hl = strlen(host);
            if (o + hl + 2 > cap) { cap = (o + hl + 2) * 2; char *n = (char *)realloc(out, cap); if (!n) { free(out); return NULL; } out = n; }
            if (o) out[o++] = ':';
            memcpy(out + o, host, hl); o += hl;
        }
        if (!e) break;
        s = e + 1;
    }
    out[o] = '\0';
    g_last_error = saved_error;
    return out;
}

/* A Windows program becomes a native one without ".exe" when it is translated, so the guest's
   program searches see a native executable "tool" also as "tool.exe": when `host` ends in .exe,
   names nothing, and the same path without .exe is a native executable file (not a directory,
   not a Windows program), `out` gets that path. GetFileAttributes, SearchPath and CreateProcess
   use this, which is how Rust's Command and other PATH searches find native programs. */
static bool rt_native_exe_alias(const char *host, char *out, size_t cap) {
    size_t n = strlen(host);
    if (n <= 4 || strcasecmp(host + n - 4, ".exe") != 0 || n - 4 >= cap) return false;
    struct stat st;
    if (lstat(host, &st) == 0) return false;
    memcpy(out, host, n - 4); out[n - 4] = '\0';
    if (stat(out, &st) != 0 || !S_ISREG(st.st_mode) || access(out, X_OK) != 0) return false;
    int fd = open(out, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char mz[2] = { 0, 0 };
    ssize_t got = read(fd, mz, 2);
    close(fd);
    return !(got == 2 && mz[0] == 'M' && mz[1] == 'Z');
}
"#;

pub const GLUE_FILE_IO_C: &str = r#"
#define RT_INVALID_HANDLE (~0ULL)
#define RT_HANDLE_FD_OFFSET 0x1000ULL
#define RT_MAX_OPEN_FILES 256
#define RT_MAX_HANDLE_FD 0x100000

/* Descriptors whose guest handle was closed but which stay open because closing them would drop
   the locks other handles hold on the same file (see rt_close_fd). Their handles decode to -1. */
static uint8_t g_fd_retired[RT_MAX_HANDLE_FD / 8];
/* Descriptors that are Windows pipes (CreatePipe and named pipes): reading one whose writer has
   closed fails with ERROR_BROKEN_PIPE, as on Windows. Host pipes keep the POSIX end of file. */
static uint8_t g_fd_win_pipe[4096];
static void rt_mark_win_pipe(int fd, bool on) {
    if (fd >= 0 && fd < 4096) __atomic_store_n(&g_fd_win_pipe[fd], (uint8_t)(on ? 1 : 0), __ATOMIC_RELEASE);
}
static bool rt_is_win_pipe(int fd) {
    return fd >= 0 && fd < 4096 && __atomic_load_n(&g_fd_win_pipe[fd], __ATOMIC_ACQUIRE) != 0;
}
/* Completes an OVERLAPPED that finished synchronously on descriptor `fd` (signals its event and
   queues the completion port packet); set by the kernel object glue when it is compiled in. */
static void (*g_rt_ov_complete_hook)(int fd, void *ov) = NULL;
/* The I/O completion port each descriptor is associated with (CreateIoCompletionPort), its
   completion key, and its SetFileCompletionNotificationModes flags. Closing the handle ends the
   association. */
static uint64_t g_fd_iocp_port[4096]; /* the port object (RtKObj*), which the association holds a reference to */
static uint64_t g_fd_iocp_key[4096];
static uint8_t g_fd_iocp_modes[4096];
/* Take and drop a reference to a port object; set by the kernel object glue. */
static void (*g_rt_iocp_retain_hook)(uint64_t port) = NULL;
static void (*g_rt_iocp_release_hook)(uint64_t port) = NULL;
static void rt_fd_iocp_forget(int fd) {
    if (fd < 0 || fd >= 4096) return;
    uint64_t port = g_fd_iocp_port[fd];
    g_fd_iocp_port[fd] = 0; g_fd_iocp_key[fd] = 0; g_fd_iocp_modes[fd] = 0;
    if (port && g_rt_iocp_release_hook) g_rt_iocp_release_hook(port);
}
/* Starts an overlapped read that can't complete yet on a handle opened for overlapped I/O, and
   returns true when it did (the caller reports ERROR_IO_PENDING). Set by the pipe glue. */
static bool (*g_rt_async_read_hook)(int fd, void *buf, uint32_t len, void *ov) = NULL;
/* Whether `fd` was opened for overlapped I/O. Set by the pipe glue. */
__attribute__((unused)) static bool (*g_rt_fd_async_hook)(int fd) = NULL;
/* Cancels pending I/O that a family keeps on its own threads (overlapped ConnectNamedPipe): on
   descriptor `fd`, only the request using `ov` when it is set, only requests issued by thread
   `tid` when that is nonzero. Returns true when it cancelled something. Set by the named pipe
   glue when it is compiled in. */
__attribute__((unused)) static bool (*g_rt_cancel_io_hook)(int fd, const uint8_t *ov, uint64_t tid) = NULL;
/* FILE_FLAG_DELETE_ON_CLOSE and FileDispositionInfo: a mark with the host path to unlink when the
   last handle closes, and the identity of the open file, so a file renamed away is not confused
   with a new file at the old name. A descriptor and its DuplicateHandle copies share one mark,
   as Windows handles share one file object: a rename or a disposition change through any of
   them applies to all, and the file goes when the last of them closes. Independent opens of the
   same file (two hard links, say) keep marks of their own. */
typedef struct { char *path; dev_t dev; ino_t ino; int refs; } RtDeleteMark;
static RtDeleteMark *g_fd_delete[4096];
static pthread_mutex_t g_fd_delete_mu = PTHREAD_MUTEX_INITIALIZER;
static bool rt_fd_delete_marked(int fd) {
    if (fd < 0 || fd >= 4096) return false;
    pthread_mutex_lock(&g_fd_delete_mu);
    bool marked = g_fd_delete[fd] && g_fd_delete[fd]->path;
    pthread_mutex_unlock(&g_fd_delete_mu);
    return marked;
}
/* Marks the file `fd` names for deletion at `host_path`, or with NULL clears the mark. */
static void rt_set_delete_on_close(int fd, const char *host_path) {
    if (fd < 0 || fd >= 4096) return;
    struct stat st;
    bool have_st = fstat(fd, &st) == 0;
    char *copy = (host_path && have_st) ? strdup(host_path) : NULL;
    pthread_mutex_lock(&g_fd_delete_mu);
    RtDeleteMark *m = g_fd_delete[fd];
    if (copy && !m && (m = (RtDeleteMark*)calloc(1, sizeof(*m))) != NULL) { m->refs = 1; g_fd_delete[fd] = m; }
    if (m && (copy || !host_path)) {
        free(m->path);
        m->path = copy;
        copy = NULL;
        if (have_st) { m->dev = st.st_dev; m->ino = st.st_ino; }
    }
    pthread_mutex_unlock(&g_fd_delete_mu);
    free(copy);
}
/* DuplicateHandle: the duplicate shares the source's mark, which exists from now on even while
   it is clear, so a later mark through either handle covers both. */
static void rt_dup_delete_on_close(int fd, int nfd) {
    if (fd < 0 || fd >= 4096 || nfd < 0 || nfd >= 4096 || fd == nfd) return;
    pthread_mutex_lock(&g_fd_delete_mu);
    RtDeleteMark *m = g_fd_delete[fd];
    if (!m && (m = (RtDeleteMark*)calloc(1, sizeof(*m))) != NULL) { m->refs = 1; g_fd_delete[fd] = m; }
    if (m && !g_fd_delete[nfd]) { m->refs++; g_fd_delete[nfd] = m; }
    pthread_mutex_unlock(&g_fd_delete_mu);
}
/* A descriptor closes: the last handle of a marked file deletes it, if the marked path still
   names it. shortcut: a file renamed by path (MoveFile) after it was marked is left in place;
   find its current name through F_GETPATH or /proc/self/fd if an app relies on that. */
static void rt_delete_on_close(int fd) {
    if (fd < 0 || fd >= 4096) return;
    pthread_mutex_lock(&g_fd_delete_mu);
    RtDeleteMark *m = g_fd_delete[fd];
    g_fd_delete[fd] = NULL;
    bool last = m && --m->refs == 0;
    pthread_mutex_unlock(&g_fd_delete_mu);
    if (!last) return;
    struct stat st;
    if (m->path && lstat(m->path, &st) == 0 && st.st_dev == m->dev && st.st_ino == m->ino) unlink(m->path);
    free(m->path);
    free(m);
}
/* Opens the client end of "\\.\pipe\name"; set by the process glue when it is compiled in. */
static uint64_t (*g_rt_pipe_open_hook)(const char *path, uint32_t access) = NULL;

static void rt_set_fd_retired(int fd, bool retired) {
    uint8_t bit = (uint8_t)(1u << (fd & 7));
    if (retired) __atomic_fetch_or(&g_fd_retired[fd >> 3], bit, __ATOMIC_RELEASE);
    else __atomic_fetch_and(&g_fd_retired[fd >> 3], (uint8_t)~bit, __ATOMIC_RELEASE);
}

static uint64_t g_std_handles[3] = {
    RT_HANDLE_FD_OFFSET + 0,
    RT_HANDLE_FD_OFFSET + 1,
    RT_HANDLE_FD_OFFSET + 2
};

typedef struct { bool in_use; int fd; dev_t dev; ino_t ino; uint64_t start; uint64_t end; bool exclusive; } RtFileLock;
#define RT_MAX_FILE_LOCKS 256
static RtFileLock g_file_locks[RT_MAX_FILE_LOCKS];
static pthread_mutex_t g_file_locks_mu = PTHREAD_MUTEX_INITIALIZER;
/* Signalled whenever a lock record goes away, for LockFileEx calls waiting on another handle. */
static pthread_cond_t g_file_locks_cv = PTHREAD_COND_INITIALIZER;

/* POSIX record locks belong to the process, and close() on any descriptor of a file drops all of
   them, while Windows drops only the locks of the handle being closed. Like SQLite's unix VFS,
   descriptors closed while the file still has locks are parked here and closed with the last lock. */
typedef struct { bool in_use; int fd; dev_t dev; ino_t ino; } RtPendingClose;
static RtPendingClose g_pending_closes[RT_MAX_FILE_LOCKS];

/* Caller holds g_file_locks_mu. */
static bool rt_file_has_locks_locked(dev_t dev, ino_t ino) {
    for (int i = 0; i < RT_MAX_FILE_LOCKS; i++) {
        if (g_file_locks[i].in_use && g_file_locks[i].dev == dev && g_file_locks[i].ino == ino) return true;
    }
    return false;
}

/* Fill the POSIX range for a Windows lock. A range past the largest off_t, such as the common
   whole-file lock of length MAXDWORD:MAXDWORD, becomes l_len = 0, which POSIX reads as "to the end". */
static void rt_set_lock_range(struct flock *fl, uint64_t start, uint64_t len) {
    fl->l_whence = SEEK_SET;
    fl->l_start = (off_t)start;
    fl->l_len = (len == 0 || len > (uint64_t)INT64_MAX - start) ? 0 : (off_t)len;
}

/* Release the kernel lock on the parts of [start, end) that no remaining lock record covers.
   POSIX keeps one lock state per process and file, so bytes another handle still locks stay
   locked. Caller holds g_file_locks_mu. */
static void rt_unlock_uncovered_locked(int fd, dev_t dev, ino_t ino, uint64_t start, uint64_t end) {
    uint64_t cur = start;
    while (cur < end) {
        /* Skip past records covering cur, then find where the next one starts. */
        uint64_t next = end;
        bool covered = false;
        for (int i = 0; i < RT_MAX_FILE_LOCKS; i++) {
            const RtFileLock *l = &g_file_locks[i];
            if (!l->in_use || l->dev != dev || l->ino != ino || l->end <= cur || l->start >= end) continue;
            if (l->start <= cur) { cur = l->end; covered = true; break; }
            if (l->start < next) next = l->start;
        }
        if (covered) continue;
        struct flock fl; memset(&fl, 0, sizeof(fl));
        fl.l_type = F_UNLCK;
        rt_set_lock_range(&fl, cur, next - cur);
        fcntl(fd, F_SETLK, &fl);
        cur = next;
    }
}

/* Close the parked descriptors of a file once it has no locks left. Caller holds g_file_locks_mu. */
static void rt_close_parked_locked(dev_t dev, ino_t ino) {
    if (rt_file_has_locks_locked(dev, ino)) return;
    for (int i = 0; i < RT_MAX_FILE_LOCKS; i++) {
        if (g_pending_closes[i].in_use && g_pending_closes[i].dev == dev && g_pending_closes[i].ino == ino) {
            /* Clear the mark first: once closed, the number can be reused by another thread's open. */
            if (g_pending_closes[i].fd < RT_MAX_HANDLE_FD) rt_set_fd_retired(g_pending_closes[i].fd, false);
            close(g_pending_closes[i].fd);
            g_pending_closes[i].in_use = false;
        }
    }
}

/* Close a file descriptor the way CloseHandle would: release only the locks taken through it, and
   park it instead of closing while other handles to the same file still hold locks. */
static int rt_close_fd(int fd) {
    struct stat st;
    if (fstat(fd, &st) != 0) return close(fd);
    pthread_mutex_lock(&g_file_locks_mu);
    bool released = false;
    for (int i = 0; i < RT_MAX_FILE_LOCKS; i++) {
        if (!g_file_locks[i].in_use || g_file_locks[i].fd != fd) continue;
        g_file_locks[i].in_use = false;
        released = true;
        rt_unlock_uncovered_locked(fd, st.st_dev, st.st_ino, g_file_locks[i].start, g_file_locks[i].end);
    }
    if (released) pthread_cond_broadcast(&g_file_locks_cv);
    int rc = 0;
    bool parked = false;
    if (fd < RT_MAX_HANDLE_FD && rt_file_has_locks_locked(st.st_dev, st.st_ino)) {
        for (int i = 0; i < RT_MAX_FILE_LOCKS; i++) {
            if (!g_pending_closes[i].in_use) {
                g_pending_closes[i].in_use = true; g_pending_closes[i].fd = fd;
                g_pending_closes[i].dev = st.st_dev; g_pending_closes[i].ino = st.st_ino;
                rt_set_fd_retired(fd, true); /* the handle is closed even though the fd stays open */
                parked = true;
                break;
            }
        }
    }
    /* shortcut: when the parking table is full the descriptor closes now and drops the file's locks; raise RT_MAX_FILE_LOCKS if apps hit this. */
    if (!parked) {
        rc = close(fd);
        rt_close_parked_locked(st.st_dev, st.st_ino);
    }
    pthread_mutex_unlock(&g_file_locks_mu);
    return rc;
}

/* The Windows console moves to a new line on "\r\n", a POSIX terminal on "\n" (its driver adds the
   "\r"), so console reads and writes on a terminal translate between the two. That covers the
   standard handles, CONIN$/CONOUT$ (/dev/tty) and duplicates of either. The answer for fds 0-2 is
   cached because they are used for nearly every console write. */
static int8_t g_std_fd_is_tty[3] = { -1, -1, -1 };
static bool rt_fd_is_tty(int fd) {
    if (fd < 0) return false;
    if (fd > 2) return isatty(fd) != 0;
    if (g_std_fd_is_tty[fd] < 0) g_std_fd_is_tty[fd] = isatty(fd) ? 1 : 0;
    return g_std_fd_is_tty[fd] == 1;
}

/* Read one line like the Windows console in line-input mode: return after a single read(), which
   a terminal in canonical mode ends at the newline, and end the line with "\r\n". One byte of the
   buffer is kept free for the "\r". */
static ssize_t rt_tty_read_line(int fd, char *buf, size_t len) {
    ssize_t n;
    do n = read(fd, buf, len > 1 ? len - 1 : len); while (n < 0 && errno == EINTR);
    if (len > 1 && n > 0 && buf[n - 1] == '\n' && (n == 1 || buf[n - 2] != '\r')) {
        buf[n - 1] = '\r';
        buf[n] = '\n';
        n++;
    }
    return n;
}

static bool rt_write_all(int fd, const char *buf, size_t len) {
    while (len > 0) {
        ssize_t n = write(fd, buf, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        buf += n; len -= (size_t)n;
    }
    return true;
}

/* Write to a terminal without doubled carriage returns. The terminal driver already turns "\n"
   into "\r\n", so a "\r" is dropped when the next byte of the same write is "\n" or when it comes
   right after a "\n" (the cursor is at the start of a line either way). The CRT writes the console
   one character at a time, in the order "\n", "\r", so the "after a newline" state carries over
   between writes. Any other "\r", such as one ending a progress line, is written at once. */
static pthread_mutex_t g_tty_out_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_tty_state_fd = -1;     /* the terminal the flag below describes */
static bool g_tty_after_lf = false; /* the last byte written was "\n" */

static bool rt_tty_write(int fd, const char *buf, size_t len) {
    char *tmp = (char*)malloc(len + 1);
    if (!tmp) { errno = ENOMEM; return false; }
    pthread_mutex_lock(&g_tty_out_mu);
    if (g_tty_state_fd != fd) {
        g_tty_state_fd = fd;
        g_tty_after_lf = false;
    }
    size_t j = 0;
    for (size_t i = 0; i < len; i++) {
        char ch = buf[i];
        if (ch == '\r' && (g_tty_after_lf || (i + 1 < len && buf[i + 1] == '\n'))) continue;
        tmp[j++] = ch;
        g_tty_after_lf = (ch == '\n');
    }
    bool ok = rt_write_all(fd, tmp, j);
    pthread_mutex_unlock(&g_tty_out_mu);
    free(tmp);
    return ok;
}

/* Dispatch CloseHandle for non-fd typed handles (file mappings and threads). */
typedef bool (*RtTypedCloser)(uint64_t h);
#define RT_MAX_TYPED_CLOSERS 16
static RtTypedCloser g_typed_closers[RT_MAX_TYPED_CLOSERS];
static int g_typed_closer_count = 0;
static pthread_mutex_t g_typed_closers_mu = PTHREAD_MUTEX_INITIALIZER;
static void rt_register_typed_closer(RtTypedCloser fn) {
    pthread_mutex_lock(&g_typed_closers_mu);
    bool known = false;
    for (int i = 0; i < g_typed_closer_count; i++) if (g_typed_closers[i] == fn) known = true;
    if (!known && g_typed_closer_count < RT_MAX_TYPED_CLOSERS) {
        g_typed_closers[g_typed_closer_count] = fn;
        __atomic_store_n(&g_typed_closer_count, g_typed_closer_count + 1, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&g_typed_closers_mu);
}
static bool rt_try_close_typed_handle(uint64_t h) {
    int n = __atomic_load_n(&g_typed_closer_count, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n; i++) if (g_typed_closers[i](h)) return true;
    return false;
}

/* HANDLE_FLAG_INHERIT of a descriptor handle is its close-on-exec flag: a child started with
   bInheritHandles gets the descriptors that don't have it. kernel32 handles start
   non-inheritable, as on Windows; C runtime descriptors start inheritable unless opened with
   _O_NOINHERIT, as msvcrt's do. */
static void rt_fd_set_inherit(int fd, bool inherit) {
    int fl = fcntl(fd, F_GETFD);
    if (fl >= 0) fcntl(fd, F_SETFD, inherit ? (fl & ~FD_CLOEXEC) : (fl | FD_CLOEXEC));
}
static bool rt_fd_inheritable(int fd) {
    int fl = fcntl(fd, F_GETFD);
    return fl >= 0 && !(fl & FD_CLOEXEC);
}

static int rt_handle_to_fd(uint64_t h) {
    if (h == RT_INVALID_HANDLE || h < RT_HANDLE_FD_OFFSET || h >= RT_HANDLE_FD_OFFSET + RT_MAX_HANDLE_FD) return -1;
    int fd = (int)(h - RT_HANDLE_FD_OFFSET);
    if (__atomic_load_n(&g_fd_retired[fd >> 3], __ATOMIC_ACQUIRE) & (1u << (fd & 7))) return -1;
    return fd;
}

static uint64_t rt_win_set_file_time(uint64_t h, const uint64_t *atime_ft, const uint64_t *mtime_ft) {
    int fd = rt_handle_to_fd(h);
    if (fd < 0) { g_last_error = 6; return 0; }
    struct timespec ts[2];
    if (atime_ft && *atime_ft >= 116444736000000000ULL) {
        uint64_t u = *atime_ft - 116444736000000000ULL;
        ts[0].tv_sec = (time_t)(u / 10000000ULL);
        ts[0].tv_nsec = (long)((u % 10000000ULL) * 100ULL);
    } else { ts[0].tv_sec = 0; ts[0].tv_nsec = UTIME_OMIT; }
    if (mtime_ft && *mtime_ft >= 116444736000000000ULL) {
        uint64_t u = *mtime_ft - 116444736000000000ULL;
        ts[1].tv_sec = (time_t)(u / 10000000ULL);
        ts[1].tv_nsec = (long)((u % 10000000ULL) * 100ULL);
    } else { ts[1].tv_sec = 0; ts[1].tv_nsec = UTIME_OMIT; }
    if (futimens(fd, ts) != 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
    return 1;
}

typedef struct { bool in_use; int fd; dev_t dev; ino_t ino; uint32_t access; uint32_t share; } RtOpenFile;
static RtOpenFile g_open_files[RT_MAX_OPEN_FILES];
static pthread_mutex_t g_open_files_mu = PTHREAD_MUTEX_INITIALIZER;

static bool rt_share_conflicts(const RtOpenFile *existing, uint32_t new_access, uint32_t new_share) {
    bool ex_r = (existing->access & 0x80000000u) != 0;
    bool ex_w = (existing->access & 0x40000000u) != 0;
    bool nw_r = (new_access & 0x80000000u) != 0;
    bool nw_w = (new_access & 0x40000000u) != 0;
    if (nw_r && !(existing->share & 1u)) return true;
    if (nw_w && !(existing->share & 2u)) return true;
    if (ex_r && !(new_share & 1u)) return true;
    if (ex_w && !(new_share & 2u)) return true;
    return false;
}

static uint64_t rt_win_get_std_handle(int32_t kind) {
    if (kind == -10) return g_std_handles[0];
    if (kind == -11) return g_std_handles[1];
    if (kind == -12) return g_std_handles[2];
    return RT_INVALID_HANDLE;
}

static uint64_t rt_win_set_std_handle(int32_t kind, uint64_t h) {
    if (kind == -10) { g_std_handles[0] = h; return 1; }
    if (kind == -11) { g_std_handles[1] = h; return 1; }
    if (kind == -12) { g_std_handles[2] = h; return 1; }
    return 0;
}

/* Console and null device names, which Windows resolves in any folder. */
static const char *rt_device_path(const char *path) {
    const char *base = path;
    for (const char *p = path; *p; p++) if (*p == '\\' || *p == '/' || *p == ':') base = p + 1;
    if (strcasecmp(base, "NUL") == 0) return "/dev/null";
    if (strcasecmp(base, "CON") == 0 || strcasecmp(base, "CONIN$") == 0 || strcasecmp(base, "CONOUT$") == 0) return "/dev/tty";
    return NULL;
}

/* ENOENT means ERROR_FILE_NOT_FOUND when the folder exists, ERROR_PATH_NOT_FOUND when not. */
static uint32_t rt_enoent_error(const char *host_path) {
    char parent[2048];
    snprintf(parent, sizeof(parent), "%s", host_path);
    char *slash = strrchr(parent, '/');
    if (!slash) return 2;
    if (slash == parent) slash[1] = '\0'; else *slash = '\0';
    struct stat st;
    return (stat(parent, &st) == 0 && S_ISDIR(st.st_mode)) ? 2u : 3u;
}

/* fattr is CreateFile's dwFlagsAndAttributes: FILE_FLAG_BACKUP_SEMANTICS (0x02000000) is needed
   to open a directory, FILE_FLAG_OPEN_REPARSE_POINT (0x00200000) opens a symbolic link itself,
   FILE_FLAG_DELETE_ON_CLOSE (0x04000000) deletes the file with its last handle, and
   FILE_ATTRIBUTE_READONLY (1) creates a read-only file. */
static uint64_t rt_win_create_file_ex(const char *path, uint32_t access, uint32_t share_mode, uint32_t disposition, uint32_t fattr) {
    if (!path) { g_last_error = 87; return RT_INVALID_HANDLE; }
    if (rt_is_path_sep(path[0]) && rt_is_path_sep(path[1]) && path[2] == '.' && rt_is_path_sep(path[3])
        && strncasecmp(path + 4, "pipe", 4) == 0 && rt_is_path_sep(path[8])) {
        if (g_rt_pipe_open_hook) return g_rt_pipe_open_hook(path, access);
        g_last_error = 2;
        return RT_INVALID_HANDLE;
    }
    /* Generic and specific rights both grant data access: GENERIC_READ, GENERIC_ALL or
       FILE_READ_DATA read; GENERIC_WRITE, GENERIC_ALL or FILE_WRITE_DATA write; FILE_APPEND_DATA
       on its own writes at the end of the file. */
    bool want_read = (access & (0x80000000u | 0x10000000u | 0x0001u)) != 0;
    bool want_write = (access & (0x40000000u | 0x10000000u | 0x0002u)) != 0;
    bool want_append = (access & 0x0004u) != 0;
    bool writes = want_write || want_append;
    /* The share-mode check below only needs to know about reading and writing. */
    uint32_t data_access = (want_read ? 0x80000000u : 0u) | (writes ? 0x40000000u : 0u);
    int flags = (want_read && writes) ? O_RDWR : writes ? O_WRONLY : O_RDONLY;
    if (want_append && !want_write) flags |= O_APPEND;

    switch (disposition) {
    case 1: flags |= O_CREAT | O_EXCL; break;
    case 2: flags |= O_CREAT | O_TRUNC; break;
    case 3: break;
    case 4: flags |= O_CREAT; break;
    case 5: flags |= O_TRUNC; break;
    default: g_last_error = 87; return RT_INVALID_HANDLE;
    }

    const char *device = rt_device_path(path);
    if (device) {
        int dfd = open(device, (flags & O_ACCMODE) | O_NOCTTY | O_CLOEXEC);
        if (dfd < 0) { g_last_error = (errno == ENXIO) ? 6u : rt_errno_to_win32(errno); return RT_INVALID_HANDLE; }
        g_last_error = 0;
        return RT_HANDLE_FD_OFFSET + (uint64_t)dfd;
    }

    char mapped[2048];
    if (!rt_map_win_path(path, mapped, sizeof(mapped))) return RT_INVALID_HANDLE;

    pthread_mutex_lock(&g_open_files_mu);
    struct stat pre_st;
    bool existed = (stat(mapped, &pre_st) == 0);
    if (existed) {
        for (int i = 0; i < RT_MAX_OPEN_FILES; i++) {
            if (g_open_files[i].in_use && g_open_files[i].dev == pre_st.st_dev && g_open_files[i].ino == pre_st.st_ino) {
                if (rt_share_conflicts(&g_open_files[i], data_access, share_mode)) {
                    pthread_mutex_unlock(&g_open_files_mu);
                    g_last_error = 32;
                    return RT_INVALID_HANDLE;
                }
            }
        }
    }

    int fd;
    mode_t create_mode = (fattr & 1u) ? 0444 : 0644;
    struct stat link_st;
    bool open_link = (fattr & 0x00200000u) && lstat(mapped, &link_st) == 0 && S_ISLNK(link_st.st_mode);
    if (open_link) {
#ifdef __APPLE__
        fd = open(mapped, O_SYMLINK | O_RDONLY);
#else
        fd = open(mapped, O_PATH | O_NOFOLLOW);
#endif
    } else if (disposition == 2 || disposition == 4) {
        /* CREATE_ALWAYS and OPEN_ALWAYS: O_EXCL tells atomically whether this call created the
           file, even when another process creates it at the same time. */
        for (;;) {
            fd = open(mapped, (flags & ~O_TRUNC) | O_EXCL, create_mode);
            if (fd >= 0 || errno != EEXIST) { existed = false; break; }
            fd = open(mapped, flags & ~O_CREAT, create_mode);
            if (fd >= 0 || errno != ENOENT) { existed = true; break; }
            /* Deleted between the two calls: try creating it again. */
        }
    } else {
        fd = open(mapped, flags, create_mode);
#ifndef __APPLE__
        /* No data access asked for (attributes only): an unreadable file still opens. */
        if (fd < 0 && errno == EACCES && !want_read && !writes && !(flags & O_CREAT)) fd = open(mapped, O_PATH);
#endif
    }
    if (fd < 0) {
        int saved = errno;
        pthread_mutex_unlock(&g_open_files_mu);
        g_last_error = (saved == ENOENT) ? rt_enoent_error(mapped) : rt_errno_to_win32(saved);
        return RT_INVALID_HANDLE;
    }

    rt_fd_set_inherit(fd, false);
    struct stat post_st;
    bool have_st = fstat(fd, &post_st) == 0;
    if (have_st && !open_link && S_ISDIR(post_st.st_mode) && !(fattr & 0x02000000u)) {
        close(fd);
        pthread_mutex_unlock(&g_open_files_mu);
        g_last_error = 5; /* a directory needs FILE_FLAG_BACKUP_SEMANTICS */
        return RT_INVALID_HANDLE;
    }
    if (fattr & 0x04000000u) rt_set_delete_on_close(fd, mapped);
    if (have_st) {
        for (int i = 0; i < RT_MAX_OPEN_FILES; i++) {
            if (!g_open_files[i].in_use) {
                g_open_files[i].in_use = true; g_open_files[i].fd = fd;
                g_open_files[i].dev = post_st.st_dev; g_open_files[i].ino = post_st.st_ino;
                g_open_files[i].access = data_access; g_open_files[i].share = share_mode;
                break;
            }
        }
    }
    pthread_mutex_unlock(&g_open_files_mu);
    /* CREATE_ALWAYS and OPEN_ALWAYS report whether the file was already there. */
    g_last_error = ((disposition == 2 || disposition == 4) && existed) ? 183u : 0u;
    return RT_HANDLE_FD_OFFSET + (uint64_t)fd;
}

/* Runtime callers open directories as well as files. */
static uint64_t rt_win_create_file_a(const char *path, uint32_t access, uint32_t share_mode, uint32_t disposition) {
    return rt_win_create_file_ex(path, access, share_mode, disposition, 0x02000000u);
}

static uint64_t rt_win_create_file_ex_w(const uint16_t *wpath, uint32_t access, uint32_t share_mode, uint32_t disposition, uint32_t fattr) {
    char utf8[2048];
    if (!wpath) { g_last_error = 87; return RT_INVALID_HANDLE; }
    if (!rt_utf16_to_utf8(wpath, utf8, sizeof(utf8))) { g_last_error = 206; return RT_INVALID_HANDLE; }
    return rt_win_create_file_ex(utf8, access, share_mode, disposition, fattr);
}

static uint64_t rt_win_create_file_w(const uint16_t *wpath, uint32_t access, uint32_t share_mode, uint32_t disposition) {
    return rt_win_create_file_ex_w(wpath, access, share_mode, disposition, 0x02000000u);
}

/* An OVERLAPPED operation that completed at once: Internal (status) and InternalHigh (bytes). */
static void rt_ov_done(int fd, void *ov, uint64_t status, uint64_t bytes) {
    memcpy((uint8_t*)ov + 8, &bytes, 8);
    memcpy(ov, &status, 8);
    if (g_rt_ov_complete_hook) g_rt_ov_complete_hook(fd, ov);
}

static uint64_t rt_win_write_file(uint64_t h, const void *buf, uint32_t len, uint32_t *written, void *ov) {
    int fd = rt_handle_to_fd(h);
    if (fd < 0) { g_last_error = 6; return 0; }
    ssize_t n;
    if (ov) {
        uint32_t off_lo = 0, off_hi = 0;
        memcpy(&off_lo, (const uint8_t*)ov + 16, 4);
        memcpy(&off_hi, (const uint8_t*)ov + 20, 4);
        off_t off = (off_t)(((uint64_t)off_hi << 32) | off_lo);
        /* A handle with FILE_APPEND_DATA but not FILE_WRITE_DATA (opened with O_APPEND) always
           writes at the end on Windows, whatever the offset. pwrite ignores O_APPEND on Darwin. */
        int fl = fcntl(fd, F_GETFL);
        n = (fl >= 0 && (fl & O_APPEND)) ? write(fd, buf, (size_t)len) : pwrite(fd, buf, (size_t)len, off);
        if (n < 0 && errno == ESPIPE) n = write(fd, buf, (size_t)len); /* pipes and sockets have no offset */
        if (n >= 0) rt_ov_done(fd, ov, 0, (uint64_t)n);
    } else if (rt_fd_is_tty(fd)) {
        n = rt_tty_write(fd, (const char*)buf, (size_t)len) ? (ssize_t)len : -1;
    } else {
        n = write(fd, buf, (size_t)len);
    }
    if (n < 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
    if (written) *written = (uint32_t)n;
    return 1;
}

static uint64_t rt_win_read_file(uint64_t h, void *buf, uint32_t len, uint32_t *got, void *ov) {
    int fd = rt_handle_to_fd(h);
    if (fd < 0) { g_last_error = 6; return 0; }
    ssize_t n;
    if (ov) {
        uint32_t off_lo = 0, off_hi = 0;
        memcpy(&off_lo, (const uint8_t*)ov + 16, 4);
        memcpy(&off_hi, (const uint8_t*)ov + 20, 4);
        off_t off = (off_t)(((uint64_t)off_hi << 32) | off_lo);
        if (len > 0 && g_rt_async_read_hook && g_rt_async_read_hook(fd, buf, len, ov)) { g_last_error = 997; return 0; } /* ERROR_IO_PENDING */
        n = pread(fd, buf, (size_t)len, off);
        bool seekable = true;
        if (n < 0 && errno == ESPIPE) { seekable = false; n = read(fd, buf, (size_t)len); } /* pipes and sockets have no offset */
        if (n == 0 && len > 0 && seekable) {
            /* A read at or past the end through an OVERLAPPED fails with ERROR_HANDLE_EOF. */
            rt_ov_done(fd, ov, 0xC0000011ULL, 0); /* STATUS_END_OF_FILE */
            if (got) *got = 0;
            g_last_error = 38;
            return 0;
        }
        if (len > 0 && rt_is_win_pipe(fd) && (n == 0 || (n < 0 && errno == ECONNRESET))) {
            /* The writer is gone: the read fails at once, so no completion packet is queued. */
            rt_ov_done(fd, ov, 0xC000014BULL, 0); /* STATUS_PIPE_BROKEN */
            g_last_error = 109;
            return 0;
        }
        if (n >= 0) rt_ov_done(fd, ov, 0, (uint64_t)n);
    } else if (rt_fd_is_tty(fd)) {
        n = rt_tty_read_line(fd, (char*)buf, (size_t)len);
    } else {
        n = read(fd, buf, (size_t)len);
    }
    if (rt_is_win_pipe(fd) && len > 0 && (n == 0 || (n < 0 && errno == ECONNRESET))) { g_last_error = 109; return 0; }
    if (n < 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
    if (got) *got = (uint32_t)n;
    return 1;
}

static uint64_t rt_win_close_handle(uint64_t h) {
    if (h == RT_INVALID_HANDLE || h == 0) { g_last_error = 6; return 0; }
    if (rt_try_close_typed_handle(h)) return 1;
    int fd = rt_handle_to_fd(h);
    if (fd < 0) { g_last_error = 6; return 0; }
    if (fd <= 2) return 1;
    pthread_mutex_lock(&g_open_files_mu);
    for (int i = 0; i < RT_MAX_OPEN_FILES; i++) {
        if (g_open_files[i].in_use && g_open_files[i].fd == fd) { g_open_files[i].in_use = false; break; }
    }
    pthread_mutex_unlock(&g_open_files_mu);
    rt_mark_win_pipe(fd, false);
    rt_fd_iocp_forget(fd);
    rt_delete_on_close(fd);
    if (rt_close_fd(fd) != 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
    return 1;
}

static uint64_t rt_win_duplicate_handle(uint64_t src, uint64_t *dst_out) {
    int fd = rt_handle_to_fd(src);
    if (fd < 0 || !dst_out) { g_last_error = 6; return 0; }
    int nfd = fcntl(fd, F_DUPFD_CLOEXEC, 0); /* bInheritHandle decides, after the call */
    if (nfd < 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
    /* The duplicate names the same file, so it shares its completion port association.
       shortcut: a duplicate made before CreateIoCompletionPort doesn't share it; track open file
       identities across duplicates if an app associates a handle after duplicating it. */
    if (fd < 4096 && nfd < 4096 && g_fd_iocp_port[fd]) {
        if (g_rt_iocp_retain_hook) g_rt_iocp_retain_hook(g_fd_iocp_port[fd]);
        g_fd_iocp_port[nfd] = g_fd_iocp_port[fd]; g_fd_iocp_key[nfd] = g_fd_iocp_key[fd]; g_fd_iocp_modes[nfd] = g_fd_iocp_modes[fd];
    }
    pthread_mutex_lock(&g_open_files_mu);
    for (int i = 0; i < RT_MAX_OPEN_FILES; i++) {
        if (g_open_files[i].in_use && g_open_files[i].fd == fd) {
            for (int j = 0; j < RT_MAX_OPEN_FILES; j++) {
                if (!g_open_files[j].in_use) {
                    g_open_files[j] = g_open_files[i];
                    g_open_files[j].fd = nfd;
                    break;
                }
            }
            break;
        }
    }
    pthread_mutex_unlock(&g_open_files_mu);
    rt_mark_win_pipe(nfd, rt_is_win_pipe(fd));
    rt_dup_delete_on_close(fd, nfd);
    *dst_out = RT_HANDLE_FD_OFFSET + (uint64_t)nfd;
    return 1;
}

static uint64_t rt_win_get_file_size(uint64_t h, uint32_t *high_out) {
    int fd = rt_handle_to_fd(h); struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0) { g_last_error = (fd < 0) ? 6 : rt_errno_to_win32(errno); return 0xFFFFFFFFULL; }
    uint64_t sz = (uint64_t)st.st_size;
    if (high_out) *high_out = (uint32_t)(sz >> 32);
    return (uint64_t)(uint32_t)sz;
}

static uint64_t rt_win_get_file_size_ex(uint64_t h, int64_t *size_out) {
    int fd = rt_handle_to_fd(h); struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0) { g_last_error = (fd < 0) ? 6 : rt_errno_to_win32(errno); return 0; }
    if (size_out) *size_out = (int64_t)st.st_size;
    return 1;
}

static uint64_t rt_win_set_file_pointer(uint64_t h, int32_t dist_low, int32_t *dist_high, uint32_t method) {
    int fd = rt_handle_to_fd(h);
    if (fd < 0) { g_last_error = 6; return 0xFFFFFFFFULL; }
    int64_t off = dist_high ? (((int64_t)*dist_high << 32) | (uint32_t)dist_low) : (int64_t)dist_low;
    int whence = (method == 1) ? SEEK_CUR : (method == 2) ? SEEK_END : SEEK_SET;
    off_t res = lseek(fd, (off_t)off, whence);
    if (res < 0) { g_last_error = rt_errno_to_win32(errno); return 0xFFFFFFFFULL; }
    if (dist_high) *dist_high = (int32_t)((uint64_t)res >> 32);
    return (uint64_t)(uint32_t)res;
}

static uint64_t rt_win_set_file_pointer_ex(uint64_t h, int64_t dist, int64_t *new_pos, uint32_t method) {
    int fd = rt_handle_to_fd(h);
    if (fd < 0) { g_last_error = 6; return 0; }
    int whence = (method == 1) ? SEEK_CUR : (method == 2) ? SEEK_END : SEEK_SET;
    off_t res = lseek(fd, (off_t)dist, whence);
    if (res < 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
    if (new_pos) *new_pos = (int64_t)res;
    return 1;
}

static uint64_t rt_win_set_end_of_file(uint64_t h) {
    int fd = rt_handle_to_fd(h);
    if (fd < 0) { g_last_error = 6; return 0; }
    off_t pos = lseek(fd, 0, SEEK_CUR);
    if (pos < 0 || ftruncate(fd, pos) != 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
    return 1;
}

static uint64_t rt_win_delete_file_a(const char *path) {
    char mapped[2048];
    if (!rt_map_win_path(path, mapped, sizeof(mapped))) return 0;
    struct stat lst;
    /* Windows refuses to delete read-only files and directories. */
    if (lstat(mapped, &lst) == 0 && (S_ISDIR(lst.st_mode) || (S_ISREG(lst.st_mode) && !(lst.st_mode & S_IWUSR)))) { g_last_error = 5; return 0; }
    if (unlink(mapped) != 0) { g_last_error = (errno == ENOENT) ? rt_enoent_error(mapped) : rt_errno_to_win32(errno); return 0; }
    return 1;
}

static uint64_t rt_win_delete_file_w(const uint16_t *wpath) {
    char utf8[2048];
    if (!rt_utf16_to_utf8(wpath, utf8, sizeof(utf8))) { g_last_error = 206; return 0; }
    return rt_win_delete_file_a(utf8);
}

static uint64_t rt_win_create_directory_a(const char *path) {
    char mapped[2048];
    if (!rt_map_win_path(path, mapped, sizeof(mapped))) return 0;
    if (mkdir(mapped, 0755) != 0) { g_last_error = (errno == EEXIST) ? 183u : rt_errno_to_win32(errno); return 0; }
    return 1;
}

static uint64_t rt_win_create_directory_w(const uint16_t *wpath) {
    char utf8[2048];
    if (!rt_utf16_to_utf8(wpath, utf8, sizeof(utf8))) { g_last_error = 206; return 0; }
    return rt_win_create_directory_a(utf8);
}

static uint64_t rt_win_flush_file_buffers(uint64_t h) {
    int fd = rt_handle_to_fd(h);
    if (fd < 0) { g_last_error = 6; return 0; }
    if (fsync(fd) != 0 && errno != EINVAL) { g_last_error = rt_errno_to_win32(errno); return 0; }
    return 1;
}

/* GetFileType. A directory and a symbolic link opened itself (FILE_FLAG_OPEN_REPARSE_POINT)
   are on disk too. FILE_TYPE_UNKNOWN for a valid handle sets NO_ERROR, as on Windows. */
static uint64_t rt_win_get_file_type(uint64_t h) {
    int fd = rt_handle_to_fd(h); struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0) { g_last_error = 6; return 0; } /* ERROR_INVALID_HANDLE */
    if (S_ISREG(st.st_mode) || S_ISDIR(st.st_mode) || S_ISLNK(st.st_mode) || S_ISBLK(st.st_mode)) return 1;
    if (S_ISCHR(st.st_mode)) return 2;
    if (S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode)) return 3; /* FILE_TYPE_PIPE, as Windows reports sockets */
    g_last_error = 0;
    return 0;
}

/* Copy a UTF-8 string into a UTF-16 buffer with the Win32 length convention: the length without
   the terminator on success, the size needed (with the terminator) when the buffer is too small. */
static uint64_t rt_return_utf16(const char *s, uint32_t cap, uint16_t *buf) {
    size_t need = rt_utf8_to_utf16_n(s, -1, NULL, 0);
    if (!buf || cap < need) return (uint64_t)need;
    rt_utf8_to_utf16_n(s, -1, buf, cap);
    return (uint64_t)(need > 0 ? need - 1 : 0);
}

static uint64_t rt_win_get_full_path_name_w(const uint16_t *wname, uint32_t cap, uint16_t *buf, uint64_t *file_part) {
    char utf8[2048], full[2048];
    if (!rt_utf16_to_utf8(wname, utf8, sizeof(utf8))) { g_last_error = 206; return 0; }
    if (!rt_win_full_path(utf8, full, sizeof(full))) return 0;
    uint64_t r = rt_return_utf16(full, cap, buf);
    if (file_part && buf && r < cap) {
        uint16_t *last = buf;
        for (uint16_t *p = buf; *p; p++) if (*p == '\\') last = p + 1;
        *file_part = *last ? (uint64_t)(uintptr_t)last : 0;
    }
    return r;
}

/* The host temp folder ($TMPDIR, or /tmp), in Windows form with the trailing backslash. */
static uint64_t rt_win_get_temp_path_w(uint32_t cap, uint16_t *buf) {
    const char *host_tmp = getenv("TMPDIR");
    if (!host_tmp || host_tmp[0] != '/') host_tmp = "/tmp";
    char win_tmp[2048];
    if (!rt_host_to_win_path(host_tmp, win_tmp, sizeof(win_tmp) - 1)) { g_last_error = 206; return 0; }
    size_t n = strlen(win_tmp);
    if (win_tmp[n - 1] != '\\') { win_tmp[n] = '\\'; win_tmp[n + 1] = '\0'; }
    return rt_return_utf16(win_tmp, cap, buf);
}

static uint64_t rt_win_lock_file_ex(uint64_t h, uint32_t flags, uint32_t len_lo, uint32_t len_hi, const void *ov) {
    int fd = rt_handle_to_fd(h);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0) { g_last_error = 6; return 0; }
    uint64_t start = 0;
    if (ov) {
        uint32_t off_lo = 0, off_hi = 0;
        memcpy(&off_lo, (const uint8_t*)ov + 16, 4);
        memcpy(&off_hi, (const uint8_t*)ov + 20, 4);
        start = ((uint64_t)off_hi << 32) | off_lo;
    }
    if (start > (uint64_t)INT64_MAX) { g_last_error = 87; return 0; }
    uint64_t len = ((uint64_t)len_hi << 32) | len_lo;
    uint64_t end = (len == 0 || start > UINT64_MAX - len) ? UINT64_MAX : (start + len);
    bool excl = (flags & 2u) != 0;
    bool fail_now = (flags & 1u) != 0; /* LOCKFILE_FAIL_IMMEDIATELY */

    pthread_mutex_lock(&g_file_locks_mu);
    /* POSIX never blocks a process on its own locks, so conflicts with other handles in this
       process are checked here. Without LOCKFILE_FAIL_IMMEDIATELY, Windows waits for them. */
    for (;;) {
        bool conflict = false;
        for (int i = 0; i < RT_MAX_FILE_LOCKS && !conflict; i++) {
            conflict = g_file_locks[i].in_use && g_file_locks[i].dev == st.st_dev && g_file_locks[i].ino == st.st_ino
                && g_file_locks[i].fd != fd && g_file_locks[i].start < end && start < g_file_locks[i].end
                && (excl || g_file_locks[i].exclusive);
        }
        if (!conflict) break;
        if (fail_now) {
            pthread_mutex_unlock(&g_file_locks_mu);
            g_last_error = 33; /* ERROR_LOCK_VIOLATION */
            return 0;
        }
        pthread_cond_wait(&g_file_locks_cv, &g_file_locks_mu);
    }
    /* Record the lock before asking the kernel, so other threads queue behind it while this one
       may block on another process. The mutex is released for that wait. */
    int slot = -1;
    for (int i = 0; i < RT_MAX_FILE_LOCKS; i++) if (!g_file_locks[i].in_use) { slot = i; break; }
    if (slot < 0) { pthread_mutex_unlock(&g_file_locks_mu); g_last_error = 1450; return 0; } /* ERROR_NO_SYSTEM_RESOURCES */
    g_file_locks[slot].in_use = true; g_file_locks[slot].fd = fd;
    g_file_locks[slot].dev = st.st_dev; g_file_locks[slot].ino = st.st_ino;
    g_file_locks[slot].start = start; g_file_locks[slot].end = end; g_file_locks[slot].exclusive = excl;
    pthread_mutex_unlock(&g_file_locks_mu);

    struct flock fl; memset(&fl, 0, sizeof(fl));
    /* Windows takes exclusive locks through read-only handles too, but a POSIX write lock needs
       a writable descriptor. A read-only handle takes a read lock: this process's handles still
       see the exclusive range through g_file_locks, other processes are kept from write locks. */
    int acc = fcntl(fd, F_GETFL);
    fl.l_type = (excl && acc >= 0 && (acc & O_ACCMODE) != O_RDONLY) ? F_WRLCK : F_RDLCK;
    rt_set_lock_range(&fl, start, len);
    int rc;
    do rc = fcntl(fd, fail_now ? F_SETLK : F_SETLKW, &fl); while (rc != 0 && errno == EINTR);
    if (rc != 0) {
        int err = errno;
        pthread_mutex_lock(&g_file_locks_mu);
        g_file_locks[slot].in_use = false;
        pthread_cond_broadcast(&g_file_locks_cv);
        rt_close_parked_locked(st.st_dev, st.st_ino);
        pthread_mutex_unlock(&g_file_locks_mu);
        g_last_error = (err == EAGAIN || err == EACCES || err == EDEADLK) ? 33u : rt_errno_to_win32(err);
        return 0;
    }
    return 1;
}

static uint64_t rt_win_unlock_file_ex(uint64_t h, uint32_t len_lo, uint32_t len_hi, const void *ov) {
    int fd = rt_handle_to_fd(h);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0) return 0;
    uint64_t start = 0;
    if (ov) {
        uint32_t off_lo = 0, off_hi = 0;
        memcpy(&off_lo, (const uint8_t*)ov + 16, 4);
        memcpy(&off_hi, (const uint8_t*)ov + 20, 4);
        start = ((uint64_t)off_hi << 32) | off_lo;
    }
    uint64_t len = ((uint64_t)len_hi << 32) | len_lo;
    uint64_t end = (len == 0 || start > UINT64_MAX - len) ? UINT64_MAX : (start + len);
    pthread_mutex_lock(&g_file_locks_mu);
    for (int i = 0; i < RT_MAX_FILE_LOCKS; i++) {
        if (g_file_locks[i].in_use && g_file_locks[i].fd == fd && g_file_locks[i].start == start && g_file_locks[i].end == end) {
            g_file_locks[i].in_use = false;
            break;
        }
    }
    rt_unlock_uncovered_locked(fd, st.st_dev, st.st_ino, start, end);
    pthread_cond_broadcast(&g_file_locks_cv);
    rt_close_parked_locked(st.st_dev, st.st_ino);
    pthread_mutex_unlock(&g_file_locks_mu);
    return 1;
}

"#;

pub const GLUE_FILE_MAPPING_C: &str = r#"
#define RT_HANDLE_MAP_OFFSET 0x200000ULL
#define RT_MAX_FILE_MAPS 64
/* Pagefile-backed mappings (no file) are POSIX shared memory objects, so every view of one
   mapping sees the same pages. Named ones keep their shm name ("/rt<uid><hash>"), which lets
   other converted processes open them; unnamed ones are unlinked at once. */
/* access: the FILE_MAP_* rights of the handle (all of them unless OpenFileMapping asked for less).
   shortcut: a named mapping's name lives as long as this process has a handle to it; another
   process keeps its own handles and views, but once this process closes its last handle the name
   is gone for processes that open it later. Count users in the shared object itself if
   converted apps need a name to outlive its creator. */
typedef struct { bool in_use; int fd; uint32_t prot; uint32_t access; size_t size; char name[256]; char shm[40]; } RtFileMap;
/* prot: the PAGE_* it was mapped with; exec: mapped with FILE_MAP_EXECUTE */
typedef struct { void *addr; size_t len; uint32_t prot; bool exec; } RtMapView;
static RtFileMap g_file_maps[RT_MAX_FILE_MAPS];
static RtMapView g_map_views[128];
static pthread_mutex_t g_maps_mu = PTHREAD_MUTEX_INITIALIZER;
/* HANDLE_FLAG_INHERIT (1) and HANDLE_FLAG_PROTECT_FROM_CLOSE (2) of each mapping handle, set
   from SECURITY_ATTRIBUTES.bInheritHandle and SetHandleInformation. */
static uint8_t g_map_handle_flags[RT_MAX_FILE_MAPS];

/* The inheritable mappings for a child: "ROSETTOST_INHERITED_MAPS=idx:fd:size:prot:access;..."
   in env (empty when there are none) and their descriptors in fds. With `only`, just the
   mappings among its `nonly` handles. Returns the count. */
static int rt_map_inherit_list(char *env, size_t cap, int *fds, int max, const uint64_t *only, int nonly) {
    int n = 0;
    size_t len = 0;
    env[0] = '\0';
    pthread_mutex_lock(&g_maps_mu);
    for (size_t i = 0; i < RT_MAX_FILE_MAPS && n < max; i++) {
        if (!g_file_maps[i].in_use || g_file_maps[i].fd < 0 || !(g_map_handle_flags[i] & 1u)) continue;
        if (only) {
            bool listed = false;
            for (int k = 0; k < nonly && !listed; k++) listed = only[k] == RT_HANDLE_MAP_OFFSET + i;
            if (!listed) continue;
        }
        int w = snprintf(env + len, cap - len, "%s%zu:%d:%llu:%u:%u", n ? ";" : "ROSETTOST_INHERITED_MAPS=", i,
                         g_file_maps[i].fd, (unsigned long long)g_file_maps[i].size, g_file_maps[i].prot, g_file_maps[i].access);
        if (w < 0 || (size_t)w >= cap - len) break;
        len += (size_t)w;
        fds[n++] = g_file_maps[i].fd;
    }
    pthread_mutex_unlock(&g_maps_mu);
    if (n == 0) env[0] = '\0';
    return n;
}

/* The inherit flag of a mapping handle CreateFileMapping or OpenFileMapping returned. */
static void rt_map_set_inherit(uint64_t h, bool inherit) {
    if (h < RT_HANDLE_MAP_OFFSET || h >= RT_HANDLE_MAP_OFFSET + RT_MAX_FILE_MAPS) return;
    pthread_mutex_lock(&g_maps_mu);
    g_map_handle_flags[h - RT_HANDLE_MAP_OFFSET] = inherit ? 1u : 0u;
    pthread_mutex_unlock(&g_maps_mu);
}

/* bInheritHandle of the SECURITY_ATTRIBUTES (x64 layout) a mapping was created with. */
static void rt_map_inherit_from_sa(uint64_t h, uint64_t sa) {
    uint32_t inherit = 0;
    if (sa) memcpy(&inherit, (const void *)(uintptr_t)(sa + 16u), 4);
    rt_map_set_inherit(h, inherit != 0);
}

static bool rt_close_file_map_handle(uint64_t h);
/* A child started with inheritable mappings finds them at the same handle values. */
__attribute__((constructor)) static void rt_map_inherit_init(void) {
    const char *v = getenv("ROSETTOST_INHERITED_MAPS");
    if (!v || !*v) return;
    /* A child created suspended is still waiting to become the program that takes them. */
    if (getenv("ROSETTOST_SUSPENDED_EXEC")) return;
    while (*v) {
        unsigned long idx, size, prot, access;
        long fd;
        char *end;
        idx = strtoul(v, &end, 10); if (*end != ':') break;
        fd = strtol(end + 1, &end, 10); if (*end != ':') break;
        size = strtoul(end + 1, &end, 10); if (*end != ':') break;
        prot = strtoul(end + 1, &end, 10); if (*end != ':') break;
        access = strtoul(end + 1, &end, 10);
        if (idx < RT_MAX_FILE_MAPS && fd >= 0 && fcntl((int)fd, F_GETFD) != -1 && !g_file_maps[idx].in_use) {
            fcntl((int)fd, F_SETFD, FD_CLOEXEC);
            g_file_maps[idx].in_use = true;
            g_file_maps[idx].fd = (int)fd;
            g_file_maps[idx].size = (size_t)size;
            g_file_maps[idx].prot = (uint32_t)prot;
            g_file_maps[idx].access = (uint32_t)access;
            g_file_maps[idx].name[0] = '\0';
            g_file_maps[idx].shm[0] = '\0';
            g_map_handle_flags[idx] = 1u;
        }
        if (*end != ';') break;
        v = end + 1;
    }
    unsetenv("ROSETTOST_INHERITED_MAPS");
    rt_register_typed_closer(rt_close_file_map_handle);
}

static bool rt_close_file_map_handle(uint64_t h) {
    if (h < RT_HANDLE_MAP_OFFSET || h >= RT_HANDLE_MAP_OFFSET + RT_MAX_FILE_MAPS) return false;
    size_t idx = (size_t)(h - RT_HANDLE_MAP_OFFSET);
    pthread_mutex_lock(&g_maps_mu);
    bool ok = g_file_maps[idx].in_use;
    if (ok) {
        if (g_file_maps[idx].fd >= 0) rt_close_fd(g_file_maps[idx].fd);
        g_map_handle_flags[idx] = 0;
        g_file_maps[idx].in_use = false;
        g_file_maps[idx].fd = -1;
        if (g_file_maps[idx].shm[0]) {
            bool last = true;
            for (size_t i = 0; i < RT_MAX_FILE_MAPS; i++)
                if (g_file_maps[i].in_use && strcmp(g_file_maps[i].shm, g_file_maps[idx].shm) == 0) last = false;
            if (last) shm_unlink(g_file_maps[idx].shm);
            g_file_maps[idx].shm[0] = '\0';
        }
        g_file_maps[idx].name[0] = '\0';
    }
    pthread_mutex_unlock(&g_maps_mu);
    return ok;
}

static void rt_map_shm_name(const char *name, char *out, size_t cap) {
    uint64_t h = 1469598103934665603ULL;
    for (const char *p = name; *p; p++) { h ^= (uint8_t)*p; h *= 1099511628211ULL; }
    snprintf(out, cap, "/rt%x-%016llx", (unsigned)getuid() & 0xFFFFu, (unsigned long long)h);
}

static uint64_t rt_map_add_locked(int fd, uint32_t prot, size_t size, const char *name, const char *shm) {
    for (size_t i = 0; i < RT_MAX_FILE_MAPS; i++) {
        if (!g_file_maps[i].in_use) {
            g_file_maps[i].in_use = true;
            g_file_maps[i].fd = fd;
            g_file_maps[i].prot = prot;
            g_file_maps[i].size = size;
            g_file_maps[i].access = 0xF001Fu;
            snprintf(g_file_maps[i].name, sizeof(g_file_maps[i].name), "%s", name ? name : "");
            snprintf(g_file_maps[i].shm, sizeof(g_file_maps[i].shm), "%s", shm ? shm : "");
            return RT_HANDLE_MAP_OFFSET + i;
        }
    }
    g_last_error = 8;
    return 0;
}

/* A second handle to a named mapping this process already has, or 0. */
static uint64_t rt_map_find_named_locked(const char *name) {
    for (size_t i = 0; i < RT_MAX_FILE_MAPS; i++) {
        if (g_file_maps[i].in_use && g_file_maps[i].name[0] && strcmp(g_file_maps[i].name, name) == 0) {
            int fd = dup(g_file_maps[i].fd);
            if (fd < 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
            uint64_t h = rt_map_add_locked(fd, g_file_maps[i].prot, g_file_maps[i].size, name, g_file_maps[i].shm);
            if (!h) close(fd);
            return h;
        }
    }
    return 0;
}

static const char *rt_map_strip_ns(const char *name) {
    if (name && (strncmp(name, "Local\\", 6) == 0)) return name + 6;
    return name;
}

static uint64_t rt_win_create_file_mapping(uint64_t hfile, uint32_t fl_protect, uint32_t max_hi, uint32_t max_lo);
static uint64_t rt_win_create_file_mapping_ex(uint64_t hfile, uint32_t fl_protect, uint32_t max_hi, uint32_t max_lo, const char *name) {
    name = rt_map_strip_ns(name);
    if (name && !*name) name = NULL;
    size_t req_size = (size_t)(((uint64_t)max_hi << 32) | max_lo);
    if (name) {
        rt_register_typed_closer(rt_close_file_map_handle);
        pthread_mutex_lock(&g_maps_mu);
        uint64_t h = rt_map_find_named_locked(name);
        pthread_mutex_unlock(&g_maps_mu);
        if (h) { g_last_error = 183; return h; } /* ERROR_ALREADY_EXISTS */
    }
    if (hfile != RT_INVALID_HANDLE || !name) {
        uint64_t h = rt_win_create_file_mapping(hfile, fl_protect, max_hi, max_lo);
        if (h && name) {
            pthread_mutex_lock(&g_maps_mu);
            snprintf(g_file_maps[h - RT_HANDLE_MAP_OFFSET].name, sizeof(g_file_maps[0].name), "%s", name);
            pthread_mutex_unlock(&g_maps_mu);
        }
        if (h) g_last_error = 0;
        return h;
    }
    char shm[40];
    rt_map_shm_name(name, shm, sizeof(shm));
    bool existed = false;
    /* The owner execute bit marks a section made with a PAGE_EXECUTE_* protection, so a process
       that opens it by name knows whether FILE_MAP_EXECUTE views are allowed. */
    int fd = shm_open(shm, O_RDWR | O_CREAT | O_EXCL, rt_protect_is_executable(fl_protect) ? 0700 : 0600);
    if (fd < 0 && errno == EEXIST) { existed = true; fd = shm_open(shm, O_RDWR, 0600); }
    if (fd < 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    struct stat st;
    if (existed && fstat(fd, &st) == 0) req_size = (size_t)st.st_size;
    else if (req_size == 0 || ftruncate(fd, (off_t)req_size) != 0) {
        close(fd); shm_unlink(shm); g_last_error = req_size == 0 ? 87u : rt_errno_to_win32(errno); return 0;
    }
    rt_register_typed_closer(rt_close_file_map_handle);
    pthread_mutex_lock(&g_maps_mu);
    uint64_t h = rt_map_add_locked(fd, fl_protect, req_size, name, shm);
    pthread_mutex_unlock(&g_maps_mu);
    if (!h) { close(fd); if (!existed) shm_unlink(shm); return 0; }
    g_last_error = existed ? 183u : 0u;
    return h;
}

/* OpenFileMapping: a mapping of this process, or a pagefile-backed one another process made. */
static uint64_t rt_win_open_file_mapping(uint32_t access, const char *name) {
    name = rt_map_strip_ns(name);
    if (!name || !*name) { g_last_error = 87; return 0; }
    rt_register_typed_closer(rt_close_file_map_handle);
    pthread_mutex_lock(&g_maps_mu);
    uint64_t h = rt_map_find_named_locked(name);
    if (h) g_file_maps[h - RT_HANDLE_MAP_OFFSET].access = access;
    pthread_mutex_unlock(&g_maps_mu);
    if (h) return h;
    char shm[40];
    rt_map_shm_name(name, shm, sizeof(shm));
    int fd = shm_open(shm, O_RDWR, 0600);
    if (fd < 0) { g_last_error = (errno == ENOENT) ? 2u : rt_errno_to_win32(errno); return 0; }
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    struct stat st;
    bool have_st = fstat(fd, &st) == 0;
    size_t size = have_st ? (size_t)st.st_size : 0;
    /* shortcut: only the creator's execute right crosses processes (see the owner execute bit in
       rt_win_create_file_mapping_ex); a read-only section opens as read-write. Store the whole
       protection in the object if an app relies on a read-only section refusing write views. */
    uint32_t prot = have_st && (st.st_mode & S_IXUSR) ? 0x40u : 0x04u;
    pthread_mutex_lock(&g_maps_mu);
    h = rt_map_add_locked(fd, prot, size, name, shm);
    if (h) g_file_maps[h - RT_HANDLE_MAP_OFFSET].access = access;
    pthread_mutex_unlock(&g_maps_mu);
    if (!h) close(fd);
    return h;
}

static uint64_t rt_win_create_file_mapping(uint64_t hfile, uint32_t fl_protect, uint32_t max_hi, uint32_t max_lo) {
    rt_register_typed_closer(rt_close_file_map_handle);
    int owned_fd = -1;
    size_t req_size = (size_t)(((uint64_t)max_hi << 32) | max_lo);
    if (hfile == RT_INVALID_HANDLE) {
        /* An unnamed pagefile-backed section: shared memory unlinked at once. */
        if (req_size == 0) { g_last_error = 87; return 0; }
        char shm[40];
        static uint32_t serial = 0;
        snprintf(shm, sizeof(shm), "/rta%x-%x-%x", (unsigned)getpid(), __atomic_add_fetch(&serial, 1, __ATOMIC_RELAXED), (unsigned)(rt_monotonic_ns() & 0xFFFFFu));
        owned_fd = shm_open(shm, O_RDWR | O_CREAT | O_EXCL, 0600);
        if (owned_fd < 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
        shm_unlink(shm);
        fcntl(owned_fd, F_SETFD, FD_CLOEXEC);
        if (ftruncate(owned_fd, (off_t)req_size) != 0) { close(owned_fd); g_last_error = rt_errno_to_win32(errno); return 0; }
    } else {
        int src_fd = rt_handle_to_fd(hfile);
        if (src_fd < 0) { g_last_error = 6; return 0; }
        owned_fd = dup(src_fd);
        if (owned_fd < 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
        struct stat st;
        if (fstat(owned_fd, &st) == 0) {
            bool writable = (fl_protect == 0x04u || fl_protect == 0x40u);
            if (writable && req_size > (size_t)st.st_size) {
                if (ftruncate(owned_fd, (off_t)req_size) != 0) {
                    close(owned_fd); g_last_error = rt_errno_to_win32(errno); return 0;
                }
            } else if (req_size == 0) {
                req_size = (size_t)st.st_size;
            }
        }
    }
    pthread_mutex_lock(&g_maps_mu);
    for (size_t i = 0; i < RT_MAX_FILE_MAPS; i++) {
        if (!g_file_maps[i].in_use) {
            g_file_maps[i].in_use = true;
            g_file_maps[i].fd = owned_fd;
            g_file_maps[i].prot = fl_protect;
            g_file_maps[i].access = 0xF001Fu;
            g_file_maps[i].size = req_size;
            pthread_mutex_unlock(&g_maps_mu);
            return RT_HANDLE_MAP_OFFSET + i;
        }
    }
    pthread_mutex_unlock(&g_maps_mu);
    if (owned_fd >= 0) close(owned_fd);
    g_last_error = 8;
    return 0;
}

static uint64_t rt_win_map_view_of_file(uint64_t hmap, uint32_t access, uint32_t off_hi, uint32_t off_lo, size_t len) {
    if (hmap < RT_HANDLE_MAP_OFFSET || hmap >= RT_HANDLE_MAP_OFFSET + RT_MAX_FILE_MAPS) { g_last_error = 6; return 0; }
    size_t idx = (size_t)(hmap - RT_HANDLE_MAP_OFFSET);
    pthread_mutex_lock(&g_maps_mu);
    if (!g_file_maps[idx].in_use) { pthread_mutex_unlock(&g_maps_mu); g_last_error = 6; return 0; }
    int fd = g_file_maps[idx].fd;
    size_t map_sz = g_file_maps[idx].size;
    uint32_t sec_prot = g_file_maps[idx].prot & 0xFFu, granted = g_file_maps[idx].access;
    pthread_mutex_unlock(&g_maps_mu);

    uint64_t off = ((uint64_t)off_hi << 32) | off_lo;
    /* The view needs both the section's protection and the handle's rights. */
    bool wants_write = (access & 2u) != 0 && (access & 0xF001Fu) != 0x1u;
    bool section_writable = sec_prot == 0x04u || sec_prot == 0x40u;
    bool handle_writes = (granted & 2u) != 0, handle_reads = (granted & 6u) != 0;
    if ((wants_write && (!section_writable || !handle_writes)) || (!wants_write && !handle_reads)) { g_last_error = 5; return 0; }
    /* FILE_MAP_EXECUTE (0x20) needs a section made with a PAGE_EXECUTE_* protection. The dynamic
       code policy leaves such views alone, so code a program writes into one and calls ends at
       the explanation in rt_report_exec_view. */
    bool exec_view = (access & 0x20u) != 0;
    if (exec_view && !rt_protect_is_executable(sec_prot)) { g_last_error = 5; return 0; }
    if (off % 0x10000u) { g_last_error = 1132; return 0; } /* ERROR_MAPPED_ALIGNMENT */
    /* A view may not reach past the section: the pages beyond a shared memory object fault. */
    if (map_sz && (off >= map_sz || (len && len > map_sz - off))) { g_last_error = 5; return 0; }
    if (len == 0) {
        if (map_sz > off) len = map_sz - (size_t)off;
        else if (fd >= 0) { struct stat st; if (fstat(fd, &st) == 0 && (uint64_t)st.st_size > off) len = (size_t)((uint64_t)st.st_size - off); }
    }
    if (len == 0) len = 4096;
    /* Only a view requested with exactly FILE_MAP_COPY is copy-on-write. FILE_MAP_ALL_ACCESS
       (0xF001F) also has bit 0 set, but its writes must reach the file. FILE_MAP_EXECUTE and the
       high flag bits don't change that. */
    bool is_copy = (access & 0xF001Fu) == 0x1u;
    bool is_write = (access & 2u) != 0;
    int prot = PROT_READ | ((is_write || is_copy) ? PROT_WRITE : 0);
    int flags = (fd < 0) ? (MAP_PRIVATE | MAP_ANON) : (is_copy ? MAP_PRIVATE : MAP_SHARED);
    /* A view is only handed out with a slot to record it, so UnmapViewOfFile can find it. The
       slot is reserved with a placeholder address until the mapping exists. */
    static char reserved_view;
    int slot = -1;
    pthread_mutex_lock(&g_maps_mu);
    for (int i = 0; i < 128; i++) if (!g_map_views[i].addr) { slot = i; g_map_views[i].addr = &reserved_view; g_map_views[i].len = 0; break; }
    pthread_mutex_unlock(&g_maps_mu);
    if (slot < 0) { g_last_error = 8; return 0; }
    #define RT_VIEW_SLOT_FREE() do { pthread_mutex_lock(&g_maps_mu); g_map_views[slot].addr = NULL; pthread_mutex_unlock(&g_maps_mu); } while (0)
#ifdef RT_ARCH_X86
    /* The host maps whole host pages (16 KiB on Apple Silicon), so the view reserves all of them
       and no other allocation can share one. */
    size_t hp = (size_t)sysconf(_SC_PAGESIZE);
    size_t span = (len + hp - 1u) & ~(hp - 1u);
    uint32_t view_va = rt_x86_pages_alloc(span, hp > 0x10000u ? (uint32_t)hp : 0x10000u, 0x40000u);
    if (!view_va) { RT_VIEW_SLOT_FREE(); g_last_error = 8; return 0; }
    void *p = mmap(g_x86_mem + view_va, len, prot, flags | MAP_FIXED, fd, (off_t)off);
    if (p == MAP_FAILED) { int e = errno; rt_x86_pages_free(view_va, span); RT_VIEW_SLOT_FREE(); g_last_error = rt_errno_to_win32(e); return 0; }
    len = span;
#else
    void *p = mmap(NULL, len, prot, flags, fd, (off_t)off);
    if (p == MAP_FAILED) { int e = errno; RT_VIEW_SLOT_FREE(); g_last_error = rt_errno_to_win32(e); return 0; }
#endif
    #undef RT_VIEW_SLOT_FREE
    pthread_mutex_lock(&g_maps_mu);
    g_map_views[slot].addr = p;
    g_map_views[slot].len = len;
    g_map_views[slot].prot = is_copy ? 0x08u : is_write ? 0x04u : 0x02u; /* WRITECOPY, READWRITE, READONLY */
    g_map_views[slot].exec = exec_view;
    pthread_mutex_unlock(&g_maps_mu);
    return (uint64_t)(uintptr_t)p;
}

/* A call into a view mapped with FILE_MAP_EXECUTE: code the program wrote while running. An x86
   guest calls a guest address, and the views are recorded by their host address in the arena. */
static bool rt_report_exec_view(uint64_t addr, char *msg, size_t cap) {
    bool hit = false;
#ifdef RT_ARCH_X86
    if (addr >= RT_X86_ARENA_SIZE) return false;
    uint64_t host = (uint64_t)(uintptr_t)(g_x86_mem + addr);
#else
    uint64_t host = addr;
#endif
    pthread_mutex_lock(&g_maps_mu);
    for (int i = 0; i < 128 && !hit; i++)
        hit = g_map_views[i].addr && g_map_views[i].exec && host >= (uint64_t)(uintptr_t)g_map_views[i].addr &&
              host < (uint64_t)(uintptr_t)g_map_views[i].addr + g_map_views[i].len;
    pthread_mutex_unlock(&g_maps_mu);
    if (hit) rt_generated_code_msg(addr, msg, cap);
    return hit;
}
__attribute__((constructor)) static void rt_file_mapping_glue_init(void) { g_rt_foreign_code_hooks[1] = rt_report_exec_view; }

/* The protection a view was mapped with, for a page in one; 0 for a page in none. Called with
   g_vmaps_mu held: g_maps_mu nests inside it. */
static uint32_t rt_map_view_prot(uintptr_t a) {
    uint32_t prot = 0;
    pthread_mutex_lock(&g_maps_mu);
    for (int i = 0; i < 128 && !prot; i++) {
        uintptr_t b = (uintptr_t)g_map_views[i].addr;
        if (b && g_map_views[i].len && a >= b && a < b + g_map_views[i].len) prot = g_map_views[i].prot;
    }
    pthread_mutex_unlock(&g_maps_mu);
    return prot;
}

static uint64_t rt_win_unmap_view_of_file(void *addr) {
    if (!addr) { g_last_error = 487; return 0; } /* ERROR_INVALID_ADDRESS; free slots hold NULL */
    pthread_mutex_lock(&g_maps_mu);
    for (int i = 0; i < 128; i++) {
        if (g_map_views[i].addr == addr) {
            size_t len = g_map_views[i].len;
            g_map_views[i].addr = NULL;
            pthread_mutex_unlock(&g_maps_mu);
#ifdef RT_ARCH_X86
            rt_x86_pages_free(rt_x86_va_of(addr), len); /* puts fresh arena pages back */
            return 1;
#else
            return (munmap(addr, len) == 0) ? 1ULL : 0ULL;
#endif
        }
    }
    pthread_mutex_unlock(&g_maps_mu);
    return 0;
}

static uint64_t rt_win_flush_view_of_file(void *addr, size_t len) {
    if (!addr) { g_last_error = 87; return 0; }
    if (len == 0) {
        pthread_mutex_lock(&g_maps_mu);
        for (int i = 0; i < 128; i++) if (g_map_views[i].addr == addr) { len = g_map_views[i].len; break; }
        pthread_mutex_unlock(&g_maps_mu);
    }
    if (len == 0) len = 4096;
    if (msync(addr, len, MS_SYNC) != 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
    return 1;
}
"#;

pub const GLUE_CONSOLE_C: &str = r#"
#include <termios.h>

/* SetConsoleMode on a terminal changes its termios flags: ENABLE_PROCESSED_INPUT is ISIG,
   ENABLE_LINE_INPUT is ICANON and ENABLE_ECHO_INPUT is ECHO. The terminal's original settings
   are restored when the process ends. */
#define RT_CONSOLE_INPUT_BITS 0x3FFu  /* every defined input mode flag */
#define RT_CONSOLE_OUTPUT_BITS 0x1Fu  /* every defined output mode flag */
static pthread_mutex_t g_tty_mode_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_tty_restore_fd = -1;
static struct termios g_tty_orig;

static void rt_tty_restore(void) {
    if (g_tty_restore_fd >= 0) tcsetattr(g_tty_restore_fd, TCSANOW, &g_tty_orig);
}

static void rt_tty_restore_on_signal(int sig) {
    rt_tty_restore();
    signal(sig, SIG_DFL);
    raise(sig);
}

/* Save the terminal's settings once, before the first change. Caller holds g_tty_mode_mu. */
static void rt_tty_save_locked(int fd) {
    if (g_tty_restore_fd >= 0) return;
    int keep = fcntl(fd, F_DUPFD_CLOEXEC, 3); /* survives CloseHandle of the handle passed in */
    if (keep < 0 || tcgetattr(keep, &g_tty_orig) != 0) { if (keep >= 0) close(keep); return; }
    g_tty_restore_fd = keep;
    g_rt_exit_hook = rt_tty_restore;
    atexit(rt_tty_restore);
    const int sigs[] = { SIGINT, SIGTERM, SIGHUP, SIGQUIT };
    for (size_t i = 0; i < sizeof(sigs) / sizeof(sigs[0]); i++) {
        struct sigaction old;
        if (sigaction(sigs[i], NULL, &old) == 0 && old.sa_handler == SIG_DFL) signal(sigs[i], rt_tty_restore_on_signal);
    }
}

static bool rt_console_is_input(int fd) {
    int fl = fcntl(fd, F_GETFL);
    return (fd == 0) || (fl >= 0 && (fl & O_ACCMODE) == O_RDONLY);
}

static uint64_t rt_win_get_console_mode(uint64_t h, uint32_t *mode_out) {
    /* A terminal is the console. Reporting it lets the CRT and apps read and write it through
       ReadConsoleW/WriteConsoleW, which handle Unicode and line input like conhost. Pipes and
       files are not consoles. */
    int fd = rt_handle_to_fd(h);
    if (fd < 0 || !isatty(fd)) { g_last_error = 6; return 0; }
    uint32_t mode = 0x7u; /* output: processed output, wrap at end of line, VT sequences */
    if (rt_console_is_input(fd)) {
        /* Input: insert and quick-edit, extended flags, auto position, plus what termios says. */
        mode = 0x1E0u;
        struct termios t;
        if (tcgetattr(fd, &t) == 0) {
            if (t.c_lflag & ISIG) mode |= 0x1u;
            if (t.c_lflag & ICANON) mode |= 0x2u;
            if (t.c_lflag & ECHO) mode |= 0x4u;
        }
    }
    if (mode_out) *mode_out = mode;
    return 1;
}

static uint64_t rt_win_set_console_mode(uint64_t h, uint32_t mode) {
    int fd = rt_handle_to_fd(h);
    if (fd < 0 || !isatty(fd)) { g_last_error = 6; return 0; }
    if (!rt_console_is_input(fd)) {
        if (mode & ~RT_CONSOLE_OUTPUT_BITS) { g_last_error = 87; return 0; }
        return 1; /* the terminal already processes output and VT sequences */
    }
    /* Like conhost, echo needs line input. Window, mouse, insert, quick-edit and VT input flags
       are accepted: a terminal already sends VT input and the rest only affect conhost's UI. */
    if ((mode & ~RT_CONSOLE_INPUT_BITS) || ((mode & 0x4u) && !(mode & 0x2u))) { g_last_error = 87; return 0; }
    pthread_mutex_lock(&g_tty_mode_mu);
    struct termios t;
    bool ok = tcgetattr(fd, &t) == 0;
    if (ok) {
        rt_tty_save_locked(fd);
        t.c_lflag = (t.c_lflag & ~(tcflag_t)(ISIG | ICANON | ECHO))
            | ((mode & 0x1u) ? ISIG : 0) | ((mode & 0x2u) ? ICANON : 0) | ((mode & 0x4u) ? ECHO : 0);
        if (!(mode & 0x2u)) { t.c_cc[VMIN] = 1; t.c_cc[VTIME] = 0; } /* return each key as it comes */
        ok = tcsetattr(fd, TCSANOW, &t) == 0;
    }
    int err = errno;
    pthread_mutex_unlock(&g_tty_mode_mu);
    if (!ok) { g_last_error = rt_errno_to_win32(err); return 0; }
    return 1;
}

static uint64_t rt_win_get_console_sbi(uint64_t h, void *buf) {
    int fd = rt_handle_to_fd(h);
    if (fd < 0 || !buf || !isatty(fd)) return 0;
    memset(buf, 0, 22);
    struct winsize ws;
    int16_t cols = 80, rows = 24;
    if (ioctl(fd, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0) {
        cols = (int16_t)ws.ws_col; rows = (int16_t)ws.ws_row;
    }
    int16_t right = cols - 1, bottom = rows - 1;
    memcpy((uint8_t*)buf + 0, &cols, 2);
    memcpy((uint8_t*)buf + 2, &rows, 2);
    memcpy((uint8_t*)buf + 14, &right, 2);
    memcpy((uint8_t*)buf + 16, &bottom, 2);
    memcpy((uint8_t*)buf + 18, &cols, 2);
    memcpy((uint8_t*)buf + 20, &rows, 2);
    return 1;
}

static uint64_t rt_win_write_console_w(uint64_t h, const uint16_t *wbuf, uint32_t nchars, uint32_t *written) {
    int fd = rt_handle_to_fd(h);
    if (fd < 0) { g_last_error = 6; return 0; }
    size_t cap = (size_t)nchars * 4 + 4;
    char *utf8 = (char*)malloc(cap);
    if (!utf8) { g_last_error = 8; return 0; }
    size_t ulen = 0;
    rt_utf16_to_utf8_n(wbuf, (int)nchars, utf8, cap, &ulen);
    bool ok = isatty(fd) ? rt_tty_write(fd, utf8, ulen) : rt_write_all(fd, utf8, ulen);
    int err = errno;
    free(utf8);
    if (!ok) { g_last_error = rt_errno_to_win32(err); return 0; }
    if (written) *written = nchars;
    return 1;
}

/* UTF-16 units of the last console read that did not fit the caller's buffer, such as the second
   half of a surrogate pair read with a one-WCHAR buffer. The next read on that descriptor gets them first. */
static pthread_mutex_t g_con_pending_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_con_pending_fd = -1;
static uint16_t g_con_pending[8];
static size_t g_con_pending_len = 0;

static uint64_t rt_win_read_console_w(uint64_t h, uint16_t *wbuf, uint32_t max_chars, uint32_t *read_out) {
    int fd = rt_handle_to_fd(h);
    if (fd < 0) { g_last_error = 6; return 0; }
    if (!wbuf || max_chars == 0) { g_last_error = 87; return 0; }
    pthread_mutex_lock(&g_con_pending_mu);
    if (g_con_pending_len > 0 && g_con_pending_fd == fd) {
        size_t k = g_con_pending_len < max_chars ? g_con_pending_len : max_chars;
        memcpy(wbuf, g_con_pending, k * 2);
        memmove(g_con_pending, g_con_pending + k, (g_con_pending_len - k) * 2);
        g_con_pending_len -= k;
        pthread_mutex_unlock(&g_con_pending_mu);
        if (read_out) *read_out = (uint32_t)k;
        return 1;
    }
    pthread_mutex_unlock(&g_con_pending_mu);
    /* Room for a UTF-8 sequence cut at the end of the buffer to be completed below. */
    char *tmp = (char*)malloc((size_t)max_chars + 4);
    if (!tmp) { g_last_error = 8; return 0; }
    ssize_t n;
    if (isatty(fd)) {
        n = rt_tty_read_line(fd, tmp, max_chars);
    } else {
        do n = read(fd, tmp, max_chars); while (n < 0 && errno == EINTR);
    }
    if (n < 0) { g_last_error = rt_errno_to_win32(errno); free(tmp); return 0; }
    /* A line longer than the buffer stays queued in the terminal for the next call, but a
       multi-byte character split at the cut is finished now so it converts as one character. */
    if (n > 0) {
        ssize_t lead = n - 1;
        while (lead > 0 && n - lead < 4 && ((uint8_t)tmp[lead] & 0xC0u) == 0x80u) lead--;
        uint8_t b = (uint8_t)tmp[lead];
        ssize_t need = (b >= 0xF0u) ? 4 : (b >= 0xE0u) ? 3 : (b >= 0xC0u) ? 2 : 1;
        while (n - lead < need) {
            ssize_t m = read(fd, tmp + n, (size_t)(need - (n - lead)));
            if (m < 0 && errno == EINTR) continue;
            if (m <= 0) break;
            n += m;
        }
    }
    /* At most one UTF-16 unit per byte, so n units always hold the whole conversion. */
    uint16_t *wtmp = (uint16_t*)malloc(((size_t)n + 1) * 2);
    if (!wtmp) { free(tmp); g_last_error = 8; return 0; }
    size_t wlen = rt_utf8_to_utf16_n(tmp, (int)n, wtmp, (size_t)n + 1);
    free(tmp);
    size_t k = wlen < max_chars ? wlen : max_chars;
    memcpy(wbuf, wtmp, k * 2);
    if (wlen > k) {
        pthread_mutex_lock(&g_con_pending_mu);
        size_t rest = wlen - k;
        if (rest > sizeof(g_con_pending) / 2) rest = sizeof(g_con_pending) / 2;
        memcpy(g_con_pending, wtmp + k, rest * 2);
        g_con_pending_len = rest;
        g_con_pending_fd = fd;
        pthread_mutex_unlock(&g_con_pending_mu);
    }
    free(wtmp);
    if (read_out) *read_out = (uint32_t)k;
    return 1;
}
"#;

pub const GLUE_HEAP_C: &str = r#"
#define RT_MAX_VMAPS 256
static pthread_mutex_t g_vmaps_mu = PTHREAD_MUTEX_INITIALIZER;

/* Prefix each HeapAlloc block with its 16-byte aligned header so HeapSize is O(1) and exact. */
typedef struct { uint64_t magic; size_t size; } RtHeapHdr;
#define RT_HEAP_MAGIC 0x524F534548445231ULL

static uint64_t rt_win_heap_alloc(uint32_t flags, size_t size) {
    if (size > SIZE_MAX - sizeof(RtHeapHdr) - 1) { g_last_error = 8; return 0; }
    size_t total = sizeof(RtHeapHdr) + (size ? size : 1);
    RtHeapHdr *h = (RtHeapHdr*)((flags & 0x08u) ? calloc(1, total) : malloc(total));
    if (!h) { g_last_error = 8; return 0; }
    h->magic = RT_HEAP_MAGIC;
    h->size = size;
    return (uint64_t)(uintptr_t)(h + 1);
}

static uint64_t rt_win_heap_realloc(uint32_t flags, void *ptr, size_t size) {
    if (!ptr) return rt_win_heap_alloc(flags, size);
    if (size > SIZE_MAX - sizeof(RtHeapHdr) - 1) { g_last_error = 8; return 0; }
    RtHeapHdr *old_h = ((RtHeapHdr*)ptr) - 1;
    size_t old_sz = (old_h->magic == RT_HEAP_MAGIC) ? old_h->size : 0;
    if (flags & 0x10u) { /* HEAP_REALLOC_IN_PLACE_ONLY */
        if (size <= old_sz) { old_h->size = size; return (uint64_t)(uintptr_t)ptr; }
        g_last_error = 8;
        return 0;
    }
    RtHeapHdr *nh = (RtHeapHdr*)realloc(old_h, sizeof(RtHeapHdr) + (size ? size : 1));
    if (!nh) { g_last_error = 8; return 0; }
    if ((flags & 0x08u) && size > old_sz) memset((uint8_t*)(nh + 1) + old_sz, 0, size - old_sz);
    nh->magic = RT_HEAP_MAGIC;
    nh->size = size;
    return (uint64_t)(uintptr_t)(nh + 1);
}

static uint64_t rt_win_heap_free(void *ptr) {
    if (!ptr) return 1;
    RtHeapHdr *h = ((RtHeapHdr*)ptr) - 1;
    if (h->magic == RT_HEAP_MAGIC) { h->magic = 0; free(h); } else { free(ptr); }
    return 1;
}

static uint64_t rt_win_heap_size(void *ptr) {
    if (!ptr) return ~0ULL;
    RtHeapHdr *h = ((RtHeapHdr*)ptr) - 1;
    return (h->magic == RT_HEAP_MAGIC) ? (uint64_t)h->size : ~0ULL;
}

/* Virtual memory keeps a logical protection for every 4 KiB Windows page: VirtualAlloc regions
   record theirs (0 = reserved), and pages elsewhere (the image, stacks, mapped views) that
   VirtualProtect changed are kept in a hash table, the rest being read-write. Each host page then
   gets the most permissive protection among the Windows pages on it, so a request that covers
   only part of a 16 KiB Mac page never takes write access from its neighbours.
   shortcut: on a 16 KiB host page, a 4 KiB page made read-only stays writable while another page
   on the same host page is writable (reported protections stay exact); use 4 KiB host pages or
   fault-and-check emulation if an app relies on the trap. Execute rights map to read access:
   translated code never runs from these pages. */
#define RT_GPAGE ((uintptr_t)4096u)

static int rt_page_prot(uint32_t protect, bool *ok) {
    *ok = true;
    switch (protect & 0xFFu) {
    case 0x01: return PROT_NONE;                 /* PAGE_NOACCESS */
    case 0x02: case 0x10: case 0x20: return PROT_READ; /* READONLY, EXECUTE, EXECUTE_READ */
    case 0x04: case 0x08: case 0x40: case 0x80: return PROT_READ | PROT_WRITE; /* READWRITE, WRITECOPY, EXECUTE_READWRITE/WRITECOPY */
    default: *ok = false; return PROT_NONE;
    }
}

static uintptr_t rt_host_page(void) {
    uintptr_t p = (uintptr_t)sysconf(_SC_PAGESIZE);
    return p < RT_GPAGE ? RT_GPAGE : p;
}

/* A VirtualAlloc region: len is its size in 4 KiB pages, as Windows reports it; map_len rounds
   the host mapping up to whole host pages, and the tail past len belongs to no region. */
typedef struct { void *addr; size_t len, map_len; uint32_t alloc_protect; uint32_t *pages; } RtVmapEx; /* pages: per 4 KiB */
static uint32_t rt_logical_prot_locked(uintptr_t gpage);
static RtVmapEx g_vregions[RT_MAX_VMAPS];

/* The region whose host mapping holds a; *tail says a is past the region's own pages. */
static RtVmapEx *rt_vmapping_locked(uintptr_t a, bool *tail) {
    for (int i = 0; i < RT_MAX_VMAPS; i++) {
        uintptr_t b = (uintptr_t)g_vregions[i].addr;
        if (b && a >= b && a < b + g_vregions[i].map_len) { *tail = a >= b + g_vregions[i].len; return &g_vregions[i]; }
    }
    *tail = false;
    return NULL;
}

static RtVmapEx *rt_vregion_locked(uintptr_t a) {
    bool tail;
    RtVmapEx *r = rt_vmapping_locked(a, &tail);
    return tail ? NULL : r;
}

static bool rt_vregion_add_locked(void *p, size_t len, size_t map_len, uint32_t protect) {
    for (int i = 0; i < RT_MAX_VMAPS; i++) {
        if (!g_vregions[i].addr) {
            uint32_t *pages = (uint32_t*)calloc(len / RT_GPAGE + 1, sizeof(uint32_t));
            if (!pages) return false;
            g_vregions[i].addr = p; g_vregions[i].len = len; g_vregions[i].map_len = map_len; g_vregions[i].alloc_protect = protect; g_vregions[i].pages = pages;
            return true;
        }
    }
    return false;
}

/* Protections VirtualProtect set on pages outside VirtualAlloc regions (open addressing). */
typedef struct { uintptr_t page; uint32_t prot; } RtProtRec;
static RtProtRec *g_prot_recs = NULL;
static size_t g_prot_cap = 0, g_prot_count = 0;

static RtProtRec *rt_prot_find_locked(uintptr_t page, bool insert) {
    if (insert && (g_prot_count + 1) * 2 > g_prot_cap) {
        size_t ncap = g_prot_cap ? g_prot_cap * 2 : 1024;
        RtProtRec *n = (RtProtRec*)calloc(ncap, sizeof(RtProtRec));
        if (!n) return NULL;
        for (size_t i = 0; i < g_prot_cap; i++) {
            if (!g_prot_recs[i].page) continue;
            size_t j = (g_prot_recs[i].page / RT_GPAGE) & (ncap - 1);
            while (n[j].page) j = (j + 1) & (ncap - 1);
            n[j] = g_prot_recs[i];
        }
        free(g_prot_recs);
        g_prot_recs = n; g_prot_cap = ncap;
    }
    if (!g_prot_cap) return NULL;
    size_t j = (page / RT_GPAGE) & (g_prot_cap - 1);
    while (g_prot_recs[j].page && g_prot_recs[j].page != page) j = (j + 1) & (g_prot_cap - 1);
    if (g_prot_recs[j].page == page) return &g_prot_recs[j];
    if (!insert) return NULL;
    g_prot_recs[j].page = page;
    g_prot_count++;
    return &g_prot_recs[j];
}

/* The logical protection of a 4 KiB page: 0 for reserved region pages. */
static uint32_t rt_logical_prot_locked(uintptr_t gpage) {
    bool tail;
    RtVmapEx *r = rt_vmapping_locked(gpage, &tail);
    if (r) return tail ? 0 : r->pages[(gpage - (uintptr_t)r->addr) / RT_GPAGE];
    RtProtRec *e = rt_prot_find_locked(gpage, false);
    if (e) return e->prot;
#if defined(RT_HANDLE_MAP_OFFSET)
    uint32_t vp = rt_map_view_prot(gpage); /* a file view VirtualProtect hasn't touched */
    if (vp) return vp;
#endif
    return 0x04u;
}

static bool rt_set_logical_prot_locked(uintptr_t gpage, uint32_t prot) {
    RtVmapEx *r = rt_vregion_locked(gpage);
    if (r) { r->pages[(gpage - (uintptr_t)r->addr) / RT_GPAGE] = prot; return true; }
    RtProtRec *e = rt_prot_find_locked(gpage, true);
    if (!e) { g_last_error = 8; return false; }
    e->prot = prot;
    return true;
}

/* Give every host page that overlaps [lo, hi) the most permissive protection of its pages. On
   failure *fail (when set) is the host page that failed: the pages below it were changed. */
static bool rt_apply_host_prot_upto_locked(uintptr_t lo, uintptr_t hi, uintptr_t *fail) {
    const uintptr_t hp = rt_host_page();
    for (uintptr_t h = lo & ~(hp - 1); h < hi; h += hp) {
        if (fail) *fail = h;
        int rank = 0;
        for (uintptr_t g = h; g < h + hp; g += RT_GPAGE) {
            uint32_t lp = rt_logical_prot_locked(g);
            bool ok;
            int p = lp ? rt_page_prot(lp, &ok) : PROT_NONE;
            int r = p == (PROT_READ | PROT_WRITE) ? 2 : p == PROT_READ ? 1 : 0;
            if (r > rank) rank = r;
        }
        int prot = rank == 2 ? (PROT_READ | PROT_WRITE) : rank == 1 ? PROT_READ : PROT_NONE;
        if (mprotect((void*)h, hp, prot) != 0) { g_last_error = (errno == ENOMEM) ? 487u : rt_errno_to_win32(errno); return false; }
    }
    return true;
}
static bool rt_apply_host_prot_locked(uintptr_t lo, uintptr_t hi) { return rt_apply_host_prot_upto_locked(lo, hi, NULL); }

/* Commit [lo, hi) (4 KiB aligned) inside a region with the given protection. */
static bool rt_vcommit_locked(uintptr_t lo, uintptr_t hi, uint32_t protect) {
    for (uintptr_t a = lo; a < hi; a += RT_GPAGE) rt_set_logical_prot_locked(a, protect & 0xFFu);
    return rt_apply_host_prot_locked(lo, hi);
}

static uint64_t rt_win_virtual_alloc(void *addr, size_t size, uint32_t type, uint32_t protect) {
    const uintptr_t hp = rt_host_page();
    const uintptr_t granularity = 0x10000u; /* reservations start on 64 KB boundaries */
    bool reserve = (type & 0x2000u) != 0;   /* MEM_RESERVE */
    bool commit = (type & 0x1000u) != 0;    /* MEM_COMMIT */
    bool reset = (type & 0x80000u) != 0;    /* MEM_RESET */
    bool ok;
    rt_page_prot(protect, &ok);
    if (size == 0 || (!reserve && !commit && !reset) || (!ok && !reset)) { g_last_error = 87; return 0; }
    if (type & 0x20000000u) { g_last_error = 1314; return 0; } /* MEM_LARGE_PAGES needs SeLockMemoryPrivilege */
    if (!reset && rt_protect_is_executable(protect)) return rt_dynamic_code_blocked();
    if (!addr && commit) reserve = true; /* committing at no address reserves the region too */
    if (addr) {
        uintptr_t a = (uintptr_t)addr;
        if (size > UINTPTR_MAX - a - granularity) { g_last_error = 87; return 0; }
        uintptr_t lo = a & ~(RT_GPAGE - 1);
        uintptr_t hi = (a + size + RT_GPAGE - 1) & ~(RT_GPAGE - 1);
        /* Committing or resetting pages inside a region this process reserved keeps them in place. */
        pthread_mutex_lock(&g_vmaps_mu);
        RtVmapEx *r = rt_vregion_locked(lo);
        if (r) {
            bool fits = hi <= (uintptr_t)r->addr + r->len;
            if (!fits || reserve) { pthread_mutex_unlock(&g_vmaps_mu); g_last_error = 487; return 0; } /* ERROR_INVALID_ADDRESS */
            if (reset) {
                uintptr_t rlo = (lo + hp - 1) & ~(hp - 1), rhi = hi & ~(hp - 1);
                if (rhi > rlo) madvise((void*)rlo, rhi - rlo, MADV_DONTNEED);
                pthread_mutex_unlock(&g_vmaps_mu);
                return (uint64_t)lo;
            }
            bool done = rt_vcommit_locked(lo, hi, protect);
            pthread_mutex_unlock(&g_vmaps_mu);
            return done ? (uint64_t)lo : 0;
        }
        pthread_mutex_unlock(&g_vmaps_mu);
        if (!reserve) { g_last_error = 487; return 0; } /* committing memory that was never reserved */
        /* A new region at a chosen address: ask for it, and fail if the kernel puts it elsewhere. */
        uintptr_t base = a & ~(granularity - 1);
        uintptr_t end = (a + size + hp - 1) & ~(hp - 1);
        size_t len = (size_t)(end - base);
        void *p = mmap((void*)base, len, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (p == MAP_FAILED) { g_last_error = rt_errno_to_win32(errno); return 0; }
        if ((uintptr_t)p != base) { munmap(p, len); g_last_error = 487; return 0; }
        pthread_mutex_lock(&g_vmaps_mu);
        bool added = rt_vregion_add_locked(p, hi - base, len, protect);
        bool done = added && (!commit || rt_vcommit_locked(lo, hi, protect));
        pthread_mutex_unlock(&g_vmaps_mu);
        if (!added) { munmap(p, len); g_last_error = 8; return 0; }
        return done ? (uint64_t)base : 0;
    }
    if (!reserve) { g_last_error = 487; return 0; }
    if (size > SIZE_MAX - granularity - hp) { g_last_error = 8; return 0ULL; } /* ERROR_NOT_ENOUGH_MEMORY */
    size_t len = (size + hp - 1) & ~(size_t)(hp - 1);
    /* Like Windows, start every new region on a 64 KB boundary: map extra and trim both ends. */
    void *raw = mmap(NULL, len + granularity, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (raw == MAP_FAILED) { g_last_error = rt_errno_to_win32(errno); return 0ULL; }
    uintptr_t start = ((uintptr_t)raw + granularity - 1) & ~(granularity - 1);
    if (start > (uintptr_t)raw) munmap(raw, start - (uintptr_t)raw);
    uintptr_t tail = (uintptr_t)raw + len + granularity - (start + len);
    if (tail > 0) munmap((void*)(start + len), tail);
    void *p = (void*)start;
    pthread_mutex_lock(&g_vmaps_mu);
    uintptr_t chi = start + ((size + RT_GPAGE - 1) & ~(size_t)(RT_GPAGE - 1));
    bool added = rt_vregion_add_locked(p, chi - start, len, protect);
    bool done = added && (!commit || rt_vcommit_locked(start, chi, protect));
    if (added && !done) { RtVmapEx *r = rt_vregion_locked(start); free(r->pages); memset(r, 0, sizeof(*r)); }
    pthread_mutex_unlock(&g_vmaps_mu);
    if (!added) { munmap(p, len); g_last_error = 8; return 0; }
    if (!done) { munmap(p, len); return 0; }
    return (uint64_t)(uintptr_t)p;
}

static uint64_t rt_win_virtual_free(void *addr, size_t size, uint32_t free_type) {
    if (!addr) { g_last_error = 87; return 0; }
    const uintptr_t hp = rt_host_page();
    if (free_type & 0x8000u) { /* MEM_RELEASE: the whole region, by its base address */
        if (size != 0 || (free_type & 0x4000u)) { g_last_error = 87; return 0; }
        pthread_mutex_lock(&g_vmaps_mu);
        RtVmapEx *r = rt_vregion_locked((uintptr_t)addr);
        if (!r || r->addr != addr) { pthread_mutex_unlock(&g_vmaps_mu); g_last_error = 487; return 0; }
        size_t len = r->map_len;
        free(r->pages);
        memset(r, 0, sizeof(*r));
        pthread_mutex_unlock(&g_vmaps_mu);
        return (munmap(addr, len) == 0) ? 1ULL : 0ULL;
    }
    if (free_type & 0x4000u) { /* MEM_DECOMMIT: back to reserved, contents gone */
        pthread_mutex_lock(&g_vmaps_mu);
        RtVmapEx *r = rt_vregion_locked((uintptr_t)addr);
        uintptr_t lo = (uintptr_t)addr & ~(RT_GPAGE - 1);
        uintptr_t hi = size ? (((uintptr_t)addr + size + RT_GPAGE - 1) & ~(RT_GPAGE - 1)) : (r ? (uintptr_t)r->addr + r->len : 0);
        if (!r || (size == 0 && r->addr != addr) || hi > (uintptr_t)r->addr + r->len) { pthread_mutex_unlock(&g_vmaps_mu); g_last_error = 487; return 0; }
        /* Zero the pages (writable for a moment), then let their host pages drop access. */
        uintptr_t hlo = lo & ~(hp - 1), hhi = (hi + hp - 1) & ~(hp - 1);
        if (mprotect((void*)hlo, hhi - hlo, PROT_READ | PROT_WRITE) != 0) { pthread_mutex_unlock(&g_vmaps_mu); g_last_error = rt_errno_to_win32(errno); return 0; }
        memset((void*)lo, 0, hi - lo);
        for (uintptr_t a = lo; a < hi; a += RT_GPAGE) rt_set_logical_prot_locked(a, 0);
        bool done = rt_apply_host_prot_locked(hlo, hhi);
        pthread_mutex_unlock(&g_vmaps_mu);
        return done ? 1 : 0;
    }
    g_last_error = 87;
    return 0;
}

/* VirtualProtect: committed pages of a VirtualAlloc region, or any other mapped memory (the
   image, stacks, mapped views). Reports the old logical protection of the first page. */
static bool rt_page_mapped(uintptr_t a);
static uint64_t rt_win_virtual_protect(void *addr, size_t size, uint32_t protect, uint32_t *old) {
    bool ok;
    rt_page_prot(protect, &ok);
    if (!ok || !old || size == 0) { g_last_error = ok ? 998u : 87u; return 0; }
    if (rt_protect_is_executable(protect)) return rt_dynamic_code_blocked();
    uintptr_t lo = (uintptr_t)addr & ~(RT_GPAGE - 1);
    uintptr_t hi = ((uintptr_t)addr + size + RT_GPAGE - 1) & ~(RT_GPAGE - 1);
    pthread_mutex_lock(&g_vmaps_mu);
    RtVmapEx *r = rt_vregion_locked(lo);
    if (r) {
        if (hi > (uintptr_t)r->addr + r->len) { pthread_mutex_unlock(&g_vmaps_mu); g_last_error = 487; return 0; }
        for (uintptr_t a = lo; a < hi; a += RT_GPAGE) {
            if (!r->pages[(a - (uintptr_t)r->addr) / RT_GPAGE]) { pthread_mutex_unlock(&g_vmaps_mu); g_last_error = 487; return 0; } /* not committed */
        }
    } else {
        /* The whole range is checked first, so an unmapped page in it changes nothing. A page
           in a region, or in the free tail of a region's host pages, is not this path's either. */
        bool tail;
        for (uintptr_t a = lo; a < hi; a += RT_GPAGE) {
            if (rt_vmapping_locked(a, &tail) || !rt_page_mapped(a)) { pthread_mutex_unlock(&g_vmaps_mu); g_last_error = 487; return 0; }
        }
    }
    uint32_t first = rt_logical_prot_locked(lo);
    size_t n = (hi - lo) / RT_GPAGE;
    uint32_t *saved = (uint32_t*)malloc(n * sizeof(uint32_t));
    if (!saved) { pthread_mutex_unlock(&g_vmaps_mu); g_last_error = 8; return 0; }
    for (size_t i = 0; i < n; i++) saved[i] = rt_logical_prot_locked(lo + i * RT_GPAGE);
    bool done = true;
    for (uintptr_t a = lo; a < hi && done; a += RT_GPAGE) done = rt_set_logical_prot_locked(a, protect & 0xFFu);
    uintptr_t fail = lo;
    bool host_tried = done;
    if (done) done = rt_apply_host_prot_upto_locked(lo, hi, &fail);
    if (!done) { /* put the records back, and the host protection of the pages already changed */
        uint32_t err = g_last_error;
        for (size_t i = 0; i < n; i++) rt_set_logical_prot_locked(lo + i * RT_GPAGE, saved[i]);
        if (host_tried && fail > lo) rt_apply_host_prot_locked(lo, fail);
        g_last_error = err;
    }
    free(saved);
    pthread_mutex_unlock(&g_vmaps_mu);
    if (!done) return 0;
    *old = first;
    return 1;
}

/* Whether the host page holding a is mapped. msync fails with ENOMEM on an unmapped page on
   both hosts, while macOS's mincore succeeds there. */
static bool rt_page_mapped(uintptr_t a) {
    uintptr_t hp = rt_host_page();
    return msync((void*)(a & ~(hp - 1)), hp, MS_ASYNC) == 0 || errno != ENOMEM;
}

/* MEMORY_BASIC_INFORMATION (48 bytes): BaseAddress, AllocationBase, AllocationProtect,
   RegionSize, State, Protect, Type. Pages are reported in 4 KiB units. */
static uint64_t rt_win_virtual_query(const void *addr, void *buf, size_t len) {
    if (!buf || len < 48) { g_last_error = 24; return 0; }
    uintptr_t base = (uintptr_t)addr & ~(RT_GPAGE - 1);
    if (base < 0x10000u || base >= 0x7FFFFFFF0000ULL) { g_last_error = 87; return 0; }
    uint64_t alloc_base = 0, region = 0;
    uint32_t alloc_prot = 0, state, prot = 0, type = 0;
    pthread_mutex_lock(&g_vmaps_mu);
    bool tail;
    RtVmapEx *r = rt_vmapping_locked(base, &tail);
    if (r && !tail) {
        uintptr_t rb = (uintptr_t)r->addr, re = rb + r->len;
        uint32_t first = r->pages[(base - rb) / RT_GPAGE];
        uintptr_t a = base;
        while (a < re && r->pages[(a - rb) / RT_GPAGE] == first) a += RT_GPAGE;
        alloc_base = rb; alloc_prot = r->alloc_protect; region = a - base;
        state = first ? 0x1000u : 0x2000u; prot = first; type = 0x20000u; /* MEM_PRIVATE */
    } else if (!r && rt_stack_find(base, &alloc_base, &region)) {
        /* A guest stack: one committed read-write reservation, whose pages keep the protection
           VirtualProtect gave them. */
        uintptr_t hi = (uintptr_t)region, a = base;
        prot = rt_logical_prot_locked(base);
        while (a < hi && rt_logical_prot_locked(a) == prot) a += RT_GPAGE;
        region = a - base;
        alloc_prot = 0x04u; state = 0x1000u; type = 0x20000u;
    } else {
        /* Free memory runs through unmapped pages and the host pages past a region's 4 KiB
           pages (r is such a tail here) alike, up to the next allocation. */
        bool in_image = base >= g_image_base && base < g_image_base + g_pe_image_size;
        bool mapped = !r && (in_image || rt_page_mapped(base));
        uint32_t first = rt_logical_prot_locked(base);
        uintptr_t end = in_image ? ((g_image_base + g_pe_image_size + RT_GPAGE - 1) & ~(RT_GPAGE - 1)) : UINTPTR_MAX;
        uintptr_t a = base;
        int steps = 0;
        while (a < end && steps++ < 16384) {
            bool t, ok;
            RtVmapEx *v = rt_vmapping_locked(a, &t);
            if (mapped) ok = !v && (in_image || rt_page_mapped(a)) && rt_logical_prot_locked(a) == first;
            else ok = v ? t : !rt_page_mapped(a);
            if (!ok) break;
            a += RT_GPAGE;
        }
        region = a - base;
        if (mapped) {
            state = 0x1000u; prot = first; alloc_prot = 0x04u;
            alloc_base = in_image ? g_image_base : base;
            type = in_image ? 0x1000000u : 0x20000u; /* MEM_IMAGE : MEM_PRIVATE */
        } else {
            state = 0x10000u; /* MEM_FREE */
        }
    }
    pthread_mutex_unlock(&g_vmaps_mu);
    memset(buf, 0, 48);
    uint64_t b64 = base;
    memcpy((uint8_t*)buf + 0, &b64, 8);
    memcpy((uint8_t*)buf + 8, &alloc_base, 8);
    memcpy((uint8_t*)buf + 16, &alloc_prot, 4);
    memcpy((uint8_t*)buf + 24, &region, 8);
    memcpy((uint8_t*)buf + 32, &state, 4);
    memcpy((uint8_t*)buf + 36, &prot, 4);
    memcpy((uint8_t*)buf + 40, &type, 4);
    return 48;
}

/* A call into memory the program allocated or reprotected as executable (PAGE_EXECUTE*): code
   it wrote while running, as a JIT compiler does. There is no translation of it. */
static bool rt_report_generated_code(uint64_t addr, char *msg, size_t cap) {
    uintptr_t page = (uintptr_t)addr & ~(RT_GPAGE - 1);
    pthread_mutex_lock(&g_vmaps_mu);
    bool tracked = rt_vregion_locked(page) != NULL || rt_prot_find_locked(page, false) != NULL;
    uint32_t prot = rt_logical_prot_locked(page);
    pthread_mutex_unlock(&g_vmaps_mu);
    if (!tracked || !(prot & 0xF0u)) return false;
    rt_generated_code_msg(addr, msg, cap);
    return true;
}
__attribute__((constructor)) static void rt_heap_glue_init(void) { g_rt_foreign_code_hooks[0] = rt_report_generated_code; }
"#;

pub const GLUE_PROCESS_ENV_C: &str = r#"
extern char **environ;
static char *g_cmdline_a = NULL;
static uint16_t *g_cmdline_w = NULL;
static char g_exe_path[2048] = "rosettost_app";

static size_t rt_quote_win_arg(const char *arg, char *dst) {
    bool needs_quote = (arg[0] == '\0');
    for (const char *p = arg; *p; p++) if (*p == ' ' || *p == '\t' || *p == '"') { needs_quote = true; break; }
    size_t n = 0;
    if (!needs_quote) { size_t len = strlen(arg); if (dst) memcpy(dst, arg, len); return len; }
    if (dst) dst[n] = '"'; n++;
    size_t bs = 0;
    for (const char *p = arg; *p; p++) {
        if (*p == '\\') { bs++; }
        else if (*p == '"') { for (size_t k = 0; k < bs * 2 + 1; k++) { if (dst) dst[n] = '\\'; n++; } if (dst) dst[n] = '"'; n++; bs = 0; }
        else { for (size_t k = 0; k < bs; k++) { if (dst) dst[n] = '\\'; n++; } if (dst) dst[n] = *p; n++; bs = 0; }
    }
    for (size_t k = 0; k < bs * 2; k++) { if (dst) dst[n] = '\\'; n++; }
    if (dst) dst[n] = '"'; n++;
    return n;
}

/* argv[0] of the guest: its Windows install path, the same path GetModuleFileName returns,
   since the host's argv[0] is the native executable. A child this program started as itself
   (rt_self_program) has the argv[0] its parent chose instead, as on Windows (busybox starts
   itself as "sh"); ROSETTOST_KEEP_ARGV0 marks such a child. */
static const char *rt_guest_argv0(int argc, char **argv) {
    static int keep = -1;
    if (keep < 0) {
        const char *v = getenv("ROSETTOST_KEEP_ARGV0");
        keep = v && strcmp(v, "1") == 0;
        unsetenv("ROSETTOST_KEEP_ARGV0");
    }
    return (keep && argc >= 1 && argv && argv[0]) ? argv[0] : g_exe_path;
}

static void rt_init_cmdline(int argc, char **argv) {
    rt_win_exe_path(g_exe_path, sizeof(g_exe_path));
    const char *arg0 = rt_guest_argv0(argc, argv);
    if (argc < 1) argc = 1;
    size_t total = 1;
    for (int i = 0; i < argc; i++) {
        const char *a = (i == 0) ? arg0 : argv[i];
        if (i > 0) total++;
        total += rt_quote_win_arg(a, NULL);
    }
    g_cmdline_a = (char *)malloc(total);
    if (!g_cmdline_a) return;
    size_t pos = 0;
    for (int i = 0; i < argc; i++) {
        const char *a = (i == 0) ? arg0 : argv[i];
        if (i > 0) g_cmdline_a[pos++] = ' ';
        pos += rt_quote_win_arg(a, g_cmdline_a + pos);
    }
    g_cmdline_a[pos] = '\0';
    size_t wlen = rt_utf8_to_utf16_n(g_cmdline_a, -1, NULL, 0);
    g_cmdline_w = (uint16_t*)calloc(wlen + 1, sizeof(uint16_t));
    if (g_cmdline_w) rt_utf8_to_utf16_n(g_cmdline_a, -1, g_cmdline_w, wlen);
}

static void rt_win_get_startup_info_w(void *buf) {
    if (!buf) return;
    memset(buf, 0, 104);
    uint32_t cb = 104;
    memcpy(buf, &cb, 4);
}

/* --- The environment the guest sees ---
   The host environment stays in Mac form, for native children and native libraries. The guest
   reads PATH as a Windows list (see rt_path_list_to_win) and always finds a PATHEXT, as on
   Windows; when it sets PATH, the host gets the host form. The last PATH the guest set is kept in
   both forms, so reading it back gives exactly what the guest wrote, even entries that name no
   host folder. Names are case-insensitive, as on Windows. */
#define RT_DEFAULT_PATHEXT ".COM;.EXE;.BAT;.CMD"
static pthread_mutex_t g_env_path_mu = PTHREAD_MUTEX_INITIALIZER;
static char *g_env_path_guest = NULL, *g_env_path_host = NULL;

static bool rt_env_name_is(const char *name, size_t n, const char *want) {
    return n == strlen(want) && strncasecmp(name, want, n) == 0;
}

/* The host value of a variable, found case-insensitively; its spelling goes to `real` when set. */
static const char *rt_env_host_get(const char *name, char *real, size_t cap) {
    if (real && cap) snprintf(real, cap, "%s", name);
    const char *v = getenv(name);
    if (v || !environ) return v;
    size_t n = strlen(name);
    for (char **e = environ; *e; e++) {
        if (strncasecmp(*e, name, n) == 0 && (*e)[n] == '=') {
            if (real && cap) snprintf(real, cap, "%.*s", (int)n, *e);
            return *e + n + 1;
        }
    }
    return NULL;
}

/* The guest's value of the variable `name` (n bytes) whose host value is `v`: a malloc'd string,
   or NULL when the guest has no such variable. */
static char *rt_env_guest_value(const char *name, size_t n, const char *v) {
    if (v && rt_env_name_is(name, n, "PATH")) {
        pthread_mutex_lock(&g_env_path_mu);
        char *r = (g_env_path_host && strcmp(g_env_path_host, v) == 0) ? strdup(g_env_path_guest) : NULL;
        pthread_mutex_unlock(&g_env_path_mu);
        return r ? r : rt_path_list_to_win(v);
    }
    if (!v && rt_env_name_is(name, n, "PATHEXT")) return strdup(RT_DEFAULT_PATHEXT);
    return v ? strdup(v) : NULL;
}

static char *rt_env_guest_get(const char *name) {
    return rt_env_guest_value(name, strlen(name), rt_env_host_get(name, NULL, 0));
}

/* SetEnvironmentVariable and _putenv: `val` NULL removes. The variable keeps the spelling it
   already has. Returns false (with errno) when the host refuses. */
static bool rt_env_guest_set(const char *name, const char *val) {
    char real[512];
    /* A new PATH, whatever the guest's spelling ("Path" is common), is PATH for native code. */
    if (!rt_env_host_get(name, real, sizeof(real)) && rt_env_name_is(name, strlen(name), "PATH")) snprintf(real, sizeof(real), "PATH");
    if (!val) return unsetenv(real) == 0;
    if (!rt_env_name_is(real, strlen(real), "PATH")) return setenv(real, val, 1) == 0;
    char *host = rt_path_list_to_host(val);
    char *guest = strdup(val);
    if (!host || !guest) { free(host); free(guest); errno = ENOMEM; return false; }
    bool ok = setenv(real, host, 1) == 0;
    pthread_mutex_lock(&g_env_path_mu);
    free(g_env_path_guest); free(g_env_path_host);
    g_env_path_guest = ok ? guest : NULL;
    g_env_path_host = ok ? host : NULL;
    pthread_mutex_unlock(&g_env_path_mu);
    if (!ok) { free(guest); free(host); }
    return ok;
}

/* A malloc'd "name=value" vector of the guest's whole environment (rt_free_env_vector frees it). */
static char **rt_env_guest_vector(void) {
    size_t n = 0;
    if (environ) while (environ[n]) n++;
    char **out = (char **)calloc(n + 2, sizeof(char *));
    if (!out) return NULL;
    size_t k = 0;
    bool have_pathext = false;
    for (size_t i = 0; i < n; i++) {
        const char *e = environ[i], *eq = strchr(e, '=');
        if (!eq || eq == e) { out[k] = strdup(e); if (out[k]) k++; continue; }
        size_t nl = (size_t)(eq - e);
        if (rt_env_name_is(e, nl, "PATHEXT")) have_pathext = true;
        char *v = rt_env_guest_value(e, nl, eq + 1);
        if (!v) continue;
        out[k] = (char *)malloc(nl + strlen(v) + 2);
        if (out[k]) { memcpy(out[k], e, nl + 1); strcpy(out[k] + nl + 1, v); k++; }
        free(v);
    }
    if (!have_pathext) { out[k] = strdup("PATHEXT=" RT_DEFAULT_PATHEXT); if (out[k]) k++; }
    out[k] = NULL;
    return out;
}

static void rt_free_env_vector(char **v) {
    if (!v) return;
    for (char **p = v; *p; p++) free(*p);
    free(v);
}

/* A guest environment vector (a CreateProcess block, the C runtime's copy) as a native child
   gets it: the same variables with PATH in host form. malloc'd, freed with rt_free_env_vector. */
static char **rt_env_host_vector(char **guest) {
    size_t n = 0;
    while (guest && guest[n]) n++;
    char **out = (char **)calloc(n + 1, sizeof(char *));
    if (!out) return NULL;
    for (size_t i = 0; i < n; i++) {
        const char *e = guest[i], *eq = strchr(e, '=');
        if (eq && rt_env_name_is(e, (size_t)(eq - e), "PATH")) {
            /* Native programs look PATH up case-sensitively, so "Path=" becomes "PATH=". */
            char *host = rt_path_list_to_host(eq + 1);
            out[i] = host ? (char *)malloc(strlen(host) + 6) : NULL;
            if (out[i]) { memcpy(out[i], "PATH=", 5); strcpy(out[i] + 5, host); }
            free(host);
        } else {
            out[i] = strdup(e);
        }
        if (!out[i]) { rt_free_env_vector(out); return NULL; }
    }
    return out;
}

static uint64_t rt_win_get_env_a(const char *name, char *buf, uint32_t size) {
    if (!name) return 0;
    char *v = rt_env_guest_get(name);
    if (!v) { g_last_error = 203; return 0; }
    size_t len = strlen(v);
    uint64_t r;
    if (buf && size > len) { memcpy(buf, v, len + 1); r = (uint64_t)len; }
    else r = (uint64_t)(len + 1);
    free(v);
    return r;
}

static uint64_t rt_win_get_env_strings_w(void) {
    char **env = rt_env_guest_vector();
    size_t total_u16 = 2;
    for (char **e = env; e && *e; e++) total_u16 += rt_utf8_to_utf16_n(*e, -1, NULL, 0);
    uint16_t *block = (uint16_t*)calloc(total_u16, sizeof(uint16_t));
    if (!block) { rt_free_env_vector(env); return 0; }
    size_t pos = 0;
    for (char **e = env; e && *e; e++) pos += rt_utf8_to_utf16_n(*e, -1, block + pos, total_u16 - pos);
    block[pos] = 0;
    rt_free_env_vector(env);
    return (uint64_t)(uintptr_t)block;
}

static uint64_t rt_win_get_cwd_a(uint32_t cap, char *buf) {
    char tmp[sizeof(g_win_cwd)];
    rt_win_cwd_copy(tmp, sizeof(tmp));
    size_t len = strlen(tmp);
    if (buf && cap > len) { memcpy(buf, tmp, len + 1); return (uint64_t)len; }
    return (uint64_t)(len + 1);
}

static uint64_t rt_win_get_cwd_w(uint32_t cap, uint16_t *buf) {
    char tmp[sizeof(g_win_cwd)];
    rt_win_cwd_copy(tmp, sizeof(tmp));
    size_t need = rt_utf8_to_utf16_n(tmp, -1, NULL, 0);
    if (!buf || cap < need) return (uint64_t)need;
    rt_utf8_to_utf16_n(tmp, -1, buf, cap);
    return (uint64_t)(need > 0 ? need - 1 : 0);
}

/* Change the current directory, the guest's Windows form and the host's. */
static uint64_t rt_win_set_cwd_a(const char *dir) {
    char full[2048], mapped[2048];
    if (!rt_win_full_path(dir, full, sizeof(full))) return 0;
    if (!rt_map_win_path(full, mapped, sizeof(mapped))) return 0;
    struct stat st;
    if (stat(mapped, &st) != 0) { g_last_error = (errno == ENOENT) ? 2u : rt_errno_to_win32(errno); return 0; }
    if (!S_ISDIR(st.st_mode)) { g_last_error = 267; return 0; } /* ERROR_DIRECTORY */
    size_t len = strlen(full);
    if (len > 3 && full[len - 1] == '\\') full[--len] = '\0';
    if (len >= sizeof(g_win_cwd)) { g_last_error = 206; return 0; }
    pthread_once(&g_win_cwd_once, rt_init_win_cwd);
    pthread_mutex_lock(&g_win_cwd_mu);
    if (chdir(mapped) != 0) {
        g_last_error = rt_errno_to_win32(errno);
        pthread_mutex_unlock(&g_win_cwd_mu);
        return 0;
    }
    memcpy(g_win_cwd, full, len + 1);
    pthread_mutex_unlock(&g_win_cwd_mu);
    return 1;
}

static uint64_t rt_win_set_cwd_w(const uint16_t *wdir) {
    char utf8[2048];
    if (!rt_utf16_to_utf8(wdir, utf8, sizeof(utf8))) return 0;
    return rt_win_set_cwd_a(utf8);
}

static uint64_t rt_win_get_module_handle_a(const char *name) {
    if (!name) return g_image_base;
    return rt_find_loaded_module(name);
}

static uint64_t rt_win_get_module_handle_w(const uint16_t *wname) {
    if (!wname) return g_image_base;
    char utf8[512];
    if (!rt_utf16_to_utf8(wname, utf8, sizeof(utf8))) return 0;
    return rt_find_loaded_module(utf8);
}

static uint64_t rt_win_get_module_handle_ex_w(uint32_t flags, const uint16_t *name, uint64_t *out) {
    if (!out) { g_last_error = 87; return 0; }
    if (flags & 4u) { /* GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS */
        uint64_t addr = (uint64_t)(uintptr_t)name;
        uint64_t h = rt_find_module_by_address(addr);
        if (h != 0) { *out = h; return 1; }
        *out = 0; g_last_error = 126; return 0;
    }
    if (!name) { *out = g_image_base; return 1; }
    char utf8[512];
    if (rt_utf16_to_utf8(name, utf8, sizeof(utf8))) {
        uint64_t h = rt_find_loaded_module(utf8);
        if (h != 0) { *out = h; return 1; }
    }
    *out = 0;
    g_last_error = 126;
    return 0;
}

static uint64_t rt_win_get_module_file_name_w(uint16_t *buf, uint32_t cap) {
    if (!buf || cap == 0) { g_last_error = 122; return 0; }
    size_t need = rt_utf8_to_utf16_n(g_exe_path, -1, NULL, 0);
    if (need > cap) {
        rt_utf8_to_utf16_n(g_exe_path, -1, buf, cap);
        buf[cap - 1] = 0;
        g_last_error = 122; /* ERROR_INSUFFICIENT_BUFFER */
        return cap;
    }
    rt_utf8_to_utf16_n(g_exe_path, -1, buf, cap);
    return (uint64_t)(need > 0 ? need - 1 : 0);
}
"#;

pub const GLUE_LOCALE_C: &str = r#"
static uint64_t rt_win_mb_to_wc(uint32_t cp, const char *src, int32_t slen, uint16_t *dst, int32_t dlen) {
    (void)cp;
    if (!src) return 0;
    size_t n = rt_utf8_to_utf16_n(src, slen, (dlen > 0) ? dst : NULL, (dlen > 0) ? (size_t)dlen : 0);
    if (dlen > 0 && n > (size_t)dlen) { g_last_error = 122; return 0; }
    return (uint64_t)n;
}

static uint64_t rt_win_wc_to_mb(uint32_t cp, const uint16_t *src, int32_t slen, char *dst, int32_t dlen) {
    (void)cp;
    if (!src) return 0;
    int actual_len = slen;
    bool include_nul = false;
    if (actual_len < 0) {
        actual_len = 0;
        while (src[actual_len] != 0) actual_len++;
        include_nul = true;
    }
    size_t cap = (size_t)actual_len * 4 + 4;
    char *tmp = (char*)malloc(cap);
    if (!tmp) return 0;
    size_t ulen = 0;
    rt_utf16_to_utf8_n(src, actual_len, tmp, cap, &ulen);
    size_t total = ulen + (include_nul ? 1 : 0);
    if (dlen == 0 || !dst) { free(tmp); return (uint64_t)total; }
    if ((size_t)dlen < total) { free(tmp); g_last_error = 122; return 0; }
    memcpy(dst, tmp, total);
    free(tmp);
    return (uint64_t)total;
}

static uint64_t rt_win_get_cp_info(uint32_t cp, void *buf) {
    if (!buf) return 0;
    memset(buf, 0, 20);
    uint32_t max_ch = (cp == 65001u) ? 4u : 1u;
    memcpy(buf, &max_ch, 4);
    ((uint8_t*)buf)[4] = '?';
    return 1;
}

static uint64_t rt_win_get_string_type_w(uint32_t info_type, const uint16_t *src, int32_t slen, uint16_t *out) {
    if (!src || !out) return 0;
    int n = (slen < 0) ? 0 : slen;
    if (slen < 0) { while (src[n]) n++; n++; }
    for (int i = 0; i < n; i++) {
        uint16_t ch = src[i];
        uint16_t flags = 0;
        if (info_type == 1 && ch < 128) {
            if (isupper(ch)) flags |= 0x0001u;
            if (islower(ch)) flags |= 0x0002u;
            if (isdigit(ch)) flags |= 0x0004u;
            if (isspace(ch)) flags |= 0x0008u;
            if (ispunct(ch)) flags |= 0x0010u;
            if (iscntrl(ch)) flags |= 0x0020u;
            if (ch == ' ' || ch == '\t') flags |= 0x0040u;
            if (isxdigit(ch)) flags |= 0x0080u;
            if (isalpha(ch)) flags |= 0x0100u;
        }
        out[i] = flags;
    }
    return 1;
}

static uint64_t rt_win_compare_string_w(uint32_t flags, const uint16_t *s1, int32_t l1, const uint16_t *s2, int32_t l2) {
    bool ci = (flags & 1u) != 0;
    int n1 = (l1 < 0) ? 0 : l1; if (l1 < 0) while (s1[n1]) n1++;
    int n2 = (l2 < 0) ? 0 : l2; if (l2 < 0) while (s2[n2]) n2++;
    int m = n1 < n2 ? n1 : n2;
    for (int i = 0; i < m; i++) {
        uint16_t a = s1[i], b = s2[i];
        if (ci && a < 128) a = (uint16_t)tolower(a);
        if (ci && b < 128) b = (uint16_t)tolower(b);
        if (a < b) return 1; /* CSTR_LESS_THAN */
        if (a > b) return 3; /* CSTR_GREATER_THAN */
    }
    if (n1 < n2) return 1;
    if (n1 > n2) return 3;
    return 2; /* CSTR_EQUAL */
}

static uint64_t rt_win_lc_map_string_w(uint32_t flags, const uint16_t *src, int32_t slen, uint16_t *dst, int32_t dlen) {
    if (flags & 0x0400u) { g_last_error = 87; return 0; } /* Reject LCMAP_SORTKEY byte mode safely */
    int n = (slen < 0) ? 0 : slen;
    if (slen < 0) { while (src[n]) n++; n++; }
    if (!dst || dlen == 0) return (uint64_t)n;
    if (dlen < n) { g_last_error = 122; return 0; }
    for (int i = 0; i < n; i++) {
        uint16_t ch = src[i];
        if ((flags & 0x0100u) && ch < 128) ch = (uint16_t)tolower(ch);
        if ((flags & 0x0200u) && ch < 128) ch = (uint16_t)toupper(ch);
        dst[i] = ch;
    }
    return (uint64_t)n;
}

"#;

pub const GLUE_GUI_ALERTS_C: &str = r#"
static int rt_win_message_box_a(const char *text, const char *caption, uint32_t flags) {
    const char *t = text ? text : "";
    const char *c = caption ? caption : g_app_name;
    uint32_t btn_type = flags & 0x0Fu;
    if (getenv("ROSETTOST_HEADLESS_MSGBOX") != NULL) {
        printf("[MessageBox] %s: %s\n", c, t); fflush(stdout);
        switch (btn_type) { case 2: return 3; case 3: case 4: return 6; case 5: return 4; default: return 1; }
    }
#ifdef __APPLE__
    CFStringRef cf_title = CFStringCreateWithCString(kCFAllocatorDefault, c, kCFStringEncodingUTF8);
    CFStringRef cf_msg = CFStringCreateWithCString(kCFAllocatorDefault, t, kCFStringEncodingUTF8);
    if (!cf_title || !cf_msg) { if (cf_title) CFRelease(cf_title); if (cf_msg) CFRelease(cf_msg); return 0; }
    CFStringRef def_btn = CFSTR("OK"), alt_btn = NULL, oth_btn = NULL;
    switch (btn_type) {
    case 1: alt_btn = CFSTR("Cancel"); break;
    case 2: def_btn = CFSTR("Abort"); alt_btn = CFSTR("Retry"); oth_btn = CFSTR("Ignore"); break;
    case 3: def_btn = CFSTR("Yes"); alt_btn = CFSTR("No"); oth_btn = CFSTR("Cancel"); break;
    case 4: def_btn = CFSTR("Yes"); alt_btn = CFSTR("No"); break;
    case 5: def_btn = CFSTR("Retry"); alt_btn = CFSTR("Cancel"); break;
    default: break;
    }
    CFOptionFlags resp = 0;
    SInt32 err = CFUserNotificationDisplayAlert(0, kCFUserNotificationNoteAlertLevel, NULL, NULL, NULL,
                                                cf_title, cf_msg, def_btn, alt_btn, oth_btn, &resp);
    CFRelease(cf_title); CFRelease(cf_msg);
    if (err != 0) return 0;
    CFOptionFlags choice = resp & 0x3;
    switch (btn_type) {
    case 1: return (choice == kCFUserNotificationDefaultResponse) ? 1 : 2;
    case 2: return (choice == kCFUserNotificationDefaultResponse) ? 3 : (choice == kCFUserNotificationAlternateResponse) ? 4 : 5;
    case 3: return (choice == kCFUserNotificationDefaultResponse) ? 6 : (choice == kCFUserNotificationAlternateResponse) ? 7 : 2;
    case 4: return (choice == kCFUserNotificationDefaultResponse) ? 6 : 7;
    case 5: return (choice == kCFUserNotificationDefaultResponse) ? 4 : 2;
    default: return 1;
    }
#else
    printf("[MessageBox] %s: %s\n", c, t); fflush(stdout);
    switch (btn_type) { case 2: return 3; case 3: case 4: return 6; case 5: return 4; default: return 1; }
#endif
}

static int rt_win_message_box_w(const uint16_t *wtext, const uint16_t *wcaption, uint32_t flags) {
    char text[4096], caption[1024];
    if (!rt_utf16_to_utf8(wtext, text, sizeof(text))) return 0;
    if (wcaption && !rt_utf16_to_utf8(wcaption, caption, sizeof(caption))) return 0;
    return rt_win_message_box_a(text, wcaption ? caption : g_app_name, flags);
}
"#;

pub const GLUE_SYNC_C: &str = r#"
typedef struct { pthread_mutex_t mu; } RtCritSec;
static pthread_mutex_t g_srw_init_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_slist_mu = PTHREAD_MUTEX_INITIALIZER;

static void rt_win_init_cs(void *slot) {
    if (!slot) return;
    RtCritSec *cs = (RtCritSec*)calloc(1, sizeof(RtCritSec));
    pthread_mutexattr_t attr; pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&cs->mu, &attr);
    pthread_mutexattr_destroy(&attr);
    memcpy(slot, &cs, sizeof(cs));
}
static void rt_win_enter_cs(void *slot) {
    if (!slot) return;
    RtCritSec *cs = NULL; memcpy(&cs, slot, sizeof(cs));
    if (cs) pthread_mutex_lock(&cs->mu);
}
static uint64_t rt_win_try_enter_cs(void *slot) {
    if (!slot) return 0;
    RtCritSec *cs = NULL; memcpy(&cs, slot, sizeof(cs));
    return (cs && pthread_mutex_trylock(&cs->mu) == 0) ? 1ULL : 0ULL;
}
static void rt_win_leave_cs(void *slot) {
    if (!slot) return;
    RtCritSec *cs = NULL; memcpy(&cs, slot, sizeof(cs));
    if (cs) pthread_mutex_unlock(&cs->mu);
}
static void rt_win_delete_cs(void *slot) {
    if (!slot) return;
    RtCritSec *cs = NULL; memcpy(&cs, slot, sizeof(cs));
    if (cs) { pthread_mutex_destroy(&cs->mu); free(cs); memset(slot, 0, sizeof(cs)); }
}

/* A pointer-sized guest slot holding a native object the glue created: 8 bytes on 64-bit guests,
   a 4-byte guest address on x86 (the object comes from the arena).
   The object is published with a release store and read with an acquire load, so a thread that
   sees it also sees it initialized. */
#ifdef RT_ARCH_X86
static inline void *rt_slot_get(void *slot) { return rt_x86_host(__atomic_load_n((uint32_t*)slot, __ATOMIC_ACQUIRE)); }
static inline void rt_slot_set(void *slot, const void *p) { __atomic_store_n((uint32_t*)slot, rt_x86_va_of(p), __ATOMIC_RELEASE); }
#else
static inline void *rt_slot_get(void *slot) { return __atomic_load_n((void**)slot, __ATOMIC_ACQUIRE); }
static inline void rt_slot_set(void *slot, const void *p) { __atomic_store_n((void**)slot, (void*)p, __ATOMIC_RELEASE); }
#endif

/* An SRWLOCK (pointer-sized, SRWLOCK_INIT is 0) holds a lazily created reader/writer lock. */
static pthread_rwlock_t *rt_ensure_srw(void *slot) {
    pthread_rwlock_t *m = (pthread_rwlock_t*)rt_slot_get(slot);
    if (!m) {
        pthread_mutex_lock(&g_srw_init_mu);
        m = (pthread_rwlock_t*)rt_slot_get(slot);
        if (!m) {
            m = (pthread_rwlock_t*)calloc(1, sizeof(pthread_rwlock_t));
            pthread_rwlock_init(m, NULL);
            rt_slot_set(slot, m);
        }
        pthread_mutex_unlock(&g_srw_init_mu);
    }
    return m;
}
static void rt_win_acquire_srw(void *slot) { if (slot) pthread_rwlock_wrlock(rt_ensure_srw(slot)); }
static uint64_t rt_win_try_acquire_srw(void *slot) { return (slot && pthread_rwlock_trywrlock(rt_ensure_srw(slot)) == 0) ? 1ULL : 0ULL; }
static void rt_win_release_srw(void *slot) { if (slot) pthread_rwlock_unlock(rt_ensure_srw(slot)); }

static uint64_t rt_win_push_slist(void *head, void *entry) {
    if (!head || !entry) return 0;
    pthread_mutex_lock(&g_slist_mu);
    uint64_t old = 0; memcpy(&old, head, 8);
    memcpy(entry, &old, 8);
    uint64_t ne = (uint64_t)(uintptr_t)entry;
    memcpy(head, &ne, 8);
    pthread_mutex_unlock(&g_slist_mu);
    return old;
}
static uint64_t rt_win_flush_slist(void *head) {
    if (!head) return 0;
    pthread_mutex_lock(&g_slist_mu);
    uint64_t old = 0; memcpy(&old, head, 8);
    uint64_t z = 0; memcpy(head, &z, 8);
    pthread_mutex_unlock(&g_slist_mu);
    return old;
}
"#;

pub const GLUE_THREADING_C: &str = r#"
#define RT_MAX_TLS (RT_TLS_SLOTS + RT_TLS_EXPANSION)
#define RT_HANDLE_THREAD_OFFSET 0x300000ULL
#define RT_MAX_THREADS 256

static bool g_tls_used[RT_MAX_TLS];
static pthread_mutex_t g_tls_mu = PTHREAD_MUTEX_INITIALIZER;

static uint64_t rt_win_tls_alloc(void) {
    pthread_mutex_lock(&g_tls_mu);
    for (uint32_t i = 0; i < RT_MAX_TLS; i++) {
        if (!g_tls_used[i]) {
            g_tls_used[i] = true;
            pthread_mutex_unlock(&g_tls_mu);
            return i;
        }
    }
    pthread_mutex_unlock(&g_tls_mu);
    return 0xFFFFFFFFULL;
}
static uint64_t rt_win_tls_free(uint32_t idx) {
    if (idx >= RT_MAX_TLS) return 0;
    pthread_mutex_lock(&g_tls_mu);
    if (!g_tls_used[idx]) { pthread_mutex_unlock(&g_tls_mu); return 0; }
    rt_tls_clear_everywhere(idx);
    g_tls_used[idx] = false;
    pthread_mutex_unlock(&g_tls_mu);
    return 1;
}
static uint64_t rt_win_tls_get(uint32_t idx) {
    if (idx >= RT_MAX_TLS || !g_tls_used[idx]) return 0;
    return *rt_tls_cell(idx);
}
static uint64_t rt_win_tls_set(uint32_t idx, uint64_t val) {
    if (idx >= RT_MAX_TLS || !g_tls_used[idx]) return 0;
    *rt_tls_cell(idx) = val;
    return 1;
}

typedef struct {
    bool in_use;
    bool finished;
    bool handle_closed;
    bool suspended;          /* CREATE_SUSPENDED until ResumeThread */
    uint32_t handle_refs;    /* open handles (DuplicateHandle and OpenThread add one) */
    uint32_t exit_code;
    int32_t priority;        /* SetThreadPriority value (advisory) */
    uint64_t start_va;
    uint64_t param;
    uint64_t arg2, arg3;     /* second and third start arguments (thread pool callbacks) */
    void (*on_exit)(void *); /* runs after the start routine returns */
    void *on_exit_arg;
    /* A runtime worker (the OpenMP team threads) runs this host function instead of guest code
       at start_va; it gets the top of the thread's guest stack for the guest calls it makes. */
    uint64_t (*native_start)(void *arg, uint64_t guest_stack_top);
    void *native_arg;
    uint32_t win_tid;
    pthread_t tid;
    pthread_mutex_t mu;
    pthread_cond_t cv;
} RtThreadSlot;

/* The CreateThread slot and guest stack of the running thread, so ExitThread can finish it. */
static _Thread_local RtThreadSlot *g_cur_thread_slot = NULL;
static _Thread_local void *g_cur_guest_stack = NULL;
#define RT_GUEST_STACK_SIZE (4u * 1024u * 1024u)

static RtThreadSlot g_threads[RT_MAX_THREADS];
static pthread_mutex_t g_threads_mu = PTHREAD_MUTEX_INITIALIZER;

static void rt_maybe_reap_thread_locked(RtThreadSlot *slot) {
    if (slot->finished && slot->handle_closed) {
        pthread_mutex_destroy(&slot->mu);
        pthread_cond_destroy(&slot->cv);
        slot->in_use = false;
    }
}

static bool rt_close_thread_handle(uint64_t h) {
    if (h < RT_HANDLE_THREAD_OFFSET || h >= RT_HANDLE_THREAD_OFFSET + RT_MAX_THREADS) return false;
    size_t idx = (size_t)(h - RT_HANDLE_THREAD_OFFSET);
    pthread_mutex_lock(&g_threads_mu);
    if (!g_threads[idx].in_use || g_threads[idx].handle_closed) {
        pthread_mutex_unlock(&g_threads_mu);
        return false;
    }
    if (g_threads[idx].handle_refs > 0) g_threads[idx].handle_refs--;
    if (g_threads[idx].handle_refs == 0) {
        g_threads[idx].handle_closed = true;
        rt_maybe_reap_thread_locked(&g_threads[idx]);
    }
    pthread_mutex_unlock(&g_threads_mu);
    return true;
}

/* Blocks until the CreateThread thread behind `h` has finished. False for a handle that is not
   an open thread handle. The caller keeps `h` open, so the slot is not reaped while it waits. */
static bool rt_thread_wait_finished(uint64_t h) {
    if (h < RT_HANDLE_THREAD_OFFSET || h >= RT_HANDLE_THREAD_OFFSET + RT_MAX_THREADS) return false;
    RtThreadSlot *slot = &g_threads[h - RT_HANDLE_THREAD_OFFSET];
    pthread_mutex_lock(&g_threads_mu);
    if (!slot->in_use || slot->handle_closed) { pthread_mutex_unlock(&g_threads_mu); return false; }
    pthread_mutex_lock(&slot->mu);
    pthread_mutex_unlock(&g_threads_mu);
    while (!slot->finished) pthread_cond_wait(&slot->cv, &slot->mu);
    pthread_mutex_unlock(&slot->mu);
    return true;
}

/* Mark a CreateThread thread finished and wake its waiters. */
static void rt_finish_thread(RtThreadSlot *slot) {
    if (slot->on_exit) slot->on_exit(slot->on_exit_arg);
    pthread_mutex_lock(&g_threads_mu);
    pthread_mutex_lock(&slot->mu);
    slot->finished = true;
    pthread_cond_broadcast(&slot->cv);
    uint32_t win_tid = slot->win_tid;
    pthread_mutex_unlock(&slot->mu);
    rt_maybe_reap_thread_locked(slot);
    pthread_mutex_unlock(&g_threads_mu);
    rt_ko_thread_exited(win_tid); /* abandon its mutexes, wake WaitForMultipleObjects callers */
}

static uint64_t rt_guest_stack_top(void *stack) {
    return ((uint64_t)(uintptr_t)stack + RT_GUEST_STACK_SIZE - 0x100ULL) & ~0xFULL;
}

/* ExitThread: DLL_THREAD_DETACH (also on the main thread), release the guest stack and signal
   waiters like a normal return, then stop. */
#ifdef RT_ARCH_X86
static _Thread_local RtX86Thread g_cur_x86_thread;
#endif
static void rt_win_exit_thread(uint32_t code) {
    rt_loader_exit_thread();
    if (g_cur_guest_stack) {
        rt_stack_unregister((uint64_t)(uintptr_t)g_cur_guest_stack);
        munmap(g_cur_guest_stack, RT_GUEST_STACK_SIZE);
        g_cur_guest_stack = NULL;
    }
#ifdef RT_ARCH_X86
    rt_x86_thread_leave(&g_cur_x86_thread);
#endif
    RtThreadSlot *slot = g_cur_thread_slot;
    g_cur_thread_slot = NULL;
    if (slot) { slot->exit_code = code; rt_finish_thread(slot); }
    pthread_exit((void*)(uintptr_t)code);
}

/* Every guest thread starts here: CreateThread, and any other lowering that starts a thread
   (_beginthreadex) should go through rt_win_create_thread too. It gives the thread its TLS
   blocks and sends DLL_THREAD_ATTACH before the start routine, and DLL_THREAD_DETACH after it. */
static void *rt_thread_trampoline(void *p) {
    RtThreadSlot *slot = (RtThreadSlot*)p;
    pthread_mutex_lock(&slot->mu);
    while (slot->suspended) pthread_cond_wait(&slot->cv, &slot->mu);
    pthread_mutex_unlock(&slot->mu);
#ifdef RT_ARCH_X86
    g_cur_thread_id = slot->win_tid;
    g_cur_thread_slot = slot;
    uint32_t esp = 0;
    if (!rt_x86_thread_enter(&g_cur_x86_thread, slot->win_tid, &esp)) rt_trap("out of guest memory for a thread stack");
    fesetround(FE_TONEAREST); /* Windows starts threads with the default MXCSR (rt_mxcsr 0x1F80). */
    rt_loader_thread_attach(esp);
    CpuState xcpu; memset(&xcpu, 0, sizeof(xcpu));
    /* ThreadProc(param) is stdcall; the thread pool's callbacks take two more arguments. */
    uint32_t sp = (esp - 16u) & ~0xFu;
    /* Thread pool arguments the glue made (PTP_WORK) are arena pointers: pass guest addresses. */
    wr32_x86(sp, rt_x86_to_guest(slot->param)); wr32_x86(sp + 4u, rt_x86_to_guest(slot->arg2)); wr32_x86(sp + 8u, rt_x86_to_guest(slot->arg3));
    xcpu.rsp = sp;
    rt_call_indirect(&xcpu, slot->start_va, 0ULL);
    uint32_t xret = (uint32_t)xcpu.rax;
    slot->exit_code = xret;
    rt_loader_thread_detach(esp);
    rt_x86_thread_leave(&g_cur_x86_thread);
    g_cur_thread_slot = NULL;
    rt_finish_thread(slot);
    return (void*)(uintptr_t)xret;
#endif
    const size_t stack_size = RT_GUEST_STACK_SIZE;
    void *stack = mmap(NULL, stack_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (stack == MAP_FAILED) rt_trap("out of memory allocating a guest thread stack");
    g_cur_thread_id = slot->win_tid;
    g_cur_thread_slot = slot;
    g_cur_guest_stack = stack;
    rt_stack_register((uint64_t)(uintptr_t)stack, (uint64_t)(uintptr_t)stack + stack_size);
    fesetround(FE_TONEAREST); /* Windows starts threads with the default MXCSR (rt_mxcsr 0x1F80). */
#ifdef RT_ARCH_ARM64
    rt_a64_thread_start();
#endif
    rt_loader_thread_attach(rt_guest_stack_top(stack));
    CpuState cpu; memset(&cpu, 0, sizeof(cpu));
    uint64_t ret_val;
    if (slot->native_start) {
        ret_val = slot->native_start(slot->native_arg, rt_guest_stack_top(stack));
    } else {
#ifdef RT_ARCH_ARM64
        cpu.sp = rt_guest_stack_top(stack);
        cpu.x[18] = rt_teb_base();
        cpu.x[0] = slot->param;
        cpu.x[1] = slot->arg2;
        cpu.x[2] = slot->arg3;
        rt_call_indirect(&cpu, slot->start_va, 0ULL);
        ret_val = cpu.x[0];
#else
        cpu.rsp = rt_guest_stack_top(stack);
        cpu.rcx = slot->param;
        cpu.rdx = slot->arg2;
        cpu.r8 = slot->arg3;
        rt_call_indirect(&cpu, slot->start_va, 0ULL);
        ret_val = cpu.rax;
#endif
    }
    slot->exit_code = (uint32_t)ret_val;
    rt_loader_thread_detach(rt_guest_stack_top(stack));
    rt_stack_unregister((uint64_t)(uintptr_t)stack);
    munmap(stack, stack_size);
    g_cur_guest_stack = NULL;
    g_cur_thread_slot = NULL;
    rt_finish_thread(slot);
    return (void*)(uintptr_t)ret_val;
}

/* CreateThread with the extra start arguments and exit hook the thread pool uses.
   flags: CREATE_SUSPENDED (4) holds the thread until ResumeThread. */
static uint64_t rt_win_create_thread_ex(uint64_t start_va, uint64_t param, uint64_t arg2, uint64_t arg3, uint32_t flags,
                                        void (*on_exit)(void *), void *on_exit_arg, uint32_t *tid_out) {
#if defined(RT_HANDLE_FD_OFFSET)
    rt_register_typed_closer(rt_close_thread_handle);
#endif
    pthread_mutex_lock(&g_threads_mu);
    size_t idx = RT_MAX_THREADS;
    for (size_t i = 0; i < RT_MAX_THREADS; i++) {
        if (!g_threads[i].in_use) { idx = i; break; }
    }
    if (idx == RT_MAX_THREADS) { pthread_mutex_unlock(&g_threads_mu); g_last_error = 8; return 0; }
    RtThreadSlot *slot = &g_threads[idx];
    memset(slot, 0, sizeof(*slot));
    slot->in_use = true;
    slot->handle_refs = 1;
    slot->suspended = (flags & 4u) != 0;
    slot->start_va = start_va;
    slot->param = param;
    slot->arg2 = arg2;
    slot->arg3 = arg3;
    slot->on_exit = on_exit;
    slot->on_exit_arg = on_exit_arg;
    slot->win_tid = rt_alloc_thread_id();
    uint32_t win_tid = slot->win_tid;
    pthread_mutex_init(&slot->mu, NULL);
    pthread_cond_init(&slot->cv, NULL);
#ifdef RT_RESUMABLE
    /* Resumable code unwinds to rt_run_guest when the native stack runs low; an 8 MB stack (a
       Mac's other threads get 512 KB) keeps that rare. */
    pthread_attr_t attr;
    bool have_attr = pthread_attr_init(&attr) == 0 && pthread_attr_setstacksize(&attr, 8u << 20) == 0;
    int created = pthread_create(&slot->tid, have_attr ? &attr : NULL, rt_thread_trampoline, slot);
    if (have_attr) pthread_attr_destroy(&attr);
    if (created != 0) {
#else
    if (pthread_create(&slot->tid, NULL, rt_thread_trampoline, slot) != 0) {
#endif
        pthread_mutex_destroy(&slot->mu);
        pthread_cond_destroy(&slot->cv);
        slot->in_use = false;
        pthread_mutex_unlock(&g_threads_mu);
        g_last_error = 8;
        return 0;
    }
    pthread_detach(slot->tid);
    if (tid_out) *tid_out = win_tid;
    pthread_mutex_unlock(&g_threads_mu);
    return RT_HANDLE_THREAD_OFFSET + idx;
}

static uint64_t rt_win_create_thread(uint64_t start_va, uint64_t param, uint32_t *tid_out) {
    return rt_win_create_thread_ex(start_va, param, 0, 0, 0, NULL, NULL, tid_out);
}

#ifndef RT_ARCH_X86
/* A guest thread (TEB, guest stack, DLL thread notifications) that runs the host function `fn`
   instead of guest code. Returns its thread handle, or 0 with the last error set. */
static uint64_t rt_win_create_native_thread(uint64_t (*fn)(void *, uint64_t), void *arg) {
    uint64_t h = rt_win_create_thread_ex(0, 0, 0, 0, 4u /* CREATE_SUSPENDED */, NULL, NULL, NULL);
    if (!h) return 0;
    RtThreadSlot *slot = &g_threads[h - RT_HANDLE_THREAD_OFFSET];
    pthread_mutex_lock(&slot->mu);
    slot->native_start = fn;
    slot->native_arg = arg;
    slot->suspended = false;
    pthread_cond_broadcast(&slot->cv);
    pthread_mutex_unlock(&slot->mu);
    return h;
}

/* Calls guest `fn(args...)` (pointer-sized arguments, the normal x64 or ARM64 convention) on the
   guest stack below `stack_top`, from the registers in `base`, or from zeroed ones with this
   thread's TEB for a native worker. Returns the integer result. */
static uint64_t rt_guest_call_at(const CpuState *base, uint64_t stack_top, uint64_t fn, int nargs, const uint64_t *args) {
    CpuState cb;
    if (base) cb = *base; else memset(&cb, 0, sizeof(cb));
#ifdef RT_ARCH_ARM64
    int stack_args = nargs > 8 ? nargs - 8 : 0;
    cb.sp = (stack_top - 0x100u - 8u * (uint64_t)stack_args) & ~0xFULL;
    if (!base) cb.x[18] = rt_teb_base();
    for (int i = 0; i < 8; i++) cb.x[i] = i < nargs ? args[i] : 0;
    for (int i = 8; i < nargs; i++) wr64(cb.sp + 8u * (uint64_t)(i - 8), args[i]);
    cb.x[30] = 0;
    rt_call_indirect(&cb, fn, 0ULL);
    return cb.x[0];
#else
    int stack_args = nargs > 4 ? nargs - 4 : 0;
    cb.rsp = ((stack_top - 0x100u - 8u * (uint64_t)stack_args) & ~0xFULL) - 0x20u;
    uint64_t *regs[4] = { &cb.rcx, &cb.rdx, &cb.r8, &cb.r9 };
    for (int i = 0; i < 4; i++) {
        *regs[i] = i < nargs ? args[i] : 0;
        memcpy(cb.xmm[i], regs[i], 8); /* a double passed by value also travels in xmm0-3 */
    }
    for (int i = 4; i < nargs; i++) wr64(cb.rsp + 8u * (uint64_t)i, args[i]);
    rt_call_indirect(&cb, fn, 0ULL);
    return cb.rax;
#endif
}
#else
/* shortcut: x86 guests start no native workers (no x86 vcomp adapters exist yet); add the x86
   path to rt_thread_trampoline when they do. */
static uint64_t rt_win_create_native_thread(uint64_t (*fn)(void *, uint64_t), void *arg) {
    (void)fn; (void)arg;
    g_last_error = 50; /* ERROR_NOT_SUPPORTED */
    return 0;
}
static uint64_t rt_guest_call_at(const CpuState *base, uint64_t stack_top, uint64_t fn, int nargs, const uint64_t *args) {
    (void)base; (void)stack_top; (void)fn; (void)nargs; (void)args;
    rt_trap("native workers calling guest code are not available for x86 guests");
    return 0;
}
#endif

/* The slot index a thread handle value encodes, or -1. */
static int rt_thread_handle_index(uint64_t h) {
    if (h < RT_HANDLE_THREAD_OFFSET || h >= RT_HANDLE_THREAD_OFFSET + RT_MAX_THREADS) return -1;
    return (int)(h - RT_HANDLE_THREAD_OFFSET);
}

/* The slot a thread handle names, with g_threads_mu held, or NULL (lock released). */
static RtThreadSlot *rt_thread_slot_lock(uint64_t h) {
    if (h < RT_HANDLE_THREAD_OFFSET || h >= RT_HANDLE_THREAD_OFFSET + RT_MAX_THREADS) return NULL;
    pthread_mutex_lock(&g_threads_mu);
    RtThreadSlot *slot = &g_threads[h - RT_HANDLE_THREAD_OFFSET];
    if (!slot->in_use || slot->handle_closed) { pthread_mutex_unlock(&g_threads_mu); return NULL; }
    return slot;
}

/* -1: not a thread handle; 0: running; 1: finished (exit code in *code). */
static int rt_thread_handle_state(uint64_t h, uint32_t *code, uint32_t *tid) {
    RtThreadSlot *slot = rt_thread_slot_lock(h);
    if (!slot) return -1;
    pthread_mutex_lock(&slot->mu);
    int st = slot->finished ? 1 : 0;
    if (code) *code = slot->exit_code;
    if (tid) *tid = slot->win_tid;
    pthread_mutex_unlock(&slot->mu);
    pthread_mutex_unlock(&g_threads_mu);
    return st;
}

/* A second handle to the same thread. shortcut: every handle to one thread has the same value,
   counted in handle_refs; give each its own value if an app ever compares them. */
static bool rt_thread_handle_addref(uint64_t h) {
    RtThreadSlot *slot = rt_thread_slot_lock(h);
    if (!slot) return false;
    slot->handle_refs++;
    pthread_mutex_unlock(&g_threads_mu);
    return true;
}

/* A new handle to the calling thread when CreateThread started it, else 0. */
static uint64_t rt_thread_current_handle(void) {
    RtThreadSlot *cur = g_cur_thread_slot;
    if (!cur) return 0;
    uint64_t h = RT_HANDLE_THREAD_OFFSET + (uint64_t)(cur - g_threads);
    return rt_thread_handle_addref(h) ? h : 0;
}

/* OpenThread: a thread that is still running has a slot even after its last handle closed
   (rt_maybe_reap_thread_locked keeps it until the thread finishes), so it can be opened again. */
static uint64_t rt_thread_open_by_tid(uint32_t tid) {
    pthread_mutex_lock(&g_threads_mu);
    for (size_t i = 0; i < RT_MAX_THREADS; i++) {
        if (g_threads[i].in_use && g_threads[i].win_tid == tid) {
            g_threads[i].handle_closed = false;
            g_threads[i].handle_refs++;
            pthread_mutex_unlock(&g_threads_mu);
            return RT_HANDLE_THREAD_OFFSET + i;
        }
    }
    pthread_mutex_unlock(&g_threads_mu);
    return 0;
}

/* ResumeThread: the previous suspend count (1 or 0), or -1 for a bad handle. */
static int64_t rt_thread_resume(uint64_t h) {
    RtThreadSlot *slot = rt_thread_slot_lock(h);
    if (!slot) return -1;
    pthread_mutex_lock(&slot->mu);
    int64_t prev = slot->suspended ? 1 : 0;
    slot->suspended = false;
    pthread_cond_broadcast(&slot->cv);
    pthread_mutex_unlock(&slot->mu);
    pthread_mutex_unlock(&g_threads_mu);
    return prev;
}

static bool rt_thread_priority(uint64_t h, bool set, int32_t *prio) {
    RtThreadSlot *slot = rt_thread_slot_lock(h);
    if (!slot) return false;
    if (set) slot->priority = *prio; else *prio = slot->priority;
    pthread_mutex_unlock(&g_threads_mu);
    return true;
}
"#;

pub const GLUE_DYNAMIC_LOADER_C: &str = r#"
static uint64_t rt_win_load_library_a(const char *name) {
    if (!name) { g_last_error = 87; return 0; }
    uint64_t h = rt_find_loaded_module(name);
    if (!h) g_last_error = 126; /* ERROR_MOD_NOT_FOUND */
    return h;
}

static uint64_t rt_win_load_library_w(const uint16_t *wname) {
    if (!wname) { g_last_error = 87; return 0; }
    char utf8[512];
    if (!rt_utf16_to_utf8(wname, utf8, sizeof(utf8))) return 0;
    uint64_t h = rt_find_loaded_module(utf8);
    if (!h) g_last_error = 126;
    return h;
}

static uint64_t rt_win_get_proc_address(uint64_t hmod, const char *name) {
    if (!name) return 0;
    /* kernel32 (dll -1) or another system DLL: only that DLL's lowered APIs. */
    int dll = -2;
    if (hmod == RT_KERNEL32_MOD_HANDLE) dll = -1;
    for (size_t i = 0; dll == -2 && g_system_dlls[i] != NULL; i++) if (hmod == RT_SYSDLL_HANDLE(i)) dll = (int)i;
    if (dll != -2) {
        if ((uintptr_t)name < 0x10000) { g_last_error = 127; return 0; }
        for (size_t i = 0; g_api_name_table[i].name != NULL; i++) {
            if (g_api_name_table[i].dll == dll && strcmp(g_api_name_table[i].name, name) == 0) {
                return (uint64_t)(uintptr_t)&g_api_sentinels[g_api_name_table[i].idx];
            }
        }
        g_last_error = 127; /* ERROR_PROC_NOT_FOUND */
        return 0;
    }
    if (hmod >= g_image_base && hmod < g_image_base + g_pe_image_size) {
        uint32_t mod_off = (uint32_t)(hmod - g_image_base);
        bool by_ord = ((uintptr_t)name < 0x10000);
        uint32_t ord = by_ord ? (uint32_t)(uintptr_t)name : 0u;
        for (size_t i = 0; g_dll_exports[i].target_rva != 0; i++) {
            if (g_dll_exports[i].mod_offset != mod_off) continue;
            if (by_ord) {
                if (g_dll_exports[i].ordinal == ord) return g_image_base + g_dll_exports[i].target_rva;
            } else if (g_dll_exports[i].name && strcmp(g_dll_exports[i].name, name) == 0) {
                return g_image_base + g_dll_exports[i].target_rva;
            }
        }
        /* Fallback: if main image queried for a known lowered API by name. */
        if (mod_off == 0 && !by_ord) {
            for (size_t i = 0; g_api_name_table[i].name != NULL; i++) {
                if (strcmp(g_api_name_table[i].name, name) == 0) {
                    return (uint64_t)(uintptr_t)&g_api_sentinels[g_api_name_table[i].idx];
                }
            }
        }
    }
    return 0;
}
"#;
