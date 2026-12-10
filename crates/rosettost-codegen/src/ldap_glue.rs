//! wldap32 (the Windows LDAP client) as LDAPv3 over a BSD socket: the synchronous bind, search
//! and unbind calls encode their requests in BER, the search filter string is parsed per
//! RFC 4515, and the results come back in the Windows structures (`LDAP`, the `LDAPMessage`
//! chain, the `BerElement` attribute iterator and `berval` arrays) with the layout of the
//! guest's architecture. Errors are LDAP codes, returned and kept per thread for
//! `LdapGetLastError`, with the Win32 code they map to in the thread's last error.

pub const GLUE_LDAP_C: &str = r#"
/* --- wldap32 --- */
#define RT_LDAP_MAGIC 0x4C444150u
#define RT_LDAPMSG_MAGIC 0x4C4D5347u
#define RT_LDAPBER_MAGIC 0x4C424552u

/* Offsets in the Windows structures the guest sees (winldap.h). */
#ifdef RT_ARCH_X86
#define RT_LDAP_PUB 160u
#define RT_LDAP_O_HOST 76u
#define RT_LDAP_O_VERSION 80u
#define RT_LDAP_O_DEREF 88u
#define RT_LDAP_O_TIMELIMIT 92u
#define RT_LDAP_O_SIZELIMIT 96u
#define RT_LDAP_O_ERRNO 100u
#define RT_LDAP_O_MSGID 112u
#define RT_LDAP_O_REFHOPLIMIT 152u
#define RT_LDAPMSG_PUB 44u
#define RT_LDAPMSG_O_CHAIN 12u
#define RT_LDAPMSG_O_CONN 24u
#define RT_LDAPMSG_O_RC 32u
#define RT_LDAPMSG_O_EOM 39u
#define RT_LDAP_PSZ 4u
#define RT_BERVAL_SIZE 8u
#else
#define RT_LDAP_PUB 184u
#define RT_LDAP_O_HOST 88u
#define RT_LDAP_O_VERSION 96u
#define RT_LDAP_O_DEREF 104u
#define RT_LDAP_O_TIMELIMIT 108u
#define RT_LDAP_O_SIZELIMIT 112u
#define RT_LDAP_O_ERRNO 116u
#define RT_LDAP_O_MSGID 136u
#define RT_LDAP_O_REFHOPLIMIT 176u
#define RT_LDAPMSG_PUB 72u
#define RT_LDAPMSG_O_CHAIN 16u
#define RT_LDAPMSG_O_CONN 40u
#define RT_LDAPMSG_O_RC 56u
#define RT_LDAPMSG_O_EOM 63u
#define RT_LDAP_PSZ 8u
#define RT_BERVAL_SIZE 16u
#endif

/* A pointer field the guest reads: a guest address on x86, where everything the glue hands out
   comes from the arena. */
static void rt_ldap_putp(uint8_t *d, const void *p) {
#ifdef RT_ARCH_X86
    uint32_t g = rt_x86_va_of(p); memcpy(d, &g, 4);
#else
    uint64_t g = (uint64_t)(uintptr_t)p; memcpy(d, &g, 8);
#endif
}
static void rt_ldap_put32(uint8_t *d, uint32_t v) { memcpy(d, &v, 4); }
static uint32_t rt_ldap_get32(const uint8_t *d) { uint32_t v; memcpy(&v, d, 4); return v; }

typedef struct RtLdap {
    uint8_t pub[RT_LDAP_PUB]; /* the Windows LDAP structure; the guest's handle points here */
    uint32_t magic;
    pthread_mutex_t mu;
    char *host;               /* host list as given ("a b:390"), also behind ld_host */
    uint32_t port;
    bool secure;
    int fd;                   /* -1 until the first operation connects */
    uint32_t next_id;
    uint32_t referrals;
    bool named_bind;          /* the connection is bound to a DN, not anonymous */
    bool lost_bind;           /* a bound connection was lost: searches wait for a new bind */
} RtLdap;

typedef struct { const uint8_t *p, *e; } RtBerCur;

typedef struct {
    const uint8_t *name; uint32_t name_len;
    RtBerCur vals;            /* the SET OF values */
} RtLdapAttr;

typedef struct RtLdapMsg {
    uint8_t pub[RT_LDAPMSG_PUB]; /* the Windows LDAPMessage */
    uint32_t magic, type;
    struct RtLdapMsg *chain;
    uint8_t *buf;             /* the message as received; dn and attrs point into it */
    const uint8_t *dn; uint32_t dn_len;
    uint32_t nattrs;
    RtLdapAttr *attrs;
} RtLdapMsg;

typedef struct {
    uint8_t pub[16];          /* BerElement is opaque to the guest */
    uint32_t magic;
    RtLdapMsg *msg;
    uint32_t next;
} RtLdapBer;

/* --- Errors --- */
/* LdapMapErrorToWin32 returns "the closest Win32 error code" for an LDAP code (Microsoft's
   LdapMapErrorToWin32 page). Each pair names where it comes from:
   - MS-ERREF: the table in [MS-ERREF] section 2.4, "LDAP Error to Win32 Error Mapping"
     (learn.microsoft.com/openspecs/windows_protocols/ms-erref), whose Win32 column is the
     value wldap32's LdapMapErrorToWin32 returns. That table puts LDAP_NO_RESULTS_RETURNED
     on 0x5d and LDAP_CONTROL_NOT_FOUND on 0x5e, the other way round from winldap.h and
     Microsoft's LDAP "Return Values" list, so those two pairs follow the names ("by name").
   - ADSI LDAP provider: Microsoft's "Win32 Error Codes" page for ADSI
     (learn.microsoft.com/windows/win32/adsi/win32-error-codes), for the four codes the
     MS-ERREF table leaves blank. No Microsoft page covers those for wldap32 itself.
   - Chosen: codes no Microsoft page maps give ERROR_DS_GENERIC_ERROR, which MS-ERREF uses
     for LDAP_OTHER and LDAP_LOCAL_ERROR, results that say no more than "it failed". */
static uint32_t rt_ldap_map_win32(uint32_t e) {
    switch (e) {
    case 0x00: return 0;     /* LDAP_SUCCESS: NO_ERROR (MS-ERREF) */
    case 0x01: return 110;   /* LDAP_OPERATIONS_ERROR: ERROR_OPEN_FAILED (MS-ERREF) */
    case 0x02: return 124;   /* LDAP_PROTOCOL_ERROR: ERROR_INVALID_LEVEL (MS-ERREF) */
    case 0x03: return 1460;  /* LDAP_TIMELIMIT_EXCEEDED: ERROR_TIMEOUT (MS-ERREF) */
    case 0x04: return 234;   /* LDAP_SIZELIMIT_EXCEEDED: ERROR_MORE_DATA (MS-ERREF) */
    case 0x05: return 8341;  /* LDAP_COMPARE_FALSE: ERROR_DS_GENERIC_ERROR (MS-ERREF) */
    case 0x06: return 8341;  /* LDAP_COMPARE_TRUE: ERROR_DS_GENERIC_ERROR (MS-ERREF) */
    case 0x07: return 5;     /* LDAP_AUTH_METHOD_NOT_SUPPORTED: ERROR_ACCESS_DENIED (MS-ERREF) */
    case 0x08: return 5;     /* LDAP_STRONG_AUTH_REQUIRED: ERROR_ACCESS_DENIED (MS-ERREF) */
    case 0x09: return 234;   /* LDAP_PARTIAL_RESULTS: ERROR_MORE_DATA (MS-ERREF) */
    case 0x0a: return 8235;  /* LDAP_REFERRAL: ERROR_DS_REFERRAL, ADSI LDAP provider (no wldap32-specific source) */
    case 0x0b: return 1816;  /* LDAP_ADMIN_LIMIT_EXCEEDED: ERROR_NOT_ENOUGH_QUOTA (MS-ERREF) */
    case 0x0c: return 1003;  /* LDAP_UNAVAILABLE_CRIT_EXTENSION: ERROR_CAN_NOT_COMPLETE (MS-ERREF) */
    case 0x0d: return 8237;  /* LDAP_CONFIDENTIALITY_REQUIRED: ERROR_DS_CONFIDENTIALITY_REQUIRED, ADSI LDAP provider (no wldap32-specific source) */
    case 0x10: return 87;    /* LDAP_NO_SUCH_ATTRIBUTE: ERROR_INVALID_PARAMETER (MS-ERREF) */
    case 0x11: return 8341;  /* LDAP_UNDEFINED_TYPE: ERROR_DS_GENERIC_ERROR (MS-ERREF) */
    case 0x12: return 87;    /* LDAP_INAPPROPRIATE_MATCHING: ERROR_INVALID_PARAMETER (MS-ERREF) */
    case 0x13: return 87;    /* LDAP_CONSTRAINT_VIOLATION: ERROR_INVALID_PARAMETER (MS-ERREF) */
    case 0x14: return 183;   /* LDAP_ATTRIBUTE_OR_VALUE_EXISTS: ERROR_ALREADY_EXISTS (MS-ERREF) */
    case 0x15: return 123;   /* LDAP_INVALID_SYNTAX: ERROR_INVALID_NAME (MS-ERREF) */
    case 0x20: return 2;     /* LDAP_NO_SUCH_OBJECT: ERROR_FILE_NOT_FOUND (MS-ERREF) */
    case 0x21: return 8341;  /* LDAP_ALIAS_PROBLEM: ERROR_DS_GENERIC_ERROR (MS-ERREF) */
    case 0x22: return 87;    /* LDAP_INVALID_DN_SYNTAX: ERROR_INVALID_PARAMETER (MS-ERREF) */
    case 0x23: return 8341;  /* LDAP_IS_LEAF: ERROR_DS_GENERIC_ERROR (MS-ERREF) */
    case 0x24: return 8341;  /* LDAP_ALIAS_DEREF_PROBLEM: ERROR_DS_GENERIC_ERROR (MS-ERREF) */
    case 0x30: return 5;     /* LDAP_INAPPROPRIATE_AUTH: ERROR_ACCESS_DENIED (MS-ERREF) */
    case 0x31: return 1326;  /* LDAP_INVALID_CREDENTIALS: ERROR_LOGON_FAILURE (MS-ERREF) */
    case 0x32: return 5;     /* LDAP_INSUFFICIENT_RIGHTS: ERROR_ACCESS_DENIED (MS-ERREF) */
    case 0x33: return 170;   /* LDAP_BUSY: ERROR_BUSY (MS-ERREF) */
    case 0x34: return 55;    /* LDAP_UNAVAILABLE: ERROR_DEV_NOT_EXIST (MS-ERREF) */
    case 0x35: return 1003;  /* LDAP_UNWILLING_TO_PERFORM: ERROR_CAN_NOT_COMPLETE (MS-ERREF) */
    case 0x36: return 8341;  /* LDAP_LOOP_DETECT: ERROR_DS_GENERIC_ERROR (MS-ERREF) */
    case 0x3c: return 8261;  /* LDAP_SORT_CONTROL_MISSING: ERROR_DS_SORT_CONTROL_MISSING (MS-ERREF) */
    case 0x3d: return 8262;  /* LDAP_OFFSET_RANGE_ERROR: ERROR_DS_OFFSET_RANGE_ERROR (MS-ERREF) */
    case 0x40: return 87;    /* LDAP_NAMING_VIOLATION: ERROR_INVALID_PARAMETER (MS-ERREF) */
    case 0x41: return 87;    /* LDAP_OBJECT_CLASS_VIOLATION: ERROR_INVALID_PARAMETER (MS-ERREF) */
    case 0x42: return 1003;  /* LDAP_NOT_ALLOWED_ON_NONLEAF: ERROR_CAN_NOT_COMPLETE (MS-ERREF) */
    case 0x43: return 5;     /* LDAP_NOT_ALLOWED_ON_RDN: ERROR_ACCESS_DENIED (MS-ERREF) */
    case 0x44: return 183;   /* LDAP_ALREADY_EXISTS: ERROR_ALREADY_EXISTS (MS-ERREF) */
    case 0x45: return 5;     /* LDAP_NO_OBJECT_CLASS_MODS: ERROR_ACCESS_DENIED (MS-ERREF) */
    case 0x46: return 122;   /* LDAP_RESULTS_TOO_LARGE: ERROR_INSUFFICIENT_BUFFER (MS-ERREF) */
    case 0x47: return 1003;  /* LDAP_AFFECTS_MULTIPLE_DSAS: ERROR_CAN_NOT_COMPLETE (MS-ERREF) */
    case 0x50: return 8341;  /* LDAP_OTHER: ERROR_DS_GENERIC_ERROR (MS-ERREF) */
    case 0x51: return 58;    /* LDAP_SERVER_DOWN: ERROR_BAD_NET_RESP (MS-ERREF) */
    case 0x52: return 8341;  /* LDAP_LOCAL_ERROR: ERROR_DS_GENERIC_ERROR (MS-ERREF) */
    case 0x53: return 59;    /* LDAP_ENCODING_ERROR: ERROR_UNEXP_NET_ERR (MS-ERREF) */
    case 0x54: return 59;    /* LDAP_DECODING_ERROR: ERROR_UNEXP_NET_ERR (MS-ERREF) */
    case 0x55: return 1053;  /* LDAP_TIMEOUT: ERROR_SERVICE_REQUEST_TIMEOUT (MS-ERREF) */
    case 0x56: return 1323;  /* LDAP_AUTH_UNKNOWN: ERROR_WRONG_PASSWORD (MS-ERREF) */
    case 0x57: return 87;    /* LDAP_FILTER_ERROR: ERROR_INVALID_PARAMETER (MS-ERREF) */
    case 0x58: return 1223;  /* LDAP_USER_CANCELLED: ERROR_CANCELLED (MS-ERREF) */
    case 0x59: return 87;    /* LDAP_PARAM_ERROR: ERROR_INVALID_PARAMETER (MS-ERREF) */
    case 0x5a: return 8;     /* LDAP_NO_MEMORY: ERROR_NOT_ENOUGH_MEMORY (MS-ERREF) */
    case 0x5b: return 1225;  /* LDAP_CONNECT_ERROR: ERROR_CONNECTION_REFUSED (MS-ERREF) */
    case 0x5c: return 1003;  /* LDAP_NOT_SUPPORTED: ERROR_CAN_NOT_COMPLETE (MS-ERREF) */
    case 0x5d: return 1168;  /* LDAP_CONTROL_NOT_FOUND: ERROR_NOT_FOUND (MS-ERREF, by name) */
    case 0x5e: return 234;   /* LDAP_NO_RESULTS_RETURNED: ERROR_MORE_DATA (MS-ERREF, by name) */
    case 0x5f: return 234;   /* LDAP_MORE_RESULTS_TO_RETURN: ERROR_MORE_DATA (MS-ERREF) */
    case 0x60: return 8259;  /* LDAP_CLIENT_LOOP: ERROR_DS_CLIENT_LOOP, ADSI LDAP provider (no wldap32-specific source) */
    case 0x61: return 8260;  /* LDAP_REFERRAL_LIMIT_EXCEEDED: ERROR_DS_REFERRAL_LIMIT_EXCEEDED, ADSI LDAP provider (no wldap32-specific source) */
    /* LDAP_SASL_BIND_IN_PROGRESS (0x0e), LDAP_VIRTUAL_LIST_VIEW_ERROR (0x4c) and codes
       without a meaning: ERROR_DS_GENERIC_ERROR (chosen, no Microsoft source). */
    default: return 8341;
    }
}

/* ldap_err2string texts, written from the result descriptions in RFC 4511 (section 4.1.9 and
   appendix A) and, for the client's own errors (0x51 and up) and the codes RFC 4511 doesn't
   define, from Microsoft's LDAP "Return Values" list. A code without a meaning gets
   "Unknown LDAP error" rather than NULL or an empty string: Microsoft's ldap_err2string page
   says to pass it any LDAP code, and callers often print the result without checking it. */
static const char *rt_ldap_err2string(uint32_t e) {
    switch (e) {
    /* Server results (RFC 4511). */
    case 0x00: return "Success";
    case 0x01: return "Operations error: the request is out of sequence";
    case 0x02: return "A protocol error occurred";
    case 0x03: return "The time limit for the operation was exceeded";
    case 0x04: return "The size limit for the operation was exceeded";
    case 0x05: return "The compared value does not match";
    case 0x06: return "The compared value matches";
    case 0x07: return "The authentication method is not supported";
    case 0x08: return "A stronger authentication method is required";
    case 0x09: return "Partial results and referrals were returned";
    case 0x0a: return "The server returned a referral to another server";
    case 0x0b: return "An administrative limit on the server was exceeded";
    case 0x0c: return "A critical control is not available on the server";
    case 0x0d: return "The server requires a confidential connection";
    case 0x0e: return "The SASL bind needs another step";
    case 0x10: return "The attribute does not exist in the entry";
    case 0x11: return "The attribute type is not defined";
    case 0x12: return "The matching rule does not apply to the attribute";
    case 0x13: return "A constraint on an attribute value was violated";
    case 0x14: return "The attribute or value already exists";
    case 0x15: return "The attribute value has an invalid syntax";
    case 0x20: return "The object does not exist";
    case 0x21: return "An alias is not valid";
    case 0x22: return "The distinguished name has an invalid syntax";
    case 0x23: return "The object is a leaf";
    case 0x24: return "An alias could not be dereferenced";
    case 0x30: return "The authentication is not appropriate for the request";
    case 0x31: return "The credentials are not valid";
    case 0x32: return "The caller has insufficient access rights";
    case 0x33: return "The server is busy";
    case 0x34: return "The server is unavailable";
    case 0x35: return "The server is unwilling to perform the operation";
    case 0x36: return "The server detected a loop";
    case 0x3c: return "The server requires a sort control for this search";
    case 0x3d: return "The requested offset is out of range";
    case 0x40: return "The name violates the naming rules";
    case 0x41: return "The change violates the object class rules";
    case 0x42: return "The operation is not allowed on an object that has children";
    case 0x43: return "The operation is not allowed on the relative distinguished name";
    case 0x44: return "The object already exists";
    case 0x45: return "The object class of the entry cannot be changed";
    case 0x46: return "The results are too large";
    case 0x47: return "The operation would affect more than one directory server";
    case 0x4c: return "The virtual list view operation failed";
    case 0x50: return "Other error";
    /* Errors the client itself returns. */
    case 0x51: return "The LDAP server cannot be reached";
    case 0x52: return "A local error occurred in the client";
    case 0x53: return "The request could not be encoded";
    case 0x54: return "The response could not be decoded";
    case 0x55: return "The operation timed out";
    case 0x56: return "An unknown authentication error occurred";
    case 0x57: return "The search filter is not valid";
    case 0x58: return "The operation was canceled";
    case 0x59: return "A parameter is not valid";
    case 0x5a: return "Out of memory";
    case 0x5b: return "The connection to the server could not be made";
    case 0x5c: return "The operation is not supported";
    case 0x5d: return "The control was not found";
    case 0x5e: return "No results were returned";
    case 0x5f: return "More results are to come";
    case 0x60: return "A loop was detected while following referrals";
    case 0x61: return "The referral hop limit was exceeded";
    default: return "Unknown LDAP error";
    }
}
static const uint16_t *rt_ldap_err2string_w(uint32_t e) {
    static _Thread_local uint16_t buf[96];
    rt_utf8_to_utf16_n(rt_ldap_err2string(e), -1, buf, 96);
    return buf;
}

/* LdapGetLastError reports the LDAP code of the thread's last LDAP call; a failure also sets
   the thread's last error to the Win32 code it maps to. */
static _Thread_local uint32_t g_ldap_last_error;
static uint32_t rt_ldap_result(RtLdap *ld, uint32_t e) {
    g_ldap_last_error = e;
    if (ld) rt_ldap_put32(ld->pub + RT_LDAP_O_ERRNO, e);
    if (e) g_last_error = rt_ldap_map_win32(e);
    return e;
}

/* Defaults for new sessions, set by ldap_set_option on a NULL session. Windows starts
   sessions on LDAP version 2 (winldap.h's LDAP_VERSION). */
static pthread_mutex_t g_ldap_defaults_mu = PTHREAD_MUTEX_INITIALIZER;
static uint32_t g_ldap_def_version = 2, g_ldap_def_deref = 0, g_ldap_def_sizelimit = 0, g_ldap_def_timelimit = 0, g_ldap_def_referrals = 1;

static bool rt_ldap_valid(RtLdap *ld) { return ld && ld->magic == RT_LDAP_MAGIC; }
static bool rt_ldap_msg_valid(RtLdapMsg *m) { return m && m->magic == RT_LDAPMSG_MAGIC; }

static char *rt_ldap_strndup(const void *s, size_t n) {
    char *d = (char*)malloc(n + 1);
    if (d) { memcpy(d, s, n); d[n] = '\0'; }
    return d;
}
static char *rt_ldap_w2u(const uint16_t *w) {
    if (!w) return NULL;
    size_t n = 0; while (w[n]) n++;
    char *s = (char*)malloc(n * 3 + 1);
    if (s && !rt_utf16_to_utf8(w, s, n * 3 + 1)) { free(s); return NULL; }
    return s;
}
static uint16_t *rt_ldap_u2w(const char *s, size_t n) {
    size_t units = rt_utf8_to_utf16_n(s, (int)n, NULL, 0);
    uint16_t *w = (uint16_t*)calloc(units + 1, 2);
    if (w) rt_utf8_to_utf16_n(s, (int)n, w, units);
    return w;
}

/* --- BER encoding --- */
typedef struct { uint8_t *d; size_t n, cap; bool bad; } RtBer;

static void rt_ber_put(RtBer *b, const void *p, size_t n) {
    if (b->bad) return;
    if (b->n + n > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 256;
        while (cap < b->n + n) cap *= 2;
        uint8_t *d = (uint8_t*)realloc(b->d, cap);
        if (!d) { b->bad = true; return; }
        b->d = d; b->cap = cap;
    }
    memcpy(b->d + b->n, p, n);
    b->n += n;
}
static size_t rt_ber_open(RtBer *b) { return b->n; }
/* Wraps everything written since `start` in a tag and its length. */
static void rt_ber_close(RtBer *b, uint8_t tag, size_t start) {
    if (b->bad) return;
    size_t len = b->n - start;
    uint8_t h[6]; size_t hl = 0;
    h[hl++] = tag;
    if (len < 0x80) h[hl++] = (uint8_t)len;
    else if (len < 0x100) { h[hl++] = 0x81; h[hl++] = (uint8_t)len; }
    else if (len < 0x10000) { h[hl++] = 0x82; h[hl++] = (uint8_t)(len >> 8); h[hl++] = (uint8_t)len; }
    else { h[hl++] = 0x84; h[hl++] = (uint8_t)(len >> 24); h[hl++] = (uint8_t)(len >> 16); h[hl++] = (uint8_t)(len >> 8); h[hl++] = (uint8_t)len; }
    rt_ber_put(b, h, hl); /* grow, then shift the contents behind the header */
    if (b->bad) return;
    memmove(b->d + start + hl, b->d + start, len);
    memcpy(b->d + start, h, hl);
}
static void rt_ber_tlv(RtBer *b, uint8_t tag, const void *p, size_t n) {
    size_t s = rt_ber_open(b);
    rt_ber_put(b, p, n);
    rt_ber_close(b, tag, s);
}
static void rt_ber_str(RtBer *b, uint8_t tag, const char *s) { rt_ber_tlv(b, tag, s ? s : "", s ? strlen(s) : 0); }
static void rt_ber_int(RtBer *b, uint8_t tag, int64_t v) {
    uint8_t t[8]; int n = 0;
    for (int i = 7; i >= 0; i--) t[n++] = (uint8_t)((uint64_t)v >> (8 * i));
    int k = 0; /* minimal two's complement */
    while (k < 7 && ((t[k] == 0 && !(t[k + 1] & 0x80)) || (t[k] == 0xFF && (t[k + 1] & 0x80)))) k++;
    rt_ber_tlv(b, tag, t + k, (size_t)(8 - k));
}

/* --- BER decoding --- */
static bool rt_ber_next(RtBerCur *c, uint8_t *tag, RtBerCur *v) {
    if (c->e - c->p < 2) return false;
    uint8_t t = *c->p++;
    if ((t & 0x1Fu) == 0x1Fu) return false; /* LDAP uses no high tag numbers */
    size_t n = *c->p++;
    if (n & 0x80u) {
        size_t k = n & 0x7Fu;
        if (k == 0 || k > 4 || (size_t)(c->e - c->p) < k) return false;
        n = 0;
        while (k--) n = (n << 8) | *c->p++;
    }
    if ((size_t)(c->e - c->p) < n) return false;
    *tag = t; v->p = c->p; v->e = c->p + n;
    c->p += n;
    return true;
}
static bool rt_ber_get_int(RtBerCur *c, uint8_t want, int64_t *out) {
    uint8_t t; RtBerCur v;
    if (!rt_ber_next(c, &t, &v) || t != want || v.p == v.e || v.e - v.p > 8) return false;
    int64_t x = (int8_t)*v.p++;
    while (v.p < v.e) x = (int64_t)(((uint64_t)x << 8) | *v.p++);
    *out = x;
    return true;
}

/* --- Search filters (RFC 4515) --- */
static int rt_ldap_hex(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}
static bool rt_ldap_attr_char(char ch) { return isalnum((unsigned char)ch) || ch == '-' || ch == ';' || ch == '.' || ch == '_'; }

/* An assertion value with its \XX escapes decoded. */
static bool rt_ldap_value(RtBer *b, uint8_t tag, const char *s, size_t n) {
    size_t start = rt_ber_open(b);
    for (size_t i = 0; i < n; i++) {
        char ch = s[i];
        if (ch == '\\') {
            if (i + 2 >= n) return false;
            int hi = rt_ldap_hex(s[i + 1]), lo = rt_ldap_hex(s[i + 2]);
            if (hi < 0 || lo < 0) return false;
            uint8_t v = (uint8_t)(hi << 4 | lo);
            rt_ber_put(b, &v, 1);
            i += 2;
        } else if (ch == '(' || ch == ')' || ch == '*') {
            return false;
        } else {
            rt_ber_put(b, &ch, 1);
        }
    }
    rt_ber_close(b, tag, start);
    return true;
}

/* attr [":dn"] [":" rule] ":=" value, or [":dn"] ":" rule ":=" value. */
static bool rt_ldap_extensible(RtBer *b, const char *attr, size_t alen, const char *p, const char *end) {
    bool dn = false;
    const char *rule = NULL; size_t rlen = 0;
    for (;;) {
        if (p >= end || *p != ':') return false;
        if (p + 1 < end && p[1] == '=') { p += 2; break; }
        const char *c0 = p + 1, *c1 = c0;
        while (c1 < end && *c1 != ':') { if (!rt_ldap_attr_char(*c1)) return false; c1++; }
        if (c1 >= end || c1 == c0) return false;
        if (!dn && !rule && c1 - c0 == 2 && strncasecmp(c0, "dn", 2) == 0) dn = true;
        else if (!rule) { rule = c0; rlen = (size_t)(c1 - c0); }
        else return false;
        p = c1;
    }
    if (alen == 0 && !rule) return false;
    size_t f = rt_ber_open(b);
    if (rule) rt_ber_tlv(b, 0x81, rule, rlen);
    if (alen) rt_ber_tlv(b, 0x82, attr, alen);
    if (!rt_ldap_value(b, 0x83, p, (size_t)(end - p))) return false;
    if (dn) { uint8_t t = 0xFF; rt_ber_tlv(b, 0x84, &t, 1); }
    rt_ber_close(b, 0xA9, f);
    return true;
}

/* A simple, presence, substring or extensible item (the text between its parentheses). */
static bool rt_ldap_item(RtBer *b, const char *s, size_t n) {
    size_t i = 0;
    while (i < n && rt_ldap_attr_char(s[i])) i++;
    size_t alen = i;
    if (i >= n) return false;
    if (s[i] == ':') return rt_ldap_extensible(b, s, alen, s + i, s + n);
    if (alen == 0) return false;
    uint8_t tag; size_t vs;
    if (s[i] == '=') { tag = 0xA3; vs = i + 1; }
    else if ((s[i] == '~' || s[i] == '>' || s[i] == '<') && i + 1 < n && s[i + 1] == '=') {
        tag = s[i] == '~' ? 0xA8 : s[i] == '>' ? 0xA5 : 0xA6;
        vs = i + 2;
    } else return false;
    const char *v = s + vs; size_t vn = n - vs;
    if (tag == 0xA3 && vn == 1 && v[0] == '*') { rt_ber_tlv(b, 0x87, s, alen); return true; }
    size_t f = rt_ber_open(b);
    rt_ber_tlv(b, 0x04, s, alen);
    if (tag == 0xA3 && memchr(v, '*', vn)) {
        /* initial*any*...*final: empty parts are left out */
        size_t q = rt_ber_open(b), seg = 0;
        bool first = true;
        for (size_t k = 0; k <= vn; k++) {
            if (k < vn && v[k] != '*') continue;
            size_t len = k - seg;
            bool last = k == vn;
            if (len && !rt_ldap_value(b, first ? 0x80 : last ? 0x82 : 0x81, v + seg, len)) return false;
            first = false; seg = k + 1;
        }
        rt_ber_close(b, 0x30, q);
        rt_ber_close(b, 0xA4, f);
        return true;
    }
    if (!rt_ldap_value(b, 0x04, v, vn)) return false;
    rt_ber_close(b, tag, f);
    return true;
}

/* One parenthesized filter at s; *used gets its length. */
static bool rt_ldap_filter(RtBer *b, const char *s, size_t n, size_t *used, int depth) {
    if (depth > 64 || n < 3 || s[0] != '(') return false;
    const char *p = s + 1, *e = s + n;
    char op = *p;
    if (op == '&' || op == '|' || op == '!') {
        size_t f = rt_ber_open(b), count = 0;
        p++;
        while (p < e && *p == '(') {
            size_t u;
            if (!rt_ldap_filter(b, p, (size_t)(e - p), &u, depth + 1)) return false;
            p += u; count++;
        }
        if (p >= e || *p != ')' || (op == '!' && count != 1)) return false;
        rt_ber_close(b, op == '&' ? 0xA0 : op == '|' ? 0xA1 : 0xA2, f);
        *used = (size_t)(p + 1 - s);
        return true;
    }
    const char *q = p; /* an item ends at the first ')': values escape their parentheses */
    while (q < e && *q != ')') { if (*q == '(') return false; q++; }
    if (q >= e || !rt_ldap_item(b, p, (size_t)(q - p))) return false;
    *used = (size_t)(q + 1 - s);
    return true;
}

/* The whole filter string. Like the common LDAP libraries, a filter without its outer
   parentheses ("cn=x") is taken as one item. */
static bool rt_ldap_encode_filter(RtBer *b, const char *f) {
    while (*f == ' ') f++;
    size_t n = strlen(f);
    while (n && f[n - 1] == ' ') n--;
    if (!n) return false;
    size_t used = 0;
    if (f[0] == '(') return rt_ldap_filter(b, f, n, &used, 0) && used == n;
    char *w = (char*)malloc(n + 3);
    if (!w) { b->bad = true; return true; }
    w[0] = '('; memcpy(w + 1, f, n); w[n + 1] = ')'; w[n + 2] = '\0';
    bool ok = rt_ldap_filter(b, w, n + 2, &used, 0) && used == n + 2;
    free(w);
    return ok;
}

/* --- Sessions and the connection --- */
static RtLdap *rt_ldap_open(const char *host, uint32_t port, int secure) {
    RtLdap *ld = (RtLdap*)calloc(1, sizeof(RtLdap));
    char *h = host ? rt_ldap_strndup(host, strlen(host)) : NULL;
    if (!ld || (host && !h)) { free(ld); free(h); rt_ldap_result(NULL, 0x5a); return NULL; }
    ld->magic = RT_LDAP_MAGIC;
    pthread_mutex_init(&ld->mu, NULL);
    ld->host = h;
    ld->secure = secure != 0;
    ld->port = port ? port : secure ? 636u : 389u;
    ld->fd = -1;
    pthread_mutex_lock(&g_ldap_defaults_mu);
    rt_ldap_put32(ld->pub + RT_LDAP_O_VERSION, g_ldap_def_version);
    rt_ldap_put32(ld->pub + RT_LDAP_O_DEREF, g_ldap_def_deref);
    rt_ldap_put32(ld->pub + RT_LDAP_O_SIZELIMIT, g_ldap_def_sizelimit);
    rt_ldap_put32(ld->pub + RT_LDAP_O_TIMELIMIT, g_ldap_def_timelimit);
    ld->referrals = g_ldap_def_referrals;
    pthread_mutex_unlock(&g_ldap_defaults_mu);
    rt_ldap_put32(ld->pub + RT_LDAP_O_REFHOPLIMIT, 32);
    rt_ldap_putp(ld->pub + RT_LDAP_O_HOST, h);
    rt_ldap_result(ld, 0);
    return ld;
}
static RtLdap *rt_ldap_open_w(const uint16_t *host, uint32_t port, int secure) {
    char *h = rt_ldap_w2u(host);
    if (host && !h) { rt_ldap_result(NULL, 0x5a); return NULL; }
    RtLdap *ld = rt_ldap_open(h, port, secure);
    free(h);
    return ld;
}

/* A new connection starts anonymous, so losing one that was bound to a DN keeps the session
   from reconnecting until the caller binds again: a search would otherwise run with less
   access than the caller authenticated for and look complete. */
static void rt_ldap_drop(RtLdap *ld) {
    if (ld->fd >= 0) { close(ld->fd); ld->fd = -1; }
    if (ld->named_bind) ld->lost_bind = true;
    ld->named_bind = false;
}

/* Connects on the first operation, as Windows does: to each host of the space-separated list
   in turn ("host", "host:port", "[v6]:port"). */
static uint32_t rt_ldap_connect(RtLdap *ld) {
    /* shortcut: there is no TLS on this path, so an ldaps session (ldap_sslinit with secure=1)
       fails at its first operation with LDAP_NOT_SUPPORTED instead of talking in clear text,
       and LDAP_OPT_SSL can't be turned on; add TLS through Network.framework when an app needs
       ldaps. */
    if (ld->secure) return 0x5c;
    if (ld->fd >= 0) return 0;
    /* Windows finds a domain controller for a NULL host; a Mac has no domain to look in. */
    if (!ld->host || !*ld->host) return 0x51;
    char list[1024];
    snprintf(list, sizeof(list), "%s", ld->host);
    char *save = NULL;
    for (char *h = strtok_r(list, " ", &save); h && ld->fd < 0; h = strtok_r(NULL, " ", &save)) {
        char name[512], port[16];
        snprintf(port, sizeof(port), "%u", ld->port);
        char *colon = strchr(h, ':');
        if (h[0] == '[') {
            char *close_br = strchr(h, ']');
            if (!close_br) continue;
            snprintf(name, sizeof(name), "%.*s", (int)(close_br - h - 1), h + 1);
            if (close_br[1] == ':') snprintf(port, sizeof(port), "%s", close_br + 2);
        } else if (colon && !strchr(colon + 1, ':')) {
            snprintf(name, sizeof(name), "%.*s", (int)(colon - h), h);
            snprintf(port, sizeof(port), "%s", colon + 1);
        } else {
            snprintf(name, sizeof(name), "%s", h);
        }
        struct addrinfo hints, *res = NULL;
        memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(name, port, &hints, &res) != 0) continue;
        for (struct addrinfo *a = res; a && ld->fd < 0; a = a->ai_next) {
            int fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
            if (fd < 0) continue;
            fcntl(fd, F_SETFD, FD_CLOEXEC);
            int r;
            do { r = connect(fd, a->ai_addr, a->ai_addrlen); } while (r != 0 && errno == EINTR);
            if (r == 0) ld->fd = fd; else close(fd);
        }
        freeaddrinfo(res);
    }
    if (ld->fd < 0) return 0x51;
    int one = 1;
    setsockopt(ld->fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
#ifdef SO_NOSIGPIPE
    setsockopt(ld->fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    return 0;
}

static uint32_t rt_ldap_send(RtLdap *ld, RtBer *b) {
    if (b->bad) return 0x5a;
    const uint8_t *p = b->d; size_t n = b->n;
    while (n) {
        ssize_t w = send(ld->fd, p, n, 0);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { rt_ldap_drop(ld); return 0x51; }
        p += w; n -= (size_t)w;
    }
    return 0;
}

static bool rt_ldap_read_full(int fd, uint8_t *p, size_t n) {
    while (n) {
        ssize_t r = recv(fd, p, n, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return false;
        p += r; n -= (size_t)r;
    }
    return true;
}

/* Reads LDAPMessages until the one answering `id`: its buffer in *buf (the caller frees it),
   its protocolOp tag and contents. */
static uint32_t rt_ldap_wait(RtLdap *ld, uint32_t id, uint8_t **buf, uint8_t *tag, RtBerCur *op) {
    for (;;) {
        *buf = NULL;
        uint8_t h[2];
        if (!rt_ldap_read_full(ld->fd, h, 2)) { rt_ldap_drop(ld); return 0x51; }
        if (h[0] != 0x30) { rt_ldap_drop(ld); return 0x54; }
        size_t n = h[1];
        if (n & 0x80u) {
            size_t k = n & 0x7Fu;
            uint8_t lb[4];
            if (k == 0 || k > 4) { rt_ldap_drop(ld); return 0x54; }
            if (!rt_ldap_read_full(ld->fd, lb, k)) { rt_ldap_drop(ld); return 0x51; }
            n = 0;
            for (size_t i = 0; i < k; i++) n = (n << 8) | lb[i];
        }
        if (n > (64u << 20)) { rt_ldap_drop(ld); return 0x54; }
        uint8_t *m = (uint8_t*)malloc(n ? n : 1);
        if (!m) { rt_ldap_drop(ld); return 0x5a; }
        if (!rt_ldap_read_full(ld->fd, m, n)) { free(m); rt_ldap_drop(ld); return 0x51; }
        RtBerCur c = { m, m + n };
        int64_t mid;
        if (!rt_ber_get_int(&c, 0x02, &mid) || !rt_ber_next(&c, tag, op)) { free(m); rt_ldap_drop(ld); return 0x54; }
        if (mid == 0 && *tag == 0x78) { free(m); rt_ldap_drop(ld); return 0x51; } /* notice of disconnection */
        if (mid == (int64_t)id) { *buf = m; return 0; }
        free(m); /* the answer to an abandoned request */
    }
}

/* The resultCode of an LDAPResult. */
static uint32_t rt_ldap_result_code(RtBerCur *op) {
    int64_t rc;
    return rt_ber_get_int(op, 0x0A, &rc) && rc >= 0 ? (uint32_t)rc : 0x54;
}

/* --- Bind and unbind --- */
static uint32_t rt_ldap_simple_bind(RtLdap *ld, const char *dn, const char *pw) {
    if (!rt_ldap_valid(ld)) return rt_ldap_result(NULL, 0x59);
    pthread_mutex_lock(&ld->mu);
    uint32_t e = rt_ldap_connect(ld);
    if (!e) {
        uint32_t id = ++ld->next_id;
        rt_ldap_put32(ld->pub + RT_LDAP_O_MSGID, id);
        RtBer b = { 0 };
        size_t m = rt_ber_open(&b);
        rt_ber_int(&b, 0x02, id);
        size_t op = rt_ber_open(&b);
        rt_ber_int(&b, 0x02, rt_ldap_get32(ld->pub + RT_LDAP_O_VERSION));
        rt_ber_str(&b, 0x04, dn);
        rt_ber_str(&b, 0x80, pw);
        rt_ber_close(&b, 0x60, op);
        rt_ber_close(&b, 0x30, m);
        e = rt_ldap_send(ld, &b);
        free(b.d);
        if (!e) {
            uint8_t *buf, tag; RtBerCur res;
            e = rt_ldap_wait(ld, id, &buf, &tag, &res);
            if (!e) e = tag == 0x61 ? rt_ldap_result_code(&res) : 0x54;
            free(buf);
        }
    }
    if (!e) { ld->named_bind = dn && *dn; ld->lost_bind = false; }
    pthread_mutex_unlock(&ld->mu);
    return rt_ldap_result(ld, e);
}

/* ldap_bind_s: LDAP_AUTH_SIMPLE binds with `cred` as the password. shortcut: the SASL and SSPI
   methods (Negotiate, NTLM, Digest) have no implementation here, so they fail with
   LDAP_AUTH_METHOD_NOT_SUPPORTED, also with the logged-on user's credentials (dn and cred
   NULL): binding anonymously instead would report an authentication that did not happen. An
   app that wants an anonymous session binds with ldap_simple_bind_s(ld, NULL, NULL). Add SASL
   GSS-SPNEGO through GSS.framework when an app needs Kerberos binds. */
static uint32_t rt_ldap_bind(RtLdap *ld, const char *dn, const char *cred, uint32_t method) {
    if (!rt_ldap_valid(ld)) return rt_ldap_result(NULL, 0x59);
    if (method == 0x80u) return rt_ldap_simple_bind(ld, dn, cred);
    if (method == 0x83u || (method & 0x86u) == 0x86u) return rt_ldap_result(ld, 0x07); /* SASL, SSPI */
    return rt_ldap_result(ld, 0x59);
}

static uint32_t rt_ldap_simple_bind_w(RtLdap *ld, const uint16_t *dn, const uint16_t *pw) {
    char *d = rt_ldap_w2u(dn), *p = rt_ldap_w2u(pw);
    uint32_t e = ((dn && !d) || (pw && !p)) ? rt_ldap_result(rt_ldap_valid(ld) ? ld : NULL, 0x5a) : rt_ldap_simple_bind(ld, d, p);
    free(d); free(p);
    return e;
}
static uint32_t rt_ldap_bind_w(RtLdap *ld, const uint16_t *dn, const void *cred, uint32_t method) {
    char *d = rt_ldap_w2u(dn);
    /* only a simple bind's credential is a string; the SSPI ones are structures */
    char *p = method == 0x80u ? rt_ldap_w2u((const uint16_t*)cred) : NULL;
    uint32_t e = ((dn && !d) || (method == 0x80u && cred && !p)) ? rt_ldap_result(rt_ldap_valid(ld) ? ld : NULL, 0x5a)
        : rt_ldap_bind(ld, d, method == 0x80u ? p : (const char*)cred, method);
    free(d); free(p);
    return e;
}

static uint32_t rt_ldap_unbind(RtLdap *ld) {
    if (!rt_ldap_valid(ld)) return rt_ldap_result(NULL, 0x59);
    pthread_mutex_lock(&ld->mu);
    if (ld->fd >= 0) {
        RtBer b = { 0 };
        size_t m = rt_ber_open(&b);
        rt_ber_int(&b, 0x02, ++ld->next_id);
        rt_ber_tlv(&b, 0x42, "", 0);
        rt_ber_close(&b, 0x30, m);
        rt_ldap_send(ld, &b);
        free(b.d);
        rt_ldap_drop(ld);
    }
    ld->magic = 0;
    pthread_mutex_unlock(&ld->mu);
    pthread_mutex_destroy(&ld->mu);
    free(ld->host);
    free(ld);
    return rt_ldap_result(NULL, 0);
}

/* --- Options --- */
/* An LDAP_OPT_ON/OFF option takes the value itself or a pointer to a ULONG that holds it. */
static uint32_t rt_ldap_opt_flag(const void *v) {
    uintptr_t x = (uintptr_t)v;
    if (x <= 1) return (uint32_t)x;
    return rt_ldap_get32((const uint8_t*)v);
}

static uint32_t rt_ldap_set_option(RtLdap *ld, int32_t opt, const void *v) {
    bool global = ld == NULL;
    if (!global && !rt_ldap_valid(ld)) return rt_ldap_result(NULL, 0x59);
    RtLdap *res_ld = global ? NULL : ld;
    uint32_t u = 0;
    bool need_value = opt == 0x02 || opt == 0x03 || opt == 0x04 || opt == 0x10 || opt == 0x11;
    if (need_value) { if (!v) return rt_ldap_result(res_ld, 0x59); u = rt_ldap_get32((const uint8_t*)v); }
    if (global) {
        pthread_mutex_lock(&g_ldap_defaults_mu);
        uint32_t e = 0;
        switch (opt) {
        case 0x02: if (u > 3) e = 0x59; else g_ldap_def_deref = u; break;
        case 0x03: g_ldap_def_sizelimit = u; break;
        case 0x04: g_ldap_def_timelimit = u; break;
        case 0x08: g_ldap_def_referrals = rt_ldap_opt_flag(v); break;
        case 0x11: if (u != 2 && u != 3) e = 0x59; else g_ldap_def_version = u; break;
        default: e = 0x59; break;
        }
        pthread_mutex_unlock(&g_ldap_defaults_mu);
        return rt_ldap_result(NULL, e);
    }
    uint32_t e = 0;
    pthread_mutex_lock(&ld->mu);
    switch (opt) {
    case 0x02: if (u > 3) e = 0x59; else rt_ldap_put32(ld->pub + RT_LDAP_O_DEREF, u); break;           /* LDAP_OPT_DEREF */
    case 0x03: rt_ldap_put32(ld->pub + RT_LDAP_O_SIZELIMIT, u); break;                                 /* LDAP_OPT_SIZELIMIT */
    case 0x04: rt_ldap_put32(ld->pub + RT_LDAP_O_TIMELIMIT, u); break;                                 /* LDAP_OPT_TIMELIMIT */
    /* shortcut: referrals are recorded but never chased (search references are skipped); follow
       them with a new session when an app depends on referral chasing. */
    case 0x08: ld->referrals = rt_ldap_opt_flag(v); break;                                             /* LDAP_OPT_REFERRALS */
    /* LDAP_OPT_SSL: there is no TLS here, so turning it on fails instead of leaving the caller
       believing a plaintext connection is protected. */
    case 0x0A: if (rt_ldap_opt_flag(v)) e = 0x5c; else ld->secure = false; break;
    case 0x10: rt_ldap_put32(ld->pub + RT_LDAP_O_REFHOPLIMIT, u); break;                               /* LDAP_OPT_REFERRAL_HOP_LIMIT */
    case 0x11: if (u != 2 && u != 3) e = 0x59; else rt_ldap_put32(ld->pub + RT_LDAP_O_VERSION, u); break; /* LDAP_OPT_PROTOCOL_VERSION */
    /* Connection housekeeping that changes nothing on a plain TCP connection: keep-alive pings,
       automatic reconnects, the send timeout and fast concurrent binds. */
    case 0x36: case 0x37: case 0x38: case 0x40: case 0x41: case 0x42: case 0x91: break;
    /* Signing and sealing need the SSPI methods. */
    case 0x95: case 0x96: if (rt_ldap_opt_flag(v)) e = 0x5c; break;
    /* SSPI and TLS settings: no SSPI or TLS here. */
    case 0x80: case 0x81: case 0x92: case 0x93: case 0x97: case 0x99: e = 0x5c; break;
    default: e = 0x59; break;
    }
    pthread_mutex_unlock(&ld->mu);
    return rt_ldap_result(ld, e);
}

/* --- Search --- */
static void rt_ldap_msg_free(RtLdapMsg *m) {
    while (rt_ldap_msg_valid(m)) {
        RtLdapMsg *next = m->chain;
        m->magic = 0;
        free(m->buf); free(m->attrs); free(m);
        m = next;
    }
}

/* A SearchResultEntry: objectName and the attribute list. Takes `buf`. */
static RtLdapMsg *rt_ldap_entry(uint8_t *buf, RtBerCur op) {
    RtLdapMsg *m = (RtLdapMsg*)calloc(1, sizeof(RtLdapMsg));
    if (!m) { free(buf); return NULL; }
    m->magic = RT_LDAPMSG_MAGIC; m->type = 0x64; m->buf = buf;
    uint8_t t; RtBerCur dn, list;
    if (!rt_ber_next(&op, &t, &dn) || t != 0x04 || !rt_ber_next(&op, &t, &list) || t != 0x30) { rt_ldap_msg_free(m); return NULL; }
    m->dn = dn.p; m->dn_len = (uint32_t)(dn.e - dn.p);
    uint32_t n = 0;
    for (RtBerCur c = list; c.p < c.e; n++) { RtBerCur x; if (!rt_ber_next(&c, &t, &x)) { rt_ldap_msg_free(m); return NULL; } }
    m->attrs = (RtLdapAttr*)calloc(n ? n : 1, sizeof(RtLdapAttr));
    if (!m->attrs) { rt_ldap_msg_free(m); return NULL; }
    for (uint32_t i = 0; i < n; i++) {
        RtBerCur a, name, vals;
        rt_ber_next(&list, &t, &a);
        if (t != 0x30 || !rt_ber_next(&a, &t, &name) || t != 0x04 || !rt_ber_next(&a, &t, &vals) || t != 0x31) { rt_ldap_msg_free(m); return NULL; }
        m->attrs[i].name = name.p; m->attrs[i].name_len = (uint32_t)(name.e - name.p);
        m->attrs[i].vals = vals;
    }
    m->nattrs = n;
    return m;
}

static uint32_t rt_ldap_search(RtLdap *ld, const char *base, uint32_t scope, const char *filter, const char *const *attrs, uint32_t attrsonly, uint64_t *res) {
    if (res) *res = 0;
    if (!rt_ldap_valid(ld)) return rt_ldap_result(NULL, 0x59);
    if (!res || scope > 2) return rt_ldap_result(ld, 0x59);
    pthread_mutex_lock(&ld->mu);
    uint32_t id = ld->next_id + 1;
    RtBer b = { 0 };
    size_t m = rt_ber_open(&b);
    rt_ber_int(&b, 0x02, id);
    size_t op = rt_ber_open(&b);
    rt_ber_str(&b, 0x04, base);
    rt_ber_int(&b, 0x0A, scope);
    rt_ber_int(&b, 0x0A, rt_ldap_get32(ld->pub + RT_LDAP_O_DEREF));
    rt_ber_int(&b, 0x02, rt_ldap_get32(ld->pub + RT_LDAP_O_SIZELIMIT));
    rt_ber_int(&b, 0x02, rt_ldap_get32(ld->pub + RT_LDAP_O_TIMELIMIT));
    uint8_t types_only = attrsonly ? 0xFF : 0x00;
    rt_ber_tlv(&b, 0x01, &types_only, 1);
    /* A NULL filter matches every entry, as in the other LDAP client libraries. */
    if (!rt_ldap_encode_filter(&b, filter ? filter : "(objectClass=*)")) {
        pthread_mutex_unlock(&ld->mu);
        free(b.d);
        return rt_ldap_result(ld, 0x57);
    }
    size_t al = rt_ber_open(&b);
    for (size_t i = 0; attrs && attrs[i]; i++) rt_ber_str(&b, 0x04, attrs[i]);
    rt_ber_close(&b, 0x30, al);
    rt_ber_close(&b, 0x63, op);
    rt_ber_close(&b, 0x30, m);
    /* A rejected rebind can leave a new, anonymous connection open: only a successful bind
       clears lost_bind. */
    uint32_t e = ld->lost_bind ? 0x51 : rt_ldap_connect(ld);
    if (!e) {
        ld->next_id = id;
        rt_ldap_put32(ld->pub + RT_LDAP_O_MSGID, id);
        e = rt_ldap_send(ld, &b);
    }
    free(b.d);
    RtLdapMsg *head = NULL, **tail = &head;
    bool done_seen = false;
    while (!e) {
        uint8_t *buf, tag; RtBerCur body;
        e = rt_ldap_wait(ld, id, &buf, &tag, &body);
        if (e) break;
        if (tag == 0x64) {
            RtLdapMsg *ent = rt_ldap_entry(buf, body);
            if (!ent) { e = 0x54; rt_ldap_drop(ld); break; }
            *tail = ent; tail = &ent->chain;
        } else if (tag == 0x73) {
            free(buf); /* shortcut: search references are skipped, see LDAP_OPT_REFERRALS */
        } else if (tag == 0x65) {
            uint32_t rc = rt_ldap_result_code(&body);
            free(buf);
            RtLdapMsg *done = (RtLdapMsg*)calloc(1, sizeof(RtLdapMsg));
            if (!done) { e = 0x5a; break; }
            done->magic = RT_LDAPMSG_MAGIC; done->type = 0x65;
            rt_ldap_put32(done->pub + RT_LDAPMSG_O_RC, rc);
            done->pub[RT_LDAPMSG_O_EOM] = 1;
            *tail = done; tail = &done->chain;
            done_seen = true;
            e = rc;
            break;
        } else {
            free(buf); rt_ldap_drop(ld); e = 0x54;
        }
    }
    pthread_mutex_unlock(&ld->mu);
    /* A search the server finished, even with an error, returns its results, as on Windows;
       one cut short by the connection returns none. */
    if (!done_seen) { rt_ldap_msg_free(head); head = NULL; }
    for (RtLdapMsg *x = head; x; x = x->chain) {
        rt_ldap_put32(x->pub, id);
        rt_ldap_put32(x->pub + 4, x->type);
        rt_ldap_putp(x->pub + RT_LDAPMSG_O_CHAIN, x->chain);
        rt_ldap_putp(x->pub + RT_LDAPMSG_O_CONN, ld);
    }
    *res = (uint64_t)(uintptr_t)head;
    return rt_ldap_result(ld, e);
}

static uint32_t rt_ldap_search_w(RtLdap *ld, const uint16_t *base, uint32_t scope, const uint16_t *filter, const uint64_t *attrs, uint32_t attrsonly, uint64_t *res) {
    char *b = rt_ldap_w2u(base), *f = rt_ldap_w2u(filter);
    size_t n = 0;
    while (attrs && attrs[n]) n++;
    char **a = attrs ? (char**)calloc(n + 1, sizeof(char*)) : NULL;
    bool oom = (base && !b) || (filter && !f) || (attrs && !a);
    for (size_t i = 0; a && i < n; i++) if (!(a[i] = rt_ldap_w2u((const uint16_t*)(uintptr_t)attrs[i]))) oom = true;
    uint32_t e;
    if (oom) { if (res) *res = 0; e = rt_ldap_result(rt_ldap_valid(ld) ? ld : NULL, 0x5a); }
    else e = rt_ldap_search(ld, b, scope, f, (const char *const *)a, attrsonly, res);
    for (size_t i = 0; a && i < n; i++) free(a[i]);
    free(a); free(b); free(f);
    return e;
}

/* --- Results --- */
static RtLdapMsg *rt_ldap_entry_from(RtLdapMsg *m) {
    while (rt_ldap_msg_valid(m) && m->type != 0x64) m = m->chain;
    return rt_ldap_msg_valid(m) ? m : NULL;
}
static uint64_t rt_ldap_first_entry(RtLdap *ld, RtLdapMsg *res) {
    if (!rt_ldap_valid(ld) || !rt_ldap_msg_valid(res)) { rt_ldap_result(rt_ldap_valid(ld) ? ld : NULL, 0x59); return 0; }
    return (uint64_t)(uintptr_t)rt_ldap_entry_from(res);
}
static uint64_t rt_ldap_next_entry(RtLdap *ld, RtLdapMsg *entry) {
    if (!rt_ldap_valid(ld) || !rt_ldap_msg_valid(entry)) { rt_ldap_result(rt_ldap_valid(ld) ? ld : NULL, 0x59); return 0; }
    return (uint64_t)(uintptr_t)rt_ldap_entry_from(entry->chain);
}
static bool rt_ldap_is_entry(RtLdap *ld, RtLdapMsg *m) {
    if (rt_ldap_valid(ld) && rt_ldap_msg_valid(m) && m->type == 0x64) return true;
    rt_ldap_result(rt_ldap_valid(ld) ? ld : NULL, 0x59);
    return false;
}

/* The returned strings are freed with ldap_memfree. */
static uint64_t rt_ldap_out_str(RtLdap *ld, const uint8_t *s, uint32_t n, bool wide) {
    void *r = wide ? (void*)rt_ldap_u2w((const char*)s, n) : (void*)rt_ldap_strndup(s, n);
    if (!r) rt_ldap_result(ld, 0x5a);
    return (uint64_t)(uintptr_t)r;
}
static uint64_t rt_ldap_get_dn(RtLdap *ld, RtLdapMsg *entry, bool wide) {
    if (!rt_ldap_is_entry(ld, entry)) return 0;
    return rt_ldap_out_str(ld, entry->dn, entry->dn_len, wide);
}

static uint64_t rt_ldap_next_attr(RtLdap *ld, RtLdapBer *it, bool wide) {
    if (it->next >= it->msg->nattrs) { rt_ldap_result(ld, 0); return 0; }
    RtLdapAttr *a = &it->msg->attrs[it->next++];
    return rt_ldap_out_str(ld, a->name, a->name_len, wide);
}
static uint64_t rt_ldap_first_attribute(RtLdap *ld, RtLdapMsg *entry, uint64_t *ber, bool wide) {
    if (ber) *ber = 0;
    if (!rt_ldap_is_entry(ld, entry)) return 0;
    if (!ber) { rt_ldap_result(ld, 0x59); return 0; }
    RtLdapBer *it = (RtLdapBer*)calloc(1, sizeof(RtLdapBer));
    if (!it) { rt_ldap_result(ld, 0x5a); return 0; }
    it->magic = RT_LDAPBER_MAGIC; it->msg = entry;
    *ber = (uint64_t)(uintptr_t)it;
    return rt_ldap_next_attr(ld, it, wide);
}
static uint64_t rt_ldap_next_attribute(RtLdap *ld, RtLdapMsg *entry, RtLdapBer *it, bool wide) {
    if (!rt_ldap_is_entry(ld, entry)) return 0;
    if (!it || it->magic != RT_LDAPBER_MAGIC || it->msg != entry) { rt_ldap_result(ld, 0x59); return 0; }
    return rt_ldap_next_attr(ld, it, wide);
}
static void rt_ldap_ber_free(RtLdapBer *it) {
    if (it && it->magic == RT_LDAPBER_MAGIC) { it->magic = 0; free(it); }
}

/* A NULL-terminated array of berval pointers, the bervals and the values in one block, so
   ldap_value_free_len frees it with one call. */
static uint64_t rt_ldap_get_values_len(RtLdap *ld, RtLdapMsg *entry, const char *attr) {
    if (!rt_ldap_is_entry(ld, entry)) return 0;
    if (!attr) { rt_ldap_result(ld, 0x59); return 0; }
    size_t alen = strlen(attr);
    RtLdapAttr *a = NULL;
    for (uint32_t i = 0; i < entry->nattrs && !a; i++)
        if (entry->attrs[i].name_len == alen && strncasecmp((const char*)entry->attrs[i].name, attr, alen) == 0) a = &entry->attrs[i];
    if (!a) { rt_ldap_result(ld, 0x10); return 0; } /* LDAP_NO_SUCH_ATTRIBUTE */
    size_t n = 0, bytes = 0;
    uint8_t t;
    for (RtBerCur c = a->vals; c.p < c.e; n++) {
        RtBerCur v;
        if (!rt_ber_next(&c, &t, &v) || t != 0x04) { rt_ldap_result(ld, 0x54); return 0; }
        bytes += (size_t)(v.e - v.p) + 1;
    }
    size_t arr = (n + 1) * RT_LDAP_PSZ, bv = n * RT_BERVAL_SIZE;
    uint8_t *blk = (uint8_t*)calloc(1, arr + bv + bytes);
    if (!blk) { rt_ldap_result(ld, 0x5a); return 0; }
    uint8_t *val = blk + arr + bv;
    RtBerCur c = a->vals;
    for (size_t i = 0; i < n; i++) {
        RtBerCur v;
        rt_ber_next(&c, &t, &v);
        uint32_t len = (uint32_t)(v.e - v.p);
        uint8_t *bvp = blk + arr + i * RT_BERVAL_SIZE;
        memcpy(val, v.p, len); /* NUL-terminated too, as Windows leaves them */
        rt_ldap_put32(bvp, len);
        rt_ldap_putp(bvp + RT_LDAP_PSZ, val);
        rt_ldap_putp(blk + i * RT_LDAP_PSZ, bvp);
        val += len + 1;
    }
    rt_ldap_result(ld, 0);
    return (uint64_t)(uintptr_t)blk;
}
static uint64_t rt_ldap_get_values_len_w(RtLdap *ld, RtLdapMsg *entry, const uint16_t *attr) {
    char *a = rt_ldap_w2u(attr);
    if (attr && !a) { rt_ldap_result(rt_ldap_valid(ld) ? ld : NULL, 0x5a); return 0; }
    uint64_t r = rt_ldap_get_values_len(ld, entry, a);
    free(a);
    return r;
}
"#;

/// Lowering bodies for the wldap32 calls.
pub fn api_body(sym: &str) -> Option<&'static str> {
    Some(match sym {
        "rt_api_ldap_init" => {
            "c->rax = (uint64_t)(uintptr_t)rt_ldap_open((const char*)(uintptr_t)c->rcx, (uint32_t)c->rdx, 0);"
        }
        "rt_api_ldap_init_w" => {
            "c->rax = (uint64_t)(uintptr_t)rt_ldap_open_w((const uint16_t*)(uintptr_t)c->rcx, (uint32_t)c->rdx, 0);"
        }
        "rt_api_ldap_sslinit" => {
            "c->rax = (uint64_t)(uintptr_t)rt_ldap_open((const char*)(uintptr_t)c->rcx, (uint32_t)c->rdx, (int32_t)c->r8);"
        }
        "rt_api_ldap_sslinit_w" => {
            "c->rax = (uint64_t)(uintptr_t)rt_ldap_open_w((const uint16_t*)(uintptr_t)c->rcx, (uint32_t)c->rdx, (int32_t)c->r8);"
        }
        "rt_api_ldap_set_option" => {
            "c->rax = rt_ldap_set_option((RtLdap*)(uintptr_t)c->rcx, (int32_t)c->rdx, (const void*)(uintptr_t)c->r8);"
        }
        "rt_api_ldap_simple_bind_s" => {
            "c->rax = rt_ldap_simple_bind((RtLdap*)(uintptr_t)c->rcx, (const char*)(uintptr_t)c->rdx, (const char*)(uintptr_t)c->r8);"
        }
        "rt_api_ldap_simple_bind_s_w" => {
            "c->rax = rt_ldap_simple_bind_w((RtLdap*)(uintptr_t)c->rcx, (const uint16_t*)(uintptr_t)c->rdx, (const uint16_t*)(uintptr_t)c->r8);"
        }
        "rt_api_ldap_bind_s" => {
            "c->rax = rt_ldap_bind((RtLdap*)(uintptr_t)c->rcx, (const char*)(uintptr_t)c->rdx, (const char*)(uintptr_t)c->r8, (uint32_t)c->r9);"
        }
        "rt_api_ldap_bind_s_w" => {
            "c->rax = rt_ldap_bind_w((RtLdap*)(uintptr_t)c->rcx, (const uint16_t*)(uintptr_t)c->rdx, (const void*)(uintptr_t)c->r8, (uint32_t)c->r9);"
        }
        "rt_api_ldap_search_s" => {
            "c->rax = rt_ldap_search((RtLdap*)(uintptr_t)c->rcx, (const char*)(uintptr_t)c->rdx, (uint32_t)c->r8, (const char*)(uintptr_t)c->r9, (const char *const *)(uintptr_t)rd64(c->rsp + 0x20), (uint32_t)rd64(c->rsp + 0x28), (uint64_t*)(uintptr_t)rd64(c->rsp + 0x30));"
        }
        "rt_api_ldap_search_s_w" => {
            "c->rax = rt_ldap_search_w((RtLdap*)(uintptr_t)c->rcx, (const uint16_t*)(uintptr_t)c->rdx, (uint32_t)c->r8, (const uint16_t*)(uintptr_t)c->r9, (const uint64_t*)(uintptr_t)rd64(c->rsp + 0x20), (uint32_t)rd64(c->rsp + 0x28), (uint64_t*)(uintptr_t)rd64(c->rsp + 0x30));"
        }
        "rt_api_ldap_first_entry" => {
            "c->rax = rt_ldap_first_entry((RtLdap*)(uintptr_t)c->rcx, (RtLdapMsg*)(uintptr_t)c->rdx);"
        }
        "rt_api_ldap_next_entry" => {
            "c->rax = rt_ldap_next_entry((RtLdap*)(uintptr_t)c->rcx, (RtLdapMsg*)(uintptr_t)c->rdx);"
        }
        "rt_api_ldap_get_dn" => {
            "c->rax = rt_ldap_get_dn((RtLdap*)(uintptr_t)c->rcx, (RtLdapMsg*)(uintptr_t)c->rdx, false);"
        }
        "rt_api_ldap_get_dn_w" => {
            "c->rax = rt_ldap_get_dn((RtLdap*)(uintptr_t)c->rcx, (RtLdapMsg*)(uintptr_t)c->rdx, true);"
        }
        "rt_api_ldap_first_attribute" => {
            "c->rax = rt_ldap_first_attribute((RtLdap*)(uintptr_t)c->rcx, (RtLdapMsg*)(uintptr_t)c->rdx, (uint64_t*)(uintptr_t)c->r8, false);"
        }
        "rt_api_ldap_first_attribute_w" => {
            "c->rax = rt_ldap_first_attribute((RtLdap*)(uintptr_t)c->rcx, (RtLdapMsg*)(uintptr_t)c->rdx, (uint64_t*)(uintptr_t)c->r8, true);"
        }
        "rt_api_ldap_next_attribute" => {
            "c->rax = rt_ldap_next_attribute((RtLdap*)(uintptr_t)c->rcx, (RtLdapMsg*)(uintptr_t)c->rdx, (RtLdapBer*)(uintptr_t)c->r8, false);"
        }
        "rt_api_ldap_next_attribute_w" => {
            "c->rax = rt_ldap_next_attribute((RtLdap*)(uintptr_t)c->rcx, (RtLdapMsg*)(uintptr_t)c->rdx, (RtLdapBer*)(uintptr_t)c->r8, true);"
        }
        "rt_api_ldap_get_values_len" => {
            "c->rax = rt_ldap_get_values_len((RtLdap*)(uintptr_t)c->rcx, (RtLdapMsg*)(uintptr_t)c->rdx, (const char*)(uintptr_t)c->r8);"
        }
        "rt_api_ldap_get_values_len_w" => {
            "c->rax = rt_ldap_get_values_len_w((RtLdap*)(uintptr_t)c->rcx, (RtLdapMsg*)(uintptr_t)c->rdx, (const uint16_t*)(uintptr_t)c->r8);"
        }
        "rt_api_ldap_value_free_len" => {
            "free((void*)(uintptr_t)c->rcx); c->rax = rt_ldap_result(NULL, 0);"
        }
        "rt_api_ldap_memfree" => "free((void*)(uintptr_t)c->rcx);",
        "rt_api_ber_free" => "rt_ldap_ber_free((RtLdapBer*)(uintptr_t)c->rcx);",
        "rt_api_ldap_msgfree" => {
            "rt_ldap_msg_free((RtLdapMsg*)(uintptr_t)c->rcx); c->rax = rt_ldap_result(NULL, 0);"
        }
        "rt_api_ldap_err2string" => {
            "c->rax = (uint64_t)(uintptr_t)rt_ldap_err2string((uint32_t)c->rcx);"
        }
        "rt_api_ldap_err2string_w" => {
            "c->rax = (uint64_t)(uintptr_t)rt_ldap_err2string_w((uint32_t)c->rcx);"
        }
        "rt_api_ldap_unbind_s" => "c->rax = rt_ldap_unbind((RtLdap*)(uintptr_t)c->rcx);",
        "rt_api_ldap_get_last_error" => "c->rax = g_ldap_last_error;",
        "rt_api_ldap_map_error_to_win32" => "c->rax = rt_ldap_map_win32((uint32_t)c->rcx);",
        _ => return None,
    })
}
