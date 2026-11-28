/* Console calls Rust TUI crates (crossterm) and ninja's status line use: cursor visibility,
   the window rectangle and WriteConsoleOutput. Runs on a terminal of 80x24 (the test sets it);
   the test also checks the escape sequences the calls write. */
#include "glue_common.h"

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);

    CONSOLE_CURSOR_INFO ci = { 25, FALSE };
    check("hide_cursor", SetConsoleCursorInfo(g_out, &ci));
    CONSOLE_CURSOR_INFO got = { 0, TRUE };
    check("cursor_info_kept", GetConsoleCursorInfo(g_out, &got) && got.dwSize == 25 && !got.bVisible);
    ci.dwSize = 0;
    SetLastError(0);
    check_num("cursor_size_zero_invalid", !SetConsoleCursorInfo(g_out, &ci) && GetLastError() == ERROR_INVALID_PARAMETER, GetLastError());
    ci.dwSize = 25; ci.bVisible = TRUE;
    check("show_cursor", SetConsoleCursorInfo(g_out, &ci));

    /* The window is the terminal's: asking for it as it is works, resizing it does not. */
    SMALL_RECT same = { 0, 0, 79, 23 };
    check("window_info_unchanged", SetConsoleWindowInfo(g_out, TRUE, &same));
    SMALL_RECT smaller = { 0, 0, 39, 11 };
    SetLastError(0);
    check_num("window_info_resize_unsupported", !SetConsoleWindowInfo(g_out, TRUE, &smaller) && GetLastError() == ERROR_NOT_SUPPORTED, GetLastError());

    /* Two cells at column 3, row 2; the cursor comes back where it was. */
    CHAR_INFO cells[2];
    cells[0].Char.UnicodeChar = L'H'; cells[0].Attributes = FOREGROUND_GREEN | FOREGROUND_INTENSITY;
    cells[1].Char.UnicodeChar = L'i'; cells[1].Attributes = FOREGROUND_GREEN | FOREGROUND_INTENSITY;
    COORD size = { 2, 1 }, from = { 0, 0 };
    SMALL_RECT region = { 2, 1, 3, 1 };
    check("write_cells", WriteConsoleOutputW(g_out, cells, size, from, &region) && region.Left == 2 && region.Right == 3 && region.Top == 1);
    SMALL_RECT clipped = { 78, 3, 85, 3 };
    COORD wide = { 8, 1 };
    CHAR_INFO row[8];
    for (int i = 0; i < 8; i++) { row[i].Char.UnicodeChar = L'z'; row[i].Attributes = 7; }
    check("write_cells_clipped", WriteConsoleOutputW(g_out, row, wide, from, &clipped) && clipped.Left == 78 && clipped.Right == 79);

    /* An ANSI cell is a byte in the output code page: 0xC4 is a horizontal line in CP437. */
    check("output_cp_437", SetConsoleOutputCP(437));
    CHAR_INFO line[1];
    line[0].Char.AsciiChar = (CHAR)0xC4; line[0].Attributes = 7;
    COORD one = { 1, 1 };
    SMALL_RECT at = { 5, 6, 5, 6 };
    check("write_cp437_cell", WriteConsoleOutputA(g_out, line, one, from, &at));
    SetConsoleOutputCP(CP_UTF8);

    put("\n");
    finish("glue_console_cells");
}
