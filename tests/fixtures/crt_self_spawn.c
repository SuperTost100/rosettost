/* A program that starts itself, the way busybox-w32 runs pipelines and $(...): CreateProcess
   and _spawnv of its own .exe path run the translated program again. The child gets the
   argv[0] its parent chose, an inheritable file mapping at the same handle value (busybox
   passes its shell state that way), and an inheritable pipe as its standard output. _spawnv
   joins its arguments into one command line without quoting, as msvcrt does, and returns a
   kernel32 process handle. */
#include <windows.h>
#include <process.h>
#include "crt_common.h"

static int child_main(int argc, char **argv) {
    /* argv: <argv0> map <handle> | argv0 args... */
    if (argc == 3 && strcmp(argv[1], "map") == 0) {
        HANDLE h = (HANDLE)(ULONG_PTR)strtoull(argv[2], NULL, 16);
        char *view = (char *)MapViewOfFile(h, FILE_MAP_WRITE, 0, 0, 0);
        if (!view) { printf("child: no view (%lu)\n", GetLastError()); return 3; }
        printf("child argv0=%s mapped=%s\n", argv[0], view);
        strcpy(view, "written-by-child");
        UnmapViewOfFile(view);
        fflush(stdout);
        return 7;
    }
    printf("child argc=%d", argc);
    for (int i = 1; i < argc; i++) printf(" [%s]", argv[i]);
    printf("\n");
    fflush(stdout);
    return 5;
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "parent") != 0) return child_main(argc, argv);

    char self[MAX_PATH];
    GetModuleFileNameA(NULL, self, sizeof(self));

    /* 1. CreateProcess of this program with an inheritable mapping and pipe. */
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    HANDLE map = CreateFileMappingA(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, 4096, NULL);
    char *view = (char *)MapViewOfFile(map, FILE_MAP_WRITE, 0, 0, 0);
    check("mapping", map != NULL && view != NULL);
    strcpy(view, "shared-ok");
    DWORD flags = 0;
    check("mapping_inheritable", GetHandleInformation(map, &flags) && (flags & HANDLE_FLAG_INHERIT));
    HANDLE rd, wr;
    check("pipe", CreatePipe(&rd, &wr, &sa, 0));
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    char cmd[512];
    sprintf(cmd, "kid map %llx", (unsigned long long)(ULONG_PTR)map);
    STARTUPINFOA si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = wr;
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi;
    BOOL started = CreateProcessA(self, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi);
    check("CreateProcess_self", started);
    CloseHandle(wr);
    char out[256] = "";
    DWORD got = 0, n;
    while (got < sizeof(out) - 1 && ReadFile(rd, out + got, sizeof(out) - 1 - got, &n, NULL) && n) got += n;
    out[got] = 0;
    CloseHandle(rd);
    DWORD code = 0;
    if (started) {
        WaitForSingleObject(pi.hProcess, INFINITE);
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    check_str("child_saw_argv0_and_mapping", out, "child argv0=kid mapped=shared-ok\n");
    check_int("child_exit_code", code, 7);
    check_str("child_wrote_mapping", view, "written-by-child");
    UnmapViewOfFile(view);
    CloseHandle(map);

    /* 2. _spawnv: arguments joined with spaces, split again by the child; a process handle. */
    fflush(stdout);
    const char *args[] = { "kid", "a b", "c", NULL };
    intptr_t h = _spawnv(_P_NOWAIT, self, args);
    check("spawnv_nowait", h != -1);
    DWORD wait = WaitForSingleObject((HANDLE)h, 10000);
    check_int("spawnv_handle_waits", wait, WAIT_OBJECT_0);
    code = 0;
    check("spawnv_handle_exit_code", GetExitCodeProcess((HANDLE)h, &code) && code == 5);
    int status = -1;
    check("cwait", _cwait(&status, h, 0) == h && status == 5);
    fflush(stdout);
    intptr_t rc = _spawnv(_P_WAIT, self, args);
    check_int("spawnv_wait_exit_code", rc, 5);

    /* 3. A Windows program that is not this one still fails as on a Mac. */
    errno = 0;
    check("spawn_other_exe_fails", _spawnl(_P_WAIT, "C:\\no\\such\\program.exe", "x", NULL) == -1 && errno == ENOENT);

    fputs(g_fails ? "crt_self_spawn=fail\n" : "crt_self_spawn=ok\n", stdout);
    return g_fails ? 1 : 0;
}
