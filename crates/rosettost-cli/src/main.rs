use anyhow::{Context, Result, bail};
use clap::{Parser, Subcommand};
use rosettost_codegen::{CompileTarget, UnsupportedSites, build_output, scan_unsupported_sites};
use rosettost_ir::audit_pe_graph;
use rosettost_lift::{
    LiftOptions, default_dll_search_dirs, discover_companion_dlls, lift_pe_with_dlls,
};
use rosettost_pe::PeFile;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::{Command, ExitCode};
use std::sync::atomic::{AtomicU64, Ordering};

static RUN_SCRATCH_COUNTER: AtomicU64 = AtomicU64::new(0);

#[derive(Parser)]
#[command(
    name = "rosettost",
    version,
    about = "Ahead-of-time static translator from Windows PE apps to native Apple Silicon macOS .app bundles"
)]
struct Cli {
    #[command(subcommand)]
    command: Commands,
}

#[derive(Subcommand)]
enum Commands {
    /// Inspect a Windows PE binary and print a pre-flight compatibility report.
    Inspect {
        /// Path to the Windows .exe or .dll file.
        input: PathBuf,
        /// Additional directories to search for companion DLLs.
        #[arg(long)]
        dll_dir: Vec<PathBuf>,
        /// Emit the compatibility report as JSON.
        #[arg(long)]
        json: bool,
    },
    /// Translate a Windows PE binary into a native Apple Silicon .app bundle (or C source / host test binary).
    Convert {
        /// Path to the Windows .exe file.
        input: PathBuf,
        /// Output path (for example MyApp.app).
        #[arg(short, long)]
        output: PathBuf,
        /// Additional directories to search for companion DLLs.
        #[arg(long)]
        dll_dir: Vec<PathBuf>,
        /// Allow generating logging stubs for unsupported Win32 imports.
        #[arg(long)]
        allow_stubs: bool,
        /// Emit the generated C source and .app skeleton without invoking clang.
        #[arg(long)]
        emit_only: bool,
        /// Build a host-native executable (for running end-to-end verification tests on Linux).
        #[arg(long)]
        host_binary: bool,
    },
    /// Translate a Windows .exe to a temporary native binary and run it directly.
    Run {
        /// Path to the Windows .exe file.
        input: PathBuf,
        /// Additional directories to search for companion DLLs.
        #[arg(long)]
        dll_dir: Vec<PathBuf>,
        /// Allow generating logging stubs for unsupported Win32 imports.
        #[arg(long)]
        allow_stubs: bool,
        /// Arguments forwarded to the translated Windows executable.
        #[arg(trailing_var_arg = true, allow_hyphen_values = true)]
        args: Vec<String>,
    },
}

fn main() -> ExitCode {
    match try_main() {
        Ok(code) => code,
        Err(err) => {
            eprintln!("Error: {err:?}");
            ExitCode::FAILURE
        }
    }
}

fn try_main() -> Result<ExitCode> {
    let cli = Cli::parse();
    match cli.command {
        Commands::Inspect {
            input,
            dll_dir,
            json,
        } => {
            cmd_inspect(&input, &dll_dir, json)?;
            Ok(ExitCode::SUCCESS)
        }
        Commands::Convert {
            input,
            output,
            dll_dir,
            allow_stubs,
            emit_only,
            host_binary,
        } => {
            cmd_convert(
                &input,
                &output,
                &dll_dir,
                allow_stubs,
                emit_only,
                host_binary,
            )?;
            Ok(ExitCode::SUCCESS)
        }
        Commands::Run {
            input,
            dll_dir,
            allow_stubs,
            args,
        } => cmd_run(&input, &dll_dir, allow_stubs, &args),
    }
}

fn cmd_inspect(input: &Path, extra_dll_dirs: &[PathBuf], json: bool) -> Result<()> {
    let bytes = fs::read(input).with_context(|| format!("reading {}", input.display()))?;
    let pe = PeFile::parse(bytes).with_context(|| format!("parsing PE {}", input.display()))?;
    let main_exe_name = input.file_name().and_then(|s| s.to_str());
    let search_dirs = default_dll_search_dirs(input, extra_dll_dirs);
    let dlls = discover_companion_dlls(&pe, main_exe_name, &search_dirs)
        .with_context(|| format!("discovering companion DLLs for {}", input.display()))?;
    let report = audit_pe_graph(main_exe_name, &pe, &dlls);

    // Lift with stubs allowed so the instruction scan also runs for binaries that are
    // blocked by their imports; the import verdict comes from `report` either way.
    let sites = if report.architecture_supported {
        lift_pe_with_dlls(
            &pe,
            main_exe_name,
            &dlls,
            &app_name_for(input),
            LiftOptions { allow_stubs: true },
        )
        .map(|module| scan_unsupported_sites(&module))
        .map_err(|e| e.to_string())
    } else {
        Err("architecture not supported".to_string())
    };
    let status = inspect_status(report.is_clean(), &sites);

    if json {
        let mut value = serde_json::to_value(&report)?;
        if let Some(obj) = value.as_object_mut() {
            obj.insert(
                "unsupported_instructions".to_string(),
                match &sites {
                    Ok(s) => serde_json::json!({
                        "total_sites": s.total_sites,
                        "functions": s.functions,
                        "by_mnemonic": s
                            .by_mnemonic
                            .iter()
                            .map(|(m, n)| serde_json::json!({ "mnemonic": m, "count": n }))
                            .collect::<Vec<_>>(),
                    }),
                    Err(e) => serde_json::json!({ "error": e }),
                },
            );
            obj.insert("status".to_string(), serde_json::json!(status.code()));
        }
        println!("{}", serde_json::to_string_pretty(&value)?);
        return Ok(());
    }

    println!("File: {}", input.display());
    println!(
        "Architecture: {} ({})",
        report.architecture.display_name(),
        if report.architecture_supported {
            "supported"
        } else {
            "planned"
        }
    );
    println!("Subsystem: {:?}", report.subsystem);
    println!("Entry point RVA: 0x{:x}", report.entry_point_rva);
    if !report.companion_dlls.is_empty() {
        println!("Companion DLLs: {}", report.companion_dlls.join(", "));
    }
    println!(
        "Imports: {}/{} supported",
        report.supported_imports, report.total_imports
    );

    if !report.required_features.is_empty() {
        let feats: Vec<String> = report
            .required_features
            .iter()
            .map(|f| format!("{f:?}"))
            .collect();
        println!("Minimal native glue needed: {}", feats.join(", "));
    } else {
        println!("Minimal native glue needed: none (direct inline lowering only)");
    }

    if !report.warnings.is_empty() {
        println!("\nWarnings:");
        for w in &report.warnings {
            println!("  - [{}] {}", w.kind, w.detail);
        }
    }

    if !report.unsupported_imports.is_empty() {
        println!(
            "\nUnsupported imports ({}):",
            report.unsupported_imports.len()
        );
        for imp in &report.unsupported_imports {
            println!("  - {}!{} (IAT 0x{:x})", imp.dll, imp.symbol, imp.iat_rva);
        }
    }

    if !report.supported_details.is_empty() {
        println!("\nSupported API lowerings:");
        for imp in &report.supported_details {
            println!(
                "  - {}!{} -> {}",
                imp.dll,
                imp.symbol,
                imp.macos_equivalent.as_deref().unwrap_or("native")
            );
        }
    }

    match &sites {
        Ok(s) if s.is_empty() => println!("\nUnsupported instructions: none"),
        Ok(s) => println!(
            "\nUnsupported instructions: {} sites in {} functions (top: {})",
            s.total_sites,
            s.functions,
            s.top_summary(8)
        ),
        Err(e) => println!("\nUnsupported instructions: not scanned ({e})"),
    }

    println!("\nStatus: {}", status.describe());
    Ok(())
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum InspectStatus {
    Ready,
    ReadyWithTraps { sites: usize, functions: usize },
    Blocked,
}

impl InspectStatus {
    fn code(self) -> &'static str {
        match self {
            InspectStatus::Ready => "READY",
            InspectStatus::ReadyWithTraps { .. } => "READY_WITH_UNSUPPORTED_INSTRUCTIONS",
            InspectStatus::Blocked => "BLOCKED",
        }
    }

    fn describe(self) -> String {
        match self {
            InspectStatus::Ready => "READY".to_string(),
            InspectStatus::ReadyWithTraps { sites, functions } => format!(
                "READY with {sites} unsupported instruction sites in {functions} functions; these crash if reached"
            ),
            InspectStatus::Blocked => "BLOCKED".to_string(),
        }
    }
}

fn inspect_status(imports_clean: bool, sites: &Result<UnsupportedSites, String>) -> InspectStatus {
    match sites {
        _ if !imports_clean => InspectStatus::Blocked,
        Ok(s) if s.is_empty() => InspectStatus::Ready,
        Ok(s) => InspectStatus::ReadyWithTraps {
            sites: s.total_sites,
            functions: s.functions,
        },
        // A binary we cannot lift is not ready, whatever its imports say.
        Err(_) => InspectStatus::Blocked,
    }
}

fn app_name_for(input: &Path) -> String {
    input
        .file_stem()
        .and_then(|s| s.to_str())
        .unwrap_or("RosettostApp")
        .to_string()
}

fn cmd_convert(
    input: &Path,
    output: &Path,
    extra_dll_dirs: &[PathBuf],
    allow_stubs: bool,
    emit_only: bool,
    host_binary: bool,
) -> Result<()> {
    let bytes = fs::read(input).with_context(|| format!("reading {}", input.display()))?;
    let pe = PeFile::parse(bytes).with_context(|| format!("parsing PE {}", input.display()))?;
    let main_exe_name = input.file_name().and_then(|s| s.to_str());
    let search_dirs = default_dll_search_dirs(input, extra_dll_dirs);
    let dlls = discover_companion_dlls(&pe, main_exe_name, &search_dirs)
        .with_context(|| format!("discovering companion DLLs for {}", input.display()))?;
    let app_name = app_name_for(input);

    let module = lift_pe_with_dlls(
        &pe,
        main_exe_name,
        &dlls,
        &app_name,
        LiftOptions { allow_stubs },
    )
    .with_context(|| format!("lifting {}", input.display()))?;

    let target = if emit_only {
        CompileTarget::EmitOnly
    } else if host_binary {
        CompileTarget::HostNativeBinary
    } else if cfg!(target_os = "macos") {
        CompileTarget::MacOsArm64App
    } else {
        bail!(
            "Apple Silicon .app linking requires macOS (run with --emit-only to generate the .app skeleton and C source, or --host-binary to run a Linux verification build)"
        );
    };

    let result = build_output(&module, output, target)
        .with_context(|| format!("generating output at {}", output.display()))?;

    let dll_note = if dlls.is_empty() {
        String::new()
    } else {
        format!(", {} companion DLL(s) linked", dlls.len())
    };
    println!(
        "Converted {} ({} lifted functions, {}/{} imports lowered{dll_note})",
        input.display(),
        module.functions.len(),
        module.report.supported_imports,
        module.report.total_imports
    );
    println!("Output: {}", result.output_path.display());
    if !result.frameworks.is_empty() {
        println!("Linked macOS frameworks: {}", result.frameworks.join(", "));
    }
    let sites = scan_unsupported_sites(&module);
    if !sites.is_empty() {
        println!(
            "Warning: {} unsupported instruction sites in {} functions compile to runtime traps; the app crashes if it reaches one (top: {})",
            sites.total_sites,
            sites.functions,
            sites.top_summary(8)
        );
    }
    Ok(())
}

fn cmd_run(
    input: &Path,
    extra_dll_dirs: &[PathBuf],
    allow_stubs: bool,
    args: &[String],
) -> Result<ExitCode> {
    let bytes = fs::read(input).with_context(|| format!("reading {}", input.display()))?;
    let pe = PeFile::parse(bytes).with_context(|| format!("parsing PE {}", input.display()))?;
    let main_exe_name = input.file_name().and_then(|s| s.to_str());
    let search_dirs = default_dll_search_dirs(input, extra_dll_dirs);
    let dlls = discover_companion_dlls(&pe, main_exe_name, &search_dirs)
        .with_context(|| format!("discovering companion DLLs for {}", input.display()))?;
    let app_name = app_name_for(input);

    let module = lift_pe_with_dlls(
        &pe,
        main_exe_name,
        &dlls,
        &app_name,
        LiftOptions { allow_stubs },
    )
    .with_context(|| format!("lifting {}", input.display()))?;

    let guest_exe_path = fs::canonicalize(input).unwrap_or_else(|_| input.to_path_buf());
    let scratch = make_run_scratch_dir()?;
    let run_res = (|| -> Result<ExitCode> {
        let (target, out_path) = if cfg!(target_os = "macos") {
            (
                CompileTarget::MacOsArm64App,
                scratch.join(format!("{app_name}.app")),
            )
        } else {
            (CompileTarget::HostNativeBinary, scratch.join(&app_name))
        };

        let built = build_output(&module, &out_path, target)
            .with_context(|| format!("building runnable output for {}", input.display()))?;
        let exe_path = built.source_path;

        let status = Command::new(&exe_path)
            .env("ROSETTOST_GUEST_EXE_PATH", &guest_exe_path)
            .args(args)
            .status()
            .with_context(|| format!("executing {}", exe_path.display()))?;

        let code = status
            .code()
            .map(|c| ExitCode::from((c & 0xFF) as u8))
            .unwrap_or(ExitCode::FAILURE);
        Ok(code)
    })();
    let _ = fs::remove_dir_all(&scratch);
    run_res
}

fn make_run_scratch_dir() -> Result<PathBuf> {
    let seq = RUN_SCRATCH_COUNTER.fetch_add(1, Ordering::Relaxed);
    let pid = std::process::id();
    let mut builder = fs::DirBuilder::new();
    #[cfg(unix)]
    {
        use std::os::unix::fs::DirBuilderExt;
        builder.mode(0o700);
    }
    for attempt in 0..1000u32 {
        let dir = std::env::temp_dir().join(format!("rosettost-run-{pid}-{seq}-{attempt}"));
        match builder.create(&dir) {
            Ok(()) => return Ok(dir),
            Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => continue,
            Err(e) => return Err(e.into()),
        }
    }
    bail!("failed to create private temporary directory for rosettost run")
}
