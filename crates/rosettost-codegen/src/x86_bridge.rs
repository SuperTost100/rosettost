use std::fmt::Write as _;

pub const X86_HEADER_H: &str = r#"
#define RT_X86_ARENA_SIZE   (64u * 1024u * 1024u)
#define RT_X86_TEB_VA       0x00010000u
#define RT_X86_IMG_VA       0x00400000u
#define RT_X86_HEAP_VA      0x02000000u
#define RT_X86_HEAP_END     0x03800000u
#define RT_X86_SENTINEL_VA  0x03F00000u
#define RT_X86_CMDLINE_A_VA 0x03F10000u
#define RT_X86_CMDLINE_W_VA 0x03F12000u
#define RT_X86_STACK_TOP    0x03FFFF00u

extern uint8_t *g_x86_mem;
extern uint32_t g_x86_img_va;

static inline void *rt_x86_ptr(uint32_t va, size_t sz) {
    if ((uint64_t)va + (uint64_t)sz > RT_X86_ARENA_SIZE) {
        fprintf(stderr, "[rosettost trap] x86 out-of-bounds memory access at 0x%08x (size %zu)\n", va, sz);
        _exit(125);
    }
    return (void*)(g_x86_mem + va);
}
static inline uint8_t rd8_x86(uint32_t a) { uint8_t v; memcpy(&v, rt_x86_ptr(a, 1), 1); return v; }
static inline uint16_t rd16_x86(uint32_t a) { uint16_t v; memcpy(&v, rt_x86_ptr(a, 2), 2); return v; }
static inline uint32_t rd32_x86(uint32_t a) { uint32_t v; memcpy(&v, rt_x86_ptr(a, 4), 4); return v; }
static inline uint64_t rd64_x86(uint32_t a) { uint64_t v; memcpy(&v, rt_x86_ptr(a, 8), 8); return v; }
static inline void wr8_x86(uint32_t a, uint8_t v) { memcpy(rt_x86_ptr(a, 1), &v, 1); }
static inline void wr16_x86(uint32_t a, uint16_t v) { memcpy(rt_x86_ptr(a, 2), &v, 2); }
static inline void wr32_x86(uint32_t a, uint32_t v) { memcpy(rt_x86_ptr(a, 4), &v, 4); }
static inline void wr64_x86(uint32_t a, uint64_t v) { memcpy(rt_x86_ptr(a, 8), &v, 8); }
"#;

pub const X86_RUNTIME_C: &str = r#"
uint8_t *g_x86_mem = NULL;
uint32_t g_x86_img_va = RT_X86_IMG_VA;

typedef struct {
    uint32_t size;
    uint32_t in_use;
    uint32_t pad0;
    uint32_t pad1;
} RtX86HeapHdr;

static uint32_t g_x86_heap_brk = RT_X86_HEAP_VA;
static pthread_mutex_t g_x86_heap_mu = PTHREAD_MUTEX_INITIALIZER;

static uint32_t rt_x86_alloc(size_t n, bool zero) {
    if (n == 0) n = 1;
    size_t aligned = (n + 15u) & ~15u;
    if (aligned > (RT_X86_HEAP_END - RT_X86_HEAP_VA - 16u)) return 0;
    pthread_mutex_lock(&g_x86_heap_mu);
    uint32_t cur = RT_X86_HEAP_VA;
    while (cur < g_x86_heap_brk) {
        RtX86HeapHdr *h = (RtX86HeapHdr*)(g_x86_mem + cur);
        if (!h->in_use && h->size >= aligned) {
            h->in_use = 1;
            uint32_t va = cur + 16u;
            if (zero) memset(g_x86_mem + va, 0, aligned);
            pthread_mutex_unlock(&g_x86_heap_mu);
            return va;
        }
        cur += 16u + h->size;
    }
    if ((uint64_t)g_x86_heap_brk + 16u + (uint64_t)aligned > RT_X86_HEAP_END) {
        pthread_mutex_unlock(&g_x86_heap_mu);
        return 0;
    }
    uint32_t block = g_x86_heap_brk;
    RtX86HeapHdr *h = (RtX86HeapHdr*)(g_x86_mem + block);
    h->size = (uint32_t)aligned;
    h->in_use = 1;
    g_x86_heap_brk = block + 16u + (uint32_t)aligned;
    uint32_t va = block + 16u;
    if (zero) memset(g_x86_mem + va, 0, aligned);
    pthread_mutex_unlock(&g_x86_heap_mu);
    return va;
}

static uint32_t rt_x86_free(uint32_t va) {
    if (va < RT_X86_HEAP_VA + 16u || va >= g_x86_heap_brk) return 1;
    pthread_mutex_lock(&g_x86_heap_mu);
    RtX86HeapHdr *h = (RtX86HeapHdr*)(g_x86_mem + va - 16u);
    h->in_use = 0;
    pthread_mutex_unlock(&g_x86_heap_mu);
    return 1;
}

static uint32_t rt_x86_size(uint32_t va) {
    if (va < RT_X86_HEAP_VA + 16u || va >= g_x86_heap_brk) return 0xFFFFFFFFu;
    RtX86HeapHdr *h = (RtX86HeapHdr*)(g_x86_mem + va - 16u);
    return h->size;
}

static uint32_t rt_x86_realloc(uint32_t va, size_t n, bool zero) {
    if (va == 0) return rt_x86_alloc(n, zero);
    uint32_t old_sz = rt_x86_size(va);
    if (old_sz == 0xFFFFFFFFu) return 0;
    if (n <= old_sz) return va;
    uint32_t nv = rt_x86_alloc(n, zero);
    if (!nv) return 0;
    memcpy(g_x86_mem + nv, g_x86_mem + va, old_sz);
    rt_x86_free(va);
    return nv;
}

static void rt_x86_win32_bridge(
    CpuState *c,
    void (*api_fn)(CpuState *),
    int argc,
    int pop_bytes,
    uint32_t ptr_mask,
    uint32_t sext_mask
) {
    uint64_t frame[16];
    memset(frame, 0, sizeof(frame));
    CpuState w;
    memset(&w, 0, sizeof(w));
    uint32_t esp = (uint32_t)c->rsp;
    uint64_t args[12] = {0};
    for (int i = 0; i < argc && i < 12; i++) {
        uint32_t raw = rd32_x86(esp + (uint32_t)(i * 4));
        if ((ptr_mask & (1u << i)) && raw != 0u) {
            args[i] = (uint64_t)(uintptr_t)rt_x86_ptr(raw, 1);
        } else if (sext_mask & (1u << i)) {
            args[i] = (uint64_t)(int64_t)(int32_t)raw;
        } else {
            args[i] = (uint64_t)raw;
        }
    }
    w.rcx = args[0]; w.rdx = args[1]; w.r8 = args[2]; w.r9 = args[3];
    for (int i = 4; i < argc && i < 12; i++) frame[i] = args[i];
    w.rsp = (uint64_t)(uintptr_t)frame;
    api_fn(&w);
    c->rsp = (uint64_t)(uint32_t)(esp + (uint32_t)pop_bytes);
    c->rax = (uint64_t)(uint32_t)w.rax;
}
"#;

/// Emits a 32-bit x86 (`stdcall` / `cdecl`) adapter `void x86_<sym>(CpuState *c)`
/// bridging guest 32-bit stack arguments + guest pointers directly to the shared native macOS lowering.
pub fn emit_x86_api_wrapper(out: &mut String, sym: &str, is_stub: bool) {
    if is_stub {
        writeln!(
            out,
            "void x86_{sym}(CpuState *c) {{\n    {sym}(c);\n    c->rax = (uint32_t)c->rax;\n}}\n"
        )
        .unwrap();
        return;
    }

    // Special wrappers for 32-bit guest pointer / out-handle / heap APIs.
    match sym {
        "rt_api_heap_alloc" => {
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{\n    uint32_t esp = (uint32_t)c->rsp;\n    uint32_t flags = rd32_x86(esp + 4u), sz = rd32_x86(esp + 8u);\n    c->rsp = (uint32_t)(esp + 12u);\n    c->rax = rt_x86_alloc(sz, (flags & 8u) != 0);\n}}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_heap_realloc" => {
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{\n    uint32_t esp = (uint32_t)c->rsp;\n    uint32_t flags = rd32_x86(esp + 4u), ptr = rd32_x86(esp + 8u), sz = rd32_x86(esp + 12u);\n    c->rsp = (uint32_t)(esp + 16u);\n    c->rax = rt_x86_realloc(ptr, sz, (flags & 8u) != 0);\n}}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_heap_free" => {
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{\n    uint32_t esp = (uint32_t)c->rsp;\n    uint32_t ptr = rd32_x86(esp + 8u);\n    c->rsp = (uint32_t)(esp + 12u);\n    c->rax = rt_x86_free(ptr);\n}}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_heap_size" => {
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{\n    uint32_t esp = (uint32_t)c->rsp;\n    uint32_t ptr = rd32_x86(esp + 8u);\n    c->rsp = (uint32_t)(esp + 12u);\n    c->rax = rt_x86_size(ptr);\n}}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_virtual_alloc" => {
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{\n    uint32_t esp = (uint32_t)c->rsp;\n    uint32_t sz = rd32_x86(esp + 4u);\n    c->rsp = (uint32_t)(esp + 16u);\n    c->rax = rt_x86_alloc(sz ? sz : 4096u, true);\n}}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_virtual_free" => {
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{\n    uint32_t esp = (uint32_t)c->rsp;\n    uint32_t ptr = rd32_x86(esp + 0u);\n    c->rsp = (uint32_t)(esp + 12u);\n    c->rax = rt_x86_free(ptr);\n}}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_crt_malloc" => {
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{ c->rax = rt_x86_alloc(rd32_x86((uint32_t)c->rsp), false); }}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_crt_calloc" => {
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{ uint32_t esp = (uint32_t)c->rsp; c->rax = rt_x86_alloc((size_t)rd32_x86(esp) * (size_t)rd32_x86(esp + 4u), true); }}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_crt_realloc" => {
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{ uint32_t esp = (uint32_t)c->rsp; c->rax = rt_x86_realloc(rd32_x86(esp), rd32_x86(esp + 4u), false); }}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_crt_free" => {
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{ rt_x86_free(rd32_x86((uint32_t)c->rsp)); }}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_get_command_line_a" => {
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{ c->rax = RT_X86_CMDLINE_A_VA; }}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_get_command_line_w" => {
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{ c->rax = RT_X86_CMDLINE_W_VA; }}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_get_module_handle_a" | "rt_api_get_module_handle_w" => {
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{ uint32_t esp = (uint32_t)c->rsp; uint32_t p = rd32_x86(esp); c->rsp = (uint32_t)(esp + 4u); c->rax = (p == 0u) ? g_x86_img_va : 0u; }}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_reg_create_key_ex_a" | "rt_api_reg_create_key_ex_w" => {
            let helper = if sym.ends_with("_w") {
                "rt_win_reg_create_key_w"
            } else {
                "rt_win_reg_create_key_a"
            };
            let ptr_ty = if sym.ends_with("_w") {
                "const uint16_t*"
            } else {
                "const char*"
            };
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{\n\
    uint32_t esp = (uint32_t)c->rsp;\n\
    uint64_t hk = (uint64_t)rd32_x86(esp + 0u);\n\
    uint32_t sub_va = rd32_x86(esp + 4u), sam = rd32_x86(esp + 20u), out_va = rd32_x86(esp + 28u), disp_va = rd32_x86(esp + 32u);\n\
    uint64_t res_hk = 0; uint32_t disp = 0;\n\
    uint64_t st = {helper}(hk, sub_va ? ({ptr_ty})rt_x86_ptr(sub_va, 1) : NULL, sam, &res_hk, disp_va ? &disp : NULL);\n\
    if (st == 0 && out_va) wr32_x86(out_va, (uint32_t)res_hk);\n\
    if (st == 0 && disp_va) wr32_x86(disp_va, disp);\n\
    c->rsp = (uint32_t)(esp + 36u); c->rax = (uint32_t)st;\n}}\n"
            )
            .unwrap();
            return;
        }
        "rt_api_reg_open_key_ex_a" | "rt_api_reg_open_key_ex_w" => {
            let helper = if sym.ends_with("_w") {
                "rt_win_reg_open_key_w"
            } else {
                "rt_win_reg_open_key_a"
            };
            let ptr_ty = if sym.ends_with("_w") {
                "const uint16_t*"
            } else {
                "const char*"
            };
            writeln!(
                out,
                "void x86_{sym}(CpuState *c) {{\n\
    uint32_t esp = (uint32_t)c->rsp;\n\
    uint64_t hk = (uint64_t)rd32_x86(esp + 0u);\n\
    uint32_t sub_va = rd32_x86(esp + 4u), sam = rd32_x86(esp + 12u), out_va = rd32_x86(esp + 16u);\n\
    uint64_t res_hk = 0;\n\
    uint64_t st = {helper}(hk, sub_va ? ({ptr_ty})rt_x86_ptr(sub_va, 1) : NULL, sam, &res_hk);\n\
    if (st == 0 && out_va) wr32_x86(out_va, (uint32_t)res_hk);\n\
    c->rsp = (uint32_t)(esp + 20u); c->rax = (uint32_t)st;\n}}\n"
            )
            .unwrap();
            return;
        }
        _ => {}
    }

    // Standard Win32 stdcall / cdecl table: (argc, pop_bytes, ptr_mask, sext_mask)
    let (argc, pop, ptr_mask, sext_mask): (i32, i32, u32, u32) = match sym {
        "rt_api_exit_process"
        | "rt_api_sleep"
        | "rt_api_set_last_error"
        | "rt_api_close_handle"
        | "rt_api_get_file_type"
        | "rt_api_flush_file_buffers"
        | "rt_api_set_end_of_file"
        | "rt_api_reg_close_key"
        | "rt_api_post_quit_message"
        | "rt_api_update_window"
        | "rt_api_destroy_window"
        | "rt_api_delete_object"
        | "rt_api_get_stock_object"
        | "rt_api_create_solid_brush"
        | "rt_api_tls_free" => (1, 4, 0, 0),
        "rt_api_get_std_handle" => (1, 4, 0, 1),
        "rt_api_get_tick_count"
        | "rt_api_get_tick_count64"
        | "rt_api_get_current_process_id"
        | "rt_api_get_current_thread_id"
        | "rt_api_get_current_process"
        | "rt_api_get_current_thread"
        | "rt_api_get_last_error"
        | "rt_api_get_process_heap"
        | "rt_api_get_utf8_cp"
        | "rt_api_get_default_lcid"
        | "rt_api_tls_alloc"
        | "rt_api_create_menu"
        | "rt_api_create_popup_menu" => (0, 0, 0, 0),
        "rt_api_write_file"
        | "rt_api_read_file"
        | "rt_api_write_console_w"
        | "rt_api_read_console_w" => (5, 20, (1 << 1) | (1 << 3) | (1 << 4), 0),
        "rt_api_create_file_a" | "rt_api_create_file_w" => (7, 28, (1 << 0) | (1 << 3), 0),
        "rt_api_delete_file_a"
        | "rt_api_delete_file_w"
        | "rt_api_get_file_attributes_w"
        | "rt_api_output_debug_a"
        | "rt_api_output_debug_w" => (1, 4, 1 << 0, 0),
        "rt_api_create_directory_a" | "rt_api_create_directory_w" => (2, 8, (1 << 0) | (1 << 1), 0),
        "rt_api_get_file_size" => (2, 8, 1 << 1, 0),
        "rt_api_set_file_pointer" => (4, 16, 1 << 2, 1 << 1),
        "rt_api_terminate_process"
        | "rt_api_set_std_handle"
        | "rt_api_show_window"
        | "rt_api_enable_window"
        | "rt_api_set_menu"
        | "rt_api_select_object"
        | "rt_api_set_text_color"
        | "rt_api_set_bk_color"
        | "rt_api_set_bk_mode" => (2, 8, 0, 0),
        "rt_api_query_performance_counter"
        | "rt_api_query_performance_frequency"
        | "rt_api_get_system_time_as_file_time"
        | "rt_api_get_system_time"
        | "rt_api_get_system_info"
        | "rt_api_get_startup_info_w"
        | "rt_api_translate_message"
        | "rt_api_dispatch_message" => (1, 4, 1 << 0, 0),
        "rt_api_message_box_a" | "rt_api_message_box_w" => (4, 16, (1 << 1) | (1 << 2), 0),
        "rt_api_get_current_directory_a" | "rt_api_get_current_directory_w" => (2, 8, 1 << 1, 0),
        "rt_api_set_current_directory_a" | "rt_api_set_current_directory_w" => (1, 4, 1 << 0, 0),
        "rt_api_get_env_a" => (3, 12, (1 << 0) | (1 << 1), 0),
        "rt_api_reg_query_value_ex_a" | "rt_api_reg_query_value_ex_w" => {
            (6, 24, (1 << 1) | (1 << 3) | (1 << 4) | (1 << 5), 0)
        }
        "rt_api_reg_set_value_ex_a" | "rt_api_reg_set_value_ex_w" => {
            (6, 24, (1 << 1) | (1 << 4), 0)
        }
        "rt_api_reg_delete_value_a"
        | "rt_api_reg_delete_value_w"
        | "rt_api_reg_delete_key_a"
        | "rt_api_reg_delete_key_w" => (2, 8, 1 << 1, 0),
        "rt_api_crt_strlen" | "rt_api_crt_puts" | "rt_api_crt_atoi" => (1, 0, 1 << 0, 0),
        "rt_api_crt_putchar" | "rt_api_crt_exit" => (1, 0, 0, 0),
        "rt_api_crt_abort" => (0, 0, 0, 0),
        "rt_api_crt_strcmp" | "rt_api_crt_strcpy" => (2, 0, (1 << 0) | (1 << 1), 0),
        "rt_api_crt_memcpy" | "rt_api_crt_memmove" | "rt_api_crt_memcmp" | "rt_api_crt_strncmp" => {
            (3, 0, (1 << 0) | (1 << 1), 0)
        }
        "rt_api_crt_memset" => (3, 0, 1 << 0, 0),
        "rt_api_return_zero" | "rt_api_return_one" => (0, 0, 0, 0),
        _ => (4, 16, 0, 0),
    };

    writeln!(
        out,
        "void x86_{sym}(CpuState *c) {{\n    rt_x86_win32_bridge(c, {sym}, {argc}, {pop}, 0x{ptr_mask:x}u, 0x{sext_mask:x}u);\n}}\n"
    )
    .unwrap();
}
