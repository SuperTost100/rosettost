/* Free Pascal's x64 exception tables, built like eh_seh_msvc.c (clang for x86_64-pc-windows-msvc)
   and linked with eh_fpc_x64.s, which holds functions whose handler data is in FPC's format.
   fpc_handler follows __FPC_specific_handler (rtl/win64/seh64.inc): each scope is
   { Typ, Start, End, Handler }, where Typ 0 is a finally (Handler is the finally procedure),
   1 a catch-all except (resume at End), 2 an implicit finally (Handler runs, resume at End) and
   anything else the RVA of a filter list { count, { ClassRva or -1, HandlerRva }... }.
   Prints "ok <check>" or "FAIL <check>" per check and "eh_fpc=ok" at the end. */
typedef unsigned long DWORD;
typedef unsigned long long U64;
typedef void *HANDLE;

#define IMP __declspec(dllimport)
IMP HANDLE GetStdHandle(DWORD n);
IMP int WriteFile(HANDLE h, const void *buf, DWORD n, DWORD *written, void *ov);
IMP void ExitProcess(unsigned code);
IMP void RaiseException(DWORD code, DWORD flags, DWORD n, const U64 *args);
IMP void RtlUnwindEx(U64 frame, U64 target, void *rec, U64 ret, void *ctx, void *history);

typedef struct {
    DWORD code, flags;
    void *next;
    void *addr;
    DWORD n, pad;
    U64 info[15];
} Rec;
typedef struct {
    U64 pc, base;
    void *fe;
    U64 frame, target;
    void *ctx, *lang;
    DWORD *data;
    void *history;
    DWORD scope;
} Disp;
typedef struct { DWORD typ, start, end, handler; } Scope;
typedef void (*FinallyProc)(U64 frame);

U64 class_a, class_b;
int g_finally;
/* fpc_local_unwind's CONTEXT buffer, and what fpc_handler saw while g_probe is set. */
void *g_unwind_buf, *g_seen_ctx;
DWORD g_seen_flags;
int g_probe;

int fpc_catchall(int mode);
int fpc_typed(int mode);
int fpc_typed_text(int mode);
int fpc_finally(int mode);
int fpc_implicit(int mode);
int fpc_exit_finally(void);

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

/* Raises an FPC exception: class in information[0], the object in information[1]. */
void maybe_throw(int mode) {
    if (!mode) return;
    U64 args[2] = {mode == 1 ? (U64)&class_a : (U64)&class_b, 0x70u + (unsigned)mode};
    RaiseException(0xE0465043, 0, 2, args);
}

int fpc_handler(Rec *rec, U64 frame, void *ctx, Disp *d) {
    (void)ctx;
    DWORD pc = (DWORD)(d->pc - d->base);
    Scope *s = (Scope *)(d->data + 1);
    if (!(rec->flags & 6)) {
        for (DWORD i = d->scope; i < d->data[0]; i++) {
            if (pc < s[i].start || pc >= s[i].end || s[i].typ == 0) continue;
            U64 target = 0;
            if (s[i].typ > 2) {
                DWORD *f = (DWORD *)(d->base + s[i].typ);
                for (DWORD k = 0; k < f[0] && !target; k++)
                    if (f[1 + 2 * k] == 0xFFFFFFFFu || d->base + f[1 + 2 * k] == rec->info[0]) target = d->base + f[2 + 2 * k];
                if (!target) continue;
            } else {
                target = d->base + s[i].end;
            }
            RtlUnwindEx(frame, target, rec, rec->info[1], d->ctx, d->history);
        }
    } else {
        DWORD t = (DWORD)(d->target - d->base);
        for (DWORD i = d->scope; i < d->data[0]; i++) {
            if (pc < s[i].start || pc >= s[i].end || (s[i].typ != 0 && s[i].typ != 2)) continue;
            if (g_probe) {
                g_seen_ctx = d->ctx;
                g_seen_flags = *(DWORD *)((char *)d->ctx + 0x30);
                if (rec->flags & 0x20) *(U64 *)((char *)d->ctx + 0x90) = 0x99; /* Rbx */
            }
            if ((rec->flags & 0x20) && t >= s[i].start && t < s[i].end) break;
            d->scope = i + 1;
            ((FinallyProc)(d->base + s[i].handler))(frame);
        }
    }
    return 1; /* ExceptionContinueSearch */
}

void entry(void) {
    check(fpc_catchall(0) == 0, "catch-all scope, no exception");
    check(fpc_catchall(1) == 0x71, "catch-all scope resumes at its end with the object in rax");
    check(fpc_typed(0) == 0, "typed scope, no exception");
    check(fpc_typed(1) == 10, "typed scope picks the handler of the matching class");
    check(fpc_typed(2) == 11, "typed scope falls back to the else handler");
    check(fpc_typed_text(1) == 10 && fpc_typed_text(2) == 11, "typed scope with its filter list in .text");
    g_finally = 0;
    check(fpc_finally(1) == 5 && g_finally == 1, "finally procedure runs before the outer except");
    g_finally = 0;
    check(fpc_implicit(2) == 0x72 && g_finally == 1, "implicit finally runs, then resumes at its end");
    g_finally = 0;
    check(fpc_exit_finally() == 9 && g_finally == 1, "a local unwind with a short CONTEXT buffer runs the finally");
    g_probe = 1;
    int edited = fpc_exit_finally();
    g_probe = 0;
    check(g_seen_ctx == g_unwind_buf && (g_seen_flags & 0x100000), "unwind handlers get the caller's CONTEXT, filled in");
    check(edited == 0x99, "an unwind handler's change to the target frame's context is kept");
    put(failures ? "eh_fpc=FAIL\n" : "eh_fpc=ok\n");
    ExitProcess(failures ? 1 : 0);
}
