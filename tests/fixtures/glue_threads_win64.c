/* ExitThread, thread IDs, and ExitProcess flushing CRT output. */
#include "glue_common.h"

int puts(const char *s);

static volatile DWORD g_inner_tid;

static DWORD WINAPI exits_early(LPVOID p) {
    (void)p;
    g_inner_tid = GetCurrentThreadId();
    ExitThread(7);
    return 0;
}

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);

    DWORD tid = 0;
    HANDLE t = CreateThread(NULL, 0, exits_early, NULL, 0, &tid);
    DWORD r = WaitForSingleObject(t, 5000);
    check_num("exit_thread_wakes_waiter", r == WAIT_OBJECT_0, r);
    check_num("thread_id_matches_inside", tid != 0 && tid == g_inner_tid, g_inner_tid);
    DWORD main_tid = GetCurrentThreadId();
    check("main_thread_id_distinct", main_tid != 0 && main_tid != tid && main_tid == GetCurrentThreadId());
    CloseHandle(t);

    put("glue_threads=");
    put(g_fails ? "fail\n" : "ok\n");
    /* puts buffers when stdout is a pipe; ExitProcess must still flush it. */
    puts("puts_before_exit_process");
    ExitProcess(g_fails ? 1 : 0);
}
