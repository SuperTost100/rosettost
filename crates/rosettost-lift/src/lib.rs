pub mod x64;

use rosettost_ir::{
    CompatibilityReport, Feature, ResolvedImport, TranslatedModule, audit_pe, lookup_api,
};
use rosettost_pe::{Architecture, PeError, PeFile, RelocationKind};
use std::collections::{BTreeMap, BTreeSet};
use thiserror::Error;

#[derive(Debug, Error)]
pub enum LiftError {
    #[error("PE error: {0}")]
    Pe(#[from] PeError),
    #[error("architecture {0} is not yet implemented in this milestone (planned in roadmap)")]
    UnsupportedArchitecture(&'static str),
    #[error(".NET managed assemblies are deferred beyond v1")]
    DotNetUnsupported,
    #[error(
        "standalone DLL conversion is not yet supported (multi-DLL linking is planned in 0.1.0-alpha)"
    )]
    DllUnsupported,
    #[error("PE entry point RVA 0x{0:x} is missing or not inside an executable section")]
    InvalidEntryPoint(u32),
    #[error("PE has IMAGE_FILE_RELOCS_STRIPPED and cannot be safely mapped at a relocated base")]
    RelocsStrippedUnsupported,
    #[error("PE uses a TLS directory (static TLS / callbacks are not yet supported)")]
    TlsUnsupported,
    #[error("PE uses delay-loaded imports (not yet audited or lowered)")]
    DelayImportsUnsupported,
    #[error(
        "PE contains an out-of-bounds image fixup at RVA 0x{rva:x} (width {width}, image size 0x{image_size:x})"
    )]
    InvalidFixup {
        rva: u32,
        width: usize,
        image_size: usize,
    },
    #[error(
        "binary has {0} unsupported Windows imports (re-run with --allow-stubs to generate logging stubs)"
    )]
    UnsupportedImports(usize),
    #[error("failed to lift function at RVA 0x{rva:x}: {reason}")]
    LiftFailed { rva: u32, reason: String },
}

#[derive(Debug, Clone, Copy, Default)]
pub struct LiftOptions {
    pub allow_stubs: bool,
}

pub trait Lifter {
    fn architecture(&self) -> Architecture;
    fn lift(
        &self,
        pe: &PeFile,
        app_name: &str,
        iat_lowerings: &BTreeMap<u32, ResolvedImport>,
    ) -> Result<Vec<rosettost_ir::LiftedFunction>, LiftError>;
}

/// Scaffold for Windows ARM64 lifting (Milestone 0.3.0-alpha).
pub struct Arm64Lifter;

impl Lifter for Arm64Lifter {
    fn architecture(&self) -> Architecture {
        Architecture::Arm64
    }

    fn lift(
        &self,
        _pe: &PeFile,
        _app_name: &str,
        _iat_lowerings: &BTreeMap<u32, ResolvedImport>,
    ) -> Result<Vec<rosettost_ir::LiftedFunction>, LiftError> {
        Err(LiftError::UnsupportedArchitecture("ARM64 (AArch64)"))
    }
}

/// Scaffold for Windows x86 32-bit lifting (Milestone 0.4.0-alpha).
pub struct X86Lifter;

impl Lifter for X86Lifter {
    fn architecture(&self) -> Architecture {
        Architecture::X86
    }

    fn lift(
        &self,
        _pe: &PeFile,
        _app_name: &str,
        _iat_lowerings: &BTreeMap<u32, ResolvedImport>,
    ) -> Result<Vec<rosettost_ir::LiftedFunction>, LiftError> {
        Err(LiftError::UnsupportedArchitecture("x86 (32-bit)"))
    }
}

pub fn lift_pe(
    pe: &PeFile,
    app_name: &str,
    options: LiftOptions,
) -> Result<TranslatedModule, LiftError> {
    let report = audit_pe(pe);
    if report.is_dotnet {
        return Err(LiftError::DotNetUnsupported);
    }
    if report.is_dll {
        return Err(LiftError::DllUnsupported);
    }
    if !report.entry_point_executable {
        return Err(LiftError::InvalidEntryPoint(pe.entry_point_rva));
    }
    if report.relocs_stripped {
        return Err(LiftError::RelocsStrippedUnsupported);
    }
    if report.has_tls {
        return Err(LiftError::TlsUnsupported);
    }
    if report.has_delay_imports {
        return Err(LiftError::DelayImportsUnsupported);
    }
    if !options.allow_stubs && !report.unsupported_imports.is_empty() {
        return Err(LiftError::UnsupportedImports(
            report.unsupported_imports.len(),
        ));
    }

    let virtual_image = pe.build_virtual_image()?;
    let image_size = virtual_image.len();

    // Validate all relocations and IAT fixup targets fit within the mapped image.
    for reloc in &pe.relocations {
        let width = match reloc.kind {
            RelocationKind::Dir64 => 8,
            RelocationKind::HighLow => 4,
            _ => continue,
        };
        let end = (reloc.rva as usize).checked_add(width);
        if end.is_none_or(|e| e > image_size) {
            return Err(LiftError::InvalidFixup {
                rva: reloc.rva,
                width,
                image_size,
            });
        }
    }

    let iat_width = if pe.architecture.is_64bit() { 8 } else { 4 };
    for imp in &pe.imports {
        let end = (imp.iat_rva as usize).checked_add(iat_width);
        if end.is_none_or(|e| e > image_size) {
            return Err(LiftError::InvalidFixup {
                rva: imp.iat_rva,
                width: iat_width,
                image_size,
            });
        }
    }

    let (iat_lowerings, required_features) = build_iat_lowerings(pe, &report, options.allow_stubs);

    let lifter: Box<dyn Lifter> = match pe.architecture {
        Architecture::X64 => Box::new(x64::X64Lifter),
        Architecture::Arm64 => Box::new(Arm64Lifter),
        Architecture::X86 => Box::new(X86Lifter),
    };

    let functions = lifter.lift(pe, app_name, &iat_lowerings)?;

    Ok(TranslatedModule {
        app_name: app_name.to_string(),
        architecture: pe.architecture,
        subsystem: pe.subsystem,
        image_base: pe.image_base,
        entry_point_rva: pe.entry_point_rva,
        virtual_image,
        relocations: pe.relocations.clone(),
        functions,
        iat_lowerings,
        required_features,
        report,
    })
}

fn build_iat_lowerings(
    pe: &PeFile,
    report: &CompatibilityReport,
    allow_stubs: bool,
) -> (BTreeMap<u32, ResolvedImport>, BTreeSet<Feature>) {
    let mut map = BTreeMap::new();
    let features = report.required_features.clone();

    for (idx, imp) in pe.imports.iter().enumerate() {
        if let Some(spec) = lookup_api(&imp.dll_lower, &imp.symbol) {
            map.insert(
                imp.iat_rva,
                ResolvedImport {
                    dll: imp.dll_name.clone(),
                    symbol: imp.symbol.display(),
                    lowering_symbol: spec.lowering_symbol.to_string(),
                    is_stub: false,
                    macos_equivalent: spec.macos_equivalent.to_string(),
                },
            );
        } else if allow_stubs {
            let safe_sym = sanitize_ident(&imp.symbol.display());
            map.insert(
                imp.iat_rva,
                ResolvedImport {
                    dll: imp.dll_name.clone(),
                    symbol: imp.symbol.display(),
                    lowering_symbol: format!("rt_stub_{idx}_{safe_sym}"),
                    is_stub: true,
                    macos_equivalent: "logging stub (--allow-stubs)".to_string(),
                },
            );
        }
    }

    (map, features)
}

fn sanitize_ident(s: &str) -> String {
    s.chars()
        .map(|c| if c.is_ascii_alphanumeric() { c } else { '_' })
        .collect()
}
