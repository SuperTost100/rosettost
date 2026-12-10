//! Emits the system API glue families (`sync_glue`, `process_glue`, `files_glue`, `comm_glue`,
//! `shlwapi_glue`, `sysinfo_glue`, `net_glue`, `ldap_glue`, `security_glue`, `netapi_glue`,
//! `ole_shell_glue`, `idn_glue`, `console_ui_glue`, and the late registry pieces of
//! `registry_glue`) and finds their lowering bodies.

use crate::{
    bcrypt_glue, comm_glue, console_ui_glue, files_glue, idn_glue, iphlp_rpc_glue, ldap_glue,
    net_glue, netapi_glue, ole_shell_glue, process_glue, registry_glue, security_glue,
    shlwapi_glue, sync_glue, sysinfo_glue, vcomp_glue, winmisc_glue,
};
use rosettost_ir::Feature;
use std::collections::BTreeSet;

/// Whether the kernel object table (and the waits over it) is compiled in.
fn needs_kobj(f: &BTreeSet<Feature>) -> bool {
    [
        Feature::SyncPrimitives,
        Feature::Threading,
        Feature::Process,
        Feature::Sockets,
        Feature::Security,
        Feature::SystemInfo,
    ]
    .iter()
    .any(|x| f.contains(x))
}

/// Glue that must precede the threading glue: the kernel object table.
pub fn emit_before_threading(out: &mut String, f: &BTreeSet<Feature>) {
    if f.contains(&Feature::Threading) {
        out.push_str("#define RT_HAVE_THREADS 1\n");
    }
    if needs_kobj(f) {
        out.push_str(sync_glue::GLUE_KOBJ_C);
    }
}

/// Glue that builds on every other runtime piece.
pub fn emit_late(out: &mut String, f: &BTreeSet<Feature>) {
    if f.contains(&Feature::Threading) {
        out.push_str(sync_glue::GLUE_THREADPOOL_C);
        out.push_str(winmisc_glue::GLUE_WINMISC_THREADPOOL_C);
    }
    if f.contains(&Feature::FileIo) {
        out.push_str(files_glue::GLUE_FILES_C);
        out.push_str(comm_glue::GLUE_COMM_C);
        // StrDup and PathAlloc* results come from the LocalAlloc heap when it is compiled in.
        if f.contains(&Feature::Heap) {
            out.push_str("#define RT_HAVE_HEAP 1\n");
        }
        out.push_str(shlwapi_glue::GLUE_SHLWAPI_C);
        out.push_str(ole_shell_glue::GLUE_DLL_DIRS_C);
    }
    if f.contains(&Feature::SystemInfo) {
        out.push_str(sysinfo_glue::GLUE_SYSINFO_C);
        out.push_str(sysinfo_glue::GLUE_LOCALE_EXT_C);
        if f.contains(&Feature::Console) {
            out.push_str(sysinfo_glue::GLUE_CONSOLE_EXT_C);
        }
        out.push_str(ole_shell_glue::GLUE_OLE_C);
        out.push_str(console_ui_glue::GLUE_CONSOLE_SYS_C);
        out.push_str(winmisc_glue::GLUE_WINMISC_SYSINFO_C);
    }
    if f.contains(&Feature::Locale) {
        out.push_str(idn_glue::GLUE_IDN_C);
    }
    if f.contains(&Feature::Process) {
        out.push_str(process_glue::GLUE_PROCESS_C);
        out.push_str(ole_shell_glue::GLUE_SHELL_EXECUTE_C);
        out.push_str(ole_shell_glue::GLUE_SHELL_EXECUTE_EX_C);
    }
    if f.contains(&Feature::Sockets) {
        // WSAIoctl hands out the call sentinels of the extension functions.
        if f.contains(&Feature::DynamicLoader) {
            out.push_str("#define RT_HAVE_API_NAMES 1\n");
        }
        out.push_str(net_glue::GLUE_NET_C);
        out.push_str(ldap_glue::GLUE_LDAP_C);
        out.push_str(iphlp_rpc_glue::GLUE_IPHLP_C);
        out.push_str(iphlp_rpc_glue::GLUE_IPHLP_ADDR_C);
        out.push_str(winmisc_glue::GLUE_WINMISC_DNS_C);
    }
    if f.contains(&Feature::Security) {
        if f.contains(&Feature::DynamicLoader) {
            out.push_str("#define RT_HAVE_API_NAMES 1\n");
        }
        out.push_str(security_glue::GLUE_SECURITY_C);
        out.push_str(bcrypt_glue::GLUE_AES_C);
        out.push_str(bcrypt_glue::GLUE_BCRYPT_KEYS_C);
        out.push_str(netapi_glue::GLUE_NETAPI_C);
        out.push_str(iphlp_rpc_glue::GLUE_RPC_UUID_C);
        out.push_str(winmisc_glue::GLUE_WINMISC_EVENTLOG_C);
    }
    if f.contains(&Feature::OpenMp) {
        out.push_str(vcomp_glue::GLUE_VCOMP_C);
    }
    if f.contains(&Feature::Registry) {
        if needs_kobj(f) {
            out.push_str("#define RT_REG_NOTIFY_EVENTS 1\n");
        }
        out.push_str(registry_glue::GLUE_REGISTRY_NOTIFY_C);
        out.push_str(winmisc_glue::GLUE_WINMISC_REGISTRY_C);
    }
}

/// The C body of a system API lowering, when one of the families implements it.
pub fn api_body(sym: &str) -> Option<&'static str> {
    sync_glue::api_body(sym)
        .or_else(|| process_glue::api_body(sym))
        .or_else(|| files_glue::api_body(sym))
        .or_else(|| sysinfo_glue::api_body(sym))
        .or_else(|| net_glue::api_body(sym))
        .or_else(|| ldap_glue::api_body(sym))
        .or_else(|| security_glue::api_body(sym))
        .or_else(|| comm_glue::api_body(sym))
        .or_else(|| registry_glue::api_body(sym))
        .or_else(|| shlwapi_glue::api_body(sym))
        .or_else(|| ole_shell_glue::api_body(sym))
        .or_else(|| console_ui_glue::api_body(sym))
        .or_else(|| netapi_glue::api_body(sym))
        .or_else(|| iphlp_rpc_glue::api_body(sym))
        .or_else(|| idn_glue::api_body(sym))
        .or_else(|| vcomp_glue::api_body(sym))
        .or_else(|| winmisc_glue::api_body(sym))
        .or_else(|| bcrypt_glue::api_body(sym))
}

#[cfg(test)]
mod tests {
    use super::*;
    use rosettost_ir::{
        CompatibilityReport, LiftedFunction, ResolvedImport, TranslatedModule, sys_lowering_symbols,
    };
    use rosettost_pe::{Architecture, Subsystem};
    use std::process::{Command, Stdio};

    #[test]
    fn every_catalog_symbol_has_a_body() {
        for sym in sys_lowering_symbols() {
            let mut out = String::new();
            crate::apis::emit_known_api_fn(&mut out, sym);
            assert!(
                !out.contains("missing lowering implementation"),
                "{sym} has no body"
            );
        }
    }

    /// A module importing every system API lowering, with every feature enabled.
    fn module_with_all_apis(arch: Architecture) -> TranslatedModule {
        module_with(arch, sys_lowering_symbols(), false)
    }

    /// A module importing `syms`, with every feature enabled (and the C runtime when `crt`).
    fn module_with(arch: Architecture, syms: Vec<&str>, crt: bool) -> TranslatedModule {
        let mut iat_lowerings = std::collections::BTreeMap::new();
        for (i, sym) in syms.into_iter().enumerate() {
            iat_lowerings.insert(
                0x3000 + 8 * i as u32,
                ResolvedImport {
                    dll: "kernel32.dll".to_string(),
                    symbol: sym.to_string(),
                    lowering_symbol: sym.to_string(),
                    is_stub: false,
                    macos_equivalent: String::new(),
                },
            );
        }
        let features: BTreeSet<Feature> = [
            Feature::StdIoHandles,
            Feature::FileIo,
            Feature::FileMapping,
            Feature::Console,
            Feature::Heap,
            Feature::ProcessEnv,
            Feature::Locale,
            Feature::GuiAlerts,
            Feature::GuiWindowing,
            Feature::Registry,
            Feature::SyncPrimitives,
            Feature::Threading,
            Feature::DynamicLoader,
            Feature::Process,
            Feature::Sockets,
            Feature::Security,
            Feature::SystemInfo,
            Feature::OpenMp,
        ]
        .into_iter()
        .chain(crt.then_some(Feature::Crt))
        .collect();
        TranslatedModule {
            app_name: "fixture".to_string(),
            architecture: arch,
            subsystem: Subsystem::Console,
            image_base: 0x1_4000_0000,
            entry_point_rva: 0x1000,
            virtual_image: vec![0; 16],
            relocations: Vec::new(),
            loaded_modules: Vec::new(),
            functions: vec![LiftedFunction {
                rva: 0x1000,
                name: "fn_1000".to_string(),
                body_statements: vec!["return;".to_string()],
                label_rvas: Vec::new(),
                resume_points: Vec::new(),
                resumable: false,
            }],
            iat_lowerings,
            iat_patches: Default::default(),
            dynamic_lowerings: Vec::new(),
            required_features: features.clone(),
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
                required_features: features,
                companion_dlls: Vec::new(),
                warnings: Vec::new(),
            },
        }
    }

    /// Checks that `src` compiles warning-free.
    fn assert_compiles(module: &TranslatedModule, src: &str, what: &str) {
        let mut clang = Command::new("clang")
            .args([
                "-fsyntax-only",
                "-Wall",
                "-Werror",
                "-Wno-unused-function",
                "-Wno-unused-variable",
                "-Wno-unused-label",
                "-Wno-unused-but-set-variable",
            ])
            .args(crate::syntax_check_args(module))
            .arg("-")
            .stdin(Stdio::piped())
            .stderr(Stdio::piped())
            .spawn()
            .expect("clang is required to build Rosettost output");
        use std::io::Write as _;
        clang
            .stdin
            .take()
            .unwrap()
            .write_all(src.as_bytes())
            .unwrap();
        let out = clang.wait_with_output().unwrap();
        assert!(
            out.status.success(),
            "{what} does not compile:\n{}",
            String::from_utf8_lossy(&out.stderr)
        );
    }

    /// Every x86 adapter, generated from its signature or written by hand, compiles together
    /// with the system API glue and the C runtime glue.
    #[test]
    fn every_x86_adapter_compiles() {
        let mut syms: Vec<&str> = sys_lowering_symbols();
        syms.extend(rosettost_ir::crt_entries().map(|(_, s, _)| s));
        syms.extend(rosettost_ir::X86_CUSTOM_ADAPTERS.iter().copied());
        syms.sort_unstable();
        syms.dedup();
        let module = module_with(Architecture::X86, syms, true);
        let src = crate::emit_c_source(&module);
        let missing: Vec<&str> = module
            .iat_lowerings
            .values()
            .map(|i| i.lowering_symbol.as_str())
            .filter(|s| rosettost_ir::is_x86_supported_lowering(s))
            .filter(|s| src.contains(&format!("missing x86 adapter for {s}\"")))
            .collect();
        assert!(
            missing.is_empty(),
            "supported x86 lowerings without an adapter: {missing:?}"
        );
        assert_compiles(&module, &src, "the x86 runtime with every adapter");
    }

    /// The system API glue must compile, warning-free, for every guest architecture.
    #[test]
    fn system_api_glue_compiles_for_every_architecture() {
        for arch in [Architecture::X64, Architecture::Arm64, Architecture::X86] {
            let src = crate::emit_c_source(&module_with_all_apis(arch));
            let mut clang = Command::new("clang")
                .args([
                    "-fsyntax-only",
                    "-Wall",
                    "-Werror",
                    "-Wno-unused-function",
                    "-Wno-unused-variable",
                    "-Wno-unused-label",
                    "-Wno-unused-but-set-variable",
                ])
                .args(crate::syntax_check_args(&module_with_all_apis(arch)))
                .arg("-")
                .stdin(Stdio::piped())
                .stderr(Stdio::piped())
                .spawn()
                .expect("clang is required to build Rosettost output");
            use std::io::Write as _;
            clang
                .stdin
                .take()
                .unwrap()
                .write_all(src.as_bytes())
                .unwrap();
            let out = clang.wait_with_output().unwrap();
            assert!(
                out.status.success(),
                "{arch:?} runtime with every system API does not compile:\n{}",
                String::from_utf8_lossy(&out.stderr)
            );
        }
    }
}
