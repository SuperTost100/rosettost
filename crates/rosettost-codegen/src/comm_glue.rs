//! Serial port (Comm) calls on terminal devices through termios: a Mac serial adapter is opened
//! by its path (for example /dev/cu.usbserial-1), and the DCB maps onto baud rate, character
//! size, parity, stop bits and flow control. Handles that are not terminals fail with
//! ERROR_INVALID_HANDLE, as non-serial handles do on Windows.

pub const GLUE_COMM_C: &str = r##"
#include <termios.h>

static int rt_comm_fd(uint64_t h) {
    int fd = rt_handle_to_fd(h);
    if (fd < 0 || !isatty(fd)) { g_last_error = 6; return -1; }
    return fd;
}

static const struct { uint32_t baud; speed_t speed; } g_bauds[] = {
    { 50, B50 }, { 75, B75 }, { 110, B110 }, { 134, B134 }, { 150, B150 }, { 200, B200 }, { 300, B300 },
    { 600, B600 }, { 1200, B1200 }, { 1800, B1800 }, { 2400, B2400 }, { 4800, B4800 }, { 9600, B9600 },
    { 19200, B19200 }, { 38400, B38400 }, { 57600, B57600 }, { 115200, B115200 }, { 230400, B230400 },
};

static bool rt_baud_to_speed(uint32_t baud, speed_t *out) {
    for (size_t i = 0; i < sizeof(g_bauds) / sizeof(g_bauds[0]); i++) if (g_bauds[i].baud == baud) { *out = g_bauds[i].speed; return true; }
    return false;
}
static uint32_t rt_speed_to_baud(speed_t s) {
    for (size_t i = 0; i < sizeof(g_bauds) / sizeof(g_bauds[0]); i++) if (g_bauds[i].speed == s) return g_bauds[i].baud;
    return 9600;
}

/* DCB (28 bytes): DCBlength, BaudRate, flag bits, wReserved, XonLim, XoffLim, ByteSize, Parity,
   StopBits, XonChar, XoffChar, ErrorChar, EofChar, EvtChar. */
static uint64_t rt_win_get_comm_state(uint64_t h, uint8_t *dcb) {
    int fd = rt_comm_fd(h);
    if (fd < 0) return 0;
    if (!dcb) { g_last_error = 87; return 0; }
    struct termios t;
    if (tcgetattr(fd, &t) != 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
    memset(dcb + 4, 0, 24);
    uint32_t len = 28, baud = rt_speed_to_baud(cfgetospeed(&t));
    uint32_t flags = 1u; /* fBinary */
    if (t.c_cflag & PARENB) flags |= 2u;
#ifdef CRTSCTS
    if (t.c_cflag & CRTSCTS) { flags |= 4u; flags |= 2u << 12; } /* fOutxCtsFlow, RTS_CONTROL_HANDSHAKE */
    else flags |= 1u << 12; /* RTS_CONTROL_ENABLE */
#endif
    flags |= 1u << 4; /* DTR_CONTROL_ENABLE */
    if (t.c_iflag & IXON) flags |= 0x100u;
    if (t.c_iflag & IXOFF) flags |= 0x200u;
    memcpy(dcb, &len, 4); memcpy(dcb + 4, &baud, 4); memcpy(dcb + 8, &flags, 4);
    uint16_t lim = 2048; memcpy(dcb + 14, &lim, 2); memcpy(dcb + 16, &lim, 2);
    tcflag_t cs = t.c_cflag & CSIZE;
    dcb[18] = cs == CS5 ? 5 : cs == CS6 ? 6 : cs == CS7 ? 7 : 8;
    dcb[19] = (t.c_cflag & PARENB) ? ((t.c_cflag & PARODD) ? 1 : 2) : 0;
    dcb[20] = (t.c_cflag & CSTOPB) ? 2 : 0;
    dcb[21] = (char)t.c_cc[VSTART]; dcb[22] = (char)t.c_cc[VSTOP];
    return 1;
}

static uint64_t rt_win_set_comm_state(uint64_t h, const uint8_t *dcb) {
    int fd = rt_comm_fd(h);
    if (fd < 0) return 0;
    if (!dcb) { g_last_error = 87; return 0; }
    uint32_t baud = 0, flags = 0;
    memcpy(&baud, dcb + 4, 4); memcpy(&flags, dcb + 8, 4);
    uint8_t bytesize = dcb[18], parity = dcb[19], stop = dcb[20];
    speed_t sp;
    if (!rt_baud_to_speed(baud, &sp) || bytesize < 5 || bytesize > 8 || parity > 2 || stop == 1 || stop > 2) {
        g_last_error = 87; return 0; /* mark/space parity and 1.5 stop bits have no termios form */
    }
    struct termios t;
    if (tcgetattr(fd, &t) != 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
    cfmakeraw(&t);
    cfsetispeed(&t, sp); cfsetospeed(&t, sp);
    t.c_cflag &= ~(tcflag_t)(CSIZE | PARENB | PARODD | CSTOPB);
    t.c_cflag |= CREAD | CLOCAL;
    t.c_cflag |= bytesize == 5 ? CS5 : bytesize == 6 ? CS6 : bytesize == 7 ? CS7 : CS8;
    if (parity) { t.c_cflag |= PARENB; if (parity == 1) t.c_cflag |= PARODD; }
    if (stop == 2) t.c_cflag |= CSTOPB;
#ifdef CRTSCTS
    if ((flags & 4u) || ((flags >> 12) & 3u) == 2u) t.c_cflag |= CRTSCTS; else t.c_cflag &= ~(tcflag_t)CRTSCTS;
#endif
    if (flags & 0x100u) t.c_iflag |= IXON; else t.c_iflag &= ~(tcflag_t)IXON;
    if (flags & 0x200u) t.c_iflag |= IXOFF; else t.c_iflag &= ~(tcflag_t)IXOFF;
    if (dcb[21]) t.c_cc[VSTART] = dcb[21];
    if (dcb[22]) t.c_cc[VSTOP] = dcb[22];
    if (tcsetattr(fd, TCSANOW, &t) != 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
    /* A device may adjust settings it can't do (a pseudo-terminal forces 8N1): check, so success
       means the line really runs this way. */
    struct termios now;
    tcflag_t keep = CSIZE | PARENB | PARODD | CSTOPB;
    if (tcgetattr(fd, &now) != 0 || (now.c_cflag & keep) != (t.c_cflag & keep) || cfgetospeed(&now) != sp) {
        g_last_error = 87;
        return 0;
    }
    return 1;
}

/* COMMTIMEOUTS map onto VMIN/VTIME: (MAXDWORD, 0, 0) returns at once with what is there, a
   total read timeout becomes VTIME (tenths of a second, at most 25.5 s), anything else waits
   for a byte. shortcut: per-byte multipliers and write timeouts are kept but not applied;
   drive reads with poll() if an app depends on them. */
static uint32_t g_comm_timeouts[1024][5];
static uint64_t rt_win_set_comm_timeouts(uint64_t h, const uint32_t *to) {
    int fd = rt_comm_fd(h);
    if (fd < 0) return 0;
    if (!to) { g_last_error = 87; return 0; }
    struct termios t;
    if (tcgetattr(fd, &t) != 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
    if (to[0] == 0xFFFFFFFFu && to[1] == 0 && to[2] == 0) { t.c_cc[VMIN] = 0; t.c_cc[VTIME] = 0; }
    else if (to[2] > 0 || to[1] > 0) { uint32_t ds = (to[2] + 99) / 100; t.c_cc[VMIN] = 0; t.c_cc[VTIME] = (cc_t)(ds > 255 ? 255 : ds ? ds : 1); }
    else { t.c_cc[VMIN] = 1; t.c_cc[VTIME] = 0; }
    if (tcsetattr(fd, TCSANOW, &t) != 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
    if (fd < 1024) memcpy(g_comm_timeouts[fd], to, 20);
    return 1;
}

static uint64_t rt_win_get_comm_timeouts(uint64_t h, uint32_t *to) {
    int fd = rt_comm_fd(h);
    if (fd < 0) return 0;
    if (!to) { g_last_error = 87; return 0; }
    if (fd < 1024) memcpy(to, g_comm_timeouts[fd], 20); else memset(to, 0, 20);
    return 1;
}

static uint64_t rt_win_escape_comm(uint64_t h, uint32_t fn) {
    int fd = rt_comm_fd(h);
    if (fd < 0) return 0;
    int bits, rc;
    switch (fn) {
    case 1: rc = tcflow(fd, TCIOFF); break;                       /* SETXOFF */
    case 2: rc = tcflow(fd, TCION); break;                        /* SETXON */
    case 3: bits = TIOCM_RTS; rc = ioctl(fd, TIOCMBIS, &bits); break;
    case 4: bits = TIOCM_RTS; rc = ioctl(fd, TIOCMBIC, &bits); break;
    case 5: bits = TIOCM_DTR; rc = ioctl(fd, TIOCMBIS, &bits); break;
    case 6: bits = TIOCM_DTR; rc = ioctl(fd, TIOCMBIC, &bits); break;
    case 8: rc = ioctl(fd, TIOCSBRK, 0); break;                   /* SETBREAK */
    case 9: rc = ioctl(fd, TIOCCBRK, 0); break;                   /* CLRBREAK */
    default: g_last_error = 87; return 0;
    }
    if (rc != 0) { g_last_error = (errno == ENOTTY || errno == EINVAL) ? 1u : rt_errno_to_win32(errno); return 0; } /* ERROR_INVALID_FUNCTION */
    return 1;
}

static uint64_t rt_win_comm_modem_status(uint64_t h, uint32_t *st) {
    int fd = rt_comm_fd(h);
    if (fd < 0) return 0;
    int bits = 0;
    if (!st) { g_last_error = 87; return 0; }
    if (ioctl(fd, TIOCMGET, &bits) != 0) { g_last_error = (errno == ENOTTY || errno == EINVAL) ? 1u : rt_errno_to_win32(errno); return 0; }
    *st = ((bits & TIOCM_CTS) ? 0x10u : 0) | ((bits & TIOCM_DSR) ? 0x20u : 0) | ((bits & TIOCM_RI) ? 0x40u : 0) | ((bits & TIOCM_CD) ? 0x80u : 0);
    return 1;
}

static uint64_t rt_win_purge_comm(uint64_t h, uint32_t flags) {
    int fd = rt_comm_fd(h);
    if (fd < 0) return 0;
    bool tx = (flags & 5u) != 0, rx = (flags & 0xAu) != 0;
    if (tcflush(fd, tx && rx ? TCIOFLUSH : tx ? TCOFLUSH : TCIFLUSH) != 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
    return 1;
}

/* ClearCommError: no line errors are reported by termios; COMSTAT gets the queue sizes. */
static uint64_t rt_win_clear_comm_error(uint64_t h, uint32_t *errors, uint32_t *stat) {
    int fd = rt_comm_fd(h);
    if (fd < 0) return 0;
    if (errors) *errors = 0;
    if (stat) {
        int in = 0, out = 0;
        ioctl(fd, FIONREAD, &in);
#ifdef TIOCOUTQ
        ioctl(fd, TIOCOUTQ, &out);
#endif
        stat[0] = 0; stat[1] = (uint32_t)in; stat[2] = (uint32_t)out;
    }
    return 1;
}

/* BuildCommDCB: "baud=9600 parity=N data=8 stop=1 xon=off" or the MODE form "9600,n,8,1". */
static uint64_t rt_win_build_comm_dcb(const char *def, uint8_t *dcb) {
    if (!def || !dcb) { g_last_error = 87; return 0; }
    uint32_t baud = 0, flags = 1u | (1u << 4) | (1u << 12);
    int data = 8, parity = 0, stop = 0;
    char buf[256]; snprintf(buf, sizeof(buf), "%s", def);
    for (char *p = buf; *p; p++) *p = (char)tolower((unsigned char)*p);
    const char *s = buf;
    while (*s == ' ' || *s == '\t') s++;
    if (strncmp(s, "com", 3) == 0) { while (*s && *s != ':' && *s != ' ') s++; if (*s == ':') s++; }
    if (strchr(s, '=')) {
        char *save = NULL;
        for (char *tok = strtok_r((char*)s, " \t", &save); tok; tok = strtok_r(NULL, " \t", &save)) {
            char *eq = strchr(tok, '=');
            if (!eq) { g_last_error = 87; return 0; }
            *eq = '\0';
            const char *k = tok, *v = eq + 1;
            if (!strcmp(k, "baud")) baud = (uint32_t)strtoul(v, NULL, 10);
            else if (!strcmp(k, "parity")) parity = v[0] == 'o' ? 1 : v[0] == 'e' ? 2 : v[0] == 'm' ? 3 : v[0] == 's' ? 4 : 0;
            else if (!strcmp(k, "data")) data = atoi(v);
            else if (!strcmp(k, "stop")) stop = !strcmp(v, "2") ? 2 : !strcmp(v, "1.5") ? 1 : 0;
            else if (!strcmp(k, "xon")) { if (!strcmp(v, "on")) flags |= 0x300u; }
            else if (!strcmp(k, "rts")) { flags &= ~(3u << 12); if (!strcmp(v, "hs")) flags |= 2u << 12 | 4u; else if (!strcmp(v, "on")) flags |= 1u << 12; }
            else if (!strcmp(k, "dtr")) { flags &= ~(3u << 4); if (!strcmp(v, "hs")) flags |= 2u << 4 | 8u; else if (!strcmp(v, "on")) flags |= 1u << 4; }
            else if (strcmp(k, "to") && strcmp(k, "odsr") && strcmp(k, "octs") && strcmp(k, "idsr")) { g_last_error = 87; return 0; }
        }
    } else {
        char p = 'n'; char st[4] = "1";
        int n = sscanf(s, "%u,%c,%d,%3s", &baud, &p, &data, st);
        if (n < 1) { g_last_error = 87; return 0; }
        parity = p == 'o' ? 1 : p == 'e' ? 2 : p == 'm' ? 3 : p == 's' ? 4 : 0;
        stop = !strcmp(st, "2") ? 2 : !strcmp(st, "1.5") ? 1 : 0;
    }
    if (baud && baud < 1000 && baud % 10 == 0 && baud != 300 && baud != 600) baud *= 10; /* MODE abbreviations: 96 = 9600 */
    if (data < 5 || data > 8) { g_last_error = 87; return 0; }
    if (parity) flags |= 2u;
    uint32_t len = 28;
    memcpy(dcb, &len, 4); memcpy(dcb + 4, &baud, 4); memcpy(dcb + 8, &flags, 4);
    dcb[18] = (uint8_t)data; dcb[19] = (uint8_t)parity; dcb[20] = (uint8_t)stop;
    return 1;
}
"##;

/// Lowering bodies for the serial port calls.
pub fn api_body(sym: &str) -> Option<&'static str> {
    Some(match sym {
        "rt_api_get_comm_state" => {
            "c->rax = rt_win_get_comm_state(c->rcx, (uint8_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_set_comm_state" => {
            "c->rax = rt_win_set_comm_state(c->rcx, (const uint8_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_get_comm_timeouts" => {
            "c->rax = rt_win_get_comm_timeouts(c->rcx, (uint32_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_set_comm_timeouts" => {
            "c->rax = rt_win_set_comm_timeouts(c->rcx, (const uint32_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_escape_comm_function" => "c->rax = rt_win_escape_comm(c->rcx, (uint32_t)c->rdx);",
        "rt_api_set_comm_break" => "c->rax = rt_win_escape_comm(c->rcx, 8);",
        "rt_api_clear_comm_break" => "c->rax = rt_win_escape_comm(c->rcx, 9);",
        "rt_api_get_comm_modem_status" => {
            "c->rax = rt_win_comm_modem_status(c->rcx, (uint32_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_purge_comm" => "c->rax = rt_win_purge_comm(c->rcx, (uint32_t)c->rdx);",
        "rt_api_clear_comm_error" => {
            "c->rax = rt_win_clear_comm_error(c->rcx, (uint32_t*)(uintptr_t)c->rdx, (uint32_t*)(uintptr_t)c->r8);"
        }
        "rt_api_setup_comm" => {
            "c->rax = rt_comm_fd(c->rcx) >= 0 ? 1 : 0; /* queue sizes are recommendations */"
        }
        "rt_api_build_comm_dcb_a" => {
            "c->rax = rt_win_build_comm_dcb((const char*)(uintptr_t)c->rcx, (uint8_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_build_comm_dcb_w" => {
            "RT_W2U(_d, c->rcx, 0); c->rax = rt_win_build_comm_dcb(_d, (uint8_t*)(uintptr_t)c->rdx);"
        }
        _ => return None,
    })
}
