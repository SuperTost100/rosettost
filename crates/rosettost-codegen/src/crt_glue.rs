//! The Windows C runtime: native glue (`crt/*.c`) and one lowering body per catalog symbol
//! (`rosettost_ir::crt_entries`). Bodies read Win64 arguments through the `RT_A`/`RT_P`/`RT_I`
//! helpers in `crt/core.c`, which also serve ARM64 guests through `rt_arm64_call_api`.

use rosettost_ir::{CRT_DATA_PREFIX, Feature, TranslatedModule};
use std::borrow::Cow;
use std::fmt::Write as _;

/// Declarations lifted code needs (setjmp support), emitted into the common header.
pub const CRT_HEADER_H: &str = include_str!("crt/header.h");

/// The CRT glue, emitted once after the other glue modules it builds on.
pub const CRT_GLUE_C: &[&str] = &[
    include_str!("crt/core.c"),
    include_str!("crt/strings.c"),
    include_str!("crt/stdio.c"),
    include_str!("crt/time.c"),
    include_str!("crt/format.c"),
    include_str!("crt/misc.c"),
    include_str!("crt/msvcp60.c"),
];

/// True when the module links the CRT glue.
pub fn uses_crt(module: &TranslatedModule) -> bool {
    module.required_features.contains(&Feature::Crt)
}

/// Writes the IAT patches for data exports (`_iob`, `__argv`, ...): each slot gets the address of
/// the native variable instead of a call sentinel. Runs in `main` after the sentinel writes.
pub fn emit_data_import_patches(out: &mut String, module: &TranslatedModule) {
    for (&iat_rva, imp) in &module.iat_lowerings {
        if let Some(name) = imp.lowering_symbol.strip_prefix(CRT_DATA_PREFIX) {
            let expr = data_address(name).unwrap_or("0");
            writeln!(
                out,
                "    wr64(g_image_base + 0x{iat_rva:x}ULL, (uint64_t)(uintptr_t)({expr}));"
            )
            .unwrap();
        }
    }
}

/// x86 version of [`emit_data_import_patches`]: each slot gets the guest address of an
/// x86-sized object in the arena (see `RtX86CrtData` in `crt/core.c`).
pub fn emit_data_import_patches_x86(out: &mut String, module: &TranslatedModule) {
    for (&iat_rva, imp) in &module.iat_lowerings {
        if let Some(name) = imp.lowering_symbol.strip_prefix(CRT_DATA_PREFIX) {
            let expr = data_va_x86(name).unwrap_or("0u");
            writeln!(
                out,
                "    wr32_x86(g_x86_img_va + 0x{iat_rva:x}u, (uint32_t)({expr}));"
            )
            .unwrap();
        }
    }
}

fn data_va_x86(name: &str) -> Option<&'static str> {
    Some(match name {
        "__argc" => "rt_x86_va_of(&g_x86_crt->argc)",
        "__argv" => "rt_x86_va_of(&g_x86_crt->argv)",
        "__wargv" => "rt_x86_va_of(&g_x86_crt->wargv)",
        "_environ" => "rt_x86_va_of(&g_x86_crt->environ_)",
        "_wenviron" => "rt_x86_va_of(&g_x86_crt->wenviron)",
        "__initenv" => "rt_x86_va_of(&g_x86_crt->initenv)",
        "__winitenv" => "rt_x86_va_of(&g_x86_crt->winitenv)",
        "_acmdln" => "rt_x86_va_of(&g_x86_crt->acmdln)",
        "_wcmdln" => "rt_x86_va_of(&g_x86_crt->wcmdln)",
        "_pgmptr" => "rt_x86_va_of(&g_x86_crt->pgmptr)",
        "_wpgmptr" => "rt_x86_va_of(&g_x86_crt->wpgmptr)",
        "_fmode" => "rt_x86_va_of(&g_x86_crt->fmode)",
        "_commode" => "rt_x86_va_of(&g_x86_crt->commode)",
        "_iob" => "rt_x86_va_of(g_crt_iob)",
        "_pctype" => "rt_x86_va_of(&g_x86_crt->pctype)",
        "_pwctype" => "rt_x86_va_of(&g_x86_crt->pwctype)",
        "_ctype" => "rt_x86_va_of(g_x86_crt->ctype)",
        "_mbctype" => "rt_x86_va_of(g_x86_crt->mbctype)",
        "__mb_cur_max" => "rt_x86_va_of(&g_x86_crt->mb_cur_max)",
        "_sys_errlist" => "g_x86_crt->errlist",
        "_sys_nerr" => "rt_x86_va_of(&g_x86_crt->nerr)",
        "_timezone" => "rt_x86_va_of(&g_x86_crt->timezone)",
        "_daylight" => "rt_x86_va_of(&g_x86_crt->daylight)",
        "_dstbias" => "rt_x86_va_of(&g_x86_crt->dstbias)",
        "_tzname" => "rt_x86_va_of(g_x86_crt->tzname)",
        "_HUGE" => "rt_x86_va_of(&g_x86_crt->huge)",
        "_adjust_fdiv" => "rt_x86_va_of(&g_x86_crt->adjust_fdiv)",
        _ => return None,
    })
}

fn data_address(name: &str) -> Option<&'static str> {
    Some(match name {
        "__argc" => "&g_crt_argc",
        "__argv" => "&g_crt_argv",
        "__wargv" => "&g_crt_wargv",
        "_environ" => "&g_crt_environ",
        "_wenviron" => "&g_crt_wenviron",
        "__initenv" => "&g_crt_initenv",
        "__winitenv" => "&g_crt_winitenv",
        "_acmdln" => "&g_crt_acmdln",
        "_wcmdln" => "&g_crt_wcmdln",
        "_pgmptr" => "&g_crt_pgmptr",
        "_wpgmptr" => "&g_crt_wpgmptr",
        "_fmode" => "&g_crt_fmode",
        "_commode" => "&g_crt_commode",
        "_iob" => "g_crt_iob",
        "__pioinfo" => "rt_crt_pioinfo()",
        "_pctype" => "&g_crt_pctype",
        "_pwctype" => "&g_crt_pwctype",
        "_ctype" => "g_crt_ctype",
        "_mbctype" => "g_crt_mbctype",
        "__mb_cur_max" => "&g_crt_mb_cur_max",
        "_sys_errlist" => "g_crt_errlist",
        "_sys_nerr" => "&g_crt_nerr",
        "_timezone" => "&g_crt_timezone",
        "_daylight" => "&g_crt_daylight",
        "_dstbias" => "&g_crt_dstbias",
        "_tzname" => "g_crt_tzname",
        "_HUGE" => "&g_crt_huge",
        "msvcp60_npos" => "&g_msvcp60_npos",
        "msvcp60_nullstr" => "&g_msvcp60_nullstr",
        _ => return None,
    })
}

/// Emits the lowering for `sym` when it is a CRT symbol. Returns false for other symbols.
pub fn emit_crt_api_fn(out: &mut String, sym: &str) -> bool {
    let Some(body) = crt_body(sym) else {
        return false;
    };
    writeln!(
        out,
        "void {sym}(CpuState *c) {{\n    (void)c;\n    {body}\n}}\n"
    )
    .unwrap();
    true
}

const MATH_D_D: &[&str] = &[
    "acos",
    "asin",
    "atan",
    "cos",
    "sin",
    "tan",
    "cosh",
    "sinh",
    "tanh",
    "acosh",
    "asinh",
    "atanh",
    "exp",
    "exp2",
    "expm1",
    "log",
    "log10",
    "log1p",
    "log2",
    "logb",
    "sqrt",
    "cbrt",
    "ceil",
    "floor",
    "round",
    "trunc",
    "rint",
    "nearbyint",
    "erf",
    "erfc",
    "tgamma",
    "lgamma",
    "fabs",
];
const MATH_DD_D: &[&str] = &[
    "atan2",
    "pow",
    "hypot",
    "fmod",
    "fdim",
    "fmax",
    "fmin",
    "remainder",
    "copysign",
    "nextafter",
];

/// Body of a math function: the host libm call between a save and check of the FP exception
/// flags, so domain and range errors set Windows errno (EDOM, ERANGE) as the Windows CRT does.
fn math_call(expr: &str, ret: &str) -> String {
    format!(
        "int _before = fetestexcept(FE_ALL_EXCEPT); feclearexcept(FE_ALL_EXCEPT); \
         {ret}(c, {expr}); rt_crt_math_errno(_before);"
    )
}

fn crt_body(sym: &str) -> Option<Cow<'static, str>> {
    let name = sym.strip_prefix("rt_api_crt_");
    if sym.starts_with(CRT_DATA_PREFIX) {
        // Data exports get an address in their IAT slot; reaching this means a call through it.
        return Some(Cow::Borrowed(
            "rt_trap(\"a CRT data export was called as a function\");",
        ));
    }
    let name = name?;
    // libm families
    if MATH_D_D.contains(&name) {
        return Some(math_call(&format!("{name}(rt_crt_fd(c, 0, 0))"), "rt_crt_ret_d").into());
    }
    if MATH_DD_D.contains(&name) {
        return Some(
            math_call(
                &format!("{name}(rt_crt_fd(c, 0, 0), rt_crt_fd(c, 1, 1))"),
                "rt_crt_ret_d",
            )
            .into(),
        );
    }
    if let Some(base) = name.strip_suffix('f')
        && (MATH_D_D.contains(&base) || MATH_DD_D.contains(&base) || base == "fma")
    {
        let args = if MATH_D_D.contains(&base) {
            "rt_crt_ff(c, 0, 0)"
        } else if base == "fma" {
            "rt_crt_ff(c, 0, 0), rt_crt_ff(c, 1, 1), rt_crt_ff(c, 2, 2)"
        } else {
            "rt_crt_ff(c, 0, 0), rt_crt_ff(c, 1, 1)"
        };
        return Some(math_call(&format!("{name}({args})"), "rt_crt_ret_f").into());
    }
    if let Some(mask) = ctype_mask(name) {
        return Some(format!("RT_RETI(rt_crt_isctype(RT_I(0), {mask}));").into());
    }
    if let Some(mask) = name.strip_prefix("isw").and_then(ctype_mask_w) {
        return Some(format!("RT_RETI(rt_crt_iswctype((uint16_t)RT_A(0), {mask}));").into());
    }
    if let Some(body) = name.strip_prefix("msvcp60_").and_then(msvcp60_body) {
        return Some(body.into());
    }
    let body: &'static str = match name {
        // ---------------- startup and exit ----------------
        "__getmainargs" => {
            "if (RT_A(0)) wr32(RT_A(0), (uint32_t)g_crt_argc); if (RT_A(1)) wr64(RT_A(1), (uint64_t)(uintptr_t)g_crt_argv); \
             if (RT_A(2)) wr64(RT_A(2), (uint64_t)(uintptr_t)g_crt_environ); RT_RETI(0);"
        }
        "__wgetmainargs" => {
            "if (RT_A(0)) wr32(RT_A(0), (uint32_t)g_crt_argc); if (RT_A(1)) wr64(RT_A(1), (uint64_t)(uintptr_t)g_crt_wargv); \
             if (RT_A(2)) wr64(RT_A(2), (uint64_t)(uintptr_t)g_crt_wenviron); RT_RETI(0);"
        }
        "_configure_narrow_argv"
        | "_configure_wide_argv"
        | "_initialize_narrow_environment"
        | "_initialize_wide_environment"
        | "__lconv_init" => "RT_RETI(0);",
        "__p___argc" => "RT_RETP(&g_crt_argc);",
        "__p___argv" => "RT_RETP(&g_crt_argv);",
        "__p___wargv" => "RT_RETP(&g_crt_wargv);",
        "__p__environ" => "RT_RETP(&g_crt_environ);",
        "__p__wenviron" => "RT_RETP(&g_crt_wenviron);",
        "__p___initenv" => "RT_RETP(&g_crt_initenv);",
        "__p___winitenv" => "RT_RETP(&g_crt_winitenv);",
        "_get_environ" => {
            "if (!RT_A(0)) { rt_crt_invalid_param(c, RT_WEINVAL); RT_RETI(RT_WEINVAL); return; } wr64(RT_A(0), (uint64_t)(uintptr_t)g_crt_environ); RT_RETI(0);"
        }
        "_get_wenviron" => {
            "if (!RT_A(0)) { rt_crt_invalid_param(c, RT_WEINVAL); RT_RETI(RT_WEINVAL); return; } wr64(RT_A(0), (uint64_t)(uintptr_t)g_crt_wenviron); RT_RETI(0);"
        }
        "_get_initial_narrow_environment" => "RT_RETP(g_crt_initenv);",
        "_get_initial_wide_environment" => "RT_RETP(g_crt_winitenv);",
        "_get_narrow_winmain_command_line" => "RT_RETP(rt_crt_skip_program_name(g_crt_acmdln));",
        "_get_wide_winmain_command_line" => "RT_RETP(rt_crt_skip_program_name_w(g_crt_wcmdln));",
        "__p__acmdln" => "RT_RETP(&g_crt_acmdln);",
        "__p__wcmdln" => "RT_RETP(&g_crt_wcmdln);",
        "__p__pgmptr" => "RT_RETP(&g_crt_pgmptr);",
        "__p__wpgmptr" => "RT_RETP(&g_crt_wpgmptr);",
        "_get_pgmptr" => {
            "if (!RT_A(0)) { RT_RETI(RT_WEINVAL); return; } wr64(RT_A(0), (uint64_t)(uintptr_t)g_crt_pgmptr); RT_RETI(0);"
        }
        "_get_wpgmptr" => {
            "if (!RT_A(0)) { RT_RETI(RT_WEINVAL); return; } wr64(RT_A(0), (uint64_t)(uintptr_t)g_crt_wpgmptr); RT_RETI(0);"
        }
        "_initterm" => {
            "for (uint64_t p = RT_A(0), end = RT_A(1); p < end; p += 8) { uint64_t fn = rd64(p); if (fn) rt_crt_call0(c, fn); }"
        }
        "_initterm_e" => {
            "uint64_t end = RT_A(1); for (uint64_t p = RT_A(0); p < end; p += 8) { uint64_t fn = rd64(p); \
             if (fn) { int r = (int)(int32_t)(uint32_t)rt_crt_call0(c, fn); if (r) { RT_RETI(r); return; } } } RT_RETI(0);"
        }
        "atexit" | "_crt_atexit" => {
            "RT_RETI(rt_crt_fnlist_push(&g_crt_atexit_list, RT_A(0)) ? 0 : -1);"
        }
        "_onexit" => "RT_RET(rt_crt_fnlist_push(&g_crt_atexit_list, RT_A(0)) ? RT_A(0) : 0);",
        "_crt_at_quick_exit" => "RT_RETI(rt_crt_fnlist_push(&g_crt_quick_list, RT_A(0)) ? 0 : -1);",
        "__dllonexit" => "RT_RET(rt_crt_dllonexit(RT_A(0), RT_A(1), RT_A(2)));",
        "_register_onexit_function" => "RT_RETI(rt_crt_onexit_table_push(RT_A(0), RT_A(1)));",
        "_initialize_onexit_table" => "RT_RETI(rt_crt_onexit_table_init(RT_A(0)));",
        "_execute_onexit_table" => "RT_RETI(rt_crt_onexit_table_run(c, RT_A(0)));",
        "_register_thread_local_exe_atexit_callback" => "g_crt_tls_exe_atexit_cb = RT_A(0);",
        "quick_exit" => {
            "rt_crt_fnlist_run(c, &g_crt_quick_list); rt_run_exit_hook(); _exit(RT_I(0));"
        }
        "_Exit" => "rt_run_exit_hook(); _exit(RT_I(0));",
        "_cexit" => "rt_crt_cexit(c);",
        "_c_exit" => "fflush(NULL);",
        "_amsg_exit" => {
            "char m[32]; snprintf(m, sizeof(m), \"R60%02d\", RT_I(0)); rt_crt_runtime_error(m, 255);"
        }
        "__set_app_type" | "__crtSetUnhandledExceptionFilter" => "(void)0;",
        "__setusermatherr" => {
            "/* shortcut: the handler is accepted but never called; math errors only set errno. */ (void)0;"
        }
        "_set_new_mode" => {
            "static int mode = 0; int old = mode; if (RT_I(0) != 0 && RT_I(0) != 1) { rt_crt_invalid_param(c, RT_WEINVAL); RT_RETI(-1); return; } mode = RT_I(0); RT_RETI(old);"
        }
        "_query_new_mode" => "RT_RETI(0);",
        "_set_new_handler" => "static uint64_t h = 0; uint64_t old = h; h = RT_A(0); RT_RET(old);",
        "_callnewh" => "RT_RETI(0);",
        "_configthreadlocale" => {
            "static _Thread_local int mode = 2; int old = mode; int t = RT_I(0); \
             if (t == 1 || t == 2) mode = t; else if (t != 0 && t != -1) { rt_crt_invalid_param(c, RT_WEINVAL); RT_RETI(-1); return; } RT_RETI(old);"
        }
        "_set_invalid_parameter_handler" => {
            "RT_RET(__atomic_exchange_n(&g_crt_invalid_param_handler, RT_A(0), __ATOMIC_SEQ_CST));"
        }
        "_get_invalid_parameter_handler" => "RT_RET(g_crt_invalid_param_handler);",
        "_set_thread_local_invalid_parameter_handler" => {
            "uint64_t old = g_crt_tl_invalid_param_handler; g_crt_tl_invalid_param_handler = RT_A(0); RT_RET(old);"
        }
        "_get_thread_local_invalid_parameter_handler" => "RT_RET(g_crt_tl_invalid_param_handler);",
        "_invalid_parameter_noinfo" => "rt_crt_invalid_param(c, RT_WEINVAL);",
        "_invalid_parameter_noinfo_noreturn" | "_invoke_watson" => {
            "rt_crt_invalid_param(c, RT_WEINVAL); rt_trap(\"the CRT found an invalid parameter and ends the process (fast fail)\");"
        }
        "_seh_filter_exe" => {
            "RT_RETI(0); /* EXCEPTION_CONTINUE_SEARCH: filters only run during exception dispatch */"
        }
        "__p__fmode" => "RT_RETP(&g_crt_fmode);",
        "__p__commode" => "RT_RETP(&g_crt_commode);",
        "_set_fmode" => {
            "int m = RT_I(0); if (m != 0x4000 && m != 0x8000 && m != 0x10000 && m != 0x20000 && m != 0x40000) { rt_crt_invalid_param(c, RT_WEINVAL); RT_RETI(RT_WEINVAL); return; } g_crt_fmode = m; RT_RETI(0);"
        }
        "_get_fmode" => {
            "if (!RT_A(0)) { RT_RETI(RT_WEINVAL); return; } wr32(RT_A(0), (uint32_t)g_crt_fmode); RT_RETI(0);"
        }
        "_setmaxstdio" => {
            "int n = RT_I(0); if (n < 20 || n > RT_CRT_MAX_FILES) { rt_crt_fail(RT_WEINVAL); RT_RETI(-1); } else RT_RETI(n);"
        }
        "_getmaxstdio" => "RT_RETI(RT_CRT_MAX_FILES);",
        "_set_abort_behavior" => {
            "static uint32_t b = 3; uint32_t old = b; b = (b & ~RT_U(1)) | (RT_U(0) & RT_U(1)); RT_RET(old);"
        }
        "_set_error_mode" => {
            "static int m = 0; int old = m; if (RT_I(0) >= 0 && RT_I(0) <= 2) m = RT_I(0); RT_RETI(RT_I(0) == 3 ? m : old);"
        }
        "__threadid" => "RT_RET(rt_thread_id());",
        "__threadhandle" => "RT_RET((uint64_t)-2LL);",
        "_getpid" => "RT_RETI(getpid());",
        "_lock" => "rt_crt_lock(RT_I(0), true);",
        "_unlock" => "rt_crt_lock(RT_I(0), false);",
        // ---------------- floating-point control ----------------
        "_controlfp" | "_control87" => "RT_RET(rt_crt_controlfp(RT_U(0), RT_U(1)));",
        "_controlfp_s" => {
            "uint32_t cw = rt_crt_controlfp(RT_U(1), RT_U(2)); if (RT_A(0)) wr32(RT_A(0), cw); RT_RETI(0);"
        }
        "__control87_2" => {
            "uint32_t cw = rt_crt_controlfp(RT_U(0), RT_U(1)); if (RT_A(2)) wr32(RT_A(2), cw); if (RT_A(3)) wr32(RT_A(3), cw); RT_RETI(1);"
        }
        "_fpreset" => {
            "g_crt_fpcw = 0x0009001Fu; fesetround(FE_TONEAREST); feclearexcept(FE_ALL_EXCEPT);"
        }
        "_clearfp" => "uint32_t s = rt_crt_statusfp(); feclearexcept(FE_ALL_EXCEPT); RT_RET(s);",
        "_statusfp" => "RT_RET(rt_crt_statusfp());",
        "_statusfp2" => {
            "uint32_t s = rt_crt_statusfp(); if (RT_A(0)) wr32(RT_A(0), s); if (RT_A(1)) wr32(RT_A(1), s);"
        }
        "__fpe_flt_rounds" => {
            "int r = fegetround(); RT_RETI(r == FE_TONEAREST ? 1 : r == FE_TOWARDZERO ? 0 : r == FE_UPWARD ? 2 : 3);"
        }
        "_fpclass" => "RT_RETI(rt_crt_fpclass(rt_crt_fd(c, 0, 0)));",
        "_fpieee_flt" => "RT_RETI(0);",
        "__fpecode" => "static _Thread_local int code = 0; RT_RETP(&code);",
        // ---------------- vcruntime ----------------
        "_purecall" => {
            "if (g_crt_purecall_handler) rt_crt_call0(c, g_crt_purecall_handler); \
             fflush(stdout); fprintf(stderr, \"R6025\\n- pure virtual function call\\n\"); rt_run_exit_hook(); _exit(3);"
        }
        "_set_purecall_handler" => {
            "uint64_t old = g_crt_purecall_handler; g_crt_purecall_handler = RT_A(0); RT_RET(old);"
        }
        "_get_purecall_handler" => "RT_RET(g_crt_purecall_handler);",
        "terminate" => {
            "fflush(stdout); fprintf(stderr, \"terminate() called\\n\"); rt_crt_abort(c);"
        }
        "__std_type_info_compare" => {
            "uint64_t a = RT_A(0), b = RT_A(1); RT_RETI(a == b ? 0 : strcmp((const char *)(uintptr_t)(a + 9), (const char *)(uintptr_t)(b + 9)));"
        }
        "__std_type_info_name" => "RT_RET(rt_crt_type_info_name(RT_A(0)));",
        "__std_type_info_hash" => {
            "uint64_t h = 14695981039346656037ULL; for (const unsigned char *p = (const unsigned char *)(uintptr_t)(RT_A(0) + 9); *p; p++) { h ^= *p; h *= 1099511628211ULL; } RT_RET(h);"
        }
        "__std_type_info_destroy_list" => "(void)0;",
        "__std_exception_copy" => {
            "uint64_t from = RT_A(0), to = RT_A(1); uint64_t what = rd64(from); \
             if (rd8(from + 8) && what) { char *d = strdup((const char *)(uintptr_t)what); wr64(to, (uint64_t)(uintptr_t)d); wr8(to + 8, d ? 1 : 0); } \
             else { wr64(to, what); wr8(to + 8, 0); }"
        }
        "__std_exception_destroy" => {
            "uint64_t d = RT_A(0); if (rd8(d + 8)) free((void *)(uintptr_t)rd64(d)); wr64(d, 0); wr8(d + 8, 0);"
        }
        "__current_exception" => "RT_RETP(&g_crt_cur_exception);",
        "__current_exception_context" => "RT_RETP(&g_crt_cur_exception_ctx);",
        "__uncaught_exception" | "__uncaught_exceptions" => {
            "\n#if defined(RT_ARCH_X64) || defined(RT_ARCH_ARM64)\n    rt_eh_api_uncaught_exceptions(c);\n#else\n    RT_RETI(0);\n#endif"
        }
        "__processing_throw" => "static _Thread_local int n = 0; RT_RETP(&n);",
        "type_info_dtor" => {
            "uint64_t name = rd64(RT_A(0) + 8); if (name) { free((void *)(uintptr_t)name); wr64(RT_A(0) + 8, 0); }"
        }
        "type_info_name" => "RT_RET(rt_crt_type_info_name(RT_A(0) + 8));",
        "operator_new" => {
            "void *p = malloc(RT_A(0) ? (size_t)RT_A(0) : 1); if (!p) rt_trap(\"operator new: out of memory (std::bad_alloc can't be thrown yet)\"); RT_RETP(p);"
        }
        "operator_delete" => "free(RT_P(0));",
        // The exception runtime (eh_glue.rs) implements these for x64 and ARM64 guests; x86
        // guests reach their own through the x86 adapters (x86_custom.rs).
        "cxx_throw" => {
            "\n#if defined(RT_ARCH_X64) || defined(RT_ARCH_ARM64)\n    rt_eh_api_cxx_throw(c);\n#else\n    rt_crt_cxx_throw(RT_A(0), RT_A(1));\n#endif"
        }
        "cxx_frame_handler" => {
            "\n#if defined(RT_ARCH_X64) || defined(RT_ARCH_ARM64)\n    rt_eh_api_cxx_frame_handler3(c);\n#else\n    rt_trap(\"x86 guests call __CxxFrameHandler3 through the x86 adapter\");\n#endif"
        }
        "cxx_frame_handler4" => {
            "\n#if defined(RT_ARCH_X64) || defined(RT_ARCH_ARM64)\n    rt_eh_api_cxx_frame_handler4(c);\n#else\n    rt_trap(\"__CxxFrameHandler4 does not exist for x86 guests\");\n#endif"
        }
        "c_specific_handler" => {
            "\n#if defined(RT_ARCH_X64) || defined(RT_ARCH_ARM64)\n    rt_eh_api_c_specific_handler(c);\n#else\n    rt_trap(\"__C_specific_handler does not exist for x86 guests\");\n#endif"
        }
        "local_unwind" => {
            "\n#if defined(RT_ARCH_X64) || defined(RT_ARCH_ARM64)\n    rt_eh_api_local_unwind(c);\n#else\n    rt_trap(\"_local_unwind does not exist for x86 guests\");\n#endif"
        }
        "setjmp" => {
            "#ifdef RT_ARCH_ARM64\n    rt_trap(\"setjmp is not supported for ARM64 guests yet\");\n#else\n    rt_trap(\"setjmp reached through an indirect call; only direct calls to setjmp are translated\");\n#endif"
        }
        "longjmp" => "rt_sj_longjmp(RT_A(0), RT_I(1));",
        // ---------------- heap ----------------
        "_msize" => "RT_RET(rt_crt_msize(RT_P(0)));",
        "_expand" => {
            "void *p = RT_P(0); if (p && (size_t)RT_A(1) <= rt_crt_msize(p)) RT_RETP(p); else { rt_crt_fail(RT_WENOMEM); RT_RET(0); }"
        }
        "_recalloc" => {
            "void *p = RT_P(0); size_t n = (size_t)RT_A(1), sz = (size_t)RT_A(2); \
             if (sz && n > SIZE_MAX / sz) { rt_crt_fail(RT_WENOMEM); RT_RET(0); return; } \
             /* shortcut: zeroing starts at the host block's usable size, which can exceed the size the \
                guest asked for, so bytes between the two keep what malloc left there. Exact zeroing \
                needs the requested size of every guest allocation; track it if an app relies on it. */ \
             size_t old = p ? rt_crt_msize(p) : 0; void *q = realloc(p, n * sz); \
             if (q && n * sz > old) memset((uint8_t *)q + old, 0, n * sz - old); if (!q && n * sz) rt_crt_fail(RT_WENOMEM); RT_RETP(q);"
        }
        "_aligned_malloc" => {
            "RT_RETP(rt_crt_aligned_offset_malloc((size_t)RT_A(0), (size_t)RT_A(1), 0));"
        }
        "_aligned_offset_malloc" => {
            "RT_RETP(rt_crt_aligned_offset_malloc((size_t)RT_A(0), (size_t)RT_A(1), (size_t)RT_A(2)));"
        }
        "_aligned_free" => "rt_crt_aligned_free(RT_P(0));",
        "_aligned_realloc" => {
            "RT_RETP(rt_crt_aligned_offset_realloc(RT_P(0), (size_t)RT_A(1), (size_t)RT_A(2), 0));"
        }
        "_aligned_offset_realloc" => {
            "RT_RETP(rt_crt_aligned_offset_realloc(RT_P(0), (size_t)RT_A(1), (size_t)RT_A(2), (size_t)RT_A(3)));"
        }
        "_aligned_recalloc" => {
            "size_t n = (size_t)RT_A(1), sz = (size_t)RT_A(2); if (sz && n > SIZE_MAX / sz) { rt_crt_fail(RT_WENOMEM); RT_RET(0); return; } \
             void *p = RT_P(0); size_t old = p ? rt_crt_aligned_hdr(p).size : 0; \
             void *q = rt_crt_aligned_offset_realloc(p, n * sz, (size_t)RT_A(3), 0); \
             if (q && n * sz > old) memset((uint8_t *)q + old, 0, n * sz - old); RT_RETP(q);"
        }
        "_aligned_msize" => {
            "if (!RT_P(0)) { rt_crt_fail(RT_WEINVAL); RT_RET((uint64_t)-1); return; } RT_RET(rt_crt_aligned_hdr(RT_P(0)).size);"
        }
        "_heapmin" => "RT_RETI(0);",
        "_heapchk" | "_heapset" => "RT_RETI(-2); /* _HEAPOK */",
        "_heapwalk" => "RT_RETI(-5); /* _HEAPEND */",
        "_get_heap_handle" => "RT_RET(0x524F534548454150ULL);",
        "malloc_base" => "RT_RETP(malloc((size_t)RT_A(0)));",
        "calloc_base" => "RT_RETP(calloc((size_t)RT_A(0), (size_t)RT_A(1)));",
        "realloc_base" => "RT_RETP(realloc(RT_P(0), (size_t)RT_A(1)));",
        "free_base" => "free(RT_P(0));",
        // ---------------- byte strings ----------------
        "strcat" => "RT_RETP(strcat((char *)RT_P(0), RT_S(1)));",
        "strncat" => "RT_RETP(strncat((char *)RT_P(0), RT_S(1), (size_t)RT_A(2)));",
        "strncpy" => "RT_RETP(strncpy((char *)RT_P(0), RT_S(1), (size_t)RT_A(2)));",
        "strchr" => "RT_RETP(strchr(RT_S(0), (char)RT_I(1)));",
        "strrchr" => "RT_RETP(strrchr(RT_S(0), (char)RT_I(1)));",
        "strstr" => "RT_RETP(strstr(RT_S(0), RT_S(1)));",
        "strspn" => "RT_RET(strspn(RT_S(0), RT_S(1)));",
        "strcspn" => "RT_RET(strcspn(RT_S(0), RT_S(1)));",
        "strpbrk" => "RT_RETP(strpbrk(RT_S(0), RT_S(1)));",
        "strtok" => "RT_RETP(rt_crt_tok(RT_P(0), RT_P(1), &g_crt_strtok_ctx, false));",
        "strtok_s" => {
            "if (!RT_A(2) || !RT_A(1) || (!RT_A(0) && !rd64(RT_A(2)))) { rt_crt_invalid_param(c, RT_WEINVAL); RT_RET(0); return; } \
             uint64_t ctx = rd64(RT_A(2)); void *r = rt_crt_tok(RT_P(0), RT_P(1), &ctx, false); wr64(RT_A(2), ctx); RT_RETP(r);"
        }
        "strnlen" => "RT_RET(RT_P(0) ? strnlen(RT_S(0), (size_t)RT_A(1)) : 0);",
        "strcoll" => "RT_RETI(strcmp(RT_S(0), RT_S(1)));",
        "strncmp_crt" => "RT_RETI(strncmp(RT_S(0), RT_S(1), (size_t)RT_A(2)));",
        "strxfrm" => {
            "size_t n = strlen(RT_S(1)); if (RT_P(0) && n < (size_t)RT_A(2)) memcpy(RT_P(0), RT_S(1), n + 1); RT_RET(n);"
        }
        "_stricmp" => "RT_RETI(rt_crt_strnicmp(RT_S(0), RT_S(1), SIZE_MAX));",
        "_strnicmp" => "RT_RETI(rt_crt_strnicmp(RT_S(0), RT_S(1), (size_t)RT_A(2)));",
        "_strdup" => "RT_RETP(RT_P(0) ? strdup(RT_S(0)) : NULL);",
        "_strlwr" => {
            "char *s = (char *)RT_P(0); if (s) for (char *p = s; *p; p++) *p = (char)rt_crt_tolower((unsigned char)*p); RT_RETP(s);"
        }
        "_strupr" => {
            "char *s = (char *)RT_P(0); if (s) for (char *p = s; *p; p++) *p = (char)rt_crt_toupper((unsigned char)*p); RT_RETP(s);"
        }
        "_strlwr_s" => {
            "char *s = (char *)RT_P(0); size_t n = (size_t)RT_A(1); if (!s || !n || strnlen(s, n) == n) { if (s && n) s[0] = 0; rt_crt_invalid_param(c, RT_WEINVAL); RT_RETI(RT_WEINVAL); return; } \
             for (char *p = s; *p; p++) *p = (char)rt_crt_tolower((unsigned char)*p); RT_RETI(0);"
        }
        "_strupr_s" => {
            "char *s = (char *)RT_P(0); size_t n = (size_t)RT_A(1); if (!s || !n || strnlen(s, n) == n) { if (s && n) s[0] = 0; rt_crt_invalid_param(c, RT_WEINVAL); RT_RETI(RT_WEINVAL); return; } \
             for (char *p = s; *p; p++) *p = (char)rt_crt_toupper((unsigned char)*p); RT_RETI(0);"
        }
        "_strrev" => {
            "char *s = (char *)RT_P(0); if (s) { size_t n = strlen(s); for (size_t i = 0; i < n / 2; i++) { char t = s[i]; s[i] = s[n - 1 - i]; s[n - 1 - i] = t; } } RT_RETP(s);"
        }
        "_strset" => {
            "char *s = (char *)RT_P(0); if (s) for (char *p = s; *p; p++) *p = (char)RT_I(1); RT_RETP(s);"
        }
        "_strnset" => {
            "char *s = (char *)RT_P(0); size_t n = (size_t)RT_A(2); if (s) for (size_t i = 0; i < n && s[i]; i++) s[i] = (char)RT_I(1); RT_RETP(s);"
        }
        "strcpy_s" => {
            "RT_RETI(rt_crt_copy_s(RT_P(0), (size_t)RT_A(1), RT_P(2), SIZE_MAX, false, false, false));"
        }
        "strcat_s" => {
            "RT_RETI(rt_crt_copy_s(RT_P(0), (size_t)RT_A(1), RT_P(2), SIZE_MAX, false, true, false));"
        }
        "strncpy_s" => {
            "if (!RT_P(0) && RT_A(1) == 0 && RT_A(3) == 0) { RT_RETI(0); return; } \
             RT_RETI(rt_crt_copy_s(RT_P(0), (size_t)RT_A(1), RT_P(2), (size_t)RT_A(3), false, false, RT_A(3) == ~0ULL));"
        }
        "strncat_s" => {
            "RT_RETI(rt_crt_copy_s(RT_P(0), (size_t)RT_A(1), RT_P(2), (size_t)RT_A(3), false, true, RT_A(3) == ~0ULL));"
        }
        "memchr" => "RT_RETP(memchr(RT_P(0), RT_I(1) & 0xFF, (size_t)RT_A(2)));",
        "memcpy_s" | "memmove_s" | "wmemcpy_s" | "wmemmove_s" => {
            return Some(memcpy_s_body(name).into());
        }
        "_memicmp" => {
            "const unsigned char *a = RT_P(0), *b = RT_P(1); size_t n = (size_t)RT_A(2); int r = 0; \
             for (size_t i = 0; i < n; i++) { int x = rt_crt_tolower(a[i]), y = rt_crt_tolower(b[i]); if (x != y) { r = x - y; break; } } RT_RETI(r);"
        }
        "_memccpy" => "RT_RETP(memccpy(RT_P(0), RT_P(1), RT_I(2) & 0xFF, (size_t)RT_A(3)));",
        "_swab" => {
            "const uint8_t *s = RT_P(0); uint8_t *d = RT_P(1); int n = RT_I(2); for (int i = 0; i + 1 < n; i += 2) { uint8_t a = s[i], b = s[i + 1]; d[i] = b; d[i + 1] = a; }"
        }
        "strerror" => "RT_RETP(rt_crt_strerror_text(RT_I(0)));",
        "_strerror" => {
            "static _Thread_local char buf[512]; const char *m = rt_crt_strerror_text(g_crt_errno); \
             if (RT_P(0) && *RT_S(0)) snprintf(buf, sizeof(buf), \"%s: %s\\n\", RT_S(0), m); else snprintf(buf, sizeof(buf), \"%s\\n\", m); RT_RETP(buf);"
        }
        "strerror_s" => {
            "char *b = (char *)RT_P(0); size_t n = (size_t)RT_A(1); if (!b || !n) { rt_crt_invalid_param(c, RT_WEINVAL); RT_RETI(RT_WEINVAL); return; } \
             snprintf(b, n, \"%s\", rt_crt_strerror_text(RT_I(2))); RT_RETI(0);"
        }
        "_strerror_s" => {
            "char *b = (char *)RT_P(0); size_t n = (size_t)RT_A(1); if (!b || !n) { rt_crt_invalid_param(c, RT_WEINVAL); RT_RETI(RT_WEINVAL); return; } const char *m = rt_crt_strerror_text(g_crt_errno); \
             if (RT_P(2) && *RT_S(2)) snprintf(b, n, \"%s: %s\\n\", RT_S(2), m); else snprintf(b, n, \"%s\\n\", m); RT_RETI(0);"
        }
        "mbscmp" => "RT_RETI(strcmp(RT_S(0), RT_S(1)));",
        "mbslen" => "RT_RET(strlen(RT_S(0)));",
        "mbstrlen" => {
            "if (!rt_crt_mb_utf8()) { RT_RET(strlen(RT_S(0))); return; } size_t n = rt_crt_mbstowcs(NULL, RT_S(0), 0); RT_RET(n);"
        }
        "mbscpy" => "RT_RETP(strcpy((char *)RT_P(0), RT_S(1)));",
        "mbsinc" => "RT_RET(RT_A(0) ? RT_A(0) + 1 : 0);",
        "mbsdec" => "RT_RET((RT_A(0) && RT_A(1) > RT_A(0)) ? RT_A(1) - 1 : 0);",
        "mbsnextc" => "RT_RET(RT_P(0) ? *(const unsigned char *)RT_P(0) : 0);",
        "mbclen" => "RT_RET(1);",
        "ismbblead" | "ismbslead" => "RT_RETI(0);",
        "_getmbcp" => "RT_RETI(0);",
        "_setmbcp" => {
            "int cp = RT_I(0); if (cp == 0 || cp == -3 || cp == -4 || cp == 65001 || cp == -2) RT_RETI(0); else { rt_crt_fail(RT_WEINVAL); RT_RETI(-1); }"
        }
        "_mbctolower" => "RT_RET(rt_crt_tolower(RT_I(0)));",
        "_mbctoupper" => "RT_RET(rt_crt_toupper(RT_I(0)));",
        "__p__mbctype" => "RT_RETP(g_crt_mbctype);",
        // ---------------- wide strings ----------------
        "wcslen" => "RT_RET(rt_crt_wcslen(RT_W(0)));",
        "wcsnlen" => {
            "const uint16_t *s = RT_W(0); size_t n = 0, m = (size_t)RT_A(1); if (s) while (n < m && s[n]) n++; RT_RET(n);"
        }
        "wcscpy" => {
            "uint16_t *d = (uint16_t *)RT_P(0); const uint16_t *s = RT_W(1); size_t i = 0; do d[i] = s[i]; while (s[i++]); RT_RETP(d);"
        }
        "wcsncpy" => {
            "uint16_t *d = (uint16_t *)RT_P(0); const uint16_t *s = RT_W(1); size_t n = (size_t)RT_A(2), i = 0; \
             for (; i < n && s[i]; i++) d[i] = s[i]; for (; i < n; i++) d[i] = 0; RT_RETP(d);"
        }
        "wcscat" => {
            "uint16_t *d = (uint16_t *)RT_P(0); const uint16_t *s = RT_W(1); size_t k = rt_crt_wcslen(d), i = 0; do d[k + i] = s[i]; while (s[i++]); RT_RETP(d);"
        }
        "wcsncat" => {
            "uint16_t *d = (uint16_t *)RT_P(0); const uint16_t *s = RT_W(1); size_t n = (size_t)RT_A(2), k = rt_crt_wcslen(d), i = 0; \
             for (; i < n && s[i]; i++) d[k + i] = s[i]; d[k + i] = 0; RT_RETP(d);"
        }
        "wcscmp" | "wcscoll" => "RT_RETI(rt_crt_wcsncmp(RT_W(0), RT_W(1), SIZE_MAX));",
        "wcsncmp" => "RT_RETI(rt_crt_wcsncmp(RT_W(0), RT_W(1), (size_t)RT_A(2)));",
        "wcschr" => "RT_RETP(rt_crt_wcschr(RT_W(0), (uint16_t)RT_A(1)));",
        "wcsrchr" => "RT_RETP(rt_crt_wcsrchr(RT_W(0), (uint16_t)RT_A(1)));",
        "wcsstr" => "RT_RETP(rt_crt_wcsstr(RT_W(0), RT_W(1)));",
        "wcsspn" => "RT_RET(rt_crt_wcsspn(RT_W(0), RT_W(1), true));",
        "wcscspn" => "RT_RET(rt_crt_wcsspn(RT_W(0), RT_W(1), false));",
        "wcspbrk" => {
            "const uint16_t *s = RT_W(0); size_t i = rt_crt_wcsspn(s, RT_W(1), false); RT_RETP(s[i] ? s + i : NULL);"
        }
        "wcstok_s" => {
            "if (!RT_A(2) || !RT_A(1) || (!RT_A(0) && !rd64(RT_A(2)))) { rt_crt_invalid_param(c, RT_WEINVAL); RT_RET(0); return; } \
             uint64_t ctx = rd64(RT_A(2)); void *r = rt_crt_tok(RT_P(0), RT_P(1), &ctx, true); wr64(RT_A(2), ctx); RT_RETP(r);"
        }
        "wcstok_legacy" => "RT_RETP(rt_crt_tok(RT_P(0), RT_P(1), &g_crt_wcstok_ctx, true));",
        "wcsxfrm" => {
            "size_t n = rt_crt_wcslen(RT_W(1)); if (RT_P(0) && n < (size_t)RT_A(2)) memcpy(RT_P(0), RT_P(1), (n + 1) * 2); RT_RET(n);"
        }
        "_wcsicmp" => "RT_RETI(rt_crt_wcsnicmp(RT_W(0), RT_W(1), SIZE_MAX));",
        "_wcsnicmp" => "RT_RETI(rt_crt_wcsnicmp(RT_W(0), RT_W(1), (size_t)RT_A(2)));",
        "_wcsdup" => "RT_RETP(rt_crt_wcsdup(RT_W(0)));",
        "_wcslwr" => {
            "uint16_t *s = (uint16_t *)RT_P(0); if (s) for (uint16_t *p = s; *p; p++) *p = (uint16_t)rt_crt_towlower(*p); RT_RETP(s);"
        }
        "_wcsupr" => {
            "uint16_t *s = (uint16_t *)RT_P(0); if (s) for (uint16_t *p = s; *p; p++) *p = (uint16_t)rt_crt_towupper(*p); RT_RETP(s);"
        }
        "_wcslwr_s" | "_wcsupr_s" => return Some(wcs_case_s_body(name).into()),
        "_wcsrev" => {
            "uint16_t *s = (uint16_t *)RT_P(0); if (s) { size_t n = rt_crt_wcslen(s); for (size_t i = 0; i < n / 2; i++) { uint16_t t = s[i]; s[i] = s[n - 1 - i]; s[n - 1 - i] = t; } } RT_RETP(s);"
        }
        "_wcsset" => {
            "uint16_t *s = (uint16_t *)RT_P(0); if (s) for (uint16_t *p = s; *p; p++) *p = (uint16_t)RT_A(1); RT_RETP(s);"
        }
        "_wcsnset" => {
            "uint16_t *s = (uint16_t *)RT_P(0); size_t n = (size_t)RT_A(2); if (s) for (size_t i = 0; i < n && s[i]; i++) s[i] = (uint16_t)RT_A(1); RT_RETP(s);"
        }
        "wcscpy_s" => {
            "RT_RETI(rt_crt_copy_s(RT_P(0), (size_t)RT_A(1), RT_P(2), SIZE_MAX, true, false, false));"
        }
        "wcscat_s" => {
            "RT_RETI(rt_crt_copy_s(RT_P(0), (size_t)RT_A(1), RT_P(2), SIZE_MAX, true, true, false));"
        }
        "wcsncpy_s" => {
            "if (!RT_P(0) && RT_A(1) == 0 && RT_A(3) == 0) { RT_RETI(0); return; } \
             RT_RETI(rt_crt_copy_s(RT_P(0), (size_t)RT_A(1), RT_P(2), (size_t)RT_A(3), true, false, RT_A(3) == ~0ULL));"
        }
        "wcsncat_s" => {
            "RT_RETI(rt_crt_copy_s(RT_P(0), (size_t)RT_A(1), RT_P(2), (size_t)RT_A(3), true, true, RT_A(3) == ~0ULL));"
        }
        "wmemchr" => {
            "const uint16_t *s = RT_W(0); uint16_t ch = (uint16_t)RT_A(1); size_t n = (size_t)RT_A(2); const uint16_t *r = NULL; \
             for (size_t i = 0; i < n; i++) if (s[i] == ch) { r = s + i; break; } RT_RETP(r);"
        }
        "wmemcmp" => {
            "const uint16_t *a = RT_W(0), *b = RT_W(1); size_t n = (size_t)RT_A(2); int r = 0; \
             for (size_t i = 0; i < n; i++) if (a[i] != b[i]) { r = a[i] < b[i] ? -1 : 1; break; } RT_RETI(r);"
        }
        "wmemcpy" => "RT_RETP(memcpy(RT_P(0), RT_P(1), (size_t)RT_A(2) * 2));",
        "wmemmove" => "RT_RETP(memmove(RT_P(0), RT_P(1), (size_t)RT_A(2) * 2));",
        "wmemset" => {
            "uint16_t *d = (uint16_t *)RT_P(0); size_t n = (size_t)RT_A(2); for (size_t i = 0; i < n; i++) d[i] = (uint16_t)RT_A(1); RT_RETP(d);"
        }
        "_wcserror" => {
            "static _Thread_local uint16_t buf[128]; RT_RETP(rt_crt_widen_ascii(rt_crt_strerror_text(RT_I(0)), buf));"
        }
        "__wcserror" => {
            "static _Thread_local uint16_t buf[512]; char tmp[512]; char *pre = rt_crt_w2u(RT_W(0)); const char *m = rt_crt_strerror_text(g_crt_errno); \
             if (pre && *pre) snprintf(tmp, sizeof(tmp), \"%s: %s\\n\", pre, m); else snprintf(tmp, sizeof(tmp), \"%s\\n\", m); free(pre); \
             rt_utf8_to_utf16_n(tmp, -1, buf, 512); buf[511] = 0; RT_RETP(buf);"
        }
        "_wcserror_s" => {
            "uint16_t *b = (uint16_t *)RT_P(0); size_t n = (size_t)RT_A(1); if (!b || !n) { RT_RETI(RT_WEINVAL); return; } const char *m = rt_crt_strerror_text(RT_I(2)); \
             size_t i = 0; for (; m[i] && i + 1 < n; i++) b[i] = (uint8_t)m[i]; b[i] = 0; RT_RETI(0);"
        }
        // ---------------- character classes ----------------
        "isblank" => "int ch = RT_I(0); RT_RETI(ch == '\\t' || rt_crt_isctype(ch, 0x40));",
        "__isascii" => "RT_RETI((unsigned)RT_I(0) < 0x80);",
        "__iscsym" => "int ch = RT_I(0); RT_RETI(rt_crt_isctype(ch, 0x107) || ch == '_');",
        "__iscsymf" => "int ch = RT_I(0); RT_RETI(rt_crt_isctype(ch, 0x103) || ch == '_');",
        "__toascii" => "RT_RETI(RT_I(0) & 0x7F);",
        "toupper" => "RT_RETI(rt_crt_toupper(RT_I(0)));",
        "tolower" => "RT_RETI(rt_crt_tolower(RT_I(0)));",
        "_toupper" => "RT_RETI(RT_I(0) - 'a' + 'A');",
        "_tolower" => "RT_RETI(RT_I(0) - 'A' + 'a');",
        "_isctype" => "RT_RETI(rt_crt_isctype(RT_I(0), RT_I(1)));",
        "__pctype_func" => "RT_RETP(g_crt_pctype);",
        "__pwctype_func" => "RT_RETP(g_crt_pwctype);",
        "__p__pctype" => "RT_RETP(&g_crt_pctype);",
        "__p__pwctype" => "RT_RETP(&g_crt_pwctype);",
        "_chvalidator" => "RT_RETI(rt_crt_isctype(RT_I(0), RT_I(1)));",
        "iswascii" => "RT_RETI((uint16_t)RT_A(0) < 0x80);",
        "iswctype" => "RT_RETI(rt_crt_iswctype((uint16_t)RT_A(0), (int)(uint16_t)RT_A(1)));",
        "isleadbyte" => "RT_RETI(0);",
        "towupper" => "RT_RET(rt_crt_towupper((uint16_t)RT_A(0)));",
        "towlower" => "RT_RET(rt_crt_towlower((uint16_t)RT_A(0)));",
        "wctype" => "RT_RET(rt_crt_wctype_mask(RT_S(0)));",
        // ---------------- locale and multibyte ----------------
        "setlocale" => "RT_RETP(rt_crt_setlocale(RT_I(0), RT_S(1)));",
        "_wsetlocale" => {
            "static _Thread_local uint16_t wbuf[128]; char *n = RT_P(1) ? rt_crt_w2u(RT_W(1)) : NULL; \
             const char *r = rt_crt_setlocale(RT_I(0), n); free(n); \
             if (!r) { RT_RET(0); return; } rt_utf8_to_utf16_n(r, -1, wbuf, 128); wbuf[127] = 0; RT_RETP(wbuf);"
        }
        "localeconv" => "RT_RET(rt_crt_localeconv());",
        "___mb_cur_max_func" => "RT_RETI(g_crt_mb_cur_max);",
        "__p___mb_cur_max" => "RT_RETP(&g_crt_mb_cur_max);",
        "___lc_codepage_func" | "___lc_collate_cp_func" => {
            "RT_RET(rt_crt_mb_utf8() ? 65001u : 0u);"
        }
        "___lc_locale_name_func" => "static uint64_t names[6]; RT_RETP(names);",
        "_create_locale" => {
            "const char *r = RT_P(1) ? rt_crt_check_locale_name(RT_S(1)) : NULL; RT_RETP(r ? calloc(1, 64) : NULL);"
        }
        "_wcreate_locale" => {
            "char *n = RT_P(1) ? rt_crt_w2u(RT_W(1)) : NULL; const char *r = n ? rt_crt_check_locale_name(n) : NULL; free(n); RT_RETP(r ? calloc(1, 64) : NULL);"
        }
        "_free_locale" => "free(RT_P(0));",
        "_get_current_locale" => "RT_RETP(calloc(1, 64));",
        "mblen" => {
            "const unsigned char *s = RT_P(0); if (!s) { RT_RETI(0); return; } if (!*s) { RT_RETI(0); return; } \
             RtCrtMbState st = { 0 }; size_t r = rt_crt_mbrtowc(NULL, s, (size_t)RT_A(1), &st); RT_RETI((r == (size_t)-1 || r == (size_t)-2) ? -1 : (int)r);"
        }
        "mbtowc" => {
            "const unsigned char *s = RT_P(1); if (!s) { RT_RETI(0); return; } RtCrtMbState st = { 0 }; uint16_t wc = 0; \
             size_t r = rt_crt_mbrtowc(&wc, s, (size_t)RT_A(2), &st); if (r == (size_t)-1 || r == (size_t)-2) { rt_crt_fail(RT_WEILSEQ); RT_RETI(-1); return; } \
             if (st.state == 1) { rt_crt_fail(RT_WEILSEQ); RT_RETI(-1); return; } if (RT_P(0)) wr16(RT_A(0), wc); RT_RETI((int)r);"
        }
        "wctomb" => {
            "if (!RT_P(0)) { RT_RETI(0); return; } RtCrtMbState st = { 0 }; char b[8]; size_t r = rt_crt_wcrtomb(b, (uint16_t)RT_A(1), &st); \
             if (r == (size_t)-1 || r == 0) { rt_crt_fail(RT_WEILSEQ); RT_RETI(-1); return; } memcpy(RT_P(0), b, r); RT_RETI((int)r);"
        }
        "wctomb_s" => {
            "RtCrtMbState st = { 0 }; char b[8]; size_t r = rt_crt_wcrtomb(b, (uint16_t)RT_A(3), &st); \
             if (r == (size_t)-1 || r == 0) { if (RT_A(0)) wr32(RT_A(0), (uint32_t)-1); RT_RETI(RT_WEILSEQ); return; } \
             if (RT_P(1)) { if (r > (size_t)RT_A(2)) { RT_RETI(RT_WERANGE); return; } memcpy(RT_P(1), b, r); } if (RT_A(0)) wr32(RT_A(0), (uint32_t)r); RT_RETI(0);"
        }
        "mbstowcs" => "RT_RET(rt_crt_mbstowcs((uint16_t *)RT_P(0), RT_S(1), (size_t)RT_A(2)));",
        "wcstombs" => "RT_RET(rt_crt_wcstombs((char *)RT_P(0), RT_W(1), (size_t)RT_A(2)));",
        "mbstowcs_s" => {
            "size_t cap = (size_t)RT_A(2), count = (size_t)RT_A(4); uint16_t *d = (uint16_t *)RT_P(1); const char *s = RT_S(3); \
             if (!s || (!d && cap) || (d && cap == 0)) { RT_RETI(RT_WEINVAL); return; } size_t need = rt_crt_mbstowcs(NULL, s, 0); \
             if (need == (size_t)-1) { if (d && cap) d[0] = 0; RT_RETI(RT_WEILSEQ); return; } \
             size_t take = need; if (count != ~(size_t)0 && count < take) take = count; \
             if (d) { if (take + 1 > cap) { if (count == ~(size_t)0) take = cap - 1; else { d[0] = 0; RT_RETI(RT_WERANGE); return; } } \
               uint16_t *tmp = (uint16_t *)calloc(need + 1, 2); if (!tmp) { RT_RETI(RT_WENOMEM); return; } rt_crt_mbstowcs(tmp, s, need + 1); memcpy(d, tmp, take * 2); d[take] = 0; free(tmp); } \
             if (RT_A(0)) wr64(RT_A(0), take + 1); RT_RETI((d && take < need && count == ~(size_t)0) ? RT_WSTRUNCATE : 0);"
        }
        "wcstombs_s" => {
            "size_t cap = (size_t)RT_A(2), count = (size_t)RT_A(4); char *d = (char *)RT_P(1); const uint16_t *s = RT_W(3); \
             if (!s || (!d && cap) || (d && cap == 0)) { RT_RETI(RT_WEINVAL); return; } size_t need = rt_crt_wcstombs(NULL, s, 0); \
             if (need == (size_t)-1) { if (d && cap) d[0] = 0; RT_RETI(RT_WEILSEQ); return; } \
             if (d) { size_t lim = (count == ~(size_t)0) ? cap - 1 : (count < cap ? count : cap); \
               if (count != ~(size_t)0 && need >= cap && count >= cap) { d[0] = 0; RT_RETI(RT_WERANGE); return; } \
               size_t n = rt_crt_wcstombs(d, s, lim); d[n] = 0; if (RT_A(0)) wr64(RT_A(0), n + 1); RT_RETI(n < need && count == ~(size_t)0 ? RT_WSTRUNCATE : 0); return; } \
             if (RT_A(0)) wr64(RT_A(0), need + 1); RT_RETI(0);"
        }
        "mbrlen" => {
            "RtCrtMbState *st = RT_P(2) ? (RtCrtMbState *)RT_P(2) : &g_crt_mbstate_internal[0]; RT_RET(rt_crt_mbrtowc(NULL, RT_P(0), (size_t)RT_A(1), st));"
        }
        "mbrtowc" => {
            "RtCrtMbState *st = RT_P(3) ? (RtCrtMbState *)RT_P(3) : &g_crt_mbstate_internal[1]; uint16_t wc = 0; \
             size_t r = rt_crt_mbrtowc(&wc, RT_P(1), (size_t)RT_A(2), st); if (RT_P(0) && r != (size_t)-1 && r != (size_t)-2) wr16(RT_A(0), wc); RT_RET(r);"
        }
        "wcrtomb" => {
            "RtCrtMbState *st = RT_P(2) ? (RtCrtMbState *)RT_P(2) : &g_crt_mbstate_internal[2]; RT_RET(rt_crt_wcrtomb((char *)RT_P(0), (uint16_t)RT_A(1), st));"
        }
        "wcrtomb_s" => {
            "RtCrtMbState *st = RT_P(4) ? (RtCrtMbState *)RT_P(4) : &g_crt_mbstate_internal[2]; char b[8]; size_t r = rt_crt_wcrtomb(b, (uint16_t)RT_A(3), st); \
             if (r == (size_t)-1) { RT_RETI(RT_WEILSEQ); return; } if (RT_P(1)) { if (r > (size_t)RT_A(2)) { RT_RETI(RT_WERANGE); return; } memcpy(RT_P(1), b, r); } \
             if (RT_A(0)) wr64(RT_A(0), r); RT_RETI(0);"
        }
        "mbsrtowcs" => {
            "uint64_t ps = RT_A(1); const char *s = ps ? (const char *)(uintptr_t)rd64(ps) : NULL; if (!s) { rt_crt_fail(RT_WEINVAL); RT_RET((uint64_t)-1); return; } \
             size_t r = rt_crt_mbstowcs((uint16_t *)RT_P(0), s, (size_t)RT_A(2)); \
             if (r != (size_t)-1 && RT_P(0)) { const char *next = s + rt_crt_mb_prefix_bytes(s, r); \
               wr64(ps, (!*next && r < (size_t)RT_A(2)) ? 0 : (uint64_t)(uintptr_t)next); } RT_RET(r);"
        }
        "mbsrtowcs_s" => {
            "uint64_t ps = RT_A(3); const char *s = ps ? (const char *)(uintptr_t)rd64(ps) : NULL; uint16_t *d = (uint16_t *)RT_P(1); size_t cap = (size_t)RT_A(2); \
             if (!s) { RT_RETI(RT_WEINVAL); return; } size_t need = rt_crt_mbstowcs(NULL, s, 0); if (need == (size_t)-1) { RT_RETI(RT_WEILSEQ); return; } \
             if (d) { if (need + 1 > cap) { if (cap) d[0] = 0; RT_RETI(RT_WERANGE); return; } rt_crt_mbstowcs(d, s, cap); wr64(ps, 0); } \
             if (RT_A(0)) wr64(RT_A(0), need + 1); RT_RETI(0);"
        }
        "wcsrtombs" => {
            "uint64_t ps = RT_A(1); const uint16_t *s = ps ? (const uint16_t *)(uintptr_t)rd64(ps) : NULL; if (!s) { rt_crt_fail(RT_WEINVAL); RT_RET((uint64_t)-1); return; } \
             size_t r = rt_crt_wcstombs((char *)RT_P(0), s, (size_t)RT_A(2)); \
             if (r != (size_t)-1 && RT_P(0)) { const uint16_t *next = s + rt_crt_wc_prefix_units(s, r); \
               wr64(ps, (!*next && r < (size_t)RT_A(2)) ? 0 : (uint64_t)(uintptr_t)next); } RT_RET(r);"
        }
        "wcsrtombs_s" => {
            "uint64_t ps = RT_A(3); const uint16_t *s = ps ? (const uint16_t *)(uintptr_t)rd64(ps) : NULL; char *d = (char *)RT_P(1); size_t cap = (size_t)RT_A(2); \
             if (!s) { RT_RETI(RT_WEINVAL); return; } size_t need = rt_crt_wcstombs(NULL, s, 0); if (need == (size_t)-1) { RT_RETI(RT_WEILSEQ); return; } \
             if (d) { if (need + 1 > cap) { if (cap) d[0] = 0; RT_RETI(RT_WERANGE); return; } rt_crt_wcstombs(d, s, cap); wr64(ps, 0); } \
             if (RT_A(0)) wr64(RT_A(0), need + 1); RT_RETI(0);"
        }
        "btowc" => {
            "int ch = RT_I(0); if (ch == -1) { RT_RET(0xFFFF); return; } if (!rt_crt_mb_utf8() || ch < 0x80) RT_RET((uint8_t)ch); else RT_RET(0xFFFF);"
        }
        "wctob" => {
            "uint16_t wc = (uint16_t)RT_A(0); RT_RETI((wc < 0x80 || (!rt_crt_mb_utf8() && wc < 256)) ? (int)wc : -1);"
        }
        "mbsinit" => "const RtCrtMbState *st = RT_P(0); RT_RETI(!st || st->state == 0);",
        // ---------------- number conversion ----------------
        "atol" => "RT_RETI((int32_t)rt_crt_strtoi(RT_P(0), 0, 10, true, 32, false));",
        "atoll" => "RT_RET(rt_crt_strtoi(RT_P(0), 0, 10, true, 64, false));",
        "atof" => "rt_crt_ret_d(c, rt_crt_strtod(RT_P(0), 0, false));",
        "_wtoi" => "RT_RETI((int32_t)rt_crt_strtoi(RT_P(0), 0, 10, true, 32, true));",
        "_wtoll" => "RT_RET(rt_crt_strtoi(RT_P(0), 0, 10, true, 64, true));",
        "_wtof" => "rt_crt_ret_d(c, rt_crt_strtod(RT_P(0), 0, true));",
        "strtol" => "RT_RETI((int32_t)rt_crt_strtoi(RT_P(0), RT_A(1), RT_I(2), true, 32, false));",
        "strtoul" => {
            "RT_RET((uint32_t)rt_crt_strtoi(RT_P(0), RT_A(1), RT_I(2), false, 32, false));"
        }
        "strtoll" => "RT_RET(rt_crt_strtoi(RT_P(0), RT_A(1), RT_I(2), true, 64, false));",
        "strtoull" => "RT_RET(rt_crt_strtoi(RT_P(0), RT_A(1), RT_I(2), false, 64, false));",
        "strtod" => "rt_crt_ret_d(c, rt_crt_strtod(RT_P(0), RT_A(1), false));",
        "strtof" => {
            "double d = rt_crt_strtod(RT_P(0), RT_A(1), false); float f = (float)d; if (isinf(f) && !isinf(d)) rt_crt_fail(RT_WERANGE); rt_crt_ret_f(c, f);"
        }
        "wcstol" => "RT_RETI((int32_t)rt_crt_strtoi(RT_P(0), RT_A(1), RT_I(2), true, 32, true));",
        "wcstoul" => "RT_RET((uint32_t)rt_crt_strtoi(RT_P(0), RT_A(1), RT_I(2), false, 32, true));",
        "wcstoll" => "RT_RET(rt_crt_strtoi(RT_P(0), RT_A(1), RT_I(2), true, 64, true));",
        "wcstoull" => "RT_RET(rt_crt_strtoi(RT_P(0), RT_A(1), RT_I(2), false, 64, true));",
        "wcstod" => "rt_crt_ret_d(c, rt_crt_strtod(RT_P(0), RT_A(1), true));",
        "wcstof" => "rt_crt_ret_f(c, (float)rt_crt_strtod(RT_P(0), RT_A(1), true));",
        "_itoa" | "_ltoa" => {
            "rt_crt_xtoa(RT_A(0), true, 32, RT_P(1), SIZE_MAX, RT_U(2), false, false); RT_RET(RT_A(1));"
        }
        "_ultoa" => {
            "rt_crt_xtoa(RT_A(0), false, 32, RT_P(1), SIZE_MAX, RT_U(2), false, false); RT_RET(RT_A(1));"
        }
        "_i64toa" => {
            "rt_crt_xtoa(RT_A(0), true, 64, RT_P(1), SIZE_MAX, RT_U(2), false, false); RT_RET(RT_A(1));"
        }
        "_ui64toa" => {
            "rt_crt_xtoa(RT_A(0), false, 64, RT_P(1), SIZE_MAX, RT_U(2), false, false); RT_RET(RT_A(1));"
        }
        "_itoa_s" => {
            "RT_RETI(rt_crt_xtoa(RT_A(0), true, 32, RT_P(1), (size_t)RT_A(2), RT_U(3), false, true));"
        }
        "_ultoa_s" => {
            "RT_RETI(rt_crt_xtoa(RT_A(0), false, 32, RT_P(1), (size_t)RT_A(2), RT_U(3), false, true));"
        }
        "_i64toa_s" => {
            "RT_RETI(rt_crt_xtoa(RT_A(0), true, 64, RT_P(1), (size_t)RT_A(2), RT_U(3), false, true));"
        }
        "_ui64toa_s" => {
            "RT_RETI(rt_crt_xtoa(RT_A(0), false, 64, RT_P(1), (size_t)RT_A(2), RT_U(3), false, true));"
        }
        "_itow" => {
            "rt_crt_xtoa(RT_A(0), true, 32, RT_P(1), SIZE_MAX, RT_U(2), true, false); RT_RET(RT_A(1));"
        }
        "_ultow" => {
            "rt_crt_xtoa(RT_A(0), false, 32, RT_P(1), SIZE_MAX, RT_U(2), true, false); RT_RET(RT_A(1));"
        }
        "_i64tow" => {
            "rt_crt_xtoa(RT_A(0), true, 64, RT_P(1), SIZE_MAX, RT_U(2), true, false); RT_RET(RT_A(1));"
        }
        "_ui64tow" => {
            "rt_crt_xtoa(RT_A(0), false, 64, RT_P(1), SIZE_MAX, RT_U(2), true, false); RT_RET(RT_A(1));"
        }
        "_itow_s" => {
            "RT_RETI(rt_crt_xtoa(RT_A(0), true, 32, RT_P(1), (size_t)RT_A(2), RT_U(3), true, true));"
        }
        "_ultow_s" => {
            "RT_RETI(rt_crt_xtoa(RT_A(0), false, 32, RT_P(1), (size_t)RT_A(2), RT_U(3), true, true));"
        }
        "_i64tow_s" => {
            "RT_RETI(rt_crt_xtoa(RT_A(0), true, 64, RT_P(1), (size_t)RT_A(2), RT_U(3), true, true));"
        }
        "_ui64tow_s" => {
            "RT_RETI(rt_crt_xtoa(RT_A(0), false, 64, RT_P(1), (size_t)RT_A(2), RT_U(3), true, true));"
        }
        "_ecvt" => {
            "static _Thread_local char buf[400]; RT_RETP(rt_crt_cvt(rt_crt_fd(c, 0, 0), (int)RT_MIXED(1, 0), (uint64_t)RT_MIXED(2, 1), (uint64_t)RT_MIXED(3, 2), false, buf, sizeof(buf)));"
        }
        "_fcvt" => {
            "static _Thread_local char buf[400]; RT_RETP(rt_crt_cvt(rt_crt_fd(c, 0, 0), (int)RT_MIXED(1, 0), (uint64_t)RT_MIXED(2, 1), (uint64_t)RT_MIXED(3, 2), true, buf, sizeof(buf)));"
        }
        "_gcvt" => {
            "char *b = (char *)(uintptr_t)RT_MIXED(2, 1); RT_RETP(rt_crt_gcvt(rt_crt_fd(c, 0, 0), (int)RT_MIXED(1, 0), b, SIZE_MAX) == 0 ? b : NULL);"
        }
        "_ecvt_s" | "_fcvt_s" => return Some(cvt_s_body(name == "_fcvt_s").into()),
        "_gcvt_s" => {
            "char *b = (char *)RT_P(0); size_t n = (size_t)RT_A(1); RT_RETI(rt_crt_gcvt(rt_crt_fd(c, 0, 2), (int)RT_MIXED(3, 2), b, n));"
        }
        // ---------------- stdlib ----------------
        "qsort" => {
            "RtCrtCmp k = { c, RT_A(3), 0, false }; rt_crt_qsort((uint8_t *)RT_P(0), (size_t)RT_A(1), (size_t)RT_A(2), &k);"
        }
        "qsort_s" => {
            "RtCrtCmp k = { c, RT_A(3), RT_A(4), true }; rt_crt_qsort((uint8_t *)RT_P(0), (size_t)RT_A(1), (size_t)RT_A(2), &k);"
        }
        "bsearch" => {
            "RtCrtCmp k = { c, RT_A(4), 0, false }; RT_RETP(rt_crt_bsearch(RT_P(0), RT_P(1), (size_t)RT_A(2), (size_t)RT_A(3), &k));"
        }
        "bsearch_s" => {
            "RtCrtCmp k = { c, RT_A(4), RT_A(5), true }; RT_RETP(rt_crt_bsearch(RT_P(0), RT_P(1), (size_t)RT_A(2), (size_t)RT_A(3), &k));"
        }
        "_lfind" | "_lsearch" => return Some(lfind_body(name == "_lsearch").into()),
        "rand" => "RT_RETI(rt_crt_rand());",
        "srand" => "g_crt_rand_seed = RT_U(0);",
        "rand_s" => {
            "if (!RT_A(0)) { rt_crt_invalid_param(c, RT_WEINVAL); RT_RETI(RT_WEINVAL); return; } uint32_t v = 0; \
             if (getentropy(&v, sizeof(v)) != 0) { RT_RETI(RT_WENOMEM); return; } wr32(RT_A(0), v); RT_RETI(0);"
        }
        "abs" | "labs" => "int32_t v = RT_I(0); RT_RETI(v < 0 ? (int32_t)(0u - (uint32_t)v) : v);",
        "llabs" => "int64_t v = (int64_t)RT_A(0); RT_RET(v < 0 ? 0 - (uint64_t)v : (uint64_t)v);",
        "div" | "ldiv" => {
            "int32_t a = RT_I(0), b = RT_I(1); if (b == 0) rt_trap(\"integer division by zero in div()\"); \
             int32_t q = (a == INT32_MIN && b == -1) ? INT32_MIN : a / b, r = (a == INT32_MIN && b == -1) ? 0 : a % b; \
             RT_RET((uint64_t)(uint32_t)q | ((uint64_t)(uint32_t)r << 32));"
        }
        "lldiv" => {
            "#ifdef RT_ARCH_ARM64\n    int64_t a = (int64_t)RT_A(0), b = (int64_t)RT_A(1);\n#else\n    int64_t a = (int64_t)RT_A(1), b = (int64_t)RT_A(2);\n#endif\n    \
             if (b == 0) rt_trap(\"integer division by zero in lldiv()\");\n    \
             int64_t q = (a == INT64_MIN && b == -1) ? INT64_MIN : a / b, r = (a == INT64_MIN && b == -1) ? 0 : a % b;\n\
             #ifdef RT_ARCH_ARM64\n    c->x[1] = (uint64_t)r; RT_RET((uint64_t)q);\n#else\n    wr64(RT_A(0), (uint64_t)q); wr64(RT_A(0) + 8, (uint64_t)r); RT_RET(RT_A(0));\n#endif"
        }
        "_byteswap_ushort" => "RT_RET(__builtin_bswap16((uint16_t)RT_A(0)));",
        "_byteswap_ulong" => "RT_RET(__builtin_bswap32((uint32_t)RT_A(0)));",
        "_byteswap_uint64" => "RT_RET(__builtin_bswap64(RT_A(0)));",
        "_rotl" => {
            "uint32_t v = RT_U(0); unsigned s = RT_U(1) & 31; RT_RET(s ? (v << s) | (v >> (32 - s)) : v);"
        }
        "_rotr" => {
            "uint32_t v = RT_U(0); unsigned s = RT_U(1) & 31; RT_RET(s ? (v >> s) | (v << (32 - s)) : v);"
        }
        "_rotl64" => {
            "uint64_t v = RT_A(0); unsigned s = RT_U(1) & 63; RT_RET(s ? (v << s) | (v >> (64 - s)) : v);"
        }
        "_rotr64" => {
            "uint64_t v = RT_A(0); unsigned s = RT_U(1) & 63; RT_RET(s ? (v >> s) | (v << (64 - s)) : v);"
        }
        "system" => "RT_RETI(rt_crt_system(RT_S(0)));",
        "_wsystem" => {
            "if (!RT_P(0)) { RT_RETI(1); return; } char *s = rt_crt_w2u(RT_W(0)); RT_RETI(s ? rt_crt_system(s) : -1); free(s);"
        }
        "_beep" => "(void)0;",
        "_sleep" => "rt_win_sleep(RT_U(0));",
        "getenv" => "RT_RETP(rt_crt_getenv(RT_S(0)));",
        "_wgetenv" => "RT_RETP(rt_crt_wgetenv(RT_W(0)));",
        "getenv_s" => {
            "RT_RETI(rt_crt_getenv_s((size_t *)RT_P(0), (char *)RT_P(1), (size_t)RT_A(2), RT_S(3)));"
        }
        "_wgetenv_s" => {
            "size_t *req = (size_t *)RT_P(0); uint16_t *b = (uint16_t *)RT_P(1); size_t cap = (size_t)RT_A(2); \
             if (!req || (!b && cap)) { RT_RETI(RT_WEINVAL); return; } const uint16_t *v = rt_crt_wgetenv(RT_W(3)); \
             if (!v) { *req = 0; if (b && cap) b[0] = 0; RT_RETI(0); return; } size_t need = rt_crt_wcslen(v) + 1; *req = need; \
             if (!b) { RT_RETI(0); return; } if (cap < need) { if (cap) b[0] = 0; RT_RETI(RT_WERANGE); return; } memcpy(b, v, need * 2); RT_RETI(0);"
        }
        "_dupenv_s" => {
            "if (!RT_A(0)) { RT_RETI(RT_WEINVAL); return; } const char *v = rt_crt_getenv(RT_S(2)); wr64(RT_A(0), 0); if (RT_A(1)) wr64(RT_A(1), 0); \
             if (!v) { RT_RETI(0); return; } char *d = strdup(v); if (!d) { RT_RETI(RT_WENOMEM); return; } \
             wr64(RT_A(0), (uint64_t)(uintptr_t)d); if (RT_A(1)) wr64(RT_A(1), strlen(d) + 1); RT_RETI(0);"
        }
        "_wdupenv_s" => {
            "if (!RT_A(0)) { RT_RETI(RT_WEINVAL); return; } const uint16_t *v = rt_crt_wgetenv(RT_W(2)); wr64(RT_A(0), 0); if (RT_A(1)) wr64(RT_A(1), 0); \
             if (!v) { RT_RETI(0); return; } uint16_t *d = rt_crt_wcsdup(v); if (!d) { RT_RETI(RT_WENOMEM); return; } \
             wr64(RT_A(0), (uint64_t)(uintptr_t)d); if (RT_A(1)) wr64(RT_A(1), rt_crt_wcslen(d) + 1); RT_RETI(0);"
        }
        "_putenv" => "RT_RETI(rt_crt_putenv(RT_S(0)));",
        "_wputenv" => "RT_RETI(rt_crt_wputenv(RT_W(0)));",
        "_putenv_s" => "RT_RETI(rt_crt_putenv_pair(RT_S(0), RT_S(1)));",
        "_wputenv_s" => {
            "char *n = rt_crt_w2u(RT_W(0)), *v = rt_crt_w2u(RT_W(1)); RT_RETI(rt_crt_putenv_pair(n, v)); free(n); free(v);"
        }
        "_searchenv" => "rt_crt_searchenv(RT_S(0), RT_S(1), (char *)RT_P(2));",
        // ---------------- signals, threads, errno, processes ----------------
        "signal" => "RT_RET(rt_crt_signal(RT_I(0), RT_A(1)));",
        "raise" => "RT_RETI(rt_crt_raise(c, RT_I(0)));",
        "__pxcptinfoptrs" => "static _Thread_local uint64_t p = 0; RT_RETP(&p);",
        "_beginthreadex" => {
            "/* initflag CREATE_SUSPENDED (4) holds the thread until ResumeThread. */ \
             uint32_t tid = 0; uint64_t h = rt_win_create_thread_ex(RT_A(2), RT_A(3), 0, 0, RT_U(4) & 4u, NULL, NULL, &tid); \
             if (!h) { rt_crt_fail(RT_WEAGAIN); RT_RET(0); return; } if (RT_A(5)) wr32(RT_A(5), tid); RT_RET(h);"
        }
        "_beginthread" => {
            "/* The handle closes itself when the thread ends, as Windows documents for _beginthread. */ \
             uint32_t tid = 0; uint64_t h = rt_win_create_thread(RT_A(0), RT_A(2), &tid); \
             if (!h) { rt_crt_fail(RT_WEAGAIN); RT_RET(~0ULL); return; } rt_crt_close_when_done(h); RT_RET(h);"
        }
        "_endthreadex" => "rt_win_exit_thread(RT_U(0));",
        "_endthread" => "rt_win_exit_thread(0);",
        "_errno" => "RT_RETP(&g_crt_errno);",
        "__doserrno" => "RT_RETP(&g_crt_doserrno);",
        "_get_errno" => {
            "if (!RT_A(0)) { RT_RETI(RT_WEINVAL); return; } wr32(RT_A(0), (uint32_t)g_crt_errno); RT_RETI(0);"
        }
        "_set_errno" => "g_crt_errno = RT_I(0); RT_RETI(0);",
        "_get_doserrno" => {
            "if (!RT_A(0)) { RT_RETI(RT_WEINVAL); return; } wr32(RT_A(0), g_crt_doserrno); RT_RETI(0);"
        }
        "_set_doserrno" => "g_crt_doserrno = RT_U(0); RT_RETI(0);",
        "__sys_errlist" => "RT_RETP(g_crt_errlist);",
        "__sys_nerr" => "RT_RETP(&g_crt_nerr);",
        "perror" => {
            "fflush(stdout); const char *m = rt_crt_strerror_text(g_crt_errno); \
             if (RT_P(0) && *RT_S(0)) fprintf(stderr, \"%s: %s\\n\", RT_S(0), m); else fprintf(stderr, \"%s\\n\", m);"
        }
        "_wperror" => {
            "fflush(stdout); const char *m = rt_crt_strerror_text(g_crt_errno); char *p = RT_P(0) ? rt_crt_w2u(RT_W(0)) : NULL; \
             if (p && *p) fprintf(stderr, \"%s: %s\\n\", p, m); else fprintf(stderr, \"%s\\n\", m); free(p);"
        }
        "_assert" => {
            "fflush(stdout); fprintf(stderr, \"Assertion failed: %s, file %s, line %u\\n\", RT_P(0) ? RT_S(0) : \"\", RT_P(1) ? RT_S(1) : \"\", RT_U(2)); rt_crt_abort(c);"
        }
        "_wassert" => {
            "fflush(stdout); char *m = rt_crt_w2u(RT_W(0)), *f = rt_crt_w2u(RT_W(1)); \
             fprintf(stderr, \"Assertion failed: %s, file %s, line %u\\n\", m ? m : \"\", f ? f : \"\", RT_U(2)); rt_crt_abort(c);"
        }
        "_spawnv" | "_spawnve" | "_spawnvp" | "_spawnvpe" | "_wspawnv" | "_wspawnve"
        | "_wspawnvp" | "_wspawnvpe" | "_execv" | "_execve" | "_execvp" | "_execvpe"
        | "_wexecv" | "_wexecve" | "_wexecvp" | "_wexecvpe" => {
            return Some(spawn_body(name).into());
        }
        "_spawnl" | "_spawnle" | "_spawnlp" | "_spawnlpe" | "_wspawnl" | "_wspawnle"
        | "_wspawnlp" | "_wspawnlpe" | "_execl" | "_execle" | "_execlp" | "_execlpe"
        | "_wexecl" | "_wexecle" | "_wexeclp" | "_wexeclpe" => {
            return Some(spawn_list_body(name).into());
        }
        "_cwait" => "RT_RET((uint64_t)rt_crt_cwait((int *)RT_P(0), (int64_t)RT_A(1)));",
        "_popen" => "RT_RET(rt_crt_popen(RT_S(0), RT_S(1)));",
        "_wpopen" => {
            "char *cmd = rt_crt_w2u(RT_W(0)), *m = rt_crt_w2u(RT_W(1)); RT_RET(rt_crt_popen(cmd, m)); free(cmd); free(m);"
        }
        "_pclose" => "RT_RETI(rt_crt_pclose(RT_A(0)));",
        // ---------------- time ----------------
        "_time64" => {
            "int64_t t = (int64_t)time(NULL); if (RT_A(0)) wr64(RT_A(0), (uint64_t)t); RT_RET((uint64_t)t);"
        }
        "_time32" => {
            "int32_t t = (int32_t)time(NULL); if (RT_A(0)) wr32(RT_A(0), (uint32_t)t); RT_RETI(t);"
        }
        "_localtime64" => "RT_RETP(rt_crt_conv_time_static(RT_A(0), true, false));",
        "_localtime32" => "RT_RETP(rt_crt_conv_time_static(RT_A(0), true, true));",
        "_gmtime64" => "RT_RETP(rt_crt_conv_time_static(RT_A(0), false, false));",
        "_gmtime32" => "RT_RETP(rt_crt_conv_time_static(RT_A(0), false, true));",
        "_localtime64_s" => {
            "if (!RT_A(1)) { if (RT_A(0)) memset(RT_P(0), 0xFF, 36); RT_RETI(RT_WEINVAL); return; } RT_RETI(rt_crt_conv_time((int64_t)rd64(RT_A(1)), (int32_t *)RT_P(0), true, false));"
        }
        "_localtime32_s" => {
            "if (!RT_A(1)) { if (RT_A(0)) memset(RT_P(0), 0xFF, 36); RT_RETI(RT_WEINVAL); return; } RT_RETI(rt_crt_conv_time((int32_t)rd32(RT_A(1)), (int32_t *)RT_P(0), true, true));"
        }
        "_gmtime64_s" => {
            "if (!RT_A(1)) { if (RT_A(0)) memset(RT_P(0), 0xFF, 36); RT_RETI(RT_WEINVAL); return; } RT_RETI(rt_crt_conv_time((int64_t)rd64(RT_A(1)), (int32_t *)RT_P(0), false, false));"
        }
        "_gmtime32_s" => {
            "if (!RT_A(1)) { if (RT_A(0)) memset(RT_P(0), 0xFF, 36); RT_RETI(RT_WEINVAL); return; } RT_RETI(rt_crt_conv_time((int32_t)rd32(RT_A(1)), (int32_t *)RT_P(0), false, true));"
        }
        "_mktime64" => "RT_RET((uint64_t)rt_crt_mktime((int32_t *)RT_P(0), false, false));",
        "_mktime32" => "RT_RETI((int32_t)rt_crt_mktime((int32_t *)RT_P(0), false, true));",
        "_mkgmtime64" => "RT_RET((uint64_t)rt_crt_mktime((int32_t *)RT_P(0), true, false));",
        "_mkgmtime32" => "RT_RETI((int32_t)rt_crt_mktime((int32_t *)RT_P(0), true, true));",
        "_ctime64" => {
            "if (!RT_A(0)) { rt_crt_fail(RT_WEINVAL); RT_RET(0); return; } RT_RETP(rt_crt_ctime((int64_t)rd64(RT_A(0)), false));"
        }
        "_ctime32" => {
            "if (!RT_A(0)) { rt_crt_fail(RT_WEINVAL); RT_RET(0); return; } RT_RETP(rt_crt_ctime((int32_t)rd32(RT_A(0)), true));"
        }
        "_ctime64_s" => {
            "char *b = (char *)RT_P(0); size_t n = (size_t)RT_A(1); if (!b || n < 26 || !RT_A(2)) { if (b && n) b[0] = 0; RT_RETI(RT_WEINVAL); return; } \
             int32_t tm[9]; int e = rt_crt_conv_time((int64_t)rd64(RT_A(2)), tm, true, false); if (e) { b[0] = 0; RT_RETI(e); return; } RT_RETI(rt_crt_asctime(tm, b, n));"
        }
        "_wctime64" => {
            "if (!RT_A(0)) { rt_crt_fail(RT_WEINVAL); RT_RET(0); return; } char *s = rt_crt_ctime((int64_t)rd64(RT_A(0)), false); RT_RETP(rt_crt_widen_ascii(s, g_crt_wasctime_buf));"
        }
        "asctime" => {
            "RT_RETP(rt_crt_asctime((const int32_t *)RT_P(0), g_crt_asctime_buf, sizeof(g_crt_asctime_buf)) == 0 ? g_crt_asctime_buf : NULL);"
        }
        "asctime_s" => {
            "RT_RETI(rt_crt_asctime((const int32_t *)RT_P(2), (char *)RT_P(0), (size_t)RT_A(1)));"
        }
        "_wasctime" => {
            "RT_RETP(rt_crt_asctime((const int32_t *)RT_P(0), g_crt_asctime_buf, sizeof(g_crt_asctime_buf)) == 0 ? rt_crt_widen_ascii(g_crt_asctime_buf, g_crt_wasctime_buf) : NULL);"
        }
        "_difftime64" => "rt_crt_ret_d(c, (double)((int64_t)RT_A(0) - (int64_t)RT_A(1)));",
        "_difftime32" => "rt_crt_ret_d(c, (double)((int64_t)RT_I(0) - (int64_t)RT_I(1)));",
        "strftime" => {
            "RT_RET(rt_crt_strftime((char *)RT_P(0), (size_t)RT_A(1), RT_S(2), (const int32_t *)RT_P(3)));"
        }
        "wcsftime" => {
            "RT_RET(rt_crt_wcsftime((uint16_t *)RT_P(0), (size_t)RT_A(1), RT_W(2), (const int32_t *)RT_P(3)));"
        }
        "_tzset" => "rt_crt_tzset();",
        "__timezone" | "__p__timezone" => "RT_RETP(&g_crt_timezone);",
        "__daylight" | "__p__daylight" => "RT_RETP(&g_crt_daylight);",
        "__dstbias" | "__p__dstbias" => "RT_RETP(&g_crt_dstbias);",
        "__tzname" | "__p__tzname" => "RT_RETP(g_crt_tzname);",
        "_get_timezone" => {
            "if (!RT_A(0)) { RT_RETI(RT_WEINVAL); return; } wr32(RT_A(0), (uint32_t)g_crt_timezone); RT_RETI(0);"
        }
        "_get_daylight" => {
            "if (!RT_A(0)) { RT_RETI(RT_WEINVAL); return; } wr32(RT_A(0), (uint32_t)g_crt_daylight); RT_RETI(0);"
        }
        "_get_dstbias" => {
            "if (!RT_A(0)) { RT_RETI(RT_WEINVAL); return; } wr32(RT_A(0), (uint32_t)g_crt_dstbias); RT_RETI(0);"
        }
        "_get_tzname" => {
            "int idx = RT_I(3); if (!RT_A(0) || idx < 0 || idx > 1 || (!RT_P(1) && RT_A(2))) { RT_RETI(RT_WEINVAL); return; } \
             const char *n = (const char *)(uintptr_t)g_crt_tzname[idx]; size_t need = strlen(n) + 1; wr64(RT_A(0), need); \
             if (!RT_P(1)) { RT_RETI(0); return; } if ((size_t)RT_A(2) < need) { RT_RETI(RT_WERANGE); return; } memcpy(RT_P(1), n, need); RT_RETI(0);"
        }
        "clock" => "RT_RETI(rt_crt_clock());",
        "_ftime64" => "rt_crt_ftime((uint8_t *)RT_P(0), false);",
        "_ftime32" => "rt_crt_ftime((uint8_t *)RT_P(0), true);",
        "_ftime64_s" => {
            "if (!RT_A(0)) { RT_RETI(RT_WEINVAL); return; } rt_crt_ftime((uint8_t *)RT_P(0), false); RT_RETI(0);"
        }
        "_strdate" | "_strtime" | "_wstrdate" | "_wstrtime" => {
            return Some(strdate_body(name).into());
        }
        "_utime64" => "RT_RETI(rt_crt_utime(RT_S(0), RT_A(1), false));",
        "_utime32" => "RT_RETI(rt_crt_utime(RT_S(0), RT_A(1), true));",
        "_wutime64" => {
            "char *p = rt_crt_w2u(RT_W(0)); RT_RETI(p ? rt_crt_utime(p, RT_A(1), false) : -1); free(p);"
        }
        "_futime64" => "RT_RETI(rt_crt_utime_host(NULL, RT_I(0), RT_A(1), false));",
        "timespec_get" => {
            "if (!RT_A(0) || RT_I(1) != 1) { RT_RETI(0); return; } struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); \
             wr64(RT_A(0), (uint64_t)(int64_t)ts.tv_sec); wr32(RT_A(0) + 8, (uint32_t)ts.tv_nsec); RT_RETI(1);"
        }
        "_getsystime" => {
            "struct timeval tv; gettimeofday(&tv, NULL); time_t s = tv.tv_sec; struct tm t; localtime_r(&s, &t); \
             if (RT_A(0)) rt_crt_tm_to_win(&t, (int32_t *)RT_P(0)); RT_RET((uint32_t)(tv.tv_usec / 1000));"
        }
        // ---------------- math (mixed argument kinds) ----------------
        "fma" => {
            return Some(
                math_call(
                    "fma(rt_crt_fd(c, 0, 0), rt_crt_fd(c, 1, 1), rt_crt_fd(c, 2, 2))",
                    "rt_crt_ret_d",
                )
                .into(),
            );
        }
        "_chgsign" => "rt_crt_ret_d(c, -rt_crt_fd(c, 0, 0));",
        "lround" => "rt_crt_math_long(c, round(rt_crt_fd(c, 0, 0)));",
        "lrint" => "rt_crt_math_long(c, rint(rt_crt_fd(c, 0, 0)));",
        "llround" => "rt_crt_math_llong(c, round(rt_crt_fd(c, 0, 0)));",
        "llrint" => "rt_crt_math_llong(c, rint(rt_crt_fd(c, 0, 0)));",
        "lroundf" => "rt_crt_math_long(c, round((double)rt_crt_ff(c, 0, 0)));",
        "lrintf" => "rt_crt_math_long(c, rint((double)rt_crt_ff(c, 0, 0)));",
        "llroundf" => "rt_crt_math_llong(c, round((double)rt_crt_ff(c, 0, 0)));",
        "llrintf" => "rt_crt_math_llong(c, rint((double)rt_crt_ff(c, 0, 0)));",
        "ilogb" => "RT_RETI(ilogb(rt_crt_fd(c, 0, 0)));",
        "ilogbf" => "RT_RETI(ilogbf(rt_crt_ff(c, 0, 0)));",
        "scalbn" | "ldexp" => {
            return Some(
                math_call(
                    "scalbn(rt_crt_fd(c, 0, 0), (int)(int32_t)(uint32_t)RT_MIXED(1, 0))",
                    "rt_crt_ret_d",
                )
                .into(),
            );
        }
        "scalbln" => {
            return Some(
                math_call(
                    "scalbln(rt_crt_fd(c, 0, 0), (long)(int32_t)(uint32_t)RT_MIXED(1, 0))",
                    "rt_crt_ret_d",
                )
                .into(),
            );
        }
        "scalbnf" | "ldexpf" => {
            return Some(
                math_call(
                    "scalbnf(rt_crt_ff(c, 0, 0), (int)(int32_t)(uint32_t)RT_MIXED(1, 0))",
                    "rt_crt_ret_f",
                )
                .into(),
            );
        }
        "frexp" => {
            "int e = 0; double r = frexp(rt_crt_fd(c, 0, 0), &e); uint64_t p = (uint64_t)RT_MIXED(1, 0); if (p) wr32(p, (uint32_t)e); rt_crt_ret_d(c, r);"
        }
        "frexpf" => {
            "int e = 0; float r = frexpf(rt_crt_ff(c, 0, 0), &e); uint64_t p = (uint64_t)RT_MIXED(1, 0); if (p) wr32(p, (uint32_t)e); rt_crt_ret_f(c, r);"
        }
        "modf" => {
            "double ip = 0; double r = modf(rt_crt_fd(c, 0, 0), &ip); uint64_t p = (uint64_t)RT_MIXED(1, 0); if (p) memcpy((void *)(uintptr_t)p, &ip, 8); rt_crt_ret_d(c, r);"
        }
        "modff" => {
            "float ip = 0; float r = modff(rt_crt_ff(c, 0, 0), &ip); uint64_t p = (uint64_t)RT_MIXED(1, 0); if (p) memcpy((void *)(uintptr_t)p, &ip, 4); rt_crt_ret_f(c, r);"
        }
        "remquo" => {
            "int q = 0; double r = remquo(rt_crt_fd(c, 0, 0), rt_crt_fd(c, 1, 1), &q); uint64_t p = (uint64_t)RT_MIXED(2, 0); if (p) wr32(p, (uint32_t)q); rt_crt_ret_d(c, r);"
        }
        "nan" => "rt_crt_ret_d(c, nan(RT_P(0) ? RT_S(0) : \"\"));",
        "nanf" => "rt_crt_ret_f(c, nanf(RT_P(0) ? RT_S(0) : \"\"));",
        "_isnan" => "RT_RETI(isnan(rt_crt_fd(c, 0, 0)) ? 1 : 0);",
        "_finite" => "RT_RETI(isfinite(rt_crt_fd(c, 0, 0)) ? 1 : 0);",
        "_isnanf" => "RT_RETI(isnan(rt_crt_ff(c, 0, 0)) ? 1 : 0);",
        "_finitef" => "RT_RETI(isfinite(rt_crt_ff(c, 0, 0)) ? 1 : 0);",
        "_j0" => "rt_crt_ret_d(c, j0(rt_crt_fd(c, 0, 0)));",
        "_j1" => "rt_crt_ret_d(c, j1(rt_crt_fd(c, 0, 0)));",
        "_y0" => {
            return Some(math_call("y0(rt_crt_fd(c, 0, 0))", "rt_crt_ret_d").into());
        }
        "_y1" => {
            return Some(math_call("y1(rt_crt_fd(c, 0, 0))", "rt_crt_ret_d").into());
        }
        "_jn" => "rt_crt_ret_d(c, jn((int)(int32_t)(uint32_t)RT_A(0), rt_crt_fd(c, 0, 1)));",
        "_yn" => {
            return Some(
                math_call(
                    "yn((int)(int32_t)(uint32_t)RT_A(0), rt_crt_fd(c, 0, 1))",
                    "rt_crt_ret_d",
                )
                .into(),
            );
        }
        "_dclass" => "RT_RETI(rt_crt_dclass(rt_crt_fd(c, 0, 0)));",
        "_fdclass" => "RT_RETI(rt_crt_dclass((double)rt_crt_ff(c, 0, 0)));",
        "_dsign" => "RT_RETI(signbit(rt_crt_fd(c, 0, 0)) ? 0x8000 : 0);",
        "_fdsign" => "RT_RETI(signbit(rt_crt_ff(c, 0, 0)) ? 0x8000 : 0);",
        "_dtest" => "double d = 0; if (RT_A(0)) memcpy(&d, RT_P(0), 8); RT_RETI(rt_crt_dclass(d));",
        "_fdtest" => {
            "float f = 0; if (RT_A(0)) memcpy(&f, RT_P(0), 4); RT_RETI(rt_crt_dclass((double)f));"
        }
        // ---------------- stdio streams ----------------
        "__iob_func" | "__p__iob" => "RT_RETP(g_crt_iob);",
        "__acrt_iob_func" => "uint32_t i = RT_U(0); RT_RET(i < 3 ? rt_crt_stream_ptr((int)i) : 0);",
        "fopen" => "RT_RET(rt_crt_fopen(RT_S(0), RT_S(1), RT_SH_DENYNO));",
        "_fsopen" => "RT_RET(rt_crt_fopen(RT_S(0), RT_S(1), RT_I(2)));",
        "_wfopen" => "RT_RET(rt_crt_wfopen(RT_W(0), RT_W(1), RT_SH_DENYNO));",
        "_wfsopen" => "RT_RET(rt_crt_wfopen(RT_W(0), RT_W(1), RT_I(2)));",
        "fopen_s" => {
            "if (!RT_A(0)) { rt_crt_invalid_param(c, RT_WEINVAL); RT_RETI(RT_WEINVAL); return; } uint64_t f = rt_crt_fopen(RT_S(1), RT_S(2), 0x80 /* _SH_SECURE */); wr64(RT_A(0), f); RT_RETI(f ? 0 : g_crt_errno);"
        }
        "_wfopen_s" => {
            "if (!RT_A(0)) { rt_crt_invalid_param(c, RT_WEINVAL); RT_RETI(RT_WEINVAL); return; } uint64_t f = rt_crt_wfopen(RT_W(1), RT_W(2), 0x80 /* _SH_SECURE */); wr64(RT_A(0), f); RT_RETI(f ? 0 : g_crt_errno);"
        }
        "freopen" => "RT_RET(rt_crt_freopen(RT_S(0), RT_S(1), RT_A(2)));",
        "_wfreopen" => {
            "char *p = RT_P(0) ? rt_crt_w2u(RT_W(0)) : NULL, *m = rt_crt_w2u(RT_W(1)); RT_RET(rt_crt_freopen(p, m, RT_A(2))); free(p); free(m);"
        }
        "freopen_s" => {
            "if (!RT_A(0)) { RT_RETI(RT_WEINVAL); return; } uint64_t f = rt_crt_freopen(RT_S(1), RT_S(2), RT_A(3)); wr64(RT_A(0), f); RT_RETI(f ? 0 : g_crt_errno);"
        }
        "_wfreopen_s" => {
            "if (!RT_A(0)) { RT_RETI(RT_WEINVAL); return; } char *p = RT_P(1) ? rt_crt_w2u(RT_W(1)) : NULL, *m = rt_crt_w2u(RT_W(2)); \
             uint64_t f = rt_crt_freopen(p, m, RT_A(3)); free(p); free(m); wr64(RT_A(0), f); RT_RETI(f ? 0 : g_crt_errno);"
        }
        "_fdopen" => {
            "RtCrtMode md = rt_crt_parse_mode(RT_S(1)); if (!md.ok || !rt_crt_fd_valid(RT_I(0))) { rt_crt_fail(md.ok ? RT_WEBADF : RT_WEINVAL); RT_RET(0); return; } \
             int idx = rt_crt_reserve_stream(); if (idx < 0) { RT_RET(0); return; } \
             uint64_t f = rt_crt_fdopen_mode(RT_I(0), md, NULL, idx); if (!f) rt_crt_release_stream(idx); RT_RET(f);"
        }
        "_wfdopen" => {
            "char *m = rt_crt_w2u(RT_W(1)); RtCrtMode md = rt_crt_parse_mode(m); free(m); if (!md.ok || !rt_crt_fd_valid(RT_I(0))) { rt_crt_fail(RT_WEINVAL); RT_RET(0); return; } \
             int idx = rt_crt_reserve_stream(); if (idx < 0) { RT_RET(0); return; } \
             uint64_t f = rt_crt_fdopen_mode(RT_I(0), md, NULL, idx); if (!f) rt_crt_release_stream(idx); RT_RET(f);"
        }
        "fclose" => "RT_RETI(rt_crt_fclose(RT_A(0)));",
        "_fcloseall" => {
            "int n = 0; for (int i = 3; i < RT_CRT_MAX_FILES; i++) if (g_crt_streams[i].in_use && g_crt_streams[i].fp) { rt_crt_fclose(rt_crt_stream_ptr(i)); n++; } RT_RETI(n);"
        }
        "fflush" => {
            "if (!RT_A(0)) { RT_RETI(rt_crt_flush_all()); return; } FILE *fp = rt_crt_fp(RT_A(0)); if (!fp) { rt_crt_fail(RT_WEINVAL); RT_RETI(-1); return; } \
             int r = fflush(fp); if (r) rt_crt_fail_host(errno); rt_crt_sync_flags(RT_A(0)); RT_RETI(r ? -1 : 0);"
        }
        "_flushall" => {
            "int n = 0; for (int i = 0; i < RT_CRT_MAX_FILES; i++) if (g_crt_streams[i].in_use && g_crt_streams[i].fp) { fflush(g_crt_streams[i].fp); n++; } RT_RETI(n);"
        }
        "fread" => {
            "FILE *fp = rt_crt_fp(RT_A(3)); if (!fp || (!RT_P(0) && RT_A(1) && RT_A(2))) { rt_crt_fail(RT_WEINVAL); RT_RET(0); return; } \
             size_t r = (RT_A(1) && RT_A(2)) ? fread(RT_P(0), (size_t)RT_A(1), (size_t)RT_A(2), fp) : 0; rt_crt_sync_flags(RT_A(3)); RT_RET(r);"
        }
        "fread_s" => {
            "FILE *fp = rt_crt_fp(RT_A(4)); size_t cap = (size_t)RT_A(1), sz = (size_t)RT_A(2), n = (size_t)RT_A(3); \
             if (!fp || !RT_P(0)) { rt_crt_fail(RT_WEINVAL); RT_RET(0); return; } if (sz && n > cap / sz) { rt_crt_invalid_param(c, RT_WERANGE); RT_RET(0); return; } \
             size_t r = (sz && n) ? fread(RT_P(0), sz, n, fp) : 0; rt_crt_sync_flags(RT_A(4)); RT_RET(r);"
        }
        "fwrite" => {
            "FILE *fp = rt_crt_fp(RT_A(3)); if (!fp) { rt_crt_fail(RT_WEINVAL); RT_RET(0); return; } \
             size_t r = (RT_A(1) && RT_A(2)) ? fwrite(RT_P(0), (size_t)RT_A(1), (size_t)RT_A(2), fp) : 0; rt_crt_sync_flags(RT_A(3)); RT_RET(r);"
        }
        "fgetc" | "_filbuf" => {
            "FILE *fp = rt_crt_fp(RT_A(0)); if (!fp) { rt_crt_fail(RT_WEINVAL); RT_RETI(-1); return; } int ch = fgetc(fp); rt_crt_sync_flags(RT_A(0)); RT_RETI(ch);"
        }
        "getchar" => "int ch = fgetc(stdin); rt_crt_sync_flags(rt_crt_stream_ptr(0)); RT_RETI(ch);",
        "fputc" => {
            "FILE *fp = rt_crt_fp(RT_A(1)); if (!fp) { rt_crt_fail(RT_WEINVAL); RT_RETI(-1); return; } int r = fputc(RT_I(0), fp); rt_crt_sync_flags(RT_A(1)); RT_RETI(r);"
        }
        "_flsbuf" => {
            "FILE *fp = rt_crt_fp(RT_A(1)); if (!fp) { rt_crt_fail(RT_WEINVAL); RT_RETI(-1); return; } int r = fputc(RT_I(0), fp); rt_crt_sync_flags(RT_A(1)); RT_RETI(r);"
        }
        "putchar_crt" => "int r = fputc(RT_I(0), stdout); RT_RETI(r);",
        "fgets" => "RT_RET(rt_crt_fgets((char *)RT_P(0), RT_I(1), RT_A(2)));",
        "fputs" => {
            "FILE *fp = rt_crt_fp(RT_A(1)); if (!fp || !RT_P(0)) { rt_crt_fail(RT_WEINVAL); RT_RETI(-1); return; } int r = fputs(RT_S(0), fp); rt_crt_sync_flags(RT_A(1)); RT_RETI(r < 0 ? -1 : 0);"
        }
        "gets" => {
            "char *b = (char *)RT_P(0); if (!b) { RT_RET(0); return; } size_t n = 0; int ch; \
             while ((ch = fgetc(stdin)) != EOF && ch != '\\n') b[n++] = (char)ch; b[n] = 0; rt_crt_sync_flags(rt_crt_stream_ptr(0)); RT_RETP((ch == EOF && n == 0) ? NULL : b);"
        }
        "gets_s" => {
            "char *b = (char *)RT_P(0); size_t cap = (size_t)RT_A(1); if (!b || !cap) { rt_crt_invalid_param(c, RT_WEINVAL); RT_RET(0); return; } \
             size_t n = 0; int ch; bool over = false; while ((ch = fgetc(stdin)) != EOF && ch != '\\n') { if (n + 1 < cap) b[n++] = (char)ch; else over = true; } \
             b[n] = 0; rt_crt_sync_flags(rt_crt_stream_ptr(0)); if (over) { b[0] = 0; rt_crt_invalid_param(c, RT_WERANGE); RT_RET(0); return; } RT_RETP((ch == EOF && n == 0) ? NULL : b);"
        }
        "ungetc" => {
            "FILE *fp = rt_crt_fp(RT_A(1)); if (!fp) { rt_crt_fail(RT_WEINVAL); RT_RETI(-1); return; } int r = ungetc(RT_I(0), fp); rt_crt_sync_flags(RT_A(1)); RT_RETI(r);"
        }
        "fseek" => {
            "FILE *fp = rt_crt_fp(RT_A(0)); int o = RT_I(2); if (!fp || o < 0 || o > 2) { rt_crt_fail(RT_WEINVAL); RT_RETI(-1); return; } \
             int r = fseeko(fp, (off_t)RT_I(1), o); if (r) rt_crt_fail_host(errno); else rt_crt_reset_wide(RT_A(0)); rt_crt_sync_flags(RT_A(0)); RT_RETI(r ? -1 : 0);"
        }
        "_fseeki64" => {
            "FILE *fp = rt_crt_fp(RT_A(0)); int o = RT_I(2); if (!fp || o < 0 || o > 2) { rt_crt_fail(RT_WEINVAL); RT_RETI(-1); return; } \
             int r = fseeko(fp, (off_t)(int64_t)RT_A(1), o); if (r) rt_crt_fail_host(errno); else rt_crt_reset_wide(RT_A(0)); rt_crt_sync_flags(RT_A(0)); RT_RETI(r ? -1 : 0);"
        }
        "ftell" => {
            "FILE *fp = rt_crt_fp(RT_A(0)); if (!fp) { rt_crt_fail(RT_WEINVAL); RT_RETI(-1); return; } off_t p = ftello(fp); \
             if (p < 0) { rt_crt_fail_host(errno); RT_RETI(-1); } else if (p > INT32_MAX) { rt_crt_fail(RT_WEINVAL); RT_RETI(-1); } else RT_RETI((int32_t)p);"
        }
        "_ftelli64" => {
            "FILE *fp = rt_crt_fp(RT_A(0)); if (!fp) { rt_crt_fail(RT_WEINVAL); RT_RET((uint64_t)-1); return; } off_t p = ftello(fp); if (p < 0) rt_crt_fail_host(errno); RT_RET((uint64_t)(int64_t)p);"
        }
        "fgetpos" => {
            "FILE *fp = rt_crt_fp(RT_A(0)); if (!fp || !RT_A(1)) { rt_crt_fail(RT_WEINVAL); RT_RETI(-1); return; } off_t p = ftello(fp); \
             if (p < 0) { rt_crt_fail_host(errno); RT_RETI(-1); return; } wr64(RT_A(1), (uint64_t)(int64_t)p); RT_RETI(0);"
        }
        "fsetpos" => {
            "FILE *fp = rt_crt_fp(RT_A(0)); if (!fp || !RT_A(1)) { rt_crt_fail(RT_WEINVAL); RT_RETI(-1); return; } \
             int r = fseeko(fp, (off_t)(int64_t)rd64(RT_A(1)), SEEK_SET); if (r) rt_crt_fail_host(errno); else rt_crt_reset_wide(RT_A(0)); rt_crt_sync_flags(RT_A(0)); RT_RETI(r ? -1 : 0);"
        }
        "rewind" => {
            "FILE *fp = rt_crt_fp(RT_A(0)); if (fp) { rewind(fp); rt_crt_reset_wide(RT_A(0)); rt_crt_sync_flags(RT_A(0)); }"
        }
        "feof" => {
            "FILE *fp = rt_crt_fp(RT_A(0)); if (!fp) { rt_crt_fail(RT_WEINVAL); RT_RETI(0); return; } RT_RETI(feof(fp) ? RT_IOEOF : 0);"
        }
        "ferror" => {
            "FILE *fp = rt_crt_fp(RT_A(0)); if (!fp) { rt_crt_fail(RT_WEINVAL); RT_RETI(0); return; } RT_RETI(ferror(fp) ? RT_IOERR : 0);"
        }
        "clearerr" => {
            "FILE *fp = rt_crt_fp(RT_A(0)); if (fp) { clearerr(fp); rt_crt_sync_flags(RT_A(0)); }"
        }
        "clearerr_s" => {
            "FILE *fp = rt_crt_fp(RT_A(0)); if (!fp) { RT_RETI(RT_WEINVAL); return; } clearerr(fp); rt_crt_sync_flags(RT_A(0)); RT_RETI(0);"
        }
        "setvbuf" => "RT_RETI(rt_crt_setvbuf(RT_A(0), (char *)RT_P(1), RT_I(2), (size_t)RT_A(3)));",
        "setbuf" => "rt_crt_setvbuf(RT_A(0), (char *)RT_P(1), RT_P(1) ? 0 : 4, 512);",
        "tmpfile" => "RT_RET(rt_crt_tmpfile());",
        "tmpfile_s" => {
            "if (!RT_A(0)) { RT_RETI(RT_WEINVAL); return; } uint64_t f = rt_crt_tmpfile(); wr64(RT_A(0), f); RT_RETI(f ? 0 : g_crt_errno);"
        }
        "_fileno" => {
            "FILE *fp = rt_crt_fp(RT_A(0)); if (!fp) { rt_crt_fail(RT_WEINVAL); RT_RETI(-1); return; } RT_RETI(fileno(fp));"
        }
        "_filwbuf" | "fgetwc" => {
            "int i = rt_crt_stream_index(RT_A(0)); if (i < 0) { rt_crt_fail(RT_WEINVAL); RT_RET(0xFFFF); return; } \
             int u = rt_crt_getwc_unit(i); rt_crt_sync_flags(RT_A(0)); RT_RET(u < 0 ? 0xFFFF : (uint32_t)u);"
        }
        "getwchar" => {
            "int u = rt_crt_getwc_unit(0); rt_crt_sync_flags(rt_crt_stream_ptr(0)); RT_RET(u < 0 ? 0xFFFF : (uint32_t)u);"
        }
        "_flswbuf" | "fputwc" => {
            "int i = rt_crt_stream_index(RT_A(1)); if (i < 0) { rt_crt_fail(RT_WEINVAL); RT_RET(0xFFFF); return; } \
             bool ok = rt_crt_putwc_unit(i, (uint16_t)RT_A(0)); rt_crt_sync_flags(RT_A(1)); RT_RET(ok ? (uint16_t)RT_A(0) : 0xFFFF);"
        }
        "putwchar" => {
            "bool ok = rt_crt_putwc_unit(1, (uint16_t)RT_A(0)); RT_RET(ok ? (uint16_t)RT_A(0) : 0xFFFF);"
        }
        "fgetws" => "RT_RET(rt_crt_fgetws((uint16_t *)RT_P(0), RT_I(1), RT_A(2)));",
        "fputws" => {
            "int i = rt_crt_stream_index(RT_A(1)); if (i < 0 || !RT_P(0)) { rt_crt_fail(RT_WEINVAL); RT_RET(0xFFFF); return; } \
             bool ok = rt_crt_putws_n(i, RT_W(0), rt_crt_wcslen(RT_W(0))); rt_crt_sync_flags(RT_A(1)); RT_RETI(ok ? 0 : 0xFFFF);"
        }
        "_putws" => {
            "bool ok = RT_P(0) && rt_crt_putws_n(1, RT_W(0), rt_crt_wcslen(RT_W(0))) && rt_crt_putwc_unit(1, '\\n'); RT_RETI(ok ? 0 : 0xFFFF);"
        }
        "_getws" => {
            "uint16_t *b = (uint16_t *)RT_P(0); if (!b) { RT_RET(0); return; } size_t n = 0; int u; \
             while ((u = rt_crt_getwc_unit(0)) >= 0 && u != '\\n') b[n++] = (uint16_t)u; b[n] = 0; RT_RETP((u < 0 && n == 0) ? NULL : b);"
        }
        "ungetwc" => {
            "int i = rt_crt_stream_index(RT_A(1)); if (i < 0) { rt_crt_fail(RT_WEINVAL); RT_RET(0xFFFF); return; } int r = rt_crt_ungetwc(i, (int)(uint16_t)RT_A(0)); RT_RET(r < 0 ? 0xFFFF : (uint32_t)r);"
        }
        "fwide" => "RT_RETI(RT_I(1));",
        "_lock_file" => "FILE *fp = rt_crt_fp(RT_A(0)); if (fp) flockfile(fp);",
        "_unlock_file" => "FILE *fp = rt_crt_fp(RT_A(0)); if (fp) funlockfile(fp);",
        "_getw" => {
            "FILE *fp = rt_crt_fp(RT_A(0)); int32_t v = -1; if (!fp || fread(&v, 4, 1, fp) != 1) v = -1; if (fp) rt_crt_sync_flags(RT_A(0)); RT_RETI(v);"
        }
        "_putw" => {
            "FILE *fp = rt_crt_fp(RT_A(1)); int32_t v = RT_I(0); bool ok = fp && fwrite(&v, 4, 1, fp) == 1; if (fp) rt_crt_sync_flags(RT_A(1)); RT_RETI(ok ? v : -1);"
        }
        "_rmtmp" => "RT_RETI(0);",
        // msvcrt.dll: L_tmpnam is 14, so the name is short and relative to the current folder.
        "tmpnam" => {
            "char *b = RT_P(0) ? (char *)RT_P(0) : g_crt_tmpnam_buf; RT_RETP(rt_crt_short_tmpnam(b, 14) ? b : NULL);"
        }
        "_wtmpnam" => {
            "static _Thread_local uint16_t wb[14]; uint16_t *out = RT_P(0) ? (uint16_t *)RT_P(0) : wb; char b[14]; \
             if (!rt_crt_short_tmpnam(b, sizeof(b))) { RT_RET(0); return; } RT_RETP(rt_crt_widen_ascii(b, out));"
        }
        // The UCRT: L_tmpnam is 260 and the name is a full path in the temp folder.
        "tmpnam_ucrt" => {
            "char *b = RT_P(0) ? (char *)RT_P(0) : g_crt_tmpnam_buf; char dir[2048]; snprintf(dir, sizeof(dir), \"%s\", rt_crt_tmp_dir()); rt_crt_strip_slash(dir); \
             RT_RETP(rt_crt_make_temp_name(dir, \"s\", b, 260) ? b : NULL);"
        }
        "tmpnam_s" => {
            "char *b = (char *)RT_P(0); if (!b || !RT_A(1)) { RT_RETI(RT_WEINVAL); return; } char dir[2048]; snprintf(dir, sizeof(dir), \"%s\", rt_crt_tmp_dir()); rt_crt_strip_slash(dir); \
             RT_RETI(rt_crt_make_temp_name(dir, \"s\", b, (size_t)RT_A(1)) ? 0 : g_crt_errno);"
        }
        "_wtmpnam_ucrt" => {
            "static _Thread_local uint16_t wb[260]; uint16_t *out = RT_P(0) ? (uint16_t *)RT_P(0) : wb; char b[260]; char dir[2048]; \
             snprintf(dir, sizeof(dir), \"%s\", rt_crt_tmp_dir()); rt_crt_strip_slash(dir); \
             if (!rt_crt_make_temp_name(dir, \"s\", b, sizeof(b))) { RT_RET(0); return; } \
             if (rt_utf8_to_utf16_n(b, -1, NULL, 0) > 260) { rt_crt_fail(RT_WERANGE); RT_RET(0); return; } rt_utf8_to_utf16_n(b, -1, out, 260); RT_RETP(out);"
        }
        "_tempnam" => "RT_RETP(rt_crt_tempnam(RT_S(0), RT_S(1)));",
        "_wtempnam" => {
            "char *d = RT_P(0) ? rt_crt_w2u(RT_W(0)) : NULL, *p = RT_P(1) ? rt_crt_w2u(RT_W(1)) : NULL; char *r = rt_crt_tempnam(d, p); free(d); free(p); \
             RT_RETP(r ? rt_crt_u2w(r) : NULL); free(r);"
        }
        "_mktemp" => "RT_RETP(rt_crt_mktemp((char *)RT_P(0)));",
        "_mktemp_s" => {
            "char *t = (char *)RT_P(0); if (!t || strnlen(t, (size_t)RT_A(1)) >= (size_t)RT_A(1)) { RT_RETI(RT_WEINVAL); return; } RT_RETI(rt_crt_mktemp(t) ? 0 : g_crt_errno);"
        }
        "_wmktemp" => {
            "uint16_t *w = (uint16_t *)RT_P(0); size_t wl = rt_crt_wcslen(w); char *t = rt_crt_w2u(w); \
             if (!t || wl < 6 || !rt_crt_mktemp(t)) { free(t); RT_RET(0); return; } \
             /* mktemp changed only the last six (ASCII) characters; copy just those back. */ \
             size_t tl = strlen(t); for (size_t k = 0; k < 6; k++) w[wl - 6 + k] = (uint8_t)t[tl - 6 + k]; free(t); RT_RETP(w);"
        }
        "_set_printf_count_output" => {
            "int old = g_crt_printf_count_output; g_crt_printf_count_output = RT_I(0) != 0; RT_RETI(old);"
        }
        "_get_printf_count_output" => "RT_RETI(g_crt_printf_count_output);",
        "_set_output_format" => {
            "uint32_t old = (uint32_t)g_crt_output_format; g_crt_output_format = (int)RT_U(0); RT_RET(old);"
        }
        "_get_output_format" => "RT_RET((uint32_t)g_crt_output_format);",
        // ---------------- low-level descriptors ----------------
        "_open" => "RT_RETI(rt_crt_open(RT_S(0), RT_I(1), RT_I(2), RT_SH_DENYNO));",
        "_wopen" => "RT_RETI(rt_crt_wopen(RT_W(0), RT_I(1), RT_I(2), RT_SH_DENYNO));",
        "_sopen" => "RT_RETI(rt_crt_open(RT_S(0), RT_I(1), RT_I(3), RT_I(2)));",
        "_wsopen" => "RT_RETI(rt_crt_wopen(RT_W(0), RT_I(1), RT_I(3), RT_I(2)));",
        "_sopen_s" => {
            "if (!RT_A(0)) { RT_RETI(RT_WEINVAL); return; } int fd = rt_crt_open(RT_S(1), RT_I(2), RT_I(4), RT_I(3)); wr32(RT_A(0), (uint32_t)fd); RT_RETI(fd < 0 ? g_crt_errno : 0);"
        }
        "_wsopen_s" => {
            "if (!RT_A(0)) { RT_RETI(RT_WEINVAL); return; } int fd = rt_crt_wopen(RT_W(1), RT_I(2), RT_I(4), RT_I(3)); wr32(RT_A(0), (uint32_t)fd); RT_RETI(fd < 0 ? g_crt_errno : 0);"
        }
        "_creat" => {
            "RT_RETI(rt_crt_open(RT_S(0), RT_O_WRONLY | RT_O_CREAT | RT_O_TRUNC, RT_I(1), RT_SH_DENYNO));"
        }
        "_wcreat" => {
            "RT_RETI(rt_crt_wopen(RT_W(0), RT_O_WRONLY | RT_O_CREAT | RT_O_TRUNC, RT_I(1), RT_SH_DENYNO));"
        }
        "_read" => "RT_RETI(rt_crt_fd_read(RT_I(0), RT_P(1), RT_U(2)));",
        "_write" => "RT_RETI(rt_crt_fd_write(RT_I(0), RT_P(1), RT_U(2)));",
        "_close" => "RT_RETI(rt_crt_close(RT_I(0)));",
        "_lseek" => {
            "int64_t r = rt_crt_lseek(RT_I(0), RT_I(1), RT_I(2)); if (r > INT32_MAX) { rt_crt_fail(RT_WEINVAL); RT_RETI(-1); } else RT_RETI((int32_t)r);"
        }
        "_lseeki64" => "RT_RET((uint64_t)rt_crt_lseek(RT_I(0), (int64_t)RT_A(1), RT_I(2)));",
        "_tell" => {
            "int64_t r = rt_crt_lseek(RT_I(0), 0, 1); if (r > INT32_MAX) { rt_crt_fail(RT_WEINVAL); RT_RETI(-1); } else RT_RETI((int32_t)r);"
        }
        "_telli64" => "RT_RET((uint64_t)rt_crt_lseek(RT_I(0), 0, 1));",
        "_eof" => "RT_RETI(rt_crt_eof(RT_I(0)));",
        "_filelength" => {
            "int64_t r = rt_crt_filelength(RT_I(0)); if (r > INT32_MAX) { rt_crt_fail(RT_WEINVAL); RT_RETI(-1); } else RT_RETI((int32_t)r);"
        }
        "_filelengthi64" => "RT_RET((uint64_t)rt_crt_filelength(RT_I(0)));",
        "_chsize" => "RT_RETI(rt_crt_chsize(RT_I(0), RT_I(1)) == 0 ? 0 : -1);",
        "_chsize_s" => "RT_RETI(rt_crt_chsize(RT_I(0), (int64_t)RT_A(1)));",
        "_commit" => {
            "if (fsync(RT_I(0)) != 0 && errno != EINVAL) { rt_crt_fail_host(errno); RT_RETI(-1); } else RT_RETI(0);"
        }
        "_dup" => {
            "int fd = dup(RT_I(0)); if (fd < 0) { rt_crt_fail_host(errno); RT_RETI(-1); return; } \
             if (fd < RT_CRT_MAX_FD && RT_I(0) >= 0 && RT_I(0) < RT_CRT_MAX_FD) g_crt_fd_mode[fd] = g_crt_fd_mode[RT_I(0)]; \
             rt_crt_ioinfo_open(fd, fd < RT_CRT_MAX_FD ? (int)g_crt_fd_mode[fd] : 0); RT_RETI(fd);"
        }
        "_dup2" => {
            "int a = RT_I(0), b = RT_I(1); if (b < 0) { rt_crt_fail(RT_WEBADF); RT_RETI(-1); return; } if (b == 1 || b == 2) fflush(b == 1 ? stdout : stderr); \
             if (dup2(a, b) < 0) { rt_crt_fail_host(errno); RT_RETI(-1); return; } \
             if (a != b) rt_crt_share_dup(a, b); \
             if (a >= 0 && a < RT_CRT_MAX_FD && b < RT_CRT_MAX_FD) g_crt_fd_mode[b] = g_crt_fd_mode[a]; \
             rt_crt_ioinfo_open(b, b < RT_CRT_MAX_FD ? (int)g_crt_fd_mode[b] : 0); RT_RETI(0);"
        }
        "_isatty" => "RT_RETI(isatty(RT_I(0)) ? 1 : 0);",
        "_get_osfhandle" => {
            "int fd = RT_I(0); uint64_t h = rt_crt_ioinfo_handle(fd); if (h) { RT_RET(h); return; } \
             if (!rt_crt_fd_valid(fd)) { rt_crt_fail(RT_WEBADF); RT_RET(~0ULL); return; } RT_RET(RT_HANDLE_FD_OFFSET + (uint64_t)fd);"
        }
        "_open_osfhandle" => {
            "int fd = rt_handle_to_fd(RT_A(0)); if (fd < 0 || !rt_crt_fd_valid(fd)) { rt_crt_fail(RT_WEMFILE); RT_RETI(-1); return; } \
             if (fd < RT_CRT_MAX_FD) { int f = RT_I(1); g_crt_fd_mode[fd] = (f & RT_O_BINARY) ? RT_O_BINARY : (f & RT_O_U16TEXT) ? RT_O_U16TEXT : (f & RT_O_U8TEXT) ? RT_O_U8TEXT : (f & RT_O_WTEXT) ? RT_O_WTEXT : 0; } rt_crt_ioinfo_open(fd, RT_I(1)); RT_RETI(fd);"
        }
        "_setmode" => "RT_RETI(rt_crt_setmode(RT_I(0), RT_I(1)));",
        "_pipe" => {
            "int fds[2]; if (!RT_A(0)) { rt_crt_fail(RT_WEINVAL); RT_RETI(-1); return; } if (pipe(fds) != 0) { rt_crt_fail_host(errno); RT_RETI(-1); return; } \
             if (RT_I(2) & RT_O_NOINHERIT) { fcntl(fds[0], F_SETFD, FD_CLOEXEC); fcntl(fds[1], F_SETFD, FD_CLOEXEC); } \
             for (int k = 0; k < 2; k++) { if (fds[k] < RT_CRT_MAX_FD) g_crt_fd_mode[fds[k]] = (RT_I(2) & RT_O_BINARY) ? RT_O_BINARY : 0; rt_crt_ioinfo_open(fds[k], RT_I(2)); } \
             wr32(RT_A(0), (uint32_t)fds[0]); wr32(RT_A(0) + 4, (uint32_t)fds[1]); RT_RETI(0);"
        }
        "_locking" => "RT_RETI(rt_crt_locking(RT_I(0), RT_I(1), (long)RT_I(2)));",
        "_umask" => {
            "uint32_t old = g_crt_umask; g_crt_umask = RT_U(0) & 0x180u; RT_RETI((int)old);"
        }
        "_umask_s" => {
            "if (RT_U(0) & ~0x180u) { RT_RETI(RT_WEINVAL); return; } if (RT_A(1)) wr32(RT_A(1), g_crt_umask); g_crt_umask = RT_U(0); RT_RETI(0);"
        }
        // ---------------- files and directories ----------------
        "_mkdir" => "RT_RETI(rt_crt_mkdir(RT_S(0)));",
        "_rmdir" => "RT_RETI(rt_crt_rmdir(RT_S(0)));",
        "_chdir" => "RT_RETI(rt_crt_chdir(RT_S(0)));",
        "_access" => "RT_RETI(rt_crt_access(RT_S(0), RT_I(1)));",
        "_access_s" => "RT_RETI(rt_crt_access(RT_S(0), RT_I(1)) == 0 ? 0 : g_crt_errno);",
        "_chmod" => "RT_RETI(rt_crt_chmod(RT_S(0), RT_I(1)));",
        "remove" | "_unlink" => "RT_RETI(rt_crt_unlink(RT_S(0)));",
        "rename" => "RT_RETI(rt_crt_rename(RT_S(0), RT_S(1)));",
        "_wmkdir" | "_wrmdir" | "_wchdir" | "_wremove" | "_wunlink" => {
            return Some(wide_path1_body(name).into());
        }
        "_waccess" | "_wchmod" | "_waccess_s" => return Some(wide_path_int_body(name).into()),
        "_wrename" => {
            "char *a = rt_crt_w2u(RT_W(0)), *b = rt_crt_w2u(RT_W(1)); RT_RETI((a && b) ? rt_crt_rename(a, b) : -1); free(a); free(b);"
        }
        "_getcwd" => "RT_RETP(rt_crt_getcwd((char *)RT_P(0), RT_I(1)));",
        "_wgetcwd" => "RT_RETP(rt_crt_wgetcwd((uint16_t *)RT_P(0), RT_I(1)));",
        "_getdcwd" => {
            "int d = RT_I(0); if (d != 0 && d != 3) { rt_crt_fail(RT_WEACCES); RT_RET(0); return; } RT_RETP(rt_crt_getcwd((char *)RT_P(1), RT_I(2)));"
        }
        "_wgetdcwd" => {
            "int d = RT_I(0); if (d != 0 && d != 3) { rt_crt_fail(RT_WEACCES); RT_RET(0); return; } RT_RETP(rt_crt_wgetcwd((uint16_t *)RT_P(1), RT_I(2)));"
        }
        "_getdrive" => "RT_RETI(3);",
        "_getdrives" => "RT_RET(4u);",
        "_chdrive" => {
            "if (RT_I(0) == 3) RT_RETI(0); else { rt_crt_fail(RT_WEACCES); RT_RETI(-1); }"
        }
        "_fullpath" => "RT_RETP(rt_crt_fullpath((char *)RT_P(0), RT_S(1), (size_t)RT_A(2)));",
        "_wfullpath" => {
            "char *p = RT_P(1) ? rt_crt_w2u(RT_W(1)) : NULL; char *r = rt_crt_fullpath(NULL, p, SIZE_MAX); free(p); \
             if (!r) { RT_RET(0); return; } size_t need = rt_utf8_to_utf16_n(r, -1, NULL, 0); uint16_t *out = (uint16_t *)RT_P(0); \
             if (!out) out = (uint16_t *)malloc(need * 2); else if ((size_t)RT_A(2) < need) { free(r); rt_crt_fail(RT_WERANGE); RT_RET(0); return; } \
             if (out) rt_utf8_to_utf16_n(r, -1, out, need); free(r); RT_RETP(out);"
        }
        "_splitpath" => {
            "RtCrtSplitCaps caps = { SIZE_MAX, SIZE_MAX, SIZE_MAX, SIZE_MAX }; rt_crt_splitpath(RT_S(0), (char *)RT_P(1), (char *)RT_P(2), (char *)RT_P(3), (char *)RT_P(4), caps);"
        }
        "_splitpath_s" => {
            "RtCrtSplitCaps caps = { (size_t)RT_A(2), (size_t)RT_A(4), (size_t)RT_A(6), (size_t)RT_A(8) }; \
             RT_RETI(rt_crt_splitpath(RT_S(0), (char *)RT_P(1), (char *)RT_P(3), (char *)RT_P(5), (char *)RT_P(7), caps));"
        }
        "_wsplitpath" => {
            "RT_RETI(rt_crt_wsplitpath(RT_W(0), (uint16_t *)RT_P(1), SIZE_MAX, (uint16_t *)RT_P(2), SIZE_MAX, (uint16_t *)RT_P(3), SIZE_MAX, (uint16_t *)RT_P(4), SIZE_MAX));"
        }
        "_wsplitpath_s" => {
            "RT_RETI(rt_crt_wsplitpath(RT_W(0), (uint16_t *)RT_P(1), (size_t)RT_A(2), (uint16_t *)RT_P(3), (size_t)RT_A(4), (uint16_t *)RT_P(5), (size_t)RT_A(6), (uint16_t *)RT_P(7), (size_t)RT_A(8)));"
        }
        "_makepath" => "rt_crt_makepath((char *)RT_P(0), 260, RT_S(1), RT_S(2), RT_S(3), RT_S(4));",
        "_makepath_s" => {
            "RT_RETI(rt_crt_makepath((char *)RT_P(0), (size_t)RT_A(1), RT_S(2), RT_S(3), RT_S(4), RT_S(5)));"
        }
        "_wmakepath" => {
            "RT_RETI(rt_crt_wmakepath((uint16_t *)RT_P(0), 260, RT_W(1), RT_W(2), RT_W(3), RT_W(4)));"
        }
        "_wmakepath_s" => {
            "RT_RETI(rt_crt_wmakepath((uint16_t *)RT_P(0), (size_t)RT_A(1), RT_W(2), RT_W(3), RT_W(4), RT_W(5)));"
        }
        "_stat64i32" => "RT_RETI(rt_crt_stat(RT_S(0), (uint8_t *)RT_P(1), 0));",
        "_stat64" => "RT_RETI(rt_crt_stat(RT_S(0), (uint8_t *)RT_P(1), 1));",
        "_stat32" => "RT_RETI(rt_crt_stat(RT_S(0), (uint8_t *)RT_P(1), 2));",
        "_stat32i64" => "RT_RETI(rt_crt_stat(RT_S(0), (uint8_t *)RT_P(1), 3));",
        "_wstat64i32" => "RT_RETI(rt_crt_wstat(RT_W(0), (uint8_t *)RT_P(1), 0));",
        "_wstat64" => "RT_RETI(rt_crt_wstat(RT_W(0), (uint8_t *)RT_P(1), 1));",
        "_wstat32" => "RT_RETI(rt_crt_wstat(RT_W(0), (uint8_t *)RT_P(1), 2));",
        "_wstat32i64" => "RT_RETI(rt_crt_wstat(RT_W(0), (uint8_t *)RT_P(1), 3));",
        "_fstat64i32" => "RT_RETI(rt_crt_fstat(RT_I(0), (uint8_t *)RT_P(1), 0));",
        "_fstat64" => "RT_RETI(rt_crt_fstat(RT_I(0), (uint8_t *)RT_P(1), 1));",
        "_fstat32" => "RT_RETI(rt_crt_fstat(RT_I(0), (uint8_t *)RT_P(1), 2));",
        "_fstat32i64" => "RT_RETI(rt_crt_fstat(RT_I(0), (uint8_t *)RT_P(1), 3));",
        "_findfirst64i32" => "RT_RET(rt_crt_findfirst(RT_S(0), (uint8_t *)RT_P(1), 0, false));",
        "_findfirst64" => "RT_RET(rt_crt_findfirst(RT_S(0), (uint8_t *)RT_P(1), 1, false));",
        "_findfirst32" => "RT_RET(rt_crt_findfirst(RT_S(0), (uint8_t *)RT_P(1), 2, false));",
        "_findfirst32i64" => "RT_RET(rt_crt_findfirst(RT_S(0), (uint8_t *)RT_P(1), 3, false));",
        "_findnext64i32" => "RT_RETI(rt_crt_findnext(RT_A(0), (uint8_t *)RT_P(1), 0, false));",
        "_findnext64" => "RT_RETI(rt_crt_findnext(RT_A(0), (uint8_t *)RT_P(1), 1, false));",
        "_findnext32" => "RT_RETI(rt_crt_findnext(RT_A(0), (uint8_t *)RT_P(1), 2, false));",
        "_findnext32i64" => "RT_RETI(rt_crt_findnext(RT_A(0), (uint8_t *)RT_P(1), 3, false));",
        "_wfindfirst64i32" => "RT_RET(rt_crt_wfindfirst(RT_W(0), (uint8_t *)RT_P(1), 0));",
        "_wfindfirst64" => "RT_RET(rt_crt_wfindfirst(RT_W(0), (uint8_t *)RT_P(1), 1));",
        "_wfindfirst32" => "RT_RET(rt_crt_wfindfirst(RT_W(0), (uint8_t *)RT_P(1), 2));",
        "_wfindfirst32i64" => "RT_RET(rt_crt_wfindfirst(RT_W(0), (uint8_t *)RT_P(1), 3));",
        "_wfindnext64i32" => "RT_RETI(rt_crt_findnext(RT_A(0), (uint8_t *)RT_P(1), 0, true));",
        "_wfindnext64" => "RT_RETI(rt_crt_findnext(RT_A(0), (uint8_t *)RT_P(1), 1, true));",
        "_wfindnext32" => "RT_RETI(rt_crt_findnext(RT_A(0), (uint8_t *)RT_P(1), 2, true));",
        "_wfindnext32i64" => "RT_RETI(rt_crt_findnext(RT_A(0), (uint8_t *)RT_P(1), 3, true));",
        "_findclose" => "RT_RETI(rt_crt_findclose(RT_A(0)));",
        // ---------------- console ----------------
        "_getch" | "_getwch" => "RT_RET((uint32_t)rt_crt_getch(0));",
        "_getche" | "_getwche" => "RT_RET((uint32_t)rt_crt_getch(1));",
        "_kbhit" => "RT_RETI(rt_crt_kbhit());",
        "_ungetch" | "_ungetwch" => {
            "if (g_crt_conio_unget >= 0) { RT_RETI(-1); return; } g_crt_conio_unget = RT_I(0) & 0xFFFF; RT_RETI(g_crt_conio_unget);"
        }
        "_putch" => "int r = fputc(RT_I(0) & 0xFF, stdout); fflush(stdout); RT_RETI(r);",
        "_putwch" => {
            "bool ok = rt_crt_putwc_unit(1, (uint16_t)RT_A(0)); fflush(stdout); RT_RET(ok ? (uint16_t)RT_A(0) : 0xFFFF);"
        }
        "_cputs" => {
            "int r = RT_P(0) ? fputs(RT_S(0), stdout) : -1; fflush(stdout); RT_RETI(r < 0 ? -1 : 0);"
        }
        "_cputws" => {
            "bool ok = RT_P(0) && rt_crt_putws_n(1, RT_W(0), rt_crt_wcslen(RT_W(0))); fflush(stdout); RT_RETI(ok ? 0 : -1);"
        }
        "_cgets" => {
            "uint8_t *b = (uint8_t *)RT_P(0); if (!b) { RT_RET(0); return; } size_t max = b[0], n = 0; int ch; fflush(stdout); \
             while (n < max && (ch = fgetc(stdin)) != EOF && ch != '\\n') b[2 + n++] = (uint8_t)ch; b[1] = (uint8_t)n; b[2 + n] = 0; RT_RETP(b + 2);"
        }
        _ => return printf_body(name).map(Cow::Owned),
    };
    Some(Cow::Borrowed(body))
}

/// Bodies of the msvcp60.dll `std::string` and `_Lockit` members (`crt/msvcp60.c`). Members get
/// `this` in the first argument; constructors and the members that return `*this` return it in
/// rax, as MSVC does.
fn msvcp60_body(name: &str) -> Option<&'static str> {
    Some(match name {
        "str_ctor" => "RtVc6Str *s = RT_P(0); rt_vc6_tidy(s, false); RT_RETP(s);",
        "str_ctor_cstr" => {
            "RtVc6Str *s = RT_P(0); rt_vc6_tidy(s, false); rt_vc6_assign_ptr(s, RT_S(1), strlen(RT_S(1))); RT_RETP(s);"
        }
        "str_ctor_cstr_n" => {
            "RtVc6Str *s = RT_P(0); rt_vc6_tidy(s, false); rt_vc6_assign_ptr(s, RT_S(1), RT_A(2)); RT_RETP(s);"
        }
        "str_ctor_fill" => {
            "RtVc6Str *s = RT_P(0); rt_vc6_tidy(s, false); rt_vc6_assign_fill(s, RT_A(1), (char)RT_A(2)); RT_RETP(s);"
        }
        "str_ctor_copy" => {
            "RtVc6Str *s = RT_P(0); rt_vc6_tidy(s, false); rt_vc6_assign_sub(s, RT_P(1), 0, RT_VC6_NPOS); RT_RETP(s);"
        }
        "str_ctor_sub" => {
            "RtVc6Str *s = RT_P(0); rt_vc6_tidy(s, false); rt_vc6_assign_sub(s, RT_P(1), RT_A(2), RT_A(3)); RT_RETP(s);"
        }
        "str_dtor" => "rt_vc6_tidy(RT_P(0), true);",
        "str_assign" => "rt_vc6_assign_sub(RT_P(0), RT_P(1), 0, RT_VC6_NPOS); RT_RET(RT_A(0));",
        "str_assign_cstr" => {
            "rt_vc6_assign_ptr(RT_P(0), RT_S(1), strlen(RT_S(1))); RT_RET(RT_A(0));"
        }
        "str_append_cstr" => {
            "rt_vc6_append_ptr(RT_P(0), RT_S(1), strlen(RT_S(1))); RT_RET(RT_A(0));"
        }
        "str_append_char" => "rt_vc6_append_fill(RT_P(0), 1, (char)RT_A(1)); RT_RET(RT_A(0));",
        "str_at" => "RT_RETP(rt_vc6_at(RT_P(0), RT_A(1)));",
        "str_erase" => "rt_vc6_erase(RT_P(0), RT_A(1), RT_A(2)); RT_RET(RT_A(0));",
        "str_insert" => "rt_vc6_insert(RT_P(0), RT_A(1), RT_S(2), RT_A(3)); RT_RET(RT_A(0));",
        "str_find" => "RT_RET(rt_vc6_find(RT_P(0), RT_S(1), RT_A(2)));",
        "str_eq" => {
            "const RtVc6Str *r = RT_P(1); RT_RET(rt_vc6_compare(RT_P(0), rt_vc6_cstr(r), r->len) == 0);"
        }
        "str_ne" => {
            "const RtVc6Str *r = RT_P(1); RT_RET(rt_vc6_compare(RT_P(0), rt_vc6_cstr(r), r->len) != 0);"
        }
        "str_lt" => {
            "const RtVc6Str *r = RT_P(1); RT_RET(rt_vc6_compare(RT_P(0), rt_vc6_cstr(r), r->len) < 0);"
        }
        "str_eq_cstr" => "RT_RET(rt_vc6_compare(RT_P(0), RT_S(1), strlen(RT_S(1))) == 0);",
        "str_ne_cstr" => "RT_RET(rt_vc6_compare(RT_P(0), RT_S(1), strlen(RT_S(1))) != 0);",
        "lockit_ctor" => "rt_msvcp60_lock(true); RT_RET(RT_A(0));",
        "lockit_dtor" => "rt_msvcp60_lock(false);",
        _ => return None,
    })
}

fn ctype_mask(name: &str) -> Option<&'static str> {
    Some(match name {
        "isalpha" => "0x103",
        "isupper" => "0x1",
        "islower" => "0x2",
        "isdigit" => "0x4",
        "isxdigit" => "0x80",
        "isspace" => "0x8",
        "ispunct" => "0x10",
        "isalnum" => "0x107",
        "isprint" => "0x157",
        "isgraph" => "0x117",
        "iscntrl" => "0x20",
        _ => return None,
    })
}

fn ctype_mask_w(rest: &str) -> Option<&'static str> {
    Some(match rest {
        "alpha" => "0x103",
        "upper" => "0x1",
        "lower" => "0x2",
        "digit" => "0x4",
        "xdigit" => "0x80",
        "space" => "0x8",
        "punct" => "0x10",
        "alnum" => "0x107",
        "print" => "0x157",
        "graph" => "0x117",
        "cntrl" => "0x20",
        "blank" => "0x40",
        _ => return None,
    })
}

fn memcpy_s_body(name: &str) -> String {
    let unit = if name.starts_with('w') { 2 } else { 1 };
    let is_copy = name.contains("cpy");
    let zero = if is_copy { "memset(d, 0, cap);" } else { "" };
    format!(
        "uint8_t *d = (uint8_t *)RT_P(0); size_t cap = (size_t)RT_A(1) * {unit}, n = (size_t)RT_A(3) * {unit}; const void *s = RT_P(2); \
         if (n == 0) {{ RT_RETI(0); return; }} if (!d) {{ rt_crt_invalid_param(c, RT_WEINVAL); RT_RETI(RT_WEINVAL); return; }} \
         if (!s) {{ {zero} rt_crt_invalid_param(c, RT_WEINVAL); RT_RETI(RT_WEINVAL); return; }} \
         if (cap < n) {{ {zero} rt_crt_invalid_param(c, RT_WERANGE); RT_RETI(RT_WERANGE); return; }} memmove(d, s, n); RT_RETI(0);"
    )
}

fn wcs_case_s_body(name: &str) -> String {
    let f = if name == "_wcslwr_s" {
        "rt_crt_towlower"
    } else {
        "rt_crt_towupper"
    };
    format!(
        "uint16_t *s = (uint16_t *)RT_P(0); size_t n = (size_t)RT_A(1); size_t len = 0; if (s) while (len < n && s[len]) len++; \
         if (!s || !n || len == n) {{ if (s && n) s[0] = 0; rt_crt_invalid_param(c, RT_WEINVAL); RT_RETI(RT_WEINVAL); return; }} \
         for (uint16_t *p = s; *p; p++) *p = (uint16_t){f}(*p); RT_RETI(0);"
    )
}

fn cvt_s_body(fixed: bool) -> String {
    // _ecvt_s(buf, size, value, digits, dec*, sign*): value is FP argument 0 at position 2.
    format!(
        "char *b = (char *)RT_P(0); size_t n = (size_t)RT_A(1); if (!b || !n) {{ RT_RETI(RT_WEINVAL); return; }} \
         char tmp[400]; char *r = rt_crt_cvt(rt_crt_fd(c, 0, 2), (int)RT_MIXED(3, 2), (uint64_t)RT_MIXED(4, 3), (uint64_t)RT_MIXED(5, 4), {fixed}, tmp, sizeof(tmp)); \
         if (!r || strlen(r) + 1 > n) {{ b[0] = 0; RT_RETI(RT_WERANGE); return; }} memcpy(b, r, strlen(r) + 1); RT_RETI(0);"
    )
}

fn lfind_body(insert: bool) -> String {
    let tail = if insert {
        "if (!hit) { hit = base + n * w; memcpy(hit, key, w); wr32(RT_A(2), (uint32_t)(n + 1)); }"
    } else {
        ""
    };
    format!(
        "const uint8_t *key = RT_P(0); uint8_t *base = (uint8_t *)RT_P(1); size_t n = rd32(RT_A(2)), w = (size_t)RT_U(3); \
         RtCrtCmp k = {{ c, RT_A(4), 0, false }}; uint8_t *hit = NULL; \
         for (size_t i = 0; i < n; i++) if (rt_crt_cmp_call(&k, key, base + i * w) == 0) {{ hit = base + i * w; break; }} \
         {tail} RT_RETP(hit);"
    )
}

fn spawn_body(name: &str) -> String {
    let wide = name.starts_with("_w");
    let core = name.trim_start_matches("_w").trim_start_matches('_');
    let is_exec = core.starts_with("exec");
    let search = core.ends_with('p') || core.ends_with("pe");
    let has_env = core.ends_with('e');
    // _spawn*(mode, path, argv[, envp]) and _exec*(path, argv[, envp])
    let base = if is_exec { 0 } else { 1 };
    let mode = if is_exec { "2" } else { "RT_I(0)" };
    let (argv, env, path) = if wide {
        (
            format!("char **argv = rt_crt_copy_wargv(RT_A({}));", base + 1),
            if has_env {
                format!("char **envp = rt_crt_copy_wargv(RT_A({}));", base + 2)
            } else {
                "char **envp = NULL;".to_string()
            },
            format!("char *path = rt_crt_w2u(RT_W({base}));"),
        )
    } else {
        (
            format!("char **argv = rt_crt_copy_argv(RT_A({}));", base + 1),
            if has_env {
                format!("char **envp = rt_crt_copy_argv(RT_A({}));", base + 2)
            } else {
                "char **envp = NULL;".to_string()
            },
            format!("char *path = strdup(RT_S({base}));"),
        )
    };
    let free_strings = if wide {
        "for (size_t i = 0; argv && argv[i]; i++) free(argv[i]); for (size_t i = 0; envp && envp[i]; i++) free(envp[i]);"
    } else {
        ""
    };
    format!(
        "{path} {argv} {env} int64_t r = rt_crt_spawn({mode}, path, argv, envp, {search}); \
         {free_strings} free(argv); free(envp); free(path); RT_RET((uint64_t)r);"
    )
}

/// `_spawnl*` / `_execl*`: the arguments are a NULL-terminated list of strings in the
/// variable arguments, followed by the environment array in the `e` forms.
fn spawn_list_body(name: &str) -> String {
    let wide = name.starts_with("_w");
    let core = name.trim_start_matches("_w").trim_start_matches('_');
    let is_exec = core.starts_with("exec");
    let search = core.ends_with('p') || core.ends_with("pe");
    let has_env = core.ends_with('e');
    let base = if is_exec { 0 } else { 1 };
    let mode = if is_exec { "2" } else { "RT_I(0)" };
    let path = if wide {
        format!("char *path = rt_crt_w2u(RT_W({base}));")
    } else {
        format!("char *path = strdup(RT_S({base}));")
    };
    let env_out = if has_env { "&envp" } else { "NULL" };
    format!(
        "{path} char **envp = NULL; char **argv = rt_crt_va_argv(c, {first}, {wide}, {env_out});          int64_t r = rt_crt_spawn({mode}, path, argv, envp, {search});          rt_crt_free_strv(argv); rt_crt_free_strv(envp); free(path); RT_RET((uint64_t)r);",
        first = base + 1,
    )
}

fn strdate_body(name: &str) -> String {
    let date = name.ends_with("date");
    let fmt = if date {
        "\"%02d/%02d/%02d\", t.tm_mon + 1, t.tm_mday, t.tm_year % 100"
    } else {
        "\"%02d:%02d:%02d\", t.tm_hour, t.tm_min, t.tm_sec"
    };
    let store = if name.starts_with("_w") {
        "uint16_t *o = (uint16_t *)RT_P(0); for (int i = 0; i < 9; i++) o[i] = (uint8_t)s[i];"
    } else {
        "memcpy(RT_P(0), s, 9);"
    };
    format!(
        "time_t now = time(NULL); struct tm t; localtime_r(&now, &t); char s[16]; snprintf(s, sizeof(s), {fmt}); {store} RT_RET(RT_A(0));"
    )
}

fn wide_path1_body(name: &str) -> String {
    let f = match name {
        "_wmkdir" => "rt_crt_mkdir",
        "_wrmdir" => "rt_crt_rmdir",
        "_wchdir" => "rt_crt_chdir",
        _ => "rt_crt_unlink",
    };
    format!(
        "char *p = rt_crt_w2u(RT_W(0)); if (!p) {{ rt_crt_fail(RT_WEINVAL); RT_RETI(-1); return; }} RT_RETI({f}(p)); free(p);"
    )
}

fn wide_path_int_body(name: &str) -> String {
    let call = match name {
        "_waccess" => "rt_crt_access(p, RT_I(1))",
        "_waccess_s" => "(rt_crt_access(p, RT_I(1)) == 0 ? 0 : g_crt_errno)",
        _ => "rt_crt_chmod(p, RT_I(1))",
    };
    format!(
        "char *p = rt_crt_w2u(RT_W(0)); if (!p) {{ rt_crt_fail(RT_WEINVAL); RT_RETI(-1); return; }} RT_RETI({call}); free(p);"
    )
}

/// The printf/scanf family: (variadic first slot or va_list argument, sink, engine flags).
fn printf_body(name: &str) -> Option<String> {
    const MS: &str = "RT_PF_MSVCRT";
    const MSW: &str = "RT_PF_WIDE | RT_PF_LEGACY_WIDE | RT_PF_MSVCRT";
    let va = |first: usize| format!("RtVaSrc va = rt_crt_va_start(c, {first});");
    let valist = |idx: usize| format!("RtVaSrc va = rt_crt_va_list(RT_A({idx}));");
    let stdout = "rt_crt_stream_ptr(1)";
    Some(match name {
        // narrow printf to streams
        "printf" => format!(
            "{} RT_RETI(rt_crt_vfprintf(c, {stdout}, RT_P(0), {MS}, va));",
            va(1)
        ),
        "fprintf" => format!(
            "{} RT_RETI(rt_crt_vfprintf(c, RT_A(0), RT_P(1), {MS}, va));",
            va(2)
        ),
        "vprintf" => format!(
            "{} RT_RETI(rt_crt_vfprintf(c, {stdout}, RT_P(0), {MS}, va));",
            valist(1)
        ),
        "vfprintf" => format!(
            "{} RT_RETI(rt_crt_vfprintf(c, RT_A(0), RT_P(1), {MS}, va));",
            valist(2)
        ),
        "_printf_p" => format!(
            "{} RT_RETI(rt_crt_vfprintf(c, {stdout}, RT_P(0), {MS} | RT_PF_POSITIONAL, va));",
            va(1)
        ),
        "_fprintf_p" => format!(
            "{} RT_RETI(rt_crt_vfprintf(c, RT_A(0), RT_P(1), {MS} | RT_PF_POSITIONAL, va));",
            va(2)
        ),
        "_vfprintf_p" => format!(
            "{} RT_RETI(rt_crt_vfprintf(c, RT_A(0), RT_P(1), {MS} | RT_PF_POSITIONAL, va));",
            valist(2)
        ),
        "_cprintf" => format!(
            "{} int r = rt_crt_vfprintf(c, {stdout}, RT_P(0), {MS}, va); fflush(stdout); RT_RETI(r);",
            va(1)
        ),
        // narrow printf to strings
        "sprintf" => format!(
            "{} RT_RETI(rt_crt_vsnprintf(RT_P(0), (size_t)INT32_MAX, RT_P(1), {MS}, va, RT_SP_LEGACY));",
            va(2)
        ),
        "vsprintf" => format!(
            "{} RT_RETI(rt_crt_vsnprintf(RT_P(0), (size_t)INT32_MAX, RT_P(1), {MS}, va, RT_SP_LEGACY));",
            valist(2)
        ),
        "snprintf" => format!(
            "{} RT_RETI(rt_crt_vsnprintf(RT_P(0), (size_t)RT_A(1), RT_P(2), {MS}, va, RT_SP_STANDARD));",
            va(3)
        ),
        "vsnprintf" => format!(
            "{} RT_RETI(rt_crt_vsnprintf(RT_P(0), (size_t)RT_A(1), RT_P(2), {MS}, va, RT_SP_STANDARD));",
            valist(3)
        ),
        "_snprintf" => format!(
            "{} RT_RETI(rt_crt_vsnprintf(RT_P(0), (size_t)RT_A(1), RT_P(2), {MS}, va, RT_SP_LEGACY));",
            va(3)
        ),
        "_vsnprintf" => format!(
            "{} RT_RETI(rt_crt_vsnprintf(RT_P(0), (size_t)RT_A(1), RT_P(2), {MS}, va, RT_SP_LEGACY));",
            valist(3)
        ),
        "_scprintf" => format!(
            "{} RT_RETI(rt_crt_vsnprintf(NULL, 0, RT_P(0), {MS}, va, RT_SP_STANDARD));",
            va(1)
        ),
        "_vscprintf" => format!(
            "{} RT_RETI(rt_crt_vsnprintf(NULL, 0, RT_P(0), {MS}, va, RT_SP_STANDARD));",
            valist(1)
        ),
        "sprintf_s" => format!(
            "{} RT_RETI(rt_crt_vsprintf_s(c, RT_P(0), (size_t)RT_A(1), RT_P(2), {MS}, va));",
            va(3)
        ),
        "vsprintf_s" => format!(
            "{} RT_RETI(rt_crt_vsprintf_s(c, RT_P(0), (size_t)RT_A(1), RT_P(2), {MS}, va));",
            valist(3)
        ),
        "_sprintf_p" => format!(
            "{} RT_RETI(rt_crt_vsprintf_p(RT_P(0), (size_t)RT_A(1), RT_P(2), {MS}, va));",
            va(3)
        ),
        "_vsprintf_p" => format!(
            "{} RT_RETI(rt_crt_vsprintf_p(RT_P(0), (size_t)RT_A(1), RT_P(2), {MS}, va));",
            valist(3)
        ),
        "_snprintf_s" => format!(
            "{} RT_RETI(rt_crt_vsnprintf_s(c, RT_P(0), (size_t)RT_A(1), (size_t)RT_A(2), RT_P(3), {MS}, va));",
            va(4)
        ),
        "_vsnprintf_s" => format!(
            "{} RT_RETI(rt_crt_vsnprintf_s(c, RT_P(0), (size_t)RT_A(1), (size_t)RT_A(2), RT_P(3), {MS}, va));",
            valist(4)
        ),
        // wide printf
        "wprintf" => format!(
            "{} RT_RETI(rt_crt_vfprintf(c, {stdout}, RT_P(0), {MSW}, va));",
            va(1)
        ),
        "fwprintf" => format!(
            "{} RT_RETI(rt_crt_vfprintf(c, RT_A(0), RT_P(1), {MSW}, va));",
            va(2)
        ),
        "vwprintf" => format!(
            "{} RT_RETI(rt_crt_vfprintf(c, {stdout}, RT_P(0), {MSW}, va));",
            valist(1)
        ),
        "vfwprintf" => format!(
            "{} RT_RETI(rt_crt_vfprintf(c, RT_A(0), RT_P(1), {MSW}, va));",
            valist(2)
        ),
        "_cwprintf" => format!(
            "{} int r = rt_crt_vfprintf(c, {stdout}, RT_P(0), {MSW}, va); fflush(stdout); RT_RETI(r);",
            va(1)
        ),
        // msvcrt.dll's swprintf/vswprintf are the old forms without a count.
        "swprintf" => format!(
            "{} RT_RETI(rt_crt_vsnprintf(RT_P(0), (size_t)INT32_MAX, RT_P(1), {MSW}, va, RT_SP_LEGACY));",
            va(2)
        ),
        "vswprintf" => format!(
            "{} RT_RETI(rt_crt_vsnprintf(RT_P(0), (size_t)INT32_MAX, RT_P(1), {MSW}, va, RT_SP_LEGACY));",
            valist(2)
        ),
        "_snwprintf" => format!(
            "{} RT_RETI(rt_crt_vsnprintf(RT_P(0), (size_t)RT_A(1), RT_P(2), {MSW}, va, RT_SP_LEGACY));",
            va(3)
        ),
        "_vsnwprintf" => format!(
            "{} RT_RETI(rt_crt_vsnprintf(RT_P(0), (size_t)RT_A(1), RT_P(2), {MSW}, va, RT_SP_LEGACY));",
            valist(3)
        ),
        "_scwprintf" => format!(
            "{} RT_RETI(rt_crt_vsnprintf(NULL, 0, RT_P(0), {MSW}, va, RT_SP_STANDARD));",
            va(1)
        ),
        "_vscwprintf" => format!(
            "{} RT_RETI(rt_crt_vsnprintf(NULL, 0, RT_P(0), {MSW}, va, RT_SP_STANDARD));",
            valist(1)
        ),
        "swprintf_s" => format!(
            "{} RT_RETI(rt_crt_vsprintf_s(c, RT_P(0), (size_t)RT_A(1), RT_P(2), {MSW}, va));",
            va(3)
        ),
        "vswprintf_s" => format!(
            "{} RT_RETI(rt_crt_vsprintf_s(c, RT_P(0), (size_t)RT_A(1), RT_P(2), {MSW}, va));",
            valist(3)
        ),
        "_snwprintf_s" => format!(
            "{} RT_RETI(rt_crt_vsnprintf_s(c, RT_P(0), (size_t)RT_A(1), (size_t)RT_A(2), RT_P(3), {MSW}, va));",
            va(4)
        ),
        "_vsnwprintf_s" => format!(
            "{} RT_RETI(rt_crt_vsnprintf_s(c, RT_P(0), (size_t)RT_A(1), (size_t)RT_A(2), RT_P(3), {MSW}, va));",
            valist(4)
        ),
        // UCRT: (options, stream, format, locale, va_list)
        "__stdio_common_vfprintf" => {
            "RT_RETI(rt_crt_vfprintf(c, RT_A(1), RT_P(2), rt_crt_ucrt_pflags(RT_A(0), false), rt_crt_va_list(RT_A(4))));".into()
        }
        "__stdio_common_vfprintf_p" => {
            "RT_RETI(rt_crt_vfprintf(c, RT_A(1), RT_P(2), rt_crt_ucrt_pflags(RT_A(0), false) | RT_PF_POSITIONAL, rt_crt_va_list(RT_A(4))));".into()
        }
        "__stdio_common_vfwprintf" => {
            "RT_RETI(rt_crt_vfprintf(c, RT_A(1), RT_P(2), rt_crt_ucrt_pflags(RT_A(0), true), rt_crt_va_list(RT_A(4))));".into()
        }
        "__stdio_common_vfwprintf_p" => {
            "RT_RETI(rt_crt_vfprintf(c, RT_A(1), RT_P(2), rt_crt_ucrt_pflags(RT_A(0), true) | RT_PF_POSITIONAL, rt_crt_va_list(RT_A(4))));".into()
        }
        // UCRT: (options, buffer, count, format, locale, va_list)
        "__stdio_common_vsprintf" | "__stdio_common_vswprintf" => {
            let wide = name.contains("vsw");
            format!(
                "uint64_t o = RT_A(0); int rule = (o & 2) ? RT_SP_STANDARD : (o & 1) ? RT_SP_LEGACY : RT_SP_PLAIN; \
                 RT_RETI(rt_crt_vsnprintf(RT_P(1), (size_t)RT_A(2), RT_P(3), rt_crt_ucrt_pflags(o, {wide}), rt_crt_va_list(RT_A(5)), rule));"
            )
        }
        "__stdio_common_vsprintf_s" | "__stdio_common_vswprintf_s" => {
            let wide = name.contains("vsw");
            format!(
                "RT_RETI(rt_crt_vsprintf_s(c, RT_P(1), (size_t)RT_A(2), RT_P(3), rt_crt_ucrt_pflags(RT_A(0), {wide}), rt_crt_va_list(RT_A(5))));"
            )
        }
        "__stdio_common_vsprintf_p" | "__stdio_common_vswprintf_p" => {
            let wide = name.contains("vsw");
            format!(
                "RT_RETI(rt_crt_vsprintf_p(RT_P(1), (size_t)RT_A(2), RT_P(3), rt_crt_ucrt_pflags(RT_A(0), {wide}), rt_crt_va_list(RT_A(5))));"
            )
        }
        // UCRT: (options, buffer, count, max_count, format, locale, va_list)
        "__stdio_common_vsnprintf_s" | "__stdio_common_vsnwprintf_s" => {
            let wide = name.contains("vsnw");
            format!(
                "RT_RETI(rt_crt_vsnprintf_s(c, RT_P(1), (size_t)RT_A(2), (size_t)RT_A(3), RT_P(4), rt_crt_ucrt_pflags(RT_A(0), {wide}), rt_crt_va_list(RT_A(6))));"
            )
        }
        // scanf
        "scanf" => format!(
            "{} RT_RETI(rt_crt_fscanf(rt_crt_stream_ptr(0), RT_P(0), 0, va));",
            va(1)
        ),
        "scanf_s" => format!(
            "{} RT_RETI(rt_crt_fscanf(rt_crt_stream_ptr(0), RT_P(0), RT_SF_SECURE, va));",
            va(1)
        ),
        "fscanf" => format!("{} RT_RETI(rt_crt_fscanf(RT_A(0), RT_P(1), 0, va));", va(2)),
        "fscanf_s" => format!(
            "{} RT_RETI(rt_crt_fscanf(RT_A(0), RT_P(1), RT_SF_SECURE, va));",
            va(2)
        ),
        "sscanf" => format!(
            "{} RT_RETI(rt_crt_sscanf(RT_P(0), SIZE_MAX, false, RT_P(1), 0, va));",
            va(2)
        ),
        "sscanf_s" => format!(
            "{} RT_RETI(rt_crt_sscanf(RT_P(0), SIZE_MAX, false, RT_P(1), RT_SF_SECURE, va));",
            va(2)
        ),
        "_snscanf" => format!(
            "{} RT_RETI(rt_crt_sscanf(RT_P(0), (size_t)RT_A(1), false, RT_P(2), 0, va));",
            va(3)
        ),
        "_snscanf_s" => format!(
            "{} RT_RETI(rt_crt_sscanf(RT_P(0), (size_t)RT_A(1), false, RT_P(2), RT_SF_SECURE, va));",
            va(3)
        ),
        "vscanf" => format!(
            "{} RT_RETI(rt_crt_fscanf(rt_crt_stream_ptr(0), RT_P(0), 0, va));",
            valist(1)
        ),
        "vfscanf" => format!(
            "{} RT_RETI(rt_crt_fscanf(RT_A(0), RT_P(1), 0, va));",
            valist(2)
        ),
        "vsscanf" => format!(
            "{} RT_RETI(rt_crt_sscanf(RT_P(0), SIZE_MAX, false, RT_P(1), 0, va));",
            valist(2)
        ),
        "wscanf" => format!(
            "{} RT_RETI(rt_crt_fscanf(rt_crt_stream_ptr(0), RT_P(0), RT_SF_WIDE | RT_SF_LEGACY_WIDE, va));",
            va(1)
        ),
        "wscanf_s" => format!(
            "{} RT_RETI(rt_crt_fscanf(rt_crt_stream_ptr(0), RT_P(0), RT_SF_WIDE | RT_SF_LEGACY_WIDE | RT_SF_SECURE, va));",
            va(1)
        ),
        "fwscanf" => format!(
            "{} RT_RETI(rt_crt_fscanf(RT_A(0), RT_P(1), RT_SF_WIDE | RT_SF_LEGACY_WIDE, va));",
            va(2)
        ),
        "fwscanf_s" => format!(
            "{} RT_RETI(rt_crt_fscanf(RT_A(0), RT_P(1), RT_SF_WIDE | RT_SF_LEGACY_WIDE | RT_SF_SECURE, va));",
            va(2)
        ),
        "swscanf" => format!(
            "{} RT_RETI(rt_crt_sscanf(RT_P(0), SIZE_MAX, true, RT_P(1), RT_SF_WIDE | RT_SF_LEGACY_WIDE, va));",
            va(2)
        ),
        "swscanf_s" => format!(
            "{} RT_RETI(rt_crt_sscanf(RT_P(0), SIZE_MAX, true, RT_P(1), RT_SF_WIDE | RT_SF_LEGACY_WIDE | RT_SF_SECURE, va));",
            va(2)
        ),
        "vswscanf" => format!(
            "{} RT_RETI(rt_crt_sscanf(RT_P(0), SIZE_MAX, true, RT_P(1), RT_SF_WIDE | RT_SF_LEGACY_WIDE, va));",
            valist(2)
        ),
        "vfwscanf" => format!(
            "{} RT_RETI(rt_crt_fscanf(RT_A(0), RT_P(1), RT_SF_WIDE | RT_SF_LEGACY_WIDE, va));",
            valist(2)
        ),
        // UCRT scanf: (options, stream, format, locale, va_list) and (options, buffer, count, format, locale, va_list)
        "__stdio_common_vfscanf" => {
            "RT_RETI(rt_crt_fscanf(RT_A(1), RT_P(2), rt_crt_ucrt_sflags(RT_A(0), false), rt_crt_va_list(RT_A(4))));".into()
        }
        "__stdio_common_vfwscanf" => {
            "RT_RETI(rt_crt_fscanf(RT_A(1), RT_P(2), rt_crt_ucrt_sflags(RT_A(0), true), rt_crt_va_list(RT_A(4))));".into()
        }
        "__stdio_common_vsscanf" => {
            "RT_RETI(rt_crt_sscanf(RT_P(1), (size_t)RT_A(2), false, RT_P(3), rt_crt_ucrt_sflags(RT_A(0), false), rt_crt_va_list(RT_A(5))));".into()
        }
        "__stdio_common_vswscanf" => {
            "RT_RETI(rt_crt_sscanf(RT_P(1), (size_t)RT_A(2), true, RT_P(3), rt_crt_ucrt_sflags(RT_A(0), true), rt_crt_va_list(RT_A(5))));".into()
        }
        _ => return None,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn every_catalog_symbol_has_a_body() {
        let mut missing = Vec::new();
        for (export, sym, _) in rosettost_ir::crt_entries() {
            if sym.starts_with(CRT_DATA_PREFIX) {
                let name = sym.strip_prefix(CRT_DATA_PREFIX).unwrap();
                if data_address(name).is_none() {
                    missing.push(format!("{export} (data)"));
                }
                continue;
            }
            if crt_body(sym).is_none() {
                missing.push(format!("{export} -> {sym}"));
            }
        }
        assert!(
            missing.is_empty(),
            "CRT exports without a lowering body: {missing:?}"
        );
    }

    /// A module importing every CRT export, with a lifted function that calls setjmp.
    fn module_with_every_crt_import(
        arch: rosettost_pe::Architecture,
    ) -> rosettost_ir::TranslatedModule {
        use rosettost_ir::{CompatibilityReport, LiftedFunction, ResolvedImport};
        use rosettost_pe::Subsystem;
        let mut iat_lowerings = std::collections::BTreeMap::new();
        let mut rva = 0x3000u32;
        for (export, sym, desc) in rosettost_ir::crt_entries() {
            iat_lowerings.insert(
                rva,
                ResolvedImport {
                    dll: "msvcrt.dll".to_string(),
                    symbol: export.to_string(),
                    lowering_symbol: sym.to_string(),
                    is_stub: false,
                    macos_equivalent: desc.to_string(),
                },
            );
            rva += 8;
        }
        let required_features = [
            Feature::Crt,
            Feature::FileIo,
            Feature::StdIoHandles,
            Feature::ProcessEnv,
            Feature::Locale,
            Feature::Threading,
            // Threading implies the kernel objects and their locks in a real conversion.
            Feature::SyncPrimitives,
        ]
        .into_iter()
        .collect();
        let setjmp_fn = LiftedFunction {
            rva: 0x1000,
            name: "fn_1000".to_string(),
            body_statements: vec![
                "volatile RtSjFrame _sjf __attribute__((cleanup(rt_sj_frame_end))) = { 0 };"
                    .to_string(),
                "{ jmp_buf *_jb = rt_sj_prepare(c, &_sjf); if (_setjmp(*_jb)) {} }".to_string(),
                "return;".to_string(),
            ],
            label_rvas: vec![0x1000],
            resume_points: Vec::new(),
            resumable: false,
        };
        TranslatedModule {
            app_name: "crt_fixture".to_string(),
            architecture: arch,
            subsystem: Subsystem::Console,
            image_base: 0x1_4000_0000,
            entry_point_rva: 0x1000,
            virtual_image: vec![0; 16],
            relocations: Vec::new(),
            loaded_modules: Vec::new(),
            functions: vec![setjmp_fn],
            iat_lowerings,
            iat_patches: Default::default(),
            dynamic_lowerings: Vec::new(),
            required_features,
            resumable: false,
            report: CompatibilityReport {
                architecture: arch,
                architecture_supported: true,
                subsystem: Subsystem::Console,
                is_dll: false,
                is_dotnet: false,
                packer: None,
                packed_module: None,
                is_go: false,
                go_module: None,
                go_without_table: false,
                go_without_table_module: None,
                relocs_stripped: false,
                relocs_stripped_unsupported: false,
                has_tls: false,
                has_delay_imports: false,
                entry_point_executable: true,
                entry_point_rva: 0x1000,
                total_imports: 0,
                supported_imports: 0,
                unsupported_imports: Vec::new(),
                supported_details: Vec::new(),
                required_features: Default::default(),
                companion_dlls: Vec::new(),
                warnings: Vec::new(),
            },
        }
    }

    /// Every CRT lowering and the CRT glue compile for both 64-bit guest architectures.
    #[test]
    fn every_crt_lowering_compiles() {
        use std::io::Write as _;
        use std::process::{Command, Stdio};
        for arch in [
            rosettost_pe::Architecture::X64,
            rosettost_pe::Architecture::Arm64,
        ] {
            let src = crate::emit_c_source(&module_with_every_crt_import(arch));
            let mut clang = Command::new("clang")
                .args([
                    "-fsyntax-only",
                    "-Wall",
                    "-Werror",
                    "-Wno-unused-function",
                    "-Wno-unused-variable",
                    "-Wno-unused-but-set-variable",
                    "-Werror=implicit-function-declaration",
                    "-Werror=incompatible-pointer-types",
                    "-Werror=int-conversion",
                ])
                .args(crate::syntax_check_args(&module_with_every_crt_import(
                    arch,
                )))
                .arg("-")
                .stdin(Stdio::piped())
                .stderr(Stdio::piped())
                .spawn()
                .expect("clang is required to build Rosettost output");
            clang
                .stdin
                .take()
                .unwrap()
                .write_all(src.as_bytes())
                .unwrap();
            let out = clang.wait_with_output().unwrap();
            assert!(
                out.status.success(),
                "{arch:?} CRT runtime does not compile:\n{}",
                String::from_utf8_lossy(&out.stderr)
            );
        }
    }
}
