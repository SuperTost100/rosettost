/* The multiple-document interface through its messages: an MDICLIENT made from a
   CLIENTCREATESTRUCT, children from WM_MDICREATE, CreateMDIWindow and CreateWindowEx with
   WS_EX_MDICHILD, the activation messages in Windows' order, WM_MDIGETACTIVE and its maximized
   flag, WM_MDINEXT, maximize and restore, the frame title while a child is maximized, the
   window menu, DefFrameProc's WM_COMMAND and WM_SIZE, TranslateMDISysAccel, WM_MDIDESTROY,
   tiling both ways and WM_CLOSE; and a child that joins its parent's child list only after
   WM_NCCREATE, which MFC's MDI frames rely on. Then the cases around those: a callback that
   activates another document mid-activation, a disabled Close item and Ctrl+F4, minimizing the
   active document, documents created minimized or hidden, hiding the active one, the window
   menu after the app adds to it, and a document's own title bar (layout, hit codes, colors,
   dragging, sizing, its buttons, and the other messages and WM_QUIT during a press). Runs
   headless (ROSETTOST_HEADLESS_GUI=1), built for x86-64 and for 32-bit x86. */
#include "glue_common.h"

#define FIRST_CHILD 50000
#define IDM_TILE 100

static HWND g_frame, g_client, g_client2;
static HMENU g_winmenu;
static char g_log[1024];
static int g_loglen;
static LONG_PTR g_create_param;
static int g_create_x;
static DWORD g_create_style;
static WPARAM g_last_syscmd;
/* WM_NCACTIVATE(TRUE) on the document lettered g_redirect_from activates g_redirect_to, once */
static char g_redirect_from;
static HWND g_redirect_to;
static int g_keyups;
static UINT g_child_cmd;
static HWND g_child_cmd_hwnd;

static void logs(const char *s) { while (*s && g_loglen < (int)sizeof(g_log) - 1) g_log[g_loglen++] = *s++; g_log[g_loglen] = 0; }
static void logc(char c) { char b[2] = { c, 0 }; logs(b); }
static void log_reset(void) { g_loglen = 0; g_log[0] = 0; }
static char letter(HWND h) { return h ? (char)GetWindowLongPtrW(h, GWLP_USERDATA) : '0'; }
/* Prints the log when the check fails. */
static void check_log(const char *name, const char *want) {
    int ok = seq(g_log, want);
    check(name, ok);
    if (!ok) { put("  got  "); put(g_log); put("\n  want "); put(want); put("\n"); }
}

/* Whether `h` is in its parent's list of children yet. */
static int listed(HWND h) {
    for (HWND c = GetWindow(GetParent(h), GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) if (c == h) return 1;
    return 0;
}
static int g_listed_nccreate = -1, g_listed_create = -1;

static LRESULT CALLBACK child_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_NCCREATE: {
        g_listed_nccreate = listed(h);
        /* lpCreateParams is an MDICREATESTRUCT whose lParam is the creation parameter */
        MDICREATESTRUCTW *mcs = (MDICREATESTRUCTW *)((CREATESTRUCTW *)l)->lpCreateParams;
        SetWindowLongPtrW(h, GWLP_USERDATA, mcs ? mcs->lParam : '?');
        break;
    }
    case WM_CREATE: {
        g_listed_create = listed(h);
        MDICREATESTRUCTW *mcs = (MDICREATESTRUCTW *)((CREATESTRUCTW *)l)->lpCreateParams;
        g_create_param = mcs ? mcs->lParam : -1;
        g_create_x = mcs ? mcs->x : 0;
        g_create_style = mcs ? mcs->style : 0;
        break;
    }
    case WM_CHILDACTIVATE: logc(letter(h)); logs(":ca "); break;
    case WM_NCACTIVATE:
        logc(letter(h)); logs(w ? ":nc1 " : ":nc0 ");
        if (w && letter(h) == g_redirect_from && g_redirect_to) {
            HWND to = g_redirect_to;
            g_redirect_to = NULL;
            SendMessageW(GetParent(h), WM_MDIACTIVATE, (WPARAM)to, 0);
        }
        break;
    case WM_SYSCOMMAND: g_last_syscmd = w; break;
    case WM_KEYUP: g_keyups++; break;
    case WM_SETFOCUS: logc(letter(h)); logs(":sf "); break;
    case WM_KILLFOCUS: logc(letter(h)); logs(":kf "); break;
    case WM_MDIACTIVATE: logc(letter(h)); logs(":ma("); logc(letter((HWND)w)); logc(letter((HWND)l)); logs(") "); break;
    case WM_COMMAND: g_child_cmd = LOWORD(w); g_child_cmd_hwnd = h; return 0;
    }
    return DefMDIChildProcW(h, m, w, l);
}

static LRESULT CALLBACK frame_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    return DefFrameProcW(h, g_client, m, w, l);
}
static LRESULT CALLBACK frame2_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    return DefFrameProcW(h, g_client2, m, w, l);
}
/* A child that changes its z-order from WM_NCCREATE, before it is in its parent's list. */
static LRESULT CALLBACK zorder_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_NCCREATE) SetWindowPos(h, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    return DefWindowProcW(h, m, w, l);
}
/* Children of `p`, stopping at 100 so a list that loops ends. */
static int count_children(HWND p) {
    int n = 0;
    for (HWND c = GetWindow(p, GW_CHILD); c && n < 100; c = GetWindow(c, GW_HWNDNEXT)) n++;
    return n;
}

static HWND active(BOOL *maximized) {
    BOOL z = 77;
    HWND a = (HWND)SendMessageW(g_client, WM_MDIGETACTIVE, 0, (LPARAM)&z);
    if (maximized) *maximized = z;
    return a;
}
static int title_is(HWND h, const WCHAR *want) {
    WCHAR t[128];
    GetWindowTextW(h, t, 128);
    return wseq(t, want);
}
static int menu_text_is(UINT id, const WCHAR *want) {
    WCHAR t[128];
    t[0] = 0;
    GetMenuStringW(g_winmenu, id, t, 128, MF_BYCOMMAND);
    return wseq(t, want);
}
static int menu_text_in(HMENU m, UINT id, const WCHAR *want) {
    WCHAR t[128];
    t[0] = 0;
    GetMenuStringW(m, id, t, 128, MF_BYCOMMAND);
    return wseq(t, want);
}
static int separators(HMENU m) {
    int n = 0;
    for (int i = 0; i < GetMenuItemCount(m); i++) if (GetMenuState(m, i, MF_BYPOSITION) & MF_SEPARATOR) n++;
    return n;
}
static HWND active2(void) { return (HWND)SendMessageW(g_client2, WM_MDIGETACTIVE, 0, 0); }
static LRESULT hit(HWND h, int x, int y) { return SendMessageW(h, WM_NCHITTEST, 0, MAKELPARAM(x, y)); }
/* The hit codes along the middle of `h`'s title bar from right to left, without HTCAPTION, and
   the screen x in the middle of each; `left` gets the code at the bar's left end. */
static int caption_scan(HWND h, LRESULT *codes, int *xs, int max, LRESULT *left) {
    RECT wr, cr;
    GetWindowRect(h, &wr); GetClientRect(h, &cr);
    int b = ((wr.right - wr.left) - cr.right) / 2, y = wr.top + b + GetSystemMetrics(SM_CYCAPTION) / 2;
    int n = 0, run = -1;
    LRESULT last = -1;
    for (int x = wr.right - b - 1; x >= wr.left + b; x--) {
        LRESULT c = hit(h, x, y);
        if (c != last) {
            if (last != HTCAPTION && last != -1 && n < max) { codes[n] = last; xs[n] = (run + x + 1) / 2; n++; }
            last = c; run = x;
        }
    }
    *left = last;
    return n;
}
/* Mouse messages the modal loop of a non-client press reads: each posted with the cursor at
   (x, y) in screen coordinates, the last one the button going up. */
static void post_drag(HWND h, int x, int y, int up_x, int up_y) {
    SetCursorPos(x, y);
    PostMessageW(h, WM_MOUSEMOVE, 0, 0);
    SetCursorPos(up_x, up_y);
    PostMessageW(h, WM_LBUTTONUP, 0, 0);
}
static int checked(UINT id) { return (GetMenuState(g_winmenu, id, MF_BYCOMMAND) & MF_CHECKED) != 0; }
static RECT client_rect(HWND h) { RECT r; GetClientRect(h, &r); return r; }
/* The window rectangle of a child in its parent's client coordinates. */
static RECT child_rect(HWND h) {
    RECT r; GetWindowRect(h, &r);
    MapWindowPoints(NULL, GetParent(h), (POINT *)&r, 2);
    return r;
}
static int same_size(RECT a, RECT b) { return a.right - a.left == b.right - b.left && a.bottom - a.top == b.bottom - b.top; }
static void keys(int ctrl, int shift) {
    BYTE k[256];
    zero(k, sizeof k);
    if (ctrl) k[VK_CONTROL] = k[VK_LCONTROL] = 0x80;
    if (shift) k[VK_SHIFT] = k[VK_LSHIFT] = 0x80;
    SetKeyboardState(k);
}
static BOOL key(UINT msg, WPARAM vk) {
    MSG m;
    zero(&m, sizeof m);
    m.hwnd = active(NULL); m.message = msg; m.wParam = vk; m.lParam = 1;
    return TranslateMDISysAccel(g_client, &m);
}

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    HINSTANCE inst = GetModuleHandleW(NULL);
    WNDCLASSW wc;
    zero(&wc, sizeof wc);
    wc.lpfnWndProc = frame_proc; wc.hInstance = inst; wc.lpszClassName = L"RtMdiFrame";
    RegisterClassW(&wc);
    wc.lpfnWndProc = child_proc; wc.lpszClassName = L"RtMdiChild";
    RegisterClassW(&wc);
    wc.lpfnWndProc = frame2_proc; wc.lpszClassName = L"RtMdiFrame2";
    RegisterClassW(&wc);
    wc.lpfnWndProc = zorder_proc; wc.lpszClassName = L"RtZOrderChild";
    RegisterClassW(&wc);

    /* a child that calls SetWindowPos with a z-order from WM_NCCREATE joins the list once */
    HWND zp = CreateWindowExW(0, L"STATIC", NULL, WS_POPUP, 0, 0, 100, 100, NULL, NULL, inst, NULL);
    CreateWindowExW(0, L"STATIC", NULL, WS_CHILD, 0, 0, 10, 10, zp, NULL, inst, NULL);
    HWND zc = CreateWindowExW(0, L"RtZOrderChild", NULL, WS_CHILD, 0, 0, 10, 10, zp, NULL, inst, NULL);
    check("nccreate_zorder_linked_once", zc && GetWindow(zc, GW_HWNDNEXT) != zc && count_children(zp) == 2);
    DestroyWindow(zp);

    HMENU bar = CreateMenu();
    g_winmenu = CreatePopupMenu();
    AppendMenuW(g_winmenu, MF_STRING, IDM_TILE, L"&Tile");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)g_winmenu, L"&Window");
    g_frame = CreateWindowExW(0, L"RtMdiFrame", L"Frame", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, 20, 20, 640, 480, NULL, bar, inst, NULL);
    check("frame_created", g_frame != NULL);

    /* the client: window menu and first child ID from the CLIENTCREATESTRUCT */
    CLIENTCREATESTRUCT ccs;
    ccs.hWindowMenu = g_winmenu; ccs.idFirstChild = FIRST_CHILD;
    g_client = CreateWindowExW(WS_EX_CLIENTEDGE, L"MDICLIENT", NULL, WS_CHILD | WS_CLIPCHILDREN | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL,
                               0, 0, 0, 0, g_frame, (HMENU)0xCAC, inst, &ccs);
    check("client_created", g_client != NULL);
    WCHAR cls[32];
    GetClassNameW(g_client, cls, 32);
    check("client_class_name", wseq(cls, L"MDIClient"));
    check("client_ansi_class", CreateWindowExA(0, "mdiclient", NULL, WS_CHILD, 0, 0, 0, 0, g_frame, NULL, inst, &ccs) != NULL);
    check("no_active_child", active(NULL) == NULL);

    /* showing the frame sizes the client to the frame's client area (DefFrameProc's WM_SIZE)
       and the focus passes on to the client (DefFrameProc's WM_SETFOCUS) */
    ShowWindow(g_frame, SW_SHOW);
    RECT fr = client_rect(g_frame), cr = child_rect(g_client);
    check("frame_size_fills_client", cr.left == 0 && cr.top == 0 && cr.right == fr.right && cr.bottom == fr.bottom);
    check("frame_focus_to_client", GetFocus() == g_client);

    /* child A through WM_MDICREATE */
    MDICREATESTRUCTW mcs;
    zero(&mcs, sizeof mcs);
    mcs.szClass = L"RtMdiChild"; mcs.szTitle = L"Alpha"; mcs.hOwner = inst;
    mcs.x = mcs.y = mcs.cx = mcs.cy = CW_USEDEFAULT;
    mcs.style = 0; mcs.lParam = 'A';
    log_reset();
    HWND a = (HWND)SendMessageW(g_client, WM_MDICREATE, 0, (LPARAM)&mcs);
    check("mdicreate", a != NULL);
    check("mdicreate_param", g_create_param == 'A');
    /* WM_CREATE sees the MDICREATESTRUCT as the caller filled it in */
    check("mdicreate_struct_as_requested", g_create_x == (int)CW_USEDEFAULT && g_create_style == 0);
    /* a child joins its parent's child list after WM_NCCREATE, before WM_CREATE */
    check("child_listed_after_nccreate", g_listed_nccreate == 0 && g_listed_create == 1);
    check("child_id_first", GetWindowLongPtrW(a, GWLP_ID) == FIRST_CHILD);
    check("child_exstyle_mdichild", (GetWindowLongW(a, GWL_EXSTYLE) & WS_EX_MDICHILD) != 0);
    check("child_visible_overlapped", (GetWindowLongW(a, GWL_STYLE) & (WS_VISIBLE | WS_CHILD | WS_CAPTION | WS_THICKFRAME)) == (WS_VISIBLE | WS_CHILD | WS_CAPTION | WS_THICKFRAME));
    check("child_parent_is_client", GetParent(a) == g_client);
    check_log("first_activation_order", "A:ca A:nc1 A:sf A:ma(0A) ");
    BOOL z = 5;
    check("getactive_first", active(&z) == a && z == FALSE);
    check("focus_on_active_child", GetFocus() == a);
    check("menu_lists_first", GetMenuItemCount(g_winmenu) == 3 && menu_text_is(FIRST_CHILD, L"&1 Alpha") && checked(FIRST_CHILD));

    /* child B through CreateMDIWindow: A is deactivated first, then B activated */
    log_reset();
    HWND b = CreateMDIWindowW(L"RtMdiChild", L"Beta", 0, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, g_client, inst, 'B');
    check("create_mdi_window", b != NULL && g_create_param == 'B');
    check("child_id_second", GetWindowLongPtrW(b, GWLP_ID) == FIRST_CHILD + 1);
    check_log("switch_activation_order", "B:ca A:nc0 A:ma(AB) B:nc1 A:kf B:sf B:ma(AB) ");
    check("getactive_second", active(NULL) == b);
    check("menu_check_moves", menu_text_is(FIRST_CHILD + 1, L"&2 Beta") && checked(FIRST_CHILD + 1) && !checked(FIRST_CHILD));
    RECT ra = child_rect(a), rb = child_rect(b);
    check("default_positions_cascade", rb.left > ra.left && rb.top > ra.top);

    /* child C through CreateWindowEx with WS_EX_MDICHILD */
    HWND c = CreateWindowExW(WS_EX_MDICHILD, L"RtMdiChild", L"Gamma", 0, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
                             g_client, NULL, inst, (LPVOID)'C');
    check("createwindow_mdichild", c != NULL && g_create_param == 'C' && GetWindowLongPtrW(c, GWLP_ID) == FIRST_CHILD + 2);
    check("getactive_third", active(NULL) == c);
    check("menu_three_children", GetMenuItemCount(g_winmenu) == 5 && menu_text_is(FIRST_CHILD + 2, L"&3 Gamma"));

    /* WM_MDINEXT: forward goes to the next child down the z-order (C B A) and sends the old
       one to the back (B A C); backward takes the bottom one (C) */
    SendMessageW(g_client, WM_MDINEXT, 0, 0);
    check("mdinext_forward", active(NULL) == b);
    check("mdinext_sends_old_back", GetWindow(c, GW_HWNDNEXT) == NULL);
    SendMessageW(g_client, WM_MDINEXT, 0, 1);
    check("mdinext_backward", active(NULL) == c);
    SendMessageW(g_client, WM_MDIACTIVATE, (WPARAM)a, 0);
    check("mdiactivate", active(NULL) == a && GetWindow(g_client, GW_CHILD) == a);
    /* B's WM_NCACTIVATE(TRUE) activates C: C stays active and focused, B is activated once */
    g_redirect_from = 'B'; g_redirect_to = c;
    log_reset();
    SendMessageW(g_client, WM_MDIACTIVATE, (WPARAM)b, 0);
    g_redirect_from = 0;
    check("activation_switched_by_callback", active(NULL) == c && GetFocus() == c && contains(g_log, "B:nc1 ") && !contains(g_log, "B:sf "));
    if (active(NULL) != c) put(g_log), put("\n");
    SendMessageW(g_client, WM_MDIACTIVATE, (WPARAM)a, 0);

    /* maximize: the flag, the child's client area is the client's, the frame title */
    check("title_plain", title_is(g_frame, L"Frame"));
    SendMessageW(g_client, WM_MDIMAXIMIZE, (WPARAM)a, 0);
    z = FALSE;
    check("maximize_flag", active(&z) == a && z == TRUE && IsZoomed(a));
    check("maximized_fills_client", same_size(client_rect(a), client_rect(g_client)));
    check("maximized_title", title_is(g_frame, L"Frame - [Alpha]"));
    /* another child becomes active maximized, the old one is restored */
    SendMessageW(g_client, WM_MDIACTIVATE, (WPARAM)b, 0);
    check("maximize_carries_over", active(&z) == b && z && IsZoomed(b) && !IsZoomed(a));
    check("carried_title", title_is(g_frame, L"Frame - [Beta]"));
    check("restored_size_back", same_size(child_rect(a), ra));
    SetWindowTextW(b, L"Beta2");
    check("child_title_updates_frame", title_is(g_frame, L"Frame - [Beta2]"));
    check("child_title_updates_menu", menu_text_is(FIRST_CHILD + 1, L"&2 Beta2"));
    SetWindowTextW(g_frame, L"Frame2");
    check("frame_title_keeps_child", title_is(g_frame, L"Frame2 - [Beta2]"));

    /* DefFrameProc's WM_COMMAND: a window-menu ID activates that child; a system command
       goes to the maximized child; other commands stay with the frame */
    SendMessageW(g_frame, WM_COMMAND, FIRST_CHILD + 2, 0);
    check("command_activates_child", active(&z) == c && z && IsZoomed(c));
    SendMessageW(g_frame, WM_COMMAND, SC_RESTORE, 0);
    check("command_syscommand_to_child", active(&z) == c && !z && !IsZoomed(c));
    check("restored_title", title_is(g_frame, L"Frame2"));
    g_child_cmd = 0;
    SendMessageW(g_frame, WM_COMMAND, 4242, 0);
    check("command_other_not_forwarded", g_child_cmd == 0);
    SendMessageW(g_client, WM_MDIMAXIMIZE, (WPARAM)c, 0);
    SendMessageW(g_client, WM_MDIRESTORE, (WPARAM)c, 0);
    check("mdirestore", !IsZoomed(c) && title_is(g_frame, L"Frame2"));

    /* DefFrameProc's WM_SIZE moves the client; a maximized child follows the client */
    SendMessageW(g_client, WM_MDIMAXIMIZE, (WPARAM)c, 0);
    SendMessageW(g_frame, WM_SIZE, SIZE_RESTORED, MAKELPARAM(400, 300));
    cr = child_rect(g_client);
    check("frame_wm_size_moves_client", cr.left == 0 && cr.top == 0 && cr.right == 400 && cr.bottom == 300);
    check("maximized_follows_client", same_size(client_rect(c), client_rect(g_client)));

    /* TranslateMDISysAccel: only key-down with Ctrl and without Alt */
    keys(0, 0);
    check("accel_needs_ctrl", !key(WM_KEYDOWN, VK_F4));
    keys(1, 0);
    check("accel_needs_keydown", !key(WM_KEYUP, VK_F4));
    check("accel_other_key", !key(WM_KEYDOWN, 'A'));
    HWND before = active(NULL);
    check("accel_ctrl_f6", key(WM_KEYDOWN, VK_F6) && active(NULL) != before && active(NULL) != NULL);
    keys(1, 1);
    check("accel_ctrl_shift_f6", key(WM_KEYDOWN, VK_F6) && active(NULL) == before);
    keys(1, 0);
    /* not while the document's system menu has Close disabled */
    HWND closing = active(NULL);
    EnableMenuItem(GetSystemMenu(closing, FALSE), SC_CLOSE, MF_BYCOMMAND | MF_GRAYED);
    check("accel_ctrl_f4_close_disabled", !key(WM_KEYDOWN, VK_F4) && IsWindow(closing));
    EnableMenuItem(GetSystemMenu(closing, FALSE), SC_CLOSE, MF_BYCOMMAND | MF_ENABLED);
    check("accel_ctrl_f4", key(WM_KEYDOWN, VK_F4));
    check("ctrl_f4_destroys_active", !IsWindow(c) && active(NULL) != NULL && active(NULL) != c);
    keys(0, 0);
    check("menu_after_close", GetMenuItemCount(g_winmenu) == 4 && menu_text_is(FIRST_CHILD, L"&1 Alpha") && menu_text_is(FIRST_CHILD + 1, L"&2 Beta2"));
    check("maximized_kept_after_close", IsZoomed(active(NULL)));

    /* WM_MDIDESTROY: the next child is active, IDs and the menu close the gap */
    SendMessageW(g_client, WM_MDIRESTORE, (WPARAM)active(NULL), 0);
    SendMessageW(g_client, WM_MDIACTIVATE, (WPARAM)a, 0);
    log_reset();
    SendMessageW(g_client, WM_MDIDESTROY, (WPARAM)a, 0);
    check("mdidestroy", !IsWindow(a) && active(NULL) == b);
    /* the closing document is deactivated, and the next one hears which one it replaces */
    check_log("destroy_activation_order", "A:nc0 A:ma(AB) B:nc1 A:kf B:sf B:ma(AB) ");
    check("ids_renumbered", GetWindowLongPtrW(b, GWLP_ID) == FIRST_CHILD);
    check("menu_after_destroy", GetMenuItemCount(g_winmenu) == 3 && menu_text_is(FIRST_CHILD, L"&1 Beta2") && checked(FIRST_CHILD));

    /* tiling two children puts them side by side over the whole client area */
    HWND d = CreateMDIWindowW(L"RtMdiChild", L"Delta", 0, 0, 0, 50, 50, g_client, inst, 'D');
    check("tile", SendMessageW(g_client, WM_MDITILE, MDITILE_VERTICAL, 0) != 0);
    RECT t1 = child_rect(b), t2 = child_rect(d), all = client_rect(g_client);
    RECT x;
    check("tile_side_by_side", !IntersectRect(&x, &t1, &t2) && t1.top == 0 && t2.top == 0 &&
          (t1.right - t1.left) + (t2.right - t2.left) == all.right && t1.bottom == all.bottom);
    check("tile_horizontal", SendMessageW(g_client, WM_MDITILE, MDITILE_HORIZONTAL, 0) != 0);
    t1 = child_rect(b); t2 = child_rect(d);
    check("tile_stacked", !IntersectRect(&x, &t1, &t2) && t1.left == 0 && t2.left == 0 &&
          (t1.bottom - t1.top) + (t2.bottom - t2.top) == all.bottom && t1.right == all.right);
    check("cascade", SendMessageW(g_client, WM_MDICASCADE, 0, 0) != 0);
    t1 = child_rect(b); t2 = child_rect(d);
    check("cascade_staggers", t1.left != t2.left && t1.top != t2.top);

    /* minimizing the active document activates the next one that isn't minimized */
    SendMessageW(g_client, WM_MDIACTIVATE, (WPARAM)d, 0);
    ShowWindow(d, SW_MINIMIZE);
    check("minimize_active_hands_on", IsIconic(d) && active(NULL) == b && GetFocus() == b);
    SendMessageW(g_client, WM_MDIRESTORE, (WPARAM)d, 0);
    check("restore_minimized", !IsIconic(d) && same_size(child_rect(d), t2));

    /* WM_MDISETMENU: the children move to the new window menu */
    HMENU bar2 = CreateMenu(), win2 = CreatePopupMenu();
    AppendMenuW(bar2, MF_POPUP, (UINT_PTR)win2, L"&Windows");
    HMENU old = (HMENU)SendMessageW(g_client, WM_MDISETMENU, (WPARAM)bar2, (LPARAM)win2);
    check("setmenu_returns_old", old == bar);
    check("setmenu_frame_menu", GetMenu(g_frame) == bar2);
    check("setmenu_items_moved", GetMenuItemCount(g_winmenu) == 1 && GetMenuItemCount(win2) == 3);
    check("refreshmenu_returns_frame_menu", (HMENU)SendMessageW(g_client, WM_MDIREFRESHMENU, 0, 0) == bar2);

    /* DefMDIChildProc's WM_CLOSE destroys the child through WM_MDIDESTROY */
    SendMessageW(d, WM_CLOSE, 0, 0);
    check("close_destroys_child", !IsWindow(d) && active(NULL) == b && GetMenuItemCount(win2) == 2);

    DestroyWindow(g_frame);
    check("frame_destroyed", !IsWindow(g_client) && !IsWindow(b) && !IsWindow(d));

    /* A client with MDIS_ALLCHILDSTYLES, where documents can be hidden: the window menu lists
       the visible ones and follows their visibility */
    HMENU win3 = CreatePopupMenu();
    AppendMenuW(win3, MF_STRING, IDM_TILE, L"&Tile");
    HWND frame2 = CreateWindowExW(0, L"RtMdiFrame2", L"Frame", WS_OVERLAPPEDWINDOW, 40, 40, 520, 420, NULL, NULL, inst, NULL);
    ccs.hWindowMenu = win3; ccs.idFirstChild = FIRST_CHILD;
    g_client2 = CreateWindowExW(0, L"MDICLIENT", NULL, WS_CHILD | WS_VISIBLE | MDIS_ALLCHILDSTYLES, 0, 0, 0, 0, frame2, NULL, inst, &ccs);
    ShowWindow(frame2, SW_SHOW);
    HWND p = CreateMDIWindowW(L"RtMdiChild", L"P", WS_VISIBLE | WS_OVERLAPPEDWINDOW, 0, 0, 200, 150, g_client2, inst, 'P');
    HWND q = CreateMDIWindowW(L"RtMdiChild", L"Q", WS_OVERLAPPEDWINDOW, 10, 10, 200, 150, g_client2, inst, 'Q');
    HWND r = CreateMDIWindowW(L"RtMdiChild", L"R", WS_VISIBLE | WS_OVERLAPPEDWINDOW, 40, 60, 200, 150, g_client2, inst, 'R');
    check("hidden_child_unlisted", p && q && r && GetMenuItemCount(win3) == 4 && GetMenuState(win3, FIRST_CHILD + 1, MF_BYCOMMAND) == (UINT)-1 &&
          menu_text_in(win3, FIRST_CHILD, L"&1 P") && menu_text_in(win3, FIRST_CHILD + 2, L"&2 R"));
    ShowWindow(q, SW_SHOWNA);
    check("shown_child_listed", GetMenuItemCount(win3) == 5 && menu_text_in(win3, FIRST_CHILD + 1, L"&2 Q") && menu_text_in(win3, FIRST_CHILD + 2, L"&3 R"));
    ShowWindow(q, SW_HIDE);
    check("hidden_again_unlisted", GetMenuItemCount(win3) == 4 && GetMenuState(win3, FIRST_CHILD + 1, MF_BYCOMMAND) == (UINT)-1);
    /* hiding the active document activates the next visible one, as SW_HIDE activates another window */
    SendMessageW(g_client2, WM_MDIACTIVATE, (WPARAM)p, 0);
    ShowWindow(p, SW_HIDE);
    check("hiding_active_hands_on", active2() == r);
    ShowWindow(p, SW_SHOWNA);
    /* a new document whose WM_NCACTIVATE(TRUE) activates another one leaves that one active */
    g_redirect_from = 'E'; g_redirect_to = p;
    HWND e = CreateMDIWindowW(L"RtMdiChild", L"E", WS_VISIBLE | WS_OVERLAPPEDWINDOW, 0, 0, 100, 100, g_client2, inst, 'E');
    g_redirect_from = 0;
    check("new_child_activation_switched_by_callback", e && active2() == p);
    SendMessageW(g_client2, WM_MDIDESTROY, (WPARAM)e, 0);
    SendMessageW(g_client2, WM_MDIACTIVATE, (WPARAM)r, 0);
    /* an item the app adds after the list: refreshing keeps one separator, before the documents */
    AppendMenuW(win3, MF_STRING, 4243, L"After");
    for (int i = 0; i < 3; i++) SendMessageW(g_client2, WM_MDIREFRESHMENU, 0, 0);
    check("refresh_keeps_one_separator", separators(win3) == 1 && GetMenuItemCount(win3) == 5 &&
          (GetMenuState(win3, 2, MF_BYPOSITION) & MF_SEPARATOR) && menu_text_in(win3, 4243, L"After") &&
          (GetMenuState(win3, 1, MF_BYPOSITION) & MF_SEPARATOR) == 0);

    /* a document created minimized is an icon at the bottom and leaves the active one active */
    HWND m = CreateMDIWindowW(L"RtMdiChild", L"M", WS_VISIBLE | WS_OVERLAPPEDWINDOW | WS_MINIMIZE, 0, 0, 200, 150, g_client2, inst, 'M');
    RECT mr = child_rect(m), c2 = client_rect(g_client2);
    check("created_minimized", m && IsIconic(m) && active2() == r && mr.bottom == c2.bottom && mr.bottom - mr.top < 150);
    SendMessageW(g_client2, WM_MDIDESTROY, (WPARAM)m, 0);
    /* a minimized document draws its title bar at the bottom from the message loop */
    HWND ic = CreateMDIWindowW(L"RtMdiChild", L"", WS_VISIBLE | WS_OVERLAPPEDWINDOW, 0, 0, 200, 150, g_client2, inst, 'I');
    ShowWindow(ic, SW_MINIMIZE);
    MSG pm;
    for (int i = 0; i < 1000 && PeekMessageW(&pm, NULL, 0, 0, PM_REMOVE); i++) DispatchMessageW(&pm);
    HDC icd = GetWindowDC(ic);
    COLORREF icc = GetPixel(icd, 40, 10);
    ReleaseDC(ic, icd);
    check_num("minimized_icon_paints", IsIconic(ic) && (icc == GetSysColor(COLOR_INACTIVECAPTION) || icc == GetSysColor(COLOR_ACTIVECAPTION)), icc);
    SendMessageW(g_client2, WM_MDIDESTROY, (WPARAM)ic, 0);

    /* A document's own title bar: SM_CYCAPTION tall, inside the borders, in the non-client
       area that GetClientRect and AdjustWindowRectEx leave out */
    RECT wr, cl;
    GetWindowRect(r, &wr); GetClientRect(r, &cl);
    int cap = GetSystemMetrics(SM_CYCAPTION), bw = ((wr.right - wr.left) - cl.right) / 2;
    check("child_caption_in_nonclient", bw > 0 && (wr.bottom - wr.top) - cl.bottom == 2 * bw + cap);
    RECT adj = { 0, 0, 100, 100 };
    AdjustWindowRectEx(&adj, (DWORD)GetWindowLongW(r, GWL_STYLE), FALSE, (DWORD)GetWindowLongW(r, GWL_EXSTYLE));
    check("adjust_child_caption", adj.right - adj.left == 100 + 2 * bw && adj.bottom - adj.top == 100 + 2 * bw + cap);
    /* hit codes: the buttons from the right, the caption, the sizing borders and corners */
    LRESULT codes[8], left = 0;
    int xs[8] = { 0 };
    int nb = caption_scan(r, codes, xs, 8, &left);
    check("caption_buttons_right_to_left", nb == 3 && codes[0] == HTCLOSE && codes[1] == HTMAXBUTTON && codes[2] == HTMINBUTTON && left == HTCAPTION);
    int mx = (wr.left + wr.right) / 2, my = (wr.top + wr.bottom) / 2, cy = wr.top + bw + cap / 2;
    check("child_sizing_borders", hit(r, wr.left, my) == HTLEFT && hit(r, wr.right - 1, my) == HTRIGHT && hit(r, mx, wr.top) == HTTOP &&
          hit(r, mx, wr.bottom - 1) == HTBOTTOM && hit(r, wr.left, wr.top) == HTTOPLEFT && hit(r, wr.right - 1, wr.bottom - 1) == HTBOTTOMRIGHT &&
          hit(r, mx, my) == HTCLIENT);
    /* colors: R is active, P is not; the bar's top-left corner holds no text */
    SendMessageW(r, WM_NCPAINT, 1, 0);
    SendMessageW(p, WM_NCPAINT, 1, 0);
    HDC dr = GetWindowDC(r), dp = GetWindowDC(p);
    int close_l = xs[0] - wr.left;
    while (close_l > 0 && hit(r, wr.left + close_l - 1, cy) == HTCLOSE) close_l--;
    check("caption_colors", GetPixel(dr, bw + 1, bw + 1) == GetSysColor(COLOR_ACTIVECAPTION) &&
          GetPixel(dp, bw + 1, bw + 1) == GetSysColor(COLOR_INACTIVECAPTION) &&
          GetPixel(dr, 1, (wr.bottom - wr.top) / 2) == GetSysColor(COLOR_ACTIVEBORDER) &&
          GetPixel(dr, close_l + 3, bw + 5) == GetSysColor(COLOR_BTNFACE));
    ReleaseDC(r, dr); ReleaseDC(p, dp);
    SendMessageW(g_client2, WM_MDIACTIVATE, (WPARAM)p, 0);
    SendMessageW(r, WM_NCPAINT, 1, 0);
    dr = GetWindowDC(r);
    check("caption_inactive_after_switch", GetPixel(dr, bw + 1, bw + 1) == GetSysColor(COLOR_INACTIVECAPTION));
    ReleaseDC(r, dr);

    /* dragging the caption moves the document and activates it (SC_MOVE | HTCAPTION) */
    RECT rbefore = child_rect(r);
    int ax = wr.left + bw + 6;
    post_drag(r, ax + 15, cy + 5, ax + 30, cy + 20);
    SendMessageW(r, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(ax, cy));
    RECT after = child_rect(r);
    check("caption_drag_moves", after.left == rbefore.left + 30 && after.top == rbefore.top + 20 && same_size(after, rbefore) &&
          active2() == r && g_last_syscmd == (SC_MOVE | HTCAPTION));
    /* dragging the bottom-right corner sizes it (SC_SIZE | WMSZ_BOTTOMRIGHT) */
    GetWindowRect(r, &wr);
    rbefore = child_rect(r);
    post_drag(r, wr.right + 10, wr.bottom + 5, wr.right - 1 + 25, wr.bottom - 1 + 15);
    SendMessageW(r, WM_NCLBUTTONDOWN, HTBOTTOMRIGHT, MAKELPARAM(wr.right - 1, wr.bottom - 1));
    after = child_rect(r);
    check("border_drag_sizes", after.left == rbefore.left && after.top == rbefore.top && after.right == rbefore.right + 25 &&
          after.bottom == rbefore.bottom + 15 && g_last_syscmd == (SC_SIZE | WMSZ_BOTTOMRIGHT));
    /* a button acts when the mouse goes up over it, not elsewhere */
    nb = caption_scan(r, codes, xs, 8, &left);
    GetWindowRect(r, &wr);
    cy = wr.top + bw + cap / 2;
    post_drag(r, xs[2], cy, xs[2], cy);
    SendMessageW(r, WM_NCLBUTTONDOWN, HTMINBUTTON, MAKELPARAM(xs[2], cy));
    check("min_button_minimizes", nb == 3 && IsIconic(r) && g_last_syscmd == SC_MINIMIZE && active2() == p);
    SendMessageW(g_client2, WM_MDIRESTORE, (WPARAM)r, 0);
    SendMessageW(r, WM_NCLBUTTONDBLCLK, HTCAPTION, MAKELPARAM(ax, cy));
    check("caption_double_click_maximizes", IsZoomed(r) && g_last_syscmd == SC_MAXIMIZE);
    SendMessageW(g_client2, WM_MDIRESTORE, (WPARAM)r, 0);
    nb = caption_scan(r, codes, xs, 8, &left);
    GetWindowRect(r, &wr);
    cy = wr.top + bw + cap / 2;
    g_last_syscmd = 0;
    post_drag(r, xs[0], cy, wr.left - 50, cy);
    SendMessageW(r, WM_NCLBUTTONDOWN, HTCLOSE, MAKELPARAM(xs[0], cy));
    check("close_button_released_outside", IsWindow(r) && g_last_syscmd == 0);
    post_drag(r, xs[0], cy, xs[0], cy);
    SendMessageW(r, WM_NCLBUTTONDOWN, HTCLOSE, MAKELPARAM(xs[0], cy));
    check("close_button_closes", !IsWindow(r));

    /* the modal loop of a title-bar press dispatches the messages it doesn't track */
    HWND k = CreateMDIWindowW(L"RtMdiChild", L"K", WS_VISIBLE | WS_OVERLAPPEDWINDOW, 20, 20, 200, 150, g_client2, inst, 'K');
    GetWindowRect(k, &wr);
    cy = wr.top + bw + cap / 2;
    ax = wr.left + bw + 6;
    g_keyups = 0;
    PostMessageW(k, WM_KEYUP, VK_SHIFT, 0);
    post_drag(k, ax + 5, cy, ax + 10, cy);
    SendMessageW(k, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(ax, cy));
    check("drag_dispatches_other_messages", g_keyups == 1 && GetCapture() == NULL);
    /* WM_QUIT ends the loop and stays queued for the outer message loop */
    PostMessageW(k, WM_MOUSEMOVE, 0, 0);
    PostQuitMessage(7);
    SendMessageW(k, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(ax, cy));
    MSG qm;
    check("quit_ends_drag_and_stays_queued", GetCapture() == NULL && PeekMessageW(&qm, NULL, WM_QUIT, WM_QUIT, PM_REMOVE) && qm.wParam == 7);

    DestroyWindow(frame2);
    finish("gui_mdi");
}
