/* ============================ wininet.dll: HTTP over NSURLSession ============================
   Handles are an Internet session (InternetOpen), a connection to a server (InternetConnect) and
   requests (HttpOpenRequest, InternetOpenUrl). A request runs when it is sent (or opened from a
   URL) and waits for the whole response, as WinINet does in synchronous mode; InternetReadFile
   then reads the body and HttpQueryInfo the status and headers.
   shortcut: the body is buffered whole and asynchronous mode (INTERNET_FLAG_ASYNC) is refused;
   stream the body when an app downloads files too large to hold. Off macOS every call fails
   with ERROR_INTERNET_INTERNAL_ERROR. */

#define RT_INET_MAGIC 0x494E4554u
#define RT_ERROR_INTERNET_INTERNAL_ERROR 12004u
#define RT_ERROR_INTERNET_INVALID_OPTION 12009u
#define RT_ERROR_INTERNET_INCORRECT_HANDLE_TYPE 12018u
#define RT_ERROR_HTTP_HEADER_NOT_FOUND 12150u

typedef struct RtInet {
    uint32_t magic;
    int kind;                 /* 1 session, 2 connection, 3 request */
    struct RtInet *parent;
    uint16_t *agent, *server, *verb, *object;
    uint32_t port;
    bool secure;
    uint32_t timeout_ms;
    /* a request's response */
    bool done;
    uint32_t status;
    uint8_t *body; size_t len, pos;
    char *headers;            /* "Name: value\r\n" lines */
} RtInet;

static RtInet *rt_inet(uint64_t h, int kind) {
    RtInet *i = h ? (RtInet *)(uintptr_t)h : NULL;
    if (!i || i->magic != RT_INET_MAGIC) { g_last_error = 6; return NULL; }
    if (kind && i->kind != kind) { g_last_error = RT_ERROR_INTERNET_INCORRECT_HANDLE_TYPE; return NULL; }
    return i;
}
static uint16_t *rt_inet_wdup(const void *s, bool wide) {
    if (!s) return NULL;
    return wide ? rt_gui_wdup((const uint16_t *)s, -1) : rt_gui_a2w((const char *)s, -1);
}

#ifdef __APPLE__
/* Runs the request and stores the response. `headers` are extra request headers in Windows
   form (CRLF-separated lines). Returns false with g_last_error set. */
static bool rt_inet_run(RtInet *r, const char *url_utf8, const char *verb, const char *headers, const void *body, size_t blen) {
    @autoreleasepool {
        NSURL *url = [NSURL URLWithString:[NSString stringWithUTF8String:url_utf8]];
        if (!url) { g_last_error = 12006; return false; } /* ERROR_INTERNET_UNRECOGNIZED_SCHEME */
        NSMutableURLRequest *req = [NSMutableURLRequest requestWithURL:url];
        [req setHTTPMethod:[NSString stringWithUTF8String:verb ? verb : "GET"]];
        if (r->timeout_ms) [req setTimeoutInterval:r->timeout_ms / 1000.0];
        RtInet *s = r;
        while (s && s->kind != 1) s = s->parent;
        if (s && s->agent) {
            char *a = rt_gui_w2a(s->agent, -1);
            [req setValue:[NSString stringWithUTF8String:a] forHTTPHeaderField:@"User-Agent"];
            free(a);
        }
        if (headers) {
            for (NSString *line in [[NSString stringWithUTF8String:headers] componentsSeparatedByString:@"\r\n"]) {
                NSRange c = [line rangeOfString:@":"];
                if (c.location == NSNotFound) continue;
                NSString *k = [[line substringToIndex:c.location] stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]];
                NSString *v = [[line substringFromIndex:c.location + 1] stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]];
                [req setValue:v forHTTPHeaderField:k];
            }
        }
        if (body && blen) [req setHTTPBody:[NSData dataWithBytes:body length:blen]];
        __block NSData *data = nil;
        __block NSHTTPURLResponse *resp = nil;
        __block NSError *err = nil;
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        NSURLSessionDataTask *task = [[NSURLSession sharedSession] dataTaskWithRequest:req
            completionHandler:^(NSData *d, NSURLResponse *rs, NSError *e) {
                data = d; resp = [rs isKindOfClass:[NSHTTPURLResponse class]] ? (NSHTTPURLResponse *)rs : nil; err = e;
                dispatch_semaphore_signal(sem);
            }];
        [task resume];
        dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER);
        if (err || !resp) {
            long code = err ? (long)[err code] : 0;
            if (code == NSURLErrorTimedOut) g_last_error = 12002;                          /* ERROR_INTERNET_TIMEOUT */
            else if (code == NSURLErrorCannotFindHost || code == NSURLErrorDNSLookupFailed) g_last_error = 12007; /* NAME_NOT_RESOLVED */
            else if (code == NSURLErrorSecureConnectionFailed || code == NSURLErrorServerCertificateUntrusted) g_last_error = 12157; /* SECURITY_CHANNEL_ERROR */
            else g_last_error = 12029;                                                      /* ERROR_INTERNET_CANNOT_CONNECT */
            return false;
        }
        r->status = (uint32_t)[resp statusCode];
        free(r->body);
        r->len = [data length]; r->pos = 0;
        r->body = (uint8_t *)malloc(r->len ? r->len : 1);
        if (r->body && r->len) memcpy(r->body, [data bytes], r->len);
        NSMutableString *hs = [NSMutableString stringWithFormat:@"HTTP/1.1 %u\r\n", r->status];
        [[resp allHeaderFields] enumerateKeysAndObjectsUsingBlock:^(id k, id v, BOOL *stop) {
            (void)stop;
            [hs appendFormat:@"%@: %@\r\n", k, v];
        }];
        [hs appendString:@"\r\n"];
        free(r->headers);
        r->headers = strdup([hs UTF8String]);
        r->done = true;
        return true;
    }
}
#else
static bool rt_inet_run(RtInet *r, const char *url_utf8, const char *verb, const char *headers, const void *body, size_t blen) {
    (void)r; (void)url_utf8; (void)verb; (void)headers; (void)body; (void)blen;
    g_last_error = RT_ERROR_INTERNET_INTERNAL_ERROR;
    return false;
}
#endif

static RtInet *rt_inet_new(int kind, RtInet *parent) {
    RtInet *i = (RtInet *)rt_gui_xalloc(sizeof(RtInet));
    i->magic = RT_INET_MAGIC; i->kind = kind; i->parent = parent;
    if (parent) i->timeout_ms = parent->timeout_ms;
    return i;
}
/* InternetOpenW(agent, access type, proxy, proxy bypass, flags) */
RT_GUI_API(rt_api_internet_open_w) {
    if (GU(4) & 0x10000000u) { g_last_error = 87; GRET(0); return; } /* INTERNET_FLAG_ASYNC */
#ifndef __APPLE__
    g_last_error = RT_ERROR_INTERNET_INTERNAL_ERROR; GRET(0); return;
#endif
    RtInet *s = rt_inet_new(1, NULL);
    s->agent = rt_inet_wdup(GP(0), true);
    GRET((uint64_t)(uintptr_t)s);
}
/* InternetConnectW(session, server, port, user, password, service, flags, context) */
RT_GUI_API(rt_api_internet_connect_w) {
    RtInet *s = rt_inet(GA(0), 1);
    if (!s) { GRET(0); return; }
    if (!GP(1) || GU(5) != 3) { g_last_error = GP(1) ? 12008u : 87u; GRET(0); return; } /* HTTP only: INTERNET_SERVICE_HTTP 3 */
    RtInet *c2 = rt_inet_new(2, s);
    c2->server = rt_inet_wdup(GP(1), true);
    c2->port = GU(2) & 0xFFFFu;
    GRET((uint64_t)(uintptr_t)c2);
}
/* HttpOpenRequestW(connection, verb, object, version, referrer, accept types, flags, context) */
RT_GUI_API(rt_api_http_open_request_w) {
    RtInet *cn = rt_inet(GA(0), 2);
    if (!cn) { GRET(0); return; }
    RtInet *r = rt_inet_new(3, cn);
    r->verb = GP(1) ? rt_inet_wdup(GP(1), true) : rt_gui_a2w("GET", -1);
    r->object = GP(2) ? rt_inet_wdup(GP(2), true) : rt_gui_a2w("/", -1);
    r->secure = (GU(6) & 0x00800000u) != 0 || cn->port == 443; /* INTERNET_FLAG_SECURE */
    GRET((uint64_t)(uintptr_t)r);
}
/* HttpSendRequestA(request, headers, headers length, optional data, its length) */
RT_GUI_API(rt_api_http_send_request_a) {
    RtInet *r = rt_inet(GA(0), 3);
    if (!r) { GRET(0); return; }
    RtInet *cn = r->parent;
    char *server = rt_gui_w2a(cn->server, -1), *object = rt_gui_w2a(r->object, -1), *verb = rt_gui_w2a(r->verb, -1);
    uint32_t port = cn->port ? cn->port : (r->secure ? 443u : 80u);
    size_t ulen = strlen(server) + strlen(object) + 32;
    char *url = (char *)malloc(ulen);
    bool def = port == (r->secure ? 443u : 80u);
    if (url) {
        if (def) snprintf(url, ulen, "%s://%s%s%s", r->secure ? "https" : "http", server, object[0] == '/' ? "" : "/", object);
        else snprintf(url, ulen, "%s://%s:%u%s%s", r->secure ? "https" : "http", server, port, object[0] == '/' ? "" : "/", object);
    }
    char *hdr = NULL;
    if (GP(1)) {
        int32_t hl = GI(2);
        size_t n = hl < 0 ? strlen((const char *)GP(1)) : (size_t)hl;
        hdr = (char *)malloc(n + 1);
        if (hdr) { memcpy(hdr, GP(1), n); hdr[n] = 0; }
    }
    bool ok = url && rt_inet_run(r, url, verb, hdr, GP(3), GP(3) ? (size_t)GU(4) : 0);
    free(server); free(object); free(verb); free(url); free(hdr);
    GRET(ok);
}
/* InternetOpenUrlW(session, url, headers, headers length, flags, context) */
RT_GUI_API(rt_api_internet_open_url_w) {
    RtInet *s = rt_inet(GA(0), 1);
    if (!s) { GRET(0); return; }
    if (!GP(1)) { g_last_error = 87; GRET(0); return; }
    char *url = rt_gui_w2a((const uint16_t *)GP(1), -1);
    if (strncasecmp(url, "http://", 7) != 0 && strncasecmp(url, "https://", 8) != 0) { free(url); g_last_error = 12006; GRET(0); return; }
    char *hdr = NULL;
    if (GP(2)) {
        int32_t hl = GI(3);
        uint16_t *w = hl < 0 ? rt_gui_wdup((const uint16_t *)GP(2), -1) : rt_gui_wdup((const uint16_t *)GP(2), hl);
        hdr = rt_gui_w2a(w, -1);
        free(w);
    }
    RtInet *r = rt_inet_new(3, s);
    r->verb = rt_gui_a2w("GET", -1);
    bool ok = rt_inet_run(r, url, "GET", hdr, NULL, 0);
    free(url); free(hdr);
    if (!ok) { uint32_t e = g_last_error; r->magic = 0; free(r->verb); free(r); g_last_error = e; GRET(0); return; }
    GRET((uint64_t)(uintptr_t)r);
}
/* InternetReadFile(handle, buffer, bytes to read, bytes read) */
RT_GUI_API(rt_api_internet_read_file) {
    RtInet *r = rt_inet(GA(0), 3);
    uint8_t *got = (uint8_t *)GP(3);
    if (got) memset(got, 0, 4); /* cleared on failure too */
    if (!r || !got) { if (r) g_last_error = 87; GRET(0); return; }
    if (!r->done) { g_last_error = 12019; GRET(0); return; } /* ERROR_INTERNET_INCORRECT_HANDLE_STATE */
    size_t n = RT_MIN((size_t)GU(2), r->len - r->pos);
    if (n && !GP(1)) { g_last_error = 87; GRET(0); return; }
    if (n) memcpy(GP(1), r->body + r->pos, n);
    r->pos += n;
    uint32_t n32 = (uint32_t)n; memcpy(got, &n32, 4);
    GRET(1);
}
/* HttpQueryInfoW(request, info level, buffer, length in bytes, index) */
RT_GUI_API(rt_api_http_query_info_w) {
    RtInet *r = rt_inet(GA(0), 3);
    uint8_t *lenp = (uint8_t *)GP(3);
    if (!r || !lenp) { if (r) g_last_error = 87; GRET(0); return; }
    if (!r->done) { g_last_error = 12019; GRET(0); return; }
    uint32_t level = GU(1), what = level & 0xFFFFu, cap; memcpy(&cap, lenp, 4);
    bool number = (level & 0x20000000u) != 0; /* HTTP_QUERY_FLAG_NUMBER */
    char val[64]; const char *text = NULL;
    char *found = NULL;
    if (what == 19) { snprintf(val, sizeof(val), "%u", r->status); text = val; }            /* HTTP_QUERY_STATUS_CODE */
    else if (what == 22 || what == 21) text = r->headers;                                    /* RAW_HEADERS_CRLF, RAW_HEADERS */
    else {
        static const struct { uint32_t id; const char *name; } k[] = {
            { 1, "Content-Type" }, { 5, "Content-Length" }, { 9, "Date" }, { 11, "Last-Modified" },
            { 29, "Content-Encoding" }, { 33, "Location" }, { 37, "Server" }, { 43, "Set-Cookie" },
        };
        for (size_t i = 0; i < sizeof(k) / sizeof(k[0]) && !text; i++) {
            if (k[i].id != what || !r->headers) continue;
            size_t nl = strlen(k[i].name);
            for (const char *p = r->headers; *p;) {
                const char *e = strstr(p, "\r\n");
                if (!e) break;
                if ((size_t)(e - p) > nl && strncasecmp(p, k[i].name, nl) == 0 && p[nl] == ':') {
                    const char *v = p + nl + 1;
                    while (*v == ' ') v++;
                    found = strndup(v, (size_t)(e - v));
                    text = found;
                    break;
                }
                p = e + 2;
            }
        }
    }
    if (!text) { g_last_error = RT_ERROR_HTTP_HEADER_NOT_FOUND; GRET(0); return; }
    if (number) {
        if (cap < 4 || !GP(2)) { uint32_t need = 4; memcpy(lenp, &need, 4); free(found); g_last_error = 122; GRET(0); return; }
        uint32_t v = (uint32_t)strtoul(text, NULL, 10);
        memcpy(GP(2), &v, 4); free(found);
        uint32_t four = 4; memcpy(lenp, &four, 4);
        GRET(1);
        return;
    }
    uint16_t *w = rt_gui_a2w(text, -1);
    free(found);
    uint32_t units = (uint32_t)rt_wcslen16(w);
    if (what == 21) {
        /* HTTP_QUERY_RAW_HEADERS: each CRLF becomes a NUL, so the blank line that ends the
           headers is the list's extra NUL; the length leaves out that last one */
        uint32_t k = 0;
        for (uint32_t i = 0; i < units; i++) {
            if (w[i] == '\r' && i + 1 < units && w[i + 1] == '\n') { w[k++] = 0; i++; }
            else w[k++] = w[i];
        }
        units = k ? k - 1 : 0;
        w[units] = 0;
    }
    uint32_t need = (units + 1) * 2;
    if (!GP(2) || cap < need) { memcpy(lenp, &need, 4); free(w); g_last_error = 122; GRET(0); return; } /* ERROR_INSUFFICIENT_BUFFER */
    memcpy(GP(2), w, need);
    uint32_t got = units * 2; memcpy(lenp, &got, 4);
    free(w);
    GRET(1);
}
/* InternetSetOptionW(handle, option, buffer, length): timeouts are kept; other options are
   refused rather than ignored. */
RT_GUI_API(rt_api_internet_set_option_w) {
    uint32_t opt = GU(1);
    RtInet *i = GA(0) ? rt_inet(GA(0), 0) : NULL;
    if (GA(0) && !i) { GRET(0); return; }
    if (opt == 2 || opt == 5 || opt == 6) { /* CONNECT, SEND, RECEIVE timeouts in ms */
        if (!GP(2) || GU(3) < 4) { g_last_error = 87; GRET(0); return; }
        uint32_t v; memcpy(&v, GP(2), 4);
        if (i) i->timeout_ms = v;
        GRET(1);
        return;
    }
    g_last_error = RT_ERROR_INTERNET_INVALID_OPTION;
    GRET(0);
}
/* InternetGetLastResponseInfoA(error, buffer, length): the text of an FTP or Gopher server's last
   reply; HTTP keeps none, so it is empty. */
RT_GUI_API(rt_api_internet_get_last_response_info_a) {
    uint8_t *lenp = (uint8_t *)GP(2);
    if (!GP(0) || !lenp) { g_last_error = 87; GRET(0); return; }
    uint32_t z = 0, cap; memcpy(&cap, lenp, 4);
    memcpy(GP(0), &z, 4);
    if (GP(1) && cap) *(char *)GP(1) = 0;
    memcpy(lenp, &z, 4);
    GRET(1);
}
RT_GUI_API(rt_api_internet_close_handle) {
    RtInet *i = rt_inet(GA(0), 0);
    if (!i) { GRET(0); return; }
    i->magic = 0;
    free(i->agent); free(i->server); free(i->verb); free(i->object); free(i->body); free(i->headers);
    free(i);
    GRET(1);
}
