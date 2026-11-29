//! File system calls on the Mac's own file system (C:\ is the host root): directory search with
//! the Windows wildcard rules, attributes and times, links, copies and moves, file information
//! classes, final paths, volumes and disk space.

pub const GLUE_FILES_C: &str = r#"
#include <sys/statvfs.h>
#include <sys/param.h>
#include <sys/mount.h>
#ifndef __APPLE__
#include <sys/vfs.h>
#endif

/* --- Conversions --- */
#define RT_W2U(name, wptr, fail) char name##_buf[2048]; const char *name = NULL; \
    if (wptr) { if (!rt_utf16_to_utf8((const uint16_t*)(uintptr_t)(wptr), name##_buf, sizeof(name##_buf))) { g_last_error = 206; c->rax = (fail); return; } name = name##_buf; }

/* Copy a UTF-8 string into an ANSI (UTF-8) buffer with the Win32 length convention. */
static uint64_t rt_return_ansi(const char *s, uint32_t cap, char *buf) {
    size_t n = strlen(s);
    if (!buf || cap < n + 1) return (uint64_t)(n + 1);
    memcpy(buf, s, n + 1);
    return (uint64_t)n;
}

static uint64_t rt_return_str(const char *s, uint32_t cap, void *buf, bool wide) {
    return wide ? rt_return_utf16(s, cap, (uint16_t*)buf) : rt_return_ansi(s, cap, (char*)buf);
}

static uint64_t rt_ts_to_ft(time_t sec, long nsec) {
    if (sec < -11644473600LL) return 0;
    return (uint64_t)(sec + 11644473600LL) * 10000000ULL + (uint64_t)nsec / 100ULL;
}

static bool rt_ft_to_ts(uint64_t ft, struct timespec *ts) {
    if (ft < 116444736000000000ULL) return false;
    uint64_t u = ft - 116444736000000000ULL;
    ts->tv_sec = (time_t)(u / 10000000ULL);
    ts->tv_nsec = (long)((u % 10000000ULL) * 100ULL);
    return true;
}

/* Creation, access and write times of a stat result as FILETIMEs. Linux keeps no birth time in
   struct stat, so creation falls back to the change time there. */
static void rt_stat_times(const struct stat *st, uint64_t *create, uint64_t *access, uint64_t *write, uint64_t *change) {
#ifdef __APPLE__
    *create = rt_ts_to_ft(st->st_birthtimespec.tv_sec, st->st_birthtimespec.tv_nsec);
    *access = rt_ts_to_ft(st->st_atimespec.tv_sec, st->st_atimespec.tv_nsec);
    *write = rt_ts_to_ft(st->st_mtimespec.tv_sec, st->st_mtimespec.tv_nsec);
    *change = rt_ts_to_ft(st->st_ctimespec.tv_sec, st->st_ctimespec.tv_nsec);
#else
    *create = rt_ts_to_ft(st->st_ctim.tv_sec, st->st_ctim.tv_nsec);
    *access = rt_ts_to_ft(st->st_atim.tv_sec, st->st_atim.tv_nsec);
    *write = rt_ts_to_ft(st->st_mtim.tv_sec, st->st_mtim.tv_nsec);
    *change = rt_ts_to_ft(st->st_ctim.tv_sec, st->st_ctim.tv_nsec);
#endif
    if (*create > *write && *write) *create = *write;
}

/* FILE_ATTRIBUTE_* for a directory entry. lst is the entry itself (lstat), st what it points to.
   Names starting with "." are hidden, as the Finder treats them. */
static uint32_t rt_attrs_from_stat(const char *name, const struct stat *lst, const struct stat *st) {
    uint32_t a = 0;
    if (S_ISLNK(lst->st_mode)) {
        a |= 0x400u; /* FILE_ATTRIBUTE_REPARSE_POINT */
        if (st && S_ISDIR(st->st_mode)) a |= 0x10u;
    } else if (S_ISDIR(lst->st_mode)) {
        a |= 0x10u;
    } else if (!(lst->st_mode & S_IWUSR)) {
        a |= 0x1u; /* READONLY */
    }
    const char *base = name ? strrchr(name, '/') : NULL;
    base = base ? base + 1 : name;
    if (base && base[0] == '.' && strcmp(base, ".") != 0 && strcmp(base, "..") != 0) a |= 0x2u;
#ifdef __APPLE__
    if (lst->st_flags & UF_HIDDEN) a |= 0x2u;
#endif
    if (a == 0) a = 0x80u; /* NORMAL */
    return a;
}

static uint32_t rt_path_attrs(const char *host, struct stat *lst_out, bool *ok) {
    struct stat lst, st;
    *ok = false;
    if (lstat(host, &lst) != 0) return 0;
    bool have_target = S_ISLNK(lst.st_mode) ? stat(host, &st) == 0 : (st = lst, true);
    if (lst_out) *lst_out = lst;
    *ok = true;
    return rt_attrs_from_stat(host, &lst, have_target ? &st : NULL);
}

/* Map a Windows path, reporting ERROR_FILE_NOT_FOUND or ERROR_PATH_NOT_FOUND like Windows. */
static bool rt_map_existing(const char *win, char *host, size_t cap, struct stat *lst) {
    if (!win) { g_last_error = 87; return false; }
    if (!rt_map_win_path(win, host, cap)) return false;
    if (lstat(host, lst) != 0) { g_last_error = (errno == ENOENT || errno == ENOTDIR) ? rt_enoent_error(host) : rt_errno_to_win32(errno); return false; }
    return true;
}

/* rt_map_existing for the attribute queries program searches make: a missing "tool.exe" that is
   a native "tool" names that program (see rt_native_exe_alias). */
static bool rt_map_existing_program(const char *win, char *host, size_t cap, struct stat *lst) {
    if (rt_map_existing(win, host, cap, lst)) return true;
    char alias[2048];
    if (g_last_error != 2 || !rt_native_exe_alias(host, alias, sizeof(alias)) || lstat(alias, lst) != 0) return false;
    snprintf(host, cap, "%s", alias);
    g_last_error = 0;
    return true;
}

/* --- Directory search --- */
/* FindFirstFile turns "?" into DOS_QM (">"), "*" before "." into DOS_STAR ("<") and "." before
   "?", "*" or the end into DOS_DOT ("\""), then matches like FsRtlIsNameInExpression. "*.*"
   matches every name, and "*." names without an extension. */
static void rt_dos_pattern(const char *in, char *out, size_t cap) {
    if (strcmp(in, "*.*") == 0) { snprintf(out, cap, "*"); return; }
    size_t o = 0;
    for (size_t i = 0; in[i] && o + 1 < cap; i++) {
        char ch = in[i];
        if (ch == '?') ch = '>';
        else if (ch == '*' && in[i + 1] == '.') ch = '<';
        else if (ch == '.' && (in[i + 1] == '?' || in[i + 1] == '*' || in[i + 1] == '\0')) ch = '"';
        out[o++] = ch;
    }
    out[o] = '\0';
}

static bool rt_dos_match(const char *p, const char *s, bool ci) {
    for (;;) {
        char pc = *p;
        if (pc == '\0') return *s == '\0';
        if (pc == '*') {
            p++;
            if (!*p) return true;
            for (const char *t = s; ; t++) { if (rt_dos_match(p, t, ci)) return true; if (!*t) return false; }
        }
        if (pc == '<') {
            /* DOS_STAR: any run of characters that does not pass the name's last dot. */
            p++;
            const char *last_dot = strrchr(s, '.');
            for (const char *t = s; ; t++) {
                if (rt_dos_match(p, t, ci)) return true;
                if (!*t || (last_dot && t >= last_dot)) return false;
            }
        }
        if (pc == '>') {
            /* DOS_QM: one character, or nothing at a dot or the end of the name. */
            p++;
            if (*s != '\0' && *s != '.') s++;
            continue;
        }
        if (pc == '"') {
            /* DOS_DOT: a dot, or nothing at the end of the name. */
            p++;
            if (*s == '.') { s++; continue; }
            if (*s == '\0') continue;
            return false;
        }
        if (!*s) return false;
        char a = pc, b = *s;
        if (ci) { a = (char)tolower((unsigned char)a); b = (char)tolower((unsigned char)b); }
        if (a != b) return false;
        p++; s++;
    }
}

#define RT_FIND_MAGIC 0x52544649ULL
typedef struct {
    uint64_t magic;
    DIR *dir;
    char dir_path[2048];
    char pattern[512];
    bool case_sensitive, dirs_only, at_root, stream;
    int stream_pos;
} RtFind;

static void rt_fill_find_data(const char *dir, const char *name, uint8_t *d, bool wide) {
    memset(d, 0, wide ? 592 : 320);
    char full[4096];
    snprintf(full, sizeof(full), "%s%s%s", dir, (dir[0] && dir[strlen(dir) - 1] == '/') ? "" : "/", name);
    struct stat lst, st;
    uint32_t attrs = 0x80u, tag = 0;
    if (lstat(full, &lst) == 0) {
        bool have_target = S_ISLNK(lst.st_mode) ? stat(full, &st) == 0 : (st = lst, true);
        attrs = rt_attrs_from_stat(name, &lst, have_target ? &st : NULL);
        if (S_ISLNK(lst.st_mode)) tag = 0xA000000Cu; /* IO_REPARSE_TAG_SYMLINK */
        uint64_t ct, at, wt, cht;
        rt_stat_times(&lst, &ct, &at, &wt, &cht);
        memcpy(d + 4, &ct, 8); memcpy(d + 12, &at, 8); memcpy(d + 20, &wt, 8);
        if (!S_ISDIR(lst.st_mode) && !S_ISLNK(lst.st_mode)) {
            uint32_t hi = (uint32_t)((uint64_t)lst.st_size >> 32), lo = (uint32_t)(uint64_t)lst.st_size;
            memcpy(d + 28, &hi, 4); memcpy(d + 32, &lo, 4);
        }
    }
    memcpy(d, &attrs, 4);
    memcpy(d + 36, &tag, 4);
    if (wide) rt_utf8_to_utf16_n(name, -1, (uint16_t*)(void*)(d + 44), 260);
    else snprintf((char*)d + 44, 260, "%s", name);
}

static bool rt_find_next(RtFind *f, uint8_t *data, bool wide) {
    struct dirent *de;
    while ((de = readdir(f->dir)) != NULL) {
        if (f->at_root && (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)) continue;
        if (!rt_dos_match(f->pattern, de->d_name, !f->case_sensitive)) continue;
        if (f->dirs_only) {
            char full[4096]; struct stat st;
            snprintf(full, sizeof(full), "%s/%s", f->dir_path, de->d_name);
            if (stat(full, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        }
        rt_fill_find_data(f->dir_path, de->d_name, data, wide);
        return true;
    }
    return false;
}

/* FindFirstFileEx: info level is ignored (no short names exist); search_op 1 limits the search
   to directories; flags bit 1 makes it case sensitive. */
static uint64_t rt_win_find_first(const char *pat, uint8_t *data, bool wide, int search_op, uint32_t flags) {
    if (!pat || !data) { g_last_error = 87; return RT_INVALID_HANDLE; }
    size_t plen = strlen(pat);
    if (plen == 0 || rt_is_path_sep(pat[plen - 1])) { g_last_error = 2; return RT_INVALID_HANDLE; }
    char mapped[2048];
    if (!rt_map_win_path(pat, mapped, sizeof(mapped))) return RT_INVALID_HANDLE;
    RtFind *f = (RtFind*)calloc(1, sizeof(RtFind));
    if (!f) { g_last_error = 8; return RT_INVALID_HANDLE; }
    f->magic = RT_FIND_MAGIC;
    char *slash = strrchr(mapped, '/');
    const char *leaf = slash ? slash + 1 : mapped;
    if (slash == mapped) snprintf(f->dir_path, sizeof(f->dir_path), "/");
    else if (slash) snprintf(f->dir_path, sizeof(f->dir_path), "%.*s", (int)(slash - mapped), mapped);
    else snprintf(f->dir_path, sizeof(f->dir_path), ".");
    rt_dos_pattern(leaf, f->pattern, sizeof(f->pattern));
    f->at_root = strcmp(f->dir_path, "/") == 0;
    f->case_sensitive = (flags & 1u) != 0;
    f->dirs_only = search_op == 1;
    f->dir = opendir(f->dir_path);
    if (!f->dir) {
        uint32_t e = (errno == ENOENT || errno == ENOTDIR) ? 3u : rt_errno_to_win32(errno);
        free(f); g_last_error = e; return RT_INVALID_HANDLE;
    }
    if (!rt_find_next(f, data, wide)) {
        closedir(f->dir); free(f); g_last_error = 2; return RT_INVALID_HANDLE;
    }
    g_last_error = 0;
    return (uint64_t)(uintptr_t)f;
}

static RtFind *rt_find_get(uint64_t h) {
    if (h == 0 || h == RT_INVALID_HANDLE || (h >= 0x1000 && h < 0x10000000ULL)) return NULL;
    RtFind *f = (RtFind*)(uintptr_t)h;
    return f->magic == RT_FIND_MAGIC ? f : NULL;
}

static uint64_t rt_win_find_next(uint64_t h, uint8_t *data, bool wide) {
    RtFind *f = rt_find_get(h);
    if (!f || f->stream || !data) { g_last_error = 6; return 0; }
    if (rt_find_next(f, data, wide)) return 1;
    g_last_error = 18; /* ERROR_NO_MORE_FILES */
    return 0;
}

static uint64_t rt_win_find_close(uint64_t h) {
    RtFind *f = rt_find_get(h);
    if (!f) { g_last_error = 6; return 0; }
    if (f->dir) closedir(f->dir);
    f->magic = 0;
    free(f);
    return 1;
}

/* FindFirstStreamW: a Mac file has one data stream, "::$DATA". */
static uint64_t rt_win_find_first_stream(const char *path, uint8_t *data) {
    char host[2048]; struct stat lst;
    if (!data) { g_last_error = 87; return RT_INVALID_HANDLE; }
    if (!rt_map_existing(path, host, sizeof(host), &lst)) return RT_INVALID_HANDLE;
    struct stat st;
    if (stat(host, &st) != 0 || S_ISDIR(st.st_mode)) { g_last_error = 38; return RT_INVALID_HANDLE; } /* ERROR_HANDLE_EOF */
    RtFind *f = (RtFind*)calloc(1, sizeof(RtFind));
    if (!f) { g_last_error = 8; return RT_INVALID_HANDLE; }
    f->magic = RT_FIND_MAGIC; f->stream = true;
    int64_t sz = (int64_t)st.st_size;
    memset(data, 0, 8 + 2 * (260 + 36));
    memcpy(data, &sz, 8);
    rt_utf8_to_utf16_n("::$DATA", -1, (uint16_t*)(void*)(data + 8), 296);
    return (uint64_t)(uintptr_t)f;
}

/* --- Attributes --- */
static uint64_t rt_win_get_attrs(const char *path) {
    char host[2048]; struct stat lst;
    if (!rt_map_existing_program(path, host, sizeof(host), &lst)) return 0xFFFFFFFFULL;
    bool ok; uint32_t a = rt_path_attrs(host, NULL, &ok);
    return ok ? a : 0xFFFFFFFFULL;
}

/* WIN32_FILE_ATTRIBUTE_DATA (36 bytes). */
static uint64_t rt_win_get_attrs_ex(const char *path, uint32_t level, uint8_t *info) {
    if (level != 0 || !info) { g_last_error = 87; return 0; }
    char host[2048]; struct stat lst;
    if (!rt_map_existing_program(path, host, sizeof(host), &lst)) return 0;
    bool ok; uint32_t a = rt_path_attrs(host, NULL, &ok);
    struct stat st;
    if (stat(host, &st) != 0) st = lst;
    uint64_t ct, at, wt, cht;
    rt_stat_times(&lst, &ct, &at, &wt, &cht);
    memset(info, 0, 36);
    memcpy(info, &a, 4);
    memcpy(info + 4, &ct, 8); memcpy(info + 12, &at, 8); memcpy(info + 20, &wt, 8);
    if (!S_ISDIR(lst.st_mode) && !S_ISLNK(lst.st_mode)) {
        uint32_t hi = (uint32_t)((uint64_t)lst.st_size >> 32), lo = (uint32_t)(uint64_t)lst.st_size;
        memcpy(info + 28, &hi, 4); memcpy(info + 32, &lo, 4);
    }
    return 1;
}

/* READONLY toggles the write permission bits; HIDDEN sets the Finder's hidden flag on the Mac.
   The other attributes (ARCHIVE, NORMAL, NOT_CONTENT_INDEXED, ...) have no host meaning. */
static uint64_t rt_win_set_attrs(const char *path, uint32_t attrs) {
    char host[2048]; struct stat lst;
    if (!rt_map_existing(path, host, sizeof(host), &lst)) return 0;
    if (!S_ISDIR(lst.st_mode) && !S_ISLNK(lst.st_mode)) {
        mode_t m = lst.st_mode & 07777;
        mode_t nm = (attrs & 1u) ? (m & ~(mode_t)0222) : (m | S_IWUSR);
        if (nm != m && chmod(host, nm) != 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
    }
#ifdef __APPLE__
    uint32_t fl = lst.st_flags;
    uint32_t nfl = (attrs & 2u) ? (fl | UF_HIDDEN) : (fl & ~(uint32_t)UF_HIDDEN);
    if (nfl != fl && lchflags(host, nfl) != 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
#endif
    return 1;
}

/* --- Information by handle --- */
static bool rt_fd_host_path(int fd, char *out, size_t cap) {
#ifdef __APPLE__
    char buf[MAXPATHLEN];
    if (fcntl(fd, F_GETPATH, buf) == -1) return false;
    snprintf(out, cap, "%s", buf);
    return true;
#else
    char link[64];
    snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    ssize_t n = readlink(link, out, cap - 1);
    if (n <= 0) return false;
    out[n] = '\0';
    size_t len = (size_t)n;
    if (len > 10 && strcmp(out + len - 10, " (deleted)") == 0) out[len - 10] = '\0';
    return out[0] == '/';
#endif
}

static int rt_fd_stat(uint64_t h, struct stat *st, uint32_t *attrs, uint32_t *tag) {
    int fd = rt_handle_to_fd(h);
    if (fd < 0 || fstat(fd, st) != 0) { g_last_error = 6; return -1; }
    char path[2048] = "";
    rt_fd_host_path(fd, path, sizeof(path));
    struct stat target;
    bool have_target = S_ISLNK(st->st_mode) ? (path[0] && stat(path, &target) == 0) : (target = *st, true);
    if (attrs) *attrs = rt_attrs_from_stat(path[0] ? path : NULL, st, have_target ? &target : NULL);
    if (tag) *tag = S_ISLNK(st->st_mode) ? 0xA000000Cu : 0u;
    return fd;
}

/* BY_HANDLE_FILE_INFORMATION (52 bytes). */
static uint64_t rt_win_file_info_by_handle(uint64_t h, uint8_t *info) {
    struct stat st; uint32_t a;
    if (!info) { g_last_error = 998; return 0; }
    if (rt_fd_stat(h, &st, &a, NULL) < 0) return 0;
    uint64_t ct, at, wt, cht;
    rt_stat_times(&st, &ct, &at, &wt, &cht);
    memset(info, 0, 52);
    memcpy(info, &a, 4);
    memcpy(info + 4, &ct, 8); memcpy(info + 12, &at, 8); memcpy(info + 20, &wt, 8);
    uint32_t serial = (uint32_t)st.st_dev;
    uint64_t sz = S_ISDIR(st.st_mode) ? 0 : (uint64_t)st.st_size;
    uint32_t hi = (uint32_t)(sz >> 32), lo = (uint32_t)sz, nl = (uint32_t)st.st_nlink;
    uint32_t ih = (uint32_t)((uint64_t)st.st_ino >> 32), il = (uint32_t)(uint64_t)st.st_ino;
    memcpy(info + 28, &serial, 4); memcpy(info + 32, &hi, 4); memcpy(info + 36, &lo, 4);
    memcpy(info + 40, &nl, 4); memcpy(info + 44, &ih, 4); memcpy(info + 48, &il, 4);
    return 1;
}

static uint64_t rt_win_get_file_time(uint64_t h, uint8_t *create, uint8_t *access, uint8_t *write) {
    struct stat st;
    if (rt_fd_stat(h, &st, NULL, NULL) < 0) return 0;
    uint64_t ct, at, wt, cht;
    rt_stat_times(&st, &ct, &at, &wt, &cht);
    if (create) memcpy(create, &ct, 8);
    if (access) memcpy(access, &at, 8);
    if (write) memcpy(write, &wt, 8);
    return 1;
}

/* GetFileInformationByHandleEx for the basic, standard, name, attribute tag, ID, compression
   and alignment classes. */
static uint64_t rt_win_file_info_ex(uint64_t h, uint32_t cls, uint8_t *buf, uint32_t size) {
    struct stat st; uint32_t a, tag;
    if (!buf) { g_last_error = 998; return 0; }
    int fd = rt_fd_stat(h, &st, &a, &tag);
    if (fd < 0) return 0;
    uint64_t ct, at, wt, cht;
    rt_stat_times(&st, &ct, &at, &wt, &cht);
    uint64_t sz = S_ISDIR(st.st_mode) ? 0 : (uint64_t)st.st_size;
    switch (cls) {
    case 0: /* FileBasicInfo */
        if (size < 40) { g_last_error = 24; return 0; }
        memset(buf, 0, 40);
        memcpy(buf, &ct, 8); memcpy(buf + 8, &at, 8); memcpy(buf + 16, &wt, 8); memcpy(buf + 24, &cht, 8);
        memcpy(buf + 32, &a, 4);
        return 1;
    case 1: { /* FileStandardInfo */
        if (size < 24) { g_last_error = 24; return 0; }
        memset(buf, 0, 24);
        uint64_t alloc = S_ISDIR(st.st_mode) ? 0 : (uint64_t)st.st_blocks * 512ULL;
        uint32_t nl = (uint32_t)st.st_nlink;
        memcpy(buf, &alloc, 8); memcpy(buf + 8, &sz, 8); memcpy(buf + 16, &nl, 4);
        buf[21] = S_ISDIR(st.st_mode) ? 1 : 0;
        return 1;
    }
    case 2: { /* FileNameInfo: the path without the drive */
        char path[2048];
        if (!rt_fd_host_path(fd, path, sizeof(path))) { g_last_error = 6; return 0; }
        for (char *p = path; *p; p++) if (*p == '/') *p = '\\';
        size_t need = rt_utf8_to_utf16_n(path, -1, NULL, 0) - 1;
        uint32_t bytes = (uint32_t)(need * 2);
        if (size < 4) { g_last_error = 24; return 0; }
        memcpy(buf, &bytes, 4);
        if (size < 4 + bytes) { g_last_error = 234; return 0; } /* ERROR_MORE_DATA */
        uint16_t *w = (uint16_t*)malloc((need + 1) * 2);
        if (!w) { g_last_error = 8; return 0; }
        rt_utf8_to_utf16_n(path, -1, w, need + 1);
        memcpy(buf + 4, w, bytes);
        free(w);
        return 1;
    }
    case 9: /* FileAttributeTagInfo */
        if (size < 8) { g_last_error = 24; return 0; }
        memcpy(buf, &a, 4); memcpy(buf + 4, &tag, 4);
        return 1;
    case 8: /* FileCompressionInfo: nothing is compressed */
        if (size < 16) { g_last_error = 24; return 0; }
        memset(buf, 0, 16); memcpy(buf, &sz, 8);
        return 1;
    case 17: /* FileAlignmentInfo */
        if (size < 4) { g_last_error = 24; return 0; }
        memset(buf, 0, 4);
        return 1;
    case 18: { /* FileIdInfo */
        if (size < 24) { g_last_error = 24; return 0; }
        memset(buf, 0, 24);
        uint64_t vol = (uint64_t)st.st_dev, ino = (uint64_t)st.st_ino;
        memcpy(buf, &vol, 8); memcpy(buf + 8, &ino, 8);
        return 1;
    }
    default:
        g_last_error = 87;
        return 0;
    }
}

static uint64_t rt_win_set_file_info(uint64_t h, uint32_t cls, const uint8_t *buf, uint32_t size) {
    int fd = rt_handle_to_fd(h);
    if (fd < 0) { g_last_error = 6; return 0; }
    if (!buf) { g_last_error = 998; return 0; }
    char path[2048];
    switch (cls) {
    case 0: { /* FileBasicInfo: zero leaves a time unchanged */
        if (size < 40) { g_last_error = 24; return 0; }
        uint64_t at = 0, wt = 0; uint32_t attrs = 0;
        memcpy(&at, buf + 8, 8); memcpy(&wt, buf + 16, 8); memcpy(&attrs, buf + 32, 4);
        struct timespec ts[2];
        if (!rt_ft_to_ts(at, &ts[0]) || at == ~0ULL) { ts[0].tv_sec = 0; ts[0].tv_nsec = UTIME_OMIT; }
        if (!rt_ft_to_ts(wt, &ts[1]) || wt == ~0ULL) { ts[1].tv_sec = 0; ts[1].tv_nsec = UTIME_OMIT; }
        if ((ts[0].tv_nsec != UTIME_OMIT || ts[1].tv_nsec != UTIME_OMIT) && futimens(fd, ts) != 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
        if (attrs) {
            char win[2048];
            if (rt_fd_host_path(fd, path, sizeof(path)) && rt_host_to_win_path(path, win, sizeof(win))) return rt_win_set_attrs(win, attrs);
        }
        return 1;
    }
    case 3: { /* FileRenameInfo */
        if (size < 20) { g_last_error = 24; return 0; }
        uint32_t replace = buf[0], nbytes = 0;
        memcpy(&nbytes, buf + 16, 4);
        if (size < 20 + nbytes) { g_last_error = 24; return 0; }
        uint16_t *w = (uint16_t*)calloc(nbytes / 2 + 1, 2);
        char name[2048], dst[2048];
        if (!w) { g_last_error = 8; return 0; }
        memcpy(w, buf + 20, nbytes);
        bool ok = rt_utf16_to_utf8(w, name, sizeof(name));
        free(w);
        if (!ok || !rt_map_win_path(name, dst, sizeof(dst)) || !rt_fd_host_path(fd, path, sizeof(path))) { g_last_error = ok ? g_last_error : 206; return 0; }
        struct stat dst_st;
        if (!replace && lstat(dst, &dst_st) == 0) { g_last_error = 183; return 0; }
        if (rename(path, dst) != 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
        /* A delete-on-close mark follows the file to its new name. */
        pthread_mutex_lock(&g_fd_delete_mu);
        bool marked = fd < 4096 && g_fd_delete_path[fd] != NULL;
        pthread_mutex_unlock(&g_fd_delete_mu);
        if (marked) rt_set_delete_on_close(fd, dst);
        return 1;
    }
    case 4: /* FileDispositionInfo */
    case 21: { /* FileDispositionInfoEx: flags 1 = delete, 2 = POSIX semantics (unlink now) */
        uint32_t flags = 0;
        if (cls == 4) flags = buf[0] ? 1u : 0u; else { if (size < 4) { g_last_error = 24; return 0; } memcpy(&flags, buf, 4); }
        if (!rt_fd_host_path(fd, path, sizeof(path))) { g_last_error = 6; return 0; }
        if (!(flags & 1u)) { rt_set_delete_on_close(fd, NULL); return 1; }
        struct stat st;
        if (fstat(fd, &st) == 0 && S_ISDIR(st.st_mode)) {
            DIR *d = opendir(path);
            struct dirent *de; bool empty = true;
            while (d && (de = readdir(d)) != NULL) if (strcmp(de->d_name, ".") && strcmp(de->d_name, "..")) { empty = false; break; }
            if (d) closedir(d);
            if (!empty) { g_last_error = 145; return 0; } /* ERROR_DIR_NOT_EMPTY */
            if (flags & 2u) { if (rmdir(path) != 0) { g_last_error = rt_errno_to_win32(errno); return 0; } return 1; }
        } else if (flags & 2u) {
            if (unlink(path) != 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
            return 1;
        }
        rt_set_delete_on_close(fd, path);
        return 1;
    }
    case 5: { /* FileAllocationInfo: allocation below the end of file truncates */
        if (size < 8) { g_last_error = 24; return 0; }
        int64_t alloc = 0; memcpy(&alloc, buf, 8);
        struct stat st;
        if (fstat(fd, &st) == 0 && alloc < st.st_size && ftruncate(fd, alloc) != 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
        return 1;
    }
    case 6: { /* FileEndOfFileInfo */
        if (size < 8) { g_last_error = 24; return 0; }
        int64_t eof = 0; memcpy(&eof, buf, 8);
        if (eof < 0 || ftruncate(fd, eof) != 0) { g_last_error = eof < 0 ? 87u : rt_errno_to_win32(errno); return 0; }
        return 1;
    }
    default:
        g_last_error = 87;
        return 0;
    }
}

/* GetFinalPathNameByHandle: VOLUME_NAME_DOS gives "\\?\C:\...", GUID the volume GUID path, NT the
   device path and NONE the path without a volume. */
#define RT_VOLUME_GUID "\\\\?\\Volume{726f7365-7474-6f73-742d-766f6c756d65}\\"
static uint64_t rt_win_final_path(uint64_t h, void *buf, uint32_t cap, uint32_t flags, bool wide) {
    int fd = rt_handle_to_fd(h);
    char host[2048], out[2200];
    if (fd < 0 || !rt_fd_host_path(fd, host, sizeof(host))) { g_last_error = 6; return 0; }
    char win[2100];
    snprintf(win, sizeof(win), "%s", host);
    for (char *p = win; *p; p++) if (*p == '/') *p = '\\';
    switch (flags & 7u) {
    case 0: snprintf(out, sizeof(out), "\\\\?\\C:%s", win); break;
    case 1: snprintf(out, sizeof(out), "%.*s%s", (int)strlen(RT_VOLUME_GUID) - 1, RT_VOLUME_GUID, win); break;
    case 2: snprintf(out, sizeof(out), "\\Device\\HarddiskVolume1%s", win); break;
    case 4: snprintf(out, sizeof(out), "%s", win); break;
    default: g_last_error = 87; return 0;
    }
    return rt_return_str(out, cap, buf, wide);
}

/* --- Moves, copies, links, directories --- */
static uint32_t rt_copy_fd(int in, int out) {
    char buf[65536];
    for (;;) {
        ssize_t n = read(in, buf, sizeof(buf));
        if (n < 0) { if (errno == EINTR) continue; return rt_errno_to_win32(errno); }
        if (n == 0) return 0;
        if (!rt_write_all(out, buf, (size_t)n)) return rt_errno_to_win32(errno);
    }
}

/* CopyFile: contents, permissions and the last write time, like Windows. */
static uint64_t rt_win_copy_file(const char *src, const char *dst, bool fail_if_exists) {
    char hs[2048], hd[2048]; struct stat lst;
    if (!rt_map_existing(src, hs, sizeof(hs), &lst)) return 0;
    if (!dst || !rt_map_win_path(dst, hd, sizeof(hd))) { if (!dst) g_last_error = 87; return 0; }
    int in = open(hs, O_RDONLY);
    if (in < 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
    struct stat st;
    if (fstat(in, &st) != 0 || S_ISDIR(st.st_mode)) { close(in); g_last_error = 5; return 0; }
    struct stat dst_st;
    if (stat(hd, &dst_st) == 0 && dst_st.st_dev == st.st_dev && dst_st.st_ino == st.st_ino) { close(in); g_last_error = 32; return 0; }
    int out = open(hd, O_WRONLY | O_CREAT | (fail_if_exists ? O_EXCL : O_TRUNC), st.st_mode & 0777);
    if (out < 0) {
        int e = errno; close(in);
        g_last_error = (e == EEXIST) ? 80u : (e == EISDIR) ? 5u : (e == ENOENT) ? 3u : rt_errno_to_win32(e);
        return 0;
    }
    uint32_t err = rt_copy_fd(in, out);
    fchmod(out, st.st_mode & 07777);
    struct timespec ts[2];
#ifdef __APPLE__
    ts[0] = st.st_atimespec; ts[1] = st.st_mtimespec;
#else
    ts[0] = st.st_atim; ts[1] = st.st_mtim;
#endif
    futimens(out, ts);
    close(in);
    if (close(out) != 0 && !err) err = rt_errno_to_win32(errno);
    if (err) { unlink(hd); g_last_error = err; return 0; }
    return 1;
}

/* MoveFileEx: MOVEFILE_REPLACE_EXISTING (1), COPY_ALLOWED (2) across volumes; a move at the next
   boot (4) is not possible here. */
static uint64_t rt_win_move_file(const char *src, const char *dst, uint32_t flags) {
    if (flags & 4u) { g_last_error = 50; return 0; }
    char hs[2048], hd[2048]; struct stat lst;
    if (!rt_map_existing(src, hs, sizeof(hs), &lst)) return 0;
    if (!dst) { g_last_error = 87; return 0; }
    if (!rt_map_win_path(dst, hd, sizeof(hd))) return 0;
    struct stat dst_st;
    bool dst_exists = lstat(hd, &dst_st) == 0;
    bool same = dst_exists && dst_st.st_dev == lst.st_dev && dst_st.st_ino == lst.st_ino;
    if (dst_exists && !same) {
        /* shortcut: the existence check and rename are two steps; use renamex_np/renameat2 with
           an exclusive flag if a race here ever matters. */
        if (!(flags & 1u)) { g_last_error = 183; return 0; } /* ERROR_ALREADY_EXISTS */
        if (S_ISDIR(dst_st.st_mode)) { g_last_error = 5; return 0; }
    }
    if (rename(hs, hd) == 0) return 1;
    if (errno == EXDEV && (flags & 2u) && !S_ISDIR(lst.st_mode)) {
        if (!rt_win_copy_file(src, dst, false)) return 0;
        if (unlink(hs) != 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
        return 1;
    }
    g_last_error = rt_errno_to_win32(errno);
    return 0;
}

/* ReplaceFile: the replacement takes the replaced file's name; the old file becomes the backup. */
static uint64_t rt_win_replace_file(const char *replaced, const char *replacement, const char *backup) {
    char hr[2048], hn[2048], hb[2048]; struct stat st;
    if (!rt_map_existing(replaced, hr, sizeof(hr), &st)) { g_last_error = 1176; return 0; } /* ERROR_UNABLE_TO_REMOVE_REPLACED */
    if (!rt_map_existing(replacement, hn, sizeof(hn), &st)) return 0;
    if (backup) {
        if (!rt_map_win_path(backup, hb, sizeof(hb))) return 0;
        if (rename(hr, hb) != 0) { g_last_error = 1177; return 0; } /* ERROR_UNABLE_TO_MOVE_REPLACEMENT */
    }
    if (rename(hn, hr) != 0) { g_last_error = 1177; return 0; }
    return 1;
}

static uint64_t rt_win_remove_directory(const char *path) {
    char host[2048]; struct stat lst;
    if (!rt_map_existing(path, host, sizeof(host), &lst)) return 0;
    if (!S_ISDIR(lst.st_mode)) { g_last_error = 267; return 0; } /* ERROR_DIRECTORY */
    if (rmdir(host) != 0) { g_last_error = (errno == EEXIST) ? 145u : rt_errno_to_win32(errno); return 0; }
    return 1;
}

static uint64_t rt_win_create_hard_link(const char *link_name, const char *existing) {
    char hl[2048], he[2048]; struct stat lst;
    if (!rt_map_existing(existing, he, sizeof(he), &lst)) return 0;
    if (!link_name || !rt_map_win_path(link_name, hl, sizeof(hl))) { if (!link_name) g_last_error = 87; return 0; }
    if (S_ISDIR(lst.st_mode)) { g_last_error = 5; return 0; }
    if (link(he, hl) != 0) { g_last_error = (errno == EEXIST) ? 183u : rt_errno_to_win32(errno); return 0; }
    return 1;
}

/* CreateSymbolicLink: relative targets stay relative (separators become "/"), absolute ones are
   mapped to host paths. The directory flag only matters to Windows. */
static uint64_t rt_win_create_symlink(const char *link_name, const char *target, uint32_t flags) {
    (void)flags;
    char hl[2048], ht[2048];
    if (!link_name || !target) { g_last_error = 87; return 0; }
    if (!rt_map_win_path(link_name, hl, sizeof(hl))) return 0;
    bool absolute = rt_is_path_sep(target[0]) || (isalpha((unsigned char)target[0]) && target[1] == ':');
    if (absolute) { if (!rt_map_win_path(target, ht, sizeof(ht))) return 0; }
    else { snprintf(ht, sizeof(ht), "%s", target); for (char *p = ht; *p; p++) if (*p == '\\') *p = '/'; }
    if (symlink(ht, hl) != 0) { g_last_error = (errno == EEXIST) ? 183u : rt_errno_to_win32(errno); return 0; }
    return 1;
}

/* FSCTL_GET_REPARSE_POINT on a symbolic link opened with FILE_FLAG_OPEN_REPARSE_POINT. */
static uint64_t rt_win_device_io_control(uint64_t h, uint32_t code, uint8_t *out, uint32_t out_size, uint32_t *returned) {
    int fd = rt_handle_to_fd(h);
    if (fd < 0) { g_last_error = 6; return 0; }
    if (code != 0x000900A8u) { g_last_error = 1; return 0; } /* ERROR_INVALID_FUNCTION */
    struct stat st;
    char target[2048];
    ssize_t n = -1;
    if (fstat(fd, &st) == 0 && S_ISLNK(st.st_mode)) {
#ifdef __APPLE__
        char path[2048];
        if (rt_fd_host_path(fd, path, sizeof(path))) n = readlink(path, target, sizeof(target) - 1);
#else
        n = readlinkat(fd, "", target, sizeof(target) - 1);
#endif
    }
    if (n < 0) { g_last_error = 4390; return 0; } /* ERROR_NOT_A_REPARSE_POINT */
    target[n] = '\0';
    char win[2100];
    bool relative = target[0] != '/';
    if (relative) { snprintf(win, sizeof(win), "%s", target); for (char *p = win; *p; p++) if (*p == '/') *p = '\\'; }
    else if (!rt_host_to_win_path(target, win, sizeof(win))) { g_last_error = 122; return 0; }
    char subst[2200];
    if (relative) snprintf(subst, sizeof(subst), "%s", win); else snprintf(subst, sizeof(subst), "\\??\\%s", win);
    size_t sl = rt_utf8_to_utf16_n(subst, -1, NULL, 0) - 1, pl = rt_utf8_to_utf16_n(win, -1, NULL, 0) - 1;
    size_t need = 20 + 2 * (sl + pl);
    if (!out || out_size < need) { g_last_error = 234; if (returned) *returned = 0; return 0; }
    memset(out, 0, need);
    uint32_t tagv = 0xA000000Cu, flagv = relative ? 1u : 0u;
    uint16_t data_len = (uint16_t)(need - 8), so = 0, sb = (uint16_t)(2 * sl), po = (uint16_t)(2 * sl), pb = (uint16_t)(2 * pl);
    memcpy(out, &tagv, 4); memcpy(out + 4, &data_len, 2);
    memcpy(out + 8, &so, 2); memcpy(out + 10, &sb, 2); memcpy(out + 12, &po, 2); memcpy(out + 14, &pb, 2);
    memcpy(out + 16, &flagv, 4);
    rt_utf8_to_utf16_n(subst, -1, (uint16_t*)(void*)(out + 20), sl + 1);
    uint16_t *pw = (uint16_t*)malloc((pl + 1) * 2);
    if (pw) { rt_utf8_to_utf16_n(win, -1, pw, pl + 1); memcpy(out + 20 + 2 * sl, pw, 2 * pl); free(pw); }
    if (returned) *returned = (uint32_t)need;
    return 1;
}

/* --- Paths --- */
static uint64_t rt_win_full_path_name(const char *name, uint32_t cap, void *buf, uint64_t *file_part, bool wide) {
    char full[2048];
    if (!name) { g_last_error = 87; return 0; }
    if (!rt_win_full_path(name, full, sizeof(full))) return 0;
    uint64_t r = rt_return_str(full, cap, buf, wide);
    if (file_part && buf && r < cap) {
        if (wide) {
            uint16_t *last = (uint16_t*)buf;
            for (uint16_t *p = (uint16_t*)buf; *p; p++) if (*p == '\\') last = p + 1;
            *file_part = *last ? (uint64_t)(uintptr_t)last : 0;
        } else {
            char *last = (char*)buf;
            for (char *p = (char*)buf; *p; p++) if (*p == '\\') last = p + 1;
            *file_part = *last ? (uint64_t)(uintptr_t)last : 0;
        }
    }
    return r;
}

/* No 8.3 names exist, so the long and short forms of an existing path are the path itself. */
static uint64_t rt_win_long_short_path(const char *in, void *buf, uint32_t cap, bool wide) {
    char host[2048]; struct stat lst;
    if (!rt_map_existing(in, host, sizeof(host), &lst)) return 0;
    return rt_return_str(in, cap, buf, wide);
}

static uint64_t rt_win_temp_path(uint32_t cap, void *buf, bool wide) {
    const char *host_tmp = getenv("TMPDIR");
    if (!host_tmp || host_tmp[0] != '/') host_tmp = "/tmp";
    char win_tmp[2048];
    if (!rt_host_to_win_path(host_tmp, win_tmp, sizeof(win_tmp) - 1)) { g_last_error = 206; return 0; }
    size_t n = strlen(win_tmp);
    if (win_tmp[n - 1] != '\\') { win_tmp[n] = '\\'; win_tmp[n + 1] = '\0'; }
    return rt_return_str(win_tmp, cap, buf, wide);
}

/* GetTempFileName: "<dir>\<first 3 of prefix><hex>.TMP"; unique 0 picks a free number and creates
   the file. Returns the number used. */
static uint64_t rt_win_temp_file_name(const char *dir, const char *prefix, uint32_t unique, char *out) {
    if (!dir || !out) { g_last_error = 87; return 0; }
    char pre[4] = "";
    if (prefix) snprintf(pre, sizeof(pre), "%s", prefix);
    size_t dl = strlen(dir);
    const char *sep = (dl > 0 && rt_is_path_sep(dir[dl - 1])) ? "" : "\\";
    if (unique) {
        snprintf(out, 260, "%s%s%s%X.TMP", dir, sep, pre, unique & 0xFFFFu);
        return unique & 0xFFFFu;
    }
    static uint32_t counter = 0;
    uint32_t start = ((uint32_t)getpid() * 2654435761u + (uint32_t)rt_monotonic_ns()) & 0xFFFFu;
    for (uint32_t i = 0; i < 0x10000u; i++) {
        uint32_t u = (start + i + __atomic_add_fetch(&counter, 1, __ATOMIC_RELAXED)) & 0xFFFFu;
        if (u == 0) continue;
        char win[2048], host[2048];
        snprintf(win, sizeof(win), "%s%s%s%X.TMP", dir, sep, pre, u);
        if (strlen(win) >= 260) { g_last_error = 206; return 0; }
        if (!rt_map_win_path(win, host, sizeof(host))) return 0;
        int fd = open(host, O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (fd >= 0) { close(fd); snprintf(out, 260, "%s", win); return u; }
        if (errno != EEXIST) { g_last_error = (errno == ENOENT) ? 267u : rt_errno_to_win32(errno); return 0; }
    }
    g_last_error = 80;
    return 0;
}

/* SetSearchPathMode(flags): BASE_SEARCH_PATH_ENABLE_SAFE_SEARCHMODE (1) or ..._DISABLE_...
   (0x10000); BASE_SEARCH_PATH_PERMANENT (0x8000) goes only with enable and locks safe search
   on, after which only disabling it fails. Safe search moves the current folder after the
   system folders, which SearchPath has none of here, so the mode is checked and remembered but
   changes no lookup. */
static int g_search_mode_permanent = 0;
static uint64_t rt_set_search_path_mode(uint32_t flags) {
    if (flags != 0x1u && flags != 0x8001u && flags != 0x10000u) { g_last_error = 87; return 0; }
    if (flags == 0x10000u && __atomic_load_n(&g_search_mode_permanent, __ATOMIC_SEQ_CST)) { g_last_error = 5; return 0; }
    if (flags & 0x8000u) __atomic_store_n(&g_search_mode_permanent, 1, __ATOMIC_SEQ_CST);
    return 1;
}

/* SearchPath: a path searches only itself; a bare name searches the program's folder, the current
   directory and PATH. ext is appended when the name has no extension. A native program "tool"
   is found as "tool.exe" (rt_native_exe_alias), under its Windows name. */
static uint64_t rt_win_search_path(const char *path, const char *file, const char *ext, uint32_t cap, void *buf, uint64_t *file_part, bool wide) {
    if (!file || !*file) { g_last_error = 87; return 0; }
    const char *base = file;
    for (const char *p = file; *p; p++) if (rt_is_path_sep(*p) || *p == ':') base = p + 1;
    char name[1024];
    snprintf(name, sizeof(name), "%s%s", file, (ext && !strchr(base, '.')) ? ext : "");
    char dirs[66][1024];
    int nd = 0;
    if (base != file) {
        dirs[nd++][0] = '\0';
    } else {
        const char *list = path;
        char exe[2048];
        if (!list) {
            rt_win_exe_path(exe, sizeof(exe));
            char *bs = strrchr(exe, '\\');
            if (bs) { *bs = '\0'; snprintf(dirs[nd++], sizeof(dirs[0]), "%s", exe); }
            rt_win_cwd_copy(dirs[nd++], sizeof(dirs[0]));
            list = getenv("PATH");
        }
        char sep = (list && strchr(list, ';')) ? ';' : ':';
        bool host_list = (path == NULL && sep == ':');
        while (list && *list && nd < 66) {
            const char *e = strchr(list, sep);
            size_t l = e ? (size_t)(e - list) : strlen(list);
            if (l > 0 && l < 1000) {
                if (host_list) { char tmp[1024]; memcpy(tmp, list, l); tmp[l] = '\0'; if (!rt_host_to_win_path(tmp, dirs[nd], sizeof(dirs[0]))) dirs[nd][0] = 0; else nd++; }
                else { memcpy(dirs[nd], list, l); dirs[nd][l] = '\0'; nd++; }
            }
            if (!e) break;
            list = e + 1;
        }
    }
    for (int i = 0; i < nd; i++) {
        char cand[2048], host[2048], full[2048];
        if (dirs[i][0]) snprintf(cand, sizeof(cand), "%s%s%s", dirs[i], rt_is_path_sep(dirs[i][strlen(dirs[i]) - 1]) ? "" : "\\", name);
        else snprintf(cand, sizeof(cand), "%s", name);
        struct stat st;
        char alias[2048];
        if (!rt_map_win_path(cand, host, sizeof(host))) continue;
        if (stat(host, &st) != 0 && !rt_native_exe_alias(host, alias, sizeof(alias))) continue; /* tool.exe: a native tool */
        if (!rt_win_full_path(cand, full, sizeof(full))) continue;
        uint64_t r = rt_return_str(full, cap, buf, wide);
        if (file_part && buf && r < cap) {
            size_t off = strrchr(full, '\\') ? (size_t)(strrchr(full, '\\') - full) + 1 : 0;
            if (wide) { char head[2048]; snprintf(head, sizeof(head), "%.*s", (int)off, full); off = rt_utf8_to_utf16_n(head, -1, NULL, 0) - 1; *file_part = (uint64_t)(uintptr_t)((uint16_t*)buf + off); }
            else *file_part = (uint64_t)(uintptr_t)((char*)buf + off);
        }
        return r;
    }
    g_last_error = 2;
    return 0;
}

/* --- Volumes and disk space: one volume, C:, the host root --- */
static bool rt_statvfs_win(const char *dir, struct statvfs *vfs) {
    char host[2048];
    if (dir) { if (!rt_map_win_path(dir, host, sizeof(host))) return false; }
    else if (!getcwd(host, sizeof(host))) { g_last_error = rt_errno_to_win32(errno); return false; }
    if (statvfs(host, vfs) != 0) { g_last_error = (errno == ENOENT) ? 3u : rt_errno_to_win32(errno); return false; }
    return true;
}

static uint64_t rt_win_disk_free_ex(const char *dir, uint64_t *avail, uint64_t *total, uint64_t *free_b) {
    struct statvfs v;
    if (!rt_statvfs_win(dir, &v)) return 0;
    uint64_t f = (uint64_t)v.f_frsize;
    if (avail) *avail = (uint64_t)v.f_bavail * f;
    if (total) *total = (uint64_t)v.f_blocks * f;
    if (free_b) *free_b = (uint64_t)v.f_bfree * f;
    return 1;
}

static uint64_t rt_win_disk_free(const char *root, uint32_t *spc, uint32_t *bps, uint32_t *freec, uint32_t *totalc) {
    struct statvfs v;
    if (!rt_statvfs_win(root, &v)) return 0;
    uint64_t f = (uint64_t)v.f_frsize ? (uint64_t)v.f_frsize : 4096;
    uint32_t sectors = (uint32_t)(f / 512 ? f / 512 : 1);
    if (spc) *spc = sectors;
    if (bps) *bps = 512;
    if (freec) *freec = (uint32_t)((uint64_t)v.f_bavail > 0xFFFFFFFFULL ? 0xFFFFFFFFULL : (uint64_t)v.f_bavail);
    if (totalc) *totalc = (uint32_t)((uint64_t)v.f_blocks > 0xFFFFFFFFULL ? 0xFFFFFFFFULL : (uint64_t)v.f_blocks);
    return 1;
}

/* Root of a drive path: only C: exists. */
static bool rt_is_c_root(const char *root) {
    if (!root) return true;
    if (rt_is_path_sep(root[0]) && root[1] == '\0') return true;
    return (root[0] == 'C' || root[0] == 'c') && root[1] == ':' && (root[2] == '\0' || (rt_is_path_sep(root[2]) && root[3] == '\0'));
}

static uint64_t rt_win_drive_type(const char *root) {
    if (!root) return 3;
    if (rt_is_path_sep(root[0]) && rt_is_path_sep(root[1])) return 4; /* DRIVE_REMOTE */
    if (isalpha((unsigned char)root[0]) && root[1] == ':') return (root[0] == 'C' || root[0] == 'c') ? 3 : 1;
    if (rt_is_path_sep(root[0])) return 3; /* the root of the current drive */
    return 1; /* DRIVE_NO_ROOT_DIR */
}

static uint64_t rt_win_volume_info(const char *root, void *name, uint32_t name_cap, uint32_t *serial, uint32_t *maxlen, uint32_t *fsflags, void *fs, uint32_t fs_cap, bool wide) {
    if (!rt_is_c_root(root) && !(root && strncmp(root, "\\\\?\\Volume{", 11) == 0)) { g_last_error = 3; return 0; }
    struct statfs sf;
    if (statfs("/", &sf) != 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
    char fsname[32] = "unknown";
    uint32_t flags = 0x2u | 0x4u | 0x80u | 0x400000u; /* case preserved, Unicode, reparse points, hard links */
#ifdef __APPLE__
    snprintf(fsname, sizeof(fsname), "%s", sf.f_fstypename);
    for (char *p = fsname; *p; p++) *p = (char)toupper((unsigned char)*p);
    /* APFS and HFS+ are case insensitive unless formatted otherwise. */
    if (pathconf("/", _PC_CASE_SENSITIVE) == 1) flags |= 0x1u;
#else
    switch ((unsigned long)sf.f_type) {
    case 0xEF53UL: snprintf(fsname, sizeof(fsname), "ext4"); break;
    case 0x9123683EUL: snprintf(fsname, sizeof(fsname), "btrfs"); break;
    case 0x58465342UL: snprintf(fsname, sizeof(fsname), "xfs"); break;
    case 0x01021994UL: snprintf(fsname, sizeof(fsname), "tmpfs"); break;
    case 0x794C7630UL: snprintf(fsname, sizeof(fsname), "overlay"); break;
    case 0x2FC12FC1UL: snprintf(fsname, sizeof(fsname), "zfs"); break;
    default: break;
    }
    flags |= 0x1u; /* FILE_CASE_SENSITIVE_SEARCH */
#endif
    if (name && name_cap) { if (rt_return_str("Macintosh HD", name_cap, name, wide) >= name_cap) { g_last_error = 234; return 0; } }
    if (serial) { uint64_t fsid = 0; memcpy(&fsid, &sf.f_fsid, sizeof(fsid) < sizeof(sf.f_fsid) ? sizeof(fsid) : sizeof(sf.f_fsid)); *serial = (uint32_t)(fsid ^ (fsid >> 32)); }
    if (maxlen) *maxlen = 255;
    if (fsflags) *fsflags = flags;
    if (fs && fs_cap) { if (rt_return_str(fsname, fs_cap, fs, wide) >= fs_cap) { g_last_error = 234; return 0; } }
    return 1;
}

/* A double-null-terminated list ("C:\\\0\0"): length without the final terminator. */
static uint64_t rt_return_multi(const char *s, uint32_t cap, void *buf, bool wide, uint32_t *len_out) {
    size_t n = strlen(s);
    if (len_out) *len_out = (uint32_t)(n + 2);
    if (!buf || cap < n + 2) { g_last_error = 234; return 0; }
    if (wide) { uint16_t *w = (uint16_t*)buf; rt_utf8_to_utf16_n(s, -1, w, cap); w[n] = 0; w[n + 1] = 0; }
    else { memcpy(buf, s, n); ((char*)buf)[n] = 0; ((char*)buf)[n + 1] = 0; }
    return 1;
}

static uint64_t rt_win_find_first_volume(void *buf, uint32_t cap, bool wide) {
    if (!buf || rt_return_str(RT_VOLUME_GUID, cap, buf, wide) >= cap) { g_last_error = 206; return RT_INVALID_HANDLE; }
    RtFind *f = (RtFind*)calloc(1, sizeof(RtFind));
    if (!f) { g_last_error = 8; return RT_INVALID_HANDLE; }
    f->magic = RT_FIND_MAGIC;
    f->stream = true;
    return (uint64_t)(uintptr_t)f;
}

/* --- Overlapped results and alertable I/O --- */
static uint32_t rt_ntstatus_to_win32(uint64_t st) {
    switch ((uint32_t)st) {
    case 0: return 0;
    case 0xC0000011u: return 38;   /* STATUS_END_OF_FILE -> ERROR_HANDLE_EOF */
    case 0xC000014Bu: return 109;  /* STATUS_PIPE_BROKEN */
    case 0xC0000120u: return 995;  /* STATUS_CANCELLED -> ERROR_OPERATION_ABORTED */
    case 0x80000005u: return 234;  /* STATUS_BUFFER_OVERFLOW -> ERROR_MORE_DATA */
    default: return 31;
    }
}

static uint64_t rt_win_overlapped_result(uint64_t h, uint8_t *ov, uint32_t *bytes, bool wait) {
    if (!ov) { g_last_error = 87; return 0; }
    (void)h;
    for (;;) {
        uint64_t st = __atomic_load_n((uint64_t*)(void*)ov, __ATOMIC_ACQUIRE);
        if (st != 0x103ULL) { /* STATUS_PENDING */
            uint64_t n = 0; memcpy(&n, ov + 8, 8);
            if (bytes) *bytes = (uint32_t)n;
            if (st == 0) return 1;
            g_last_error = rt_ntstatus_to_win32(st);
            return 0;
        }
        if (!wait) { g_last_error = 996; return 0; } /* ERROR_IO_INCOMPLETE */
        rt_win_sleep(1);
    }
}

/* QueryDosDevice: drive C: is the one device; its target names a volume device as on Windows.
   The result is a list of strings ending with an extra NUL, and the count includes both NULs. */
static uint64_t rt_win_query_dos_device(const char *name, void *buf, uint32_t cap, bool wide) {
    const char *list;
    size_t len; /* characters including both terminating NULs */
    if (!name) { list = "C:\0"; len = 4; }
    else if (strcasecmp(name, "C:") == 0) { list = "\\Device\\HarddiskVolume1\0"; len = 25; }
    else { g_last_error = 2; return 0; }
    if (!buf || cap < len) { g_last_error = 122; return 0; }
    for (size_t i = 0; i < len; i++) {
        if (wide) ((uint16_t*)buf)[i] = (uint8_t)list[i];
        else ((char*)buf)[i] = list[i];
    }
    return len;
}

/* GetBinaryType: a PE file reports its machine (SCS_32BIT_BINARY 0, SCS_64BIT_BINARY 6). A native
   Mac or Linux executable reports SCS_64BIT_BINARY, since CreateProcess runs those. Anything
   else fails with ERROR_BAD_EXE_FORMAT. */
static uint64_t rt_win_get_binary_type(const char *path, uint32_t *type) {
    char host[2048]; struct stat lst;
    if (!type) { g_last_error = 87; return 0; }
    if (!rt_map_existing(path, host, sizeof(host), &lst)) return 0;
    /* O_NONBLOCK: a FIFO must not wait for a writer; only regular files can be programs. */
    int fd = open(host, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
    struct stat fst;
    if (fstat(fd, &fst) != 0 || !S_ISREG(fst.st_mode)) { close(fd); g_last_error = 193; return 0; } /* ERROR_BAD_EXE_FORMAT */
    uint8_t h[512];
    ssize_t n = pread(fd, h, sizeof(h), 0);
    uint32_t pe_off = 0;
    uint16_t machine = 0;
    bool pe = false;
    if (n >= 64 && h[0] == 'M' && h[1] == 'Z') {
        memcpy(&pe_off, h + 60, 4);
        uint8_t sig[6];
        if (pread(fd, sig, 6, pe_off) == 6 && memcmp(sig, "PE\0\0", 4) == 0) { memcpy(&machine, sig + 4, 2); pe = true; }
    }
    bool native = !pe && n >= 4 && (lst.st_mode & 0111) &&
        ((h[0] == 0x7F && h[1] == 'E' && h[2] == 'L' && h[3] == 'F') ||
         (h[0] == 0xCF && h[1] == 0xFA && h[2] == 0xED && h[3] == 0xFE) || /* 64-bit Mach-O */
         (h[0] == 0xCA && h[1] == 0xFE && h[2] == 0xBA && h[3] == 0xBE));   /* universal binary */
    close(fd);
    if (pe) {
        if (machine == 0x8664 || machine == 0xAA64) { *type = 6; return 1; }
        if (machine == 0x14C) { *type = 0; return 1; }
    } else if (native) {
        *type = 6; return 1;
    }
    g_last_error = 193; /* ERROR_BAD_EXE_FORMAT */
    return 0;
}
"#;

/// Lowering bodies for the file system family.
pub fn api_body(sym: &str) -> Option<&'static str> {
    Some(match sym {
        "rt_api_find_first_file_a" => {
            "c->rax = rt_win_find_first((const char*)(uintptr_t)c->rcx, (uint8_t*)(uintptr_t)c->rdx, false, 0, 0);"
        }
        "rt_api_find_first_file_w" => {
            "RT_W2U(_p, c->rcx, RT_INVALID_HANDLE); c->rax = rt_win_find_first(_p, (uint8_t*)(uintptr_t)c->rdx, true, 0, 0);"
        }
        "rt_api_find_first_file_ex_a" => {
            "c->rax = rt_win_find_first((const char*)(uintptr_t)c->rcx, (uint8_t*)(uintptr_t)c->r8, false, (int)(uint32_t)c->r9, (uint32_t)rd64(c->rsp + 0x28));"
        }
        "rt_api_find_first_file_ex_w" => {
            "RT_W2U(_p, c->rcx, RT_INVALID_HANDLE); c->rax = rt_win_find_first(_p, (uint8_t*)(uintptr_t)c->r8, true, (int)(uint32_t)c->r9, (uint32_t)rd64(c->rsp + 0x28));"
        }
        "rt_api_find_next_file_a" => {
            "c->rax = rt_win_find_next(c->rcx, (uint8_t*)(uintptr_t)c->rdx, false);"
        }
        "rt_api_find_next_file_w" => {
            "c->rax = rt_win_find_next(c->rcx, (uint8_t*)(uintptr_t)c->rdx, true);"
        }
        "rt_api_find_close" => "c->rax = rt_win_find_close(c->rcx);",
        "rt_api_find_first_stream_w" => {
            "RT_W2U(_p, c->rcx, RT_INVALID_HANDLE); c->rax = ((uint32_t)c->rdx != 0) ? (g_last_error = 87, RT_INVALID_HANDLE) : rt_win_find_first_stream(_p, (uint8_t*)(uintptr_t)c->r8);"
        }
        "rt_api_find_next_stream_w" => {
            "if (!rt_find_get(c->rcx)) g_last_error = 6; else g_last_error = 38; c->rax = 0;"
        }
        "rt_api_get_file_attributes_a" => {
            "c->rax = rt_win_get_attrs((const char*)(uintptr_t)c->rcx);"
        }
        "rt_api_get_file_attributes_w" => {
            "RT_W2U(_p, c->rcx, 0xFFFFFFFFu); c->rax = rt_win_get_attrs(_p);"
        }
        "rt_api_get_file_attributes_ex_a" => {
            "c->rax = rt_win_get_attrs_ex((const char*)(uintptr_t)c->rcx, (uint32_t)c->rdx, (uint8_t*)(uintptr_t)c->r8);"
        }
        "rt_api_get_file_attributes_ex_w" => {
            "RT_W2U(_p, c->rcx, 0); c->rax = rt_win_get_attrs_ex(_p, (uint32_t)c->rdx, (uint8_t*)(uintptr_t)c->r8);"
        }
        "rt_api_set_file_attributes_a" => {
            "c->rax = rt_win_set_attrs((const char*)(uintptr_t)c->rcx, (uint32_t)c->rdx);"
        }
        "rt_api_set_file_attributes_w" => {
            "RT_W2U(_p, c->rcx, 0); c->rax = rt_win_set_attrs(_p, (uint32_t)c->rdx);"
        }
        "rt_api_get_file_info_by_handle" => {
            "c->rax = rt_win_file_info_by_handle(c->rcx, (uint8_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_get_file_info_by_handle_ex" => {
            "c->rax = rt_win_file_info_ex(c->rcx, (uint32_t)c->rdx, (uint8_t*)(uintptr_t)c->r8, (uint32_t)c->r9);"
        }
        "rt_api_set_file_info_by_handle" => {
            "c->rax = rt_win_set_file_info(c->rcx, (uint32_t)c->rdx, (const uint8_t*)(uintptr_t)c->r8, (uint32_t)c->r9);"
        }
        "rt_api_get_file_time" => {
            "c->rax = rt_win_get_file_time(c->rcx, (uint8_t*)(uintptr_t)c->rdx, (uint8_t*)(uintptr_t)c->r8, (uint8_t*)(uintptr_t)c->r9);"
        }
        "rt_api_get_final_path_name_by_handle_a" => {
            "c->rax = rt_win_final_path(c->rcx, (void*)(uintptr_t)c->rdx, (uint32_t)c->r8, (uint32_t)c->r9, false);"
        }
        "rt_api_get_final_path_name_by_handle_w" => {
            "c->rax = rt_win_final_path(c->rcx, (void*)(uintptr_t)c->rdx, (uint32_t)c->r8, (uint32_t)c->r9, true);"
        }
        "rt_api_get_full_path_name_a" => {
            "c->rax = rt_win_full_path_name((const char*)(uintptr_t)c->rcx, (uint32_t)c->rdx, (void*)(uintptr_t)c->r8, (uint64_t*)(uintptr_t)c->r9, false);"
        }
        "rt_api_get_long_path_name_a" | "rt_api_get_short_path_name_a" => {
            "c->rax = rt_win_long_short_path((const char*)(uintptr_t)c->rcx, (void*)(uintptr_t)c->rdx, (uint32_t)c->r8, false);"
        }
        "rt_api_get_long_path_name_w" | "rt_api_get_short_path_name_w" => {
            "RT_W2U(_p, c->rcx, 0); c->rax = rt_win_long_short_path(_p, (void*)(uintptr_t)c->rdx, (uint32_t)c->r8, true);"
        }
        "rt_api_get_temp_path_a" => {
            "c->rax = rt_win_temp_path((uint32_t)c->rcx, (void*)(uintptr_t)c->rdx, false);"
        }
        "rt_api_get_temp_file_name_a" => {
            "c->rax = rt_win_temp_file_name((const char*)(uintptr_t)c->rcx, (const char*)(uintptr_t)c->rdx, (uint32_t)c->r8, (char*)(uintptr_t)c->r9);"
        }
        "rt_api_get_temp_file_name_w" => {
            "RT_W2U(_d, c->rcx, 0); RT_W2U(_pre, c->rdx, 0); char _o[2048]; c->rax = rt_win_temp_file_name(_d, _pre, (uint32_t)c->r8, _o); if (c->rax && c->r9) rt_utf8_to_utf16_n(_o, -1, (uint16_t*)(uintptr_t)c->r9, 260);"
        }
        "rt_api_search_path_a" => {
            "c->rax = rt_win_search_path((const char*)(uintptr_t)c->rcx, (const char*)(uintptr_t)c->rdx, (const char*)(uintptr_t)c->r8, (uint32_t)c->r9, (void*)(uintptr_t)rd64(c->rsp + 0x20), (uint64_t*)(uintptr_t)rd64(c->rsp + 0x28), false);"
        }
        "rt_api_set_search_path_mode" => "c->rax = rt_set_search_path_mode((uint32_t)c->rcx);",
        "rt_api_search_path_w" => {
            "RT_W2U(_path, c->rcx, 0); RT_W2U(_file, c->rdx, 0); RT_W2U(_ext, c->r8, 0); c->rax = rt_win_search_path(_path, _file, _ext, (uint32_t)c->r9, (void*)(uintptr_t)rd64(c->rsp + 0x20), (uint64_t*)(uintptr_t)rd64(c->rsp + 0x28), true);"
        }
        "rt_api_need_current_dir_for_exe_path" => {
            "c->rax = getenv(\"NoDefaultCurrentDirectoryInExePath\") ? 0 : 1;"
        }
        "rt_api_move_file_a" => {
            "c->rax = rt_win_move_file((const char*)(uintptr_t)c->rcx, (const char*)(uintptr_t)c->rdx, 2u);"
        }
        "rt_api_move_file_w" => {
            "RT_W2U(_s, c->rcx, 0); RT_W2U(_d, c->rdx, 0); c->rax = rt_win_move_file(_s, _d, 2u);"
        }
        "rt_api_move_file_ex_a" => {
            "c->rax = rt_win_move_file((const char*)(uintptr_t)c->rcx, (const char*)(uintptr_t)c->rdx, (uint32_t)c->r8);"
        }
        "rt_api_move_file_ex_w" => {
            "RT_W2U(_s, c->rcx, 0); RT_W2U(_d, c->rdx, 0); c->rax = rt_win_move_file(_s, _d, (uint32_t)c->r8);"
        }
        "rt_api_move_file_with_progress_w" => {
            "RT_W2U(_s, c->rcx, 0); RT_W2U(_d, c->rdx, 0); c->rax = rt_win_move_file(_s, _d, (uint32_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_copy_file_a" => {
            "c->rax = rt_win_copy_file((const char*)(uintptr_t)c->rcx, (const char*)(uintptr_t)c->rdx, (uint32_t)c->r8 != 0);"
        }
        "rt_api_copy_file_w" => {
            "RT_W2U(_s, c->rcx, 0); RT_W2U(_d, c->rdx, 0); c->rax = rt_win_copy_file(_s, _d, (uint32_t)c->r8 != 0);"
        }
        "rt_api_copy_file_ex_w" => {
            "RT_W2U(_s, c->rcx, 0); RT_W2U(_d, c->rdx, 0); c->rax = rt_win_copy_file(_s, _d, ((uint32_t)rd64(c->rsp + 0x28) & 1u) != 0);"
        }
        "rt_api_copy_file2" => {
            "RT_W2U(_s, c->rcx, 0x80070057u); RT_W2U(_d, c->rdx, 0x80070057u); uint32_t _f = 0; if (c->r8) _f = rd32(c->r8 + 4); c->rax = rt_win_copy_file(_s, _d, (_f & 1u) != 0) ? 0 : (0x80070000u | (g_last_error & 0xFFFFu));"
        }
        "rt_api_replace_file_w" => {
            "RT_W2U(_r, c->rcx, 0); RT_W2U(_n, c->rdx, 0); RT_W2U(_b, c->r8, 0); c->rax = rt_win_replace_file(_r, _n, _b);"
        }
        "rt_api_remove_directory_a" => {
            "c->rax = rt_win_remove_directory((const char*)(uintptr_t)c->rcx);"
        }
        "rt_api_remove_directory_w" => {
            "RT_W2U(_p, c->rcx, 0); c->rax = rt_win_remove_directory(_p);"
        }
        "rt_api_create_hard_link_a" => {
            "c->rax = rt_win_create_hard_link((const char*)(uintptr_t)c->rcx, (const char*)(uintptr_t)c->rdx);"
        }
        "rt_api_create_hard_link_w" => {
            "RT_W2U(_l, c->rcx, 0); RT_W2U(_e, c->rdx, 0); c->rax = rt_win_create_hard_link(_l, _e);"
        }
        "rt_api_create_symbolic_link_a" => {
            "c->rax = rt_win_create_symlink((const char*)(uintptr_t)c->rcx, (const char*)(uintptr_t)c->rdx, (uint32_t)c->r8);"
        }
        "rt_api_create_symbolic_link_w" => {
            "RT_W2U(_l, c->rcx, 0); RT_W2U(_t, c->rdx, 0); c->rax = rt_win_create_symlink(_l, _t, (uint32_t)c->r8);"
        }
        "rt_api_device_io_control" => {
            "c->rax = rt_win_device_io_control(c->rcx, (uint32_t)c->rdx, (uint8_t*)(uintptr_t)rd64(c->rsp + 0x20), (uint32_t)rd64(c->rsp + 0x28), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x30));"
        }
        "rt_api_lock_file" => {
            "uint8_t _ov[32]; memset(_ov, 0, sizeof(_ov)); memcpy(_ov + 16, &c->rdx, 4); memcpy(_ov + 20, &c->r8, 4); c->rax = rt_win_lock_file_ex(c->rcx, 3u, (uint32_t)c->r9, (uint32_t)rd64(c->rsp + 0x20), _ov);"
        }
        "rt_api_unlock_file" => {
            "uint8_t _ov[32]; memset(_ov, 0, sizeof(_ov)); memcpy(_ov + 16, &c->rdx, 4); memcpy(_ov + 20, &c->r8, 4); c->rax = rt_win_unlock_file_ex(c->rcx, (uint32_t)c->r9, (uint32_t)rd64(c->rsp + 0x20), _ov);"
        }
        "rt_api_get_compressed_file_size_a" => {
            "char _h[2048]; struct stat _st; if (!rt_map_existing((const char*)(uintptr_t)c->rcx, _h, sizeof(_h), &_st)) c->rax = 0xFFFFFFFFu; else { uint64_t _sz = S_ISDIR(_st.st_mode) ? 0 : (uint64_t)_st.st_size; if (c->rdx) wr32(c->rdx, (uint32_t)(_sz >> 32)); g_last_error = 0; c->rax = (uint32_t)_sz; }"
        }
        "rt_api_get_compressed_file_size_w" => {
            "RT_W2U(_p, c->rcx, 0xFFFFFFFFu); char _h[2048]; struct stat _st; if (!rt_map_existing(_p, _h, sizeof(_h), &_st)) c->rax = 0xFFFFFFFFu; else { uint64_t _sz = S_ISDIR(_st.st_mode) ? 0 : (uint64_t)_st.st_size; if (c->rdx) wr32(c->rdx, (uint32_t)(_sz >> 32)); g_last_error = 0; c->rax = (uint32_t)_sz; }"
        }
        "rt_api_get_disk_free_space_ex_a" => {
            "c->rax = rt_win_disk_free_ex((const char*)(uintptr_t)c->rcx, (uint64_t*)(uintptr_t)c->rdx, (uint64_t*)(uintptr_t)c->r8, (uint64_t*)(uintptr_t)c->r9);"
        }
        "rt_api_get_disk_free_space_ex_w" => {
            "RT_W2U(_p, c->rcx, 0); c->rax = rt_win_disk_free_ex(_p, (uint64_t*)(uintptr_t)c->rdx, (uint64_t*)(uintptr_t)c->r8, (uint64_t*)(uintptr_t)c->r9);"
        }
        "rt_api_get_disk_free_space_a" => {
            "c->rax = rt_win_disk_free((const char*)(uintptr_t)c->rcx, (uint32_t*)(uintptr_t)c->rdx, (uint32_t*)(uintptr_t)c->r8, (uint32_t*)(uintptr_t)c->r9, (uint32_t*)(uintptr_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_get_disk_free_space_w" => {
            "RT_W2U(_p, c->rcx, 0); c->rax = rt_win_disk_free(_p, (uint32_t*)(uintptr_t)c->rdx, (uint32_t*)(uintptr_t)c->r8, (uint32_t*)(uintptr_t)c->r9, (uint32_t*)(uintptr_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_get_drive_type_a" => "c->rax = rt_win_drive_type((const char*)(uintptr_t)c->rcx);",
        "rt_api_get_drive_type_w" => "RT_W2U(_p, c->rcx, 1); c->rax = rt_win_drive_type(_p);",
        "rt_api_get_volume_information_a" => {
            "c->rax = rt_win_volume_info((const char*)(uintptr_t)c->rcx, (void*)(uintptr_t)c->rdx, (uint32_t)c->r8, (uint32_t*)(uintptr_t)c->r9, (uint32_t*)(uintptr_t)rd64(c->rsp + 0x20), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x28), (void*)(uintptr_t)rd64(c->rsp + 0x30), (uint32_t)rd64(c->rsp + 0x38), false);"
        }
        "rt_api_get_volume_information_w" => {
            "RT_W2U(_p, c->rcx, 0); c->rax = rt_win_volume_info(_p, (void*)(uintptr_t)c->rdx, (uint32_t)c->r8, (uint32_t*)(uintptr_t)c->r9, (uint32_t*)(uintptr_t)rd64(c->rsp + 0x20), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x28), (void*)(uintptr_t)rd64(c->rsp + 0x30), (uint32_t)rd64(c->rsp + 0x38), true);"
        }
        "rt_api_get_logical_drives" => "c->rax = 0x4u; /* C: */",
        "rt_api_query_dos_device_a" => {
            "c->rax = rt_win_query_dos_device((const char*)(uintptr_t)c->rcx, (void*)(uintptr_t)c->rdx, (uint32_t)c->r8, false);"
        }
        "rt_api_query_dos_device_w" => {
            "RT_W2U(_n, c->rcx, 0); c->rax = rt_win_query_dos_device(_n, (void*)(uintptr_t)c->rdx, (uint32_t)c->r8, true);"
        }
        "rt_api_get_binary_type_a" => {
            "c->rax = rt_win_get_binary_type((const char*)(uintptr_t)c->rcx, (uint32_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_get_binary_type_w" => {
            "RT_W2U(_p, c->rcx, 0); c->rax = rt_win_get_binary_type(_p, (uint32_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_get_logical_drive_strings_a" => {
            "uint32_t _cap = (uint32_t)c->rcx; char *_b = (char*)(uintptr_t)c->rdx; if (!_b || _cap < 5) c->rax = 5; else { memcpy(_b, \"C:\\\\\\0\", 5); c->rax = 4; }"
        }
        "rt_api_get_logical_drive_strings_w" => {
            "uint32_t _cap = (uint32_t)c->rcx; uint16_t *_b = (uint16_t*)(uintptr_t)c->rdx; if (!_b || _cap < 5) c->rax = 5; else { _b[0] = 'C'; _b[1] = ':'; _b[2] = '\\\\'; _b[3] = 0; _b[4] = 0; c->rax = 4; }"
        }
        "rt_api_find_first_volume_a" => {
            "c->rax = rt_win_find_first_volume((void*)(uintptr_t)c->rcx, (uint32_t)c->rdx, false);"
        }
        "rt_api_find_first_volume_w" => {
            "c->rax = rt_win_find_first_volume((void*)(uintptr_t)c->rcx, (uint32_t)c->rdx, true);"
        }
        "rt_api_find_next_volume" => "g_last_error = rt_find_get(c->rcx) ? 18u : 6u; c->rax = 0;",
        "rt_api_find_volume_close" => "c->rax = rt_win_find_close(c->rcx);",
        "rt_api_get_volume_name_for_mount_point_a" => {
            "const char *_m = (const char*)(uintptr_t)c->rcx; if (!_m || !rt_is_c_root(_m) || !rt_is_path_sep(_m[strlen(_m) - 1])) { g_last_error = _m ? 4390u : 87u; c->rax = 0; } else c->rax = rt_return_str(RT_VOLUME_GUID, (uint32_t)c->r8, (void*)(uintptr_t)c->rdx, false) < (uint32_t)c->r8 ? 1 : (g_last_error = 206, 0);"
        }
        "rt_api_get_volume_name_for_mount_point_w" => {
            "RT_W2U(_m, c->rcx, 0); if (!_m || !rt_is_c_root(_m) || !rt_is_path_sep(_m[strlen(_m) - 1])) { g_last_error = _m ? 4390u : 87u; c->rax = 0; } else c->rax = rt_return_str(RT_VOLUME_GUID, (uint32_t)c->r8, (void*)(uintptr_t)c->rdx, true) < (uint32_t)c->r8 ? 1 : (g_last_error = 206, 0);"
        }
        "rt_api_get_volume_path_names_a" => {
            "c->rax = rt_return_multi(\"C:\\\\\", (uint32_t)c->r8, (void*)(uintptr_t)c->rdx, false, (uint32_t*)(uintptr_t)c->r9);"
        }
        "rt_api_get_volume_path_names_w" => {
            "c->rax = rt_return_multi(\"C:\\\\\", (uint32_t)c->r8, (void*)(uintptr_t)c->rdx, true, (uint32_t*)(uintptr_t)c->r9);"
        }
        "rt_api_get_volume_path_name_w" => {
            "RT_W2U(_p, c->rcx, 0); char _f[2048]; if (!_p || !rt_win_full_path(_p, _f, sizeof(_f))) c->rax = 0; else c->rax = rt_return_str(\"C:\\\\\", (uint32_t)c->r8, (void*)(uintptr_t)c->rdx, true) < (uint32_t)c->r8 ? 1 : (g_last_error = 206, 0);"
        }
        "rt_api_get_overlapped_result" => {
            "c->rax = rt_win_overlapped_result(c->rcx, (uint8_t*)(uintptr_t)c->rdx, (uint32_t*)(uintptr_t)c->r8, (uint32_t)c->r9 != 0);"
        }
        "rt_api_cancel_io" => {
            "int _fd = rt_handle_to_fd(c->rcx); if (_fd < 0) { g_last_error = 6; c->rax = 0; } else { if (g_rt_cancel_io_hook) g_rt_cancel_io_hook(_fd, NULL, rt_thread_id()); c->rax = 1; }"
        }
        "rt_api_cancel_io_ex" => {
            "int _fd = rt_handle_to_fd(c->rcx); if (_fd < 0) { g_last_error = 6; c->rax = 0; } else if (g_rt_cancel_io_hook && g_rt_cancel_io_hook(_fd, (const uint8_t*)(uintptr_t)c->rdx, 0)) c->rax = 1; else { g_last_error = 1168; c->rax = 0; } /* ERROR_NOT_FOUND: nothing is pending */"
        }
        "rt_api_read_file_ex" => {
            "uint32_t _got = 0; uint8_t *_ov = (uint8_t*)(uintptr_t)c->r9; c->rax = rt_win_read_file(c->rcx, (void*)(uintptr_t)c->rdx, (uint32_t)c->r8, &_got, _ov); uint32_t _e = c->rax ? 0u : g_last_error; if (c->rax || _e == 38u) { pthread_mutex_lock(&g_ko_mu); rt_apc_queue_locked((uint32_t)rt_thread_id(), rd64(c->rsp + 0x20), _e, _got, (uint64_t)(uintptr_t)_ov); pthread_mutex_unlock(&g_ko_mu); c->rax = 1; }"
        }
        "rt_api_write_file_ex" => {
            "uint32_t _put = 0; uint8_t *_ov = (uint8_t*)(uintptr_t)c->r9; c->rax = rt_win_write_file(c->rcx, (const void*)(uintptr_t)c->rdx, (uint32_t)c->r8, &_put, _ov); if (c->rax) { pthread_mutex_lock(&g_ko_mu); rt_apc_queue_locked((uint32_t)rt_thread_id(), rd64(c->rsp + 0x20), 0, _put, (uint64_t)(uintptr_t)_ov); pthread_mutex_unlock(&g_ko_mu); }"
        }
        "rt_api_read_directory_changes_w" => "g_last_error = 50; c->rax = 0;",
        "rt_api_find_first_change_notification" => "g_last_error = 50; c->rax = RT_INVALID_HANDLE;",
        "rt_api_find_change_notification_op" => "g_last_error = 6; c->rax = 0;",
        "rt_api_set_file_apis_codepage" => "",
        _ => return None,
    })
}
