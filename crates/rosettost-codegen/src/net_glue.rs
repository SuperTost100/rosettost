//! Winsock 2 (ws2_32) on BSD sockets: Windows structure layouts and constants are converted both
//! ways, SOCKET values are the runtime's descriptor handles (so CloseHandle, ReadFile and
//! WriteFile also work on them), errors are WSAE* codes in the thread's last error, and
//! WSAEventSelect and WSAAsyncSelect are served by one watcher thread with the Windows
//! re-enabling rules.

pub const GLUE_NET_C: &str = r#"
#define RT_HAVE_NET_GLUE 1
/* PostMessage for WSAAsyncSelect, set by the GUI glue when the app has windows. */
static int (*g_net_post_msg)(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp);
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/uio.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <net/if.h>
#include <poll.h>

#define RT_SOCKET_ERROR 0xFFFFFFFFu
#define RT_INVALID_SOCKET (~0ULL)
#define RT_NET_MAX_FD 4096

static int g_wsa_started = 0;
__attribute__((constructor)) static void rt_net_glue_init(void) { signal(SIGPIPE, SIG_IGN); }

static uint32_t rt_wsa_errno(int e) {
    switch (e) {
    case 0: return 0;
    case EINTR: return 10004;
    case EBADF: return 10009;
    case EACCES: case EPERM: return 10013;
    case EFAULT: return 10014;
    case EINVAL: return 10022;
    case EMFILE: case ENFILE: return 10024;
    case EAGAIN: return 10035;
#if EWOULDBLOCK != EAGAIN
    case EWOULDBLOCK: return 10035;
#endif
    case EINPROGRESS: return 10036;
    case EALREADY: return 10037;
    case ENOTSOCK: return 10038;
    case EDESTADDRREQ: return 10039;
    case EMSGSIZE: return 10040;
    case EPROTOTYPE: return 10041;
    case ENOPROTOOPT: return 10042;
    case EPROTONOSUPPORT: return 10043;
    case ESOCKTNOSUPPORT: return 10044;
    case EOPNOTSUPP: return 10045;
#if defined(ENOTSUP) && ENOTSUP != EOPNOTSUPP
    case ENOTSUP: return 10045;
#endif
    case EPFNOSUPPORT: return 10046;
    case EAFNOSUPPORT: return 10047;
    case EADDRINUSE: return 10048;
    case EADDRNOTAVAIL: return 10049;
    case ENETDOWN: return 10050;
    case ENETUNREACH: return 10051;
    case ENETRESET: return 10052;
    case ECONNABORTED: return 10053;
    case ECONNRESET: case EPIPE: return 10054;
    case ENOBUFS: case ENOMEM: return 10055;
    case EISCONN: return 10056;
    case ENOTCONN: return 10057;
    case ESHUTDOWN: return 10058;
    case ETIMEDOUT: return 10060;
    case ECONNREFUSED: return 10061;
    case ELOOP: return 10062;
    case ENAMETOOLONG: return 10063;
    case EHOSTDOWN: return 10064;
    case EHOSTUNREACH: return 10065;
    default: return 10022;
    }
}

static uint32_t rt_wsa_fail(int e) { g_last_error = rt_wsa_errno(e); return RT_SOCKET_ERROR; }

/* An I/O error: on a blocking socket EAGAIN means SO_RCVTIMEO/SO_SNDTIMEO ran out, which
   Windows reports as WSAETIMEDOUT. */
static uint32_t rt_wsa_fail_io(int fd, int e) {
    if (e == EAGAIN || e == EWOULDBLOCK) {
        int fl = fcntl(fd, F_GETFL);
        if (fl >= 0 && !(fl & O_NONBLOCK)) { g_last_error = 10060; return RT_SOCKET_ERROR; }
    }
    return rt_wsa_fail(e);
}

/* The descriptor behind a SOCKET, or -1 with WSAENOTSOCK. */
static int rt_sock_fd(uint64_t s) {
    int fd = rt_handle_to_fd(s);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0 || !S_ISSOCK(st.st_mode)) { g_last_error = 10038; return -1; }
    return fd;
}

static int rt_af_from_win(int af) {
    switch (af) {
    case 0: return AF_UNSPEC;
    case 1: return AF_UNIX;
    case 2: return AF_INET;
    case 23: return AF_INET6;
    default: return -1;
    }
}
static int rt_af_to_win(int af) {
    if (af == AF_INET) return 2;
    if (af == AF_INET6) return 23;
    if (af == AF_UNIX) return 1;
    return 0;
}

/* --- sockaddr: Windows layouts start with a 16-bit family and have no sa_len --- */
static socklen_t rt_sa_from_win(const uint8_t *w, int wlen, struct sockaddr_storage *h) {
    memset(h, 0, sizeof(*h));
    if (!w || wlen < 2) { g_last_error = 10014; return 0; }
    uint16_t fam; memcpy(&fam, w, 2);
    if (fam == 2) {
        if (wlen < 16) { g_last_error = 10014; return 0; }
        struct sockaddr_in *s = (struct sockaddr_in*)h;
        s->sin_family = AF_INET;
        memcpy(&s->sin_port, w + 2, 2);
        memcpy(&s->sin_addr, w + 4, 4);
#ifdef __APPLE__
        s->sin_len = sizeof(*s);
#endif
        return sizeof(*s);
    }
    if (fam == 23) {
        if (wlen < 24) { g_last_error = 10014; return 0; }
        struct sockaddr_in6 *s = (struct sockaddr_in6*)h;
        s->sin6_family = AF_INET6;
        memcpy(&s->sin6_port, w + 2, 2);
        memcpy(&s->sin6_flowinfo, w + 4, 4);
        memcpy(&s->sin6_addr, w + 8, 16);
        if (wlen >= 28) memcpy(&s->sin6_scope_id, w + 24, 4);
#ifdef __APPLE__
        s->sin6_len = sizeof(*s);
#endif
        return sizeof(*s);
    }
    if (fam == 1) {
        struct sockaddr_un *s = (struct sockaddr_un*)h;
        s->sun_family = AF_UNIX;
        size_t n = (size_t)wlen - 2;
        if (n > 108) n = 108;
        size_t l = 0;
        while (l < n && w[2 + l]) l++;
        if (l >= sizeof(s->sun_path)) { g_last_error = 10063; return 0; }
        memcpy(s->sun_path, w + 2, l);
#ifdef __APPLE__
        s->sun_len = sizeof(*s);
#endif
        return sizeof(*s);
    }
    if (fam == 0) {
        h->ss_family = AF_UNSPEC;
        return sizeof(struct sockaddr);
    }
    g_last_error = 10047; /* WSAEAFNOSUPPORT */
    return 0;
}

/* Host sockaddr into a Windows buffer of *wlen bytes; *wlen becomes the Windows size. Returns
   false (WSAEFAULT) when the buffer is too small. */
static bool rt_sa_to_win(const struct sockaddr *h, uint8_t *w, int32_t *wlen) {
    uint8_t tmp[112]; memset(tmp, 0, sizeof(tmp));
    int32_t need;
    uint16_t fam = (uint16_t)rt_af_to_win(h->sa_family);
    memcpy(tmp, &fam, 2);
    if (h->sa_family == AF_INET) {
        const struct sockaddr_in *s = (const struct sockaddr_in*)h;
        memcpy(tmp + 2, &s->sin_port, 2); memcpy(tmp + 4, &s->sin_addr, 4);
        need = 16;
    } else if (h->sa_family == AF_INET6) {
        const struct sockaddr_in6 *s = (const struct sockaddr_in6*)h;
        memcpy(tmp + 2, &s->sin6_port, 2); memcpy(tmp + 4, &s->sin6_flowinfo, 4);
        memcpy(tmp + 8, &s->sin6_addr, 16); memcpy(tmp + 24, &s->sin6_scope_id, 4);
        need = 28;
    } else if (h->sa_family == AF_UNIX) {
        const struct sockaddr_un *s = (const struct sockaddr_un*)h;
        size_t l = strnlen(s->sun_path, sizeof(s->sun_path));
        if (l > 107) l = 107;
        memcpy(tmp + 2, s->sun_path, l);
        need = 110;
    } else {
        need = 16;
    }
    if (!w || !wlen || *wlen < need) { if (wlen) *wlen = need; g_last_error = 10014; return false; }
    memcpy(w, tmp, (size_t)need);
    *wlen = need;
    return true;
}

static int rt_msg_flags_from_win(uint32_t f, bool *bad) {
    int h = 0;
    if (f & 1u) h |= MSG_OOB;
    if (f & 2u) h |= MSG_PEEK;
    if (f & 4u) h |= MSG_DONTROUTE;
    if (f & 8u) h |= MSG_WAITALL;
    if (bad) *bad = (f & ~0xFu) != 0;
    return h;
}
#ifdef MSG_NOSIGNAL
#define RT_SEND_FLAGS MSG_NOSIGNAL
#else
#define RT_SEND_FLAGS 0
#endif

/* --- Per-descriptor state: connects in progress and WSAEventSelect registrations --- */
static uint8_t g_net_connecting[RT_NET_MAX_FD];
static uint32_t g_net_saved_err[RT_NET_MAX_FD];  /* SO_ERROR of a connect that select saw fail */
/* Set by listen, for hosts without getsockopt(SO_ACCEPTCONN): macOS fails it with ENOPROTOOPT. */
static uint8_t g_net_listening[RT_NET_MAX_FD];

/* Whether fd listens, from the kernel where it answers and from the record where it does not.
   Returns false with errno set when the kernel fails for another reason. */
static bool rt_net_listening(int fd, int *out) {
    int acc = 0; socklen_t l = sizeof(acc);
    if (getsockopt(fd, SOL_SOCKET, SO_ACCEPTCONN, &acc, &l) == 0) { *out = acc != 0; return true; }
    if (errno != ENOPROTOOPT) return false;
    *out = fd < RT_NET_MAX_FD && g_net_listening[fd];
    return true;
}

typedef struct {
    bool used, listening, idle, connecting, data_seen, eof_seen;
    uint32_t gen;
    uint64_t event;
    uint64_t hwnd, sock;    /* WSAAsyncSelect: the window and message, and the SOCKET for wParam */
    uint32_t wmsg;
    uint32_t mask, armed, pending;
    int32_t err[10];
} RtEsEntry;
static RtEsEntry g_es[RT_NET_MAX_FD];
static pthread_mutex_t g_es_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_es_pipe[2] = { -1, -1 };
static bool g_es_thread = false;

static void rt_es_wake(void) { if (g_es_pipe[1] >= 0) { char b = 1; ssize_t n = write(g_es_pipe[1], &b, 1); (void)n; } }

/* Record a network event, clear its arming and signal the event object, or post the
   WSAAsyncSelect message (lParam is WSAMAKESELECTREPLY(event, error)). Holds g_es_mu. */
static void rt_es_post_locked(RtEsEntry *e, uint32_t bit, int32_t err) {
    if (!(e->mask & bit) || !(e->armed & bit)) return;
    int idx = 0; while (idx < 10 && !((1u << idx) & bit)) idx++;
    e->armed &= ~bit;
    if (e->hwnd) {
        if (g_net_post_msg) g_net_post_msg(e->hwnd, e->wmsg, e->sock, ((uint64_t)(uint16_t)err << 16) | bit);
        return;
    }
    e->pending |= bit;
    if (idx < 10) e->err[idx] = err;
    rt_win_event_op(e->event, 0);
}

static void rt_es_rearm(int fd, uint32_t bits) {
    if (fd < 0 || fd >= RT_NET_MAX_FD || !__atomic_load_n(&g_es[fd].used, __ATOMIC_ACQUIRE)) return;
    pthread_mutex_lock(&g_es_mu);
    RtEsEntry *e = &g_es[fd];
    if (e->used) {
        e->armed |= bits & e->mask;
        if (bits & 1u) e->data_seen = false;
        rt_es_wake();
    }
    pthread_mutex_unlock(&g_es_mu);
}

static void rt_es_unregister(int fd) {
    if (fd < 0 || fd >= RT_NET_MAX_FD) return;
    pthread_mutex_lock(&g_es_mu);
    if (g_es[fd].used) { g_es[fd].used = false; g_es[fd].gen++; rt_es_wake(); }
    pthread_mutex_unlock(&g_es_mu);
}

/* CloseHandle on a socket: drop its registration, then let the descriptor close as usual. */
static bool rt_sock_cancel(int fd, const uint8_t *ov, uint64_t tid);
static bool rt_net_close_hook(uint64_t h) {
    int fd = rt_handle_to_fd(h);
    if (fd >= 0 && fd < RT_NET_MAX_FD) { rt_es_unregister(fd); g_net_connecting[fd] = 0; g_net_saved_err[fd] = 0; g_net_listening[fd] = 0; }
    /* Closing a socket ends its pending overlapped calls with STATUS_CANCELLED. */
    if (fd >= 0) rt_sock_cancel(fd, NULL, 0);
    return false;
}

static void *rt_es_watcher(void *arg) {
    (void)arg;
    struct pollfd pf[RT_NET_MAX_FD + 1];
    int fds[RT_NET_MAX_FD + 1];
    uint32_t gens[RT_NET_MAX_FD + 1];
    for (;;) {
        int n = 1;
        pf[0].fd = g_es_pipe[0]; pf[0].events = POLLIN; pf[0].revents = 0;
        pthread_mutex_lock(&g_es_mu);
        for (int fd = 0; fd < RT_NET_MAX_FD; fd++) {
            RtEsEntry *e = &g_es[fd];
            if (!e->used || e->idle) continue;
            uint32_t want = e->mask & e->armed;
            short ev = 0;
            if (e->listening) { if (want & 8u) ev |= POLLIN; }
            else {
                if (e->connecting) { if (want & (2u | 16u)) ev |= POLLOUT; }
                else {
                    if (!e->eof_seen && ((want & 1u) || ((want & 32u) && !e->data_seen))) ev |= POLLIN;
                    if (want & 4u) ev |= POLLPRI;
                    if (want & 2u) ev |= POLLOUT;
                }
            }
            if (!ev) continue;
            pf[n].fd = fd; pf[n].events = ev; pf[n].revents = 0;
            fds[n] = fd; gens[n] = e->gen; n++;
        }
        pthread_mutex_unlock(&g_es_mu);
        int r = poll(pf, (nfds_t)n, -1);
        if (r < 0) { if (errno == EINTR) continue; rt_win_sleep(10); continue; }
        if (pf[0].revents) { char buf[64]; while (read(g_es_pipe[0], buf, sizeof(buf)) > 0) {} }
        pthread_mutex_lock(&g_es_mu);
        for (int i = 1; i < n; i++) {
            short rv = pf[i].revents;
            int fd = fds[i];
            RtEsEntry *e = &g_es[fd];
            if (!rv || !e->used || e->gen != gens[i]) continue;
            if (e->listening) { if (rv & POLLIN) rt_es_post_locked(e, 8u, 0); continue; }
            if (e->connecting) {
                int so = 0; socklen_t sl = sizeof(so);
                getsockopt(fd, SOL_SOCKET, SO_ERROR, &so, &sl);
                e->connecting = false;
                g_net_connecting[fd] = 0;
                if (so) g_net_saved_err[fd] = rt_wsa_errno(so);
                rt_es_post_locked(e, 16u, so ? (int32_t)rt_wsa_errno(so) : 0);
                if (!so) rt_es_post_locked(e, 2u, 0);
                continue;
            }
            if (rv & POLLOUT) rt_es_post_locked(e, 2u, 0);
            if (rv & POLLPRI) rt_es_post_locked(e, 4u, 0);
            if (rv & (POLLIN | POLLHUP | POLLERR)) {
                char b;
                ssize_t k = recv(fd, &b, 1, MSG_PEEK | MSG_DONTWAIT);
                int st = 0; socklen_t stl = sizeof(st);
                /* An empty datagram is a message, not the end of the stream. */
                if (k == 0 && getsockopt(fd, SOL_SOCKET, SO_TYPE, &st, &stl) == 0 && st == SOCK_DGRAM) k = 1;
                if (k > 0) {
                    if (e->armed & e->mask & 1u) rt_es_post_locked(e, 1u, 0);
                    else e->data_seen = true;
                } else if (k == 0) {
                    e->eof_seen = true;
                    rt_es_post_locked(e, 32u, 0);
                } else if (errno != EAGAIN && errno != EWOULDBLOCK) {
                    e->eof_seen = true;
                    rt_es_post_locked(e, 32u, (int32_t)(errno == ECONNRESET ? 10054u : rt_wsa_errno(errno)));
                }
            }
        }
        pthread_mutex_unlock(&g_es_mu);
    }
    return NULL;
}

/* WSAEventSelect (ev) and WSAAsyncSelect (hwnd, wmsg) share one registration per socket; a new
   call of either replaces it, and a zero mask cancels it. */
static uint32_t rt_wsa_select_register(uint64_t s, uint64_t ev, uint64_t hwnd, uint32_t wmsg, uint32_t mask) {
    int fd = rt_sock_fd(s);
    if (fd < 0) return RT_SOCKET_ERROR;
    if (fd >= RT_NET_MAX_FD) { g_last_error = 10055; return RT_SOCKET_ERROR; }
    rt_register_typed_closer(rt_net_close_hook);
    pthread_mutex_lock(&g_es_mu);
    if (g_es_pipe[0] < 0) {
        if (pipe(g_es_pipe) != 0) { pthread_mutex_unlock(&g_es_mu); return rt_wsa_fail(errno); }
        for (int i = 0; i < 2; i++) { fcntl(g_es_pipe[i], F_SETFL, O_NONBLOCK); fcntl(g_es_pipe[i], F_SETFD, FD_CLOEXEC); }
    }
    if (!g_es_thread) {
        pthread_t t;
        if (pthread_create(&t, NULL, rt_es_watcher, NULL) != 0) { pthread_mutex_unlock(&g_es_mu); g_last_error = 10055; return RT_SOCKET_ERROR; }
        pthread_detach(t);
        g_es_thread = true;
    }
    RtEsEntry *e = &g_es[fd];
    uint32_t gen = e->gen + 1;
    memset(e, 0, sizeof(*e));
    e->gen = gen;
    if ((ev || hwnd) && mask) {
        int fl = fcntl(fd, F_GETFL);
        if (fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK); /* WSAEventSelect makes the socket non-blocking */
        int acc = 0, ty = 0; socklen_t l = sizeof(ty);
        if (!rt_net_listening(fd, &acc)) acc = 0;
        getsockopt(fd, SOL_SOCKET, SO_TYPE, &ty, &l);
        struct sockaddr_storage peer; socklen_t pl = sizeof(peer);
        bool connected = getpeername(fd, (struct sockaddr*)&peer, &pl) == 0;
        e->used = true;
        e->event = ev;
        e->hwnd = hwnd; e->wmsg = wmsg; e->sock = s;
        e->mask = mask & 0x3FFu;
        e->armed = e->mask;
        e->listening = acc != 0;
        e->connecting = g_net_connecting[fd] != 0;
        /* An unconnected stream socket has nothing to report until connect or listen. */
        e->idle = ty == SOCK_STREAM && !e->listening && !e->connecting && !connected;
    }
    rt_es_wake();
    pthread_mutex_unlock(&g_es_mu);
    return 0;
}

static uint32_t rt_wsa_event_select(uint64_t s, uint64_t ev, uint32_t mask) {
    return rt_wsa_select_register(s, ev, 0, 0, mask);
}
/* WSAAsyncSelect: network events arrive as `wmsg` posted to `hwnd`. */
static uint32_t rt_wsa_async_select(uint64_t s, uint64_t hwnd, uint32_t wmsg, uint32_t mask) {
    if (mask && (!hwnd || !g_net_post_msg)) { g_last_error = 10022; return RT_SOCKET_ERROR; } /* WSAEINVAL */
    return rt_wsa_select_register(s, 0, hwnd, wmsg, mask);
}

static uint32_t rt_wsa_enum_events(uint64_t s, uint64_t ev, uint8_t *out) {
    int fd = rt_sock_fd(s);
    if (fd < 0) return RT_SOCKET_ERROR;
    if (!out) { g_last_error = 10014; return RT_SOCKET_ERROR; }
    memset(out, 0, 44);
    pthread_mutex_lock(&g_es_mu);
    if (fd < RT_NET_MAX_FD && g_es[fd].used) {
        RtEsEntry *e = &g_es[fd];
        memcpy(out, &e->pending, 4);
        memcpy(out + 4, e->err, 40);
        e->pending = 0;
        memset(e->err, 0, sizeof(e->err));
    }
    if (ev) rt_win_event_op(ev, 1);
    pthread_mutex_unlock(&g_es_mu);
    return 0;
}

/* After connect or listen, a registered socket starts reporting. */
static void rt_es_state(int fd, bool listening, bool connecting) {
    if (fd < 0 || fd >= RT_NET_MAX_FD) return;
    pthread_mutex_lock(&g_es_mu);
    RtEsEntry *e = &g_es[fd];
    if (e->used) {
        e->idle = false;
        e->listening = listening;
        e->connecting = connecting;
        e->armed = e->mask;
        rt_es_wake();
    }
    pthread_mutex_unlock(&g_es_mu);
}

/* --- Startup --- */
static uint32_t rt_wsa_startup(uint32_t ver, uint8_t *data) {
    uint8_t major = (uint8_t)(ver & 0xFF), minor = (uint8_t)((ver >> 8) & 0xFF);
    if (!data) return 10014;
    memset(data, 0, 408);
    uint16_t use = (major > 2 || (major == 2 && minor > 2)) ? 0x0202 : (uint16_t)ver;
    uint16_t high = 0x0202, maxs = 0, maxdg = 0;
    memcpy(data, &use, 2); memcpy(data + 2, &high, 2); memcpy(data + 4, &maxs, 2); memcpy(data + 6, &maxdg, 2);
    snprintf((char*)data + 16, 257, "WinSock 2.0");
    snprintf((char*)data + 273, 129, "Running");
    if (major < 1 || (major == 1 && minor < 1)) return 10092; /* WSAVERNOTSUPPORTED */
    __atomic_add_fetch(&g_wsa_started, 1, __ATOMIC_RELAXED);
    return 0;
}

static uint32_t rt_wsa_cleanup(void) {
    if (__atomic_load_n(&g_wsa_started, __ATOMIC_RELAXED) <= 0) { g_last_error = 10093; return RT_SOCKET_ERROR; } /* WSANOTINITIALISED */
    __atomic_sub_fetch(&g_wsa_started, 1, __ATOMIC_RELAXED);
    return 0;
}

/* --- Sockets --- */
static uint64_t rt_wsa_socket(int32_t af, int32_t type, int32_t proto) {
    if (__atomic_load_n(&g_wsa_started, __ATOMIC_RELAXED) <= 0) { g_last_error = 10093; return RT_INVALID_SOCKET; }
    int haf = rt_af_from_win(af);
    if (haf < 0) { g_last_error = 10047; return RT_INVALID_SOCKET; }
    if (type < 1 || type > 5) { g_last_error = 10044; return RT_INVALID_SOCKET; }
    if (haf == AF_UNSPEC) haf = AF_INET; /* Windows picks IPv4 for AF_UNSPEC with a TCP/UDP protocol */
    int fd = socket(haf, type, proto);
    if (fd < 0) { g_last_error = rt_wsa_errno(errno); return RT_INVALID_SOCKET; }
    fcntl(fd, F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
    int one = 1; setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    if (fd < RT_NET_MAX_FD) { g_net_connecting[fd] = 0; g_net_saved_err[fd] = 0; g_net_listening[fd] = 0; }
    g_last_error = 0;
    return RT_HANDLE_FD_OFFSET + (uint64_t)fd;
}

/* The transport providers WSCEnumProtocols reports: the four base protocols of the Windows
   MSAFD Tcpip provider, all with IFS handles (a SOCKET is a file handle), which Perl checks
   for before it makes a socket. */
typedef struct { int32_t af, type, proto; uint32_t svc1, max_addr, msg_size; const char *name; } RtWsProto;
static const RtWsProto g_ws_protocols[] = {
    { 2, 1, 6, 0x00020066u, 16, 0, "MSAFD Tcpip [TCP/IP]" },
    { 2, 2, 17, 0x00020609u, 16, 0xFFBBu, "MSAFD Tcpip [UDP/IP]" },
    { 23, 1, 6, 0x00020066u, 28, 0, "MSAFD Tcpip [TCP/IPv6]" },
    { 23, 2, 17, 0x00020609u, 28, 0xFFBBu, "MSAFD Tcpip [UDP/IPv6]" },
};
#define RT_WS_PROTO_COUNT (sizeof(g_ws_protocols) / sizeof(g_ws_protocols[0]))
#define RT_WS_CATALOG_BASE 1001u
#define RT_WSAPROTOCOL_INFOW_SIZE 628u

/* Fills a WSAPROTOCOL_INFOW (628 bytes, no pointers, so one layout on every architecture). */
static void rt_ws_fill_protocol(uint8_t *o, size_t i) {
    const RtWsProto *p = &g_ws_protocols[i];
    /* The MSAFD Tcpip provider GUID, E70F1AA0-AB8B-11CF-8CA3-00805F48A192. */
    static const uint8_t provider[16] = { 0xA0, 0x1A, 0x0F, 0xE7, 0x8B, 0xAB, 0xCF, 0x11, 0x8C, 0xA3, 0x00, 0x80, 0x5F, 0x48, 0xA1, 0x92 };
    memset(o, 0, RT_WSAPROTOCOL_INFOW_SIZE);
    uint32_t v;
    memcpy(o + 0, &p->svc1, 4);                      /* dwServiceFlags1 */
    v = 0x8u; memcpy(o + 16, &v, 4);                 /* dwProviderFlags: PFL_MATCHES_PROTOCOL_ZERO */
    memcpy(o + 20, provider, 16);                    /* ProviderId */
    v = RT_WS_CATALOG_BASE + (uint32_t)i; memcpy(o + 36, &v, 4); /* dwCatalogEntryId */
    v = 1; memcpy(o + 40, &v, 4);                    /* ProtocolChain.ChainLen: BASE_PROTOCOL */
    v = 2; memcpy(o + 72, &v, 4);                    /* iVersion */
    memcpy(o + 76, &p->af, 4);
    memcpy(o + 80, &p->max_addr, 4);                 /* iMaxSockAddr */
    memcpy(o + 84, &p->max_addr, 4);                 /* iMinSockAddr */
    memcpy(o + 88, &p->type, 4);
    memcpy(o + 92, &p->proto, 4);
    memcpy(o + 108, &p->msg_size, 4);                /* dwMessageSize */
    for (size_t k = 0; p->name[k] && k < 255; k++) { uint16_t ch = (uint8_t)p->name[k]; memcpy(o + 116 + 2 * k, &ch, 2); }
}

/* WSCEnumProtocols(lpiProtocols, lpProtocolBuffer, lpdwBufferLength, lpErrno): the providers
   whose protocol is in the zero-terminated lpiProtocols list (all when NULL). A buffer that is
   too small gets WSAENOBUFS and the size needed. */
static uint32_t rt_wsc_enum_protocols(const int32_t *filter, uint8_t *buf, uint32_t *len, int32_t *err) {
    if (!len) { if (err) *err = 10014; return RT_SOCKET_ERROR; } /* WSAEFAULT */
    size_t picked[RT_WS_PROTO_COUNT], n = 0;
    for (size_t i = 0; i < RT_WS_PROTO_COUNT; i++) {
        bool want = !filter;
        for (const int32_t *f = filter; f && *f; f++) if (*f == g_ws_protocols[i].proto) want = true;
        if (want) picked[n++] = i;
    }
    uint32_t need = (uint32_t)n * RT_WSAPROTOCOL_INFOW_SIZE;
    if (!buf || *len < need) {
        *len = need;
        if (err) *err = 10055; /* WSAENOBUFS */
        return RT_SOCKET_ERROR;
    }
    for (size_t k = 0; k < n; k++) rt_ws_fill_protocol(buf + k * RT_WSAPROTOCOL_INFOW_SIZE, picked[k]);
    *len = need;
    return (uint32_t)n;
}

/* WSAEnumProtocols: the providers WSCEnumProtocols reports, as WSAPROTOCOL_INFOW (628 bytes) or
   WSAPROTOCOL_INFOA (372 bytes: the same first 116 bytes, then the name as 256 chars). */
static uint32_t rt_wsa_enum_protocols(const int32_t *protos, uint8_t *buf, uint32_t *len, bool wide) {
    if (wide) {
        int32_t err = 0;
        uint32_t r = rt_wsc_enum_protocols(protos, buf, len, &err);
        g_last_error = r == RT_SOCKET_ERROR ? (uint32_t)err : 0;
        return r;
    }
    if (!len) { g_last_error = 10014; return RT_SOCKET_ERROR; } /* WSAEFAULT */
    size_t picked[RT_WS_PROTO_COUNT], n = 0;
    for (size_t i = 0; i < RT_WS_PROTO_COUNT; i++) {
        bool want = !protos;
        for (const int32_t *f = protos; f && *f; f++) if (*f == g_ws_protocols[i].proto) want = true;
        if (want) picked[n++] = i;
    }
    uint32_t need = (uint32_t)n * 372u;
    if (!buf || *len < need) { *len = need; g_last_error = 10055; return RT_SOCKET_ERROR; } /* WSAENOBUFS */
    for (size_t k = 0; k < n; k++) {
        uint8_t w[RT_WSAPROTOCOL_INFOW_SIZE], *e = buf + k * 372u;
        rt_ws_fill_protocol(w, picked[k]);
        memcpy(e, w, 116);
        memset(e + 116, 0, 256);
        for (size_t c = 0; c < 255; c++) { uint16_t ch; memcpy(&ch, w + 116 + 2 * c, 2); if (!ch) break; e[116 + c] = (uint8_t)ch; }
    }
    *len = need;
    g_last_error = 0;
    return (uint32_t)n;
}

/* WSASocket with a WSAPROTOCOL_INFO from WSCEnumProtocols: FROM_PROTOCOL_INFO (-1) arguments
   take the provider's values. An info that names no provider of ours is WSAEINVAL. */
static uint64_t rt_wsa_socket_ex(int32_t af, int32_t type, int32_t proto, uint64_t info, uint32_t group, uint32_t flags) {
    (void)flags; /* WSA_FLAG_OVERLAPPED sockets still complete every call synchronously */
    if (group) { g_last_error = 10022; return RT_INVALID_SOCKET; }
    if (info) {
        uint32_t id = rd32(info + 36);
        if (id < RT_WS_CATALOG_BASE || id >= RT_WS_CATALOG_BASE + RT_WS_PROTO_COUNT) { g_last_error = 10022; return RT_INVALID_SOCKET; }
        const RtWsProto *p = &g_ws_protocols[id - RT_WS_CATALOG_BASE];
        if (af == -1) af = p->af;
        if (type == -1) type = p->type;
        if (proto == -1) proto = p->proto;
    }
    return rt_wsa_socket(af, type, proto);
}

static uint32_t rt_wsa_closesocket(uint64_t s) {
    int fd = rt_sock_fd(s);
    if (fd < 0) return RT_SOCKET_ERROR;
    rt_net_close_hook(s);
    if (!rt_win_close_handle(s)) { g_last_error = 10038; return RT_SOCKET_ERROR; }
    return 0;
}

static uint32_t rt_wsa_bind(uint64_t s, const uint8_t *sa, int32_t len) {
    int fd = rt_sock_fd(s);
    if (fd < 0) return RT_SOCKET_ERROR;
    struct sockaddr_storage hs;
    socklen_t hl = rt_sa_from_win(sa, len, &hs);
    if (!hl) return RT_SOCKET_ERROR;
    if (bind(fd, (struct sockaddr*)&hs, hl) != 0) return rt_wsa_fail(errno);
    return 0;
}

static uint32_t rt_wsa_listen(uint64_t s, int32_t backlog) {
    int fd = rt_sock_fd(s);
    if (fd < 0) return RT_SOCKET_ERROR;
    if (backlog < 0 || backlog > SOMAXCONN) backlog = SOMAXCONN;
    if (listen(fd, backlog) != 0) return rt_wsa_fail(errno);
    if (fd < RT_NET_MAX_FD) g_net_listening[fd] = 1;
    rt_es_state(fd, true, false);
    return 0;
}

static uint64_t rt_wsa_accept(uint64_t s, uint8_t *addr, int32_t *addrlen) {
    int fd = rt_sock_fd(s);
    if (fd < 0) return RT_INVALID_SOCKET;
    if (addr && (!addrlen || *addrlen < 16)) { g_last_error = 10014; return RT_INVALID_SOCKET; }
    struct sockaddr_storage hs; socklen_t hl = sizeof(hs);
    int nfd;
    do nfd = accept(fd, (struct sockaddr*)&hs, &hl); while (nfd < 0 && errno == EINTR);
    rt_es_rearm(fd, 8u);
    if (nfd < 0) { g_last_error = rt_wsa_errno(errno); return RT_INVALID_SOCKET; }
    fcntl(nfd, F_SETFD, FD_CLOEXEC);
    int fl = fcntl(fd, F_GETFL), nfl = fcntl(nfd, F_GETFL);
    if (fl >= 0 && nfl >= 0) fcntl(nfd, F_SETFL, (fl & O_NONBLOCK) ? (nfl | O_NONBLOCK) : (nfl & ~O_NONBLOCK));
#ifdef SO_NOSIGPIPE
    int one = 1; setsockopt(nfd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    if (nfd < RT_NET_MAX_FD) { g_net_connecting[nfd] = 0; g_net_saved_err[nfd] = 0; g_net_listening[nfd] = 0; }
    uint64_t ns = RT_HANDLE_FD_OFFSET + (uint64_t)nfd;
    if (addr && !rt_sa_to_win((struct sockaddr*)&hs, addr, addrlen)) { close(nfd); return RT_INVALID_SOCKET; }
    /* The accepted socket keeps the listener's WSAEventSelect or WSAAsyncSelect registration,
       as on Windows. */
    uint64_t ev = 0, hwnd = 0; uint32_t mask = 0, wmsg = 0;
    pthread_mutex_lock(&g_es_mu);
    if (fd < RT_NET_MAX_FD && g_es[fd].used) { ev = g_es[fd].event; hwnd = g_es[fd].hwnd; wmsg = g_es[fd].wmsg; mask = g_es[fd].mask; }
    pthread_mutex_unlock(&g_es_mu);
    if (ev || hwnd) rt_wsa_select_register(ns, ev, hwnd, wmsg, mask);
    g_last_error = 0;
    return ns;
}

static uint32_t rt_wsa_connect(uint64_t s, const uint8_t *sa, int32_t len) {
    int fd = rt_sock_fd(s);
    if (fd < 0) return RT_SOCKET_ERROR;
    struct sockaddr_storage hs;
    socklen_t hl = rt_sa_from_win(sa, len, &hs);
    if (!hl) return RT_SOCKET_ERROR;
    if (fd < RT_NET_MAX_FD) g_net_saved_err[fd] = 0;
    int r;
    do r = connect(fd, (struct sockaddr*)&hs, hl); while (r != 0 && errno == EINTR);
    if (r == 0) { rt_es_state(fd, false, false); return 0; }
    if (errno == EINPROGRESS) {
        /* A non-blocking connect reports WSAEWOULDBLOCK; select and FD_CONNECT tell the outcome. */
        if (fd < RT_NET_MAX_FD) g_net_connecting[fd] = 1;
        rt_es_state(fd, false, true);
        g_last_error = 10035;
        return RT_SOCKET_ERROR;
    }
    return rt_wsa_fail(errno);
}

static uint32_t rt_wsa_send(uint64_t s, const void *buf, int32_t len, uint32_t flags, const uint8_t *to, int32_t tolen) {
    int fd = rt_sock_fd(s);
    if (fd < 0) return RT_SOCKET_ERROR;
    if (len < 0) { g_last_error = 10014; return RT_SOCKET_ERROR; }
    bool bad = false;
    int hf = rt_msg_flags_from_win(flags, &bad) | RT_SEND_FLAGS;
    if (bad) { g_last_error = 10045; return RT_SOCKET_ERROR; }
    struct sockaddr_storage hs; socklen_t hl = 0;
    if (to) { hl = rt_sa_from_win(to, tolen, &hs); if (!hl) return RT_SOCKET_ERROR; }
    ssize_t n;
    do n = to ? sendto(fd, buf, (size_t)len, hf, (struct sockaddr*)&hs, hl) : send(fd, buf, (size_t)len, hf); while (n < 0 && errno == EINTR);
    if (n < 0) {
        int e = errno;
        if (e == EAGAIN || e == EWOULDBLOCK) rt_es_rearm(fd, 2u);
        return rt_wsa_fail_io(fd, e);
    }
    return (uint32_t)n;
}

static uint32_t rt_wsa_recv(uint64_t s, void *buf, int32_t len, uint32_t flags, uint8_t *from, int32_t *fromlen) {
    int fd = rt_sock_fd(s);
    if (fd < 0) return RT_SOCKET_ERROR;
    if (len < 0 || (from && !fromlen)) { g_last_error = 10014; return RT_SOCKET_ERROR; }
    bool bad = false;
    int hf = rt_msg_flags_from_win(flags, &bad);
    if (bad) { g_last_error = 10045; return RT_SOCKET_ERROR; }
    struct sockaddr_storage hs;
    struct iovec one = { buf, (size_t)len };
    struct msghdr m; memset(&m, 0, sizeof(m));
    m.msg_iov = &one; m.msg_iovlen = 1;
    if (from) { m.msg_name = &hs; m.msg_namelen = sizeof(hs); }
    ssize_t n;
    do n = recvmsg(fd, &m, hf); while (n < 0 && errno == EINTR);
    int e = errno;
    rt_es_rearm(fd, (flags & 1u) ? 4u : 1u); /* recv re-enables FD_READ (FD_OOB for MSG_OOB) */
    if (n < 0) return rt_wsa_fail_io(fd, e);
    if (from && m.msg_namelen > 0 && !rt_sa_to_win((struct sockaddr*)&hs, from, fromlen)) return RT_SOCKET_ERROR;
    /* A datagram larger than the buffer: the start is copied, and Winsock reports WSAEMSGSIZE. */
    if (m.msg_flags & MSG_TRUNC) { g_last_error = 10040; return RT_SOCKET_ERROR; }
    return (uint32_t)n;
}

/* WSABUF arrays: { u_long len; char *buf } (16 bytes each). */
static int rt_wsa_iov(const uint8_t *bufs, uint32_t count, struct iovec *iov) {
    if (!bufs || count == 0 || count > 1024) { g_last_error = 10022; return -1; }
    for (uint32_t i = 0; i < count; i++) {
        uint32_t l = 0; uint64_t p = 0;
        memcpy(&l, bufs + 16 * i, 4); memcpy(&p, bufs + 16 * i + 8, 8);
        iov[i].iov_base = (void*)(uintptr_t)p; iov[i].iov_len = l;
    }
    return 0;
}

/* --- Overlapped socket I/O ---
   An overlapped call is tried at once without blocking. When it completes, it completes the way
   a synchronous call on an overlapped handle does: the OVERLAPPED gets the result, its event is
   set and a completion packet is queued unless FILE_SKIP_COMPLETION_PORT_ON_SUCCESS is set.
   When it can't complete yet, the call fails with WSA_IO_PENDING and a poller thread finishes it
   once the socket is ready: the OVERLAPPED, its event (hEvent without its low bit) and, unless
   that low bit is set, a packet for the completion port the socket is associated with.
   CancelIo(Ex) and closing the socket finish queued calls with STATUS_CANCELLED. */
enum { RT_SOP_RECV, RT_SOP_SEND, RT_SOP_ACCEPT, RT_SOP_CONNECT };
typedef struct RtSockOp {
    struct RtSockOp *next;
    int kind, fd;
    uint8_t *ov;
    uint64_t tid;
    struct iovec *iov;      /* the buffers left to send or receive into */
    struct iovec *iov_mem;
    int niov;
    uint32_t done;
    int hflags;
    uint8_t *from;
    int32_t *fromlen;
    struct sockaddr_storage to;
    socklen_t tolen;
    uint32_t *flags_out;
    int accept_fd;          /* AcceptEx: the socket that becomes the connection */
    uint8_t *abuf;          /* AcceptEx: where the two addresses go */
    uint32_t alocal, aremote; /* AcceptEx: the sizes of the local and the remote address blocks */
} RtSockOp;
static RtSockOp *g_sock_ops = NULL;
static pthread_mutex_t g_sock_ops_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_sock_ops_cv = PTHREAD_COND_INITIALIZER;
static int g_sock_ops_pipe[2] = { -1, -1 };
static pthread_once_t g_sock_ops_once = PTHREAD_ONCE_INIT;

/* The NTSTATUS an overlapped socket call ends with for errno `e`, and the Winsock error
   WSAGetOverlappedResult gives for it. */
static const struct { int e; uint32_t st; uint32_t wsa; } g_sock_status[] = {
    { ECONNRESET, 0xC000020Du, 10054 }, { EPIPE, 0xC000020Du, 10054 },
    { ECONNREFUSED, 0xC0000236u, 10061 }, { ECONNABORTED, 0xC0000241u, 10053 },
    { ETIMEDOUT, 0xC00000B5u, 10060 }, { ENETUNREACH, 0xC000023Cu, 10051 },
    { EHOSTUNREACH, 0xC000023Du, 10065 }, { EADDRINUSE, 0xC000020Au, 10048 },
    { ENOTCONN, 0xC0000140u, 10057 }, { EMSGSIZE, 0x80000005u, 10040 },
    { ECANCELED, 0xC0000120u, 995 }, { ENOBUFS, 0xC000009Au, 10055 },
};
static uint32_t rt_sock_errno_status(int e) {
    for (size_t i = 0; i < sizeof(g_sock_status) / sizeof(g_sock_status[0]); i++) if (g_sock_status[i].e == e) return g_sock_status[i].st;
    return 0xC0000001u; /* STATUS_UNSUCCESSFUL */
}
static uint32_t rt_sock_status_wsa(uint32_t st) {
    for (size_t i = 0; i < sizeof(g_sock_status) / sizeof(g_sock_status[0]); i++) if (g_sock_status[i].st == st) return g_sock_status[i].wsa;
    return 10022; /* WSAEINVAL */
}

static void rt_sock_op_free(RtSockOp *op) { free(op->iov_mem); free(op); }

static void rt_sock_ops_wake(void) { if (g_sock_ops_pipe[1] >= 0) { char b = 1; ssize_t n = write(g_sock_ops_pipe[1], &b, 1); (void)n; } }

/* Writes the result into the OVERLAPPED and, for an operation that went pending, sets its event
   and queues its packet. Called with g_sock_ops_mu held. */
static void rt_sock_op_finish_locked(RtSockOp *op, uint32_t status, uint32_t bytes) {
    uint64_t st = status, n = bytes, ev = 0;
    memcpy(op->ov + 8, &n, 8);
    memcpy(&ev, op->ov + 24, 8);
    __atomic_store_n((uint64_t*)(void*)op->ov, st, __ATOMIC_RELEASE);
    if (ev & ~1ULL) rt_win_event_op(ev & ~1ULL, 0);
    if (!(ev & 1ULL)) rt_iocp_post_for_fd(op->fd, op->ov, status, bytes);
    pthread_cond_broadcast(&g_sock_ops_cv);
}

/* Tries the operation without blocking: 1 when it ended (with *status and *bytes), 0 when it
   has to wait for the socket. */
static int rt_sock_op_try(RtSockOp *op, uint32_t *status, uint32_t *bytes) {
    *status = 0; *bytes = 0;
    switch (op->kind) {
    case RT_SOP_RECV: {
        struct sockaddr_storage hs;
        struct msghdr m; memset(&m, 0, sizeof(m));
        m.msg_iov = op->iov; m.msg_iovlen = op->niov;
        if (op->from) { m.msg_name = &hs; m.msg_namelen = sizeof(hs); }
        ssize_t n;
        do n = recvmsg(op->fd, &m, op->hflags | MSG_DONTWAIT); while (n < 0 && errno == EINTR);
        if (n < 0) { if (errno == EAGAIN || errno == EWOULDBLOCK) return 0; *status = rt_sock_errno_status(errno); return 1; }
        if (op->from && m.msg_namelen > 0) rt_sa_to_win((struct sockaddr*)&hs, op->from, op->fromlen);
        if (op->flags_out) *op->flags_out = 0;
        *bytes = (uint32_t)n;
        if (m.msg_flags & MSG_TRUNC) *status = 0x80000005u; /* STATUS_BUFFER_OVERFLOW: WSAEMSGSIZE */
        return 1;
    }
    case RT_SOP_SEND: {
        /* Windows finishes an overlapped send when all of it is sent. */
        for (;;) {
            struct msghdr m; memset(&m, 0, sizeof(m));
            m.msg_iov = op->iov; m.msg_iovlen = op->niov;
            if (op->tolen) { m.msg_name = &op->to; m.msg_namelen = op->tolen; }
            ssize_t n;
            do n = sendmsg(op->fd, &m, op->hflags | MSG_DONTWAIT | RT_SEND_FLAGS); while (n < 0 && errno == EINTR);
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
                *status = rt_sock_errno_status(errno); *bytes = op->done; return 1;
            }
            op->done += (uint32_t)n;
            size_t left = (size_t)n;
            while (op->niov > 0 && left >= op->iov[0].iov_len) { left -= op->iov[0].iov_len; op->iov++; op->niov--; }
            if (op->niov == 0) { *bytes = op->done; return 1; }
            op->iov[0].iov_base = (uint8_t*)op->iov[0].iov_base + left;
            op->iov[0].iov_len -= left;
        }
    }
    case RT_SOP_ACCEPT: {
        struct pollfd pf = { op->fd, POLLIN, 0 };
        if (poll(&pf, 1, 0) <= 0) return 0;
        struct sockaddr_storage peer; socklen_t pl = sizeof(peer);
        int nfd;
        /* The poller holds g_sock_ops_mu, so the accept must not wait: the connection poll saw
           can be gone (reset, or taken by another thread). The listener is non-blocking for it. */
        int lfl = fcntl(op->fd, F_GETFL);
        bool toggle = lfl >= 0 && !(lfl & O_NONBLOCK);
        if (toggle) fcntl(op->fd, F_SETFL, lfl | O_NONBLOCK);
        do nfd = accept(op->fd, (struct sockaddr*)&peer, &pl); while (nfd < 0 && errno == EINTR);
        int aerr = errno;
        if (toggle) fcntl(op->fd, F_SETFL, lfl);
        if (nfd < 0) { if (aerr == EAGAIN || aerr == EWOULDBLOCK || aerr == ECONNABORTED) return 0; *status = rt_sock_errno_status(aerr); return 1; }
        /* The connection takes the place of the socket the caller made for it, which keeps its
           blocking mode (BSD gives an accepted socket the listener's O_NONBLOCK). */
        int afl = fcntl(op->accept_fd, F_GETFL);
        if (dup2(nfd, op->accept_fd) < 0) { *status = rt_sock_errno_status(errno); close(nfd); return 1; }
        close(nfd);
        int nfl = fcntl(op->accept_fd, F_GETFL);
        if (afl >= 0 && nfl >= 0) fcntl(op->accept_fd, F_SETFL, (nfl & ~O_NONBLOCK) | (afl & O_NONBLOCK));
        fcntl(op->accept_fd, F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
        int one = 1; setsockopt(op->accept_fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
        struct sockaddr_storage me; socklen_t ml = sizeof(me);
        getsockname(op->accept_fd, (struct sockaddr*)&me, &ml);
        /* Each address block is {int32 length, the Windows sockaddr}, which
           GetAcceptExSockaddrs reads back. */
        int32_t ll = (int32_t)op->alocal - 4, rl = (int32_t)op->aremote - 4;
        if (!rt_sa_to_win((struct sockaddr*)&me, op->abuf + 4, &ll)) ll = 0;
        if (!rt_sa_to_win((struct sockaddr*)&peer, op->abuf + op->alocal + 4, &rl)) rl = 0;
        memcpy(op->abuf, &ll, 4);
        memcpy(op->abuf + op->alocal, &rl, 4);
        return 1;
    }
    case RT_SOP_CONNECT: {
        struct pollfd pf = { op->fd, POLLOUT, 0 };
        if (poll(&pf, 1, 0) <= 0) return 0;
        int err = 0; socklen_t el = sizeof(err);
        getsockopt(op->fd, SOL_SOCKET, SO_ERROR, &err, &el);
        int fl = fcntl(op->fd, F_GETFL);
        if (fl >= 0) fcntl(op->fd, F_SETFL, fl & ~O_NONBLOCK);
        if (err) *status = rt_sock_errno_status(err);
        return 1;
    }
    }
    return 1;
}

static void *rt_sock_poller(void *arg) {
    (void)arg;
    for (;;) {
        struct pollfd pf[RT_NET_MAX_FD + 1];
        int n = 1;
        pf[0].fd = g_sock_ops_pipe[0]; pf[0].events = POLLIN; pf[0].revents = 0;
        pthread_mutex_lock(&g_sock_ops_mu);
        for (RtSockOp *op = g_sock_ops; op && n <= RT_NET_MAX_FD; op = op->next) {
            pf[n].fd = op->fd;
            pf[n].events = (op->kind == RT_SOP_SEND || op->kind == RT_SOP_CONNECT) ? POLLOUT : POLLIN;
            pf[n].revents = 0;
            n++;
        }
        pthread_mutex_unlock(&g_sock_ops_mu);
        if (poll(pf, (nfds_t)n, -1) < 0 && errno != EINTR) continue;
        if (pf[0].revents) { char b[64]; ssize_t r = read(g_sock_ops_pipe[0], b, sizeof(b)); (void)r; }
        pthread_mutex_lock(&g_sock_ops_mu);
        for (RtSockOp **pp = &g_sock_ops; *pp;) {
            RtSockOp *op = *pp;
            uint32_t st, bytes;
            if (rt_sock_op_try(op, &st, &bytes)) {
                *pp = op->next;
                rt_sock_op_finish_locked(op, st, bytes);
                rt_sock_op_free(op);
            } else {
                pp = &op->next;
            }
        }
        pthread_mutex_unlock(&g_sock_ops_mu);
    }
    return NULL;
}

/* CancelIo(Ex) on a socket: the queued calls on `fd`, only the one using `ov` when it is set,
   only those of thread `tid` when it is nonzero. Then the hook that was there before. */
static bool (*g_sock_prev_cancel_hook)(int fd, const uint8_t *ov, uint64_t tid) = NULL;
static bool rt_sock_cancel(int fd, const uint8_t *ov, uint64_t tid) {
    bool any = false;
    pthread_mutex_lock(&g_sock_ops_mu);
    for (RtSockOp **pp = &g_sock_ops; *pp;) {
        RtSockOp *op = *pp;
        if (op->fd == fd && (!ov || op->ov == ov) && (!tid || op->tid == tid)) {
            *pp = op->next;
            rt_sock_op_finish_locked(op, 0xC0000120u, 0); /* STATUS_CANCELLED */
            rt_sock_op_free(op);
            any = true;
        } else {
            pp = &op->next;
        }
    }
    pthread_mutex_unlock(&g_sock_ops_mu);
    if (any) rt_sock_ops_wake();
    bool prev = g_sock_prev_cancel_hook && g_sock_prev_cancel_hook(fd, ov, tid);
    return any || prev;
}

static void rt_sock_ops_init(void) {
    if (pipe(g_sock_ops_pipe) != 0) return;
    fcntl(g_sock_ops_pipe[0], F_SETFD, FD_CLOEXEC); fcntl(g_sock_ops_pipe[1], F_SETFD, FD_CLOEXEC);
    fcntl(g_sock_ops_pipe[0], F_SETFL, O_NONBLOCK);
    g_sock_prev_cancel_hook = g_rt_cancel_io_hook;
    g_rt_cancel_io_hook = rt_sock_cancel;
    pthread_t t;
    if (pthread_create(&t, NULL, rt_sock_poller, NULL) == 0) pthread_detach(t);
}

/* Starts an overlapped call: SOCKET_ERROR with WSA_IO_PENDING when it waits for the poller, 0
   when it completed at once, SOCKET_ERROR with the error when it failed at once. Takes `op`. */
static uint32_t rt_sock_op_start(RtSockOp *op, uint32_t *bytes_out) {
    pthread_once(&g_sock_ops_once, rt_sock_ops_init);
    if (g_sock_ops_pipe[0] < 0) { rt_sock_op_free(op); g_last_error = 10055; return RT_SOCKET_ERROR; }
    op->tid = rt_thread_id();
    uint32_t st, bytes;
    pthread_mutex_lock(&g_sock_ops_mu);
    /* A call queued before this one on the socket goes first. */
    bool queued_before = false;
    for (RtSockOp *o = g_sock_ops; o; o = o->next) if (o->fd == op->fd && o->kind == op->kind) queued_before = true;
    if (!queued_before && rt_sock_op_try(op, &st, &bytes)) {
        pthread_mutex_unlock(&g_sock_ops_mu);
        if (op->kind == RT_SOP_RECV || op->kind == RT_SOP_SEND) rt_es_rearm(op->fd, op->kind == RT_SOP_RECV ? 1u : 2u);
        if (st != 0 && st != 0x80000005u) {
            uint32_t e = rt_sock_status_wsa(st);
            rt_sock_op_free(op);
            g_last_error = e;
            return RT_SOCKET_ERROR;
        }
        if (bytes_out) *bytes_out = bytes;
        int fd = op->fd; uint8_t *ov = op->ov;
        rt_sock_op_free(op);
        rt_ov_done(fd, ov, st, bytes);
        if (st) { g_last_error = 10040; return RT_SOCKET_ERROR; }
        g_last_error = 0;
        return 0;
    }
    uint64_t pending = 0x103, ev = 0; /* STATUS_PENDING */
    memcpy(op->ov, &pending, 8);
    memcpy(&ev, op->ov + 24, 8);
    if (ev & ~1ULL) rt_win_event_op(ev & ~1ULL, 1);
    op->next = NULL;
    RtSockOp **tail = &g_sock_ops;
    while (*tail) tail = &(*tail)->next;
    *tail = op;
    pthread_mutex_unlock(&g_sock_ops_mu);
    rt_sock_ops_wake();
    g_last_error = 997; /* WSA_IO_PENDING */
    return RT_SOCKET_ERROR;
}

static RtSockOp *rt_sock_op_new(int kind, int fd, uint64_t ov) {
    RtSockOp *op = (RtSockOp*)calloc(1, sizeof(RtSockOp));
    if (!op) { g_last_error = 10055; return NULL; }
    op->kind = kind; op->fd = fd; op->ov = (uint8_t*)(uintptr_t)ov;
    return op;
}

/* WSARecv / WSARecvFrom / WSASend / WSASendTo with an OVERLAPPED. The buffer list is copied, the
   buffers themselves have to stay valid until the call completes, as on Windows. */
static uint32_t rt_sock_ov_io(int fd, bool send, const uint8_t *bufs, uint32_t count, uint32_t *bytes, uint32_t *flags, int hflags,
                              uint8_t *from, int32_t *fromlen, const struct sockaddr_storage *to, socklen_t tolen, uint64_t ov) {
    RtSockOp *op = rt_sock_op_new(send ? RT_SOP_SEND : RT_SOP_RECV, fd, ov);
    if (!op) return RT_SOCKET_ERROR;
    op->iov = op->iov_mem = (struct iovec*)calloc(count ? count : 1, sizeof(struct iovec));
    if (!op->iov) { free(op); g_last_error = 10055; return RT_SOCKET_ERROR; }
    if (rt_wsa_iov(bufs, count, op->iov) < 0) { rt_sock_op_free(op); return RT_SOCKET_ERROR; }
    op->niov = (int)count; op->hflags = hflags;
    op->from = from; op->fromlen = fromlen; op->flags_out = flags;
    if (to && tolen) { op->to = *to; op->tolen = tolen; }
    return rt_sock_op_start(op, bytes);
}

/* AcceptEx(listener, accept_socket, buf, 0, local_len, remote_len, &bytes, ov).
   shortcut: receiving the first data with the connection (dwReceiveDataLength > 0) fails with
   WSAEOPNOTSUPP; read it with WSARecv after the accept if an app needs it. */
static uint32_t rt_wsa_accept_ex(uint64_t ls, uint64_t as, uint8_t *buf, uint32_t recv_len, uint32_t local_len, uint32_t remote_len, uint32_t *bytes, uint64_t ov) {
    int lfd = rt_sock_fd(ls);
    if (lfd < 0) return 0;
    int afd = rt_sock_fd(as);
    if (afd < 0) return 0;
    if (!buf || !ov || local_len < 20 || remote_len < 20) { g_last_error = 10014; return 0; }
    if (recv_len) { g_last_error = 10045; return 0; }
    RtSockOp *op = rt_sock_op_new(RT_SOP_ACCEPT, lfd, ov);
    if (!op) return 0;
    op->accept_fd = afd; op->abuf = buf + recv_len; op->alocal = local_len; op->aremote = remote_len;
    if (bytes) *bytes = 0;
    return rt_sock_op_start(op, bytes) == 0 ? 1u : 0u;
}

/* GetAcceptExSockaddrs: the two {length, sockaddr} blocks AcceptEx wrote. */
static void rt_wsa_get_accept_ex_sockaddrs(uint8_t *buf, uint32_t recv_len, uint32_t local_len, uint64_t *local, int32_t *llen, uint64_t *remote, int32_t *rlen) {
    if (!buf) return;
    uint32_t block = local_len;
    uint8_t *l = buf + recv_len, *r = buf + recv_len + block;
    if (local) *local = (uint64_t)(uintptr_t)(l + 4);
    if (llen) memcpy(llen, l, 4);
    if (remote) *remote = (uint64_t)(uintptr_t)(r + 4);
    if (rlen) memcpy(rlen, r, 4);
}

/* ConnectEx(s, name, namelen, send_buf, send_len, &sent, ov) on a bound socket.
   shortcut: sending data with the connection (send_len > 0) fails with WSAEOPNOTSUPP; send it
   with WSASend after the connect if an app needs it. */
static uint32_t rt_wsa_connect_ex(uint64_t s, const uint8_t *sa, int32_t len, const void *send_buf, uint32_t send_len, uint32_t *sent, uint64_t ov) {
    (void)send_buf;
    int fd = rt_sock_fd(s);
    if (fd < 0) return 0;
    if (!ov) { g_last_error = 10014; return 0; }
    if (send_len) { g_last_error = 10045; return 0; }
    struct sockaddr_storage hs;
    socklen_t hl = rt_sa_from_win(sa, len, &hs);
    if (!hl) return 0;
    int fl = fcntl(fd, F_GETFL);
    if (fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    int r;
    do r = connect(fd, (struct sockaddr*)&hs, hl); while (r != 0 && errno == EINTR);
    if (r != 0 && errno != EINPROGRESS) {
        int e = errno;
        if (fl >= 0) fcntl(fd, F_SETFL, fl);
        rt_wsa_fail(e);
        return 0;
    }
    if (sent) *sent = 0;
    RtSockOp *op = rt_sock_op_new(RT_SOP_CONNECT, fd, ov);
    if (!op) { if (fl >= 0) fcntl(fd, F_SETFL, fl); return 0; }
    return rt_sock_op_start(op, sent) == 0 ? 1u : 0u;
}

/* WSAGetOverlappedResult. With fWait it waits until a queued call completes. */
static uint32_t rt_wsa_overlapped_result(uint64_t s, uint8_t *ov, uint32_t *bytes, bool wait, uint32_t *flags) {
    if (rt_sock_fd(s) < 0) return 0;
    if (!ov || !bytes) { g_last_error = 10014; return 0; }
    uint64_t st = __atomic_load_n((uint64_t*)(void*)ov, __ATOMIC_ACQUIRE);
    if (st == 0x103u) {
        if (!wait) { g_last_error = 996; return 0; } /* WSA_IO_INCOMPLETE */
        pthread_mutex_lock(&g_sock_ops_mu);
        while ((st = __atomic_load_n((uint64_t*)(void*)ov, __ATOMIC_ACQUIRE)) == 0x103u) pthread_cond_wait(&g_sock_ops_cv, &g_sock_ops_mu);
        pthread_mutex_unlock(&g_sock_ops_mu);
    }
    uint64_t n = 0;
    memcpy(&n, ov + 8, 8);
    *bytes = (uint32_t)n;
    if (flags) *flags = 0;
    if (st != 0) { g_last_error = rt_sock_status_wsa((uint32_t)st); return 0; }
    g_last_error = 0;
    return 1;
}

static uint32_t rt_wsa_sendmsg(uint64_t s, const uint8_t *bufs, uint32_t count, uint32_t *sent, uint32_t flags, const uint8_t *to, int32_t tolen, uint64_t ov) {
    int fd = rt_sock_fd(s);
    if (fd < 0) return RT_SOCKET_ERROR;
    static _Thread_local struct iovec iov[1024];
    if (rt_wsa_iov(bufs, count, iov) < 0) return RT_SOCKET_ERROR;
    bool bad = false;
    int hf = rt_msg_flags_from_win(flags, &bad) | RT_SEND_FLAGS;
    if (bad) { g_last_error = 10045; return RT_SOCKET_ERROR; }
    struct sockaddr_storage hs; socklen_t hl = 0;
    if (to) { hl = rt_sa_from_win(to, tolen, &hs); if (!hl) return RT_SOCKET_ERROR; }
    if (ov) return rt_sock_ov_io(fd, true, bufs, count, sent, NULL, hf, NULL, NULL, to ? &hs : NULL, hl, ov);
    struct msghdr m; memset(&m, 0, sizeof(m));
    m.msg_iov = iov; m.msg_iovlen = (int)count;
    if (to) { m.msg_name = &hs; m.msg_namelen = hl; }
    ssize_t n;
    do n = sendmsg(fd, &m, hf); while (n < 0 && errno == EINTR);
    if (n < 0) { int e = errno; if (e == EAGAIN || e == EWOULDBLOCK) rt_es_rearm(fd, 2u); return rt_wsa_fail_io(fd, e); }
    if (sent) *sent = (uint32_t)n;
    return 0;
}

static uint32_t rt_wsa_recvmsg(uint64_t s, const uint8_t *bufs, uint32_t count, uint32_t *got, uint32_t *flags, uint8_t *from, int32_t *fromlen, uint64_t ov) {
    int fd = rt_sock_fd(s);
    if (fd < 0) return RT_SOCKET_ERROR;
    static _Thread_local struct iovec iov[1024];
    if (rt_wsa_iov(bufs, count, iov) < 0) return RT_SOCKET_ERROR;
    bool bad = false;
    uint32_t wf = flags ? *flags : 0;
    int hf = rt_msg_flags_from_win(wf, &bad);
    if (bad) { g_last_error = 10045; return RT_SOCKET_ERROR; }
    if (ov) return rt_sock_ov_io(fd, false, bufs, count, got, flags, hf, from, fromlen, NULL, 0, ov);
    struct sockaddr_storage hs;
    struct msghdr m; memset(&m, 0, sizeof(m));
    m.msg_iov = iov; m.msg_iovlen = (int)count;
    if (from) { m.msg_name = &hs; m.msg_namelen = sizeof(hs); }
    ssize_t n;
    do n = recvmsg(fd, &m, hf); while (n < 0 && errno == EINTR);
    int e = errno;
    rt_es_rearm(fd, (wf & 1u) ? 4u : 1u);
    if (n < 0) return rt_wsa_fail_io(fd, e);
    if (from && m.msg_namelen > 0 && !rt_sa_to_win((struct sockaddr*)&hs, from, fromlen)) return RT_SOCKET_ERROR;
    if (got) *got = (uint32_t)n;
    if (flags) *flags = 0;
    if (m.msg_flags & MSG_TRUNC) { g_last_error = 10040; return RT_SOCKET_ERROR; } /* WSAEMSGSIZE */
    return 0;
}

static uint32_t rt_wsa_shutdown(uint64_t s, int32_t how) {
    int fd = rt_sock_fd(s);
    if (fd < 0) return RT_SOCKET_ERROR;
    int h = how == 0 ? SHUT_RD : how == 1 ? SHUT_WR : how == 2 ? SHUT_RDWR : -1;
    if (h < 0) { g_last_error = 10022; return RT_SOCKET_ERROR; }
    if (shutdown(fd, h) != 0) return rt_wsa_fail(errno);
    return 0;
}

static uint32_t rt_wsa_name(uint64_t s, uint8_t *addr, int32_t *len, bool peer) {
    int fd = rt_sock_fd(s);
    if (fd < 0) return RT_SOCKET_ERROR;
    if (!addr || !len) { g_last_error = 10014; return RT_SOCKET_ERROR; }
    struct sockaddr_storage hs; socklen_t hl = sizeof(hs);
    if ((peer ? getpeername(fd, (struct sockaddr*)&hs, &hl) : getsockname(fd, (struct sockaddr*)&hs, &hl)) != 0) {
        if (!peer && errno == EINVAL) { g_last_error = 10022; return RT_SOCKET_ERROR; }
        return rt_wsa_fail(errno);
    }
    if (!peer && hs.ss_family == AF_INET) {
        /* An unbound socket has no name on Windows (WSAEINVAL); POSIX reports 0.0.0.0:0. */
        const struct sockaddr_in *si = (const struct sockaddr_in*)&hs;
        if (si->sin_port == 0 && si->sin_addr.s_addr == 0) { g_last_error = 10022; return RT_SOCKET_ERROR; }
    }
    return rt_sa_to_win((struct sockaddr*)&hs, addr, len) ? 0 : RT_SOCKET_ERROR;
}

/* --- Socket options --- */
enum { RT_OPT_INT, RT_OPT_LINGER, RT_OPT_TIMEO, RT_OPT_DONTLINGER, RT_OPT_ACCEPT, RT_OPT_ERROR, RT_OPT_EXCLUSIVE, RT_OPT_UCHAR, RT_OPT_RAW /* the layouts match */, RT_OPT_LISTENING };

static bool rt_sockopt_map(int32_t wl, int32_t wo, int *lvl, int *opt, int *kind) {
    *kind = RT_OPT_INT;
    if (wl == 0xFFFF) {
        *lvl = SOL_SOCKET;
        switch ((uint32_t)wo) {
        case 0x1: *opt = SO_DEBUG; return true;
        case 0x2: *opt = SO_ACCEPTCONN; *kind = RT_OPT_LISTENING; return true;
        case 0x4: *opt = SO_REUSEADDR; return true;
        case 0x8: *opt = SO_KEEPALIVE; return true;
        case 0x10: *opt = SO_DONTROUTE; return true;
        case 0x20: *opt = SO_BROADCAST; return true;
        case 0x80: *opt = SO_LINGER; *kind = RT_OPT_LINGER; return true;
        case 0x100: *opt = SO_OOBINLINE; return true;
        case 0x1001: *opt = SO_SNDBUF; return true;
        case 0x1002: *opt = SO_RCVBUF; return true;
        case 0x1003: *opt = SO_SNDLOWAT; return true;
        case 0x1004: *opt = SO_RCVLOWAT; return true;
        case 0x1005: *opt = SO_SNDTIMEO; *kind = RT_OPT_TIMEO; return true;
        case 0x1006: *opt = SO_RCVTIMEO; *kind = RT_OPT_TIMEO; return true;
        case 0x1007: *opt = SO_ERROR; *kind = RT_OPT_ERROR; return true;
        case 0x1008: *opt = SO_TYPE; return true;
        case 0xFFFFFF7Fu: *opt = SO_LINGER; *kind = RT_OPT_DONTLINGER; return true;
        case 0xFFFFFFFBu: *opt = SO_REUSEADDR; *kind = RT_OPT_EXCLUSIVE; return true;
        case 0x700B: case 0x7010: *opt = 0; *kind = RT_OPT_ACCEPT; return true; /* UPDATE_ACCEPT/CONNECT_CONTEXT */
        default: return false;
        }
    }
    if (wl == 6) { /* IPPROTO_TCP */
        *lvl = IPPROTO_TCP;
        switch (wo) {
        case 1: *opt = TCP_NODELAY; return true;
#ifdef TCP_KEEPIDLE
        case 3: *opt = TCP_KEEPIDLE; return true;
#elif defined(TCP_KEEPALIVE)
        case 3: *opt = TCP_KEEPALIVE; return true;
#endif
#ifdef TCP_KEEPCNT
        case 16: *opt = TCP_KEEPCNT; return true;
#endif
#ifdef TCP_KEEPINTVL
        case 17: *opt = TCP_KEEPINTVL; return true;
#endif
        default: return false;
        }
    }
    if (wl == 0) { /* IPPROTO_IP */
        *lvl = IPPROTO_IP;
        switch (wo) {
        case 3: *opt = IP_TOS; return true;
        case 4: *opt = IP_TTL; return true;
        case 9: *opt = IP_MULTICAST_IF; *kind = RT_OPT_RAW; return true;
#ifdef __APPLE__
        case 10: *opt = IP_MULTICAST_TTL; *kind = RT_OPT_UCHAR; return true;
        case 11: *opt = IP_MULTICAST_LOOP; *kind = RT_OPT_UCHAR; return true;
#else
        case 10: *opt = IP_MULTICAST_TTL; return true;
        case 11: *opt = IP_MULTICAST_LOOP; return true;
#endif
        case 12: *opt = IP_ADD_MEMBERSHIP; *kind = RT_OPT_RAW; return true;
        case 13: *opt = IP_DROP_MEMBERSHIP; *kind = RT_OPT_RAW; return true;
        default: return false;
        }
    }
    if (wl == 41) { /* IPPROTO_IPV6 */
        *lvl = IPPROTO_IPV6;
        switch (wo) {
        case 27: *opt = IPV6_V6ONLY; return true;
        case 4: *opt = IPV6_UNICAST_HOPS; return true;
        case 9: *opt = IPV6_MULTICAST_IF; return true;
        case 10: *opt = IPV6_MULTICAST_HOPS; return true;
        case 11: *opt = IPV6_MULTICAST_LOOP; return true;
        case 12: *opt = IPV6_JOIN_GROUP; *kind = RT_OPT_RAW; return true;
        case 13: *opt = IPV6_LEAVE_GROUP; *kind = RT_OPT_RAW; return true;
        default: return false;
        }
    }
    return false;
}

/* Windows BOOL and DWORD options take 4 bytes, though one byte is accepted for BOOLs. */
static int32_t rt_opt_int(const uint8_t *v, int32_t len) {
    if (len >= 4) { int32_t x; memcpy(&x, v, 4); return x; }
    return len >= 1 ? (int32_t)v[0] : 0;
}

static uint32_t rt_wsa_setsockopt(uint64_t s, int32_t wl, int32_t wo, const uint8_t *val, int32_t len) {
    int fd = rt_sock_fd(s);
    if (fd < 0) return RT_SOCKET_ERROR;
    int lvl, opt, kind;
    if (!rt_sockopt_map(wl, wo, &lvl, &opt, &kind)) { g_last_error = 10042; return RT_SOCKET_ERROR; }
    if (kind == RT_OPT_ACCEPT) return 0;
    if (!val || len < 1) { g_last_error = 10014; return RT_SOCKET_ERROR; }
    int r;
    if (kind == RT_OPT_LINGER || kind == RT_OPT_DONTLINGER) {
        struct linger lg;
        if (kind == RT_OPT_LINGER) {
            if (len < 4) { g_last_error = 10014; return RT_SOCKET_ERROR; }
            uint16_t on, secs; memcpy(&on, val, 2); memcpy(&secs, val + 2, 2);
            lg.l_onoff = on != 0; lg.l_linger = secs;
        } else {
            lg.l_onoff = rt_opt_int(val, len) == 0; lg.l_linger = 0;
        }
        r = setsockopt(fd, SOL_SOCKET, SO_LINGER, &lg, sizeof(lg));
    } else if (kind == RT_OPT_TIMEO) {
        uint32_t ms = (uint32_t)rt_opt_int(val, len);
        struct timeval tv = { (time_t)(ms / 1000u), (suseconds_t)((ms % 1000u) * 1000u) };
        r = setsockopt(fd, lvl, opt, &tv, sizeof(tv));
    } else if (kind == RT_OPT_EXCLUSIVE) {
        /* Without SO_REUSEADDR, binds are already exclusive here. */
        int x = rt_opt_int(val, len) ? 0 : 1;
        if (x) return 0;
        r = setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &x, sizeof(x));
    } else if (kind == RT_OPT_UCHAR) {
        unsigned char x = (unsigned char)rt_opt_int(val, len);
        r = setsockopt(fd, lvl, opt, &x, sizeof(x));
    } else if (kind == RT_OPT_RAW) {
        r = setsockopt(fd, lvl, opt, val, (socklen_t)len); /* struct layouts match */
    } else if (kind == RT_OPT_ERROR) {
        g_last_error = 10042; return RT_SOCKET_ERROR;
    } else {
        int x = rt_opt_int(val, len);
        r = setsockopt(fd, lvl, opt, &x, sizeof(x));
    }
    if (r != 0) return rt_wsa_fail(errno);
    return 0;
}

static uint32_t rt_wsa_getsockopt(uint64_t s, int32_t wl, int32_t wo, uint8_t *val, int32_t *len) {
    int fd = rt_sock_fd(s);
    if (fd < 0) return RT_SOCKET_ERROR;
    int lvl, opt, kind;
    if (!rt_sockopt_map(wl, wo, &lvl, &opt, &kind) || kind == RT_OPT_ACCEPT) { g_last_error = 10042; return RT_SOCKET_ERROR; }
    if (!val || !len) { g_last_error = 10014; return RT_SOCKET_ERROR; }
    if (kind == RT_OPT_LINGER || kind == RT_OPT_DONTLINGER) {
        struct linger lg; socklen_t l = sizeof(lg);
        if (getsockopt(fd, SOL_SOCKET, SO_LINGER, &lg, &l) != 0) return rt_wsa_fail(errno);
        if (kind == RT_OPT_LINGER) {
            if (*len < 4) { g_last_error = 10014; return RT_SOCKET_ERROR; }
            uint16_t on = lg.l_onoff ? 1 : 0, secs = (uint16_t)lg.l_linger;
            memcpy(val, &on, 2); memcpy(val + 2, &secs, 2); *len = 4;
            return 0;
        }
        int32_t x = lg.l_onoff ? 0 : 1;
        if (*len < 4) { g_last_error = 10014; return RT_SOCKET_ERROR; }
        memcpy(val, &x, 4); *len = 4;
        return 0;
    }
    int32_t out = 0;
    if (kind == RT_OPT_TIMEO) {
        struct timeval tv; socklen_t l = sizeof(tv);
        if (getsockopt(fd, lvl, opt, &tv, &l) != 0) return rt_wsa_fail(errno);
        out = (int32_t)(tv.tv_sec * 1000 + tv.tv_usec / 1000);
    } else if (kind == RT_OPT_ERROR) {
        if (fd < RT_NET_MAX_FD && g_net_saved_err[fd]) { out = (int32_t)g_net_saved_err[fd]; g_net_saved_err[fd] = 0; }
        else { int e = 0; socklen_t l = sizeof(e); if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &l) != 0) return rt_wsa_fail(errno); out = (int32_t)rt_wsa_errno(e); }
    } else if (kind == RT_OPT_LISTENING) {
        int acc = 0;
        if (!rt_net_listening(fd, &acc)) return rt_wsa_fail(errno);
        out = acc;
    } else if (kind == RT_OPT_EXCLUSIVE) {
        int x = 0; socklen_t l = sizeof(x);
        getsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &x, &l);
        out = x ? 0 : 1;
    } else if (kind == RT_OPT_UCHAR) {
        unsigned char x = 0; socklen_t l = sizeof(x);
        if (getsockopt(fd, lvl, opt, &x, &l) != 0) return rt_wsa_fail(errno);
        out = x;
    } else if (kind == RT_OPT_RAW) {
        socklen_t l = (socklen_t)*len;
        if (getsockopt(fd, lvl, opt, val, &l) != 0) return rt_wsa_fail(errno);
        *len = (int32_t)l;
        return 0;
    } else {
        int x = 0; socklen_t l = sizeof(x);
        if (getsockopt(fd, lvl, opt, &x, &l) != 0) return rt_wsa_fail(errno);
        out = (lvl == SOL_SOCKET && opt == SO_TYPE) ? x : ((lvl == SOL_SOCKET && opt != SO_SNDBUF && opt != SO_RCVBUF && opt != SO_SNDLOWAT && opt != SO_RCVLOWAT) ? (x != 0) : x);
    }
    if (*len < 4) {
        if (*len >= 1) { val[0] = (uint8_t)out; *len = 1; return 0; } /* BOOL options read as one byte */
        g_last_error = 10014; return RT_SOCKET_ERROR;
    }
    memcpy(val, &out, 4); *len = 4;
    return 0;
}

static uint32_t rt_wsa_ioctl_simple(uint64_t s, uint32_t cmd, uint32_t *arg) {
    int fd = rt_sock_fd(s);
    if (fd < 0) return RT_SOCKET_ERROR;
    if (!arg) { g_last_error = 10014; return RT_SOCKET_ERROR; }
    if (cmd == 0x8004667Eu) { /* FIONBIO */
        bool registered = false;
        pthread_mutex_lock(&g_es_mu);
        if (fd < RT_NET_MAX_FD) registered = g_es[fd].used;
        pthread_mutex_unlock(&g_es_mu);
        if (registered && *arg == 0) { g_last_error = 10022; return RT_SOCKET_ERROR; } /* event-selected sockets stay non-blocking */
        int fl = fcntl(fd, F_GETFL);
        if (fl < 0 || fcntl(fd, F_SETFL, *arg ? (fl | O_NONBLOCK) : (fl & ~O_NONBLOCK)) != 0) return rt_wsa_fail(errno);
        return 0;
    }
    if (cmd == 0x4004667Fu) { /* FIONREAD */
        int n = 0;
        if (ioctl(fd, FIONREAD, &n) != 0) return rt_wsa_fail(errno);
        *arg = (uint32_t)n;
        return 0;
    }
    if (cmd == 0x40047307u) { /* SIOCATMARK: TRUE when no out-of-band data waits */
        int m = sockatmark(fd);
        if (m < 0) return rt_wsa_fail(errno);
        *arg = m ? 0u : 1u;
        return 0;
    }
    g_last_error = 10022;
    return RT_SOCKET_ERROR;
}

/* The call sentinel of the lowering named `name`, for extension function pointers: 0 when the
   program has no such lowering (its image never names the function). */
static uint64_t rt_net_api_address(const char *name) {
#ifdef RT_HAVE_API_NAMES
    for (size_t i = 0; g_api_name_table[i].name != NULL; i++)
        if (strcmp(g_api_name_table[i].name, name) == 0) return (uint64_t)(uintptr_t)&g_api_sentinels[g_api_name_table[i].idx];
#else
    (void)name;
#endif
    return 0;
}

static uint32_t rt_wsa_ioctl(uint64_t s, uint32_t code, const uint8_t *in, uint32_t in_len, uint8_t *out, uint32_t out_len, uint32_t *ret) {
    int fd = rt_sock_fd(s);
    if (fd < 0) return RT_SOCKET_ERROR;
    if (ret) *ret = 0;
    if (code == 0x98000004u) { /* SIO_KEEPALIVE_VALS: { u_long onoff, time_ms, interval_ms } */
        if (!in || in_len < 12) { g_last_error = 10014; return RT_SOCKET_ERROR; }
        uint32_t on, t, iv; memcpy(&on, in, 4); memcpy(&t, in + 4, 4); memcpy(&iv, in + 8, 4);
        int x = on ? 1 : 0;
        if (setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &x, sizeof(x)) != 0) return rt_wsa_fail(errno);
        if (on) {
            int idle = (int)((t + 999u) / 1000u), intvl = (int)((iv + 999u) / 1000u);
            if (idle < 1) idle = 1;
            if (intvl < 1) intvl = 1;
#ifdef TCP_KEEPIDLE
            setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
#elif defined(TCP_KEEPALIVE)
            setsockopt(fd, IPPROTO_TCP, TCP_KEEPALIVE, &idle, sizeof(idle));
#endif
#ifdef TCP_KEEPINTVL
            setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof(intvl));
#endif
        }
        return 0;
    }
    if (code == 0x8004667Eu || code == 0x4004667Fu || code == 0x40047307u) {
        uint32_t v = 0;
        if (code == 0x8004667Eu) { if (!in || in_len < 4) { g_last_error = 10014; return RT_SOCKET_ERROR; } memcpy(&v, in, 4); }
        if (rt_wsa_ioctl_simple(s, code, &v) != 0) return RT_SOCKET_ERROR;
        if (code != 0x8004667Eu) {
            if (!out || out_len < 4) { g_last_error = 10014; return RT_SOCKET_ERROR; }
            memcpy(out, &v, 4);
            if (ret) *ret = 4;
        }
        return 0;
    }
    if (code == 0xC8000006u) { /* SIO_GET_EXTENSION_FUNCTION_POINTER: a GUID in, a pointer out */
        static const struct { uint8_t guid[16]; const char *name; } ext[] = {
            { { 0xf1, 0x7d, 0x36, 0xb5, 0xac, 0xcb, 0xcf, 0x11, 0x95, 0xca, 0x00, 0x80, 0x5f, 0x48, 0xa1, 0x92 }, "AcceptEx" },
            { { 0xf2, 0x7d, 0x36, 0xb5, 0xac, 0xcb, 0xcf, 0x11, 0x95, 0xca, 0x00, 0x80, 0x5f, 0x48, 0xa1, 0x92 }, "GetAcceptExSockaddrs" },
            { { 0xb9, 0x07, 0xa2, 0x25, 0xf3, 0xdd, 0x60, 0x46, 0x8e, 0xe9, 0x76, 0xe5, 0x8c, 0x74, 0x06, 0x3e }, "ConnectEx" },
        };
        if (!in || in_len < 16 || !out || out_len < 8) { g_last_error = 10014; return RT_SOCKET_ERROR; }
        for (size_t i = 0; i < sizeof(ext) / sizeof(ext[0]); i++) {
            if (memcmp(in, ext[i].guid, 16) != 0) continue;
            uint64_t fn = rt_net_api_address(ext[i].name);
            if (!fn) break;
            memcpy(out, &fn, 8);
            if (ret) *ret = 8;
            return 0;
        }
        g_last_error = 10022; /* WSAEINVAL: an extension this provider doesn't have */
        return RT_SOCKET_ERROR;
    }
    /* Interface lists and the rest. */
    g_last_error = 10045; /* WSAEOPNOTSUPP */
    return RT_SOCKET_ERROR;
}

/* --- select and WSAPoll --- */
static uint32_t rt_wsa_select(uint8_t *sets[3], const int32_t *tv) {
    struct pollfd pf[192];
    uint64_t socks[192];
    uint8_t in_set[192];
    int n = 0;
    for (int k = 0; k < 3; k++) {
        if (!sets[k]) continue;
        uint32_t cnt = 0; memcpy(&cnt, sets[k], 4);
        if (cnt > 64) cnt = 64;
        for (uint32_t i = 0; i < cnt; i++) {
            uint64_t s = 0; memcpy(&s, sets[k] + 8 + 8 * i, 8);
            int fd = rt_sock_fd(s);
            if (fd < 0) return RT_SOCKET_ERROR;
            int j = 0;
            while (j < n && pf[j].fd != fd) j++;
            if (j == n) { pf[n].fd = fd; pf[n].events = 0; pf[n].revents = 0; socks[n] = s; in_set[n] = 0; n++; }
            in_set[j] |= (uint8_t)(1u << k);
            bool connecting = fd < RT_NET_MAX_FD && g_net_connecting[fd];
            if (k == 0) pf[j].events |= POLLIN;
            if (k == 1 || (k == 2 && connecting)) pf[j].events |= POLLOUT;
            if (k == 2) pf[j].events |= POLLPRI;
        }
    }
    if (n == 0) { g_last_error = 10022; return RT_SOCKET_ERROR; } /* WSAEINVAL: nothing to wait for */
    int ms = -1;
    if (tv) {
        int64_t t = (int64_t)tv[0] * 1000 + ((int64_t)tv[1] + 999) / 1000;
        ms = t < 0 ? 0 : (t > 0x7FFFFFFF ? 0x7FFFFFFF : (int)t);
    }
    uint64_t deadline = ms < 0 ? UINT64_MAX : rt_monotonic_ns() + (uint64_t)ms * 1000000ULL;
    int r;
    for (;;) {
        int wait = ms;
        if (ms >= 0) { uint64_t now = rt_monotonic_ns(); wait = now >= deadline ? 0 : (int)((deadline - now + 999999ULL) / 1000000ULL); }
        r = poll(pf, (nfds_t)n, wait);
        if (r >= 0 || errno != EINTR) break;
    }
    if (r < 0) return rt_wsa_fail(errno);
    uint8_t got[192];
    for (int j = 0; j < n; j++) {
        got[j] = 0;
        short rv = pf[j].revents;
        if (rv & POLLNVAL) { g_last_error = 10038; return RT_SOCKET_ERROR; }
        int fd = pf[j].fd;
        bool failed_connect = false;
        if (fd < RT_NET_MAX_FD && g_net_connecting[fd] && (rv & (POLLOUT | POLLERR | POLLHUP))) {
            int so = 0; socklen_t sl = sizeof(so);
            getsockopt(fd, SOL_SOCKET, SO_ERROR, &so, &sl);
            g_net_connecting[fd] = 0;
            if (so) { g_net_saved_err[fd] = rt_wsa_errno(so); failed_connect = true; }
        }
        if (fd < RT_NET_MAX_FD && g_net_saved_err[fd]) failed_connect = true;
        if ((in_set[j] & 1u) && !failed_connect && (rv & (POLLIN | POLLHUP | POLLERR))) got[j] |= 1u;
        if ((in_set[j] & 2u) && !failed_connect && !(fd < RT_NET_MAX_FD && g_net_connecting[fd]) && (rv & (POLLOUT | POLLERR))) got[j] |= 2u;
        /* A failed non-blocking connect is reported in exceptfds, not writefds. */
        if ((in_set[j] & 4u) && ((rv & POLLPRI) || failed_connect)) got[j] |= 4u;
    }
    uint32_t total = 0;
    for (int k = 0; k < 3; k++) {
        if (!sets[k]) continue;
        uint32_t cnt = 0;
        for (int j = 0; j < n; j++) {
            if (got[j] & (1u << k)) { memcpy(sets[k] + 8 + 8 * cnt, &socks[j], 8); cnt++; }
        }
        memcpy(sets[k], &cnt, 4);
        total += cnt;
    }
    return total;
}

static uint32_t rt_wsa_fd_isset(uint64_t s, const uint8_t *set) {
    if (!set) return 0;
    uint32_t cnt = 0; memcpy(&cnt, set, 4);
    if (cnt > 64) cnt = 64;
    for (uint32_t i = 0; i < cnt; i++) { uint64_t v; memcpy(&v, set + 8 + 8 * i, 8); if (v == s) return 1; }
    return 0;
}

/* WSAPOLLFD: { SOCKET fd; SHORT events; SHORT revents } (16 bytes). */
static uint32_t rt_wsa_poll(uint8_t *fds, uint32_t n, int32_t timeout) {
    if (!fds || n == 0 || n > 1024) { g_last_error = 10022; return RT_SOCKET_ERROR; }
    static _Thread_local struct pollfd pf[1024];
    for (uint32_t i = 0; i < n; i++) {
        uint64_t s; int16_t ev;
        memcpy(&s, fds + 16 * i, 8); memcpy(&ev, fds + 16 * i + 8, 2);
        int fd = rt_handle_to_fd(s);
        pf[i].fd = fd; pf[i].revents = 0; pf[i].events = 0;
        if (ev & 0x0300) pf[i].events |= POLLIN;
        if (ev & 0x0400) pf[i].events |= POLLPRI;
        if (ev & 0x0030) pf[i].events |= POLLOUT;
    }
    int r;
    do r = poll(pf, n, timeout < 0 ? -1 : timeout); while (r < 0 && errno == EINTR);
    if (r < 0) return rt_wsa_fail(errno);
    uint32_t count = 0;
    for (uint32_t i = 0; i < n; i++) {
        int16_t ev; memcpy(&ev, fds + 16 * i + 8, 2);
        int16_t out = 0;
        short rv = pf[i].revents;
        if (pf[i].fd < 0) rv = POLLNVAL;
        if (rv & POLLIN) out |= (int16_t)((ev & 0x0300) ? (ev & 0x0300) : 0x0100);
        if (rv & POLLPRI) out |= 0x0400;
        if (rv & POLLOUT) out |= (int16_t)((ev & 0x0030) ? (ev & 0x0030) : 0x0010);
        if (rv & POLLERR) out |= 0x0001;
        if (rv & POLLHUP) out |= 0x0002;
        if (rv & POLLNVAL) out |= 0x0004;
        memcpy(fds + 16 * i + 10, &out, 2);
        if (out) count++;
    }
    return count;
}

/* --- Name resolution --- */
static uint32_t rt_eai_to_wsa(int e) {
    switch (e) {
    case 0: return 0;
    case EAI_AGAIN: return 11002;
    case EAI_BADFLAGS: return 10022;
    case EAI_FAIL: return 11003;
    case EAI_FAMILY: return 10047;
    case EAI_MEMORY: return 8;
    case EAI_NONAME: return 11001;
#if defined(EAI_NODATA) && EAI_NODATA != EAI_NONAME
    case EAI_NODATA: return 11001;
#endif
#if defined(EAI_ADDRFAMILY)
    case EAI_ADDRFAMILY: return 11001;
#endif
    case EAI_SERVICE: return 10109;
    case EAI_SOCKTYPE: return 10044;
    case EAI_SYSTEM: return rt_wsa_errno(errno);
    default: return 11003;
    }
}

static int rt_ai_flags_from_win(int32_t f) {
    int h = 0;
    if (f & 0x1) h |= AI_PASSIVE;
    if (f & 0x2) h |= AI_CANONNAME;
    if (f & 0x4) h |= AI_NUMERICHOST;
    if (f & 0x8) h |= AI_NUMERICSERV;
    if (f & 0x100) h |= AI_ALL;
    if (f & 0x400) h |= AI_ADDRCONFIG;
    if (f & 0x800) h |= AI_V4MAPPED;
    return h;
}

/* addrinfo(W): ai_flags@0 ai_family@4 ai_socktype@8 ai_protocol@12 ai_addrlen@16 (size_t)
   ai_canonname@24 ai_addr@32 ai_next@40; each node is one allocation with its address and name.
   x86 guests have 4-byte size_t and pointers: ai_addrlen@16 ai_canonname@20 ai_addr@24
   ai_next@28, the pointers as guest addresses. */
#ifdef RT_ARCH_X86
#define RT_AI_HDR 32u
#define RT_AI_CANON 20u
#define RT_AI_ADDR 24u
#define RT_AI_NEXT 28u
#define RT_AI_PUTP(dst, p) do { uint32_t _g = rt_x86_va_of((const void *)(uintptr_t)(p)); memcpy((dst), &_g, 4); } while (0)
#define RT_AI_PUTSZ(dst, n) do { uint32_t _n = (uint32_t)(n); memcpy((dst), &_n, 4); } while (0)
static uint64_t rt_ai_getp(const uint8_t *src) { uint32_t g; memcpy(&g, src, 4); return (uint64_t)(uintptr_t)rt_x86_host(g); }
#else
#define RT_AI_HDR 48u
#define RT_AI_CANON 24u
#define RT_AI_ADDR 32u
#define RT_AI_NEXT 40u
#define RT_AI_PUTP(dst, p) do { uint64_t _p = (uint64_t)(p); memcpy((dst), &_p, 8); } while (0)
#define RT_AI_PUTSZ(dst, n) do { uint64_t _n = (uint64_t)(n); memcpy((dst), &_n, 8); } while (0)
static uint64_t rt_ai_getp(const uint8_t *src) { uint64_t p; memcpy(&p, src, 8); return p; }
#endif
static uint32_t rt_wsa_getaddrinfo(const char *node, const char *serv, const uint8_t *hints, uint64_t *res, bool wide) {
    if (!res) { g_last_error = 10022; return 10022; }
    *res = 0;
    if (!node && !serv) { g_last_error = 11001; return 11001; }
    struct addrinfo h, *out = NULL;
    memset(&h, 0, sizeof(h));
    if (hints) {
        int32_t f, fam, st, pr;
        memcpy(&f, hints, 4); memcpy(&fam, hints + 4, 4); memcpy(&st, hints + 8, 4); memcpy(&pr, hints + 12, 4);
        int haf = rt_af_from_win(fam);
        if (haf < 0 || haf == AF_UNIX) { g_last_error = 10047; return 10047; }
        h.ai_flags = rt_ai_flags_from_win(f);
        h.ai_family = haf; h.ai_socktype = st; h.ai_protocol = pr;
    }
    int e = getaddrinfo(node, serv, hints ? &h : NULL, &out);
    if (e) { uint32_t w = rt_eai_to_wsa(e); g_last_error = w; return w; }
    uint64_t first = 0;
    uint8_t *prev = NULL;
    for (struct addrinfo *a = out; a; a = a->ai_next) {
        if (a->ai_family != AF_INET && a->ai_family != AF_INET6) continue;
        size_t clen = a->ai_canonname ? strlen(a->ai_canonname) + 1 : 0;
        uint8_t *nd = (uint8_t*)calloc(1, RT_AI_HDR + 32 + clen * (wide ? 2 : 1));
        if (!nd) break;
        int32_t f = 0, fam = rt_af_to_win(a->ai_family), st = a->ai_socktype, pr = a->ai_protocol;
        memcpy(nd, &f, 4); memcpy(nd + 4, &fam, 4); memcpy(nd + 8, &st, 4); memcpy(nd + 12, &pr, 4);
        int32_t al = 32;
        rt_sa_to_win(a->ai_addr, nd + RT_AI_HDR, &al);
        RT_AI_PUTSZ(nd + 16, al);
        RT_AI_PUTP(nd + RT_AI_ADDR, (uintptr_t)(nd + RT_AI_HDR));
        if (clen) {
            uint8_t *cn = nd + RT_AI_HDR + 32;
            if (wide) rt_utf8_to_utf16_n(a->ai_canonname, -1, (uint16_t*)(void*)cn, clen);
            else memcpy(cn, a->ai_canonname, clen);
            RT_AI_PUTP(nd + RT_AI_CANON, (uintptr_t)cn);
        }
        if (prev) RT_AI_PUTP(prev + RT_AI_NEXT, (uintptr_t)nd); else first = (uint64_t)(uintptr_t)nd;
        prev = nd;
    }
    freeaddrinfo(out);
    if (!first) { g_last_error = 11001; return 11001; }
    *res = first;
    g_last_error = 0;
    return 0;
}

static void rt_wsa_freeaddrinfo(uint64_t p) {
    while (p) {
        uint64_t next = rt_ai_getp((const uint8_t *)(uintptr_t)(p + RT_AI_NEXT));
        free((void*)(uintptr_t)p);
        p = next;
    }
}

static uint32_t rt_wsa_getnameinfo(const uint8_t *sa, int32_t salen, char *host, uint32_t hostlen, char *serv, uint32_t servlen, int32_t flags) {
    struct sockaddr_storage hs;
    socklen_t hl = rt_sa_from_win(sa, salen, &hs);
    if (!hl) { uint32_t e = g_last_error == 10047 ? 10047u : 10014u; g_last_error = e; return e; }
    int f = 0;
    if (flags & 0x1) f |= NI_NOFQDN;
    if (flags & 0x2) f |= NI_NUMERICHOST;
    if (flags & 0x4) f |= NI_NAMEREQD;
    if (flags & 0x8) f |= NI_NUMERICSERV;
    if (flags & 0x10) f |= NI_DGRAM;
    int e = getnameinfo((struct sockaddr*)&hs, hl, host, host ? hostlen : 0, serv, serv ? servlen : 0, f);
    if (e) { uint32_t w = (e == EAI_OVERFLOW) ? 10014u : rt_eai_to_wsa(e); g_last_error = w; return w; }
    return 0;
}

/* Win64 hostent: h_name@0 h_aliases@8 h_addrtype(short)@16 h_length(short)@18 h_addr_list@24. */
typedef struct {
    uint8_t ent[32];
    char name[256];
    uint64_t aliases[1];
    uint64_t addr_ptrs[17];
    uint8_t addrs[16][4];
} RtHostEnt;
static _Thread_local RtHostEnt g_hostent;

static uint64_t rt_hostent_fill(const char *name, const uint8_t (*addrs)[4], int n) {
#ifdef RT_ARCH_X86
    /* x86 hostent: h_name@0 h_aliases@4 h_addrtype@8 h_length@10 h_addr_list@12, in a per-thread
       arena block: the 16-byte struct, the name, the empty alias list, 17 address pointers and
       the addresses. */
    static _Thread_local uint32_t buf, cap;
    uint32_t va = rt_x86_tls_buf(&buf, &cap, 16u + 256u + 4u + 68u + 64u);
    uint8_t *g = g_x86_mem + va;
    memset(g, 0, 16u + 256u + 4u + 68u + 64u);
    uint32_t name_va = va + 16u, alias_va = va + 272u, list_va = va + 276u, addr_va = va + 344u;
    snprintf((char *)(g + 16), 256, "%s", name);
    for (int i = 0; i < n && i < 16; i++) { memcpy(g + 344 + 4 * i, addrs[i], 4); wr32_x86(list_va + 4u * (uint32_t)i, addr_va + 4u * (uint32_t)i); }
    int16_t ty = 2, len = 4;
    wr32_x86(va, name_va); wr32_x86(va + 4u, alias_va); memcpy(g + 8, &ty, 2); memcpy(g + 10, &len, 2); wr32_x86(va + 12u, list_va);
    return (uint64_t)(uintptr_t)g;
#else
    RtHostEnt *h = &g_hostent;
    memset(h, 0, sizeof(*h));
    snprintf(h->name, sizeof(h->name), "%s", name);
    for (int i = 0; i < n && i < 16; i++) { memcpy(h->addrs[i], addrs[i], 4); h->addr_ptrs[i] = (uint64_t)(uintptr_t)h->addrs[i]; }
    uint64_t np = (uint64_t)(uintptr_t)h->name, alp = (uint64_t)(uintptr_t)h->aliases, adp = (uint64_t)(uintptr_t)h->addr_ptrs;
    int16_t ty = 2, len = 4;
    memcpy(h->ent, &np, 8); memcpy(h->ent + 8, &alp, 8); memcpy(h->ent + 16, &ty, 2); memcpy(h->ent + 18, &len, 2); memcpy(h->ent + 24, &adp, 8);
    return (uint64_t)(uintptr_t)h->ent;
#endif
}

static uint64_t rt_wsa_gethostbyname(const char *name) {
    char self[256];
    if (!name || !*name) { if (gethostname(self, sizeof(self)) != 0) { g_last_error = 11001; return 0; } self[255] = 0; name = self; }
    struct addrinfo h, *out = NULL;
    memset(&h, 0, sizeof(h));
    h.ai_family = AF_INET; h.ai_socktype = SOCK_STREAM; h.ai_flags = AI_CANONNAME;
    int e = getaddrinfo(name, NULL, &h, &out);
    if (e) { g_last_error = rt_eai_to_wsa(e); return 0; }
    uint8_t addrs[16][4]; int n = 0;
    for (struct addrinfo *a = out; a && n < 16; a = a->ai_next) {
        if (a->ai_family != AF_INET) continue;
        memcpy(addrs[n++], &((struct sockaddr_in*)a->ai_addr)->sin_addr, 4);
    }
    char cname[256];
    snprintf(cname, sizeof(cname), "%s", (out && out->ai_canonname) ? out->ai_canonname : name);
    freeaddrinfo(out);
    if (!n) { g_last_error = 11004; return 0; } /* WSANO_DATA */
    return rt_hostent_fill(cname, (const uint8_t (*)[4])addrs, n);
}

static uint64_t rt_wsa_gethostbyaddr(const uint8_t *addr, int32_t len, int32_t type) {
    if (!addr) { g_last_error = 10014; return 0; }
    if (type != 2 || len != 4) { g_last_error = 10047; return 0; }
    struct sockaddr_in si; memset(&si, 0, sizeof(si));
    si.sin_family = AF_INET; memcpy(&si.sin_addr, addr, 4);
#ifdef __APPLE__
    si.sin_len = sizeof(si);
#endif
    char host[256];
    int e = getnameinfo((struct sockaddr*)&si, sizeof(si), host, sizeof(host), NULL, 0, NI_NAMEREQD);
    if (e) { g_last_error = 11001; return 0; }
    uint8_t a[1][4]; memcpy(a[0], addr, 4);
    return rt_hostent_fill(host, (const uint8_t (*)[4])a, 1);
}

/* Win64 servent: s_name@0 s_aliases@8 s_proto@16 s_port(short)@24; protoent: p_name@0
   p_aliases@8 p_proto(short)@16. The host functions return static data, so they run locked. */
static pthread_mutex_t g_netdb_mu = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local struct { uint8_t ent[32]; char name[64]; char proto[16]; uint64_t aliases[1]; } g_servent;
static _Thread_local struct { uint8_t ent[24]; char name[64]; uint64_t aliases[1]; } g_protoent;

static uint64_t rt_wsa_getserv(const char *name, int32_t port, const char *proto) {
    pthread_mutex_lock(&g_netdb_mu);
    struct servent *se = name ? getservbyname(name, proto) : getservbyport(port, proto);
    if (!se) { pthread_mutex_unlock(&g_netdb_mu); g_last_error = 11004; return 0; }
    memset(&g_servent, 0, sizeof(g_servent));
    snprintf(g_servent.name, sizeof(g_servent.name), "%s", se->s_name);
    snprintf(g_servent.proto, sizeof(g_servent.proto), "%s", se->s_proto ? se->s_proto : "");
    int16_t p = (int16_t)se->s_port;
    pthread_mutex_unlock(&g_netdb_mu);
#ifdef RT_ARCH_X86
    /* x86 servent, in a per-thread guest buffer: s_name@0 s_aliases@4 s_port@8 s_proto@12,
       then the strings and the empty alias list */
    static _Thread_local uint32_t buf, cap;
    uint32_t va = rt_x86_tls_buf(&buf, &cap, 16u + 64u + 16u + 4u);
    uint8_t *g = g_x86_mem + va;
    memset(g, 0, 100);
    memcpy(g + 16, g_servent.name, 64); memcpy(g + 80, g_servent.proto, 16);
    uint32_t f[4] = { va + 16u, va + 96u, 0, va + 80u };
    memcpy(g, f, 16); memcpy(g + 8, &p, 2);
    return (uint64_t)(uintptr_t)g;
#else
    uint64_t np = (uint64_t)(uintptr_t)g_servent.name, ap = (uint64_t)(uintptr_t)g_servent.aliases, pp = (uint64_t)(uintptr_t)g_servent.proto;
    memcpy(g_servent.ent, &np, 8); memcpy(g_servent.ent + 8, &ap, 8); memcpy(g_servent.ent + 16, &pp, 8); memcpy(g_servent.ent + 24, &p, 2);
    return (uint64_t)(uintptr_t)g_servent.ent;
#endif
}

static uint64_t rt_wsa_getproto(const char *name, int32_t num) {
    pthread_mutex_lock(&g_netdb_mu);
    struct protoent *pe = name ? getprotobyname(name) : getprotobynumber(num);
    if (!pe) { pthread_mutex_unlock(&g_netdb_mu); g_last_error = 11004; return 0; }
    memset(&g_protoent, 0, sizeof(g_protoent));
    snprintf(g_protoent.name, sizeof(g_protoent.name), "%s", pe->p_name);
    int16_t p = (int16_t)pe->p_proto;
    pthread_mutex_unlock(&g_netdb_mu);
#ifdef RT_ARCH_X86
    /* x86 protoent, in a per-thread guest buffer: p_name@0 p_aliases@4 p_proto@8, then the
       name and the empty alias list */
    static _Thread_local uint32_t buf, cap;
    uint32_t va = rt_x86_tls_buf(&buf, &cap, 12u + 64u + 4u);
    uint8_t *g = g_x86_mem + va;
    memset(g, 0, 80);
    memcpy(g + 12, g_protoent.name, 64);
    uint32_t f[2] = { va + 12u, va + 76u };
    memcpy(g, f, 8); memcpy(g + 8, &p, 2);
    return (uint64_t)(uintptr_t)g;
#else
    uint64_t np = (uint64_t)(uintptr_t)g_protoent.name, ap = (uint64_t)(uintptr_t)g_protoent.aliases;
    memcpy(g_protoent.ent, &np, 8); memcpy(g_protoent.ent + 8, &ap, 8); memcpy(g_protoent.ent + 16, &p, 2);
    return (uint64_t)(uintptr_t)g_protoent.ent;
#endif
}

static uint32_t rt_wsa_gethostname(char *buf, int32_t len) {
    char tmp[256];
    if (gethostname(tmp, sizeof(tmp)) != 0) return rt_wsa_fail(errno);
    tmp[255] = 0;
    if (!buf || len < 0 || (size_t)len < strlen(tmp) + 1) { g_last_error = 10014; return RT_SOCKET_ERROR; }
    memcpy(buf, tmp, strlen(tmp) + 1);
    return 0;
}

static _Thread_local char g_ntoa_buf[16];
static uint64_t rt_wsa_inet_ntoa(uint32_t addr) {
    const uint8_t *b = (const uint8_t*)&addr;
    snprintf(g_ntoa_buf, sizeof(g_ntoa_buf), "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
    return (uint64_t)(uintptr_t)g_ntoa_buf;
}

static uint32_t rt_wsa_inet_pton(int32_t af, const char *src, void *dst) {
    int haf = rt_af_from_win(af);
    if (haf != AF_INET && haf != AF_INET6) { g_last_error = 10047; return RT_SOCKET_ERROR; }
    if (!src || !dst) { g_last_error = 10014; return RT_SOCKET_ERROR; }
    return (uint32_t)inet_pton(haf, src, dst);
}

static const char *rt_wsa_inet_ntop(int32_t af, const void *src, char *dst, size_t size) {
    int haf = rt_af_from_win(af);
    if (haf != AF_INET && haf != AF_INET6) { g_last_error = 10047; return NULL; }
    if (!src || !dst) { g_last_error = 87; return NULL; }
    const char *r = inet_ntop(haf, src, dst, (socklen_t)size);
    if (!r) g_last_error = 87; /* ERROR_INVALID_PARAMETER: buffer too small */
    return r;
}

/* WSAAddressToString: "a.b.c.d:port" or "[v6%scope]:port"; the port is left out when 0. */
static uint32_t rt_wsa_addr_to_str(const uint8_t *sa, uint32_t salen, char *out, size_t cap) {
    struct sockaddr_storage hs;
    if (!rt_sa_from_win(sa, (int32_t)salen, &hs)) { g_last_error = 10022; return RT_SOCKET_ERROR; }
    char a[64];
    uint16_t port;
    if (hs.ss_family == AF_INET) {
        struct sockaddr_in *s = (struct sockaddr_in*)&hs;
        inet_ntop(AF_INET, &s->sin_addr, a, sizeof(a)); port = ntohs(s->sin_port);
        if (port) snprintf(out, cap, "%s:%u", a, port); else snprintf(out, cap, "%s", a);
    } else if (hs.ss_family == AF_INET6) {
        struct sockaddr_in6 *s = (struct sockaddr_in6*)&hs;
        inet_ntop(AF_INET6, &s->sin6_addr, a, sizeof(a)); port = ntohs(s->sin6_port);
        char sc[16] = "";
        if (s->sin6_scope_id) snprintf(sc, sizeof(sc), "%%%u", (unsigned)s->sin6_scope_id);
        if (port) snprintf(out, cap, "[%s%s]:%u", a, sc, port); else snprintf(out, cap, "%s%s", a, sc);
    } else { g_last_error = 10047; return RT_SOCKET_ERROR; }
    return 0;
}

static uint32_t rt_wsa_str_to_addr(const char *str, int32_t af, uint8_t *sa, int32_t *len) {
    if (!str || !sa || !len) { g_last_error = 10014; return RT_SOCKET_ERROR; }
    char buf[128]; snprintf(buf, sizeof(buf), "%s", str);
    uint8_t w[28]; memset(w, 0, sizeof(w));
    unsigned long port = 0;
    if (af == 2) {
        char *colon = strchr(buf, ':');
        if (colon) { *colon = 0; port = strtoul(colon + 1, NULL, 10); }
        struct in_addr ia;
        if (inet_pton(AF_INET, buf, &ia) != 1 || port > 65535) { g_last_error = 10022; return RT_SOCKET_ERROR; }
        uint16_t fam = 2, p = htons((uint16_t)port);
        memcpy(w, &fam, 2); memcpy(w + 2, &p, 2); memcpy(w + 4, &ia, 4);
        if (*len < 16) { *len = 16; g_last_error = 10014; return RT_SOCKET_ERROR; }
        memcpy(sa, w, 16); *len = 16;
        return 0;
    }
    if (af == 23) {
        char *a = buf;
        if (buf[0] == '[') {
            a = buf + 1;
            char *rb = strchr(a, ']');
            if (!rb) { g_last_error = 10022; return RT_SOCKET_ERROR; }
            *rb = 0;
            if (rb[1] == ':') port = strtoul(rb + 2, NULL, 10);
        }
        uint32_t scope = 0;
        char *pct = strchr(a, '%');
        if (pct) { *pct = 0; scope = (uint32_t)strtoul(pct + 1, NULL, 10); }
        struct in6_addr i6;
        if (inet_pton(AF_INET6, a, &i6) != 1 || port > 65535) { g_last_error = 10022; return RT_SOCKET_ERROR; }
        uint16_t fam = 23, p = htons((uint16_t)port);
        memcpy(w, &fam, 2); memcpy(w + 2, &p, 2); memcpy(w + 8, &i6, 16); memcpy(w + 24, &scope, 4);
        if (*len < 28) { *len = 28; g_last_error = 10014; return RT_SOCKET_ERROR; }
        memcpy(sa, w, 28); *len = 28;
        return 0;
    }
    g_last_error = 10047;
    return RT_SOCKET_ERROR;
}

/* --- wininet InternetCrackUrl ---
   URL_COMPONENTSW (104 bytes): dwStructSize 0, lpszScheme 8 / dwSchemeLength 16, nScheme 20,
   lpszHostName 24 / dwHostNameLength 32, nPort 36 (WORD), lpszUserName 40 / 48, lpszPassword
   56 / 64, lpszUrlPath 72 / 80, lpszExtraInfo 88 / 96. A part with length 0 is not wanted; a
   NULL pointer with a nonzero length gets a pointer into the URL and its length; a buffer gets a
   NUL-terminated copy (decoded with ICU_DECODE or ICU_ESCAPE), and the length becomes the
   characters copied, or the size needed with ERROR_INSUFFICIENT_BUFFER. */
static int32_t rt_inet_scheme_id(const uint16_t *s, size_t n) {
    static const char *names[] = { "ftp", "gopher", "http", "https", "file", "news", "mailto", "socks", "javascript", "vbscript", "res" };
    for (int i = 0; i < 11; i++) {
        size_t l = strlen(names[i]);
        if (l != n) continue;
        bool eq = true;
        for (size_t k = 0; k < n && eq; k++) { uint16_t ch = s[k]; if (ch >= 'A' && ch <= 'Z') ch += 32; eq = ch == (uint16_t)names[i][k]; }
        if (eq) return i + 1; /* INTERNET_SCHEME_FTP 1 .. INTERNET_SCHEME_RES 11 */
    }
    return -1; /* INTERNET_SCHEME_UNKNOWN */
}
static int rt_inet_hex(uint16_t ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}
/* One part into the caller's choice of form. Returns false with g_last_error set. */
static bool rt_inet_part(uint8_t *uc, int ptr_off, int len_off, const uint16_t *src, size_t n, bool decode) {
    uint32_t want; memcpy(&want, uc + len_off, 4);
    uint64_t buf; memcpy(&buf, uc + ptr_off, 8);
    if (want == 0) return true;
    if (!buf) {
        uint64_t p = (uint64_t)(uintptr_t)src; /* an absent part points at its place, with length 0 */
        uint32_t l = (uint32_t)n;
        memcpy(uc + ptr_off, &p, 8); memcpy(uc + len_off, &l, 4);
        return true;
    }
    uint16_t *out = (uint16_t *)(uintptr_t)buf;
    size_t k = 0;
    /* first the decoded length, then the copy */
    uint16_t *tmp = (uint16_t *)malloc((n + 1) * 2);
    if (!tmp) { g_last_error = 8; return false; }
    for (size_t i = 0; i < n; i++) {
        if (decode && src[i] == '%' && i + 2 < n && rt_inet_hex(src[i + 1]) >= 0 && rt_inet_hex(src[i + 2]) >= 0) {
            tmp[k++] = (uint16_t)(rt_inet_hex(src[i + 1]) * 16 + rt_inet_hex(src[i + 2]));
            i += 2;
        } else tmp[k++] = src[i];
    }
    if (k + 1 > want) {
        uint32_t need = (uint32_t)k + 1;
        memcpy(uc + len_off, &need, 4);
        free(tmp);
        g_last_error = 122; /* ERROR_INSUFFICIENT_BUFFER */
        return false;
    }
    memcpy(out, tmp, k * 2);
    out[k] = 0;
    uint32_t l = (uint32_t)k;
    memcpy(uc + len_off, &l, 4);
    free(tmp);
    return true;
}
static uint64_t rt_internet_crack_url_w(const uint16_t *url, uint32_t url_len, uint32_t flags, uint8_t *uc) {
    uint32_t cb = 0;
    if (uc) memcpy(&cb, uc, 4);
    if (!url || !uc || cb != 104u) { g_last_error = 87; return 0; }
    size_t n = url_len;
    if (n == 0) while (url[n]) n++;
    bool decode = (flags & 0x90000000u) != 0; /* ICU_DECODE, ICU_ESCAPE */
    size_t colon = 0;
    while (colon < n && url[colon] != ':') colon++;
    if (colon == 0 || colon >= n) { g_last_error = 12006; return 0; } /* ERROR_INTERNET_UNRECOGNIZED_SCHEME */
    for (size_t i = 0; i < colon; i++) {
        uint16_t ch = url[i];
        bool okc = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (i && ((ch >= '0' && ch <= '9') || ch == '+' || ch == '-' || ch == '.'));
        if (!okc) { g_last_error = 12006; return 0; }
    }
    int32_t scheme = rt_inet_scheme_id(url, colon);
    size_t pos = colon + 1;
    const uint16_t *host = url + pos, *user = url + pos, *pass = url + pos;
    size_t host_n = 0, user_n = 0, pass_n = 0;
    uint32_t port = 0;
    bool explicit_port = false;
    if (pos + 1 < n && url[pos] == '/' && url[pos + 1] == '/') {
        pos += 2;
        size_t end = pos;
        while (end < n && url[end] != '/' && url[end] != '?' && url[end] != '#' && url[end] != '\\') end++;
        size_t at = end;
        for (size_t i = end; i > pos; i--) if (url[i - 1] == '@') { at = i - 1; break; }
        size_t hstart = pos;
        if (at < end) {
            size_t c2 = pos;
            while (c2 < at && url[c2] != ':') c2++;
            user = url + pos; user_n = c2 - pos;
            if (c2 < at) { pass = url + c2 + 1; pass_n = at - c2 - 1; }
            hstart = at + 1;
        }
        size_t hend = end, pcolon = end;
        size_t i = hstart;
        if (i < end && url[i] == '[') { while (i < end && url[i] != ']') i++; } /* an IPv6 literal keeps its colons */
        for (; i < end; i++) if (url[i] == ':') { pcolon = i; break; }
        if (pcolon < end) {
            hend = pcolon;
            if (pcolon + 1 == end) { g_last_error = 12005; return 0; } /* ERROR_INTERNET_INVALID_URL */
            for (size_t k = pcolon + 1; k < end; k++) {
                if (url[k] < '0' || url[k] > '9') { g_last_error = 12005; return 0; }
                port = port * 10 + (url[k] - '0');
                if (port > 65535) { g_last_error = 12005; return 0; }
            }
            explicit_port = true;
        }
        host = url + hstart; host_n = hend - hstart;
        pos = end;
    }
    if (!explicit_port) port = scheme == 3 ? 80 : scheme == 4 ? 443 : scheme == 1 ? 21 : scheme == 2 ? 70 : 0;
    /* the query and fragment are the extra info when the caller asks for it, else part of the path */
    uint64_t extra_p; uint32_t extra_n;
    memcpy(&extra_p, uc + 88, 8); memcpy(&extra_n, uc + 96, 4);
    size_t q = pos;
    if (extra_p || extra_n) while (q < n && url[q] != '?' && url[q] != '#') q++;
    else q = n;
    if (!rt_inet_part(uc, 8, 16, url, colon, false)) return 0;
    if (!rt_inet_part(uc, 24, 32, host, host_n, decode)) return 0;
    if (!rt_inet_part(uc, 40, 48, user, user_n, decode)) return 0;
    if (!rt_inet_part(uc, 56, 64, pass, pass_n, decode)) return 0;
    if (!rt_inet_part(uc, 72, 80, url + pos, q - pos, decode)) return 0;
    if (!rt_inet_part(uc, 88, 96, url + q, n - q, decode)) return 0;
    memcpy(uc + 20, &scheme, 4);
    uint16_t p16 = (uint16_t)port;
    memcpy(uc + 36, &p16, 2);
    g_last_error = 0;
    return 1;
}

/* --- SensApi ---
   IsNetworkAlive(&flags): an interface that is up and running, not the loopback, with an IPv4
   or a routable IPv6 address. NETWORK_ALIVE_LAN 1 for Ethernet and Wi-Fi, NETWORK_ALIVE_WAN 2
   for point-to-point links (PPP, VPN tunnels). FALSE with ERROR_SUCCESS means no network.
   IsDestinationReachable(name, QOCINFO *): the name resolves and the routing table has a route
   to it (a UDP connect, which sends nothing). QOCINFO gets the interface flags and its link
   speed in bytes per second when the system reports one. */
#include <ifaddrs.h>
#define RT_SENS_MIN(a, b) ((a) < (b) ? (a) : (b))
static uint32_t rt_sens_alive_flags(void) {
    struct ifaddrs *ifs = NULL, *i;
    uint32_t f = 0;
    if (getifaddrs(&ifs) != 0) return 0;
    for (i = ifs; i; i = i->ifa_next) {
        if (!i->ifa_addr || !(i->ifa_flags & IFF_UP) || !(i->ifa_flags & IFF_RUNNING) || (i->ifa_flags & IFF_LOOPBACK)) continue;
        int fam = i->ifa_addr->sa_family;
        if (fam == AF_INET6) {
            const uint8_t *a = ((const struct sockaddr_in6 *)(const void *)i->ifa_addr)->sin6_addr.s6_addr;
            if (a[0] == 0xFE && (a[1] & 0xC0) == 0x80) continue; /* link-local only */
        } else if (fam != AF_INET) continue;
        f |= (i->ifa_flags & IFF_POINTOPOINT) ? 2u : 1u;
    }
    freeifaddrs(ifs);
    return f;
}
static uint64_t rt_is_network_alive(uint32_t *flags) {
    if (!flags) { g_last_error = 87; return 0; }
    uint32_t f = rt_sens_alive_flags();
    *flags = f;
    g_last_error = 0;
    return f ? 1 : 0;
}
static uint64_t rt_is_destination_reachable(const char *name, uint8_t *qoc) {
    if (!name || !*name) { g_last_error = 87; return 0; }
    if (qoc) { uint32_t cb; memcpy(&cb, qoc, 4); if (cb < 16) { g_last_error = 87; return 0; } }
    /* "http://host/..." names a host too */
    char host[1024];
    const char *h = strstr(name, "://");
    h = h ? h + 3 : name;
    size_t k = 0;
    while (h[k] && h[k] != '/' && h[k] != ':' && h[k] != '?' && k + 1 < sizeof(host)) { host[k] = h[k]; k++; }
    host[k] = 0;
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_socktype = SOCK_DGRAM;
    if (!host[0] || getaddrinfo(host, "9", &hints, &res) != 0 || !res) { g_last_error = 1232; return 0; } /* ERROR_HOST_UNREACHABLE */
    bool reach = false;
    for (struct addrinfo *a = res; a && !reach; a = a->ai_next) {
        int s = socket(a->ai_family, SOCK_DGRAM, 0);
        if (s < 0) continue;
        if (connect(s, a->ai_addr, a->ai_addrlen) == 0) reach = true;
        close(s);
    }
    freeaddrinfo(res);
    if (!reach) { g_last_error = 1232; return 0; }
    if (qoc) {
        uint32_t flags = rt_sens_alive_flags(), in = 0;
#ifdef __APPLE__
        struct ifaddrs *ifs = NULL;
        if (getifaddrs(&ifs) == 0) {
            for (struct ifaddrs *i = ifs; i; i = i->ifa_next) {
                if (!i->ifa_addr || i->ifa_addr->sa_family != AF_LINK || !i->ifa_data) continue;
                if (!(i->ifa_flags & IFF_UP) || !(i->ifa_flags & IFF_RUNNING) || (i->ifa_flags & IFF_LOOPBACK)) continue;
                uint64_t bps = ((const struct if_data *)i->ifa_data)->ifi_baudrate;
                if (bps / 8 > in) in = (uint32_t)RT_SENS_MIN(bps / 8, 0xFFFFFFFFull);
            }
            freeifaddrs(ifs);
        }
#endif
        memcpy(qoc + 4, &flags, 4);
        memcpy(qoc + 8, &in, 4);
        memcpy(qoc + 12, &in, 4);
    }
    g_last_error = 0;
    return 1;
}

"#;

/// Lowering bodies for Winsock.
pub fn api_body(sym: &str) -> Option<&'static str> {
    Some(match sym {
        "rt_api_ws_startup" => {
            "c->rax = rt_wsa_startup((uint32_t)c->rcx & 0xFFFFu, (uint8_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_ws_cleanup" => "c->rax = rt_wsa_cleanup();",
        // InternetCrackUrlW(url, len, flags, URL_COMPONENTSW *).
        "rt_api_internet_crack_url_w" => {
            "c->rax = rt_internet_crack_url_w((const uint16_t*)(uintptr_t)c->rcx, (uint32_t)c->rdx, (uint32_t)c->r8, (uint8_t*)(uintptr_t)c->r9);"
        }
        // IsNetworkAlive(LPDWORD), IsDestinationReachableW(name, QOCINFO *).
        "rt_api_is_network_alive" => "c->rax = rt_is_network_alive((uint32_t*)(uintptr_t)c->rcx);",
        "rt_api_is_destination_reachable_w" => {
            "char _n[1024]; if (!c->rcx || !rt_utf16_to_utf8((const uint16_t*)(uintptr_t)c->rcx, _n, sizeof(_n))) { g_last_error = 87; c->rax = 0; } else c->rax = rt_is_destination_reachable(_n, (uint8_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_ws_get_last_error" => "c->rax = g_last_error;",
        "rt_api_ws_accept_ex" => {
            "c->rax = rt_wsa_accept_ex(c->rcx, c->rdx, (uint8_t*)(uintptr_t)c->r8, (uint32_t)c->r9, (uint32_t)rd64(c->rsp + 0x20), (uint32_t)rd64(c->rsp + 0x28), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x30), rd64(c->rsp + 0x38));"
        }
        "rt_api_ws_get_accept_ex_sockaddrs" => {
            "rt_wsa_get_accept_ex_sockaddrs((uint8_t*)(uintptr_t)c->rcx, (uint32_t)c->rdx, (uint32_t)c->r8, (uint64_t*)(uintptr_t)rd64(c->rsp + 0x20), (int32_t*)(uintptr_t)rd64(c->rsp + 0x28), (uint64_t*)(uintptr_t)rd64(c->rsp + 0x30), (int32_t*)(uintptr_t)rd64(c->rsp + 0x38));"
        }
        "rt_api_ws_connect_ex" => {
            "c->rax = rt_wsa_connect_ex(c->rcx, (const uint8_t*)(uintptr_t)c->rdx, (int32_t)c->r8, (const void*)(uintptr_t)c->r9, (uint32_t)rd64(c->rsp + 0x20), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x28), rd64(c->rsp + 0x30));"
        }
        "rt_api_ws_get_overlapped_result" => {
            "c->rax = rt_wsa_overlapped_result(c->rcx, (uint8_t*)(uintptr_t)c->rdx, (uint32_t*)(uintptr_t)c->r8, (uint32_t)c->r9 != 0, (uint32_t*)(uintptr_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_ws_enum_protocols_w" => {
            "c->rax = rt_wsa_enum_protocols((const int32_t*)(uintptr_t)c->rcx, (uint8_t*)(uintptr_t)c->rdx, (uint32_t*)(uintptr_t)c->r8, true);"
        }
        "rt_api_ws_enum_protocols_a" => {
            "c->rax = rt_wsa_enum_protocols((const int32_t*)(uintptr_t)c->rcx, (uint8_t*)(uintptr_t)c->rdx, (uint32_t*)(uintptr_t)c->r8, false);"
        }
        "rt_api_ws_set_last_error" => "g_last_error = (uint32_t)c->rcx;",
        "rt_api_ws_socket" => {
            "c->rax = rt_wsa_socket((int32_t)c->rcx, (int32_t)c->rdx, (int32_t)c->r8);"
        }
        "rt_api_ws_socket_ex" => {
            "c->rax = rt_wsa_socket_ex((int32_t)c->rcx, (int32_t)c->rdx, (int32_t)c->r8, c->r9, (uint32_t)rd64(c->rsp + 0x20), (uint32_t)rd64(c->rsp + 0x28));"
        }
        "rt_api_ws_closesocket" => "c->rax = rt_wsa_closesocket(c->rcx);",
        "rt_api_wsc_enum_protocols" => {
            "c->rax = rt_wsc_enum_protocols((const int32_t*)(uintptr_t)c->rcx, (uint8_t*)(uintptr_t)c->rdx, (uint32_t*)(uintptr_t)c->r8, (int32_t*)(uintptr_t)c->r9);"
        }
        "rt_api_ws_bind" => {
            "c->rax = rt_wsa_bind(c->rcx, (const uint8_t*)(uintptr_t)c->rdx, (int32_t)c->r8);"
        }
        "rt_api_ws_listen" => "c->rax = rt_wsa_listen(c->rcx, (int32_t)c->rdx);",
        "rt_api_ws_accept" => {
            "c->rax = rt_wsa_accept(c->rcx, (uint8_t*)(uintptr_t)c->rdx, (int32_t*)(uintptr_t)c->r8);"
        }
        "rt_api_ws_connect" => {
            "c->rax = rt_wsa_connect(c->rcx, (const uint8_t*)(uintptr_t)c->rdx, (int32_t)c->r8);"
        }
        "rt_api_ws_send" => {
            "c->rax = rt_wsa_send(c->rcx, (const void*)(uintptr_t)c->rdx, (int32_t)c->r8, (uint32_t)c->r9, NULL, 0);"
        }
        "rt_api_ws_sendto" => {
            "c->rax = rt_wsa_send(c->rcx, (const void*)(uintptr_t)c->rdx, (int32_t)c->r8, (uint32_t)c->r9, (const uint8_t*)(uintptr_t)rd64(c->rsp + 0x20), (int32_t)rd64(c->rsp + 0x28));"
        }
        "rt_api_ws_recv" => {
            "c->rax = rt_wsa_recv(c->rcx, (void*)(uintptr_t)c->rdx, (int32_t)c->r8, (uint32_t)c->r9, NULL, NULL);"
        }
        "rt_api_ws_recvfrom" => {
            "c->rax = rt_wsa_recv(c->rcx, (void*)(uintptr_t)c->rdx, (int32_t)c->r8, (uint32_t)c->r9, (uint8_t*)(uintptr_t)rd64(c->rsp + 0x20), (int32_t*)(uintptr_t)rd64(c->rsp + 0x28));"
        }
        "rt_api_ws_wsasend" => {
            "c->rax = rt_wsa_sendmsg(c->rcx, (const uint8_t*)(uintptr_t)c->rdx, (uint32_t)c->r8, (uint32_t*)(uintptr_t)c->r9, (uint32_t)rd64(c->rsp + 0x20), NULL, 0, rd64(c->rsp + 0x28));"
        }
        "rt_api_ws_wsasendto" => {
            "c->rax = rt_wsa_sendmsg(c->rcx, (const uint8_t*)(uintptr_t)c->rdx, (uint32_t)c->r8, (uint32_t*)(uintptr_t)c->r9, (uint32_t)rd64(c->rsp + 0x20), (const uint8_t*)(uintptr_t)rd64(c->rsp + 0x28), (int32_t)rd64(c->rsp + 0x30), rd64(c->rsp + 0x38));"
        }
        "rt_api_ws_wsarecv" => {
            "c->rax = rt_wsa_recvmsg(c->rcx, (const uint8_t*)(uintptr_t)c->rdx, (uint32_t)c->r8, (uint32_t*)(uintptr_t)c->r9, (uint32_t*)(uintptr_t)rd64(c->rsp + 0x20), NULL, NULL, rd64(c->rsp + 0x28));"
        }
        "rt_api_ws_wsarecvfrom" => {
            "c->rax = rt_wsa_recvmsg(c->rcx, (const uint8_t*)(uintptr_t)c->rdx, (uint32_t)c->r8, (uint32_t*)(uintptr_t)c->r9, (uint32_t*)(uintptr_t)rd64(c->rsp + 0x20), (uint8_t*)(uintptr_t)rd64(c->rsp + 0x28), (int32_t*)(uintptr_t)rd64(c->rsp + 0x30), rd64(c->rsp + 0x38));"
        }
        "rt_api_ws_shutdown" => "c->rax = rt_wsa_shutdown(c->rcx, (int32_t)c->rdx);",
        "rt_api_ws_getsockname" => {
            "c->rax = rt_wsa_name(c->rcx, (uint8_t*)(uintptr_t)c->rdx, (int32_t*)(uintptr_t)c->r8, false);"
        }
        "rt_api_ws_getpeername" => {
            "c->rax = rt_wsa_name(c->rcx, (uint8_t*)(uintptr_t)c->rdx, (int32_t*)(uintptr_t)c->r8, true);"
        }
        "rt_api_ws_setsockopt" => {
            "c->rax = rt_wsa_setsockopt(c->rcx, (int32_t)c->rdx, (int32_t)c->r8, (const uint8_t*)(uintptr_t)c->r9, (int32_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_ws_getsockopt" => {
            "c->rax = rt_wsa_getsockopt(c->rcx, (int32_t)c->rdx, (int32_t)c->r8, (uint8_t*)(uintptr_t)c->r9, (int32_t*)(uintptr_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_ws_ioctlsocket" => {
            "c->rax = rt_wsa_ioctl_simple(c->rcx, (uint32_t)c->rdx, (uint32_t*)(uintptr_t)c->r8);"
        }
        "rt_api_ws_wsaioctl" => {
            "c->rax = rt_wsa_ioctl(c->rcx, (uint32_t)c->rdx, (const uint8_t*)(uintptr_t)c->r8, (uint32_t)c->r9, (uint8_t*)(uintptr_t)rd64(c->rsp + 0x20), (uint32_t)rd64(c->rsp + 0x28), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x30));"
        }
        "rt_api_ws_select" => {
            "uint8_t *_sets[3] = { (uint8_t*)(uintptr_t)c->rdx, (uint8_t*)(uintptr_t)c->r8, (uint8_t*)(uintptr_t)c->r9 }; c->rax = rt_wsa_select(_sets, (const int32_t*)(uintptr_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_ws_fd_isset" => {
            "c->rax = rt_wsa_fd_isset(c->rcx, (const uint8_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_ws_poll" => {
            "c->rax = rt_wsa_poll((uint8_t*)(uintptr_t)c->rcx, (uint32_t)c->rdx, (int32_t)c->r8);"
        }
        "rt_api_ws_getaddrinfo" => {
            "c->rax = rt_wsa_getaddrinfo((const char*)(uintptr_t)c->rcx, (const char*)(uintptr_t)c->rdx, (const uint8_t*)(uintptr_t)c->r8, (uint64_t*)(uintptr_t)c->r9, false);"
        }
        "rt_api_ws_getaddrinfo_w" => {
            "char _n[1024], _s[256]; if ((c->rcx && !rt_utf16_to_utf8((const uint16_t*)(uintptr_t)c->rcx, _n, sizeof(_n))) || (c->rdx && !rt_utf16_to_utf8((const uint16_t*)(uintptr_t)c->rdx, _s, sizeof(_s)))) { g_last_error = 10022; c->rax = 10022; } else c->rax = rt_wsa_getaddrinfo(c->rcx ? _n : NULL, c->rdx ? _s : NULL, (const uint8_t*)(uintptr_t)c->r8, (uint64_t*)(uintptr_t)c->r9, true);"
        }
        "rt_api_ws_freeaddrinfo" => "rt_wsa_freeaddrinfo(c->rcx);",
        "rt_api_ws_getnameinfo" => {
            "c->rax = rt_wsa_getnameinfo((const uint8_t*)(uintptr_t)c->rcx, (int32_t)c->rdx, (char*)(uintptr_t)c->r8, (uint32_t)c->r9, (char*)(uintptr_t)rd64(c->rsp + 0x20), (uint32_t)rd64(c->rsp + 0x28), (int32_t)rd64(c->rsp + 0x30));"
        }
        "rt_api_ws_getnameinfo_w" => {
            "char _h[1025], _s[64]; uint16_t *_wh = (uint16_t*)(uintptr_t)c->r8, *_ws = (uint16_t*)(uintptr_t)rd64(c->rsp + 0x20); uint32_t _hl = (uint32_t)c->r9, _sl = (uint32_t)rd64(c->rsp + 0x28); uint32_t _r = rt_wsa_getnameinfo((const uint8_t*)(uintptr_t)c->rcx, (int32_t)c->rdx, _wh ? _h : NULL, _wh ? (uint32_t)sizeof(_h) : 0, _ws ? _s : NULL, _ws ? (uint32_t)sizeof(_s) : 0, (int32_t)rd64(c->rsp + 0x30)); if (!_r && _wh) { if (rt_utf8_to_utf16_n(_h, -1, NULL, 0) > _hl) _r = 10014; else rt_utf8_to_utf16_n(_h, -1, _wh, _hl); } if (!_r && _ws) { if (rt_utf8_to_utf16_n(_s, -1, NULL, 0) > _sl) _r = 10014; else rt_utf8_to_utf16_n(_s, -1, _ws, _sl); } if (_r) g_last_error = _r; c->rax = _r;"
        }
        "rt_api_ws_gethostbyname" => {
            "c->rax = rt_wsa_gethostbyname((const char*)(uintptr_t)c->rcx);"
        }
        "rt_api_ws_gethostbyaddr" => {
            "c->rax = rt_wsa_gethostbyaddr((const uint8_t*)(uintptr_t)c->rcx, (int32_t)c->rdx, (int32_t)c->r8);"
        }
        "rt_api_ws_gethostname" => {
            "c->rax = rt_wsa_gethostname((char*)(uintptr_t)c->rcx, (int32_t)c->rdx);"
        }
        "rt_api_ws_getservbyname" => {
            "c->rax = c->rcx ? rt_wsa_getserv((const char*)(uintptr_t)c->rcx, 0, (const char*)(uintptr_t)c->rdx) : (g_last_error = 10014, 0);"
        }
        "rt_api_ws_getservbyport" => {
            "c->rax = rt_wsa_getserv(NULL, (int32_t)(uint16_t)c->rcx, (const char*)(uintptr_t)c->rdx);"
        }
        "rt_api_ws_getprotobyname" => {
            "c->rax = c->rcx ? rt_wsa_getproto((const char*)(uintptr_t)c->rcx, 0) : (g_last_error = 10014, 0);"
        }
        "rt_api_ws_getprotobynumber" => "c->rax = rt_wsa_getproto(NULL, (int32_t)c->rcx);",
        "rt_api_ws_inet_addr" => {
            "c->rax = c->rcx ? (uint32_t)inet_addr((const char*)(uintptr_t)c->rcx) : 0xFFFFFFFFu;"
        }
        "rt_api_ws_inet_ntoa" => "c->rax = rt_wsa_inet_ntoa((uint32_t)c->rcx);",
        "rt_api_ws_inet_pton" => {
            "c->rax = rt_wsa_inet_pton((int32_t)c->rcx, (const char*)(uintptr_t)c->rdx, (void*)(uintptr_t)c->r8);"
        }
        "rt_api_ws_inet_pton_w" => {
            "char _a[128]; c->rax = (c->rdx && rt_utf16_to_utf8((const uint16_t*)(uintptr_t)c->rdx, _a, sizeof(_a))) ? rt_wsa_inet_pton((int32_t)c->rcx, _a, (void*)(uintptr_t)c->r8) : 0;"
        }
        "rt_api_ws_inet_ntop" => {
            "c->rax = (uint64_t)(uintptr_t)rt_wsa_inet_ntop((int32_t)c->rcx, (const void*)(uintptr_t)c->rdx, (char*)(uintptr_t)c->r8, (size_t)c->r9);"
        }
        "rt_api_ws_inet_ntop_w" => {
            "char _a[64]; uint16_t *_w = (uint16_t*)(uintptr_t)c->r8; c->rax = 0; if (rt_wsa_inet_ntop((int32_t)c->rcx, (const void*)(uintptr_t)c->rdx, _a, sizeof(_a)) && _w) { if (rt_utf8_to_utf16_n(_a, -1, NULL, 0) > (size_t)c->r9) g_last_error = 87; else { rt_utf8_to_utf16_n(_a, -1, _w, (size_t)c->r9); c->rax = (uint64_t)(uintptr_t)_w; } }"
        }
        "rt_api_ws_htons" | "rt_api_ws_ntohs" => {
            "c->rax = (uint16_t)(((c->rcx & 0xFF) << 8) | ((c->rcx >> 8) & 0xFF));"
        }
        "rt_api_ws_htonl" | "rt_api_ws_ntohl" => "c->rax = __builtin_bswap32((uint32_t)c->rcx);",
        "rt_api_ws_address_to_string_a" => {
            "char _o[128]; uint32_t *_len = (uint32_t*)(uintptr_t)rd64(c->rsp + 0x20); if (!_len) { g_last_error = 10014; c->rax = 0xFFFFFFFFu; } else if (rt_wsa_addr_to_str((const uint8_t*)(uintptr_t)c->rcx, (uint32_t)c->rdx, _o, sizeof(_o)) != 0) c->rax = 0xFFFFFFFFu; else { uint32_t _n = (uint32_t)strlen(_o) + 1; if (!c->r9 || *_len < _n) { *_len = _n; g_last_error = 10014; c->rax = 0xFFFFFFFFu; } else { memcpy((void*)(uintptr_t)c->r9, _o, _n); *_len = _n; c->rax = 0; } }"
        }
        "rt_api_ws_address_to_string_w" => {
            "char _o[128]; uint32_t *_len = (uint32_t*)(uintptr_t)rd64(c->rsp + 0x20); if (!_len) { g_last_error = 10014; c->rax = 0xFFFFFFFFu; } else if (rt_wsa_addr_to_str((const uint8_t*)(uintptr_t)c->rcx, (uint32_t)c->rdx, _o, sizeof(_o)) != 0) c->rax = 0xFFFFFFFFu; else { uint32_t _n = (uint32_t)rt_utf8_to_utf16_n(_o, -1, NULL, 0); if (!c->r9 || *_len < _n) { *_len = _n; g_last_error = 10014; c->rax = 0xFFFFFFFFu; } else { rt_utf8_to_utf16_n(_o, -1, (uint16_t*)(uintptr_t)c->r9, *_len); *_len = _n; c->rax = 0; } }"
        }
        "rt_api_ws_string_to_address_a" => {
            "c->rax = c->r8 ? (g_last_error = 10022, 0xFFFFFFFFu) : rt_wsa_str_to_addr((const char*)(uintptr_t)c->rcx, (int32_t)c->rdx, (uint8_t*)(uintptr_t)c->r9, (int32_t*)(uintptr_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_ws_string_to_address_w" => {
            "char _s[128]; if (c->r8 || !c->rcx || !rt_utf16_to_utf8((const uint16_t*)(uintptr_t)c->rcx, _s, sizeof(_s))) { g_last_error = 10022; c->rax = 0xFFFFFFFFu; } else c->rax = rt_wsa_str_to_addr(_s, (int32_t)c->rdx, (uint8_t*)(uintptr_t)c->r9, (int32_t*)(uintptr_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_ws_async_select" => {
            "c->rax = rt_wsa_async_select(c->rcx, c->rdx, (uint32_t)c->r8, (uint32_t)c->r9);"
        }
        "rt_api_ws_event_select" => {
            "c->rax = rt_wsa_event_select(c->rcx, c->rdx, (uint32_t)c->r8);"
        }
        "rt_api_ws_enum_network_events" => {
            "c->rax = rt_wsa_enum_events(c->rcx, c->rdx, (uint8_t*)(uintptr_t)c->r8);"
        }
        "rt_api_ws_create_event" => {
            "c->rax = rt_win_create_event(NULL, true, false); if (!c->rax) g_last_error = 8;"
        }
        "rt_api_ws_close_event" => "c->rax = rt_win_close_handle(c->rcx) ? 1 : 0;",
        "rt_api_ws_set_event" => "c->rax = rt_win_event_op(c->rcx, 0);",
        "rt_api_ws_reset_event" => "c->rax = rt_win_event_op(c->rcx, 1);",
        "rt_api_ws_wait_for_multiple_events" => {
            "uint32_t _n = (uint32_t)c->rcx; if (_n == 0 || _n > 64 || !c->rdx) { g_last_error = 87; c->rax = 0xFFFFFFFFu; } else c->rax = rt_ko_wait(c, _n, (const uint64_t*)(uintptr_t)c->rdx, (uint32_t)c->r8 != 0, (uint32_t)c->r9, (uint32_t)rd64(c->rsp + 0x20) != 0);"
        }
        // Winsock 1.1 GUI notifications, blocking hooks and socket duplication have no honest
        // equivalent here: they fail with WSAEOPNOTSUPP, as Winsock 2 does for removed calls.
        "rt_api_ws_unsupported_int" => "g_last_error = 10045; c->rax = 0xFFFFFFFFu;",
        "rt_api_ws_unsupported_ptr" => "g_last_error = 10045; c->rax = 0;",
        "rt_api_ws_is_blocking" => "c->rax = 0;",
        "rt_api_if_nametoindex" => {
            "c->rax = c->rcx ? (uint32_t)if_nametoindex((const char*)(uintptr_t)c->rcx) : 0;"
        }
        "rt_api_if_indextoname" => {
            "char _n[IF_NAMESIZE + 1]; c->rax = 0; if (c->rdx && if_indextoname((unsigned)(uint32_t)c->rcx, _n)) { memcpy((void*)(uintptr_t)c->rdx, _n, strlen(_n) + 1); c->rax = c->rdx; } else g_last_error = 87;"
        }
        _ => return None,
    })
}
