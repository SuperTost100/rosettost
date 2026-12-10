/* msvcrt process start and end: argv and the __argc/__argv data exports, the CRT environment
   (case-insensitive names, _putenv), atexit/_onexit order, exit codes, errno, signal/raise,
   _beginthreadex/_beginthread, and setjmp/longjmp across nested frames.
   The harness runs it as: crt_startup_win64 one "two words" with CRT_TEST_VAR=value1.
   With "dead-longjmp" as the only argument it longjmps into a function that has returned,
   which must stop the process with a clear message. */
#include "crt_common.h"
#include <setjmp.h>
#include <signal.h>
#include <process.h>
#include <windows.h>

static void at1(void) { fputs("atexit 1\n", stdout); }
static void at2(void) { fputs("atexit 2\n", stdout); }
static int on3(void) { fputs("onexit 3\n", stdout); return 0; }

static volatile int g_sig;
static void on_sigint(int s) { g_sig = s; }

static volatile LONG g_thread_value;
static unsigned __stdcall thread_ex(void *arg) {
    g_thread_value = (LONG)(intptr_t)arg;
    return 7;
}
static volatile LONG g_plain_thread_done, g_plain_thread_go;
static void thread_plain(void *arg) {
    (void)arg;
    while (!g_plain_thread_go) Sleep(1);
    InterlockedExchange(&g_plain_thread_done, 1);
}

static void on_sigabrt(int s) {
    (void)s;
    fputs("sigabrt handler ran\n", stdout);
    fflush(stdout);
}
static volatile DWORD g_sigint_thread;
static void on_ctrl_c(int s) {
    (void)s;
    g_sigint_thread = GetCurrentThreadId();
}

static jmp_buf g_jb;
static int g_depth;
__attribute__((noinline)) static void dive(int n) {
    g_depth = n;
    if (n == 4) longjmp(g_jb, 42);
    dive(n + 1);
    fputs("FAIL longjmp returned to a skipped frame\n", stdout);
}
/* A second, inner setjmp in a deeper frame; jumping to the outer one forgets it. */
static jmp_buf g_inner;
__attribute__((noinline)) static int nested(void) {
    if (setjmp(g_inner) == 0) {
        dive(1);
        return -1;
    }
    return 1;
}

static jmp_buf g_dead;
__attribute__((noinline)) static int set_and_return(void) { return setjmp(g_dead); }

int main(int argc, char **argv) {
    if (argc == 2 && strcmp(argv[1], "abort") == 0) {
        /* abort() calls the guest's SIGABRT handler, then exits with code 3. */
        signal(SIGABRT, on_sigabrt);
        abort();
    }
    if (argc == 2 && strcmp(argv[1], "execvpe") == 0) {
        /* _execvpe searches PATH and still uses the environment it was given. msvcrt joins the
           arguments with spaces and doesn't quote them, so an argument with a space carries its
           own quotes, as on Windows. */
        const char *args[] = { "sh", "-c", "\"echo env=$CRT_ENV\"", NULL };
        const char *env[] = { "CRT_ENV=from-envp", NULL };
        fflush(stdout);
        _execvpe("sh", args, env);
        fputs("FAIL _execvpe returned\n", stdout);
        return 1;
    }
    if (argc == 2 && strcmp(argv[1], "path") == 0) {
        /* The CRT's environment has PATH in Windows form; a native child gets the host form of
           the PATH the program set, and _spawnlp finds the native "sh" as "sh.exe". */
        printf("crt=%s\n", getenv("PATH"));
        printf("wide=%ls\n", _wgetenv(L"PATH"));
        printf("pathext=%s\n", getenv("PATHEXT"));
        _putenv("PATH=C:\\bin;C:\\usr\\bin");
        printf("set=%s\n", getenv("PATH"));
        fflush(stdout);
        intptr_t rc = _spawnlp(_P_WAIT, "sh.exe", "sh", "-c", "\"echo child=$PATH\"", NULL);
        printf("rc=%d\n", (int)rc);
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "job") == 0) {
        /* A child started with _spawnlp joins the job its parent is in. */
        HANDLE job = CreateJobObjectW(NULL, NULL);
        AssignProcessToJobObject(job, GetCurrentProcess());
        intptr_t h = _spawnlp(_P_NOWAIT, "sh", "sh", "-c", "\"exit 0\"", NULL);
        BOOL in = FALSE;
        printf("in_job=%d\n", h != -1 && IsProcessInJob((HANDLE)h, job, &in) && in);
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "ctrl-c") == 0) {
        /* A host SIGINT runs the handler on its own thread, as Windows runs Ctrl+C handlers. */
        DWORD main_thread = GetCurrentThreadId();
        signal(SIGINT, on_ctrl_c);
        fputs("ready\n", stdout);
        fflush(stdout);
        for (int i = 0; i < 1000 && !g_sigint_thread; i++) Sleep(10);
        fputs(g_sigint_thread && g_sigint_thread != main_thread ? "handler ran on another thread\n" : "FAIL handler\n", stdout);
        fflush(stdout);
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "dead-longjmp") == 0) {
        set_and_return();
        fputs("calling longjmp into a returned frame\n", stdout);
        fflush(stdout);
        longjmp(g_dead, 1);
        fputs("FAIL longjmp returned\n", stdout);
        return 0;
    }

    check_int("argc", argc, 3);
    check_str("argv[1]", argv[1], "one");
    check_str("argv[2]", argv[2], "two words");
    check("argv[0] is a Windows path", argv[0][1] == ':' && argv[0][2] == '\\');
    check("argv ends with NULL", argv[3] == NULL);
    check_int("__argc data export", __argc, 3);
    check_str("__argv data export", __argv[2], "two words");

    check_str("getenv", getenv("CRT_TEST_VAR"), "value1");
    check_str("getenv ignores case", getenv("crt_test_var"), "value1");
    check("getenv missing", getenv("CRT_NOT_SET_ANYWHERE") == NULL);
    check_int("_putenv", _putenv("CRT_NEW=abc"), 0);
    check_str("getenv after _putenv", getenv("CRT_NEW"), "abc");
    {
        int found = 0;
        for (char **e = _environ; *e; e++) if (strcmp(*e, "CRT_NEW=abc") == 0) found = 1;
        check("_environ has the new variable", found);
    }
    check_int("_putenv removes", _putenv("CRT_NEW="), 0);
    check("getenv after removal", getenv("CRT_NEW") == NULL);
    check("_wgetenv", _wgetenv(L"CRT_TEST_VAR") && wsame(_wgetenv(L"CRT_TEST_VAR"), L"value1"));
    {
        char small[4], big[16];
        size_t need = 0;
        check_int("getenv_s too small", getenv_s(&need, small, sizeof(small), "CRT_TEST_VAR"), ERANGE);
        check_int("getenv_s reports the size", (long long)need, 7);
        check_int("getenv_s", getenv_s(&need, big, sizeof(big), "CRT_TEST_VAR"), 0);
        check_str("getenv_s value", big, "value1");
    }

    errno = 0;
    fopen("definitely-missing-file", "r");
    check_int("errno after a failed fopen", errno, ENOENT);
    check("_errno is per thread storage", _errno() == _errno());

    check("signal returns SIG_DFL first", signal(SIGINT, on_sigint) == SIG_DFL);
    check_int("raise", raise(SIGINT), 0);
    check_int("the handler ran", g_sig, SIGINT);
    check("the handler was reset to SIG_DFL", signal(SIGINT, SIG_IGN) == SIG_DFL);
    check_int("raise of an ignored signal", raise(SIGINT), 0);
    check("signal rejects unknown numbers", signal(99, SIG_IGN) == SIG_ERR && errno == EINVAL);

    unsigned tid = 0;
    HANDLE h = (HANDLE)_beginthreadex(NULL, 0, thread_ex, (void *)(intptr_t)1234, 0, &tid);
    check("_beginthreadex", h != NULL && tid != 0);
    if (h) {
        check_int("wait for the thread", WaitForSingleObject(h, 10000), 0);
        DWORD code = 0;
        CloseHandle(h);
        (void)code;
    }
    check_int("the thread ran", g_thread_value, 1234);
    /* CREATE_SUSPENDED holds the thread until ResumeThread. */
    g_thread_value = 0;
    h = (HANDLE)_beginthreadex(NULL, 0, thread_ex, (void *)(intptr_t)5678, CREATE_SUSPENDED, &tid);
    check("_beginthreadex CREATE_SUSPENDED", h != NULL);
    if (h) {
        check_int("a suspended thread does not run", WaitForSingleObject(h, 200), WAIT_TIMEOUT);
        check_int("nor reach its start routine", g_thread_value, 0);
        check_int("ResumeThread", ResumeThread(h), 1);
        check_int("the resumed thread ends", WaitForSingleObject(h, 10000), 0);
        CloseHandle(h);
    }
    check_int("the resumed thread ran", g_thread_value, 5678);
    uintptr_t ph = _beginthread(thread_plain, 0, NULL);
    check("_beginthread", ph != (uintptr_t)-1);
    /* The handle stays valid while the thread runs. */
    check_int("_beginthread handle is valid while the thread runs", WaitForSingleObject((HANDLE)ph, 0), WAIT_TIMEOUT);
    g_plain_thread_go = 1;
    for (int i = 0; i < 1000 && !g_plain_thread_done; i++) Sleep(5);
    check_int("the plain thread ran", g_plain_thread_done, 1);

    volatile int rounds = 0;
    int r = setjmp(g_jb);
    rounds++;
    if (r == 0) {
        nested();
        fputs("FAIL nested returned\n", stdout);
    }
    check_int("setjmp returns the longjmp value", r, 42);
    check_int("longjmp unwound the nested frames", g_depth, 4);
    check_int("setjmp point reached twice", rounds, 2);
    if (setjmp(g_jb) == 0) longjmp(g_jb, 0);
    else check("longjmp(0) returns 1", 1);

    atexit(at1);
    _onexit(on3);
    atexit(at2);
    fputs("main done\n", stdout);
    finish("crt_startup");
    exit(7);
}
