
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

typedef struct {
    uint64_t ptr; int32_t cnt; int32_t pad0;
    uint64_t base; int32_t flag; int32_t file; int32_t charbuf; int32_t bufsiz;
    uint64_t tmpfname;
} RtWinFile;
_Static_assert(sizeof(RtWinFile) == 48, "msvcrt FILE is 48 bytes");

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

static RtWinFile g_crt_iob[RT_CRT_MAX_FILES];
static RtCrtStream g_crt_streams[RT_CRT_MAX_FILES];
static pthread_mutex_t g_crt_streams_mu = PTHREAD_MUTEX_INITIALIZER;
static char g_crt_dummy_buf[8];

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
    f->ptr = (uint64_t)(uintptr_t)g_crt_dummy_buf;
    f->base = (uint64_t)(uintptr_t)g_crt_dummy_buf;
    f->flag = flag;
    f->file = fp ? fileno(fp) : -1;
    RtCrtStream *s = &g_crt_streams[idx];
    memset(s, 0, sizeof(*s));
    s->in_use = true;
    s->fp = fp;
}

static void rt_crt_init_stdio(void) {
    rt_crt_file_setup(0, stdin, RT_IOREAD);
    rt_crt_file_setup(1, stdout, RT_IOWRT);
    rt_crt_file_setup(2, stderr, RT_IOWRT);
}

/* Guest FILE pointer -> slot index, or -1 for anything that is not an open stream. */
static int rt_crt_stream_index(uint64_t g) {
    uint64_t base = (uint64_t)(uintptr_t)g_crt_iob;
    if (g < base || g >= base + sizeof(g_crt_iob)) return -1;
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

static int rt_crt_alloc_stream(FILE *fp, int flag) {
    pthread_mutex_lock(&g_crt_streams_mu);
    for (int i = 3; i < RT_CRT_MAX_FILES; i++) {
        if (!g_crt_streams[i].in_use) {
            rt_crt_file_setup(i, fp, flag);
            pthread_mutex_unlock(&g_crt_streams_mu);
            return i;
        }
    }
    pthread_mutex_unlock(&g_crt_streams_mu);
    return -1;
}

static void rt_crt_flush_all(void) {
    for (int i = 0; i < RT_CRT_MAX_FILES; i++) {
        if (g_crt_streams[i].in_use && g_crt_streams[i].fp) fflush(g_crt_streams[i].fp);
    }
    fflush(NULL);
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

static int rt_crt_open_host(const char *host, int wflags, int pmode) {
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
    if (fd < RT_CRT_MAX_FD) {
        uint32_t m = 0;
        if (wflags & RT_O_BINARY) m = RT_O_BINARY;
        else if (wflags & RT_O_U16TEXT) m = RT_O_U16TEXT;
        else if (wflags & RT_O_U8TEXT) m = RT_O_U8TEXT;
        else if (wflags & RT_O_WTEXT) m = RT_O_WTEXT;
        g_crt_fd_mode[fd] = m;
    }
    return fd;
}
static int rt_crt_open(const char *path, int wflags, int pmode) {
    char host[2048];
    if (!rt_crt_map_path(path, host, sizeof(host))) return -1;
    return rt_crt_open_host(host, wflags, pmode);
}
static int rt_crt_wopen(const uint16_t *wpath, int wflags, int pmode) {
    char host[2048];
    if (!rt_crt_map_wpath(wpath, host, sizeof(host))) return -1;
    return rt_crt_open_host(host, wflags, pmode);
}

static bool rt_crt_fd_valid(int fd) { return fd >= 0 && fcntl(fd, F_GETFD) != -1; }

static int rt_crt_close(int fd) {
    if (!rt_crt_fd_valid(fd)) { rt_crt_fail(RT_WEBADF); return -1; }
    if (fd < RT_CRT_MAX_FD) g_crt_fd_mode[fd] = 0;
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

static uint64_t rt_crt_fdopen_mode(int fd, RtCrtMode md, const char *host_path) {
    const char *hm = md.read && md.write ? ((md.wflags & RT_O_APPEND) ? "a+" : "r+")
                   : md.write ? ((md.wflags & RT_O_APPEND) ? "a" : "w") : "r";
    FILE *fp = fdopen(fd, hm);
    if (!fp) { rt_crt_fail_host(errno); return 0; }
    int flag = (md.read && md.write) ? RT_IORW : md.write ? RT_IOWRT : RT_IOREAD;
    int idx = rt_crt_alloc_stream(fp, flag);
    if (idx < 0) { fclose(fp); rt_crt_fail(RT_WEMFILE); return 0; }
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

static uint64_t rt_crt_fopen_host(const char *host, const char *mode) {
    RtCrtMode md = rt_crt_parse_mode(mode);
    if (!md.ok) { rt_crt_fail(RT_WEINVAL); return 0; }
    int fd = rt_crt_open_host(host, md.wflags, 0x0180 /* _S_IREAD | _S_IWRITE */);
    if (fd < 0) return 0;
    uint64_t f = rt_crt_fdopen_mode(fd, md, host);
    if (!f) close(fd);
    return f;
}
static uint64_t rt_crt_fopen(const char *path, const char *mode) {
    char host[2048];
    if (!mode) { rt_crt_fail(RT_WEINVAL); return 0; }
    if (!rt_crt_map_path(path, host, sizeof(host))) return 0;
    return rt_crt_fopen_host(host, mode);
}
static uint64_t rt_crt_wfopen(const uint16_t *wpath, const uint16_t *wmode) {
    char host[2048];
    char *mode = rt_crt_w2u(wmode);
    if (!mode) { rt_crt_fail(RT_WEINVAL); return 0; }
    uint64_t f = 0;
    if (rt_crt_map_wpath(wpath, host, sizeof(host))) f = rt_crt_fopen_host(host, mode);
    free(mode);
    return f;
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
    int rc = fclose(fp);
    if (tmp) { unlink(tmp); free(tmp); }
    if (rc != 0) { rt_crt_fail_host(errno); return -1; }
    return 0;
}
/* freopen(path, mode, stream): reopen into the same guest FILE slot (so stdout stays &_iob[1]). */
static uint64_t rt_crt_freopen(const char *path, const char *mode, uint64_t g) {
    int i = rt_crt_stream_index(g);
    if (i < 0 || !mode) { rt_crt_fail(RT_WEINVAL); return 0; }
    RtCrtMode md = rt_crt_parse_mode(mode);
    if (!md.ok) { rt_crt_fail(RT_WEINVAL); return 0; }
    FILE *fp = g_crt_streams[i].fp;
    fflush(fp);
    int target = fileno(fp);
    if (!path) {
        /* Only the mode changes: text/binary is not translated here, so nothing to do. */
        return g;
    }
    char host[2048];
    if (!rt_crt_map_path(path, host, sizeof(host))) return 0;
    int fd = rt_crt_open_host(host, md.wflags, 0x0180);
    if (fd < 0) return 0;
    /* Keep the host descriptor number, so stdin/stdout/stderr redirect at the fd level too. */
    if (target >= 0 && dup2(fd, target) >= 0) {
        close(fd);
        clearerr(fp);
        if (target < RT_CRT_MAX_FD) g_crt_fd_mode[target] = 0;
        rewind(fp);
        if (md.wflags & RT_O_APPEND) fseek(fp, 0, SEEK_END);
        g_crt_iob[i].flag = (md.read && md.write) ? RT_IORW : md.write ? RT_IOWRT : RT_IOREAD;
        g_crt_streams[i].enc = md.enc;
        return g;
    }
    rt_crt_fail_host(errno);
    close(fd);
    return 0;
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
    FILE *fp = tmpfile();
    if (!fp) { rt_crt_fail_host(errno); return 0; }
    int idx = rt_crt_alloc_stream(fp, RT_IORW);
    if (idx < 0) { fclose(fp); rt_crt_fail(RT_WEMFILE); return 0; }
    return rt_crt_stream_ptr(idx);
}

/* Unique Windows-form names in the temp folder (tmpnam, _tempnam). */
static _Thread_local char g_crt_tmpnam_buf[260];
static unsigned g_crt_tmp_counter = 0;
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
        if (rt_glob_match(f->pattern, de->d_name)) {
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
        snprintf(f->pattern, sizeof(f->pattern), "%s", slash + 1);
    } else {
        snprintf(f->dir_path, sizeof(f->dir_path), ".");
        snprintf(f->pattern, sizeof(f->pattern), "%s", host);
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
    return old ? (int)old : RT_O_TEXT;
}
/* _locking(fd, mode, nbytes) from the current position: _LK_UNLCK 0, _LK_LOCK 1, _LK_NBLCK 2,
   _LK_RLCK 3, _LK_NBRLCK 4. The blocking forms retry once a second for 10 seconds. */
static int rt_crt_locking(int fd, int mode, long nbytes) {
    if (mode < 0 || mode > 4 || nbytes < 0) { rt_crt_fail(RT_WEINVAL); return -1; }
    off_t cur = lseek(fd, 0, SEEK_CUR);
    if (cur < 0) { rt_crt_fail_host(errno); return -1; }
    struct flock fl;
    memset(&fl, 0, sizeof(fl));
    fl.l_whence = SEEK_SET;
    fl.l_start = cur;
    fl.l_len = nbytes;
    fl.l_type = (mode == 0) ? F_UNLCK : F_WRLCK;
    int tries = (mode == 1 || mode == 3) ? 10 : 1;
    for (int i = 0; i < tries; i++) {
        if (fcntl(fd, F_SETLK, &fl) == 0) return 0;
        if (errno != EACCES && errno != EAGAIN) break;
        if (i + 1 < tries) sleep(1);
    }
    rt_crt_fail((mode == 1 || mode == 3) ? RT_WEDEADLOCK : RT_WEACCES);
    return -1;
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
   program runs on the host, so a Windows .exe fails with ENOEXEC. */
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
    char host[2048];
    bool has_sep = strchr(path, '/') || strchr(path, '\\') || strchr(path, ':');
    if (search && !has_sep) snprintf(host, sizeof(host), "%s", path);
    else if (!rt_crt_map_path(path, host, sizeof(host))) return -1;
    char **env = envp ? envp : g_crt_environ;
    fflush(NULL);
    if (mode == 2) {
        if (search && !has_sep) execvp(host, argv); else execve(host, argv, env);
        rt_crt_fail_host(errno);
        return -1;
    }
    pid_t pid;
    int rc = (search && !has_sep) ? posix_spawnp(&pid, host, NULL, NULL, argv, env)
                                  : posix_spawn(&pid, host, NULL, NULL, argv, env);
    if (rc != 0) { rt_crt_fail_host(rc); return -1; }
    if (mode == 0) {
        int st;
        while (waitpid(pid, &st, 0) < 0) { if (errno != EINTR) { rt_crt_fail_host(errno); return -1; } }
        return WIFEXITED(st) ? WEXITSTATUS(st) : 3;
    }
    return (int64_t)pid;
}
static int64_t rt_crt_cwait(int *status, int64_t pid) {
    int st;
    while (waitpid((pid_t)pid, &st, 0) < 0) {
        if (errno != EINTR) { rt_crt_fail(errno == ECHILD ? 10 : rt_crt_win_errno(errno)); return -1; }
    }
    if (status) *status = WIFEXITED(st) ? WEXITSTATUS(st) : 3;
    return pid;
}
