use rosettost_pe::{
    Architecture, ImportEntry, ImportSymbol, PackerWarning, PeFile, Relocation, Subsystem,
};
use serde::Serialize;
use std::collections::{BTreeMap, BTreeSet};

/// Minimal per-feature native macOS glue modules.
/// Only features actually imported by the input PE are compiled into the output `.app`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum Feature {
    StdIoHandles,
    FileIo,
    Heap,
    ProcessEnv,
    GuiAlerts,
    Registry,
    SyncPrimitives,
}

impl Feature {
    pub fn macos_frameworks(self) -> &'static [&'static str] {
        match self {
            Feature::GuiAlerts => &["CoreFoundation", "AppKit"],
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
    pub entry_point_rva: u32,
    pub total_imports: usize,
    pub supported_imports: usize,
    pub unsupported_imports: Vec<AuditedImport>,
    pub supported_details: Vec<AuditedImport>,
    pub required_features: BTreeSet<Feature>,
    pub warnings: Vec<PackerWarning>,
}

impl CompatibilityReport {
    pub fn is_clean(&self) -> bool {
        self.architecture_supported && !self.is_dotnet && self.unsupported_imports.is_empty()
    }
}

/// Architecture-independent representation of a lifted guest function ready for C/Obj-C codegen.
#[derive(Debug, Clone)]
pub struct LiftedFunction {
    pub rva: u32,
    pub name: String,
    /// Statements forming the body of `static void fn_<rva>(CpuState *c)`.
    pub body_statements: Vec<String>,
    /// Internal instruction RVAs that may be targeted by indirect jumps or branches.
    pub label_rvas: Vec<u32>,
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
    pub functions: Vec<LiftedFunction>,
    /// Maps each PE IAT slot RVA to its resolved lowering symbol (or stub symbol when `--allow-stubs`).
    pub iat_lowerings: BTreeMap<u32, ResolvedImport>,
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
        || dll_lower.starts_with("vcruntime")
    {
        "crt"
    } else if dll_lower.starts_with("api-ms-win-core-") || dll_lower == "kernelbase.dll" {
        "kernel32.dll"
    } else {
        dll_lower
    }
}

pub fn lookup_api(dll_lower: &str, symbol: &ImportSymbol) -> Option<ApiSpec> {
    let ImportSymbol::ByName(name) = symbol else {
        return None;
    };
    let dll = normalize_dll(dll_lower);

    match (dll, name.as_str()) {
        // --- Direct inline kernel32 / process / time ---
        ("kernel32.dll", "ExitProcess") => Some(ApiSpec {
            canonical_id: "kernel32!ExitProcess",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "_exit(code)",
            lowering_symbol: "rt_api_exit_process",
        }),
        ("kernel32.dll", "TerminateProcess") => Some(ApiSpec {
            canonical_id: "kernel32!TerminateProcess",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "_exit(code)",
            lowering_symbol: "rt_api_terminate_process",
        }),
        ("kernel32.dll", "Sleep") => Some(ApiSpec {
            canonical_id: "kernel32!Sleep",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "usleep(ms * 1000)",
            lowering_symbol: "rt_api_sleep",
        }),
        ("kernel32.dll", "GetTickCount") => Some(ApiSpec {
            canonical_id: "kernel32!GetTickCount",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6",
            lowering_symbol: "rt_api_get_tick_count",
        }),
        ("kernel32.dll", "GetTickCount64") => Some(ApiSpec {
            canonical_id: "kernel32!GetTickCount64",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6",
            lowering_symbol: "rt_api_get_tick_count64",
        }),
        ("kernel32.dll", "GetCurrentProcessId") => Some(ApiSpec {
            canonical_id: "kernel32!GetCurrentProcessId",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "getpid()",
            lowering_symbol: "rt_api_get_current_process_id",
        }),
        ("kernel32.dll", "GetCurrentThreadId") => Some(ApiSpec {
            canonical_id: "kernel32!GetCurrentThreadId",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "pthread_threadid_np()",
            lowering_symbol: "rt_api_get_current_thread_id",
        }),
        ("kernel32.dll", "GetCurrentProcess") => Some(ApiSpec {
            canonical_id: "kernel32!GetCurrentProcess",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "pseudo-handle (-1)",
            lowering_symbol: "rt_api_get_current_process",
        }),
        ("kernel32.dll", "GetLastError") => Some(ApiSpec {
            canonical_id: "kernel32!GetLastError",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "thread-local last error",
            lowering_symbol: "rt_api_get_last_error",
        }),
        ("kernel32.dll", "SetLastError") => Some(ApiSpec {
            canonical_id: "kernel32!SetLastError",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "thread-local last error",
            lowering_symbol: "rt_api_set_last_error",
        }),
        ("kernel32.dll", "IsDebuggerPresent") => Some(ApiSpec {
            canonical_id: "kernel32!IsDebuggerPresent",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "return 0",
            lowering_symbol: "rt_api_return_zero",
        }),
        ("kernel32.dll", "IsProcessorFeaturePresent") => Some(ApiSpec {
            canonical_id: "kernel32!IsProcessorFeaturePresent",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "return 0",
            lowering_symbol: "rt_api_return_zero",
        }),
        ("kernel32.dll", "QueryPerformanceCounter") => Some(ApiSpec {
            canonical_id: "kernel32!QueryPerformanceCounter",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "clock_gettime_nsec_np(CLOCK_UPTIME_RAW)",
            lowering_symbol: "rt_api_query_performance_counter",
        }),
        ("kernel32.dll", "QueryPerformanceFrequency") => Some(ApiSpec {
            canonical_id: "kernel32!QueryPerformanceFrequency",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "1_000_000_000 Hz",
            lowering_symbol: "rt_api_query_performance_frequency",
        }),
        ("kernel32.dll", "GetSystemTimeAsFileTime") => Some(ApiSpec {
            canonical_id: "kernel32!GetSystemTimeAsFileTime",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "gettimeofday() -> 100ns FILETIME",
            lowering_symbol: "rt_api_get_system_time_as_file_time",
        }),

        // --- StdIO & File I/O ---
        ("kernel32.dll", "GetStdHandle") => Some(ApiSpec {
            canonical_id: "kernel32!GetStdHandle",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::StdIoHandles),
            macos_equivalent: "STDIN_FILENO / STDOUT_FILENO / STDERR_FILENO",
            lowering_symbol: "rt_api_get_std_handle",
        }),
        ("kernel32.dll", "WriteFile") => Some(ApiSpec {
            canonical_id: "kernel32!WriteFile",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::FileIo),
            macos_equivalent: "write(fd, buf, len)",
            lowering_symbol: "rt_api_write_file",
        }),
        ("kernel32.dll", "ReadFile") => Some(ApiSpec {
            canonical_id: "kernel32!ReadFile",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::FileIo),
            macos_equivalent: "read(fd, buf, len)",
            lowering_symbol: "rt_api_read_file",
        }),
        ("kernel32.dll", "WriteConsoleA") => Some(ApiSpec {
            canonical_id: "kernel32!WriteConsoleA",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::FileIo),
            macos_equivalent: "write(fd, buf, len)",
            lowering_symbol: "rt_api_write_file",
        }),
        ("kernel32.dll", "CreateFileA") => Some(ApiSpec {
            canonical_id: "kernel32!CreateFileA",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::FileIo),
            macos_equivalent: "open(mapped_macos_path, flags, 0644)",
            lowering_symbol: "rt_api_create_file_a",
        }),
        ("kernel32.dll", "CreateFileW") => Some(ApiSpec {
            canonical_id: "kernel32!CreateFileW",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::FileIo),
            macos_equivalent: "UTF-16->UTF-8 + open(mapped_macos_path, flags, 0644)",
            lowering_symbol: "rt_api_create_file_w",
        }),
        ("kernel32.dll", "CloseHandle") => Some(ApiSpec {
            canonical_id: "kernel32!CloseHandle",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::FileIo),
            macos_equivalent: "close(fd)",
            lowering_symbol: "rt_api_close_handle",
        }),
        ("kernel32.dll", "GetFileSize") => Some(ApiSpec {
            canonical_id: "kernel32!GetFileSize",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::FileIo),
            macos_equivalent: "fstat(fd).st_size",
            lowering_symbol: "rt_api_get_file_size",
        }),
        ("kernel32.dll", "GetFileSizeEx") => Some(ApiSpec {
            canonical_id: "kernel32!GetFileSizeEx",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::FileIo),
            macos_equivalent: "fstat(fd).st_size",
            lowering_symbol: "rt_api_get_file_size_ex",
        }),
        ("kernel32.dll", "SetFilePointer") => Some(ApiSpec {
            canonical_id: "kernel32!SetFilePointer",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::FileIo),
            macos_equivalent: "lseek(fd, offset, whence)",
            lowering_symbol: "rt_api_set_file_pointer",
        }),
        ("kernel32.dll", "DeleteFileA") => Some(ApiSpec {
            canonical_id: "kernel32!DeleteFileA",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::FileIo),
            macos_equivalent: "unlink(mapped_macos_path)",
            lowering_symbol: "rt_api_delete_file_a",
        }),
        ("kernel32.dll", "CreateDirectoryA") => Some(ApiSpec {
            canonical_id: "kernel32!CreateDirectoryA",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::FileIo),
            macos_equivalent: "mkdir(mapped_macos_path, 0755)",
            lowering_symbol: "rt_api_create_directory_a",
        }),
        ("kernel32.dll", "FlushFileBuffers") => Some(ApiSpec {
            canonical_id: "kernel32!FlushFileBuffers",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::FileIo),
            macos_equivalent: "fsync(fd)",
            lowering_symbol: "rt_api_flush_file_buffers",
        }),
        ("kernel32.dll", "GetFileType") => Some(ApiSpec {
            canonical_id: "kernel32!GetFileType",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::FileIo),
            macos_equivalent: "fstat(fd) -> FILE_TYPE_*",
            lowering_symbol: "rt_api_get_file_type",
        }),

        // --- Heap & Virtual Memory ---
        ("kernel32.dll", "GetProcessHeap") => Some(ApiSpec {
            canonical_id: "kernel32!GetProcessHeap",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::Heap),
            macos_equivalent: "process heap sentinel",
            lowering_symbol: "rt_api_get_process_heap",
        }),
        ("kernel32.dll", "HeapAlloc") => Some(ApiSpec {
            canonical_id: "kernel32!HeapAlloc",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::Heap),
            macos_equivalent: "malloc / calloc",
            lowering_symbol: "rt_api_heap_alloc",
        }),
        ("kernel32.dll", "HeapReAlloc") => Some(ApiSpec {
            canonical_id: "kernel32!HeapReAlloc",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::Heap),
            macos_equivalent: "realloc",
            lowering_symbol: "rt_api_heap_realloc",
        }),
        ("kernel32.dll", "HeapFree") => Some(ApiSpec {
            canonical_id: "kernel32!HeapFree",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::Heap),
            macos_equivalent: "free",
            lowering_symbol: "rt_api_heap_free",
        }),
        ("kernel32.dll", "VirtualAlloc") => Some(ApiSpec {
            canonical_id: "kernel32!VirtualAlloc",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::Heap),
            macos_equivalent: "mmap(MAP_ANON | MAP_PRIVATE)",
            lowering_symbol: "rt_api_virtual_alloc",
        }),
        ("kernel32.dll", "VirtualFree") => Some(ApiSpec {
            canonical_id: "kernel32!VirtualFree",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::Heap),
            macos_equivalent: "munmap",
            lowering_symbol: "rt_api_virtual_free",
        }),
        ("kernel32.dll", "VirtualProtect") => Some(ApiSpec {
            canonical_id: "kernel32!VirtualProtect",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "mprotect / no-op on translated code",
            lowering_symbol: "rt_api_return_one",
        }),

        // --- Process & Environment ---
        ("kernel32.dll", "GetCommandLineA") => Some(ApiSpec {
            canonical_id: "kernel32!GetCommandLineA",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::ProcessEnv),
            macos_equivalent: "joined argv string",
            lowering_symbol: "rt_api_get_command_line_a",
        }),
        ("kernel32.dll", "GetEnvironmentVariableA") => Some(ApiSpec {
            canonical_id: "kernel32!GetEnvironmentVariableA",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::ProcessEnv),
            macos_equivalent: "getenv(name)",
            lowering_symbol: "rt_api_get_environment_variable_a",
        }),
        ("kernel32.dll", "GetCurrentDirectoryA") => Some(ApiSpec {
            canonical_id: "kernel32!GetCurrentDirectoryA",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::ProcessEnv),
            macos_equivalent: "getcwd(buf, len)",
            lowering_symbol: "rt_api_get_current_directory_a",
        }),
        ("kernel32.dll", "SetCurrentDirectoryA") => Some(ApiSpec {
            canonical_id: "kernel32!SetCurrentDirectoryA",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::ProcessEnv),
            macos_equivalent: "chdir(mapped_path)",
            lowering_symbol: "rt_api_set_current_directory_a",
        }),
        ("kernel32.dll", "GetModuleHandleA" | "GetModuleHandleW") => Some(ApiSpec {
            canonical_id: "kernel32!GetModuleHandle",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::ProcessEnv),
            macos_equivalent: "g_image_base",
            lowering_symbol: "rt_api_get_module_handle",
        }),

        // --- Sync primitives ---
        (
            "kernel32.dll",
            "InitializeCriticalSection"
            | "InitializeCriticalSectionAndSpinCount"
            | "InitializeCriticalSectionEx",
        ) => Some(ApiSpec {
            canonical_id: "kernel32!InitializeCriticalSection",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::SyncPrimitives),
            macos_equivalent: "pthread_mutex_init (recursive)",
            lowering_symbol: "rt_api_init_critical_section",
        }),
        ("kernel32.dll", "EnterCriticalSection") => Some(ApiSpec {
            canonical_id: "kernel32!EnterCriticalSection",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::SyncPrimitives),
            macos_equivalent: "pthread_mutex_lock",
            lowering_symbol: "rt_api_enter_critical_section",
        }),
        ("kernel32.dll", "LeaveCriticalSection") => Some(ApiSpec {
            canonical_id: "kernel32!LeaveCriticalSection",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::SyncPrimitives),
            macos_equivalent: "pthread_mutex_unlock",
            lowering_symbol: "rt_api_leave_critical_section",
        }),
        ("kernel32.dll", "DeleteCriticalSection") => Some(ApiSpec {
            canonical_id: "kernel32!DeleteCriticalSection",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::SyncPrimitives),
            macos_equivalent: "pthread_mutex_destroy",
            lowering_symbol: "rt_api_delete_critical_section",
        }),

        // --- String helpers ---
        ("kernel32.dll", "lstrlenA") => Some(ApiSpec {
            canonical_id: "kernel32!lstrlenA",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "strlen(s)",
            lowering_symbol: "rt_api_crt_strlen",
        }),
        ("kernel32.dll", "lstrcmpA") => Some(ApiSpec {
            canonical_id: "kernel32!lstrcmpA",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "strcmp(a, b)",
            lowering_symbol: "rt_api_crt_strcmp",
        }),
        ("kernel32.dll", "lstrcpyA") => Some(ApiSpec {
            canonical_id: "kernel32!lstrcpyA",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "strcpy(dst, src)",
            lowering_symbol: "rt_api_crt_strcpy",
        }),

        // --- GUI alerts (user32 -> AppKit / CoreFoundation) ---
        ("user32.dll", "MessageBoxA") => Some(ApiSpec {
            canonical_id: "user32!MessageBoxA",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::GuiAlerts),
            macos_equivalent: "CFUserNotificationDisplayAlert / NSAlert",
            lowering_symbol: "rt_api_message_box_a",
        }),
        ("user32.dll", "MessageBoxW") => Some(ApiSpec {
            canonical_id: "user32!MessageBoxW",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::GuiAlerts),
            macos_equivalent: "UTF-16->CFString + CFUserNotificationDisplayAlert / NSAlert",
            lowering_symbol: "rt_api_message_box_w",
        }),

        // --- Registry (advapi32 -> macOS Preferences plist / CFPreferences) ---
        ("advapi32.dll", "RegOpenKeyExA") => Some(ApiSpec {
            canonical_id: "advapi32!RegOpenKeyExA",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::Registry),
            macos_equivalent: "CFPreferences / ~/Library/Preferences plist domain",
            lowering_symbol: "rt_api_reg_open_key_ex_a",
        }),
        ("advapi32.dll", "RegQueryValueExA") => Some(ApiSpec {
            canonical_id: "advapi32!RegQueryValueExA",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::Registry),
            macos_equivalent: "CFPreferencesCopyAppValue",
            lowering_symbol: "rt_api_reg_query_value_ex_a",
        }),
        ("advapi32.dll", "RegSetValueExA") => Some(ApiSpec {
            canonical_id: "advapi32!RegSetValueExA",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::Registry),
            macos_equivalent: "CFPreferencesSetAppValue + Synchronize",
            lowering_symbol: "rt_api_reg_set_value_ex_a",
        }),
        ("advapi32.dll", "RegCloseKey") => Some(ApiSpec {
            canonical_id: "advapi32!RegCloseKey",
            kind: LoweringKind::MinimalGlue,
            feature: Some(Feature::Registry),
            macos_equivalent: "release registry key handle",
            lowering_symbol: "rt_api_reg_close_key",
        }),

        // --- C Runtime (direct libc lowering) ---
        ("crt", "malloc") => Some(ApiSpec {
            canonical_id: "crt!malloc",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "malloc(n)",
            lowering_symbol: "rt_api_crt_malloc",
        }),
        ("crt", "calloc") => Some(ApiSpec {
            canonical_id: "crt!calloc",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "calloc(nmemb, size)",
            lowering_symbol: "rt_api_crt_calloc",
        }),
        ("crt", "realloc") => Some(ApiSpec {
            canonical_id: "crt!realloc",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "realloc(ptr, size)",
            lowering_symbol: "rt_api_crt_realloc",
        }),
        ("crt", "free") => Some(ApiSpec {
            canonical_id: "crt!free",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "free(ptr)",
            lowering_symbol: "rt_api_crt_free",
        }),
        ("crt", "memcpy") => Some(ApiSpec {
            canonical_id: "crt!memcpy",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "memcpy(dst, src, n)",
            lowering_symbol: "rt_api_crt_memcpy",
        }),
        ("crt", "memmove") => Some(ApiSpec {
            canonical_id: "crt!memmove",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "memmove(dst, src, n)",
            lowering_symbol: "rt_api_crt_memmove",
        }),
        ("crt", "memset") => Some(ApiSpec {
            canonical_id: "crt!memset",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "memset(dst, c, n)",
            lowering_symbol: "rt_api_crt_memset",
        }),
        ("crt", "memcmp") => Some(ApiSpec {
            canonical_id: "crt!memcmp",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "memcmp(a, b, n)",
            lowering_symbol: "rt_api_crt_memcmp",
        }),
        ("crt", "strlen") => Some(ApiSpec {
            canonical_id: "crt!strlen",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "strlen(s)",
            lowering_symbol: "rt_api_crt_strlen",
        }),
        ("crt", "strcmp") => Some(ApiSpec {
            canonical_id: "crt!strcmp",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "strcmp(a, b)",
            lowering_symbol: "rt_api_crt_strcmp",
        }),
        ("crt", "strncmp") => Some(ApiSpec {
            canonical_id: "crt!strncmp",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "strncmp(a, b, n)",
            lowering_symbol: "rt_api_crt_strncmp",
        }),
        ("crt", "strcpy") => Some(ApiSpec {
            canonical_id: "crt!strcpy",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "strcpy(dst, src)",
            lowering_symbol: "rt_api_crt_strcpy",
        }),
        ("crt", "puts") => Some(ApiSpec {
            canonical_id: "crt!puts",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "puts(s)",
            lowering_symbol: "rt_api_crt_puts",
        }),
        ("crt", "putchar") => Some(ApiSpec {
            canonical_id: "crt!putchar",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "putchar(c)",
            lowering_symbol: "rt_api_crt_putchar",
        }),
        ("crt", "atoi") => Some(ApiSpec {
            canonical_id: "crt!atoi",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "atoi(s)",
            lowering_symbol: "rt_api_crt_atoi",
        }),
        ("crt", "exit" | "_exit") => Some(ApiSpec {
            canonical_id: "crt!exit",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "_exit(code)",
            lowering_symbol: "rt_api_exit_process",
        }),
        ("crt", "abort") => Some(ApiSpec {
            canonical_id: "crt!abort",
            kind: LoweringKind::DirectInline,
            feature: None,
            macos_equivalent: "abort()",
            lowering_symbol: "rt_api_crt_abort",
        }),

        _ => None,
    }
}

pub fn audit_pe(pe: &PeFile) -> CompatibilityReport {
    let mut supported_details = Vec::new();
    let mut unsupported_imports = Vec::new();
    let mut required_features = BTreeSet::new();

    for imp in &pe.imports {
        let audited = audit_import(imp);
        if audited.supported {
            if let Some(feat) = audited.required_feature {
                required_features.insert(feat);
            }
            supported_details.push(audited);
        } else {
            unsupported_imports.push(audited);
        }
    }

    // FileIo uses StdIoHandles when stdout/stderr/stdin handles are passed to WriteFile/ReadFile.
    if required_features.contains(&Feature::FileIo) {
        required_features.insert(Feature::StdIoHandles);
    }

    CompatibilityReport {
        architecture: pe.architecture,
        architecture_supported: matches!(pe.architecture, Architecture::X64),
        subsystem: pe.subsystem,
        is_dll: pe.is_dll,
        is_dotnet: pe.is_dotnet,
        entry_point_rva: pe.entry_point_rva,
        total_imports: pe.imports.len(),
        supported_imports: supported_details.len(),
        unsupported_imports,
        supported_details,
        required_features,
        warnings: pe.warnings.clone(),
    }
}

fn audit_import(imp: &ImportEntry) -> AuditedImport {
    if let Some(spec) = lookup_api(&imp.dll_lower, &imp.symbol) {
        AuditedImport {
            dll: imp.dll_name.clone(),
            symbol: imp.symbol.display(),
            iat_rva: imp.iat_rva,
            supported: true,
            lowering: Some(spec.kind),
            macos_equivalent: Some(spec.macos_equivalent.to_string()),
            required_feature: spec.feature,
        }
    } else {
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
