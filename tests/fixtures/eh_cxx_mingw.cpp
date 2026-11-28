// C++ exceptions in a MinGW-w64 program (g++ -O2 -static). libstdc++'s __gxx_personality_seh0
// and libgcc's unwind-seh.c are guest code here: they drive RaiseException, RtlUnwindEx,
// RtlVirtualUnwind, RtlLookupFunctionEntry and RtlCaptureContext, which the translation lowers.
// Prints "ok <check>" or "FAIL <check>" per check and "eh_cxx=ok" at the end. With the argument
// "terminate" it throws an exception nothing catches.
#include <cstdio>
#include <cstring>
#include <exception>
#include <stdexcept>
#include <string>

static int failures = 0;
static void check(bool ok, const char *what) {
    std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) failures++;
}

static std::string trail;
struct Noisy {
    const char *name;
    explicit Noisy(const char *n) : name(n) {}
    ~Noisy() { trail += name; trail += ' '; }
};

struct Base : std::exception {
    int code;
    explicit Base(int c) : code(c) {}
    const char *what() const noexcept override { return "base"; }
};
struct Derived : Base {
    explicit Derived(int c) : Base(c) {}
    const char *what() const noexcept override { return "derived"; }
};

__attribute__((noinline)) void level3(int kind) {
    Noisy n("l3");
    switch (kind) {
    case 0: throw std::runtime_error("deep");
    case 1: throw Derived(7);
    case 2: throw 42;
    case 3: throw "text";
    default: break;
    }
}
__attribute__((noinline)) void level2(int kind) {
    Noisy n("l2");
    level3(kind);
    std::printf("not reached\n");
}
__attribute__((noinline)) void level1(int kind) {
    Noisy n("l1");
    level2(kind);
}

__attribute__((noinline)) int rethrower() {
    try {
        level1(1);
    } catch (Base &b) {
        b.code += 1;
        throw; // the same object goes on
    }
    return 0;
}

__attribute__((noinline)) int nested() {
    int seen = 0;
    try {
        try {
            level1(0);
        } catch (const std::logic_error &) {
            seen = -1; // wrong type: must not catch
        }
    } catch (const std::runtime_error &e) {
        seen = std::strcmp(e.what(), "deep") == 0 ? 1 : -2;
    }
    return seen;
}

__attribute__((noinline)) int throw_from_catch() {
    try {
        try {
            level1(2);
        } catch (int v) {
            Noisy n("c");
            throw std::string("from catch ") + std::to_string(v);
        }
    } catch (const std::string &s) {
        return s == "from catch 42" ? 1 : 0;
    }
    return 0;
}

__attribute__((noinline)) std::exception_ptr capture() {
    try {
        level1(0);
    } catch (...) {
        return std::current_exception();
    }
    return nullptr;
}

int main(int argc, char **argv) {
    if (argc > 1 && std::strcmp(argv[1], "terminate") == 0) {
        std::printf("throwing nothing catches\n");
        std::fflush(stdout);
        level1(0);
        return 0;
    }

    trail.clear();
    try {
        level1(0);
    } catch (const std::exception &e) {
        check(std::strcmp(e.what(), "deep") == 0, "catch std::runtime_error as std::exception&");
    }
    check(trail == "l3 l2 l1 ", "destructors ran innermost first during unwinding");

    try {
        level1(1);
    } catch (const Base &b) {
        check(b.code == 7 && std::strcmp(b.what(), "derived") == 0, "catch Derived by base class reference");
    }

    try {
        level1(2);
    } catch (long) {
        check(false, "int is not caught as long");
    } catch (int v) {
        check(v == 42, "catch int by value");
    }

    try {
        level1(3);
    } catch (const char *s) {
        check(std::strcmp(s, "text") == 0, "catch const char*");
    }

    try {
        level1(2);
    } catch (...) {
        check(true, "catch(...)");
    }

    try {
        rethrower();
    } catch (const Derived &d) {
        check(d.code == 8, "rethrow keeps the same exception object");
    }

    check(nested() == 1, "inner try with the wrong type lets an outer try catch");

    trail.clear();
    check(throw_from_catch() == 1, "exception thrown inside a catch block");
    check(trail == "l3 l2 l1 c ", "catch block locals destroyed when it throws");

    std::exception_ptr p = capture();
    try {
        std::rethrow_exception(p);
    } catch (const std::runtime_error &e) {
        check(std::strcmp(e.what(), "deep") == 0, "std::current_exception and std::rethrow_exception");
    }

    int loops = 0;
    for (int i = 0; i < 1000; i++) {
        try {
            level3(i % 3);
        } catch (...) {
            loops++;
        }
    }
    check(loops == 1000, "a thousand throws in a loop");

    std::printf("%s\n", failures ? "eh_cxx=FAIL" : "eh_cxx=ok");
    return failures;
}
