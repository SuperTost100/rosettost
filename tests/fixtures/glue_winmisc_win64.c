/* The kernel32, advapi32, iphlpapi and dnsapi calls ImageMagick and aria2 import beyond the
   core families: adapters and addresses, best routes, DNS queries, the processor topology, the
   legacy thread pool, the event log, CreateFile2 and friends. Prints "ok <check>" per check. */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windns.h>
#include "glue_common.h"

static volatile LONG g_work_ran;
static DWORD WINAPI work_item(void *ctx) { InterlockedExchange(&g_work_ran, (LONG)(ULONG_PTR)ctx); return 0; }

static volatile LONG g_wait_calls, g_wait_timeouts;
static void CALLBACK wait_cb(void *ctx, BOOLEAN timed_out) {
    (void)ctx;
    if (timed_out) InterlockedIncrement(&g_wait_timeouts); else InterlockedIncrement(&g_wait_calls);
}
static volatile LONG g_route_initial;
static void WINAPI route_cb(void *ctx, MIB_IPFORWARD_ROW2 *row, MIB_NOTIFICATION_TYPE type) {
    if (ctx == (void*)0x55 && row == NULL && type == MibInitialNotification) InterlockedIncrement(&g_route_initial);
}

static int sleep_until(volatile LONG *v, LONG want) {
    for (int i = 0; i < 400; i++) { if (*v >= want) return 1; Sleep(10); }
    return 0;
}

static void network_checks(void) {
    ULONG size = 0;
    check("adapters_size_query", GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_PREFIX, NULL, NULL, &size) == ERROR_BUFFER_OVERFLOW && size >= sizeof(IP_ADAPTER_ADDRESSES));
    IP_ADAPTER_ADDRESSES *aa = (IP_ADAPTER_ADDRESSES*)HeapAlloc(GetProcessHeap(), 0, size);
    ULONG r = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_PREFIX, NULL, aa, &size);
    check_num("adapters", r == NO_ERROR, r);
    int loop = 0, loop_v4 = 0, lengths_ok = 1;
    for (IP_ADAPTER_ADDRESSES *a = r == NO_ERROR ? aa : NULL; a; a = a->Next) {
        if (a->Length != sizeof(IP_ADAPTER_ADDRESSES) || !a->AdapterName || !a->FriendlyName) lengths_ok = 0;
        if (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) {
            loop = 1;
            for (IP_ADAPTER_UNICAST_ADDRESS *u = a->FirstUnicastAddress; u; u = u->Next) {
                if (u->Length < sizeof(IP_ADAPTER_UNICAST_ADDRESS_LH) || !u->Address.lpSockaddr) lengths_ok = 0;
                if (u->Address.lpSockaddr && u->Address.lpSockaddr->sa_family == AF_INET) {
                    SOCKADDR_IN *s4 = (SOCKADDR_IN*)u->Address.lpSockaddr;
                    if (s4->sin_addr.S_un.S_un_b.s_b1 == 127 && u->OnLinkPrefixLength == 8 && u->Address.iSockaddrLength == 16 &&
                        a->FirstPrefix && a->FirstPrefix->PrefixLength == 8 && a->Luid.Info.IfType == IF_TYPE_SOFTWARE_LOOPBACK &&
                        (a->Flags & IP_ADAPTER_IPV4_ENABLED) && a->IfIndex != 0 && a->OperStatus == IfOperStatusUp) loop_v4 = 1;
                }
            }
        }
    }
    check("adapters_layout", lengths_ok);
    check("adapters_loopback", loop && loop_v4);
    ULONG small = 8;
    check("adapters_too_small", GetAdaptersAddresses(AF_INET, 0, NULL, aa, &small) == ERROR_BUFFER_OVERFLOW && small > 8);
    check("adapters_bad_family", GetAdaptersAddresses(99, 0, NULL, aa, &size) == ERROR_INVALID_PARAMETER);
    HeapFree(GetProcessHeap(), 0, aa);

    MIB_UNICASTIPADDRESS_TABLE *t = NULL;
    r = GetUnicastIpAddressTable(AF_INET, &t);
    int found = 0;
    for (ULONG i = 0; r == NO_ERROR && i < t->NumEntries; i++) {
        MIB_UNICASTIPADDRESS_ROW *row = &t->Table[i];
        if (row->Address.si_family == AF_INET && row->Address.Ipv4.sin_addr.S_un.S_un_b.s_b1 == 127 && row->OnLinkPrefixLength == 8 &&
            row->InterfaceIndex != 0 && row->InterfaceLuid.Info.IfType == IF_TYPE_SOFTWARE_LOOPBACK && row->DadState == IpDadStatePreferred) found = 1;
    }
    check_num("unicast_table", r == NO_ERROR && found, r);
    if (t) FreeMibTable(t);

    SOCKADDR_INET dst, src;
    zero(&dst, sizeof(dst));
    dst.Ipv4.sin_family = AF_INET;
    dst.Ipv4.sin_addr.S_un.S_addr = 0x0100007F; /* 127.0.0.1 */
    MIB_IPFORWARD_ROW2 route;
    r = GetBestRoute2(NULL, 0, NULL, &dst, 0, &route, &src);
    check_num("best_route_loopback", r == NO_ERROR && src.si_family == AF_INET && src.Ipv4.sin_addr.S_un.S_un_b.s_b1 == 127 &&
              route.InterfaceIndex != 0 && route.DestinationPrefix.PrefixLength == 32, r);
    /* The interface and source constraints: the loopback interface and address work, an
       interface that doesn't exist or a source address of no interface finds no route. */
    NET_IFINDEX loop_index = route.InterfaceIndex;
    r = GetBestRoute2(NULL, loop_index, NULL, &dst, 0, &route, &src);
    check_num("best_route_on_interface", r == NO_ERROR && route.InterfaceIndex == loop_index, r);
    r = GetBestRoute2(&route.InterfaceLuid, 0, NULL, &dst, 0, &route, &src);
    check_num("best_route_on_luid", r == NO_ERROR && route.InterfaceIndex == loop_index, r);
    r = GetBestRoute2(NULL, 999999, NULL, &dst, 0, &route, &src);
    check_num("best_route_no_such_interface", r == ERROR_NOT_FOUND, r);
    SOCKADDR_INET bad_src = dst;
    bad_src.Ipv4.sin_addr.S_un.S_addr = 0x010200C0; /* 192.0.2.1, TEST-NET-1 */
    r = GetBestRoute2(NULL, 0, &bad_src, &dst, 0, &route, &src);
    check_num("best_route_foreign_source", r == ERROR_NOT_FOUND, r);
    SOCKADDR_INET good_src = dst;
    r = GetBestRoute2(NULL, 0, &good_src, &dst, 0, &route, &src);
    check_num("best_route_with_source", r == NO_ERROR && src.Ipv4.sin_addr.S_un.S_addr == 0x0100007F, r);

    HANDLE nh = NULL;
    r = NotifyRouteChange2(AF_UNSPEC, route_cb, (void*)0x55, TRUE, &nh);
    check("route_notify_initial", r == NO_ERROR && sleep_until(&g_route_initial, 1));
    check("route_notify_cancel", CancelMibChangeNotify2(nh) == NO_ERROR);
    MIB_IPFORWARD_TABLE2 *ft = (MIB_IPFORWARD_TABLE2*)1;
    check("forward_table_not_supported", GetIpForwardTable2(AF_INET, &ft) == ERROR_NOT_SUPPORTED && ft == NULL);

    DNS_RECORDA *rec = NULL;
    DNS_STATUS ds = DnsQuery_A("localhost", DNS_TYPE_A, DNS_QUERY_STANDARD, NULL, (PDNS_RECORD*)&rec, NULL);
    check_num("dns_localhost", ds == 0 && rec && rec->wType == DNS_TYPE_A && rec->wDataLength == 4 &&
              ((BYTE*)&rec->Data.A.IpAddress)[0] == 127 && seq(rec->pName, "localhost"), (unsigned)ds);
    if (rec) DnsFree(rec, DnsFreeRecordList);
    rec = NULL;
    ds = DnsQuery_A("no-such-host.invalid", DNS_TYPE_A, DNS_QUERY_STANDARD, NULL, (PDNS_RECORD*)&rec, NULL);
    check_num("dns_name_error", ds == DNS_ERROR_RCODE_NAME_ERROR || ds == DNS_INFO_NO_RECORDS || ds == DNS_ERROR_RCODE_SERVER_FAILURE, (unsigned)ds);
    check("dns_mx_not_supported", DnsQuery_A("localhost", DNS_TYPE_MX, DNS_QUERY_STANDARD, NULL, (PDNS_RECORD*)&rec, NULL) == ERROR_NOT_SUPPORTED);
    /* getaddrinfo always reads the hosts file, so a query that must skip it can't be answered. */
    rec = NULL;
    check("dns_no_hosts_file_not_supported", DnsQuery_A("localhost", DNS_TYPE_A, DNS_QUERY_NO_HOSTS_FILE, NULL, (PDNS_RECORD*)&rec, NULL) == ERROR_NOT_SUPPORTED && rec == NULL);
    ds = DnsQuery_A("localhost", DNS_TYPE_A, DNS_QUERY_BYPASS_CACHE | DNS_QUERY_TREAT_AS_FQDN, NULL, (PDNS_RECORD*)&rec, NULL);
    check_num("dns_harmless_options", ds == 0 && rec, (unsigned)ds);
    if (rec) DnsFree(rec, DnsFreeRecordList);
}

static void topology_checks(void) {
    DWORD len = 0;
    check("lpi_size_query", !GetLogicalProcessorInformationEx(RelationAll, NULL, &len) && GetLastError() == ERROR_INSUFFICIENT_BUFFER && len > 0);
    BYTE *buf = (BYTE*)HeapAlloc(GetProcessHeap(), 0, len);
    int ok = GetLogicalProcessorInformationEx(RelationAll, (SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*)buf, &len);
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    /* The glue describes one processor group, so at most 64 processors. */
    DWORD in_group = si.dwNumberOfProcessors > 64 ? 64 : si.dwNumberOfProcessors;
    DWORD cores = 0, logical = 0, groups = 0, sizes_ok = 1, caches = 0;
    for (DWORD off = 0; ok && off < len; ) {
        SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *e = (SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*)(buf + off);
        if (e->Size == 0 || off + e->Size > len) { sizes_ok = 0; break; }
        if (e->Relationship == RelationProcessorCore) {
            cores++;
            for (KAFFINITY m = e->Processor.GroupMask[0].Mask; m; m &= m - 1) logical++;
            if (e->Processor.GroupCount != 1) sizes_ok = 0;
        } else if (e->Relationship == RelationGroup) {
            groups++;
            if (e->Group.ActiveGroupCount != 1 || e->Group.GroupInfo[0].ActiveProcessorCount != in_group) sizes_ok = 0;
        } else if (e->Relationship == RelationCache) {
            caches++;
        }
        off += e->Size;
    }
    check("lpi_records", ok && sizes_ok && groups == 1);
    check_num("lpi_logical_matches_system_info", cores >= 1 && logical == in_group, logical);
    len = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, NULL, &len);
    check("lpi_cores_only", len == cores * 48);
    check("lpi_bad_relation", !GetLogicalProcessorInformationEx((LOGICAL_PROCESSOR_RELATIONSHIP)42, (SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*)buf, &len) && GetLastError() == ERROR_INVALID_PARAMETER);
    (void)caches;
    HeapFree(GetProcessHeap(), 0, buf);
}

static void pool_checks(void) {
    check("queue_user_work_item", QueueUserWorkItem(work_item, (void*)7, WT_EXECUTEDEFAULT) && sleep_until(&g_work_ran, 7));
    HANDLE ev = CreateEventA(NULL, FALSE, FALSE, NULL);
    HANDLE wh = NULL;
    check("register_wait", RegisterWaitForSingleObject(&wh, ev, wait_cb, NULL, INFINITE, WT_EXECUTEDEFAULT));
    SetEvent(ev);
    check("wait_callback", sleep_until(&g_wait_calls, 1));
    SetEvent(ev);
    check("wait_callback_again", sleep_until(&g_wait_calls, 2));
    check("unregister_wait", UnregisterWait(wh));
    SetEvent(ev);
    Sleep(50);
    check("no_callback_after_unregister", g_wait_calls == 2);
    HANDLE wh2 = NULL;
    ResetEvent(ev); /* the SetEvent above may still be pending: reset before the next wait */
    check("register_wait_timeout_once", RegisterWaitForSingleObject(&wh2, ev, wait_cb, NULL, 20, WT_EXECUTEONLYONCE));
    check("wait_timed_out", sleep_until(&g_wait_timeouts, 1));
    Sleep(100);
    check("execute_only_once", g_wait_timeouts == 1);
    UnregisterWait(wh2);
    CloseHandle(ev);
    HANDLE wh3 = (HANDLE)1;
    check("register_wait_null_handle", !RegisterWaitForSingleObject(&wh3, NULL, wait_cb, NULL, INFINITE, WT_EXECUTEDEFAULT) && GetLastError() == ERROR_INVALID_HANDLE);
    check("register_wait_closed_handle", !RegisterWaitForSingleObject(&wh3, ev, wait_cb, NULL, INFINITE, WT_EXECUTEDEFAULT) && GetLastError() == ERROR_INVALID_HANDLE);
}

static void misc_checks(void) {
    HANDLE es = RegisterEventSourceA(NULL, "rosettost-fixture");
    const char *strs[2] = { "hello", "event log" };
    check("event_source", es != NULL);
    check("report_event", ReportEventA(es, EVENTLOG_INFORMATION_TYPE, 0, 1000, NULL, 2, 0, strs, NULL));
    check("deregister_event_source", DeregisterEventSource(es));
    check("remote_event_source_fails", RegisterEventSourceA("\\\\elsewhere", "x") == NULL && GetLastError() == RPC_S_SERVER_UNAVAILABLE);

    HMODULE self = NULL, by_addr = NULL;
    check("module_handle_ex_a", GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, NULL, &self) && self == GetModuleHandleW(NULL));
    check("module_handle_ex_a_kernel32", GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, "kernel32.dll", &by_addr) && by_addr != NULL);

    check("create_directory_ex_needs_template", !CreateDirectoryExW(L"no_such_template", L"winmisc_dir", NULL) && GetLastError() == ERROR_PATH_NOT_FOUND);
    CreateDirectoryW(L"winmisc_tpl", NULL);
    check("create_directory_ex", CreateDirectoryExW(L"winmisc_tpl", L"winmisc_dir", NULL) &&
          (GetFileAttributesW(L"winmisc_dir") & FILE_ATTRIBUTE_DIRECTORY));
    RemoveDirectoryW(L"winmisc_dir");
    RemoveDirectoryW(L"winmisc_tpl");

    CREATEFILE2_EXTENDED_PARAMETERS ep;
    zero(&ep, sizeof(ep));
    ep.dwSize = sizeof(ep);
    ep.dwFileAttributes = FILE_ATTRIBUTE_NORMAL;
    HANDLE f = CreateFile2(L"winmisc_cf2.txt", GENERIC_READ | GENERIC_WRITE, 0, CREATE_ALWAYS, &ep);
    DWORD w = 0;
    check("create_file2", f != INVALID_HANDLE_VALUE && WriteFile(f, "abc", 3, &w, NULL) && w == 3);
    check("set_file_valid_data_privilege", !SetFileValidData(f, 3) && GetLastError() == ERROR_PRIVILEGE_NOT_HELD);
    CloseHandle(f);
    DWORD hflags = 1;
    check("create_file2_no_params", (f = CreateFile2(L"winmisc_cf2.txt", GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, NULL)) != INVALID_HANDLE_VALUE &&
          GetHandleInformation(f, &hflags) && !(hflags & HANDLE_FLAG_INHERIT));
    CloseHandle(f);
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    ep.lpSecurityAttributes = &sa;
    hflags = 0;
    check("create_file2_inheritable", (f = CreateFile2(L"winmisc_cf2.txt", GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, &ep)) != INVALID_HANDLE_VALUE &&
          GetHandleInformation(f, &hflags) && (hflags & HANDLE_FLAG_INHERIT));
    CloseHandle(f);
    DeleteFileW(L"winmisc_cf2.txt");

    ULONG compat = 0;
    SIZE_T ret = 0;
    check("heap_compatibility", HeapQueryInformation(GetProcessHeap(), HeapCompatibilityInformation, &compat, sizeof(compat), &ret) && compat == 2 && ret == 4);

    SECURITY_DESCRIPTOR sd;
    InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION);
    BYTE sid[SECURITY_MAX_SID_SIZE];
    DWORD sl = sizeof(sid);
    CreateWellKnownSid(WinBuiltinUsersSid, NULL, sid, &sl);
    SetSecurityDescriptorGroup(&sd, sid, TRUE);
    PSID g = NULL;
    BOOL defaulted = FALSE;
    check("sd_group", GetSecurityDescriptorGroup(&sd, &g, &defaulted) && g == (PSID)sid && defaulted);

    HKEY k;
    RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\RosettostWinmisc", 0, NULL, 0, KEY_ALL_ACCESS, NULL, &k, NULL);
    RegSetValueExW(k, L"plain", 0, REG_SZ, (const BYTE*)L"Plain text", 22);
    RegSetValueExW(k, L"indirect", 0, REG_SZ, (const BYTE*)L"@shell32.dll,-1", 32);
    WCHAR out[64];
    DWORD need = 0;
    check("mui_plain", RegLoadMUIStringW(k, L"plain", out, sizeof(out), &need, 0, NULL) == ERROR_SUCCESS && wseq(out, L"Plain text") && need == 22);
    check("mui_more_data", RegLoadMUIStringW(k, L"plain", out, 4, &need, 0, NULL) == ERROR_MORE_DATA && need == 22);
    check("mui_indirect_not_found", RegLoadMUIStringW(k, L"indirect", out, sizeof(out), NULL, 0, NULL) == ERROR_FILE_NOT_FOUND);
    RegCloseKey(k);
    RegDeleteKeyW(HKEY_CURRENT_USER, L"Software\\RosettostWinmisc");
}

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    WSADATA wd;
    WSAStartup(MAKEWORD(2, 2), &wd);
    network_checks();
    topology_checks();
    pool_checks();
    misc_checks();
    finish("glue_winmisc");
}
