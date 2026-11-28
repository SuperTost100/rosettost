/* An x64 or ARM64 exe linked with /fixed (no base relocations), built with clang for
   x86_64-pc-windows-msvc or aarch64-pc-windows-msvc. Old MinGW builds (Lua, Perl) and Go
   programs look like this. It must
   load at its preferred base, because its absolute addresses (a function pointer table and a
   pointer to a global in its data) are never relocated. Prints "ok <check>" or "FAIL <check>",
   then "x64_fixed_base=ok". */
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

void entry(void) {
    check("loaded_at_preferred_base", (uintptr_t)GetModuleHandleA(0) == (uintptr_t)FIXED_BASE);
    volatile int i = 1;
    check("data_function_table", g_ops[0](6, 7) == 13 && g_ops[i](6, 7) == 42 && g_ops[2](6, 7) == -1);
    check("absolute_data_pointer", *g_value_ptr == 1234);
    put(g_fails ? "x64_fixed_base=fail\n" : "x64_fixed_base=ok\n");
    ExitProcess(g_fails ? 1 : 0);
}
