//! How 32-bit x86 guests call the shared native lowerings.
//!
//! Every lowering is written once, for the Win64 argument layout, and takes host pointers. An x86
//! guest passes its arguments on the stack in 4-byte slots and its pointers are 32-bit addresses
//! in the guest arena. `rosettost-codegen` generates one adapter per lowering from the signature
//! below: it reads the stack slots, turns guest pointers into host pointers after checking that
//! the whole range the lowering may touch lies inside the arena, converts structures whose x86
//! layout differs, calls the lowering, converts the results back and pops its arguments.
//!
//! # Signature syntax
//!
//! `[prefix:]arg,arg,...>ret`. The prefix `c:` marks a cdecl function (the caller pops), and
//! `*:` a lowering shared by stdcall imports with different argument counts, which leaves its
//! arguments for the call site to pop. Lowerings named `rt_api_crt_*` are cdecl without a prefix.
//! `!:` marks a stdcall adapter written by hand in the GUI glue (`gui/x86.c` in
//! rosettost-codegen, as `RT_X86_GUI_ADAPTER`): its signature documents the stack arguments it
//! pops, and the code generator emits nothing for it.
//!
//! The GUI signatures live in `x86_gui_sigs.in`, the others in `x86_sigs.in`.
//!
//! Argument kinds, each one 4-byte stack slot unless noted:
//!
//! | Kind | Meaning |
//! |---|---|
//! | `u` / `i` | 32-bit value, zero- / sign-extended |
//! | `h` | handle: sign-extended, so `INVALID_HANDLE_VALUE` and the pseudo-handles keep their meaning |
//! | `hp` | handle that is a pointer to a native object (find handles): translated like a pointer |
//! | `q` / `d` / `f` | 64-bit integer (2 slots), double (2 slots), float |
//! | `cb` | guest code address (callback), passed unchanged |
//! | `va` | guest `va_list`, passed unchanged (the CRT formatter reads it as guest memory) |
//! | `a` | guest pointer to memory of no fixed size (freed blocks, SIDs): only its start is checked |
//! | `p<N>` | pointer to `N` bytes |
//! | `b<k>` / `b<k>x<U>` | pointer to `arg k` bytes / `arg k * U` bytes |
//! | `r<k>` / `r<k>x<U>` | pointer to the number of bytes (or units) in the DWORD `arg k` points to |
//! | `b{expr}` | pointer to `expr` bytes, a C expression over the raw slots `a[i]` |
//! | `s` / `w` | NUL-terminated narrow / UTF-16 string |
//! | `sl<k>` / `wl<k>` | string of `arg k` units, or NUL-terminated when `arg k` is negative |
//! | `so` / `wo` | string or integer atom (below 0x10000), as resource and procedure names |
//! | `ph` / `pz` / `pp` | in-out `HANDLE*` / `SIZE_T*` / `void*` slot: 4 bytes in the guest, 8 natively |
//! | `po` | output-only `void*` slot: its old contents are not read |
//! | `ha<k>` | array of `arg k` handles |
//! | `av` / `awv` | NULL-terminated array of narrow / wide string pointers (argv, envp) |
//! | `sa` | `SECURITY_ATTRIBUTES*` |
//! | `ov` | `OVERLAPPED*` |
//! | `m` | `HMODULE` |
//! | `t:<name>` | structure with a converter pair `rt_x86_cv_<name>_in` / `_out` |
//! | `mw` / `ml` | a window message's wParam and lParam: `ml` follows `mw`, which follows the message number, which follows the window; pointers in them are translated and structures converted by the GUI glue's message thunks |
//! | `...` | variable arguments, read from the guest stack by the lowering |
//!
//! Return kinds: `v` (void), `u`, `i`, `h`, `hp`, `q` (`EDX:EAX`), `d` and `f` (pushed on the
//! x87 stack), `p` (pointer: host pointers into the arena become guest addresses), `m`, `Rs` /
//! `Rw` (pointer to a static string, copied into a per-thread guest buffer) and `R<N>` (pointer
//! to an `N`-byte static structure, copied likewise).

use crate::ApiSpec;

/// One argument of an x86 signature.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum X86Arg {
    U32,
    I32,
    Handle,
    PtrHandle,
    U64,
    F64,
    F32,
    Callback,
    VaList,
    Addr,
    Fixed(u32),
    SizedBy(usize, u32),
    SizedByRef(usize, u32),
    SizedExpr(String),
    Str(u32),
    StrLen(u32, usize),
    StrOrAtom(u32),
    OutHandle,
    OutSize,
    OutPtr,
    OutOnlyPtr,
    HandleArray(usize),
    Argv(u32),
    SecAttrs,
    Overlapped,
    Module,
    Struct(String),
    MsgWParam,
    MsgLParam,
    Varargs,
}

impl X86Arg {
    /// Bytes the argument takes on the guest stack.
    pub fn slot_bytes(&self) -> u32 {
        match self {
            X86Arg::U64 | X86Arg::F64 => 8,
            X86Arg::Varargs => 0,
            _ => 4,
        }
    }
}

/// How the adapter returns the lowering's result.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum X86Ret {
    Void,
    U32,
    I32,
    Handle,
    PtrHandle,
    U64,
    F64,
    F32,
    Ptr,
    Module,
    StaticStr(u32),
    StaticBuf(u32),
}

/// Calling convention of the adapter.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum X86Conv {
    /// The adapter pops its arguments.
    Stdcall,
    /// The caller pops (C runtime functions).
    Cdecl,
    /// A stdcall stand-in shared by imports with different argument counts: the call site pops.
    CallerPops,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct X86Sig {
    pub conv: X86Conv,
    /// The adapter is written by hand in the GUI glue (`!:`).
    pub glue: bool,
    pub args: Vec<X86Arg>,
    pub ret: X86Ret,
}

impl X86Sig {
    /// Bytes of fixed arguments on the guest stack.
    pub fn arg_bytes(&self) -> u32 {
        self.args.iter().map(X86Arg::slot_bytes).sum()
    }
    /// Bytes the adapter pops before returning.
    pub fn pop_bytes(&self) -> u32 {
        if self.conv == X86Conv::Stdcall {
            self.arg_bytes()
        } else {
            0
        }
    }
}

fn parse_arg(tok: &str) -> Result<X86Arg, String> {
    let num = |s: &str| {
        s.parse::<u32>()
            .map_err(|_| format!("bad number in `{tok}`"))
    };
    let idx = |s: &str| {
        s.parse::<usize>()
            .map_err(|_| format!("bad index in `{tok}`"))
    };
    // `b<k>` and `r<k>` take an optional `x<U>` unit multiplier.
    let sized = |rest: &str| -> Result<(usize, u32), String> {
        match rest.split_once('x') {
            Some((k, u)) => Ok((idx(k)?, num(u)?)),
            None => Ok((idx(rest)?, 1)),
        }
    };
    Ok(match tok {
        "u" => X86Arg::U32,
        "i" => X86Arg::I32,
        "h" => X86Arg::Handle,
        "hp" => X86Arg::PtrHandle,
        "q" => X86Arg::U64,
        "d" => X86Arg::F64,
        "f" => X86Arg::F32,
        "cb" => X86Arg::Callback,
        "va" => X86Arg::VaList,
        "a" => X86Arg::Addr,
        "s" => X86Arg::Str(1),
        "w" => X86Arg::Str(2),
        "so" => X86Arg::StrOrAtom(1),
        "wo" => X86Arg::StrOrAtom(2),
        "ph" => X86Arg::OutHandle,
        "pz" => X86Arg::OutSize,
        "pp" => X86Arg::OutPtr,
        "po" => X86Arg::OutOnlyPtr,
        "av" => X86Arg::Argv(1),
        "awv" => X86Arg::Argv(2),
        "sa" => X86Arg::SecAttrs,
        "ov" => X86Arg::Overlapped,
        "m" => X86Arg::Module,
        "mw" => X86Arg::MsgWParam,
        "ml" => X86Arg::MsgLParam,
        "..." => X86Arg::Varargs,
        _ => {
            if let Some(name) = tok.strip_prefix("t:") {
                X86Arg::Struct(name.to_string())
            } else if let Some(expr) = tok.strip_prefix("b{").and_then(|t| t.strip_suffix('}')) {
                X86Arg::SizedExpr(expr.to_string())
            } else if let Some(k) = tok.strip_prefix("sl") {
                X86Arg::StrLen(1, idx(k)?)
            } else if let Some(k) = tok.strip_prefix("wl") {
                X86Arg::StrLen(2, idx(k)?)
            } else if let Some(k) = tok.strip_prefix("ha") {
                X86Arg::HandleArray(idx(k)?)
            } else if let Some(rest) = tok.strip_prefix('b') {
                let (k, u) = sized(rest)?;
                X86Arg::SizedBy(k, u)
            } else if let Some(rest) = tok.strip_prefix('r') {
                let (k, u) = sized(rest)?;
                X86Arg::SizedByRef(k, u)
            } else if let Some(n) = tok.strip_prefix('p') {
                X86Arg::Fixed(num(n)?)
            } else {
                return Err(format!("unknown argument kind `{tok}`"));
            }
        }
    })
}

fn parse_ret(tok: &str) -> Result<X86Ret, String> {
    Ok(match tok {
        "v" => X86Ret::Void,
        "u" => X86Ret::U32,
        "i" => X86Ret::I32,
        "h" => X86Ret::Handle,
        "hp" => X86Ret::PtrHandle,
        "q" => X86Ret::U64,
        "d" => X86Ret::F64,
        "f" => X86Ret::F32,
        "p" => X86Ret::Ptr,
        "m" => X86Ret::Module,
        "Rs" => X86Ret::StaticStr(1),
        "Rw" => X86Ret::StaticStr(2),
        _ => match tok.strip_prefix('R').map(str::parse::<u32>) {
            Some(Ok(n)) => X86Ret::StaticBuf(n),
            _ => return Err(format!("unknown return kind `{tok}`")),
        },
    })
}

/// Parses a signature string (see the module docs). `sym` decides the default convention.
pub fn parse_x86_sig(sym: &str, text: &str) -> Result<X86Sig, String> {
    let glue = text.starts_with("!:");
    let (conv, body) = if let Some(b) = text.strip_prefix("c:") {
        (X86Conv::Cdecl, b)
    } else if let Some(b) = text.strip_prefix("!:") {
        (X86Conv::Stdcall, b)
    } else if let Some(b) = text.strip_prefix("*:") {
        (X86Conv::CallerPops, b)
    } else if sym.starts_with("rt_api_crt_") {
        (X86Conv::Cdecl, text)
    } else {
        (X86Conv::Stdcall, text)
    };
    let (args, ret) = body
        .rsplit_once('>')
        .ok_or_else(|| format!("`{text}` has no `>`"))?;
    let mut parsed = Vec::new();
    // Split on commas outside `{...}` size expressions.
    let mut depth = 0;
    let mut start = 0;
    let bytes = args.as_bytes();
    for (i, &b) in bytes.iter().enumerate() {
        match b {
            b'{' => depth += 1,
            b'}' => depth -= 1,
            b',' if depth == 0 => {
                parsed.push(parse_arg(&args[start..i])?);
                start = i + 1;
            }
            _ => {}
        }
    }
    if !args.is_empty() {
        parsed.push(parse_arg(&args[start..])?);
    }
    if let Some(pos) = parsed.iter().position(|a| *a == X86Arg::Varargs)
        && pos + 1 != parsed.len()
    {
        return Err(format!("`...` must come last in `{text}`"));
    }
    for (own, a) in parsed.iter().enumerate() {
        let k = match a {
            X86Arg::SizedBy(k, _)
            | X86Arg::SizedByRef(k, _)
            | X86Arg::StrLen(_, k)
            | X86Arg::HandleArray(k) => Some(*k),
            _ => None,
        };
        if k.is_some_and(|k| k >= parsed.len()) {
            return Err(format!("argument index out of range in `{text}`"));
        }
        // The count of a buffer or string is another argument, never the pointer itself.
        if k == Some(own) {
            return Err(format!("argument {own} is its own size in `{text}`"));
        }
    }
    // `ml` needs `mw`, the message and the window right before it.
    for (k, a) in parsed.iter().enumerate() {
        let ok = match a {
            X86Arg::MsgLParam => k >= 3 && parsed[k - 1] == X86Arg::MsgWParam,
            X86Arg::MsgWParam => parsed.get(k + 1) == Some(&X86Arg::MsgLParam),
            _ => true,
        };
        if !ok {
            return Err(format!(
                "`mw` must come right before `ml`, after the window and the message, in `{text}`"
            ));
        }
    }
    let ret = parse_ret(ret)?;
    Ok(X86Sig {
        glue,
        conv,
        args: parsed,
        ret,
    })
}

/// The signature of `sym`, when x86 guests can call it.
pub fn x86_signature(sym: &str) -> Option<X86Sig> {
    let text = x86_sig_text(sym)?;
    Some(parse_x86_sig(sym, text).unwrap_or_else(|e| panic!("x86 signature of {sym}: {e}")))
}

/// Lowerings whose x86 adapter is written by hand in `rosettost-codegen` (x86_bridge.rs),
/// because they manage guest memory, guest threads or data with pointer-sized fields.
pub const X86_CUSTOM_ADAPTERS: &[&str] = &[
    "rt_api_virtual_alloc",
    "rt_api_virtual_alloc_ex",
    "rt_api_virtual_free",
    "rt_api_virtual_protect",
    "rt_api_virtual_query",
    "rt_api_get_overlapped_result",
    "rt_api_get_command_line_a",
    "rt_api_get_command_line_w",
    "rt_api_get_system_info",
    "rt_api_get_native_system_info",
    "rt_api_get_startup_info_a",
    "rt_api_get_startup_info_w",
    "rt_api_reg_create_key_ex_a",
    "rt_api_reg_create_key_ex_w",
    "rt_api_reg_open_key_ex_a",
    "rt_api_reg_open_key_ex_w",
    "rt_api_init_slist_head",
    "rt_api_format_message_a",
    "rt_api_format_message_w",
    "rt_api_get_module_handle_ex_w",
    "rt_api_is_processor_feature_present",
    "rt_api_crt___getmainargs",
    "rt_api_crt___wgetmainargs",
    "rt_api_crt___p___argc",
    "rt_api_crt___p___argv",
    "rt_api_crt___p___wargv",
    "rt_api_crt___p__environ",
    "rt_api_crt___p__wenviron",
    "rt_api_crt___p___initenv",
    "rt_api_crt___p___winitenv",
    "rt_api_crt___p__acmdln",
    "rt_api_crt___p__wcmdln",
    "rt_api_crt___p__pgmptr",
    "rt_api_crt___p__wpgmptr",
    "rt_api_crt__initterm",
    "rt_api_crt__initterm_e",
    "rt_api_crt___dllonexit",
    "rt_api_crt_setjmp",
    "rt_api_crt__initialize_onexit_table",
    "rt_api_crt__register_onexit_function",
    "rt_api_crt__execute_onexit_table",
    "rt_api_crt___p__pctype",
    "rt_api_crt___p__pwctype",
    "rt_api_crt___p__tzname",
    "rt_api_crt___tzname",
    "rt_api_crt___sys_errlist",
    "rt_api_crt__get_pgmptr",
    "rt_api_crt__get_wpgmptr",
    "rt_api_crt__get_environ",
    "rt_api_crt__get_wenviron",
    "rt_api_crt__get_initial_narrow_environment",
    "rt_api_crt__get_initial_wide_environment",
    "rt_api_crt_localeconv",
    "rt_api_crt__ftol",
    "rt_api_crt__ftol2",
    "rt_api_crt__ftol2_sse",
    "rt_api_crt__except_handler3",
    "rt_api_crt__except_handler4_common",
    "rt_api_crt__global_unwind2",
    "rt_api_crt__local_unwind2",
    "rt_api_crt__local_unwind4",
    "rt_api_crt___current_exception",
    "rt_api_crt_longjmp",
    "rt_api_crt___current_exception_context",
    "rt_api_crt___uncaught_exception",
    "rt_api_crt___uncaught_exceptions",
    "rt_api_crt_type_info_dtor",
    // The exception APIs, on the x86 SEH runtime (eh/seh_x86.c in codegen).
    "rt_api_eh_raise_exception",
    "rt_api_eh_rtl_raise_exception",
    "rt_api_eh_unwind",
    "rt_api_eh_capture_context",
    "rt_api_eh_restore_context",
    "rt_api_eh_debug_break",
    "rt_api_eh_pc_to_file_header",
    "rt_api_eh_capture_stack_back_trace",
    "rt_api_eh_set_unhandled_filter",
    "rt_api_eh_unhandled_filter",
    "rt_api_eh_add_veh",
    "rt_api_eh_add_vch",
    "rt_api_eh_remove_veh",
    "rt_api_eh_remove_vch",
];

/// True when an x86 guest can call the lowering `sym`.
pub fn is_x86_supported_lowering(sym: &str) -> bool {
    crate::eh_x86_noop(sym)
        || sym.starts_with(crate::CRT_DATA_PREFIX) && x86_data_supported(sym)
        || X86_CUSTOM_ADAPTERS.contains(&sym)
        || x86_sig_text(sym).is_some()
}

/// True when `sym` is a cdecl API outside the C runtime (wsprintf, wldap32), marked `c:` in its
/// signature: the guest's own call site pops its arguments, as it does on Windows. C runtime
/// lowerings are cdecl too, but kernel32 imports such as lstrlenA reuse them as stdcall
/// functions, so their import decides.
pub fn x86_adapter_is_cdecl(sym: &str) -> bool {
    x86_sig_text(sym).is_some_and(|t| t.starts_with("c:"))
}

/// True when the adapter for `sym` pops its own stdcall arguments, so a call site that
/// imports it pops nothing.
pub fn x86_adapter_pops(sym: &str) -> bool {
    if let Some(sig) = x86_signature(sym) {
        return sig.conv == X86Conv::Stdcall;
    }
    // The hand-written adapters follow the API's own convention.
    X86_CUSTOM_ADAPTERS.contains(&sym) && !sym.starts_with("rt_api_crt_")
}

/// Data exports x86 guests can import: each gets an x86-sized object inside the arena.
fn x86_data_supported(sym: &str) -> bool {
    matches!(
        sym.strip_prefix(crate::CRT_DATA_PREFIX),
        Some(
            "__argc"
                | "__argv"
                | "__wargv"
                | "_environ"
                | "_wenviron"
                | "__initenv"
                | "__winitenv"
                | "_acmdln"
                | "_wcmdln"
                | "_pgmptr"
                | "_wpgmptr"
                | "_fmode"
                | "_commode"
                | "_iob"
                | "_pctype"
                | "_pwctype"
                | "_ctype"
                | "_mbctype"
                | "__mb_cur_max"
                | "_sys_nerr"
                | "_sys_errlist"
                | "_timezone"
                | "_daylight"
                | "_dstbias"
                | "_tzname"
                | "_HUGE"
                | "_adjust_fdiv"
        )
    )
}

/// msvcrt.dll exports whose x86 version uses 32-bit `time_t` (and the 32-bit stat and find
/// structures), unlike the x64 DLL, mapped to the lowering of the explicit 32-bit name.
pub fn x86_crt_override(dll_lower: &str, name: &str) -> Option<&'static str> {
    let msvcrt = crate::is_msvcrt_dll(dll_lower) || dll_lower == "crtdll.dll";
    if !msvcrt {
        return None;
    }
    Some(match name {
        "time" => "rt_api_crt__time32",
        "localtime" => "rt_api_crt__localtime32",
        "gmtime" => "rt_api_crt__gmtime32",
        "mktime" => "rt_api_crt__mktime32",
        "_mkgmtime" => "rt_api_crt__mkgmtime32",
        "ctime" => "rt_api_crt__ctime32",
        "difftime" => "rt_api_crt__difftime32",
        "_ftime" => "rt_api_crt__ftime32",
        "_utime" => "rt_api_crt__utime32",
        "_stat" => "rt_api_crt__stat32",
        "_stati64" => "rt_api_crt__stat32i64",
        "_wstat" => "rt_api_crt__wstat32",
        "_wstati64" => "rt_api_crt__wstat32i64",
        "_fstat" => "rt_api_crt__fstat32",
        "_fstati64" => "rt_api_crt__fstat32i64",
        "_findfirst" => "rt_api_crt__findfirst32",
        "_findfirsti64" => "rt_api_crt__findfirst32i64",
        "_findnext" => "rt_api_crt__findnext32",
        "_findnexti64" => "rt_api_crt__findnext32i64",
        "_wfindfirst" => "rt_api_crt__wfindfirst32",
        "_wfindfirsti64" => "rt_api_crt__wfindfirst32i64",
        "_wfindnext" => "rt_api_crt__wfindnext32",
        "_wfindnexti64" => "rt_api_crt__wfindnext32i64",
        _ => return None,
    })
}

/// x86-only C runtime exports, which have no x64 counterpart: the x87 float-to-integer
/// helpers, the x86 SEH handlers and unwinders, `_setjmp3` and the `type_info` destructor.
pub fn x86_only_crt(name: &str) -> Option<&'static str> {
    Some(match name {
        "_ftol" => "rt_api_crt__ftol",
        "_ftol2" => "rt_api_crt__ftol2",
        "_ftol2_sse" => "rt_api_crt__ftol2_sse",
        "_except_handler3" => "rt_api_crt__except_handler3",
        "_except_handler4_common" => "rt_api_crt__except_handler4_common",
        "_global_unwind2" => "rt_api_crt__global_unwind2",
        "_local_unwind2" => "rt_api_crt__local_unwind2",
        "_local_unwind4" => "rt_api_crt__local_unwind4",
        "_setjmp3" | "_setjmp" => crate::CRT_SETJMP_SYMBOL,
        "??1type_info@@UAE@XZ" => "rt_api_crt_type_info_dtor",
        "_adjust_fdiv" => "rt_data_crt__adjust_fdiv",
        _ => return None,
    })
}

/// The lowering an x86 guest import resolves to: the x86 override or x86-only export when there
/// is one, otherwise the shared catalog entry, as long as x86 guests can call it.
pub fn lookup_x86_api(
    spec: Option<ApiSpec>,
    dll_lower: &str,
    name: Option<&str>,
) -> Option<ApiSpec> {
    let crt_dll = crate::is_crt_dll(dll_lower);
    if crt_dll && let Some(n) = name {
        let sym = x86_crt_override(dll_lower, n).or_else(|| x86_only_crt(n));
        if let Some(sym) = sym {
            return is_x86_supported_lowering(sym).then_some(ApiSpec {
                canonical_id: sym,
                kind: crate::LoweringKind::MinimalGlue,
                feature: Some(crate::Feature::Crt),
                macos_equivalent: "x86 C runtime export",
                lowering_symbol: sym,
            });
        }
    }
    let spec = spec.filter(|s| is_x86_supported_lowering(s.lowering_symbol))?;
    // A stdcall import whose adapter leaves the arguments needs its argument size at the call
    // site; without one it would trap when called, so it counts as unsupported.
    if !crt_dll
        && !x86_adapter_pops(spec.lowering_symbol)
        && !x86_adapter_is_cdecl(spec.lowering_symbol)
    {
        let n = name?;
        if !crate::is_cdecl_mangled_name(n) && x86_stdcall_arg_bytes(n).is_none() {
            return None;
        }
    }
    Some(spec)
}

/// Extra argument bytes the call site pops after calling the adapter of import `dll!symbol`
/// (lowered to `lowering`, or a `--allow-stubs` stub): adapters of C-runtime lowerings (cdecl),
/// of lowerings shared by stdcall imports with different argument counts and stubs leave their
/// arguments on the stack, and when such an import is a stdcall API its caller pops them.
/// `None` means a stdcall import whose argument count is unknown.
pub fn x86_import_extra_pop(dll: &str, symbol: &str, lowering: &str, is_stub: bool) -> Option<u32> {
    let cdecl_dll = crate::is_crt_dll(&dll.to_ascii_lowercase());
    let caller_pops = is_stub || !x86_adapter_pops(lowering);
    if !caller_pops || cdecl_dll || x86_adapter_is_cdecl(lowering) || is_cdecl_mangled_name(symbol)
    {
        return Some(0);
    }
    x86_stdcall_arg_bytes(symbol)
}

/// True for an MSVC C++ name whose calling-convention code is `A` (__cdecl), such as
/// `?_Xlength_error@std@@YAXPBD@Z`. The caller pops cdecl arguments, so the stub needs no pop.
/// Globals and static members (`Y`, `Z`, `C`, `D`, `K`, `L`, `S`, `T`) put the convention
/// right after the access code; other members put a `this` qualifier in between.
pub fn is_cdecl_mangled_name(symbol: &str) -> bool {
    let Some(rest) = symbol
        .strip_prefix('?')
        .and_then(|s| s.split_once("@@").map(|(_, r)| r))
    else {
        return false;
    };
    let mut codes = rest.chars();
    let cc = match codes.next() {
        Some('Y' | 'Z' | 'C' | 'D' | 'K' | 'L' | 'S' | 'T') => codes.next(),
        Some(_) => codes.nth(1),
        None => None,
    };
    cc == Some('A')
}

/// Argument bytes the call site pops for a stdcall import whose adapter is shared by imports
/// with different argument counts: from the decoration (`_Sleep@4`), or from this table.
pub fn x86_stdcall_arg_bytes(name: &str) -> Option<u32> {
    if let Some((_, n)) = name.rsplit_once('@')
        && let Ok(n) = n.parse()
    {
        return Some(n);
    }
    Some(match name {
        "GetProcessHeap"
        | "TlsAlloc"
        | "IsDebuggerPresent"
        | "IsThreadAFiber"
        | "AreFileApisANSI"
        | "DebugBreak"
        | "DbgBreakPoint"
        | "GetCurrentProcessorNumber"
        | "UnregisterApplicationRestart" => 0,
        "SetUnhandledExceptionFilter"
        | "UnhandledExceptionFilter"
        | "RtlCaptureContext"
        | "HeapDestroy"
        | "ResumeThread"
        | "IsValidCodePage"
        | "FreeLibrary"
        | "lstrlenA"
        | "lstrlenW"
        | "DeleteSecurityContext"
        | "FreeCredentialsHandle"
        | "SetErrorMode"
        | "FlsAlloc"
        | "InitializeCriticalSection"
        | "DeleteProcThreadAttributeList" => 4,
        "RtlPcToFileHeader"
        | "SetConsoleCtrlHandler"
        | "SetFileAttributesA"
        | "SetFileAttributesW"
        | "HeapCompact"
        | "IsDBCSLeadByteEx"
        | "IsValidLocale"
        | "EnumSystemLocalesA"
        | "EnumSystemLocalesW"
        | "lstrcmpA"
        | "lstrcmpW"
        | "lstrcmpiA"
        | "lstrcmpiW"
        | "lstrcpyA"
        | "lstrcpyW"
        | "LoadCursorA"
        | "LoadCursorW"
        | "LoadIconA"
        | "LoadIconW"
        | "InitializeCriticalSectionAndSpinCount"
        | "FreeLibraryWhenCallbackReturns"
        | "RegisterApplicationRestart"
        | "RegUnLoadKeyA"
        | "RegUnLoadKeyW"
        | "QuerySecurityPackageInfoA"
        | "QuerySecurityPackageInfoW"
        | "ApplyControlToken" => 8,
        "HeapValidate"
        | "HeapCreate"
        | "InitializeCriticalSectionEx"
        | "RtlLookupFunctionEntry"
        | "RegLoadKeyA"
        | "RegLoadKeyW"
        | "RegRestoreKeyA"
        | "RegRestoreKeyW"
        | "RegSaveKeyA"
        | "RegSaveKeyW" => 12,
        "QueryContextAttributesA" | "QueryContextAttributesW" => 12,
        "RtlUnwind"
        | "EncryptMessage"
        | "DecryptMessage"
        | "GetOverlappedResult"
        | "VirtualProtect"
        | "RegReplaceKeyA"
        | "RegReplaceKeyW"
        | "RegSaveKeyExA"
        | "RegSaveKeyExW" => 16,
        "SaferCreateLevel" | "SaferComputeTokenFromLevel" => 20,
        "AcquireCredentialsHandleA" | "AcquireCredentialsHandleW" | "AcceptSecurityContext" => 36,
        "InitializeSecurityContextA" | "InitializeSecurityContextW" => 48,
        "RtlUnwindEx" => 24,
        "RtlVirtualUnwind" => 32,
        _ => return None,
    })
}

fn x86_sig_text(sym: &str) -> Option<&'static str> {
    [X86_SIGS, X86_GUI_SIGS].into_iter().find_map(|table| {
        table
            .binary_search_by(|(s, _)| s.cmp(&sym))
            .ok()
            .map(|i| table[i].1)
    })
}

/// Signatures, sorted by lowering symbol (a test checks the order).
static X86_SIGS: &[(&str, &str)] = &include!("x86_sigs.in");
/// The GUI glue's signatures, sorted likewise.
static X86_GUI_SIGS: &[(&str, &str)] = &include!("x86_gui_sigs.in");

/// GUI lowerings whose x86 adapter the GUI glue writes by hand (`!:` signatures).
pub fn x86_gui_glue_adapters() -> Vec<&'static str> {
    X86_GUI_SIGS
        .iter()
        .filter(|(_, t)| t.starts_with("!:"))
        .map(|(s, _)| *s)
        .collect()
}

/// Every lowering with an x86 GUI signature.
pub fn x86_gui_signature_symbols() -> Vec<&'static str> {
    X86_GUI_SIGS.iter().map(|(s, _)| *s).collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn signatures_are_sorted_unique_and_parse() {
        for table in [X86_SIGS, X86_GUI_SIGS] {
            for w in table.windows(2) {
                assert!(w[0].0 < w[1].0, "{} must sort before {}", w[0].0, w[1].0);
            }
        }
        for (sym, _) in X86_GUI_SIGS {
            assert!(
                X86_SIGS.binary_search_by(|(s, _)| s.cmp(sym)).is_err(),
                "{sym} is in both signature tables"
            );
        }
        for (sym, text) in X86_SIGS.iter().chain(X86_GUI_SIGS) {
            parse_x86_sig(sym, text).unwrap_or_else(|e| panic!("{sym}: {e}"));
            assert!(
                !X86_CUSTOM_ADAPTERS.contains(sym),
                "{sym} has both a signature and a hand-written adapter"
            );
        }
    }

    #[test]
    fn every_signature_names_a_catalog_lowering() {
        let crt: std::collections::BTreeSet<&str> =
            crate::crt_entries().map(|(_, s, _)| s).collect();
        let sys: std::collections::BTreeSet<&str> = crate::sys_catalog::sys_lowering_symbols()
            .into_iter()
            .collect();
        let direct = include_str!("lib.rs");
        let missing: Vec<&str> = X86_SIGS
            .iter()
            .map(|(s, _)| *s)
            .filter(|s| {
                !crt.contains(s) && !sys.contains(s) && !direct.contains(&format!("\"{s}\""))
            })
            .collect();
        assert!(
            missing.is_empty(),
            "x86 signatures without a lowering: {missing:?}"
        );
        let gui: std::collections::BTreeSet<&str> =
            crate::gui_lowering_symbols().into_iter().collect();
        let missing: Vec<&str> = X86_GUI_SIGS
            .iter()
            .map(|(s, _)| *s)
            .filter(|s| !gui.contains(s))
            .collect();
        assert!(
            missing.is_empty(),
            "x86 GUI signatures without a GUI lowering: {missing:?}"
        );
    }

    #[test]
    fn message_arguments_follow_the_window_and_the_message() {
        let s = parse_x86_sig("rt_api_x", "h,u,mw,ml>i").unwrap();
        assert_eq!(s.args[3], X86Arg::MsgLParam);
        assert!(!s.glue);
        assert!(parse_x86_sig("rt_api_x", "u,mw,ml>i").is_err());
        assert!(parse_x86_sig("rt_api_x", "h,u,ml,mw>i").is_err());
        assert!(parse_x86_sig("rt_api_x", "h,u,mw,u>i").is_err());
        let g = parse_x86_sig("rt_api_x", "!:h,u>i").unwrap();
        assert!(g.glue);
        assert_eq!(g.pop_bytes(), 8);
    }

    #[test]
    fn parses_every_kind() {
        let s = parse_x86_sig(
            "rt_api_x",
            "h,b2,u,p4,ov,sl1,wl1,r0x2,b{a[0] * 3u},t:pi,ph,pz,pp,ha0,q,d>q",
        )
        .unwrap();
        assert_eq!(s.conv, X86Conv::Stdcall);
        assert_eq!(s.args[1], X86Arg::SizedBy(2, 1));
        assert_eq!(s.args[7], X86Arg::SizedByRef(0, 2));
        assert_eq!(s.args[8], X86Arg::SizedExpr("a[0] * 3u".into()));
        assert_eq!(s.args[9], X86Arg::Struct("pi".into()));
        assert_eq!(s.arg_bytes(), 14 * 4 + 8 + 8);
        assert_eq!(s.ret, X86Ret::U64);
        let c = parse_x86_sig("rt_api_crt_printf", "s,...>i").unwrap();
        assert_eq!(c.conv, X86Conv::Cdecl);
        assert_eq!(c.pop_bytes(), 0);
        assert!(parse_x86_sig("rt_api_x", "...,u>i").is_err());
        assert!(parse_x86_sig("rt_api_x", "b5>i").is_err());
        assert!(parse_x86_sig("rt_api_x", "u,u,b2,i>i").is_err());
        assert!(parse_x86_sig("rt_api_x", "u,r1>i").is_err());
    }

    #[test]
    fn every_crt_override_has_an_adapter() {
        let names = [
            "time",
            "localtime",
            "gmtime",
            "mktime",
            "_mkgmtime",
            "ctime",
            "difftime",
            "_ftime",
            "_utime",
            "_stat",
            "_stati64",
            "_wstat",
            "_wstati64",
            "_fstat",
            "_fstati64",
            "_findfirst",
            "_findfirsti64",
            "_findnext",
            "_findnexti64",
            "_wfindfirst",
            "_wfindfirsti64",
            "_wfindnext",
            "_wfindnexti64",
        ];
        for n in names {
            let sym = x86_crt_override("msvcrt.dll", n).unwrap();
            assert!(
                is_x86_supported_lowering(sym),
                "{n} -> {sym} has no x86 adapter"
            );
        }
        for n in [
            "_ftol",
            "_ftol2",
            "_ftol2_sse",
            "_except_handler3",
            "_except_handler4_common",
            "_global_unwind2",
            "_local_unwind2",
            "_local_unwind4",
            "_setjmp3",
            "_adjust_fdiv",
        ] {
            assert!(is_x86_supported_lowering(x86_only_crt(n).unwrap()), "{n}");
        }
    }

    #[test]
    fn caller_popped_stdcall_imports_have_an_argument_size() {
        use rosettost_pe::ImportSymbol;
        // Every name that resolves to a lowering whose adapter leaves its arguments must be
        // admitted only with a known size, and the shared ones in the catalog all have one.
        let src = [
            include_str!("lib.rs"),
            include_str!("sys_catalog.rs"),
            include_str!("seh_catalog.rs"),
        ]
        .concat();
        let mut checked = 0;
        for name in src
            .split('"')
            .filter(|n| !n.is_empty() && n.chars().all(|c| c.is_ascii_alphanumeric() || c == '_'))
        {
            for dll in ["kernel32.dll", "advapi32.dll", "ntdll.dll", "user32.dll"] {
                let Some(spec) = crate::lookup_api(dll, &ImportSymbol::ByName(name.to_string()))
                else {
                    continue;
                };
                if !is_x86_supported_lowering(spec.lowering_symbol)
                    || x86_adapter_pops(spec.lowering_symbol)
                    || x86_adapter_is_cdecl(spec.lowering_symbol)
                {
                    continue;
                }
                checked += 1;
                assert!(
                    x86_stdcall_arg_bytes(name).is_some(),
                    "{dll}!{name} ({}) has no argument size",
                    spec.lowering_symbol
                );
                assert!(
                    crate::lookup_api_for_arch(
                        rosettost_pe::Architecture::X86,
                        dll,
                        &ImportSymbol::ByName(name.to_string())
                    )
                    .is_some()
                );
            }
        }
        assert!(checked > 40, "only {checked} caller-popped imports found");
        assert!(
            crate::lookup_api_for_arch(
                rosettost_pe::Architecture::X86,
                "kernel32.dll",
                &ImportSymbol::ByName("RegisterApplicationRestart".into())
            )
            .is_some()
        );
    }

    #[test]
    fn msvcrt_time_functions_use_32_bit_time_on_x86() {
        assert_eq!(
            x86_crt_override("msvcrt.dll", "time"),
            Some("rt_api_crt__time32")
        );
        assert_eq!(x86_crt_override("ucrtbase.dll", "time"), None);
    }

    /// crtdll.dll is a C runtime like msvcrt.dll: its cdecl imports leave their arguments to
    /// the caller, so a direct call to `time` needs no stdcall argument count.
    #[test]
    fn crtdll_imports_are_cdecl() {
        for dll in ["msvcrt.dll", "crtdll.dll"] {
            let spec = crate::lookup_api_for_arch(
                rosettost_pe::Architecture::X86,
                dll,
                &rosettost_pe::ImportSymbol::ByName("time".into()),
            )
            .unwrap();
            assert_eq!(spec.lowering_symbol, "rt_api_crt__time32");
            assert_eq!(
                x86_import_extra_pop(dll, "time", spec.lowering_symbol, false),
                Some(0),
                "{dll}"
            );
        }
    }
}
