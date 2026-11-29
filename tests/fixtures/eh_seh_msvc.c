/* Structured exceptions in an MSVC-ABI program, built by clang for x86_64-pc-windows-msvc
   (and aarch64 and i686) without the Windows SDK: imports resolve through eh_kernel32.def and eh_vcruntime.def.
   __try/__except/__finally compile to __C_specific_handler scope tables (vcruntime140.dll).
   Prints "ok <check>" or "FAIL <check>" per check and "eh_seh=ok" at the end. The harness also
   runs it with "unhandled", "filter", "continue", "vectored" (and their "-always" forms) and
   "breakpoint" to check how the process ends. */
typedef unsigned long DWORD;
#ifdef _WIN64
typedef unsigned long long ULONG_PTR;
#else
typedef unsigned long ULONG_PTR;
#endif
/* The system APIs and callbacks are stdcall on x86. */
#ifdef _M_IX86
#define WINAPI __stdcall
#else
#define WINAPI
#endif
typedef void *HANDLE;
typedef long LONG;

typedef struct EXCEPTION_RECORD {
    DWORD ExceptionCode;
    DWORD ExceptionFlags;
    struct EXCEPTION_RECORD *ExceptionRecord;
    void *ExceptionAddress;
    DWORD NumberParameters;
    ULONG_PTR ExceptionInformation[15];
} EXCEPTION_RECORD;
typedef struct CONTEXT CONTEXT;
typedef struct EXCEPTION_POINTERS {
    EXCEPTION_RECORD *ExceptionRecord;
    CONTEXT *ContextRecord;
} EXCEPTION_POINTERS;
typedef LONG (WINAPI *VECTORED_HANDLER)(EXCEPTION_POINTERS *);

#define IMP __declspec(dllimport) WINAPI
IMP HANDLE GetStdHandle(DWORD n);
IMP int WriteFile(HANDLE h, const void *buf, DWORD n, DWORD *written, void *ov);
IMP void ExitProcess(unsigned code);
IMP void RaiseException(DWORD code, DWORD flags, DWORD n, const ULONG_PTR *args);
IMP void *AddVectoredExceptionHandler(unsigned long first, VECTORED_HANDLER h);
IMP unsigned long RemoveVectoredExceptionHandler(void *h);
IMP void *SetUnhandledExceptionFilter(VECTORED_HANDLER f);

#define EXCEPTION_EXECUTE_HANDLER 1
#define EXCEPTION_CONTINUE_SEARCH 0
#define EXCEPTION_CONTINUE_EXECUTION (-1)
#define EXCEPTION_NONCONTINUABLE 1
/* excpt.h */
unsigned long __cdecl _exception_code(void);
void *__cdecl _exception_info(void);
int __cdecl _abnormal_termination(void);
#define GetExceptionCode _exception_code
#define GetExceptionInformation() ((EXCEPTION_POINTERS *)_exception_info())
#define AbnormalTermination _abnormal_termination

static void put(const char *s) {
    DWORD n = 0, w;
    while (s[n]) n++;
    WriteFile(GetStdHandle((DWORD)-11), s, n, &w, 0);
}
static void put_hex(unsigned long long v) {
    char b[19];
    int i = 18;
    b[i] = 0;
    do { b[--i] = "0123456789abcdef"[v & 15]; v >>= 4; } while (v);
    b[--i] = 'x';
    b[--i] = '0';
    put(b + i);
}
static int failures;
static void check(int ok, const char *what) {
    put(ok ? "ok " : "FAIL ");
    put(what);
    put("\n");
    if (!ok) failures++;
}

static char trail[64];
static int trail_len;
static void mark(char c) { if (trail_len < 63) trail[trail_len++] = c; trail[trail_len] = 0; }
static int trail_is(const char *s) {
    int i = 0;
    for (; s[i]; i++) if (trail[i] != s[i]) return 0;
    return trail[i] == 0;
}

static volatile int zero;

__declspec(noinline) static void raise_with(DWORD code, ULONG_PTR a, ULONG_PTR b) {
    ULONG_PTR args[2] = { a, b };
    RaiseException(code, 0, 2, args);
}

/* A filter that reads GetExceptionCode and GetExceptionInformation. */
static ULONG_PTR seen_param;
static int filter_for(DWORD want, EXCEPTION_POINTERS *p) {
    if (p->ExceptionRecord->ExceptionCode != want) return EXCEPTION_CONTINUE_SEARCH;
    seen_param = p->ExceptionRecord->NumberParameters == 2 ? p->ExceptionRecord->ExceptionInformation[1] : 0;
    return EXCEPTION_EXECUTE_HANDLER;
}

__declspec(noinline) static int with_parameters(void) {
    __try {
        raise_with(0xE0000001, 11, 22);
    } __except (filter_for(GetExceptionCode(), GetExceptionInformation())) {
        return GetExceptionCode() == 0xE0000001 && seen_param == 22;
    }
    return 0;
}

/* __finally runs on normal exit and during an unwind, innermost first. */
__declspec(noinline) static void inner_finally(int do_raise) {
    __try {
        mark('a');
        if (do_raise) raise_with(0xE0000002, 0, 0);
        mark('b');
    } __finally {
        mark(AbnormalTermination() ? 'X' : 'N');
    }
}
__declspec(noinline) static void middle_finally(int do_raise) {
    __try {
        inner_finally(do_raise);
    } __finally {
        mark(AbnormalTermination() ? 'Y' : 'M');
    }
}
__declspec(noinline) static int unwinds_through_finally(void) {
    __try {
        middle_finally(1);
    } __except (GetExceptionCode() == 0xE0000002 ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        mark('E');
    }
    return 1;
}

/* A filter saying "continue search" passes the exception to the next frame. */
__declspec(noinline) static int not_mine(void) {
    __try {
        raise_with(0xE0000003, 0, 0);
    } __except (EXCEPTION_CONTINUE_SEARCH) {
        return -1;
    }
    return 0;
}
__declspec(noinline) static int search_outward(void) {
    __try {
        not_mine();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return GetExceptionCode() == 0xE0000003;
    }
    return 0;
}

/* EXCEPTION_CONTINUE_EXECUTION resumes after RaiseException. */
static int continue_count;
static int count_and_continue(void) { continue_count++; return EXCEPTION_CONTINUE_EXECUTION; }
__declspec(noinline) static int continues(void) {
    int after = 0;
    __try {
        raise_with(0xE0000004, 0, 0);
        after = 1;
    } __except (count_and_continue()) {
        return -1;
    }
    return after && continue_count == 1;
}

/* Hardware exceptions raised by the translated code itself. clang only keeps a __try around
   calls (it has no /EHa), so the faulting instructions sit in callees. */
static volatile int sink;
__declspec(noinline) static int divide(int a, int b) {
#ifdef _M_ARM64
    /* ARM64 division doesn't trap: MSVC checks the divisor and raises with brk #0xf004. */
    if (b == 0) __asm__ volatile("brk #0xf004");
#endif
    return a / b;
}
__declspec(noinline) static void do_break(void) { __debugbreak(); }
/* Called through pointers: x86 clang keeps the try level set only around calls it can't
   prove don't throw, and it sees through direct calls to these leaves. */
static int (*volatile divide_fn)(int, int) = divide;
static void (*volatile break_fn)(void) = do_break;
__declspec(noinline) static int divide_by_zero(void) {
    DWORD code = 0;
    __try {
        sink = divide_fn(10, zero);
    } __except (code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        return code == 0xC0000094;
    }
    return 0;
}
__declspec(noinline) static int breakpoint(void) {
    __try {
        break_fn();
    } __except (GetExceptionCode() == 0x80000003 ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return 1;
    }
    return 0;
}

/* Vectored handlers see the exception before any frame handler. */
static int veh_calls;
static LONG WINAPI veh(EXCEPTION_POINTERS *p) {
    if (p->ExceptionRecord->ExceptionCode == 0xE0000005) {
        veh_calls++;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
__declspec(noinline) static int vectored(void) {
    void *h = AddVectoredExceptionHandler(1, veh);
    int frame_handler = 0;
    __try {
        raise_with(0xE0000005, 0, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        frame_handler = 1;
    }
    int removed = RemoveVectoredExceptionHandler(h) != 0;
    int caught_after = 0;
    __try {
        raise_with(0xE0000005, 0, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        caught_after = 1;
    }
    return veh_calls == 1 && !frame_handler && removed && caught_after;
}

/* Nested __try in one function: the inner filter declines, the outer one takes it. */
__declspec(noinline) static int nested_in_one_function(void) {
    int where = 0;
    __try {
        __try {
            raise_with(0xE0000006, 0, 0);
        } __except (GetExceptionCode() == 0xE0000007) {
            where = 1;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        where = 2;
    }
    return where == 2;
}

static LONG WINAPI top_filter(EXCEPTION_POINTERS *p) {
    put("top-level filter saw ");
    put_hex(p->ExceptionRecord->ExceptionCode);
    put("\n");
    return EXCEPTION_EXECUTE_HANDLER;
}

/* Continues the first exception it sees, then lets the next one end the process; with
   `always_continue` it continues every one. */
static int top_calls, always_continue;
static LONG WINAPI top_continue(EXCEPTION_POINTERS *p) {
    (void)p;
    return always_continue || top_calls++ == 0 ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
}

/* The same, as a vectored handler. */
static int veh_continue_calls;
static LONG WINAPI veh_continue(EXCEPTION_POINTERS *p) {
    (void)p;
    return always_continue || veh_continue_calls++ == 0 ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
}

static int is(const char *a, const char *b) {
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}

/* MSVC's startup is not linked, so this parses the command line's last word itself. */
IMP char *GetCommandLineA(void);
static const char *last_word(void) {
    const char *s = GetCommandLineA(), *w = s;
    for (; *s; s++) if (*s == ' ' && s[1] && s[1] != ' ') w = s + 1;
    return w;
}

void entry(void) {
    const char *mode = last_word();
    if (is(mode, "unhandled")) {
        put("raising\n");
        RaiseException(0xE0000123, EXCEPTION_NONCONTINUABLE, 0, 0);
        put("not reached\n");
        ExitProcess(0);
    }
    if (is(mode, "filter")) {
        SetUnhandledExceptionFilter(top_filter);
        __try {
            raise_with(0xE0000042, 0, 0);
        } __finally {
            put("finally ran during the exit unwind\n");
        }
        put("not reached\n");
        ExitProcess(0);
    }
    always_continue = is(mode, "continue-always") || is(mode, "vectored-always");
    if (is(mode, "continue") || is(mode, "continue-always")) {
        /* A noncontinuable exception can't be continued, by the top-level filter either. */
        SetUnhandledExceptionFilter(top_continue);
        RaiseException(0xE0000077, EXCEPTION_NONCONTINUABLE, 0, 0);
        put("continued\n");
        ExitProcess(0);
    }
    if (is(mode, "vectored") || is(mode, "vectored-always")) {
        AddVectoredExceptionHandler(1, veh_continue);
        RaiseException(0xE0000078, EXCEPTION_NONCONTINUABLE, 0, 0);
        put("continued\n");
        ExitProcess(0);
    }
    if (is(mode, "breakpoint")) {
        __debugbreak();
        ExitProcess(0);
    }

    check(with_parameters(), "filter reads GetExceptionCode and RaiseException parameters");
    trail_len = 0;
    middle_finally(0);
    check(trail_is("abNM"), "__finally on normal exit");
    trail_len = 0;
    unwinds_through_finally();
    check(trail_is("aXYE"), "__finally during unwinding, innermost first, then __except");
    check(search_outward(), "EXCEPTION_CONTINUE_SEARCH passes to the caller's __except");
    check(continues(), "EXCEPTION_CONTINUE_EXECUTION resumes after RaiseException");
    check(divide_by_zero(), "divide by zero caught as EXCEPTION_INT_DIVIDE_BY_ZERO");
    check(breakpoint(), "__debugbreak caught as EXCEPTION_BREAKPOINT");
    check(vectored(), "vectored handler runs first and can be removed");
    check(nested_in_one_function(), "nested __try in one function");
    put(failures ? "eh_seh=FAIL\n" : "eh_seh=ok\n");
    ExitProcess(failures);
}
