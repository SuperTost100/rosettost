/* Self-checking AArch64 semantics for the ARM64 lifter.
 *
 * Each check runs one or a few hand-written AArch64 instructions and compares the result with the
 * value the Arm Architecture Reference Manual defines, including the cases where ARM differs from
 * x86 (saturating float-to-int, default NaN, FCMP flags, FMIN/FMAX zeros and NaNs). Every line
 * prints "ok" or "BAD"; the test requires no "BAD" lines.
 *
 * Built as a Windows ARM64 PE for the lifter. Without _WIN32 it builds as a static aarch64 Linux
 * binary (raw syscalls), which is how the expected values were checked on an AArch64 model:
 *
 *   clang --target=aarch64-linux-gnu -O2 -ffreestanding -fno-builtin -fno-stack-protector \
 *     -nostdlib -static -fuse-ld=lld a64rev_semantics.c -o sem && qemu-aarch64 -cpu max ./sem
 *
 * which must print "all ok". */

typedef unsigned char u8;
typedef unsigned int u32;
typedef unsigned long long u64;
typedef long long i64;

#ifdef _WIN32
typedef void *HANDLE;
__declspec(dllimport) HANDLE __stdcall GetStdHandle(u32);
__declspec(dllimport) int __stdcall WriteFile(HANDLE, const void *, u32, u32 *, void *);
__declspec(dllimport) void __stdcall ExitProcess(u32);
__declspec(dllimport) HANDLE __stdcall CreateThread(void *, u64, u32(__stdcall *)(void *), void *, u32, u32 *);
__declspec(dllimport) u32 __stdcall WaitForSingleObject(HANDLE, u32);
static HANDLE g_out;
static void out_write(const char *s, u32 n) {
    u32 w;
    WriteFile(g_out, s, n, &w, 0);
}
#define PLATFORM_INIT() (g_out = GetStdHandle((u32)-11))
#define PLATFORM_EXIT(code) ExitProcess(code)
#else
static void out_write(const char *s, u32 n) {
    register u64 x0 __asm__("x0") = 1;
    register u64 x1 __asm__("x1") = (u64)s;
    register u64 x2 __asm__("x2") = n;
    register u64 x8 __asm__("x8") = 64; /* write */
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x8) : "memory");
}
static void platform_exit(int code) {
    register u64 x0 __asm__("x0") = (u64)code;
    register u64 x8 __asm__("x8") = 93; /* exit */
    __asm__ volatile("svc #0" : : "r"(x0), "r"(x8));
    for (;;) {
    }
}
#define PLATFORM_INIT() ((void)0)
#define PLATFORM_EXIT(code) platform_exit(code)
#endif

static void ws(const char *s) {
    u32 n = 0;
    while (s[n]) n++;
    out_write(s, n);
}
static void wx(u64 v) {
    char b[17];
    for (int i = 15; i >= 0; i--) {
        u32 d = v & 15;
        b[i] = (char)(d < 10 ? '0' + d : 'a' + d - 10);
        v >>= 4;
    }
    b[16] = 0;
    ws(b);
}
static int g_bad;
static void check(const char *name, u64 got, u64 want) {
    ws(name);
    ws(got == want ? " ok " : " BAD ");
    wx(got);
    if (got != want) {
        g_bad++;
        ws(" want ");
        wx(want);
    }
    ws("\n");
}

#ifdef _WIN32
#define RDATA_SECTION ".section .rdata,\"dr\"\n"
#else
#define RDATA_SECTION ".section .rodata\n"
#endif

/* Test functions: arguments in x0-x7 / d0-d7, result in x0. */
u64 t_fcvtzs_big(void), t_fcvtzs_nan(void), t_fcvtzs_neg_inf(void), t_fcvtzu_neg(void);
u64 t_fcvtzs_w_big(void), t_fcvtzu_w_big(void), t_fcvtns_tie(void), t_fcvtas_tie(void);
u64 t_fcvtms(void), t_fcvtps(void), t_fcvtzs_fixed(void), t_scvtf_fixed(void);
u64 t_fcmp_unordered(void), t_fcmp_less(void), t_fcmp_equal(void), t_fcmpe_zero(void);
u64 t_fccmp(void), t_fcsel(void);
u64 t_div_zero_nan(void), t_sqrt_neg(void), t_nan_snan_wins(void), t_nan_first_wins(void);
u64 t_fmax_zeros(void), t_fmin_zeros(void), t_fmax_nan(void), t_fmaxnm_qnan(void), t_fminnm_qnan(void);
u64 t_fmadd_inf_zero_qnan(void), t_fmadd_fused(void), t_fmsub(void), t_fnmul_nan_sign(void);
u64 t_frintn(void), t_frintn_neg_half(void), t_frinta(void), t_frintm(void), t_frintp(void), t_frintz(void);
u64 t_frintx_fpcr_up(void), t_fcvt_ds(void), t_fcvt_sd_round(void), t_fmov_imm(void), t_fabs_fneg_nan(void);
u64 t_umulh(void), t_smulh(void), t_adcs_carry(void), t_sbcs(void), t_ccmp_taken(void), t_ccmn_skipped(void);
u64 t_cls(void), t_clz32(void), t_rbit(void), t_rev16(void), t_rev32(void), t_rev(void), t_extr(void);
u64 t_mrs_nzcv(void);
u64 t_ldxr_stxr(u64 *), t_stxr_after_clrex(u64 *), t_ldaxr_w(u32 *), t_ldaxp_w(u64 *);
u64 t_cas_fail(u64 *), t_cas_ok(u64 *), t_ldadd(u64 *), t_swp(u32 *), t_ldsmax(u64 *), t_ldumin(u64 *), t_ldclr(u64 *);
u64 t_cnt_addv(void), t_umaxv(void), t_sminv(void), t_tbl(void), t_zip_uzp_trn(void), t_ext(void);
u64 t_sqadd_sat(void), t_uqsub_sat(void), t_ushl_neg(void), t_sshr_full(void), t_fcvtn_fcvtl(void);
u64 t_ld1_st1(u64 *), t_ld1r(u32 *), t_ld2(u8 *), t_ins_umov_smov(void), t_movi_mvni_orr_bic(void);
u64 t_shrn_xtn_sqxtn(void), t_saddlp(void), t_fmla_elem(void), t_mul_elem(void), t_addp_faddp(void);
u64 t_smull2(void), t_vector_fcvtzs(void), t_vector_fmax_nan(void), t_cmeq_bsl(void), t_frecps_absent(void);
u64 t_jt_ldrh(u64), t_jt_ldrsw(u64);
u64 t_fpsr_flags(void), t_fpcr_swap(u64), t_fpsr_set_ixc(void), t_thread_fp(void);

__asm__(
    ".text\n.p2align 2\n"
    /* --- float to integer: saturation, NaN -> 0, rounding modes --- */
    ".globl t_fcvtzs_big\nt_fcvtzs_big: ldr x9, =0x43f0000000000000\n fmov d0, x9\n fcvtzs x0, d0\n ret\n"
    ".globl t_fcvtzs_nan\nt_fcvtzs_nan: ldr x9, =0x7ff8000000000000\n fmov d0, x9\n fcvtzs x0, d0\n ret\n"
    ".globl t_fcvtzs_neg_inf\nt_fcvtzs_neg_inf: ldr x9, =0xfff0000000000000\n fmov d0, x9\n fcvtzs x0, d0\n ret\n"
    ".globl t_fcvtzu_neg\nt_fcvtzu_neg: fmov d0, #-3.0\n fcvtzu x0, d0\n ret\n"
    ".globl t_fcvtzs_w_big\nt_fcvtzs_w_big: mov x0, #-1\n fmov s0, #31.0\n fmul s0, s0, s0\n fmul s0, s0, s0\n fmul s0, s0, s0\n fcvtzs w0, s0\n ret\n"
    ".globl t_fcvtzu_w_big\nt_fcvtzu_w_big: ldr x9, =0x4200000000000000\n fmov d0, x9\n fcvtzu w0, d0\n ret\n"
    ".globl t_fcvtns_tie\nt_fcvtns_tie: fmov d0, #2.5\n fcvtns x0, d0\n fmov d1, #-3.5\n fcvtns x1, d1\n add x0, x0, x1, lsl #8\n ret\n"
    ".globl t_fcvtas_tie\nt_fcvtas_tie: fmov d0, #2.5\n fcvtas x0, d0\n fmov d1, #-3.5\n fcvtas x1, d1\n add x0, x0, x1, lsl #8\n ret\n"
    ".globl t_fcvtms\nt_fcvtms: fmov d0, #-1.25\n fcvtms x0, d0\n ret\n"
    ".globl t_fcvtps\nt_fcvtps: fmov s0, #1.25\n fcvtps w0, s0\n ret\n"
    ".globl t_fcvtzs_fixed\nt_fcvtzs_fixed: fmov d0, #-1.75\n fcvtzs x0, d0, #4\n ret\n"
    ".globl t_scvtf_fixed\nt_scvtf_fixed: mov x9, #-40\n scvtf d0, x9, #3\n fmov x0, d0\n ret\n"
    /* --- compares: FCMP flags, FCCMP, FCSEL --- */
    ".globl t_fcmp_unordered\nt_fcmp_unordered: ldr x9, =0x7ff8000000000000\n fmov d0, x9\n fmov d1, #1.0\n fcmp d0, d1\n mrs x0, nzcv\n lsr x0, x0, #28\n ret\n"
    ".globl t_fcmp_less\nt_fcmp_less: fmov d0, #-1.0\n fmov d1, #1.0\n fcmp d0, d1\n mrs x0, nzcv\n lsr x0, x0, #28\n ret\n"
    ".globl t_fcmp_equal\nt_fcmp_equal: fmov s0, #1.0\n fmov s1, #1.0\n fcmp s0, s1\n mrs x0, nzcv\n lsr x0, x0, #28\n ret\n"
    ".globl t_fcmpe_zero\nt_fcmpe_zero: fmov d0, #2.0\n fcmpe d0, #0.0\n mrs x0, nzcv\n lsr x0, x0, #28\n ret\n"
    ".globl t_fccmp\nt_fccmp: cmp x0, x0\n fmov d0, #1.0\n fmov d1, #2.0\n fccmp d0, d1, #0xf, ne\n mrs x0, nzcv\n lsr x0, x0, #28\n ret\n"
    ".globl t_fcsel\nt_fcsel: fmov d0, #1.0\n fmov d1, #2.0\n fcmp d0, d1\n fcsel d2, d0, d1, gt\n fmov x0, d2\n ret\n"
    /* --- default NaN and NaN propagation --- */
    ".globl t_div_zero_nan\nt_div_zero_nan: movi d0, #0\n fdiv d1, d0, d0\n fmov x0, d1\n ret\n"
    ".globl t_sqrt_neg\nt_sqrt_neg: fmov s0, #-4.0\n fsqrt s1, s0\n fmov w0, s1\n ret\n"
    ".globl t_nan_snan_wins\nt_nan_snan_wins: ldr x9, =0x7ff8000000000001\n ldr x10, =0x7ff0000000000002\n fmov d0, x9\n fmov d1, x10\n fadd d2, d0, d1\n fmov x0, d2\n ret\n"
    ".globl t_nan_first_wins\nt_nan_first_wins: ldr x9, =0x7ff8000000000001\n ldr x10, =0xfff8000000000002\n fmov d0, x9\n fmov d1, x10\n fmul d2, d1, d0\n fmov x0, d2\n ret\n"
    ".globl t_fmax_zeros\nt_fmax_zeros: movi d0, #0\n fneg d1, d0\n fmax d2, d1, d0\n fmov x0, d2\n ret\n"
    ".globl t_fmin_zeros\nt_fmin_zeros: movi d0, #0\n fneg d1, d0\n fmin d2, d0, d1\n fmov x0, d2\n ret\n"
    ".globl t_fmax_nan\nt_fmax_nan: ldr x9, =0x7ff8000000000005\n fmov d0, x9\n fmov d1, #1.0\n fmax d2, d1, d0\n fmov x0, d2\n ret\n"
    ".globl t_fmaxnm_qnan\nt_fmaxnm_qnan: ldr x9, =0x7ff8000000000005\n fmov d0, x9\n fmov d1, #-1.0\n fmaxnm d2, d0, d1\n fmov x0, d2\n ret\n"
    ".globl t_fminnm_qnan\nt_fminnm_qnan: ldr w9, =0x7fc00001\n fmov s0, w9\n fmov s1, #3.0\n fminnm s2, s1, s0\n fmov w0, s2\n ret\n"
    ".globl t_fmadd_inf_zero_qnan\nt_fmadd_inf_zero_qnan: ldr x9, =0x7ff8000000000007\n fmov d0, x9\n ldr x10, =0x7ff0000000000000\n fmov d1, x10\n movi d2, #0\n fmadd d3, d1, d2, d0\n fmov x0, d3\n ret\n"
    ".globl t_fmadd_fused\nt_fmadd_fused: ldr x9, =0x3ff0000000000001\n fmov d0, x9\n ldr x10, =0xbff0000000000002\n fmov d1, x10\n fmadd d2, d0, d0, d1\n fmov x0, d2\n ret\n"
    ".globl t_fmsub\nt_fmsub: fmov d0, #3.0\n fmov d1, #0.5\n fmov d2, #10.0\n fmsub d3, d0, d1, d2\n fmov x0, d3\n ret\n"
    ".globl t_fnmul_nan_sign\nt_fnmul_nan_sign: ldr x9, =0x7ff8000000000003\n fmov d0, x9\n fmov d1, #2.0\n fnmul d2, d0, d1\n fmov x0, d2\n ret\n"
    /* --- rounding to integral --- */
    ".globl t_frintn\nt_frintn: fmov d0, #2.5\n frintn d1, d0\n fcvtzs x0, d1\n fmov d2, #3.5\n frintn d3, d2\n fcvtzs x1, d3\n add x0, x0, x1, lsl #8\n ret\n"
    ".globl t_frintn_neg_half\nt_frintn_neg_half: fmov d0, #-0.5\n frintn d1, d0\n fmov x0, d1\n ret\n"
    ".globl t_frinta\nt_frinta: fmov s0, #-2.5\n frinta s1, s0\n fmov w0, s1\n ret\n"
    ".globl t_frintm\nt_frintm: fmov d0, #-1.5\n frintm d1, d0\n fmov x0, d1\n ret\n"
    ".globl t_frintp\nt_frintp: fmov d0, #1.125\n frintp d1, d0\n fmov x0, d1\n ret\n"
    ".globl t_frintz\nt_frintz: fmov d0, #-1.875\n frintz d1, d0\n fmov x0, d1\n ret\n"
    ".globl t_frintx_fpcr_up\nt_frintx_fpcr_up: mrs x9, fpcr\n orr x10, x9, #0x400000\n msr fpcr, x10\n fmov d0, #1.125\n frintx d1, d0\n fmov d2, #1.0\n fmov d3, #3.0\n fdiv d4, d2, d3\n msr fpcr, x9\n fmov x0, d1\n fmov x1, d4\n and x1, x1, #0xf\n add x0, x0, x1\n mrs x11, fpcr\n cmp x11, x9\n cset x2, eq\n add x0, x0, x2, lsl #4\n ret\n"
    ".globl t_fcvt_ds\nt_fcvt_ds: fmov s0, #0.125\n fcvt d1, s0\n fmov x0, d1\n ret\n"
    ".globl t_fcvt_sd_round\nt_fcvt_sd_round: ldr x9, =0x3ff0000010000000\n fmov d0, x9\n fcvt s1, d0\n fmov w0, s1\n ret\n"
    ".globl t_fmov_imm\nt_fmov_imm: fmov d0, #-0.1875\n fmov x0, d0\n ret\n"
    ".globl t_fabs_fneg_nan\nt_fabs_fneg_nan: ldr x9, =0xfff0000000000009\n fmov d0, x9\n fabs d1, d0\n fneg d2, d1\n fmov x0, d1\n fmov x1, d2\n eor x0, x0, x1, lsr #4\n ret\n"
    /* --- integer --- */
    ".globl t_umulh\nt_umulh: mov x9, #-1\n mov x10, #-2\n umulh x0, x9, x10\n ret\n"
    ".globl t_smulh\nt_smulh: mov x9, #-3\n ldr x10, =0x7fffffffffffffff\n smulh x0, x9, x10\n ret\n"
    ".globl t_adcs_carry\nt_adcs_carry: mov x9, #-1\n adds x10, x9, #1\n adcs x11, xzr, xzr\n cset x12, cs\n adc w13, w9, w9\n add x0, x11, x12, lsl #4\n add x0, x0, x13, lsl #8\n ret\n"
    ".globl t_sbcs\nt_sbcs: mov x12, #0\n cmp x12, #1\n mov x9, #5\n mov x10, #3\n sbcs x11, x9, x10\n mrs x12, nzcv\n add x0, x11, x12, lsr #20\n ret\n"
    ".globl t_ccmp_taken\nt_ccmp_taken: mov x9, #5\n cmp x9, #5\n ccmp x9, #7, #0, eq\n mrs x0, nzcv\n lsr x0, x0, #28\n ret\n"
    ".globl t_ccmn_skipped\nt_ccmn_skipped: mov x9, #5\n cmp x9, #4\n ccmn w9, #3, #0xb, eq\n mrs x0, nzcv\n lsr x0, x0, #28\n ret\n"
    ".globl t_cls\nt_cls: mov x9, #-8\n cls x0, x9\n mov w10, #1\n cls w1, w10\n add x0, x0, x1, lsl #8\n ret\n"
    ".globl t_clz32\nt_clz32: mov w9, #0\n clz w0, w9\n mov x10, #0x100\n clz x1, x10\n add x0, x0, x1, lsl #8\n ret\n"
    ".globl t_rbit\nt_rbit: mov x9, #0x1\n rbit x0, x9\n mov w10, #0x3\n rbit w1, w10\n eor x0, x0, x1\n ret\n"
    ".globl t_rev16\nt_rev16: mov x9, #0x1122\n movk x9, #0x3344, lsl #16\n movk x9, #0x5566, lsl #48\n rev16 x0, x9\n ret\n"
    ".globl t_rev32\nt_rev32: mov x9, #0x1122\n movk x9, #0x3344, lsl #16\n movk x9, #0x5566, lsl #48\n rev32 x0, x9\n ret\n"
    ".globl t_rev\nt_rev: mov x9, #0x1122\n movk x9, #0x3344, lsl #16\n rev w0, w9\n ret\n"
    ".globl t_extr\nt_extr: mov x9, #0xabcd\n mov x10, #0x1234\n extr x0, x9, x10, #8\n ror w1, w10, #4\n eor x0, x0, x1\n ret\n"
    ".globl t_mrs_nzcv\nt_mrs_nzcv: ldr x9, =0x60000000\n msr nzcv, x9\n cset x0, eq\n cset x1, cs\n cset x2, mi\n add x0, x0, x1, lsl #1\n add x0, x0, x2, lsl #2\n ret\n"
    /* --- exclusives and atomics --- */
    ".globl t_ldxr_stxr\nt_ldxr_stxr: ldxr x9, [x0]\n add x9, x9, #5\n stxr w10, x9, [x0]\n ldr x11, [x0]\n add x0, x11, x10, lsl #32\n ret\n"
    ".globl t_stxr_after_clrex\nt_stxr_after_clrex: ldaxr x9, [x0]\n clrex\n add x9, x9, #5\n stlxr w10, x9, [x0]\n ldr x11, [x0]\n add x0, x11, x10, lsl #32\n ret\n"
    ".globl t_ldaxr_w\nt_ldaxr_w: ldaxr w9, [x0]\n sub w9, w9, #1\n stlxr w10, w9, [x0]\n ldar w11, [x0]\n stlr w11, [x0, #0]\n add x0, x11, x10, lsl #32\n ret\n"
    ".globl t_ldaxp_w\nt_ldaxp_w: ldaxp w9, w10, [x0]\n add w9, w9, #1\n add w10, w10, #2\n stlxp w11, w9, w10, [x0]\n ldr x0, [x0]\n add x0, x0, x11\n ret\n"
    ".arch_extension lse\n"
    ".globl t_cas_fail\nt_cas_fail: mov x9, #1\n mov x10, #2\n casal x9, x10, [x0]\n ldr x11, [x0]\n add x0, x9, x11, lsl #16\n ret\n"
    ".globl t_cas_ok\nt_cas_ok: ldr x9, [x0]\n mov x10, #77\n cas x9, x10, [x0]\n ldr x11, [x0]\n add x0, x9, x11, lsl #16\n ret\n"
    ".globl t_ldadd\nt_ldadd: mov x9, #10\n ldaddal x9, x10, [x0]\n stadd x9, [x0]\n ldr x11, [x0]\n add x0, x10, x11, lsl #16\n ret\n"
    ".globl t_swp\nt_swp: mov w9, #0x55\n swpa w9, w10, [x0]\n ldr w11, [x0]\n add x0, x10, x11, lsl #16\n ret\n"
    ".globl t_ldsmax\nt_ldsmax: mov x9, #-5\n ldsmax x9, x10, [x0]\n ldr x11, [x0]\n eor x0, x10, x11, lsl #1\n ret\n"
    ".globl t_ldumin\nt_ldumin: mov x9, #3\n ldumin x9, x10, [x0]\n ldr x11, [x0]\n add x0, x10, x11, lsl #16\n ret\n"
    ".globl t_ldclr\nt_ldclr: mov x9, #0xf0\n ldclrl x9, x10, [x0]\n ldr x11, [x0]\n add x0, x10, x11, lsl #16\n ret\n"
    /* --- Advanced SIMD --- */
    ".globl t_cnt_addv\nt_cnt_addv: mov x9, #0xff\n movk x9, #0x0f0f, lsl #32\n fmov d0, x9\n cnt v0.8b, v0.8b\n addv b1, v0.8b\n umov w0, v1.b[0]\n ret\n"
    ".globl t_umaxv\nt_umaxv: movi v0.16b, #3\n mov w9, #200\n mov v0.b[13], w9\n umaxv b1, v0.16b\n fmov w0, s1\n ret\n"
    ".globl t_sminv\nt_sminv: movi v0.4s, #7\n mov w9, #-9\n mov v0.s[2], w9\n sminv s1, v0.4s\n fmov w0, s1\n ret\n"
    ".globl t_tbl\nt_tbl: movi v0.16b, #0\n ldr x9, =0x0706050403020100\n ldr x10, =0x0f0e0d0c0b0a0908\n mov v1.d[0], x9\n mov v1.d[1], x10\n mov x11, #0x0510\n movk x11, #0x200f, lsl #16\n fmov d2, x11\n tbl v3.8b, {v1.16b}, v2.8b\n fmov x0, d3\n ret\n"
    ".globl t_zip_uzp_trn\nt_zip_uzp_trn: mov x9, #0x0302\n movk x9, #0x0100, lsl #16\n mov x10, #0x0b0a\n movk x10, #0x0908, lsl #16\n fmov d0, x9\n fmov d1, x10\n zip1 v2.8b, v0.8b, v1.8b\n uzp2 v3.8b, v0.8b, v1.8b\n trn1 v4.4h, v0.4h, v1.4h\n fmov x0, d2\n fmov x1, d3\n fmov x2, d4\n eor x0, x0, x1, lsl #1\n eor x0, x0, x2, lsl #2\n ret\n"
    ".globl t_ext\nt_ext: ldr x9, =0x0706050403020100\n ldr x10, =0x1716151413121110\n fmov d0, x9\n fmov d1, x10\n ext v2.8b, v0.8b, v1.8b, #3\n fmov x0, d2\n ret\n"
    ".globl t_sqadd_sat\nt_sqadd_sat: movi v0.8h, #0x70, lsl #8\n sqadd v1.8h, v0.8h, v0.8h\n mvni v2.8h, #0x7f, lsl #8\n sqadd v3.8h, v2.8h, v2.8h\n umov w0, v1.h[3]\n umov w1, v3.h[5]\n add x0, x0, x1, lsl #16\n ret\n"
    ".globl t_uqsub_sat\nt_uqsub_sat: movi v0.16b, #5\n movi v1.16b, #9\n uqsub v2.16b, v0.16b, v1.16b\n uqsub v3.16b, v1.16b, v0.16b\n umov w0, v2.b[7]\n umov w1, v3.b[15]\n add x0, x0, x1, lsl #8\n ret\n"
    ".globl t_ushl_neg\nt_ushl_neg: movi v0.4s, #0x80, lsl #8\n mov w9, #-3\n dup v1.4s, w9\n ushl v2.4s, v0.4s, v1.4s\n movi v3.4s, #40\n ushl v4.4s, v0.4s, v3.4s\n umov w0, v2.s[1]\n umov w1, v4.s[2]\n add x0, x0, x1, lsl #32\n ret\n"
    ".globl t_sshr_full\nt_sshr_full: mov x9, #-100\n dup v0.2d, x9\n sshr v1.2d, v0.2d, #64\n ushr v2.2d, v0.2d, #64\n sshr d3, d0, #2\n mov x0, v1.d[1]\n mov x1, v2.d[0]\n fmov x2, d3\n eor x0, x0, x1\n eor x0, x0, x2, lsl #1\n ret\n"
    ".globl t_fcvtn_fcvtl\nt_fcvtn_fcvtl: fmov v0.2d, #1.5\n fmov v1.2d, #-2.0\n fcvtn v2.2s, v0.2d\n fcvtn2 v2.4s, v1.2d\n fcvtl2 v3.2d, v2.4s\n mov x0, v2.d[1]\n mov x1, v3.d[0]\n eor x0, x0, x1\n ret\n"
    ".globl t_ld1_st1\nt_ld1_st1: ld1 {v0.2d, v1.2d}, [x0], #32\n add v2.2d, v0.2d, v1.2d\n st1 {v2.2d}, [x0]\n ldr x9, [x0, #8]\n ldr x10, [x0]\n eor x0, x9, x10, lsl #1\n ret\n"
    ".globl t_ld1r\nt_ld1r: ld1r {v0.4s}, [x0]\n movi v1.4s, #1\n add v0.4s, v0.4s, v1.4s\n addv s2, v0.4s\n fmov w0, s2\n ret\n"
    ".globl t_ld2\nt_ld2: ld2 {v0.8b, v1.8b}, [x0]\n fmov x9, d0\n fmov x10, d1\n eor x0, x9, x10, lsl #4\n ret\n"
    ".globl t_ins_umov_smov\nt_ins_umov_smov: movi v0.2d, #0\n mov x9, #-2\n mov v0.h[6], w9\n smov x0, v0.h[6]\n umov w1, v0.h[6]\n mov v1.16b, v0.16b\n mov v1.s[0], v0.s[3]\n umov w2, v1.s[0]\n add x0, x0, x1\n add x0, x0, x2, lsl #20\n ret\n"
    ".globl t_movi_mvni_orr_bic\nt_movi_mvni_orr_bic: movi v0.2s, #0xab, lsl #16\n orr v0.2s, #0x12\n bic v0.4h, #0x1, lsl #8\n mvni v1.2s, #0x5, msl #8\n movi v2.2d, #0xff00ff00ff00ff00\n fmov x0, d0\n fmov x1, d1\n fmov x2, d2\n eor x0, x0, x1\n eor x0, x0, x2\n ret\n"
    ".globl t_shrn_xtn_sqxtn\nt_shrn_xtn_sqxtn: ldr x9, =0x12345\n dup v0.4s, w9\n shrn v1.4h, v0.4s, #4\n xtn v2.4h, v0.4s\n sqxtn v3.4h, v0.4s\n umov w0, v1.h[0]\n umov w1, v2.h[1]\n umov w2, v3.h[2]\n add x0, x0, x1, lsl #16\n add x0, x0, x2, lsl #32\n ret\n"
    ".globl t_saddlp\nt_saddlp: mvni v0.8h, #0\n saddlp v1.4s, v0.8h\n uaddlp v2.4s, v0.8h\n umov w0, v1.s[0]\n umov w1, v2.s[3]\n add x0, x0, x1, lsl #32\n ret\n"
    ".globl t_fmla_elem\nt_fmla_elem: fmov v0.4s, #2.0\n fmov v1.4s, #0.5\n ldr w9, =0x40400000\n mov v1.s[2], w9\n fmov v2.4s, #1.0\n fmla v2.4s, v0.4s, v1.s[2]\n fmul s3, s0, v1.s[2]\n mov w0, v2.s[1]\n fmov w1, s3\n add x0, x0, x1, lsl #32\n ret\n"
    ".globl t_mul_elem\nt_mul_elem: movi v0.8h, #7\n mov w9, #300\n mov v1.h[5], w9\n mul v2.8h, v0.8h, v1.h[5]\n mla v2.8h, v0.8h, v0.h[0]\n umov w0, v2.h[4]\n ret\n"
    ".globl t_addp_faddp\nt_addp_faddp: mov x9, #3\n mov x10, #-1\n mov v0.d[0], x9\n mov v0.d[1], x10\n addp d1, v0.2d\n fmov v2.2s, #1.5\n faddp s3, v2.2s\n fmov x0, d1\n fmov w1, s3\n add x0, x0, x1, lsl #8\n ret\n"
    ".globl t_smull2\nt_smull2: mvni v0.4s, #0\n mov w9, #-3\n mov v0.s[3], w9\n movi v1.4s, #5\n smull2 v2.2d, v0.4s, v1.4s\n umull2 v3.2d, v0.4s, v1.4s\n mov x0, v2.d[1]\n mov x1, v3.d[1]\n eor x0, x0, x1\n ret\n"
    ".globl t_vector_fcvtzs\nt_vector_fcvtzs: ldr w9, =0x7fc00000\n dup v0.4s, w9\n fmov s1, #-2.75\n mov v0.s[1], v1.s[0]\n ldr w10, =0x4f800000\n mov v0.s[2], w10\n fcvtzs v2.4s, v0.4s\n fcvtzu v3.4s, v0.4s\n mov x0, v2.d[0]\n mov x1, v2.d[1]\n mov x2, v3.d[1]\n eor x0, x0, x1\n eor x0, x0, x2, ror #8\n ret\n"
    ".globl t_vector_fmax_nan\nt_vector_fmax_nan: ldr x9, =0x7ff8000000000004\n dup v0.2d, x9\n fmov d1, #1.0\n mov v0.d[1], v1.d[0]\n fmov v2.2d, #2.0\n fmax v3.2d, v0.2d, v2.2d\n fmaxnm v4.2d, v0.2d, v2.2d\n mov x0, v3.d[0]\n mov x1, v4.d[0]\n mov x2, v3.d[1]\n eor x0, x0, x1, lsl #1\n eor x0, x0, x2, lsl #2\n ret\n"
    ".globl t_cmeq_bsl\nt_cmeq_bsl: movi v0.16b, #4\n mov w9, #9\n mov v0.b[2], w9\n movi v1.16b, #4\n cmeq v2.16b, v0.16b, v1.16b\n movi v3.16b, #0xaa\n movi v4.16b, #0x55\n bsl v2.16b, v3.16b, v4.16b\n mov x0, v2.d[0]\n ret\n"
    /* FRECPS is not lifted: this function is never called, it only checks the trap path builds. */
    ".globl t_frecps_absent\nt_frecps_absent: frecps v0.4s, v1.4s, v2.4s\n ret\n"
    /* --- jump tables: 16-bit entries scaled by 4 from an ADR anchor --- */
    ".globl t_jt_ldrh\nt_jt_ldrh: cmp w0, #3\n b.hi 9f\n adrp x9, jt_h\n add x9, x9, :lo12:jt_h\n adr x10, 1f\n ldrh w11, [x9, w0, uxtw #1]\n add x10, x10, x11, lsl #2\n br x10\n"
    "1: mov x0, #10\n ret\n2: mov x0, #11\n ret\n3: mov x0, #12\n ret\n4: mov x0, #13\n ret\n9: mov x0, #99\n ret\n"
    RDATA_SECTION ".p2align 1\njt_h: .hword (1b-1b)/4, (2b-1b)/4, (3b-1b)/4, (4b-1b)/4\n.text\n"
    /* --- jump tables: signed 32-bit entries, sxtw-extended add from an ADR anchor --- */
    ".globl t_jt_ldrsw\nt_jt_ldrsw: mov w8, w0\n cmp w0, #2\n b.hs 9f\n adr x9, jt_w\n adr x10, 2f\n ldrsw x11, [x9, x8, lsl #2]\n add x10, x10, w11, sxtw #2\n br x10\n"
    "1: mov x0, #20\n ret\n2: mov x0, #21\n ret\n9: mov x0, #98\n ret\n"
    ".p2align 2\njt_w: .word (1b-2b)/4, (2b-2b)/4\n"
    /* --- FPSR cumulative flags: DZC, IXC, OFC|IXC, UFC|IXC, IOC, then MSR/MRS round trips --- */
    ".text\n.globl t_fpsr_flags\nt_fpsr_flags: msr fpsr, xzr\n fmov d0, #1.0\n movi d1, #0\n fdiv d2, d0, d1\n mrs x0, fpsr\n"
    " msr fpsr, xzr\n fmov d3, #3.0\n fdiv d4, d0, d3\n mrs x1, fpsr\n"
    " msr fpsr, xzr\n mov x9, #0x7fe0000000000000\n fmov d5, x9\n fmul d6, d5, d5\n mrs x2, fpsr\n"
    " msr fpsr, xzr\n mov x9, #0x0010000000000000\n fmov d5, x9\n fmul d6, d5, d5\n mrs x3, fpsr\n"
    " msr fpsr, xzr\n mov x9, #0x7ff0000000000000\n fmov d5, x9\n fmul d6, d5, d1\n mrs x4, fpsr\n"
    " mov x9, #0x9\n msr fpsr, x9\n mrs x5, fpsr\n msr fpsr, xzr\n mrs x6, fpsr\n"
    " orr x0, x0, x1, lsl #8\n orr x0, x0, x2, lsl #16\n orr x0, x0, x3, lsl #24\n orr x0, x0, x4, lsl #32\n"
    " orr x0, x0, x5, lsl #40\n orr x0, x0, x6, lsl #48\n ret\n"
    /* --- a new thread starts with FPCR = FPSR = 0, whatever its creator had set --- */
    ".globl t_fpcr_swap\nt_fpcr_swap: mrs x1, fpcr\n msr fpcr, x0\n mov x0, x1\n ret\n"
    ".globl t_fpsr_set_ixc\nt_fpsr_set_ixc: fmov d0, #1.0\n fmov d1, #3.0\n fdiv d2, d0, d1\n mrs x0, fpsr\n ret\n"
    ".globl t_thread_fp\nt_thread_fp: mrs x1, fpcr\n mrs x2, fpsr\n fmov d0, #1.25\n frinti d1, d0\n fcvtzs x0, d1\n"
    " orr x0, x0, x1\n orr x0, x0, x2, lsl #32\n ret\n");

#ifdef _WIN32
static volatile u64 g_thread_fp;
static u32 __stdcall thread_fp_main(void *arg) {
    (void)arg;
    g_thread_fp = t_thread_fp();
    return 0;
}
/* FRINTI 1.25 in a thread created while the creator rounds upward (FPCR.RMode = 01). Windows
 * starts every thread with FPCR = 0, so the new thread rounds to nearest. Not run under qemu,
 * which has no CreateThread. */
static u64 thread_fp_check(void) {
    u64 saved = t_fpcr_swap(0x400000);
    t_fpsr_set_ixc();
    HANDLE h = CreateThread(0, 0, thread_fp_main, 0, 0, 0);
    WaitForSingleObject(h, 0xFFFFFFFFu);
    t_fpcr_swap(saved);
    return g_thread_fp;
}
#endif

void entry(void);
#ifndef _WIN32
__asm__(".globl _start\n_start: bl entry\n");
#endif

void entry(void) {
    PLATFORM_INIT();
    ws("a64rev semantics\n");
    check("fcvtzs_big", t_fcvtzs_big(), 0x7fffffffffffffffULL);
    check("fcvtzs_nan", t_fcvtzs_nan(), 0);
    check("fcvtzs_neg_inf", t_fcvtzs_neg_inf(), 0x8000000000000000ULL);
    check("fcvtzu_neg", t_fcvtzu_neg(), 0);
    check("fcvtzs_w_big", t_fcvtzs_w_big(), 0x7fffffff);
    check("fcvtzu_w_big", t_fcvtzu_w_big(), 0xffffffff);
    check("fcvtns_tie", t_fcvtns_tie(), 2 + (u64)(-4LL * 256));
    check("fcvtas_tie", t_fcvtas_tie(), 3 + (u64)(-4LL * 256));
    check("fcvtms", t_fcvtms(), (u64)-2LL);
    check("fcvtps", t_fcvtps(), 2);
    check("fcvtzs_fixed", t_fcvtzs_fixed(), (u64)-28LL);
    check("scvtf_fixed", t_scvtf_fixed(), 0xc014000000000000ULL);
    check("fcmp_unordered", t_fcmp_unordered(), 0x3);
    check("fcmp_less", t_fcmp_less(), 0x8);
    check("fcmp_equal", t_fcmp_equal(), 0x6);
    check("fcmpe_zero", t_fcmpe_zero(), 0x2);
    check("fccmp", t_fccmp(), 0xf);
    check("fcsel", t_fcsel(), 0x4000000000000000ULL);
    check("div_zero_nan", t_div_zero_nan(), 0x7ff8000000000000ULL);
    check("sqrt_neg", t_sqrt_neg(), 0x7fc00000);
    check("nan_snan_wins", t_nan_snan_wins(), 0x7ff8000000000002ULL);
    check("nan_first_wins", t_nan_first_wins(), 0xfff8000000000002ULL);
    check("fmax_zeros", t_fmax_zeros(), 0);
    check("fmin_zeros", t_fmin_zeros(), 0x8000000000000000ULL);
    check("fmax_nan", t_fmax_nan(), 0x7ff8000000000005ULL);
    check("fmaxnm_qnan", t_fmaxnm_qnan(), 0xbff0000000000000ULL);
    check("fminnm_qnan", t_fminnm_qnan(), 0x40400000);
    check("fmadd_inf_zero_qnan", t_fmadd_inf_zero_qnan(), 0x7ff8000000000000ULL);
    check("fmadd_fused", t_fmadd_fused(), 0x3970000000000000ULL);
    check("fmsub", t_fmsub(), 0x4021000000000000ULL);
    check("fnmul_nan_sign", t_fnmul_nan_sign(), 0xfff8000000000003ULL);
    check("frintn", t_frintn(), 2 + (4 << 8));
    check("frintn_neg_half", t_frintn_neg_half(), 0x8000000000000000ULL);
    check("frinta", t_frinta(), 0xc0400000);
    check("frintm", t_frintm(), 0xc000000000000000ULL);
    check("frintp", t_frintp(), 0x4000000000000000ULL);
    check("frintz", t_frintz(), 0xbff0000000000000ULL);
    check("frintx_fpcr_up", t_frintx_fpcr_up(), 0x4000000000000000ULL + 0x6 + 0x10);
    check("fcvt_ds", t_fcvt_ds(), 0x3fc0000000000000ULL);
    check("fcvt_sd_round", t_fcvt_sd_round(), 0x3f800000);
    check("fmov_imm", t_fmov_imm(), 0xbfc8000000000000ULL);
    check("fabs_fneg_nan", t_fabs_fneg_nan(), 0x7ff0000000000009ULL ^ (0xfff0000000000009ULL >> 4));
    check("umulh", t_umulh(), 0xfffffffffffffffdULL);
    check("smulh", t_smulh(), (u64)-2LL);
    /* adds sets C; adcs 0 + 0 + C = 1 clears it; adc w: 0xffffffff * 2 + 0 */
    check("adcs_carry", t_adcs_carry(), 1 + (0xfffffffeULL << 8));
    check("sbcs", t_sbcs(), 1 + (0x2ULL << 8));
    check("ccmp_taken", t_ccmp_taken(), 0x8);
    check("ccmn_skipped", t_ccmn_skipped(), 0xb);
    check("cls", t_cls(), 60 + (30 << 8));
    check("clz32", t_clz32(), 32 + (55 << 8));
    check("rbit", t_rbit(), 0x8000000000000000ULL ^ 0xc0000000ULL);
    check("rev16", t_rev16(), 0x6655000044332211ULL);
    check("rev32", t_rev32(), 0x0000665522114433ULL);
    check("rev", t_rev(), 0x22114433);
    check("extr", t_extr(), 0xcd00000000000012ULL ^ 0x40000123ULL);
    check("mrs_nzcv", t_mrs_nzcv(), 0x3);

    u64 cell = 100;
    check("ldxr_stxr", t_ldxr_stxr(&cell), 105);
    check("stxr_after_clrex", t_stxr_after_clrex(&cell), 105 + (1ULL << 32));
    u32 wcell = 50;
    check("ldaxr_w", t_ldaxr_w(&wcell), 49);
    u64 pair = 0x0000000200000001ULL;
    check("ldaxp_w", t_ldaxp_w(&pair), 0x0000000400000002ULL);
    u64 c1 = 9;
    check("cas_fail", t_cas_fail(&c1), 9 + (9 << 16));
    check("cas_ok", t_cas_ok(&c1), 9 + (77 << 16));
    u64 c2 = 4;
    check("ldadd", t_ldadd(&c2), 4 + (24 << 16));
    u32 c3 = 0x1234;
    check("swp", t_swp(&c3), 0x1234 + (0x55ULL << 16));
    u64 c4 = (u64)-9LL;
    check("ldsmax", t_ldsmax(&c4), (u64)-9LL ^ ((u64)-5LL << 1));
    u64 c5 = 8;
    check("ldumin", t_ldumin(&c5), 8 + (3 << 16));
    u64 c6 = 0xff;
    check("ldclr", t_ldclr(&c6), 0xff + (0xfULL << 16));

    check("cnt_addv", t_cnt_addv(), 16);
    check("umaxv", t_umaxv(), 200);
    check("sminv", t_sminv(), 0xfffffff7);
    /* indices 0x10 and 0x20 are out of range (zero), 0x05 and 0x0f pick table bytes */
    check("tbl", t_tbl(), 0x00000000000f0500ULL);
    /* zip1.8b = 02 0a 03 0b 00 08 01 09, uzp2.8b = 03 01 00 00 0b 09 00 00, trn1.4h = 0302 0b0a 0 0 */
    check("zip_uzp_trn", t_zip_uzp_trn(),
          0x090108000b030a02ULL ^ (0x0000090b00000103ULL << 1) ^ (0x000000000b0a0302ULL << 2));
    check("ext", t_ext(), 0x1211100706050403ULL);
    check("sqadd_sat", t_sqadd_sat(), 0x7fff + (0x8000ULL << 16));
    check("uqsub_sat", t_uqsub_sat(), 0 + (4 << 8));
    check("ushl_neg", t_ushl_neg(), 0x1000 + (0ULL << 32));
    check("sshr_full", t_sshr_full(), (u64)-1LL ^ 0 ^ ((u64)-25LL << 1));
    check("fcvtn_fcvtl", t_fcvtn_fcvtl(), 0xc0000000c0000000ULL ^ 0xc000000000000000ULL);
    u64 buf[6] = {1, 2, 30, 40, 0, 0};
    check("ld1_st1", t_ld1_st1(buf), 42 ^ (31 << 1));
    u32 one = 41;
    check("ld1r", t_ld1r(&one), 168);
    u8 inter[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    check("ld2", t_ld2(inter), 0x0e0c0a0806040200ULL ^ (0x0f0d0b0907050301ULL << 4));
    check("ins_umov_smov", t_ins_umov_smov(), (u64)-2LL + 0xfffe + (0xfffeULL << 20));
    /* bic #0x100 leaves 0x00ab alone; mvni #5, msl #8 is ~0x000005ff */
    check("movi_mvni_orr_bic", t_movi_mvni_orr_bic(),
          0x00ab001200ab0012ULL ^ 0xfffffa00fffffa00ULL ^ 0xff00ff00ff00ff00ULL);
    check("shrn_xtn_sqxtn", t_shrn_xtn_sqxtn(), 0x1234 + (0x2345ULL << 16) + (0x7fffULL << 32));
    check("saddlp", t_saddlp(), 0xfffffffe + (0x1fffeULL << 32));
    check("fmla_elem", t_fmla_elem(), 0x40e00000 + (0x40c00000ULL << 32));
    check("mul_elem", t_mul_elem(), 7 * 300 + 49);
    check("addp_faddp", t_addp_faddp(), 2 + (0x40400000ULL << 8));
    check("smull2", t_smull2(), (u64)-15LL ^ (0xfffffffdULL * 5));
    check("vector_fcvtzs", t_vector_fcvtzs(), 0xfffffffe00000000ULL ^ 0x000000007fffffffULL ^ ((0x00000000ffffffffULL >> 8) | (0x00000000ffffffffULL << 56)));
    check("vector_fmax_nan", t_vector_fmax_nan(), 0x7ff8000000000004ULL ^ (0x4000000000000000ULL << 1) ^ (0x4000000000000000ULL << 2));
    check("cmeq_bsl", t_cmeq_bsl(), 0xaaaaaaaaaa55aaaaULL);
    check("jt_ldrh", t_jt_ldrh(0) + t_jt_ldrh(2) * 100 + t_jt_ldrh(3) * 10000 + t_jt_ldrh(4) * 1000000, 10 + 1200 + 130000 + 99000000);
    check("jt_ldrsw", t_jt_ldrsw(0) + t_jt_ldrsw(1) * 100 + t_jt_ldrsw(7) * 10000, 20 + 2100 + 980000);
    check("fpsr_flags", t_fpsr_flags(), 0x0000090118141002ULL);
#ifdef _WIN32
    check("thread_fp_env", thread_fp_check(), 1);
#endif
    (void)t_frecps_absent;
    ws(g_bad ? "FAILED\n" : "all ok\n");
    PLATFORM_EXIT(g_bad ? 1 : 0);
}
