/* Message queue semantics between threads: SendMessageCallback completions run on the sending
   thread, ReplyMessage releases the sender early, UpdateWindow paints on the window's own
   thread, WM_QUIT passes any message filter, GetQueueStatus word order, windowless timer IDs,
   a dialog whose control can't be created, and the instance a window was created with.
   Runs headless (ROSETTOST_HEADLESS_GUI=1). */
#include "glue_common.h"

#define WM_CB (WM_APP + 1)
#define WM_REPLY (WM_APP + 2)
#define WM_STOP (WM_APP + 3)
#define WM_HOLD (WM_APP + 4)
#define WM_ASK_MAIN (WM_APP + 5)
#define WM_PING (WM_APP + 6)

static HWND g_worker_wnd;
static DWORD g_worker_tid, g_main_tid;
static HANDLE g_ready, g_go_on, g_hold;
static volatile LONG g_paint_tid;
static HWND g_main_wnd;
static volatile LONG g_pings, g_back_ok;

static LRESULT CALLBACK worker_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CB: return 42;
    case WM_REPLY:
        ReplyMessage(77);
        /* the sender gets 77 now, and only then sets the event this waits for */
        WaitForSingleObject(g_go_on, 3000);
        return 5;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        g_paint_tid = (LONG)GetCurrentThreadId();
        BeginPaint(h, &ps);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_HOLD: WaitForSingleObject(g_hold, 3000); return 0; /* busy, so it can't paint by itself */
    case WM_ASK_MAIN: {
        /* a send back to the main thread while that thread waits for this one */
        DWORD_PTR r = 0;
        g_back_ok = (LONG)SendMessageTimeoutW(g_main_wnd, WM_PING, 0, 0, SMTO_NORMAL, 300, &r);
        return 1;
    }
    case WM_STOP: DestroyWindow(h); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static DWORD WINAPI worker(void *p) {
    (void)p;
    g_worker_wnd = CreateWindowExW(0, L"RtQueueWorker", L"worker", WS_OVERLAPPEDWINDOW, 0, 0, 100, 100, NULL, NULL,
                                   GetModuleHandleW(NULL), NULL);
    ShowWindow(g_worker_wnd, SW_SHOWNOACTIVATE);
    g_worker_tid = GetCurrentThreadId();
    SetEvent(g_ready);
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) DispatchMessageW(&m);
    return 0;
}

static DWORD WINAPI release_hold(void *p) { (void)p; Sleep(200); SetEvent(g_hold); return 0; }

static LRESULT CALLBACK main_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_PING) { g_pings++; return 7; }
    return DefWindowProcW(h, m, w, l);
}

static volatile LONG g_cb_tid, g_cb_result, g_cb_data;
static void CALLBACK on_reply(HWND h, UINT m, ULONG_PTR data, LRESULT r) {
    (void)h; (void)m;
    g_cb_tid = (LONG)GetCurrentThreadId();
    g_cb_result = (LONG)r;
    g_cb_data = (LONG)data;
}

static void cross_thread(void) {
    WNDCLASSW wc; zero(&wc, sizeof wc);
    wc.lpfnWndProc = worker_proc; wc.hInstance = GetModuleHandleW(NULL); wc.lpszClassName = L"RtQueueWorker";
    RegisterClassW(&wc);
    g_ready = CreateEventW(NULL, TRUE, FALSE, NULL);
    g_go_on = CreateEventW(NULL, TRUE, FALSE, NULL);
    HANDLE th = CreateThread(NULL, 0, worker, NULL, 0, NULL);
    WaitForSingleObject(g_ready, 5000);

    /* SendMessageCallback: the completion runs here, when this thread reads its queue */
    check("callback_send", SendMessageCallbackW(g_worker_wnd, WM_CB, 0, 0, on_reply, 9));
    MSG m;
    for (int i = 0; i < 200 && !g_cb_tid; i++) { PeekMessageW(&m, NULL, 0, 0, PM_REMOVE); Sleep(5); }
    check_num("callback_on_sender", g_cb_tid == (LONG)g_main_tid && g_cb_result == 42 && g_cb_data == 9, (unsigned long long)g_cb_tid);

    /* ReplyMessage: the sender continues with the reply while the receiver still runs */
    DWORD_PTR r = 0;
    LRESULT ok = SendMessageTimeoutW(g_worker_wnd, WM_REPLY, 0, 0, SMTO_NORMAL, 2000, &r);
    SetEvent(g_go_on);
    check_num("reply_message", ok && r == 77, (unsigned long long)r);

    /* UpdateWindow from this thread paints on the worker: it waits until the worker, busy when
       the window is invalidated, can take the paint */
    g_hold = CreateEventW(NULL, TRUE, FALSE, NULL);
    PostMessageW(g_worker_wnd, WM_HOLD, 0, 0);
    Sleep(50);
    InvalidateRect(g_worker_wnd, NULL, TRUE);
    g_paint_tid = 0;
    HANDLE releaser = CreateThread(NULL, 0, release_hold, NULL, 0, NULL);
    UpdateWindow(g_worker_wnd);
    /* the paint is done when UpdateWindow returns */
    LONG painted_by = g_paint_tid;
    WaitForSingleObject(releaser, 5000);
    check_num("update_on_owner", painted_by == (LONG)g_worker_tid, (unsigned long long)painted_by);

    /* ShowWindowAsync returns while the worker is busy, and the worker hides its window when
       it reads its queue again */
    ResetEvent(g_hold);
    PostMessageW(g_worker_wnd, WM_HOLD, 0, 0);
    Sleep(50);
    DWORD t0 = GetTickCount();
    BOOL async_ok = ShowWindowAsync(g_worker_wnd, SW_HIDE);
    DWORD took = GetTickCount() - t0;
    BOOL still_shown = IsWindowVisible(g_worker_wnd);
    SetEvent(g_hold);
    for (int i = 0; i < 200 && IsWindowVisible(g_worker_wnd); i++) Sleep(5);
    check_num("show_async_does_not_wait", async_ok && still_shown && took < 1000, took);
    check("show_async_runs_on_owner", !IsWindowVisible(g_worker_wnd));

    /* SMTO_BLOCK: while this thread waits, the worker's send to it isn't delivered (and times
       out); with SMTO_NORMAL it is */
    WNDCLASSW mc; zero(&mc, sizeof mc);
    mc.lpfnWndProc = main_proc; mc.hInstance = GetModuleHandleW(NULL); mc.lpszClassName = L"RtQueueMain";
    RegisterClassW(&mc);
    g_main_wnd = CreateWindowExW(0, L"RtQueueMain", L"main", WS_OVERLAPPEDWINDOW, 0, 0, 50, 50, NULL, NULL, GetModuleHandleW(NULL), NULL);
    g_pings = 0; g_back_ok = -1;
    DWORD_PTR br = 0;
    LRESULT bok = SendMessageTimeoutW(g_worker_wnd, WM_ASK_MAIN, 0, 0, SMTO_BLOCK, 3000, &br);
    check_num("smto_block_no_reentry", bok && br == 1 && g_pings == 0 && g_back_ok == 0, (unsigned long long)g_pings);
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {} /* takes the send that timed out */
    g_pings = 0; g_back_ok = -1;
    LRESULT nok = SendMessageTimeoutW(g_worker_wnd, WM_ASK_MAIN, 0, 0, SMTO_NORMAL, 3000, &br);
    check_num("smto_normal_reentry", nok && g_pings == 1 && g_back_ok == 1, (unsigned long long)g_pings);
    DestroyWindow(g_main_wnd);

    /* a window remembers the instance it was created with */
    check("window_hinstance", (HINSTANCE)GetWindowLongPtrW(g_worker_wnd, GWLP_HINSTANCE) == GetModuleHandleW(NULL));

    PostMessageW(g_worker_wnd, WM_STOP, 0, 0);
    WaitForSingleObject(th, 5000);
}

static void queue_status(void) {
    MSG m;
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {}
    GetQueueStatus(QS_ALLINPUT); /* clears the "new" bits */
    PostThreadMessageW(g_main_tid, WM_APP + 9, 0, 0);
    DWORD a = GetQueueStatus(QS_POSTMESSAGE), b = GetQueueStatus(QS_POSTMESSAGE);
    /* high word: what is in the queue; low word: what arrived since the last call */
    check_num("queue_status_first", HIWORD(a) == QS_POSTMESSAGE && LOWORD(a) == QS_POSTMESSAGE, a);
    check_num("queue_status_again", HIWORD(b) == QS_POSTMESSAGE && LOWORD(b) == 0, b);
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {}
}

static void timers(void) {
    UINT_PTR a = SetTimer(NULL, 0, 1000, NULL), b = SetTimer(NULL, 0, 1000, NULL);
    check_num("timer_ids_differ", a && b && a != b, (unsigned long long)b);
    check("kill_one_timer", KillTimer(NULL, a) && KillTimer(NULL, b));
}

static void quit_filter(void) {
    MSG m;
    PostQuitMessage(3);
    BOOL got = PeekMessageW(&m, NULL, WM_KEYFIRST, WM_KEYLAST, PM_REMOVE);
    check("quit_passes_filter", got && m.message == WM_QUIT && m.wParam == 3);
}

/* A DLGTEMPLATE with one control of a class that doesn't exist. */
static WORD g_tmpl[64];
static INT_PTR CALLBACK dlg_proc(HWND h, UINT m, WPARAM w, LPARAM l) { (void)h; (void)m; (void)w; (void)l; return FALSE; }
static const DLGTEMPLATE *bad_dialog(DWORD extra_style) {
    zero(g_tmpl, sizeof g_tmpl);
    DLGTEMPLATE *t = (DLGTEMPLATE *)g_tmpl;
    t->style = WS_POPUP | extra_style;
    t->cdit = 1;
    t->cx = 100; t->cy = 50;
    WORD *p = (WORD *)(t + 1);
    *p++ = 0; *p++ = 0; *p++ = 0; /* menu, class, title */
    p = (WORD *)(((ULONG_PTR)p + 3) & ~(ULONG_PTR)3);
    DLGITEMTEMPLATE *it = (DLGITEMTEMPLATE *)p;
    it->style = WS_CHILD | WS_VISIBLE; it->x = 1; it->y = 1; it->cx = 20; it->cy = 10; it->id = 5;
    p = (WORD *)(it + 1);
    const WCHAR *cls = L"NoSuchClassHere";
    while (*cls) *p++ = *cls++;
    *p++ = 0;
    *p++ = 0; /* title */
    *p++ = 0; /* creation data */
    return t;
}

/* A WH_CBT hook that keeps one window from being destroyed. */
static HWND g_keep;
static int g_veto_calls;
static LRESULT CALLBACK keep_hook(int code, WPARAM w, LPARAM l) {
    if (code == HCBT_DESTROYWND && (HWND)w == g_keep) { g_veto_calls++; return g_veto_calls < 5; }
    return CallNextHookEx(NULL, code, w, l);
}
static void destroy_veto(void) {
    HWND owner = CreateWindowExW(0, L"RtQueueMain", L"owner", WS_OVERLAPPEDWINDOW, 0, 0, 50, 50, NULL, NULL, GetModuleHandleW(NULL), NULL);
    g_keep = CreateWindowExW(0, L"RtQueueMain", L"owned", WS_POPUP, 0, 0, 20, 20, owner, NULL, GetModuleHandleW(NULL), NULL);
    HHOOK hk = SetWindowsHookExW(WH_CBT, keep_hook, NULL, GetCurrentThreadId());
    g_veto_calls = 0;
    BOOL gone = DestroyWindow(owner);
    /* the kept popup keeps its owner: the hook is asked once, and the owner can go later */
    check_num("owned_veto_keeps_owner", !gone && g_veto_calls == 1 && IsWindow(owner) && IsWindow(g_keep), (unsigned long long)g_veto_calls);
    UnhookWindowsHookEx(hk);
    check("owner_destroyed_after_veto", DestroyWindow(owner) && !IsWindow(owner) && !IsWindow(g_keep));
}

/* Class names keep all their characters, up to the 256 WNDCLASS allows. */
static void long_class_names(void) {
    WCHAR name[300];
    for (int i = 0; i < 299; i++) name[i] = (WCHAR)('a' + i % 26);
    name[256] = 0;
    WNDCLASSW wc; zero(&wc, sizeof wc);
    wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(NULL); wc.lpszClassName = name;
    ATOM a = RegisterClassW(&wc);
    HWND h = a ? CreateWindowExW(0, name, L"", WS_POPUP, 0, 0, 10, 10, NULL, NULL, GetModuleHandleW(NULL), NULL) : NULL;
    WCHAR got[300]; got[0] = 0;
    int n = h ? GetClassNameW(h, got, 300) : 0;
    check_num("class_name_256_chars", h && n == 256 && wseq(got, name), (unsigned long long)n);
    if (h) DestroyWindow(h);
    /* a name sharing the first 255 characters is another class */
    name[255] = L'#';
    check("class_name_compares_all", CreateWindowExW(0, name, L"", WS_POPUP, 0, 0, 10, 10, NULL, NULL, GetModuleHandleW(NULL), NULL) == NULL);
    name[255] = L'v'; name[256] = L'x'; name[257] = 0;
    wc.lpszClassName = name;
    check("class_name_too_long", RegisterClassW(&wc) == 0);
}

static void dialogs(void) {
    SetLastError(0);
    HWND d = CreateDialogIndirectParamW(GetModuleHandleW(NULL), bad_dialog(0), NULL, dlg_proc, 0);
    check("dialog_missing_control_fails", d == NULL);
    HWND d2 = CreateDialogIndirectParamW(GetModuleHandleW(NULL), bad_dialog(DS_NOFAILCREATE), NULL, dlg_proc, 0);
    check("dialog_nofailcreate", d2 != NULL);
    if (d2) DestroyWindow(d2);
}

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    g_main_tid = GetCurrentThreadId();
    cross_thread();
    queue_status();
    timers();
    dialogs();
    destroy_veto();
    long_class_names();
    quit_filter();
    finish("gui_queue");
}
