/* RaiseFailFastException ends the process at once with the exception code: no exception
   handler and no unhandled-exception filter runs (the Go runtime crashes this way). */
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
