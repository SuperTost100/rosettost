/* RaiseFailFastException ends the process at once with the exception code: no exception
   handler and no unhandled-exception filter runs (the Go runtime crashes this way).
   With "tty" on the command line it first turns off echo and line input on the terminal, which
   the runtime must give back before the process ends. With "badcall" it calls an address
   outside the program instead, which must stop with the address and caller. */
#include "glue_common.h"

static LONG WINAPI filter(EXCEPTION_POINTERS *e) {
    (void)e;
    put("FAIL filter_ran\n");
    return EXCEPTION_CONTINUE_SEARCH;
}

static LONG WINAPI vectored(EXCEPTION_POINTERS *e) {
    (void)e;
    put("FAIL vectored_handler_ran\n");
    return EXCEPTION_CONTINUE_SEARCH;
}

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    const char *cmd = GetCommandLineA();
    if (contains(cmd, " badcall")) {
        void (*volatile fn)(void) = (void (*)(void))(ULONG_PTR)0x1234;
        fn();
        ExitProcess(0);
    }
    if (contains(cmd, " tty")) SetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), 0);
    SetUnhandledExceptionFilter(filter);
    AddVectoredExceptionHandler(1, vectored);
    put("before\n");
    EXCEPTION_RECORD rec;
    zero(&rec, sizeof(rec));
    rec.ExceptionCode = 0xE0001234;
    RaiseFailFastException(&rec, NULL, 0);
    put("FAIL returned\n");
    ExitProcess(0);
}
