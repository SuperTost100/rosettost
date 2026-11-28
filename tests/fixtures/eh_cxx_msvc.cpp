// C++ exceptions in an MSVC-ABI /MD program, built by clang for x86_64-pc-windows-msvc without
// the Windows SDK or the C++ library: throw compiles to _CxxThrowException and every function
// with a try or a destructor to __CxxFrameHandler3 tables, both from vcruntime140.dll
// (eh_vcruntime.def). Prints "ok <check>" or "FAIL <check>" per check and "eh_cxx_msvc=ok".
// With the argument "uncaught" it throws an exception nothing catches.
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
__declspec(dllimport) char *WINAPI GetCommandLineA(void);
// vcruntime: the exception record of the catch block that is running (0 outside one).
__declspec(dllimport) void **__current_exception(void);
}

// type_info's vtable, which every RTTI type descriptor points at. /MD links it statically from
// vcruntime's import library; nothing here calls through it.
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
static bool same(const char *a, const char *b) {
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}

static char trail[64];
static int trail_len;
static void mark(char c) { if (trail_len < 63) trail[trail_len++] = c; trail[trail_len] = 0; }

struct Noisy {
    char tag;
    explicit Noisy(char t) : tag(t) {}
    ~Noisy() { mark(tag); }
};

static int live_objects, copies;
struct Base {
    int code;
    explicit Base(int c) : code(c) { live_objects++; }
    Base(const Base &o) : code(o.code) { live_objects++; copies++; }
    virtual ~Base() { live_objects--; }
    virtual const char *name() const { return "base"; }
};
struct Derived : Base {
    explicit Derived(int c) : Base(c) {}
    Derived(const Derived &o) : Base(o) {}
    const char *name() const override { return "derived"; }
};
struct Other {
    int v;
};

static Derived *pointee;

__declspec(noinline) void level3(int kind) {
    Noisy n('3');
    if (kind == 0) throw Derived(7);
    if (kind == 1) throw 42;
    if (kind == 2) throw pointee;
    if (kind == 3) throw Other{9};
}
__declspec(noinline) void level2(int kind) {
    Noisy n('2');
    level3(kind);
    put("not reached\n");
}
__declspec(noinline) void level1(int kind) {
    Noisy n('1');
    level2(kind);
}

static const Base *first_seen;
__declspec(noinline) void rethrower() {
    try {
        level1(0);
    } catch (Base &b) {
        first_seen = &b;
        b.code++;
        throw;
    }
}

__declspec(noinline) int nested() {
    try {
        try {
            level1(1);
        } catch (const Other &) {
            return -1;
        }
    } catch (int v) {
        return v;
    }
    return 0;
}

__declspec(noinline) int throw_from_catch() {
    try {
        try {
            level1(1);
        } catch (int) {
            Noisy n('c');
            throw Other{77};
        }
    } catch (Other &o) {
        return o.v;
    }
    return 0;
}

static const char *last_word() {
    const char *s = GetCommandLineA(), *w = s;
    for (; *s; s++)
        if (*s == ' ' && s[1] && s[1] != ' ') w = s + 1;
    return w;
}

extern "C" void entry() {
    if (same(last_word(), "uncaught")) {
        put("throwing nothing catches\n");
        level1(0);
        ExitProcess(0);
    }

    Derived pointed_at(5);
    pointee = &pointed_at;
    trail_len = 0;
    try {
        level1(0);
    } catch (const Base &b) {
        check(b.code == 7 && same(b.name(), "derived"), "catch Derived by const Base&");
    }
    check(same(trail, "321"), "destructors of the frames ran innermost first");
    if (!same(trail, "321")) put(trail), put("\n");
    check(live_objects == 1, "the thrown object is destroyed after its catch block");

    copies = 0;
    try {
        level1(0);
    } catch (Base b) {
        check(b.code == 7 && same(b.name(), "base") && copies == 1, "catch by value copies (and slices) the object");
    }
    check(live_objects == 1, "the copy and the thrown object are both destroyed");

    try {
        level1(1);
    } catch (long) {
        check(false, "int is not caught as long");
    } catch (int v) {
        check(v == 42, "catch int by value");
    }

    try {
        level1(2);
    } catch (Base *p) {
        check(p == pointee && p->code == 5, "catch Derived* as Base*");
    }

    try {
        level1(3);
    } catch (...) {
        check(true, "catch(...)");
    }

    try {
        rethrower();
    } catch (Derived &d) {
        check(&d == first_seen && d.code == 8, "throw; rethrows the same object");
    }
    check(live_objects == 1, "a rethrown object is destroyed once");

    check(nested() == 42, "inner try with the wrong type lets an outer try catch");

    trail_len = 0;
    check(throw_from_catch() == 77, "exception thrown inside a catch block");
    check(same(trail, "321c"), "catch block locals destroyed when it throws");
    if (!same(trail, "321c")) put(trail), put("\n");

    check(*__current_exception() == nullptr, "no current exception once the catch blocks are left by a throw");

    // `throw;` caught by a catch nested in the first one: both hold the same object, so it
    // lives until the outer catch ends and is destroyed once.
    try {
        level1(0);
    } catch (Derived &d) {
        check(*__current_exception() != nullptr, "a running catch block has a current exception");
        try {
            throw;
        } catch (Derived &inner) {
            check(&d == &inner && live_objects == 2, "a nested catch of throw; gets the same live object");
        }
        check(live_objects == 2 && d.code == 7, "the object outlives the nested catch");
    }
    check(live_objects == 1, "the object is destroyed once, when the outer catch ends");

    int caught = 0;
    for (int i = 0; i < 500; i++) {
        try {
            level3(i % 2);
        } catch (...) {
            caught++;
        }
    }
    check(caught == 500 && live_objects == 1, "five hundred throws in a loop");

    put(failures ? "eh_cxx_msvc=FAIL\n" : "eh_cxx_msvc=ok\n");
    ExitProcess(failures);
}
