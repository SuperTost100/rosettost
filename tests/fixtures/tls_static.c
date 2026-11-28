/* Static TLS (__declspec(thread)) and TLS callbacks, built with clang for x86_64, aarch64 and
   i686 *-pc-windows-msvc. Each thread must get its own copy of the template plus zeroed fill,
   the callbacks must see DLL_PROCESS_ATTACH before the entry point, DLL_THREAD_ATTACH and
   DLL_THREAD_DETACH around every CreateThread thread (ExitThread included) and
   DLL_PROCESS_DETACH at exit. With -DWITH_DLL the exe also uses tls_dll.c, whose TLS must get
   its own index and blocks. With -DTLS_NO_THREADS only the main thread runs. Prints "ok <check>" or "FAIL <check>", then "tls_static=ok" and, from the
   DLL_PROCESS_DETACH callback, "process_detach=ok". */
#include "tls_support.h"

#ifdef WITH_DLL
__declspec(dllimport) DWORD dll_tls_index(void);
__declspec(dllimport) DWORD dll_tls_get(void);
__declspec(dllimport) void dll_tls_add(DWORD v);
__declspec(dllimport) DWORD dll_thread_attaches(void);
__declspec(dllimport) DWORD dll_thread_detaches(void);
__declspec(dllimport) DWORD dll_disable_result(void);
#endif

__declspec(thread) DWORD t_counter = 42;
__declspec(thread) char t_name[8] = "tmpl";
__declspec(thread) DWORD t_seen_by_callback;
/* lld-link writes the 64-byte alignment into the TLS directory, and each block must honor it. */
__declspec(thread) __declspec(align(64)) char t_aligned[64];
static DWORD g_target;
__declspec(thread) DWORD *t_global_ptr = &g_target; /* relocated pointer in the template */

static DWORD g_process_attach, g_process_attach_before_entry, g_process_attach_tls;
static DWORD g_thread_attach, g_thread_detach, g_detach_sum, g_detach_saw_attach;
static DWORD g_attach_reserved = 0xFFu;
#ifdef WITH_DLL
static DWORD g_dll_detached_first;
#endif
static volatile DWORD g_entry_started;

static void WINAPI on_tls(void *module, DWORD reason, void *reserved) {
    (void)module;
    (void)reserved;
    switch (reason) {
    case DLL_PROCESS_ATTACH:
        g_attach_reserved = reserved != 0; /* TLS callbacks always get NULL */
        g_process_attach++;
        g_process_attach_before_entry = !g_entry_started;
        g_process_attach_tls = t_counter; /* the main thread's block exists already */
        t_seen_by_callback = 1;
        break;
    case DLL_THREAD_ATTACH:
        /* Not atomic on purpose: the loader runs notifications one at a time. */
        g_thread_attach++;
        t_seen_by_callback = 2;
        break;
    case DLL_THREAD_DETACH:
        g_thread_detach++;
        g_detach_sum += t_counter; /* still the exiting thread's own block */
        g_detach_saw_attach += t_seen_by_callback == 2;
#ifdef WITH_DLL
        /* The exe's callbacks come after every DLL's DllMain(DLL_THREAD_DETACH). */
        g_dll_detached_first += dll_thread_detaches() == g_thread_detach;
#endif
        break;
    case DLL_PROCESS_DETACH:
        put(g_fails == 0 && g_process_attach == 1 && reserved == 0 ? "process_detach=ok\n"
                                                                   : "process_detach=fail\n");
        break;
    }
}
__attribute__((section(".CRT$XLB"), used)) TLS_CALLBACK g_tls_callback = on_tls;

static int zero_fill_is_zero(void) {
    volatile unsigned char *z = tls_zero_fill();
    for (DWORD i = 0; i < TLS_ZERO_FILL; i++)
        if (z[i]) return 0;
    return 1;
}

#ifndef TLS_NO_THREADS
#define THREADS 4
static volatile DWORD g_thread_ok[THREADS + 1];

static DWORD WINAPI worker(void *param) {
    DWORD id = (DWORD)(uintptr_t)param;
    DWORD ok = ((uintptr_t)t_aligned & 63u) == 0 &&
               t_counter == 42 && t_name[0] == 't' && t_name[3] == 'l' && t_seen_by_callback == 2 &&
               t_global_ptr == &g_target && zero_fill_is_zero();
    /* Writes stay in this thread's block. */
    for (DWORD i = 0; i < 1000; i++) t_counter++;
    t_name[0] = (char)('a' + id);
    volatile unsigned char *z = tls_zero_fill();
    for (DWORD i = 0; i < TLS_ZERO_FILL; i++) z[i] = (unsigned char)(id + 1);
#ifdef WITH_DLL
    ok = ok && dll_tls_get() == 7;
    dll_tls_add(id);
    ok = ok && dll_tls_get() == 7 + id;
#endif
    t_counter += id; /* the detach callback sums these */
    ok = ok && t_counter == 1042 + id && t_name[0] == (char)('a' + id);
    g_thread_ok[id] = ok;
    if (id == THREADS) ExitThread(5); /* ExitThread runs DLL_THREAD_DETACH too */
    return 0;
}
#endif

void entry(void) {
    g_entry_started = 1;
    check("process_attach_once", g_process_attach == 1, g_process_attach);
    check("process_attach_before_entry", g_process_attach_before_entry, 0);
    check("callback_saw_tls_template", g_process_attach_tls == 42, g_process_attach_tls);
    check("callback_wrote_main_block", t_seen_by_callback == 1, t_seen_by_callback);
    check("tls_index_written", _tls_index == 0, _tls_index);
    check("template_copied", t_counter == 42 && t_name[0] == 't' && t_name[4] == 0, t_counter);
    check("template_pointer_relocated", t_global_ptr == &g_target, 0);
    check("zero_fill_zeroed", zero_fill_is_zero(), 0);
    check("aligned_thread_variable", ((uintptr_t)t_aligned & 63u) == 0, (uintptr_t)t_aligned & 63u);
    check("callback_reserved_null", g_attach_reserved == 0, g_attach_reserved);
    t_counter = 1000;
    t_name[0] = 'M';

#ifdef WITH_DLL
    check("dll_index_distinct", dll_tls_index() != _tls_index && dll_tls_index() != 0x5A5A5A5Au,
          dll_tls_index());
    check("dll_template_copied", dll_tls_get() == 7, dll_tls_get());
    dll_tls_add(100);
#endif

#ifndef TLS_NO_THREADS
    HANDLE th[THREADS + 1];
    for (DWORD i = 1; i <= THREADS; i++) th[i] = CreateThread(0, 0, worker, (void *)(uintptr_t)i, 0, 0);
    for (DWORD i = 1; i <= THREADS; i++) {
        WaitForSingleObject(th[i], 0xFFFFFFFFu);
        CloseHandle(th[i]);
        check("thread_tls_private", g_thread_ok[i], i);
    }
    check("thread_attach_each", g_thread_attach == THREADS, g_thread_attach);
    check("thread_detach_each", g_thread_detach == THREADS, g_thread_detach);
    check("thread_detach_saw_own_block", g_detach_saw_attach == THREADS, g_detach_saw_attach);
#ifdef WITH_DLL
    check("thread_detach_dlls_before_exe", g_dll_detached_first == THREADS, g_dll_detached_first);
#endif
    check("thread_detach_sum", g_detach_sum == THREADS * 1042 + THREADS * (THREADS + 1) / 2,
          g_detach_sum);
#ifdef WITH_DLL
    check("dll_main_thread_attach", dll_thread_attaches() == THREADS, dll_thread_attaches());
    check("dll_main_thread_detach", dll_thread_detaches() == THREADS, dll_thread_detaches());
#endif
#endif
    check("main_block_kept", t_counter == 1000 && t_name[0] == 'M', t_counter);
#ifdef WITH_DLL
    check("dll_main_block_kept", dll_tls_get() == 107, dll_tls_get());
    check("dll_disable_thread_calls_refused", dll_disable_result() == 0, dll_disable_result());
#endif
    put(g_fails ? "tls_static=fail\n" : "tls_static=ok\n");
    ExitProcess(g_fails ? 1 : 0);
}
