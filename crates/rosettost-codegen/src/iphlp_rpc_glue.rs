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

/// Address tables (`GetAdaptersAddresses`, `GetUnicastIpAddressTable`, `GetBestRoute2`) over
/// getifaddrs. x64 and ARM64 layouts only: x86 guests have no adapters for them. Emitted after
/// the interface table glue.
pub const GLUE_IPHLP_ADDR_C: &str = r##"
/* --- iphlpapi addresses: GetAdaptersAddresses, GetUnicastIpAddressTable, GetBestRoute2 --- */
/* The host's addresses of one interface family, from getifaddrs. */
typedef struct { unsigned index; int family; struct sockaddr_storage addr; unsigned prefix; } RtIfAddr;

static unsigned rt_mask_prefix(const struct sockaddr *m) {
    if (!m) return 0;
    const uint8_t *b; size_t n;
    if (m->sa_family == AF_INET) { b = (const uint8_t*)&((const struct sockaddr_in*)(const void*)m)->sin_addr; n = 4; }
    else if (m->sa_family == AF_INET6) { b = (const uint8_t*)&((const struct sockaddr_in6*)(const void*)m)->sin6_addr; n = 16; }
    else return 0;
    unsigned p = 0;
    for (size_t i = 0; i < n; i++) for (int k = 7; k >= 0; k--) { if (b[i] & (1u << k)) p++; else return p; }
    return p;
}

/* Every IPv4 and IPv6 address of the host's interfaces (family 0: both). Returns the count. */
static int rt_if_addrs(int family, RtIfAddr **out) {
    *out = NULL;
    struct ifaddrs *ifa = NULL;
    if (getifaddrs(&ifa) != 0) return -1;
    int cap = 16, n = 0;
    RtIfAddr *v = (RtIfAddr*)calloc((size_t)cap, sizeof(RtIfAddr));
    for (struct ifaddrs *a = ifa; a && v; a = a->ifa_next) {
        if (!a->ifa_addr || (a->ifa_addr->sa_family != AF_INET && a->ifa_addr->sa_family != AF_INET6)) continue;
        if (family && a->ifa_addr->sa_family != family) continue;
        unsigned idx = if_nametoindex(a->ifa_name);
        if (!idx) continue;
        if (n == cap) {
            RtIfAddr *nv = (RtIfAddr*)realloc(v, sizeof(RtIfAddr) * (size_t)cap * 2);
            if (!nv) break;
            v = nv; cap *= 2;
        }
        RtIfAddr *e = &v[n++];
        memset(e, 0, sizeof(*e));
        e->index = idx;
        e->family = a->ifa_addr->sa_family;
        memcpy(&e->addr, a->ifa_addr, a->ifa_addr->sa_family == AF_INET ? sizeof(struct sockaddr_in) : sizeof(struct sockaddr_in6));
        e->prefix = rt_mask_prefix(a->ifa_netmask);
    }
    freeifaddrs(ifa);
    if (!v) { errno = ENOMEM; return -1; }
    *out = v;
    return n;
}

/* A host IPv4 or IPv6 address as a Windows SOCKADDR_INET (28 bytes). */
static void rt_sockaddr_inet(const struct sockaddr_storage *a, uint8_t out[28]) {
    memset(out, 0, 28);
    int32_t len = 28;
    rt_sa_to_win((const struct sockaddr*)(const void*)a, out, &len);
}

static int rt_win_af(int32_t fam) { return fam == 0 ? 0 : fam == 2 ? AF_INET : fam == 23 ? AF_INET6 : -1; }

/* /etc/resolv.conf's name servers, the host's resolver configuration on Linux and macOS. */
static int rt_dns_servers(struct sockaddr_storage *out, int max) {
    FILE *f = fopen("/etc/resolv.conf", "r");
    if (!f) return 0;
    char line[256];
    int n = 0;
    while (n < max && fgets(line, sizeof(line), f)) {
        char addr[128];
        if (sscanf(line, " nameserver %127s", addr) != 1) continue;
        memset(&out[n], 0, sizeof(out[n]));
        struct sockaddr_in *s4 = (struct sockaddr_in*)(void*)&out[n];
        struct sockaddr_in6 *s6 = (struct sockaddr_in6*)(void*)&out[n];
        char *pct = strchr(addr, '%');
        if (pct) *pct = 0;
        if (inet_pton(AF_INET, addr, &s4->sin_addr) == 1) { s4->sin_family = AF_INET; n++; }
        else if (inet_pton(AF_INET6, addr, &s6->sin6_addr) == 1) { s6->sin6_family = AF_INET6; n++; }
    }
    fclose(f);
    return n;
}

/* IP_ADAPTER_ADDRESSES_LH and the lists hanging off it, x64 layout. */
#define RT_GAA_SIZE 448u
#define RT_GAA_UNICAST_SIZE 64u
#define RT_GAA_ADDR_SIZE 32u   /* anycast, multicast, DNS server and gateway entries */
#define RT_GAA_PREFIX_SIZE 40u

/* A bump allocator over the caller's buffer that counts what it would need. */
typedef struct { uint8_t *buf; size_t cap, used; } RtBump;
static uint8_t *rt_bump(RtBump *b, size_t n, size_t align) {
    size_t at = (b->used + align - 1) & ~(align - 1);
    b->used = at + n;
    if (!b->buf || b->used > b->cap) return NULL;
    memset(b->buf + at, 0, n);
    return b->buf + at;
}
static uint64_t rt_bump_wstr(RtBump *b, const char *s) {
    size_t n = strlen(s);
    uint16_t *w = (uint16_t*)(void*)rt_bump(b, (n + 1) * 2, 2);
    if (!w) return 0;
    for (size_t i = 0; i <= n; i++) w[i] = (uint8_t)s[i];
    return (uint64_t)(uintptr_t)w;
}
static uint64_t rt_bump_sockaddr(RtBump *b, const struct sockaddr_storage *a, uint32_t *len) {
    *len = a->ss_family == AF_INET ? 16u : 28u;
    uint8_t *p = rt_bump(b, 28, 8);
    if (!p) return 0;
    int32_t l = 28;
    rt_sa_to_win((const struct sockaddr*)(const void*)a, p, &l);
    return (uint64_t)(uintptr_t)p;
}
static void rt_put64(uint8_t *p, size_t off, uint64_t v) { if (p) memcpy(p + off, &v, 8); }
static void rt_put32(uint8_t *p, size_t off, uint32_t v) { if (p) memcpy(p + off, &v, 4); }

/* GetAdaptersAddresses(Family, Flags, Reserved, AdapterAddresses, SizePointer): one entry per
   host interface with its unicast addresses (and their prefixes with GAA_FLAG_INCLUDE_PREFIX)
   and the resolver's name servers; ERROR_BUFFER_OVERFLOW with the size needed when the buffer
   is too small, ERROR_NO_DATA when no interface has an address of the family.
   shortcut: anycast and multicast lists, gateways (GAA_FLAG_INCLUDE_GATEWAYS) and WINS servers
   are empty, link speeds are zero, and every interface but loopback lists the same name
   servers; read the routing table and the per-service DNS configuration if an app needs them. */
static uint32_t rt_win_get_adapters_addresses(int32_t wfam, uint32_t flags, uint8_t *buf, uint32_t *size) {
    int fam = rt_win_af(wfam);
    if (!size || fam < 0) return 87u;
    RtIface *ifs = NULL;
    int nif = rt_ifaces(&ifs);
    if (nif < 0) return 8u;
    RtIfAddr *addrs = NULL;
    int naddr = rt_if_addrs(fam, &addrs);
    if (naddr < 0) { free(ifs); return 8u; }
    struct sockaddr_storage dns[8];
    int ndns = (flags & 0x8u) ? 0 : rt_dns_servers(dns, 8);
    RtBump b = { buf, buf ? *size : 0, 0 };
    uint8_t *prev = NULL;
    int listed = 0;
    for (int i = 0; i < nif; i++) {
        const RtIface *f = &ifs[i];
        int count = 0;
        bool has4 = false, has6 = false;
        for (int k = 0; k < naddr; k++) if (addrs[k].index == f->index) { count++; if (addrs[k].family == AF_INET) has4 = true; else has6 = true; }
        if (!count && !(flags & 0x100u)) continue; /* GAA_FLAG_INCLUDE_ALL_INTERFACES */
        uint8_t *e = rt_bump(&b, RT_GAA_SIZE, 8);
        listed++;
        if (prev) rt_put64(prev, 8, (uint64_t)(uintptr_t)e);
        prev = e;
        bool loop = (f->flags & IFF_LOOPBACK) != 0;
        rt_put32(e, 0, RT_GAA_SIZE);
        rt_put32(e, 4, has4 ? f->index : 0);
        char *an = (char*)rt_bump(&b, strlen(f->name) + 1, 1);
        if (an) strcpy(an, f->name);
        rt_put64(e, 16, (uint64_t)(uintptr_t)an);
        if (!(flags & 0x1u)) { /* not GAA_FLAG_SKIP_UNICAST */
            uint8_t *uprev = NULL;
            for (int k = 0; k < naddr; k++) {
                if (addrs[k].index != f->index) continue;
                uint8_t *u = rt_bump(&b, RT_GAA_UNICAST_SIZE, 8);
                uint32_t sl = 0;
                uint64_t sa = rt_bump_sockaddr(&b, &addrs[k].addr, &sl);
                if (uprev) rt_put64(uprev, 8, (uint64_t)(uintptr_t)u); else rt_put64(e, 24, (uint64_t)(uintptr_t)u);
                uprev = u;
                rt_put32(u, 0, RT_GAA_UNICAST_SIZE);
                rt_put32(u, 4, loop ? 0u : 1u);          /* IP_ADAPTER_ADDRESS_DNS_ELIGIBLE */
                rt_put64(u, 16, sa);
                rt_put32(u, 24, sl);
                rt_put32(u, 32, 1u);                     /* IpPrefixOriginManual */
                rt_put32(u, 36, 1u);                     /* IpSuffixOriginManual */
                rt_put32(u, 40, 4u);                     /* IpDadStatePreferred */
                rt_put32(u, 44, 0xFFFFFFFFu);            /* lifetimes: infinite */
                rt_put32(u, 48, 0xFFFFFFFFu);
                rt_put32(u, 52, 0xFFFFFFFFu);
                if (u) u[56] = (uint8_t)addrs[k].prefix;
            }
        }
        if (!loop && ndns) {
            uint8_t *dprev = NULL;
            for (int k = 0; k < ndns; k++) {
                if (fam && dns[k].ss_family != fam) continue;
                uint8_t *d = rt_bump(&b, RT_GAA_ADDR_SIZE, 8);
                uint32_t sl = 0;
                uint64_t sa = rt_bump_sockaddr(&b, &dns[k], &sl);
                if (dprev) rt_put64(dprev, 8, (uint64_t)(uintptr_t)d); else rt_put64(e, 48, (uint64_t)(uintptr_t)d);
                dprev = d;
                rt_put32(d, 0, RT_GAA_ADDR_SIZE);
                rt_put64(d, 16, sa);
                rt_put32(d, 24, sl);
            }
        }
        rt_put64(e, 56, rt_bump_wstr(&b, ""));                 /* DnsSuffix */
        rt_put64(e, 64, rt_bump_wstr(&b, f->name));            /* Description */
        rt_put64(e, 72, (flags & 0x20u) ? 0 : rt_bump_wstr(&b, f->name)); /* FriendlyName */
        if (e) { memcpy(e + 80, f->mac, f->mac_len > 8 ? 8 : f->mac_len); }
        rt_put32(e, 88, f->mac_len > 8 ? 8 : f->mac_len);
        rt_put32(e, 92, (loop ? 0u : 1u) | (has4 ? 0x80u : 0u) | (has6 ? 0x100u : 0u)); /* DDNS, IPV4/IPV6_ENABLED */
        uint32_t mtu = 0;
        int s = socket(AF_INET, SOCK_DGRAM, 0);
        if (s >= 0) {
            struct ifreq ifr;
            memset(&ifr, 0, sizeof(ifr));
            snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", f->name);
            if (ioctl(s, SIOCGIFMTU, &ifr) == 0) mtu = (uint32_t)ifr.ifr_mtu;
            close(s);
        }
        rt_put32(e, 96, mtu);
        rt_put32(e, 100, loop ? RT_IF_TYPE_LOOPBACK : RT_IF_TYPE_ETHERNET);
        rt_put32(e, 104, ((f->flags & IFF_UP) && (f->flags & IFF_RUNNING)) ? 1u : 2u); /* IfOperStatusUp/Down */
        rt_put32(e, 108, has6 ? f->index : 0);
        for (int z = 0; z < 16; z++) rt_put32(e, 112 + 4 * (size_t)z, z == 1 || z == 2 ? f->index : 0); /* link and subnet zones */
        if (flags & 0x10u) { /* GAA_FLAG_INCLUDE_PREFIX: the on-link prefix of each address */
            uint8_t *pprev = NULL;
            for (int k = 0; k < naddr; k++) {
                if (addrs[k].index != f->index) continue;
                struct sockaddr_storage net = addrs[k].addr;
                uint8_t *ab = net.ss_family == AF_INET ? (uint8_t*)&((struct sockaddr_in*)(void*)&net)->sin_addr
                                                       : (uint8_t*)&((struct sockaddr_in6*)(void*)&net)->sin6_addr;
                size_t nb = net.ss_family == AF_INET ? 4 : 16;
                for (size_t bit = addrs[k].prefix; bit < nb * 8; bit++) ab[bit / 8] &= (uint8_t)~(0x80u >> (bit % 8));
                if (net.ss_family == AF_INET6) ((struct sockaddr_in6*)(void*)&net)->sin6_scope_id = 0;
                uint8_t *p = rt_bump(&b, RT_GAA_PREFIX_SIZE, 8);
                uint32_t sl = 0;
                uint64_t sa = rt_bump_sockaddr(&b, &net, &sl);
                if (pprev) rt_put64(pprev, 8, (uint64_t)(uintptr_t)p); else rt_put64(e, 176, (uint64_t)(uintptr_t)p);
                pprev = p;
                rt_put32(p, 0, RT_GAA_PREFIX_SIZE);
                rt_put64(p, 16, sa);
                rt_put32(p, 24, sl);
                rt_put32(p, 32, addrs[k].prefix);
            }
        }
        rt_put32(e, 216, loop ? 75u : 25u);          /* Ipv4Metric */
        rt_put32(e, 220, loop ? 75u : 25u);          /* Ipv6Metric */
        rt_put64(e, 224, rt_iface_luid(f));
        rt_put32(e, 248, 1u);                        /* CompartmentId */
        rt_put32(e, 268, 1u);                        /* NET_IF_CONNECTION_DEDICATED */
    }
    free(ifs);
    free(addrs);
    if (!listed) return 232u; /* ERROR_NO_DATA */
    if (!buf || b.used > *size) { *size = (uint32_t)b.used; return 111u; } /* ERROR_BUFFER_OVERFLOW */
    return 0;
}

/* MIB_UNICASTIPADDRESS_ROW (80 bytes): Address 0 (SOCKADDR_INET), InterfaceLuid 32,
   InterfaceIndex 40, PrefixOrigin 44, SuffixOrigin 48, ValidLifetime 52, PreferredLifetime 56,
   OnLinkPrefixLength 60, SkipAsSource 61, DadState 64, ScopeId 68, CreationTimeStamp 72. The
   table is NumEntries then the rows from offset 8. */
#define RT_UNIROW_SIZE 80u
static void rt_unirow_fill(uint8_t *r, const RtIfAddr *a) {
    memset(r, 0, RT_UNIROW_SIZE);
    rt_sockaddr_inet(&a->addr, r);
    RtIface f;
    uint64_t luid = rt_iface_find(NULL, a->index, NULL, &f) ? rt_iface_luid(&f) : 0;
    memcpy(r + 32, &luid, 8);
    rt_put32(r, 40, a->index);
    rt_put32(r, 44, 1u); rt_put32(r, 48, 1u);    /* manual prefix and suffix */
    rt_put32(r, 52, 0xFFFFFFFFu); rt_put32(r, 56, 0xFFFFFFFFu);
    r[60] = (uint8_t)a->prefix;
    rt_put32(r, 64, 4u);                         /* IpDadStatePreferred */
    uint32_t scope = a->family == AF_INET6 ? ((const struct sockaddr_in6*)(const void*)&a->addr)->sin6_scope_id : 0;
    rt_put32(r, 68, scope);
}

/* GetUnicastIpAddressTable(Family, Table): ERROR_NOT_FOUND when there is no address. */
static uint32_t rt_win_get_unicast_table(int32_t wfam, uint8_t *slot) {
    int fam = rt_win_af(wfam);
    if (!slot || fam < 0) return 87u;
    memset(slot, 0, 8);
    RtIfAddr *v = NULL;
    int n = rt_if_addrs(fam, &v);
    if (n < 0) return 8u;
    if (n == 0) { free(v); return 1168u; }
    uint8_t *t = (uint8_t*)calloc(1, 8u + (size_t)RT_UNIROW_SIZE * (size_t)n);
    if (!t) { free(v); return 8u; }
    uint32_t count = (uint32_t)n;
    memcpy(t, &count, 4);
    for (int i = 0; i < n; i++) rt_unirow_fill(t + 8 + (size_t)RT_UNIROW_SIZE * (size_t)i, &v[i]);
    free(v);
    uint64_t p = (uint64_t)(uintptr_t)t;
    memcpy(slot, &p, 8);
    return 0;
}

/* GetBestRoute2(InterfaceLuid, InterfaceIndex, SourceAddress, DestinationAddress,
   AddressSortOptions, BestRoute, BestSourceAddress): the host picks the source address the way
   it would for a datagram socket connected to the destination, and that address's interface
   carries the route. An interface (by LUID, or by index when the LUID is NULL) or a source
   address limits the route to that interface or address; when none fits, or the destination
   is unreachable, the result is ERROR_NOT_FOUND.
   shortcut: the route is reported as a host route to the destination with no next hop and
   metric 0; read the routing table for the real prefix and gateway if an app needs them. */
static bool rt_same_ip(const struct sockaddr_storage *a, const struct sockaddr_storage *b) {
    if (a->ss_family != b->ss_family) return false;
    if (a->ss_family == AF_INET)
        return memcmp(&((const struct sockaddr_in*)(const void*)a)->sin_addr, &((const struct sockaddr_in*)(const void*)b)->sin_addr, 4) == 0;
    return memcmp(&((const struct sockaddr_in6*)(const void*)a)->sin6_addr, &((const struct sockaddr_in6*)(const void*)b)->sin6_addr, 16) == 0;
}
static bool rt_ip_unspecified(const struct sockaddr_storage *a) {
    static const uint8_t zero[16];
    if (a->ss_family == AF_INET) return ((const struct sockaddr_in*)(const void*)a)->sin_addr.s_addr == 0;
    return memcmp(&((const struct sockaddr_in6*)(const void*)a)->sin6_addr, zero, 16) == 0;
}
static uint32_t rt_win_get_best_route2(const uint64_t *want_luid, uint32_t want_index, const uint8_t *want_src,
                                       const uint8_t *dst, uint8_t *route, uint8_t *best_src) {
    if (!dst || !route || !best_src) return 87u;
    struct sockaddr_storage hd;
    socklen_t hl = rt_sa_from_win(dst, 28, &hd);
    if (!hl || (hd.ss_family != AF_INET && hd.ss_family != AF_INET6)) return 87u;
    unsigned want_if = 0;
    if (want_luid && *want_luid) {
        RtIface wf;
        if (!rt_iface_find(want_luid, 0, NULL, &wf)) return 1168u;
        want_if = wf.index;
    } else if (want_index) {
        RtIface wf;
        if (!rt_iface_find(NULL, want_index, NULL, &wf)) return 1168u;
        want_if = want_index;
    }
    struct sockaddr_storage bind_to;
    bool do_bind = false;
    memset(&bind_to, 0, sizeof(bind_to));
    if (want_src) {
        if (!rt_sa_from_win(want_src, 28, &bind_to) || bind_to.ss_family != hd.ss_family) return 87u;
        do_bind = !rt_ip_unspecified(&bind_to);
    }
    RtIfAddr *v = NULL;
    int n = rt_if_addrs(hd.ss_family, &v);
    if (n < 0) return 8u;
    if (do_bind) {
        /* The source must be an address of this host (on the requested interface, if any). */
        bool mine = false;
        for (int i = 0; i < n; i++) if (rt_same_ip(&v[i].addr, &bind_to) && (!want_if || v[i].index == want_if)) mine = true;
        if (!mine) { free(v); return 1168u; }
    } else if (want_if) {
        /* Send from an address of the requested interface. */
        for (int i = 0; i < n && !do_bind; i++) {
            if (v[i].index != want_if) continue;
            bind_to = v[i].addr;
            do_bind = true;
        }
        if (!do_bind) { free(v); return 1168u; }
    }
    if (hd.ss_family == AF_INET) ((struct sockaddr_in*)(void*)&hd)->sin_port = htons(9);
    else ((struct sockaddr_in6*)(void*)&hd)->sin6_port = htons(9);
    if (do_bind) {
        if (bind_to.ss_family == AF_INET) ((struct sockaddr_in*)(void*)&bind_to)->sin_port = 0;
        else ((struct sockaddr_in6*)(void*)&bind_to)->sin6_port = 0;
    }
    int s = socket(hd.ss_family, SOCK_DGRAM, 0);
    if (s < 0) { free(v); return 8u; }
    struct sockaddr_storage src;
    socklen_t sl = sizeof(src);
    socklen_t bl = bind_to.ss_family == AF_INET ? sizeof(struct sockaddr_in) : sizeof(struct sockaddr_in6);
#ifdef __APPLE__
    if (do_bind) ((struct sockaddr*)&bind_to)->sa_len = (uint8_t)bl;
#endif
    bool ok = (!do_bind || bind(s, (struct sockaddr*)&bind_to, bl) == 0) &&
              connect(s, (struct sockaddr*)&hd, hl) == 0 && getsockname(s, (struct sockaddr*)&src, &sl) == 0;
    close(s);
    if (!ok) { free(v); return 1168u; }
    unsigned index = 0;
    for (int i = 0; i < n && !index; i++) if (rt_same_ip(&v[i].addr, &src) && (!want_if || v[i].index == want_if)) index = v[i].index;
    free(v);
    if (!index) return 1168u;
    RtIface f;
    uint64_t luid = rt_iface_find(NULL, index, NULL, &f) ? rt_iface_luid(&f) : 0;
    memset(route, 0, 104);
    memcpy(route, &luid, 8);
    rt_put32(route, 8, index);
    if (hd.ss_family == AF_INET) ((struct sockaddr_in*)(void*)&hd)->sin_port = 0;
    else ((struct sockaddr_in6*)(void*)&hd)->sin6_port = 0;
    rt_sockaddr_inet(&hd, route + 12);                 /* DestinationPrefix.Prefix */
    route[40] = hd.ss_family == AF_INET ? 32u : 128u;  /* DestinationPrefix.PrefixLength */
    uint16_t nh_fam = hd.ss_family == AF_INET ? 2u : 23u;
    memcpy(route + 44, &nh_fam, 2);                    /* NextHop: unspecified (on link) */
    rt_put32(route, 76, 0xFFFFFFFFu); rt_put32(route, 80, 0xFFFFFFFFu);
    rt_put32(route, 88, 2u);                           /* MIB_IPPROTO_LOCAL */
    route[95] = 1;                                     /* Immortal */
    if (hd.ss_family == AF_INET) ((struct sockaddr_in*)(void*)&src)->sin_port = 0;
    else ((struct sockaddr_in6*)(void*)&src)->sin6_port = 0;
    rt_sockaddr_inet(&src, best_src);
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
