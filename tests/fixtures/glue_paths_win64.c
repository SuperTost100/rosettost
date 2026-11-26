/* Path mapping, Windows-style process paths and CreateFile access rights. */
#include "glue_common.h"

static int make_file(const char *path) {
    HANDLE h = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    DWORD w = 0;
    WriteFile(h, "x", 1, &w, NULL);
    CloseHandle(h);
    return 1;
}

/* out = a followed by b. */
static void cat2(char *out, const char *a, const char *b) {
    while (*a) *out++ = *a++;
    while (*b) *out++ = *b++;
    *out = 0;
}

/* Only the wide forms of these are lowered; the test paths are ASCII. */
static void widen(WCHAR *out, const char *in) { while (*in) *out++ = (WCHAR)(unsigned char)*in++; *out = 0; }
static void narrow(char *out, const WCHAR *in) { while (*in) *out++ = (char)*in++; *out = 0; }
static void full_path(const char *in, char *out) {
    static WCHAR wi[1024], wo[1024];
    widen(wi, in);
    wo[0] = 0;
    GetFullPathNameW(wi, 1024, wo, NULL);
    narrow(out, wo);
}

static DWORD read_all(const char *path, char *buf, DWORD cap) {
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    DWORD got = 0;
    ReadFile(h, buf, cap - 1, &got, NULL);
    buf[got] = 0;
    CloseHandle(h);
    return got;
}

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    char buf[1024];

    /* The test passes the Windows forms of the folders it set up: the drive is the host's own
       file system, so C:\ is "/" and these name real host folders. */
    static char root[1024], cwd_expect[1024], exe_expect[1024], tmp_expect[1024];
    GetEnvironmentVariableA("RT_TEST_ROOT", root, sizeof(root));
    GetEnvironmentVariableA("RT_TEST_CWD", cwd_expect, sizeof(cwd_expect));
    GetEnvironmentVariableA("RT_TEST_EXE", exe_expect, sizeof(exe_expect));
    GetEnvironmentVariableA("RT_TEST_TEMP", tmp_expect, sizeof(tmp_expect));

    /* The current directory is the host working directory, and relative paths land there. */
    static char cwd[1024];
    GetCurrentDirectoryA(sizeof(cwd), cwd);
    check("cwd_is_host_cwd", seq(cwd, cwd_expect));
    check("relative_create", make_file("rel.txt"));
    check("dotdot_relative", make_file("..\\up.txt"));
    cat2(buf, root, "\\abs.txt");
    check("absolute_create", make_file(buf));
    cat2(buf, root, "/fwd.txt");
    check("forward_slashes", make_file(buf));
    /* A Mac path works as is: it starts at the root of C:, which is the host root. */
    {
        char *p = buf;
        for (const char *r = root + 2; *r; r++) *p++ = (*r == '\\') ? '/' : *r;
        *p = 0;
        cat2(buf, buf, "/posix.txt");
    }
    check("mac_path", make_file(buf));
    cat2(buf, root, "\\cwd\\..\\dotdot_abs.txt");
    check("dotdot_absolute", make_file(buf));

    /* As on Windows, ".." stops at the root of the drive. */
    static char fullp[1024];
    full_path("C:\\..\\..\\x.txt", fullp);
    check("dotdot_stops_at_root", seq(fullp, "C:\\x.txt"));

    /* Only C: exists, and there is no network. */
    SetLastError(0);
    check_num("other_drive_fails", !make_file("D:\\x.txt") && GetLastError() == ERROR_PATH_NOT_FOUND, GetLastError());
    SetLastError(0);
    check_num("unc_fails", !make_file("\\\\server\\share\\x.txt") && GetLastError() == ERROR_BAD_NETPATH, GetLastError());
    SetLastError(0);
    check_num("unc_prefix_fails", !make_file("\\\\?\\UNC\\server\\share\\x.txt") && GetLastError() == ERROR_BAD_NETPATH, GetLastError());

    /* The module path is where the executable really is, and it opens the executable. */
    static WCHAR wexe[1024];
    static char mod[1024];
    DWORD n = GetModuleFileNameW(NULL, wexe, 1024);
    narrow(mod, wexe);
    check("module_path_is_real_location", n > 0 && seq(mod, exe_expect));
    HANDLE me = CreateFileA(mod, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    unsigned char magic[4] = { 0 };
    DWORD got = 0;
    if (me != INVALID_HANDLE_VALUE) { ReadFile(me, magic, 4, &got, NULL); CloseHandle(me); }
    check("module_path_opens_executable", got == 4 &&
          ((magic[0] == 0x7f && magic[1] == 'E' && magic[2] == 'L' && magic[3] == 'F') ||
           (magic[0] == 0xcf && magic[1] == 0xfa && magic[2] == 0xed && magic[3] == 0xfe)));
    /* Apps find files next to themselves by cutting the module path at the last backslash. */
    int last = -1;
    for (int i = 0; mod[i]; i++) if (mod[i] == '\\') last = i;
    mod[last + 1] = 0;
    cat2(buf, mod, "glue_data.txt");
    char data[64];
    read_all(buf, data, sizeof(data));
    check("file_beside_executable", seq(data, "beside-exe"));
    cat2(buf, mod, "new.txt");
    check("folder_of_executable_writable", make_file(buf));
    /* argv[0] is the module path, in quotes only when it needs them. */
    const WCHAR *cl = GetCommandLineW();
    if (cl[0] == L'"') cl++;
    int cl_ok = 1;
    for (int i = 0; cl_ok && wexe[i]; i++) cl_ok = cl[i] == wexe[i];
    check("cmdline_argv0", cl_ok);

    /* SetCurrentDirectory moves the guest's current directory and the host's. */
    cat2(buf, root, "\\sub");
    CreateDirectoryA(buf, NULL);
    check("set_cwd_sub", SetCurrentDirectoryA(buf));
    GetCurrentDirectoryA(sizeof(cwd), cwd);
    check("cwd_is_sub", seq(cwd, buf));
    check("relative_create_in_sub", make_file("in_sub.txt"));
    full_path("a/b\\..\\c.txt", fullp);
    cat2(buf, root, "\\sub\\a\\c.txt");
    check("full_path_relative", seq(fullp, buf));
    check("set_cwd_back", SetCurrentDirectoryA(cwd_expect));
    check("set_cwd_missing_fails", !SetCurrentDirectoryA("missing_dir"));

    /* The temp folder is the host's. */
    static WCHAR wtmp[1024];
    static char tmp[1024];
    GetTempPathW(1024, wtmp);
    narrow(tmp, wtmp);
    cat2(buf, tmp_expect, "\\");
    check("temp_path_is_host_temp", seq(tmp, buf));
    cat2(buf, tmp, "t.txt");
    check("temp_path_usable", make_file(buf));

    /* FILE_APPEND_DATA on its own appends, and OPEN_ALWAYS reports an existing file. */
    HANDLE h = CreateFileA("log.txt", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD wr = 0;
    WriteFile(h, "123", 3, &wr, NULL);
    CloseHandle(h);
    SetLastError(0);
    h = CreateFileA("log.txt", FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS, 0, NULL);
    check_num("open_always_existing_183", h != INVALID_HANDLE_VALUE && GetLastError() == ERROR_ALREADY_EXISTS, GetLastError());
    BOOL ok = WriteFile(h, "x", 1, &wr, NULL);
    check_num("append_only_write", ok && wr == 1, ok ? 0 : GetLastError());
    CloseHandle(h);
    read_all("log.txt", buf, sizeof(buf));
    check("append_only_appends", seq(buf, "123x"));
    /* FILE_WRITE_DATA writes and GENERIC_ALL reads and writes. */
    SetLastError(77);
    h = CreateFileA("data.txt", FILE_WRITE_DATA, 0, NULL, CREATE_ALWAYS, 0, NULL);
    check_num("create_always_new_clears_error", h != INVALID_HANDLE_VALUE && GetLastError() == 0, GetLastError());
    ok = WriteFile(h, "abc", 3, &wr, NULL);
    check("file_write_data_writes", ok && wr == 3);
    CloseHandle(h);
    h = CreateFileA("data.txt", GENERIC_ALL, 0, NULL, OPEN_EXISTING, 0, NULL);
    ok = WriteFile(h, "Z", 1, &wr, NULL);
    SetFilePointer(h, 0, NULL, FILE_BEGIN);
    got = 0;
    BOOL rd = ReadFile(h, buf, 3, &got, NULL);
    check("generic_all_reads_and_writes", ok && rd && got == 3 && buf[0] == 'Z' && buf[1] == 'b');
    CloseHandle(h);
    SetLastError(0);
    h = CreateFileA("data.txt", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    check_num("create_always_existing_183", h != INVALID_HANDLE_VALUE && GetLastError() == ERROR_ALREADY_EXISTS, GetLastError());
    CloseHandle(h);
    SetLastError(77);
    h = CreateFileA("fresh.txt", GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, 0, NULL);
    check_num("open_always_new_clears_error", h != INVALID_HANDLE_VALUE && GetLastError() == 0, GetLastError());
    CloseHandle(h);
    /* An overlapped write on an append-only handle still appends, as on Windows. */
    h = CreateFileA("log.txt", FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    OVERLAPPED ov;
    zero(&ov, sizeof(ov));
    ok = WriteFile(h, "y", 1, &wr, &ov);
    CloseHandle(h);
    read_all("log.txt", buf, sizeof(buf));
    check("append_only_overlapped_appends", ok && seq(buf, "123xy"));

    /* A path that fills the whole normalization buffer, with a trailing separator, fails with
       ERROR_FILENAME_EXCED_RANGE instead of writing past the buffer; one just short of it works. */
    {
        static char longp[2100];
        char *p = longp; const char *head = "C:\\";
        while (*head) *p++ = *head++;
        for (int i = 0; i < 2044; i++) *p++ = 'a';
        *p++ = '\\'; *p = 0;
        SetLastError(0);
        h = CreateFileA(longp, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        check_num("long_path_trailing_sep_fails", h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_FILENAME_EXCED_RANGE, GetLastError());
        static WCHAR wlong[2100], wfull[2100];
        WCHAR *q = wlong; *q++ = 'C'; *q++ = ':'; *q++ = '\\';
        for (int i = 0; i < 2042; i++) *q++ = 'a';
        *q++ = '\\'; *q = 0;
        DWORD len = GetFullPathNameW(wlong, 2100, wfull, NULL);
        check_num("long_path_just_fits", len == 2046 && wfull[2045] == '\\' && wfull[2046] == 0, len);
    }

    /* NUL is the null device in any folder, not a file. */
    h = CreateFileA("NUL", GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    check("nul_device", h != INVALID_HANDLE_VALUE && WriteFile(h, "gone", 4, &wr, NULL) && wr == 4);
    CloseHandle(h);

    finish("glue_paths");
}
