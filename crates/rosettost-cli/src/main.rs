use anyhow::{Context, Result, bail};
use clap::{Parser, Subcommand};
use rosettost_codegen::{CompileTarget, build_output};
use rosettost_ir::audit_pe;
use rosettost_lift::{LiftOptions, lift_pe};
use rosettost_pe::PeFile;
use std::fs;
use std::path::{Path, PathBuf};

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
}

fn main() -> Result<()> {
    let cli = Cli::parse();
    match cli.command {
        Commands::Inspect { input, json } => cmd_inspect(&input, json),
        Commands::Convert {
            input,
            output,
            allow_stubs,
            emit_only,
            host_binary,
        } => cmd_convert(&input, &output, allow_stubs, emit_only, host_binary),
    }
}

fn cmd_inspect(input: &Path, json: bool) -> Result<()> {
    let bytes = fs::read(input).with_context(|| format!("reading {}", input.display()))?;
    let pe = PeFile::parse(bytes).with_context(|| format!("parsing PE {}", input.display()))?;
    let report = audit_pe(&pe);

    if json {
        println!("{}", serde_json::to_string_pretty(&report)?);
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

    println!(
        "\nStatus: {}",
        if report.is_clean() {
            "READY"
        } else {
            "BLOCKED"
        }
    );
    Ok(())
}

fn cmd_convert(
    input: &Path,
    output: &Path,
    allow_stubs: bool,
    emit_only: bool,
    host_binary: bool,
) -> Result<()> {
    let bytes = fs::read(input).with_context(|| format!("reading {}", input.display()))?;
    let pe = PeFile::parse(bytes).with_context(|| format!("parsing PE {}", input.display()))?;
    let app_name = input
        .file_stem()
        .and_then(|s| s.to_str())
        .unwrap_or("RosettostApp")
        .to_string();

    let module = lift_pe(&pe, &app_name, LiftOptions { allow_stubs })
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

    println!(
        "Converted {} ({} lifted functions, {}/{} imports lowered)",
        input.display(),
        module.functions.len(),
        module.report.supported_imports,
        module.report.total_imports
    );
    println!("Output: {}", result.output_path.display());
    if !result.frameworks.is_empty() {
        println!("Linked macOS frameworks: {}", result.frameworks.join(", "));
    }
    Ok(())
}
