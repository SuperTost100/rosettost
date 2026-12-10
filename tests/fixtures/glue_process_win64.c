/* Child processes and pipes: CreateProcess of native programs with Windows quoting, pipes for
   standard handles, exit codes, TerminateProcess, OpenProcess, process times, Toolhelp
   snapshots and named pipes. */
#include "glue_common.h"
#include <tlhelp32.h>

static HANDLE g_out_rd, g_out_wr;

/* Read a child's whole output from a pipe until it reports ERROR_BROKEN_PIPE. */
static DWORD read_all(HANDLE rd, char *buf, DWORD cap, DWORD *last_error) {
    DWORD total = 0, got = 0;
    for (;;) {
        if (total + 1 >= cap) break;
        if (!ReadFile(rd, buf + total, cap - 1 - total, &got, NULL)) { *last_error = GetLastError(); break; }
        total += got;
    }
    buf[total] = 0;
    return total;
}

/* Run cmd with stdout (and stderr) on a pipe; returns its exit code and output. */
static DWORD run(const char *cmd, char *out, DWORD cap, DWORD *broken) {
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    HANDLE rd, wr;
    CreatePipe(&rd, &wr, &sa, 0);
    STARTUPINFOA si; zero(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = NULL; si.hStdOutput = wr; si.hStdError = wr;
    PROCESS_INFORMATION pi;
    char line[512]; DWORD i = 0; while (cmd[i] && i < 511) { line[i] = cmd[i]; i++; } line[i] = 0;
    if (!CreateProcessA(NULL, line, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
        DWORD e = GetLastError(); CloseHandle(rd); CloseHandle(wr); out[0] = 0; return 0x80000000u | e;
    }
    CloseHandle(wr);
    *broken = 0;
    read_all(rd, out, cap, broken);
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, 10000);
    DWORD code = 99;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return code;
}

static DWORD WINAPI pipe_server(LPVOID p) {
    HANDLE srv = (HANDLE)p;
    char buf[64]; DWORD got = 0, w = 0;
    if (!ConnectNamedPipe(srv, NULL) && GetLastError() != ERROR_PIPE_CONNECTED) return 1;
    if (!ReadFile(srv, buf, sizeof(buf), &got, NULL)) return 2;
    WriteFile(srv, "pong:", 5, &w, NULL);
    WriteFile(srv, buf, got, &w, NULL);
    FlushFileBuffers(srv);
    DisconnectNamedPipe(srv);
    return 0;
}

/* A worker's first activation, before the main thread has any. */
static ULONG_PTR g_worker_cookie;
static DWORD WINAPI actctx_worker(LPVOID p) {
    (void)p;
    ACTIVATION_CONTEXT_BASIC_INFORMATION bi;
    SIZE_T need = 0;
    zero(&bi, sizeof bi);
    if (QueryActCtxW(QUERY_ACTCTX_FLAG_ACTCTX_IS_HMODULE, (HANDLE)GetModuleHandleW(NULL), NULL, ActivationContextBasicInformation, &bi, sizeof bi, &need) &&
        ActivateActCtx(bi.hActCtx, &g_worker_cookie))
        DeactivateActCtx(0, g_worker_cookie);
    return 0;
}

/* Activation contexts, as the SDK's ISOLATION_AWARE_ENABLED wrappers use them: the module's
   context from QueryActCtxW, activation and deactivation by cookie, contexts from a manifest. */
static void activation_contexts(void) {
    ACTIVATION_CONTEXT_BASIC_INFORMATION bi;
    SIZE_T need = 0;
    zero(&bi, sizeof bi);
    check("query_module_actctx", QueryActCtxW(QUERY_ACTCTX_FLAG_ACTCTX_IS_ADDRESS | QUERY_ACTCTX_FLAG_NO_ADDREF, (HANDLE)GetModuleHandleW(NULL), NULL,
                                              ActivationContextBasicInformation, &bi, sizeof bi, &need) &&
                                     bi.hActCtx != NULL && need == sizeof bi);
    SetLastError(0);
    check_num("query_actctx_small_buffer", !QueryActCtxW(QUERY_ACTCTX_FLAG_USE_ACTIVE_ACTCTX, NULL, NULL, ActivationContextBasicInformation, &bi, 4, &need) &&
              GetLastError() == ERROR_INSUFFICIENT_BUFFER && need == sizeof bi, GetLastError());
    HANDLE cur = (HANDLE)1;
    check("no_active_actctx", GetCurrentActCtx(&cur) && cur == NULL);
    HANDLE w = CreateThread(NULL, 0, actctx_worker, NULL, 0, NULL);
    check("actctx_worker", w && WaitForSingleObject(w, 5000) == WAIT_OBJECT_0 && g_worker_cookie != 0);
    if (w) CloseHandle(w);
    ULONG_PTR cookie = 0, cookie2 = 0;
    check("activate_actctx", ActivateActCtx(bi.hActCtx, &cookie) && cookie != 0 && GetCurrentActCtx(&cur) && cur == bi.hActCtx);
    check("cookies_unique_across_threads", cookie != g_worker_cookie);
    zero(&bi, sizeof bi);
    check("query_active_actctx", QueryActCtxW(QUERY_ACTCTX_FLAG_USE_ACTIVE_ACTCTX, NULL, NULL, ActivationContextBasicInformation, &bi, sizeof bi, NULL) && bi.hActCtx == cur);
    check("activate_nested", ActivateActCtx(cur, &cookie2) && cookie2 != cookie);
    check("deactivate_actctx", DeactivateActCtx(0, cookie2) && DeactivateActCtx(0, cookie) && GetCurrentActCtx(&cur) && cur == NULL);
    /* a manifest that isn't there; one that is */
    ACTCTXW ac;
    zero(&ac, sizeof ac);
    ac.cbSize = sizeof ac;
    ac.lpSource = L"C:\\no\\such\\app.manifest";
    SetLastError(0);
    HANDLE missing = CreateActCtxW(&ac);
    check_num("create_actctx_missing_file", missing == INVALID_HANDLE_VALUE && GetLastError() == ERROR_FILE_NOT_FOUND, GetLastError());
    HANDLE mf = CreateFileA("app.manifest", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD wr;
    static const char manifest[] = "<?xml version=\"1.0\"?><assembly xmlns=\"urn:schemas-microsoft-com:asm.v1\" manifestVersion=\"1.0\"/>";
    WriteFile(mf, manifest, sizeof manifest - 1, &wr, NULL);
    CloseHandle(mf);
    ac.lpSource = L"app.manifest";
    HANDLE made = CreateActCtxW(&ac);
    check("create_actctx", made != INVALID_HANDLE_VALUE && made != NULL && ActivateActCtx(made, &cookie) && DeactivateActCtx(0, cookie));
    /* Contexts end in reverse order: an outer cookie ends the inner ones only when forced.
       (Windows raises STATUS_SXS_EARLY_DEACTIVATION for the unforced call; this returns FALSE.) */
    HANDLE module_ctx = bi.hActCtx;
    check("activate_two", ActivateActCtx(module_ctx, &cookie) && ActivateActCtx(made, &cookie2));
    SetLastError(0);
    check_num("deactivate_outer_unforced", !DeactivateActCtx(0, cookie) && GetLastError() == ERROR_SXS_EARLY_DEACTIVATION && GetCurrentActCtx(&cur) && cur == made, GetLastError());
    SetLastError(0);
    check_num("deactivate_top_forced", !DeactivateActCtx(DEACTIVATE_ACTCTX_FLAG_FORCE_EARLY_DEACTIVATION, cookie2) && GetLastError() == ERROR_INVALID_PARAMETER &&
              GetCurrentActCtx(&cur) && cur == made, GetLastError());
    check("deactivate_outer_forced", DeactivateActCtx(DEACTIVATE_ACTCTX_FLAG_FORCE_EARLY_DEACTIVATION, cookie) && GetCurrentActCtx(&cur) && cur == NULL);
    if (made != INVALID_HANDLE_VALUE) ReleaseActCtx(made);
    /* a module query needs a loaded module */
    char on_stack = 0;
    check("query_actctx_stack_address", !QueryActCtxW(QUERY_ACTCTX_FLAG_ACTCTX_IS_ADDRESS, (HANDLE)&on_stack, NULL, ActivationContextBasicInformation, &bi, sizeof bi, &need));
    check("query_actctx_null_module", !QueryActCtxW(QUERY_ACTCTX_FLAG_ACTCTX_IS_HMODULE, NULL, NULL, ActivationContextBasicInformation, &bi, sizeof bi, &need));
    check("query_actctx_module", QueryActCtxW(QUERY_ACTCTX_FLAG_ACTCTX_IS_HMODULE, (HANDLE)GetModuleHandleW(NULL), NULL, ActivationContextBasicInformation, &bi, sizeof bi, &need) &&
                                     bi.hActCtx == module_ctx);
    /* no assembly redirects a DLL here */
    ACTCTX_SECTION_KEYED_DATA kd;
    zero(&kd, sizeof kd);
    kd.cbSize = sizeof kd;
    SetLastError(0);
    check_num("find_actctx_section_string", !FindActCtxSectionStringW(0, NULL, ACTIVATION_CONTEXT_SECTION_DLL_REDIRECTION, L"comctl32.dll", &kd) &&
              GetLastError() == ERROR_SXS_KEY_NOT_FOUND, GetLastError());
}

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    activation_contexts();
    char out[512];
    DWORD broken = 0;

    DWORD code = run("/bin/echo hello world", out, sizeof(out), &broken);
    check_num("echo_exit_code", code == 0, code);
    check("echo_output", seq(out, "hello world\n"));
    check_num("pipe_end_is_broken_pipe", broken == ERROR_BROKEN_PIPE, broken);

    code = run("sh -c \"exit 3\"", out, sizeof(out), &broken);
    check_num("path_search_and_exit_code", code == 3, code);
    code = run("sh.exe -c \"exit 4\"", out, sizeof(out), &broken);
    check_num("exe_suffix_finds_native_program", code == 4, code);

    /* Windows quoting: "a b" is one argument, \" a literal quote. */
    code = run("/bin/sh -c \"printf '[%s]' \\\"$0\\\" \\\"$1\\\"\" \"a b\" c\\\"d", out, sizeof(out), &broken);
    check("argv_quoting", code == 0 && seq(out, "[a b][c\"d]"));
    if (!seq(out, "[a b][c\"d]")) { put("  got "); put(out); put("\n"); }

    /* Errors: a missing program, and a Windows program that is not native. */
    code = run("/no/such/program", out, sizeof(out), &broken);
    check_num("missing_program", code == (0x80000000u | ERROR_FILE_NOT_FOUND) || code == (0x80000000u | ERROR_PATH_NOT_FOUND), code);
    HANDLE f = CreateFileA("fake.exe", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD w = 0;
    WriteFile(f, "MZ\x90\0", 4, &w, NULL);
    CloseHandle(f);
    code = run("fake.exe /?", out, sizeof(out), &broken);
    check_num("windows_program_bad_format", code == (0x80000000u | ERROR_BAD_EXE_FORMAT), code);
    DeleteFileA("fake.exe");

    /* Environment block, current directory and a stdin pipe. */
    {
        SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
        HANDLE in_rd, in_wr;
        CreatePipe(&in_rd, &in_wr, &sa, 0);
        CreatePipe(&g_out_rd, &g_out_wr, &sa, 0);
        STARTUPINFOW si; zero(&si, sizeof(si));
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = in_rd; si.hStdOutput = g_out_wr; si.hStdError = g_out_wr;
        PROCESS_INFORMATION pi;
        WCHAR env[] = L"ROSETTOST_X=42\0=C:=C:\\\0\0";
        WCHAR cmd[] = L"/bin/sh -c \"read line; echo $ROSETTOST_X:$line:$(pwd)\"";
        WCHAR dir[] = L"C:\\";
        BOOL ok = CreateProcessW(NULL, cmd, NULL, NULL, TRUE, CREATE_UNICODE_ENVIRONMENT, env, dir, &si, &pi);
        check("create_process_w", ok);
        CloseHandle(in_rd); CloseHandle(g_out_wr);
        WriteFile(in_wr, "ping\n", 5, &w, NULL);
        CloseHandle(in_wr);
        DWORD peeked = 0, avail = 0;
        char pk[8];
        WaitForSingleObject(pi.hProcess, 10000);
        check("peek_named_pipe", PeekNamedPipe(g_out_rd, pk, 3, &peeked, &avail, NULL) && peeked == 3 && avail >= 3 && pk[0] == '4');
        read_all(g_out_rd, out, sizeof(out), &broken);
        check("env_cwd_stdin", seq(out, "42:ping:/\n"));
        if (!seq(out, "42:ping:/\n")) { put("  got "); put(out); put("\n"); }
        CloseHandle(g_out_rd);
        FILETIME ct, et, kt, ut;
        check("child_process_times", GetProcessTimes(pi.hProcess, &ct, &et, &kt, &ut) && (((ULONGLONG)et.dwHighDateTime << 32) | et.dwLowDateTime) >= (((ULONGLONG)ct.dwHighDateTime << 32) | ct.dwLowDateTime));
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    }

    /* TerminateProcess, OpenProcess on a child, and a Toolhelp snapshot that lists it. */
    {
        STARTUPINFOA si; zero(&si, sizeof(si)); si.cb = sizeof(si);
        PROCESS_INFORMATION pi;
        char cmd[] = "/bin/sleep 30";
        check("spawn_sleep", CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi));
        check("get_process_id", GetProcessId(pi.hProcess) == pi.dwProcessId);
        DWORD c2 = 0;
        check("still_active", GetExitCodeProcess(pi.hProcess, &c2) && c2 == STILL_ACTIVE);
        check("running_child_times_out", WaitForSingleObject(pi.hProcess, 20) == WAIT_TIMEOUT);
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        PROCESSENTRY32 pe; pe.dwSize = sizeof(pe);
        int saw_child = 0, saw_self = 0;
        for (BOOL more = Process32First(snap, &pe); more; more = Process32Next(snap, &pe)) {
            if (pe.th32ProcessID == pi.dwProcessId && pe.th32ParentProcessID == GetCurrentProcessId()) saw_child = 1;
            if (pe.th32ProcessID == GetCurrentProcessId()) saw_self = 1;
        }
        check_num("snapshot_ends_with_no_more_files", GetLastError() == ERROR_NO_MORE_FILES, GetLastError());
        check("snapshot_lists_child_and_self", saw_child && saw_self);
        CloseHandle(snap);
        HANDLE again = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_INFORMATION, FALSE, pi.dwProcessId);
        check("open_child_process", again != NULL);
        check("terminate_child", TerminateProcess(pi.hProcess, 7));
        DWORD r = WaitForSingleObject(again, 5000);
        check_num("terminated_child_signals_other_handle", r == WAIT_OBJECT_0, r);
        check_num("terminate_exit_code", GetExitCodeProcess(again, &c2) && c2 == 7, c2);
        CloseHandle(again); CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    }

    /* Handle rights, process IDs that are not host PIDs, and console control groups. */
    {
        HANDLE q = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, GetCurrentProcessId());
        SetLastError(0);
        check_num("terminate_needs_terminate_right", q && !TerminateProcess(q, 3) && GetLastError() == ERROR_ACCESS_DENIED, GetLastError());
        CloseHandle(q);
        SetLastError(0);
        check_num("negative_host_pid_rejected", OpenProcess(PROCESS_TERMINATE, FALSE, 0x80000005u) == NULL && GetLastError() == ERROR_INVALID_PARAMETER, GetLastError());
        SetLastError(0);
        check_num("untracked_group_not_signalled", !GenerateConsoleCtrlEvent(CTRL_C_EVENT, 1) && GetLastError() == ERROR_INVALID_PARAMETER, GetLastError());
        STARTUPINFOA si; zero(&si, sizeof(si)); si.cb = sizeof(si);
        PROCESS_INFORMATION pi;
        char cmd[] = "/bin/sleep 30";
        check("spawn_group_leader", CreateProcessA(NULL, cmd, NULL, NULL, FALSE, CREATE_NEW_PROCESS_GROUP, NULL, NULL, &si, &pi));
        Sleep(50);
        check("ctrl_c_to_child_group", GenerateConsoleCtrlEvent(CTRL_C_EVENT, pi.dwProcessId));
        DWORD c3 = 0;
        check_num("child_group_interrupted", WaitForSingleObject(pi.hProcess, 5000) == WAIT_OBJECT_0 && GetExitCodeProcess(pi.hProcess, &c3) && c3 == 130, c3);
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    }

    /* An application name with spaces and no command line is one argument. */
    {
        CreateDirectoryA("sp ace", NULL);
        CreateSymbolicLinkA("sp ace\\s h", "/bin/sh", 0);
        char full[MAX_PATH];
        GetFullPathNameA("sp ace\\s h", MAX_PATH, full, NULL);
        STARTUPINFOA si; zero(&si, sizeof(si)); si.cb = sizeof(si);
        PROCESS_INFORMATION pi;
        BOOL ok = CreateProcessA(full, NULL, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi);
        DWORD c4 = 99;
        if (ok) { WaitForSingleObject(pi.hProcess, 5000); GetExitCodeProcess(pi.hProcess, &c4); CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
        check_num("application_name_with_spaces", ok && c4 == 0, c4);
        DeleteFileA("sp ace\\s h");
        RemoveDirectoryA("sp ace");
    }

    /* This process. */
    HANDLE self = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, GetCurrentProcessId());
    FILETIME ct, et, kt, ut;
    check("self_process_handle", self && GetProcessId(self) == GetCurrentProcessId());
    check("self_process_times", GetProcessTimes(GetCurrentProcess(), &ct, &et, &kt, &ut) && ct.dwHighDateTime != 0);
    check("self_thread_times", GetThreadTimes(GetCurrentThread(), &ct, &et, &kt, &ut));
    WCHAR img[1024]; DWORD isz = 1024;
    check("query_image_name", QueryFullProcessImageNameW(self, 0, img, &isz) && img[0] == 'C' && img[1] == ':' && isz > 3);
    CloseHandle(self);
    DWORD_PTR pm = 0, sm = 0;
    check("affinity_mask", GetProcessAffinityMask(GetCurrentProcess(), &pm, &sm) && pm != 0 && pm == sm);
    BOOL wow = TRUE;
    check("not_wow64", IsWow64Process(GetCurrentProcess(), &wow) && !wow);
    SetLastError(0);
    check_num("open_missing_pid", OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, 0x7FFFFFF0u) == NULL && GetLastError() == ERROR_INVALID_PARAMETER, GetLastError());

    /* Named pipes between two threads. */
    {
        HANDLE srv = CreateNamedPipeA("\\\\.\\pipe\\rosettost-fixture", PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_WAIT, 1, 4096, 4096, 0, NULL);
        check("create_named_pipe", srv != INVALID_HANDLE_VALUE);
        SetLastError(0);
        HANDLE second = CreateNamedPipeA("\\\\.\\pipe\\rosettost-fixture", PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE, 1, 4096, 4096, 0, NULL);
        check_num("named_pipe_instance_limit", second == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY, GetLastError());
        HANDLE t = CreateThread(NULL, 0, pipe_server, srv, 0, NULL);
        check("wait_named_pipe", WaitNamedPipeA("\\\\.\\pipe\\rosettost-fixture", 5000));
        HANDLE cli = CreateFileA("\\\\.\\pipe\\rosettost-fixture", GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        check("open_pipe_client", cli != INVALID_HANDLE_VALUE);
        WriteFile(cli, "abc", 3, &w, NULL);
        char buf[64];
        DWORD n = read_all(cli, buf, sizeof(buf), &broken);
        check("named_pipe_round_trip", n == 8 && seq(buf, "pong:abc"));
        check_num("named_pipe_client_sees_disconnect", broken == ERROR_BROKEN_PIPE, broken);
        CloseHandle(cli);
        DWORD tc = 9;
        WaitForSingleObject(t, 5000);
        GetExitCodeThread(t, &tc);
        check_num("named_pipe_server_thread", tc == 0, tc);
        CloseHandle(t);
        CloseHandle(srv);
        SetLastError(0);
        HANDLE gone = CreateFileA("\\\\.\\pipe\\rosettost-fixture", GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
        check_num("closed_pipe_name_gone", gone == INVALID_HANDLE_VALUE && GetLastError() == ERROR_FILE_NOT_FOUND, GetLastError());
    }

    /* Overlapped ConnectNamedPipe completes by signaling the OVERLAPPED event. */
    {
        HANDLE srv = CreateNamedPipeW(L"\\\\.\\pipe\\rosettost-fixture-ov", PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED, PIPE_TYPE_BYTE, PIPE_UNLIMITED_INSTANCES, 4096, 4096, 0, NULL);
        OVERLAPPED ov; zero(&ov, sizeof(ov));
        ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
        BOOL r = ConnectNamedPipe(srv, &ov);
        check_num("overlapped_connect_pending", !r && GetLastError() == ERROR_IO_PENDING, GetLastError());
        check("overlapped_connect_not_yet", WaitForSingleObject(ov.hEvent, 20) == WAIT_TIMEOUT);
        HANDLE cli = CreateFileW(L"\\\\.\\pipe\\rosettost-fixture-ov", GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        check("overlapped_connect_signals", WaitForSingleObject(ov.hEvent, 5000) == WAIT_OBJECT_0);
        WriteFile(cli, "z", 1, &w, NULL);
        char c1 = 0; DWORD got = 0;
        OVERLAPPED rov; zero(&rov, sizeof(rov));
        check("read_after_overlapped_connect", ReadFile(srv, &c1, 1, &got, &rov) && got == 1 && c1 == 'z');
        CloseHandle(cli); CloseHandle(srv); CloseHandle(ov.hEvent);
    }

    /* A pending overlapped connect ends with ERROR_OPERATION_ABORTED when it is cancelled or its
       handle closes, and a later client goes to the instance that is listening. */
    {
        const WCHAR *name = L"\\\\.\\pipe\\rosettost-fixture-cancel";
        HANDLE keep = CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED, PIPE_TYPE_BYTE, PIPE_UNLIMITED_INSTANCES, 4096, 4096, 0, NULL);
        HANDLE srv = CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED, PIPE_TYPE_BYTE, PIPE_UNLIMITED_INSTANCES, 4096, 4096, 0, NULL);
        OVERLAPPED ov; zero(&ov, sizeof(ov));
        ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
        BOOL r = ConnectNamedPipe(srv, &ov);
        check_num("cancel_connect_pending", !r && GetLastError() == ERROR_IO_PENDING, GetLastError());
        check("cancel_io_ex_connect", CancelIoEx(srv, &ov));
        DWORD n = 7;
        r = GetOverlappedResult(srv, &ov, &n, TRUE);
        check_num("cancelled_connect_aborted", !r && GetLastError() == ERROR_OPERATION_ABORTED && n == 0, GetLastError());
        SetLastError(0);
        check_num("cancel_io_ex_nothing_left", !CancelIoEx(srv, &ov) && GetLastError() == ERROR_NOT_FOUND, GetLastError());
        ResetEvent(ov.hEvent);
        r = ConnectNamedPipe(srv, &ov);
        check_num("connect_again_pending", !r && GetLastError() == ERROR_IO_PENDING, GetLastError());
        CloseHandle(srv);
        check("close_completes_connect", WaitForSingleObject(ov.hEvent, 2000) == WAIT_OBJECT_0 && ov.Internal == 0xC0000120u);
        OVERLAPPED kov; zero(&kov, sizeof(kov));
        kov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
        r = ConnectNamedPipe(keep, &kov);
        HANDLE cli = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        check("listening_instance_gets_client", cli != INVALID_HANDLE_VALUE && WaitForSingleObject(kov.hEvent, 5000) == WAIT_OBJECT_0 && kov.Internal == 0);
        WriteFile(cli, "k", 1, &w, NULL);
        char c1 = 0; DWORD got = 0;
        OVERLAPPED rov; zero(&rov, sizeof(rov));
        check("read_from_listening_instance", ReadFile(keep, &c1, 1, &got, &rov) && got == 1 && c1 == 'k');
        CloseHandle(cli); CloseHandle(keep); CloseHandle(ov.hEvent); CloseHandle(kov.hEvent);
    }

    finish("glue_process");
}
