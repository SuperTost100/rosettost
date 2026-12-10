mod apis;
mod arm64_glue;
mod bcrypt_glue;
mod build;
mod comm_glue;
mod console_ui_glue;
mod crt_glue;
mod eh_glue;
mod files_glue;
mod glue;
mod gui_glue;
mod idn_glue;
mod iphlp_rpc_glue;
mod kuser_glue;
mod ldap_glue;
mod lifted_code;
mod loader_glue;
mod net_glue;
mod netapi_glue;
mod ole_shell_glue;
mod process_glue;
mod registry_glue;
mod resumable;
mod security_glue;
mod shlwapi_glue;
mod sync_glue;
mod sys_glue;
mod sysinfo_glue;
mod vcomp_glue;
mod winmisc_glue;
mod x64_simd_glue;
mod x86_bridge;
mod x86_custom;

use rosettost_ir::{Feature, LiftedFunction, TranslatedModule};
use rosettost_pe::{Architecture, RelocationKind, Subsystem};
use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;
use std::fs;
use std::io::{self, BufWriter, Write as _};
use std::ops::Range;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::{AtomicU64, Ordering};
use std::time::{Duration, Instant};
use thiserror::Error;

pub use build::CompileProgress;
pub use lifted_code::{LiftedCode, LiftedCodeWriter};

pub(crate) static SCRATCH_COUNTER: AtomicU64 = AtomicU64::new(0);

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
    /// How the clang step went; all zero for `CompileTarget::EmitOnly`.
    pub stats: BuildStats,
}

/// Size and duration of the clang step.
#[derive(Debug, Clone, Copy, Default)]
pub struct BuildStats {
    /// Translation units compiled.
    pub units: usize,
    /// Parallel clang workers.
    pub jobs: usize,
    pub compile_time: Duration,
    pub link_time: Duration,
    /// Ad-hoc signing of the `.app` bundle; zero for other targets.
    pub sign_time: Duration,
}

/// What [`build_output_with_progress`] is doing.
#[derive(Debug, Clone, Copy)]
pub enum BuildProgress {
    /// Sent once before the first unit starts and again after each unit.
    Compiling(CompileProgress),
    Linking,
    Signing,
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

fn scan_functions(functions: &[LiftedFunction]) -> UnsupportedSites {
    let mut scanner = SiteScanner::default();
    for f in functions {
        scanner.add(f);
    }
    scanner.finish()
}

/// [`scan_unsupported_sites`] one function at a time, for functions that are not kept.
#[derive(Debug, Default)]
pub struct SiteScanner {
    counts: BTreeMap<String, usize>,
    total_sites: usize,
    functions: usize,
}

impl SiteScanner {
    pub fn add(&mut self, f: &LiftedFunction) {
        let mut in_fn = 0usize;
        for stmt in &f.body_statements {
            for (pos, _) in stmt.match_indices("rt_trap(\"") {
                let msg = &stmt[pos + "rt_trap(\"".len()..];
                let msg = msg.split("\")").next().unwrap_or(msg);
                if let Some(group) = classify_trap_message(msg) {
                    *self.counts.entry(group).or_default() += 1;
                    in_fn += 1;
                }
            }
        }
        if in_fn > 0 {
            self.functions += 1;
            self.total_sites += in_fn;
        }
    }

    pub fn finish(self) -> UnsupportedSites {
        let mut by_mnemonic: Vec<(String, usize)> = self.counts.into_iter().collect();
        by_mnemonic.sort_by(|a, b| b.1.cmp(&a.1).then_with(|| a.0.cmp(&b.0)));
        UnsupportedSites {
            total_sites: self.total_sites,
            functions: self.functions,
            by_mnemonic,
        }
    }
}

/// The lifted functions codegen emits: the module's own, or the ones written to a
/// [`LiftedCode`] file while lifting, in which case `TranslatedModule::functions` is empty.
#[derive(Clone, Copy)]
enum Functions<'a> {
    InModule(&'a [LiftedFunction]),
    Written(&'a LiftedCode),
}

impl<'a> Functions<'a> {
    fn len(self) -> usize {
        match self {
            Functions::InModule(f) => f.len(),
            Functions::Written(code) => code.len(),
        }
    }

    /// Each function's RVA and C name, in emission order.
    fn rvas_and_names(self) -> Vec<(u32, &'a str)> {
        match self {
            Functions::InModule(f) => f.iter().map(|f| (f.rva, f.name.as_str())).collect(),
            Functions::Written(code) => code
                .functions
                .iter()
                .map(|f| (f.rva, f.name.as_str()))
                .collect(),
        }
    }

    /// Each function's C name and resume points (see `LiftedFunction::resume_points`).
    fn resume_points(self) -> Vec<(&'a str, &'a [(u32, u32)])> {
        match self {
            Functions::InModule(f) => f
                .iter()
                .map(|f| (f.name.as_str(), f.resume_points.as_slice()))
                .collect(),
            Functions::Written(code) => code
                .functions
                .iter()
                .map(|f| (f.name.as_str(), f.resume_points.as_slice()))
                .collect(),
        }
    }

    /// Bytes of C each function emits.
    fn emitted_lens(self) -> Vec<u64> {
        match self {
            Functions::InModule(f) => f.iter().map(emitted_len).collect(),
            Functions::Written(code) => code.functions.iter().map(|f| f.len).collect(),
        }
    }

    /// Writes the C of the functions in `range`.
    fn write_c(self, range: Range<usize>, out: &mut dyn io::Write) -> io::Result<()> {
        match self {
            Functions::InModule(f) => f[range].iter().try_for_each(|f| write_function(out, f)),
            Functions::Written(code) => code.copy_to(range, out),
        }
    }

    /// Whether any function reads or writes the ARM64 FPSR.
    fn touches_fpsr(self) -> bool {
        match self {
            Functions::InModule(f) => f.iter().any(lifted_code::touches_fpsr),
            Functions::Written(code) => code.touches_fpsr,
        }
    }
}

/// Maps one `rt_trap` message to the group it is reported under, or `None` when the trap
/// is not a translation gap. The message prefixes match the ones in `rosettost-lift`.
fn classify_trap_message(msg: &str) -> Option<String> {
    for prefix in [
        "unimplemented x64 instruction at RVA ",
        "unsupported register at RVA ",
        "unsupported x87 load at RVA ",
        "unsupported x87 store at RVA ",
        "unsupported x86 instruction at RVA ",
    ] {
        if let Some(rest) = msg.strip_prefix(prefix) {
            let instr = rest.split_once(": ").map(|(_, i)| i).unwrap_or("");
            return Some(x86_mnemonic(instr));
        }
    }
    for prefix in [
        "unsupported ARM64 instruction 0x",
        "unsupported ARM64 SIMD/FP instruction 0x",
    ] {
        if let Some(rest) = msg.strip_prefix(prefix) {
            let hex = rest.split_whitespace().next().unwrap_or("");
            let word = u32::from_str_radix(hex, 16).unwrap_or(0);
            return Some(arm64_encoding_class(word));
        }
    }
    if msg.starts_with("ARM64 unsupported dp1") {
        return Some("ARM64 data-processing (1 source)".to_string());
    }
    if msg.starts_with("ARM64 unsupported atomic")
        || msg.starts_with("ARM64 unsupported exclusive/atomic")
    {
        return Some("ARM64 atomic/exclusive".to_string());
    }
    if msg.starts_with("ARM64 unsupported system register access") {
        return Some("ARM64 system register access".to_string());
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

/// AArch64 encoding group (bits 28:25) and, where the group is large, the encoding class
/// inside it from the Arm ARM's decode tables, used because ARM64 trap messages carry the raw
/// instruction word rather than a mnemonic: "ARM64 SIMD/FP data-processing (crypto AES)".
fn arm64_encoding_class(w: u32) -> String {
    let op0 = (w >> 25) & 0xF;
    let (group, detail) = match op0 {
        0b1000 | 0b1001 => ("data-processing (immediate)", String::new()),
        0b1010 | 0b1011 => ("branch/exception/system", arm64_system_class(w).into()),
        0b0101 | 0b1101 => ("data-processing (register)", String::new()),
        0b0111 | 0b1111 => ("SIMD/FP data-processing", arm64_simd_class(w)),
        0b0100 | 0b0110 | 0b1100 | 0b1110 => ("load/store", arm64_load_store_class(w).into()),
        0b0010 => ("reserved/SME/SVE", "SVE".into()),
        0b0000 if (w >> 31) != 0 => ("reserved/SME/SVE", "SME".into()),
        0b0000 if (w >> 16) == 0 => ("reserved/SME/SVE", "UDF".into()),
        _ => ("reserved/SME/SVE", "unallocated".into()),
    };
    if detail.is_empty() {
        format!("ARM64 {group}")
    } else {
        format!("ARM64 {group} ({detail})")
    }
}

fn arm64_system_class(w: u32) -> &'static str {
    if (w & 0xFFD0_0000) == 0xD510_0000 {
        "system register"
    } else if (w & 0xFFD8_0000) == 0xD508_0000 {
        "SYS"
    } else if (w & 0xFFFF_F01F) == 0xD503_201F {
        "hint"
    } else if (w & 0xFFF8_F01F) == 0xD500_401F {
        "PSTATE"
    } else if (w & 0xFE00_0000) == 0xD600_0000 {
        "branch to register"
    } else if (w & 0xFF00_0000) == 0xD400_0000 {
        "exception"
    } else {
        ""
    }
}

fn arm64_load_store_class(w: u32) -> &'static str {
    if (w & 0xBFBF_0000) == 0x0C00_0000 || (w & 0xBFA0_0000) == 0x0C80_0000 {
        "SIMD multiple structures"
    } else if (w & 0xBF9F_0000) == 0x0D00_0000 || (w & 0xBF80_0000) == 0x0D80_0000 {
        "SIMD single structure"
    } else if (w & 0x3F00_0000) == 0x0800_0000 {
        "exclusive/ordered/CAS"
    } else if (w & 0x3F20_0C00) == 0x3820_0000 {
        "atomic memory operation"
    } else if (w & 0x3F20_0C00) == 0x1900_0000 {
        "RCpc unscaled"
    } else if (w & 0xFF20_0000) == 0xD920_0000 {
        "memory tags"
    } else if (w & 0x3A00_0000) == 0x2800_0000 {
        "pair"
    } else if (w & 0x3B00_0000) == 0x1800_0000 {
        "literal"
    } else {
        "register"
    }
}

fn arm64_simd_class(w: u32) -> String {
    if (w & 0xFF3E_0C00) == 0x4E28_0800 {
        return "crypto AES".into();
    }
    if (w & 0xFF20_8C00) == 0x5E00_0000 || (w & 0xFF3E_0C00) == 0x5E28_0800 {
        return "crypto SHA1/SHA256".into();
    }
    if (w & 0xFE00_0000) == 0xCE00_0000 {
        return "crypto SHA512/SHA3/SM3/SM4".into();
    }
    if (w & 0x5F00_0000) == 0x1E00_0000 {
        let half = (w >> 22) & 3 == 3;
        return if half { "scalar FP16" } else { "scalar FP" }.into();
    }
    if (w & 0x5F00_0000) == 0x1F00_0000 {
        return "scalar FP multiply-add".into();
    }
    let scalar = (w & 0xDF00_0000) == 0x5E00_0000 || (w & 0xDF00_0000) == 0x5F00_0000;
    if !scalar && (w & 0x9F00_0000) != 0x0E00_0000 && (w & 0x9F00_0000) != 0x0F00_0000 {
        return String::new();
    }
    // The vector and scalar encodings share their class fields; the masks ignore bit 28.
    let x = w & !0x1000_0000;
    let class = if (x & 0x9FF8_0400) == 0x0F00_0400 {
        "modified immediate"
    } else if (x & 0x9F80_0400) == 0x0F00_0400 {
        "shift by immediate"
    } else if (x & 0x9F00_0400) == 0x0F00_0000 {
        "by element"
    } else if (x & 0x9FE0_8400) == 0x0E00_0400 {
        "copy"
    } else if (x & 0x9F60_C400) == 0x0E40_0400 {
        "FP16 three-same"
    } else if (x & 0x9F7E_0C00) == 0x0E78_0800 {
        "FP16 two-register misc"
    } else if (x & 0x9F20_8400) == 0x0E00_8400 {
        "three-same extra (dot product, rounding doubling)"
    } else if (x & 0x9F20_0400) == 0x0E20_0400 {
        "three-same"
    } else if (x & 0x9F3E_0C00) == 0x0E30_0800 {
        "across lanes"
    } else if (x & 0x9F3E_0C00) == 0x0E20_0800 {
        "two-register misc"
    } else if (x & 0x9F20_0C00) == 0x0E20_0000 {
        "three-different"
    } else if (x & 0xBF20_8C00) == 0x0E00_0800 {
        "permute"
    } else if (x & 0xBFE0_8400) == 0x2E00_0000 {
        "extract"
    } else if (x & 0xBFE0_8C00) == 0x0E00_0000 {
        "table lookup"
    } else {
        "other"
    };
    match (scalar, class) {
        (true, "across lanes") => "scalar pairwise".to_string(),
        (true, _) => format!("scalar {class}"),
        (false, _) => format!("vector {class}"),
    }
}

/// Generates a single self-contained C file (used for `--emit-only` inspection).
pub fn emit_c_source(module: &TranslatedModule) -> String {
    let mut out = Vec::with_capacity(64 * 1024);
    write_c_source(module, Functions::InModule(&module.functions), &mut out)
        .expect("writing to memory");
    String::from_utf8(out).expect("the generated C is UTF-8")
}

/// What [`emit_c_source`] returns, written to `out` with the functions from `funcs`.
fn write_c_source(
    module: &TranslatedModule,
    funcs: Functions<'_>,
    out: &mut dyn io::Write,
) -> io::Result<()> {
    out.write_all(emit_common_header(module, funcs, true).as_bytes())?;
    write_image_c(module, true, out)?;
    out.write_all(emit_runtime_c(module, funcs, true).as_bytes())?;
    funcs.write_c(0..funcs.len(), out)
}

pub fn build_output(
    module: &TranslatedModule,
    output_path: &Path,
    target: CompileTarget,
) -> Result<EmitResult, CodegenError> {
    build_output_with_progress(module, output_path, target, &|_| {})
}

/// [`build_output`] that reports each step to `progress`, from the worker threads.
pub fn build_output_with_progress(
    module: &TranslatedModule,
    output_path: &Path,
    target: CompileTarget,
    progress: &(dyn Fn(BuildProgress) + Sync),
) -> Result<EmitResult, CodegenError> {
    build_functions(
        module,
        Functions::InModule(&module.functions),
        output_path,
        target,
        progress,
    )
}

/// [`build_output_with_progress`] for a module whose functions were lifted into `code`
/// (`lift_pe_to_sink` into a [`LiftedCodeWriter`]). The output is the same as for a module
/// that holds those functions.
pub fn build_output_from_code(
    module: &TranslatedModule,
    code: &LiftedCode,
    output_path: &Path,
    target: CompileTarget,
    progress: &(dyn Fn(BuildProgress) + Sync),
) -> Result<EmitResult, CodegenError> {
    build_functions(
        module,
        Functions::Written(code),
        output_path,
        target,
        progress,
    )
}

fn build_functions(
    module: &TranslatedModule,
    funcs: Functions<'_>,
    output_path: &Path,
    target: CompileTarget,
    progress: &(dyn Fn(BuildProgress) + Sync),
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
            let mut out = BufWriter::with_capacity(1 << 20, fs::File::create(&source_path)?);
            write_c_source(module, funcs, &mut out)?;
            out.flush()?;

            Ok(EmitResult {
                source_path,
                output_path: bundle_dir,
                frameworks,
                stats: BuildStats::default(),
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
            let mut stats =
                compile_chunked_binary(module, funcs, &bin_path, &frameworks, true, progress)?;

            progress(BuildProgress::Signing);
            let sign_start = Instant::now();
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
            stats.sign_time = sign_start.elapsed();

            Ok(EmitResult {
                source_path: bin_path,
                output_path: bundle_dir,
                frameworks,
                stats,
            })
        }
        CompileTarget::HostNativeBinary => {
            if let Some(parent) = output_path.parent()
                && !parent.as_os_str().is_empty()
            {
                fs::create_dir_all(parent)?;
            }
            let stats =
                compile_chunked_binary(module, funcs, output_path, &frameworks, false, progress)?;

            Ok(EmitResult {
                source_path: output_path.to_path_buf(),
                output_path: output_path.to_path_buf(),
                frameworks,
                stats,
            })
        }
    }
}

/// Whether the runtime of `module` is compiled as Objective-C. The windowing glue uses AppKit
/// behind `__APPLE__`, so it needs Objective-C whenever the output or the host is macOS.
fn runtime_is_objc(module: &TranslatedModule, macos_arm64: bool) -> bool {
    module.required_features.contains(&Feature::GuiWindowing)
        && (macos_arm64 || cfg!(target_os = "macos"))
}

/// clang arguments for a syntax check of `emit_c_source(module)` on this host: the language
/// and, on macOS, the deployment target, matching what [`compile_chunked_binary`] passes for a
/// real build (APIs deprecated after macOS 13 are fine to use there).
#[cfg(test)]
pub(crate) fn syntax_check_args(module: &TranslatedModule) -> Vec<&'static str> {
    let mut args = if runtime_is_objc(module, false) {
        vec!["-x", "objective-c", "-fobjc-arc"]
    } else {
        vec!["-x", "c"]
    };
    if cfg!(target_os = "macos") {
        args.push("-mmacosx-version-min=13.0");
    }
    args
}

fn compile_chunked_binary(
    module: &TranslatedModule,
    funcs: Functions<'_>,
    bin_path: &Path,
    frameworks: &[&'static str],
    macos_arm64: bool,
    progress: &(dyn Fn(BuildProgress) + Sync),
) -> Result<BuildStats, CodegenError> {
    let scratch = make_scratch_dir()?;
    let res = (|| -> Result<BuildStats, CodegenError> {
        let header = emit_common_header(module, funcs, false);
        fs::write(scratch.join("rt_common.h"), &header)?;
        let header_bytes = header.len() as u64;

        let mut units: Vec<build::Unit> = Vec::new();
        // Each unit is written straight to its file: the image alone is hundreds of MB of C in
        // big programs.
        let mut add_unit = |name: &str,
                            write: &dyn Fn(&mut dyn io::Write) -> io::Result<()>,
                            opt: &'static str,
                            largest_fn: u64| {
            let path = scratch.join(name);
            let mut out = BufWriter::with_capacity(1 << 20, fs::File::create(&path)?);
            write(&mut out)?;
            out.flush()?;
            drop(out);
            let bytes = fs::metadata(&path)?.len() + header_bytes;
            units.push(build::Unit {
                obj: path.with_extension("o"),
                src: path,
                opt,
                bytes,
                memory: build::estimate_memory(bytes, largest_fn),
            });
            Ok::<(), CodegenError>(())
        };

        add_unit(
            "rt_image.c",
            &|out| write_image_c(module, false, out),
            "-O0",
            0,
        )?;

        let use_objc = runtime_is_objc(module, macos_arm64);
        let rt_name = if use_objc {
            "rt_runtime.m"
        } else {
            "rt_runtime.c"
        };
        add_unit(
            rt_name,
            &|out| out.write_all(emit_runtime_c(module, funcs, false).as_bytes()),
            "-O2",
            0,
        )?;

        let opt_flag = match std::env::var("ROSETTOST_OPT_LEVEL").as_deref() {
            Ok("0") => "-O0",
            Ok("1") => "-O1",
            Ok("2") => "-O2",
            _ if funcs.len() > 256 => "-O1",
            _ => "-O2",
        };

        let sizes: Vec<u64> = funcs.emitted_lens();
        for (idx, group) in build::partition(&sizes).into_iter().enumerate() {
            let group_sizes = &sizes[group.clone()];
            let largest_fn = group_sizes.iter().copied().max().unwrap_or(0);
            // A unit too big to optimize within the memory cap builds unoptimized; a function
            // of about 2.5 MB of C gets there whatever else the unit holds. shortcut: no corpus
            // function comes near (the largest is 1.7 MB of C and peaks at 370 MB at -O1);
            // split such functions in the lifter instead if real apps hit this.
            let unit_bytes = group_sizes.iter().sum::<u64>() + header_bytes;
            let opt = if !build::fits_memory_cap(unit_bytes, largest_fn) {
                "-O0"
            } else {
                opt_flag
            };
            add_unit(
                &format!("rt_code_{idx:03}.c"),
                &|out| {
                    out.write_all(b"#include \"rt_common.h\"\n\n")?;
                    funcs.write_c(group.clone(), out)
                },
                opt,
                largest_fn,
            )?;
        }

        // An ARM64 guest that touches FPSR reads the host exception flags, which clang only keeps
        // exact (no folding or removal of FP operations that raise them) with
        // -ffp-exception-behavior=strict. Rounding-mode changes (FPCR) are covered by the
        // -frounding-math that every TU gets below.
        let fp_exceptions = module.architecture == Architecture::Arm64 && funcs.touches_fpsr();

        let command = |unit: &build::Unit| {
            let mut cmd = Command::new("clang");
            // -frounding-math: the guest sets the rounding mode at run time (x64
            // ldmxcsr, ARM64 FPCR), so clang must not fold or move FP operations
            // across fesetround.
            cmd.arg(unit.opt)
                .arg("-frounding-math")
                .arg("-c")
                .arg("-Wno-unused-label")
                .arg("-Wno-unused-function")
                .arg("-Wno-unused-variable");
            if unit.src.extension().is_some_and(|e| e == "m") {
                cmd.arg("-fobjc-arc");
            }
            if fp_exceptions {
                cmd.arg("-ffp-exception-behavior=strict");
            }
            if macos_arm64 {
                cmd.arg("-arch")
                    .arg("arm64")
                    .arg("-mmacosx-version-min=13.0");
            }
            cmd.arg("-o").arg(&unit.obj).arg(&unit.src);
            cmd
        };

        // Link in the order the units were made (image, runtime, then code by address), not
        // the largest-first order they compile in.
        let objs: Vec<PathBuf> = units.iter().map(|u| u.obj.clone()).collect();
        let jobs = build::worker_count().min(units.len());
        let total_bytes = units.iter().map(|u| u.bytes).sum();
        progress(BuildProgress::Compiling(CompileProgress {
            done_units: 0,
            total_units: units.len(),
            done_bytes: 0,
            total_bytes,
            jobs,
        }));
        let compile_start = Instant::now();
        build::compile_units(&mut units, jobs, build::memory_budget(), &command, &|p| {
            progress(BuildProgress::Compiling(p))
        })?;
        let compile_time = compile_start.elapsed();

        // Link all object files into the final native executable.
        progress(BuildProgress::Linking);
        let link_start = Instant::now();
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
        for o in &objs {
            link.arg(o);
        }
        let link_out = link.output()?;
        if !link_out.status.success() {
            return Err(CodegenError::CompilerFailed(
                String::from_utf8_lossy(&link_out.stderr).into_owned(),
            ));
        }
        Ok(BuildStats {
            units: units.len(),
            jobs,
            compile_time,
            link_time: link_start.elapsed(),
            sign_time: Duration::ZERO,
        })
    })();
    let _ = fs::remove_dir_all(&scratch);
    res
}

/// Length in bytes of what [`write_function`] writes for `f`.
fn emitted_len(f: &LiftedFunction) -> u64 {
    let body: usize = f.body_statements.iter().map(|s| s.len() + 5).sum();
    let frame = if f.resumable {
        RESUMABLE_FN_FRAME_LEN
    } else {
        37
    };
    (f.name.len() + frame + body) as u64
}

/// What a resumable function adds around its name and body: the signature and the final return.
const RESUMABLE_FN_FRAME_LEN: usize = 78;

/// Writes the C definition of one lifted function. A resumable one returns the guest address
/// execution continues at and takes the resume point to enter at (0 for the start).
fn write_function(out: &mut dyn io::Write, f: &LiftedFunction) -> io::Result<()> {
    if f.resumable {
        writeln!(
            out,
            "uint64_t {}(CpuState *c, uint32_t at) {{\n    (void)c; (void)at;",
            f.name
        )?;
    } else {
        writeln!(out, "void {}(CpuState *c) {{\n    (void)c;", f.name)?;
    }
    for stmt in &f.body_statements {
        writeln!(out, "    {stmt}")?;
    }
    if f.resumable {
        // Every path ends in a return or a trap; this keeps clang's return checks quiet.
        out.write_all(b"    return 0;\n")?;
    }
    out.write_all(b"}\n\n")
}

/// Guest x87 state for the modelled subset (fld, fstp, fprem, fnstsw, fnclex). It is per
/// thread like the real registers, so a value pushed before a call is still there in the callee.
/// Values are doubles: Windows runs x87 at 53-bit precision, and fld m80 traps.
const X87_HELPERS_C: &str = r#"extern _Thread_local double rt_x87[8];
extern _Thread_local unsigned rt_x87_top;
extern _Thread_local uint16_t rt_x87_sw;
extern _Thread_local uint16_t rt_x87_fpcw;
/* fstp m32 rounds with the x87 control word (round to nearest by default), not MXCSR.RC. */
static inline float rt_x87_to_f32(double v) {
    static const int modes[4] = {FE_TONEAREST, FE_DOWNWARD, FE_UPWARD, FE_TOWARDZERO};
    int m = fegetround(), want = modes[(rt_x87_fpcw >> 10) & 3u];
    if (m == want) return (float)v;
    fesetround(want);
    float f = (float)v;
    fesetround(m);
    return f;
}
/* fprem with ST0 = a, ST1 = b. fmod gives the exact remainder the fprem loop converges to,
   so C2 (incomplete) is always 0.
   shortcut: C0/C1/C3 (low quotient bits) are cleared, not computed; compute them if a guest
   reads them. */
static inline void rt_x87_fprem(void) {
    double a = rt_x87[rt_x87_top], b = rt_x87[(rt_x87_top + 1) & 7], r;
    uint64_t ab, bb, n;
    memcpy(&ab, &a, 8);
    memcpy(&bb, &b, 8);
    rt_x87_sw &= (uint16_t)~0x4700u;
    if (__builtin_isnan(a) || __builtin_isnan(b)) {
        /* A NaN operand is the result, quieted. With two NaNs the larger significand wins,
           and on a tie the positive one. A signaling NaN raises invalid-operation. */
        const uint64_t qbit = 0x0008000000000000ULL, sig = 0x000FFFFFFFFFFFFFULL;
        if ((__builtin_isnan(a) && !(ab & qbit)) || (__builtin_isnan(b) && !(bb & qbit))) rt_x87_sw |= 1u;
        ab |= qbit;
        bb |= qbit;
        if (!__builtin_isnan(b)) n = ab;
        else if (!__builtin_isnan(a)) n = bb;
        else n = (ab & sig) > (bb & sig) ? ab : (ab & sig) < (bb & sig) ? bb : (ab & bb);
        memcpy(&r, &n, 8);
    } else if (b == 0.0 || __builtin_isinf(a)) {
        n = 0xFFF8000000000000ULL; /* the x87 indefinite NaN, with invalid-operation */
        memcpy(&r, &n, 8);
        rt_x87_sw |= 1u;
    } else {
        r = __builtin_fmod(a, b);
    }
    rt_x87[rt_x87_top] = r;
}
"#;

/// Environment defaults of a Go program, set in `main` unless the user set the variable (the
/// guest's environment is the process's own, so child processes see them too):
/// - `GODEBUG=asyncpreemptoff=1`: the runtime preempts a goroutine asynchronously by suspending
///   its thread and changing its context, which `SuspendThread` can't do here, so it only
///   preempts goroutines at function calls.
/// - `PATHEXT=;`: os/exec on Windows only starts a file whose extension PATHEXT lists, and Mac
///   programs have none. An empty list makes it start `/bin/echo` as given.
const GO_ENV_DEFAULTS_C: &str =
    "    setenv(\"GODEBUG\", \"asyncpreemptoff=1\", 0);\n    setenv(\"PATHEXT\", \";\", 0);\n";

/// The profile folders Go's `os.UserHomeDir`, `os.UserConfigDir` and `os.UserCacheDir` read from
/// the environment on Windows: `USERPROFILE` is `$HOME`, and `APPDATA` and `LOCALAPPDATA` are
/// `$HOME/Library/Application Support`, the folder `SHGetFolderPath` gives for both, all in
/// Windows form and unless the user set them.
const GO_PROFILE_DEFAULTS_C: &str = r#"    {
        const char *home = getenv("HOME");
        char host[2048], win[2048];
        if (home && rt_host_to_win_path(home, win, sizeof(win))) setenv("USERPROFILE", win, 0);
        if (home && snprintf(host, sizeof(host), "%s/Library/Application Support", home) < (int)sizeof(host) && rt_host_to_win_path(host, win, sizeof(win))) {
            setenv("APPDATA", win, 0);
            setenv("LOCALAPPDATA", win, 0);
        }
    }
"#;

/// What lifted code in a resumable module calls (see `TranslatedModule::resumable`).
const RESUMABLE_H: &str = r#"/* The native stack pointer, which the entry of a lifted function compares with host_floor. */
#if defined(__x86_64__)
#define RT_HOST_SP() ({ uintptr_t _sp; __asm__("mov %%rsp, %0" : "=r"(_sp)); _sp; })
#elif defined(__aarch64__)
#define RT_HOST_SP() ({ uintptr_t _sp; __asm__("mov %0, sp" : "=r"(_sp)); _sp; })
#else
#define RT_HOST_SP() ((uintptr_t)__builtin_frame_address(0))
#endif
/* A call through a pointer that pushed ret_va, and a jump through one. Both return the guest
   address execution continues at: ret_va when the callee returned normally. */
uint64_t rt_resumable_call(CpuState *c, uint64_t target, uint64_t ret_va);
uint64_t rt_resumable_jump(CpuState *c, uint64_t target);
/* An exception handler continues at ip: like a jump, or at an exception resume point. */
uint64_t rt_resumable_continue(CpuState *c, uint64_t ip);
/* A lifted function was asked to continue at an address it has no resume point for. */
__attribute__((noreturn)) uint64_t rt_no_resume_point(CpuState *c, uint32_t at, uint32_t fn_rva);
"#;

fn emit_common_header(
    module: &TranslatedModule,
    funcs: Functions<'_>,
    single_file: bool,
) -> String {
    let mut out = String::with_capacity(16 * 1024);
    out.push_str("/* Generated by Rosettost (v0.4.0-alpha) - static AOT translation */\n");
    out.push_str("#define _GNU_SOURCE\n");
    match module.architecture {
        Architecture::X64 => out.push_str("#define RT_ARCH_X64 1\n"),
        Architecture::Arm64 => out.push_str("#define RT_ARCH_ARM64 1\n"),
        Architecture::X86 => out.push_str("#define RT_ARCH_X86 1\n"),
    }
    if module.resumable {
        out.push_str("#define RT_RESUMABLE 1\n");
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
    out.push_str("#include <fenv.h>\n");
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
        out.push_str("#include <math.h>\n");
        out.push_str("#include <wctype.h>\n");
        out.push_str("#if defined(__APPLE__) && defined(__OBJC__)\n");
        out.push_str("#import <AppKit/AppKit.h>\n");
        out.push_str("#import <CoreGraphics/CoreGraphics.h>\n");
        out.push_str("#import <CoreText/CoreText.h>\n");
        out.push_str("#import <ImageIO/ImageIO.h>\n");
        out.push_str("#import <Carbon/Carbon.h>\n");
        out.push_str("#import <objc/runtime.h>\n");
        out.push_str("#elif !defined(__APPLE__)\n");
        out.push_str("#include <sys/syscall.h>\n");
        out.push_str("#endif\n");
    }
    out.push('\n');

    out.push_str(glue::CPU_AND_HELPERS_H);
    if module.architecture == Architecture::Arm64 {
        out.push_str(arm64_glue::ARM64_HELPERS_H);
    }
    if module.architecture == Architecture::X86 {
        let img_va =
            rosettost_ir::x86_image_va(module.image_base, module.virtual_image.len() as u64);
        writeln!(out, "#define RT_X86_IMG_VA 0x{img_va:08x}u").unwrap();
        out.push_str(x86_bridge::X86_HEADER_H);
    }
    if crt_glue::uses_crt(module) {
        out.push_str(crt_glue::CRT_HEADER_H);
    }
    out.push_str(eh_glue::EH_HEADER_H);

    out.push_str("void rt_call_indirect(CpuState *c, uint64_t target, uint64_t ret_va);\n");
    out.push_str("void rt_tail_indirect(CpuState *c, uint64_t target);\n");
    if module.resumable {
        out.push_str(RESUMABLE_H);
    }
    // Guest MXCSR, per thread like the real register (read by stmxcsr and cvtsd2si).
    out.push_str("extern _Thread_local uint32_t rt_mxcsr;\n");
    out.push_str(X87_HELPERS_C);
    if matches!(module.architecture, Architecture::X64 | Architecture::X86) {
        out.push_str(x64_simd_glue::SIMD_HELPERS_H);
    }
    if module.architecture == Architecture::X64 {
        out.push_str(x64_simd_glue::X64_ONLY_HELPERS_H);
    }
    if !single_file {
        out.push_str("extern uint64_t g_image_base;\n");
        out.push_str("extern uint64_t g_image_moved_size;\n");
        out.push_str("extern const size_t g_pe_image_size;\n");
        out.push_str("extern const uint64_t g_pe_preferred_base;\n");
        out.push_str("extern const uint8_t g_pe_image_bytes[];\n");
        out.push_str("uint64_t rt_teb_base(void);\n");
        out.push_str("void rt_trap(const char *msg);\n");
        out.push_str("uint64_t rt_monotonic_ns(void);\n");
    }

    // Forward declare all lowered API functions.
    let mut emitted: BTreeSet<String> = BTreeSet::new();
    for imp in module.api_lowerings() {
        if emitted.insert(imp.lowering_symbol.clone()) {
            writeln!(out, "void {}(CpuState *c);", imp.lowering_symbol).unwrap();
            if module.architecture == Architecture::X86 {
                writeln!(out, "void x86_{}(CpuState *c);", imp.lowering_symbol).unwrap();
            }
        }
    }
    // Forward declare all lifted guest functions.
    for (_, name) in funcs.rvas_and_names() {
        if module.resumable {
            writeln!(out, "uint64_t {name}(CpuState *c, uint32_t at);").unwrap();
        } else {
            writeln!(out, "void {name}(CpuState *c);").unwrap();
        }
    }
    out.push('\n');
    out
}

/// The argument bytes the sentinel of an API `GetProcAddress` returned pops after its x86
/// adapter: none when the adapter pops them or the API is cdecl, the stdcall size otherwise,
/// and `None` when that size is unknown.
fn x86_dynamic_extra_pop(imp: &rosettost_ir::ResolvedImport) -> Option<u32> {
    let sym = imp.lowering_symbol.as_str();
    if rosettost_ir::x86_adapter_pops(sym) || rosettost_ir::x86_adapter_is_cdecl(sym) {
        return Some(0);
    }
    rosettost_ir::x86_stdcall_arg_bytes(&imp.symbol)
}

/// True for kernel32 and the DLLs its handle stands for: kernelbase and the core API sets.
fn is_kernel32_family(dll_lower: &str) -> bool {
    dll_lower == "kernel32.dll"
        || dll_lower == "kernelbase.dll"
        || (dll_lower.starts_with("api-ms-win-core-")
            && !dll_lower.starts_with("api-ms-win-core-winrt-"))
}

/// The system DLLs, other than kernel32, whose lowered APIs the program reaches, sorted: their
/// index is their module handle number.
fn system_dll_names(module: &TranslatedModule) -> Vec<String> {
    let mut dlls: Vec<String> = module
        .api_lowerings()
        .filter(|i| !i.is_stub)
        .map(|i| i.dll.to_ascii_lowercase())
        .filter(|d| d.ends_with(".dll") && !is_kernel32_family(d))
        .collect();
    dlls.sort();
    dlls.dedup();
    dlls
}

#[cfg(test)]
fn emit_image_c(module: &TranslatedModule, single_file: bool) -> String {
    let mut out = Vec::new();
    write_image_c(module, single_file, &mut out).expect("writing to memory");
    String::from_utf8(out).expect("the image C is ASCII")
}

/// Writes the C that defines the guest image bytes.
fn write_image_c(
    module: &TranslatedModule,
    single_file: bool,
    out: &mut dyn io::Write,
) -> io::Result<()> {
    if !single_file {
        out.write_all(b"#include <stdint.h>\n#include <stddef.h>\n\n")?;
    }
    writeln!(
        out,
        "const uint64_t g_pe_preferred_base = 0x{:x}ULL;",
        module.image_base
    )?;
    writeln!(
        out,
        "const size_t g_pe_image_size = {};",
        module.virtual_image.len()
    )?;
    let image = &module.virtual_image;
    if image.is_empty() {
        return out.write_all(b"const uint8_t g_pe_image_bytes[1] = {0};\n\n");
    }
    // One string literal rather than an array of byte initializers: clang parses it about
    // fifty times faster and in a seventh of the memory (6.5 s and 790 MB for python312.dll
    // before). The array keeps its full size, so the trailing zeros left out of the literal
    // are still there, and without room for the literal's NUL C drops it.
    writeln!(out, "const uint8_t g_pe_image_bytes[{}] =", image.len())?;
    write_c_string_literal(image, out)?;
    out.write_all(b";\n\n")
}

/// Writes `bytes` without its trailing zeros as a C string literal, split over lines. Printable
/// characters stay as they are and the rest become octal escapes, which end after three
/// digits, so a digit that follows one can't be read as part of it.
fn write_c_string_literal(bytes: &[u8], w: &mut dyn io::Write) -> io::Result<()> {
    let end = bytes.iter().rposition(|&b| b != 0).map_or(0, |i| i + 1);
    let bytes = &bytes[..end];
    // Written out in pieces of about 64 KB.
    let mut out = String::with_capacity(70_000);
    out.push('"');
    let mut line_len = 0;
    for (i, &b) in bytes.iter().enumerate() {
        if line_len >= 120 {
            out.push_str("\"\n\"");
            line_len = 0;
            if out.len() >= 65_536 {
                w.write_all(out.as_bytes())?;
                out.clear();
            }
        }
        let start = out.len();
        // `?` is escaped too, so no `??x` trigraph can form.
        if (0x20..0x7f).contains(&b) && !matches!(b, b'"' | b'\\' | b'?') {
            out.push(b as char);
        } else if bytes.get(i + 1).is_some_and(u8::is_ascii_digit) {
            write!(out, "\\{b:03o}").unwrap();
        } else {
            write!(out, "\\{b:o}").unwrap();
        }
        line_len += out.len() - start;
    }
    out.push('"');
    w.write_all(out.as_bytes())
}

fn emit_runtime_c(module: &TranslatedModule, funcs: Functions<'_>, single_file: bool) -> String {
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
    out.push_str("_Thread_local uint32_t rt_mxcsr = 0x1F80u;\n");
    // RFLAGS bits the lifted code does not keep in CpuState (AF, AC, ID), for pushfq/popfq.
    out.push_str("_Thread_local uint64_t rt_rflags_rest = 0;\n");
    // The x87 control word of x64 code: Windows starts threads with 0x27F.
    out.push_str("_Thread_local uint16_t rt_x87_fpcw = 0x027F;\n");
    out.push_str("_Thread_local double rt_x87[8];\n_Thread_local unsigned rt_x87_top;\n_Thread_local uint16_t rt_x87_sw;\n");
    out.push_str(glue::CORE_RUNTIME_C);
    if module.architecture == Architecture::Arm64 {
        out.push_str(arm64_glue::ARM64_STATE_C);
    }
    out.push_str(kuser_glue::GLUE_KUSER_C);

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
    let sentinel_count = module.api_lowering_count().max(1);
    writeln!(
        out,
        "static const uint8_t g_api_sentinels[{sentinel_count}] = {{0}};"
    )
    .unwrap();
    writeln!(
        out,
        "static const size_t g_api_sentinel_count = {};",
        module.api_lowering_count()
    )
    .unwrap();
    if module.architecture == Architecture::X86 {
        // What an indirect call to each sentinel pops (rt_x86_import_pop).
        let pops: Vec<String> = module
            .iat_lowerings
            .values()
            .map(|imp| {
                match rosettost_ir::x86_import_extra_pop(
                    &imp.dll,
                    &imp.symbol,
                    &imp.lowering_symbol,
                    imp.is_stub,
                ) {
                    Some(n) => format!("{n}u"),
                    None => "0xFFFFFFFFu".to_string(),
                }
            })
            .collect();
        writeln!(
            out,
            "const uint32_t g_x86_sentinel_npop = {};\nconst uint32_t g_x86_sentinel_pop[{sentinel_count}] = {{{}}};",
            pops.len(),
            if pops.is_empty() { "0u".to_string() } else { pops.join(", ") }
        )
        .unwrap();
    }

    // Emit loaded module table and helpers when DynamicLoader or ProcessEnv is needed.
    if module.required_features.contains(&Feature::DynamicLoader)
        || module.required_features.contains(&Feature::ProcessEnv)
    {
        out.push_str("#define RT_KERNEL32_MOD_HANDLE 0x4B45524E454C3332ULL\n");
        // The other system DLLs get a module handle each, so GetProcAddress on one finds only
        // its own exports.
        out.push_str("#define RT_SYSDLL_HANDLE(i) (0x5359534400000000ULL + ((uint64_t)(i) + 1u) * 0x10000u)\n");
        out.push_str("typedef struct { const char *name; uint32_t rva_offset; uint32_t image_size; } RtLoadedMod;\n");
        // The system DLLs whose lowered APIs the program reaches: LoadLibrary and
        // GetModuleHandle give them a system module handle, which GetProcAddress resolves
        // through the lowered API names of that DLL.
        let system_dlls = system_dll_names(module);
        out.push_str("static const char *const g_system_dlls[] = {\n");
        for d in &system_dlls {
            writeln!(out, "    \"{}\",", escape_c_str(d)).unwrap();
        }
        out.push_str("    NULL\n};\n");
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
    for (size_t i = 0; g_system_dlls[i] != NULL; i++) {\n\
        size_t slen = strlen(g_system_dlls[i]);\n\
        if (strcasecmp(base, g_system_dlls[i]) == 0 || (blen + 4 == slen && strncasecmp(base, g_system_dlls[i], blen) == 0)) return RT_SYSDLL_HANDLE(i);\n\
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
        // `dll`: the g_system_dlls index of the API's DLL, or -1 for kernel32 and its API sets.
        out.push_str("typedef struct { const char *name; size_t idx; int dll; } RtApiNameEntry;\n");
        out.push_str("static const RtApiNameEntry g_api_name_table[] = {\n");
        let system_dlls = system_dll_names(module);
        for (idx, imp) in module.api_lowerings().enumerate() {
            if !imp.is_stub {
                let dll = imp.dll.to_ascii_lowercase();
                let dll_id = system_dlls
                    .iter()
                    .position(|d| *d == dll)
                    .map_or(-1, |p| p as i64);
                writeln!(
                    out,
                    "    {{ \"{}\", {idx}, {dll_id} }},",
                    escape_c_str(&imp.symbol)
                )
                .unwrap();
            }
        }
        out.push_str("    { NULL, 0, 0 }\n};\n");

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
    if f.contains(&Feature::Registry) {
        out.push_str(registry_glue::GLUE_REGISTRY_C);
    }
    if f.contains(&Feature::SyncPrimitives) {
        out.push_str(glue::GLUE_SYNC_C);
    }
    sys_glue::emit_before_threading(&mut out, f);
    if f.contains(&Feature::Threading) {
        out.push_str(glue::GLUE_THREADING_C);
    }
    if f.contains(&Feature::Heap) {
        out.push_str(glue::GLUE_HEAP_C);
    }
    if f.contains(&Feature::DynamicLoader) {
        out.push_str(glue::GLUE_DYNAMIC_LOADER_C);
    }
    if crt_glue::uses_crt(module) {
        // With the process glue, _spawn* start children through it and return kernel32
        // process handles, as msvcrt does.
        if f.contains(&Feature::Process) {
            out.push_str(process_glue::PROC_SPAWN_DECLS_C);
        }
        for part in crt_glue::CRT_GLUE_C {
            out.push_str(part);
        }
    }
    sys_glue::emit_late(&mut out, f);
    if f.contains(&Feature::GuiWindowing) {
        gui_glue::emit_gui_runtime(&mut out);
    }
    eh_glue::emit_eh_runtime(&mut out, module);

    if module.architecture == Architecture::X86 {
        out.push_str(x86_bridge::X86_RUNTIME_C);
        if f.contains(&Feature::GuiWindowing) {
            gui_glue::emit_gui_x86(&mut out);
        }
    }

    // Loader notifications (DllMain, TLS callbacks) and static TLS; defines rt_detach_dlls,
    // which normal return, ExitProcess and the CRT exit call.
    loader_glue::emit_loader_runtime(&mut out, module);

    // Emit each distinct imported lowering symbol once.
    let mut emitted: BTreeSet<String> = BTreeSet::new();
    for imp in module.api_lowerings() {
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
        } else if gui_glue::GUI_OVERRIDES.contains(&imp.lowering_symbol.as_str())
            && module.required_features.contains(&Feature::GuiWindowing)
        {
            // defined by the GUI glue in place of the standalone version
        } else {
            apis::emit_known_api_fn(&mut out, &imp.lowering_symbol);
        }
        if module.architecture == Architecture::X86 {
            x86_bridge::emit_x86_api_wrapper(&mut out, &imp.lowering_symbol, imp.is_stub);
        }
    }

    // Indirect call and tail dispatchers (architecture-aware).
    if module.resumable {
        resumable::emit_dispatch(&mut out, module, funcs);
    } else {
        emit_guest_fn_table(&mut out, funcs);
        emit_indirect_dispatcher(&mut out, module, false);
        emit_indirect_dispatcher(&mut out, module, true);
    }

    if module.report.relocs_stripped && module.architecture != Architecture::X86 {
        out.push_str(RT_MAP_AT_PREFERRED_BASE_C);
    }
    // Native entry point `main`.
    out.push_str("int main(int argc, char **argv) {\n");
    if module.required_features.contains(&Feature::Process) {
        // A child this program created suspended waits here, then becomes the real program.
        out.push_str("    rt_suspended_start(argv);\n");
    }
    out.push_str("    rt_install_crash_handler();\n");
    let x86 = module.architecture == Architecture::X86;
    if x86 {
        // The glue's allocations come from the arena on x86, so it exists before anything else.
        out.push_str("    if (!rt_x86_arena_init()) return 1;\n");
        out.push_str("    memcpy(g_x86_mem + g_x86_img_va, g_pe_image_bytes, g_pe_image_size);\n");
        out.push_str("    g_image_base = (uint64_t)(uintptr_t)(g_x86_mem + g_x86_img_va);\n");
        out.push_str("    rt_x86_teb_fill(RT_X86_MAIN_TEB_VA, RT_X86_HEAP_END, RT_X86_STACK_TOP + 0x100u, (uint32_t)rt_thread_id());\n");
        out.push_str("    rt_x86_peb_fill();\n");
    }
    out.push_str("    rt_eh_install_fault_handler();\n");
    if module.report.is_go {
        out.push_str(GO_ENV_DEFAULTS_C);
        if module.required_features.contains(&Feature::FileIo) {
            out.push_str(GO_PROFILE_DEFAULTS_C);
        }
    }
    if module.required_features.contains(&Feature::ProcessEnv) {
        out.push_str("    rt_init_cmdline(argc, argv);\n");
        if x86 {
            out.push_str("    if (g_cmdline_a) { size_t n = strlen(g_cmdline_a) + 1; g_x86_cmdline_a_va = rt_x86_alloc(n, false); if (g_x86_cmdline_a_va) memcpy(g_x86_mem + g_x86_cmdline_a_va, g_cmdline_a, n); }\n");
            out.push_str("    if (g_cmdline_w) { size_t n = 0; while (g_cmdline_w[n]) n++; size_t bytes = (n + 1) * 2; g_x86_cmdline_w_va = rt_x86_alloc(bytes, false); if (g_x86_cmdline_w_va) memcpy(g_x86_mem + g_x86_cmdline_w_va, g_cmdline_w, bytes); }\n");
        }
        if crt_glue::uses_crt(module) {
            out.push_str("    rt_crt_init(argc, argv);\n");
            if x86 {
                out.push_str("    g_x86_crt->acmdln = g_x86_cmdline_a_va; g_x86_crt->wcmdln = g_x86_cmdline_w_va;\n");
            }
        }
    } else {
        out.push_str("    (void)argc; (void)argv;\n");
    }

    if x86 {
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
        crt_glue::emit_data_import_patches_x86(&mut out, module);
        out.push_str("    rt_loader_init_process();\n");
        out.push_str("    CpuState cpu; memset(&cpu, 0, sizeof(cpu));\n");
        out.push_str("    cpu.rsp = RT_X86_STACK_TOP;\n");
        emit_dll_attach_and_entry(&mut out, module);
        return out;
    }

    if module.report.relocs_stripped {
        // No relocations: the image works only at its preferred base, whose addresses its code
        // and data hold as constants.
        writeln!(
            out,
            "    void *img = rt_map_at_preferred_base(0x{:x}ULL, g_pe_image_size);",
            module.image_base
        )
        .unwrap();
    } else {
        out.push_str(
            "    void *img = mmap(NULL, g_pe_image_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);\n",
        );
    }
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
    crt_glue::emit_data_import_patches(&mut out, module);
    out.push_str("    rt_loader_init_process();\n");

    out.push_str("    const size_t stack_size = 8 * 1024 * 1024;\n");
    out.push_str(
        "    void *stack = mmap(NULL, stack_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);\n",
    );
    out.push_str("    if (stack == MAP_FAILED) { perror(\"mmap stack\"); return 1; }\n");
    out.push_str("    rt_stack_register((uint64_t)(uintptr_t)stack, (uint64_t)(uintptr_t)stack + stack_size);\n");
    out.push_str("    CpuState cpu;\n");
    out.push_str("    memset(&cpu, 0, sizeof(cpu));\n");

    if module.architecture == Architecture::Arm64 {
        out.push_str(
            "    cpu.sp = ((uint64_t)(uintptr_t)stack + stack_size - 0x100ULL) & ~0xFULL;\n",
        );
        out.push_str("    cpu.x[18] = rt_teb_base();\n");
    } else {
        out.push_str(
            "    cpu.rsp = ((uint64_t)(uintptr_t)stack + stack_size - 0x100ULL) & ~0xFULL;\n",
        );
    }
    emit_dll_attach_and_entry(&mut out, module);
    out
}

/// Maps an image that has no relocations at its preferred base when that range is free. When it
/// isn't (macOS reserves the low 4 GB of every 64-bit process, so an old MinGW build based at
/// 0x400000 never fits there), the image goes anywhere and the relocations the translator made
/// for it (rosettost-lift's fixed_base.rs) move it. That is only safe when nothing can be read
/// in the old range, so a pointer the translator missed faults (and the fault handler names it)
/// instead of reading another mapping: the range is in macOS's reserved low 4 GB, or it is free
/// and gets reserved without access. Otherwise the program stops, as before. Two variables are
/// for tests: ROSETTOST_TEST_MOVE_IMAGE=1 moves the image anyway, and
/// ROSETTOST_TEST_OCCUPY_BASE=1 first maps readable memory over the range, as a collision would.
const RT_MAP_AT_PREFERRED_BASE_C: &str = r#"
static void *rt_map_at_preferred_base(uint64_t base, size_t size) {
    int flags = MAP_PRIVATE | MAP_ANON;
#ifdef MAP_FIXED_NOREPLACE
    flags |= MAP_FIXED_NOREPLACE;
#endif
    const char *occupy = getenv("ROSETTOST_TEST_OCCUPY_BASE");
    if (occupy && *occupy == '1') {
        void *o = mmap((void*)(uintptr_t)base, size, PROT_READ | PROT_WRITE, flags, -1, 0);
        if (o != MAP_FAILED && (uint64_t)(uintptr_t)o != base) munmap(o, size);
    }
    const char *force = getenv("ROSETTOST_TEST_MOVE_IMAGE");
    if (!(force && *force == '1')) {
        void *p = mmap((void*)(uintptr_t)base, size, PROT_READ | PROT_WRITE, flags, -1, 0);
        if (p != MAP_FAILED && (uint64_t)(uintptr_t)p == base) return p;
        if (p != MAP_FAILED) munmap(p, size);
    }
    bool guarded = false;
#ifdef __APPLE__
    guarded = base + size <= 0x100000000ULL; /* __PAGEZERO */
#endif
    if (!guarded) {
        void *g = mmap((void*)(uintptr_t)base, size, PROT_NONE, flags, -1, 0);
        if (g != MAP_FAILED && (uint64_t)(uintptr_t)g == base) guarded = true;
        else if (g != MAP_FAILED) munmap(g, size);
    }
    if (!guarded) {
        fprintf(stderr, "[rosettost] this program has no relocations and must load at 0x%llx, but that address range is in use\n",
                (unsigned long long)base);
        errno = EADDRINUSE;
        return MAP_FAILED;
    }
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p != MAP_FAILED) { g_image_moved_from = base; g_image_moved_size = size; }
    return p;
}
"#;

/// The statement that hands an x86 exception lowering its guest return address: the caller's
/// return address for a call, and the one above the popped slot for a tail jump.
fn x86_eh_ret(eh_ret: bool, tail: bool) -> &'static str {
    match (eh_ret, tail) {
        (false, _) => "",
        (true, true) => "rt_eh_ret = rd32_x86((uint32_t)c->rsp - 4u); ",
        (true, false) => "rt_eh_ret = ret_va; ",
    }
}

/// Emits `rt_call_indirect` (`tail == false`) or `rt_tail_indirect` (`tail == true`): the
/// runtime dispatch for calls and jumps through registers, covering imported API sentinels
/// and every lifted guest function.
fn emit_indirect_dispatcher(out: &mut String, module: &TranslatedModule, tail: bool) {
    let arch = module.architecture;
    let x86 = arch == Architecture::X86;
    // Trap messages name the architecture, except on x64 where they predate the other lifters.
    let label = match arch {
        Architecture::X64 => "",
        Architecture::Arm64 => "ARM64 ",
        Architecture::X86 => "x86 ",
    };
    let kind = if tail { "tail" } else { "call" };

    if tail {
        out.push_str("void rt_tail_indirect(CpuState *c, uint64_t target) {\n");
    } else {
        out.push_str("void rt_call_indirect(CpuState *c, uint64_t target, uint64_t ret_va) {\n");
    }
    if x86 {
        out.push_str("    uint32_t t32 = (uint32_t)target;\n");
        out.push_str("    if (g_api_sentinel_count > 0 && t32 >= RT_X86_SENTINEL_VA && t32 < RT_X86_SENTINEL_VA + (uint32_t)g_api_sentinel_count) {\n");
    } else {
        out.push_str("    uint64_t sent_base = (uint64_t)(uintptr_t)g_api_sentinels;\n");
        out.push_str("    if (g_api_sentinel_count > 0 && target >= sent_base && target < sent_base + g_api_sentinel_count) {\n");
    }
    // A tail jump to an API returns straight to our caller: drop the return slot first.
    if tail {
        match arch {
            Architecture::X64 => out.push_str("        c->rsp += 8;\n"),
            Architecture::X86 => out.push_str("        c->rsp = (uint32_t)(c->rsp + 4u);\n"),
            Architecture::Arm64 => {}
        }
    }
    let sentinel_index = if x86 {
        "t32 - RT_X86_SENTINEL_VA"
    } else {
        "target - sent_base"
    };
    writeln!(out, "        switch ({sentinel_index}) {{").unwrap();
    for (idx, imp) in module.api_lowerings().enumerate() {
        let sym = &imp.lowering_symbol;
        let eh_ret = rosettost_ir::eh_needs_return_address(sym);
        match arch {
            // The exception lowerings read the guest return address of their call.
            Architecture::X64 if eh_ret && tail => writeln!(
                out,
                "        case {idx}ULL: rt_eh_ret = rd64(c->rsp - 8); {sym}(c); return;"
            ),
            Architecture::X64 if eh_ret => writeln!(
                out,
                "        case {idx}ULL: rt_eh_ret = ret_va; {sym}(c); return;"
            ),
            Architecture::X64 => writeln!(out, "        case {idx}ULL: {sym}(c); return;"),
            // BLR links x30 for an API too; a tail jump keeps the caller's.
            Architecture::Arm64 if !tail => writeln!(
                out,
                "        case {idx}ULL: c->x[30] = ret_va; rt_arm64_call_api(c, {sym}); return;"
            ),
            Architecture::Arm64 => writeln!(
                out,
                "        case {idx}ULL: rt_arm64_call_api(c, {sym}); return;"
            ),
            // A call through an IAT slot pops a stdcall import's arguments at the call site
            // (rt_x86_import_pop finds the slot); a pointer GetProcAddress returned has no
            // slot, so its sentinel pops them. The exception lowerings also get their return
            // address.
            Architecture::X86 if idx >= module.iat_lowerings.len() && !imp.is_stub => {
                let ret = x86_eh_ret(eh_ret, tail);
                match x86_dynamic_extra_pop(imp) {
                    Some(0) => writeln!(out, "        case {idx}u: {ret}x86_{sym}(c); return;"),
                    Some(n) => writeln!(
                        out,
                        "        case {idx}u: {ret}x86_{sym}(c); c->rsp = (uint32_t)(c->rsp + {n}u); return;"
                    ),
                    None => writeln!(
                        out,
                        "        case {idx}u: rt_trap(\"x86 stdcall API {} has an unknown argument count\"); return;",
                        escape_c_str(&imp.symbol)
                    ),
                }
            }
            Architecture::X86 if eh_ret => writeln!(
                out,
                "        case {idx}u: {}x86_{sym}(c); return;",
                x86_eh_ret(eh_ret, tail)
            ),
            Architecture::X86 => writeln!(out, "        case {idx}u: x86_{sym}(c); return;"),
        }
        .unwrap();
    }
    let tail_word = if tail { "tail " } else { "" };
    writeln!(
        out,
        "        default: rt_trap(\"unknown {label}indirect {tail_word}API sentinel\");\n        }}\n    }}"
    )
    .unwrap();

    // Native entry points of the GUI glue (built-in window procedures handed to the guest).
    if x86 && module.required_features.contains(&Feature::GuiWindowing) {
        writeln!(
            out,
            "    if (t32 >= RT_X86_GUI_NATIVE_VA && t32 < RT_X86_GUI_NATIVE_VA + RT_GUI_MAX_NATIVE) {{ rt_x86_gui_native_call(c, t32, {tail}); return; }}"
        )
        .unwrap();
    }
    if !x86 && module.required_features.contains(&Feature::GuiWindowing) {
        out.push_str("    { RtGuiNativeFn nf = rt_gui_native_entry(target);\n      if (nf) {\n");
        match (arch, tail) {
            (Architecture::Arm64, _) => out.push_str("        rt_arm64_call_api(c, nf); return;\n"),
            (_, true) => out.push_str("        c->rsp += 8; nf(c); return;\n"),
            _ => out.push_str("        nf(c); return;\n"),
        }
        out.push_str("    } }\n");
    }
    if x86 {
        out.push_str(
            "    if (t32 < g_x86_img_va || t32 >= g_x86_img_va + (uint32_t)g_pe_image_size) {\n",
        );
        // The hooks take the guest address and find its host memory themselves.
        out.push_str("        rt_foreign_code_check(t32);\n");
    } else {
        out.push_str(
            "    if (target < g_image_base || target >= g_image_base + g_pe_image_size) {\n",
        );
        // Code the program generated at run time (a JIT compiler) gets its own explanation.
        out.push_str("        rt_foreign_code_check(target);\n");
    }
    if arch == Architecture::X64 && tail {
        out.push_str("        fprintf(stderr, \"[rosettost trap] indirect tail jump target 0x%llx outside guest image (ret RVA 0x%llx)\\n\", (unsigned long long)target, (unsigned long long)(rd64(c->rsp) - g_image_base)); _exit(125);\n    }\n");
    } else if x86 {
        writeln!(
            out,
            "        fprintf(stderr, \"[rosettost trap] x86 indirect {kind} target 0x%08x\\n\", t32); rt_trap(\"x86 indirect {kind} target outside guest image\");\n    }}"
        )
        .unwrap();
    } else if arch == Architecture::X64 {
        // Through rt_trap, which adds the native stack under ROSETTOST_TRACE_CRASH=1.
        out.push_str("        char _m[160]; snprintf(_m, sizeof(_m), \"indirect call target 0x%llx outside guest image (caller ret RVA 0x%llx)\", (unsigned long long)target, (unsigned long long)(ret_va - g_image_base)); rt_trap(_m);\n    }\n");
    } else {
        writeln!(
            out,
            "        rt_trap(\"{label}indirect {kind} target outside guest image\");\n    }}"
        )
        .unwrap();
    }

    if x86 {
        out.push_str("    uint32_t rva = t32 - g_x86_img_va;\n");
    } else {
        out.push_str("    uint64_t rva = target - g_image_base;\n");
    }
    // A call pushes (or links) the guest return address before entering the callee.
    if !tail {
        match arch {
            Architecture::X64 => out.push_str("    c->rsp -= 8; wr64(c->rsp, ret_va);\n"),
            Architecture::Arm64 => out.push_str("    c->x[30] = ret_va;\n"),
            Architecture::X86 => out.push_str("    c->rsp = (uint32_t)(c->rsp - 4u); wr32_x86((uint32_t)c->rsp, (uint32_t)ret_va);\n"),
        }
    }
    // x86 code that continues an exception jumps into the body of a live function (to an
    // __except block or a catch continuation) instead of calling it.
    if x86 && tail {
        out.push_str("    if (rt_eh_top) rt_eh_x86_jump_into(c, t32);\n");
    }
    out.push_str("    RtGuestFn fn = rt_guest_fn_at(rva);\n");
    out.push_str("    if (fn) { fn(c); return; }\n");
    // Code written at run time into the image's own data (a buffer the program made executable)
    // gets the same explanation as code in memory it allocated.
    if !x86 {
        out.push_str("    rt_foreign_code_check(target);\n");
    }
    match (arch, tail) {
        (Architecture::X64, false) => out.push_str("    fprintf(stderr, \"[rosettost trap] unresolved indirect call target RVA 0x%llx (caller ret RVA 0x%llx)\\n\", (unsigned long long)rva, (unsigned long long)(ret_va - g_image_base)); _exit(125);\n"),
        (Architecture::X64, true) => out.push_str("    fprintf(stderr, \"[rosettost trap] unresolved indirect tail jump target RVA 0x%llx (ret RVA 0x%llx)\\n\", (unsigned long long)rva, (unsigned long long)(rd64(c->rsp) - g_image_base)); _exit(125);\n"),
        (Architecture::Arm64, _) => writeln!(
            out,
            "    fprintf(stderr, \"[rosettost trap] ARM64 unresolved indirect {kind} target RVA 0x%llx (x30 RVA 0x%llx)\\n\", (unsigned long long)rva, (unsigned long long)(c->x[30] - g_image_base)); _exit(125);"
        )
        .unwrap(),
        _ => writeln!(
            out,
            "    rt_trap(\"{label}unresolved indirect {kind} target\");"
        )
        .unwrap(),
    }
    out.push_str("}\n\n");
}

/// Emits `rt_guest_fn_at(rva)`, which returns the lifted function that starts at `rva` or
/// NULL. It looks the RVA up in a hash table built here, with linear probing and at most half
/// the slots used, so a lookup is a multiply and usually one or two loads. The dispatchers
/// used a `switch` over every function before, which costs about the same at run time but
/// took clang minutes at -O2 in big apps (86 s and 900 MB for python312.dll). A sorted table
/// searched by halving was cheap to compile but made sqlite 5% slower.
fn emit_guest_fn_table(out: &mut String, funcs: Functions<'_>) {
    out.push_str("typedef void (*RtGuestFn)(CpuState *);\n");
    let mut fns: Vec<(u32, &str)> = funcs.rvas_and_names();
    fns.sort_unstable();
    fns.dedup_by_key(|f| f.0);
    if fns.is_empty() {
        out.push_str(
            "static RtGuestFn rt_guest_fn_at(uint64_t rva) { (void)rva; return NULL; }\n\n",
        );
        return;
    }
    let slots = (fns.len() * 2).next_power_of_two();
    let bits = slots.trailing_zeros();
    let mut table: Vec<Option<(u32, &str)>> = vec![None; slots];
    for &(rva, name) in &fns {
        let mut i = guest_fn_slot(rva, bits);
        while table[i].is_some() {
            i = (i + 1) & (slots - 1);
        }
        table[i] = Some((rva, name));
    }
    out.push_str("typedef struct { uint32_t rva; RtGuestFn fn; } RtGuestFnSlot;\n");
    writeln!(out, "static const RtGuestFnSlot g_guest_fns[{slots}] = {{").unwrap();
    for slot in &table {
        match slot {
            Some((rva, name)) => writeln!(out, "    {{ 0x{rva:x}u, {name} }},").unwrap(),
            None => out.push_str("    { 0u, NULL },\n"),
        }
    }
    out.push_str("};\n");
    writeln!(
        out,
        "static RtGuestFn rt_guest_fn_at(uint64_t rva) {{\n\
    if (rva > 0xFFFFFFFFull) return NULL;\n\
    uint32_t i = (uint32_t)((uint32_t)rva * 0x9E3779B1u) >> {shift};\n\
    while (g_guest_fns[i].fn) {{\n\
        if (g_guest_fns[i].rva == (uint32_t)rva) return g_guest_fns[i].fn;\n\
        i = (i + 1u) & {mask}u;\n\
    }}\n\
    return NULL;\n\
}}\n",
        shift = 32 - bits,
        mask = slots - 1
    )
    .unwrap();
}

/// Home slot of `rva` in the table of `1 << bits` slots: Fibonacci hashing, the same
/// arithmetic as `rt_guest_fn_at`.
fn guest_fn_slot(rva: u32, bits: u32) -> usize {
    (rva.wrapping_mul(0x9E37_79B1) >> (32 - bits)) as usize
}

/// Emits the tail of `main`: `DLL_PROCESS_ATTACH` for every module in load order (stopping if
/// a `DllMain` fails), then the guest entry point, then the detach pass.
fn emit_dll_attach_and_entry(out: &mut String, module: &TranslatedModule) {
    let arch = module.architecture;
    let (sp, ret_reg) = match arch {
        Architecture::Arm64 => ("cpu.sp", "cpu.x[0]"),
        Architecture::X64 | Architecture::X86 => ("cpu.rsp", "cpu.rax"),
    };
    writeln!(out, "    if (!rt_loader_process_attach({sp})) return 1;").unwrap();
    // Clear argument registers and push (or link) a null return address for the entry point.
    match arch {
        Architecture::X64 => {
            out.push_str("    cpu.rax = 0; cpu.rcx = 0; cpu.rdx = 0; cpu.r8 = 0; cpu.r9 = 0;\n");
            out.push_str("    cpu.rsp -= 8; wr64(cpu.rsp, 0ULL);\n");
        }
        Architecture::Arm64 => {
            out.push_str("    cpu.x[0] = 0; cpu.x[1] = 0; cpu.x[2] = 0; cpu.x[30] = 0;\n")
        }
        Architecture::X86 => out
            .push_str("    cpu.rsp = (uint32_t)(cpu.rsp - 4u); wr32_x86((uint32_t)cpu.rsp, 0u);\n"),
    }
    if module.resumable {
        // Like a native caller: run until the entry point returns to the null address.
        writeln!(
            out,
            "    rt_run_guest(&cpu, g_image_base + 0x{:x}ULL, 0ULL, cpu.rsp + 8);",
            module.entry_point_rva
        )
        .unwrap();
    } else {
        writeln!(out, "    fn_{:x}(&cpu);", module.entry_point_rva).unwrap();
    }
    writeln!(out, "    int exit_code = (int)(uint32_t){ret_reg};").unwrap();
    out.push_str("    rt_detach_dlls();\n");
    out.push_str("    return exit_code;\n}\n");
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
            resume_points: Vec::new(),
            resumable: false,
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
                ("ARM64 SIMD/FP data-processing (scalar FP)".to_string(), 1),
                ("lock cmpxchg16b".to_string(), 1),
            ]
        );
        assert_eq!(
            sites.top_summary(2),
            "vmovdqu ×2, (unresolved branch target) ×1, 2 more"
        );
    }

    /// A module with two lifted functions, one imported API and one companion DLL with a
    /// `DllMain`, so every per-architecture runtime piece is emitted.
    fn module_with_dll(arch: Architecture) -> TranslatedModule {
        use rosettost_ir::{CompatibilityReport, LoadedModule, ResolvedImport};
        let mut iat_lowerings = std::collections::BTreeMap::new();
        iat_lowerings.insert(
            0x3000,
            ResolvedImport {
                dll: "kernel32.dll".to_string(),
                symbol: "ExitProcess".to_string(),
                lowering_symbol: "rt_api_exit_process".to_string(),
                is_stub: false,
                macos_equivalent: "_exit".to_string(),
            },
        );
        TranslatedModule {
            app_name: "fixture".to_string(),
            architecture: arch,
            subsystem: Subsystem::Console,
            image_base: 0x1_4000_0000,
            entry_point_rva: 0x1000,
            virtual_image: vec![0; 16],
            relocations: Vec::new(),
            loaded_modules: vec![
                LoadedModule {
                    name: "app.exe".to_string(),
                    rva_offset: 0,
                    image_size: 0x10000,
                    preferred_base: 0x1_4000_0000,
                    dll_main_rva: None,
                    relocations: Vec::new(),
                    exports: Vec::new(),
                    tls: Some(rosettost_pe::TlsDirectory {
                        raw_data_rva: 0x2000,
                        raw_data_size: 8,
                        zero_fill: 8,
                        index_rva: 0x2100,
                        callbacks_rva: 0x2200,
                        callback_rvas: vec![0x1000],
                        characteristics: 0,
                    }),
                },
                LoadedModule {
                    name: "helper.dll".to_string(),
                    rva_offset: 0x10000,
                    image_size: 0x10000,
                    preferred_base: 0x1_8000_0000,
                    dll_main_rva: Some(0x11000),
                    relocations: Vec::new(),
                    exports: Vec::new(),
                    tls: None,
                },
            ],
            functions: vec![lifted(0x1000, &["return;"]), lifted(0x11000, &["return;"])],
            iat_lowerings,
            iat_patches: Default::default(),
            dynamic_lowerings: Vec::new(),
            required_features: Default::default(),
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
                total_imports: 1,
                supported_imports: 1,
                unsupported_imports: Vec::new(),
                supported_details: Vec::new(),
                required_features: Default::default(),
                companion_dlls: vec!["helper.dll".to_string()],
                warnings: Vec::new(),
            },
        }
    }

    /// The per-architecture runtime templates (indirect dispatch, DllMain and TLS callback
    /// notifications, static TLS blocks)
    /// must produce C that compiles for every guest architecture.
    #[test]
    fn runtime_with_companion_dll_compiles_for_every_architecture() {
        for arch in [Architecture::X64, Architecture::Arm64, Architecture::X86] {
            let src = emit_c_source(&module_with_dll(arch));
            for needle in [
                "void rt_call_indirect(CpuState *c, uint64_t target, uint64_t ret_va) {",
                "void rt_tail_indirect(CpuState *c, uint64_t target) {",
                "static void rt_detach_dlls(void) {",
                "static void rt_loader_thread_attach(uint64_t stack_top) {",
                "static bool rt_loader_process_attach(uint64_t stack_top) {",
                "    { 0x10000u, 0x1000u, -1, \"helper.dll\" },",
                "    { 0x0u, 0x0u, 0, \"app.exe\" },",
                "    { 0x0u, 0x2000u, 0x8u, 0x8u, 0x2100u, 0x2200u, 1u },",
            ] {
                assert_eq!(src.matches(needle).count(), 1, "{arch:?}: {needle}");
            }
            let mut clang = Command::new("clang")
                .args(["-fsyntax-only", "-Wno-unused-function"])
                .args(syntax_check_args(&module_with_dll(arch)))
                .arg("-")
                .stdin(std::process::Stdio::piped())
                .stderr(std::process::Stdio::piped())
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
                "{arch:?} runtime does not compile:\n{}",
                String::from_utf8_lossy(&out.stderr)
            );
        }
    }

    /// Compiles and runs `program` with the host clang and returns its exit status.
    fn run_c(program: &str) -> std::process::ExitStatus {
        let dir = make_scratch_dir().unwrap();
        let (src, exe) = (dir.join("t.c"), dir.join("t"));
        fs::write(&src, program).unwrap();
        let cc = Command::new("clang")
            .arg("-o")
            .arg(&exe)
            .arg(&src)
            .output()
            .expect("clang is required to build Rosettost output");
        assert!(
            cc.status.success(),
            "{}",
            String::from_utf8_lossy(&cc.stderr)
        );
        let status = Command::new(&exe).status().unwrap();
        let _ = fs::remove_dir_all(&dir);
        status
    }

    #[test]
    fn emitted_len_matches_the_emitted_function() {
        for f in [
            lifted(0x1000, &[]),
            lifted(0x12345, &["c->rax = 1;", "return;"]),
        ] {
            for resumable in [false, true] {
                let f = LiftedFunction {
                    resumable,
                    ..f.clone()
                };
                let mut c = Vec::new();
                write_function(&mut c, &f).unwrap();
                assert_eq!(emitted_len(&f), c.len() as u64);
            }
        }
    }

    #[test]
    fn image_literal_keeps_every_byte() {
        // Every byte value, escapes followed by digits, quotes, backslashes, a would-be
        // trigraph, a long line and trailing zeros the literal leaves out.
        let mut image: Vec<u8> = (0..=255u8).collect();
        image.extend_from_slice(b"\x017\x0089\x7f0\"\\??=?\n1");
        image.extend(std::iter::repeat_n(b'x', 300));
        image.extend_from_slice(&[0, 0, 0]);
        let mut module = module_with_dll(Architecture::X64);
        module.virtual_image = image.clone();
        let mut program = emit_image_c(&module, false);
        program.push_str("#include <string.h>\nstatic const uint8_t want[] = {");
        for b in &image {
            write!(program, "{b},").unwrap();
        }
        writeln!(
            program,
            "}};\nint main(void) {{ return g_pe_image_size != {} || sizeof(g_pe_image_bytes) != sizeof(want) || memcmp(g_pe_image_bytes, want, sizeof(want)) != 0; }}",
            image.len()
        )
        .unwrap();
        assert!(run_c(&program).success(), "image bytes changed");
    }

    #[test]
    fn guest_fn_table_finds_every_function_and_nothing_else() {
        let mut module = module_with_dll(Architecture::X64);
        // Out of order, as lifters may produce them.
        module.functions = [0x3000u32, 0x1000, 0x2000, 0x2010]
            .iter()
            .map(|&rva| lifted(rva, &[]))
            .collect();
        let mut program = String::from(
            "#include <stdint.h>\n#include <stddef.h>\ntypedef struct CpuState { int hits; uint32_t last; } CpuState;\n",
        );
        for f in &module.functions {
            writeln!(
                program,
                "void {}(CpuState *c) {{ c->hits++; c->last = 0x{:x}u; }}",
                f.name, f.rva
            )
            .unwrap();
        }
        emit_guest_fn_table(&mut program, Functions::InModule(&module.functions));
        program.push_str(
            "int main(void) {\n\
    const uint32_t present[] = {0x1000u, 0x2000u, 0x2010u, 0x3000u};\n\
    const uint64_t absent[] = {0u, 0xfffu, 0x1001u, 0x2008u, 0x3001u, 0x100000000ULL + 0x1000u};\n\
    CpuState c = {0, 0};\n\
    for (size_t i = 0; i < 4; i++) { RtGuestFn fn = rt_guest_fn_at(present[i]); if (!fn) return 1; fn(&c); if (c.last != present[i]) return 2; }\n\
    for (size_t i = 0; i < 6; i++) if (rt_guest_fn_at(absent[i])) return 3;\n\
    return c.hits == 4 ? 0 : 4;\n\
}\n",
        );
        assert!(run_c(&program).success(), "{program}");

        module.functions.clear();
        let mut empty = String::from(
            "#include <stdint.h>\n#include <stddef.h>\ntypedef struct CpuState CpuState;\n",
        );
        emit_guest_fn_table(&mut empty, Functions::InModule(&module.functions));
        empty.push_str("int main(void) { return rt_guest_fn_at(0x1000u) != NULL; }\n");
        assert!(run_c(&empty).success());
    }

    #[test]
    fn written_functions_emit_the_same_c_as_the_module() {
        let mut module = module_with_dll(Architecture::Arm64);
        module.functions = vec![
            lifted(0x1000, &["c->x[0] = 1;", "return;"]),
            lifted(
                0x1010,
                &["rt_trap(\"unsupported ARM64 instruction 0x1e602820 at RVA 0x1010\");"],
            ),
            lifted(0x1020, &[]),
            lifted(0x2000, &["rt_a64_set_fpsr(c, 0);", "return;"]),
        ];
        let mut writer = LiftedCodeWriter::new().unwrap();
        for f in &module.functions {
            writer.push(f).unwrap();
        }
        let code = writer.finish().unwrap();
        let functions = std::mem::take(&mut module.functions);
        let (kept, written) = (Functions::InModule(&functions), Functions::Written(&code));

        let mut from_file = Vec::new();
        write_c_source(&module, written, &mut from_file).unwrap();
        module.functions = functions.clone();
        assert_eq!(
            String::from_utf8(from_file).unwrap(),
            emit_c_source(&module)
        );

        // A code unit's share of the functions.
        let (mut a, mut b) = (Vec::new(), Vec::new());
        kept.write_c(1..3, &mut a).unwrap();
        written.write_c(1..3, &mut b).unwrap();
        assert_eq!(a, b);
        assert_eq!(kept.emitted_lens(), written.emitted_lens());
        assert_eq!(kept.rvas_and_names(), written.rvas_and_names());
        assert!(kept.touches_fpsr() && written.touches_fpsr());
        assert_eq!(code.unsupported_sites(), &scan_functions(&functions));
    }

    #[test]
    fn scan_of_clean_code_is_empty() {
        let sites = scan_functions(&[lifted(0x1000, &["c->rax = 0;", "return;"])]);
        assert!(sites.is_empty());
        assert_eq!(sites.functions, 0);
    }

    #[test]
    fn classify_counts_every_lifter_gap_message() {
        // One message per lifter trap that marks a translation gap; each must be counted.
        for (msg, group) in [
            (
                "unsupported register at RVA 0x1000: vpermq ymm0,ymm1,1Bh",
                "vpermq",
            ),
            (
                "unsupported x87 load at RVA 0x1000: fld tbyte ptr [rax]",
                "fld",
            ),
            (
                "unsupported x87 store at RVA 0x1000: fstp tbyte ptr [rax]",
                "fstp",
            ),
            (
                "unsupported ARM64 SIMD/FP instruction 0x4ea11c20 at 0x1000",
                "ARM64 SIMD/FP data-processing (vector three-same)",
            ),
            (
                "unsupported ARM64 SIMD/FP instruction 0x4e284820 at RVA 0x1000",
                "ARM64 SIMD/FP data-processing (crypto AES)",
            ),
            (
                "unsupported ARM64 SIMD/FP instruction 0x6e809400 at RVA 0x1000",
                "ARM64 SIMD/FP data-processing (vector three-same extra (dot product, rounding doubling))",
            ),
            (
                "unsupported ARM64 SIMD/FP instruction 0x1ee24000 at RVA 0x1000",
                "ARM64 SIMD/FP data-processing (scalar FP16)",
            ),
            (
                "unsupported ARM64 SIMD/FP instruction 0x0de0e400 at RVA 0x1000",
                "ARM64 load/store (SIMD single structure)",
            ),
            (
                "unsupported ARM64 instruction 0x04a00000 at RVA 0x1000",
                "ARM64 reserved/SME/SVE (SVE)",
            ),
            (
                "unsupported ARM64 instruction 0x8007000e at RVA 0x1000",
                "ARM64 reserved/SME/SVE (SME)",
            ),
            (
                "ARM64 unsupported dp1 opcode=9 at 0x1000",
                "ARM64 data-processing (1 source)",
            ),
            (
                "ARM64 unsupported exclusive/atomic 0x1000",
                "ARM64 atomic/exclusive",
            ),
            (
                "ARM64 unsupported system register access 0x1000",
                "ARM64 system register access",
            ),
        ] {
            assert_eq!(classify_trap_message(msg).as_deref(), Some(group), "{msg}");
        }
    }
}
