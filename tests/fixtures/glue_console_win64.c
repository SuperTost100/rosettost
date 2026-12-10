/* Console input and output on a terminal. The test runs this under `script` to get one. */
#include "glue_common.h"

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);

    DWORD mode = 0;
    check("console_mode_input", GetConsoleMode(in, &mode) && (mode & ENABLE_LINE_INPUT) && (mode & ENABLE_ECHO_INPUT));
    DWORD in_mode = mode;
    check("console_mode_output", GetConsoleMode(g_out, &mode));

    /* Line input returns one line ending in "\r\n", like conhost. */
    WCHAR wb[64];
    DWORD got = 0;
    BOOL ok = ReadConsoleW(in, wb, 64, &got, NULL);
    wb[got < 64 ? got : 63] = 0;
    check_num("read_console_line", ok && got == 5 && wseq(wb, L"abc\r\n"), got);
    char b[64];
    got = 0;
    ok = ReadFile(in, b, 63, &got, NULL);
    b[got] = 0;
    check_num("read_file_line", ok && got == 5 && seq(b, "def\r\n"), got);
    got = 0;
    ok = ReadConsoleW(in, wb, 64, &got, NULL);
    wb[got < 64 ? got : 63] = 0;
    check_num("read_console_utf8", ok && got == 4 && wseq(wb, L"\x00e9\x20ac\r\n"), got);

    /* Turning off echo input hides typed text, as for a password prompt. Echo without line
       input and undefined flags are rejected like conhost does. */
    SetLastError(0);
    check_num("echo_without_line_rejected", !SetConsoleMode(in, ENABLE_ECHO_INPUT) && GetLastError() == ERROR_INVALID_PARAMETER, GetLastError());
    SetLastError(0);
    check_num("unknown_mode_bit_rejected", !SetConsoleMode(in, in_mode | 0x80000000u) && GetLastError() == ERROR_INVALID_PARAMETER, GetLastError());
    check("echo_off", SetConsoleMode(in, in_mode & ~ENABLE_ECHO_INPUT));
    check("echo_off_reported", GetConsoleMode(in, &mode) && !(mode & ENABLE_ECHO_INPUT) && (mode & ENABLE_LINE_INPUT));
    got = 0;
    ok = ReadConsoleW(in, wb, 64, &got, NULL);
    wb[got < 64 ? got : 63] = 0;
    check_num("read_without_echo", ok && got == 8 && wseq(wb, L"hidden\r\n"), got);
    check("echo_on_again", SetConsoleMode(in, in_mode));

    /* A character outside the BMP read one WCHAR at a time arrives as both surrogates. */
    WCHAR one = 0;
    got = 0;
    ok = ReadConsoleW(in, &one, 1, &got, NULL);
    check_num("read_high_surrogate", ok && got == 1 && one == 0xD83D, ok ? one : 0);
    one = 0;
    got = 0;
    ok = ReadConsoleW(in, &one, 1, &got, NULL);
    check_num("read_low_surrogate", ok && got == 1 && one == 0xDE00, ok ? one : 0);
    got = 0;
    ok = ReadConsoleW(in, wb, 64, &got, NULL);
    wb[got < 64 ? got : 63] = 0;
    check_num("read_rest_of_line", ok && got == 2 && wseq(wb, L"\r\n"), got);

    /* CONIN$ and CONOUT$ are the console too, with the same newline translation. */
    HANDLE cin = CreateFileA("CONIN$", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    got = 0;
    ok = ReadFile(cin, b, 63, &got, NULL);
    b[got] = 0;
    check_num("conin_read_line", ok && got == 5 && seq(b, "con\r\n"), got);
    CloseHandle(cin);
    HANDLE cout = CreateFileA("CONOUT$", GENERIC_WRITE, FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    DWORD cw = 0;
    WriteFile(cout, "<c1\r\nc2>\r\n", 10, &cw, NULL);
    CloseHandle(cout);

    /* "\r\n" reaches the terminal as a single newline, also when split across two writes, and
       so does "\n" followed by "\r", the order in which the CRT writes a console newline. A lone
       "\r" still returns to the start of the line. */
    DWORD w = 0;
    WriteConsoleW(g_out, L"<w1\r\nw2\r", 8, &w, NULL);
    WriteConsoleW(g_out, L"\n", 1, &w, NULL);
    WriteFile(g_out, "f1\r\nf2\r\n", 8, &w, NULL);
    WriteConsoleW(g_out, L"g0\n", 3, &w, NULL);
    WriteConsoleW(g_out, L"\r", 1, &w, NULL);
    WriteConsoleW(g_out, L"g1\rg2>\n", 7, &w, NULL);

    /* A progress line ending in "\r" reaches the terminal before the next write. The test waits
       to see it before typing the line read here. */
    WriteConsoleW(g_out, L"prog\r", 5, &w, NULL);
    got = 0;
    ok = ReadConsoleW(in, wb, 64, &got, NULL);
    check_num("read_after_progress", ok && got == 4, got);

    /* A key typed next gives a key-down and a key-up record. Reading them one at a time leaves
       the key-up queued after the first read. */
    INPUT_RECORD rec;
    DWORD nrec = 0, pending = 0;
    ok = ReadConsoleInputW(in, &rec, 1, &nrec);
    check("read_key_down_record", ok && nrec == 1 && rec.EventType == KEY_EVENT && rec.Event.KeyEvent.bKeyDown && rec.Event.KeyEvent.uChar.UnicodeChar == 'k');
    check_num("key_up_record_still_queued", GetNumberOfConsoleInputEvents(in, &pending) && pending == 1, pending);
    if (pending == 1) {
        ok = ReadConsoleInputW(in, &rec, 1, &nrec);
        check("read_key_up_record", ok && nrec == 1 && rec.EventType == KEY_EVENT && !rec.Event.KeyEvent.bKeyDown && rec.Event.KeyEvent.uChar.UnicodeChar == 'k');
    }
    finish("glue_console");
}
