/* LockFileEx and CloseHandle. The test runs this twice at once: "hold" keeps a lock, "probe"
   checks from a second process that the lock is still there. */
#include "glue_common.h"

static HANDLE open_shared(const char *path, DWORD disposition) {
    return CreateFileA(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, disposition, 0, NULL);
}

static BOOL lock_range(HANDLE h, DWORD flags, DWORD offset, DWORD len_lo, DWORD len_hi) {
    OVERLAPPED ov;
    zero(&ov, sizeof(ov));
    ov.Offset = offset;
    return LockFileEx(h, flags, 0, len_lo, len_hi, &ov);
}

static BOOL unlock_range(HANDLE h, DWORD offset, DWORD len_lo, DWORD len_hi) {
    OVERLAPPED ov;
    zero(&ov, sizeof(ov));
    ov.Offset = offset;
    return UnlockFileEx(h, 0, len_lo, len_hi, &ov);
}

static volatile LONG g_released;
static volatile LONG g_waiter_result = -1;
static volatile LONG g_waiter_saw_release;
static HANDLE g_waiter_handle;

static DWORD WINAPI waiter(LPVOID p) {
    (void)p;
    BOOL ok = lock_range(g_waiter_handle, LOCKFILE_EXCLUSIVE_LOCK, 0, 100, 0);
    g_waiter_saw_release = g_released;
    g_waiter_result = ok ? 1 : (LONG)GetLastError();
    return 0;
}

static void hold(void) {
    HANDLE h1 = open_shared("C:\\db.bin", OPEN_ALWAYS);
    check("hold_lock", lock_range(h1, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 100, 0));
    /* Closing another handle to the same file must not drop h1's lock. */
    HANDLE h2 = open_shared("C:\\db.bin", OPEN_EXISTING);
    check("close_other_handle", CloseHandle(h2));
    /* The closed handle is gone even though its descriptor stays open for h1's lock. */
    char c1;
    DWORD n1 = 0;
    SetLastError(0);
    BOOL rd = ReadFile(h2, &c1, 1, &n1, NULL);
    check_num("closed_handle_unusable", !rd && GetLastError() == ERROR_INVALID_HANDLE, rd ? 1 : GetLastError());
    SetLastError(0);
    BOOL again = CloseHandle(h2);
    check_num("double_close_fails", !again && GetLastError() == ERROR_INVALID_HANDLE, again ? 1 : GetLastError());

    /* Closing a handle whose lock overlaps another handle's releases only the bytes no other
       handle locks: A holds 0-99, B holds 50-149, so after closing A only 0-49 is free. */
    HANDLE a = open_shared("C:\\overlap.bin", OPEN_ALWAYS);
    HANDLE b = open_shared("C:\\overlap.bin", OPEN_EXISTING);
    check("overlap_lock_a", lock_range(a, LOCKFILE_FAIL_IMMEDIATELY, 0, 100, 0));
    check("overlap_lock_b", lock_range(b, LOCKFILE_FAIL_IMMEDIATELY, 50, 100, 0));
    check("overlap_close_a", CloseHandle(a));

    /* The usual whole-file lock passes MAXDWORD for both halves of the length. */
    HANDLE f = open_shared("C:\\whole.bin", OPEN_ALWAYS);
    BOOL whole = lock_range(f, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, MAXDWORD, MAXDWORD);
    check_num("whole_file_lock", whole, whole ? 0 : GetLastError());
    check("whole_file_unlock", unlock_range(f, 0, MAXDWORD, MAXDWORD));
    CloseHandle(f);

    /* Without LOCKFILE_FAIL_IMMEDIATELY, a lock held by another handle in this process is waited for. */
    HANDLE w1 = open_shared("C:\\wait.bin", OPEN_ALWAYS);
    g_waiter_handle = open_shared("C:\\wait.bin", OPEN_EXISTING);
    check("wait_first_lock", lock_range(w1, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 100, 0));
    HANDLE t = CreateThread(NULL, 0, waiter, NULL, 0, NULL);
    Sleep(300);
    g_released = 1;
    unlock_range(w1, 0, 100, 0);
    WaitForSingleObject(t, 5000);
    check_num("blocking_lock_waits", g_waiter_result == 1 && g_waiter_saw_release == 1, (unsigned long long)g_waiter_result);

    put("ready\n");
    /* Keep the lock until the test writes a line or closes stdin. */
    char c;
    DWORD got;
    ReadFile(GetStdHandle(STD_INPUT_HANDLE), &c, 1, &got, NULL);
    finish("glue_locks_hold");
}

static volatile LONG g_blocked_result = -1;
static HANDLE g_probe_handle;

static DWORD WINAPI blocked_locker(LPVOID p) {
    (void)p;
    BOOL ok = lock_range(g_probe_handle, LOCKFILE_EXCLUSIVE_LOCK, 0, 100, 0);
    g_blocked_result = ok ? 1 : (LONG)GetLastError();
    return 0;
}

static void probe(void) {
    g_probe_handle = open_shared("C:\\db.bin", OPEN_EXISTING);
    SetLastError(0);
    BOOL got = lock_range(g_probe_handle, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 100, 0);
    check_num("probe_sees_lock", !got && GetLastError() == ERROR_LOCK_VIOLATION, got ? 1 : GetLastError());
    if (got) unlock_range(g_probe_handle, 0, 100, 0);

    HANDLE ov = open_shared("C:\\overlap.bin", OPEN_EXISTING);
    BOOL freed = lock_range(ov, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 50, 0);
    check_num("overlap_uncovered_bytes_unlocked", freed, freed ? 0 : GetLastError());
    if (freed) unlock_range(ov, 0, 50, 0);
    SetLastError(0);
    BOOL held = lock_range(ov, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 50, 50, 0);
    check_num("overlap_covered_bytes_stay_locked", !held && GetLastError() == ERROR_LOCK_VIOLATION, held ? 1 : GetLastError());
    if (held) unlock_range(ov, 50, 50, 0);
    CloseHandle(ov);

    /* A thread waiting for another process's lock must not stall CloseHandle on other threads. */
    HANDLE t = CreateThread(NULL, 0, blocked_locker, NULL, 0, NULL);
    Sleep(300);
    ULONGLONG t0 = GetTickCount64();
    HANDLE o = CreateFileA("C:\\other.bin", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    CloseHandle(o);
    ULONGLONG ms = GetTickCount64() - t0;
    check_num("close_not_blocked", ms < 1000, ms);
    put("probe_checked\n");
    /* The test now ends the holder, which releases the lock to the waiting thread. */
    WaitForSingleObject(t, 10000);
    check_num("blocking_lock_acquired", g_blocked_result == 1, (unsigned long long)g_blocked_result);
    finish("glue_locks_probe");
}

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (contains(GetCommandLineA(), " probe")) probe();
    hold();
}
