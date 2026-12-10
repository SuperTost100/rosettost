//! advapi32 security (tokens for the current user, SIDs, security descriptors, privileges),
//! random numbers and hashes (advapi32 CryptoAPI, bcrypt), userenv profile folders, dbghelp
//! ImageNtHeader, vectored exception handler registration, the documented failures of SSPI
//! (secur32), and the crypt32 certificate stores (ROOT serves the host's trust anchors).

pub const GLUE_SECURITY_C: &str = r##"
#include <stddef.h>
#include <pwd.h>
#include <grp.h>
#if defined(__linux__)
#include <sys/random.h>
#endif

static void rt_random_bytes(void *buf, size_t n) {
#ifdef __APPLE__
    arc4random_buf(buf, n);
#else
    uint8_t *p = (uint8_t*)buf;
    while (n > 0) {
        ssize_t got = getrandom(p, n, 0);
        if (got < 0) { if (errno == EINTR) continue; rt_trap("getrandom failed"); }
        p += got; n -= (size_t)got;
    }
#endif
}

/* --- SIDs. The current user is S-1-5-21-<machine>-<1000 + uid>; the machine part is a hash of
   the host name, stable for this Mac. --- */
static size_t rt_sid_len(const uint8_t *sid) { return 8u + 4u * sid[1]; }
static bool rt_sid_valid(const uint8_t *sid) { return sid && sid[0] == 1 && sid[1] <= 15; }

static size_t rt_sid_make(uint8_t *out, uint64_t auth, int n, const uint32_t *sub) {
    out[0] = 1; out[1] = (uint8_t)n;
    for (int i = 0; i < 6; i++) out[2 + i] = (uint8_t)(auth >> (8 * (5 - i)));
    for (int i = 0; i < n; i++) memcpy(out + 8 + 4 * i, &sub[i], 4);
    return 8u + 4u * (size_t)n;
}

/* The SID of a WELL_KNOWN_SID_TYPE that needs no domain (World, Local, Interactive, Authenticated
   Users, Local System, Administrators, Users), or 0 for the others. */
static size_t rt_well_known_sid(uint32_t type, uint8_t out[68]) {
    static const uint32_t z = 0, w4 = 4, e = 11, sy = 18, ba[2] = { 32, 544 }, bu[2] = { 32, 545 };
    switch (type) {
    case 1: return rt_sid_make(out, 1, 1, &z);
    case 2: return rt_sid_make(out, 2, 1, &z);
    case 11: return rt_sid_make(out, 5, 1, &w4); /* WinInteractiveSid, S-1-5-4 */
    case 17: return rt_sid_make(out, 5, 1, &e);
    case 22: return rt_sid_make(out, 5, 1, &sy);
    case 26: return rt_sid_make(out, 5, 2, ba);
    case 27: return rt_sid_make(out, 5, 2, bu);
    default: return 0;
    }
}

static size_t rt_user_sid(uint8_t *out) {
    char host[256] = "localhost";
    gethostname(host, sizeof(host));
    uint32_t h = 2166136261u;
    for (const char *p = host; *p && *p != '.'; p++) { h ^= (uint8_t)*p; h *= 16777619u; }
    uint32_t sub[5] = { 21, 0x10000000u | (h & 0x0FFFFFFFu), 0x20000000u | ((h >> 4) & 0x0FFFFFFFu), 0x30000000u | ((h >> 8) & 0x0FFFFFFFu), 1000u + (uint32_t)geteuid() };
    return rt_sid_make(out, 5, 5, sub);
}

/* The SID for a host uid (file owners). */
static size_t rt_uid_sid(uint8_t *out, uid_t uid) {
    size_t n = rt_user_sid(out);
    uint32_t rid = 1000u + (uint32_t)uid;
    memcpy(out + 8 + 4 * 4, &rid, 4);
    return n;
}

static bool rt_sid_is(const uint8_t *sid, uint64_t auth, int n, const uint32_t *sub) {
    uint8_t want[68];
    size_t l = rt_sid_make(want, auth, n, sub);
    return rt_sid_valid(sid) && rt_sid_len(sid) == l && memcmp(sid, want, l) == 0;
}

/* Groups the current user belongs to: Everyone, Local, Interactive, Authenticated Users,
   Users, and Administrators only when running as root (an elevated token). */
static bool rt_user_in_sid(const uint8_t *sid) {
    uint8_t me[68];
    size_t ml = rt_user_sid(me);
    if (rt_sid_valid(sid) && rt_sid_len(sid) == ml && memcmp(sid, me, ml) == 0) return true;
    static const uint32_t zero = 0, four = 4, eleven = 11, users[2] = { 32, 545 }, admins[2] = { 32, 544 };
    if (rt_sid_is(sid, 1, 1, &zero) || rt_sid_is(sid, 2, 1, &zero) || rt_sid_is(sid, 5, 1, &four) || rt_sid_is(sid, 5, 1, &eleven) || rt_sid_is(sid, 5, 2, users)) return true;
    if (geteuid() == 0 && rt_sid_is(sid, 5, 2, admins)) return true;
    return false;
}

static bool rt_sid_to_string(const uint8_t *sid, char *out, size_t cap) {
    if (!rt_sid_valid(sid)) return false;
    uint64_t auth = 0;
    for (int i = 0; i < 6; i++) auth = (auth << 8) | sid[2 + i];
    size_t o = (size_t)snprintf(out, cap, "S-1-%llu", (unsigned long long)auth);
    for (int i = 0; i < sid[1] && o < cap; i++) { uint32_t s; memcpy(&s, sid + 8 + 4 * i, 4); o += (size_t)snprintf(out + o, cap - o, "-%u", s); }
    return o < cap;
}

/* SDDL SID strings: S-1-... or the two-letter aliases. */
static size_t rt_sid_from_string(const char *s, size_t len, uint8_t *out) {
    char tmp[256];
    if (len >= sizeof(tmp)) return 0;
    memcpy(tmp, s, len); tmp[len] = '\0';
    static const uint32_t zero = 0, eighteen = 18, eleven = 11, four = 4;
    if (len == 2) {
        uint32_t ba[2] = { 32, 544 }, bu[2] = { 32, 545 };
        if (!strcmp(tmp, "WD")) return rt_sid_make(out, 1, 1, &zero);
        if (!strcmp(tmp, "SY")) return rt_sid_make(out, 5, 1, &eighteen);
        if (!strcmp(tmp, "AU")) return rt_sid_make(out, 5, 1, &eleven);
        if (!strcmp(tmp, "IU")) return rt_sid_make(out, 5, 1, &four);
        if (!strcmp(tmp, "BA")) return rt_sid_make(out, 5, 2, ba);
        if (!strcmp(tmp, "BU")) return rt_sid_make(out, 5, 2, bu);
        if (!strcmp(tmp, "CO")) return rt_sid_make(out, 3, 1, &zero);
        if (!strcmp(tmp, "OW")) { uint32_t ow[1] = { 4 }; return rt_sid_make(out, 3, 1, ow); }
        return 0;
    }
    if (strncasecmp(tmp, "S-1-", 4) != 0) return 0;
    char *p = tmp + 4, *end;
    unsigned long long auth = strtoull(p, &end, 10);
    if (end == p) return 0;
    uint32_t sub[15]; int n = 0;
    while (*end == '-' && n < 15) { p = end + 1; sub[n++] = (uint32_t)strtoul(p, &end, 10); if (end == p) return 0; }
    if (*end) return 0;
    return rt_sid_make(out, auth, n, sub);
}

/* --- Tokens: kernel objects of type RT_KO_TOKEN for the current user --- */
static _Thread_local bool g_thread_impersonating = false;
static uint64_t rt_new_token(bool impersonation) {
    RtKObj *o = NULL;
    uint64_t h = rt_ko_create(RT_KO_TOKEN, NULL, &o, NULL);
    if (h) { pthread_mutex_lock(&g_ko_mu); o->exit_code = impersonation ? 2u : 1u; pthread_mutex_unlock(&g_ko_mu); }
    return h;
}
static int rt_token_type(uint64_t h) {
    /* GetCurrentProcessToken() (-4) and GetCurrentThreadEffectiveToken() (-6) name the process
       token; GetCurrentThreadToken() (-5) names an impersonation token no thread has here. */
    if (h == (uint64_t)-4LL || h == (uint64_t)-6LL) return 1; /* TokenPrimary */
    pthread_mutex_lock(&g_ko_mu);
    RtKObj *o = rt_ko_get_locked(h);
    int t = (o && o->type == RT_KO_TOKEN) ? (int)o->exit_code : 0;
    pthread_mutex_unlock(&g_ko_mu);
    return t;
}

/* Lay out SID_AND_ATTRIBUTES-style answers: pointers point inside the caller's buffer. */
static uint64_t rt_win_token_info(uint64_t tok, uint32_t cls, uint8_t *buf, uint32_t len, uint32_t *ret) {
    int tt = rt_token_type(tok);
    if (!tt) { g_last_error = 6; return 0; }
    uint8_t tmp[1024]; memset(tmp, 0, sizeof(tmp));
    uint8_t sid[68]; size_t sl;
    size_t need = 0;
    /* The structures hold pointers into the buffer itself: guest addresses of RT_TOK_PTR bytes. */
#ifdef RT_ARCH_X86
    const size_t RT_TOK_PTR = 4;
    uint64_t base = rt_x86_va_of(buf);
#else
    const size_t RT_TOK_PTR = 8;
    uint64_t base = (uint64_t)(uintptr_t)buf;
#endif
    switch (cls) {
    case 1: case 4: case 5: { /* TokenUser {SID_AND_ATTRIBUTES}, TokenOwner {PSID}, TokenPrimaryGroup {PSID} */
        if (cls == 5) { static const uint32_t users[2] = { 32, 545 }; sl = rt_sid_make(sid, 5, 2, users); }
        else sl = rt_user_sid(sid);
        size_t hdr = (cls == 1) ? 2 * RT_TOK_PTR : RT_TOK_PTR;
        need = hdr + sl;
        uint64_t p = base + hdr;
        memcpy(tmp, &p, RT_TOK_PTR);
        memcpy(tmp + hdr, sid, sl);
        break;
    }
    case 2: { /* TokenGroups: Everyone, Users, Authenticated Users, and Administrators when root */
        static const uint32_t zero = 0, eleven = 11, users[2] = { 32, 545 }, admins[2] = { 32, 544 };
        uint8_t sids[4][68]; size_t lens[4]; uint32_t n = 0;
        lens[n] = rt_sid_make(sids[n], 1, 1, &zero); n++;
        lens[n] = rt_sid_make(sids[n], 5, 2, users); n++;
        lens[n] = rt_sid_make(sids[n], 5, 1, &eleven); n++;
        if (geteuid() == 0) { lens[n] = rt_sid_make(sids[n], 5, 2, admins); n++; }
        size_t off = RT_TOK_PTR + 2 * RT_TOK_PTR * (size_t)n;
        memcpy(tmp, &n, 4);
        for (uint32_t i = 0; i < n; i++) {
            uint64_t p = base + off; uint32_t attr = 7; /* MANDATORY | ENABLED_BY_DEFAULT | ENABLED */
            size_t e = RT_TOK_PTR + 2 * RT_TOK_PTR * i;
            memcpy(tmp + e, &p, RT_TOK_PTR); memcpy(tmp + e + RT_TOK_PTR, &attr, 4);
            memcpy(tmp + off, sids[i], lens[i]); off += lens[i];
        }
        need = off;
        break;
    }
    case 3: need = 4; break;                 /* TokenPrivileges: none */
    case 6: need = RT_TOK_PTR; break;        /* TokenDefaultDacl: NULL */
    case 8: need = 4; { uint32_t v = (uint32_t)tt; memcpy(tmp, &v, 4); } break; /* TokenType */
    case 9: if (tt != 2) { g_last_error = 87; return 0; } need = 4; { uint32_t v = 2; memcpy(tmp, &v, 4); } break; /* SecurityImpersonation */
    case 10: { /* TokenStatistics */
        need = 56;
        uint32_t ttype = (uint32_t)tt;
        memcpy(tmp + 32, &ttype, 4);
        uint64_t luid = (uint64_t)tok; memcpy(tmp, &luid, 8);
        break;
    }
    case 12: case 18: case 20: case 23: case 24: case 26: case 29: { /* DWORD classes */
        uint32_t v = 0;
        if (cls == 12) v = 1;                       /* TokenSessionId */
        if (cls == 18) v = 1;                       /* TokenElevationTypeDefault */
        if (cls == 20) v = geteuid() == 0 ? 1 : 0;  /* TokenElevation */
        need = 4; memcpy(tmp, &v, 4);
        break;
    }
    case 25: { /* TokenIntegrityLevel: medium, or high when root */
        uint32_t rid = geteuid() == 0 ? 0x3000u : 0x2000u;
        sl = rt_sid_make(sid, 16, 1, &rid);
        need = 2 * RT_TOK_PTR + sl;
        uint64_t p = base + 2 * RT_TOK_PTR; uint32_t attr = 0x20; /* SE_GROUP_INTEGRITY */
        memcpy(tmp, &p, RT_TOK_PTR); memcpy(tmp + RT_TOK_PTR, &attr, 4); memcpy(tmp + 2 * RT_TOK_PTR, sid, sl);
        break;
    }
    case 19: g_last_error = 1312; return 0; /* TokenLinkedToken: ERROR_NO_SUCH_LOGON_SESSION */
    default: g_last_error = 87; return 0;
    }
    if (ret) *ret = (uint32_t)need;
    if (!buf || len < need) { g_last_error = 122; return 0; }
    memcpy(buf, tmp, need);
    return 1;
}

typedef struct { const char *name; uint32_t luid; } RtPriv;
static const RtPriv g_privs[] = {
    { "SeCreateTokenPrivilege", 2 }, { "SeAssignPrimaryTokenPrivilege", 3 }, { "SeLockMemoryPrivilege", 4 },
    { "SeIncreaseQuotaPrivilege", 5 }, { "SeMachineAccountPrivilege", 6 }, { "SeTcbPrivilege", 7 },
    { "SeSecurityPrivilege", 8 }, { "SeTakeOwnershipPrivilege", 9 }, { "SeLoadDriverPrivilege", 10 },
    { "SeSystemProfilePrivilege", 11 }, { "SeSystemtimePrivilege", 12 }, { "SeProfileSingleProcessPrivilege", 13 },
    { "SeIncreaseBasePriorityPrivilege", 14 }, { "SeCreatePagefilePrivilege", 15 }, { "SeCreatePermanentPrivilege", 16 },
    { "SeBackupPrivilege", 17 }, { "SeRestorePrivilege", 18 }, { "SeShutdownPrivilege", 19 }, { "SeDebugPrivilege", 20 },
    { "SeAuditPrivilege", 21 }, { "SeSystemEnvironmentPrivilege", 22 }, { "SeChangeNotifyPrivilege", 23 },
    { "SeRemoteShutdownPrivilege", 24 }, { "SeUndockPrivilege", 25 }, { "SeManageVolumePrivilege", 28 },
    { "SeImpersonatePrivilege", 29 }, { "SeCreateGlobalPrivilege", 30 }, { "SeIncreaseWorkingSetPrivilege", 33 },
    { "SeTimeZonePrivilege", 34 }, { "SeCreateSymbolicLinkPrivilege", 35 },
};

static uint64_t rt_win_lookup_privilege(const char *system, const char *name, uint64_t *luid) {
    if (system && *system) { g_last_error = 1722; return 0; } /* RPC_S_SERVER_UNAVAILABLE: no remote lookups */
    if (!name || !luid) { g_last_error = 87; return 0; }
    for (size_t i = 0; i < sizeof(g_privs) / sizeof(g_privs[0]); i++) {
        if (strcasecmp(g_privs[i].name, name) == 0) { *luid = g_privs[i].luid; return 1; }
    }
    g_last_error = 1313; /* ERROR_NO_SUCH_PRIVILEGE */
    return 0;
}

/* --- Security descriptors (absolute, or self-relative when SE_SELF_RELATIVE is set) --- */
static uint64_t rt_sd_field(const uint8_t *sd, int which) { /* 0 owner, 1 group, 2 sacl, 3 dacl */
    uint16_t ctl = 0; memcpy(&ctl, sd + 2, 2);
    if (ctl & 0x8000u) { uint32_t off = 0; memcpy(&off, sd + 4 + 4 * which, 4); return off ? (uint64_t)(uintptr_t)(sd + off) : 0; }
    uint64_t p = 0; memcpy(&p, sd + 8 + 8 * which, 8); return p;
}

/* GetSecurityDescriptorLength, as RtlLengthSecurityDescriptor computes it: the header (20 bytes
   self-relative, sizeof(SECURITY_DESCRIPTOR), which is 40, absolute) plus the owner, the group
   and the ACLs the descriptor has, each rounded up to 4 bytes. It reads only the descriptor,
   which may be a copy the program made (Go's x/sys/windows copies the one GetNamedSecurityInfo
   returns). */
static uint32_t rt_sd_length(const uint8_t *sd) {
    uint16_t ctl = 0; memcpy(&ctl, sd + 2, 2);
    uint32_t len = (ctl & 0x8000u) ? 20u : 40u; /* SE_SELF_RELATIVE */
    for (int which = 0; which < 4; which++) {
        if (which == 2 && !(ctl & 0x10u)) continue; /* SE_SACL_PRESENT */
        if (which == 3 && !(ctl & 0x4u)) continue;  /* SE_DACL_PRESENT */
        const uint8_t *p = (const uint8_t *)(uintptr_t)rt_sd_field(sd, which);
        if (!p) continue;
        uint32_t n = 0;
        if (which < 2) n = (uint32_t)rt_sid_len(p);
        else { uint16_t sz = 0; memcpy(&sz, p + 2, 2); n = sz; }
        len += (n + 3u) & ~3u;
    }
    return len;
}

static uint64_t rt_win_sd_set(uint8_t *sd, int which, uint64_t value, uint16_t present_bit, bool present, uint16_t defaulted_bit, bool defaulted) {
    if (!sd || sd[0] != 1) { g_last_error = 1338; return 0; } /* ERROR_INVALID_SECURITY_DESCR */
    uint16_t ctl = 0; memcpy(&ctl, sd + 2, 2);
    if (ctl & 0x8000u) { g_last_error = 1338; return 0; }
    memcpy(sd + 8 + 8 * which, &value, 8);
    if (present_bit) ctl = present ? (uint16_t)(ctl | present_bit) : (uint16_t)(ctl & ~present_bit);
    ctl = defaulted ? (uint16_t)(ctl | defaulted_bit) : (uint16_t)(ctl & ~defaulted_bit);
    memcpy(sd + 2, &ctl, 2);
    return 1;
}

/* A self-relative security descriptor with an owner, a group and a DACL of (mask, sid, deny)
   ACEs, allocated with LocalAlloc. */
typedef struct { uint8_t type, flags; uint32_t mask; uint8_t sid[68]; } RtAce;
static uint8_t *rt_build_sd(const uint8_t *owner, const uint8_t *group, const RtAce *aces, int naces, bool dacl_present, bool protect, size_t *len_out) {
    size_t ol = owner ? rt_sid_len(owner) : 0, gl = group ? rt_sid_len(group) : 0;
    size_t acl_len = 8;
    for (int i = 0; i < naces; i++) acl_len += 8 + rt_sid_len(aces[i].sid);
    size_t total = 20 + ol + gl + (dacl_present ? acl_len : 0);
    uint8_t *sd = (uint8_t*)(uintptr_t)rt_win_heap_alloc(8u, total);
    if (!sd) { g_last_error = 8; return NULL; }
    uint16_t ctl = 0x8000u | (dacl_present ? 0x4u : 0) | (protect ? 0x1000u : 0);
    sd[0] = 1; memcpy(sd + 2, &ctl, 2);
    uint32_t off = 20;
    if (owner) { memcpy(sd + 4, &off, 4); memcpy(sd + off, owner, ol); off += (uint32_t)ol; }
    if (group) { memcpy(sd + 8, &off, 4); memcpy(sd + off, group, gl); off += (uint32_t)gl; }
    if (dacl_present) {
        memcpy(sd + 16, &off, 4);
        uint8_t *acl = sd + off;
        acl[0] = 2; uint16_t al = (uint16_t)acl_len, cnt = (uint16_t)naces;
        memcpy(acl + 2, &al, 2); memcpy(acl + 4, &cnt, 2);
        size_t p = 8;
        for (int i = 0; i < naces; i++) {
            size_t sl = rt_sid_len(aces[i].sid);
            uint16_t asz = (uint16_t)(8 + sl);
            acl[p] = aces[i].type; acl[p + 1] = aces[i].flags; memcpy(acl + p + 2, &asz, 2);
            memcpy(acl + p + 4, &aces[i].mask, 4); memcpy(acl + p + 8, aces[i].sid, sl);
            p += asz;
        }
    }
    if (len_out) *len_out = total;
    return sd;
}

/* SDDL: "O:<sid>G:<sid>D:[P](A|D;flags;rights;;;<sid>)...". Rights are letter codes (GA, GR,
   GW, GX, FA, FR, FW, FX, KA, KR, KW) or a hex number. shortcut: object-type ACEs, SACLs and
   conditional ACEs are not parsed; they fail with ERROR_INVALID_PARAMETER. */
static uint32_t rt_sddl_rights(const char *s, size_t n) {
    if (n > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { char t[16]; snprintf(t, sizeof(t), "%.*s", (int)n, s); return (uint32_t)strtoul(t, NULL, 16); }
    uint32_t m = 0;
    for (size_t i = 0; i + 1 < n + 1 && i < n; i += 2) {
        char a = s[i], b = (i + 1 < n) ? s[i + 1] : 0;
        if (a == 'G' && b == 'A') m |= 0x10000000u; else if (a == 'G' && b == 'R') m |= 0x80000000u;
        else if (a == 'G' && b == 'W') m |= 0x40000000u; else if (a == 'G' && b == 'X') m |= 0x20000000u;
        else if (a == 'F' && b == 'A') m |= 0x1F01FFu; else if (a == 'F' && b == 'R') m |= 0x120089u;
        else if (a == 'F' && b == 'W') m |= 0x120116u; else if (a == 'F' && b == 'X') m |= 0x1200A0u;
        else if (a == 'K' && b == 'A') m |= 0xF003Fu; else if (a == 'K' && b == 'R') m |= 0x20019u;
        else if (a == 'K' && b == 'W') m |= 0x20006u; else if (a == 'R' && b == 'C') m |= 0x20000u;
        else if (a == 'S' && b == 'D') m |= 0x10000u; else if (a == 'W' && b == 'D') m |= 0x40000u;
        else if (a == 'W' && b == 'O') m |= 0x80000u;
        else return 0xFFFFFFFFu;
    }
    return m;
}

static uint64_t rt_win_sddl_to_sd(const char *sddl, uint32_t rev, uint8_t **out, uint32_t *len_out) {
    if (!sddl || !out || rev != 1) { g_last_error = 87; return 0; }
    uint8_t owner[68], group[68]; bool have_o = false, have_g = false, have_d = false, protect = false;
    RtAce aces[32]; int na = 0;
    const char *p = sddl;
    while (*p) {
        while (*p == ' ') p++;
        if (!*p) break;
        char tag = *p;
        if (p[1] != ':') { g_last_error = 87; return 0; }
        p += 2;
        if (tag == 'O' || tag == 'G') {
            /* An owner or group SID runs until the next "X:" tag. */
            const char *e = p; while (*e && !((*e == 'O' || *e == 'G' || *e == 'D' || *e == 'S') && e[1] == ':' && e > p)) e++;
            uint8_t *dst = tag == 'O' ? owner : group;
            if (!rt_sid_from_string(p, (size_t)(e - p), dst)) { g_last_error = 1337; return 0; } /* ERROR_INVALID_SID */
            if (tag == 'O') have_o = true; else have_g = true;
            p = e;
        } else if (tag == 'D') {
            have_d = true;
            while (*p && *p != '(') { if (*p == 'P') protect = true; else if (*p != 'A' && *p != 'I' && *p != 'R') { g_last_error = 87; return 0; } p++; }
            while (*p == '(') {
                const char *e = strchr(p, ')');
                if (!e || na >= 32) { g_last_error = 87; return 0; }
                const char *f[6]; size_t fl[6]; int nf = 0; const char *s = p + 1;
                while (nf < 6) { const char *semi = memchr(s, ';', (size_t)(e - s)); f[nf] = s; fl[nf] = semi ? (size_t)(semi - s) : (size_t)(e - s); nf++; if (!semi) break; s = semi + 1; }
                if (nf != 6) { g_last_error = 87; return 0; }
                RtAce *a = &aces[na];
                if (fl[0] == 1 && f[0][0] == 'A') a->type = 0; else if (fl[0] == 1 && f[0][0] == 'D') a->type = 1; else { g_last_error = 87; return 0; }
                a->flags = 0;
                for (size_t i = 0; i + 1 < fl[1] + 1 && i < fl[1]; i += 2) {
                    char x = f[1][i], y = i + 1 < fl[1] ? f[1][i + 1] : 0;
                    if (x == 'O' && y == 'I') a->flags |= 1; else if (x == 'C' && y == 'I') a->flags |= 2;
                    else if (x == 'N' && y == 'P') a->flags |= 4; else if (x == 'I' && y == 'O') a->flags |= 8;
                    else if (x == 'I' && y == 'D') a->flags |= 0x10; else { g_last_error = 87; return 0; }
                }
                a->mask = rt_sddl_rights(f[2], fl[2]);
                if (a->mask == 0xFFFFFFFFu || fl[3] || fl[4]) { g_last_error = 87; return 0; }
                if (!rt_sid_from_string(f[5], fl[5], a->sid)) { g_last_error = 1337; return 0; }
                na++;
                p = e + 1;
            }
        } else { g_last_error = 87; return 0; }
    }
    size_t len = 0;
    uint8_t *sd = rt_build_sd(have_o ? owner : NULL, have_g ? group : NULL, aces, na, have_d, protect, &len);
    if (!sd) return 0;
    *out = sd;
    if (len_out) *len_out = (uint32_t)len;
    return 1;
}

/* The owner, group and a DACL derived from the mode bits of a file (or this user's for kernel
   objects), as a self-relative SD; info selects OWNER (1), GROUP (2) and DACL (4). */
static uint32_t rt_mode_mask(mode_t m) {
    uint32_t r = 0x120000u | 0x80u; /* READ_CONTROL | SYNCHRONIZE, FILE_READ_ATTRIBUTES */
    if (m & 4) r |= 0x120089u; if (m & 2) r |= 0x120116u | 0x10000u; if (m & 1) r |= 0x1200A0u;
    return r;
}
static uint64_t rt_win_object_security(const struct stat *st, uint32_t info, uint8_t **owner, uint8_t **group, uint8_t **dacl, uint8_t **sd_out) {
    uint8_t o[68], g[68];
    if (st) rt_uid_sid(o, st->st_uid); else rt_user_sid(o);
    static const uint32_t users[2] = { 32, 545 }, zero = 0;
    rt_sid_make(g, 5, 2, users);
    RtAce aces[3]; int na = 0;
    if (info & 4u) {
        if (st) {
            aces[na].type = 0; aces[na].flags = 0; aces[na].mask = rt_mode_mask((st->st_mode >> 6) & 7) | 0xF0000u; memcpy(aces[na].sid, o, 68); na++;
            aces[na].type = 0; aces[na].flags = 0; aces[na].mask = rt_mode_mask((st->st_mode >> 3) & 7); memcpy(aces[na].sid, g, 68); na++;
            aces[na].type = 0; aces[na].flags = 0; aces[na].mask = rt_mode_mask(st->st_mode & 7); rt_sid_make(aces[na].sid, 1, 1, &zero); na++;
        } else {
            aces[na].type = 0; aces[na].flags = 0; aces[na].mask = 0x1FFFFFu; memcpy(aces[na].sid, o, 68); na++;
        }
    }
    size_t len = 0;
    uint8_t *sd = rt_build_sd((info & 1u) ? o : NULL, (info & 2u) ? g : NULL, aces, na, (info & 4u) != 0, false, &len);
    if (!sd) return 8;
    if (owner) *owner = (info & 1u) ? (uint8_t*)(uintptr_t)rt_sd_field(sd, 0) : NULL;
    if (group) *group = (info & 2u) ? (uint8_t*)(uintptr_t)rt_sd_field(sd, 1) : NULL;
    if (dacl) *dacl = (info & 4u) ? (uint8_t*)(uintptr_t)rt_sd_field(sd, 3) : NULL;
    if (sd_out) *sd_out = sd; else rt_win_heap_free(sd);
    return 0;
}

/* GetSecurityInfo: SE_FILE_OBJECT (1) reads the file's owner and mode; kernel objects (6) and
   others belong to the current user. Returns a Win32 error code. */
static uint64_t rt_win_get_security_info(uint64_t h, uint32_t type, uint32_t info, uint8_t **owner, uint8_t **group, uint8_t **dacl, uint8_t **sacl, uint8_t **sd) {
    if (info & 8u) return 1314; /* SACL needs SeSecurityPrivilege */
    if (sacl) *sacl = NULL;
    struct stat st;
    int fd = rt_handle_to_fd(h);
    if (type == 1) {
        if (fd < 0 || fstat(fd, &st) != 0) return 6;
        return rt_win_object_security(&st, info, owner, group, dacl, sd);
    }
    if (h == 0) return 6;
    return rt_win_object_security(NULL, info, owner, group, dacl, sd);
}

static uint64_t rt_win_get_named_security_info(const char *path, uint32_t type, uint32_t info, uint8_t **owner, uint8_t **group, uint8_t **dacl, uint8_t **sacl, uint8_t **sd) {
    if (info & 8u) return 1314;
    if (sacl) *sacl = NULL;
    if (type != 1) return 50;
    char host[2048]; struct stat st;
    if (!path || !rt_map_win_path(path, host, sizeof(host))) return 3;
    if (stat(host, &st) != 0) return errno == ENOENT ? rt_enoent_error(host) : rt_errno_to_win32(errno);
    return rt_win_object_security(&st, info, owner, group, dacl, sd);
}

/* GetFileSecurity: the self-relative SD copied into the caller's buffer. */
static uint64_t rt_win_get_file_security(const char *path, uint32_t info, uint8_t *buf, uint32_t len, uint32_t *needed) {
    uint8_t *sd = NULL;
    uint64_t err = rt_win_get_named_security_info(path, 1, info, NULL, NULL, NULL, NULL, &sd);
    if (err) { g_last_error = (uint32_t)err; return 0; }
    uint32_t sz = (uint32_t)rt_win_heap_size(sd);
    if (needed) *needed = sz;
    if (!buf || len < sz) { rt_win_heap_free(sd); g_last_error = 122; return 0; }
    memcpy(buf, sd, sz);
    rt_win_heap_free(sd);
    return 1;
}

/* --- IsTextUnicode (the Windows tests for UTF-16 text) --- */
static uint64_t rt_win_is_text_unicode(const uint8_t *buf, int32_t len, int32_t *tests) {
    int32_t want = tests ? *tests : 0xFFFF, out = 0;
    if (!buf || len < 2) { if (tests) *tests = 0; return 0; }
    const uint16_t *w = (const uint16_t*)(const void*)buf;
    int32_t n = len / 2;
    if (w[0] == 0xFEFF) out |= 0x8;         /* IS_TEXT_UNICODE_SIGNATURE */
    if (w[0] == 0xFFFE) out |= 0x80;        /* IS_TEXT_UNICODE_REVERSE_SIGNATURE */
    if (len & 1) out |= 0x200;              /* IS_TEXT_UNICODE_ODD_LENGTH */
    int ascii16 = 1, rev16 = 1, ctrl = 0, nulls = 0;
    for (int32_t i = 0; i < n; i++) {
        uint16_t c = w[i];
        if (c >= 0x100) ascii16 = 0;
        if ((c & 0xFF) != 0) rev16 = 0;
        if (c == 0) nulls++;
        if (c == '\r' || c == '\n' || c == '\t' || c == ' ') ctrl++;
    }
    if (ascii16) out |= 0x1;                /* IS_TEXT_UNICODE_ASCII16 */
    if (rev16) out |= 0x10;                 /* IS_TEXT_UNICODE_REVERSE_ASCII16 */
    if (ctrl > 0 && ascii16) out |= 0x4;    /* IS_TEXT_UNICODE_CONTROLS */
    if (ascii16 || (n > 1 && ctrl * 10 >= n)) out |= 0x2; /* IS_TEXT_UNICODE_STATISTICS */
    if (nulls) out |= 0x1000;               /* IS_TEXT_UNICODE_NULL_BYTES */
    if (tests) *tests = out & want;
    if (out & (0x80 | 0x200 | 0x10)) return (want & out & 0x8) ? 1 : 0;
    return (out & want & 0xF) ? 1 : 0;
}

/* --- Hashes: MD5, SHA-1, SHA-256, SHA-384, SHA-512 and HMAC --- */
typedef struct {
    int alg; /* 1 MD5, 2 SHA1, 3 SHA256, 4 SHA384, 5 SHA512 */
    uint64_t len;
    uint32_t s32[8]; uint64_t s64[8];
    uint8_t buf[128]; size_t fill;
} RtHash;

static uint32_t rt_h_rol(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }
static uint32_t rt_h_ror(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
static uint64_t rt_h_ror64(uint64_t x, int n) { return (x >> n) | (x << (64 - n)); }

static void rt_md5_block(uint32_t *s, const uint8_t *p) {
    static const uint32_t K[64] = {
        0xd76aa478,0xe8c7b756,0x242070db,0xc1bdceee,0xf57c0faf,0x4787c62a,0xa8304613,0xfd469501,0x698098d8,0x8b44f7af,0xffff5bb1,0x895cd7be,0x6b901122,0xfd987193,0xa679438e,0x49b40821,
        0xf61e2562,0xc040b340,0x265e5a51,0xe9b6c7aa,0xd62f105d,0x02441453,0xd8a1e681,0xe7d3fbc8,0x21e1cde6,0xc33707d6,0xf4d50d87,0x455a14ed,0xa9e3e905,0xfcefa3f8,0x676f02d9,0x8d2a4c8a,
        0xfffa3942,0x8771f681,0x6d9d6122,0xfde5380c,0xa4beea44,0x4bdecfa9,0xf6bb4b60,0xbebfbc70,0x289b7ec6,0xeaa127fa,0xd4ef3085,0x04881d05,0xd9d4d039,0xe6db99e5,0x1fa27cf8,0xc4ac5665,
        0xf4292244,0x432aff97,0xab9423a7,0xfc93a039,0x655b59c3,0x8f0ccc92,0xffeff47d,0x85845dd1,0x6fa87e4f,0xfe2ce6e0,0xa3014314,0x4e0811a1,0xf7537e82,0xbd3af235,0x2ad7d2bb,0xeb86d391 };
    static const int R[64] = { 7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22, 5,9,14,20,5,9,14,20,5,9,14,20,5,9,14,20,
                               4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23, 6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21 };
    uint32_t m[16];
    for (int i = 0; i < 16; i++) m[i] = (uint32_t)p[4*i] | ((uint32_t)p[4*i+1] << 8) | ((uint32_t)p[4*i+2] << 16) | ((uint32_t)p[4*i+3] << 24);
    uint32_t a = s[0], b = s[1], c = s[2], d = s[3];
    for (int i = 0; i < 64; i++) {
        uint32_t f; int g;
        if (i < 16) { f = (b & c) | (~b & d); g = i; }
        else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) % 16; }
        else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) % 16; }
        else { f = c ^ (b | ~d); g = (7 * i) % 16; }
        uint32_t t = d; d = c; c = b;
        b = b + rt_h_rol(a + f + K[i] + m[g], R[i]);
        a = t;
    }
    s[0] += a; s[1] += b; s[2] += c; s[3] += d;
}

static void rt_sha1_block(uint32_t *s, const uint8_t *p) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++) w[i] = ((uint32_t)p[4*i] << 24) | ((uint32_t)p[4*i+1] << 16) | ((uint32_t)p[4*i+2] << 8) | p[4*i+3];
    for (int i = 16; i < 80; i++) w[i] = rt_h_rol(w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16], 1);
    uint32_t a = s[0], b = s[1], c = s[2], d = s[3], e = s[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
        else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
        else { f = b ^ c ^ d; k = 0xCA62C1D6; }
        uint32_t t = rt_h_rol(a, 5) + f + e + k + w[i];
        e = d; d = c; c = rt_h_rol(b, 30); b = a; a = t;
    }
    s[0] += a; s[1] += b; s[2] += c; s[3] += d; s[4] += e;
}

static const uint32_t g_sha256_k[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2 };

static void rt_sha256_block(uint32_t *s, const uint8_t *p) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) w[i] = ((uint32_t)p[4*i] << 24) | ((uint32_t)p[4*i+1] << 16) | ((uint32_t)p[4*i+2] << 8) | p[4*i+3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rt_h_ror(w[i-15], 7) ^ rt_h_ror(w[i-15], 18) ^ (w[i-15] >> 3);
        uint32_t s1 = rt_h_ror(w[i-2], 17) ^ rt_h_ror(w[i-2], 19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    uint32_t a = s[0], b = s[1], c = s[2], d = s[3], e = s[4], f = s[5], g = s[6], h = s[7];
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = h + (rt_h_ror(e, 6) ^ rt_h_ror(e, 11) ^ rt_h_ror(e, 25)) + ((e & f) ^ (~e & g)) + g_sha256_k[i] + w[i];
        uint32_t t2 = (rt_h_ror(a, 2) ^ rt_h_ror(a, 13) ^ rt_h_ror(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    s[0] += a; s[1] += b; s[2] += c; s[3] += d; s[4] += e; s[5] += f; s[6] += g; s[7] += h;
}

static const uint64_t g_sha512_k[80] = {
    0x428a2f98d728ae22ULL,0x7137449123ef65cdULL,0xb5c0fbcfec4d3b2fULL,0xe9b5dba58189dbbcULL,0x3956c25bf348b538ULL,0x59f111f1b605d019ULL,0x923f82a4af194f9bULL,0xab1c5ed5da6d8118ULL,
    0xd807aa98a3030242ULL,0x12835b0145706fbeULL,0x243185be4ee4b28cULL,0x550c7dc3d5ffb4e2ULL,0x72be5d74f27b896fULL,0x80deb1fe3b1696b1ULL,0x9bdc06a725c71235ULL,0xc19bf174cf692694ULL,
    0xe49b69c19ef14ad2ULL,0xefbe4786384f25e3ULL,0x0fc19dc68b8cd5b5ULL,0x240ca1cc77ac9c65ULL,0x2de92c6f592b0275ULL,0x4a7484aa6ea6e483ULL,0x5cb0a9dcbd41fbd4ULL,0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL,0xa831c66d2db43210ULL,0xb00327c898fb213fULL,0xbf597fc7beef0ee4ULL,0xc6e00bf33da88fc2ULL,0xd5a79147930aa725ULL,0x06ca6351e003826fULL,0x142929670a0e6e70ULL,
    0x27b70a8546d22ffcULL,0x2e1b21385c26c926ULL,0x4d2c6dfc5ac42aedULL,0x53380d139d95b3dfULL,0x650a73548baf63deULL,0x766a0abb3c77b2a8ULL,0x81c2c92e47edaee6ULL,0x92722c851482353bULL,
    0xa2bfe8a14cf10364ULL,0xa81a664bbc423001ULL,0xc24b8b70d0f89791ULL,0xc76c51a30654be30ULL,0xd192e819d6ef5218ULL,0xd69906245565a910ULL,0xf40e35855771202aULL,0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL,0x1e376c085141ab53ULL,0x2748774cdf8eeb99ULL,0x34b0bcb5e19b48a8ULL,0x391c0cb3c5c95a63ULL,0x4ed8aa4ae3418acbULL,0x5b9cca4f7763e373ULL,0x682e6ff3d6b2b8a3ULL,
    0x748f82ee5defb2fcULL,0x78a5636f43172f60ULL,0x84c87814a1f0ab72ULL,0x8cc702081a6439ecULL,0x90befffa23631e28ULL,0xa4506cebde82bde9ULL,0xbef9a3f7b2c67915ULL,0xc67178f2e372532bULL,
    0xca273eceea26619cULL,0xd186b8c721c0c207ULL,0xeada7dd6cde0eb1eULL,0xf57d4f7fee6ed178ULL,0x06f067aa72176fbaULL,0x0a637dc5a2c898a6ULL,0x113f9804bef90daeULL,0x1b710b35131c471bULL,
    0x28db77f523047d84ULL,0x32caab7b40c72493ULL,0x3c9ebe0a15c9bebcULL,0x431d67c49c100d4cULL,0x4cc5d4becb3e42b6ULL,0x597f299cfc657e2aULL,0x5fcb6fab3ad6faecULL,0x6c44198c4a475817ULL };

static void rt_sha512_block(uint64_t *s, const uint8_t *p) {
    uint64_t w[80];
    for (int i = 0; i < 16; i++) { w[i] = 0; for (int j = 0; j < 8; j++) w[i] = (w[i] << 8) | p[8*i+j]; }
    for (int i = 16; i < 80; i++) {
        uint64_t s0 = rt_h_ror64(w[i-15], 1) ^ rt_h_ror64(w[i-15], 8) ^ (w[i-15] >> 7);
        uint64_t s1 = rt_h_ror64(w[i-2], 19) ^ rt_h_ror64(w[i-2], 61) ^ (w[i-2] >> 6);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    uint64_t a = s[0], b = s[1], c = s[2], d = s[3], e = s[4], f = s[5], g = s[6], h = s[7];
    for (int i = 0; i < 80; i++) {
        uint64_t t1 = h + (rt_h_ror64(e, 14) ^ rt_h_ror64(e, 18) ^ rt_h_ror64(e, 41)) + ((e & f) ^ (~e & g)) + g_sha512_k[i] + w[i];
        uint64_t t2 = (rt_h_ror64(a, 28) ^ rt_h_ror64(a, 34) ^ rt_h_ror64(a, 39)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    s[0] += a; s[1] += b; s[2] += c; s[3] += d; s[4] += e; s[5] += f; s[6] += g; s[7] += h;
}

static size_t rt_hash_block_size(int alg) { return alg >= 4 ? 128 : 64; }
static size_t rt_hash_digest_size(int alg) { return alg == 1 ? 16 : alg == 2 ? 20 : alg == 3 ? 32 : alg == 4 ? 48 : 64; }

static void rt_hash_init(RtHash *h, int alg) {
    memset(h, 0, sizeof(*h));
    h->alg = alg;
    static const uint32_t md5[4] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476 };
    static const uint32_t sha1[5] = { 0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0 };
    static const uint32_t sha256[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    static const uint64_t sha384[8] = { 0xcbbb9d5dc1059ed8ULL, 0x629a292a367cd507ULL, 0x9159015a3070dd17ULL, 0x152fecd8f70e5939ULL, 0x67332667ffc00b31ULL, 0x8eb44a8768581511ULL, 0xdb0c2e0d64f98fa7ULL, 0x47b5481dbefa4fa4ULL };
    static const uint64_t sha512[8] = { 0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL, 0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL, 0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL, 0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL };
    if (alg == 1) memcpy(h->s32, md5, sizeof(md5));
    else if (alg == 2) memcpy(h->s32, sha1, sizeof(sha1));
    else if (alg == 3) memcpy(h->s32, sha256, sizeof(sha256));
    else if (alg == 4) memcpy(h->s64, sha384, sizeof(sha384));
    else memcpy(h->s64, sha512, sizeof(sha512));
}

static void rt_hash_block(RtHash *h, const uint8_t *p) {
    if (h->alg == 1) rt_md5_block(h->s32, p);
    else if (h->alg == 2) rt_sha1_block(h->s32, p);
    else if (h->alg == 3) rt_sha256_block(h->s32, p);
    else rt_sha512_block(h->s64, p);
}

static void rt_hash_update(RtHash *h, const uint8_t *p, size_t n) {
    size_t bs = rt_hash_block_size(h->alg);
    h->len += n;
    while (n > 0) {
        size_t take = bs - h->fill < n ? bs - h->fill : n;
        memcpy(h->buf + h->fill, p, take);
        h->fill += take; p += take; n -= take;
        if (h->fill == bs) { rt_hash_block(h, h->buf); h->fill = 0; }
    }
}

static void rt_hash_final(RtHash *h, uint8_t *out) {
    size_t bs = rt_hash_block_size(h->alg), lenbytes = bs == 128 ? 16 : 8;
    uint64_t bits = h->len * 8;
    uint8_t pad[256]; memset(pad, 0, sizeof(pad));
    pad[0] = 0x80;
    size_t padlen = (h->fill < bs - lenbytes) ? bs - lenbytes - h->fill : 2 * bs - lenbytes - h->fill;
    uint8_t lenb[16]; memset(lenb, 0, sizeof(lenb));
    for (int i = 0; i < 8; i++) {
        if (h->alg == 1) lenb[i] = (uint8_t)(bits >> (8 * i));
        else lenb[lenbytes - 1 - i] = (uint8_t)(bits >> (8 * i));
    }
    rt_hash_update(h, pad, padlen);
    rt_hash_update(h, lenb, lenbytes);
    size_t dl = rt_hash_digest_size(h->alg);
    for (size_t i = 0; i < dl; i++) {
        if (h->alg == 1) out[i] = (uint8_t)(h->s32[i / 4] >> (8 * (i % 4)));
        else if (h->alg <= 3) out[i] = (uint8_t)(h->s32[i / 4] >> (24 - 8 * (i % 4)));
        else out[i] = (uint8_t)(h->s64[i / 8] >> (56 - 8 * (i % 8)));
    }
}

/* A hash object (CryptoAPI or bcrypt), optionally HMAC with the key's padded blocks. */
#define RT_HASH_MAGIC 0x52544853484F424AULL
typedef struct { uint64_t magic; RtHash inner; int alg; bool hmac, done; uint8_t okey[128]; uint8_t digest[64]; } RtHashObj;
static RtHashObj *rt_hash_obj_new(int alg, const uint8_t *key, size_t klen, bool hmac) {
    RtHashObj *o = (RtHashObj*)calloc(1, sizeof(RtHashObj));
    if (!o) return NULL;
    o->magic = RT_HASH_MAGIC; o->alg = alg; o->hmac = hmac;
    rt_hash_init(&o->inner, alg);
    if (hmac) {
        size_t bs = rt_hash_block_size(alg);
        uint8_t k[128]; memset(k, 0, sizeof(k));
        if (klen > bs) { RtHash t; rt_hash_init(&t, alg); rt_hash_update(&t, key, klen); rt_hash_final(&t, k); }
        else if (klen) memcpy(k, key, klen);
        uint8_t ipad[128];
        for (size_t i = 0; i < bs; i++) { ipad[i] = k[i] ^ 0x36; o->okey[i] = k[i] ^ 0x5c; }
        rt_hash_update(&o->inner, ipad, bs);
    }
    return o;
}
static RtHashObj *rt_hash_obj(uint64_t h) {
    RtHashObj *o = (RtHashObj*)(uintptr_t)h;
    return (o && o->magic == RT_HASH_MAGIC) ? o : NULL;
}
static void rt_hash_obj_finish(RtHashObj *o) {
    if (o->done) return;
    rt_hash_final(&o->inner, o->digest);
    if (o->hmac) {
        RtHash outer; rt_hash_init(&outer, o->alg);
        rt_hash_update(&outer, o->okey, rt_hash_block_size(o->alg));
        rt_hash_update(&outer, o->digest, rt_hash_digest_size(o->alg));
        rt_hash_final(&outer, o->digest);
    }
    o->done = true;
}

/* CryptoAPI ALG_ID to our algorithm. */
static int rt_calg(uint32_t id) {
    switch (id) { case 0x8003: return 1; case 0x8004: return 2; case 0x800C: return 3; case 0x800D: return 4; case 0x800E: return 5; default: return 0; }
}
static const uint32_t g_calg_of[6] = { 0, 0x8003, 0x8004, 0x800C, 0x800D, 0x800E };

/* bcrypt algorithm providers: a tag word and the algorithm (6 is the RNG). */
#define RT_BALG_MAGIC 0x5254424341554CULL
typedef struct { uint64_t magic; int alg; bool hmac; int chain; /* block ciphers: 0 ECB, 1 CBC */ } RtBAlg;
static RtBAlg *rt_balg(uint64_t h) { RtBAlg *a = (RtBAlg*)(uintptr_t)h; return (a && a->magic == RT_BALG_MAGIC) ? a : NULL; }

static uint32_t rt_bcrypt_open(uint64_t *out, const uint16_t *walg, uint32_t flags) {
    char alg[64];
    if (!out || !walg || !rt_utf16_to_utf8(walg, alg, sizeof(alg))) return 0xC000000Du; /* STATUS_INVALID_PARAMETER */
    int a = 0;
    if (!strcmp(alg, "MD5")) a = 1; else if (!strcmp(alg, "SHA1")) a = 2; else if (!strcmp(alg, "SHA256")) a = 3;
    else if (!strcmp(alg, "SHA384")) a = 4; else if (!strcmp(alg, "SHA512")) a = 5; else if (!strcmp(alg, "RNG")) a = 6;
    else if (!strcmp(alg, "AES")) a = 7; /* bcrypt_glue.rs */
    if (!a) return 0xC0000225u; /* STATUS_NOT_FOUND */
    if ((flags & 8u) && a >= 6) return 0xC000000Du;
    RtBAlg *p = (RtBAlg*)calloc(1, sizeof(RtBAlg));
    if (!p) return 0xC0000017u;
    p->magic = RT_BALG_MAGIC; p->alg = a; p->hmac = (flags & 8u) != 0; /* BCRYPT_ALG_HANDLE_HMAC_FLAG */
    p->chain = 1; /* CBC, CNG's default for block ciphers */
    *out = (uint64_t)(uintptr_t)p;
    return 0;
}

static uint32_t rt_bcrypt_property(uint64_t h, const uint16_t *wprop, uint8_t *out, uint32_t cb, uint32_t *got) {
    char prop[64];
    RtBAlg *a = rt_balg(h);
    RtHashObj *ho = a ? NULL : rt_hash_obj(h);
    if ((!a && !ho) || !wprop || !rt_utf16_to_utf8(wprop, prop, sizeof(prop))) return 0xC0000008u; /* STATUS_INVALID_HANDLE */
    int alg = a ? a->alg : ho->alg;
    uint32_t v;
    if (!strcmp(prop, "ObjectLength")) v = (uint32_t)sizeof(RtHashObj);
    else if (!strcmp(prop, "HashDigestLength")) v = (uint32_t)rt_hash_digest_size(alg);
    else if (!strcmp(prop, "BlockLength") || !strcmp(prop, "HashBlockLength")) v = (uint32_t)rt_hash_block_size(alg);
    else return 0xC00000BBu; /* STATUS_NOT_SUPPORTED */
    if (alg >= 6) return 0xC00000BBu;
    if (got) *got = 4;
    if (!out) return 0;
    if (cb < 4) return 0xC0000023u; /* STATUS_BUFFER_TOO_SMALL */
    memcpy(out, &v, 4);
    return 0;
}

/* --- secur32: the security function table points at this program's own imported SSPI calls,
   which fail with SEC_E_* codes (no TLS or Kerberos provider exists). --- */
#ifdef RT_HAVE_API_NAMES
static uint64_t rt_api_address(const char *name) {
    for (size_t i = 0; g_api_name_table[i].name != NULL; i++)
        if (strcmp(g_api_name_table[i].name, name) == 0) return (uint64_t)(uintptr_t)&g_api_sentinels[g_api_name_table[i].idx];
    return 0;
}
#endif
static uint64_t rt_win_init_security_interface(bool wide) {
#ifdef RT_HAVE_API_NAMES
    static uint64_t table_a[32], table_w[32];
    uint64_t *t = wide ? table_w : table_a;
    static const char *names_a[28] = { "EnumerateSecurityPackagesA", NULL, "QueryCredentialsAttributesA", "AcquireCredentialsHandleA", "FreeCredentialsHandle", NULL, "InitializeSecurityContextA", "AcceptSecurityContext", "CompleteAuthToken", "DeleteSecurityContext", "ApplyControlToken", "QueryContextAttributesA", "ImpersonateSecurityContext", "RevertSecurityContext", "MakeSignature", "VerifySignature", "FreeContextBuffer", "QuerySecurityPackageInfoA", NULL, NULL, "ExportSecurityContext", "ImportSecurityContextA", "AddCredentialsA", NULL, "QuerySecurityContextToken", "EncryptMessage", "DecryptMessage", "SetContextAttributesA" };
    static const char *names_w[28] = { "EnumerateSecurityPackagesW", NULL, "QueryCredentialsAttributesW", "AcquireCredentialsHandleW", "FreeCredentialsHandle", NULL, "InitializeSecurityContextW", "AcceptSecurityContext", "CompleteAuthToken", "DeleteSecurityContext", "ApplyControlToken", "QueryContextAttributesW", "ImpersonateSecurityContext", "RevertSecurityContext", "MakeSignature", "VerifySignature", "FreeContextBuffer", "QuerySecurityPackageInfoW", NULL, NULL, "ExportSecurityContext", "ImportSecurityContextW", "AddCredentialsW", NULL, "QuerySecurityContextToken", "EncryptMessage", "DecryptMessage", "SetContextAttributesW" };
    t[0] = 1; /* SECURITY_SUPPORT_PROVIDER_INTERFACE_VERSION, in the low DWORD */
    for (int i = 0; i < 28; i++) {
        const char *n = wide ? names_w[i] : names_a[i];
        t[1 + i] = n ? rt_api_address(n) : 0;
    }
    return (uint64_t)(uintptr_t)t;
#else
    (void)wide;
    g_last_error = 50;
    return 0;
#endif
}

/* userenv: the profile folder is $HOME, in Windows form. */
static uint64_t rt_win_profile_dir(void *buf, uint32_t *size, bool parent) {
    if (!size) { g_last_error = 87; return 0; }
    const char *home = getenv("HOME");
    struct passwd *pw = home ? NULL : getpwuid(geteuid());
    if (!home && pw) home = pw->pw_dir;
    char host[2048], win[2048];
    snprintf(host, sizeof(host), "%s", home ? home : "/");
    if (parent) { char *s = strrchr(host, '/'); if (s && s != host) *s = '\0'; else snprintf(host, sizeof(host), "/"); }
    if (!rt_host_to_win_path(host, win, sizeof(win))) { g_last_error = 206; return 0; }
    size_t need = rt_utf8_to_utf16_n(win, -1, NULL, 0);
    if (!buf || *size < need) { *size = (uint32_t)need; g_last_error = 122; return 0; }
    rt_utf8_to_utf16_n(win, -1, (uint16_t*)buf, *size);
    *size = (uint32_t)need;
    return 1;
}

/* GetUserName: the login name, *size in characters with the terminator. */
static uint64_t rt_win_user_name(void *buf, uint32_t *size, bool wide) {
    if (!size) { g_last_error = 87; return 0; }
    struct passwd *pw = getpwuid(geteuid());
    const char *name = pw && pw->pw_name ? pw->pw_name : getenv("USER");
    if (!name) name = "user";
    size_t need = wide ? rt_utf8_to_utf16_n(name, -1, NULL, 0) : strlen(name) + 1;
    if (!buf || *size < need) { *size = (uint32_t)need; g_last_error = 122; return 0; }
    if (wide) rt_utf8_to_utf16_n(name, -1, (uint16_t*)buf, *size); else memcpy(buf, name, need);
    *size = (uint32_t)need;
    return 1;
}

/* GetUserNameEx: NameSamCompatible (2) is COMPUTER\user, the domain LookupAccountSid gives this
   user, and NameDisplay (3) the full name in the user database. The other formats name a domain
   account and fail with ERROR_NONE_MAPPED, as for a local account on Windows. *size counts
   characters: with the terminator when the buffer is too small (ERROR_MORE_DATA), without it on
   success. */
static uint64_t rt_win_user_name_ex(uint32_t fmt, void *buf, uint32_t *size, bool wide) {
    if (!size) { g_last_error = 87; return 0; }
    struct passwd *pw = getpwuid(geteuid());
    char out[512];
    if (fmt == 2) {
        char dm[256];
        rt_host_name(dm, sizeof(dm), 0);
        for (char *p = dm; *p; p++) *p = (char)toupper((unsigned char)*p);
        snprintf(out, sizeof(out), "%s\\%s", dm, pw && pw->pw_name ? pw->pw_name : "user");
    } else if (fmt == 3) {
        const char *g = pw ? pw->pw_gecos : NULL;
        size_t n = 0;
        while (g && g[n] && g[n] != ',' && n + 1 < sizeof(out)) { out[n] = g[n]; n++; }
        out[n] = 0;
        if (n == 0) { g_last_error = 1332; return 0; } /* ERROR_NONE_MAPPED: no full name */
    } else {
        g_last_error = 1332;
        return 0;
    }
    size_t need = wide ? rt_utf8_to_utf16_n(out, -1, NULL, 0) : strlen(out) + 1;
    if (!buf || *size < need) { *size = (uint32_t)need; g_last_error = 234; return 0; }
    if (wide) rt_utf8_to_utf16_n(out, -1, (uint16_t*)buf, *size); else memcpy(buf, out, need);
    *size = (uint32_t)(need - 1);
    return 1;
}

/* LookupAccountSid: this user, the well-known groups and SIDs we can name. */
static uint64_t rt_win_lookup_account_sid(const uint8_t *sid, void *name, uint32_t *name_len, void *dom, uint32_t *dom_len, uint32_t *use, bool wide) {
    if (!rt_sid_valid(sid) || !name_len || !dom_len) { g_last_error = 87; return 0; }
    char nm[256] = "", dm[256] = "";
    uint32_t u = 5; /* SidTypeWellKnownGroup */
    uint8_t me[68]; size_t ml = rt_user_sid(me);
    static const uint32_t zero = 0, eleven = 11, eighteen = 18, four = 4, users[2] = { 32, 545 }, admins[2] = { 32, 544 };
    if (rt_sid_len(sid) == ml && memcmp(sid, me, ml) == 0) {
        struct passwd *pw = getpwuid(geteuid());
        snprintf(nm, sizeof(nm), "%s", pw && pw->pw_name ? pw->pw_name : "user");
        rt_host_name(dm, sizeof(dm), 0);
        for (char *p = dm; *p; p++) *p = (char)toupper((unsigned char)*p);
        u = 1; /* SidTypeUser */
    } else if (rt_sid_is(sid, 1, 1, &zero)) snprintf(nm, sizeof(nm), "Everyone");
    else if (rt_sid_is(sid, 5, 1, &eleven)) { snprintf(nm, sizeof(nm), "Authenticated Users"); snprintf(dm, sizeof(dm), "NT AUTHORITY"); }
    else if (rt_sid_is(sid, 5, 1, &eighteen)) { snprintf(nm, sizeof(nm), "SYSTEM"); snprintf(dm, sizeof(dm), "NT AUTHORITY"); }
    else if (rt_sid_is(sid, 5, 1, &four)) { snprintf(nm, sizeof(nm), "INTERACTIVE"); snprintf(dm, sizeof(dm), "NT AUTHORITY"); }
    else if (rt_sid_is(sid, 5, 2, users)) { snprintf(nm, sizeof(nm), "Users"); snprintf(dm, sizeof(dm), "BUILTIN"); u = 4; }
    else if (rt_sid_is(sid, 5, 2, admins)) { snprintf(nm, sizeof(nm), "Administrators"); snprintf(dm, sizeof(dm), "BUILTIN"); u = 4; }
    else { g_last_error = 1332; return 0; } /* ERROR_NONE_MAPPED */
    size_t nn = wide ? rt_utf8_to_utf16_n(nm, -1, NULL, 0) : strlen(nm) + 1;
    size_t dn = wide ? rt_utf8_to_utf16_n(dm, -1, NULL, 0) : strlen(dm) + 1;
    if (!name || !dom || *name_len < nn || *dom_len < dn) { *name_len = (uint32_t)nn; *dom_len = (uint32_t)dn; g_last_error = 122; return 0; }
    if (wide) { rt_utf8_to_utf16_n(nm, -1, (uint16_t*)name, *name_len); rt_utf8_to_utf16_n(dm, -1, (uint16_t*)dom, *dom_len); }
    else { memcpy(name, nm, nn); memcpy(dom, dm, dn); }
    *name_len = (uint32_t)(nn - 1); *dom_len = (uint32_t)(dn - 1);
    if (use) *use = u;
    return 1;
}

/* Whether a target-system argument names this computer: NULL, empty, or its name (as
   GetComputerName gives it, or the host name, short or fully qualified), with or without the
   leading backslashes, ignoring case. Other computers can't be reached: a converted app has no
   Windows RPC to them. */
static bool rt_is_local_system(const char *sys) {
    if (!sys) return true;
    while (*sys == '\\') sys++;
    if (!*sys) return true;
    char h[256] = "localhost";
    gethostname(h, sizeof(h));
    h[sizeof(h) - 1] = '\0';
    if (strcasecmp(sys, h) == 0) return true;
    char *dot = strchr(h, '.');
    if (dot) *dot = '\0';
    if (strcasecmp(sys, h) == 0) return true;
    h[15] = '\0'; /* the NetBIOS name: at most 15 characters */
    return strcasecmp(sys, h) == 0;
}

/* LookupAccountName(system, name, Sid, cbSid, domain, cchDomain, peUse): the accounts
   LookupAccountSid names, by "name" or "DOMAIN\\name", ignoring case. */
static uint64_t rt_win_lookup_account_name(const char *account, uint8_t *sid_out, uint32_t *sid_len, void *dom, uint32_t *dom_len, uint32_t *use, bool wide) {
    if (!account || !sid_len || !dom_len) { g_last_error = 87; return 0; }
    static const uint32_t zero = 0, eleven = 11, eighteen = 18, four = 4, users[2] = { 32, 545 }, admins[2] = { 32, 544 };
    uint8_t cand[7][68]; size_t clen[7];
    clen[0] = rt_user_sid(cand[0]);
    clen[1] = rt_sid_make(cand[1], 1, 1, &zero);
    clen[2] = rt_sid_make(cand[2], 5, 1, &eleven);
    clen[3] = rt_sid_make(cand[3], 5, 1, &eighteen);
    clen[4] = rt_sid_make(cand[4], 5, 1, &four);
    clen[5] = rt_sid_make(cand[5], 5, 2, users);
    clen[6] = rt_sid_make(cand[6], 5, 2, admins);
    const char *bs = strrchr(account, '\\');
    const char *want = bs ? bs + 1 : account;
    size_t plen = bs ? (size_t)(bs - account) : 0;
    for (int i = 0; i < 7; i++) {
        char nm[256], dm[256];
        uint32_t nl = sizeof(nm), dl = sizeof(dm), u = 0;
        if (!rt_win_lookup_account_sid(cand[i], nm, &nl, dm, &dl, &u, false)) continue;
        if (strcasecmp(nm, want) != 0 || (bs && (strlen(dm) != plen || strncasecmp(dm, account, plen) != 0))) continue;
        size_t dn = wide ? rt_utf8_to_utf16_n(dm, -1, NULL, 0) : strlen(dm) + 1;
        if (!sid_out || !dom || *sid_len < clen[i] || *dom_len < dn) {
            *sid_len = (uint32_t)clen[i]; *dom_len = (uint32_t)dn;
            g_last_error = 122; return 0; /* ERROR_INSUFFICIENT_BUFFER */
        }
        memcpy(sid_out, cand[i], clen[i]);
        *sid_len = (uint32_t)clen[i];
        if (wide) rt_utf8_to_utf16_n(dm, -1, (uint16_t*)dom, *dom_len); else memcpy(dom, dm, dn);
        *dom_len = (uint32_t)(dn - 1);
        if (use) *use = u;
        return 1;
    }
    g_last_error = 1332; /* ERROR_NONE_MAPPED */
    return 0;
}

/* --- LSA policy ---
   A converted app runs without administrator rights, so the policy object opens only for what a
   standard user gets (viewing local information and looking up names), and changing account
   rights is refused, as it is for such a user on Windows. Each open gets its own handle, which
   LsaClose retires.
   shortcut: at most 64 policy handles open at once; grow the table if an app keeps more open. */
#define RT_LSA_HANDLE_BASE 0x4C534100ULL
#define RT_LSA_MAX 64
static bool g_lsa_open[RT_LSA_MAX];
static pthread_mutex_t g_lsa_mu = PTHREAD_MUTEX_INITIALIZER;
/* The table slot of an open policy handle, or -1. */
static int rt_lsa_slot(uint64_t h) {
    if (h < RT_LSA_HANDLE_BASE + 4 || (h - RT_LSA_HANDLE_BASE) % 4 || (h - RT_LSA_HANDLE_BASE) / 4 > RT_LSA_MAX) return -1;
    int i = (int)((h - RT_LSA_HANDLE_BASE) / 4) - 1;
    pthread_mutex_lock(&g_lsa_mu);
    bool open = g_lsa_open[i];
    pthread_mutex_unlock(&g_lsa_mu);
    return open ? i : -1;
}
/* LsaOpenPolicy(SystemName, ObjectAttributes, DesiredAccess, PolicyHandle). SystemName is an
   LSA_UNICODE_STRING (Length in bytes, then the buffer pointer at offset 8). */
static uint32_t rt_lsa_open_policy(uint64_t system, uint32_t access, uint64_t *out) {
    if (!out) return 0xC000000Du; /* STATUS_INVALID_PARAMETER */
    *out = 0;
    if (system && rd16(system)) {
        uint16_t w[256];
        uint32_t n = rd16(system) / 2u;
        uint64_t buf = rd64(system + 8);
        char name[768];
        if (!buf || n >= 256) return 0xC0020017u; /* RPC_NT_SERVER_UNAVAILABLE */
        memcpy(w, (const void*)(uintptr_t)buf, n * 2u);
        w[n] = 0;
        if (!rt_utf16_to_utf8(w, name, sizeof(name)) || !rt_is_local_system(name)) return 0xC0020017u;
    }
    const uint32_t allowed = 0x00000001u | 0x00000800u | 0x00020000u; /* VIEW_LOCAL_INFORMATION, LOOKUP_NAMES, READ_CONTROL */
    if ((access & ~(allowed | 0x02000000u)) != 0) return 0xC0000022u; /* STATUS_ACCESS_DENIED; MAXIMUM_ALLOWED takes what is allowed */
    int slot = -1;
    pthread_mutex_lock(&g_lsa_mu);
    for (int i = 0; i < RT_LSA_MAX && slot < 0; i++) if (!g_lsa_open[i]) { g_lsa_open[i] = true; slot = i; }
    pthread_mutex_unlock(&g_lsa_mu);
    if (slot < 0) return 0xC000009Au; /* STATUS_INSUFFICIENT_RESOURCES */
    *out = RT_LSA_HANDLE_BASE + 4u * (uint64_t)(slot + 1);
    return 0;
}
static uint32_t rt_lsa_close(uint64_t h) {
    int i = rt_lsa_slot(h);
    if (i < 0) return 0xC0000008u; /* STATUS_INVALID_HANDLE */
    pthread_mutex_lock(&g_lsa_mu);
    g_lsa_open[i] = false;
    pthread_mutex_unlock(&g_lsa_mu);
    return 0;
}

/* --- wintrust WinVerifyTrust ---
   Authenticode needs Windows' certificate stores and trust providers, which a Mac does not have.
   WINTRUST_ACTION_GENERIC_VERIFY_V2 on a file still gets a true answer where one is possible: a
   file with no Authenticode signature (no certificate table in its PE header) gets
   TRUST_E_NOSIGNATURE; a signed file gets TRUST_E_SUBJECT_NOT_TRUSTED, because its signature
   cannot be verified here. Other actions are TRUST_E_PROVIDER_UNKNOWN and subjects other than
   files TRUST_E_SUBJECT_FORM_UNKNOWN. Closing a state (WTD_STATEACTION_CLOSE) succeeds.
   WINTRUST_DATA: cbStruct 0, dwUnionChoice 32, pFile 40, dwStateAction 48, hWVTStateData 56.
   WINTRUST_FILE_INFO: cbStruct 0, pcwszFilePath 8, hFile 16. */
#define RT_TRUST_E_PROVIDER_UNKNOWN 0x800B0001u
#define RT_TRUST_E_SUBJECT_FORM_UNKNOWN 0x800B0003u
#define RT_TRUST_E_SUBJECT_NOT_TRUSTED 0x800B0004u
#define RT_TRUST_E_NOSIGNATURE 0x800B0100u
/* Whether the PE file at `host` has a certificate table: 1 yes, 0 no, -1 when it cannot be
   read, -2 when its headers end before the certificate directory entry (not a PE it knows). */
static int rt_pe_has_certificates(const char *host) {
    int fd = open(host, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    uint8_t h[0x400];
    ssize_t n = pread(fd, h, sizeof(h), 0);
    int r = -2;
    if (n >= 0x40 && h[0] == 'M' && h[1] == 'Z') {
        uint32_t pe; memcpy(&pe, h + 0x3C, 4);
        uint8_t nt[0x108];
        ssize_t got = pread(fd, nt, sizeof(nt), pe);
        if (got >= 26 && memcmp(nt, "PE\0\0", 4) == 0) {
            uint16_t magic, opt_size; memcpy(&magic, nt + 24, 2); memcpy(&opt_size, nt + 20, 2);
            /* the data directories start 96 (PE32) or 112 (PE32+) bytes into the optional header;
               the entry must lie inside both the optional header and the bytes read */
            size_t entry = (magic == 0x20B ? 112u : 96u) + 4 * 8; /* IMAGE_DIRECTORY_ENTRY_SECURITY */
            size_t dir = 24 + entry;
            if ((magic == 0x10B || magic == 0x20B) && entry + 8 <= opt_size && dir + 8 <= (size_t)got) {
                uint32_t off, size; memcpy(&off, nt + dir, 4); memcpy(&size, nt + dir + 4, 4);
                r = (off && size) ? 1 : 0;
            }
        }
    }
    close(fd);
    return r;
}
static uint32_t rt_win_verify_trust(const uint8_t *action, uint8_t *wd) {
    static const uint8_t generic_v2[16] = { 0x6B, 0xC5, 0xAA, 0x00, 0x44, 0xCD, 0xD0, 0x11, 0x8C, 0xC2, 0x00, 0xC0, 0x4F, 0xC2, 0x95, 0xEE };
    if (!action || !wd) return 0x80070057u; /* E_INVALIDARG */
    uint32_t cb, choice, state;
    memcpy(&cb, wd, 4);
    if (cb < 56) return 0x80070057u;
    memcpy(&choice, wd + 32, 4); memcpy(&state, wd + 48, 4);
    if (state == 2u) return 0; /* WTD_STATEACTION_CLOSE */
    uint64_t z = 0; memcpy(wd + 56, &z, 8);
    if (memcmp(action, generic_v2, 16) != 0) return RT_TRUST_E_PROVIDER_UNKNOWN;
    if (choice != 1u) return RT_TRUST_E_SUBJECT_FORM_UNKNOWN; /* WTD_CHOICE_FILE */
    uint64_t fi; memcpy(&fi, wd + 40, 8);
    if (!fi) return 0x80070057u;
    uint64_t path; memcpy(&path, (const uint8_t *)(uintptr_t)fi + 8, 8);
    char win[2048], host[2048];
    if (!path || !rt_utf16_to_utf8((const uint16_t *)(uintptr_t)path, win, sizeof(win)) || !rt_map_win_path(win, host, sizeof(host))) return 0x80070002u;
    int certs = rt_pe_has_certificates(host);
    if (certs == -2) return RT_TRUST_E_SUBJECT_FORM_UNKNOWN;
    if (certs < 0) return errno == ENOENT ? 0x80070002u : 0x80070005u;
    return certs ? RT_TRUST_E_SUBJECT_NOT_TRUSTED : RT_TRUST_E_NOSIGNATURE;
}

/* --- crypt32 certificate stores. The ROOT system store serves the host's trust anchors with
   Windows x64 CERT_CONTEXT and CERT_INFO layouts; every other system store opens empty.
   shortcut: x86 guests cannot open stores (the open and enumerate calls have no x86 signature,
   because the x86 CERT_CONTEXT and CERT_INFO hold 4-byte pointers); build x86 layouts when an
   x86 app needs the system roots. --- */
typedef struct { uint32_t cbData, _pad; uint64_t pbData; } RtWinBlob;
typedef struct { uint32_t cbData, _pad; uint64_t pbData; uint32_t cUnusedBits, _pad2; } RtWinBitBlob;
typedef struct { uint64_t pszObjId; RtWinBlob Parameters; } RtWinAlgId;
typedef struct { uint64_t pszObjId; uint32_t fCritical, _pad; RtWinBlob Value; } RtWinCertExt;
typedef struct {
    uint32_t dwVersion, _pad;
    RtWinBlob SerialNumber;
    RtWinAlgId SignatureAlgorithm;
    RtWinBlob Issuer;
    uint64_t NotBefore, NotAfter; /* FILETIME */
    RtWinBlob Subject;
    RtWinAlgId SpkiAlgorithm;
    RtWinBitBlob SpkiPublicKey;
    RtWinBitBlob IssuerUniqueId, SubjectUniqueId;
    uint32_t cExtension, _pad2;
    uint64_t rgExtension;
} RtWinCertInfo;
typedef struct { uint32_t dwCertEncodingType, _pad; uint64_t pbCertEncoded; uint32_t cbCertEncoded, _pad2; uint64_t pCertInfo, hCertStore; } RtWinCertContext;
_Static_assert(sizeof(RtWinCertInfo) == 208 && offsetof(RtWinCertInfo, NotBefore) == 64 && offsetof(RtWinCertInfo, Subject) == 80 && offsetof(RtWinCertInfo, IssuerUniqueId) == 144 && offsetof(RtWinCertInfo, rgExtension) == 200, "CERT_INFO layout");
_Static_assert(sizeof(RtWinCertContext) == 40 && offsetof(RtWinCertContext, pCertInfo) == 24 && offsetof(RtWinCertContext, hCertStore) == 32, "CERT_CONTEXT layout");
#define RT_PTR64(p) ((uint64_t)(uintptr_t)(p))

/* A bounds-checked DER reader over [p, p + n). */
typedef struct { const uint8_t *p; size_t n; } RtDer;

/* Reads one element with tag `want` from the front of *in: its contents into val and its whole
   encoding into whole (either may be NULL). Fails on another tag, a multi-byte tag, an
   indefinite length or a length past the end. */
static bool rt_der_read(RtDer *in, uint8_t want, RtDer *val, RtDer *whole) {
    if (in->n < 2 || in->p[0] != want || (want & 0x1F) == 0x1F) return false;
    size_t hdr = 2, len = in->p[1];
    if (len & 0x80) {
        size_t k = len & 0x7F;
        if (k == 0 || k > 4 || k > in->n - 2) return false;
        len = 0;
        for (size_t i = 0; i < k; i++) len = (len << 8) | in->p[2 + i];
        hdr += k;
    }
    if (len > in->n - hdr) return false;
    if (whole) { whole->p = in->p; whole->n = hdr + len; }
    if (val) { val->p = in->p + hdr; val->n = len; }
    in->p += hdr + len; in->n -= hdr + len;
    return true;
}
static bool rt_der_peek(const RtDer *in, uint8_t tag) { return in->n > 0 && in->p[0] == tag; }

/* An OBJECT IDENTIFIER's contents in dotted form ("2.5.29.15"). */
static bool rt_oid_format(RtDer oid, char *out, size_t cap) {
    if (!oid.n || !cap || (oid.p[oid.n - 1] & 0x80)) return false;
    size_t o = 0; uint64_t v = 0; bool first = true;
    for (size_t i = 0; i < oid.n; i++) {
        if (v > (UINT64_MAX >> 7)) return false;
        v = (v << 7) | (oid.p[i] & 0x7Fu);
        if (oid.p[i] & 0x80) continue;
        int w;
        if (first) { unsigned a = v < 40 ? 0 : v < 80 ? 1 : 2; w = snprintf(out + o, cap - o, "%u.%llu", a, (unsigned long long)(v - 40u * a)); first = false; }
        else w = snprintf(out + o, cap - o, ".%llu", (unsigned long long)v);
        if (w < 0 || (size_t)w >= cap - o) return false;
        o += (size_t)w; v = 0;
    }
    return true;
}
static char *rt_oid_dup(RtDer oid) {
    char b[160];
    if (!rt_oid_format(oid, b, sizeof(b))) return NULL;
    size_t n = strlen(b) + 1;
    char *s = (char*)malloc(n);
    if (s) memcpy(s, b, n);
    return s;
}

static int64_t rt_days_from_civil(int64_t y, unsigned m, unsigned d) {
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153u * (m > 2 ? m - 3 : m + 9) + 2u) / 5u + d - 1u;
    unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return era * 146097 + (int64_t)doe - 719468;
}
static unsigned rt_d2(const uint8_t *p) { return (unsigned)(p[0] - '0') * 10u + (unsigned)(p[1] - '0'); }

/* An X.509 Time (UTCTime YYMMDDHHMMSSZ or GeneralizedTime YYYYMMDDHHMMSSZ) as a FILETIME. */
static bool rt_der_time(RtDer *in, uint64_t *ft) {
    RtDer v; size_t yl;
    if (rt_der_read(in, 0x17, &v, NULL)) yl = 2;
    else if (rt_der_read(in, 0x18, &v, NULL)) yl = 4;
    else return false;
    if (v.n != yl + 11 || v.p[v.n - 1] != 'Z') return false;
    for (size_t i = 0; i + 1 < v.n; i++) if (v.p[i] < '0' || v.p[i] > '9') return false;
    int64_t year = yl == 2 ? rt_d2(v.p) : rt_d2(v.p) * 100 + rt_d2(v.p + 2);
    if (yl == 2) year += year >= 50 ? 1900 : 2000; /* RFC 5280: YY >= 50 is 19YY */
    unsigned mon = rt_d2(v.p + yl), day = rt_d2(v.p + yl + 2), hh = rt_d2(v.p + yl + 4), mi = rt_d2(v.p + yl + 6), ss = rt_d2(v.p + yl + 8);
    if (mon < 1 || mon > 12 || day < 1 || day > 31 || hh > 23 || mi > 59 || ss > 60) return false;
    int64_t t = rt_days_from_civil(year, mon, day) * 86400 + hh * 3600 + mi * 60 + ss + 11644473600LL; /* seconds since 1601 */
    *ft = t < 0 ? 0 : (uint64_t)t * 10000000ULL;
    return true;
}

static bool rt_der_alg_id(RtDer *in, RtWinAlgId *out) {
    RtDer seq, oid;
    if (!rt_der_read(in, 0x30, &seq, NULL) || !rt_der_read(&seq, 0x06, &oid, NULL)) return false;
    char *s = rt_oid_dup(oid);
    if (!s) return false;
    out->pszObjId = RT_PTR64(s);
    out->Parameters.cbData = (uint32_t)seq.n; /* the encoded parameters, NULL included */
    out->Parameters.pbData = seq.n ? RT_PTR64(seq.p) : 0;
    return true;
}
static bool rt_der_bit_blob(RtDer v, RtWinBitBlob *out) {
    if (!v.n || v.p[0] > 7) return false;
    out->cUnusedBits = v.p[0];
    out->cbData = (uint32_t)(v.n - 1);
    out->pbData = v.n > 1 ? RT_PTR64(v.p + 1) : 0;
    return true;
}

static void rt_cert_info_free(RtWinCertInfo *ci) {
    free((void*)(uintptr_t)ci->SerialNumber.pbData);
    free((void*)(uintptr_t)ci->SignatureAlgorithm.pszObjId);
    free((void*)(uintptr_t)ci->SpkiAlgorithm.pszObjId);
    RtWinCertExt *x = (RtWinCertExt*)(uintptr_t)ci->rgExtension;
    for (uint32_t i = 0; x && i < ci->cExtension; i++) free((void*)(uintptr_t)x[i].pszObjId);
    free(x);
    memset(ci, 0, sizeof(*ci));
}

/* Fills a CERT_INFO from a DER certificate; its blobs point into der. The certificate must be
   one SEQUENCE spanning all n bytes. */
static bool rt_cert_parse(const uint8_t *der, size_t n, RtWinCertInfo *ci) {
    RtDer all = { der, n }, cert, tbs, v, w, spki, exts, scan, e, oid, val, b;
    memset(ci, 0, sizeof(*ci));
    if (!rt_der_read(&all, 0x30, &cert, NULL) || all.n || !rt_der_read(&cert, 0x30, &tbs, NULL)) return false;
    if (rt_der_peek(&tbs, 0xA0)) {
        if (!rt_der_read(&tbs, 0xA0, &v, NULL) || !rt_der_read(&v, 0x02, &w, NULL) || w.n != 1 || w.p[0] > 2) return false;
        ci->dwVersion = w.p[0];
    }
    if (!rt_der_read(&tbs, 0x02, &v, NULL) || !v.n) return false;
    uint8_t *serial = (uint8_t*)malloc(v.n);
    if (!serial) return false;
    for (size_t i = 0; i < v.n; i++) serial[i] = v.p[v.n - 1 - i]; /* Windows keeps serial numbers little-endian */
    ci->SerialNumber.cbData = (uint32_t)v.n; ci->SerialNumber.pbData = RT_PTR64(serial);
    if (!rt_der_alg_id(&tbs, &ci->SignatureAlgorithm) || !rt_der_read(&tbs, 0x30, NULL, &w)) goto fail;
    ci->Issuer.cbData = (uint32_t)w.n; ci->Issuer.pbData = RT_PTR64(w.p);
    if (!rt_der_read(&tbs, 0x30, &v, NULL) || !rt_der_time(&v, &ci->NotBefore) || !rt_der_time(&v, &ci->NotAfter) || v.n) goto fail;
    if (!rt_der_read(&tbs, 0x30, NULL, &w)) goto fail;
    ci->Subject.cbData = (uint32_t)w.n; ci->Subject.pbData = RT_PTR64(w.p);
    if (!rt_der_read(&tbs, 0x30, &spki, NULL) || !rt_der_alg_id(&spki, &ci->SpkiAlgorithm) || !rt_der_read(&spki, 0x03, &v, NULL) || !rt_der_bit_blob(v, &ci->SpkiPublicKey)) goto fail;
    if (rt_der_peek(&tbs, 0x81) && (!rt_der_read(&tbs, 0x81, &v, NULL) || !rt_der_bit_blob(v, &ci->IssuerUniqueId))) goto fail;
    if (rt_der_peek(&tbs, 0x82) && (!rt_der_read(&tbs, 0x82, &v, NULL) || !rt_der_bit_blob(v, &ci->SubjectUniqueId))) goto fail;
    if (rt_der_peek(&tbs, 0xA3)) {
        if (!rt_der_read(&tbs, 0xA3, &v, NULL) || !rt_der_read(&v, 0x30, &exts, NULL) || v.n) goto fail;
        size_t count = 0;
        for (scan = exts; scan.n; count++) if (!rt_der_read(&scan, 0x30, NULL, NULL)) goto fail;
        RtWinCertExt *arr = (RtWinCertExt*)calloc(count ? count : 1, sizeof(RtWinCertExt));
        if (!arr) goto fail;
        ci->rgExtension = RT_PTR64(arr);
        while (exts.n) {
            RtWinCertExt *x = &arr[ci->cExtension];
            if (!rt_der_read(&exts, 0x30, &e, NULL) || !rt_der_read(&e, 0x06, &oid, NULL)) goto fail;
            if (rt_der_peek(&e, 0x01)) {
                if (!rt_der_read(&e, 0x01, &b, NULL) || b.n != 1) goto fail;
                x->fCritical = b.p[0] != 0;
            }
            if (!rt_der_read(&e, 0x04, &val, NULL) || e.n) goto fail;
            char *s = rt_oid_dup(oid);
            if (!s) goto fail;
            x->pszObjId = RT_PTR64(s);
            x->Value.cbData = (uint32_t)val.n; x->Value.pbData = val.n ? RT_PTR64(val.p) : 0;
            ci->cExtension++;
        }
    }
    if (tbs.n) goto fail;
    return true;
fail:
    rt_cert_info_free(ci);
    return false;
}

static int rt_b64_value(char ch) {
    if (ch >= 'A' && ch <= 'Z') return ch - 'A';
    if (ch >= 'a' && ch <= 'z') return ch - 'a' + 26;
    if (ch >= '0' && ch <= '9') return ch - '0' + 52;
    if (ch == '+') return 62;
    if (ch == '/') return 63;
    return -1;
}
/* Decodes the base64 body of one PEM block into out (at least n bytes). White space is
   skipped; any other character, or data after the padding, fails with 0. */
static size_t rt_b64_decode(const char *s, size_t n, uint8_t *out) {
    uint32_t acc = 0; int bits = 0; size_t o = 0; bool pad = false;
    for (size_t i = 0; i < n; i++) {
        char ch = s[i];
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') continue;
        if (ch == '=') { pad = true; continue; }
        int v = rt_b64_value(ch);
        if (v < 0 || pad) return 0;
        acc = ((acc << 6) | (uint32_t)v) & 0xFFFFu; bits += 6;
        if (bits >= 8) { bits -= 8; out[o++] = (uint8_t)(acc >> bits); }
    }
    return o;
}

/* The host's PEM bundle of trust anchors: SSL_CERT_FILE when set, else the system bundle.
   On macOS this is /etc/ssl/cert.pem, the bundle macOS ships for its LibreSSL and updates with
   the system, rather than the Security framework's anchors: it needs no framework link and
   shares the Linux code path.
   shortcut: anchors added only to the macOS keychain (enterprise roots) are missing; read
   SecTrustCopyAnchorCertificates and the admin trust settings when an app needs them. */
static const char *rt_cert_bundle_path(void) {
    const char *env = getenv("SSL_CERT_FILE");
    if (env && *env && access(env, R_OK) == 0) return env;
    static const char *const paths[] = {
#ifdef __APPLE__
        "/etc/ssl/cert.pem",
#else
        "/etc/ssl/certs/ca-certificates.crt",               /* Debian, Ubuntu, Arch */
        "/etc/pki/tls/certs/ca-bundle.crt",                 /* Fedora, RHEL */
        "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem", /* newer RHEL */
        "/etc/ssl/ca-bundle.pem",                           /* openSUSE */
        "/etc/ssl/cert.pem",                                /* Alpine */
#endif
        NULL };
    for (size_t i = 0; paths[i]; i++) if (access(paths[i], R_OK) == 0) return paths[i];
    return NULL;
}

/* The anchors, parsed once on the first ROOT open and kept for the life of the process, so
   the CERT_INFO and encoded bytes every context points at never move. */
typedef struct { uint8_t *der; uint32_t cb; RtWinCertInfo info; } RtCertAnchor;
static pthread_mutex_t g_cert_mu = PTHREAD_MUTEX_INITIALIZER;
static RtCertAnchor *g_cert_anchors;
static size_t g_cert_anchor_count;
static bool g_cert_anchors_loaded;

static void rt_cert_load_anchors_locked(void) {
    if (g_cert_anchors_loaded) return;
    g_cert_anchors_loaded = true;
    const char *path = rt_cert_bundle_path();
    FILE *f = path ? fopen(path, "rb") : NULL;
    if (!f) return;
    size_t cap = 1u << 20, len = 0;
    char *text = (char*)malloc(cap + 1);
    while (text) {
        len += fread(text + len, 1, cap - len, f);
        if (len < cap || cap >= (64u << 20)) break; /* end of file, or larger than any real bundle */
        char *bigger = (char*)realloc(text, cap * 2 + 1);
        if (!bigger) { free(text); text = NULL; break; }
        text = bigger; cap *= 2;
    }
    fclose(f);
    if (!text) return;
    text[len] = '\0';
    static const char begin[] = "-----BEGIN CERTIFICATE-----", end[] = "-----END CERTIFICATE-----";
    size_t have = 0;
    for (char *p = text; (p = strstr(p, begin)) != NULL; ) {
        char *body = p + sizeof(begin) - 1, *stop = strstr(body, end);
        if (!stop) break;
        size_t n = (size_t)(stop - body);
        p = stop + sizeof(end) - 1;
        uint8_t *der = (uint8_t*)malloc(n ? n : 1);
        size_t dl = der ? rt_b64_decode(body, n, der) : 0;
        RtWinCertInfo ci;
        if (!dl || dl > UINT32_MAX || !rt_cert_parse(der, dl, &ci)) { free(der); continue; }
        if (g_cert_anchor_count == have) {
            size_t nh = have ? have * 2 : 256;
            RtCertAnchor *na = (RtCertAnchor*)realloc(g_cert_anchors, nh * sizeof(RtCertAnchor));
            if (!na) { rt_cert_info_free(&ci); free(der); break; }
            g_cert_anchors = na; have = nh;
        }
        g_cert_anchors[g_cert_anchor_count].der = der;
        g_cert_anchors[g_cert_anchor_count].cb = (uint32_t)dl;
        g_cert_anchors[g_cert_anchor_count].info = ci;
        g_cert_anchor_count++;
    }
    free(text);
}

/* A store and its contexts. A context's CERT_CONTEXT comes first, so the pointer the guest
   holds is the context itself. Every outstanding context reference also holds its store, as
   on Windows: CertCloseStore drops the open reference and the store goes away with the last
   context. */
typedef struct RtCertStore RtCertStore;
typedef struct { RtWinCertContext ctx; RtCertStore *store; uint32_t refs; } RtCertCtx;
struct RtCertStore { RtCertStore *next; uint32_t refs; bool closed; size_t n; RtCertCtx *certs; };
static RtCertStore *g_cert_stores;

/* Handles are matched against the live stores without reading what the guest passed. */
static RtCertStore *rt_cert_store_locked(uint64_t h) {
    for (RtCertStore *s = g_cert_stores; s; s = s->next) if (RT_PTR64(s) == h && !s->closed) return s;
    return NULL;
}
static RtCertCtx *rt_cert_ctx_locked(uint64_t p) {
    for (RtCertStore *s = g_cert_stores; s; s = s->next) {
        uint64_t lo = RT_PTR64(s->certs), hi = RT_PTR64(s->certs + s->n);
        if (s->n && p >= lo && p < hi && (p - lo) % sizeof(RtCertCtx) == 0) return (RtCertCtx*)(uintptr_t)p;
    }
    return NULL;
}
static void rt_cert_store_release_locked(RtCertStore *s) {
    if (--s->refs) return;
    for (RtCertStore **pp = &g_cert_stores; *pp; pp = &(*pp)->next) if (*pp == s) { *pp = s->next; break; }
    free(s->certs);
    free(s);
}

/* CertOpenSystemStore: ROOT lists the host's anchors. The host bundle holds trust anchors
   only, so CA (the intermediates Windows caches), MY and every other name open empty, as a
   fresh Windows store would. Names are case-insensitive. */
static uint64_t rt_cert_store_open(const char *name) {
    if (!name) { g_last_error = 0x80070057u; return 0; } /* E_INVALIDARG */
    pthread_mutex_lock(&g_cert_mu);
    bool root = strcasecmp(name, "ROOT") == 0;
    if (root) rt_cert_load_anchors_locked();
    size_t n = root ? g_cert_anchor_count : 0;
    RtCertStore *s = (RtCertStore*)calloc(1, sizeof(RtCertStore));
    if (s && n && !(s->certs = (RtCertCtx*)calloc(n, sizeof(RtCertCtx)))) { free(s); s = NULL; }
    if (!s) { pthread_mutex_unlock(&g_cert_mu); g_last_error = 14; return 0; } /* ERROR_OUTOFMEMORY */
    s->n = n; s->refs = 1;
    for (size_t i = 0; i < n; i++) {
        RtCertCtx *c = &s->certs[i];
        c->store = s;
        c->ctx.dwCertEncodingType = 0x10001u; /* X509_ASN_ENCODING | PKCS_7_ASN_ENCODING */
        c->ctx.pbCertEncoded = RT_PTR64(g_cert_anchors[i].der);
        c->ctx.cbCertEncoded = g_cert_anchors[i].cb;
        c->ctx.pCertInfo = RT_PTR64(&g_cert_anchors[i].info);
        c->ctx.hCertStore = RT_PTR64(s);
    }
    s->next = g_cert_stores; g_cert_stores = s;
    pthread_mutex_unlock(&g_cert_mu);
    return RT_PTR64(s);
}
static uint64_t rt_cert_store_open_w(const uint16_t *wname) {
    char name[256];
    if (!wname) return rt_cert_store_open(NULL);
    if (!rt_utf16_to_utf8(wname, name, sizeof(name))) return rt_cert_store_open("");
    return rt_cert_store_open(name);
}
/* CertOpenStore: only the system store providers. */
static uint64_t rt_cert_open_store(uint64_t provider, uint32_t flags, uint64_t para) {
    if (!(flags & 0x80000000u)) { /* not CERT_SYSTEM_STORE_RELOCATE_FLAG */
        if (provider == 9) return rt_cert_store_open((const char*)(uintptr_t)para);       /* CERT_STORE_PROV_SYSTEM_A */
        if (provider == 10) return rt_cert_store_open_w((const uint16_t*)(uintptr_t)para); /* CERT_STORE_PROV_SYSTEM_W */
    }
    g_last_error = 2; /* memory, file, PKCS #7 and registry providers are not provided */
    return 0;
}

static uint64_t rt_cert_store_close(uint64_t h, uint32_t flags) {
    if (!h) return 1;
    pthread_mutex_lock(&g_cert_mu);
    RtCertStore *s = rt_cert_store_locked(h);
    if (!s) { pthread_mutex_unlock(&g_cert_mu); g_last_error = 6; return 0; }
    bool pending = s->refs > 1;
    s->closed = true;
    rt_cert_store_release_locked(s);
    pthread_mutex_unlock(&g_cert_mu);
    /* CERT_CLOSE_STORE_FORCE_FLAG closes like a plain close: outstanding contexts stay valid. */
    if (pending && (flags & 2u)) { g_last_error = 0x8009200Fu; return 0; } /* CHECK_FLAG: CRYPT_E_PENDING_CLOSE */
    return 1;
}

/* CertEnumCertificatesInStore: frees prev and returns the next context, or NULL with
   CRYPT_E_NOT_FOUND after the last. */
static uint64_t rt_cert_enum(uint64_t h, uint64_t prev) {
    pthread_mutex_lock(&g_cert_mu);
    RtCertStore *s = rt_cert_store_locked(h);
    RtCertCtx *p = prev ? rt_cert_ctx_locked(prev) : NULL;
    if (!s || (prev && (!p || p->store != s))) { pthread_mutex_unlock(&g_cert_mu); g_last_error = 0x80070057u; return 0; }
    size_t next = p ? (size_t)(p - s->certs) + 1 : 0;
    if (p && p->refs) { p->refs--; s->refs--; } /* the open reference keeps s alive */
    uint64_t r = 0;
    if (next < s->n) { s->certs[next].refs++; s->refs++; r = RT_PTR64(&s->certs[next]); }
    pthread_mutex_unlock(&g_cert_mu);
    if (!r) g_last_error = 0x80092004u; /* CRYPT_E_NOT_FOUND */
    return r;
}

static uint64_t rt_cert_free_ctx(uint64_t p) {
    if (!p) return 1;
    pthread_mutex_lock(&g_cert_mu);
    RtCertCtx *c = rt_cert_ctx_locked(p);
    if (c && c->refs) { c->refs--; rt_cert_store_release_locked(c->store); }
    pthread_mutex_unlock(&g_cert_mu);
    return 1;
}
static uint64_t rt_cert_dup_ctx(uint64_t p) {
    if (!p) return 0;
    pthread_mutex_lock(&g_cert_mu);
    RtCertCtx *c = rt_cert_ctx_locked(p);
    if (c) { c->refs++; c->store->refs++; }
    pthread_mutex_unlock(&g_cert_mu);
    return p;
}

/* CertFindCertificateInStore. shortcut: only CERT_FIND_ANY matches; subject, issuer and hash
   searches find nothing. Add them when an app looks certificates up. */
static uint64_t rt_cert_find(uint64_t h, uint32_t type, uint64_t prev) {
    if (type == 0) return rt_cert_enum(h, prev);
    rt_cert_free_ctx(prev);
    g_last_error = 0x80092004u;
    return 0;
}

/* The CERT_INFO of a context from one of our stores, or NULL. */
static const RtWinCertInfo *rt_cert_ctx_info(uint64_t p) {
    pthread_mutex_lock(&g_cert_mu);
    RtCertCtx *c = rt_cert_ctx_locked(p);
    const RtWinCertInfo *ci = c ? (const RtWinCertInfo*)(uintptr_t)c->ctx.pCertInfo : NULL;
    pthread_mutex_unlock(&g_cert_mu);
    return ci;
}
static const RtWinCertExt *rt_cert_ext(const RtWinCertInfo *ci, const char *oid) {
    const RtWinCertExt *x = ci ? (const RtWinCertExt*)(uintptr_t)ci->rgExtension : NULL;
    for (uint32_t i = 0; x && i < ci->cExtension; i++)
        if (x[i].pszObjId && strcmp((const char*)(uintptr_t)x[i].pszObjId, oid) == 0) return &x[i];
    return NULL;
}
static RtDer rt_blob_der(RtWinBlob b) {
    RtDer d = { (const uint8_t*)(uintptr_t)b.pbData, b.pbData ? b.cbData : 0 };
    return d;
}

/* CertGetIntendedKeyUsage: the keyUsage extension's bit bytes, or FALSE with last error 0
   when the certificate has none. */
static uint64_t rt_cert_intended_usage(uint64_t info, uint8_t *out, uint32_t cb) {
    if (out && cb) memset(out, 0, cb);
    const RtWinCertExt *x = rt_cert_ext((const RtWinCertInfo*)(uintptr_t)info, "2.5.29.15");
    if (!x) { g_last_error = 0; return 0; }
    RtDer in = rt_blob_der(x->Value), bits;
    if (!rt_der_read(&in, 0x03, &bits, NULL) || in.n || !bits.n || bits.p[0] > 7) { g_last_error = 0x8009310Bu; return 0; } /* CRYPT_E_ASN1_BADTAG */
    for (size_t i = 1; out && i < bits.n && i - 1 < cb; i++) out[i - 1] = bits.p[i];
    return 1;
}

/* CertGetEnhancedKeyUsage: a CERT_ENHKEY_USAGE (count, pointer array, strings) in the caller's
   buffer. Without the extension it holds no identifiers and the last error is
   CRYPT_E_NOT_FOUND, which means good for every use; an extension that lists nothing leaves
   last error 0, which means no use. No context has usage properties, so
   CERT_FIND_PROP_ONLY_ENHKEY_USAGE_FLAG finds nothing. */
static uint64_t rt_cert_enhanced_usage(uint64_t ctx, uint32_t flags, uint8_t *out, uint32_t *cb) {
    const RtWinCertInfo *ci = rt_cert_ctx_info(ctx);
    if (!ci || !cb) { g_last_error = 0x80070057u; return 0; }
    const RtWinCertExt *x = (flags & 4u) ? NULL : rt_cert_ext(ci, "2.5.29.37");
    RtDer seq = { NULL, 0 }, scan, oid;
    size_t n = 0, strbytes = 0;
    char b[160];
    if (x) {
        RtDer in = rt_blob_der(x->Value);
        if (!rt_der_read(&in, 0x30, &seq, NULL) || in.n) { g_last_error = 0x8009310Bu; return 0; }
        for (scan = seq; scan.n; n++) {
            if (!rt_der_read(&scan, 0x06, &oid, NULL) || !rt_oid_format(oid, b, sizeof(b))) { g_last_error = 0x8009310Bu; return 0; }
            strbytes += strlen(b) + 1;
        }
    }
    size_t need = 16 + 8 * n + strbytes;
    uint32_t have = *cb;
    *cb = (uint32_t)need;
    if (out) {
        if (have < need) { g_last_error = 234; return 0; } /* ERROR_MORE_DATA */
        uint32_t count = (uint32_t)n;
        uint64_t arr = n ? RT_PTR64(out + 16) : 0;
        memset(out, 0, 16);
        memcpy(out, &count, 4);
        memcpy(out + 8, &arr, 8);
        char *s = (char*)out + 16 + 8 * n;
        scan = seq;
        for (size_t i = 0; i < n; i++) {
            rt_der_read(&scan, 0x06, &oid, NULL);
            rt_oid_format(oid, s, (size_t)((char*)out + need - s));
            uint64_t sp = RT_PTR64(s);
            memcpy(out + 16 + 8 * i, &sp, 8);
            s += strlen(s) + 1;
        }
    }
    g_last_error = x ? 0 : 0x80092004u;
    return 1;
}

/* A directory string value as UTF-8 (BMPString is UTF-16BE; the others are copied). */
static bool rt_der_string(uint8_t tag, RtDer v, char *out, size_t cap) {
    if (tag == 0x1E) {
        uint16_t w[256];
        size_t n = v.n / 2 < 255 ? v.n / 2 : 255;
        for (size_t i = 0; i < n; i++) w[i] = (uint16_t)((v.p[2 * i] << 8) | v.p[2 * i + 1]);
        w[n] = 0;
        return rt_utf16_to_utf8(w, out, cap);
    }
    if (tag != 0x0C && tag != 0x13 && tag != 0x14 && tag != 0x16 && tag != 0x1A) return false;
    size_t n = v.n < cap - 1 ? v.n : cap - 1;
    memcpy(out, v.p, n);
    out[n] = '\0';
    return true;
}
/* The first value of attribute `oid` (dotted) in an encoded Name. */
static bool rt_cert_name_attr(RtDer name, const char *oid, char *out, size_t cap) {
    RtDer rdns, rdn, atv, type, val;
    char b[160];
    if (!rt_der_read(&name, 0x30, &rdns, NULL)) return false;
    while (rdns.n) {
        if (!rt_der_read(&rdns, 0x31, &rdn, NULL)) return false;
        while (rdn.n) {
            if (!rt_der_read(&rdn, 0x30, &atv, NULL) || !rt_der_read(&atv, 0x06, &type, NULL) || atv.n < 2) return false;
            uint8_t tag = atv.p[0];
            if (!rt_der_read(&atv, tag, &val, NULL)) return false;
            if (rt_oid_format(type, b, sizeof(b)) && strcmp(b, oid) == 0) return rt_der_string(tag, val, out, cap);
        }
    }
    return false;
}

/* CertGetNameString for the subject (or the issuer with CERT_NAME_ISSUER_FLAG): the simple and
   friendly display names (CN, else OU, else O, else e-mail; no friendly-name properties exist),
   one attribute by OID, or the e-mail attribute. Returns the characters written with the NUL,
   or the size needed when there is no buffer.
   shortcut: RDN, DNS, URL and UPN names and subjectAltName e-mail come back empty; add them
   when an app shows them. */
static uint64_t rt_cert_name_string(uint64_t ctx, uint32_t type, uint32_t flags, uint64_t para, void *buf, uint32_t cch, bool wide) {
    char name[512] = "";
    const RtWinCertInfo *ci = rt_cert_ctx_info(ctx);
    if (ci) {
        RtDer nm = rt_blob_der((flags & 1u) ? ci->Issuer : ci->Subject);
        static const char *const display[] = { "2.5.4.3", "2.5.4.11", "2.5.4.10", "1.2.840.113549.1.9.1" };
        if (type == 4 || type == 5) {
            for (size_t i = 0; i < 4; i++) {
                if (rt_cert_name_attr(nm, display[i], name, sizeof(name)) && name[0]) break;
                name[0] = '\0';
            }
        } else if ((type == 3 && para && !rt_cert_name_attr(nm, (const char*)(uintptr_t)para, name, sizeof(name))) || (type == 1 && !rt_cert_name_attr(nm, display[3], name, sizeof(name)))) {
            name[0] = '\0';
        }
    }
    size_t need = wide ? rt_utf8_to_utf16_n(name, -1, NULL, 0) : strlen(name) + 1;
    if (!buf || !cch) return need;
    if (wide) {
        size_t n = rt_utf8_to_utf16_n(name, -1, (uint16_t*)buf, cch);
        if (n > cch) { ((uint16_t*)buf)[cch - 1] = 0; n = cch; }
        return n;
    }
    size_t n = need <= cch ? need : cch;
    memcpy(buf, name, n);
    ((char*)buf)[n - 1] = '\0';
    return n;
}
"##;

/// Lowering bodies for the security family.
pub fn api_body(sym: &str) -> Option<&'static str> {
    Some(match sym {
        // WinVerifyTrust(hwnd, pgActionID, pWVTData).
        "rt_api_win_verify_trust" => {
            "c->rax = (uint64_t)(int64_t)(int32_t)rt_win_verify_trust((const uint8_t*)(uintptr_t)c->rdx, (uint8_t*)(uintptr_t)c->r8);"
        }
        // --- Tokens ---
        "rt_api_open_process_token" => {
            "if (!c->r8) { g_last_error = 998; c->rax = 0; } else if (!rt_is_self_process(c->rcx)) { g_last_error = 5; c->rax = 0; } else { uint64_t _t = rt_new_token(false); if (_t) wr64(c->r8, _t); c->rax = _t ? 1 : 0; }"
        }
        "rt_api_open_thread_token" => {
            "if (!g_thread_impersonating) { g_last_error = 1008; c->rax = 0; } else { uint64_t _t = rt_new_token(true); if (_t && c->r9) wr64(c->r9, _t); c->rax = _t ? 1 : 0; } /* ERROR_NO_TOKEN */"
        }
        "rt_api_impersonate_self" => "g_thread_impersonating = true; c->rax = 1;",
        "rt_api_revert_to_self" => "g_thread_impersonating = false; c->rax = 1;",
        "rt_api_duplicate_token" => {
            "if (!rt_token_type(c->rcx) || !c->r8) { g_last_error = 6; c->rax = 0; } else { uint64_t _t = rt_new_token(true); if (_t) wr64(c->r8, _t); c->rax = _t ? 1 : 0; }"
        }
        "rt_api_duplicate_token_ex" => {
            "uint64_t _out = rd64(c->rsp + 0x28); if (!rt_token_type(c->rcx) || !_out) { g_last_error = 6; c->rax = 0; } else { uint64_t _t = rt_new_token((uint32_t)rd64(c->rsp + 0x20) == 2); if (_t) wr64(_out, _t); c->rax = _t ? 1 : 0; }"
        }
        "rt_api_get_token_information" => {
            "c->rax = rt_win_token_info(c->rcx, (uint32_t)c->rdx, (uint8_t*)(uintptr_t)c->r8, (uint32_t)c->r9, (uint32_t*)(uintptr_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_set_token_information" => {
            "g_last_error = rt_token_type(c->rcx) ? 50u : 6u; c->rax = 0; /* tokens cannot be changed */"
        }
        "rt_api_adjust_token_privileges" => {
            "if (!rt_token_type(c->rcx)) { g_last_error = 6; c->rax = 0; } else { if (rd64(c->rsp + 0x20)) { wr32(rd64(c->rsp + 0x20), 0); if (rd64(c->rsp + 0x28)) wr32(rd64(c->rsp + 0x28), 4); } bool _enable = false; if (!(uint32_t)c->rdx && c->r8) { uint32_t _n = rd32(c->r8); for (uint32_t _i = 0; _i < _n && _i < 64; _i++) if (rd32(c->r8 + 4 + 12ULL * _i + 8) & 2u) _enable = true; } g_last_error = _enable ? 1300u : 0u; c->rax = 1; } /* ERROR_NOT_ALL_ASSIGNED: the token holds no privileges */"
        }
        "rt_api_lookup_privilege_value_a" => {
            "c->rax = rt_win_lookup_privilege((const char*)(uintptr_t)c->rcx, (const char*)(uintptr_t)c->rdx, (uint64_t*)(uintptr_t)c->r8);"
        }
        "rt_api_lookup_privilege_value_w" => {
            "RT_W2U(_s, c->rcx, 0); RT_W2U(_n, c->rdx, 0); c->rax = rt_win_lookup_privilege(_s, _n, (uint64_t*)(uintptr_t)c->r8);"
        }
        "rt_api_check_token_membership" => {
            "if (c->rcx && !rt_token_type(c->rcx)) { g_last_error = 6; c->rax = 0; } else if (!c->r8 || !rt_sid_valid((const uint8_t*)(uintptr_t)c->rdx)) { g_last_error = 87; c->rax = 0; } else { wr32(c->r8, rt_user_in_sid((const uint8_t*)(uintptr_t)c->rdx) ? 1 : 0); c->rax = 1; }"
        }
        "rt_api_access_check" => {
            "g_last_error = 120; c->rax = 0; /* ERROR_CALL_NOT_IMPLEMENTED: ACLs are not evaluated */"
        }
        "rt_api_safer_fail" => "g_last_error = 50; c->rax = 0;",
        "rt_api_safer_close_level" => "g_last_error = 6; c->rax = 0;",
        "rt_api_get_user_name_a" => {
            "c->rax = rt_win_user_name((void*)(uintptr_t)c->rcx, (uint32_t*)(uintptr_t)c->rdx, false);"
        }
        "rt_api_get_user_name_w" => {
            "c->rax = rt_win_user_name((void*)(uintptr_t)c->rcx, (uint32_t*)(uintptr_t)c->rdx, true);"
        }
        "rt_api_lookup_account_sid_a" => {
            "c->rax = rt_win_lookup_account_sid((const uint8_t*)(uintptr_t)c->rdx, (void*)(uintptr_t)c->r8, (uint32_t*)(uintptr_t)c->r9, (void*)(uintptr_t)rd64(c->rsp + 0x20), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x28), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x30), false);"
        }
        "rt_api_get_user_name_ex_w" => {
            "c->rax = rt_win_user_name_ex((uint32_t)c->rcx, (void*)(uintptr_t)c->rdx, (uint32_t*)(uintptr_t)c->r8, true);"
        }
        "rt_api_get_user_name_ex_a" => {
            "c->rax = rt_win_user_name_ex((uint32_t)c->rcx, (void*)(uintptr_t)c->rdx, (uint32_t*)(uintptr_t)c->r8, false);"
        }
        "rt_api_lookup_account_sid_w" => {
            "c->rax = rt_win_lookup_account_sid((const uint8_t*)(uintptr_t)c->rdx, (void*)(uintptr_t)c->r8, (uint32_t*)(uintptr_t)c->r9, (void*)(uintptr_t)rd64(c->rsp + 0x20), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x28), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x30), true);"
        }
        // LookupAccountNameA/W(lpSystemName, lpAccountName, Sid, cbSid, ReferencedDomainName,
        // cchReferencedDomainName, peUse). Another computer fails with RPC_S_SERVER_UNAVAILABLE.
        "rt_api_lookup_account_name_a" => {
            "if (!rt_is_local_system((const char*)(uintptr_t)c->rcx)) { g_last_error = 1722; c->rax = 0; return; } c->rax = rt_win_lookup_account_name((const char*)(uintptr_t)c->rdx, (uint8_t*)(uintptr_t)c->r8, (uint32_t*)(uintptr_t)c->r9, (void*)(uintptr_t)rd64(c->rsp + 0x20), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x28), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x30), false);"
        }
        "rt_api_lookup_account_name_w" => {
            "char _n[512], _s[768]; if (c->rcx && (!rt_utf16_to_utf8((const uint16_t*)(uintptr_t)c->rcx, _s, sizeof(_s)) || !rt_is_local_system(_s))) { g_last_error = 1722; c->rax = 0; return; } if (!c->rdx || !rt_utf16_to_utf8((const uint16_t*)(uintptr_t)c->rdx, _n, sizeof(_n))) { g_last_error = 87; c->rax = 0; return; } c->rax = rt_win_lookup_account_name(_n, (uint8_t*)(uintptr_t)c->r8, (uint32_t*)(uintptr_t)c->r9, (void*)(uintptr_t)rd64(c->rsp + 0x20), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x28), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x30), true);"
        }
        // LsaOpenPolicy(SystemName, ObjectAttributes, DesiredAccess, PolicyHandle),
        // LsaAddAccountRights(PolicyHandle, AccountSid, UserRights, CountOfRights) and
        // LsaClose(ObjectHandle) return NTSTATUS.
        "rt_api_lsa_open_policy" => {
            "c->rax = rt_lsa_open_policy(c->rcx, (uint32_t)c->r8, (uint64_t*)(uintptr_t)c->r9);"
        }
        "rt_api_lsa_add_account_rights" => {
            "c->rax = rt_lsa_slot(c->rcx) >= 0 ? 0xC0000022u : 0xC0000008u;"
        }
        "rt_api_lsa_close" => "c->rax = rt_lsa_close(c->rcx);",
        // --- SIDs ---
        "rt_api_allocate_and_initialize_sid" => {
            "const uint8_t *_auth = (const uint8_t*)(uintptr_t)c->rcx; uint32_t _n = (uint8_t)c->rdx; uint64_t _out = rd64(c->rsp + 0x50); if (!_auth || !_out || _n > 8) { g_last_error = 87; c->rax = 0; } else { uint32_t _sub[8] = { (uint32_t)c->r8, (uint32_t)c->r9, (uint32_t)rd64(c->rsp + 0x20), (uint32_t)rd64(c->rsp + 0x28), (uint32_t)rd64(c->rsp + 0x30), (uint32_t)rd64(c->rsp + 0x38), (uint32_t)rd64(c->rsp + 0x40), (uint32_t)rd64(c->rsp + 0x48) }; uint8_t *_sid = (uint8_t*)malloc(8 + 4 * _n); if (!_sid) { g_last_error = 8; c->rax = 0; } else { uint64_t _a = 0; for (int _i = 0; _i < 6; _i++) _a = (_a << 8) | _auth[_i]; rt_sid_make(_sid, _a, (int)_n, _sub); wr64(_out, (uint64_t)(uintptr_t)_sid); c->rax = 1; } }"
        }
        "rt_api_free_sid" => "free((void*)(uintptr_t)c->rcx); c->rax = 0;",
        // IsWellKnownSid(sid, type): FALSE for a malformed SID or a type that needs a domain.
        "rt_api_is_well_known_sid" => {
            "const uint8_t *_s = (const uint8_t*)(uintptr_t)c->rcx; uint8_t _w[68]; size_t _l = rt_well_known_sid((uint32_t)c->rdx, _w); c->rax = (_l && rt_sid_valid(_s) && rt_sid_len(_s) == _l && memcmp(_s, _w, _l) == 0) ? 1 : 0;"
        }
        "rt_api_equal_sid" => {
            "const uint8_t *_a = (const uint8_t*)(uintptr_t)c->rcx, *_b = (const uint8_t*)(uintptr_t)c->rdx; if (!rt_sid_valid(_a) || !rt_sid_valid(_b)) { g_last_error = 87; c->rax = 0; } else { c->rax = (rt_sid_len(_a) == rt_sid_len(_b) && memcmp(_a, _b, rt_sid_len(_a)) == 0) ? 1 : 0; g_last_error = 0; }"
        }
        "rt_api_copy_sid" => {
            "const uint8_t *_s = (const uint8_t*)(uintptr_t)c->r8; if (!rt_sid_valid(_s) || !c->rdx) { g_last_error = 87; c->rax = 0; } else if ((uint32_t)c->rcx < rt_sid_len(_s)) { g_last_error = 122; c->rax = 0; } else { memcpy((void*)(uintptr_t)c->rdx, _s, rt_sid_len(_s)); c->rax = 1; }"
        }
        "rt_api_get_length_sid" => {
            "c->rax = rt_sid_valid((const uint8_t*)(uintptr_t)c->rcx) ? rt_sid_len((const uint8_t*)(uintptr_t)c->rcx) : 0;"
        }
        "rt_api_is_valid_sid" => {
            "c->rax = rt_sid_valid((const uint8_t*)(uintptr_t)c->rcx) ? 1 : 0;"
        }
        "rt_api_get_sid_identifier_authority" => "c->rax = c->rcx ? c->rcx + 2 : 0;",
        "rt_api_get_sid_sub_authority" => {
            "c->rax = c->rcx ? c->rcx + 8 + 4ULL * (uint32_t)c->rdx : 0;"
        }
        "rt_api_get_sid_sub_authority_count" => "c->rax = c->rcx ? c->rcx + 1 : 0;",
        "rt_api_get_sid_length_required" => "c->rax = 8u + 4u * (uint8_t)c->rcx;",
        "rt_api_initialize_sid" => {
            "uint8_t *_s = (uint8_t*)(uintptr_t)c->rcx; const uint8_t *_a = (const uint8_t*)(uintptr_t)c->rdx; uint32_t _n = (uint8_t)c->r8; if (!_s || !_a || _n > 15) { g_last_error = 87; c->rax = 0; } else { _s[0] = 1; _s[1] = (uint8_t)_n; memcpy(_s + 2, _a, 6); memset(_s + 8, 0, 4 * _n); c->rax = 1; }"
        }
        "rt_api_convert_sid_to_string_sid_a" => {
            "char _str[256]; if (!c->rdx || !rt_sid_to_string((const uint8_t*)(uintptr_t)c->rcx, _str, sizeof(_str))) { g_last_error = 1337; c->rax = 0; } else { bool _w = false; size_t _n = _w ? rt_utf8_to_utf16_n(_str, -1, NULL, 0) * 2 : strlen(_str) + 1; void *_m = (void*)(uintptr_t)rt_win_heap_alloc(0, _n); if (!_m) { g_last_error = 8; c->rax = 0; } else { if (_w) rt_utf8_to_utf16_n(_str, -1, (uint16_t*)_m, _n / 2); else memcpy(_m, _str, _n); wr64(c->rdx, (uint64_t)(uintptr_t)_m); c->rax = 1; } }"
        }
        "rt_api_convert_sid_to_string_sid_w" => {
            "char _str[256]; if (!c->rdx || !rt_sid_to_string((const uint8_t*)(uintptr_t)c->rcx, _str, sizeof(_str))) { g_last_error = 1337; c->rax = 0; } else { bool _w = true; size_t _n = _w ? rt_utf8_to_utf16_n(_str, -1, NULL, 0) * 2 : strlen(_str) + 1; void *_m = (void*)(uintptr_t)rt_win_heap_alloc(0, _n); if (!_m) { g_last_error = 8; c->rax = 0; } else { if (_w) rt_utf8_to_utf16_n(_str, -1, (uint16_t*)_m, _n / 2); else memcpy(_m, _str, _n); wr64(c->rdx, (uint64_t)(uintptr_t)_m); c->rax = 1; } }"
        }
        "rt_api_convert_string_sid_to_sid_a" => {
            "const char *_s = (const char*)(uintptr_t)c->rcx; uint8_t _sid[68]; size_t _l = (_s && c->rdx) ? rt_sid_from_string(_s, strlen(_s), _sid) : 0; if (!_l) { g_last_error = 1337; c->rax = 0; } else { void *_m = (void*)(uintptr_t)rt_win_heap_alloc(0, _l); if (_m) { memcpy(_m, _sid, _l); wr64(c->rdx, (uint64_t)(uintptr_t)_m); } c->rax = _m ? 1 : 0; }"
        }
        "rt_api_convert_string_sid_to_sid_w" => {
            "RT_W2U(_s, c->rcx, 0); uint8_t _sid[68]; size_t _l = (_s && c->rdx) ? rt_sid_from_string(_s, strlen(_s), _sid) : 0; if (!_l) { g_last_error = 1337; c->rax = 0; } else { void *_m = (void*)(uintptr_t)rt_win_heap_alloc(0, _l); if (_m) { memcpy(_m, _sid, _l); wr64(c->rdx, (uint64_t)(uintptr_t)_m); } c->rax = _m ? 1 : 0; }"
        }
        "rt_api_create_well_known_sid" => {
            "uint8_t _sid[68]; size_t _l = rt_well_known_sid((uint32_t)c->rcx, _sid); uint32_t *_sz = (uint32_t*)(uintptr_t)c->r9; if (!_l || !_sz) { g_last_error = 87; c->rax = 0; } else if (!c->r8 || *_sz < _l) { *_sz = (uint32_t)_l; g_last_error = 122; c->rax = 0; } else { memcpy((void*)(uintptr_t)c->r8, _sid, _l); *_sz = (uint32_t)_l; c->rax = 1; }"
        }
        // --- Security descriptors ---
        "rt_api_initialize_security_descriptor" => {
            "uint8_t *_sd = (uint8_t*)(uintptr_t)c->rcx; if (!_sd || (uint32_t)c->rdx != 1) { g_last_error = 1305; c->rax = 0; } else { memset(_sd, 0, 40); _sd[0] = 1; c->rax = 1; } /* ERROR_UNKNOWN_REVISION */"
        }
        "rt_api_set_security_descriptor_dacl" => {
            "c->rax = rt_win_sd_set((uint8_t*)(uintptr_t)c->rcx, 3, c->r8, 0x4u, (uint32_t)c->rdx != 0, 0x8u, (uint32_t)c->r9 != 0);"
        }
        "rt_api_set_security_descriptor_owner" => {
            "c->rax = rt_win_sd_set((uint8_t*)(uintptr_t)c->rcx, 0, c->rdx, 0, false, 0x1u, (uint32_t)c->r8 != 0);"
        }
        "rt_api_set_security_descriptor_group" => {
            "c->rax = rt_win_sd_set((uint8_t*)(uintptr_t)c->rcx, 1, c->rdx, 0, false, 0x2u, (uint32_t)c->r8 != 0);"
        }
        "rt_api_get_security_descriptor_owner" => {
            "const uint8_t *_sd = (const uint8_t*)(uintptr_t)c->rcx; if (!_sd || _sd[0] != 1 || !c->rdx) { g_last_error = 1338; c->rax = 0; } else { wr64(c->rdx, rt_sd_field(_sd, 0)); if (c->r8) wr32(c->r8, (rd16(c->rcx + 2) & 1u) ? 1 : 0); c->rax = 1; }"
        }
        "rt_api_get_security_descriptor_control" => {
            "const uint8_t *_sd = (const uint8_t*)(uintptr_t)c->rcx; if (!_sd || _sd[0] != 1 || !c->rdx || !c->r8) { g_last_error = _sd && _sd[0] != 1 ? 1338 : 998; c->rax = 0; } else { wr16(c->rdx, rd16(c->rcx + 2)); wr32(c->r8, 1); c->rax = 1; }"
        }
        "rt_api_get_security_descriptor_sacl" => {
            "const uint8_t *_sd = (const uint8_t*)(uintptr_t)c->rcx; if (!_sd || _sd[0] != 1 || !c->rdx || !c->r8) { g_last_error = 1338; c->rax = 0; } else { uint16_t _ctl = rd16(c->rcx + 2); wr32(c->rdx, (_ctl & 0x10u) ? 1 : 0); wr64(c->r8, (_ctl & 0x10u) ? rt_sd_field(_sd, 2) : 0); if (c->r9) wr32(c->r9, (_ctl & 0x20u) ? 1 : 0); c->rax = 1; }"
        }
        "rt_api_get_security_descriptor_dacl" => {
            "const uint8_t *_sd = (const uint8_t*)(uintptr_t)c->rcx; if (!_sd || _sd[0] != 1 || !c->rdx || !c->r8) { g_last_error = 1338; c->rax = 0; } else { uint16_t _ctl = rd16(c->rcx + 2); wr32(c->rdx, (_ctl & 4u) ? 1 : 0); wr64(c->r8, (_ctl & 4u) ? rt_sd_field(_sd, 3) : 0); if (c->r9) wr32(c->r9, (_ctl & 8u) ? 1 : 0); c->rax = 1; }"
        }
        "rt_api_is_valid_security_descriptor" => "c->rax = (c->rcx && rd8(c->rcx) == 1) ? 1 : 0;",
        "rt_api_get_security_descriptor_length" => {
            "c->rax = c->rcx ? rt_sd_length((const uint8_t*)(uintptr_t)c->rcx) : 0;"
        }
        "rt_api_convert_string_sd_to_sd_a" => {
            "uint8_t *_sd = NULL; uint32_t _len = 0; c->rax = rt_win_sddl_to_sd((const char*)(uintptr_t)c->rcx, (uint32_t)c->rdx, &_sd, &_len); if (c->rax) { wr64(c->r8, (uint64_t)(uintptr_t)_sd); if (c->r9) wr32(c->r9, _len); }"
        }
        "rt_api_convert_string_sd_to_sd_w" => {
            "RT_W2U(_s, c->rcx, 0); uint8_t *_sd = NULL; uint32_t _len = 0; c->rax = (c->r8) ? rt_win_sddl_to_sd(_s, (uint32_t)c->rdx, &_sd, &_len) : (g_last_error = 87, 0); if (c->rax) { wr64(c->r8, (uint64_t)(uintptr_t)_sd); if (c->r9) wr32(c->r9, _len); }"
        }
        "rt_api_map_generic_mask" => {
            "if (c->rcx && c->rdx) { uint32_t _m = rd32(c->rcx); const uint32_t *_g = (const uint32_t*)(uintptr_t)c->rdx; if (_m & 0x80000000u) _m |= _g[0]; if (_m & 0x40000000u) _m |= _g[1]; if (_m & 0x20000000u) _m |= _g[2]; if (_m & 0x10000000u) _m |= _g[3]; _m &= 0x0FFFFFFFu; wr32(c->rcx, _m); }"
        }
        "rt_api_get_security_info" => {
            "c->rax = rt_win_get_security_info(c->rcx, (uint32_t)c->rdx, (uint32_t)c->r8, (uint8_t**)(uintptr_t)c->r9, (uint8_t**)(uintptr_t)rd64(c->rsp + 0x20), (uint8_t**)(uintptr_t)rd64(c->rsp + 0x28), (uint8_t**)(uintptr_t)rd64(c->rsp + 0x30), (uint8_t**)(uintptr_t)rd64(c->rsp + 0x38));"
        }
        "rt_api_get_named_security_info_w" => {
            "RT_W2U(_p, c->rcx, 87); c->rax = rt_win_get_named_security_info(_p, (uint32_t)c->rdx, (uint32_t)c->r8, (uint8_t**)(uintptr_t)c->r9, (uint8_t**)(uintptr_t)rd64(c->rsp + 0x20), (uint8_t**)(uintptr_t)rd64(c->rsp + 0x28), (uint8_t**)(uintptr_t)rd64(c->rsp + 0x30), (uint8_t**)(uintptr_t)rd64(c->rsp + 0x38));"
        }
        "rt_api_get_file_security_w" => {
            "RT_W2U(_p, c->rcx, 0); c->rax = rt_win_get_file_security(_p, (uint32_t)c->rdx, (uint8_t*)(uintptr_t)c->r8, (uint32_t)c->r9, (uint32_t*)(uintptr_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_set_file_security" => {
            "g_last_error = 50; c->rax = 0; /* ERROR_NOT_SUPPORTED: Windows ACLs are not mapped onto POSIX permissions */"
        }
        "rt_api_set_security_info" => "c->rax = 50;",
        // --- Text and random numbers ---
        "rt_api_is_text_unicode" => {
            "c->rax = rt_win_is_text_unicode((const uint8_t*)(uintptr_t)c->rcx, (int32_t)(uint32_t)c->rdx, (int32_t*)(uintptr_t)c->r8);"
        }
        "rt_api_rtl_gen_random" => {
            "if (c->rcx && (uint32_t)c->rdx) rt_random_bytes((void*)(uintptr_t)c->rcx, (uint32_t)c->rdx); c->rax = 1;"
        }
        "rt_api_process_prng" => {
            "if (c->rcx && c->rdx) rt_random_bytes((void*)(uintptr_t)c->rcx, (size_t)c->rdx); c->rax = 1;"
        }
        "rt_api_bcrypt_gen_random" => {
            "RtBAlg *_a = rt_balg(c->rcx); if ((!_a && !((uint32_t)c->r9 & 2u)) || (_a && _a->alg != 6)) c->rax = 0xC0000008u; else if (!c->rdx && (uint32_t)c->r8) c->rax = 0xC000000Du; else { if ((uint32_t)c->r8) rt_random_bytes((void*)(uintptr_t)c->rdx, (uint32_t)c->r8); c->rax = 0; }"
        }
        // --- CryptoAPI ---
        "rt_api_crypt_acquire_context" => {
            "if (!c->rcx) { g_last_error = 87; c->rax = 0; } else { RtBAlg *_p = (RtBAlg*)calloc(1, sizeof(RtBAlg)); if (!_p) { g_last_error = 8; c->rax = 0; } else { _p->magic = RT_BALG_MAGIC; _p->alg = 6; wr64(c->rcx, (uint64_t)(uintptr_t)_p); c->rax = 1; } }"
        }
        "rt_api_crypt_release_context" => {
            "RtBAlg *_p = rt_balg(c->rcx); if (!_p) { g_last_error = 6; c->rax = 0; } else { _p->magic = 0; free(_p); c->rax = 1; }"
        }
        "rt_api_crypt_gen_random" => {
            "if (!rt_balg(c->rcx)) { g_last_error = 6; c->rax = 0; } else { if ((uint32_t)c->rdx) rt_random_bytes((void*)(uintptr_t)c->r8, (uint32_t)c->rdx); c->rax = 1; }"
        }
        "rt_api_crypt_create_hash" => {
            "int _alg = rt_calg((uint32_t)c->rdx); uint64_t _out = rd64(c->rsp + 0x20); if (!rt_balg(c->rcx)) { g_last_error = 6; c->rax = 0; } else if (!_alg || c->r8 || !_out) { g_last_error = 0x80090008u; c->rax = 0; } else { RtHashObj *_h = rt_hash_obj_new(_alg, NULL, 0, false); if (!_h) { g_last_error = 8; c->rax = 0; } else { wr64(_out, (uint64_t)(uintptr_t)_h); c->rax = 1; } } /* NTE_BAD_ALGID */"
        }
        "rt_api_crypt_hash_data" => {
            "RtHashObj *_h = rt_hash_obj(c->rcx); if (!_h) { g_last_error = 6; c->rax = 0; } else if (_h->done) { g_last_error = 0x80090002u; c->rax = 0; } else { rt_hash_update(&_h->inner, (const uint8_t*)(uintptr_t)c->rdx, (uint32_t)c->r8); c->rax = 1; } /* NTE_BAD_HASH_STATE */"
        }
        "rt_api_crypt_get_hash_param" => {
            "RtHashObj *_h = rt_hash_obj(c->rcx); uint32_t *_len = (uint32_t*)(uintptr_t)c->r9; uint8_t *_d = (uint8_t*)(uintptr_t)c->r8; if (!_h || !_len) { g_last_error = _h ? 87u : 6u; c->rax = 0; } else { uint32_t _p = (uint32_t)c->rdx; uint32_t _dl = (uint32_t)rt_hash_digest_size(_h->alg); uint8_t _v[64]; uint32_t _n; if (_p == 2) { rt_hash_obj_finish(_h); memcpy(_v, _h->digest, _dl); _n = _dl; } else if (_p == 4) { memcpy(_v, &_dl, 4); _n = 4; } else if (_p == 1) { memcpy(_v, &g_calg_of[_h->alg], 4); _n = 4; } else { _n = 0; } if (!_n) { g_last_error = 0x80090009u; c->rax = 0; } else if (!_d) { *_len = _n; c->rax = 1; } else if (*_len < _n) { *_len = _n; g_last_error = 234; c->rax = 0; } else { memcpy(_d, _v, _n); *_len = _n; c->rax = 1; } } /* NTE_BAD_TYPE */"
        }
        "rt_api_crypt_destroy_hash" => {
            "RtHashObj *_h = rt_hash_obj(c->rcx); if (!_h) { g_last_error = 6; c->rax = 0; } else { _h->magic = 0; free(_h); c->rax = 1; }"
        }
        // --- bcrypt ---
        "rt_api_bcrypt_open_algorithm_provider" => {
            "c->rax = rt_bcrypt_open((uint64_t*)(uintptr_t)c->rcx, (const uint16_t*)(uintptr_t)c->rdx, (uint32_t)c->r9);"
        }
        "rt_api_bcrypt_close_algorithm_provider" => {
            "RtBAlg *_a = rt_balg(c->rcx); if (!_a) c->rax = 0xC0000008u; else { _a->magic = 0; free(_a); c->rax = 0; }"
        }
        "rt_api_bcrypt_get_property" => {
            "c->rax = rt_bcrypt_get_property_any(c->rcx, (const uint16_t*)(uintptr_t)c->rdx, (uint8_t*)(uintptr_t)c->r8, (uint32_t)c->r9, (uint32_t*)(uintptr_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_bcrypt_create_hash" => {
            "RtBAlg *_a = rt_balg(c->rcx); if (!_a || _a->alg >= 6) c->rax = 0xC0000008u; else if (!c->rdx) c->rax = 0xC000000Du; else { RtHashObj *_h = rt_hash_obj_new(_a->alg, (const uint8_t*)(uintptr_t)rd64(c->rsp + 0x20), (uint32_t)rd64(c->rsp + 0x28), _a->hmac); if (!_h) c->rax = 0xC0000017u; else { wr64(c->rdx, (uint64_t)(uintptr_t)_h); c->rax = 0; } } /* the caller's hash object buffer is not needed */"
        }
        "rt_api_bcrypt_hash_data" => {
            "RtHashObj *_h = rt_hash_obj(c->rcx); if (!_h || _h->done) c->rax = 0xC0000008u; else { rt_hash_update(&_h->inner, (const uint8_t*)(uintptr_t)c->rdx, (uint32_t)c->r8); c->rax = 0; }"
        }
        "rt_api_bcrypt_finish_hash" => {
            "RtHashObj *_h = rt_hash_obj(c->rcx); if (!_h || _h->done) c->rax = 0xC0000008u; else if ((uint32_t)c->r8 != rt_hash_digest_size(_h->alg) || !c->rdx) c->rax = 0xC000000Du; else { rt_hash_obj_finish(_h); memcpy((void*)(uintptr_t)c->rdx, _h->digest, (uint32_t)c->r8); c->rax = 0; }"
        }
        "rt_api_bcrypt_destroy_hash" => {
            "RtHashObj *_h = rt_hash_obj(c->rcx); if (!_h) c->rax = 0xC0000008u; else { _h->magic = 0; free(_h); c->rax = 0; }"
        }
        "rt_api_bcrypt_hash" => {
            "RtBAlg *_a = rt_balg(c->rcx); uint8_t *_out = (uint8_t*)(uintptr_t)rd64(c->rsp + 0x28); uint32_t _ol = (uint32_t)rd64(c->rsp + 0x30); if (!_a || _a->alg >= 6) c->rax = 0xC0000008u; else if (!_out || _ol != rt_hash_digest_size(_a->alg)) c->rax = 0xC000000Du; else { RtHashObj *_h = rt_hash_obj_new(_a->alg, (const uint8_t*)(uintptr_t)c->rdx, (uint32_t)c->r8, _a->hmac); if (!_h) c->rax = 0xC0000017u; else { rt_hash_update(&_h->inner, (const uint8_t*)(uintptr_t)c->r9, (uint32_t)rd64(c->rsp + 0x20)); rt_hash_obj_finish(_h); memcpy(_out, _h->digest, _ol); free(_h); c->rax = 0; } }"
        }
        // --- userenv, dbghelp, VEH ---
        "rt_api_get_user_profile_directory_w" => {
            "if (c->rcx && !rt_token_type(c->rcx)) { g_last_error = 6; c->rax = 0; } else c->rax = rt_win_profile_dir((void*)(uintptr_t)c->rdx, (uint32_t*)(uintptr_t)c->r8, false);"
        }
        "rt_api_get_profiles_directory_w" => {
            "c->rax = rt_win_profile_dir((void*)(uintptr_t)c->rcx, (uint32_t*)(uintptr_t)c->rdx, true);"
        }
        "rt_api_image_nt_header" => {
            "uint64_t _b = c->rcx; c->rax = 0; if (_b && rd16(_b) == 0x5A4D) { uint32_t _o = rd32(_b + 0x3C); if (_o < 0x1000 && rd32(_b + _o) == 0x4550) c->rax = _b + _o; }"
        }
        // --- secur32 (no providers) and crypt32 (certificate stores) ---
        "rt_api_init_security_interface_a" => "c->rax = rt_win_init_security_interface(false);",
        "rt_api_init_security_interface_w" => "c->rax = rt_win_init_security_interface(true);",
        "rt_api_sspi_no_package" => "c->rax = 0x80090305u; /* SEC_E_SECPKG_NOT_FOUND */",
        "rt_api_sspi_invalid_handle" => "c->rax = 0x80090301u; /* SEC_E_INVALID_HANDLE */",
        "rt_api_sspi_enumerate_packages" => {
            "if (c->rcx) wr32(c->rcx, 0); if (c->rdx) wr64(c->rdx, 0); c->rax = 0;"
        }
        "rt_api_free_context_buffer" => "free((void*)(uintptr_t)c->rcx); c->rax = 0;",
        "rt_api_cert_open_system_store_a" => {
            "c->rax = rt_cert_store_open((const char*)(uintptr_t)c->rdx);"
        }
        "rt_api_cert_open_system_store_w" => {
            "c->rax = rt_cert_store_open_w((const uint16_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_cert_open_store" => {
            "c->rax = rt_cert_open_store(c->rcx, (uint32_t)c->r9, rd64(c->rsp + 0x20));"
        }
        "rt_api_cert_close_store" => "c->rax = rt_cert_store_close(c->rcx, (uint32_t)c->rdx);",
        "rt_api_cert_enum_certificates" => "c->rax = rt_cert_enum(c->rcx, c->rdx);",
        "rt_api_cert_find_certificate" => {
            "c->rax = rt_cert_find(c->rcx, (uint32_t)c->r9, rd64(c->rsp + 0x28));"
        }
        "rt_api_cert_not_found_bool" => "g_last_error = 0x80092004u; c->rax = 0;",
        "rt_api_cert_free_context" => "c->rax = rt_cert_free_ctx(c->rcx);",
        "rt_api_cert_duplicate_context" => "c->rax = rt_cert_dup_ctx(c->rcx);",
        "rt_api_cert_get_enhanced_key_usage" => {
            "c->rax = rt_cert_enhanced_usage(c->rcx, (uint32_t)c->rdx, (uint8_t*)(uintptr_t)c->r8, (uint32_t*)(uintptr_t)c->r9);"
        }
        "rt_api_cert_get_intended_key_usage" => {
            "c->rax = rt_cert_intended_usage(c->rdx, (uint8_t*)(uintptr_t)c->r8, (uint32_t)c->r9);"
        }
        "rt_api_cert_get_name_string_a" => {
            "c->rax = rt_cert_name_string(c->rcx, (uint32_t)c->rdx, (uint32_t)c->r8, c->r9, (void*)(uintptr_t)rd64(c->rsp + 0x20), (uint32_t)rd64(c->rsp + 0x28), false);"
        }
        "rt_api_cert_get_name_string_w" => {
            "c->rax = rt_cert_name_string(c->rcx, (uint32_t)c->rdx, (uint32_t)c->r8, c->r9, (void*)(uintptr_t)rd64(c->rsp + 0x20), (uint32_t)rd64(c->rsp + 0x28), true);"
        }
        "rt_api_cert_name_to_str_w" => {
            "if (c->r9 && (uint32_t)rd64(c->rsp + 0x20)) wr16(c->r9, 0); c->rax = 1;"
        }
        "rt_api_crypt_query_object" => {
            "g_last_error = 0x80092009u; c->rax = 0; /* CRYPT_E_NO_MATCH */"
        }
        "rt_api_crypt_msg_close" => "c->rax = 1;",
        _ => return None,
    })
}
