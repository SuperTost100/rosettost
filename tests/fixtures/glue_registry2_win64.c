/* Registry enumeration and trees: RegEnumKey(Ex), RegEnumValue, RegQueryInfoKey, RegGetValue with
   type filters, RegSetKeyValue/RegDeleteKeyValue, RegCopyTree, RegDeleteTree, RegFlushKey,
   RegNotifyChangeKeyValue and the calls that fail honestly. Works under
   HKEY_CURRENT_USER\Software\RosettostFixtureEnum and deletes it at the end. */
#define _WIN32_WINNT 0x0A00
#include "glue_common.h"

#define ROOT "Software\\RosettostFixtureEnum"

static char g_list[512];
static char g_name[256];
static WCHAR g_wname[256];
static BYTE g_data[512];

static void list_add(const char *s) {
    DWORD n = slen(g_list);
    if (n) g_list[n++] = ',';
    while (*s && n + 1 < sizeof(g_list)) g_list[n++] = *s++;
    g_list[n] = 0;
}

static int bytes_eq(const BYTE *a, const BYTE *b, DWORD n) {
    while (n--) if (*a++ != *b++) return 0;
    return 1;
}

static int ends_with(const char *s, const char *tail) {
    DWORD a = slen(s), b = slen(tail);
    return a >= b && seq(s + a - b, tail);
}

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    LSTATUS st;
    DWORD ty, cb, cch, dw;
    RegDeleteTreeA(HKEY_CURRENT_USER, ROOT);

    /* A tree with mixed-case subkeys and typed values. */
    HKEY root = NULL, k = NULL;
    st = RegCreateKeyExA(HKEY_CURRENT_USER, ROOT, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &root, NULL);
    check_num("create_root", st == ERROR_SUCCESS && root, st);
    check("create_key_a", RegCreateKeyA(root, "Beta", &k) == ERROR_SUCCESS); RegCloseKey(k);
    check("create_key_ex_a", RegCreateKeyExA(root, "alpha", 0, NULL, 0, KEY_ALL_ACCESS, NULL, &k, NULL) == ERROR_SUCCESS); RegCloseKey(k);
    check("create_key_w", RegCreateKeyW(root, L"Delta", &k) == ERROR_SUCCESS); RegCloseKey(k);
    check("create_nested", RegCreateKeyA(root, "Gamma\\Deep", &k) == ERROR_SUCCESS);
    dw = 7;
    RegSetValueExA(k, "V", 0, REG_DWORD, (const BYTE *)&dw, 4);
    RegCloseKey(k);
    check("open_key_a", RegOpenKeyA(root, "Gamma", &k) == ERROR_SUCCESS); RegCloseKey(k);
    check("open_key_w_missing", RegOpenKeyW(root, L"Missing", &k) == ERROR_FILE_NOT_FOUND);

    dw = 42;
    ULONGLONG qw = 0x1122334455667788ULL;
    BYTE blob[4] = { 1, 2, 3, 4 };
    RegSetValueExA(root, "Name", 0, REG_SZ, (const BYTE *)"Rosettost", 10);
    RegSetValueExA(root, "Count", 0, REG_DWORD, (const BYTE *)&dw, 4);
    RegSetValueExA(root, "Big", 0, REG_QWORD, (const BYTE *)&qw, 8);
    RegSetValueExA(root, "Blob", 0, REG_BINARY, blob, 4);
    RegSetValueExA(root, "Path", 0, REG_EXPAND_SZ, (const BYTE *)"%HOME%/x", 9);
    RegSetValueExA(root, "List", 0, REG_MULTI_SZ, (const BYTE *)"a\0bc\0", 6);
    RegSetValueExA(root, NULL, 0, REG_SZ, (const BYTE *)"def", 4);
    /* Stored without its terminator: RegGetValue adds one, RegEnumValue does not. */
    st = RegSetValueExW(root, L"RawW", 0, REG_SZ, (const BYTE *)L"wide", 8);
    check_num("set_values", st == ERROR_SUCCESS, st);

    /* RegQueryInfoKey: counts and longest names (characters, no terminator) and data (bytes). */
    DWORD nsub = 0, maxsub = 0, maxcls = 9, nval = 0, maxvn = 0, maxvd = 0, sd = 0;
    FILETIME ft = { 1, 1 };
    st = RegQueryInfoKeyA(root, NULL, NULL, NULL, &nsub, &maxsub, &maxcls, &nval, &maxvn, &maxvd, &sd, &ft);
    check_num("query_info_a", st == ERROR_SUCCESS, st);
    check_num("query_info_a_subkeys", nsub == 4 && maxsub == 5, nsub * 100 + maxsub);
    check_num("query_info_a_values", nval == 8 && maxvn == 5, nval * 100 + maxvn);
    check_num("query_info_a_max_data", maxvd == 10, maxvd);
    check("query_info_a_no_class_or_time", maxcls == 0 && ft.dwLowDateTime == 0 && ft.dwHighDateTime == 0 && sd > 0);
    st = RegQueryInfoKeyW(root, NULL, NULL, NULL, &nsub, NULL, NULL, &nval, NULL, &maxvd, NULL, NULL);
    check_num("query_info_w", st == ERROR_SUCCESS && nsub == 4 && nval == 8 && maxvd == 20, maxvd);

    /* RegEnumKeyEx: sorted, spelled as created, then ERROR_NO_MORE_ITEMS. */
    g_list[0] = 0;
    DWORD i = 0;
    for (;; i++) {
        cch = sizeof(g_name);
        st = RegEnumKeyExA(root, i, g_name, &cch, NULL, NULL, NULL, NULL);
        if (st != ERROR_SUCCESS) break;
        if (cch != slen(g_name)) check("enum_key_length", 0);
        list_add(g_name);
    }
    check_num("enum_key_end", st == ERROR_NO_MORE_ITEMS && i == 4, st);
    check("enum_key_order", seq(g_list, "alpha,Beta,Delta,Gamma"));
    if (!seq(g_list, "alpha,Beta,Delta,Gamma")) { put("  got "); put(g_list); put("\n"); }
    cch = 3;
    st = RegEnumKeyExA(root, 0, g_name, &cch, NULL, NULL, NULL, NULL);
    check_num("enum_key_more_data", st == ERROR_MORE_DATA && cch == 6, cch);
    cch = 256;
    st = RegEnumKeyExW(root, 1, g_wname, &cch, NULL, NULL, NULL, NULL);
    check("enum_key_ex_w", st == ERROR_SUCCESS && cch == 4 && wseq(g_wname, L"Beta"));
    check("enum_key_a", RegEnumKeyA(root, 3, g_name, sizeof(g_name)) == ERROR_SUCCESS && seq(g_name, "Gamma"));
    check("enum_key_w", RegEnumKeyW(root, 2, g_wname, 256) == ERROR_SUCCESS && wseq(g_wname, L"Delta"));
    check("enum_key_a_small", RegEnumKeyA(root, 2, g_name, 3) == ERROR_MORE_DATA);
    check("enum_key_w_end", RegEnumKeyW(root, 4, g_wname, 256) == ERROR_NO_MORE_ITEMS);

    /* RegEnumValue: the default value (empty name) first, then the rest sorted. */
    g_list[0] = 0;
    for (i = 0;; i++) {
        cch = sizeof(g_name);
        cb = sizeof(g_data);
        st = RegEnumValueA(root, i, g_name, &cch, NULL, &ty, g_data, &cb);
        if (st != ERROR_SUCCESS) break;
        list_add(g_name[0] ? g_name : "(default)");
        if (seq(g_name, "Name")) check("enum_value_a_data", ty == REG_SZ && cb == 10 && seq((char *)g_data, "Rosettost"));
        if (seq(g_name, "List")) check("enum_value_a_multi_sz", ty == REG_MULTI_SZ && cb == 6 && bytes_eq(g_data, (const BYTE *)"a\0bc\0", 6));
    }
    check_num("enum_value_end", st == ERROR_NO_MORE_ITEMS && i == 8, st);
    check("enum_value_order", seq(g_list, "(default),Big,Blob,Count,List,Name,Path,RawW"));
    if (!seq(g_list, "(default),Big,Blob,Count,List,Name,Path,RawW")) { put("  got "); put(g_list); put("\n"); }
    cch = sizeof(g_name);
    cb = 2;
    st = RegEnumValueA(root, 3, g_name, &cch, NULL, &ty, g_data, &cb);
    check_num("enum_value_data_more_data", st == ERROR_MORE_DATA && cb == 4 && ty == REG_DWORD, st);
    cch = sizeof(g_name);
    cb = 0;
    st = RegEnumValueA(root, 3, g_name, &cch, NULL, NULL, NULL, &cb);
    check("enum_value_size_only", st == ERROR_SUCCESS && cb == 4 && seq(g_name, "Count"));
    cch = 2;
    st = RegEnumValueA(root, 5, g_name, &cch, NULL, NULL, NULL, NULL);
    check_num("enum_value_name_more_data", st == ERROR_MORE_DATA && cch == 5, cch);
    cch = 256;
    cb = sizeof(g_data);
    st = RegEnumValueW(root, 7, g_wname, &cch, NULL, &ty, g_data, &cb);
    check("enum_value_w", st == ERROR_SUCCESS && cch == 4 && wseq(g_wname, L"RawW") && ty == REG_SZ && cb == 8);
    cch = 256;
    cb = sizeof(g_data);
    st = RegEnumValueW(root, 5, g_wname, &cch, NULL, &ty, g_data, &cb);
    check("enum_value_w_utf16_data", st == ERROR_SUCCESS && cb == 20 && wseq((WCHAR *)g_data, L"Rosettost"));

    /* GENERIC_READ handles can enumerate but not write. */
    HKEY ro = NULL;
    check("open_generic_read", RegOpenKeyExA(HKEY_CURRENT_USER, ROOT, 0, GENERIC_READ, &ro) == ERROR_SUCCESS);
    cch = sizeof(g_name);
    check("generic_read_enumerates", RegEnumKeyExA(ro, 0, g_name, &cch, NULL, NULL, NULL, NULL) == ERROR_SUCCESS);
    check("generic_read_cannot_write", RegSetValueExA(ro, "X", 0, REG_DWORD, (const BYTE *)&dw, 4) == ERROR_ACCESS_DENIED);
    RegCloseKey(ro);

    /* RegGetValue: type filters, expansion, terminators, sizes and the subkey argument. */
    dw = 0; cb = 4;
    st = RegGetValueA(root, NULL, "Count", RRF_RT_REG_DWORD, &ty, &dw, &cb);
    check_num("get_value_dword", st == ERROR_SUCCESS && dw == 42 && ty == REG_DWORD && cb == 4, st);
    cb = sizeof(g_data);
    st = RegGetValueA(HKEY_CURRENT_USER, ROOT, "Count", RRF_RT_REG_SZ, NULL, g_data, &cb);
    check_num("get_value_wrong_type", st == ERROR_UNSUPPORTED_TYPE, st);
    dw = 0; cb = 4;
    st = RegGetValueA(root, NULL, "Blob", RRF_RT_DWORD, &ty, &dw, &cb);
    check_num("get_value_binary_as_dword", st == ERROR_SUCCESS && ty == REG_BINARY && dw == 0x04030201u, st);
    cb = 8;
    check("get_value_qword_not_dword", RegGetValueA(root, NULL, "Big", RRF_RT_DWORD, NULL, g_data, &cb) == ERROR_UNSUPPORTED_TYPE);
    ULONGLONG q = 0; cb = 8;
    check("get_value_qword", RegGetValueA(root, NULL, "Big", RRF_RT_QWORD, NULL, &q, &cb) == ERROR_SUCCESS && q == qw);
    cb = sizeof(g_data);
    st = RegGetValueW(root, NULL, L"RawW", RRF_RT_REG_SZ, &ty, g_data, &cb);
    check_num("get_value_adds_terminator", st == ERROR_SUCCESS && cb == 10 && wseq((WCHAR *)g_data, L"wide"), cb);
    cb = sizeof(g_data);
    st = RegGetValueA(root, NULL, "Path", RRF_RT_REG_SZ, &ty, g_data, &cb);
    check_num("get_value_expands", st == ERROR_SUCCESS && ty == REG_SZ && !contains((char *)g_data, "%") && ends_with((char *)g_data, "/x") && cb == slen((char *)g_data) + 1, st);
    cb = sizeof(g_data);
    st = RegGetValueW(root, NULL, L"Path", RRF_RT_REG_SZ, &ty, g_data, &cb);
    check_num("get_value_w_expands", st == ERROR_SUCCESS && ty == REG_SZ && ((WCHAR *)g_data)[0] != L'%', st);
    cb = sizeof(g_data);
    st = RegGetValueA(root, NULL, "Path", RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, &ty, g_data, &cb);
    check_num("get_value_noexpand", st == ERROR_SUCCESS && ty == REG_EXPAND_SZ && seq((char *)g_data, "%HOME%/x") && cb == 9, st);
    cb = sizeof(g_data);
    check("get_value_expand_sz_needs_noexpand", RegGetValueA(root, NULL, "Path", RRF_RT_REG_EXPAND_SZ, NULL, g_data, &cb) == ERROR_INVALID_PARAMETER);
    cb = 0;
    st = RegGetValueA(root, NULL, "Name", RRF_RT_ANY, &ty, NULL, &cb);
    check_num("get_value_size_query", st == ERROR_SUCCESS && cb == 10 && ty == REG_SZ, cb);
    cb = 4;
    st = RegGetValueA(root, NULL, "Name", RRF_RT_REG_SZ, NULL, g_data, &cb);
    check_num("get_value_more_data", st == ERROR_MORE_DATA && cb == 10, cb);
    cb = sizeof(g_data);
    check("get_value_missing", RegGetValueA(root, NULL, "Nope", RRF_RT_ANY, NULL, g_data, &cb) == ERROR_FILE_NOT_FOUND);
    cb = sizeof(g_data);
    check("get_value_missing_subkey", RegGetValueA(root, "Nope", "Name", RRF_RT_ANY, NULL, g_data, &cb) == ERROR_FILE_NOT_FOUND);
    g_data[0] = 'x'; g_data[1] = 'y';
    cb = 16;
    st = RegGetValueA(root, NULL, "Name", RRF_RT_REG_DWORD | RRF_ZEROONFAILURE, NULL, g_data, &cb);
    check("get_value_zero_on_failure", st == ERROR_UNSUPPORTED_TYPE && g_data[0] == 0 && g_data[1] == 0);
    cb = sizeof(g_data);
    st = RegGetValueA(root, NULL, NULL, RRF_RT_REG_SZ, &ty, g_data, &cb);
    check("get_value_default", st == ERROR_SUCCESS && seq((char *)g_data, "def"));
    cb = sizeof(g_data);
    st = RegGetValueA(root, NULL, "List", RRF_RT_REG_MULTI_SZ, &ty, g_data, &cb);
    check_num("get_value_multi_sz", st == ERROR_SUCCESS && cb == 6 && bytes_eq(g_data, (const BYTE *)"a\0bc\0", 6), cb);
    check("get_value_no_type_flags", RegGetValueA(root, NULL, "Name", 0, NULL, NULL, &cb) == ERROR_INVALID_PARAMETER);

    /* RegSetKeyValue creates the subkey; RegDeleteKeyValue removes one value through a subkey. */
    dw = 99;
    check("set_key_value_a", RegSetKeyValueA(root, "Epsilon\\Leaf", "K", REG_DWORD, &dw, 4) == ERROR_SUCCESS);
    dw = 0; cb = 4;
    check("set_key_value_readback", RegGetValueA(root, "Epsilon\\Leaf", "K", RRF_RT_DWORD, NULL, &dw, &cb) == ERROR_SUCCESS && dw == 99);
    check("set_key_value_w", RegSetKeyValueW(root, L"Epsilon", L"W", REG_SZ, L"hi", 6) == ERROR_SUCCESS);
    cb = sizeof(g_data);
    check("set_key_value_w_readback", RegGetValueW(root, L"Epsilon", L"W", RRF_RT_REG_SZ, NULL, g_data, &cb) == ERROR_SUCCESS && wseq((WCHAR *)g_data, L"hi"));
    check("delete_key_value_a", RegDeleteKeyValueA(root, "Epsilon\\Leaf", "K") == ERROR_SUCCESS);
    check("delete_key_value_again", RegDeleteKeyValueA(root, "Epsilon\\Leaf", "K") == ERROR_FILE_NOT_FOUND);
    check("delete_key_value_w", RegDeleteKeyValueW(root, L"Epsilon", L"W") == ERROR_SUCCESS);

    /* RegCopyTree copies values and subkeys recursively. */
    HKEY copy = NULL;
    RegCreateKeyA(root, "Copy", &copy);
    check("copy_tree", RegCopyTreeW(root, L"Gamma", copy) == ERROR_SUCCESS);
    dw = 0; cb = 4;
    check("copy_tree_result", RegGetValueA(copy, "Deep", "V", RRF_RT_DWORD, NULL, &dw, &cb) == ERROR_SUCCESS && dw == 7);
    cch = sizeof(g_name);
    check("copy_tree_spelling", RegEnumKeyExA(copy, 0, g_name, &cch, NULL, NULL, NULL, NULL) == ERROR_SUCCESS && seq(g_name, "Deep"));
    check("copy_tree_missing", RegCopyTreeA(root, "Nope", copy) == ERROR_FILE_NOT_FOUND);
    RegCloseKey(copy);

    /* Deleting keys and trees. */
    check("delete_key_ex", RegDeleteKeyExA(root, "Delta", KEY_WOW64_64KEY, 0) == ERROR_SUCCESS);
    check("delete_key_with_child", RegDeleteKeyA(root, "Gamma") == ERROR_ACCESS_DENIED);
    check("delete_tree", RegDeleteTreeA(root, "Gamma") == ERROR_SUCCESS);
    check("delete_tree_gone", RegOpenKeyA(root, "Gamma\\Deep", &k) == ERROR_FILE_NOT_FOUND && RegOpenKeyA(root, "Gamma", &k) == ERROR_FILE_NOT_FOUND);
    check("delete_tree_missing", RegDeleteTreeA(root, "Nope") == ERROR_FILE_NOT_FOUND);
    HKEY eps = NULL;
    RegOpenKeyA(root, "Epsilon", &eps);
    RegSetValueExA(eps, "Gone", 0, REG_DWORD, (const BYTE *)&dw, 4);
    check("delete_tree_contents", RegDeleteTreeW(eps, NULL) == ERROR_SUCCESS);
    st = RegQueryInfoKeyA(eps, NULL, NULL, NULL, &nsub, NULL, NULL, &nval, NULL, NULL, NULL, NULL);
    check("delete_tree_contents_keeps_key", st == ERROR_SUCCESS && nsub == 0 && nval == 0);
    RegCloseKey(eps);
    st = RegQueryInfoKeyA(root, NULL, NULL, NULL, &nsub, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
    check_num("subkeys_after_deletes", st == ERROR_SUCCESS && nsub == 4, nsub); /* alpha, Beta, Copy, Epsilon */

    check("flush_key", RegFlushKey(root) == ERROR_SUCCESS);
    check("flush_key_bad_handle", RegFlushKey((HKEY)(ULONG_PTR)0x1234) == ERROR_INVALID_HANDLE);

    /* RegNotifyChangeKeyValue signals the event when a watched value or subkey changes. */
    HANDLE ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    st = RegNotifyChangeKeyValue(root, FALSE, REG_NOTIFY_CHANGE_LAST_SET, ev, TRUE);
    check_num("notify_arm", st == ERROR_SUCCESS, st);
    check("notify_quiet", WaitForSingleObject(ev, 300) == WAIT_TIMEOUT);
    dw = 43;
    RegSetValueExA(root, "Count", 0, REG_DWORD, (const BYTE *)&dw, 4);
    check("notify_value_change", WaitForSingleObject(ev, 5000) == WAIT_OBJECT_0);
    ResetEvent(ev);
    check("notify_arm_names", RegNotifyChangeKeyValue(root, FALSE, REG_NOTIFY_CHANGE_NAME, ev, TRUE) == ERROR_SUCCESS);
    RegCreateKeyA(root, "Zeta", &k); RegCloseKey(k);
    check("notify_subkey_added", WaitForSingleObject(ev, 5000) == WAIT_OBJECT_0);
    check("notify_async_needs_event", RegNotifyChangeKeyValue(root, FALSE, REG_NOTIFY_CHANGE_NAME, NULL, TRUE) == ERROR_INVALID_PARAMETER);
    CloseHandle(ev);

    /* Calls that fail honestly. */
    check("save_key", RegSaveKeyA(root, "fixture.hiv", NULL) == ERROR_PRIVILEGE_NOT_HELD);
    check("save_key_w", RegSaveKeyW(root, L"fixture.hiv", NULL) == ERROR_PRIVILEGE_NOT_HELD);
    check("load_key", RegLoadKeyA(HKEY_USERS, "Fixture", "fixture.hiv") == ERROR_PRIVILEGE_NOT_HELD);
    check("load_key_w", RegLoadKeyW(HKEY_USERS, L"Fixture", L"fixture.hiv") == ERROR_PRIVILEGE_NOT_HELD);
    check("restore_key", RegRestoreKeyW(root, L"fixture.hiv", 0) == ERROR_PRIVILEGE_NOT_HELD);
    check("unload_key", RegUnLoadKeyW(HKEY_USERS, L"Fixture") == ERROR_PRIVILEGE_NOT_HELD);
    HKEY remote = NULL;
    check("connect_local", RegConnectRegistryA(NULL, HKEY_LOCAL_MACHINE, &remote) == ERROR_SUCCESS && remote == HKEY_LOCAL_MACHINE);
    check("connect_dot", RegConnectRegistryW(L"\\\\.", HKEY_CURRENT_USER, &remote) == ERROR_SUCCESS && remote == HKEY_CURRENT_USER);
    st = RegConnectRegistryA("\\\\no-such-host-rosettost", HKEY_LOCAL_MACHINE, &remote);
    check_num("connect_remote", st == ERROR_BAD_NETPATH, st);
    BYTE sdbuf[64];
    DWORD sdcb = 0;
    st = RegGetKeySecurity(root, DACL_SECURITY_INFORMATION, NULL, &sdcb);
    check_num("get_key_security_size", st == ERROR_INSUFFICIENT_BUFFER && sdcb == 20, st);
    sdcb = sizeof(sdbuf);
    st = RegGetKeySecurity(root, DACL_SECURITY_INFORMATION | OWNER_SECURITY_INFORMATION, sdbuf, &sdcb);
    SECURITY_DESCRIPTOR_RELATIVE *rel = (SECURITY_DESCRIPTOR_RELATIVE *)sdbuf;
    check_num("get_key_security_null_dacl", st == ERROR_SUCCESS && rel->Revision == 1 && (rel->Control & SE_DACL_PRESENT) && (rel->Control & SE_SELF_RELATIVE) && rel->Dacl == 0, st);
    sdcb = sizeof(sdbuf);
    check("get_key_security_sacl", RegGetKeySecurity(root, SACL_SECURITY_INFORMATION, sdbuf, &sdcb) == ERROR_PRIVILEGE_NOT_HELD);
    check("set_key_security", RegSetKeySecurity(root, DACL_SECURITY_INFORMATION, (PSECURITY_DESCRIPTOR)sdbuf) == ERROR_CALL_NOT_IMPLEMENTED);

    /* Clean up. */
    RegCloseKey(root);
    check("cleanup", RegDeleteTreeA(HKEY_CURRENT_USER, ROOT) == ERROR_SUCCESS);
    check("cleanup_gone", RegOpenKeyExA(HKEY_CURRENT_USER, ROOT, 0, KEY_READ, &k) == ERROR_FILE_NOT_FOUND);
    finish("glue_registry2");
}
