/* ============================ shell32 and shlwapi: the folder namespace, file operations, associations ============================
   SHGetDesktopFolder hands out an IShellFolder over the Mac file system. Folders and items are
   native COM objects whose methods are native entry points. Item IDs are the PIDLs of shell.c:
   every item holds its full Windows path, so a child ID that an app joins to its folder's ID
   still names the right file (the last item wins). EnumObjects lists a folder once, when it is
   called, as Explorer's own enumerators do.

   SHFileOperation copies, moves, renames and deletes with the POSIX calls; FOF_ALLOWUNDO sends
   deleted items to the Trash. In tests, ROSETTOST_TEST_TRASH_DIR names a folder that stands in
   for the Trash. Confirmations that Windows would ask (replacing a file, deleting for good) use
   the GUI MessageBox unless FOF_NOCONFIRMATION is set.

   AssocQueryString answers from Launch Services: the app the Mac opens a file type with, its
   name, the type's description and MIME type. */

#if defined(__APPLE__) && defined(__OBJC__)
#include <copyfile.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#endif

#define RT_E_NOTIMPL_HR 0x80004001u
#define RT_E_POINTER_HR 0x80004003u
#define RT_MK_E_NOOBJECT_HR 0x800401E5u
#define RT_HR_FROM_WIN32(e) ((uint32_t)(e) ? (0x80070000u | ((uint32_t)(e) & 0xFFFFu)) : 0u)

/* {XXXXXXXX-0000-0000-C000-000000000046}: the IIDs of OLE's own interfaces. */
static bool rt_iid_ole(const uint8_t *iid, uint32_t d1) {
    static const uint8_t tail[8] = { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 };
    return iid && rd32((uint64_t)(uintptr_t)iid) == d1 && rd16((uint64_t)(uintptr_t)(iid + 4)) == 0 &&
           rd16((uint64_t)(uintptr_t)(iid + 6)) == 0 && memcmp(iid + 8, tail, 8) == 0;
}
static bool rt_guid_is(const uint8_t *g, uint32_t d1, uint16_t d2, uint16_t d3, const uint8_t d4[8]) {
    return g && rd32((uint64_t)(uintptr_t)g) == d1 && rd16((uint64_t)(uintptr_t)(g + 4)) == d2 &&
           rd16((uint64_t)(uintptr_t)(g + 6)) == d3 && memcmp(g + 8, d4, 8) == 0;
}
static void rt_com_out(void *pp, uint64_t v) { if (pp) memcpy(pp, &v, 8); }
static void rt_com_vtbl(uint64_t *vtbl, const RtGuiNativeFn *fns, int n) { for (int i = 0; i < n; i++) vtbl[i] = rt_gui_native_addr(fns[i]); }

/* A CoTaskMemAlloc copy of `w`, or 0. */
static uint64_t rt_co_wstr(const uint16_t *w) {
    size_t n = rt_wcslen16(w);
    uint16_t *r = (uint16_t *)(uintptr_t)rt_win_heap_alloc(0, (n + 1) * 2);
    if (r) memcpy(r, w, (n + 1) * 2);
    return (uint64_t)(uintptr_t)r;
}

/* The host path of a Windows path given in UTF-16. */
static bool rt_w_host_path(const uint16_t *win, char *host, size_t cap) {
    if (!win) return false;
    char *a = rt_gui_w2a(win, -1);
    bool ok = rt_map_win_path(a, host, cap);
    free(a);
    return ok;
}

/* The name part of a Windows path ("C:\a\b.txt" -> "b.txt"; the root keeps "C:\"). */
static const uint16_t *rt_w_leaf(const uint16_t *w) {
    const uint16_t *leaf = w;
    for (const uint16_t *p = w; *p; p++) if ((*p == '\\' || *p == '/') && p[1]) leaf = p + 1;
    return leaf;
}

/* SFGAO_* of the item at a host path, or 0 when it does not exist. */
static uint32_t rt_sfgao_of(const char *host) {
    struct stat lst, st;
    if (lstat(host, &lst) != 0) return 0;
    bool have = S_ISLNK(lst.st_mode) ? stat(host, &st) == 0 : (st = lst, true);
    const char *base = strrchr(host, '/');
    uint32_t fa = rt_attrs_from_stat(base ? base + 1 : host, &lst, have ? &st : NULL);
    uint32_t a = 0x40000000u | 0x1u | 0x2u | 0x10u | 0x20u | 0x40u; /* FILESYSTEM, CANCOPY, CANMOVE, CANRENAME, CANDELETE, HASPROPSHEET */
    if (have && S_ISDIR(st.st_mode)) a |= 0x20000000u | 0x10000000u | 0x80000000u | 0x100u; /* FOLDER, FILESYSANCESTOR, HASSUBFOLDER, DROPTARGET */
    else a |= 0x00400000u;                                               /* SFGAO_STREAM */
    if (S_ISLNK(lst.st_mode)) a |= 0x00010000u;                           /* SFGAO_LINK */
    if (fa & 0x2u) a |= 0x00080000u;                                      /* SFGAO_HIDDEN */
    if (fa & 0x1u) a |= 0x00040000u;                                      /* SFGAO_READONLY */
    return a;
}

/* ---- IShellFolder ---- */
typedef struct {
    uint64_t vtbl;
    uint32_t refs;
    uint16_t *path; /* Windows path; NULL for the desktop, the root of the namespace */
} RtShFolder;
typedef struct {
    uint64_t vtbl;
    uint32_t refs;
    uint16_t **paths;
    int n, pos;
} RtShEnum;

static uint64_t g_shfolder_vtbl[20], g_shenum_vtbl[7];
/* IShellFolder2 {93F2F68C-1D1B-11D3-A30E-00C04F79ABD1}: the same object, with the column and
   search methods after IShellFolder's. */
static const uint8_t k_iid_shfolder2_d4[8] = { 0xA3, 0x0E, 0x00, 0xC0, 0x4F, 0x79, 0xAB, 0xD1 };
static bool rt_iid_shell_folder(const uint8_t *iid) {
    return rt_iid_ole(iid, 0) || rt_iid_ole(iid, 0x000214E6u) || rt_guid_is(iid, 0x93F2F68Cu, 0x1D1B, 0x11D3, k_iid_shfolder2_d4);
}
static uint64_t rt_shfolder_new(const uint16_t *path);

/* The Windows path an item ID names relative to folder `f`: PIDLs hold full paths, and the empty
   list names the folder itself. */
static uint16_t *rt_shfolder_item_path(RtShFolder *f, const uint8_t *pidl) {
    if (pidl && rd16((uint64_t)(uintptr_t)pidl) == 0 && f && f->path) return rt_gui_wdup(f->path, -1);
    return rt_pidl_dup_path(pidl);
}

RT_GUI_API(rt_shfolder_query_interface) {
    const uint8_t *iid = GP(1);
    bool ok = rt_iid_shell_folder(iid);
    if (ok) __atomic_add_fetch(&((RtShFolder *)GP(0))->refs, 1, __ATOMIC_SEQ_CST);
    rt_com_out(GP(2), ok ? GA(0) : 0);
    GRET(ok ? RT_S_OK_HR : RT_E_NOINTERFACE_HR);
}
RT_GUI_API(rt_shfolder_add_ref) { GRET(__atomic_add_fetch(&((RtShFolder *)GP(0))->refs, 1, __ATOMIC_SEQ_CST)); }
RT_GUI_API(rt_shfolder_release) {
    RtShFolder *f = GP(0);
    uint32_t r = __atomic_sub_fetch(&f->refs, 1, __ATOMIC_SEQ_CST);
    if (r == 0) { free(f->path); free(f); }
    GRET(r);
}
/* ParseDisplayName(hwnd, pbc, name, pchEaten, ppidl, pdwAttributes): a path, absolute from the
   desktop and relative to the folder otherwise. */
RT_GUI_API(rt_shfolder_parse_display_name) {
    RtShFolder *f = GP(0);
    const uint16_t *name = GP(3);
    uint64_t *out = GP(5);
    uint32_t *attrs = GP(6);
    if (out) *out = 0;
    if (!name || !out) { GRET(RT_E_INVALIDARG_HR); return; }
    size_t nl = rt_wcslen16(name);
    if (!f->path && rt_w_is_this_pc(name)) {
        uint32_t hr = rt_parse_this_pc(out, attrs);
        if (!hr && GP(4)) { uint32_t eaten = (uint32_t)nl; memcpy(GP(4), &eaten, 4); }
        GRET(hr);
        return;
    }
    uint16_t *full;
    bool absolute = (nl >= 2 && name[1] == ':') || (nl >= 2 && name[0] == '\\' && name[1] == '\\');
    if (absolute || !f->path) full = rt_gui_wdup(name, -1);
    else {
        size_t pl = rt_wcslen16(f->path);
        full = (uint16_t *)rt_gui_xalloc((pl + nl + 2) * 2);
        memcpy(full, f->path, pl * 2);
        size_t k = pl;
        if (k && full[k - 1] != '\\') full[k++] = '\\';
        memcpy(full + k, name, nl * 2);
        full[k + nl] = 0;
    }
    char host[2048];
    bool ok = rt_w_host_path(full, host, sizeof(host));
    free(full);
    struct stat st;
    if (!ok || stat(host, &st) != 0) { GRET(RT_HR_FILE_NOT_FOUND); return; }
    *out = rt_pidl_from_host(host);
    if (!*out) { GRET(RT_E_OUTOFMEMORY_HR); return; }
    if (GP(4)) { uint32_t eaten = (uint32_t)nl; memcpy(GP(4), &eaten, 4); }
    if (attrs) *attrs &= rt_sfgao_of(host);
    GRET(RT_S_OK_HR);
}
/* EnumObjects(hwnd, grfFlags, ppenum): SHCONTF_FOLDERS 0x20, NONFOLDERS 0x40, INCLUDEHIDDEN 0x80. */
RT_GUI_API(rt_shfolder_enum_objects) {
    RtShFolder *f = GP(0);
    uint32_t flags = GU(2);
    uint64_t *out = GP(3);
    if (!out) { GRET(RT_E_INVALIDARG_HR); return; }
    *out = 0;
    if (rt_w_is_this_pc(f->path)) {
        /* the drive roots GetLogicalDrives reports: C: only */
        RtShEnum *pe = (RtShEnum *)rt_gui_xalloc(sizeof(RtShEnum));
        pe->vtbl = (uint64_t)(uintptr_t)g_shenum_vtbl;
        pe->refs = 1;
        if (flags & 0x20u) {
            pe->paths = (uint16_t **)rt_gui_xalloc(sizeof(uint16_t *));
            pe->paths[pe->n++] = rt_gui_wdup((const uint16_t *)u"C:\\", -1);
        }
        *out = (uint64_t)(uintptr_t)pe;
        GRET(RT_S_OK_HR);
        return;
    }
    char host[2048];
    DIR *d = NULL;
    if (f->path) {
        if (!rt_w_host_path(f->path, host, sizeof(host))) { GRET(RT_HR_FILE_NOT_FOUND); return; }
        d = opendir(host);
        if (!d) { GRET(RT_HR_FROM_WIN32(errno == ENOENT ? 3 : rt_errno_to_win32(errno))); return; }
    } else {
        /* the desktop: This PC, then what the Desktop folder holds when the Mac has one */
        char desk[2048];
        if (rt_folder_path(&k_folders[0], false, desk, sizeof(desk)) <= RT_S_FALSE_HR && rt_map_win_path(desk, host, sizeof(host))) d = opendir(host);
    }
    RtShEnum *e = (RtShEnum *)rt_gui_xalloc(sizeof(RtShEnum));
    e->vtbl = (uint64_t)(uintptr_t)g_shenum_vtbl;
    e->refs = 1;
    int cap = 0;
    if (!f->path && (flags & 0x20u)) {
        cap = 32;
        e->paths = (uint16_t **)rt_gui_xalloc((size_t)cap * sizeof(uint16_t *));
        e->paths[e->n++] = rt_gui_wdup(k_this_pc, -1);
    }
    struct dirent *de;
    while (d && (de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char full[4096];
        snprintf(full, sizeof(full), "%s%s%s", host, host[strlen(host) - 1] == '/' ? "" : "/", de->d_name);
        uint32_t a = rt_sfgao_of(full);
        if (!a) continue;
        bool folder = (a & 0x20000000u) != 0;
        if (folder ? !(flags & 0x20u) : !(flags & 0x40u)) continue;
        if ((a & 0x00080000u) && !(flags & 0x80u)) continue;
        char win[4096];
        if (!rt_host_to_win_path(full, win, sizeof(win))) continue;
        if (e->n == cap) {
            cap = cap ? cap * 2 : 32;
            uint16_t **np = (uint16_t **)realloc(e->paths, (size_t)cap * sizeof(uint16_t *));
            if (!np) rt_trap("out of memory listing a folder");
            e->paths = np;
        }
        e->paths[e->n++] = rt_gui_a2w(win, -1);
    }
    if (d) closedir(d);
    *out = (uint64_t)(uintptr_t)e;
    GRET(RT_S_OK_HR);
}
/* BindToObject(pidl, pbc, riid, ppv): the IShellFolder of a subfolder. */
RT_GUI_API(rt_shfolder_bind_to_object) {
    RtShFolder *f = GP(0);
    uint64_t *out = GP(4);
    if (!out) { GRET(RT_E_INVALIDARG_HR); return; }
    *out = 0;
    const uint8_t *iid = GP(3);
    if (!rt_iid_shell_folder(iid)) { GRET(RT_E_NOINTERFACE_HR); return; }
    uint16_t *w = rt_shfolder_item_path(f, GP(1));
    if (!w) { GRET(RT_E_INVALIDARG_HR); return; }
    if (rt_w_is_this_pc(w)) { *out = rt_shfolder_new(w); free(w); GRET(RT_S_OK_HR); return; }
    char host[2048];
    struct stat st;
    if (!rt_w_host_path(w, host, sizeof(host)) || stat(host, &st) != 0) { free(w); GRET(RT_HR_FILE_NOT_FOUND); return; }
    if (!S_ISDIR(st.st_mode)) { free(w); GRET(RT_HR_FROM_WIN32(267)); return; } /* ERROR_DIRECTORY */
    *out = rt_shfolder_new(w);
    free(w);
    GRET(RT_S_OK_HR);
}
RT_GUI_API(rt_shfolder_not_impl) { GRET(RT_E_NOTIMPL_HR); }
/* CompareIDs(lParam, pidl1, pidl2): by name (column 0) with folders first; other columns
   (size, type, date) by those values. The result is a short in the HRESULT code. */
RT_GUI_API(rt_shfolder_compare_ids) {
    RtShFolder *f = GP(0);
    uint16_t *a = rt_shfolder_item_path(f, GP(2)), *b = rt_shfolder_item_path(f, GP(3));
    if (!a || !b) { free(a); free(b); GRET(RT_E_INVALIDARG_HR); return; }
    char ha[2048], hb[2048];
    struct stat sa, sb;
    bool ea = rt_w_host_path(a, ha, sizeof(ha)) && stat(ha, &sa) == 0, eb = rt_w_host_path(b, hb, sizeof(hb)) && stat(hb, &sb) == 0;
    int col = (int)(GA(1) & 0xFFFFu), r = 0;
    bool da = ea && S_ISDIR(sa.st_mode), db = eb && S_ISDIR(sb.st_mode);
    if (da != db) r = da ? -1 : 1;
    else if (col == 1 && ea && eb) r = sa.st_size < sb.st_size ? -1 : sa.st_size > sb.st_size ? 1 : 0;
    else if (col == 3 && ea && eb) r = sa.st_mtime < sb.st_mtime ? -1 : sa.st_mtime > sb.st_mtime ? 1 : 0;
    if (r == 0) {
        /* shortcut: names compare ASCII case-insensitively, not with StrCmpLogicalW's number order */
        int c2 = rt_wcsicmp16(rt_w_leaf(a), rt_w_leaf(b));
        if (c2 == 0) c2 = rt_wcsicmp16(a, b);
        r = c2 < 0 ? -1 : c2 > 0 ? 1 : 0;
    }
    free(a); free(b);
    GRET((uint32_t)(uint16_t)(int16_t)r);
}
/* GetAttributesOf(cidl, apidl, rgfInOut): the requested attributes all the items share. */
RT_GUI_API(rt_shfolder_get_attributes_of) {
    RtShFolder *f = GP(0);
    uint32_t n = GU(1);
    const uint64_t *items = GP(2);
    uint32_t *io = GP(3);
    if (!io) { GRET(RT_E_INVALIDARG_HR); return; }
    uint32_t common = 0xFFFFFFFFu;
    if (n == 0 || !items) {
        /* the folder itself */
        char host[2048];
        if (rt_w_is_this_pc(f->path)) common = RT_SFGAO_THIS_PC;
        else if (f->path && rt_w_host_path(f->path, host, sizeof(host))) common = rt_sfgao_of(host);
        else common = 0x20000000u | 0x10000000u | 0x80000000u | 0x40000000u;
    }
    for (uint32_t i = 0; i < n && items; i++) {
        uint16_t *w = rt_shfolder_item_path(f, (const uint8_t *)(uintptr_t)items[i]);
        char host[2048];
        uint32_t a = rt_w_is_this_pc(w) ? RT_SFGAO_THIS_PC : (w && rt_w_host_path(w, host, sizeof(host))) ? rt_sfgao_of(host) : 0;
        free(w);
        common &= a;
    }
    *io &= common;
    GRET(RT_S_OK_HR);
}
/* GetDisplayNameOf(pidl, uFlags, STRRET *): SHGDN_INFOLDER 1 gives the name, SHGDN_FORPARSING
   0x8000 without INFOLDER the full path; the normal name keeps its extension. This PC is
   "This PC" and parses as its CLSID; a drive root is "Local Disk (C:)" and parses as "C:\". */
RT_GUI_API(rt_shfolder_get_display_name_of) {
    RtShFolder *f = GP(0);
    uint32_t flags = GU(2);
    uint8_t *sr = GP(3);
    if (!sr) { GRET(RT_E_INVALIDARG_HR); return; }
    uint16_t *w = rt_shfolder_item_path(f, GP(1));
    bool desktop_root = !w && GP(1) && rd16((uint64_t)(uintptr_t)GP(1)) == 0;
    if (!w && !desktop_root) { GRET(RT_E_INVALIDARG_HR); return; }
    const uint16_t *show;
    uint16_t drive_name[16];
    bool parsing = (flags & 0x8000u) != 0;
    if (desktop_root) show = (const uint16_t *)u"Desktop";
    else if (rt_w_is_this_pc(w)) show = parsing ? w : (const uint16_t *)u"This PC";
    else if (!parsing && rt_wcslen16(w) == 3 && w[1] == ':' && w[2] == '\\') {
        /* shortcut: every drive is a local disk without a volume label */
        static const uint16_t pre[] = u"Local Disk (";
        size_t k = 0;
        for (; pre[k]; k++) drive_name[k] = pre[k];
        drive_name[k++] = w[0]; drive_name[k++] = ':'; drive_name[k++] = ')'; drive_name[k] = 0;
        show = drive_name;
    }
    else if (parsing && !(flags & 0x1u)) show = w;
    else show = rt_w_leaf(w);
    uint64_t s = rt_co_wstr(show);
    free(w);
    if (!s) { GRET(RT_E_OUTOFMEMORY_HR); return; }
    uint32_t type = 0; /* STRRET_WSTR */
    memset(sr, 0, 16);
    memcpy(sr, &type, 4);
    memcpy(sr + 8, &s, 8);
    GRET(RT_S_OK_HR);
}

/* IEnumIDList: Next hands out new PIDLs, which the caller frees with CoTaskMemFree. */
RT_GUI_API(rt_shenum_query_interface) {
    bool ok = rt_iid_ole(GP(1), 0) || rt_iid_ole(GP(1), 0x000214F2u);
    if (ok) __atomic_add_fetch(&((RtShEnum *)GP(0))->refs, 1, __ATOMIC_SEQ_CST);
    rt_com_out(GP(2), ok ? GA(0) : 0);
    GRET(ok ? RT_S_OK_HR : RT_E_NOINTERFACE_HR);
}
RT_GUI_API(rt_shenum_add_ref) { GRET(__atomic_add_fetch(&((RtShEnum *)GP(0))->refs, 1, __ATOMIC_SEQ_CST)); }
RT_GUI_API(rt_shenum_release) {
    RtShEnum *e = GP(0);
    uint32_t r = __atomic_sub_fetch(&e->refs, 1, __ATOMIC_SEQ_CST);
    if (r == 0) { for (int i = 0; i < e->n; i++) free(e->paths[i]); free(e->paths); free(e); }
    GRET(r);
}
RT_GUI_API(rt_shenum_next) {
    RtShEnum *e = GP(0);
    uint32_t want = GU(1), got = 0;
    uint64_t *out = GP(2);
    if (!out || (want > 1 && !GP(3))) { GRET(RT_E_INVALIDARG_HR); return; }
    while (got < want && e->pos < e->n) {
        uint64_t p = rt_pidl_from_win(e->paths[e->pos++]);
        if (!p) break;
        out[got++] = p;
    }
    if (GP(3)) { memcpy(GP(3), &got, 4); }
    GRET(got == want ? RT_S_OK_HR : RT_S_FALSE_HR);
}
RT_GUI_API(rt_shenum_skip) {
    RtShEnum *e = GP(0);
    uint32_t k = GU(1);
    int left = e->n - e->pos;
    e->pos += (int)RT_MIN((uint32_t)left, k);
    GRET((uint32_t)left >= k ? RT_S_OK_HR : RT_S_FALSE_HR);
}
RT_GUI_API(rt_shenum_reset) { ((RtShEnum *)GP(0))->pos = 0; GRET(RT_S_OK_HR); }
RT_GUI_API(rt_shenum_clone) {
    RtShEnum *e = GP(0);
    if (!GP(1)) { GRET(RT_E_INVALIDARG_HR); return; }
    RtShEnum *c2 = (RtShEnum *)rt_gui_xalloc(sizeof(RtShEnum));
    *c2 = *e;
    c2->refs = 1;
    c2->paths = (uint16_t **)rt_gui_xalloc((size_t)RT_MAX(e->n, 1) * sizeof(uint16_t *));
    for (int i = 0; i < e->n; i++) c2->paths[i] = rt_gui_wdup(e->paths[i], -1);
    rt_com_out(GP(1), (uint64_t)(uintptr_t)c2);
    GRET(RT_S_OK_HR);
}

static pthread_once_t g_shfolder_once = PTHREAD_ONCE_INIT;
static void rt_shfolder_init(void) {
    /* shortcut: IShellFolder2's column and search methods report E_NOTIMPL, which the interface
       allows; give GetDetailsEx real values when an app shows shell columns. */
    RtGuiNativeFn f[20] = {
        rt_shfolder_query_interface, rt_shfolder_add_ref, rt_shfolder_release, rt_shfolder_parse_display_name,
        rt_shfolder_enum_objects, rt_shfolder_bind_to_object, rt_shfolder_not_impl /* BindToStorage */, rt_shfolder_compare_ids,
        rt_shfolder_not_impl /* CreateViewObject: no shell views */, rt_shfolder_get_attributes_of,
        rt_shfolder_not_impl /* GetUIObjectOf: no context menus or icon extractors */, rt_shfolder_get_display_name_of,
        rt_shfolder_not_impl /* SetNameOf: apps rename through SHFileOperation or MoveFile */,
        rt_shfolder_not_impl /* GetDefaultSearchGUID */, rt_shfolder_not_impl /* EnumSearches */,
        rt_shfolder_not_impl /* GetDefaultColumn */, rt_shfolder_not_impl /* GetDefaultColumnState */,
        rt_shfolder_not_impl /* GetDetailsEx */, rt_shfolder_not_impl /* GetDetailsOf */,
        rt_shfolder_not_impl /* MapColumnToSCID */,
    };
    rt_com_vtbl(g_shfolder_vtbl, f, 20);
    RtGuiNativeFn e[7] = { rt_shenum_query_interface, rt_shenum_add_ref, rt_shenum_release, rt_shenum_next, rt_shenum_skip, rt_shenum_reset, rt_shenum_clone };
    rt_com_vtbl(g_shenum_vtbl, e, 7);
}
static uint64_t rt_shfolder_new(const uint16_t *path) {
    pthread_once(&g_shfolder_once, rt_shfolder_init);
    RtShFolder *f = (RtShFolder *)rt_gui_xalloc(sizeof(RtShFolder));
    f->vtbl = (uint64_t)(uintptr_t)g_shfolder_vtbl;
    f->refs = 1;
    f->path = path ? rt_gui_wdup(path, -1) : NULL;
    return (uint64_t)(uintptr_t)f;
}

/* ---- the system image list ----
   The process's small (SM_CXSMICON) and large (SM_CXICON) image lists of shell icons, one entry
   per kind of item: folders, and each file extension. An item's index is the same in both.
   shortcut: a file shows its extension's icon, the one of the first such file asked for, so an
   .exe or a file with its own icon shows its type's; key on the path when an app needs that. */
static uint64_t g_sysil_small, g_sysil_large;
static char **g_sysil_keys;
static int g_sysil_n, g_sysil_cap;
static pthread_mutex_t g_sysil_mu = PTHREAD_MUTEX_INITIALIZER;
static int rt_sys_image_index(const char *host, bool exists, bool dir, const char *name, uint64_t *small, uint64_t *large) {
    char key[64];
    const char *dot = dir ? NULL : strrchr(name, '.');
    if (dir) snprintf(key, sizeof(key), "/folder");
    else {
        size_t k = 0;
        for (const char *q = dot ? dot : ""; *q && k < sizeof(key) - 1; q++) key[k++] = (char)tolower((unsigned char)*q);
        key[k] = 0;
    }
    pthread_mutex_lock(&g_sysil_mu);
    if (!g_sysil_small) {
        /* both or neither, so a later lookup can try again */
        uint64_t s = rt_il_create(rt_sys_metric(49), rt_sys_metric(50), RT_ILC_COLOR32 | RT_ILC_MASK, 16, 16);
        uint64_t l = s ? rt_il_create(rt_sys_metric(11), rt_sys_metric(12), RT_ILC_COLOR32 | RT_ILC_MASK, 16, 16) : 0;
        if (s && l) { g_sysil_small = s; g_sysil_large = l; }
        else if (s) rt_il_destroy(s);
    }
    *small = g_sysil_small;
    *large = g_sysil_large;
    int idx = -1;
    for (int i = 0; i < g_sysil_n && idx < 0; i++) if (strcmp(g_sysil_keys[i], key) == 0) idx = i;
    if (idx < 0 && g_sysil_small && g_sysil_large) {
        uint64_t is = rt_shell_icon(host, exists, dir, name, rt_sys_metric(49)), il = rt_shell_icon(host, exists, dir, name, rt_sys_metric(11));
        /* append to both or to neither, so the indexes stay in step */
        int a = is && il ? rt_il_replace_icon(g_sysil_small, -1, is) : -1;
        int b = a >= 0 ? rt_il_replace_icon(g_sysil_large, -1, il) : -1;
        if (is) rt_icon_destroy(is);
        if (il) rt_icon_destroy(il);
        if (a >= 0 && a != b) rt_il_truncate(g_sysil_small, a);
        if (b >= 0 && a != b) rt_il_truncate(g_sysil_large, b);
        if (a >= 0 && a == b) {
            if (g_sysil_n == g_sysil_cap) {
                g_sysil_cap = g_sysil_cap ? g_sysil_cap * 2 : 32;
                char **nk = (char **)realloc(g_sysil_keys, (size_t)g_sysil_cap * sizeof(char *));
                if (!nk) rt_trap("out of memory growing the system image list");
                g_sysil_keys = nk;
            }
            g_sysil_keys[g_sysil_n++] = strdup(key);
            idx = a;
        }
    }
    pthread_mutex_unlock(&g_sysil_mu);
    if (idx < 0) g_last_error = 8;
    return idx;
}

/* SHGetDesktopFolder(IShellFolder **) */
RT_GUI_API(rt_api_sh_get_desktop_folder) {
    if (!GP(0)) { GRET(RT_E_INVALIDARG_HR); return; }
    rt_com_out(GP(0), rt_shfolder_new(NULL));
    GRET(RT_S_OK_HR);
}

/* SHGetDataFromIDListW(psf, pidl, nFormat, pv, cb): SHGDFIL_FINDDATA 1 fills a
   WIN32_FIND_DATAW, SHGDFIL_DESCRIPTIONID 3 a SHDESCRIPTIONID; SHGDFIL_NETRESOURCE 2 needs a
   network item, which file system items are not. */
RT_GUI_API(rt_api_sh_get_data_from_id_list_w) {
    RtShFolder *f = GP(0);
    int fmt = GI(2);
    uint8_t *pv = GP(3);
    int cb = GI(4);
    if (!f || !GP(1) || !pv) { GRET(RT_E_INVALIDARG_HR); return; }
    uint16_t *w = rt_shfolder_item_path(f, GP(1));
    char host[2048];
    struct stat lst;
    bool ok = w && rt_w_host_path(w, host, sizeof(host)) && lstat(host, &lst) == 0;
    free(w);
    if (!ok) { GRET(RT_E_FAIL_HR); return; }
    if (fmt == 1) {
        if (cb < 592) { GRET(RT_E_INVALIDARG_HR); return; }
        char dir[2048];
        snprintf(dir, sizeof(dir), "%s", host);
        char *slash = strrchr(dir, '/');
        const char *name = host + (slash ? (size_t)(slash - dir) + 1 : 0);
        if (slash == dir) dir[1] = 0; else if (slash) *slash = 0;
        if (!*name) name = "/";
        rt_fill_find_data(dir, name, pv, true);
        GRET(RT_S_OK_HR);
        return;
    } else if (fmt == 3) {
        if (cb < 20) { GRET(RT_E_INVALIDARG_HR); return; }
        struct stat st;
        bool dir = stat(host, &st) == 0 && S_ISDIR(st.st_mode);
        uint32_t id = dir ? 3u : 2u; /* SHDID_FS_DIRECTORY, SHDID_FS_FILE */
        memset(pv, 0, 20);
        memcpy(pv, &id, 4);
        GRET(RT_S_OK_HR);
        return;
    }
    GRET(RT_E_INVALIDARG_HR);
}

/* ---- IShellItem ---- */
typedef struct {
    uint64_t vtbl;
    uint32_t refs;
    uint16_t *path; /* Windows path */
} RtShItem;
static uint64_t g_shitem_vtbl[8];
static uint64_t rt_shitem_new(const uint16_t *path);
static const uint8_t k_iid_shitem_d4[8] = { 0xBC, 0x55, 0xA1, 0xE2, 0x61, 0xC3, 0x7B, 0xFE }; /* {43826D1E-E718-42EE-...} */
static bool rt_iid_shell_item(const uint8_t *iid) { return rt_guid_is(iid, 0x43826D1Eu, 0xE718, 0x42EE, k_iid_shitem_d4); }

RT_GUI_API(rt_shitem_query_interface) {
    bool ok = rt_iid_ole(GP(1), 0) || rt_iid_shell_item(GP(1));
    if (ok) __atomic_add_fetch(&((RtShItem *)GP(0))->refs, 1, __ATOMIC_SEQ_CST);
    rt_com_out(GP(2), ok ? GA(0) : 0);
    GRET(ok ? RT_S_OK_HR : RT_E_NOINTERFACE_HR);
}
RT_GUI_API(rt_shitem_add_ref) { GRET(__atomic_add_fetch(&((RtShItem *)GP(0))->refs, 1, __ATOMIC_SEQ_CST)); }
RT_GUI_API(rt_shitem_release) {
    RtShItem *it = GP(0);
    uint32_t r = __atomic_sub_fetch(&it->refs, 1, __ATOMIC_SEQ_CST);
    if (r == 0) { free(it->path); free(it); }
    GRET(r);
}
/* BindToHandler(pbc, bhid, riid, ppv): BHID_SFObject gives a folder's IShellFolder; the other
   handlers (streams, property stores, enumerators) are not provided. */
RT_GUI_API(rt_shitem_bind_to_handler) {
    RtShItem *it = GP(0);
    uint64_t *out = GP(4);
    if (!out) { GRET(RT_E_POINTER_HR); return; }
    *out = 0;
    static const uint8_t sfobject_d4[8] = { 0x8E, 0x3A, 0x00, 0xC0, 0x4F, 0x68, 0x37, 0xD5 };
    if (!rt_guid_is(GP(2), 0x3981E224u, 0xF559, 0x11D3, sfobject_d4)) { GRET(RT_MK_E_NOOBJECT_HR); return; }
    if (!rt_iid_ole(GP(3), 0x000214E6u) && !rt_iid_ole(GP(3), 0)) { GRET(RT_E_NOINTERFACE_HR); return; }
    char host[2048];
    struct stat st;
    if (!rt_w_host_path(it->path, host, sizeof(host)) || stat(host, &st) != 0 || !S_ISDIR(st.st_mode)) { GRET(RT_MK_E_NOOBJECT_HR); return; }
    *out = rt_shfolder_new(it->path);
    GRET(RT_S_OK_HR);
}
/* GetParent(ppsi): the folder that holds the item; the root of the drive has none here. */
RT_GUI_API(rt_shitem_get_parent) {
    RtShItem *it = GP(0);
    if (!GP(1)) { GRET(RT_E_POINTER_HR); return; }
    rt_com_out(GP(1), 0);
    const uint16_t *leaf = rt_w_leaf(it->path);
    if (leaf == it->path) { GRET(RT_MK_E_NOOBJECT_HR); return; }
    size_t n = (size_t)(leaf - it->path);
    if (n > 3 && (it->path[n - 1] == '\\' || it->path[n - 1] == '/')) n--; /* keep "C:\" */
    uint16_t *parent = rt_gui_wdup(it->path, (int)n);
    rt_com_out(GP(1), rt_shitem_new(parent));
    free(parent);
    GRET(RT_S_OK_HR);
}
/* GetDisplayName(sigdnName, ppszName): the parsing forms and SIGDN_FILESYSPATH give the full
   path, SIGDN_URL a file URL, the others the name. */
RT_GUI_API(rt_shitem_get_display_name) {
    RtShItem *it = GP(0);
    uint32_t sigdn = GU(1);
    if (!GP(2)) { GRET(RT_E_POINTER_HR); return; }
    rt_com_out(GP(2), 0);
    uint64_t s = 0;
    switch (sigdn) {
    case 0x80028000u: case 0x8004C000u: case 0x80058000u: /* DESKTOPABSOLUTEPARSING, DESKTOPABSOLUTEEDITING, FILESYSPATH */
        s = rt_co_wstr(it->path);
        break;
    case 0x80068000u: { /* SIGDN_URL: file:///C:/dir/name, with the bytes URLs cannot hold escaped */
        char *a = rt_gui_w2a(it->path, -1);
        size_t n = strlen(a);
        char *u = (char *)rt_gui_xalloc(n * 3 + 16);
        size_t k = (size_t)snprintf(u, 16, "file:///");
        for (size_t i = 0; i < n; i++) {
            unsigned char ch = (unsigned char)a[i];
            if (ch == '\\') u[k++] = '/';
            else if (isalnum(ch) || strchr("-._~/:!$&'()*+,;=@", ch)) u[k++] = (char)ch;
            else k += (size_t)snprintf(u + k, 4, "%%%02X", ch);
        }
        u[k] = 0;
        uint16_t *w = rt_gui_a2w(u, -1);
        s = rt_co_wstr(w);
        free(w); free(u); free(a);
        break;
    }
    case 0: case 0x80018001u: case 0x80031001u: case 0x8007C001u: case 0x80080001u: case 0x80094001u:
        s = rt_co_wstr(rt_w_leaf(it->path));
        break;
    default: GRET(RT_E_INVALIDARG_HR); return;
    }
    if (!s) { GRET(RT_E_OUTOFMEMORY_HR); return; }
    rt_com_out(GP(2), s);
    GRET(RT_S_OK_HR);
}
RT_GUI_API(rt_shitem_get_attributes) {
    RtShItem *it = GP(0);
    if (!GP(2)) { GRET(RT_E_POINTER_HR); return; }
    char host[2048];
    uint32_t a = rt_w_host_path(it->path, host, sizeof(host)) ? rt_sfgao_of(host) : 0;
    uint32_t mask = GU(1), got = a & mask;
    memcpy(GP(2), &got, 4);
    GRET(got == mask ? RT_S_OK_HR : RT_S_FALSE_HR);
}
/* Compare(psi, hint, piOrder): S_OK when both name the same file. */
RT_GUI_API(rt_shitem_compare) {
    RtShItem *it = GP(0), *other = GP(1);
    if (!other || !GP(3)) { GRET(RT_E_INVALIDARG_HR); return; }
    uint64_t ovt = 0; memcpy(&ovt, other, 8);
    if (ovt != (uint64_t)(uintptr_t)g_shitem_vtbl) { GRET(RT_E_INVALIDARG_HR); return; } /* shortcut: only our own items compare */
    int r = rt_wcsicmp16(it->path, other->path);
    int32_t order = r < 0 ? -1 : r > 0 ? 1 : 0;
    memcpy(GP(3), &order, 4);
    GRET(order == 0 ? RT_S_OK_HR : RT_S_FALSE_HR);
}
static pthread_once_t g_shitem_once = PTHREAD_ONCE_INIT;
static void rt_shitem_init(void) {
    RtGuiNativeFn f[8] = { rt_shitem_query_interface, rt_shitem_add_ref, rt_shitem_release, rt_shitem_bind_to_handler,
                           rt_shitem_get_parent, rt_shitem_get_display_name, rt_shitem_get_attributes, rt_shitem_compare };
    rt_com_vtbl(g_shitem_vtbl, f, 8);
}
static uint64_t rt_shitem_new(const uint16_t *path) {
    pthread_once(&g_shitem_once, rt_shitem_init);
    RtShItem *it = (RtShItem *)rt_gui_xalloc(sizeof(RtShItem));
    it->vtbl = (uint64_t)(uintptr_t)g_shitem_vtbl;
    it->refs = 1;
    it->path = rt_gui_wdup(path, -1);
    return (uint64_t)(uintptr_t)it;
}
/* SHCreateItemFromParsingName(path, pbc, riid, ppv): an existing file system path. */
RT_GUI_API(rt_api_sh_create_item_from_parsing_name) {
    const uint16_t *name = GP(0);
    uint64_t *out = GP(3);
    if (!out) { GRET(RT_E_POINTER_HR); return; }
    *out = 0;
    if (!name) { GRET(RT_E_INVALIDARG_HR); return; }
    if (!rt_iid_ole(GP(2), 0) && !rt_iid_shell_item(GP(2))) { GRET(RT_E_NOINTERFACE_HR); return; }
    char host[2048], win[2048];
    struct stat st;
    if (!rt_w_host_path(name, host, sizeof(host)) || stat(host, &st) != 0) { GRET(RT_HR_FILE_NOT_FOUND); return; }
    if (!rt_host_to_win_path(host, win, sizeof(win))) { GRET(RT_HR_FILE_NOT_FOUND); return; }
    uint16_t *w = rt_gui_a2w(win, -1);
    *out = rt_shitem_new(w);
    free(w);
    GRET(RT_S_OK_HR);
}

/* ---- SHGetNewLinkInfo (shell32 ordinal 180 is the wide one) ----
   SHGetNewLinkInfoW(target, dir, name[MAX_PATH], &mustCopy, flags) proposes the full path of a
   new shortcut: "<target> - Shortcut.lnk", or "Shortcut to <target>.lnk" with
   SHGNLI_PREFIXNAME 2, made unique with " (2)" unless SHGNLI_NOUNIQUE 4, without ".lnk" for
   SHGNLI_NOLNK 8. A target that is itself a shortcut must be copied instead: mustCopy is TRUE
   and the name is the target's. SHGNLI_PIDL 1 passes the target as an item ID list. */
static bool rt_sh_get_new_link_info(uint64_t target_p, const uint16_t *dir, uint16_t *out, uint32_t *must_copy, uint32_t flags) {
    if (!target_p || !dir || !out) { g_last_error = 87; return false; }
    uint16_t *target = (flags & 1u) ? rt_pidl_dup_path((const uint8_t *)(uintptr_t)target_p) : rt_gui_wdup((const uint16_t *)(uintptr_t)target_p, -1);
    if (!target) { g_last_error = 87; return false; }
    const uint16_t *leaf = rt_w_leaf(target);
    size_t ll = rt_wcslen16(leaf);
    bool is_link = ll > 4 && rt_wcsicmp16(leaf + ll - 4, (const uint16_t *)u".lnk") == 0;
    if (must_copy) *must_copy = is_link ? 1u : 0u;
    char *leaf8 = rt_gui_w2a(leaf, -1);
    /* a drive root names itself by its letter */
    if (strlen(leaf8) >= 2 && leaf8[1] == ':') { char d[16]; snprintf(d, sizeof(d), "%c", leaf8[0]); free(leaf8); leaf8 = strdup(d); }
    size_t l8 = strlen(leaf8);
    while (l8 && (leaf8[l8 - 1] == '\\' || leaf8[l8 - 1] == '/')) leaf8[--l8] = 0;
    char *dir8 = rt_gui_w2a(dir, -1);
    size_t dl = strlen(dir8);
    while (dl > 3 && (dir8[dl - 1] == '\\' || dir8[dl - 1] == '/')) dir8[--dl] = 0;
    const char *sep = (dl && dir8[dl - 1] == '\\') ? "" : "\\";
    char stem[1024];
    if (is_link) {
        snprintf(stem, sizeof(stem), "%.*s", (int)(l8 - 4), leaf8);
    } else if (flags & 2u) snprintf(stem, sizeof(stem), "Shortcut to %s", leaf8);
    else snprintf(stem, sizeof(stem), "%s - Shortcut", leaf8);
    const char *ext = (flags & 8u) ? "" : ".lnk";
    char path[4096];
    bool ok = false;
    for (int n = 1; n < 10000; n++) {
        if (n == 1) snprintf(path, sizeof(path), "%s%s%s%s", dir8, sep, stem, ext);
        else snprintf(path, sizeof(path), "%s%s%s (%d)%s", dir8, sep, stem, n, ext);
        if (flags & 4u) { ok = true; break; }
        char host[4096];
        struct stat st;
        if (!rt_map_win_path(path, host, sizeof(host))) break;
        if (lstat(host, &st) != 0) { ok = true; break; }
    }
    uint16_t *w = rt_gui_a2w(path, -1);
    if (ok && rt_wcslen16(w) >= 260) { ok = false; g_last_error = 206; }
    if (ok) rt_gui_copy_w(out, 260, w);
    free(w); free(dir8); free(leaf8); free(target);
    return ok;
}
RT_GUI_API(rt_api_sh_get_new_link_info_w) { GRET(rt_sh_get_new_link_info(GA(0), GP(1), GP(2), GP(3), GU(4))); }

/* ---- SHFileOperation ---- */
#define RT_FO_MOVE 1u
#define RT_FO_COPY 2u
#define RT_FO_DELETE 3u
#define RT_FO_RENAME 4u
#define RT_FOF_MULTIDESTFILES 0x0001u
#define RT_FOF_RENAMEONCOLLISION 0x0008u
#define RT_FOF_NOCONFIRMATION 0x0010u
#define RT_FOF_ALLOWUNDO 0x0040u
#define RT_FOF_FILESONLY 0x0080u
#define RT_FOF_NOCONFIRMMKDIR 0x0200u
#define RT_FOF_NORECURSION 0x1000u
#define RT_DE_SAMEFILE 0x71u
#define RT_DE_DESTSUBTREE 0x76u
#define RT_ERROR_CANCELLED 1223u

/* The entries of a double-NUL-terminated UTF-16 list. */
static int rt_wlist(const uint16_t *p, uint16_t **out, int max) {
    int n = 0;
    while (p && *p && n < max) {
        size_t l = rt_wcslen16(p);
        out[n++] = rt_gui_wdup(p, (int)l);
        p += l + 1;
    }
    return n;
}

static bool rt_has_wildcard(const char *s) { const char *b = strrchr(s, '\\'); b = b ? b + 1 : s; return strpbrk(b, "*?") != NULL; }

/* Remove a file or a whole tree. */
static int rt_remove_tree(const char *host) {
    struct stat st;
    if (lstat(host, &st) != 0) return errno;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(host);
        if (!d) return errno;
        struct dirent *de;
        int err = 0;
        while (!err && (de = readdir(d)) != NULL) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
            char sub[4096];
            snprintf(sub, sizeof(sub), "%s/%s", host, de->d_name);
            err = rt_remove_tree(sub);
        }
        closedir(d);
        if (err) return err;
        return rmdir(host) == 0 ? 0 : errno;
    }
    return unlink(host) == 0 ? 0 : errno;
}

/* Copy a file or a tree (only the folder's files with `norecurse`). Returns an errno value. */
static int rt_copy_tree(const char *src, const char *dst, bool norecurse) {
    struct stat st;
    if (lstat(src, &st) != 0) return errno;
    if (S_ISDIR(st.st_mode)) {
        if (mkdir(dst, st.st_mode & 07777) != 0 && errno != EEXIST) return errno;
        DIR *d = opendir(src);
        if (!d) return errno;
        struct dirent *de;
        int err = 0;
        while (!err && (de = readdir(d)) != NULL) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
            char s2[4096], d2[4096];
            snprintf(s2, sizeof(s2), "%s/%s", src, de->d_name);
            snprintf(d2, sizeof(d2), "%s/%s", dst, de->d_name);
            struct stat cst;
            if (norecurse && lstat(s2, &cst) == 0 && S_ISDIR(cst.st_mode)) continue;
            err = rt_copy_tree(s2, d2, norecurse);
        }
        closedir(d);
        return err;
    }
#ifdef __APPLE__
    /* copyfile keeps the extended attributes and ACLs, as Windows keeps streams and security */
    return copyfile(src, dst, NULL, COPYFILE_ALL | COPYFILE_NOFOLLOW_SRC) == 0 ? 0 : errno;
#else
    if (S_ISLNK(st.st_mode)) {
        char t[4096];
        ssize_t n = readlink(src, t, sizeof(t) - 1);
        if (n < 0) return errno;
        t[n] = 0;
        unlink(dst);
        return symlink(t, dst) == 0 ? 0 : errno;
    }
    int in = open(src, O_RDONLY), err = 0;
    if (in < 0) return errno;
    int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, st.st_mode & 07777);
    if (out < 0) { err = errno; close(in); return err; }
    char buf[65536];
    for (;;) {
        ssize_t n = read(in, buf, sizeof(buf));
        if (n < 0) { err = errno; break; }
        if (n == 0) break;
        for (ssize_t o = 0; o < n;) { ssize_t w = write(out, buf + o, (size_t)(n - o)); if (w < 0) { err = errno; break; } o += w; }
        if (err) break;
    }
    close(in);
    if (close(out) != 0 && !err) err = errno;
    return err;
#endif
}

/* Send a file or folder to the Trash. Returns a Win32 error code. */
static uint32_t rt_to_trash(const char *host) {
    const char *test = rt_cdlg_test_answer("ROSETTOST_TEST_TRASH_DIR");
    if (test) {
        const char *base = strrchr(host, '/');
        char dst[4096];
        snprintf(dst, sizeof(dst), "%s/%s", test, base ? base + 1 : host);
        return rename(host, dst) == 0 ? 0 : rt_errno_to_win32(errno);
    }
#ifdef __APPLE__
    @autoreleasepool {
        NSError *err = nil;
        NSURL *u = [NSURL fileURLWithPath:[NSString stringWithUTF8String:host]];
        if ([[NSFileManager defaultManager] trashItemAtURL:u resultingItemURL:nil error:&err]) return 0;
        if ([[err domain] isEqualToString:NSCocoaErrorDomain] && [err code] == NSFileWriteNoPermissionError) return 5;
        return 1117; /* ERROR_IO_DEVICE: the Trash refused the item */
    }
#else
    (void)host;
    return 50; /* shortcut: no Trash outside macOS, so undoable deletes fail; use the FreeDesktop trash on Linux */
#endif
}

/* Asks the user; IDYES 6, IDNO 7, IDCANCEL 2. */
static int rt_fileop_confirm(uint64_t hwnd, const char *what, const char *path) {
    char msg[4200];
    snprintf(msg, sizeof(msg), what, path);
    uint16_t *w = rt_gui_a2w(msg, -1);
    int r = rt_msgbox(hwnd, w, (const uint16_t *)u"Confirm", 0x3u | 0x30u, 0, 0); /* MB_YESNOCANCEL | MB_ICONWARNING */
    free(w);
    return r;
}

/* "name - Copy.ext", then "name - Copy (2).ext", in the folder of `dst`. */
static void rt_collision_name(char *dst, size_t cap) {
    char base[4096];
    snprintf(base, sizeof(base), "%s", dst);
    char *slash = strrchr(base, '/');
    char *dot = strrchr(slash ? slash + 1 : base, '.');
    struct stat st;
    char ext[256] = "";
    if (dot && dot != (slash ? slash + 1 : base)) { snprintf(ext, sizeof(ext), "%s", dot); *dot = 0; }
    for (int n = 1; n < 10000; n++) {
        if (n == 1) snprintf(dst, cap, "%s - Copy%s", base, ext);
        else snprintf(dst, cap, "%s - Copy (%d)%s", base, n, ext);
        if (lstat(dst, &st) != 0) return;
    }
}

typedef struct { uint64_t hwnd; uint32_t func, flags; bool aborted; } RtFileOp;

/* A free name next to `dst` for staging a replacement ("dst.~rt1", "dst.~rt2", ...). */
static bool rt_fileop_temp_name(const char *dst, char *out, size_t cap) {
    struct stat st;
    for (int i = 1; i < 1000; i++) {
        snprintf(out, cap, "%s.~rt%d", dst, i);
        if (lstat(out, &st) != 0) return true;
    }
    return false;
}
/* Put `staged` in the place of `dst`, which exists. A file replaces a file in one rename; when the
   kinds differ, `dst` is moved aside first and put back if the rename fails. */
static int rt_fileop_replace(const char *staged, const char *dst, bool kinds_differ) {
    if (!kinds_differ) return rename(staged, dst) == 0 ? 0 : errno;
    char aside[4096];
    if (!rt_fileop_temp_name(dst, aside, sizeof(aside))) return EEXIST;
    if (rename(dst, aside) != 0) return errno;
    if (rename(staged, dst) != 0) { int e = errno; rename(aside, dst); return e; }
    rt_remove_tree(aside);
    return 0;
}

/* One source onto one destination. Returns a Win32 (or DE_*) code; 0 when done or skipped.
   An existing destination is only removed once its replacement is in place, so a copy or move
   that fails leaves it as it was. */
static uint32_t rt_fileop_one(RtFileOp *op, const char *src, const char *dst_given, bool dst_is_dir) {
    struct stat sst;
    if (lstat(src, &sst) != 0) return 2; /* ERROR_FILE_NOT_FOUND */
    if (op->func == RT_FO_DELETE) {
        if (op->flags & RT_FOF_ALLOWUNDO) return rt_to_trash(src);
        if (!(op->flags & RT_FOF_NOCONFIRMATION)) {
            int r = rt_fileop_confirm(op->hwnd, "Are you sure you want to permanently delete \"%s\"?", src);
            if (r == 2) { op->aborted = true; return RT_ERROR_CANCELLED; }
            if (r != 6) return 0;
        }
        /* FOF_NORECURSION: a folder goes only when it is empty */
        if ((op->flags & RT_FOF_NORECURSION) && S_ISDIR(sst.st_mode)) return rmdir(src) == 0 ? 0 : rt_errno_to_win32(errno);
        int e = rt_remove_tree(src);
        return e ? rt_errno_to_win32(e) : 0;
    }
    char dst[4096];
    if (dst_is_dir) {
        const char *base = strrchr(src, '/');
        snprintf(dst, sizeof(dst), "%s/%s", dst_given, base ? base + 1 : src);
    } else snprintf(dst, sizeof(dst), "%s", dst_given);
    struct stat dst_st;
    bool dst_exists = lstat(dst, &dst_st) == 0;
    /* the same file, whatever the spelling (case on a case-insensitive volume, links, ..) */
    if (strcmp(src, dst) == 0 || (dst_exists && dst_st.st_dev == sst.st_dev && dst_st.st_ino == sst.st_ino)) {
        if (op->func == RT_FO_COPY && (op->flags & RT_FOF_RENAMEONCOLLISION)) { rt_collision_name(dst, sizeof(dst)); dst_exists = false; }
        else if (op->func == RT_FO_RENAME && strcmp(src, dst) != 0) {
            /* a rename that only changes the case of the name */
            return rename(src, dst) == 0 ? 0 : rt_errno_to_win32(errno);
        } else return RT_DE_SAMEFILE;
    }
    size_t sl = strlen(src);
    if (S_ISDIR(sst.st_mode) && strncmp(dst, src, sl) == 0 && dst[sl] == '/') return RT_DE_DESTSUBTREE;
    bool replace = false, kinds_differ = false;
    if (dst_exists) {
        if (op->func == RT_FO_RENAME) return 183; /* ERROR_ALREADY_EXISTS */
        if (op->flags & RT_FOF_RENAMEONCOLLISION) rt_collision_name(dst, sizeof(dst));
        else {
            if (!(op->flags & RT_FOF_NOCONFIRMATION)) {
                int r = rt_fileop_confirm(op->hwnd, "\"%s\" already exists. Do you want to replace it?", dst);
                if (r == 2) { op->aborted = true; return RT_ERROR_CANCELLED; }
                if (r != 6) return 0;
            }
            kinds_differ = S_ISDIR(dst_st.st_mode) != S_ISDIR(sst.st_mode);
            /* a folder onto a folder merges into it; anything else replaces the destination */
            replace = kinds_differ || !S_ISDIR(dst_st.st_mode);
        }
    }
    bool norecurse = (op->flags & RT_FOF_NORECURSION) != 0;
    if (op->func == RT_FO_COPY) {
        if (!replace) { int e = rt_copy_tree(src, dst, norecurse); return e ? rt_errno_to_win32(e) : 0; }
        char staged[4096];
        if (!rt_fileop_temp_name(dst, staged, sizeof(staged))) return rt_errno_to_win32(EEXIST);
        int e = rt_copy_tree(src, staged, norecurse);
        if (!e) e = rt_fileop_replace(staged, dst, kinds_differ);
        if (e) rt_remove_tree(staged);
        return e ? rt_errno_to_win32(e) : 0;
    }
    /* move and rename: rename replaces a file in place, and fails without touching anything */
    if (!kinds_differ && rename(src, dst) == 0) return 0;
    if (!kinds_differ && (errno != EXDEV || op->func == RT_FO_RENAME)) return rt_errno_to_win32(errno);
    if (kinds_differ && op->func == RT_FO_RENAME) return 183;
    /* another volume, or a different kind of item in the way: stage a copy next to dst */
    int e;
    char staged[4096];
    if (!rt_fileop_temp_name(dst, staged, sizeof(staged))) return rt_errno_to_win32(EEXIST);
    /* make sure the source can go before anything is created or replaced */
    char parent[4096];
    snprintf(parent, sizeof(parent), "%s", src);
    char *slash = strrchr(parent, '/');
    if (slash) *slash = 0;
    if (access(slash ? parent : ".", W_OK) != 0) return rt_errno_to_win32(errno);
    e = rt_copy_tree(src, staged, false);
    if (!e) e = replace || dst_exists ? rt_fileop_replace(staged, dst, kinds_differ) : (rename(staged, dst) == 0 ? 0 : errno);
    if (e) { rt_remove_tree(staged); return rt_errno_to_win32(e); }
    e = rt_remove_tree(src);
    return e ? rt_errno_to_win32(e) : 0;
}

/* SHFILEOPSTRUCTW: hwnd 0, wFunc 8, pFrom 16, pTo 24, fFlags 32 (WORD), fAnyOperationsAborted
   36, hNameMappings 40, lpszProgressTitle 48. Returns 0 or the error of the first item that
   failed; the error is not shown.
   shortcut: no progress window and no error dialog (as with FOF_SILENT | FOF_NOERRORUI), and
   hNameMappings stays NULL; add them if an app needs them */
static uint32_t rt_sh_file_operation(uint8_t *fo) {
    if (!fo) return 87;
    RtFileOp op;
    uint64_t from_p, to_p;
    uint16_t fflags;
    memcpy(&op.hwnd, fo, 8); memcpy(&op.func, fo + 8, 4); memcpy(&from_p, fo + 16, 8); memcpy(&to_p, fo + 24, 8); memcpy(&fflags, fo + 32, 2);
    op.flags = fflags;
    op.aborted = false;
    uint32_t zero = 0;
    uint64_t zero64 = 0;
    memcpy(fo + 36, &zero, 4);
    memcpy(fo + 40, &zero64, 8);
    if (op.func < RT_FO_MOVE || op.func > RT_FO_RENAME) return 87;
    uint16_t *from[512], *to[512];
    int nf = rt_wlist((const uint16_t *)(uintptr_t)from_p, from, 512);
    int nt = op.func == RT_FO_DELETE ? 0 : rt_wlist((const uint16_t *)(uintptr_t)to_p, to, 512);
    uint32_t result = 0;
    if (nf == 0) { result = 0x7Cu; goto done; } /* DE_INVALIDFILES: nothing to operate on */
    if (op.func != RT_FO_DELETE && nt == 0) { result = 0x7Cu; goto done; }
    if (op.func == RT_FO_RENAME && (nf != 1 || nt != 1)) { result = 87; goto done; }
    bool multi = (op.flags & RT_FOF_MULTIDESTFILES) && nt == nf;
    char dest_host[2048] = "";
    bool dest_dir = false;
    if (op.func != RT_FO_DELETE && !multi) {
        char *t8 = rt_gui_w2a(to[0], -1);
        if (op.func == RT_FO_RENAME && !strchr(t8, '\\') && !strchr(t8, '/')) {
            /* a bare new name stays in the source's folder */
            char *s8 = rt_gui_w2a(from[0], -1);
            char *bs = strrchr(s8, '\\');
            char joined[4096];
            if (bs) snprintf(joined, sizeof(joined), "%.*s\\%s", (int)(bs - s8), s8, t8); else snprintf(joined, sizeof(joined), "%s", t8);
            free(t8);
            t8 = strdup(joined);
            free(s8);
        }
        bool ok = rt_map_win_path(t8, dest_host, sizeof(dest_host));
        free(t8);
        if (!ok) { result = 0x7Cu; goto done; }
        struct stat st;
        dest_dir = op.func != RT_FO_RENAME && stat(dest_host, &st) == 0 && S_ISDIR(st.st_mode);
        char *first8 = rt_gui_w2a(from[0], -1);
        bool first_wild = rt_has_wildcard(first8);
        free(first8);
        if (op.func != RT_FO_RENAME && !dest_dir && (nf > 1 || first_wild)) {
            /* several sources go into a folder, which is made first */
            if (!(op.flags & (RT_FOF_NOCONFIRMMKDIR | RT_FOF_NOCONFIRMATION))) {
                int r = rt_fileop_confirm(op.hwnd, "The folder \"%s\" does not exist. Do you want to create it?", dest_host);
                if (r != 6) { op.aborted = true; result = RT_ERROR_CANCELLED; goto done; }
            }
            for (char *q = dest_host + 1; *q; q++) if (*q == '/') { *q = 0; mkdir(dest_host, 0777); *q = '/'; }
            if (mkdir(dest_host, 0777) != 0 && errno != EEXIST) { result = rt_errno_to_win32(errno); goto done; }
            dest_dir = true;
        }
    }
    for (int i = 0; i < nf && !op.aborted; i++) {
        char *s8 = rt_gui_w2a(from[i], -1);
        char dst_i[2048];
        bool dst_i_dir = dest_dir;
        if (multi) {
            char *t8 = rt_gui_w2a(to[i], -1);
            bool ok = rt_map_win_path(t8, dst_i, sizeof(dst_i));
            free(t8);
            if (!ok) { free(s8); result = 0x7Cu; break; }
            struct stat st;
            dst_i_dir = stat(dst_i, &st) == 0 && S_ISDIR(st.st_mode);
        } else snprintf(dst_i, sizeof(dst_i), "%s", dest_host);
        uint32_t r = 0;
        if (rt_has_wildcard(s8)) {
            /* a pattern in the last component: every match, files only with FOF_FILESONLY */
            char *bs = strrchr(s8, '\\');
            char dir_w[2048], dir_h[2048];
            snprintf(dir_w, sizeof(dir_w), "%.*s", bs ? (int)(bs - s8) : 0, s8);
            if (!dir_w[0]) snprintf(dir_w, sizeof(dir_w), ".");
            const char *pat = bs ? bs + 1 : s8;
            DIR *d = rt_map_win_path(dir_w, dir_h, sizeof(dir_h)) ? opendir(dir_h) : NULL;
            if (!d) r = 3;
            struct dirent *de;
            while (d && !op.aborted && (de = readdir(d)) != NULL) {
                if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
                if (!rt_dos_match(pat, de->d_name, true)) continue;
                char full[4096];
                snprintf(full, sizeof(full), "%s/%s", dir_h, de->d_name);
                struct stat st;
                if ((op.flags & RT_FOF_FILESONLY) && stat(full, &st) == 0 && S_ISDIR(st.st_mode)) continue;
                /* FOF_NORECURSION keeps a delete to the folder's own files */
                if (op.func == RT_FO_DELETE && (op.flags & RT_FOF_NORECURSION) && lstat(full, &st) == 0 && S_ISDIR(st.st_mode)) continue;
                uint32_t e = rt_fileop_one(&op, full, dst_i, dst_i_dir);
                if (e && !r) r = e;
            }
            if (d) closedir(d);
        } else {
            char src_h[2048];
            if (!rt_map_win_path(s8, src_h, sizeof(src_h))) r = 0x7Cu;
            else r = rt_fileop_one(&op, src_h, dst_i, dst_i_dir);
        }
        free(s8);
        if (r && !result) result = r;
        if (r == RT_ERROR_CANCELLED) break;
    }
done:
    for (int i = 0; i < nf; i++) free(from[i]);
    for (int i = 0; i < nt; i++) free(to[i]);
    if (op.aborted) { uint32_t one = 1; memcpy(fo + 36, &one, 4); }
    return result;
}
RT_GUI_API(rt_api_sh_file_operation_w) { GRETI((int32_t)rt_sh_file_operation(GP(0))); }

/* ---- SHAutoComplete ----
   Windows builds autocompletion from the AutoComplete COM class, CoCreateInstance'd from the
   registry. No COM classes are registered on a Mac, so the call fails the way it does on Windows
   when that class is missing: REGDB_E_CLASSNOTREG (CO_E_NOTINITIALIZED before CoInitialize),
   and the edit control works without suggestions.
   shortcut: no autocompletion; subclass the edit control with a suggestion list if apps lean on it */
RT_GUI_API(rt_api_sh_auto_complete) {
    if (!rt_wnd(GA(0))) { GRET(RT_E_INVALIDARG_HR); return; }
    uint64_t unused = 0;
    GRET(rt_co_create_instance((uint64_t)(uintptr_t)&unused));
}

/* ---- AssocQueryString ----
   AssocQueryStringW(flags, str, assoc, extra, out, pcchOut) for a file extension (".txt"):
   ASSOCSTR_COMMAND 1 and EXECUTABLE 2 name the program of the app the Mac opens the type with,
   FRIENDLYDOCNAME 3 the type's description, FRIENDLYAPPNAME 4 the app's name, CONTENTTYPE 14
   the MIME type, PROGID 20 the type identifier and APPID 21 the bundle identifier. The verb in
   `extra` must be the default (NULL or "open"); ProgIDs, CLSIDs and program names, other verbs
   and the other strings have no association here. */
#define RT_HR_NO_ASSOCIATION 0x80070483u
static uint32_t rt_assoc_query(uint32_t flags, uint32_t what, const uint16_t *assoc, const uint16_t *extra, uint16_t *out, uint32_t *pcch) {
    if (!pcch || !assoc) return RT_E_INVALIDARG_HR;
    if (extra && *extra && rt_wcsicmp16(extra, (const uint16_t *)u"open") != 0) return RT_HR_NO_ASSOCIATION;
    if (assoc[0] != '.' || (flags & 0x2u)) return RT_HR_NO_ASSOCIATION; /* not an extension, or ASSOCF_OPEN_BYEXENAME */
    uint16_t *result = NULL;
#ifdef __APPLE__
    @autoreleasepool {
        NSString *ext = [NSString stringWithCharacters:(const unichar *)(assoc + 1) length:rt_wcslen16(assoc + 1)];
        UTType *ut = [ext length] ? [UTType typeWithFilenameExtension:ext] : nil;
        if (!ut || [ut isDynamic]) return RT_HR_NO_ASSOCIATION; /* an extension no app declared */
        NSURL *app = [[NSWorkspace sharedWorkspace] URLForApplicationToOpenContentType:ut];
        NSString *s = nil;
        NSString *exe = nil;
        if (app) {
            NSBundle *b = [NSBundle bundleWithURL:app];
            exe = [[b executableURL] path];
            if (!exe) exe = [app path];
        }
        switch (what) {
        case 1: case 2: {
            if (!exe) return RT_HR_NO_ASSOCIATION;
            char win[2048];
            if (!rt_host_to_win_path([exe fileSystemRepresentation], win, sizeof(win))) return RT_HR_NO_ASSOCIATION;
            s = what == 1 ? [NSString stringWithFormat:@"\"%s\" \"%%1\"", win] : [NSString stringWithUTF8String:win];
            break;
        }
        case 3: s = [ut localizedDescription]; break;
        case 4:
            if (!app) return RT_HR_NO_ASSOCIATION;
            s = [[[NSFileManager defaultManager] displayNameAtPath:[app path]] stringByDeletingPathExtension];
            break;
        case 14: s = [ut preferredMIMEType]; break;
        case 20: s = [ut identifier]; break;
        case 21: if (app) s = [[NSBundle bundleWithURL:app] bundleIdentifier]; break;
        default: break;
        }
        if (!s || ![s length]) return RT_HR_NO_ASSOCIATION;
        NSUInteger n = [s length];
        result = (uint16_t *)rt_gui_xalloc((n + 1) * 2);
        [s getCharacters:(unichar *)result range:NSMakeRange(0, n)];
        result[n] = 0;
    }
#else
    (void)what; (void)out;
    return RT_HR_NO_ASSOCIATION; /* no Launch Services */
#endif
    uint32_t need = (uint32_t)rt_wcslen16(result) + 1, cap = *pcch;
    uint32_t hr = RT_S_OK_HR;
    if (!out) { *pcch = need; hr = RT_S_FALSE_HR; }
    else if (cap < need) {
        *pcch = need;
        if (flags & 0x20u) hr = RT_E_POINTER_HR; /* ASSOCF_NOTRUNCATE: the size, and no text */
        else if (cap) { rt_gui_copy_w(out, (int)cap, result); hr = RT_E_POINTER_HR; }
        else hr = RT_E_POINTER_HR;
    } else {
        rt_gui_copy_w(out, (int)cap, result);
        *pcch = need;
    }
    free(result);
    return hr;
}
RT_GUI_API(rt_api_assoc_query_string_w) { GRET(rt_assoc_query(GU(0), GU(1), GP(2), GP(3), GP(4), GP(5))); }

/* SHBindToParent(pidl, riid, ppv, ppidlLast): the folder holding the item, and a pointer to the
   last item ID inside pidl (not a copy). The empty list is the desktop itself. */
RT_GUI_API(rt_api_sh_bind_to_parent) {
    const uint8_t *pidl = GP(0), *iid = GP(1);
    if (!GP(2)) { GRET(RT_E_POINTER_HR); return; }
    rt_com_out(GP(2), 0);
    if (!pidl) { GRET(RT_E_INVALIDARG_HR); return; }
    if (!rt_iid_shell_folder(iid)) { GRET(RT_E_NOINTERFACE_HR); return; }
    const uint8_t *last = pidl;
    for (const uint8_t *q = pidl; rd16((uint64_t)(uintptr_t)q) != 0; q += rd16((uint64_t)(uintptr_t)q)) last = q;
    uint16_t *path = rt_pidl_dup_path(pidl);
    if (!path && rd16((uint64_t)(uintptr_t)pidl) != 0) { GRET(RT_E_INVALIDARG_HR); return; }
    uint64_t folder;
    if (!path || rd16((uint64_t)(uintptr_t)pidl) == 0) folder = rt_shfolder_new(NULL);
    else {
        /* the parent directory of the item's path; a drive root's parent is This PC */
        uint16_t *slash = NULL;
        for (uint16_t *p = path; *p; p++) if ((*p == '\\' || *p == '/') && p[1]) slash = p;
        if (slash && slash > path + 2) { *slash = 0; folder = rt_shfolder_new(path); }
        else if (slash) { slash[1] = 0; folder = rt_shfolder_new(path); }
        else if (rt_wcslen16(path) == 3 && path[1] == ':' && path[2] == '\\') folder = rt_shfolder_new(k_this_pc);
        else folder = rt_shfolder_new(NULL);
    }
    free(path);
    rt_com_out(GP(2), folder);
    if (GP(3)) rt_com_out(GP(3), (uint64_t)(uintptr_t)last);
    GRET(RT_S_OK_HR);
}

/* CommandLineToArgvW(cmdline, &argc): one LocalAlloc block (LocalFree frees it) with the
   pointer array and the strings. The program name ends at the next space, or at its closing
   quote with no escapes; the other arguments follow the C runtime's rules (2n backslashes
   and a quote make n backslashes and toggle quoting, 2n+1 make a literal quote, "" inside
   quotes is a quote). An empty command line gives the program's path. */
RT_GUI_API(rt_api_command_line_to_argv_w) {
    const uint16_t *cl = (const uint16_t *)GP(0);
    if (!GP(1)) { g_last_error = 87; GRET(0); return; }
    uint16_t exe[2048];
    if (!cl || !*cl) {
        rt_win_get_module_file_name_w(exe, 2048);
        cl = exe;
        /* the path is the whole first argument, spaces included */
        size_t n = rt_wcslen16(exe);
        uint8_t *blk = (uint8_t *)(uintptr_t)rt_win_heap_alloc(0, 16 + (n + 1) * 2);
        if (!blk) { g_last_error = 8; GRET(0); return; }
        uint64_t p0 = (uint64_t)(uintptr_t)(blk + 16), z = 0;
        memcpy(blk, &p0, 8); memcpy(blk + 8, &z, 8); memcpy(blk + 16, exe, (n + 1) * 2);
        int32_t one = 1; memcpy(GP(1), &one, 4);
        GRET((uint64_t)(uintptr_t)blk);
        return;
    }
    size_t len = rt_wcslen16(cl);
    /* at most len/2 + 2 arguments; strings never get longer than the command line */
    size_t maxargs = len / 2 + 2;
    uint8_t *blk = (uint8_t *)(uintptr_t)rt_win_heap_alloc(0, (maxargs + 1) * 8 + (len + maxargs + 1) * 2);
    if (!blk) { g_last_error = 8; GRET(0); return; }
    uint64_t *argv = (uint64_t *)blk;
    uint16_t *out = (uint16_t *)(blk + (maxargs + 1) * 8);
    int argc = 0;
    const uint16_t *p = cl;
    /* argv[0] */
    argv[argc++] = (uint64_t)(uintptr_t)out;
    if (*p == '"') { p++; while (*p && *p != '"') *out++ = *p++; if (*p == '"') p++; }
    else while (*p && *p != ' ' && *p != '\t') *out++ = *p++;
    *out++ = 0;
    for (;;) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        argv[argc++] = (uint64_t)(uintptr_t)out;
        bool quoted = false;
        while (*p && (quoted || (*p != ' ' && *p != '\t'))) {
            size_t bs = 0;
            while (*p == '\\') { bs++; p++; }
            if (*p == '"') {
                for (size_t i = 0; i < bs / 2; i++) *out++ = '\\';
                if (bs % 2) { *out++ = '"'; p++; }
                else if (quoted && p[1] == '"') { *out++ = '"'; p += 2; }
                else { quoted = !quoted; p++; }
            } else {
                for (size_t i = 0; i < bs; i++) *out++ = '\\';
                if (*p && (quoted || (*p != ' ' && *p != '\t'))) *out++ = *p++;
            }
        }
        *out++ = 0;
    }
    argv[argc] = 0;
    memcpy(GP(1), &argc, 4);
    GRET((uint64_t)(uintptr_t)blk);
}

/* StrRStrIW(src, last, find): the last case-insensitive match that starts before `last` (the
   end of src when NULL) */
static uint16_t rt_w_fold(uint16_t ch) { return (uint16_t)towlower(ch); }
RT_GUI_API(rt_api_str_r_str_i_w) {
    const uint16_t *s = (const uint16_t *)GP(0), *last = (const uint16_t *)GP(1), *f = (const uint16_t *)GP(2);
    if (!s || !f || !*f) { GRET(0); return; }
    if (!last) last = s + rt_wcslen16(s);
    size_t fn = rt_wcslen16(f);
    const uint16_t *found = NULL;
    for (const uint16_t *p = s; p < last && *p; p++) {
        size_t i = 0;
        while (i < fn && p[i] && rt_w_fold(p[i]) == rt_w_fold(f[i])) i++;
        if (i == fn) found = p;
    }
    GRET((uint64_t)(uintptr_t)found);
}

static uint64_t rt_com_vcall(uint64_t obj, int slot, int nargs, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4); /* ole_dnd.c */
/* QISearch(that, const QITAB *table, riid, ppv): QueryInterface from a table of {IID *,
   offset} entries ending with a NULL IID; IUnknown answers with the first entry. */
RT_GUI_API(rt_api_qi_search) {
    uint8_t *that = GP(0);
    const uint8_t *tab = GP(1), *iid = GP(2);
    if (!GP(3)) { GRET(RT_E_POINTER_HR); return; }
    rt_com_out(GP(3), 0);
    if (!that || !tab || !iid) { GRET(RT_E_NOINTERFACE_HR); return; }
    for (const uint8_t *e = tab; rd64((uint64_t)(uintptr_t)e); e += 16) {
        const uint8_t *eid = (const uint8_t *)(uintptr_t)rd64((uint64_t)(uintptr_t)e);
        if (memcmp(eid, iid, 16) != 0 && !(rt_iid_ole(iid, 0) && e == tab)) continue;
        uint64_t obj = (uint64_t)(uintptr_t)(that + rd32((uint64_t)(uintptr_t)e + 8));
        rt_com_vcall(obj, 1, 0, 0, 0, 0, 0); /* AddRef */
        rt_com_out(GP(3), obj);
        GRET(RT_S_OK_HR);
        return;
    }
    GRET(RT_E_NOINTERFACE_HR);
}

/* SHGetValueW(hkey, subkey, value, pdwType, pvData, pcbData): RegGetValue with any type,
   REG_EXPAND_SZ expanded and returned as REG_SZ */
RT_GUI_API(rt_api_sh_get_value_w) {
    GRET(rt_win_reg_get_value_w(GA(0), (const uint16_t *)GP(1), (const uint16_t *)GP(2), 0xFFFFu, (uint32_t *)GP(3), (uint8_t *)GP(4), (uint32_t *)GP(5)));
}
/* SHSetValueW(hkey, subkey, value, type, data, cbData): the subkey is created when missing */
RT_GUI_API(rt_api_sh_set_value_w) {
    uint64_t hk = 0;
    uint64_t r = rt_win_reg_create_key_w(GA(0), (const uint16_t *)GP(1), 0x0002u, &hk, NULL); /* KEY_SET_VALUE */
    if (r) { GRET(r); return; }
    r = rt_win_reg_set_value_w(hk, (const uint16_t *)GP(2), GU(3), (const uint8_t *)GP(4), GU(5));
    rt_win_reg_close_key(hk);
    GRET(r);
}
/* SHDeleteValueW(hkey, subkey, value) */
RT_GUI_API(rt_api_sh_delete_value_w) {
    uint64_t hk = 0;
    uint64_t r = rt_win_reg_open_key_w(GA(0), (const uint16_t *)GP(1), 0x0002u, &hk);
    if (r) { GRET(r); return; }
    r = rt_win_reg_delete_value_w(hk, (const uint16_t *)GP(2));
    rt_win_reg_close_key(hk);
    GRET(r);
}
/* SHDeleteKeyW(hkey, subkey): the key with all its subkeys and values */
RT_GUI_API(rt_api_sh_delete_key_w) {
    if (!GP(1) || !*(const uint16_t *)GP(1)) { GRET(87); return; }
    GRET(rt_win_reg_delete_tree_w(GA(0), (const uint16_t *)GP(1)));
}
