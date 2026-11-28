/* longjmp out of a __try in an x86 MSVC-ABI program (clang for i686-pc-windows-msvc, msvcrt's
   _setjmp3 and longjmp): Windows' longjmp unwinds the SEH chain back to the setjmp frame, so the
   __finally block it leaves runs and fs:[0] points at a live registration afterwards. Prints
   "ok <check>" or "FAIL <check>" and "eh_longjmp=ok". */
typedef unsigned long DWORD;
typedef unsigned long ULONG_PTR;
typedef void *HANDLE;
#define IMP __declspec(dllimport) __stdcall
IMP HANDLE GetStdHandle(DWORD n);
IMP int WriteFile(HANDLE h, const void *buf, DWORD n, DWORD *written, void *ov);
IMP void ExitProcess(unsigned code);
IMP void RaiseException(DWORD code, DWORD flags, DWORD n, const ULONG_PTR *args);
#define EXCEPTION_EXECUTE_HANDLER 1

static void put(const char *s) {
    DWORD n = 0, w;
    while (s[n]) n++;
    WriteFile(GetStdHandle((DWORD)-11), s, n, &w, 0);
}
static int failures;
static void check(int ok, const char *what) {
    put(ok ? "ok " : "FAIL ");
    put(what);
    put("\n");
    if (!ok) failures++;
}

typedef int jmp_buf[16];
__declspec(dllimport) __attribute__((returns_twice)) int __cdecl _setjmp3(jmp_buf, int);
__declspec(dllimport) __attribute__((noreturn)) void __cdecl longjmp(jmp_buf, int);
static jmp_buf jb;
static volatile int finally_ran;

/* Called through pointers, so clang keeps the try level set around the calls. */
__declspec(noinline) void jump_out(void) { longjmp(jb, 1); }
static void (*volatile jump_fn)(void) = jump_out;
__declspec(noinline) void with_finally(void) {
    __try {
        jump_fn();
    } __finally {
        finally_ran = 1;
    }
}
static void (*volatile finally_fn)(void) = with_finally;
/* Overwrites the stack the abandoned registration lived on. */
static volatile int burn_sink;
__declspec(noinline) void burn(int n) {
    volatile char b[512];
    for (int i = 0; i < 512; i++) b[i] = (char)i;
    burn_sink += b[n];
}
__declspec(noinline) void set_and_jump(void) {
    if (_setjmp3(jb, 0) == 0) finally_fn();
}

void entry(void) {
    int caught = 0;
    set_and_jump();
    burn(3);
    __try {
        RaiseException(0xE0000001, 0, 0, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        caught = 1;
    }
    check(finally_ran, "longjmp ran the __finally block it left");
    check(caught, "an __except after the longjmp catches");
    put(failures ? "eh_longjmp=FAIL\n" : "eh_longjmp=ok\n");
    ExitProcess(failures);
}
