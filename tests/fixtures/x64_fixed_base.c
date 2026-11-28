/* An x64 or ARM64 exe linked with /fixed (no base relocations), built with clang for
   x86_64-pc-windows-msvc or aarch64-pc-windows-msvc. Old MinGW builds (Lua, Perl) and Go
   programs look like this. Its absolute addresses (pointer, function pointer and string tables
   in its data) are never relocated, so it runs at its preferred base, or, with MAY_MOVE (a base
   below 4 GB, which macOS reserves), wherever Rosettost moved it after patching them. ABS_REFS
   adds the forms of absolute address an instruction can hold: a disp32 memory operand, an
   imm64, and the 32-bit immediates of `push` and `mov r32`. Prints "ok <check>" or
   "FAIL <check>", where the image ended up, then "x64_fixed_base=ok". */
#include <stddef.h>
#include <stdint.h>

typedef unsigned long DWORD;
typedef void *HANDLE;
typedef int BOOL;

__declspec(dllimport) HANDLE GetStdHandle(DWORD which);
__declspec(dllimport) BOOL WriteFile(HANDLE h, const void *buf, DWORD n, DWORD *written, void *ov);
__declspec(dllimport) void ExitProcess(unsigned code);
__declspec(dllimport) HANDLE GetModuleHandleA(const char *name);

static DWORD g_fails;
static void put(const char *s) {
    DWORD n = 0, w;
    while (s[n]) n++;
    WriteFile(GetStdHandle((DWORD)-11), s, n, &w, 0);
}
static void check(const char *name, int ok) {
    put(ok ? "ok " : "FAIL ");
    put(name);
    put("\n");
    if (!ok) g_fails++;
}

/* Reached only through pointers in data. */
static __declspec(noinline) int op_add(int a, int b) { return a + b; }
static __declspec(noinline) int op_mul(int a, int b) { return a * b; }
static __declspec(noinline) int op_sub(int a, int b) { return a - b; }
static int (*const g_ops[])(int, int) = {op_add, op_mul, op_sub};

static int g_value = 1234;
static int *volatile g_value_ptr = &g_value;

static int g_a = 1, g_b = 2;
static int *const g_ptrs[] = {&g_a, &g_b};
static const char *const g_names[] = {"alpha", "beta", "gamma"};

#ifdef MISSED_POINTER
/* A pointer the translator can't patch: it sits unaligned in a packed struct. */
#pragma pack(push, 1)
static volatile struct { char tag; int *p; } g_packed = {1, &g_value};
#pragma pack(pop)
#endif

#ifdef ABS_REFS
int g_abs_target = 77;
static __declspec(noinline) int abs_disp32(void) {
    int v;
    __asm__ volatile("movl g_abs_target, %0" : "=r"(v));
    return v;
}
static __declspec(noinline) int *abs_imm64(void) {
    int *p;
    __asm__ volatile("movabsq $g_abs_target, %0" : "=r"(p));
    return p;
}
static __declspec(noinline) int *abs_push_imm32(void) {
    int *p;
    __asm__ volatile("pushq $g_abs_target\n\tpopq %0" : "=r"(p));
    return p;
}
static __declspec(noinline) int *abs_mov_imm32(void) {
    unsigned long long p;
    __asm__ volatile("movl $g_abs_target, %k0" : "=r"(p));
    return (int *)p;
}
/* Numbers that happen to fall in the image's range: a multiplier and a mask. */
static __declspec(noinline) unsigned imul_number(unsigned x) {
    unsigned r;
    __asm__ volatile("imull $0x402000, %1, %0" : "=r"(r) : "r"(x));
    return r;
}
static __declspec(noinline) unsigned and_mask(unsigned x) {
    __asm__ volatile("andl $0x402fff, %0" : "+r"(x));
    return x;
}
/* A 32-bit lea drops the bits above 31, here the 4 GB the index adds. */
static __declspec(noinline) unsigned long long lea32(unsigned long long idx) {
    unsigned long long r;
    __asm__ volatile("leal g_abs_target(,%1,8), %k0" : "=r"(r) : "r"(idx));
    return r;
}
/* A pointer table in .text whose first entry ends in 0xc3, so it also decodes as `ret`. */
__declspec(align(256)) unsigned char g_bytes[256];
int text_table_add(int a, int b) { return a + b; }
__asm__(".section .text,\"xr\"\n\t.p2align 3\n\t.globl g_text_table\ng_text_table:\n\t.quad g_bytes+0xc3\n\t.quad text_table_add\n\t.text\n");
extern void *const g_text_table[2];
#endif

void entry(void) {
    uintptr_t base = (uintptr_t)GetModuleHandleA(0);
#ifdef MAY_MOVE
    check("loaded_at_preferred_base_or_above_4gb", base == (uintptr_t)FIXED_BASE || base >= 0x100000000ull);
#else
    check("loaded_at_preferred_base", base == (uintptr_t)FIXED_BASE);
#endif
    volatile int i = 1;
    check("data_function_table", g_ops[0](6, 7) == 13 && g_ops[i](6, 7) == 42 && g_ops[2](6, 7) == -1);
    check("absolute_data_pointer", *g_value_ptr == 1234);
    check("data_pointer_table", g_ptrs[0] == &g_a && *g_ptrs[i] == 2);
    check("data_string_table", g_names[i][0] == 'b' && g_names[2][4] == 'a' && g_names[0][5] == 0);
#ifdef ABS_REFS
    check("code_disp32", abs_disp32() == 77);
    check("code_imm64", abs_imm64() == &g_abs_target && *abs_imm64() == 77);
    check("code_push_imm32", abs_push_imm32() == &g_abs_target);
    check("code_mov_imm32", abs_mov_imm32() == &g_abs_target);
    check("imul_immediate_is_a_number", imul_number(2) == 0x804000u);
    check("and_immediate_is_a_mask", and_mask(0xffffffffu) == 0x402fffu);
    if (base == (uintptr_t)FIXED_BASE)
        check("lea32_cuts_at_preferred_base", lea32(0x20000000ull) == (unsigned)(uintptr_t)&g_abs_target);
    g_bytes[0xc3] = 0x5a;
    check("text_pointer_table", (unsigned char *)g_text_table[0] == &g_bytes[0xc3]
          && *(volatile unsigned char *)g_text_table[0] == 0x5a
          && ((int (*)(int, int))g_text_table[1])(3, 4) == 7);
#endif
    put(base == (uintptr_t)FIXED_BASE ? "image at preferred base\n" : "image moved\n");
#ifdef MISSED_POINTER
    /* faults once the image has moved: Rosettost names the address */
    int *missed = g_packed.p;
    check("missed_pointer", *missed == 1234);
#endif
    put(g_fails ? "x64_fixed_base=fail\n" : "x64_fixed_base=ok\n");
    ExitProcess(g_fails ? 1 : 0);
}
