pub const CPU_AND_HELPERS_H: &str = r#"
typedef struct CpuState {
    uint64_t rax, rcx, rdx, rbx, rsp, rbp, rsi, rdi;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint8_t cf, zf, sf, of, pf, df;
    uint8_t xmm[16][16];
    uint64_t x[31];
    uint64_t sp;
} CpuState;

static inline uint8_t rd8(uint64_t a) { uint8_t v; memcpy(&v, (const void*)(uintptr_t)a, 1); return v; }
static inline uint16_t rd16(uint64_t a) { uint16_t v; memcpy(&v, (const void*)(uintptr_t)a, 2); return v; }
static inline uint32_t rd32(uint64_t a) { uint32_t v; memcpy(&v, (const void*)(uintptr_t)a, 4); return v; }
static inline uint64_t rd64(uint64_t a) { uint64_t v; memcpy(&v, (const void*)(uintptr_t)a, 8); return v; }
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
static _Thread_local uint32_t g_last_error = 0;
static _Thread_local uint8_t g_teb_buf[4096];
static uint8_t g_peb_buf[1024];
static uint8_t g_proc_params_buf[1024];
static _Thread_local uint8_t g_static_tls_slot[4096];
static _Thread_local uint64_t g_static_tls_ptrs[16];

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

uint64_t rt_teb_base(void) {
    uint64_t self = (uint64_t)(uintptr_t)g_teb_buf;
    uint64_t peb = (uint64_t)(uintptr_t)g_peb_buf;
    uint64_t params = (uint64_t)(uintptr_t)g_proc_params_buf;
    g_static_tls_ptrs[0] = (uint64_t)(uintptr_t)g_static_tls_slot;
    uint64_t tls_arr = (uint64_t)(uintptr_t)g_static_tls_ptrs;
    memcpy(g_peb_buf + 0x10, &g_image_base, 8);
    memcpy(g_peb_buf + 0x20, &params, 8);
    memcpy(g_teb_buf + 0x30, &self, 8);
    memcpy(g_teb_buf + 0x58, &tls_arr, 8);
    memcpy(g_teb_buf + 0x60, &peb, 8);
    return self;
}

void rt_trap(const char *msg) {
    fprintf(stderr, "[rosettost trap] %s\n", msg);
    _exit(125);
}

static void rt_segv_handler(int sig, siginfo_t *info, void *uap) {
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

static uint64_t rt_thread_id(void) {
#ifdef __APPLE__
    uint64_t tid = 0; pthread_threadid_np(NULL, &tid); return tid;
#else
    return (uint64_t)(uintptr_t)pthread_self();
#endif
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
    uint16_t arch = 9; /* PROCESSOR_ARCHITECTURE_AMD64 */
    uint32_t page = (uint32_t)sysconf(_SC_PAGESIZE);
    uint32_t ncpu = (uint32_t)sysconf(_SC_NPROCESSORS_ONLN);
    uint32_t gran = 65536;
    memcpy((uint8_t*)buf + 0, &arch, 2);
    memcpy((uint8_t*)buf + 4, &page, 4);
    memcpy((uint8_t*)buf + 32, &ncpu, 4);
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
static void rt_ensure_dir_tree(const char *path) {
    char tmp[2048];
    int n = snprintf(tmp, sizeof(tmp), "%s", path);
    if (n <= 0 || (size_t)n >= sizeof(tmp)) return;
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') { *p = '\0'; mkdir(tmp, 0755); *p = '/'; }
    }
    mkdir(tmp, 0755);
}

static bool rt_map_win_path(const char *win_path, char *out, size_t out_cap) {
    if (!win_path || out_cap == 0) { g_last_error = 87; return false; }
    const char *home = getenv("HOME");
    if (!home) home = "/tmp";
    if (strncmp(win_path, "\\\\?\\", 4) == 0) win_path += 4;

    size_t in_len = strlen(win_path);
    char norm[2048];
    if (in_len >= sizeof(norm)) { g_last_error = 206; return false; }
    for (size_t i = 0; i < in_len; i++) norm[i] = (win_path[i] == '\\') ? '/' : win_path[i];
    norm[in_len] = '\0';

    int written = -1;
    if ((norm[0] == 'C' || norm[0] == 'c') && norm[1] == ':' && (norm[2] == '/' || norm[2] == '\0')) {
        const char *rest = (norm[2] == '/') ? (norm + 3) : (norm + 2);
        if (strncasecmp(rest, "Users/", 6) == 0) {
            const char *after_user = strchr(rest + 6, '/');
            if (after_user) {
                const char *sub = after_user + 1;
                if (strncasecmp(sub, "Documents", 9) == 0 && (sub[9] == '/' || sub[9] == '\0')) {
                    written = snprintf(out, out_cap, "%s/Documents%s", home, sub + 9); goto check_len;
                }
                if (strncasecmp(sub, "Desktop", 7) == 0 && (sub[7] == '/' || sub[7] == '\0')) {
                    written = snprintf(out, out_cap, "%s/Desktop%s", home, sub + 7); goto check_len;
                }
                if (strncasecmp(sub, "AppData/Roaming", 15) == 0 && (sub[15] == '/' || sub[15] == '\0')) {
                    char root[2048];
                    int rn = snprintf(root, sizeof(root), "%s/Library/Application Support/%s", home, g_app_name);
                    if (rn > 0 && (size_t)rn < sizeof(root)) rt_ensure_dir_tree(root);
                    written = snprintf(out, out_cap, "%s/Library/Application Support/%s%s", home, g_app_name, sub + 15);
                    goto check_len;
                }
                if (strncasecmp(sub, "AppData/Local", 13) == 0 && (sub[13] == '/' || sub[13] == '\0')) {
                    char root[2048];
                    int rn = snprintf(root, sizeof(root), "%s/Library/Application Support/%s", home, g_app_name);
                    if (rn > 0 && (size_t)rn < sizeof(root)) rt_ensure_dir_tree(root);
                    written = snprintf(out, out_cap, "%s/Library/Application Support/%s%s", home, g_app_name, sub + 13);
                    goto check_len;
                }
            }
        }
        char drive_root[2048];
        int rn = snprintf(drive_root, sizeof(drive_root), "%s/Library/Application Support/%s/drive_c", home, g_app_name);
        if (rn > 0 && (size_t)rn < sizeof(drive_root)) rt_ensure_dir_tree(drive_root);
        written = (rest[0] == '\0')
            ? snprintf(out, out_cap, "%s", drive_root)
            : snprintf(out, out_cap, "%s/%s", drive_root, rest);
    } else {
        written = snprintf(out, out_cap, "%s", norm);
    }

check_len:
    if (written < 0 || (size_t)written >= out_cap) { g_last_error = 206; return false; }
    return true;
}
"#;

pub const GLUE_FILE_IO_C: &str = r#"
#define RT_INVALID_HANDLE (~0ULL)
#define RT_HANDLE_FD_OFFSET 0x1000ULL
#define RT_MAX_OPEN_FILES 256

static uint64_t g_std_handles[3] = {
    RT_HANDLE_FD_OFFSET + 0,
    RT_HANDLE_FD_OFFSET + 1,
    RT_HANDLE_FD_OFFSET + 2
};

typedef struct { bool in_use; int fd; dev_t dev; ino_t ino; uint64_t start; uint64_t end; bool exclusive; } RtFileLock;
#define RT_MAX_FILE_LOCKS 256
static RtFileLock g_file_locks[RT_MAX_FILE_LOCKS];
static pthread_mutex_t g_file_locks_mu = PTHREAD_MUTEX_INITIALIZER;

/* Dispatch CloseHandle for non-fd typed handles (file mappings and threads). */
typedef bool (*RtTypedCloser)(uint64_t h);
static RtTypedCloser g_typed_closers[4];
static int g_typed_closer_count = 0;
static void rt_register_typed_closer(RtTypedCloser fn) {
    for (int i = 0; i < g_typed_closer_count; i++) if (g_typed_closers[i] == fn) return;
    if (g_typed_closer_count < 4) g_typed_closers[g_typed_closer_count++] = fn;
}
static bool rt_try_close_typed_handle(uint64_t h) {
    for (int i = 0; i < g_typed_closer_count; i++) if (g_typed_closers[i](h)) return true;
    return false;
}

static void rt_release_fd_locks(int fd) {
    pthread_mutex_lock(&g_file_locks_mu);
    for (int i = 0; i < RT_MAX_FILE_LOCKS; i++) {
        if (g_file_locks[i].in_use && g_file_locks[i].fd == fd) g_file_locks[i].in_use = false;
    }
    pthread_mutex_unlock(&g_file_locks_mu);
}

static int rt_handle_to_fd(uint64_t h) {
    if (h == RT_INVALID_HANDLE || h < RT_HANDLE_FD_OFFSET || h >= RT_HANDLE_FD_OFFSET + 0x100000ULL) return -1;
    return (int)(h - RT_HANDLE_FD_OFFSET);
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

static uint64_t rt_win_create_file_a(const char *path, uint32_t access, uint32_t share_mode, uint32_t disposition) {
    char mapped[2048];
    if (!rt_map_win_path(path, mapped, sizeof(mapped))) return RT_INVALID_HANDLE;

    int flags = 0;
    bool r = (access & 0x80000000u) != 0;
    bool w = (access & 0x40000000u) != 0;
    if (r && w) flags = O_RDWR;
    else if (w) flags = O_WRONLY;
    else flags = O_RDONLY;

    switch (disposition) {
    case 1: flags |= O_CREAT | O_EXCL; break;
    case 2: flags |= O_CREAT | O_TRUNC; break;
    case 3: break;
    case 4: flags |= O_CREAT; break;
    case 5: flags |= O_TRUNC; break;
    default: g_last_error = 87; return RT_INVALID_HANDLE;
    }

    pthread_mutex_lock(&g_open_files_mu);
    struct stat pre_st;
    if (stat(mapped, &pre_st) == 0) {
        for (int i = 0; i < RT_MAX_OPEN_FILES; i++) {
            if (g_open_files[i].in_use && g_open_files[i].dev == pre_st.st_dev && g_open_files[i].ino == pre_st.st_ino) {
                if (rt_share_conflicts(&g_open_files[i], access, share_mode)) {
                    pthread_mutex_unlock(&g_open_files_mu);
                    g_last_error = 32;
                    return RT_INVALID_HANDLE;
                }
            }
        }
    }

    int fd = open(mapped, flags, 0644);
    if (fd < 0) {
        int saved = errno;
        pthread_mutex_unlock(&g_open_files_mu);
        g_last_error = rt_errno_to_win32(saved);
        return RT_INVALID_HANDLE;
    }

    struct stat post_st;
    if (fstat(fd, &post_st) == 0) {
        for (int i = 0; i < RT_MAX_OPEN_FILES; i++) {
            if (!g_open_files[i].in_use) {
                g_open_files[i].in_use = true; g_open_files[i].fd = fd;
                g_open_files[i].dev = post_st.st_dev; g_open_files[i].ino = post_st.st_ino;
                g_open_files[i].access = access; g_open_files[i].share = share_mode;
                break;
            }
        }
    }
    pthread_mutex_unlock(&g_open_files_mu);
    return RT_HANDLE_FD_OFFSET + (uint64_t)fd;
}

static uint64_t rt_win_create_file_w(const uint16_t *wpath, uint32_t access, uint32_t share_mode, uint32_t disposition) {
    char utf8[2048];
    if (!rt_utf16_to_utf8(wpath, utf8, sizeof(utf8))) { g_last_error = 206; return RT_INVALID_HANDLE; }
    return rt_win_create_file_a(utf8, access, share_mode, disposition);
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
        n = pwrite(fd, buf, (size_t)len, off);
        if (n >= 0) { uint64_t n64 = (uint64_t)n; memcpy((uint8_t*)ov + 8, &n64, 8); }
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
        n = pread(fd, buf, (size_t)len, off);
        if (n >= 0) { uint64_t n64 = (uint64_t)n; memcpy((uint8_t*)ov + 8, &n64, 8); }
    } else {
        n = read(fd, buf, (size_t)len);
    }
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
    rt_release_fd_locks(fd);
    pthread_mutex_lock(&g_open_files_mu);
    for (int i = 0; i < RT_MAX_OPEN_FILES; i++) {
        if (g_open_files[i].in_use && g_open_files[i].fd == fd) { g_open_files[i].in_use = false; break; }
    }
    pthread_mutex_unlock(&g_open_files_mu);
    if (close(fd) != 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
    return 1;
}

static uint64_t rt_win_duplicate_handle(uint64_t src, uint64_t *dst_out) {
    int fd = rt_handle_to_fd(src);
    if (fd < 0 || !dst_out) { g_last_error = 6; return 0; }
    int nfd = dup(fd);
    if (nfd < 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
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
    *dst_out = RT_HANDLE_FD_OFFSET + (uint64_t)nfd;
    return 1;
}

static uint64_t rt_win_create_pipe(uint64_t *r_out, uint64_t *w_out) {
    int fds[2];
    if (pipe(fds) != 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
    if (r_out) *r_out = RT_HANDLE_FD_OFFSET + (uint64_t)fds[0];
    if (w_out) *w_out = RT_HANDLE_FD_OFFSET + (uint64_t)fds[1];
    return 1;
}

static uint64_t rt_win_peek_named_pipe(uint64_t h, void *buf, uint32_t buf_sz, uint32_t *avail_out) {
    int fd = rt_handle_to_fd(h);
    if (fd < 0) { g_last_error = 6; return 0; }
    if (buf && buf_sz > 0) { g_last_error = 50; return 0; } /* ERROR_NOT_SUPPORTED for buffered peek */
    int avail = 0;
    if (ioctl(fd, FIONREAD, &avail) != 0) avail = 0;
    if (avail_out) *avail_out = (uint32_t)avail;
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
    if (unlink(mapped) != 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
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

static uint64_t rt_win_get_file_type(uint64_t h) {
    int fd = rt_handle_to_fd(h); struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0) return 0;
    if (S_ISREG(st.st_mode)) return 1;
    if (S_ISCHR(st.st_mode)) return 2;
    if (S_ISFIFO(st.st_mode)) return 3;
    return 0;
}

static uint64_t rt_win_get_file_attributes_w(const uint16_t *wpath) {
    char utf8[2048], mapped[2048];
    if (!rt_utf16_to_utf8(wpath, utf8, sizeof(utf8))) { g_last_error = 206; return 0xFFFFFFFFULL; }
    if (!rt_map_win_path(utf8, mapped, sizeof(mapped))) return 0xFFFFFFFFULL;
    struct stat st;
    if (stat(mapped, &st) != 0) { g_last_error = rt_errno_to_win32(errno); return 0xFFFFFFFFULL; }
    return S_ISDIR(st.st_mode) ? 0x10ULL : 0x80ULL;
}

static uint64_t rt_win_get_file_attributes_ex_w(const uint16_t *wpath, void *info) {
    char utf8[2048], mapped[2048];
    if (!info || !rt_utf16_to_utf8(wpath, utf8, sizeof(utf8))) return 0;
    if (!rt_map_win_path(utf8, mapped, sizeof(mapped))) return 0;
    struct stat st;
    if (stat(mapped, &st) != 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
    memset(info, 0, 36);
    uint32_t attrs = S_ISDIR(st.st_mode) ? 0x10u : 0x80u;
    uint64_t mtime = ((uint64_t)st.st_mtime + 11644473600ULL) * 10000000ULL;
    uint32_t sz_hi = (uint32_t)((uint64_t)st.st_size >> 32);
    uint32_t sz_lo = (uint32_t)(uint64_t)st.st_size;
    memcpy((uint8_t*)info + 0, &attrs, 4);
    memcpy((uint8_t*)info + 4, &mtime, 8);
    memcpy((uint8_t*)info + 12, &mtime, 8);
    memcpy((uint8_t*)info + 20, &mtime, 8);
    memcpy((uint8_t*)info + 28, &sz_hi, 4);
    memcpy((uint8_t*)info + 32, &sz_lo, 4);
    return 1;
}

static uint64_t rt_win_get_file_info_by_handle(uint64_t h, void *info) {
    int fd = rt_handle_to_fd(h); struct stat st;
    if (fd < 0 || !info || fstat(fd, &st) != 0) return 0;
    memset(info, 0, 52);
    uint32_t attrs = S_ISDIR(st.st_mode) ? 0x10u : 0x80u;
    uint32_t dev = (uint32_t)st.st_dev;
    uint32_t sz_hi = (uint32_t)((uint64_t)st.st_size >> 32);
    uint32_t sz_lo = (uint32_t)(uint64_t)st.st_size;
    uint32_t nlink = (uint32_t)st.st_nlink;
    uint32_t ino_hi = (uint32_t)((uint64_t)st.st_ino >> 32);
    uint32_t ino_lo = (uint32_t)(uint64_t)st.st_ino;
    memcpy((uint8_t*)info + 0, &attrs, 4);
    memcpy((uint8_t*)info + 28, &dev, 4);
    memcpy((uint8_t*)info + 32, &sz_hi, 4);
    memcpy((uint8_t*)info + 36, &sz_lo, 4);
    memcpy((uint8_t*)info + 40, &nlink, 4);
    memcpy((uint8_t*)info + 44, &ino_hi, 4);
    memcpy((uint8_t*)info + 48, &ino_lo, 4);
    return 1;
}

static uint64_t rt_win_get_full_path_name_w(const uint16_t *wname, uint32_t cap, uint16_t *buf, uint64_t *file_part) {
    char utf8[2048], mapped[2048], full[2048];
    if (!rt_utf16_to_utf8(wname, utf8, sizeof(utf8))) return 0;
    if (!rt_map_win_path(utf8, mapped, sizeof(mapped))) return 0;
    if (mapped[0] == '/') {
        snprintf(full, sizeof(full), "%s", mapped);
    } else {
        char cwd[1024];
        if (!getcwd(cwd, sizeof(cwd))) cwd[0] = '\0';
        snprintf(full, sizeof(full), "%s/%s", cwd, mapped);
    }
    size_t need = rt_utf8_to_utf16_n(full, -1, NULL, 0);
    if (!buf || cap < need) return (uint64_t)need;
    rt_utf8_to_utf16_n(full, -1, buf, cap);
    if (file_part) {
        const uint16_t *last = buf;
        for (uint16_t *p = buf; *p; p++) if (*p == '/' || *p == '\\') last = p + 1;
        *file_part = (uint64_t)(uintptr_t)last;
    }
    return (uint64_t)(need > 0 ? need - 1 : 0);
}

static uint64_t rt_win_get_temp_path_w(uint32_t cap, uint16_t *buf) {
    const char *t = getenv("TMPDIR");
    if (!t || !t[0]) t = "/tmp/";
    char tmp[1024];
    size_t tl = strlen(t);
    snprintf(tmp, sizeof(tmp), "%s%s", t, (tl > 0 && t[tl - 1] == '/') ? "" : "/");
    size_t need = rt_utf8_to_utf16_n(tmp, -1, NULL, 0);
    if (!buf || cap < need) return (uint64_t)need;
    rt_utf8_to_utf16_n(tmp, -1, buf, cap);
    return (uint64_t)(need > 0 ? need - 1 : 0);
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
    uint64_t len = ((uint64_t)len_hi << 32) | len_lo;
    uint64_t end = (len == 0 || start > UINT64_MAX - len) ? UINT64_MAX : (start + len);
    bool excl = (flags & 2u) != 0;

    pthread_mutex_lock(&g_file_locks_mu);
    for (int i = 0; i < RT_MAX_FILE_LOCKS; i++) {
        if (g_file_locks[i].in_use && g_file_locks[i].dev == st.st_dev && g_file_locks[i].ino == st.st_ino
            && g_file_locks[i].fd != fd && g_file_locks[i].start < end && start < g_file_locks[i].end) {
            if (excl || g_file_locks[i].exclusive) {
                pthread_mutex_unlock(&g_file_locks_mu);
                g_last_error = 33; /* ERROR_LOCK_VIOLATION */
                return 0;
            }
        }
    }

    struct flock fl; memset(&fl, 0, sizeof(fl));
    fl.l_type = excl ? F_WRLCK : F_RDLCK;
    fl.l_whence = SEEK_SET;
    fl.l_start = (off_t)start;
    fl.l_len = (off_t)len;
    int cmd = (flags & 1u) ? F_SETLK : F_SETLKW;
    if (fcntl(fd, cmd, &fl) != 0) {
        pthread_mutex_unlock(&g_file_locks_mu);
        g_last_error = 33;
        return 0;
    }

    for (int i = 0; i < RT_MAX_FILE_LOCKS; i++) {
        if (!g_file_locks[i].in_use) {
            g_file_locks[i].in_use = true; g_file_locks[i].fd = fd;
            g_file_locks[i].dev = st.st_dev; g_file_locks[i].ino = st.st_ino;
            g_file_locks[i].start = start; g_file_locks[i].end = end; g_file_locks[i].exclusive = excl;
            break;
        }
    }
    pthread_mutex_unlock(&g_file_locks_mu);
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
    bool other_holds = false;
    pthread_mutex_lock(&g_file_locks_mu);
    for (int i = 0; i < RT_MAX_FILE_LOCKS; i++) {
        if (g_file_locks[i].in_use && g_file_locks[i].fd == fd && g_file_locks[i].start == start && g_file_locks[i].end == end) {
            g_file_locks[i].in_use = false;
            break;
        }
    }
    for (int i = 0; i < RT_MAX_FILE_LOCKS; i++) {
        if (g_file_locks[i].in_use && g_file_locks[i].dev == st.st_dev && g_file_locks[i].ino == st.st_ino
            && g_file_locks[i].start < end && start < g_file_locks[i].end) {
            other_holds = true; break;
        }
    }
    if (!other_holds) {
        struct flock fl; memset(&fl, 0, sizeof(fl));
        fl.l_type = F_UNLCK; fl.l_whence = SEEK_SET;
        fl.l_start = (off_t)start; fl.l_len = (off_t)len;
        fcntl(fd, F_SETLK, &fl);
    }
    pthread_mutex_unlock(&g_file_locks_mu);
    return 1;
}

typedef struct { DIR *dir; char dir_path[1024]; char pattern[256]; } RtFindHandle;

static bool rt_glob_match(const char *pat, const char *str) {
    /* Windows wildcard rule: "*.*" matches extensionless files as well. */
    if (strcmp(pat, "*.*") == 0) return true;
    while (*pat) {
        if (*pat == '*') {
            pat++;
            if (!*pat) return true;
            while (*str) { if (rt_glob_match(pat, str)) return true; str++; }
            return false;
        } else if (*pat == '?' || tolower((unsigned char)*pat) == tolower((unsigned char)*str)) {
            if (!*str) return false;
            pat++; str++;
        } else return false;
    }
    return *str == '\0';
}

static void rt_fill_find_data_w(const char *dir_path, const char *name, void *data) {
    memset(data, 0, 592);
    char full[2048]; snprintf(full, sizeof(full), "%s/%s", dir_path, name);
    struct stat st;
    uint32_t attrs = 0x80u;
    if (stat(full, &st) == 0) {
        if (S_ISDIR(st.st_mode)) attrs = 0x10u;
        uint32_t hi = (uint32_t)((uint64_t)st.st_size >> 32);
        uint32_t lo = (uint32_t)(uint64_t)st.st_size;
        memcpy((uint8_t*)data + 28, &hi, 4);
        memcpy((uint8_t*)data + 32, &lo, 4);
    }
    memcpy((uint8_t*)data + 0, &attrs, 4);
    rt_utf8_to_utf16_n(name, -1, (uint16_t*)((uint8_t*)data + 44), 260);
}

static uint64_t rt_win_find_next_file_w(uint64_t h, void *data) {
    RtFindHandle *fh = (RtFindHandle*)(uintptr_t)h;
    if (!fh || !fh->dir) { g_last_error = 6; return 0; }
    struct dirent *de;
    while ((de = readdir(fh->dir)) != NULL) {
        if (rt_glob_match(fh->pattern, de->d_name)) {
            rt_fill_find_data_w(fh->dir_path, de->d_name, data);
            return 1;
        }
    }
    g_last_error = 18; /* ERROR_NO_MORE_FILES */
    return 0;
}

static uint64_t rt_win_find_first_file_w(const uint16_t *wpat, void *data) {
    char utf8[2048], mapped[2048];
    if (!rt_utf16_to_utf8(wpat, utf8, sizeof(utf8))) return RT_INVALID_HANDLE;
    if (!rt_map_win_path(utf8, mapped, sizeof(mapped))) return RT_INVALID_HANDLE;
    char *slash = strrchr(mapped, '/');
    RtFindHandle *fh = (RtFindHandle*)calloc(1, sizeof(RtFindHandle));
    if (!fh) return RT_INVALID_HANDLE;
    if (slash) {
        *slash = '\0';
        snprintf(fh->dir_path, sizeof(fh->dir_path), "%s", mapped[0] ? mapped : "/");
        snprintf(fh->pattern, sizeof(fh->pattern), "%s", slash + 1);
    } else {
        snprintf(fh->dir_path, sizeof(fh->dir_path), ".");
        snprintf(fh->pattern, sizeof(fh->pattern), "%s", mapped);
    }
    fh->dir = opendir(fh->dir_path);
    if (!fh->dir) { free(fh); g_last_error = 2; return RT_INVALID_HANDLE; }
    if (!rt_win_find_next_file_w((uint64_t)(uintptr_t)fh, data)) {
        closedir(fh->dir); free(fh); g_last_error = 2; return RT_INVALID_HANDLE;
    }
    return (uint64_t)(uintptr_t)fh;
}

static uint64_t rt_win_find_close(uint64_t h) {
    RtFindHandle *fh = (RtFindHandle*)(uintptr_t)h;
    if (!fh || h == RT_INVALID_HANDLE) return 0;
    if (fh->dir) closedir(fh->dir);
    free(fh);
    return 1;
}
"#;

pub const GLUE_FILE_MAPPING_C: &str = r#"
#define RT_HANDLE_MAP_OFFSET 0x200000ULL
#define RT_MAX_FILE_MAPS 64
typedef struct { bool in_use; int fd; uint32_t prot; size_t size; } RtFileMap;
typedef struct { void *addr; size_t len; } RtMapView;
static RtFileMap g_file_maps[RT_MAX_FILE_MAPS];
static RtMapView g_map_views[128];
static pthread_mutex_t g_maps_mu = PTHREAD_MUTEX_INITIALIZER;

static bool rt_close_file_map_handle(uint64_t h) {
    if (h < RT_HANDLE_MAP_OFFSET || h >= RT_HANDLE_MAP_OFFSET + RT_MAX_FILE_MAPS) return false;
    size_t idx = (size_t)(h - RT_HANDLE_MAP_OFFSET);
    pthread_mutex_lock(&g_maps_mu);
    bool ok = g_file_maps[idx].in_use;
    if (ok) {
        if (g_file_maps[idx].fd >= 0) close(g_file_maps[idx].fd);
        g_file_maps[idx].in_use = false;
        g_file_maps[idx].fd = -1;
    }
    pthread_mutex_unlock(&g_maps_mu);
    return ok;
}

static uint64_t rt_win_create_file_mapping(uint64_t hfile, uint32_t fl_protect, uint32_t max_hi, uint32_t max_lo) {
    rt_register_typed_closer(rt_close_file_map_handle);
    int owned_fd = -1;
    size_t req_size = (size_t)(((uint64_t)max_hi << 32) | max_lo);
    if (hfile != RT_INVALID_HANDLE) {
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
    pthread_mutex_unlock(&g_maps_mu);

    uint64_t off = ((uint64_t)off_hi << 32) | off_lo;
    if (len == 0) {
        if (map_sz > off) len = map_sz - (size_t)off;
        else if (fd >= 0) { struct stat st; if (fstat(fd, &st) == 0 && (uint64_t)st.st_size > off) len = (size_t)((uint64_t)st.st_size - off); }
    }
    if (len == 0) len = 4096;
    bool is_copy = (access & 1u) != 0;
    bool is_write = (access & 2u) != 0;
    int prot = PROT_READ | ((is_write || is_copy) ? PROT_WRITE : 0);
    int flags = (fd < 0) ? (MAP_PRIVATE | MAP_ANON) : (is_copy ? MAP_PRIVATE : MAP_SHARED);
    void *p = mmap(NULL, len, prot, flags, fd, (off_t)off);
    if (p == MAP_FAILED) { g_last_error = rt_errno_to_win32(errno); return 0; }
    pthread_mutex_lock(&g_maps_mu);
    for (int i = 0; i < 128; i++) if (!g_map_views[i].addr) { g_map_views[i].addr = p; g_map_views[i].len = len; break; }
    pthread_mutex_unlock(&g_maps_mu);
    return (uint64_t)(uintptr_t)p;
}

static uint64_t rt_win_unmap_view_of_file(void *addr) {
    pthread_mutex_lock(&g_maps_mu);
    for (int i = 0; i < 128; i++) {
        if (g_map_views[i].addr == addr) {
            size_t len = g_map_views[i].len;
            g_map_views[i].addr = NULL;
            pthread_mutex_unlock(&g_maps_mu);
            return (munmap(addr, len) == 0) ? 1ULL : 0ULL;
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
static uint64_t rt_win_get_console_mode(uint64_t h, uint32_t *mode_out) {
    /* POSIX/macOS terminals are UTF-8 byte streams rather than Win32 conhost buffers;
       reporting non-conhost lets Win32 console apps use native UTF-8 WriteFile/ReadFile cleanly. */
    (void)h; (void)mode_out;
    g_last_error = 6;
    return 0;
}

static uint64_t rt_win_set_console_mode(uint64_t h, uint32_t mode) {
    (void)mode;
    int fd = rt_handle_to_fd(h);
    return (fd >= 0 && isatty(fd)) ? 1ULL : 0ULL;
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
    if (fd < 0) return 0;
    size_t cap = (size_t)nchars * 4 + 4;
    char *utf8 = (char*)malloc(cap);
    if (!utf8) return 0;
    size_t ulen = 0;
    rt_utf16_to_utf8_n(wbuf, (int)nchars, utf8, cap, &ulen);
    ssize_t n = write(fd, utf8, ulen);
    free(utf8);
    if (n < 0) return 0;
    if (written) *written = nchars;
    return 1;
}

static uint64_t rt_win_read_console_w(uint64_t h, uint16_t *wbuf, uint32_t max_chars, uint32_t *read_out) {
    int fd = rt_handle_to_fd(h);
    if (fd < 0 || !wbuf || max_chars == 0) return 0;
    char *tmp = (char*)malloc(max_chars + 1);
    if (!tmp) return 0;
    ssize_t n = read(fd, tmp, max_chars);
    if (n < 0) { free(tmp); return 0; }
    size_t wlen = rt_utf8_to_utf16_n(tmp, (int)n, wbuf, max_chars);
    free(tmp);
    if (read_out) *read_out = (uint32_t)wlen;
    return 1;
}
"#;

pub const GLUE_HEAP_C: &str = r#"
#define RT_MAX_VMAPS 256
typedef struct { void *addr; size_t len; } RtVmap;
static RtVmap g_vmaps[RT_MAX_VMAPS];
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

static uint64_t rt_win_virtual_alloc(void *addr, size_t size) {
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    size_t len = (size + page - 1) & ~(page - 1);
    if (len == 0) len = page;
    void *p = mmap(addr, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p == MAP_FAILED) { g_last_error = rt_errno_to_win32(errno); return 0ULL; }
    pthread_mutex_lock(&g_vmaps_mu);
    for (int i = 0; i < RT_MAX_VMAPS; i++) if (!g_vmaps[i].addr) { g_vmaps[i].addr = p; g_vmaps[i].len = len; break; }
    pthread_mutex_unlock(&g_vmaps_mu);
    return (uint64_t)(uintptr_t)p;
}

static uint64_t rt_win_virtual_free(void *addr, size_t size, uint32_t free_type) {
    if (!addr) { g_last_error = 87; return 0; }
    if (free_type & 0x8000u) {
        if (size != 0) { g_last_error = 87; return 0; }
        size_t len = 0;
        pthread_mutex_lock(&g_vmaps_mu);
        for (int i = 0; i < RT_MAX_VMAPS; i++) {
            if (g_vmaps[i].addr == addr) { len = g_vmaps[i].len; g_vmaps[i].addr = NULL; g_vmaps[i].len = 0; break; }
        }
        pthread_mutex_unlock(&g_vmaps_mu);
        if (len == 0) { g_last_error = 87; return 0; }
        return (munmap(addr, len) == 0) ? 1ULL : 0ULL;
    }
    return 1ULL;
}

static uint64_t rt_win_virtual_query(const void *addr, void *buf, size_t len) {
    if (!buf || len < 48) return 0;
    memset(buf, 0, 48);
    uint64_t base = ((uint64_t)(uintptr_t)addr) & ~0xFFFULL;
    uint64_t rsz = 0x10000ULL;
    uint32_t state = 0x1000u, prot = 0x04u, ty = 0x20000u;
    memcpy((uint8_t*)buf + 0, &base, 8);
    memcpy((uint8_t*)buf + 8, &base, 8);
    memcpy((uint8_t*)buf + 16, &prot, 4);
    memcpy((uint8_t*)buf + 24, &rsz, 8);
    memcpy((uint8_t*)buf + 32, &state, 4);
    memcpy((uint8_t*)buf + 36, &prot, 4);
    memcpy((uint8_t*)buf + 40, &ty, 4);
    return 48;
}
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

static void rt_init_cmdline(int argc, char **argv) {
    const char *guest_exe = getenv("ROSETTOST_GUEST_EXE_PATH");
    const char *arg0 = (guest_exe && *guest_exe) ? guest_exe : ((argc > 0 && argv[0]) ? argv[0] : "rosettost_app");
    snprintf(g_exe_path, sizeof(g_exe_path), "%s", arg0);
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

static uint64_t rt_win_get_env_a(const char *name, char *buf, uint32_t size) {
    if (!name) return 0;
    const char *v = getenv(name);
    if (!v) { g_last_error = 203; return 0; }
    size_t len = strlen(v);
    if (buf && size > len) { memcpy(buf, v, len + 1); return (uint64_t)len; }
    return (uint64_t)(len + 1);
}

static uint64_t rt_win_set_env_w(const uint16_t *wname, const uint16_t *wval) {
    char name[512], val[4096];
    if (!rt_utf16_to_utf8(wname, name, sizeof(name))) return 0;
    if (!wval) { unsetenv(name); return 1; }
    if (!rt_utf16_to_utf8(wval, val, sizeof(val))) return 0;
    return setenv(name, val, 1) == 0 ? 1ULL : 0ULL;
}

static uint64_t rt_win_get_env_strings_w(void) {
    size_t total_u16 = 2;
    if (environ) {
        for (char **e = environ; *e; e++) total_u16 += rt_utf8_to_utf16_n(*e, -1, NULL, 0);
    }
    uint16_t *block = (uint16_t*)calloc(total_u16, sizeof(uint16_t));
    if (!block) return 0;
    size_t pos = 0;
    if (environ) {
        for (char **e = environ; *e; e++) {
            pos += rt_utf8_to_utf16_n(*e, -1, block + pos, total_u16 - pos);
        }
    }
    block[pos] = 0;
    return (uint64_t)(uintptr_t)block;
}

static uint64_t rt_win_get_cwd_a(uint32_t cap, char *buf) {
    char tmp[2048];
    if (!getcwd(tmp, sizeof(tmp))) { g_last_error = rt_errno_to_win32(errno); return 0; }
    size_t len = strlen(tmp);
    if (buf && cap > len) { memcpy(buf, tmp, len + 1); return (uint64_t)len; }
    return (uint64_t)(len + 1);
}

static uint64_t rt_win_get_cwd_w(uint32_t cap, uint16_t *buf) {
    char tmp[2048];
    if (!getcwd(tmp, sizeof(tmp))) return 0;
    size_t need = rt_utf8_to_utf16_n(tmp, -1, NULL, 0);
    if (!buf || cap < need) return (uint64_t)need;
    rt_utf8_to_utf16_n(tmp, -1, buf, cap);
    return (uint64_t)(need > 0 ? need - 1 : 0);
}

static uint64_t rt_win_set_cwd_a(const char *dir) {
    char mapped[2048];
    if (!rt_map_win_path(dir, mapped, sizeof(mapped))) return 0;
    if (chdir(mapped) != 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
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

static uint64_t rt_win_get_locale_info_w(uint32_t lctype, uint16_t *dst, int32_t dlen) {
    const char *val = "";
    switch (lctype & 0xFFFFu) {
    case 0x000Eu: val = "."; break; /* LOCALE_SDECIMAL */
    case 0x000Fu: val = ","; break; /* LOCALE_STHOUSAND */
    case 0x0014u: val = "$"; break;
    case 0x1004u: val = "65001"; break;
    default: val = "en-US"; break;
    }
    size_t need = rt_utf8_to_utf16_n(val, -1, NULL, 0);
    if (!dst || dlen == 0) return (uint64_t)need;
    if ((size_t)dlen < need) return 0;
    rt_utf8_to_utf16_n(val, -1, dst, (size_t)dlen);
    return (uint64_t)need;
}

static uint64_t rt_win_format_message_w(uint32_t flags, uint32_t msg_id, uint16_t *buf, uint32_t cap) {
    char msg[128]; snprintf(msg, sizeof(msg), "Win32 error %u", msg_id);
    size_t need = rt_utf8_to_utf16_n(msg, -1, NULL, 0);
    if (!buf) { g_last_error = 87; return 0; }
    if (flags & 0x0100u) { /* FORMAT_MESSAGE_ALLOCATE_BUFFER */
        size_t alloc_chars = need > cap ? need : (size_t)cap;
        uint16_t *out = (uint16_t*)calloc(alloc_chars + 1, sizeof(uint16_t));
        if (!out) { g_last_error = 8; return 0; }
        rt_utf8_to_utf16_n(msg, -1, out, alloc_chars + 1);
        uint64_t ptr_val = (uint64_t)(uintptr_t)out;
        memcpy(buf, &ptr_val, 8);
        return (uint64_t)(need > 0 ? need - 1 : 0);
    }
    if (cap < need) { g_last_error = 122; return 0; }
    rt_utf8_to_utf16_n(msg, -1, buf, cap);
    return (uint64_t)(need > 0 ? need - 1 : 0);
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

static pthread_mutex_t *rt_ensure_srw(void *slot) {
    pthread_mutex_t *m = NULL; memcpy(&m, slot, sizeof(m));
    if (!m) {
        pthread_mutex_lock(&g_srw_init_mu);
        memcpy(&m, slot, sizeof(m));
        if (!m) {
            m = (pthread_mutex_t*)calloc(1, sizeof(pthread_mutex_t));
            pthread_mutex_init(m, NULL);
            memcpy(slot, &m, sizeof(m));
        }
        pthread_mutex_unlock(&g_srw_init_mu);
    }
    return m;
}
static void rt_win_acquire_srw(void *slot) { if (slot) pthread_mutex_lock(rt_ensure_srw(slot)); }
static uint64_t rt_win_try_acquire_srw(void *slot) { return (slot && pthread_mutex_trylock(rt_ensure_srw(slot)) == 0) ? 1ULL : 0ULL; }
static void rt_win_release_srw(void *slot) { if (slot) pthread_mutex_unlock(rt_ensure_srw(slot)); }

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
#define RT_MAX_TLS 128
#define RT_HANDLE_THREAD_OFFSET 0x300000ULL
#define RT_MAX_THREADS 64

static bool g_tls_used[RT_MAX_TLS];
static pthread_key_t g_tls_keys[RT_MAX_TLS];
static pthread_mutex_t g_tls_mu = PTHREAD_MUTEX_INITIALIZER;

static uint64_t rt_win_tls_alloc(void) {
    pthread_mutex_lock(&g_tls_mu);
    for (uint32_t i = 0; i < RT_MAX_TLS; i++) {
        if (!g_tls_used[i]) {
            if (pthread_key_create(&g_tls_keys[i], NULL) != 0) break;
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
    pthread_key_delete(g_tls_keys[idx]);
    g_tls_used[idx] = false;
    pthread_mutex_unlock(&g_tls_mu);
    return 1;
}
static uint64_t rt_win_tls_get(uint32_t idx) {
    if (idx >= RT_MAX_TLS || !g_tls_used[idx]) return 0;
    return (uint64_t)(uintptr_t)pthread_getspecific(g_tls_keys[idx]);
}
static uint64_t rt_win_tls_set(uint32_t idx, uint64_t val) {
    if (idx >= RT_MAX_TLS || !g_tls_used[idx]) return 0;
    return (pthread_setspecific(g_tls_keys[idx], (void*)(uintptr_t)val) == 0) ? 1ULL : 0ULL;
}

typedef struct {
    bool in_use;
    bool finished;
    bool handle_closed;
    uint64_t start_va;
    uint64_t param;
    pthread_t tid;
    pthread_mutex_t mu;
    pthread_cond_t cv;
} RtThreadSlot;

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
    g_threads[idx].handle_closed = true;
    rt_maybe_reap_thread_locked(&g_threads[idx]);
    pthread_mutex_unlock(&g_threads_mu);
    return true;
}

static void *rt_thread_trampoline(void *p) {
    RtThreadSlot *slot = (RtThreadSlot*)p;
    const size_t stack_size = 4 * 1024 * 1024;
    void *stack = mmap(NULL, stack_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    CpuState cpu; memset(&cpu, 0, sizeof(cpu));
    fesetround(FE_TONEAREST); /* Windows starts threads with the default MXCSR (rt_mxcsr 0x1F80). */
#ifdef RT_ARCH_ARM64
    cpu.sp = ((uint64_t)(uintptr_t)stack + stack_size - 0x100ULL) & ~0xFULL;
    cpu.x[18] = rt_teb_base();
    cpu.x[0] = slot->param;
    rt_a64_thread_start();
    rt_call_indirect(&cpu, slot->start_va, 0ULL);
    uint64_t ret_val = cpu.x[0];
#else
    cpu.rsp = ((uint64_t)(uintptr_t)stack + stack_size - 0x100ULL) & ~0xFULL;
    cpu.rcx = slot->param;
    rt_call_indirect(&cpu, slot->start_va, 0ULL);
    uint64_t ret_val = cpu.rax;
#endif
    munmap(stack, stack_size);

    pthread_mutex_lock(&g_threads_mu);
    pthread_mutex_lock(&slot->mu);
    slot->finished = true;
    pthread_cond_broadcast(&slot->cv);
    pthread_mutex_unlock(&slot->mu);
    rt_maybe_reap_thread_locked(slot);
    pthread_mutex_unlock(&g_threads_mu);
    return (void*)(uintptr_t)ret_val;
}

static uint64_t rt_win_create_thread(uint64_t start_va, uint64_t param, uint32_t *tid_out) {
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
    slot->start_va = start_va;
    slot->param = param;
    pthread_mutex_init(&slot->mu, NULL);
    pthread_cond_init(&slot->cv, NULL);
    if (pthread_create(&slot->tid, NULL, rt_thread_trampoline, slot) != 0) {
        pthread_mutex_destroy(&slot->mu);
        pthread_cond_destroy(&slot->cv);
        slot->in_use = false;
        pthread_mutex_unlock(&g_threads_mu);
        return 0;
    }
    pthread_detach(slot->tid);
    if (tid_out) *tid_out = (uint32_t)(idx + 1);
    pthread_mutex_unlock(&g_threads_mu);
    return RT_HANDLE_THREAD_OFFSET + idx;
}

static uint64_t rt_win_wait_single(uint64_t h, uint32_t ms) {
    if (h < RT_HANDLE_THREAD_OFFSET || h >= RT_HANDLE_THREAD_OFFSET + RT_MAX_THREADS) {
        g_last_error = 6; return 0xFFFFFFFFULL;
    }
    size_t idx = (size_t)(h - RT_HANDLE_THREAD_OFFSET);
    pthread_mutex_lock(&g_threads_mu);
    RtThreadSlot *slot = &g_threads[idx];
    if (!slot->in_use || slot->handle_closed) {
        pthread_mutex_unlock(&g_threads_mu);
        g_last_error = 6; return 0xFFFFFFFFULL;
    }
    pthread_mutex_lock(&slot->mu);
    pthread_mutex_unlock(&g_threads_mu);
    if (ms == 0xFFFFFFFFu) {
        while (!slot->finished) pthread_cond_wait(&slot->cv, &slot->mu);
        pthread_mutex_unlock(&slot->mu);
        return 0; /* WAIT_OBJECT_0 */
    }
    if (!slot->finished && ms > 0) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        uint64_t ns = (uint64_t)ts.tv_nsec + (uint64_t)(ms % 1000u) * 1000000ULL;
        ts.tv_sec += (time_t)(ms / 1000u + ns / 1000000000ULL);
        ts.tv_nsec = (long)(ns % 1000000000ULL);
        while (!slot->finished) {
            if (pthread_cond_timedwait(&slot->cv, &slot->mu, &ts) == ETIMEDOUT) break;
        }
    }
    bool done = slot->finished;
    pthread_mutex_unlock(&slot->mu);
    return done ? 0ULL : 258ULL; /* WAIT_OBJECT_0 : WAIT_TIMEOUT */
}
"#;

pub const GLUE_DYNAMIC_LOADER_C: &str = r#"
static uint64_t rt_win_load_library_a(const char *name) {
    if (!name) return 0;
    return rt_find_loaded_module(name);
}

static uint64_t rt_win_load_library_w(const uint16_t *wname) {
    if (!wname) return 0;
    char utf8[512];
    if (!rt_utf16_to_utf8(wname, utf8, sizeof(utf8))) return 0;
    return rt_find_loaded_module(utf8);
}

static uint64_t rt_win_get_proc_address(uint64_t hmod, const char *name) {
    if (!name) return 0;
    if (hmod == RT_KERNEL32_MOD_HANDLE) {
        if ((uintptr_t)name < 0x10000) return 0;
        for (size_t i = 0; g_api_name_table[i].name != NULL; i++) {
            if (strcmp(g_api_name_table[i].name, name) == 0) {
                return (uint64_t)(uintptr_t)&g_api_sentinels[g_api_name_table[i].idx];
            }
        }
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
