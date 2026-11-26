pub const GLUE_GUI_WINDOWING_C: &str = r#"
#define RT_HANDLE_HWND_OFFSET  0x500000ULL
#define RT_HANDLE_GDI_OFFSET   0x600000ULL
#define RT_HANDLE_MENU_OFFSET  0x700000ULL
#define RT_MAX_WND_CLASSES 64
#define RT_MAX_WINDOWS     128
#define RT_MAX_GDI_OBJS    256
#define RT_MAX_MENUS       64
#define RT_MAX_MENU_ITEMS  64
#define RT_MSG_QUEUE_CAP   256

#define RT_WM_CREATE   0x0001u
#define RT_WM_DESTROY  0x0002u
#define RT_WM_SIZE     0x0005u
#define RT_WM_SETTEXT  0x000Cu
#define RT_WM_GETTEXT  0x000Du
#define RT_WM_PAINT    0x000Fu
#define RT_WM_CLOSE    0x0010u
#define RT_WM_QUIT     0x0012u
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
    int32_t x, y, w, h;
    bool visible;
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
#endif
} RtWindow;

typedef struct {
    uint64_t hwnd;
    uint32_t msg;
    uint64_t wparam;
    uint64_t lparam;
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

static RtWndClass g_wnd_classes[RT_MAX_WND_CLASSES];
static RtWindow g_windows[RT_MAX_WINDOWS];
static RtGdiObj g_gdi_objs[RT_MAX_GDI_OBJS];
static RtMenu g_menus[RT_MAX_MENUS];
static RtQueuedMsg g_msg_queue[RT_MSG_QUEUE_CAP];
static int g_msg_head = 0, g_msg_tail = 0, g_msg_count = 0;
static bool g_quit_posted = false;
static int g_quit_code = 0;
static RtPaintDc g_active_dc;
static bool g_in_paint = false;

static bool rt_gui_is_headless(void) {
#ifdef __APPLE__
    const char *env = getenv("ROSETTOST_HEADLESS_GUI");
    return (env && env[0] != '\0' && strcmp(env, "0") != 0);
#else
    return true;
#endif
}

static void rt_gui_enqueue(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    if (g_msg_count >= RT_MSG_QUEUE_CAP) return;
    g_msg_queue[g_msg_tail].hwnd = hwnd;
    g_msg_queue[g_msg_tail].msg = msg;
    g_msg_queue[g_msg_tail].wparam = wp;
    g_msg_queue[g_msg_tail].lparam = lp;
    g_msg_tail = (g_msg_tail + 1) % RT_MSG_QUEUE_CAP;
    g_msg_count++;
}

static bool rt_gui_dequeue(RtQueuedMsg *out, bool remove) {
    if (g_msg_count == 0) return false;
    *out = g_msg_queue[g_msg_head];
    if (remove) {
        g_msg_head = (g_msg_head + 1) % RT_MSG_QUEUE_CAP;
        g_msg_count--;
    }
    return true;
}

static RtWindow *rt_gui_get_window(uint64_t hwnd) {
    if (hwnd < RT_HANDLE_HWND_OFFSET || hwnd >= RT_HANDLE_HWND_OFFSET + RT_MAX_WINDOWS) return NULL;
    RtWindow *w = &g_windows[hwnd - RT_HANDLE_HWND_OFFSET];
    return w->in_use ? w : NULL;
}

static uint64_t rt_gui_call_wndproc(uint64_t wndproc_va, uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    if (wndproc_va == 0) return 0;
    const size_t stack_size = 512 * 1024;
    void *stk = mmap(NULL, stack_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (stk == MAP_FAILED) return 0;
    CpuState cb;
    memset(&cb, 0, sizeof(cb));
    cb.rsp = ((uint64_t)(uintptr_t)stk + stack_size - 0x100ULL) & ~0xFULL;
    cb.rcx = hwnd;
    cb.rdx = (uint64_t)msg;
    cb.r8 = wp;
    cb.r9 = lp;
    cb.rsp -= 32;
    rt_call_indirect(&cb, wndproc_va, 0ULL);
    munmap(stk, stack_size);
    return cb.rax;
}

static uint64_t rt_win_destroy_window(uint64_t hwnd);

static uint64_t rt_win_def_window_proc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    (void)wp; (void)lp;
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

#ifdef __APPLE__
static bool g_nsapp_ready = false;

static void rt_nsapp_ensure(void) {
    if (g_nsapp_ready || rt_gui_is_headless()) return;
    @autoreleasepool {
        NSApplication *app = [NSApplication sharedApplication];
        [app setActivationPolicy:NSApplicationActivationPolicyRegular];
        [app finishLaunching];
    }
    g_nsapp_ready = true;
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
    NSWindow *nsw = (__bridge NSWindow *)w->ns_window;
    NSRect cr = [[nsw contentView] bounds];
    w->w = (int32_t)cr.size.width;
    w->h = (int32_t)cr.size.height;
    uint64_t lp = ((uint64_t)(uint16_t)w->h << 16) | (uint16_t)w->w;
    rt_gui_enqueue(self.hwnd, RT_WM_SIZE, 0, lp);
}
- (void)onControlClicked:(id)sender {
    if ([sender respondsToSelector:@selector(tag)]) {
        NSInteger cid = [sender tag];
        rt_gui_enqueue(self.hwnd, RT_WM_COMMAND, (uint64_t)(uint16_t)cid, 0);
    }
}
- (void)onMenuItemClicked:(NSMenuItem *)sender {
    rt_gui_enqueue(self.hwnd, RT_WM_COMMAND, (uint64_t)(uint16_t)[sender tag], 0);
}
@end

@interface RtContentView : NSView
@property (nonatomic, assign) uint64_t hwnd;
@end

@implementation RtContentView
- (BOOL)isFlipped { return YES; }
- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    RtWindow *w = rt_gui_get_window(self.hwnd);
    if (!w || !w->wndproc_va) return;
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
}
@end

static void rt_colorref_to_rgb(uint32_t cr, CGFloat *r, CGFloat *g, CGFloat *b) {
    *r = (CGFloat)(cr & 0xFFu) / 255.0;
    *g = (CGFloat)((cr >> 8) & 0xFFu) / 255.0;
    *b = (CGFloat)((cr >> 16) & 0xFFu) / 255.0;
}
#endif

static uint64_t rt_gui_register_class_common(const char *name, uint64_t wndproc_va, uint32_t style, uint64_t hbr_bg) {
    if (!name || !*name) return 0;
    for (size_t i = 0; i < RT_MAX_WND_CLASSES; i++) {
        if (g_wnd_classes[i].in_use && strcasecmp(g_wnd_classes[i].name, name) == 0) {
            g_wnd_classes[i].wndproc_va = wndproc_va;
            g_wnd_classes[i].style = style;
            g_wnd_classes[i].hbr_bg = hbr_bg;
            return (uint64_t)(i + 1);
        }
    }
    for (size_t i = 0; i < RT_MAX_WND_CLASSES; i++) {
        if (!g_wnd_classes[i].in_use) {
            g_wnd_classes[i].in_use = true;
            snprintf(g_wnd_classes[i].name, sizeof(g_wnd_classes[i].name), "%s", name);
            g_wnd_classes[i].wndproc_va = wndproc_va;
            g_wnd_classes[i].style = style;
            g_wnd_classes[i].hbr_bg = hbr_bg;
            return (uint64_t)(i + 1);
        }
    }
    return 0;
}

static uint64_t rt_win_register_class_ex_a(const uint8_t *wc) {
    if (!wc) return 0;
    uint32_t style = 0; uint64_t proc = 0, bg = 0, name_ptr = 0;
    memcpy(&style, wc + 4, 4);
    memcpy(&proc, wc + 8, 8);
    memcpy(&bg, wc + 48, 8);
    memcpy(&name_ptr, wc + 64, 8);
    return rt_gui_register_class_common((const char*)(uintptr_t)name_ptr, proc, style, bg);
}

static uint64_t rt_win_register_class_ex_w(const uint8_t *wc) {
    if (!wc) return 0;
    uint32_t style = 0; uint64_t proc = 0, bg = 0, name_ptr = 0;
    memcpy(&style, wc + 4, 4);
    memcpy(&proc, wc + 8, 8);
    memcpy(&bg, wc + 48, 8);
    memcpy(&name_ptr, wc + 64, 8);
    char utf8[128];
    if (!name_ptr || !rt_utf16_to_utf8((const uint16_t*)(uintptr_t)name_ptr, utf8, sizeof(utf8))) return 0;
    return rt_gui_register_class_common(utf8, proc, style, bg);
}

static uint64_t rt_win_register_class_a(const uint8_t *wc) {
    if (!wc) return 0;
    uint32_t style = 0; uint64_t proc = 0, bg = 0, name_ptr = 0;
    memcpy(&style, wc + 0, 4);
    memcpy(&proc, wc + 8, 8);
    memcpy(&bg, wc + 48, 8);
    memcpy(&name_ptr, wc + 64, 8);
    return rt_gui_register_class_common((const char*)(uintptr_t)name_ptr, proc, style, bg);
}

static uint64_t rt_win_register_class_w(const uint8_t *wc) {
    if (!wc) return 0;
    uint32_t style = 0; uint64_t proc = 0, bg = 0, name_ptr = 0;
    memcpy(&style, wc + 0, 4);
    memcpy(&proc, wc + 8, 8);
    memcpy(&bg, wc + 48, 8);
    memcpy(&name_ptr, wc + 64, 8);
    char utf8[128];
    if (!name_ptr || !rt_utf16_to_utf8((const uint16_t*)(uintptr_t)name_ptr, utf8, sizeof(utf8))) return 0;
    return rt_gui_register_class_common(utf8, proc, style, bg);
}

static uint64_t rt_win_create_window_common(
    const char *cls_name, const char *title, uint32_t style,
    int32_t x, int32_t y, int32_t w, int32_t h,
    uint64_t parent_hwnd, uint64_t hmenu_or_id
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
    if (idx == RT_MAX_WINDOWS) return 0;

    RtWindow *win = &g_windows[idx];
    memset(win, 0, sizeof(*win));
    win->in_use = true;
    win->hwnd = RT_HANDLE_HWND_OFFSET + idx;
    win->parent_hwnd = parent_hwnd;
    win->wndproc_va = proc;
    win->control_id = hmenu_or_id;
    win->style = style;
    win->x = x; win->y = y; win->w = w; win->h = h;
    win->visible = (style & 0x10000000u) != 0; /* WS_VISIBLE */
    win->enabled = true;
    win->needs_paint = true;
    win->is_button = is_btn;
    win->is_edit = is_edit;
    win->is_static = is_static;
    snprintf(win->class_name, sizeof(win->class_name), "%s", cls_name);
    snprintf(win->title, sizeof(win->title), "%s", title ? title : "");

#ifdef __APPLE__
    if (!rt_gui_is_headless()) {
        rt_nsapp_ensure();
        @autoreleasepool {
            NSString *nsTitle = [NSString stringWithUTF8String:win->title] ?: @"";
            if (parent_hwnd == 0) {
                NSRect frame = NSMakeRect(x, y, w, h);
                NSWindowStyleMask mask = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
                    | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable;
                NSWindow *nsw = [[NSWindow alloc] initWithContentRect:frame
                                                            styleMask:mask
                                                              backing:NSBackingStoreBuffered
                                                                defer:NO];
                [nsw setTitle:nsTitle];
                RtWindowDelegate *del = [[RtWindowDelegate alloc] init];
                del.hwnd = win->hwnd;
                [nsw setDelegate:del];
                RtContentView *cv = [[RtContentView alloc] initWithFrame:NSMakeRect(0, 0, w, h)];
                cv.hwnd = win->hwnd;
                [nsw setContentView:cv];
                win->ns_window = (__bridge_retained void *)nsw;
                win->ns_view = (__bridge_retained void *)cv;
                win->ns_delegate = (__bridge_retained void *)del;
            } else {
                RtWindow *parent = rt_gui_get_window(parent_hwnd);
                if (parent && parent->ns_view) {
                    NSView *pview = (__bridge NSView *)parent->ns_view;
                    RtWindowDelegate *pdel = (__bridge RtWindowDelegate *)parent->ns_delegate;
                    NSRect rect = NSMakeRect(x, y, w, h);
                    if (is_btn) {
                        NSButton *btn = [NSButton buttonWithTitle:nsTitle target:pdel action:@selector(onControlClicked:)];
                        [btn setFrame:rect];
                        [btn setTag:(NSInteger)hmenu_or_id];
                        [pview addSubview:btn];
                        win->ns_view = (__bridge_retained void *)btn;
                    } else if (is_edit) {
                        NSTextField *tf = [[NSTextField alloc] initWithFrame:rect];
                        [tf setStringValue:nsTitle];
                        [tf setEditable:YES];
                        [tf setBezeled:YES];
                        [pview addSubview:tf];
                        win->ns_view = (__bridge_retained void *)tf;
                    } else if (is_static) {
                        NSTextField *lbl = [NSTextField labelWithString:nsTitle];
                        [lbl setFrame:rect];
                        [pview addSubview:lbl];
                        win->ns_view = (__bridge_retained void *)lbl;
                    }
                }
            }
        }
    }
#endif

    if (win->wndproc_va) {
        int64_t r = (int64_t)rt_gui_dispatch_to_window(win, RT_WM_CREATE, 0, 0);
        if (r == -1) {
            rt_win_destroy_window(win->hwnd);
            return 0;
        }
    }
    return win->hwnd;
}

static uint64_t rt_win_create_window_ex_a(
    uint64_t cls_arg, const char *title, uint32_t style,
    int32_t x, int32_t y, int32_t w, int32_t h,
    uint64_t parent, uint64_t hmenu
) {
    const char *cls = NULL;
    if (cls_arg > 0 && cls_arg <= RT_MAX_WND_CLASSES) {
        if (g_wnd_classes[cls_arg - 1].in_use) cls = g_wnd_classes[cls_arg - 1].name;
    } else {
        cls = (const char*)(uintptr_t)cls_arg;
    }
    return rt_win_create_window_common(cls, title, style, x, y, w, h, parent, hmenu);
}

static uint64_t rt_win_create_window_ex_w(
    uint64_t cls_arg, const uint16_t *wtitle, uint32_t style,
    int32_t x, int32_t y, int32_t w, int32_t h,
    uint64_t parent, uint64_t hmenu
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
    return rt_win_create_window_common(cls, title_buf, style, x, y, w, h, parent, hmenu);
}

static uint64_t rt_win_show_window(uint64_t hwnd, int32_t cmd_show) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (!w) return 0;
    bool was = w->visible;
    w->visible = (cmd_show != 0);
#ifdef __APPLE__
    if (!rt_gui_is_headless() && w->ns_window) {
        @autoreleasepool {
            NSWindow *nsw = (__bridge NSWindow *)w->ns_window;
            if (cmd_show == 0) {
                [nsw orderOut:nil];
            } else {
                [nsw makeKeyAndOrderFront:nil];
                [[NSApplication sharedApplication] activateIgnoringOtherApps:YES];
            }
        }
    }
#endif
    if (w->visible && w->needs_paint) rt_gui_enqueue(hwnd, RT_WM_PAINT, 0, 0);
    return was ? 1ULL : 0ULL;
}

static uint64_t rt_win_update_window(uint64_t hwnd) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (!w) return 0;
#ifdef __APPLE__
    if (!rt_gui_is_headless() && w->ns_view) {
        @autoreleasepool {
            NSView *v = (__bridge NSView *)w->ns_view;
            [v displayIfNeeded];
        }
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
#ifdef __APPLE__
    if (w->ns_window) {
        @autoreleasepool {
            NSWindow *nsw = (__bridge_transfer NSWindow *)w->ns_window;
            [nsw setDelegate:nil];
            [nsw orderOut:nil];
            [nsw close];
        }
        w->ns_window = NULL;
    }
    if (w->ns_view) {
        @autoreleasepool {
            NSView *v = (__bridge_transfer NSView *)w->ns_view;
            [v removeFromSuperview];
        }
        w->ns_view = NULL;
    }
    if (w->ns_delegate) {
        @autoreleasepool {
            id del = (__bridge_transfer id)w->ns_delegate;
            (void)del;
        }
        w->ns_delegate = NULL;
    }
#endif
    w->in_use = false;
    return 1;
}

static void rt_gui_write_msg_struct(uint8_t *dst, uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    memset(dst, 0, 48);
    memcpy(dst + 0, &hwnd, 8);
    memcpy(dst + 8, &msg, 4);
    memcpy(dst + 16, &wp, 8);
    memcpy(dst + 24, &lp, 8);
}

static uint64_t rt_win_get_message(uint8_t *msg_buf) {
    if (!msg_buf) return (uint64_t)-1LL;
    for (;;) {
        RtQueuedMsg qm;
        if (rt_gui_dequeue(&qm, true)) {
            rt_gui_write_msg_struct(msg_buf, qm.hwnd, qm.msg, qm.wparam, qm.lparam);
            return (qm.msg == RT_WM_QUIT) ? 0ULL : 1ULL;
        }
        if (g_quit_posted) {
            rt_gui_write_msg_struct(msg_buf, 0, RT_WM_QUIT, (uint64_t)(uint32_t)g_quit_code, 0);
            return 0ULL;
        }
#ifdef __APPLE__
        if (!rt_gui_is_headless()) {
            rt_nsapp_ensure();
            @autoreleasepool {
                NSEvent *ev = [NSApp nextEventMatchingMask:NSEventMaskAny
                                                 untilDate:[NSDate dateWithTimeIntervalSinceNow:0.02]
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
        /* Headless fallback: auto-close remaining visible windows if no messages remain, then quit cleanly. */
        bool closed_any = false;
        for (size_t i = 0; i < RT_MAX_WINDOWS; i++) {
            if (g_windows[i].in_use && g_windows[i].parent_hwnd == 0) {
                rt_gui_enqueue(g_windows[i].hwnd, RT_WM_CLOSE, 0, 0);
                closed_any = true;
                break;
            }
        }
        if (!closed_any) {
            rt_gui_write_msg_struct(msg_buf, 0, RT_WM_QUIT, 0, 0);
            return 0ULL;
        }
    }
}

static uint64_t rt_win_peek_message(uint8_t *msg_buf, uint32_t remove_flags) {
    if (!msg_buf) return 0;
#ifdef __APPLE__
    if (!rt_gui_is_headless()) {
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
    if (rt_gui_dequeue(&qm, (remove_flags & 1u) != 0)) {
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
    RtWindow *w = rt_gui_get_window(hwnd);
    return rt_gui_dispatch_to_window(w, msg, wp, lp);
}

static uint64_t rt_win_set_window_text_a(uint64_t hwnd, const char *text) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (!w) return 0;
    snprintf(w->title, sizeof(w->title), "%s", text ? text : "");
#ifdef __APPLE__
    if (!rt_gui_is_headless()) {
        @autoreleasepool {
            NSString *ns = [NSString stringWithUTF8String:w->title] ?: @"";
            if (w->ns_window) {
                [(__bridge NSWindow *)w->ns_window setTitle:ns];
            } else if (w->ns_view) {
                id ctrl = (__bridge id)w->ns_view;
                if ([ctrl isKindOfClass:[NSButton class]]) [(NSButton *)ctrl setTitle:ns];
                else if ([ctrl isKindOfClass:[NSTextField class]]) [(NSTextField *)ctrl setStringValue:ns];
            }
        }
    }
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
    if (!rt_gui_is_headless() && w->ns_view) {
        @autoreleasepool {
            id ctrl = (__bridge id)w->ns_view;
            if ([ctrl isKindOfClass:[NSTextField class]]) {
                const char *u = [[(NSTextField *)ctrl stringValue] UTF8String];
                if (u) snprintf(w->title, sizeof(w->title), "%s", u);
            }
        }
    }
#else
    (void)w;
#endif
}

static uint64_t rt_win_get_window_text_a(uint64_t hwnd, char *buf, int32_t cap) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (!w || !buf || cap <= 0) return 0;
    rt_gui_sync_title_from_native(w);
    size_t len = strlen(w->title);
    size_t copy = (len < (size_t)(cap - 1)) ? len : (size_t)(cap - 1);
    memcpy(buf, w->title, copy);
    buf[copy] = '\0';
    return (uint64_t)copy;
}

static uint64_t rt_win_get_window_text_w(uint64_t hwnd, uint16_t *buf, int32_t cap) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (!w || !buf || cap <= 0) return 0;
    rt_gui_sync_title_from_native(w);
    size_t need = rt_utf8_to_utf16_n(w->title, -1, NULL, 0);
    size_t written = rt_utf8_to_utf16_n(w->title, -1, buf, (size_t)cap);
    if (need > (size_t)cap) { buf[cap - 1] = 0; return (uint64_t)(cap - 1); }
    return (uint64_t)(written > 0 ? written - 1 : 0);
}

static uint64_t rt_win_get_window_text_len_a(uint64_t hwnd) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (!w) return 0;
    rt_gui_sync_title_from_native(w);
    return (uint64_t)strlen(w->title);
}

static uint64_t rt_win_get_window_text_len_w(uint64_t hwnd) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (!w) return 0;
    rt_gui_sync_title_from_native(w);
    size_t need = rt_utf8_to_utf16_n(w->title, -1, NULL, 0);
    return (uint64_t)(need > 0 ? need - 1 : 0);
}

static uint64_t rt_win_send_message_a(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (!w) return 0;
    if (msg == RT_WM_SETTEXT) return rt_win_set_window_text_a(hwnd, (const char*)(uintptr_t)lp);
    if (msg == RT_WM_GETTEXT) return rt_win_get_window_text_a(hwnd, (char*)(uintptr_t)lp, (int32_t)wp);
    return rt_gui_dispatch_to_window(w, msg, wp, lp);
}

static uint64_t rt_win_send_message_w(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (!w) return 0;
    if (msg == RT_WM_SETTEXT) return rt_win_set_window_text_w(hwnd, (const uint16_t*)(uintptr_t)lp);
    if (msg == RT_WM_GETTEXT) return rt_win_get_window_text_w(hwnd, (uint16_t*)(uintptr_t)lp, (int32_t)wp);
    return rt_gui_dispatch_to_window(w, msg, wp, lp);
}

static uint64_t rt_win_get_client_rect(uint64_t hwnd, int32_t *rc) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (!w || !rc) return 0;
    rc[0] = 0; rc[1] = 0; rc[2] = w->w; rc[3] = w->h;
    return 1;
}

static uint64_t rt_win_get_window_rect(uint64_t hwnd, int32_t *rc) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (!w || !rc) return 0;
    rc[0] = w->x; rc[1] = w->y; rc[2] = w->x + w->w; rc[3] = w->y + w->h;
    return 1;
}

static uint64_t rt_win_move_window(uint64_t hwnd, int32_t x, int32_t y, int32_t width, int32_t height) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (!w) return 0;
    w->x = x; w->y = y; w->w = width; w->h = height;
#ifdef __APPLE__
    if (!rt_gui_is_headless() && w->ns_view && w->parent_hwnd != 0) {
        @autoreleasepool {
            [(__bridge NSView *)w->ns_view setFrame:NSMakeRect(x, y, width, height)];
        }
    }
#endif
    return 1;
}

static uint64_t rt_win_invalidate_rect(uint64_t hwnd) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (!w) return 0;
    w->needs_paint = true;
#ifdef __APPLE__
    if (!rt_gui_is_headless() && w->ns_view) {
        @autoreleasepool {
            [(__bridge NSView *)w->ns_view setNeedsDisplay:YES];
        }
        return 1;
    }
#endif
    rt_gui_enqueue(hwnd, RT_WM_PAINT, 0, 0);
    return 1;
}

static uint64_t rt_win_get_dlg_item(uint64_t parent_hwnd, int32_t cid) {
    for (size_t i = 0; i < RT_MAX_WINDOWS; i++) {
        if (g_windows[i].in_use && g_windows[i].parent_hwnd == parent_hwnd
            && (int32_t)g_windows[i].control_id == cid) {
            return g_windows[i].hwnd;
        }
    }
    return 0;
}

static uint64_t rt_win_enable_window(uint64_t hwnd, int32_t enable) {
    RtWindow *w = rt_gui_get_window(hwnd);
    if (!w) return 0;
    bool prev_disabled = !w->enabled;
    w->enabled = (enable != 0);
#ifdef __APPLE__
    if (!rt_gui_is_headless() && w->ns_view) {
        @autoreleasepool {
            id ctrl = (__bridge id)w->ns_view;
            if ([ctrl isKindOfClass:[NSControl class]]) [(NSControl *)ctrl setEnabled:w->enabled];
        }
    }
#endif
    return prev_disabled ? 1ULL : 0ULL;
}

/* --- GDI / CoreGraphics --- */
static uint64_t rt_win_alloc_gdi(int kind, uint32_t colorref, int width) {
    for (size_t i = 0; i < RT_MAX_GDI_OBJS; i++) {
        if (!g_gdi_objs[i].in_use) {
            g_gdi_objs[i].in_use = true;
            g_gdi_objs[i].kind = kind;
            g_gdi_objs[i].colorref = colorref;
            g_gdi_objs[i].width = width;
            return RT_HANDLE_GDI_OFFSET + i;
        }
    }
    return 0;
}

static RtGdiObj *rt_win_get_gdi(uint64_t h) {
    if (h < RT_HANDLE_GDI_OFFSET || h >= RT_HANDLE_GDI_OFFSET + RT_MAX_GDI_OBJS) return NULL;
    RtGdiObj *o = &g_gdi_objs[h - RT_HANDLE_GDI_OFFSET];
    return o->in_use ? o : NULL;
}

static uint64_t rt_win_get_stock_object(int32_t stock) {
    switch (stock) {
    case 0: return rt_win_alloc_gdi(1, 0x00FFFFFFu, 1); /* WHITE_BRUSH */
    case 1: return rt_win_alloc_gdi(1, 0x00C0C0C0u, 1); /* LTGRAY_BRUSH */
    case 2: return rt_win_alloc_gdi(1, 0x00808080u, 1); /* GRAY_BRUSH */
    case 3: return rt_win_alloc_gdi(1, 0x00404040u, 1); /* DKGRAY_BRUSH */
    case 4: return rt_win_alloc_gdi(1, 0x00000000u, 1); /* BLACK_BRUSH */
    case 6: return rt_win_alloc_gdi(2, 0x00FFFFFFu, 1); /* WHITE_PEN */
    case 7: return rt_win_alloc_gdi(2, 0x00000000u, 1); /* BLACK_PEN */
    default: return rt_win_alloc_gdi(1, 0x00F0F0F0u, 1);
    }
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
    int32_t rc[4] = { 0, 0, w->w, w->h };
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

static uint64_t rt_win_draw_text_a(uint64_t hdc, const char *s, int32_t len, const int32_t *rc) {
    if (!hdc || !s || !rc) return 0;
    rt_win_text_out_a(hdc, rc[0], rc[1], s, len);
    return 16; /* nominal line height in pixels */
}

static uint64_t rt_win_draw_text_w(uint64_t hdc, const uint16_t *ws, int32_t len, const int32_t *rc) {
    if (!hdc || !ws || !rc) return 0;
    rt_win_text_out_w(hdc, rc[0], rc[1], ws, len);
    return 16;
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
    for (size_t i = 0; i < RT_MAX_MENUS; i++) {
        if (!g_menus[i].in_use) {
            memset(&g_menus[i], 0, sizeof(g_menus[i]));
            g_menus[i].in_use = true;
            g_menus[i].is_popup = popup;
            return RT_HANDLE_MENU_OFFSET + i;
        }
    }
    return 0;
}

static uint64_t rt_win_append_menu_a(uint64_t hmenu, uint32_t flags, uint64_t id_or_sub, const char *title) {
    if (hmenu < RT_HANDLE_MENU_OFFSET || hmenu >= RT_HANDLE_MENU_OFFSET + RT_MAX_MENUS) return 0;
    RtMenu *m = &g_menus[hmenu - RT_HANDLE_MENU_OFFSET];
    if (!m->in_use || m->item_count >= RT_MAX_MENU_ITEMS) return 0;
    RtMenuItem *it = &m->items[m->item_count++];
    it->flags = flags;
    it->id_or_sub = id_or_sub;
    snprintf(it->title, sizeof(it->title), "%s", title ? title : "");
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
    if (!rt_gui_is_headless()) {
        rt_nsapp_ensure();
        @autoreleasepool {
            NSMenu *bar = [[NSMenu alloc] initWithTitle:@""];
            NSMenuItem *appItem = [[NSMenuItem alloc] init];
            NSMenu *appMenu = [[NSMenu alloc] initWithTitle:[NSString stringWithUTF8String:g_app_name ?: "App"]];
            [appMenu addItemWithTitle:@"Quit" action:@selector(terminate:) keyEquivalent:@"q"];
            [appItem setSubmenu:appMenu];
            [bar addItem:appItem];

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
    }
#endif
    return 1;
}
"#;
