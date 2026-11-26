//! C runtime support for lifted Windows ARM64 code: the FP/SIMD register file, FPCR/FPSR, the
//! exclusive monitor, and helpers that reproduce AArch64 semantics where host C differs
//! (default NaN, NaN propagation order, saturating float-to-int conversion, FMIN/FMAX zeros).

/// Declarations and inline helpers, emitted into the common header of ARM64 modules only.
pub const ARM64_HELPERS_H: &str = r#"
/* --- ARM64 FP/SIMD state --- */
typedef union RtA64V {
    uint8_t u8[16]; int8_t i8[16]; uint16_t u16[8]; int16_t i16[8];
    uint32_t u32[4]; int32_t i32[4]; uint64_t u64[2]; int64_t i64[2];
    float f32[4]; double f64[2];
} RtA64V;
/* Each guest thread runs on its own host thread, so this state is thread-local rather than part of
 * CpuState. Guest code reaches it only through the helpers and expressions the lifter emits. */
extern _Thread_local RtA64V rt_a64_v[32];
extern _Thread_local uint64_t rt_a64_fpcr;
extern _Thread_local uint64_t rt_a64_fpsr;
/* Exclusive monitor for LDXR/STXR: one reservation per thread (address, size, value seen). */
extern _Thread_local uint64_t rt_a64_excl_addr;
extern _Thread_local uint64_t rt_a64_excl_val;
extern _Thread_local uint32_t rt_a64_excl_size;

/* Writes to a B/H/S/D register zero the rest of the 128-bit V register. */
static inline void rt_a64_set_u64(unsigned n, uint64_t v) { rt_a64_v[n].u64[0] = v; rt_a64_v[n].u64[1] = 0; }
static inline void rt_a64_set_f32(unsigned n, float v) { uint32_t b; memcpy(&b, &v, 4); rt_a64_set_u64(n, b); }
static inline void rt_a64_set_f64(unsigned n, double v) { uint64_t b; memcpy(&b, &v, 8); rt_a64_set_u64(n, b); }
static inline RtA64V rt_a64_load_q(uint64_t a) { RtA64V v; memcpy(&v, (const void *)(uintptr_t)a, 16); return v; }
static inline void rt_a64_store_q(uint64_t a, RtA64V v) { memcpy((void *)(uintptr_t)a, &v, 16); }

static inline void rt_a64_set_fpcr(uint64_t v) {
    static const int modes[4] = { FE_TONEAREST, FE_UPWARD, FE_DOWNWARD, FE_TOWARDZERO };
    rt_a64_fpcr = v & 0xFFFFFFFFULL;
    fesetround(modes[(v >> 22) & 3]); /* FPCR.RMode; the host FP environment is per thread too */
}
/* FPSR's cumulative exception bits (IOC, DZC, OFC, UFC, IXC) are the host's exception flags, which
 * the lifted FP operations raise as they run; the other bits are what MSR FPSR stored.
 * shortcut: QC (saturation) and IDC (input denormal) are never set by instructions, and paths the
 * helpers handle in C without a host FP operation (NaN operands, saturating FCVT*) raise nothing.
 * Model them if a guest turns out to depend on those flags. */
static inline uint64_t rt_a64_get_fpsr(void) {
    int f = fetestexcept(FE_ALL_EXCEPT);
    return (rt_a64_fpsr & ~0x1FULL) | ((f & FE_INVALID) ? 0x01u : 0u) | ((f & FE_DIVBYZERO) ? 0x02u : 0u) |
           ((f & FE_OVERFLOW) ? 0x04u : 0u) | ((f & FE_UNDERFLOW) ? 0x08u : 0u) | ((f & FE_INEXACT) ? 0x10u : 0u);
}
static inline void rt_a64_set_fpsr(uint64_t v) {
    rt_a64_fpsr = v & 0xFFFFFFFFULL;
    feclearexcept(FE_ALL_EXCEPT);
    int f = ((v & 0x01) ? FE_INVALID : 0) | ((v & 0x02) ? FE_DIVBYZERO : 0) | ((v & 0x04) ? FE_OVERFLOW : 0) |
            ((v & 0x08) ? FE_UNDERFLOW : 0) | ((v & 0x10) ? FE_INEXACT : 0);
    if (f) feraiseexcept(f); /* exceptions are masked, so this only sets the flags */
}
/* A new guest thread starts with FPCR = FPSR = 0 (the thread-locals above start at zero), but its
 * host thread inherits the creator's rounding mode and flags. Called at guest thread entry. */
static inline void rt_a64_thread_start(void) {
    fesetround(FE_TONEAREST);
    feclearexcept(FE_ALL_EXCEPT);
}
static inline uint64_t rt_a64_get_nzcv(const CpuState *c) {
    return ((uint64_t)(c->sf != 0) << 31) | ((uint64_t)(c->zf != 0) << 30) |
           ((uint64_t)(c->cf != 0) << 29) | ((uint64_t)(c->of != 0) << 28);
}
static inline void rt_a64_set_nzcv(CpuState *c, uint64_t v) {
    c->sf = (v >> 31) & 1; c->zf = (v >> 30) & 1; c->cf = (v >> 29) & 1; c->of = (v >> 28) & 1;
}

/* --- ARM64 integer helpers --- */
static inline uint64_t rt_a64_adc64(CpuState *c, uint64_t a, uint64_t b, int set_flags) {
    unsigned __int128 r = (unsigned __int128)a + b + (c->cf ? 1u : 0u);
    uint64_t res = (uint64_t)r;
    if (set_flags) {
        c->cf = (uint8_t)(r >> 64); c->zf = (res == 0); c->sf = (uint8_t)(res >> 63);
        c->of = (uint8_t)((((a ^ res) & (b ^ res)) >> 63) & 1u);
    }
    return res;
}
static inline uint64_t rt_a64_adc32(CpuState *c, uint64_t a_in, uint64_t b_in, int set_flags) {
    uint32_t a = (uint32_t)a_in, b = (uint32_t)b_in;
    uint64_t r = (uint64_t)a + b + (c->cf ? 1u : 0u);
    uint32_t res = (uint32_t)r;
    if (set_flags) {
        c->cf = (uint8_t)(r >> 32); c->zf = (res == 0); c->sf = (uint8_t)(res >> 31);
        c->of = (uint8_t)((((a ^ res) & (b ^ res)) >> 31) & 1u);
    }
    return res;
}
static inline uint64_t rt_a64_clz(unsigned bits, uint64_t x) {
    if (bits == 32) { uint32_t v = (uint32_t)x; return v ? (uint64_t)__builtin_clz(v) : 32u; }
    return x ? (uint64_t)__builtin_clzll(x) : 64u;
}
/* Leading bits after the sign bit that equal it. */
static inline uint64_t rt_a64_cls(unsigned bits, uint64_t x) {
    if (bits == 32) { uint32_t v = (uint32_t)x; return (uint64_t)__builtin_clz((v ^ (v << 1)) | 1u); }
    return (uint64_t)__builtin_clzll((x ^ (x << 1)) | 1ULL);
}
static inline uint64_t rt_a64_rbit64(uint64_t x) {
    x = ((x >> 1) & 0x5555555555555555ULL) | ((x & 0x5555555555555555ULL) << 1);
    x = ((x >> 2) & 0x3333333333333333ULL) | ((x & 0x3333333333333333ULL) << 2);
    x = ((x >> 4) & 0x0F0F0F0F0F0F0F0FULL) | ((x & 0x0F0F0F0F0F0F0F0FULL) << 4);
    return __builtin_bswap64(x);
}
static inline uint64_t rt_a64_rev16(uint64_t x) {
    return ((x >> 8) & 0x00FF00FF00FF00FFULL) | ((x & 0x00FF00FF00FF00FFULL) << 8);
}
static inline uint64_t rt_a64_rev32(uint64_t x) {
    x = __builtin_bswap64(x);
    return (x >> 32) | (x << 32);
}

/* --- ARM64 floating point: NaN handling follows the ARM ARM (FPCR.DN = 0) --- */
#define RT_A64_FP_HELPERS(T, S, UT, SIGN, QBIT, DEFNAN, SQRT, FMA)                              \
static inline UT rt_a64_bits_##S(T x) { UT u; memcpy(&u, &x, sizeof u); return u; }           \
static inline T rt_a64_from_##S(UT u) { T x; memcpy(&x, &u, sizeof x); return x; }            \
static inline int rt_a64_issnan_##S(T x) { return x != x && !(rt_a64_bits_##S(x) & QBIT); }   \
static inline T rt_a64_quiet_##S(T x) { return rt_a64_from_##S(rt_a64_bits_##S(x) | QBIT); }  \
static inline T rt_a64_defnan_##S(void) { return rt_a64_from_##S(DEFNAN); }                   \
static inline T rt_a64_fneg_##S(T x) { return rt_a64_from_##S(rt_a64_bits_##S(x) ^ SIGN); }   \
static inline T rt_a64_fabs_##S(T x) { return rt_a64_from_##S(rt_a64_bits_##S(x) & ~SIGN); }  \
static inline T rt_a64_nan1_##S(T a) { return rt_a64_issnan_##S(a) ? rt_a64_quiet_##S(a) : a; } \
/* Signalling NaNs win over quiet ones, then the first operand wins. */                        \
static inline T rt_a64_nan2_##S(T a, T b) {                                                    \
    if (rt_a64_issnan_##S(a)) return rt_a64_quiet_##S(a);                                      \
    if (rt_a64_issnan_##S(b)) return rt_a64_quiet_##S(b);                                      \
    return (a != a) ? a : b;                                                                   \
}                                                                                              \
/* An invalid operation yields the ARM default NaN (positive), not the x86 one (negative). */  \
static inline T rt_a64_fixnan_##S(T r) { return (r != r) ? rt_a64_defnan_##S() : r; }         \
static inline T rt_a64_fadd_##S(T a, T b) {                                                    \
    if (__builtin_expect(a != a || b != b, 0)) return rt_a64_nan2_##S(a, b);                   \
    return rt_a64_fixnan_##S(a + b);                                                           \
}                                                                                              \
static inline T rt_a64_fsub_##S(T a, T b) {                                                    \
    if (__builtin_expect(a != a || b != b, 0)) return rt_a64_nan2_##S(a, b);                   \
    return rt_a64_fixnan_##S(a - b);                                                           \
}                                                                                              \
static inline T rt_a64_fmul_##S(T a, T b) {                                                    \
    if (__builtin_expect(a != a || b != b, 0)) return rt_a64_nan2_##S(a, b);                   \
    return rt_a64_fixnan_##S(a * b);                                                           \
}                                                                                              \
static inline T rt_a64_fdiv_##S(T a, T b) {                                                    \
    if (__builtin_expect(a != a || b != b, 0)) return rt_a64_nan2_##S(a, b);                   \
    return rt_a64_fixnan_##S(a / b);                                                           \
}                                                                                              \
static inline T rt_a64_fsqrt_##S(T a) {                                                        \
    if (a != a) return rt_a64_nan1_##S(a);                                                     \
    if (a < 0) return rt_a64_defnan_##S();                                                     \
    return SQRT(a);                                                                            \
}                                                                                              \
/* FMAX/FMIN: any NaN propagates; +0 is larger than -0. */                                     \
static inline T rt_a64_fmax_##S(T a, T b) {                                                    \
    if (a != a || b != b) return rt_a64_nan2_##S(a, b);                                        \
    if (a == b) return (rt_a64_bits_##S(a) & SIGN) ? b : a;                                    \
    return a > b ? a : b;                                                                      \
}                                                                                              \
static inline T rt_a64_fmin_##S(T a, T b) {                                                    \
    if (a != a || b != b) return rt_a64_nan2_##S(a, b);                                        \
    if (a == b) return (rt_a64_bits_##S(a) & SIGN) ? a : b;                                    \
    return a < b ? a : b;                                                                      \
}                                                                                              \
/* FMAXNM/FMINNM: a quiet NaN loses against a number. */                                       \
static inline T rt_a64_fmaxnm_##S(T a, T b) {                                                  \
    if (a != a && b == b && !rt_a64_issnan_##S(a)) return b;                                   \
    if (b != b && a == a && !rt_a64_issnan_##S(b)) return a;                                   \
    return rt_a64_fmax_##S(a, b);                                                              \
}                                                                                              \
static inline T rt_a64_fminnm_##S(T a, T b) {                                                  \
    if (a != a && b == b && !rt_a64_issnan_##S(a)) return b;                                   \
    if (b != b && a == a && !rt_a64_issnan_##S(b)) return a;                                   \
    return rt_a64_fmin_##S(a, b);                                                              \
}                                                                                              \
/* Fused addend + n * m with ARM's NaN order (addend first) and the QNaN + inf*0 rule. */      \
static inline T rt_a64_fmadd_##S(T addend, T n, T m) {                                         \
    if (__builtin_expect(addend != addend || n != n || m != m, 0)) {                           \
        int inf_times_zero = (__builtin_isinf(n) && m == 0) || (n == 0 && __builtin_isinf(m)); \
        if (addend != addend && !rt_a64_issnan_##S(addend) && inf_times_zero)                  \
            return rt_a64_defnan_##S();                                                        \
        if (rt_a64_issnan_##S(addend)) return rt_a64_quiet_##S(addend);                        \
        if (rt_a64_issnan_##S(n)) return rt_a64_quiet_##S(n);                                  \
        if (rt_a64_issnan_##S(m)) return rt_a64_quiet_##S(m);                                  \
        if (addend != addend) return addend;                                                   \
        return (n != n) ? n : m;                                                               \
    }                                                                                          \
    return rt_a64_fixnan_##S(FMA(n, m, addend));                                               \
}                                                                                              \
/* FCMP: unordered sets NZCV = 0011. */                                                        \
static inline void rt_a64_fcmp_##S(CpuState *c, T a, T b) {                                    \
    if (a != a || b != b) { c->sf = 0; c->zf = 0; c->cf = 1; c->of = 1; }                      \
    else if (a == b) { c->sf = 0; c->zf = 1; c->cf = 1; c->of = 0; }                           \
    else if (a < b) { c->sf = 1; c->zf = 0; c->cf = 0; c->of = 0; }                            \
    else { c->sf = 0; c->zf = 0; c->cf = 1; c->of = 0; }                                       \
}

RT_A64_FP_HELPERS(float, f32, uint32_t, 0x80000000u, 0x00400000u, 0x7FC00000u, __builtin_sqrtf, __builtin_fmaf)
RT_A64_FP_HELPERS(double, f64, uint64_t, 0x8000000000000000ULL, 0x0008000000000000ULL, 0x7FF8000000000000ULL, __builtin_sqrt, __builtin_fma)

/* Round-to-integral modes: 0 = nearest even, 1 = +inf, 2 = -inf, 3 = zero, 4 = nearest away,
 * 5 = current mode (FRINTX), 6 = current mode without inexact (FRINTI). */
static inline double rt_a64_round_even(double v) {
    if (!(__builtin_fabs(v) < 4503599627370496.0)) return v; /* NaN, infinity or already integral */
    double t = __builtin_floor(v), d = v - t;
    if (d > 0.5 || (d == 0.5 && __builtin_floor(t * 0.5) != t * 0.5)) t += 1.0;
    return __builtin_copysign(t, v);
}
static inline double rt_a64_round(double v, unsigned mode) {
    switch (mode) {
    case 0: return rt_a64_round_even(v);
    case 1: return __builtin_ceil(v);
    case 2: return __builtin_floor(v);
    case 3: return __builtin_trunc(v);
    case 4: return __builtin_round(v);
    case 5: return __builtin_rint(v);
    default: return __builtin_nearbyint(v);
    }
}
static inline double rt_a64_frint_f64(double v, unsigned mode) {
    return (v != v) ? rt_a64_nan1_f64(v) : rt_a64_round(v, mode);
}
static inline float rt_a64_frint_f32(float v, unsigned mode) {
    return (v != v) ? rt_a64_nan1_f32(v) : (float)rt_a64_round((double)v, mode);
}
/* Float to integer: round with the given mode, saturate, NaN gives 0. Floats convert to double
 * exactly, so one helper per destination width covers both source precisions. */
static inline int64_t rt_a64_cvt_s64(double v, unsigned mode) {
    if (v != v) return 0;
    double r = rt_a64_round(v, mode);
    if (r >= 9223372036854775808.0) return INT64_MAX;
    if (r < -9223372036854775808.0) return INT64_MIN;
    return (int64_t)r;
}
static inline uint64_t rt_a64_cvt_u64(double v, unsigned mode) {
    if (v != v) return 0;
    double r = rt_a64_round(v, mode);
    if (r >= 18446744073709551616.0) return UINT64_MAX;
    if (r < 0) return 0;
    return (uint64_t)r;
}
static inline int32_t rt_a64_cvt_s32(double v, unsigned mode) {
    if (v != v) return 0;
    double r = rt_a64_round(v, mode);
    if (r >= 2147483648.0) return INT32_MAX;
    if (r < -2147483648.0) return INT32_MIN;
    return (int32_t)r;
}
static inline uint32_t rt_a64_cvt_u32(double v, unsigned mode) {
    if (v != v) return 0;
    double r = rt_a64_round(v, mode);
    if (r >= 4294967296.0) return UINT32_MAX;
    if (r < 0) return 0;
    return (uint32_t)r;
}
"#;

/// Storage for the thread-local ARM64 state declared in [`ARM64_HELPERS_H`].
pub const ARM64_STATE_C: &str = r#"
_Thread_local RtA64V rt_a64_v[32];
_Thread_local uint64_t rt_a64_fpcr;
_Thread_local uint64_t rt_a64_fpsr;
_Thread_local uint64_t rt_a64_excl_addr;
_Thread_local uint64_t rt_a64_excl_val;
_Thread_local uint32_t rt_a64_excl_size;
"#;
