/* Hand-written AArch64 for the ARM64 lifter: structure loads and stores of one lane (LD2-LD4,
 * ST2-ST4, LDnR, with post-index), DC ZVA, the system registers user code reads (DCZID_EL0,
 * CurrentEL, ID_AA64ISAR0_EL1, DIT), CASP and LDXP/STXP of two X registers, and the code shapes
 * that made the lifter decode data as code or miss switch targets:
 *
 *   - an MSVC-style switch whose table of signed byte offsets sits in .text after the function,
 *     addressed by one ADR that is both the table and the anchor;
 *   - a switch whose table base is loaded into a callee-saved register before a loop, so it is
 *     not in the straight-line code that ends in BR;
 *   - data placed right after a call to a function that never returns;
 *   - data in .text whose address is taken with ADR;
 *   - a table of backward offsets subtracted from its own address (MSVC's memcmp);
 *   - setjmp and longjmp written in the program itself, as MinGW links them.
 *
 * Every line prints "ok" or "BAD"; the test requires no "BAD" lines, and `rosettost inspect`
 * must find no instruction it cannot translate (the data is not code). */

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;

typedef void *HANDLE;
__declspec(dllimport) HANDLE __stdcall GetStdHandle(u32);
__declspec(dllimport) int __stdcall WriteFile(HANDLE, const void *, u32, u32 *, void *);
__declspec(dllimport) void __stdcall ExitProcess(u32);

static HANDLE g_out;
static void ws(const char *s) {
    u32 n = 0, w;
    while (s[n]) n++;
    WriteFile(g_out, s, n, &w, 0);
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

u64 t_ld4_lane_post(const u8 *), t_st2_lane_post(u8 *), t_ld3_lane(const u32 *), t_st4_d(u64 *);
u64 t_ld4r_post(const u16 *), t_ld2r_clears_upper(const u16 *), t_ld3r_s(const u32 *);
u64 t_dczva(u8 *), t_current_el(void), t_id_isar0(void), t_dit(void);
u64 t_casp_x(u64 *), t_casp_w(u32 *), t_ldaxp_stlxp(u64 *), t_stxp_after_clrex(u64 *);
u64 t_switch_sbyte(u64), t_switch_hoisted(const u8 *), t_noreturn_guard(u64), t_adr_data(void);
u64 t_sj_test(u64 *), t_switch_sub(u64), t_sj_mingw(u64 *, u64), t_call_cb(void), t_stale_base(void);

__asm__(
    ".text\n.p2align 2\n"
    /* --- one lane of 2-4 registers, with post-index --- */
    ".globl t_ld4_lane_post\nt_ld4_lane_post:\n"
    " movi v0.16b, #0x11\n movi v1.16b, #0x22\n movi v2.16b, #0x33\n movi v3.16b, #0x44\n"
    " mov x1, x0\n ld4 {v0.b, v1.b, v2.b, v3.b}[3], [x1], #4\n sub x2, x1, x0\n"
    " umov w3, v0.b[3]\n umov w4, v1.b[3]\n umov w5, v2.b[3]\n umov w6, v3.b[3]\n umov w7, v0.b[2]\n"
    " orr x0, x2, x3, lsl #8\n orr x0, x0, x4, lsl #16\n orr x0, x0, x5, lsl #24\n"
    " orr x0, x0, x6, lsl #32\n orr x0, x0, x7, lsl #40\n ret\n"
    ".globl t_st2_lane_post\nt_st2_lane_post:\n"
    " mov x1, x0\n mov w2, #0x1234\n ins v0.h[5], w2\n mov w2, #0x5678\n ins v1.h[5], w2\n"
    " mov x9, #32\n st2 {v0.h, v1.h}[5], [x1], x9\n ldr w3, [x0]\n sub x2, x1, x0\n"
    " orr x0, x3, x2, lsl #32\n ret\n"
    ".globl t_ld3_lane\nt_ld3_lane:\n"
    " movi v4.16b, #0\n movi v5.16b, #0\n movi v6.16b, #0\n ld3 {v4.s, v5.s, v6.s}[1], [x0]\n"
    " umov w1, v4.s[1]\n umov w2, v5.s[1]\n umov w3, v6.s[1]\n umov w4, v4.s[0]\n"
    " mov x5, #3\n mul x2, x2, x5\n mov x5, #5\n mul x3, x3, x5\n mov x5, #7\n mul x4, x4, x5\n"
    " add x0, x1, x2\n add x0, x0, x3\n add x0, x0, x4\n ret\n"
    ".globl t_st4_d\nt_st4_d:\n"
    " mov x1, #1\n mov v0.d[1], x1\n mov x1, #2\n mov v1.d[1], x1\n mov x1, #3\n mov v2.d[1], x1\n"
    " mov x1, #4\n mov v3.d[1], x1\n st4 {v0.d, v1.d, v2.d, v3.d}[1], [x0]\n mov x0, #0\n ret\n"
    ".globl t_ld4r_post\nt_ld4r_post:\n"
    " mov x1, x0\n ld4r {v0.8h, v1.8h, v2.8h, v3.8h}, [x1], #8\n sub x2, x1, x0\n"
    " umov w3, v0.h[7]\n umov w4, v3.h[0]\n umov w5, v2.h[4]\n"
    " orr x0, x2, x3, lsl #8\n orr x0, x0, x4, lsl #24\n orr x0, x0, x5, lsl #40\n ret\n"
    ".globl t_ld2r_clears_upper\nt_ld2r_clears_upper:\n"
    " movi v0.16b, #0xff\n movi v1.16b, #0xff\n ld2r {v0.4h, v1.4h}, [x0]\n"
    " mov x1, v0.d[1]\n mov x2, v1.d[1]\n mov x3, v1.d[0]\n orr x0, x1, x2\n eor x0, x0, x3\n ret\n"
    ".globl t_ld3r_s\nt_ld3r_s:\n"
    " ld3r {v0.2s, v1.2s, v2.2s}, [x0]\n mov x1, v0.d[0]\n mov x2, v1.d[0]\n mov x3, v2.d[0]\n"
    " eor x0, x1, x2, ror #8\n eor x0, x0, x3, ror #16\n ret\n"
    /* --- DC ZVA zeroes the 64-byte block holding the address; DCZID_EL0 says 64 bytes --- */
    ".globl t_dczva\nt_dczva:\n mrs x9, dczid_el0\n add x1, x0, #70\n dc zva, x1\n mov x0, x9\n ret\n"
    /* --- system registers --- */
    ".globl t_current_el\nt_current_el:\n mov x0, #-1\n mrs x0, CurrentEL\n ret\n"
    ".globl t_id_isar0\nt_id_isar0:\n mrs x0, ID_AA64ISAR0_EL1\n ret\n"
    ".globl t_dit\nt_dit:\n"
    " msr dit, #1\n mrs x0, dit\n msr dit, #0\n mrs x1, dit\n"
    " mov x2, #0x1000000\n msr dit, x2\n mrs x3, dit\n msr dit, xzr\n"
    " orr x0, x0, x1, lsl #1\n orr x0, x0, x3, lsr #20\n ret\n"
    /* --- CASP, and LDXP/STXP of two X registers --- */
    ".globl t_casp_x\nt_casp_x:\n"
    " mov x2, #1\n mov x3, #2\n mov x4, #10\n mov x5, #20\n caspal x2, x3, x4, x5, [x0]\n"
    " mov x6, #7\n mov x7, #8\n mov x8, #30\n mov x9, #40\n caspal x6, x7, x8, x9, [x0]\n"
    " add x0, x2, x3, lsl #4\n add x0, x0, x6, lsl #8\n add x0, x0, x7, lsl #12\n ret\n"
    ".globl t_casp_w\nt_casp_w:\n"
    " mov w2, #5\n mov w3, #6\n mov w4, #7\n mov w5, #8\n casp w2, w3, w4, w5, [x0]\n"
    " mov w6, #1\n mov w7, #1\n mov w8, #0\n mov w9, #0\n caspa w6, w7, w8, w9, [x0]\n"
    " orr x0, x2, x3, lsl #8\n orr x0, x0, x6, lsl #16\n orr x0, x0, x7, lsl #24\n ret\n"
    ".globl t_ldaxp_stlxp\nt_ldaxp_stlxp:\n"
    "1: ldaxp x2, x3, [x0]\n add x2, x2, #1\n add x3, x3, #2\n stlxp w4, x2, x3, [x0]\n cbnz w4, 1b\n"
    " ldp x2, x3, [x0]\n add x0, x2, x3, lsl #16\n ret\n"
    ".globl t_stxp_after_clrex\nt_stxp_after_clrex:\n"
    " ldxp x2, x3, [x0]\n clrex\n stxp w4, x2, x3, [x0]\n mov x0, x4\n ret\n"

    /* --- MSVC-style switch: signed byte offsets in .text, relative to the table itself --- */
    ".globl t_switch_sbyte\nt_switch_sbyte:\n"
    " cmp w0, #3\n b.hi 9f\n adr x10, 8f\n ldrsb x9, [x10, w0, uxtw]\n add x9, x10, x9, lsl #2\n br x9\n"
    "1: mov x0, #10\n ret\n2: mov x0, #20\n ret\n3: mov x0, #30\n ret\n4: mov x0, #40\n ret\n"
    "9: mov x0, #99\n ret\n"
    "8: .byte (1b - 8b) / 4, (2b - 8b) / 4, (3b - 8b) / 4, (4b - 8b) / 4\n"
    " .word 0x80070057, 0x00000000\n"
    ".p2align 2\n"
    /* --- backward offsets subtracted from the table address, as in MSVC's memcmp --- */
    ".globl t_switch_sub\nt_switch_sub:\n"
    " cmp x0, #3\n b.gt 9f\n adr x3, 8f\n ldrb w8, [x3, x0]\n sub x3, x3, x8, lsl #2\n br x3\n"
    "9: mov x0, #99\n ret\n"
    "1: mov x0, #10\n ret\n2: mov x0, #20\n ret\n3: mov x0, #30\n ret\n4: mov x0, #40\n ret\n"
    "8: .byte (8b - 1b) / 4, (8b - 2b) / 4, (8b - 3b) / 4, (8b - 4b) / 4\n"
    ".p2align 2\n"
    /* --- switch with its table base hoisted out of the loop into x19 --- */
    ".globl t_switch_hoisted\nt_switch_hoisted:\n"
    " stp x19, x20, [sp, #-32]!\n stp x21, x30, [sp, #16]\n"
    " adrp x19, t_hoisted_tbl\n add x19, x19, :lo12:t_hoisted_tbl\n mov x20, x0\n mov x21, #0\n"
    " b 1f\n"
    "0: add x21, x21, #4000\n"
    "1: ldrb w9, [x20], #1\n cmp w9, #0xff\n b.eq 9f\n cmp w9, #4\n b.hi 1b\n"
    " adr x10, 2f\n ldrb w11, [x19, x9]\n add x10, x10, x11, lsl #2\n br x10\n"
    "2: add x21, x21, #1\n b 1b\n3: add x21, x21, #10\n b 1b\n4: add x21, x21, #100\n b 1b\n"
    "5: add x21, x21, #1000\n b 1b\n6: b 0b\n"
    "9: mov x0, x21\n ldp x21, x30, [sp, #16]\n ldp x19, x20, [sp], #32\n ret\n"
    /* Its table, written here so 2b-6b still name the labels above. */
    ".section .rdata,\"dr\"\n"
    "t_hoisted_tbl: .byte (2b - 2b) / 4, (3b - 2b) / 4, (4b - 2b) / 4, (5b - 2b) / 4, (6b - 2b) / 4\n"
    ".text\n"
    /* --- data after a call that never returns --- */
    ".globl t_noreturn_guard\nt_noreturn_guard:\n"
    " cbz x0, 1f\n lsl x0, x0, #1\n ret\n"
    "1: stp x29, x30, [sp, #-16]!\n bl t_die\n"
    " .word 0xffffffe4, 0xfcfaf8f6, 0x00000000, 0x8007000e\n"
    "t_die: brk #0xf003\n"
    /* --- data in .text whose address is taken --- */
    ".globl t_adr_data\nt_adr_data:\n adr x1, t_blob\n ldr w0, [x1, #4]\n ret\n"
    "t_blob: .word 0x8007000e, 0x80070057, 0x00012012, 0xcccccccc\n"
    /* --- setjmp/longjmp written in the program, as MinGW's __mingw_setjmp/__mingw_longjmp --- */
    "t_mg_setjmp:\n"
    " stp x19, x20, [x0, #0x10]\n stp x21, x22, [x0, #0x20]\n stp x23, x24, [x0, #0x30]\n"
    " stp x25, x26, [x0, #0x40]\n stp x27, x28, [x0, #0x50]\n stp x29, x30, [x0, #0x60]\n"
    " mov x2, sp\n str x2, [x0, #0x70]\n stp d8, d9, [x0, #0x80]\n mov x0, #0\n ret\n"
    "t_mg_longjmp:\n"
    " ldp x19, x20, [x0, #0x10]\n ldp x21, x22, [x0, #0x20]\n ldp x23, x24, [x0, #0x30]\n"
    " ldp x25, x26, [x0, #0x40]\n ldp x27, x28, [x0, #0x50]\n ldp x29, x30, [x0, #0x60]\n"
    " ldr x2, [x0, #0x70]\n mov sp, x2\n ldp d8, d9, [x0, #0x80]\n mov x0, x1\n ret\n"
    /* x20 is 5 at setjmp and 99 when longjmp runs two calls deeper: it must come back as 5. */
    ".globl t_sj_test\nt_sj_test:\n"
    " stp x29, x30, [sp, #-32]!\n stp x19, x20, [sp, #16]\n mov x19, x0\n mov x20, #5\n"
    " bl t_mg_setjmp\n cbnz x0, 1f\n mov x20, #99\n mov x0, x19\n bl t_sj_deep\n mov x0, #-1\n b 2f\n"
    "1: add x0, x0, x20\n"
    "2: ldp x19, x20, [sp, #16]\n ldp x29, x30, [sp], #32\n ret\n"
    "t_sj_deep:\n stp x29, x30, [sp, #-16]!\n bl t_sj_deeper\n ldp x29, x30, [sp], #16\n ret\n"
    "t_sj_deeper:\n stp x29, x30, [sp, #-16]!\n mov x1, #42\n bl t_mg_longjmp\n"
    " ldp x29, x30, [sp], #16\n ret\n"
    /* The same with MinGW's real epilogue, which turns a value of 0 into 1, and the value
     * passed in x1: t_sj_mingw(buf, value). */
    "t_mg_longjmp_real:\n"
    " ldp x19, x20, [x0, #0x10]\n ldp x21, x22, [x0, #0x20]\n ldp x23, x24, [x0, #0x30]\n"
    " ldp x25, x26, [x0, #0x40]\n ldp x27, x28, [x0, #0x50]\n ldp x29, x30, [x0, #0x60]\n"
    " ldr x2, [x0, #0x70]\n mov sp, x2\n ldp d8, d9, [x0, #0x80]\n"
    " cmp w1, #0\n csinc w0, w1, wzr, ne\n ret\n"
    ".globl t_sj_mingw\nt_sj_mingw:\n"
    " stp x29, x30, [sp, #-32]!\n stp x19, x20, [sp, #16]\n mov x19, x0\n mov x20, #5\n"
    " mov x3, x1\n bl t_mg_setjmp\n cbnz x0, 1f\n mov x20, #99\n mov x0, x19\n mov x1, x3\n"
    " bl t_sj_deep_real\n mov x0, #-1\n b 2f\n"
    "1: add x0, x0, x20\n"
    "2: ldp x19, x20, [sp, #16]\n ldp x29, x30, [sp], #32\n ret\n"
    "t_sj_deep_real:\n stp x29, x30, [sp, #-16]!\n bl t_mg_longjmp_real\n"
    " ldp x29, x30, [sp], #16\n ret\n"
    /* --- a callback whose address is taken, with a path into a helper that never returns
     * and data after that call --- */
    ".globl t_call_cb\nt_call_cb:\n"
    " stp x29, x30, [sp, #-16]!\n adr x8, t_cb\n mov x0, #1\n blr x8\n ldp x29, x30, [sp], #16\n ret\n"
    "t_cb:\n cbz x0, 1f\n mov x0, #7\n ret\n"
    "1: stp x29, x30, [sp, #-16]!\n bl t_die2\n .word 0x80070057, 0, 0xcccccccc\n"
    "t_die2: brk #0xf003\n"
    /* --- a stale table base: x14 holds a code address until the call replaces it, and the
     * direct branch to that code must still be decoded --- */
    ".globl t_stale_base\nt_stale_base:\n"
    " stp x29, x30, [sp, #-16]!\n mov x0, #0\n mov x1, #1\n adr x14, 7f\n b 1f\n"
    "1: bl t_load_base\n cbnz x1, 7f\n cmp w0, #0\n b.hi 6f\n"
    " adr x10, 5f\n ldrb w11, [x14, x0]\n add x10, x10, x11, lsl #2\n br x10\n"
    "5: mov x0, #11\n b 8f\n6: mov x0, #12\n b 8f\n7: mov x0, #13\n"
    "8: ldp x29, x30, [sp], #16\n ret\n"
    "t_load_base:\n adrp x14, t_real_tbl\n add x14, x14, :lo12:t_real_tbl\n ret\n"
    ".section .rdata,\"dr\"\nt_real_tbl: .byte 0\n.text\n");

static u8 g_zva[256] __attribute__((aligned(64)));
static u64 g_pair[2] __attribute__((aligned(16)));
static u32 g_wpair[2] __attribute__((aligned(8)));

void entry(void) {
    g_out = GetStdHandle((u32)-11);
    ws("a64isa system\n");

    static const u8 b4[4] = {0xa1, 0xa2, 0xa3, 0xa4};
    check("ld4_lane_post", t_ld4_lane_post(b4), 4 | 0xa1ULL << 8 | 0xa2ULL << 16 | 0xa3ULL << 24 | 0xa4ULL << 32 | 0x11ULL << 40);
    u8 st2[8] = {0};
    check("st2_lane_post", t_st2_lane_post(st2), 0x56781234ULL | 32ULL << 32);
    static const u32 l3[3] = {100, 200, 300};
    check("ld3_lane", t_ld3_lane(l3), 100 + 3 * 200 + 5 * 300);
    u64 d4[4] = {0, 0, 0, 0};
    t_st4_d(d4);
    check("st4_d", d4[0] | d4[1] << 8 | d4[2] << 16 | d4[3] << 24, 0x04030201);
    static const u16 r4[4] = {0x0102, 0x0304, 0x0506, 0x0708};
    check("ld4r_post", t_ld4r_post(r4), 8 | 0x0102ULL << 8 | 0x0708ULL << 24 | 0x0506ULL << 40);
    check("ld2r_clears_upper", t_ld2r_clears_upper(r4), 0x0304030403040304ULL);
    static const u32 r3[3] = {0x11111111, 0x22222222, 0x44444444};
    check("ld3r_s", t_ld3r_s(r3), 0x7777777777777777ULL);

    for (int i = 0; i < 256; i++) ((volatile u8 *)g_zva)[i] = 0xaa;
    u64 dczid = t_dczva(g_zva);
    u32 zero = 0, kept = 0;
    for (int i = 0; i < 256; i++) {
        if (i >= 64 && i < 128) zero += g_zva[i] == 0;
        else kept += g_zva[i] == 0xaa;
    }
    check("dczid_el0", dczid, 4);
    check("dc_zva", zero | (u64)kept << 16, 64 | 192ULL << 16);
    check("current_el", t_current_el(), 0);
    check("id_aa64isar0", t_id_isar0(), 0x0000000100212120ULL);
    check("dit", t_dit(), 0x1000000 | 0x10);

    g_pair[0] = 1;
    g_pair[1] = 2;
    check("casp_x", t_casp_x(g_pair), 1 + (2 << 4) + (10 << 8) + (20 << 12));
    check("casp_x_memory", g_pair[0] | g_pair[1] << 8, 10 | 20 << 8);
    g_wpair[0] = 5;
    g_wpair[1] = 6;
    check("casp_w", t_casp_w(g_wpair), 5 | 6 << 8 | 7 << 16 | 8 << 24);
    check("casp_w_memory", g_wpair[0] | (u64)g_wpair[1] << 8, 7 | 8 << 8);
    g_pair[0] = 100;
    g_pair[1] = 200;
    check("ldaxp_stlxp", t_ldaxp_stlxp(g_pair), 101 + (202ULL << 16));
    check("stxp_after_clrex", t_stxp_after_clrex(g_pair), 1);

    check("switch_sbyte", t_switch_sbyte(0) + t_switch_sbyte(1) * 100 + t_switch_sbyte(3) * 10000 + t_switch_sbyte(7) * 1000000,
          10 + 2000 + 400000 + 99000000);
    static const u8 picks[] = {0, 3, 3, 1, 9, 2, 4, 0xff};
    check("switch_hoisted", t_switch_hoisted(picks), 1 + 2000 + 10 + 100 + 4000);
    check("switch_sub", t_switch_sub(0) + t_switch_sub(2) * 100 + t_switch_sub(3) * 10000 + t_switch_sub(9) * 1000000,
          10 + 3000 + 400000 + 99000000);
    check("adr_data", t_adr_data(), 0x80070057);
    static u64 jb[24] __attribute__((aligned(16)));
    check("guest_setjmp_longjmp", t_sj_test(jb), 42 + 5);
    check("guest_setjmp_again", t_sj_test(jb), 42 + 5);
    check("mingw_longjmp_value", t_sj_mingw(jb, 42), 42 + 5);
    check("mingw_longjmp_zero_is_one", t_sj_mingw(jb, 0), 1 + 5);
    check("weak_callback_with_noreturn_path", t_call_cb(), 7);
    check("stale_table_base", t_stale_base(), 13);
    check("adr_data", t_adr_data(), 0x80070057);

    ws(g_bad ? "FAILED\n" : "all ok\n");
    ExitProcess(g_bad ? 1 : 0);
}
