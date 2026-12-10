/* ============================ AppKit integration (macOS) ============================
   A top-level window is an NSWindow whose content view shows the window's backing surface:
   the window area below the title bar, non-client parts such as scroll bars included. The
   window procedure paints into the surface through GDI; AppKit only displays it. AppKit
   events become Windows input messages for the window under the mouse or with the focus.
   Windows screen coordinates start at the top-left of the main screen's visible area (just
   below the menu bar) and grow down.

   AppKit runs on the main thread. GetMessage on the main thread waits in
   -[NSApp nextEventMatchingMask:], which also runs blocks other threads queue for the main
   thread. Windows owned by other threads get their input through their own queues. */

static bool rt_gui_headless(void) {
#ifdef __APPLE__
    static int h = -1;
    if (h < 0) { const char *e = getenv("ROSETTOST_HEADLESS_GUI"); h = (e && *e && strcmp(e, "0") != 0) ? 1 : 0; }
    return h == 1;
#else
    return true;
#endif
}

/* Whether the app may make itself the active app. Not while ROSETTOST_GUI_SCRIPT drives it: the
   script sends its input straight to the app's views, so the app stays in the background and
   the keyboard stays with whatever app the person at the Mac is using. */
static __attribute__((unused)) bool rt_ns_may_activate(void) {
    static int a = -1;
    if (a < 0) { const char *e = getenv("ROSETTOST_GUI_SCRIPT"); a = (e && *e) ? 0 : 1; }
    return a == 1;
}

static bool rt_gui_selftest(void) {
    const char *e = getenv("ROSETTOST_GUI_SELFTEST");
    return e && *e && strcmp(e, "0") != 0;
}

static void rt_gui_main_thread_init(void) {
    if (g_main_tid) return;
#ifdef __APPLE__
    if (pthread_main_np()) g_main_tid = (uint32_t)rt_thread_id();
#else
    if ((pid_t)syscall(SYS_gettid) == getpid()) g_main_tid = (uint32_t)rt_thread_id();
#endif
}

#ifndef __APPLE__
static void rt_platform_wake(void) {}
static bool rt_platform_active(void) { return false; }
static bool rt_platform_pump(uint64_t deadline_ns) { (void)deadline_ns; return false; }
static void rt_platform_create(RtWnd *w) {
    if (!w || rt_wnd_is_child(w)) return;
    w->surf = rt_surf_new(RT_MAX(1, w->wr.r - w->wr.l), RT_MAX(1, w->wr.b - w->wr.t - w->caption_h), 1);
    w->surf->hwnd = w->hwnd;
}
static void rt_platform_destroy(RtWnd *w) { if (w && w->surf) { rt_surf_free(w->surf); w->surf = NULL; } }
static void rt_platform_show(RtWnd *w, bool show, bool activate) { (void)w; (void)show; (void)activate; }
static void rt_platform_set_frame(RtWnd *w) {
    if (w && w->surf) rt_surf_resize(w->surf, RT_MAX(1, w->wr.r - w->wr.l), RT_MAX(1, w->wr.b - w->wr.t - w->caption_h), 1, 0xFFFFFFu);
}
static void rt_platform_set_title(RtWnd *w) { (void)w; }
static void rt_platform_set_menu(RtWnd *w) { (void)w; }
static void rt_platform_make_key(RtWnd *w) { (void)w; }
static void rt_platform_set_cursor(uint64_t hcur) { (void)hcur; }
static void rt_gui_surface_damaged(RtSurf *s, RtRect px) { (void)s; (void)px; }
static void rt_screen_work_area(RtRect *r) { *r = rt_rect(0, 0, 1440, 875); }
static void rt_screen_rect(RtRect *r) { *r = rt_rect(0, -25, 1440, 875); }
static int rt_gui_caption_height(uint32_t style, uint32_t exstyle) {
    (void)exstyle;
    return ((style & WS_CAPTION) == WS_CAPTION) ? 28 : 0;
}
static void rt_platform_beep(void) {}
static void rt_platform_popup_menu(uint64_t hmenu, uint64_t hwnd, int x, int y, uint32_t flags, uint64_t *chosen) { (void)hmenu; (void)hwnd; (void)x; (void)y; (void)flags; *chosen = 0; }
static void rt_platform_menus_changed(uint64_t hwnd) { (void)hwnd; }
static bool rt_platform_private_msg(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) { (void)hwnd; (void)msg; (void)wp; (void)lp; return false; }
static void rt_nsapp_ensure(void) {}
#else

static bool g_ns_ready = false;
static bool g_ns_pumping = false;

/* AppKit rectangle the Windows coordinate space maps onto: the primary screen's visible frame. */
static NSRect rt_ns_area(void) {
    NSArray<NSScreen *> *screens = [NSScreen screens];
    return [screens count] > 0 ? [screens[0] visibleFrame] : NSMakeRect(0, 0, 1440, 875);
}
static void rt_screen_work_area(RtRect *r) {
    if (rt_gui_headless()) { *r = rt_rect(0, 0, 1440, 875); return; }
    NSRect a = rt_ns_area();
    *r = rt_rect(0, 0, (int32_t)a.size.width, (int32_t)a.size.height);
}
static void rt_screen_rect(RtRect *r) {
    if (rt_gui_headless()) { *r = rt_rect(0, -25, 1440, 875); return; }
    NSArray<NSScreen *> *screens = [NSScreen screens];
    NSRect f = [screens count] > 0 ? [screens[0] frame] : NSMakeRect(0, 0, 1440, 900);
    NSRect a = rt_ns_area();
    int32_t l = (int32_t)(f.origin.x - a.origin.x), t = (int32_t)((a.origin.y + a.size.height) - (f.origin.y + f.size.height));
    *r = rt_rect(l, t, l + (int32_t)f.size.width, t + (int32_t)f.size.height);
}

static NSWindowStyleMask rt_ns_style(uint32_t style, uint32_t exstyle) {
    (void)exstyle;
    NSWindowStyleMask m = 0;
    if ((style & WS_CAPTION) == WS_CAPTION) {
        m |= NSWindowStyleMaskTitled;
        if (style & WS_SYSMENU) m |= NSWindowStyleMaskClosable;
        if (style & 0x00020000u) m |= NSWindowStyleMaskMiniaturizable; /* WS_MINIMIZEBOX */
    }
    if (style & WS_THICKFRAME) m |= NSWindowStyleMaskResizable;
    if (!m) m = NSWindowStyleMaskBorderless;
    return m;
}
static int rt_gui_caption_height(uint32_t style, uint32_t exstyle) {
    if ((style & WS_CAPTION) != WS_CAPTION) return 0;
    if (rt_gui_headless()) return 28;
    NSRect c = NSMakeRect(0, 0, 400, 300);
    NSRect f = [NSWindow frameRectForContentRect:c styleMask:rt_ns_style(style, exstyle)];
    return (int)lround(f.size.height - c.size.height);
}

/* Windows outer rectangle -> AppKit frame. */
static NSRect rt_ns_frame_for(RtWnd *w) {
    NSRect a = rt_ns_area();
    RtGuiRect f = rt_gui_frame_from_win((RtGuiRect){ a.origin.x, a.origin.y, a.size.width, a.size.height },
                                        w->wr.l, w->wr.t, w->wr.r - w->wr.l, w->wr.b - w->wr.t);
    return NSMakeRect(f.x, f.y, f.w, f.h);
}

static void rt_platform_beep(void) { if (!rt_gui_headless()) NSBeep(); }

static void rt_nsapp_ensure(void);
static void rt_script_start(void); /* script.c */

/* ---- the content view ---- */
@interface RtGuiView : NSView <NSTextInputClient>
@property (nonatomic, assign) uint64_t hwnd;
@end

@interface RtGuiWindow : NSWindow
@property (nonatomic, assign) uint64_t hwnd;
@end
@implementation RtGuiWindow
- (BOOL)canBecomeKeyWindow { return YES; }
- (BOOL)canBecomeMainWindow { return YES; }
@end

@interface RtGuiDelegate : NSObject <NSWindowDelegate>
@property (nonatomic, assign) uint64_t hwnd;
@end

/* Set while a thread applies a frame AppKit already has, so the change isn't sent back. */
static _Thread_local bool g_in_platform_sync = false;
static void rt_gui_selftest_after_paint(RtWnd *w);
static void rt_menu_selftest_print(void);

static void rt_input_mouse(RtWnd *top, NSEvent *ev, uint32_t kind);
static void rt_input_key(RtWnd *top, NSEvent *ev, bool down, RtGuiView *view);

/* shell.c: files dropped from Finder become WM_DROPFILES */
static uint64_t rt_drop_target(uint64_t top, NSPoint p);
static BOOL rt_drop_perform(uint64_t top, NSPoint p, NSPasteboard *pb);
/* ole_dnd.c: drags over windows with an OLE drop target */
static bool rt_ole_appkit_drag(uint64_t top, int kind, NSPoint p, id<NSDraggingInfo> info, NSDragOperation *op);
static void rt_platform_accept_files(RtWnd *w);

static _Thread_local uint16_t g_text_buf[64];
static _Thread_local int g_text_n = -1; /* >= 0 while a keyDown's interpretKeyEvents runs */

@implementation RtGuiView
- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent *)event { (void)event; return YES; }
- (BOOL)wantsUpdateLayer { return NO; }
- (void)drawRect:(NSRect)dirty {
    RtWnd *w = rt_wnd(self.hwnd);
    if (!w || !w->surf) return;
    RtSurf *s = w->surf;
    CGContextRef cg = [[NSGraphicsContext currentContext] CGContext];
    pthread_mutex_lock(&s->mu);
    int sc = s->scale;
    /* the dirty area in surface pixels */
    int x0 = RT_MAX(0, (int)floor(dirty.origin.x * sc)), y0 = RT_MAX(0, (int)floor(dirty.origin.y * sc));
    int x1 = RT_MIN(s->w, (int)ceil((dirty.origin.x + dirty.size.width) * sc)), y1 = RT_MIN(s->h, (int)ceil((dirty.origin.y + dirty.size.height) * sc));
    if (x1 > x0 && y1 > y0) {
        CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
        /* rows y0..y1-1 from column x0: the last row ends at x1, not at the end of the stride */
        size_t len = ((size_t)(y1 - y0 - 1) * (size_t)s->stride + (size_t)(x1 - x0)) * 4;
        CGDataProviderRef dp = CGDataProviderCreateWithData(NULL, rt_surf_row(s, y0) + x0, len, NULL);
        CGImageRef img = CGImageCreate((size_t)(x1 - x0), (size_t)(y1 - y0), 8, 32, (size_t)s->stride * 4, cs,
                                       (CGBitmapInfo)kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little, dp, NULL, false, kCGRenderingIntentDefault);
        if (img) {
            CGContextSaveGState(cg);
            CGContextSetInterpolationQuality(cg, kCGInterpolationNone);
            /* flipped view: draw the image upright */
            CGRect dst = CGRectMake((double)x0 / sc, (double)y0 / sc, (double)(x1 - x0) / sc, (double)(y1 - y0) / sc);
            CGContextTranslateCTM(cg, 0, dst.origin.y * 2 + dst.size.height);
            CGContextScaleCTM(cg, 1, -1);
            CGContextDrawImage(cg, dst, img);
            CGContextRestoreGState(cg);
            CGImageRelease(img);
        }
        CGDataProviderRelease(dp);
        CGColorSpaceRelease(cs);
    }
    pthread_mutex_unlock(&s->mu);
    if (rt_gui_selftest()) rt_gui_selftest_after_paint(w);
}
- (void)updateTrackingAreas {
    for (NSTrackingArea *t in [self trackingAreas]) [self removeTrackingArea:t];
    NSTrackingArea *ta = [[NSTrackingArea alloc] initWithRect:[self bounds]
        options:(NSTrackingMouseMoved | NSTrackingMouseEnteredAndExited | NSTrackingActiveAlways | NSTrackingInVisibleRect | NSTrackingCursorUpdate)
        owner:self userInfo:nil];
    [self addTrackingArea:ta];
    [super updateTrackingAreas];
}
- (void)cursorUpdate:(NSEvent *)event { (void)event; /* WM_SETCURSOR sets the cursor */ }
- (void)mouseDown:(NSEvent *)e { rt_input_mouse(rt_wnd(self.hwnd), e, 1); }
- (void)mouseUp:(NSEvent *)e { rt_input_mouse(rt_wnd(self.hwnd), e, 2); }
- (void)rightMouseDown:(NSEvent *)e { rt_input_mouse(rt_wnd(self.hwnd), e, 3); }
- (void)rightMouseUp:(NSEvent *)e { rt_input_mouse(rt_wnd(self.hwnd), e, 4); }
- (void)otherMouseDown:(NSEvent *)e { rt_input_mouse(rt_wnd(self.hwnd), e, 5); }
- (void)otherMouseUp:(NSEvent *)e { rt_input_mouse(rt_wnd(self.hwnd), e, 6); }
- (void)mouseMoved:(NSEvent *)e { rt_input_mouse(rt_wnd(self.hwnd), e, 0); }
- (void)mouseDragged:(NSEvent *)e { rt_input_mouse(rt_wnd(self.hwnd), e, 0); }
- (void)rightMouseDragged:(NSEvent *)e { rt_input_mouse(rt_wnd(self.hwnd), e, 0); }
- (void)otherMouseDragged:(NSEvent *)e { rt_input_mouse(rt_wnd(self.hwnd), e, 0); }
- (void)mouseExited:(NSEvent *)e { rt_input_mouse(rt_wnd(self.hwnd), e, 8); }
- (void)scrollWheel:(NSEvent *)e { rt_input_mouse(rt_wnd(self.hwnd), e, 7); }
- (void)keyDown:(NSEvent *)e { rt_input_key(rt_wnd(self.hwnd), e, true, self); }
- (void)keyUp:(NSEvent *)e { rt_input_key(rt_wnd(self.hwnd), e, false, self); }
- (void)flagsChanged:(NSEvent *)e { rt_input_key(rt_wnd(self.hwnd), e, true, self); }
- (BOOL)performKeyEquivalent:(NSEvent *)e {
    /* Command and Control shortcuts belong to the Windows app (its accelerators), except the
       ones AppKit's own menu handles (Quit). */
    NSEventModifierFlags f = [e modifierFlags];
    if ((f & NSEventModifierFlagCommand) && [[e charactersIgnoringModifiers] isEqualToString:@"q"]) return [super performKeyEquivalent:e];
    if ([[self window] firstResponder] != self) return [super performKeyEquivalent:e];
    if (f & (NSEventModifierFlagCommand | NSEventModifierFlagControl)) { rt_input_key(rt_wnd(self.hwnd), e, true, self); return YES; }
    return [super performKeyEquivalent:e];
}
- (void)keyUpForEquivalent:(NSEvent *)e { (void)e; }
/* NSTextInputClient: text from the keyboard, dead keys and input methods */
- (void)insertText:(id)string replacementRange:(NSRange)r {
    (void)r;
    NSString *s = [string isKindOfClass:[NSAttributedString class]] ? [(NSAttributedString *)string string] : (NSString *)string;
    NSUInteger n = [s length];
    if (g_text_n >= 0) {
        for (NSUInteger i = 0; i < n && g_text_n < 64; i++) g_text_buf[g_text_n++] = [s characterAtIndex:i];
        return;
    }
    /* committed input-method text: WM_IME_CHAR to the focus window */
    uint64_t target = g_focus ? g_focus : self.hwnd;
    for (NSUInteger i = 0; i < n; i++) rt_msg_post_input(target, WM_IME_CHAR, [s characterAtIndex:i], 1);
}
- (void)doCommandBySelector:(SEL)sel { (void)sel; }
- (void)setMarkedText:(id)s selectedRange:(NSRange)a replacementRange:(NSRange)b { (void)s; (void)a; (void)b; }
- (void)unmarkText {}
- (NSRange)selectedRange { return NSMakeRange(NSNotFound, 0); }
- (NSRange)markedRange { return NSMakeRange(NSNotFound, 0); }
- (BOOL)hasMarkedText { return NO; }
- (NSAttributedString *)attributedSubstringForProposedRange:(NSRange)r actualRange:(NSRangePointer)a { (void)r; (void)a; return nil; }
- (NSArray<NSAttributedStringKey> *)validAttributesForMarkedText { return @[]; }
- (NSRect)firstRectForCharacterRange:(NSRange)r actualRange:(NSRangePointer)a {
    (void)r; (void)a;
    NSRect wr = [[self window] convertRectToScreen:[self convertRect:NSMakeRect(g_caret.x, g_caret.y, 1, g_caret.h) toView:nil]];
    return wr;
}
- (NSUInteger)characterIndexForPoint:(NSPoint)p { (void)p; return NSNotFound; }
/* NSDraggingDestination: registered for windows that accept files or have an OLE drop target.
   An OLE drop target under the pointer comes first (ole_dnd.c), then WM_DROPFILES. */
- (NSDragOperation)rtDrag:(id<NSDraggingInfo>)s kind:(int)kind {
    NSPoint p = [self convertPoint:[s draggingLocation] fromView:nil];
    NSDragOperation op;
    if (rt_ole_appkit_drag(self.hwnd, kind, p, s, &op)) return op;
    return rt_drop_target(self.hwnd, p) ? NSDragOperationCopy : NSDragOperationNone;
}
- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)s { return [self rtDrag:s kind:0]; }
- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)s { return [self rtDrag:s kind:1]; }
- (void)draggingExited:(id<NSDraggingInfo>)s { NSDragOperation op; rt_ole_appkit_drag(self.hwnd, 2, NSZeroPoint, s, &op); }
- (BOOL)performDragOperation:(id<NSDraggingInfo>)s {
    NSPoint p = [self convertPoint:[s draggingLocation] fromView:nil];
    NSDragOperation op;
    if (rt_ole_appkit_drag(self.hwnd, 3, p, s, &op)) return op != NSDragOperationNone;
    return rt_drop_perform(self.hwnd, p, [s draggingPasteboard]);
}
@end

static void rt_ns_sync_from_frame(RtWnd *w, bool resized);

/* AppKit callbacks run on the main thread, but a window's state belongs to the thread that
   owns it: that thread reads and writes it without a lock, as Windows code expects. So a
   change AppKit reports for another thread's window goes to that thread as a private sent
   message, which it applies the next time it reads its queue. SendNotifyMessage's path
   keeps the main thread from waiting on a busy worker. */
#define RT_WM_PLATFORM_MINIMIZED (RT_WM_PRIVATE_FIRST + 1) /* wp: 1 minimized, 0 restored */
#define RT_WM_PLATFORM_FRAME (RT_WM_PRIVATE_FIRST + 2)     /* wp: left,top  lp: right,bottom  (32 bits each) */
#define RT_WM_PLATFORM_FRAME_SIZED (RT_WM_PRIVATE_FIRST + 3)
static void rt_wnd_apply_frame(RtWnd *w, const int32_t rc[4], bool resized, bool live);
static bool rt_platform_private_msg(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) return false;
    switch (msg) {
    case RT_WM_PLATFORM_MINIMIZED: return rt_wnd_set_minimized(w, wp != 0);
    case RT_WM_PLATFORM_FRAME: case RT_WM_PLATFORM_FRAME_SIZED: {
        int32_t rc[4] = { (int32_t)(uint32_t)wp, (int32_t)(uint32_t)(wp >> 32), (int32_t)(uint32_t)lp, (int32_t)(uint32_t)(lp >> 32) };
        rt_wnd_apply_frame(w, rc, msg == RT_WM_PLATFORM_FRAME_SIZED, false);
        return true;
    }
    default: return false;
    }
}
static void rt_platform_to_owner(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) return;
    if (w->tid == (uint32_t)rt_thread_id()) rt_platform_private_msg(hwnd, msg, wp, lp);
    else rt_msg_send_notify(hwnd, msg, wp, lp, true, 0, 0);
}

@implementation RtGuiDelegate
- (BOOL)windowShouldClose:(NSWindow *)sender {
    (void)sender;
    /* The close box is SC_CLOSE, which DefWindowProc turns into WM_CLOSE. */
    rt_msg_post(self.hwnd, WM_SYSCOMMAND, 0xF060u, 0);
    return NO;
}
- (void)windowDidResize:(NSNotification *)n { (void)n; RtWnd *w = rt_wnd(self.hwnd); if (w) rt_ns_sync_from_frame(w, true); }
- (void)windowDidMove:(NSNotification *)n { (void)n; RtWnd *w = rt_wnd(self.hwnd); if (w) rt_ns_sync_from_frame(w, false); }
- (void)windowDidMiniaturize:(NSNotification *)n { (void)n; rt_platform_to_owner(self.hwnd, RT_WM_PLATFORM_MINIMIZED, 1, 0); }
- (void)windowDidDeminiaturize:(NSNotification *)n { (void)n; rt_platform_to_owner(self.hwnd, RT_WM_PLATFORM_MINIMIZED, 0, 0); }
- (void)windowDidBecomeKey:(NSNotification *)n {
    (void)n;
    RtWnd *w = rt_wnd(self.hwnd);
    if (!w || g_active == self.hwnd) return;
    if (w->tid == (uint32_t)rt_thread_id()) rt_wnd_activate(self.hwnd, false);
    rt_platform_set_menu(w);
}
- (void)windowDidChangeBackingProperties:(NSNotification *)n {
    (void)n;
    RtWnd *w = rt_wnd(self.hwnd);
    if (w) rt_ns_sync_from_frame(w, true);
}
@end

/* AppKit changed the frame (the user moved or resized the window): update the Windows
   rectangles, the surface, and tell the window procedure as Windows does, on the thread that
   owns the window. */
static void rt_ns_sync_from_frame(RtWnd *w, bool resized) {
    if (g_in_platform_sync || !w->ns_window) return;
    NSWindow *nsw = (__bridge NSWindow *)w->ns_window;
    NSRect fr = [nsw frame];
    NSRect a = rt_ns_area();
    int32_t rc[4];
    rt_gui_win_rect_from_frame((RtGuiRect){ a.origin.x, a.origin.y, a.size.width, a.size.height },
                               (RtGuiRect){ fr.origin.x, fr.origin.y, fr.size.width, fr.size.height }, rc);
    if (w->tid == (uint32_t)rt_thread_id()) { rt_wnd_apply_frame(w, rc, resized, [nsw inLiveResize]); return; }
    uint64_t wp = (uint64_t)(uint32_t)rc[0] | ((uint64_t)(uint32_t)rc[1] << 32);
    uint64_t lp = (uint64_t)(uint32_t)rc[2] | ((uint64_t)(uint32_t)rc[3] << 32);
    rt_msg_send_notify(w->hwnd, resized ? RT_WM_PLATFORM_FRAME_SIZED : RT_WM_PLATFORM_FRAME, wp, lp, true, 0, 0);
}

/* The owner's half of rt_ns_sync_from_frame. `live`: AppKit is in a live resize on this
   (the main) thread, so repaint now, as Windows does inside its sizing loop. */
static void rt_wnd_apply_frame(RtWnd *w, const int32_t rc[4], bool resized, bool live) {
    uint64_t hwnd = w->hwnd;
    uint32_t flags = SWP_NOZORDER | SWP_NOACTIVATE;
    if (!resized) flags |= SWP_NOSIZE;
    g_in_platform_sync = true;
    rt_wnd_set_pos(w, 0, rc[0], rc[1], rc[2] - rc[0], rc[3] - rc[1], flags);
    g_in_platform_sync = false;
    w = rt_wnd(hwnd);
    if (!w || !w->surf) return;
    /* the backing scale is read on the main thread */
    __block int scale = 1;
    void (^get_scale)(void) = ^{
        RtWnd *ww = rt_wnd(hwnd);
        if (ww && ww->ns_window) scale = (int)lround([(__bridge NSWindow *)ww->ns_window backingScaleFactor]);
    };
    if ([NSThread isMainThread]) get_scale(); else dispatch_sync(dispatch_get_main_queue(), get_scale);
    if (scale < 1) scale = 1;
    w = rt_wnd(hwnd);
    if (!w || !w->surf) return;
    int sw = RT_MAX(1, (w->wr.r - w->wr.l)) * scale, sh = RT_MAX(1, (w->wr.b - w->wr.t - w->caption_h)) * scale;
    if (sw != w->surf->w || sh != w->surf->h || scale != w->surf->scale) {
        pthread_mutex_lock(&w->surf->mu);
        rt_surf_resize(w->surf, sw, sh, scale, 0xFFFFFFu);
        pthread_mutex_unlock(&w->surf->mu);
        rt_wnd_invalidate(w, NULL, true, true);
    }
    if (resized && live && w->ns_window) {
        rt_wnd_update_now(hwnd, true);
        [[(__bridge NSWindow *)w->ns_window contentView] displayIfNeeded];
    }
}

/* ---- surfaces to AppKit ---- */
static void rt_gui_surface_flush(uint64_t hwnd) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w || !w->surf || !w->ns_view) return;
    RtSurf *s = w->surf;
    pthread_mutex_lock(&s->mu);
    RtRect d = s->dirty;
    s->dirty = rt_rect(0, 0, 0, 0);
    int sc = s->scale;
    pthread_mutex_unlock(&s->mu);
    if (rt_rect_empty(d)) return;
    NSView *v = (__bridge NSView *)w->ns_view;
    [v setNeedsDisplayInRect:NSMakeRect((double)d.l / sc, (double)d.t / sc, (double)(d.r - d.l) / sc, (double)(d.b - d.t) / sc)];
}
static void rt_gui_surface_damaged(RtSurf *s, RtRect px) {
    if (rt_gui_headless() || !s->hwnd) return;
    /* the surface lock may be held by the caller (drawing); dirty is protected by it */
    bool was_empty = rt_rect_empty(s->dirty);
    s->dirty = rt_rect_union(s->dirty, px);
    if (!was_empty) return;
    uint64_t hwnd = s->hwnd;
    dispatch_async(dispatch_get_main_queue(), ^{ rt_gui_surface_flush(hwnd); });
}

/* ---- application ---- */
@interface RtGuiAppDelegate : NSObject <NSApplicationDelegate>
@end
static int rt_gui_request_close_all(void);
@implementation RtGuiAppDelegate
/* AppKit would exit() right away and skip WM_CLOSE, WM_DESTROY and DLL detach. Cancel and
   let the guest close its windows; it exits through its own message loop. */
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)sender {
    (void)sender;
    rt_gui_request_close_all();
    return NSTerminateCancel;
}
- (void)applicationDidChangeScreenParameters:(NSNotification *)n { (void)n; }
@end
static RtGuiAppDelegate *g_ns_app_delegate;
static void rt_res_set_app_icon(void); /* res.c: the program's icon in the Dock */

static NSMenu *rt_ns_new_menu_bar(void) {
    NSMenu *bar = [[NSMenu alloc] initWithTitle:@""];
    NSMenuItem *appItem = [[NSMenuItem alloc] init];
    NSMenu *appMenu = [[NSMenu alloc] initWithTitle:[NSString stringWithUTF8String:g_app_name ?: "App"] ?: @"App"];
    [appMenu addItemWithTitle:[NSString stringWithFormat:@"Quit %s", g_app_name ?: "App"] action:@selector(terminate:) keyEquivalent:@"q"];
    [appItem setSubmenu:appMenu];
    [bar addItem:appItem];
    return bar;
}

static void rt_nsapp_ensure(void) {
    if (g_ns_ready || rt_gui_headless() || ![NSThread isMainThread]) return;
    @autoreleasepool {
        NSApplication *app = [NSApplication sharedApplication];
        [app setActivationPolicy:NSApplicationActivationPolicyRegular];
        /* Win32 apps draw with the light system colors. */
        [app setAppearance:[NSAppearance appearanceNamed:NSAppearanceNameAqua]];
        g_ns_app_delegate = [[RtGuiAppDelegate alloc] init];
        [app setDelegate:g_ns_app_delegate];
        [app setMainMenu:rt_ns_new_menu_bar()];
        [app finishLaunching];
        rt_res_set_app_icon();
        NSScreen *ms = [NSScreen mainScreen];
        g_gui_scale = ms ? (int)lround([ms backingScaleFactor]) : 1;
        if (g_gui_scale < 1) g_gui_scale = 1;
    }
    g_ns_ready = true;
    rt_script_start();
}

static bool rt_platform_active(void) { return !rt_gui_headless() && g_ns_ready; }

static void rt_platform_wake(void) {
    if (!g_ns_ready) return;
    @autoreleasepool {
        NSEvent *e = [NSEvent otherEventWithType:NSEventTypeApplicationDefined location:NSZeroPoint modifierFlags:0
                                       timestamp:0 windowNumber:0 context:nil subtype:0x5254 data1:0 data2:0];
        [NSApp postEvent:e atStart:NO];
    }
}

/* Handle AppKit events until one arrives or `deadline` passes (0: only what is pending). */
static bool rt_platform_pump(uint64_t deadline_ns) {
    if (!g_ns_ready || ![NSThread isMainThread]) return false;
    bool any = false;
    g_ns_pumping = true;
    @autoreleasepool {
        uint64_t now = rt_monotonic_ns();
        NSDate *until = (deadline_ns == 0 || deadline_ns <= now) ? [NSDate distantPast]
                      : (deadline_ns == UINT64_MAX ? [NSDate dateWithTimeIntervalSinceNow:1.0]
                                                   : [NSDate dateWithTimeIntervalSinceNow:(double)(deadline_ns - now) / 1e9]);
        for (int i = 0; i < 64; i++) {
            NSEvent *ev = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:until inMode:NSDefaultRunLoopMode dequeue:YES];
            if (!ev) break;
            any = true;
            if (!([ev type] == NSEventTypeApplicationDefined && [ev subtype] == 0x5254)) [NSApp sendEvent:ev];
            until = [NSDate distantPast];
        }
        [NSApp updateWindows];
    }
    g_ns_pumping = false;
    return any;
}

static void rt_platform_create(RtWnd *w) {
    if (w && rt_wnd_is_child(w) && (w->exstyle & WS_EX_ACCEPTFILES)) rt_platform_accept_files(w);
    if (!w || rt_wnd_is_child(w)) return;
    int scale = 1;
    if (!rt_gui_headless() && [NSThread isMainThread]) { rt_nsapp_ensure(); scale = g_gui_scale; }
    else if (!rt_gui_headless()) scale = g_gui_scale;
    w->surf = rt_surf_new(RT_MAX(1, w->wr.r - w->wr.l) * scale, RT_MAX(1, w->wr.b - w->wr.t - w->caption_h) * scale, scale);
    for (int i = 0; i < w->surf->w * w->surf->h; i++) w->surf->px[i] = 0xFFFFFFu;
    w->surf->hwnd = w->hwnd;
    if (rt_gui_headless()) return;
    uint64_t hwnd = w->hwnd;
    void (^make)(void) = ^{
        rt_nsapp_ensure();
        RtWnd *ww = rt_wnd(hwnd);
        if (!ww) return;
        @autoreleasepool {
            NSRect fr = rt_ns_frame_for(ww);
            NSWindowStyleMask sm = rt_ns_style(ww->style, ww->exstyle);
            NSRect content = [NSWindow contentRectForFrameRect:fr styleMask:sm];
            RtGuiWindow *nsw = [[RtGuiWindow alloc] initWithContentRect:content styleMask:sm backing:NSBackingStoreBuffered defer:NO];
            nsw.hwnd = hwnd;
            [nsw setReleasedWhenClosed:NO];
            [nsw setAcceptsMouseMovedEvents:YES];
            [nsw setTitle:[NSString stringWithCharacters:(const unichar *)ww->text length:rt_wcslen16(ww->text)]];
            if (ww->exstyle & WS_EX_TOPMOST) [nsw setLevel:NSFloatingWindowLevel];
            if (ww->owner && (ww->style & WS_POPUP)) [nsw setHidesOnDeactivate:NO];
            RtGuiView *v = [[RtGuiView alloc] initWithFrame:NSMakeRect(0, 0, content.size.width, content.size.height)];
            v.hwnd = hwnd;
            [nsw setContentView:v];
            [nsw makeFirstResponder:v];
            if (ww->exstyle & WS_EX_ACCEPTFILES) [v registerForDraggedTypes:@[ NSPasteboardTypeFileURL ]];
            RtGuiDelegate *d = [[RtGuiDelegate alloc] init];
            d.hwnd = hwnd;
            [nsw setDelegate:d];
            ww->ns_window = (__bridge_retained void *)nsw;
            ww->ns_view = (__bridge void *)v;
            ww->ns_delegate = (__bridge_retained void *)d;
            /* AppKit may adjust the frame (to fit the screen); keep the Windows rectangle as
               requested until the window is shown. */
        }
    };
    if ([NSThread isMainThread]) make(); else dispatch_sync(dispatch_get_main_queue(), make);
}

static void rt_platform_destroy(RtWnd *w) {
    if (!w || rt_wnd_is_child(w)) return;
    void *nsw = w->ns_window, *del = w->ns_delegate;
    w->ns_window = w->ns_view = w->ns_delegate = NULL;
    RtSurf *s = w->surf;
    if (s) s->hwnd = 0;
    if (nsw) {
        void (^gone)(void) = ^{
            @autoreleasepool {
                NSWindow *win = (__bridge_transfer NSWindow *)nsw;
                [win setDelegate:nil];
                [win orderOut:nil];
                [win close];
                if (del) { RtGuiDelegate *d = (__bridge_transfer RtGuiDelegate *)del; (void)d; }
            }
        };
        if ([NSThread isMainThread]) gone(); else dispatch_async(dispatch_get_main_queue(), gone);
    }
    w->surf = NULL;
    if (s) {
        /* AppKit may still have a flush queued for it; free on the main queue after that. */
        if (rt_gui_headless()) rt_surf_free(s);
        else dispatch_async(dispatch_get_main_queue(), ^{ rt_surf_free(s); });
    }
}

static void rt_platform_set_frame(RtWnd *w) {
    if (!w || rt_wnd_is_child(w)) return;
    int scale = w->surf ? w->surf->scale : 1;
    if (w->surf) {
        int sw = RT_MAX(1, w->wr.r - w->wr.l) * scale, sh = RT_MAX(1, w->wr.b - w->wr.t - w->caption_h) * scale;
        if (sw != w->surf->w || sh != w->surf->h) {
            pthread_mutex_lock(&w->surf->mu);
            rt_surf_resize(w->surf, sw, sh, scale, 0xFFFFFFu);
            pthread_mutex_unlock(&w->surf->mu);
        }
    }
    if (g_in_platform_sync || !w->ns_window) return;
    uint64_t hwnd = w->hwnd;
    void (^set)(void) = ^{
        RtWnd *ww = rt_wnd(hwnd);
        if (!ww || !ww->ns_window) return;
        NSWindow *nsw = (__bridge NSWindow *)ww->ns_window;
        g_in_platform_sync = true;
        NSWindowStyleMask sm = rt_ns_style(ww->style, ww->exstyle);
        if ([nsw styleMask] != sm) [nsw setStyleMask:sm];
        [nsw setFrame:rt_ns_frame_for(ww) display:YES];
        g_in_platform_sync = false;
    };
    if ([NSThread isMainThread]) set(); else dispatch_sync(dispatch_get_main_queue(), set);
}

static bool g_selftest_shown = false;
static void rt_platform_show(RtWnd *w, bool show, bool activate) {
    if (!w || !w->ns_window) return;
    uint64_t hwnd = w->hwnd;
    void (^doit)(void) = ^{
        RtWnd *ww = rt_wnd(hwnd);
        if (!ww || !ww->ns_window) return;
        NSWindow *nsw = (__bridge NSWindow *)ww->ns_window;
        g_in_platform_sync = true;
        RT_GUI_TRACE("platform_show hwnd=%llx show=%d activate=%d", (unsigned long long)hwnd, (int)show, (int)activate);
        if (show && ww->minimized) {
            /* ShowWindow with a minimize command; AppKit's windowDidMiniaturize then finds
               the state already set */
            if (![nsw isMiniaturized]) [nsw miniaturize:nil];
        } else if (show) {
            if ([nsw isMiniaturized]) [nsw deminiaturize:nil];
            [nsw setFrame:rt_ns_frame_for(ww) display:NO];
            if (activate) { [nsw makeKeyAndOrderFront:nil]; if (rt_ns_may_activate()) [NSApp activateIgnoringOtherApps:YES]; }
            else [nsw orderFront:nil];
            [[nsw contentView] setNeedsDisplay:YES];
            g_selftest_shown = true;
        } else {
            [nsw orderOut:nil];
        }
        g_in_platform_sync = false;
    };
    if ([NSThread isMainThread]) doit(); else dispatch_sync(dispatch_get_main_queue(), doit);
}

static void rt_platform_set_title(RtWnd *w) {
    if (!w || !w->ns_window) return;
    uint64_t hwnd = w->hwnd;
    NSString *t = [NSString stringWithCharacters:(const unichar *)w->text length:rt_wcslen16(w->text)];
    void (^doit)(void) = ^{
        RtWnd *ww = rt_wnd(hwnd);
        if (ww && ww->ns_window) [(__bridge NSWindow *)ww->ns_window setTitle:t];
    };
    if ([NSThread isMainThread]) doit(); else dispatch_sync(dispatch_get_main_queue(), doit);
}

static void rt_platform_make_key(RtWnd *w) {
    if (!w || !w->ns_window || rt_gui_headless()) return;
    uint64_t hwnd = w->hwnd;
    void (^doit)(void) = ^{
        RtWnd *ww = rt_wnd(hwnd);
        if (!ww || !ww->ns_window) return;
        NSWindow *nsw = (__bridge NSWindow *)ww->ns_window;
        if ([nsw isVisible] && ![nsw isKeyWindow]) [nsw makeKeyWindow];
    };
    if ([NSThread isMainThread]) doit(); else dispatch_async(dispatch_get_main_queue(), doit);
}

/* ---- cursors ---- */
static NSCursor *rt_res_ns_cursor(uint64_t h); /* res.c: cursors loaded from resources and files */
static bool g_cursor_set_hidden = false; /* SetCursor(NULL) hid the cursor; ShowCursor counts apart */
static void rt_platform_set_cursor(uint64_t hcur) {
    if (rt_gui_headless() || ![NSThread isMainThread]) return;
    /* [NSCursor hide] and unhide nest, and [NSCursor set] doesn't undo a hide: SetCursor hides
       once for any number of NULL cursors and unhides when it sets a cursor again. */
    if (hcur == 0) {
        if (!g_cursor_set_hidden) { [NSCursor hide]; g_cursor_set_hidden = true; }
        return;
    }
    if (g_cursor_set_hidden) { [NSCursor unhide]; g_cursor_set_hidden = false; }
    uint32_t id = (uint32_t)(hcur & 0xFFFFu);
    NSCursor *c = [NSCursor arrowCursor];
    if ((hcur & 0xFF000000ULL) == 0x05000000ULL) {
        switch (id) {
        case 32513: c = [NSCursor IBeamCursor]; break;            /* IDC_IBEAM */
        case 32515: c = [NSCursor crosshairCursor]; break;        /* IDC_CROSS */
        case 32516: c = [NSCursor resizeUpCursor]; break;         /* IDC_UPARROW */
        case 32644: c = [NSCursor resizeLeftRightCursor]; break;  /* IDC_SIZEWE */
        case 32645: c = [NSCursor resizeUpDownCursor]; break;     /* IDC_SIZENS */
        case 32646: c = [NSCursor openHandCursor]; break;         /* IDC_SIZEALL */
        case 32648: c = [NSCursor operationNotAllowedCursor]; break; /* IDC_NO */
        case 32649: c = [NSCursor pointingHandCursor]; break;     /* IDC_HAND */
        default: break;
        }
    } else if ((hcur & 0xFF000000ULL) == 0x07000000ULL) {
        NSCursor *rc = rt_res_ns_cursor(hcur);
        if (rc) c = rc;
    }
    [c set];
}

/* ---- input ---- */
static uint32_t rt_mac_vk(unsigned short kc) {
    static const uint8_t map[128] = {
        /* 0x00 */ 'A', 'S', 'D', 'F', 'H', 'G', 'Z', 'X', 'C', 'V', 0xE2, 'B', 'Q', 'W', 'E', 'R',
        /* 0x10 */ 'Y', 'T', '1', '2', '3', '4', '6', '5', 0xBB, '9', '7', 0xBD, '8', '0', 0xDD, 'O',
        /* 0x20 */ 'U', 0xDB, 'I', 'P', 0x0D, 'L', 'J', 0xDE, 'K', 0xBA, 0xDC, 0xBC, 0xBF, 'N', 'M', 0xBE,
        /* 0x30 */ 0x09, 0x20, 0xC0, 0x08, 0, 0x1B, 0x5C, 0x5B, 0xA0, 0x14, 0xA4, 0xA2, 0xA1, 0xA5, 0xA3, 0,
        /* 0x40 */ 0x86, 0x6E, 0, 0x6A, 0, 0x6B, 0, 0x90, 0xAF, 0xAE, 0xAD, 0x6F, 0x0D, 0, 0x6D, 0x87,
        /* 0x50 */ 0x88, 0xBB, 0x60, 0x61, 0x62, 0x63, 0x64, 0x65, 0x66, 0x67, 0x89, 0x68, 0x69, 0, 0, 0,
        /* 0x60 */ 0x74, 0x75, 0x76, 0x72, 0x77, 0x78, 0, 0x7A, 0, 0x7C, 0, 0x7D, 0, 0x79, 0, 0x7B,
        /* 0x70 */ 0, 0x7E, 0x2D, 0x24, 0x21, 0x2E, 0x73, 0x23, 0x71, 0x22, 0x70, 0x25, 0x27, 0x28, 0x26, 0,
    };
    return kc < 128 ? map[kc] : 0;
}
/* Mac keycode -> PC scan code (set 1), with 0x100 for extended keys. */
static uint32_t rt_mac_scan(unsigned short kc) {
    static const uint16_t map[128] = {
        0x1E, 0x1F, 0x20, 0x21, 0x23, 0x22, 0x2C, 0x2D, 0x2E, 0x2F, 0x56, 0x30, 0x10, 0x11, 0x12, 0x13,
        0x15, 0x14, 0x02, 0x03, 0x04, 0x05, 0x07, 0x06, 0x0D, 0x0A, 0x08, 0x0C, 0x09, 0x0B, 0x1B, 0x18,
        0x16, 0x1A, 0x17, 0x19, 0x1C, 0x26, 0x24, 0x28, 0x25, 0x27, 0x2B, 0x33, 0x35, 0x31, 0x32, 0x34,
        0x0F, 0x39, 0x29, 0x0E, 0, 0x01, 0x15C, 0x15B, 0x2A, 0x3A, 0x38, 0x1D, 0x36, 0x138, 0x11D, 0,
        0x6A, 0x53, 0, 0x37, 0, 0x4E, 0, 0x45, 0x130, 0x12E, 0x120, 0x135, 0x11C, 0, 0x4A, 0x6B,
        0x6C, 0x59, 0x52, 0x4F, 0x50, 0x51, 0x4B, 0x4C, 0x4D, 0x47, 0x6D, 0x48, 0x49, 0, 0, 0,
        0x3F, 0x40, 0x41, 0x3D, 0x42, 0x43, 0, 0x57, 0, 0x64, 0, 0x65, 0, 0x44, 0, 0x58,
        0, 0x66, 0x152, 0x147, 0x149, 0x153, 0x3E, 0x14F, 0x3C, 0x151, 0x3B, 0x14B, 0x14D, 0x150, 0x148, 0,
    };
    return kc < 128 ? map[kc] : 0;
}

static uint64_t rt_input_target_key(RtWnd *top) {
    if (g_focus && rt_wnd(g_focus)) return g_focus;
    if (g_active && rt_wnd(g_active)) return g_active;
    return top ? top->hwnd : 0;
}

static void rt_input_key(RtWnd *top, NSEvent *ev, bool down, RtGuiView *view) {
    if (!top) return;
    unsigned short kc = [ev keyCode];
    uint32_t vk = rt_mac_vk(kc);
    uint32_t scan = rt_mac_scan(kc);
    NSEventModifierFlags mf = [ev modifierFlags];
    if ([ev type] == NSEventTypeFlagsChanged) {
        /* a modifier went down or up. The generic flag stays set while the key on the other
           side is held, so the key's own side comes from the device-dependent bits (NX_DEVICE*
           in IOLLEvent.h); without them, the generic flag. */
        bool now = false;
        NSEventModifierFlags generic_flag = 0;
        uint32_t own = 0, pair = 0;
        switch (kc) {
        case 56: case 60: generic_flag = NSEventModifierFlagShift; own = kc == 56 ? 0x02 : 0x04; pair = 0x06; break;
        case 59: case 62: generic_flag = NSEventModifierFlagControl; own = kc == 59 ? 0x01 : 0x2000; pair = 0x2001; break;
        case 55: case 54: generic_flag = NSEventModifierFlagCommand; own = kc == 55 ? 0x08 : 0x10; pair = 0x18;
            vk = (kc == 55) ? 0xA2 : 0xA3; scan = (kc == 55) ? 0x1D : 0x11D; break; /* Command acts as Control */
        case 58: case 61: generic_flag = NSEventModifierFlagOption; own = kc == 58 ? 0x20 : 0x40; pair = 0x60; break;
        case 57: generic_flag = NSEventModifierFlagCapsLock; break;
        default: return;
        }
        now = (mf & generic_flag) != 0 && (!(mf & pair) || (mf & own));
        if (!vk) return;
        down = now;
    }
    if (!vk) return;
    bool alt = (g_keys_async[0x12] & 0x80) != 0;
    bool was_down = (g_keys_async[vk] & 0x80) != 0;
    rt_key_set(vk, down);
    uint32_t generic = (vk == 0xA0 || vk == 0xA1) ? 0x10 : (vk == 0xA2 || vk == 0xA3) ? 0x11 : (vk == 0xA4 || vk == 0xA5) ? 0x12 : vk;
    if (generic != vk) { /* Windows reports VK_SHIFT/VK_CONTROL/VK_MENU in key messages */ }
    bool sys = (alt && generic != 0x12) || generic == 0x12 || generic == 0x79; /* Alt combos, Alt, F10 */
    if (generic == 0x12) sys = true;
    uint64_t lp = 1u | ((uint64_t)(scan & 0xFF) << 16) | ((scan & 0x100) ? (1ULL << 24) : 0) | (alt ? (1ULL << 29) : 0);
    if (down) { if (was_down) lp |= 1ULL << 30; }
    else lp |= (1ULL << 30) | (1ULL << 31);
    uint32_t msg = down ? (sys ? WM_SYSKEYDOWN : WM_KEYDOWN) : (sys ? WM_SYSKEYUP : WM_KEYUP);
    uint64_t target = rt_input_target_key(top);
    if (down && [ev type] == NSEventTypeKeyDown) {
        uint16_t chars[8]; int n = 0; bool dead = false;
        bool ctl = (mf & (NSEventModifierFlagControl | NSEventModifierFlagCommand)) != 0;
        if (!ctl && !(mf & NSEventModifierFlagOption && alt && false)) {
            g_text_n = 0;
            [view interpretKeyEvents:@[ev]];
            n = g_text_n; g_text_n = -1;
            for (int i = 0; i < n && i < 8; i++) chars[i] = g_text_buf[i];
            if (n > 8) n = 8;
        }
        if (n == 0) n = rt_vk_to_unicode(generic, scan, g_keys_async, chars, 8, &dead);
        /* AppKit's text for special keys (arrows, function keys) is in the private-use area */
        int k = 0;
        for (int i = 0; i < n; i++) if (chars[i] < 0xF700 || chars[i] > 0xF8FF) chars[k++] = chars[i];
        rt_keychars_push(generic, lp, chars, k, sys, dead);
    }
    if (rt_hook_any(2)) { /* WH_KEYBOARD */
        if (rt_hook_call(2, 0, generic, lp, NULL, NULL)) return;
    }
    rt_msg_post_input(target, msg, generic, lp);
}

/* Find the window under a point of `top`'s surface (logical pixels) and its hit-test code. */
static uint64_t rt_input_hit(RtWnd *top, int sx, int sy, int *hit) {
    /* screen coordinates */
    int x = top->wr.l + sx, y = top->wr.t + top->caption_h + sy;
    uint64_t cur = top->hwnd;
    int guard = 0;
    for (;;) {
        RtWnd *w = rt_wnd(cur);
        if (!w || guard++ > 64) break;
        int cx = 0, cy = 0;
        rt_wnd_client_to_screen(w, &cx, &cy);
        uint64_t child = 0;
        /* children in z-order; a child that answers HTTRANSPARENT passes the point on */
        rt_wnd_lock();
        for (int c = w->first_child; c >= 0; c = g_wnds[c].next_sibling) {
            RtWnd *ch = &g_wnds[c];
            if (!(ch->style & WS_VISIBLE)) continue;
            if (!rt_rect_has(ch->wr, x - cx, y - cy)) continue;
            uint64_t chh = ch->hwnd;
            rt_wnd_unlock();
            int64_t h = (int64_t)rt_msg_send(chh, WM_NCHITTEST, 0, RT_MAKELONG(x, y), true);
            rt_wnd_lock();
            /* The window procedure may have destroyed the child, or its parent, and a new window
               may hold the slot: then the point stays with `w`, and the sibling links are stale. */
            if (ch->hwnd != chh || !ch->used || ch->parent != cur || w->hwnd != cur || !w->used) break;
            if (h == -1) continue; /* HTTRANSPARENT */
            child = chh;
            break;
        }
        rt_wnd_unlock();
        if (!child) break;
        cur = child;
    }
    *hit = (int)(int64_t)rt_msg_send(cur, WM_NCHITTEST, 0, RT_MAKELONG(x, y), true);
    g_cursor_x = x; g_cursor_y = y;
    return cur;
}

static uint64_t g_last_click_hwnd = 0;

/* A button pressed over a child window: WM_PARENTNOTIFY to each ancestor, with the point in
   that ancestor's client coordinates, up to a top-level window or a child with
   WS_EX_NOPARENTNOTIFY. (An MDI client activates the child clicked this way.) */
static void rt_input_parent_notify(uint64_t hwnd, uint32_t button_msg) {
    for (int guard = 0; guard < 64; guard++) {
        RtWnd *w = rt_wnd(hwnd);
        if (!w || !rt_wnd_is_child(w) || (w->exstyle & WS_EX_NOPARENTNOTIFY)) return;
        uint64_t parent = w->parent;
        RtWnd *p = rt_wnd(parent);
        if (!p) return;
        int px = 0, py = 0;
        rt_wnd_client_to_screen(p, &px, &py);
        rt_msg_send(parent, WM_PARENTNOTIFY, RT_MAKELONG(button_msg, 0), RT_MAKELONG(g_cursor_x - px, g_cursor_y - py), true);
        hwnd = parent;
    }
}

static void rt_input_mouse(RtWnd *top, NSEvent *ev, uint32_t kind) {
    if (!top) return;
    NSView *v = (__bridge NSView *)top->ns_view;
    NSPoint p = [v convertPoint:[ev locationInWindow] fromView:nil];
    int sx = (int)floor(p.x), sy = (int)floor(p.y);
    if (kind == 8) {
        if (g_mouse_tracking && (g_mouse_tracking_flags & 2u)) { rt_msg_post_input(g_mouse_tracking, WM_MOUSELEAVE, 0, 0); g_mouse_tracking = 0; }
        return;
    }
    int hit = 1;
    uint64_t target;
    if (g_capture && rt_wnd(g_capture)) {
        target = g_capture;
        g_cursor_x = top->wr.l + sx; g_cursor_y = top->wr.t + top->caption_h + sy;
        hit = 1;
    } else {
        target = rt_input_hit(top, sx, sy, &hit);
    }
    RtWnd *tw = rt_wnd(target);
    if (!tw) return;
    if (kind == 1 || kind == 3 || kind == 5) {
        if (rt_hook_any(7)) {
            uint8_t mhs[48]; memset(mhs, 0, sizeof(mhs));
            int32_t pt[2] = { g_cursor_x, g_cursor_y }; memcpy(mhs, pt, 8); memcpy(mhs + 8, &target, 8);
            if (rt_hook_call(7, 0, kind == 1 ? WM_LBUTTONDOWN : kind == 3 ? WM_RBUTTONDOWN : WM_MBUTTONDOWN, (uint64_t)(uintptr_t)mhs, NULL, NULL)) return;
        }
    }
    /* button state */
    if (kind == 1) rt_key_set(1, true); else if (kind == 2) rt_key_set(1, false);
    else if (kind == 3) rt_key_set(2, true); else if (kind == 4) rt_key_set(2, false);
    else if (kind == 5) rt_key_set(4, true); else if (kind == 6) rt_key_set(4, false);
    if ((tw->style & WS_DISABLED) && !g_capture) { if (kind == 1) rt_platform_beep(); return; }
    int cx = 0, cy = 0;
    rt_wnd_client_to_screen(tw, &cx, &cy);
    int lx = g_cursor_x - cx, ly = g_cursor_y - cy;
    uint64_t lp_client = RT_MAKELONG(lx, ly), lp_screen = RT_MAKELONG(g_cursor_x, g_cursor_y);
    if (kind == 7) {
        double dy = [ev scrollingDeltaY], dx = [ev scrollingDeltaX];
        if ([ev hasPreciseScrollingDeltas]) { dy /= 8.0; dx /= 8.0; }
        int wd = (int)lround(dy * 40.0), hd = (int)lround(-dx * 40.0);
        if (wd) rt_msg_post_input(target, WM_MOUSEWHEEL, RT_MAKELONG(rt_mouse_key_flags(), (int16_t)RT_MAX(-32768, RT_MIN(32767, wd))), lp_screen);
        if (hd) rt_msg_post_input(target, WM_MOUSEHWHEEL, RT_MAKELONG(rt_mouse_key_flags(), (int16_t)RT_MAX(-32768, RT_MIN(32767, hd))), lp_screen);
        return;
    }
    /* WM_SETCURSOR before the mouse message (sent, from the main thread's own windows) */
    uint32_t mm = kind == 0 ? WM_MOUSEMOVE : kind == 1 ? WM_LBUTTONDOWN : kind == 2 ? WM_LBUTTONUP : kind == 3 ? WM_RBUTTONDOWN
                : kind == 4 ? WM_RBUTTONUP : kind == 5 ? WM_MBUTTONDOWN : WM_MBUTTONUP;
    if (!g_capture && tw->tid == (uint32_t)rt_thread_id()) rt_msg_send(target, WM_SETCURSOR, target, RT_MAKELONG(hit, mm), true);
    if ((kind == 1 || kind == 3 || kind == 5) && hit == 1 && !g_capture && tw->tid == (uint32_t)rt_thread_id()) {
        rt_input_parent_notify(target, mm);
        tw = rt_wnd(target);
        if (!tw) return;
    }
    if (kind == 1 || kind == 3 || kind == 5) {
        /* activation and focus by click */
        RtWnd *ttop = rt_wnd_top(tw);
        if (ttop && ttop->hwnd != g_active && tw->tid == (uint32_t)rt_thread_id()) {
            uint64_t ma = rt_msg_send(target, WM_MOUSEACTIVATE, ttop->hwnd, RT_MAKELONG(hit, mm), true);
            if (ma == 1 || ma == 2) rt_wnd_activate(ttop->hwnd, true);
            if (ma == 2 || ma == 4) return; /* MA_ACTIVATEANDEAT, MA_NOACTIVATEANDEAT: no click */
        }
    }
    bool dbl = false;
    if ((kind == 1 || kind == 3 || kind == 5) && [ev clickCount] == 2 && g_last_click_hwnd == target) {
        dbl = (g_classes[tw->cls].style & CS_DBLCLKS) != 0 || hit != 1;
    }
    if (kind == 1 || kind == 3 || kind == 5) g_last_click_hwnd = target;
    if (g_mouse_tracking && g_mouse_tracking != target && (g_mouse_tracking_flags & 2u)) {
        rt_msg_post_input(g_mouse_tracking, WM_MOUSELEAVE, 0, 0);
        g_mouse_tracking = 0;
    }
    uint64_t keys = rt_mouse_key_flags();
    if (hit == 1 || g_capture) {
        uint32_t msg = mm;
        if (dbl) msg = (kind == 1) ? WM_LBUTTONDBLCLK : (kind == 3) ? WM_RBUTTONDBLCLK : WM_MBUTTONDBLCLK;
        rt_msg_post_input(target, msg, keys, lp_client);
        if (kind == 4) rt_msg_post_input(target, WM_CONTEXTMENU, target, lp_screen);
    } else if (hit != 0) {
        /* non-client: WM_NCxxx with the hit-test code */
        uint32_t base = kind == 0 ? WM_NCMOUSEMOVE : (WM_NCLBUTTONDOWN + (mm - WM_LBUTTONDOWN));
        if (dbl && kind == 1) base = WM_NCLBUTTONDBLCLK;
        rt_msg_post_input(target, base, (uint64_t)(int64_t)hit, lp_screen);
    }
}

/* ---- the self test CI runs (ROSETTOST_GUI_SELFTEST=1) ----
   After the first real paint of a top-level window it prints where AppKit put it. After the
   first paint that follows an InvalidateRect from a worker thread it prints the window title
   and sends Quit (the Cmd-Q path), so CI sees that a worker's SetWindowText and InvalidateRect
   reached AppKit and that Quit reaches the app as WM_CLOSE. */
static bool g_selftest_placed = false, g_selftest_quit = false;
static bool g_selftest_worker_invalidated = false;
static void rt_gui_selftest_after_paint(RtWnd *w) {
    if (!w->ns_window) return;
    NSWindow *nsw = (__bridge NSWindow *)w->ns_window;
    if (!g_selftest_placed) {
        g_selftest_placed = true;
        NSRect fr = [nsw frame];
        NSRect a = rt_ns_area();
        double gap_left = fr.origin.x - a.origin.x, gap_top = (a.origin.y + a.size.height) - (fr.origin.y + fr.size.height);
        double dx = gap_left - w->wr.l, dy = gap_top - w->wr.t;
        bool placed = dx > -1.0 && dx < 1.0 && dy > -1.0 && dy < 1.0;
        printf("[rosettost gui-selftest] window=%s visible=%d frame={%.0f,%.0f,%.0fx%.0f} screen_area={%.0f,%.0f,%.0fx%.0f} "
               "requested_top_left=(%d,%d) GetWindowRect=(%d,%d,%d,%d) client=%dx%d placement=%s drawRect=ok\n",
               "NSWindow", (int)[nsw isVisible], fr.origin.x, fr.origin.y, fr.size.width, fr.size.height,
               a.origin.x, a.origin.y, a.size.width, a.size.height, w->wr.l, w->wr.t, w->wr.l, w->wr.t, w->wr.r, w->wr.b,
               w->cr.r - w->cr.l, w->cr.b - w->cr.t, placed ? "ok" : "wrong");
        fflush(stdout);
        rt_menu_selftest_print();
    }
    if (!g_selftest_worker_invalidated || g_selftest_quit) return;
    g_selftest_quit = true;
    const char *title = [[nsw title] UTF8String];
    printf("[rosettost gui-selftest] NSWindow.title=\"%s\" paint_after_worker_invalidate=ok\n", title ? title : "");
    fflush(stdout);
    dispatch_async(dispatch_get_main_queue(), ^{
        printf("[rosettost gui-selftest] sending Quit (same path as Cmd-Q)\n");
        fflush(stdout);
        [NSApp terminate:nil];
    });
}

static void rt_platform_popup_menu(uint64_t hmenu, uint64_t hwnd, int x, int y, uint32_t flags, uint64_t *chosen);
static void rt_platform_menus_changed(uint64_t hwnd);
#endif

/* ---- keyboard layout ---- */
static int rt_vk_to_unicode(uint32_t vk, uint32_t scan, const uint8_t *state, uint16_t *out, int cap, bool *dead) {
    (void)scan;
    *dead = false;
    bool shift = (state[0x10] & 0x80) != 0, ctrl = (state[0x11] & 0x80) != 0, alt = (state[0x12] & 0x80) != 0;
    bool caps = (state[0x14] & 1) != 0;
    if (cap < 1) return 0;
    /* Control characters, as TranslateMessage makes them */
    if (ctrl && !alt) {
        if (vk >= 'A' && vk <= 'Z') { out[0] = (uint16_t)(vk - 'A' + 1); return 1; }
        switch (vk) {
        case 0xDB: out[0] = 0x1B; return 1; case 0xDC: out[0] = 0x1C; return 1; case 0xDD: out[0] = 0x1D; return 1;
        case 0x20: out[0] = ' '; return 1; case 0x0D: out[0] = 0x0A; return 1; case 0x08: out[0] = 0x7F; return 1;
        case '2': if (shift) { out[0] = 0; return 1; } return 0;
        case '6': if (shift) { out[0] = 0x1E; return 1; } return 0;
        case 0xBD: if (shift) { out[0] = 0x1F; return 1; } return 0;
        default: return 0;
        }
    }
    switch (vk) {
    case 0x08: out[0] = 0x08; return 1;
    case 0x09: out[0] = 0x09; return 1;
    case 0x0D: out[0] = 0x0D; return 1;
    case 0x1B: out[0] = 0x1B; return 1;
    case 0x20: out[0] = ' '; return 1;
    default: break;
    }
    if (vk >= 0x60 && vk <= 0x69) { out[0] = (uint16_t)('0' + vk - 0x60); return 1; }
    switch (vk) { case 0x6A: out[0] = '*'; return 1; case 0x6B: out[0] = '+'; return 1; case 0x6D: out[0] = '-'; return 1; case 0x6E: out[0] = '.'; return 1; case 0x6F: out[0] = '/'; return 1; default: break; }
#ifdef __APPLE__
    /* The Mac's current keyboard layout. */
    static const unsigned short vk2mac[256] = {
        ['A'] = 0x00, ['S'] = 0x01, ['D'] = 0x02, ['F'] = 0x03, ['H'] = 0x04, ['G'] = 0x05, ['Z'] = 0x06, ['X'] = 0x07,
        ['C'] = 0x08, ['V'] = 0x09, [0xE2] = 0x0A, ['B'] = 0x0B, ['Q'] = 0x0C, ['W'] = 0x0D, ['E'] = 0x0E, ['R'] = 0x0F,
        ['Y'] = 0x10, ['T'] = 0x11, ['1'] = 0x12, ['2'] = 0x13, ['3'] = 0x14, ['4'] = 0x15, ['6'] = 0x16, ['5'] = 0x17,
        [0xBB] = 0x18, ['9'] = 0x19, ['7'] = 0x1A, [0xBD] = 0x1B, ['8'] = 0x1C, ['0'] = 0x1D, [0xDD] = 0x1E, ['O'] = 0x1F,
        ['U'] = 0x20, [0xDB] = 0x21, ['I'] = 0x22, ['P'] = 0x23, ['L'] = 0x25, ['J'] = 0x26, [0xDE] = 0x27, ['K'] = 0x28,
        [0xBA] = 0x29, [0xDC] = 0x2A, [0xBC] = 0x2B, [0xBF] = 0x2C, ['N'] = 0x2D, ['M'] = 0x2E, [0xBE] = 0x2F, [0xC0] = 0x32,
    };
    unsigned short kc = vk2mac[vk & 0xFF];
    if (!kc && vk != 'A') {
        /* letters and digits fall back to US */
        if (vk >= 'A' && vk <= 'Z') { out[0] = (uint16_t)((shift != caps) ? vk : vk + 32); return 1; }
        if (vk >= '0' && vk <= '9' && !shift) { out[0] = (uint16_t)vk; return 1; }
        return 0;
    }
    static _Thread_local UInt32 dead_state = 0;
    TISInputSourceRef src = TISCopyCurrentKeyboardLayoutInputSource();
    CFDataRef data = src ? (CFDataRef)TISGetInputSourceProperty(src, kTISPropertyUnicodeKeyLayoutData) : NULL;
    int n = 0;
    if (data) {
        const UCKeyboardLayout *layout = (const UCKeyboardLayout *)CFDataGetBytePtr(data);
        UInt32 mods = 0;
        if (shift) mods |= shiftKey >> 8;
        if (caps) mods |= alphaLock >> 8;
        if (alt) mods |= optionKey >> 8;
        UniChar buf[8]; UniCharCount len = 0;
        UInt32 st = dead_state;
        OSStatus err = UCKeyTranslate(layout, kc, kUCKeyActionDown, mods, LMGetKbdType(), 0, &st, 8, &len, buf);
        if (err == noErr) {
            if (len == 0 && st != 0) { dead_state = st; *dead = true; out[0] = ' '; n = 1; }
            else { dead_state = 0; for (UniCharCount i = 0; i < len && (int)i < cap; i++) out[n++] = buf[i]; }
        }
    }
    if (src) CFRelease(src);
#else
    /* Without a Mac keyboard layout (headless Linux builds) the keys follow the US layout. */
    int n = 0;
    if (vk >= '0' && vk <= '9') { out[0] = (uint16_t)(shift ? ")!@#$%^&*("[vk - '0'] : vk); n = 1; }
    else {
        static const struct { uint8_t vk; char plain, shifted; } us[] = {
            {0xBA, ';', ':'}, {0xBB, '=', '+'}, {0xBC, ',', '<'}, {0xBD, '-', '_'}, {0xBE, '.', '>'}, {0xBF, '/', '?'},
            {0xC0, '`', '~'}, {0xDB, '[', '{'}, {0xDC, '\\', '|'}, {0xDD, ']', '}'}, {0xDE, '\'', '"'},
        };
        for (size_t i = 0; i < sizeof us / sizeof us[0]; i++)
            if (us[i].vk == vk) { out[0] = (uint16_t)(shift ? us[i].shifted : us[i].plain); n = 1; }
    }
#endif
    if (n == 0 && vk >= 'A' && vk <= 'Z') { out[0] = (uint16_t)((shift != caps) ? vk : vk + 32); n = 1; }
    return n;
}


/* Quit request from macOS (Cmd-Q, the Dock, logout): WM_CLOSE to every top-level window, as
   Windows does at shutdown, so the guest runs its own exit path. */
static int rt_gui_request_close_all(void) {
    uint64_t tops[512];
    int n = rt_wnd_toplevels(tops, 512), k = 0;
    for (int i = 0; i < n; i++) {
        RtWnd *w = rt_wnd(tops[i]);
        if (w && (w->style & WS_VISIBLE)) { rt_msg_post(tops[i], WM_CLOSE, 0, 0); k++; }
    }
    if (!k) {
        RtQueue *q = rt_queue_of(g_main_tid, true);
        pthread_mutex_lock(&g_q_mu); q->quit = true; rt_queue_wake_locked(q, 0x8u); pthread_mutex_unlock(&g_q_mu);
    }
    return k;
}
