// C++ catch blocks that end in unusual ways, built like eh_cxx_msvc.cpp (MSVC ABI, /MD,
// vcruntime imports) for x64, ARM64 and x86. Prints "ok <check>" or "FAIL <check>" and
// "eh_catch_cases=ok".
//
// - A catch block abandoned from a nested catch: the object it caught must be destroyed and
//   the current exception cleared, so a later `throw;` works.
// - A catch nested in a catch of a recursive function: it must run in the frame of its own
//   recursion level (on ARM64 the runtime finds a catch funclet's parent frame itself).
// - Catch blocks three deep in one function: catching in the innermost must not end the two
//   that enclose it.
// - A destructor run by the unwind of a throw sees one uncaught exception.
typedef unsigned long DWORD;
typedef void *HANDLE;
#ifdef _M_IX86
#define WINAPI __stdcall
#else
#define WINAPI
#endif
extern "C" {
__declspec(dllimport) HANDLE WINAPI GetStdHandle(DWORD n);
__declspec(dllimport) int WINAPI WriteFile(HANDLE h, const void *buf, DWORD n, DWORD *written, void *ov);
__declspec(dllimport) void WINAPI ExitProcess(unsigned code);
__declspec(dllimport) void **__current_exception(void);
__declspec(dllimport) int __cdecl __uncaught_exceptions(void);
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

static int live;
struct Obj {
    int v;
    explicit Obj(int x) : v(x) { live++; }
    Obj(const Obj &o) : v(o.v) { live++; }
    ~Obj() { live--; }
};

__declspec(noinline) void abandon_from_nested_catch() {
    try {
        throw Obj(1);
    } catch (Obj &) {
        try {
            throw 2;
        } catch (int) {
            throw 3L;
        }
    }
}

static int seen = -1;
__declspec(noinline) void recurse(int level) {
    volatile int mine = level * 10 + 7;
    try {
        throw level;
    } catch (int) {
        if (level == 0) {
            try {
                recurse(1);
            } catch (long e) {
                seen = mine + (int)e * 100;
            }
        } else {
            throw 5L;
        }
    }
}

// Returns how many caught objects are alive inside the innermost catch block and after it.
__declspec(noinline) int three_deep_catches() {
    int inside = -1, after = -1;
    try {
        throw Obj(1);
    } catch (Obj &a) {
        try {
            throw Obj(2);
        } catch (Obj &b) {
            try {
                throw 3;
            } catch (int) {
                inside = live;
            }
            after = live * 10 + (a.v == 1 && b.v == 2);
        }
    }
    return inside * 100 + after;
}

static int uncaught_in_unwind = -1;
struct Probe {
    ~Probe() { uncaught_in_unwind = __uncaught_exceptions(); }
};
__declspec(noinline) void throw_past_probe() {
    Probe p;
    throw 9;
}

extern "C" void entry() {
    long got = 0;
    try {
        abandon_from_nested_catch();
    } catch (long v) {
        got = v;
    }
    check(got == 3, "an exception from a nested catch reaches the caller");
    check(live == 0, "the object of the catch block it abandoned is destroyed");
    check(*__current_exception() == nullptr, "no current exception after the catch blocks");
    int r = 0;
    try {
        throw Obj(5);
    } catch (Obj &) {
        try {
            throw;
        } catch (Obj &o) {
            r = o.v;
        }
    }
    check(r == 5 && live == 0, "a later rethrow gets its own object");

    check(three_deep_catches() == 221 && live == 0,
          "a catch inside two running catch blocks of one function leaves both running");

    try {
        throw_past_probe();
    } catch (int) {
    }
    check(uncaught_in_unwind == 1 && __uncaught_exceptions() == 0,
          "a destructor the unwind runs sees one uncaught exception");

    recurse(0);
    check(seen == 507, "a catch nested in a recursive catch runs in its own level's frame");
    put(failures ? "eh_catch_cases=FAIL\n" : "eh_catch_cases=ok\n");
    ExitProcess(failures);
}
