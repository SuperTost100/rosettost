/* A program that starts itself, the way busybox-w32 runs pipelines and $(...): CreateProcess
   and _spawnv of its own .exe path run the translated program again. The child gets the
   argv[0] its parent chose, an inheritable file mapping at the same handle value (busybox
   passes its shell state that way), and an inheritable pipe as its standard output. _spawnv
   joins its arguments into one command line without quoting, as msvcrt does, and returns a
   kernel32 process handle. */
#include <windows.h>
#include <process.h>
#include <io.h>
#include "crt_common.h"

static int child_main(int argc, char **argv) {
    /* argv: <argv0> map <handle> | <argv0> quiet | argv0 args... */
    if (argc == 2 && strcmp(argv[1], "quiet") == 0) return 9;
    if (argc == 3 && strcmp(argv[1], "leak") == 0) {
        /* A handle the parent did not make inheritable must not reach this process. */
        HANDLE h = (HANDLE)(ULONG_PTR)strtoull(argv[2], NULL, 16);
        DWORD n = 0;
        WriteFile(h, "LEAK", 4, &n, NULL);
        return 0;
    }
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
    if (argc == 3 && strcmp(argv[1], "openexec") == 0) {
        /* An executable view of a named section another process made: 9 when it maps, 4 when
           the section refuses it with ERROR_ACCESS_DENIED. */
        HANDLE h = OpenFileMappingA(FILE_MAP_READ | FILE_MAP_EXECUTE, FALSE, argv[2]);
        void *view = h ? MapViewOfFile(h, FILE_MAP_READ | FILE_MAP_EXECUTE, 0, 0, 0) : NULL;
        DWORD err = GetLastError();
        if (view) UnmapViewOfFile(view);
        if (h) CloseHandle(h);
        return view ? 9 : err == ERROR_ACCESS_DENIED ? 4 : 3;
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

    /* 1b. A non-inheritable file handle stays out of a child started with bInheritHandles. */
    HANDLE secret = CreateFileA("secret.txt", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    flags = 1;
    check("file_handle_not_inheritable", secret != INVALID_HANDLE_VALUE && GetHandleInformation(secret, &flags) && !(flags & HANDLE_FLAG_INHERIT));
    sprintf(cmd, "kid leak %llx", (unsigned long long)(ULONG_PTR)secret);
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    started = CreateProcessA(self, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi);
    if (started) { WaitForSingleObject(pi.hProcess, INFINITE); CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
    CloseHandle(secret);
    WIN32_FILE_ATTRIBUTE_DATA fad;
    check("non_inheritable_file_stays_out", started && GetFileAttributesExA("secret.txt", GetFileExInfoStandard, &fad) && fad.nFileSizeLow == 0);

    /* 1c. OpenFileMapping with bInheritHandle hands its handle to a child. */
    HANDLE named = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 4096, "rt_self_spawn_named");
    char *nview = (char *)MapViewOfFile(named, FILE_MAP_WRITE, 0, 0, 0);
    if (nview) strcpy(nview, "named-ok");
    HANDLE opened = OpenFileMappingA(FILE_MAP_ALL_ACCESS, TRUE, "rt_self_spawn_named");
    check("open_mapping_inheritable", opened && GetHandleInformation(opened, &flags) && (flags & HANDLE_FLAG_INHERIT));
    sprintf(cmd, "kid map %llx", (unsigned long long)(ULONG_PTR)opened);
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    code = 0;
    started = CreateProcessA(self, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi);
    if (started) { WaitForSingleObject(pi.hProcess, INFINITE); GetExitCodeProcess(pi.hProcess, &code); CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
    check_int("opened_mapping_reaches_child", code, 7);
    check_str("child_wrote_opened_mapping", nview ? nview : "", "written-by-child");

    /* 1d. PROC_THREAD_ATTRIBUTE_HANDLE_LIST: an inheritable handle left off the list stays out. */
    SIZE_T asz = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &asz);
    static char attr_buf[256];
    LPPROC_THREAD_ATTRIBUTE_LIST attrs = (LPPROC_THREAD_ATTRIBUTE_LIST)attr_buf;
    HANDLE listed[1] = { GetStdHandle(STD_OUTPUT_HANDLE) };
    BOOL attr_ok = asz <= sizeof(attr_buf) && InitializeProcThreadAttributeList(attrs, 1, 0, &asz)
                   && UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, listed, sizeof(listed), NULL, NULL);
    check("handle_list_built", attr_ok);
    HANDLE hl_map = CreateFileMappingA(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, 4096, NULL);
    sprintf(cmd, "kid map %llx", (unsigned long long)(ULONG_PTR)hl_map);
    STARTUPINFOEXA six;
    memset(&six, 0, sizeof(six));
    six.StartupInfo.cb = sizeof(six);
    six.lpAttributeList = attrs;
    code = 0;
    started = attr_ok && CreateProcessA(self, cmd, NULL, NULL, TRUE, EXTENDED_STARTUPINFO_PRESENT, NULL, NULL, &six.StartupInfo, &pi);
    if (started) { WaitForSingleObject(pi.hProcess, INFINITE); GetExitCodeProcess(pi.hProcess, &code); CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
    check_int("handle_list_keeps_mapping_out", code, 3);
    CloseHandle(hl_map);
    if (nview) UnmapViewOfFile(nview);
    CloseHandle(opened);
    CloseHandle(named);

    /* 1e. A named section opened by name in another process keeps its creator's protection:
       FILE_MAP_EXECUTE maps a view of a PAGE_EXECUTE_READWRITE section and not of a
       PAGE_READWRITE one. */
    HANDLE xsec = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_EXECUTE_READWRITE, 0, 4096, "rt_self_spawn_exec");
    HANDLE dsec = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 4096, "rt_self_spawn_data");
    const char *names[2] = { "rt_self_spawn_exec", "rt_self_spawn_data" };
    DWORD codes[2] = { 0, 0 };
    for (int k = 0; k < 2; k++) {
        sprintf(cmd, "kid openexec %s", names[k]);
        memset(&si, 0, sizeof(si));
        si.cb = sizeof(si);
        started = CreateProcessA(self, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi);
        if (started) { WaitForSingleObject(pi.hProcess, INFINITE); GetExitCodeProcess(pi.hProcess, &codes[k]); CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
    }
    check_int("opened_exec_section_maps_exec_view", codes[0], 9);
    check_int("opened_data_section_refuses_exec_view", codes[1], 4);
    CloseHandle(xsec);
    CloseHandle(dsec);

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

    /* 2b. A parent that closed its standard input can still start a child. */
    _close(0);
    const char *quiet[] = { "kid", "quiet", NULL };
    check_int("spawnv_with_stdin_closed", _spawnv(_P_WAIT, self, quiet), 9);

    /* 3. A Windows program that is not this one still fails as on a Mac. */
    errno = 0;
    check("spawn_other_exe_fails", _spawnl(_P_WAIT, "C:\\no\\such\\program.exe", "x", NULL) == -1 && errno == ENOENT);

    fputs(g_fails ? "crt_self_spawn=fail\n" : "crt_self_spawn=ok\n", stdout);
    return g_fails ? 1 : 0;
}
