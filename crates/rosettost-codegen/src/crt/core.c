
/* ===================== Windows C runtime (msvcrt / UCRT / vcruntime) =====================
   The guest's CRT imports are lowered onto the host libc. Guest-visible data keeps Windows
   layouts and values: wchar_t is UTF-16, long is 32 bits, errno uses Windows numbers, FILE
   objects are msvcrt's 48-byte struct, time_t is 64 bits. Multibyte text is UTF-8 in every
   locale, the code page GetACP reports. */
#define RT_CRT_GLUE 1
#include <math.h>
#include <float.h>
#include <wchar.h>
#include <wctype.h>
#include <locale.h>
#include <termios.h>
#include <poll.h>
#include <sys/wait.h>
#include <sys/file.h>
#include <spawn.h>
#include <sys/random.h> /* getentropy (macOS declares it only here) */
#ifdef __APPLE__
#include <malloc/malloc.h>
#include <xlocale.h> /* the *_l ctype and wctype functions (glibc declares them in <wctype.h>) */
#else
#include <malloc.h>
#endif

static void rt_detach_dlls(void);

/* ---- Win64 arguments as seen from a lowering ----
   Lowerings run without a pushed return address: c->rsp points at the caller's 32-byte home
   area and argument i (i >= 4) sits at c->rsp + 8*i. ARM64 guests reach the same layout through
   rt_arm64_call_api. */
static inline uint64_t rt_crt_arg(CpuState *c, int i) {
    switch (i) {
    case 0: return c->rcx;
    case 1: return c->rdx;
    case 2: return c->r8;
    case 3: return c->r9;
    default:
#ifdef RT_ARCH_ARM64
        /* x4-x7 sit in the bridge frame; later arguments are read from the guest stack. */
        if (i >= 8) return rd64(c->sp + 8u * (uint64_t)(i - 8));
#endif
        return rd64(c->rsp + 8u * (uint64_t)i);
    }
}
#define RT_A(i) rt_crt_arg(c, (i))
#define RT_P(i) ((void *)(uintptr_t)rt_crt_arg(c, (i)))
#define RT_S(i) ((const char *)(uintptr_t)rt_crt_arg(c, (i)))
#define RT_W(i) ((const uint16_t *)(uintptr_t)rt_crt_arg(c, (i)))
#define RT_I(i) ((int32_t)(uint32_t)rt_crt_arg(c, (i)))
#define RT_U(i) ((uint32_t)rt_crt_arg(c, (i)))
#define RT_RET(v) (c->rax = (uint64_t)(v))
#define RT_RETI(v) (c->rax = (uint64_t)(int64_t)(int32_t)(v))
#define RT_RETP(p) (c->rax = (uint64_t)(uintptr_t)(p))

/* Variadic arguments as 8-byte slots (floats included, as the Win64 and Windows ARM64 variadic
   conventions pass them in integer slots). Slot k is at a + 8k for k < na and at b + 8(k - na)
   after that. On x64 the four register arguments are spilled into their home slots, after which
   every argument is contiguous from c->rsp. On ARM64, x0-x7 are contiguous in the bridge frame
   and the rest are read from the guest stack, however many there are. A va_list is the address
   of its next slot in guest memory. */
#ifdef RT_ARCH_X86
/* x86: arguments are 4-byte stack slots (8 for 64-bit integers and doubles) at a guest address,
   the first one at g_x86_va, which the adapter sets; a va_list is the guest address of the next
   argument. */
typedef struct { uint32_t a; } RtVaSrc;
static inline RtVaSrc rt_crt_va_list(uint64_t ap) { RtVaSrc v = { (uint32_t)ap }; return v; }
static inline RtVaSrc rt_crt_va_start(CpuState *c, int first) { (void)c; (void)first; RtVaSrc v = { g_x86_va }; return v; }
#else
typedef struct { uint64_t a, na, b; } RtVaSrc;
static inline RtVaSrc rt_crt_va_list(uint64_t ap) { RtVaSrc v = { ap, UINT64_MAX, 0 }; return v; }
static inline uint64_t rt_va_slot(const RtVaSrc *v, uint64_t k) {
    return k < v->na ? rd64(v->a + 8u * k) : rd64(v->b + 8u * (k - v->na));
}
static inline RtVaSrc rt_crt_va_start(CpuState *c, int first) {
    wr64(c->rsp + 0x00, c->rcx);
    wr64(c->rsp + 0x08, c->rdx);
    wr64(c->rsp + 0x10, c->r8);
    wr64(c->rsp + 0x18, c->r9);
#ifdef RT_ARCH_ARM64
    if (first >= 8) return rt_crt_va_list(c->sp + 8u * (uint64_t)(first - 8));
    RtVaSrc v = { c->rsp + 8u * (uint64_t)first, (uint64_t)(8 - first), c->sp };
    return v;
#else
    return rt_crt_va_list(c->rsp + 8u * (uint64_t)first);
#endif
}
#endif

/* Floating-point arguments and results. Win64 assigns argument registers by position (a double
   in position 1 is in xmm1); Windows ARM64 numbers FP arguments separately (the first double is
   in d0). `fi` is the FP index, `pos` the position. */
#ifdef RT_ARCH_ARM64
static inline double rt_crt_fd(CpuState *c, int fi, int pos) { (void)c; (void)pos; return rt_a64_v[fi].f64[0]; }
static inline float rt_crt_ff(CpuState *c, int fi, int pos) { (void)c; (void)pos; return rt_a64_v[fi].f32[0]; }
static inline void rt_crt_ret_d(CpuState *c, double v) { (void)c; rt_a64_set_f64(0, v); }
static inline void rt_crt_ret_f(CpuState *c, float v) { (void)c; rt_a64_set_f32(0, v); }
/* An integer argument at position `pos` that is integer argument number `ii`. */
#define RT_MIXED(pos, ii) rt_crt_arg(c, (ii))
#else
static inline double rt_crt_fd(CpuState *c, int fi, int pos) {
    (void)fi;
    return pos < 4 ? rt_xmm_f64(c->xmm[pos]) : rt_rd_f64(c->rsp + 8u * (uint64_t)pos);
}
static inline float rt_crt_ff(CpuState *c, int fi, int pos) {
    (void)fi;
    return pos < 4 ? rt_xmm_f32(c->xmm[pos]) : rt_rd_f32(c->rsp + 8u * (uint64_t)pos);
}
static inline void rt_crt_ret_d(CpuState *c, double v) { memset(c->xmm[0], 0, 16); memcpy(c->xmm[0], &v, 8); }
static inline void rt_crt_ret_f(CpuState *c, float v) { memset(c->xmm[0], 0, 16); memcpy(c->xmm[0], &v, 4); }
#define RT_MIXED(pos, ii) rt_crt_arg(c, (pos))
#endif

/* ---- errno with Windows numbers ---- */
#define RT_WEPERM 1
#define RT_WENOENT 2
#define RT_WEINTR 4
#define RT_WEIO 5
#define RT_WEBADF 9
#define RT_WEAGAIN 11
#define RT_WENOMEM 12
#define RT_WEACCES 13
#define RT_WEEXIST 17
#define RT_WENOTDIR 20
#define RT_WEISDIR 21
#define RT_WEINVAL 22
#define RT_WEMFILE 24
#define RT_WENOSPC 28
#define RT_WESPIPE 29
#define RT_WEDOM 33
#define RT_WERANGE 34
#define RT_WEDEADLOCK 36
#define RT_WENAMETOOLONG 38
#define RT_WENOSYS 40
#define RT_WENOTEMPTY 41
#define RT_WEILSEQ 42
#define RT_WSTRUNCATE 80
#define RT_WEOVERFLOW 132

#ifdef RT_ARCH_X86
/* x86 guests take the address of errno and _doserrno (_errno, __doserrno), so each thread keeps
   them in a small block in the arena. */
typedef struct { int32_t err; uint32_t doserr; } RtX86CrtThread;
static _Thread_local RtX86CrtThread *g_x86_crt_thread = NULL;
static RtX86CrtThread *rt_x86_crt_thread(void) {
    if (!g_x86_crt_thread) {
        uint32_t va = rt_x86_alloc(sizeof(RtX86CrtThread), true);
        if (!va) rt_trap("out of guest memory for the C runtime's thread data");
        g_x86_crt_thread = (RtX86CrtThread *)(void *)(g_x86_mem + va);
    }
    return g_x86_crt_thread;
}
#define g_crt_errno (rt_x86_crt_thread()->err)
#define g_crt_doserrno (rt_x86_crt_thread()->doserr)
#else
static _Thread_local int g_crt_errno = 0;
static _Thread_local uint32_t g_crt_doserrno = 0;
#endif

static int rt_crt_win_errno(int e) {
    switch (e) {
    case 0: return 0;
    case EPERM: return 1;
    case ENOENT: return 2;
    case ESRCH: return 3;
    case EINTR: return 4;
    case EIO: return 5;
    case ENXIO: return 6;
    case E2BIG: return 7;
    case ENOEXEC: return 8;
    case EBADF: return 9;
    case ECHILD: return 10;
    case EAGAIN: return 11;
    case ENOMEM: return 12;
    case EACCES: return 13;
    case EFAULT: return 14;
    case EBUSY: return 16;
    case EEXIST: return 17;
    case EXDEV: return 18;
    case ENODEV: return 19;
    case ENOTDIR: return 20;
    case EISDIR: return 21;
    case EINVAL: return 22;
    case ENFILE: return 23;
    case EMFILE: return 24;
    case ENOTTY: return 25;
    case EFBIG: return 27;
    case ENOSPC: return 28;
    case ESPIPE: return 29;
    case EROFS: return 30;
    case EMLINK: return 31;
    case EPIPE: return 32;
    case EDOM: return 33;
    case ERANGE: return 34;
    case EDEADLK: return 36;
    case ENAMETOOLONG: return 38;
    case ENOLCK: return 39;
    case ENOSYS: return 40;
    case ENOTEMPTY: return 41;
    case EILSEQ: return 42;
    case EADDRINUSE: return 100;
    case EADDRNOTAVAIL: return 101;
    case EAFNOSUPPORT: return 102;
    case EALREADY: return 103;
    case EBADMSG: return 104;
    case ECANCELED: return 105;
    case ECONNABORTED: return 106;
    case ECONNREFUSED: return 107;
    case ECONNRESET: return 108;
    case EDESTADDRREQ: return 109;
    case EHOSTUNREACH: return 110;
    case EIDRM: return 111;
    case EINPROGRESS: return 112;
    case EISCONN: return 113;
    case ELOOP: return 114;
    case EMSGSIZE: return 115;
    case ENETDOWN: return 116;
    case ENETRESET: return 117;
    case ENETUNREACH: return 118;
    case ENOBUFS: return 119;
    case ENOMSG: return 122;
    case ENOPROTOOPT: return 123;
    case ENOTCONN: return 126;
    case ENOTSOCK: return 128;
    case ENOTSUP: return 129;
#if defined(EOPNOTSUPP) && EOPNOTSUPP != ENOTSUP
    case EOPNOTSUPP: return 130;
#endif
    case EOVERFLOW: return 132;
    case EPROTO: return 134;
    case EPROTONOSUPPORT: return 135;
    case EPROTOTYPE: return 136;
    case ETIMEDOUT: return 138;
    case ETXTBSY: return 139;
    default: return 22;
    }
}

/* Record a failed host call: Windows errno plus the matching Win32 error for _doserrno. */
static void rt_crt_fail_host(int host_errno) {
    g_crt_errno = rt_crt_win_errno(host_errno);
    g_crt_doserrno = rt_errno_to_win32(host_errno);
}
static void rt_crt_fail(int win_errno) { g_crt_errno = win_errno; }

/* Map a Win32 error left by the path helpers (rt_map_win_path, rt_win_set_cwd_a) to errno. */
static int rt_crt_errno_from_win32(uint32_t err) {
    switch (err) {
    case 2: case 3: case 15: case 53: case 161: case 267: return RT_WENOENT;
    case 5: case 19: case 32: case 33: return RT_WEACCES;
    case 6: return RT_WEBADF;
    case 8: case 14: return RT_WENOMEM;
    case 80: case 183: return RT_WEEXIST;
    case 112: return RT_WENOSPC;
    case 145: return RT_WENOTEMPTY;
    case 206: return RT_WENAMETOOLONG;
    default: return RT_WEINVAL;
    }
}

/* Windows text for each errno value (strerror, perror, _sys_errlist). */
static const char *const g_crt_errlist[] = {
    "No error", "Operation not permitted", "No such file or directory", "No such process",
    "Interrupted function call", "Input/output error", "No such device or address",
    "Arg list too long", "Exec format error", "Bad file descriptor", "No child processes",
    "Resource temporarily unavailable", "Not enough space", "Permission denied", "Bad address",
    "Unknown error", "Resource device", "File exists", "Improper link", "No such device",
    "Not a directory", "Is a directory", "Invalid argument", "Too many open files in system",
    "Too many open files", "Inappropriate I/O control operation", "Unknown error",
    "File too large", "No space left on device", "Invalid seek", "Read-only file system",
    "Too many links", "Broken pipe", "Domain error", "Result too large", "Unknown error",
    "Resource deadlock avoided", "Unknown error", "Filename too long", "No locks available",
    "Function not implemented", "Directory not empty", "Illegal byte sequence", "Unknown error",
};
#define RT_CRT_NERR 43
static const char *const g_crt_errlist_posix[] = {
    "address in use", "address not available", "address family not supported",
    "connection already in progress", "bad message", "operation canceled", "connection aborted",
    "connection refused", "connection reset", "destination address required",
    "host unreachable", "identifier removed", "operation in progress", "already connected",
    "too many symbolic link levels", "message size", "network down", "network reset",
    "network unreachable", "no buffer space", "no message available", "no link", "no message",
    "no protocol option", "no stream resources", "not a stream", "state not recoverable",
    "not a socket", "not supported", "operation not supported", "unknown error",
    "value too large", "owner dead", "protocol error", "protocol not supported",
    "wrong protocol type", "stream timeout", "timed out", "text file busy",
    "operation would block",
};
static const char *rt_crt_strerror_text(int e) {
    if (e >= 0 && e < RT_CRT_NERR) return g_crt_errlist[e];
    if (e >= 100 && e < 100 + (int)(sizeof(g_crt_errlist_posix) / sizeof(g_crt_errlist_posix[0])))
        return g_crt_errlist_posix[e - 100];
    return "Unknown error";
}

/* ---- invalid parameters ---- */
static uint64_t g_crt_invalid_param_handler = 0;
static _Thread_local uint64_t g_crt_tl_invalid_param_handler = 0;
static uint64_t rt_crt_call_guest(CpuState *c, uint64_t fn, int nargs, const uint64_t *args);
/* A CRT function got an argument Windows rejects. With a handler installed Windows calls it and,
   when it returns, the function fails with `err`; that failure is what the caller sees here.
   shortcut: without a handler Windows ends the process (STATUS_INVALID_CRT_PARAMETER); here the
   call fails with the documented error instead. Terminate if an app depends on the crash. */
static void rt_crt_invalid_param(CpuState *c, int err) {
    g_crt_errno = err;
    uint64_t h = g_crt_tl_invalid_param_handler ? g_crt_tl_invalid_param_handler : g_crt_invalid_param_handler;
    if (h) {
        uint64_t args[5] = { 0, 0, 0, 0, 0 };
        rt_crt_call_guest(c, h, 5, args);
    }
}

/* ---- calling guest code from a lowering (callbacks: qsort, atexit, _initterm, signal) ----
   The callback runs on the caller's guest stack below its current stack pointer, so the guest
   sees one ordinary stack. With no guest context (a host signal or process teardown) it gets a
   private stack. */
static uint64_t rt_crt_call_guest(CpuState *c, uint64_t fn, int nargs, const uint64_t *args) {
    if (fn == 0) return 0;
#ifdef RT_ARCH_X86
    /* cdecl with 32-bit stack arguments; arena pointers (qsort's elements) become guest addresses. */
    (void)c;
    uint32_t a32[16];
    if (nargs > 16) nargs = 16;
    for (int i = 0; i < nargs; i++) a32[i] = rt_x86_to_guest(args[i]);
    return rt_x86_guest_call((uint32_t)fn, nargs, a32);
#endif
    CpuState cb;
    void *stk = NULL;
    const size_t stk_size = 512 * 1024;
    uint64_t top;
    if (c) {
        cb = *c;
#ifdef RT_ARCH_ARM64
        top = c->sp;
#else
        top = c->rsp;
#endif
    } else {
        memset(&cb, 0, sizeof(cb));
        stk = mmap(NULL, stk_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (stk == MAP_FAILED) rt_trap("no memory for a guest callback stack");
        top = (uint64_t)(uintptr_t)stk + stk_size - 0x100u;
    }
#ifdef RT_ARCH_ARM64
    cb.sp = (top - 0x100u) & ~0xFULL;
    if (!c) cb.x[18] = rt_teb_base();
    for (int i = 0; i < 8; i++) cb.x[i] = (i < nargs) ? args[i] : 0;
    for (int i = 8; i < nargs; i++) wr64(cb.sp + 8u * (uint64_t)(i - 8), args[i]);
    cb.x[30] = 0;
    rt_call_indirect(&cb, fn, 0ULL);
    uint64_t ret = cb.x[0];
#else
    int stack_args = nargs > 4 ? nargs - 4 : 0;
    cb.rsp = ((top - 0x100u - 8u * (uint64_t)stack_args) & ~0xFULL) - 0x20u;
    cb.rcx = nargs > 0 ? args[0] : 0;
    cb.rdx = nargs > 1 ? args[1] : 0;
    cb.r8 = nargs > 2 ? args[2] : 0;
    cb.r9 = nargs > 3 ? args[3] : 0;
    for (int i = 4; i < nargs; i++) wr64(cb.rsp + 8u * (uint64_t)i, args[i]);
    rt_call_indirect(&cb, fn, 0ULL);
    uint64_t ret = cb.rax;
#endif
    if (stk) munmap(stk, stk_size);
    return ret;
}
static uint64_t rt_crt_call0(CpuState *c, uint64_t fn) { return rt_crt_call_guest(c, fn, 0, NULL); }
static uint64_t rt_crt_call1(CpuState *c, uint64_t fn, uint64_t a) { return rt_crt_call_guest(c, fn, 1, &a); }
static uint64_t rt_crt_call2(CpuState *c, uint64_t fn, uint64_t a, uint64_t b) {
    uint64_t args[2] = { a, b };
    return rt_crt_call_guest(c, fn, 2, args);
}
static uint64_t rt_crt_call3(CpuState *c, uint64_t fn, uint64_t a, uint64_t b, uint64_t d) {
    uint64_t args[3] = { a, b, d };
    return rt_crt_call_guest(c, fn, 3, args);
}

/* ---- UTF-8 / UTF-16 conversions into fresh buffers ---- */
static size_t rt_crt_wcslen(const uint16_t *s) { size_t n = 0; if (s) while (s[n]) n++; return n; }
static char *rt_crt_w2u(const uint16_t *w) {
    if (!w) return NULL;
    size_t n = rt_crt_wcslen(w);
    size_t cap = n * 3 + 1;
    char *out = (char *)malloc(cap);
    if (!out) return NULL;
    if (!rt_utf16_to_utf8_n(w, (int)n, out, cap, NULL)) { free(out); return NULL; }
    return out;
}
static uint16_t *rt_crt_u2w(const char *s) {
    if (!s) return NULL;
    size_t n = rt_utf8_to_utf16_n(s, -1, NULL, 0); /* includes the terminator */
    uint16_t *out = (uint16_t *)calloc(n + 1, sizeof(uint16_t));
    if (!out) return NULL;
    rt_utf8_to_utf16_n(s, -1, out, n + 1);
    out[n] = 0;
    return out;
}
/* Decode one UTF-8 character; returns its length (0 for an invalid or truncated sequence). */
static size_t rt_crt_utf8_decode(const unsigned char *s, size_t n, uint32_t *cp) {
    if (n == 0) return 0;
    unsigned char b = s[0];
    if (b < 0x80) { *cp = b; return 1; }
    size_t len; uint32_t v;
    if ((b & 0xE0) == 0xC0) { len = 2; v = b & 0x1F; }
    else if ((b & 0xF0) == 0xE0) { len = 3; v = b & 0x0F; }
    else if ((b & 0xF8) == 0xF0) { len = 4; v = b & 0x07; }
    else return 0;
    if (n < len) return (size_t)-2; /* incomplete */
    for (size_t i = 1; i < len; i++) {
        if ((s[i] & 0xC0) != 0x80) return 0;
        v = (v << 6) | (s[i] & 0x3F);
    }
    if ((len == 2 && v < 0x80) || (len == 3 && v < 0x800) || (len == 4 && (v < 0x10000 || v > 0x10FFFF))) return 0;
    if (v >= 0xD800 && v <= 0xDFFF) return 0;
    *cp = v;
    return len;
}
static size_t rt_crt_utf8_encode(uint32_t cp, char *out) {
    if (cp < 0x80) { out[0] = (char)cp; return 1; }
    if (cp < 0x800) { out[0] = (char)(0xC0 | (cp >> 6)); out[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12)); out[1] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18)); out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

/* ---- process start: argv, environment, command line ---- */
#ifdef RT_ARCH_X86
/* x86 guests reach the CRT's variables through 32-bit pointers: every variable whose address
   the guest can take lives in this arena block, and each pointer vector (argv, the environment,
   _sys_errlist, _tzname) has an x86 copy with 4-byte guest addresses. */
typedef struct {
    int32_t argc, fmode, commode, mb_cur_max, timezone, daylight, dstbias, nerr, adjust_fdiv;
    uint32_t argv, wargv, environ_, wenviron, initenv, winitenv, acmdln, wcmdln, pgmptr, wpgmptr;
    uint32_t pctype, pwctype, errlist, tzname[2];
    double huge;
    uint16_t ctype[257];
    uint8_t mbctype[257];
    char tzname_std[64], tzname_dst[64];
    char dummy_buf[8];
} RtX86CrtData;
static RtX86CrtData *g_x86_crt = NULL;
#define g_crt_argc (g_x86_crt->argc)
#define g_crt_fmode (g_x86_crt->fmode)
#define g_crt_commode (g_x86_crt->commode)
static void rt_x86_crt_alloc(void) {
    uint32_t va = rt_x86_alloc(sizeof(RtX86CrtData), true);
    if (!va) rt_trap("out of guest memory for the C runtime's data");
    g_x86_crt = (RtX86CrtData *)(void *)(g_x86_mem + va);
    g_x86_crt->mb_cur_max = 1;
    g_x86_crt->dstbias = -3600;
    g_x86_crt->huge = HUGE_VAL;
}
/* An x86 copy of a NULL-terminated vector of arena strings; returns its guest address. */
static uint32_t rt_x86_crt_vec(void *const *v) {
    size_t n = 0;
    while (v && v[n]) n++;
    uint32_t va = rt_x86_alloc(4u * (n + 1), true);
    if (!va) return 0;
    for (size_t i = 0; i < n; i++) wr32_x86(va + 4u * (uint32_t)i, rt_x86_va_of(v[i]));
    return va;
}
static void rt_x86_crt_init_tables(void);
#else
static int g_crt_argc = 0;
#endif
static char **g_crt_argv = NULL;
static uint16_t **g_crt_wargv = NULL;
static char **g_crt_environ = NULL;    /* the CRT's own copy, which getenv and _putenv use */
static uint16_t **g_crt_wenviron = NULL;
static char **g_crt_initenv = NULL;
static uint16_t **g_crt_winitenv = NULL;
static char *g_crt_acmdln = NULL;
static uint16_t *g_crt_wcmdln = NULL;
static char *g_crt_pgmptr = NULL;
static uint16_t *g_crt_wpgmptr = NULL;
#ifndef RT_ARCH_X86
static int32_t g_crt_fmode = 0;
static int32_t g_crt_commode = 0;
#endif
static pthread_mutex_t g_crt_env_mu = PTHREAD_MUTEX_INITIALIZER;

static uint16_t **rt_crt_wide_vector(char **v) {
    size_t n = 0;
    while (v && v[n]) n++;
    uint16_t **out = (uint16_t **)calloc(n + 1, sizeof(uint16_t *));
    if (!out) return NULL;
    for (size_t i = 0; i < n; i++) out[i] = rt_crt_u2w(v[i]);
    return out;
}

/* Rebuild the wide environment after the narrow one changed. Old strings stay allocated because
   the guest may still hold pointers into them, as it may on Windows until the next change. */
static void rt_crt_env_changed_locked(void) {
    g_crt_wenviron = rt_crt_wide_vector(g_crt_environ);
#ifdef RT_ARCH_X86
    g_x86_crt->environ_ = rt_x86_crt_vec((void *const *)g_crt_environ);
    g_x86_crt->wenviron = rt_x86_crt_vec((void *const *)g_crt_wenviron);
#endif
}

/* The CRT's copy starts as the environment kernel32 shows the guest, PATH in Windows form. */
static void rt_crt_init_env(void) {
    char **env = rt_env_guest_vector();
    if (!env) return;
    g_crt_environ = env;
    g_crt_initenv = env;
    g_crt_wenviron = rt_crt_wide_vector(env);
    g_crt_winitenv = g_crt_wenviron;
}

static void rt_crt_init_ctype(void);
static void rt_crt_init_stdio(void);
static void rt_crt_init_time(void);

/* Called from main before any guest code runs. */
static void rt_crt_init(int argc, char **argv) {
#ifdef RT_ARCH_X86
    rt_x86_crt_alloc();
#endif
    if (argc < 1) argc = 1;
    g_crt_argc = argc;
    g_crt_argv = (char **)calloc((size_t)argc + 1, sizeof(char *));
    if (g_crt_argv) {
        /* argv[0] is the one GetCommandLine shows: the Windows path of the program, or what the
           parent passed when this program started itself. */
        g_crt_argv[0] = strdup(rt_guest_argv0(argc, argv));
#ifdef RT_ARCH_X86
        for (int i = 1; i < argc; i++) g_crt_argv[i] = strdup(argv[i]); /* in the arena */
#else
        for (int i = 1; i < argc; i++) g_crt_argv[i] = argv[i];
#endif
    }
    g_crt_wargv = rt_crt_wide_vector(g_crt_argv);
    g_crt_acmdln = g_cmdline_a;
    g_crt_wcmdln = g_cmdline_w;
    g_crt_pgmptr = strdup(g_exe_path);
    g_crt_wpgmptr = rt_crt_u2w(g_exe_path);
    rt_crt_init_env();
    rt_crt_init_ctype();
    rt_crt_init_stdio();
    rt_crt_init_time();
#ifdef RT_ARCH_X86
    g_x86_crt->argv = rt_x86_crt_vec((void *const *)g_crt_argv);
    g_x86_crt->wargv = rt_x86_crt_vec((void *const *)g_crt_wargv);
    g_x86_crt->environ_ = rt_x86_crt_vec((void *const *)g_crt_environ);
    g_x86_crt->wenviron = rt_x86_crt_vec((void *const *)g_crt_wenviron);
    g_x86_crt->initenv = g_x86_crt->environ_;
    g_x86_crt->winitenv = g_x86_crt->wenviron;
    g_x86_crt->pgmptr = rt_x86_va_of(g_crt_pgmptr);
    g_x86_crt->wpgmptr = rt_x86_va_of(g_crt_wpgmptr);
    rt_x86_crt_init_tables();
#endif
}

/* The command line after the program name, by the rules WinMain's lpCmdLine follows. */
static const char *rt_crt_skip_program_name(const char *p) {
    if (!p) return "";
    if (*p == '"') { p++; while (*p && *p != '"') p++; if (*p) p++; }
    else { while (*p && *p != ' ' && *p != '\t') p++; }
    while (*p == ' ' || *p == '\t') p++;
    return p;
}
static const uint16_t *rt_crt_skip_program_name_w(const uint16_t *p) {
    static const uint16_t empty[1] = { 0 };
    if (!p) return empty;
    if (*p == '"') { p++; while (*p && *p != '"') p++; if (*p) p++; }
    else { while (*p && *p != ' ' && *p != '\t') p++; }
    while (*p == ' ' || *p == '\t') p++;
    return p;
}

/* ---- environment (case-insensitive names, like Windows) ---- */
static size_t rt_crt_env_find_locked(const char *name, size_t name_len) {
    for (size_t i = 0; g_crt_environ && g_crt_environ[i]; i++) {
        const char *e = g_crt_environ[i];
        if (strncasecmp(e, name, name_len) == 0 && e[name_len] == '=') return i;
    }
    return (size_t)-1;
}
static const char *rt_crt_getenv(const char *name) {
    if (!name) return NULL;
    size_t n = strlen(name);
    if (n == 0 || strchr(name, '=')) return NULL;
    pthread_mutex_lock(&g_crt_env_mu);
    size_t i = rt_crt_env_find_locked(name, n);
    const char *v = (i == (size_t)-1) ? NULL : g_crt_environ[i] + n + 1;
    pthread_mutex_unlock(&g_crt_env_mu);
    return v;
}
static const uint16_t *rt_crt_wgetenv(const uint16_t *wname) {
    char *name = rt_crt_w2u(wname);
    if (!name) return NULL;
    size_t n = strlen(name);
    const uint16_t *res = NULL;
    pthread_mutex_lock(&g_crt_env_mu);
    size_t i = (n && !strchr(name, '=')) ? rt_crt_env_find_locked(name, n) : (size_t)-1;
    if (i != (size_t)-1 && g_crt_wenviron && g_crt_wenviron[i]) {
        const uint16_t *w = g_crt_wenviron[i];
        while (*w && *w != '=') w++;
        if (*w == '=') res = w + 1;
    }
    pthread_mutex_unlock(&g_crt_env_mu);
    free(name);
    return res;
}
/* _putenv("NAME=value") sets, "NAME=" removes. The host environment follows, as Windows'
   _putenv also updates the process environment. */
static int rt_crt_putenv(const char *assign) {
    if (!assign) { rt_crt_fail(RT_WEINVAL); return -1; }
    const char *eq = strchr(assign, '=');
    if (!eq || eq == assign) { rt_crt_fail(RT_WEINVAL); return -1; }
    size_t n = (size_t)(eq - assign);
    char *name = strndup(assign, n);
    if (!name) { rt_crt_fail(RT_WENOMEM); return -1; }
    bool remove = eq[1] == '\0';
    pthread_mutex_lock(&g_crt_env_mu);
    size_t i = rt_crt_env_find_locked(assign, n);
    size_t count = 0;
    while (g_crt_environ && g_crt_environ[count]) count++;
    if (remove) {
        if (i != (size_t)-1) {
            for (size_t k = i; k < count; k++) g_crt_environ[k] = g_crt_environ[k + 1];
        }
    } else {
        char *dup = strdup(assign);
        if (!dup) { pthread_mutex_unlock(&g_crt_env_mu); free(name); rt_crt_fail(RT_WENOMEM); return -1; }
        if (i != (size_t)-1) {
            g_crt_environ[i] = dup;
        } else {
            char **grown = (char **)calloc(count + 2, sizeof(char *));
            if (!grown) { pthread_mutex_unlock(&g_crt_env_mu); free(name); free(dup); rt_crt_fail(RT_WENOMEM); return -1; }
            if (count) memcpy(grown, g_crt_environ, count * sizeof(char *));
            grown[count] = dup;
            g_crt_environ = grown; /* the old vector stays valid for pointers the guest holds */
        }
    }
    rt_crt_env_changed_locked();
    pthread_mutex_unlock(&g_crt_env_mu);
    rt_env_guest_set(name, remove ? NULL : eq + 1); /* PATH reaches the host in host form */
    free(name);
    return 0;
}
static int rt_crt_putenv_pair(const char *name, const char *value) {
    if (!name || !value || !*name || strchr(name, '=')) { rt_crt_fail(RT_WEINVAL); return RT_WEINVAL; }
    size_t n = strlen(name) + strlen(value) + 2;
    char *buf = (char *)malloc(n);
    if (!buf) return RT_WENOMEM;
    snprintf(buf, n, "%s=%s", name, value);
    int rc = rt_crt_putenv(buf);
    free(buf);
    return rc == 0 ? 0 : g_crt_errno;
}
static int rt_crt_wputenv(const uint16_t *wassign) {
    char *a = rt_crt_w2u(wassign);
    if (!a) { rt_crt_fail(RT_WEINVAL); return -1; }
    int rc = rt_crt_putenv(a);
    free(a);
    return rc;
}
/* getenv_s / _dupenv_s style copy-out. */
static int rt_crt_getenv_s(size_t *req, char *buf, size_t cap, const char *name) {
    if (!req || (!buf && cap) || !name) { rt_crt_fail(RT_WEINVAL); return RT_WEINVAL; }
    const char *v = rt_crt_getenv(name);
    if (!v) { *req = 0; if (buf && cap) buf[0] = 0; return 0; }
    size_t need = strlen(v) + 1;
    *req = need;
    if (cap == 0 && !buf) return 0;
    if (cap < need) { if (buf && cap) buf[0] = 0; rt_crt_fail(RT_WERANGE); return RT_WERANGE; }
    memcpy(buf, v, need);
    return 0;
}

/* ---- exit-time function tables ---- */
typedef struct { uint64_t *fns; size_t n, cap; } RtCrtFnList;
static RtCrtFnList g_crt_atexit_list, g_crt_quick_list;
static uint64_t g_crt_tls_exe_atexit_cb = 0;
static pthread_mutex_t g_crt_atexit_mu = PTHREAD_MUTEX_INITIALIZER;

static bool rt_crt_fnlist_push(RtCrtFnList *l, uint64_t fn) {
    pthread_mutex_lock(&g_crt_atexit_mu);
    if (l->n == l->cap) {
        size_t cap = l->cap ? l->cap * 2 : 32;
        uint64_t *g = (uint64_t *)realloc(l->fns, cap * sizeof(uint64_t));
        if (!g) { pthread_mutex_unlock(&g_crt_atexit_mu); return false; }
        l->fns = g; l->cap = cap;
    }
    l->fns[l->n++] = fn;
    pthread_mutex_unlock(&g_crt_atexit_mu);
    return true;
}
/* Run in reverse order of registration; a handler may register more, which run next. */
static void rt_crt_fnlist_run(CpuState *c, RtCrtFnList *l) {
    for (;;) {
        pthread_mutex_lock(&g_crt_atexit_mu);
        if (l->n == 0) { pthread_mutex_unlock(&g_crt_atexit_mu); break; }
        uint64_t fn = l->fns[--l->n];
        pthread_mutex_unlock(&g_crt_atexit_mu);
        rt_crt_call0(c, fn);
    }
}

/* UCRT _onexit_table_t {first, last, end}: the table lives in guest memory and holds plain
   function pointers in a host-allocated array. */
static int rt_crt_onexit_table_init(uint64_t t) {
    if (!t) return -1;
    wr64(t, 0); wr64(t + 8, 0); wr64(t + 16, 0);
    return 0;
}
static int rt_crt_onexit_table_push(uint64_t t, uint64_t fn) {
    if (!t) return -1;
    pthread_mutex_lock(&g_crt_atexit_mu);
    uint64_t first = rd64(t), last = rd64(t + 8), end = rd64(t + 16);
    if (last == end) {
        size_t n = first ? (size_t)((last - first) / 8) : 0;
        size_t cap = n ? n * 2 : 32;
        uint64_t *g = (uint64_t *)realloc((void *)(uintptr_t)first, cap * 8);
        if (!g) { pthread_mutex_unlock(&g_crt_atexit_mu); return -1; }
        first = (uint64_t)(uintptr_t)g;
        last = first + n * 8;
        end = first + cap * 8;
    }
    wr64(last, fn);
    last += 8;
    wr64(t, first); wr64(t + 8, last); wr64(t + 16, end);
    pthread_mutex_unlock(&g_crt_atexit_mu);
    return 0;
}
static int rt_crt_onexit_table_run(CpuState *c, uint64_t t) {
    if (!t) return -1;
    for (;;) {
        pthread_mutex_lock(&g_crt_atexit_mu);
        uint64_t first = rd64(t), last = rd64(t + 8);
        if (!first || last <= first) { pthread_mutex_unlock(&g_crt_atexit_mu); break; }
        last -= 8;
        uint64_t fn = rd64(last);
        wr64(t + 8, last);
        pthread_mutex_unlock(&g_crt_atexit_mu);
        rt_crt_call0(c, fn);
    }
    pthread_mutex_lock(&g_crt_atexit_mu);
    free((void *)(uintptr_t)rd64(t));
    wr64(t, 0); wr64(t + 8, 0); wr64(t + 16, 0);
    pthread_mutex_unlock(&g_crt_atexit_mu);
    return 0;
}

/* msvcrt __dllonexit(fn, &begin, &end): a DLL's own table, which its CRT walks itself at detach. */
static uint64_t rt_crt_dllonexit(uint64_t fn, uint64_t pbegin, uint64_t pend) {
    if (!pbegin || !pend) return 0;
    pthread_mutex_lock(&g_crt_atexit_mu);
    uint64_t begin = rd64(pbegin), end = rd64(pend);
    size_t n = (begin && end >= begin) ? (size_t)((end - begin) / 8) : 0;
    uint64_t *g = (uint64_t *)realloc((void *)(uintptr_t)begin, (n + 1) * 8);
    if (!g) { pthread_mutex_unlock(&g_crt_atexit_mu); return 0; }
    g[n] = fn;
    wr64(pbegin, (uint64_t)(uintptr_t)g);
    wr64(pend, (uint64_t)(uintptr_t)(g + n + 1));
    pthread_mutex_unlock(&g_crt_atexit_mu);
    return fn;
}

static int rt_crt_flush_all(void);
static bool g_crt_exiting = false;
/* exit(): atexit/_onexit handlers (last registered first), the exe's thread_local destructor
   callback, stream flushes, DLL detach, then the host exit. */
static void rt_crt_cexit(CpuState *c) {
    if (!__atomic_exchange_n(&g_crt_exiting, true, __ATOMIC_SEQ_CST)) {
        rt_crt_fnlist_run(c, &g_crt_atexit_list);
        if (g_crt_tls_exe_atexit_cb) {
            uint64_t args[3] = { g_image_base, 0 /* DLL_PROCESS_DETACH */, 0 };
            rt_crt_call_guest(c, g_crt_tls_exe_atexit_cb, 3, args);
        }
    }
    rt_crt_flush_all();
}
static void rt_crt_exit(CpuState *c, int code) {
    rt_crt_cexit(c);
    rt_detach_dlls();
    exit(code);
}

/* _amsg_exit and friends report a CRT runtime error the way msvcrt does. */
static void rt_crt_runtime_error(const char *msg, int code) {
    fflush(stdout);
    fprintf(stderr, "\nruntime error %s\n", msg);
    rt_detach_dlls();
    _exit(code);
}

/* ---- C++ support that does not need exception dispatch ---- */
static _Thread_local uint64_t g_crt_cur_exception = 0;
static _Thread_local uint64_t g_crt_cur_exception_ctx = 0;
static uint64_t g_crt_purecall_handler = 0;

/* type_info::name(): turn the decorated name of a class, struct, union or enum (".?AVname@ns@@")
   into "class ns::name". Anything else is returned decorated. */
static char *rt_crt_undecorate_type(const char *d) {
    const char *kind = NULL;
    const char *p = d;
    if (p[0] == '.') p++;
    if (strncmp(p, "?AV", 3) == 0) kind = "class ";
    else if (strncmp(p, "?AU", 3) == 0) kind = "struct ";
    else if (strncmp(p, "?AT", 3) == 0) kind = "union ";
    else if (strncmp(p, "?AW4", 4) == 0) kind = "enum ";
    if (!kind) return strdup(d);
    p += (kind[0] == 'e') ? 4 : 3;
    const char *end = strstr(p, "@@");
    if (!end || memchr(p, '?', (size_t)(end - p)) || memchr(p, '$', (size_t)(end - p))) return strdup(d);
    /* Components are innermost first: "name@ns" -> "ns::name". */
    const char *parts[32]; size_t lens[32]; int np = 0;
    const char *q = p;
    while (q < end && np < 32) {
        const char *at = memchr(q, '@', (size_t)(end - q));
        if (!at) at = end;
        parts[np] = q; lens[np] = (size_t)(at - q); np++;
        q = at + 1;
    }
    size_t total = strlen(kind) + 1;
    for (int i = 0; i < np; i++) total += lens[i] + 2;
    char *out = (char *)malloc(total);
    if (!out) return NULL;
    strcpy(out, kind);
    for (int i = np - 1; i >= 0; i--) {
        strncat(out, parts[i], lens[i]);
        if (i) strcat(out, "::");
    }
    return out;
}
static pthread_mutex_t g_crt_typeinfo_mu = PTHREAD_MUTEX_INITIALIZER;
/* __std_type_info_data is { const char *undecorated; char decorated[]; }; the cached undecorated
   name lives in the guest's first field, like vcruntime keeps it. */
static uint64_t rt_crt_type_info_name(uint64_t data) {
    if (!data) return 0;
    pthread_mutex_lock(&g_crt_typeinfo_mu);
    uint64_t cached = rd64(data);
    if (!cached) {
        char *name = rt_crt_undecorate_type((const char *)(uintptr_t)(data + 8));
        cached = (uint64_t)(uintptr_t)name;
        wr64(data, cached);
    }
    pthread_mutex_unlock(&g_crt_typeinfo_mu);
    return cached;
}

/* ---- setjmp / longjmp ----
   Each setjmp records the guest's nonvolatile registers and stack pointer in an entry keyed by the
   guest jmp_buf address, next to a native jmp_buf whose setjmp ran in the lifted function's own
   body. longjmp finds the entry, restores the guest registers and longjmps natively. Entries hang
   off the frame of the lifted function that made them; frames form a per-thread stack. */
typedef struct RtSjEntry {
    uint64_t guest_buf;
    CpuState *cpu;
    uint64_t gpr[10]; /* x64: rbx rbp rsi rdi r12 r13 r14 r15 rsp; x86: also fs:[0] in [9]; ARM64 unused */
    uint8_t xmm[10][16];
    jmp_buf env;
    struct RtSjEntry *next;
} RtSjEntry;
static _Thread_local volatile RtSjFrame *g_sj_top = NULL;

static void rt_sj_drop_entries(volatile RtSjFrame *f) {
    RtSjEntry *e = f->entries;
    while (e) { RtSjEntry *n = e->next; free(e); e = n; }
    f->entries = NULL;
}
/* Remove an older registration of the same guest jmp_buf on this thread. */
static void rt_sj_forget_buf(uint64_t buf) {
    for (volatile RtSjFrame *f = g_sj_top; f; f = f->outer) {
        RtSjEntry *volatile *pp = &f->entries;
        while (*pp) {
            if ((*pp)->guest_buf == buf) { RtSjEntry *dead = *pp; *pp = dead->next; free(dead); return; }
            pp = &(*pp)->next;
        }
    }
}
jmp_buf *rt_sj_prepare(CpuState *c, volatile RtSjFrame *frame) {
#ifdef RT_ARCH_ARM64
    uint64_t buf = c->x[0];
#elif defined(RT_ARCH_X86)
    /* Keyed by host address, which is what longjmp's adapter passes. */
    uint64_t buf = (uint64_t)(uintptr_t)rt_x86_host(rd32_x86((uint32_t)c->rsp));
#else
    uint64_t buf = c->rcx;
#endif
    if (!frame->active) {
        frame->active = 1;
        frame->outer = g_sj_top;
        g_sj_top = frame;
    }
    rt_sj_forget_buf(buf);
    RtSjEntry *e = (RtSjEntry *)calloc(1, sizeof(RtSjEntry));
    if (!e) rt_trap("setjmp: out of memory");
    e->guest_buf = buf;
    e->cpu = c;
#ifndef RT_ARCH_ARM64
    e->gpr[0] = c->rbx; e->gpr[1] = c->rbp; e->gpr[2] = c->rsi; e->gpr[3] = c->rdi;
    e->gpr[4] = c->r12; e->gpr[5] = c->r13; e->gpr[6] = c->r14; e->gpr[7] = c->r15;
    e->gpr[8] = c->rsp;
    memcpy(e->xmm, c->xmm[6], sizeof(e->xmm));
#endif
#ifdef RT_ARCH_X86
    e->gpr[9] = rd32_x86(RT_X86_TEB_VA); /* the SEH registration a longjmp unwinds back to */
#endif
    e->next = frame->entries;
    frame->entries = e;
    c->rax = 0;
    return &e->env;
}
void rt_sj_frame_end(volatile RtSjFrame *frame) {
    if (!frame->active) return;
    /* Normally the top frame; after a longjmp skipped frames above it they were already popped. */
    volatile RtSjFrame *volatile *pp = &g_sj_top;
    while (*pp && *pp != frame) pp = &(*pp)->outer;
    if (*pp) *pp = frame->outer;
    rt_sj_drop_entries(frame);
    frame->active = 0;
}
/* Frames deeper on the native stack than `limit` are gone: an exception resumed an outer frame. */
__attribute__((unused)) static void rt_sj_drop_below(const void *limit) {
    while (g_sj_top && (g_sj_top->low ? g_sj_top->low : (const void *)g_sj_top) < limit) {
        volatile RtSjFrame *f = g_sj_top;
        g_sj_top = f->outer;
        rt_sj_drop_entries(f);
        f->active = 0;
    }
}
#ifdef RT_ARCH_X86
/* The SEH registration that headed fs:[0] when the setjmp of `buf` ran. */
static int rt_sj_saved_fs0(uint64_t buf, uint32_t *fs0) {
    for (volatile RtSjFrame *f = g_sj_top; f; f = f->outer)
        for (RtSjEntry *e = f->entries; e; e = e->next)
            if (e->guest_buf == buf) { *fs0 = (uint32_t)e->gpr[9]; return 1; }
    return 0;
}
#endif
static void rt_sj_longjmp(uint64_t buf, int val) {
    RtSjEntry *hit = NULL;
    volatile RtSjFrame *owner = NULL;
    for (volatile RtSjFrame *f = g_sj_top; f && !hit; f = f->outer) {
        for (RtSjEntry *e = f->entries; e; e = e->next) {
            if (e->guest_buf == buf) { hit = e; owner = f; break; }
        }
    }
    if (!hit) {
        fprintf(stderr, "[rosettost trap] longjmp to jmp_buf 0x%llx, whose setjmp is not active on this thread "
                "(its function returned, or setjmp never ran)\n", (unsigned long long)buf);
        _exit(125);
    }
    /* Frames above the target are being unwound: forget them and what they registered. */
    while (g_sj_top && g_sj_top != owner) {
        volatile RtSjFrame *f = g_sj_top;
        g_sj_top = f->outer;
        rt_sj_drop_entries(f);
        f->active = 0;
    }
    /* So are the exception resume points of the lifted functions above it. */
    rt_eh_drop_native_below(owner->low ? owner->low : (const void *)owner);
    CpuState *c = hit->cpu;
#ifndef RT_ARCH_ARM64
    c->rbx = hit->gpr[0]; c->rbp = hit->gpr[1]; c->rsi = hit->gpr[2]; c->rdi = hit->gpr[3];
    c->r12 = hit->gpr[4]; c->r13 = hit->gpr[5]; c->r14 = hit->gpr[6]; c->r15 = hit->gpr[7];
    c->rsp = hit->gpr[8];
    memcpy(c->xmm[6], hit->xmm, sizeof(hit->xmm));
#endif
    c->rax = (uint64_t)(uint32_t)(val == 0 ? 1 : val);
    longjmp(hit->env, 1);
}

/* ---- floating-point control word (_controlfp) on the host FPU ----
   Exceptions stay masked (the host can't trap them per thread portably); rounding and the
   reported state follow what the guest set. */
#define RT_MCW_EM 0x0008001Fu
#define RT_MCW_RC 0x00000300u
#define RT_MCW_PC 0x00030000u
#define RT_MCW_DN 0x03000000u
#define RT_MCW_IC 0x00040000u
static _Thread_local uint32_t g_crt_fpcw = 0x0009001Fu; /* _CW_DEFAULT: all masked, nearest, 53-bit */
static void rt_crt_apply_rounding(uint32_t cw) {
    switch (cw & RT_MCW_RC) {
    case 0x000: fesetround(FE_TONEAREST); break;
    case 0x100: fesetround(FE_DOWNWARD); break;
    case 0x200: fesetround(FE_UPWARD); break;
    default: fesetround(FE_TOWARDZERO); break;
    }
}
static uint32_t rt_crt_controlfp(uint32_t newv, uint32_t mask) {
    if (mask) {
        uint32_t cw = (g_crt_fpcw & ~mask) | (newv & mask);
        g_crt_fpcw = cw;
        if (mask & RT_MCW_RC) rt_crt_apply_rounding(cw);
    }
    return g_crt_fpcw;
}
static uint32_t rt_crt_statusfp(void) {
    int f = fetestexcept(FE_ALL_EXCEPT);
    uint32_t s = 0;
    if (f & FE_INEXACT) s |= 0x01;   /* _SW_INEXACT */
    if (f & FE_UNDERFLOW) s |= 0x02; /* _SW_UNDERFLOW */
    if (f & FE_OVERFLOW) s |= 0x04;  /* _SW_OVERFLOW */
    if (f & FE_DIVBYZERO) s |= 0x08; /* _SW_ZERODIVIDE */
    if (f & FE_INVALID) s |= 0x10;   /* _SW_INVALID */
    return s;
}

/* ---- msvcrt internal locks (_lock / _unlock) ---- */
static pthread_mutex_t g_crt_locks[64];
static pthread_once_t g_crt_locks_once = PTHREAD_ONCE_INIT;
static void rt_crt_locks_init(void) {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    for (int i = 0; i < 64; i++) pthread_mutex_init(&g_crt_locks[i], &a);
    pthread_mutexattr_destroy(&a);
}
static void rt_crt_lock(int n, bool lock) {
    pthread_once(&g_crt_locks_once, rt_crt_locks_init);
    pthread_mutex_t *m = &g_crt_locks[(unsigned)n % 64u];
    if (lock) pthread_mutex_lock(m); else pthread_mutex_unlock(m);
}

/* ---- heap extras ---- */
static size_t rt_crt_msize(void *p) {
    if (!p) return (size_t)-1;
#ifdef __APPLE__
    return malloc_size(p);
#else
    return malloc_usable_size(p);
#endif
}
/* _aligned_malloc blocks keep a header just below the aligned pointer: the raw allocation and the
   requested size, so _aligned_free, _aligned_realloc and _aligned_msize work on any block. */
typedef struct { void *raw; size_t size; } RtAlignedHdr;
static void *rt_crt_aligned_offset_malloc(size_t size, size_t align, size_t offset) {
    if (align == 0 || (align & (align - 1)) || (size && offset >= size)) { rt_crt_fail(RT_WEINVAL); return NULL; }
    if (align < sizeof(void *)) align = sizeof(void *);
    size_t extra = align + sizeof(RtAlignedHdr);
    if (size > SIZE_MAX - extra) { rt_crt_fail(RT_WENOMEM); return NULL; }
    uint8_t *raw = (uint8_t *)malloc(size + extra);
    if (!raw) { rt_crt_fail(RT_WENOMEM); return NULL; }
    uintptr_t start = (uintptr_t)(raw + sizeof(RtAlignedHdr)) + offset;
    uintptr_t aligned = (start + align - 1) & ~(uintptr_t)(align - 1);
    uint8_t *user = (uint8_t *)(aligned - offset);
    RtAlignedHdr h = { raw, size };
    memcpy(user - sizeof(RtAlignedHdr), &h, sizeof(h));
    return user;
}
static RtAlignedHdr rt_crt_aligned_hdr(void *p) { RtAlignedHdr h; memcpy(&h, (uint8_t *)p - sizeof(h), sizeof(h)); return h; }
static void rt_crt_aligned_free(void *p) { if (p) free(rt_crt_aligned_hdr(p).raw); }
static void *rt_crt_aligned_offset_realloc(void *p, size_t size, size_t align, size_t offset) {
    if (!p) return rt_crt_aligned_offset_malloc(size, align, offset);
    if (size == 0) { rt_crt_aligned_free(p); return NULL; }
    void *n = rt_crt_aligned_offset_malloc(size, align, offset);
    if (!n) return NULL;
    size_t old = rt_crt_aligned_hdr(p).size;
    memcpy(n, p, old < size ? old : size);
    rt_crt_aligned_free(p);
    return n;
}

/* ---- qsort / bsearch with guest comparators ---- */
typedef struct { CpuState *c; uint64_t cmp; uint64_t ctx; bool has_ctx; } RtCrtCmp;
static int rt_crt_cmp_call(RtCrtCmp *k, const void *a, const void *b) {
    uint64_t r = k->has_ctx
        ? rt_crt_call3(k->c, k->cmp, k->ctx, (uint64_t)(uintptr_t)a, (uint64_t)(uintptr_t)b)
        : rt_crt_call2(k->c, k->cmp, (uint64_t)(uintptr_t)a, (uint64_t)(uintptr_t)b);
    return (int)(int32_t)(uint32_t)r;
}
static void rt_crt_swap(uint8_t *a, uint8_t *b, size_t n) {
    while (n--) { uint8_t t = *a; *a++ = *b; *b++ = t; }
}
/* Heap sort: in place, O(n log n) comparisons whatever the input, no recursion. */
static void rt_crt_sift(uint8_t *base, size_t size, size_t start, size_t n, RtCrtCmp *k) {
    size_t root = start;
    for (;;) {
        size_t child = 2 * root + 1;
        if (child >= n) return;
        if (child + 1 < n && rt_crt_cmp_call(k, base + child * size, base + (child + 1) * size) < 0) child++;
        if (rt_crt_cmp_call(k, base + root * size, base + child * size) >= 0) return;
        rt_crt_swap(base + root * size, base + child * size, size);
        root = child;
    }
}
static void rt_crt_qsort(uint8_t *base, size_t n, size_t size, RtCrtCmp *k) {
    if (n < 2 || size == 0) return;
    if (n <= 8) { /* insertion sort for short runs */
        for (size_t i = 1; i < n; i++)
            for (size_t j = i; j > 0 && rt_crt_cmp_call(k, base + (j - 1) * size, base + j * size) > 0; j--)
                rt_crt_swap(base + (j - 1) * size, base + j * size, size);
        return;
    }
    for (size_t i = n / 2; i-- > 0;) rt_crt_sift(base, size, i, n, k);
    for (size_t end = n - 1; end > 0; end--) {
        rt_crt_swap(base, base + end * size, size);
        rt_crt_sift(base, size, 0, end, k);
    }
}
static void *rt_crt_bsearch(const uint8_t *key, const uint8_t *base, size_t n, size_t size, RtCrtCmp *k) {
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int r = rt_crt_cmp_call(k, key, base + mid * size);
        if (r == 0) return (void *)(base + mid * size);
        if (r < 0) hi = mid; else lo = mid + 1;
    }
    return NULL;
}

/* ---- rand: the Windows linear congruential generator, per thread ---- */
static _Thread_local uint32_t g_crt_rand_seed = 1;
static int rt_crt_rand(void) {
    g_crt_rand_seed = g_crt_rand_seed * 214013u + 2531011u;
    return (int)((g_crt_rand_seed >> 16) & 0x7FFFu);
}

/* ---- signals ----
   Windows numbers: SIGINT 2, SIGILL 4, SIGFPE 8, SIGSEGV 11, SIGTERM 15, SIGBREAK 21, SIGABRT 22
   (and 6, SIGABRT_COMPAT). SIG_DFL 0, SIG_IGN 1, SIG_ERR -1. */
static uint64_t g_crt_sig_handlers[23];
static int rt_crt_sig_host(int s) {
    switch (s) {
    case 2: return SIGINT;
    case 4: return SIGILL;
    case 8: return SIGFPE;
    case 11: return SIGSEGV;
    case 15: return SIGTERM;
    case 21: return SIGQUIT; /* Ctrl+Break; the closest terminal signal is Ctrl+\ */
    case 6: case 22: return SIGABRT;
    default: return 0;
    }
}
static int rt_crt_sig_win(int host) {
    if (host == SIGINT) return 2;
    if (host == SIGTERM) return 15;
    if (host == SIGQUIT) return 21;
    if (host == SIGABRT) return 22;
    if (host == SIGILL) return 4;
    if (host == SIGFPE) return 8;
    if (host == SIGSEGV) return 11;
    return 0;
}
/* A host signal for a guest handler. Windows runs console control handlers (Ctrl+C) on a thread
   of their own, so the host handler only writes the signal number to a pipe, which is
   async-signal-safe, and a dispatcher thread calls the guest handler with its own registers and
   stack. As on Windows, the handler is reset to SIG_DFL before it is called. */
static int g_crt_sig_pipe[2] = { -1, -1 };
static pthread_once_t g_crt_sig_once = PTHREAD_ONCE_INIT;
static void *rt_crt_sig_thread(void *arg) {
    (void)arg;
#ifdef RT_ARCH_ARM64
    rt_a64_thread_start();
#endif
    for (;;) {
        unsigned char b;
        ssize_t r = read(g_crt_sig_pipe[0], &b, 1);
        if (r < 0 && errno == EINTR) continue;
        if (r != 1) return NULL;
        int ws = b;
        int host = rt_crt_sig_host(ws);
        uint64_t h = __atomic_exchange_n(&g_crt_sig_handlers[ws], 0, __ATOMIC_SEQ_CST);
        signal(host, SIG_DFL);
        if (h > 1) rt_crt_call1(NULL, h, (uint64_t)ws);
        else if (h == 0) raise(host); /* the default action: end the process */
    }
}
static void rt_crt_sig_start(void) {
    if (pipe(g_crt_sig_pipe) != 0) return;
    fcntl(g_crt_sig_pipe[0], F_SETFD, FD_CLOEXEC);
    fcntl(g_crt_sig_pipe[1], F_SETFD, FD_CLOEXEC);
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&t, &a, rt_crt_sig_thread, NULL) != 0) {
        close(g_crt_sig_pipe[0]); close(g_crt_sig_pipe[1]);
        g_crt_sig_pipe[0] = g_crt_sig_pipe[1] = -1;
    }
    pthread_attr_destroy(&a);
}
static void rt_crt_host_sig(int host) {
    int saved = errno;
    unsigned char ws = (unsigned char)rt_crt_sig_win(host);
    if (ws && g_crt_sig_pipe[1] >= 0 && write(g_crt_sig_pipe[1], &ws, 1) != 1) { /* the pipe is full: drop it */ }
    errno = saved;
}
static uint64_t rt_crt_signal(int ws, uint64_t handler) {
    if (ws == 6) ws = 22;
    int host = rt_crt_sig_host(ws);
    if (!host || handler == 2 || handler == 3 || handler == 4) { rt_crt_fail(RT_WEINVAL); return ~0ULL; }
    uint64_t old = __atomic_exchange_n(&g_crt_sig_handlers[ws], handler, __ATOMIC_SEQ_CST);
    /* shortcut: SIGSEGV, SIGILL and SIGFPE handlers are recorded and called by raise() but not on
       hardware faults, which Windows delivers through structured exceptions. */
    if (host == SIGINT || host == SIGTERM || host == SIGQUIT) {
        if (handler == 0) signal(host, SIG_DFL);
        else if (handler == 1) signal(host, SIG_IGN);
        else {
            pthread_once(&g_crt_sig_once, rt_crt_sig_start);
            if (g_crt_sig_pipe[1] < 0) { __atomic_store_n(&g_crt_sig_handlers[ws], old, __ATOMIC_SEQ_CST); rt_crt_fail(RT_WEAGAIN); return ~0ULL; }
            signal(host, rt_crt_host_sig);
        }
    }
    return old;
}
static int rt_crt_raise(CpuState *c, int ws) {
    if (ws == 6) ws = 22;
    int host = rt_crt_sig_host(ws);
    if (!host) { rt_crt_fail(RT_WEINVAL); return -1; }
    uint64_t h = __atomic_exchange_n(&g_crt_sig_handlers[ws], 0, __ATOMIC_SEQ_CST);
    if (h == 1) { g_crt_sig_handlers[ws] = 1; return 0; }
    if (h > 1) { rt_crt_call1(c, h, (uint64_t)ws); return 0; }
    /* SIG_DFL: Windows ends the process with exit code 3. */
    fflush(stdout);
    _exit(3);
}

/* abort(): SIGABRT handler if the guest installed one, then exit code 3, like Windows. */
static void rt_crt_abort(CpuState *c) {
    uint64_t h = __atomic_exchange_n(&g_crt_sig_handlers[22], 0, __ATOMIC_SEQ_CST);
    if (h > 1) rt_crt_call1(c, h, 22);
    fflush(stdout);
    rt_run_exit_hook();
    _exit(3);
}

/* ---- _beginthread: its handle closes itself when the thread ends, as Windows documents ----
   A small host thread waits for the guest thread and then closes the handle, so the handle stays
   valid (WaitForSingleObject works on it) while the thread runs. */
static void *rt_crt_beginthread_reaper(void *p) {
    uint64_t h = (uint64_t)(uintptr_t)p;
    rt_thread_wait_finished(h);
    rt_close_thread_handle(h);
    return NULL;
}
static void rt_crt_close_when_done(uint64_t h) {
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&a, 64 * 1024);
    /* shortcut: if no reaper thread can start, the handle stays open until process exit. */
    pthread_create(&t, &a, rt_crt_beginthread_reaper, (void *)(uintptr_t)h);
    pthread_attr_destroy(&a);
}
