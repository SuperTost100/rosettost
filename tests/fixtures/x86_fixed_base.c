/* An x86 exe linked with /fixed (no base relocations) at a base other than 0x400000, built
   with clang for i686-pc-windows-msvc. It must run at its preferred base: its absolute
   addresses (a function pointer table in data, function addresses in code, a pointer to a
   global) are never relocated. It also allocates hundreds of MiB, which a real 32-bit app
   needs. Prints "ok <check>" or "FAIL <check>", then "x86_fixed_base=ok". */
#include <stddef.h>
#include <stdint.h>

#define WINAPI __stdcall
typedef unsigned long DWORD;
typedef void *HANDLE;
typedef int BOOL;

__declspec(dllimport) HANDLE WINAPI GetStdHandle(DWORD which);
__declspec(dllimport) BOOL WINAPI WriteFile(HANDLE h, const void *buf, DWORD n, DWORD *written, void *ov);
__declspec(dllimport) void WINAPI ExitProcess(unsigned code);
__declspec(dllimport) HANDLE WINAPI GetProcessHeap(void);
__declspec(dllimport) void *WINAPI HeapAlloc(HANDLE heap, DWORD flags, size_t n);
__declspec(dllimport) BOOL WINAPI HeapFree(HANDLE heap, DWORD flags, void *p);
__declspec(dllimport) void *WINAPI VirtualAlloc(void *addr, size_t n, DWORD type, DWORD protect);
__declspec(dllimport) HANDLE WINAPI GetModuleHandleA(const char *name);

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

/* Reached only through pointers: the lifter can't find them from relocations. */
static __declspec(noinline) int op_add(int a, int b) { return a + b; }
static __declspec(noinline) int op_mul(int a, int b) { return a * b; }
static __declspec(noinline) int op_sub(int a, int b) { return a - b; }
static int (*const g_ops[])(int, int) = {op_add, op_mul, op_sub};

static __declspec(noinline) int apply(int (*volatile fn)(int, int), int a, int b) { return fn(a, b); }
static __declspec(noinline) int twice(int v) { return 2 * v; }

static int g_value = 1234;
static int *volatile g_value_ptr = &g_value;

/* Function pointers at odd offsets in a packed table. */
static __declspec(noinline) int op_div(int a, int b) { return a / b; }
static __declspec(noinline) int op_mod(int a, int b) { return a % b; }
#pragma pack(push, 1)
struct packed_op {
    char tag;
    int (*fn)(int, int);
};
#pragma pack(pop)
static const struct packed_op g_packed_ops[] = {{'d', op_div}, {'m', op_mod}};

/* Only reached through `lea eax, [lea_target]`, which holds the address in a displacement. */
__attribute__((used, noinline)) int lea_target(int v) { return v + 100; }
static __declspec(noinline) int call_through_lea(int v) {
    int (*fn)(int);
    __asm__ volatile("leal _lea_target, %0" : "=r"(fn));
    return fn(v);
}

void entry(void) {
    check("loaded_at_preferred_base", (uintptr_t)GetModuleHandleA(0) == 0x01000000u);
    volatile int i = 1;
    check("data_function_table", g_ops[0](6, 7) == 13 && g_ops[i](6, 7) == 42 && g_ops[2](6, 7) == -1);
    int (*volatile code_ptr)(int) = twice;
    check("code_function_pointer", code_ptr(21) == 42 && apply(op_mul, 3, 5) == 15);
    check("packed_function_table", g_packed_ops[i - 1].fn(17, 5) == 3 && g_packed_ops[i].fn(17, 5) == 2);
    check("lea_function_address", call_through_lea(5) == 105);
    check("absolute_data_pointer", *g_value_ptr == 1234);

    /* 384 MiB from the heap: more than the old 64 MiB arena held. */
    HANDLE heap = GetProcessHeap();
    size_t big = 384u << 20;
    unsigned char *p = (unsigned char *)HeapAlloc(heap, 8 /* HEAP_ZERO_MEMORY */, big);
    int big_ok = p != 0 && (uintptr_t)p >= 0x10000u && (uintptr_t)p + big <= 0x80000000u;
    if (big_ok) {
        big_ok = p[0] == 0 && p[big - 1] == 0;
        p[0] = 1;
        p[big - 1] = 2;
        big_ok = big_ok && p[0] == 1 && p[big - 1] == 2;
    }
    check("heap_alloc_384_mib", big_ok);

    /* A 1 GiB reservation that only touches a few pages. */
    size_t huge = 1u << 30;
    unsigned char *v = (unsigned char *)VirtualAlloc(0, huge, 0x3000 /* MEM_COMMIT|MEM_RESERVE */, 4);
    int huge_ok = v != 0 && (uintptr_t)v + huge <= 0x80000000u && (!p || v >= p + big || v + huge <= p);
    if (huge_ok) {
        for (size_t off = 0; off < huge; off += 64u << 20) {
            huge_ok = huge_ok && v[off] == 0;
            v[off] = (unsigned char)(off >> 20);
        }
        huge_ok = huge_ok && v[64u << 20] == 64;
    }
    check("virtual_alloc_1_gib", huge_ok);
    check("heap_free", p && HeapFree(heap, 0, p));

    put(g_fails ? "x86_fixed_base=fail\n" : "x86_fixed_base=ok\n");
    ExitProcess(g_fails ? 1 : 0);
}
