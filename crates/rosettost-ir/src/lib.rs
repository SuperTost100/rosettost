use rosettost_pe::{
    Architecture, ImportEntry, ImportSymbol, PackerWarning, PeFile, Relocation, Subsystem,
    TlsDirectory,
};
use serde::Serialize;
use std::collections::{BTreeMap, BTreeSet};

mod crt_catalog;
pub use crt_catalog::{CRT_DATA_PREFIX, CRT_SETJMP_SYMBOL, crt_entries};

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
    /// The Windows C runtime (msvcrt, UCRT, vcruntime): stdio, startup, strings, printf.
    Crt,
}

impl Feature {
    pub fn macos_frameworks(self) -> &'static [&'static str] {
        match self {
            Feature::GuiAlerts => &["CoreFoundation"],
            Feature::GuiWindowing => &["CoreFoundation", "CoreGraphics", "AppKit"],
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
    pub relocs_stripped: bool,
    /// A module without relocations can't be placed at its preferred base: only an x86 main
    /// executable whose whole combined image fits at its preferred base is supported.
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
    /// Statements forming the body of `void fn_<rva>(CpuState *c)`.
    pub body_statements: Vec<String>,
    /// Internal instruction RVAs that may be targeted by branches or local switch tables.
    pub label_rvas: Vec<u32>,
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
    pub functions: Vec<LiftedFunction>,
    /// Maps each combined PE IAT slot RVA to its resolved native API lowering (or stub).
    pub iat_lowerings: BTreeMap<u32, ResolvedImport>,
    /// Maps each combined PE IAT slot RVA to a target combined RVA inside a statically linked companion DLL.
    pub iat_patches: BTreeMap<u32, u32>,
    pub required_features: BTreeSet<Feature>,
    pub report: CompatibilityReport,
}

#[derive(Debug, Clone)]
pub struct ResolvedImport {
    pub dll: String,
    pub symbol: String,
    pub lowering_symbol: String,
    pub is_stub: bool,
    pub macos_equivalent: String,
}

fn normalize_dll(dll_lower: &str) -> &str {
    if dll_lower.starts_with("api-ms-win-crt-")
        || dll_lower == "ucrtbase.dll"
        || dll_lower == "msvcrt.dll"
        || dll_lower == "crtdll.dll"
        || (dll_lower.starts_with("msvcr") && dll_lower.ends_with(".dll"))
        || dll_lower.starts_with("vcruntime")
    {
        "crt"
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

pub fn lookup_api(dll_lower: &str, symbol: &ImportSymbol) -> Option<ApiSpec> {
    let ImportSymbol::ByName(name) = symbol else {
        return None;
    };
    let dll = normalize_dll(dll_lower);

    match (dll, name.as_str()) {
        // --- Direct inline kernel32 / process / time / SEH / pointers ---
        ("kernel32.dll", "ExitProcess") => {
            direct!(
                "kernel32!ExitProcess",
                "fflush(NULL); _exit(code)",
                "rt_api_exit_process"
            )
        }
        ("kernel32.dll", "TerminateProcess") => direct!(
            "kernel32!TerminateProcess",
            "_exit(code) for self handle",
            "rt_api_terminate_process"
        ),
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
        ("kernel32.dll", "SetUnhandledExceptionFilter") => direct!(
            "kernel32!SetUnhandledExceptionFilter",
            "return previous filter (NULL)",
            "rt_api_return_zero"
        ),
        ("kernel32.dll", "UnhandledExceptionFilter") => direct!(
            "kernel32!UnhandledExceptionFilter",
            "return EXCEPTION_CONTINUE_SEARCH",
            "rt_api_return_zero"
        ),
        (
            "kernel32.dll",
            "RtlCaptureContext" | "RtlVirtualUnwind" | "RtlUnwind" | "RtlUnwindEx",
        ) => direct!(
            "kernel32!RtlUnwind",
            "no-op SEH unwind stub",
            "rt_api_return_zero"
        ),
        ("kernel32.dll", "RtlLookupFunctionEntry" | "RtlPcToFileHeader") => direct!(
            "kernel32!RtlLookupFunctionEntry",
            "return NULL",
            "rt_api_return_zero"
        ),
        ("kernel32.dll", "RaiseException") => direct!(
            "kernel32!RaiseException",
            "trap on unhandled guest exception",
            "rt_api_raise_exception"
        ),
        ("kernel32.dll", "DebugBreak") => {
            direct!("kernel32!DebugBreak", "no-op", "rt_api_return_zero")
        }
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
        ("kernel32.dll", "GetConsoleOutputCP") => direct!(
            "kernel32!GetConsoleOutputCP",
            "CP_UTF8 (65001)",
            "rt_api_get_utf8_cp"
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
        ("kernel32.dll", "DuplicateHandle") => glue!(
            "kernel32!DuplicateHandle",
            Feature::FileIo,
            "dup(fd)",
            "rt_api_duplicate_handle"
        ),
        ("kernel32.dll", "CreatePipe") => glue!(
            "kernel32!CreatePipe",
            Feature::FileIo,
            "pipe()",
            "rt_api_create_pipe"
        ),
        ("kernel32.dll", "PeekNamedPipe") => glue!(
            "kernel32!PeekNamedPipe",
            Feature::FileIo,
            "ioctl FIONREAD",
            "rt_api_peek_named_pipe"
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
        ("kernel32.dll", "GetFileAttributesW") => glue!(
            "kernel32!GetFileAttributesW",
            Feature::FileIo,
            "stat -> FILE_ATTRIBUTE_*",
            "rt_api_get_file_attributes_w"
        ),
        ("kernel32.dll", "GetFileAttributesExW") => glue!(
            "kernel32!GetFileAttributesExW",
            Feature::FileIo,
            "stat -> WIN32_FILE_ATTRIBUTE_DATA",
            "rt_api_get_file_attributes_ex_w"
        ),
        ("kernel32.dll", "SetFileAttributesW") => glue!(
            "kernel32!SetFileAttributesW",
            Feature::FileIo,
            "chmod/return 1",
            "rt_api_return_one"
        ),
        ("kernel32.dll", "GetFileInformationByHandle") => glue!(
            "kernel32!GetFileInformationByHandle",
            Feature::FileIo,
            "fstat -> BY_HANDLE_FILE_INFORMATION",
            "rt_api_get_file_info_by_handle"
        ),
        ("kernel32.dll", "GetFullPathNameW") => glue!(
            "kernel32!GetFullPathNameW",
            Feature::FileIo,
            "normalized C:\\ path UTF-16",
            "rt_api_get_full_path_name_w"
        ),
        ("kernel32.dll", "GetTempPathW") => glue!(
            "kernel32!GetTempPathW",
            Feature::FileIo,
            "host $TMPDIR as C:\\..., UTF-16",
            "rt_api_get_temp_path_w"
        ),
        ("kernel32.dll", "GetDriveTypeW") => direct!(
            "kernel32!GetDriveTypeW",
            "DRIVE_FIXED (3)",
            "rt_api_get_drive_type"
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
        ("kernel32.dll", "GetOverlappedResult") => glue!(
            "kernel32!GetOverlappedResult",
            Feature::FileIo,
            "synchronous I/O result",
            "rt_api_return_one"
        ),
        ("kernel32.dll", "FindFirstFileW") => glue!(
            "kernel32!FindFirstFileW",
            Feature::FileIo,
            "opendir/readdir glob",
            "rt_api_find_first_file_w"
        ),
        ("kernel32.dll", "FindFirstFileExW") => glue!(
            "kernel32!FindFirstFileExW",
            Feature::FileIo,
            "opendir/readdir glob",
            "rt_api_find_first_file_ex_w"
        ),
        ("kernel32.dll", "FindNextFileW") => glue!(
            "kernel32!FindNextFileW",
            Feature::FileIo,
            "readdir next match",
            "rt_api_find_next_file_w"
        ),
        ("kernel32.dll", "FindClose") => glue!(
            "kernel32!FindClose",
            Feature::FileIo,
            "closedir",
            "rt_api_find_close"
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
        ("kernel32.dll", "LocalFree") => glue!(
            "kernel32!LocalFree",
            Feature::Heap,
            "free(ptr); return NULL",
            "rt_api_local_free"
        ),
        ("kernel32.dll", "VirtualAlloc") => glue!(
            "kernel32!VirtualAlloc",
            Feature::Heap,
            "mmap(MAP_ANON | MAP_PRIVATE)",
            "rt_api_virtual_alloc"
        ),
        ("kernel32.dll", "VirtualFree") => glue!(
            "kernel32!VirtualFree",
            Feature::Heap,
            "munmap",
            "rt_api_virtual_free"
        ),
        ("kernel32.dll", "VirtualProtect") => direct!(
            "kernel32!VirtualProtect",
            "mprotect / no-op on translated code",
            "rt_api_return_one"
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
        ("kernel32.dll", "GetEnvironmentVariableA") => glue!(
            "kernel32!GetEnvironmentVariableA",
            Feature::ProcessEnv,
            "getenv(name)",
            "rt_api_get_environment_variable_a"
        ),
        ("kernel32.dll", "SetEnvironmentVariableW") => glue!(
            "kernel32!SetEnvironmentVariableW",
            Feature::ProcessEnv,
            "setenv/unsetenv",
            "rt_api_set_environment_variable_w"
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
        ("kernel32.dll", "CreateProcessW") => glue!(
            "kernel32!CreateProcessW",
            Feature::ProcessEnv,
            "posix_spawn / unsupported error",
            "rt_api_create_process_w"
        ),
        ("kernel32.dll", "GetExitCodeProcess") => glue!(
            "kernel32!GetExitCodeProcess",
            Feature::ProcessEnv,
            "process exit status",
            "rt_api_get_exit_code_process"
        ),
        ("kernel32.dll", "FormatMessageW") => glue!(
            "kernel32!FormatMessageW",
            Feature::Locale,
            "strerror -> UTF-16",
            "rt_api_format_message_w"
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
        ("kernel32.dll", "ResumeThread") => glue!(
            "kernel32!ResumeThread",
            Feature::Threading,
            "return 0",
            "rt_api_return_zero"
        ),
        ("kernel32.dll", "FreeLibraryAndExitThread") => glue!(
            "kernel32!FreeLibraryAndExitThread",
            Feature::Threading,
            "pthread_exit",
            "rt_api_exit_thread"
        ),
        ("kernel32.dll", "WaitForSingleObject" | "WaitForSingleObjectEx") => glue!(
            "kernel32!WaitForSingleObject",
            Feature::Threading,
            "pthread_join / WAIT_OBJECT_0",
            "rt_api_wait_for_single_object"
        ),

        // --- Locale & Codepages ---
        ("kernel32.dll", "MultiByteToWideChar") => glue!(
            "kernel32!MultiByteToWideChar",
            Feature::Locale,
            "UTF-8/Latin1 -> UTF-16LE",
            "rt_api_mb_to_wc"
        ),
        ("kernel32.dll", "WideCharToMultiByte") => glue!(
            "kernel32!WideCharToMultiByte",
            Feature::Locale,
            "UTF-16LE -> UTF-8",
            "rt_api_wc_to_mb"
        ),
        ("kernel32.dll", "GetACP" | "GetOEMCP") => {
            direct!("kernel32!GetACP", "CP_UTF8 (65001)", "rt_api_get_utf8_cp")
        }
        ("kernel32.dll", "IsValidCodePage") => {
            direct!("kernel32!IsValidCodePage", "return 1", "rt_api_return_one")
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
        ("kernel32.dll", "GetLocaleInfoW") => glue!(
            "kernel32!GetLocaleInfoW",
            Feature::Locale,
            "POSIX C/en-US locale info",
            "rt_api_get_locale_info_w"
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
        ("kernel32.dll", "GetDateFormatW") => glue!(
            "kernel32!GetDateFormatW",
            Feature::Locale,
            "strftime date UTF-16",
            "rt_api_get_date_format_w"
        ),
        ("kernel32.dll", "GetTimeFormatW") => glue!(
            "kernel32!GetTimeFormatW",
            Feature::Locale,
            "strftime time UTF-16",
            "rt_api_get_time_format_w"
        ),

        // --- Dynamic loader (`LoadLibrary` / `GetProcAddress`) ---
        ("kernel32.dll", "LoadLibraryA") => glue!(
            "kernel32!LoadLibraryA",
            Feature::DynamicLoader,
            "builtin kernel32 handle or NULL",
            "rt_api_load_library_a"
        ),
        ("kernel32.dll", "LoadLibraryW" | "LoadLibraryExW") => glue!(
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

        // --- Win32 GUI Windowing & Controls (user32 -> AppKit NSWindow/NSView/NSControl/NSMenu) ---
        ("user32.dll", "RegisterClassExA") => glue!(
            "user32!RegisterClassExA",
            Feature::GuiWindowing,
            "register AppKit window class",
            "rt_api_register_class_ex_a"
        ),
        ("user32.dll", "RegisterClassExW") => glue!(
            "user32!RegisterClassExW",
            Feature::GuiWindowing,
            "register AppKit window class (UTF-16)",
            "rt_api_register_class_ex_w"
        ),
        ("user32.dll", "RegisterClassA") => glue!(
            "user32!RegisterClassA",
            Feature::GuiWindowing,
            "register AppKit window class",
            "rt_api_register_class_a"
        ),
        ("user32.dll", "RegisterClassW") => glue!(
            "user32!RegisterClassW",
            Feature::GuiWindowing,
            "register AppKit window class (UTF-16)",
            "rt_api_register_class_w"
        ),
        ("user32.dll", "CreateWindowExA") => glue!(
            "user32!CreateWindowExA",
            Feature::GuiWindowing,
            "NSWindow / NSButton / NSTextField",
            "rt_api_create_window_ex_a"
        ),
        ("user32.dll", "CreateWindowExW") => glue!(
            "user32!CreateWindowExW",
            Feature::GuiWindowing,
            "NSWindow / NSButton / NSTextField (UTF-16)",
            "rt_api_create_window_ex_w"
        ),
        ("user32.dll", "ShowWindow") => glue!(
            "user32!ShowWindow",
            Feature::GuiWindowing,
            "[NSWindow makeKeyAndOrderFront:]",
            "rt_api_show_window"
        ),
        ("user32.dll", "UpdateWindow") => glue!(
            "user32!UpdateWindow",
            Feature::GuiWindowing,
            "[NSView displayIfNeeded]",
            "rt_api_update_window"
        ),
        ("user32.dll", "DestroyWindow") => glue!(
            "user32!DestroyWindow",
            Feature::GuiWindowing,
            "[NSWindow close] + WM_DESTROY",
            "rt_api_destroy_window"
        ),
        ("user32.dll", "GetMessageA" | "GetMessageW") => glue!(
            "user32!GetMessage",
            Feature::GuiWindowing,
            "[NSApp nextEventMatchingMask:]",
            "rt_api_get_message"
        ),
        ("user32.dll", "PeekMessageA" | "PeekMessageW") => glue!(
            "user32!PeekMessage",
            Feature::GuiWindowing,
            "non-blocking NSApp event pump",
            "rt_api_peek_message"
        ),
        ("user32.dll", "TranslateMessage") => glue!(
            "user32!TranslateMessage",
            Feature::GuiWindowing,
            "keyboard event translation",
            "rt_api_translate_message"
        ),
        ("user32.dll", "DispatchMessageA" | "DispatchMessageW") => glue!(
            "user32!DispatchMessage",
            Feature::GuiWindowing,
            "dispatch to WndProc",
            "rt_api_dispatch_message"
        ),
        ("user32.dll", "DefWindowProcA" | "DefWindowProcW") => glue!(
            "user32!DefWindowProc",
            Feature::GuiWindowing,
            "default window message handler",
            "rt_api_def_window_proc"
        ),
        ("user32.dll", "SendMessageA") => glue!(
            "user32!SendMessageA",
            Feature::GuiWindowing,
            "synchronous WndProc / control message",
            "rt_api_send_message_a"
        ),
        ("user32.dll", "SendMessageW") => glue!(
            "user32!SendMessageW",
            Feature::GuiWindowing,
            "synchronous WndProc / control message (UTF-16)",
            "rt_api_send_message_w"
        ),
        ("user32.dll", "PostMessageA" | "PostMessageW") => glue!(
            "user32!PostMessage",
            Feature::GuiWindowing,
            "enqueue window message",
            "rt_api_post_message"
        ),
        ("user32.dll", "PostQuitMessage") => glue!(
            "user32!PostQuitMessage",
            Feature::GuiWindowing,
            "enqueue WM_QUIT",
            "rt_api_post_quit_message"
        ),
        ("user32.dll", "SetWindowTextA") => glue!(
            "user32!SetWindowTextA",
            Feature::GuiWindowing,
            "[NSWindow setTitle:] / [NSControl setStringValue:]",
            "rt_api_set_window_text_a"
        ),
        ("user32.dll", "SetWindowTextW") => glue!(
            "user32!SetWindowTextW",
            Feature::GuiWindowing,
            "UTF-16 [NSWindow setTitle:] / [NSControl setStringValue:]",
            "rt_api_set_window_text_w"
        ),
        ("user32.dll", "GetWindowTextA") => glue!(
            "user32!GetWindowTextA",
            Feature::GuiWindowing,
            "[NSWindow title] / [NSControl stringValue]",
            "rt_api_get_window_text_a"
        ),
        ("user32.dll", "GetWindowTextW") => glue!(
            "user32!GetWindowTextW",
            Feature::GuiWindowing,
            "UTF-16 [NSWindow title] / [NSControl stringValue]",
            "rt_api_get_window_text_w"
        ),
        ("user32.dll", "GetWindowTextLengthA") => glue!(
            "user32!GetWindowTextLengthA",
            Feature::GuiWindowing,
            "window text length",
            "rt_api_get_window_text_len_a"
        ),
        ("user32.dll", "GetWindowTextLengthW") => glue!(
            "user32!GetWindowTextLengthW",
            Feature::GuiWindowing,
            "UTF-16 window text length",
            "rt_api_get_window_text_len_w"
        ),
        ("user32.dll", "GetClientRect") => glue!(
            "user32!GetClientRect",
            Feature::GuiWindowing,
            "[NSView bounds]",
            "rt_api_get_client_rect"
        ),
        ("user32.dll", "GetWindowRect") => glue!(
            "user32!GetWindowRect",
            Feature::GuiWindowing,
            "[NSWindow frame]",
            "rt_api_get_window_rect"
        ),
        ("user32.dll", "MoveWindow") => glue!(
            "user32!MoveWindow",
            Feature::GuiWindowing,
            "[NSView setFrame:]",
            "rt_api_move_window"
        ),
        ("user32.dll", "InvalidateRect") => glue!(
            "user32!InvalidateRect",
            Feature::GuiWindowing,
            "[NSView setNeedsDisplay:YES]",
            "rt_api_invalidate_rect"
        ),
        ("user32.dll", "GetDlgItem") => glue!(
            "user32!GetDlgItem",
            Feature::GuiWindowing,
            "lookup child control by id",
            "rt_api_get_dlg_item"
        ),
        ("user32.dll", "EnableWindow") => glue!(
            "user32!EnableWindow",
            Feature::GuiWindowing,
            "[NSControl setEnabled:]",
            "rt_api_enable_window"
        ),
        ("user32.dll", "SetFocus") => glue!(
            "user32!SetFocus",
            Feature::GuiWindowing,
            "[NSWindow makeFirstResponder:]",
            "rt_api_set_focus"
        ),
        ("user32.dll", "BeginPaint") => glue!(
            "user32!BeginPaint",
            Feature::GuiWindowing,
            "bind CoreGraphics CGContext",
            "rt_api_begin_paint"
        ),
        ("user32.dll", "EndPaint") => glue!(
            "user32!EndPaint",
            Feature::GuiWindowing,
            "release CoreGraphics CGContext",
            "rt_api_end_paint"
        ),
        ("user32.dll", "FillRect") => glue!(
            "user32!FillRect",
            Feature::GuiWindowing,
            "CGContextFillRect",
            "rt_api_fill_rect"
        ),
        ("user32.dll", "DrawTextA") => glue!(
            "user32!DrawTextA",
            Feature::GuiWindowing,
            "NSString drawInRect:withAttributes:",
            "rt_api_draw_text_a"
        ),
        ("user32.dll", "DrawTextW") => glue!(
            "user32!DrawTextW",
            Feature::GuiWindowing,
            "UTF-16 NSString drawInRect:withAttributes:",
            "rt_api_draw_text_w"
        ),
        ("user32.dll", "CreateMenu") => glue!(
            "user32!CreateMenu",
            Feature::GuiWindowing,
            "NSMenu",
            "rt_api_create_menu"
        ),
        ("user32.dll", "CreatePopupMenu") => glue!(
            "user32!CreatePopupMenu",
            Feature::GuiWindowing,
            "NSMenu submenu",
            "rt_api_create_popup_menu"
        ),
        ("user32.dll", "AppendMenuA") => glue!(
            "user32!AppendMenuA",
            Feature::GuiWindowing,
            "[NSMenu addItem:]",
            "rt_api_append_menu_a"
        ),
        ("user32.dll", "AppendMenuW") => glue!(
            "user32!AppendMenuW",
            Feature::GuiWindowing,
            "UTF-16 [NSMenu addItem:]",
            "rt_api_append_menu_w"
        ),
        ("user32.dll", "SetMenu") => glue!(
            "user32!SetMenu",
            Feature::GuiWindowing,
            "[NSApp setMainMenu:]",
            "rt_api_set_menu"
        ),
        ("user32.dll", "LoadCursorA" | "LoadCursorW" | "LoadIconA" | "LoadIconW") => glue!(
            "user32!LoadCursorIcon",
            Feature::GuiWindowing,
            "NSCursor / NSImage default handle",
            "rt_api_return_one"
        ),
        ("user32.dll", "SetTimer") => glue!(
            "user32!SetTimer",
            Feature::GuiWindowing,
            "NSTimer / monotonic timer",
            "rt_api_set_timer"
        ),
        ("user32.dll", "KillTimer") => glue!(
            "user32!KillTimer",
            Feature::GuiWindowing,
            "cancel timer",
            "rt_api_kill_timer"
        ),

        // --- GDI Drawing (gdi32 -> CoreGraphics) ---
        ("gdi32.dll", "GetStockObject") => glue!(
            "gdi32!GetStockObject",
            Feature::GuiWindowing,
            "stock CoreGraphics brush/pen",
            "rt_api_get_stock_object"
        ),
        ("gdi32.dll", "CreateSolidBrush") => glue!(
            "gdi32!CreateSolidBrush",
            Feature::GuiWindowing,
            "CGColor solid brush",
            "rt_api_create_solid_brush"
        ),
        ("gdi32.dll", "CreatePen") => glue!(
            "gdi32!CreatePen",
            Feature::GuiWindowing,
            "CGContext stroke pen",
            "rt_api_create_pen"
        ),
        ("gdi32.dll", "SelectObject") => glue!(
            "gdi32!SelectObject",
            Feature::GuiWindowing,
            "select brush/pen on DC",
            "rt_api_select_object"
        ),
        ("gdi32.dll", "DeleteObject") => glue!(
            "gdi32!DeleteObject",
            Feature::GuiWindowing,
            "free GDI handle",
            "rt_api_delete_object"
        ),
        ("gdi32.dll", "SetTextColor") => glue!(
            "gdi32!SetTextColor",
            Feature::GuiWindowing,
            "set DC text RGB color",
            "rt_api_set_text_color"
        ),
        ("gdi32.dll", "SetBkColor") => glue!(
            "gdi32!SetBkColor",
            Feature::GuiWindowing,
            "set DC background RGB color",
            "rt_api_set_bk_color"
        ),
        ("gdi32.dll", "SetBkMode") => glue!(
            "gdi32!SetBkMode",
            Feature::GuiWindowing,
            "set DC background mode",
            "rt_api_set_bk_mode"
        ),
        ("gdi32.dll", "TextOutA") => glue!(
            "gdi32!TextOutA",
            Feature::GuiWindowing,
            "NSString drawAtPoint:withAttributes:",
            "rt_api_text_out_a"
        ),
        ("gdi32.dll", "TextOutW") => glue!(
            "gdi32!TextOutW",
            Feature::GuiWindowing,
            "UTF-16 NSString drawAtPoint:withAttributes:",
            "rt_api_text_out_w"
        ),
        ("gdi32.dll", "Rectangle") => glue!(
            "gdi32!Rectangle",
            Feature::GuiWindowing,
            "CGContextFillRect + CGContextStrokeRect",
            "rt_api_rectangle"
        ),
        ("gdi32.dll", "MoveToEx") => glue!(
            "gdi32!MoveToEx",
            Feature::GuiWindowing,
            "update DC cursor point",
            "rt_api_move_to_ex"
        ),
        ("gdi32.dll", "LineTo") => glue!(
            "gdi32!LineTo",
            Feature::GuiWindowing,
            "CGContextMoveToPoint + CGContextAddLineToPoint",
            "rt_api_line_to"
        ),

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

    let mut audit_module_imports = |module_pe: &PeFile| {
        for imp in &module_pe.imports {
            let audited = audit_import_with_dlls(module_pe.architecture, imp, &dll_map, 0);
            if audited.supported {
                if let Some(feat) = audited.required_feature {
                    required_features.insert(feat);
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

    // The CRT keeps its streams on host fds, maps paths and the command line like kernel32 and
    // starts _beginthread threads through the CreateThread glue.
    if required_features.contains(&Feature::Crt) {
        required_features.insert(Feature::FileIo);
        required_features.insert(Feature::ProcessEnv);
        required_features.insert(Feature::Threading);
    }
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

    let entry_point_executable = pe.entry_point_rva != 0
        && pe
            .section_containing_rva(pe.entry_point_rva)
            .is_some_and(|s| s.executable && pe.rva_to_offset(pe.entry_point_rva).is_some());

    let any_dotnet = pe.is_dotnet || companion_dlls.iter().any(|(_, d)| d.is_dotnet);
    let any_relocs_stripped =
        pe.relocs_stripped || companion_dlls.iter().any(|(_, d)| d.relocs_stripped);
    let relocs_stripped_unsupported = companion_dlls.iter().any(|(_, d)| d.relocs_stripped)
        || (pe.relocs_stripped
            && (pe.architecture != Architecture::X86
                || u64::from(x86_image_va(
                    pe.image_base,
                    combined_image_size(pe, companion_dlls),
                )) != pe.image_base));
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

/// Returns true when the given Win32/CRT lowering symbol has a verified 32-bit x86 calling-convention adapter.
pub fn is_x86_supported_lowering(sym: &str) -> bool {
    matches!(
        sym,
        "rt_api_exit_process"
            | "rt_api_terminate_process"
            | "rt_api_sleep"
            | "rt_api_get_tick_count"
            | "rt_api_get_tick_count64"
            | "rt_api_get_current_process_id"
            | "rt_api_get_current_thread_id"
            | "rt_api_get_current_process"
            | "rt_api_get_current_thread"
            | "rt_api_get_last_error"
            | "rt_api_set_last_error"
            | "rt_api_return_zero"
            | "rt_api_return_one"
            | "rt_api_get_utf8_cp"
            | "rt_api_get_default_lcid"
            | "rt_api_get_std_handle"
            | "rt_api_set_std_handle"
            | "rt_api_write_file"
            | "rt_api_read_file"
            | "rt_api_write_console_w"
            | "rt_api_read_console_w"
            | "rt_api_create_file_a"
            | "rt_api_create_file_w"
            | "rt_api_close_handle"
            | "rt_api_delete_file_a"
            | "rt_api_delete_file_w"
            | "rt_api_create_directory_a"
            | "rt_api_create_directory_w"
            | "rt_api_flush_file_buffers"
            | "rt_api_get_file_type"
            | "rt_api_get_file_attributes_w"
            | "rt_api_get_file_size"
            | "rt_api_set_file_pointer"
            | "rt_api_set_end_of_file"
            | "rt_api_output_debug_a"
            | "rt_api_output_debug_w"
            | "rt_api_query_performance_counter"
            | "rt_api_query_performance_frequency"
            | "rt_api_get_system_time_as_file_time"
            | "rt_api_get_system_time"
            | "rt_api_get_system_info"
            | "rt_api_get_startup_info_w"
            | "rt_api_get_process_heap"
            | "rt_api_heap_alloc"
            | "rt_api_heap_realloc"
            | "rt_api_heap_free"
            | "rt_api_heap_size"
            | "rt_api_virtual_alloc"
            | "rt_api_virtual_free"
            | "rt_api_get_command_line_a"
            | "rt_api_get_command_line_w"
            | "rt_api_get_environment_variable_a"
            | "rt_api_get_current_directory_a"
            | "rt_api_get_current_directory_w"
            | "rt_api_set_current_directory_a"
            | "rt_api_set_current_directory_w"
            | "rt_api_get_module_handle_a"
            | "rt_api_get_module_handle_w"
            | "rt_api_tls_alloc"
            | "rt_api_tls_free"
            | "rt_api_message_box_a"
            | "rt_api_message_box_w"
            | "rt_api_reg_create_key_ex_a"
            | "rt_api_reg_create_key_ex_w"
            | "rt_api_reg_open_key_ex_a"
            | "rt_api_reg_open_key_ex_w"
            | "rt_api_reg_query_value_ex_a"
            | "rt_api_reg_query_value_ex_w"
            | "rt_api_reg_set_value_ex_a"
            | "rt_api_reg_set_value_ex_w"
            | "rt_api_reg_delete_value_a"
            | "rt_api_reg_delete_value_w"
            | "rt_api_reg_delete_key_a"
            | "rt_api_reg_delete_key_w"
            | "rt_api_reg_close_key"
            | "rt_api_crt_malloc"
            | "rt_api_crt_calloc"
            | "rt_api_crt_realloc"
            | "rt_api_crt_free"
            | "rt_api_crt_memcpy"
            | "rt_api_crt_memmove"
            | "rt_api_crt_memset"
            | "rt_api_crt_memcmp"
            | "rt_api_crt_strlen"
            | "rt_api_crt_strcmp"
            | "rt_api_crt_strncmp"
            | "rt_api_crt_strcpy"
            | "rt_api_crt_puts"
            | "rt_api_crt_putchar"
            | "rt_api_crt_atoi"
            | "rt_api_crt_exit"
            | "rt_api_crt_abort"
    )
}

fn audit_import_with_dlls(
    arch: Architecture,
    imp: &ImportEntry,
    dll_map: &BTreeMap<String, &PeFile>,
    depth: usize,
) -> AuditedImport {
    if let Some(spec) = lookup_api(&imp.dll_lower, &imp.symbol)
        && (arch != Architecture::X86 || is_x86_supported_lowering(spec.lowering_symbol))
    {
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

    if depth < 8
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
