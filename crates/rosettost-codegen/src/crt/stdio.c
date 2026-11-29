
/* ---- stdio: guest FILE objects backed by host FILE* ----
   The guest sees msvcrt's public 48-byte FILE { _ptr, _cnt, _base, _flag, _file, _charbuf,
   _bufsiz, _tmpfname }. All of them live in one array, so &_iob[1] is stdout as msvcrt's headers
   expect, and each slot has a host FILE* beside it. _cnt stays 0, so inline getc/putc macros
   always fall through to _filbuf/_flsbuf. UCRT's FILE is opaque and uses the same slots.

   Text mode does not translate "\n" to "\r\n" or back: a converted app is a Mac app and reads
   and writes Mac text files. _O_U16TEXT and ccs=UTF-16LE streams write UTF-16LE to files and
   pipes, and UTF-8 to a terminal, which shows the same characters. */
#define RT_CRT_MAX_FILES 512
#define RT_IOREAD 0x0001
#define RT_IOWRT 0x0002
#define RT_IOEOF 0x0010
#define RT_IOERR 0x0020
#define RT_IOSTRG 0x0040
#define RT_IORW 0x0080

#ifdef RT_ARCH_X86
/* msvcrt's x86 FILE: the same fields with 4-byte pointers, 32 bytes, kept in the arena. */
typedef struct {
    uint32_t ptr; int32_t cnt;
    uint32_t base; int32_t flag; int32_t file; int32_t charbuf; int32_t bufsiz;
    uint32_t tmpfname;
} RtWinFile;
_Static_assert(sizeof(RtWinFile) == 32, "msvcrt's x86 FILE is 32 bytes");
#define RT_CRT_GUEST_PTR(p) rt_x86_va_of(p)
#else
typedef struct {
    uint64_t ptr; int32_t cnt; int32_t pad0;
    uint64_t base; int32_t flag; int32_t file; int32_t charbuf; int32_t bufsiz;
    uint64_t tmpfname;
} RtWinFile;
_Static_assert(sizeof(RtWinFile) == 48, "msvcrt FILE is 48 bytes");
#define RT_CRT_GUEST_PTR(p) ((uint64_t)(uintptr_t)(p))
#endif

/* Text encodings of a stream or descriptor (_setmode / ccs=). */
#define RT_ENC_ANSI 0
#define RT_ENC_UTF8 1
#define RT_ENC_UTF16 2

typedef struct {
    bool in_use;
    FILE *fp;
    int enc;
    uint16_t pend_out;   /* high surrogate waiting for its low half (wide output) */
    uint16_t pend_in[2]; /* decoded UTF-16 units not yet returned (wide input) */
    int pend_in_n;
    char *tmp_path;      /* tmpfile()/'D' streams: host path deleted at close */
} RtCrtStream;

#ifdef RT_ARCH_X86
static RtWinFile *g_crt_iob = NULL; /* RT_CRT_MAX_FILES entries in the arena */
#else
static RtWinFile g_crt_iob[RT_CRT_MAX_FILES];
#endif
static RtCrtStream g_crt_streams[RT_CRT_MAX_FILES];
static pthread_mutex_t g_crt_streams_mu = PTHREAD_MUTEX_INITIALIZER;
#ifdef RT_ARCH_X86
#define g_crt_dummy_buf (g_x86_crt->dummy_buf)
#else
static char g_crt_dummy_buf[8];
#endif

#define RT_CRT_MAX_FD 4096
static uint32_t g_crt_fd_mode[RT_CRT_MAX_FD]; /* _setmode value per fd, 0 = default text */
static uint32_t g_crt_umask = 0;

static int rt_crt_fd_enc(int fd) {
    if (fd < 0 || fd >= RT_CRT_MAX_FD) return RT_ENC_ANSI;
    uint32_t m = g_crt_fd_mode[fd];
    if (m & 0x40000u) return RT_ENC_UTF8;           /* _O_U8TEXT */
    if (m & (0x10000u | 0x20000u)) return RT_ENC_UTF16; /* _O_WTEXT, _O_U16TEXT */
    return RT_ENC_ANSI;
}

static void rt_crt_file_setup(int idx, FILE *fp, int flag) {
    RtWinFile *f = &g_crt_iob[idx];
    memset(f, 0, sizeof(*f));
    f->ptr = RT_CRT_GUEST_PTR(g_crt_dummy_buf);
    f->base = RT_CRT_GUEST_PTR(g_crt_dummy_buf);
    f->flag = flag;
    f->file = fp ? fileno(fp) : -1;
    RtCrtStream *s = &g_crt_streams[idx];
    memset(s, 0, sizeof(*s));
    s->in_use = true;
    s->fp = fp;
}

static void rt_crt_init_stdio(void) {
#ifdef RT_ARCH_X86
    g_crt_iob = (RtWinFile *)calloc(RT_CRT_MAX_FILES, sizeof(RtWinFile));
    if (!g_crt_iob) rt_trap("out of guest memory for the stdio streams");
#endif
    rt_crt_file_setup(0, stdin, RT_IOREAD);
    rt_crt_file_setup(1, stdout, RT_IOWRT);
    rt_crt_file_setup(2, stderr, RT_IOWRT);
}

/* Guest FILE pointer -> slot index, or -1 for anything that is not an open stream. */
static int rt_crt_stream_index(uint64_t g) {
    uint64_t base = (uint64_t)(uintptr_t)g_crt_iob;
    if (g < base || g >= base + RT_CRT_MAX_FILES * sizeof(RtWinFile)) return -1;
    uint64_t off = g - base;
    if (off % sizeof(RtWinFile)) return -1;
    int idx = (int)(off / sizeof(RtWinFile));
    return g_crt_streams[idx].in_use && g_crt_streams[idx].fp ? idx : -1;
}
static FILE *rt_crt_fp(uint64_t g) {
    int i = rt_crt_stream_index(g);
    return i < 0 ? NULL : g_crt_streams[i].fp;
}
static uint64_t rt_crt_stream_ptr(int idx) { return (uint64_t)(uintptr_t)&g_crt_iob[idx]; }

/* Keep the guest-visible flags in step with the host stream after each operation. */
static void rt_crt_sync_flags(uint64_t g) {
    int i = rt_crt_stream_index(g);
    if (i < 0) return;
    FILE *fp = g_crt_streams[i].fp;
    RtWinFile *f = &g_crt_iob[i];
    f->cnt = 0;
    f->flag = (f->flag & ~(RT_IOEOF | RT_IOERR)) | (feof(fp) ? RT_IOEOF : 0) | (ferror(fp) ? RT_IOERR : 0);
}

/* A stream slot is reserved before its file is opened, so a full table fails with EMFILE
   without touching the file. A reserved slot has no FILE yet, which keeps it invisible to
   rt_crt_stream_index until rt_crt_install_stream fills it. */
static int rt_crt_reserve_stream(void) {
    pthread_mutex_lock(&g_crt_streams_mu);
    for (int i = 3; i < RT_CRT_MAX_FILES; i++) {
        if (!g_crt_streams[i].in_use) {
            memset(&g_crt_streams[i], 0, sizeof(g_crt_streams[i]));
            g_crt_streams[i].in_use = true;
            pthread_mutex_unlock(&g_crt_streams_mu);
            return i;
        }
    }
    pthread_mutex_unlock(&g_crt_streams_mu);
    rt_crt_fail(RT_WEMFILE);
    return -1;
}
static void rt_crt_release_stream(int idx) {
    pthread_mutex_lock(&g_crt_streams_mu);
    g_crt_streams[idx].in_use = false;
    g_crt_streams[idx].fp = NULL;
    pthread_mutex_unlock(&g_crt_streams_mu);
}
static void rt_crt_install_stream(int idx, FILE *fp, int flag) {
    pthread_mutex_lock(&g_crt_streams_mu);
    rt_crt_file_setup(idx, fp, flag);
    pthread_mutex_unlock(&g_crt_streams_mu);
}

/* fflush(NULL): every output stream; EOF and errno if any of them failed. Every guest stream is
   a host FILE, so the host's own fflush(NULL) reaches them all, under the host's lock of its
   stream list, which keeps a stream another thread is closing from being flushed after it is
   gone. */
static int rt_crt_flush_all(void) {
    if (fflush(NULL) != 0) { rt_crt_fail_host(errno); return -1; }
    return 0;
}

/* Seeking drops what ungetwc pushed back and a half-written surrogate pair. */
static void rt_crt_reset_wide(uint64_t g) {
    int i = rt_crt_stream_index(g);
    if (i < 0) return;
    g_crt_streams[i].pend_in_n = 0;
    g_crt_streams[i].pend_out = 0;
}

/* Map a guest path for the CRT. Fails with errno set. Device names (NUL, CON) map anywhere. */
static bool rt_crt_map_path(const char *path, char *out, size_t cap) {
    if (!path) { rt_crt_fail(RT_WEINVAL); return false; }
    if (!*path) { rt_crt_fail(RT_WENOENT); return false; }
    const char *dev = rt_device_path(path);
    if (dev) { snprintf(out, cap, "%s", dev); return true; }
    if (!rt_map_win_path(path, out, cap)) { rt_crt_fail(rt_crt_errno_from_win32(g_last_error)); return false; }
    return true;
}
static bool rt_crt_map_wpath(const uint16_t *wpath, char *out, size_t cap) {
    char *p = rt_crt_w2u(wpath);
    if (!p) { rt_crt_fail(wpath ? RT_WENOMEM : RT_WEINVAL); return false; }
    bool ok = rt_crt_map_path(p, out, cap);
    free(p);
    return ok;
}

/* ---- low-level open with Windows _O_* flags ---- */
#define RT_O_WRONLY 0x0001
#define RT_O_RDWR 0x0002
#define RT_O_APPEND 0x0008
#define RT_O_RANDOM 0x0010
#define RT_O_SEQUENTIAL 0x0020
#define RT_O_TEMPORARY 0x0040
#define RT_O_NOINHERIT 0x0080
#define RT_O_CREAT 0x0100
#define RT_O_TRUNC 0x0200
#define RT_O_EXCL 0x0400
#define RT_O_SHORT_LIVED 0x1000
#define RT_O_TEXT 0x4000
#define RT_O_BINARY 0x8000
#define RT_O_WTEXT 0x10000
#define RT_O_U16TEXT 0x20000
#define RT_O_U8TEXT 0x40000
#define RT_S_IWRITE 0x0080

/* ---- msvcrt's low-level I/O table, the __pioinfo data export ----
   Some apps read and write msvcrt's descriptor table directly: Perl sets an entry's handle to
   INVALID_HANDLE_VALUE after closesocket so that _close frees the descriptor without closing
   the socket a second time. msvcrt.dll keeps 64 pointers (IOINFO_ARRAYS) to blocks of 32
   (IOINFO_ARRAY_ELTS) entries of this layout, 56 bytes on x64, for descriptors 0 to 2047; a
   block exists once a descriptor in it was opened. Descriptors here are host descriptors, so
   entry n mirrors host descriptor n. The table is kept only after the first module that imports
   __pioinfo asks for it, so other apps pay nothing.
   shortcut: entries track the descriptors this C runtime opens, dups and closes; one made by
   _popen or by a host call and never passed through _open_osfhandle stays empty. Hook those
   paths too if an app reads such an entry. */
typedef struct {
    uint64_t osfhnd;       /* the Win32 handle, or INVALID_HANDLE_VALUE (-1) */
    uint8_t osfile;        /* FOPEN 0x01, FEOFLAG 0x02, FCRLF 0x04, FPIPE 0x08, FNOINHERIT 0x10,
                              FAPPEND 0x20, FDEV 0x40, FTEXT 0x80 */
    uint8_t pipech;        /* look-ahead byte for pipes and devices, LF when empty */
    uint8_t pad[2];
    int32_t lockinitflag;
    uint8_t lock[40];      /* CRITICAL_SECTION */
} RtCrtIoInfo;
_Static_assert(sizeof(RtCrtIoInfo) == 56, "msvcrt.dll ioinfo is 56 bytes on x64");
#define RT_IOINFO_L2E 5
#define RT_IOINFO_ELTS (1 << RT_IOINFO_L2E)
#define RT_IOINFO_ARRAYS 64
#define RT_FOPEN 0x01u
#define RT_FPIPE 0x08u
#define RT_FNOINHERIT 0x10u
#define RT_FAPPEND 0x20u
#define RT_FDEV 0x40u
#define RT_FTEXT 0x80u
static RtCrtIoInfo *g_crt_pioinfo[RT_IOINFO_ARRAYS];
static bool g_crt_pioinfo_on;
static pthread_mutex_t g_crt_pioinfo_mu = PTHREAD_MUTEX_INITIALIZER;

/* The entry for `fd`, making its block when `create`; NULL when the table is off or fd is out
   of msvcrt's range. Takes g_crt_pioinfo_mu held. */
static RtCrtIoInfo *rt_crt_ioinfo_locked(int fd, bool create) {
    if (!g_crt_pioinfo_on || fd < 0 || fd >= RT_IOINFO_ARRAYS * RT_IOINFO_ELTS) return NULL;
    RtCrtIoInfo **blk = &g_crt_pioinfo[fd >> RT_IOINFO_L2E];
    if (!*blk) {
        if (!create) return NULL;
        RtCrtIoInfo *b = (RtCrtIoInfo*)calloc(RT_IOINFO_ELTS, sizeof(RtCrtIoInfo));
        if (!b) return NULL;
        for (int i = 0; i < RT_IOINFO_ELTS; i++) { b[i].osfhnd = ~0ULL; b[i].pipech = 10; }
        *blk = b;
    }
    return &(*blk)[fd & (RT_IOINFO_ELTS - 1)];
}

/* Records an open descriptor with its _O_* flags (text mode unless _O_BINARY). */
static void rt_crt_ioinfo_open(int fd, int wflags) {
    if (!g_crt_pioinfo_on) return;
    struct stat st;
    uint8_t f = RT_FOPEN;
    if (!(wflags & RT_O_BINARY)) f |= RT_FTEXT;
    if (wflags & RT_O_APPEND) f |= RT_FAPPEND;
    if (wflags & RT_O_NOINHERIT) f |= RT_FNOINHERIT;
    if (fstat(fd, &st) == 0) {
        if (S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode)) f |= RT_FPIPE;
        else if (S_ISCHR(st.st_mode)) f |= RT_FDEV;
    }
    pthread_mutex_lock(&g_crt_pioinfo_mu);
    RtCrtIoInfo *e = rt_crt_ioinfo_locked(fd, true);
    if (e) { e->osfhnd = RT_HANDLE_FD_OFFSET + (uint64_t)fd; e->osfile = f; e->pipech = 10; }
    pthread_mutex_unlock(&g_crt_pioinfo_mu);
}

/* _setmode: the entry's FTEXT follows the descriptor's mode. */
static void rt_crt_ioinfo_set_text(int fd, bool text) {
    if (!g_crt_pioinfo_on) return;
    pthread_mutex_lock(&g_crt_pioinfo_mu);
    RtCrtIoInfo *e = rt_crt_ioinfo_locked(fd, false);
    if (e && (e->osfile & RT_FOPEN)) e->osfile = (uint8_t)(text ? (e->osfile | RT_FTEXT) : (e->osfile & ~RT_FTEXT));
    pthread_mutex_unlock(&g_crt_pioinfo_mu);
}

/* Frees the entry of a closed descriptor. */
static void rt_crt_ioinfo_close(int fd) {
    if (!g_crt_pioinfo_on) return;
    pthread_mutex_lock(&g_crt_pioinfo_mu);
    RtCrtIoInfo *e = rt_crt_ioinfo_locked(fd, false);
    if (e) { e->osfhnd = ~0ULL; e->osfile = 0; e->pipech = 10; }
    pthread_mutex_unlock(&g_crt_pioinfo_mu);
}

/* 1 when the app cleared the handle of an open entry (osfhnd = INVALID_HANDLE_VALUE): _close
   then frees the descriptor without closing anything, as msvcrt does. 0 otherwise. */
static bool rt_crt_ioinfo_detached(int fd) {
    if (!g_crt_pioinfo_on) return false;
    pthread_mutex_lock(&g_crt_pioinfo_mu);
    RtCrtIoInfo *e = rt_crt_ioinfo_locked(fd, false);
    bool detached = e && (e->osfile & RT_FOPEN) && e->osfhnd == ~0ULL;
    pthread_mutex_unlock(&g_crt_pioinfo_mu);
    return detached;
}

/* The handle the table holds for an open entry, or 0 when the entry is not tracked. */
static uint64_t rt_crt_ioinfo_handle(int fd) {
    if (!g_crt_pioinfo_on) return 0;
    pthread_mutex_lock(&g_crt_pioinfo_mu);
    RtCrtIoInfo *e = rt_crt_ioinfo_locked(fd, false);
    uint64_t h = (e && (e->osfile & RT_FOPEN)) ? e->osfhnd : 0;
    pthread_mutex_unlock(&g_crt_pioinfo_mu);
    return h;
}

/* The __pioinfo export: turns the table on and enters the standard descriptors. */
static RtCrtIoInfo **rt_crt_pioinfo(void) {
    if (!g_crt_pioinfo_on) {
        g_crt_pioinfo_on = true;
        pthread_mutex_lock(&g_crt_pioinfo_mu);
        rt_crt_ioinfo_locked(0, true); /* block 0 always exists, as in msvcrt */
        pthread_mutex_unlock(&g_crt_pioinfo_mu);
        for (int fd = 0; fd < 3; fd++) if (fcntl(fd, F_GETFD) != -1) rt_crt_ioinfo_open(fd, 0);
    }
    return g_crt_pioinfo;
}

/* Windows sharing for CRT opens, through the table CreateFile checks (g_open_files), so a
   _SH_DENYRW open keeps both CRT and Win32 opens out. _SH_DENYRW 0x10, _SH_DENYWR 0x20,
   _SH_DENYRD 0x30, _SH_DENYNO 0x40; opens without a share flag (_open, fopen) deny nothing. */
#define RT_SH_DENYNO 0x40
static uint32_t rt_crt_share_mode(int shflag) {
    switch (shflag) {
    case 0x10: return 0;
    case 0x20: return 1; /* FILE_SHARE_READ */
    case 0x30: return 2; /* FILE_SHARE_WRITE */
    default: return 3;
    }
}
static uint32_t rt_crt_share_access(int wflags) {
    int a = wflags & 3;
    return (a != RT_O_WRONLY ? 0x80000000u : 0u) | (a != 0 ? 0x40000000u : 0u);
}
/* Both take g_open_files_mu held. */
static bool rt_crt_share_conflict_locked(const char *host, uint32_t access, uint32_t share) {
    struct stat st;
    if (stat(host, &st) != 0 || !S_ISREG(st.st_mode)) return false;
    for (int i = 0; i < RT_MAX_OPEN_FILES; i++) {
        if (g_open_files[i].in_use && g_open_files[i].dev == st.st_dev && g_open_files[i].ino == st.st_ino &&
            rt_share_conflicts(&g_open_files[i], access, share)) return true;
    }
    return false;
}
static void rt_crt_share_record_locked(int fd, uint32_t access, uint32_t share) {
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) return;
    for (int i = 0; i < RT_MAX_OPEN_FILES; i++) {
        if (!g_open_files[i].in_use) {
            g_open_files[i].in_use = true; g_open_files[i].fd = fd;
            g_open_files[i].dev = st.st_dev; g_open_files[i].ino = st.st_ino;
            g_open_files[i].access = access; g_open_files[i].share = share;
            return;
        }
    }
}
static void rt_crt_share_forget(int fd) {
    pthread_mutex_lock(&g_open_files_mu);
    for (int i = 0; i < RT_MAX_OPEN_FILES; i++) {
        if (g_open_files[i].in_use && g_open_files[i].fd == fd) { g_open_files[i].in_use = false; break; }
    }
    pthread_mutex_unlock(&g_open_files_mu);
}
/* _dup2(a, b) closed b's file and made b another descriptor of a's: b's record goes, and b gets
   a copy of a's, as DuplicateHandle gives a duplicate. */
static void rt_crt_share_dup(int a, int b) {
    pthread_mutex_lock(&g_open_files_mu);
    int src = -1;
    for (int i = 0; i < RT_MAX_OPEN_FILES; i++) {
        if (g_open_files[i].in_use && g_open_files[i].fd == b) g_open_files[i].in_use = false;
        else if (g_open_files[i].in_use && g_open_files[i].fd == a && src < 0) src = i;
    }
    for (int j = 0; src >= 0 && j < RT_MAX_OPEN_FILES; j++) {
        if (!g_open_files[j].in_use) { g_open_files[j] = g_open_files[src]; g_open_files[j].fd = b; break; }
    }
    pthread_mutex_unlock(&g_open_files_mu);
}

static int rt_crt_open_host_locked(const char *host, int wflags, int pmode, uint32_t access, uint32_t share);
static int rt_crt_open_host(const char *host, int wflags, int pmode, int shflag) {
    uint32_t access = rt_crt_share_access(wflags), share = rt_crt_share_mode(shflag);
    /* _SH_SECURE (fopen_s): others may read a file opened for reading, nothing else. */
    if (shflag == 0x80) share = (access & 0x40000000u) ? 0u : 1u;
    pthread_mutex_lock(&g_open_files_mu);
    /* Checked before O_TRUNC can touch a file another handle denies. */
    if (rt_crt_share_conflict_locked(host, access, share)) {
        pthread_mutex_unlock(&g_open_files_mu);
        rt_crt_fail(RT_WEACCES);
        return -1;
    }
    int fd = rt_crt_open_host_locked(host, wflags, pmode, access, share);
    pthread_mutex_unlock(&g_open_files_mu);
    return fd;
}
static int rt_crt_open_host_locked(const char *host, int wflags, int pmode, uint32_t access, uint32_t share) {
    int flags;
    switch (wflags & 3) {
    case 0: flags = O_RDONLY; break;
    case RT_O_WRONLY: flags = O_WRONLY; break;
    case RT_O_RDWR: flags = O_RDWR; break;
    default: rt_crt_fail(RT_WEINVAL); return -1;
    }
    if (wflags & RT_O_APPEND) flags |= O_APPEND;
    if (wflags & RT_O_CREAT) flags |= O_CREAT;
    if (wflags & RT_O_TRUNC) flags |= O_TRUNC;
    if (wflags & RT_O_EXCL) flags |= O_EXCL;
    if (wflags & RT_O_NOINHERIT) flags |= O_CLOEXEC;
    mode_t mode = 0666;
    if ((wflags & RT_O_CREAT) && (!(pmode & RT_S_IWRITE) || (g_crt_umask & RT_S_IWRITE))) mode = 0444;
    int fd = open(host, flags | O_NOCTTY, mode);
    if (fd < 0) {
        int e = errno;
        /* Windows reports opening a directory for reading or writing as EACCES. */
        if (e == EISDIR) e = EACCES;
        rt_crt_fail_host(e);
        return -1;
    }
    struct stat st;
    if ((flags & O_ACCMODE) != O_RDONLY && fstat(fd, &st) == 0 && S_ISDIR(st.st_mode)) {
        close(fd); rt_crt_fail(RT_WEACCES); return -1;
    }
    /* shortcut: _O_TEMPORARY unlinks the file at once (POSIX has no delete-on-last-close); the
       name disappears before the handle closes, where Windows keeps it until then. */
    if (wflags & RT_O_TEMPORARY) unlink(host);
    rt_crt_share_record_locked(fd, access, share);
    if (fd < RT_CRT_MAX_FD) {
        uint32_t m = 0;
        if (wflags & RT_O_BINARY) m = RT_O_BINARY;
        else if (wflags & RT_O_U16TEXT) m = RT_O_U16TEXT;
        else if (wflags & RT_O_U8TEXT) m = RT_O_U8TEXT;
        else if (wflags & RT_O_WTEXT) m = RT_O_WTEXT;
        g_crt_fd_mode[fd] = m;
    }
    rt_crt_ioinfo_open(fd, wflags);
    return fd;
}
static int rt_crt_open(const char *path, int wflags, int pmode, int shflag) {
    char host[2048];
    if (!rt_crt_map_path(path, host, sizeof(host))) return -1;
    return rt_crt_open_host(host, wflags, pmode, shflag);
}
static int rt_crt_wopen(const uint16_t *wpath, int wflags, int pmode, int shflag) {
    char host[2048];
    if (!rt_crt_map_wpath(wpath, host, sizeof(host))) return -1;
    return rt_crt_open_host(host, wflags, pmode, shflag);
}

static bool rt_crt_fd_valid(int fd) { return fd >= 0 && fcntl(fd, F_GETFD) != -1; }

/* _close goes through CloseHandle's teardown (sharing records and the rest of the Win32 handle
   state), so a descriptor from _open_osfhandle releases what CreateFile set up. CloseHandle keeps
   the standard descriptors open, but _close(0..2) closes them. */
static int rt_crt_close(int fd) {
    /* The app cleared the entry's handle in __pioinfo: free the descriptor, close nothing. */
    if (rt_crt_ioinfo_detached(fd)) {
        rt_crt_ioinfo_close(fd);
        if (fd < RT_CRT_MAX_FD) g_crt_fd_mode[fd] = 0;
        return 0;
    }
    if (!rt_crt_fd_valid(fd)) { rt_crt_fail(RT_WEBADF); return -1; }
    rt_crt_ioinfo_close(fd);
    if (fd < RT_CRT_MAX_FD) g_crt_fd_mode[fd] = 0;
    if (fd > 2) {
        if (!rt_win_close_handle(RT_HANDLE_FD_OFFSET + (uint64_t)fd)) { rt_crt_fail(rt_crt_errno_from_win32(g_last_error)); return -1; }
        return 0;
    }
    rt_crt_share_forget(fd);
    if (rt_close_fd(fd) != 0) { rt_crt_fail_host(errno); return -1; }
    return 0;
}

/* ---- fopen mode strings: r w a, +, b t, c n, S R T D N, x, ccs=ENCODING ---- */
typedef struct { int wflags; int enc; bool del; bool ok; bool read, write; } RtCrtMode;
static RtCrtMode rt_crt_parse_mode(const char *m) {
    RtCrtMode r = { 0, RT_ENC_ANSI, false, false, false, false };
    if (!m) return r;
    while (*m == ' ') m++;
    switch (*m) {
    case 'r': r.wflags = 0; r.read = true; break;
    case 'w': r.wflags = RT_O_WRONLY | RT_O_CREAT | RT_O_TRUNC; r.write = true; break;
    case 'a': r.wflags = RT_O_WRONLY | RT_O_CREAT | RT_O_APPEND; r.write = true; break;
    default: return r;
    }
    m++;
    for (; *m && *m != ','; m++) {
        switch (*m) {
        case '+': r.wflags = (r.wflags & ~3) | RT_O_RDWR; r.read = r.write = true; break;
        case 'b': r.wflags |= RT_O_BINARY; break;
        case 't': r.wflags |= RT_O_TEXT; break;
        case 'x': if (!(r.wflags & RT_O_CREAT)) return r; r.wflags |= RT_O_EXCL; break;
        case 'N': r.wflags |= RT_O_NOINHERIT; break;
        case 'D': r.del = true; break;
        case 'c': case 'n': case 'S': case 'R': case 'T': case ' ': break;
        default: return r;
        }
    }
    if (*m == ',') {
        m++;
        while (*m == ' ') m++;
        if (strncmp(m, "ccs", 3) != 0) return r;
        m += 3;
        while (*m == ' ') m++;
        if (*m != '=') return r;
        m++;
        while (*m == ' ') m++;
        if (strcasecmp(m, "UTF-8") == 0) r.enc = RT_ENC_UTF8;
        else if (strcasecmp(m, "UTF-16LE") == 0 || strcasecmp(m, "UNICODE") == 0) r.enc = RT_ENC_UTF16;
        else return r;
    }
    r.ok = true;
    return r;
}

static const char *rt_crt_host_mode(RtCrtMode md) {
    return md.read && md.write ? ((md.wflags & RT_O_APPEND) ? "a+" : "r+")
         : md.write ? ((md.wflags & RT_O_APPEND) ? "a" : "w") : "r";
}
static int rt_crt_mode_flag(RtCrtMode md) { return (md.read && md.write) ? RT_IORW : md.write ? RT_IOWRT : RT_IOREAD; }
/* Wraps `fd` in a stream in the reserved slot `idx`. On failure nothing is closed or released:
   the caller owns both. */
static uint64_t rt_crt_fdopen_mode(int fd, RtCrtMode md, const char *host_path, int idx) {
    FILE *fp = fdopen(fd, rt_crt_host_mode(md));
    if (!fp) { rt_crt_fail_host(errno); return 0; }
    rt_crt_install_stream(idx, fp, rt_crt_mode_flag(md));
    RtCrtStream *s = &g_crt_streams[idx];
    s->enc = md.enc;
    if (md.del && host_path) s->tmp_path = strdup(host_path);
    if (md.enc != RT_ENC_ANSI) {
        /* ccs= streams: a BOM at the start picks the encoding when reading; new files get one. */
        struct stat st;
        bool empty = fstat(fd, &st) == 0 && st.st_size == 0;
        if (md.read && !empty && !(md.wflags & RT_O_APPEND)) {
            unsigned char bom[3];
            size_t n = fread(bom, 1, 3, fp);
            if (n >= 2 && bom[0] == 0xFF && bom[1] == 0xFE) { s->enc = RT_ENC_UTF16; fseek(fp, 2, SEEK_SET); }
            else if (n == 3 && bom[0] == 0xEF && bom[1] == 0xBB && bom[2] == 0xBF) { s->enc = RT_ENC_UTF8; }
            else fseek(fp, 0, SEEK_SET);
        } else if (md.write && empty) {
            if (md.enc == RT_ENC_UTF16) fwrite("\xFF\xFE", 1, 2, fp);
            else fwrite("\xEF\xBB\xBF", 1, 3, fp);
        }
    }
    return rt_crt_stream_ptr(idx);
}

static uint64_t rt_crt_fopen_host(const char *host, const char *mode, int shflag) {
    RtCrtMode md = rt_crt_parse_mode(mode);
    if (!md.ok) { rt_crt_fail(RT_WEINVAL); return 0; }
    int idx = rt_crt_reserve_stream();
    if (idx < 0) return 0;
    int fd = rt_crt_open_host(host, md.wflags, 0x0180 /* _S_IREAD | _S_IWRITE */, shflag);
    if (fd < 0) { rt_crt_release_stream(idx); return 0; }
    uint64_t f = rt_crt_fdopen_mode(fd, md, host, idx);
    if (!f) {
        int e = g_crt_errno;
        rt_crt_close(fd);
        rt_crt_release_stream(idx);
        g_crt_errno = e;
    }
    return f;
}
static uint64_t rt_crt_fopen(const char *path, const char *mode, int shflag) {
    char host[2048];
    if (!mode) { rt_crt_fail(RT_WEINVAL); return 0; }
    if (!rt_crt_map_path(path, host, sizeof(host))) return 0;
    return rt_crt_fopen_host(host, mode, shflag);
}
static uint64_t rt_crt_wfopen(const uint16_t *wpath, const uint16_t *wmode, int shflag) {
    char host[2048];
    char *mode = rt_crt_w2u(wmode);
    if (!mode) { rt_crt_fail(RT_WEINVAL); return 0; }
    uint64_t f = 0;
    if (rt_crt_map_wpath(wpath, host, sizeof(host))) f = rt_crt_fopen_host(host, mode, shflag);
    free(mode);
    return f;
}
/* Detaches a host stream from its descriptor before fclose: drops the buffered data and points
   the FILE at a fresh /dev/null descriptor, which fclose then closes. */
#if defined(__GLIBC__)
#include <stdio_ext.h>
#endif
static void rt_crt_stream_drop_fd(FILE *fp) {
    int nul = open("/dev/null", O_RDWR | O_CLOEXEC);
#if defined(__APPLE__)
    fpurge(fp);
    if (nul >= 0 && nul <= SHRT_MAX) { fp->_file = (short)nul; return; }
#elif defined(__GLIBC__)
    __fpurge(fp);
    if (nul >= 0) { fp->_fileno = nul; return; }
#endif
    /* shortcut: on other C libraries (or without /dev/null) the stream keeps its descriptor
       number, so a reused number can still be flushed into and closed. Add that library's FILE
       field here when Rosettost runs on one. */
    if (nul >= 0) close(nul);
}
static int rt_crt_fclose(uint64_t g) {
    int i = rt_crt_stream_index(g);
    if (i < 0) { rt_crt_fail(RT_WEINVAL); return -1; }
    pthread_mutex_lock(&g_crt_streams_mu);
    RtCrtStream *s = &g_crt_streams[i];
    FILE *fp = s->fp;
    char *tmp = s->tmp_path;
    s->fp = NULL;
    s->in_use = false;
    s->tmp_path = NULL;
    pthread_mutex_unlock(&g_crt_streams_mu);
    int fd = fileno(fp);
    if (fd >= 0 && fd < RT_CRT_MAX_FD) g_crt_fd_mode[fd] = 0;
    /* A descriptor whose handle the app cleared in __pioinfo (Perl, after closesocket) is freed
       without touching the handle. The host descriptor number may already belong to another
       file, so the stream's buffer is dropped and the stream is closed on a descriptor of its
       own: nothing is written to or closed on the old number. */
    bool detached = fd >= 0 && rt_crt_ioinfo_detached(fd);
    if (detached) rt_crt_stream_drop_fd(fp);
    else if (fd >= 0) rt_crt_share_forget(fd);
    if (fd >= 0) rt_crt_ioinfo_close(fd);
    int rc = fclose(fp);
    int err = errno;
    if (detached) rc = 0; /* the handle was already closed or handed over, as on Windows */
    if (tmp) { unlink(tmp); free(tmp); }
    if (rc != 0) { rt_crt_fail_host(err); return -1; }
    return 0;
}
/* freopen(path, mode, stream): the host freopen reopens the same FILE object with the new access
   mode and keeps its descriptor number, so stdout stays &_iob[1] and fd 1. Sharing is checked
   first, as for fopen. On failure the stream is closed, as on Windows. */
static uint64_t rt_crt_freopen(const char *path, const char *mode, uint64_t g) {
    int i = rt_crt_stream_index(g);
    if (i < 0 || !mode) { rt_crt_fail(RT_WEINVAL); return 0; }
    RtCrtMode md = rt_crt_parse_mode(mode);
    if (!md.ok) { rt_crt_fail(RT_WEINVAL); return 0; }
    FILE *fp = g_crt_streams[i].fp;
    if (!path) {
        /* Only the mode changes: text/binary is not translated here, so nothing to do. */
        return g;
    }
    char host[2048];
    if (!rt_crt_map_path(path, host, sizeof(host))) return 0;
    /* The host freopen creates and truncates itself, so "w+" stays "w+" here (fopen opens the
       descriptor first and wraps it in "r+"). */
    char hm[4];
    snprintf(hm, sizeof(hm), "%s", (md.read && md.write && (md.wflags & RT_O_TRUNC)) ? "w+" : rt_crt_host_mode(md));
    if (md.wflags & RT_O_EXCL) strcat(hm, "x");
    uint32_t access = rt_crt_share_access(md.wflags), share = rt_crt_share_mode(RT_SH_DENYNO);
    int old_fd = fileno(fp);
    fflush(fp);
    if (old_fd >= 0) rt_crt_share_forget(old_fd);
    pthread_mutex_lock(&g_open_files_mu);
    if (rt_crt_share_conflict_locked(host, access, share)) {
        pthread_mutex_unlock(&g_open_files_mu);
        /* The original stream is closed even when the new file can't be opened. */
        rt_crt_fclose(g);
        rt_crt_fail(RT_WEACCES);
        return 0;
    }
    FILE *nfp = freopen(host, hm, fp);
    /* The host freopen closed the old descriptor whether or not the new open worked. */
    if (old_fd >= 0) rt_crt_ioinfo_close(old_fd);
    if (nfp) rt_crt_share_record_locked(fileno(nfp), access, share);
    pthread_mutex_unlock(&g_open_files_mu);
    if (!nfp) {
        rt_crt_fail_host(errno);
        rt_crt_release_stream(i);
        return 0;
    }
    int fd = fileno(nfp);
    if (fd >= 0 && fd < RT_CRT_MAX_FD) g_crt_fd_mode[fd] = 0;
    rt_crt_ioinfo_open(fd, md.wflags);
    g_crt_iob[i].flag = rt_crt_mode_flag(md);
    g_crt_iob[i].file = fd;
    g_crt_streams[i].enc = md.enc;
    g_crt_streams[i].pend_in_n = 0;
    g_crt_streams[i].pend_out = 0;
    return g;
}

/* ---- wide character stream I/O ---- */
static int rt_crt_stream_enc(int i) {
    RtCrtStream *s = &g_crt_streams[i];
    if (s->enc != RT_ENC_ANSI) return s->enc;
    return rt_crt_fd_enc(fileno(s->fp));
}
/* Write one UTF-16 unit. Returns false on a write error. */
static bool rt_crt_putwc_unit(int i, uint16_t u) {
    RtCrtStream *s = &g_crt_streams[i];
    FILE *fp = s->fp;
    int enc = rt_crt_stream_enc(i);
    if (enc == RT_ENC_UTF16 && !isatty(fileno(fp))) {
        unsigned char b[2] = { (unsigned char)(u & 0xFF), (unsigned char)(u >> 8) };
        return fwrite(b, 1, 2, fp) == 2;
    }
    uint32_t cp = u;
    if (u >= 0xD800 && u <= 0xDBFF) { s->pend_out = u; return true; }
    if (u >= 0xDC00 && u <= 0xDFFF) {
        if (!s->pend_out) cp = 0xFFFD;
        else cp = 0x10000u + (((uint32_t)(s->pend_out - 0xD800) << 10) | (u - 0xDC00u));
    } else if (s->pend_out) {
        char rep[3] = { (char)0xEF, (char)0xBF, (char)0xBD };
        fwrite(rep, 1, 3, fp);
    }
    s->pend_out = 0;
    char buf[4];
    size_t n = rt_crt_utf8_encode(cp, buf);
    return fwrite(buf, 1, n, fp) == n;
}
static bool rt_crt_putws_n(int i, const uint16_t *w, size_t n) {
    for (size_t k = 0; k < n; k++) if (!rt_crt_putwc_unit(i, w[k])) return false;
    return true;
}
/* Read one UTF-16 unit, or -1 (WEOF) at end of file or on error. */
static int rt_crt_getwc_unit(int i) {
    RtCrtStream *s = &g_crt_streams[i];
    if (s->pend_in_n > 0) {
        int u = s->pend_in[0];
        s->pend_in[0] = s->pend_in[1];
        s->pend_in_n--;
        return u;
    }
    FILE *fp = s->fp;
    int enc = rt_crt_stream_enc(i);
    if (enc == RT_ENC_UTF16 && !isatty(fileno(fp))) {
        int a = fgetc(fp);
        if (a == EOF) return -1;
        int b = fgetc(fp);
        if (b == EOF) return -1;
        return a | (b << 8);
    }
    int b0 = fgetc(fp);
    if (b0 == EOF) return -1;
    unsigned char buf[4] = { (unsigned char)b0 };
    size_t need = (b0 < 0x80) ? 1 : ((b0 & 0xE0) == 0xC0) ? 2 : ((b0 & 0xF0) == 0xE0) ? 3 : ((b0 & 0xF8) == 0xF0) ? 4 : 1;
    size_t have = 1;
    while (have < need) {
        int b = fgetc(fp);
        if (b == EOF) break;
        if ((b & 0xC0) != 0x80) { ungetc(b, fp); break; }
        buf[have++] = (unsigned char)b;
    }
    uint32_t cp;
    size_t used = rt_crt_utf8_decode(buf, have, &cp);
    if (used == 0 || used == (size_t)-2) {
        /* Not UTF-8: Windows' C locale reads each byte as the character of the same value. */
        cp = buf[0];
        for (size_t k = have; k-- > 1;) ungetc(buf[k], fp);
    }
    if (cp >= 0x10000) {
        cp -= 0x10000;
        s->pend_in[0] = (uint16_t)(0xDC00 + (cp & 0x3FF));
        s->pend_in_n = 1;
        return 0xD800 + (int)(cp >> 10);
    }
    return (int)cp;
}
static int rt_crt_ungetwc(int i, int u) {
    if (u == -1 || u == 0xFFFF) return -1;
    RtCrtStream *s = &g_crt_streams[i];
    if (s->pend_in_n >= 2) return -1;
    if (s->pend_in_n == 1) s->pend_in[1] = s->pend_in[0];
    s->pend_in[0] = (uint16_t)u;
    s->pend_in_n++;
    return u;
}

/* gets_s / fgets-style line read into a guest buffer. */
static uint64_t rt_crt_fgets(char *buf, int n, uint64_t g) {
    FILE *fp = rt_crt_fp(g);
    if (!fp || !buf || n <= 0) { rt_crt_fail(RT_WEINVAL); return 0; }
    char *r = fgets(buf, n, fp);
    rt_crt_sync_flags(g);
    return (uint64_t)(uintptr_t)r;
}
static uint64_t rt_crt_fgetws(uint16_t *buf, int n, uint64_t g) {
    int i = rt_crt_stream_index(g);
    if (i < 0 || !buf || n <= 0) { rt_crt_fail(RT_WEINVAL); return 0; }
    int k = 0;
    while (k < n - 1) {
        int u = rt_crt_getwc_unit(i);
        if (u < 0) break;
        buf[k++] = (uint16_t)u;
        if (u == '\n') break;
    }
    rt_crt_sync_flags(g);
    if (k == 0) return 0;
    buf[k] = 0;
    return (uint64_t)(uintptr_t)buf;
}

/* setvbuf with Windows constants: _IOFBF 0, _IOLBF 0x40, _IONBF 4. */
static int rt_crt_setvbuf(uint64_t g, char *buf, int wmode, size_t size) {
    FILE *fp = rt_crt_fp(g);
    if (!fp) { rt_crt_fail(RT_WEINVAL); return -1; }
    int mode;
    if (wmode == 0) mode = _IOFBF;
    else if (wmode == 0x40) mode = _IOLBF;
    else if (wmode == 4) mode = _IONBF;
    else { rt_crt_fail(RT_WEINVAL); return -1; }
    if (mode != _IONBF && (size < 2 || size > INT32_MAX)) { rt_crt_fail(RT_WEINVAL); return -1; }
    return setvbuf(fp, mode == _IONBF ? NULL : buf, mode, size) == 0 ? 0 : -1;
}

static uint64_t rt_crt_tmpfile(void) {
    int idx = rt_crt_reserve_stream();
    if (idx < 0) return 0;
    FILE *fp = tmpfile();
    if (!fp) { rt_crt_fail_host(errno); rt_crt_release_stream(idx); return 0; }
    rt_crt_install_stream(idx, fp, RT_IORW);
    return rt_crt_stream_ptr(idx);
}

/* Unique Windows-form names in the temp folder (tmpnam, _tempnam). */
static _Thread_local char g_crt_tmpnam_buf[260];
static unsigned g_crt_tmp_counter = 0;
/* msvcrt's tmpnam fills an L_tmpnam (14-byte) buffer with a short name. msvcrt places it at the
   root of the current drive; on a Mac that folder isn't writable, so the name is relative to the
   current folder instead ("s<pid>.<n>", at most 13 characters). */
static bool rt_crt_short_tmpnam(char *out, size_t cap) {
    for (int attempt = 0; attempt < 1000; attempt++) {
        unsigned n = __atomic_add_fetch(&g_crt_tmp_counter, 1u, __ATOMIC_RELAXED);
        char name[32];
        int len = snprintf(name, sizeof(name), "s%x.%x", (unsigned)getpid() & 0xFFFFFu, n & 0xFFFFFFu);
        if (len < 0 || (size_t)len + 1 > cap) { rt_crt_fail(RT_WERANGE); return false; }
        struct stat st;
        if (lstat(name, &st) != 0) { memcpy(out, name, (size_t)len + 1); return true; }
    }
    rt_crt_fail(RT_WEEXIST);
    return false;
}
static bool rt_crt_make_temp_name(const char *dir_host, const char *prefix, char *out, size_t cap) {
    for (int attempt = 0; attempt < 1000; attempt++) {
        unsigned n = __atomic_add_fetch(&g_crt_tmp_counter, 1u, __ATOMIC_RELAXED);
        char host[2048];
        snprintf(host, sizeof(host), "%s/%s%x.%x", dir_host, prefix ? prefix : "t", (unsigned)getpid(), n);
        struct stat st;
        if (lstat(host, &st) != 0) {
            if (!rt_host_to_win_path(host, out, cap)) { rt_crt_fail(RT_WERANGE); return false; }
            return true;
        }
    }
    rt_crt_fail(RT_WEEXIST);
    return false;
}
static const char *rt_crt_tmp_dir(void) {
    const char *t = getenv("TMPDIR");
    if (!t || !*t) t = "/tmp";
    return t;
}
static void rt_crt_strip_slash(char *p) { size_t n = strlen(p); while (n > 1 && p[n - 1] == '/') p[--n] = 0; }

/* _mktemp: replace the trailing "XXXXXX" with a letter and the process id's digits, as msvcrt
   does, trying letters a-z until the name is unused. */
static char *rt_crt_mktemp(char *tmpl) {
    if (!tmpl) { rt_crt_fail(RT_WEINVAL); return NULL; }
    size_t n = strlen(tmpl);
    if (n < 6 || strcmp(tmpl + n - 6, "XXXXXX") != 0) { rt_crt_fail(RT_WEINVAL); return NULL; }
    char digits[6];
    unsigned pid = (unsigned)getpid();
    for (int k = 4; k >= 0; k--) { digits[k] = (char)('0' + pid % 10); pid /= 10; }
    for (char letter = 'a'; letter <= 'z'; letter++) {
        tmpl[n - 6] = letter;
        memcpy(tmpl + n - 5, digits, 5);
        char host[2048];
        struct stat st;
        if (!rt_crt_map_path(tmpl, host, sizeof(host)) || lstat(host, &st) != 0) return tmpl;
    }
    tmpl[0] = 0;
    rt_crt_fail(RT_WEEXIST);
    return NULL;
}

/* ---- file status in Windows struct layouts ---- */
typedef struct { uint32_t dev; uint16_t mode; int64_t size; int64_t atime, mtime, ctime; } RtCrtStat;
static bool rt_crt_has_exe_ext(const char *path) {
    const char *dot = path ? strrchr(path, '.') : NULL;
    if (!dot || strchr(dot, '/') || strchr(dot, '\\')) return false;
    return strcasecmp(dot, ".exe") == 0 || strcasecmp(dot, ".com") == 0 || strcasecmp(dot, ".bat") == 0 || strcasecmp(dot, ".cmd") == 0;
}
/* Windows st_mode: type bits, read always, write unless read-only, execute for folders and
   programs (by extension), each copied to group and other. */
static void rt_crt_from_host_stat(const struct stat *st, const char *path, int fd, RtCrtStat *o) {
    uint16_t perm = 0x0100;
    if (st->st_mode & S_IWUSR) perm |= 0x0080;
    uint16_t type;
    if (S_ISDIR(st->st_mode)) { type = 0x4000; perm |= 0x0040; }
    else if (S_ISCHR(st->st_mode)) type = 0x2000;
    else if (S_ISFIFO(st->st_mode) || S_ISSOCK(st->st_mode)) type = 0x1000;
    else { type = 0x8000; if (rt_crt_has_exe_ext(path)) perm |= 0x0040; }
    o->mode = (uint16_t)(type | perm | (perm >> 3) | (perm >> 6));
    o->dev = (fd >= 0 && (S_ISCHR(st->st_mode) || S_ISFIFO(st->st_mode))) ? (uint32_t)fd : 2u; /* drive C: */
    o->size = (S_ISREG(st->st_mode)) ? (int64_t)st->st_size : 0;
    o->atime = (int64_t)st->st_atime;
    o->mtime = (int64_t)st->st_mtime;
    o->ctime = (int64_t)st->st_ctime;
}
/* kind: 0 = _stat64i32 (48 bytes), 1 = _stat64 (56), 2 = _stat32 (36), 3 = _stat32i64 (48). */
static int rt_crt_store_stat(const RtCrtStat *s, uint8_t *out, int kind) {
    if (!out) { rt_crt_fail(RT_WEINVAL); return -1; }
    bool size32 = (kind == 0 || kind == 2);
    if (size32 && s->size > INT32_MAX) { rt_crt_fail(RT_WEOVERFLOW); return -1; }
    size_t total = (kind == 0) ? 48 : (kind == 1) ? 56 : (kind == 2) ? 36 : 48;
    memset(out, 0, total);
    uint16_t ino = 0, nlink = 1;
    memcpy(out + 0, &s->dev, 4);
    memcpy(out + 4, &ino, 2);
    memcpy(out + 6, &s->mode, 2);
    memcpy(out + 8, &nlink, 2);
    memcpy(out + 16, &s->dev, 4); /* st_rdev */
    if (kind == 0 || kind == 2) { int32_t sz = (int32_t)s->size; memcpy(out + 20, &sz, 4); }
    else { memcpy(out + 24, &s->size, 8); }
    size_t toff = (kind == 0) ? 24 : (kind == 1) ? 32 : (kind == 2) ? 24 : 32;
    if (kind == 0 || kind == 1) {
        memcpy(out + toff, &s->atime, 8); memcpy(out + toff + 8, &s->mtime, 8); memcpy(out + toff + 16, &s->ctime, 8);
    } else {
        int32_t a = (int32_t)s->atime, m = (int32_t)s->mtime, c2 = (int32_t)s->ctime;
        memcpy(out + toff, &a, 4); memcpy(out + toff + 4, &m, 4); memcpy(out + toff + 8, &c2, 4);
    }
    return 0;
}
static int rt_crt_stat_host(const char *host, const char *orig, uint8_t *out, int kind) {
    struct stat st;
    if (stat(host, &st) != 0) { rt_crt_fail_host(errno); return -1; }
    RtCrtStat s;
    rt_crt_from_host_stat(&st, orig, -1, &s);
    return rt_crt_store_stat(&s, out, kind);
}
static int rt_crt_stat(const char *path, uint8_t *out, int kind) {
    char host[2048];
    if (!out) { rt_crt_fail(RT_WEINVAL); return -1; }
    /* A trailing separator names a folder on Windows; "file.txt\" fails. */
    size_t n = path ? strlen(path) : 0;
    if (!rt_crt_map_path(path, host, sizeof(host))) return -1;
    if (n > 1 && (path[n - 1] == '\\' || path[n - 1] == '/') && !(n == 3 && path[1] == ':')) {
        struct stat st;
        if (stat(host, &st) == 0 && !S_ISDIR(st.st_mode)) { rt_crt_fail(RT_WENOENT); return -1; }
    }
    return rt_crt_stat_host(host, path, out, kind);
}
static int rt_crt_wstat(const uint16_t *wpath, uint8_t *out, int kind) {
    char *p = rt_crt_w2u(wpath);
    if (!p) { rt_crt_fail(RT_WEINVAL); return -1; }
    int rc = rt_crt_stat(p, out, kind);
    free(p);
    return rc;
}
static int rt_crt_fstat(int fd, uint8_t *out, int kind) {
    struct stat st;
    if (!out) { rt_crt_fail(RT_WEINVAL); return -1; }
    if (fstat(fd, &st) != 0) { rt_crt_fail_host(errno); return -1; }
    RtCrtStat s;
    rt_crt_from_host_stat(&st, NULL, fd, &s);
    return rt_crt_store_stat(&s, out, kind);
}

/* ---- _findfirst / _findnext ---- */
/* _findfirst matches names with the FindFirstFile wildcard rules, from the kernel32 file glue
   (the CRT feature always pulls in FileIo, which is emitted after this file). */
static void rt_dos_pattern(const char *in, char *out, size_t cap);
static bool rt_dos_match(const char *p, const char *s, bool ci);
typedef struct { DIR *dir; char dir_path[2048]; char pattern[512]; } RtCrtFind;
/* kind: 0 = 64i32, 1 = 64, 2 = 32, 3 = 32i64; wide names are UTF-16 [260]. */
static void rt_crt_fill_finddata(const char *dir, const char *name, uint8_t *out, int kind, bool wide) {
    char full[4096];
    snprintf(full, sizeof(full), "%s/%s", dir, name);
    struct stat st;
    memset(&st, 0, sizeof(st));
    stat(full, &st);
    uint32_t attrib = S_ISDIR(st.st_mode) ? 0x10u : 0x20u; /* _A_SUBDIR : _A_ARCH */
    if (!(st.st_mode & S_IWUSR)) attrib |= 0x01u;          /* _A_RDONLY */
    if (name[0] == '.' && strcmp(name, ".") != 0 && strcmp(name, "..") != 0) attrib |= 0x02u; /* _A_HIDDEN */
    int64_t ct = (int64_t)st.st_ctime, at = (int64_t)st.st_atime, wt = (int64_t)st.st_mtime;
    int64_t size = S_ISDIR(st.st_mode) ? 0 : (int64_t)st.st_size;
    size_t name_off;
    memcpy(out, &attrib, 4);
    if (kind == 0 || kind == 1) {
        memcpy(out + 8, &ct, 8); memcpy(out + 16, &at, 8); memcpy(out + 24, &wt, 8);
        if (kind == 0) { uint32_t s32 = (uint32_t)size; memcpy(out + 32, &s32, 4); name_off = 36; }
        else { memcpy(out + 32, &size, 8); name_off = 40; }
    } else {
        int32_t c32 = (int32_t)ct, a32 = (int32_t)at, w32 = (int32_t)wt;
        memcpy(out + 4, &c32, 4); memcpy(out + 8, &a32, 4); memcpy(out + 12, &w32, 4);
        if (kind == 2) { uint32_t s32 = (uint32_t)size; memcpy(out + 16, &s32, 4); name_off = 20; }
        else { memcpy(out + 16, &size, 8); name_off = 24; }
    }
    if (wide) {
        uint16_t *wn = (uint16_t *)(out + name_off);
        size_t n = rt_utf8_to_utf16_n(name, -1, NULL, 0);
        if (n > 260) n = 260;
        rt_utf8_to_utf16_n(name, -1, wn, 260);
        wn[n ? n - 1 : 0] = 0;
    } else {
        snprintf((char *)(out + name_off), 260, "%s", name);
    }
}
static int rt_crt_findnext(uint64_t h, uint8_t *out, int kind, bool wide) {
    RtCrtFind *f = (RtCrtFind *)(uintptr_t)h;
    if (!f || h == ~0ULL || !out) { rt_crt_fail(RT_WEINVAL); return -1; }
    struct dirent *de;
    while ((de = readdir(f->dir)) != NULL) {
        if (rt_dos_match(f->pattern, de->d_name, true)) {
            rt_crt_fill_finddata(f->dir_path, de->d_name, out, kind, wide);
            return 0;
        }
    }
    rt_crt_fail(RT_WENOENT);
    return -1;
}
static uint64_t rt_crt_findfirst(const char *spec, uint8_t *out, int kind, bool wide) {
    char host[2048];
    if (!spec || !out) { rt_crt_fail(RT_WEINVAL); return ~0ULL; }
    if (!rt_crt_map_path(spec, host, sizeof(host))) return ~0ULL;
    RtCrtFind *f = (RtCrtFind *)calloc(1, sizeof(RtCrtFind));
    if (!f) { rt_crt_fail(RT_WENOMEM); return ~0ULL; }
    char *slash = strrchr(host, '/');
    if (slash) {
        *slash = 0;
        snprintf(f->dir_path, sizeof(f->dir_path), "%s", host[0] ? host : "/");
        rt_dos_pattern(slash + 1, f->pattern, sizeof(f->pattern));
    } else {
        snprintf(f->dir_path, sizeof(f->dir_path), ".");
        rt_dos_pattern(host, f->pattern, sizeof(f->pattern));
    }
    f->dir = opendir(f->dir_path);
    if (!f->dir) { int e = errno; free(f); rt_crt_fail(e == ENOTDIR ? RT_WENOENT : rt_crt_win_errno(e)); return ~0ULL; }
    if (rt_crt_findnext((uint64_t)(uintptr_t)f, out, kind, wide) != 0) {
        closedir(f->dir); free(f); rt_crt_fail(RT_WENOENT); return ~0ULL;
    }
    return (uint64_t)(uintptr_t)f;
}
static uint64_t rt_crt_wfindfirst(const uint16_t *wspec, uint8_t *out, int kind) {
    char *spec = rt_crt_w2u(wspec);
    if (!spec) { rt_crt_fail(RT_WEINVAL); return ~0ULL; }
    uint64_t h = rt_crt_findfirst(spec, out, kind, true);
    free(spec);
    return h;
}
static int rt_crt_findclose(uint64_t h) {
    RtCrtFind *f = (RtCrtFind *)(uintptr_t)h;
    if (!f || h == ~0ULL) { rt_crt_fail(RT_WEINVAL); return -1; }
    closedir(f->dir);
    free(f);
    return 0;
}

/* ---- directories and file names ---- */
static int rt_crt_mkdir(const char *path) {
    char host[2048];
    if (!rt_crt_map_path(path, host, sizeof(host))) return -1;
    if (mkdir(host, 0777) != 0) { rt_crt_fail_host(errno); return -1; }
    return 0;
}
static int rt_crt_rmdir(const char *path) {
    char host[2048];
    if (!rt_crt_map_path(path, host, sizeof(host))) return -1;
    if (rmdir(host) != 0) {
        int e = errno;
        if (e == EEXIST) e = ENOTEMPTY;
        rt_crt_fail_host(e);
        return -1;
    }
    return 0;
}
static int rt_crt_unlink(const char *path) {
    char host[2048];
    if (!rt_crt_map_path(path, host, sizeof(host))) return -1;
    struct stat st;
    /* remove/_unlink on a folder fails with EACCES on Windows. */
    if (lstat(host, &st) == 0 && S_ISDIR(st.st_mode)) { rt_crt_fail(RT_WEACCES); return -1; }
    if (unlink(host) != 0) { rt_crt_fail_host(errno); return -1; }
    return 0;
}
/* rename never replaces an existing file on Windows (EACCES). */
static int rt_crt_rename(const char *from, const char *to) {
    char hf[2048], ht[2048];
    if (!rt_crt_map_path(from, hf, sizeof(hf)) || !rt_crt_map_path(to, ht, sizeof(ht))) return -1;
    struct stat st;
    if (lstat(hf, &st) != 0) { rt_crt_fail_host(errno); return -1; }
    if (lstat(ht, &st) == 0) { rt_crt_fail(RT_WEACCES); return -1; }
#if defined(__APPLE__) && defined(RENAME_EXCL)
    if (renamex_np(hf, ht, RENAME_EXCL) != 0) { int e = errno; rt_crt_fail(e == EEXIST ? RT_WEACCES : rt_crt_win_errno(e)); return -1; }
#else
    if (link(hf, ht) == 0) {
        if (unlink(hf) != 0) { rt_crt_fail_host(errno); return -1; }
        return 0;
    }
    if (errno == EEXIST) { rt_crt_fail(RT_WEACCES); return -1; }
    /* Folders and file systems without hard links: plain rename (the target was absent above). */
    if (rename(hf, ht) != 0) { rt_crt_fail_host(errno); return -1; }
#endif
    return 0;
}
static int rt_crt_chdir(const char *path) {
    if (!path) { rt_crt_fail(RT_WEINVAL); return -1; }
    if (!rt_win_set_cwd_a(path)) { rt_crt_fail(rt_crt_errno_from_win32(g_last_error)); return -1; }
    return 0;
}
static int rt_crt_access(const char *path, int mode) {
    char host[2048];
    if ((mode & ~6) != 0) { rt_crt_fail(RT_WEINVAL); return -1; }
    if (!rt_crt_map_path(path, host, sizeof(host))) return -1;
    struct stat st;
    if (stat(host, &st) != 0) { rt_crt_fail_host(errno); return -1; }
    /* Windows checks only the read-only attribute: folders and readable files pass mode 4. */
    if ((mode & 2) && !(st.st_mode & S_IWUSR)) { rt_crt_fail(RT_WEACCES); return -1; }
    return 0;
}
static int rt_crt_chmod(const char *path, int pmode) {
    char host[2048];
    if (!rt_crt_map_path(path, host, sizeof(host))) return -1;
    struct stat st;
    if (stat(host, &st) != 0) { rt_crt_fail_host(errno); return -1; }
    mode_t m = st.st_mode & 07777;
    if (pmode & RT_S_IWRITE) {
        m |= S_IWUSR;
    } else {
        m &= (mode_t)~(S_IWUSR | S_IWGRP | S_IWOTH);
    }
    if (chmod(host, m) != 0) { rt_crt_fail_host(errno); return -1; }
    return 0;
}
/* _getcwd(buf, size): the Windows form of the current directory; NULL buf allocates. */
static char *rt_crt_getcwd(char *buf, int size) {
    char cwd[2048];
    rt_win_cwd_copy(cwd, sizeof(cwd));
    size_t need = strlen(cwd) + 1;
    if (!buf) {
        size_t cap = (size > 0 && (size_t)size > need) ? (size_t)size : need;
        buf = (char *)malloc(cap);
        if (!buf) { rt_crt_fail(RT_WENOMEM); return NULL; }
    } else {
        if (size <= 0) { rt_crt_fail(RT_WEINVAL); return NULL; }
        if ((size_t)size < need) { rt_crt_fail(RT_WERANGE); return NULL; }
    }
    memcpy(buf, cwd, need);
    return buf;
}
static uint16_t *rt_crt_wgetcwd(uint16_t *buf, int size) {
    char cwd[2048];
    rt_win_cwd_copy(cwd, sizeof(cwd));
    size_t need = rt_utf8_to_utf16_n(cwd, -1, NULL, 0);
    if (!buf) {
        size_t cap = (size > 0 && (size_t)size > need) ? (size_t)size : need;
        buf = (uint16_t *)malloc(cap * 2);
        if (!buf) { rt_crt_fail(RT_WENOMEM); return NULL; }
    } else {
        if (size <= 0) { rt_crt_fail(RT_WEINVAL); return NULL; }
        if ((size_t)size < need) { rt_crt_fail(RT_WERANGE); return NULL; }
    }
    rt_utf8_to_utf16_n(cwd, -1, buf, need);
    return buf;
}
/* _fullpath(buf, path, max): GetFullPathName's answer in Windows form; NULL buf allocates. */
static char *rt_crt_fullpath(char *buf, const char *path, size_t max) {
    char full[2048];
    if (!path || !*path) return rt_crt_getcwd(buf, (int)(max > INT32_MAX ? INT32_MAX : max));
    if (!rt_win_full_path(path, full, sizeof(full))) { rt_crt_fail(rt_crt_errno_from_win32(g_last_error)); return NULL; }
    size_t need = strlen(full) + 1;
    if (!buf) {
        buf = (char *)malloc(need);
        if (!buf) { rt_crt_fail(RT_WENOMEM); return NULL; }
    } else if (max < need) {
        rt_crt_fail(RT_WERANGE);
        return NULL;
    }
    memcpy(buf, full, need);
    return buf;
}

/* _splitpath: drive "X:", directory up to the last separator, file name, extension from the
   last '.' of the last component. Returns 0, or EINVAL/ERANGE for the _s form. */
typedef struct { size_t drive, dir, fname, ext; } RtCrtSplitCaps;
static int rt_crt_splitpath(const char *p, char *drive, char *dir, char *fname, char *ext, RtCrtSplitCaps caps) {
    if (!p) { rt_crt_fail(RT_WEINVAL); return RT_WEINVAL; }
    const char *d_end = p;
    if (p[0] && p[1] == ':') d_end = p + 2;
    const char *last_sep = NULL;
    for (const char *q = d_end; *q; q++) if (*q == '\\' || *q == '/') last_sep = q;
    const char *name = last_sep ? last_sep + 1 : d_end;
    const char *dot = NULL;
    for (const char *q = name; *q; q++) if (*q == '.') dot = q;
    if (!dot) dot = name + strlen(name);
    struct { char *out; size_t cap; const char *start; size_t len; } parts[4] = {
        { drive, caps.drive, p, (size_t)(d_end - p) },
        { dir, caps.dir, d_end, (size_t)(name - d_end) },
        { fname, caps.fname, name, (size_t)(dot - name) },
        { ext, caps.ext, dot, strlen(dot) },
    };
    for (int i = 0; i < 4; i++) {
        if (!parts[i].out) continue;
        if (parts[i].len + 1 > parts[i].cap) {
            for (int k = 0; k < 4; k++) if (parts[k].out && parts[k].cap) parts[k].out[0] = 0;
            rt_crt_fail(RT_WERANGE);
            return RT_WERANGE;
        }
        memcpy(parts[i].out, parts[i].start, parts[i].len);
        parts[i].out[parts[i].len] = 0;
    }
    return 0;
}
static int rt_crt_makepath(char *out, size_t cap, const char *drive, const char *dir, const char *fname, const char *ext) {
    if (!out) { rt_crt_fail(RT_WEINVAL); return RT_WEINVAL; }
    size_t n = 0;
    char tmp[4096];
    if (drive && drive[0]) { tmp[n++] = drive[0]; tmp[n++] = ':'; }
    if (dir && dir[0]) {
        size_t l = strlen(dir);
        if (n + l + 1 >= sizeof(tmp)) goto range;
        memcpy(tmp + n, dir, l); n += l;
        if (dir[l - 1] != '\\' && dir[l - 1] != '/') tmp[n++] = '\\';
    }
    if (fname && fname[0]) {
        size_t l = strlen(fname);
        if (n + l >= sizeof(tmp)) goto range;
        memcpy(tmp + n, fname, l); n += l;
    }
    if (ext && ext[0]) {
        size_t l = strlen(ext);
        if (n + l + 1 >= sizeof(tmp)) goto range;
        if (ext[0] != '.') tmp[n++] = '.';
        memcpy(tmp + n, ext, l); n += l;
    }
    if (n + 1 > cap) goto range;
    memcpy(out, tmp, n);
    out[n] = 0;
    return 0;
range:
    if (cap) out[0] = 0;
    rt_crt_fail(RT_WERANGE);
    return RT_WERANGE;
}

/* ---- low-level descriptor helpers ---- */
static int64_t rt_crt_lseek(int fd, int64_t off, int origin) {
    if (origin < 0 || origin > 2) { rt_crt_fail(RT_WEINVAL); return -1; }
    off_t r = lseek(fd, (off_t)off, origin);
    if (r < 0) { rt_crt_fail_host(errno); return -1; }
    return (int64_t)r;
}
static int rt_crt_chsize(int fd, int64_t size) {
    if (size < 0) { rt_crt_fail(RT_WEINVAL); return RT_WEINVAL; }
    if (ftruncate(fd, (off_t)size) != 0) { rt_crt_fail_host(errno); return g_crt_errno; }
    return 0;
}
static int64_t rt_crt_filelength(int fd) {
    struct stat st;
    if (fstat(fd, &st) != 0) { rt_crt_fail_host(errno); return -1; }
    return (int64_t)st.st_size;
}
static int rt_crt_eof(int fd) {
    off_t cur = lseek(fd, 0, SEEK_CUR);
    if (cur < 0) { rt_crt_fail_host(errno); return -1; }
    struct stat st;
    if (fstat(fd, &st) != 0) { rt_crt_fail_host(errno); return -1; }
    return cur >= st.st_size ? 1 : 0;
}
static int rt_crt_setmode(int fd, int mode) {
    if (!rt_crt_fd_valid(fd) || fd >= RT_CRT_MAX_FD) { rt_crt_fail(RT_WEBADF); return -1; }
    if (mode != RT_O_TEXT && mode != RT_O_BINARY && mode != RT_O_WTEXT && mode != RT_O_U16TEXT && mode != RT_O_U8TEXT) {
        rt_crt_fail(RT_WEINVAL);
        return -1;
    }
    uint32_t old = g_crt_fd_mode[fd];
    g_crt_fd_mode[fd] = (uint32_t)mode;
    rt_crt_ioinfo_set_text(fd, mode != RT_O_BINARY);
    return old ? (int)old : RT_O_TEXT;
}
/* _locking(fd, mode, nbytes) from the current position: _LK_UNLCK 0, _LK_LOCK 1, _LK_NBLCK 2,
   _LK_RLCK 3, _LK_NBRLCK 4. It goes through LockFileEx's bookkeeping, which keeps descriptors of
   the same process from sharing a range (POSIX record locks belong to the whole process). Every
   mode locks exclusively, as on Windows; the blocking forms retry once a second for 10 seconds. */
static int rt_crt_locking(int fd, int mode, long nbytes) {
    if (mode < 0 || mode > 4 || nbytes < 0) { rt_crt_fail(RT_WEINVAL); return -1; }
    off_t cur = lseek(fd, 0, SEEK_CUR);
    if (cur < 0) { rt_crt_fail_host(errno); return -1; }
    if (nbytes == 0) return 0;
    uint8_t ov[32];
    memset(ov, 0, sizeof(ov));
    uint64_t off = (uint64_t)cur;
    uint32_t lo = (uint32_t)off, hi = (uint32_t)(off >> 32);
    memcpy(ov + 16, &lo, 4); /* OVERLAPPED.Offset */
    memcpy(ov + 20, &hi, 4); /* OVERLAPPED.OffsetHigh */
    uint64_t h = RT_HANDLE_FD_OFFSET + (uint64_t)fd;
    if (mode == 0) {
        if (!rt_win_unlock_file_ex(h, (uint32_t)nbytes, 0, ov)) { rt_crt_fail(RT_WEACCES); return -1; }
        return 0;
    }
    int tries = (mode == 1 || mode == 3) ? 10 : 1;
    for (int i = 0; i < tries; i++) {
        if (rt_win_lock_file_ex(h, 3u /* exclusive, fail immediately */, (uint32_t)nbytes, 0, ov)) return 0;
        if (g_last_error != 33) { rt_crt_fail(rt_crt_errno_from_win32(g_last_error)); return -1; }
        if (i + 1 < tries) sleep(1);
    }
    rt_crt_fail((mode == 1 || mode == 3) ? RT_WEDEADLOCK : RT_WEACCES);
    return -1;
}

/* _read/_write honour the descriptor's Unicode mode: in _O_U8TEXT (and _O_U16TEXT or _O_WTEXT on
   a terminal) the guest buffer is UTF-16 and the descriptor carries UTF-8. Counts are guest bytes
   and must be even in those modes. */
static bool rt_crt_fd_converts(int fd) {
    int enc = rt_crt_fd_enc(fd);
    return enc == RT_ENC_UTF8 || (enc == RT_ENC_UTF16 && isatty(fd));
}
static int rt_crt_fd_write(int fd, const void *buf, uint32_t n) {
    if (n > INT32_MAX) { rt_crt_fail(RT_WEINVAL); return -1; }
    if (fd == 1 || fd == 2) fflush(stdout);
    if (!rt_crt_fd_converts(fd)) {
        ssize_t r;
        do r = write(fd, buf, n); while (r < 0 && errno == EINTR);
        if (r < 0) { rt_crt_fail_host(errno); return -1; }
        return (int)r;
    }
    if (n & 1u) { rt_crt_fail(RT_WEINVAL); return -1; }
    size_t units = n / 2, cap = units * 3 + 4, len = 0;
    char *tmp = (char *)malloc(cap);
    if (!tmp) { rt_crt_fail(RT_WENOMEM); return -1; }
    bool ok = rt_utf16_to_utf8_n((const uint16_t *)buf, (int)units, tmp, cap, &len) && rt_write_all(fd, tmp, len);
    int e = errno;
    free(tmp);
    if (!ok) { rt_crt_fail_host(e ? e : EIO); return -1; }
    return (int)n;
}
static int rt_crt_fd_read(int fd, void *buf, uint32_t n) {
    if (n > INT32_MAX) { rt_crt_fail(RT_WEINVAL); return -1; }
    if (!rt_crt_fd_converts(fd)) {
        ssize_t r;
        do r = read(fd, buf, n); while (r < 0 && errno == EINTR);
        if (r < 0) { rt_crt_fail_host(errno); return -1; }
        return (int)r;
    }
    if (n & 1u) { rt_crt_fail(RT_WEINVAL); return -1; }
    size_t units = n / 2;
    if (units == 0) return 0;
    /* Each byte gives at most one unit, except a 4-byte sequence (two units), so one unit is
       kept free for that case. */
    size_t want = units > 1 ? units - 1 : 1;
    unsigned char *raw = (unsigned char *)malloc(want + 4);
    if (!raw) { rt_crt_fail(RT_WENOMEM); return -1; }
    ssize_t r;
    do r = read(fd, raw, want); while (r < 0 && errno == EINTR);
    if (r < 0) { int e = errno; free(raw); rt_crt_fail_host(e); return -1; }
    size_t len = (size_t)r;
    /* Complete a character split by the read. */
    if (len > 0) {
        size_t start = len;
        while (start > 0 && (raw[start - 1] & 0xC0) == 0x80 && len - start < 3) start--;
        if (start > 0) {
            unsigned char lead = raw[start - 1];
            size_t need = (lead & 0xE0) == 0xC0 ? 2 : (lead & 0xF0) == 0xE0 ? 3 : (lead & 0xF8) == 0xF0 ? 4 : 1;
            while (len - (start - 1) < need) {
                ssize_t k = read(fd, raw + len, 1);
                if (k <= 0) break;
                len++;
            }
        }
    }
    size_t got = rt_utf8_to_utf16_n((const char *)raw, (int)len, (uint16_t *)buf, units);
    free(raw);
    if (got > units) got = units;
    return (int)(got * 2);
}

/* ---- console I/O (_getch, _kbhit): the terminal in non-canonical mode for one read ---- */
static int g_crt_conio_unget = -1;
static int g_crt_conio_pending[4];
static int g_crt_conio_pending_n = 0;
static int rt_crt_tty_fd(void) { return isatty(0) ? 0 : -1; }
static int rt_crt_raw_read(int echo) {
    int fd = rt_crt_tty_fd();
    unsigned char ch;
    if (fd < 0) {
        ssize_t n = read(0, &ch, 1);
        return n == 1 ? ch : -1;
    }
    struct termios old, raw;
    tcgetattr(fd, &old);
    raw = old;
    raw.c_lflag &= (tcflag_t)~(ICANON | ECHO);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    tcsetattr(fd, TCSANOW, &raw);
    ssize_t n;
    do n = read(fd, &ch, 1); while (n < 0 && errno == EINTR);
    int result = n == 1 ? ch : -1;
    /* Escape sequences for the cursor keys become Windows' 0xE0 prefix and scan code. */
    if (result == 0x1B) {
        struct pollfd p = { fd, POLLIN, 0 };
        unsigned char seq[4];
        int got = 0;
        while (got < 3 && poll(&p, 1, 30) > 0 && read(fd, &seq[got], 1) == 1) {
            got++;
            if (got >= 2 && seq[0] == '[' && ((seq[got - 1] >= 'A' && seq[got - 1] <= 'Z') || seq[got - 1] == '~')) break;
            if (got >= 2 && seq[0] == 'O') break;
        }
        int scan = 0;
        if (got >= 2 && (seq[0] == '[' || seq[0] == 'O')) {
            switch (seq[1]) {
            case 'A': scan = 0x48; break; case 'B': scan = 0x50; break;
            case 'C': scan = 0x4D; break; case 'D': scan = 0x4B; break;
            case 'H': scan = 0x47; break; case 'F': scan = 0x4F; break;
            case '1': scan = 0x47; break; case '4': scan = 0x4F; break;
            case '2': scan = 0x52; break; case '3': scan = 0x53; break;
            case '5': scan = 0x49; break; case '6': scan = 0x51; break;
            default: break;
            }
        }
        if (scan) { g_crt_conio_pending[0] = scan; g_crt_conio_pending_n = 1; result = 0xE0; }
    } else if (result == 0x7F) {
        result = 8;     /* Backspace */
    } else if (result == '\n') {
        result = '\r';  /* Enter */
    }
    tcsetattr(fd, TCSANOW, &old);
    if (echo && result >= 0 && result != 0xE0) {
        char e = (char)result;
        if (write(1, &e, 1) < 0) { /* echo is best effort */ }
    }
    return result;
}
static int rt_crt_getch(int echo) {
    fflush(stdout);
    if (g_crt_conio_unget >= 0) { int c2 = g_crt_conio_unget; g_crt_conio_unget = -1; return c2; }
    if (g_crt_conio_pending_n > 0) { g_crt_conio_pending_n--; return g_crt_conio_pending[0]; }
    return rt_crt_raw_read(echo);
}
static int rt_crt_kbhit(void) {
    fflush(stdout);
    if (g_crt_conio_unget >= 0 || g_crt_conio_pending_n > 0) return 1;
    int fd = rt_crt_tty_fd();
    if (fd < 0) {
        struct pollfd p = { 0, POLLIN, 0 };
        return poll(&p, 1, 0) > 0 ? 1 : 0;
    }
    struct termios old, raw;
    tcgetattr(fd, &old);
    raw = old;
    raw.c_lflag &= (tcflag_t)~(ICANON | ECHO);
    tcsetattr(fd, TCSANOW, &raw);
    int avail = 0;
    ioctl(fd, FIONREAD, &avail);
    tcsetattr(fd, TCSANOW, &old);
    return avail > 0 ? 1 : 0;
}

/* ---- processes: system, _spawn*, _exec* on the host ---- */
static int rt_crt_system(const char *cmd) {
    if (!cmd) return 1; /* a command interpreter is available */
    fflush(NULL);
    int st = system(cmd);
    if (st == -1) { rt_crt_fail_host(errno); return -1; }
    if (WIFEXITED(st)) return WEXITSTATUS(st);
    return -1;
}
/* _spawnv(mode, path, argv[, envp]): _P_WAIT 0 returns the exit code, _P_NOWAIT 1 and
   _P_NOWAITO 3 return a process handle for _cwait, _P_OVERLAY 2 replaces this process. The
   program runs on the host, so a Windows .exe fails with ENOEXEC, except this program itself,
   which starts its native executable. With the process glue the handle is a kernel32 process
   handle, as msvcrt's is, so WaitForSingleObject and GetExitCodeProcess work on it, and the
   arguments travel as one command line (see rt_proc_spawn_crt). */
static char **rt_crt_copy_argv(uint64_t v) {
    size_t n = 0;
    if (v) while (rd64(v + 8u * n)) n++;
    char **out = (char **)calloc(n + 1, sizeof(char *));
    if (!out) return NULL;
    for (size_t i = 0; i < n; i++) out[i] = (char *)(uintptr_t)rd64(v + 8u * i);
    return out;
}
static char **rt_crt_copy_wargv(uint64_t v) {
    size_t n = 0;
    if (v) while (rd64(v + 8u * n)) n++;
    char **out = (char **)calloc(n + 1, sizeof(char *));
    if (!out) return NULL;
    for (size_t i = 0; i < n; i++) out[i] = rt_crt_w2u((const uint16_t *)(uintptr_t)rd64(v + 8u * i));
    return out;
}
static int64_t rt_crt_spawn(int mode, const char *path, char **argv, char **envp, bool search) {
    if (!path || !argv) { rt_crt_fail(RT_WEINVAL); return -1; }
#ifdef RT_HAVE_PROC_SPAWN
    if (mode == 2) {
        rt_crt_fail_host(rt_proc_exec_crt(path, argv, envp ? envp : g_crt_environ, search));
        return -1;
    }
    {
        fflush(NULL);
        int err = 0;
        uint64_t h = rt_proc_spawn_crt(path, argv, envp ? envp : g_crt_environ, search, &err);
        if (!h) { rt_crt_fail_host(err); return -1; }
        if (mode != 0) return (int64_t)h;
        rt_ko_wait(NULL, 1, &h, false, 0xFFFFFFFFu, false);
        uint32_t code = 0;
        rt_win_get_exit_code_process(h, &code);
        rt_win_close_handle(h);
        return (int64_t)code;
    }
#endif
    char host[2048];
    bool has_sep = strchr(path, '/') || strchr(path, '\\') || strchr(path, ':');
    if (search && !has_sep) snprintf(host, sizeof(host), "%s", path);
    else if (!rt_crt_map_path(path, host, sizeof(host))) return -1;
    /* The child gets the guest's environment with PATH back in host form. */
    char **env = rt_env_host_vector(envp ? envp : g_crt_environ);
    if (!env) { rt_crt_fail(RT_WENOMEM); return -1; }
    fflush(NULL);
    if (mode == 2) {
        if (search && !has_sep) {
            /* Search PATH ourselves, because execvp would drop `env`. */
            const char *pv = rt_crt_getenv("PATH");
            if (!pv || !*pv) pv = "/usr/bin:/bin";
            int last = ENOENT;
            char sep = strchr(pv, ';') ? ';' : ':';
            for (const char *q = pv; *q;) {
                const char *e = strchr(q, sep);
                size_t n = e ? (size_t)(e - q) : strlen(q);
                char dir[2048], full[4096];
                if (n > 0 && n < sizeof(dir)) {
                    memcpy(dir, q, n);
                    dir[n] = 0;
                    char hdir[2048];
                    const char *d = dir;
                    if (sep == ';' && rt_crt_map_path(dir, hdir, sizeof(hdir))) d = hdir;
                    snprintf(full, sizeof(full), "%s/%s", d, host);
                    if (access(full, X_OK) == 0) { execve(full, argv, env); last = errno; }
                }
                if (!e) break;
                q = e + 1;
            }
            rt_free_env_vector(env);
            rt_crt_fail_host(last);
            return -1;
        }
        execve(host, argv, env);
        int e = errno;
        rt_free_env_vector(env);
        rt_crt_fail_host(e);
        return -1;
    }
    pid_t pid;
    int rc = (search && !has_sep) ? posix_spawnp(&pid, host, NULL, NULL, argv, env)
                                  : posix_spawn(&pid, host, NULL, NULL, argv, env);
    rt_free_env_vector(env);
    if (rc != 0) { rt_crt_fail_host(rc); return -1; }
    if (mode == 0) {
        int st;
        while (waitpid(pid, &st, 0) < 0) { if (errno != EINTR) { rt_crt_fail_host(errno); return -1; } }
        return WIFEXITED(st) ? WEXITSTATUS(st) : 3;
    }
    return (int64_t)pid;
}
static int64_t rt_crt_cwait(int *status, int64_t pid) {
#ifdef RT_HAVE_PROC_SPAWN
    /* msvcrt waits on the process handle, stores the exit code and closes the handle. */
    uint64_t h = (uint64_t)pid;
    if (rt_ko_wait(NULL, 1, &h, false, 0xFFFFFFFFu, false) == RT_WAIT_FAILED) { rt_crt_fail(10); return -1; } /* ECHILD */
    uint32_t code = 0;
    rt_win_get_exit_code_process(h, &code);
    if (status) *status = (int)code;
    rt_win_close_handle(h);
    return pid;
#endif
    int st;
    while (waitpid((pid_t)pid, &st, 0) < 0) {
        if (errno != EINTR) { rt_crt_fail(errno == ECHILD ? 10 : rt_crt_win_errno(errno)); return -1; }
    }
    if (status) *status = WIFEXITED(st) ? WEXITSTATUS(st) : 3;
    return pid;
}
