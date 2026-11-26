/* Console input and output on a terminal. The test runs this under `script` to get one. */
#include "glue_common.h"

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);

    DWORD mode = 0;
    check("console_mode_input", GetConsoleMode(in, &mode) && (mode & ENABLE_LINE_INPUT));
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
    finish("glue_console");
}
