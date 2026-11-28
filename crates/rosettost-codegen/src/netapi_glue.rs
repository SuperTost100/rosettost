//! netapi32 account queries for a stand-alone machine: the current user is the only account,
//! and the machine is in no domain, so `NetGetDCName` answers `NERR_DCNotFound` as a Windows
//! workgroup computer does. Emitted after the security glue, which names the user and the host.
//!
//! mpr's network connections (`WNet*`): a converted app has no Windows network provider, so
//! these answer as Windows does with none installed. Opening an enumeration or a connection
//! fails with `ERROR_NO_NETWORK`, no enumeration handle can exist, and there is no extended
//! error to report.

pub const GLUE_NETAPI_C: &str = r##"
/* --- netapi32 --- */
#define RT_NERR_SUCCESS 0u
#define RT_NERR_USER_NOT_FOUND 2221u
#define RT_NERR_DC_NOT_FOUND 2453u
#ifdef RT_ARCH_X86
#define RT_NET_PTRSZ 4u
#define RT_NET_WRP(p, v) wr32((uint64_t)(uintptr_t)(p), rt_x86_ptr_out((uint64_t)(uintptr_t)(v)))
#else
#define RT_NET_PTRSZ 8u
#define RT_NET_WRP(p, v) wr64((uint64_t)(uintptr_t)(p), (uint64_t)(uintptr_t)(v))
#endif

/* A local server name: NULL, empty, or this host as "\\NAME" or "NAME". */
static bool rt_net_local_server(const uint16_t *server) {
    if (!server || !server[0]) return true;
    char s[512], host[256];
    if (!rt_utf16_to_utf8(server, s, sizeof(s))) return false;
    const char *p = s;
    while (*p == '\\') p++;
    rt_host_name(host, sizeof(host), 0);
    return strcasecmp(p, host) == 0 || strcasecmp(p, "localhost") == 0 || strcmp(p, ".") == 0;
}

/* NetUserGetInfo(servername, username, level, bufptr) for levels 0 (name), 1 (name, home folder,
   privilege, flags), 10 (name and comments) and 20 (name, full name, flags, RID). The result is
   one NetApiBufferFree block: the structure, then its strings. bufptr is a native 8-byte slot
   (the x86 adapter converts it); the pointers inside the block have the guest's size.
   shortcut: levels 2, 3, 4, 11, 23 and 24 fail with ERROR_INVALID_LEVEL; fill them in when a
   program needs logon hours, quotas or the user's SID from here. */
static uint32_t rt_net_user_get_info(const uint16_t *server, const uint16_t *user, uint32_t level, uint8_t *bufptr) {
    if (!bufptr) return 87u;
    memset(bufptr, 0, 8);
    if (!user) return 87u;
    if (!rt_net_local_server(server)) return 53u; /* ERROR_BAD_NETPATH */
    char want[512];
    if (!rt_utf16_to_utf8(user, want, sizeof(want))) return RT_NERR_USER_NOT_FOUND;
    struct passwd *pw = getpwuid(geteuid());
    const char *name = pw && pw->pw_name ? pw->pw_name : getenv("USER");
    if (!name) name = "user";
    if (strcasecmp(want, name) != 0) return RT_NERR_USER_NOT_FOUND;
    char full[512] = "";
    if (pw && pw->pw_gecos) { snprintf(full, sizeof(full), "%s", pw->pw_gecos); char *comma = strchr(full, ','); if (comma) *comma = '\0'; }
    const char *home = getenv("HOME");
    if ((!home || !*home) && pw) home = pw->pw_dir;
    char home_win[2048] = "";
    if (home && *home && !rt_host_to_win_path(home, home_win, sizeof(home_win))) home_win[0] = '\0';
    /* Layouts (P = pointer size): 0 { name }; 1 { name, password, DWORD age, DWORD priv,
       home_dir, comment, DWORD flags, script_path }; 10 { name, comment, usr_comment,
       full_name }; 20 { name, full_name, comment, DWORD flags, DWORD user_id }. */
    const char *strs[4] = { name, NULL, NULL, NULL };
    size_t offs[4] = { 0, 0, 0, 0 };
    size_t nstr = 1, fixed = 0;
    const size_t P = RT_NET_PTRSZ;
    switch (level) {
    case 0: fixed = P; break;
    case 1: fixed = (P == 8) ? 56 : 32; strs[1] = home_win; offs[1] = (P == 8) ? 24 : 16; strs[2] = ""; offs[2] = (P == 8) ? 32 : 20; strs[3] = ""; offs[3] = (P == 8) ? 48 : 28; nstr = 4; break;
    case 10: fixed = 4 * P; strs[1] = ""; offs[1] = P; strs[2] = ""; offs[2] = 2 * P; strs[3] = full; offs[3] = 3 * P; nstr = 4; break;
    case 20: fixed = 3 * P + 8; strs[1] = full; offs[1] = P; strs[2] = ""; offs[2] = 2 * P; nstr = 3; break;
    default: return 124u; /* ERROR_INVALID_LEVEL */
    }
    size_t total = fixed;
    size_t lens[4];
    for (size_t i = 0; i < nstr; i++) { lens[i] = rt_utf8_to_utf16_n(strs[i], -1, NULL, 0); total += lens[i] * 2u; }
    uint8_t *blk = (uint8_t *)calloc(1, total);
    if (!blk) return 8u;
    size_t at = fixed;
    for (size_t i = 0; i < nstr; i++) {
        rt_utf8_to_utf16_n(strs[i], -1, (uint16_t *)(blk + at), lens[i]);
        RT_NET_WRP(blk + offs[i], blk + at);
        at += lens[i] * 2u;
    }
    uint32_t priv = geteuid() == 0 ? 2u : 1u;                /* USER_PRIV_ADMIN / USER_PRIV_USER */
    uint32_t flags = 0x1u | 0x200u | 0x10000u;               /* UF_SCRIPT | UF_NORMAL_ACCOUNT | UF_DONT_EXPIRE_PASSWD */
    if (level == 1) { memcpy(blk + 2 * P + 4, &priv, 4); memcpy(blk + ((P == 8) ? 40 : 24), &flags, 4); }
    if (level == 20) { uint32_t rid = 1000u + (uint32_t)geteuid(); memcpy(blk + 3 * P, &flags, 4); memcpy(blk + 3 * P + 4, &rid, 4); }
    uint64_t out = (uint64_t)(uintptr_t)blk;
    memcpy(bufptr, &out, 8);
    return RT_NERR_SUCCESS;
}
"##;

/// Lowering bodies.
pub fn api_body(sym: &str) -> Option<&'static str> {
    Some(match sym {
        "rt_api_wnet_no_network" => "g_last_error = 1222; c->rax = 1222;",
        "rt_api_wnet_bad_handle" => "g_last_error = 6; c->rax = 6;",
        // WNetGetLastErrorW(lpError, lpErrorBuf, nErrorBufSize, lpNameBuf, nNameBufSize).
        "rt_api_wnet_get_last_error_w" => {
            "if (c->rcx) wr32(c->rcx, 0); if (c->rdx && (uint32_t)c->r8) wr16(c->rdx, 0); uint64_t _nb = rd64(c->rsp + 0x20); if (c->r9 && _nb) wr16(c->r9, 0); c->rax = 0;"
        }
        // NetGetDCName(servername, domainname, bufptr): a workgroup machine has no domain
        // controller to name.
        "rt_api_net_get_dc_name" => {
            "if (c->r8) memset((void*)(uintptr_t)c->r8, 0, 8); c->rax = rt_net_local_server((const uint16_t*)(uintptr_t)c->rcx) ? RT_NERR_DC_NOT_FOUND : 53u;"
        }
        "rt_api_net_user_get_info" => {
            "c->rax = rt_net_user_get_info((const uint16_t*)(uintptr_t)c->rcx, (const uint16_t*)(uintptr_t)c->rdx, (uint32_t)c->r8, (uint8_t*)(uintptr_t)c->r9);"
        }
        // NetApiBufferFree(Buffer): blocks come from the glue's allocator, which x86 guests can
        // reach; NULL is fine.
        "rt_api_net_api_buffer_free" => "free((void*)(uintptr_t)c->rcx); c->rax = 0;",
        _ => return None,
    })
}
