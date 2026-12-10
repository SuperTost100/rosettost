use anyhow::{Context, Result, bail};
use clap::{Parser, Subcommand};
use rosettost_codegen::{
    BuildProgress, CompileTarget, EmitResult, LiftedCode, LiftedCodeWriter, SiteScanner,
    UnsupportedSites, build_output_from_code,
};
use rosettost_ir::{TranslatedModule, audit_pe_graph};
use rosettost_lift::{
    LiftError, LiftOptions, add_runtime_dlls, default_dll_search_dirs, discover_companion_dlls,
    lift_pe_to_sink,
};
use rosettost_pe::PeFile;
use std::fs;
use std::io::{IsTerminal, Write};
use std::path::{Path, PathBuf};
use std::process::{Command, ExitCode};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Arc, Condvar, Mutex};
use std::thread;
use std::time::{Duration, Instant};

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
        /// Also link this DLL, which the program loads by name at run time (a plugin or a
        /// Python extension module). Repeat for each one.
        #[arg(long = "load-dll", value_name = "FILE")]
        load_dll: Vec<PathBuf>,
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
        /// Also link this DLL, which the program loads by name at run time (a plugin or a
        /// Python extension module). Repeat for each one.
        #[arg(long = "load-dll", value_name = "FILE")]
        load_dll: Vec<PathBuf>,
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
        /// Also link this DLL, which the program loads by name at run time (a plugin or a
        /// Python extension module). Repeat for each one.
        #[arg(long = "load-dll", value_name = "FILE")]
        load_dll: Vec<PathBuf>,
        /// Allow generating logging stubs for unsupported Win32 imports.
        #[arg(long)]
        allow_stubs: bool,
        /// Translate from scratch without reading or writing the translation cache.
        #[arg(long)]
        no_cache: bool,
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
            load_dll,
            json,
        } => {
            cmd_inspect(&input, &dll_dir, &load_dll, json)?;
            Ok(ExitCode::SUCCESS)
        }
        Commands::Convert {
            input,
            output,
            dll_dir,
            load_dll,
            allow_stubs,
            emit_only,
            host_binary,
        } => {
            cmd_convert(
                &input,
                &output,
                &dll_dir,
                &load_dll,
                allow_stubs,
                emit_only,
                host_binary,
            )?;
            Ok(ExitCode::SUCCESS)
        }
        Commands::Run {
            input,
            dll_dir,
            load_dll,
            allow_stubs,
            no_cache,
            args,
        } => cmd_run(&input, &dll_dir, &load_dll, allow_stubs, no_cache, &args),
    }
}

/// On a Mac, says that an x64 image without relocations based below 4 GB will load elsewhere,
/// and how many of its addresses the translation patches.
fn note_moved_image(pe: &PeFile, module: &rosettost_ir::TranslatedModule, name: &str) {
    if !cfg!(target_os = "macos") || pe.image_base >= 1 << 32 {
        return;
    }
    // The lifter's plan covers the main image only, so its counts are the ones it acted on.
    let Some(plan) = module
        .report
        .warnings
        .iter()
        .find(|w| w.kind == "moves_image")
    else {
        return;
    };
    eprintln!(
        "[rosettost] {name} {} (`rosettost inspect` lists the sites to check).",
        plan.detail
    );
}

fn cmd_inspect(
    input: &Path,
    extra_dll_dirs: &[PathBuf],
    load_dlls: &[PathBuf],
    json: bool,
) -> Result<()> {
    let bytes = fs::read(input).with_context(|| format!("reading {}", input.display()))?;
    let pe = PeFile::parse(bytes).with_context(|| format!("parsing PE {}", input.display()))?;
    let main_exe_name = input.file_name().and_then(|s| s.to_str());
    let search_dirs = default_dll_search_dirs(input, extra_dll_dirs);
    let mut dlls = discover_companion_dlls(&pe, main_exe_name, &search_dirs)
        .with_context(|| format!("discovering companion DLLs for {}", input.display()))?;
    add_runtime_dlls(&pe, main_exe_name, &search_dirs, &mut dlls, load_dlls)
        .context("adding the DLLs named by --load-dll")?;
    let mut report = audit_pe_graph(main_exe_name, &pe, &dlls);

    // Lift with stubs allowed so the instruction scan also runs for binaries that are
    // blocked by their imports; the import verdict comes from `report` either way. Lifting
    // also adds what moving an image without relocations involves (`moves_image` warnings).
    // Each function is scanned and dropped as soon as it is lifted.
    let sites = if report.architecture_supported {
        let mut scanner = SiteScanner::default();
        lift_pe_to_sink(
            &pe,
            main_exe_name,
            &dlls,
            &app_name_for(input),
            LiftOptions {
                allow_stubs: true,
                resumable: resumable_requested(),
            },
            &mut |f| {
                scanner.add(&f);
                Ok(())
            },
        )
        .map(|module| {
            if module
                .report
                .warnings
                .iter()
                .any(|w| w.kind == "moves_image")
            {
                report.warnings.retain(|w| w.kind != "relocs_stripped");
            }
            report.warnings.extend(
                module
                    .report
                    .warnings
                    .iter()
                    .filter(|w| w.kind.starts_with("move"))
                    .cloned(),
            );
            scanner.finish()
        })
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
    load_dlls: &[PathBuf],
    allow_stubs: bool,
    emit_only: bool,
    host_binary: bool,
) -> Result<()> {
    let progress = Progress::new();
    progress.phase("reading and lifting");
    let bytes = fs::read(input).with_context(|| format!("reading {}", input.display()))?;
    let pe = PeFile::parse(bytes).with_context(|| format!("parsing PE {}", input.display()))?;
    let main_exe_name = input.file_name().and_then(|s| s.to_str());
    let search_dirs = default_dll_search_dirs(input, extra_dll_dirs);
    let mut dlls = discover_companion_dlls(&pe, main_exe_name, &search_dirs)
        .with_context(|| format!("discovering companion DLLs for {}", input.display()))?;
    add_runtime_dlls(&pe, main_exe_name, &search_dirs, &mut dlls, load_dlls)
        .context("adding the DLLs named by --load-dll")?;
    let app_name = app_name_for(input);

    let (module, code) = lift_to_code(
        &pe,
        main_exe_name,
        &dlls,
        &app_name,
        LiftOptions {
            allow_stubs,
            resumable: resumable_requested(),
        },
        &staging_dir(output),
    )
    .with_context(|| format!("lifting {}", input.display()))?;
    note_moved_image(&pe, &module, main_exe_name.unwrap_or("the program"));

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

    let lift_time = progress.elapsed();
    let build_start = Instant::now();
    let result = build_with_progress(&module, &code, output, target, &progress)
        .with_context(|| format!("generating output at {}", output.display()))?;
    let build_time = build_start.elapsed();
    progress.finish();

    let dll_note = if dlls.is_empty() {
        String::new()
    } else {
        format!(", {} companion DLL(s) linked", dlls.len())
    };
    println!(
        "Converted {} ({} lifted functions, {}/{} imports lowered{dll_note})",
        input.display(),
        code.len(),
        module.report.supported_imports,
        module.report.total_imports
    );
    println!("Output: {}", result.output_path.display());
    if !result.frameworks.is_empty() {
        println!("Linked macOS frameworks: {}", result.frameworks.join(", "));
    }
    let sites = code.unsupported_sites();
    if !sites.is_empty() {
        println!(
            "Warning: {} unsupported instruction sites in {} functions compile to runtime traps; the app crashes if it reaches one (top: {})",
            sites.total_sites,
            sites.functions,
            sites.top_summary(8)
        );
    }
    if target != CompileTarget::EmitOnly {
        println!("{}", timing_summary(lift_time, build_time, &result));
    }
    Ok(())
}

/// One line that says where the conversion spent its time.
fn timing_summary(lift: Duration, build: Duration, result: &EmitResult) -> String {
    let st = &result.stats;
    let emit = build.saturating_sub(st.compile_time + st.link_time + st.sign_time);
    let sign = if st.sign_time.is_zero() {
        String::new()
    } else {
        format!(", sign {:.1} s", st.sign_time.as_secs_f64())
    };
    format!(
        "Time: {:.1} s (read and lift {:.1} s, write C {:.1} s, clang {:.1} s for {} units on {} jobs, link {:.1} s{sign})",
        (lift + build).as_secs_f64(),
        lift.as_secs_f64(),
        emit.as_secs_f64(),
        st.compile_time.as_secs_f64(),
        st.units,
        st.jobs,
        st.link_time.as_secs_f64()
    )
}

/// Lifts the program with its functions written out as C to a scratch file in `staging` while
/// they are lifted, so a big program's C is never all in memory.
fn lift_to_code(
    pe: &PeFile,
    main_exe_name: Option<&str>,
    dlls: &[(String, PeFile)],
    app_name: &str,
    options: LiftOptions,
    staging: &Path,
) -> Result<(TranslatedModule, LiftedCode), LiftError> {
    let mut writer = LiftedCodeWriter::new_in(staging).map_err(LiftError::Output)?;
    let module = lift_pe_to_sink(pe, main_exe_name, dlls, app_name, options, &mut |f| {
        writer.push(&f).map_err(LiftError::Output)
    })?;
    Ok((module, writer.finish().map_err(LiftError::Output)?))
}

/// Where the lifted C waits while `output` is built: the closest folder above `output` that
/// exists, so the C, which can take gigabytes, goes on the output's filesystem and not on a
/// temporary one that may be small.
fn staging_dir(output: &Path) -> PathBuf {
    let mut dir = output;
    while let Some(parent) = dir.parent() {
        if parent.as_os_str().is_empty() {
            break;
        }
        if parent.is_dir() {
            return parent.to_path_buf();
        }
        dir = parent;
    }
    PathBuf::from(".")
}

fn build_with_progress(
    module: &TranslatedModule,
    code: &LiftedCode,
    output: &Path,
    target: CompileTarget,
    progress: &Progress,
) -> Result<EmitResult, rosettost_codegen::CodegenError> {
    progress.phase("writing C");
    build_output_from_code(module, code, output, target, &|p| match p {
        BuildProgress::Compiling(c) => progress.phase(&format!(
            "compiling {}% ({}/{} units, {} jobs)",
            c.percent(),
            c.done_units,
            c.total_units,
            c.jobs
        )),
        BuildProgress::Linking => progress.phase("linking"),
        BuildProgress::Signing => progress.phase("signing"),
    })
}

/// A progress line on stderr for long conversions. It shows only when stderr is a terminal
/// and the conversion has run for a second, so short conversions and piped or logged output
/// get nothing extra, and it is erased when the conversion ends. A thread redraws it five
/// times a second, so the line appears and its clock runs even while no unit finishes.
struct Progress {
    start: Instant,
    /// `None` when stderr is not a terminal.
    line: Option<Arc<ProgressLine>>,
    ticker: Mutex<Option<thread::JoinHandle<()>>>,
}

struct ProgressLine {
    start: Instant,
    state: Mutex<ProgressState>,
    stop: Condvar,
}

#[derive(Default)]
struct ProgressState {
    text: String,
    shown: bool,
    stopped: bool,
}

impl Progress {
    fn new() -> Self {
        let start = Instant::now();
        if !std::io::stderr().is_terminal() {
            return Progress {
                start,
                line: None,
                ticker: Mutex::new(None),
            };
        }
        let line = Arc::new(ProgressLine {
            start,
            state: Mutex::new(ProgressState::default()),
            stop: Condvar::new(),
        });
        let ticker_line = Arc::clone(&line);
        let ticker = thread::spawn(move || ticker_line.run());
        Progress {
            start,
            line: Some(line),
            ticker: Mutex::new(Some(ticker)),
        }
    }

    fn elapsed(&self) -> Duration {
        self.start.elapsed()
    }

    fn phase(&self, text: &str) {
        if let Some(line) = &self.line {
            let mut st = line.state.lock().unwrap();
            st.text.clear();
            st.text.push_str(text);
        }
    }

    fn finish(&self) {
        let Some(line) = &self.line else {
            return;
        };
        line.state.lock().unwrap().stopped = true;
        line.stop.notify_all();
        if let Some(ticker) = self.ticker.lock().unwrap().take() {
            let _ = ticker.join();
        }
        let mut st = line.state.lock().unwrap();
        if st.shown {
            eprint!("\r\x1b[2K");
            let _ = std::io::stderr().flush();
            st.shown = false;
        }
    }
}

impl ProgressLine {
    fn run(&self) {
        let mut st = self.state.lock().unwrap();
        loop {
            st = self
                .stop
                .wait_timeout(st, Duration::from_millis(200))
                .unwrap()
                .0;
            if st.stopped {
                return;
            }
            let secs = self.start.elapsed().as_secs();
            if secs >= 1 && !st.text.is_empty() {
                eprint!("\r\x1b[2Krosettost: {} [{secs} s]", st.text);
                let _ = std::io::stderr().flush();
                st.shown = true;
            }
        }
    }
}

impl Drop for Progress {
    fn drop(&mut self) {
        self.finish();
    }
}

fn cmd_run(
    input: &Path,
    extra_dll_dirs: &[PathBuf],
    load_dlls: &[PathBuf],
    allow_stubs: bool,
    no_cache: bool,
    args: &[String],
) -> Result<ExitCode> {
    let bytes = fs::read(input).with_context(|| format!("reading {}", input.display()))?;
    let pe = PeFile::parse(bytes).with_context(|| format!("parsing PE {}", input.display()))?;
    let main_exe_name = input.file_name().and_then(|s| s.to_str());
    let search_dirs = default_dll_search_dirs(input, extra_dll_dirs);
    let mut dlls = discover_companion_dlls(&pe, main_exe_name, &search_dirs)
        .with_context(|| format!("discovering companion DLLs for {}", input.display()))?;
    add_runtime_dlls(&pe, main_exe_name, &search_dirs, &mut dlls, load_dlls)
        .context("adding the DLLs named by --load-dll")?;
    let app_name = app_name_for(input);

    // Output name inside the build directory, and the executable's path relative to it.
    let (target, out_name, exe_rel) = if cfg!(target_os = "macos") {
        let bundle = format!("{app_name}.app");
        let exe = Path::new(&bundle)
            .join("Contents")
            .join("MacOS")
            .join(&app_name);
        (CompileTarget::MacOsArm64App, bundle, exe)
    } else {
        (
            CompileTarget::HostNativeBinary,
            app_name.clone(),
            PathBuf::from(&app_name),
        )
    };

    let build_into = |dir: &Path| -> Result<()> {
        // Progress is erased when it drops here, before the translated app writes anything.
        let progress = Progress::new();
        progress.phase("lifting");
        let out = dir.join(&out_name);
        let (module, code) = lift_to_code(
            &pe,
            main_exe_name,
            &dlls,
            &app_name,
            LiftOptions {
                allow_stubs,
                resumable: resumable_requested(),
            },
            &staging_dir(&out),
        )
        .with_context(|| format!("lifting {}", input.display()))?;
        build_with_progress(&module, &code, &out, target, &progress)
            .with_context(|| format!("building runnable output for {}", input.display()))?;
        Ok(())
    };

    let cache_entry = if no_cache {
        None
    } else {
        run_cache_root().map(|root| {
            let key = run_cache_key(&pe.raw, main_exe_name.unwrap_or(""), &dlls, allow_stubs);
            root.join(key)
        })
    };

    let guest_exe_path = fs::canonicalize(input).unwrap_or_else(|_| input.to_path_buf());
    if let Some(entry) = cache_entry {
        match cached_translation(&entry, &exe_rel, &build_into)? {
            Ok(exe_path) => return exec_translated(&exe_path, &guest_exe_path, args),
            Err(why) => eprintln!(
                "rosettost: warning: not using the run cache ({why:#}); translating into a temporary directory"
            ),
        }
    }

    let scratch = make_private_dir(&std::env::temp_dir(), "rosettost-run")?;
    let run_res = build_into(&scratch)
        .and_then(|()| exec_translated(&scratch.join(&exe_rel), &guest_exe_path, args));
    let _ = fs::remove_dir_all(&scratch);
    run_res
}

fn exec_translated(exe_path: &Path, guest_exe_path: &Path, args: &[String]) -> Result<ExitCode> {
    let status = Command::new(exe_path)
        .env("ROSETTOST_GUEST_EXE_PATH", guest_exe_path)
        .args(args)
        .status()
        .with_context(|| format!("executing {}", exe_path.display()))?;
    Ok(status
        .code()
        .map(|c| ExitCode::from((c & 0xFF) as u8))
        .unwrap_or(ExitCode::FAILURE))
}

/// `ROSETTOST_RESUMABLE=1` translates any x64 program so its code can continue at every return
/// address, as programs that switch stacks themselves need.
fn resumable_requested() -> bool {
    std::env::var("ROSETTOST_RESUMABLE").as_deref() == Ok("1")
}

/// Per-user directory for `rosettost run` translations: `$ROSETTOST_CACHE_DIR` when set,
/// else `~/Library/Caches/rosettost` on macOS and `$XDG_CACHE_HOME/rosettost` (or
/// `~/.cache/rosettost`) elsewhere. `None` disables caching.
fn run_cache_root() -> Option<PathBuf> {
    let absolute_env = |name: &str| {
        std::env::var_os(name)
            .map(PathBuf::from)
            .filter(|p| p.is_absolute())
    };
    if let Some(dir) = absolute_env("ROSETTOST_CACHE_DIR") {
        return Some(dir.join("run"));
    }
    let base = if cfg!(target_os = "macos") {
        absolute_env("HOME")?.join("Library").join("Caches")
    } else {
        absolute_env("XDG_CACHE_HOME").or_else(|| absolute_env("HOME").map(|h| h.join(".cache")))?
    };
    Some(base.join("rosettost").join("run"))
}

/// Hex key covering everything that changes the translated binary: the input and companion
/// DLL bytes and names, the stub setting, `ROSETTOST_OPT_LEVEL`, `ROSETTOST_RESUMABLE`, the
/// target platform, and the rosettost build itself (version plus the executable's size and
/// modification time, so a rebuilt development binary doesn't reuse stale output).
fn run_cache_key(
    exe_bytes: &[u8],
    exe_name: &str,
    dlls: &[(String, PeFile)],
    allow_stubs: bool,
) -> String {
    use std::hash::{DefaultHasher, Hash, Hasher};
    let self_stamp = std::env::current_exe()
        .and_then(fs::metadata)
        .map(|m| {
            let mtime = m
                .modified()
                .ok()
                .and_then(|t| t.duration_since(std::time::UNIX_EPOCH).ok())
                .map(|d| d.as_nanos())
                .unwrap_or(0);
            (m.len(), mtime)
        })
        .unwrap_or((0, 0));
    let feed = |h: &mut DefaultHasher| {
        env!("CARGO_PKG_VERSION").hash(h);
        self_stamp.hash(h);
        std::env::consts::OS.hash(h);
        std::env::consts::ARCH.hash(h);
        std::env::var("ROSETTOST_OPT_LEVEL").ok().hash(h);
        resumable_requested().hash(h);
        allow_stubs.hash(h);
        exe_name.hash(h);
        exe_bytes.hash(h);
        for (name, dll) in dlls {
            name.hash(h);
            dll.raw.hash(h);
        }
    };
    // shortcut: two salted 64-bit SipHash runs from std (no hashing crate in the tree) give a
    // 128-bit key that is fine against accidental collisions but not against a crafted input;
    // switch to SHA-256 if the cache is ever shared between users or machines.
    let mut a = DefaultHasher::new();
    0u8.hash(&mut a);
    feed(&mut a);
    let mut b = DefaultHasher::new();
    1u8.hash(&mut b);
    feed(&mut b);
    format!("{:016x}{:016x}", a.finish(), b.finish())
}

/// Returns the cached executable for `entry`, translating into the cache first when needed.
/// The outer error is a translation failure. The inner one means the cache can't be used
/// (an I/O error, or a directory or file that another user could have planted), and the
/// caller then translates into a temporary directory instead.
fn cached_translation(
    entry: &Path,
    exe_rel: &Path,
    build_into: &dyn Fn(&Path) -> Result<()>,
) -> Result<Result<PathBuf>> {
    let Some(root) = entry.parent() else {
        return Ok(Err(anyhow::anyhow!("cache entry has no parent")));
    };
    if let Err(e) = create_private_dir_all(root).and_then(|()| ensure_private_dir(root)) {
        return Ok(Err(e));
    }
    match cached_exe(entry, exe_rel) {
        Ok(Some(exe)) => return Ok(Ok(exe)),
        Ok(None) => {}
        Err(e) => return Ok(Err(e)),
    }

    // Build into a private temporary directory next to `entry` and rename it into place, so
    // a concurrent or interrupted run never sees a half-written cache entry.
    let tmp = match make_private_dir(root, "tmp") {
        Ok(tmp) => tmp,
        Err(e) => return Ok(Err(e)),
    };
    if let Err(e) = build_into(&tmp) {
        let _ = fs::remove_dir_all(&tmp);
        return Err(e);
    }
    // An entry without the executable is debris (for example a partly deleted cache), and
    // cached_exe has checked that it is a private directory of ours; replace it.
    if fs::symlink_metadata(entry).is_ok() && matches!(cached_exe(entry, exe_rel), Ok(None)) {
        let _ = fs::remove_dir_all(entry);
    }
    let renamed = fs::rename(&tmp, entry);
    if renamed.is_err() {
        let _ = fs::remove_dir_all(&tmp);
    }
    // On a failed rename another `rosettost run` may have stored the same entry first; use
    // theirs if it passes the same checks.
    Ok(match (renamed, cached_exe(entry, exe_rel)) {
        (_, Ok(Some(exe))) => Ok(exe),
        (Err(e), _) => {
            Err(anyhow::Error::new(e).context(format!("storing cache entry {}", entry.display())))
        }
        (Ok(()), Ok(None)) => Err(anyhow::anyhow!(
            "cache entry {} has no executable after storing it",
            entry.display()
        )),
        (Ok(()), Err(e)) => Err(e),
    })
}

/// The executable inside a cache entry, or `None` when the entry or the executable doesn't
/// exist yet. Fails when the entry isn't a private directory of the current user or when the
/// path to the executable goes through a symlink. Nothing below the entry needs an owner
/// check, because only its owner can enter a private directory.
fn cached_exe(entry: &Path, exe_rel: &Path) -> Result<Option<PathBuf>> {
    match fs::symlink_metadata(entry) {
        Ok(_) => ensure_private_dir(entry)?,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(None),
        Err(e) => return Err(e).with_context(|| format!("reading {}", entry.display())),
    }
    let mut path = entry.to_path_buf();
    let mut components = exe_rel.components().peekable();
    while let Some(component) = components.next() {
        path.push(component);
        let meta = match fs::symlink_metadata(&path) {
            Ok(meta) => meta,
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(None),
            Err(e) => return Err(e).with_context(|| format!("reading {}", path.display())),
        };
        let file_type = meta.file_type();
        if file_type.is_symlink() {
            bail!("{} is a symlink", path.display());
        }
        let is_last = components.peek().is_none();
        if (is_last && !file_type.is_file()) || (!is_last && !file_type.is_dir()) {
            return Ok(None);
        }
    }
    Ok(Some(path))
}

#[cfg(unix)]
unsafe extern "C" {
    // uid_t is a 32-bit unsigned integer on Linux and macOS.
    safe fn geteuid() -> u32;
}

/// Fails unless `dir` is a real directory (not a symlink) that only the current user can
/// write to.
fn ensure_private_dir(dir: &Path) -> Result<()> {
    let meta = fs::symlink_metadata(dir).with_context(|| format!("reading {}", dir.display()))?;
    if !meta.file_type().is_dir() {
        bail!("{} is not a directory", dir.display());
    }
    #[cfg(unix)]
    {
        use std::os::unix::fs::MetadataExt;
        if meta.uid() != geteuid() {
            bail!("{} belongs to another user", dir.display());
        }
        if meta.mode() & 0o022 != 0 {
            bail!("{} is writable by other users", dir.display());
        }
    }
    Ok(())
}

/// `fs::create_dir_all`, but the directories it creates are readable only by the current user.
fn create_private_dir_all(dir: &Path) -> Result<()> {
    let mut builder = fs::DirBuilder::new();
    builder.recursive(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::DirBuilderExt;
        builder.mode(0o700);
    }
    builder
        .create(dir)
        .with_context(|| format!("creating cache dir {}", dir.display()))
}

/// Creates a new directory `<base>/<prefix>-<pid>-<seq>-<n>` readable only by the current user.
fn make_private_dir(base: &Path, prefix: &str) -> Result<PathBuf> {
    let seq = RUN_SCRATCH_COUNTER.fetch_add(1, Ordering::Relaxed);
    let pid = std::process::id();
    let mut builder = fs::DirBuilder::new();
    #[cfg(unix)]
    {
        use std::os::unix::fs::DirBuilderExt;
        builder.mode(0o700);
    }
    for attempt in 0..1000u32 {
        let dir = base.join(format!("{prefix}-{pid}-{seq}-{attempt}"));
        match builder.create(&dir) {
            Ok(()) => return Ok(dir),
            Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => continue,
            Err(e) => {
                return Err(e).with_context(|| format!("creating directory in {}", base.display()));
            }
        }
    }
    bail!("failed to create a private directory in {}", base.display())
}

#[cfg(test)]
mod tests {
    use super::*;
    use rosettost_codegen::BuildStats;

    #[test]
    fn lifted_code_waits_in_the_closest_existing_folder_above_the_output() {
        let tmp = std::env::temp_dir();
        assert_eq!(staging_dir(&tmp.join("App.app")), tmp);
        assert_eq!(staging_dir(&tmp.join("no/such/dir/App.app")), tmp);
        assert_eq!(staging_dir(Path::new("App.app")), PathBuf::from("."));
        assert_eq!(
            staging_dir(Path::new("no-such-dir/App.app")),
            PathBuf::from(".")
        );
    }

    fn result(stats: BuildStats) -> EmitResult {
        EmitResult {
            source_path: PathBuf::new(),
            output_path: PathBuf::new(),
            frameworks: Vec::new(),
            stats,
        }
    }

    #[test]
    fn timing_summary_keeps_signing_out_of_writing_c() {
        let secs = Duration::from_secs;
        let stats = BuildStats {
            units: 30,
            jobs: 6,
            compile_time: secs(20),
            link_time: secs(1),
            sign_time: secs(3),
        };
        assert_eq!(
            timing_summary(secs(2), secs(25), &result(stats)),
            "Time: 27.0 s (read and lift 2.0 s, write C 1.0 s, clang 20.0 s for 30 units on 6 jobs, link 1.0 s, sign 3.0 s)"
        );
        let unsigned = BuildStats {
            sign_time: Duration::ZERO,
            ..stats
        };
        assert!(!timing_summary(secs(2), secs(22), &result(unsigned)).contains("sign"));
    }
}
