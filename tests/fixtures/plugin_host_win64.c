/* Loads plugin_dll_win64.c's plugin.dll at run time (it is not imported), like Python loads
   extension modules, and checks DisableThreadLibraryCalls, the interface table and the UUID
   strings Python's _socket and its other modules use. */
#define _WIN32_WINNT 0x0A00
#include <winsock2.h>
#include <ws2ipdef.h>
#include "glue_common.h"
#include <iphlpapi.h>
#include <netioapi.h>
#include <rpc.h>

static DWORD WINAPI worker(LPVOID arg) { (void)arg; return 0; }

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);

    HMODULE plugin = LoadLibraryExW(L"plugin.dll", NULL, LOAD_LIBRARY_SEARCH_DEFAULT_DIRS | LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR);
    typedef int (*AnswerFn)(int);
    typedef LONG (*CountFn)(void);
    AnswerFn answer = plugin ? (AnswerFn)GetProcAddress(plugin, "plugin_answer") : NULL;
    CountFn attaches = plugin ? (CountFn)GetProcAddress(plugin, "plugin_thread_attaches") : NULL;
    check("plugin_loads_by_name", plugin != NULL && answer && attaches);
    check("plugin_runs", answer && answer(20) == 41);
    typedef HWND (*MakeWindowFn)(HINSTANCE);
    MakeWindowFn make = plugin ? (MakeWindowFn)GetProcAddress(plugin, "plugin_make_window") : NULL;
    HWND pw = make ? make(plugin) : NULL;
    check("window_instance_is_its_module", pw && GetWindowLongPtrA(pw, GWLP_HINSTANCE) == (LONG_PTR)plugin
          && plugin != GetModuleHandleA(NULL));
    HANDLE t = CreateThread(NULL, 0, worker, NULL, 0, NULL);
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
    check_num("DisableThreadLibraryCalls_stops_thread_attach", attaches && attaches() == 0, attaches ? (unsigned long long)attaches() : 99);
    SetLastError(0);
    check("DisableThreadLibraryCalls_bad_module", !DisableThreadLibraryCalls((HMODULE)(ULONG_PTR)0x1234) && GetLastError() == ERROR_MOD_NOT_FOUND);

    /* GetIfTable2: the loopback interface, with a name GetIfTable2 and the LUID calls agree on. */
    PMIB_IF_TABLE2 table = NULL;
    check("GetIfTable2", GetIfTable2(&table) == NO_ERROR && table && table->NumEntries > 0);
    int loop_ok = 0;
    for (ULONG i = 0; table && i < table->NumEntries; i++) {
        MIB_IF_ROW2 *row = &table->Table[i];
        if (row->Type != IF_TYPE_SOFTWARE_LOOPBACK) continue;
        WCHAR name[64];
        NET_LUID luid;
        NET_IFINDEX index = 0;
        loop_ok = ConvertInterfaceLuidToNameW(&row->InterfaceLuid, name, 64) == NO_ERROR
                  && wseq(name, row->Alias)
                  && ConvertInterfaceIndexToLuid(row->InterfaceIndex, &luid) == NO_ERROR
                  && luid.Value == row->InterfaceLuid.Value
                  && ConvertInterfaceLuidToIndex(&luid, &index) == NO_ERROR && index == row->InterfaceIndex
                  && ConvertInterfaceLuidToNameW(&row->InterfaceLuid, name, 1) == ERROR_NOT_ENOUGH_MEMORY;
    }
    check("loopback_interface_and_luids", loop_ok);
    FreeMibTable(table);
    check("GetIfTable2Ex_bad_level", GetIfTable2Ex((MIB_IF_TABLE_LEVEL)7, &table) == ERROR_INVALID_PARAMETER);

    /* UUID strings. */
    UUID u;
    RPC_WSTR s = NULL;
    check("UuidFromStringW", UuidFromStringW((RPC_WSTR)L"12345678-9abc-def0-1122-334455667788", &u) == RPC_S_OK
          && u.Data1 == 0x12345678 && u.Data2 == 0x9abc && u.Data3 == 0xdef0 && u.Data4[0] == 0x11 && u.Data4[7] == 0x88);
    check("UuidToStringW", UuidToStringW(&u, &s) == RPC_S_OK && s && wseq((WCHAR *)s, L"12345678-9abc-def0-1122-334455667788"));
    check("RpcStringFreeW", RpcStringFreeW(&s) == RPC_S_OK && s == NULL);
    check("UuidFromStringW_bad", UuidFromStringW((RPC_WSTR)L"not-a-uuid", &u) == RPC_S_INVALID_STRING_UUID);
    check("UuidFromStringW_null_is_nil", UuidFromStringW(NULL, &u) == RPC_S_OK && u.Data1 == 0 && u.Data4[7] == 0);
    UUID a, b;
    check("UuidCreate_v4", UuidCreate(&a) == RPC_S_OK && UuidCreate(&b) == RPC_S_OK && (a.Data3 >> 12) == 4 && (a.Data4[0] & 0xC0) == 0x80
          && (a.Data1 != b.Data1 || a.Data2 != b.Data2));

    finish("plugin_host");
}
