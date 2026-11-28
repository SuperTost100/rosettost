//! Loader notifications and static TLS: per-thread `IMAGE_TLS_DIRECTORY` blocks, TLS callbacks and
//! `DllMain`, run in load order the way the Windows loader runs them.
//!
//! Every module that has a `DllMain` or a TLS directory gets a row in `g_mod_inits`: companion
//! DLLs in initialization order, then the exe. Each notification runs that module's TLS
//! callbacks, then its `DllMain`:
//!
//! - `DLL_PROCESS_ATTACH` in load order before the exe entry point (`rt_loader_process_attach`).
//! - `DLL_THREAD_ATTACH` / `DLL_THREAD_DETACH` when a `CreateThread` thread starts and ends
//!   (`rt_loader_thread_attach` / `rt_loader_thread_detach`, called by the thread trampoline).
//! - `DLL_PROCESS_DETACH` in reverse order at exit (`rt_detach_dlls`).
//!
//! Each module with TLS gets its own index (the exe 0, then the DLLs in load order), written to
//! its `AddressOfIndex`. Each thread's `ThreadLocalStoragePointer` (TEB+0x58 on x64 and ARM64,
//! TEB+0x2C on x86) points at an array with one block per index, copied from the module's
//! template and followed by its zero fill.

use rosettost_ir::TranslatedModule;
use rosettost_pe::Architecture;
use std::fmt::Write as _;

/// Emits the module tables and the loader runtime. Must come after the indirect-call
/// declarations and, on x86, after the x86 runtime (it uses `rt_x86_alloc`).
pub fn emit_loader_runtime(out: &mut String, module: &TranslatedModule) {
    // TLS index = position in this list: the exe first, then the DLLs in load order.
    let mut tls_rows = Vec::new();
    let mut tls_slot_of = Vec::with_capacity(module.loaded_modules.len());
    for m in &module.loaded_modules {
        match &m.tls {
            Some(t) => {
                tls_slot_of.push(Some(tls_rows.len()));
                tls_rows.push((m.rva_offset, t));
            }
            None => tls_slot_of.push(None),
        }
    }

    writeln!(out, "#define RT_TLS_MOD_COUNT {}", tls_rows.len()).unwrap();
    out.push_str(
        "typedef struct { uint32_t mod_offset, data_rva, data_size, zero_fill, index_rva, callbacks_rva, align; } RtTlsMod;\n",
    );
    out.push_str("static const RtTlsMod g_tls_mods[] = {\n");
    for &(off, t) in &tls_rows {
        // Characteristics bits 20-23 hold IMAGE_SCN_ALIGN_*: 1 = 1 byte ... 14 = 8192 bytes.
        let align_code = (t.characteristics >> 20) & 0xF;
        let align = if (1..=14).contains(&align_code) {
            1u32 << (align_code - 1)
        } else {
            1
        };
        writeln!(
            out,
            "    {{ 0x{off:x}u, 0x{:x}u, 0x{:x}u, 0x{:x}u, 0x{:x}u, 0x{:x}u, {align}u }},",
            t.raw_data_rva, t.raw_data_size, t.zero_fill, t.index_rva, t.callbacks_rva
        )
        .unwrap();
    }
    out.push_str("    { 0u, 0u, 0u, 0u, 0u, 0u, 0u }\n};\n");

    // Notification order: companion DLLs in initialization order, then the exe.
    let mut init_rows: Vec<(u32, u32, Option<usize>, &str)> = Vec::new();
    for (i, m) in module.loaded_modules.iter().enumerate().skip(1) {
        let entry = m.dll_main_rva.map_or(0, |rva| rva - m.rva_offset);
        if entry != 0 || tls_slot_of[i].is_some() {
            init_rows.push((m.rva_offset, entry, tls_slot_of[i], m.name.as_str()));
        }
    }
    let exe_row = if let (Some(exe), Some(Some(slot))) =
        (module.loaded_modules.first(), tls_slot_of.first())
    {
        init_rows.push((exe.rva_offset, 0, Some(*slot), exe.name.as_str()));
        true
    } else {
        false
    };
    writeln!(out, "#define RT_MOD_INIT_COUNT {}", init_rows.len()).unwrap();
    writeln!(out, "#define RT_EXE_INIT_ROW {}", u8::from(exe_row)).unwrap();
    out.push_str(
        "typedef struct { uint32_t mod_offset; uint32_t entry_rva; int32_t tls; const char *name; } RtModInit;\n",
    );
    out.push_str("static const RtModInit g_mod_inits[] = {\n");
    for &(off, entry, tls, name) in &init_rows {
        let tls = tls.map_or(-1, |s| s as i64);
        writeln!(
            out,
            "    {{ 0x{off:x}u, 0x{entry:x}u, {tls}, \"{}\" }},",
            crate::escape_c_str(name)
        )
        .unwrap();
    }
    out.push_str("    { 0u, 0u, -1, NULL }\n};\n");

    out.push_str(LOADER_RUNTIME_C);
    out.push_str(match module.architecture {
        Architecture::X86 => LOADER_X86_C,
        Architecture::X64 | Architecture::Arm64 => LOADER_NATIVE_C,
    });
    out.push_str(LOADER_NOTIFY_C);
}

/// Shared by every architecture: the loader lock and the guest call helper.
const LOADER_RUNTIME_C: &str = r#"
static int g_dll_init_count = 0; /* rows of g_mod_inits that got DLL_PROCESS_ATTACH */
/* Top of this guest thread's stack, for notifications sent when it calls ExitThread. */
static _Thread_local uint64_t g_loader_stack_top = 0;
static bool g_dll_detaching = false;

/* The loader lock: notifications run one at a time, as under the Windows loader lock. */
static pthread_mutex_t g_loader_mu;
static pthread_once_t g_loader_mu_once = PTHREAD_ONCE_INIT;
static void rt_loader_mu_init(void) {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&g_loader_mu, &a);
    pthread_mutexattr_destroy(&a);
}
static void rt_loader_lock(void) { pthread_once(&g_loader_mu_once, rt_loader_mu_init); pthread_mutex_lock(&g_loader_mu); }
static void rt_loader_unlock(void) { pthread_mutex_unlock(&g_loader_mu); }

#ifdef RT_ARCH_X86
#define RT_MOD_VA(off) ((uint64_t)(uint32_t)(g_x86_img_va + (uint32_t)(off)))
#else
#define RT_MOD_VA(off) (g_image_base + (uint64_t)(off))
#endif

/* DisableThreadLibraryCalls: rows whose DllMain gets no DLL_THREAD_ATTACH or DETACH. */
static bool g_mod_no_thread_calls[RT_MOD_INIT_COUNT + 1];

/* DisableThreadLibraryCalls(hLibModule). Windows documents that the call fails for a DLL with
   static TLS, which keeps its thread notifications (its TLS blocks depend on them); it names no
   error code, so ERROR_NOT_SUPPORTED stands for it. An address that is no loaded module fails
   with ERROR_MOD_NOT_FOUND. */
static uint64_t rt_win_disable_thread_library_calls(uint64_t hmod) {
    for (int i = 0; i < RT_MOD_INIT_COUNT; i++) {
        if (RT_MOD_VA(g_mod_inits[i].mod_offset) != hmod) continue;
        if (g_mod_inits[i].tls >= 0) { g_last_error = 50; return 0; }
        __atomic_store_n(&g_mod_no_thread_calls[i], true, __ATOMIC_RELEASE);
        return 1;
    }
    /* A module with neither DllMain nor TLS has no row and gets no notifications anyway. */
    for (size_t i = 0; i < sizeof(g_mod_meta) / sizeof(g_mod_meta[0]); i++) {
        if (RT_MOD_VA(g_mod_meta[i].rva_offset) == hmod) return 1;
    }
    g_last_error = 126;
    return 0;
}

/* Calls the guest function at `va` as fn(a0, a1, a2) (stdcall on x86, like DllMain and
   PIMAGE_TLS_CALLBACK) on a fresh frame just below `stack_top`, and returns its result. */
static uint64_t rt_guest_call3(uint64_t stack_top, uint64_t va, uint64_t a0, uint64_t a1, uint64_t a2) {
    CpuState c;
    memset(&c, 0, sizeof(c));
#if defined(RT_ARCH_ARM64)
    c.sp = stack_top & ~0xFULL;
    c.x[18] = rt_teb_base();
    c.x[0] = a0; c.x[1] = a1; c.x[2] = a2;
    rt_call_indirect(&c, va, 0ULL);
    return c.x[0];
#elif defined(RT_ARCH_X86)
    /* Arguments at a 16-byte boundary, so the callee sees ESP+4 aligned like a GCC call site. */
    uint32_t sp = ((uint32_t)stack_top & ~0xFu) - 16u;
    wr32_x86(sp, (uint32_t)a0); wr32_x86(sp + 4u, (uint32_t)a1); wr32_x86(sp + 8u, (uint32_t)a2);
    c.rsp = sp;
    rt_call_indirect(&c, va, 0ULL);
    return (uint32_t)c.rax;
#else
    /* 32-byte home area; the pushed return address leaves RSP 8 mod 16 at entry. */
    c.rsp = (stack_top & ~0xFULL) - 32ULL;
    c.rcx = a0; c.rdx = a1; c.r8 = a2;
    rt_call_indirect(&c, va, 0ULL);
    return c.rax;
#endif
}

/* Runs the TLS callbacks of TLS module `tls`, reading the NULL-terminated array from guest
   memory as the Windows loader does. Their Reserved argument is always NULL (PE format, "TLS
   Callback Functions"); only DllMain gets the static-load and process-exit markers. */
static void rt_tls_run_callbacks(uint64_t stack_top, int32_t tls, uint32_t reason) {
    const RtTlsMod *m = &g_tls_mods[tls];
    if (m->callbacks_rva == 0) return;
    uint64_t arr = RT_MOD_VA(m->mod_offset + m->callbacks_rva);
    for (uint32_t i = 0; i < 1024u; i++) {
#ifdef RT_ARCH_X86
        uint64_t cb = rd32_x86((uint32_t)arr + 4u * i);
#else
        uint64_t cb = rd64(arr + 8ULL * i);
#endif
        if (cb == 0) break;
        rt_guest_call3(stack_top, cb, RT_MOD_VA(m->mod_offset), reason, 0ULL);
    }
}

/* TLS callbacks, then DllMain, of g_mod_inits[i]. Returns DllMain's BOOL (TRUE without one). */
static bool rt_notify_module(uint64_t stack_top, int i, uint32_t reason, uint64_t reserved) {
    const RtModInit *m = &g_mod_inits[i];
    if (m->tls >= 0) rt_tls_run_callbacks(stack_top, m->tls, reason);
    if (m->entry_rva == 0) return true;
    if ((reason == 2u || reason == 3u) && __atomic_load_n(&g_mod_no_thread_calls[i], __ATOMIC_ACQUIRE)) return true;
    uint64_t r = rt_guest_call3(stack_top, RT_MOD_VA(m->mod_offset + m->entry_rva),
                                RT_MOD_VA(m->mod_offset), reason, reserved);
    return (uint32_t)r != 0u;
}

/* Detach order, as in the Windows loader (LdrShutdownThread, LdrShutdownProcess): the DLLs in
   reverse initialization order, then the exe's TLS callbacks. The exe row, when there is one,
   is the last row and only counts once every DLL attached. */
static void rt_notify_detach(uint64_t stack_top, uint32_t reason, uint64_t reserved) {
    int n = g_dll_init_count;
    int dlls = (RT_EXE_INIT_ROW && n == RT_MOD_INIT_COUNT) ? n - 1 : n;
    for (int i = dlls - 1; i >= 0; i--) rt_notify_module(stack_top, i, reason, reserved);
    if (dlls < n) rt_notify_module(stack_top, n - 1, reason, reserved);
}
"#;

/// x64 and ARM64: native pointers, one TLS array per host thread.
const LOADER_NATIVE_C: &str = r#"
/* One block per TLS module: the template from the (relocated) image, then the zero fill. */
static uint64_t *rt_tls_alloc_vector(void) {
    uint64_t *vec = (uint64_t*)calloc(RT_TLS_MOD_COUNT ? RT_TLS_MOD_COUNT : 1, sizeof(uint64_t));
    if (!vec) rt_trap("out of memory allocating thread-local storage");
    for (size_t i = 0; i < RT_TLS_MOD_COUNT; i++) {
        const RtTlsMod *m = &g_tls_mods[i];
        size_t size = (size_t)m->data_size + (size_t)m->zero_fill;
        size_t align = m->align < 16u ? 16u : m->align;
        void *blk = NULL;
        if (posix_memalign(&blk, align, size ? size : 1) != 0) rt_trap("out of memory allocating thread-local storage");
        memcpy(blk, (const void*)(uintptr_t)RT_MOD_VA(m->mod_offset + m->data_rva), m->data_size);
        memset((uint8_t*)blk + m->data_size, 0, m->zero_fill);
        vec[i] = (uint64_t)(uintptr_t)blk;
    }
    return vec;
}
static void rt_tls_free_vector(uint64_t *vec) {
    if (!vec) return;
    for (size_t i = 0; i < RT_TLS_MOD_COUNT; i++) free((void*)(uintptr_t)vec[i]);
    free(vec);
}

/* Threads the runtime didn't start (AppKit callbacks, for instance) get their blocks the first
   time they reach the TEB. They get no DLL_THREAD_ATTACH, and the key frees the blocks. */
static pthread_key_t g_tls_lazy_key;
static pthread_once_t g_tls_lazy_once = PTHREAD_ONCE_INIT;
static void rt_tls_lazy_free(void *p) { rt_tls_free_vector((uint64_t*)p); }
static void rt_tls_lazy_key_init(void) { pthread_key_create(&g_tls_lazy_key, rt_tls_lazy_free); }
static uint64_t *rt_tls_vector_for_thread(void) {
    if (RT_TLS_MOD_COUNT == 0) return NULL;
    uint64_t *vec = rt_tls_alloc_vector();
    pthread_once(&g_tls_lazy_once, rt_tls_lazy_key_init);
    pthread_setspecific(g_tls_lazy_key, vec);
    g_tls_vector = vec;
    return vec;
}

/* Before any guest code: write each module's TLS index and give the main thread its blocks
   (after relocation, so pointers in the templates are already fixed up). */
static void rt_loader_init_process(void) {
    for (size_t i = 0; i < RT_TLS_MOD_COUNT; i++) {
        if (g_tls_mods[i].index_rva) wr32(RT_MOD_VA(g_tls_mods[i].mod_offset + g_tls_mods[i].index_rva), (uint32_t)i);
    }
    if (RT_TLS_MOD_COUNT) g_tls_vector = rt_tls_alloc_vector();
}

/* Once the process is detaching, threads that start or end get no notifications and don't
   wait for the loader lock, so a DllMain waiting for a thread to end can't deadlock. */
static bool rt_loader_detaching(void) { return __atomic_load_n(&g_dll_detaching, __ATOMIC_ACQUIRE); }

static void rt_loader_thread_attach(uint64_t stack_top) {
    if (RT_TLS_MOD_COUNT && !g_tls_vector) g_tls_vector = rt_tls_alloc_vector();
    g_loader_stack_top = stack_top;
    if (rt_loader_detaching()) return;
    rt_loader_lock();
    if (!rt_loader_detaching()) {
        for (int i = 0; i < g_dll_init_count; i++) rt_notify_module(stack_top, i, 2u, 0ULL);
    }
    rt_loader_unlock();
}

static void rt_loader_thread_detach(uint64_t stack_top) {
    if (!rt_loader_detaching()) {
        rt_loader_lock();
        if (!rt_loader_detaching()) {
            rt_notify_detach(stack_top, 3u, 0ULL);
        }
        rt_loader_unlock();
    }
    /* Only guest threads get here (the main thread or a runtime-started one), with blocks
       rt_loader_init_process or rt_loader_thread_attach gave them. */
    rt_tls_free_vector(g_tls_vector);
    g_tls_vector = NULL;
    g_loader_stack_top = 0;
}

/* ExitThread: DLL_THREAD_DETACH for the main thread as well as for CreateThread threads (the
   main thread never got DLL_THREAD_ATTACH, but Windows still sends the detach). The guest
   frames are dead, so the notifications reuse the top of the thread's guest stack. */
static void rt_loader_exit_thread(void) {
    if (g_loader_stack_top) rt_loader_thread_detach(g_loader_stack_top);
}

#define RT_DETACH_STACK_SIZE (256u * 1024u)
static uint64_t rt_detach_stack_alloc(void **handle) {
    void *stk = mmap(NULL, RT_DETACH_STACK_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (stk == MAP_FAILED) { *handle = NULL; return 0; }
    *handle = stk;
    return (uint64_t)(uintptr_t)stk + RT_DETACH_STACK_SIZE - 0x100ULL;
}
static void rt_detach_stack_free(void *handle) { if (handle) munmap(handle, RT_DETACH_STACK_SIZE); }
"#;

/// x86: the TLS array and its blocks live in the guest arena, one set per guest thread, reached
/// through that thread's TEB.
const LOADER_X86_C: &str = r#"
/* One block per TLS module, copied from the (relocated) template, in an array of 4-byte guest
   pointers; returns the array's guest address. */
static uint32_t rt_x86_tls_alloc_vector(void) {
    uint32_t vec = rt_x86_alloc(4u * RT_TLS_MOD_COUNT, true);
    if (!vec) rt_trap("out of memory allocating thread-local storage");
    for (uint32_t i = 0; i < RT_TLS_MOD_COUNT; i++) {
        const RtTlsMod *m = &g_tls_mods[i];
        /* rt_x86_alloc gives 16-byte alignment; over-allocate to honor a larger one and keep
           the real start just below the block for rt_x86_tls_free_vector. */
        uint32_t align = m->align > 16u ? m->align : 16u;
        uint32_t raw = rt_x86_alloc((size_t)m->data_size + (size_t)m->zero_fill + align + 16u, true);
        if (!raw) rt_trap("out of memory allocating thread-local storage");
        uint32_t blk = (raw + 16u + (align - 1u)) & ~(align - 1u);
        wr32_x86(blk - 4u, raw);
        if (m->data_size) {
            memmove(rt_x86_ptr(blk, m->data_size), rt_x86_ptr((uint32_t)RT_MOD_VA(m->mod_offset + m->data_rva), m->data_size), m->data_size);
        }
        wr32_x86(vec + 4u * i, blk);
    }
    return vec;
}
static void rt_x86_tls_free_vector(uint32_t vec) {
    if (!vec) return;
    for (uint32_t i = 0; i < RT_TLS_MOD_COUNT; i++) {
        uint32_t blk = rd32_x86(vec + 4u * i);
        if (blk) rt_x86_free(rd32_x86(blk - 4u));
    }
    rt_x86_free(vec);
}
static uint64_t *rt_tls_vector_for_thread(void) { return NULL; }

static void rt_loader_init_process(void) {
    if (RT_TLS_MOD_COUNT == 0) return;
    for (uint32_t i = 0; i < RT_TLS_MOD_COUNT; i++) {
        const RtTlsMod *m = &g_tls_mods[i];
        if (m->index_rva) wr32_x86((uint32_t)RT_MOD_VA(m->mod_offset + m->index_rva), i);
    }
    wr32_x86(RT_X86_TEB_VA + 0x2Cu, rt_x86_tls_alloc_vector()); /* TEB.ThreadLocalStoragePointer */
}

/* Once the process is detaching, threads that start or end get no notifications and don't
   wait for the loader lock, so a DllMain waiting for a thread to end can't deadlock. */
static bool rt_loader_detaching(void) { return __atomic_load_n(&g_dll_detaching, __ATOMIC_ACQUIRE); }

/* A new guest thread (its TEB is current): its TLS blocks, then DLL_THREAD_ATTACH. */
static void rt_loader_thread_attach(uint64_t stack_top) {
    if (RT_TLS_MOD_COUNT) wr32_x86(RT_X86_TEB_VA + 0x2Cu, rt_x86_tls_alloc_vector());
    g_loader_stack_top = stack_top;
    if (rt_loader_detaching()) return;
    rt_loader_lock();
    if (!rt_loader_detaching()) {
        for (int i = 0; i < g_dll_init_count; i++) rt_notify_module(stack_top, i, 2u, 0ULL);
    }
    rt_loader_unlock();
}

static void rt_loader_thread_detach(uint64_t stack_top) {
    if (!rt_loader_detaching()) {
        rt_loader_lock();
        if (!rt_loader_detaching()) rt_notify_detach(stack_top, 3u, 0ULL);
        rt_loader_unlock();
    }
    if (RT_TLS_MOD_COUNT) {
        rt_x86_tls_free_vector(rd32_x86(RT_X86_TEB_VA + 0x2Cu));
        wr32_x86(RT_X86_TEB_VA + 0x2Cu, 0);
    }
    g_loader_stack_top = 0;
}

/* ExitThread: DLL_THREAD_DETACH on the top of the thread's guest stack, as on the native side. */
static void rt_loader_exit_thread(void) {
    if (g_loader_stack_top) rt_loader_thread_detach(g_loader_stack_top);
}

#define RT_DETACH_STACK_SIZE (64u * 1024u)
static uint64_t rt_detach_stack_alloc(void **handle) {
    uint32_t va = rt_x86_alloc(RT_DETACH_STACK_SIZE, false);
    *handle = (void*)(uintptr_t)va;
    /* Without heap room, use the part of the main stack farthest from where it is now. */
    return va ? (uint64_t)(va + RT_DETACH_STACK_SIZE - 0x100u) : (uint64_t)(RT_X86_STACK_TOP - 0x10000u);
}
static void rt_detach_stack_free(void *handle) { if (handle) rt_x86_free((uint32_t)(uintptr_t)handle); }
"#;

/// Process attach and detach, shared by every architecture.
const LOADER_NOTIFY_C: &str = r#"
/* DLL_PROCESS_ATTACH (lpReserved = 1: static load) for every module in load order, before the
   entry point. A DllMain returning FALSE stops the start, as on Windows, after the modules
   already attached get DLL_PROCESS_DETACH. */
static bool rt_loader_process_attach(uint64_t stack_top) {
    g_loader_stack_top = stack_top;
    rt_loader_lock();
    for (int i = 0; i < RT_MOD_INIT_COUNT; i++) {
        if (!rt_notify_module(stack_top, i, 1u, 1ULL)) {
            fprintf(stderr, "[rosettost] DllMain failed for %s\n", g_mod_inits[i].name);
            rt_loader_unlock();
            rt_detach_dlls();
            return false;
        }
        g_dll_init_count = i + 1;
    }
    rt_loader_unlock();
    return true;
}

/* DLL_PROCESS_DETACH (lpReserved = 1: the process is ending) in reverse load order, on a
   private stack because the caller may be deep in guest code (ExitProcess, exit). */
static void rt_detach_dlls(void) {
    rt_loader_lock();
    if (g_dll_detaching || g_dll_init_count <= 0) { rt_loader_unlock(); return; }
    __atomic_store_n(&g_dll_detaching, true, __ATOMIC_RELEASE);
    void *stk = NULL;
    uint64_t top = rt_detach_stack_alloc(&stk);
    if (top) {
        rt_notify_detach(top, 0u, 1ULL);
    }
    rt_detach_stack_free(stk);
    rt_loader_unlock();
}
"#;
