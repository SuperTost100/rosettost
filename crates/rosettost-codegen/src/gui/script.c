/* ---- ROSETTOST_GUI_SCRIPT: drive a translated app from a script ----
   A testing aid. With ROSETTOST_GUI_SCRIPT=<file>, a thread reads the file and sends mouse and
   keyboard events straight to the app's own views (no system-wide input, the real cursor stays
   where it is, and the app never makes itself the active app), picks menu items and saves window
   snapshots. The events go through the same
   handlers as real AppKit input, so they exercise hit testing, capture, activation, keyboard
   translation and accelerators.

   One command per line; `#` starts a comment. Coordinates are logical pixels in the client
   view of the current window, from its top-left corner.
     window <title text>        make the top-level window whose title contains the text current
     waitwin <title text> [ms]  wait (default 10 s) for such a window, then make it current
     wait <ms>
     move <x> <y> | click <x> <y> | dblclick <x> <y> | rclick <x> <y>
     drag <x1> <y1> <x2> <y2> [steps]
     type <text>                the rest of the line, typed on a US layout
     key <combo>                enter, tab, esc, backspace, delete, insert, up, down, left, right, home,
                                end, pgup, pgdn, f1-f12, space, a letter or digit; with ctrl+,
                                shift+, alt+ or cmd+ in front
     menu <path>                a menu bar item, such as File/Save (& and trailing ... ignored)
     menus                      list the menu bar on stderr (opening each menu, as a user would)
     windows                    list the current window's child windows on stderr
     shot <file.png>            the current window's client area
     close                      the window's close button
     minimize | restore         the minimize button, and bringing the window back from the Dock
     quit                       Quit from the app menu
     env <NAME>=<value>         set an environment variable, such as a ROSETTOST_TEST_* answer
                                for the next common dialog (gui/comdlg.c)
     log <text>                 a line on stderr */
#ifdef __APPLE__
static uint64_t g_script_hwnd;
static void rt_ns_set_menu_bar(RtWnd *w); /* menu.c */

/* The top-level window whose title contains `want` (UTF-8), or 0. Main thread. */
static uint64_t rt_script_find(const char *want) {
    uint64_t tops[512];
    int n = rt_wnd_toplevels(tops, 512);
    for (int i = 0; i < n; i++) {
        RtWnd *w = rt_wnd(tops[i]);
        if (!w || !(w->style & WS_VISIBLE) || !w->ns_view) continue;
        char *t = rt_gui_w2a(w->text ? w->text : (const uint16_t *)u"", -1);
        bool hit = strstr(t, want) != NULL;
        free(t);
        if (hit) return tops[i];
    }
    return 0;
}

static uint64_t rt_script_current(void) {
    if (g_script_hwnd && rt_wnd(g_script_hwnd)) return g_script_hwnd;
    if (g_active && rt_wnd(g_active) && rt_wnd(g_active)->ns_view) return g_active;
    return rt_script_find("");
}

static void rt_script_mouse(NSEventType type, int x, int y, int clicks) {
    RtWnd *w = rt_wnd(rt_script_current());
    if (!w || !w->ns_view) return;
    RtGuiView *v = (__bridge RtGuiView *)w->ns_view;
    NSPoint p = [v convertPoint:NSMakePoint(x + 0.5, y + 0.5) toView:nil];
    NSEvent *e = [NSEvent mouseEventWithType:type location:p modifierFlags:0 timestamp:[[NSProcessInfo processInfo] systemUptime]
                                windowNumber:[[v window] windowNumber] context:nil eventNumber:0 clickCount:clicks pressure:1.0];
    switch (type) {
    case NSEventTypeLeftMouseDown: [v mouseDown:e]; break;
    case NSEventTypeLeftMouseUp: [v mouseUp:e]; break;
    case NSEventTypeLeftMouseDragged: [v mouseDragged:e]; break;
    case NSEventTypeRightMouseDown: [v rightMouseDown:e]; break;
    case NSEventTypeRightMouseUp: [v rightMouseUp:e]; break;
    default: [v mouseMoved:e]; break;
    }
}

static NSEventModifierFlags g_script_mods;

static void rt_script_key_event(NSEventType type, unsigned short kc, NSString *chars, NSString *plain) {
    RtWnd *w = rt_wnd(rt_script_current());
    if (!w || !w->ns_view) return;
    RtGuiView *v = (__bridge RtGuiView *)w->ns_view;
    NSEvent *e = [NSEvent keyEventWithType:type location:NSZeroPoint modifierFlags:g_script_mods
                                 timestamp:[[NSProcessInfo processInfo] systemUptime] windowNumber:[[v window] windowNumber]
                                   context:nil characters:chars ?: @"" charactersIgnoringModifiers:plain ?: @"" isARepeat:NO keyCode:kc];
    if (type == NSEventTypeKeyDown) {
        if (g_script_mods & (NSEventModifierFlagCommand | NSEventModifierFlagControl)) [v performKeyEquivalent:e];
        else [v keyDown:e];
    } else if (type == NSEventTypeKeyUp) {
        [v keyUp:e];
    } else {
        [v flagsChanged:e];
    }
}

static void rt_script_modifier(unsigned short kc, NSEventModifierFlags flag, bool down) {
    if (down) g_script_mods |= flag; else g_script_mods &= ~flag;
    rt_script_key_event(NSEventTypeFlagsChanged, kc, nil, nil);
}

/* US layout: the Mac key code of a printable character, and whether it needs Shift. */
static int rt_script_keycode(char c, bool *shift) {
    static const char *plain = "asdfhgzxcv\0bqweryt123465=97-80]ou[ip\0lj'k;\\,/nm.\t `";
    static const char *shifted = "ASDFHGZXCV\0BQWERYT!@#$^%+(&_*)}OU{IP\0LJ\"K:|<?NM>\t ~";
    for (int i = 0; i < 51; i++) {
        if (plain[i] && plain[i] == c) { *shift = false; return i; }
        if (shifted[i] && shifted[i] == c) { *shift = true; return i; }
    }
    if (c == '\n') { *shift = false; return 0x24; }
    return -1;
}

static void rt_script_type_char(char c) {
    bool shift = false;
    int kc = rt_script_keycode(c, &shift);
    if (kc < 0) { fprintf(stderr, "[rosettost script] can't type %#x\n", (unsigned)(unsigned char)c); return; }
    if (shift) rt_script_modifier(56, NSEventModifierFlagShift, true);
    char s[2] = { c == '\n' ? '\r' : c, 0 };
    NSString *ch = [NSString stringWithUTF8String:s];
    rt_script_key_event(NSEventTypeKeyDown, (unsigned short)kc, ch, ch);
    rt_script_key_event(NSEventTypeKeyUp, (unsigned short)kc, ch, ch);
    if (shift) rt_script_modifier(56, NSEventModifierFlagShift, false);
}

static void rt_script_key_combo(char *combo) {
    static const struct { const char *name; unsigned short kc; unichar ch; } named[] = {
        { "enter", 0x24, '\r' }, { "tab", 0x30, '\t' }, { "esc", 0x35, 0x1B }, { "backspace", 0x33, 0x7F },
        { "delete", 0x75, 0xF728 }, { "insert", 0x72, 0xF727 }, { "up", 0x7E, 0xF700 }, { "down", 0x7D, 0xF701 }, { "left", 0x7B, 0xF702 },
        { "right", 0x7C, 0xF703 }, { "home", 0x73, 0xF729 }, { "end", 0x77, 0xF72B }, { "pgup", 0x74, 0xF72C },
        { "pgdn", 0x79, 0xF72D }, { "space", 0x31, ' ' }, { "f1", 0x7A, 0xF704 }, { "f2", 0x78, 0xF705 },
        { "f3", 0x63, 0xF706 }, { "f4", 0x76, 0xF707 }, { "f5", 0x60, 0xF708 }, { "f6", 0x61, 0xF709 },
        { "f7", 0x62, 0xF70A }, { "f8", 0x64, 0xF70B }, { "f9", 0x65, 0xF70C }, { "f10", 0x6D, 0xF70D },
        { "f11", 0x67, 0xF70E }, { "f12", 0x6F, 0xF70F },
    };
    static const struct { const char *name; unsigned short kc; NSEventModifierFlags flag; } mods[] = {
        { "ctrl", 59, NSEventModifierFlagControl }, { "shift", 56, NSEventModifierFlagShift },
        { "alt", 58, NSEventModifierFlagOption }, { "cmd", 55, NSEventModifierFlagCommand },
    };
    int held[4], nheld = 0;
    char *key = combo, *plus;
    while ((plus = strchr(key, '+')) && plus[1]) {
        *plus = 0;
        for (int i = 0; i < 4; i++) if (!strcmp(key, mods[i].name) && nheld < 4) { held[nheld++] = i; rt_script_modifier(mods[i].kc, mods[i].flag, true); }
        key = plus + 1;
    }
    int kc = -1; unichar ch = 0;
    for (size_t i = 0; i < sizeof(named) / sizeof(named[0]); i++) if (!strcmp(key, named[i].name)) { kc = named[i].kc; ch = named[i].ch; }
    if (kc < 0 && strlen(key) == 1) { bool sh; kc = rt_script_keycode(key[0], &sh); ch = (unichar)key[0]; }
    if (kc < 0) fprintf(stderr, "[rosettost script] unknown key %s\n", key);
    else {
        NSString *s = [NSString stringWithCharacters:&ch length:1];
        NSString *shown = s;
        if (g_script_mods & NSEventModifierFlagControl && ch >= 'a' && ch <= 'z') { unichar c = (unichar)(ch - 'a' + 1); shown = [NSString stringWithCharacters:&c length:1]; }
        rt_script_key_event(NSEventTypeKeyDown, (unsigned short)kc, shown, s);
        rt_script_key_event(NSEventTypeKeyUp, (unsigned short)kc, shown, s);
    }
    while (nheld--) rt_script_modifier(mods[held[nheld]].kc, mods[held[nheld]].flag, false);
}

/* A menu item's title as the user reads it: without '&', the accelerator text and a trailing
   "...". A menu bar item shows its submenu's title. */
static NSString *rt_script_item_title(NSMenuItem *it) {
    return [[it title] length] || ![it submenu] ? [it title] : [[it submenu] title];
}
static NSString *rt_script_plain_title(NSString *t) {
    t = [t stringByReplacingOccurrencesOfString:@"&" withString:@""];
    NSRange tab = [t rangeOfString:@"\t"];
    if (tab.location != NSNotFound) t = [t substringToIndex:tab.location];
    while ([t hasSuffix:@"."] || [t hasSuffix:@"…"]) t = [t substringToIndex:[t length] - 1];
    return [t stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]];
}

/* The menu bar follows the key window, and a scripted app runs in the background without one:
   show the current window's menus, as clicking on it would. */
static void rt_script_window_menus(void) {
    RtWnd *w = rt_wnd(rt_script_current());
    if (w) rt_ns_set_menu_bar(w);
}

static void rt_script_menu(const char *path) {
    rt_script_window_menus();
    NSArray<NSString *> *parts = [[NSString stringWithUTF8String:path] componentsSeparatedByString:@"/"];
    NSMenu *m = [NSApp mainMenu];
    for (NSUInteger i = 0; i < [parts count] && m; i++) {
        NSMenuItem *found = nil;
        if (i > 0) {
            /* what AppKit does as a menu opens */
            id<NSMenuDelegate> dg = [m delegate];
            if ([dg respondsToSelector:@selector(menuNeedsUpdate:)]) [dg menuNeedsUpdate:m];
            if ([dg respondsToSelector:@selector(menuWillOpen:)]) [dg menuWillOpen:m];
        }
        for (NSMenuItem *it in [m itemArray]) {
            if ([rt_script_plain_title(rt_script_item_title(it)) caseInsensitiveCompare:rt_script_plain_title(parts[i])] == NSOrderedSame) { found = it; break; }
        }
        if (!found) { fprintf(stderr, "[rosettost script] no menu item %s\n", [parts[i] UTF8String]); return; }
        if (i + 1 == [parts count]) {
            if (![found isEnabled]) { fprintf(stderr, "[rosettost script] menu item %s is disabled\n", path); return; }
            [m performActionForItemAtIndex:[m indexOfItem:found]];
            return;
        }
        m = [found submenu];
    }
}

static void rt_script_list_menu(NSMenu *m, int depth) {
    for (NSMenuItem *it in [m itemArray]) {
        if ([it isSeparatorItem]) continue;
        fprintf(stderr, "[rosettost script] %*s%s%s\n", depth * 2, "", [rt_script_plain_title(rt_script_item_title(it)) UTF8String], [it isEnabled] ? "" : " (disabled)");
        NSMenu *sub = [it submenu];
        if (!sub) continue;
        id<NSMenuDelegate> dg = [sub delegate];
        if ([dg respondsToSelector:@selector(menuNeedsUpdate:)]) [dg menuNeedsUpdate:sub];
        if ([dg respondsToSelector:@selector(menuWillOpen:)]) [dg menuWillOpen:sub];
        rt_script_list_menu(sub, depth + 1);
    }
}

static void rt_script_list_windows(RtWnd *w, int depth) {
    char *cls = rt_gui_w2a(g_classes[w->cls].name, -1);
    char *t = rt_gui_w2a(w->text ? w->text : (const uint16_t *)u"", -1);
    fprintf(stderr, "[rosettost script] %*s%llx %s id=%llu (%d,%d,%d,%d)%s \"%.40s\"\n", depth * 2, "", (unsigned long long)w->hwnd, cls,
            (unsigned long long)w->id, w->wr.l, w->wr.t, w->wr.r, w->wr.b, (w->style & WS_VISIBLE) ? "" : " hidden", t);
    free(cls); free(t);
    for (int c = w->first_child; c >= 0; c = g_wnds[c].next_sibling) rt_script_list_windows(&g_wnds[c], depth + 1);
}

static void rt_script_shot(const char *path) {
    RtWnd *w = rt_wnd(rt_script_current());
    if (!w || !w->surf) { fprintf(stderr, "[rosettost script] no window to snapshot\n"); return; }
    RtSurf *s = w->surf;
    pthread_mutex_lock(&s->mu);
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef cg = CGBitmapContextCreate(rt_surf_row(s, 0), (size_t)s->w, (size_t)s->h, 8, (size_t)s->stride * 4, cs,
                                            (CGBitmapInfo)kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little);
    CGImageRef img = cg ? CGBitmapContextCreateImage(cg) : NULL;
    pthread_mutex_unlock(&s->mu);
    if (img) {
        NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithCGImage:img];
        NSData *png = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
        if (![png writeToFile:[NSString stringWithUTF8String:path] atomically:YES]) fprintf(stderr, "[rosettost script] can't write %s\n", path);
        CGImageRelease(img);
    }
    if (cg) CGContextRelease(cg);
    CGColorSpaceRelease(cs);
}

static void rt_script_on_main(void (^block)(void)) { dispatch_sync(dispatch_get_main_queue(), ^{ @autoreleasepool { block(); } }); }

static void *rt_script_thread(void *arg) {
    FILE *f = fopen((const char *)arg, "r");
    if (!f) { fprintf(stderr, "[rosettost script] can't open %s\n", (const char *)arg); return NULL; }
    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        if (!strchr(line, '\n') && !feof(f)) {
            /* longer than the buffer: skip the whole line rather than run its pieces */
            fprintf(stderr, "[rosettost script] line too long, skipped\n");
            int ch;
            while ((ch = fgetc(f)) != EOF && ch != '\n') {}
            continue;
        }
        line[strcspn(line, "\r\n")] = 0;
        char *cmd = line;
        while (*cmd == ' ' || *cmd == '\t') cmd++;
        if (!*cmd || *cmd == '#') continue;
        char *rest = cmd + strcspn(cmd, " \t");
        if (*rest) { *rest++ = 0; while (*rest == ' ' || *rest == '\t') rest++; }
        int a = 0, b = 0, c = 0, d = 0, e = 0;
        int nums = sscanf(rest, "%d %d %d %d %d", &a, &b, &c, &d, &e);
        if (!strcmp(cmd, "wait")) {
            usleep((useconds_t)a * 1000u);
        } else if (!strcmp(cmd, "window") || !strcmp(cmd, "waitwin")) {
            char want[512]; snprintf(want, sizeof(want), "%s", rest);
            int timeout = 10000;
            if (!strcmp(cmd, "waitwin")) {
                char *sp = strrchr(want, ' ');
                /* a trailing word of digits only is the timeout in ms; "Report 2.txt" is a title */
                size_t nd = sp ? strspn(sp + 1, "0123456789") : 0;
                if (nd && nd <= 9 && sp[1 + nd] == 0) { timeout = atoi(sp + 1); *sp = 0; }
            } else {
                timeout = 0;
            }
            __block uint64_t found = 0;
            for (int waited = 0;; waited += 50) {
                const char *wp = want;
                rt_script_on_main(^{ found = rt_script_find(wp); });
                if (found || waited >= timeout) break;
                usleep(50000);
            }
            if (found) g_script_hwnd = found;
            else fprintf(stderr, "[rosettost script] no window titled like \"%s\"\n", want);
        } else if (!strcmp(cmd, "move") && nums >= 2) {
            rt_script_on_main(^{ rt_script_mouse(NSEventTypeMouseMoved, a, b, 0); });
        } else if ((!strcmp(cmd, "click") || !strcmp(cmd, "dblclick")) && nums >= 2) {
            int clicks = cmd[0] == 'd' ? 2 : 1;
            for (int k = 1; k <= clicks; k++) {
                rt_script_on_main(^{ rt_script_mouse(NSEventTypeLeftMouseDown, a, b, k); });
                usleep(20000);
                rt_script_on_main(^{ rt_script_mouse(NSEventTypeLeftMouseUp, a, b, k); });
                usleep(20000);
            }
        } else if (!strcmp(cmd, "rclick") && nums >= 2) {
            rt_script_on_main(^{ rt_script_mouse(NSEventTypeRightMouseDown, a, b, 1); });
            usleep(20000);
            rt_script_on_main(^{ rt_script_mouse(NSEventTypeRightMouseUp, a, b, 1); });
        } else if (!strcmp(cmd, "drag") && nums >= 4) {
            int steps = nums >= 5 && e > 0 ? e : 10;
            rt_script_on_main(^{ rt_script_mouse(NSEventTypeLeftMouseDown, a, b, 1); });
            for (int k = 1; k <= steps; k++) {
                int x = a + (c - a) * k / steps, y = b + (d - b) * k / steps;
                usleep(15000);
                rt_script_on_main(^{ rt_script_mouse(NSEventTypeLeftMouseDragged, x, y, 1); });
            }
            rt_script_on_main(^{ rt_script_mouse(NSEventTypeLeftMouseUp, c, d, 1); });
        } else if (!strcmp(cmd, "type")) {
            for (char *p = rest; *p; p++) {
                char ch = *p;
                rt_script_on_main(^{ rt_script_type_char(ch); });
                usleep(10000);
            }
        } else if (!strcmp(cmd, "key")) {
            char combo[128]; snprintf(combo, sizeof(combo), "%s", rest);
            char *cp = combo;
            rt_script_on_main(^{ rt_script_key_combo(cp); });
        } else if (!strcmp(cmd, "menu")) {
            rt_script_on_main(^{ rt_script_menu(rest); });
        } else if (!strcmp(cmd, "windows")) {
            rt_script_on_main(^{ RtWnd *w = rt_wnd(rt_script_current()); if (w) rt_script_list_windows(w, 0); });
        } else if (!strcmp(cmd, "menus")) {
            rt_script_on_main(^{ rt_script_window_menus(); rt_script_list_menu([NSApp mainMenu], 0); });
        } else if (!strcmp(cmd, "shot")) {
            rt_script_on_main(^{ rt_script_shot(rest); });
        } else if (!strcmp(cmd, "close")) {
            rt_script_on_main(^{
                RtWnd *w = rt_wnd(rt_script_current());
                if (w && w->ns_window) [(__bridge NSWindow *)w->ns_window performClose:nil];
            });
        } else if (!strcmp(cmd, "minimize") || !strcmp(cmd, "restore")) {
            bool mini = !strcmp(cmd, "minimize");
            rt_script_on_main(^{
                RtWnd *w = rt_wnd(rt_script_current());
                if (!w || !w->ns_window) return;
                NSWindow *nsw = (__bridge NSWindow *)w->ns_window;
                if (mini) [nsw miniaturize:nil]; else [nsw deminiaturize:nil];
            });
        } else if (!strcmp(cmd, "quit")) {
            rt_script_on_main(^{ [NSApp terminate:nil]; });
        } else if (!strcmp(cmd, "env") && strchr(rest, '=')) {
            char *eq = strchr(rest, '=');
            *eq = 0;
            const char *name = rest, *value = eq + 1;
            rt_script_on_main(^{ setenv(name, value, 1); }); /* on the thread that reads it */
        } else if (!strcmp(cmd, "log")) {
            fprintf(stderr, "[rosettost script] %s\n", rest);
        } else {
            fprintf(stderr, "[rosettost script] unknown command: %s\n", cmd);
        }
        usleep(30000); /* let the app handle each step */
    }
    fclose(f);
    return NULL;
}

/* Called once AppKit is up. */
static void rt_script_start(void) {
    const char *path = getenv("ROSETTOST_GUI_SCRIPT");
    if (!path || !*path) return;
    pthread_t t;
    if (pthread_create(&t, NULL, rt_script_thread, (void *)path) == 0) pthread_detach(t);
}
#else
static __attribute__((unused)) void rt_script_start(void) {}
#endif
