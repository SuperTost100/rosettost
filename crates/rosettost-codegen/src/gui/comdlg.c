/* ============================ Common dialogs (comdlg32) ============================
   GetOpenFileName and GetSaveFileName run NSOpenPanel and NSSavePanel, ChooseColor runs
   NSColorPanel and ChooseFont NSFontPanel, all modal on the main thread (a worker thread's call
   waits for it). Paths come back in Windows form (C:\ is the Mac's root, see rt_map_win_path).
   There is no printing, so the print dialogs fail as on a Windows machine with no printer.

   With ROSETTOST_HEADLESS_GUI=1 nothing can be shown and every dialog returns FALSE with
   CommDlgExtendedError 0, as if the user cancelled. Tests answer them through environment
   variables instead, which take effect with or without a screen:
     ROSETTOST_TEST_OPEN_FILE      host paths of the chosen files, separated by '|'
     ROSETTOST_TEST_SAVE_FILE      host path typed into the save dialog
     ROSETTOST_TEST_CHOOSE_COLOR   RRGGBB
     ROSETTOST_TEST_CHOOSE_FONT    family,points[,bold][,italic]
     ROSETTOST_TEST_PICK_FOLDER    host path of the folder SHBrowseForFolder returns (shell.c) */

static _Thread_local uint32_t g_cdlg_error = 0;
/* Variables a main-thread block writes. */
#ifdef __APPLE__
#define RT_BLK __block
#else
#define RT_BLK
#endif
#define RT_CDERR_STRUCTSIZE 0x0001u
#define RT_CDERR_INITIALIZATION 0x0002u
#define RT_PDERR_NODEFAULTPRN 0x1008u
#define RT_FNERR_INVALIDFILENAME 0x3002u
#define RT_FNERR_BUFFERTOOSMALL 0x3003u

#define RT_OFN_OVERWRITEPROMPT 0x00000002u
#define RT_OFN_ALLOWMULTISELECT 0x00000200u
#define RT_OFN_FILEMUSTEXIST 0x00001000u
#define RT_OFN_EXPLORER 0x00080000u
#define RT_OFN_FORCESHOWHIDDEN 0x10000000u

static const char *rt_cdlg_test_answer(const char *var) {
    const char *v = getenv(var);
    return (v && *v) ? v : NULL;
}

#ifdef __APPLE__
static void rt_gui_run_on_main(void (^blk)(void)) {
    if ([NSThread isMainThread]) blk(); else dispatch_sync(dispatch_get_main_queue(), blk);
}
#endif

/* Windows wildcard match, ASCII case-insensitive: '*' any run, '?' one character. "*.*" and "*"
   match every name, with or without a dot. */
static bool rt_wild_match(const char *p, const char *s) {
    if (strcmp(p, "*.*") == 0 || strcmp(p, "*") == 0) return true;
    const char *star = NULL, *ss = NULL;
    while (*s) {
        if (*p == '?' || tolower((unsigned char)*p) == tolower((unsigned char)*s)) { p++; s++; continue; }
        if (*p == '*') { star = p++; ss = s; continue; }
        if (star) { p = star + 1; s = ++ss; continue; }
        return false;
    }
    while (*p == '*') p++;
    return *p == 0;
}

/* lpstrFilter: "description\0pattern;pattern\0...\0\0". */
typedef struct { char *desc; char *pats[32]; int npats; } RtFileFilter;
static int rt_parse_filters(const uint16_t *f, RtFileFilter *out, int max) {
    int n = 0;
    while (f && *f && n < max) {
        const uint16_t *desc = f;
        f += rt_wcslen16(f) + 1;
        if (!*f) break;
        RtFileFilter *x = &out[n++];
        memset(x, 0, sizeof(*x));
        x->desc = rt_gui_w2a(desc, -1);
        char *pats = rt_gui_w2a(f, -1);
        for (char *tok = strtok(pats, ";"); tok && x->npats < 32; tok = strtok(NULL, ";")) {
            while (*tok == ' ') tok++;
            size_t l = strlen(tok);
            while (l && tok[l - 1] == ' ') tok[--l] = 0;
            if (l) x->pats[x->npats++] = strdup(tok);
        }
        free(pats);
        f += rt_wcslen16(f) + 1;
    }
    return n;
}
static void rt_free_filters(RtFileFilter *f, int n) {
    for (int i = 0; i < n; i++) { free(f[i].desc); for (int k = 0; k < f[i].npats; k++) free(f[i].pats[k]); }
}
static bool rt_filter_matches(const RtFileFilter *f, const char *name) {
    for (int k = 0; k < f->npats; k++) if (rt_wild_match(f->pats[k], name)) return true;
    return f->npats == 0;
}

/* The OPENFILENAME fields the dialogs use, as UTF-16 copies. */
typedef struct {
    bool save, wide;
    uint8_t *ofn;
    uint32_t flags;
    RtFileFilter filters[32];
    int nfilters, filter_index;      /* 0-based */
    char *initial_dir;               /* host path */
    uint16_t *initial_file;
    uint16_t *title, *def_ext;
    char **chosen;                   /* host paths */
    int nchosen;
} RtFileDlg;

static uint16_t *rt_ofn_str(const uint8_t *ofn, int off, bool wide) {
    uint64_t p; memcpy(&p, ofn + off, 8);
    return p ? rt_arg_wstr(p, wide) : NULL;
}

static char *rt_default_ext(const RtFileDlg *d);

#ifdef __APPLE__
@interface RtFileDlgDelegate : NSObject <NSOpenSavePanelDelegate>
@property (nonatomic, assign) RtFileDlg *dlg;
@property (nonatomic, weak) NSSavePanel *panel;
@end
@implementation RtFileDlgDelegate
- (BOOL)panel:(id)sender shouldEnableURL:(NSURL *)url {
    (void)sender;
    NSNumber *dir = nil;
    [url getResourceValue:&dir forKey:NSURLIsDirectoryKey error:nil];
    RtFileDlg *d = self.dlg;
    if ([dir boolValue] || !d || d->filter_index < 0 || d->filter_index >= d->nfilters) return YES;
    const char *name = [[url lastPathComponent] UTF8String];
    return name ? rt_filter_matches(&d->filters[d->filter_index], name) : YES;
}
- (void)filterChanged:(NSPopUpButton *)b {
    self.dlg->filter_index = (int)[b indexOfSelectedItem];
    if ([self.panel isKindOfClass:[NSOpenPanel class]]) [(NSOpenPanel *)self.panel validateVisibleColumns];
}
@end

static void rt_file_dlg_panel(RtFileDlg *d) {
    rt_gui_run_on_main(^{
        rt_nsapp_ensure();
        @autoreleasepool {
            bool multi = !d->save && (d->flags & RT_OFN_ALLOWMULTISELECT);
            NSSavePanel *p;
            if (d->save) {
                p = [NSSavePanel savePanel];
                [p setCanCreateDirectories:YES];
            } else {
                NSOpenPanel *op = [NSOpenPanel openPanel];
                [op setCanChooseFiles:YES];
                [op setCanChooseDirectories:NO];
                [op setAllowsMultipleSelection:multi];
                p = op;
            }
            [p setShowsHiddenFiles:(d->flags & RT_OFN_FORCESHOWHIDDEN) != 0];
            if (d->title) {
                NSString *t = [NSString stringWithCharacters:(const unichar *)d->title length:rt_wcslen16(d->title)];
                [p setTitle:t];
                [p setMessage:t];
            }
            if (d->initial_dir) [p setDirectoryURL:[NSURL fileURLWithPath:[NSString stringWithUTF8String:d->initial_dir] isDirectory:YES]];
            if (d->initial_file && d->initial_file[0]) {
                char *f8 = rt_gui_w2a(d->initial_file, -1), host[2048];
                const char *base = f8;
                for (const char *q = f8; *q; q++) if (*q == '\\' || *q == '/') base = q + 1;
                if (base != f8 && rt_map_win_path(f8, host, sizeof(host))) {
                    char *slash = strrchr(host, '/');
                    if (slash && slash != host) { *slash = 0; [p setDirectoryURL:[NSURL fileURLWithPath:[NSString stringWithUTF8String:host] isDirectory:YES]]; }
                }
                if (d->save && *base) [p setNameFieldStringValue:[NSString stringWithUTF8String:base]];
                free(f8);
            }
            RtFileDlgDelegate *del = [[RtFileDlgDelegate alloc] init];
            del.dlg = d;
            del.panel = p;
            [p setDelegate:del];
            if (d->nfilters > 1) {
                NSView *acc = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 360, 40)];
                NSTextField *label = [NSTextField labelWithString:@"File type:"];
                [label setFrame:NSMakeRect(8, 11, 80, 18)];
                [label setAlignment:NSTextAlignmentRight];
                NSPopUpButton *pop = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(94, 6, 258, 28) pullsDown:NO];
                for (int i = 0; i < d->nfilters; i++) [pop addItemWithTitle:[NSString stringWithUTF8String:d->filters[i].desc] ?: @""];
                [pop selectItemAtIndex:d->filter_index];
                [pop setTarget:del];
                [pop setAction:@selector(filterChanged:)];
                [acc addSubview:label];
                [acc addSubview:pop];
                [p setAccessoryView:acc];
                if (!d->save) [(NSOpenPanel *)p setAccessoryViewDisclosed:YES];
            }
            if ([p runModal] == NSModalResponseOK) {
                NSArray<NSURL *> *urls = d->save ? ([p URL] ? @[ [p URL] ] : @[]) : [(NSOpenPanel *)p URLs];
                d->chosen = (char **)rt_gui_xalloc(sizeof(char *) * ([urls count] + 1));
                for (NSURL *u in urls) {
                    const char *fs = [u fileSystemRepresentation];
                    if (fs) d->chosen[d->nchosen++] = strdup(fs);
                }
            }
            /* The panel confirmed overwriting the name the user typed, but the default extension
               is added after it returns: ask again when that longer name is an existing file. */
            if (d->save && d->nchosen == 1 && (d->flags & RT_OFN_OVERWRITEPROMPT)) {
                const char *base = strrchr(d->chosen[0], '/');
                base = base ? base + 1 : d->chosen[0];
                char *ext = strchr(base, '.') ? NULL : rt_default_ext(d);
                NSString *full = ext ? [NSString stringWithFormat:@"%s.%s", d->chosen[0], ext] : nil;
                free(ext);
                if (full && [[NSFileManager defaultManager] fileExistsAtPath:full]) {
                    NSAlert *a = [[NSAlert alloc] init];
                    [a setMessageText:[NSString stringWithFormat:@"\u201C%@\u201D already exists. Do you want to replace it?", [full lastPathComponent]]];
                    [a addButtonWithTitle:@"Replace"];
                    [a addButtonWithTitle:@"Cancel"];
                    if ([a runModal] != NSAlertFirstButtonReturn) { free(d->chosen[0]); d->chosen[0] = NULL; d->nchosen = 0; }
                }
            }
            [p setDelegate:nil];
        }
    });
}
#endif

/* The answer: the test variable, the panel, or nothing (cancelled). */
static void rt_file_dlg_ask(RtFileDlg *d) {
    const char *ans = rt_cdlg_test_answer(d->save ? "ROSETTOST_TEST_SAVE_FILE" : "ROSETTOST_TEST_OPEN_FILE");
    if (ans) {
        char *copy = strdup(ans);
        int cap = 1;
        for (const char *q = copy; *q; q++) cap += *q == '|';
        d->chosen = (char **)rt_gui_xalloc(sizeof(char *) * (size_t)cap);
        for (char *tok = strtok(copy, "|"); tok; tok = strtok(NULL, "|")) {
            if (d->nchosen && (d->save || !(d->flags & RT_OFN_ALLOWMULTISELECT))) break;
            struct stat st;
            /* the panel only offers existing files when OFN_FILEMUSTEXIST is set */
            if (!d->save && (d->flags & RT_OFN_FILEMUSTEXIST) && stat(tok, &st) != 0) { d->nchosen = 0; break; }
            d->chosen[d->nchosen++] = strdup(tok);
        }
        free(copy);
        return;
    }
    if (rt_gui_headless()) return;
#ifdef __APPLE__
    rt_file_dlg_panel(d);
#endif
}

/* Offsets of the name and the extension in a Windows path (in code units of the result: UTF-16
   for the W calls, bytes of UTF-8 for the A calls; both only search for ASCII). */
static void rt_path_offsets_w(const uint16_t *p, size_t n, uint16_t *name_off, uint16_t *ext_off) {
    size_t name = 0;
    for (size_t i = 0; i < n; i++) if (p[i] == '\\') name = i + 1;
    size_t dot = 0;
    for (size_t i = name; i < n; i++) if (p[i] == '.') dot = i + 1;
    *name_off = (uint16_t)name;
    *ext_off = (uint16_t)(dot == 0 ? n : dot == n ? 0 : dot);
}
static void rt_path_offsets_a(const char *p, size_t n, uint16_t *name_off, uint16_t *ext_off) {
    size_t name = 0;
    for (size_t i = 0; i < n; i++) if (p[i] == '\\') name = i + 1;
    size_t dot = 0;
    for (size_t i = name; i < n; i++) if (p[i] == '.') dot = i + 1;
    *name_off = (uint16_t)name;
    *ext_off = (uint16_t)(dot == 0 ? n : dot == n ? 0 : dot);
}

/* The extension to add to a typed name without one: the chosen filter's, when it names one
   ("*.txt"), else lpstrDefExt. NULL when lpstrDefExt is NULL. */
static char *rt_default_ext(const RtFileDlg *d) {
    if (!d->def_ext) return NULL;
    if (d->filter_index >= 0 && d->filter_index < d->nfilters && d->filters[d->filter_index].npats > 0) {
        const char *pat = d->filters[d->filter_index].pats[0];
        if (pat[0] == '*' && pat[1] == '.' && pat[2] && !strpbrk(pat + 2, "*?")) return strdup(pat + 2);
    }
    char *e = rt_gui_w2a(d->def_ext, -1);
    char *s = e;
    while (*s == '.') s++;
    char *r = *s ? strdup(s) : NULL;
    free(e);
    return r;
}

static bool rt_file_dlg(uint8_t *ofn, bool wide, bool save) {
    g_cdlg_error = 0;
    if (!ofn) { g_cdlg_error = RT_CDERR_INITIALIZATION; return false; }
    uint32_t size; memcpy(&size, ofn, 4);
    if (size != 152 && size != 136) { g_cdlg_error = RT_CDERR_STRUCTSIZE; return false; }
    uint64_t file_p; uint32_t max_file;
    memcpy(&file_p, ofn + 48, 8); memcpy(&max_file, ofn + 56, 4);
    if (!file_p || max_file == 0) { g_cdlg_error = RT_CDERR_INITIALIZATION; return false; }
    RtFileDlg d;
    memset(&d, 0, sizeof(d));
    d.save = save; d.wide = wide; d.ofn = ofn;
    memcpy(&d.flags, ofn + 96, 4);
    uint16_t *filter = NULL;
    {
        uint64_t fp; memcpy(&fp, ofn + 24, 8);
        if (fp) {
            /* a double-NUL list: copy it whole */
            if (wide) {
                const uint16_t *s = (const uint16_t *)(uintptr_t)fp;
                size_t n = 0;
                while (s[n] || s[n + 1]) n++;
                filter = rt_gui_wdup(s, (int)n + 1);
                filter = (uint16_t *)realloc(filter, (n + 3) * 2);
                filter[n + 1] = 0; filter[n + 2] = 0;
            } else {
                const char *s = (const char *)(uintptr_t)fp;
                size_t n = 0;
                while (s[n] || s[n + 1]) n++;
                filter = (uint16_t *)rt_gui_xalloc((n + 3) * 2);
                size_t k = 0;
                for (const char *q = s; *q; q += strlen(q) + 1) {
                    uint16_t *w = rt_gui_a2w(q, -1);
                    size_t l = rt_wcslen16(w);
                    filter = (uint16_t *)realloc(filter, (k + l + 3) * 2);
                    memcpy(filter + k, w, l * 2);
                    k += l;
                    filter[k++] = 0;
                    free(w);
                }
                filter[k] = 0; filter[k + 1] = 0;
            }
        }
    }
    d.nfilters = rt_parse_filters(filter, d.filters, 32);
    free(filter);
    uint32_t fidx; memcpy(&fidx, ofn + 44, 4);
    d.filter_index = (fidx >= 1 && (int)fidx <= d.nfilters) ? (int)fidx - 1 : 0;
    uint16_t *idir = rt_ofn_str(ofn, 80, wide);
    if (idir && idir[0]) {
        char *i8 = rt_gui_w2a(idir, -1), host[2048];
        if (rt_map_win_path(i8, host, sizeof(host))) d.initial_dir = strdup(host);
        free(i8);
    }
    free(idir);
    d.initial_file = rt_ofn_str(ofn, 48, wide);
    d.title = rt_ofn_str(ofn, 88, wide);
    d.def_ext = rt_ofn_str(ofn, 104, wide);

    rt_file_dlg_ask(&d);

    bool ok = false;
    if (d.nchosen > 0) {
        /* Windows forms of the chosen paths */
        char **win = (char **)rt_gui_xalloc(sizeof(char *) * (size_t)d.nchosen);
        bool bad = false;
        for (int i = 0; i < d.nchosen; i++) {
            char buf[2048];
            char host[2048];
            snprintf(host, sizeof(host), "%s", d.chosen[i]);
            if (save) {
                const char *base = strrchr(host, '/');
                base = base ? base + 1 : host;
                char *ext = strchr(base, '.') ? NULL : rt_default_ext(&d);
                if (ext) { strncat(host, ".", sizeof(host) - strlen(host) - 1); strncat(host, ext, sizeof(host) - strlen(host) - 1); free(ext); }
            }
            if (!rt_host_to_win_path(host, buf, sizeof(buf))) { bad = true; win[i] = NULL; continue; }
            win[i] = strdup(buf);
        }
        if (bad) {
            g_cdlg_error = RT_FNERR_INVALIDFILENAME;
        } else {
            /* One file: its full path. Several (OFN_ALLOWMULTISELECT): the folder, then each name,
               NUL-separated with OFN_EXPLORER and space-separated without. */
            char *list;
            size_t list_len;           /* bytes of UTF-8, including the final NUL(s) */
            if (d.nchosen == 1) {
                list = strdup(win[0]);
                list_len = strlen(list) + 1;
            } else {
                char *dir = strdup(win[0]);
                char *bs = strrchr(dir, '\\');
                if (bs) { if (bs == dir + 2) bs[1] = 0; else *bs = 0; }
                size_t cap = strlen(dir) + 2;
                for (int i = 0; i < d.nchosen; i++) cap += strlen(win[i]) + 1;
                list = (char *)rt_gui_xalloc(cap + 1);
                bool explorer = (d.flags & RT_OFN_EXPLORER) != 0;
                size_t k = strlen(dir);
                memcpy(list, dir, k);
                list[k++] = explorer ? 0 : ' ';
                for (int i = 0; i < d.nchosen; i++) {
                    const char *nm = strrchr(win[i], '\\');
                    nm = nm ? nm + 1 : win[i];
                    size_t l = strlen(nm);
                    memcpy(list + k, nm, l);
                    k += l;
                    list[k++] = (explorer || i == d.nchosen - 1) ? 0 : ' ';
                }
                if (explorer) list[k++] = 0;
                list_len = k;
                free(dir);
            }
            uint16_t name_off = 0, ext_off = 0;
            size_t units;
            if (wide) {
                /* convert each NUL-separated piece */
                uint16_t *wl = (uint16_t *)rt_gui_xalloc((list_len + 1) * 2);
                size_t k = 0;
                for (size_t i = 0; i < list_len; i += strlen(list + i) + 1) {
                    uint16_t *piece = rt_gui_a2w(list + i, -1);
                    size_t l = rt_wcslen16(piece);
                    memcpy(wl + k, piece, l * 2);
                    k += l;
                    wl[k++] = 0;
                    free(piece);
                }
                units = k;
                if (d.nchosen == 1) rt_path_offsets_w(wl, units - 1, &name_off, &ext_off);
                else { name_off = (uint16_t)(rt_wcslen16(wl) + 1); ext_off = 0; }
                if (units > max_file) {
                    g_cdlg_error = RT_FNERR_BUFFERTOOSMALL;
                    uint16_t need = (uint16_t)RT_MIN(units, 0xFFFFu);
                    memcpy((void *)(uintptr_t)file_p, &need, 2);
                } else {
                    memcpy((void *)(uintptr_t)file_p, wl, units * 2);
                    ok = true;
                }
                free(wl);
            } else {
                units = list_len;
                if (d.nchosen == 1) rt_path_offsets_a(list, units - 1, &name_off, &ext_off);
                else { name_off = (uint16_t)(strlen(list) + 1); ext_off = 0; }
                if (units > max_file) {
                    g_cdlg_error = RT_FNERR_BUFFERTOOSMALL;
                    uint16_t need = (uint16_t)RT_MIN(units, 0xFFFFu);
                    if (max_file >= 2) memcpy((void *)(uintptr_t)file_p, &need, 2); /* the required size, when it fits */
                } else {
                    memcpy((void *)(uintptr_t)file_p, list, units);
                    ok = true;
                }
            }
            if (ok) {
                memcpy(ofn + 100, &name_off, 2);
                memcpy(ofn + 102, &ext_off, 2);
                uint32_t nfi = (uint32_t)d.filter_index + 1;
                if (d.nfilters) memcpy(ofn + 44, &nfi, 4);
                uint64_t title_p; uint32_t max_title;
                memcpy(&title_p, ofn + 64, 8); memcpy(&max_title, ofn + 72, 4);
                if (title_p && max_title && d.nchosen == 1) {
                    const char *nm = strrchr(win[0], '\\');
                    nm = nm ? nm + 1 : win[0];
                    uint16_t *wn = rt_gui_a2w(nm, -1);
                    if (wide) rt_gui_copy_w((uint16_t *)(uintptr_t)title_p, (int)max_title, wn);
                    else rt_gui_copy_a((char *)(uintptr_t)title_p, (int)max_title, wn);
                    free(wn);
                }
            }
            free(list);
        }
        for (int i = 0; i < d.nchosen; i++) free(win[i]);
        free(win);
    }
    for (int i = 0; i < d.nchosen; i++) free(d.chosen[i]);
    free(d.chosen);
    rt_free_filters(d.filters, d.nfilters);
    free(d.initial_dir); free(d.initial_file); free(d.title); free(d.def_ext);
    return ok;
}

/* ---- modal color and font panels ---- */
#ifdef __APPLE__
@interface RtModalButtons : NSObject
@end
@implementation RtModalButtons
- (void)ok:(id)s { (void)s; [NSApp stopModalWithCode:NSModalResponseOK]; }
- (void)cancel:(id)s { (void)s; [NSApp stopModalWithCode:NSModalResponseCancel]; }
@end

/* OK and Cancel buttons for a panel that has none of its own. */
static NSView *rt_modal_buttons(RtModalButtons *target) {
    NSView *acc = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 220, 44)];
    NSButton *cancel = [NSButton buttonWithTitle:@"Cancel" target:target action:@selector(cancel:)];
    NSButton *ok = [NSButton buttonWithTitle:@"OK" target:target action:@selector(ok:)];
    [cancel setKeyEquivalent:@"\033"];
    [ok setKeyEquivalent:@"\r"];
    [cancel setFrame:NSMakeRect(20, 8, 90, 28)];
    [ok setFrame:NSMakeRect(118, 8, 90, 28)];
    [acc addSubview:cancel];
    [acc addSubview:ok];
    return acc;
}
/* Run `panel` modally until OK, Cancel or its close box. */
static bool rt_run_panel_modal(NSPanel *panel) {
    id obs = [[NSNotificationCenter defaultCenter] addObserverForName:NSWindowWillCloseNotification object:panel queue:nil
                                                           usingBlock:^(NSNotification *n) { (void)n; [NSApp stopModalWithCode:NSModalResponseCancel]; }];
    [panel center];
    [panel makeKeyAndOrderFront:nil];
    NSModalResponse r = [NSApp runModalForWindow:panel];
    [[NSNotificationCenter defaultCenter] removeObserver:obs];
    [panel orderOut:nil];
    return r == NSModalResponseOK;
}
#endif

/* ChooseColor(CHOOSECOLOR *): rgbResult at 24, Flags at 40 (CC_RGBINIT 1). */
static bool rt_choose_color(uint8_t *cc) {
    g_cdlg_error = 0;
    if (!cc) { g_cdlg_error = RT_CDERR_INITIALIZATION; return false; }
    uint32_t size, init, flags; memcpy(&size, cc, 4); memcpy(&init, cc + 24, 4); memcpy(&flags, cc + 40, 4);
    if (size != 72) { g_cdlg_error = RT_CDERR_STRUCTSIZE; return false; }
    if (!(flags & 1u)) init = 0;
    /* shortcut: lpCustColors is kept as the app passed it; map it to an NSColorList if apps need it */
    const char *ans = rt_cdlg_test_answer("ROSETTOST_TEST_CHOOSE_COLOR");
    RT_BLK bool ok = false;
    RT_BLK uint32_t result = init & 0xFFFFFFu;
    if (ans) {
        unsigned long v = strtoul(ans[0] == '#' ? ans + 1 : ans, NULL, 16);
        result = (uint32_t)(((v >> 16) & 255u) | (v & 0xFF00u) | ((v & 255u) << 16));
        ok = true;
    } else if (!rt_gui_headless()) {
#ifdef __APPLE__
        rt_gui_run_on_main(^{
            rt_nsapp_ensure();
            @autoreleasepool {
                NSColorPanel *p = [NSColorPanel sharedColorPanel];
                RtModalButtons *b = [[RtModalButtons alloc] init];
                [p setShowsAlpha:NO];
                [p setColor:[NSColor colorWithSRGBRed:(init & 255u) / 255.0 green:((init >> 8) & 255u) / 255.0 blue:((init >> 16) & 255u) / 255.0 alpha:1]];
                [p setAccessoryView:rt_modal_buttons(b)];
                if (rt_run_panel_modal(p)) {
                    NSColor *c = [[p color] colorUsingColorSpace:[NSColorSpace sRGBColorSpace]];
                    if (c) {
                        uint32_t r = (uint32_t)lround([c redComponent] * 255), g = (uint32_t)lround([c greenComponent] * 255), bl = (uint32_t)lround([c blueComponent] * 255);
                        result = RT_MIN(r, 255u) | (RT_MIN(g, 255u) << 8) | (RT_MIN(bl, 255u) << 16);
                        ok = true;
                    }
                }
                [p setAccessoryView:nil];
            }
        });
#endif
    }
    if (ok) memcpy(cc + 24, &result, 4);
    return ok;
}

/* ChooseFont(CHOOSEFONT *): fills the LOGFONT at lpLogFont (24) and iPointSize (32), Flags (36),
   lpszStyle (80), nFontType (88), nSizeMin/Max (92, 96). */
static bool rt_choose_font(uint8_t *cf, bool wide) {
    g_cdlg_error = 0;
    if (!cf) { g_cdlg_error = RT_CDERR_INITIALIZATION; return false; }
    uint32_t size, flags; memcpy(&size, cf, 4); memcpy(&flags, cf + 36, 4);
    if (size != 104) { g_cdlg_error = RT_CDERR_STRUCTSIZE; return false; }
    uint64_t lfp; memcpy(&lfp, cf + 24, 8);
    uint8_t *lf = (uint8_t *)(uintptr_t)lfp;
    if (!lf) { g_cdlg_error = RT_CDERR_INITIALIZATION; return false; }
    if (flags & 0x2000u) { /* CF_LIMITSIZE with the maximum below the minimum */
        int32_t mn, mx; memcpy(&mn, cf + 92, 4); memcpy(&mx, cf + 96, 4);
        if (mn > 0 && mx > 0 && mx < mn) { g_cdlg_error = 0x2002u; /* CFERR_MAXLESSTHANMIN */ return false; }
    }
    /* the starting font */
    char family_buf[256] = "Helvetica";
    char *family = family_buf; /* blocks capture the pointer and write through it */
    RT_BLK double pt = 12;
    RT_BLK bool bold = false, italic = false, fixed = false;
    if (flags & 0x40u) { /* CF_INITTOLOGFONTSTRUCT */
        int32_t lh, weight; memcpy(&lh, lf, 4); memcpy(&weight, lf + 16, 4);
        if (lh) pt = fabs((double)lh) * 72.0 / 96.0;
        bold = weight >= 600;
        italic = lf[20] != 0;
        uint16_t *face = wide ? rt_gui_wdup((const uint16_t *)(lf + 28), 32) : rt_gui_a2w((const char *)(lf + 28), (int)strnlen((const char *)(lf + 28), 32));
        if (face[0]) rt_gui_copy_a(family, sizeof(family_buf), face);
        free(face);
    }
    const char *ans = rt_cdlg_test_answer("ROSETTOST_TEST_CHOOSE_FONT");
    RT_BLK bool ok = false;
    if (ans) {
        char *copy = strdup(ans);
        int i = 0;
        for (char *tok = strtok(copy, ","); tok; tok = strtok(NULL, ","), i++) {
            if (i == 0) snprintf(family, sizeof(family_buf), "%s", tok);
            else if (i == 1) pt = atof(tok);
            else if (strcasecmp(tok, "bold") == 0) bold = true;
            else if (strcasecmp(tok, "italic") == 0) italic = true;
            else if (strcasecmp(tok, "fixed") == 0) fixed = true;
        }
        free(copy);
        ok = pt > 0;
    } else if (!rt_gui_headless()) {
#ifdef __APPLE__
        rt_gui_run_on_main(^{
            rt_nsapp_ensure();
            @autoreleasepool {
                NSFontManager *fm = [NSFontManager sharedFontManager];
                NSFont *start = [fm fontWithFamily:[NSString stringWithUTF8String:family] traits:(bold ? NSBoldFontMask : 0) | (italic ? NSItalicFontMask : 0) weight:5 size:pt];
                if (!start) start = [NSFont systemFontOfSize:pt];
                NSFontPanel *p = [NSFontPanel sharedFontPanel];
                RtModalButtons *b = [[RtModalButtons alloc] init];
                [fm setSelectedFont:start isMultiple:NO];
                [p setPanelFont:start isMultiple:NO];
                [p setAccessoryView:rt_modal_buttons(b)];
                if (rt_run_panel_modal(p)) {
                    NSFont *f = [p panelConvertFont:start];
                    if (f) {
                        NSFontTraitMask t = [fm traitsOfFont:f];
                        snprintf(family, sizeof(family_buf), "%s", [[f familyName] UTF8String] ?: "Helvetica");
                        pt = [f pointSize];
                        bold = (t & NSBoldFontMask) != 0;
                        italic = (t & NSItalicFontMask) != 0;
                        fixed = (t & NSFixedPitchFontMask) != 0 || [f isFixedPitch];
                        ok = true;
                    }
                }
                [p setAccessoryView:nil];
            }
        });
#endif
    }
    if (!ok) return false;
    if (flags & 0x2000u) { /* CF_LIMITSIZE */
        int32_t mn, mx; memcpy(&mn, cf + 92, 4); memcpy(&mx, cf + 96, 4);
        if (mn > 0 && pt < mn) pt = mn;
        if (mx > 0 && pt > mx) pt = mx;
    }
    int32_t height = -(int32_t)lround(pt * 96.0 / 72.0), zero = 0, weight = bold ? 700 : 400;
    bool effects = (flags & 0x100u) != 0; /* CF_EFFECTS keeps underline and strikeout */
    uint8_t underline = effects ? lf[21] : 0, strike = effects ? lf[22] : 0;
    memcpy(lf, &height, 4); memcpy(lf + 4, &zero, 4); memcpy(lf + 8, &zero, 4); memcpy(lf + 12, &zero, 4); memcpy(lf + 16, &weight, 4);
    lf[20] = italic; lf[21] = underline; lf[22] = strike;
    lf[23] = 1;    /* DEFAULT_CHARSET */
    lf[24] = 3;    /* OUT_STROKE_PRECIS, as ChooseFont reports outline fonts */
    lf[25] = 2;    /* CLIP_STROKE_PRECIS */
    lf[26] = 1;    /* DRAFT_QUALITY */
    lf[27] = fixed ? 0x31 : 0x22; /* FIXED_PITCH | FF_MODERN, VARIABLE_PITCH | FF_SWISS */
    uint16_t *wf = rt_gui_a2w(family, -1);
    if (wide) { memset(lf + 28, 0, 64); rt_gui_copy_w((uint16_t *)(lf + 28), 32, wf); }
    else { memset(lf + 28, 0, 32); rt_gui_copy_a((char *)(lf + 28), 32, wf); }
    free(wf);
    int32_t points10 = (int32_t)lround(pt * 10);
    memcpy(cf + 32, &points10, 4);
    uint16_t type = (uint16_t)(0x2000u | (bold ? 0x100u : 0x400u) | (italic ? 0x200u : 0)); /* SCREEN, BOLD or REGULAR, ITALIC */
    memcpy(cf + 88, &type, 2);
    if (flags & 0x80u) { /* CF_USESTYLE: the style name, LF_FACESIZE characters */
        uint64_t sp; memcpy(&sp, cf + 80, 8);
        const char *style = bold && italic ? "Bold Italic" : bold ? "Bold" : italic ? "Italic" : "Regular";
        uint16_t *ws = rt_gui_a2w(style, -1);
        if (sp && wide) rt_gui_copy_w((uint16_t *)(uintptr_t)sp, 32, ws);
        else if (sp) rt_gui_copy_a((char *)(uintptr_t)sp, 32, ws);
        free(ws);
    }
    return true;
}

/* GetFileTitle(file, title, cch): 0, the size needed (with NUL) when `title` is too small, or a
   negative value for an invalid name. */
static int16_t rt_get_file_title(const uint64_t file, uint64_t title, uint16_t cap, bool wide) {
    uint16_t *w = file ? rt_arg_wstr(file, wide) : NULL;
    if (!w || !w[0]) { free(w); return -1; }
    size_t n = rt_wcslen16(w);
    if (w[n - 1] == '\\' || w[n - 1] == '/' || w[n - 1] == ':') { free(w); return -1; }
    const uint16_t *name = w;
    for (size_t i = 0; i < n; i++) {
        uint16_t ch = w[i];
        if (ch == '*' || ch == '?' || ch == '"' || ch == '<' || ch == '>' || ch == '|') { free(w); return -1; }
        if (ch == '\\' || ch == '/' || ch == ':') name = w + i + 1;
    }
    /* shortcut: names keep their extension; Windows hides it for registered types when Explorer does */
    char *n8 = wide ? NULL : rt_gui_w2a(name, -1);
    size_t need = wide ? rt_wcslen16(name) + 1 : strlen(n8) + 1;
    int16_t r = 0;
    if (!title || cap < need) r = (int16_t)need;
    else if (wide) rt_gui_copy_w((uint16_t *)(uintptr_t)title, cap, name);
    else rt_gui_copy_a((char *)(uintptr_t)title, cap, name);
    free(n8);
    free(w);
    return r;
}

/* The print dialogs: no printers. */
static bool rt_print_dlg(const uint8_t *pd, uint32_t want_size) {
    g_cdlg_error = 0;
    uint32_t size = 0;
    if (pd) memcpy(&size, pd, 4);
    if (!pd || size != want_size) { g_cdlg_error = RT_CDERR_STRUCTSIZE; return false; }
    g_cdlg_error = RT_PDERR_NODEFAULTPRN;
    return false;
}

RT_GUI_API(rt_api_get_open_file_name_a) { GRET(rt_file_dlg(GP(0), false, false)); }
RT_GUI_API(rt_api_get_open_file_name_w) { GRET(rt_file_dlg(GP(0), true, false)); }
RT_GUI_API(rt_api_get_save_file_name_a) { GRET(rt_file_dlg(GP(0), false, true)); }
RT_GUI_API(rt_api_get_save_file_name_w) { GRET(rt_file_dlg(GP(0), true, true)); }
RT_GUI_API(rt_api_choose_color) { GRET(rt_choose_color(GP(0))); }
RT_GUI_API(rt_api_choose_font_a) { GRET(rt_choose_font(GP(0), false)); }
RT_GUI_API(rt_api_choose_font_w) { GRET(rt_choose_font(GP(0), true)); }
RT_GUI_API(rt_api_comm_dlg_extended_error) { GRET(g_cdlg_error); }
RT_GUI_API(rt_api_get_file_title_a) { GRETI(rt_get_file_title(GA(0), GA(1), (uint16_t)GU(2), false)); }
RT_GUI_API(rt_api_get_file_title_w) { GRETI(rt_get_file_title(GA(0), GA(1), (uint16_t)GU(2), true)); }
RT_GUI_API(rt_api_print_dlg) { GRET(rt_print_dlg(GP(0), 120)); }
RT_GUI_API(rt_api_page_setup_dlg) { GRET(rt_print_dlg(GP(0), 128)); }
/* PrintDlgEx returns an HRESULT: E_FAIL, with CommDlgExtendedError PDERR_NODEFAULTPRN. */
RT_GUI_API(rt_api_print_dlg_ex) { rt_print_dlg(GP(0), 136); GRET(g_cdlg_error == RT_CDERR_STRUCTSIZE ? 0x80070057u : 0x80004005u); }
