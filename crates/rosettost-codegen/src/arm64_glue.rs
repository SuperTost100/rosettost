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
extern _Thread_local uint64_t rt_a64_excl_val_hi; /* upper half for LDXP/STXP of two X registers */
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
#if defined(__aarch64__)
    /* The host FPSR has the guest's flag layout. Write it directly: on Apple Silicon,
       feraiseexcept(FE_UNDERFLOW) also sets the inexact flag. */
    uint64_t h;
    __asm__ volatile("mrs %0, fpsr" : "=r"(h));
    h = (h & ~0x1FULL) | (v & 0x1FULL);
    __asm__ volatile("msr fpsr, %0" : : "r"(h));
#else
    feclearexcept(FE_ALL_EXCEPT);
    int f = ((v & 0x01) ? FE_INVALID : 0) | ((v & 0x02) ? FE_DIVBYZERO : 0) | ((v & 0x04) ? FE_OVERFLOW : 0) |
            ((v & 0x08) ? FE_UNDERFLOW : 0) | ((v & 0x10) ? FE_INEXACT : 0);
    if (f) feraiseexcept(f); /* exceptions are masked, so this only sets the flags */
#endif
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

/* --- ARM64 crypto extensions, CRC32, polynomial multiply (bodies in the runtime file) --- */
/* Each takes V register numbers and reads every operand before writing Vd. */
void rt_a64_aes(unsigned op, unsigned d, unsigned n); /* 0 AESE, 1 AESD, 2 AESMC, 3 AESIMC */
/* 0 SHA1C, 1 SHA1P, 2 SHA1M, 3 SHA1SU0, 4 SHA1H, 5 SHA1SU1 */
void rt_a64_sha1(unsigned op, unsigned d, unsigned n, unsigned m);
/* 0 SHA256H, 1 SHA256H2, 2 SHA256SU1, 3 SHA256SU0 */
void rt_a64_sha256(unsigned op, unsigned d, unsigned n, unsigned m);
/* 0 SHA512H, 1 SHA512H2, 2 SHA512SU1, 3 SHA512SU0 */
void rt_a64_sha512(unsigned op, unsigned d, unsigned n, unsigned m);
/* PMULL/PMULL2: `size` 0 multiplies 8 bytes into 8 halfwords, 3 one doubleword into a quadword. */
void rt_a64_pmull(unsigned d, unsigned n, unsigned m, unsigned size, int upper);
/* CRC32{B,H,W,X} and CRC32C{B,H,W,X}: the low `bytes` bytes of `val`, reflected polynomials. */
uint32_t rt_a64_crc32(uint32_t acc, uint64_t val, unsigned bytes, int castagnoli);

/* PSTATE.DIT. It only changes timing, so storing it is exact; on an ARM64 host the real bit is
 * set too, so the host instructions the helpers use keep their data-independent timing. */
extern _Thread_local uint64_t rt_a64_dit;
static inline void rt_a64_set_dit(uint64_t v) {
    rt_a64_dit = v & (1ULL << 24);
#if defined(__aarch64__)
    __asm__ volatile("msr s3_3_c4_c2_5, %0" : : "r"(rt_a64_dit));
#endif
}

/* 128-bit compare-and-swap for CASP and STXP of two X registers. */
static inline int rt_a64_cas128(uint64_t addr, unsigned __int128 *expected, unsigned __int128 desired) {
#if defined(__x86_64__)
    /* cmpxchg16b directly: the __int128 builtins need -mcx16 or libatomic on x86-64. */
    uint64_t lo = (uint64_t)*expected, hi = (uint64_t)(*expected >> 64);
    unsigned char ok;
    __asm__ volatile("lock cmpxchg16b %1\n\tsete %0"
                     : "=q"(ok), "+m"(*(volatile unsigned __int128 *)(uintptr_t)addr), "+a"(lo), "+d"(hi)
                     : "b"((uint64_t)desired), "c"((uint64_t)(desired >> 64))
                     : "memory", "cc");
    *expected = ((unsigned __int128)hi << 64) | lo;
    return ok;
#else
    return __atomic_compare_exchange_n((unsigned __int128 *)(uintptr_t)addr, expected, desired, 0,
                                       __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
#endif
}

/* --- What the guest is told about the CPU: exactly the extensions the lifter implements --- */
/* ID_AA64ISAR0_EL1: AES = 2 (with PMULL), SHA1 = 1, SHA2 = 2 (with SHA512), CRC32 = 1,
 * Atomic = 2 (LSE), SHA3 = 1. RDM, SM3, SM4, DotProd, FHM, TS and RNDR are not implemented. */
#define RT_A64_ID_AA64ISAR0 0x0000000100212120ULL
/* ID_AA64ISAR1_EL1: LRCPC = 1 (LDAPR). No pointer authentication, JSCVT, FCMA or BF16. */
#define RT_A64_ID_AA64ISAR1 0x0000000000100000ULL
/* ID_AA64PFR0_EL1: EL0 and EL1 in AArch64 only, FP and AdvSIMD without FP16, DIT = 1. */
#define RT_A64_ID_AA64PFR0 0x0001000000000011ULL
uint64_t rt_a64_processor_feature(uint32_t pf);

/* --- setjmp/longjmp the guest implements itself (MinGW's __mingw_setjmp/__mingw_longjmp) ---
 * The guest functions still save and restore the guest registers in the guest buffer. What
 * they cannot do is return into a lifted function that is further up the native stack, so the
 * lifted caller of setjmp also runs a native setjmp, registered under the guest buffer's
 * address, and a call to longjmp ends with a native longjmp to it.
 * The lifted function's record is volatile: a later setjmp in the same function changes it after
 * an earlier one's _setjmp, and only a volatile automatic object keeps such a change across the
 * longjmp back to that earlier one. */
#include <setjmp.h>
struct RtA64SjEntry;
typedef struct RtA64SjFrame {
    volatile struct RtA64SjFrame *outer;
    struct RtA64SjEntry *entries;
    int active;
    /* The lowest address of the function's frame records when it also has an exception resume
       record (see eh/header.h); null means this record. */
    const void *low;
} RtA64SjFrame;
jmp_buf *rt_a64_sj_prepare(uint64_t guest_buf, volatile RtA64SjFrame *frame);
void rt_a64_sj_frame_end(volatile RtA64SjFrame *frame);
_Noreturn void rt_a64_sj_jump(uint64_t guest_buf);
/* Frames deeper on the native stack than `limit` are gone: an exception resumed an outer frame. */
void rt_a64_sj_drop_below(const void *limit);
/* Read-only registry keys Windows provides about the CPU (HKLM\HARDWARE\...\CentralProcessor). */
bool rt_a64_reg_builtin(const char *entry_key, uint32_t *type_out, uint8_t **data_out, size_t *len_out);
void rt_a64_reg_builtin_each(void (*fn)(const char *entry_key, void *ctx), void *ctx);
"#;

/// Storage for the thread-local ARM64 state declared in [`ARM64_HELPERS_H`], and the bodies of
/// the larger helpers.
pub const ARM64_STATE_C: &str = r#"
_Thread_local RtA64V rt_a64_v[32];
_Thread_local uint64_t rt_a64_fpcr;
_Thread_local uint64_t rt_a64_fpsr;
_Thread_local uint64_t rt_a64_excl_addr;
_Thread_local uint64_t rt_a64_excl_val;
_Thread_local uint64_t rt_a64_excl_val_hi;
_Thread_local uint32_t rt_a64_excl_size;
_Thread_local uint64_t rt_a64_dit;

#if defined(__aarch64__)
#include <arm_neon.h>
#include <arm_acle.h>
#endif
#ifdef __APPLE__
#include <sys/sysctl.h>
#endif

/* ---- AES ---- */
#if !(defined(__aarch64__) && defined(__ARM_FEATURE_AES))
static const uint8_t rt_a64_aes_sbox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16,
};
static uint8_t rt_a64_aes_inv_sbox[256];
static pthread_once_t rt_a64_aes_once = PTHREAD_ONCE_INIT;
static void rt_a64_aes_init(void) {
    for (int i = 0; i < 256; i++) rt_a64_aes_inv_sbox[rt_a64_aes_sbox[i]] = (uint8_t)i;
}
#endif
static inline uint8_t rt_a64_xtime(uint8_t x) { return (uint8_t)((x << 1) ^ ((x >> 7) * 0x1b)); }
/* GF(2^8) product with the AES polynomial, without data-dependent branches. */
static inline uint8_t rt_a64_gmul(uint8_t a, uint8_t b) {
    uint8_t r = 0;
    for (int i = 0; i < 8; i++) {
        r ^= (uint8_t)(-(b & 1) & a);
        a = rt_a64_xtime(a);
        b >>= 1;
    }
    return r;
}
/* The state is column-major as in FIPS-197: byte r + 4c of the vector is row r, column c. */
void rt_a64_aes(unsigned op, unsigned d, unsigned n) {
#if defined(__aarch64__) && defined(__ARM_FEATURE_AES)
    uint8x16_t vd = vld1q_u8(rt_a64_v[d].u8), vn = vld1q_u8(rt_a64_v[n].u8), r;
    switch (op) {
    case 0: r = vaeseq_u8(vd, vn); break;
    case 1: r = vaesdq_u8(vd, vn); break;
    case 2: r = vaesmcq_u8(vn); break;
    default: r = vaesimcq_u8(vn); break;
    }
    vst1q_u8(rt_a64_v[d].u8, r);
#else
    /* shortcut: the S-box lookups index a table with secret bytes, so this fallback (used only on
     * non-ARM64 hosts such as the Linux test machine) is not constant-time. ARM64 hosts use the
     * AES instructions above. Replace with a bitsliced S-box if the fallback ever ships. */
    uint8_t s[16], r[16];
    memcpy(s, rt_a64_v[n].u8, 16);
    if (op <= 1) {
        pthread_once(&rt_a64_aes_once, rt_a64_aes_init);
        for (int i = 0; i < 16; i++) s[i] ^= rt_a64_v[d].u8[i];
        for (int c = 0; c < 4; c++) {
            for (int row = 0; row < 4; row++) {
                if (op == 0) /* ShiftRows then SubBytes */
                    r[row + 4 * c] = rt_a64_aes_sbox[s[row + 4 * ((c + row) & 3)]];
                else /* InvShiftRows then InvSubBytes */
                    r[row + 4 * ((c + row) & 3)] = rt_a64_aes_inv_sbox[s[row + 4 * c]];
            }
        }
    } else {
        for (int c = 0; c < 4; c++) {
            uint8_t a0 = s[4 * c], a1 = s[4 * c + 1], a2 = s[4 * c + 2], a3 = s[4 * c + 3];
            if (op == 2) { /* MixColumns */
                r[4 * c] = (uint8_t)(rt_a64_xtime(a0) ^ rt_a64_xtime(a1) ^ a1 ^ a2 ^ a3);
                r[4 * c + 1] = (uint8_t)(a0 ^ rt_a64_xtime(a1) ^ rt_a64_xtime(a2) ^ a2 ^ a3);
                r[4 * c + 2] = (uint8_t)(a0 ^ a1 ^ rt_a64_xtime(a2) ^ rt_a64_xtime(a3) ^ a3);
                r[4 * c + 3] = (uint8_t)(rt_a64_xtime(a0) ^ a0 ^ a1 ^ a2 ^ rt_a64_xtime(a3));
            } else { /* InvMixColumns */
                r[4 * c] = (uint8_t)(rt_a64_gmul(a0, 14) ^ rt_a64_gmul(a1, 11) ^ rt_a64_gmul(a2, 13) ^ rt_a64_gmul(a3, 9));
                r[4 * c + 1] = (uint8_t)(rt_a64_gmul(a0, 9) ^ rt_a64_gmul(a1, 14) ^ rt_a64_gmul(a2, 11) ^ rt_a64_gmul(a3, 13));
                r[4 * c + 2] = (uint8_t)(rt_a64_gmul(a0, 13) ^ rt_a64_gmul(a1, 9) ^ rt_a64_gmul(a2, 14) ^ rt_a64_gmul(a3, 11));
                r[4 * c + 3] = (uint8_t)(rt_a64_gmul(a0, 11) ^ rt_a64_gmul(a1, 13) ^ rt_a64_gmul(a2, 9) ^ rt_a64_gmul(a3, 14));
            }
        }
    }
    memcpy(rt_a64_v[d].u8, r, 16);
#endif
}

/* ---- SHA-1 and SHA-256 (the ARM ARM pseudocode, one 32-bit lane per element) ---- */
static inline uint32_t rt_a64_rol32(uint32_t x, unsigned k) { return (x << k) | (x >> ((32 - k) & 31)); }
static inline uint32_t rt_a64_ror32(uint32_t x, unsigned k) { return (x >> k) | (x << ((32 - k) & 31)); }
static inline uint64_t rt_a64_ror64(uint64_t x, unsigned k) { return (x >> k) | (x << ((64 - k) & 63)); }

void rt_a64_sha1(unsigned op, unsigned d, unsigned n, unsigned m) {
#if defined(__aarch64__) && defined(__ARM_FEATURE_SHA2)
    uint32x4_t vd = vld1q_u32(rt_a64_v[d].u32), vn = vld1q_u32(rt_a64_v[n].u32), vm = vld1q_u32(rt_a64_v[m].u32), r;
    uint32_t e = rt_a64_v[n].u32[0];
    switch (op) {
    case 0: r = vsha1cq_u32(vd, e, vm); break;
    case 1: r = vsha1pq_u32(vd, e, vm); break;
    case 2: r = vsha1mq_u32(vd, e, vm); break;
    case 3: r = vsha1su0q_u32(vd, vn, vm); break;
    case 4: rt_a64_set_u64(d, vsha1h_u32(e)); return;
    default: r = vsha1su1q_u32(vd, vn); break;
    }
    vst1q_u32(rt_a64_v[d].u32, r);
#else
    uint32_t x[4], y = rt_a64_v[n].u32[0], nv[4], w[4], r[4];
    memcpy(x, rt_a64_v[d].u32, 16);
    memcpy(nv, rt_a64_v[n].u32, 16);
    memcpy(w, rt_a64_v[m].u32, 16);
    switch (op) {
    case 0: case 1: case 2:
        for (int e = 0; e < 4; e++) {
            uint32_t t;
            if (op == 0) t = ((x[2] ^ x[3]) & x[1]) ^ x[3];        /* SHAchoose */
            else if (op == 1) t = x[1] ^ x[2] ^ x[3];              /* SHAparity */
            else t = (x[1] & x[2]) | ((x[1] | x[2]) & x[3]);       /* SHAmajority */
            y = y + rt_a64_rol32(x[0], 5) + t + w[e];
            x[1] = rt_a64_rol32(x[1], 30);
            /* <Y, X> = ROL(Y : X, 32) */
            uint32_t top = x[3];
            x[3] = x[2]; x[2] = x[1]; x[1] = x[0]; x[0] = y;
            y = top;
        }
        memcpy(rt_a64_v[d].u32, x, 16);
        return;
    case 3: /* SHA1SU0: (Vn<63:0> : Vd<127:64>) ^ Vd ^ Vm */
        r[0] = x[2] ^ x[0] ^ w[0];
        r[1] = x[3] ^ x[1] ^ w[1];
        r[2] = nv[0] ^ x[2] ^ w[2];
        r[3] = nv[1] ^ x[3] ^ w[3];
        break;
    case 4: /* SHA1H */
        rt_a64_set_u64(d, rt_a64_rol32(y, 30));
        return;
    default: { /* SHA1SU1: T = Vd ^ (Vn >> 32) */
        uint32_t t0 = x[0] ^ nv[1], t1 = x[1] ^ nv[2], t2 = x[2] ^ nv[3], t3 = x[3];
        r[0] = rt_a64_rol32(t0, 1);
        r[1] = rt_a64_rol32(t1, 1);
        r[2] = rt_a64_rol32(t2, 1);
        r[3] = rt_a64_rol32(t3, 1) ^ rt_a64_rol32(t0, 2);
        break;
    }
    }
    memcpy(rt_a64_v[d].u32, r, 16);
#endif
}

void rt_a64_sha256(unsigned op, unsigned d, unsigned n, unsigned m) {
#if defined(__aarch64__) && defined(__ARM_FEATURE_SHA2)
    uint32x4_t vd = vld1q_u32(rt_a64_v[d].u32), vn = vld1q_u32(rt_a64_v[n].u32), vm = vld1q_u32(rt_a64_v[m].u32), r;
    switch (op) {
    case 0: r = vsha256hq_u32(vd, vn, vm); break;
    case 1: r = vsha256h2q_u32(vd, vn, vm); break;
    case 2: r = vsha256su1q_u32(vd, vn, vm); break;
    default: r = vsha256su0q_u32(vd, vn); break;
    }
    vst1q_u32(rt_a64_v[d].u32, r);
#else
    uint32_t dv[4], nv[4], w[4], r[4];
    memcpy(dv, rt_a64_v[d].u32, 16);
    memcpy(nv, rt_a64_v[n].u32, 16);
    memcpy(w, rt_a64_v[m].u32, 16);
    if (op <= 1) {
        /* SHA256H hashes (X, Y) = (Vd, Vn) and returns X; SHA256H2 hashes (Vn, Vd), returns Y. */
        uint32_t x[4], y[4];
        memcpy(x, op == 0 ? dv : nv, 16);
        memcpy(y, op == 0 ? nv : dv, 16);
        for (int e = 0; e < 4; e++) {
            uint32_t chs = ((y[1] ^ y[2]) & y[0]) ^ y[2];
            uint32_t maj = (x[0] & x[1]) | ((x[0] | x[1]) & x[2]);
            uint32_t s1 = rt_a64_ror32(y[0], 6) ^ rt_a64_ror32(y[0], 11) ^ rt_a64_ror32(y[0], 25);
            uint32_t s0 = rt_a64_ror32(x[0], 2) ^ rt_a64_ror32(x[0], 13) ^ rt_a64_ror32(x[0], 22);
            uint32_t t = y[3] + s1 + chs + w[e];
            x[3] = t + x[3];
            y[3] = t + s0 + maj;
            /* <Y, X> = ROL(Y : X, 32) */
            uint32_t ytop = y[3], xtop = x[3];
            y[3] = y[2]; y[2] = y[1]; y[1] = y[0]; y[0] = xtop;
            x[3] = x[2]; x[2] = x[1]; x[1] = x[0]; x[0] = ytop;
        }
        memcpy(rt_a64_v[d].u32, op == 0 ? x : y, 16);
        return;
    }
    if (op == 2) { /* SHA256SU1 */
        uint32_t t0[4] = { nv[1], nv[2], nv[3], w[0] };
        for (int e = 0; e < 4; e++) {
            uint32_t x = e < 2 ? w[e + 2] : r[e - 2];
            r[e] = (rt_a64_ror32(x, 17) ^ rt_a64_ror32(x, 19) ^ (x >> 10)) + dv[e] + t0[e];
        }
    } else { /* SHA256SU0 */
        uint32_t t[4] = { dv[1], dv[2], dv[3], nv[0] };
        for (int e = 0; e < 4; e++)
            r[e] = (rt_a64_ror32(t[e], 7) ^ rt_a64_ror32(t[e], 18) ^ (t[e] >> 3)) + dv[e];
    }
    memcpy(rt_a64_v[d].u32, r, 16);
#endif
}

/* ---- SHA-512 ---- */
void rt_a64_sha512(unsigned op, unsigned d, unsigned n, unsigned m) {
#if defined(__aarch64__) && defined(__ARM_FEATURE_SHA512)
    uint64x2_t vd = vld1q_u64(rt_a64_v[d].u64), vn = vld1q_u64(rt_a64_v[n].u64), vm = vld1q_u64(rt_a64_v[m].u64), r;
    switch (op) {
    case 0: r = vsha512hq_u64(vd, vn, vm); break;
    case 1: r = vsha512h2q_u64(vd, vn, vm); break;
    case 2: r = vsha512su1q_u64(vd, vn, vm); break;
    default: r = vsha512su0q_u64(vd, vn); break;
    }
    vst1q_u64(rt_a64_v[d].u64, r);
#else
    /* X = Vn, Y = Vm, W = Vd; element 1 is bits <127:64>. */
    uint64_t x0 = rt_a64_v[n].u64[0], x1 = rt_a64_v[n].u64[1];
    uint64_t y0 = rt_a64_v[m].u64[0], y1 = rt_a64_v[m].u64[1];
    uint64_t w0 = rt_a64_v[d].u64[0], w1 = rt_a64_v[d].u64[1];
    uint64_t r0, r1;
    switch (op) {
    case 0: { /* SHA512H */
        uint64_t s1 = rt_a64_ror64(y1, 14) ^ rt_a64_ror64(y1, 18) ^ rt_a64_ror64(y1, 41);
        r1 = ((y1 & x0) ^ (~y1 & x1)) + s1 + w1;
        uint64_t tmp = r1 + y0;
        s1 = rt_a64_ror64(tmp, 14) ^ rt_a64_ror64(tmp, 18) ^ rt_a64_ror64(tmp, 41);
        r0 = ((tmp & y1) ^ (~tmp & x0)) + s1 + w0;
        break;
    }
    case 1: { /* SHA512H2 */
        uint64_t s0 = rt_a64_ror64(y0, 28) ^ rt_a64_ror64(y0, 34) ^ rt_a64_ror64(y0, 39);
        r1 = ((x0 & y1) ^ (x0 & y0) ^ (y1 & y0)) + s0 + w1;
        s0 = rt_a64_ror64(r1, 28) ^ rt_a64_ror64(r1, 34) ^ rt_a64_ror64(r1, 39);
        r0 = ((r1 & y0) ^ (r1 & y1) ^ (y1 & y0)) + s0 + w0;
        break;
    }
    case 2: /* SHA512SU1 */
        r1 = w1 + (rt_a64_ror64(x1, 19) ^ rt_a64_ror64(x1, 61) ^ (x1 >> 6)) + y1;
        r0 = w0 + (rt_a64_ror64(x0, 19) ^ rt_a64_ror64(x0, 61) ^ (x0 >> 6)) + y0;
        break;
    default: /* SHA512SU0 */
        r0 = w0 + (rt_a64_ror64(w1, 1) ^ rt_a64_ror64(w1, 8) ^ (w1 >> 7));
        r1 = w1 + (rt_a64_ror64(x0, 1) ^ rt_a64_ror64(x0, 8) ^ (x0 >> 7));
        break;
    }
    rt_a64_v[d].u64[0] = r0;
    rt_a64_v[d].u64[1] = r1;
#endif
}

/* ---- PMULL / PMULL2 ---- */
static inline unsigned __int128 rt_a64_clmul64(uint64_t a, uint64_t b) {
#if defined(__aarch64__) && defined(__ARM_FEATURE_AES)
    return (unsigned __int128)vmull_p64((poly64_t)a, (poly64_t)b);
#else
    /* Constant time: every bit of b selects with a mask, never a branch. */
    unsigned __int128 r = 0, aa = a;
    for (int i = 0; i < 64; i++) r ^= (aa << i) & -(unsigned __int128)((b >> i) & 1);
    return r;
#endif
}
void rt_a64_pmull(unsigned d, unsigned n, unsigned m, unsigned size, int upper) {
    RtA64V vn = rt_a64_v[n], vm = rt_a64_v[m], r;
    unsigned half = upper ? 1u : 0u;
    if (size == 3) {
        unsigned __int128 p = rt_a64_clmul64(vn.u64[half], vm.u64[half]);
        r.u64[0] = (uint64_t)p;
        r.u64[1] = (uint64_t)(p >> 64);
    } else {
        for (int e = 0; e < 8; e++) {
            uint16_t a = vn.u8[8 * half + e], b = vm.u8[8 * half + e], p = 0;
            for (int i = 0; i < 8; i++) p ^= (uint16_t)((a << i) & -((b >> i) & 1));
            r.u16[e] = p;
        }
    }
    rt_a64_v[d] = r;
}

/* ---- CRC32 / CRC32C ---- */
#if !(defined(__aarch64__) && defined(__ARM_FEATURE_CRC32))
static uint32_t rt_a64_crc_tab[2][256];
static pthread_once_t rt_a64_crc_once = PTHREAD_ONCE_INIT;
static void rt_a64_crc_init(void) {
    static const uint32_t poly[2] = { 0xEDB88320u, 0x82F63B78u };
    for (int t = 0; t < 2; t++) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c >> 1) ^ (poly[t] & -(c & 1u));
            rt_a64_crc_tab[t][i] = c;
        }
    }
}
#endif
uint32_t rt_a64_crc32(uint32_t acc, uint64_t val, unsigned bytes, int castagnoli) {
#if defined(__aarch64__) && defined(__ARM_FEATURE_CRC32)
    switch (bytes) {
    case 1: return castagnoli ? __crc32cb(acc, (uint8_t)val) : __crc32b(acc, (uint8_t)val);
    case 2: return castagnoli ? __crc32ch(acc, (uint16_t)val) : __crc32h(acc, (uint16_t)val);
    case 4: return castagnoli ? __crc32cw(acc, (uint32_t)val) : __crc32w(acc, (uint32_t)val);
    default: return castagnoli ? __crc32cd(acc, val) : __crc32d(acc, val);
    }
#else
    pthread_once(&rt_a64_crc_once, rt_a64_crc_init);
    const uint32_t *tab = rt_a64_crc_tab[castagnoli ? 1 : 0];
    for (unsigned i = 0; i < bytes; i++) {
        acc = (acc >> 8) ^ tab[(acc ^ (uint32_t)(val >> (8 * i))) & 0xFFu];
    }
    return acc;
#endif
}

/* ---- Feature reporting ---- */
/* IsProcessorFeaturePresent. The numbers are the PF_* constants of winnt.h (Windows SDK
 * 10.0.26100); anything not listed, including every SVE and SME flag, is reported absent. */
uint64_t rt_a64_processor_feature(uint32_t pf) {
    switch (pf) {
    case 12: /* PF_NX_ENABLED */
    case 18: /* PF_ARM_VFP_32_REGISTERS_AVAILABLE */
    case 19: /* PF_ARM_NEON_INSTRUCTIONS_AVAILABLE */
    case 24: /* PF_ARM_DIVIDE_INSTRUCTION_AVAILABLE */
    case 25: /* PF_ARM_64BIT_LOADSTORE_ATOMIC */
    case 27: /* PF_ARM_FMAC_INSTRUCTIONS_AVAILABLE */
    case 29: /* PF_ARM_V8_INSTRUCTIONS_AVAILABLE */
    case 30: /* PF_ARM_V8_CRYPTO_INSTRUCTIONS_AVAILABLE: AES, PMULL, SHA1, SHA256 */
    case 31: /* PF_ARM_V8_CRC32_INSTRUCTIONS_AVAILABLE */
    case 34: /* PF_ARM_V81_ATOMIC_INSTRUCTIONS_AVAILABLE: CAS, CASP, LD<op>, SWP */
    case 45: /* PF_ARM_V83_LRCPC_INSTRUCTIONS_AVAILABLE: LDAPR */
    case 64: /* PF_ARM_SHA3_INSTRUCTIONS_AVAILABLE: EOR3, RAX1, XAR, BCAX */
    case 65: /* PF_ARM_SHA512_INSTRUCTIONS_AVAILABLE */
        return 1;
    default:
        return 0;
    }
}

/* ---- Guest setjmp/longjmp: native frames for them (see the header) ---- */
typedef struct RtA64SjEntry {
    uint64_t guest_buf;
    jmp_buf env;
    struct RtA64SjEntry *next;
} RtA64SjEntry;
static _Thread_local volatile RtA64SjFrame *g_a64_sj_top;
/* The address that orders a frame on the native stack. */
static const void *rt_a64_sj_low(volatile RtA64SjFrame *f) {
    return f->low ? f->low : (const void *)(uintptr_t)f;
}
static void rt_a64_sj_drop(volatile RtA64SjFrame *f) {
    RtA64SjEntry *e = f->entries;
    while (e) { RtA64SjEntry *n = e->next; free(e); e = n; }
    f->entries = NULL;
}
jmp_buf *rt_a64_sj_prepare(uint64_t guest_buf, volatile RtA64SjFrame *frame) {
    if (!frame->active) {
        frame->active = 1;
        frame->outer = g_a64_sj_top;
        g_a64_sj_top = frame;
    }
    /* A buffer registered again (the usual loop around setjmp) replaces its older entry. */
    for (volatile RtA64SjFrame *f = g_a64_sj_top; f; f = f->outer) {
        for (RtA64SjEntry *volatile *pp = &f->entries; *pp; pp = &(*pp)->next) {
            if ((*pp)->guest_buf == guest_buf) {
                RtA64SjEntry *dead = *pp;
                *pp = dead->next;
                free(dead);
                goto fresh;
            }
        }
    }
fresh:;
    RtA64SjEntry *e = (RtA64SjEntry *)calloc(1, sizeof(RtA64SjEntry));
    if (!e) rt_trap("setjmp: out of memory");
    e->guest_buf = guest_buf;
    e->next = frame->entries;
    frame->entries = e;
    return &e->env;
}
void rt_a64_sj_frame_end(volatile RtA64SjFrame *frame) {
    if (!frame->active) return;
    volatile RtA64SjFrame *volatile *pp = &g_a64_sj_top;
    while (*pp && *pp != frame) pp = &(*pp)->outer;
    if (*pp) *pp = frame->outer;
    rt_a64_sj_drop(frame);
    frame->active = 0;
}
void rt_a64_sj_drop_below(const void *limit) {
    while (g_a64_sj_top && rt_a64_sj_low(g_a64_sj_top) < limit) {
        volatile RtA64SjFrame *dead = g_a64_sj_top;
        g_a64_sj_top = dead->outer;
        rt_a64_sj_drop(dead);
        dead->active = 0;
    }
}
_Noreturn void rt_a64_sj_jump(uint64_t guest_buf) {
    for (volatile RtA64SjFrame *f = g_a64_sj_top; f; f = f->outer) {
        for (RtA64SjEntry *e = f->entries; e; e = e->next) {
            if (e->guest_buf != guest_buf) continue;
            /* Frames above the target are unwound without returning: forget them. */
            while (g_a64_sj_top != f) {
                volatile RtA64SjFrame *dead = g_a64_sj_top;
                g_a64_sj_top = dead->outer;
                rt_a64_sj_drop(dead);
                dead->active = 0;
            }
            /* So are the exception resume points of the lifted functions above it. */
            rt_eh_drop_native_below(rt_a64_sj_low(f));
            longjmp(e->env, 1);
        }
    }
    fprintf(stderr, "[rosettost trap] longjmp to buffer 0x%llx, whose setjmp is not active on this "
            "thread (its function returned, or setjmp never ran)\n", (unsigned long long)guest_buf);
    _exit(125);
}

static bool rt_a64_reg_out(uint32_t ty, const void *data, size_t len, uint32_t *type_out, uint8_t **data_out, size_t *len_out) {
    if (type_out) *type_out = ty;
    if (len_out) *len_out = len;
    if (data_out) {
        *data_out = (uint8_t *)malloc(len ? len : 1);
        if (!*data_out) return false;
        if (len) memcpy(*data_out, data, len);
    }
    return true;
}
/* Entry keys as the registry glue spells them: "k:HKLM/hardware/description/system/centralprocessor/0"
 * for a key (its data, a REG_SZ without terminator, is the key's own spelling), "v:<key path>\t<lowercase
 * value name>" for a value and "n:<key path>\t<lowercase value name>" for the value name's spelling. */
static const char *const g_a64_reg_ancestors[] = {
    "HKLM/hardware", "HKLM/hardware/description", "HKLM/hardware/description/system",
    "HKLM/hardware/description/system/centralprocessor",
};
static const char *const g_a64_reg_ancestor_names[] = { "HARDWARE", "DESCRIPTION", "System", "CentralProcessor" };
static const char g_a64_reg_cpu_prefix[] = "HKLM/hardware/description/system/centralprocessor/";
static const char *const g_a64_reg_values[] = { "CP 4020", "CP 4030", "CP 4031", "ProcessorNameString" };
static long rt_a64_reg_cpus(void) {
    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    return ncpu > 0 ? ncpu : 1;
}
/* The spelling of a built-in value, from its lowercase store name, or NULL. */
static const char *rt_a64_reg_value_name(const char *lower) {
    for (size_t i = 0; i < sizeof(g_a64_reg_values) / sizeof(g_a64_reg_values[0]); i++) {
        if (strcasecmp(lower, g_a64_reg_values[i]) == 0) return g_a64_reg_values[i];
    }
    return NULL;
}
/* Calls `fn` with every built-in entry key, so enumeration lists what a read by name finds. */
void rt_a64_reg_builtin_each(void (*fn)(const char *entry_key, void *ctx), void *ctx) {
    char ek[160];
    for (size_t i = 0; i < sizeof(g_a64_reg_ancestors) / sizeof(g_a64_reg_ancestors[0]); i++) {
        snprintf(ek, sizeof(ek), "k:%s", g_a64_reg_ancestors[i]);
        fn(ek, ctx);
    }
    long ncpu = rt_a64_reg_cpus();
    for (long cpu = 0; cpu < ncpu; cpu++) {
        snprintf(ek, sizeof(ek), "k:%s%ld", g_a64_reg_cpu_prefix, cpu);
        fn(ek, ctx);
        for (size_t v = 0; v < sizeof(g_a64_reg_values) / sizeof(g_a64_reg_values[0]); v++) {
            char lower[32];
            size_t j = 0;
            for (; g_a64_reg_values[v][j] && j + 1 < sizeof(lower); j++) lower[j] = (char)tolower((unsigned char)g_a64_reg_values[v][j]);
            lower[j] = '\0';
            snprintf(ek, sizeof(ek), "v:%s%ld\t%s", g_a64_reg_cpu_prefix, cpu, lower);
            fn(ek, ctx);
        }
    }
}
bool rt_a64_reg_builtin(const char *entry_key, uint32_t *type_out, uint8_t **data_out, size_t *len_out) {
    if (strncmp(entry_key, "k:", 2) == 0) {
        const char *path = entry_key + 2;
        for (size_t i = 0; i < sizeof(g_a64_reg_ancestors) / sizeof(g_a64_reg_ancestors[0]); i++) {
            if (strcmp(path, g_a64_reg_ancestors[i]) == 0) {
                const char *name = g_a64_reg_ancestor_names[i];
                return rt_a64_reg_out(1, name, strlen(name), type_out, data_out, len_out);
            }
        }
    }
    char kind = entry_key[0];
    if ((kind != 'k' && kind != 'v' && kind != 'n') || entry_key[1] != ':') return false;
    const char *p = entry_key + 2;
    if (strncmp(p, g_a64_reg_cpu_prefix, sizeof(g_a64_reg_cpu_prefix) - 1) != 0) return false;
    p += sizeof(g_a64_reg_cpu_prefix) - 1;
    const char *digits = p;
    char *end = NULL;
    long cpu = strtol(p, &end, 10);
    if (end == p || cpu < 0 || cpu >= rt_a64_reg_cpus()) return false;
    if (kind == 'k') return *end == '\0' && rt_a64_reg_out(1, digits, (size_t)(end - digits), type_out, data_out, len_out);
    if (*end != '\t') return false;
    const char *name = end + 1;
    if (kind == 'n') {
        const char *spelled = rt_a64_reg_value_name(name);
        return spelled && rt_a64_reg_out(1, spelled, strlen(spelled), type_out, data_out, len_out);
    }
    /* "CP <hex>" holds the ID register whose MRS encoding is <hex>, as a REG_QWORD. */
    uint64_t q;
    if (strcmp(name, "cp 4020") == 0) q = RT_A64_ID_AA64PFR0;
    else if (strcmp(name, "cp 4030") == 0) q = RT_A64_ID_AA64ISAR0;
    else if (strcmp(name, "cp 4031") == 0) q = RT_A64_ID_AA64ISAR1;
    else if (strcmp(name, "processornamestring") == 0) {
        char brand[128] = "ARM64 processor";
#ifdef __APPLE__
        size_t blen = sizeof(brand);
        if (sysctlbyname("machdep.cpu.brand_string", brand, &blen, NULL, 0) != 0) strcpy(brand, "Apple Silicon");
#endif
        uint16_t w[128];
        size_t i = 0;
        for (; brand[i] && i + 1 < sizeof(w) / sizeof(w[0]); i++) w[i] = (uint8_t)brand[i];
        w[i++] = 0;
        return rt_a64_reg_out(1, w, i * 2, type_out, data_out, len_out); /* REG_SZ */
    } else return false;
    return rt_a64_reg_out(11, &q, 8, type_out, data_out, len_out); /* REG_QWORD */
}
"#;
