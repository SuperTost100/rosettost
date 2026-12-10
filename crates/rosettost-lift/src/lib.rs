pub mod arm64;
pub mod fixed_base;
pub mod x64;
pub mod x86;

use rosettost_ir::{
    Feature, LiftedFunction, LoadedModule, ModuleExport, ResolvedImport, TranslatedModule,
    audit_pe_graph, lookup_api, lookup_api_for_arch,
};
use rosettost_pe::{Architecture, ImportSymbol, PeError, PeFile, RelocationKind};
use std::collections::{BTreeMap, BTreeSet, HashMap, HashSet};
use std::fs;
use std::path::{Path, PathBuf};
use thiserror::Error;

const MAX_COMBINED_IMAGE_SIZE: usize = 512 * 1024 * 1024;
const MODULE_ALIGN: u32 = 0x10000;

#[derive(Debug, Error)]
pub enum LiftError {
    #[error("PE error: {0}")]
    Pe(#[from] PeError),
    #[error("I/O error loading companion DLL '{path}': {source}")]
    DllIo {
        path: PathBuf,
        #[source]
        source: std::io::Error,
    },
    #[error(
        "companion DLL '{dll}' architecture ({found}) does not match main executable ({expected})"
    )]
    DllArchitectureMismatch {
        dll: String,
        found: &'static str,
        expected: &'static str,
    },
    #[error("architecture {0} is not yet implemented in this milestone (planned in roadmap)")]
    UnsupportedArchitecture(&'static str),
    #[error(".NET managed assemblies are deferred beyond v1")]
    DotNetUnsupported,
    #[error(
        "{what} is packed with {packer}: its real code is unpacked into memory when it starts, so it can't be translated ahead of time{hint}",
        what = module.as_deref().unwrap_or("the program"),
        hint = match (packer.as_str(), module) { ("UPX", Some(m)) => format!(". Unpack it first with `upx -d {m}` and convert again"), ("UPX", None) => ". Unpack it first with `upx -d` and convert again".to_string(), _ => String::new() }
    )]
    Packed {
        packer: String,
        /// The packed file's name, when it is known.
        module: Option<String>,
    },
    #[error(
        "Go programs for {arch} are not supported yet{dll}: the Go scheduler resumes goroutines and grown stacks at saved addresses in the middle of functions, and only the x64 lifter generates code that can continue there",
        dll = dll.as_ref().map(|d| format!(" ({d} has Go code)")).unwrap_or_default()
    )]
    GoUnsupported {
        arch: &'static str,
        /// The companion DLL with Go code, when it isn't the executable.
        dll: Option<String>,
    },
    #[error(
        "Go 1.18 or later is needed{dll}: no Go function table (runtime.pclntab) was found, and the translator needs it to know where the Go runtime continues",
        dll = dll.as_ref().map(|d| format!(" ({d} has Go code)")).unwrap_or_default()
    )]
    GoWithoutTable {
        /// The companion DLL with Go code, when it isn't the executable.
        dll: Option<String>,
    },
    #[error(
        "resumable translation (ROSETTOST_RESUMABLE=1) is only implemented for x64 programs so far, not {0}"
    )]
    ResumableUnsupported(&'static str),
    #[error("standalone DLL conversion requires a main executable (.exe)")]
    DllUnsupported,
    #[error("PE entry point RVA 0x{0:x} is missing or not inside an executable section")]
    InvalidEntryPoint(u32),
    #[error(
        "PE has IMAGE_FILE_RELOCS_STRIPPED and can't be placed at its preferred base (a DLL or ARM64 executable without relocations, or an x86 executable whose image does not fit there)"
    )]
    RelocsStrippedUnsupported,
    #[error("combined multi-module image exceeds maximum size ({0} bytes)")]
    CombinedImageTooLarge(usize),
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
    #[error("writing the lifted code: {0}")]
    Output(#[source] std::io::Error),
}

#[derive(Debug, Clone, Copy, Default)]
pub struct LiftOptions {
    pub allow_stubs: bool,
    /// Translate the program so its code can continue at any return address (see
    /// [`TranslatedModule::resumable`]), for programs that switch stacks themselves.
    pub resumable: bool,
}

/// Takes each lifted function as soon as it is lifted, in address order. A big program's C
/// takes gigabytes, so the caller writes it out or scans it instead of keeping it.
pub type FunctionSink<'a> = dyn FnMut(LiftedFunction) -> Result<(), LiftError> + 'a;

pub trait Lifter {
    fn architecture(&self) -> Architecture;
    /// Lifts the functions of `pe` and hands each one to `sink`.
    fn lift(
        &self,
        pe: &PeFile,
        rva_offset: u32,
        app_name: &str,
        iat_lowerings: &BTreeMap<u32, ResolvedImport>,
        sink: &mut FunctionSink<'_>,
    ) -> Result<(), LiftError>;
}

/// Recursively discovers companion DLLs imported by `main_pe` (and transitively by its DLLs
/// and export forwarders) from `search_dirs` using case-insensitive filename matching, returning
/// them in topological initialization order (dependencies before dependents).
pub fn discover_companion_dlls(
    main_pe: &PeFile,
    main_exe_name: Option<&str>,
    search_dirs: &[PathBuf],
) -> Result<Vec<(String, PeFile)>, LiftError> {
    if search_dirs.is_empty() {
        return Ok(Vec::new());
    }
    let mut visited: BTreeSet<String> = BTreeSet::new();
    if let Some(exe_name) = main_exe_name {
        visited.insert(exe_name.to_ascii_lowercase());
    }
    let mut ordered: Vec<(String, PeFile)> = Vec::new();

    collect_dll_deps(
        main_pe,
        main_pe.architecture,
        search_dirs,
        &BTreeMap::new(),
        &mut visited,
        &mut ordered,
    )?;
    Ok(ordered)
}

/// `named` maps the lowercase file names of the DLLs named on the command line to their paths:
/// an import of one of them takes that file, not one of the same name in `search_dirs`.
fn collect_dll_deps(
    pe: &PeFile,
    expected_arch: Architecture,
    search_dirs: &[PathBuf],
    named: &BTreeMap<String, PathBuf>,
    visited: &mut BTreeSet<String>,
    ordered: &mut Vec<(String, PeFile)>,
) -> Result<(), LiftError> {
    let mut candidate_dlls: Vec<(String, String)> = Vec::new();
    let mut seen_local: BTreeSet<String> = BTreeSet::new();
    for imp in &pe.imports {
        if lookup_api_for_arch(expected_arch, &imp.dll_lower, &imp.symbol).is_none()
            && lookup_api(&imp.dll_lower, &imp.symbol).is_none()
            && seen_local.insert(imp.dll_lower.clone())
        {
            candidate_dlls.push((imp.dll_name.clone(), imp.dll_lower.clone()));
        }
    }
    for exp in &pe.exports {
        if let Some(fwd) = &exp.forwarder
            && let Some((fwd_dll_part, fwd_sym_part)) = fwd.split_once('.')
        {
            let mut fwd_dll = fwd_dll_part.to_ascii_lowercase();
            if !fwd_dll.ends_with(".dll") {
                fwd_dll.push_str(".dll");
            }
            let fwd_sym = if let Some(ord_str) = fwd_sym_part.strip_prefix('#') {
                ord_str.parse::<u16>().ok().map(ImportSymbol::ByOrdinal)
            } else {
                Some(ImportSymbol::ByName(fwd_sym_part.to_string()))
            };
            // The same pair of lookups as for imports: an x86-only CRT export needs no DLL.
            if fwd_sym.is_some_and(|s| {
                lookup_api_for_arch(expected_arch, &fwd_dll, &s).is_none()
                    && lookup_api(&fwd_dll, &s).is_none()
            }) && seen_local.insert(fwd_dll.clone())
            {
                candidate_dlls.push((fwd_dll.clone(), fwd_dll));
            }
        }
    }

    for (dll_display, dll_lower) in candidate_dlls {
        if !visited.insert(dll_lower.clone()) {
            continue;
        }
        let Some(path) = named
            .get(&dll_lower)
            .cloned()
            .or_else(|| find_file_case_insensitive(search_dirs, &dll_lower))
        else {
            continue;
        };
        let bytes = fs::read(&path).map_err(|source| LiftError::DllIo {
            path: path.clone(),
            source,
        })?;
        let dll_pe = PeFile::parse(bytes)?;
        if dll_pe.architecture != expected_arch {
            return Err(LiftError::DllArchitectureMismatch {
                dll: dll_display,
                found: dll_pe.architecture.display_name(),
                expected: expected_arch.display_name(),
            });
        }
        collect_dll_deps(&dll_pe, expected_arch, search_dirs, named, visited, ordered)?;
        ordered.push((dll_lower, dll_pe));
    }
    Ok(())
}

/// Adds DLLs the program loads by name at run time (`LoadLibrary` of a plugin or a Python
/// extension module), after their own companion DLLs, to the list `discover_companion_dlls`
/// returned. Every module is linked in at conversion time, so such a DLL has to be named up
/// front. A DLL already in the list is skipped, and an import of a named DLL takes the named
/// file even when a searched folder has another file of that name.
pub fn add_runtime_dlls(
    main_pe: &PeFile,
    main_exe_name: Option<&str>,
    search_dirs: &[PathBuf],
    dlls: &mut Vec<(String, PeFile)>,
    extra: &[PathBuf],
) -> Result<(), LiftError> {
    let mut visited: BTreeSet<String> = dlls.iter().map(|(n, _)| n.clone()).collect();
    if let Some(exe_name) = main_exe_name {
        visited.insert(exe_name.to_ascii_lowercase());
    }
    // Every named DLL's folder is searched for the imports of each, so one that imports
    // another named later is linked after it, whatever the order on the command line.
    // A bare file name is in the current directory.
    let mut dirs = search_dirs.to_vec();
    for path in extra {
        let parent = match path.parent() {
            Some(p) if !p.as_os_str().is_empty() => p,
            _ => Path::new("."),
        };
        if !dirs.iter().any(|d| d == parent) {
            dirs.push(parent.to_path_buf());
        }
    }
    let file_name = |path: &PathBuf| {
        path.file_name()
            .map(|n| n.to_string_lossy().to_ascii_lowercase())
            .unwrap_or_default()
    };
    let named: BTreeMap<String, PathBuf> =
        extra.iter().map(|p| (file_name(p), p.clone())).collect();
    for path in extra {
        let name = file_name(path);
        if !visited.insert(name.clone()) {
            continue;
        }
        let bytes = fs::read(path).map_err(|source| LiftError::DllIo {
            path: path.clone(),
            source,
        })?;
        let dll_pe = PeFile::parse(bytes)?;
        if dll_pe.architecture != main_pe.architecture {
            return Err(LiftError::DllArchitectureMismatch {
                dll: name,
                found: dll_pe.architecture.display_name(),
                expected: main_pe.architecture.display_name(),
            });
        }
        collect_dll_deps(
            &dll_pe,
            main_pe.architecture,
            &dirs,
            &named,
            &mut visited,
            dlls,
        )?;
        dlls.push((name, dll_pe));
    }
    Ok(())
}

fn find_file_case_insensitive(search_dirs: &[PathBuf], target_lower: &str) -> Option<PathBuf> {
    for dir in search_dirs {
        let Ok(entries) = fs::read_dir(dir) else {
            continue;
        };
        for entry in entries.flatten() {
            let file_name = entry.file_name();
            if file_name.to_string_lossy().to_ascii_lowercase() == target_lower {
                let p = entry.path();
                if p.is_file() {
                    return Some(p);
                }
            }
        }
    }
    None
}

pub fn default_dll_search_dirs(input: &Path, extra_dirs: &[PathBuf]) -> Vec<PathBuf> {
    let mut dirs = Vec::new();
    if let Some(parent) = input.parent()
        && !parent.as_os_str().is_empty()
    {
        dirs.push(parent.to_path_buf());
    } else {
        dirs.push(PathBuf::from("."));
    }
    for d in extra_dirs {
        if !dirs.contains(d) {
            dirs.push(d.clone());
        }
    }
    dirs
}

pub fn lift_pe(
    pe: &PeFile,
    app_name: &str,
    options: LiftOptions,
) -> Result<TranslatedModule, LiftError> {
    lift_pe_with_dlls(pe, None, &[], app_name, options)
}

/// Lifts `pe` and its companion DLLs into a module that holds every lifted function.
pub fn lift_pe_with_dlls(
    pe: &PeFile,
    main_exe_name: Option<&str>,
    companion_dlls: &[(String, PeFile)],
    app_name: &str,
    options: LiftOptions,
) -> Result<TranslatedModule, LiftError> {
    let mut functions = Vec::new();
    let mut module = lift_pe_to_sink(
        pe,
        main_exe_name,
        companion_dlls,
        app_name,
        options,
        &mut |f| {
            functions.push(f);
            Ok(())
        },
    )?;
    module.functions = functions;
    Ok(module)
}

/// [`lift_pe_with_dlls`] that hands the lifted functions to `sink` one at a time, in address
/// order, and returns the module without them (`functions` is empty).
pub fn lift_pe_to_sink(
    pe: &PeFile,
    main_exe_name: Option<&str>,
    companion_dlls: &[(String, PeFile)],
    app_name: &str,
    options: LiftOptions,
    sink: &mut FunctionSink<'_>,
) -> Result<TranslatedModule, LiftError> {
    let main_name_lower = main_exe_name
        .map(|s| s.to_ascii_lowercase())
        .unwrap_or_else(|| format!("{}.exe", app_name.to_ascii_lowercase()));
    let mut report = audit_pe_graph(Some(&main_name_lower), pe, companion_dlls);
    if report.is_dotnet {
        return Err(LiftError::DotNetUnsupported);
    }
    if let Some(packer) = &report.packer {
        return Err(LiftError::Packed {
            packer: packer.clone(),
            // The packed DLL, or the executable itself.
            module: report
                .packed_module
                .clone()
                .or_else(|| main_exe_name.map(str::to_string)),
        });
    }
    if report.is_go && pe.architecture != Architecture::X64 {
        return Err(LiftError::GoUnsupported {
            arch: pe.architecture.display_name(),
            dll: report.go_module.clone(),
        });
    }
    if report.go_without_table {
        return Err(LiftError::GoWithoutTable {
            dll: report.go_without_table_module.clone(),
        });
    }
    if report.is_dll {
        return Err(LiftError::DllUnsupported);
    }
    if !report.entry_point_executable {
        return Err(LiftError::InvalidEntryPoint(pe.entry_point_rva));
    }
    if report.relocs_stripped_unsupported {
        return Err(LiftError::RelocsStrippedUnsupported);
    }
    for (dll_name, dll) in companion_dlls {
        if dll.architecture != pe.architecture {
            return Err(LiftError::DllArchitectureMismatch {
                dll: dll_name.clone(),
                found: dll.architecture.display_name(),
                expected: pe.architecture.display_name(),
            });
        }
    }
    if !options.allow_stubs && !report.unsupported_imports.is_empty() {
        return Err(LiftError::UnsupportedImports(
            report.unsupported_imports.len(),
        ));
    }

    // Build combined virtual image: main exe at offset 0, each companion DLL at 64 KiB-aligned offsets.
    let mut combined_image = pe.build_virtual_image()?;
    validate_module_fixups(pe, combined_image.len())?;

    let mut dll_offsets: Vec<u32> = Vec::with_capacity(companion_dlls.len());
    let mut dll_lookup: BTreeMap<String, (u32, &PeFile)> = BTreeMap::new();
    dll_lookup.insert(main_name_lower.clone(), (0, pe));
    for (dll_name, dll) in companion_dlls {
        let aligned = align_up(combined_image.len(), MODULE_ALIGN as usize)?;
        let dll_img = dll.build_virtual_image()?;
        validate_module_fixups(dll, dll_img.len())?;
        let new_len = aligned
            .checked_add(dll_img.len())
            .ok_or(LiftError::CombinedImageTooLarge(usize::MAX))?;
        if new_len > MAX_COMBINED_IMAGE_SIZE {
            return Err(LiftError::CombinedImageTooLarge(new_len));
        }
        combined_image.resize(aligned, 0);
        combined_image.extend_from_slice(&dll_img);
        let offset_u32 =
            u32::try_from(aligned).map_err(|_| LiftError::CombinedImageTooLarge(aligned))?;
        dll_offsets.push(offset_u32);
        dll_lookup.insert(dll_name.to_ascii_lowercase(), (offset_u32, dll));
    }

    // The Go scheduler jumps to saved return addresses on other goroutine stacks.
    let resumable = options.resumable || report.is_go;
    if resumable && pe.architecture != Architecture::X64 {
        return Err(LiftError::ResumableUnsupported(
            pe.architecture.display_name(),
        ));
    }
    let lifter: Box<dyn Lifter> = match pe.architecture {
        Architecture::X64 => Box::new(x64::X64Lifter { resumable }),
        Architecture::Arm64 => Box::new(arm64::Arm64Lifter),
        Architecture::X86 => Box::new(x86::X86Lifter),
    };

    let mut combined_iat_lowerings: BTreeMap<u32, ResolvedImport> = BTreeMap::new();
    let mut combined_iat_patches: BTreeMap<u32, u32> = BTreeMap::new();
    let mut required_features = report.required_features.clone();
    let mut stub_counter = 0usize;

    // Lift main executable (offset 0).
    let (main_local_iats, main_patches) = resolve_module_imports(
        pe,
        0,
        &dll_lookup,
        options.allow_stubs,
        &mut stub_counter,
        &mut required_features,
    );
    // An x64 image without relocations gets the relocations it needs to move (fixed_base.rs).
    let mut planner = (pe.architecture == Architecture::X64 && pe.relocs_stripped)
        .then(|| fixed_base::MovePlanner::new(combined_image.len()));
    lifter.lift(pe, 0, app_name, &main_local_iats, &mut |f| {
        if let Some(planner) = planner.as_mut() {
            planner.add(pe, &f);
        }
        sink(f)
    })?;
    let move_plan = planner.map(|p| p.finish(pe, &combined_image));
    for (local_rva, resolved) in main_local_iats {
        combined_iat_lowerings.insert(local_rva, resolved);
    }
    combined_iat_patches.extend(main_patches);

    let mut loaded_modules = Vec::with_capacity(1 + companion_dlls.len());
    loaded_modules.push(LoadedModule {
        name: main_name_lower,
        rva_offset: 0,
        image_size: pe.size_of_image,
        preferred_base: pe.image_base,
        dll_main_rva: None,
        relocations: match &move_plan {
            Some(plan) => plan.data_relocations.clone(),
            None => pe.relocations.clone(),
        },
        exports: collect_module_exports(pe, 0, &dll_lookup),
        tls: pe.tls.clone(),
    });
    if let Some(plan) = &move_plan {
        // The plan says what happens instead of "only runs at its preferred base".
        report.warnings.retain(|w| w.kind != "relocs_stripped");
        report.warnings.extend(plan.warnings(pe));
    }

    // Lift each companion DLL in topological order.
    for ((dll_name, dll), &rva_offset) in companion_dlls.iter().zip(dll_offsets.iter()) {
        let (dll_local_iats, dll_patches) = resolve_module_imports(
            dll,
            rva_offset,
            &dll_lookup,
            options.allow_stubs,
            &mut stub_counter,
            &mut required_features,
        );
        lifter.lift(dll, rva_offset, dll_name, &dll_local_iats, sink)?;
        for (local_rva, resolved) in dll_local_iats {
            combined_iat_lowerings.insert(rva_offset.saturating_add(local_rva), resolved);
        }
        combined_iat_patches.extend(dll_patches);

        let dll_main_rva = if dll.entry_point_rva != 0
            && dll
                .section_containing_rva(dll.entry_point_rva)
                .is_some_and(|s| s.executable && dll.rva_to_offset(dll.entry_point_rva).is_some())
        {
            Some(rva_offset.saturating_add(dll.entry_point_rva))
        } else {
            None
        };

        loaded_modules.push(LoadedModule {
            name: dll_name.to_ascii_lowercase(),
            rva_offset,
            image_size: dll.size_of_image,
            preferred_base: dll.image_base,
            dll_main_rva,
            relocations: dll.relocations.clone(),
            exports: collect_module_exports(dll, rva_offset, &dll_lookup),
            tls: dll.tls.clone(),
        });
    }

    let dynamic_lowerings = if required_features.contains(&Feature::DynamicLoader) {
        let found = discover_dynamic_lowerings(
            &combined_image,
            pe.architecture,
            &combined_iat_lowerings,
            &mut required_features,
            report.is_go,
        );
        rosettost_ir::complete_features(&mut required_features);
        found
    } else {
        Vec::new()
    };

    Ok(TranslatedModule {
        app_name: app_name.to_string(),
        architecture: pe.architecture,
        subsystem: pe.subsystem,
        image_base: pe.image_base,
        entry_point_rva: pe.entry_point_rva,
        virtual_image: combined_image,
        relocations: pe.relocations.clone(),
        loaded_modules,
        functions: Vec::new(),
        iat_lowerings: combined_iat_lowerings,
        iat_patches: combined_iat_patches,
        dynamic_lowerings,
        required_features,
        report,
        resumable,
    })
}

fn align_up(val: usize, align: usize) -> Result<usize, LiftError> {
    let rem = val % align;
    if rem == 0 {
        Ok(val)
    } else {
        val.checked_add(align - rem)
            .ok_or(LiftError::CombinedImageTooLarge(usize::MAX))
    }
}

fn validate_module_fixups(pe: &PeFile, image_size: usize) -> Result<(), LiftError> {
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
    Ok(())
}

fn collect_module_exports(
    pe: &PeFile,
    rva_offset: u32,
    dll_lookup: &BTreeMap<String, (u32, &PeFile)>,
) -> Vec<ModuleExport> {
    let mut out = Vec::new();
    for e in &pe.exports {
        if let Some(fwd) = &e.forwarder {
            if let Some((fwd_dll_part, fwd_sym_part)) = fwd.split_once('.') {
                let mut fwd_dll = fwd_dll_part.to_ascii_lowercase();
                if !fwd_dll.ends_with(".dll") {
                    fwd_dll.push_str(".dll");
                }
                let fwd_sym = if let Some(ord_str) = fwd_sym_part.strip_prefix('#') {
                    ord_str.parse::<u16>().ok().map(ImportSymbol::ByOrdinal)
                } else {
                    Some(ImportSymbol::ByName(fwd_sym_part.to_string()))
                };
                if let Some(sym) = fwd_sym
                    && let Some(ResolvedTarget::CompanionDllRva(target_rva)) =
                        resolve_target_recursive(
                            pe.architecture,
                            &fwd_dll,
                            &fwd_dll,
                            &sym,
                            dll_lookup,
                            0,
                        )
                {
                    out.push(ModuleExport {
                        name: e.name.clone(),
                        ordinal: e.ordinal,
                        target_rva,
                    });
                }
            }
        } else if e.rva != 0 {
            out.push(ModuleExport {
                name: e.name.clone(),
                ordinal: e.ordinal,
                target_rva: rva_offset.saturating_add(e.rva),
            });
        }
    }
    out
}

enum ResolvedTarget {
    NativeApi(ResolvedImport, Option<Feature>),
    CompanionDllRva(u32),
}

fn resolve_target_recursive(
    arch: Architecture,
    dll_lower: &str,
    dll_display: &str,
    symbol: &ImportSymbol,
    dll_lookup: &BTreeMap<String, (u32, &PeFile)>,
    depth: usize,
) -> Option<ResolvedTarget> {
    if let Some(spec) = lookup_api_for_arch(arch, dll_lower, symbol) {
        return Some(ResolvedTarget::NativeApi(
            ResolvedImport {
                dll: dll_display.to_string(),
                symbol: symbol.display(),
                lowering_symbol: spec.lowering_symbol.to_string(),
                is_stub: false,
                macos_equivalent: spec.macos_equivalent.to_string(),
            },
            spec.feature,
        ));
    }
    // A lowered API that this architecture can't call yet stays unresolved.
    if lookup_api(dll_lower, symbol).is_some() {
        return None;
    }

    if depth >= 8 {
        return None;
    }

    let &(dll_offset, dll_pe) = dll_lookup.get(dll_lower)?;
    let exp = match symbol {
        ImportSymbol::ByName(name) => dll_pe
            .exports
            .iter()
            .find(|e| e.name.as_deref() == Some(name.as_str()))?,
        ImportSymbol::ByOrdinal(ord) => dll_pe
            .exports
            .iter()
            .find(|e| e.ordinal == u32::from(*ord))?,
    };

    if let Some(fwd) = &exp.forwarder {
        let (fwd_dll_part, fwd_sym_part) = fwd.split_once('.')?;
        let mut fwd_dll = fwd_dll_part.to_ascii_lowercase();
        if !fwd_dll.ends_with(".dll") {
            fwd_dll.push_str(".dll");
        }
        let fwd_sym = if let Some(ord_str) = fwd_sym_part.strip_prefix('#') {
            ImportSymbol::ByOrdinal(ord_str.parse::<u16>().ok()?)
        } else {
            ImportSymbol::ByName(fwd_sym_part.to_string())
        };
        return resolve_target_recursive(arch, &fwd_dll, &fwd_dll, &fwd_sym, dll_lookup, depth + 1);
    }

    Some(ResolvedTarget::CompanionDllRva(
        dll_offset.saturating_add(exp.rva),
    ))
}

fn resolve_module_imports(
    pe: &PeFile,
    rva_offset: u32,
    dll_lookup: &BTreeMap<String, (u32, &PeFile)>,
    allow_stubs: bool,
    stub_counter: &mut usize,
    required_features: &mut BTreeSet<Feature>,
) -> (BTreeMap<u32, ResolvedImport>, BTreeMap<u32, u32>) {
    let mut local_iats = BTreeMap::new();
    let mut patches = BTreeMap::new();

    for imp in &pe.imports {
        if let Some(target) = resolve_target_recursive(
            pe.architecture,
            &imp.dll_lower,
            &imp.dll_name,
            &imp.symbol,
            dll_lookup,
            0,
        ) {
            match target {
                ResolvedTarget::NativeApi(resolved, feat) => {
                    if let Some(f) = feat {
                        required_features.insert(f);
                    }
                    local_iats.insert(imp.iat_rva, resolved);
                }
                ResolvedTarget::CompanionDllRva(target_rva) => {
                    patches.insert(rva_offset.saturating_add(imp.iat_rva), target_rva);
                }
            }
        } else if allow_stubs {
            let idx = *stub_counter;
            *stub_counter += 1;
            let safe_sym = sanitize_ident(&imp.symbol.display());
            local_iats.insert(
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

    (local_iats, patches)
}

/// System DLLs whose lowered APIs `GetProcAddress` can return without an import, in the order
/// a name is looked up.
const DYNAMIC_DLLS: &[&str] = &[
    "kernel32.dll",
    "ws2_32.dll",
    "advapi32.dll",
    "user32.dll",
    "shell32.dll",
    "ole32.dll",
    "oleaut32.dll",
    "shlwapi.dll",
    "bcrypt.dll",
    "crypt32.dll",
    "secur32.dll",
    "iphlpapi.dll",
    "version.dll",
    "userenv.dll",
    "dbghelp.dll",
    "ntdll.dll",
    "psapi.dll",
    "wsock32.dll",
    // the GUI DLLs: PuTTY loads comctl32 by name, and apps probe uxtheme and dwmapi
    "gdi32.dll",
    "comctl32.dll",
    "comdlg32.dll",
    "imm32.dll",
    "uxtheme.dll",
    "dwmapi.dll",
    "msimg32.dll",
    "bcryptprimitives.dll",
    // combase's WinRT basics: Free Pascal's LCL loads the api set to ask about dark mode
    "combase.dll",
    "api-ms-win-core-winrt-l1-1-0.dll",
    // the Winsock extensions: Go's net package loads AcceptEx from it
    "mswsock.dll",
];

/// Lowered system APIs that `GetProcAddress` can return although nothing imports them.
///
/// Programs look up newer APIs at run time and fall back when they are missing (Rust's std
/// resolves `WaitOnAddress` from `api-ms-win-core-synch-l1-2-0` and panics when neither it nor
/// the NT keyed events exist), and some load a whole DLL by name (PuTTY loads ws2_32.dll and
/// looks up every Winsock call). Every lowering is compiled in per import, so the converter has
/// to know these names in advance. It collects the NUL-terminated identifiers in the image (the
/// string literals the program passes to `GetProcAddress`) that name a lowering in one of the
/// `DYNAMIC_DLLS`, and adds the glue families they need. A lowering whose family needs a macOS
/// framework the program doesn't link already (the GUI, the registry) is left out, so a stray
/// string can't pull AppKit into a console app. Go strings have no terminator, so for a Go
/// program (`packed_strings`) the names come from [`packed_identifiers`] instead, and every
/// family counts, the GUI too.
fn discover_dynamic_lowerings(
    image: &[u8],
    arch: Architecture,
    iat_lowerings: &BTreeMap<u32, ResolvedImport>,
    required_features: &mut BTreeSet<Feature>,
    packed_strings: bool,
) -> Vec<ResolvedImport> {
    // A name several DLLs export (VerSetConditionMask is in kernel32 and ntdll) is found
    // through each, so the entries are per DLL and name.
    let imported: BTreeSet<(String, &str)> = iat_lowerings
        .values()
        .map(|r| (r.dll.to_ascii_lowercase(), r.symbol.as_str()))
        .collect();
    // A DLL other than kernel32 counts only when the image names it, as LoadLibrary needs.
    let dlls: Vec<&str> = DYNAMIC_DLLS
        .iter()
        .copied()
        .filter(|d| *d == "kernel32.dll" || image_names(image, d.trim_end_matches(".dll")))
        .collect();
    // Each name once: a GHC program's image holds millions of identifiers, many of them
    // repeated, and keeping a pair for each name and DLL took over a gigabyte.
    let mut seen: HashSet<&str> = HashSet::new();
    let mut found = Vec::new();
    let names: Box<dyn Iterator<Item = &str>> = if packed_strings {
        Box::new(packed_identifiers(image).into_iter())
    } else {
        Box::new(nul_terminated_identifiers(image))
    };
    for name in names {
        if !seen.insert(name) {
            continue;
        }
        let sym = ImportSymbol::ByName(name.to_string());
        for &dll in &dlls {
            if imported.contains(&(dll.to_string(), name)) {
                continue;
            }
            let Some(spec) = lookup_api_for_arch(arch, dll, &sym) else {
                continue;
            };
            // Go programs reach almost every API this way, and Go packages look their functions
            // up when they start (a clipboard package resolves the user32 clipboard calls, and
            // `MustFindProc` panics without them), so for them every named family counts: the
            // registry (time zone names, MIME types) and the GUI too.
            let framework_ok = |f: Feature| packed_strings || f.macos_frameworks().is_empty();
            if spec
                .lowering_symbol
                .starts_with(rosettost_ir::CRT_DATA_PREFIX)
                || spec
                    .feature
                    .is_some_and(|f| !required_features.contains(&f) && !framework_ok(f))
            {
                continue;
            }
            if let Some(f) = spec.feature {
                required_features.insert(f);
            }
            found.push(ResolvedImport {
                dll: dll.to_string(),
                symbol: name.to_string(),
                lowering_symbol: spec.lowering_symbol.to_string(),
                is_stub: false,
                macos_equivalent: spec.macos_equivalent.to_string(),
            });
        }
    }
    found
}

/// Whether `name` (ASCII) appears in the image, in any case, as narrow or UTF-16LE text.
fn image_names(image: &[u8], name: &str) -> bool {
    let narrow = name.as_bytes();
    let wide: Vec<u8> = narrow.iter().flat_map(|&b| [b, 0]).collect();
    [narrow, wide.as_slice()].iter().any(|pat| {
        image
            .windows(pat.len())
            .any(|w| w.eq_ignore_ascii_case(pat))
    })
}

/// Runs of 4 to 64 identifier characters (starting with a letter) followed by a NUL byte.
fn nul_terminated_identifiers(image: &[u8]) -> impl Iterator<Item = &str> {
    let is_ident = |b: u8| b.is_ascii_alphanumeric() || b == b'_';
    let mut start = 0usize;
    let mut i = 0usize;
    std::iter::from_fn(move || {
        while i < image.len() {
            let b = image[i];
            i += 1;
            if is_ident(b) {
                continue;
            }
            let run = &image[start..i - 1];
            start = i;
            if b == 0 && (4..=64).contains(&run.len()) && run[0].is_ascii_alphabetic() {
                // The run holds ASCII identifier bytes only.
                return std::str::from_utf8(run).ok();
            }
        }
        None
    })
}

/// The lowered API names that appear anywhere in the image. The Go linker stores string
/// literals back to back without terminators ("CloseHandleCreateFileWDeleteFileW", and
/// "RtlGetVersion" right before a lower-case "tls..."), so a name can't be told apart by what
/// surrounds it; every catalog name is looked for as plain text instead.
fn packed_identifiers(image: &[u8]) -> BTreeSet<&'static str> {
    let mut by_prefix: HashMap<[u8; 4], Vec<&'static str>> = HashMap::new();
    let mut short: Vec<&'static str> = Vec::new();
    for name in rosettost_ir::api_names() {
        match name.as_bytes().first_chunk::<4>() {
            Some(&p) => by_prefix.entry(p).or_default().push(name),
            None => short.push(name),
        }
    }
    let mut out: BTreeSet<&'static str> = BTreeSet::new();
    for (i, w) in image.windows(4).enumerate() {
        if let Some(names) = by_prefix.get(w) {
            for &name in names {
                if image[i..].starts_with(name.as_bytes()) {
                    out.insert(name);
                }
            }
        }
    }
    for name in short {
        if image.windows(name.len()).any(|w| w == name.as_bytes()) {
            out.insert(name);
        }
    }
    out
}

fn sanitize_ident(s: &str) -> String {
    s.chars()
        .map(|c| if c.is_ascii_alphanumeric() { c } else { '_' })
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;
    use rosettost_pe::{ExportEntry, ImportEntry};

    fn x86_image() -> PeFile {
        let mut pe = x64::insn_runs::tests::image_with_code(&[0xc3]);
        pe.architecture = Architecture::X86;
        pe.imports.clear();
        pe
    }

    /// The audit and the resolver agree on a catalog API that x86 guests can't call yet
    /// (msvcrt's __C_specific_handler) when a companion DLL exports it: it is unsupported.
    #[test]
    fn audit_matches_the_resolver_for_lowerings_x86_cannot_call() {
        let sym = ImportSymbol::ByName("__C_specific_handler".into());
        assert!(lookup_api("msvcr71.dll", &sym).is_some());
        assert!(lookup_api_for_arch(Architecture::X86, "msvcr71.dll", &sym).is_none());
        let mut dll = x86_image();
        dll.is_dll = true;
        dll.exports = vec![ExportEntry {
            name: Some("__C_specific_handler".into()),
            ordinal: 1,
            rva: 0x1000,
            forwarder: None,
        }];
        let mut main = x86_image();
        main.imports = vec![ImportEntry {
            dll_name: "msvcr71.dll".into(),
            dll_lower: "msvcr71.dll".into(),
            symbol: sym.clone(),
            iat_rva: 0x1100,
            delay_load: false,
        }];
        let dlls = vec![("msvcr71.dll".to_string(), dll)];
        let report = rosettost_ir::audit_pe_graph(Some("main.exe"), &main, &dlls);
        assert_eq!(
            report.unsupported_imports.len(),
            1,
            "{:?}",
            report.unsupported_imports
        );
        let lookup = BTreeMap::from([("msvcr71.dll".to_string(), (0x10000u32, &dlls[0].1))]);
        assert!(
            resolve_target_recursive(
                Architecture::X86,
                "msvcr71.dll",
                "msvcr71.dll",
                &sym,
                &lookup,
                0
            )
            .is_none()
        );
    }

    /// An x86 DLL forwarding to an x86-only CRT export (`MSVCRT._ftol`) needs no msvcrt.dll,
    /// so an msvcrt.dll of another architecture in the search folder doesn't matter.
    #[test]
    fn forwarders_use_the_architecture_aware_lookup() {
        let dir = std::env::temp_dir().join(format!("rosettost_fwd_{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(&dir).unwrap();
        let x64_dll = x64::insn_runs::tests::image_with_code(&[0xc3]);
        fs::write(dir.join("msvcrt.dll"), &x64_dll.raw).unwrap();
        let mut x86 = x64::insn_runs::tests::image_with_code(&[0xc3]);
        x86.architecture = Architecture::X86;
        x86.imports.clear();
        x86.exports = vec![ExportEntry {
            name: Some("ftol".into()),
            ordinal: 1,
            rva: 0,
            forwarder: Some("MSVCRT._ftol".into()),
        }];
        let found = discover_companion_dlls(&x86, None, std::slice::from_ref(&dir));
        let _ = fs::remove_dir_all(&dir);
        assert!(matches!(found.as_deref(), Ok([])), "{:?}", found.err());
    }
}
