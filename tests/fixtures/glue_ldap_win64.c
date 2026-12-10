/* wldap32: bind, search and unbind against a small LDAP server on 127.0.0.1 that runs in a
   thread of this program and answers with fixed BER responses. Checks the encoded
   SearchRequest byte for byte (filter parsing included), the result chain, DNs, attribute
   iteration and values, the A and W variants, the error codes for a wrong password, a closed
   port, a bad filter and a missing base, LdapGetLastError and the Win32 last error,
   ldap_err2string and LdapMapErrorToWin32. */
#define _WIN32_WINNT 0x0A00
#include <winsock2.h>
#include <ws2tcpip.h>
#include <winldap.h>
#include <winber.h>
#include "glue_common.h"

static const char BASE[] = "dc=example,dc=org";
static const char ADMIN[] = "cn=admin,dc=example,dc=org";
static const char FILTER[] = "(&(objectClass=person)(|(cn=Jo*n)(cn=*o*)(!(sn<=x)))(mail=*)(uid~=jo)(age>=3)"
                             "(cn:caseExactMatch:=John)(:dn:2.5.13.5:=x\\2a))";

/* The SearchRequest (protocolOp) the client must send for BASE, subtree, FILTER and the
   attributes cn and mail: encoded independently of the runtime. */
static const unsigned char SEARCH_REQ[] = {
    0x63, 0x81, 0xb9, 0x04, 0x11, 0x64, 0x63, 0x3d, 0x65, 0x78, 0x61, 0x6d, 0x70, 0x6c, 0x65, 0x2c,
    0x64, 0x63, 0x3d, 0x6f, 0x72, 0x67, 0x0a, 0x01, 0x02, 0x0a, 0x01, 0x00, 0x02, 0x01, 0x00, 0x02,
    0x01, 0x00, 0x01, 0x01, 0x00, 0xa0, 0x81, 0x88, 0xa3, 0x15, 0x04, 0x0b, 0x6f, 0x62, 0x6a, 0x65,
    0x63, 0x74, 0x43, 0x6c, 0x61, 0x73, 0x73, 0x04, 0x06, 0x70, 0x65, 0x72, 0x73, 0x6f, 0x6e, 0xa1,
    0x25, 0xa4, 0x0d, 0x04, 0x02, 0x63, 0x6e, 0x30, 0x07, 0x80, 0x02, 0x4a, 0x6f, 0x82, 0x01, 0x6e,
    0xa4, 0x09, 0x04, 0x02, 0x63, 0x6e, 0x30, 0x03, 0x81, 0x01, 0x6f, 0xa2, 0x09, 0xa6, 0x07, 0x04,
    0x02, 0x73, 0x6e, 0x04, 0x01, 0x78, 0x87, 0x04, 0x6d, 0x61, 0x69, 0x6c, 0xa8, 0x09, 0x04, 0x03,
    0x75, 0x69, 0x64, 0x04, 0x02, 0x6a, 0x6f, 0xa5, 0x08, 0x04, 0x03, 0x61, 0x67, 0x65, 0x04, 0x01,
    0x33, 0xa9, 0x1a, 0x81, 0x0e, 0x63, 0x61, 0x73, 0x65, 0x45, 0x78, 0x61, 0x63, 0x74, 0x4d, 0x61,
    0x74, 0x63, 0x68, 0x82, 0x02, 0x63, 0x6e, 0x83, 0x04, 0x4a, 0x6f, 0x68, 0x6e, 0xa9, 0x11, 0x81,
    0x08, 0x32, 0x2e, 0x35, 0x2e, 0x31, 0x33, 0x2e, 0x35, 0x83, 0x02, 0x78, 0x2a, 0x84, 0x01, 0xff,
    0x30, 0x0a, 0x04, 0x02, 0x63, 0x6e, 0x04, 0x04, 0x6d, 0x61, 0x69, 0x6c,
};

/* --- The server --- */
static unsigned char g_req[4096];
static unsigned char g_tx[2048];
static int g_n;
static volatile LONG g_bad_requests;

static int recv_all(SOCKET s, unsigned char *p, int n) {
    while (n > 0) { int r = recv(s, (char *)p, n, 0); if (r <= 0) return 0; p += r; n -= r; }
    return 1;
}
/* One LDAPMessage into g_req; its length, or -1 at the end of the connection. */
static int read_msg(SOCKET s) {
    if (!recv_all(s, g_req, 2) || g_req[0] != 0x30) return -1;
    int n = g_req[1], h = 2;
    if (n & 0x80) {
        int k = n & 0x7f;
        if (k > 2 || !recv_all(s, g_req + 2, k)) return -1;
        n = 0;
        for (int i = 0; i < k; i++) n = n << 8 | g_req[2 + i];
        h += k;
    }
    if (h + n > (int)sizeof(g_req) || !recv_all(s, g_req + h, n)) return -1;
    return h + n;
}
/* Header of the TLV at p: its tag, content start and length. */
static int tlv_at(const unsigned char *p, int *start, int *len) {
    int n = p[1], h = 2;
    if (n & 0x80) { int k = n & 0x7f; n = 0; for (int i = 0; i < k; i++) n = n << 8 | p[2 + i]; h += k; }
    *start = h; *len = n;
    return p[0];
}
static int mem_eq(const unsigned char *a, const char *b, int n) {
    for (int i = 0; i < n; i++) if (a[i] != (unsigned char)b[i]) return 0;
    return 1;
}

static void bput(const void *p, int n) { const unsigned char *c = p; for (int i = 0; i < n; i++) g_tx[g_n++] = c[i]; }
static int bopen(void) { return g_n; }
static void bclose(unsigned char tag, int start) {
    int len = g_n - start, hl = len < 0x80 ? 2 : 3;
    for (int i = g_n - 1; i >= start; i--) g_tx[i + hl] = g_tx[i];
    g_tx[start] = tag;
    if (hl == 2) g_tx[start + 1] = (unsigned char)len;
    else { g_tx[start + 1] = 0x81; g_tx[start + 2] = (unsigned char)len; }
    g_n += hl;
}
static void bstr(unsigned char tag, const char *s) { int o = bopen(); bput(s, (int)slen(s)); bclose(tag, o); }
static void bbyte(unsigned char tag, unsigned char v) { int o = bopen(); bput(&v, 1); bclose(tag, o); }
static int msg_begin(unsigned char id) { g_n = 0; int m = bopen(); bbyte(0x02, id); return m; }
static void msg_send(SOCKET s, int m) { bclose(0x30, m); send(s, (const char *)g_tx, g_n, 0); }

static void send_result(SOCKET s, unsigned char id, unsigned char op, unsigned char code, const char *matched) {
    int m = msg_begin(id), o = bopen();
    bbyte(0x0a, code); bstr(0x04, matched); bstr(0x04, "");
    bclose(op, o);
    msg_send(s, m);
}
static void send_entry(SOCKET s, unsigned char id, const char *dn, const char *cn, const char *mail1, const char *mail2) {
    int m = msg_begin(id), o = bopen();
    bstr(0x04, dn);
    int attrs = bopen();
    int a = bopen(); bstr(0x04, "cn"); int v = bopen(); bstr(0x04, cn); bclose(0x31, v); bclose(0x30, a);
    if (mail1) {
        a = bopen(); bstr(0x04, "mail"); v = bopen(); bstr(0x04, mail1); bstr(0x04, mail2); bclose(0x31, v); bclose(0x30, a);
    }
    bclose(0x30, attrs);
    bclose(0x64, o);
    msg_send(s, m);
}

static void serve(SOCKET c) {
    int n;
    while ((n = read_msg(c)) > 0) {
        int hs, hl, s, l;
        tlv_at(g_req, &hs, &hl);
        int p = hs;
        tlv_at(g_req + p, &s, &l);          /* messageID */
        unsigned char id = g_req[p + s + l - 1];
        p += s + l;
        int op = tlv_at(g_req + p, &s, &l);
        const unsigned char *body = g_req + p + s;
        if (op == 0x60) {                   /* BindRequest: version, name, simple password */
            int q = 0, s2, l2;
            tlv_at(body, &s2, &l2); q += s2 + l2;
            tlv_at(body + q, &s2, &l2);
            const unsigned char *dn = body + q + s2; int dnl = l2;
            q += s2 + l2;
            tlv_at(body + q, &s2, &l2);
            const unsigned char *pw = body + q + s2; int pwl = l2;
            int admin = dnl == (int)slen(ADMIN) && mem_eq(dn, ADMIN, dnl) && pwl == 6 && mem_eq(pw, "secret", 6);
            int anonymous = dnl == 0 && pwl == 0;
            send_result(c, id, 0x61, admin || anonymous ? 0 : 0x31, "");
        } else if (op == 0x63) {            /* SearchRequest */
            int base_s, base_l;
            tlv_at(body, &base_s, &base_l);
            if (base_l == 7 && mem_eq(body + base_s, "dc=drop", 7)) break; /* the connection is lost */
            if (base_l != (int)slen(BASE) || !mem_eq(body + base_s, BASE, base_l)) {
                send_result(c, id, 0x65, 0x20, BASE); /* noSuchObject, matched up to the base */
                continue;
            }
            int same = n - p == (int)sizeof(SEARCH_REQ);
            for (int i = 0; same && i < (int)sizeof(SEARCH_REQ); i++) same = g_req[p + i] == SEARCH_REQ[i];
            if (!same) { InterlockedIncrement(&g_bad_requests); send_result(c, id, 0x65, 0x50, ""); continue; }
            send_entry(c, id, "cn=John,dc=example,dc=org", "John", "john@example.org", "j@example.org");
            int m = msg_begin(id), o = bopen();  /* a search continuation reference, skipped */
            bstr(0x04, "ldap://elsewhere.example.org/dc=example,dc=org");
            bclose(0x73, o);
            msg_send(c, m);
            send_entry(c, id, "cn=Jon,dc=example,dc=org", "Jon", NULL, NULL);
            send_result(c, id, 0x65, 0, "");
        } else if (op == 0x42) {            /* UnbindRequest */
            break;
        }
    }
    closesocket(c);
}

static SOCKET g_listener;
static DWORD WINAPI server_thread(LPVOID arg) {
    (void)arg;
    for (;;) {
        SOCKET c = accept(g_listener, NULL, NULL);
        if (c == INVALID_SOCKET) return 0;
        serve(c);
    }
}

static unsigned short port_of(SOCKET s) {
    struct sockaddr_in a; int len = sizeof(a);
    if (getsockname(s, (struct sockaddr *)&a, &len) != 0) return 0;
    return ntohs(a.sin_port);
}
static SOCKET tcp_listener(unsigned short *port) {
    struct sockaddr_in a; zero(&a, sizeof(a));
    a.sin_family = AF_INET; a.sin_port = 0; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET || bind(s, (struct sockaddr *)&a, sizeof(a)) != 0 || listen(s, 4) != 0) return INVALID_SOCKET;
    *port = port_of(s);
    return s;
}

static int bv_is(struct berval *v, const char *s) {
    return v && v->bv_len == slen(s) && mem_eq((const unsigned char *)v->bv_val, s, (int)v->bv_len) && v->bv_val[v->bv_len] == 0;
}

/* LdapMapErrorToWin32 pairs, grouped by their source (see rt_ldap_map_win32): the table in
   [MS-ERREF] 2.4 "LDAP Error to Win32 Error Mapping", with 0x5d and 0x5e taken by name; the
   ADSI LDAP provider's "Win32 Error Codes" page for the codes MS-ERREF leaves blank; and
   ERROR_DS_GENERIC_ERROR for codes neither page maps. */
static const ULONG MAP_ERREF[][2] = {
    {LDAP_SUCCESS, ERROR_SUCCESS}, {LDAP_OPERATIONS_ERROR, ERROR_OPEN_FAILED},
    {LDAP_PROTOCOL_ERROR, ERROR_INVALID_LEVEL}, {LDAP_TIMELIMIT_EXCEEDED, ERROR_TIMEOUT},
    {LDAP_SIZELIMIT_EXCEEDED, ERROR_MORE_DATA}, {LDAP_COMPARE_FALSE, ERROR_DS_GENERIC_ERROR},
    {LDAP_COMPARE_TRUE, ERROR_DS_GENERIC_ERROR}, {LDAP_AUTH_METHOD_NOT_SUPPORTED, ERROR_ACCESS_DENIED},
    {LDAP_STRONG_AUTH_REQUIRED, ERROR_ACCESS_DENIED}, {LDAP_PARTIAL_RESULTS, ERROR_MORE_DATA},
    {LDAP_ADMIN_LIMIT_EXCEEDED, ERROR_NOT_ENOUGH_QUOTA}, {LDAP_UNAVAILABLE_CRIT_EXTENSION, ERROR_CAN_NOT_COMPLETE},
    {LDAP_NO_SUCH_ATTRIBUTE, ERROR_INVALID_PARAMETER}, {LDAP_UNDEFINED_TYPE, ERROR_DS_GENERIC_ERROR},
    {LDAP_INAPPROPRIATE_MATCHING, ERROR_INVALID_PARAMETER}, {LDAP_CONSTRAINT_VIOLATION, ERROR_INVALID_PARAMETER},
    {LDAP_ATTRIBUTE_OR_VALUE_EXISTS, ERROR_ALREADY_EXISTS}, {LDAP_INVALID_SYNTAX, ERROR_INVALID_NAME},
    {LDAP_NO_SUCH_OBJECT, ERROR_FILE_NOT_FOUND}, {LDAP_ALIAS_PROBLEM, ERROR_DS_GENERIC_ERROR},
    {LDAP_INVALID_DN_SYNTAX, ERROR_INVALID_PARAMETER}, {LDAP_IS_LEAF, ERROR_DS_GENERIC_ERROR},
    {LDAP_ALIAS_DEREF_PROBLEM, ERROR_DS_GENERIC_ERROR}, {LDAP_INAPPROPRIATE_AUTH, ERROR_ACCESS_DENIED},
    {LDAP_INVALID_CREDENTIALS, ERROR_LOGON_FAILURE}, {LDAP_INSUFFICIENT_RIGHTS, ERROR_ACCESS_DENIED},
    {LDAP_BUSY, ERROR_BUSY}, {LDAP_UNAVAILABLE, ERROR_DEV_NOT_EXIST},
    {LDAP_UNWILLING_TO_PERFORM, ERROR_CAN_NOT_COMPLETE}, {LDAP_LOOP_DETECT, ERROR_DS_GENERIC_ERROR},
    {LDAP_SORT_CONTROL_MISSING, ERROR_DS_SORT_CONTROL_MISSING}, {LDAP_OFFSET_RANGE_ERROR, ERROR_DS_OFFSET_RANGE_ERROR},
    {LDAP_NAMING_VIOLATION, ERROR_INVALID_PARAMETER}, {LDAP_OBJECT_CLASS_VIOLATION, ERROR_INVALID_PARAMETER},
    {LDAP_NOT_ALLOWED_ON_NONLEAF, ERROR_CAN_NOT_COMPLETE}, {LDAP_NOT_ALLOWED_ON_RDN, ERROR_ACCESS_DENIED},
    {LDAP_ALREADY_EXISTS, ERROR_ALREADY_EXISTS}, {LDAP_NO_OBJECT_CLASS_MODS, ERROR_ACCESS_DENIED},
    {LDAP_RESULTS_TOO_LARGE, ERROR_INSUFFICIENT_BUFFER}, {LDAP_AFFECTS_MULTIPLE_DSAS, ERROR_CAN_NOT_COMPLETE},
    {LDAP_OTHER, ERROR_DS_GENERIC_ERROR}, {LDAP_SERVER_DOWN, ERROR_BAD_NET_RESP},
    {LDAP_LOCAL_ERROR, ERROR_DS_GENERIC_ERROR}, {LDAP_ENCODING_ERROR, ERROR_UNEXP_NET_ERR},
    {LDAP_DECODING_ERROR, ERROR_UNEXP_NET_ERR}, {LDAP_TIMEOUT, ERROR_SERVICE_REQUEST_TIMEOUT},
    {LDAP_AUTH_UNKNOWN, ERROR_WRONG_PASSWORD}, {LDAP_FILTER_ERROR, ERROR_INVALID_PARAMETER},
    {LDAP_USER_CANCELLED, ERROR_CANCELLED}, {LDAP_PARAM_ERROR, ERROR_INVALID_PARAMETER},
    {LDAP_NO_MEMORY, ERROR_NOT_ENOUGH_MEMORY}, {LDAP_CONNECT_ERROR, ERROR_CONNECTION_REFUSED},
    {LDAP_NOT_SUPPORTED, ERROR_CAN_NOT_COMPLETE}, {LDAP_MORE_RESULTS_TO_RETURN, ERROR_MORE_DATA},
};
static const ULONG MAP_BY_NAME[][2] = {
    {LDAP_CONTROL_NOT_FOUND, ERROR_NOT_FOUND}, {LDAP_NO_RESULTS_RETURNED, ERROR_MORE_DATA},
};
static const ULONG MAP_ADSI[][2] = {
    {LDAP_REFERRAL, ERROR_DS_REFERRAL}, {LDAP_CONFIDENTIALITY_REQUIRED, ERROR_DS_CONFIDENTIALITY_REQUIRED},
    {LDAP_CLIENT_LOOP, ERROR_DS_CLIENT_LOOP}, {LDAP_REFERRAL_LIMIT_EXCEEDED, ERROR_DS_REFERRAL_LIMIT_EXCEEDED},
};
static const ULONG MAP_GENERIC[][2] = {
    {LDAP_SASL_BIND_IN_PROGRESS, ERROR_DS_GENERIC_ERROR}, {LDAP_VIRTUAL_LIST_VIEW_ERROR, ERROR_DS_GENERIC_ERROR},
    {0x0f, ERROR_DS_GENERIC_ERROR}, {0x1234, ERROR_DS_GENERIC_ERROR},
};
/* Checks every pair of a table and prints the first LDAP code that maps to something else. */
static void check_map(const char *name, const ULONG (*t)[2], int n) {
    int i = 0;
    while (i < n && LdapMapErrorToWin32(t[i][0]) == t[i][1]) i++;
    check_num(name, i == n, i < n ? t[i][0] : 0);
}

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    unsigned short port = 0;
    g_listener = tcp_listener(&port);
    check("listener", g_listener != INVALID_SOCKET && port != 0);
    CloseHandle(CreateThread(NULL, 0, server_thread, NULL, 0, NULL));

    /* Messages and the error mapping. */
    check("err2string_success", seq(ldap_err2string(LDAP_SUCCESS), "Success"));
    /* RFC 4511 also uses protocolError for a bind with an LDAP version the server doesn't
       support, so the text names no cause. */
    check("err2string_protocol", seq(ldap_err2string(LDAP_PROTOCOL_ERROR), "A protocol error occurred"));
    check("err2string_credentials", seq(ldap_err2string(LDAP_INVALID_CREDENTIALS), "The credentials are not valid"));
    check("err2string_server_down", seq(ldap_err2string(LDAP_SERVER_DOWN), "The LDAP server cannot be reached"));
    check("err2string_filter", seq(ldap_err2string(LDAP_FILTER_ERROR), "The search filter is not valid"));
    check("err2string_sort_control", seq(ldap_err2string(LDAP_SORT_CONTROL_MISSING), "The server requires a sort control for this search"));
    check("err2string_referral_limit", seq(ldap_err2string(LDAP_REFERRAL_LIMIT_EXCEEDED), "The referral hop limit was exceeded"));
    check("err2string_gap", seq(ldap_err2string(0x0f), "Unknown LDAP error"));
    check("err2string_unknown", seq(ldap_err2string(0x1234), "Unknown LDAP error"));
    check("err2string_w", wseq(ldap_err2stringW(LDAP_NO_SUCH_OBJECT), L"The object does not exist"));
    check_map("map_error_erref", MAP_ERREF, sizeof(MAP_ERREF) / sizeof(MAP_ERREF[0]));
    check_map("map_error_by_name", MAP_BY_NAME, sizeof(MAP_BY_NAME) / sizeof(MAP_BY_NAME[0]));
    check_map("map_error_adsi", MAP_ADSI, sizeof(MAP_ADSI) / sizeof(MAP_ADSI[0]));
    check_map("map_error_generic", MAP_GENERIC, sizeof(MAP_GENERIC) / sizeof(MAP_GENERIC[0]));

    /* A session connects on its first operation. */
    LDAP *ld = ldap_init("127.0.0.1", port);
    check("init", ld != NULL && LdapGetLastError() == LDAP_SUCCESS);
    check_num("default_version_2", ld->ld_version == LDAP_VERSION2, ld->ld_version);
    ULONG v3 = LDAP_VERSION3, v9 = 9;
    check("set_version", ldap_set_option(ld, LDAP_OPT_PROTOCOL_VERSION, &v3) == LDAP_SUCCESS && ld->ld_version == 3);
    check("set_bad_version", ldap_set_option(ld, LDAP_OPT_PROTOCOL_VERSION, &v9) == LDAP_PARAM_ERROR && ld->ld_version == 3);
    check("set_referrals_off", ldap_set_option(ld, LDAP_OPT_REFERRALS, LDAP_OPT_OFF) == LDAP_SUCCESS);
    check("set_unknown_option", ldap_set_option(ld, 0x7777, &v3) == LDAP_PARAM_ERROR && LdapGetLastError() == LDAP_PARAM_ERROR);

    SetLastError(0);
    ULONG rc = ldap_simple_bind_s(ld, (PCHAR)ADMIN, "wrong");
    check_num("bind_wrong_password", rc == LDAP_INVALID_CREDENTIALS, rc);
    check("bind_wrong_last_error", LdapGetLastError() == LDAP_INVALID_CREDENTIALS && GetLastError() == ERROR_LOGON_FAILURE
                                   && ld->ld_errno == LDAP_INVALID_CREDENTIALS);
    rc = ldap_simple_bind_s(ld, (PCHAR)ADMIN, "secret");
    check_num("bind", rc == LDAP_SUCCESS && LdapGetLastError() == LDAP_SUCCESS, rc);

    /* Filters that don't parse fail before anything is sent. */
    PCHAR attrs[] = { "cn", "mail", NULL };
    const char *bad[] = { "(cn=a", "(&(cn=a)", "(cn=\\zz)", "(cn=a)(sn=b)", "((cn=a))", "(!(a=1)(b=2))", "(=a)", "" };
    for (int i = 0; i < (int)(sizeof(bad) / sizeof(bad[0])); i++) {
        LDAPMessage *res = (LDAPMessage *)1;
        rc = ldap_search_s(ld, (PCHAR)BASE, LDAP_SCOPE_SUBTREE, (PCHAR)bad[i], attrs, 0, &res);
        check_num("bad_filter", rc == LDAP_FILTER_ERROR && res == NULL && LdapGetLastError() == LDAP_FILTER_ERROR, rc);
    }

    /* The search: two entries and a reference that is skipped. */
    LDAPMessage *res = NULL;
    rc = ldap_search_s(ld, (PCHAR)BASE, LDAP_SCOPE_SUBTREE, (PCHAR)FILTER, attrs, 0, &res);
    check_num("search", rc == LDAP_SUCCESS && res != NULL, rc);
    check_num("search_request_bytes", g_bad_requests == 0, (unsigned)g_bad_requests);
    LDAPMessage *e = res ? ldap_first_entry(ld, res) : NULL;
    check("first_entry", e != NULL && e->lm_msgtype == LDAP_RES_SEARCH_ENTRY);
    if (e) {
        PCHAR dn = ldap_get_dn(ld, e);
        check("get_dn", dn && seq(dn, "cn=John,dc=example,dc=org"));
        ldap_memfree(dn);
        BerElement *ber = NULL;
        PCHAR a = ldap_first_attribute(ld, e, &ber);
        check("first_attribute", a && seq(a, "cn") && ber != NULL);
        struct berval **vals = a ? ldap_get_values_len(ld, e, a) : NULL;
        check("values_cn", vals && bv_is(vals[0], "John") && vals[1] == NULL);
        ldap_value_free_len(vals);
        ldap_memfree(a);
        a = ldap_next_attribute(ld, e, ber);
        check("next_attribute", a && seq(a, "mail"));
        vals = a ? ldap_get_values_len(ld, e, a) : NULL;
        check("values_mail", vals && bv_is(vals[0], "john@example.org") && bv_is(vals[1], "j@example.org") && vals[2] == NULL);
        ldap_value_free_len(vals);
        ldap_memfree(a);
        check("attributes_end", ldap_next_attribute(ld, e, ber) == NULL);
        ber_free(ber, 0);
        vals = ldap_get_values_len(ld, e, "CN");
        check("values_case_insensitive", vals && bv_is(vals[0], "John"));
        ldap_value_free_len(vals);
        check("values_missing", ldap_get_values_len(ld, e, "sn") == NULL && LdapGetLastError() == LDAP_NO_SUCH_ATTRIBUTE);
        LDAPMessage *e2 = ldap_next_entry(ld, e);
        dn = e2 ? ldap_get_dn(ld, e2) : NULL;
        check("second_entry", dn && seq(dn, "cn=Jon,dc=example,dc=org"));
        ldap_memfree(dn);
        check("entries_end", e2 && ldap_next_entry(ld, e2) == NULL);
        check("chain_ends_with_result", e2 && e2->lm_chain && e2->lm_chain->lm_msgtype == LDAP_RES_SEARCH_RESULT && e2->lm_chain->lm_chain == NULL);
    }
    check("msgfree", ldap_msgfree(res) == LDAP_SUCCESS);

    /* The wide functions send the same request. */
    PWCHAR wattrs[] = { L"cn", L"mail", NULL };
    WCHAR wfilter[256];
    for (int i = 0; ; i++) { wfilter[i] = (WCHAR)FILTER[i]; if (!FILTER[i]) break; }
    res = NULL;
    rc = ldap_search_sW(ld, L"dc=example,dc=org", LDAP_SCOPE_SUBTREE, wfilter, wattrs, 0, &res);
    check_num("search_w", rc == LDAP_SUCCESS && res && g_bad_requests == 0, rc);
    e = res ? ldap_first_entry(ld, res) : NULL;
    if (e) {
        PWCHAR dn = ldap_get_dnW(ld, e);
        check("get_dn_w", dn && wseq(dn, L"cn=John,dc=example,dc=org"));
        ldap_memfreeW(dn);
        BerElement *ber = NULL;
        PWCHAR a = ldap_first_attributeW(ld, e, &ber);
        check("first_attribute_w", a && wseq(a, L"cn"));
        struct berval **vals = a ? ldap_get_values_lenW(ld, e, a) : NULL;
        check("values_w", vals && bv_is(vals[0], "John"));
        ldap_value_free_len(vals);
        ldap_memfreeW(a);
        a = ldap_next_attributeW(ld, e, ber);
        check("next_attribute_w", a && wseq(a, L"mail"));
        ldap_memfreeW(a);
        ber_free(ber, 0);
    } else {
        check("get_dn_w", 0);
    }
    ldap_msgfree(res);

    /* A base the server doesn't have: the error, and a result with no entries. */
    res = NULL;
    rc = ldap_search_s(ld, "ou=missing,dc=example,dc=org", LDAP_SCOPE_BASE, NULL, NULL, 0, &res);
    check_num("search_no_such_object", rc == LDAP_NO_SUCH_OBJECT && LdapGetLastError() == LDAP_NO_SUCH_OBJECT, rc);
    check("no_such_object_result", res != NULL && ldap_first_entry(ld, res) == NULL && res->lm_returncode == LDAP_NO_SUCH_OBJECT);
    ldap_msgfree(res);
    check("bad_scope", ldap_search_s(ld, (PCHAR)BASE, 7, NULL, NULL, 0, &res) == LDAP_PARAM_ERROR);

    /* After losing the connection it bound, the session does not search again anonymously: it
       fails until the caller binds again. */
    res = NULL;
    rc = ldap_search_s(ld, "dc=drop", LDAP_SCOPE_BASE, NULL, NULL, 0, &res);
    check_num("search_connection_lost", rc == LDAP_SERVER_DOWN && res == NULL, rc);
    rc = ldap_search_s(ld, (PCHAR)BASE, LDAP_SCOPE_SUBTREE, (PCHAR)FILTER, attrs, 0, &res);
    check_num("search_after_lost_bind_needs_rebind", rc == LDAP_SERVER_DOWN && res == NULL, rc);
    if (res) ldap_msgfree(res);
    res = NULL;
    rc = ldap_simple_bind_s(ld, (PCHAR)ADMIN, "wrong");
    check_num("rejected_rebind", rc == LDAP_INVALID_CREDENTIALS, rc);
    rc = ldap_search_s(ld, (PCHAR)BASE, LDAP_SCOPE_SUBTREE, (PCHAR)FILTER, attrs, 0, &res);
    check_num("search_after_rejected_rebind", rc == LDAP_SERVER_DOWN && res == NULL, rc);
    if (res) ldap_msgfree(res);
    res = NULL;
    rc = ldap_simple_bind_s(ld, (PCHAR)ADMIN, "secret");
    check_num("rebind_after_lost_connection", rc == LDAP_SUCCESS, rc);
    rc = ldap_search_s(ld, (PCHAR)BASE, LDAP_SCOPE_SUBTREE, (PCHAR)FILTER, attrs, 0, &res);
    check_num("search_after_rebind", rc == LDAP_SUCCESS && res != NULL, rc);
    if (res) ldap_msgfree(res);
    check("unbind", ldap_unbind_s(ld) == LDAP_SUCCESS);

    /* The SSPI methods are not available: a Negotiate or NTLM bind with the current user's
       credentials fails instead of binding anonymously. An explicit anonymous simple bind works. */
    ld = ldap_initW(L"127.0.0.1", port);
    rc = ld ? ldap_bind_s(ld, NULL, NULL, LDAP_AUTH_NEGOTIATE) : 0;
    check_num("bind_negotiate_unsupported", rc == LDAP_AUTH_METHOD_NOT_SUPPORTED && LdapGetLastError() == LDAP_AUTH_METHOD_NOT_SUPPORTED, rc);
    rc = ld ? ldap_bind_s(ld, NULL, NULL, LDAP_AUTH_NTLM) : 0;
    check_num("bind_ntlm_unsupported", rc == LDAP_AUTH_METHOD_NOT_SUPPORTED && LdapGetLastError() == LDAP_AUTH_METHOD_NOT_SUPPORTED, rc);
    rc = ld ? ldap_simple_bind_s(ld, NULL, NULL) : 0xFF;
    check_num("bind_simple_anonymous", rc == LDAP_SUCCESS && LdapGetLastError() == LDAP_SUCCESS, rc);
    check("bind_simple_w", ld && ldap_simple_bind_sW(ld, L"cn=admin,dc=example,dc=org", L"secret") == LDAP_SUCCESS);
    check("bind_sasl_unsupported", ld && ldap_bind_s(ld, NULL, "x", LDAP_AUTH_SASL) == LDAP_AUTH_METHOD_NOT_SUPPORTED);
    /* Asking for SSL on the connected plaintext session must fail: there is no TLS to give. */
    ULONG on = 1;
    check("ssl_on_connected_session_refused", ld && ldap_set_option(ld, LDAP_OPT_SSL, &on) == LDAP_NOT_SUPPORTED);
    ULONG off = 0;
    check("ssl_off_allowed", ld && ldap_set_option(ld, LDAP_OPT_SSL, &off) == LDAP_SUCCESS);
    if (ld) ldap_unbind_s(ld);
    /* Nor on a session that has not connected yet. */
    ld = ldap_init("127.0.0.1", port);
    check("ssl_on_before_connect_refused", ld && ldap_set_option(ld, LDAP_OPT_SSL, &on) == LDAP_NOT_SUPPORTED);
    if (ld) ldap_unbind_s(ld);

    /* A port nobody listens on. */
    unsigned short dead = 0;
    SOCKET tmp = tcp_listener(&dead);
    closesocket(tmp);
    ld = ldap_init("127.0.0.1", dead);
    SetLastError(0);
    rc = ld ? ldap_simple_bind_s(ld, NULL, NULL) : 0;
    check_num("closed_port_server_down", rc == LDAP_SERVER_DOWN && LdapGetLastError() == LDAP_SERVER_DOWN, rc);
    check_num("closed_port_last_error", GetLastError() == ERROR_BAD_NET_RESP, GetLastError());
    res = (LDAPMessage *)1;
    rc = ld ? ldap_search_s(ld, (PCHAR)BASE, LDAP_SCOPE_SUBTREE, (PCHAR)FILTER, attrs, 0, &res) : 0;
    check_num("closed_port_search", rc == LDAP_SERVER_DOWN && res == NULL, rc);
    if (ld) ldap_unbind_s(ld);

    /* ldaps can't be done here: it fails on first use instead of talking in clear text. */
    ld = ldap_sslinit("127.0.0.1", port, 1);
    rc = ld ? ldap_simple_bind_s(ld, NULL, NULL) : 0;
    check_num("ldaps_not_supported", ld && rc == LDAP_NOT_SUPPORTED, rc);
    if (ld) ldap_unbind_s(ld);

    check("null_session", ldap_unbind_s(NULL) == LDAP_PARAM_ERROR && ldap_simple_bind_s(NULL, NULL, NULL) == LDAP_PARAM_ERROR);
    finish("glue_ldap");
}
