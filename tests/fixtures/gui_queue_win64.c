/* Message queue semantics between threads: SendMessageCallback completions run on the sending
   thread, ReplyMessage releases the sender early, UpdateWindow paints on the window's own
   thread, WM_QUIT passes any message filter, GetQueueStatus word order, windowless timer IDs,
   a dialog whose control can't be created, the instance a window was created with, system
   messages with pointers refused by the asynchronous calls, WaitMessage until a message comes,
   MsgWaitForMultipleObjects and input PeekMessage already saw, alertable wait-all with no
   timeout, and waits that block (no busy loop) with a hidden caret or a held scroll thumb.
   Runs headless (ROSETTOST_HEADLESS_GUI=1). */
#include "glue_common.h"
#include <ddeml.h>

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

static HANDLE g_painted; /* set after EndPaint */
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
        if (g_painted) SetEvent(g_painted);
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

    /* System messages whose parameters are pointers can't go to another thread without waiting:
       the sender may free the memory before the receiver reads it. */
    SetLastError(0);
    BOOL pm = PostMessageW(g_worker_wnd, WM_SETTEXT, 0, (LPARAM)L"x");
    DWORD pm_err = GetLastError();
    check_num("post_pointer_message_fails", !pm && pm_err == ERROR_MESSAGE_SYNC_ONLY, pm_err);
    SetLastError(0);
    BOOL pt = PostThreadMessageW(g_worker_tid, WM_SETTEXT, 0, (LPARAM)L"x");
    DWORD pt_err = GetLastError();
    check_num("post_thread_pointer_message_fails", !pt && pt_err == ERROR_MESSAGE_SYNC_ONLY, pt_err);
    SetLastError(0);
    BOOL sn = SendNotifyMessageW(g_worker_wnd, WM_SETTEXT, 0, (LPARAM)L"x");
    DWORD sn_err = GetLastError();
    check_num("notify_pointer_message_fails", !sn && sn_err == ERROR_MESSAGE_SYNC_ONLY, sn_err);
    SetLastError(0);
    BOOL sc = SendMessageCallbackW(g_worker_wnd, WM_SETTEXT, 0, (LPARAM)L"x", on_reply, 1);
    DWORD sc_err = GetLastError();
    check_num("callback_pointer_message_fails", !sc && sc_err == ERROR_MESSAGE_SYNC_ONLY, sc_err);
    check("notify_scalar_message", SendNotifyMessageW(g_worker_wnd, WM_CB, 0, 0));
    /* to a window of this thread SendNotifyMessage is a plain send, so the pointer is fine */
    HWND own = CreateWindowExW(0, L"STATIC", L"a", WS_POPUP, 0, 0, 10, 10, NULL, NULL, GetModuleHandleW(NULL), NULL);
    WCHAR txt[8] = { 0 };
    BOOL own_ok = SendNotifyMessageW(own, WM_SETTEXT, 0, (LPARAM)L"b");
    GetWindowTextW(own, txt, 8);
    check("notify_pointer_own_thread", own_ok && txt[0] == L'b' && txt[1] == 0);
    DestroyWindow(own);

    /* UpdateWindow from this thread paints on the worker: it waits until the worker, busy when
       the window is invalidated, can take the paint */
    g_hold = CreateEventW(NULL, TRUE, FALSE, NULL);
    PostMessageW(g_worker_wnd, WM_HOLD, 0, 0);
    Sleep(50);
    InvalidateRect(g_worker_wnd, NULL, TRUE);
    g_paint_tid = 0;
    g_painted = CreateEventW(NULL, TRUE, FALSE, NULL);
    HANDLE releaser = CreateThread(NULL, 0, release_hold, NULL, 0, NULL);
    UpdateWindow(g_worker_wnd);
    /* the paint is done, EndPaint included, when UpdateWindow returns */
    BOOL done = WaitForSingleObject(g_painted, 0) == WAIT_OBJECT_0;
    LONG painted_by = g_paint_tid;
    WaitForSingleObject(releaser, 5000);
    check_num("update_on_owner", done && painted_by == (LONG)g_worker_tid, (unsigned long long)painted_by);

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

/* WaitMessage returns once a message is there, however long that takes. */
static HANDLE g_wm_ready;
static volatile LONG g_wm_got;
static DWORD WINAPI wait_message_thread(void *p) {
    (void)p;
    MSG m;
    PeekMessageW(&m, NULL, 0, 0, PM_NOREMOVE); /* the queue */
    SetEvent(g_wm_ready);
    WaitMessage();
    g_wm_got = PeekMessageW(&m, NULL, 0, 0, PM_REMOVE) && m.message == WM_APP + 11;
    return 0;
}
static void wait_message(void) {
    DWORD tid;
    g_wm_ready = CreateEventW(NULL, TRUE, FALSE, NULL);
    HANDLE th = CreateThread(NULL, 0, wait_message_thread, NULL, 0, &tid);
    WaitForSingleObject(g_wm_ready, 5000);
    Sleep(1300); /* longer than any internal wake of the wait */
    PostThreadMessageW(tid, WM_APP + 11, 0, 0);
    WaitForSingleObject(th, 5000);
    check("wait_message_until_message", g_wm_got);
}

/* A message another thread sends (a non-queued message) ends WaitMessage as well. */
static HWND g_wms_wnd;
static volatile LONG g_wms_handled;
static LRESULT CALLBACK wms_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_APP + 13) { g_wms_handled = 1; return 0; }
    return DefWindowProcW(h, m, w, l);
}
static DWORD WINAPI wait_message_sent_thread(void *p) {
    (void)p;
    g_wms_wnd = CreateWindowExW(0, L"RtQueueWms", L"", WS_POPUP, 0, 0, 10, 10, NULL, NULL, GetModuleHandleW(NULL), NULL);
    MSG m;
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {}
    SetEvent(g_wm_ready);
    WaitMessage();
    DestroyWindow(g_wms_wnd);
    return 0;
}
static void wait_message_sent(void) {
    WNDCLASSW wc; zero(&wc, sizeof wc);
    wc.lpfnWndProc = wms_proc; wc.hInstance = GetModuleHandleW(NULL); wc.lpszClassName = L"RtQueueWms";
    RegisterClassW(&wc);
    ResetEvent(g_wm_ready);
    DWORD tid;
    HANDLE th = CreateThread(NULL, 0, wait_message_sent_thread, NULL, 0, &tid);
    WaitForSingleObject(g_wm_ready, 5000);
    Sleep(100);
    SendNotifyMessageW(g_wms_wnd, WM_APP + 13, 0, 0);
    DWORD done = WaitForSingleObject(th, 1000);
    if (done != WAIT_OBJECT_0) { PostThreadMessageW(tid, WM_APP + 11, 0, 0); WaitForSingleObject(th, 5000); }
    check_num("wait_message_sent_message", done == WAIT_OBJECT_0 && g_wms_handled, done);
}

/* CPU time of the calling thread, in 100 ns units. */
static ULONGLONG thread_cpu(void) {
    FILETIME c, e, k, u;
    GetThreadTimes(GetCurrentThread(), &c, &e, &k, &u);
    return ((ULONGLONG)k.dwHighDateTime << 32 | k.dwLowDateTime) + ((ULONGLONG)u.dwHighDateTime << 32 | u.dwLowDateTime);
}
static DWORD g_post_tid;
static DWORD WINAPI post_later(void *p) { Sleep((DWORD)(ULONG_PTR)p); PostThreadMessageW(g_post_tid, WM_APP + 12, 0, 0); return 0; }

/* GetMessage blocks while the caret is hidden, after its blink time has passed. */
static volatile ULONGLONG g_caret_cpu;
static DWORD WINAPI caret_thread(void *p) {
    (void)p;
    MSG m;
    HWND h = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 50, 20, NULL, NULL, GetModuleHandleW(NULL), NULL);
    CreateCaret(h, NULL, 1, 10);
    ShowCaret(h);
    PostThreadMessageW(GetCurrentThreadId(), WM_APP + 12, 0, 0);
    GetMessageW(&m, NULL, 0, 0); /* the caret blinks, and its next blink is due in 530 ms */
    HideCaret(h);
    Sleep(600);
    g_post_tid = GetCurrentThreadId();
    HANDLE poster = CreateThread(NULL, 0, post_later, (void *)(ULONG_PTR)400, 0, NULL);
    ULONGLONG t0 = thread_cpu();
    GetMessageW(&m, NULL, 0, 0);
    g_caret_cpu = thread_cpu() - t0;
    WaitForSingleObject(poster, 5000);
    DestroyCaret();
    DestroyWindow(h);
    return 0;
}
static void hidden_caret(void) {
    HANDLE th = CreateThread(NULL, 0, caret_thread, NULL, 0, NULL);
    DWORD done = WaitForSingleObject(th, 10000);
    /* 400 ms waited, under 150 ms of CPU */
    check_num("hidden_caret_wait_blocks", done == WAIT_OBJECT_0 && g_caret_cpu < 1500000, done == WAIT_OBJECT_0 ? g_caret_cpu : done);
}

/* MsgWaitForMultipleObjects wakes for input that arrived since the queue was last read; input
   PeekMessage already saw counts only with MWMO_INPUTAVAILABLE. */
static void msg_wait_new_input(void) {
    MSG m;
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {}
    PostThreadMessageW(g_main_tid, WM_APP + 10, 0, 0);
    PeekMessageW(&m, NULL, 0, 0, PM_NOREMOVE);
    DWORD seen = MsgWaitForMultipleObjects(0, NULL, FALSE, 50, QS_ALLINPUT);
    check_num("msgwait_skips_seen_input", seen == WAIT_TIMEOUT, seen);
    DWORD avail = MsgWaitForMultipleObjectsEx(0, NULL, 50, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    check_num("msgwait_inputavailable", avail == WAIT_OBJECT_0, avail);
    PostThreadMessageW(g_main_tid, WM_APP + 10, 0, 0);
    DWORD fresh = MsgWaitForMultipleObjects(0, NULL, FALSE, 50, QS_ALLINPUT);
    check_num("msgwait_new_input", fresh == WAIT_OBJECT_0, fresh);
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {}
}

/* An alertable wait-all with no timeout still runs a queued APC. */
static volatile LONG g_apc_runs;
static void CALLBACK count_apc(ULONG_PTR p) { (void)p; g_apc_runs++; }
static void msg_wait_all_apc(void) {
    MSG m;
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {}
    HANDLE ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    QueueUserAPC(count_apc, GetCurrentThread(), 0);
    DWORD a = MsgWaitForMultipleObjectsEx(1, &ev, 0, QS_ALLINPUT, MWMO_WAITALL | MWMO_ALERTABLE);
    check_num("msgwait_all_runs_apc", a == WAIT_IO_COMPLETION && g_apc_runs == 1, a);
    DWORD b = MsgWaitForMultipleObjectsEx(1, &ev, 0, QS_ALLINPUT, MWMO_WAITALL | MWMO_ALERTABLE);
    check_num("msgwait_all_no_apc", b == WAIT_TIMEOUT, b);
    CloseHandle(ev);
}

/* The scroll bar's tracking loop: other messages reach their windows while it runs, and a held
   thumb waits without a busy loop. */
#define WM_DURING (WM_APP + 20)
static HWND g_sb_parent, g_sb;
static volatile LONG g_tracking, g_during_in_track, g_key_down_in_track, g_char_in_track;
static HANDLE g_during_seen, g_char_seen;
static LRESULT CALLBACK sb_parent_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_DURING) {
        if (g_tracking) { g_during_in_track = 1; g_key_down_in_track = (GetKeyState('Q') & 0x8000) != 0; }
        SetEvent(g_during_seen);
        return 0;
    }
    if (m == WM_CHAR && w == 'q') { if (g_tracking) g_char_in_track = 1; SetEvent(g_char_seen); return 0; }
    return DefWindowProcW(h, m, w, l);
}
static DWORD WINAPI sb_driver(void *p) {
    if (p) {
        /* a key pressed while the thumb is held: its state and its character still come through */
        Sleep(100);
        PostMessageW(g_sb_parent, WM_KEYDOWN, 'Q', 0x00100001);
        PostMessageW(g_sb_parent, WM_DURING, 0, 0);
        WaitForSingleObject(g_during_seen, 1500);
        WaitForSingleObject(g_char_seen, 1500);
        PostMessageW(g_sb_parent, WM_KEYUP, 'Q', 0xC0100001);
    }
    else Sleep(1000);
    PostMessageW(g_sb, WM_LBUTTONUP, 0, MAKELPARAM(8, 24));
    return 0;
}
static void scroll_tracking(void) {
    WNDCLASSW wc; zero(&wc, sizeof wc);
    wc.lpfnWndProc = sb_parent_proc; wc.hInstance = GetModuleHandleW(NULL); wc.lpszClassName = L"RtQueueSbParent";
    RegisterClassW(&wc);
    g_during_seen = CreateEventW(NULL, FALSE, FALSE, NULL);
    g_char_seen = CreateEventW(NULL, FALSE, FALSE, NULL);
    g_sb_parent = CreateWindowExW(0, L"RtQueueSbParent", L"", WS_OVERLAPPEDWINDOW, 0, 0, 200, 300, NULL, NULL, GetModuleHandleW(NULL), NULL);
    g_sb = CreateWindowExW(0, L"SCROLLBAR", L"", WS_CHILD | WS_VISIBLE | SBS_VERT, 0, 0, 16, 200, g_sb_parent, NULL,
                           GetModuleHandleW(NULL), NULL);
    SetScrollRange(g_sb, SB_CTL, 0, 100, FALSE);
    /* the thumb is the 16 pixels under the up arrow */
    g_tracking = 1;
    HANDLE d = CreateThread(NULL, 0, sb_driver, (void *)1, 0, NULL);
    SendMessageW(g_sb, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(8, 24));
    g_tracking = 0;
    WaitForSingleObject(d, 5000);
    check("scroll_track_dispatches_others", g_during_in_track);
    check("scroll_track_updates_key_state", g_key_down_in_track && !(GetKeyState('Q') & 0x8000));
    check("scroll_track_translates_keys", g_char_in_track);
    d = CreateThread(NULL, 0, sb_driver, NULL, 0, NULL);
    ULONGLONG t0 = thread_cpu();
    SendMessageW(g_sb, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(8, 24));
    ULONGLONG cpu = thread_cpu() - t0;
    WaitForSingleObject(d, 5000);
    check_num("scroll_thumb_hold_blocks", cpu < 2000000, cpu); /* held 1 s, under 200 ms of CPU */
    DestroyWindow(g_sb_parent);
}

/* BeginPaint that can't get a DC (the GDI table is full) fails and leaves the update region for
   the next paint. */
static HBRUSH g_brushes[20000];
static void paint_without_dc(void) {
    HWND h = CreateWindowExW(0, L"STATIC", L"p", WS_POPUP | WS_VISIBLE, 0, 0, 40, 40, NULL, NULL, GetModuleHandleW(NULL), NULL);
    MSG m;
    while (PeekMessageW(&m, h, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
    ValidateRect(h, NULL);
    CreateCaret(h, NULL, 4, 4); /* created hidden */
    int n = 0;
    while (n < 20000 && (g_brushes[n] = CreateSolidBrush(RGB(n & 255, 0, 0))) != NULL) n++;
    InvalidateRect(h, NULL, TRUE);
    PAINTSTRUCT ps; zero(&ps, sizeof ps);
    HDC dc = BeginPaint(h, &ps);
    for (int i = 0; i < n; i++) DeleteObject(g_brushes[i]);
    RECT r; zero(&r, sizeof r);
    BOOL left = GetUpdateRect(h, &r, FALSE);
    check_num("begin_paint_without_dc_fails", dc == NULL, (unsigned long long)n);
    check_num("begin_paint_without_dc_keeps_update", left && r.right == 40 && r.bottom == 40, (unsigned long long)r.right);
    /* EndPaint after the failed BeginPaint (as MFC's CPaintDC does) leaves the caret hidden:
       its pixels stay as they were while the message loop runs */
    ValidateRect(h, NULL);
    HDC wdc = GetDC(h);
    COLORREF before = GetPixel(wdc, 1, 1);
    EndPaint(h, &ps);
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
    COLORREF after = GetPixel(wdc, 1, 1);
    ReleaseDC(h, wdc);
    check_num("end_paint_after_failed_begin_keeps_caret_hidden", before == after, (unsigned long long)after);
    DestroyCaret();
    DestroyWindow(h);
}

/* List box edge cases: a simple combo's list click, item rectangles of an empty list, searches in
   lists without strings, LB_SETCOUNT, the extended-selection anchor after edits, and the sort
   comparison of an owner-drawn combo. */
static int g_lb_selchange, g_lb_cmp_combo, g_lb_cmp_other, g_lb_cmp_max_id, g_lb_cmp_destroy;
static HWND g_lb_combo;
static LRESULT CALLBACK lb_parent_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_COMMAND && HIWORD(w) == CBN_SELCHANGE) g_lb_selchange++;
    if (m == WM_COMPAREITEM) {
        COMPAREITEMSTRUCT *c = (COMPAREITEMSTRUCT *)l;
        if (g_lb_cmp_destroy && c->hwndItem == g_lb_combo) { g_lb_cmp_destroy = 0; DestroyWindow(g_lb_combo); return 0; }
        if (c->CtlType == ODT_COMBOBOX && c->hwndItem == g_lb_combo) g_lb_cmp_combo++; else g_lb_cmp_other++;
        if ((int)c->itemID1 > g_lb_cmp_max_id) g_lb_cmp_max_id = (int)c->itemID1;
        ULONG_PTR k1 = c->itemData1 / 10, k2 = c->itemData2 / 10; /* the sort key: equal for 21 and 20 */
        return k1 < k2 ? -1 : k1 > k2;
    }
    if (m == WM_MEASUREITEM) { ((MEASUREITEMSTRUCT *)l)->itemHeight = 21; return TRUE; }
    if (m == WM_COMMAND && HIWORD(w) == CBN_CLOSEUP && LOWORD(w) == 14) DestroyWindow((HWND)l);
    return DefWindowProcW(h, m, w, l);
}
static void listbox_edges(void) {
    HINSTANCE hi = GetModuleHandleW(NULL);
    WNDCLASSW wc; zero(&wc, sizeof wc);
    wc.lpfnWndProc = lb_parent_proc; wc.hInstance = hi; wc.lpszClassName = L"RtLbParent";
    RegisterClassW(&wc);
    HWND p = CreateWindowExW(0, L"RtLbParent", L"lb", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 300, 300, NULL, NULL, hi, NULL);

    /* a click on a simple combo's list selects the row, updates the field and releases capture */
    HWND cb = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_SIMPLE, 0, 0, 120, 120, p, (HMENU)7, hi, NULL);
    SendMessageW(cb, CB_ADDSTRING, 0, (LPARAM)L"one");
    SendMessageW(cb, CB_ADDSTRING, 0, (LPARAM)L"two");
    SendMessageW(cb, CB_SETCURSEL, 0, 0);
    HWND cl = FindWindowExW(cb, NULL, L"ComboLBox", NULL);
    int ih = (int)SendMessageW(cl, LB_GETITEMHEIGHT, 0, 0);
    g_lb_selchange = 0;
    SendMessageW(cl, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(4, ih + ih / 2));
    SendMessageW(cl, WM_LBUTTONUP, 0, MAKELPARAM(4, ih + ih / 2));
    WCHAR t[16]; zero(t, sizeof t);
    GetWindowTextW(cb, t, 16);
    check_num("simple_combo_click_selects", cl && SendMessageW(cb, CB_GETCURSEL, 0, 0) == 1, (unsigned long long)SendMessageW(cb, CB_GETCURSEL, 0, 0));
    check_num("simple_combo_click_syncs_field", wseq(t, L"two") && g_lb_selchange == 1, (unsigned long long)g_lb_selchange);
    check("simple_combo_click_releases_capture", GetCapture() == NULL);
    DestroyWindow(cb);

    /* LB_GETITEMRECT on an empty variable-height list has no row to measure */
    HWND v = CreateWindowExW(0, L"LISTBOX", L"", WS_CHILD | WS_VISIBLE | LBS_OWNERDRAWVARIABLE | LBS_HASSTRINGS, 0, 0, 100, 100, p, (HMENU)8, hi, NULL);
    RECT r;
    check("empty_list_item_rect", SendMessageW(v, LB_GETITEMRECT, 1, (LPARAM)&r) == LB_ERR);
    DestroyWindow(v);

    /* a list without strings searches item data and never reads it as text */
    HWND d = CreateWindowExW(0, L"LISTBOX", L"", WS_CHILD | WS_VISIBLE | LBS_OWNERDRAWFIXED, 0, 0, 100, 100, p, (HMENU)9, hi, NULL);
    SendMessageW(d, LB_ADDSTRING, 0, 0x1234);
    SendMessageW(d, LB_ADDSTRING, 0, 0x5678);
    check("data_list_find_exact", SendMessageW(d, LB_FINDSTRINGEXACT, (WPARAM)-1, 0x5678) == 1);
    DestroyWindow(d);

    /* LB_SETCOUNT sizes a no-data list, and a list with data refuses it */
    HWND nd = CreateWindowExW(0, L"LISTBOX", L"", WS_CHILD | WS_VISIBLE | LBS_OWNERDRAWFIXED | LBS_NODATA, 0, 0, 100, 100, p, (HMENU)10, hi, NULL);
    LRESULT sc = SendMessageW(nd, LB_SETCOUNT, 20, 0);
    check_num("nodata_set_count", sc == 0 && SendMessageW(nd, LB_GETCOUNT, 0, 0) == 20, (unsigned long long)SendMessageW(nd, LB_GETCOUNT, 0, 0));
    DestroyWindow(nd);
    HWND plain = CreateWindowExW(0, L"LISTBOX", L"", WS_CHILD | WS_VISIBLE, 0, 0, 100, 100, p, (HMENU)11, hi, NULL);
    check("plain_list_set_count_fails", SendMessageW(plain, LB_SETCOUNT, 5, 0) == LB_ERR);
    DestroyWindow(plain);

    /* the extended-selection anchor follows inserts and deletes and stays inside the list */
    HWND x = CreateWindowExW(0, L"LISTBOX", L"", WS_CHILD | WS_VISIBLE | LBS_EXTENDEDSEL, 0, 0, 100, 100, p, (HMENU)12, hi, NULL);
    SendMessageW(x, LB_ADDSTRING, 0, (LPARAM)L"a");
    SendMessageW(x, LB_ADDSTRING, 0, (LPARAM)L"b");
    SendMessageW(x, LB_ADDSTRING, 0, (LPARAM)L"c");
    SendMessageW(x, LB_SETANCHORINDEX, 1, 0);
    SendMessageW(x, LB_INSERTSTRING, 0, (LPARAM)L"z");
    check_num("anchor_follows_insert", SendMessageW(x, LB_GETANCHORINDEX, 0, 0) == 2, (unsigned long long)SendMessageW(x, LB_GETANCHORINDEX, 0, 0));
    SendMessageW(x, LB_SETANCHORINDEX, 3, 0);
    SendMessageW(x, LB_DELETESTRING, 3, 0);
    check_num("anchor_inside_after_delete", SendMessageW(x, LB_GETANCHORINDEX, 0, 0) < 3, (unsigned long long)SendMessageW(x, LB_GETANCHORINDEX, 0, 0));
    check("anchor_rejects_bad_index", SendMessageW(x, LB_SETANCHORINDEX, 9, 0) == LB_ERR);
    DestroyWindow(x);

    /* a sorted owner-drawn combo asks its own parent to compare, as the combo */
    g_lb_cmp_other = 0;
    g_lb_combo = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_SORT, 0, 0, 120, 120, p, (HMENU)13, hi, NULL);
    SendMessageW(g_lb_combo, CB_ADDSTRING, 0, 50);
    SendMessageW(g_lb_combo, CB_ADDSTRING, 0, 30);
    check_num("sorted_combo_compares_as_combo", g_lb_cmp_combo > 0 && g_lb_cmp_other == 0 && SendMessageW(g_lb_combo, CB_GETITEMDATA, 0, 0) == 30, (unsigned long long)g_lb_cmp_other);
    /* its dropdown rows have the height the parent measured */
    check_num("fixed_owner_combo_measured", SendMessageW(g_lb_combo, CB_GETITEMHEIGHT, 0, 0) == 21, (unsigned long long)SendMessageW(g_lb_combo, CB_GETITEMHEIGHT, 0, 0));
    /* the dropped width has the combo's width as its minimum */
    SendMessageW(g_lb_combo, CB_SETDROPPEDWIDTH, 240, 0);
    LRESULT dw = SendMessageW(g_lb_combo, CB_GETDROPPEDWIDTH, 0, 0);
    SendMessageW(g_lb_combo, CB_SETDROPPEDWIDTH, 50, 0);
    check_num("combo_dropped_width", dw == 240 && SendMessageW(g_lb_combo, CB_GETDROPPEDWIDTH, 0, 0) == 120, (unsigned long long)dw);
    /* a comparison that destroys the combo ends the search WM_SETTEXT makes, with no match */
    g_lb_cmp_destroy = 1;
    LRESULT stx = SendMessageW(g_lb_combo, WM_SETTEXT, 0, 50);
    check_num("combo_settext_compare_destroys", stx == CB_ERR && !IsWindow(g_lb_combo), (unsigned long long)stx);

    /* the comparison names the row it compares against, and an exact search in a sorted list
       without strings matches by that comparison */
    HWND so = CreateWindowExW(0, L"LISTBOX", L"", WS_CHILD | WS_VISIBLE | LBS_OWNERDRAWFIXED | LBS_SORT, 0, 0, 100, 100, p, (HMENU)15, hi, NULL);
    g_lb_cmp_max_id = 0;
    SendMessageW(so, LB_ADDSTRING, 0, 10);
    SendMessageW(so, LB_ADDSTRING, 0, 20);
    SendMessageW(so, LB_ADDSTRING, 0, 30);
    check_num("sorted_compare_item_id", g_lb_cmp_max_id == 1, (unsigned long long)g_lb_cmp_max_id);
    check_num("sorted_find_exact_compares", SendMessageW(so, LB_FINDSTRINGEXACT, (WPARAM)-1, 21) == 1, (unsigned long long)SendMessageW(so, LB_FINDSTRINGEXACT, (WPARAM)-1, 21));
    DestroyWindow(so);

    /* an empty fixed owner-drawn list already has the height its parent measured */
    HWND fx = CreateWindowExW(0, L"LISTBOX", L"", WS_CHILD | WS_VISIBLE | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS, 0, 0, 100, 100, p, (HMENU)16, hi, NULL);
    check_num("fixed_owner_measured_at_create", SendMessageW(fx, LB_GETITEMHEIGHT, 0, 0) == 21, (unsigned long long)SendMessageW(fx, LB_GETITEMHEIGHT, 0, 0));
    DestroyWindow(fx);

    /* LB_INSERTSTRING puts the row where asked, even in a sorted list; LB_GETLISTBOXINFO counts
       rows per column; LB_INITSTORAGE refuses a count it can't add up */
    HWND st = CreateWindowExW(0, L"LISTBOX", L"", WS_CHILD | WS_VISIBLE | LBS_SORT, 0, 0, 100, 100, p, (HMENU)17, hi, NULL);
    SendMessageW(st, LB_ADDSTRING, 0, (LPARAM)L"A");
    SendMessageW(st, LB_INSERTSTRING, 0, (LPARAM)L"Z");
    zero(t, sizeof t);
    SendMessageW(st, LB_GETTEXT, 0, (LPARAM)t);
    check("sorted_insert_keeps_index", wseq(t, L"Z"));
    RECT sr; GetClientRect(st, &sr);
    LRESULT per = SendMessageW(st, 0x01B2 /* LB_GETLISTBOXINFO */, 0, 0);
    check_num("listbox_info_rows", per == sr.bottom / SendMessageW(st, LB_GETITEMHEIGHT, 0, 0), (unsigned long long)per);
    check("init_storage_overflow", SendMessageW(st, LB_INITSTORAGE, 0x7FFFFFFF, 0) == LB_ERRSPACE);
    DestroyWindow(st);

    /* dragging over an LBS_NOSEL list selects nothing */
    HWND ns = CreateWindowExW(0, L"LISTBOX", L"", WS_CHILD | WS_VISIBLE | LBS_NOSEL, 0, 0, 100, 100, p, (HMENU)18, hi, NULL);
    SendMessageW(ns, LB_ADDSTRING, 0, (LPARAM)L"a");
    SendMessageW(ns, LB_ADDSTRING, 0, (LPARAM)L"b");
    int nh = (int)SendMessageW(ns, LB_GETITEMHEIGHT, 0, 0);
    SendMessageW(ns, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(4, 2));
    SendMessageW(ns, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(4, nh + 2));
    SendMessageW(ns, WM_LBUTTONUP, 0, MAKELPARAM(4, nh + 2));
    check("nosel_drag_selects_nothing", SendMessageW(ns, LB_GETCURSEL, 0, 0) == LB_ERR);
    DestroyWindow(ns);

    /* a combo destroyed by its CBN_CLOSEUP handler stops the close there */
    HWND dc = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST, 0, 0, 120, 120, p, (HMENU)14, hi, NULL);
    SendMessageW(dc, CB_ADDSTRING, 0, (LPARAM)L"x");
    SendMessageW(dc, CB_SHOWDROPDOWN, TRUE, 0);
    SendMessageW(dc, CB_SHOWDROPDOWN, FALSE, 0);
    check("combo_destroyed_on_closeup", !IsWindow(dc));
    DestroyWindow(p);
}

/* Edit control edge cases: EM_SETPASSWORDCHAR switches the password style, WM_SETTEXT leaves
   the scroll bar at the top, EM_GETSEL past 64K returns -1, and text stays inside the
   formatting rectangle. */
static void edit_edges(void) {
    HINSTANCE hi = GetModuleHandleW(NULL);
    HWND p = CreateWindowExW(0, L"STATIC", L"e", WS_POPUP | WS_VISIBLE, 0, 0, 300, 300, NULL, NULL, hi, NULL);
    HWND e = CreateWindowExW(0, L"EDIT", L"secret", WS_CHILD | WS_VISIBLE, 0, 0, 100, 20, p, (HMENU)1, hi, NULL);
    SendMessageW(e, EM_SETPASSWORDCHAR, '#', 0);
    BOOL on = (GetWindowLongW(e, GWL_STYLE) & ES_PASSWORD) != 0;
    SendMessageW(e, EM_SETPASSWORDCHAR, 0, 0);
    BOOL off = (GetWindowLongW(e, GWL_STYLE) & ES_PASSWORD) == 0;
    check_num("password_char_sets_style", on && off, (unsigned long long)(on * 2 + off));
    DestroyWindow(e);

    HWND m = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_NOHIDESEL, 0, 0, 100, 50, p, (HMENU)2, hi, NULL);
    SendMessageW(m, WM_SETTEXT, 0, (LPARAM)L"1\r\n2\r\n3\r\n4\r\n5\r\n6\r\n7\r\n8\r\n9\r\n10");
    check_num("settext_scroll_at_top", GetScrollPos(m, SB_VERT) == 0 && SendMessageW(m, EM_GETFIRSTVISIBLELINE, 0, 0) == 0, (unsigned long long)GetScrollPos(m, SB_VERT));

    /* a formatting rectangle 10 pixels high shows no second row. The text is selected so each
       row paints its highlight over the same clip as its glyphs: the Linux build draws no glyph
       shapes, but it fills the highlight like Windows does. */
    RECT fr = { 0, 0, 100, 10 };
    SendMessageW(m, EM_SETRECTNP, 0, (LPARAM)&fr);
    SendMessageW(m, WM_SETTEXT, 0, (LPARAM)L"WWWW\r\nWWWW\r\nWWWW");
    SendMessageW(m, EM_SETSEL, 0, -1);
    BITMAPINFO bi; zero(&bi, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = 100; bi.bmiHeader.biHeight = -50;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    DWORD *px = NULL;
    HDC mdc = CreateCompatibleDC(NULL);
    HBITMAP bmp = CreateDIBSection(mdc, &bi, DIB_RGB_COLORS, (void **)&px, NULL, 0);
    HGDIOBJ old = SelectObject(mdc, bmp);
    for (int i = 0; i < 100 * 50; i++) px[i] = 0x00FFFFFF;
    SendMessageW(m, WM_PAINT, (WPARAM)mdc, 0);
    GdiFlush();
    COLORREF hl = GetSysColor(COLOR_HIGHLIGHT);
    int hl_top = 0, hl_below = 0;
    for (int y = 0; y < 50; y++)
        for (int x = 0; x < 80; x++)
            if (GetPixel(mdc, x, y) == hl) { if (y < 10) hl_top++; else hl_below++; }
    check_num("edit_text_inside_format_rect", hl_top > 0 && hl_below == 0, (unsigned long long)hl_top * 10000 + hl_below);
    SelectObject(mdc, old); DeleteObject(bmp); DeleteDC(mdc);
    DestroyWindow(m);

    /* a selection past 64K returns -1 and still writes the full offsets */
    HWND big = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_MULTILINE, 0, 0, 100, 50, p, (HMENU)3, hi, NULL);
    SendMessageW(big, EM_SETLIMITTEXT, 0, 0);
    static WCHAR lots[70001];
    for (int i = 0; i < 70000; i++) lots[i] = 'a';
    SendMessageW(big, WM_SETTEXT, 0, (LPARAM)lots);
    SendMessageW(big, EM_SETSEL, 0, -1);
    DWORD s0 = 1, s1 = 0;
    LRESULT gs = SendMessageW(big, EM_GETSEL, (WPARAM)&s0, (LPARAM)&s1);
    check_num("getsel_past_64k", gs == -1 && s0 == 0 && s1 == 70000, (unsigned long long)gs);
    DestroyWindow(big);
    DestroyWindow(p);
}

/* Menu edge cases: an accelerator checks the item as the WM_INITMENU handler left it, inserting
   past the end appends, a MENUITEMINFO without hbmpItem is read only as far as it goes,
   ModifyMenu replacing a popup drops the submenu, and a menu can't contain itself. */
static HMENU g_acc_menu;
static int g_acc_cmd;
static LRESULT CALLBACK acc_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_INITMENU) {
        /* delete the item before 300, then enable 300, which moves down a slot */
        DeleteMenu(g_acc_menu, 1, MF_BYCOMMAND);
        EnableMenuItem(g_acc_menu, 300, MF_BYCOMMAND | MF_ENABLED);
        return 0;
    }
    if (m == WM_COMMAND && LOWORD(w) == 300) g_acc_cmd++;
    return DefWindowProcW(h, m, w, l);
}
static void menu_edges(void) {
    HINSTANCE hi = GetModuleHandleW(NULL);
    WNDCLASSW wc; zero(&wc, sizeof wc);
    wc.lpfnWndProc = acc_proc; wc.hInstance = hi; wc.lpszClassName = L"RtAccWnd";
    RegisterClassW(&wc);
    g_acc_menu = CreateMenu();
    AppendMenuW(g_acc_menu, MF_STRING, 1, L"one");
    AppendMenuW(g_acc_menu, MF_STRING | MF_GRAYED, 300, L"three hundred");
    HWND h = CreateWindowExW(0, L"RtAccWnd", L"acc", WS_OVERLAPPEDWINDOW, 0, 0, 200, 200, NULL, g_acc_menu, hi, NULL);
    ACCEL a = { FVIRTKEY, 'K', 300 };
    HACCEL t = CreateAcceleratorTableW(&a, 1);
    MSG msg; zero(&msg, sizeof msg);
    msg.hwnd = h; msg.message = WM_KEYDOWN; msg.wParam = 'K';
    TranslateAcceleratorW(h, t, &msg);
    check_num("accel_rechecks_after_initmenu", g_acc_cmd == 1, (unsigned long long)g_acc_cmd);
    DestroyAcceleratorTable(t);
    DestroyWindow(h);

    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, 10, L"ten");
    MENUITEMINFOW mi; zero(&mi, sizeof mi);
    mi.cbSize = sizeof mi; mi.fMask = MIIM_ID | MIIM_STRING; mi.wID = 77; mi.dwTypeData = (LPWSTR)L"seventy-seven";
    BOOL ins = InsertMenuItemW(m, 5, TRUE, &mi);
    check_num("insert_item_past_end_appends", ins && GetMenuItemCount(m) == 2 && GetMenuItemID(m, 1) == 77, (unsigned long long)GetMenuItemID(m, 1));

    /* the older structure ends where hbmpItem would start: put it against an inaccessible page */
    SYSTEM_INFO si; GetSystemInfo(&si);
    DWORD pg = si.dwPageSize < 16384 ? 16384 : si.dwPageSize;
    BYTE *two = (BYTE *)VirtualAlloc(NULL, 2 * pg, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    DWORD oldp; VirtualProtect(two + pg, pg, PAGE_NOACCESS, &oldp);
    MENUITEMINFOW *old = (MENUITEMINFOW *)(void *)(two + pg - offsetof(MENUITEMINFOW, hbmpItem));
    old->cbSize = offsetof(MENUITEMINFOW, hbmpItem); old->fMask = MIIM_ID; old->wID = 88;
    BOOL ins2 = InsertMenuItemW(m, 0, TRUE, old);
    old->fMask = MIIM_ID | MIIM_BITMAP; old->wID = 0;
    BOOL got = GetMenuItemInfoW(m, 0, TRUE, old);
    check_num("old_menuiteminfo_size", ins2 && got && old->wID == 88, (unsigned long long)old->wID);
    mi.cbSize = 12;
    check("bad_menuiteminfo_size", !InsertMenuItemW(m, 0, TRUE, &mi) && GetMenuItemCount(m) == 3);
    VirtualFree(two, 0, MEM_RELEASE);

    /* ModifyMenu turning a popup into a command destroys the old submenu */
    HMENU sub = CreatePopupMenu();
    AppendMenuW(sub, MF_STRING, 20, L"twenty");
    AppendMenuW(m, MF_POPUP, (UINT_PTR)sub, L"sub");
    int last = GetMenuItemCount(m) - 1;
    ModifyMenuW(m, last, MF_BYPOSITION | MF_STRING, 99, L"command");
    check_num("modify_popup_to_command", GetSubMenu(m, last) == NULL && GetMenuItemID(m, last) == 99 && !IsMenu(sub), (unsigned long long)GetMenuItemID(m, last));

    /* a menu can't become its own descendant */
    HMENU inner = CreatePopupMenu();
    AppendMenuW(m, MF_POPUP, (UINT_PTR)inner, L"inner");
    BOOL loop1 = AppendMenuW(inner, MF_POPUP, (UINT_PTR)m, L"loop");
    BOOL loop2 = InsertMenuW(m, 0, MF_BYPOSITION | MF_POPUP, (UINT_PTR)m, L"self");
    MENUITEMINFOW li; zero(&li, sizeof li);
    li.cbSize = sizeof li; li.fMask = MIIM_SUBMENU; li.hSubMenu = m;
    AppendMenuW(inner, MF_STRING, 30, L"thirty");
    BOOL loop3 = SetMenuItemInfoW(inner, 30, FALSE, &li);
    check_num("menu_cycle_rejected", !loop1 && !loop2 && !loop3 && GetMenuState(m, 12345, MF_BYCOMMAND) == (UINT)-1, (unsigned long long)(loop1 | loop2 << 1 | loop3 << 2));
    DestroyMenu(m);
}

/* Message box Help: WM_HELP carries a HELPINFO, MessageBoxIndirect's callback gets it when
   set, and Escape closes an OK box that also has Help. A thread timer drives the boxes. */
static int g_mb_mode, g_mb_help_ok, g_mb_cancel_closed, g_mb_cb;
static LRESULT CALLBACK mb_owner_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_HELP) {
        HELPINFO *hi = (HELPINFO *)l;
        if (hi && hi->cbSize == sizeof(HELPINFO) && hi->iContextType == HELPINFO_WINDOW) g_mb_help_ok++;
        return TRUE;
    }
    return DefWindowProcW(h, m, w, l);
}
static void CALLBACK mb_help_cb(LPHELPINFO hi) { if (hi && hi->cbSize == sizeof(HELPINFO) && hi->dwContextId == 4242) g_mb_cb++; }
static void CALLBACK mb_tick(HWND h, UINT m, UINT_PTR id, DWORD t) {
    (void)h; (void)m; (void)t;
    HWND d = FindWindowW(NULL, L"rtmb");
    if (!d) return; /* not up yet: the timer fires again */
    KillTimer(NULL, id);
    if (g_mb_mode == 1) {
        SendMessageW(d, WM_COMMAND, IDCANCEL, 0);
        g_mb_cancel_closed = !IsWindowVisible(d);
        if (!g_mb_cancel_closed) SendMessageW(d, WM_COMMAND, IDOK, 0);
    } else {
        SendMessageW(d, WM_COMMAND, IDHELP, 0);
        SendMessageW(d, WM_COMMAND, IDOK, 0);
    }
}
static void msgbox_help(void) {
    HINSTANCE hi = GetModuleHandleW(NULL);
    WNDCLASSW wc; zero(&wc, sizeof wc);
    wc.lpfnWndProc = mb_owner_proc; wc.hInstance = hi; wc.lpszClassName = L"RtMbOwner";
    RegisterClassW(&wc);
    HWND o = CreateWindowExW(0, L"RtMbOwner", L"owner", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 200, 200, NULL, NULL, hi, NULL);
    g_mb_mode = 2;
    SetTimer(NULL, 0, 20, mb_tick);
    int r = MessageBoxW(o, L"help", L"rtmb", MB_OK | MB_HELP);
    check_num("msgbox_help_info", r == IDOK && g_mb_help_ok == 1, (unsigned long long)g_mb_help_ok);
    g_mb_mode = 1;
    SetTimer(NULL, 0, 20, mb_tick);
    r = MessageBoxW(o, L"escape", L"rtmb", MB_OK | MB_HELP);
    check_num("msgbox_ok_help_escape", r == IDOK && g_mb_cancel_closed, (unsigned long long)r);
    g_mb_mode = 2;
    MSGBOXPARAMSW mp; zero(&mp, sizeof mp);
    mp.cbSize = sizeof mp; mp.hInstance = hi; mp.lpszText = L"callback"; mp.lpszCaption = L"rtmb";
    mp.dwStyle = MB_OK | MB_HELP; mp.dwContextHelpId = 4242; mp.lpfnMsgBoxCallback = mb_help_cb;
    SetTimer(NULL, 0, 20, mb_tick);
    r = MessageBoxIndirectW(&mp);
    check_num("msgbox_indirect_help_callback", r == IDOK && g_mb_cb == 1, (unsigned long long)g_mb_cb);
    DestroyWindow(o);
}

/* Clipboard: text set as CF_TEXT reads back as CF_UNICODETEXT without a pasteboard, the
   converted handles stay valid while the clipboard is open, only the thread that opened the
   clipboard closes it, and a full format table refuses a new format. */
static DWORD WINAPI clip_closer(void *p) { (void)p; return (DWORD)CloseClipboard(); }
static HGLOBAL clip_text(const char *s) {
    SIZE_T n = (SIZE_T)lstrlenA(s); /* a counting loop becomes a strlen call, which -nostdlib lacks */
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, n + 1);
    char *a = (char *)GlobalLock(g);
    lstrcpyA(a, s);
    GlobalUnlock(g);
    return g;
}
static LRESULT CALLBACK clip_owner_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_RENDERFORMAT && w == CF_TEXT) { SetClipboardData(CF_TEXT, clip_text("later")); return 0; }
    return DefWindowProcW(h, m, w, l);
}
static void clipboard_edges(void) {
    WNDCLASSW wc; zero(&wc, sizeof wc);
    wc.lpfnWndProc = clip_owner_proc; wc.hInstance = GetModuleHandleW(NULL); wc.lpszClassName = L"RtClipOwner";
    RegisterClassW(&wc);
    HWND o = CreateWindowExW(0, L"RtClipOwner", L"clip", WS_POPUP, 0, 0, 10, 10, NULL, NULL, GetModuleHandleW(NULL), NULL);
    OpenClipboard(o);
    EmptyClipboard();
    SetClipboardData(CF_TEXT, clip_text("hi"));
    /* text set as CF_TEXT alone lists each text format once, as many as it counts */
    UINT seen[8]; int ns = 0;
    for (UINT f = EnumClipboardFormats(0); f && ns < 8; f = EnumClipboardFormats(f)) seen[ns++] = f;
    int dup = 0;
    for (int i = 0; i < ns; i++) for (int j = i + 1; j < ns; j++) if (seen[i] == seen[j]) dup++;
    check_num("clip_enum_text_once", ns >= 3 && !dup && CountClipboardFormats() == ns, (unsigned long long)ns);
    HANDLE u = GetClipboardData(CF_UNICODETEXT);
    WCHAR *wu = u ? (WCHAR *)GlobalLock(u) : NULL;
    check("clip_unicode_from_text", wu && wseq(wu, L"hi") && IsClipboardFormatAvailable(CF_UNICODETEXT));
    if (wu) GlobalUnlock(u);
    HANDLE oem = GetClipboardData(CF_OEMTEXT);
    WCHAR *wu2 = u ? (WCHAR *)GlobalLock(u) : NULL;
    check("clip_converted_handles_stay", oem && wu2 && wseq(wu2, L"hi"));
    if (wu2) GlobalUnlock(u);
    /* setting another format leaves the converted text handle valid */
    HGLOBAL other = GlobalAlloc(GMEM_MOVEABLE, 4);
    SetClipboardData(0x200, other);
    WCHAR *wu3 = u ? (WCHAR *)GlobalLock(u) : NULL;
    check_num("clip_converted_handle_survives_other_format", GlobalSize(u) == 6 && wu3 && wseq(wu3, L"hi"), (unsigned long long)GlobalSize(u));
    if (wu3) GlobalUnlock(u);
    HANDLE th = CreateThread(NULL, 0, clip_closer, NULL, 0, NULL);
    WaitForSingleObject(th, 5000);
    DWORD ec = 1; GetExitCodeThread(th, &ec); CloseHandle(th);
    check_num("clip_close_other_thread_fails", ec == 0 && GetClipboardData(CF_TEXT) != NULL, (unsigned long long)ec);
    int stored = 0;
    for (UINT f = 0; f < 40; f++) {
        HGLOBAL x = GlobalAlloc(GMEM_MOVEABLE, 4);
        if (SetClipboardData(0x200 + f, x)) stored++; else GlobalFree(x);
    }
    check_num("clip_full_table_refuses", stored == 31 && GetClipboardData(0x200 + 31) == NULL, (unsigned long long)stored);
    /* text the owner renders only when asked converts too */
    EmptyClipboard();
    SetClipboardData(CF_TEXT, NULL);
    HANDLE ul = GetClipboardData(CF_UNICODETEXT);
    WCHAR *wl = ul ? (WCHAR *)GlobalLock(ul) : NULL;
    check("clip_unicode_from_delayed_text", IsClipboardFormatAvailable(CF_UNICODETEXT) && wl && wseq(wl, L"later"));
    if (wl) GlobalUnlock(ul);
    /* setting another text format leaves it valid as well */
    SetClipboardData(CF_OEMTEXT, clip_text("other"));
    WCHAR *wl2 = ul ? (WCHAR *)GlobalLock(ul) : NULL;
    check_num("clip_converted_handle_survives_other_text", GlobalSize(ul) == 12 && wl2 && wseq(wl2, L"later"), (unsigned long long)GlobalSize(ul));
    if (wl2) GlobalUnlock(ul);
    EmptyClipboard();
    CloseClipboard();
    DestroyWindow(o);
}

/* Scroll bars and timers: a disabled arrow sends nothing, a thumb grabbed and released in place
   reports its own position, a huge page clamps to the range, SetScrollInfo on a custom control
   sends it SBM_SETSCROLLINFO, and SetTimer(NULL, id) replaces that windowless timer. */
static int g_sbe_lineup, g_sbe_thumbpos = -1, g_sbe_custom, g_sbe_ticks;
static LRESULT CALLBACK sbe_parent_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_VSCROLL) {
        if (LOWORD(w) == SB_LINEUP) g_sbe_lineup++;
        if (LOWORD(w) == SB_THUMBPOSITION) g_sbe_thumbpos = HIWORD(w);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
static LRESULT CALLBACK sbe_custom_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == SBM_SETSCROLLINFO && l && ((SCROLLINFO *)l)->nPos == 7) { g_sbe_custom++; return 7; }
    return DefWindowProcW(h, m, w, l);
}
static void CALLBACK sbe_tick(HWND h, UINT m, UINT_PTR id, DWORD t) { (void)h; (void)m; (void)id; (void)t; g_sbe_ticks++; }
static void scroll_edges(void) {
    HINSTANCE hi = GetModuleHandleW(NULL);
    WNDCLASSW wc; zero(&wc, sizeof wc);
    wc.lpfnWndProc = sbe_parent_proc; wc.hInstance = hi; wc.lpszClassName = L"RtSbeParent";
    RegisterClassW(&wc);
    wc.lpfnWndProc = sbe_custom_proc; wc.lpszClassName = L"RtSbeCustom";
    RegisterClassW(&wc);
    HWND p = CreateWindowExW(0, L"RtSbeParent", L"sb", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 200, 200, NULL, NULL, hi, NULL);
    HWND sb = CreateWindowExW(0, L"SCROLLBAR", L"", WS_CHILD | WS_VISIBLE | SBS_VERT, 0, 0, 16, 100, p, (HMENU)1, hi, NULL);
    SetScrollRange(sb, SB_CTL, 0, 100, FALSE);
    EnableScrollBar(sb, SB_CTL, ESB_DISABLE_UP);
    PostMessageW(sb, WM_LBUTTONUP, 0, MAKELPARAM(8, 4));
    SendMessageW(sb, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(8, 4));
    check_num("disabled_arrow_sends_nothing", g_sbe_lineup == 0, (unsigned long long)g_sbe_lineup);
    EnableScrollBar(sb, SB_CTL, ESB_ENABLE_BOTH);
    SetScrollPos(sb, SB_CTL, 100, FALSE);
    PostMessageW(sb, WM_LBUTTONUP, 0, MAKELPARAM(8, 76));
    SendMessageW(sb, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(8, 76)); /* on the thumb, at the bottom */
    check_num("thumb_release_in_place", g_sbe_thumbpos == 100, (unsigned long long)g_sbe_thumbpos);

    SCROLLINFO si; zero(&si, sizeof si);
    si.cbSize = sizeof si; si.fMask = SIF_RANGE | SIF_PAGE; si.nMin = 0; si.nMax = 100; si.nPage = 0xFFFFFFFFu;
    SetScrollInfo(sb, SB_CTL, &si, FALSE);
    zero(&si, sizeof si); si.cbSize = sizeof si; si.fMask = SIF_PAGE;
    GetScrollInfo(sb, SB_CTL, &si);
    check_num("huge_page_clamps", si.nPage == 101, (unsigned long long)si.nPage);

    HWND cu = CreateWindowExW(0, L"RtSbeCustom", L"", WS_CHILD | WS_VISIBLE, 20, 0, 16, 100, p, (HMENU)2, hi, NULL);
    zero(&si, sizeof si); si.cbSize = sizeof si; si.fMask = SIF_POS; si.nPos = 7;
    int r = SetScrollInfo(cu, SB_CTL, &si, FALSE);
    check_num("custom_bar_gets_setscrollinfo", g_sbe_custom == 1 && r == 7, (unsigned long long)r);
    DestroyWindow(p);

    /* resetting a windowless timer by its ID replaces it */
    UINT_PTR id = SetTimer(NULL, 0, 10, sbe_tick);
    UINT_PTR id2 = SetTimer(NULL, id, 100000, sbe_tick);
    g_sbe_ticks = 0;
    MSG m;
    for (int i = 0; i < 15; i++) { while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&m); Sleep(10); }
    check_num("windowless_timer_reset", id2 == id && g_sbe_ticks == 0, (unsigned long long)g_sbe_ticks);
    KillTimer(NULL, id);
}

/* Auto radio buttons: a click moves the group's tab stop with the check, and clears a checked
   radio of the group even when it is disabled. */
static void radio_group(void) {
    HINSTANCE hi = GetModuleHandleW(NULL);
    HWND p = CreateWindowExW(0, L"STATIC", L"r", WS_POPUP, 0, 0, 200, 200, NULL, NULL, hi, NULL);
    HWND a = CreateWindowExW(0, L"BUTTON", L"a", WS_CHILD | WS_VISIBLE | WS_GROUP | BS_AUTORADIOBUTTON, 0, 0, 80, 20, p, (HMENU)1, hi, NULL);
    HWND b = CreateWindowExW(0, L"BUTTON", L"b", WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON, 0, 20, 80, 20, p, (HMENU)2, hi, NULL);
    SendMessageW(a, BM_SETCHECK, BST_CHECKED, 0);
    SendMessageW(b, BM_CLICK, 0, 0);
    BOOL a_tab = (GetWindowLongW(a, GWL_STYLE) & WS_TABSTOP) != 0, b_tab = (GetWindowLongW(b, GWL_STYLE) & WS_TABSTOP) != 0;
    check_num("radio_click_moves_tabstop", !a_tab && b_tab && SendMessageW(b, BM_GETCHECK, 0, 0) == BST_CHECKED, (unsigned long long)(a_tab * 2 + b_tab));
    /* a list box in the group whose style bits look like an auto radio button keeps its tab stop */
    HWND lb = CreateWindowExW(0, L"LISTBOX", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | LBS_NOTIFY | LBS_MULTIPLESEL, 0, 40, 80, 60, p, (HMENU)3, hi, NULL);
    SendMessageW(a, BM_CLICK, 0, 0);
    check("radio_click_skips_other_controls", (GetWindowLongW(lb, GWL_STYLE) & WS_TABSTOP) != 0);
    DestroyWindow(lb);
    SendMessageW(b, BM_CLICK, 0, 0);
    SendMessageW(b, BM_SETCHECK, BST_UNCHECKED, 0);
    SendMessageW(a, BM_SETCHECK, BST_CHECKED, 0);
    EnableWindow(a, FALSE);
    SendMessageW(b, BM_CLICK, 0, 0);
    check("radio_click_clears_disabled", SendMessageW(a, BM_GETCHECK, 0, 0) == BST_UNCHECKED && SendMessageW(b, BM_GETCHECK, 0, 0) == BST_CHECKED);
    DestroyWindow(p);
}

/* Input and owned popups: SendInput classifies a key by the Alt state earlier in its own batch,
   an X button over a caption reports which button, and ShowOwnedPopups(TRUE) reopens only the
   popups ShowOwnedPopups(FALSE) actually hid. */
static int g_pop_opening;
static LRESULT CALLBACK pop_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_SHOWWINDOW && l == SW_PARENTCLOSING) return 0; /* declines: stays visible */
    if (m == WM_SHOWWINDOW && l == SW_PARENTOPENING) g_pop_opening++;
    return DefWindowProcW(h, m, w, l);
}
static void input_edges(void) {
    HINSTANCE hi = GetModuleHandleW(NULL);
    HWND h = CreateWindowExW(0, L"RtSbeParent", L"in", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 100, 100, 200, 200, NULL, NULL, hi, NULL);
    SetForegroundWindow(h);
    SetFocus(h);
    MSG m;
    while (PeekMessageW(&m, h, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
    INPUT in[6]; zero(in, sizeof in);
    WORD keys[6] = { VK_MENU, 'F', 'F', VK_MENU, 'G', 'G' };
    DWORD fl[6] = { 0, 0, KEYEVENTF_KEYUP, KEYEVENTF_KEYUP, 0, KEYEVENTF_KEYUP };
    for (int i = 0; i < 6; i++) { in[i].type = INPUT_KEYBOARD; in[i].ki.wVk = keys[i]; in[i].ki.dwFlags = fl[i]; }
    SendInput(6, in, sizeof(INPUT));
    UINT f_down = 0, g_down = 0;
    while (PeekMessageW(&m, h, WM_KEYFIRST, WM_KEYLAST, PM_REMOVE)) {
        if (m.wParam == 'F' && (m.message == WM_KEYDOWN || m.message == WM_SYSKEYDOWN)) f_down = m.message;
        if (m.wParam == 'G' && (m.message == WM_KEYDOWN || m.message == WM_SYSKEYDOWN)) g_down = m.message;
    }
    check_num("sendinput_alt_chord_is_syskey", f_down == WM_SYSKEYDOWN && g_down == WM_KEYDOWN, (unsigned long long)f_down);

    /* X button 2 pressed over the caption */
    RECT wr; GetWindowRect(h, &wr);
    SetCursorPos(wr.left + 60, wr.top + 8);
    while (PeekMessageW(&m, h, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
    mouse_event(MOUSEEVENTF_XDOWN, 0, 0, XBUTTON2, 0);
    WPARAM xw = 0; BOOL nc = FALSE;
    while (PeekMessageW(&m, h, 0, 0, PM_REMOVE)) if (m.message == WM_NCXBUTTONDOWN) { nc = TRUE; xw = m.wParam; }
    mouse_event(MOUSEEVENTF_XUP, 0, 0, XBUTTON2, 0);
    while (PeekMessageW(&m, h, 0, 0, PM_REMOVE)) {}
    check_num("nc_xbutton_identity", nc && LOWORD(xw) == HTCAPTION && HIWORD(xw) == XBUTTON2, (unsigned long long)xw);

    WNDCLASSW wc; zero(&wc, sizeof wc);
    wc.lpfnWndProc = pop_proc; wc.hInstance = hi; wc.lpszClassName = L"RtPopDecline";
    RegisterClassW(&wc);
    HWND pop = CreateWindowExW(0, L"RtPopDecline", L"pop", WS_POPUP | WS_VISIBLE, 0, 0, 50, 50, h, NULL, hi, NULL);
    ShowOwnedPopups(h, FALSE);
    BOOL stayed = IsWindowVisible(pop);
    ShowWindow(pop, SW_HIDE);
    ShowOwnedPopups(h, TRUE);
    check_num("owned_popup_declined_close", stayed && !IsWindowVisible(pop) && g_pop_opening == 0, (unsigned long long)g_pop_opening);
    DestroyWindow(pop);
    DestroyWindow(h);
}

/* DDE string handles belong to the instance that made them: another instance can't free one,
   and DdeUninitialize frees the instance's own. */
static HDDEDATA CALLBACK dde_cb(UINT t, UINT f, HCONV c, HSZ a, HSZ b, HDDEDATA d, ULONG_PTR x, ULONG_PTR y) {
    (void)t; (void)f; (void)c; (void)a; (void)b; (void)d; (void)x; (void)y;
    return NULL;
}
static void dde_strings(void) {
    DWORD ia = 0, ib = 0;
    DdeInitializeW(&ia, dde_cb, APPCMD_CLIENTONLY, 0);
    DdeInitializeW(&ib, dde_cb, APPCMD_CLIENTONLY, 0);
    HSZ h = DdeCreateStringHandleW(ia, L"topic", CP_WINUNICODE);
    BOOL by_other = DdeFreeStringHandle(ib, h);
    BOOL by_owner = DdeFreeStringHandle(ia, h);
    check_num("dde_free_needs_owner", h && !by_other && by_owner, (unsigned long long)(by_other * 2 + by_owner));
    HSZ h2 = DdeCreateStringHandleW(ia, L"left", CP_WINUNICODE);
    DdeUninitialize(ia);
    check("dde_uninit_frees_strings", h2 && !DdeFreeStringHandle(ia, h2));
    DdeUninitialize(ib);
}

/* MsgWaitForMultipleObjects takes at most 63 handles: the queue needs the 64th slot. */
static void msg_wait_limit(void) {
    HANDLE ev = CreateEventW(NULL, TRUE, TRUE, NULL);
    HANDLE hs[64];
    for (int i = 0; i < 64; i++) hs[i] = ev;
    SetLastError(0);
    DWORD r64 = MsgWaitForMultipleObjects(64, hs, FALSE, 0, QS_ALLINPUT);
    DWORD e64 = GetLastError();
    DWORD r63 = MsgWaitForMultipleObjects(63, hs, FALSE, 0, QS_ALLINPUT);
    DWORD r64ex = MsgWaitForMultipleObjectsEx(64, hs, 0, QS_ALLINPUT, 0);
    check_num("msg_wait_64_handles_fails", r64 == WAIT_FAILED && e64 == ERROR_INVALID_PARAMETER && r64ex == WAIT_FAILED, (unsigned long long)r64);
    check_num("msg_wait_63_handles", r63 == WAIT_OBJECT_0, (unsigned long long)r63);
    CloseHandle(ev);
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
static WORD g_tmpl[64] __attribute__((aligned(4)));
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

/* A custom control in a dialog template: what its creation messages carry. */
static WCHAR g_cc_class[16], g_cc_title[16];
static int g_cc_creates, g_cc_data;
static LRESULT CALLBACK cc_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_NCCREATE || m == WM_CREATE) {
        CREATESTRUCTW *cs = (CREATESTRUCTW *)l;
        g_cc_creates++;
        if (cs->lpszClass && !IS_INTRESOURCE(cs->lpszClass)) { int i = 0; for (; i < 15 && cs->lpszClass[i]; i++) g_cc_class[i] = cs->lpszClass[i]; g_cc_class[i] = 0; }
        if (cs->lpszName) { int i = 0; for (; i < 15 && cs->lpszName[i]; i++) g_cc_title[i] = cs->lpszName[i]; g_cc_title[i] = 0; }
        if (m == WM_CREATE && cs->lpCreateParams) g_cc_data = 1;
    }
    return DefWindowProcW(h, m, w, l);
}
/* Two controls; the first has 4 bytes of creation data, whose size word (6) counts itself, and
   the second starts right after them, on a DWORD boundary. */
static const DLGTEMPLATE *custom_dialog(void) {
    zero(g_tmpl, sizeof g_tmpl);
    DLGTEMPLATE *t = (DLGTEMPLATE *)g_tmpl;
    t->style = WS_POPUP;
    t->cdit = 2;
    t->cx = 100; t->cy = 50;
    WORD *p = (WORD *)(t + 1);
    *p++ = 0; *p++ = 0; *p++ = 0; /* menu, class, title */
    p = (WORD *)(((ULONG_PTR)p + 3) & ~(ULONG_PTR)3);
    DLGITEMTEMPLATE *it = (DLGITEMTEMPLATE *)p;
    it->style = WS_CHILD | WS_VISIBLE; it->x = 1; it->y = 1; it->cx = 20; it->cy = 10; it->id = 7;
    p = (WORD *)(it + 1);
    for (const WCHAR *c = L"RtCustomCtl"; *c; c++) *p++ = *c;
    *p++ = 0;
    for (const WCHAR *c = L"Hi!"; *c; c++) *p++ = *c;
    *p++ = 0;
    /* the size word is at byte 74, so the data ends at 80, a DWORD boundary */
    *p++ = 6; *p++ = 0x1111; *p++ = 0x2222;
    it = (DLGITEMTEMPLATE *)p;
    it->style = WS_CHILD | WS_VISIBLE; it->x = 1; it->y = 20; it->cx = 20; it->cy = 10; it->id = 8;
    p = (WORD *)(it + 1);
    *p++ = 0xFFFF; *p++ = 0x0082; /* Static */
    *p++ = 0; /* title */
    *p++ = 0; /* creation data */
    return t;
}

/* DM_SETDEFID when the old default button's BM_SETSTYLE destroys the dialog. */
static WNDPROC g_btn_proc;
static LRESULT CALLBACK killer_button(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == BM_SETSTYLE) { DestroyWindow(GetParent(h)); return 0; }
    return CallWindowProcW(g_btn_proc, h, m, w, l);
}

static void dialogs(void) {
    SetLastError(0);
    HWND d = CreateDialogIndirectParamW(GetModuleHandleW(NULL), bad_dialog(0), NULL, dlg_proc, 0);
    check("dialog_missing_control_fails", d == NULL);
    HWND d2 = CreateDialogIndirectParamW(GetModuleHandleW(NULL), bad_dialog(DS_NOFAILCREATE), NULL, dlg_proc, 0);
    check("dialog_nofailcreate", d2 != NULL);
    if (d2) DestroyWindow(d2);

    WNDCLASSW wc; zero(&wc, sizeof wc);
    wc.lpfnWndProc = cc_proc; wc.hInstance = GetModuleHandleW(NULL); wc.lpszClassName = L"RtCustomCtl";
    RegisterClassW(&wc);
    HWND d3 = CreateDialogIndirectParamW(GetModuleHandleW(NULL), custom_dialog(), NULL, dlg_proc, 0);
    check_num("dialog_control_create_names", d3 && g_cc_creates == 2 && wseq(g_cc_class, L"RtCustomCtl") && wseq(g_cc_title, L"Hi!") && g_cc_data, (unsigned long long)g_cc_creates);
    check("dialog_creation_data_size", d3 && GetDlgItem(d3, 7) && GetDlgItem(d3, 8));
    if (d3) DestroyWindow(d3);

    HWND d4 = CreateDialogIndirectParamW(GetModuleHandleW(NULL), custom_dialog(), NULL, dlg_proc, 0);
    HWND def = d4 ? CreateWindowExW(0, L"Button", L"OK", WS_CHILD | BS_DEFPUSHBUTTON, 0, 0, 20, 10, d4, (HMENU)(INT_PTR)9, GetModuleHandleW(NULL), NULL) : NULL;
    if (def) {
        SendMessageW(d4, DM_SETDEFID, 9, 0);
        g_btn_proc = (WNDPROC)SetWindowLongPtrW(def, GWLP_WNDPROC, (LONG_PTR)killer_button);
        LRESULT r = SendMessageW(d4, DM_SETDEFID, 7, 0);
        check_num("setdefid_after_dialog_destroyed", !IsWindow(d4) && r == 0, (unsigned long long)r);
    } else check("setdefid_after_dialog_destroyed", 0);
}

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    g_main_tid = GetCurrentThreadId();
    cross_thread();
    wait_message();
    wait_message_sent();
    hidden_caret();
    queue_status();
    msg_wait_new_input();
    msg_wait_all_apc();
    scroll_tracking();
    paint_without_dc();
    listbox_edges();
    edit_edges();
    menu_edges();
    msgbox_help();
    clipboard_edges();
    scroll_edges();
    radio_group();
    input_edges();
    dde_strings();
    msg_wait_limit();
    timers();
    dialogs();
    destroy_veto();
    long_class_names();
    quit_filter();
    finish("gui_queue");
}
