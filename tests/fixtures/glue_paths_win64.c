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

    /* ".." stops at C:\ in every position and spelling, so all of these land in drive_c. */
    CreateDirectoryA("C:\\sub", NULL);
    check("dotdot_absolute", make_file("C:\\..\\..\\..\\..\\..\\..\\..\\..\\esc_abs.txt"));
    check("dotdot_root_relative", make_file("\\..\\..\\esc_rootrel.txt"));
    check("dotdot_drive_relative", make_file("C:..\\..\\esc_drive_rel.txt"));
    check("dotdot_device_prefix", make_file("\\\\?\\C:\\..\\..\\esc_prefix.txt"));
    check("dotdot_mixed_separators", make_file("C:/a\\../..\\/../esc_mixed.txt"));
    check("dotdot_relative", make_file("..\\..\\..\\esc_rel.txt"));
    check("dotdot_after_dir", make_file("C:\\sub\\..\\..\\..\\esc_after_dir.txt"));
    check("dotdot_users_mount", make_file("C:\\Users\\me\\Documents\\..\\..\\..\\..\\esc_users.txt"));
    {
        char *p = buf; const char *head = "C:\\";
        while (*head) *p++ = *head++;
        for (int i = 0; i < 200; i++) { *p++ = '.'; *p++ = '.'; *p++ = '\\'; }
        const char *tail = "esc_chain.txt";
        while (*tail) *p++ = *tail++;
        *p = 0;
        check("dotdot_long_chain", make_file(buf));
    }
    check("dotdot_inside_tree", make_file("C:\\sub\\missing\\..\\inner.txt"));
    check("root_relative", make_file("\\rootrel.txt"));

    /* Only C: exists, and there is no network. */
    SetLastError(0);
    check_num("other_drive_fails", !make_file("D:\\x.txt") && GetLastError() == ERROR_PATH_NOT_FOUND, GetLastError());
    SetLastError(0);
    check_num("unc_fails", !make_file("\\\\server\\share\\x.txt") && GetLastError() == ERROR_BAD_NETPATH, GetLastError());
    SetLastError(0);
    check_num("unc_prefix_fails", !make_file("\\\\?\\UNC\\server\\share\\x.txt") && GetLastError() == ERROR_BAD_NETPATH, GetLastError());

    /* The module path is a Windows path that opens the real executable. */
    WCHAR mod[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, mod, MAX_PATH);
    check("module_path_windows", n > 0 && wseq(mod, L"C:\\Program Files\\glue_paths_win64\\glue_paths_win64.exe"));
    HANDLE me = CreateFileW(mod, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    unsigned char magic[4] = { 0 };
    DWORD got = 0;
    if (me != INVALID_HANDLE_VALUE) { ReadFile(me, magic, 4, &got, NULL); CloseHandle(me); }
    check("module_path_opens_executable", got == 4 &&
          ((magic[0] == 0x7f && magic[1] == 'E' && magic[2] == 'L' && magic[3] == 'F') ||
           (magic[0] == 0xcf && magic[1] == 0xfa && magic[2] == 0xed && magic[3] == 0xfe)));
    /* Apps find files next to themselves by cutting the module path at the last backslash. */
    WCHAR beside[MAX_PATH];
    int last = -1;
    for (int i = 0; mod[i]; i++) { beside[i] = mod[i]; if (mod[i] == L'\\') last = i; }
    const WCHAR *data_name = L"glue_data.txt";
    int k = last + 1;
    for (int i = 0; data_name[i]; i++) beside[k++] = data_name[i];
    beside[k] = 0;
    HANDLE d = CreateFileW(beside, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    got = 0;
    if (d != INVALID_HANDLE_VALUE) { ReadFile(d, buf, 64, &got, NULL); CloseHandle(d); }
    buf[got] = 0;
    check("file_beside_executable", seq(buf, "beside-exe"));
    /* The install folder is read-only, like Program Files. */
    beside[last + 1] = 0;
    const WCHAR *new_name = L"new.txt";
    k = last + 1;
    for (int i = 0; new_name[i]; i++) beside[k++] = new_name[i];
    beside[k] = 0;
    SetLastError(0);
    HANDLE w = CreateFileW(beside, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    check_num("install_folder_read_only", w == INVALID_HANDLE_VALUE && GetLastError() == ERROR_ACCESS_DENIED, GetLastError());
    /* Deleting a file there or making a folder there is refused the same way. */
    k = last + 1;
    for (int i = 0; data_name[i]; i++) beside[k++] = data_name[i];
    beside[k] = 0;
    SetLastError(0);
    BOOL del = DeleteFileW(beside);
    check_num("install_folder_delete_denied", !del && GetLastError() == ERROR_ACCESS_DENIED, del ? 1 : GetLastError());
    const WCHAR *dir_name = L"newdir";
    k = last + 1;
    for (int i = 0; dir_name[i]; i++) beside[k++] = dir_name[i];
    beside[k] = 0;
    SetLastError(0);
    BOOL md = CreateDirectoryW(beside, NULL);
    check_num("install_folder_mkdir_denied", !md && GetLastError() == ERROR_ACCESS_DENIED, md ? 1 : GetLastError());
    check("cmdline_argv0", wstarts(GetCommandLineW(), L"\"C:\\Program Files\\glue_paths_win64\\glue_paths_win64.exe\""));

    /* The current directory is a Windows path and relative paths resolve against it. */
    WCHAR cwd[MAX_PATH];
    GetCurrentDirectoryW(MAX_PATH, cwd);
    check("cwd_starts_at_root", wseq(cwd, L"C:\\"));
    check("set_cwd_sub", SetCurrentDirectoryW(L"C:\\sub"));
    GetCurrentDirectoryW(MAX_PATH, cwd);
    check("cwd_is_sub", wseq(cwd, L"C:\\sub"));
    check("relative_create", make_file("rel.txt"));
    WCHAR full[MAX_PATH];
    WCHAR *file_part = NULL;
    GetFullPathNameW(L"..\\..\\x.txt", MAX_PATH, full, &file_part);
    check("full_path_dotdot", wseq(full, L"C:\\x.txt") && file_part && wseq(file_part, L"x.txt"));
    GetFullPathNameW(L"a/b\\..\\c.txt", MAX_PATH, full, &file_part);
    check("full_path_relative", wseq(full, L"C:\\sub\\a\\c.txt"));
    check("set_cwd_dotdot", SetCurrentDirectoryW(L"..\\..\\.."));
    GetCurrentDirectoryW(MAX_PATH, cwd);
    check("cwd_back_at_root", wseq(cwd, L"C:\\"));
    check("set_cwd_missing_fails", !SetCurrentDirectoryW(L"C:\\missing"));
    WCHAR tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    check("temp_path_windows", wseq(tmp, L"C:\\Windows\\Temp\\"));
    check("temp_path_usable", make_file("C:\\Windows\\Temp\\t.txt"));

    /* FILE_APPEND_DATA on its own appends, and OPEN_ALWAYS reports an existing file. */
    HANDLE h = CreateFileA("C:\\log.txt", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD wr = 0;
    WriteFile(h, "123", 3, &wr, NULL);
    CloseHandle(h);
    SetLastError(0);
    h = CreateFileA("C:\\log.txt", FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS, 0, NULL);
    check_num("open_always_existing_183", h != INVALID_HANDLE_VALUE && GetLastError() == ERROR_ALREADY_EXISTS, GetLastError());
    BOOL ok = WriteFile(h, "x", 1, &wr, NULL);
    check_num("append_only_write", ok && wr == 1, ok ? 0 : GetLastError());
    CloseHandle(h);
    read_all("C:\\log.txt", buf, sizeof(buf));
    check("append_only_appends", seq(buf, "123x"));
    /* FILE_WRITE_DATA writes and GENERIC_ALL reads and writes. */
    SetLastError(77);
    h = CreateFileA("C:\\data.txt", FILE_WRITE_DATA, 0, NULL, CREATE_ALWAYS, 0, NULL);
    check_num("create_always_new_clears_error", h != INVALID_HANDLE_VALUE && GetLastError() == 0, GetLastError());
    ok = WriteFile(h, "abc", 3, &wr, NULL);
    check("file_write_data_writes", ok && wr == 3);
    CloseHandle(h);
    h = CreateFileA("C:\\data.txt", GENERIC_ALL, 0, NULL, OPEN_EXISTING, 0, NULL);
    ok = WriteFile(h, "Z", 1, &wr, NULL);
    SetFilePointer(h, 0, NULL, FILE_BEGIN);
    got = 0;
    BOOL rd = ReadFile(h, buf, 3, &got, NULL);
    check("generic_all_reads_and_writes", ok && rd && got == 3 && buf[0] == 'Z' && buf[1] == 'b');
    CloseHandle(h);
    SetLastError(0);
    h = CreateFileA("C:\\data.txt", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    check_num("create_always_existing_183", h != INVALID_HANDLE_VALUE && GetLastError() == ERROR_ALREADY_EXISTS, GetLastError());
    CloseHandle(h);
    SetLastError(77);
    h = CreateFileA("C:\\fresh.txt", GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, 0, NULL);
    check_num("open_always_new_clears_error", h != INVALID_HANDLE_VALUE && GetLastError() == 0, GetLastError());
    CloseHandle(h);
    /* An overlapped write on an append-only handle still appends, as on Windows. */
    h = CreateFileA("C:\\log.txt", FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    OVERLAPPED ov;
    zero(&ov, sizeof(ov));
    ok = WriteFile(h, "y", 1, &wr, &ov);
    CloseHandle(h);
    read_all("C:\\log.txt", buf, sizeof(buf));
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
    h = CreateFileA("C:\\sub\\NUL", GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    check("nul_device", h != INVALID_HANDLE_VALUE && WriteFile(h, "gone", 4, &wr, NULL) && wr == 4);
    CloseHandle(h);

    finish("glue_paths");
}
