/* System information: versions, memory, names and folders, FormatMessage, environment, code
   pages, locale data, date and time formats, time conversions, Local/Global memory, atoms, INI
   files, resources and version information, and NtReadFile/NtWriteFile. Built with
   glue_sysinfo_win64.rc. */
#include "glue_common.h"
#include <winternl.h>

NTSTATUS NTAPI RtlGetVersion(PRTL_OSVERSIONINFOW info);
ULONG NTAPI RtlNtStatusToDosError(NTSTATUS status);
NTSTATUS NTAPI NtWriteFile(HANDLE, HANDLE, PIO_APC_ROUTINE, PVOID, PIO_STATUS_BLOCK, PVOID, ULONG, PLARGE_INTEGER, PULONG);
NTSTATUS NTAPI NtReadFile(HANDLE, HANDLE, PIO_APC_ROUTINE, PVOID, PIO_STATUS_BLOCK, PVOID, ULONG, PLARGE_INTEGER, PULONG);
PPEB NTAPI RtlGetCurrentPeb(void);
HRESULT WINAPI WerSetFlags(DWORD flags);
HRESULT WINAPI WerGetFlags(HANDLE process, PDWORD flags);

static WCHAR g_wbuf[1024];
static char g_buf[1024];

/* Locale names, preferred UI languages, the processor layout and RtlGetNtVersionNumbers. */
void WINAPI RtlGetNtVersionNumbers(DWORD *major, DWORD *minor, DWORD *build);
static void locale_names_and_processors(void) {
    static WCHAR nm[LOCALE_NAME_MAX_LENGTH];
    check("locale_name_to_lcid", LocaleNameToLCID(L"de-DE", 0) == 0x0407 && LocaleNameToLCID(L"xx-YY", 0) == 0);
    check("lcid_to_locale_name", LCIDToLocaleName(0x040C, nm, LOCALE_NAME_MAX_LENGTH, 0) == 6 && wseq(nm, L"fr-FR"));
    check("is_valid_locale_name", IsValidLocaleName(L"en-US") && IsValidLocaleName(L"ja-JP") && !IsValidLocaleName(L"xx-YY"));
    check("resolve_locale_name", ResolveLocaleName(L"de", nm, LOCALE_NAME_MAX_LENGTH) == 6 && wseq(nm, L"de-DE"));
    /* L"" is LOCALE_NAME_INVARIANT (LCID 0x7F); NULL is the user default. */
    check("locale_invariant", LocaleNameToLCID(L"", 0) == LOCALE_INVARIANT && LocaleNameToLCID(NULL, 0) == 0x0409
          && LCIDToLocaleName(LOCALE_INVARIANT, nm, LOCALE_NAME_MAX_LENGTH, 0) == 1 && nm[0] == 0 && IsValidLocaleName(L""));
    ULONG num = 0, cch = 0;
    check("preferred_ui_languages_size", GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &num, NULL, &cch) && num == 1 && cch == 7);
    static WCHAR langs[16];
    cch = 16;
    check("preferred_ui_languages", GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &num, langs, &cch) && wseq(langs, L"en-US") && langs[6] == 0);
    /* The count says how many languages of the list were taken; NULL clears the list. */
    ULONG set_n = 9;
    check("set_process_ui_languages", SetProcessPreferredUILanguages(MUI_LANGUAGE_NAME, L"en-US\0", &set_n) && set_n == 1
          && (set_n = 9, SetProcessPreferredUILanguages(MUI_LANGUAGE_NAME, L"de-DE\0xx-YY\0en-US\0", &set_n)) && set_n == 2
          && (set_n = 9, SetProcessPreferredUILanguages(MUI_LANGUAGE_ID, L"0409\0", &set_n)) && set_n == 1
          && (set_n = 9, SetProcessPreferredUILanguages(MUI_LANGUAGE_NAME, NULL, &set_n)) && set_n == 0);
    check("set_thread_ui_language", SetThreadUILanguage(0) == 0x0409 && SetThreadUILanguage(0x0407) == 0x0407);
    DWORD len = 0;
    SetLastError(0);
    check_num("lpi_ex_size", !GetLogicalProcessorInformationEx(RelationAll, NULL, &len) && GetLastError() == ERROR_INSUFFICIENT_BUFFER && len > 0, len);
    static BYTE lpi[16384];
    len = sizeof lpi;
    BOOL ok = GetLogicalProcessorInformationEx(RelationAll, (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)lpi, &len);
    DWORD cores = 0, groups = 0, active = 0, at = 0;
    unsigned long long bits = 0;
    while (ok && at < len) {
        SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *r = (SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *)(lpi + at);
        if (r->Relationship == RelationProcessorCore) { cores++; bits |= r->Processor.GroupMask[0].Mask; }
        if (r->Relationship == RelationGroup) { groups++; active = r->Group.GroupInfo[0].ActiveProcessorCount; }
        at += r->Size;
    }
    DWORD logical = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS), set = 0;
    for (; bits; bits &= bits - 1) set++;
    check_num("lpi_ex_layout", ok && cores >= 1 && groups == 1 && active == logical && set == logical, cores);
    DWORD maj = 0, mnr = 0, bld = 0;
    RtlGetNtVersionNumbers(&maj, &mnr, &bld);
    check("rtl_get_nt_version_numbers", maj == 10 && mnr == 0 && (bld & 0xFFFF) == 19045 && (bld >> 28) == 0xF);
}

/* Appends through a handle of its own with FILE_WRITE_TO_END_OF_FILE. */
#define APPENDS 4000
static DWORD WINAPI append_worker(LPVOID arg) {
    (void)arg;
    HANDLE h = CreateFileA("append.bin", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    for (int i = 0; i < APPENDS; i++) {
        IO_STATUS_BLOCK io;
        LARGE_INTEGER end; end.QuadPart = -1;
        NtWriteFile(h, NULL, NULL, NULL, &io, (PVOID)"abcd", 4, &end, NULL);
    }
    CloseHandle(h);
    return 0;
}

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);

    /* Versions: Windows 10 22H2. */
    OSVERSIONINFOEXW vi; zero(&vi, sizeof(vi)); vi.dwOSVersionInfoSize = sizeof(vi);
    check("version_ex", GetVersionExW((OSVERSIONINFOW *)&vi) && vi.dwMajorVersion == 10 && vi.dwMinorVersion == 0 && vi.dwBuildNumber == 19045 && vi.wProductType == VER_NT_WORKSTATION);
    DWORD v = GetVersion();
    check_num("get_version", (v & 0xFF) == 10 && ((v >> 16) & 0xFFFF) == 19045, v);
    /* SetSearchPathMode: safe search on or off, until a mode is made permanent */
    SetLastError(0);
    check_num("search_path_mode_invalid", !SetSearchPathMode(0) && GetLastError() == ERROR_INVALID_PARAMETER, GetLastError());
    check("search_path_mode_safe", SetSearchPathMode(BASE_SEARCH_PATH_ENABLE_SAFE_SEARCHMODE) && SetSearchPathMode(BASE_SEARCH_PATH_DISABLE_SAFE_SEARCHMODE));
    SetLastError(0);
    check_num("search_path_mode_permanent_disable", !SetSearchPathMode(BASE_SEARCH_PATH_DISABLE_SAFE_SEARCHMODE | BASE_SEARCH_PATH_PERMANENT) &&
              GetLastError() == ERROR_INVALID_PARAMETER, GetLastError());
    check("search_path_mode_not_locked", SetSearchPathMode(BASE_SEARCH_PATH_DISABLE_SAFE_SEARCHMODE));
    /* SearchPath without a path finds a file in the current folder before the same name on
       PATH ("sh.exe" is /bin/sh there), and in safe search mode after it */
    {
        WCHAR here[MAX_PATH], planted[MAX_PATH], found[MAX_PATH];
        GetCurrentDirectoryW(MAX_PATH, here);
        CreateDirectoryW(L"search_cwd", NULL);
        SetCurrentDirectoryW(L"search_cwd");
        CloseHandle(CreateFileW(L"sh.exe", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL));
        GetFullPathNameW(L"sh.exe", MAX_PATH, planted, NULL);
        check("search_path_current_folder_first", SearchPathW(NULL, L"sh.exe", NULL, MAX_PATH, found, NULL) && wseq(found, planted));
        SetSearchPathMode(BASE_SEARCH_PATH_ENABLE_SAFE_SEARCHMODE);
        check("search_path_safe_mode_current_folder_last", SearchPathW(NULL, L"sh.exe", NULL, MAX_PATH, found, NULL) && !wseq(found, planted));
        SetSearchPathMode(BASE_SEARCH_PATH_DISABLE_SAFE_SEARCHMODE);
        DeleteFileW(L"sh.exe");
        SetCurrentDirectoryW(here);
        RemoveDirectoryW(L"search_cwd");
    }
    check("search_path_mode_permanent", SetSearchPathMode(BASE_SEARCH_PATH_ENABLE_SAFE_SEARCHMODE | BASE_SEARCH_PATH_PERMANENT));
    check("search_path_mode_permanent_again", SetSearchPathMode(BASE_SEARCH_PATH_ENABLE_SAFE_SEARCHMODE | BASE_SEARCH_PATH_PERMANENT));
    SetLastError(0);
    check_num("search_path_mode_locked", !SetSearchPathMode(BASE_SEARCH_PATH_DISABLE_SAFE_SEARCHMODE) && GetLastError() == ERROR_ACCESS_DENIED, GetLastError());
    RTL_OSVERSIONINFOW rv; zero(&rv, sizeof(rv)); rv.dwOSVersionInfoSize = sizeof(rv);
    check("rtl_get_version", RtlGetVersion(&rv) == 0 && rv.dwMajorVersion == 10 && rv.dwBuildNumber == 19045);
    /* The thread locale: SetThreadLocale changes what GetThreadLocale returns on this thread;
       LOCALE_USER_DEFAULT is the user's locale, and an LCID without a language is refused. */
    check_num("thread_locale_default", GetThreadLocale() == 0x0409, GetThreadLocale());
    check_num("set_thread_locale", SetThreadLocale(0x0407) && GetThreadLocale() == 0x0407, GetThreadLocale());
    SetLastError(0);
    check_num("set_thread_locale_invalid", !SetThreadLocale(0) && GetLastError() == ERROR_INVALID_PARAMETER && GetThreadLocale() == 0x0407, GetLastError());
    check_num("set_thread_locale_user_default", SetThreadLocale(LOCALE_USER_DEFAULT) && GetThreadLocale() == 0x0409, GetThreadLocale());
    OSVERSIONINFOEXW want; zero(&want, sizeof(want)); want.dwOSVersionInfoSize = sizeof(want);
    want.dwMajorVersion = 6; want.dwMinorVersion = 1;
    DWORDLONG mask = VerSetConditionMask(VerSetConditionMask(0, VER_MAJORVERSION, VER_GREATER_EQUAL), VER_MINORVERSION, VER_GREATER_EQUAL);
    check("verify_at_least_win7", VerifyVersionInfoW(&want, VER_MAJORVERSION | VER_MINORVERSION, mask));
    want.dwMajorVersion = 11;
    SetLastError(0);
    check_num("verify_not_win11", !VerifyVersionInfoW(&want, VER_MAJORVERSION | VER_MINORVERSION, mask) && GetLastError() == ERROR_OLD_WIN_VERSION, GetLastError());
    SYSTEM_INFO si;
    GetNativeSystemInfo(&si);
    check("native_system_info", si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64 && si.dwNumberOfProcessors >= 1 && si.dwAllocationGranularity == 65536 && si.lpMaximumApplicationAddress != NULL);

    /* Memory, names and folders. */
    MEMORYSTATUSEX ms; ms.dwLength = sizeof(ms);
    check("memory_status_ex", GlobalMemoryStatusEx(&ms) && ms.ullTotalPhys > 0 && ms.ullAvailPhys <= ms.ullTotalPhys && ms.dwMemoryLoad <= 100);
    ms.dwLength = 12;
    SetLastError(0);
    check_num("memory_status_bad_length", !GlobalMemoryStatusEx(&ms) && GetLastError() == ERROR_INVALID_PARAMETER, GetLastError());
    DWORD sz = 2;
    SetLastError(0);
    check_num("computer_name_too_small", !GetComputerNameExW(ComputerNameDnsHostname, g_wbuf, &sz) && GetLastError() == ERROR_MORE_DATA && sz > 1, GetLastError());
    sz = 1024;
    check("computer_name", GetComputerNameExW(ComputerNameDnsHostname, g_wbuf, &sz) && sz > 0 && g_wbuf[sz] == 0);
    check("system_directory", GetSystemDirectoryA(g_buf, sizeof(g_buf)) == 10 && seq(g_buf, "C:\\usr\\lib"));
    check("windows_directory", GetWindowsDirectoryW(g_wbuf, 1024) == 6 && wseq(g_wbuf, L"C:\\usr"));
    check("system_directory_size", GetSystemDirectoryA(g_buf, 3) == 11);
    check("module_file_name_a", GetModuleFileNameA(NULL, g_buf, sizeof(g_buf)) > 3 && g_buf[1] == ':');
    UINT old_mode = SetErrorMode(SEM_FAILCRITICALERRORS);
    check("error_mode", SetErrorMode(old_mode) == SEM_FAILCRITICALERRORS);

    /* FormatMessage. */
    DWORD n = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, ERROR_FILE_NOT_FOUND, 0, g_buf, sizeof(g_buf), NULL);
    check("format_system_message", n > 0 && seq(g_buf, "The system cannot find the file specified.\r\n"));
    LPWSTR alloc = NULL;
    n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_MAX_WIDTH_MASK, NULL, ERROR_ACCESS_DENIED, 0, (LPWSTR)&alloc, 0, NULL);
    check("format_allocate_buffer", n > 0 && alloc && wseq(alloc, L"Access is denied."));
    check("local_free_message", LocalFree(alloc) == NULL);
    DWORD_PTR args[2] = { (DWORD_PTR)"disk", 42 };
    n = FormatMessageA(FORMAT_MESSAGE_FROM_STRING | FORMAT_MESSAGE_ARGUMENT_ARRAY, "%1 has %2!d! items%%%n", 0, 0, g_buf, sizeof(g_buf), (va_list *)args);
    check("format_inserts", seq(g_buf, "disk has 42 items%\r\n"));
    if (!seq(g_buf, "disk has 42 items%\r\n")) { put("  got "); put(g_buf); put("\n"); }
    n = FormatMessageA(FORMAT_MESSAGE_FROM_STRING | FORMAT_MESSAGE_IGNORE_INSERTS, "keep %1 as is", 0, 0, g_buf, sizeof(g_buf), NULL);
    check("format_ignore_inserts", seq(g_buf, "keep %1 as is"));
    SetLastError(0);
    check_num("format_unknown_message", FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM, NULL, 0x12345, 0, g_buf, sizeof(g_buf), NULL) == 0 && GetLastError() == ERROR_MR_MID_NOT_FOUND, GetLastError());

    /* Environment: names are case-insensitive. */
    check("set_env", SetEnvironmentVariableA("RosettostVar", "x1"));
    n = GetEnvironmentVariableW(L"ROSETTOSTVAR", g_wbuf, 1024);
    check("env_case_insensitive", n == 2 && wseq(g_wbuf, L"x1"));
    n = ExpandEnvironmentStringsA("%rosettostvar%-%NO_SUCH_VAR_X%", g_buf, sizeof(g_buf));
    check("expand_env", n == 19 && seq(g_buf, "x1-%NO_SUCH_VAR_X%"));
    check("delete_env", SetEnvironmentVariableW(L"ROSETTOSTVAR", NULL) && GetEnvironmentVariableA("RosettostVar", g_buf, sizeof(g_buf)) == 0 && GetLastError() == ERROR_ENVVAR_NOT_FOUND);

    /* Code pages. */
    WCHAR w[4];
    check("cp1252_euro", MultiByteToWideChar(1252, 0, "\x80", 1, w, 4) == 1 && w[0] == 0x20AC);
    char mb[8];
    WCHAR box[2] = { 0x2500, 0 };
    check("cp437_box", WideCharToMultiByte(437, 0, box, 1, mb, 8, NULL, NULL) == 1 && (unsigned char)mb[0] == 0xC4);
    BOOL used = FALSE;
    WCHAR snow[2] = { 0x2603, 0 };
    check("cp1252_default_char", WideCharToMultiByte(1252, 0, snow, 1, mb, 8, "#", &used) == 1 && mb[0] == '#' && used);
    SetLastError(0);
    check_num("utf8_invalid", MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, "\xC3\x28", 2, w, 4) == 0 && GetLastError() == ERROR_NO_UNICODE_TRANSLATION, GetLastError());
    SetLastError(0);
    check_num("utf8_surrogate_invalid", MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, "\xED\xA0\x80", 3, NULL, 0) == 0 && GetLastError() == ERROR_NO_UNICODE_TRANSLATION, GetLastError());
    check("utf8_overlong_invalid", MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, "\xE0\x80\xAF", 3, w, 4) == 0);
    check("utf8_beyond_unicode_invalid", MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, "\xF4\x90\x80\x80", 4, w, 4) == 0);
    check("utf8_four_byte_valid", MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, "\xF0\x9F\x98\x80", 4, w, 4) == 2);
    check("utf8_size",MultiByteToWideChar(CP_UTF8, 0, "h\xC3\xA9", -1, NULL, 0) == 3);
    check("valid_code_pages", IsValidCodePage(65001) && IsValidCodePage(1252) && !IsValidCodePage(932));

    /* Locale and formats (en-US). */
    check("locale_iso_name", GetLocaleInfoA(LOCALE_USER_DEFAULT, LOCALE_SISO639LANGNAME, g_buf, sizeof(g_buf)) == 3 && seq(g_buf, "en"));
    DWORD first_day = 99;
    check("locale_number", GetLocaleInfoW(LOCALE_USER_DEFAULT, LOCALE_IFIRSTDAYOFWEEK | LOCALE_RETURN_NUMBER, (LPWSTR)&first_day, 2) == 2 && first_day == 6);
    check("locale_ex_name", GetLocaleInfoEx(L"en-US", LOCALE_SNAME, g_wbuf, 1024) == 6 && wseq(g_wbuf, L"en-US"));
    SYSTEMTIME st; zero(&st, sizeof(st));
    st.wYear = 2024; st.wMonth = 3; st.wDay = 5; st.wHour = 14; st.wMinute = 7; st.wSecond = 9;
    n = GetDateFormatA(LOCALE_USER_DEFAULT, 0, &st, "dddd, MMMM d, yyyy", g_buf, sizeof(g_buf));
    check("date_picture", n == 23 && seq(g_buf, "Tuesday, March 5, 2024"));
    n = GetDateFormatW(LOCALE_USER_DEFAULT, DATE_SHORTDATE, &st, NULL, g_wbuf, 1024);
    check("short_date", wseq(g_wbuf, L"3/5/2024"));
    GetTimeFormatA(LOCALE_USER_DEFAULT, 0, &st, NULL, g_buf, sizeof(g_buf));
    check("time_default", seq(g_buf, "2:07:09 PM"));
    GetTimeFormatEx(NULL, TIME_NOSECONDS, &st, NULL, g_wbuf, 1024);
    check("time_no_seconds", wseq(g_wbuf, L"2:07 PM"));
    GetTimeFormatA(LOCALE_USER_DEFAULT, 0, &st, "HH'h'mm", g_buf, sizeof(g_buf));
    check("time_picture_literal", seq(g_buf, "14h07"));
    check("compare_ordinal_ci", CompareStringOrdinal(L"abc", -1, L"ABD", -1, TRUE) == CSTR_LESS_THAN && CompareStringOrdinal(L"abc", -1, L"ABC", -1, TRUE) == CSTR_EQUAL);

    /* Time conversions. */
    FILETIME ft, back, local;
    st.wSecond = 10; /* DOS times have two-second steps */
    SystemTimeToFileTime(&st, &ft);
    WORD dd = 0, dt = 0;
    check("dos_date_time", FileTimeToDosDateTime(&ft, &dd, &dt) && DosDateTimeToFileTime(dd, dt, &back) && CompareFileTime(&ft, &back) == 0);
    check("local_round_trip", FileTimeToLocalFileTime(&ft, &local) && LocalFileTimeToFileTime(&local, &back) && CompareFileTime(&ft, &back) == 0);
    back.dwLowDateTime++;
    check("compare_file_time", CompareFileTime(&ft, &back) == -1 && CompareFileTime(&back, &ft) == 1);
    SYSTEMTIME lt;
    GetLocalTime(&lt);
    check("local_time", lt.wYear >= 2024 && lt.wMonth >= 1 && lt.wMonth <= 12);

    /* Strings. */
    check("mul_div", MulDiv(10, 3, 4) == 8 && MulDiv(-10, 3, 4) == -8 && MulDiv(1, 2, 0) == -1);
    check("lstrcmpi", lstrcmpiW(L"Hello", L"hello") == 0 && lstrcmpW(L"a", L"b") < 0 && lstrcmpiA("B", "a") > 0);
    lstrcpynW(g_wbuf, L"truncate me", 6);
    check("lstrcpyn", wseq(g_wbuf, L"trunc") && lstrlenW(g_wbuf) == 5);

    /* Local and Global memory. */
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, 16);
    unsigned char *pg = (unsigned char *)GlobalLock(hg);
    check("global_alloc_zeroed", pg && pg[0] == 0 && pg[15] == 0 && GlobalSize(hg) == 16);
    GlobalUnlock(hg);
    check("global_free", GlobalFree(hg) == NULL);
    HLOCAL hl = LocalAlloc(LMEM_FIXED, 8);
    check("local_alloc", hl && LocalSize(hl) == 8 && LocalFree(hl) == NULL);

    /* Atoms. */
    ATOM a = GlobalAddAtomW(L"rosettost-atom");
    check("add_atom", a >= 0xC000 && GlobalFindAtomW(L"ROSETTOST-ATOM") == a);
    check("atom_name", GlobalGetAtomNameW(a, g_wbuf, 1024) == 14 && wseq(g_wbuf, L"rosettost-atom"));
    check("integer_atom", GlobalAddAtomA("#123") == 123);
    GlobalDeleteAtom(a);
    check("delete_atom", GlobalFindAtomW(L"rosettost-atom") == 0);

    /* INI files. */
    check("ini_write", WritePrivateProfileStringW(L"Main", L"Key", L"Value", L".\\fixture.ini") && WritePrivateProfileStringW(L"Main", L"Count", L"42", L".\\fixture.ini") && WritePrivateProfileStringA("Other", "x", "\"quoted\"", ".\\fixture.ini"));
    n = GetPrivateProfileStringW(L"main", L"KEY", L"dflt", g_wbuf, 1024, L".\\fixture.ini");
    check("ini_read_case_insensitive", n == 5 && wseq(g_wbuf, L"Value"));
    check("ini_int", GetPrivateProfileIntW(L"Main", L"Count", 7, L".\\fixture.ini") == 42 && GetPrivateProfileIntW(L"Main", L"Nope", 7, L".\\fixture.ini") == 7);
    GetPrivateProfileStringA("Other", "x", "", g_buf, sizeof(g_buf), ".\\fixture.ini");
    check("ini_quotes_stripped", seq(g_buf, "quoted"));
    n = GetPrivateProfileStringA("Main", "Missing", "  dflt  ", g_buf, sizeof(g_buf), ".\\fixture.ini");
    check("ini_default_trimmed", n == 6 && seq(g_buf, "  dflt"));
    n = GetPrivateProfileStringA(NULL, NULL, "", g_buf, sizeof(g_buf), ".\\fixture.ini");
    check("ini_section_names", n == 11 && seq(g_buf, "Main") && seq(g_buf + 5, "Other"));
    check("ini_replace", WritePrivateProfileStringA("Main", "key", "New", ".\\fixture.ini") && GetPrivateProfileStringA("Main", "Key", "", g_buf, sizeof(g_buf), ".\\fixture.ini") == 3 && seq(g_buf, "New"));
    check("ini_delete_key", WritePrivateProfileStringA("Main", "Key", NULL, ".\\fixture.ini") && GetPrivateProfileStringA("Main", "Key", "gone", g_buf, sizeof(g_buf), ".\\fixture.ini") == 4);
    n = GetPrivateProfileSectionW(L"Main", g_wbuf, 1024, L".\\fixture.ini");
    check("ini_section", n == 9 && wseq(g_wbuf, L"Count=42") && g_wbuf[9] == 0);
    check("ini_delete_section", WritePrivateProfileStringA("Other", NULL, NULL, ".\\fixture.ini") && GetPrivateProfileStringA("Other", "x", "none", g_buf, sizeof(g_buf), ".\\fixture.ini") == 4);

    /* Resources and version information from this program's own image. */
    HRSRC r = FindResourceW(NULL, MAKEINTRESOURCEW(7), (LPCWSTR)RT_RCDATA);
    check("find_resource", r != NULL && SizeofResource(NULL, r) >= 12);
    const char *data = (const char *)LockResource(LoadResource(NULL, r));
    check("resource_data", data && seq(data, "fixture-data"));
    SetLastError(0);
    check_num("missing_resource", FindResourceA(NULL, MAKEINTRESOURCEA(99), (LPCSTR)RT_RCDATA) == NULL && GetLastError() == ERROR_RESOURCE_NAME_NOT_FOUND, GetLastError());
    /* an activation context from a manifest resource needs that resource */
    ACTCTXW ac;
    zero(&ac, sizeof ac);
    ac.cbSize = sizeof ac;
    ac.dwFlags = ACTCTX_FLAG_HMODULE_VALID | ACTCTX_FLAG_RESOURCE_NAME_VALID;
    ac.hModule = GetModuleHandleW(NULL);
    ac.lpResourceName = MAKEINTRESOURCEW(2);
    HANDLE actx = CreateActCtxW(&ac);
    check("actctx_from_resource", actx != INVALID_HANDLE_VALUE && actx != NULL);
    if (actx != INVALID_HANDLE_VALUE) ReleaseActCtx(actx);
    ac.lpResourceName = MAKEINTRESOURCEW(77);
    check("actctx_missing_resource", CreateActCtxW(&ac) == INVALID_HANDLE_VALUE);
    GetModuleFileNameW(NULL, g_wbuf, 1024);
    DWORD handle = 0, vsize = GetFileVersionInfoSizeW(g_wbuf, &handle);
    static unsigned char vblock[8192];
    check("version_info_size", vsize > 0 && vsize <= sizeof(vblock));
    check("version_info", GetFileVersionInfoW(g_wbuf, 0, vsize, vblock));
    VS_FIXEDFILEINFO *fixed = NULL; UINT flen = 0;
    check("version_fixed", VerQueryValueW(vblock, L"\\", (LPVOID *)&fixed, &flen) && fixed && fixed->dwSignature == 0xFEEF04BD && fixed->dwFileVersionMS == 0x00010002 && fixed->dwFileVersionLS == 0x00030004);
    LPWSTR product = NULL; UINT plen = 0;
    check("version_string", VerQueryValueW(vblock, L"\\StringFileInfo\\040904B0\\ProductName", (LPVOID *)&product, &plen) && product && wseq(product, L"Rosettost Fixture"));
    DWORD *trans = NULL; UINT tlen = 0;
    check("version_translation", VerQueryValueW(vblock, L"\\VarFileInfo\\Translation", (LPVOID *)&trans, &tlen) && tlen == 4 && *trans == 0x04B00409);
    SetLastError(0);
    check_num("other_file_version", GetFileVersionInfoSizeW(L"C:\\usr\\lib", &handle) == 0 && GetLastError() == ERROR_RESOURCE_TYPE_NOT_FOUND, GetLastError());

    /* NtWriteFile / NtReadFile. */
    HANDLE f = CreateFileA("nt.bin", GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    IO_STATUS_BLOCK io;
    NTSTATUS s = NtWriteFile(f, NULL, NULL, NULL, &io, (PVOID)"ntdata", 6, NULL, NULL);
    check("nt_write", s == 0 && io.Information == 6);
    LARGE_INTEGER off; off.QuadPart = 2;
    char rb[8] = { 0 };
    s = NtReadFile(f, NULL, NULL, NULL, &io, rb, 8, &off, NULL);
    check("nt_read_at_offset", s == 0 && io.Information == 4 && rb[0] == 'd');
    off.QuadPart = 100;
    s = NtReadFile(f, NULL, NULL, NULL, &io, rb, 8, &off, NULL);
    check_num("nt_read_eof", (ULONG)s == 0xC0000011u && io.Information == 0, (ULONG)s);
    check("nt_status_to_dos", RtlNtStatusToDosError((NTSTATUS)0xC0000011) == ERROR_HANDLE_EOF && RtlNtStatusToDosError((NTSTATUS)0xC0000034) == ERROR_FILE_NOT_FOUND);
    /* ByteOffset FILE_WRITE_TO_END_OF_FILE (-1) appends, wherever the file pointer is. */
    SetFilePointer(f, 0, NULL, FILE_BEGIN);
    off.QuadPart = -1;
    s = NtWriteFile(f, NULL, NULL, NULL, &io, (PVOID)"Z", 1, &off, NULL);
    off.QuadPart = 0;
    char all[8] = { 0 };
    NtReadFile(f, NULL, NULL, NULL, &io, all, 8, &off, NULL);
    check_num("nt_write_to_end_of_file", s == 0 && io.Information == 7 && seq(all, "ntdataZ"), io.Information);
    CloseHandle(f);
    {
        HANDLE ap = CreateFileA("append.bin", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, CREATE_ALWAYS, 0, NULL);
        HANDLE t1 = CreateThread(NULL, 0, append_worker, NULL, 0, NULL);
        HANDLE t2 = CreateThread(NULL, 0, append_worker, NULL, 0, NULL);
        WaitForSingleObject(t1, 60000);
        WaitForSingleObject(t2, 60000);
        CloseHandle(t1);
        CloseHandle(t2);
        LARGE_INTEGER sz; sz.QuadPart = 0;
        GetFileSizeEx(ap, &sz);
        check_num("concurrent_appends_keep_every_write", sz.QuadPart == 2 * APPENDS * 4, (unsigned long long)sz.QuadPart);
        CloseHandle(ap);
    }

    /* NtQuerySystemInformation: SystemBasicInformation matches GetSystemInfo, a short buffer
       gets STATUS_INFO_LENGTH_MISMATCH and the needed size, and a class it doesn't answer gets
       STATUS_INVALID_INFO_CLASS rather than success with nothing written. */
    SYSTEM_INFO nsi; GetSystemInfo(&nsi);
    unsigned char sbi[0x40]; ULONG sbi_len = 0;
    for (int i = 0; i < 0x40; i++) sbi[i] = 0xCC;
    s = NtQuerySystemInformation((SYSTEM_INFORMATION_CLASS)0, sbi, sizeof(sbi), &sbi_len);
    check_num("nt_query_basic", s == 0 && sbi_len == 0x40 && *(ULONG *)(sbi + 8) == nsi.dwPageSize && *(ULONG *)(sbi + 0x18) == nsi.dwAllocationGranularity && sbi[0x38] == (unsigned char)nsi.dwNumberOfProcessors && *(ULONG_PTR *)(sbi + 0x30) == nsi.dwActiveProcessorMask && *(ULONG *)(sbi + 0xC) != 0, (ULONG)s);
    sbi_len = 0;
    s = NtQuerySystemInformation((SYSTEM_INFORMATION_CLASS)0, sbi, 8, &sbi_len);
    check_num("nt_query_basic_short", (ULONG)s == 0xC0000004u && sbi_len == 0x40, (ULONG)s);
    s = NtQuerySystemInformation((SYSTEM_INFORMATION_CLASS)0x40, sbi, sizeof(sbi), &sbi_len);
    check_num("nt_query_unknown_class", (ULONG)s == 0xC0000003u, (ULONG)s);

    /* Virtual memory with real protections. */
    SYSTEM_INFO msi; GetSystemInfo(&msi);
    DWORD psz = msi.dwPageSize;
    /* Windows' pages are 4 KiB and regions start on 64 KiB boundaries, whatever the host's page
       size (16 KiB on Apple Silicon). */
    check_num("page_size_4k", psz == 4096 && msi.dwAllocationGranularity == 65536, psz);
    /* Each query result is captured before check_num, so a failure prints what the call
       returned. */
    MEMORY_BASIC_INFORMATION pmb;
    memset(&pmb, 0, sizeof(pmb));
    /* a size that wraps around when rounded up to a page gets no memory */
    void *huge = VirtualAlloc(NULL, (SIZE_T)-1, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    check_num("alloc_size_max_fails", huge == NULL, (unsigned long long)(ULONG_PTR)huge);
    char *one =(char *)VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    BOOL got = one && VirtualQuery(one, &pmb, sizeof(pmb));
    check_num("one_page_region", got && ((ULONG_PTR)one & 0xFFFF) == 0 && pmb.RegionSize == 4096 && pmb.State == MEM_COMMIT,
              (unsigned long long)pmb.RegionSize);
    memset(&pmb, 0, sizeof(pmb));
    got = one && VirtualQuery(one + 4096, &pmb, sizeof(pmb));
    check_num("past_one_page_is_free", got && pmb.State == MEM_FREE, pmb.State);
    DWORD pold = 0;
    SetLastError(0);
    BOOL pdone = one && VirtualProtect(one + 4096, 4096, PAGE_READONLY, &pold);
    DWORD perr = GetLastError();
    check_num("protect_past_region_fails", one && !pdone && perr == ERROR_INVALID_ADDRESS, perr);
    check("one_page_release", one && VirtualFree(one, 0, MEM_RELEASE));
    /* Two one-page regions 64 KiB apart leave one free range of 60 KiB between them, host page
       padding included. */
    char *pair = (char *)VirtualAlloc(NULL, 0x20000, MEM_RESERVE, PAGE_NOACCESS);
    char *rlo = NULL, *rhi = NULL;
    if (pair && VirtualFree(pair, 0, MEM_RELEASE)) {
        rlo = (char *)VirtualAlloc(pair, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        rhi = (char *)VirtualAlloc(pair + 0x10000, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    }
    memset(&pmb, 0, sizeof(pmb));
    got = rlo && rhi && VirtualQuery(rlo + 4096, &pmb, sizeof(pmb));
    check_num("free_range_between_regions", rlo == pair && rhi == pair + 0x10000 && got && pmb.State == MEM_FREE && pmb.RegionSize == 0x10000 - 4096,
              (unsigned long long)pmb.RegionSize);
    if (rlo) VirtualFree(rlo, 0, MEM_RELEASE);
    if (rhi) VirtualFree(rhi, 0, MEM_RELEASE);
    char *three = (char *)VirtualAlloc(NULL, 3 * 4096, MEM_RESERVE, PAGE_NOACCESS);
    memset(&pmb, 0, sizeof(pmb));
    got = three && VirtualQuery(three, &pmb, sizeof(pmb));
    check_num("three_page_reservation", got && pmb.RegionSize == 3 * 4096 && pmb.State == MEM_RESERVE, (unsigned long long)pmb.RegionSize);
    check("three_page_release", three && VirtualFree(three, 0, MEM_RELEASE));
    char *vr = (char *)VirtualAlloc(NULL, 16 * psz, MEM_RESERVE, PAGE_NOACCESS);
    MEMORY_BASIC_INFORMATION mbi;
    check("query_reserved", vr && VirtualQuery(vr, &mbi, sizeof(mbi)) == sizeof(mbi) && mbi.State == MEM_RESERVE && mbi.AllocationBase == vr && mbi.RegionSize == 16 * psz);
    char *vc = (char *)VirtualAlloc(vr + psz, psz, MEM_COMMIT, PAGE_READWRITE);
    if (vc) vc[0] = 42;
    check("query_committed", vc == vr + psz && VirtualQuery(vc, &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT && mbi.Protect == PAGE_READWRITE && mbi.RegionSize == psz && mbi.Type == MEM_PRIVATE);
    DWORD oldp = 0;
    check("protect_read_only", VirtualProtect(vc, psz, PAGE_READONLY, &oldp) && oldp == PAGE_READWRITE && VirtualQuery(vc, &mbi, sizeof(mbi)) && mbi.Protect == PAGE_READONLY && vc[0] == 42);
    /* The dynamic code policy (ProhibitDynamicCode) refuses executable protections and leaves
       the old one in place. */
    SetLastError(0);
    check_num("protect_executable_blocked", !VirtualProtect(vc, psz, PAGE_EXECUTE_READWRITE, &oldp) && GetLastError() == ERROR_DYNAMIC_CODE_BLOCKED &&
              VirtualQuery(vc, &mbi, sizeof(mbi)) && mbi.Protect == PAGE_READONLY, GetLastError());
    check("protect_back", VirtualProtect(vc, psz, PAGE_READWRITE, &oldp) && oldp == PAGE_READONLY);
    vc[1] = 1;
    SetLastError(0);
    check_num("alloc_executable_blocked", !VirtualAlloc(NULL, psz, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READ) && GetLastError() == ERROR_DYNAMIC_CODE_BLOCKED, GetLastError());
    char *vx = (char *)VirtualAllocEx(GetCurrentProcess(), NULL, psz, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (vx) vx[0] = 7;
    check("alloc_ex_this_process", vx && vx[0] == 7 && VirtualFree(vx, 0, MEM_RELEASE));
    SetLastError(0);
    check_num("alloc_ex_executable_blocked", !VirtualAllocEx(GetCurrentProcess(), NULL, psz, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE) &&
              GetLastError() == ERROR_DYNAMIC_CODE_BLOCKED, GetLastError());
    PROCESS_MITIGATION_DYNAMIC_CODE_POLICY dcp;
    dcp.Flags = 0xFFFFFFFFu;
    check("mitigation_dynamic_code", GetProcessMitigationPolicy(GetCurrentProcess(), ProcessDynamicCodePolicy, &dcp, sizeof dcp) && dcp.Flags == 1 && dcp.ProhibitDynamicCode);
    PROCESS_MITIGATION_DEP_POLICY dep;
    check("mitigation_dep", GetProcessMitigationPolicy(GetCurrentProcess(), ProcessDEPPolicy, &dep, sizeof dep) && dep.Enable && dep.Permanent);
    /* ProcessMitigationOptionsMask: the creation option bits this system knows, in one or two
       ULONG64s. */
    ULONG64 opts[2] = { 0, 0 };
    BOOL opts_ok = GetProcessMitigationPolicy(GetCurrentProcess(), ProcessMitigationOptionsMask, opts, sizeof opts);
    check("mitigation_options_mask", opts_ok && (opts[0] & PROCESS_CREATION_MITIGATION_POLICY_PROHIBIT_DYNAMIC_CODE_MASK) == PROCESS_CREATION_MITIGATION_POLICY_PROHIBIT_DYNAMIC_CODE_MASK &&
          (opts[0] & PROCESS_CREATION_MITIGATION_POLICY_DEP_ENABLE) && (opts[1] & PROCESS_CREATION_MITIGATION_POLICY2_CET_USER_SHADOW_STACKS_MASK));
    ULONG64 opts1 = 0;
    check("mitigation_options_mask_one_word", GetProcessMitigationPolicy(GetCurrentProcess(), ProcessMitigationOptionsMask, &opts1, sizeof opts1) && opts1 == opts[0]);
    SetLastError(0);
    BOOL opts_odd = GetProcessMitigationPolicy(GetCurrentProcess(), ProcessMitigationOptionsMask, opts, 12);
    DWORD opts_err = GetLastError();
    check_num("mitigation_options_mask_bad_size", !opts_odd && opts_err == ERROR_INVALID_PARAMETER, opts_err);
    SetLastError(0);
    check_num("mitigation_wrong_size", !GetProcessMitigationPolicy(GetCurrentProcess(), ProcessDynamicCodePolicy, &dep, sizeof dep) && GetLastError() == ERROR_INVALID_PARAMETER, GetLastError());
    SetLastError(0);
    check_num("protect_reserved_fails", !VirtualProtect(vr + 4 * psz, psz, PAGE_READWRITE, &oldp) && GetLastError() == ERROR_INVALID_ADDRESS, GetLastError());
    check("decommit", VirtualFree(vc, psz, MEM_DECOMMIT) && VirtualQuery(vc, &mbi, sizeof(mbi)) && mbi.State == MEM_RESERVE);
    vc = (char *)VirtualAlloc(vc, psz, MEM_COMMIT, PAGE_READWRITE);
    check("recommit_is_zeroed", vc && vc[0] == 0);
    check("release", VirtualFree(vr, 0, MEM_RELEASE));
    /* Read-only and back on image data and on a VirtualAlloc block, then write: sqlite's CRT does
       this with its .fptable section at startup. */
    static __attribute__((aligned(4096))) char image_page[4096] = { 1 };
    check("image_to_read_only", VirtualProtect(image_page, 16, PAGE_READONLY, &oldp) && oldp == PAGE_READWRITE);
    check("image_query_read_only", VirtualQuery(image_page, &mbi, sizeof(mbi)) && mbi.Protect == PAGE_READONLY && mbi.Type == MEM_IMAGE);
    check("image_back_to_read_write", VirtualProtect(image_page, 16, PAGE_READWRITE, &oldp) && oldp == PAGE_READONLY);
    image_page[1] = 2;
    check("image_write_after_restore", image_page[1] == 2);
    char *blk = (char *)VirtualAlloc(NULL, 2 * psz, MEM_COMMIT, PAGE_READWRITE);
    check("commit_without_reserve", blk != NULL);
    check("block_round_trip", blk && VirtualProtect(blk, psz, PAGE_READONLY, &oldp) && oldp == PAGE_READWRITE
          && VirtualProtect(blk, psz, PAGE_READWRITE, &oldp) && oldp == PAGE_READONLY);
    if (blk) { blk[0] = 9; blk[psz] = 8; }
    check("block_write_after_restore", blk && blk[0] == 9 && blk[psz] == 8);
    /* A 4 KiB request keeps its neighbours writable even where host pages are larger. */
    check("partial_page_read_only", blk && VirtualProtect(blk + 4096, 4096, PAGE_READONLY, &oldp) && VirtualQuery(blk + 4096, &mbi, sizeof(mbi)) && mbi.Protect == PAGE_READONLY && mbi.RegionSize == 4096);
    if (blk) blk[0] = 7;
    check("neighbour_still_writable", blk && blk[0] == 7);
    if (blk) VirtualFree(blk, 0, MEM_RELEASE);
    check("query_image", VirtualQuery(GetModuleHandleA(NULL), &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT && mbi.Type == MEM_IMAGE);

    /* Pagefile-backed and named file mappings share their pages between views. */
    HANDLE m1 = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 4096, L"rosettost-fixture-map");
    check("named_mapping", m1 && GetLastError() == 0);
    char *v1 = (char *)MapViewOfFile(m1, FILE_MAP_ALL_ACCESS, 0, 0, 0);
    if (v1) v1[10] = 'Q';
    HANDLE m2 = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, "rosettost-fixture-map");
    char *v2 = m2 ? (char *)MapViewOfFile(m2, FILE_MAP_ALL_ACCESS, 0, 0, 4096) : NULL;
    check("open_named_mapping_shares", v2 && v2[10] == 'Q');
    HANDLE m3 = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 4096, "rosettost-fixture-map");
    check_num("named_mapping_exists", m3 && GetLastError() == ERROR_ALREADY_EXISTS, GetLastError());
    UnmapViewOfFile(v1); UnmapViewOfFile(v2);
    CloseHandle(m1); CloseHandle(m2); CloseHandle(m3);
    SetLastError(0);
    check_num("closed_mapping_gone", OpenFileMappingW(FILE_MAP_READ, FALSE, L"rosettost-fixture-map") == NULL && GetLastError() == ERROR_FILE_NOT_FOUND, GetLastError());
    HANDLE anon = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 8192, NULL);
    char *a1 = (char *)MapViewOfFile(anon, FILE_MAP_WRITE, 0, 0, 0), *a2 = (char *)MapViewOfFile(anon, FILE_MAP_READ, 0, 0, 0);
    if (a1) a1[4000] = 'z';
    check("unnamed_mapping_views_share", a1 && a2 && a1 != a2 && a2[4000] == 'z');
    SetLastError(0);
    check_num("view_past_section_end", MapViewOfFile(anon, FILE_MAP_READ, 0, 0, 3 * 4096) == NULL && GetLastError() == ERROR_ACCESS_DENIED, GetLastError());
    UnmapViewOfFile(a1); UnmapViewOfFile(a2); CloseHandle(anon);
    /* Views need the section's protection and the handle's rights. */
    HANDLE ro = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READONLY, 0, 4096, "rosettost-fixture-ro");
    SetLastError(0);
    check_num("write_view_of_read_only_section", ro && MapViewOfFile(ro, FILE_MAP_WRITE, 0, 0, 0) == NULL && GetLastError() == ERROR_ACCESS_DENIED, GetLastError());
    HANDLE rw = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 4096, "rosettost-fixture-rw");
    HANDLE rdonly = OpenFileMappingA(FILE_MAP_READ, FALSE, "rosettost-fixture-rw");
    SetLastError(0);
    check_num("write_view_needs_write_right", rdonly && MapViewOfFile(rdonly, FILE_MAP_WRITE, 0, 0, 0) == NULL && GetLastError() == ERROR_ACCESS_DENIED, GetLastError());
    char *rview = rdonly ? (char *)MapViewOfFile(rdonly, FILE_MAP_READ, 0, 0, 0) : NULL;
    check("read_view_with_read_right", rview != NULL);
    UnmapViewOfFile(rview);
    CloseHandle(rdonly); CloseHandle(rw); CloseHandle(ro);

    /* Console calls on a redirected handle behave like Windows. */
    SetLastError(0);
    check_num("text_attribute_needs_console", !SetConsoleTextAttribute(g_out, FOREGROUND_RED) && GetLastError() == ERROR_INVALID_HANDLE, GetLastError());
    check("console_output_cp", SetConsoleOutputCP(1252) && GetConsoleOutputCP() == 1252 && SetConsoleOutputCP(CP_UTF8));
    check("no_console_window", GetConsoleWindow() == NULL);
    CONSOLE_CURSOR_INFO cci = { 25, TRUE };
    SetLastError(0);
    check_num("cursor_info_needs_console", !SetConsoleCursorInfo(g_out, &cci) && GetLastError() == ERROR_INVALID_HANDLE, GetLastError());

    /* CPU time of the whole machine: the kernel time includes the idle time, as on Windows. */
    FILETIME idle, kern, user, idle2, kern2, user2;
    check("system_times", GetSystemTimes(&idle, &kern, &user));
    Sleep(30);
    GetSystemTimes(&idle2, &kern2, &user2);
    ULONGLONG i1 = ((ULONGLONG)idle.dwHighDateTime << 32) | idle.dwLowDateTime, k1 = ((ULONGLONG)kern.dwHighDateTime << 32) | kern.dwLowDateTime;
    ULONGLONG i2 = ((ULONGLONG)idle2.dwHighDateTime << 32) | idle2.dwLowDateTime, k2 = ((ULONGLONG)kern2.dwHighDateTime << 32) | kern2.dwLowDateTime;
    check("system_times_kernel_includes_idle", k1 >= i1 && k2 >= k1 && i2 >= i1);

    /* Windows Error Reporting flags and the priority boost are kept for their getters. */
    DWORD wer = 0;
    check("wer_flags", WerSetFlags(4 /* WER_FAULT_REPORTING_NO_UI */) == S_OK && WerGetFlags(GetCurrentProcess(), &wer) == S_OK && wer == 4);
    BOOL boost_off = FALSE;
    check("priority_boost", SetProcessPriorityBoost(GetCurrentProcess(), TRUE) && GetProcessPriorityBoost(GetCurrentProcess(), &boost_off) && boost_off);

    /* The PEB, from ntdll and from the TEB. */
    check("current_peb", RtlGetCurrentPeb() != NULL && RtlGetCurrentPeb() == NtCurrentTeb()->ProcessEnvironmentBlock);

    /* The thread's stack: one reservation that VirtualQuery and the TEB agree on. */
    NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
    check("stack_query", VirtualQuery(&mbi, &mbi, sizeof(mbi)) == sizeof(mbi) && mbi.State == MEM_COMMIT);
    char *lo = (char *)mbi.AllocationBase, *probe = (char *)&mbi;
    check("stack_allocation_base", lo && lo < probe && probe - lo < (64 << 20) && (char *)tib->StackLimit == lo && (char *)tib->StackBase > probe);
    /* A stack page VirtualProtect changed reports its own protection, in a region of its own. */
    char *guard = lo + 2 * 4096;
    DWORD old_prot = 0;
    check("protect_stack_page", VirtualProtect(guard, 4096, PAGE_READONLY, &old_prot) && old_prot == PAGE_READWRITE);
    MEMORY_BASIC_INFORMATION gm;
    check_num("stack_page_protection", VirtualQuery(guard, &gm, sizeof(gm)) == sizeof(gm) && gm.Protect == PAGE_READONLY
              && gm.RegionSize == 4096 && gm.AllocationBase == lo, gm.Protect * 100000ull + gm.RegionSize);
    VirtualProtect(guard, 4096, PAGE_READWRITE, &old_prot);
    check("stack_page_restored", VirtualQuery(guard, &gm, sizeof(gm)) == sizeof(gm) && gm.Protect == PAGE_READWRITE && gm.RegionSize > 4096);

    /* Drive C: is the only DOS device. */
    WCHAR dev[64];
    DWORD dn = QueryDosDeviceW(L"C:", dev, 64);
    check_num("dos_device_c", dn == 25 && wstarts(dev, L"\\Device\\HarddiskVolume") && dev[23] == 0 && dev[24] == 0, dn);
    SetLastError(0);
    check_num("dos_device_unknown", QueryDosDeviceA("Q:", g_buf, sizeof(g_buf)) == 0 && GetLastError() == ERROR_FILE_NOT_FOUND, GetLastError());
    SetLastError(0);
    check_num("dos_device_small_buffer", QueryDosDeviceW(L"C:", dev, 4) == 0 && GetLastError() == ERROR_INSUFFICIENT_BUFFER, GetLastError());

    /* GetBinaryType: this program is a 64-bit PE; a text file is no program. */
    DWORD kind = 99;
    GetModuleFileNameA(NULL, g_buf, sizeof(g_buf));
    check_num("binary_type_self", GetBinaryTypeA(g_buf, &kind) && kind == SCS_64BIT_BINARY, kind);
    HANDLE tf = CreateFileA("not_a_program.txt", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD tw; WriteFile(tf, "hello", 5, &tw, NULL); CloseHandle(tf);
    SetLastError(0);
    check_num("binary_type_text_file", !GetBinaryTypeW(L"not_a_program.txt", &kind) && GetLastError() == ERROR_BAD_EXE_FORMAT, GetLastError());
    DeleteFileA("not_a_program.txt");
    /* The test makes "binary_type_fifo" a FIFO with no writer: probing it must not wait for one. */
    if (GetFileAttributesA("binary_type_fifo") != INVALID_FILE_ATTRIBUTES) {
        SetLastError(0);
        check_num("binary_type_fifo", !GetBinaryTypeA("binary_type_fifo", &kind) && GetLastError() == ERROR_BAD_EXE_FORMAT, GetLastError());
    }

    locale_names_and_processors();
    finish("glue_sysinfo");
}
