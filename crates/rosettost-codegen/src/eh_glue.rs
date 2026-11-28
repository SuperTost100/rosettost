//! Windows exceptions for x64 guests: the ntdll primitives (`eh/seh.c`), vcruntime's language
//! handlers (`eh/msvc.c`) and the lowering bodies of the exception APIs
//! (`rosettost_ir::eh_lowering_symbols`). The runtime is part of every x64 translation, because
//! lifted code raises guest exceptions itself (divide errors, int3, ud2).
//!
//! ARM64 and x86 guests keep what these APIs did before: no-ops, or a trap for the ones that
//! raise. Their unwind formats (ARM64 .xdata, x86 `fs:[0]` chains) are not modelled yet.

use rosettost_ir::TranslatedModule;
use rosettost_pe::Architecture;
use std::fmt::Write as _;

/// Declarations lifted x64 code needs (the resume frame, the fault raise), for the common header.
pub const EH_HEADER_H: &str = include_str!("eh/header.h");

const EH_SEH_C: &str = include_str!("eh/seh.c");
const EH_MSVC_C: &str = include_str!("eh/msvc.c");

/// True when the module gets the exception runtime.
pub fn uses_eh(module: &TranslatedModule) -> bool {
    module.architecture == Architecture::X64
}

/// Emits the runtime: the module names for reports, then the C sources. It goes after the
/// other glue (it uses the CRT's type-name and abort helpers when they are there).
pub fn emit_eh_runtime(out: &mut String, module: &TranslatedModule) {
    out.push_str(
        "static const char *rt_eh_mod_name(int i) {\n    static const char *const names[] = {\n",
    );
    if module.loaded_modules.is_empty() {
        writeln!(out, "        \"{}.exe\",", escape(&module.app_name)).unwrap();
    } else {
        for m in &module.loaded_modules {
            writeln!(out, "        \"{}\",", escape(&m.name)).unwrap();
        }
    }
    out.push_str(
        "    };\n    return (i >= 0 && (size_t)i < sizeof(names) / sizeof(names[0])) ? names[i] : \"?\";\n}\n",
    );
    out.push_str(EH_SEH_C);
    out.push_str(EH_MSVC_C);
}

fn escape(s: &str) -> String {
    s.chars()
        .flat_map(|ch| match ch {
            '"' => vec!['\\', '"'],
            '\\' => vec!['\\', '\\'],
            c if c.is_ascii_graphic() || c == ' ' => vec![c],
            _ => vec!['?'],
        })
        .collect()
}

/// The body of an exception API lowering, or None for other symbols. On x64 it calls the
/// runtime; elsewhere it keeps the behaviour from before.
pub fn eh_api_body(sym: &str) -> Option<String> {
    let (x64, other) = match sym {
        "rt_api_eh_capture_context" => ("rt_eh_api_capture_context(c);", "c->rax = 0;"),
        "rt_api_eh_lookup_function_entry" => ("rt_eh_api_lookup_function_entry(c);", "c->rax = 0;"),
        "rt_api_eh_pc_to_file_header" => ("rt_eh_api_pc_to_file_header(c);", "c->rax = 0;"),
        "rt_api_eh_virtual_unwind" => ("rt_eh_api_virtual_unwind(c);", "c->rax = 0;"),
        "rt_api_eh_unwind" => ("rt_eh_api_unwind(c);", "c->rax = 0;"),
        "rt_api_eh_unwind_ex" => ("rt_eh_api_unwind_ex(c);", "c->rax = 0;"),
        "rt_api_eh_restore_context" => (
            "rt_eh_api_restore_context(c);",
            "rt_trap(\"RtlRestoreContext is only supported for x64 guests\");",
        ),
        "rt_api_eh_rtl_raise_exception" => (
            "rt_eh_api_rtl_raise_exception(c);",
            "rt_trap(\"guest called RtlRaiseException (exceptions are only supported for x64 guests)\");",
        ),
        "rt_api_eh_raise_exception" => (
            "rt_eh_api_raise_exception(c);",
            "rt_trap(\"guest called RaiseException (exceptions are only supported for x64 guests)\");",
        ),
        "rt_api_eh_add_function_table" => ("rt_eh_api_add_function_table(c);", "c->rax = 1;"),
        "rt_api_eh_delete_function_table" => ("rt_eh_api_delete_function_table(c);", "c->rax = 1;"),
        "rt_api_eh_capture_stack_back_trace" => {
            ("rt_eh_api_capture_stack_back_trace(c);", "c->rax = 0;")
        }
        "rt_api_eh_add_veh" => (
            "c->rax = rt_eh_add_vectored(&g_eh_veh, (uint32_t)c->rcx, c->rdx);",
            "c->rax = 0;",
        ),
        "rt_api_eh_add_vch" => (
            "c->rax = rt_eh_add_vectored(&g_eh_vch, (uint32_t)c->rcx, c->rdx);",
            "c->rax = 0;",
        ),
        "rt_api_eh_remove_veh" => (
            "c->rax = rt_eh_remove_vectored(&g_eh_veh, c->rcx);",
            "c->rax = 0;",
        ),
        "rt_api_eh_remove_vch" => (
            "c->rax = rt_eh_remove_vectored(&g_eh_vch, c->rcx);",
            "c->rax = 0;",
        ),
        "rt_api_eh_set_unhandled_filter" => ("rt_eh_api_set_unhandled_filter(c);", "c->rax = 0;"),
        "rt_api_eh_unhandled_filter" => ("rt_eh_api_unhandled_filter(c);", "c->rax = 0;"),
        "rt_api_eh_debug_break" => ("rt_eh_api_debug_break(c);", "c->rax = 0;"),
        _ => return None,
    };
    Some(format!(
        "\n#ifdef RT_ARCH_X64\n    {x64}\n#else\n    {other}\n#endif"
    ))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn every_catalog_symbol_has_a_body() {
        for sym in rosettost_ir::eh_lowering_symbols() {
            assert!(eh_api_body(sym).is_some(), "{sym} has no lowering body");
        }
    }
}
