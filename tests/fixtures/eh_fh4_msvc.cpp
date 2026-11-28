// __CxxFrameHandler4 (FuncInfo4 tables) in an MSVC-ABI /MD program. clang emits only
// FuncInfo, so the FH4 functions are written by hand: eh_fh4_x64.s (x64) and eh_fh4_arm64.s
// (ARM64). This file throws for them with _CxxThrowException and catches what leaves them with
// clang's own __CxxFrameHandler3. Prints "ok <check>" or "FAIL <check>" and "eh_fh4=ok".
typedef unsigned long DWORD;
typedef void *HANDLE;
extern "C" {
__declspec(dllimport) HANDLE GetStdHandle(DWORD n);
__declspec(dllimport) int WriteFile(HANDLE h, const void *buf, DWORD n, DWORD *written, void *ov);
__declspec(dllimport) void ExitProcess(unsigned code);
}
extern "C" const void *const type_info_vftable[2] __asm__("??_7type_info@@6B@") = {nullptr, nullptr};

static void put(const char *s) {
    DWORD n = 0, w;
    while (s[n]) n++;
    WriteFile(GetStdHandle((DWORD)-11), s, n, &w, nullptr);
}
static int failures;
static void check(bool ok, const char *what) {
    put(ok ? "ok " : "FAIL ");
    put(what);
    put("\n");
    if (!ok) failures++;
}
static char trail[16];
static int trail_len;
static bool trail_is(const char *s) {
    int i = 0;
    for (; s[i]; i++) if (trail[i] != s[i]) return false;
    return trail[i] == 0;
}

struct Other { int v; };

extern "C" {
int fh4_try(int mode);
void fh4_dtor_only(int mode);
// Called by the FH4 functions: the destructor their tables name, and the thrower.
void noisy_dtor(char *tag) {
    if (trail_len < 15) trail[trail_len++] = *tag;
    trail[trail_len] = 0;
}
__declspec(noinline) void fh4_thrower(int mode) {
    if (mode == 1) throw 42;
    if (mode == 2) throw Other{7};
}
}

extern "C" void entry() {
    trail_len = 0;
    int r = fh4_try(0);
    check(r == 0 && trail_is("D"), "FH4 frame without an exception");
    trail_len = 0;
    r = fh4_try(1);
    check(r == 42 && trail_is("D"), "catch (int) through a continuation index, then the function goes on");
    trail_len = 0;
    r = fh4_try(2);
    check(r == 2 && trail_is("D"), "catch (...) through a continuation address");
    trail_len = 0;
    bool caught = false;
    try {
        fh4_dtor_only(1);
    } catch (int e) {
        caught = e == 42;
    }
    check(caught && trail_is("FE"), "FH4 unwind runs DtorWithPtrToObj, then DtorWithObj");
    trail_len = 0;
    caught = false;
    try {
        fh4_dtor_only(0);
        caught = true;
    } catch (...) {
    }
    check(caught && trail_is("FE"), "FH4 frame destroys its objects itself on a normal return");
    put(failures ? "eh_fh4=FAIL\n" : "eh_fh4=ok\n");
    ExitProcess(failures);
}
