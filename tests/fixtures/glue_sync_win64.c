/* Kernel objects and waits: events, mutexes, semaphores, waitable timers, thread handles,
   WaitForMultipleObjects (wait-any and wait-all, with timeouts), APCs, condition variables,
   SRW locks, InitOnce, WaitOnAddress and thread pool work. */
#include "glue_common.h"

static HANDLE g_ev_go, g_ev_done, g_mutex, g_sem;
static volatile LONG g_counter;
static CRITICAL_SECTION g_cs;
static CONDITION_VARIABLE g_cv;
static SRWLOCK g_srw;
static volatile LONG g_ready;
static volatile LONG g_addr_value;
static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;
static volatile LONG g_once_runs;
static volatile LONG g_apc_hits;
static volatile LONG g_timer_apc_hits;
static volatile LONG g_pool_hits;

static DWORD WINAPI waits_for_go(LPVOID p) {
    (void)p;
    WaitForSingleObject(g_ev_go, INFINITE);
    InterlockedIncrement(&g_counter);
    SetEvent(g_ev_done);
    return 42;
}

static DWORD WINAPI holds_mutex_and_exits(LPVOID p) {
    (void)p;
    WaitForSingleObject(g_mutex, INFINITE);
    return 0; /* exits without ReleaseMutex: the mutex is abandoned */
}

static DWORD WINAPI posts_semaphore_later(LPVOID p) {
    (void)p;
    Sleep(50);
    ReleaseSemaphore(g_sem, 2, NULL);
    return 0;
}

static DWORD WINAPI signals_condition(LPVOID p) {
    (void)p;
    Sleep(30);
    EnterCriticalSection(&g_cs);
    g_ready = 1;
    LeaveCriticalSection(&g_cs);
    WakeConditionVariable(&g_cv);
    return 0;
}

static DWORD WINAPI signals_condition_srw(LPVOID p) {
    (void)p;
    Sleep(30);
    AcquireSRWLockExclusive(&g_srw);
    g_ready = 2;
    ReleaseSRWLockExclusive(&g_srw);
    WakeAllConditionVariable(&g_cv);
    return 0;
}

static DWORD WINAPI changes_address(LPVOID p) {
    (void)p;
    Sleep(30);
    InterlockedExchange(&g_addr_value, 5);
    WakeByAddressAll((PVOID)&g_addr_value);
    return 0;
}

static BOOL CALLBACK once_init(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once;
    InterlockedIncrement(&g_once_runs);
    *ctx = (PVOID)((ULONG_PTR)param << 2);
    return TRUE;
}

static void CALLBACK apc_proc(ULONG_PTR data) { InterlockedExchangeAdd(&g_apc_hits, (LONG)data); }

static void CALLBACK timer_apc(LPVOID arg, DWORD lo, DWORD hi) {
    (void)lo; (void)hi;
    InterlockedExchangeAdd(&g_timer_apc_hits, (LONG)(ULONG_PTR)arg);
}

static void CALLBACK pool_work(PTP_CALLBACK_INSTANCE inst, PVOID ctx, PTP_WORK work) {
    (void)inst; (void)work;
    InterlockedExchangeAdd(&g_pool_hits, (LONG)(ULONG_PTR)ctx);
}

static DWORD WINAPI suspended_thread(LPVOID p) {
    (void)p;
    InterlockedIncrement(&g_counter);
    return 9;
}

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);

    /* Events and thread handles. */
    g_ev_go = CreateEventW(NULL, TRUE, FALSE, NULL);
    g_ev_done = CreateEventW(NULL, FALSE, FALSE, NULL);
    check("create_events", g_ev_go && g_ev_done);
    DWORD r = WaitForSingleObject(g_ev_go, 20);
    check_num("unsignaled_event_times_out", r == WAIT_TIMEOUT, r);
    HANDLE t = CreateThread(NULL, 0, waits_for_go, NULL, 0, NULL);
    HANDLE pair[2] = { g_ev_done, t };
    r = WaitForMultipleObjects(2, pair, FALSE, 30);
    check_num("wait_any_times_out", r == WAIT_TIMEOUT, r);
    SetEvent(g_ev_go);
    r = WaitForMultipleObjects(2, pair, TRUE, 5000);
    check_num("wait_all_event_and_thread", r == WAIT_OBJECT_0, r);
    r = WaitForSingleObject(g_ev_done, 0);
    check_num("auto_reset_cleared_by_wait_all", r == WAIT_TIMEOUT, r);
    r = WaitForSingleObject(g_ev_go, 0);
    check_num("manual_reset_stays_set", r == WAIT_OBJECT_0, r);
    DWORD code = 0;
    check_num("thread_exit_code", GetExitCodeThread(t, &code) && code == 42, code);
    ResetEvent(g_ev_go);
    r = WaitForSingleObject(g_ev_go, 0);
    check_num("reset_event", r == WAIT_TIMEOUT, r);
    CloseHandle(t);

    /* Suspended threads start on ResumeThread. */
    g_counter = 0;
    t = CreateThread(NULL, 0, suspended_thread, NULL, CREATE_SUSPENDED, NULL);
    Sleep(30);
    check_num("suspended_thread_waits", g_counter == 0, (unsigned)g_counter);
    GetExitCodeThread(t, &code);
    check_num("suspended_thread_still_active", code == STILL_ACTIVE, code);
    check_num("resume_returns_previous_count", ResumeThread(t) == 1, 0);
    r = WaitForSingleObject(t, 5000);
    check_num("resumed_thread_runs", r == WAIT_OBJECT_0 && g_counter == 1, r);
    CloseHandle(t);

    /* Named events: the second create opens the first. */
    HANDLE n1 = CreateEventA(NULL, TRUE, FALSE, "rosettost-fixture-event");
    HANDLE n2 = CreateEventA(NULL, TRUE, FALSE, "rosettost-fixture-event");
    check_num("named_event_exists", n2 && GetLastError() == ERROR_ALREADY_EXISTS, GetLastError());
    SetEvent(n2);
    check("named_event_shared", WaitForSingleObject(n1, 0) == WAIT_OBJECT_0);
    HANDLE n3 = OpenEventW(EVENT_ALL_ACCESS, FALSE, L"rosettost-fixture-event");
    check("open_event", n3 != NULL);
    SetLastError(0);
    HANDLE wrong = CreateMutexA(NULL, FALSE, "rosettost-fixture-event");
    check_num("name_type_clash", wrong == NULL && GetLastError() == ERROR_INVALID_HANDLE, GetLastError());
    CloseHandle(n1); CloseHandle(n2); CloseHandle(n3);
    SetLastError(0);
    check_num("closed_name_gone", OpenEventA(EVENT_ALL_ACCESS, FALSE, "rosettost-fixture-event") == NULL && GetLastError() == ERROR_FILE_NOT_FOUND, GetLastError());

    /* DuplicateHandle keeps the object alive after the original closes. */
    HANDLE ev = CreateEventW(NULL, TRUE, TRUE, NULL), dup = NULL;
    check("duplicate_event", DuplicateHandle(GetCurrentProcess(), ev, GetCurrentProcess(), &dup, 0, FALSE, DUPLICATE_SAME_ACCESS) && dup && dup != ev);
    CloseHandle(ev);
    check("duplicate_survives_close", WaitForSingleObject(dup, 0) == WAIT_OBJECT_0);
    DWORD hflags = 7;
    check("handle_information", SetHandleInformation(dup, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) && GetHandleInformation(dup, &hflags) && hflags == HANDLE_FLAG_INHERIT);
    CloseHandle(dup);
    check_num("closed_handle_invalid", WaitForSingleObject(dup, 0) == WAIT_FAILED && GetLastError() == ERROR_INVALID_HANDLE, GetLastError());

    /* Mutexes: recursion, ownership, abandonment. */
    g_mutex = CreateMutexW(NULL, TRUE, NULL);
    check("mutex_recursive", WaitForSingleObject(g_mutex, 0) == WAIT_OBJECT_0);
    check("release_twice", ReleaseMutex(g_mutex) && ReleaseMutex(g_mutex));
    SetLastError(0);
    check_num("release_unowned_fails", !ReleaseMutex(g_mutex) && GetLastError() == ERROR_NOT_OWNER, GetLastError());
    t = CreateThread(NULL, 0, holds_mutex_and_exits, NULL, 0, NULL);
    WaitForSingleObject(t, 5000);
    CloseHandle(t);
    r = WaitForSingleObject(g_mutex, 1000);
    check_num("abandoned_mutex", r == WAIT_ABANDONED, r);
    check("abandoned_mutex_now_owned", ReleaseMutex(g_mutex));
    CloseHandle(g_mutex);

    /* Semaphores. */
    g_sem = CreateSemaphoreW(NULL, 1, 3, NULL);
    check("semaphore_take", WaitForSingleObject(g_sem, 0) == WAIT_OBJECT_0);
    check("semaphore_empty", WaitForSingleObject(g_sem, 10) == WAIT_TIMEOUT);
    t = CreateThread(NULL, 0, posts_semaphore_later, NULL, 0, NULL);
    r = WaitForSingleObject(g_sem, 5000);
    check_num("semaphore_released_by_thread", r == WAIT_OBJECT_0, r);
    LONG prev = -1;
    check_num("semaphore_prev_count", ReleaseSemaphore(g_sem, 1, &prev) && prev == 1, (unsigned)prev);
    SetLastError(0);
    check_num("semaphore_over_max", !ReleaseSemaphore(g_sem, 5, NULL) && GetLastError() == ERROR_TOO_MANY_POSTS, GetLastError());
    WaitForSingleObject(t, 5000);
    CloseHandle(t);
    CloseHandle(g_sem);

    /* Waitable timers: relative due time, periodic, and completion routines run by SleepEx. */
    HANDLE tm = CreateWaitableTimerW(NULL, TRUE, NULL);
    LARGE_INTEGER due; due.QuadPart = -50 * 10000LL; /* 50 ms */
    DWORD t0 = GetTickCount();
    check("set_timer", SetWaitableTimer(tm, &due, 0, NULL, NULL, FALSE));
    check("timer_not_yet", WaitForSingleObject(tm, 0) == WAIT_TIMEOUT);
    r = WaitForSingleObject(tm, 5000);
    DWORD elapsed = GetTickCount() - t0;
    check_num("timer_fires", r == WAIT_OBJECT_0 && elapsed >= 40, elapsed);
    check("manual_timer_stays_signaled", WaitForSingleObject(tm, 0) == WAIT_OBJECT_0);
    CloseHandle(tm);
    tm = CreateWaitableTimerExW(NULL, NULL, 0, TIMER_ALL_ACCESS); /* synchronization timer */
    due.QuadPart = -10 * 10000LL;
    SetWaitableTimer(tm, &due, 20, timer_apc, (LPVOID)3, FALSE);
    r = WaitForSingleObject(tm, 5000);
    check_num("periodic_timer_first", r == WAIT_OBJECT_0, r);
    r = WaitForSingleObject(tm, 5000);
    check_num("periodic_timer_again", r == WAIT_OBJECT_0, r);
    r = SleepEx(5000, TRUE);
    check_num("timer_apc_runs_in_sleepex", r == WAIT_IO_COMPLETION && g_timer_apc_hits >= 3, (unsigned)g_timer_apc_hits);
    CancelWaitableTimer(tm);
    CloseHandle(tm);

    /* APCs queued to this thread run only in alertable waits. */
    QueueUserAPC(apc_proc, GetCurrentThread(), 5);
    Sleep(1);
    check_num("apc_waits_for_alertable", g_apc_hits == 0, (unsigned)g_apc_hits);
    HANDLE never = CreateEventW(NULL, TRUE, FALSE, NULL);
    r = WaitForSingleObjectEx(never, 5000, TRUE);
    check_num("apc_runs_in_alertable_wait", r == WAIT_IO_COMPLETION && g_apc_hits == 5, r);
    r = WaitForSingleObjectEx(never, 10, TRUE);
    check_num("alertable_wait_times_out", r == WAIT_TIMEOUT, r);
    CloseHandle(never);

    /* Condition variables with a critical section and with an SRW lock. */
    InitializeCriticalSection(&g_cs);
    InitializeConditionVariable(&g_cv);
    g_ready = 0;
    t = CreateThread(NULL, 0, signals_condition, NULL, 0, NULL);
    EnterCriticalSection(&g_cs);
    BOOL ok = TRUE;
    while (g_ready != 1 && ok) ok = SleepConditionVariableCS(&g_cv, &g_cs, 5000);
    LeaveCriticalSection(&g_cs);
    check("condition_variable_cs", ok && g_ready == 1);
    WaitForSingleObject(t, 5000); CloseHandle(t);
    EnterCriticalSection(&g_cs);
    ok = SleepConditionVariableCS(&g_cv, &g_cs, 20);
    DWORD err = GetLastError();
    LeaveCriticalSection(&g_cs);
    check_num("condition_variable_timeout", !ok && err == ERROR_TIMEOUT, err);
    InitializeSRWLock(&g_srw);
    t = CreateThread(NULL, 0, signals_condition_srw, NULL, 0, NULL);
    AcquireSRWLockShared(&g_srw);
    ok = TRUE;
    while (g_ready != 2 && ok) ok = SleepConditionVariableSRW(&g_cv, &g_srw, 5000, CONDITION_VARIABLE_LOCKMODE_SHARED);
    check("srw_shared_twice", TryAcquireSRWLockShared(&g_srw));
    ReleaseSRWLockShared(&g_srw);
    ReleaseSRWLockShared(&g_srw);
    check("condition_variable_srw", ok && g_ready == 2);
    WaitForSingleObject(t, 5000); CloseHandle(t);
    DeleteCriticalSection(&g_cs);

    /* InitOnce runs the callback once and keeps its context. */
    PVOID ctx = NULL;
    check("init_once_first", InitOnceExecuteOnce(&g_once, once_init, (PVOID)3, &ctx) && ctx == (PVOID)12);
    ctx = NULL;
    check("init_once_second", InitOnceExecuteOnce(&g_once, once_init, (PVOID)9, &ctx) && ctx == (PVOID)12 && g_once_runs == 1);
    BOOL pending = TRUE;
    check("init_once_done", InitOnceBeginInitialize(&g_once, INIT_ONCE_CHECK_ONLY, &pending, &ctx) && !pending);

    /* WaitOnAddress. */
    LONG undesired = 0;
    t = CreateThread(NULL, 0, changes_address, NULL, 0, NULL);
    while (g_addr_value == undesired) WaitOnAddress(&g_addr_value, &undesired, sizeof(LONG), 5000);
    check("wait_on_address", g_addr_value == 5);
    WaitForSingleObject(t, 5000); CloseHandle(t);
    undesired = 5;
    SetLastError(0);
    check_num("wait_on_address_timeout", !WaitOnAddress(&g_addr_value, &undesired, sizeof(LONG), 20) && GetLastError() == ERROR_TIMEOUT, GetLastError());
    undesired = 1;
    check("wait_on_address_differs", WaitOnAddress(&g_addr_value, &undesired, sizeof(LONG), 5000));

    /* Thread pool work. */
    PTP_WORK work = CreateThreadpoolWork(pool_work, (PVOID)2, NULL);
    check("create_pool_work", work != NULL);
    SubmitThreadpoolWork(work);
    SubmitThreadpoolWork(work);
    WaitForThreadpoolWorkCallbacks(work, FALSE);
    check_num("pool_work_ran_twice", g_pool_hits == 4, (unsigned)g_pool_hits);
    CloseThreadpoolWork(work);

    /* Bad arguments. */
    SetLastError(0);
    check_num("wait_none_fails", WaitForMultipleObjects(0, pair, FALSE, 0) == WAIT_FAILED && GetLastError() == ERROR_INVALID_PARAMETER, GetLastError());
    HANDLE same[2] = { g_ev_go, g_ev_go };
    SetLastError(0);
    check_num("wait_all_duplicate_fails", WaitForMultipleObjects(2, same, TRUE, 0) == WAIT_FAILED && GetLastError() == ERROR_INVALID_PARAMETER, GetLastError());
    check("bad_semaphore_args", CreateSemaphoreW(NULL, 5, 2, NULL) == NULL && GetLastError() == ERROR_INVALID_PARAMETER);

    /* Waiting on the read end of a pipe: signaled once data arrives. */
    HANDLE rd, wr;
    CreatePipe(&rd, &wr, NULL, 0);
    check("empty_pipe_not_signaled", WaitForSingleObject(rd, 20) == WAIT_TIMEOUT);
    DWORD w;
    WriteFile(wr, "x", 1, &w, NULL);
    check("pipe_with_data_signaled", WaitForSingleObject(rd, 1000) == WAIT_OBJECT_0);
    CloseHandle(rd); CloseHandle(wr);

    finish("glue_sync");
}
