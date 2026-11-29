/* Exception edge cases from the review of the x64 exception support, built like eh_seh_msvc.c
   (clang for x86_64-pc-windows-msvc) and linked with eh_regress_tail.s. Prints "ok <check>"
   or "FAIL <check>" per check and "eh_regress=ok" at the end. */
typedef unsigned long DWORD;
typedef unsigned long long U64;
typedef void *HANDLE;
typedef long LONG;
typedef struct { DWORD *code; unsigned char *ctx; } Ptrs;
typedef LONG (*Handler)(Ptrs *);

#define IMP __declspec(dllimport)
IMP HANDLE GetStdHandle(DWORD n);
IMP int WriteFile(HANDLE h, const void *buf, DWORD n, DWORD *written, void *ov);
IMP void ExitProcess(unsigned code);
IMP void RaiseException(DWORD code, DWORD flags, DWORD n, const U64 *args);
IMP void *AddVectoredExceptionHandler(unsigned long first, Handler h);
IMP unsigned long RemoveVectoredExceptionHandler(void *h);
IMP void *RtlLookupFunctionEntry(U64 pc, U64 *base, void *history);
IMP void *RtlVirtualUnwind(unsigned type, U64 base, U64 pc, void *fe, void *ctx, void **data, U64 *frame, void *ptrs);
IMP void RtlCaptureContext(void *ctx);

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

/* A debugger-style handler: step over the int3 and continue. */
static LONG step_over(Ptrs *p) {
    if (*p->code != 0x80000003) return 0;
    ++*(U64 *)(p->ctx + 0xf8);
    return -1;
}

/* Handler a removes handler b, which comes after it: b must not run. */
static void *registered_b;
static volatile int b_calls, a_removed;
static LONG veh_a(Ptrs *p) { (void)p; a_removed = RemoveVectoredExceptionHandler(registered_b) != 0; return 0; }
static LONG veh_b(Ptrs *p) { (void)p; b_calls++; return 0; }
static LONG veh_end(Ptrs *p) { return *p->code == 0xE0000002 ? -1 : 0; }

/* In eh_regress_tail.s: tailfun pushes rbx and allocates 32 bytes; at tailjmp both are undone
   and it tail-jumps through the IAT. */
extern void tailjmp(void);
static _Alignas(16) U64 ctx[0x4d0 / 8];
static _Alignas(16) U64 fake_stack[8] = { 11, 22, 33, 44, 55, 66 };

void entry(void) {
    void *h = AddVectoredExceptionHandler(1, step_over);
    __debugbreak();
    check(1, "a handler steps over int3 and execution continues after it");
    RemoveVectoredExceptionHandler(h);

    void *ha = AddVectoredExceptionHandler(0, veh_a);
    registered_b = AddVectoredExceptionHandler(0, veh_b);
    void *he = AddVectoredExceptionHandler(0, veh_end);
    RaiseException(0xE0000002, 0, 0, 0);
    check(a_removed && b_calls == 0, "a vectored handler removed by an earlier one is not called");
    RemoveVectoredExceptionHandler(ha);
    RemoveVectoredExceptionHandler(he);

    U64 base = 0, frame = 0, pc = (U64)tailjmp;
    void *data = 0;
    void *fe = RtlLookupFunctionEntry(pc, &base, 0);
    ctx[0x98 / 8] = (U64)fake_stack; /* Rsp */
    ctx[0xf8 / 8] = pc;              /* Rip */
    ctx[0x90 / 8] = 777;             /* Rbx: already restored by the epilog */
    if (fe) RtlVirtualUnwind(0, base, pc, fe, ctx, &data, &frame, 0);
    check(fe && ctx[0xf8 / 8] == 11 && ctx[0x98 / 8] == (U64)(fake_stack + 1) && ctx[0x90 / 8] == 777,
          "RtlVirtualUnwind at an epilog's tail jump only pops the return address");

    /* RtlCaptureContext writes ContextFlags through the XMM save area (0x30 to 0x300), not the
       home area, the debug registers or the AVX part. Free Pascal captures into a buffer that
       ends before the AVX part, and writing all 0x4D0 bytes overwrote its return address. */
    static volatile unsigned char cbuf[0x4D0];
    for (int i = 0; i < (int)sizeof cbuf; i++) cbuf[i] = 0xA5;
    RtlCaptureContext((void *)cbuf);
    int untouched = 1;
    for (int i = 0; i < 0x30; i++) untouched &= cbuf[i] == 0xA5;
    for (int i = 0x48; i < 0x78; i++) untouched &= cbuf[i] == 0xA5;
    for (int i = 0x300; i < 0x4D0; i++) untouched &= cbuf[i] == 0xA5;
    DWORD cflags = (DWORD)cbuf[0x30] | (DWORD)cbuf[0x31] << 8 | (DWORD)cbuf[0x32] << 16 | (DWORD)cbuf[0x33] << 24;
    check(untouched && cflags == 0x10000F && cbuf[0x38] == 0x33, "RtlCaptureContext writes only the part of a CONTEXT Windows writes");
    put(failures ? "eh_regress=FAIL\n" : "eh_regress=ok\n");
    ExitProcess(failures);
}
