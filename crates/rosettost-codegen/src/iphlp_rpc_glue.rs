//! The iphlpapi interface table (`GetIfTable2`, the LUID conversions) over the host's network
//! interfaces, and the rpcrt4 UUID string helpers. Python's `_socket` imports the first for
//! `socket.if_nameindex`, and its extension modules the second.

/// Interface table glue. Emitted after the Winsock glue.
pub const GLUE_IPHLP_C: &str = r##"
/* --- iphlpapi interface table --- */
#include <ifaddrs.h>
#include <net/if.h>
#include <sys/ioctl.h>
#ifdef __APPLE__
#include <net/if_dl.h>
#else
#include <netpacket/packet.h>
#endif

/* MIB_IF_ROW2 is 1352 bytes on x86 and x64 alike (it holds no pointers); MIB_IF_TABLE2 is
   NumEntries, then the rows from offset 8. */
#define RT_IFROW_SIZE 1352u
#define RT_IFROW_LUID 0u
#define RT_IFROW_INDEX 8u
#define RT_IFROW_ALIAS 28u
#define RT_IFROW_DESCRIPTION 542u
#define RT_IFROW_PHYS_LEN 1056u
#define RT_IFROW_PHYS 1060u
#define RT_IFROW_PERM_PHYS 1092u
#define RT_IFROW_MTU 1124u
#define RT_IFROW_TYPE 1128u
#define RT_IFROW_MEDIA_TYPE 1136u
#define RT_IFROW_ACCESS_TYPE 1144u
#define RT_IFROW_DIRECTION 1148u
#define RT_IFROW_FLAGS 1152u
#define RT_IFROW_OPER 1156u
#define RT_IFROW_ADMIN 1160u
#define RT_IFROW_CONNECT 1164u
#define RT_IFROW_CONN_TYPE 1184u
#define RT_IFROW_TX_SPEED 1192u
#define RT_IFROW_RX_SPEED 1200u
#define RT_IF_TYPE_ETHERNET 6u
#define RT_IF_TYPE_LOOPBACK 24u

typedef struct { unsigned index; char name[IF_NAMESIZE + 1]; unsigned flags; uint8_t mac[32]; unsigned mac_len; } RtIface;

/* The host's interfaces, in if_nameindex order. Returns the count, or -1 with errno. */
static int rt_ifaces(RtIface **out) {
    *out = NULL;
    struct if_nameindex *ni = if_nameindex();
    if (!ni) return -1;
    int n = 0;
    while (ni[n].if_index) n++;
    RtIface *v = (RtIface *)calloc((size_t)n + 1, sizeof(RtIface));
    if (!v) { if_freenameindex(ni); errno = ENOMEM; return -1; }
    for (int i = 0; i < n; i++) {
        v[i].index = ni[i].if_index;
        snprintf(v[i].name, sizeof(v[i].name), "%s", ni[i].if_name);
    }
    if_freenameindex(ni);
    struct ifaddrs *ifa = NULL;
    if (getifaddrs(&ifa) == 0) {
        for (struct ifaddrs *a = ifa; a; a = a->ifa_next) {
            for (int i = 0; i < n; i++) {
                if (!a->ifa_name || strcmp(a->ifa_name, v[i].name) != 0) continue;
                v[i].flags |= (unsigned)a->ifa_flags;
#ifdef __APPLE__
                if (a->ifa_addr && a->ifa_addr->sa_family == AF_LINK) {
                    const struct sockaddr_dl *dl = (const struct sockaddr_dl *)(const void *)a->ifa_addr;
                    unsigned len = dl->sdl_alen > 32 ? 32u : dl->sdl_alen;
                    memcpy(v[i].mac, LLADDR(dl), len);
                    v[i].mac_len = len;
                }
#else
                if (a->ifa_addr && a->ifa_addr->sa_family == AF_PACKET) {
                    const struct sockaddr_ll *ll = (const struct sockaddr_ll *)(const void *)a->ifa_addr;
                    unsigned len = ll->sll_halen > 32 ? 32u : ll->sll_halen;
                    memcpy(v[i].mac, ll->sll_addr, len);
                    v[i].mac_len = len;
                }
#endif
            }
        }
        freeifaddrs(ifa);
    }
    *out = v;
    return n;
}

/* NET_LUID: Reserved (24 bits), NetLuidIndex (24 bits), IfType (16 bits). The host's interface
   index stands in for NetLuidIndex. */
static uint64_t rt_iface_luid(const RtIface *f) {
    uint64_t type = (f->flags & IFF_LOOPBACK) ? RT_IF_TYPE_LOOPBACK : RT_IF_TYPE_ETHERNET;
    return (type << 48) | ((uint64_t)(f->index & 0xFFFFFFu) << 24);
}

static void rt_ifrow_put_str(uint8_t *row, uint32_t off, const char *s) {
    uint16_t *w = (uint16_t *)(void *)(row + off);
    size_t i = 0;
    for (; s[i] && i < 256; i++) w[i] = (uint8_t)s[i];
    w[i] = 0;
}

static void rt_ifrow_fill(uint8_t *row, const RtIface *f) {
    uint64_t luid = rt_iface_luid(f);
    uint32_t u;
    memcpy(row + RT_IFROW_LUID, &luid, 8);
    u = f->index; memcpy(row + RT_IFROW_INDEX, &u, 4);
    rt_ifrow_put_str(row, RT_IFROW_ALIAS, f->name);
    rt_ifrow_put_str(row, RT_IFROW_DESCRIPTION, f->name);
    u = f->mac_len; memcpy(row + RT_IFROW_PHYS_LEN, &u, 4);
    memcpy(row + RT_IFROW_PHYS, f->mac, f->mac_len);
    memcpy(row + RT_IFROW_PERM_PHYS, f->mac, f->mac_len);
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    u = 0;
    if (s >= 0) {
        struct ifreq ifr;
        memset(&ifr, 0, sizeof(ifr));
        snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", f->name);
        if (ioctl(s, SIOCGIFMTU, &ifr) == 0) u = (uint32_t)ifr.ifr_mtu;
        close(s);
    }
    memcpy(row + RT_IFROW_MTU, &u, 4);
    u = (f->flags & IFF_LOOPBACK) ? RT_IF_TYPE_LOOPBACK : RT_IF_TYPE_ETHERNET; memcpy(row + RT_IFROW_TYPE, &u, 4);
    u = 0; memcpy(row + RT_IFROW_MEDIA_TYPE, &u, 4);                        /* NdisMedium802_3 */
    u = (f->flags & IFF_LOOPBACK) ? 1u : 2u; memcpy(row + RT_IFROW_ACCESS_TYPE, &u, 4); /* LOOPBACK / BROADCAST */
    u = 0; memcpy(row + RT_IFROW_DIRECTION, &u, 4);                         /* send and receive */
    row[RT_IFROW_FLAGS] = (uint8_t)((f->mac_len ? 0x1u : 0u) | 0x8u);       /* HardwareInterface, ConnectorPresent */
    bool up = (f->flags & IFF_UP) && (f->flags & IFF_RUNNING);
    u = up ? 1u : 2u; memcpy(row + RT_IFROW_OPER, &u, 4);                   /* IfOperStatusUp / Down */
    u = (f->flags & IFF_UP) ? 1u : 2u; memcpy(row + RT_IFROW_ADMIN, &u, 4);  /* NET_IF_ADMIN_STATUS_UP / DOWN */
    u = up ? 1u : 2u; memcpy(row + RT_IFROW_CONNECT, &u, 4);                /* MediaConnectStateConnected */
    u = 1u; memcpy(row + RT_IFROW_CONN_TYPE, &u, 4);                        /* NET_IF_CONNECTION_DEDICATED */
}

/* GetIfTable2 / GetIfTable2Ex(Level, Table): one block holding the table; free it with
   FreeMibTable. Table is a native 8-byte slot (the x86 adapter converts it).
   shortcut: the traffic counters, link speeds and GUIDs are zero; fill them from the host's
   interface statistics if a program reads them. */
static uint32_t rt_win_get_if_table2(uint32_t level, uint8_t *slot) {
    if (!slot || level > 2u) return 87u;
    memset(slot, 0, 8);
    RtIface *v = NULL;
    int n = rt_ifaces(&v);
    if (n < 0) return 8u;
    uint8_t *t = (uint8_t *)calloc(1, 8u + (size_t)RT_IFROW_SIZE * (size_t)(n > 0 ? n : 1));
    if (!t) { free(v); return 8u; }
    uint32_t count = (uint32_t)n;
    memcpy(t, &count, 4);
    for (int i = 0; i < n; i++) rt_ifrow_fill(t + 8u + (size_t)RT_IFROW_SIZE * (size_t)i, &v[i]);
    free(v);
    uint64_t p = (uint64_t)(uintptr_t)t;
    memcpy(slot, &p, 8);
    return 0;
}

/* The interface a LUID, index or name names, copied into *out. */
static bool rt_iface_find(const uint64_t *luid, unsigned index, const char *name, RtIface *out) {
    RtIface *v = NULL;
    int n = rt_ifaces(&v);
    bool found = false;
    for (int i = 0; i < n && !found; i++) {
        if ((luid && rt_iface_luid(&v[i]) == *luid) || (index && v[i].index == index) || (name && strcmp(v[i].name, name) == 0)) {
            *out = v[i];
            found = true;
        }
    }
    free(v);
    return found;
}

/* ConvertInterfaceLuidToName(Luid, Name, Length): ERROR_NOT_ENOUGH_MEMORY when the name with
   its terminator doesn't fit, as iphlpapi documents. */
static uint32_t rt_win_luid_to_name(const uint64_t *luid, void *buf, uint64_t len, bool wide) {
    if (!luid || !buf) return 87u;
    RtIface f;
    if (!rt_iface_find(luid, 0, NULL, &f)) return 87u;
    size_t n = strlen(f.name);
    if (len < n + 1) return 8u;
    for (size_t i = 0; i <= n; i++) {
        if (wide) ((uint16_t *)buf)[i] = (uint8_t)f.name[i];
        else ((char *)buf)[i] = f.name[i];
    }
    return 0;
}

static uint32_t rt_win_name_to_luid(const uint16_t *name, uint64_t *luid) {
    if (!name || !luid) return 87u;
    char n8[64];
    if (!rt_utf16_to_utf8(name, n8, sizeof(n8))) return 87u;
    RtIface f;
    if (!rt_iface_find(NULL, 0, n8, &f)) return 87u;
    *luid = rt_iface_luid(&f);
    return 0;
}

static uint32_t rt_win_index_to_luid(uint32_t index, uint64_t *luid) {
    if (!luid) return 87u;
    RtIface f;
    if (!index || !rt_iface_find(NULL, index, NULL, &f)) { *luid = 0; return 2u; } /* ERROR_FILE_NOT_FOUND */
    *luid = rt_iface_luid(&f);
    return 0;
}

static uint32_t rt_win_luid_to_index(const uint64_t *luid, uint32_t *index) {
    if (!luid || !index) return 87u;
    RtIface f;
    if (!rt_iface_find(luid, 0, NULL, &f)) { *index = 0; return 2u; }
    *index = f.index;
    return 0;
}
"##;

/// UUID string glue. Emitted with the system information glue, which brings the random bytes.
pub const GLUE_RPC_UUID_C: &str = r##"
/* --- rpcrt4 UUIDs --- */
#define RT_RPC_S_OK 0u
#define RT_RPC_S_OUT_OF_MEMORY 14u
#define RT_RPC_S_INVALID_STRING_UUID 1705u

/* UuidToString: "xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx" in lower case, allocated for
   RpcStringFree. `slot` is a native 8-byte slot (the x86 adapter converts it). */
static uint32_t rt_rpc_uuid_to_string(const uint8_t *u, uint8_t *slot, bool wide) {
    if (!u || !slot) return 87u;
    uint32_t d1; uint16_t d2, d3;
    memcpy(&d1, u, 4); memcpy(&d2, u + 4, 2); memcpy(&d3, u + 6, 2);
    char s[40];
    snprintf(s, sizeof(s), "%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x", d1, d2, d3,
             u[8], u[9], u[10], u[11], u[12], u[13], u[14], u[15]);
    void *out = malloc(wide ? 37u * 2u : 37u);
    if (!out) return RT_RPC_S_OUT_OF_MEMORY;
    for (size_t i = 0; i < 37; i++) {
        if (wide) ((uint16_t *)out)[i] = (uint8_t)s[i];
        else ((char *)out)[i] = s[i];
    }
    uint64_t p = (uint64_t)(uintptr_t)out;
    memcpy(slot, &p, 8);
    return RT_RPC_S_OK;
}

static int rt_rpc_hex(uint32_t c) {
    if (c >= '0' && c <= '9') return (int)(c - '0');
    c |= 0x20u;
    return (c >= 'a' && c <= 'f') ? (int)(c - 'a' + 10) : -1;
}

/* UuidFromString: NULL gives the nil UUID; anything but the 36-character form, with or without
   braces as rpcrt4 accepts neither, fails with RPC_S_INVALID_STRING_UUID. */
static uint32_t rt_rpc_uuid_from_string(const void *str, uint8_t *u, bool wide) {
    if (!u) return 87u;
    memset(u, 0, 16);
    if (!str) return RT_RPC_S_OK;
    uint32_t c[37];
    for (int i = 0; i < 37; i++) {
        c[i] = wide ? ((const uint16_t *)str)[i] : ((const uint8_t *)str)[i];
        if (!c[i] && i < 36) return RT_RPC_S_INVALID_STRING_UUID;
    }
    if (c[36] != 0 || c[8] != '-' || c[13] != '-' || c[18] != '-' || c[23] != '-') return RT_RPC_S_INVALID_STRING_UUID;
    uint8_t b[16];
    int k = 0;
    for (int i = 0; i < 36 && k < 16; i++) {
        if (i == 8 || i == 13 || i == 18 || i == 23) continue;
        int h = rt_rpc_hex(c[i]), l = rt_rpc_hex(c[i + 1]);
        if (h < 0 || l < 0) return RT_RPC_S_INVALID_STRING_UUID;
        b[k++] = (uint8_t)(h * 16 + l);
        i++;
    }
    /* The first three groups are little-endian integers in the structure. */
    uint32_t d1 = ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
    uint16_t d2 = (uint16_t)((b[4] << 8) | b[5]), d3 = (uint16_t)((b[6] << 8) | b[7]);
    memcpy(u, &d1, 4); memcpy(u + 4, &d2, 2); memcpy(u + 6, &d3, 2);
    memcpy(u + 8, b + 8, 8);
    return RT_RPC_S_OK;
}

/* UuidCreate: a random (version 4) UUID. */
static uint32_t rt_rpc_uuid_create(uint8_t *u) {
    if (!u) return 87u;
    rt_random_bytes(u, 16);
    u[7] = (uint8_t)((u[7] & 0x0Fu) | 0x40u); /* version 4 in the high nibble of Data3 */
    u[8] = (uint8_t)((u[8] & 0x3Fu) | 0x80u); /* the RFC 4122 variant */
    return RT_RPC_S_OK;
}
"##;

/// Lowering bodies.
pub fn api_body(sym: &str) -> Option<&'static str> {
    Some(match sym {
        "rt_api_get_if_table2_ex" => {
            "c->rax = rt_win_get_if_table2((uint32_t)c->rcx, (uint8_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_get_if_table2" => "c->rax = rt_win_get_if_table2(0u, (uint8_t*)(uintptr_t)c->rcx);",
        "rt_api_free_mib_table" => "free((void*)(uintptr_t)c->rcx);",
        "rt_api_convert_interface_luid_to_name_w" => {
            "c->rax = rt_win_luid_to_name((const uint64_t*)(uintptr_t)c->rcx, (void*)(uintptr_t)c->rdx, c->r8, true);"
        }
        "rt_api_convert_interface_luid_to_name_a" => {
            "c->rax = rt_win_luid_to_name((const uint64_t*)(uintptr_t)c->rcx, (void*)(uintptr_t)c->rdx, c->r8, false);"
        }
        "rt_api_convert_interface_name_to_luid_w" => {
            "c->rax = rt_win_name_to_luid((const uint16_t*)(uintptr_t)c->rcx, (uint64_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_convert_interface_index_to_luid" => {
            "c->rax = rt_win_index_to_luid((uint32_t)c->rcx, (uint64_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_convert_interface_luid_to_index" => {
            "c->rax = rt_win_luid_to_index((const uint64_t*)(uintptr_t)c->rcx, (uint32_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_uuid_to_string_w" => {
            "c->rax = rt_rpc_uuid_to_string((const uint8_t*)(uintptr_t)c->rcx, (uint8_t*)(uintptr_t)c->rdx, true);"
        }
        "rt_api_uuid_to_string_a" => {
            "c->rax = rt_rpc_uuid_to_string((const uint8_t*)(uintptr_t)c->rcx, (uint8_t*)(uintptr_t)c->rdx, false);"
        }
        "rt_api_uuid_from_string_w" => {
            "c->rax = rt_rpc_uuid_from_string((const void*)(uintptr_t)c->rcx, (uint8_t*)(uintptr_t)c->rdx, true);"
        }
        "rt_api_uuid_from_string_a" => {
            "c->rax = rt_rpc_uuid_from_string((const void*)(uintptr_t)c->rcx, (uint8_t*)(uintptr_t)c->rdx, false);"
        }
        "rt_api_uuid_create" => "c->rax = rt_rpc_uuid_create((uint8_t*)(uintptr_t)c->rcx);",
        // RpcStringFree(String): frees *String and sets it to NULL. String is a native 8-byte
        // slot (the x86 adapter converts it).
        "rt_api_rpc_string_free" => {
            "if (!c->rcx) { c->rax = 87u; return; } uint64_t _p = 0; memcpy(&_p, (void*)(uintptr_t)c->rcx, 8); free((void*)(uintptr_t)_p); _p = 0; memcpy((void*)(uintptr_t)c->rcx, &_p, 8); c->rax = 0;"
        }
        // DisableThreadLibraryCalls(hLibModule) lives in the loader glue.
        "rt_api_disable_thread_library_calls" => {
            "c->rax = rt_win_disable_thread_library_calls(c->rcx);"
        }
        _ => return None,
    })
}
