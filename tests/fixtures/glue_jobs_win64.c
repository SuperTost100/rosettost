/* The guest's PATH and program search, CREATE_SUSPENDED children and job objects. The test runs
   this with PATH=/usr/bin:/bin:tools: (a relative entry and an empty one at the end), so the
   Windows form it must see is fixed. Prints "jobs_self_child=<pid>" before it ends, for the test to
   check that the kill-on-close job this process joined ended that child. With "mode-return" it
   only joins such a job, starts a child and returns from its entry point (a normal exit); with
   "mode-close" it closes the last handle to its own kill-on-close job, which ends it. */
#include "glue_common.h"

typedef LONG (NTAPI *NtProcessFn)(HANDLE);

static DWORD g_child_exit_code;

/* Starts `cmd` (with `flags`), returns its process and primary thread handles. */
static BOOL start(const char *cmd, DWORD flags, PROCESS_INFORMATION *pi) {
    STARTUPINFOA si; zero(&si, sizeof(si)); si.cb = sizeof(si);
    char line[512]; DWORD i = 0; while (cmd[i] && i < 511) { line[i] = cmd[i]; i++; } line[i] = 0;
    return CreateProcessA(NULL, line, NULL, NULL, FALSE, flags, NULL, NULL, &si, pi);
}

/* Waits for a child and returns its exit code (0x80000000 when it didn't end). */
static DWORD finish_child(PROCESS_INFORMATION *pi, DWORD ms) {
    DWORD code = 0x80000000u;
    if (WaitForSingleObject(pi->hProcess, ms) == WAIT_OBJECT_0) GetExitCodeProcess(pi->hProcess, &code);
    CloseHandle(pi->hThread); CloseHandle(pi->hProcess);
    return code;
}

/* Runs cmd with stdout on a pipe and returns what it printed. */
static void run_output(char *cmd, void *env, DWORD flags, char *out, DWORD cap) {
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    HANDLE rd, wr;
    CreatePipe(&rd, &wr, &sa, 0);
    STARTUPINFOA si; zero(&si, sizeof(si));
    si.cb = sizeof(si); si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr; si.hStdError = wr;
    PROCESS_INFORMATION pi;
    out[0] = 0;
    if (!CreateProcessA(NULL, cmd, NULL, NULL, TRUE, flags, env, NULL, &si, &pi)) { CloseHandle(rd); CloseHandle(wr); return; }
    CloseHandle(wr);
    DWORD total = 0, got = 0;
    while (total + 1 < cap && ReadFile(rd, out + total, cap - 1 - total, &got, NULL) && got) total += got;
    out[total] = 0;
    CloseHandle(rd);
    g_child_exit_code = finish_child(&pi, 10000);
}

static int file_exists(const char *name) { return GetFileAttributesA(name) != INVALID_FILE_ATTRIBUTES; }

static HANDLE join_kill_on_close_job(void) {
    HANDLE job = CreateJobObjectW(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim; zero(&lim, sizeof(lim));
    lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &lim, sizeof(lim));
    AssignProcessToJobObject(job, GetCurrentProcess());
    return job;
}

int entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    static char buf[2048], out[512];
    if (contains(GetCommandLineA(), "mode-return")) {
        join_kill_on_close_job();
        /* Its standard handles are /dev/null, so the test's pipe closes when this process ends. */
        STARTUPINFOA si; zero(&si, sizeof(si)); si.cb = sizeof(si); si.dwFlags = STARTF_USESTDHANDLES;
        PROCESS_INFORMATION pi;
        char cmd[] = "/bin/sleep 30";
        CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi);
        put("jobs_self_child="); put_num(pi.dwProcessId); put("\n");
        return 0;
    }
    if (contains(GetCommandLineA(), "mode-close")) {
        HANDLE job = join_kill_on_close_job();
        put("closing\n");
        CloseHandle(job);
        put("survived\n");
        return 3;
    }

    /* --- The environment in Windows form --- */
    const char *want_path = "C:\\usr\\bin;C:\\bin;tools;.";
    DWORD n = GetEnvironmentVariableA("PATH", buf, sizeof(buf));
    check("path_is_a_windows_list", n == slen(want_path) && seq(buf, want_path));
    if (!seq(buf, want_path)) { put("  got "); put(buf); put("\n"); }
    static WCHAR wbuf[1024];
    n = GetEnvironmentVariableW(L"Path", wbuf, 1024);
    check("path_w_is_a_windows_list", n == 25 && wseq(wbuf, L"C:\\usr\\bin;C:\\bin;tools;."));
    n = GetEnvironmentVariableA("PATHEXT", buf, sizeof(buf));
    check("pathext_exists", n > 0 && seq(buf, ".COM;.EXE;.BAT;.CMD"));
    n = ExpandEnvironmentStringsA("[%PATH%]", buf, sizeof(buf));
    check("expand_path", seq(buf, "[C:\\usr\\bin;C:\\bin;tools;.]"));
    {
        LPWCH block = GetEnvironmentStringsW();
        int saw_path = 0, saw_pathext = 0;
        for (LPWCH e = block; *e; ) {
            if (wseq(e, L"PATH=C:\\usr\\bin;C:\\bin;tools;.")) saw_path = 1;
            if (wseq(e, L"PATHEXT=.COM;.EXE;.BAT;.CMD")) saw_pathext = 1;
            while (*e) e++;
            e++;
        }
        FreeEnvironmentStringsW(block);
        check("environment_block_has_windows_path", saw_path && saw_pathext);
    }

    /* A native child gets PATH in host form, from our environment or from a block we pass. */
    {
        char cmd[] = "sh -c \"printf '%s' \\\"$PATH\\\"\"";
        run_output(cmd, NULL, 0, out, sizeof(out));
        check("child_gets_host_path", seq(out, "/usr/bin:/bin:tools:"));
        if (!seq(out, "/usr/bin:/bin:tools:")) { put("  got "); put(out); put("\n"); }
        char block[] = "PATH=C:\\bin;D:\\gone;\"C:\\usr\\bin\"\0X=1\0\0";
        char cmd2[] = "/bin/sh -c \"printf '%s' \\\"$PATH\\\"\"";
        run_output(cmd2, block, 0, out, sizeof(out));
        check("env_block_path_reaches_child_in_host_form", seq(out, "/bin:/usr/bin"));
        if (!seq(out, "/bin:/usr/bin")) { put("  got "); put(out); put("\n"); }
        char mixed[] = "Path=C:\\bin\0\0"; /* the spelling Windows itself uses */
        char cmd3[] = "/bin/sh -c \"printf '%s' \\\"$PATH\\\"\"";
        run_output(cmd3, mixed, 0, out, sizeof(out));
        check("env_block_path_spelling_becomes_PATH", seq(out, "/bin"));
        if (!seq(out, "/bin")) { put("  got "); put(out); put("\n"); }
    }

    /* SetEnvironmentVariable: the guest reads back what it wrote, children get the host form. */
    {
        check("set_path", SetEnvironmentVariableA("PATH", "C:\\bin;D:\\gone;C:\\usr\\bin"));
        GetEnvironmentVariableA("PATH", buf, sizeof(buf));
        check("set_path_reads_back", seq(buf, "C:\\bin;D:\\gone;C:\\usr\\bin"));
        char cmd[] = "sh -c \"printf '%s' \\\"$PATH\\\"\"";
        run_output(cmd, NULL, 0, out, sizeof(out));
        check("set_path_reaches_child_in_host_form", seq(out, "/bin:/usr/bin"));
        if (!seq(out, "/bin:/usr/bin")) { put("  got "); put(out); put("\n"); }
    }

    /* --- Program search: a native "tool" also answers as "tool.exe" --- */
    {
        DWORD a = GetFileAttributesA("C:\\bin\\sh.exe");
        check("native_program_has_exe_name", a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY));
        SetLastError(0);
        check_num("missing_program_has_no_exe_name", GetFileAttributesA("C:\\bin\\no-such-tool.exe") == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND, GetLastError());
        check("folder_has_no_exe_name", GetFileAttributesA("C:\\usr.exe") == INVALID_FILE_ATTRIBUTES);
        WIN32_FILE_ATTRIBUTE_DATA fad;
        check("native_program_attributes_ex", GetFileAttributesExW(L"C:\\bin\\sh.exe", GetFileExInfoStandard, &fad) && !(fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY));
        char found[MAX_PATH]; char *part = NULL;
        DWORD len = SearchPathA(NULL, "sh", ".exe", MAX_PATH, found, &part);
        check("search_path_finds_native_program", len > 0 && seq(found, "C:\\bin\\sh.exe") && part && seq(part, "sh.exe"));
        if (len && !seq(found, "C:\\bin\\sh.exe")) { put("  got "); put(found); put("\n"); }
        /* Rust's Command: probe "<dir>\<name>.exe", then CreateProcessW with that path. */
        STARTUPINFOW si; zero(&si, sizeof(si)); si.cb = sizeof(si);
        PROCESS_INFORMATION pi;
        WCHAR cmd[] = L"sh -c \"exit 5\"";
        check("create_process_by_exe_path", CreateProcessW(L"C:\\bin\\sh.exe", cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi));
        check("exe_path_runs_native_program", finish_child(&pi, 10000) == 5);
    }

    /* --- CREATE_SUSPENDED --- */
    {
        DeleteFileA("suspended_ran.txt");
        PROCESS_INFORMATION pi;
        check_num("create_suspended", start("/bin/sh -c \"echo ran > suspended_ran.txt\"", CREATE_SUSPENDED, &pi), GetLastError());
        Sleep(300);
        check("suspended_child_waits", WaitForSingleObject(pi.hProcess, 0) == WAIT_TIMEOUT && !file_exists("suspended_ran.txt"));
        DWORD code = 0;
        check("suspended_child_is_active", GetExitCodeProcess(pi.hProcess, &code) && code == STILL_ACTIVE);
        SetLastError(0);
        check_num("process_handle_is_not_a_thread", ResumeThread(pi.hProcess) == (DWORD)-1 && GetLastError() == ERROR_INVALID_HANDLE, GetLastError());
        check_num("suspend_adds_one", SuspendThread(pi.hThread) == 1, 0);
        check_num("resume_returns_previous_count", ResumeThread(pi.hThread) == 2, 0);
        check_num("still_suspended_at_one", WaitForSingleObject(pi.hProcess, 200) == WAIT_TIMEOUT && !file_exists("suspended_ran.txt"), 0);
        check_num("last_resume_starts_it", ResumeThread(pi.hThread) == 1, 0);
        check_num("resume_of_running_thread", ResumeThread(pi.hThread) == 0, 0);
        check_num("resumed_child_runs", finish_child(&pi, 10000) == 0 && file_exists("suspended_ran.txt"), 0);
        DeleteFileA("suspended_ran.txt");

        check("create_suspended_again", start("/bin/sh -c \"echo ran > suspended_ran.txt\"", CREATE_SUSPENDED, &pi));
        check("terminate_suspended", TerminateProcess(pi.hProcess, 7));
        check_num("terminated_suspended_exit_code", finish_child(&pi, 10000) == 7 && !file_exists("suspended_ran.txt"), 0);

        /* hyperfine resumes through ntdll's NtResumeProcess, found with GetProcAddress. */
        NtProcessFn resume = (NtProcessFn)(void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtResumeProcess");
        check("nt_resume_process_found", resume != NULL);
        char cmd[] = "/bin/sh -c \"printf resumed\"";
        SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
        HANDLE rd, wr;
        CreatePipe(&rd, &wr, &sa, 0);
        STARTUPINFOA si; zero(&si, sizeof(si)); si.cb = sizeof(si); si.dwFlags = STARTF_USESTDHANDLES; si.hStdOutput = wr;
        check("create_suspended_with_pipe", CreateProcessA(NULL, cmd, NULL, NULL, TRUE, CREATE_SUSPENDED, NULL, NULL, &si, &pi));
        CloseHandle(wr);
        check("nt_resume_process", resume && resume(pi.hProcess) == 0);
        DWORD got = 0; zero(out, sizeof(out));
        ReadFile(rd, out, sizeof(out) - 1, &got, NULL);
        CloseHandle(rd);
        check("nt_resumed_child_output", seq(out, "resumed"));
        finish_child(&pi, 10000);
    }

    /* --- Job objects --- */
    {
        HANDLE job = CreateJobObjectW(NULL, NULL);
        check("create_job", job != NULL);
        PROCESS_INFORMATION pi;
        check("start_cpu_child", start("/bin/sh -c \"i=0; while [ $i -lt 300000 ]; do i=$((i+1)); done\"", CREATE_SUSPENDED, &pi));
        check("assign_child", AssignProcessToJobObject(job, pi.hProcess));
        BOOL in = FALSE;
        check("is_process_in_job", IsProcessInJob(pi.hProcess, job, &in) && in);
        HANDLE other = CreateJobObjectW(NULL, NULL);
        check("not_in_other_job", IsProcessInJob(pi.hProcess, other, &in) && !in);
        CloseHandle(other);
        check("resume_job_child", ResumeThread(pi.hThread) == 1);
        check("cpu_child_exits", finish_child(&pi, 30000) == 0);
        JOBOBJECT_BASIC_ACCOUNTING_INFORMATION acc; zero(&acc, sizeof(acc));
        DWORD rl = 0;
        check("query_accounting", QueryInformationJobObject(job, JobObjectBasicAccountingInformation, &acc, sizeof(acc), &rl) && rl == sizeof(acc));
        check_num("job_counts_cpu_time", acc.TotalUserTime.QuadPart + acc.TotalKernelTime.QuadPart > 100000, (unsigned long long)acc.TotalUserTime.QuadPart);
        check("job_counts_processes", acc.TotalProcesses == 1 && acc.ActiveProcesses == 0);
        struct { DWORD assigned, listed; ULONG_PTR ids[4]; } list;
        /* The job lists its active processes; the ended child is only in the totals. */
        check("ended_member_leaves_id_list", QueryInformationJobObject(job, JobObjectBasicProcessIdList, &list, sizeof(list), NULL) && list.assigned == 0 && list.listed == 0);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim; zero(&lim, sizeof(lim));
        lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY;
        lim.ProcessMemoryLimit = 1 << 20;
        SetLastError(0);
        check_num("memory_limit_not_supported", !SetInformationJobObject(job, JobObjectExtendedLimitInformation, &lim, sizeof(lim)) && GetLastError() == ERROR_NOT_SUPPORTED, GetLastError());
        SetLastError(0);
        check_num("short_buffer", !QueryInformationJobObject(job, JobObjectBasicAccountingInformation, &acc, 8, NULL) && GetLastError() == ERROR_BAD_LENGTH, GetLastError());
        CloseHandle(job);
    }
    {
        /* Kill on close, and the completion port messages. */
        HANDLE job = CreateJobObjectA(NULL, NULL);
        HANDLE port = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, 1);
        JOBOBJECT_ASSOCIATE_COMPLETION_PORT acp = { (PVOID)(ULONG_PTR)77, port };
        check("associate_port", SetInformationJobObject(job, JobObjectAssociateCompletionPortInformation, &acp, sizeof(acp)));
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim; zero(&lim, sizeof(lim));
        lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
        lim.BasicLimitInformation.ActiveProcessLimit = 1;
        check("set_kill_on_close", SetInformationJobObject(job, JobObjectExtendedLimitInformation, &lim, sizeof(lim)));
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION back; zero(&back, sizeof(back));
        check("query_limits", QueryInformationJobObject(job, JobObjectExtendedLimitInformation, &back, sizeof(back), NULL)
                              && back.BasicLimitInformation.LimitFlags == lim.BasicLimitInformation.LimitFlags && back.BasicLimitInformation.ActiveProcessLimit == 1);
        PROCESS_INFORMATION pi, pi2;
        check("start_sleeper", start("/bin/sleep 30", 0, &pi));
        check("assign_sleeper", AssignProcessToJobObject(job, pi.hProcess));
        check("start_second", start("/bin/sleep 30", 0, &pi2));
        SetLastError(0);
        check_num("active_process_limit", !AssignProcessToJobObject(job, pi2.hProcess) && GetLastError() == ERROR_NOT_ENOUGH_QUOTA, GetLastError());
        check("over_limit_process_ended", WaitForSingleObject(pi2.hProcess, 5000) == WAIT_OBJECT_0);
        finish_child(&pi2, 0);
        DWORD bytes = 0; ULONG_PTR key = 0; LPOVERLAPPED ov = NULL;
        check("port_new_process", GetQueuedCompletionStatus(port, &bytes, &key, &ov, 1000) && bytes == JOB_OBJECT_MSG_NEW_PROCESS && key == 77 && (DWORD)(ULONG_PTR)ov == pi.dwProcessId);
        check("port_limit_message", GetQueuedCompletionStatus(port, &bytes, &key, &ov, 1000) && bytes == JOB_OBJECT_MSG_ACTIVE_PROCESS_LIMIT);
        CloseHandle(job);
        DWORD r = WaitForSingleObject(pi.hProcess, 5000);
        check_num("kill_on_close_ends_member", r == WAIT_OBJECT_0, r);
        check("port_exit_message", GetQueuedCompletionStatus(port, &bytes, &key, &ov, 2000) && (bytes == JOB_OBJECT_MSG_EXIT_PROCESS || bytes == JOB_OBJECT_MSG_ABNORMAL_EXIT_PROCESS) && (DWORD)(ULONG_PTR)ov == pi.dwProcessId);
        check("port_active_zero", GetQueuedCompletionStatus(port, &bytes, &key, &ov, 2000) && bytes == JOB_OBJECT_MSG_ACTIVE_PROCESS_ZERO);
        finish_child(&pi, 0);
        CloseHandle(port);
    }
    {
        HANDLE job = CreateJobObjectW(NULL, NULL);
        PROCESS_INFORMATION pi;
        start("/bin/sleep 30", 0, &pi);
        AssignProcessToJobObject(job, pi.hProcess);
        struct { DWORD assigned, listed; ULONG_PTR ids[4]; } list;
        check("live_member_in_id_list", QueryInformationJobObject(job, JobObjectBasicProcessIdList, &list, sizeof(list), NULL) && list.assigned == 1 && list.listed == 1 && list.ids[0] == pi.dwProcessId);
        /* A port associated later hears about the members the job already has. */
        HANDLE port = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, 1);
        JOBOBJECT_ASSOCIATE_COMPLETION_PORT acp = { (PVOID)(ULONG_PTR)5, port };
        SetInformationJobObject(job, JobObjectAssociateCompletionPortInformation, &acp, sizeof(acp));
        DWORD bytes = 0; ULONG_PTR key = 0; LPOVERLAPPED ov = NULL;
        check("late_port_hears_existing_member", GetQueuedCompletionStatus(port, &bytes, &key, &ov, 1000) && bytes == JOB_OBJECT_MSG_NEW_PROCESS && (DWORD)(ULONG_PTR)ov == pi.dwProcessId);
        /* Raising the priority needs privileges this process doesn't have. */
        JOBOBJECT_BASIC_LIMIT_INFORMATION bl; zero(&bl, sizeof(bl));
        bl.LimitFlags = JOB_OBJECT_LIMIT_PRIORITY_CLASS; bl.PriorityClass = HIGH_PRIORITY_CLASS;
        SetLastError(0);
        check_num("high_priority_refused", !SetInformationJobObject(job, JobObjectBasicLimitInformation, &bl, sizeof(bl)) && GetLastError() == ERROR_PRIVILEGE_NOT_HELD, GetLastError());
        check("terminate_job", TerminateJobObject(job, 9));
        check_num("terminate_job_exit_code", finish_child(&pi, 5000) == 9, 0);
        CloseHandle(job);
        CloseHandle(port);
    }

    /* This process joins a kill-on-close job: the children it starts join too and end with it. */
    {
        HANDLE job = CreateJobObjectW(NULL, NULL);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim; zero(&lim, sizeof(lim));
        lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
        lim.BasicLimitInformation.ActiveProcessLimit = 2; /* this process and one child */
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &lim, sizeof(lim));
        check("assign_self", AssignProcessToJobObject(job, GetCurrentProcess()));
        BOOL in = FALSE;
        check("self_in_job", IsProcessInJob(GetCurrentProcess(), NULL, &in) && in);
        PROCESS_INFORMATION pi;
        check("start_child_in_job", start("/bin/sleep 30", 0, &pi));
        check("child_joined_job", IsProcessInJob(pi.hProcess, job, &in) && in);
        PROCESS_INFORMATION away;
        SetLastError(0);
        check_num("breakaway_refused", !start("/bin/true", CREATE_BREAKAWAY_FROM_JOB, &away) && GetLastError() == ERROR_ACCESS_DENIED, GetLastError());
        DeleteFileA("over_quota_ran.txt");
        PROCESS_INFORMATION over;
        SetLastError(0);
        check_num("full_job_starts_no_child", !start("/bin/sh -c \"echo ran > over_quota_ran.txt\"", 0, &over) && GetLastError() == ERROR_NOT_ENOUGH_QUOTA, GetLastError());
        Sleep(200);
        check("over_quota_child_never_ran", !file_exists("over_quota_ran.txt"));
        put("jobs_self_child="); put_num(GetProcessId(pi.hProcess)); put("\n");
    }
    finish("glue_jobs");
    return 0;
}
