/// Pure C conversion between Windows screen coordinates and AppKit frames. Kept separate from
/// [`GLUE_GUI_WINDOWING_C`] so a unit test can compile and run it on any host.
pub const GUI_COORDS_C: &str = r#"
/* Windows screen coordinates grow down from the top-left corner of the primary screen;
   AppKit's grow up from its bottom-left corner. `area` is the AppKit rectangle that the
   Windows coordinate space maps onto: the primary screen's visible frame, so Windows y = 0
   sits just below the menu bar. Rectangles are { x, y, w, h } with AppKit's bottom-left origin. */
typedef struct { double x, y, w, h; } RtGuiRect;

static int32_t rt_gui_round(double v) { return (int32_t)(v < 0 ? v - 0.5 : v + 0.5); }

/* Windows outer window rectangle (left, top, width, height) -> AppKit window frame. */
static RtGuiRect rt_gui_frame_from_win(RtGuiRect area, int32_t left, int32_t top, int32_t width, int32_t height) {
    RtGuiRect f;
    f.x = area.x + left;
    f.y = (area.y + area.h) - top - height;
    f.w = width;
    f.h = height;
    return f;
}

/* AppKit window frame -> Windows RECT { left, top, right, bottom }. */
static void rt_gui_win_rect_from_frame(RtGuiRect area, RtGuiRect f, int32_t rc[4]) {
    rc[0] = rt_gui_round(f.x - area.x);
    rc[1] = rt_gui_round((area.y + area.h) - (f.y + f.h));
    rc[2] = rc[0] + rt_gui_round(f.w);
    rc[3] = rc[1] + rt_gui_round(f.h);
}
"#;

pub const GLUE_GUI_WINDOWING_C: &str = r#"
#define RT_HANDLE_HWND_OFFSET  0x500000ULL
#define RT_HANDLE_GDI_OFFSET   0x600000ULL
#define RT_HANDLE_STOCK_OFFSET 0x680000ULL
#define RT_HANDLE_MENU_OFFSET  0x700000ULL
#define RT_MAX_WND_CLASSES 64
#define RT_MAX_WINDOWS     128
#define RT_MAX_GDI_OBJS    256
#define RT_MAX_MENUS       64
#define RT_MAX_MENU_ITEMS  64
#define RT_MAX_TIMERS      32
#define RT_MSG_QUEUE_CAP   256

#define RT_WM_CREATE   0x0001u
#define RT_WM_DESTROY  0x0002u
#define RT_WM_SIZE     0x0005u
#define RT_WM_SETTEXT  0x000Cu
#define RT_WM_GETTEXT  0x000Du
#define RT_WM_PAINT    0x000Fu
#define RT_WM_CLOSE    0x0010u
#define RT_WM_QUIT     0x0012u
#define RT_WM_NCCREATE 0x0081u
#define RT_WM_KEYDOWN  0x0100u
#define RT_WM_KEYUP    0x0101u
#define RT_WM_CHAR     0x0102u
#define RT_WM_COMMAND  0x0111u
#define RT_WM_TIMER    0x0113u

typedef struct {
    bool in_use;
    char name[128];
    uint64_t wndproc_va;
    uint32_t style;
    uint64_t hbr_bg;
} RtWndClass;

typedef struct {
    bool in_use;
    uint64_t hwnd;
    uint64_t parent_hwnd;
    uint64_t wndproc_va;
    uint64_t control_id;
    uint32_t style;
    /* Bumped each time the slot is reused. HWNDs are slot numbers, so a call queued for a
       window that was destroyed meanwhile checks this before it touches the slot. */
    uint32_t gen;
    /* Outer rectangle (Windows screen coordinates for top-level windows, parent client
       coordinates for children) and client size. Written under g_gui_mu, on macOS also from
       AppKit's move and resize notifications, so any thread can read them without AppKit. */
    int32_t x, y, w, h;
    int32_t cw, ch;
    /* Top-left corner the guest last asked for, checked by ROSETTOST_GUI_SELFTEST. */
    int32_t req_x, req_y;
    bool visible;
    bool minimized; /* AppKit miniaturized it; read by IsIconic from any thread */
    bool enabled;
    bool needs_paint;
    bool is_button;
    bool is_edit;
    bool is_static;
    char class_name[128];
    char title[1024];
#ifdef __APPLE__
    void *ns_window;   /* bridged NSWindow* for top-level windows */
    void *ns_view;     /* bridged NSView* (RtContentView or NSControl) */
    void *ns_delegate; /* bridged RtWindowDelegate* */
    bool worker_invalidated; /* main thread only: a worker's InvalidateRect reached AppKit */
#endif
} RtWindow;

typedef struct {
    uint64_t hwnd;
    uint32_t msg;
    uint64_t wparam;
    uint64_t lparam;
    uint32_t qs; /* the QS_* class GetQueueStatus reports for it */
} RtQueuedMsg;

typedef struct {
    bool in_use;
    int kind; /* 1 = brush, 2 = pen */
    uint32_t colorref; /* 0x00BBGGRR */
    int width;
} RtGdiObj;

typedef struct {
    uint64_t hwnd;
    uint32_t text_color;
    uint32_t bk_color;
    int bk_mode;
    uint64_t cur_brush;
    uint64_t cur_pen;
    int32_t pen_x;
    int32_t pen_y;
    int draw_ops;
#ifdef __APPLE__
    CGContextRef cg_ctx;
#endif
} RtPaintDc;

typedef struct {
    uint32_t flags;
    uint64_t id_or_sub;
    char title[128];
} RtMenuItem;

typedef struct {
    bool in_use;
    bool is_popup;
    int item_count;
    RtMenuItem items[RT_MAX_MENU_ITEMS];
} RtMenu;

typedef struct {
    bool in_use;
    uint64_t hwnd;
    uint64_t timer_id;
    uint64_t interval_ns;
    uint64_t next_fire_ns;
    uint64_t callback_va;
} RtTimer;

static RtWndClass g_wnd_classes[RT_MAX_WND_CLASSES];
static RtWindow g_windows[RT_MAX_WINDOWS];
static RtGdiObj g_gdi_objs[RT_MAX_GDI_OBJS];
static RtGdiObj g_stock_objs[16];
static bool g_stock_init = false;
static RtMenu g_menus[RT_MAX_MENUS];
static RtTimer g_timers[RT_MAX_TIMERS];
static RtQueuedMsg g_msg_queue[RT_MSG_QUEUE_CAP];
static int g_msg_count = 0;
static pthread_mutex_t g_msg_mu = PTHREAD_MUTEX_INITIALIZER;
/* Set by PostQuitMessage on any thread and read by GetMessage on the UI thread. */
static _Atomic bool g_quit_posted = false;
static _Atomic int g_quit_code = 0;
static uint64_t g_focused_hwnd = 0;
static RtPaintDc g_active_dc;
static bool g_in_paint = false;

/* Guards the window, class, timer, GDI and menu tables, which guest worker threads may touch.
   Recursive because table helpers call each other. Never held while calling a window
   procedure or while waiting for the main thread, so neither can deadlock on it. */
static pthread_mutex_t g_gui_mu;
static pthread_once_t g_gui_mu_once = PTHREAD_ONCE_INIT;
static void rt_gui_mu_init(void) {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&g_gui_mu, &a);
    pthread_mutexattr_destroy(&a);
}
static void rt_gui_lock(void) { pthread_once(&g_gui_mu_once, rt_gui_mu_init); pthread_mutex_lock(&g_gui_mu); }
static void rt_gui_unlock(void) { pthread_mutex_unlock(&g_gui_mu); }

static bool rt_gui_is_headless(void) {
#ifdef __APPLE__
    const char *env = getenv("ROSETTOST_HEADLESS_GUI");
    return (env && env[0] != '\0' && strcmp(env, "0") != 0);
#else
    return true;
#endif
}

/* QS_* classes of queued messages, by how they entered the queue. */
#define RT_QS_KEY 0x0001u
#define RT_QS_TIMER 0x0010u
#define RT_QS_PAINT 0x0020u
#define RT_QS_POSTED (0x0008u | 0x0100u) /* QS_POSTMESSAGE | QS_ALLPOSTMESSAGE */

static bool rt_gui_enqueue_qs(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp, uint32_t qs) {
    pthread_mutex_lock(&g_msg_mu);
    if (g_msg_count >= RT_MSG_QUEUE_CAP) {
        pthread_mutex_unlock(&g_msg_mu);
        return false;
    }
    g_msg_queue[g_msg_count].hwnd = hwnd;
    g_msg_queue[g_msg_count].msg = msg;
    g_msg_queue[g_msg_count].wparam = wp;
    g_msg_queue[g_msg_count].lparam = lp;
    g_msg_queue[g_msg_count].qs = qs;
    g_msg_count++;
    pthread_mutex_unlock(&g_msg_mu);
    return true;
}

/* A posted message: PostMessage, and what the glue posts on the guest's behalf. */
static bool rt_gui_enqueue(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    return rt_gui_enqueue_qs(hwnd, msg, wp, lp, RT_QS_POSTED);
}

static bool rt_gui_msg_matches(const RtQueuedMsg *m, uint64_t hwnd_filter, uint32_t msg_min, uint32_t msg_max) {
    if (hwnd_filter != 0 && hwnd_filter != ~0ULL && m->hwnd != hwnd_filter) return false;
    if (msg_min != 0 || msg_max != 0) {
        if (m->msg < msg_min || m->msg > msg_max) return false;
    }
    return true;
}

static bool rt_gui_dequeue_filtered(RtQueuedMsg *out, uint64_t hwnd_filter, uint32_t msg_min, uint32_t msg_max, bool remove) {
    pthread_mutex_lock(&g_msg_mu);
    int found = -1;
    for (int i = 0; i < g_msg_count; i++) {
        if (rt_gui_msg_matches(&g_msg_queue[i], hwnd_filter, msg_min, msg_max)) {
            found = i;
            break;
        }
    }
    if (found < 0) {
        pthread_mutex_unlock(&g_msg_mu);
        return false;
    }
    *out = g_msg_queue[found];
    if (remove) {
        for (int i = found; i + 1 < g_msg_count; i++) g_msg_queue[i] = g_msg_queue[i + 1];
        g_msg_count--;
    }
    pthread_mutex_unlock(&g_msg_mu);
    return true;
}

static RtWindow *rt_gui_get_window(uint64_t hwnd) {
    if (hwnd < RT_HANDLE_HWND_OFFSET || hwnd >= RT_HANDLE_HWND_OFFSET + RT_MAX_WINDOWS) return NULL;
    rt_gui_lock();
    RtWindow *w = &g_windows[hwnd - RT_HANDLE_HWND_OFFSET];
    bool live = w->in_use;
    rt_gui_unlock();
    return live ? w : NULL;
}

/* rt_gui_get_window that also returns the slot's generation, for rt_gui_get_window_if_gen. */
static RtWindow *rt_gui_get_window_gen(uint64_t hwnd, uint32_t *gen) {
    if (hwnd < RT_HANDLE_HWND_OFFSET || hwnd >= RT_HANDLE_HWND_OFFSET + RT_MAX_WINDOWS) return NULL;
    rt_gui_lock();
    RtWindow *w = &g_windows[hwnd - RT_HANDLE_HWND_OFFSET];
    bool live = w->in_use;
    *gen = w->gen;
    rt_gui_unlock();
    return live ? w : NULL;
}

/* The window `hwnd` only if its slot still holds the window that had generation `gen`. */
static RtWindow *rt_gui_get_window_if_gen(uint64_t hwnd, uint32_t gen) {
    uint32_t now = 0;
    RtWindow *w = rt_gui_get_window_gen(hwnd, &now);
    return (w && now == gen) ? w : NULL;
}

/* Title bar height of a top-level window when there is no AppKit window (headless mode). It
   matches a standard titled NSWindow, which has no side or bottom border, so the client area
   is the outer rectangle minus the title bar. With AppKit the real sizes replace these. */
#define RT_GUI_HEADLESS_CAPTION_H 28

/* Caller holds g_gui_mu. */
static void rt_gui_set_rect_locked(RtWindow *w, int32_t x, int32_t y, int32_t width, int32_t height) {
    int32_t caption = w->parent_hwnd == 0 ? RT_GUI_HEADLESS_CAPTION_H : 0;
    w->x = x; w->y = y; w->w = width; w->h = height;
    w->cw = width;
    w->ch = height > caption ? height - caption : 0;
}

/* Quit request from macOS (Cmd-Q, the Dock, logout): send WM_CLOSE to every top-level window,
   as Windows does at shutdown, so the guest runs its own exit path. With no window left,
   post WM_QUIT instead. Returns the number of windows asked to close. */
static int rt_gui_request_close_all(void) {
    int n = 0;
    rt_gui_lock();
    for (size_t i = 0; i < RT_MAX_WINDOWS; i++) {
        if (g_windows[i].in_use && g_windows[i].parent_hwnd == 0) {
            rt_gui_enqueue(g_windows[i].hwnd, RT_WM_CLOSE, 0, 0);
            n++;
        }
    }
    rt_gui_unlock();
    if (n == 0) {
        g_quit_posted = true;
        rt_gui_enqueue(0, RT_WM_QUIT, 0, 0);
    }
    return n;
}

static uint64_t rt_gui_call_wndproc(uint64_t wndproc_va, uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    if (wndproc_va == 0) return 0;
    const size_t stack_size = 512 * 1024;
    void *stk = mmap(NULL, stack_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (stk == MAP_FAILED) return 0;
    CpuState cb;
    memset(&cb, 0, sizeof(cb));
#ifdef RT_ARCH_ARM64
    cb.sp = ((uint64_t)(uintptr_t)stk + stack_size - 0x100ULL) & ~0xFULL;
    cb.x[18] = rt_teb_base();
    cb.x[0] = hwnd;
    cb.x[1] = (uint64_t)msg;
    cb.x[2] = wp;
    cb.x[3] = lp;
    rt_call_indirect(&cb, wndproc_va, 0ULL);
    uint64_t res = cb.x[0];
#else
    cb.rsp = ((uint64_t)(uintptr_t)stk + stack_size - 0x100ULL) & ~0xFULL;
    cb.rcx = hwnd;
    cb.rdx = (uint64_t)msg;
    cb.r8 = wp;
    cb.r9 = lp;
    cb.rsp -= 32;
    rt_call_indirect(&cb, wndproc_va, 0ULL);
    uint64_t res = cb.rax;
#endif
    munmap(stk, stack_size);
    return res;
}

static uint64_t rt_win_destroy_window(uint64_t hwnd);

static uint64_t rt_win_def_window_proc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    (void)wp; (void)lp;
    if (msg == RT_WM_NCCREATE) return 1;
    if (msg == RT_WM_CLOSE) {
        rt_win_destroy_window(hwnd);
        return 0;
    }
    if (msg == RT_WM_PAINT) {
        RtWindow *w = rt_gui_get_window(hwnd);
        if (w) w->needs_paint = false;
        return 0;
    }
    return 0;
}

static uint64_t rt_gui_dispatch_to_window(RtWindow *w, uint32_t msg, uint64_t wp, uint64_t lp) {
    if (!w) return 0;
    if (w->wndproc_va) return rt_gui_call_wndproc(w->wndproc_va, w->hwnd, msg, wp, lp);
    return rt_win_def_window_proc(w->hwnd, msg, wp, lp);
}

static void rt_gui_poll_timers(void) {
    uint64_t now = rt_monotonic_ns();
    rt_gui_lock();
    for (int i = 0; i < RT_MAX_TIMERS; i++) {
        if (g_timers[i].in_use && now >= g_timers[i].next_fire_ns) {
            g_timers[i].next_fire_ns = now + g_timers[i].interval_ns;
            rt_gui_enqueue_qs(g_timers[i].hwnd, RT_WM_TIMER, g_timers[i].timer_id, g_timers[i].callback_va, RT_QS_TIMER);
        }
    }
    rt_gui_unlock();
}

static uint64_t rt_win_set_timer(uint64_t hwnd, uint64_t timer_id, uint32_t elapse_ms, uint64_t callback_va) {
    uint64_t interval_ms = elapse_ms < 10u ? 10u : (uint64_t)elapse_ms;
    uint64_t now = rt_monotonic_ns();
    uint64_t result = 0;
    rt_gui_lock();
    for (int i = 0; i < RT_MAX_TIMERS && !result; i++) {
        if (g_timers[i].in_use && g_timers[i].hwnd == hwnd && g_timers[i].timer_id == timer_id && timer_id != 0) {
            g_timers[i].interval_ns = interval_ms * 1000000ULL;
            g_timers[i].next_fire_ns = now + g_timers[i].interval_ns;
            g_timers[i].callback_va = callback_va;
            result = timer_id;
        }
    }
    for (int i = 0; i < RT_MAX_TIMERS && !result; i++) {
        if (!g_timers[i].in_use) {
            uint64_t assigned = timer_id ? timer_id : (uint64_t)(i + 1);
            g_timers[i].in_use = true;
            g_timers[i].hwnd = hwnd;
            g_timers[i].timer_id = assigned;
            g_timers[i].interval_ns = interval_ms * 1000000ULL;
            g_timers[i].next_fire_ns = now + g_timers[i].interval_ns;
            g_timers[i].callback_va = callback_va;
            result = assigned;
        }
    }
    rt_gui_unlock();
    return result;
}

static uint64_t rt_win_kill_timer(uint64_t hwnd, uint64_t timer_id) {
    uint64_t result = 0;
    rt_gui_lock();
    for (int i = 0; i < RT_MAX_TIMERS; i++) {
        if (g_timers[i].in_use && g_timers[i].hwnd == hwnd && g_timers[i].timer_id == timer_id) {
            g_timers[i].in_use = false;
            result = 1;
            break;
        }
    }
    rt_gui_unlock();
    return result;
}

#ifdef __APPLE__
static bool g_nsapp_ready = false;

/* AppKit may only be used on the main thread. Guest worker threads reach it through Win32
   calls such as SetWindowText or MoveWindow, so run those parts on the main queue, which
   GetMessage/PeekMessage service while they pump events. Use it only for calls that send the
   window a message on Windows, where a cross-thread call also blocks until the UI thread gets
   to it; GetWindowRect and InvalidateRect don't wait there and don't wait here. Never call
   this while holding g_gui_mu: the block may need it. */
static void rt_gui_on_main(void (^block)(void)) {
    if ([NSThread isMainThread]) block();
    else dispatch_sync(dispatch_get_main_queue(), block);
}

/* AppKit rectangle that Windows screen coordinates map onto (see rt_gui_frame_from_win). */
static RtGuiRect rt_gui_screen_area(void) {
    NSArray<NSScreen *> *screens = [NSScreen screens];
    NSRect vf = [screens count] > 0 ? [screens[0] visibleFrame] : NSMakeRect(0, 0, 1440, 900);
    return (RtGuiRect){ vf.origin.x, vf.origin.y, vf.size.width, vf.size.height };
}

/* Main thread: copies a top-level window's real NSWindow frame and content size into its
   cached rectangle, which GetWindowRect and GetClientRect read from any thread. */
static void rt_gui_cache_native_rect(RtWindow *w) {
    NSWindow *nsw = (__bridge NSWindow *)w->ns_window;
    NSRect fr = [nsw frame];
    NSRect cr = [nsw contentRectForFrameRect:fr];
    int32_t rc[4];
    rt_gui_win_rect_from_frame(rt_gui_screen_area(),
        (RtGuiRect){ fr.origin.x, fr.origin.y, fr.size.width, fr.size.height }, rc);
    rt_gui_lock();
    w->x = rc[0]; w->y = rc[1]; w->w = rc[2] - rc[0]; w->h = rc[3] - rc[1];
    w->cw = rt_gui_round(cr.size.width);
    w->ch = rt_gui_round(cr.size.height);
    rt_gui_unlock();
}

static bool rt_gui_selftest_enabled(void) {
    const char *env = getenv("ROSETTOST_GUI_SELFTEST");
    return env && env[0] != '\0' && strcmp(env, "0") != 0;
}

@interface RtAppDelegate : NSObject <NSApplicationDelegate>
@end

@implementation RtAppDelegate
/* AppKit would otherwise exit() right away and skip WM_CLOSE, WM_DESTROY and DLL detach.
   Cancel and let the guest close its windows; it exits through its own message loop. */
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)sender {
    (void)sender;
    rt_gui_request_close_all();
    return NSTerminateCancel;
}
@end

static RtAppDelegate *g_app_delegate; /* NSApp.delegate is weak; this keeps it alive. */

/* Menu bar holding only the application menu with Quit (Cmd-Q), which goes through
   applicationShouldTerminate: above. SetMenu appends the guest's menus to it. */
static NSMenu *rt_gui_new_menu_bar(void) {
    NSMenu *bar = [[NSMenu alloc] initWithTitle:@""];
    NSMenuItem *appItem = [[NSMenuItem alloc] init];
    NSMenu *appMenu = [[NSMenu alloc] initWithTitle:[NSString stringWithUTF8String:g_app_name ?: "App"] ?: @"App"];
    [appMenu addItemWithTitle:@"Quit" action:@selector(terminate:) keyEquivalent:@"q"];
    [appItem setSubmenu:appMenu];
    [bar addItem:appItem];
    return bar;
}

/* Main thread only. */
static void rt_nsapp_ensure(void) {
    if (g_nsapp_ready || rt_gui_is_headless()) return;
    @autoreleasepool {
        NSApplication *app = [NSApplication sharedApplication];
        [app setActivationPolicy:NSApplicationActivationPolicyRegular];
        /* Win32 controls draw with the light system colors (black text, white window), and
           guests paint their own light backgrounds. Dark mode would draw white label and
           button text on those backgrounds. */
        [app setAppearance:[NSAppearance appearanceNamed:NSAppearanceNameAqua]];
        g_app_delegate = [[RtAppDelegate alloc] init];
        [app setDelegate:g_app_delegate];
        [app setMainMenu:rt_gui_new_menu_bar()];
        [app finishLaunching];
    }
    g_nsapp_ready = true;
}

static uint32_t rt_mac_keycode_to_vk(unsigned short kc, uint16_t ch) {
    switch (kc) {
    case 36: return 0x0Du; /* VK_RETURN */
    case 48: return 0x09u; /* VK_TAB */
    case 49: return 0x20u; /* VK_SPACE */
    case 51: return 0x08u; /* VK_BACK */
    case 53: return 0x1Bu; /* VK_ESCAPE */
    case 123: return 0x25u; /* VK_LEFT */
    case 124: return 0x27u; /* VK_RIGHT */
    case 125: return 0x28u; /* VK_DOWN */
    case 126: return 0x26u; /* VK_UP */
    default:
        if (ch >= 'a' && ch <= 'z') return (uint32_t)(ch - 'a' + 'A');
        if (ch >= '0' && ch <= '9') return (uint32_t)ch;
        if (ch >= 'A' && ch <= 'Z') return (uint32_t)ch;
        return (uint32_t)ch;
    }
}

@interface RtWindowDelegate : NSObject <NSWindowDelegate>
@property (nonatomic, assign) uint64_t hwnd;
@end

@implementation RtWindowDelegate
- (BOOL)windowShouldClose:(NSWindow *)sender {
    (void)sender;
    rt_gui_enqueue(self.hwnd, RT_WM_CLOSE, 0, 0);
    return NO;
}
- (void)windowDidResize:(NSNotification *)notification {
    (void)notification;
    RtWindow *w = rt_gui_get_window(self.hwnd);
    if (!w || !w->ns_window) return;
    rt_gui_cache_native_rect(w);
    rt_gui_lock();
    uint64_t lp = ((uint64_t)(uint16_t)w->ch << 16) | (uint16_t)w->cw;
    rt_gui_unlock();
    rt_gui_enqueue(self.hwnd, RT_WM_SIZE, 0, lp);
}
- (void)windowDidMiniaturize:(NSNotification *)notification {
    (void)notification;
    RtWindow *w = rt_gui_get_window(self.hwnd);
    if (w) w->minimized = true;
}
- (void)windowDidDeminiaturize:(NSNotification *)notification {
    (void)notification;
    RtWindow *w = rt_gui_get_window(self.hwnd);
    if (w) w->minimized = false;
}
- (void)windowDidMove:(NSNotification *)notification {
    (void)notification;
    RtWindow *w = rt_gui_get_window(self.hwnd);
    if (w && w->ns_window) rt_gui_cache_native_rect(w);
}
- (void)onControlClicked:(id)sender {
    if ([sender respondsToSelector:@selector(tag)]) {
        NSInteger cid = [sender tag];
        uint64_t ctrl_hwnd = 0;
        rt_gui_lock();
        for (size_t i = 0; i < RT_MAX_WINDOWS; i++) {
            if (g_windows[i].in_use && g_windows[i].ns_view == (__bridge void *)sender) {
                ctrl_hwnd = g_windows[i].hwnd;
                break;
            }
        }
        rt_gui_unlock();
        rt_gui_enqueue(self.hwnd, RT_WM_COMMAND, (uint64_t)(uint16_t)cid, ctrl_hwnd);
    }
}
- (void)onMenuItemClicked:(NSMenuItem *)sender {
    rt_gui_enqueue(self.hwnd, RT_WM_COMMAND, (uint64_t)(uint16_t)[sender tag], 0);
}
@end

static void rt_gui_selftest_after_paint(RtWindow *w, bool after_worker_invalidate);

@interface RtContentView : NSView
@property (nonatomic, assign) uint64_t hwnd;
@end

@implementation RtContentView
- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }
- (void)keyDown:(NSEvent *)event {
    NSString *chars = [event characters];
    uint16_t ch = ([chars length] > 0) ? [chars characterAtIndex:0] : 0;
    uint32_t vk = rt_mac_keycode_to_vk([event keyCode], ch);
    rt_gui_enqueue_qs(self.hwnd, RT_WM_KEYDOWN, (uint64_t)vk, 1ULL, RT_QS_KEY);
    if (ch >= 0x08u && ch != 0x7Fu && ch < 0xF700u) {
        rt_gui_enqueue_qs(self.hwnd, RT_WM_CHAR, (uint64_t)ch, 1ULL, RT_QS_KEY);
    }
}
- (void)keyUp:(NSEvent *)event {
    NSString *chars = [event characters];
    uint16_t ch = ([chars length] > 0) ? [chars characterAtIndex:0] : 0;
    uint32_t vk = rt_mac_keycode_to_vk([event keyCode], ch);
    rt_gui_enqueue_qs(self.hwnd, RT_WM_KEYUP, (uint64_t)vk, 0xC0000001ULL, RT_QS_KEY);
}
- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    RtWindow *w = rt_gui_get_window(self.hwnd);
    if (!w || !w->wndproc_va) return;
    bool after_worker_invalidate = w->worker_invalidated;
    CGContextRef ctx = [[NSGraphicsContext currentContext] CGContext];
    memset(&g_active_dc, 0, sizeof(g_active_dc));
    g_active_dc.hwnd = self.hwnd;
    g_active_dc.cg_ctx = ctx;
    g_active_dc.bk_color = 0x00FFFFFFu;
    g_active_dc.text_color = 0x00000000u;
    g_active_dc.bk_mode = 1;
    g_in_paint = true;
    rt_gui_dispatch_to_window(w, RT_WM_PAINT, 0, 0);
    g_in_paint = false;
    g_active_dc.cg_ctx = NULL;
    w->needs_paint = false;
    if (w->ns_window && rt_gui_selftest_enabled()) rt_gui_selftest_after_paint(w, after_worker_invalidate);
}
@end

/* ROSETTOST_GUI_SELFTEST=1 lets CI run a GUI app against the window server unattended. After
   the first real paint of a top-level window it prints where AppKit put the window, checked
   against the screen directly rather than through rt_gui_win_rect_from_frame. It sends Quit
   after the first paint that follows an InvalidateRect from a worker thread, and prints the
   title the NSWindow shows at that point, so CI sees that a worker's SetWindowText and
   InvalidateRect both reached AppKit. Apps that never invalidate from a worker don't quit. */
static bool g_selftest_placed = false;
static bool g_selftest_quit_sent = false;
static void rt_gui_selftest_after_paint(RtWindow *w, bool after_worker_invalidate) {
    NSWindow *nsw = (__bridge NSWindow *)w->ns_window;
    if (!g_selftest_placed) {
        g_selftest_placed = true;
        NSRect fr = [nsw frame];
        RtGuiRect area = rt_gui_screen_area();
        double gap_left = fr.origin.x - area.x;
        double gap_top = (area.y + area.h) - (fr.origin.y + fr.size.height);
        rt_gui_lock();
        int32_t req_x = w->req_x, req_y = w->req_y;
        int32_t rc[4] = { w->x, w->y, w->x + w->w, w->y + w->h };
        int32_t cw = w->cw, ch = w->ch;
        rt_gui_unlock();
        double dx = gap_left - req_x, dy = gap_top - req_y;
        bool placed = dx > -1.0 && dx < 1.0 && dy > -1.0 && dy < 1.0;
        printf("[rosettost gui-selftest] window=%s visible=%d frame={%.0f,%.0f,%.0fx%.0f} screen_area={%.0f,%.0f,%.0fx%.0f} "
               "requested_top_left=(%d,%d) GetWindowRect=(%d,%d,%d,%d) client=%dx%d placement=%s drawRect=ok\n",
               [NSStringFromClass([nsw class]) UTF8String], (int)[nsw isVisible],
               fr.origin.x, fr.origin.y, fr.size.width, fr.size.height, area.x, area.y, area.w, area.h,
               req_x, req_y, rc[0], rc[1], rc[2], rc[3], cw, ch, placed ? "ok" : "wrong");
        fflush(stdout);
    }
    if (!after_worker_invalidate || g_selftest_quit_sent) return;
    g_selftest_quit_sent = true;
    const char *title = [[nsw title] UTF8String];
    printf("[rosettost gui-selftest] NSWindow.title=\"%s\" paint_after_worker_invalidate=ok\n", title ? title : "");
    fflush(stdout);
    dispatch_async(dispatch_get_main_queue(), ^{
        printf("[rosettost gui-selftest] sending Quit (same path as Cmd-Q)\n");
        fflush(stdout);
        [NSApp terminate:nil];
    });
}

static void rt_colorref_to_rgb(uint32_t cr, CGFloat *r, CGFloat *g, CGFloat *b) {
    *r = (CGFloat)(cr & 0xFFu) / 255.0;
    *g = (CGFloat)((cr >> 8) & 0xFFu) / 255.0;
    *b = (CGFloat)((cr >> 16) & 0xFFu) / 255.0;
}
#endif

/* RegisterClass[Ex][A|W]. The Win64 WNDCLASS and WNDCLASSEX layouts match from lpfnWndProc
   (offset 8) on; the EX forms start with cbSize, which moves `style` from offset 0 to 4. */
static uint64_t rt_gui_register_class(const uint8_t *wc, bool ex, bool wide) {
    if (!wc) return 0;
    uint32_t style = 0; uint64_t proc = 0, bg = 0, name_ptr = 0;
    memcpy(&style, wc + (ex ? 4 : 0), 4);
    memcpy(&proc, wc + 8, 8);
    memcpy(&bg, wc + 48, 8);
    memcpy(&name_ptr, wc + 64, 8);
    if (!name_ptr) return 0;
    char utf8[128];
    const char *name = (const char*)(uintptr_t)name_ptr;
    if (wide) {
        if (!rt_utf16_to_utf8((const uint16_t*)(uintptr_t)name_ptr, utf8, sizeof(utf8))) return 0;
        name = utf8;
    }
    if (!*name) return 0;
    uint64_t atom = 0;
    rt_gui_lock();
    for (size_t i = 0; i < RT_MAX_WND_CLASSES && !atom; i++) {
        if (g_wnd_classes[i].in_use && strcasecmp(g_wnd_classes[i].name, name) == 0) atom = i + 1;
    }
    for (size_t i = 0; i < RT_MAX_WND_CLASSES && !atom; i++) {
        if (!g_wnd_classes[i].in_use) {
            g_wnd_classes[i].in_use = true;
            snprintf(g_wnd_classes[i].name, sizeof(g_wnd_classes[i].name), "%s", name);
            atom = i + 1;
        }
    }
    if (atom) {
        g_wnd_classes[atom - 1].wndproc_va = proc;
        g_wnd_classes[atom - 1].style = style;
        g_wnd_classes[atom - 1].hbr_bg = bg;
    }
    rt_gui_unlock();
    return atom;
}
#define rt_win_register_class_a(wc) rt_gui_register_class((wc), false, false)
#define rt_win_register_class_w(wc) rt_gui_register_class((wc), false, true)
#define rt_win_register_class_ex_a(wc) rt_gui_register_class((wc), true, false)
#define rt_win_register_class_ex_w(wc) rt_gui_register_class((wc), true, true)

static uint64_t rt_win_create_window_common(
    uint32_t ex_style, const char *cls_name, const char *title, uint32_t style,
    int32_t x, int32_t y, int32_t w, int32_t h,
    uint64_t parent_hwnd, uint64_t hmenu_or_id, uint64_t hinstance,
    uint64_t lp_param, uint64_t raw_cls_ptr, uint64_t raw_title_ptr
) {
    if (!cls_name) return 0;
    if (x == (int32_t)0x80000000u) x = 100;
    if (y == (int32_t)0x80000000u) y = 100;
    if (w == (int32_t)0x80000000u || w <= 0) w = 640;
    if (h == (int32_t)0x80000000u || h <= 0) h = 480;

    uint64_t proc = 0;
    bool is_btn = (strcasecmp(cls_name, "BUTTON") == 0);
    bool is_edit = (strcasecmp(cls_name, "EDIT") == 0);
    bool is_static = (strcasecmp(cls_name, "STATIC") == 0);
    rt_gui_lock();
    if (!is_btn && !is_edit && !is_static) {
        for (size_t i = 0; i < RT_MAX_WND_CLASSES; i++) {
            if (g_wnd_classes[i].in_use && strcasecmp(g_wnd_classes[i].name, cls_name) == 0) {
                proc = g_wnd_classes[i].wndproc_va;
                break;
            }
        }
    }

    size_t idx = RT_MAX_WINDOWS;
    for (size_t i = 0; i < RT_MAX_WINDOWS; i++) {
        if (!g_windows[i].in_use) { idx = i; break; }
    }
    if (idx == RT_MAX_WINDOWS) { rt_gui_unlock(); return 0; }

    RtWindow *win = &g_windows[idx];
    uint32_t gen = win->gen + 1;
    memset(win, 0, sizeof(*win));
    win->gen = gen;
    win->in_use = true;
    win->hwnd = RT_HANDLE_HWND_OFFSET + idx;
    win->parent_hwnd = parent_hwnd;
    win->wndproc_va = proc;
    win->control_id = hmenu_or_id;
    win->style = style;
    rt_gui_set_rect_locked(win, x, y, w, h);
    win->req_x = x; win->req_y = y;
    win->visible = (style & 0x10000000u) != 0; /* WS_VISIBLE */
    win->enabled = true;
    win->needs_paint = true;
    win->is_button = is_btn;
    win->is_edit = is_edit;
    win->is_static = is_static;
    snprintf(win->class_name, sizeof(win->class_name), "%s", cls_name);
    snprintf(win->title, sizeof(win->title), "%s", title ? title : "");
    rt_gui_unlock();

#ifdef __APPLE__
    if (!rt_gui_is_headless()) rt_gui_on_main(^{
        rt_nsapp_ensure();
        @autoreleasepool {
            NSString *nsTitle = [NSString stringWithUTF8String:win->title] ?: @"";
            if (parent_hwnd == 0) {
                /* As on Windows, (x, y, w, h) is the outer window rectangle, measured down from
                   the top of the screen; AppKit derives the content (client) size from it. */
                NSWindowStyleMask mask = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
                    | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable;
                RtGuiRect f = rt_gui_frame_from_win(rt_gui_screen_area(), x, y, w, h);
                NSRect content = [NSWindow contentRectForFrameRect:NSMakeRect(f.x, f.y, f.w, f.h)
                                                         styleMask:mask];
                /* Windows coordinates are relative to the primary screen. Without an explicit
                   screen, AppKit first places the window on the screen with keyboard focus, and
                   when that is a second display, the frame read back below (GetWindowRect) is
                   wrong until AppKit moves the window to where it belongs. */
                NSScreen *primary = [[NSScreen screens] firstObject];
                NSWindow *nsw = [[NSWindow alloc] initWithContentRect:content
                                                            styleMask:mask
                                                              backing:NSBackingStoreBuffered
                                                                defer:NO
                                                               screen:primary];
                [nsw setFrame:NSMakeRect(f.x, f.y, f.w, f.h) display:NO];
                [nsw setReleasedWhenClosed:NO];
                [nsw setTitle:nsTitle];
                RtWindowDelegate *del = [[RtWindowDelegate alloc] init];
                del.hwnd = win->hwnd;
                [nsw setDelegate:del];
                RtContentView *cv = [[RtContentView alloc] initWithFrame:NSMakeRect(0, 0, content.size.width, content.size.height)];
                cv.hwnd = win->hwnd;
                [nsw setContentView:cv];
                [nsw makeFirstResponder:cv];
                if (win->visible) {
                    [nsw makeKeyAndOrderFront:nil];
                    [[NSApplication sharedApplication] activateIgnoringOtherApps:YES];
                }
                win->ns_window = (__bridge_retained void *)nsw;
                win->ns_view = (__bridge_retained void *)cv;
                win->ns_delegate = (__bridge_retained void *)del;
                rt_gui_cache_native_rect(win);
            } else {
                RtWindow *parent = rt_gui_get_window(parent_hwnd);
                if (parent && parent->ns_view) {
                    NSView *pview = (__bridge NSView *)parent->ns_view;
                    RtWindowDelegate *pdel = (__bridge RtWindowDelegate *)parent->ns_delegate;
                    NSRect rect = NSMakeRect(x, y, w, h);
                    NSView *childView = nil;
                    if (is_btn) {
                        NSButton *btn = [NSButton buttonWithTitle:nsTitle target:pdel action:@selector(onControlClicked:)];
                        [btn setFrame:rect];
                        [btn setTag:(NSInteger)hmenu_or_id];
                        childView = btn;
                    } else if (is_edit) {
                        NSTextField *tf = [[NSTextField alloc] initWithFrame:rect];
                        [tf setStringValue:nsTitle];
                        [tf setEditable:YES];
                        [tf setBezeled:YES];
                        childView = tf;
                    } else if (is_static) {
                        NSTextField *lbl = [NSTextField labelWithString:nsTitle];
                        [lbl setFrame:rect];
                        childView = lbl;
                    }
                    if (childView) {
                        [childView setHidden:!win->visible];
                        [pview addSubview:childView];
                        win->ns_view = (__bridge_retained void *)childView;
                    }
                }
            }
        }
    });
#endif

    if (win->wndproc_va) {
        /* Marshal Win64 CREATESTRUCT (80 bytes) for WM_NCCREATE and WM_CREATE. */
        uint8_t cs[80];
        memset(cs, 0, sizeof(cs));
        memcpy(cs + 0, &lp_param, 8);
        memcpy(cs + 8, &hinstance, 8);
        memcpy(cs + 16, &hmenu_or_id, 8);
        memcpy(cs + 24, &parent_hwnd, 8);
        memcpy(cs + 32, &h, 4);
        memcpy(cs + 36, &w, 4);
        memcpy(cs + 40, &y, 4);
        memcpy(cs + 44, &x, 4);
        memcpy(cs + 48, &style, 4);
        memcpy(cs + 56, &raw_title_ptr, 8);
        memcpy(cs + 64, &raw_cls_ptr, 8);
        memcpy(cs + 72, &ex_style, 4);
        uint64_t cs_ptr = (uint64_t)(uintptr_t)cs;
        if (rt_gui_dispatch_to_window(win, RT_WM_NCCREATE, 0, cs_ptr) == 0) {
            rt_win_destroy_window(win->hwnd);
            return 0;
        }
        int64_t r = (int64_t)rt_gui_dispatch_to_window(win, RT_WM_CREATE, 0, cs_ptr);
        if (r == -1) {
            rt_win_destroy_window(win->hwnd);
            return 0;
        }
    }
    return win->hwnd;
}

static uint64_t rt_win_create_window_ex_a(
    uint32_t ex_style, uint64_t cls_arg, const char *title, uint32_t style,
    int32_t x, int32_t y, int32_t w, int32_t h,
    uint64_t parent, uint64_t hmenu, uint64_t hinst, uint64_t lp_param
) {
    const char *cls = NULL;
    if (cls_arg > 0 && cls_arg <= RT_MAX_WND_CLASSES) {
        if (g_wnd_classes[cls_arg - 1].in_use) cls = g_wnd_classes[cls_arg - 1].name;
    } else {
        cls = (const char*)(uintptr_t)cls_arg;
    }
    return rt_win_create_window_common(ex_style, cls, title, style, x, y, w, h, parent, hmenu, hinst, lp_param, cls_arg, (uint64_t)(uintptr_t)title);
}

static uint64_t rt_win_create_window_ex_w(
    uint32_t ex_style, uint64_t cls_arg, const uint16_t *wtitle, uint32_t style,
    int32_t x, int32_t y, int32_t w, int32_t h,
    uint64_t parent, uint64_t hmenu, uint64_t hinst, uint64_t lp_param
) {
    char cls_buf[128] = "";
    const char *cls = NULL;
    if (cls_arg > 0 && cls_arg <= RT_MAX_WND_CLASSES) {
        if (g_wnd_classes[cls_arg - 1].in_use) cls = g_wnd_classes[cls_arg - 1].name;
    } else if (cls_arg && rt_utf16_to_utf8((const uint16_t*)(uintptr_t)cls_arg, cls_buf, sizeof(cls_buf))) {
        cls = cls_buf;
    }
    char title_buf[1024] = "";
    if (wtitle) rt_utf16_to_utf8(wtitle, title_buf, sizeof(title_buf));
    return rt_win_create_window_common(ex_style, cls, title_buf, style, x, y, w, h, parent, hmenu, hinst, lp_param, cls_arg, (uint64_t)(uintptr_t)wtitle);
}

static uint64_t rt_win_show_window(uint64_t hwnd, int32_t cmd_show) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (!w) return 0;
    bool was = w->visible;
    w->visible = (cmd_show != 0);
    /* SW_SHOWMINIMIZED, SW_MINIMIZE, SW_SHOWMINNOACTIVE and SW_FORCEMINIMIZE minimize; the
       commands that show the window at its normal or maximized size restore it. SW_HIDE,
       SW_SHOW and SW_SHOWNA keep the state. */
    bool minimize = cmd_show == 2 || cmd_show == 6 || cmd_show == 7 || cmd_show == 11;
    bool restore = cmd_show == 1 || cmd_show == 3 || cmd_show == 4 || cmd_show == 9 || cmd_show == 10;
    if (minimize) w->minimized = true;
    else if (restore) w->minimized = false;
#ifdef __APPLE__
    if (!rt_gui_is_headless()) rt_gui_on_main(^{
        @autoreleasepool {
            if (w->ns_window) {
                NSWindow *nsw = (__bridge NSWindow *)w->ns_window;
                if (cmd_show == 0) [nsw orderOut:nil];
                else if (minimize) [nsw miniaturize:nil];
                else {
                    if (restore && [nsw isMiniaturized]) [nsw deminiaturize:nil];
                    [nsw makeKeyAndOrderFront:nil];
                    [[NSApplication sharedApplication] activateIgnoringOtherApps:YES];
                }
            } else if (w->ns_view) {
                [(__bridge NSView *)w->ns_view setHidden:!w->visible];
            }
        }
    });
#endif
    if (w->visible && w->needs_paint) rt_gui_enqueue_qs(hwnd, RT_WM_PAINT, 0, 0, RT_QS_PAINT);
    return was ? 1ULL : 0ULL;
}

/* IsWindowVisible: the window and all its parents are shown. */
static uint64_t rt_win_is_window_visible(uint64_t hwnd) {
    for (int depth = 0; depth < RT_MAX_WINDOWS; depth++) {
        RtWindow *w = rt_gui_get_window(hwnd);
        if (!w || !w->visible) return 0;
        if (!w->parent_hwnd) return 1;
        hwnd = w->parent_hwnd;
    }
    return 0;
}

static uint64_t rt_win_is_iconic(uint64_t hwnd) {
    RtWindow *w = rt_gui_get_window(hwnd);
    return (w && w->minimized) ? 1 : 0;
}

static bool rt_gui_queue_has_input(uint32_t wake_mask) {
    bool found = false;
    pthread_mutex_lock(&g_msg_mu);
    for (int i = 0; i < g_msg_count && !found; i++) {
        if (g_msg_queue[i].qs & wake_mask) found = true;
    }
    pthread_mutex_unlock(&g_msg_mu);
    return found;
}

static uint64_t rt_win_update_window(uint64_t hwnd) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (!w) return 0;
#ifdef __APPLE__
    if (!rt_gui_is_headless() && w->ns_view) {
        rt_gui_on_main(^{
            @autoreleasepool {
                [(__bridge NSView *)w->ns_view displayIfNeeded];
            }
        });
        return 1;
    }
#endif
    if (w->needs_paint && w->wndproc_va) {
        rt_gui_dispatch_to_window(w, RT_WM_PAINT, 0, 0);
        w->needs_paint = false;
    }
    return 1;
}

static uint64_t rt_win_destroy_window(uint64_t hwnd) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (!w) return 0;
    if (w->wndproc_va) rt_gui_dispatch_to_window(w, RT_WM_DESTROY, 0, 0);
    /* Recursively destroy child windows owned by this parent. Collect them first so no
       window procedure runs while the table lock is held. */
    uint64_t children[RT_MAX_WINDOWS];
    size_t n_children = 0;
    rt_gui_lock();
    for (size_t i = 0; i < RT_MAX_WINDOWS; i++) {
        if (g_windows[i].in_use && g_windows[i].parent_hwnd == hwnd) children[n_children++] = g_windows[i].hwnd;
    }
    rt_gui_unlock();
    for (size_t i = 0; i < n_children; i++) rt_win_destroy_window(children[i]);
#ifdef __APPLE__
    if (w->ns_window || w->ns_view || w->ns_delegate) rt_gui_on_main(^{
        @autoreleasepool {
            if (w->ns_window) {
                NSWindow *nsw = (__bridge_transfer NSWindow *)w->ns_window;
                [nsw setDelegate:nil];
                [nsw orderOut:nil];
                [nsw close];
                w->ns_window = NULL;
            }
            if (w->ns_view) {
                NSView *v = (__bridge_transfer NSView *)w->ns_view;
                [v removeFromSuperview];
                w->ns_view = NULL;
            }
            if (w->ns_delegate) {
                id del = (__bridge_transfer id)w->ns_delegate;
                (void)del;
                w->ns_delegate = NULL;
            }
        }
    });
#endif
    rt_gui_lock();
    /* Cancel any timers attached to this window. */
    for (int i = 0; i < RT_MAX_TIMERS; i++) {
        if (g_timers[i].in_use && g_timers[i].hwnd == hwnd) g_timers[i].in_use = false;
    }
    if (g_focused_hwnd == hwnd) g_focused_hwnd = 0;
    w->in_use = false;
    rt_gui_unlock();
    return 1;
}

static void rt_gui_write_msg_struct(uint8_t *dst, uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    memset(dst, 0, 48);
    memcpy(dst + 0, &hwnd, 8);
    memcpy(dst + 8, &msg, 4);
    memcpy(dst + 16, &wp, 8);
    memcpy(dst + 24, &lp, 8);
}

static uint64_t rt_win_get_message(uint8_t *msg_buf, uint64_t hwnd_filter, uint32_t msg_min, uint32_t msg_max) {
    if (!msg_buf) return (uint64_t)-1LL;
    for (;;) {
        rt_gui_poll_timers();
        RtQueuedMsg qm;
        if (rt_gui_dequeue_filtered(&qm, hwnd_filter, msg_min, msg_max, true)) {
            rt_gui_write_msg_struct(msg_buf, qm.hwnd, qm.msg, qm.wparam, qm.lparam);
            return (qm.msg == RT_WM_QUIT) ? 0ULL : 1ULL;
        }
        if (g_quit_posted) {
            rt_gui_write_msg_struct(msg_buf, 0, RT_WM_QUIT, (uint64_t)(uint32_t)g_quit_code, 0);
            return 0ULL;
        }
#ifdef __APPLE__
        if (!rt_gui_is_headless()) {
            if (![NSThread isMainThread]) {
                /* AppKit events belong to the main thread; a worker's loop only sees posted messages. */
                usleep(15000);
                continue;
            }
            rt_nsapp_ensure();
            @autoreleasepool {
                /* Running the run loop here also executes blocks that worker threads queued
                   with rt_gui_on_main. */
                NSEvent *ev = [NSApp nextEventMatchingMask:NSEventMaskAny
                                                 untilDate:[NSDate dateWithTimeIntervalSinceNow:0.015]
                                                    inMode:NSDefaultRunLoopMode
                                                   dequeue:YES];
                if (ev) {
                    [NSApp sendEvent:ev];
                    [NSApp updateWindows];
                }
            }
            continue;
        }
#endif
        /* Headless fallback: auto-close remaining top-level windows if no messages remain, then quit cleanly. */
        bool closed_any = false;
        rt_gui_lock();
        for (size_t i = 0; i < RT_MAX_WINDOWS; i++) {
            if (g_windows[i].in_use && g_windows[i].parent_hwnd == 0) {
                rt_gui_enqueue(g_windows[i].hwnd, RT_WM_CLOSE, 0, 0);
                closed_any = true;
                break;
            }
        }
        rt_gui_unlock();
        if (!closed_any) {
            rt_gui_write_msg_struct(msg_buf, 0, RT_WM_QUIT, 0, 0);
            return 0ULL;
        }
    }
}

static uint64_t rt_win_peek_message(uint8_t *msg_buf, uint64_t hwnd_filter, uint32_t msg_min, uint32_t msg_max, uint32_t remove_flags) {
    if (!msg_buf) return 0;
    rt_gui_poll_timers();
#ifdef __APPLE__
    if (!rt_gui_is_headless() && [NSThread isMainThread]) {
        rt_nsapp_ensure();
        @autoreleasepool {
            NSEvent *ev = [NSApp nextEventMatchingMask:NSEventMaskAny
                                             untilDate:[NSDate distantPast]
                                                inMode:NSDefaultRunLoopMode
                                               dequeue:YES];
            if (ev) {
                [NSApp sendEvent:ev];
                [NSApp updateWindows];
            }
        }
    }
#endif
    RtQueuedMsg qm;
    if (rt_gui_dequeue_filtered(&qm, hwnd_filter, msg_min, msg_max, (remove_flags & 1u) != 0)) {
        rt_gui_write_msg_struct(msg_buf, qm.hwnd, qm.msg, qm.wparam, qm.lparam);
        return 1ULL;
    }
    return 0ULL;
}

static uint64_t rt_win_dispatch_message(const uint8_t *msg_buf) {
    if (!msg_buf) return 0;
    uint64_t hwnd = 0, wp = 0, lp = 0; uint32_t msg = 0;
    memcpy(&hwnd, msg_buf + 0, 8);
    memcpy(&msg, msg_buf + 8, 4);
    memcpy(&wp, msg_buf + 16, 8);
    memcpy(&lp, msg_buf + 24, 8);
    if (msg == RT_WM_TIMER && lp != 0) {
        return rt_gui_call_wndproc(lp, hwnd, msg, wp, rt_monotonic_ns() / 1000000ULL);
    }
    RtWindow *w = rt_gui_get_window(hwnd);
    return rt_gui_dispatch_to_window(w, msg, wp, lp);
}

static uint64_t rt_win_set_window_text_a(uint64_t hwnd, const char *text) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (!w) return 0;
    rt_gui_lock();
    snprintf(w->title, sizeof(w->title), "%s", text ? text : "");
#ifdef __APPLE__
    NSString *ns = [NSString stringWithUTF8String:w->title] ?: @"";
#endif
    rt_gui_unlock();
#ifdef __APPLE__
    if (!rt_gui_is_headless()) rt_gui_on_main(^{
        @autoreleasepool {
            if (w->ns_window) {
                [(__bridge NSWindow *)w->ns_window setTitle:ns];
            } else if (w->ns_view) {
                id ctrl = (__bridge id)w->ns_view;
                if ([ctrl isKindOfClass:[NSButton class]]) [(NSButton *)ctrl setTitle:ns];
                else if ([ctrl isKindOfClass:[NSTextField class]]) [(NSTextField *)ctrl setStringValue:ns];
            }
        }
    });
#endif
    return 1;
}

static uint64_t rt_win_set_window_text_w(uint64_t hwnd, const uint16_t *wtext) {
    char utf8[1024] = "";
    if (wtext) rt_utf16_to_utf8(wtext, utf8, sizeof(utf8));
    return rt_win_set_window_text_a(hwnd, utf8);
}

static void rt_gui_sync_title_from_native(RtWindow *w) {
#ifdef __APPLE__
    if (!rt_gui_is_headless() && w->ns_view) rt_gui_on_main(^{
        @autoreleasepool {
            id ctrl = (__bridge id)w->ns_view;
            if ([ctrl isKindOfClass:[NSTextField class]]) {
                const char *u = [[(NSTextField *)ctrl stringValue] UTF8String];
                if (u) {
                    rt_gui_lock();
                    snprintf(w->title, sizeof(w->title), "%s", u);
                    rt_gui_unlock();
                }
            }
        }
    });
#else
    (void)w;
#endif
}

static uint64_t rt_win_get_window_text_a(uint64_t hwnd, char *buf, int32_t cap) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (!w || !buf || cap <= 0) return 0;
    rt_gui_sync_title_from_native(w);
    rt_gui_lock();
    size_t len = strlen(w->title);
    size_t copy = (len < (size_t)(cap - 1)) ? len : (size_t)(cap - 1);
    memcpy(buf, w->title, copy);
    rt_gui_unlock();
    buf[copy] = '\0';
    return (uint64_t)copy;
}

static uint64_t rt_win_get_window_text_w(uint64_t hwnd, uint16_t *buf, int32_t cap) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (!w || !buf || cap <= 0) return 0;
    rt_gui_sync_title_from_native(w);
    rt_gui_lock();
    size_t need = rt_utf8_to_utf16_n(w->title, -1, NULL, 0);
    size_t written = rt_utf8_to_utf16_n(w->title, -1, buf, (size_t)cap);
    rt_gui_unlock();
    if (need > (size_t)cap) { buf[cap - 1] = 0; return (uint64_t)(cap - 1); }
    return (uint64_t)(written > 0 ? written - 1 : 0);
}

static uint64_t rt_win_get_window_text_len_a(uint64_t hwnd) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (!w) return 0;
    rt_gui_sync_title_from_native(w);
    rt_gui_lock();
    size_t len = strlen(w->title);
    rt_gui_unlock();
    return (uint64_t)len;
}

static uint64_t rt_win_get_window_text_len_w(uint64_t hwnd) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (!w) return 0;
    rt_gui_sync_title_from_native(w);
    rt_gui_lock();
    size_t need = rt_utf8_to_utf16_n(w->title, -1, NULL, 0);
    rt_gui_unlock();
    return (uint64_t)(need > 0 ? need - 1 : 0);
}

/* SendMessage to a window procedure. From a worker thread the procedure runs on the UI thread,
   as a cross-thread SendMessage does on Windows, so it may use AppKit. */
static uint64_t rt_gui_send_to_window(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    uint32_t gen = 0;
    RtWindow *w = rt_gui_get_window_gen(hwnd, &gen);
    if (!w) return 0;
#ifdef __APPLE__
    if (!rt_gui_is_headless() && ![NSThread isMainThread]) {
        /* The window may be destroyed, and its slot reused, before the UI thread gets here. */
        __block uint64_t res = 0;
        rt_gui_on_main(^{
            RtWindow *cur = rt_gui_get_window_if_gen(hwnd, gen);
            if (cur) res = rt_gui_dispatch_to_window(cur, msg, wp, lp);
        });
        return res;
    }
#endif
    return rt_gui_dispatch_to_window(w, msg, wp, lp);
}

static uint64_t rt_win_send_message_a(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (!w) return 0;
    if (msg == RT_WM_SETTEXT) return rt_win_set_window_text_a(hwnd, (const char*)(uintptr_t)lp);
    if (msg == RT_WM_GETTEXT) return rt_win_get_window_text_a(hwnd, (char*)(uintptr_t)lp, (int32_t)wp);
    return rt_gui_send_to_window(hwnd, msg, wp, lp);
}

static uint64_t rt_win_send_message_w(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (!w) return 0;
    if (msg == RT_WM_SETTEXT) return rt_win_set_window_text_w(hwnd, (const uint16_t*)(uintptr_t)lp);
    if (msg == RT_WM_GETTEXT) return rt_win_get_window_text_w(hwnd, (uint16_t*)(uintptr_t)lp, (int32_t)wp);
    return rt_gui_send_to_window(hwnd, msg, wp, lp);
}

static uint64_t rt_win_get_client_rect(uint64_t hwnd, int32_t *rc) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (!w || !rc) return 0;
    rt_gui_lock();
    rc[0] = 0; rc[1] = 0; rc[2] = w->cw; rc[3] = w->ch;
    rt_gui_unlock();
    return 1;
}

static uint64_t rt_win_get_window_rect(uint64_t hwnd, int32_t *rc) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (!w || !rc) return 0;
    /* The cached rectangle, which follows the NSWindow's frame (including moves and resizes
       the user makes). Like Windows, this doesn't wait for the UI thread, which may itself be
       waiting for the calling thread. */
    rt_gui_lock();
    rc[0] = w->x; rc[1] = w->y; rc[2] = w->x + w->w; rc[3] = w->y + w->h;
    rt_gui_unlock();
    return 1;
}

static uint64_t rt_win_move_window(uint64_t hwnd, int32_t x, int32_t y, int32_t width, int32_t height) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (!w) return 0;
    rt_gui_lock();
    rt_gui_set_rect_locked(w, x, y, width, height);
    w->req_x = x; w->req_y = y;
    rt_gui_unlock();
#ifdef __APPLE__
    if (!rt_gui_is_headless()) rt_gui_on_main(^{
        @autoreleasepool {
            if (w->ns_window) {
                /* Top-level: Windows screen coordinates, outer size. */
                NSWindow *nsw = (__bridge NSWindow *)w->ns_window;
                RtGuiRect f = rt_gui_frame_from_win(rt_gui_screen_area(), x, y, width, height);
                [nsw setFrame:NSMakeRect(f.x, f.y, f.w, f.h) display:YES];
                rt_gui_cache_native_rect(w);
            } else if (w->ns_view) {
                /* Child: coordinates in the parent's flipped (top-down) content view. */
                [(__bridge NSView *)w->ns_view setFrame:NSMakeRect(x, y, width, height)];
            }
        }
    });
#endif
    return 1;
}

static uint64_t rt_win_invalidate_rect(uint64_t hwnd) {
    uint32_t gen = 0;
    RtWindow *w = rt_gui_get_window_gen(hwnd, &gen);
    if (!w) return 0;
    w->needs_paint = true;
#ifdef __APPLE__
    if (!rt_gui_is_headless() && w->ns_view) {
        /* Windows only marks the window dirty and never waits for its thread, so a worker
           queues the redraw and returns: its UI thread may be blocked waiting for it. */
        bool from_worker = ![NSThread isMainThread];
        void (^mark)(void) = ^{
            @autoreleasepool {
                RtWindow *cur = rt_gui_get_window_if_gen(hwnd, gen);
                if (!cur || !cur->ns_view) return;
                if (from_worker) cur->worker_invalidated = true;
                [(__bridge NSView *)cur->ns_view setNeedsDisplay:YES];
            }
        };
        if (from_worker) dispatch_async(dispatch_get_main_queue(), mark);
        else mark();
        return 1;
    }
#endif
    rt_gui_enqueue_qs(hwnd, RT_WM_PAINT, 0, 0, RT_QS_PAINT);
    return 1;
}

static uint64_t rt_win_get_dlg_item(uint64_t parent_hwnd, int32_t cid) {
    uint64_t found = 0;
    rt_gui_lock();
    for (size_t i = 0; i < RT_MAX_WINDOWS; i++) {
        if (g_windows[i].in_use && g_windows[i].parent_hwnd == parent_hwnd
            && (int32_t)g_windows[i].control_id == cid) {
            found = g_windows[i].hwnd;
            break;
        }
    }
    rt_gui_unlock();
    return found;
}

static uint64_t rt_win_enable_window(uint64_t hwnd, int32_t enable) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (!w) return 0;
    bool prev_disabled = !w->enabled;
    w->enabled = (enable != 0);
#ifdef __APPLE__
    if (!rt_gui_is_headless() && w->ns_view) rt_gui_on_main(^{
        @autoreleasepool {
            id ctrl = (__bridge id)w->ns_view;
            if ([ctrl isKindOfClass:[NSControl class]]) [(NSControl *)ctrl setEnabled:w->enabled];
        }
    });
#endif
    return prev_disabled ? 1ULL : 0ULL;
}

static uint64_t rt_win_set_focus(uint64_t hwnd) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (!w) return 0;
    rt_gui_lock();
    uint64_t prev = g_focused_hwnd;
    g_focused_hwnd = hwnd;
    rt_gui_unlock();
#ifdef __APPLE__
    if (!rt_gui_is_headless() && w->ns_view) rt_gui_on_main(^{
        @autoreleasepool {
            NSView *v = (__bridge NSView *)w->ns_view;
            NSWindow *nsw = [v window];
            if (nsw) [nsw makeFirstResponder:v];
        }
    });
#endif
    return prev;
}

/* --- GDI / CoreGraphics --- */
static void rt_gui_ensure_stock_objs(void) {
    rt_gui_lock();
    if (g_stock_init) { rt_gui_unlock(); return; }
    g_stock_objs[0] = (RtGdiObj){ true, 1, 0x00FFFFFFu, 1 }; /* WHITE_BRUSH */
    g_stock_objs[1] = (RtGdiObj){ true, 1, 0x00C0C0C0u, 1 }; /* LTGRAY_BRUSH */
    g_stock_objs[2] = (RtGdiObj){ true, 1, 0x00808080u, 1 }; /* GRAY_BRUSH */
    g_stock_objs[3] = (RtGdiObj){ true, 1, 0x00404040u, 1 }; /* DKGRAY_BRUSH */
    g_stock_objs[4] = (RtGdiObj){ true, 1, 0x00000000u, 1 }; /* BLACK_BRUSH */
    g_stock_objs[5] = (RtGdiObj){ true, 1, 0x00F0F0F0u, 1 }; /* NULL_BRUSH / default */
    g_stock_objs[6] = (RtGdiObj){ true, 2, 0x00FFFFFFu, 1 }; /* WHITE_PEN */
    g_stock_objs[7] = (RtGdiObj){ true, 2, 0x00000000u, 1 }; /* BLACK_PEN */
    g_stock_init = true;
    rt_gui_unlock();
}

static uint64_t rt_win_alloc_gdi(int kind, uint32_t colorref, int width) {
    uint64_t h = 0;
    rt_gui_lock();
    for (size_t i = 0; i < RT_MAX_GDI_OBJS; i++) {
        if (!g_gdi_objs[i].in_use) {
            g_gdi_objs[i].in_use = true;
            g_gdi_objs[i].kind = kind;
            g_gdi_objs[i].colorref = colorref;
            g_gdi_objs[i].width = width;
            h = RT_HANDLE_GDI_OFFSET + i;
            break;
        }
    }
    rt_gui_unlock();
    return h;
}

static RtGdiObj *rt_win_get_gdi(uint64_t h) {
    rt_gui_ensure_stock_objs();
    if (h >= RT_HANDLE_STOCK_OFFSET && h < RT_HANDLE_STOCK_OFFSET + 16) {
        RtGdiObj *o = &g_stock_objs[h - RT_HANDLE_STOCK_OFFSET];
        return o->in_use ? o : NULL;
    }
    if (h < RT_HANDLE_GDI_OFFSET || h >= RT_HANDLE_GDI_OFFSET + RT_MAX_GDI_OBJS) return NULL;
    RtGdiObj *o = &g_gdi_objs[h - RT_HANDLE_GDI_OFFSET];
    return o->in_use ? o : NULL;
}

static uint64_t rt_win_get_stock_object(int32_t stock) {
    rt_gui_ensure_stock_objs();
    if (stock >= 0 && stock <= 7 && g_stock_objs[stock].in_use) {
        return RT_HANDLE_STOCK_OFFSET + (uint64_t)stock;
    }
    return RT_HANDLE_STOCK_OFFSET + 5ULL;
}

static uint64_t rt_win_delete_gdi(uint64_t h) {
    if (h >= RT_HANDLE_STOCK_OFFSET && h < RT_HANDLE_STOCK_OFFSET + 16) return 1; /* stock objects are immutable */
    if (h < RT_HANDLE_GDI_OFFSET || h >= RT_HANDLE_GDI_OFFSET + RT_MAX_GDI_OBJS) return 0;
    RtGdiObj *o = &g_gdi_objs[h - RT_HANDLE_GDI_OFFSET];
    rt_gui_lock();
    bool was = o->in_use;
    o->in_use = false;
    rt_gui_unlock();
    return was ? 1 : 0;
}

static uint64_t rt_win_begin_paint(uint64_t hwnd, uint8_t *ps) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (!w || !ps) return 0;
    if (!g_in_paint) {
        memset(&g_active_dc, 0, sizeof(g_active_dc));
        g_active_dc.hwnd = hwnd;
        g_active_dc.bk_color = 0x00FFFFFFu;
        g_active_dc.text_color = 0x00000000u;
        g_active_dc.bk_mode = 1;
        g_in_paint = true;
    }
    uint64_t hdc = (uint64_t)(uintptr_t)&g_active_dc;
    memset(ps, 0, 72);
    memcpy(ps + 0, &hdc, 8);
    rt_gui_lock();
    int32_t rc[4] = { 0, 0, w->cw, w->ch };
    rt_gui_unlock();
    memcpy(ps + 12, rc, 16);
    return hdc;
}

static uint64_t rt_win_end_paint(uint64_t hwnd) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (w) w->needs_paint = false;
#ifndef __APPLE__
    g_in_paint = false;
#else
    if (rt_gui_is_headless()) g_in_paint = false;
#endif
    return 1;
}

static uint64_t rt_win_fill_rect(uint64_t hdc, const int32_t *rc, uint64_t hbr) {
    if (!hdc || !rc) return 0;
    RtPaintDc *dc = (RtPaintDc*)(uintptr_t)hdc;
    dc->draw_ops++;
    uint32_t cr = 0x00F0F0F0u;
    RtGdiObj *br = rt_win_get_gdi(hbr);
    if (br) cr = br->colorref;
#ifdef __APPLE__
    if (dc->cg_ctx) {
        CGFloat r, g, b; rt_colorref_to_rgb(cr, &r, &g, &b);
        CGContextSetRGBFillColor(dc->cg_ctx, r, g, b, 1.0);
        CGContextFillRect(dc->cg_ctx, CGRectMake(rc[0], rc[1], rc[2] - rc[0], rc[3] - rc[1]));
    }
#else
    (void)cr;
#endif
    return 1;
}

static uint64_t rt_win_text_out_a(uint64_t hdc, int32_t x, int32_t y, const char *s, int32_t len) {
    if (!hdc || !s) return 0;
    RtPaintDc *dc = (RtPaintDc*)(uintptr_t)hdc;
    dc->draw_ops++;
    int n = (len < 0) ? (int)strlen(s) : len;
#ifdef __APPLE__
    if (dc->cg_ctx && n > 0) {
        @autoreleasepool {
            NSString *ns = [[NSString alloc] initWithBytes:s length:(NSUInteger)n encoding:NSUTF8StringEncoding];
            if (ns) {
                CGFloat r, g, b; rt_colorref_to_rgb(dc->text_color, &r, &g, &b);
                NSColor *col = [NSColor colorWithRed:r green:g blue:b alpha:1.0];
                NSDictionary *attrs = @{
                    NSFontAttributeName: [NSFont systemFontOfSize:13.0],
                    NSForegroundColorAttributeName: col
                };
                [ns drawAtPoint:NSMakePoint(x, y) withAttributes:attrs];
            }
        }
    }
#else
    (void)x; (void)y; (void)n;
#endif
    return 1;
}

static uint64_t rt_win_text_out_w(uint64_t hdc, int32_t x, int32_t y, const uint16_t *ws, int32_t len) {
    if (!ws) return 0;
    char utf8[2048];
    size_t ulen = 0;
    rt_utf16_to_utf8_n(ws, len, utf8, sizeof(utf8), &ulen);
    return rt_win_text_out_a(hdc, x, y, utf8, (int32_t)ulen);
}

static uint64_t rt_win_draw_text_a(uint64_t hdc, const char *s, int32_t len, int32_t *rc, uint32_t fmt) {
    if (!hdc || !s || !rc) return 0;
    int n = (len < 0) ? (int)strlen(s) : len;
    int32_t w_est = n * 8;
    int32_t h_est = 16;
#ifdef __APPLE__
    if (n > 0) {
        __block NSSize sz = NSMakeSize(w_est, h_est);
        NSString *ns = [[NSString alloc] initWithBytes:s length:(NSUInteger)n encoding:NSUTF8StringEncoding];
        if (ns) rt_gui_on_main(^{
            @autoreleasepool {
                NSDictionary *attrs = @{ NSFontAttributeName: [NSFont systemFontOfSize:13.0] };
                sz = [ns sizeWithAttributes:attrs];
            }
        });
        w_est = (int32_t)(sz.width + 0.99);
        h_est = (int32_t)(sz.height + 0.99);
    }
#endif
    if (fmt & 0x0400u) { /* DT_CALCRECT */
        rc[2] = rc[0] + w_est;
        rc[3] = rc[1] + h_est;
        return (uint64_t)(uint32_t)h_est;
    }
    rt_win_text_out_a(hdc, rc[0], rc[1], s, n);
    return (uint64_t)(uint32_t)h_est;
}

static uint64_t rt_win_draw_text_w(uint64_t hdc, const uint16_t *ws, int32_t len, int32_t *rc, uint32_t fmt) {
    if (!hdc || !ws || !rc) return 0;
    char utf8[2048];
    size_t ulen = 0;
    rt_utf16_to_utf8_n(ws, len, utf8, sizeof(utf8), &ulen);
    return rt_win_draw_text_a(hdc, utf8, (int32_t)ulen, rc, fmt);
}

static uint64_t rt_win_rectangle(uint64_t hdc, int32_t l, int32_t t, int32_t r, int32_t b) {
    if (!hdc) return 0;
    RtPaintDc *dc = (RtPaintDc*)(uintptr_t)hdc;
    dc->draw_ops++;
#ifdef __APPLE__
    if (dc->cg_ctx) {
        CGRect rect = CGRectMake(l, t, r - l, b - t);
        RtGdiObj *br = rt_win_get_gdi(dc->cur_brush);
        if (br) {
            CGFloat cr, cg, cb; rt_colorref_to_rgb(br->colorref, &cr, &cg, &cb);
            CGContextSetRGBFillColor(dc->cg_ctx, cr, cg, cb, 1.0);
            CGContextFillRect(dc->cg_ctx, rect);
        }
        RtGdiObj *pen = rt_win_get_gdi(dc->cur_pen);
        CGFloat sr = 0, sg = 0, sb = 0;
        if (pen) rt_colorref_to_rgb(pen->colorref, &sr, &sg, &sb);
        CGContextSetRGBStrokeColor(dc->cg_ctx, sr, sg, sb, 1.0);
        CGContextSetLineWidth(dc->cg_ctx, pen && pen->width > 0 ? pen->width : 1.0);
        CGContextStrokeRect(dc->cg_ctx, rect);
    }
#else
    (void)l; (void)t; (void)r; (void)b;
#endif
    return 1;
}

static uint64_t rt_win_line_to(uint64_t hdc, int32_t x, int32_t y) {
    if (!hdc) return 0;
    RtPaintDc *dc = (RtPaintDc*)(uintptr_t)hdc;
    dc->draw_ops++;
#ifdef __APPLE__
    if (dc->cg_ctx) {
        RtGdiObj *pen = rt_win_get_gdi(dc->cur_pen);
        CGFloat sr = 0, sg = 0, sb = 0;
        if (pen) rt_colorref_to_rgb(pen->colorref, &sr, &sg, &sb);
        CGContextSetRGBStrokeColor(dc->cg_ctx, sr, sg, sb, 1.0);
        CGContextSetLineWidth(dc->cg_ctx, pen && pen->width > 0 ? pen->width : 1.0);
        CGContextMoveToPoint(dc->cg_ctx, dc->pen_x, dc->pen_y);
        CGContextAddLineToPoint(dc->cg_ctx, x, y);
        CGContextStrokePath(dc->cg_ctx);
    }
#endif
    dc->pen_x = x; dc->pen_y = y;
    return 1;
}

/* --- Native macOS Menus --- */
static uint64_t rt_win_create_menu(bool popup) {
    uint64_t h = 0;
    rt_gui_lock();
    for (size_t i = 0; i < RT_MAX_MENUS; i++) {
        if (!g_menus[i].in_use) {
            memset(&g_menus[i], 0, sizeof(g_menus[i]));
            g_menus[i].in_use = true;
            g_menus[i].is_popup = popup;
            h = RT_HANDLE_MENU_OFFSET + i;
            break;
        }
    }
    rt_gui_unlock();
    return h;
}

static uint64_t rt_win_append_menu_a(uint64_t hmenu, uint32_t flags, uint64_t id_or_sub, const char *title) {
    if (hmenu < RT_HANDLE_MENU_OFFSET || hmenu >= RT_HANDLE_MENU_OFFSET + RT_MAX_MENUS) return 0;
    RtMenu *m = &g_menus[hmenu - RT_HANDLE_MENU_OFFSET];
    rt_gui_lock();
    if (!m->in_use || m->item_count >= RT_MAX_MENU_ITEMS) { rt_gui_unlock(); return 0; }
    RtMenuItem *it = &m->items[m->item_count++];
    it->flags = flags;
    it->id_or_sub = id_or_sub;
    snprintf(it->title, sizeof(it->title), "%s", title ? title : "");
    rt_gui_unlock();
    return 1;
}

static uint64_t rt_win_append_menu_w(uint64_t hmenu, uint32_t flags, uint64_t id_or_sub, const uint16_t *wtitle) {
    char utf8[128] = "";
    if (wtitle) rt_utf16_to_utf8(wtitle, utf8, sizeof(utf8));
    return rt_win_append_menu_a(hmenu, flags, id_or_sub, utf8);
}

static uint64_t rt_win_set_menu(uint64_t hwnd, uint64_t hmenu) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (!w || hmenu < RT_HANDLE_MENU_OFFSET || hmenu >= RT_HANDLE_MENU_OFFSET + RT_MAX_MENUS) return 0;
    RtMenu *top = &g_menus[hmenu - RT_HANDLE_MENU_OFFSET];
    if (!top->in_use) return 0;
#ifdef __APPLE__
    if (!rt_gui_is_headless()) rt_gui_on_main(^{
        rt_nsapp_ensure();
        @autoreleasepool {
            NSMenu *bar = rt_gui_new_menu_bar();
            RtWindowDelegate *del = (__bridge RtWindowDelegate *)w->ns_delegate;
            for (int i = 0; i < top->item_count; i++) {
                RtMenuItem *ti = &top->items[i];
                NSMenuItem *mi = [[NSMenuItem alloc] initWithTitle:[NSString stringWithUTF8String:ti->title] ?: @""
                                                            action:nil
                                                     keyEquivalent:@""];
                if ((ti->flags & 0x10u) && ti->id_or_sub >= RT_HANDLE_MENU_OFFSET
                    && ti->id_or_sub < RT_HANDLE_MENU_OFFSET + RT_MAX_MENUS) {
                    RtMenu *sub = &g_menus[ti->id_or_sub - RT_HANDLE_MENU_OFFSET];
                    NSMenu *nsSub = [[NSMenu alloc] initWithTitle:[NSString stringWithUTF8String:ti->title] ?: @""];
                    for (int j = 0; j < sub->item_count; j++) {
                        RtMenuItem *si = &sub->items[j];
                        if (si->flags & 0x800u) {
                            [nsSub addItem:[NSMenuItem separatorItem]];
                        } else {
                            NSMenuItem *smi = [[NSMenuItem alloc] initWithTitle:[NSString stringWithUTF8String:si->title] ?: @""
                                                                         action:@selector(onMenuItemClicked:)
                                                                  keyEquivalent:@""];
                            [smi setTarget:del];
                            [smi setTag:(NSInteger)si->id_or_sub];
                            [nsSub addItem:smi];
                        }
                    }
                    [mi setSubmenu:nsSub];
                }
                [bar addItem:mi];
            }
            [NSApp setMainMenu:bar];
        }
    });
#endif
    return 1;
}
"#;

/// MsgWaitForMultipleObjects, emitted after the kernel-object glue whose wait it builds on.
pub const GLUE_GUI_MSG_WAIT_C: &str = r#"
/* MsgWaitForMultipleObjects[Ex]: the queue counts as handle n, so it returns WAIT_OBJECT_0 + n
   when no handle is signaled and the queue holds input that `wake_mask` selects; otherwise it
   behaves like WaitForMultipleObjectsEx. With MWMO_WAITALL it returns once every object is
   signaled and input is queued, and takes no signal before then.
   shortcut: waits in slices of at most 15 ms and checks the queue between them (and counts
   input already queued as new, as MWMO_INPUTAVAILABLE does), upgrade by waking the wait when
   a message is queued. */
static uint32_t rt_win_msg_wait(CpuState *c, uint32_t n, const uint64_t *hs, bool wait_all, uint32_t ms, uint32_t wake_mask, uint32_t flags) {
    bool alertable = (flags & 2u) != 0;
    uint64_t deadline = rt_deadline_after_ms(ms);
    if (wait_all && !rt_ko_wait_valid(n, hs, true)) return RT_WAIT_FAILED;
    for (;;) {
        rt_gui_poll_timers();
#ifdef __APPLE__
        if (!rt_gui_is_headless() && [NSThread isMainThread] && g_nsapp_ready) {
            @autoreleasepool {
                NSEvent *ev;
                while ((ev = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:[NSDate distantPast]
                                                   inMode:NSDefaultRunLoopMode dequeue:YES])) {
                    [NSApp sendEvent:ev];
                }
                [NSApp updateWindows];
            }
        }
#endif
        /* The queue and the handles are checked after every slice, the last one included, so
           input or a signal that arrives just before the deadline still counts. */
        bool input = rt_gui_queue_has_input(wake_mask);
        uint32_t r;
        if (!wait_all) {
            r = rt_ko_wait(c, n, hs, false, 0, alertable); /* signaled handles come first */
            if (r != RT_WAIT_TIMEOUT) return r;
            if (input) return n;
        } else if (input) {
            if (n == 0) return 0;
            r = rt_ko_wait(c, n, hs, true, 0, alertable); /* takes every signal, or none */
            if (r != RT_WAIT_TIMEOUT) return r;
        }
        uint64_t now = rt_monotonic_ns();
        if (now >= deadline) return RT_WAIT_TIMEOUT;
        uint64_t left_ms = (deadline - now + 999999ULL) / 1000000ULL;
        uint32_t slice = left_ms > 15 ? 15 : (uint32_t)left_ms;
        /* Wait-all only sleeps here: waiting on its handles would take their signals before
           any input has arrived. */
        r = wait_all ? rt_ko_wait(c, 0, NULL, false, slice, alertable) : rt_ko_wait(c, n, hs, false, slice, alertable);
        if (r != RT_WAIT_TIMEOUT) return r;
    }
}
"#;

#[cfg(test)]
mod tests {
    use super::GUI_COORDS_C;
    use std::process::Command;

    /// Compiles the coordinate helpers into a small C program and checks real cases: a
    /// window at Windows (120, 120) must land 120 pt below the top of the visible area,
    /// not 120 pt above the bottom of the screen.
    #[test]
    fn windows_coordinates_flip_to_appkit_and_back() {
        let dir = std::env::temp_dir().join(format!("rosettost-coords-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let src = dir.join("coords.c");
        let bin = dir.join("coords");
        let program = format!(
            r#"#include <stdint.h>
#include <stdio.h>
{GUI_COORDS_C}
static int fails = 0;
static void expect(const char *what, double got, double want) {{
    if (got != want) {{ printf("%s: got %g, want %g\n", what, got, want); fails++; }}
}}
int main(void) {{
    /* 1440x900 screen with a 25 pt menu bar on top and a 70 pt Dock at the bottom. */
    RtGuiRect area = {{ 0, 70, 1440, 805 }};
    RtGuiRect f = rt_gui_frame_from_win(area, 120, 120, 420, 268);
    expect("frame.x", f.x, 120);
    expect("frame.y", f.y, 875 - 120 - 268);
    expect("frame top", f.y + f.h, 875 - 120);
    int32_t rc[4];
    rt_gui_win_rect_from_frame(area, f, rc);
    expect("left", rc[0], 120); expect("top", rc[1], 120);
    expect("right", rc[2], 540); expect("bottom", rc[3], 388);
    /* Dock on the left: x is measured from the visible area's left edge. */
    RtGuiRect left_dock = {{ 64, 0, 1376, 875 }};
    f = rt_gui_frame_from_win(left_dock, 0, 0, 300, 200);
    expect("left dock frame.x", f.x, 64);
    expect("left dock frame.y", f.y, 675);
    /* A frame AppKit placed at a fractional point rounds to the nearest pixel. */
    RtGuiRect moved = {{ 200.4, 300.6, 640, 480 }};
    rt_gui_win_rect_from_frame(area, moved, rc);
    expect("rounded left", rc[0], 200); expect("rounded top", rc[1], 94);
    return fails;
}}
"#
        );
        std::fs::write(&src, program).unwrap();
        let cc = Command::new("clang")
            .arg("-Wall")
            .arg("-Werror")
            .arg("-Wno-unused-function")
            .arg("-o")
            .arg(&bin)
            .arg(&src)
            .output()
            .expect("clang is required to build Rosettost output");
        assert!(
            cc.status.success(),
            "{}",
            String::from_utf8_lossy(&cc.stderr)
        );
        let run = Command::new(&bin).output().unwrap();
        let _ = std::fs::remove_dir_all(&dir);
        assert!(
            run.status.success(),
            "{}",
            String::from_utf8_lossy(&run.stdout)
        );
    }
}
