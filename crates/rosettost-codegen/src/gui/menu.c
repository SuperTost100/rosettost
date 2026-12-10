/* ============================ Menus and accelerators ============================
   Menus are Windows menu objects kept here. The menu bar of the active top-level window shows
   in the Mac menu bar after the application menu, with the window's system menu (when the app
   added items to it) as a menu named after the window. Before AppKit opens a menu the window
   gets WM_INITMENU and WM_INITMENUPOPUP, as on Windows, and the NSMenu is rebuilt from the
   menu object, so EnableMenuItem and CheckMenuItem in those handlers show. A click posts
   WM_COMMAND (WM_SYSCOMMAND for system menu items). TrackPopupMenu uses an NSMenu popup.
   Keyboard shortcuts stay with the app (its accelerator tables); the menu only shows them. */

#define RT_GUI_HAVE_MENUS 1

typedef struct {
    uint32_t type;    /* MFT_* */
    uint32_t state;   /* MFS_* */
    uint64_t id;
    uint64_t sub;     /* HMENU of a popup */
    uint16_t *text;
    uint64_t data;    /* dwItemData */
    uint64_t bmp;     /* hbmpItem */
    bool line;        /* last given MFT_SEPARATOR and no caption since (see rt_ns_item_is_separator) */
} RtMenuItem;

typedef struct {
    bool used;
    uint16_t gen;
    bool popup;
    bool sysmenu;
    uint64_t sys_owner;
    int n, cap;
    RtMenuItem *items;
    uint32_t style;
    uint64_t menu_data, ctx_help, back_brush;
    uint32_t max_h;
} RtMenu;

#define RT_MENU_BASE 0x04000000ULL
#define RT_MAX_MENUS 1024
static RtMenu g_menus[RT_MAX_MENUS];
static pthread_mutex_t g_menu_mu = PTHREAD_MUTEX_INITIALIZER;

#define MF_STRING 0x0000u
#define MF_GRAYED 0x0001u
#define MF_DISABLED 0x0002u
#define MF_BITMAP 0x0004u
#define MF_CHECKED 0x0008u
#define MF_POPUP 0x0010u
#define MF_MENUBARBREAK 0x0020u
#define MF_MENUBREAK 0x0040u
#define MF_OWNERDRAW 0x0100u
#define MF_SEPARATOR 0x0800u
#define MF_BYPOSITION 0x0400u
#define MF_DEFAULT 0x1000u
#define MF_RIGHTJUSTIFY 0x4000u
#define MFT_RADIOCHECK 0x0200u
#define MFS_HILITE 0x0080u

static uint64_t rt_menu_handle(int i) { return RT_MENU_BASE | ((uint64_t)(g_menus[i].gen & 0xFFu) << 16) | (uint64_t)i; }
static RtMenu *rt_menu(uint64_t h) {
    if ((h & ~0xFFFFFFULL) != RT_MENU_BASE) return NULL;
    int i = (int)(h & 0xFFFFu);
    if (i >= RT_MAX_MENUS || !g_menus[i].used || (g_menus[i].gen & 0xFFu) != ((h >> 16) & 0xFFu)) return NULL;
    return &g_menus[i];
}
static uint64_t rt_menu_new(bool popup) {
    pthread_mutex_lock(&g_menu_mu);
    for (int i = 1; i < RT_MAX_MENUS; i++) {
        if (g_menus[i].used) continue;
        uint16_t gen = (uint16_t)(g_menus[i].gen + 1);
        memset(&g_menus[i], 0, sizeof(RtMenu));
        g_menus[i].gen = gen ? gen : 1;
        g_menus[i].used = true;
        g_menus[i].popup = popup;
        uint64_t h = rt_menu_handle(i);
        pthread_mutex_unlock(&g_menu_mu);
        return h;
    }
    pthread_mutex_unlock(&g_menu_mu);
    g_last_error = 8;
    return 0;
}
static void rt_menu_destroy(uint64_t h) {
    RtMenu *m = rt_menu(h);
    if (!m) return;
    for (int i = 0; i < m->n; i++) {
        free(m->items[i].text);
        if (m->items[i].sub) rt_menu_destroy(m->items[i].sub);
    }
    free(m->items);
    m->used = false;
}

/* The item `id` (by command or by position), searching submenus for commands. */
static RtMenuItem *rt_menu_find(RtMenu *m, uint64_t id, bool by_pos, RtMenu **owner, int *index) {
    if (!m) return NULL;
    if (by_pos) {
        if (id >= (uint64_t)m->n) return NULL;
        if (owner) *owner = m;
        if (index) *index = (int)id;
        return &m->items[id];
    }
    for (int i = 0; i < m->n; i++) {
        if (!(m->items[i].type & MF_POPUP) && m->items[i].id == id) { if (owner) *owner = m; if (index) *index = i; return &m->items[i]; }
    }
    for (int i = 0; i < m->n; i++) {
        if (m->items[i].sub) { RtMenuItem *r = rt_menu_find(rt_menu(m->items[i].sub), id, false, owner, index); if (r) return r; }
    }
    /* a popup's own handle also works as its id */
    for (int i = 0; i < m->n; i++) if (m->items[i].sub && m->items[i].sub == id) { if (owner) *owner = m; if (index) *index = i; return &m->items[i]; }
    return NULL;
}

/* Whether `target` is `h` or one of its submenus, at any depth. */
static bool rt_menu_reaches(uint64_t h, uint64_t target, int depth) {
    if (h == target) return true;
    RtMenu *m = rt_menu(h);
    if (!m || depth > 64) return depth > 64; /* deeper than any real menu: treat as a loop */
    for (int i = 0; i < m->n; i++) if (m->items[i].sub && rt_menu_reaches(m->items[i].sub, target, depth + 1)) return true;
    return false;
}
/* Whether attaching `sub` under `m` would make a menu its own descendant. */
static bool rt_menu_would_loop(RtMenu *m, uint64_t sub) {
    if (!m || !sub) return false;
    if (rt_menu_reaches(sub, rt_menu_handle((int)(m - g_menus)), 0)) { g_last_error = 87; return true; }
    return false;
}

/* Insert an item before position `pos` (-1: at the end). */
static bool rt_menu_insert(RtMenu *m, int pos, uint32_t flags, uint64_t id_or_sub, const uint16_t *text) {
    if (!m) { g_last_error = 1401; return false; } /* ERROR_INVALID_MENU_HANDLE */
    if ((flags & MF_POPUP) && rt_menu_would_loop(m, id_or_sub)) return false;
    if (m->n == m->cap) { m->cap = m->cap ? m->cap * 2 : 8; m->items = (RtMenuItem *)realloc(m->items, sizeof(RtMenuItem) * (size_t)m->cap); }
    if (pos < 0 || pos > m->n) pos = m->n;
    memmove(m->items + pos + 1, m->items + pos, sizeof(RtMenuItem) * (size_t)(m->n - pos));
    RtMenuItem *it = &m->items[pos];
    memset(it, 0, sizeof(*it));
    it->type = flags & (MF_BITMAP | MF_OWNERDRAW | MF_SEPARATOR | MF_MENUBREAK | MF_MENUBARBREAK | MF_RIGHTJUSTIFY | MFT_RADIOCHECK | MF_POPUP);
    it->state = flags & (MF_GRAYED | MF_DISABLED | MF_CHECKED | MF_DEFAULT);
    if (flags & MF_POPUP) { it->sub = id_or_sub; it->id = id_or_sub; RtMenu *s = rt_menu(id_or_sub); if (s) s->popup = true; }
    else it->id = id_or_sub;
    if (flags & (MF_OWNERDRAW | MF_BITMAP)) it->data = (uint64_t)(uintptr_t)text;
    else if (text) it->text = rt_gui_wdup(text, -1);
    m->n++;
    return true;
}

static void rt_menu_changed(void);

/* ---- resources ---- */
static const uint8_t *rt_menu_parse(uint64_t hmenu, const uint8_t *p, const uint8_t *end, bool ex, int depth) {
    RtMenu *m = rt_menu(hmenu);
    if (!m || depth > 16) return end;
    for (;;) {
        if (p + 2 > end) return end;
        if (!ex) {
            uint16_t opt; memcpy(&opt, p, 2); p += 2;
            uint16_t id = 0;
            if (!(opt & MF_POPUP)) { memcpy(&id, p, 2); p += 2; }
            const uint16_t *text = (const uint16_t *)(const void *)p;
            size_t len = 0; while (p + 2 * len + 2 <= end && text[len]) len++;
            uint16_t *t = rt_gui_wdup(text, (int)len);
            p += 2 * (len + 1);
            uint32_t flags = opt & ~0x80u;
            if (!(opt & MF_POPUP) && id == 0 && len == 0) flags |= MF_SEPARATOR;
            if (opt & MF_POPUP) {
                uint64_t sub = rt_menu_new(true);
                rt_menu_insert(rt_menu(hmenu), -1, flags, sub, t);
                p = rt_menu_parse(sub, p, end, false, depth + 1);
            } else rt_menu_insert(rt_menu(hmenu), -1, flags, id, t);
            free(t);
            if (opt & 0x80u) return p; /* MF_END */
        } else {
            if (p + 14 > end) return end;
            uint32_t type, state, id; uint16_t res;
            memcpy(&type, p, 4); memcpy(&state, p + 4, 4); memcpy(&id, p + 8, 4); memcpy(&res, p + 12, 2);
            p += 14;
            const uint16_t *text = (const uint16_t *)(const void *)p;
            size_t len = 0; while (p + 2 * len + 2 <= end && text[len]) len++;
            uint16_t *t = rt_gui_wdup(text, (int)len);
            p += 2 * (len + 1);
            p = (const uint8_t *)(((uintptr_t)p + 3) & ~(uintptr_t)3);
            uint32_t flags = (type & 0xFFFFu) | (state & (MF_GRAYED | MF_DISABLED | MF_CHECKED | MF_DEFAULT));
            if (res & 1u) {
                p += 4; /* dwHelpId */
                uint64_t sub = rt_menu_new(true);
                rt_menu_insert(rt_menu(hmenu), -1, flags | MF_POPUP, sub, t);
                rt_menu_find(rt_menu(hmenu), (uint64_t)(rt_menu(hmenu)->n - 1), true, NULL, NULL)->id = id ? id : sub;
                p = rt_menu_parse(sub, p, end, true, depth + 1);
            } else rt_menu_insert(rt_menu(hmenu), -1, flags, id, t);
            free(t);
            if (res & 0x80u) return p;
        }
    }
}
static uint64_t rt_menu_from_template(const uint8_t *data, size_t size) {
    if (!data || size < 4) { g_last_error = 87; return 0; }
    uint16_t ver, hdr; memcpy(&ver, data, 2); memcpy(&hdr, data + 2, 2);
    uint64_t h = rt_menu_new(false);
    if (!h) return 0;
    if (ver == 1) rt_menu_parse(h, data + 4 + hdr, data + size, true, 0);
    else rt_menu_parse(h, data + 4 + hdr, data + size, false, 0);
    return h;
}
/* Resource lookup with a UTF-16 or integer name. */
static bool rt_gui_find_res(uint64_t hinst, uint32_t type, const uint16_t *name, uint64_t id, uint8_t **data, uint32_t *size) {
    char n8[256];
    const char *ns = NULL;
    if (name) { rt_gui_copy_a(n8, sizeof(n8), name); ns = n8; }
    return rt_resource_find_s(hinst, type, NULL, id, ns, 0, data, size, NULL);
}
static uint64_t rt_menu_load(uint64_t hinst, uint64_t name, bool wide) {
    uint16_t *w = rt_arg_wstr(name, wide);
    uint8_t *d; uint32_t sz;
    bool ok = rt_gui_find_res(hinst, 4, w, w ? 0 : name, &d, &sz); /* RT_MENU */
    free(w);
    if (!ok) return 0;
    return rt_menu_from_template(d, sz);
}
static uint64_t rt_menu_load_for_class(RtClass *k, uint64_t hinst) {
    if (!k->menu_name) return 0;
    return rt_menu_load(hinst, k->menu_name, true);
}

/* ---- the system menu ---- */
static uint64_t rt_sysmenu_new(uint64_t hwnd) {
    uint64_t h = rt_menu_new(true);
    RtMenu *m = rt_menu(h);
    if (!m) return 0;
    m->sysmenu = true; m->sys_owner = hwnd;
    static const struct { uint32_t id; const char *t; } items[] = {
        { 0xF120, "&Restore" }, { 0xF010, "&Move" }, { 0xF000, "&Size" }, { 0xF020, "Mi&nimize" }, { 0xF030, "Ma&ximize" }, { 0, "" }, { 0xF060, "&Close\tAlt+F4" },
    };
    for (size_t i = 0; i < sizeof(items) / sizeof(items[0]); i++) {
        uint16_t *t = rt_gui_a2w(items[i].t, -1);
        rt_menu_insert(m, -1, items[i].id ? MF_STRING : MF_SEPARATOR, items[i].id, items[i].id ? t : NULL);
        free(t);
    }
    return h;
}
#define RT_MAX_SYSMENUS 64
static struct { uint64_t hwnd, menu; } g_sysmenus[RT_MAX_SYSMENUS];
static uint64_t rt_get_system_menu(uint64_t hwnd, bool revert) {
    for (int i = 0; i < RT_MAX_SYSMENUS; i++) if (g_sysmenus[i].hwnd == hwnd && rt_menu(g_sysmenus[i].menu)) {
        if (revert) { rt_menu_destroy(g_sysmenus[i].menu); g_sysmenus[i].hwnd = 0; return 0; }
        return g_sysmenus[i].menu;
    }
    if (revert) return 0;
    for (int i = 0; i < RT_MAX_SYSMENUS; i++) if (!g_sysmenus[i].hwnd || !rt_wnd(g_sysmenus[i].hwnd)) {
        g_sysmenus[i].hwnd = hwnd;
        g_sysmenus[i].menu = rt_sysmenu_new(hwnd);
        return g_sysmenus[i].menu;
    }
    return 0;
}
static bool rt_sysmenu_customized(uint64_t hwnd) {
    for (int i = 0; i < RT_MAX_SYSMENUS; i++) if (g_sysmenus[i].hwnd == hwnd) { RtMenu *m = rt_menu(g_sysmenus[i].menu); return m && m->n != 7; }
    return false;
}
static uint64_t rt_sysmenu_of(uint64_t hwnd) {
    for (int i = 0; i < RT_MAX_SYSMENUS; i++) if (g_sysmenus[i].hwnd == hwnd) return g_sysmenus[i].menu;
    return 0;
}
/* Whether system command `sc` is enabled in `hwnd`'s system menu: true unless the app took
   the menu with GetSystemMenu and grayed or disabled that item. */
static bool rt_sysmenu_item_enabled(uint64_t hwnd, uint32_t sc) {
    RtMenuItem *it = rt_menu_find(rt_menu(rt_sysmenu_of(hwnd)), sc, false, NULL, NULL);
    return !it || !(it->state & (MF_GRAYED | MF_DISABLED));
}
static void rt_menu_window_gone(uint64_t hwnd) {
    for (int i = 0; i < RT_MAX_SYSMENUS; i++) if (g_sysmenus[i].hwnd == hwnd) { rt_menu_destroy(g_sysmenus[i].menu); g_sysmenus[i].hwnd = 0; }
}

/* ---- Cocoa ---- */
#ifdef __APPLE__
/* "&File" -> "File"; "Save\tCtrl+S" -> "Save" with the shortcut parsed out. */
static NSString *rt_menu_title(const uint16_t *t, NSString **key, NSEventModifierFlags *mods) {
    *key = @""; *mods = 0;
    if (!t) return @"";
    size_t n = rt_wcslen16(t);
    uint16_t *buf = (uint16_t *)rt_gui_xalloc((n + 1) * 2);
    size_t k = 0, tab = n;
    for (size_t i = 0; i < n; i++) {
        if (t[i] == '\t' || (t[i] == '\\' && i + 1 < n && t[i + 1] == 'a')) { tab = i; break; }
        if (t[i] == '&') { if (i + 1 < n && t[i + 1] == '&') { buf[k++] = '&'; i++; } continue; }
        buf[k++] = t[i];
    }
    NSString *title = [NSString stringWithCharacters:(const unichar *)buf length:k];
    free(buf);
    if (tab < n) {
        NSString *acc = [NSString stringWithCharacters:(const unichar *)(t + tab + 1) length:n - tab - 1];
        NSArray *parts = [acc componentsSeparatedByString:@"+"];
        NSEventModifierFlags m = 0;
        NSString *last = @"";
        for (NSString *p in parts) {
            NSString *q = [[p stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]] lowercaseString];
            if ([q isEqualToString:@"ctrl"] || [q isEqualToString:@"strg"]) m |= NSEventModifierFlagCommand;
            else if ([q isEqualToString:@"shift"] || [q isEqualToString:@"umschalt"]) m |= NSEventModifierFlagShift;
            else if ([q isEqualToString:@"alt"]) m |= NSEventModifierFlagOption;
            else last = q;
        }
        if ([last length] == 1) { *key = last; *mods = m; }
        else if ([last length] >= 2 && [last characterAtIndex:0] == 'f') {
            int fk = [[last substringFromIndex:1] intValue];
            if (fk >= 1 && fk <= 24) { unichar ch = (unichar)(NSF1FunctionKey + fk - 1); *key = [NSString stringWithCharacters:&ch length:1]; *mods = m; }
        } else if ([last isEqualToString:@"del"] || [last isEqualToString:@"delete"]) { unichar ch = NSDeleteFunctionKey; *key = [NSString stringWithCharacters:&ch length:1]; *mods = m; }
    }
    return title;
}

@interface RtMenuTarget : NSObject <NSMenuDelegate>
@property (nonatomic, assign) uint64_t hwnd;
@end
static NSMenu *rt_ns_build_menu(uint64_t hmenu, RtMenuTarget *target, bool sys);
static void rt_ns_fill_menu(NSMenu *nm, uint64_t hmenu, RtMenuTarget *target, bool sys);
static RtMenuTarget *g_menu_target;
static uint64_t g_popup_choice = 0;
static bool g_in_popup = false;

@implementation RtMenuTarget
- (void)itemClicked:(NSMenuItem *)item {
    uint64_t id = (uint64_t)[item tag];
    bool sys = [[item representedObject] boolValue];
    if (g_in_popup) { g_popup_choice = id ? id : (uint64_t)-1; return; }
    if (sys) rt_msg_post(self.hwnd, WM_SYSCOMMAND, id, 0);
    else rt_msg_post(self.hwnd, WM_COMMAND, RT_MAKELONG(id, 0), 0);
}
- (void)menuNeedsUpdate:(NSMenu *)menu {
    /* WM_INITMENUPOPUP from the window's thread, then rebuild the items. */
    NSNumber *hm = objc_getAssociatedObject(menu, "rt_hmenu");
    NSNumber *sy = objc_getAssociatedObject(menu, "rt_sys");
    if (!hm) return;
    uint64_t h = [hm unsignedLongLongValue];
    bool sys = [sy boolValue];
    RtWnd *w = rt_wnd(self.hwnd);
    if (w && w->tid == (uint32_t)rt_thread_id()) rt_msg_send(self.hwnd, WM_INITMENUPOPUP, h, RT_MAKELONG(0, sys ? 1 : 0), true);
    rt_ns_fill_menu(menu, h, self, sys);
}
- (void)menuWillOpen:(NSMenu *)menu {
    NSNumber *top = objc_getAssociatedObject(menu, "rt_top");
    RtWnd *w = rt_wnd(self.hwnd);
    if (top && w && w->tid == (uint32_t)rt_thread_id() && w->hmenu) rt_msg_send(self.hwnd, WM_INITMENU, w->hmenu, 0, true);
}
@end

/* The title an item shows in an NSMenu. An owner-drawn item shows the text it was given with
   MIIM_STRING, as the LCL gives every popup item its caption; without text it stays blank.
   shortcut: the app's own WM_DRAWITEM drawing (icons, colors) isn't shown; render it into the
   item's image when an app's menus need it. */
/* A separator line: MFT_SEPARATOR, or an owner-drawn item whose last type change before
   becoming owner-drawn was MFT_SEPARATOR. The LCL inserts its menu lines as MFT_OWNERDRAW |
   MFT_SEPARATOR, and every caption, check or shortcut update sets MFT_SEPARATOR and then plain
   MFT_OWNERDRAW without a caption, so on Windows it draws the line itself. */
static bool rt_ns_item_is_separator(const RtMenuItem *it) {
    return (it->type & MF_SEPARATOR) || ((it->type & MF_OWNERDRAW) && it->line);
}

/* An owner-drawn item's shortcut text (after the tab) is the app's own label: it isn't bound as
   a key equivalent, which would let AppKit take keys such as Option+X from the focused control.
   shortcut: the label isn't shown either; draw it into an attributed title when apps need it. */
static NSString *rt_ns_item_title(const RtMenuItem *it, NSString **key, NSEventModifierFlags *mods) {
    if ((it->type & MF_BITMAP) || ((it->type & MF_OWNERDRAW) && !it->text)) { *key = @""; *mods = 0; return @""; }
    NSString *title = rt_menu_title(it->text, key, mods);
    if (it->type & MF_OWNERDRAW) { *key = @""; *mods = 0; }
    return title;
}

/* ROSETTOST_GUI_SELFTEST: the installed Mac menu bar after the application menu, one line per
   menu: its title, then each item's title, "<sep>" for a separator line and "[key]" after an
   item with a key equivalent. */
static void rt_menu_selftest_print(void) {
    NSMenu *bar = [NSApp mainMenu];
    for (NSInteger i = 1; i < [bar numberOfItems]; i++) {
        NSMenuItem *top = [bar itemAtIndex:i];
        NSMutableString *line = [NSMutableString stringWithFormat:@"%@:", [top title]];
        NSMenu *sub = [top submenu];
        for (NSInteger j = 0; j < [sub numberOfItems]; j++) {
            NSMenuItem *ni = [sub itemAtIndex:j];
            if (j) [line appendString:@","];
            if ([ni isSeparatorItem]) { [line appendString:@"<sep>"]; continue; }
            [line appendString:[ni title]];
            if ([[ni keyEquivalent] length]) [line appendFormat:@"[%@]", [ni keyEquivalent]];
        }
        printf("[rosettost gui-selftest] menu=%s\n", [line UTF8String]);
    }
    fflush(stdout);
}

static void rt_ns_fill_menu(NSMenu *nm, uint64_t hmenu, RtMenuTarget *target, bool sys) {
    [nm removeAllItems];
    [nm setAutoenablesItems:NO];
    RtMenu *m = rt_menu(hmenu);
    if (!m) return;
    for (int i = 0; i < m->n; i++) {
        RtMenuItem *it = &m->items[i];
        if (rt_ns_item_is_separator(it)) { [nm addItem:[NSMenuItem separatorItem]]; continue; }
        NSString *key; NSEventModifierFlags mods;
        NSString *title = rt_ns_item_title(it, &key, &mods);
        NSMenuItem *ni = [[NSMenuItem alloc] initWithTitle:title action:@selector(itemClicked:) keyEquivalent:@""];
        [ni setTarget:target];
        [ni setTag:(NSInteger)it->id];
        [ni setRepresentedObject:@(sys)];
        if ([key length]) { [ni setKeyEquivalent:key]; [ni setKeyEquivalentModifierMask:mods]; }
        [ni setEnabled:!(it->state & (MF_GRAYED | MF_DISABLED))];
        [ni setState:(it->state & MF_CHECKED) ? NSControlStateValueOn : NSControlStateValueOff];
        if (it->sub) {
            NSMenu *sub = rt_ns_build_menu(it->sub, target, sys);
            [sub setTitle:title];
            [ni setSubmenu:sub];
            [ni setAction:nil];
        }
        [nm addItem:ni];
    }
}
static NSMenu *rt_ns_build_menu(uint64_t hmenu, RtMenuTarget *target, bool sys) {
    NSMenu *nm = [[NSMenu alloc] initWithTitle:@""];
    objc_setAssociatedObject(nm, "rt_hmenu", @(hmenu), OBJC_ASSOCIATION_RETAIN);
    objc_setAssociatedObject(nm, "rt_sys", @(sys), OBJC_ASSOCIATION_RETAIN);
    [nm setDelegate:target];
    rt_ns_fill_menu(nm, hmenu, target, sys);
    return nm;
}

/* Main thread: the menu bar for the active window `w`. */
static void rt_ns_set_menu_bar(RtWnd *w) {
    rt_nsapp_ensure();
    @autoreleasepool {
        NSMenu *bar = rt_ns_new_menu_bar();
        if (w) {
            if (!g_menu_target) g_menu_target = [[RtMenuTarget alloc] init];
            g_menu_target.hwnd = w->hwnd;
            objc_setAssociatedObject(bar, "rt_top", @1, OBJC_ASSOCIATION_RETAIN);
            [bar setDelegate:g_menu_target];
            /* the window's system menu, when the app put its own items in it */
            if (rt_sysmenu_customized(w->hwnd)) {
                NSMenuItem *si = [[NSMenuItem alloc] initWithTitle:@"" action:nil keyEquivalent:@""];
                NSMenu *sm = rt_ns_build_menu(rt_sysmenu_of(w->hwnd), g_menu_target, true);
                NSString *t = [NSString stringWithCharacters:(const unichar *)w->text length:rt_wcslen16(w->text)];
                if ([t length] > 24) t = [[t substringToIndex:24] stringByAppendingString:@"…"];
                [sm setTitle:[t length] ? t : @"Window"];
                [si setSubmenu:sm];
                [bar addItem:si];
            }
            RtMenu *m = rt_menu(w->hmenu);
            for (int i = 0; m && i < m->n; i++) {
                RtMenuItem *it = &m->items[i];
                NSString *key; NSEventModifierFlags mods;
                NSString *title = rt_menu_title(it->text, &key, &mods);
                NSMenuItem *ni = [[NSMenuItem alloc] initWithTitle:title action:nil keyEquivalent:@""];
                if (it->sub) {
                    NSMenu *sub = rt_ns_build_menu(it->sub, g_menu_target, false);
                    [sub setTitle:title];
                    [ni setSubmenu:sub];
                } else {
                    /* a command directly on the bar: a one-item menu */
                    NSMenu *one = [[NSMenu alloc] initWithTitle:title];
                    NSMenuItem *c = [[NSMenuItem alloc] initWithTitle:title action:@selector(itemClicked:) keyEquivalent:@""];
                    [c setTarget:g_menu_target]; [c setTag:(NSInteger)it->id]; [c setRepresentedObject:@NO];
                    [one addItem:c];
                    [ni setSubmenu:one];
                }
                [ni setEnabled:!(it->state & (MF_GRAYED | MF_DISABLED))];
                [bar addItem:ni];
            }
        }
        [NSApp setMainMenu:bar];
    }
}
static void rt_platform_set_menu(RtWnd *w) {
    if (rt_gui_headless() || !w) return;
    uint64_t hwnd = w->hwnd;
    void (^doit)(void) = ^{ RtWnd *ww = rt_wnd(hwnd); if (ww && (g_active == hwnd || !g_active)) rt_ns_set_menu_bar(ww); };
    if ([NSThread isMainThread]) doit(); else dispatch_async(dispatch_get_main_queue(), doit);
}
static void rt_platform_menus_changed(uint64_t hwnd) {
    RtWnd *w = rt_wnd(hwnd);
    if (w && hwnd == g_active) rt_platform_set_menu(w);
}
static void rt_platform_popup_menu(uint64_t hmenu, uint64_t hwnd, int x, int y, uint32_t flags, uint64_t *chosen) {
    (void)flags;
    *chosen = 0;
    if (rt_gui_headless() || ![NSThread isMainThread]) return;
    RtWnd *w = rt_wnd(hwnd);
    RtWnd *top = w ? rt_wnd_top(w) : NULL;
    if (!top || !top->ns_view) return;
    @autoreleasepool {
        RtMenuTarget *t = [[RtMenuTarget alloc] init];
        t.hwnd = hwnd;
        bool sys = rt_menu(hmenu) && rt_menu(hmenu)->sysmenu;
        if (w && w->tid == (uint32_t)rt_thread_id()) rt_msg_send(hwnd, WM_INITMENUPOPUP, hmenu, RT_MAKELONG(0, sys ? 1 : 0), true);
        NSMenu *nm = rt_ns_build_menu(hmenu, t, sys);
        [nm setDelegate:nil];
        NSView *v = (__bridge NSView *)top->ns_view;
        NSPoint p = NSMakePoint(x - top->wr.l, y - (top->wr.t + top->caption_h));
        g_popup_choice = 0;
        g_in_popup = true;
        [nm popUpMenuPositioningItem:nil atLocation:p inView:v];
        g_in_popup = false;
        *chosen = g_popup_choice == (uint64_t)-1 ? 0 : g_popup_choice;
    }
}
#endif

static void rt_menu_changed(void) {}

/* ---- accelerators ---- */
typedef struct { uint8_t fvirt; uint16_t key, cmd; } RtAccel;
typedef struct { bool used; int n; RtAccel *a; } RtAccelTable;
#define RT_ACCEL_BASE 0x0B000000ULL
static RtAccelTable g_accels[256];
static uint64_t rt_accel_new(const RtAccel *a, int n) {
    for (int i = 1; i < 256; i++) if (!g_accels[i].used) {
        g_accels[i].used = true; g_accels[i].n = n;
        g_accels[i].a = (RtAccel *)rt_gui_xalloc(sizeof(RtAccel) * (size_t)RT_MAX(n, 1));
        memcpy(g_accels[i].a, a, sizeof(RtAccel) * (size_t)n);
        return RT_ACCEL_BASE | (uint64_t)i;
    }
    g_last_error = 8;
    return 0;
}
static RtAccelTable *rt_accel(uint64_t h) {
    if ((h & ~0xFFULL) != RT_ACCEL_BASE) return NULL;
    int i = (int)(h & 0xFF);
    return g_accels[i].used ? &g_accels[i] : NULL;
}
/* ACCEL resource entries: fVirt (WORD), key, cmd, padding */
static uint64_t rt_accel_load(uint64_t hinst, uint64_t name, bool wide) {
    uint16_t *w = rt_arg_wstr(name, wide);
    uint8_t *d; uint32_t sz;
    bool ok = rt_gui_find_res(hinst, 9, w, w ? 0 : name, &d, &sz); /* RT_ACCELERATOR */
    free(w);
    if (!ok) return 0;
    int n = (int)(sz / 8);
    RtAccel *a = (RtAccel *)rt_gui_xalloc(sizeof(RtAccel) * (size_t)RT_MAX(n, 1));
    for (int i = 0; i < n; i++) {
        uint16_t f, k, c; memcpy(&f, d + 8 * i, 2); memcpy(&k, d + 8 * i + 2, 2); memcpy(&c, d + 8 * i + 4, 2);
        a[i].fvirt = (uint8_t)(f & 0x7F); a[i].key = k; a[i].cmd = c;
        if (f & 0x80) { n = i + 1; break; }
    }
    uint64_t h = rt_accel_new(a, n);
    free(a);
    return h;
}
/* TranslateAccelerator: WM_COMMAND (or WM_SYSCOMMAND) for a matching key. */
static bool rt_translate_accel(uint64_t hwnd, uint64_t hacc, const uint8_t *msg) {
    RtAccelTable *t = rt_accel(hacc);
    if (!t || !msg) return false;
    uint32_t m; uint64_t wp; memcpy(&m, msg + 8, 4); memcpy(&wp, msg + 16, 8);
    bool keydown = m == WM_KEYDOWN || m == WM_SYSKEYDOWN, chr = m == WM_CHAR || m == WM_SYSCHAR;
    if (!keydown && !chr) return false;
    bool shift = (rt_key_state(0x10) & 0x8000) != 0, ctrl = (rt_key_state(0x11) & 0x8000) != 0, alt = (rt_key_state(0x12) & 0x8000) != 0;
    for (int i = 0; i < t->n; i++) {
        RtAccel *a = &t->a[i];
        bool virt = (a->fvirt & 0x01) != 0;
        if (virt) {
            if (!keydown || a->key != (uint16_t)wp) continue;
            if (((a->fvirt & 0x04) != 0) != shift) continue;   /* FSHIFT */
            if (((a->fvirt & 0x08) != 0) != ctrl) continue;    /* FCONTROL */
            if (((a->fvirt & 0x10) != 0) != alt) continue;     /* FALT */
        } else {
            if (!chr || a->key != (uint16_t)wp) continue;
            if (((a->fvirt & 0x10) != 0) != alt) continue;
        }
        /* a disabled menu item with the same command swallows the key */
        RtWnd *w = rt_wnd(hwnd);
        RtWnd *top = w ? rt_wnd_top(w) : NULL;
        uint16_t cmd = a->cmd; /* the handler below may destroy the table or edit the menu */
        if (top && top->hmenu) {
            uint64_t th = top->hwnd;
            rt_msg_send(th, WM_INITMENU, top->hmenu, 0, true);
            top = rt_wnd(th);
        }
        RtMenuItem *it = top ? rt_menu_find(rt_menu(top->hmenu), cmd, false, NULL, NULL) : NULL;
        if (it && (it->state & (MF_GRAYED | MF_DISABLED))) return true;
        rt_msg_send(hwnd, WM_COMMAND, RT_MAKELONG(cmd, 1), 0, true);
        return true;
    }
    return false;
}

/* ---- lowerings ---- */
RT_GUI_API(rt_api_create_menu) { GRET(rt_menu_new(false)); }
RT_GUI_API(rt_api_create_popup_menu) { GRET(rt_menu_new(true)); }
RT_GUI_API(rt_api_destroy_menu) { RtMenu *m = rt_menu(GA(0)); if (!m) { g_last_error = 1401; GRET(0); return; } rt_menu_destroy(GA(0)); GRET(1); }
RT_GUI_API(rt_api_is_menu) { GRET(rt_menu(GA(0)) != NULL); }
static bool rt_append_menu(uint64_t hm, uint32_t flags, uint64_t id, uint64_t item, bool wide) {
    uint16_t *t = (flags & (MF_OWNERDRAW | MF_BITMAP | MF_SEPARATOR)) ? NULL : rt_arg_wstr(item, wide);
    bool ok = rt_menu_insert(rt_menu(hm), -1, flags, id, (flags & (MF_OWNERDRAW | MF_BITMAP)) ? (const uint16_t *)(uintptr_t)item : t);
    free(t);
    return ok;
}
RT_GUI_API(rt_api_append_menu_a) { GRET(rt_append_menu(GA(0), GU(1), GA(2), GA(3), false)); }
RT_GUI_API(rt_api_append_menu_w) { GRET(rt_append_menu(GA(0), GU(1), GA(2), GA(3), true)); }
static bool rt_insert_menu(uint64_t hm, uint32_t pos, uint32_t flags, uint64_t id, uint64_t item, bool wide) {
    RtMenu *m = rt_menu(hm);
    if (!m) { g_last_error = 1401; return false; }
    int at = -1;
    if (flags & MF_BYPOSITION) at = (pos == 0xFFFFFFFFu) ? -1 : (int)pos;
    else { RtMenu *owner = NULL; int idx; if (rt_menu_find(m, pos, false, &owner, &idx) && owner == m) at = idx; else if (owner) { m = owner; at = idx; } else at = -1; }
    uint16_t *t = (flags & (MF_OWNERDRAW | MF_BITMAP | MF_SEPARATOR)) ? NULL : rt_arg_wstr(item, wide);
    bool ok = rt_menu_insert(m, at, flags & ~MF_BYPOSITION, id, (flags & (MF_OWNERDRAW | MF_BITMAP)) ? (const uint16_t *)(uintptr_t)item : t);
    free(t);
    return ok;
}
RT_GUI_API(rt_api_insert_menu_a) { GRET(rt_insert_menu(GA(0), GU(1), GU(2), GA(3), GA(4), false)); }
RT_GUI_API(rt_api_insert_menu_w) { GRET(rt_insert_menu(GA(0), GU(1), GU(2), GA(3), GA(4), true)); }
static bool rt_modify_menu(uint64_t hm, uint32_t pos, uint32_t flags, uint64_t id, uint64_t item, bool wide) {
    RtMenu *owner = NULL; int idx = 0;
    RtMenuItem *it = rt_menu_find(rt_menu(hm), pos, (flags & MF_BYPOSITION) != 0, &owner, &idx);
    if (!it) { g_last_error = 1456; return false; } /* ERROR_MENU_ITEM_NOT_FOUND */
    if ((flags & MF_POPUP) && rt_menu_would_loop(owner, id)) return false;
    uint64_t old_sub = it->sub;
    free(it->text); it->text = NULL;
    it->line = false;
    it->type = flags & (MF_BITMAP | MF_OWNERDRAW | MF_SEPARATOR | MF_MENUBREAK | MF_MENUBARBREAK | MF_RIGHTJUSTIFY | MFT_RADIOCHECK | MF_POPUP);
    it->state = flags & (MF_GRAYED | MF_DISABLED | MF_CHECKED | MF_DEFAULT);
    it->sub = (flags & MF_POPUP) ? id : 0;
    it->id = id;
    if (flags & (MF_OWNERDRAW | MF_BITMAP)) it->data = item;
    else if (!(flags & MF_SEPARATOR)) it->text = rt_arg_wstr(item, wide);
    if (old_sub && old_sub != it->sub) rt_menu_destroy(old_sub); /* the replaced submenu goes, as on Windows */
    return true;
}
RT_GUI_API(rt_api_modify_menu_a) { GRET(rt_modify_menu(GA(0), GU(1), GU(2), GA(3), GA(4), false)); }
RT_GUI_API(rt_api_modify_menu_w) { GRET(rt_modify_menu(GA(0), GU(1), GU(2), GA(3), GA(4), true)); }
static bool rt_remove_menu(uint64_t hm, uint32_t pos, uint32_t flags, bool destroy) {
    RtMenu *owner = NULL; int idx = 0;
    RtMenuItem *it = rt_menu_find(rt_menu(hm), pos, (flags & MF_BYPOSITION) != 0, &owner, &idx);
    if (!it) { g_last_error = 1456; return false; }
    free(it->text);
    if (destroy && it->sub) rt_menu_destroy(it->sub);
    memmove(owner->items + idx, owner->items + idx + 1, sizeof(RtMenuItem) * (size_t)(owner->n - idx - 1));
    owner->n--;
    return true;
}
RT_GUI_API(rt_api_delete_menu) { GRET(rt_remove_menu(GA(0), GU(1), GU(2), true)); }
RT_GUI_API(rt_api_remove_menu) { GRET(rt_remove_menu(GA(0), GU(1), GU(2), false)); }
RT_GUI_API(rt_api_get_menu_item_count) { RtMenu *m = rt_menu(GA(0)); if (!m) { g_last_error = 1401; GRETI(-1); return; } GRET(m->n); }
RT_GUI_API(rt_api_get_menu_item_id) {
    RtMenu *m = rt_menu(GA(0));
    int p = GI(1);
    if (!m || p < 0 || p >= m->n) { GRETI(-1); return; }
    GRETI(m->items[p].sub ? -1 : (int32_t)m->items[p].id);
}
RT_GUI_API(rt_api_get_sub_menu) { RtMenu *m = rt_menu(GA(0)); int p = GI(1); GRET((m && p >= 0 && p < m->n) ? m->items[p].sub : 0); }
static int rt_menu_string(uint64_t hm, uint32_t item, void *buf, int cap, uint32_t flags, bool wide) {
    RtMenuItem *it = rt_menu_find(rt_menu(hm), item, (flags & MF_BYPOSITION) != 0, NULL, NULL);
    if (!it) return 0;
    const uint16_t *t = it->text ? it->text : (const uint16_t *)u"";
    if (!buf) { if (wide) return (int)rt_wcslen16(t); char *a = rt_gui_w2a(t, -1); int n = (int)strlen(a); free(a); return n; }
    return wide ? rt_gui_copy_w((uint16_t *)buf, cap, t) : rt_gui_copy_a((char *)buf, cap, t);
}
RT_GUI_API(rt_api_get_menu_string_a) { GRET(rt_menu_string(GA(0), GU(1), GP(2), GI(3), GU(4), false)); }
RT_GUI_API(rt_api_get_menu_string_w) { GRET(rt_menu_string(GA(0), GU(1), GP(2), GI(3), GU(4), true)); }
RT_GUI_API(rt_api_get_menu_state) {
    RtMenuItem *it = rt_menu_find(rt_menu(GA(0)), GU(1), (GU(2) & MF_BYPOSITION) != 0, NULL, NULL);
    if (!it) { GRETI(-1); return; }
    uint32_t r = it->state | it->type;
    if (it->sub) { RtMenu *s = rt_menu(it->sub); r = (r & 0xFFu) | ((uint32_t)(s ? s->n : 0) << 8) | MF_POPUP; }
    GRET(r);
}
RT_GUI_API(rt_api_check_menu_item) {
    RtMenuItem *it = rt_menu_find(rt_menu(GA(0)), GU(1), (GU(2) & MF_BYPOSITION) != 0, NULL, NULL);
    if (!it) { GRETI(-1); return; }
    uint32_t old = it->state & MF_CHECKED;
    if (GU(2) & MF_CHECKED) it->state |= MF_CHECKED; else it->state &= ~MF_CHECKED;
    GRET(old);
}
RT_GUI_API(rt_api_check_menu_radio_item) {
    RtMenu *m = rt_menu(GA(0));
    uint32_t first = GU(1), last = GU(2), check = GU(3), flags = GU(4);
    if (!m) { GRET(0); return; }
    bool found = false;
    for (int i = 0; i < m->n; i++) {
        RtMenuItem *it = &m->items[i];
        uint64_t key = (flags & MF_BYPOSITION) ? (uint64_t)i : it->id;
        if (key < first || key > last) continue;
        if (key == check) { it->state |= MF_CHECKED; it->type |= MFT_RADIOCHECK; found = true; }
        else it->state &= ~MF_CHECKED;
    }
    GRET(found);
}
RT_GUI_API(rt_api_enable_menu_item) {
    RtMenuItem *it = rt_menu_find(rt_menu(GA(0)), GU(1), (GU(2) & MF_BYPOSITION) != 0, NULL, NULL);
    if (!it) { GRETI(-1); return; }
    uint32_t old = it->state & (MF_GRAYED | MF_DISABLED);
    it->state = (it->state & ~(MF_GRAYED | MF_DISABLED)) | (GU(2) & (MF_GRAYED | MF_DISABLED));
    GRET(old);
}
RT_GUI_API(rt_api_hilite_menu_item) { GRET(1); }
RT_GUI_API(rt_api_set_menu_default_item) {
    RtMenu *m = rt_menu(GA(0));
    if (!m) { GRET(0); return; }
    for (int i = 0; i < m->n; i++) m->items[i].state &= ~MF_DEFAULT;
    if (GU(1) != 0xFFFFFFFFu) {
        RtMenuItem *it = rt_menu_find(m, GU(1), GU(2) != 0, NULL, NULL);
        if (!it) { GRET(0); return; }
        it->state |= MF_DEFAULT;
    }
    GRET(1);
}
RT_GUI_API(rt_api_get_menu_default_item) {
    RtMenu *m = rt_menu(GA(0));
    for (int i = 0; m && i < m->n; i++) if (m->items[i].state & MF_DEFAULT) { GRET(GU(1) ? (uint32_t)i : (uint32_t)m->items[i].id); return; }
    GRETI(-1);
}
RT_GUI_API(rt_api_set_menu_item_bitmaps) { GRET(rt_menu(GA(0)) != NULL); }
RT_GUI_API(rt_api_get_menu_check_mark_dimensions) { GRET(RT_MAKELONG(13, 13)); }
RT_GUI_API(rt_api_get_menu_item_rect) { g_last_error = 1456; GRET(0); } /* items have no rectangles in this window */
RT_GUI_API(rt_api_menu_item_from_point) { GRETI(-1); }
RT_GUI_API(rt_api_end_menu) { GRET(1); }
RT_GUI_API(rt_api_get_menu_context_help_id) { RtMenu *m = rt_menu(GA(0)); GRET(m ? (uint32_t)m->ctx_help : 0); }
RT_GUI_API(rt_api_set_menu_context_help_id) { RtMenu *m = rt_menu(GA(0)); if (m) m->ctx_help = GU(1); GRET(m != NULL); }
/* MENUINFO: cbSize, fMask, dwStyle, cyMax, hbrBack (8 at 16), dwContextHelpID (24), dwMenuData (32) */
RT_GUI_API(rt_api_get_menu_info) {
    RtMenu *m = rt_menu(GA(0)); uint8_t *p = GP(1);
    if (!m || !p) { GRET(0); return; }
    uint32_t mask; memcpy(&mask, p + 4, 4);
    if (mask & 0x10u) memcpy(p + 8, &m->style, 4);
    if (mask & 0x1u) memcpy(p + 12, &m->max_h, 4);
    if (mask & 0x2u) memcpy(p + 16, &m->back_brush, 8);
    if (mask & 0x4u) { uint32_t h = (uint32_t)m->ctx_help; memcpy(p + 24, &h, 4); }
    if (mask & 0x8u) memcpy(p + 32, &m->menu_data, 8);
    GRET(1);
}
RT_GUI_API(rt_api_set_menu_info) {
    RtMenu *m = rt_menu(GA(0)); const uint8_t *p = GP(1);
    if (!m || !p) { GRET(0); return; }
    uint32_t mask; memcpy(&mask, p + 4, 4);
    if (mask & 0x10u) memcpy(&m->style, p + 8, 4);
    if (mask & 0x1u) memcpy(&m->max_h, p + 12, 4);
    if (mask & 0x2u) memcpy(&m->back_brush, p + 16, 8);
    if (mask & 0x4u) { uint32_t h; memcpy(&h, p + 24, 4); m->ctx_help = h; }
    if (mask & 0x8u) memcpy(&m->menu_data, p + 32, 8);
    GRET(1);
}
/* MENUITEMINFO (80 bytes): cbSize 0, fMask 4, fType 8, fState 12, wID 16, hSubMenu 24,
   hbmpChecked 32, hbmpUnchecked 40, dwItemData 48, dwTypeData 56, cch 64, hbmpItem 72 */
#define MIIM_STATE 0x01u
#define MIIM_ID 0x02u
#define MIIM_SUBMENU 0x04u
#define MIIM_CHECKMARKS 0x08u
#define MIIM_TYPE 0x10u
#define MIIM_DATA 0x20u
#define MIIM_STRING 0x40u
#define MIIM_BITMAP 0x80u
#define MIIM_FTYPE 0x100u
static bool rt_menu_item_info(uint64_t hm, uint32_t item, bool by_pos, uint8_t *p, bool set, bool insert, bool wide) {
    RtMenu *m = rt_menu(hm);
    if (!m || !p) { g_last_error = m ? 87 : 1401; return false; }
    uint32_t cb, mask; memcpy(&cb, p, 4); memcpy(&mask, p + 4, 4);
    /* the current structure, or the older one that ends before hbmpItem */
    if (cb != 80 && cb != 72) { g_last_error = 87; return false; }
    if (cb < 80) mask &= ~MIIM_BITMAP;
    uint32_t type = 0, state = 0; uint64_t id = 0, sub = 0, data = 0, text = 0, bmp = 0;
    if (set || insert) {
        memcpy(&type, p + 8, 4); memcpy(&state, p + 12, 4); memcpy(&id, p + 16, 4); id &= 0xFFFFFFFFu;
        memcpy(&sub, p + 24, 8); memcpy(&data, p + 48, 8); memcpy(&text, p + 56, 8);
        if (mask & MIIM_BITMAP) memcpy(&bmp, p + 72, 8);
    }
    RtMenuItem *it;
    RtMenu *owner = m;
    if (insert) {
        int at = -1;
        if (by_pos) at = item == 0xFFFFFFFFu ? -1 : (int)item;
        else { int idx; if (rt_menu_find(m, item, false, &owner, &idx)) at = idx; else owner = m; }
        if ((mask & MIIM_SUBMENU) && rt_menu_would_loop(owner, sub)) return false;
        if (at < 0 || at > owner->n) at = owner->n; /* past the end appends */
        if (!rt_menu_insert(owner, at, 0, 0, NULL)) return false;
        it = &owner->items[at];
        set = true;
    } else {
        it = rt_menu_find(m, item, by_pos, &owner, NULL);
        if (!it) { g_last_error = 1456; return false; }
        if (set && (mask & MIIM_SUBMENU) && rt_menu_would_loop(owner, sub)) return false;
    }
    if (set) {
        if (mask & (MIIM_FTYPE | MIIM_TYPE)) {
            it->type = (it->type & MF_POPUP) | (type & ~MF_POPUP);
            /* MFT_SEPARATOR makes the item a line until a string or bitmap type, or a new caption */
            if (type & MF_SEPARATOR) it->line = true;
            else if (!(type & MF_OWNERDRAW)) it->line = false;
        }
        if (mask & MIIM_STATE) it->state = state;
        if (mask & MIIM_ID) it->id = id;
        if (mask & MIIM_SUBMENU) { it->sub = sub; if (sub) { it->type |= MF_POPUP; RtMenu *s = rt_menu(sub); if (s) s->popup = true; } else it->type &= ~MF_POPUP; }
        if (mask & MIIM_DATA) it->data = data;
        if (mask & MIIM_BITMAP) it->bmp = bmp;
        if ((mask & MIIM_STRING) || ((mask & MIIM_TYPE) && !(type & (MF_BITMAP | MF_OWNERDRAW | MF_SEPARATOR)))) {
            free(it->text);
            it->text = text ? rt_arg_wstr(text, wide) : NULL;
            if (!(type & MF_SEPARATOR) || !(mask & (MIIM_FTYPE | MIIM_TYPE))) it->line = false; /* a new caption */
        }
        return true;
    }
    if (mask & (MIIM_FTYPE | MIIM_TYPE)) { uint32_t t = it->type & ~MF_POPUP; memcpy(p + 8, &t, 4); }
    if (mask & MIIM_STATE) memcpy(p + 12, &it->state, 4);
    if (mask & MIIM_ID) { uint32_t id = (uint32_t)it->id; memcpy(p + 16, &id, 4); }
    if (mask & MIIM_SUBMENU) memcpy(p + 24, &it->sub, 8);
    if (mask & MIIM_DATA) memcpy(p + 48, &it->data, 8);
    if (mask & MIIM_BITMAP) memcpy(p + 72, &it->bmp, 8);
    if (mask & (MIIM_STRING | MIIM_TYPE)) {
        uint64_t buf; uint32_t cch;
        memcpy(&buf, p + 56, 8); memcpy(&cch, p + 64, 4);
        const uint16_t *t = it->text ? it->text : (const uint16_t *)u"";
        uint32_t n;
        if (buf && cch) n = wide ? (uint32_t)rt_gui_copy_w((uint16_t *)(uintptr_t)buf, (int)cch, t) : (uint32_t)rt_gui_copy_a((char *)(uintptr_t)buf, (int)cch, t);
        else { if (wide) n = (uint32_t)rt_wcslen16(t); else { char *a = rt_gui_w2a(t, -1); n = (uint32_t)strlen(a); free(a); } }
        memcpy(p + 64, &n, 4);
    }
    return true;
}
RT_GUI_API(rt_api_get_menu_item_info_a) { GRET(rt_menu_item_info(GA(0), GU(1), GI(2) != 0, GP(3), false, false, false)); }
RT_GUI_API(rt_api_get_menu_item_info_w) { GRET(rt_menu_item_info(GA(0), GU(1), GI(2) != 0, GP(3), false, false, true)); }
RT_GUI_API(rt_api_set_menu_item_info_a) { GRET(rt_menu_item_info(GA(0), GU(1), GI(2) != 0, GP(3), true, false, false)); }
RT_GUI_API(rt_api_set_menu_item_info_w) { GRET(rt_menu_item_info(GA(0), GU(1), GI(2) != 0, GP(3), true, false, true)); }
RT_GUI_API(rt_api_insert_menu_item_a) { GRET(rt_menu_item_info(GA(0), GU(1), GI(2) != 0, GP(3), true, true, false)); }
RT_GUI_API(rt_api_insert_menu_item_w) { GRET(rt_menu_item_info(GA(0), GU(1), GI(2) != 0, GP(3), true, true, true)); }

RT_GUI_API(rt_api_set_menu) {
    RtWnd *w = rt_wnd(GA(0));
    if (!w || rt_wnd_is_child(w)) { g_last_error = 1400; GRET(0); return; }
    if (GA(1) && !rt_menu(GA(1))) { g_last_error = 1401; GRET(0); return; }
    w->hmenu = GA(1);
    rt_platform_set_menu(w);
    GRET(1);
}
RT_GUI_API(rt_api_get_menu) { RtWnd *w = rt_wnd(GA(0)); GRET(w && !rt_wnd_is_child(w) ? w->hmenu : 0); }
RT_GUI_API(rt_api_draw_menu_bar) {
    RtWnd *w = rt_wnd(GA(0));
    if (!w) { g_last_error = 1400; GRET(0); return; }
    rt_platform_menus_changed(GA(0));
    GRET(1);
}
RT_GUI_API(rt_api_get_system_menu) {
    RtWnd *w = rt_wnd(GA(0));
    if (!w) { g_last_error = 1400; GRET(0); return; }
    uint64_t h = rt_get_system_menu(GA(0), GI(1) != 0);
    rt_platform_menus_changed(GA(0));
    GRET(h);
}
RT_GUI_API(rt_api_track_popup_menu) {
    /* TrackPopupMenu(hmenu, flags, x, y, reserved, hwnd, rect) */
    RtMenu *m = rt_menu(GA(0));
    if (!m || !rt_wnd(GA(5))) { g_last_error = m ? 1400 : 1401; GRET(0); return; }
    uint64_t chosen = 0;
    rt_platform_popup_menu(GA(0), GA(5), GI(2), GI(3), GU(1), &chosen);
    if (GU(1) & 0x100u) { GRET(chosen); return; } /* TPM_RETURNCMD */
    if (chosen && !(GU(1) & 0x80u)) { /* TPM_NONOTIFY */
        if (m->sysmenu) rt_msg_post(GA(5), WM_SYSCOMMAND, chosen, 0);
        else rt_msg_post(GA(5), WM_COMMAND, RT_MAKELONG(chosen, 0), 0);
    }
    GRET(chosen ? 1 : 0);
}
RT_GUI_API(rt_api_track_popup_menu_ex) {
    RtMenu *m = rt_menu(GA(0));
    if (!m || !rt_wnd(GA(4))) { g_last_error = m ? 1400 : 1401; GRET(0); return; }
    uint64_t chosen = 0;
    rt_platform_popup_menu(GA(0), GA(4), GI(2), GI(3), GU(1), &chosen);
    if (GU(1) & 0x100u) { GRET(chosen); return; }
    if (chosen && !(GU(1) & 0x80u)) { /* TPM_NONOTIFY */
        if (m->sysmenu) rt_msg_post(GA(4), WM_SYSCOMMAND, chosen, 0);
        else rt_msg_post(GA(4), WM_COMMAND, RT_MAKELONG(chosen, 0), 0);
    }
    GRET(chosen ? 1 : 0);
}
RT_GUI_API(rt_api_load_menu_a) { uint64_t h = rt_menu_load(GA(0), GA(1), false); if (!h) g_last_error = 1814; GRET(h); }
RT_GUI_API(rt_api_load_menu_w) { uint64_t h = rt_menu_load(GA(0), GA(1), true); if (!h) g_last_error = 1814; GRET(h); }
RT_GUI_API(rt_api_load_menu_indirect_a) { GRET(rt_menu_from_template(GP(0), 0x10000)); }
RT_GUI_API(rt_api_load_menu_indirect_w) { GRET(rt_menu_from_template(GP(0), 0x10000)); }

RT_GUI_API(rt_api_load_accelerators_a) { uint64_t h = rt_accel_load(GA(0), GA(1), false); if (!h) g_last_error = 1814; GRET(h); }
RT_GUI_API(rt_api_load_accelerators_w) { uint64_t h = rt_accel_load(GA(0), GA(1), true); if (!h) g_last_error = 1814; GRET(h); }
RT_GUI_API(rt_api_create_accelerator_table) {
    /* ACCEL in memory: fVirt (BYTE), key (WORD at 2), cmd (WORD at 4) */
    const uint8_t *a = GP(0);
    int n = GI(1);
    if (!a || n <= 0) { g_last_error = 87; GRET(0); return; }
    RtAccel *t = (RtAccel *)rt_gui_xalloc(sizeof(RtAccel) * (size_t)n);
    for (int i = 0; i < n; i++) { t[i].fvirt = a[6 * i]; memcpy(&t[i].key, a + 6 * i + 2, 2); memcpy(&t[i].cmd, a + 6 * i + 4, 2); }
    uint64_t h = rt_accel_new(t, n);
    free(t);
    GRET(h);
}
RT_GUI_API(rt_api_destroy_accelerator_table) {
    RtAccelTable *t = rt_accel(GA(0));
    if (!t) { GRET(0); return; }
    free(t->a); t->used = false;
    GRET(1);
}
RT_GUI_API(rt_api_copy_accelerator_table) {
    RtAccelTable *t = rt_accel(GA(0));
    if (!t) { GRET(0); return; }
    uint8_t *out = GP(1);
    int n = GI(2);
    if (!out) { GRET(t->n); return; }
    int k = RT_MIN(n, t->n);
    for (int i = 0; i < k; i++) { memset(out + 6 * i, 0, 6); out[6 * i] = t->a[i].fvirt; memcpy(out + 6 * i + 2, &t->a[i].key, 2); memcpy(out + 6 * i + 4, &t->a[i].cmd, 2); }
    GRET(k);
}
RT_GUI_API(rt_api_translate_accelerator) { GRET(rt_translate_accel(GA(0), GA(1), GP(2))); }
