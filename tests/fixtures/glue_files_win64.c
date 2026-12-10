/* File system calls: FindFirstFile with Windows wildcard rules, attributes, information by
   handle, links, moves, copies, temp names, final paths, volumes and overlapped results.
   Runs in an empty folder it may fill. */
#include "glue_common.h"
#include <winioctl.h>

static void touch(const char *name, const char *text) {
    HANDLE f = CreateFileA(name, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD w = 0;
    if (f != INVALID_HANDLE_VALUE) { WriteFile(f, text, slen(text), &w, NULL); CloseHandle(f); }
}

/* The matches of a pattern as "name,name," in directory order sorted by a simple insertion. */
static int count_matches(const char *pattern, const char *must, const char *must_not) {
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return -1;
    int n = 0, saw_must = must ? 0 : 1, saw_not = 0;
    do {
        n++;
        if (must && seq(fd.cFileName, must)) saw_must = 1;
        if (must_not && seq(fd.cFileName, must_not)) saw_not = 1;
    } while (FindNextFileA(h, &fd));
    DWORD e = GetLastError();
    FindClose(h);
    if (e != ERROR_NO_MORE_FILES) return -2;
    if (!saw_must || saw_not) return -3;
    return n;
}

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD w = 0, got = 0;

    check("create_tree", CreateDirectoryA("tree", NULL) && CreateDirectoryA("tree\\sub", NULL));
    touch("tree\\a.txt", "alpha");
    touch("tree\\b.TXT", "beta!");
    touch("tree\\noext", "x");
    touch("tree\\file1.txt", "1");
    touch("tree\\file12.txt", "12");
    touch("tree\\.hidden", "h");

    /* Wildcards. */
    int n = count_matches("tree\\*.txt", "b.TXT", "noext");
    check_num("star_dot_txt_case_insensitive", n == 4, (unsigned)n);
    n = count_matches("tree\\*.", "noext", "a.txt");
    check_num("star_dot_matches_no_extension", n == 4, (unsigned)n); /* noext, sub, . and .. */
    n = count_matches("tree\\file?.txt", "file1.txt", "file12.txt");
    check_num("question_mark_one_char", n == 1, (unsigned)n);
    n = count_matches("tree\\*", "..", NULL);
    check_num("star_lists_dot_entries", n == 9, (unsigned)n); /* . .. sub 6 files */
    n = count_matches("tree\\*.*", "noext", NULL);
    check_num("star_dot_star_is_star", n == 9, (unsigned)n);
    n = count_matches("tree\\A.TXT", "a.txt", NULL);
    check_num("exact_name_any_case", n == 1, (unsigned)n);
    WIN32_FIND_DATAW fdw;
    SetLastError(0);
    check_num("no_match_file_not_found", FindFirstFileW(L"tree\\*.zip", &fdw) == INVALID_HANDLE_VALUE && GetLastError() == ERROR_FILE_NOT_FOUND, GetLastError());
    SetLastError(0);
    check_num("missing_dir_path_not_found", FindFirstFileW(L"nope\\*", &fdw) == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PATH_NOT_FOUND, GetLastError());
    HANDLE fh = FindFirstFileExW(L"tree\\*", FindExInfoBasic, &fdw, FindExSearchLimitToDirectories, NULL, 0);
    int dirs_only = fh != INVALID_HANDLE_VALUE;
    if (fh != INVALID_HANDLE_VALUE) {
        do { if (!(fdw.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) dirs_only = 0; } while (FindNextFileW(fh, &fdw));
        FindClose(fh);
    }
    check("limit_to_directories", dirs_only);
    fh = FindFirstFileW(L"tree\\a.txt", &fdw);
    check("find_data_size_and_name", fh != INVALID_HANDLE_VALUE && fdw.nFileSizeLow == 5 && wseq(fdw.cFileName, L"a.txt") && fdw.ftLastWriteTime.dwHighDateTime != 0);
    FindClose(fh);

    /* Attributes. */
    DWORD a = GetFileAttributesA("tree\\sub");
    check_num("dir_attribute", a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY), a);
    a = GetFileAttributesA("tree\\.hidden");
    check_num("dot_file_hidden", a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_HIDDEN), a);
    check("set_read_only", SetFileAttributesA("tree\\a.txt", FILE_ATTRIBUTE_READONLY));
    a = GetFileAttributesW(L"tree\\a.txt");
    check_num("read_only_attribute", a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_READONLY), a);
    SetLastError(0);
    check_num("delete_read_only_denied", !DeleteFileA("tree\\a.txt") && GetLastError() == ERROR_ACCESS_DENIED, GetLastError());
    check("clear_read_only", SetFileAttributesA("tree\\a.txt", FILE_ATTRIBUTE_NORMAL) && !(GetFileAttributesA("tree\\a.txt") & FILE_ATTRIBUTE_READONLY));
    SetLastError(0);
    check_num("missing_attributes", GetFileAttributesA("tree\\missing") == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND, GetLastError());
    WIN32_FILE_ATTRIBUTE_DATA ad;
    check("attributes_ex", GetFileAttributesExA("tree\\b.TXT", GetFileExInfoStandard, &ad) && ad.nFileSizeLow == 5 && ad.ftLastWriteTime.dwHighDateTime != 0);

    /* Directories need FILE_FLAG_BACKUP_SEMANTICS. */
    SetLastError(0);
    HANDLE d = CreateFileA("tree\\sub", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    check_num("dir_without_backup_semantics", d == INVALID_HANDLE_VALUE && GetLastError() == ERROR_ACCESS_DENIED, GetLastError());
    d = CreateFileA("tree\\sub", 0, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    FILE_STANDARD_INFO si;
    check("dir_with_backup_semantics", d != INVALID_HANDLE_VALUE && GetFileInformationByHandleEx(d, FileStandardInfo, &si, sizeof(si)) && si.Directory);
    CloseHandle(d);
    SetLastError(0);
    check_num("missing_parent_path_not_found", CreateFileA("nope\\x.txt", GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL) == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PATH_NOT_FOUND, GetLastError());

    /* Hard links and information by handle. */
    check("hard_link", CreateHardLinkA("tree\\a-link.txt", "tree\\a.txt", NULL));
    HANDLE f = CreateFileA("tree\\a.txt", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    BY_HANDLE_FILE_INFORMATION bhi;
    check("info_by_handle_links", GetFileInformationByHandle(f, &bhi) && bhi.nNumberOfLinks == 2 && bhi.nFileSizeLow == 5);
    FILE_BASIC_INFO bi;
    check("basic_info", GetFileInformationByHandleEx(f, FileBasicInfo, &bi, sizeof(bi)) && (bi.FileAttributes & FILE_ATTRIBUTE_NORMAL) && bi.LastWriteTime.QuadPart != 0);
    FILE_STANDARD_INFO sti;
    check("standard_info", GetFileInformationByHandleEx(f, FileStandardInfo, &sti, sizeof(sti)) && sti.EndOfFile.QuadPart == 5 && sti.NumberOfLinks == 2 && !sti.Directory);
    static WCHAR fp[1024];
    DWORD fpl = GetFinalPathNameByHandleW(f, fp, 1024, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    check("final_path_dos", fpl > 10 && wstarts(fp, L"\\\\?\\C:\\") && fp[fpl - 1] == 't' && fp[fpl - 5] == 'a');
    fpl = GetFinalPathNameByHandleW(f, fp, 1024, VOLUME_NAME_NONE);
    check("final_path_no_volume", fpl > 5 && fp[0] == '\\' && fp[1] != '\\');
    check("final_path_too_small", GetFinalPathNameByHandleW(f, fp, 3, 0) > 3);
    FILETIME ct, at, wt;
    check("get_file_time", GetFileTime(f, &ct, &at, &wt) && wt.dwHighDateTime != 0);
    /* Overlapped reads at the end of the file fail with ERROR_HANDLE_EOF. */
    OVERLAPPED ov; zero(&ov, sizeof(ov));
    ov.Offset = 2;
    char buf[16];
    check("overlapped_read", ReadFile(f, buf, sizeof(buf), &got, &ov) && got == 3 && buf[0] == 'p');
    DWORD ovn = 0;
    check("overlapped_result", GetOverlappedResult(f, &ov, &ovn, FALSE) && ovn == 3);
    ov.Offset = 100;
    SetLastError(0);
    check_num("overlapped_read_eof", !ReadFile(f, buf, sizeof(buf), &got, &ov) && GetLastError() == ERROR_HANDLE_EOF, GetLastError());
    check("lock_unlock_file", LockFile(f, 0, 0, 2, 0) && UnlockFile(f, 0, 0, 2, 0));
    CloseHandle(f);

    /* Symbolic links: a reparse point that DeviceIoControl reads back. */
    check("symlink", CreateSymbolicLinkW(L"tree\\a-sym.txt", L"a.txt", SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE));
    a = GetFileAttributesA("tree\\a-sym.txt");
    check_num("symlink_reparse_attribute", a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT), a);
    fh = FindFirstFileW(L"tree\\a-sym.txt", &fdw);
    check("symlink_find_tag", fh != INVALID_HANDLE_VALUE && fdw.dwReserved0 == IO_REPARSE_TAG_SYMLINK);
    FindClose(fh);
    HANDLE l = CreateFileW(L"tree\\a-sym.txt", 0, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, NULL);
    static union { char raw[1024]; DWORD tag; } rp;
    DWORD rpl = 0;
    check("open_reparse_point", l != INVALID_HANDLE_VALUE);
    check("get_reparse_point", DeviceIoControl(l, FSCTL_GET_REPARSE_POINT, NULL, 0, rp.raw, sizeof(rp.raw), &rpl, NULL) && rp.tag == IO_REPARSE_TAG_SYMLINK && rpl > 20);
    if (rpl > 20) {
        WCHAR *path = (WCHAR *)(rp.raw + 20 + *(USHORT *)(rp.raw + 12));
        USHORT plen = *(USHORT *)(rp.raw + 14) / 2;
        check("reparse_print_name", plen == 5 && path[0] == 'a' && path[4] == 't');
    }
    FILE_ATTRIBUTE_TAG_INFO tagi;
    check("attribute_tag_info", GetFileInformationByHandleEx(l, FileAttributeTagInfo, &tagi, sizeof(tagi)) && tagi.ReparseTag == IO_REPARSE_TAG_SYMLINK);
    CloseHandle(l);
    f = CreateFileA("tree\\a.txt", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    SetLastError(0);
    check_num("not_a_reparse_point", !DeviceIoControl(f, FSCTL_GET_REPARSE_POINT, NULL, 0, rp.raw, sizeof(rp.raw), &rpl, NULL) && GetLastError() == ERROR_NOT_A_REPARSE_POINT, GetLastError());
    CloseHandle(f);

    /* Moves and copies. */
    SetLastError(0);
    check_num("move_onto_existing_fails", !MoveFileExA("tree\\noext", "tree\\b.TXT", 0) && GetLastError() == ERROR_ALREADY_EXISTS, GetLastError());
    check("move_replace_existing", MoveFileExA("tree\\noext", "tree\\b.TXT", MOVEFILE_REPLACE_EXISTING) && GetFileAttributesA("tree\\noext") == INVALID_FILE_ATTRIBUTES);
    SetLastError(0);
    check_num("copy_fail_if_exists", !CopyFileA("tree\\a.txt", "tree\\b.TXT", TRUE) && GetLastError() == ERROR_FILE_EXISTS, GetLastError());
    check("copy_file", CopyFileW(L"tree\\a.txt", L"tree\\sub\\copy.txt", FALSE));
    f = CreateFileA("tree\\sub\\copy.txt", GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    zero(buf, sizeof(buf));
    ReadFile(f, buf, sizeof(buf), &got, NULL);
    CloseHandle(f);
    check("copied_contents", got == 5 && seq(buf, "alpha"));
    check("move_file_w", MoveFileW(L"tree\\sub\\copy.txt", L"tree\\moved.txt"));
    SetLastError(0);
    check_num("remove_nonempty_dir", !RemoveDirectoryA("tree") && GetLastError() == ERROR_DIR_NOT_EMPTY, GetLastError());
    check("remove_empty_dir", RemoveDirectoryW(L"tree\\sub") && GetFileAttributesA("tree\\sub") == INVALID_FILE_ATTRIBUTES);

    /* Rename and delete through SetFileInformationByHandle, and FILE_FLAG_DELETE_ON_CLOSE. */
    f = CreateFileA("tree\\moved.txt", GENERIC_READ | GENERIC_WRITE | DELETE, 0, NULL, OPEN_EXISTING, 0, NULL);
    static union { FILE_RENAME_INFO ri; char raw[256]; } rn;
    zero(&rn, sizeof(rn));
    const WCHAR *newname = L"tree\\renamed.txt";
    DWORD nl = 0; while (newname[nl]) { rn.ri.FileName[nl] = newname[nl]; nl++; }
    rn.ri.FileNameLength = nl * 2;
    check("rename_by_handle", SetFileInformationByHandle(f, FileRenameInfo, &rn, sizeof(rn)) && GetFileAttributesA("tree\\renamed.txt") != INVALID_FILE_ATTRIBUTES);
    FILE_END_OF_FILE_INFO eof; eof.EndOfFile.QuadPart = 2;
    check("truncate_by_handle", SetFileInformationByHandle(f, FileEndOfFileInfo, &eof, sizeof(eof)) && GetFileSize(f, NULL) == 2);
    FILE_DISPOSITION_INFO di; di.DeleteFile = TRUE;
    check("dispose_by_handle", SetFileInformationByHandle(f, FileDispositionInfo, &di, sizeof(di)));
    CloseHandle(f);
    check("disposed_on_close", GetFileAttributesA("tree\\renamed.txt") == INVALID_FILE_ATTRIBUTES);
    f = CreateFileA("tree\\temp.txt", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL);
    check("delete_on_close_open", f != INVALID_HANDLE_VALUE && GetFileAttributesA("tree\\temp.txt") != INVALID_FILE_ATTRIBUTES);
    CloseHandle(f);
    check("delete_on_close", GetFileAttributesA("tree\\temp.txt") == INVALID_FILE_ATTRIBUTES);
    /* A new file at the old name of a renamed delete-on-close file must survive the close. */
    f = CreateFileA("tree\\doc.tmp", GENERIC_WRITE, FILE_SHARE_DELETE, NULL, CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL);
    check("rename_marked_file", f != INVALID_HANDLE_VALUE && MoveFileA("tree\\doc.tmp", "tree\\doc-moved.tmp"));
    touch("tree\\doc.tmp", "keep");
    CloseHandle(f);
    check("replacement_survives_close", GetFileAttributesA("tree\\doc.tmp") != INVALID_FILE_ATTRIBUTES);
    DeleteFileA("tree\\doc.tmp");
    DeleteFileA("tree\\doc-moved.tmp");
    /* A duplicate keeps a delete-on-close file until it closes too. */
    f = CreateFileA("tree\\dup.tmp", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL);
    HANDLE dupf = NULL;
    check("duplicate_marked_file", f != INVALID_HANDLE_VALUE && DuplicateHandle(GetCurrentProcess(), f, GetCurrentProcess(), &dupf, 0, FALSE, DUPLICATE_SAME_ACCESS));
    CloseHandle(f);
    check("duplicate_keeps_marked_file", GetFileAttributesA("tree\\dup.tmp") != INVALID_FILE_ATTRIBUTES);
    CloseHandle(dupf);
    check("last_handle_deletes_marked_file", GetFileAttributesA("tree\\dup.tmp") == INVALID_FILE_ATTRIBUTES);
    /* A rename through the original moves the mark the duplicate shares. */
    f = CreateFileA("tree\\dup.tmp", GENERIC_WRITE | DELETE, FILE_SHARE_DELETE, NULL, CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL);
    dupf = NULL;
    DuplicateHandle(GetCurrentProcess(), f, GetCurrentProcess(), &dupf, 0, FALSE, DUPLICATE_SAME_ACCESS);
    zero(&rn, sizeof(rn));
    newname = L"tree\\dup-moved.tmp";
    nl = 0; while (newname[nl]) { rn.ri.FileName[nl] = newname[nl]; nl++; }
    rn.ri.FileNameLength = nl * 2;
    check("rename_marked_duplicate", SetFileInformationByHandle(f, FileRenameInfo, &rn, sizeof(rn)));
    CloseHandle(f);
    CloseHandle(dupf);
    check("duplicate_deletes_the_renamed_file", GetFileAttributesA("tree\\dup-moved.tmp") == INVALID_FILE_ATTRIBUTES);
    DeleteFileA("tree\\dup-moved.tmp");
    /* Two names of one file, each opened with its own mark: both names go. */
    touch("tree\\link-a.tmp", "x");
    CreateHardLinkA("tree\\link-b.tmp", "tree\\link-a.tmp", NULL);
    HANDLE la = CreateFileA("tree\\link-a.tmp", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_DELETE_ON_CLOSE, NULL);
    HANDLE lb = CreateFileA("tree\\link-b.tmp", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_DELETE_ON_CLOSE, NULL);
    CloseHandle(la);
    CloseHandle(lb);
    check("independent_marks_delete_both_links", la != INVALID_HANDLE_VALUE && lb != INVALID_HANDLE_VALUE
          && GetFileAttributesA("tree\\link-a.tmp") == INVALID_FILE_ATTRIBUTES && GetFileAttributesA("tree\\link-b.tmp") == INVALID_FILE_ATTRIBUTES);
    DeleteFileA("tree\\link-a.tmp");
    DeleteFileA("tree\\link-b.tmp");
    /* FileRenameInfo resolves a relative name against RootDirectory. */
    touch("tree\\rootsrc.txt", "r");
    f = CreateFileA("tree\\rootsrc.txt", GENERIC_READ | DELETE, 0, NULL, OPEN_EXISTING, 0, NULL);
    HANDLE dir = CreateFileA("tree", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    zero(&rn, sizeof(rn));
    rn.ri.RootDirectory = dir;
    newname = L"rooted.txt";
    nl = 0; while (newname[nl]) { rn.ri.FileName[nl] = newname[nl]; nl++; }
    rn.ri.FileNameLength = nl * 2;
    check("rename_relative_to_root_directory", f != INVALID_HANDLE_VALUE && dir != INVALID_HANDLE_VALUE
          && SetFileInformationByHandle(f, FileRenameInfo, &rn, sizeof(rn))
          && GetFileAttributesA("tree\\rooted.txt") != INVALID_FILE_ATTRIBUTES && GetFileAttributesA("rooted.txt") == INVALID_FILE_ATTRIBUTES);
    CloseHandle(f);
    CloseHandle(dir);
    DeleteFileA("tree\\rooted.txt");
    DeleteFileA("rooted.txt");

    /* Paths. */
    static char tmpname[MAX_PATH], lp[MAX_PATH], found[MAX_PATH], full[MAX_PATH];
    UINT u = GetTempFileNameA("tree", "rst", 0, tmpname);
    check("temp_file_name", u != 0 && GetFileAttributesA(tmpname) != INVALID_FILE_ATTRIBUTES && contains(tmpname, "tree\\rst") && contains(tmpname, ".TMP"));

    check("long_path_name", GetLongPathNameA("tree\\a.txt", lp, MAX_PATH) == 10 && seq(lp, "tree\\a.txt"));
    SetLastError(0);
    check_num("long_path_missing", GetLongPathNameA("tree\\zzz", lp, MAX_PATH) == 0 && GetLastError() == ERROR_FILE_NOT_FOUND, GetLastError());
    char *part = NULL;
    DWORD sp = SearchPathA("tree", "a", ".txt", MAX_PATH, found, &part);
    check("search_path", sp > 0 && found[0] == 'C' && part && seq(part, "a.txt"));
    /* An explicit "C:\..." directory is one directory: its drive letter is not a folder "C". */
    {
        static char tree_full[MAX_PATH];
        GetFullPathNameA("tree", MAX_PATH, tree_full, NULL);
        CreateDirectoryA("C", NULL);
        touch("C\\probe.txt", "decoy");
        touch("tree\\probe.txt", "real");
        sp = SearchPathA(tree_full, "probe.txt", NULL, MAX_PATH, found, &part);
        check("search_path_keeps_the_drive", sp > 0 && contains(found, "\\tree\\probe.txt"));
        DeleteFileA("C\\probe.txt");
        RemoveDirectoryA("C");
        DeleteFileA("tree\\probe.txt");
    }

    DWORD fl = GetFullPathNameA("tree\\..\\tree\\a.txt", MAX_PATH, full, &part);
    check("full_path_name_a", fl > 0 && full[0] == 'C' && full[1] == ':' && seq(part, "a.txt"));
    static WIN32_FIND_STREAM_DATA sd;
    HANDLE st = FindFirstStreamW(L"tree\\a.txt", FindStreamInfoStandard, &sd, 0);
    check("data_stream", st != INVALID_HANDLE_VALUE && sd.StreamSize.QuadPart == 5 && wseq(sd.cStreamName, L"::$DATA"));
    SetLastError(0);
    check_num("one_stream_only", !FindNextStreamW(st, &sd) && GetLastError() == ERROR_HANDLE_EOF, GetLastError());
    FindClose(st);

    /* Volumes and disk space. */
    ULARGE_INTEGER avail, total, freeb;
    check("disk_free_ex", GetDiskFreeSpaceExA(NULL, &avail, &total, &freeb) && total.QuadPart > 0 && avail.QuadPart <= total.QuadPart);
    DWORD spc, bps, fc, tc;
    check("disk_free", GetDiskFreeSpaceW(L"C:\\", &spc, &bps, &fc, &tc) && bps == 512 && tc > 0);
    char volname[64], fsname[32]; DWORD serial = 0, maxlen = 0, fsflags = 0;
    check("volume_information", GetVolumeInformationA("C:\\", volname, 64, &serial, &maxlen, &fsflags, fsname, 32) && maxlen == 255 && fsname[0]);
    /* rclone sizes its preallocation with NtQueryVolumeInformationFile, found with GetProcAddress. */
    typedef LONG (WINAPI *NtQueryVolumeFn)(HANDLE, void *, void *, ULONG, int);
    NtQueryVolumeFn qv = (NtQueryVolumeFn)(void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQueryVolumeInformationFile");
    HANDLE vf = CreateFileA("tree\\a.txt", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    ULONG_PTR qiosb[2] = {0, 0};
    struct { LONGLONG total, avail; ULONG spc, bps; } fsz = {0, 0, 0, 0};
    LONG qst = qv ? qv(vf, qiosb, &fsz, sizeof(fsz), 3) : -1;
    check_num("nt_volume_size", qst == 0 && fsz.bps == 512 && fsz.spc > 0 && fsz.total > 0 && fsz.avail <= fsz.total && qiosb[1] == sizeof(fsz), (DWORD)qst);
    struct { ULONG attrs; LONG maxlen; ULONG namelen; WCHAR name[32]; } fat = {0, 0, 0, {0}};
    qst = qv ? qv(vf, qiosb, &fat, sizeof(fat), 5) : -1;
    check_num("nt_volume_attributes", qst == 0 && fat.maxlen == 255 && fat.namelen > 0 && fat.name[0] == (WCHAR)fsname[0], (DWORD)qst);
    char qsmall[4];
    qst = qv ? qv(vf, qiosb, qsmall, sizeof(qsmall), 3) : -1;
    check_num("nt_volume_short_buffer", qst == (LONG)0xC0000004, (DWORD)qst);
    CloseHandle(vf);
    check("logical_drives", GetLogicalDrives() == 4);
    check("drive_types", GetDriveTypeA("C:\\") == DRIVE_FIXED && GetDriveTypeA("D:\\") == DRIVE_NO_ROOT_DIR);
    WCHAR vol[64], vol2[64];
    HANDLE vh = FindFirstVolumeW(vol, 64);
    check("find_volume", vh != INVALID_HANDLE_VALUE && wstarts(vol, L"\\\\?\\Volume{"));
    SetLastError(0);
    check_num("one_volume", !FindNextVolumeW(vh, vol2, 64) && GetLastError() == ERROR_NO_MORE_FILES, GetLastError());
    FindVolumeClose(vh);
    check("volume_for_mount_point", GetVolumeNameForVolumeMountPointW(L"C:\\", vol2, 64) && wseq(vol, vol2));
    WCHAR names[16]; DWORD nlen = 0;
    check("volume_path_names", GetVolumePathNamesForVolumeNameW(vol, names, 16, &nlen) && names[0] == 'C' && names[3] == 0 && names[4] == 0);

    finish("glue_files");
}
