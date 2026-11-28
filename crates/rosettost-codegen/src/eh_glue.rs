//! Windows exceptions: the ntdll primitives, vcruntime's language handlers and the lowering
//! bodies of the exception APIs (`rosettost_ir::eh_lowering_symbols`). The runtime is part of
//! every translation, because lifted code raises guest exceptions itself (divide errors, int3,
//! ud2, brk).
//!
//! - x64 and ARM64 (table-based unwinding): `eh/seh.c` with `eh/arch_x64.c` or
//!   `eh/arch_arm64.c`, and `eh/msvc.c`.
//! - x86 (the `fs:[0]` registration chain): `eh/seh_x86.c` and `eh/msvc_x86.c`, which the x86
//!   adapters (`x86_custom.rs`) call.
//!
//! `eh/common.c` comes first for all of them.

use rosettost_ir::TranslatedModule;
use rosettost_pe::Architecture;
use std::fmt::Write as _;

/// Declarations lifted code needs (the resume frame, the fault raise), for the common header.
pub const EH_HEADER_H: &str = include_str!("eh/header.h");

const EH_COMMON_C: &str = include_str!("eh/common.c");
const EH_SEH_C: &str = include_str!("eh/seh.c");
const EH_SEH_X86_C: &str = include_str!("eh/seh_x86.c");
const EH_MSVC_X86_C: &str = include_str!("eh/msvc_x86.c");
const EH_ARCH_X64_C: &str = include_str!("eh/arch_x64.c");
const EH_ARCH_ARM64_C: &str = include_str!("eh/arch_arm64.c");
const EH_MSVC_C: &str = include_str!("eh/msvc.c");
/// The line in seh.c the architecture's part goes after.
const ARCH_MARKER: &str = "/* @ARCH@";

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
    out.push_str(EH_COMMON_C);
    let arch = match module.architecture {
        Architecture::X86 => {
            out.push_str(EH_SEH_X86_C);
            out.push_str(EH_MSVC_X86_C);
            return;
        }
        Architecture::Arm64 => EH_ARCH_ARM64_C,
        Architecture::X64 => EH_ARCH_X64_C,
    };
    let at = EH_SEH_C
        .find(ARCH_MARKER)
        .expect("seh.c has the architecture marker");
    out.push_str(&EH_SEH_C[..at]);
    out.push_str(arch);
    out.push_str(&EH_SEH_C[at..]);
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

/// The body of an exception API lowering, or None for other symbols. On x64 and ARM64 it calls
/// the runtime. x86 guests call the x86 adapters instead, which use their own runtime; the
/// other branch only keeps the plain lowering compiling there.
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
            "rt_trap(\"RtlRestoreContext does not exist for x86 guests\");",
        ),
        "rt_api_eh_rtl_raise_exception" => (
            "rt_eh_api_rtl_raise_exception(c);",
            "rt_trap(\"x86 guests raise exceptions through the x86 adapter\");",
        ),
        "rt_api_eh_raise_exception" => (
            "rt_eh_api_raise_exception(c);",
            "rt_trap(\"x86 guests raise exceptions through the x86 adapter\");",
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
        "\n#if defined(RT_ARCH_X64) || defined(RT_ARCH_ARM64)\n    {x64}\n#else\n    {other}\n#endif"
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
