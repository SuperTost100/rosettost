mod apis;
mod glue;
mod gui_glue;
mod registry_glue;
mod x86_bridge;

use rosettost_ir::{Feature, TranslatedModule};
use rosettost_pe::{Architecture, RelocationKind, Subsystem};
use std::collections::BTreeSet;
use std::fmt::Write as _;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::Mutex;
use std::sync::atomic::{AtomicU64, AtomicUsize, Ordering};
use std::thread;
use thiserror::Error;

static SCRATCH_COUNTER: AtomicU64 = AtomicU64::new(0);
const FUNCS_PER_TU: usize = 128;

#[derive(Debug, Error)]
pub enum CodegenError {
    #[error("I/O error: {0}")]
    Io(#[from] std::io::Error),
    #[error("compiler invocation failed: {0}")]
    CompilerFailed(String),
    #[error("codesign failed: {0}")]
    CodesignFailed(String),
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum CompileTarget {
    /// Emit C/Obj-C source and `.app` bundle skeleton without invoking clang.
    EmitOnly,
    /// Compile an Apple Silicon ARM64 Mach-O binary into `<out>.app/Contents/MacOS/<app>` and ad-hoc sign it.
    MacOsArm64App,
    /// Compile a host-native executable (used on Linux `devbox` to run end-to-end translated execution tests).
    HostNativeBinary,
}

#[derive(Debug, Clone)]
pub struct EmitResult {
    pub source_path: PathBuf,
    pub output_path: PathBuf,
    pub frameworks: Vec<&'static str>,
}

/// Lifted instructions the lifters could not translate. Each one compiles to an `rt_trap(...)`
/// call, so the translated program crashes if execution reaches it.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct UnsupportedSites {
    /// Number of `rt_trap` sites emitted for unsupported instructions or unresolved branch targets.
    pub total_sites: usize,
    /// Number of lifted functions containing at least one such site.
    pub functions: usize,
    /// Sites grouped by mnemonic (x64/x86) or encoding class (ARM64), most frequent first.
    pub by_mnemonic: Vec<(String, usize)>,
}

impl UnsupportedSites {
    pub fn is_empty(&self) -> bool {
        self.total_sites == 0
    }

    /// Formats the `top` most frequent groups as `mnemonic ×count, ...`.
    pub fn top_summary(&self, top: usize) -> String {
        let mut parts: Vec<String> = self
            .by_mnemonic
            .iter()
            .take(top)
            .map(|(m, n)| format!("{m} ×{n}"))
            .collect();
        if self.by_mnemonic.len() > top {
            parts.push(format!("{} more", self.by_mnemonic.len() - top));
        }
        parts.join(", ")
    }
}

/// Scans the lifted bodies for the `rt_trap` calls the lifters emit in place of instructions
/// they cannot translate (and branches whose target they could not resolve). Traps the guest
/// asked for itself (`int3`, `ud2`, `int 0x29`, ARM64 `BRK`) are not counted.
pub fn scan_unsupported_sites(module: &TranslatedModule) -> UnsupportedSites {
    scan_functions(&module.functions)
}

fn scan_functions(functions: &[rosettost_ir::LiftedFunction]) -> UnsupportedSites {
    let mut counts: std::collections::BTreeMap<String, usize> = Default::default();
    let mut report = UnsupportedSites::default();
    for f in functions {
        let mut in_fn = 0usize;
        for stmt in &f.body_statements {
            for (pos, _) in stmt.match_indices("rt_trap(\"") {
                let msg = &stmt[pos + "rt_trap(\"".len()..];
                let msg = msg.split("\")").next().unwrap_or(msg);
                if let Some(group) = classify_trap_message(msg) {
                    *counts.entry(group).or_default() += 1;
                    in_fn += 1;
                }
            }
        }
        if in_fn > 0 {
            report.functions += 1;
            report.total_sites += in_fn;
        }
    }
    report.by_mnemonic = counts.into_iter().collect();
    report
        .by_mnemonic
        .sort_by(|a, b| b.1.cmp(&a.1).then_with(|| a.0.cmp(&b.0)));
    report
}

/// Maps one `rt_trap` message to the group it is reported under, or `None` when the trap
/// is not a translation gap. The message prefixes match the ones in `rosettost-lift`.
fn classify_trap_message(msg: &str) -> Option<String> {
    for prefix in [
        "unimplemented x64 instruction at RVA ",
        "unsupported x86 instruction at RVA ",
    ] {
        if let Some(rest) = msg.strip_prefix(prefix) {
            let instr = rest.split_once(": ").map(|(_, i)| i).unwrap_or("");
            return Some(x86_mnemonic(instr));
        }
    }
    if let Some(rest) = msg.strip_prefix("unsupported ARM64 instruction 0x") {
        let hex = rest.split_whitespace().next().unwrap_or("");
        let word = u32::from_str_radix(hex, 16).unwrap_or(0);
        return Some(arm64_encoding_class(word).to_string());
    }
    if msg.starts_with("ARM64 unsupported dp2") {
        return Some("ARM64 data-processing (2 source)".to_string());
    }
    if msg.starts_with("ARM64 unsupported dp3") {
        return Some("ARM64 data-processing (3 source)".to_string());
    }
    if msg.starts_with("unsupported 8/16-bit div/idiv") {
        return Some("div/idiv (8/16-bit)".to_string());
    }
    if msg.contains("unresolved") && (msg.contains("target") || msg.starts_with("ARM64 unresolved"))
    {
        return Some("(unresolved branch target)".to_string());
    }
    None
}

fn x86_mnemonic(instr: &str) -> String {
    const PREFIXES: [&str; 8] = [
        "lock", "rep", "repe", "repne", "repz", "repnz", "xacquire", "xrelease",
    ];
    let mut words = instr.split_whitespace();
    match words.next() {
        Some(first) if PREFIXES.contains(&first) => match words.next() {
            Some(second) => format!("{first} {second}"),
            None => first.to_string(),
        },
        Some(first) => first.to_string(),
        None => "(unknown)".to_string(),
    }
}

/// Top-level AArch64 encoding group (bits 28:25), used because ARM64 trap messages carry the
/// raw instruction word rather than a mnemonic.
fn arm64_encoding_class(word: u32) -> &'static str {
    let op0 = (word >> 25) & 0xF;
    match op0 {
        0b1000 | 0b1001 => "ARM64 data-processing (immediate)",
        0b1010 | 0b1011 => "ARM64 branch/exception/system",
        0b0101 | 0b1101 => "ARM64 data-processing (register)",
        0b0111 | 0b1111 => "ARM64 SIMD/FP data-processing",
        0b0100 | 0b0110 | 0b1100 | 0b1110 => "ARM64 load/store",
        _ => "ARM64 reserved/SME/SVE",
    }
}

/// Generates a single self-contained C file (used for `--emit-only` inspection).
pub fn emit_c_source(module: &TranslatedModule) -> String {
    let mut out = String::with_capacity(64 * 1024);
    out.push_str(&emit_common_header(module, true));
    out.push_str(&emit_image_c(module, true));
    out.push_str(&emit_runtime_c(module, true));
    for f in &module.functions {
        writeln!(out, "void {}(CpuState *c) {{\n    (void)c;", f.name).unwrap();
        for stmt in &f.body_statements {
            writeln!(out, "    {stmt}").unwrap();
        }
        out.push_str("}\n\n");
    }
    out
}

pub fn build_output(
    module: &TranslatedModule,
    output_path: &Path,
    target: CompileTarget,
) -> Result<EmitResult, CodegenError> {
    let frameworks = collect_frameworks(&module.required_features);

    match target {
        CompileTarget::EmitOnly => {
            let bundle_dir = ensure_app_extension(output_path);
            let macos_dir = bundle_dir.join("Contents").join("MacOS");
            let resources_dir = bundle_dir.join("Contents").join("Resources");
            let src_dir = bundle_dir.join("Contents").join("RosettostSource");
            fs::create_dir_all(&macos_dir)?;
            fs::create_dir_all(&resources_dir)?;
            fs::create_dir_all(&src_dir)?;

            write_info_plist(&bundle_dir, &module.app_name, module.subsystem)?;
            let src_ext = if module.required_features.contains(&Feature::GuiWindowing) {
                "translated.m"
            } else {
                "translated.c"
            };
            let source_path = src_dir.join(src_ext);
            fs::write(&source_path, emit_c_source(module))?;

            Ok(EmitResult {
                source_path,
                output_path: bundle_dir,
                frameworks,
            })
        }
        CompileTarget::MacOsArm64App => {
            let bundle_dir = ensure_app_extension(output_path);
            let macos_dir = bundle_dir.join("Contents").join("MacOS");
            let resources_dir = bundle_dir.join("Contents").join("Resources");
            fs::create_dir_all(&macos_dir)?;
            fs::create_dir_all(&resources_dir)?;

            write_info_plist(&bundle_dir, &module.app_name, module.subsystem)?;

            let bin_path = macos_dir.join(&module.app_name);
            compile_chunked_binary(module, &bin_path, &frameworks, true)?;

            let sign = Command::new("codesign")
                .arg("--force")
                .arg("--deep")
                .arg("--sign")
                .arg("-")
                .arg(&bundle_dir)
                .output()?;
            if !sign.status.success() {
                return Err(CodegenError::CodesignFailed(
                    String::from_utf8_lossy(&sign.stderr).into_owned(),
                ));
            }

            Ok(EmitResult {
                source_path: bin_path,
                output_path: bundle_dir,
                frameworks,
            })
        }
        CompileTarget::HostNativeBinary => {
            if let Some(parent) = output_path.parent()
                && !parent.as_os_str().is_empty()
            {
                fs::create_dir_all(parent)?;
            }
            compile_chunked_binary(module, output_path, &frameworks, false)?;

            Ok(EmitResult {
                source_path: output_path.to_path_buf(),
                output_path: output_path.to_path_buf(),
                frameworks,
            })
        }
    }
}

fn compile_chunked_binary(
    module: &TranslatedModule,
    bin_path: &Path,
    frameworks: &[&'static str],
    macos_arm64: bool,
) -> Result<(), CodegenError> {
    let scratch = make_scratch_dir()?;
    let res = (|| -> Result<(), CodegenError> {
        fs::write(
            scratch.join("rt_common.h"),
            emit_common_header(module, false),
        )?;

        let mut compile_jobs: Vec<(PathBuf, PathBuf, &'static str)> = Vec::new();

        let img_c = scratch.join("rt_image.c");
        fs::write(&img_c, emit_image_c(module, false))?;
        compile_jobs.push((img_c, scratch.join("rt_image.o"), "-O0"));

        let use_objc = module.required_features.contains(&Feature::GuiWindowing)
            && (macos_arm64 || cfg!(target_os = "macos"));
        let rt_c = scratch.join(if use_objc {
            "rt_runtime.m"
        } else {
            "rt_runtime.c"
        });
        fs::write(&rt_c, emit_runtime_c(module, false))?;
        compile_jobs.push((rt_c, scratch.join("rt_runtime.o"), "-O2"));

        let opt_flag = match std::env::var("ROSETTOST_OPT_LEVEL").as_deref() {
            Ok("0") => "-O0",
            Ok("1") => "-O1",
            Ok("2") => "-O2",
            _ if module.functions.len() > 256 => "-O1",
            _ => "-O2",
        };

        for (idx, chunk) in module.functions.chunks(FUNCS_PER_TU).enumerate() {
            let mut src = String::with_capacity(chunk.len() * 512);
            src.push_str("#include \"rt_common.h\"\n\n");
            for f in chunk {
                writeln!(src, "void {}(CpuState *c) {{\n    (void)c;", f.name).unwrap();
                for stmt in &f.body_statements {
                    writeln!(src, "    {stmt}").unwrap();
                }
                src.push_str("}\n\n");
            }
            let c_path = scratch.join(format!("rt_code_{idx:03}.c"));
            let o_path = scratch.join(format!("rt_code_{idx:03}.o"));
            fs::write(&c_path, src)?;
            compile_jobs.push((c_path, o_path, opt_flag));
        }

        // Compile TUs with a work-stealing pool capped at 4 workers to stay well within RAM limits.
        let max_workers = thread::available_parallelism()
            .map(|n| n.get().clamp(1, 4))
            .unwrap_or(2)
            .min(compile_jobs.len().max(1));
        let obj_paths: Vec<PathBuf> = compile_jobs.iter().map(|(_, o, _)| o.clone()).collect();
        let next_idx = AtomicUsize::new(0);
        let first_err: Mutex<Option<CodegenError>> = Mutex::new(None);

        thread::scope(|s| {
            for _ in 0..max_workers {
                s.spawn(|| {
                    loop {
                        if first_err.lock().unwrap().is_some() {
                            break;
                        }
                        let i = next_idx.fetch_add(1, Ordering::Relaxed);
                        let Some((c_path, o_path, opt)) = compile_jobs.get(i) else {
                            break;
                        };
                        let mut cmd = Command::new("clang");
                        cmd.arg(opt)
                            .arg("-c")
                            .arg("-Wno-unused-label")
                            .arg("-Wno-unused-function")
                            .arg("-Wno-unused-variable");
                        if c_path.extension().is_some_and(|e| e == "m") {
                            cmd.arg("-fobjc-arc");
                        }
                        if macos_arm64 {
                            cmd.arg("-arch")
                                .arg("arm64")
                                .arg("-mmacosx-version-min=13.0");
                        }
                        cmd.arg("-o").arg(o_path).arg(c_path);
                        match cmd.output() {
                            Ok(out) if out.status.success() => {}
                            Ok(out) => {
                                let mut guard = first_err.lock().unwrap();
                                if guard.is_none() {
                                    *guard = Some(CodegenError::CompilerFailed(
                                        String::from_utf8_lossy(&out.stderr).into_owned(),
                                    ));
                                }
                                break;
                            }
                            Err(e) => {
                                let mut guard = first_err.lock().unwrap();
                                if guard.is_none() {
                                    *guard = Some(CodegenError::Io(e));
                                }
                                break;
                            }
                        }
                    }
                });
            }
        });
        if let Some(err) = first_err.into_inner().unwrap() {
            return Err(err);
        }

        // Link all object files into the final native executable.
        let mut link = Command::new("clang");
        if macos_arm64 {
            link.arg("-arch")
                .arg("arm64")
                .arg("-mmacosx-version-min=13.0");
            for fw in frameworks {
                link.arg("-framework").arg(fw);
            }
        } else {
            link.arg("-pthread").arg("-lm");
            if std::env::var("ROSETTOST_OPT_LEVEL").as_deref() == Ok("0") {
                link.arg("-rdynamic");
            }
            #[cfg(target_os = "macos")]
            for fw in frameworks {
                link.arg("-framework").arg(fw);
            }
        }
        link.arg("-o").arg(bin_path);
        for o in &obj_paths {
            link.arg(o);
        }
        let link_out = link.output()?;
        if !link_out.status.success() {
            return Err(CodegenError::CompilerFailed(
                String::from_utf8_lossy(&link_out.stderr).into_owned(),
            ));
        }
        Ok(())
    })();
    let _ = fs::remove_dir_all(&scratch);
    res
}

fn emit_common_header(module: &TranslatedModule, single_file: bool) -> String {
    let mut out = String::with_capacity(16 * 1024);
    out.push_str("/* Generated by Rosettost (v0.4.0-alpha) - static AOT translation */\n");
    out.push_str("#define _GNU_SOURCE\n");
    match module.architecture {
        Architecture::X64 => out.push_str("#define RT_ARCH_X64 1\n"),
        Architecture::Arm64 => out.push_str("#define RT_ARCH_ARM64 1\n"),
        Architecture::X86 => out.push_str("#define RT_ARCH_X86 1\n"),
    }
    out.push_str("#include <stdint.h>\n");
    out.push_str("#include <limits.h>\n");
    out.push_str("#include <stdbool.h>\n");
    out.push_str("#include <stdlib.h>\n");
    out.push_str("#include <stdio.h>\n");
    out.push_str("#include <string.h>\n");
    out.push_str("#include <strings.h>\n");
    out.push_str("#include <ctype.h>\n");
    out.push_str("#include <unistd.h>\n");
    out.push_str("#include <errno.h>\n");
    out.push_str("#include <time.h>\n");
    out.push_str("#include <sys/time.h>\n");
    out.push_str("#include <sys/mman.h>\n");
    out.push_str("#include <pthread.h>\n");
    out.push_str("#include <signal.h>\n");
    out.push_str("#include <execinfo.h>\n");
    if module.required_features.contains(&Feature::FileIo)
        || module.required_features.contains(&Feature::StdIoHandles)
        || module.required_features.contains(&Feature::ProcessEnv)
        || module.required_features.contains(&Feature::Console)
        || module.required_features.contains(&Feature::FileMapping)
        || module.required_features.contains(&Feature::Registry)
    {
        out.push_str("#include <fcntl.h>\n");
        out.push_str("#include <sys/stat.h>\n");
        out.push_str("#include <sys/ioctl.h>\n");
        out.push_str("#include <dirent.h>\n");
    }
    if module.required_features.contains(&Feature::GuiAlerts)
        || module.required_features.contains(&Feature::Registry)
    {
        out.push_str("#ifdef __APPLE__\n");
        out.push_str("#include <CoreFoundation/CoreFoundation.h>\n");
        out.push_str("#endif\n");
    }
    if module.required_features.contains(&Feature::GuiWindowing) {
        out.push_str("#if defined(__APPLE__) && defined(__OBJC__)\n");
        out.push_str("#import <AppKit/AppKit.h>\n");
        out.push_str("#import <CoreGraphics/CoreGraphics.h>\n");
        out.push_str("#endif\n");
    }
    out.push('\n');

    out.push_str(glue::CPU_AND_HELPERS_H);
    if module.architecture == Architecture::X86 {
        out.push_str(x86_bridge::X86_HEADER_H);
    }

    out.push_str("void rt_call_indirect(CpuState *c, uint64_t target, uint64_t ret_va);\n");
    out.push_str("void rt_tail_indirect(CpuState *c, uint64_t target);\n");
    if !single_file {
        out.push_str("extern uint64_t g_image_base;\n");
        out.push_str("extern const size_t g_pe_image_size;\n");
        out.push_str("extern const uint64_t g_pe_preferred_base;\n");
        out.push_str("extern const uint8_t g_pe_image_bytes[];\n");
        out.push_str("uint64_t rt_teb_base(void);\n");
        out.push_str("void rt_trap(const char *msg);\n");
        out.push_str("uint64_t rt_monotonic_ns(void);\n");
    }

    // Forward declare all lowered API functions.
    let mut emitted: BTreeSet<String> = BTreeSet::new();
    for imp in module.iat_lowerings.values() {
        if emitted.insert(imp.lowering_symbol.clone()) {
            writeln!(out, "void {}(CpuState *c);", imp.lowering_symbol).unwrap();
            if module.architecture == Architecture::X86 {
                writeln!(out, "void x86_{}(CpuState *c);", imp.lowering_symbol).unwrap();
            }
        }
    }
    // Forward declare all lifted guest functions.
    for f in &module.functions {
        writeln!(out, "void {}(CpuState *c);", f.name).unwrap();
    }
    out.push('\n');
    out
}

fn emit_image_c(module: &TranslatedModule, single_file: bool) -> String {
    let mut out = String::with_capacity(module.virtual_image.len() * 5 + 2048);
    if !single_file {
        out.push_str("#include <stdint.h>\n#include <stddef.h>\n\n");
    }
    writeln!(
        out,
        "const uint64_t g_pe_preferred_base = 0x{:x}ULL;",
        module.image_base
    )
    .unwrap();
    writeln!(
        out,
        "const size_t g_pe_image_size = {};",
        module.virtual_image.len()
    )
    .unwrap();
    out.push_str("const uint8_t g_pe_image_bytes[] = {\n");
    for chunk in module.virtual_image.chunks(24) {
        out.push_str("    ");
        for b in chunk {
            write!(out, "0x{b:02x},").unwrap();
        }
        out.push('\n');
    }
    out.push_str("};\n\n");
    out
}

fn emit_runtime_c(module: &TranslatedModule, single_file: bool) -> String {
    let mut out = String::with_capacity(64 * 1024);
    if !single_file {
        out.push_str("#include \"rt_common.h\"\n\n");
    }

    writeln!(
        out,
        "static const char *g_app_name = \"{}\";",
        escape_c_str(&module.app_name)
    )
    .unwrap();
    out.push_str(glue::CORE_RUNTIME_C);

    // Emit per-module metadata and base relocation table.
    out.push_str("typedef struct { uint32_t rva_offset; uint64_t preferred_base; } RtModMeta;\n");
    out.push_str("static const RtModMeta g_mod_meta[] = {\n");
    if module.loaded_modules.is_empty() {
        writeln!(out, "    {{ 0u, 0x{:x}ULL }},", module.image_base).unwrap();
    } else {
        for m in &module.loaded_modules {
            writeln!(
                out,
                "    {{ 0x{:x}u, 0x{:x}ULL }},",
                m.rva_offset, m.preferred_base
            )
            .unwrap();
        }
    }
    out.push_str("    { 0u, 0ULL }\n};\n\n");

    out.push_str("typedef struct { uint32_t rva; uint8_t kind; uint16_t mod_idx; } RtReloc;\n");
    out.push_str("static const RtReloc g_relocs[] = {\n");
    if module.loaded_modules.is_empty() {
        for r in &module.relocations {
            let kind = match r.kind {
                RelocationKind::Dir64 => 10,
                RelocationKind::HighLow => 3,
                _ => continue,
            };
            writeln!(out, "    {{ 0x{:x}u, {}, 0u }},", r.rva, kind).unwrap();
        }
    } else {
        for (mod_idx, m) in module.loaded_modules.iter().enumerate() {
            for r in &m.relocations {
                let kind = match r.kind {
                    RelocationKind::Dir64 => 10,
                    RelocationKind::HighLow => 3,
                    _ => continue,
                };
                writeln!(out, "    {{ 0x{:x}u, {}, {}u }},", r.rva, kind, mod_idx).unwrap();
            }
        }
    }
    out.push_str("    { 0u, 0, 0u }\n};\n\n");

    // Emit ASLR-safe sentinel table BEFORE API lowerings so GetProcAddress can return sentinels!
    let sentinel_count = module.iat_lowerings.len().max(1);
    writeln!(
        out,
        "static const uint8_t g_api_sentinels[{sentinel_count}] = {{0}};"
    )
    .unwrap();
    writeln!(
        out,
        "static const size_t g_api_sentinel_count = {};",
        module.iat_lowerings.len()
    )
    .unwrap();

    // Emit loaded module table and helpers when DynamicLoader or ProcessEnv is needed.
    if module.required_features.contains(&Feature::DynamicLoader)
        || module.required_features.contains(&Feature::ProcessEnv)
    {
        out.push_str("#define RT_KERNEL32_MOD_HANDLE 0x4B45524E454C3332ULL\n");
        out.push_str("typedef struct { const char *name; uint32_t rva_offset; uint32_t image_size; } RtLoadedMod;\n");
        out.push_str("static const RtLoadedMod g_loaded_modules[] = {\n");
        for m in &module.loaded_modules {
            writeln!(
                out,
                "    {{ \"{}\", 0x{:x}u, 0x{:x}u }},",
                escape_c_str(&m.name),
                m.rva_offset,
                m.image_size
            )
            .unwrap();
        }
        out.push_str("    { NULL, 0u, 0u }\n};\n");
        out.push_str(
            "static uint64_t rt_find_loaded_module(const char *name) {\n\
    if (!name || !*name) return g_image_base;\n\
    const char *base = name;\n\
    for (const char *p = name; *p; p++) if (*p == '/' || *p == '\\\\') base = p + 1;\n\
    size_t blen = strlen(base);\n\
    for (size_t i = 0; g_loaded_modules[i].name != NULL; i++) {\n\
        const char *m = g_loaded_modules[i].name;\n\
        if (strcasecmp(base, m) == 0) return g_image_base + g_loaded_modules[i].rva_offset;\n\
        size_t mlen = strlen(m);\n\
        if (mlen > 4 && strcasecmp(m + mlen - 4, \".dll\") == 0 && blen == mlen - 4 && strncasecmp(base, m, blen) == 0) {\n\
            return g_image_base + g_loaded_modules[i].rva_offset;\n\
        }\n\
    }\n\
    if (strcasecmp(base, \"kernel32\") == 0 || strcasecmp(base, \"kernel32.dll\") == 0\n\
        || strcasecmp(base, \"kernelbase\") == 0 || strcasecmp(base, \"kernelbase.dll\") == 0\n\
        || strncasecmp(base, \"api-ms-win-core-\", 16) == 0) return RT_KERNEL32_MOD_HANDLE;\n\
    return 0;\n\
}\n\
static uint64_t rt_find_module_by_address(uint64_t addr) {\n\
    if (addr < g_image_base || addr >= g_image_base + g_pe_image_size) return 0;\n\
    uint32_t rel = (uint32_t)(addr - g_image_base);\n\
    for (size_t i = 0; g_loaded_modules[i].name != NULL; i++) {\n\
        uint32_t start = g_loaded_modules[i].rva_offset;\n\
        uint32_t end = start + g_loaded_modules[i].image_size;\n\
        if (rel >= start && rel < end) return g_image_base + start;\n\
    }\n\
    return 0;\n\
}\n\n",
        );
    }

    // Emit name->sentinel and companion DLL export lookup tables for GetProcAddress if DynamicLoader is needed.
    if module.required_features.contains(&Feature::DynamicLoader) {
        out.push_str("typedef struct { const char *name; size_t idx; } RtApiNameEntry;\n");
        out.push_str("static const RtApiNameEntry g_api_name_table[] = {\n");
        for (idx, imp) in module.iat_lowerings.values().enumerate() {
            if !imp.is_stub {
                writeln!(out, "    {{ \"{}\", {idx} }},", escape_c_str(&imp.symbol)).unwrap();
            }
        }
        out.push_str("    { NULL, 0 }\n};\n");

        out.push_str("typedef struct { uint32_t mod_offset; const char *name; uint32_t ordinal; uint32_t target_rva; } RtDllExport;\n");
        out.push_str("static const RtDllExport g_dll_exports[] = {\n");
        for m in &module.loaded_modules {
            for exp in &m.exports {
                let name_lit = match &exp.name {
                    Some(n) => format!("\"{}\"", escape_c_str(n)),
                    None => "NULL".to_string(),
                };
                writeln!(
                    out,
                    "    {{ 0x{:x}u, {}, {}u, 0x{:x}u }},",
                    m.rva_offset, name_lit, exp.ordinal, exp.target_rva
                )
                .unwrap();
            }
        }
        out.push_str("    { 0u, NULL, 0u, 0u }\n};\n\n");
    }

    // Emit selective minimal per-feature native glue.
    let f = &module.required_features;
    let needs_utf16 = f.contains(&Feature::FileIo)
        || f.contains(&Feature::GuiAlerts)
        || f.contains(&Feature::GuiWindowing)
        || f.contains(&Feature::Registry)
        || f.contains(&Feature::Locale)
        || f.contains(&Feature::ProcessEnv)
        || f.contains(&Feature::Console)
        || f.contains(&Feature::DynamicLoader);
    let needs_path_map = f.contains(&Feature::FileIo) || f.contains(&Feature::ProcessEnv);

    if needs_utf16 {
        out.push_str(glue::GLUE_UTF16_C);
    }
    if needs_path_map {
        out.push_str(glue::GLUE_PATH_MAP_C);
    }
    if f.contains(&Feature::StdIoHandles) || f.contains(&Feature::FileIo) {
        out.push_str(glue::GLUE_FILE_IO_C);
    }
    if f.contains(&Feature::FileMapping) {
        out.push_str(glue::GLUE_FILE_MAPPING_C);
    }
    if f.contains(&Feature::Console) {
        out.push_str(glue::GLUE_CONSOLE_C);
    }
    if f.contains(&Feature::ProcessEnv) {
        out.push_str(glue::GLUE_PROCESS_ENV_C);
    }
    if f.contains(&Feature::Locale) {
        out.push_str(glue::GLUE_LOCALE_C);
    }
    if f.contains(&Feature::GuiAlerts) {
        out.push_str(glue::GLUE_GUI_ALERTS_C);
    }
    if f.contains(&Feature::GuiWindowing) {
        out.push_str(gui_glue::GLUE_GUI_WINDOWING_C);
    }
    if f.contains(&Feature::Registry) {
        out.push_str(registry_glue::GLUE_REGISTRY_C);
    }
    if f.contains(&Feature::SyncPrimitives) {
        out.push_str(glue::GLUE_SYNC_C);
    }
    if f.contains(&Feature::Threading) {
        out.push_str(glue::GLUE_THREADING_C);
    }
    if f.contains(&Feature::Heap) {
        out.push_str(glue::GLUE_HEAP_C);
    }
    if f.contains(&Feature::DynamicLoader) {
        out.push_str(glue::GLUE_DYNAMIC_LOADER_C);
    }

    if module.architecture == Architecture::X86 {
        out.push_str(x86_bridge::X86_RUNTIME_C);
    }

    // Emit DLL detach finalizer called on normal return, ExitProcess, and CRT exit.
    let dll_inits: Vec<(u32, u32, &str)> = module
        .loaded_modules
        .iter()
        .filter_map(|m| {
            m.dll_main_rva
                .map(|rva| (m.rva_offset, rva, m.name.as_str()))
        })
        .collect();
    out.push_str("static int g_dll_init_count = 0;\n");
    out.push_str("static bool g_dll_detaching = false;\n");
    if dll_inits.is_empty() {
        out.push_str("static void rt_detach_dlls(void) {}\n\n");
    } else {
        out.push_str(
            "typedef struct { uint32_t mod_offset; void (*fn)(CpuState *); } RtDllInit;\n",
        );
        out.push_str("static const RtDllInit g_dll_inits[] = {\n");
        for &(mod_off, rva, _) in &dll_inits {
            writeln!(out, "    {{ 0x{mod_off:x}u, fn_{rva:x} }},").unwrap();
        }
        out.push_str("};\n");
        match module.architecture {
            Architecture::X64 => {
                out.push_str(
                    "static void rt_detach_dlls(void) {\n\
    if (g_dll_detaching || g_dll_init_count <= 0) return;\n\
    g_dll_detaching = true;\n\
    const size_t stack_size = 256 * 1024;\n\
    void *stk = mmap(NULL, stack_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);\n\
    if (stk == MAP_FAILED) return;\n\
    CpuState dc;\n\
    for (int i = g_dll_init_count - 1; i >= 0; i--) {\n\
        memset(&dc, 0, sizeof(dc));\n\
        dc.rsp = ((uint64_t)(uintptr_t)stk + stack_size - 0x100ULL) & ~0xFULL;\n\
        dc.rcx = g_image_base + g_dll_inits[i].mod_offset;\n\
        dc.rdx = 0ULL; /* DLL_PROCESS_DETACH */\n\
        dc.r8 = 1ULL;  /* process terminating */\n\
        dc.rsp -= 32; dc.rsp -= 8; wr64(dc.rsp, 0ULL);\n\
        g_dll_inits[i].fn(&dc);\n\
    }\n\
    munmap(stk, stack_size);\n\
}\n\n",
                );
            }
            Architecture::Arm64 => {
                out.push_str(
                    "static void rt_detach_dlls(void) {\n\
    if (g_dll_detaching || g_dll_init_count <= 0) return;\n\
    g_dll_detaching = true;\n\
    const size_t stack_size = 256 * 1024;\n\
    void *stk = mmap(NULL, stack_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);\n\
    if (stk == MAP_FAILED) return;\n\
    CpuState dc;\n\
    for (int i = g_dll_init_count - 1; i >= 0; i--) {\n\
        memset(&dc, 0, sizeof(dc));\n\
        dc.sp = ((uint64_t)(uintptr_t)stk + stack_size - 0x100ULL) & ~0xFULL;\n\
        dc.x[18] = rt_teb_base();\n\
        dc.x[0] = g_image_base + g_dll_inits[i].mod_offset;\n\
        dc.x[1] = 0ULL; /* DLL_PROCESS_DETACH */\n\
        dc.x[2] = 1ULL; /* process terminating */\n\
        dc.x[30] = 0ULL;\n\
        g_dll_inits[i].fn(&dc);\n\
    }\n\
    munmap(stk, stack_size);\n\
}\n\n",
                );
            }
            Architecture::X86 => {
                out.push_str(
                    "static void rt_detach_dlls(void) {\n\
    if (g_dll_detaching || g_dll_init_count <= 0) return;\n\
    g_dll_detaching = true;\n\
    const size_t stack_size = 64 * 1024;\n\
    uint32_t stk_va = rt_x86_alloc(stack_size, false);\n\
    uint32_t stk_top = stk_va ? (stk_va + (uint32_t)stack_size - 0x100u) : (RT_X86_STACK_TOP - 0x10000u);\n\
    CpuState dc;\n\
    for (int i = g_dll_init_count - 1; i >= 0; i--) {\n\
        memset(&dc, 0, sizeof(dc));\n\
        dc.rsp = (stk_top & ~0xFu) - 16u;\n\
        wr32_x86((uint32_t)dc.rsp, 0u);\n\
        wr32_x86((uint32_t)dc.rsp + 4u, g_x86_img_va + g_dll_inits[i].mod_offset);\n\
        wr32_x86((uint32_t)dc.rsp + 8u, 0u); /* DLL_PROCESS_DETACH */\n\
        wr32_x86((uint32_t)dc.rsp + 12u, 1u); /* process terminating */\n\
        g_dll_inits[i].fn(&dc);\n\
    }\n\
    if (stk_va) rt_x86_free(stk_va);\n\
}\n\n",
                );
            }
        }
    }

    // Emit each distinct imported lowering symbol once.
    let mut emitted: BTreeSet<String> = BTreeSet::new();
    for imp in module.iat_lowerings.values() {
        if !emitted.insert(imp.lowering_symbol.clone()) {
            continue;
        }
        if imp.is_stub {
            writeln!(
                out,
                "void {}(CpuState *c) {{\n    fprintf(stderr, \"[rosettost stub] %s!%s\\n\", \"{}\", \"{}\");\n    c->rax = 0;\n}}\n",
                imp.lowering_symbol,
                escape_c_str(&imp.dll),
                escape_c_str(&imp.symbol)
            )
            .unwrap();
        } else {
            apis::emit_known_api_fn(&mut out, &imp.lowering_symbol);
        }
        if module.architecture == Architecture::X86 {
            x86_bridge::emit_x86_api_wrapper(&mut out, &imp.lowering_symbol, imp.is_stub);
        }
    }

    // Indirect call and tail dispatchers (architecture-aware).
    match module.architecture {
        Architecture::X64 => {
            out.push_str(
                "void rt_call_indirect(CpuState *c, uint64_t target, uint64_t ret_va) {\n",
            );
            out.push_str("    uint64_t sent_base = (uint64_t)(uintptr_t)g_api_sentinels;\n");
            out.push_str("    if (g_api_sentinel_count > 0 && target >= sent_base && target < sent_base + g_api_sentinel_count) {\n");
            out.push_str("        switch (target - sent_base) {\n");
            for (idx, imp) in module.iat_lowerings.values().enumerate() {
                writeln!(
                    out,
                    "        case {idx}ULL: {}(c); return;",
                    imp.lowering_symbol
                )
                .unwrap();
            }
            out.push_str(
                "        default: rt_trap(\"unknown indirect API sentinel\");\n        }\n    }\n",
            );
            out.push_str(
                "    if (target < g_image_base || target >= g_image_base + g_pe_image_size) {\n",
            );
            out.push_str("        rt_trap(\"indirect call target outside guest image\");\n    }\n");
            out.push_str("    uint64_t rva = target - g_image_base;\n");
            out.push_str("    c->rsp -= 8; wr64(c->rsp, ret_va);\n");
            out.push_str("    switch (rva) {\n");
            for f in &module.functions {
                writeln!(out, "    case 0x{:x}ULL: {}(c); return;", f.rva, f.name).unwrap();
            }
            out.push_str("    default: { fprintf(stderr, \"[rosettost trap] unresolved indirect call target RVA 0x%llx (caller ret RVA 0x%llx)\\n\", (unsigned long long)rva, (unsigned long long)(ret_va - g_image_base)); _exit(125); }\n    }\n}\n\n");

            out.push_str("void rt_tail_indirect(CpuState *c, uint64_t target) {\n");
            out.push_str("    uint64_t sent_base = (uint64_t)(uintptr_t)g_api_sentinels;\n");
            out.push_str("    if (g_api_sentinel_count > 0 && target >= sent_base && target < sent_base + g_api_sentinel_count) {\n");
            out.push_str("        c->rsp += 8;\n");
            out.push_str("        switch (target - sent_base) {\n");
            for (idx, imp) in module.iat_lowerings.values().enumerate() {
                writeln!(
                    out,
                    "        case {idx}ULL: {}(c); return;",
                    imp.lowering_symbol
                )
                .unwrap();
            }
            out.push_str("        default: rt_trap(\"unknown indirect tail API sentinel\");\n        }\n    }\n");
            out.push_str(
                "    if (target < g_image_base || target >= g_image_base + g_pe_image_size) {\n",
            );
            out.push_str("        fprintf(stderr, \"[rosettost trap] indirect tail jump target 0x%llx outside guest image (ret RVA 0x%llx)\\n\", (unsigned long long)target, (unsigned long long)(rd64(c->rsp) - g_image_base)); _exit(125);\n    }\n");
            out.push_str("    uint64_t rva = target - g_image_base;\n");
            out.push_str("    switch (rva) {\n");
            for f in &module.functions {
                writeln!(out, "    case 0x{:x}ULL: {}(c); return;", f.rva, f.name).unwrap();
            }
            out.push_str("    default: { fprintf(stderr, \"[rosettost trap] unresolved indirect tail jump target RVA 0x%llx (ret RVA 0x%llx)\\n\", (unsigned long long)rva, (unsigned long long)(rd64(c->rsp) - g_image_base)); _exit(125); }\n    }\n}\n\n");
        }
        Architecture::Arm64 => {
            out.push_str(
                "void rt_call_indirect(CpuState *c, uint64_t target, uint64_t ret_va) {\n",
            );
            out.push_str("    uint64_t sent_base = (uint64_t)(uintptr_t)g_api_sentinels;\n");
            out.push_str("    if (g_api_sentinel_count > 0 && target >= sent_base && target < sent_base + g_api_sentinel_count) {\n");
            out.push_str("        switch (target - sent_base) {\n");
            for (idx, imp) in module.iat_lowerings.values().enumerate() {
                writeln!(
                    out,
                    "        case {idx}ULL: rt_arm64_call_api(c, {}); return;",
                    imp.lowering_symbol
                )
                .unwrap();
            }
            out.push_str("        default: rt_trap(\"unknown ARM64 indirect API sentinel\");\n        }\n    }\n");
            out.push_str(
                "    if (target < g_image_base || target >= g_image_base + g_pe_image_size) {\n",
            );
            out.push_str(
                "        rt_trap(\"ARM64 indirect call target outside guest image\");\n    }\n",
            );
            out.push_str("    c->x[30] = ret_va;\n");
            out.push_str("    uint64_t rva = target - g_image_base;\n");
            out.push_str("    switch (rva) {\n");
            for f in &module.functions {
                writeln!(out, "    case 0x{:x}ULL: {}(c); return;", f.rva, f.name).unwrap();
            }
            out.push_str(
                "    default: rt_trap(\"ARM64 unresolved indirect call target\");\n    }\n}\n\n",
            );

            out.push_str("void rt_tail_indirect(CpuState *c, uint64_t target) {\n");
            out.push_str("    uint64_t sent_base = (uint64_t)(uintptr_t)g_api_sentinels;\n");
            out.push_str("    if (g_api_sentinel_count > 0 && target >= sent_base && target < sent_base + g_api_sentinel_count) {\n");
            out.push_str("        switch (target - sent_base) {\n");
            for (idx, imp) in module.iat_lowerings.values().enumerate() {
                writeln!(
                    out,
                    "        case {idx}ULL: rt_arm64_call_api(c, {}); return;",
                    imp.lowering_symbol
                )
                .unwrap();
            }
            out.push_str("        default: rt_trap(\"unknown ARM64 indirect tail API sentinel\");\n        }\n    }\n");
            out.push_str(
                "    if (target < g_image_base || target >= g_image_base + g_pe_image_size) {\n",
            );
            out.push_str(
                "        rt_trap(\"ARM64 indirect tail target outside guest image\");\n    }\n",
            );
            out.push_str("    uint64_t rva = target - g_image_base;\n");
            out.push_str("    switch (rva) {\n");
            for f in &module.functions {
                writeln!(out, "    case 0x{:x}ULL: {}(c); return;", f.rva, f.name).unwrap();
            }
            out.push_str(
                "    default: rt_trap(\"ARM64 unresolved indirect tail target\");\n    }\n}\n\n",
            );
        }
        Architecture::X86 => {
            out.push_str(
                "void rt_call_indirect(CpuState *c, uint64_t target, uint64_t ret_va) {\n",
            );
            out.push_str("    uint32_t t32 = (uint32_t)target;\n");
            out.push_str("    if (g_api_sentinel_count > 0 && t32 >= RT_X86_SENTINEL_VA && t32 < RT_X86_SENTINEL_VA + (uint32_t)g_api_sentinel_count) {\n");
            out.push_str("        switch (t32 - RT_X86_SENTINEL_VA) {\n");
            for (idx, imp) in module.iat_lowerings.values().enumerate() {
                writeln!(
                    out,
                    "        case {idx}u: x86_{}(c); return;",
                    imp.lowering_symbol
                )
                .unwrap();
            }
            out.push_str("        default: rt_trap(\"unknown x86 indirect API sentinel\");\n        }\n    }\n");
            out.push_str("    if (t32 < g_x86_img_va || t32 >= g_x86_img_va + (uint32_t)g_pe_image_size) {\n");
            out.push_str(
                "        rt_trap(\"x86 indirect call target outside guest image\");\n    }\n",
            );
            out.push_str("    uint32_t rva = t32 - g_x86_img_va;\n");
            out.push_str("    c->rsp = (uint32_t)(c->rsp - 4u); wr32_x86((uint32_t)c->rsp, (uint32_t)ret_va);\n");
            out.push_str("    switch (rva) {\n");
            for f in &module.functions {
                writeln!(out, "    case 0x{:x}u: {}(c); return;", f.rva, f.name).unwrap();
            }
            out.push_str(
                "    default: rt_trap(\"x86 unresolved indirect call target\");\n    }\n}\n\n",
            );

            out.push_str("void rt_tail_indirect(CpuState *c, uint64_t target) {\n");
            out.push_str("    uint32_t t32 = (uint32_t)target;\n");
            out.push_str("    if (g_api_sentinel_count > 0 && t32 >= RT_X86_SENTINEL_VA && t32 < RT_X86_SENTINEL_VA + (uint32_t)g_api_sentinel_count) {\n");
            out.push_str("        c->rsp = (uint32_t)(c->rsp + 4u);\n");
            out.push_str("        switch (t32 - RT_X86_SENTINEL_VA) {\n");
            for (idx, imp) in module.iat_lowerings.values().enumerate() {
                writeln!(
                    out,
                    "        case {idx}u: x86_{}(c); return;",
                    imp.lowering_symbol
                )
                .unwrap();
            }
            out.push_str("        default: rt_trap(\"unknown x86 indirect tail API sentinel\");\n        }\n    }\n");
            out.push_str("    if (t32 < g_x86_img_va || t32 >= g_x86_img_va + (uint32_t)g_pe_image_size) {\n");
            out.push_str(
                "        rt_trap(\"x86 indirect tail target outside guest image\");\n    }\n",
            );
            out.push_str("    uint32_t rva = t32 - g_x86_img_va;\n");
            out.push_str("    switch (rva) {\n");
            for f in &module.functions {
                writeln!(out, "    case 0x{:x}u: {}(c); return;", f.rva, f.name).unwrap();
            }
            out.push_str(
                "    default: rt_trap(\"x86 unresolved indirect tail target\");\n    }\n}\n\n",
            );
        }
    }

    // Native entry point `main`.
    out.push_str("int main(int argc, char **argv) {\n");
    out.push_str("    rt_install_crash_handler();\n");
    if module.required_features.contains(&Feature::ProcessEnv) {
        out.push_str("    rt_init_cmdline(argc, argv);\n");
    } else {
        out.push_str("    (void)argc; (void)argv;\n");
    }

    if module.architecture == Architecture::X86 {
        out.push_str("    g_x86_mem = (uint8_t*)mmap(NULL, RT_X86_ARENA_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);\n");
        out.push_str(
            "    if (g_x86_mem == MAP_FAILED) { perror(\"mmap x86 arena\"); return 1; }\n",
        );
        out.push_str("    if ((uint64_t)g_x86_img_va + g_pe_image_size > RT_X86_HEAP_VA) { fprintf(stderr, \"x86 image too large for arena\\n\"); return 1; }\n");
        out.push_str("    memcpy(g_x86_mem + g_x86_img_va, g_pe_image_bytes, g_pe_image_size);\n");
        out.push_str("    g_image_base = (uint64_t)(uintptr_t)(g_x86_mem + g_x86_img_va);\n");
        out.push_str("    wr32_x86(RT_X86_TEB_VA + 0x18u, RT_X86_TEB_VA);\n");
        if module.required_features.contains(&Feature::ProcessEnv) {
            out.push_str("    if (g_cmdline_a) { size_t n = strlen(g_cmdline_a) + 1; g_x86_cmdline_a_va = rt_x86_alloc(n, false); if (g_x86_cmdline_a_va) memcpy(g_x86_mem + g_x86_cmdline_a_va, g_cmdline_a, n); }\n");
            out.push_str("    if (g_cmdline_w) { size_t n = 0; while (g_cmdline_w[n]) n++; size_t bytes = (n + 1) * 2; g_x86_cmdline_w_va = rt_x86_alloc(bytes, false); if (g_x86_cmdline_w_va) memcpy(g_x86_mem + g_x86_cmdline_w_va, g_cmdline_w, bytes); }\n");
        }
        out.push_str("    for (size_t i = 0; g_relocs[i].kind != 0; i++) {\n");
        out.push_str("        uint16_t m = g_relocs[i].mod_idx;\n");
        out.push_str("        uint32_t mod_va = g_x86_img_va + g_mod_meta[m].rva_offset;\n");
        out.push_str("        int32_t reloc_delta = (int32_t)(mod_va - (uint32_t)g_mod_meta[m].preferred_base);\n");
        out.push_str("        uint32_t addr = mod_va + g_relocs[i].rva;\n");
        out.push_str("        if (g_relocs[i].kind == 3) wr32_x86(addr, (uint32_t)((int32_t)rd32_x86(addr) + reloc_delta));\n");
        out.push_str("    }\n");
        for (idx, (&iat_rva, _)) in module.iat_lowerings.iter().enumerate() {
            writeln!(
                out,
                "    wr32_x86(g_x86_img_va + 0x{iat_rva:x}u, RT_X86_SENTINEL_VA + {idx}u);"
            )
            .unwrap();
        }
        for (&iat_rva, &target_rva) in &module.iat_patches {
            writeln!(
                out,
                "    wr32_x86(g_x86_img_va + 0x{iat_rva:x}u, g_x86_img_va + 0x{target_rva:x}u);"
            )
            .unwrap();
        }
        out.push_str("    CpuState cpu; memset(&cpu, 0, sizeof(cpu));\n");
        out.push_str("    cpu.rsp = RT_X86_STACK_TOP;\n");
        for (init_idx, &(mod_off, dll_main_rva, dll_name)) in dll_inits.iter().enumerate() {
            writeln!(
                out,
                "    cpu.rsp = (uint32_t)(cpu.rsp - 16u); wr32_x86((uint32_t)cpu.rsp, 0u); wr32_x86((uint32_t)cpu.rsp + 4u, g_x86_img_va + 0x{mod_off:x}u); wr32_x86((uint32_t)cpu.rsp + 8u, 1u); wr32_x86((uint32_t)cpu.rsp + 12u, 1u);"
            )
            .unwrap();
            writeln!(out, "    fn_{dll_main_rva:x}(&cpu);").unwrap();
            writeln!(
                out,
                "    if ((uint32_t)cpu.rax == 0u) {{ fprintf(stderr, \"[rosettost] DllMain failed for %s\\n\", \"{}\"); rt_detach_dlls(); return 1; }}",
                escape_c_str(dll_name)
            )
            .unwrap();
            writeln!(out, "    g_dll_init_count = {};", init_idx + 1).unwrap();
        }
        out.push_str("    cpu.rsp = (uint32_t)(cpu.rsp - 4u); wr32_x86((uint32_t)cpu.rsp, 0u);\n");
        writeln!(out, "    fn_{:x}(&cpu);", module.entry_point_rva).unwrap();
        out.push_str("    int exit_code = (int)(uint32_t)cpu.rax;\n");
        out.push_str("    rt_detach_dlls();\n");
        out.push_str("    return exit_code;\n}\n");
        return out;
    }

    out.push_str(
        "    void *img = mmap(NULL, g_pe_image_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);\n",
    );
    out.push_str("    if (img == MAP_FAILED) { perror(\"mmap image\"); return 1; }\n");
    out.push_str("    memcpy(img, g_pe_image_bytes, g_pe_image_size);\n");
    out.push_str("    g_image_base = (uint64_t)(uintptr_t)img;\n");
    out.push_str("    for (size_t i = 0; g_relocs[i].kind != 0; i++) {\n");
    out.push_str("        uint16_t m = g_relocs[i].mod_idx;\n");
    out.push_str("        uint64_t mod_base = g_image_base + g_mod_meta[m].rva_offset;\n");
    out.push_str(
        "        int64_t reloc_delta = (int64_t)(mod_base - g_mod_meta[m].preferred_base);\n",
    );
    out.push_str("        uint64_t addr = mod_base + g_relocs[i].rva;\n");
    out.push_str("        if (g_relocs[i].kind == 10) wr64(addr, (uint64_t)((int64_t)rd64(addr) + reloc_delta));\n");
    out.push_str("        else if (g_relocs[i].kind == 3) wr32(addr, (uint32_t)((int32_t)rd32(addr) + (int32_t)reloc_delta));\n");
    out.push_str("    }\n");

    for (idx, (&iat_rva, _)) in module.iat_lowerings.iter().enumerate() {
        writeln!(
            out,
            "    wr64(g_image_base + 0x{iat_rva:x}ULL, (uint64_t)(uintptr_t)&g_api_sentinels[{idx}]);"
        )
        .unwrap();
    }
    for (&iat_rva, &target_rva) in &module.iat_patches {
        writeln!(
            out,
            "    wr64(g_image_base + 0x{iat_rva:x}ULL, g_image_base + 0x{target_rva:x}ULL);"
        )
        .unwrap();
    }

    out.push_str("    const size_t stack_size = 8 * 1024 * 1024;\n");
    out.push_str(
        "    void *stack = mmap(NULL, stack_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);\n",
    );
    out.push_str("    if (stack == MAP_FAILED) { perror(\"mmap stack\"); return 1; }\n");
    out.push_str("    CpuState cpu;\n");
    out.push_str("    memset(&cpu, 0, sizeof(cpu));\n");

    if module.architecture == Architecture::Arm64 {
        out.push_str(
            "    cpu.sp = ((uint64_t)(uintptr_t)stack + stack_size - 0x100ULL) & ~0xFULL;\n",
        );
        out.push_str("    cpu.x[18] = rt_teb_base();\n");
        for (init_idx, &(mod_off, dll_main_rva, dll_name)) in dll_inits.iter().enumerate() {
            writeln!(
                out,
                "    cpu.x[0] = g_image_base + 0x{mod_off:x}ULL; cpu.x[1] = 1ULL; cpu.x[2] = 1ULL; cpu.x[30] = 0ULL;"
            )
            .unwrap();
            writeln!(out, "    fn_{dll_main_rva:x}(&cpu);").unwrap();
            writeln!(
                out,
                "    if ((uint32_t)cpu.x[0] == 0u) {{ fprintf(stderr, \"[rosettost] DllMain failed for %s\\n\", \"{}\"); rt_detach_dlls(); return 1; }}",
                escape_c_str(dll_name)
            )
            .unwrap();
            writeln!(out, "    g_dll_init_count = {};", init_idx + 1).unwrap();
        }
        out.push_str("    cpu.x[0] = 0; cpu.x[1] = 0; cpu.x[2] = 0; cpu.x[30] = 0;\n");
        writeln!(out, "    fn_{:x}(&cpu);", module.entry_point_rva).unwrap();
        out.push_str("    int exit_code = (int)(uint32_t)cpu.x[0];\n");
        out.push_str("    rt_detach_dlls();\n");
        out.push_str("    return exit_code;\n}\n");
        return out;
    }

    out.push_str("    cpu.rsp = ((uint64_t)(uintptr_t)stack + stack_size - 0x100ULL) & ~0xFULL;\n");

    // Initialize statically linked companion DLLs in topological order (`DllMain(..., DLL_PROCESS_ATTACH, (LPVOID)1)`).
    for (init_idx, &(mod_off, dll_main_rva, dll_name)) in dll_inits.iter().enumerate() {
        writeln!(
            out,
            "    cpu.rcx = g_image_base + 0x{mod_off:x}ULL; cpu.rdx = 1ULL; cpu.r8 = 1ULL;"
        )
        .unwrap();
        out.push_str("    cpu.rsp -= 32; cpu.rsp -= 8; wr64(cpu.rsp, 0ULL);\n");
        writeln!(out, "    fn_{dll_main_rva:x}(&cpu);").unwrap();
        out.push_str("    cpu.rsp += 32;\n");
        writeln!(
            out,
            "    if ((uint32_t)cpu.rax == 0u) {{ fprintf(stderr, \"[rosettost] DllMain failed for %s\\n\", \"{}\"); rt_detach_dlls(); return 1; }}",
            escape_c_str(dll_name)
        )
        .unwrap();
        writeln!(out, "    g_dll_init_count = {};", init_idx + 1).unwrap();
    }
    out.push_str("    cpu.rax = 0; cpu.rcx = 0; cpu.rdx = 0; cpu.r8 = 0; cpu.r9 = 0;\n");
    out.push_str("    cpu.rsp -= 8; wr64(cpu.rsp, 0ULL);\n");
    writeln!(out, "    fn_{:x}(&cpu);", module.entry_point_rva).unwrap();
    out.push_str("    int exit_code = (int)(uint32_t)cpu.rax;\n");
    out.push_str("    rt_detach_dlls();\n");
    out.push_str("    return exit_code;\n}\n");
    out
}

fn make_scratch_dir() -> Result<PathBuf, std::io::Error> {
    let seq = SCRATCH_COUNTER.fetch_add(1, Ordering::Relaxed);
    let pid = std::process::id();
    let mut builder = fs::DirBuilder::new();
    #[cfg(unix)]
    {
        use std::os::unix::fs::DirBuilderExt;
        builder.mode(0o700);
    }
    for attempt in 0..1000u32 {
        let dir = std::env::temp_dir().join(format!("rosettost-build-{pid}-{seq}-{attempt}"));
        match builder.create(&dir) {
            Ok(()) => return Ok(dir),
            Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => continue,
            Err(e) => return Err(e),
        }
    }
    Err(std::io::Error::new(
        std::io::ErrorKind::AlreadyExists,
        "failed to create private scratch build directory",
    ))
}

fn collect_frameworks(features: &BTreeSet<Feature>) -> Vec<&'static str> {
    let mut fws = BTreeSet::new();
    for feat in features {
        for &fw in feat.macos_frameworks() {
            fws.insert(fw);
        }
    }
    fws.into_iter().collect()
}

fn ensure_app_extension(path: &Path) -> PathBuf {
    if path.extension().is_some_and(|e| e == "app") {
        path.to_path_buf()
    } else {
        let mut os = path.as_os_str().to_os_string();
        os.push(".app");
        PathBuf::from(os)
    }
}

fn escape_xml(s: &str) -> String {
    let mut out = String::with_capacity(s.len());
    for c in s.chars() {
        match c {
            '&' => out.push_str("&amp;"),
            '<' => out.push_str("&lt;"),
            '>' => out.push_str("&gt;"),
            '"' => out.push_str("&quot;"),
            '\'' => out.push_str("&apos;"),
            _ => out.push(c),
        }
    }
    out
}

fn write_info_plist(
    bundle_dir: &Path,
    app_name: &str,
    subsystem: Subsystem,
) -> Result<(), std::io::Error> {
    let bundle_id_slug: String = app_name
        .chars()
        .map(|c| {
            if c.is_ascii_alphanumeric() {
                c.to_ascii_lowercase()
            } else {
                '-'
            }
        })
        .collect();
    let app_name_xml = escape_xml(app_name);
    let background_entry = if matches!(subsystem, Subsystem::Console) {
        "    <key>LSUIElement</key>\n    <true/>\n"
    } else {
        ""
    };
    let plist = format!(
        r#"<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleDevelopmentRegion</key>
    <string>en</string>
    <key>CFBundleExecutable</key>
    <string>{app_name_xml}</string>
    <key>CFBundleIdentifier</key>
    <string>dev.rosettost.app.{bundle_id_slug}</string>
    <key>CFBundleInfoDictionaryVersion</key>
    <string>6.0</string>
    <key>CFBundleName</key>
    <string>{app_name_xml}</string>
    <key>CFBundlePackageType</key>
    <string>APPL</string>
    <key>CFBundleShortVersionString</key>
    <string>0.1.0</string>
    <key>CFBundleVersion</key>
    <string>1</string>
    <key>LSMinimumSystemVersion</key>
    <string>13.0</string>
    <key>NSHighResolutionCapable</key>
    <true/>
{background_entry}</dict>
</plist>
"#
    );
    fs::write(bundle_dir.join("Contents").join("Info.plist"), plist)
}

fn escape_c_str(s: &str) -> String {
    let mut out = String::with_capacity(s.len());
    for c in s.chars() {
        match c {
            '\\' => out.push_str("\\\\"),
            '"' => out.push_str("\\\""),
            '\n' => out.push_str("\\n"),
            '\r' => out.push_str("\\r"),
            _ => out.push(c),
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;
    use rosettost_ir::LiftedFunction;

    fn lifted(rva: u32, body: &[&str]) -> LiftedFunction {
        LiftedFunction {
            rva,
            name: format!("fn_{rva:x}"),
            body_statements: body.iter().map(|s| s.to_string()).collect(),
            label_rvas: Vec::new(),
        }
    }

    #[test]
    fn scan_counts_translation_gaps_but_not_guest_traps() {
        let functions = vec![
            lifted(
                0x1000,
                &[
                    "c->rax = 1;",
                    "rt_trap(\"unimplemented x64 instruction at RVA 0x1004: vmovdqu ymm0,[rax]\");",
                    "rt_trap(\"unimplemented x64 instruction at RVA 0x1008: lock cmpxchg16b [rcx]\");",
                    "if (c->zf) rt_trap(\"unresolved conditional branch target 0x9000\");",
                ],
            ),
            lifted(
                0x2000,
                &[
                    // Guest-requested traps are intentional and are not counted.
                    "rt_trap(\"guest trap at RVA 0x2000: int3\");",
                    "rt_trap(\"guest int 0x29\");",
                    "rt_trap(\"ARM64 BRK at RVA 0x2004\");",
                ],
            ),
            lifted(
                0x3000,
                &[
                    "rt_trap(\"unsupported ARM64 instruction 0x1e602820 at RVA 0x3000\");",
                    "rt_trap(\"unimplemented x64 instruction at RVA 0x3004: vmovdqu ymm1,[rdx]\");",
                ],
            ),
        ];
        let sites = scan_functions(&functions);
        assert_eq!(sites.total_sites, 5);
        assert_eq!(sites.functions, 2);
        assert_eq!(
            sites.by_mnemonic,
            vec![
                ("vmovdqu".to_string(), 2),
                ("(unresolved branch target)".to_string(), 1),
                ("ARM64 SIMD/FP data-processing".to_string(), 1),
                ("lock cmpxchg16b".to_string(), 1),
            ]
        );
        assert_eq!(
            sites.top_summary(2),
            "vmovdqu ×2, (unresolved branch target) ×1, 2 more"
        );
    }

    #[test]
    fn scan_of_clean_code_is_empty() {
        let sites = scan_functions(&[lifted(0x1000, &["c->rax = 0;", "return;"])]);
        assert!(sites.is_empty());
        assert_eq!(sites.functions, 0);
    }
}
