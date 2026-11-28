
/* ---- time: 64-bit time_t, Windows struct tm (9 ints) and the Windows time zone globals ---- */
#ifdef RT_ARCH_X86
/* In the arena, so x86 guests can take their addresses (rt_x86_crt_alloc sets the defaults). */
#define g_crt_timezone (g_x86_crt->timezone)
#define g_crt_daylight (g_x86_crt->daylight)
#define g_crt_dstbias (g_x86_crt->dstbias)
#define g_crt_tzname_std (g_x86_crt->tzname_std)
#define g_crt_tzname_dst (g_x86_crt->tzname_dst)
#else
static int32_t g_crt_timezone = 0;  /* seconds west of UTC, standard time */
static int32_t g_crt_daylight = 0;
static int32_t g_crt_dstbias = -3600;
static char g_crt_tzname_std[64] = "UTC";
static char g_crt_tzname_dst[64] = "UTC";
#endif
static uint64_t g_crt_tzname[2];
static uint64_t g_crt_start_ns = 0;
static _Thread_local int32_t g_crt_tm_buf[9];
static _Thread_local char g_crt_asctime_buf[32];
static _Thread_local uint16_t g_crt_wasctime_buf[32];

/* _tzset: the host's zone (TZ or the system setting), read through localtime like Windows reads
   TZ or GetTimeZoneInformation. */
static void rt_crt_tzset(void) {
    tzset();
    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    int year = t.tm_year;
    struct tm jan = { 0 }, jul = { 0 };
    jan.tm_year = year; jan.tm_mon = 0; jan.tm_mday = 1; jan.tm_hour = 12; jan.tm_isdst = -1;
    jul.tm_year = year; jul.tm_mon = 6; jul.tm_mday = 1; jul.tm_hour = 12; jul.tm_isdst = -1;
    time_t tj = mktime(&jan), tl = mktime(&jul);
    struct tm a, b;
    localtime_r(&tj, &a);
    localtime_r(&tl, &b);
    const struct tm *std = (a.tm_isdst > 0) ? &b : &a;
    const struct tm *dst = (a.tm_isdst > 0) ? &a : &b;
    g_crt_timezone = (int32_t)(-std->tm_gmtoff);
    g_crt_daylight = (a.tm_isdst > 0 || b.tm_isdst > 0) ? 1 : 0;
    g_crt_dstbias = g_crt_daylight ? (int32_t)(std->tm_gmtoff - dst->tm_gmtoff) : 0;
    if (g_crt_daylight == 0) g_crt_dstbias = -3600;
    snprintf(g_crt_tzname_std, sizeof(g_crt_tzname_std), "%s", std->tm_zone ? std->tm_zone : "");
    snprintf(g_crt_tzname_dst, sizeof(g_crt_tzname_dst), "%s", (g_crt_daylight && dst->tm_zone) ? dst->tm_zone : g_crt_tzname_std);
    g_crt_tzname[0] = (uint64_t)(uintptr_t)g_crt_tzname_std;
    g_crt_tzname[1] = (uint64_t)(uintptr_t)g_crt_tzname_dst;
}
static void rt_crt_init_time(void) {
    g_crt_start_ns = rt_monotonic_ns();
    rt_crt_tzset();
}

static void rt_crt_tm_to_win(const struct tm *t, int32_t *w) {
    w[0] = t->tm_sec; w[1] = t->tm_min; w[2] = t->tm_hour; w[3] = t->tm_mday; w[4] = t->tm_mon;
    w[5] = t->tm_year; w[6] = t->tm_wday; w[7] = t->tm_yday; w[8] = t->tm_isdst > 0 ? 1 : 0;
}
static void rt_crt_tm_from_win(const int32_t *w, struct tm *t) {
    memset(t, 0, sizeof(*t));
    t->tm_sec = w[0]; t->tm_min = w[1]; t->tm_hour = w[2]; t->tm_mday = w[3]; t->tm_mon = w[4];
    t->tm_year = w[5]; t->tm_wday = w[6]; t->tm_yday = w[7]; t->tm_isdst = w[8];
}
/* Windows converts times from 1970 to year 3000 (32-bit forms: to 2038). */
#define RT_CRT_TIME64_MAX 32535215999LL
static int rt_crt_conv_time(int64_t t, int32_t *out, bool local, bool t32) {
    if (!out) { rt_crt_fail(RT_WEINVAL); return RT_WEINVAL; }
    if (t < 0 || t > (t32 ? (int64_t)INT32_MAX : RT_CRT_TIME64_MAX)) {
        for (int i = 0; i < 9; i++) out[i] = -1;
        rt_crt_fail(RT_WEINVAL);
        return RT_WEINVAL;
    }
    time_t tt = (time_t)t;
    struct tm r;
    if (local) localtime_r(&tt, &r); else gmtime_r(&tt, &r);
    rt_crt_tm_to_win(&r, out);
    return 0;
}
static int32_t *rt_crt_conv_time_static(uint64_t ptr, bool local, bool t32) {
    if (!ptr) { rt_crt_fail(RT_WEINVAL); return NULL; }
    int64_t t = t32 ? (int64_t)(int32_t)rd32(ptr) : (int64_t)rd64(ptr);
    return rt_crt_conv_time(t, g_crt_tm_buf, local, t32) == 0 ? g_crt_tm_buf : NULL;
}
/* mktime: normalizes the guest tm in place; -1 before 1970 or past the range. */
static int64_t rt_crt_mktime(int32_t *w, bool utc, bool t32) {
    if (!w) { rt_crt_fail(RT_WEINVAL); return -1; }
    struct tm t;
    rt_crt_tm_from_win(w, &t);
    time_t r = utc ? timegm(&t) : mktime(&t);
    if (r == (time_t)-1 || r < 0 || (int64_t)r > (t32 ? (int64_t)INT32_MAX : RT_CRT_TIME64_MAX)) {
        rt_crt_fail(RT_WEINVAL);
        return -1;
    }
    rt_crt_tm_to_win(&t, w);
    return (int64_t)r;
}
/* asctime: "Wed Jan 02 02:03:55 1980\n" (Windows pads the day with a zero). */
static int rt_crt_asctime(const int32_t *w, char *out, size_t cap) {
    static const char days[] = "SunMonTueWedThuFriSat";
    static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    if (!w || !out || cap < 26) { if (out && cap) out[0] = 0; rt_crt_fail(RT_WEINVAL); return RT_WEINVAL; }
    if (w[6] < 0 || w[6] > 6 || w[4] < 0 || w[4] > 11 || w[3] < 1 || w[3] > 31 || w[2] < 0 || w[2] > 23 ||
        w[1] < 0 || w[1] > 59 || w[0] < 0 || w[0] > 60 || w[5] < 0 || w[5] > 8099) {
        out[0] = 0; rt_crt_fail(RT_WEINVAL); return RT_WEINVAL;
    }
    snprintf(out, cap, "%.3s %.3s %02d %02d:%02d:%02d %04d\n", days + 3 * w[6], months + 3 * w[4],
             w[3], w[2], w[1], w[0], w[5] + 1900);
    return 0;
}
static char *rt_crt_ctime(int64_t t, bool t32) {
    int32_t tm[9];
    if (rt_crt_conv_time(t, tm, true, t32) != 0) return NULL;
    if (rt_crt_asctime(tm, g_crt_asctime_buf, sizeof(g_crt_asctime_buf)) != 0) return NULL;
    return g_crt_asctime_buf;
}
static uint16_t *rt_crt_widen_ascii(const char *s, uint16_t *out) {
    if (!s) return NULL;
    size_t i = 0;
    for (; s[i]; i++) out[i] = (uint8_t)s[i];
    out[i] = 0;
    return out;
}

/* strftime with the Windows C locale: %c is "%m/%d/%y %H:%M:%S", %x "%m/%d/%y", %X "%H:%M:%S",
   '#' removes leading zeros (and gives the long date for %#c/%#x), %z and %Z are the zone. */
static size_t rt_crt_strftime(char *out, size_t cap, const char *fmt, const int32_t *w) {
    if (!out || cap == 0 || !fmt || !w) { rt_crt_fail(RT_WEINVAL); return 0; }
    struct tm t;
    rt_crt_tm_from_win(w, &t);
    static const char *const long_days[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
    static const char *const long_months[] = { "January", "February", "March", "April", "May", "June", "July",
                                               "August", "September", "October", "November", "December" };
    size_t n = 0;
    for (const char *p = fmt; *p; p++) {
        char piece[128];
        piece[0] = 0;
        if (*p != '%') { piece[0] = *p; piece[1] = 0; }
        else {
            p++;
            bool alt = false;
            if (*p == '#') { alt = true; p++; }
            char spec = *p;
            if (!spec) { out[0] = 0; rt_crt_fail(RT_WEINVAL); return 0; }
            switch (spec) {
            case 'c':
                if (alt) {
                    if (t.tm_wday < 0 || t.tm_wday > 6 || t.tm_mon < 0 || t.tm_mon > 11) { out[0] = 0; rt_crt_fail(RT_WEINVAL); return 0; }
                    snprintf(piece, sizeof(piece), "%s, %s %d, %d %d:%02d:%02d", long_days[t.tm_wday], long_months[t.tm_mon],
                             t.tm_mday, t.tm_year + 1900, t.tm_hour, t.tm_min, t.tm_sec);
                } else snprintf(piece, sizeof(piece), "%02d/%02d/%02d %02d:%02d:%02d", t.tm_mon + 1, t.tm_mday,
                                (t.tm_year + 1900) % 100, t.tm_hour, t.tm_min, t.tm_sec);
                break;
            case 'x':
                if (alt) {
                    if (t.tm_wday < 0 || t.tm_wday > 6 || t.tm_mon < 0 || t.tm_mon > 11) { out[0] = 0; rt_crt_fail(RT_WEINVAL); return 0; }
                    snprintf(piece, sizeof(piece), "%s, %s %d, %d", long_days[t.tm_wday], long_months[t.tm_mon], t.tm_mday, t.tm_year + 1900);
                } else snprintf(piece, sizeof(piece), "%02d/%02d/%02d", t.tm_mon + 1, t.tm_mday, (t.tm_year + 1900) % 100);
                break;
            case 'X': snprintf(piece, sizeof(piece), alt ? "%d:%02d:%02d" : "%02d:%02d:%02d", t.tm_hour, t.tm_min, t.tm_sec); break;
            case 'Z': snprintf(piece, sizeof(piece), "%s", (t.tm_isdst > 0) ? g_crt_tzname_dst : g_crt_tzname_std); break;
            case 'z': {
                long west = g_crt_timezone + ((t.tm_isdst > 0) ? g_crt_dstbias : 0);
                long east = -west / 60;
                snprintf(piece, sizeof(piece), "%c%02ld%02ld", east < 0 ? '-' : '+', labs(east) / 60, labs(east) % 60);
                break;
            }
            case 'a': case 'A': case 'b': case 'B': case 'h': case 'p': case 'n': case 't': case '%':
            case 'd': case 'e': case 'H': case 'I': case 'j': case 'm': case 'M': case 'S': case 'U':
            case 'w': case 'W': case 'y': case 'Y': case 'C': case 'D': case 'F': case 'g': case 'G':
            case 'r': case 'R': case 'T': case 'u': case 'V': {
                char f[3] = { '%', spec, 0 };
                struct tm tc = t;
                tc.tm_zone = NULL;
                size_t k = strftime(piece, sizeof(piece), f, &tc);
                piece[k] = 0;
                if (alt && strchr("dHIjmMSUwWyY", spec)) {
                    /* drop leading zeros, keeping at least one digit */
                    size_t z = 0;
                    while (piece[z] == '0' && piece[z + 1]) z++;
                    memmove(piece, piece + z, strlen(piece + z) + 1);
                }
                break;
            }
            default:
                out[0] = 0;
                rt_crt_fail(RT_WEINVAL);
                return 0;
            }
        }
        size_t l = strlen(piece);
        if (n + l + 1 > cap) { out[0] = 0; rt_crt_fail(RT_WERANGE); return 0; }
        memcpy(out + n, piece, l);
        n += l;
    }
    out[n] = 0;
    return n;
}
static size_t rt_crt_wcsftime(uint16_t *out, size_t cap, const uint16_t *wfmt, const int32_t *w) {
    if (!out || cap == 0 || !wfmt) { rt_crt_fail(RT_WEINVAL); return 0; }
    char *fmt = rt_crt_w2u(wfmt);
    if (!fmt) { rt_crt_fail(RT_WENOMEM); return 0; }
    size_t bcap = cap * 4 + 1;
    char *buf = (char *)malloc(bcap);
    size_t r = 0;
    if (buf) {
        size_t n = rt_crt_strftime(buf, bcap, fmt, w);
        if (n || !fmt[0]) {
            size_t need = rt_utf8_to_utf16_n(buf, -1, NULL, 0);
            if (need <= cap) { rt_utf8_to_utf16_n(buf, -1, out, cap); r = need - 1; }
            else { out[0] = 0; rt_crt_fail(RT_WERANGE); }
        }
        free(buf);
    }
    free(fmt);
    return r;
}

/* clock(): wall time since the process started in milliseconds (CLOCKS_PER_SEC 1000), which
   is what Windows measures. */
static int32_t rt_crt_clock(void) {
    return (int32_t)((rt_monotonic_ns() - g_crt_start_ns) / 1000000ULL);
}

/* _ftime: { time_t time; unsigned short millitm; short timezone (minutes west); short dstflag }. */
static void rt_crt_ftime(uint8_t *out, bool t32) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    time_t now = tv.tv_sec;
    struct tm t;
    localtime_r(&now, &t);
    uint16_t ms = (uint16_t)(tv.tv_usec / 1000);
    int16_t tz = (int16_t)(g_crt_timezone / 60);
    int16_t dst = (int16_t)(t.tm_isdst > 0 ? 1 : 0);
    if (t32) {
        int32_t s = (int32_t)now;
        memcpy(out, &s, 4); memcpy(out + 4, &ms, 2); memcpy(out + 6, &tz, 2); memcpy(out + 8, &dst, 2);
    } else {
        int64_t s = (int64_t)now;
        memcpy(out, &s, 8); memcpy(out + 8, &ms, 2); memcpy(out + 10, &tz, 2); memcpy(out + 12, &dst, 2);
    }
}

/* _utime(path, times): times NULL means now; times is { time_t actime, modtime }. */
static int rt_crt_utime_host(const char *host, int fd, uint64_t times, bool t32) {
    struct timespec ts[2];
    if (!times) {
        ts[0].tv_sec = 0; ts[0].tv_nsec = UTIME_NOW;
        ts[1] = ts[0];
    } else {
        ts[0].tv_sec = t32 ? (time_t)(int32_t)rd32(times) : (time_t)(int64_t)rd64(times);
        ts[1].tv_sec = t32 ? (time_t)(int32_t)rd32(times + 4) : (time_t)(int64_t)rd64(times + 8);
        ts[0].tv_nsec = ts[1].tv_nsec = 0;
        if (ts[0].tv_sec < 0 || ts[1].tv_sec < 0) { rt_crt_fail(RT_WEINVAL); return -1; }
    }
    int rc = host ? utimensat(AT_FDCWD, host, ts, 0) : futimens(fd, ts);
    if (rc != 0) { rt_crt_fail_host(errno); return -1; }
    return 0;
}
static int rt_crt_utime(const char *path, uint64_t times, bool t32) {
    char host[2048];
    if (!rt_crt_map_path(path, host, sizeof(host))) return -1;
    return rt_crt_utime_host(host, -1, times, t32);
}
