/* Win32 GUI semantics that apps rely on: the order of creation and destruction messages,
   message queue priorities, a dialog built from a resource template, text metrics and pixels
   read back from DIBs. Runs headless (ROSETTOST_HEADLESS_GUI=1). */
#include <winsock2.h>
#include "glue_common.h"
#include <shlobj.h>
#include <commctrl.h>

#define IDD_FORM 100
#define IDC_NAME 101
#define IDC_COUNT 102
#define IDC_LABEL 103
#define IDC_CHECK 104

/* ---- message log ---- */
static char g_log[1024];
static DWORD g_log_len;
static int g_logging;

static void log_add(const char *s) {
    if (!g_logging) return;
    if (g_log_len) g_log[g_log_len++] = ' ';
    while (*s && g_log_len < sizeof g_log - 1) g_log[g_log_len++] = *s++;
    g_log[g_log_len] = 0;
}

static const char *msg_name(UINT m) {
    switch (m) {
    case WM_GETMINMAXINFO: return "minmax";
    case WM_NCCREATE: return "nccreate";
    case WM_NCCALCSIZE: return "nccalcsize";
    case WM_CREATE: return "create";
    case WM_SIZE: return "size";
    case WM_MOVE: return "move";
    case WM_PARENTNOTIFY: return "parentnotify";
    case WM_DESTROY: return "destroy";
    case WM_NCDESTROY: return "ncdestroy";
    default: return NULL;
    }
}

static void log_msg(char who, UINT m) {
    const char *n = msg_name(m);
    if (!n) return;
    char b[32]; DWORD i = 0;
    b[i++] = who; b[i++] = ':';
    while (*n) b[i++] = *n++;
    b[i] = 0;
    log_add(b);
}

static void expect_log(const char *name, const char *want) {
    check(name, seq(g_log, want));
    if (!seq(g_log, want)) { put("  got  "); put(g_log); put("\n  want "); put(want); put("\n"); }
    g_log_len = 0; g_log[0] = 0;
}

static LRESULT CALLBACK parent_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    log_msg('P', m);
    return DefWindowProcW(h, m, w, l);
}
static LRESULT CALLBACK child_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    log_msg('C', m);
    return DefWindowProcW(h, m, w, l);
}

/* ---- queue window ---- */
static int g_sent_in_send, g_paints;
static char g_order[256];
static DWORD g_order_len;

static void order_add(char c) { if (g_order_len < sizeof g_order - 1) { g_order[g_order_len++] = c; g_order[g_order_len] = 0; } }

static LRESULT CALLBACK queue_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_APP + 2:
        g_sent_in_send = InSendMessage() ? 1 : 0;
        return 99;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(h, &ps);
        EndPaint(h, &ps);
        g_paints++;
        order_add('p');
        return 0;
    }
    case WM_TIMER:
        order_add('t');
        return 0;
    case WM_APP + 1:
        order_add('a');
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static DWORD WINAPI sender(LPVOID arg) {
    HWND h = (HWND)arg;
    LRESULT r = SendMessageW(h, WM_APP + 2, 0, 0);
    PostMessageW(h, WM_APP + 3, (WPARAM)r, 0);
    return 0;
}

/* Paints green over far more than its own area. */
static LRESULT CALLBACK overpaint_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_PRINTCLIENT || m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = m == WM_PAINT ? BeginPaint(h, &ps) : (HDC)w;
        RECT big = { -1000, -1000, 1000, 1000 };
        HBRUSH g = CreateSolidBrush(RGB(0, 255, 0));
        FillRect(dc, &big, g);
        DeleteObject(g);
        if (m == WM_PAINT) EndPaint(h, &ps);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static int g_erases;
static LRESULT CALLBACK erase_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_ERASEBKGND) g_erases++;
    return DefWindowProcW(h, m, w, l);
}

static ATOM register_class(const WCHAR *name, WNDPROC proc) {
    WNDCLASSW wc;
    zero(&wc, sizeof wc);
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = name;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    return RegisterClassW(&wc);
}

static void test_message_order(void) {
    register_class(L"RtParent", parent_proc);
    register_class(L"RtChild", child_proc);
    g_logging = 1;
    HWND p = CreateWindowExW(0, L"RtParent", L"parent", WS_OVERLAPPEDWINDOW, 10, 10, 300, 200, NULL, NULL,
                             GetModuleHandleW(NULL), NULL);
    /* an overlapped window gets WM_SIZE and WM_MOVE from its first ShowWindow, not from CreateWindow */
    expect_log("create_top_level_order", "P:minmax P:nccreate P:nccalcsize P:create");
    HWND c = CreateWindowExW(0, L"RtChild", L"child", WS_CHILD | WS_VISIBLE, 5, 5, 50, 20, p, (HMENU)7,
                             GetModuleHandleW(NULL), NULL);
    expect_log("create_child_order", "C:nccreate C:nccalcsize C:create C:size C:move P:parentnotify");
    check("child_id", GetDlgCtrlID(c) == 7 && GetParent(c) == p);
    ShowWindow(p, SW_SHOWNOACTIVATE);
    expect_log("first_show_sizes", "P:size P:move");
    ShowWindow(p, SW_HIDE);
    ShowWindow(p, SW_SHOWNOACTIVATE);
    expect_log("second_show_quiet", "");
    HWND pop = CreateWindowExW(0, L"RtParent", L"popup", WS_POPUP, 0, 0, 50, 50, NULL, NULL, GetModuleHandleW(NULL), NULL);
    expect_log("create_popup_order", "P:nccreate P:nccalcsize P:create P:size P:move");
    DestroyWindow(pop);
    expect_log("destroy_popup_order", "P:destroy P:ncdestroy");
    DestroyWindow(p);
    expect_log("destroy_order", "P:destroy C:destroy C:ncdestroy P:ncdestroy");
    check("destroyed", !IsWindow(p) && !IsWindow(c));
    g_logging = 0;
}

/* ShowWindow's minimize and restore: one WM_SIZE each, with SIZE_MINIMIZED (1) and
   SIZE_RESTORED (0), and IsIconic follows. A minimized top-level window stays visible. */
static char g_sizes[32];
static DWORD g_sizes_len;
static LRESULT CALLBACK size_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_SIZE && g_sizes_len < sizeof g_sizes - 1) { g_sizes[g_sizes_len++] = (char)('0' + (int)w); g_sizes[g_sizes_len] = 0; }
    return DefWindowProcW(h, m, w, l);
}
static void test_minimize(void) {
    register_class(L"RtSizes", size_proc);
    HWND h = CreateWindowExW(0, L"RtSizes", L"sizes", WS_OVERLAPPEDWINDOW, 10, 10, 200, 100, NULL, NULL,
                             GetModuleHandleW(NULL), NULL);
    ShowWindow(h, SW_SHOWNOACTIVATE);
    ShowWindow(h, SW_MINIMIZE);
    check("minimize_iconic", IsIconic(h) && IsWindowVisible(h) && (GetWindowLongW(h, GWL_STYLE) & WS_MINIMIZE));
    ShowWindow(h, SW_MINIMIZE);
    ShowWindow(h, SW_RESTORE);
    check("restore_not_iconic", !IsIconic(h) && !(GetWindowLongW(h, GWL_STYLE) & WS_MINIMIZE));
    check("minimize_restore_sizes", seq(g_sizes, "010"));
    if (!seq(g_sizes, "010")) { put("  got "); put(g_sizes); put("\n"); }
    DestroyWindow(h);
}

/* A message-only window (parent HWND_MESSAGE) gets messages but is no top-level window. */
static int g_msgonly_hits;
static LRESULT CALLBACK msgonly_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_APP + 9) g_msgonly_hits++;
    return DefWindowProcW(h, m, w, l);
}
static BOOL CALLBACK find_top(HWND h, LPARAM l) { if (h == (HWND)l) g_msgonly_hits += 100; return TRUE; }
static void test_message_only(void) {
    register_class(L"RtMsgOnly", msgonly_proc);
    HWND h = CreateWindowExW(0, L"RtMsgOnly", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, GetModuleHandleW(NULL), NULL);
    check("message_only_create", h != NULL && IsWindow(h) && !IsWindowVisible(h));
    PostMessageW(h, WM_APP + 9, 0, 0);
    MSG m;
    while (PeekMessageW(&m, h, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
    EnumWindows(find_top, (LPARAM)h);
    check_num("message_only_messages", g_msgonly_hits == 1, (unsigned long long)g_msgonly_hits);
    DestroyWindow(h);
    check("message_only_destroy", !IsWindow(h));
}

static void test_queue(void) {
    register_class(L"RtQueue", queue_proc);
    HWND h = CreateWindowExW(0, L"RtQueue", L"queue", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 20, 20, 200, 100, NULL,
                             NULL, GetModuleHandleW(NULL), NULL);
    UpdateWindow(h);
    check("update_window_paints", g_paints == 1);
    MSG m;
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&m);

    /* posted messages come before WM_PAINT, and WM_PAINT before WM_TIMER */
    g_order_len = 0; g_order[0] = 0;
    SetTimer(h, 1, 1, NULL);
    Sleep(30);
    InvalidateRect(h, NULL, TRUE);
    PostMessageW(h, WM_APP + 1, 0, 0);
    DWORD start = GetTickCount();
    while (g_order_len < 3 && GetTickCount() - start < 2000) {
        if (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
    }
    KillTimer(h, 1);
    while (PeekMessageW(&m, NULL, WM_TIMER, WM_TIMER, PM_REMOVE)) {}
    check("posted_paint_timer_order", g_order_len >= 3 && g_order[0] == 'a' && g_order[1] == 'p' && g_order[2] == 't');
    if (g_order_len < 3 || g_order[0] != 'a') { put("  got "); put(g_order); put("\n"); }

    /* a message sent from another thread is handled inside GetMessage, which doesn't return it */
    HANDLE t = CreateThread(NULL, 0, sender, h, 0, NULL);
    BOOL got = GetMessageW(&m, NULL, 0, 0);
    check_num("cross_thread_send_handled_in_get", got && m.message == WM_APP + 3 && m.wParam == 99 && g_sent_in_send,
              m.message);
    WaitForSingleObject(t, 5000);
    CloseHandle(t);
    check("same_thread_send_direct", SendMessageW(h, WM_APP + 2, 0, 0) == 99 && !g_sent_in_send);

    /* the filter picks a later message first */
    PostMessageW(h, WM_APP + 5, 0, 0);
    PostMessageW(h, WM_APP + 6, 0, 0);
    check("peek_filter", PeekMessageW(&m, NULL, WM_APP + 6, WM_APP + 6, PM_REMOVE) && m.message == WM_APP + 6);
    m.message = 0;
    check_num("peek_rest", PeekMessageW(&m, NULL, 0, 0, PM_REMOVE) && m.message == WM_APP + 5, m.message);
    check("peek_noremove", (PostMessageW(h, WM_APP + 7, 0, 0), PeekMessageW(&m, NULL, 0, 0, PM_NOREMOVE)) &&
                               PeekMessageW(&m, NULL, 0, 0, PM_REMOVE) && m.message == WM_APP + 7);

    /* WM_QUIT waits until the posted messages are gone */
    PostQuitMessage(7);
    PostMessageW(h, WM_APP + 4, 0, 0);
    BOOL a = GetMessageW(&m, NULL, 0, 0);
    UINT first = m.message;
    BOOL b = GetMessageW(&m, NULL, 0, 0);
    check_num("quit_after_posted", a && first == WM_APP + 4 && !b && m.message == WM_QUIT && m.wParam == 7,
              first * 1000000ull + m.message);
    DestroyWindow(h);
}

/* ---- dialog from a resource ---- */
static int g_init_param, g_ok_commands;

static INT_PTR CALLBACK form_proc(HWND d, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_INITDIALOG:
        g_init_param = (int)l;
        SetDlgItemTextW(d, IDC_NAME, L"Ada");
        if (l == 2) {
            SetDlgItemInt(d, IDC_COUNT, 7, FALSE);
            PostMessageW(d, WM_COMMAND, IDOK, 0);
        }
        return TRUE;
    case WM_COMMAND:
        if (LOWORD(w) == IDOK) {
            g_ok_commands++;
            if (g_init_param == 2) {
                BOOL ok;
                EndDialog(d, (INT_PTR)GetDlgItemInt(d, IDC_COUNT, &ok, FALSE) * 6);
            }
            return TRUE;
        }
        break;
    }
    return FALSE;
}

static void test_dialog(void) {
    HINSTANCE inst = GetModuleHandleW(NULL);
    HWND d = CreateDialogParamW(inst, MAKEINTRESOURCEW(IDD_FORM), NULL, form_proc, 1);
    check("dialog_created", d != NULL && g_init_param == 1);
    WCHAR buf[64];
    GetWindowTextW(d, buf, 64);
    check("dialog_caption", wseq(buf, L"Form"));
    GetDlgItemTextW(d, IDC_LABEL, buf, 64);
    check("static_text_from_template", wseq(buf, L"Name:"));
    GetDlgItemTextW(d, IDC_NAME, buf, 64);
    check("set_in_initdialog", wseq(buf, L"Ada"));
    GetClassNameW(GetDlgItem(d, IDC_NAME), buf, 64);
    check("edit_class", wseq(buf, L"Edit"));
    check("item_ids", GetDlgCtrlID(GetDlgItem(d, IDC_CHECK)) == IDC_CHECK && GetParent(GetDlgItem(d, IDOK)) == d);
    check_num("default_button", (DWORD)SendMessageW(d, DM_GETDEFID, 0, 0) == MAKELONG(IDOK, DC_HASDEFID),
              (DWORD)SendMessageW(d, DM_GETDEFID, 0, 0));
    SetDlgItemInt(d, IDC_COUNT, 42, FALSE);
    BOOL tr = FALSE;
    check("dlg_item_int", GetDlgItemInt(d, IDC_COUNT, &tr, FALSE) == 42 && tr);
    CheckDlgButton(d, IDC_CHECK, BST_CHECKED);
    check("check_button", IsDlgButtonChecked(d, IDC_CHECK) == BST_CHECKED);

    /* controls sit where the template's dialog units say */
    RECT want = {50, 7, 190, 21}, got;
    MapDialogRect(d, &want);
    GetWindowRect(GetDlgItem(d, IDC_NAME), &got);
    MapWindowPoints(NULL, d, (POINT *)&got, 2);
    check("dialog_units", want.left == got.left && want.top == got.top && want.right == got.right &&
                              want.bottom == got.bottom && want.right > want.left);

    /* WM_INITDIALOG returned TRUE: focus is on the first tab stop */
    check("initial_focus", GetFocus() == GetDlgItem(d, IDC_NAME));
    MSG m;
    zero(&m, sizeof m);
    m.hwnd = GetFocus(); m.message = WM_KEYDOWN; m.wParam = VK_TAB;
    check("tab_handled", IsDialogMessageW(d, &m));
    check("tab_moves_focus", GetFocus() == GetDlgItem(d, IDC_COUNT));
    m.hwnd = GetFocus(); m.wParam = VK_RETURN;
    check("enter_handled", IsDialogMessageW(d, &m) && g_ok_commands == 1);
    DestroyWindow(d);
    check("dialog_destroyed", !IsWindow(d));

    g_init_param = 0;
    INT_PTR r = DialogBoxParamW(inst, MAKEINTRESOURCEW(IDD_FORM), NULL, form_proc, 2);
    check_num("modal_result", r == 42, (unsigned long long)r);

    check("load_string", LoadStringW(inst, 17, buf, 64) == 11 && wseq(buf, L"seventeenth"));
    const WCHAR *ro = NULL;
    int n = LoadStringW(inst, 1, (LPWSTR)&ro, 0);
    check("load_string_readonly", n == 12 && ro && wstarts(ro, L"first string"));
    check("load_string_missing", LoadStringW(inst, 2, buf, 64) == 0);
}

/* ---- text metrics ---- */
static SIZE extent(HDC dc, const WCHAR *s) {
    SIZE sz = {0, 0};
    int n = 0;
    while (s[n]) n++;
    GetTextExtentPoint32W(dc, s, n, &sz);
    return sz;
}

static void test_text(void) {
    HDC dc = CreateCompatibleDC(NULL);
    HFONT arial = CreateFontW(-16, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, 0, 0, L"Arial");
    HFONT old = SelectObject(dc, arial);
    TEXTMETRICW tm;
    check("text_metrics", GetTextMetricsW(dc, &tm));
    check("height_is_ascent_plus_descent", tm.tmHeight == tm.tmAscent + tm.tmDescent);
    check_num("em_height", tm.tmHeight - tm.tmInternalLeading == 16, (unsigned long long)(tm.tmHeight - tm.tmInternalLeading));
    check("proportional", (tm.tmPitchAndFamily & TMPF_FIXED_PITCH) != 0);
    WCHAR face[LF_FACESIZE];
    GetTextFaceW(dc, LF_FACESIZE, face);
    check("text_face", wseq(face, L"Arial"));
    SIZE ab = extent(dc, L"ab"), a = extent(dc, L"a"), b = extent(dc, L"b");
    check("extent_adds_up", ab.cx == a.cx + b.cx && ab.cx > 0);
    check("extent_height", ab.cy == tm.tmHeight);
    check("wide_vs_narrow", extent(dc, L"WWW").cx > extent(dc, L"iii").cx);
    INT w = 0;
    GetCharWidth32W(dc, 'W', 'W', &w);
    check("char_width", w == extent(dc, L"W").cx);
    RECT r = {0, 0, 0, 0};
    int h = DrawTextW(dc, L"Hello", -1, &r, DT_CALCRECT | DT_SINGLELINE);
    check("drawtext_calcrect", h == tm.tmHeight && r.bottom == tm.tmHeight && r.right == extent(dc, L"Hello").cx);
    RECT r2 = {0, 0, 1000, 0};
    int h2 = DrawTextW(dc, L"one\ntwo", -1, &r2, DT_CALCRECT);
    check("drawtext_two_lines", h2 == 2 * tm.tmHeight);

    HFONT bold = CreateFontW(-16, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, 0, 0, L"Arial");
    LONG normal = extent(dc, L"Hello world").cx;
    SelectObject(dc, bold);
    check("bold_wider", extent(dc, L"Hello world").cx > normal);

    HFONT mono = CreateFontW(-13, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, 0, FIXED_PITCH | FF_MODERN,
                             L"Courier New");
    SelectObject(dc, mono);
    GetTextMetricsW(dc, &tm);
    check("fixed_pitch", (tm.tmPitchAndFamily & TMPF_FIXED_PITCH) == 0 && extent(dc, L"i").cx == extent(dc, L"W").cx &&
                             tm.tmAveCharWidth == extent(dc, L"x").cx);
    SelectObject(dc, old);
    DeleteObject(arial);
    DeleteObject(bold);
    DeleteObject(mono);
    DeleteDC(dc);
}

/* ---- pixels ---- */
static HBITMAP make_dib(int w, int h, DWORD **bits) {
    BITMAPINFO bi;
    zero(&bi, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    return CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, (void **)bits, NULL, 0);
}

/* How the LCL paints a windowless control (TWinControl.PaintControls): save the DC, move the
   window origin to the control's position, clip to its size, draw at (0,0), restore. */
static void test_paint_controls(void) {
    HDC dc = CreateCompatibleDC(NULL);
    DWORD *bits = NULL;
    HBITMAP dib = make_dib(40, -40, &bits);
    HGDIOBJ old = SelectObject(dc, dib);
    RECT all = {0, 0, 40, 40}, r8 = {0, 0, 8, 8};
    HBRUSH white = CreateSolidBrush(RGB(255, 255, 255)), red = CreateSolidBrush(RGB(255, 0, 0));
    FillRect(dc, &all, white);
    int saved = SaveDC(dc);
    POINT p = {0, 0};
    GetWindowOrgEx(dc, &p);
    SetWindowOrgEx(dc, p.x - 10, p.y - 20, NULL);
    IntersectClipRect(dc, 0, 0, 5, 5);
    FillRect(dc, &r8, red);
    RestoreDC(dc, saved);
    check_num("paint_control_at_its_place", GetPixel(dc, 12, 22) == RGB(255, 0, 0) && GetPixel(dc, 2, 2) == RGB(255, 255, 255), GetPixel(dc, 12, 22));
    check_num("paint_control_clipped", GetPixel(dc, 16, 22) == RGB(255, 255, 255) && GetPixel(dc, 12, 26) == RGB(255, 255, 255), GetPixel(dc, 16, 22));
    POINT q = {1, 1};
    GetWindowOrgEx(dc, &q);
    check("paint_control_origin_restored", q.x == 0 && q.y == 0);
    FillRect(dc, &r8, red);
    check_num("paint_control_clip_restored", GetPixel(dc, 6, 6) == RGB(255, 0, 0), GetPixel(dc, 6, 6));
    DeleteObject(red);
    DeleteObject(white);
    SelectObject(dc, old);
    DeleteObject(dib);
    DeleteDC(dc);
}

#ifdef _WIN64
/* DrawState: the LCL's TBitBtn draws its caption with DST_PREFIXTEXT, embossed when disabled. */
static int count_pixels(const DWORD *bits, int n, int below) {
    int k = 0;
    for (int i = 0; i < n; i++) {
        int r = (int)((bits[i] >> 16) & 0xFF), g = (int)((bits[i] >> 8) & 0xFF), b = (int)(bits[i] & 0xFF);
        if (r < below && g < below && b < below) k++;
    }
    return k;
}
static void test_draw_state(void) {
    HDC dc = CreateCompatibleDC(NULL);
    DWORD *bits = NULL;
    HBITMAP dib = make_dib(80, -20, &bits);
    HGDIOBJ old = SelectObject(dc, dib);
    RECT all = {0, 0, 80, 20};
    HBRUSH white = CreateSolidBrush(RGB(255, 255, 255));
    FillRect(dc, &all, white);
    SetTextColor(dc, RGB(0, 0, 0));
    SetBkMode(dc, TRANSPARENT);
    check("draw_state_text", DrawStateW(dc, NULL, NULL, (LPARAM)L"&OK", 0, 2, 2, 0, 0, DST_PREFIXTEXT));
    GdiFlush();
    check_num("draw_state_text_drawn", count_pixels(bits, 80 * 20, 0x40) > 5, (unsigned)count_pixels(bits, 80 * 20, 0x40));
    check("draw_state_keeps_text_color", GetTextColor(dc) == RGB(0, 0, 0));
    /* Disabled text is embossed: the 3D highlight one pixel down and right, then the 3D shadow.
       The checks look at the prefix underline, which every platform draws as a solid line. */
    HBRUSH dark = CreateSolidBrush(RGB(64, 64, 64));
    FillRect(dc, &all, dark);
    check("draw_state_disabled", DrawStateA(dc, NULL, NULL, (LPARAM)"&OK", 0, 2, 2, 0, 0, DST_PREFIXTEXT | DSS_DISABLED));
    GdiFlush();
    int lit = 0, shade = 0;
    for (int yy = 0; yy < 20; yy++)
        for (int xx = 0; xx < 80; xx++) {
            COLORREF px = GetPixel(dc, xx, yy);
            if (px == GetSysColor(COLOR_3DHILIGHT)) lit++;
            if (px == GetSysColor(COLOR_3DSHADOW)) shade++;
        }
    check_num("draw_state_disabled_embossed", lit > 2 && shade > 2, (unsigned)(lit * 1000 + shade));
    /* Each pass of disabled text is clipped to its cx by cy image, so nothing lands right of
       x + 1 + cx; here the underline under the last W would. */
    FillRect(dc, &all, dark);
    DrawStateW(dc, NULL, NULL, (LPARAM)L"WWW&W", 0, 2, 2, 10, 16, DST_PREFIXTEXT | DSS_DISABLED);
    GdiFlush();
    int outside = 0;
    for (int yy = 0; yy < 20; yy++)
        for (int xx = 13; xx < 80; xx++)
            if (GetPixel(dc, xx, yy) != RGB(64, 64, 64)) outside++;
    check_num("draw_state_disabled_clipped", outside == 0, (unsigned)outside);
    DeleteObject(dark);
    check("draw_state_restores_text_color", GetTextColor(dc) == RGB(0, 0, 0) && GetBkMode(dc) == TRANSPARENT);
    /* DSS_PREFIXONLY draws the mnemonic underline and no glyphs: one row of dark pixels. */
    FillRect(dc, &all, white);
    check("draw_state_prefix_only", DrawStateW(dc, NULL, NULL, (LPARAM)L"&OK", 0, 2, 2, 0, 0, DST_PREFIXTEXT | DSS_PREFIXONLY));
    GdiFlush();
    int ul_rows = 0, ul_px = 0;
    for (int yy = 0; yy < 20; yy++) {
        int row = count_pixels(bits + yy * 80, 80, 0x40);
        ul_px += row;
        if (row) ul_rows++;
    }
    check_num("draw_state_prefix_only_underline", ul_rows == 1 && ul_px > 1, (unsigned)(ul_rows * 1000 + ul_px));
    FillRect(dc, &all, white);
    DWORD *rb = NULL;
    HBITMAP red = make_dib(4, -4, &rb);
    for (int i = 0; i < 16; i++) rb[i] = 0x00FF0000u;
    check("draw_state_bitmap", DrawStateW(dc, NULL, NULL, (LPARAM)red, 0, 40, 5, 0, 0, DST_BITMAP));
    check_num("draw_state_bitmap_at_its_place", GetPixel(dc, 41, 6) == RGB(255, 0, 0) && GetPixel(dc, 44, 6) == RGB(255, 255, 255),
              GetPixel(dc, 41, 6));
    /* A bitmap selected into another DC can't be selected for the blit: DrawState fails and
       leaves the destination alone. */
    FillRect(dc, &all, white);
    HDC other = CreateCompatibleDC(NULL);
    HGDIOBJ other_old = SelectObject(other, red);
    check("draw_state_bitmap_busy_fails", !DrawStateW(dc, NULL, NULL, (LPARAM)red, 0, 40, 5, 0, 0, DST_BITMAP));
    check_num("draw_state_bitmap_busy_untouched", GetPixel(dc, 41, 6) == RGB(255, 255, 255), GetPixel(dc, 41, 6));
    SelectObject(other, other_old);
    DeleteDC(other);
    DeleteObject(red);
    DeleteObject(white);
    SelectObject(dc, old);
    DeleteObject(dib);
    DeleteDC(dc);
}
#endif

static void test_pixels(void) {
    HDC dc = CreateCompatibleDC(NULL);
    DWORD *bits = NULL;
    HBITMAP dib = make_dib(8, -8, &bits); /* top-down */
    HGDIOBJ old = SelectObject(dc, dib);
    check("dib_zeroed", bits && bits[0] == 0 && bits[63] == 0);
    RECT r = {2, 2, 6, 6};
    HBRUSH red = CreateSolidBrush(RGB(255, 0, 0));
    FillRect(dc, &r, red);
    GdiFlush();
    check_num("fill_inside_bgrx", bits[3 * 8 + 3] == 0x00FF0000u, bits[3 * 8 + 3]);
    check("fill_exclusive_edges", bits[2 * 8 + 2] == 0x00FF0000u && bits[5 * 8 + 5] == 0x00FF0000u &&
                                      bits[6 * 8 + 6] == 0 && bits[1 * 8 + 1] == 0 && bits[2 * 8 + 6] == 0);
    check("get_pixel", GetPixel(dc, 3, 3) == RGB(255, 0, 0) && GetPixel(dc, 0, 0) == RGB(0, 0, 0));
    check("get_pixel_outside", GetPixel(dc, 8, 0) == CLR_INVALID);
    check("set_pixel_outside", SetPixel(dc, 8, 0, RGB(1, 2, 3)) == (COLORREF)-1);
    SetPixel(dc, 0, 7, RGB(0, 0, 255));
    GdiFlush();
    check("set_pixel_bits", bits[7 * 8 + 0] == 0x000000FFu);
    PatBlt(dc, 0, 0, 1, 1, DSTINVERT);
    GdiFlush();
    check("dstinvert", bits[0] == 0x00FFFFFFu);

    /* lines leave out their last pixel; Rectangle includes its top-left edge only */
    RECT all = {0, 0, 8, 8};
    FillRect(dc, &all, (HBRUSH)GetStockObject(WHITE_BRUSH));
    SelectObject(dc, GetStockObject(BLACK_PEN));
    MoveToEx(dc, 0, 0, NULL);
    LineTo(dc, 4, 0);
    GdiFlush();
    check("lineto_excludes_end", bits[0] == 0 && bits[3] == 0 && bits[4] == 0x00FFFFFFu);
    SelectObject(dc, GetStockObject(NULL_BRUSH));
    Rectangle(dc, 1, 2, 6, 7);
    GdiFlush();
    check("rectangle_outline", bits[2 * 8 + 1] == 0 && bits[6 * 8 + 5] == 0 && bits[4 * 8 + 3] == 0x00FFFFFFu &&
                                   bits[7 * 8 + 6] == 0x00FFFFFFu && bits[2 * 8 + 6] == 0x00FFFFFFu);
    SelectObject(dc, old);
    DeleteObject(dib);

    /* a bottom-up DIB stores the last row first */
    DWORD *up = NULL;
    HBITMAP bu = make_dib(4, 4, &up);
    SelectObject(dc, bu);
    SetPixel(dc, 0, 0, RGB(0, 255, 0));
    GdiFlush();
    check("bottom_up_rows", up[12] == 0x0000FF00u && up[0] == 0);
    SelectObject(dc, old);
    DeleteObject(bu);

    /* GetPixel sees what the app wrote into a 24-bit DIB section's bits */
    BITMAPINFO b24;
    zero(&b24, sizeof b24);
    b24.bmiHeader.biSize = sizeof b24.bmiHeader;
    b24.bmiHeader.biWidth = 4;
    b24.bmiHeader.biHeight = -4;
    b24.bmiHeader.biPlanes = 1;
    b24.bmiHeader.biBitCount = 24;
    BYTE *rgb = NULL;
    HBITMAP d24 = CreateDIBSection(NULL, &b24, DIB_RGB_COLORS, (void **)&rgb, NULL, 0);
    SelectObject(dc, d24);
    PatBlt(dc, 0, 0, 4, 4, WHITENESS);
    GdiFlush();
    rgb[0] = 0x30; rgb[1] = 0x20; rgb[2] = 0x10;
    check_num("get_pixel_24bit_dib_bits", GetPixel(dc, 0, 0) == RGB(0x10, 0x20, 0x30), GetPixel(dc, 0, 0));
    SelectObject(dc, old);
    DeleteObject(d24);

    /* GetDIBits keeps the alpha byte of a 32-bit DIB */
    DWORD *ab = NULL;
    HBITMAP alpha = make_dib(1, 1, &ab);
    ab[0] = 0x80102030u;
    BITMAPINFO bq;
    zero(&bq, sizeof bq);
    bq.bmiHeader.biSize = sizeof bq.bmiHeader;
    bq.bmiHeader.biWidth = 1;
    bq.bmiHeader.biHeight = 1;
    bq.bmiHeader.biPlanes = 1;
    bq.bmiHeader.biBitCount = 32;
    DWORD got_alpha = 0;
    HDC sdc = GetDC(NULL);
    check_num("getdibits_keeps_alpha", GetDIBits(sdc, alpha, 0, 1, &got_alpha, &bq, DIB_RGB_COLORS) == 1 &&
                                           got_alpha == 0x80102030u, got_alpha);
    ReleaseDC(NULL, sdc);
    DeleteObject(alpha);

    /* CopyImage keeps a DIB section's format and alpha with LR_CREATEDIBSECTION */
    DWORD *src_bits = NULL;
    HBITMAP src = make_dib(2, 2, &src_bits);
    src_bits[0] = 0x80102030u;
    HBITMAP copy = (HBITMAP)CopyImage(src, IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION);
    BITMAP bmc;
    zero(&bmc, sizeof bmc);
    check("copyimage_dib_section", copy && GetObjectW(copy, sizeof bmc, &bmc) == sizeof bmc && bmc.bmBits &&
                                       bmc.bmBitsPixel == 32 && ((DWORD *)bmc.bmBits)[0] == 0x80102030u);
    check("copyimage_returnorg", CopyImage(src, IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION | LR_COPYRETURNORG) == src);
    HBITMAP mono = (HBITMAP)CopyImage(src, IMAGE_BITMAP, 4, 4, LR_MONOCHROME);
    zero(&bmc, sizeof bmc);
    check("copyimage_monochrome", mono && GetObjectW(mono, sizeof bmc, &bmc) && bmc.bmBitsPixel == 1 && bmc.bmWidth == 4);
    HBITMAP plain = (HBITMAP)CopyImage(src, IMAGE_BITMAP, 0, 0, 0);
    zero(&bmc, sizeof bmc);
    check("copyimage_ddb", plain && GetObjectW(plain, sizeof bmc, &bmc) && bmc.bmBits == NULL);
    DeleteObject(copy); DeleteObject(mono); DeleteObject(plain);
    /* a copy that can't be made leaves the original alone, even with LR_COPYDELETEORG */
    check("copyimage_failure_keeps_original", CopyImage(src, IMAGE_BITMAP, -5, -5, LR_COPYDELETEORG) == NULL && GetObjectType(src) == OBJ_BITMAP);
    /* LR_MONOCHROME converts: the DC's background color (white) becomes white, the rest black */
    DWORD *mp = NULL;
    HBITMAP colored = make_dib(2, 1, &mp);
    mp[0] = 0x00FF0000u; mp[1] = 0x00FFFFFFu;
    HBITMAP mono2 = (HBITMAP)CopyImage(colored, IMAGE_BITMAP, 0, 0, LR_MONOCHROME);
    HDC mdc = CreateCompatibleDC(NULL);
    HGDIOBJ mold = SelectObject(mdc, mono2);
    check_num("copyimage_monochrome_pixels", mono2 && GetPixel(mdc, 0, 0) == RGB(0, 0, 0) && GetPixel(mdc, 1, 0) == RGB(255, 255, 255), GetPixel(mdc, 0, 0));
    SelectObject(mdc, mold);
    DeleteDC(mdc);
    DeleteObject(mono2); DeleteObject(colored);
    HBITMAP gone = (HBITMAP)CopyImage(src, IMAGE_BITMAP, 0, 0, LR_COPYDELETEORG);
    check("copyimage_deleteorg", gone && GetObjectType(src) == 0);
    DeleteObject(gone);

    /* GetDIBits reads a device-dependent bitmap back */
    HDC screen = GetDC(NULL);
    HBITMAP ddb = CreateCompatibleBitmap(screen, 2, 2);
    SelectObject(dc, ddb);
    RECT two = {0, 0, 2, 2};
    HBRUSH c = CreateSolidBrush(RGB(10, 20, 30));
    FillRect(dc, &two, c);
    SelectObject(dc, old);
    BITMAPINFO bi;
    zero(&bi, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    check("getdibits_query", GetDIBits(screen, ddb, 0, 2, NULL, &bi, DIB_RGB_COLORS) &&
                                 bi.bmiHeader.biWidth == 2 && bi.bmiHeader.biHeight == 2);
    DWORD px[4] = {1, 1, 1, 1};
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    bi.bmiHeader.biHeight = 2;
    int lines = GetDIBits(screen, ddb, 0, 2, px, &bi, DIB_RGB_COLORS);
    check_num("getdibits_pixels", lines == 2 && px[0] == 0x000A141Eu && px[3] == 0x000A141Eu, px[0]);
    ReleaseDC(NULL, screen);
    DeleteObject(ddb);
    DeleteObject(c);
    DeleteObject(red);
    DeleteDC(dc);
}

/* DefWindowProc's WM_PAINT erases with the class brush through BeginPaint */
static void test_default_paint(void) {
    WNDCLASSW wc;
    zero(&wc, sizeof wc);
    wc.lpfnWndProc = erase_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"RtErase";
    wc.hbrBackground = CreateSolidBrush(RGB(255, 0, 0));
    RegisterClassW(&wc);
    HWND h = CreateWindowExW(0, L"RtErase", L"erase", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 30, 30, 120, 80, NULL, NULL,
                             GetModuleHandleW(NULL), NULL);
    UpdateWindow(h);
    RECT u;
    check("default_paint_erases", g_erases == 1 && !GetUpdateRect(h, &u, FALSE));
    HDC dc = GetDC(h);
    check_num("class_brush_drawn", GetPixel(dc, 5, 5) == RGB(255, 0, 0), GetPixel(dc, 5, 5));
    ReleaseDC(h, dc);

    /* GetRandomRgn(SYSRGN) gives a window DC's visible region in screen coordinates, as on
       Windows NT: the LCL moves it back by the window's screen position to clip its double
       buffer, so a region left in client coordinates clipped everything away */
    HRGN sys = CreateRectRgn(0, 0, 1, 1);
    HDC sdc = GetDC(h);
    POINT so = {0, 0};
    ClientToScreen(h, &so);
    RECT scr, sbox;
    GetClientRect(h, &scr);
    int sgot = GetRandomRgn(sdc, sys, SYSRGN);
    GetRgnBox(sys, &sbox);
    check_num("random_rgn_in_screen_coordinates", sgot == 1 && sbox.left == so.x && sbox.top == so.y &&
              sbox.right == so.x + scr.right && sbox.bottom == so.y + scr.bottom, (unsigned)sbox.left);
    ReleaseDC(h, sdc);
    DeleteObject(sys);

    /* WM_PRINT draws the window and its children into another DC, as double-buffering apps
       (Notepad++'s tab bar) ask DefWindowProc to */
    wc.lpszClassName = L"RtBlue";
    wc.hbrBackground = CreateSolidBrush(RGB(0, 0, 255));
    RegisterClassW(&wc);
    CreateWindowExW(0, L"RtBlue", L"", WS_CHILD | WS_VISIBLE, 10, 20, 30, 10, h, NULL, GetModuleHandleW(NULL), NULL);
    HDC mem = CreateCompatibleDC(NULL);
    DWORD *pb = NULL;
    HBITMAP pbm = make_dib(80, 40, &pb);
    HGDIOBJ pold = SelectObject(mem, pbm);
    SendMessageW(h, WM_PRINT, (WPARAM)mem, PRF_ERASEBKGND | PRF_CLIENT | PRF_CHILDREN);
    check_num("print_parent", GetPixel(mem, 2, 2) == RGB(255, 0, 0), GetPixel(mem, 2, 2));
    check_num("print_child_at_its_place", GetPixel(mem, 12, 22) == RGB(0, 0, 255) && GetPixel(mem, 41, 22) == RGB(255, 0, 0),
              GetPixel(mem, 12, 22));
    /* a child that paints past its edges is clipped to them */
    wc.lpfnWndProc = overpaint_proc;
    wc.lpszClassName = L"RtOverpaint";
    wc.hbrBackground = NULL;
    RegisterClassW(&wc);
    CreateWindowExW(0, L"RtOverpaint", L"", WS_CHILD | WS_VISIBLE, 50, 5, 10, 10, h, NULL, GetModuleHandleW(NULL), NULL);
    SendMessageW(h, WM_PRINT, (WPARAM)mem, PRF_ERASEBKGND | PRF_CLIENT | PRF_CHILDREN);
    check_num("print_child_clipped", GetPixel(mem, 55, 10) == RGB(0, 255, 0) && GetPixel(mem, 65, 10) == RGB(255, 0, 0) && GetPixel(mem, 12, 22) == RGB(0, 0, 255),
              GetPixel(mem, 65, 10));
    SendMessageW(h, WM_PRINT, (WPARAM)mem, PRF_ERASEBKGND | PRF_CHECKVISIBLE);
    SelectObject(mem, pold);
    DeleteObject(pbm);
    DeleteDC(mem);
    DestroyWindow(h);
}

/* GetUpdateRect(bErase) sends WM_ERASEBKGND; an erase the handler asks for then (outside the
   erased area) still comes with the next paint. */
static int g_erase_reqs;
static LRESULT CALLBACK erase_again_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_ERASEBKGND) {
        RECT away = { 60, 40, 70, 50 };
        if (++g_erase_reqs == 1) InvalidateRect(h, &away, TRUE);
        return 1;
    }
    return DefWindowProcW(h, m, w, l);
}
static void test_erase_requests(void) {
    WNDCLASSW wc;
    zero(&wc, sizeof wc);
    wc.lpfnWndProc = erase_again_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"RtEraseAgain";
    RegisterClassW(&wc);
    HWND h = CreateWindowExW(0, L"RtEraseAgain", L"", WS_POPUP | WS_VISIBLE, 30, 30, 100, 80, NULL, NULL, GetModuleHandleW(NULL), NULL);
    UpdateWindow(h);
    RECT r = { 0, 0, 10, 10 }, u;
    InvalidateRect(h, &r, TRUE);
    g_erase_reqs = 0;
    GetUpdateRect(h, &u, TRUE);
    int first = g_erase_reqs;
    UpdateWindow(h);
    check_num("erase_asked_during_erase_kept", first == 1 && g_erase_reqs == 2, (unsigned long long)g_erase_reqs);
    DestroyWindow(h);
}

/* Toolbar buttons and tree-view item rectangles, which cross the x86 adapters as arrays and as
   a handle in a RECT. */
static void test_common_controls(void) {
    InitCommonControls();
    HINSTANCE hi = GetModuleHandleW(NULL);
    HWND parent = CreateWindowExW(0, L"RtEraseAgain", L"", WS_POPUP, 0, 0, 300, 200, NULL, NULL, hi, NULL);
    HWND tb = CreateWindowExW(0, TOOLBARCLASSNAMEW, L"", WS_CHILD | WS_VISIBLE, 0, 0, 300, 30, parent, (HMENU)1, hi, NULL);
    SendMessageW(tb, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0);
    TBBUTTON b[20];
    zero(b, sizeof b);
    for (int i = 0; i < 20; i++) {
        b[i].iBitmap = I_IMAGENONE; b[i].idCommand = 100 + i; b[i].fsState = TBSTATE_ENABLED;
        b[i].fsStyle = BTNS_BUTTON; b[i].dwData = 0x5000 + i; b[i].iString = -1;
    }
    SendMessageW(tb, TB_ADDBUTTONSW, 20, (LPARAM)b);
    TBBUTTON one = b[0];
    one.idCommand = 99; one.dwData = 0x4999;
    SendMessageW(tb, TB_INSERTBUTTONW, 1, (LPARAM)&one);
    int bad = -1;
    for (int i = 0; i < 21 && bad < 0; i++) {
        TBBUTTON got;
        zero(&got, sizeof got);
        SendMessageW(tb, TB_GETBUTTON, i, (LPARAM)&got);
        int want = i == 1 ? 99 : 100 + (i ? i - 1 : 0);
        if (got.idCommand != want || got.dwData != (DWORD_PTR)(i == 1 ? 0x4999 : 0x5000 + (i ? i - 1 : 0))) bad = i;
    }
    check_num("toolbar_buttons_cross", SendMessageW(tb, TB_BUTTONCOUNT, 0, 0) == 21 && bad < 0, (unsigned long long)bad);

    HWND tv = CreateWindowExW(0, WC_TREEVIEWW, L"", WS_CHILD | WS_VISIBLE, 0, 40, 150, 100, parent, (HMENU)2, hi, NULL);
    TVINSERTSTRUCTW is;
    zero(&is, sizeof is);
    is.hParent = TVI_ROOT; is.hInsertAfter = TVI_LAST; is.item.mask = TVIF_TEXT;
    is.item.pszText = (WCHAR *)L"one";
    SendMessageW(tv, TVM_INSERTITEMW, 0, (LPARAM)&is);
    is.item.pszText = (WCHAR *)L"two";
    HTREEITEM second = (HTREEITEM)SendMessageW(tv, TVM_INSERTITEMW, 0, (LPARAM)&is);
    RECT r = { 0x7777, 0x7777, 0x7777, 0x7777 };
    *(HTREEITEM *)&r = second;
    LRESULT ok = SendMessageW(tv, TVM_GETITEMRECT, FALSE, (LPARAM)&r);
    int ih = (int)SendMessageW(tv, TVM_GETITEMHEIGHT, 0, 0);
    check_num("tree_item_rect", ok && ih > 0 && r.left == 0 && r.top == ih && r.bottom == 2 * ih && r.right > 0 && r.right < 0x7777,
              (unsigned long long)r.bottom);
    DestroyWindow(parent);
}

/* Pump messages for `ms` and report whether the pixel at (x, y) ever stopped being white. */
static int caret_changes_pixel(HWND h, int x, int y, DWORD ms) {
    int changed = 0;
    DWORD start = GetTickCount();
    while (GetTickCount() - start < ms) {
        MSG m;
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
        HDC dc = GetDC(h);
        COLORREF c = GetPixel(dc, x, y);
        if (c != CLR_INVALID && c != RGB(255, 255, 255)) changed = 1; /* a failed read is no blink */
        ReleaseDC(h, dc);
        Sleep(10);
    }
    return changed;
}

/* A caret made from a bitmap is XORed onto the window, so an all-black bitmap is invisible. */
static void test_caret(void) {
    WNDCLASSW wc;
    zero(&wc, sizeof wc);
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"RtCaret";
    wc.hbrBackground = (HBRUSH)GetStockObject(WHITE_BRUSH);
    RegisterClassW(&wc);
    HWND h = CreateWindowExW(0, L"RtCaret", L"caret", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 40, 40, 120, 80, NULL, NULL,
                             GetModuleHandleW(NULL), NULL);
    UpdateWindow(h);
    SetFocus(h);
    static const BYTE zeros[32];
    HBITMAP black = CreateBitmap(8, 12, 1, 1, zeros);
    CreateCaret(h, black, 0, 0);
    SetCaretPos(5, 5);
    ShowCaret(h);
    check("bitmap_caret_invisible", !caret_changes_pixel(h, 5, 9, 1200));
    DestroyCaret();
    CreateCaret(h, NULL, 8, 12);
    SetCaretPos(5, 5);
    ShowCaret(h);
    check("solid_caret_blinks", caret_changes_pixel(h, 7, 9, 1200));
    DestroyCaret();
    DeleteObject(black);
    DestroyWindow(h);
}

/* WSAAsyncSelect: socket events as window messages, with the re-enabling rules */
#define WM_SOCK (WM_APP + 20)
static int g_sock_n;
static SOCKET g_sock_s[64];
static LPARAM g_sock_l[64];
static int g_sock_used[64];
static LRESULT CALLBACK sock_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_SOCK) {
        if (g_sock_n < 64) { g_sock_s[g_sock_n] = (SOCKET)w; g_sock_l[g_sock_n] = l; g_sock_n++; }
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
/* Pump until a WM_SOCK for `s` with `event` arrives; returns its error, or -1 on timeout. */
static int wait_sock(SOCKET s, int event) {
    DWORD start = GetTickCount();
    while (GetTickCount() - start < 3000) {
        MSG m;
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
        for (int i = 0; i < g_sock_n; i++) {
            if (!g_sock_used[i] && g_sock_s[i] == s && WSAGETSELECTEVENT(g_sock_l[i]) == event) {
                g_sock_used[i] = 1;
                return WSAGETSELECTERROR(g_sock_l[i]);
            }
        }
        Sleep(5);
    }
    return -1;
}
static void test_async_select(void) {
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    register_class(L"RtSock", sock_proc);
    HWND h = CreateWindowExW(0, L"RtSock", L"sock", WS_OVERLAPPED, 0, 0, 10, 10, NULL, NULL, GetModuleHandleW(NULL), NULL);
    SOCKET ls = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    zero(&a, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int al = sizeof a;
    bind(ls, (struct sockaddr *)&a, sizeof a);
    listen(ls, 4);
    getsockname(ls, (struct sockaddr *)&a, &al);
    check("async_select_listener", WSAAsyncSelect(ls, h, WM_SOCK, FD_ACCEPT) == 0);
    SOCKET c = socket(AF_INET, SOCK_STREAM, 0);
    check("async_select_client", WSAAsyncSelect(c, h, WM_SOCK, FD_CONNECT | FD_READ | FD_CLOSE) == 0);
    int r = connect(c, (struct sockaddr *)&a, sizeof a);
    check_num("async_connect_would_block", r == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK, WSAGetLastError());
    check("fd_accept", wait_sock(ls, FD_ACCEPT) == 0);
    check("fd_connect", wait_sock(c, FD_CONNECT) == 0);
    SOCKET as = accept(ls, NULL, NULL);
    check("accepted", as != INVALID_SOCKET);
    /* the accepted socket inherits FD_ACCEPT only; ask for reads and closes */
    check("async_select_accepted", WSAAsyncSelect(as, h, WM_SOCK, FD_READ | FD_CLOSE) == 0);
    send(c, "hi", 2, 0);
    check("fd_read", wait_sock(as, FD_READ) == 0);
    send(c, "!", 1, 0);
    Sleep(50);
    check("no_second_fd_read_before_recv", wait_sock(as, FD_READ) == -1);
    char buf[8];
    check("recv_after_fd_read", recv(as, buf, 1, 0) == 1 && buf[0] == 'h');
    check("fd_read_again_after_recv", wait_sock(as, FD_READ) == 0);
    recv(as, buf, sizeof buf, 0);
    closesocket(c);
    check("fd_close", wait_sock(as, FD_CLOSE) == 0);
    check("cancel", WSAAsyncSelect(as, h, 0, 0) == 0);
    closesocket(as);
    closesocket(ls);
    DestroyWindow(h);
    WSACleanup();
}

/* Character stepping, class removal and a known folder: as an x86 build, these go through
   adapters that translate the pointers, the module handle and the PWSTR output slot. */
static LRESULT CALLBACK plain_proc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcW(h, m, w, l); }
/* The desktop window's DC is the screen's, as GetDC(NULL) is: the LCL reads the screen's DPI
   and color depth from GetDC(GetDesktopWindow()), and sizes every image list by that DPI.
   Both DCs belong to the desktop window, even before the program first asks for its handle:
   entry() reads the screen DC's window before any other call. */
static HWND g_screen_dc_window;
static void test_desktop_dc(void) {
    HWND desk = GetDesktopWindow();
    HDC dc = GetDC(desk);
    check_num("desktop_dc", dc != NULL && GetDeviceCaps(dc, LOGPIXELSX) == 96 && GetDeviceCaps(dc, LOGPIXELSY) == 96 &&
              GetDeviceCaps(dc, BITSPIXEL) == 32, (unsigned long long)(ULONG_PTR)dc);
    check_num("desktop_dc_window", desk && WindowFromDC(dc) == desk, (unsigned long long)(ULONG_PTR)WindowFromDC(dc));
    check_num("screen_dc_window", g_screen_dc_window == desk, (unsigned long long)(ULONG_PTR)g_screen_dc_window);
    /* its system region is the whole screen, as GetRandomRgn(SYSRGN) reports on Windows */
    HRGN sys = CreateRectRgn(0, 0, 1, 1);
    RECT box = {0, 0, 0, 0};
    int got = GetRandomRgn(dc, sys, SYSRGN);
    GetRgnBox(sys, &box);
    check_num("desktop_dc_system_region", got == 1 && box.right - box.left == GetSystemMetrics(SM_CXSCREEN) &&
              box.bottom - box.top == GetSystemMetrics(SM_CYSCREEN), (unsigned)(box.right - box.left));
    DeleteObject(sys);
    check("desktop_dc_release", dc && ReleaseDC(desk, dc) == 1);
    /* a display DC from CreateDC was not obtained for a window, so it has none */
    HDC ddc = CreateDCA("DISPLAY", NULL, NULL, NULL);
    check_num("display_dc_window", ddc != NULL && WindowFromDC(ddc) == NULL, (unsigned long long)(ULONG_PTR)WindowFromDC(ddc));
    if (ddc) DeleteDC(ddc);
    HDC wdc = GetWindowDC(desk);
    check("desktop_window_dc", wdc != NULL && GetDeviceCaps(wdc, LOGPIXELSX) == 96);
    if (wdc) ReleaseDC(desk, wdc);
}

static void test_helpers(void) {
    char a[] = "ab";
    WCHAR wz[] = L"xy";
    check("char_next_prev_a", CharNextA(a) == a + 1 && CharNextA(a + 2) == a + 2 && CharPrevA(a, a + 2) == a + 1 && CharPrevA(a, a) == a);
    check("char_next_prev_w", CharNextW(wz) == wz + 1 && CharPrevW(wz, wz + 1) == wz);
    WNDCLASSW wc; zero(&wc, sizeof wc);
    wc.lpfnWndProc = plain_proc; wc.hInstance = GetModuleHandleW(NULL); wc.lpszClassName = L"RtCoreUnreg";
    BOOL reg = RegisterClassW(&wc) != 0;
    check("unregister_class", reg && UnregisterClassW(L"RtCoreUnreg", GetModuleHandleW(NULL)));
    SetLastError(0);
    check_num("unregister_class_twice", !UnregisterClassW(L"RtCoreUnreg", GetModuleHandleW(NULL)) && GetLastError() == ERROR_CLASS_DOES_NOT_EXIST, GetLastError());
    static const GUID profile = { 0x5e6c858f, 0x0e22, 0x4760, { 0x9a, 0xfe, 0xea, 0x33, 0x17, 0xb6, 0x71, 0x73 } };
    static const GUID bogus = { 0x12345678, 0x1234, 0x1234, { 1, 2, 3, 4, 5, 6, 7, 8 } };
    PWSTR kp = NULL;
    HRESULT hr = SHGetKnownFolderPath(&profile, 0, NULL, &kp);
    check_num("known_folder_profile", hr == S_OK && kp && kp[0] == L'C' && kp[1] == L':' && kp[2] == L'\\', (unsigned long long)hr);
    CoTaskMemFree(kp);
    kp = (PWSTR)1;
    hr = SHGetKnownFolderPath(&bogus, 0, NULL, &kp);
    check("known_folder_unknown", hr == E_INVALIDARG && kp == NULL);
}

/* user32 and gdi32 calls console programs make: bat and delta (GetWindowThreadProcessId), Perl
   (CallMsgFilter, PostThreadMessage), ffmpeg (GetCursorInfo, the window station), ImageMagick
   (EnumDisplayDevices, GetGlyphOutline). Run headless, so the window station isn't visible. */
static volatile LONG g_filter_code = -1;
static volatile UINT g_filter_msg;
static LRESULT CALLBACK msg_filter(int code, WPARAM w, LPARAM l) {
    g_filter_code = code;
    g_filter_msg = ((MSG *)l)->message;
    (void)w;
    return 1;
}
/* A filter that edits the message and leaves it to the caller. */
static LRESULT CALLBACK edit_filter(int code, WPARAM w, LPARAM l) { (void)code; (void)w; ((MSG *)l)->wParam = 99; return 0; }
/* Installed second, so it runs first: it edits the message and forwards it to inner_filter,
   naming no hook, as Win32 allows. */
static LRESULT CALLBACK forward_filter(int code, WPARAM w, LPARAM l) { ((MSG *)l)->wParam = 5; return CallNextHookEx(NULL, code, w, l); }
static volatile LONG g_inner_saw;
static LRESULT CALLBACK inner_filter(int code, WPARAM w, LPARAM l) { (void)code; (void)w; g_inner_saw = (LONG)((MSG *)l)->wParam; ((MSG *)l)->lParam = 6; return 1; }
static LRESULT CALLBACK sys_filter(int code, WPARAM w, LPARAM l) { (void)code; (void)w; (void)l; return 1; }
static DWORD WINAPI filter_on_other_thread(void *p) {
    MSG m; zero(&m, sizeof m); m.message = WM_APP + 9;
    *(volatile BOOL *)p = CallMsgFilterA(&m, 3);
    return 0;
}
static int wprefix(const WCHAR *s, const WCHAR *pre) { while (*pre) if (*s++ != *pre++) return 0; return 1; }
static int wcontains(const WCHAR *s, const WCHAR *sub) { for (; *s; s++) if (wprefix(s, sub)) return 1; return 0; }

static void test_console_imports(void) {
    WNDCLASSW wc; zero(&wc, sizeof wc);
    wc.lpfnWndProc = plain_proc; wc.hInstance = GetModuleHandleW(NULL); wc.lpszClassName = L"RtConsoleImports";
    RegisterClassW(&wc);
    HWND h = CreateWindowExW(0, L"RtConsoleImports", L"x", 0, 0, 0, 10, 10, NULL, NULL, GetModuleHandleW(NULL), NULL);
    DWORD pid = 0;
    check("window_thread_process_id", h && GetWindowThreadProcessId(h, &pid) == GetCurrentThreadId() && pid == GetCurrentProcessId());
    DestroyWindow(h);

    MSG m;
    while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) {}
    check("post_thread_message_a", PostThreadMessageA(GetCurrentThreadId(), WM_APP + 7, 3, 4)
          && PeekMessageA(&m, NULL, WM_APP + 7, WM_APP + 7, PM_REMOVE) && m.wParam == 3 && m.lParam == 4);

    zero(&m, sizeof m);
    m.message = WM_APP + 8;
    check("call_msg_filter_no_hook", !CallMsgFilterA(&m, 7));
    HHOOK hk = SetWindowsHookExA(WH_MSGFILTER, msg_filter, NULL, GetCurrentThreadId());
    BOOL handled = CallMsgFilterA(&m, 7);
    check_num("call_msg_filter_hook", hk && handled && g_filter_code == 7 && g_filter_msg == WM_APP + 8, (unsigned long long)g_filter_code);
    if (hk) UnhookWindowsHookEx(hk);
    /* the caller gets the filter's edits */
    hk = SetWindowsHookExA(WH_MSGFILTER, edit_filter, NULL, GetCurrentThreadId());
    m.wParam = 1;
    handled = CallMsgFilterA(&m, 7);
    check_num("call_msg_filter_edit_reaches_caller", hk && !handled && m.wParam == 99, (unsigned long long)m.wParam);
    if (hk) UnhookWindowsHookEx(hk);
    /* a filter forwards to the next one with CallNextHookEx(NULL, ...) */
    HHOOK inner = SetWindowsHookExA(WH_MSGFILTER, inner_filter, NULL, GetCurrentThreadId());
    HHOOK outer = SetWindowsHookExA(WH_MSGFILTER, forward_filter, NULL, GetCurrentThreadId());
    m.wParam = 1; m.lParam = 0; g_inner_saw = 0;
    handled = CallMsgFilterA(&m, 7);
    check_num("call_next_hook_forwards_message", inner && outer && handled && g_inner_saw == 5 && m.wParam == 5 && m.lParam == 6, (unsigned long long)g_inner_saw);
    if (outer) UnhookWindowsHookEx(outer);
    if (inner) UnhookWindowsHookEx(inner);
    /* WH_SYSMSGFILTER is global: another thread's CallMsgFilter runs it */
    hk = SetWindowsHookExA(WH_SYSMSGFILTER, sys_filter, GetModuleHandleW(NULL), 0);
    volatile BOOL other = FALSE;
    HANDLE th = CreateThread(NULL, 0, filter_on_other_thread, (void *)&other, 0, NULL);
    WaitForSingleObject(th, 5000);
    check("sys_msg_filter_is_global", hk && other);
    if (hk) UnhookWindowsHookEx(hk);

    CURSORINFO ci; zero(&ci, sizeof ci);
    SetLastError(0);
    check("cursor_info_needs_size", !GetCursorInfo(&ci) && GetLastError() == ERROR_INVALID_PARAMETER);
    ci.cbSize = sizeof ci;
    POINT pt;
    check("cursor_info", GetCursorInfo(&ci) && GetCursorPos(&pt) && ci.ptScreenPos.x == pt.x && ci.ptScreenPos.y == pt.y);
    /* SetCursor(NULL) hides the cursor; ShowCursor(FALSE) hides it but keeps the selected one */
    HCURSOR arrow = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW), before = SetCursor(NULL);
    check_num("cursor_info_cleared", GetCursorInfo(&ci) && !(ci.flags & CURSOR_SHOWING) && ci.hCursor == NULL, ci.flags);
    SetCursor(arrow);
    ShowCursor(FALSE);
    check_num("cursor_info_hidden_keeps_handle", GetCursorInfo(&ci) && !(ci.flags & CURSOR_SHOWING) && ci.hCursor == arrow, ci.flags);
    ShowCursor(TRUE);
    check_num("cursor_info_showing", GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING) && ci.hCursor == arrow, ci.flags);
    SetCursor(before);

    HWINSTA ws = GetProcessWindowStation();
    WCHAR name[32]; char type[32]; DWORD need = 0;
    check("winsta_name", ws && GetUserObjectInformationW(ws, UOI_NAME, name, sizeof name, &need) && wseq(name, L"WinSta0") && need == 16);
    SetLastError(0);
    check_num("winsta_name_small_buffer", !GetUserObjectInformationW(ws, UOI_NAME, name, 4, &need) && GetLastError() == ERROR_INSUFFICIENT_BUFFER && need == 16, need);
    check("winsta_type", GetUserObjectInformationA(ws, UOI_TYPE, type, sizeof type, &need) && seq(type, "WindowStation") && need == 14);
    USEROBJECTFLAGS uf; zero(&uf, sizeof uf);
    check_num("winsta_headless_not_visible", GetUserObjectInformationW(ws, UOI_FLAGS, &uf, sizeof uf, &need) && need == sizeof uf && !(uf.dwFlags & WSF_VISIBLE), uf.dwFlags);
    SetLastError(0);
    check("winsta_bad_handle", !GetUserObjectInformationW((HANDLE)(ULONG_PTR)0x1234, UOI_NAME, name, sizeof name, &need) && GetLastError() == ERROR_INVALID_HANDLE);

    DISPLAY_DEVICEA da; zero(&da, sizeof da); da.cb = sizeof da;
    check("display_device_adapter", EnumDisplayDevicesA(NULL, 0, &da, 0) && seq(da.DeviceName, "\\\\.\\DISPLAY1")
          && (da.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) && (da.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP));
    check("display_device_one_adapter", !EnumDisplayDevicesA(NULL, 1, &da, 0));
    DISPLAY_DEVICEW dw; zero(&dw, sizeof dw); dw.cb = sizeof dw;
    MONITORINFOEXW mi; zero(&mi, sizeof mi); mi.cbSize = sizeof mi;
    HMONITOR mon = MonitorFromPoint((POINT){0, 0}, MONITOR_DEFAULTTOPRIMARY);
    check("display_device_monitor", EnumDisplayDevicesW(L"\\\\.\\DISPLAY1", 0, &dw, 0) && wseq(dw.DeviceName, L"\\\\.\\DISPLAY1\\Monitor0")
          && GetMonitorInfoW(mon, (MONITORINFO *)&mi) && wseq(mi.szDevice, L"\\\\.\\DISPLAY1"));
    zero(&dw, sizeof dw); dw.cb = sizeof dw;
    check("display_device_interface_name", EnumDisplayDevicesW(L"\\\\.\\DISPLAY1", 0, &dw, EDD_GET_DEVICE_INTERFACE_NAME)
          && wprefix(dw.DeviceID, L"\\\\?\\DISPLAY#") && wcontains(dw.DeviceID, L"{e6f07b5f-ee97-4a90-b076-33f57bf4eaa7}"));
    check("display_device_unknown", !EnumDisplayDevicesW(L"\\\\.\\DISPLAY9", 0, &dw, 0));

    GLYPHMETRICS gm; MAT2 mat; zero(&mat, sizeof mat); mat.eM11.value = 1; mat.eM22.value = 1;
    HDC dc = GetDC(NULL);
    check("glyph_outline_a_fails", GetGlyphOutlineA(dc, 'A', GGO_METRICS, &gm, 0, NULL, &mat) == GDI_ERROR);
    ReleaseDC(NULL, dc);
}

/* GetCharacterPlacementW fills the caller's GCP_RESULTS, and ExtTextOutA with ETO_PDY takes
   one (x, y) advance pair per character. */
static void test_gdi_text_calls(void) {
    HDC dc = CreateCompatibleDC(NULL);
    int dxw[4] = { -1, -1, -1, -1 };
    GCP_RESULTSW rw; zero(&rw, sizeof rw); rw.lStructSize = sizeof rw; rw.lpDx = dxw; rw.nGlyphs = 4;
    DWORD ew = GetCharacterPlacementW(dc, L"abc", 3, 0, &rw, 0);
    check_num("char_placement_w_results", ew && dxw[0] > 0 && dxw[2] > 0 && dxw[3] == -1 && rw.nGlyphs == 3, (unsigned long long)(unsigned)dxw[0]);
    DWORD *px = NULL;
    HBITMAP t = make_dib(120, -20, &px);
    HGDIOBJ old = SelectObject(dc, t);
    RECT tr = { 0, 0, 120, 20 };
    FillRect(dc, &tr, (HBRUSH)GetStockObject(WHITE_BRUSH));
    SetBkMode(dc, TRANSPARENT);
    /* The underline spans the advances the x halves of the pairs give, six times 15 pixels, and
       draws on every host, unlike the glyphs, which the Linux build doesn't render. */
    HFONT ulf = CreateFontW(-12, 0, 0, 0, FW_NORMAL, 0, TRUE, 0, DEFAULT_CHARSET, 0, 0, 0, 0, L"Arial");
    HGDIOBJ oldf = SelectObject(dc, ulf);
    INT pairs[12] = { 15, 0, 15, 0, 15, 0, 15, 0, 15, 0, 15, 0 };
    ExtTextOutA(dc, 0, 0, ETO_PDY, NULL, "ooooox", 6, pairs);
    GdiFlush();
    int right = -1;
    for (int y = 0; y < 20; y++) for (int x = 0; x < 120; x++) if ((px[y * 120 + x] & 0xFFFFFF) != 0xFFFFFF && x > right) right = x;
    check_num("ext_text_out_a_pdy_pairs", right == 89, (unsigned long long)(unsigned)right);
    SelectObject(dc, oldf);
    DeleteObject(ulf);
    SelectObject(dc, old);
    DeleteObject(t);

    /* DrawText's mnemonic underline reaches the bits of a 24-bit DIB section */
    BITMAPINFO b24; zero(&b24, sizeof b24);
    b24.bmiHeader.biSize = sizeof b24.bmiHeader; b24.bmiHeader.biWidth = 40; b24.bmiHeader.biHeight = -30;
    b24.bmiHeader.biPlanes = 1; b24.bmiHeader.biBitCount = 24; b24.bmiHeader.biCompression = BI_RGB;
    BYTE *d24 = NULL;
    HBITMAP h24 = CreateDIBSection(NULL, &b24, DIB_RGB_COLORS, (void **)&d24, NULL, 0);
    old = SelectObject(dc, h24);
    RECT ur = { 0, 0, 40, 30 };
    FillRect(dc, &ur, (HBRUSH)GetStockObject(WHITE_BRUSH));
    TEXTMETRICW tm; GetTextMetricsW(dc, &tm);
    DrawTextW(dc, L"&W", -1, &ur, DT_LEFT | DT_TOP | DT_SINGLELINE);
    GdiFlush();
    int ul = 0, row = tm.tmAscent + 1; /* the underline row, below the glyph */
    for (int x = 0; x < 10 && row < 30; x++) if (d24[row * 120 + 3 * x] != 0xFF) ul++;
    check_num("draw_text_underline_dib24", ul > 0, (unsigned long long)row);
    SelectObject(dc, old);
    DeleteObject(h24);
    DeleteDC(dc);
}

static HWND g_find; static int g_found;
static BOOL CALLBACK enum_top(HWND h, LPARAM l) { (void)l; if (h == g_find) g_found = 1; return TRUE; }
/* SetWindowPos keeps a message-only window out of the z-order, a window created with
   WS_MINIMIZE is iconic, and SetWindowPlacement keeps its normal rectangle when it maximizes. */
static void test_window_state(void) {
    HWND mo = CreateWindowExW(0, L"STATIC", L"mo", 0, 0, 0, 10, 10, HWND_MESSAGE, NULL, NULL, NULL);
    SetWindowPos(mo, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    g_find = mo; g_found = 0;
    EnumWindows(enum_top, 0);
    check("message_only_stays_out_of_zorder", mo && !g_found);
    DestroyWindow(mo);
    HWND mn = CreateWindowExW(0, L"STATIC", L"mn", WS_OVERLAPPEDWINDOW | WS_MINIMIZE, 0, 0, 100, 100, NULL, NULL, NULL, NULL);
    check("created_minimized_is_iconic", mn && IsIconic(mn));
    DestroyWindow(mn);
    HWND pw = CreateWindowExW(0, L"STATIC", L"pw", WS_OVERLAPPEDWINDOW, 10, 10, 100, 100, NULL, NULL, NULL, NULL);
    WINDOWPLACEMENT wp; zero(&wp, sizeof wp); wp.length = sizeof wp; wp.showCmd = SW_SHOWMAXIMIZED;
    wp.rcNormalPosition.left = 50; wp.rcNormalPosition.top = 60; wp.rcNormalPosition.right = 250; wp.rcNormalPosition.bottom = 160;
    SetWindowPlacement(pw, &wp);
    ShowWindow(pw, SW_RESTORE);
    RECT r; GetWindowRect(pw, &r);
    check_num("placement_restore_rect", r.left == 50 && r.top == 60 && r.right == 250 && r.bottom == 160, (unsigned long long)r.left);
    DestroyWindow(pw);
}
#ifdef _WIN64
/* SetParent refuses the window itself and its descendants, and takes the desktop for none. */
static void test_set_parent(void) {
    HWND top = CreateWindowExW(0, L"STATIC", L"t", WS_OVERLAPPED, 0, 0, 100, 100, NULL, NULL, NULL, NULL);
    HWND kid = CreateWindowExW(0, L"STATIC", L"k", WS_CHILD, 0, 0, 10, 10, top, NULL, NULL, NULL);
    HWND other = CreateWindowExW(0, L"STATIC", L"o", WS_OVERLAPPED, 0, 0, 10, 10, NULL, NULL, NULL, NULL);
    check("set_parent_self_refused", SetParent(top, top) == NULL && GetParent(top) == NULL);
    check("set_parent_descendant_refused", SetParent(top, kid) == NULL && GetParent(kid) == top);
    check("set_parent_other", SetParent(kid, other) == top && GetParent(kid) == other);
    HWND old = SetParent(kid, GetDesktopWindow());
    check_num("set_parent_desktop", old == other && !(GetWindowLongW(kid, GWL_STYLE) & WS_CHILD), GetLastError());
    DestroyWindow(kid);
    DestroyWindow(other);
    DestroyWindow(top);
}

/* SetPaletteEntries writes only entries the palette has and never grows it. */
static void test_palette_entries(void) {
    struct { WORD ver, n; PALETTEENTRY e[4]; } lp = { 0x300, 4, { { 1, 2, 3, 0 }, { 4, 5, 6, 0 }, { 7, 8, 9, 0 }, { 10, 11, 12, 0 } } };
    HPALETTE p = CreatePalette((LOGPALETTE *)&lp);
    PALETTEENTRY pe[4]; zero(pe, sizeof pe);
    UINT past = SetPaletteEntries(p, 1000, 1, pe);
    UINT size = GetPaletteEntries(p, 0, 0, NULL);
    check_num("palette_set_past_end", past == 0 && size == 4, size);
    UINT tail = SetPaletteEntries(p, 2, 4, pe);
    size = GetPaletteEntries(p, 0, 0, NULL);
    check_num("palette_set_clipped", tail == 2 && size == 4, tail * 100 + size);
    DeleteObject(p);
}

static WORD g_esc_tmpl[64];
static volatile LONG g_cancels;
static INT_PTR CALLBACK esc_proc(HWND h, UINT m, WPARAM w, LPARAM l) { (void)h; (void)l; if (m == WM_COMMAND && LOWORD(w) == IDCANCEL) g_cancels++; return m == WM_INITDIALOG; }
/* SetWindowRgn on a bad window, GetKeyNameTextA for a scan code with no name, and Escape in a
   dialog whose Cancel button is disabled. */
static void test_user_calls(void) {
    /* SetWindowRgn on a bad window leaves the region with the caller */
    HRGN rg = CreateRectRgn(0, 0, 10, 10);
    RECT box; zero(&box, sizeof box);
    int set = SetWindowRgn((HWND)(ULONG_PTR)0x1234560, rg, FALSE);
    check("set_window_rgn_bad_window_keeps_region", !set && GetRgnBox(rg, &box) == SIMPLEREGION && box.right == 10);
    DeleteObject(rg);
    /* GetKeyNameText for a scan code with no name */
    char kn[64]; for (int i = 0; i < 64; i++) kn[i] = 'x';
    int kl = GetKeyNameTextA(0x7F << 16, kn, 64);
    check_num("key_name_unknown_empty", kl == 0 && kn[0] == 0, (unsigned long long)kl);
    /* Escape doesn't press a disabled Cancel button */
    zero(g_esc_tmpl, sizeof g_esc_tmpl);
    DLGTEMPLATE *t = (DLGTEMPLATE *)g_esc_tmpl;
    t->style = WS_POPUP; t->cdit = 1; t->cx = 100; t->cy = 50;
    WORD *p = (WORD *)(t + 1);
    *p++ = 0; *p++ = 0; *p++ = 0;
    p = (WORD *)(((ULONG_PTR)p + 3) & ~(ULONG_PTR)3);
    DLGITEMTEMPLATE *it = (DLGITEMTEMPLATE *)p;
    it->style = WS_CHILD | WS_VISIBLE | WS_DISABLED | BS_PUSHBUTTON; it->x = 1; it->y = 1; it->cx = 40; it->cy = 12; it->id = IDCANCEL;
    p = (WORD *)(it + 1);
    *p++ = 0xFFFF; *p++ = 0x0080; /* Button */
    *p++ = 0; *p++ = 0;
    g_cancels = 0;
    HWND d = CreateDialogIndirectParamW(GetModuleHandleW(NULL), t, NULL, esc_proc, 0);
    MSG m; zero(&m, sizeof m); m.hwnd = d; m.message = WM_KEYDOWN; m.wParam = VK_ESCAPE; m.lParam = 1;
    BOOL handled = IsDialogMessageW(d, &m);
    check_num("escape_disabled_cancel", d && handled && g_cancels == 0, (unsigned long long)g_cancels);
    DestroyWindow(d);
}
/* GDI calls that x86 guests have no adapter for yet: GetCharacterPlacementA, SetDIBitsToDevice
   with a band (into a 24-bit DIB section, which FillRect also has to reach), a pattern brush
   from a BITMAPCOREHEADER DIB, SetBitmapDimensionEx and DPtoLP with a world transform. */
static void test_gdi_calls(void) {
    HDC dc = CreateCompatibleDC(NULL);
    int dxw[4] = { -1, -1, -1, -1 }, dxa[4] = { -1, -1, -1, -1 };
    GCP_RESULTSW rw; zero(&rw, sizeof rw); rw.lStructSize = sizeof rw; rw.lpDx = dxw; rw.nGlyphs = 4;
    GetCharacterPlacementW(dc, L"abc", 3, 0, &rw, 0);
    char outa[4] = { 0 };
    GCP_RESULTSA ra; zero(&ra, sizeof ra); ra.lStructSize = sizeof ra; ra.lpDx = dxa; ra.lpOutString = outa; ra.nGlyphs = 4;
    DWORD ea = GetCharacterPlacementA(dc, "abc", 3, 0, &ra, 0);
    check_num("char_placement_a_results", ea && dxa[0] == dxw[0] && dxa[2] == dxw[2] && outa[0] == 'a' && outa[2] == 'c' && outa[3] == 0, (unsigned long long)(unsigned)dxa[0]);

    BITMAPINFO b24; zero(&b24, sizeof b24);
    b24.bmiHeader.biSize = sizeof b24.bmiHeader; b24.bmiHeader.biWidth = 4; b24.bmiHeader.biHeight = -4;
    b24.bmiHeader.biPlanes = 1; b24.bmiHeader.biBitCount = 24; b24.bmiHeader.biCompression = BI_RGB;
    BYTE *d24 = NULL;
    HBITMAP h24 = CreateDIBSection(NULL, &b24, DIB_RGB_COLORS, (void **)&d24, NULL, 0);
    HGDIOBJ old = SelectObject(dc, h24);
    RECT all = { 0, 0, 4, 4 };
    HBRUSH red = CreateSolidBrush(RGB(255, 0, 0));
    FillRect(dc, &all, red);
    GdiFlush();
    check_num("fill_rect_dib24", d24[2] == 0xFF && d24[0] == 0 && d24[3 * 12 + 2] == 0xFF, d24[2]);
    BITMAPINFO src; zero(&src, sizeof src);
    src.bmiHeader.biSize = sizeof src.bmiHeader; src.bmiHeader.biWidth = 4; src.bmiHeader.biHeight = 4;
    src.bmiHeader.biPlanes = 1; src.bmiHeader.biBitCount = 32; src.bmiHeader.biCompression = BI_RGB;
    DWORD blue_row[4] = { 0xFF, 0xFF, 0xFF, 0xFF };
    int lines = SetDIBitsToDevice(dc, 0, 0, 4, 4, 0, 0, 1, 1, blue_row, &src, DIB_RGB_COLORS);
    GdiFlush();
    int band_ok = lines == 1; /* bottom-up scan line 1 is the third row from the top */
    for (int y = 0; y < 4; y++) {
        BYTE *p = d24 + y * 12;
        band_ok = band_ok && (y == 2 ? (p[0] == 0xFF && p[2] == 0) : (p[0] == 0 && p[2] == 0xFF));
    }
    check("dibits_to_device_band_only", band_ok);
    SelectObject(dc, old);
    DeleteObject(h24);
    DeleteObject(red);

    struct { BITMAPCOREHEADER h; RGBTRIPLE pal[2]; BYTE bits[8][4]; } core;
    zero(&core, sizeof core);
    core.h.bcSize = sizeof core.h; core.h.bcWidth = 8; core.h.bcHeight = 8; core.h.bcPlanes = 1; core.h.bcBitCount = 1;
    core.pal[0].rgbtRed = 0xFF; core.pal[1].rgbtGreen = 0xFF;
    core.bits[0][0] = 0xFF; /* the bottom row uses entry 1 (green), the others entry 0 (red) */
    HBRUSH pb = CreateDIBPatternBrushPt(&core, DIB_RGB_COLORS);
    DWORD *pp = NULL;
    HBITMAP pbm = make_dib(8, -8, &pp);
    old = SelectObject(dc, pbm);
    RECT r8 = { 0, 0, 8, 8 };
    FillRect(dc, &r8, pb);
    GdiFlush();
    check_num("core_header_pattern_brush", pb && pp[7 * 8] == 0x0000FF00u && pp[0] == 0x00FF0000u, pp[7 * 8]);
    SelectObject(dc, old);
    DeleteObject(pb);

    SIZE prev = { -1, -1 }, got = { 0, 0 };
    SetBitmapDimensionEx(pbm, 200, 100, NULL);
    SetBitmapDimensionEx(pbm, 30, 40, &prev);
    GetBitmapDimensionEx(pbm, &got);
    check("bitmap_dimension_kept", prev.cx == 200 && prev.cy == 100 && got.cx == 30 && got.cy == 40);
    DeleteObject(pbm);

    SetGraphicsMode(dc, GM_ADVANCED);
    XFORM xf = { 2, 0, 0, 2, 10, 20 };
    SetWorldTransform(dc, &xf);
    POINT p = { 1, 2 };
    LPtoDP(dc, &p, 1);
    POINT q = p;
    DPtoLP(dc, &q, 1);
    check_num("dp_to_lp_world_transform", p.x == 12 && p.y == 24 && q.x == 1 && q.y == 2, (unsigned long long)q.x);
    DeleteDC(dc);
}
#endif

/* An ANSI caller reads list and combo text as bytes that fit the length it was told:
   LB_GETTEXTLEN and CB_GETLBTEXTLEN count UTF-8 bytes, and the text never runs past them. */
static void test_list_text_ansi(void) {
    HWND p = CreateWindowExA(0, "STATIC", "p", WS_POPUP, 0, 0, 100, 100, NULL, NULL, GetModuleHandleA(NULL), NULL);
    HWND lb = CreateWindowExA(0, "LISTBOX", "", WS_CHILD, 0, 0, 80, 80, p, (HMENU)1, GetModuleHandleA(NULL), NULL);
    HWND cb = CreateWindowExA(0, "COMBOBOX", "", WS_CHILD | CBS_DROPDOWNLIST, 0, 0, 80, 80, p, (HMENU)2, GetModuleHandleA(NULL), NULL);
    static const char e_acute[] = "\xC3\xA9"; /* U+00E9 in UTF-8, the ANSI code page here */
    SendMessageA(lb, LB_ADDSTRING, 0, (LPARAM)"AB");
    SendMessageA(lb, LB_ADDSTRING, 0, (LPARAM)e_acute);
    SendMessageA(cb, CB_ADDSTRING, 0, (LPARAM)"AB");
    char buf[8];
    for (int i = 0; i < 8; i++) buf[i] = 'X';
    LRESULT n = SendMessageA(lb, LB_GETTEXT, 0, (LPARAM)buf);
    check_num("lb_gettext_ansi_fits", n == 2 && buf[0] == 'A' && buf[1] == 'B' && buf[2] == 0 && buf[3] == 'X', (unsigned long long)n);
    LRESULT len = SendMessageA(lb, LB_GETTEXTLEN, 1, 0);
    for (int i = 0; i < 8; i++) buf[i] = 'X';
    n = SendMessageA(lb, LB_GETTEXT, 1, (LPARAM)buf);
    check_num("lb_gettext_ansi_utf8", len == 2 && n == 2 && (unsigned char)buf[0] == 0xC3 && buf[2] == 0 && buf[3] == 'X', (unsigned long long)len);
    for (int i = 0; i < 8; i++) buf[i] = 'X';
    n = SendMessageA(cb, CB_GETLBTEXT, 0, (LPARAM)buf);
    check_num("cb_getlbtext_ansi_fits", n == 2 && SendMessageA(cb, CB_GETLBTEXTLEN, 0, 0) == 2 && buf[2] == 0 && buf[3] == 'X', (unsigned long long)n);
    DestroyWindow(p);
}

/* MessageBoxIndirect's help callback reads a HELPINFO in the program's own layout. A thread
   timer presses Help, then OK. */
static int g_help_cb;
static void CALLBACK help_cb(LPHELPINFO hi) {
    if (hi && hi->cbSize == sizeof(HELPINFO) && hi->iCtrlId == IDHELP && hi->dwContextId == 4242) g_help_cb++;
}
static void CALLBACK help_tick(HWND h, UINT m, UINT_PTR id, DWORD t) {
    (void)h; (void)m; (void)t;
    HWND d = FindWindowW(NULL, L"rthelp");
    if (!d) return; /* not up yet: the timer fires again */
    KillTimer(NULL, id);
    SendMessageW(d, WM_COMMAND, IDHELP, 0);
    SendMessageW(d, WM_COMMAND, IDOK, 0);
}
static void test_msgbox_help_callback(void) {
    MSGBOXPARAMSW mp; zero(&mp, sizeof mp);
    mp.cbSize = sizeof mp; mp.hInstance = GetModuleHandleW(NULL); mp.lpszText = L"help"; mp.lpszCaption = L"rthelp";
    mp.dwStyle = MB_OK | MB_HELP; mp.dwContextHelpId = 4242; mp.lpfnMsgBoxCallback = help_cb;
    SetTimer(NULL, 0, 20, help_tick);
    int r = MessageBoxIndirectW(&mp);
    check_num("msgbox_help_callback_layout", r == IDOK && g_help_cb == 1, (unsigned long long)g_help_cb);
}

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    HDC screen = GetDC(NULL);
    g_screen_dc_window = WindowFromDC(screen);
    ReleaseDC(NULL, screen);
    test_message_order();
    test_minimize();
    test_message_only();
    test_queue();
    test_default_paint();
    test_erase_requests();
    test_common_controls();
    test_async_select();
    test_caret();
    test_dialog();
    test_text();
    test_pixels();
    test_paint_controls();
#ifdef _WIN64
    /* x86 has no DrawState adapter yet: lData is a string, an icon or a bitmap by uFlags */
    test_draw_state();
#endif
    test_helpers();
    test_msgbox_help_callback();
    test_console_imports();
    test_desktop_dc();
    test_gdi_text_calls();
    test_window_state();
    test_list_text_ansi();
#ifdef _WIN64
    /* x86 has no adapter yet for SetParent, GetPaletteEntries and the calls in test_gdi_calls and test_user_calls */
    test_set_parent();
    test_palette_entries();
    test_gdi_calls();
    test_user_calls();
#endif
    finish("gui_core");
}
