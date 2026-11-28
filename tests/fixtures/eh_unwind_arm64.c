/* The ARM64 unwinder seen from guest code, built by clang for aarch64-pc-windows-msvc like
   eh_seh_msvc.c and linked with eh_unwind_any_reg_arm64.s: a stack walk with
   RtlCaptureContext, RtlLookupFunctionEntry and RtlVirtualUnwind over packed and full unwind
   data and the save_any_reg code, and a vectored handler stepping over a brk. Prints
   "ok <check>" or "FAIL <check>" and "eh_unwind=ok". */
typedef unsigned long DWORD;
typedef unsigned long long U64;
typedef void *HANDLE;
typedef long LONG;

typedef struct EXCEPTION_RECORD {
    DWORD ExceptionCode, ExceptionFlags;
    struct EXCEPTION_RECORD *ExceptionRecord;
    void *ExceptionAddress;
    DWORD NumberParameters;
    U64 ExceptionInformation[15];
} EXCEPTION_RECORD;
/* ARM64 CONTEXT */
typedef struct CONTEXT {
    DWORD ContextFlags, Cpsr;
    U64 X[31];
    U64 Sp, Pc;
    U64 V[64];
    DWORD Fpcr, Fpsr, Bcr[8];
    U64 Bvr[8];
    DWORD Wcr[2];
    U64 Wvr[2];
} CONTEXT;
typedef struct { EXCEPTION_RECORD *ExceptionRecord; CONTEXT *ContextRecord; } EXCEPTION_POINTERS;
typedef struct { DWORD BeginAddress, UnwindData; } RUNTIME_FUNCTION;

#define IMP __declspec(dllimport)
IMP HANDLE GetStdHandle(DWORD n);
IMP int WriteFile(HANDLE h, const void *buf, DWORD n, DWORD *written, void *ov);
IMP void ExitProcess(unsigned code);
IMP void *AddVectoredExceptionHandler(unsigned long first, LONG (*h)(EXCEPTION_POINTERS *));
IMP unsigned long RemoveVectoredExceptionHandler(void *h);
IMP void RtlCaptureContext(CONTEXT *c);
IMP RUNTIME_FUNCTION *RtlLookupFunctionEntry(U64 pc, U64 *base, void *history);
IMP void *RtlVirtualUnwind(DWORD type, U64 base, U64 pc, RUNTIME_FUNCTION *fe, CONTEXT *c,
                           void **handler_data, U64 *frame, void *ptrs);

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

/* The functions the walk passes; each records which function the walk found at each step. */
#define MAX_FRAMES 8
static U64 walk_begin[MAX_FRAMES], walk_sp[MAX_FRAMES];
static int walk_n;
static volatile int sink;

__declspec(noinline) void walk(void) {
    CONTEXT c;
    RtlCaptureContext(&c);
    walk_n = 0;
    while (walk_n < MAX_FRAMES) {
        U64 base = 0, frame = 0;
        void *data = 0;
        RUNTIME_FUNCTION *fe = RtlLookupFunctionEntry(c.Pc - 4, &base, 0);
        if (!fe) break;
        walk_begin[walk_n] = base + fe->BeginAddress;
        RtlVirtualUnwind(0, base, c.Pc - 4, fe, &c, &data, &frame, 0);
        walk_sp[walk_n] = frame;
        walk_n++;
    }
    sink++;
}
/* A small frame: packed unwind data. */
__declspec(noinline) static int packed(int n) {
    walk();
    return n + sink;
}
/* A frame with saved registers and a large local area: a full .xdata record. */
__declspec(noinline) static int big(int n) {
    volatile char buf[3000];
    buf[n] = (char)n;
    int r = packed(n + 1);
    return r + buf[n];
}
__declspec(noinline) static int outer(int n) {
    int r = big(n);
    sink += r;
    return r;
}
/* In eh_unwind_any_reg_arm64.s: saves q8/q9 pre-indexed (save_any_reg), then calls walk. */
void any_reg_fn(void);
static U64 any_reg_caller_sp;
__declspec(noinline) static int any_reg_caller(int n) {
    volatile char buf[64];
    buf[n] = 1;
    U64 sp;
    __asm__ volatile("mov %0, sp" : "=r"(sp));
    any_reg_caller_sp = sp;
    any_reg_fn();
    return buf[n] + sink;
}

static LONG step_over_brk(EXCEPTION_POINTERS *p) {
    if (p->ExceptionRecord->ExceptionCode != 0x80000003) return 0;
    p->ContextRecord->Pc += 4;
    return -1;
}

void entry(void) {
    outer(3);
    check(walk_n >= 4, "the walk reaches the entry point");
    check(walk_begin[0] == (U64)walk && walk_begin[1] == (U64)packed && walk_begin[2] == (U64)big
              && walk_begin[3] == (U64)outer,
          "RtlVirtualUnwind steps from walk to packed (packed data), big (.xdata), outer");
    check(walk_sp[0] < walk_sp[1] && walk_sp[1] < walk_sp[2] && walk_sp[2] - walk_sp[1] > 3000,
          "establisher frames are the stack pointers at entry, growing outwards");
    any_reg_caller(3);
    check(walk_n >= 3 && walk_begin[1] == (U64)any_reg_fn && walk_begin[2] == (U64)any_reg_caller,
          "RtlVirtualUnwind steps out of a save_any_reg prolog");
    check(walk_sp[1] == any_reg_caller_sp, "the save_any_reg frame's establisher frame is its caller's sp");
    void *h = AddVectoredExceptionHandler(1, step_over_brk);
    __debugbreak();
    check(1, "a handler steps over brk and execution continues after it");
    RemoveVectoredExceptionHandler(h);
    put(failures ? "eh_unwind=FAIL\n" : "eh_unwind=ok\n");
    ExitProcess(failures);
}
