//! Hand-written x86 adapters for lowerings that build guest data with pointer-sized fields
//! (the C runtime's argv and environment vectors, exit tables, `lconv`), read x87 state
//! (`_ftol`), or pick the meaning of an argument from another one (FormatMessage,
//! GetModuleHandleEx). The C helpers they call are in the x86 part of `crt/core.c`.

/// The body of `void x86_<sym>(CpuState *c)` for the hand-written adapters this module owns.
pub fn custom_adapter(sym: &str) -> Option<String> {
    // C runtime adapters are cdecl: they read their arguments and leave them on the stack.
    let arg = |i: u32| format!("rd32_x86((uint32_t)c->rsp + {}u)", 4 * i);
    let ret_va = |expr: &str| format!("    c->rax = rt_x86_va_of({expr});\n");
    let body: String = match sym {
        "rt_api_init_slist_head" => {
            // SLIST_HEADER is 8 bytes on x86; the native lowering would write 16.
            "    uint32_t esp = (uint32_t)c->rsp; uint32_t va = rd32_x86(esp); c->rsp = (uint32_t)(esp + 4u);\n    if (va) memset(rt_x86_ptr(va, 8), 0, 8);\n".into()
        }
        "rt_api_format_message_a" | "rt_api_format_message_w" => {
            let wide = sym.ends_with("_w");
            let unit = if wide { 2 } else { 1 };
            format!(
                "    uint32_t esp = (uint32_t)c->rsp;\n    uint32_t a[7]; for (int i = 0; i < 7; i++) a[i] = rd32_x86(esp + 4u * (uint32_t)i);\n    c->rsp = (uint32_t)(esp + 28u);\n    uint32_t flags = a[0];\n    uint64_t src = (flags & 0x400u) ? rt_x86_str(a[1], {unit}u) : ((flags & 0x800u) && a[1]) ? rt_x86_hmod_in(a[1]) : 0;\n    /* Insert arguments: a va_list or (FORMAT_MESSAGE_ARGUMENT_ARRAY) an array of 4-byte slots,\n       widened for the lowering, which reads 8-byte slots and treats string inserts as x86\n       addresses. shortcut: a 64-bit insert (%1!I64d!) in a va_list takes one slot, not two;\n       count slots per insert format if an app passes one. */\n    uint64_t args[99]; uint64_t argp = 0;\n    if (a[6] && !(flags & 0x200u)) {{\n        uint32_t base = (flags & 0x2000u) ? a[6] : rd32_x86(a[6]);\n        for (uint32_t i = 0; i < 99; i++) args[i] = (base && (uint64_t)base + 4u * i + 4u <= RT_X86_ARENA_SIZE) ? rd32_x86(base + 4u * i) : 0;\n        argp = (uint64_t)(uintptr_t)args; flags |= 0x2000u;\n    }}\n    uint64_t slot = 0;\n    void *buf = (flags & 0x100u) ? (a[4] ? (rt_x86_ptr(a[4], 4), (void *)&slot) : NULL) : (void *)(uintptr_t)rt_x86_buf(a[4], (uint64_t)a[5] * {unit}u);\n    uint32_t saved = g_x86_cb_esp; g_x86_cb_esp = esp;\n    uint64_t r = rt_win_format_message(flags, src, a[2], a[3], buf, a[5], argp, {wide});\n    g_x86_cb_esp = saved;\n    if (r && (flags & 0x100u) && a[4]) wr32_x86(a[4], rt_x86_ptr_out(slot));\n    c->rax = (uint32_t)r;\n"
            )
        }
        "rt_api_get_module_handle_ex_w" => {
            // With GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS the name is an address in the module.
            "    uint32_t esp = (uint32_t)c->rsp;\n    uint32_t flags = rd32_x86(esp), name = rd32_x86(esp + 4u), out_va = rd32_x86(esp + 8u);\n    c->rsp = (uint32_t)(esp + 12u);\n    uint64_t h = 0;\n    uint64_t n = (flags & 4u) ? rt_x86_addr(name) : rt_x86_str(name, 2u);\n    if (out_va) rt_x86_ptr(out_va, 4);\n    uint64_t r = rt_win_get_module_handle_ex_w(flags, (const uint16_t *)(uintptr_t)n, out_va ? &h : NULL);\n    if (out_va) wr32_x86(out_va, rt_x86_ptr_out(h));\n    c->rax = (uint32_t)r;\n".into()
        }
        "rt_api_is_processor_feature_present" => {
            // The answer follows the x86 CPUID, so it reports exactly what the lifter implements.
            "    uint32_t esp = (uint32_t)c->rsp; uint32_t f = rd32_x86(esp); c->rsp = (uint32_t)(esp + 4u);\n    CpuState q; memset(&q, 0, sizeof(q)); q.rax = 1; rt_x86_cpuid(&q);\n    uint32_t d = (uint32_t)q.rdx, cx = (uint32_t)q.rcx;\n    switch (f) {\n    case 2: c->rax = (d >> 8) & 1u; break;   /* PF_COMPARE_EXCHANGE_DOUBLE: CMPXCHG8B */\n    case 3: c->rax = (d >> 23) & 1u; break;  /* PF_MMX_INSTRUCTIONS_AVAILABLE */\n    case 6: c->rax = (d >> 25) & 1u; break;  /* PF_XMMI_INSTRUCTIONS_AVAILABLE: SSE */\n    case 8: c->rax = (d >> 4) & 1u; break;   /* PF_RDTSC_INSTRUCTION_AVAILABLE */\n    case 10: c->rax = (d >> 26) & 1u; break; /* PF_XMMI64_INSTRUCTIONS_AVAILABLE: SSE2 */\n    case 12: c->rax = 1; break;              /* PF_NX_ENABLED */\n    case 13: c->rax = cx & 1u; break;        /* PF_SSE3_INSTRUCTIONS_AVAILABLE */\n    case 23: c->rax = 1; break;              /* PF_FASTFAIL_AVAILABLE */\n    case 36: c->rax = (cx >> 9) & 1u; break; /* PF_SSSE3_INSTRUCTIONS_AVAILABLE */\n    case 37: c->rax = (cx >> 19) & 1u; break; /* PF_SSE4_1_INSTRUCTIONS_AVAILABLE */\n    case 38: c->rax = (cx >> 20) & 1u; break; /* PF_SSE4_2_INSTRUCTIONS_AVAILABLE */\n    default: c->rax = 0; break;\n    }\n".into()
        }
        // ---------------- C runtime: startup data ----------------
        "rt_api_crt___getmainargs" | "rt_api_crt___wgetmainargs" => {
            let (argv, env) = if sym.ends_with("wgetmainargs") {
                ("wargv", "wenviron")
            } else {
                ("argv", "environ_")
            };
            format!(
                "    uint32_t p_argc = {}, p_argv = {}, p_env = {};\n    if (p_argc) wr32_x86(p_argc, (uint32_t)g_x86_crt->argc);\n    if (p_argv) wr32_x86(p_argv, g_x86_crt->{argv});\n    if (p_env) wr32_x86(p_env, g_x86_crt->{env});\n    c->rax = 0;\n",
                arg(0),
                arg(1),
                arg(2)
            )
        }
        "rt_api_crt___p___argc" => ret_va("&g_x86_crt->argc"),
        "rt_api_crt___p___argv" => ret_va("&g_x86_crt->argv"),
        "rt_api_crt___p___wargv" => ret_va("&g_x86_crt->wargv"),
        "rt_api_crt___p__environ" => ret_va("&g_x86_crt->environ_"),
        "rt_api_crt___p__wenviron" => ret_va("&g_x86_crt->wenviron"),
        "rt_api_crt___p___initenv" => ret_va("&g_x86_crt->initenv"),
        "rt_api_crt___p___winitenv" => ret_va("&g_x86_crt->winitenv"),
        "rt_api_crt___p__acmdln" => ret_va("&g_x86_crt->acmdln"),
        "rt_api_crt___p__wcmdln" => ret_va("&g_x86_crt->wcmdln"),
        "rt_api_crt___p__pgmptr" => ret_va("&g_x86_crt->pgmptr"),
        "rt_api_crt___p__wpgmptr" => ret_va("&g_x86_crt->wpgmptr"),
        // The x86 slots hold guest pointers to the tables (the native globals are host pointers).
        "rt_api_crt___p__pctype" => ret_va("&g_x86_crt->pctype"),
        "rt_api_crt___p__pwctype" => ret_va("&g_x86_crt->pwctype"),
        "rt_api_crt___p__tzname" | "rt_api_crt___tzname" => ret_va("g_x86_crt->tzname"),
        "rt_api_crt___sys_errlist" => "    c->rax = g_x86_crt->errlist;\n".into(),
        "rt_api_crt__get_initial_narrow_environment" => {
            "    c->rax = g_x86_crt->initenv;\n".into()
        }
        "rt_api_crt__get_initial_wide_environment" => "    c->rax = g_x86_crt->winitenv;\n".into(),
        "rt_api_crt__get_pgmptr"
        | "rt_api_crt__get_wpgmptr"
        | "rt_api_crt__get_environ"
        | "rt_api_crt__get_wenviron" => {
            let field = match sym {
                "rt_api_crt__get_pgmptr" => "pgmptr",
                "rt_api_crt__get_wpgmptr" => "wpgmptr",
                "rt_api_crt__get_environ" => "environ_",
                _ => "wenviron",
            };
            format!(
                "    uint32_t out_va = {};\n    if (!out_va) {{ g_crt_errno = RT_WEINVAL; c->rax = RT_WEINVAL; return; }}\n    wr32_x86(out_va, g_x86_crt->{field}); c->rax = 0;\n",
                arg(0)
            )
        }
        // ---------------- C runtime: initializer and exit tables (4-byte entries) ----------------
        "rt_api_crt__initterm" => format!(
            "    uint32_t p = {}, end = {};\n    for (; p < end; p += 4u) {{ uint32_t fn = rd32_x86(p); if (fn) rt_x86_guest_call(fn, 0, NULL); }}\n",
            arg(0),
            arg(1)
        ),
        "rt_api_crt__initterm_e" => format!(
            "    uint32_t p = {}, end = {};\n    for (; p < end; p += 4u) {{ uint32_t fn = rd32_x86(p); if (fn) {{ uint32_t r = rt_x86_guest_call(fn, 0, NULL); if (r) {{ c->rax = r; return; }} }} }}\n    c->rax = 0;\n",
            arg(0),
            arg(1)
        ),
        "rt_api_crt___dllonexit" => format!(
            "    c->rax = rt_x86_crt_dllonexit({}, {}, {});\n",
            arg(0),
            arg(1),
            arg(2)
        ),
        "rt_api_crt__initialize_onexit_table" => {
            format!("    c->rax = rt_x86_crt_onexit_init({});\n", arg(0))
        }
        "rt_api_crt__register_onexit_function" => format!(
            "    c->rax = rt_x86_crt_onexit_push({}, {});\n",
            arg(0),
            arg(1)
        ),
        "rt_api_crt__execute_onexit_table" => {
            format!("    c->rax = rt_x86_crt_onexit_run({});\n", arg(0))
        }
        // The lifter emits setjmp in the calling function; a call through a pointer can't work.
        "rt_api_crt_setjmp" => {
            "    (void)c; rt_trap(\"setjmp was called through a function pointer\");\n".into()
        }
        "rt_api_crt_localeconv" => "    c->rax = rt_x86_crt_localeconv();\n".into(),
        // _ftol, _ftol2 and _ftol2_sse pop ST(0) and return it truncated to a 64-bit integer in
        // EDX:EAX; out-of-range values give the integer indefinite 0x8000000000000000.
        "rt_api_crt__ftol" | "rt_api_crt__ftol2" | "rt_api_crt__ftol2_sse" => {
            "    RtF80 v = rt_x87_pop();\n    uint64_t r = rt_x87l_to_int(v, 64, 1);\n    c->rax = (uint32_t)r; c->rdx = (uint32_t)(r >> 32);\n".into()
        }
        // Exceptions (eh/seh_x86.c and eh/msvc_x86.c). The kernel32 and ntdll ones are stdcall
        // and pop their arguments there; the C runtime's are cdecl, except _CxxThrowException.
        "rt_api_eh_raise_exception" => "    rt_eh_x86_api_raise_exception(c);\n".into(),
        "rt_api_eh_rtl_raise_exception" => "    rt_eh_x86_api_rtl_raise_exception(c);\n".into(),
        "rt_api_eh_unwind" => "    rt_eh_x86_api_unwind(c);\n".into(),
        "rt_api_eh_capture_context" => "    rt_eh_x86_api_capture_context(c);\n".into(),
        "rt_api_eh_restore_context" => "    rt_eh_x86_api_restore_context(c);\n".into(),
        "rt_api_eh_debug_break" => "    rt_eh_x86_api_debug_break(c);\n".into(),
        "rt_api_eh_pc_to_file_header" => "    rt_eh_x86_api_pc_to_file_header(c);\n".into(),
        "rt_api_eh_capture_stack_back_trace" => {
            "    rt_eh_x86_api_capture_stack_back_trace(c);\n".into()
        }
        "rt_api_eh_set_unhandled_filter" => "    rt_eh_x86_api_set_unhandled_filter(c);\n".into(),
        "rt_api_eh_unhandled_filter" => "    rt_eh_x86_api_unhandled_filter(c);\n".into(),
        "rt_api_eh_add_veh" => "    rt_eh_x86_api_add_vectored(c, &g_eh_veh);\n".into(),
        "rt_api_eh_add_vch" => "    rt_eh_x86_api_add_vectored(c, &g_eh_vch);\n".into(),
        "rt_api_eh_remove_veh" => "    rt_eh_x86_api_remove_vectored(c, &g_eh_veh);\n".into(),
        "rt_api_eh_remove_vch" => "    rt_eh_x86_api_remove_vectored(c, &g_eh_vch);\n".into(),
        "rt_api_crt__except_handler3" => "    rt_eh_x86_api_except_handler3(c);\n".into(),
        "rt_api_crt__except_handler4_common" => {
            "    rt_eh_x86_api_except_handler4_common(c);\n".into()
        }
        "rt_api_crt__global_unwind2" => "    rt_eh_x86_api_global_unwind2(c);\n".into(),
        "rt_api_crt__local_unwind2" => "    rt_eh_x86_api_local_unwind2(c);\n".into(),
        "rt_api_crt__local_unwind4" => "    rt_eh_x86_api_local_unwind4(c);\n".into(),
        "rt_api_crt_cxx_frame_handler" => "    rt_eh_x86_api_cxx_frame_handler(c);\n".into(),
        "rt_api_crt_cxx_throw" => "    rt_eh_x86_api_cxx_throw(c);\n".into(),
        "rt_api_crt_longjmp" => "    rt_eh_x86_api_longjmp(c);\n".into(),
        "rt_api_crt___current_exception" => "    c->rax = rt_x86_cur_exc_slot();\n".into(),
        "rt_api_crt___current_exception_context" => {
            "    c->rax = rt_x86_cur_exc_slot() + 4u;\n".into()
        }
        "rt_api_crt___uncaught_exception" | "rt_api_crt___uncaught_exceptions" => {
            "    c->rax = (uint32_t)g_x86_cxx_uncaught;\n".into()
        }
        // type_info::~type_info (thiscall, ECX = this) frees the cached undecorated name at +4.
        "rt_api_crt_type_info_dtor" => {
            "    uint32_t self = (uint32_t)c->rcx;\n    if (self) { uint32_t name = rd32_x86(self + 4u); if (name) { rt_x86_free(name); wr32_x86(self + 4u, 0); } }\n".into()
        }
        _ => return None,
    };
    Some(body)
}
