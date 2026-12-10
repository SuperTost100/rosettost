/* ============================ shell32: folders, item IDs, file information, drag and drop ============================
   Special folders are the Mac's own: Documents, Desktop, Downloads, Music, Pictures, Movies,
   ~/Library/Application Support for the per-user application data (roaming and local alike),
   /Library/Application Support for the shared one, /Applications for Program Files, and
   /Users/Shared for the public folders. The Windows and System folders are the ones
   GetWindowsDirectory and GetSystemDirectory report. Paths are in Windows form (C:\ is "/").

   An item ID list (PIDL) is one SHITEMID holding a tag and the item's Windows path, then the
   terminating zero. It lives in the heap glue's blocks, so ILFree, CoTaskMemFree and the
   SHGetMalloc allocator all free it.

   Drag and drop: windows that accept files (WS_EX_ACCEPTFILES or DragAcceptFiles) get
   WM_DROPFILES with an HDROP (a DROPFILES block in an HGLOBAL) when files from Finder are dropped
   on them; the content view registers for file URLs. In tests, ROSETTOST_TEST_DROP_FILES (host
   paths separated by '|') makes DragAcceptFiles post one such drop at client point (10, 20). */

#if defined(__APPLE__) && defined(__OBJC__)
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#endif

#define RT_S_OK_HR 0x00000000u
#define RT_S_FALSE_HR 0x00000001u
#define RT_E_FAIL_HR 0x80004005u
#define RT_E_INVALIDARG_HR 0x80070057u
#define RT_E_OUTOFMEMORY_HR 0x8007000Eu
#define RT_E_NOINTERFACE_HR 0x80004002u
#define RT_HR_FILE_NOT_FOUND 0x80070002u

/* ---- special folders ---- */
enum { RT_FOLD_HOME = 0, RT_FOLD_HOST = 1, RT_FOLD_WIN = 2 };
typedef struct {
    int csidl;              /* -1: no CSIDL */
    uint32_t d1; uint16_t d2, d3; uint8_t d4[8]; /* KNOWNFOLDERID, all zero: none */
    int kind;
    const char *path;       /* under the home folder, a host path, or a Windows path */
} RtFolder;
static const RtFolder k_folders[] = {
    { 0x0000, 0xb4bfcc3a, 0xdb2c, 0x424c, { 0xb0, 0x29, 0x7f, 0xe9, 0x9a, 0x87, 0xc6, 0x41 }, RT_FOLD_HOME, "Desktop" },    /* CSIDL_DESKTOP, FOLDERID_Desktop */
    { 0x0010, 0, 0, 0, { 0 }, RT_FOLD_HOME, "Desktop" },                                                                    /* CSIDL_DESKTOPDIRECTORY */
    { 0x0005, 0xfdd39ad0, 0x238f, 0x46af, { 0xad, 0xb4, 0x6c, 0x85, 0x48, 0x03, 0x69, 0xc7 }, RT_FOLD_HOME, "Documents" },  /* CSIDL_PERSONAL */
    { -1, 0x374de290, 0x123f, 0x4565, { 0x91, 0x64, 0x39, 0xc4, 0x92, 0x5e, 0x46, 0x7b }, RT_FOLD_HOME, "Downloads" },
    { 0x000d, 0x4bd8d571, 0x6d19, 0x48d3, { 0xbe, 0x97, 0x42, 0x22, 0x20, 0x08, 0x0e, 0x43 }, RT_FOLD_HOME, "Music" },      /* CSIDL_MYMUSIC */
    { 0x000e, 0x18989b1d, 0x99b5, 0x455b, { 0x84, 0x1c, 0xab, 0x7c, 0x74, 0xe4, 0xdd, 0xfc }, RT_FOLD_HOME, "Movies" },     /* CSIDL_MYVIDEO */
    { 0x0027, 0x33e28130, 0x4e1e, 0x4676, { 0x83, 0x5a, 0x98, 0x39, 0x5c, 0x3b, 0xc3, 0xbb }, RT_FOLD_HOME, "Pictures" },   /* CSIDL_MYPICTURES */
    { 0x001a, 0x3eb685db, 0x65f9, 0x4cf6, { 0xa0, 0x3a, 0xe3, 0xef, 0x65, 0x72, 0x9f, 0x3d }, RT_FOLD_HOME, "Library/Application Support" }, /* CSIDL_APPDATA */
    { 0x001c, 0xf1b32785, 0x6fba, 0x4fcf, { 0x9d, 0x55, 0x7b, 0x8e, 0x7f, 0x15, 0x70, 0x91 }, RT_FOLD_HOME, "Library/Application Support" }, /* CSIDL_LOCAL_APPDATA */
    { -1, 0xa520a1a4, 0x1780, 0x4ff6, { 0xbd, 0x18, 0x16, 0x73, 0x43, 0xc5, 0xaf, 0x16 }, RT_FOLD_HOME, "Library/Application Support" },    /* LocalAppDataLow */
    { 0x0020, 0x352481e8, 0x33be, 0x4251, { 0xba, 0x85, 0x60, 0x07, 0xca, 0xed, 0xcf, 0x9d }, RT_FOLD_HOME, "Library/Caches" },  /* CSIDL_INTERNET_CACHE */
    { 0x0028, 0x5e6c858f, 0x0e22, 0x4760, { 0x9a, 0xfe, 0xea, 0x33, 0x17, 0xb6, 0x71, 0x73 }, RT_FOLD_HOME, "" },           /* CSIDL_PROFILE */
    { 0x0023, 0x62ab5d82, 0xfdc1, 0x4dc3, { 0xa9, 0xdd, 0x07, 0x0d, 0x1d, 0x49, 0x5d, 0x97 }, RT_FOLD_HOST, "/Library/Application Support" }, /* CSIDL_COMMON_APPDATA */
    { 0x0014, 0xfd228cb7, 0xae11, 0x4ae3, { 0x86, 0x4c, 0x16, 0xf3, 0x91, 0x0a, 0xb8, 0xfe }, RT_FOLD_HOST, "/Library/Fonts" }, /* CSIDL_FONTS */
    { 0x0026, 0x905e63b6, 0xc1bf, 0x494e, { 0xb2, 0x9c, 0x65, 0xb7, 0x32, 0xd3, 0xd2, 0x1a }, RT_FOLD_HOST, "/Applications" },  /* CSIDL_PROGRAM_FILES */
    { -1, 0x6d809377, 0x6af0, 0x444b, { 0x89, 0x57, 0xa3, 0x77, 0x3f, 0x02, 0x20, 0x0e }, RT_FOLD_HOST, "/Applications" },      /* ProgramFilesX64 */
    { 0x002a, 0x7c5a40ef, 0xa0fb, 0x4bfc, { 0x87, 0x4a, 0xc0, 0xf2, 0xe0, 0xb9, 0xfa, 0x8e }, RT_FOLD_HOST, "/Applications" },  /* CSIDL_PROGRAM_FILESX86 */
    { 0x002e, 0xed4824af, 0xdce4, 0x45a8, { 0x81, 0xe2, 0xfc, 0x79, 0x65, 0x08, 0x36, 0x34 }, RT_FOLD_HOST, "/Users/Shared" },  /* CSIDL_COMMON_DOCUMENTS */
    { -1, 0xdfdf76a2, 0xc82a, 0x4d63, { 0x90, 0x6a, 0x56, 0x44, 0xac, 0x45, 0x73, 0x85 }, RT_FOLD_HOST, "/Users/Shared" },      /* Public */
    { -1, 0x0762d272, 0xc50a, 0x4bb0, { 0xa3, 0x82, 0x69, 0x7d, 0xcd, 0x72, 0x9b, 0x80 }, RT_FOLD_HOST, "/Users" },             /* UserProfiles */
    { 0x0024, 0xf38bf404, 0x1d43, 0x42f2, { 0x93, 0x05, 0x67, 0xde, 0x0b, 0x28, 0xfc, 0x23 }, RT_FOLD_WIN, "C:\\usr" },        /* CSIDL_WINDOWS */
    { 0x0025, 0x1ac14e77, 0x02e7, 0x4e5d, { 0xb7, 0x44, 0x2e, 0xb1, 0xae, 0x51, 0x98, 0xb7 }, RT_FOLD_WIN, "C:\\usr\\lib" },   /* CSIDL_SYSTEM */
    { 0x0029, 0xd65231b0, 0xb2f1, 0x4857, { 0xa4, 0xce, 0xa8, 0xe7, 0xc6, 0xea, 0x7d, 0x27 }, RT_FOLD_WIN, "C:\\usr\\lib" },   /* CSIDL_SYSTEMX86 */
};
#define RT_NFOLDERS ((int)(sizeof(k_folders) / sizeof(k_folders[0])))

static const char *rt_home_dir(void) {
    const char *h = getenv("HOME");
    if (h && h[0] == '/') return h;
#ifdef __APPLE__
    static char home[1024];
    if (!home[0]) snprintf(home, sizeof(home), "%s", [NSHomeDirectory() fileSystemRepresentation]);
    return home;
#else
    return "/";
#endif
}

/* The folder's Windows path, created when `create` asks. Returns S_OK, S_FALSE when the folder
   does not exist, or a failure. */
static uint32_t rt_folder_path(const RtFolder *f, bool create, char *win, size_t cap) {
    char host[2048];
    if (f->kind == RT_FOLD_WIN) { snprintf(win, cap, "%s", f->path); return RT_S_OK_HR; }
    if (f->kind == RT_FOLD_HOME) {
        const char *home = rt_home_dir();
        if (f->path[0]) snprintf(host, sizeof(host), "%s%s%s", home, home[strlen(home) - 1] == '/' ? "" : "/", f->path);
        else snprintf(host, sizeof(host), "%s", home);
    } else {
        snprintf(host, sizeof(host), "%s", f->path);
    }
    size_t n = strlen(host);
    while (n > 1 && host[n - 1] == '/') host[--n] = 0;
    struct stat st;
    if (stat(host, &st) != 0 || !S_ISDIR(st.st_mode)) {
        if (!create) { if (!rt_host_to_win_path(host, win, cap)) return RT_E_FAIL_HR; return RT_S_FALSE_HR; }
        for (char *q = host + 1; *q; q++) if (*q == '/') { *q = 0; mkdir(host, 0755); *q = '/'; }
        if (mkdir(host, 0755) != 0 && errno != EEXIST) return errno == EACCES ? 0x80070005u : RT_E_FAIL_HR;
    }
    return rt_host_to_win_path(host, win, cap) ? RT_S_OK_HR : RT_E_FAIL_HR;
}
static const RtFolder *rt_folder_by_csidl(int csidl) {
    for (int i = 0; i < RT_NFOLDERS; i++) if (k_folders[i].csidl == csidl) return &k_folders[i];
    return NULL;
}
static const RtFolder *rt_folder_by_guid(const uint8_t *g) {
    if (!g) return NULL;
    for (int i = 0; i < RT_NFOLDERS; i++) {
        const RtFolder *f = &k_folders[i];
        if (!f->d1) continue;
        uint32_t d1; uint16_t d2, d3;
        memcpy(&d1, g, 4); memcpy(&d2, g + 4, 2); memcpy(&d3, g + 6, 2);
        if (d1 == f->d1 && d2 == f->d2 && d3 == f->d3 && memcmp(g + 8, f->d4, 8) == 0) return f;
    }
    return NULL;
}

/* SHGetFolderPath(hwnd, csidl, token, flags, path[MAX_PATH]). A folder the Mac lacks fails with
   E_FAIL (W) or S_FALSE (A), as Windows does for a valid CSIDL whose folder does not exist. */
static uint32_t rt_sh_get_folder_path(int csidl, void *out, bool wide) {
    if (!out) return RT_E_INVALIDARG_HR;
    if (wide) *(uint16_t *)out = 0; else *(char *)out = 0;
    bool create = (csidl & 0x8000) != 0; /* CSIDL_FLAG_CREATE */
    int id = csidl & 0xFF;
    const RtFolder *f = rt_folder_by_csidl(id);
    if (!f) return id < 0x40 ? (wide ? RT_E_FAIL_HR : RT_S_FALSE_HR) : RT_E_INVALIDARG_HR;
    char win[2048];
    uint32_t hr = rt_folder_path(f, create, win, sizeof(win));
    if (hr == RT_S_FALSE_HR) return wide ? RT_E_FAIL_HR : RT_S_FALSE_HR;
    if (hr) return hr;
    uint16_t *w = rt_gui_a2w(win, -1);
    if (rt_wcslen16(w) >= 260) { free(w); return 0x8007007Au; } /* ERROR_INSUFFICIENT_BUFFER */
    if (wide) rt_gui_copy_w((uint16_t *)out, 260, w); else rt_gui_copy_a((char *)out, 260, w);
    free(w);
    return RT_S_OK_HR;
}

/* ---- item ID lists ---- */
#define RT_PIDL_TAG 0x31445052u /* "RPD1" */
static uint64_t rt_pidl_from_win(const uint16_t *win) {
    size_t n = rt_wcslen16(win);
    size_t cb = 2 + 4 + (n + 1) * 2;
    if (cb > 0xFFFF) { g_last_error = 206; return 0; }
    uint8_t *p = (uint8_t *)(uintptr_t)rt_win_heap_alloc(8, cb + 2);
    if (!p) return 0;
    uint16_t cb16 = (uint16_t)cb;
    uint32_t tag = RT_PIDL_TAG;
    memcpy(p, &cb16, 2); memcpy(p + 2, &tag, 4); memcpy(p + 6, win, (n + 1) * 2);
    return (uint64_t)(uintptr_t)p;
}
static uint64_t rt_pidl_from_host(const char *host) {
    char win[2048];
    if (!rt_host_to_win_path(host, win, sizeof(win))) { g_last_error = 206; return 0; }
    uint16_t *w = rt_gui_a2w(win, -1);
    uint64_t r = rt_pidl_from_win(w);
    free(w);
    return r;
}
/* The Windows path in a PIDL (a pointer into it), or NULL when it is not one of ours. The empty
   list is the desktop. */
static const uint16_t *rt_pidl_path(const uint8_t *p, char *desk_buf, size_t cap) {
    if (!p) return NULL;
    uint16_t cb = rd16((uint64_t)(uintptr_t)p);
    if (cb == 0) {
        /* the shell namespace root: the desktop folder */
        if (rt_folder_path(&k_folders[0], false, desk_buf, cap) > RT_S_FALSE_HR) desk_buf[0] = 0;
        return NULL;
    }
    /* Every item holds a full path, so in a list made by joining a folder's ID and a child's (as
       apps do with the IDs EnumObjects returns) the last item names the whole path. */
    const uint8_t *last = NULL;
    for (const uint8_t *q = p; (cb = rd16((uint64_t)(uintptr_t)q)) != 0; q += cb) {
        if (cb < 8 || rd32((uint64_t)(uintptr_t)(q + 2)) != RT_PIDL_TAG) return NULL;
        last = q;
    }
    return (const uint16_t *)(last + 6);
}
/* "This PC" (CSIDL_DRIVES) has no file system path: its item holds the parsing name Windows
   gives it, and its children are the drive roots GetLogicalDrives reports. */
static const uint16_t k_this_pc[] = u"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}";
static bool rt_w_is_this_pc(const uint16_t *w) { return w && rt_wcsicmp16(w, k_this_pc) == 0; }
/* SFGAO_FOLDER | SFGAO_FILESYSANCESTOR | SFGAO_HASSUBFOLDER */
#define RT_SFGAO_THIS_PC 0xB0000000u
/* This PC's item for its parsing name; *attrs keeps the requested attributes it has. */
static uint32_t rt_parse_this_pc(uint64_t *out, uint32_t *attrs) {
    *out = rt_pidl_from_win(k_this_pc);
    if (!*out) return RT_E_OUTOFMEMORY_HR;
    if (attrs) *attrs &= RT_SFGAO_THIS_PC;
    return RT_S_OK_HR;
}
/* The path of a PIDL as a new UTF-16 string, or NULL. */
static uint16_t *rt_pidl_dup_path(const uint8_t *p) {
    char desk[2048] = "";
    const uint16_t *w = rt_pidl_path(p, desk, sizeof(desk));
    if (w) return rt_gui_wdup(w, -1);
    if (desk[0]) return rt_gui_a2w(desk, -1);
    return NULL;
}

/* SHGetMalloc: an IMalloc over the heap glue (CoTaskMemAlloc's allocator). Its methods are
   native entry points. */
RT_GUI_API(rt_shmalloc_query_interface) {
    /* IUnknown {00000000-0000-0000-C000-000000000046} and IMalloc {00000002-...} */
    const uint8_t *iid = GP(1);
    static const uint8_t tail[8] = { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 };
    bool ok = iid && rd16((uint64_t)(uintptr_t)(iid + 4)) == 0 && rd16((uint64_t)(uintptr_t)(iid + 6)) == 0 && memcmp(iid + 8, tail, 8) == 0 &&
              (rd32((uint64_t)(uintptr_t)iid) == 0 || rd32((uint64_t)(uintptr_t)iid) == 2);
    if (GP(2)) { uint64_t v = ok ? GA(0) : 0; memcpy(GP(2), &v, 8); }
    GRET(ok ? RT_S_OK_HR : RT_E_NOINTERFACE_HR);
}
RT_GUI_API(rt_shmalloc_add_ref) { GRET(1); }
RT_GUI_API(rt_shmalloc_release) { GRET(1); }
RT_GUI_API(rt_shmalloc_alloc) { GRET(rt_win_heap_alloc(0, (size_t)GA(1))); }
RT_GUI_API(rt_shmalloc_realloc) { GRET(rt_win_heap_realloc(0, GP(1), (size_t)GA(2))); }
RT_GUI_API(rt_shmalloc_free) { if (GP(1)) rt_win_heap_free(GP(1)); GRET(0); }
RT_GUI_API(rt_shmalloc_get_size) { GRET(GP(1) ? rt_win_heap_size(GP(1)) : ~0ULL); }
RT_GUI_API(rt_shmalloc_did_alloc) { GRET(GP(1) && rt_win_heap_size(GP(1)) != ~0ULL ? 1 : 0); }
RT_GUI_API(rt_shmalloc_heap_minimize) { GRET(0); }
static uint64_t g_shmalloc_vtbl[9];
static uint64_t g_shmalloc_obj;
static void rt_shmalloc_init(void) {
    RtGuiNativeFn fns[9] = { rt_shmalloc_query_interface, rt_shmalloc_add_ref, rt_shmalloc_release, rt_shmalloc_alloc, rt_shmalloc_realloc,
                             rt_shmalloc_free, rt_shmalloc_get_size, rt_shmalloc_did_alloc, rt_shmalloc_heap_minimize };
    for (int i = 0; i < 9; i++) g_shmalloc_vtbl[i] = rt_gui_native_addr(fns[i]);
    g_shmalloc_obj = (uint64_t)(uintptr_t)g_shmalloc_vtbl;
}

/* ---- SHBrowseForFolder ----
   BFFM_INITIALIZED goes to the callback with a hidden window that takes BFFM_SETSELECTION and
   BFFM_SETEXPANDED (the folder the panel opens at); the status and OK-button messages are taken
   and change nothing. shortcut: BFFM_SELCHANGED and BFFM_VALIDATEFAILED are not sent, because
   NSOpenPanel does not report selection changes to its caller */
static _Thread_local uint16_t *g_bff_selection = NULL;
RT_BUILTIN_WNDPROC(rt_bff_wndproc)
static uint64_t rt_bff_wndproc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    switch (msg) {
    case WM_USER + 102: case WM_USER + 103: case WM_USER + 106: { /* BFFM_SETSELECTIONA/W, BFFM_SETEXPANDED */
        uint16_t *w = NULL;
        if (!lp) return 0;
        if (wp) w = rt_arg_wstr(lp, msg != WM_USER + 102);
        else w = rt_pidl_dup_path((const uint8_t *)(uintptr_t)lp);
        if (!w) return 0;
        free(g_bff_selection);
        g_bff_selection = w;
        return 1;
    }
    case WM_USER + 100: case WM_USER + 104: case WM_USER + 105: return 1; /* SETSTATUSTEXTA/W, SETOKTEXT */
    case WM_USER + 101: return 0;                                         /* BFFM_ENABLEOK */
    default: return rt_def_window_proc(hwnd, msg, wp, lp, true);
    }
}
static pthread_once_t g_bff_class_once = PTHREAD_ONCE_INIT;
static void rt_bff_class_init(void) {
    rt_class_register((const uint16_t *)u"RosettostBrowseForFolder", 0, 0, rt_builtin_proc_addr(rt_bff_wndproc, rt_bff_wndproc_entry), true,
                      0, 0, 0, 0, 0, 0, 0, NULL, 0, true);
}

static uint64_t rt_sh_browse_for_folder(uint8_t *bi, bool wide) {
    if (!bi) { g_last_error = 87; return 0; }
    uint64_t root_p, disp_p, title_p, fn, lparam; uint32_t flags;
    memcpy(&root_p, bi + 8, 8); memcpy(&disp_p, bi + 16, 8); memcpy(&title_p, bi + 24, 8); memcpy(&flags, bi + 32, 4);
    memcpy(&fn, bi + 40, 8); memcpy(&lparam, bi + 48, 8);
    free(g_bff_selection);
    g_bff_selection = NULL;
    if (root_p) g_bff_selection = rt_pidl_dup_path((const uint8_t *)(uintptr_t)root_p);
    uint64_t hwnd = 0;
    if (fn) {
        pthread_once(&g_bff_class_once, rt_bff_class_init);
        hwnd = rt_wnd_create(0, (const uint16_t *)u"RosettostBrowseForFolder", 0, (const uint16_t *)u"", WS_POPUP, 0, 0, 0, 0, 0, 0, 0, 0, true, 0, 0);
        if (hwnd) rt_gui_call4(fn, hwnd, 1, 0, lparam); /* BFFM_INITIALIZED */
    }
    char chosen[2048] = "";
    const char *ans = rt_cdlg_test_answer("ROSETTOST_TEST_PICK_FOLDER");
    if (ans) snprintf(chosen, sizeof(chosen), "%s", ans);
#ifdef __APPLE__
    else if (!rt_gui_headless()) {
        char start_buf[2048] = "";
        char *start = start_buf; /* blocks capture the pointer */
        if (g_bff_selection) {
            char *s8 = rt_gui_w2a(g_bff_selection, -1);
            if (!rt_map_win_path(s8, start, sizeof(start_buf))) start[0] = 0;
            free(s8);
        }
        uint16_t *title = title_p ? rt_arg_wstr(title_p, wide) : NULL;
        char *chosen_p = chosen;
        rt_gui_run_on_main(^{
            rt_nsapp_ensure();
            @autoreleasepool {
                NSOpenPanel *p = [NSOpenPanel openPanel];
                [p setCanChooseFiles:NO];
                [p setCanChooseDirectories:YES];
                [p setCanCreateDirectories:(flags & 0x200u) == 0]; /* BIF_NONEWFOLDERBUTTON */
                [p setAllowsMultipleSelection:NO];
                [p setPrompt:@"Choose"];
                if (title) [p setMessage:[NSString stringWithCharacters:(const unichar *)title length:rt_wcslen16(title)]];
                if (start[0]) [p setDirectoryURL:[NSURL fileURLWithPath:[NSString stringWithUTF8String:start] isDirectory:YES]];
                if ([p runModal] == NSModalResponseOK && [[p URLs] count] > 0) {
                    const char *fs = [[[p URLs] objectAtIndex:0] fileSystemRepresentation];
                    if (fs) snprintf(chosen_p, 2048, "%s", fs);
                }
            }
        });
        free(title);
    }
#endif
    if (hwnd) rt_wnd_destroy(hwnd);
    free(g_bff_selection);
    g_bff_selection = NULL;
    if (!chosen[0]) return 0;
    uint64_t pidl = rt_pidl_from_host(chosen);
    if (pidl && disp_p) {
        const char *base = strrchr(chosen, '/');
        base = (base && base[1]) ? base + 1 : chosen;
        uint16_t *w = rt_gui_a2w(base, -1);
        if (wide) rt_gui_copy_w((uint16_t *)(uintptr_t)disp_p, 260, w); else rt_gui_copy_a((char *)(uintptr_t)disp_p, 260, w);
        free(w);
    }
    return pidl;
}

/* ---- drag and drop ---- */
/* An HDROP: DROPFILES { pFiles, pt, fNC, fWide } and the wide NUL-separated names. */
static uint64_t rt_hdrop_new(const char *const *host, int n, int32_t x, int32_t y, bool nc) {
    uint16_t *names[256];
    size_t total = 0;
    int k = 0;
    for (int i = 0; i < n && k < 256; i++) {
        char win[2048];
        if (!rt_host_to_win_path(host[i], win, sizeof(win))) continue;
        names[k] = rt_gui_a2w(win, -1);
        total += rt_wcslen16(names[k]) + 1;
        k++;
    }
    if (!k) return 0;
    uint64_t h = rt_gui_global_alloc(20 + (total + 1) * 2);
    uint8_t *p = h ? (uint8_t *)rt_gui_global_lock(h, NULL) : NULL;
    if (p) {
        uint32_t off = 20; int32_t fnc = nc, fwide = 1;
        memcpy(p, &off, 4); memcpy(p + 4, &x, 4); memcpy(p + 8, &y, 4); memcpy(p + 12, &fnc, 4); memcpy(p + 16, &fwide, 4);
        uint16_t *q = (uint16_t *)(p + 20);
        for (int i = 0; i < k; i++) { size_t l = rt_wcslen16(names[i]); memcpy(q, names[i], l * 2); q += l; *q++ = 0; }
        *q = 0;
    }
    for (int i = 0; i < k; i++) free(names[i]);
    return p ? h : 0;
}

/* The window under top-level `top`'s surface point (sx, sy) that takes dropped files: the
   deepest visible child there, or its nearest ancestor with WS_EX_ACCEPTFILES. 0 if none. The
   point in that window's client coordinates goes to *cx, *cy. */
static uint64_t rt_drop_target_at(uint64_t top, int sx, int sy, int32_t *cx, int32_t *cy) {
    RtWnd *t = rt_wnd(top);
    if (!t) return 0;
    int x = t->wr.l + sx, y = t->wr.t + t->caption_h + sy;
    uint64_t cur = top;
    for (int guard = 0; guard < 64; guard++) {
        RtWnd *w = rt_wnd(cur);
        if (!w) break;
        int ox = 0, oy = 0;
        rt_wnd_client_to_screen(w, &ox, &oy);
        uint64_t ch = rt_wnd_child_at(w, x - ox, y - oy, true, false, false);
        if (!ch) break;
        cur = ch;
    }
    for (RtWnd *w = rt_wnd(cur); w; w = rt_wnd_is_child(w) ? rt_wnd(w->parent) : NULL) {
        if (w->exstyle & WS_EX_ACCEPTFILES) {
            int ox = 0, oy = 0;
            rt_wnd_client_to_screen(w, &ox, &oy);
            if (cx) *cx = x - ox;
            if (cy) *cy = y - oy;
            return w->hwnd;
        }
    }
    return 0;
}

#ifdef __APPLE__
static uint64_t rt_drop_target(uint64_t top, NSPoint p) { return rt_drop_target_at(top, (int)floor(p.x), (int)floor(p.y), NULL, NULL); }
static BOOL rt_drop_perform(uint64_t top, NSPoint p, NSPasteboard *pb) {
    int32_t cx = 0, cy = 0;
    uint64_t target = rt_drop_target_at(top, (int)floor(p.x), (int)floor(p.y), &cx, &cy);
    if (!target) return NO;
    NSArray<NSURL *> *urls = [pb readObjectsForClasses:@[ [NSURL class] ] options:@{ NSPasteboardURLReadingFileURLsOnlyKey: @YES }];
    if ([urls count] == 0) return NO;
    const char *paths[256];
    int n = 0;
    for (NSURL *u in urls) { if (n < 256 && [u fileSystemRepresentation]) paths[n++] = [u fileSystemRepresentation]; }
    uint64_t h = rt_hdrop_new(paths, n, cx, cy, false);
    if (!h) return NO;
    rt_msg_post(target, WM_DROPFILES, h, 0);
    return YES;
}
/* Register the top-level content view of `w` for dropped files (cocoa.c calls it at creation). */
static void rt_platform_accept_files(RtWnd *w) {
    RtWnd *top = w ? rt_wnd_top(w) : NULL;
    if (!top || !top->ns_view) return;
    uint64_t hwnd = top->hwnd;
    void (^doit)(void) = ^{
        RtWnd *tw = rt_wnd(hwnd);
        if (tw && tw->ns_view) [(__bridge NSView *)tw->ns_view registerForDraggedTypes:@[ NSPasteboardTypeFileURL ]];
    };
    if ([NSThread isMainThread]) doit(); else dispatch_async(dispatch_get_main_queue(), doit);
}
#else
static void rt_platform_accept_files(RtWnd *w) { (void)w; }
#endif

static void rt_drag_accept_files(uint64_t hwnd, bool accept) {
    rt_wnd_lock();
    RtWnd *w = rt_wnd(hwnd);
    if (w) { if (accept) w->exstyle |= WS_EX_ACCEPTFILES; else w->exstyle &= ~WS_EX_ACCEPTFILES; }
    rt_wnd_unlock();
    if (!w) return;
    if (accept) rt_platform_accept_files(w);
    const char *test = accept ? rt_cdlg_test_answer("ROSETTOST_TEST_DROP_FILES") : NULL;
    if (test) {
        char *copy = strdup(test);
        const char *paths[64];
        int n = 0;
        for (char *tok = strtok(copy, "|"); tok && n < 64; tok = strtok(NULL, "|")) paths[n++] = tok;
        uint64_t h = rt_hdrop_new(paths, n, 10, 20, false);
        if (h) rt_msg_post(hwnd, WM_DROPFILES, h, 0);
        free(copy);
    }
}

/* DragQueryFile(hdrop, i, buf, cch): with i 0xFFFFFFFF the count; with buf NULL the length of
   name i; else the characters copied, without the NUL. */
static uint32_t rt_drag_query_file(uint64_t hdrop, uint32_t idx, void *buf, uint32_t cap, bool wide) {
    const uint8_t *p = (const uint8_t *)rt_gui_global_lock(hdrop, NULL);
    if (!p) { g_last_error = 6; return 0; }
    uint32_t off; int32_t fwide;
    memcpy(&off, p, 4); memcpy(&fwide, p + 16, 4);
    const uint8_t *q = p + off;
    uint32_t i = 0;
    for (;;) {
        uint16_t *name = NULL;
        size_t adv;
        if (fwide) {
            const uint16_t *s = (const uint16_t *)q;
            if (!s[0]) break;
            name = rt_gui_wdup(s, -1);
            adv = (rt_wcslen16(s) + 1) * 2;
        } else {
            const char *s = (const char *)q;
            if (!s[0]) break;
            name = rt_gui_a2w(s, -1);
            adv = strlen(s) + 1;
        }
        if (i == idx) {
            uint32_t r;
            if (!buf) {
                if (wide) r = (uint32_t)rt_wcslen16(name);
                else { char *a = rt_gui_w2a(name, -1); r = (uint32_t)strlen(a); free(a); }
            } else {
                r = (uint32_t)(wide ? rt_gui_copy_w((uint16_t *)buf, (int)cap, name) : rt_gui_copy_a((char *)buf, (int)cap, name));
            }
            free(name);
            return r;
        }
        free(name);
        q += adv;
        i++;
    }
    return idx == 0xFFFFFFFFu ? i : 0;
}

/* ---- file information ---- */
#define RT_SHGFI_ICON 0x100u
#define RT_SHGFI_DISPLAYNAME 0x200u
#define RT_SHGFI_TYPENAME 0x400u
#define RT_SHGFI_ATTRIBUTES 0x800u
#define RT_SHGFI_EXETYPE 0x2000u
#define RT_SHGFI_SYSICONINDEX 0x4000u
#define RT_SHGFI_SMALLICON 0x1u
#define RT_SHGFI_PIDL 0x8u
#define RT_SHGFI_USEFILEATTRIBUTES 0x10u

/* The icon for a file or folder at size s: the file's own when it exists, else its type's from
   the extension of `name`, else the generic one. */
static uint64_t rt_shell_icon(const char *host, bool exists, bool dir, const char *name, int s) {
    RtIcon *ic = NULL;
#ifdef __APPLE__
    @autoreleasepool {
        NSImage *im = nil;
        const char *dot = dir ? NULL : strrchr(name, '.');
        UTType *ut = (dot && dot[1]) ? [UTType typeWithFilenameExtension:[NSString stringWithUTF8String:dot + 1]] : nil;
        if (exists) im = [[NSWorkspace sharedWorkspace] iconForFile:[NSString stringWithUTF8String:host]];
        else if (dir) im = [NSImage imageNamed:NSImageNameFolder];
        else if (ut && ![ut isDynamic]) im = [[NSWorkspace sharedWorkspace] iconForContentType:ut];
        else im = [[NSImage alloc] initWithContentsOfFile:@"/System/Library/CoreServices/CoreTypes.bundle/Contents/Resources/GenericDocumentIcon.icns"];
        ic = rt_icon_from_nsimage(im, s, s);
    }
#else
    (void)host; (void)exists; (void)name;
#endif
    if (!ic) {
        /* a page or a folder in plain colors */
        ic = rt_icon_alloc(s, s);
        if (!ic) return 0;
        for (int y = 0; y < s; y++)
            for (int x = 0; x < s; x++) {
                bool in = dir ? (y >= s / 4 && y < s - s / 8) : (x >= s / 6 && x < s - s / 6 && y >= s / 16);
                bool edge = in && (dir ? (y == s / 4 || y == s - s / 8 - 1 || x == 0 || x == s - 1) : (x == s / 6 || x == s - s / 6 - 1 || y == s / 16 || y == s - 1));
                ic->px[y * s + x] = !in ? 0 : edge ? 0xFF606060u : dir ? 0xFFF2C14Eu : 0xFFFFFFFFu;
                ic->mask[y * s + x] = !in;
            }
        ic->alpha = true;
    }
    return rt_icon_register(ic);
}

static int rt_sys_image_index(const char *host, bool exists, bool dir, const char *name, uint64_t *small, uint64_t *large);

static uint64_t rt_sh_get_file_info(uint64_t path_p, uint32_t attrs, uint8_t *sfi, uint32_t cb, uint32_t flags, bool wide) {
    uint16_t *wpath = (flags & RT_SHGFI_PIDL) ? rt_pidl_dup_path((const uint8_t *)(uintptr_t)path_p) : (path_p ? rt_arg_wstr(path_p, wide) : NULL);
    if (!wpath) { g_last_error = 87; return 0; }
    if (flags & RT_SHGFI_EXETYPE) {
        /* shortcut: no executable-type probe; the request fails until an app needs it */
        free(wpath);
        g_last_error = 50; /* ERROR_NOT_SUPPORTED */
        return 0;
    }
    size_t need = wide ? 696 : 360;
    if (sfi && cb < need) { free(wpath); g_last_error = 87; return 0; }
    /* This PC is a virtual folder: nothing on disk to look up */
    bool this_pc = (flags & RT_SHGFI_PIDL) && rt_w_is_this_pc(wpath);
    char *p8 = rt_gui_w2a(wpath, -1), host[2048] = "";
    free(wpath);
    bool mapped = !this_pc && rt_map_win_path(p8, host, sizeof(host));
    struct stat st;
    bool use_attrs = (flags & RT_SHGFI_USEFILEATTRIBUTES) != 0;
    bool exists = mapped && !use_attrs && stat(host, &st) == 0;
    if (!this_pc && !use_attrs && !exists) { free(p8); g_last_error = 2; return 0; }
    bool dir = this_pc || (use_attrs ? (attrs & 0x10u) != 0 : S_ISDIR(st.st_mode));
    /* the last component, after either slash as PathFindFileName finds it */
    const char *base = p8;
    for (const char *q = p8; *q; q++)
        if ((*q == '\\' || *q == '/') && q[1]) base = q + 1;
    if (this_pc) base = "This PC";
    uint64_t result = 1;
    if (flags & RT_SHGFI_SYSICONINDEX) {
        /* the system image list's handle, small or large, and the item's index in it */
        uint64_t small = 0, large = 0;
        int32_t idx = rt_sys_image_index(host, exists, dir, base, &small, &large);
        if (idx < 0) { free(p8); return 0; }
        result = (flags & RT_SHGFI_SMALLICON) ? small : large;
        if (sfi) memcpy(sfi + 8, &idx, 4);
    }
    if (sfi) {
        if (flags & RT_SHGFI_ICON) {
            int s = (flags & RT_SHGFI_SMALLICON) ? rt_sys_metric(49) : rt_sys_metric(11);
            uint64_t hi = rt_shell_icon(host, exists, dir, base, s);
            int32_t zero = 0;
            memcpy(sfi, &hi, 8);
            if (!(flags & RT_SHGFI_SYSICONINDEX)) memcpy(sfi + 8, &zero, 4);
        }
        if (flags & RT_SHGFI_DISPLAYNAME) {
            char disp[1024];
            snprintf(disp, sizeof(disp), "%s", base);
#ifdef __APPLE__
            if (exists) {
                NSString *dn = [[NSFileManager defaultManager] displayNameAtPath:[NSString stringWithUTF8String:host]];
                if (dn) snprintf(disp, sizeof(disp), "%s", [dn UTF8String]);
            }
#endif
            uint16_t *w = rt_gui_a2w(disp, -1);
            if (wide) rt_gui_copy_w((uint16_t *)(sfi + 16), 260, w); else rt_gui_copy_a((char *)(sfi + 16), 260, w);
            free(w);
        }
        if (flags & RT_SHGFI_TYPENAME) {
            char type[256] = "";
#ifdef __APPLE__
            if (exists) {
                NSString *td = nil;
                [[NSURL fileURLWithPath:[NSString stringWithUTF8String:host]] getResourceValue:&td forKey:NSURLLocalizedTypeDescriptionKey error:nil];
                if (td) snprintf(type, sizeof(type), "%s", [td UTF8String]);
            }
#endif
            if (!type[0]) {
                const char *dot = strrchr(base, '.');
                if (this_pc) snprintf(type, sizeof(type), "System Folder");
                else if (dir) snprintf(type, sizeof(type), "File folder");
                else if (dot && dot[1]) {
                    char up[64]; size_t i;
                    for (i = 0; dot[1 + i] && i < sizeof(up) - 1; i++) up[i] = (char)toupper((unsigned char)dot[1 + i]);
                    up[i] = 0;
                    snprintf(type, sizeof(type), "%s File", up);
                } else snprintf(type, sizeof(type), "File");
            }
            uint16_t *w = rt_gui_a2w(type, -1);
            if (wide) rt_gui_copy_w((uint16_t *)(sfi + 536), 80, w); else rt_gui_copy_a((char *)(sfi + 276), 80, w);
            free(w);
        }
        if (flags & RT_SHGFI_ATTRIBUTES) {
            /* SFGAO_CANCOPY | CANMOVE | CANRENAME | CANDELETE | FILESYSTEM, FOLDER, HASSUBFOLDER, STREAM, READONLY, HIDDEN */
            uint32_t a = 0x1u | 0x2u | 0x10u | 0x20u | 0x40000000u;
            if (dir) a |= 0x20000000u | 0x80000000u; else a |= 0x00400000u;
            if (exists && access(host, W_OK) != 0) a |= 0x00040000u;
            if (base[0] == '.') a |= 0x00080000u;
            if (this_pc) a = RT_SFGAO_THIS_PC;
            memcpy(sfi + 12, &a, 4);
        }
    }
    free(p8);
    return result;
}

/* SHCreateDirectoryEx: the folder and the ones above it. Returns a Win32 error code. */
static int rt_sh_create_directory(uint64_t path_p, bool wide) {
    uint16_t *w = path_p ? rt_arg_wstr(path_p, wide) : NULL;
    if (!w) { g_last_error = 161; return 161; } /* ERROR_BAD_PATHNAME */
    char *p8 = rt_gui_w2a(w, -1), host[2048];
    free(w);
    bool absolute = (isalpha((unsigned char)p8[0]) && p8[1] == ':' && (p8[2] == '\\' || p8[2] == '/')) || (p8[0] == '\\' && p8[1] == '\\');
    if (!absolute) { free(p8); g_last_error = 161; return 161; }
    bool ok = rt_map_win_path(p8, host, sizeof(host));
    free(p8);
    if (!ok) return (int)g_last_error;
    struct stat st;
    if (stat(host, &st) == 0) { int e = S_ISDIR(st.st_mode) ? 183 : 80; g_last_error = (uint32_t)e; return e; } /* ALREADY_EXISTS, FILE_EXISTS */
    for (char *q = host + 1; *q; q++) if (*q == '/') { *q = 0; mkdir(host, 0777); *q = '/'; }
    if (mkdir(host, 0777) != 0) {
        int e = errno == EACCES || errno == EPERM ? 5 : errno == ENAMETOOLONG ? 206 : 3;
        g_last_error = (uint32_t)e;
        return e;
    }
    return 0;
}

/* SHOpenFolderAndSelectItems: Finder opens the folder, or the folder of the item and selects it. */
static uint32_t rt_sh_open_folder(const uint8_t *pidl, uint32_t n, const uint64_t *items) {
    uint16_t *folder = rt_pidl_dup_path(pidl);
    if (!folder) return RT_E_INVALIDARG_HR;
    if (rt_gui_headless()) { free(folder); return RT_E_FAIL_HR; } /* there is no Finder to show */
#ifdef __APPLE__
    @autoreleasepool {
        NSMutableArray<NSURL *> *urls = [NSMutableArray array];
        char host[2048];
        char *f8 = rt_gui_w2a(folder, -1);
        bool ok = rt_map_win_path(f8, host, sizeof(host));
        free(f8);
        NSString *fpath = ok ? [NSString stringWithUTF8String:host] : nil;
        for (uint32_t i = 0; i < n && items && fpath; i++) {
            uint16_t *w = rt_pidl_dup_path((const uint8_t *)(uintptr_t)items[i]);
            char *i8 = w ? rt_gui_w2a(w, -1) : NULL;
            char ih[2048];
            if (i8 && rt_map_win_path(i8, ih, sizeof(ih))) [urls addObject:[NSURL fileURLWithPath:[NSString stringWithUTF8String:ih]]];
            free(i8); free(w);
        }
        free(folder);
        if (!fpath) return RT_E_FAIL_HR;
        BOOL is_dir = NO;
        [[NSFileManager defaultManager] fileExistsAtPath:fpath isDirectory:&is_dir];
        if ([urls count]) [[NSWorkspace sharedWorkspace] activateFileViewerSelectingURLs:urls];
        else if (is_dir) [[NSWorkspace sharedWorkspace] openURL:[NSURL fileURLWithPath:fpath isDirectory:YES]];
        else [[NSWorkspace sharedWorkspace] activateFileViewerSelectingURLs:@[ [NSURL fileURLWithPath:fpath] ]];
        return RT_S_OK_HR;
    }
#else
    free(folder);
    (void)n; (void)items;
    return RT_E_FAIL_HR;
#endif
}

/* ---- icons in files ----
   ExtractIconEx(file, index, large[], small[], n): the file's icon groups (RT_GROUP_ICON) in
   resource order, from a module the program loaded or from a PE file on disk mapped for its
   resources while the call reads them (rt_data_image_load); an .ico file holds one icon. A
   negative index other than -1 is a resource ID. Windows' own DLLs (shell32.dll and so on)
   aren't on a Mac, so they have no icons here. */
/* The module the program loaded that `win` names, or 0. A path with a folder names that file, so
   a loaded module answers only for its own path; a bare name is looked up as LoadLibrary would. */
static uint64_t rt_icon_loaded_module(const char *win) {
    uint64_t h = strcasecmp(win, g_exe_path) == 0 ? g_image_base : rt_find_loaded_module(win), base;
    if (!h || !rt_module_base(h, &base)) return 0;
    char own[2048];
    if (strpbrk(win, "\\/") && !(rt_win_module_file_name_a(base, own, sizeof(own)) && strcasecmp(own, win) == 0)) return 0;
    return base;
}
/* One icon of group `index` (or resource ID -index) at the large or small size, or 0. */
static uint64_t rt_icon_extract_one(uint64_t mod, int index, bool small) {
    uint16_t id = 0, name[256];
    if (index < 0) id = (uint16_t)(-index);
    else if (!rt_resource_nth(mod, 14, index, &id, name, 256)) return 0;
    int cx = small ? rt_sys_metric(49) : rt_icon_metric(false, false); /* SM_CXSMICON, SM_CXICON */
    int cy = small ? rt_sys_metric(50) : rt_icon_metric(false, true);
    RtIcon *ic = rt_icon_load_group(mod, id ? NULL : name, id, false, cx, cy, true);
    return ic ? rt_icon_register(ic) : 0;
}
/* The icon of an .ico file's contents at the large or small size, or 0. */
static uint64_t rt_icon_extract_ico(const uint8_t *d, uint32_t n, bool small) {
    int cx = small ? rt_sys_metric(49) : rt_icon_metric(false, false);
    int cy = small ? rt_sys_metric(50) : rt_icon_metric(false, true);
    RtIcon *ic = rt_icon_file_image(d, n, false, cx, cy, true);
    return ic ? rt_icon_register(ic) : 0;
}
/* The count for index -1 with no arrays, else the icons extracted; UINT_MAX, with the error of
   opening it (ERROR_FILE_NOT_FOUND for a missing file), when the file can't be read. */
static uint32_t rt_extract_icon_ex(const char *win, int index, uint64_t *large, uint64_t *small, uint32_t n) {
    uint64_t mod = rt_icon_loaded_module(win);
    uint8_t *file = NULL;
    uint32_t fsz = 0;
    bool ico = false, data = false;
    if (!mod) {
        uint16_t *w = rt_gui_a2w(win, -1);
        uint32_t err = g_last_error;
        g_last_error = 2; /* ERROR_FILE_NOT_FOUND, also for a path that maps to no host file */
        file = rt_res_read_file(w, &fsz);
        free(w);
        if (!file) return UINT32_MAX;
        g_last_error = err;
        RtIconEntry e[1];
        ico = rt_icon_dir(file, fsz, true, false, e, 1) > 0;
        if (!ico) { mod = rt_data_image_load(file, fsz); data = mod != 0; free(file); file = NULL; }
    }
    uint32_t got = 0;
    if (index == -1 && !large && !small) got = ico ? 1 : mod ? (uint32_t)rt_resource_nth(mod, 14, -1, NULL, NULL, 0) : 0;
    else for (uint32_t i = 0; i < n; i++) {
        int k = index < 0 ? index : index + (int)i;
        uint64_t l = 0, s = 0;
        if (ico) {
            if (k == 0 && large) l = rt_icon_extract_ico(file, fsz, false);
            if (k == 0 && small) s = rt_icon_extract_ico(file, fsz, true);
        } else if (mod) {
            if (large) l = rt_icon_extract_one(mod, k, false);
            if (small) s = rt_icon_extract_one(mod, k, true);
        }
        if (large) large[i] = l;
        if (small) small[i] = s;
        if (l || s) got++;
        if (index < 0) break;
    }
    if (data) rt_data_image_free(mod);
    free(file);
    return got;
}

/* ---- the lowerings ---- */
/* ExtractIconEx(lpszFile, nIconIndex, phiconLarge, phiconSmall, nIcons) */
RT_GUI_API(rt_api_extract_icon_ex_w) {
    char *f = GP(0) ? rt_gui_w2a((const uint16_t *)GP(0), -1) : NULL;
    GRET(f ? rt_extract_icon_ex(f, GI(1), (uint64_t *)GP(2), (uint64_t *)GP(3), GU(4)) : 0);
    free(f);
}
RT_GUI_API(rt_api_extract_icon_ex_a) {
    GRET(GP(0) ? rt_extract_icon_ex((const char *)GP(0), GI(1), (uint64_t *)GP(2), (uint64_t *)GP(3), GU(4)) : 0);
}
/* ExtractIcon(hInst, lpszExeFileName, nIconIndex): the large icon, the count for -1, and NULL
   when the file has no such icon (or isn't a module, PE file or .ico file, or is missing). */
static uint64_t rt_extract_icon(const char *f, int index) {
    if (index == -1) { uint32_t k = rt_extract_icon_ex(f, -1, NULL, NULL, 0); return k == UINT32_MAX ? 0 : k; }
    uint64_t h = 0;
    rt_extract_icon_ex(f, index, &h, NULL, 1);
    return h;
}
RT_GUI_API(rt_api_extract_icon_w) {
    char *f = GP(1) ? rt_gui_w2a((const uint16_t *)GP(1), -1) : NULL;
    GRET(f ? rt_extract_icon(f, GI(2)) : 0);
    free(f);
}
RT_GUI_API(rt_api_extract_icon_a) { GRET(GP(1) ? rt_extract_icon((const char *)GP(1), GI(2)) : 0); }
RT_GUI_API(rt_api_sh_get_folder_path_a) { GRET(rt_sh_get_folder_path(GI(1), GP(4), false)); }
RT_GUI_API(rt_api_sh_get_folder_path_w) { GRET(rt_sh_get_folder_path(GI(1), GP(4), true)); }
/* SHGetSpecialFolderPath(hwnd, path, csidl, fCreate) */
RT_GUI_API(rt_api_sh_get_special_folder_path_a) { GRET(rt_sh_get_folder_path(GI(2) | (GI(3) ? 0x8000 : 0), GP(1), false) == RT_S_OK_HR); }
RT_GUI_API(rt_api_sh_get_special_folder_path_w) { GRET(rt_sh_get_folder_path(GI(2) | (GI(3) ? 0x8000 : 0), GP(1), true) == RT_S_OK_HR); }
/* SHGetKnownFolderPath(rfid, flags, token, PWSTR *): the string comes from CoTaskMemAlloc's heap. */
RT_GUI_API(rt_api_sh_get_known_folder_path) {
    uint64_t *out = GP(3);
    if (!out) { GRET(RT_E_INVALIDARG_HR); return; }
    *out = 0;
    const RtFolder *f = rt_folder_by_guid(GP(0));
    if (!f) { GRET(RT_E_INVALIDARG_HR); return; }
    uint32_t flags = GU(1);
    char win[2048];
    uint32_t hr = rt_folder_path(f, (flags & 0x8000u) != 0, win, sizeof(win)); /* KF_FLAG_CREATE */
    if (hr == RT_S_FALSE_HR && !(flags & 0x4000u)) hr = RT_HR_FILE_NOT_FOUND; /* without KF_FLAG_DONT_VERIFY */
    else if (hr == RT_S_FALSE_HR) hr = RT_S_OK_HR;
    if (hr) { GRET(hr); return; }
    uint16_t *w = rt_gui_a2w(win, -1);
    size_t n = rt_wcslen16(w);
    uint16_t *r = (uint16_t *)(uintptr_t)rt_win_heap_alloc(0, (n + 1) * 2);
    if (!r) { free(w); GRET(RT_E_OUTOFMEMORY_HR); return; }
    memcpy(r, w, (n + 1) * 2);
    free(w);
    *out = (uint64_t)(uintptr_t)r;
    GRET(RT_S_OK_HR);
}
/* SHGetSpecialFolderLocation(hwnd, csidl, PIDL *) and SHGetFolderLocation(hwnd, csidl, token, 0, PIDL *) */
static uint32_t rt_sh_folder_location(int csidl, uint64_t *out) {
    if (!out) return RT_E_INVALIDARG_HR;
    *out = 0;
    if ((csidl & 0xFF) == 0) { /* CSIDL_DESKTOP: the namespace root, the empty item ID list */
        uint8_t *root = (uint8_t *)(uintptr_t)rt_win_heap_alloc(8, 2);
        *out = (uint64_t)(uintptr_t)root;
        return root ? RT_S_OK_HR : RT_E_OUTOFMEMORY_HR;
    }
    if ((csidl & 0xFF) == 0x11) { /* CSIDL_DRIVES */
        *out = rt_pidl_from_win(k_this_pc);
        return *out ? RT_S_OK_HR : RT_E_OUTOFMEMORY_HR;
    }
    const RtFolder *f = rt_folder_by_csidl(csidl & 0xFF);
    if (!f) return RT_E_INVALIDARG_HR;
    char win[2048];
    uint32_t hr = rt_folder_path(f, (csidl & 0x8000) != 0, win, sizeof(win));
    if (hr == RT_S_FALSE_HR) return RT_HR_FILE_NOT_FOUND;
    if (hr) return hr;
    uint16_t *w = rt_gui_a2w(win, -1);
    *out = rt_pidl_from_win(w);
    free(w);
    return *out ? RT_S_OK_HR : RT_E_OUTOFMEMORY_HR;
}
RT_GUI_API(rt_api_sh_get_special_folder_location) { GRET(rt_sh_folder_location(GI(1), GP(2))); }
RT_GUI_API(rt_api_sh_get_folder_location) { GRET(rt_sh_folder_location(GI(1), GP(4))); }
/* SHGetPathFromIDList(pidl, path[MAX_PATH]) */
static bool rt_sh_path_from_pidl(const uint8_t *pidl, void *out, bool wide) {
    if (!out) return false;
    if (wide) *(uint16_t *)out = 0; else *(char *)out = 0;
    uint16_t *w = rt_pidl_dup_path(pidl);
    if (!w) return false;
    if (rt_w_is_this_pc(w)) { free(w); return false; } /* a virtual folder */
    bool fits = rt_wcslen16(w) < 260;
    if (fits) { if (wide) rt_gui_copy_w((uint16_t *)out, 260, w); else rt_gui_copy_a((char *)out, 260, w); }
    free(w);
    return fits;
}
RT_GUI_API(rt_api_sh_get_path_from_id_list_a) { GRET(rt_sh_path_from_pidl(GP(0), GP(1), false)); }
RT_GUI_API(rt_api_sh_get_path_from_id_list_w) { GRET(rt_sh_path_from_pidl(GP(0), GP(1), true)); }
RT_GUI_API(rt_api_il_free) { if (GP(0)) rt_win_heap_free(GP(0)); }
RT_GUI_API(rt_api_sh_get_malloc) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    if (!GP(0)) { GRET(RT_E_INVALIDARG_HR); return; }
    pthread_once(&once, rt_shmalloc_init);
    uint64_t obj = (uint64_t)(uintptr_t)&g_shmalloc_obj;
    memcpy(GP(0), &obj, 8);
    GRET(RT_S_OK_HR);
}
/* SHParseDisplayName(name, bindctx, PIDL *, sfgaoIn, sfgaoOut *): file system paths and This PC. */
RT_GUI_API(rt_api_sh_parse_display_name) {
    uint64_t *out = GP(2);
    if (out) *out = 0;
    if (GP(4)) { uint32_t z = 0; memcpy(GP(4), &z, 4); }
    const uint16_t *name = GP(0);
    if (!name || !out) { GRET(RT_E_INVALIDARG_HR); return; }
    if (rt_w_is_this_pc(name)) {
        uint32_t a = GU(3), hr = rt_parse_this_pc(out, &a);
        if (!hr && GP(4)) memcpy(GP(4), &a, 4);
        GRET(hr);
        return;
    }
    char *n8 = rt_gui_w2a(name, -1), host[2048];
    bool ok = rt_map_win_path(n8, host, sizeof(host));
    free(n8);
    struct stat st;
    if (!ok || stat(host, &st) != 0) { GRET(RT_HR_FILE_NOT_FOUND); return; }
    *out = rt_pidl_from_host(host);
    if (GP(4)) {
        uint32_t a = 0x40000000u | (S_ISDIR(st.st_mode) ? 0x20000000u : 0x00400000u);
        a &= GU(3);
        memcpy(GP(4), &a, 4);
    }
    GRET(*out ? RT_S_OK_HR : RT_E_OUTOFMEMORY_HR);
}
RT_GUI_API(rt_api_sh_open_folder_and_select_items) { GRET(rt_sh_open_folder(GP(0), GU(1), GP(2))); }
RT_GUI_API(rt_api_sh_browse_for_folder_a) { GRET(rt_sh_browse_for_folder(GP(0), false)); }
RT_GUI_API(rt_api_sh_browse_for_folder_w) { GRET(rt_sh_browse_for_folder(GP(0), true)); }
RT_GUI_API(rt_api_sh_get_file_info_a) { GRET(rt_sh_get_file_info(GA(0), GU(1), GP(2), GU(3), GU(4), false)); }
RT_GUI_API(rt_api_sh_get_file_info_w) { GRET(rt_sh_get_file_info(GA(0), GU(1), GP(2), GU(3), GU(4), true)); }
RT_GUI_API(rt_api_sh_create_directory_ex_a) { GRETI(rt_sh_create_directory(GA(1), false)); }
/* SHCreateDirectory (ordinal 165) has the same first two arguments. */
RT_GUI_API(rt_api_sh_create_directory_ex_w) { GRETI(rt_sh_create_directory(GA(1), true)); }
/* SHAddToRecentDocs(flags, pv): SHARD_PIDL 1, SHARD_PATHA 2, SHARD_PATHW 3 go to the Open
   Recent list AppKit keeps for the app. */
RT_GUI_API(rt_api_sh_add_to_recent_docs) {
    uint32_t flags = GU(0);
    uint16_t *w = NULL;
    if (GA(1)) {
        if (flags == 1) w = rt_pidl_dup_path(GP(1));
        else if (flags == 2 || flags == 3) w = rt_arg_wstr(GA(1), flags == 3);
    }
#ifdef __APPLE__
    if (rt_platform_active()) {
        char host[2048] = "";
        if (w) { char *a = rt_gui_w2a(w, -1); if (!rt_map_win_path(a, host, sizeof(host))) host[0] = 0; free(a); }
        bool clear = !GA(1);
        NSString *path = host[0] ? [NSString stringWithUTF8String:host] : nil;
        dispatch_async(dispatch_get_main_queue(), ^{
            NSDocumentController *dc = [NSDocumentController sharedDocumentController];
            if (clear) [dc clearRecentDocuments:nil];
            else if (path) [dc noteNewRecentDocumentURL:[NSURL fileURLWithPath:path]];
        });
    }
#endif
    free(w);
}
/* SHChangeNotify: Finder watches the file system itself, so there is nothing to tell it. */
RT_GUI_API(rt_api_sh_change_notify) {}
/* SHAppBarMessage: there is no taskbar or app bar to query or join. */
RT_GUI_API(rt_api_sh_app_bar_message) { GRET(0); }
/* ---- Shell_NotifyIcon: notification-area icons as menu bar status items ----
   Each icon is an NSStatusItem showing the icon's image and tip. A click posts the icon's
   callback message to its window the way Explorer does: wParam = uID and lParam = the mouse
   message before NOTIFYICON_VERSION_4, lParam = MAKELONG(message, uID) and wParam = the cursor's
   screen point from version 4 on, with WM_CONTEXTMENU after a right click from version 3.
   shortcut: balloon notifications (NIF_INFO) are accepted but not shown; route them to
   UNUserNotificationCenter if an app depends on them */
typedef struct {
    bool used;
    uint64_t hwnd;
    uint32_t uid, cbmsg, version;
    uint8_t guid[16];
    bool has_guid, hidden;
    uint64_t hicon;
    uint16_t tip[128];
    void *item;                /* NSStatusItem, retained */
} RtTrayIcon;
#define RT_MAX_TRAY 32
static RtTrayIcon g_tray[RT_MAX_TRAY];
static pthread_mutex_t g_tray_mu = PTHREAD_MUTEX_INITIALIZER;

static void rt_tray_click(int slot, bool right) {
    pthread_mutex_lock(&g_tray_mu);
    RtTrayIcon t = g_tray[slot];
    pthread_mutex_unlock(&g_tray_mu);
    if (!t.used || !t.cbmsg) return;
    uint32_t msgs[3] = { right ? WM_RBUTTONDOWN : WM_LBUTTONDOWN, right ? WM_RBUTTONUP : WM_LBUTTONUP, WM_CONTEXTMENU };
    int n = right && t.version >= 3 ? 3 : 2;
    for (int i = 0; i < n; i++) {
        if (t.version >= 4) rt_msg_post(t.hwnd, t.cbmsg, RT_MAKELONG(g_cursor_x, g_cursor_y), RT_MAKELONG(msgs[i], t.uid));
        else rt_msg_post(t.hwnd, t.cbmsg, t.uid, msgs[i]);
    }
}

#ifdef __APPLE__
@interface RtTrayTarget : NSObject
@property (nonatomic, assign) int slot;
@end
@implementation RtTrayTarget
- (void)clicked:(id)sender {
    (void)sender;
    NSEvent *e = [NSApp currentEvent];
    bool right = e && ([e type] == NSEventTypeRightMouseUp || [e type] == NSEventTypeRightMouseDown || ([e modifierFlags] & NSEventModifierFlagControl));
    rt_tray_click(self.slot, right);
}
@end
static RtTrayTarget *g_tray_targets[RT_MAX_TRAY];

/* Show slot's current image, tip and visibility (main thread). */
static void rt_tray_sync(int slot) {
    pthread_mutex_lock(&g_tray_mu);
    RtTrayIcon t = g_tray[slot];
    pthread_mutex_unlock(&g_tray_mu);
    void (^doit)(void) = ^{
        @autoreleasepool {
            NSStatusItem *it = t.item ? (__bridge NSStatusItem *)t.item : nil;
            if (!t.used) {
                if (it) [[NSStatusBar systemStatusBar] removeStatusItem:it];
                g_tray_targets[slot] = nil;
                return;
            }
            if (!it) return;
            NSImage *im = nil;
            rt_icon_lock();
            RtIcon *ic = t.hicon ? rt_icon_lookup(t.hicon) : NULL;
            if (ic) im = rt_icon_nsimage(ic);
            rt_icon_unlock();
            if (im) [im setSize:NSMakeSize(18, 18)];
            [[it button] setImage:im];
            [[it button] setTitle:im ? @"" : @"●"];
            [[it button] setToolTip:[NSString stringWithCharacters:(const unichar *)t.tip length:rt_wcslen16(t.tip)]];
            [it setVisible:!t.hidden];
        }
    };
    if ([NSThread isMainThread]) doit(); else dispatch_async(dispatch_get_main_queue(), doit);
}
#endif

static int rt_tray_find(uint64_t hwnd, uint32_t uid, const uint8_t *guid) {
    for (int i = 0; i < RT_MAX_TRAY; i++) {
        if (!g_tray[i].used) continue;
        if (guid ? (g_tray[i].has_guid && memcmp(g_tray[i].guid, guid, 16) == 0) : (g_tray[i].hwnd == hwnd && g_tray[i].uid == uid)) return i;
    }
    return -1;
}

/* Shell_NotifyIcon(message, NOTIFYICONDATA *). The A and W forms differ in the tip's width,
   which moves the fields after it. */
static bool rt_shell_notify_icon(uint32_t op, const uint8_t *nid, bool wide) {
    if (!nid) { g_last_error = 87; return false; }
    uint64_t hwnd; uint32_t uid, flags, cbmsg; uint64_t hicon;
    memcpy(&hwnd, nid + 8, 8); memcpy(&uid, nid + 16, 4); memcpy(&flags, nid + 20, 4); memcpy(&cbmsg, nid + 24, 4); memcpy(&hicon, nid + 32, 8);
    uint32_t cb; memcpy(&cb, nid, 4);
    size_t state_off = wide ? 296 : 168, version_off = wide ? 816 : 432, guid_off = wide ? 952 : 504;
    const uint8_t *guid = ((flags & 0x20u) && cb >= guid_off + 16) ? nid + guid_off : NULL; /* NIF_GUID */
    pthread_mutex_lock(&g_tray_mu);
    int i = rt_tray_find(hwnd, uid, guid);
    bool ok = true;
    if (op == 0) { /* NIM_ADD */
        if (i >= 0 || (!guid && !rt_wnd(hwnd))) ok = false;
        else {
            for (i = 0; i < RT_MAX_TRAY && g_tray[i].used; i++) {}
            if (i == RT_MAX_TRAY) ok = false;
            else {
                memset(&g_tray[i], 0, sizeof(g_tray[i]));
                g_tray[i].used = true; g_tray[i].hwnd = hwnd; g_tray[i].uid = uid;
                if (guid) { memcpy(g_tray[i].guid, guid, 16); g_tray[i].has_guid = true; }
            }
        }
    } else if (op == 1 || op == 2 || op == 3 || op == 4) { /* NIM_MODIFY, NIM_DELETE, NIM_SETFOCUS, NIM_SETVERSION */
        ok = i >= 0;
    } else {
        ok = false;
    }
    if (ok && (op == 0 || op == 1)) {
        RtTrayIcon *t = &g_tray[i];
        if (flags & 1u) t->cbmsg = cbmsg;          /* NIF_MESSAGE */
        if (flags & 2u) t->hicon = hicon;          /* NIF_ICON */
        if (flags & 4u) {                          /* NIF_TIP */
            /* szTip holds 64 characters in the first layout and 128 from version 2, which ends at state_off */
            int cap = cb >= state_off ? 127 : 63, n = 0;
            if (wide) { const uint16_t *tw = (const uint16_t *)(nid + 40); while (n < cap && tw[n]) n++; }
            uint16_t *w = wide ? rt_gui_wdup((const uint16_t *)(nid + 40), n) : rt_gui_a2w((const char *)(nid + 40), (int)strnlen((const char *)(nid + 40), (size_t)cap));
            rt_gui_copy_w(t->tip, 128, w);
            free(w);
        }
        if (flags & 8u) {                          /* NIF_STATE: NIS_HIDDEN under dwStateMask */
            uint32_t st, mask; memcpy(&st, nid + state_off, 4); memcpy(&mask, nid + state_off + 4, 4);
            if (mask & 1u) t->hidden = (st & 1u) != 0;
        }
    }
    if (ok && op == 4) {
        uint32_t v; memcpy(&v, nid + version_off, 4);
        if (v > 4) ok = false; else g_tray[i].version = v;
    }
    if (ok && op == 2) g_tray[i].used = false;
    pthread_mutex_unlock(&g_tray_mu);
    if (!ok) { g_last_error = 87; return false; }
#ifdef __APPLE__
    if (!rt_gui_headless() && (op == 0 || op == 1 || op == 2)) {
        int slot = i;
        if (op == 0) {
            void (^make)(void) = ^{
                rt_nsapp_ensure();
                NSStatusItem *it = [[NSStatusBar systemStatusBar] statusItemWithLength:NSSquareStatusItemLength];
                RtTrayTarget *tg = [[RtTrayTarget alloc] init];
                tg.slot = slot;
                g_tray_targets[slot] = tg;
                [[it button] setTarget:tg];
                [[it button] setAction:@selector(clicked:)];
                [[it button] sendActionOn:NSEventMaskLeftMouseUp | NSEventMaskRightMouseUp];
                pthread_mutex_lock(&g_tray_mu);
                g_tray[slot].item = (__bridge_retained void *)it;
                pthread_mutex_unlock(&g_tray_mu);
            };
            if ([NSThread isMainThread]) make(); else dispatch_sync(dispatch_get_main_queue(), make);
        }
        rt_tray_sync(slot);
        if (op == 2) {
            pthread_mutex_lock(&g_tray_mu);
            void *it = g_tray[slot].item;
            g_tray[slot].item = NULL;
            pthread_mutex_unlock(&g_tray_mu);
            if (it) dispatch_async(dispatch_get_main_queue(), ^{ CFRelease(it); });
        }
    }
#endif
    return true;
}
RT_GUI_API(rt_api_shell_notify_icon_a) { GRET(rt_shell_notify_icon(GU(0), GP(1), false)); }
RT_GUI_API(rt_api_shell_notify_icon_w) { GRET(rt_shell_notify_icon(GU(0), GP(1), true)); }
RT_GUI_API(rt_api_drag_accept_files) { rt_drag_accept_files(GA(0), GI(1) != 0); }
RT_GUI_API(rt_api_drag_query_file_a) { GRET(rt_drag_query_file(GA(0), GU(1), GP(2), GU(3), false)); }
RT_GUI_API(rt_api_drag_query_file_w) { GRET(rt_drag_query_file(GA(0), GU(1), GP(2), GU(3), true)); }
/* DragQueryPoint(hdrop, POINT *): TRUE when the drop was in the client area. */
RT_GUI_API(rt_api_drag_query_point) {
    const uint8_t *p = (const uint8_t *)rt_gui_global_lock(GA(0), NULL);
    if (!p || !GP(1)) { GRET(0); return; }
    memcpy(GP(1), p + 4, 8);
    int32_t nc; memcpy(&nc, p + 12, 4);
    GRET(!nc);
}
RT_GUI_API(rt_api_drag_finish) { rt_gui_global_free(GA(0)); }

/* ---- the process's AppUserModelID ----
   SetCurrentProcessExplicitAppUserModelID keeps the ID, and GetCurrent... returns a
   CoTaskMemAlloc'd copy (E_FAIL before one is set, as on Windows). */
static uint16_t *g_app_user_model_id;
static uint32_t rt_set_app_user_model_id(const uint16_t *id) {
    if (!id || !id[0] || rt_wcslen16(id) > 128) return RT_E_INVALIDARG_HR;
    uint16_t *copy = rt_gui_wdup(id, -1);
    if (!copy) return RT_E_OUTOFMEMORY_HR;
    rt_wnd_lock();
    uint16_t *old = g_app_user_model_id;
    g_app_user_model_id = copy;
    rt_wnd_unlock();
    free(old);
    return RT_S_OK_HR;
}
static uint32_t rt_get_app_user_model_id(uint64_t *out) {
    if (!out) return RT_E_INVALIDARG_HR;
    *out = 0;
    rt_wnd_lock();
    uint32_t hr = RT_E_FAIL_HR;
    if (g_app_user_model_id) {
        size_t n = rt_wcslen16(g_app_user_model_id);
        uint16_t *r = (uint16_t *)(uintptr_t)rt_win_heap_alloc(0, (n + 1) * 2);
        if (r) { memcpy(r, g_app_user_model_id, (n + 1) * 2); *out = (uint64_t)(uintptr_t)r; hr = RT_S_OK_HR; }
        else hr = RT_E_OUTOFMEMORY_HR;
    }
    rt_wnd_unlock();
    return hr;
}

RT_GUI_API(rt_api_set_current_process_explicit_app_user_model_id) { GRET(rt_set_app_user_model_id((const uint16_t *)GP(0))); }
RT_GUI_API(rt_api_get_current_process_explicit_app_user_model_id) { GRET(rt_get_app_user_model_id((uint64_t *)GP(0))); }
/* SHGetPropertyStoreForWindow(hwnd, riid, ppv): the taskbar reads a window's relaunch and
   grouping properties from this store. The Dock has no such properties, so there is no store. */
RT_GUI_API(rt_api_sh_get_property_store_for_window) {
    if (GP(2)) memset(GP(2), 0, 8);
    GRET(rt_wnd(GA(0)) ? RT_E_NOINTERFACE_HR : RT_E_INVALIDARG_HR);
}
