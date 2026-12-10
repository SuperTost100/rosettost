use rosettost_pe::{
    Architecture, ImportEntry, ImportSymbol, PackerWarning, PeFile, Relocation, Subsystem,
    TlsDirectory,
};
use serde::Serialize;
use std::collections::{BTreeMap, BTreeSet};

mod crt_catalog;
pub use crt_catalog::{CRT_DATA_PREFIX, CRT_SETJMP_SYMBOL, crt_entries};
mod x86_abi;
pub use x86_abi::{
    X86_CUSTOM_ADAPTERS, X86Arg, X86Conv, X86Ret, X86Sig, is_cdecl_mangled_name,
    is_x86_supported_lowering, parse_x86_sig, x86_adapter_is_cdecl, x86_adapter_pops,
    x86_gui_glue_adapters, x86_gui_signature_symbols, x86_import_extra_pop, x86_signature,
    x86_stdcall_arg_bytes,
};
mod seh_catalog;
pub use seh_catalog::{eh_lowering_symbols, eh_needs_return_address, eh_x86_noop};

/// Minimal per-feature native macOS glue modules.
/// Only features actually imported by the input PE are compiled into the output `.app`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum Feature {
    StdIoHandles,
    FileIo,
    FileMapping,
    Console,
    Heap,
    ProcessEnv,
    Locale,
    GuiAlerts,
    GuiWindowing,
    Registry,
    SyncPrimitives,
    Threading,
    DynamicLoader,
    /// Child processes, process handles and named pipes (posix_spawn, waitpid, Unix sockets).
    Process,
    /// Winsock 2 (BSD sockets with Windows layouts and constants).
    Sockets,
    /// Tokens, SIDs, security descriptors, random numbers and hashes.
    Security,
    /// System information, version, resources, environment and time conversions.
    SystemInfo,
    /// The Windows C runtime (msvcrt, UCRT, vcruntime): stdio, startup, strings, printf.
    Crt,
    /// vcomp140.dll, the MSVC OpenMP runtime: teams of guest threads on pthreads.
    OpenMp,
}

impl Feature {
    pub fn macos_frameworks(self) -> &'static [&'static str] {
        match self {
            Feature::GuiAlerts => &["CoreFoundation"],
            Feature::GuiWindowing => &[
                "CoreFoundation",
                "CoreGraphics",
                "CoreText",
                "AppKit",
                "Carbon",
                "UniformTypeIdentifiers",
                "ImageIO",
            ],
            Feature::Registry => &["CoreFoundation"],
            _ => &[],
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum LoweringKind {
    /// Emitted directly as native macOS POSIX/libc/Foundation code at the call site.
    DirectInline,
    /// Uses a minimal per-feature native macOS helper compiled directly into the output binary.
    MinimalGlue,
}

#[derive(Debug, Clone, Copy)]
pub struct ApiSpec {
    pub canonical_id: &'static str,
    pub kind: LoweringKind,
    pub feature: Option<Feature>,
    pub macos_equivalent: &'static str,
    /// Name of the generated C/Obj-C lowering helper `rt_api_<fn_name>(CpuState *c)`.
    pub lowering_symbol: &'static str,
}

#[derive(Debug, Clone, Serialize)]
pub struct AuditedImport {
    pub dll: String,
    pub symbol: String,
    pub iat_rva: u32,
    pub supported: bool,
    pub lowering: Option<LoweringKind>,
    pub macos_equivalent: Option<String>,
    pub required_feature: Option<Feature>,
}

#[derive(Debug, Clone, Serialize)]
pub struct CompatibilityReport {
    pub architecture: Architecture,
    pub architecture_supported: bool,
    pub subsystem: Subsystem,
    pub is_dll: bool,
    pub is_dotnet: bool,
    /// The packer or protector the main executable or a companion DLL is packed with.
    pub packer: Option<String>,
    /// The companion DLL that is packed, when it isn't the main executable.
    pub packed_module: Option<String>,
    /// Go code in the main executable or a companion DLL. Its runtime switches goroutine
    /// stacks by jumping to saved addresses, so the program is translated as resumable
    /// (`TranslatedModule::resumable`), which only the x64 lifter does so far.
    pub is_go: bool,
    /// The companion DLL with Go code, when it isn't the main executable.
    pub go_module: Option<String>,
    /// A module with Go code but no Go function table (`runtime.pclntab`, which Go 1.18 and
    /// later write). Without it the translator doesn't know where the runtime continues, so
    /// the program is refused.
    pub go_without_table: bool,
    /// That module, when it isn't the main executable.
    pub go_without_table_module: Option<String>,
    pub relocs_stripped: bool,
    /// A module without relocations can't be placed at its preferred base. A main executable
    /// without relocations is supported: an x64 one is mapped at its preferred base when the
    /// program starts, and an x86 one when its combined image fits there in the arena. Windows
    /// doesn't load ARM64 images without relocations, so those are refused.
    pub relocs_stripped_unsupported: bool,
    pub has_tls: bool,
    pub has_delay_imports: bool,
    pub entry_point_executable: bool,
    pub entry_point_rva: u32,
    pub total_imports: usize,
    pub supported_imports: usize,
    pub unsupported_imports: Vec<AuditedImport>,
    pub supported_details: Vec<AuditedImport>,
    pub required_features: BTreeSet<Feature>,
    pub companion_dlls: Vec<String>,
    pub warnings: Vec<PackerWarning>,
}

impl CompatibilityReport {
    pub fn is_clean(&self) -> bool {
        self.architecture_supported
            && !self.is_dotnet
            && self.packer.is_none()
            && !(self.is_go && self.architecture != Architecture::X64)
            && !self.go_without_table
            && !self.is_dll
            && self.entry_point_executable
            && !self.relocs_stripped_unsupported
            && self.unsupported_imports.is_empty()
    }
}

/// Architecture-independent representation of a lifted guest function ready for C/Obj-C codegen.
#[derive(Debug, Clone)]
pub struct LiftedFunction {
    pub rva: u32,
    pub name: String,
    /// Statements forming the body of `void fn_<rva>(CpuState *c)`, or when `resumable` of
    /// `uint64_t fn_<rva>(CpuState *c, uint32_t at)`.
    pub body_statements: Vec<String>,
    /// Internal instruction RVAs that may be targeted by branches or local switch tables.
    pub label_rvas: Vec<u32>,
    /// In a resumable module, the places the function can be entered at besides its start, as
    /// `(combined RVA, module-local label RVA)`: the return address of every call it makes, and
    /// other addresses the guest saves and jumps back to (see [`TranslatedModule::resumable`]).
    pub resume_points: Vec<(u32, u32)>,
    /// Whether the function was lifted for a resumable module, which every function of one is.
    pub resumable: bool,
}

#[derive(Debug, Clone)]
pub struct ModuleExport {
    pub name: Option<String>,
    pub ordinal: u32,
    /// Combined RVA inside `TranslatedModule::virtual_image`.
    pub target_rva: u32,
}

#[derive(Debug, Clone)]
pub struct LoadedModule {
    /// Lowercase module filename (for example `"helper.dll"` or `"app.exe"`).
    pub name: String,
    /// Byte offset of this PE inside `TranslatedModule::virtual_image` (0 for the main `.exe`).
    pub rva_offset: u32,
    /// Virtual image size (`SizeOfImage`) of this PE module.
    pub image_size: u32,
    pub preferred_base: u64,
    /// Combined RVA of `DllMain` for companion DLLs (None for the main `.exe` or DLLs with no entry).
    pub dll_main_rva: Option<u32>,
    /// Base relocations relative to this module (add `rva_offset` at runtime).
    pub relocations: Vec<Relocation>,
    pub exports: Vec<ModuleExport>,
    /// Static TLS directory of this module (RVAs relative to the module).
    pub tls: Option<TlsDirectory>,
}

/// Complete lifted translation unit emitted by `rosettost-lift` and consumed by `rosettost-codegen`.
#[derive(Debug, Clone)]
pub struct TranslatedModule {
    pub app_name: String,
    pub architecture: Architecture,
    pub subsystem: Subsystem,
    pub image_base: u64,
    pub entry_point_rva: u32,
    pub virtual_image: Vec<u8>,
    pub relocations: Vec<Relocation>,
    pub loaded_modules: Vec<LoadedModule>,
    /// Every lifted function, in address order. Empty when the lifter handed them to a sink
    /// instead (`rosettost_lift::lift_pe_to_sink`), as the CLI does.
    pub functions: Vec<LiftedFunction>,
    /// Maps each combined PE IAT slot RVA to its resolved native API lowering (or stub).
    pub iat_lowerings: BTreeMap<u32, ResolvedImport>,
    /// Maps each combined PE IAT slot RVA to a target combined RVA inside a statically linked companion DLL.
    pub iat_patches: BTreeMap<u32, u32>,
    /// Lowered kernel32 APIs the program does not import but names in its image, so it can
    /// reach them through `GetProcAddress` (Rust's std resolves `WaitOnAddress` that way).
    /// Their call sentinels follow the IAT ones.
    pub dynamic_lowerings: Vec<ResolvedImport>,
    pub required_features: BTreeSet<Feature>,
    pub report: CompatibilityReport,
    /// The lifted code can continue at any return address, not only return to the C frame
    /// that made the call. Each lifted function returns the guest address execution continues
    /// at, a call site compares it with its own return address, and a mismatch unwinds the C
    /// stack to the nearest native caller, which enters the function holding that address there.
    /// Programs that switch stacks themselves need it (the Go scheduler jumps to saved
    /// addresses on other goroutine stacks); other programs don't pay for it.
    pub resumable: bool,
}

impl TranslatedModule {
    /// Every API lowering with a call sentinel, in sentinel order: the IAT slots, then the
    /// lowerings only `GetProcAddress` reaches.
    pub fn api_lowerings(&self) -> impl Iterator<Item = &ResolvedImport> {
        self.iat_lowerings
            .values()
            .chain(self.dynamic_lowerings.iter())
    }

    /// Number of call sentinels.
    pub fn api_lowering_count(&self) -> usize {
        self.iat_lowerings.len() + self.dynamic_lowerings.len()
    }
}

#[derive(Debug, Clone)]
pub struct ResolvedImport {
    pub dll: String,
    pub symbol: String,
    pub lowering_symbol: String,
    pub is_stub: bool,
    pub macos_equivalent: String,
}

/// The C runtime functions that start a program: `_spawn*` and `_exec*`, narrow and wide.
fn crt_starts_processes(name: &str) -> bool {
    let n = name
        .strip_prefix("_w")
        .or_else(|| name.strip_prefix('_'))
        .unwrap_or("");
    n.starts_with("spawn") || n.starts_with("exec")
}

/// True for the C runtime DLLs: msvcrt and its older versions, the UCRT and vcruntime. Only
/// their real names count, so a program's own `msvcr_helper.dll` keeps its exports.
pub(crate) fn is_crt_dll(dll_lower: &str) -> bool {
    dll_lower.starts_with("api-ms-win-crt-")
        || dll_lower == "ucrtbase.dll"
        || dll_lower == "crtdll.dll"
        || is_msvcrt_dll(dll_lower)
        || is_vcruntime_dll(dll_lower)
}

/// msvcrt.dll and the versioned Visual C++ runtimes: msvcrt20.dll, msvcrt40.dll, msvcr70.dll
/// to msvcr120.dll, and their debug builds (msvcrtd.dll, msvcr90d.dll).
pub(crate) fn is_msvcrt_dll(dll_lower: &str) -> bool {
    let Some(rest) = dll_lower
        .strip_prefix("msvcr")
        .and_then(|r| r.strip_suffix(".dll"))
    else {
        return false;
    };
    let (t, rest) = match rest.strip_prefix('t') {
        Some(r) => (true, r),
        None => (false, rest),
    };
    let digits = rest.strip_suffix('d').unwrap_or(rest);
    digits.bytes().all(|b| b.is_ascii_digit()) && (t || !digits.is_empty())
}

/// vcruntime140.dll, vcruntime140_1.dll and their debug builds (vcruntime140d.dll).
fn is_vcruntime_dll(dll_lower: &str) -> bool {
    let Some(rest) = dll_lower
        .strip_prefix("vcruntime")
        .and_then(|r| r.strip_suffix(".dll"))
    else {
        return false;
    };
    let rest = rest.strip_suffix('d').unwrap_or(rest);
    let (version, part) = rest.split_once('_').unwrap_or((rest, "0"));
    [version, part]
        .iter()
        .all(|s| !s.is_empty() && s.bytes().all(|b| b.is_ascii_digit()))
}

fn normalize_dll(dll_lower: &str) -> &str {
    if is_crt_dll(dll_lower) {
        "crt"
    } else if dll_lower == "combase.dll"
        || dll_lower.starts_with("api-ms-win-core-com-l")
        || dll_lower.starts_with("api-ms-win-core-winrt-")
    {
        // combase implements the COM basics ole32 forwards to it (CoTaskMemFree,
        // CoInitializeEx...) and the WinRT api sets (RoInitialize...).
        "combase.dll"
    } else if dll_lower.starts_with("api-ms-win-core-") || dll_lower == "kernelbase.dll" {
        "kernel32.dll"
    } else {
        dll_lower
    }
}

macro_rules! direct {
    ($id:expr, $eq:expr, $sym:expr) => {
        Some(ApiSpec {
            canonical_id: $id,
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: $eq,
            lowering_symbol: $sym,
        })
    };
}

macro_rules! glue {
    ($id:expr, $feat:expr, $eq:expr, $sym:expr) => {
        Some(ApiSpec {
            canonical_id: $id,
            kind: LoweringKind::MinimalGlue,
            feature: Some($feat),
            macos_equivalent: $eq,
            lowering_symbol: $sym,
        })
    };
}

mod gui_catalog;
mod sys_catalog;
pub use gui_catalog::gui_lowering_symbols;
pub use sys_catalog::sys_lowering_symbols;

/// Adds the glue features that the given ones build on.
pub fn complete_features(required_features: &mut BTreeSet<Feature>) {
    // The CRT keeps its streams on host fds, maps paths and the command line like kernel32 and
    // starts _beginthread threads through the CreateThread glue.
    if required_features.contains(&Feature::Crt) {
        required_features.insert(Feature::FileIo);
        required_features.insert(Feature::ProcessEnv);
        required_features.insert(Feature::Threading);
    }
    sys_catalog::add_implied_features(required_features);
    if required_features.contains(&Feature::FileIo)
        || required_features.contains(&Feature::Console)
        || required_features.contains(&Feature::FileMapping)
    {
        required_features.insert(Feature::StdIoHandles);
        required_features.insert(Feature::FileIo);
    }
    if required_features.contains(&Feature::Console)
        || required_features.contains(&Feature::FileIo)
        || required_features.contains(&Feature::ProcessEnv)
    {
        required_features.insert(Feature::Locale);
    }
}

pub fn lookup_api(dll_lower: &str, symbol: &ImportSymbol) -> Option<ApiSpec> {
    let dll = normalize_dll(dll_lower);
    // combase's own entries (the WinRT basics) first, then the ole32 COM basics it implements.
    // shortcut: combase also finds the ole32 entries it doesn't export (CoInitialize), so a
    // probe of combase for one succeeds; list combase's own entries if an app relies on that.
    if dll == "combase.dll" {
        return lookup_dll_api(dll_lower, dll, symbol)
            .or_else(|| lookup_dll_api(dll_lower, "ole32.dll", symbol));
    }
    lookup_dll_api(dll_lower, dll, symbol)
}

/// The lowering of `symbol` in `dll`, the folded name of `dll_lower`.
fn lookup_dll_api(dll_lower: &str, dll: &str, symbol: &ImportSymbol) -> Option<ApiSpec> {
    let name = match symbol {
        ImportSymbol::ByName(name) => name.as_str(),
        ImportSymbol::ByOrdinal(ord) => {
            sys_catalog::ordinal_name(dll, *ord).or_else(|| gui_catalog::ordinal_name(dll, *ord))?
        }
    };
    // Exceptions first: sys_catalog keeps registration-only vectored-handler entries.
    if let Some(spec) = seh_catalog::lookup(dll, name) {
        return Some(spec);
    }
    if let Some(spec) = sys_catalog::lookup(dll, name) {
        return Some(spec);
    }
    if let Some(spec) = gui_catalog::lookup(dll, name) {
        return Some(spec);
    }

    match (dll, name) {
        // --- Direct inline kernel32 / process / time / SEH / pointers ---
        ("kernel32.dll", "ExitProcess") => {
            direct!(
                "kernel32!ExitProcess",
                "fflush(NULL); _exit(code)",
                "rt_api_exit_process"
            )
        }
        ("kernel32.dll", "Sleep") => direct!("kernel32!Sleep", "nanosleep", "rt_api_sleep"),
        ("kernel32.dll", "GetTickCount") => direct!(
            "kernel32!GetTickCount",
            "clock_gettime_nsec_np / 1e6",
            "rt_api_get_tick_count"
        ),
        ("kernel32.dll", "GetTickCount64") => direct!(
            "kernel32!GetTickCount64",
            "clock_gettime_nsec_np / 1e6",
            "rt_api_get_tick_count64"
        ),
        ("kernel32.dll", "GetCurrentProcessId") => direct!(
            "kernel32!GetCurrentProcessId",
            "getpid()",
            "rt_api_get_current_process_id"
        ),
        ("kernel32.dll", "GetCurrentThreadId") => direct!(
            "kernel32!GetCurrentThreadId",
            "per-thread Windows thread ID",
            "rt_api_get_current_thread_id"
        ),
        ("kernel32.dll", "GetCurrentProcess") => direct!(
            "kernel32!GetCurrentProcess",
            "pseudo-handle (-1)",
            "rt_api_get_current_process"
        ),
        ("kernel32.dll", "GetCurrentThread") => direct!(
            "kernel32!GetCurrentThread",
            "pseudo-handle (-2)",
            "rt_api_get_current_thread"
        ),
        ("kernel32.dll", "GetLastError") => direct!(
            "kernel32!GetLastError",
            "thread-local last error",
            "rt_api_get_last_error"
        ),
        ("kernel32.dll", "SetLastError") => direct!(
            "kernel32!SetLastError",
            "thread-local last error",
            "rt_api_set_last_error"
        ),
        ("kernel32.dll", "IsDebuggerPresent") => direct!(
            "kernel32!IsDebuggerPresent",
            "return 0",
            "rt_api_return_zero"
        ),
        ("kernel32.dll", "IsThreadAFiber") => {
            direct!("kernel32!IsThreadAFiber", "return 0", "rt_api_return_zero")
        }
        ("kernel32.dll", "IsProcessorFeaturePresent") => direct!(
            "kernel32!IsProcessorFeaturePresent",
            "SSE2 feature flags",
            "rt_api_is_processor_feature_present"
        ),
        ("kernel32.dll", "AreFileApisANSI") => direct!(
            "kernel32!AreFileApisANSI",
            "return 1 (UTF-8/ANSI)",
            "rt_api_return_one"
        ),
        ("kernel32.dll", "EncodePointer" | "DecodePointer") => direct!(
            "kernel32!EncodePointer",
            "identity pointer transform",
            "rt_api_encode_pointer"
        ),
        ("kernel32.dll", "OutputDebugStringA") => direct!(
            "kernel32!OutputDebugStringA",
            "fputs to stderr",
            "rt_api_output_debug_a"
        ),
        ("kernel32.dll", "OutputDebugStringW") => glue!(
            "kernel32!OutputDebugStringW",
            Feature::Locale,
            "UTF-16->UTF-8 stderr",
            "rt_api_output_debug_w"
        ),
        ("kernel32.dll", "QueryPerformanceCounter") => direct!(
            "kernel32!QueryPerformanceCounter",
            "clock_gettime_nsec_np",
            "rt_api_query_performance_counter"
        ),
        ("kernel32.dll", "QueryPerformanceFrequency") => direct!(
            "kernel32!QueryPerformanceFrequency",
            "1_000_000_000 Hz",
            "rt_api_query_performance_frequency"
        ),
        ("kernel32.dll", "GetSystemTimeAsFileTime" | "GetSystemTimePreciseAsFileTime") => direct!(
            "kernel32!GetSystemTimeAsFileTime",
            "gettimeofday -> FILETIME",
            "rt_api_get_system_time_as_file_time"
        ),
        ("kernel32.dll", "GetSystemTime") => direct!(
            "kernel32!GetSystemTime",
            "gmtime_r -> SYSTEMTIME",
            "rt_api_get_system_time"
        ),
        ("kernel32.dll", "SystemTimeToFileTime") => direct!(
            "kernel32!SystemTimeToFileTime",
            "timegm -> FILETIME",
            "rt_api_system_time_to_file_time"
        ),
        ("kernel32.dll", "FileTimeToSystemTime") => direct!(
            "kernel32!FileTimeToSystemTime",
            "FILETIME -> gmtime_r",
            "rt_api_file_time_to_system_time"
        ),
        ("kernel32.dll", "SystemTimeToTzSpecificLocalTime") => direct!(
            "kernel32!SystemTimeToTzSpecificLocalTime",
            "localtime_r",
            "rt_api_system_time_to_local"
        ),
        ("kernel32.dll", "GetTimeZoneInformation") => direct!(
            "kernel32!GetTimeZoneInformation",
            "localtime_r tz offset",
            "rt_api_get_tz_info"
        ),
        ("kernel32.dll", "GetSystemInfo") => direct!(
            "kernel32!GetSystemInfo",
            "sysconf page/cpu count",
            "rt_api_get_system_info"
        ),

        // --- StdIO & Console ---
        ("kernel32.dll", "GetStdHandle") => glue!(
            "kernel32!GetStdHandle",
            Feature::StdIoHandles,
            "STDIN/STDOUT/STDERR",
            "rt_api_get_std_handle"
        ),
        ("kernel32.dll", "SetStdHandle") => glue!(
            "kernel32!SetStdHandle",
            Feature::StdIoHandles,
            "update std handle table",
            "rt_api_set_std_handle"
        ),
        ("kernel32.dll", "GetConsoleMode") => glue!(
            "kernel32!GetConsoleMode",
            Feature::Console,
            "isatty(fd) console mode",
            "rt_api_get_console_mode"
        ),
        ("kernel32.dll", "SetConsoleMode") => glue!(
            "kernel32!SetConsoleMode",
            Feature::Console,
            "termios ISIG/ICANON/ECHO",
            "rt_api_set_console_mode"
        ),
        ("kernel32.dll", "SetConsoleCtrlHandler") => glue!(
            "kernel32!SetConsoleCtrlHandler",
            Feature::Console,
            "signal handler stub",
            "rt_api_return_one"
        ),
        ("kernel32.dll", "GetConsoleScreenBufferInfo") => glue!(
            "kernel32!GetConsoleScreenBufferInfo",
            Feature::Console,
            "ioctl TIOCGWINSZ",
            "rt_api_get_console_sbi"
        ),
        ("kernel32.dll", "WriteConsoleA") => glue!(
            "kernel32!WriteConsoleA",
            Feature::FileIo,
            "write(fd, buf, len)",
            "rt_api_write_file"
        ),
        ("kernel32.dll", "WriteConsoleW") => glue!(
            "kernel32!WriteConsoleW",
            Feature::Console,
            "UTF-16->UTF-8 write(fd)",
            "rt_api_write_console_w"
        ),
        ("kernel32.dll", "ReadConsoleW") => glue!(
            "kernel32!ReadConsoleW",
            Feature::Console,
            "read(fd) UTF-8->UTF-16",
            "rt_api_read_console_w"
        ),

        // --- File I/O & Directory ---
        ("kernel32.dll", "WriteFile") => glue!(
            "kernel32!WriteFile",
            Feature::FileIo,
            "write(fd, buf, len)",
            "rt_api_write_file"
        ),
        ("kernel32.dll", "ReadFile") => glue!(
            "kernel32!ReadFile",
            Feature::FileIo,
            "read(fd, buf, len)",
            "rt_api_read_file"
        ),
        ("kernel32.dll", "CreateFileA") => glue!(
            "kernel32!CreateFileA",
            Feature::FileIo,
            "open(mapped_macos_path)",
            "rt_api_create_file_a"
        ),
        ("kernel32.dll", "CreateFileW") => glue!(
            "kernel32!CreateFileW",
            Feature::FileIo,
            "UTF-16->UTF-8 open(mapped_macos_path)",
            "rt_api_create_file_w"
        ),
        ("kernel32.dll", "CloseHandle") => glue!(
            "kernel32!CloseHandle",
            Feature::FileIo,
            "close(fd)",
            "rt_api_close_handle"
        ),
        ("kernel32.dll", "GetFileSize") => glue!(
            "kernel32!GetFileSize",
            Feature::FileIo,
            "fstat(fd).st_size",
            "rt_api_get_file_size"
        ),
        ("kernel32.dll", "GetFileSizeEx") => glue!(
            "kernel32!GetFileSizeEx",
            Feature::FileIo,
            "fstat(fd).st_size",
            "rt_api_get_file_size_ex"
        ),
        ("kernel32.dll", "SetFilePointer") => glue!(
            "kernel32!SetFilePointer",
            Feature::FileIo,
            "lseek(fd)",
            "rt_api_set_file_pointer"
        ),
        ("kernel32.dll", "SetFilePointerEx") => glue!(
            "kernel32!SetFilePointerEx",
            Feature::FileIo,
            "lseek(fd, off64)",
            "rt_api_set_file_pointer_ex"
        ),
        ("kernel32.dll", "SetEndOfFile") => glue!(
            "kernel32!SetEndOfFile",
            Feature::FileIo,
            "ftruncate(fd, lseek(CUR))",
            "rt_api_set_end_of_file"
        ),
        ("kernel32.dll", "SetFileTime") => glue!(
            "kernel32!SetFileTime",
            Feature::FileIo,
            "futimens(fd)",
            "rt_api_set_file_time"
        ),
        ("kernel32.dll", "DeleteFileA") => glue!(
            "kernel32!DeleteFileA",
            Feature::FileIo,
            "unlink(mapped_path)",
            "rt_api_delete_file_a"
        ),
        ("kernel32.dll", "DeleteFileW") => glue!(
            "kernel32!DeleteFileW",
            Feature::FileIo,
            "UTF-16 unlink(mapped_path)",
            "rt_api_delete_file_w"
        ),
        ("kernel32.dll", "CreateDirectoryA") => glue!(
            "kernel32!CreateDirectoryA",
            Feature::FileIo,
            "mkdir(mapped_path)",
            "rt_api_create_directory_a"
        ),
        ("kernel32.dll", "CreateDirectoryW") => glue!(
            "kernel32!CreateDirectoryW",
            Feature::FileIo,
            "UTF-16 mkdir(mapped_path)",
            "rt_api_create_directory_w"
        ),
        ("kernel32.dll", "FlushFileBuffers") => glue!(
            "kernel32!FlushFileBuffers",
            Feature::FileIo,
            "fsync(fd)",
            "rt_api_flush_file_buffers"
        ),
        ("kernel32.dll", "GetFileType") => glue!(
            "kernel32!GetFileType",
            Feature::FileIo,
            "fstat -> FILE_TYPE_*",
            "rt_api_get_file_type"
        ),
        ("kernel32.dll", "GetFullPathNameW") => glue!(
            "kernel32!GetFullPathNameW",
            Feature::FileIo,
            "normalized C:\\ path UTF-16",
            "rt_api_get_full_path_name_w"
        ),
        ("kernel32.dll", "GetTempPathW" | "GetTempPath2W") => glue!(
            "kernel32!GetTempPathW",
            Feature::FileIo,
            "host $TMPDIR as C:\\..., UTF-16",
            "rt_api_get_temp_path_w"
        ),
        ("kernel32.dll", "LockFileEx") => glue!(
            "kernel32!LockFileEx",
            Feature::FileIo,
            "fcntl F_SETLK",
            "rt_api_lock_file_ex"
        ),
        ("kernel32.dll", "UnlockFileEx") => glue!(
            "kernel32!UnlockFileEx",
            Feature::FileIo,
            "fcntl F_UNLCK",
            "rt_api_unlock_file_ex"
        ),

        // --- File Mapping ---
        ("kernel32.dll", "CreateFileMappingW") => glue!(
            "kernel32!CreateFileMappingW",
            Feature::FileMapping,
            "file mapping descriptor",
            "rt_api_create_file_mapping_w"
        ),
        ("kernel32.dll", "MapViewOfFile") => glue!(
            "kernel32!MapViewOfFile",
            Feature::FileMapping,
            "mmap(fd)",
            "rt_api_map_view_of_file"
        ),
        ("kernel32.dll", "UnmapViewOfFile") => glue!(
            "kernel32!UnmapViewOfFile",
            Feature::FileMapping,
            "munmap",
            "rt_api_unmap_view_of_file"
        ),
        ("kernel32.dll", "FlushViewOfFile") => glue!(
            "kernel32!FlushViewOfFile",
            Feature::FileMapping,
            "msync",
            "rt_api_flush_view_of_file"
        ),

        // --- Heap & Virtual Memory ---
        ("kernel32.dll", "GetProcessHeap") => glue!(
            "kernel32!GetProcessHeap",
            Feature::Heap,
            "process heap sentinel",
            "rt_api_get_process_heap"
        ),
        ("kernel32.dll", "HeapCreate") => glue!(
            "kernel32!HeapCreate",
            Feature::Heap,
            "heap sentinel",
            "rt_api_get_process_heap"
        ),
        ("kernel32.dll", "HeapDestroy") => glue!(
            "kernel32!HeapDestroy",
            Feature::Heap,
            "return 1",
            "rt_api_return_one"
        ),
        ("kernel32.dll", "HeapCompact") => glue!(
            "kernel32!HeapCompact",
            Feature::Heap,
            "return 0",
            "rt_api_return_zero"
        ),
        ("kernel32.dll", "HeapValidate") => glue!(
            "kernel32!HeapValidate",
            Feature::Heap,
            "return 1",
            "rt_api_return_one"
        ),
        ("kernel32.dll", "HeapAlloc") => glue!(
            "kernel32!HeapAlloc",
            Feature::Heap,
            "tracked malloc / calloc",
            "rt_api_heap_alloc"
        ),
        ("kernel32.dll", "HeapReAlloc") => glue!(
            "kernel32!HeapReAlloc",
            Feature::Heap,
            "tracked realloc",
            "rt_api_heap_realloc"
        ),
        ("kernel32.dll", "HeapFree") => glue!(
            "kernel32!HeapFree",
            Feature::Heap,
            "tracked free",
            "rt_api_heap_free"
        ),
        ("kernel32.dll", "HeapSize") => glue!(
            "kernel32!HeapSize",
            Feature::Heap,
            "tracked allocation size",
            "rt_api_heap_size"
        ),
        ("kernel32.dll", "VirtualAlloc") => glue!(
            "kernel32!VirtualAlloc",
            Feature::Heap,
            "mmap(MAP_ANON | MAP_PRIVATE)",
            "rt_api_virtual_alloc"
        ),
        ("kernel32.dll", "VirtualAllocEx") => glue!(
            "kernel32!VirtualAllocEx",
            Feature::Heap,
            "VirtualAlloc for this process",
            "rt_api_virtual_alloc_ex"
        ),
        ("kernel32.dll", "VirtualFree") => glue!(
            "kernel32!VirtualFree",
            Feature::Heap,
            "munmap",
            "rt_api_virtual_free"
        ),
        ("kernel32.dll", "VirtualProtect") => glue!(
            "kernel32!VirtualProtect",
            Feature::Heap,
            "mprotect with per-page protection records",
            "rt_api_virtual_protect"
        ),
        ("kernel32.dll", "VirtualQuery") => glue!(
            "kernel32!VirtualQuery",
            Feature::Heap,
            "MEMORY_BASIC_INFORMATION",
            "rt_api_virtual_query"
        ),

        // --- Process & Environment ---
        ("kernel32.dll", "GetCommandLineA") => glue!(
            "kernel32!GetCommandLineA",
            Feature::ProcessEnv,
            "Windows-quoted argv",
            "rt_api_get_command_line_a"
        ),
        ("kernel32.dll", "GetCommandLineW") => glue!(
            "kernel32!GetCommandLineW",
            Feature::ProcessEnv,
            "UTF-16 Windows-quoted argv",
            "rt_api_get_command_line_w"
        ),
        ("kernel32.dll", "GetStartupInfoW") => glue!(
            "kernel32!GetStartupInfoW",
            Feature::ProcessEnv,
            "zeroed STARTUPINFOW",
            "rt_api_get_startup_info_w"
        ),
        // STARTUPINFOA has the same layout; only its string pointers point at narrow text.
        ("kernel32.dll", "GetStartupInfoA") => glue!(
            "kernel32!GetStartupInfoA",
            Feature::ProcessEnv,
            "zeroed STARTUPINFOA",
            "rt_api_get_startup_info_w"
        ),
        ("kernel32.dll", "GetEnvironmentVariableA") => glue!(
            "kernel32!GetEnvironmentVariableA",
            Feature::ProcessEnv,
            "getenv(name)",
            "rt_api_get_environment_variable_a"
        ),
        ("kernel32.dll", "GetEnvironmentStringsW") => glue!(
            "kernel32!GetEnvironmentStringsW",
            Feature::ProcessEnv,
            "environ -> double-NUL UTF-16 block",
            "rt_api_get_env_strings_w"
        ),
        ("kernel32.dll", "FreeEnvironmentStringsW") => glue!(
            "kernel32!FreeEnvironmentStringsW",
            Feature::ProcessEnv,
            "free(env_block)",
            "rt_api_free_env_strings_w"
        ),
        ("kernel32.dll", "GetCurrentDirectoryA") => glue!(
            "kernel32!GetCurrentDirectoryA",
            Feature::ProcessEnv,
            "guest C:\\ current directory",
            "rt_api_get_current_directory_a"
        ),
        ("kernel32.dll", "GetCurrentDirectoryW") => glue!(
            "kernel32!GetCurrentDirectoryW",
            Feature::ProcessEnv,
            "guest C:\\ current directory UTF-16",
            "rt_api_get_current_directory_w"
        ),
        ("kernel32.dll", "SetCurrentDirectoryA") => glue!(
            "kernel32!SetCurrentDirectoryA",
            Feature::ProcessEnv,
            "set guest current directory",
            "rt_api_set_current_directory_a"
        ),
        ("kernel32.dll", "SetCurrentDirectoryW") => glue!(
            "kernel32!SetCurrentDirectoryW",
            Feature::ProcessEnv,
            "UTF-16 set guest current directory",
            "rt_api_set_current_directory_w"
        ),
        ("kernel32.dll", "GetModuleHandleA") => glue!(
            "kernel32!GetModuleHandleA",
            Feature::ProcessEnv,
            "lookup loaded module handle",
            "rt_api_get_module_handle_a"
        ),
        ("kernel32.dll", "GetModuleHandleW") => glue!(
            "kernel32!GetModuleHandleW",
            Feature::ProcessEnv,
            "UTF-16 lookup loaded module handle",
            "rt_api_get_module_handle_w"
        ),
        ("kernel32.dll", "GetModuleHandleExW") => glue!(
            "kernel32!GetModuleHandleExW",
            Feature::ProcessEnv,
            "g_image_base out param",
            "rt_api_get_module_handle_ex_w"
        ),
        ("kernel32.dll", "GetModuleFileNameW") => glue!(
            "kernel32!GetModuleFileNameW",
            Feature::ProcessEnv,
            "real executable path as C:\\..., UTF-16",
            "rt_api_get_module_file_name_w"
        ),

        // --- Sync, TLS/FLS & Threading ---
        (
            "kernel32.dll",
            "InitializeCriticalSection"
            | "InitializeCriticalSectionAndSpinCount"
            | "InitializeCriticalSectionEx",
        ) => {
            glue!(
                "kernel32!InitializeCriticalSection",
                Feature::SyncPrimitives,
                "pthread_mutex_init (recursive)",
                "rt_api_init_critical_section"
            )
        }
        ("kernel32.dll", "EnterCriticalSection") => glue!(
            "kernel32!EnterCriticalSection",
            Feature::SyncPrimitives,
            "pthread_mutex_lock",
            "rt_api_enter_critical_section"
        ),
        ("kernel32.dll", "TryEnterCriticalSection") => glue!(
            "kernel32!TryEnterCriticalSection",
            Feature::SyncPrimitives,
            "pthread_mutex_trylock",
            "rt_api_try_enter_critical_section"
        ),
        ("kernel32.dll", "LeaveCriticalSection") => glue!(
            "kernel32!LeaveCriticalSection",
            Feature::SyncPrimitives,
            "pthread_mutex_unlock",
            "rt_api_leave_critical_section"
        ),
        ("kernel32.dll", "DeleteCriticalSection") => glue!(
            "kernel32!DeleteCriticalSection",
            Feature::SyncPrimitives,
            "pthread_mutex_destroy",
            "rt_api_delete_critical_section"
        ),
        ("kernel32.dll", "InitializeSRWLock") => glue!(
            "kernel32!InitializeSRWLock",
            Feature::SyncPrimitives,
            "zero SRWLOCK slot",
            "rt_api_init_srw_lock"
        ),
        ("kernel32.dll", "AcquireSRWLockExclusive") => glue!(
            "kernel32!AcquireSRWLockExclusive",
            Feature::SyncPrimitives,
            "pthread_mutex_lock",
            "rt_api_acquire_srw_exclusive"
        ),
        ("kernel32.dll", "TryAcquireSRWLockExclusive") => glue!(
            "kernel32!TryAcquireSRWLockExclusive",
            Feature::SyncPrimitives,
            "pthread_mutex_trylock",
            "rt_api_try_acquire_srw_exclusive"
        ),
        ("kernel32.dll", "ReleaseSRWLockExclusive") => glue!(
            "kernel32!ReleaseSRWLockExclusive",
            Feature::SyncPrimitives,
            "pthread_mutex_unlock",
            "rt_api_release_srw_exclusive"
        ),
        ("kernel32.dll", "InitializeSListHead") => glue!(
            "kernel32!InitializeSListHead",
            Feature::SyncPrimitives,
            "zero SLIST_HEADER",
            "rt_api_init_slist_head"
        ),
        ("kernel32.dll", "InterlockedPushEntrySList") => glue!(
            "kernel32!InterlockedPushEntrySList",
            Feature::SyncPrimitives,
            "atomic push onto SLIST",
            "rt_api_push_slist"
        ),
        ("kernel32.dll", "InterlockedFlushSList") => glue!(
            "kernel32!InterlockedFlushSList",
            Feature::SyncPrimitives,
            "atomic flush SLIST",
            "rt_api_flush_slist"
        ),
        ("kernel32.dll", "TlsAlloc" | "FlsAlloc") => glue!(
            "kernel32!TlsAlloc",
            Feature::Threading,
            "allocate TLS/FLS slot",
            "rt_api_tls_alloc"
        ),
        ("kernel32.dll", "TlsFree" | "FlsFree") => glue!(
            "kernel32!TlsFree",
            Feature::Threading,
            "free TLS/FLS slot",
            "rt_api_tls_free"
        ),
        ("kernel32.dll", "TlsGetValue" | "FlsGetValue") => glue!(
            "kernel32!TlsGetValue",
            Feature::Threading,
            "read TLS/FLS slot",
            "rt_api_tls_get_value"
        ),
        ("kernel32.dll", "TlsSetValue" | "FlsSetValue") => glue!(
            "kernel32!TlsSetValue",
            Feature::Threading,
            "write TLS/FLS slot",
            "rt_api_tls_set_value"
        ),
        ("kernel32.dll", "CreateThread") => glue!(
            "kernel32!CreateThread",
            Feature::Threading,
            "pthread_create",
            "rt_api_create_thread"
        ),
        ("kernel32.dll", "ExitThread") => glue!(
            "kernel32!ExitThread",
            Feature::Threading,
            "pthread_exit",
            "rt_api_exit_thread"
        ),
        ("kernel32.dll", "FreeLibraryAndExitThread") => glue!(
            "kernel32!FreeLibraryAndExitThread",
            Feature::Threading,
            "pthread_exit with the second argument as the exit code",
            "rt_api_free_library_and_exit_thread"
        ),

        // --- Locale & Codepages ---
        ("kernel32.dll", "GetACP" | "GetOEMCP") => {
            direct!("kernel32!GetACP", "CP_UTF8 (65001)", "rt_api_get_utf8_cp")
        }
        ("kernel32.dll", "GetCPInfo") => glue!(
            "kernel32!GetCPInfo",
            Feature::Locale,
            "CPINFO for UTF-8/single-byte",
            "rt_api_get_cp_info"
        ),
        ("kernel32.dll", "IsDBCSLeadByteEx") => direct!(
            "kernel32!IsDBCSLeadByteEx",
            "return 0",
            "rt_api_return_zero"
        ),
        ("kernel32.dll", "GetStringTypeW") => glue!(
            "kernel32!GetStringTypeW",
            Feature::Locale,
            "ctype classification",
            "rt_api_get_string_type_w"
        ),
        ("kernel32.dll", "CompareStringW") => glue!(
            "kernel32!CompareStringW",
            Feature::Locale,
            "UTF-16 comparison",
            "rt_api_compare_string_w"
        ),
        ("kernel32.dll", "LCMapStringW") => glue!(
            "kernel32!LCMapStringW",
            Feature::Locale,
            "case/sort map UTF-16",
            "rt_api_lc_map_string_w"
        ),
        ("kernel32.dll", "IsValidLocale") => {
            direct!("kernel32!IsValidLocale", "return 1", "rt_api_return_one")
        }
        ("kernel32.dll", "GetUserDefaultLCID") => direct!(
            "kernel32!GetUserDefaultLCID",
            "0x0409 (en-US)",
            "rt_api_get_default_lcid"
        ),
        ("kernel32.dll", "EnumSystemLocalesW") => direct!(
            "kernel32!EnumSystemLocalesW",
            "return 1",
            "rt_api_return_one"
        ),

        // --- Dynamic loader (`LoadLibrary` / `GetProcAddress`) ---
        ("kernel32.dll", "LoadLibraryA" | "LoadLibraryExA") => glue!(
            "kernel32!LoadLibraryA",
            Feature::DynamicLoader,
            "builtin kernel32 handle or NULL",
            "rt_api_load_library_a"
        ),
        ("kernel32.dll", "LoadLibraryW") => glue!(
            "kernel32!LoadLibraryW",
            Feature::DynamicLoader,
            "builtin kernel32 handle or NULL",
            "rt_api_load_library_w"
        ),
        ("kernel32.dll", "GetProcAddress") => glue!(
            "kernel32!GetProcAddress",
            Feature::DynamicLoader,
            "lookup lowered API sentinel",
            "rt_api_get_proc_address"
        ),
        ("kernel32.dll", "FreeLibrary") => glue!(
            "kernel32!FreeLibrary",
            Feature::DynamicLoader,
            "return 1",
            "rt_api_return_one"
        ),

        // --- String helpers ---
        ("kernel32.dll", "lstrlenA") => {
            direct!("kernel32!lstrlenA", "strlen(s)", "rt_api_crt_strlen")
        }
        ("kernel32.dll", "lstrcmpA") => {
            direct!("kernel32!lstrcmpA", "strcmp(a, b)", "rt_api_crt_strcmp")
        }
        ("kernel32.dll", "lstrcpyA") => {
            direct!("kernel32!lstrcpyA", "strcpy(dst, src)", "rt_api_crt_strcpy")
        }

        // --- GUI alerts (user32 -> CoreFoundation) ---
        ("user32.dll", "MessageBoxA") => glue!(
            "user32!MessageBoxA",
            Feature::GuiAlerts,
            "CFUserNotificationDisplayAlert",
            "rt_api_message_box_a"
        ),
        ("user32.dll", "MessageBoxW") => glue!(
            "user32!MessageBoxW",
            Feature::GuiAlerts,
            "UTF-16->CFString + CFUserNotificationDisplayAlert",
            "rt_api_message_box_w"
        ),

        // The windowing and GDI APIs are in gui_catalog.rs.

        // --- Windows Registry (advapi32 -> macOS CFPreferences plist) ---
        ("advapi32.dll", "RegCreateKeyExA") => glue!(
            "advapi32!RegCreateKeyExA",
            Feature::Registry,
            "CFPreferences plist key create",
            "rt_api_reg_create_key_ex_a"
        ),
        ("advapi32.dll", "RegCreateKeyExW") => glue!(
            "advapi32!RegCreateKeyExW",
            Feature::Registry,
            "UTF-16 CFPreferences plist key create",
            "rt_api_reg_create_key_ex_w"
        ),
        ("advapi32.dll", "RegOpenKeyExA") => glue!(
            "advapi32!RegOpenKeyExA",
            Feature::Registry,
            "CFPreferences plist key open",
            "rt_api_reg_open_key_ex_a"
        ),
        ("advapi32.dll", "RegOpenKeyExW") => glue!(
            "advapi32!RegOpenKeyExW",
            Feature::Registry,
            "UTF-16 CFPreferences plist key open",
            "rt_api_reg_open_key_ex_w"
        ),
        ("advapi32.dll", "RegQueryValueExA") => glue!(
            "advapi32!RegQueryValueExA",
            Feature::Registry,
            "CFPreferencesCopyAppValue",
            "rt_api_reg_query_value_ex_a"
        ),
        ("advapi32.dll", "RegQueryValueExW") => glue!(
            "advapi32!RegQueryValueExW",
            Feature::Registry,
            "UTF-16 CFPreferencesCopyAppValue",
            "rt_api_reg_query_value_ex_w"
        ),
        ("advapi32.dll", "RegSetValueExA") => glue!(
            "advapi32!RegSetValueExA",
            Feature::Registry,
            "CFPreferencesSetAppValue + Synchronize",
            "rt_api_reg_set_value_ex_a"
        ),
        ("advapi32.dll", "RegSetValueExW") => glue!(
            "advapi32!RegSetValueExW",
            Feature::Registry,
            "UTF-16 CFPreferencesSetAppValue + Synchronize",
            "rt_api_reg_set_value_ex_w"
        ),
        ("advapi32.dll", "RegDeleteValueA") => glue!(
            "advapi32!RegDeleteValueA",
            Feature::Registry,
            "CFPreferencesSetAppValue(NULL)",
            "rt_api_reg_delete_value_a"
        ),
        ("advapi32.dll", "RegDeleteValueW") => glue!(
            "advapi32!RegDeleteValueW",
            Feature::Registry,
            "UTF-16 CFPreferencesSetAppValue(NULL)",
            "rt_api_reg_delete_value_w"
        ),
        ("advapi32.dll", "RegDeleteKeyA") => glue!(
            "advapi32!RegDeleteKeyA",
            Feature::Registry,
            "CFPreferences remove key",
            "rt_api_reg_delete_key_a"
        ),
        ("advapi32.dll", "RegDeleteKeyW") => glue!(
            "advapi32!RegDeleteKeyW",
            Feature::Registry,
            "UTF-16 CFPreferences remove key",
            "rt_api_reg_delete_key_w"
        ),
        ("advapi32.dll", "RegCloseKey") => glue!(
            "advapi32!RegCloseKey",
            Feature::Registry,
            "release registry key handle",
            "rt_api_reg_close_key"
        ),

        // --- C Runtime (direct libc lowering) ---
        ("crt", "malloc") => direct!("crt!malloc", "malloc(n)", "rt_api_crt_malloc"),
        ("crt", "calloc") => direct!("crt!calloc", "calloc(nmemb, size)", "rt_api_crt_calloc"),
        ("crt", "realloc") => direct!("crt!realloc", "realloc(ptr, size)", "rt_api_crt_realloc"),
        ("crt", "free") => direct!("crt!free", "free(ptr)", "rt_api_crt_free"),
        ("crt", "memcpy") => direct!("crt!memcpy", "memcpy(dst, src, n)", "rt_api_crt_memcpy"),
        ("crt", "memmove") => direct!("crt!memmove", "memmove(dst, src, n)", "rt_api_crt_memmove"),
        ("crt", "memset") => direct!("crt!memset", "memset(dst, c, n)", "rt_api_crt_memset"),
        ("crt", "memcmp") => direct!("crt!memcmp", "memcmp(a, b, n)", "rt_api_crt_memcmp"),
        ("crt", "strlen") => direct!("crt!strlen", "strlen(s)", "rt_api_crt_strlen"),
        ("crt", "strcmp") => direct!("crt!strcmp", "strcmp(a, b)", "rt_api_crt_strcmp"),
        ("crt", "strncmp") => direct!("crt!strncmp", "strncmp(a, b, n)", "rt_api_crt_strncmp"),
        ("crt", "strcpy") => direct!("crt!strcpy", "strcpy(dst, src)", "rt_api_crt_strcpy"),
        ("crt", "puts") => direct!("crt!puts", "puts(s)", "rt_api_crt_puts"),
        ("crt", "putchar") => direct!("crt!putchar", "putchar(c)", "rt_api_crt_putchar"),
        ("crt", "atoi") => direct!("crt!atoi", "atoi(s)", "rt_api_crt_atoi"),
        ("crt", "exit") => direct!("crt!exit", "exit(code)", "rt_api_crt_exit"),
        ("crt", "_exit") => direct!("crt!_exit", "_exit(code)", "rt_api_exit_process"),
        ("crt", "abort") => direct!("crt!abort", "abort()", "rt_api_crt_abort"),
        ("crt", other) => crt_catalog::lookup_crt(dll_lower, other),
        ("msvcp60.dll", other) => crt_catalog::lookup_msvcp60(other),
        // ntdll exports the C language handler too, and kernel32 forwards to it; older MinGW
        // import libraries bind it there instead of to the C runtime.
        ("kernel32.dll" | "ntdll.dll", "__C_specific_handler") => {
            crt_catalog::lookup_crt("vcruntime140.dll", name)
        }

        _ => None,
    }
}

pub fn audit_pe(pe: &PeFile) -> CompatibilityReport {
    audit_pe_graph(None, pe, &[])
}

pub fn audit_pe_with_dlls(pe: &PeFile, companion_dlls: &[(String, PeFile)]) -> CompatibilityReport {
    audit_pe_graph(None, pe, companion_dlls)
}

pub fn audit_pe_graph(
    main_exe_name: Option<&str>,
    pe: &PeFile,
    companion_dlls: &[(String, PeFile)],
) -> CompatibilityReport {
    let mut supported_details = Vec::new();
    let mut unsupported_imports = Vec::new();
    let mut required_features = BTreeSet::new();
    let mut warnings = pe.warnings.clone();
    let mut dll_names = Vec::with_capacity(companion_dlls.len());

    let mut dll_map: BTreeMap<String, &PeFile> = BTreeMap::new();
    if let Some(exe_name) = main_exe_name {
        dll_map.insert(exe_name.to_ascii_lowercase(), pe);
    }
    for (name, dll) in companion_dlls {
        let lower = name.to_ascii_lowercase();
        dll_names.push(name.clone());
        dll_map.insert(lower, dll);
        warnings.extend(dll.warnings.iter().cloned());
    }
    // Programs flush the instruction cache after writing machine code they then run, as JIT
    // compilers do. That code doesn't exist at conversion time; running it stops the app.
    let flushes_code = std::iter::once(pe)
        .chain(companion_dlls.iter().map(|(_, d)| d))
        .flat_map(|m| &m.imports)
        .any(|imp| {
            matches!(&imp.symbol, ImportSymbol::ByName(n)
                if n == "FlushInstructionCache" || n == "NtFlushInstructionCache")
        });
    if flushes_code {
        warnings.push(PackerWarning {
            kind: "runtime_code".to_string(),
            detail: "imports FlushInstructionCache, which programs call after writing machine code they run (a JIT compiler); code made at run time can't be translated, so the app stops if it calls into it"
                .to_string(),
        });
    }

    let mut audit_module_imports = |module_pe: &PeFile| {
        for imp in &module_pe.imports {
            let audited = audit_import_with_dlls(module_pe.architecture, imp, &dll_map, 0);
            if audited.supported {
                if let Some(feat) = audited.required_feature {
                    required_features.insert(feat);
                }
                // The C runtime starts children through the process glue, which also knows
                // when the program starts itself.
                if is_crt_dll(&imp.dll_lower) && crt_starts_processes(&audited.symbol) {
                    required_features.insert(Feature::Process);
                }
                supported_details.push(audited);
            } else {
                unsupported_imports.push(audited);
            }
        }
    };

    audit_module_imports(pe);
    for (_, dll) in companion_dlls {
        audit_module_imports(dll);
    }

    complete_features(&mut required_features);

    let entry_point_executable = pe.entry_point_rva != 0
        && pe
            .section_containing_rva(pe.entry_point_rva)
            .is_some_and(|s| s.executable && pe.rva_to_offset(pe.entry_point_rva).is_some());

    let any_dotnet = pe.is_dotnet || companion_dlls.iter().any(|(_, d)| d.is_dotnet);
    // The main executable is `None`, a companion DLL its file name.
    let modules = || {
        std::iter::once((None, pe)).chain(
            companion_dlls
                .iter()
                .map(|(name, d)| (Some(name.as_str()), d)),
        )
    };
    let (packer, packed_module) = modules()
        .find_map(|(name, m)| {
            m.packer
                .map(|p| (Some(p.to_string()), name.map(str::to_string)))
        })
        .unwrap_or((None, None));
    let (is_go, go_module) = modules()
        .find(|(_, m)| m.is_go)
        .map_or((false, None), |(name, _)| (true, name.map(str::to_string)));
    let (go_without_table, go_without_table_module) = modules()
        .find(|(_, m)| m.is_go && m.go_funcs.is_empty())
        .map_or((false, None), |(name, _)| (true, name.map(str::to_string)));
    let any_relocs_stripped =
        pe.relocs_stripped || companion_dlls.iter().any(|(_, d)| d.relocs_stripped);
    let relocs_stripped_unsupported = companion_dlls.iter().any(|(_, d)| d.relocs_stripped)
        || (pe.relocs_stripped && pe.architecture == Architecture::Arm64)
        || (pe.relocs_stripped
            && pe.architecture == Architecture::X86
            && u64::from(x86_image_va(
                pe.image_base,
                combined_image_size(pe, companion_dlls),
            )) != pe.image_base);
    let any_tls = pe.has_tls || companion_dlls.iter().any(|(_, d)| d.has_tls);
    let any_delay = pe.has_delay_imports || companion_dlls.iter().any(|(_, d)| d.has_delay_imports);
    let total_imports = supported_details.len() + unsupported_imports.len();

    CompatibilityReport {
        architecture: pe.architecture,
        architecture_supported: matches!(
            pe.architecture,
            Architecture::X64 | Architecture::Arm64 | Architecture::X86
        ),
        subsystem: pe.subsystem,
        is_dll: pe.is_dll,
        is_dotnet: any_dotnet,
        packer,
        packed_module,
        is_go,
        go_module,
        go_without_table,
        go_without_table_module,
        relocs_stripped: any_relocs_stripped,
        relocs_stripped_unsupported,
        has_tls: any_tls,
        has_delay_imports: any_delay,
        entry_point_executable,
        entry_point_rva: pe.entry_point_rva,
        total_imports,
        supported_imports: supported_details.len(),
        unsupported_imports,
        supported_details,
        required_features,
        companion_dlls: dll_names,
        warnings,
    }
}

/// Alignment of each companion DLL inside the combined image.
pub const MODULE_ALIGN: u64 = 0x10000;

/// Size of the combined image: the exe at offset 0, then each DLL at the next 64 KiB boundary.
pub fn combined_image_size(pe: &PeFile, companion_dlls: &[(String, PeFile)]) -> u64 {
    let mut len = u64::from(pe.size_of_image);
    for (_, dll) in companion_dlls {
        len = len.div_ceil(MODULE_ALIGN) * MODULE_ALIGN + u64::from(dll.size_of_image);
    }
    len
}

/// The x86 guest address space (see `X86_HEADER_H` in rosettost-codegen): 2 GiB like a Win32
/// process, with the main thread's stack and the API sentinels at the top.
pub const X86_ARENA_SIZE: u64 = 0x8000_0000;
/// Lowest address the combined x86 image may start at (above the NULL guard and the TEB).
pub const X86_IMAGE_MIN_VA: u64 = 0x0002_0000;
/// Highest address the combined x86 image may end at, which leaves the heap at least 256 MiB.
pub const X86_IMAGE_MAX_END: u64 = 0x6EFE_0000;
/// Where the x86 image goes when its preferred base doesn't fit.
pub const X86_DEFAULT_IMAGE_VA: u32 = 0x0040_0000;

/// Guest address of the combined x86 image: the exe's preferred base when the whole image fits
/// there (as on Windows, so code without relocations still finds its absolute addresses), else
/// the default base, with relocations applied at startup.
pub fn x86_image_va(preferred_base: u64, combined_size: u64) -> u32 {
    let fits = preferred_base >= X86_IMAGE_MIN_VA
        && preferred_base.is_multiple_of(MODULE_ALIGN)
        && preferred_base
            .checked_add(combined_size)
            .is_some_and(|end| end <= X86_IMAGE_MAX_END);
    if fits {
        preferred_base as u32
    } else {
        X86_DEFAULT_IMAGE_VA
    }
}

fn find_export<'a>(
    dll: &'a PeFile,
    symbol: &ImportSymbol,
) -> Option<&'a rosettost_pe::ExportEntry> {
    match symbol {
        ImportSymbol::ByName(name) => dll
            .exports
            .iter()
            .find(|e| e.name.as_deref() == Some(name.as_str())),
        ImportSymbol::ByOrdinal(ord) => dll.exports.iter().find(|e| e.ordinal == u32::from(*ord)),
    }
}

fn parse_forwarder(fwd: &str) -> Option<(String, ImportSymbol)> {
    let (dll_part, sym_part) = fwd.split_once('.')?;
    let mut dll_lower = dll_part.to_ascii_lowercase();
    if !dll_lower.ends_with(".dll") {
        dll_lower.push_str(".dll");
    }
    let sym = if let Some(ord_str) = sym_part.strip_prefix('#') {
        ImportSymbol::ByOrdinal(ord_str.parse::<u16>().ok()?)
    } else {
        ImportSymbol::ByName(sym_part.to_string())
    };
    Some((dll_lower, sym))
}

// `CORE_API_NAMES`: the names the `match` in `lookup_api` lowers, listed by build.rs.
include!(concat!(env!("OUT_DIR"), "/core_api_names.rs"));

/// Every API name some catalog lowers, without the DLL (some names are in several DLLs). The
/// C runtime is left out.
pub fn api_names() -> Vec<&'static str> {
    let mut v: Vec<&'static str> = CORE_API_NAMES
        .iter()
        .filter(|(dll, _)| *dll != "crt")
        .map(|&(_, name)| name)
        .chain(sys_catalog::all_entries().into_iter().map(|(_, name)| name))
        .chain(seh_catalog::entry_names())
        .chain(gui_catalog::entry_names())
        .collect();
    v.sort_unstable();
    v.dedup();
    v
}

/// The lowering for an import in a guest of architecture `arch`. x86 guests get the x86
/// variant of the export when it differs (msvcrt's 32-bit `time_t` functions, x86-only exports)
/// and only lowerings that have an x86 adapter.
pub fn lookup_api_for_arch(
    arch: Architecture,
    dll_lower: &str,
    symbol: &ImportSymbol,
) -> Option<ApiSpec> {
    let spec = lookup_api(dll_lower, symbol);
    if arch != Architecture::X86 {
        return spec;
    }
    let name = match symbol {
        ImportSymbol::ByName(n) => Some(n.as_str()),
        ImportSymbol::ByOrdinal(_) => None,
    };
    x86_abi::lookup_x86_api(spec, dll_lower, name)
}

fn audit_import_with_dlls(
    arch: Architecture,
    imp: &ImportEntry,
    dll_map: &BTreeMap<String, &PeFile>,
    depth: usize,
) -> AuditedImport {
    if let Some(spec) = lookup_api_for_arch(arch, &imp.dll_lower, &imp.symbol) {
        return AuditedImport {
            dll: imp.dll_name.clone(),
            symbol: imp.symbol.display(),
            iat_rva: imp.iat_rva,
            supported: true,
            lowering: Some(spec.kind),
            macos_equivalent: Some(spec.macos_equivalent.to_string()),
            required_feature: spec.feature,
        };
    }

    // A lowered API this architecture can't call yet stays unresolved even when a companion
    // DLL exports it, as in the lifter's resolver.
    if depth < 8
        && lookup_api(&imp.dll_lower, &imp.symbol).is_none()
        && let Some(dll) = dll_map.get(&imp.dll_lower)
        && let Some(exp) = find_export(dll, &imp.symbol)
    {
        if let Some(fwd) = &exp.forwarder {
            if let Some((fwd_dll, fwd_sym)) = parse_forwarder(fwd) {
                let fwd_imp = ImportEntry {
                    dll_name: fwd_dll.clone(),
                    dll_lower: fwd_dll,
                    symbol: fwd_sym,
                    iat_rva: imp.iat_rva,
                    delay_load: imp.delay_load,
                };
                let mut resolved = audit_import_with_dlls(arch, &fwd_imp, dll_map, depth + 1);
                resolved.dll = imp.dll_name.clone();
                resolved.symbol = imp.symbol.display();
                if let Some(eq) = resolved.macos_equivalent.as_mut() {
                    *eq = format!("forwarded to {fwd} ({eq})");
                }
                return resolved;
            }
        } else {
            return AuditedImport {
                dll: imp.dll_name.clone(),
                symbol: imp.symbol.display(),
                iat_rva: imp.iat_rva,
                supported: true,
                lowering: Some(LoweringKind::DirectInline),
                macos_equivalent: Some(format!(
                    "static link to {}!{}",
                    imp.dll_name,
                    imp.symbol.display()
                )),
                required_feature: None,
            };
        }
    }

    AuditedImport {
        dll: imp.dll_name.clone(),
        symbol: imp.symbol.display(),
        iat_rva: imp.iat_rva,
        supported: false,
        lowering: None,
        macos_equivalent: None,
        required_feature: None,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn crt_dlls_are_known_by_their_real_names() {
        for crt in [
            "msvcrt.dll",
            "msvcrtd.dll",
            "msvcrt20.dll",
            "msvcr71.dll",
            "msvcr90d.dll",
            "msvcr120.dll",
            "crtdll.dll",
            "ucrtbase.dll",
            "api-ms-win-crt-string-l1-1-0.dll",
            "vcruntime140.dll",
            "vcruntime140_1.dll",
            "vcruntime140d.dll",
        ] {
            assert!(is_crt_dll(crt), "{crt}");
        }
        for other in [
            "msvcr_helper.dll",
            "msvcr.dll",
            "msvcrtx.dll",
            "vcruntime_shim.dll",
            "vcruntime.dll",
        ] {
            assert!(!is_crt_dll(other), "{other}");
        }
        // The debug UCRT is not the UCRT: its imports must not reach the msvcrt-style entries
        // (two-argument wcstok) that the catalog picks for non-UCRT names.
        assert!(!is_crt_dll("ucrtbased.dll"));
        assert!(lookup_api("ucrtbased.dll", &ImportSymbol::ByName("wcstok".into())).is_none());
        // A companion named like a CRT no longer takes the host's strlen.
        let strlen = ImportSymbol::ByName("strlen".into());
        assert!(lookup_api("msvcr_helper.dll", &strlen).is_none());
        assert!(lookup_api("msvcr100.dll", &strlen).is_some());
    }

    #[test]
    fn the_names_build_rs_lists_are_the_ones_lookup_api_lowers() {
        // build.rs reads the patterns of the match; each must resolve, and the list must be
        // complete enough to include the arms on several lines and with alternatives.
        assert!(CORE_API_NAMES.len() > 150, "{}", CORE_API_NAMES.len());
        for &(dll, name) in CORE_API_NAMES {
            assert!(
                lookup_api(dll, &ImportSymbol::ByName(name.to_string())).is_some(),
                "{dll}!{name}"
            );
        }
        for name in [
            "CreateFileW",
            "DecodePointer",
            "GetTempPath2W",
            "__C_specific_handler",
        ] {
            assert!(
                CORE_API_NAMES.iter().any(|&(_, n)| n == name),
                "{name} is missing"
            );
        }
        let all = api_names();
        for name in [
            "RtlGetVersion",
            "WSAStartup",
            "socket",
            "MessageBoxW",
            "RaiseException",
        ] {
            assert!(all.contains(&name), "{name} is missing");
        }
    }

    #[test]
    fn resolves_direct_and_glue_apis() {
        let sleep = lookup_api("kernel32.dll", &ImportSymbol::ByName("Sleep".into())).unwrap();
        assert_eq!(sleep.kind, LoweringKind::DirectInline);
        assert_eq!(sleep.feature, None);

        let write_file = lookup_api(
            "KERNEL32.DLL".to_ascii_lowercase().as_str(),
            &ImportSymbol::ByName("WriteFile".into()),
        )
        .unwrap();
        assert_eq!(write_file.kind, LoweringKind::MinimalGlue);
        assert_eq!(write_file.feature, Some(Feature::FileIo));

        let msgbox = lookup_api("user32.dll", &ImportSymbol::ByName("MessageBoxW".into())).unwrap();
        assert_eq!(msgbox.feature, Some(Feature::GuiAlerts));

        let crt_malloc = lookup_api(
            "api-ms-win-crt-heap-l1-1-0.dll",
            &ImportSymbol::ByName("malloc".into()),
        )
        .unwrap();
        assert_eq!(crt_malloc.lowering_symbol, "rt_api_crt_malloc");
    }
}
