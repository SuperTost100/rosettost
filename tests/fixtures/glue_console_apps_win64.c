/* The user32, shell32, kernel32 and netapi32 calls console programs make (plink, 7-Zip, fd,
   Python, sqlite3_analyzer): wsprintf, character stepping, the known folders, DLL directories,
   account queries, the window questions, and GetProcAddress of a lowered API the program does
   not import. */
#include "glue_common.h"
#include <shlobj.h>
#include <knownfolders.h>
#include <lm.h>
#include <stdarg.h>

static const GUID g_profile = { 0x5e6c858f, 0x0e22, 0x4760, { 0x9a, 0xfe, 0xea, 0x33, 0x17, 0xb6, 0x71, 0x73 } };
static const GUID g_bogus = { 0x12345678, 0x1234, 0x1234, { 1, 2, 3, 4, 5, 6, 7, 8 } };

static int wvs(char *out, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = wvsprintfA(out, fmt, ap);
    va_end(ap);
    return n;
}

/* "C:" plus the host path with backslashes: the Windows form of a host folder. */
static void win_form(const char *host, char *out) {
    out[0] = 'C'; out[1] = ':';
    DWORD i = 0;
    for (; host[i]; i++) out[2 + i] = host[i] == '/' ? '\\' : host[i];
    out[2 + i] = 0;
}

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcA(h, m, w, l); }
static LRESULT CALLBACK wndproc2(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcA(h, m, w, l); }

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    static char buf[1100];
    static WCHAR wbuf[1100];

    /* --- wsprintf --- */
    int n = wsprintfA(buf, "%d|%5d|%-5d|%05d|%x|%#X|%u|%s|%.2s|%c|%S|%I64d|%%|%hd|%ls|%3c|%-4s|",
                      -42, 7, 7, -7, 255, 255, 3000000000u, "str", "abc", 'Z', L"wide",
                      (long long)-1234567890123LL, 70000, L"w2", 'q', "ab");
    const char *want = "-42|    7|7    |-0007|ff|0XFF|3000000000|str|ab|Z|wide|-1234567890123|%|4464|w2|  q|ab  |";
    check("wsprintfA_conversions", seq(buf, want) && n == (int)slen(want));
    if (!seq(buf, want)) { put("  got "); put(buf); put("\n"); }
    n = wsprintfA(buf, "[%s]", (char *)NULL);
    check("wsprintfA_null_string", seq(buf, "[(null)]") && n == 8);
    n = wsprintfA(buf, "%p", (void *)0x1234);
#ifdef _WIN64
    check("wsprintfA_pointer", seq(buf, "0000000000001234") && n == 16);
#else
    check("wsprintfA_pointer", seq(buf, "00001234") && n == 8);
#endif
    n = wsprintfA(buf, "%.3d|%#x|%lu|%li", 5, 0, 4000000000u, -5);
    check("wsprintfA_precision_and_long", seq(buf, "005|0x0|4000000000|-5"));
    /* An unknown type prints its letter, and the rest of the format goes on as usual. */
    n = wsprintfA(buf, "a%qb");
    check("wsprintfA_unknown_type_prints_letter", seq(buf, "aqb") && n == 3);
    static char big[1300];
    for (int i = 0; i < 1299; i++) big[i] = 'x';
    big[1299] = 0;
    n = wsprintfA(buf, "%s", big);
    check_num("wsprintfA_truncates_at_1024", n == 1023 && buf[1023] == 0 && buf[1022] == 'x', (unsigned long long)n);
    n = wsprintfW(wbuf, L"%s=%d,%S,%c,%C", L"k\u00e9y", 12, "n\xc3\xa9", L'\u00e9', 'A');
    check("wsprintfW_conversions", wseq(wbuf, L"k\u00e9y=12,n\u00e9,\u00e9,A") && n == 13);
    n = wsprintfA(buf, "%S", L"\u00e9t\u00e9");
    check("wsprintfA_wide_argument_in_utf8", seq(buf, "\xc3\xa9t\xc3\xa9") && n == 5);
    /* An encoded surrogate (ED A0 80) or an overlong form (E0 80 80) is not UTF-8, so each of
       its bytes stands for itself; ED 9F BF is U+D7FF. */
    n = wsprintfW(wbuf, L"%S|%S|%S", "\xed\xa0\x80", "\xe0\x80\x80", "\xed\x9f\xbf");
    check("wsprintfW_invalid_utf8_bytes_stand_for_themselves",
          wseq(wbuf, L"\x00ed\x00a0\x0080|\x00e0\x0080\x0080|\xd7ff") && n == 9);
    n = wvs(buf, "%s-%d-%I64u", "va", 9, 18446744073709551615ULL);
    check("wvsprintfA_va_list", seq(buf, "va-9-18446744073709551615"));

    /* --- character stepping --- */
    const char *s = "abc";
    check("CharPrevExA_steps_one_byte", CharPrevExA(CP_ACP, s, s + 2, 0) == s + 1);
    check("CharPrevExA_stops_at_start", CharPrevExA(CP_ACP, s, s, 0) == s);
    check("CharNextA_stops_at_nul", CharNextA(s + 2) == s + 3 && CharNextA(s + 3) == s + 3);
    const WCHAR *ws = L"xy";
    check("CharPrevW_and_CharNextW", CharPrevW(ws, ws + 1) == ws && CharNextW(ws + 2) == ws + 2 && CharNextW(ws) == ws + 1);

    /* --- known folders --- */
    static char home[1024], home_win[1100];
    DWORD hl = GetEnvironmentVariableA("HOME", home, sizeof(home));
    win_form(home, home_win);
    PWSTR kp = NULL;
    HRESULT hr = SHGetKnownFolderPath(&g_profile, 0, NULL, &kp);
    static char kp8[1100];
    if (kp) WideCharToMultiByte(CP_UTF8, 0, kp, -1, kp8, sizeof(kp8), NULL, NULL);
    check("SHGetKnownFolderPath_profile_is_home", hl > 0 && hr == S_OK && seq(kp8, home_win));
    if (hr == S_OK && !seq(kp8, home_win)) { put("  got "); put(kp8); put(" want "); put(home_win); put("\n"); }
    CoTaskMemFree(kp);
    kp = (PWSTR)1;
    hr = SHGetKnownFolderPath(&g_bogus, 0, NULL, &kp);
    check("SHGetKnownFolderPath_unknown_guid", hr == E_INVALIDARG && kp == NULL);
    hr = SHGetFolderPathA(NULL, CSIDL_PROFILE, NULL, 0, buf);
    check("SHGetFolderPathA_profile", hr == S_OK && seq(buf, home_win));
    hr = SHGetFolderPathW(NULL, 0x7F, NULL, 0, wbuf);
    check("SHGetFolderPathW_unknown_csidl", hr == E_INVALIDARG);

    /* --- DLL directories --- */
    static char cwd[1024];
    GetCurrentDirectoryA(sizeof(cwd), cwd);
    static WCHAR wcwd[1024];
    MultiByteToWideChar(CP_UTF8, 0, cwd, -1, wcwd, 1024);
    DLL_DIRECTORY_COOKIE ck = AddDllDirectory(wcwd);
    check("AddDllDirectory_existing", ck != NULL);
    SetLastError(0);
    check("AddDllDirectory_relative", AddDllDirectory(L"relative\\dir") == NULL && GetLastError() == ERROR_INVALID_PARAMETER);
    SetLastError(0);
    check("AddDllDirectory_missing", AddDllDirectory(L"C:\\no\\such\\rosettost\\dir") == NULL && GetLastError() == ERROR_FILE_NOT_FOUND);
    check("RemoveDllDirectory_once", RemoveDllDirectory(ck));
    SetLastError(0);
    check("RemoveDllDirectory_twice", !RemoveDllDirectory(ck) && GetLastError() == ERROR_INVALID_PARAMETER);
    check("SetDefaultDllDirectories", SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS) && !SetDefaultDllDirectories(1));
    HMODULE k32 = LoadLibraryExW(L"kernel32.dll", NULL, LOAD_LIBRARY_SEARCH_DEFAULT_DIRS | LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR);
    check("LoadLibraryExW_search_flags", k32 != NULL);

    /* --- netapi32 --- */
    LPWSTR dc = (LPWSTR)1;
    check("NetGetDCName_no_domain", NetGetDCName(NULL, NULL, (LPBYTE *)&dc) == NERR_DCNotFound && dc == NULL);
    static WCHAR user[256];
    DWORD ul = 256;
    GetUserNameW(user, &ul);
    USER_INFO_1 *ui = NULL;
    NET_API_STATUS st = NetUserGetInfo(NULL, user, 1, (LPBYTE *)&ui);
    static char ui_home[1100];
    if (st == NERR_Success && ui) WideCharToMultiByte(CP_UTF8, 0, ui->usri1_home_dir, -1, ui_home, sizeof(ui_home), NULL, NULL);
    check("NetUserGetInfo_level1", st == NERR_Success && ui && wseq(ui->usri1_name, user) && seq(ui_home, home_win)
          && ui->usri1_password == NULL && (ui->usri1_priv == USER_PRIV_USER || ui->usri1_priv == USER_PRIV_ADMIN));
    check("NetApiBufferFree", NetApiBufferFree(ui) == NERR_Success && NetApiBufferFree(NULL) == NERR_Success);
    ui = NULL;
    check("NetUserGetInfo_unknown_user", NetUserGetInfo(NULL, L"no_such_user_rosettost", 1, (LPBYTE *)&ui) == NERR_UserNotFound && ui == NULL);
    check("NetUserGetInfo_bad_level", NetUserGetInfo(NULL, user, 99, (LPBYTE *)&ui) == ERROR_INVALID_LEVEL);

    /* --- window questions, before any window exists --- */
    check("GetCapture_none", GetCapture() == NULL);
    check("GetClipboardOwner_none", GetClipboardOwner() == NULL);
    check("GetForegroundWindow_none", GetForegroundWindow() == NULL);
    check("GetQueueStatus_empty", GetQueueStatus(QS_ALLINPUT) == 0);
    check("FindWindowA_pageant_absent", FindWindowA("Pageant", "Pageant") == NULL);
    POINT pt;
    SetLastError(0);
    BOOL cur = GetCursorPos(&pt);
    check("GetCursorPos_answers", cur || GetLastError() == ERROR_ACCESS_DENIED);
    check("WaitForInputIdle_bad_handle", WaitForInputIdle((HANDLE)(ULONG_PTR)0x1234, 0) == WAIT_FAILED);
    MessageBeep(MB_OK);

    /* --- window questions with a window --- */
    WNDCLASSA wc;
    zero(&wc, sizeof(wc));
    wc.lpfnWndProc = wndproc;
    wc.lpszClassName = "RtConsoleProbe";
    ATOM atom = RegisterClassA(&wc);
    HWND hwnd = CreateWindowExA(0, "RtConsoleProbe", "Probe Title", WS_OVERLAPPEDWINDOW, 0, 0, 100, 100, NULL, NULL, NULL, NULL);
    check("FindWindowA_by_class_and_title", atom && hwnd && FindWindowA("rtconsoleprobe", "probe title") == hwnd);
    check("FindWindowA_by_atom", FindWindowA((LPCSTR)(ULONG_PTR)atom, NULL) == hwnd);
    check("FindWindowW_wrong_title", FindWindowW(L"RtConsoleProbe", L"Other") == NULL);
    check("SetWindowLongPtr_userdata", SetWindowLongPtrA(hwnd, GWLP_USERDATA, 1234) == 0 && GetWindowLongPtrA(hwnd, GWLP_USERDATA) == 1234
          && SetWindowLongPtrW(hwnd, GWLP_USERDATA, 99) == 1234);
    check("SetWindowLongPtr_wndproc", GetWindowLongPtrW(hwnd, GWLP_WNDPROC) == (LONG_PTR)wndproc
          && SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)wndproc2) == (LONG_PTR)wndproc && GetWindowLongPtrW(hwnd, GWLP_WNDPROC) == (LONG_PTR)wndproc2);
    check("GetWindowLongPtr_style", (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CAPTION) == WS_CAPTION);
    SetLastError(0);
    check("GetWindowLongPtr_bad_index", GetWindowLongPtrW(hwnd, 4096) == 0 && GetLastError() == ERROR_INVALID_INDEX);
    SetLastError(0);
#ifdef _WIN64
    check("GetWindowLong_refuses_wndproc_on_win64", GetWindowLongW(hwnd, -4) == 0 && GetLastError() == ERROR_INVALID_INDEX);
#else
    check("GetWindowLong_wndproc_on_x86", GetWindowLongW(hwnd, -4) == (LONG)wndproc2);
#endif
    SetLastError(0);
    check("GetWindowLongPtr_bad_window", GetWindowLongPtrW((HWND)(ULONG_PTR)0x77, GWLP_USERDATA) == 0 && GetLastError() == ERROR_INVALID_WINDOW_HANDLE);
    PostMessageA(hwnd, WM_USER + 1, 0, 0);
    DWORD qs = GetQueueStatus(QS_POSTMESSAGE);
    check_num("GetQueueStatus_posted", qs == ((QS_POSTMESSAGE << 16) | QS_POSTMESSAGE), qs);
    qs = GetQueueStatus(QS_POSTMESSAGE);
    check_num("GetQueueStatus_not_new_twice", qs == (QS_POSTMESSAGE << 16), qs);
    SetLastError(0);
    check("UnregisterClassA_with_windows", !UnregisterClassA("RtConsoleProbe", NULL) && GetLastError() == ERROR_CLASS_HAS_WINDOWS);
    DestroyWindow(hwnd);
    check("UnregisterClassA_after_destroy", UnregisterClassA("RtConsoleProbe", NULL));
    SetLastError(0);
    check("UnregisterClassW_unknown", !UnregisterClassW(L"RtConsoleProbe", NULL) && GetLastError() == ERROR_CLASS_DOES_NOT_EXIST);

    /* --- GetProcAddress of a lowered API nothing imports (Rust's std finds WaitOnAddress so) --- */
    HMODULE synch = GetModuleHandleA("api-ms-win-core-synch-l1-2-0");
    typedef BOOL(WINAPI * WaitOnAddressFn)(volatile VOID *, PVOID, SIZE_T, DWORD);
    typedef void(WINAPI * WakeFn)(PVOID);
    WaitOnAddressFn wait_on = (WaitOnAddressFn)GetProcAddress(synch, "WaitOnAddress");
    WakeFn wake = (WakeFn)GetProcAddress(synch, "WakeByAddressSingle");
    volatile LONG word = 1;
    LONG other = 2;
    check("GetProcAddress_unimported_WaitOnAddress", wait_on && wake && wait_on(&word, &other, sizeof(LONG), 0));
    if (wake) wake((PVOID)&word);
    check("GetProcAddress_unknown_name", GetProcAddress(synch, "NoSuchApiRosettost") == NULL);
    /* A system DLL the program loads by name and never imports (PuTTY loads Winsock so). */
    HMODULE wsmod = LoadLibraryA("ws2_32.dll");
    typedef int(WINAPI * StartupFn)(WORD, void *);
    StartupFn startup = wsmod ? (StartupFn)GetProcAddress(wsmod, "WSAStartup") : NULL;
    static char wsa[512];
    check("LoadLibrary_unimported_system_dll", wsmod != NULL && startup != NULL && startup(0x0202, wsa) == 0);
    HMODULE kmod = GetModuleHandleA("kernel32.dll");
    check("system_dlls_have_their_own_handles", wsmod != kmod && GetModuleHandleA("ws2_32") == wsmod);
    check("GetProcAddress_scoped_to_its_dll", GetProcAddress(wsmod, "GetModuleHandleA") == NULL
          && GetProcAddress(kmod, "WSAStartup") == NULL && GetProcAddress(kmod, "GetModuleHandleA") != NULL);
    HANDLE ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    CloseHandle(ev);

    finish("glue_console_apps");
}
