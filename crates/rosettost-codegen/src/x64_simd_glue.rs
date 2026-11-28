//! Runtime helpers for the vector and bit-manipulation instructions the lifters emit
//! (`crates/rosettost-lift/src/x64/simd.rs` and `bitops.rs`, shared by the x64 and x86 lifters).
//!
//! A vector value is an `RtV`: 32 bytes, the width of a ymm register. Each helper computes one
//! instruction on 16 (xmm) or 32 (ymm) bytes, so legacy SSE, VEX.128 and VEX.256 forms share
//! it; the lifter decides which destination bits are kept or zeroed. Floating-point helpers
//! follow the x86 rules where C or the host CPU would differ: a NaN operand is returned quieted
//! (the first one wins), invalid operations give the negative default NaN, and min/max return
//! the second operand on NaN or equal inputs.

/// Helpers for x64 and x86 modules. They reach guest memory only through the host addresses
/// the lifter passes in.
pub const SIMD_HELPERS_H: &str = r##"
#pragma STDC FP_CONTRACT OFF
#if defined(__aarch64__) && (defined(__ARM_FEATURE_CRYPTO) || defined(__ARM_FEATURE_AES))
#include <arm_neon.h>
#endif
typedef union RtV {
    uint8_t b[32]; int8_t sb[32]; uint16_t w[16]; int16_t sw[16];
    uint32_t d[8]; int32_t sd[8]; uint64_t q[4]; int64_t sq[4];
    float f[8]; double df[4];
} RtV;

static inline void rt_vget(const CpuState *c, RtV *v, int i) { memcpy(v->b, c->xmm[i], 16); memcpy(v->b + 16, c->ymmh[i], 16); }
static inline void rt_vmem(RtV *v, uint64_t a, int n) { memset(v->b, 0, 32); memcpy(v->b, (const void *)(uintptr_t)a, (size_t)n); }
/* mode 0: legacy SSE write, bits 255:128 kept. 16: VEX.128, bits 255:128 zeroed. 32: VEX.256. */
static inline void rt_vput(CpuState *c, int i, const RtV *v, int mode) {
    memcpy(c->xmm[i], v->b, 16);
    if (mode == 32) memcpy(c->ymmh[i], v->b + 16, 16);
    else if (mode == 16) memset(c->ymmh[i], 0, 16);
}

static inline int8_t rt_ssb(int v) { return (int8_t)(v > 127 ? 127 : v < -128 ? -128 : v); }
static inline uint8_t rt_usb(int v) { return (uint8_t)(v > 255 ? 255 : v < 0 ? 0 : v); }
static inline int16_t rt_ssw(int v) { return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }
static inline uint16_t rt_usw(int v) { return (uint16_t)(v > 65535 ? 65535 : v < 0 ? 0 : v); }

/* ---- floating point with x86 NaN rules ---- */
static inline uint32_t rt_f2u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static inline float rt_u2f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static inline uint64_t rt_d2u(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }
static inline double rt_u2d(uint64_t u) { double d; memcpy(&d, &u, 8); return d; }
static inline float rt_qnanf(float x) { return rt_u2f(rt_f2u(x) | 0x00400000u); }
static inline double rt_qnand(double x) { return rt_u2d(rt_d2u(x) | 0x0008000000000000ULL); }
#define RT_DNANF rt_u2f(0xFFC00000u)
#define RT_DNAND rt_u2d(0xFFF8000000000000ULL)
#define RT_FBIN(NAME, T, Q, DN, OP) \
static inline T NAME(T a, T b) { if (a != a) return Q(a); if (b != b) return Q(b); T r = a OP b; return r != r ? DN : r; }
RT_FBIN(rt_addf, float, rt_qnanf, RT_DNANF, +)
RT_FBIN(rt_subf, float, rt_qnanf, RT_DNANF, -)
RT_FBIN(rt_mulf, float, rt_qnanf, RT_DNANF, *)
RT_FBIN(rt_divf, float, rt_qnanf, RT_DNANF, /)
RT_FBIN(rt_addd, double, rt_qnand, RT_DNAND, +)
RT_FBIN(rt_subd, double, rt_qnand, RT_DNAND, -)
RT_FBIN(rt_muld, double, rt_qnand, RT_DNAND, *)
RT_FBIN(rt_divd, double, rt_qnand, RT_DNAND, /)
static inline float rt_sqrtf(float a) { if (a != a) return rt_qnanf(a); if (a < 0) return RT_DNANF; return __builtin_sqrtf(a); }
static inline double rt_sqrtd(double a) { if (a != a) return rt_qnand(a); if (a < 0) return RT_DNAND; return __builtin_sqrt(a); }
static inline float rt_minf(float a, float b) { return a < b ? a : b; }
static inline float rt_maxf(float a, float b) { return a > b ? a : b; }
static inline double rt_mind(double a, double b) { return a < b ? a : b; }
static inline double rt_maxd(double a, double b) { return a > b ? a : b; }
/* shortcut: rcp/rsqrt return the correctly rounded value; the hardware returns a 12-bit
   approximation whose exact bits differ between Intel and AMD. Upgrade if a guest compares them. */
/* Like the hardware, both treat a subnormal input as a zero of the same sign, and rcp flushes
   a subnormal result to zero. */
static inline float rt_rcpf(float a) {
    if (a != a) return rt_qnanf(a);
    if (__builtin_fabsf(a) < 1.17549435e-38f) return __builtin_copysignf(__builtin_inff(), a);
    float r = 1.0f / a;
    return __builtin_fabsf(r) < 1.17549435e-38f ? __builtin_copysignf(0.0f, r) : r;
}
static inline float rt_rsqrtf(float a) {
    if (a != a) return rt_qnanf(a);
    if (__builtin_fabsf(a) < 1.17549435e-38f) return __builtin_copysignf(__builtin_inff(), a);
    if (a < 0) return RT_DNANF;
    return 1.0f / __builtin_sqrtf(a);
}
/* x86 compare predicates 0-31 (bit 4 only changes which NaNs signal). */
static inline int rt_fcmp(double a, double b, int p) {
    int un = (a != a) || (b != b);
    switch (p & 15) {
    case 0: return !un && a == b;
    case 1: return !un && a < b;
    case 2: return !un && a <= b;
    case 3: return un;
    case 4: return un || a != b;
    case 5: return un || !(a < b);
    case 6: return un || !(a <= b);
    case 7: return !un;
    case 8: return un || a == b;
    case 9: return un || a < b;
    case 10: return un || a <= b;
    case 11: return 0;
    case 12: return !un && a != b;
    case 13: return !un && a >= b;
    case 14: return !un && a > b;
    default: return 1;
    }
}
static inline int rt_mxcsr_rc(void) { return (int)((rt_mxcsr >> 13) & 3u); }
static inline double rt_rintd(double x, int rc) {
    switch (rc) { case 0: return __builtin_roundeven(x); case 1: return __builtin_floor(x); case 2: return __builtin_ceil(x); default: return __builtin_trunc(x); }
}
static inline float rt_rintf(float x, int rc) {
    switch (rc) { case 0: return __builtin_roundevenf(x); case 1: return __builtin_floorf(x); case 2: return __builtin_ceilf(x); default: return __builtin_truncf(x); }
}
/* round(ps|pd|ss|sd) immediate: bits 1:0 rounding, bit 2 use MXCSR instead. */
static inline int rt_round_imm(int imm) { return (imm & 4) ? rt_mxcsr_rc() : (imm & 3); }
static inline float rt_roundf(float x, int imm) { return x != x ? rt_qnanf(x) : rt_rintf(x, rt_round_imm(imm)); }
static inline double rt_roundd(double x, int imm) { return x != x ? rt_qnand(x) : rt_rintd(x, rt_round_imm(imm)); }
/* Float to int32 with the x86 "integer indefinite" result for NaN and out-of-range values. */
static inline uint32_t rt_cvt_i32(double x, int rc) {
    double t = rt_rintd(x, rc);
    return (t >= -2147483648.0 && t < 2147483648.0) ? (uint32_t)(int32_t)t : 0x80000000u;
}

/* ---- element-wise integer and float ops ---- */
#define RT_VEW(NAME, F, SZ, EXPR) \
static inline void rt_v_##NAME(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { \
    (void)b; (void)imm; for (int i = 0; i < vl / SZ; i++) r->F[i] = EXPR; }
RT_VEW(mov, q, 8, a->q[i])
RT_VEW(paddb, b, 1, (uint8_t)(a->b[i] + b->b[i]))
RT_VEW(paddw, w, 2, (uint16_t)(a->w[i] + b->w[i]))
RT_VEW(paddd, d, 4, a->d[i] + b->d[i])
RT_VEW(paddq, q, 8, a->q[i] + b->q[i])
RT_VEW(psubb, b, 1, (uint8_t)(a->b[i] - b->b[i]))
RT_VEW(psubw, w, 2, (uint16_t)(a->w[i] - b->w[i]))
RT_VEW(psubd, d, 4, a->d[i] - b->d[i])
RT_VEW(psubq, q, 8, a->q[i] - b->q[i])
RT_VEW(paddsb, sb, 1, rt_ssb(a->sb[i] + b->sb[i]))
RT_VEW(paddsw, sw, 2, rt_ssw(a->sw[i] + b->sw[i]))
RT_VEW(paddusb, b, 1, rt_usb(a->b[i] + b->b[i]))
RT_VEW(paddusw, w, 2, rt_usw(a->w[i] + b->w[i]))
RT_VEW(psubsb, sb, 1, rt_ssb(a->sb[i] - b->sb[i]))
RT_VEW(psubsw, sw, 2, rt_ssw(a->sw[i] - b->sw[i]))
RT_VEW(psubusb, b, 1, rt_usb(a->b[i] - b->b[i]))
RT_VEW(psubusw, w, 2, rt_usw(a->w[i] - b->w[i]))
RT_VEW(pmullw, w, 2, (uint16_t)((uint32_t)a->w[i] * b->w[i]))
RT_VEW(pmulhw, sw, 2, (int16_t)(((int32_t)a->sw[i] * b->sw[i]) >> 16))
RT_VEW(pmulhuw, w, 2, (uint16_t)(((uint32_t)a->w[i] * b->w[i]) >> 16))
RT_VEW(pmulld, d, 4, (uint32_t)((uint64_t)a->d[i] * b->d[i]))
RT_VEW(pmulhrsw, sw, 2, (int16_t)(((((int32_t)a->sw[i] * b->sw[i]) >> 14) + 1) >> 1))
RT_VEW(pavgb, b, 1, (uint8_t)(((unsigned)a->b[i] + b->b[i] + 1u) >> 1))
RT_VEW(pavgw, w, 2, (uint16_t)(((unsigned)a->w[i] + b->w[i] + 1u) >> 1))
RT_VEW(pand, q, 8, a->q[i] & b->q[i])
RT_VEW(pandn, q, 8, ~a->q[i] & b->q[i])
RT_VEW(por, q, 8, a->q[i] | b->q[i])
RT_VEW(pxor, q, 8, a->q[i] ^ b->q[i])
RT_VEW(pcmpeqb, b, 1, a->b[i] == b->b[i] ? 0xFFu : 0u)
RT_VEW(pcmpeqw, w, 2, a->w[i] == b->w[i] ? 0xFFFFu : 0u)
RT_VEW(pcmpeqd, d, 4, a->d[i] == b->d[i] ? 0xFFFFFFFFu : 0u)
RT_VEW(pcmpeqq, q, 8, a->q[i] == b->q[i] ? ~0ULL : 0ULL)
RT_VEW(pcmpgtb, b, 1, a->sb[i] > b->sb[i] ? 0xFFu : 0u)
RT_VEW(pcmpgtw, w, 2, a->sw[i] > b->sw[i] ? 0xFFFFu : 0u)
RT_VEW(pcmpgtd, d, 4, a->sd[i] > b->sd[i] ? 0xFFFFFFFFu : 0u)
RT_VEW(pcmpgtq, q, 8, a->sq[i] > b->sq[i] ? ~0ULL : 0ULL)
RT_VEW(pminub, b, 1, a->b[i] < b->b[i] ? a->b[i] : b->b[i])
RT_VEW(pminuw, w, 2, a->w[i] < b->w[i] ? a->w[i] : b->w[i])
RT_VEW(pminud, d, 4, a->d[i] < b->d[i] ? a->d[i] : b->d[i])
RT_VEW(pminsb, sb, 1, a->sb[i] < b->sb[i] ? a->sb[i] : b->sb[i])
RT_VEW(pminsw, sw, 2, a->sw[i] < b->sw[i] ? a->sw[i] : b->sw[i])
RT_VEW(pminsd, sd, 4, a->sd[i] < b->sd[i] ? a->sd[i] : b->sd[i])
RT_VEW(pmaxub, b, 1, a->b[i] > b->b[i] ? a->b[i] : b->b[i])
RT_VEW(pmaxuw, w, 2, a->w[i] > b->w[i] ? a->w[i] : b->w[i])
RT_VEW(pmaxud, d, 4, a->d[i] > b->d[i] ? a->d[i] : b->d[i])
RT_VEW(pmaxsb, sb, 1, a->sb[i] > b->sb[i] ? a->sb[i] : b->sb[i])
RT_VEW(pmaxsw, sw, 2, a->sw[i] > b->sw[i] ? a->sw[i] : b->sw[i])
RT_VEW(pmaxsd, sd, 4, a->sd[i] > b->sd[i] ? a->sd[i] : b->sd[i])
RT_VEW(psignb, sb, 1, (int8_t)(b->sb[i] < 0 ? -a->sb[i] : b->sb[i] == 0 ? 0 : a->sb[i]))
RT_VEW(psignw, sw, 2, (int16_t)(b->sw[i] < 0 ? -a->sw[i] : b->sw[i] == 0 ? 0 : a->sw[i]))
RT_VEW(psignd, d, 4, b->sd[i] < 0 ? 0u - a->d[i] : b->sd[i] == 0 ? 0u : a->d[i])
RT_VEW(pabsb, b, 1, (uint8_t)(a->sb[i] < 0 ? -a->sb[i] : a->sb[i]))
RT_VEW(pabsw, w, 2, (uint16_t)(a->sw[i] < 0 ? -a->sw[i] : a->sw[i]))
RT_VEW(pabsd, d, 4, a->sd[i] < 0 ? 0u - a->d[i] : a->d[i])
RT_VEW(psllvd, d, 4, b->d[i] > 31 ? 0u : a->d[i] << b->d[i])
RT_VEW(psllvq, q, 8, b->q[i] > 63 ? 0ULL : a->q[i] << b->q[i])
RT_VEW(psrlvd, d, 4, b->d[i] > 31 ? 0u : a->d[i] >> b->d[i])
RT_VEW(psrlvq, q, 8, b->q[i] > 63 ? 0ULL : a->q[i] >> b->q[i])
RT_VEW(psravd, sd, 4, a->sd[i] >> (b->d[i] > 31 ? 31 : b->d[i]))
RT_VEW(addps, f, 4, rt_addf(a->f[i], b->f[i]))
RT_VEW(addpd, df, 8, rt_addd(a->df[i], b->df[i]))
RT_VEW(subps, f, 4, rt_subf(a->f[i], b->f[i]))
RT_VEW(subpd, df, 8, rt_subd(a->df[i], b->df[i]))
RT_VEW(mulps, f, 4, rt_mulf(a->f[i], b->f[i]))
RT_VEW(mulpd, df, 8, rt_muld(a->df[i], b->df[i]))
RT_VEW(divps, f, 4, rt_divf(a->f[i], b->f[i]))
RT_VEW(divpd, df, 8, rt_divd(a->df[i], b->df[i]))
RT_VEW(minps, f, 4, rt_minf(a->f[i], b->f[i]))
RT_VEW(minpd, df, 8, rt_mind(a->df[i], b->df[i]))
RT_VEW(maxps, f, 4, rt_maxf(a->f[i], b->f[i]))
RT_VEW(maxpd, df, 8, rt_maxd(a->df[i], b->df[i]))
RT_VEW(sqrtps, f, 4, rt_sqrtf(a->f[i]))
RT_VEW(sqrtpd, df, 8, rt_sqrtd(a->df[i]))
RT_VEW(rcpps, f, 4, rt_rcpf(a->f[i]))
RT_VEW(rsqrtps, f, 4, rt_rsqrtf(a->f[i]))
RT_VEW(cmpps, d, 4, rt_fcmp(a->f[i], b->f[i], imm) ? 0xFFFFFFFFu : 0u)
RT_VEW(cmppd, q, 8, rt_fcmp(a->df[i], b->df[i], imm) ? ~0ULL : 0ULL)
RT_VEW(roundps, f, 4, rt_roundf(a->f[i], imm))
RT_VEW(roundpd, df, 8, rt_roundd(a->df[i], imm))
RT_VEW(cvtdq2ps, f, 4, (float)a->sd[i])
RT_VEW(cvtps2dq, d, 4, rt_cvt_i32(a->f[i], rt_mxcsr_rc()))
RT_VEW(cvttps2dq, d, 4, rt_cvt_i32(a->f[i], 3))
RT_VEW(blendps, d, 4, ((imm >> i) & 1) ? b->d[i] : a->d[i])
RT_VEW(blendpd, q, 8, ((imm >> i) & 1) ? b->q[i] : a->q[i])
RT_VEW(pblendd, d, 4, ((imm >> i) & 1) ? b->d[i] : a->d[i])
RT_VEW(pblendw, w, 2, ((imm >> (i & 7)) & 1) ? b->w[i] : a->w[i])
RT_VEW(addsubps, f, 4, (i & 1) ? rt_addf(a->f[i], b->f[i]) : rt_subf(a->f[i], b->f[i]))
RT_VEW(addsubpd, df, 8, (i & 1) ? rt_addd(a->df[i], b->df[i]) : rt_subd(a->df[i], b->df[i]))
RT_VEW(movsldup, d, 4, a->d[i & ~1])
RT_VEW(movshdup, d, 4, a->d[i | 1])
RT_VEW(movddup, q, 8, a->q[i & ~1])
/* Widening conversions: `vl` is the destination size. */
RT_VEW(cvtps2pd, df, 8, (double)a->f[i])
RT_VEW(cvtdq2pd, df, 8, (double)a->sd[i])

/* Scalar ops: element 0 from the operation, the rest of the low 128 bits from `a`. */
#define RT_VSCALAR(NAME, F, EXPR) \
static inline void rt_v_##NAME(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { \
    (void)vl; (void)imm; *r = *a; r->F[0] = EXPR; }
RT_VSCALAR(addss, f, rt_addf(a->f[0], b->f[0]))
RT_VSCALAR(addsd, df, rt_addd(a->df[0], b->df[0]))
RT_VSCALAR(subss, f, rt_subf(a->f[0], b->f[0]))
RT_VSCALAR(subsd, df, rt_subd(a->df[0], b->df[0]))
RT_VSCALAR(mulss, f, rt_mulf(a->f[0], b->f[0]))
RT_VSCALAR(mulsd, df, rt_muld(a->df[0], b->df[0]))
RT_VSCALAR(divss, f, rt_divf(a->f[0], b->f[0]))
RT_VSCALAR(divsd, df, rt_divd(a->df[0], b->df[0]))
RT_VSCALAR(minss, f, rt_minf(a->f[0], b->f[0]))
RT_VSCALAR(minsd, df, rt_mind(a->df[0], b->df[0]))
RT_VSCALAR(maxss, f, rt_maxf(a->f[0], b->f[0]))
RT_VSCALAR(maxsd, df, rt_maxd(a->df[0], b->df[0]))
RT_VSCALAR(sqrtss, f, rt_sqrtf(b->f[0]))
RT_VSCALAR(sqrtsd, df, rt_sqrtd(b->df[0]))
RT_VSCALAR(rcpss, f, rt_rcpf(b->f[0]))
RT_VSCALAR(rsqrtss, f, rt_rsqrtf(b->f[0]))
RT_VSCALAR(cmpss, d, rt_fcmp(a->f[0], b->f[0], imm) ? 0xFFFFFFFFu : 0u)
RT_VSCALAR(cmpsd, q, rt_fcmp(a->df[0], b->df[0], imm) ? ~0ULL : 0ULL)
RT_VSCALAR(roundss, f, rt_roundf(b->f[0], imm))
RT_VSCALAR(roundsd, df, rt_roundd(b->df[0], imm))
RT_VSCALAR(cvtss2sd, df, (double)b->f[0])
RT_VSCALAR(cvtsd2ss, f, (float)b->df[0])
RT_VSCALAR(movss3, f, b->f[0])
RT_VSCALAR(movsd3, df, b->df[0])
RT_VSCALAR(movlps3, q, b->q[0])

static inline void rt_v_movq(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { (void)b; (void)vl; (void)imm; r->q[0] = a->q[0]; r->q[1] = 0; }
static inline void rt_v_movhps3(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { (void)vl; (void)imm; r->q[0] = a->q[0]; r->q[1] = b->q[0]; }
static inline void rt_v_movhlps(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { (void)vl; (void)imm; r->q[0] = b->q[1]; r->q[1] = a->q[1]; }
static inline void rt_v_movlhps(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { (void)vl; (void)imm; r->q[0] = a->q[0]; r->q[1] = b->q[0]; }
static inline void rt_v_movhigh(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { (void)b; (void)vl; (void)imm; r->q[0] = a->q[1]; r->q[1] = 0; }

/* Narrowing conversions: `vl` is the source size; the result fills the low half. */
static inline void rt_v_cvtpd2ps(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { (void)b; (void)imm; memset(r, 0, 32); for (int i = 0; i < vl / 8; i++) r->f[i] = (float)a->df[i]; }
static inline void rt_v_cvtpd2dq(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { (void)b; (void)imm; memset(r, 0, 32); for (int i = 0; i < vl / 8; i++) r->d[i] = rt_cvt_i32(a->df[i], rt_mxcsr_rc()); }
static inline void rt_v_cvttpd2dq(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { (void)b; (void)imm; memset(r, 0, 32); for (int i = 0; i < vl / 8; i++) r->d[i] = rt_cvt_i32(a->df[i], 3); }

/* ---- pairwise and per-128-bit-lane ops ---- */
static inline void rt_v_pmuludq(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { (void)imm; for (int i = 0; i < vl / 8; i++) r->q[i] = (uint64_t)a->d[2 * i] * b->d[2 * i]; }
static inline void rt_v_pmuldq(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { (void)imm; for (int i = 0; i < vl / 8; i++) r->sq[i] = (int64_t)a->sd[2 * i] * b->sd[2 * i]; }
static inline void rt_v_pmaddwd(RtV *r, const RtV *a, const RtV *b, int vl, int imm) {
    (void)imm;
    for (int i = 0; i < vl / 4; i++) r->d[i] = (uint32_t)((int64_t)a->sw[2 * i] * b->sw[2 * i] + (int64_t)a->sw[2 * i + 1] * b->sw[2 * i + 1]);
}
static inline void rt_v_pmaddubsw(RtV *r, const RtV *a, const RtV *b, int vl, int imm) {
    (void)imm;
    for (int i = 0; i < vl / 2; i++) r->sw[i] = rt_ssw((int)a->b[2 * i] * b->sb[2 * i] + (int)a->b[2 * i + 1] * b->sb[2 * i + 1]);
}
static inline void rt_v_psadbw(RtV *r, const RtV *a, const RtV *b, int vl, int imm) {
    (void)imm;
    for (int i = 0; i < vl / 8; i++) {
        unsigned s = 0;
        for (int k = 0; k < 8; k++) { int d = (int)a->b[8 * i + k] - (int)b->b[8 * i + k]; s += (unsigned)(d < 0 ? -d : d); }
        r->q[i] = s;
    }
}
#define RT_VHORIZ(NAME, F, N, T, EXPR) \
static inline void rt_v_##NAME(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { \
    (void)imm; \
    for (int l = 0; l < vl / 16; l++) { \
        const T *x = a->F + l * N, *y = b->F + l * N; T *o = r->F + l * N; \
        for (int i = 0; i < N / 2; i++) { T p = x[2 * i], q = x[2 * i + 1]; o[i] = EXPR; } \
        for (int i = 0; i < N / 2; i++) { T p = y[2 * i], q = y[2 * i + 1]; o[N / 2 + i] = EXPR; } \
    } }
RT_VHORIZ(phaddw, w, 8, uint16_t, (uint16_t)(p + q))
RT_VHORIZ(phaddd, d, 4, uint32_t, p + q)
RT_VHORIZ(phaddsw, sw, 8, int16_t, rt_ssw(p + q))
RT_VHORIZ(phsubw, w, 8, uint16_t, (uint16_t)(p - q))
RT_VHORIZ(phsubd, d, 4, uint32_t, p - q)
RT_VHORIZ(phsubsw, sw, 8, int16_t, rt_ssw(p - q))
RT_VHORIZ(haddps, f, 4, float, rt_addf(p, q))
RT_VHORIZ(haddpd, df, 2, double, rt_addd(p, q))
RT_VHORIZ(hsubps, f, 4, float, rt_subf(p, q))
RT_VHORIZ(hsubpd, df, 2, double, rt_subd(p, q))

static inline void rt_v_pshufb(RtV *r, const RtV *a, const RtV *b, int vl, int imm) {
    (void)imm;
    for (int i = 0; i < vl; i++) { int l = i & ~15; r->b[i] = (b->b[i] & 0x80) ? 0 : a->b[l + (b->b[i] & 15)]; }
}
static inline void rt_v_palignr(RtV *r, const RtV *a, const RtV *b, int vl, int imm) {
    for (int l = 0; l < vl; l += 16) {
        uint8_t t[32];
        memcpy(t, b->b + l, 16); memcpy(t + 16, a->b + l, 16);
        for (int i = 0; i < 16; i++) r->b[l + i] = (imm + i < 32) ? t[imm + i] : 0;
    }
}
/* Interleave the low (hi = 0) or high (hi = 1) halves of each 128-bit lane. */
#define RT_VUNPCK(NAME, F, N, HI) \
static inline void rt_v_##NAME(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { \
    (void)imm; \
    for (int l = 0; l < vl / 16; l++) for (int i = 0; i < N / 2; i++) { \
        r->F[l * N + 2 * i] = a->F[l * N + HI * (N / 2) + i]; r->F[l * N + 2 * i + 1] = b->F[l * N + HI * (N / 2) + i]; } }
RT_VUNPCK(punpcklbw, b, 16, 0)
RT_VUNPCK(punpcklwd, w, 8, 0)
RT_VUNPCK(punpckldq, d, 4, 0)
RT_VUNPCK(punpcklqdq, q, 2, 0)
RT_VUNPCK(punpckhbw, b, 16, 1)
RT_VUNPCK(punpckhwd, w, 8, 1)
RT_VUNPCK(punpckhdq, d, 4, 1)
RT_VUNPCK(punpckhqdq, q, 2, 1)
#define RT_VPACK(NAME, SF, DF, N, SAT) \
static inline void rt_v_##NAME(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { \
    (void)imm; \
    for (int l = 0; l < vl / 16; l++) for (int i = 0; i < N; i++) { \
        r->DF[l * 2 * N + i] = SAT(a->SF[l * N + i]); r->DF[l * 2 * N + N + i] = SAT(b->SF[l * N + i]); } }
static inline int16_t rt_ssw32(int32_t v) { return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }
static inline uint16_t rt_usw32(int32_t v) { return (uint16_t)(v > 65535 ? 65535 : v < 0 ? 0 : v); }
RT_VPACK(packsswb, sw, sb, 8, rt_ssb)
RT_VPACK(packuswb, sw, b, 8, rt_usb)
RT_VPACK(packssdw, sd, sw, 4, rt_ssw32)
RT_VPACK(packusdw, sd, w, 4, rt_usw32)
static inline void rt_v_pshufd(RtV *r, const RtV *a, const RtV *b, int vl, int imm) {
    (void)b; for (int i = 0; i < vl / 4; i++) r->d[i] = a->d[(i & ~3) + ((imm >> (2 * (i & 3))) & 3)];
}
static inline void rt_v_pshuflw(RtV *r, const RtV *a, const RtV *b, int vl, int imm) {
    (void)b;
    for (int i = 0; i < vl / 2; i++) r->w[i] = (i & 4) ? a->w[i] : a->w[(i & ~3) + ((imm >> (2 * (i & 3))) & 3)];
}
static inline void rt_v_pshufhw(RtV *r, const RtV *a, const RtV *b, int vl, int imm) {
    (void)b;
    for (int i = 0; i < vl / 2; i++) r->w[i] = (i & 4) ? a->w[(i & ~3) + ((imm >> (2 * (i & 3))) & 3)] : a->w[i];
}
static inline void rt_v_shufps(RtV *r, const RtV *a, const RtV *b, int vl, int imm) {
    for (int i = 0; i < vl / 4; i++) { int l = i & ~3, k = i & 3; const RtV *s = k < 2 ? a : b; r->d[i] = s->d[l + ((imm >> (2 * k)) & 3)]; }
}
static inline void rt_v_shufpd(RtV *r, const RtV *a, const RtV *b, int vl, int imm) {
    for (int i = 0; i < vl / 8; i++) { int l = i & ~1; const RtV *s = (i & 1) ? b : a; r->q[i] = s->q[l + ((imm >> i) & 1)]; }
}
static inline void rt_v_pslldq(RtV *r, const RtV *a, const RtV *b, int vl, int imm) {
    (void)b; for (int i = 0; i < vl; i++) { int k = i & 15; r->b[i] = (imm <= k) ? a->b[i - imm] : 0; }
}
static inline void rt_v_psrldq(RtV *r, const RtV *a, const RtV *b, int vl, int imm) {
    (void)b; for (int i = 0; i < vl; i++) { int k = i & 15; r->b[i] = (k + imm < 16) ? a->b[i + imm] : 0; }
}
/* Shifts by an immediate or by the low 64 bits of a vector: counts past the element width
   give zero (logical) or the sign (arithmetic). */
static inline void rt_v_shift(RtV *r, const RtV *a, uint64_t n, int vl, int esz, int kind) {
    for (int i = 0; i < vl / esz; i++) {
        switch (esz * 4 + kind) {
        case 8: r->w[i] = n > 15 ? 0 : (uint16_t)(a->w[i] << n); break;
        case 9: r->w[i] = n > 15 ? 0 : (uint16_t)(a->w[i] >> n); break;
        case 10: r->sw[i] = (int16_t)(a->sw[i] >> (n > 15 ? 15 : n)); break;
        case 16: r->d[i] = n > 31 ? 0 : a->d[i] << n; break;
        case 17: r->d[i] = n > 31 ? 0 : a->d[i] >> n; break;
        case 18: r->sd[i] = a->sd[i] >> (n > 31 ? 31 : n); break;
        case 32: r->q[i] = n > 63 ? 0 : a->q[i] << n; break;
        default: r->q[i] = n > 63 ? 0 : a->q[i] >> n; break;
        }
    }
}
static inline void rt_v_blendv(RtV *r, const RtV *a, const RtV *b, const RtV *m, int vl, int esz) {
    for (int i = 0; i < vl; i += esz) { const RtV *s = (m->b[i + esz - 1] & 0x80) ? b : a; memcpy(r->b + i, s->b + i, (size_t)esz); }
}
static inline void rt_v_dpps(RtV *r, const RtV *a, const RtV *b, int vl, int imm) {
    for (int l = 0; l < vl / 4; l += 4) {
        float t[4];
        for (int i = 0; i < 4; i++) t[i] = ((imm >> (4 + i)) & 1) ? rt_mulf(a->f[l + i], b->f[l + i]) : 0.0f;
        float s = rt_addf(rt_addf(t[0], t[1]), rt_addf(t[2], t[3]));
        for (int i = 0; i < 4; i++) r->f[l + i] = ((imm >> i) & 1) ? s : 0.0f;
    }
}
static inline void rt_v_dppd(RtV *r, const RtV *a, const RtV *b, int vl, int imm) {
    (void)vl;
    double t0 = (imm & 0x10) ? rt_muld(a->df[0], b->df[0]) : 0.0, t1 = (imm & 0x20) ? rt_muld(a->df[1], b->df[1]) : 0.0;
    double s = rt_addd(t0, t1);
    r->df[0] = (imm & 1) ? s : 0.0; r->df[1] = (imm & 2) ? s : 0.0;
}
static inline void rt_v_mpsadbw(RtV *r, const RtV *a, const RtV *b, int vl, int imm) {
    for (int l = 0; l < vl / 16; l++) {
        int sel = l ? imm >> 3 : imm, o1 = 16 * l + ((sel >> 2) & 1) * 4, o2 = 16 * l + (sel & 3) * 4;
        for (int i = 0; i < 8; i++) {
            unsigned s = 0;
            for (int k = 0; k < 4; k++) { int d = (int)a->b[o1 + i + k] - (int)b->b[o2 + k]; s += (unsigned)(d < 0 ? -d : d); }
            r->w[8 * l + i] = (uint16_t)s;
        }
    }
}
static inline void rt_v_phminposuw(RtV *r, const RtV *a, const RtV *b, int vl, int imm) {
    (void)b; (void)vl; (void)imm;
    int idx = 0;
    for (int i = 1; i < 8; i++) if (a->w[i] < a->w[idx]) idx = i;
    uint16_t m = a->w[idx];
    memset(r, 0, 32); r->w[0] = m; r->w[1] = (uint16_t)idx;
}
static inline void rt_v_insertps(RtV *r, const RtV *a, const RtV *b, int vl, int imm) {
    (void)vl;
    *r = *a; r->d[(imm >> 4) & 3] = b->d[(imm >> 6) & 3];
    for (int i = 0; i < 4; i++) if ((imm >> i) & 1) r->d[i] = 0;
}
/* Sign- or zero-extending moves: S source bytes per element, D destination bytes. */
#define RT_VPMOVX(NAME, SF, DF, DS) \
static inline void rt_v_##NAME(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { \
    (void)b; (void)imm; RtV s = *a; for (int i = 0; i < vl / DS; i++) r->DF[i] = s.SF[i]; }
RT_VPMOVX(pmovsxbw, sb, sw, 2)
RT_VPMOVX(pmovsxbd, sb, sd, 4)
RT_VPMOVX(pmovsxbq, sb, sq, 8)
RT_VPMOVX(pmovsxwd, sw, sd, 4)
RT_VPMOVX(pmovsxwq, sw, sq, 8)
RT_VPMOVX(pmovsxdq, sd, sq, 8)
RT_VPMOVX(pmovzxbw, b, w, 2)
RT_VPMOVX(pmovzxbd, b, d, 4)
RT_VPMOVX(pmovzxbq, b, q, 8)
RT_VPMOVX(pmovzxwd, w, d, 4)
RT_VPMOVX(pmovzxwq, w, q, 8)
RT_VPMOVX(pmovzxdq, d, q, 8)

/* ---- AVX/AVX2 broadcasts, lane moves and permutes ---- */
#define RT_VBCAST(NAME, F, SZ) \
static inline void rt_v_##NAME(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { \
    (void)b; (void)imm; for (int i = 0; i < vl / SZ; i++) r->F[i] = a->F[0]; }
RT_VBCAST(broadcastss, d, 4)
RT_VBCAST(broadcastsd, q, 8)
RT_VBCAST(pbroadcastb, b, 1)
RT_VBCAST(pbroadcastw, w, 2)
RT_VBCAST(pbroadcastd, d, 4)
RT_VBCAST(pbroadcastq, q, 8)
static inline void rt_v_broadcast128(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { (void)b; (void)vl; (void)imm; memcpy(r->b, a->b, 16); memcpy(r->b + 16, a->b, 16); }
static inline void rt_v_extract128(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { (void)b; (void)vl; memset(r, 0, 32); memcpy(r->b, a->b + 16 * (imm & 1), 16); }
static inline void rt_v_insert128(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { (void)vl; *r = *a; memcpy(r->b + 16 * (imm & 1), b->b, 16); }
static inline void rt_v_perm2x128(RtV *r, const RtV *a, const RtV *b, int vl, int imm) {
    (void)vl;
    for (int h = 0; h < 2; h++) {
        int s = (imm >> (4 * h)) & 15;
        if (s & 8) memset(r->b + 16 * h, 0, 16);
        else memcpy(r->b + 16 * h, ((s & 2) ? b : a)->b + 16 * (s & 1), 16);
    }
}
static inline void rt_v_permq(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { (void)b; (void)vl; for (int i = 0; i < 4; i++) r->q[i] = a->q[(imm >> (2 * i)) & 3]; }
/* vpermd/vpermps: `a` holds the indices, `b` the data. */
static inline void rt_v_permd(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { (void)vl; (void)imm; for (int i = 0; i < 8; i++) r->d[i] = b->d[a->d[i] & 7]; }
static inline void rt_v_permilps_imm(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { (void)b; for (int i = 0; i < vl / 4; i++) r->d[i] = a->d[(i & ~3) + ((imm >> (2 * (i & 3))) & 3)]; }
static inline void rt_v_permilpd_imm(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { (void)b; for (int i = 0; i < vl / 8; i++) r->q[i] = a->q[(i & ~1) + ((imm >> i) & 1)]; }
static inline void rt_v_permilps(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { (void)imm; for (int i = 0; i < vl / 4; i++) r->d[i] = a->d[(i & ~3) + (b->d[i] & 3)]; }
static inline void rt_v_permilpd(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { (void)imm; for (int i = 0; i < vl / 8; i++) r->q[i] = a->q[(i & ~1) + ((b->q[i] >> 1) & 1)]; }

/* ---- FMA: dst = op(x * y, z) rounded once. kind: 0 add, 1 sub, 2 -x*y + z, 3 -x*y - z,
   4 addsub (sub on even elements), 5 subadd (add on even elements). A NaN operand is returned
   quieted and without the negation, the first of x, y, z in that order (measured on hardware:
   the order of the formula, not of the instruction operands). ---- */
static inline double rt_fmad(double x, double y, double z, int neg_p, int neg_z) {
    if (x != x) return rt_qnand(x);
    if (y != y) return rt_qnand(y);
    if (z != z) return rt_qnand(z);
    double r = __builtin_fma(neg_p ? -x : x, y, neg_z ? -z : z);
    return r != r ? RT_DNAND : r;
}
static inline float rt_fmaf(float x, float y, float z, int neg_p, int neg_z) {
    if (x != x) return rt_qnanf(x);
    if (y != y) return rt_qnanf(y);
    if (z != z) return rt_qnanf(z);
    float r = __builtin_fmaf(neg_p ? -x : x, y, neg_z ? -z : z);
    return r != r ? RT_DNANF : r;
}
/* order: 132 (o1 * o3 + o2), 213 (o2 * o1 + o3), 231 (o2 * o3 + o1). `n` elements (1: scalar). */
static inline void rt_v_fma(RtV *r, const RtV *o1, const RtV *o2, const RtV *o3, int n, int dbl, int order, int kind) {
    *r = *o1;
    for (int i = 0; i < n; i++) {
        int sub = kind == 1 || kind == 3 || (kind == 4 && !(i & 1)) || (kind == 5 && (i & 1));
        int negp = kind == 2 || kind == 3;
        if (dbl) {
            double a = o1->df[i], b = o2->df[i], c = o3->df[i];
            double x = order == 132 ? a : b, y = order == 132 ? c : order == 213 ? a : c, z = order == 132 ? b : order == 213 ? c : a;
            r->df[i] = rt_fmad(x, y, z, negp, sub);
        } else {
            float a = o1->f[i], b = o2->f[i], c = o3->f[i];
            float x = order == 132 ? a : b, y = order == 132 ? c : order == 213 ? a : c, z = order == 132 ? b : order == 213 ? c : a;
            r->f[i] = rt_fmaf(x, y, z, negp, sub);
        }
    }
}

/* ---- F16C ---- */
static inline float rt_h2f(uint16_t h) {
    uint32_t s = (uint32_t)(h & 0x8000u) << 16, e = (h >> 10) & 31u, m = h & 0x3FFu;
    if (e == 31) return rt_u2f(s | 0x7F800000u | (m << 13) | (m ? 0x00400000u : 0));
    if (e == 0) { float v = (float)m * (1.0f / 16777216.0f); return s ? -v : v; }
    return rt_u2f(s | ((e + 112u) << 23) | (m << 13));
}
/* Drops `s` low bits of `m`, rounding with `rc` (0 nearest-even, 1 down, 2 up, 3 to zero). */
static inline uint64_t rt_shift_round(uint64_t m, int s, int rc, int neg) {
    if (s <= 0) return m << -s;
    if (s > 60) s = 60;
    uint64_t q = m >> s, rem = m & ((1ULL << s) - 1), half = 1ULL << (s - 1);
    int up = rc == 0 ? (rem > half || (rem == half && (q & 1))) : rc == 1 ? (neg && rem) : rc == 2 ? (!neg && rem) : 0;
    return q + (uint64_t)up;
}
static inline uint16_t rt_f2h(float f, int rc) {
    uint32_t u = rt_f2u(f), e = (u >> 23) & 0xFFu, m = u & 0x7FFFFFu;
    uint16_t s = (uint16_t)((u >> 16) & 0x8000u);
    int neg = s != 0;
    if (e == 0xFF) return (uint16_t)(s | 0x7C00u | (m ? (0x0200u | (m >> 13)) : 0));
    if (e == 0 && m == 0) return s;
    uint64_t mant = e ? (m | 0x800000u) : m;
    int ex = (e ? (int)e : 1) - 150;
    int top = ex + 63 - __builtin_clzll(mant);
    int k = top - 10 < -24 ? -24 : top - 10;
    uint64_t q = rt_shift_round(mant, k - ex, rc, neg);
    if (q >= 2048) { q >>= 1; k++; }
    if (q < 1024) return (uint16_t)(s | q);
    int ef = k + 25;
    if (ef >= 31) {
        int to_inf = rc == 0 || (rc == 1 && neg) || (rc == 2 && !neg);
        return (uint16_t)(s | (to_inf ? 0x7C00u : 0x7BFFu));
    }
    return (uint16_t)(s | (ef << 10) | (q - 1024));
}
/* vcvtph2ps: `vl` is the destination size. */
static inline void rt_v_cvtph2ps(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { (void)b; (void)imm; RtV s = *a; for (int i = 0; i < vl / 4; i++) r->f[i] = rt_h2f(s.w[i]); }
/* vcvtps2ph: `vl` is the source size; imm bit 2 takes the rounding from MXCSR. */
static inline void rt_v_cvtps2ph(RtV *r, const RtV *a, const RtV *b, int vl, int imm) {
    (void)b; int rc = (imm & 4) ? rt_mxcsr_rc() : (imm & 3);
    memset(r, 0, 32); for (int i = 0; i < vl / 4; i++) r->w[i] = rt_f2h(a->f[i], rc);
}

/* ---- AES-NI, PCLMULQDQ, SHA ---- */
static const uint8_t rt_aes_sbox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16,
};
static const uint8_t rt_aes_isbox[256] = {
    0x52, 0x09, 0x6a, 0xd5, 0x30, 0x36, 0xa5, 0x38, 0xbf, 0x40, 0xa3, 0x9e, 0x81, 0xf3, 0xd7, 0xfb,
    0x7c, 0xe3, 0x39, 0x82, 0x9b, 0x2f, 0xff, 0x87, 0x34, 0x8e, 0x43, 0x44, 0xc4, 0xde, 0xe9, 0xcb,
    0x54, 0x7b, 0x94, 0x32, 0xa6, 0xc2, 0x23, 0x3d, 0xee, 0x4c, 0x95, 0x0b, 0x42, 0xfa, 0xc3, 0x4e,
    0x08, 0x2e, 0xa1, 0x66, 0x28, 0xd9, 0x24, 0xb2, 0x76, 0x5b, 0xa2, 0x49, 0x6d, 0x8b, 0xd1, 0x25,
    0x72, 0xf8, 0xf6, 0x64, 0x86, 0x68, 0x98, 0x16, 0xd4, 0xa4, 0x5c, 0xcc, 0x5d, 0x65, 0xb6, 0x92,
    0x6c, 0x70, 0x48, 0x50, 0xfd, 0xed, 0xb9, 0xda, 0x5e, 0x15, 0x46, 0x57, 0xa7, 0x8d, 0x9d, 0x84,
    0x90, 0xd8, 0xab, 0x00, 0x8c, 0xbc, 0xd3, 0x0a, 0xf7, 0xe4, 0x58, 0x05, 0xb8, 0xb3, 0x45, 0x06,
    0xd0, 0x2c, 0x1e, 0x8f, 0xca, 0x3f, 0x0f, 0x02, 0xc1, 0xaf, 0xbd, 0x03, 0x01, 0x13, 0x8a, 0x6b,
    0x3a, 0x91, 0x11, 0x41, 0x4f, 0x67, 0xdc, 0xea, 0x97, 0xf2, 0xcf, 0xce, 0xf0, 0xb4, 0xe6, 0x73,
    0x96, 0xac, 0x74, 0x22, 0xe7, 0xad, 0x35, 0x85, 0xe2, 0xf9, 0x37, 0xe8, 0x1c, 0x75, 0xdf, 0x6e,
    0x47, 0xf1, 0x1a, 0x71, 0x1d, 0x29, 0xc5, 0x89, 0x6f, 0xb7, 0x62, 0x0e, 0xaa, 0x18, 0xbe, 0x1b,
    0xfc, 0x56, 0x3e, 0x4b, 0xc6, 0xd2, 0x79, 0x20, 0x9a, 0xdb, 0xc0, 0xfe, 0x78, 0xcd, 0x5a, 0xf4,
    0x1f, 0xdd, 0xa8, 0x33, 0x88, 0x07, 0xc7, 0x31, 0xb1, 0x12, 0x10, 0x59, 0x27, 0x80, 0xec, 0x5f,
    0x60, 0x51, 0x7f, 0xa9, 0x19, 0xb5, 0x4a, 0x0d, 0x2d, 0xe5, 0x7a, 0x9f, 0x93, 0xc9, 0x9c, 0xef,
    0xa0, 0xe0, 0x3b, 0x4d, 0xae, 0x2a, 0xf5, 0xb0, 0xc8, 0xeb, 0xbb, 0x3c, 0x83, 0x53, 0x99, 0x61,
    0x17, 0x2b, 0x04, 0x7e, 0xba, 0x77, 0xd6, 0x26, 0xe1, 0x69, 0x14, 0x63, 0x55, 0x21, 0x0c, 0x7d,
};
static const uint32_t rt_crc32c_nib[16] = {
    0x00000000u, 0x105ec76fu, 0x20bd8edeu, 0x30e349b1u, 0x417b1dbcu, 0x5125dad3u, 0x61c69362u, 0x7198540du, 0x82f63b78u, 0x92a8fc17u, 0xa24bb5a6u, 0xb21572c9u, 0xc38d26c4u, 0xd3d3e1abu, 0xe330a81au, 0xf36e6f75u,
};
static inline uint8_t rt_xt(uint8_t x) { return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1B : 0)); }
static inline uint8_t rt_gmul(uint8_t x, uint8_t y) { uint8_t r = 0; while (y) { if (y & 1) r ^= x; x = rt_xt(x); y >>= 1; } return r; }
static inline void rt_aes_mix(uint8_t s[16], int inv) {
    for (int c = 0; c < 4; c++) {
        uint8_t *p = s + 4 * c, a0 = p[0], a1 = p[1], a2 = p[2], a3 = p[3];
        if (!inv) {
            p[0] = (uint8_t)(rt_xt(a0) ^ rt_xt(a1) ^ a1 ^ a2 ^ a3);
            p[1] = (uint8_t)(a0 ^ rt_xt(a1) ^ rt_xt(a2) ^ a2 ^ a3);
            p[2] = (uint8_t)(a0 ^ a1 ^ rt_xt(a2) ^ rt_xt(a3) ^ a3);
            p[3] = (uint8_t)(rt_xt(a0) ^ a0 ^ a1 ^ a2 ^ rt_xt(a3));
        } else {
            p[0] = (uint8_t)(rt_gmul(a0, 14) ^ rt_gmul(a1, 11) ^ rt_gmul(a2, 13) ^ rt_gmul(a3, 9));
            p[1] = (uint8_t)(rt_gmul(a0, 9) ^ rt_gmul(a1, 14) ^ rt_gmul(a2, 11) ^ rt_gmul(a3, 13));
            p[2] = (uint8_t)(rt_gmul(a0, 13) ^ rt_gmul(a1, 9) ^ rt_gmul(a2, 14) ^ rt_gmul(a3, 11));
            p[3] = (uint8_t)(rt_gmul(a0, 11) ^ rt_gmul(a1, 13) ^ rt_gmul(a2, 9) ^ rt_gmul(a3, 14));
        }
    }
}
/* One AES round on each 128-bit lane: dec selects the inverse round, last skips MixColumns. */
static inline void rt_aes_round(RtV *r, const RtV *a, const RtV *b, int vl, int dec, int last) {
    for (int l = 0; l < vl; l += 16) {
        uint8_t s[16];
        for (int i = 0; i < 16; i++) {
            int row = i & 3, col = i >> 2, from = 4 * ((col + (dec ? 4 - row : row)) & 3) + row;
            s[i] = dec ? rt_aes_isbox[a->b[l + from]] : rt_aes_sbox[a->b[l + from]];
        }
        if (!last) rt_aes_mix(s, dec);
        for (int i = 0; i < 16; i++) r->b[l + i] = s[i] ^ b->b[l + i];
    }
}
#if defined(__aarch64__) && (defined(__ARM_FEATURE_CRYPTO) || defined(__ARM_FEATURE_AES))
/* ARMv8 AESE computes SubBytes(ShiftRows(x ^ k)) and AESD the inverse, so with a zero key they
   give the x86 round without the key XOR. These are constant time, unlike the tables. */
static inline uint8x16_t rt_aes_lane(const RtV *v, int l) { return vld1q_u8(v->b + l); }
static inline void rt_aes_round_hw(RtV *r, const RtV *a, const RtV *b, int vl, int dec, int last) {
    for (int l = 0; l < vl; l += 16) {
        uint8x16_t s = rt_aes_lane(a, l), z = vdupq_n_u8(0);
        s = dec ? vaesdq_u8(s, z) : vaeseq_u8(s, z);
        if (!last) s = dec ? vaesimcq_u8(s) : vaesmcq_u8(s);
        vst1q_u8(r->b + l, veorq_u8(s, rt_aes_lane(b, l)));
    }
}
static inline void rt_v_aesenc(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { (void)imm; rt_aes_round_hw(r, a, b, vl, 0, 0); }
static inline void rt_v_aesenclast(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { (void)imm; rt_aes_round_hw(r, a, b, vl, 0, 1); }
static inline void rt_v_aesdec(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { (void)imm; rt_aes_round_hw(r, a, b, vl, 1, 0); }
static inline void rt_v_aesdeclast(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { (void)imm; rt_aes_round_hw(r, a, b, vl, 1, 1); }
static inline void rt_v_aesimc(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { (void)b; (void)vl; (void)imm; memset(r, 0, 32); vst1q_u8(r->b, vaesimcq_u8(rt_aes_lane(a, 0))); }
/* SubWord: with the word in all four columns ShiftRows changes nothing, so AESE is SubBytes. */
static inline uint32_t rt_aes_subword(uint32_t w) { return vgetq_lane_u32(vreinterpretq_u32_u8(vaeseq_u8(vreinterpretq_u8_u32(vdupq_n_u32(w)), vdupq_n_u8(0))), 0); }
#else
/* shortcut: without host AES instructions (the x86-64 Linux test host) the rounds use S-box
   tables, so their memory accesses depend on the data; fine for testing, not for secrets.
   Apple Silicon always takes the ARMv8 path above. */
static inline void rt_v_aesenc(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { (void)imm; rt_aes_round(r, a, b, vl, 0, 0); }
static inline void rt_v_aesenclast(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { (void)imm; rt_aes_round(r, a, b, vl, 0, 1); }
static inline void rt_v_aesdec(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { (void)imm; rt_aes_round(r, a, b, vl, 1, 0); }
static inline void rt_v_aesdeclast(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { (void)imm; rt_aes_round(r, a, b, vl, 1, 1); }
static inline void rt_v_aesimc(RtV *r, const RtV *a, const RtV *b, int vl, int imm) { (void)b; (void)vl; (void)imm; memset(r, 0, 32); memcpy(r->b, a->b, 16); rt_aes_mix(r->b, 1); }
static inline uint32_t rt_aes_subword(uint32_t w) {
    return (uint32_t)rt_aes_sbox[w & 0xFF] | ((uint32_t)rt_aes_sbox[(w >> 8) & 0xFF] << 8) | ((uint32_t)rt_aes_sbox[(w >> 16) & 0xFF] << 16) | ((uint32_t)rt_aes_sbox[w >> 24] << 24);
}
#endif
static inline uint32_t rt_rotr32(uint32_t x, int n) { n &= 31; return n ? (x >> n) | (x << (32 - n)) : x; }
static inline uint32_t rt_rotl32(uint32_t x, int n) { n &= 31; return n ? (x << n) | (x >> (32 - n)) : x; }
static inline void rt_v_aeskeygenassist(RtV *r, const RtV *a, const RtV *b, int vl, int imm) {
    (void)b; (void)vl;
    uint32_t x1 = rt_aes_subword(a->d[1]), x3 = rt_aes_subword(a->d[3]), rc = (uint32_t)(imm & 0xFF);
    memset(r, 0, 32);
    r->d[0] = x1; r->d[1] = rt_rotr32(x1, 8) ^ rc; r->d[2] = x3; r->d[3] = rt_rotr32(x3, 8) ^ rc;
}
static inline void rt_v_pclmulqdq(RtV *r, const RtV *a, const RtV *b, int vl, int imm) {
    for (int l = 0; l < vl / 8; l += 2) {
        uint64_t x = a->q[l + (imm & 1)], y = b->q[l + ((imm >> 4) & 1)], lo = 0, hi = 0;
#if defined(__aarch64__) && (defined(__ARM_FEATURE_CRYPTO) || defined(__ARM_FEATURE_AES))
        poly128_t p = vmull_p64((poly64_t)x, (poly64_t)y);
        memcpy(&r->q[l], &p, 16);
        (void)lo; (void)hi;
#else
        /* shortcut: bit loop without host carry-less multiply; its timing depends on y. */
        for (int i = 0; i < 64; i++) if ((y >> i) & 1) { lo ^= x << i; if (i) hi ^= x >> (64 - i); }
        r->q[l] = lo; r->q[l + 1] = hi;
#endif
    }
}
static inline void rt_v_sha1rnds4(RtV *r, const RtV *a, const RtV *b, int vl, int imm) {
    (void)vl;
    static const uint32_t k[4] = {0x5A827999u, 0x6ED9EBA1u, 0x8F1BBCDCu, 0xCA62C1D6u};
    uint32_t A = a->d[3], B = a->d[2], C = a->d[1], D = a->d[0], E = 0, w[4] = {b->d[3], b->d[2], b->d[1], b->d[0]};
    for (int i = 0; i < 4; i++) {
        uint32_t f;
        switch (imm & 3) { case 0: f = (B & C) ^ (~B & D); break; case 2: f = (B & C) ^ (B & D) ^ (C & D); break; default: f = B ^ C ^ D; }
        uint32_t t = f + rt_rotl32(A, 5) + w[i] + E + k[imm & 3];
        E = D; D = C; C = rt_rotl32(B, 30); B = A; A = t;
    }
    memset(r, 0, 32); r->d[3] = A; r->d[2] = B; r->d[1] = C; r->d[0] = D;
}
static inline void rt_v_sha1nexte(RtV *r, const RtV *a, const RtV *b, int vl, int imm) {
    (void)vl; (void)imm; memset(r, 0, 32); memcpy(r->b, b->b, 16); r->d[3] = b->d[3] + rt_rotl32(a->d[3], 30);
}
static inline void rt_v_sha1msg1(RtV *r, const RtV *a, const RtV *b, int vl, int imm) {
    (void)vl; (void)imm; memset(r, 0, 32);
    r->d[3] = a->d[1] ^ a->d[3]; r->d[2] = a->d[0] ^ a->d[2]; r->d[1] = b->d[3] ^ a->d[1]; r->d[0] = b->d[2] ^ a->d[0];
}
static inline void rt_v_sha1msg2(RtV *r, const RtV *a, const RtV *b, int vl, int imm) {
    (void)vl; (void)imm;
    uint32_t w16 = rt_rotl32(a->d[3] ^ b->d[2], 1), w17 = rt_rotl32(a->d[2] ^ b->d[1], 1), w18 = rt_rotl32(a->d[1] ^ b->d[0], 1), w19 = rt_rotl32(a->d[0] ^ w16, 1);
    memset(r, 0, 32); r->d[3] = w16; r->d[2] = w17; r->d[1] = w18; r->d[0] = w19;
}
static inline void rt_v_sha256rnds2(RtV *r, const RtV *a, const RtV *b, const RtV *k) {
    uint32_t A = b->d[3], B = b->d[2], C = a->d[3], D = a->d[2], E = b->d[1], F = b->d[0], G = a->d[1], H = a->d[0];
    for (int i = 0; i < 2; i++) {
        uint32_t ch = (E & F) ^ (~E & G), maj = (A & B) ^ (A & C) ^ (B & C);
        uint32_t s0 = rt_rotr32(A, 2) ^ rt_rotr32(A, 13) ^ rt_rotr32(A, 22), s1 = rt_rotr32(E, 6) ^ rt_rotr32(E, 11) ^ rt_rotr32(E, 25);
        uint32_t t = ch + s1 + k->d[i] + H;
        H = G; G = F; F = E; E = t + D; D = C; C = B; B = A; A = t + maj + s0;
    }
    memset(r, 0, 32); r->d[3] = A; r->d[2] = B; r->d[1] = E; r->d[0] = F;
}
static inline uint32_t rt_sha_s0(uint32_t x) { return rt_rotr32(x, 7) ^ rt_rotr32(x, 18) ^ (x >> 3); }
static inline uint32_t rt_sha_s1(uint32_t x) { return rt_rotr32(x, 17) ^ rt_rotr32(x, 19) ^ (x >> 10); }
static inline void rt_v_sha256msg1(RtV *r, const RtV *a, const RtV *b, int vl, int imm) {
    (void)vl; (void)imm; memset(r, 0, 32);
    r->d[3] = a->d[3] + rt_sha_s0(b->d[0]); r->d[2] = a->d[2] + rt_sha_s0(a->d[3]);
    r->d[1] = a->d[1] + rt_sha_s0(a->d[2]); r->d[0] = a->d[0] + rt_sha_s0(a->d[1]);
}
static inline void rt_v_sha256msg2(RtV *r, const RtV *a, const RtV *b, int vl, int imm) {
    (void)vl; (void)imm;
    uint32_t w16 = a->d[0] + rt_sha_s1(b->d[2]), w17 = a->d[1] + rt_sha_s1(b->d[3]);
    uint32_t w18 = a->d[2] + rt_sha_s1(w16), w19 = a->d[3] + rt_sha_s1(w17);
    memset(r, 0, 32); r->d[3] = w19; r->d[2] = w18; r->d[1] = w17; r->d[0] = w16;
}

/* ---- SSE4.2 string compares ---- */
static inline int rt_pcmpstr_ilen(const RtV *v, int words) {
    int n = words ? 8 : 16;
    for (int i = 0; i < n; i++) if (words ? v->w[i] == 0 : v->b[i] == 0) return i;
    return n;
}
static inline int rt_pcmpstr_elen(int64_t len, int words) {
    int64_t n = words ? 8 : 16;
    if (len < 0) len = len == INT64_MIN ? n : -len;
    return (int)(len > n ? n : len);
}
/* Returns IntRes2 and sets the flags. `a` is the register operand, `b` the r/m operand. */
static inline uint32_t rt_pcmpstr(CpuState *c, const RtV *a, const RtV *b, int la, int lb, int imm) {
    int words = imm & 1, sgn = (imm >> 1) & 1, agg = (imm >> 2) & 3, pol = (imm >> 4) & 3, n = words ? 8 : 16;
#define RT_EL(v, i) (words ? (sgn ? (int)(v)->sw[i] : (int)(v)->w[i]) : (sgn ? (int)(v)->sb[i] : (int)(v)->b[i]))
    uint32_t res = 0;
    for (int j = 0; j < n; j++) {
        int bit = 0, bv = j < lb;
        if (agg == 0) {
            for (int i = 0; i < la && bv; i++) if (RT_EL(a, i) == RT_EL(b, j)) { bit = 1; break; }
        } else if (agg == 1) {
            for (int i = 0; i + 1 < la && bv; i += 2) if (RT_EL(a, i) <= RT_EL(b, j) && RT_EL(b, j) <= RT_EL(a, i + 1)) { bit = 1; break; }
        } else if (agg == 2) {
            bit = (j < la && bv) ? RT_EL(a, j) == RT_EL(b, j) : (j >= la && !bv);
        } else {
            bit = 1;
            for (int k = 0; k < n - j; k++) {
                int br = k >= la ? 1 : (j + k) >= lb ? 0 : RT_EL(a, k) == RT_EL(b, j + k);
                if (!br) { bit = 0; break; }
            }
        }
        res |= (uint32_t)bit << j;
    }
#undef RT_EL
    uint32_t all = (1u << n) - 1u;
    if (pol == 1) res ^= all;
    else if (pol == 3) res ^= ((1u << lb) - 1u) & all;
    c->cf = res != 0; c->zf = lb < n; c->sf = la < n; c->of = res & 1u; c->pf = 0;
    return res;
}
static inline uint32_t rt_pcmpstr_index(uint32_t res, int imm) {
    int n = (imm & 1) ? 8 : 16;
    if (!res) return (uint32_t)n;
    return (imm & 0x40) ? (uint32_t)(31 - __builtin_clz(res)) : (uint32_t)__builtin_ctz(res);
}
static inline void rt_pcmpstr_mask(RtV *r, uint32_t res, int imm) {
    memset(r, 0, 32);
    if (!(imm & 0x40)) { r->d[0] = res; return; }
    for (int i = 0; i < ((imm & 1) ? 8 : 16); i++) {
        if ((imm & 1)) r->w[i] = ((res >> i) & 1) ? 0xFFFFu : 0; else r->b[i] = ((res >> i) & 1) ? 0xFFu : 0;
    }
}

/* ---- scalar bit manipulation ---- */
static inline uint32_t rt_crc32c(uint32_t crc, uint64_t v, int bytes) {
    for (int i = 0; i < bytes; i++) {
        crc ^= (uint8_t)(v >> (8 * i));
        crc = (crc >> 4) ^ rt_crc32c_nib[crc & 15u];
        crc = (crc >> 4) ^ rt_crc32c_nib[crc & 15u];
    }
    return crc;
}
static inline uint64_t rt_pdep(uint64_t src, uint64_t mask) {
    uint64_t r = 0;
    for (uint64_t bit = 1; mask; bit <<= 1) { if (src & bit) r |= mask & (0 - mask); mask &= mask - 1; }
    return r;
}
static inline uint64_t rt_pext(uint64_t src, uint64_t mask) {
    uint64_t r = 0;
    for (uint64_t bit = 1; mask; bit <<= 1) { if (src & mask & (0 - mask)) r |= bit; mask &= mask - 1; }
    return r;
}

/* fnstenv/fldenv, for the double and the long double x87 stack alike (they touch no ST(i)):
   control, status and tag words in the 28-byte layout (4 bytes each) or, with an
   operand-size prefix, the 14-byte one (2 bytes each). The instruction and operand pointers
   are stored as zero. */
static inline void rt_x87_fnstenv(uint64_t a, int bytes) {
    uint32_t words[3] = {rt_x87_fpcw, (uint32_t)((rt_x87_sw & ~0x3800u) | ((rt_x87_top & 7u) << 11)), 0xFFFFu};
    if (bytes == 14) {
        uint16_t env[7] = {(uint16_t)words[0], (uint16_t)words[1], (uint16_t)words[2], 0, 0, 0, 0};
        memcpy((void *)(uintptr_t)a, env, 14);
    } else {
        /* The upper halves of the three words read back as ones, as the CPU stores them. */
        uint32_t env[7] = {words[0] | 0xFFFF0000u, words[1] | 0xFFFF0000u, words[2] | 0xFFFF0000u, 0, 0, 0, 0};
        memcpy((void *)(uintptr_t)a, env, 28);
    }
    rt_x87_fpcw |= 0x3Fu; /* fnstenv masks all exceptions afterwards */
}
static inline void rt_x87_fldenv(uint64_t a, int bytes) {
    uint16_t cw, sw;
    int step = bytes == 14 ? 2 : 4;
    memcpy(&cw, (const void *)(uintptr_t)a, 2); memcpy(&sw, (const void *)(uintptr_t)(a + (uint64_t)step), 2);
    rt_x87_fpcw = cw; rt_x87_sw = (uint16_t)(sw & ~0x3800u); rt_x87_top = (sw >> 11) & 7u;
}

/* rcl/rcr: rotate the (bits + 1)-bit value CF:x. OF is defined for a count of 1. */
static inline uint64_t rt_rcx(CpuState *c, uint64_t x, uint64_t cnt, int bits, int left) {
    uint64_t top = 1ULL << (bits - 1), mask = bits == 64 ? ~0ULL : (top << 1) - 1;
    unsigned n = (unsigned)(cnt & (bits == 64 ? 63u : 31u));
    if (bits < 32) n %= (unsigned)(bits + 1);
    if (n == 0) return x & mask;
    x &= mask;
    if (!left && n == 1) c->of = (uint8_t)(((x & top) != 0) ^ c->cf);
    for (unsigned i = 0; i < n; i++) {
        uint8_t cf = c->cf;
        if (left) { c->cf = (x & top) != 0; x = ((x << 1) | cf) & mask; }
        else { c->cf = (uint8_t)(x & 1u); x = (x >> 1) | (cf ? top : 0); }
    }
    if (left && n == 1) c->of = (uint8_t)(((x & top) != 0) ^ c->cf);
    return x;
}

/* div/idiv. What the CPU raises #DE for, a zero divisor (1) or a quotient that does not fit (2),
   is returned to the lifted code, which raises the guest exception; the checks run before any
   C division that could overflow. 0 means the division happened. */
#define RT_DIV_ZERO() return 1u
#define RT_DIV_ERROR() return 2u
static inline unsigned rt_div8u(CpuState *c, uint64_t s) {
    uint32_t n = (uint16_t)c->rax, d = (uint8_t)s;
    if (d == 0) RT_DIV_ZERO();
    if (n / d > 0xFFu) RT_DIV_ERROR();
    c->rax = (c->rax & ~0xFFFFULL) | (n / d) | ((uint64_t)(n % d) << 8);
    return 0u;
}
static inline unsigned rt_div8s(CpuState *c, uint64_t s) {
    int32_t n = (int16_t)c->rax, d = (int8_t)s;
    if (d == 0) RT_DIV_ZERO();
    int32_t q = n / d;
    if (q > 127 || q < -128) RT_DIV_ERROR();
    c->rax = (c->rax & ~0xFFFFULL) | (uint8_t)q | ((uint64_t)(uint8_t)(n % d) << 8);
    return 0u;
}
static inline unsigned rt_div16u(CpuState *c, uint64_t s) {
    uint32_t n = ((uint32_t)(uint16_t)c->rdx << 16) | (uint16_t)c->rax, d = (uint16_t)s;
    if (d == 0) RT_DIV_ZERO();
    if (n / d > 0xFFFFu) RT_DIV_ERROR();
    c->rax = (c->rax & ~0xFFFFULL) | (uint16_t)(n / d);
    c->rdx = (c->rdx & ~0xFFFFULL) | (uint16_t)(n % d);
    return 0u;
}
static inline unsigned rt_div16s(CpuState *c, uint64_t s) {
    int64_t n = (int32_t)(((uint32_t)(uint16_t)c->rdx << 16) | (uint16_t)c->rax), d = (int16_t)s;
    if (d == 0) RT_DIV_ZERO();
    int64_t q = n / d;
    if (q > 32767 || q < -32768) RT_DIV_ERROR();
    c->rax = (c->rax & ~0xFFFFULL) | (uint16_t)q;
    c->rdx = (c->rdx & ~0xFFFFULL) | (uint16_t)(n % d);
    return 0u;
}
static inline unsigned rt_div32u(CpuState *c, uint64_t s) {
    uint64_t n = ((uint64_t)(uint32_t)c->rdx << 32) | (uint32_t)c->rax;
    uint32_t d = (uint32_t)s;
    if (d == 0) RT_DIV_ZERO();
    if ((uint32_t)c->rdx >= d) RT_DIV_ERROR();
    c->rax = (uint32_t)(n / d);
    c->rdx = (uint32_t)(n % d);
    return 0u;
}
static inline unsigned rt_div32s(CpuState *c, uint64_t s) {
    int64_t n = (int64_t)(((uint64_t)(uint32_t)c->rdx << 32) | (uint32_t)c->rax), d = (int32_t)(uint32_t)s;
    if (d == 0) RT_DIV_ZERO();
    if (d == -1 && n == INT64_MIN) RT_DIV_ERROR();
    int64_t q = n / d;
    if (q > 2147483647LL || q < -2147483648LL) RT_DIV_ERROR();
    c->rax = (uint32_t)q;
    c->rdx = (uint32_t)(n % d);
    return 0u;
}
static inline unsigned rt_div64u(CpuState *c, uint64_t d) {
    if (d == 0) RT_DIV_ZERO();
    if (c->rdx >= d) RT_DIV_ERROR();
    unsigned __int128 n = ((unsigned __int128)c->rdx << 64) | c->rax;
    c->rax = (uint64_t)(n / d);
    c->rdx = (uint64_t)(n % d);
    return 0u;
}
static inline unsigned rt_div64s(CpuState *c, uint64_t s) {
    int64_t d = (int64_t)s;
    if (d == 0) RT_DIV_ZERO();
    if (d == -1 && c->rdx == 0x8000000000000000ULL && c->rax == 0) RT_DIV_ERROR();
    __int128 n = (__int128)(((unsigned __int128)c->rdx << 64) | c->rax);
    __int128 q = n / d;
    if (q > (__int128)INT64_MAX || q < (__int128)INT64_MIN) RT_DIV_ERROR();
    c->rax = (uint64_t)(int64_t)q;
    c->rdx = (uint64_t)(int64_t)(n % d);
    return 0u;
}
"##;

/// Helpers only x64 modules get: CPUID and XGETBV for the x64 feature set, RFLAGS, the
/// double-precision x87 stack, FXSAVE/XSAVE and the divide helpers.
pub const X64_ONLY_HELPERS_H: &str = r##"
/* ---- CPUID and XGETBV: exactly the features the x64 lifter implements, so CPU dispatch in
   the guest (CRT memcpy, codecs, crypto) only picks paths that are translated. The family,
   model and stepping are an Alder Lake's, a real CPU with this feature set. ---- */
static inline void rt_cpuid(CpuState *c) {
    uint32_t leaf = (uint32_t)c->rax, sub = (uint32_t)c->rcx, a = 0, b = 0, cx = 0, d = 0;
    switch (leaf) {
    case 0: a = 0xD; b = 0x756e6547u; d = 0x49656e69u; cx = 0x6c65746eu; break; /* GenuineIntel */
    case 1:
        a = 0x00090672u; b = 0x00000800u; /* 64-byte CLFLUSH line */
        /* SSE3 PCLMULQDQ SSSE3 FMA SSE4.1 SSE4.2 MOVBE POPCNT AES XSAVE OSXSAVE AVX F16C */
        cx = 0x3ED81203u;
        /* FPU TSC CX8 CMOV CLFSH FXSR SSE SSE2 and system bits; MMX is not lifted, so it is off. */
        d = 0x070BFBFFu;
        break;
    case 7:
        if (sub == 0) b = 0x20080128u; /* BMI1 AVX2 BMI2 ADX SHA */
        break;
    case 0xD: /* XSAVE: x87, SSE and AVX in the standard layout, no XSAVEOPT/XSAVEC/XSAVES */
        if (sub == 0) { a = 7; b = 832; cx = 832; }
        else if (sub == 2) { a = 256; b = 576; }
        break;
    case 0x80000000u: a = 0x80000004u; break;
    case 0x80000001u: cx = 0x00000121u; d = 0x20100000u; break; /* LAHF ABM PREFETCHW, NX LM */
    case 0x80000002u: a = 0x65736f52u; b = 0x736f7474u; cx = 0x72742074u; d = 0x6c736e61u; break;
    case 0x80000003u: a = 0x64657461u; b = 0x36387820u; cx = 0x2034362du; d = 0x00555043u; break;
    default: break;
    }
    c->rax = a; c->rbx = b; c->rcx = cx; c->rdx = d;
}
/* XCR0: x87, SSE and AVX state are enabled. */
static inline void rt_xgetbv(CpuState *c) {
    uint32_t v = (uint32_t)c->rcx == 0 ? 7u : 0u;
    c->rax = v; c->rdx = 0;
}

/* RFLAGS for pushfq/popfq. IF (bit 9) and bit 1 read as set; AF, AC and ID round-trip. */
extern _Thread_local uint64_t rt_rflags_rest;
static inline uint64_t rt_rflags(const CpuState *c) {
    return 0x202u | rt_rflags_rest | c->cf | ((uint64_t)c->pf << 2) | ((uint64_t)c->zf << 6) | ((uint64_t)c->sf << 7) | ((uint64_t)c->df << 10) | ((uint64_t)c->of << 11);
}
static inline void rt_set_rflags(CpuState *c, uint64_t f) {
    c->cf = f & 1u; c->pf = (f >> 2) & 1u; c->zf = (f >> 6) & 1u; c->sf = (f >> 7) & 1u; c->df = (f >> 10) & 1u; c->of = (f >> 11) & 1u;
    rt_rflags_rest = f & 0x240010u;
}

/* ---- x87 (x64 guests). ST(i) are doubles (see X87_HELPERS_C): Windows runs the x87 at 53-bit
   precision. Arithmetic and integer stores round with the x87 control word, not MXCSR.
   shortcut: precision control and the tag word are not modelled (results are always
   double precision, every register reads as valid); model them if a guest depends on
   64-bit long double precision or on fxam reporting empty registers. ---- */
#define RT_ST(i) rt_x87[(rt_x87_top + (i)) & 7]
static inline void rt_x87_push(double v) { rt_x87_top = (rt_x87_top - 1) & 7; rt_x87[rt_x87_top] = v; }
static inline void rt_x87_pop(void) { rt_x87_top = (rt_x87_top + 1) & 7; }
static inline int rt_x87_fe(void) {
    switch ((rt_x87_fpcw >> 10) & 3u) { case 0: return FE_TONEAREST; case 1: return FE_DOWNWARD; case 2: return FE_UPWARD; default: return FE_TOWARDZERO; }
}
/* A NaN operand is the result, quieted; with two NaNs the larger significand wins. */
static inline double rt_x87_nan(double a, double b) {
    const uint64_t q = 0x0008000000000000ULL, s = 0x000FFFFFFFFFFFFFULL;
    uint64_t x = rt_d2u(a) | q, y = rt_d2u(b) | q;
    if (b == b) return rt_u2d(x);
    if (a == a) return rt_u2d(y);
    return rt_u2d((x & s) > (y & s) ? x : (x & s) < (y & s) ? y : (x & y));
}
/* op: 0 add, 1 sub, 2 mul, 3 div, under the x87 rounding mode. */
static inline double rt_x87_arith(double a, double b, int op) {
    if (a != a || b != b) return rt_x87_nan(a, b);
    int m = fegetround(), want = rt_x87_fe();
    if (m != want) fesetround(want);
    double r = op == 0 ? a + b : op == 1 ? a - b : op == 2 ? a * b : a / b;
    if (m != want) fesetround(m);
    if (r != r) r = RT_DNAND; /* invalid operation: the x87 indefinite */
    return r;
}
static inline double rt_x87_sqrt(double a) {
    int m = fegetround(), want = rt_x87_fe();
    if (m != want) fesetround(want);
    double r = a < 0 ? RT_DNAND : __builtin_sqrt(a);
    if (m != want) fesetround(m);
    return r;
}
static inline double rt_x87_rint(double v) {
    if (v != v) return v;
    return rt_rintd(v, (int)((rt_x87_fpcw >> 10) & 3u));
}
/* fist/fistp/fisttp: out of range and NaN store the integer indefinite. */
static inline uint64_t rt_x87_to_int(double v, int bits, int trunc) {
    double t = trunc ? __builtin_trunc(v) : rt_x87_rint(v);
    double lim = bits == 16 ? 32768.0 : bits == 32 ? 2147483648.0 : 9223372036854775808.0;
    if (t >= -lim && t < lim) return (uint64_t)(int64_t)t;
    return bits == 16 ? 0x8000u : bits == 32 ? 0x80000000u : 0x8000000000000000ULL;
}
static inline double rt_x87_from80(uint64_t a) {
    uint64_t m; uint16_t se;
    memcpy(&m, (const void *)(uintptr_t)a, 8); memcpy(&se, (const void *)(uintptr_t)(a + 8), 2);
    int neg = se >> 15, e = se & 0x7FFF;
    double r;
    if (e == 0x7FFF) {
        if ((m << 1) == 0) r = __builtin_inf();
        else r = rt_u2d(0x7FF8000000000000ULL | ((m >> 11) & 0x000FFFFFFFFFFFFFULL));
    } else if (m == 0) {
        r = 0.0;
    } else {
        r = __builtin_ldexp((double)m, e - 16383 - 63);
    }
    return neg ? -r : r;
}
static inline void rt_x87_to80(uint64_t a, double v) {
    uint64_t u = rt_d2u(v), m; uint16_t se = (uint16_t)((u >> 48) & 0x8000u);
    if (v != v) { m = 0xC000000000000000ULL | ((u & 0x000FFFFFFFFFFFFFULL) << 11); se |= 0x7FFF; }
    else if (__builtin_isinf(v)) { m = 0x8000000000000000ULL; se |= 0x7FFF; }
    else if (v == 0) { m = 0; }
    else {
        int k; double f = __builtin_frexp(__builtin_fabs(v), &k);
        m = (uint64_t)__builtin_ldexp(f, 64);
        se |= (uint16_t)(k - 1 + 16383);
    }
    memcpy((void *)(uintptr_t)a, &m, 8); memcpy((void *)(uintptr_t)(a + 8), &se, 2);
}
/* fcom/fucom/ficom/ftst: C3 C2 C0 = 000 greater, 001 less, 100 equal, 111 unordered. */
static inline void rt_x87_compare(double a, double b) {
    rt_x87_sw &= (uint16_t)~0x4700u;
    if (a != a || b != b) rt_x87_sw |= 0x4500u;
    else if (a < b) rt_x87_sw |= 0x0100u;
    else if (a == b) rt_x87_sw |= 0x4000u;
}
static inline void rt_x87_fxam(double v) {
    rt_x87_sw &= (uint16_t)~0x4700u;
    if (rt_d2u(v) >> 63) rt_x87_sw |= 0x0200u;
    if (v != v) rt_x87_sw |= 0x0100u;                        /* NaN: C0 */
    else if (__builtin_isinf(v)) rt_x87_sw |= 0x0500u;        /* infinity: C2 C0 */
    else if (v == 0) rt_x87_sw |= 0x4000u;                    /* zero: C3 */
    else if (__builtin_fpclassify(0, 0, 0, 1, 0, v)) rt_x87_sw |= 0x4400u; /* denormal: C3 C2 */
    else rt_x87_sw |= 0x0400u;                                /* normal: C2 */
}
/* fprem1: the IEEE remainder, done in one step (C2 = 0), with the low three bits of the
   quotient in C0, C3 and C1.
   shortcut: when the exponents differ by 64 or more the CPU reduces in several steps of an
   implementation-defined size, and its quotient bits are those of the last step; here they
   are the bits of the whole quotient. Model the steps if a guest reads them after such a loop. */
static inline void rt_x87_fprem1(void) {
    double a = RT_ST(0), b = RT_ST(1);
    rt_x87_sw &= (uint16_t)~0x4700u;
    if (a != a || b != b) { RT_ST(0) = a != a ? rt_qnand(a) : rt_qnand(b); return; }
    if (b == 0 || __builtin_isinf(a)) { RT_ST(0) = RT_DNAND; return; }
    int q;
    RT_ST(0) = __builtin_remquo(a, b, &q);
    unsigned u = (unsigned)(q < 0 ? -q : q);
    rt_x87_sw |= (uint16_t)(((u & 4u) ? 0x0100u : 0) | ((u & 2u) ? 0x4000u : 0) | ((u & 1u) ? 0x0200u : 0));
}
static inline double rt_x87_scale(double a, double b) {
    if (a != a || b != b) return a != a ? rt_qnand(a) : rt_qnand(b);
    double t = __builtin_trunc(b);
    int n = t > 100000.0 ? 100000 : t < -100000.0 ? -100000 : (int)t;
    return __builtin_ldexp(a, n);
}

/* fxsave/fxrstor and xsave/xrstor in the standard (non-compacted) layout: x87 and SSE in the
   512-byte legacy area, the XSAVE header at 512 and the upper ymm halves at 576.
   shortcut: x87 tags read as all valid and the last-instruction pointers as zero; track them
   if a guest inspects a saved image instead of only restoring it. */
static inline void rt_set_mxcsr(uint32_t m) {
    unsigned rc = (m >> 13) & 3u;
    rt_mxcsr = m;
    fesetround(rc == 0 ? FE_TONEAREST : rc == 1 ? FE_DOWNWARD : rc == 2 ? FE_UPWARD : FE_TOWARDZERO);
}
static inline void rt_save_x87(uint64_t a) {
    uint8_t *p = (uint8_t *)(uintptr_t)a;
    uint16_t fsw = (uint16_t)((rt_x87_sw & ~0x3800u) | ((rt_x87_top & 7u) << 11));
    memset(p, 0, 24); memset(p + 32, 0, 128);
    memcpy(p, &rt_x87_fpcw, 2); memcpy(p + 2, &fsw, 2); p[4] = 0xFF;
    for (int i = 0; i < 8; i++) rt_x87_to80(a + 32 + 16 * (uint64_t)i, RT_ST(i));
}
static inline void rt_load_x87(uint64_t a) {
    const uint8_t *p = (const uint8_t *)(uintptr_t)a;
    uint16_t fsw;
    memcpy(&rt_x87_fpcw, p, 2); memcpy(&fsw, p + 2, 2);
    rt_x87_sw = (uint16_t)(fsw & ~0x3800u); rt_x87_top = (fsw >> 11) & 7u;
    for (int i = 0; i < 8; i++) RT_ST(i) = rt_x87_from80(a + 32 + 16 * (uint64_t)i);
}
static inline void rt_save_mxcsr(uint64_t a) { uint32_t m[2] = {rt_mxcsr, 0xFFFFu}; memcpy((void *)(uintptr_t)(a + 24), m, 8); }
static inline void rt_fxsave(CpuState *c, uint64_t a) {
    rt_save_x87(a); rt_save_mxcsr(a);
    for (int i = 0; i < 16; i++) memcpy((void *)(uintptr_t)(a + 160 + 16 * (uint64_t)i), c->xmm[i], 16);
}
static inline void rt_fxrstor(CpuState *c, uint64_t a) {
    rt_load_x87(a); rt_set_mxcsr(rd32(a + 24));
    for (int i = 0; i < 16; i++) memcpy(c->xmm[i], (const void *)(uintptr_t)(a + 160 + 16 * (uint64_t)i), 16);
}
static inline void rt_xsave(CpuState *c, uint64_t a, uint64_t rfbm) {
    rfbm &= 7u;
    if (rfbm & 1) rt_save_x87(a);
    if (rfbm & 6) rt_save_mxcsr(a);
    if (rfbm & 2) for (int i = 0; i < 16; i++) memcpy((void *)(uintptr_t)(a + 160 + 16 * (uint64_t)i), c->xmm[i], 16);
    if (rfbm & 4) memcpy((void *)(uintptr_t)(a + 576), c->ymmh, 256);
    wr64(a + 512, (rd64(a + 512) & ~rfbm) | rfbm);
}
static inline void rt_xrstor(CpuState *c, uint64_t a, uint64_t rfbm) {
    uint64_t bv = rd64(a + 512);
    rfbm &= 7u;
    if (rfbm & 1) {
        if (bv & 1) rt_load_x87(a);
        else { rt_x87_fpcw = 0x037F; rt_x87_sw = 0; rt_x87_top = 0; for (int i = 0; i < 8; i++) rt_x87[i] = 0.0; }
    }
    if (rfbm & 6) rt_set_mxcsr(rd32(a + 24));
    if (rfbm & 2) {
        if (bv & 2) for (int i = 0; i < 16; i++) memcpy(c->xmm[i], (const void *)(uintptr_t)(a + 160 + 16 * (uint64_t)i), 16);
        else memset(c->xmm, 0, sizeof c->xmm);
    }
    if (rfbm & 4) {
        if (bv & 4) memcpy(c->ymmh, (const void *)(uintptr_t)(a + 576), 256);
        else memset(c->ymmh, 0, sizeof c->ymmh);
    }
}

"##;
