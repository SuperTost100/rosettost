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

    /* A suspended thread whose only handle is closed is still alive: OpenThread finds it by its
       ID, and the new handle resumes it. */
    g_inner_tid = 0;
    t = CreateThread(NULL, 0, exits_early, NULL, CREATE_SUSPENDED, &tid);
    CloseHandle(t);
    HANDLE again = OpenThread(THREAD_ALL_ACCESS, FALSE, tid);
    check("open_thread_after_last_handle_closed", again != NULL);
    if (again) {
        check_num("open_thread_resumes", ResumeThread(again) == 1, 0);
        r = WaitForSingleObject(again, 5000);
        check_num("reopened_thread_ends", r == WAIT_OBJECT_0 && g_inner_tid == tid, r);
        CloseHandle(again);
    }
    /* A thread that has ended with no handle left is gone. */
    t = CreateThread(NULL, 0, exits_early, NULL, 0, &tid);
    WaitForSingleObject(t, 5000);
    CloseHandle(t);
    check("open_thread_of_a_reaped_thread_fails", OpenThread(THREAD_ALL_ACCESS, FALSE, tid) == NULL);

    put("glue_threads=");
    put(g_fails ? "fail\n" : "ok\n");
    /* puts buffers when stdout is a pipe; ExitProcess must still flush it. */
    puts("puts_before_exit_process");
    ExitProcess(g_fails ? 1 : 0);
}
