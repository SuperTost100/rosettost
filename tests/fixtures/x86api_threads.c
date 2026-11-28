/* Threads and synchronization in a 32-bit app: CreateThread and _beginthreadex threads on their
 * own stacks, critical sections under contention, interlocked counters, events, semaphores,
 * WaitForMultipleObjects, exit codes (return, ExitThread, _endthreadex), TlsAlloc slots, and a
 * per-thread errno. Prints one line per check. */
#include <errno.h>
#include <process.h>
#include <stdio.h>
#include <windows.h>

#define WORKERS 4
#define ROUNDS 20000

static CRITICAL_SECTION g_cs;
static volatile LONG g_locked_sum, g_atomic_sum;
static HANDLE g_go, g_sem;
static DWORD g_tls;
static volatile LONG g_tls_ok, g_errno_ok, g_sem_taken;

static DWORD WINAPI worker(void *param) {
    DWORD id = (DWORD)(UINT_PTR)param;
    WaitForSingleObject(g_go, INFINITE);
    TlsSetValue(g_tls, (void *)(UINT_PTR)(id * 100));
    errno = (int)id;
    volatile char deep[16384]; /* the guest stack is big enough for real frames */
    deep[0] = (char)id;
    deep[sizeof(deep) - 1] = deep[0];
    for (int i = 0; i < ROUNDS; i++) {
        EnterCriticalSection(&g_cs);
        g_locked_sum++;
        LeaveCriticalSection(&g_cs);
        InterlockedIncrement(&g_atomic_sum);
    }
    if (WaitForSingleObject(g_sem, 5000) == WAIT_OBJECT_0) InterlockedIncrement(&g_sem_taken);
    Sleep(1);
    if ((UINT_PTR)TlsGetValue(g_tls) == id * 100 && deep[sizeof(deep) - 1] == (char)id) InterlockedIncrement(&g_tls_ok);
    if (errno == (int)id) InterlockedIncrement(&g_errno_ok);
    if (id == 2) ExitThread(77);
    return id + 10;
}

static unsigned __stdcall crt_worker(void *param) {
    if ((UINT_PTR)param == 1) _endthreadex(55);
    return 66;
}

int main(void) {
    InitializeCriticalSection(&g_cs);
    g_go = CreateEventA(NULL, TRUE, FALSE, NULL);
    g_sem = CreateSemaphoreW(NULL, 0, WORKERS, NULL);
    g_tls = TlsAlloc();
    TlsSetValue(g_tls, (void *)7);
    errno = 0;
    HANDLE th[WORKERS];
    DWORD tids[WORKERS];
    for (int i = 0; i < WORKERS; i++) th[i] = CreateThread(NULL, 0, worker, (void *)(UINT_PTR)(i + 1), 0, &tids[i]);
    printf("timeout=%d\n", WaitForMultipleObjects(WORKERS, th, TRUE, 50) == WAIT_TIMEOUT);
    SetEvent(g_go);
    LONG prev = 0;
    ReleaseSemaphore(g_sem, WORKERS, &prev);
    DWORD w = WaitForMultipleObjects(WORKERS, th, TRUE, 30000);
    printf("waitall=%d prev=%ld\n", w == WAIT_OBJECT_0, prev);
    for (int i = 0; i < WORKERS; i++) {
        DWORD code = 0;
        GetExitCodeThread(th[i], &code);
        printf("thread%d exit=%lu distinct_tid=%d\n", i + 1, code, tids[i] != GetCurrentThreadId());
        CloseHandle(th[i]);
    }
    printf("locked=%ld atomic=%ld sem=%ld tls=%ld errno=%ld\n", g_locked_sum, g_atomic_sum, g_sem_taken,
           g_tls_ok, g_errno_ok);
    printf("main tls=%d errno=%d\n", (int)(UINT_PTR)TlsGetValue(g_tls), errno);

    HANDLE c1 = (HANDLE)_beginthreadex(NULL, 0, crt_worker, (void *)1, 0, NULL);
    HANDLE c2 = (HANDLE)_beginthreadex(NULL, 0, crt_worker, (void *)2, 0, NULL);
    HANDLE cs[2] = {c1, c2};
    WaitForMultipleObjects(2, cs, TRUE, INFINITE);
    DWORD e1 = 0, e2 = 0;
    GetExitCodeThread(c1, &e1);
    GetExitCodeThread(c2, &e2);
    printf("beginthreadex=%lu %lu\n", e1, e2);
    CloseHandle(c1);
    CloseHandle(c2);

    HANDLE ev = CreateEventW(NULL, FALSE, TRUE, NULL);
    int first = WaitForSingleObject(ev, 0) == WAIT_OBJECT_0;
    int second = WaitForSingleObject(ev, 0) == WAIT_TIMEOUT;
    printf("autoreset=%d %d\n", first, second);
    HANDLE mx = CreateMutexA(NULL, TRUE, NULL);
    printf("mutex=%d\n", ReleaseMutex(mx) && WaitForSingleObject(mx, 0) == WAIT_OBJECT_0);
    DeleteCriticalSection(&g_cs);
    TlsFree(g_tls);
    printf("threads=ok\n");
    return 0;
}
