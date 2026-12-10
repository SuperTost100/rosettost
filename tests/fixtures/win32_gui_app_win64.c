#include <stdint.h>
#include <windows.h>

#define ID_BTN_CLICK 101
#define ID_EDIT_BOX  102
#define ID_MENU_EXIT 201
#define WM_WORKER_DONE (WM_APP + 1)

static int g_created = 0;
static int g_param_ok = 0;
static int g_painted = 0;
static int g_clicked = 0;
static int g_destroyed = 0;
static HWND g_edit = NULL;
static uint32_t g_create_magic = 0x55AA1234u;
static int g_worker_done = 0;
static int g_worker_ok = 0;
static int g_close_pending = 0;
static const WCHAR k_worker_title[] = L"Rosettost Native Window (worker)";

static int wide_equal(const WCHAR *a, const WCHAR *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

/* Win32 window calls from a second thread. On macOS their AppKit part has to run on the main
   thread; the UI thread keeps pumping messages meanwhile, as it must on Windows too. */
static DWORD WINAPI worker(LPVOID arg) {
    HWND hwnd = (HWND)arg;
    SetWindowTextW(hwnd, k_worker_title);
    InvalidateRect(hwnd, NULL, TRUE);
    PostMessageW(hwnd, WM_WORKER_DONE, 0, 0);
    return 0;
}

static void write_str(HANDLE h, const char *s) {
    DWORD len = 0;
    while (s[len]) len++;
    DWORD w = 0;
    WriteFile(h, s, len, &w, NULL);
}

static void write_int(HANDLE h, LONG v) {
    char buf[16];
    int i = 15;
    unsigned long u = v < 0 ? 0ul - (unsigned long)v : (unsigned long)v;
    buf[i] = 0;
    do { buf[--i] = (char)('0' + u % 10); u /= 10; } while (u);
    if (v < 0) buf[--i] = '-';
    write_str(h, buf + i);
}

static void write_rect(HANDLE h, const char *label, const RECT *r) {
    write_str(h, label);
    write_int(h, r->left); write_str(h, ",");
    write_int(h, r->top); write_str(h, ",");
    write_int(h, r->right); write_str(h, ",");
    write_int(h, r->bottom);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        CREATESTRUCTW *cs = (CREATESTRUCTW *)lp;
        if (cs && cs->lpCreateParams && *(uint32_t *)cs->lpCreateParams == 0x55AA1234u) {
            g_param_ok = 1;
        }
        g_created = 1;
        CreateWindowExW(0, L"BUTTON", L"Click Me", WS_CHILD | WS_VISIBLE,
                        20, 60, 120, 32, hwnd, (HMENU)(uintptr_t)ID_BTN_CLICK, NULL, NULL);
        g_edit = CreateWindowExW(0, L"EDIT", L"Initial", WS_CHILD | WS_VISIBLE,
                                 20, 100, 200, 28, hwnd, (HMENU)(uintptr_t)ID_EDIT_BOX, NULL, NULL);
        CreateWindowExW(0, L"STATIC", L"Native AppKit Label", WS_CHILD | WS_VISIBLE,
                        20, 20, 260, 24, hwnd, (HMENU)(uintptr_t)103, NULL, NULL);
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        HBRUSH bg = CreateSolidBrush(RGB(245, 248, 252));
        FillRect(hdc, &rc, bg);
        DeleteObject(bg);
        SetTextColor(hdc, RGB(20, 30, 50));
        TextOutW(hdc, 20, 145, L"Rosettost Native AppKit + CoreGraphics", 38);
        Rectangle(hdc, 16, 140, 340, 175);
        EndPaint(hwnd, &ps);
        g_painted = 1;
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wp) == ID_BTN_CLICK) {
            g_clicked++;
            SetWindowTextW(g_edit, L"Clicked!");
            InvalidateRect(hwnd, NULL, TRUE);
        } else if (LOWORD(wp) == ID_MENU_EXIT) {
            DestroyWindow(hwnd);
        }
        return 0;
    case WM_WORKER_DONE: {
        WCHAR title[64];
        GetWindowTextW(hwnd, title, 64);
        g_worker_ok = wide_equal(title, k_worker_title);
        g_worker_done = 1;
        if (g_close_pending) DestroyWindow(hwnd);
        return 0;
    }
    case WM_CLOSE:
        /* Close only once the worker has reported, so its calls are always checked. */
        if (!g_worker_done) {
            g_close_pending = 1;
            return 0;
        }
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        g_destroyed = 1;
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

static UINT wlen(const wchar_t *s) { UINT n = 0; while (s[n]) n++; return n; }
/* The LCL's win32 menu calls (lcl/interfaces/win32/win32wsmenus.pp). AttachMenu inserts an
   item as MFT_OWNERDRAW with its caption, plus MFT_SEPARATOR and MFS_DISABLED for a line. */
static void lcl_attach(HMENU m, UINT id, const wchar_t *caption, BOOL line) {
    MENUITEMINFOW mi = {0};
    mi.cbSize = sizeof mi;
    mi.fMask = MIIM_ID | MIIM_DATA | MIIM_STATE | MIIM_FTYPE | MIIM_STRING;
    mi.wID = id;
    mi.fType = MFT_OWNERDRAW | (line ? MFT_SEPARATOR : 0);
    mi.fState = line ? MFS_DISABLED : MFS_ENABLED;
    mi.dwTypeData = (wchar_t *)caption;
    mi.cch = wlen(caption);
    InsertMenuItemW(m, (UINT)GetMenuItemCount(m), TRUE, &mi);
}
/* UpdateCaption, which SetCaption, SetCheck and SetShortCut call, including its use of
   MIIM_STRING (0x40) as a type bit. */
static void lcl_update_caption(HMENU m, UINT id, const wchar_t *caption, BOOL enabled) {
    MENUITEMINFOW mi = {0};
    mi.cbSize = sizeof mi;
    mi.fMask = MIIM_FTYPE | MIIM_STATE;
    GetMenuItemInfoW(m, id, FALSE, &mi);
    if (!(caption[0] == '-' && caption[1] == 0)) {
        mi.fType = (mi.fType | MIIM_STRING) & ~(MFT_SEPARATOR | MFT_OWNERDRAW);
        mi.fState = enabled ? MFS_ENABLED : MFS_GRAYED;
        mi.dwTypeData = (wchar_t *)caption;
        mi.cch = wlen(caption);
        mi.fMask |= MIIM_STRING;
    } else {
        mi.fType = (mi.fType & ~MIIM_STRING) | MFT_SEPARATOR;
        mi.fType &= ~MFT_OWNERDRAW;
        mi.fState = MFS_DISABLED;
    }
    SetMenuItemInfoW(m, id, FALSE, &mi);
    mi.fMask = MIIM_BITMAP;
    mi.dwTypeData = NULL;
    SetMenuItemInfoW(m, id, FALSE, &mi);
    mi.fMask = MIIM_FTYPE;
    mi.fType = (mi.fType | MFT_OWNERDRAW) & ~(MIIM_STRING | MFT_SEPARATOR);
    SetMenuItemInfoW(m, id, FALSE, &mi);
}

void entry(void) {
    HINSTANCE hinst = GetModuleHandleW(NULL);

    WNDCLASSEXW wc;
    for (size_t i = 0; i < sizeof(wc); i++) ((unsigned char*)&wc)[i] = 0;
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hinst;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hbrBackground = (HBRUSH)GetStockObject(WHITE_BRUSH);
    wc.lpszClassName = L"RosettostGuiDemo";
    if (!RegisterClassExW(&wc)) ExitProcess(1);

    HWND hwnd = CreateWindowExW(
        0, L"RosettostGuiDemo", L"Rosettost Native Window",
        WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        120, 120, 420, 240, NULL, NULL, hinst, &g_create_magic
    );
    if (!hwnd) ExitProcess(2);

    HMENU bar = CreateMenu();
    HMENU file_menu = CreatePopupMenu();
    AppendMenuW(file_menu, MF_STRING, ID_MENU_EXIT, L"Quit");
    /* Owner-drawn items as the LCL inserts every popup item (AttachMenu): AppKit can't run the
       app's WM_DRAWITEM, so it shows the caption. The shortcut after the tab is the app's
       label, not a key equivalent. */
    lcl_attach(file_menu, 202, L"Owner &Drawn\tAlt+X", FALSE);
    /* a menu line, then a check or shortcut update (UpdateCaption), which leaves it plain
       MFT_OWNERDRAW: still a separator */
    lcl_attach(file_menu, 203, L"-", TRUE);
    lcl_update_caption(file_menu, 203, L"-", FALSE);
    /* an item whose caption changes to "-" becomes a separator, and a line whose caption
       changes to text becomes a command */
    lcl_attach(file_menu, 204, L"Copy", FALSE);
    lcl_update_caption(file_menu, 204, L"-", TRUE);
    lcl_attach(file_menu, 205, L"-", TRUE);
    lcl_update_caption(file_menu, 205, L"Paste", TRUE);
    /* an enabled owner-drawn command captioned "-", never a separator, stays a command */
    lcl_attach(file_menu, 206, L"-", FALSE);
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)file_menu, L"File");
    SetMenu(hwnd, bar);

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    int vis_ok = IsWindowVisible(hwnd) && !IsIconic(hwnd) && !IsWindowVisible(NULL) && !IsIconic(NULL);

    /* MsgWaitForMultipleObjects returns for a signaled object, or with WAIT_OBJECT_0 + count
       for queued input the wake mask selects. No key input is queued, so QS_KEY times out. */
    HANDLE ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    int wait_ok = MsgWaitForMultipleObjects(1, &ev, FALSE, 0, QS_KEY) == WAIT_TIMEOUT;
    SetEvent(ev);
    wait_ok = wait_ok && MsgWaitForMultipleObjects(1, &ev, FALSE, 1000, QS_KEY) == WAIT_OBJECT_0;
    ResetEvent(ev);
    PostMessageW(hwnd, WM_APP + 7, 0, 0);
    wait_ok = wait_ok && MsgWaitForMultipleObjects(1, &ev, FALSE, 1000, QS_POSTMESSAGE) == WAIT_OBJECT_0 + 1;
    wait_ok = wait_ok && MsgWaitForMultipleObjectsEx(0, NULL, 0, QS_POSTMESSAGE, 0) == WAIT_OBJECT_0;

    /* A signaled handle wins over queued input (WM_APP + 7 is still queued). */
    SetEvent(ev);
    int order_ok = MsgWaitForMultipleObjects(1, &ev, FALSE, 0, QS_POSTMESSAGE) == WAIT_OBJECT_0;
    ResetEvent(ev);

    /* A key message the guest posts is posted input, not keyboard input. */
    PostMessageW(hwnd, WM_KEYDOWN, 'A', 0);
    int class_ok = MsgWaitForMultipleObjects(0, NULL, FALSE, 0, QS_KEY) == WAIT_TIMEOUT
        && MsgWaitForMultipleObjects(0, NULL, FALSE, 0, QS_POSTMESSAGE) == WAIT_OBJECT_0;
    MSG drop;
    while (PeekMessageW(&drop, hwnd, WM_KEYDOWN, WM_KEYDOWN, PM_REMOVE)) {}

    /* Wait-all takes nothing until every handle is signaled and input has arrived. */
    HANDLE auto_ev = CreateEventW(NULL, FALSE, TRUE, NULL);
    HANDLE sem = CreateSemaphoreW(NULL, 1, 1, NULL);
    HANDLE pair[2] = { auto_ev, sem };
    int all_ok = MsgWaitForMultipleObjects(2, pair, TRUE, 0, QS_KEY) == WAIT_TIMEOUT
        && WaitForSingleObject(auto_ev, 0) == WAIT_OBJECT_0
        && WaitForSingleObject(sem, 0) == WAIT_OBJECT_0;
    SetEvent(auto_ev);
    ReleaseSemaphore(sem, 1, NULL);
    /* new input: the PeekMessage above read the queue, so WM_APP + 7 no longer counts */
    PostMessageW(hwnd, WM_APP + 7, 0, 0);
    all_ok = all_ok && MsgWaitForMultipleObjects(2, pair, TRUE, 0, QS_POSTMESSAGE) == WAIT_OBJECT_0
        && WaitForSingleObject(auto_ev, 0) == WAIT_TIMEOUT
        && WaitForSingleObject(sem, 0) == WAIT_TIMEOUT;
    CloseHandle(auto_ev);
    CloseHandle(sem);

    /* A timer that comes due during the wait wakes it, even in the wait's last moments. */
    SetTimer(hwnd, 77, 10, NULL);
    int timer_ok = MsgWaitForMultipleObjects(1, &ev, FALSE, 15, QS_TIMER) == WAIT_OBJECT_0 + 1;
    KillTimer(hwnd, 77);
    while (PeekMessageW(&drop, hwnd, WM_TIMER, WM_TIMER, PM_REMOVE)) {}
    CloseHandle(ev);
    wait_ok = wait_ok && order_ok && class_ok && all_ok && timer_ok;
    if (!order_ok) write_str(GetStdHandle(STD_OUTPUT_HANDLE), "win32_gui_msgwait_order=fail\n");
    if (!class_ok) write_str(GetStdHandle(STD_OUTPUT_HANDLE), "win32_gui_msgwait_class=fail\n");
    if (!all_ok) write_str(GetStdHandle(STD_OUTPUT_HANDLE), "win32_gui_msgwait_all=fail\n");
    if (!timer_ok) write_str(GetStdHandle(STD_OUTPUT_HANDLE), "win32_gui_msgwait_timer=fail\n");

    /* ShowWindow(SW_MINIMIZE) makes the window iconic; it stays visible, and SW_RESTORE undoes it. */
    ShowWindow(hwnd, SW_MINIMIZE);
    int iconic_ok = IsIconic(hwnd) && IsWindowVisible(hwnd);
    ShowWindow(hwnd, SW_RESTORE);
    iconic_ok = iconic_ok && !IsIconic(hwnd);
    if (!iconic_ok) write_str(GetStdHandle(STD_OUTPUT_HANDLE), "win32_gui_iconic=fail\n");
    vis_ok = vis_ok && iconic_ok;

    /* CreateWindow's size is the outer window size: GetWindowRect reports it back, the client
       area is smaller by the title bar, and MoveWindow with the same numbers keeps the size. */
    RECT wr, cr;
    GetWindowRect(hwnd, &wr);
    GetClientRect(hwnd, &cr);
    int rect_ok = wr.left == 120 && wr.top == 120 && wr.right == 540 && wr.bottom == 360
        && cr.right > 0 && cr.right <= 420 && cr.bottom > 0 && cr.bottom < 240;
    RECT wr_start = wr;
    MoveWindow(hwnd, 120, 120, 420, 240, TRUE);
    GetWindowRect(hwnd, &wr);
    rect_ok = rect_ok && wr.left == 120 && wr.top == 120 && wr.right == 540 && wr.bottom == 360;

    /* Simulate a button click and verify child edit control text update. */
    SendMessageW(hwnd, WM_COMMAND, ID_BTN_CLICK, 0);

    HWND edit_found = GetDlgItem(hwnd, ID_EDIT_BOX);
    WCHAR text_buf[64];
    int got = GetWindowTextW(edit_found, text_buf, 64);
    int text_ok = (got == 8 && text_buf[0] == L'C' && text_buf[7] == L'!');

    HANDLE th = CreateThread(NULL, 0, worker, hwnd, 0, NULL);
    if (!th) ExitProcess(4);
    CloseHandle(th);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!rect_ok) {
        /* The values, so an intermittent failure on a real Mac can be diagnosed. */
        write_str(out, "win32_gui_rect=fail");
        write_rect(out, " start=", &wr_start);
        write_rect(out, " client=", &cr);
        write_rect(out, " moved=", &wr);
        write_str(out, "\n");
    }
    if (!vis_ok) write_str(out, "win32_gui_visible=fail\n");
    if (!wait_ok) write_str(out, "win32_gui_msgwait=fail\n");
    if (vis_ok && wait_ok && rect_ok && g_created && g_param_ok && g_painted && g_clicked == 1 && g_destroyed && text_ok && g_worker_ok) {
        write_str(out, "win32_gui=ok\n");
        ExitProcess(0);
    }
    write_str(out, "win32_gui=fail\n");
    ExitProcess(3);
}
