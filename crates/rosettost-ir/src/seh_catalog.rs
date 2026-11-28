//! Catalog of the Windows exception APIs (kernel32 and ntdll): raising, dispatching and
//! unwinding structured exceptions, vectored handlers and the unhandled-exception filter.
//!
//! The lowerings live in `rosettost-codegen` (`eh_glue.rs` and `eh/*.c`) and work on the guest's
//! own state: frames are found by virtually unwinding the guest stack with the modules' `.pdata`.
//! `lookup_api` asks this table before the other catalogs.

use crate::{ApiSpec, LoweringKind};

/// `(export name, lowering symbol, macOS equivalent)`. kernel32 and ntdll export the same names;
/// the vectored-handler functions are `RtlAdd...` in ntdll.
const ENTRIES: &[(&str, &str, &str)] = &[
    (
        "RtlCaptureContext",
        "rt_api_eh_capture_context",
        "CONTEXT from the guest registers",
    ),
    (
        "RtlLookupFunctionEntry",
        "rt_api_eh_lookup_function_entry",
        "binary search of the module's .pdata",
    ),
    (
        "RtlPcToFileHeader",
        "rt_api_eh_pc_to_file_header",
        "base of the guest module holding the address",
    ),
    (
        "RtlVirtualUnwind",
        "rt_api_eh_virtual_unwind",
        "x64 UNWIND_INFO interpreter",
    ),
    (
        "RtlUnwind",
        "rt_api_eh_unwind",
        "second-pass unwind of guest frames",
    ),
    (
        "RtlUnwindEx",
        "rt_api_eh_unwind_ex",
        "second-pass unwind of guest frames",
    ),
    (
        "RtlRestoreContext",
        "rt_api_eh_restore_context",
        "resume a live lifted frame (native jump point)",
    ),
    (
        "RtlRaiseException",
        "rt_api_eh_rtl_raise_exception",
        "two-pass exception dispatch",
    ),
    (
        "RaiseException",
        "rt_api_eh_raise_exception",
        "two-pass exception dispatch",
    ),
    (
        "RtlAddFunctionTable",
        "rt_api_eh_add_function_table",
        "dynamic .pdata registration",
    ),
    (
        "RtlDeleteFunctionTable",
        "rt_api_eh_delete_function_table",
        "dynamic .pdata registration",
    ),
    (
        "RtlCaptureStackBackTrace",
        "rt_api_eh_capture_stack_back_trace",
        "virtual unwind of the guest stack",
    ),
    (
        "CaptureStackBackTrace",
        "rt_api_eh_capture_stack_back_trace",
        "virtual unwind of the guest stack",
    ),
    (
        "AddVectoredExceptionHandler",
        "rt_api_eh_add_veh",
        "vectored handler list",
    ),
    (
        "RtlAddVectoredExceptionHandler",
        "rt_api_eh_add_veh",
        "vectored handler list",
    ),
    (
        "RemoveVectoredExceptionHandler",
        "rt_api_eh_remove_veh",
        "vectored handler list",
    ),
    (
        "RtlRemoveVectoredExceptionHandler",
        "rt_api_eh_remove_veh",
        "vectored handler list",
    ),
    (
        "AddVectoredContinueHandler",
        "rt_api_eh_add_vch",
        "vectored continue handler list",
    ),
    (
        "RtlAddVectoredContinueHandler",
        "rt_api_eh_add_vch",
        "vectored continue handler list",
    ),
    (
        "RemoveVectoredContinueHandler",
        "rt_api_eh_remove_vch",
        "vectored continue handler list",
    ),
    (
        "RtlRemoveVectoredContinueHandler",
        "rt_api_eh_remove_vch",
        "vectored continue handler list",
    ),
    (
        "SetUnhandledExceptionFilter",
        "rt_api_eh_set_unhandled_filter",
        "top-level exception filter",
    ),
    (
        "UnhandledExceptionFilter",
        "rt_api_eh_unhandled_filter",
        "call the top-level filter, then report and end",
    ),
    (
        "DebugBreak",
        "rt_api_eh_debug_break",
        "EXCEPTION_BREAKPOINT through the dispatcher",
    ),
    (
        "DbgBreakPoint",
        "rt_api_eh_debug_break",
        "EXCEPTION_BREAKPOINT through the dispatcher",
    ),
];

/// Lowerings that need the guest return address of their call (`rt_eh_ret`): they capture the
/// caller's context or resume in it. The lifters and the indirect-call dispatchers store it
/// before calling them.
const NEEDS_RETURN_ADDRESS: &[&str] = &[
    "rt_api_eh_capture_context",
    "rt_api_eh_unwind",
    "rt_api_eh_unwind_ex",
    "rt_api_eh_restore_context",
    "rt_api_eh_rtl_raise_exception",
    "rt_api_eh_raise_exception",
    "rt_api_eh_capture_stack_back_trace",
    "rt_api_eh_debug_break",
    // vcruntime (crt_catalog.rs): the throw and the frame handlers, which run as language
    // handlers and unwind from their caller's frame.
    "rt_api_crt_cxx_throw",
    "rt_api_crt_cxx_frame_handler",
    "rt_api_crt_cxx_frame_handler4",
    "rt_api_crt_c_specific_handler",
    "rt_api_crt_local_unwind",
];

/// Lowerings that x86 guests keep as the no-op they were before the x64 exception support:
/// 32-bit SEH chains through `fs:[0]`, which the x86 lifter does not model yet. The x86 bridge
/// passes no arguments and the lifter pops the stdcall arguments at the call site.
const X86_NOOP: &[&str] = &[
    "rt_api_eh_capture_context",
    "rt_api_eh_lookup_function_entry",
    "rt_api_eh_pc_to_file_header",
    "rt_api_eh_virtual_unwind",
    "rt_api_eh_unwind",
    "rt_api_eh_unwind_ex",
    "rt_api_eh_set_unhandled_filter",
    "rt_api_eh_unhandled_filter",
    "rt_api_eh_debug_break",
];

pub(crate) fn lookup(dll: &str, name: &str) -> Option<ApiSpec> {
    if dll != "kernel32.dll" && dll != "ntdll.dll" {
        return None;
    }
    // RaiseException is a kernel32 export; ntdll has only RtlRaiseException.
    if dll == "ntdll.dll" && matches!(name, "RaiseException" | "DebugBreak") {
        return None;
    }
    let &(_, sym, eq) = ENTRIES.iter().find(|(n, ..)| *n == name)?;
    Some(ApiSpec {
        canonical_id: sym,
        kind: LoweringKind::DirectInline,
        feature: None,
        macos_equivalent: eq,
        lowering_symbol: sym,
    })
}

/// True when the lowering `sym` reads the guest return address of its call from `rt_eh_ret`.
pub fn eh_needs_return_address(sym: &str) -> bool {
    NEEDS_RETURN_ADDRESS.contains(&sym)
}

/// True for the exception lowerings x86 guests call as argument-less no-ops.
pub fn eh_x86_noop(sym: &str) -> bool {
    X86_NOOP.contains(&sym)
}

/// Every lowering symbol of this catalog, for the codegen tests.
pub fn eh_lowering_symbols() -> Vec<&'static str> {
    let mut v: Vec<&'static str> = ENTRIES.iter().map(|(_, s, _)| *s).collect();
    v.sort_unstable();
    v.dedup();
    v
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn kernel32_and_ntdll_share_the_rtl_names() {
        for dll in ["kernel32.dll", "ntdll.dll"] {
            let s = lookup(dll, "RtlUnwindEx").unwrap();
            assert_eq!(s.lowering_symbol, "rt_api_eh_unwind_ex");
        }
        assert!(lookup("kernel32.dll", "RaiseException").is_some());
        assert!(lookup("ntdll.dll", "RaiseException").is_none());
        assert!(lookup("user32.dll", "RtlUnwindEx").is_none());
    }

    #[test]
    fn x86_noops_and_return_address_users_are_catalog_symbols() {
        let all = eh_lowering_symbols();
        for s in X86_NOOP {
            assert!(all.contains(s), "{s}");
        }
        for s in NEEDS_RETURN_ADDRESS
            .iter()
            .filter(|s| s.starts_with("rt_api_eh_"))
        {
            assert!(all.contains(s), "{s}");
        }
    }
}
