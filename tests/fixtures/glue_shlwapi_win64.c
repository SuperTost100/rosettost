/* shlwapi and PathCch: path parsing and editing, PathCombine/PathCanonicalize with MAX_PATH,
   wildcard specs, relative paths, URLs, string helpers, byte sizes, STRRET, HLS colors and the
   PathCch* HRESULT family. Runs in an empty folder it may fill. */
#define PATHCCH_NO_DEPRECATE
#include "glue_common.h"
#include <shlwapi.h>
#include <shlobj.h>
#include <pathcch.h>

#ifndef PATHCCH_ENSURE_TRAILING_SLASH
#define PATHCCH_ENSURE_TRAILING_SLASH 0x20
#endif
#ifndef PATHCCH_FORCE_ENABLE_LONG_NAME_PROCESS
#define PATHCCH_FORCE_ENABLE_LONG_NAME_PROCESS 0x02
#endif
#define E_RANGE_HR ((HRESULT)0x800700CE)
#define E_INSUFF_HR ((HRESULT)0x8007007A)

/* MinGW declares these void; since Windows 7 they return BOOL. */
typedef BOOL (WINAPI *QuoteFn)(LPWSTR);
static QuoteFn g_quote, g_unquote;
#define QUOTE_SPACES(p) g_quote(p)
#define UNQUOTE_SPACES(p) g_unquote(p)

static WCHAR g_w[1024], g_w2[1024], g_long[400];
static char g_a[1024];

/* Copies through a volatile pointer so the compiler cannot turn the loop into wcscpy/memcpy. */
static WCHAR *wset(const WCHAR *s) { volatile WCHAR *d = g_w; while ((*d++ = *s++)) {} return g_w; }
static char *aset(const char *s) { volatile char *d = g_a; while ((*d++ = *s++)) {} return g_a; }
static int wok(const WCHAR *got, const WCHAR *want) { return got && wseq(got, want); }
static int aok(const char *got, const char *want) { return got && seq(got, want); }

static void touch(const char *name) {
    HANDLE f = CreateFileA(name, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
}

static void file_checks(void) {
    check("create_dir", CreateDirectoryA("sub", NULL));
    touch("sub\\file.txt");
    check("exists_file_a", PathFileExistsA("sub\\file.txt"));
    check("exists_dir_w", PathFileExistsW(L"sub"));
    check("exists_root", PathFileExistsW(L"C:\\"));
    SetLastError(0);
    check_num("missing_file_not_found", !PathFileExistsW(L"sub\\nope.txt") && GetLastError() == ERROR_FILE_NOT_FOUND, GetLastError());
    check("exists_null_empty", !PathFileExistsA(NULL) && !PathFileExistsW(L""));
    check_num("is_directory_dir", PathIsDirectoryA("sub") == FILE_ATTRIBUTE_DIRECTORY, PathIsDirectoryA("sub"));
    check("is_directory_root", PathIsDirectoryW(L"C:\\") == FILE_ATTRIBUTE_DIRECTORY);
    check("is_directory_file", !PathIsDirectoryW(L"sub\\file.txt") && !PathIsDirectoryW(L"missing"));
}

static void parse_checks(void) {
    const WCHAR *p = L"C:\\dir\\file.txt";
    check("ext_basic", wok(PathFindExtensionW(p), L".txt") && PathFindExtensionW(p) == p + 11);
    p = L"C:\\dir.d\\file";
    check("ext_none_points_at_end", PathFindExtensionW(p) == p + 13);
    check("ext_last_dot", wok(PathFindExtensionW(L"file.tar.gz"), L".gz"));
    p = L"a b.c d";
    check("ext_space_ends_it", PathFindExtensionW(p) == p + 7);
    check("ext_dot_file", wok(PathFindExtensionW(L".hidden"), L".hidden"));
    const char *pa = "dir\\x.TXT";
    check("ext_a", PathFindExtensionA(pa) == pa + 5);
    check("ext_null", PathFindExtensionW(NULL) == NULL);

    check("file_name", wok(PathFindFileNameW(L"C:\\dir\\file.txt"), L"file.txt"));
    check("file_name_trailing_sep", wok(PathFindFileNameW(L"C:\\dir\\"), L"dir\\"));
    check("file_name_root", wok(PathFindFileNameW(L"C:\\"), L"C:\\"));
    check("file_name_plain", wok(PathFindFileNameW(L"file"), L"file"));
    check("file_name_a_slash", aok(PathFindFileNameA("C:/x/y.txt"), "y.txt"));
    check("file_name_a_drive", aok(PathFindFileNameA("C:name"), "name"));
    check("next_component", wok(PathFindNextComponentW(L"C:\\a\\b"), L"a\\b") && wok(PathFindNextComponentW(L"b"), L"") && PathFindNextComponentW(L"") == NULL);

    check("skip_root_drive", wok(PathSkipRootW(L"C:\\dir\\x"), L"dir\\x"));
    check("skip_root_unc", wok(PathSkipRootW(L"\\\\srv\\share\\x"), L"x"));
    check("skip_root_unc_no_tail", PathSkipRootW(L"\\\\srv\\share") == NULL && PathSkipRootW(L"dir") == NULL);
    check("skip_root_a", aok(PathSkipRootA("D:\\y"), "y"));

    check("drive_number", PathGetDriveNumberW(L"C:\\x") == 2 && PathGetDriveNumberW(L"z:") == 25 && PathGetDriveNumberA("A:") == 0);
    check("drive_number_prefixed", PathGetDriveNumberW(L"\\\\?\\D:\\x") == 3);
    check("drive_number_none", PathGetDriveNumberW(L"x") == -1 && PathGetDriveNumberW(NULL) == -1);

    check("relative", PathIsRelativeW(L"a\\b") && PathIsRelativeW(L"") && PathIsRelativeW(NULL) && PathIsRelativeA("x"));
    check("not_relative", !PathIsRelativeW(L"C:\\a") && !PathIsRelativeW(L"\\a") && !PathIsRelativeW(L"C:a"));
    check("root_yes", PathIsRootW(L"C:\\") && PathIsRootW(L"\\") && PathIsRootW(L"\\\\srv\\share") && PathIsRootW(L"\\\\srv") && PathIsRootA("D:\\"));
    check("root_no", !PathIsRootW(L"C:") && !PathIsRootW(L"C:\\a") && !PathIsRootW(L"\\\\srv\\share\\") && !PathIsRootW(L""));
    check("unc", PathIsUNCW(L"\\\\srv\\share") && PathIsUNCW(L"\\\\?\\UNC\\srv\\s") && PathIsUNCA("\\\\x"));
    check("not_unc", !PathIsUNCW(L"C:\\") && !PathIsUNCW(L"\\\\?\\C:\\x") && !PathIsUNCW(NULL));
    check("unc_server_share", PathIsUNCServerShareW(L"\\\\srv\\share") && !PathIsUNCServerShareW(L"\\\\srv\\share\\x") && !PathIsUNCServerShareW(L"\\\\srv"));
    check("network_path", PathIsNetworkPathW(L"\\\\srv\\share") && !PathIsNetworkPathW(L"C:\\x"));
    check("is_prefix", PathIsPrefixW(L"C:\\a", L"C:\\a\\b") && PathIsPrefixW(L"c:\\A", L"C:\\a\\b") && !PathIsPrefixW(L"C:\\a", L"C:\\ab"));
    WCHAR *cp = g_w2;
    int n = PathCommonPrefixW(L"C:\\win\\desktop\\temp.txt", L"c:\\win\\tray\\sample.txt", cp);
    check_num("common_prefix", n == 6 && wseq(cp, L"C:\\win"), (unsigned)n);
    n = PathCommonPrefixW(L"C:\\x", L"C:\\y", cp);
    check_num("common_prefix_root", n == 3 && wseq(cp, L"C:\\"), (unsigned)n);
    n = PathCommonPrefixW(L"C:\\a", L"D:\\a", cp);
    check_num("common_prefix_none", n == 0 && cp[0] == 0, (unsigned)n);

    check("match_star", PathMatchSpecW(L"file.txt", L"*.txt") && PathMatchSpecW(L"file.TXT", L"*.txt"));
    check("match_list", PathMatchSpecW(L"file.txt", L"*.doc;*.txt") && PathMatchSpecW(L"file.txt", L"*.doc; *.txt"));
    check("match_question", PathMatchSpecW(L"file.txt", L"f?le.*") && !PathMatchSpecW(L"file.txt", L"*.doc"));
    check("match_star_dot_star", PathMatchSpecW(L"noext", L"*.*"));
    check("match_whole_path", PathMatchSpecW(L"C:\\dir\\a.c", L"*.c") && PathMatchSpecW(L"abc", L"a*c*") && !PathMatchSpecW(L"ab", L"abc"));
    check("match_a", PathMatchSpecA("readme.md", "READ*"));
}

static void edit_checks(void) {
    WCHAR *b;
    b = wset(L"C:\\dir\\file.txt");
    check("remove_spec", PathRemoveFileSpecW(b) && wseq(b, L"C:\\dir"));
    b = wset(L"C:\\file");
    check("remove_spec_keeps_root", PathRemoveFileSpecW(b) && wseq(b, L"C:\\"));
    b = wset(L"C:\\");
    check("remove_spec_root_false", !PathRemoveFileSpecW(b) && wseq(b, L"C:\\"));
    b = wset(L"\\\\server\\share\\x");
    check("remove_spec_unc", PathRemoveFileSpecW(b) && wseq(b, L"\\\\server\\share"));
    b = wset(L"file");
    check("remove_spec_bare", PathRemoveFileSpecW(b) && b[0] == 0);
    b = wset(L"\\file");
    check("remove_spec_root_file", PathRemoveFileSpecW(b) && wseq(b, L"\\"));
    check("remove_spec_a", PathRemoveFileSpecA(aset("dir\\a.txt")) && seq(g_a, "dir") && !PathRemoveFileSpecW(NULL));

    b = wset(L"C:\\a.b\\c.txt"); PathRemoveExtensionW(b);
    check("remove_ext", wseq(b, L"C:\\a.b\\c"));
    b = wset(L"noext"); PathRemoveExtensionW(b);
    check("remove_ext_none", wseq(b, L"noext"));
    PathRemoveExtensionA(aset("x.y.z"));
    check("remove_ext_a", seq(g_a, "x.y"));

    b = wset(L"C:\\a\\file.txt");
    check("rename_ext", PathRenameExtensionW(b, L".doc") && wseq(b, L"C:\\a\\file.doc"));
    b = wset(L"readme");
    check("rename_ext_adds", PathRenameExtensionW(b, L".md") && wseq(b, L"readme.md"));
    check("rename_ext_a", PathRenameExtensionA(aset("a.c"), ".h") && seq(g_a, "a.h"));
    { volatile WCHAR *d = g_w; for (int i = 0; i < 255; i++) d[i] = 'a'; d[255] = 0; }
    check("rename_ext_too_long", !PathRenameExtensionW(g_w, L".extension"));

    b = wset(L"C:\\dir");
    WCHAR *r = PathAddBackslashW(b);
    check("add_backslash", r == b + 7 && *r == 0 && wseq(b, L"C:\\dir\\"));
    r = PathAddBackslashW(b);
    check("add_backslash_already", r == b + 7 && wseq(b, L"C:\\dir\\"));
    b = wset(L"");
    check("add_backslash_empty", PathAddBackslashW(b) == b && b[0] == 0);
    { volatile WCHAR *d = g_w; for (int i = 0; i < 259; i++) d[i] = 'a'; d[259] = 0; }
    check("add_backslash_max_path", PathAddBackslashW(g_w) == NULL);
    check("add_backslash_a", PathAddBackslashA(aset("abc")) == g_a + 4 && seq(g_a, "abc\\"));

    b = wset(L"C:\\dir\\");
    r = PathRemoveBackslashW(b);
    check("remove_backslash", r == b + 6 && *r == 0 && wseq(b, L"C:\\dir"));
    b = wset(L"C:\\");
    check("remove_backslash_root", PathRemoveBackslashW(b) == b + 2 && wseq(b, L"C:\\"));
    b = wset(L"abc");
    check("remove_backslash_none", PathRemoveBackslashW(b) == b + 2 && wseq(b, L"abc"));
    PathRemoveBackslashA(aset("x\\"));
    check("remove_backslash_a", seq(g_a, "x"));

    b = wset(L"C:\\dir\\file.txt"); PathStripPathW(b);
    check("strip_path", wseq(b, L"file.txt"));
    b = wset(L"C:\\dir\\"); PathStripPathW(b);
    check("strip_path_dir", wseq(b, L"dir\\"));
    b = wset(L"C:\\a\\b");
    check("strip_to_root", PathStripToRootW(b) && wseq(b, L"C:\\"));
    b = wset(L"\\\\srv\\share\\x\\y");
    check("strip_to_root_unc", PathStripToRootW(b) && wseq(b, L"\\\\srv\\share"));
    b = wset(L"a\\b");
    check("strip_to_root_relative", !PathStripToRootW(b) && b[0] == 0);

    b = wset(L"C:\\Program Files\\x");
    check("quote_spaces", QUOTE_SPACES(b) && wseq(b, L"\"C:\\Program Files\\x\""));
    b = wset(L"C:\\nospace");
    check("quote_no_spaces", !QUOTE_SPACES(b) && wseq(b, L"C:\\nospace"));
    b = wset(L"\"C:\\a b\"");
    check("unquote", UNQUOTE_SPACES(b) && wseq(b, L"C:\\a b"));
    b = wset(L"noquote");
    check("unquote_none", !UNQUOTE_SPACES(b) && wseq(b, L"noquote"));

    b = wset(L"C:\\dir");
    check("append", PathAppendW(b, L"file.txt") && wseq(b, L"C:\\dir\\file.txt"));
    b = wset(L"C:\\dir\\");
    check("append_leading_seps", PathAppendW(b, L"\\sub\\f") && wseq(b, L"C:\\dir\\sub\\f"));
    b = wset(L"C:\\a");
    check("append_dotdot", PathAppendW(b, L"..\\b") && wseq(b, L"C:\\b"));
    b = wset(L"C:\\a");
    check("append_unc", PathAppendW(b, L"\\\\srv\\sh") && wseq(b, L"\\\\srv\\sh"));
    check("append_a", PathAppendA(aset("C:\\x"), "y") && seq(g_a, "C:\\x\\y"));
    { volatile WCHAR *d = g_w; d[0] = 'C'; d[1] = ':'; d[2] = '\\'; for (int i = 3; i < 250; i++) d[i] = 'a'; d[250] = 0; }
    check("append_too_long", !PathAppendW(g_w, L"bbbbbbbbbbbbbbbbbbbb"));

    WCHAR *dst = g_w2;
    check("combine", PathCombineW(dst, L"C:\\a", L"b") == dst && wseq(dst, L"C:\\a\\b"));
    check("combine_rooted_file", wok(PathCombineW(dst, L"C:\\a\\b", L"\\c"), L"C:\\c"));
    check("combine_absolute_file", wok(PathCombineW(dst, L"C:\\a", L"D:\\x"), L"D:\\x"));
    check("combine_no_file", wok(PathCombineW(dst, L"C:\\a", NULL), L"C:\\a"));
    check("combine_no_dir", wok(PathCombineW(dst, NULL, L"x"), L"x"));
    check("combine_nothing", PathCombineW(dst, NULL, NULL) == NULL && dst[0] == 0);
    check("combine_canonical", wok(PathCombineW(dst, L"C:\\a\\.\\b", L"..\\c"), L"C:\\a\\c"));
    check("combine_unc", wok(PathCombineW(dst, L"\\\\srv\\share", L"f"), L"\\\\srv\\share\\f"));
    static char adst[MAX_PATH];
    check("combine_a", aok(PathCombineA(adst, "C:\\x", "y.txt"), "C:\\x\\y.txt"));
    { volatile WCHAR *d = g_w; for (int i = 0; i < 200; i++) d[i] = 'a'; d[200] = 0; }
    { volatile WCHAR *d = g_long; for (int i = 0; i < 100; i++) d[i] = 'b'; d[100] = 0; }
    check("combine_too_long", PathCombineW(dst, g_w, g_long) == NULL && dst[0] == 0);

    check("canon_doc_1", PathCanonicalizeW(dst, L"A:\\name_1\\.\\name_2\\..\\name_3") && wseq(dst, L"A:\\name_1\\name_3"));
    check("canon_doc_2", PathCanonicalizeW(dst, L"A:\\name_1\\..\\name_2\\.\\name_3") && wseq(dst, L"A:\\name_2\\name_3"));
    check("canon_doc_3", PathCanonicalizeW(dst, L"A:\\name_1\\name_2\\.\\name_3\\..\\name_4") && wseq(dst, L"A:\\name_1\\name_2\\name_4"));
    check("canon_doc_4", PathCanonicalizeW(dst, L"A:\\name_1\\.\\name_2\\.\\name_3\\..\\name_4\\..") && wseq(dst, L"A:\\name_1\\name_2"));
    check("canon_above_root", PathCanonicalizeW(dst, L"C:\\..") && wseq(dst, L"C:\\"));
    check("canon_empty", PathCanonicalizeW(dst, L"") && wseq(dst, L"\\"));
    check("canon_naked_drive", PathCanonicalizeW(dst, L"C:") && wseq(dst, L"C:\\"));
    check("canon_trailing_sep", PathCanonicalizeW(dst, L"C:\\a\\") && wseq(dst, L"C:\\a\\"));
    SetLastError(0);
    check_num("canon_null", !PathCanonicalizeW(dst, NULL) && GetLastError() == ERROR_INVALID_PARAMETER, GetLastError());
    check("canon_a", PathCanonicalizeA(adst, "C:\\x\\..\\y") && seq(adst, "C:\\y"));
    { volatile WCHAR *d = g_w; for (int i = 0; i < 300; i++) d[i] = 'a'; d[300] = 0; }
    check("canon_too_long", !PathCanonicalizeW(dst, g_w) && dst[0] == 0);
}

static void w_only_checks(void) {
    WCHAR *dst = g_w2;
    check("relative_to", PathRelativePathToW(dst, L"C:\\a\\b\\path", FILE_ATTRIBUTE_DIRECTORY, L"C:\\a\\x\\y\\file", FILE_ATTRIBUTE_NORMAL) && wseq(dst, L"..\\..\\x\\y\\file"));
    check("relative_to_same_dir", PathRelativePathToW(dst, L"C:\\a", FILE_ATTRIBUTE_DIRECTORY, L"C:\\a\\f.txt", FILE_ATTRIBUTE_NORMAL) && wseq(dst, L".\\f.txt"));
    check("relative_to_other_drive", !PathRelativePathToW(dst, L"C:\\a", FILE_ATTRIBUTE_DIRECTORY, L"D:\\b", FILE_ATTRIBUTE_DIRECTORY));

    check("compact_root", PathCompactPathExW(dst, L"C:\\Program Files\\Some App\\file.txt", 25, 0) && wseq(dst, L"C:\\Program F...\\file.txt"));
    check("compact_fits", PathCompactPathExW(dst, L"C:\\a", 10, 0) && wseq(dst, L"C:\\a"));
    check("compact_name_only", PathCompactPathExW(dst, L"averyveryverylongname.txt", 10, 0) && wseq(dst, L"averyv..."));
    check("compact_tiny", PathCompactPathExW(dst, L"C:\\abc", 1, 0) && dst[0] == 0);

    SetEnvironmentVariableW(L"USERPROFILE", L"C:\\Users\\tester");
    SetEnvironmentVariableW(L"APPDATA", L"/tmp/rt_appdata");
    check("unexpand_profile", PathUnExpandEnvStringsW(L"C:\\Users\\tester\\Documents\\a.txt", dst, MAX_PATH) && wseq(dst, L"%USERPROFILE%\\Documents\\a.txt"));
    check("unexpand_host_value", PathUnExpandEnvStringsW(L"C:\\tmp\\rt_appdata\\x", dst, MAX_PATH) && wseq(dst, L"%APPDATA%\\x"));
    check("unexpand_component_boundary", !PathUnExpandEnvStringsW(L"C:\\Users\\testerX", dst, MAX_PATH));
    check("unexpand_no_match", !PathUnExpandEnvStringsW(L"Q:\\nothing", dst, MAX_PATH));
    check("unexpand_small_buffer", !PathUnExpandEnvStringsW(L"C:\\Users\\tester\\a", dst, 5));

    DWORD cch = MAX_PATH;
    check_num("url_to_path", PathCreateFromUrlW(L"file:///C:/dir/a%20b.txt", dst, &cch, 0) == S_OK && wseq(dst, L"C:\\dir\\a b.txt") && cch == 14, cch);
    cch = MAX_PATH;
    check("url_to_path_localhost", PathCreateFromUrlW(L"file://localhost/C:/x", dst, &cch, 0) == S_OK && wseq(dst, L"C:\\x"));
    cch = MAX_PATH;
    check("url_to_path_unc", PathCreateFromUrlW(L"file://server/share/f.txt", dst, &cch, 0) == S_OK && wseq(dst, L"\\\\server\\share\\f.txt"));
    cch = MAX_PATH;
    check("url_to_path_pipe_drive", PathCreateFromUrlW(L"file:///C|/x", dst, &cch, 0) == S_OK && wseq(dst, L"C:\\x"));
    cch = MAX_PATH;
    check("url_to_path_utf8", PathCreateFromUrlW(L"file:///C:/caf%C3%A9", dst, &cch, 0) == S_OK && wseq(dst, L"C:\\caf\x00e9"));
    cch = MAX_PATH;
    check("url_to_path_not_file", PathCreateFromUrlW(L"http://x/y", dst, &cch, 0) == E_INVALIDARG);
    cch = 3;
    check_num("url_to_path_small", PathCreateFromUrlW(L"file:///C:/abc", dst, &cch, 0) == E_POINTER && cch == 7, cch);

    cch = MAX_PATH;
    check_num("escape_space", UrlEscapeW(L"http://x/a b", dst, &cch, 0) == S_OK && wseq(dst, L"http://x/a%20b") && cch == 14, cch);
    cch = MAX_PATH;
    check("escape_segment", UrlEscapeW(L"a/b c?d", dst, &cch, URL_ESCAPE_SEGMENT_ONLY) == S_OK && wseq(dst, L"a%2Fb%20c%3Fd"));
    cch = MAX_PATH;
    check("escape_keep_extra", UrlEscapeW(L"http://x/a b?q=1 2", dst, &cch, URL_DONT_ESCAPE_EXTRA_INFO) == S_OK && wseq(dst, L"http://x/a%20b?q=1 2"));
    cch = MAX_PATH;
    check("escape_percent", UrlEscapeW(L"100%", dst, &cch, URL_ESCAPE_PERCENT) == S_OK && wseq(dst, L"100%25"));
    cch = MAX_PATH;
    check("escape_percent_default", UrlEscapeW(L"100%", dst, &cch, 0) == S_OK && wseq(dst, L"100%"));
    cch = MAX_PATH;
    check("escape_spaces_only", UrlEscapeW(L"a<b c", dst, &cch, URL_ESCAPE_SPACES_ONLY) == S_OK && wseq(dst, L"a<b%20c"));
    cch = MAX_PATH;
    check("escape_utf8", UrlEscapeW(L"caf\x00e9", dst, &cch, URL_ESCAPE_AS_UTF8) == S_OK && wseq(dst, L"caf%C3%A9"));
    cch = MAX_PATH;
    check("escape_latin1", UrlEscapeW(L"caf\x00e9", dst, &cch, 0) == S_OK && wseq(dst, L"caf%E9"));
    cch = MAX_PATH;
    check("escape_file_slashes", UrlEscapeW(L"file://C:\\a b", dst, &cch, 0) == S_OK && wseq(dst, L"file://C:/a%20b"));
    cch = 5;
    check_num("escape_small", UrlEscapeW(L"http://x/a b", dst, &cch, 0) == E_POINTER && cch == 15, cch);

    cch = MAX_PATH;
    check_num("unescape", UrlUnescapeW((WCHAR *)L"a%20b%3F", dst, &cch, 0) == S_OK && wseq(dst, L"a b?") && cch == 4, cch);
    WCHAR *b = wset(L"x%41y");
    check("unescape_in_place", UrlUnescapeW(b, NULL, NULL, URL_UNESCAPE_INPLACE) == S_OK && wseq(b, L"xAy"));
    cch = MAX_PATH;
    check("unescape_keep_extra", UrlUnescapeW((WCHAR *)L"a%20b?c%20d", dst, &cch, URL_DONT_UNESCAPE_EXTRA_INFO) == S_OK && wseq(dst, L"a b?c%20d"));
    cch = MAX_PATH;
    check("unescape_utf8", UrlUnescapeW((WCHAR *)L"caf%C3%A9", dst, &cch, URL_UNESCAPE_AS_UTF8) == S_OK && wseq(dst, L"caf\x00e9"));
    cch = MAX_PATH;
    check("unescape_bytes", UrlUnescapeW((WCHAR *)L"caf%C3%A9", dst, &cch, 0) == S_OK && wseq(dst, L"caf\x00c3\x00a9"));
    cch = 2;
    check_num("unescape_small", UrlUnescapeW((WCHAR *)L"abc", dst, &cch, 0) == E_POINTER && cch == 4, cch);
}

static void string_checks(void) {
    check("cmp_equal", StrCmpW(L"abc", L"abc") == 0 && StrCmpW(NULL, L"") == 0);
    check("cmp_letters_first", StrCmpW(L"a", L"B") < 0 && StrCmpW(L"B", L"a") > 0);
    check("cmp_lower_before_upper", StrCmpW(L"a", L"A") < 0 && StrCmpW(L"A", L"a") > 0);
    check("cmp_order", StrCmpW(L"abc", L"abd") < 0 && StrCmpW(L"ab", L"abc") < 0);
    check("cmpi", StrCmpIW(L"ABC", L"abc") == 0 && StrCmpIW(L"a", L"B") < 0 && StrCmpIW(L"_", L"a") < 0);
    check("cmpn", StrCmpNW(L"abcd", L"abcx", 3) == 0 && StrCmpNW(L"abcd", L"abcx", 4) < 0 && StrCmpNW(L"a", L"b", 0) == 0);
    check("cmpni", StrCmpNIW(L"ABCd", L"abcX", 3) == 0 && StrCmpNIW(L"abc", L"ABD", 3) < 0);
    check("cmpn_a", StrCmpNA("hello", "help", 3) == 0 && StrCmpNA("hello", "help", 4) < 0 && StrCmpNIA("HELLO", "help", 3) == 0);

    const WCHAR *s = L"hello";
    check("chr", StrChrW(s, L'l') == s + 2 && StrChrW(s, L'z') == NULL && StrChrW(NULL, L'a') == NULL);
    check("chr_i", StrChrIW(L"Hello", L'L') != NULL && wseq(StrChrIW(L"Hello", L'L'), L"llo"));
    check("chr_a", aok(StrChrA("a\\b", '\\'), "\\b") && aok(StrChrIA("ABC", 'b'), "BC"));
    check("rchr", StrRChrW(s, NULL, L'l') == s + 3 && StrRChrW(s, s + 3, L'l') == s + 2 && StrRChrW(s, NULL, L'z') == NULL);
    check("rchr_a", aok(StrRChrA("a.b.c", NULL, '.'), ".c"));
    s = L"Hello World";
    check("str", StrStrW(s, L"World") == s + 6 && StrStrW(s, L"world") == NULL && StrStrW(s, L"") == NULL);
    check("str_i", StrStrIW(s, L"WORLD") == s + 6);
    const char *sa = "abcabc";
    check("str_a", StrStrA(sa, "ca") == sa + 2 && StrStrIA("ABC", "bc") != NULL && StrStrA(sa, "x") == NULL);

    WCHAR *d = StrDupW(L"dup me");
    check("dup", d && wseq(d, L"dup me") && LocalFree(d) == NULL);
    char *da = StrDupA("x");
    check("dup_a", da && seq(da, "x") && LocalFree(da) == NULL);

    WCHAR *b = g_w2;
    check("cpy", StrCpyW(b, L"abc") == b && wseq(b, L"abc"));
    check("cpyn", StrCpyNW(b, L"abcdef", 4) == b && wseq(b, L"abc"));
    check("cpyn_zero", StrCpyNW(b, L"x", 0) == b && wseq(b, L"abc"));
    check("cat", StrCatW(b, L"de") == b && wseq(b, L"abcde"));
    StrCpyW(b, L"ab");
    check("ncat", StrNCatW(b, L"cdef", 3) == b && wseq(b, L"abcd"));
    check("ncat_a", aok(StrNCatA(aset("ab"), "cdef", 3), "abcd"));
    StrCpyW(b, L"ab");
    check("cat_buff", StrCatBuffW(b, L"cdef", 5) == b && wseq(b, L"abcd"));
    check("cat_buff_a_full", aok(StrCatBuffA(aset("abc"), "de", 4), "abc"));

    b = wset(L"  hi  ");
    check("trim", StrTrimW(b, L" ") && wseq(b, L"hi"));
    b = wset(L"hi");
    check("trim_nothing", !StrTrimW(b, L" ") && wseq(b, L"hi"));
    b = wset(L"   ");
    check("trim_all", StrTrimW(b, L" ") && b[0] == 0);
    check("trim_a", StrTrimA(aset("xxhixx"), "x") && seq(g_a, "hi"));

    b = g_w2;
    check("bytes_small", wok(StrFormatByteSizeW(532, b, 64), L"532 bytes"));
    check("bytes_1023", wok(StrFormatByteSizeW(1023, b, 64), L"1023 bytes"));
    check("bytes_kb_truncates", wok(StrFormatByteSizeW(1340, b, 64), L"1.30 KB") && wok(StrFormatByteSizeW(1234, b, 64), L"1.20 KB"));
    check("bytes_kb_one_decimal", wok(StrFormatByteSizeW(23506, b, 64), L"22.9 KB") && wok(StrFormatByteSizeW(10240, b, 64), L"10.0 KB"));
    check("bytes_kb_no_decimal", wok(StrFormatByteSizeW(999 * 1024, b, 64), L"999 KB"));
    check("bytes_mb", wok(StrFormatByteSizeW(2400016, b, 64), L"2.28 MB") && wok(StrFormatByteSizeW(1000 * 1024, b, 64), L"0.97 MB"));
    check("bytes_gb", wok(StrFormatByteSizeW(2400000000LL, b, 64), L"2.23 GB"));
    check("bytes_truncated_buffer", wok(StrFormatByteSizeW(1340, b, 5), L"1.30"));
    check("bytes_a", aok(StrFormatByteSizeA(2048, g_a, 64), "2.00 KB") && aok(StrFormatByteSize64A(5LL << 40, g_a, 64), "5.00 TB"));

    STRRET sr;
    zero(&sr, sizeof(sr));
    sr.uType = STRRET_CSTR;
    sr.cStr[0] = 'h'; sr.cStr[1] = 'i';
    check("strret_cstr", StrRetToBufW(&sr, NULL, b, 64) == S_OK && wseq(b, L"hi"));
    static BYTE pidl[8] = { 0, 0, 'a', 'b', 'c', 0, 0, 0 };
    zero(&sr, sizeof(sr));
    sr.uType = STRRET_OFFSET;
    sr.uOffset = 2;
    check("strret_offset", StrRetToBufW(&sr, (LPCITEMIDLIST)pidl, b, 64) == S_OK && wseq(b, L"abc"));
    zero(&sr, sizeof(sr));
    sr.uType = STRRET_WSTR;
    sr.pOleStr = StrDupW(L"wide"); /* stands in for a CoTaskMemAlloc'd string */
    check("strret_wstr", StrRetToBufW(&sr, NULL, b, 64) == S_OK && wseq(b, L"wide") && sr.pOleStr == NULL);
    sr.uType = STRRET_WSTR;
    sr.pOleStr = StrDupW(L"wide");
    check("strret_wstr_small", StrRetToBufW(&sr, NULL, b, 3) == E_INSUFF_HR && b[0] == 0);
    sr.uType = 7;
    check("strret_unknown", StrRetToBufW(&sr, NULL, b, 64) == E_NOTIMPL);

    WORD h = 1, l = 1, sat = 1;
    ColorRGBToHLS(RGB(255, 0, 0), &h, &l, &sat);
    check_num("rgb_to_hls_red", h == 0 && l == 120 && sat == 240, (unsigned)h * 1000000u + l * 1000u + sat);
    ColorRGBToHLS(RGB(0, 0, 255), &h, &l, &sat);
    check_num("rgb_to_hls_blue", h == 160 && l == 120 && sat == 240, (unsigned)h * 1000000u + l * 1000u + sat);
    ColorRGBToHLS(RGB(128, 128, 128), &h, &l, &sat);
    check_num("rgb_to_hls_gray", h == 160 && l == 120 && sat == 0, (unsigned)h * 1000000u + l * 1000u + sat);
    check("hls_to_rgb", ColorHLSToRGB(0, 120, 240) == RGB(255, 0, 0) && ColorHLSToRGB(160, 120, 240) == RGB(0, 0, 255) && ColorHLSToRGB(0, 240, 0) == RGB(255, 255, 255));
    check("adjust_luma_zero", ColorAdjustLuma(RGB(128, 128, 128), 0, TRUE) == RGB(128, 128, 128));
    check_num("adjust_luma_absolute", ColorAdjustLuma(RGB(255, 0, 0), 500, FALSE) == RGB(255, 255, 255), ColorAdjustLuma(RGB(255, 0, 0), 500, FALSE));
    check_num("adjust_luma_scaled", ColorAdjustLuma(RGB(255, 0, 0), -500, TRUE) == RGB(128, 0, 0), ColorAdjustLuma(RGB(255, 0, 0), -500, TRUE));
}

static void pathcch_checks(void) {
    WCHAR *o = g_w2, *b, *end;
    size_t rem;
    HRESULT hr;
    check("cch_combine", PathCchCombine(o, MAX_PATH, L"C:\\a", L"b") == S_OK && wseq(o, L"C:\\a\\b"));
    check("cch_combine_dotdot", PathCchCombine(o, MAX_PATH, L"C:\\a\\b", L"..\\c") == S_OK && wseq(o, L"C:\\a\\c"));
    check("cch_combine_rooted", PathCchCombine(o, MAX_PATH, L"C:\\a", L"\\x") == S_OK && wseq(o, L"C:\\x"));
    check("cch_combine_absolute", PathCchCombine(o, MAX_PATH, L"C:\\a", L"D:\\y") == S_OK && wseq(o, L"D:\\y"));
    check("cch_combine_prefixed", PathCchCombine(o, MAX_PATH, L"\\\\?\\C:\\a", L"b") == S_OK && wseq(o, L"C:\\a\\b"));
    hr = PathCchCombine(o, 5, L"C:\\a", L"bcdef");
    check_num("cch_combine_small", hr == E_INSUFF_HR && o[0] == 0, (unsigned)hr);
    check("cch_combine_null", PathCchCombine(o, MAX_PATH, NULL, NULL) == E_INVALIDARG);
    check("cch_combine_trailing", PathCchCombineEx(o, MAX_PATH, L"C:\\a", L"b", PATHCCH_ENSURE_TRAILING_SLASH) == S_OK && wseq(o, L"C:\\a\\b\\"));

    b = wset(L"C:\\a");
    check("cch_append", PathCchAppend(b, MAX_PATH, L"\\b") == S_OK && wseq(b, L"C:\\a\\b"));
    b = wset(L"C:\\a");
    check("cch_append_unc", PathCchAppend(b, MAX_PATH, L"\\\\srv\\sh") == S_OK && wseq(b, L"\\\\srv\\sh"));
    b = wset(L"C:\\a");
    check("cch_append_small_keeps", PathCchAppendEx(b, 6, L"bcdef", 0) == E_INSUFF_HR && wseq(b, L"C:\\a"));

    b = wset(L"C:\\a");
    check("cch_add_backslash", PathCchAddBackslash(b, MAX_PATH) == S_OK && wseq(b, L"C:\\a\\"));
    check("cch_add_backslash_again", PathCchAddBackslash(b, MAX_PATH) == S_FALSE && wseq(b, L"C:\\a\\"));
    b = wset(L"C:\\ab");
    check("cch_add_backslash_small", PathCchAddBackslash(b, 5) == E_INSUFF_HR);
    b = wset(L"C:\\a");
    check("cch_add_backslash_ex", PathCchAddBackslashEx(b, 10, &end, &rem) == S_OK && end == b + 5 && rem == 5);

    b = wset(L"C:\\a\\");
    check("cch_remove_backslash", PathCchRemoveBackslash(b, MAX_PATH) == S_OK && wseq(b, L"C:\\a"));
    check("cch_remove_backslash_none", PathCchRemoveBackslash(b, MAX_PATH) == S_FALSE);
    b = wset(L"C:\\");
    check("cch_remove_backslash_root", PathCchRemoveBackslash(b, MAX_PATH) == S_FALSE && wseq(b, L"C:\\"));
    b = wset(L"C:\\a\\");
    check("cch_remove_backslash_ex", PathCchRemoveBackslashEx(b, 10, &end, &rem) == S_OK && end == b + 4 && rem == 6 && wseq(b, L"C:\\a"));

    b = wset(L"C:\\a\\b");
    check("cch_remove_spec", PathCchRemoveFileSpec(b, MAX_PATH) == S_OK && wseq(b, L"C:\\a"));
    check("cch_remove_spec_to_root", PathCchRemoveFileSpec(b, MAX_PATH) == S_OK && wseq(b, L"C:\\"));
    check("cch_remove_spec_root", PathCchRemoveFileSpec(b, MAX_PATH) == S_FALSE && wseq(b, L"C:\\"));
    b = wset(L"\\\\srv\\share\\f");
    check("cch_remove_spec_unc", PathCchRemoveFileSpec(b, MAX_PATH) == S_OK && wseq(b, L"\\\\srv\\share"));
    b = wset(L"a");
    check("cch_remove_spec_bare", PathCchRemoveFileSpec(b, MAX_PATH) == S_OK && b[0] == 0);

    const WCHAR *ext = NULL, *p = L"C:\\a\\f.txt";
    check("cch_find_ext", PathCchFindExtension(p, MAX_PATH, &ext) == S_OK && ext == p + 6);
    check("cch_find_ext_small", PathCchFindExtension(L"abcdef", 3, &ext) == E_INVALIDARG && ext == NULL);
    b = wset(L"C:\\a\\f.txt");
    check("cch_rename_ext", PathCchRenameExtension(b, MAX_PATH, L"doc") == S_OK && wseq(b, L"C:\\a\\f.doc"));
    check("cch_rename_ext_dot", PathCchRenameExtension(b, MAX_PATH, L".md") == S_OK && wseq(b, L"C:\\a\\f.md"));
    b = wset(L"f");
    check("cch_add_ext", PathCchAddExtension(b, MAX_PATH, L".c") == S_OK && wseq(b, L"f.c"));
    check("cch_add_ext_present", PathCchAddExtension(b, MAX_PATH, L".h") == S_FALSE && wseq(b, L"f.c"));
    check("cch_add_ext_invalid", PathCchAddExtension(b, MAX_PATH, L"a.b") == E_INVALIDARG);
    check("cch_remove_ext", PathCchRemoveExtension(b, MAX_PATH) == S_OK && wseq(b, L"f") && PathCchRemoveExtension(b, MAX_PATH) == S_FALSE);

    check("cch_canon", PathCchCanonicalize(o, MAX_PATH, L"C:\\a\\.\\b\\..\\c") == S_OK && wseq(o, L"C:\\a\\c"));
    check("cch_canon_above_root", PathCchCanonicalize(o, MAX_PATH, L"C:\\a\\..\\..\\b") == S_OK && wseq(o, L"C:\\b"));
    check("cch_canon_prefixed", PathCchCanonicalize(o, MAX_PATH, L"\\\\?\\C:\\a\\..\\b") == S_OK && wseq(o, L"C:\\b"));
    check("cch_canon_trailing_dot", PathCchCanonicalize(o, MAX_PATH, L"C:\\a\\b.") == S_OK && wseq(o, L"C:\\a\\b"));
    check("cch_canon_naked_drive", PathCchCanonicalize(o, MAX_PATH, L"C:") == S_OK && wseq(o, L"C:\\"));
    check("cch_canon_small", PathCchCanonicalize(o, 4, L"C:\\abc") == E_INSUFF_HR);
    check("cch_canon_trailing_slash", PathCchCanonicalizeEx(o, MAX_PATH, L"C:\\a\\b", PATHCCH_ENSURE_TRAILING_SLASH) == S_OK && wseq(o, L"C:\\a\\b\\"));
    { volatile WCHAR *d = g_long; for (int i = 0; i < 300; i++) d[i] = 'a'; d[300] = 0; }
    hr = PathCchCanonicalize(o, MAX_PATH, g_long);
    check_num("cch_canon_too_long", hr == E_RANGE_HR, (unsigned)hr);

    const WCHAR *re = NULL;
    p = L"C:\\a\\b";
    check("cch_skip_root", PathCchSkipRoot(p, &re) == S_OK && re == p + 3);
    p = L"\\\\srv\\share\\x";
    check("cch_skip_root_unc", PathCchSkipRoot(p, &re) == S_OK && wseq(re, L"x"));
    p = L"\\\\?\\C:\\x";
    check("cch_skip_root_prefixed", PathCchSkipRoot(p, &re) == S_OK && wseq(re, L"x"));
    check("cch_skip_root_relative", PathCchSkipRoot(L"a\\b", &re) == E_INVALIDARG);

    b = wset(L"C:\\a\\b");
    check("cch_strip_to_root", PathCchStripToRoot(b, MAX_PATH) == S_OK && wseq(b, L"C:\\"));
    check("cch_strip_to_root_again", PathCchStripToRoot(b, MAX_PATH) == S_FALSE);
    b = wset(L"\\\\srv\\share\\x");
    check("cch_strip_to_root_unc", PathCchStripToRoot(b, MAX_PATH) == S_OK && wseq(b, L"\\\\srv\\share"));
    b = wset(L"a\\b");
    check("cch_strip_to_root_relative", PathCchStripToRoot(b, MAX_PATH) == E_INVALIDARG);
    b = wset(L"\\\\?\\C:\\x");
    check("cch_strip_prefix_disk", PathCchStripPrefix(b, MAX_PATH) == S_OK && wseq(b, L"C:\\x"));
    b = wset(L"\\\\?\\UNC\\srv\\sh");
    check("cch_strip_prefix_unc", PathCchStripPrefix(b, MAX_PATH) == S_OK && wseq(b, L"\\\\srv\\sh"));
    check("cch_strip_prefix_none", PathCchStripPrefix(b, MAX_PATH) == S_FALSE);

    check("cch_is_root", PathCchIsRoot(L"C:\\") && PathCchIsRoot(L"\\") && PathCchIsRoot(L"\\\\srv\\share") && PathCchIsRoot(L"\\\\srv") && PathCchIsRoot(L"\\\\?\\C:\\"));
    check("cch_not_root", !PathCchIsRoot(L"C:") && !PathCchIsRoot(L"C:\\a") && !PathCchIsRoot(L"\\\\srv\\share\\") && !PathCchIsRoot(NULL));

    WCHAR *out = NULL;
    check("alloc_combine", PathAllocCombine(L"C:\\a", L"b\\..\\c", 0, &out) == S_OK && wok(out, L"C:\\a\\c") && LocalFree(out) == NULL);
    out = NULL;
    check("alloc_canon", PathAllocCanonicalize(L"C:\\x\\.\\y", 0, &out) == S_OK && wok(out, L"C:\\x\\y") && LocalFree(out) == NULL);
    out = (WCHAR *)1;
    check("alloc_canon_bad_flags", PathAllocCanonicalize(L"C:\\x", PATHCCH_FORCE_ENABLE_LONG_NAME_PROCESS, &out) == E_INVALIDARG && out == NULL);
    { volatile WCHAR *d = g_long; d[0] = 'C'; d[1] = ':'; d[2] = '\\'; for (int i = 3; i < 303; i++) d[i] = 'a'; d[303] = 0; }
    out = NULL;
    check("alloc_canon_long_prefixed", PathAllocCanonicalize(g_long, PATHCCH_ALLOW_LONG_PATHS, &out) == S_OK && out && wstarts(out, L"\\\\?\\C:\\aaa") && LocalFree(out) == NULL);
    out = NULL;
    check("alloc_canon_long_refused", PathAllocCanonicalize(g_long, 0, &out) == E_RANGE_HR && out == NULL);
}

/* The shlwapi calls Notepad3 imports. StrCmpICA and StrCmpICW come in by ordinal (157, 158). */
int WINAPI StrCmpICA(LPCSTR a, LPCSTR b);
/* UrlCreateFromPathW, then PathCreateFromUrlW back: both must give the expected text. */
static int url_round_trip(const WCHAR *path, const WCHAR *want) {
    static WCHAR url[512], back[512];
    DWORD n = 512, m = 512;
    return UrlCreateFromPathW(path, url, &n, 0) == S_OK && wseq(url, want) && n == (DWORD)lstrlenW(want)
        && PathCreateFromUrlW(url, back, &m, 0) == S_OK && wseq(back, path);
}
static void notepad3_checks(void) {
    int v = 7;
    check("str_to_int_ex", StrToIntExW(L"  -42x", STIF_DEFAULT, &v) && v == -42);
    check("str_to_int_ex_hex", StrToIntExW(L"0x1F", STIF_SUPPORT_HEX, &v) && v == 31 && StrToIntExA("0x1F", STIF_DEFAULT, &v) && v == 0);
    /* The sign counts only for decimal digits. */
    check("str_to_int_ex_hex_sign", StrToIntExW(L"-0x1", STIF_SUPPORT_HEX, &v) && v == 1 && StrToIntExA(" -0x10", STIF_SUPPORT_HEX, &v) && v == 16
          && StrToIntExW(L"-0x1", STIF_DEFAULT, &v) && v == 0);
    check("str_to_int_ex_none", !StrToIntExW(L"abc", STIF_DEFAULT, &v) && v == 0 && StrToIntW(L"12abc") == 12);
    check("str_spn", StrSpnW(L"abcxyz", L"cba") == 3 && StrCSpnA("hello,world", ",") == 5 && StrCSpnW(L"abc", L"z") == 3);
    check("str_cmp_logical", StrCmpLogicalW(L"file2", L"file10") < 0 && StrCmpLogicalW(L"File10", L"file9") > 0
          && StrCmpLogicalW(L"a", L"A") == 0 && StrCmpLogicalW(L"x01", L"x1") >= 0);
    check("str_cmp_ica", StrCmpICA("Hello", "hELLO") == 0 && StrCmpICA("abc", "abd") < 0);
    /* the difference of the first unequal characters, after lowering (Microsoft's example) */
    check_num("str_cmp_ic_difference", StrCmpICA("abczb", "ABCDEFG") == 'z' - 'd' && StrCmpICW(L"abczb", L"ABCDEFG") == 'z' - 'd',
              (unsigned long long)StrCmpICA("abczb", "ABCDEFG"));
    check("str_cmp_icw_accents", StrCmpICW(L"\u00C9t\u00C9 \u0416", L"\u00E9t\u00E9 \u0436") == 0 && StrCmpICW(L"Hello", L"hELLO") == 0
          && StrCmpICW(L"\u00E9a", L"\u00E9b") < 0);
    PWSTR dup = NULL;
    check("sh_str_dup", SHStrDupW(L"dup", &dup) == S_OK && dup && dup[0] == 'd' && dup[3] == 0);
    CoTaskMemFree(dup);
    check("sh_str_dup_null", SHStrDupW(NULL, &dup) == E_INVALIDARG && dup == NULL);
    static WCHAR url[128];
    DWORD n = 128;
    check("url_from_path", UrlCreateFromPathW(L"C:\\a b\\c.txt", url, &n, 0) == S_OK && wseq(url, L"file:///C:/a%20b/c.txt") && n == 22);
    n = 4;
    check("url_from_path_small", UrlCreateFromPathW(L"C:\\a b\\c.txt", url, &n, 0) == E_POINTER && n == 23);
    /* "file:" alone for a relative path, "file:///" for a drive or the root of the current
       drive, "file://" for UNC; each comes back to the same path. */
    check("url_from_path_relative", url_round_trip(L"notes.txt", L"file:notes.txt") && url_round_trip(L"dir\\a b.txt", L"file:dir/a%20b.txt"));
    check("url_from_path_rooted", url_round_trip(L"\\notes.txt", L"file:///notes.txt") && url_round_trip(L"C:\\x\\100%.txt", L"file:///C:/x/100%25.txt"));
    check("url_from_path_unc", url_round_trip(L"\\\\host\\share\\f.txt", L"file://host/share/f.txt"));
    /* Characters above U+00FF stay as they are; U+0080 to U+00FF are escaped as one byte. A long
       run of CJK characters used to overrun the scratch buffer. */
    static WCHAR cjk[300], cjk_url[320];
    lstrcpyW(cjk, L"C:\\");
    lstrcpyW(cjk_url, L"file:///C:/");
    for (int i = 0; i < 200; i++) { cjk[3 + i] = 0x65E5; cjk_url[11 + i] = 0x65E5; }
    lstrcpyW(cjk + 203, L"\\caf\u00E9 b.txt");
    lstrcpyW(cjk_url + 211, L"/caf%E9%20b.txt");
    check("url_from_path_cjk", url_round_trip(cjk, cjk_url));
    /* A URL comes back as it is, in its own character width. */
    n = 128;
    check("url_from_path_already_url", UrlCreateFromPathW(L"http://x/\u0100y", url, &n, 0) == S_FALSE && wseq(url, L"http://x/\u0100y") && n == 11);
    n = 4;
    check("url_from_path_already_url_small", UrlCreateFromPathW(L"http://x/\u0100y", url, &n, 0) == E_POINTER && n == 12);
    static char aurl[64];
    n = 64;
    check("url_from_path_a", UrlCreateFromPathA("C:\\a b", aurl, &n, 0) == S_OK && seq(aurl, "file:///C:/a%20b") && n == 16
          && (n = 64, UrlCreateFromPathA("x\\y", aurl, &n, 0) == S_OK) && seq(aurl, "file:x/y"));
    check("url_is", UrlIsW(L"file:///C:/x", URLIS_FILEURL) && UrlIsW(L"mailto:a@b.c", URLIS_OPAQUE) && !UrlIsW(L"http://x/", URLIS_OPAQUE)
          && UrlIsW(L"http://x/?q=1", URLIS_HASQUERY) && UrlIsW(L"http://x/", URLIS_URL) && !UrlIsW(L"not a url", URLIS_URL));
    static WCHAR sz[32];
    check("byte_size_round", StrFormatByteSizeEx(1535, SFBS_FLAGS_ROUND_TO_NEAREST_DISPLAYED_DIGIT, sz, 32) == S_OK && wseq(sz, L"1.50 KB"));
    check("byte_size_truncate", StrFormatByteSizeEx(1535, SFBS_FLAGS_TRUNCATE_UNDISPLAYED_DECIMAL_DIGITS, sz, 32) == S_OK && wseq(sz, L"1.49 KB"));
}

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    g_quote = (QuoteFn)(void *)PathQuoteSpacesW;
    g_unquote = (QuoteFn)(void *)PathUnquoteSpacesW;
    file_checks();
    parse_checks();
    edit_checks();
    w_only_checks();
    string_checks();
    pathcch_checks();
    notepad3_checks();
    finish("glue_shlwapi");
}
