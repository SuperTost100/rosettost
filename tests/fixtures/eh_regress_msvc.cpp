// C++ exception edge cases from the review of the x64 exception support, built like
// eh_cxx_msvc.cpp plus -fasync-exceptions (/EHa: catch(...) also catches structured
// exceptions) and msvcrt's setjmp (eh_msvcrt.def). Prints "ok <check>" or "FAIL <check>" per
// check and "eh_regress_cxx=ok" at the end.
typedef unsigned long DWORD;
typedef void *HANDLE;
extern "C" {
__declspec(dllimport) HANDLE GetStdHandle(DWORD n);
__declspec(dllimport) int WriteFile(HANDLE h, const void *buf, DWORD n, DWORD *written, void *ov);
__declspec(dllimport) void ExitProcess(unsigned code);
__declspec(dllimport) void RaiseException(DWORD code, DWORD flags, DWORD n, const unsigned long long *args);
__declspec(dllimport) int _setjmp(void *buf, void *frame);
__declspec(dllimport) void longjmp(void *buf, int value);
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

__declspec(noinline) static void do_throw() { throw 7; }

alignas(16) static unsigned char jb[0x100];
static volatile int rounds;

extern "C" void entry() {
    // A structured exception with three parameters: they are data, not a C++ ThrowInfo.
    const unsigned long long args[3] = {1, 2, 3};
    bool caught = false;
    try {
        RaiseException(0xE0000001, 0, 3, args);
    } catch (...) {
        caught = true;
    }
    check(caught, "catch(...) handles a structured exception and ends cleanly");

    // An exception caught in the function that called setjmp keeps that setjmp usable.
    if (_setjmp(jb, nullptr) == 0) {
        try {
            do_throw();
        } catch (int) {
            rounds++;
        }
        longjmp(jb, 1);
    }
    check(rounds == 1, "longjmp after a catch in the setjmp caller");

    put(failures ? "eh_regress_cxx=FAIL\n" : "eh_regress_cxx=ok\n");
    ExitProcess(failures);
}
