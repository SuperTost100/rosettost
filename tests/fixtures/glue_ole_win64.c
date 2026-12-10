/* oleaut32 BSTRs and VARIANTs (imported by ordinal through glue_ole_oleaut32.def), the ole32 COM
   basics, LoadLibraryEx, the ShellExecute failure paths (nothing is ever opened) and the user32
   CharUpper/CharLower helpers. Runs in an empty folder it may fill. */
#include "glue_common.h"
#include <oleauto.h>
#include <objbase.h>
#include <shellapi.h>
#include <propidl.h>

typedef char variant_is_24_bytes[sizeof(VARIANT) == 24 ? 1 : -1];

static const GUID g_clsid = { 0x1b2c3d4e, 0x1111, 0x2222, { 1, 2, 3, 4, 5, 6, 7, 8 } };
static const GUID g_iid_unknown = { 0x00000000, 0x0000, 0x0000, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };

/* A COM object whose AddRef and Release count their calls. */
static ULONG g_refs, g_addrefs, g_releases;
static HRESULT STDMETHODCALLTYPE obj_qi(IUnknown *self, REFIID riid, void **ppv) { (void)self; (void)riid; *ppv = NULL; return E_NOINTERFACE; }
static ULONG STDMETHODCALLTYPE obj_addref(IUnknown *self) { (void)self; g_addrefs++; return ++g_refs; }
static ULONG STDMETHODCALLTYPE obj_release(IUnknown *self) { (void)self; g_releases++; return --g_refs; }
static IUnknownVtbl g_vtbl = { obj_qi, obj_addref, obj_release };
static IUnknown g_obj = { &g_vtbl };

static DWORD prefix(BSTR b) { return ((const DWORD *)b)[-1]; }

/* MFC's startup: LoadTypeLib on the program's own path fails without a type library reader,
   leaving the pointer NULL, and CoRegisterMessageFilter swaps the thread's filter, handing the
   caller the previous one. */
typedef struct { const void *vtbl; LONG refs; } FilterObj;
static HRESULT STDMETHODCALLTYPE filter_qi(FilterObj *o, REFIID iid, void **out) { (void)o; (void)iid; *out = NULL; return E_NOINTERFACE; }
static ULONG STDMETHODCALLTYPE filter_addref(FilterObj *o) { return (ULONG)++o->refs; }
static ULONG STDMETHODCALLTYPE filter_release(FilterObj *o) { return (ULONG)--o->refs; }
static const void *const g_filter_vtbl[3] = { (const void *)filter_qi, (const void *)filter_addref, (const void *)filter_release };
static void typelib_and_filter_checks(void) {
    ITypeLib *tl = (ITypeLib *)1;
    check_num("load_type_lib_fails", LoadTypeLib(L"C:\\nowhere\\x.tlb", &tl) == TYPE_E_CANTLOADLIBRARY && tl == NULL, 0);
    tl = (ITypeLib *)1;
    check("load_type_lib_ex_fails", LoadTypeLibEx(L"x.tlb", REGKIND_NONE, &tl) == TYPE_E_CANTLOADLIBRARY && tl == NULL);
    check("load_type_lib_null_out", LoadTypeLib(L"x.tlb", NULL) == E_INVALIDARG);
    FilterObj f = { g_filter_vtbl, 1 };
    /* only a single-threaded apartment takes a filter: the output and the filter stay untouched */
    LPMESSAGEFILTER old = (LPMESSAGEFILTER)1;
    check("filter_needs_com", FAILED(CoRegisterMessageFilter((LPMESSAGEFILTER)&f, &old)) && old == (LPMESSAGEFILTER)1 && f.refs == 1);
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    check_num("filter_not_in_mta", CoRegisterMessageFilter((LPMESSAGEFILTER)&f, &old) == CO_E_NOT_SUPPORTED && old == (LPMESSAGEFILTER)1 && f.refs == 1, (unsigned long)f.refs);
    CoUninitialize();
    CoInitialize(NULL);
    check("register_filter", CoRegisterMessageFilter((LPMESSAGEFILTER)&f, &old) == S_OK && old == NULL && f.refs == 2);
    old = NULL;
    check("revoke_filter_returns_it", CoRegisterMessageFilter(NULL, &old) == S_OK && old == (LPMESSAGEFILTER)&f && f.refs == 2);
    if (old) old->lpVtbl->Release(old);
    check("filter_released", f.refs == 1);
    /* closing the apartment releases the filter it still holds; the next apartment starts without one */
    CoRegisterMessageFilter((LPMESSAGEFILTER)&f, NULL);
    CoUninitialize();
    check_num("filter_released_with_apartment", f.refs == 1, (unsigned long)f.refs);
    CoInitialize(NULL);
    old = (LPMESSAGEFILTER)1;
    check("new_apartment_has_no_filter", CoRegisterMessageFilter(NULL, &old) == S_OK && old == NULL);
    CoUninitialize();
}

static void bstr_checks(void) {
    BSTR b = SysAllocString(L"Hello");
    check("alloc_text", b && wseq(b, L"Hello") && b[5] == 0);
    check_num("alloc_len", SysStringLen(b) == 5, SysStringLen(b));
    check_num("alloc_byte_len", SysStringByteLen(b) == 10 && prefix(b) == 10, SysStringByteLen(b));
    check("alloc_null", SysAllocString(NULL) == NULL);
    check("len_of_null", SysStringLen(NULL) == 0 && SysStringByteLen(NULL) == 0);

    check("realloc_text", SysReAllocString(&b, L"World!") && wseq(b, L"World!") && SysStringLen(b) == 6);
    check("realloc_overlap", SysReAllocString(&b, b + 1) && wseq(b, L"orld!") && SysStringLen(b) == 5);
    check("realloc_len", SysReAllocStringLen(&b, L"xyz", 2) && wseq(b, L"xy") && SysStringLen(b) == 2);
    check("realloc_len_null", SysReAllocStringLen(&b, NULL, 3) && SysStringLen(b) == 3 && b[3] == 0);
    check("realloc_null_ptr", !SysReAllocString(NULL, L"x"));
    SysFreeString(b);
    SysFreeString(NULL);

    b = SysAllocStringLen(L"Hello", 3);
    check("len_copy", b && wseq(b, L"Hel") && SysStringLen(b) == 3);
    SysFreeString(b);
    b = SysAllocStringLen(L"a\0b", 3);
    check("len_embedded_nul", b && SysStringLen(b) == 3 && b[0] == L'a' && b[1] == 0 && b[2] == L'b' && b[3] == 0);
    SysFreeString(b);
    b = SysAllocStringLen(NULL, 4);
    check("len_uninitialized", b && SysStringLen(b) == 4 && b[4] == 0);
    SysFreeString(b);
    b = SysAllocStringLen(L"", 0);
    check("len_empty", b && SysStringLen(b) == 0 && b[0] == 0);
    SysFreeString(b);

    b = SysAllocStringByteLen("abc", 3);
    const unsigned char *u = (const unsigned char *)b;
    check("byte_len_copy", b && SysStringByteLen(b) == 3 && SysStringLen(b) == 1 && u[0] == 'a' && u[2] == 'c' && u[3] == 0 && u[4] == 0);
    SysFreeString(b);
    b = SysAllocStringByteLen(NULL, 5);
    check("byte_len_uninitialized", b && SysStringByteLen(b) == 5);
    SysFreeString(b);
}

static void variant_checks(void) {
    VARIANT v, d;
    v.vt = 0xFFFF;
    VariantInit(&v);
    check("init_empty", v.vt == VT_EMPTY);
    VariantInit(&d);

    v.vt = VT_I4; v.lVal = -7;
    check("clear_i4", VariantClear(&v) == S_OK && v.vt == VT_EMPTY);

    v.vt = VT_R8; v.dblVal = 2.5;
    check("copy_r8", VariantCopy(&d, &v) == S_OK && d.vt == VT_R8 && d.dblVal == 2.5);
    v.vt = VT_I8; v.llVal = 0x123456789ABCDEF0LL;
    check("copy_i8", VariantCopy(&d, &v) == S_OK && d.vt == VT_I8 && d.llVal == 0x123456789ABCDEF0LL);
    v.vt = VT_BOOL; v.boolVal = VARIANT_TRUE;
    check("copy_bool", VariantCopy(&d, &v) == S_OK && d.vt == VT_BOOL && d.boolVal == VARIANT_TRUE);
    v.vt = VT_ERROR; v.scode = DISP_E_PARAMNOTFOUND;
    check("copy_error", VariantCopy(&d, &v) == S_OK && d.vt == VT_ERROR && d.scode == DISP_E_PARAMNOTFOUND);
    v.vt = VT_NULL;
    check("copy_null", VariantCopy(&d, &v) == S_OK && d.vt == VT_NULL);

    v.vt = VT_BSTR; v.bstrVal = SysAllocString(L"abc");
    check("copy_bstr", VariantCopy(&d, &v) == S_OK && d.vt == VT_BSTR && d.bstrVal != v.bstrVal && wseq(d.bstrVal, L"abc") && SysStringLen(d.bstrVal) == 3);
    check("copy_self", VariantCopy(&v, &v) == S_OK && v.vt == VT_BSTR && wseq(v.bstrVal, L"abc"));
    /* Copying over a VARIANT that holds a BSTR frees that BSTR first. */
    check("copy_over_bstr", VariantCopy(&d, &v) == S_OK && wseq(d.bstrVal, L"abc"));
    check("clear_bstr", VariantClear(&d) == S_OK && d.vt == VT_EMPTY && VariantClear(&v) == S_OK && v.vt == VT_EMPTY);
    v.vt = VT_BSTR; v.bstrVal = NULL;
    check("copy_null_bstr", VariantCopy(&d, &v) == S_OK && d.vt == VT_BSTR && d.bstrVal == NULL && VariantClear(&d) == S_OK);

    g_refs = 1;
    v.vt = VT_UNKNOWN; v.punkVal = &g_obj;
    check("copy_unknown_addrefs", VariantCopy(&d, &v) == S_OK && d.vt == VT_UNKNOWN && d.punkVal == &g_obj && g_addrefs == 1 && g_refs == 2);
    check("clear_unknown_releases", VariantClear(&d) == S_OK && d.vt == VT_EMPTY && g_releases == 1 && g_refs == 1);
    v.vt = VT_DISPATCH; v.pdispVal = (IDispatch *)&g_obj;
    check("clear_dispatch_releases", VariantClear(&v) == S_OK && g_releases == 2 && g_refs == 0);
    v.vt = VT_UNKNOWN; v.punkVal = NULL;
    check("clear_null_unknown", VariantClear(&v) == S_OK && g_releases == 2);

    LONG target = 41;
    v.vt = VT_I4 | VT_BYREF; v.plVal = &target;
    check("copy_byref_shallow", VariantCopy(&d, &v) == S_OK && d.vt == (VT_I4 | VT_BYREF) && d.plVal == &target);
    check("clear_byref", VariantClear(&d) == S_OK && d.vt == VT_EMPTY && target == 41);
    IUnknown *pobj = &g_obj;
    v.vt = VT_UNKNOWN | VT_BYREF; v.ppunkVal = &pobj;
    check("clear_byref_unknown_no_release", VariantClear(&v) == S_OK && g_releases == 2);
    v.vt = VT_ARRAY | VT_I4; v.parray = NULL;
    check("clear_null_array", VariantClear(&v) == S_OK && v.vt == VT_EMPTY);

    v.vt = 15;
    check_num("clear_bad_15", VariantClear(&v) == DISP_E_BADVARTYPE && v.vt == 15, (unsigned)VariantClear(&v));
    v.vt = VT_VECTOR | VT_I4;
    check("clear_bad_vector", VariantClear(&v) == DISP_E_BADVARTYPE);
    v.vt = VT_EMPTY | VT_BYREF;
    check("clear_bad_byref_empty", VariantClear(&v) == DISP_E_BADVARTYPE);
    v.vt = 80;
    d.vt = VT_I2; d.iVal = 5;
    check("copy_bad_source", VariantCopy(&d, &v) == DISP_E_BADVARTYPE && d.vt == VT_I2 && d.iVal == 5);
}

static void com_checks(void) {
    void *p = (void *)1;
    check_num("create_before_init", CoCreateInstance(&g_clsid, NULL, CLSCTX_INPROC_SERVER, &g_iid_unknown, &p) == CO_E_NOTINITIALIZED && p == NULL, (unsigned)CO_E_NOTINITIALIZED);
    check("init_first", CoInitialize(NULL) == S_OK);
    check("init_again", CoInitialize(NULL) == S_FALSE);
    check_num("init_changed_mode", CoInitializeEx(NULL, COINIT_MULTITHREADED) == RPC_E_CHANGED_MODE, 0);
    check("init_ex_same_mode", CoInitializeEx(NULL, COINIT_APARTMENTTHREADED) == S_FALSE);
    p = (void *)1;
    check("create_class_not_registered", CoCreateInstance(&g_clsid, NULL, CLSCTX_INPROC_SERVER, &g_iid_unknown, &p) == REGDB_E_CLASSNOTREG && p == NULL);
    check("create_null_ppv", CoCreateInstance(&g_clsid, NULL, CLSCTX_ALL, &g_iid_unknown, NULL) == E_POINTER);
    CoUninitialize();
    CoUninitialize();
    CoUninitialize();
    check("init_after_balanced_uninit", CoInitializeEx(NULL, COINIT_MULTITHREADED) == S_OK);
    CoUninitialize();
    CoUninitialize();

    /* WinRT basics through the api set, loaded at run time as Free Pascal's LCL does: RoInitialize
       shares the COM apartment count, and no runtime class is registered. */
    HMODULE rt = LoadLibraryA("api-ms-win-core-winrt-l1-1-0.dll");
    HRESULT (WINAPI *ro_init)(int) = (HRESULT (WINAPI *)(int))(void *)GetProcAddress(rt, "RoInitialize");
    void (WINAPI *ro_uninit)(void) = (void (WINAPI *)(void))(void *)GetProcAddress(rt, "RoUninitialize");
    HRESULT (WINAPI *ro_activate)(void *, void **) = (HRESULT (WINAPI *)(void *, void **))(void *)GetProcAddress(rt, "RoActivateInstance");
    HRESULT (WINAPI *ro_factory)(void *, const GUID *, void **) = (HRESULT (WINAPI *)(void *, const GUID *, void **))(void *)GetProcAddress(rt, "RoGetActivationFactory");
    check("winrt_exports", rt && ro_init && ro_uninit && ro_activate && ro_factory);
    if (rt && ro_init && ro_uninit && ro_activate && ro_factory) {
        void *fake_class = (void *)&g_clsid, *obj = (void *)1;
        check("ro_init_mta", ro_init(1) == S_OK);
        check("ro_init_again", ro_init(1) == S_FALSE);
        check("ro_init_changed_mode", ro_init(0) == RPC_E_CHANGED_MODE);
        check("ro_activate_not_registered", ro_activate(fake_class, &obj) == REGDB_E_CLASSNOTREG && obj == NULL);
        obj = (void *)1;
        check("ro_factory_not_registered", ro_factory(fake_class, &g_iid_unknown, &obj) == REGDB_E_CLASSNOTREG && obj == NULL);
        check("ro_activate_null_out", ro_activate(fake_class, NULL) == E_POINTER);
        ro_uninit();
        ro_uninit();
        check("ro_uninit_balanced", CoInitializeEx(NULL, COINIT_APARTMENTTHREADED) == S_OK);
        CoUninitialize();
    }
    /* combase exports them, and ole32 does not. */
    HMODULE combase = LoadLibraryA("combase.dll");
    check("winrt_in_combase", combase && GetProcAddress(combase, "RoInitialize") && GetProcAddress(combase, "RoGetActivationFactory"));
    check("winrt_not_in_ole32", GetProcAddress(GetModuleHandleA("ole32.dll"), "RoInitialize") == NULL);

    unsigned char *m = CoTaskMemAlloc(16);
    check("task_alloc", m != NULL);
    for (int i = 0; i < 16; i++) m[i] = (unsigned char)(i + 1);
    m = CoTaskMemRealloc(m, 64);
    check("task_realloc_keeps", m && m[0] == 1 && m[15] == 16);
    check("task_realloc_zero_frees", CoTaskMemRealloc(m, 0) == NULL);
    m = CoTaskMemRealloc(NULL, 8);
    check("task_realloc_null_allocates", m != NULL);
    CoTaskMemFree(m);
    CoTaskMemFree(NULL);
    m = CoTaskMemAlloc(0);
    check("task_alloc_zero", m != NULL);
    CoTaskMemFree(m);
}

/* CoLockObjectExternal holds a strong reference while locked: the lock takes one and the unlock
   gives it back; an unlock without a lock changes nothing. An object is known by its COM
   identity, the IUnknown pointer QueryInterface gives for every interface on it, so a lock
   through one interface is undone through another. */
typedef struct { const void *vtbl; const void *vtbl2; LONG refs; } LockObj;
static const IID k_iid_unknown = { 0, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };
static LockObj *lock_obj2(void *self) { return (LockObj *)((char *)self - offsetof(LockObj, vtbl2)); }
static HRESULT STDMETHODCALLTYPE lock_qi(LockObj *o, REFIID iid, void **out) {
    if (!IsEqualIID(iid, &k_iid_unknown)) { *out = NULL; return E_NOINTERFACE; }
    ++o->refs;
    *out = o;
    return S_OK;
}
static ULONG STDMETHODCALLTYPE lock_addref(LockObj *o) { return (ULONG)++o->refs; }
static ULONG STDMETHODCALLTYPE lock_release(LockObj *o) { return (ULONG)--o->refs; }
static HRESULT STDMETHODCALLTYPE lock_qi2(void *self, REFIID iid, void **out) { return lock_qi(lock_obj2(self), iid, out); }
static ULONG STDMETHODCALLTYPE lock_addref2(void *self) { return lock_addref(lock_obj2(self)); }
static ULONG STDMETHODCALLTYPE lock_release2(void *self) { return lock_release(lock_obj2(self)); }
static const void *const g_lock_vtbl[3] = { (const void *)lock_qi, (const void *)lock_addref, (const void *)lock_release };
static const void *const g_lock_vtbl2[3] = { (const void *)lock_qi2, (const void *)lock_addref2, (const void *)lock_release2 };
static void lock_checks(void) {
    LockObj o = { g_lock_vtbl, g_lock_vtbl2, 1 };
    check("lock_external", CoLockObjectExternal((IUnknown *)&o, TRUE, FALSE) == S_OK && o.refs == 2);
    check("unlock_external", CoLockObjectExternal((IUnknown *)&o, FALSE, TRUE) == S_OK && o.refs == 1);
    check("unlock_without_lock", CoLockObjectExternal((IUnknown *)&o, FALSE, TRUE) == S_OK && o.refs == 1);
    /* locked through the second interface, unlocked through the first */
    IUnknown *second = (IUnknown *)&o.vtbl2;
    check_num("lock_other_interface", CoLockObjectExternal(second, TRUE, FALSE) == S_OK && o.refs == 2, (unsigned long long)o.refs);
    check_num("unlock_by_identity", CoLockObjectExternal((IUnknown *)&o, FALSE, TRUE) == S_OK && o.refs == 1, (unsigned long long)o.refs);
    check("lock_null", CoLockObjectExternal(NULL, TRUE, FALSE) == E_INVALIDARG);
}

static void loader_checks(void) {
    HMODULE k = LoadLibraryA("kernel32.dll");
    check("plain_load", k != NULL);
    check("ex_a", LoadLibraryExA("kernel32.dll", NULL, 0) == k);
    check("ex_w_search_system32", LoadLibraryExW(L"KERNEL32", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32) == k);
    check("ex_datafile_loaded", LoadLibraryExA("kernel32.dll", NULL, LOAD_LIBRARY_AS_DATAFILE) == k);
    check("ex_altered_search_path", LoadLibraryExA("kernel32.dll", NULL, LOAD_WITH_ALTERED_SEARCH_PATH) == k);
    check("ex_get_proc_address", GetProcAddress(LoadLibraryExW(L"kernel32.dll", NULL, 0), "ExitProcess") != NULL);
    SetLastError(0);
    check_num("ex_missing", LoadLibraryExA("rosettost_missing.dll", NULL, 0) == NULL && GetLastError() == ERROR_MOD_NOT_FOUND, GetLastError());
    SetLastError(0);
    check_num("ex_hfile_reserved", LoadLibraryExA("kernel32.dll", (HANDLE)1, 0) == NULL && GetLastError() == ERROR_INVALID_PARAMETER, GetLastError());
    SetLastError(0);
    check_num("ex_bad_flag_mix", LoadLibraryExW(L"kernel32.dll", NULL, LOAD_WITH_ALTERED_SEARCH_PATH | LOAD_LIBRARY_SEARCH_SYSTEM32) == NULL && GetLastError() == ERROR_INVALID_PARAMETER, GetLastError());
}

static void touch(const char *name) {
    HANDLE f = CreateFileA(name, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
}

static void shell_checks(void) {
    INT_PTR r = (INT_PTR)ShellExecuteA(NULL, "open", "rosettost_missing.txt", NULL, NULL, SW_SHOWNORMAL);
    check_num("missing_file", r == ERROR_FILE_NOT_FOUND, (unsigned long long)r);
    r = (INT_PTR)ShellExecuteW(NULL, NULL, L"rosettost_missing_dir\\file.txt", NULL, NULL, SW_SHOWNORMAL);
    check_num("missing_dir", r == ERROR_PATH_NOT_FOUND, (unsigned long long)r);
    touch("doc.txt");
    check("make_sub", CreateDirectoryA("sub", NULL));
    r = (INT_PTR)ShellExecuteA(NULL, "open", "doc.txt", NULL, "sub", SW_SHOWNORMAL);
    check_num("missing_in_directory", r == ERROR_FILE_NOT_FOUND, (unsigned long long)r);
    SetLastError(0);
    r = (INT_PTR)ShellExecuteA(NULL, "print", "doc.txt", NULL, NULL, SW_SHOWNORMAL);
    check_num("unknown_verb_file", r == SE_ERR_NOASSOC && GetLastError() == ERROR_NO_ASSOCIATION, (unsigned long long)r);
    r = (INT_PTR)ShellExecuteW(NULL, L"frobnicate", L"https://example.com/", NULL, NULL, SW_SHOWNORMAL);
    check_num("unknown_verb_url", r == SE_ERR_NOASSOC, (unsigned long long)r);
    touch("tool.exe");
    r = (INT_PTR)ShellExecuteA(NULL, NULL, "tool.exe", "--help", NULL, SW_SHOWNORMAL);
    check_num("windows_program", r == ERROR_BAD_FORMAT, (unsigned long long)r);
}

static char g_a[] = "Hello, World 1!";
static WCHAR g_w[] = L"Hello, World 1!";
static char g_buf_a[] = "abcdef";
static WCHAR g_buf_w[] = { L'A', L'B', L'C', 0, L'D', L'E', L'F', 0 };

static void char_checks(void) {
    check("upper_a", CharUpperA(g_a) == g_a && seq(g_a, "HELLO, WORLD 1!"));
    check("lower_a", CharLowerA(g_a) == g_a && seq(g_a, "hello, world 1!"));
    check("upper_w", CharUpperW(g_w) == g_w && wseq(g_w, L"HELLO, WORLD 1!"));
    check("lower_w", CharLowerW(g_w) == g_w && wseq(g_w, L"hello, world 1!"));
    check("upper_a_char", (ULONG_PTR)CharUpperA((LPSTR)(ULONG_PTR)'q') == 'Q' && (ULONG_PTR)CharUpperA((LPSTR)(ULONG_PTR)'5') == '5');
    check("lower_a_char", (ULONG_PTR)CharLowerA((LPSTR)(ULONG_PTR)'Q') == 'q');
    check("upper_w_char", (ULONG_PTR)CharUpperW((LPWSTR)(ULONG_PTR)L'z') == L'Z');
    check("lower_w_char", (ULONG_PTR)CharLowerW((LPWSTR)(ULONG_PTR)L'Z') == L'z' && (ULONG_PTR)CharLowerW((LPWSTR)(ULONG_PTR)L'z') == L'z');
    check("upper_buff_a", CharUpperBuffA(g_buf_a, 3) == 3 && seq(g_buf_a, "ABCdef"));
    check("lower_buff_a", CharLowerBuffA(g_buf_a, 6) == 6 && seq(g_buf_a, "abcdef"));
    check("lower_buff_w_past_nul", CharLowerBuffW(g_buf_w, 7) == 7 && wseq(g_buf_w, L"abc") && wseq(g_buf_w + 4, L"def"));
    check("upper_buff_w", CharUpperBuffW(g_buf_w, 2) == 2 && wseq(g_buf_w, L"ABc"));
    check("upper_buff_zero", CharUpperBuffW(g_buf_w, 0) == 0 && wseq(g_buf_w, L"ABc"));
}

/* PropVariantClear frees the PROPVARIANT's own memory, then zeroes it. */
static void propvariant_checks(void) {
    PROPVARIANT pv;
    zero(&pv, sizeof pv);
    pv.vt = VT_LPWSTR;
    pv.pwszVal = (LPWSTR)CoTaskMemAlloc(8);
    check("propvariant_clear_string", pv.pwszVal && PropVariantClear(&pv) == S_OK && pv.vt == VT_EMPTY && pv.pwszVal == NULL);
    pv.vt = VT_VECTOR | VT_LPWSTR;
    pv.calpwstr.cElems = 2;
    pv.calpwstr.pElems = (LPWSTR *)CoTaskMemAlloc(2 * sizeof(LPWSTR));
    pv.calpwstr.pElems[0] = (LPWSTR)CoTaskMemAlloc(4);
    pv.calpwstr.pElems[1] = (LPWSTR)CoTaskMemAlloc(4);
    check("propvariant_clear_vector", PropVariantClear(&pv) == S_OK && pv.vt == VT_EMPTY && pv.calpwstr.pElems == NULL);
    /* A vector of PROPVARIANTs clears each one: the object inside is released. */
    g_refs = 1;
    PROPVARIANT *items = (PROPVARIANT *)CoTaskMemAlloc(2 * sizeof(PROPVARIANT));
    zero(items, 2 * sizeof(PROPVARIANT));
    items[0].vt = VT_UNKNOWN; items[0].punkVal = &g_obj;
    items[1].vt = VT_BSTR; items[1].bstrVal = SysAllocString(L"x");
    pv.vt = VT_VECTOR | VT_VARIANT;
    pv.capropvar.cElems = 2;
    pv.capropvar.pElems = items;
    check("propvariant_clear_variant_vector", PropVariantClear(&pv) == S_OK && pv.vt == VT_EMPTY && g_refs == 0);
    /* A vector of clipboard data frees each block of data with the vector. */
    CLIPDATA *clips = (CLIPDATA *)CoTaskMemAlloc(sizeof(CLIPDATA));
    clips[0].cbSize = 8; clips[0].ulClipFmt = -1; clips[0].pClipData = (BYTE *)CoTaskMemAlloc(4);
    pv.vt = VT_VECTOR | VT_CF;
    pv.caclipdata.cElems = 1;
    pv.caclipdata.pElems = clips;
    check("propvariant_clear_cf_vector", PropVariantClear(&pv) == S_OK && pv.vt == VT_EMPTY && pv.caclipdata.pElems == NULL);
    pv.vt = VT_I4; pv.lVal = 5;
    check("propvariant_clear_scalar", PropVariantClear(&pv) == S_OK && pv.vt == VT_EMPTY && pv.lVal == 0 && PropVariantClear(NULL) == S_OK);
    pv.vt = 0x7FFF;
    check("propvariant_clear_bad_type", PropVariantClear(&pv) == DISP_E_BADVARTYPE && pv.vt == 0x7FFF);
}

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    bstr_checks();
    typelib_and_filter_checks();
    variant_checks();
    com_checks();
    lock_checks();
    loader_checks();
    shell_checks();
    char_checks();
    /* No COM object leaves error information behind. */
    IErrorInfo *err_info = (IErrorInfo *)1;
    check("get_error_info_none", GetErrorInfo(0, &err_info) == S_FALSE && err_info == NULL);
    check("get_error_info_reserved", GetErrorInfo(1, &err_info) == E_INVALIDARG);

    propvariant_checks();
    finish("glue_ole");
}
