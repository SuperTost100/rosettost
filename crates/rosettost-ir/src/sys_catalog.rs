//! Catalog of the non-GUI system APIs (kernel32, advapi32, ws2_32, bcrypt, ntdll, shlwapi and
//! friends) lowered by the per-family glue in `rosettost-codegen` (`sync_glue.rs`,
//! `process_glue.rs`, `files_glue.rs`, `sysinfo_glue.rs`, `net_glue.rs`, `security_glue.rs`).
//!
//! `lookup_api` asks this table first. Every entry names the generated helper
//! `rt_api_<name>(CpuState *c)` that implements it; `sys_lowering_symbols` lists them all so the
//! codegen tests can check that each one has a body and that the glue compiles.

use crate::{ApiSpec, Feature, LoweringKind};
use std::collections::BTreeSet;

macro_rules! kind_of {
    (Direct) => {
        (LoweringKind::DirectInline, None)
    };
    ($f:ident) => {
        (LoweringKind::MinimalGlue, Some(Feature::$f))
    };
}

macro_rules! sys_table {
    ($( $dll:literal : $($name:literal)|+ => $feat:ident, $sym:literal, $eq:literal; )*) => {
        fn lookup_table(dll: &str, name: &str) -> Option<ApiSpec> {
            match (dll, name) {
                $(
                    (concat!($dll, ".dll"), $($name)|+) => {
                        let (kind, feature) = kind_of!($feat);
                        Some(ApiSpec {
                            canonical_id: concat!($dll, "!", $($name),+),
                            kind,
                            feature,
                            macos_equivalent: $eq,
                            lowering_symbol: $sym,
                        })
                    }
                )*
                _ => None,
            }
        }

        /// Every lowering helper named by the system API catalog.
        pub fn sys_lowering_symbols() -> Vec<&'static str> {
            let mut v: Vec<&'static str> = vec![$($sym),*];
            v.sort_unstable();
            v.dedup();
            v
        }

        /// Every `(dll, name)` the table lowers.
        pub(crate) fn all_entries() -> Vec<(&'static str, &'static str)> {
            vec![$($( (concat!($dll, ".dll"), $name) ),+),*]
        }
    };
}

/// The catalog entry for `dll!name`. wsock32.dll (Winsock 1.1) forwards to ws2_32.dll.
pub(crate) fn lookup(dll: &str, name: &str) -> Option<ApiSpec> {
    let dll = match dll {
        "wsock32.dll" => "ws2_32.dll",
        // The OpenMP runtimes of Visual C++ 2008 to 2022 share one ABI.
        "vcomp.dll" | "vcomp90.dll" | "vcomp100.dll" | "vcomp110.dll" | "vcomp120.dll" => {
            "vcomp140.dll"
        }
        _ => dll,
    };
    lookup_table(dll, name)
}

/// Features whose glue needs the glue of other features.
pub(crate) fn add_implied_features(features: &mut BTreeSet<Feature>) {
    let has = |f: &BTreeSet<Feature>, x: Feature| f.contains(&x);
    // The console extras (code pages, input records) build on the system information glue.
    if has(features, Feature::Console) {
        features.insert(Feature::SystemInfo);
    }
    // The OpenMP team threads are guest threads.
    if has(features, Feature::OpenMp) {
        features.insert(Feature::Threading);
        features.insert(Feature::SyncPrimitives);
    }
    if has(features, Feature::Process) {
        features.insert(Feature::ProcessEnv);
        features.insert(Feature::SyncPrimitives);
    }
    // The GUI glue waits on kernel objects (MsgWaitForMultipleObjects), reads resources
    // (dialogs, menus, icons), allocates HGLOBALs (the clipboard), maps paths (common
    // dialogs, drag and drop) and reads the registry (shlwapi).
    if has(features, Feature::GuiWindowing) {
        features.insert(Feature::SyncPrimitives);
        features.insert(Feature::SystemInfo);
        features.insert(Feature::Heap);
        features.insert(Feature::FileIo);
        features.insert(Feature::ProcessEnv);
        features.insert(Feature::Registry); // shlwapi's SHGetValue and friends
    }
    if has(features, Feature::Sockets) || has(features, Feature::Security) {
        features.insert(Feature::SyncPrimitives);
    }
    // The security glue names the machine through the system information glue.
    if has(features, Feature::Security) {
        features.insert(Feature::SystemInfo);
    }
    if has(features, Feature::SystemInfo) {
        features.insert(Feature::ProcessEnv);
        features.insert(Feature::Heap);
    }
    // Kernel objects share the handle table and CloseHandle with files.
    if has(features, Feature::SyncPrimitives)
        || has(features, Feature::Threading)
        || has(features, Feature::Sockets)
        || has(features, Feature::Process)
        || has(features, Feature::Security)
        || has(features, Feature::SystemInfo)
    {
        features.insert(Feature::SyncPrimitives);
        features.insert(Feature::FileIo);
        features.insert(Feature::StdIoHandles);
        features.insert(Feature::Heap);
    }
}

/// Names of the exports that apps import by ordinal: ws2_32.dll (the Winsock 1.1 numbering,
/// which ws2_32 keeps) and oleaut32.dll (MSVC import libraries import it by ordinal only).
pub(crate) fn ordinal_name(dll: &str, ord: u16) -> Option<&'static str> {
    if dll == "oleaut32.dll" {
        return oleaut32_ordinal_name(ord);
    }
    if dll == "shlwapi.dll" {
        // Exports Windows' shlwapi.dll has only by ordinal in older import libraries.
        return match ord {
            157 => Some("StrCmpICA"),
            158 => Some("StrCmpICW"),
            _ => None,
        };
    }
    if dll != "ws2_32.dll" && dll != "wsock32.dll" {
        return None;
    }
    Some(match ord {
        1 => "accept",
        2 => "bind",
        3 => "closesocket",
        4 => "connect",
        5 => "getpeername",
        6 => "getsockname",
        7 => "getsockopt",
        8 => "htonl",
        9 => "htons",
        10 => "ioctlsocket",
        11 => "inet_addr",
        12 => "inet_ntoa",
        13 => "listen",
        14 => "ntohl",
        15 => "ntohs",
        16 => "recv",
        17 => "recvfrom",
        18 => "select",
        19 => "send",
        20 => "sendto",
        21 => "setsockopt",
        22 => "shutdown",
        23 => "socket",
        51 => "gethostbyaddr",
        52 => "gethostbyname",
        53 => "getprotobyname",
        54 => "getprotobynumber",
        55 => "getservbyname",
        56 => "getservbyport",
        57 => "gethostname",
        101 => "WSAAsyncSelect",
        102 => "WSAAsyncGetHostByAddr",
        103 => "WSAAsyncGetHostByName",
        104 => "WSAAsyncGetProtoByNumber",
        105 => "WSAAsyncGetProtoByName",
        106 => "WSAAsyncGetServByPort",
        107 => "WSAAsyncGetServByName",
        108 => "WSACancelAsyncRequest",
        109 => "WSASetBlockingHook",
        110 => "WSAUnhookBlockingHook",
        111 => "WSAGetLastError",
        112 => "WSASetLastError",
        113 => "WSACancelBlockingCall",
        114 => "WSAIsBlocking",
        115 => "WSAStartup",
        116 => "WSACleanup",
        151 => "__WSAFDIsSet",
        _ => return None,
    })
}

/// The oleaut32.dll ordinals of the BSTR, VARIANT and SAFEARRAY functions the catalog lowers.
fn oleaut32_ordinal_name(ord: u16) -> Option<&'static str> {
    Some(match ord {
        2 => "SysAllocString",
        3 => "SysReAllocString",
        4 => "SysAllocStringLen",
        5 => "SysReAllocStringLen",
        6 => "SysFreeString",
        7 => "SysStringLen",
        8 => "VariantInit",
        9 => "VariantClear",
        10 => "VariantCopy",
        149 => "SysStringByteLen",
        150 => "SysAllocStringByteLen",
        16 => "SafeArrayDestroy",
        26 => "SafeArrayPutElement",
        411 => "SafeArrayCreateVector",
        200 => "GetErrorInfo",
        161 => "LoadTypeLib",
        183 => "LoadTypeLibEx",
        _ => return None,
    })
}

sys_table! {
    // --- Kernel objects: events, mutexes, semaphores, waitable timers and waits ---
    "kernel32": "CreateEventA" => SyncPrimitives, "rt_api_create_event_a", "kernel event object";
    "kernel32": "CreateEventW" => SyncPrimitives, "rt_api_create_event_w", "kernel event object";
    "kernel32": "CreateEventExA" => SyncPrimitives, "rt_api_create_event_ex_a", "kernel event object";
    "kernel32": "CreateEventExW" => SyncPrimitives, "rt_api_create_event_ex_w", "kernel event object";
    "kernel32": "OpenEventA" => SyncPrimitives, "rt_api_open_event_a", "named event lookup";
    "kernel32": "OpenEventW" => SyncPrimitives, "rt_api_open_event_w", "named event lookup";
    "kernel32": "SetEvent" => SyncPrimitives, "rt_api_set_event", "signal event, wake waiters";
    "kernel32": "ResetEvent" => SyncPrimitives, "rt_api_reset_event", "clear event";
    "kernel32": "PulseEvent" => SyncPrimitives, "rt_api_pulse_event", "wake current waiters, clear event";
    "kernel32": "CreateMutexA" => SyncPrimitives, "rt_api_create_mutex_a", "kernel mutex object";
    "kernel32": "CreateMutexW" => SyncPrimitives, "rt_api_create_mutex_w", "kernel mutex object";
    "kernel32": "CreateMutexExA" => SyncPrimitives, "rt_api_create_mutex_ex_a", "kernel mutex object";
    "kernel32": "CreateMutexExW" => SyncPrimitives, "rt_api_create_mutex_ex_w", "kernel mutex object";
    "kernel32": "OpenMutexA" => SyncPrimitives, "rt_api_open_mutex_a", "named mutex lookup";
    "kernel32": "OpenMutexW" => SyncPrimitives, "rt_api_open_mutex_w", "named mutex lookup";
    "kernel32": "ReleaseMutex" => SyncPrimitives, "rt_api_release_mutex", "release owned mutex";
    "kernel32": "CreateSemaphoreA" => SyncPrimitives, "rt_api_create_semaphore_a", "kernel semaphore object";
    "kernel32": "CreateSemaphoreW" => SyncPrimitives, "rt_api_create_semaphore_w", "kernel semaphore object";
    "kernel32": "CreateSemaphoreExA" => SyncPrimitives, "rt_api_create_semaphore_ex_a", "kernel semaphore object";
    "kernel32": "CreateSemaphoreExW" => SyncPrimitives, "rt_api_create_semaphore_ex_w", "kernel semaphore object";
    "kernel32": "OpenSemaphoreA" => SyncPrimitives, "rt_api_open_semaphore_a", "named semaphore lookup";
    "kernel32": "OpenSemaphoreW" => SyncPrimitives, "rt_api_open_semaphore_w", "named semaphore lookup";
    "kernel32": "ReleaseSemaphore" => SyncPrimitives, "rt_api_release_semaphore", "raise semaphore count";
    "kernel32": "CreateWaitableTimerA" => SyncPrimitives, "rt_api_create_waitable_timer_a", "waitable timer object";
    "kernel32": "CreateWaitableTimerW" => SyncPrimitives, "rt_api_create_waitable_timer_w", "waitable timer object";
    "kernel32": "CreateWaitableTimerExA" => SyncPrimitives, "rt_api_create_waitable_timer_ex_a", "waitable timer object";
    "kernel32": "CreateWaitableTimerExW" => SyncPrimitives, "rt_api_create_waitable_timer_ex_w", "waitable timer object";
    "kernel32": "OpenWaitableTimerW" => SyncPrimitives, "rt_api_open_waitable_timer_w", "named timer lookup";
    "kernel32": "SetWaitableTimer" => SyncPrimitives, "rt_api_set_waitable_timer", "arm timer (due time, period, APC)";
    "kernel32": "SetWaitableTimerEx" => SyncPrimitives, "rt_api_set_waitable_timer_ex", "arm timer (due time, period, APC)";
    "kernel32": "CancelWaitableTimer" => SyncPrimitives, "rt_api_cancel_waitable_timer", "disarm timer";
    "kernel32": "WaitForSingleObject" => SyncPrimitives, "rt_api_wait_for_single_object", "wait on any waitable handle";
    "kernel32": "WaitForSingleObjectEx" => SyncPrimitives, "rt_api_wait_for_single_object_ex", "alertable wait on any waitable handle";
    "kernel32": "WaitForMultipleObjects" => SyncPrimitives, "rt_api_wait_for_multiple_objects", "wait-any / wait-all with timeout";
    "kernel32": "WaitForMultipleObjectsEx" => SyncPrimitives, "rt_api_wait_for_multiple_objects_ex", "alertable wait-any / wait-all";
    "kernel32": "SignalObjectAndWait" => SyncPrimitives, "rt_api_signal_object_and_wait", "signal one handle, wait on another";
    "kernel32": "SleepEx" => SyncPrimitives, "rt_api_sleep_ex", "alertable sleep (runs queued APCs)";
    "kernel32": "QueueUserAPC" => SyncPrimitives, "rt_api_queue_user_apc", "per-thread APC queue";
    "kernel32": "CompareObjectHandles" => SyncPrimitives, "rt_api_compare_object_handles", "same kernel object / same open file";
    "kernel32": "DuplicateHandle" => SyncPrimitives, "rt_api_duplicate_handle", "dup(fd) / new handle to the same object";
    "kernel32": "SetHandleInformation" => SyncPrimitives, "rt_api_set_handle_information", "FD_CLOEXEC / handle flags";
    "kernel32": "GetHandleInformation" => SyncPrimitives, "rt_api_get_handle_information", "FD_CLOEXEC / handle flags";
    // --- I/O completion ports ---
    "kernel32": "CreateIoCompletionPort" => SyncPrimitives, "rt_api_create_io_completion_port", "packet queue; associated handles queue their overlapped completions";
    "kernel32": "PostQueuedCompletionStatus" => SyncPrimitives, "rt_api_post_queued_completion_status", "queue a packet";
    "kernel32": "GetQueuedCompletionStatus" => SyncPrimitives, "rt_api_get_queued_completion_status", "dequeue a packet (timeout)";
    "kernel32": "GetQueuedCompletionStatusEx" => SyncPrimitives, "rt_api_get_queued_completion_status_ex", "dequeue up to N packets (timeout, alertable)";
    "kernel32": "SetFileCompletionNotificationModes" => SyncPrimitives, "rt_api_set_file_completion_notification_modes", "skip the packet of a synchronous success";
    // --- Condition variables, SRW locks, one-time init, address waits, interlocked ---
    "kernel32": "InitializeConditionVariable" => SyncPrimitives, "rt_api_init_condition_variable", "lazy pthread_cond_t";
    "kernel32": "SleepConditionVariableCS" => SyncPrimitives, "rt_api_sleep_condition_variable_cs", "condition wait on a critical section";
    "kernel32": "SleepConditionVariableSRW" => SyncPrimitives, "rt_api_sleep_condition_variable_srw", "condition wait on an SRW lock";
    "kernel32": "WakeConditionVariable" => SyncPrimitives, "rt_api_wake_condition_variable", "wake one waiter";
    "kernel32": "WakeAllConditionVariable" => SyncPrimitives, "rt_api_wake_all_condition_variable", "wake all waiters";
    "kernel32": "AcquireSRWLockShared" => SyncPrimitives, "rt_api_acquire_srw_shared", "pthread_rwlock_rdlock";
    "kernel32": "TryAcquireSRWLockShared" => SyncPrimitives, "rt_api_try_acquire_srw_shared", "pthread_rwlock_tryrdlock";
    "kernel32": "ReleaseSRWLockShared" => SyncPrimitives, "rt_api_release_srw_shared", "pthread_rwlock_unlock";
    "kernel32": "SetCriticalSectionSpinCount" => SyncPrimitives, "rt_api_set_cs_spin_count", "spin count is advisory: return previous (0)";
    "kernel32": "InitOnceInitialize" => SyncPrimitives, "rt_api_init_once_initialize", "INIT_ONCE = 0";
    "kernel32": "InitOnceBeginInitialize" => SyncPrimitives, "rt_api_init_once_begin", "one-time init state machine";
    "kernel32": "InitOnceComplete" => SyncPrimitives, "rt_api_init_once_complete", "one-time init state machine";
    "kernel32": "InitOnceExecuteOnce" => SyncPrimitives, "rt_api_init_once_execute", "one-time init with guest callback";
    "kernel32": "WaitOnAddress" => SyncPrimitives, "rt_api_wait_on_address", "hashed condition variables";
    "kernel32": "WakeByAddressSingle" => SyncPrimitives, "rt_api_wake_by_address", "hashed condition variables";
    "kernel32": "WakeByAddressAll" => SyncPrimitives, "rt_api_wake_by_address", "hashed condition variables";
    "kernel32": "InterlockedIncrement" => Direct, "rt_api_interlocked_increment", "__atomic_add_fetch";
    "kernel32": "InterlockedDecrement" => Direct, "rt_api_interlocked_decrement", "__atomic_sub_fetch";
    "kernel32": "InterlockedExchange" => Direct, "rt_api_interlocked_exchange", "__atomic_exchange_n";
    "kernel32": "InterlockedExchangeAdd" => Direct, "rt_api_interlocked_exchange_add", "__atomic_fetch_add";
    "kernel32": "InterlockedCompareExchange" => Direct, "rt_api_interlocked_compare_exchange", "__atomic_compare_exchange_n";
    "kernel32": "InterlockedCompareExchange64" => Direct, "rt_api_interlocked_compare_exchange64", "__atomic_compare_exchange_n";
    "kernel32": "InterlockedPopEntrySList" => SyncPrimitives, "rt_api_pop_slist", "locked singly linked list";
    "kernel32": "QueryDepthSList" => SyncPrimitives, "rt_api_query_depth_slist", "locked singly linked list";
    "kernel32": "RtlFirstEntrySList" => SyncPrimitives, "rt_api_first_entry_slist", "locked singly linked list";
    // --- Thread pool work items and thread queries ---
    "kernel32": "CreateThreadpoolWork" => Threading, "rt_api_create_threadpool_work", "work item run on a new thread";
    "kernel32": "SubmitThreadpoolWork" => Threading, "rt_api_submit_threadpool_work", "work item run on a new thread";
    "kernel32": "WaitForThreadpoolWorkCallbacks" => Threading, "rt_api_wait_threadpool_work", "wait for submitted callbacks";
    "kernel32": "CloseThreadpoolWork" => Threading, "rt_api_close_threadpool_work", "free work item";
    "kernel32": "FreeLibraryWhenCallbackReturns" => Threading, "rt_api_noop_void", "DLLs are linked statically: nothing to unload";
    "kernel32": "TrySubmitThreadpoolCallback" => Threading, "rt_api_try_submit_threadpool_callback", "callback run on a new thread";
    "kernel32": "ResumeThread" => Threading, "rt_api_resume_thread", "start a CREATE_SUSPENDED thread";
    "kernel32": "GetExitCodeThread" => Threading, "rt_api_get_exit_code_thread", "thread exit code / STILL_ACTIVE";
    "kernel32": "GetThreadId" => Threading, "rt_api_get_thread_id", "Windows thread ID of a handle";
    "kernel32": "OpenThread" => Threading, "rt_api_open_thread", "new handle to a CreateThread thread";
    "kernel32": "SwitchToThread" => Direct, "rt_api_switch_to_thread", "sched_yield";
    "kernel32": "SetThreadPriority" => Threading, "rt_api_set_thread_priority", "recorded priority (advisory)";
    "kernel32": "GetThreadPriority" => Threading, "rt_api_get_thread_priority", "recorded priority (advisory)";
    "kernel32": "SetThreadStackGuarantee" => Direct, "rt_api_set_thread_stack_guarantee", "ERROR_CALL_NOT_IMPLEMENTED";
    "kernel32": "TerminateThread" => Threading, "rt_api_terminate_thread", "ERROR_NOT_SUPPORTED (threads cannot be killed safely)";
    "kernel32": "SuspendThread" => Threading, "rt_api_suspend_thread", "ERROR_NOT_SUPPORTED";
    "kernel32": "GetThreadContext" => Threading, "rt_api_get_thread_context", "ERROR_NOT_SUPPORTED";
    "kernel32": "SetThreadContext" => Threading, "rt_api_set_thread_context", "ERROR_NOT_SUPPORTED";
    "kernel32": "CreateRemoteThread" => Threading, "rt_api_create_remote_thread", "CreateThread for the current process";
    // --- Processes ---
    "kernel32": "CreateProcessA" => Process, "rt_api_create_process_a", "posix_spawn of a native program";
    "kernel32": "CreateProcessW" => Process, "rt_api_create_process_w", "posix_spawn of a native program";
    "kernel32": "GetExitCodeProcess" => Process, "rt_api_get_exit_code_process", "wait4 status / STILL_ACTIVE";
    "kernel32": "OpenProcess" => Process, "rt_api_open_process", "handle to this process, a child or a running pid";
    "kernel32": "TerminateProcess" => Process, "rt_api_terminate_process", "_exit for self, SIGKILL for others";
    "kernel32": "GetProcessId" => Process, "rt_api_get_process_id", "pid of a process handle";
    "kernel32": "GetProcessTimes" => Process, "rt_api_get_process_times", "getrusage / wait4 rusage";
    "kernel32": "GetThreadTimes" => Process, "rt_api_get_thread_times", "per-thread CPU time";
    "kernel32": "GetProcessAffinityMask" => Process, "rt_api_get_process_affinity_mask", "online CPU mask";
    "kernel32": "SetProcessAffinityMask" => Process, "rt_api_set_process_affinity_mask", "full mask only (no CPU pinning on macOS)";
    "kernel32": "SetThreadAffinityMask" => Process, "rt_api_set_thread_affinity_mask", "full mask only (no CPU pinning on macOS)";
    "kernel32": "GetThreadGroupAffinity" => Process, "rt_api_get_thread_group_affinity", "group 0, online CPU mask";
    "kernel32": "GetPriorityClass" => Process, "rt_api_get_priority_class", "getpriority";
    "kernel32": "SetPriorityClass" => Process, "rt_api_set_priority_class", "setpriority";
    "kernel32": "IsWow64Process" => Process, "rt_api_is_wow64_process", "native process: FALSE";
    "kernel32": "QueryFullProcessImageNameW" => Process, "rt_api_query_full_process_image_name_w", "program path as C:\\...";
    "kernel32": "QueryFullProcessImageNameA" => Process, "rt_api_query_full_process_image_name_a", "program path as C:\\...";
    "kernel32": "ReadProcessMemory" => Process, "rt_api_read_process_memory", "checked copy within this process";
    "kernel32": "WriteProcessMemory" => Process, "rt_api_write_process_memory", "checked copy within this process";
    "kernel32": "FlushInstructionCache" => Process, "rt_api_flush_instruction_cache", "translated code: nothing to flush";
    "kernel32": "GenerateConsoleCtrlEvent" => Process, "rt_api_generate_console_ctrl_event", "SIGINT / SIGQUIT to child process groups";
    "kernel32": "CreatePipe" => Process, "rt_api_create_pipe", "socketpair (peekable pipe)";
    "ntdll": "NtOpenFile" => Process, "rt_api_nt_open_file", "pipe file system, the other end of an unnamed pipe, and files";
    "ntdll": "NtCreateNamedPipeFile" => Process, "rt_api_nt_create_named_pipe_file", "unnamed pipe: socketpair";
    "kernel32": "PeekNamedPipe" => Process, "rt_api_peek_named_pipe", "FIONREAD + recv(MSG_PEEK)";
    "kernel32": "CreateNamedPipeA" => Process, "rt_api_create_named_pipe_a", "Unix domain socket server";
    "kernel32": "CreateNamedPipeW" => Process, "rt_api_create_named_pipe_w", "Unix domain socket server";
    "kernel32": "ConnectNamedPipe" => Process, "rt_api_connect_named_pipe", "accept() into the pipe instance";
    "kernel32": "DisconnectNamedPipe" => Process, "rt_api_disconnect_named_pipe", "drop the client, listen again";
    "kernel32": "WaitNamedPipeA" => Process, "rt_api_wait_named_pipe_a", "poll for a listening socket";
    "kernel32": "WaitNamedPipeW" => Process, "rt_api_wait_named_pipe_w", "poll for a listening socket";
    "kernel32": "SetNamedPipeHandleState" => Process, "rt_api_set_named_pipe_handle_state", "O_NONBLOCK for PIPE_NOWAIT";
    "kernel32": "GetNamedPipeHandleStateW" => Process, "rt_api_get_named_pipe_handle_state_w", "pipe mode and instance count";
    "kernel32": "InitializeProcThreadAttributeList" => Process, "rt_api_init_proc_thread_attr_list", "attribute list for CreateProcess";
    "kernel32": "UpdateProcThreadAttribute" => Process, "rt_api_update_proc_thread_attr", "attribute list for CreateProcess";
    "kernel32": "DeleteProcThreadAttributeList" => Process, "rt_api_noop_void", "attribute list owns no resources";
    "kernel32": "CreateJobObjectA" => Process, "rt_api_create_job_object_a", "job object: a list of child processes";
    "kernel32": "CreateJobObjectW" => Process, "rt_api_create_job_object_w", "job object: a list of child processes";
    "kernel32": "AssignProcessToJobObject" => Process, "rt_api_assign_process_to_job_object", "child (or this process) joins the job";
    "kernel32": "SetInformationJobObject" => Process, "rt_api_set_information_job_object", "kill on close, process count, priority; completion port";
    "kernel32": "QueryInformationJobObject" => Process, "rt_api_query_information_job_object", "accounting from wait4 rusage, limits, process IDs";
    "kernel32": "TerminateJobObject" => Process, "rt_api_terminate_job_object", "SIGKILL to each member";
    "kernel32": "IsProcessInJob" => Process, "rt_api_is_process_in_job", "job membership";
    "ntdll": "NtSuspendProcess" => Process, "rt_api_nt_suspend_process", "SIGSTOP a child";
    "ntdll": "NtResumeProcess" => Process, "rt_api_nt_resume_process", "start a CREATE_SUSPENDED child, or SIGCONT";
    "kernel32": "CreateToolhelp32Snapshot" => Process, "rt_api_create_toolhelp_snapshot", "libproc / /proc process list";
    "kernel32": "Process32First" => Process, "rt_api_process32_first", "snapshot iteration";
    "kernel32": "Process32Next" => Process, "rt_api_process32_next", "snapshot iteration";
    "kernel32": "Process32FirstW" => Process, "rt_api_process32_first_w", "snapshot iteration";
    "kernel32": "Process32NextW" => Process, "rt_api_process32_next_w", "snapshot iteration";
    "kernel32": "Thread32First" => Process, "rt_api_thread32_first", "this process's threads";
    "kernel32": "Thread32Next" => Process, "rt_api_thread32_next", "this process's threads";
    "kernel32": "Module32First" => Process, "rt_api_module32_first", "this process's modules";
    "kernel32": "Module32Next" => Process, "rt_api_module32_next", "this process's modules";
    "kernel32": "Module32FirstW" => Process, "rt_api_module32_first_w", "this process's modules";
    "kernel32": "Module32NextW" => Process, "rt_api_module32_next_w", "this process's modules";
    "kernel32": "PssCaptureSnapshot" => Process, "rt_api_pss_capture_snapshot", "ERROR_NOT_SUPPORTED";
    "kernel32": "PssQuerySnapshot" => Process, "rt_api_pss_query_snapshot", "ERROR_INVALID_HANDLE (no snapshots)";
    "kernel32": "PssFreeSnapshot" => Process, "rt_api_pss_free_snapshot", "ERROR_INVALID_HANDLE (no snapshots)";
    // --- Files: search, attributes, information, moves, copies, links ---
    "kernel32": "FindFirstFileA" => FileIo, "rt_api_find_first_file_a", "readdir with Windows wildcard rules";
    "kernel32": "FindFirstFileW" => FileIo, "rt_api_find_first_file_w", "readdir with Windows wildcard rules";
    "kernel32": "FindFirstFileExA" => FileIo, "rt_api_find_first_file_ex_a", "readdir with Windows wildcard rules";
    "kernel32": "FindFirstFileExW" => FileIo, "rt_api_find_first_file_ex_w", "readdir with Windows wildcard rules";
    "kernel32": "FindNextFileA" => FileIo, "rt_api_find_next_file_a", "readdir next match";
    "kernel32": "FindNextFileW" => FileIo, "rt_api_find_next_file_w", "readdir next match";
    "kernel32": "FindClose" => FileIo, "rt_api_find_close", "closedir";
    "kernel32": "FindFirstStreamW" => FileIo, "rt_api_find_first_stream_w", "the one ::$DATA stream";
    "kernel32": "FindNextStreamW" => FileIo, "rt_api_find_next_stream_w", "ERROR_HANDLE_EOF (one stream)";
    "kernel32": "GetFileAttributesA" => FileIo, "rt_api_get_file_attributes_a", "lstat -> FILE_ATTRIBUTE_*";
    "kernel32": "GetFileAttributesW" => FileIo, "rt_api_get_file_attributes_w", "lstat -> FILE_ATTRIBUTE_*";
    "kernel32": "GetFileAttributesExA" => FileIo, "rt_api_get_file_attributes_ex_a", "lstat -> WIN32_FILE_ATTRIBUTE_DATA";
    "kernel32": "GetFileAttributesExW" => FileIo, "rt_api_get_file_attributes_ex_w", "lstat -> WIN32_FILE_ATTRIBUTE_DATA";
    "kernel32": "SetFileAttributesA" => FileIo, "rt_api_set_file_attributes_a", "chmod (read-only), chflags (hidden)";
    "kernel32": "SetFileAttributesW" => FileIo, "rt_api_set_file_attributes_w", "chmod (read-only), chflags (hidden)";
    "kernel32": "GetFileInformationByHandle" => FileIo, "rt_api_get_file_info_by_handle", "fstat -> BY_HANDLE_FILE_INFORMATION";
    "kernel32": "GetFileInformationByHandleEx" => FileIo, "rt_api_get_file_info_by_handle_ex", "fstat -> FILE_*_INFO classes";
    "kernel32": "SetFileInformationByHandle" => FileIo, "rt_api_set_file_info_by_handle", "futimens / rename / unlink / ftruncate";
    "kernel32": "GetFileTime" => FileIo, "rt_api_get_file_time", "fstat times as FILETIME";
    "kernel32": "GetFinalPathNameByHandleA" => FileIo, "rt_api_get_final_path_name_by_handle_a", "F_GETPATH / /proc/self/fd";
    "kernel32": "GetFinalPathNameByHandleW" => FileIo, "rt_api_get_final_path_name_by_handle_w", "F_GETPATH / /proc/self/fd";
    "kernel32": "GetFullPathNameA" => FileIo, "rt_api_get_full_path_name_a", "normalized C:\\ path";
    "kernel32": "GetLongPathNameA" => FileIo, "rt_api_get_long_path_name_a", "no 8.3 names: the path itself";
    "kernel32": "GetLongPathNameW" => FileIo, "rt_api_get_long_path_name_w", "no 8.3 names: the path itself";
    "kernel32": "GetShortPathNameA" => FileIo, "rt_api_get_short_path_name_a", "no 8.3 names: the path itself";
    "kernel32": "GetShortPathNameW" => FileIo, "rt_api_get_short_path_name_w", "no 8.3 names: the path itself";
    "kernel32": "GetTempPathA" => FileIo, "rt_api_get_temp_path_a", "host $TMPDIR as C:\\...";
    "kernel32": "GetTempFileNameA" => FileIo, "rt_api_get_temp_file_name_a", "O_EXCL create of <prefix><hex>.TMP";
    "kernel32": "GetTempFileNameW" => FileIo, "rt_api_get_temp_file_name_w", "O_EXCL create of <prefix><hex>.TMP";
    "kernel32": "SearchPathA" => FileIo, "rt_api_search_path_a", "program folder, cwd, PATH";
    "kernel32": "SearchPathW" => FileIo, "rt_api_search_path_w", "program folder, cwd, PATH";
    "kernel32": "SetSearchPathMode" => FileIo, "rt_api_set_search_path_mode", "safe search mode, until made permanent";
    "kernel32": "CreateActCtxW" => SystemInfo, "rt_api_create_act_ctx_w", "a context handle for an existing manifest";
    "kernel32": "QueryActCtxW" => SystemInfo, "rt_api_query_act_ctx_w", "ActivationContextBasicInformation";
    "kernel32": "ActivateActCtx" => SystemInfo, "rt_api_activate_act_ctx", "per-thread stack of cookies";
    "kernel32": "DeactivateActCtx" => SystemInfo, "rt_api_deactivate_act_ctx", "per-thread stack of cookies";
    "kernel32": "GetCurrentActCtx" => SystemInfo, "rt_api_get_current_act_ctx", "the top of the thread's stack";
    "kernel32": "ReleaseActCtx" | "AddRefActCtx" => SystemInfo, "rt_api_release_act_ctx", "contexts hold nothing to free";
    "kernel32": "FindActCtxSectionStringW" => SystemInfo, "rt_api_find_act_ctx_section_string_w", "ERROR_SXS_KEY_NOT_FOUND: no assembly redirections";
    "kernel32": "NeedCurrentDirectoryForExePathA" => FileIo, "rt_api_need_current_dir_for_exe_path", "NoDefaultCurrentDirectoryInExePath";
    "kernel32": "NeedCurrentDirectoryForExePathW" => FileIo, "rt_api_need_current_dir_for_exe_path", "NoDefaultCurrentDirectoryInExePath";
    "kernel32": "MoveFileA" => FileIo, "rt_api_move_file_a", "rename (copy across volumes)";
    "kernel32": "MoveFileW" => FileIo, "rt_api_move_file_w", "rename (copy across volumes)";
    "kernel32": "MoveFileExA" => FileIo, "rt_api_move_file_ex_a", "rename";
    "kernel32": "MoveFileExW" => FileIo, "rt_api_move_file_ex_w", "rename";
    "kernel32": "MoveFileWithProgressW" => FileIo, "rt_api_move_file_with_progress_w", "rename (no progress callbacks)";
    "kernel32": "CopyFileA" => FileIo, "rt_api_copy_file_a", "read/write copy keeping mode and times";
    "kernel32": "CopyFileW" => FileIo, "rt_api_copy_file_w", "read/write copy keeping mode and times";
    "kernel32": "CopyFileExW" => FileIo, "rt_api_copy_file_ex_w", "read/write copy (no progress callbacks)";
    "kernel32": "CopyFile2" => FileIo, "rt_api_copy_file2", "read/write copy, HRESULT";
    "kernel32": "ReplaceFileW" => FileIo, "rt_api_replace_file_w", "rename to backup, rename replacement";
    "kernel32": "RemoveDirectoryA" => FileIo, "rt_api_remove_directory_a", "rmdir";
    "kernel32": "RemoveDirectoryW" => FileIo, "rt_api_remove_directory_w", "rmdir";
    "kernel32": "CreateHardLinkA" => FileIo, "rt_api_create_hard_link_a", "link";
    "kernel32": "CreateHardLinkW" => FileIo, "rt_api_create_hard_link_w", "link";
    "kernel32": "CreateSymbolicLinkA" => FileIo, "rt_api_create_symbolic_link_a", "symlink";
    "kernel32": "CreateSymbolicLinkW" => FileIo, "rt_api_create_symbolic_link_w", "symlink";
    "kernel32": "DeviceIoControl" => FileIo, "rt_api_device_io_control", "FSCTL_GET_REPARSE_POINT; others ERROR_INVALID_FUNCTION";
    "kernel32": "LockFile" => FileIo, "rt_api_lock_file", "fcntl byte-range lock";
    "kernel32": "UnlockFile" => FileIo, "rt_api_unlock_file", "fcntl byte-range unlock";
    "kernel32": "GetCompressedFileSizeA" => FileIo, "rt_api_get_compressed_file_size_a", "file size (no compression)";
    "kernel32": "GetCompressedFileSizeW" => FileIo, "rt_api_get_compressed_file_size_w", "file size (no compression)";
    "kernel32": "GetDiskFreeSpaceA" => FileIo, "rt_api_get_disk_free_space_a", "statvfs";
    "kernel32": "GetDiskFreeSpaceW" => FileIo, "rt_api_get_disk_free_space_w", "statvfs";
    "kernel32": "GetDiskFreeSpaceExA" => FileIo, "rt_api_get_disk_free_space_ex_a", "statvfs";
    "kernel32": "GetDiskFreeSpaceExW" => FileIo, "rt_api_get_disk_free_space_ex_w", "statvfs";
    "kernel32": "GetDriveTypeA" => FileIo, "rt_api_get_drive_type_a", "C: fixed, other letters absent";
    "kernel32": "GetDriveTypeW" => FileIo, "rt_api_get_drive_type_w", "C: fixed, other letters absent";
    "kernel32": "GetVolumeInformationA" => FileIo, "rt_api_get_volume_information_a", "statfs of the host root";
    "kernel32": "GetVolumeInformationW" => FileIo, "rt_api_get_volume_information_w", "statfs of the host root";
    "kernel32": "GetVolumeInformationByHandleW" => FileIo, "rt_api_get_volume_information_by_handle_w", "the root's volume, the file's device as the serial";
    "kernel32": "ReOpenFile" => FileIo, "rt_api_reopen_file", "open the handle's path again";
    "ntdll": "NtCreateFile" => FileIo, "rt_api_nt_create_file", "open/openat-style paths relative to a directory handle";
    "ntdll": "NtSetInformationFile" => FileIo, "rt_api_nt_set_information_file", "the SetFileInformationByHandle classes";
    "ntdll": "NtQueryVolumeInformationFile" => FileIo, "rt_api_nt_query_volume_information_file", "volume, device, size and attribute classes from fstatvfs";
    "ntdll": "RtlIsDosDeviceName_U" => FileIo, "rt_api_rtl_is_dos_device_name_u", "CON, NUL, COM1... in the last component";
    "kernel32": "GetLogicalDrives" => FileIo, "rt_api_get_logical_drives", "C: only";
    "kernel32": "QueryDosDeviceA" => FileIo, "rt_api_query_dos_device_a", "C: as \\Device\\HarddiskVolume1";
    "kernel32": "QueryDosDeviceW" => FileIo, "rt_api_query_dos_device_w", "C: as \\Device\\HarddiskVolume1";
    "kernel32": "GetBinaryTypeA" => FileIo, "rt_api_get_binary_type_a", "PE machine, or a native executable as 64-bit";
    "kernel32": "GetBinaryTypeW" => FileIo, "rt_api_get_binary_type_w", "PE machine, or a native executable as 64-bit";
    "kernel32": "GetLogicalDriveStringsA" => FileIo, "rt_api_get_logical_drive_strings_a", "C:\\ only";
    "kernel32": "GetLogicalDriveStringsW" => FileIo, "rt_api_get_logical_drive_strings_w", "C:\\ only";
    "kernel32": "FindFirstVolumeA" => FileIo, "rt_api_find_first_volume_a", "the one volume (C:)";
    "kernel32": "FindFirstVolumeW" => FileIo, "rt_api_find_first_volume_w", "the one volume (C:)";
    "kernel32": "FindNextVolumeA" => FileIo, "rt_api_find_next_volume", "ERROR_NO_MORE_FILES";
    "kernel32": "FindNextVolumeW" => FileIo, "rt_api_find_next_volume", "ERROR_NO_MORE_FILES";
    "kernel32": "FindVolumeClose" => FileIo, "rt_api_find_volume_close", "free the search";
    "kernel32": "GetVolumeNameForVolumeMountPointA" => FileIo, "rt_api_get_volume_name_for_mount_point_a", "C:\\ -> volume GUID path";
    "kernel32": "GetVolumeNameForVolumeMountPointW" => FileIo, "rt_api_get_volume_name_for_mount_point_w", "C:\\ -> volume GUID path";
    "kernel32": "GetVolumePathNamesForVolumeNameA" => FileIo, "rt_api_get_volume_path_names_a", "C:\\";
    "kernel32": "GetVolumePathNamesForVolumeNameW" => FileIo, "rt_api_get_volume_path_names_w", "C:\\";
    "kernel32": "GetVolumePathNameW" => FileIo, "rt_api_get_volume_path_name_w", "C:\\";
    "kernel32": "GetOverlappedResult" => FileIo, "rt_api_get_overlapped_result", "OVERLAPPED status and byte count";
    "kernel32": "CancelIo" => FileIo, "rt_api_cancel_io", "I/O completes synchronously: nothing to cancel";
    "kernel32": "CancelIoEx" => FileIo, "rt_api_cancel_io_ex", "ERROR_NOT_FOUND (nothing pending)";
    "kernel32": "ReadFileEx" => SyncPrimitives, "rt_api_read_file_ex", "read, then queue the completion APC";
    "kernel32": "WriteFileEx" => SyncPrimitives, "rt_api_write_file_ex", "write, then queue the completion APC";
    "kernel32": "ReadDirectoryChangesW" => FileIo, "rt_api_read_directory_changes_w", "ERROR_NOT_SUPPORTED (no change notifications yet)";
    "kernel32": "FindFirstChangeNotificationA" => FileIo, "rt_api_find_first_change_notification", "ERROR_NOT_SUPPORTED (no change notifications yet)";
    "kernel32": "FindFirstChangeNotificationW" => FileIo, "rt_api_find_first_change_notification", "ERROR_NOT_SUPPORTED (no change notifications yet)";
    "kernel32": "FindNextChangeNotification" => FileIo, "rt_api_find_change_notification_op", "ERROR_INVALID_HANDLE";
    "kernel32": "FindCloseChangeNotification" => FileIo, "rt_api_find_change_notification_op", "ERROR_INVALID_HANDLE";
    "kernel32": "SetFileApisToOEM" => FileIo, "rt_api_set_file_apis_codepage", "file names are UTF-8 either way";
    "kernel32": "SetFileApisToANSI" => FileIo, "rt_api_set_file_apis_codepage", "file names are UTF-8 either way";
    "kernel32": "CreateFileMappingA" => FileMapping, "rt_api_create_file_mapping_a", "file or POSIX shared memory section";
    "kernel32": "OpenFileMappingA" => FileMapping, "rt_api_open_file_mapping_a", "named section (shm_open)";
    "kernel32": "OpenFileMappingW" => FileMapping, "rt_api_open_file_mapping_w", "named section (shm_open)";
    // --- Serial ports (termios) ---
    "kernel32": "GetCommState" => FileIo, "rt_api_get_comm_state", "tcgetattr -> DCB";
    "kernel32": "SetCommState" => FileIo, "rt_api_set_comm_state", "DCB -> tcsetattr";
    "kernel32": "GetCommTimeouts" => FileIo, "rt_api_get_comm_timeouts", "recorded COMMTIMEOUTS";
    "kernel32": "SetCommTimeouts" => FileIo, "rt_api_set_comm_timeouts", "VMIN/VTIME";
    "kernel32": "EscapeCommFunction" => FileIo, "rt_api_escape_comm_function", "TIOCMBIS/TIOCMBIC, break, tcflow";
    "kernel32": "SetCommBreak" => FileIo, "rt_api_set_comm_break", "TIOCSBRK";
    "kernel32": "ClearCommBreak" => FileIo, "rt_api_clear_comm_break", "TIOCCBRK";
    "kernel32": "GetCommModemStatus" => FileIo, "rt_api_get_comm_modem_status", "TIOCMGET";
    "kernel32": "PurgeComm" => FileIo, "rt_api_purge_comm", "tcflush";
    "kernel32": "ClearCommError" => FileIo, "rt_api_clear_comm_error", "queue sizes (no line errors)";
    "kernel32": "SetupComm" => FileIo, "rt_api_setup_comm", "queue sizes are hints";
    "kernel32": "BuildCommDCBA" => FileIo, "rt_api_build_comm_dcb_a", "MODE string parser";
    "kernel32": "BuildCommDCBW" => FileIo, "rt_api_build_comm_dcb_w", "MODE string parser";
    // --- System information, versions, environment, time ---
    "kernel32": "GetVersion" => SystemInfo, "rt_api_get_version", "Windows 10 22H2 (10.0.19045)";
    "kernel32": "GetVersionExA" => SystemInfo, "rt_api_get_version_ex_a", "Windows 10 22H2 (10.0.19045)";
    "kernel32": "GetVersionExW" => SystemInfo, "rt_api_get_version_ex_w", "Windows 10 22H2 (10.0.19045)";
    "ntdll": "RtlGetCurrentPeb" => SystemInfo, "rt_api_rtl_get_current_peb", "the process environment block (TEB+0x60)";
    "kernel32": "GetProcessMitigationPolicy" => SystemInfo, "rt_api_get_process_mitigation_policy", "DEP on, dynamic code prohibited, the others off";
    "ntdll": "RtlGetVersion" => SystemInfo, "rt_api_rtl_get_version", "Windows 10 22H2 (10.0.19045)";
    "ntdll": "NtQuerySystemInformation" | "ZwQuerySystemInformation" => SystemInfo, "rt_api_nt_query_system_information", "SystemBasicInformation; other classes report STATUS_INVALID_INFO_CLASS";
    "ntdll": "RtlGetNtVersionNumbers" => SystemInfo, "rt_api_rtl_get_nt_version_numbers", "10, 0, 19045 (free build)";
    "kernel32": "VerifyVersionInfoA" => SystemInfo, "rt_api_verify_version_info_a", "compare with 10.0.19045";
    "kernel32": "VerifyVersionInfoW" => SystemInfo, "rt_api_verify_version_info_w", "compare with 10.0.19045";
    "kernel32": "VerSetConditionMask" => SystemInfo, "rt_api_ver_set_condition_mask", "condition mask bit packing";
    "ntdll": "VerSetConditionMask" => SystemInfo, "rt_api_ver_set_condition_mask", "condition mask bit packing";
    "kernel32": "GetProductInfo" => SystemInfo, "rt_api_get_product_info", "PRODUCT_PROFESSIONAL";
    "kernel32": "GetNativeSystemInfo" => SystemInfo, "rt_api_get_native_system_info", "sysconf CPU and page facts";
    "kernel32": "GlobalMemoryStatus" => SystemInfo, "rt_api_global_memory_status", "hw.memsize / host_statistics64";
    "kernel32": "GlobalMemoryStatusEx" => SystemInfo, "rt_api_global_memory_status_ex", "hw.memsize / host_statistics64";
    "kernel32": "GetLargePageMinimum" => SystemInfo, "rt_api_get_large_page_minimum", "0: no large pages";
    "kernel32": "GetActiveProcessorCount" => SystemInfo, "rt_api_get_active_processor_count", "online CPUs";
    "kernel32": "GetMaximumProcessorCount" => SystemInfo, "rt_api_get_active_processor_count", "online CPUs";
    "kernel32": "GetActiveProcessorGroupCount" => SystemInfo, "rt_api_get_active_processor_group_count", "one group";
    "kernel32": "GetComputerNameA" => SystemInfo, "rt_api_get_computer_name_a", "gethostname (NetBIOS form)";
    "kernel32": "GetComputerNameW" => SystemInfo, "rt_api_get_computer_name_w", "gethostname (NetBIOS form)";
    "kernel32": "GetComputerNameExA" => SystemInfo, "rt_api_get_computer_name_ex_a", "gethostname";
    "kernel32": "GetComputerNameExW" => SystemInfo, "rt_api_get_computer_name_ex_w", "gethostname";
    "kernel32": "GetSystemDirectoryA" => SystemInfo, "rt_api_get_system_directory_a", "C:\\usr\\lib";
    "kernel32": "GetSystemDirectoryW" => SystemInfo, "rt_api_get_system_directory_w", "C:\\usr\\lib";
    "kernel32": "GetWindowsDirectoryA" => SystemInfo, "rt_api_get_windows_directory_a", "C:\\usr";
    "kernel32": "GetWindowsDirectoryW" => SystemInfo, "rt_api_get_windows_directory_w", "C:\\usr";
    "kernel32": "GetSystemWindowsDirectoryA" => SystemInfo, "rt_api_get_windows_directory_a", "C:\\usr";
    "kernel32": "GetSystemWindowsDirectoryW" => SystemInfo, "rt_api_get_windows_directory_w", "C:\\usr";
    "kernel32": "GetModuleFileNameA" => SystemInfo, "rt_api_get_module_file_name_a", "program path as C:\\...";
    "kernel32": "SetErrorMode" => SystemInfo, "rt_api_set_error_mode", "recorded; no error dialogs exist";
    "kernel32": "GetErrorMode" => SystemInfo, "rt_api_get_error_mode", "no error dialogs exist";
    "kernel32": "SetThreadExecutionState" => SystemInfo, "rt_api_set_thread_execution_state", "NULL: no sleep assertions";
    "kernel32": "RegisterApplicationRestart" => SystemInfo, "rt_api_register_application_restart", "S_OK (no restart manager)";
    "kernel32": "UnregisterApplicationRestart" => SystemInfo, "rt_api_register_application_restart", "S_OK (no restart manager)";
    "kernel32": "GetSystemTimes" => SystemInfo, "rt_api_get_system_times", "host_statistics / /proc/stat CPU ticks";
    "kernel32": "RaiseFailFastException" => SystemInfo, "rt_api_raise_fail_fast_exception", "_exit with the exception code, no handlers";
    "kernel32": "WerSetFlags" => SystemInfo, "rt_api_wer_set_flags", "S_OK (no Windows Error Reporting)";
    "kernel32": "WerGetFlags" => SystemInfo, "rt_api_wer_get_flags", "the flags WerSetFlags kept";
    "kernel32": "SetProcessPriorityBoost" => SystemInfo, "rt_api_set_process_priority_boost", "kept (no priority boost on macOS)";
    "kernel32": "GetProcessPriorityBoost" => SystemInfo, "rt_api_get_process_priority_boost", "the setting SetProcessPriorityBoost kept";
    "kernel32": "GetApplicationRestartSettings" => SystemInfo, "rt_api_get_application_restart_settings", "HRESULT ERROR_NOT_FOUND";
    "kernel32": "GetEnvironmentVariableW" => SystemInfo, "rt_api_get_environment_variable_w", "getenv, names case-insensitive";
    "kernel32": "SetEnvironmentVariableA" => SystemInfo, "rt_api_set_environment_variable_a", "setenv/unsetenv";
    "kernel32": "SetEnvironmentVariableW" => SystemInfo, "rt_api_set_environment_variable_w", "setenv/unsetenv";
    "kernel32": "ExpandEnvironmentStringsA" => SystemInfo, "rt_api_expand_environment_strings_a", "%NAME% expansion";
    "kernel32": "ExpandEnvironmentStringsW" => SystemInfo, "rt_api_expand_environment_strings_w", "%NAME% expansion";
    "kernel32": "GetEnvironmentStrings" => SystemInfo, "rt_api_get_env_strings_a", "environ block";
    "kernel32": "GetEnvironmentStringsA" => SystemInfo, "rt_api_get_env_strings_a", "environ block";
    "kernel32": "FreeEnvironmentStringsA" => SystemInfo, "rt_api_free_env_strings_w", "free";
    "kernel32": "GetLocalTime" => SystemInfo, "rt_api_get_local_time", "localtime_r";
    "kernel32": "SetLocalTime" => SystemInfo, "rt_api_set_system_time", "ERROR_PRIVILEGE_NOT_HELD";
    "kernel32": "SetSystemTime" => SystemInfo, "rt_api_set_system_time", "ERROR_PRIVILEGE_NOT_HELD";
    "kernel32": "CompareFileTime" => SystemInfo, "rt_api_compare_file_time", "64-bit compare";
    "kernel32": "FileTimeToLocalFileTime" => SystemInfo, "rt_api_file_time_to_local", "current UTC offset";
    "kernel32": "LocalFileTimeToFileTime" => SystemInfo, "rt_api_local_to_file_time", "current UTC offset";
    "kernel32": "FileTimeToDosDateTime" => SystemInfo, "rt_api_file_time_to_dos", "FAT date and time";
    "kernel32": "DosDateTimeToFileTime" => SystemInfo, "rt_api_dos_to_file_time", "FAT date and time";
    "kernel32": "GetSystemTimeAdjustment" => SystemInfo, "rt_api_get_system_time_adjustment", "15.625 ms, adjustment disabled";
    "kernel32": "TzSpecificLocalTimeToSystemTime" => SystemInfo, "rt_api_tz_local_to_system_time", "mktime in the host zone";
    "kernel32": "GetTimeZoneInformationForYear" => SystemInfo, "rt_api_get_tz_info_for_year", "host zone bias";
    "kernel32": "MulDiv" => SystemInfo, "rt_api_mul_div", "64-bit multiply, rounded divide";
    "kernel32": "lstrlenW" => SystemInfo, "rt_api_lstrlen_w", "UTF-16 length";
    "kernel32": "lstrcmpW" => SystemInfo, "rt_api_lstrcmp_w", "code unit order";
    "kernel32": "lstrcmpiW" => SystemInfo, "rt_api_lstrcmpi_w", "case-insensitive code unit order";
    "kernel32": "lstrcmpiA" => SystemInfo, "rt_api_lstrcmpi_a", "strcasecmp";
    "kernel32": "lstrcpynW" => SystemInfo, "rt_api_lstrcpyn_w", "bounded copy";
    "kernel32": "lstrcpynA" => SystemInfo, "rt_api_lstrcpyn_a", "bounded copy";
    "kernel32": "lstrcpyW" => SystemInfo, "rt_api_lstrcpy_w", "copy";
    "kernel32": "lstrcatW" => SystemInfo, "rt_api_lstrcat_w", "append";
    "kernel32": "lstrcatA" => SystemInfo, "rt_api_lstrcat_a", "append";
    "kernel32": "FormatMessageA" => SystemInfo, "rt_api_format_message_a", "English system messages, message tables, inserts";
    "kernel32": "FormatMessageW" => SystemInfo, "rt_api_format_message_w", "English system messages, message tables, inserts";
    "kernel32": "FindResourceA" => SystemInfo, "rt_api_find_resource_a", "PE resource directory of the image";
    "kernel32": "FindResourceW" => SystemInfo, "rt_api_find_resource_w", "PE resource directory of the image";
    "kernel32": "FindResourceExA" => SystemInfo, "rt_api_find_resource_ex_a", "PE resource directory of the image";
    "kernel32": "FindResourceExW" => SystemInfo, "rt_api_find_resource_ex_w", "PE resource directory of the image";
    "kernel32": "LoadResource" => SystemInfo, "rt_api_load_resource", "pointer into the image";
    "kernel32": "LockResource" => SystemInfo, "rt_api_lock_resource", "pointer into the image";
    "kernel32": "SizeofResource" => SystemInfo, "rt_api_sizeof_resource", "resource data size";
    "kernel32": "FreeResource" => SystemInfo, "rt_api_free_resource", "nothing to free";
    "version": "GetFileVersionInfoSizeA" => SystemInfo, "rt_api_get_file_version_info_size_a", "this program's VS_VERSION_INFO";
    "version": "GetFileVersionInfoSizeW" => SystemInfo, "rt_api_get_file_version_info_size_w", "this program's VS_VERSION_INFO";
    "version": "GetFileVersionInfoSizeExW" => SystemInfo, "rt_api_get_file_version_info_size_ex_w", "this program's VS_VERSION_INFO";
    "version": "GetFileVersionInfoA" => SystemInfo, "rt_api_get_file_version_info_a", "this program's VS_VERSION_INFO";
    "version": "GetFileVersionInfoW" => SystemInfo, "rt_api_get_file_version_info_w", "this program's VS_VERSION_INFO";
    "version": "GetFileVersionInfoExW" => SystemInfo, "rt_api_get_file_version_info_ex_w", "this program's VS_VERSION_INFO";
    "version": "VerQueryValueW" => SystemInfo, "rt_api_ver_query_value_w", "version block lookup";
    "kernel32": "LocalAlloc" => SystemInfo, "rt_api_local_alloc", "heap block (LMEM_ZEROINIT)";
    "kernel32": "LocalReAlloc" => SystemInfo, "rt_api_local_realloc", "heap realloc";
    "kernel32": "LocalFree" => SystemInfo, "rt_api_local_free", "heap free";
    "kernel32": "LocalSize" => SystemInfo, "rt_api_local_size", "heap block size";
    "kernel32": "LocalLock" => SystemInfo, "rt_api_global_lock", "handles are pointers";
    "kernel32": "LocalUnlock" => SystemInfo, "rt_api_global_unlock", "handles are pointers";
    "kernel32": "GlobalAlloc" => SystemInfo, "rt_api_global_alloc", "heap block (GMEM_ZEROINIT)";
    "kernel32": "GlobalReAlloc" => SystemInfo, "rt_api_global_realloc", "heap realloc";
    "kernel32": "GlobalFree" => SystemInfo, "rt_api_global_free", "heap free";
    "kernel32": "GlobalSize" => SystemInfo, "rt_api_global_size", "heap block size";
    "kernel32": "GlobalLock" => SystemInfo, "rt_api_global_lock", "handles are pointers";
    "kernel32": "GlobalUnlock" => SystemInfo, "rt_api_global_unlock", "handles are pointers";
    "kernel32": "GlobalFlags" => SystemInfo, "rt_api_global_flags", "no lock count or discard flags";
    "kernel32": "GlobalHandle" => SystemInfo, "rt_api_global_handle", "handles are pointers";
    "kernel32": "AddAtomA" => SystemInfo, "rt_api_add_atom_a", "process atom table";
    "kernel32": "AddAtomW" => SystemInfo, "rt_api_add_atom_w", "process atom table";
    "kernel32": "GlobalAddAtomA" => SystemInfo, "rt_api_add_atom_a", "process atom table";
    "kernel32": "GlobalAddAtomW" => SystemInfo, "rt_api_add_atom_w", "process atom table";
    "kernel32": "FindAtomA" => SystemInfo, "rt_api_find_atom_a", "process atom table";
    "kernel32": "FindAtomW" => SystemInfo, "rt_api_find_atom_w", "process atom table";
    "kernel32": "GlobalFindAtomA" => SystemInfo, "rt_api_find_atom_a", "process atom table";
    "kernel32": "GlobalFindAtomW" => SystemInfo, "rt_api_find_atom_w", "process atom table";
    "kernel32": "DeleteAtom" => SystemInfo, "rt_api_delete_atom", "process atom table";
    "kernel32": "GlobalDeleteAtom" => SystemInfo, "rt_api_delete_atom", "process atom table";
    "kernel32": "GetAtomNameA" => SystemInfo, "rt_api_get_atom_name_a", "process atom table";
    "kernel32": "GetAtomNameW" => SystemInfo, "rt_api_get_atom_name_w", "process atom table";
    "kernel32": "GlobalGetAtomNameA" => SystemInfo, "rt_api_get_atom_name_a", "process atom table";
    "kernel32": "GlobalGetAtomNameW" => SystemInfo, "rt_api_get_atom_name_w", "process atom table";
    "kernel32": "GetPrivateProfileStringA" => SystemInfo, "rt_api_get_private_profile_string_a", "INI file parser";
    "kernel32": "GetPrivateProfileStringW" => SystemInfo, "rt_api_get_private_profile_string_w", "INI file parser";
    "kernel32": "GetPrivateProfileIntA" => SystemInfo, "rt_api_get_private_profile_int_a", "INI file parser";
    "kernel32": "GetPrivateProfileIntW" => SystemInfo, "rt_api_get_private_profile_int_w", "INI file parser";
    "kernel32": "GetPrivateProfileSectionW" => SystemInfo, "rt_api_get_private_profile_section_w", "INI file parser";
    "kernel32": "WritePrivateProfileStringA" => SystemInfo, "rt_api_write_private_profile_string_a", "INI file writer";
    "kernel32": "WritePrivateProfileStringW" => SystemInfo, "rt_api_write_private_profile_string_w", "INI file writer";
    "kernel32": "WritePrivateProfileSectionW" => SystemInfo, "rt_api_write_private_profile_section_w", "INI file writer";
    "ntdll": "NtReadFile" => SystemInfo, "rt_api_nt_read_file", "read/pread, NTSTATUS";
    "ntdll": "NtWriteFile" => SystemInfo, "rt_api_nt_write_file", "write/pwrite, NTSTATUS";
    "ntdll": "NtQueryInformationFile" => SystemInfo, "rt_api_nt_query_information_file", "FileModeInformation from the handle's overlapped flag";
    "ntdll": "RtlNtStatusToDosError" | "RtlNtStatusToDosErrorNoTeb" => SystemInfo, "rt_api_rtl_nt_status_to_dos_error", "NTSTATUS to Win32 error";
    // --- Code pages and locale (en-US) ---
    "kernel32": "MultiByteToWideChar" => SystemInfo, "rt_api_mb_to_wc", "UTF-8, 1252, 437, Latin-1, ASCII";
    "kernel32": "WideCharToMultiByte" => SystemInfo, "rt_api_wc_to_mb", "UTF-8, 1252, 437, Latin-1, ASCII";
    "kernel32": "IsValidCodePage" => SystemInfo, "rt_api_is_valid_code_page", "UTF-8 and the tabled code pages";
    "kernel32": "GetCPInfoExA" => SystemInfo, "rt_api_get_cp_info_ex_a", "code page facts";
    "kernel32": "GetCPInfoExW" => SystemInfo, "rt_api_get_cp_info_ex_w", "code page facts";
    "kernel32": "IsDBCSLeadByte" => SystemInfo, "rt_api_is_dbcs_lead_byte", "no DBCS code pages";
    "kernel32": "GetLocaleInfoA" => SystemInfo, "rt_api_get_locale_info_a", "en-US locale data";
    "kernel32": "GetLocaleInfoW" => SystemInfo, "rt_api_get_locale_info_w", "en-US locale data";
    "kernel32": "GetLocaleInfoEx" => SystemInfo, "rt_api_get_locale_info_ex", "en-US locale data";
    "kernel32": "GetUserDefaultLocaleName" => SystemInfo, "rt_api_get_locale_name", "en-US";
    "kernel32": "GetUserPreferredUILanguages" => SystemInfo, "rt_api_get_user_preferred_ui_languages", "en-US";
    "kernel32": "SetThreadUILanguage" => SystemInfo, "rt_api_set_thread_ui_language", "the language asked for";
    "kernel32": "SetProcessPreferredUILanguages" => SystemInfo, "rt_api_set_process_preferred_ui_languages", "accepted; resources stay en-US";
    "kernel32": "LocaleNameToLCID" => SystemInfo, "rt_api_locale_name_to_lcid", "common locales";
    "kernel32": "LCIDToLocaleName" => SystemInfo, "rt_api_lcid_to_locale_name", "common locales";
    "kernel32": "IsValidLocaleName" => SystemInfo, "rt_api_is_valid_locale_name", "common locales";
    "kernel32": "ResolveLocaleName" => SystemInfo, "rt_api_resolve_locale_name", "common locales";
    "kernel32": "GetSystemDefaultLocaleName" => SystemInfo, "rt_api_get_locale_name", "en-US";
    "kernel32": "GetUserDefaultLangID" => SystemInfo, "rt_api_get_lang_id", "0x0409";
    "kernel32": "GetSystemDefaultLangID" => SystemInfo, "rt_api_get_lang_id", "0x0409";
    "kernel32": "GetUserDefaultUILanguage" => SystemInfo, "rt_api_get_lang_id", "0x0409";
    "kernel32": "GetSystemDefaultUILanguage" => SystemInfo, "rt_api_get_lang_id", "0x0409";
    "kernel32": "GetThreadLocale" => SystemInfo, "rt_api_get_thread_locale", "SetThreadLocale's LCID, else 0x0409";
    "kernel32": "SetThreadLocale" => SystemInfo, "rt_api_set_thread_locale", "per-thread LCID";
    "kernel32": "CompareStringOrdinal" => SystemInfo, "rt_api_compare_string_ordinal", "code unit order";
    "kernel32": "CompareStringEx" => SystemInfo, "rt_api_compare_string_ex", "simple collation";
    "kernel32": "LCMapStringEx" => SystemInfo, "rt_api_lc_map_string_ex", "case mapping";
    "kernel32": "LCMapStringA" => SystemInfo, "rt_api_lc_map_string_a", "case mapping";
    "kernel32": "GetStringTypeExW" => SystemInfo, "rt_api_get_string_type_ex_w", "character classes";
    "kernel32": "GetStringTypeExA" => SystemInfo, "rt_api_get_string_type_ex_a", "character classes";
    "kernel32": "FoldStringW" => SystemInfo, "rt_api_fold_string_w", "fullwidth and digit folding";
    "kernel32": "GetDateFormatA" => SystemInfo, "rt_api_get_date_format_a", "date pictures (en-US)";
    "kernel32": "GetDateFormatW" => SystemInfo, "rt_api_get_date_format_w", "date pictures (en-US)";
    "kernel32": "GetDateFormatEx" => SystemInfo, "rt_api_get_date_format_ex", "date pictures (en-US)";
    "kernel32": "GetTimeFormatA" => SystemInfo, "rt_api_get_time_format_a", "time pictures (en-US)";
    "kernel32": "GetTimeFormatW" => SystemInfo, "rt_api_get_time_format_w", "time pictures (en-US)";
    "kernel32": "GetTimeFormatEx" => SystemInfo, "rt_api_get_time_format_ex", "time pictures (en-US)";
    // --- Console ---
    "kernel32": "GetConsoleCP" => Console, "rt_api_get_console_cp", "input code page";
    "kernel32": "GetConsoleOutputCP" => Console, "rt_api_get_console_output_cp", "output code page";
    "kernel32": "SetConsoleCP" => Console, "rt_api_set_console_cp", "input code page";
    "kernel32": "SetConsoleOutputCP" => Console, "rt_api_set_console_output_cp", "output code page";
    "kernel32": "GetConsoleTitleA" => Console, "rt_api_get_console_title_a", "remembered title";
    "kernel32": "GetConsoleTitleW" => Console, "rt_api_get_console_title_w", "remembered title";
    "kernel32": "SetConsoleTitleA" => Console, "rt_api_set_console_title_a", "OSC 0 title escape";
    "kernel32": "SetConsoleTitleW" => Console, "rt_api_set_console_title_w", "OSC 0 title escape";
    "kernel32": "SetConsoleTextAttribute" => Console, "rt_api_set_console_text_attribute", "SGR color escapes";
    "kernel32": "SetConsoleCursorPosition" => Console, "rt_api_set_console_cursor_position", "CUP escape";
    "kernel32": "FillConsoleOutputCharacterA" => Console, "rt_api_fill_console_output_character_a", "cursor move and repeated character";
    "kernel32": "FillConsoleOutputCharacterW" => Console, "rt_api_fill_console_output_character_w", "cursor move and repeated character";
    "kernel32": "FillConsoleOutputAttribute" => Console, "rt_api_fill_console_output_attribute", "ERROR_NOT_SUPPORTED (cells cannot be recolored)";
    "kernel32": "GetConsoleWindow" => Console, "rt_api_get_console_window", "NULL: no console window";
    "kernel32": "AllocConsole" => Console, "rt_api_alloc_console", "ERROR_ACCESS_DENIED: the terminal is the console";
    "kernel32": "AttachConsole" => Console, "rt_api_attach_console", "ERROR_ACCESS_DENIED: the terminal is the console";
    "kernel32": "CreateConsoleScreenBuffer" => Console, "rt_api_create_console_screen_buffer", "alternate screen";
    "kernel32": "SetConsoleCursorInfo" => Console, "rt_api_set_console_cursor_info", "DECTCEM show/hide cursor";
    "kernel32": "GetConsoleCursorInfo" => Console, "rt_api_get_console_cursor_info", "kept cursor size and visibility";
    "kernel32": "SetConsoleWindowInfo" => Console, "rt_api_set_console_window_info", "the terminal window as it is; ERROR_NOT_SUPPORTED to resize";
    "kernel32": "WriteConsoleOutputA" => Console, "rt_api_write_console_output_a", "cells written at CUP positions, cursor restored";
    "kernel32": "WriteConsoleOutputW" => Console, "rt_api_write_console_output_w", "cells written at CUP positions, cursor restored";
    "kernel32": "SetConsoleActiveScreenBuffer" => Console, "rt_api_set_console_active_screen_buffer", "alternate screen escapes";
    "kernel32": "SetConsoleScreenBufferSize" => Console, "rt_api_set_console_screen_buffer_size", "terminal size checks";
    "kernel32": "GetNumberOfConsoleInputEvents" => Console, "rt_api_get_number_of_console_input_events", "key events waiting";
    "kernel32": "PeekConsoleInputA" => Console, "rt_api_peek_console_input_a", "terminal bytes as key events";
    "kernel32": "PeekConsoleInputW" => Console, "rt_api_peek_console_input_w", "terminal bytes as key events";
    "kernel32": "ReadConsoleInputA" => Console, "rt_api_read_console_input_a", "terminal bytes as key events";
    "kernel32": "ReadConsoleInputW" => Console, "rt_api_read_console_input_w", "terminal bytes as key events";
    "kernel32": "FlushConsoleInputBuffer" => Console, "rt_api_flush_console_input_buffer", "tcflush";
    "kernel32": "Beep" => Console, "rt_api_beep", "terminal bell";
    // --- Winsock (ws2_32) ---
    "ws2_32": "WSAStartup" => Sockets, "rt_api_ws_startup", "WSADATA for Winsock 2.2";
    "ws2_32": "WSACleanup" => Sockets, "rt_api_ws_cleanup", "startup count";
    "ws2_32": "WSAGetLastError" => Sockets, "rt_api_ws_get_last_error", "thread last error";
    "ws2_32": "WSAGetOverlappedResult" => Sockets, "rt_api_ws_get_overlapped_result", "the OVERLAPPED's status, waiting for the poller";
    "mswsock": "AcceptEx" => Sockets, "rt_api_ws_accept_ex", "accept(2) when the listener is ready, into the given socket";
    "mswsock": "GetAcceptExSockaddrs" => Sockets, "rt_api_ws_get_accept_ex_sockaddrs", "the addresses AcceptEx stored";
    "mswsock": "ConnectEx" => Sockets, "rt_api_ws_connect_ex", "non-blocking connect(2) completed by the poller (an extension function WSAIoctl returns)";
    "ws2_32": "WSAEnumProtocolsW" => Sockets, "rt_api_ws_enum_protocols_w", "the TCP and UDP providers over IPv4 and IPv6";
    "ws2_32": "WSAEnumProtocolsA" => Sockets, "rt_api_ws_enum_protocols_a", "the TCP and UDP providers over IPv4 and IPv6";
    "ws2_32": "WSASetLastError" => Sockets, "rt_api_ws_set_last_error", "thread last error";
    "ws2_32": "socket" => Sockets, "rt_api_ws_socket", "socket(2), SOCKET = descriptor handle";
    "ws2_32": "WSASocketA" => Sockets, "rt_api_ws_socket_ex", "socket(2)";
    "ws2_32": "WSCEnumProtocols" => Sockets, "rt_api_wsc_enum_protocols", "the MSAFD Tcpip TCP and UDP providers";
    "ws2_32": "WSASocketW" => Sockets, "rt_api_ws_socket_ex", "socket(2)";
    "ws2_32": "closesocket" => Sockets, "rt_api_ws_closesocket", "close(2)";
    "ws2_32": "bind" => Sockets, "rt_api_ws_bind", "bind(2) with sockaddr conversion";
    "ws2_32": "listen" => Sockets, "rt_api_ws_listen", "listen(2)";
    "ws2_32": "accept" => Sockets, "rt_api_ws_accept", "accept(2), inherits non-blocking mode";
    "ws2_32": "connect" => Sockets, "rt_api_ws_connect", "connect(2), EINPROGRESS as WSAEWOULDBLOCK";
    "ws2_32": "send" => Sockets, "rt_api_ws_send", "send(2) without SIGPIPE";
    "ws2_32": "sendto" => Sockets, "rt_api_ws_sendto", "sendto(2)";
    "ws2_32": "recv" => Sockets, "rt_api_ws_recv", "recv(2)";
    "ws2_32": "recvfrom" => Sockets, "rt_api_ws_recvfrom", "recvfrom(2)";
    "ws2_32": "WSASend" => Sockets, "rt_api_ws_wsasend", "sendmsg(2), no overlapped I/O";
    "ws2_32": "WSASendTo" => Sockets, "rt_api_ws_wsasendto", "sendmsg(2), no overlapped I/O";
    "ws2_32": "WSARecv" => Sockets, "rt_api_ws_wsarecv", "recvmsg(2), no overlapped I/O";
    "ws2_32": "WSARecvFrom" => Sockets, "rt_api_ws_wsarecvfrom", "recvmsg(2), no overlapped I/O";
    "ws2_32": "shutdown" => Sockets, "rt_api_ws_shutdown", "shutdown(2)";
    "ws2_32": "getsockname" => Sockets, "rt_api_ws_getsockname", "getsockname(2)";
    "ws2_32": "getpeername" => Sockets, "rt_api_ws_getpeername", "getpeername(2)";
    "ws2_32": "setsockopt" => Sockets, "rt_api_ws_setsockopt", "setsockopt(2) with Windows option numbers";
    "ws2_32": "getsockopt" => Sockets, "rt_api_ws_getsockopt", "getsockopt(2) with Windows option numbers";
    "ws2_32": "ioctlsocket" => Sockets, "rt_api_ws_ioctlsocket", "FIONBIO / FIONREAD / SIOCATMARK";
    "ws2_32": "WSAIoctl" => Sockets, "rt_api_ws_wsaioctl", "SIO_KEEPALIVE_VALS and FIONBIO/FIONREAD";
    "ws2_32": "select" => Sockets, "rt_api_ws_select", "poll(2) over Windows fd_sets";
    "ws2_32": "__WSAFDIsSet" => Sockets, "rt_api_ws_fd_isset", "Windows fd_set lookup";
    "ws2_32": "WSAPoll" => Sockets, "rt_api_ws_poll", "poll(2)";
    "ws2_32": "getaddrinfo" => Sockets, "rt_api_ws_getaddrinfo", "getaddrinfo(3), Windows addrinfo layout";
    "ws2_32": "GetAddrInfoW" => Sockets, "rt_api_ws_getaddrinfo_w", "getaddrinfo(3), Windows addrinfo layout";
    "ws2_32": "freeaddrinfo" => Sockets, "rt_api_ws_freeaddrinfo", "free the converted list";
    "ws2_32": "FreeAddrInfoW" => Sockets, "rt_api_ws_freeaddrinfo", "free the converted list";
    "ws2_32": "getnameinfo" => Sockets, "rt_api_ws_getnameinfo", "getnameinfo(3)";
    "ws2_32": "GetNameInfoW" => Sockets, "rt_api_ws_getnameinfo_w", "getnameinfo(3)";
    "ws2_32": "gethostbyname" => Sockets, "rt_api_ws_gethostbyname", "getaddrinfo(3) into a per-thread hostent";
    "ws2_32": "gethostbyaddr" => Sockets, "rt_api_ws_gethostbyaddr", "getnameinfo(3) into a per-thread hostent";
    "ws2_32": "gethostname" => Sockets, "rt_api_ws_gethostname", "gethostname(3)";
    "ws2_32": "getservbyname" => Sockets, "rt_api_ws_getservbyname", "getservbyname(3)";
    "ws2_32": "getservbyport" => Sockets, "rt_api_ws_getservbyport", "getservbyport(3)";
    "ws2_32": "getprotobyname" => Sockets, "rt_api_ws_getprotobyname", "getprotobyname(3)";
    "ws2_32": "getprotobynumber" => Sockets, "rt_api_ws_getprotobynumber", "getprotobynumber(3)";
    "ws2_32": "inet_addr" => Sockets, "rt_api_ws_inet_addr", "inet_addr(3)";
    "ws2_32": "inet_ntoa" => Sockets, "rt_api_ws_inet_ntoa", "per-thread dotted quad";
    "ws2_32": "inet_pton" => Sockets, "rt_api_ws_inet_pton", "inet_pton(3)";
    "ws2_32": "InetPtonW" => Sockets, "rt_api_ws_inet_pton_w", "inet_pton(3)";
    "ws2_32": "inet_ntop" => Sockets, "rt_api_ws_inet_ntop", "inet_ntop(3)";
    "ws2_32": "InetNtopW" => Sockets, "rt_api_ws_inet_ntop_w", "inet_ntop(3)";
    "ws2_32": "htons" => Sockets, "rt_api_ws_htons", "byte swap";
    "ws2_32": "ntohs" => Sockets, "rt_api_ws_ntohs", "byte swap";
    "ws2_32": "htonl" => Sockets, "rt_api_ws_htonl", "byte swap";
    "ws2_32": "ntohl" => Sockets, "rt_api_ws_ntohl", "byte swap";
    "ws2_32": "WSAAddressToStringA" => Sockets, "rt_api_ws_address_to_string_a", "address[:port] text";
    "ws2_32": "WSAAddressToStringW" => Sockets, "rt_api_ws_address_to_string_w", "address[:port] text";
    "ws2_32": "WSAStringToAddressA" => Sockets, "rt_api_ws_string_to_address_a", "parse address[:port]";
    "ws2_32": "WSAStringToAddressW" => Sockets, "rt_api_ws_string_to_address_w", "parse address[:port]";
    "ws2_32": "WSAEventSelect" => Sockets, "rt_api_ws_event_select", "watcher thread posting network events";
    "ws2_32": "WSAEnumNetworkEvents" => Sockets, "rt_api_ws_enum_network_events", "recorded network events";
    "ws2_32": "WSACreateEvent" => Sockets, "rt_api_ws_create_event", "manual-reset kernel event";
    "ws2_32": "WSACloseEvent" => Sockets, "rt_api_ws_close_event", "close the event";
    "ws2_32": "WSASetEvent" => Sockets, "rt_api_ws_set_event", "SetEvent";
    "ws2_32": "WSAResetEvent" => Sockets, "rt_api_ws_reset_event", "ResetEvent";
    "ws2_32": "WSAWaitForMultipleEvents" => Sockets, "rt_api_ws_wait_for_multiple_events", "WaitForMultipleObjectsEx";
    "ws2_32": "WSAAsyncSelect" => Sockets, "rt_api_ws_async_select", "watcher thread posting window messages";
    "ws2_32": "WSAAsyncGetHostByAddr" => Sockets, "rt_api_ws_unsupported_ptr", "WSAEOPNOTSUPP (window messages are not delivered)";
    "ws2_32": "WSAAsyncGetHostByName" => Sockets, "rt_api_ws_unsupported_ptr", "WSAEOPNOTSUPP (window messages are not delivered)";
    "ws2_32": "WSAAsyncGetProtoByNumber" => Sockets, "rt_api_ws_unsupported_ptr", "WSAEOPNOTSUPP (window messages are not delivered)";
    "ws2_32": "WSAAsyncGetProtoByName" => Sockets, "rt_api_ws_unsupported_ptr", "WSAEOPNOTSUPP (window messages are not delivered)";
    "ws2_32": "WSAAsyncGetServByPort" => Sockets, "rt_api_ws_unsupported_ptr", "WSAEOPNOTSUPP (window messages are not delivered)";
    "ws2_32": "WSAAsyncGetServByName" => Sockets, "rt_api_ws_unsupported_ptr", "WSAEOPNOTSUPP (window messages are not delivered)";
    "ws2_32": "WSACancelAsyncRequest" => Sockets, "rt_api_ws_unsupported_int", "WSAEOPNOTSUPP";
    "ws2_32": "WSASetBlockingHook" => Sockets, "rt_api_ws_unsupported_ptr", "WSAEOPNOTSUPP (removed in Winsock 2)";
    "ws2_32": "WSAUnhookBlockingHook" => Sockets, "rt_api_ws_unsupported_int", "WSAEOPNOTSUPP (removed in Winsock 2)";
    "ws2_32": "WSACancelBlockingCall" => Sockets, "rt_api_ws_unsupported_int", "WSAEOPNOTSUPP (removed in Winsock 2)";
    "ws2_32": "WSAIsBlocking" => Sockets, "rt_api_ws_is_blocking", "FALSE (no blocking hooks)";
    "ws2_32": "WSADuplicateSocketA" => Sockets, "rt_api_ws_unsupported_int", "WSAEOPNOTSUPP (sockets cannot cross processes)";
    "ws2_32": "WSADuplicateSocketW" => Sockets, "rt_api_ws_unsupported_int", "WSAEOPNOTSUPP (sockets cannot cross processes)";
    "iphlpapi": "if_nametoindex" => Sockets, "rt_api_if_nametoindex", "if_nametoindex(3)";
    "iphlpapi": "if_indextoname" => Sockets, "rt_api_if_indextoname", "if_indextoname(3)";
    // --- Security: tokens, SIDs, descriptors, privileges (advapi32) ---
    "advapi32": "OpenProcessToken" => Security, "rt_api_open_process_token", "token for the current user";
    "advapi32": "OpenThreadToken" => Security, "rt_api_open_thread_token", "impersonation token or ERROR_NO_TOKEN";
    "advapi32": "ImpersonateSelf" => Security, "rt_api_impersonate_self", "per-thread impersonation flag";
    "advapi32": "RevertToSelf" => Security, "rt_api_revert_to_self", "per-thread impersonation flag";
    "advapi32": "DuplicateToken" => Security, "rt_api_duplicate_token", "new token handle";
    "advapi32": "DuplicateTokenEx" => Security, "rt_api_duplicate_token_ex", "new token handle";
    "advapi32": "GetTokenInformation" => Security, "rt_api_get_token_information", "user, groups, elevation, integrity";
    "advapi32": "SetTokenInformation" => Security, "rt_api_set_token_information", "ERROR_NOT_SUPPORTED";
    "advapi32": "AdjustTokenPrivileges" => Security, "rt_api_adjust_token_privileges", "ERROR_NOT_ALL_ASSIGNED (no privileges held)";
    "advapi32": "LookupPrivilegeValueA" => Security, "rt_api_lookup_privilege_value_a", "privilege LUID table";
    "advapi32": "LookupPrivilegeValueW" => Security, "rt_api_lookup_privilege_value_w", "privilege LUID table";
    "advapi32": "CheckTokenMembership" => Security, "rt_api_check_token_membership", "user and well-known groups";
    "advapi32": "AccessCheck" => Security, "rt_api_access_check", "ERROR_CALL_NOT_IMPLEMENTED";
    "advapi32": "SaferCreateLevel" => Security, "rt_api_safer_fail", "ERROR_NOT_SUPPORTED";
    "advapi32": "SaferComputeTokenFromLevel" => Security, "rt_api_safer_fail", "ERROR_NOT_SUPPORTED";
    "advapi32": "SaferCloseLevel" => Security, "rt_api_safer_close_level", "ERROR_INVALID_HANDLE";
    "advapi32": "GetUserNameA" => Security, "rt_api_get_user_name_a", "getpwuid login name";
    "advapi32": "GetUserNameW" => Security, "rt_api_get_user_name_w", "getpwuid login name";
    "advapi32": "LookupAccountSidA" => Security, "rt_api_lookup_account_sid_a", "user and well-known names";
    "advapi32": "LookupAccountSidW" => Security, "rt_api_lookup_account_sid_w", "user and well-known names";
    "advapi32": "LookupAccountNameA" => Security, "rt_api_lookup_account_name_a", "user and well-known names";
    "advapi32": "LookupAccountNameW" => Security, "rt_api_lookup_account_name_w", "user and well-known names";
    "advapi32": "LsaOpenPolicy" => Security, "rt_api_lsa_open_policy", "standard-user access: view and lookups";
    "advapi32": "LsaAddAccountRights" => Security, "rt_api_lsa_add_account_rights", "STATUS_ACCESS_DENIED: no administrator rights";
    "advapi32": "LsaClose" => Security, "rt_api_lsa_close", "close the policy handle";
    "advapi32": "AllocateAndInitializeSid" => Security, "rt_api_allocate_and_initialize_sid", "SID layout";
    "advapi32": "FreeSid" => Security, "rt_api_free_sid", "free";
    "advapi32": "EqualSid" => Security, "rt_api_equal_sid", "SID compare";
    "advapi32": "CopySid" => Security, "rt_api_copy_sid", "SID copy";
    "advapi32": "GetLengthSid" => Security, "rt_api_get_length_sid", "SID length";
    "advapi32": "IsValidSid" => Security, "rt_api_is_valid_sid", "SID check";
    "advapi32": "GetSidIdentifierAuthority" => Security, "rt_api_get_sid_identifier_authority", "SID field";
    "advapi32": "GetSidSubAuthority" => Security, "rt_api_get_sid_sub_authority", "SID field";
    "advapi32": "GetSidSubAuthorityCount" => Security, "rt_api_get_sid_sub_authority_count", "SID field";
    "advapi32": "GetSidLengthRequired" => Security, "rt_api_get_sid_length_required", "SID length";
    "advapi32": "InitializeSid" => Security, "rt_api_initialize_sid", "SID layout";
    "advapi32": "ConvertSidToStringSidA" => Security, "rt_api_convert_sid_to_string_sid_a", "S-1-... string";
    "advapi32": "ConvertSidToStringSidW" => Security, "rt_api_convert_sid_to_string_sid_w", "S-1-... string";
    "advapi32": "ConvertStringSidToSidA" => Security, "rt_api_convert_string_sid_to_sid_a", "S-1-... string";
    "advapi32": "ConvertStringSidToSidW" => Security, "rt_api_convert_string_sid_to_sid_w", "S-1-... string";
    "advapi32": "CreateWellKnownSid" => Security, "rt_api_create_well_known_sid", "well-known SIDs";
    "advapi32": "IsWellKnownSid" => Security, "rt_api_is_well_known_sid", "compare with the well-known SID";
    "advapi32": "InitializeSecurityDescriptor" => Security, "rt_api_initialize_security_descriptor", "absolute SD layout";
    "advapi32": "SetSecurityDescriptorDacl" => Security, "rt_api_set_security_descriptor_dacl", "absolute SD layout";
    "advapi32": "SetSecurityDescriptorOwner" => Security, "rt_api_set_security_descriptor_owner", "absolute SD layout";
    "advapi32": "SetSecurityDescriptorGroup" => Security, "rt_api_set_security_descriptor_group", "absolute SD layout";
    "advapi32": "GetSecurityDescriptorOwner" => Security, "rt_api_get_security_descriptor_owner", "SD fields";
    "advapi32": "GetSecurityDescriptorControl" => Security, "rt_api_get_security_descriptor_control", "SD control bits and revision";
    "advapi32": "GetSecurityDescriptorDacl" => Security, "rt_api_get_security_descriptor_dacl", "SD fields";
    "advapi32": "GetSecurityDescriptorSacl" => Security, "rt_api_get_security_descriptor_sacl", "SD fields";
    "advapi32": "IsValidSecurityDescriptor" => Security, "rt_api_is_valid_security_descriptor", "SD revision check";
    "advapi32": "GetSecurityDescriptorLength" => Security, "rt_api_get_security_descriptor_length", "SD size";
    "advapi32": "ConvertStringSecurityDescriptorToSecurityDescriptorA" => Security, "rt_api_convert_string_sd_to_sd_a", "SDDL subset";
    "advapi32": "ConvertStringSecurityDescriptorToSecurityDescriptorW" => Security, "rt_api_convert_string_sd_to_sd_w", "SDDL subset";
    "advapi32": "MapGenericMask" => Security, "rt_api_map_generic_mask", "generic rights mapping";
    "advapi32": "GetSecurityInfo" => Security, "rt_api_get_security_info", "owner, group, DACL from POSIX modes";
    "advapi32": "GetNamedSecurityInfoW" => Security, "rt_api_get_named_security_info_w", "owner, group, DACL from POSIX modes";
    "advapi32": "GetFileSecurityW" => Security, "rt_api_get_file_security_w", "owner, group, DACL from POSIX modes";
    "advapi32": "SetFileSecurityW" => Security, "rt_api_set_file_security", "ERROR_NOT_SUPPORTED";
    "advapi32": "SetFileSecurityA" => Security, "rt_api_set_file_security", "ERROR_NOT_SUPPORTED";
    "advapi32": "SetSecurityInfo" => Security, "rt_api_set_security_info", "ERROR_NOT_SUPPORTED";
    "advapi32": "SetNamedSecurityInfoW" => Security, "rt_api_set_security_info", "ERROR_NOT_SUPPORTED";
    "advapi32": "IsTextUnicode" => Security, "rt_api_is_text_unicode", "UTF-16 heuristics";
    // --- Random numbers and hashes ---
    "advapi32": "SystemFunction036" => Security, "rt_api_rtl_gen_random", "arc4random_buf / getrandom";
    // --- kernel32, advapi32 and dnsapi extras (winmisc_glue.rs) ---
    "kernel32": "QueueUserWorkItem" => Threading, "rt_api_queue_user_work_item", "a thread per work item";
    "kernel32": "RegisterWaitForSingleObject" => Threading, "rt_api_register_wait_for_single_object", "a waiting thread calls back";
    "kernel32": "UnregisterWait" => Threading, "rt_api_unregister_wait", "stop the waiting thread";
    "kernel32": "GetLogicalProcessorInformationEx" => SystemInfo, "rt_api_get_logical_processor_information_ex", "sysfs or sysctl topology";
    "kernel32": "GetModuleHandleExA" => ProcessEnv, "rt_api_get_module_handle_ex_a", "GetModuleHandleExW";
    "kernel32": "CreateDirectoryExW" => FileIo, "rt_api_create_directory_ex_w", "template must exist, then mkdir";
    "kernel32": "CreateFile2" => FileIo, "rt_api_create_file2", "CreateFileW with the extended parameters";
    "kernel32": "HeapQueryInformation" => Heap, "rt_api_heap_query_information", "low-fragmentation heap";
    "advapi32": "GetSecurityDescriptorGroup" => Security, "rt_api_get_security_descriptor_group", "absolute or self-relative SD";
    "advapi32": "RegisterEventSourceA" => Security, "rt_api_register_event_source_a", "local event log";
    "advapi32": "DeregisterEventSource" => Security, "rt_api_deregister_event_source", "free";
    "advapi32": "ReportEventA" => Security, "rt_api_report_event_a", "syslog(3)";
    "advapi32": "RegLoadMUIStringW" => Registry, "rt_api_reg_load_mui_string_w", "plain REG_SZ values";
    "dnsapi": "DnsQuery_A" => Sockets, "rt_api_dns_query_a", "getaddrinfo A and AAAA records";
    "dnsapi": "DnsFree" => Sockets, "rt_api_dns_free", "free";
    "kernel32": "SetFileValidData" => FileIo, "rt_api_set_file_valid_data", "ERROR_PRIVILEGE_NOT_HELD (SE_MANAGE_VOLUME_NAME)";
    // --- iphlpapi addresses and routes (iphlp_rpc_glue.rs, winmisc_glue.rs) ---
    "iphlpapi": "GetAdaptersAddresses" => Sockets, "rt_api_get_adapters_addresses", "getifaddrs as IP_ADAPTER_ADDRESSES";
    "iphlpapi": "GetUnicastIpAddressTable" => Sockets, "rt_api_get_unicast_ip_address_table", "getifaddrs as MIB_UNICASTIPADDRESS_ROW";
    "iphlpapi": "GetBestRoute2" => Sockets, "rt_api_get_best_route2", "source address of a connected UDP socket";
    "iphlpapi": "GetIpForwardTable2" => Sockets, "rt_api_get_ip_forward_table2", "ERROR_NOT_SUPPORTED (no routing table reader)";
    "iphlpapi": "NotifyRouteChange2" => Threading, "rt_api_notify_route_change2", "initial notification only";
    "iphlpapi": "CancelMibChangeNotify2" => Threading, "rt_api_cancel_mib_change_notify2", "free";
    // --- bcrypt keys and crypt32 decoding (bcrypt_glue.rs) ---
    "bcrypt": "BCryptSetProperty" => Security, "rt_api_bcrypt_set_property", "AES chaining mode";
    "bcrypt": "BCryptGenerateSymmetricKey" => Security, "rt_api_bcrypt_generate_symmetric_key", "AES-128/192/256 key";
    "bcrypt": "BCryptImportKey" => Security, "rt_api_bcrypt_import_key", "BCRYPT_KEY_DATA_BLOB";
    "bcrypt": "BCryptExportKey" => Security, "rt_api_bcrypt_export_key", "BCRYPT_KEY_DATA_BLOB";
    "bcrypt": "BCryptEncrypt" => Security, "rt_api_bcrypt_encrypt", "AES ECB and CBC, PKCS #7 padding";
    "bcrypt": "BCryptDecrypt" => Security, "rt_api_bcrypt_decrypt", "AES ECB and CBC, PKCS #7 padding";
    "bcrypt": "BCryptDestroyKey" => Security, "rt_api_bcrypt_destroy_key", "free";
    "bcrypt": "BCryptDeriveKeyPBKDF2" => Security, "rt_api_bcrypt_derive_key_pbkdf2", "PBKDF2 over the HMAC providers";
    "bcrypt": "BCryptImportKeyPair" | "BCryptGenerateKeyPair" | "BCryptFinalizeKeyPair" | "BCryptSignHash" | "BCryptVerifySignature" | "BCryptSecretAgreement" | "BCryptDeriveKey" | "BCryptDestroySecret" => Security, "rt_api_bcrypt_no_asymmetric_key", "STATUS_INVALID_HANDLE (no asymmetric provider)";
    "crypt32": "CryptDecodeObjectEx" => Security, "rt_api_crypt_decode_object_ex", "DER sequences and unsigned integers";
    "crypt32": "PFXIsPFXBlob" => Security, "rt_api_pfx_is_pfx_blob", "DER PFX version 3";
    "crypt32": "PFXImportCertStore" => Security, "rt_api_pfx_import_cert_store", "ERROR_NOT_SUPPORTED";
    // --- vcomp140.dll, the MSVC OpenMP runtime (vcomp_glue.rs) ---
    "vcomp140": "_vcomp_fork" => OpenMp, "rt_api_vcomp_fork", "team of guest threads on pthreads";
    "vcomp140": "_vcomp_barrier" => OpenMp, "rt_api_vcomp_barrier", "team barrier (mutex + condition)";
    "vcomp140": "_vcomp_single_begin" => OpenMp, "rt_api_vcomp_single_begin", "first thread of the team runs it";
    "vcomp140": "_vcomp_single_end" | "_vcomp_for_static_end" | "_vcomp_flush" => OpenMp, "rt_api_vcomp_nothing", "no work";
    "vcomp140": "_vcomp_set_num_threads" => OpenMp, "rt_api_vcomp_set_num_threads", "num_threads clause";
    "vcomp140": "_vcomp_for_static_simple_init" => OpenMp, "rt_api_vcomp_for_static_simple_init", "even static split";
    "vcomp140": "_vcomp_for_static_simple_init_i8" => OpenMp, "rt_api_vcomp_for_static_simple_init_i8", "even static split";
    "vcomp140": "_vcomp_for_static_init" => OpenMp, "rt_api_vcomp_for_static_init", "static chunks round robin";
    "vcomp140": "_vcomp_for_static_init_i8" => OpenMp, "rt_api_vcomp_for_static_init_i8", "static chunks round robin";
    "vcomp140": "_vcomp_for_dynamic_init" => OpenMp, "rt_api_vcomp_for_dynamic_init", "dynamic and guided schedules";
    "vcomp140": "_vcomp_for_dynamic_init_i8" => OpenMp, "rt_api_vcomp_for_dynamic_init_i8", "dynamic and guided schedules";
    "vcomp140": "_vcomp_for_dynamic_next" => OpenMp, "rt_api_vcomp_for_dynamic_next", "next chunk under the team lock";
    "vcomp140": "_vcomp_for_dynamic_next_i8" => OpenMp, "rt_api_vcomp_for_dynamic_next_i8", "next chunk under the team lock";
    "vcomp140": "_vcomp_reduction_r8" => OpenMp, "rt_api_vcomp_reduction_r8", "compare-and-swap loop";
    "vcomp140": "_vcomp_atomic_add_i4" => OpenMp, "rt_api_vcomp_atomic_add_i4", "__atomic_fetch_add";
    "vcomp140": "_vcomp_atomic_add_i8" => OpenMp, "rt_api_vcomp_atomic_add_i8", "__atomic_fetch_add";
    "vcomp140": "_vcomp_enter_critsect" => OpenMp, "rt_api_vcomp_enter_critsect", "recursive pthread mutex made on first use";
    "vcomp140": "_vcomp_leave_critsect" => OpenMp, "rt_api_vcomp_leave_critsect", "pthread_mutex_unlock";
    "vcomp140": "omp_get_thread_num" | "_vcomp_get_thread_num" => OpenMp, "rt_api_omp_get_thread_num", "thread number in the team";
    "vcomp140": "omp_get_num_threads" => OpenMp, "rt_api_omp_get_num_threads", "team size";
    "vcomp140": "omp_get_max_threads" => OpenMp, "rt_api_omp_get_max_threads", "processor count or OMP_NUM_THREADS";
    "vcomp140": "omp_get_num_procs" => OpenMp, "rt_api_omp_get_num_procs", "sysconf(_SC_NPROCESSORS_ONLN)";
    "vcomp140": "omp_in_parallel" => OpenMp, "rt_api_omp_in_parallel", "inside a parallel region";
    "vcomp140": "omp_set_nested" => OpenMp, "rt_api_omp_set_nested", "nested parallel regions";
    "vcomp140": "omp_set_num_threads" => OpenMp, "rt_api_omp_set_num_threads", "default team size";
    "vcomp140": "omp_init_lock" => OpenMp, "rt_api_omp_init_lock", "error-checking pthread mutex";
    "vcomp140": "omp_destroy_lock" => OpenMp, "rt_api_omp_destroy_lock", "pthread_mutex_destroy";
    "vcomp140": "omp_set_lock" => OpenMp, "rt_api_omp_set_lock", "pthread_mutex_lock";
    "vcomp140": "omp_unset_lock" => OpenMp, "rt_api_omp_unset_lock", "pthread_mutex_unlock";
    "bcryptprimitives": "ProcessPrng" => Security, "rt_api_process_prng", "arc4random_buf / getrandom";
    "bcrypt": "BCryptGenRandom" => Security, "rt_api_bcrypt_gen_random", "arc4random_buf / getrandom";
    "bcrypt": "BCryptOpenAlgorithmProvider" => Security, "rt_api_bcrypt_open_algorithm_provider", "MD5, SHA-1, SHA-2, RNG";
    "bcrypt": "BCryptCloseAlgorithmProvider" => Security, "rt_api_bcrypt_close_algorithm_provider", "free";
    "bcrypt": "BCryptGetProperty" => Security, "rt_api_bcrypt_get_property", "object and digest lengths";
    "bcrypt": "BCryptCreateHash" => Security, "rt_api_bcrypt_create_hash", "hash or HMAC object";
    "bcrypt": "BCryptHashData" => Security, "rt_api_bcrypt_hash_data", "hash update";
    "bcrypt": "BCryptFinishHash" => Security, "rt_api_bcrypt_finish_hash", "hash final";
    "bcrypt": "BCryptDestroyHash" => Security, "rt_api_bcrypt_destroy_hash", "free";
    "bcrypt": "BCryptHash" => Security, "rt_api_bcrypt_hash", "one-shot hash or HMAC";
    "advapi32": "CryptAcquireContextA" => Security, "rt_api_crypt_acquire_context", "random and hash provider";
    "advapi32": "CryptAcquireContextW" => Security, "rt_api_crypt_acquire_context", "random and hash provider";
    "advapi32": "CryptReleaseContext" => Security, "rt_api_crypt_release_context", "free";
    "advapi32": "CryptGenRandom" => Security, "rt_api_crypt_gen_random", "arc4random_buf / getrandom";
    "advapi32": "CryptCreateHash" => Security, "rt_api_crypt_create_hash", "MD5, SHA-1, SHA-2";
    "advapi32": "CryptHashData" => Security, "rt_api_crypt_hash_data", "hash update";
    "advapi32": "CryptGetHashParam" => Security, "rt_api_crypt_get_hash_param", "digest, size, algorithm";
    "advapi32": "CryptDestroyHash" => Security, "rt_api_crypt_destroy_hash", "free";
    // --- userenv, dbghelp (exception handlers are in seh_catalog.rs) ---
    "userenv": "GetUserProfileDirectoryW" => Security, "rt_api_get_user_profile_directory_w", "$HOME as C:\\...";
    "userenv": "GetProfilesDirectoryW" => Security, "rt_api_get_profiles_directory_w", "parent of $HOME as C:\\...";
    "dbghelp": "ImageNtHeader" => Security, "rt_api_image_nt_header", "PE header lookup";
    // --- secur32 (SSPI) and crypt32: no providers or stores ---
    "secur32": "GetUserNameExW" => Security, "rt_api_get_user_name_ex_w", "COMPUTER\\user, or the full name from getpwuid";
    "secur32": "GetUserNameExA" => Security, "rt_api_get_user_name_ex_a", "COMPUTER\\user, or the full name from getpwuid";
    "secur32": "InitSecurityInterfaceA" => Security, "rt_api_init_security_interface_a", "table of the imported SSPI calls";
    "secur32": "InitSecurityInterfaceW" => Security, "rt_api_init_security_interface_w", "table of the imported SSPI calls";
    "secur32": "AcquireCredentialsHandleA" => Security, "rt_api_sspi_no_package", "SEC_E_SECPKG_NOT_FOUND";
    "secur32": "AcquireCredentialsHandleW" => Security, "rt_api_sspi_no_package", "SEC_E_SECPKG_NOT_FOUND";
    "secur32": "QuerySecurityPackageInfoA" => Security, "rt_api_sspi_no_package", "SEC_E_SECPKG_NOT_FOUND";
    "secur32": "QuerySecurityPackageInfoW" => Security, "rt_api_sspi_no_package", "SEC_E_SECPKG_NOT_FOUND";
    "secur32": "InitializeSecurityContextA" => Security, "rt_api_sspi_invalid_handle", "SEC_E_INVALID_HANDLE";
    "secur32": "InitializeSecurityContextW" => Security, "rt_api_sspi_invalid_handle", "SEC_E_INVALID_HANDLE";
    "secur32": "AcceptSecurityContext" => Security, "rt_api_sspi_invalid_handle", "SEC_E_INVALID_HANDLE";
    "secur32": "DeleteSecurityContext" => Security, "rt_api_sspi_invalid_handle", "SEC_E_INVALID_HANDLE";
    "secur32": "FreeCredentialsHandle" => Security, "rt_api_sspi_invalid_handle", "SEC_E_INVALID_HANDLE";
    "secur32": "QueryContextAttributesA" => Security, "rt_api_sspi_invalid_handle", "SEC_E_INVALID_HANDLE";
    "secur32": "QueryContextAttributesW" => Security, "rt_api_sspi_invalid_handle", "SEC_E_INVALID_HANDLE";
    "secur32": "EncryptMessage" => Security, "rt_api_sspi_invalid_handle", "SEC_E_INVALID_HANDLE";
    "secur32": "DecryptMessage" => Security, "rt_api_sspi_invalid_handle", "SEC_E_INVALID_HANDLE";
    "secur32": "ApplyControlToken" => Security, "rt_api_sspi_invalid_handle", "SEC_E_INVALID_HANDLE";
    "secur32": "EnumerateSecurityPackagesA" => Security, "rt_api_sspi_enumerate_packages", "no packages";
    "secur32": "EnumerateSecurityPackagesW" => Security, "rt_api_sspi_enumerate_packages", "no packages";
    "secur32": "FreeContextBuffer" => Security, "rt_api_free_context_buffer", "free";
    "crypt32": "CertOpenSystemStoreA" => Security, "rt_api_cert_open_system_store_a", "ROOT holds the host's trust anchors, other stores are empty";
    "crypt32": "CertOpenSystemStoreW" => Security, "rt_api_cert_open_system_store_w", "ROOT holds the host's trust anchors, other stores are empty";
    "crypt32": "CertOpenStore" => Security, "rt_api_cert_open_store", "system store providers only";
    "crypt32": "CertCloseStore" => Security, "rt_api_cert_close_store", "drop the open reference";
    "crypt32": "CertEnumCertificatesInStore" => Security, "rt_api_cert_enum_certificates", "next reference-counted context";
    "crypt32": "CertFindCertificateInStore" => Security, "rt_api_cert_find_certificate", "CERT_FIND_ANY only";
    "crypt32": "CertFreeCertificateContext" => Security, "rt_api_cert_free_context", "drop a context reference";
    "crypt32": "CertDuplicateCertificateContext" => Security, "rt_api_cert_duplicate_context", "add a context reference";
    "crypt32": "CertGetEnhancedKeyUsage" => Security, "rt_api_cert_get_enhanced_key_usage", "EKU extension OIDs";
    "crypt32": "CertGetIntendedKeyUsage" => Security, "rt_api_cert_get_intended_key_usage", "keyUsage extension bits";
    "crypt32": "CertGetCertificateContextProperty" => Security, "rt_api_cert_not_found_bool", "CRYPT_E_NOT_FOUND";
    "crypt32": "CertGetNameStringA" => Security, "rt_api_cert_get_name_string_a", "display name or attribute from the DER name";
    "crypt32": "CertGetNameStringW" => Security, "rt_api_cert_get_name_string_w", "display name or attribute from the DER name";
    "crypt32": "CertNameToStrW" => Security, "rt_api_cert_name_to_str_w", "empty name";
    "crypt32": "CryptQueryObject" => Security, "rt_api_crypt_query_object", "CRYPT_E_NO_MATCH";
    "crypt32": "CryptMsgGetParam" => Security, "rt_api_cert_not_found_bool", "CRYPT_E_NOT_FOUND";
    "crypt32": "CryptMsgClose" => Security, "rt_api_crypt_msg_close", "nothing to free";
    // --- Registry gaps ---
    "advapi32": "RegEnumKeyExA" => Registry, "rt_api_reg_enum_key_ex_a", "sorted subkeys of the plist store";
    "advapi32": "RegEnumKeyExW" => Registry, "rt_api_reg_enum_key_ex_w", "sorted subkeys of the plist store";
    "advapi32": "RegEnumKeyA" => Registry, "rt_api_reg_enum_key_a", "sorted subkeys of the plist store";
    "advapi32": "RegEnumKeyW" => Registry, "rt_api_reg_enum_key_w", "sorted subkeys of the plist store";
    "advapi32": "RegEnumValueA" => Registry, "rt_api_reg_enum_value_a", "sorted values of the plist store";
    "advapi32": "RegEnumValueW" => Registry, "rt_api_reg_enum_value_w", "sorted values of the plist store";
    "advapi32": "RegQueryInfoKeyA" => Registry, "rt_api_reg_query_info_key_a", "counts and longest names and data";
    "advapi32": "RegQueryInfoKeyW" => Registry, "rt_api_reg_query_info_key_w", "counts and longest names and data";
    "advapi32": "RegGetValueA" => Registry, "rt_api_reg_get_value_a", "typed read with RRF_RT_* filter and expansion";
    "advapi32": "RegGetValueW" => Registry, "rt_api_reg_get_value_w", "typed read with RRF_RT_* filter and expansion";
    "advapi32": "RegCreateKeyA" => Registry, "rt_api_reg_create_key_a", "RegCreateKeyEx with full access";
    "advapi32": "RegCreateKeyW" => Registry, "rt_api_reg_create_key_w", "RegCreateKeyEx with full access";
    "advapi32": "RegOpenKeyA" => Registry, "rt_api_reg_open_key_a", "RegOpenKeyEx with full access";
    "advapi32": "RegOpenKeyW" => Registry, "rt_api_reg_open_key_w", "RegOpenKeyEx with full access";
    "advapi32": "RegDeleteKeyExA" => Registry, "rt_api_reg_delete_key_ex_a", "RegDeleteKey (one registry view)";
    "advapi32": "RegDeleteKeyExW" => Registry, "rt_api_reg_delete_key_ex_w", "RegDeleteKey (one registry view)";
    "advapi32": "RegDeleteTreeA" => Registry, "rt_api_reg_delete_tree_a", "remove a key subtree from the store";
    "advapi32": "RegDeleteTreeW" => Registry, "rt_api_reg_delete_tree_w", "remove a key subtree from the store";
    "advapi32": "RegCopyTreeA" => Registry, "rt_api_reg_copy_tree_a", "copy a key subtree within the store";
    "advapi32": "RegCopyTreeW" => Registry, "rt_api_reg_copy_tree_w", "copy a key subtree within the store";
    "advapi32": "RegFlushKey" => Registry, "rt_api_reg_flush_key", "CFPreferencesAppSynchronize";
    "advapi32": "RegSetKeyValueA" => Registry, "rt_api_reg_set_key_value_a", "create subkey + RegSetValueEx";
    "advapi32": "RegSetKeyValueW" => Registry, "rt_api_reg_set_key_value_w", "create subkey + RegSetValueEx";
    "advapi32": "RegDeleteKeyValueA" => Registry, "rt_api_reg_delete_key_value_a", "open subkey + RegDeleteValue";
    "advapi32": "RegDeleteKeyValueW" => Registry, "rt_api_reg_delete_key_value_w", "open subkey + RegDeleteValue";
    "advapi32": "RegSaveKeyA" | "RegSaveKeyW" | "RegSaveKeyExA" | "RegSaveKeyExW" => Registry, "rt_api_reg_privilege_not_held", "ERROR_PRIVILEGE_NOT_HELD (needs SeBackupPrivilege)";
    "advapi32": "RegLoadKeyA" | "RegLoadKeyW" | "RegUnLoadKeyA" | "RegUnLoadKeyW" => Registry, "rt_api_reg_privilege_not_held", "ERROR_PRIVILEGE_NOT_HELD (needs SeRestorePrivilege)";
    "advapi32": "RegRestoreKeyA" | "RegRestoreKeyW" | "RegReplaceKeyA" | "RegReplaceKeyW" => Registry, "rt_api_reg_privilege_not_held", "ERROR_PRIVILEGE_NOT_HELD (needs SeRestorePrivilege)";
    "advapi32": "RegConnectRegistryA" => Registry, "rt_api_reg_connect_registry_a", "this machine only (ERROR_BAD_NETPATH otherwise)";
    "advapi32": "RegConnectRegistryW" => Registry, "rt_api_reg_connect_registry_w", "this machine only (ERROR_BAD_NETPATH otherwise)";
    "advapi32": "RegGetKeySecurity" => Registry, "rt_api_reg_get_key_security", "descriptor with a NULL DACL (the store has no ACLs)";
    "advapi32": "RegSetKeySecurity" => Registry, "rt_api_reg_set_key_security", "ERROR_CALL_NOT_IMPLEMENTED (the store has no ACLs)";
    "advapi32": "RegNotifyChangeKeyValue" => Registry, "rt_api_reg_notify_change_key_value", "polling watcher thread signalling the event";
    // --- shlwapi and PathCch ---
    "shlwapi": "PathFileExistsA" => FileIo, "rt_api_path_file_exists_a", "lstat(2) on the mapped path";
    "shlwapi": "PathFileExistsW" => FileIo, "rt_api_path_file_exists_w", "lstat(2) on the mapped path";
    "shlwapi": "PathIsDirectoryA" => FileIo, "rt_api_path_is_directory_a", "stat(2) + S_ISDIR";
    "shlwapi": "PathIsDirectoryW" => FileIo, "rt_api_path_is_directory_w", "stat(2) + S_ISDIR";
    "shlwapi": "PathFindExtensionA" => FileIo, "rt_api_path_find_extension_a", "last dot of the last component";
    "shlwapi": "PathFindExtensionW" => FileIo, "rt_api_path_find_extension_w", "last dot of the last component";
    "shlwapi": "PathFindFileNameA" => FileIo, "rt_api_path_find_file_name_a", "text after the last separator";
    "shlwapi": "PathFindFileNameW" => FileIo, "rt_api_path_find_file_name_w", "text after the last separator";
    "shlwapi": "PathFindNextComponentA" => FileIo, "rt_api_path_find_next_component_a", "text after the next backslash";
    "shlwapi": "PathFindNextComponentW" => FileIo, "rt_api_path_find_next_component_w", "text after the next backslash";
    "shlwapi": "PathSkipRootA" => FileIo, "rt_api_path_skip_root_a", "text after X:\\ or \\\\server\\share\\";
    "shlwapi": "PathSkipRootW" => FileIo, "rt_api_path_skip_root_w", "text after X:\\ or \\\\server\\share\\";
    "shlwapi": "PathGetDriveNumberA" => FileIo, "rt_api_path_get_drive_number_a", "drive letter as 0-25";
    "shlwapi": "PathGetDriveNumberW" => FileIo, "rt_api_path_get_drive_number_w", "drive letter as 0-25";
    "shlwapi": "PathIsRelativeA" => FileIo, "rt_api_path_is_relative_a", "no \\ or X: prefix";
    "shlwapi": "PathIsRelativeW" => FileIo, "rt_api_path_is_relative_w", "no \\ or X: prefix";
    "shlwapi": "PathIsRootA" => FileIo, "rt_api_path_is_root_a", "\\, X:\\ or \\\\server\\share";
    "shlwapi": "PathIsRootW" => FileIo, "rt_api_path_is_root_w", "\\, X:\\ or \\\\server\\share";
    "shlwapi": "PathIsUNCA" => FileIo, "rt_api_path_is_unc_a", "\\\\ prefix";
    "shlwapi": "PathIsUNCW" => FileIo, "rt_api_path_is_unc_w", "\\\\ prefix";
    "shlwapi": "PathIsUNCServerShareA" => FileIo, "rt_api_path_is_unc_server_share_a", "\\\\server\\share only";
    "shlwapi": "PathIsUNCServerShareW" => FileIo, "rt_api_path_is_unc_server_share_w", "\\\\server\\share only";
    "shlwapi": "PathIsNetworkPathA" => FileIo, "rt_api_path_is_network_path_a", "UNC paths (C: is local)";
    "shlwapi": "PathIsNetworkPathW" => FileIo, "rt_api_path_is_network_path_w", "UNC paths (C: is local)";
    "shlwapi": "PathIsPrefixA" => FileIo, "rt_api_path_is_prefix_a", "common leading components";
    "shlwapi": "PathIsPrefixW" => FileIo, "rt_api_path_is_prefix_w", "common leading components";
    "shlwapi": "PathCommonPrefixA" => FileIo, "rt_api_path_common_prefix_a", "common leading components";
    "shlwapi": "PathCommonPrefixW" => FileIo, "rt_api_path_common_prefix_w", "common leading components";
    "shlwapi": "PathMatchSpecA" => FileIo, "rt_api_path_match_spec_a", "; separated * and ? patterns";
    "shlwapi": "PathMatchSpecW" => FileIo, "rt_api_path_match_spec_w", "; separated * and ? patterns";
    "shlwapi": "PathRemoveFileSpecA" => FileIo, "rt_api_path_remove_file_spec_a", "cut at the last backslash";
    "shlwapi": "PathRemoveFileSpecW" => FileIo, "rt_api_path_remove_file_spec_w", "cut at the last backslash";
    "shlwapi": "PathRemoveExtensionA" => FileIo, "rt_api_path_remove_extension_a", "cut at the extension";
    "shlwapi": "PathRemoveExtensionW" => FileIo, "rt_api_path_remove_extension_w", "cut at the extension";
    "shlwapi": "PathRenameExtensionA" => FileIo, "rt_api_path_rename_extension_a", "replace the extension";
    "shlwapi": "PathRenameExtensionW" => FileIo, "rt_api_path_rename_extension_w", "replace the extension";
    "shlwapi": "PathAddBackslashA" => FileIo, "rt_api_path_add_backslash_a", "append \\ within MAX_PATH";
    "shlwapi": "PathAddBackslashW" => FileIo, "rt_api_path_add_backslash_w", "append \\ within MAX_PATH";
    "shlwapi": "PathRemoveBackslashA" => FileIo, "rt_api_path_remove_backslash_a", "drop a trailing \\ except on roots";
    "shlwapi": "PathRemoveBackslashW" => FileIo, "rt_api_path_remove_backslash_w", "drop a trailing \\ except on roots";
    "shlwapi": "PathStripPathA" => FileIo, "rt_api_path_strip_path_a", "keep the file name";
    "shlwapi": "PathStripPathW" => FileIo, "rt_api_path_strip_path_w", "keep the file name";
    "shlwapi": "PathStripToRootA" => FileIo, "rt_api_path_strip_to_root_a", "keep the root";
    "shlwapi": "PathStripToRootW" => FileIo, "rt_api_path_strip_to_root_w", "keep the root";
    "shlwapi": "PathQuoteSpacesA" => FileIo, "rt_api_path_quote_spaces_a", "quote paths with spaces";
    "shlwapi": "PathQuoteSpacesW" => FileIo, "rt_api_path_quote_spaces_w", "quote paths with spaces";
    "shlwapi": "PathUnquoteSpacesA" => FileIo, "rt_api_path_unquote_spaces_a", "drop surrounding quotes";
    "shlwapi": "PathUnquoteSpacesW" => FileIo, "rt_api_path_unquote_spaces_w", "drop surrounding quotes";
    "shlwapi": "PathAppendA" => FileIo, "rt_api_path_append_a", "PathCombine onto the path";
    "shlwapi": "PathAppendW" => FileIo, "rt_api_path_append_w", "PathCombine onto the path";
    "shlwapi": "PathCombineA" => FileIo, "rt_api_path_combine_a", "join and canonicalize within MAX_PATH";
    "shlwapi": "PathCombineW" => FileIo, "rt_api_path_combine_w", "join and canonicalize within MAX_PATH";
    "shlwapi": "PathCanonicalizeA" => FileIo, "rt_api_path_canonicalize_a", "resolve . and .. within MAX_PATH";
    "shlwapi": "PathCanonicalizeW" => FileIo, "rt_api_path_canonicalize_w", "resolve . and .. within MAX_PATH";
    "shlwapi": "PathRelativePathToW" => FileIo, "rt_api_path_relative_path_to_w", "..\\ steps from the common root";
    "shlwapi": "PathCompactPathExW" => FileIo, "rt_api_path_compact_path_ex_w", "shorten with ...";
    "shlwapi": "PathUnExpandEnvStringsW" => FileIo, "rt_api_path_unexpand_env_strings_w", "%USERPROFILE% and friends from the environment";
    "shlwapi": "PathCreateFromUrlW" => FileIo, "rt_api_path_create_from_url_w", "file:// URL to a C:\\ path";
    "shlwapi": "UrlEscapeW" => FileIo, "rt_api_url_escape_w", "%XX for unsafe characters";
    "shlwapi": "UrlUnescapeW" => FileIo, "rt_api_url_unescape_w", "decode %XX";
    "shlwapi": "StrCmpW" => FileIo, "rt_api_str_cmp_w", "letters, then lower before upper case";
    "shlwapi": "StrCmpIW" => FileIo, "rt_api_str_cmp_i_w", "case-insensitive order";
    "shlwapi": "StrCmpNA" => FileIo, "rt_api_str_cmp_n_a", "bounded comparison";
    "shlwapi": "StrCmpNW" => FileIo, "rt_api_str_cmp_n_w", "bounded comparison";
    "shlwapi": "StrCmpNIA" => FileIo, "rt_api_str_cmp_ni_a", "bounded case-insensitive comparison";
    "shlwapi": "StrCmpNIW" => FileIo, "rt_api_str_cmp_ni_w", "bounded case-insensitive comparison";
    "shlwapi": "StrChrA" => FileIo, "rt_api_str_chr_a", "strchr";
    "shlwapi": "StrChrW" => FileIo, "rt_api_str_chr_w", "wcschr";
    "shlwapi": "StrChrIA" => FileIo, "rt_api_str_chr_i_a", "case-insensitive strchr";
    "shlwapi": "StrChrIW" => FileIo, "rt_api_str_chr_i_w", "case-insensitive wcschr";
    "shlwapi": "StrRChrA" => FileIo, "rt_api_str_rchr_a", "last match before the end";
    "shlwapi": "StrRChrW" => FileIo, "rt_api_str_rchr_w", "last match before the end";
    "shlwapi": "StrStrA" => FileIo, "rt_api_str_str_a", "strstr";
    "shlwapi": "StrStrW" => FileIo, "rt_api_str_str_w", "wcsstr";
    "shlwapi": "StrStrIA" => FileIo, "rt_api_str_str_i_a", "case-insensitive strstr";
    "shlwapi": "StrStrIW" => FileIo, "rt_api_str_str_i_w", "case-insensitive wcsstr";
    "shlwapi": "StrDupA" => FileIo, "rt_api_str_dup_a", "LocalAlloc'd copy";
    "shlwapi": "StrDupW" => FileIo, "rt_api_str_dup_w", "LocalAlloc'd copy";
    "shlwapi": "StrToIntExA" => FileIo, "rt_api_str_to_int_ex_a", "decimal, or hex with STIF_SUPPORT_HEX";
    "shlwapi": "StrToIntExW" => FileIo, "rt_api_str_to_int_ex_w", "decimal, or hex with STIF_SUPPORT_HEX";
    "shlwapi": "StrToIntA" => FileIo, "rt_api_str_to_int_a", "decimal";
    "shlwapi": "StrToIntW" => FileIo, "rt_api_str_to_int_w", "decimal";
    "shlwapi": "StrSpnA" => FileIo, "rt_api_str_spn_a", "prefix length";
    "shlwapi": "StrSpnW" => FileIo, "rt_api_str_spn_w", "prefix length";
    "shlwapi": "StrCSpnA" => FileIo, "rt_api_str_cspn_a", "prefix length";
    "shlwapi": "StrCSpnW" => FileIo, "rt_api_str_cspn_w", "prefix length";
    "shlwapi": "StrCmpLogicalW" => FileIo, "rt_api_str_cmp_logical_w", "numbers by value, as Explorer sorts";
    "shlwapi": "StrCmpICA" => FileIo, "rt_api_str_cmp_ic_a", "ASCII case folding";
    "shlwapi": "StrCmpICW" => FileIo, "rt_api_str_cmp_ic_w", "simple case folding";
    "shlwapi": "SHStrDupA" => FileIo, "rt_api_sh_str_dup_a", "CoTaskMemAlloc'd UTF-16 copy";
    "shlwapi": "SHStrDupW" => FileIo, "rt_api_sh_str_dup_w", "CoTaskMemAlloc'd UTF-16 copy";
    "shlwapi": "UrlCreateFromPathA" => FileIo, "rt_api_url_create_from_path_a", "file:/// URLs";
    "shlwapi": "UrlCreateFromPathW" => FileIo, "rt_api_url_create_from_path_w", "file:/// URLs";
    "shlwapi": "UrlIsA" => FileIo, "rt_api_url_is_a", "scheme, file URL, directory, query";
    "shlwapi": "UrlIsW" => FileIo, "rt_api_url_is_w", "scheme, file URL, directory, query";
    "shlwapi": "StrFormatByteSizeEx" => FileIo, "rt_api_str_format_byte_size_ex", "rounded or truncated";
    "shlwapi": "StrCpyW" => FileIo, "rt_api_str_cpy_w", "wcscpy";
    "shlwapi": "StrCpyNW" => FileIo, "rt_api_str_cpy_n_w", "bounded copy, always terminated";
    "shlwapi": "StrCatW" => FileIo, "rt_api_str_cat_w", "wcscat";
    "shlwapi": "StrNCatA" => FileIo, "rt_api_str_n_cat_a", "bounded append";
    "shlwapi": "StrNCatW" => FileIo, "rt_api_str_n_cat_w", "bounded append";
    "shlwapi": "StrCatBuffA" => FileIo, "rt_api_str_cat_buff_a", "append within the buffer size";
    "shlwapi": "StrCatBuffW" => FileIo, "rt_api_str_cat_buff_w", "append within the buffer size";
    "shlwapi": "StrTrimA" => FileIo, "rt_api_str_trim_a", "trim characters from both ends";
    "shlwapi": "StrTrimW" => FileIo, "rt_api_str_trim_w", "trim characters from both ends";
    "shlwapi": "StrFormatByteSizeA" => FileIo, "rt_api_str_format_byte_size_a", "1.20 KB style sizes";
    "shlwapi": "StrFormatByteSize64A" => FileIo, "rt_api_str_format_byte_size64_a", "1.20 KB style sizes";
    "shlwapi": "StrFormatByteSizeW" => FileIo, "rt_api_str_format_byte_size_w", "1.20 KB style sizes";
    "shlwapi": "StrRetToBufW" => FileIo, "rt_api_str_ret_to_buf_w", "STRRET to a UTF-16 buffer";
    "shlwapi": "ColorRGBToHLS" => FileIo, "rt_api_color_rgb_to_hls", "RGB to 0-240 HLS";
    "shlwapi": "ColorHLSToRGB" => FileIo, "rt_api_color_hls_to_rgb", "0-240 HLS to RGB";
    "shlwapi": "ColorAdjustLuma" => FileIo, "rt_api_color_adjust_luma", "shift the HLS luminance";
    "kernel32": "PathCchCombineEx" => FileIo, "rt_api_path_cch_combine_ex", "join and canonicalize";
    "kernel32": "PathCchCombine" => FileIo, "rt_api_path_cch_combine", "join and canonicalize";
    "kernel32": "PathCchAppendEx" => FileIo, "rt_api_path_cch_append_ex", "join and canonicalize in place";
    "kernel32": "PathCchAppend" => FileIo, "rt_api_path_cch_append", "join and canonicalize in place";
    "kernel32": "PathCchAddBackslashEx" => FileIo, "rt_api_path_cch_add_backslash_ex", "append \\ within the buffer";
    "kernel32": "PathCchAddBackslash" => FileIo, "rt_api_path_cch_add_backslash", "append \\ within the buffer";
    "kernel32": "PathCchRemoveBackslashEx" => FileIo, "rt_api_path_cch_remove_backslash_ex", "drop a trailing \\ except on roots";
    "kernel32": "PathCchRemoveBackslash" => FileIo, "rt_api_path_cch_remove_backslash", "drop a trailing \\ except on roots";
    "kernel32": "PathCchRemoveFileSpec" => FileIo, "rt_api_path_cch_remove_file_spec", "cut the last component";
    "kernel32": "PathCchFindExtension" => FileIo, "rt_api_path_cch_find_extension", "last dot of the last component";
    "kernel32": "PathCchAddExtension" => FileIo, "rt_api_path_cch_add_extension", "append an extension";
    "kernel32": "PathCchRemoveExtension" => FileIo, "rt_api_path_cch_remove_extension", "cut at the extension";
    "kernel32": "PathCchRenameExtension" => FileIo, "rt_api_path_cch_rename_extension", "replace the extension";
    "kernel32": "PathCchCanonicalizeEx" => FileIo, "rt_api_path_cch_canonicalize_ex", "resolve . and ..";
    "kernel32": "PathCchCanonicalize" => FileIo, "rt_api_path_cch_canonicalize", "resolve . and ..";
    "kernel32": "PathCchSkipRoot" => FileIo, "rt_api_path_cch_skip_root", "text after the root";
    "kernel32": "PathCchStripToRoot" => FileIo, "rt_api_path_cch_strip_to_root", "keep the root";
    "kernel32": "PathCchStripPrefix" => FileIo, "rt_api_path_cch_strip_prefix", "drop \\\\?\\";
    "kernel32": "PathCchIsRoot" => FileIo, "rt_api_path_cch_is_root", "root check";
    "kernel32": "PathAllocCombine" => FileIo, "rt_api_path_alloc_combine", "LocalAlloc'd join";
    "kernel32": "PathAllocCanonicalize" => FileIo, "rt_api_path_alloc_canonicalize", "LocalAlloc'd canonical path";

    // --- oleaut32 BSTRs and VARIANTs, ole32 COM basics ---
    "oleaut32": "GetErrorInfo" => SystemInfo, "rt_api_get_error_info", "S_FALSE: no error object";
    "oleaut32": "LoadTypeLib" => SystemInfo, "rt_api_load_type_lib", "TYPE_E_CANTLOADLIBRARY: no type library reader";
    "oleaut32": "LoadTypeLibEx" => SystemInfo, "rt_api_load_type_lib_ex", "TYPE_E_CANTLOADLIBRARY: no type library reader";
    "ole32": "CoRegisterMessageFilter" => SystemInfo, "rt_api_co_register_message_filter", "per-thread filter, swapped";
    "oleaut32": "SysAllocString" => SystemInfo, "rt_api_sys_alloc_string", "length-prefixed UTF-16 block";
    "oleaut32": "SysAllocStringLen" => SystemInfo, "rt_api_sys_alloc_string_len", "length-prefixed UTF-16 block";
    "oleaut32": "SysAllocStringByteLen" => SystemInfo, "rt_api_sys_alloc_string_byte_len", "length-prefixed byte block";
    "oleaut32": "SysReAllocString" => SystemInfo, "rt_api_sys_realloc_string", "new BSTR, old one freed";
    "oleaut32": "SysReAllocStringLen" => SystemInfo, "rt_api_sys_realloc_string_len", "new BSTR, old one freed";
    "oleaut32": "SysFreeString" => SystemInfo, "rt_api_sys_free_string", "free the BSTR block";
    "oleaut32": "SysStringLen" => SystemInfo, "rt_api_sys_string_len", "length prefix / 2";
    "oleaut32": "SysStringByteLen" => SystemInfo, "rt_api_sys_string_byte_len", "length prefix";
    "oleaut32": "VariantInit" => SystemInfo, "rt_api_variant_init", "vt = VT_EMPTY";
    "oleaut32": "VariantClear" => SystemInfo, "rt_api_variant_clear", "free the BSTR or Release the object";
    "ole32": "PropVariantClear" => SystemInfo, "rt_api_prop_variant_clear", "free strings, blobs, vectors; Release objects";
    "oleaut32": "VariantCopy" => SystemInfo, "rt_api_variant_copy", "copy the BSTR or AddRef the object";
    "oleaut32": "SafeArrayCreateVector" => SystemInfo, "rt_api_safe_array_create_vector", "descriptor and data in one heap block";
    "oleaut32": "SafeArrayPutElement" => SystemInfo, "rt_api_safe_array_put_element", "copy, AddRef or VariantCopy into the element";
    "oleaut32": "SafeArrayDestroy" => SystemInfo, "rt_api_safe_array_destroy", "release the elements, free the block";
    "ole32": "CoInitialize" => SystemInfo, "rt_api_co_initialize", "per-thread COM init count";
    "ole32": "CoInitializeEx" => SystemInfo, "rt_api_co_initialize_ex", "per-thread COM init count";
    "ole32": "CoLockObjectExternal" => SystemInfo, "rt_api_co_lock_object_external", "a strong reference per lock";
    "ole32": "CoUninitialize" => SystemInfo, "rt_api_co_uninitialize", "per-thread COM init count";
    "combase": "RoInitialize" => SystemInfo, "rt_api_ro_initialize", "the COM apartment count";
    "combase": "RoUninitialize" => SystemInfo, "rt_api_ro_uninitialize", "the COM apartment count";
    "combase": "RoActivateInstance" => SystemInfo, "rt_api_ro_activate_instance", "REGDB_E_CLASSNOTREG, no runtime classes";
    "combase": "RoGetActivationFactory" => SystemInfo, "rt_api_ro_get_activation_factory", "REGDB_E_CLASSNOTREG, no runtime classes";
    "ole32": "CoCreateInstance" => SystemInfo, "rt_api_co_create_instance", "REGDB_E_CLASSNOTREG: no COM servers";
    "ole32": "CoTaskMemAlloc" => SystemInfo, "rt_api_co_task_mem_alloc", "heap block";
    "ole32": "CoTaskMemRealloc" => SystemInfo, "rt_api_co_task_mem_realloc", "heap block";
    "ole32": "CoTaskMemFree" => SystemInfo, "rt_api_co_task_mem_free", "heap block";
    "ole32": "CLSIDFromProgID" => SystemInfo, "rt_api_clsid_from_prog_id", "CO_E_CLASSSTRING: no registered ProgIDs";
    "ole32": "StringFromGUID2" => SystemInfo, "rt_api_string_from_guid2", "{XXXXXXXX-...} text";
    "ole32": "CoCreateGuid" => SystemInfo, "rt_api_co_create_guid", "arc4random_buf version 4 GUID";

    // --- normaliz IDN ---
    "normaliz": "IdnToAscii" => Locale, "rt_api_idn_to_ascii", "UTS #46 mapping, NFC and Punycode";
    "normaliz": "IdnToUnicode" => Locale, "rt_api_idn_to_unicode", "Punycode decoding with UTS #46 checks";
    "normaliz": "IdnToNameprepUnicode" => Locale, "rt_api_idn_to_nameprep_unicode", "UTS #46 mapping and NFC";
    "kernel32": "IdnToAscii" => Locale, "rt_api_idn_to_ascii", "UTS #46 mapping, NFC and Punycode";
    "kernel32": "IdnToUnicode" => Locale, "rt_api_idn_to_unicode", "Punycode decoding with UTS #46 checks";
    "kernel32": "IdnToNameprepUnicode" => Locale, "rt_api_idn_to_nameprep_unicode", "UTS #46 mapping and NFC";
    // --- wldap32 LDAP ---
    "wldap32": "ldap_init" | "ldap_initA" => Sockets, "rt_api_ldap_init", "LDAP session, connected on first use";
    "wldap32": "ldap_initW" => Sockets, "rt_api_ldap_init_w", "LDAP session, connected on first use";
    "wldap32": "ldap_sslinit" | "ldap_sslinitA" => Sockets, "rt_api_ldap_sslinit", "LDAP session; ldaps fails with LDAP_NOT_SUPPORTED (no TLS)";
    "wldap32": "ldap_sslinitW" => Sockets, "rt_api_ldap_sslinit_w", "LDAP session; ldaps fails with LDAP_NOT_SUPPORTED (no TLS)";
    "wldap32": "ldap_set_option" | "ldap_set_optionW" => Sockets, "rt_api_ldap_set_option", "session and default options";
    "wldap32": "ldap_simple_bind_s" | "ldap_simple_bind_sA" => Sockets, "rt_api_ldap_simple_bind_s", "BER BindRequest (simple) over TCP";
    "wldap32": "ldap_simple_bind_sW" => Sockets, "rt_api_ldap_simple_bind_s_w", "BER BindRequest (simple) over TCP";
    "wldap32": "ldap_bind_s" | "ldap_bind_sA" => Sockets, "rt_api_ldap_bind_s", "simple bind; Negotiate with no credentials binds anonymously";
    "wldap32": "ldap_bind_sW" => Sockets, "rt_api_ldap_bind_s_w", "simple bind; Negotiate with no credentials binds anonymously";
    "wldap32": "ldap_search_s" | "ldap_search_sA" => Sockets, "rt_api_ldap_search_s", "BER SearchRequest with an RFC 4515 filter";
    "wldap32": "ldap_search_sW" => Sockets, "rt_api_ldap_search_s_w", "BER SearchRequest with an RFC 4515 filter";
    "wldap32": "ldap_first_entry" => Sockets, "rt_api_ldap_first_entry", "walk the LDAPMessage chain";
    "wldap32": "ldap_next_entry" => Sockets, "rt_api_ldap_next_entry", "walk the LDAPMessage chain";
    "wldap32": "ldap_get_dn" | "ldap_get_dnA" => Sockets, "rt_api_ldap_get_dn", "copy of the entry's DN";
    "wldap32": "ldap_get_dnW" => Sockets, "rt_api_ldap_get_dn_w", "copy of the entry's DN";
    "wldap32": "ldap_first_attribute" | "ldap_first_attributeA" => Sockets, "rt_api_ldap_first_attribute", "BerElement attribute iterator";
    "wldap32": "ldap_first_attributeW" => Sockets, "rt_api_ldap_first_attribute_w", "BerElement attribute iterator";
    "wldap32": "ldap_next_attribute" | "ldap_next_attributeA" => Sockets, "rt_api_ldap_next_attribute", "BerElement attribute iterator";
    "wldap32": "ldap_next_attributeW" => Sockets, "rt_api_ldap_next_attribute_w", "BerElement attribute iterator";
    "wldap32": "ldap_get_values_len" | "ldap_get_values_lenA" => Sockets, "rt_api_ldap_get_values_len", "berval array in one block";
    "wldap32": "ldap_get_values_lenW" => Sockets, "rt_api_ldap_get_values_len_w", "berval array in one block";
    "wldap32": "ldap_value_free_len" => Sockets, "rt_api_ldap_value_free_len", "free";
    "wldap32": "ldap_memfree" | "ldap_memfreeA" | "ldap_memfreeW" => Sockets, "rt_api_ldap_memfree", "free";
    "wldap32": "ber_free" => Sockets, "rt_api_ber_free", "free the attribute iterator";
    "wldap32": "ldap_msgfree" => Sockets, "rt_api_ldap_msgfree", "free the LDAPMessage chain";
    "wldap32": "ldap_err2string" | "ldap_err2stringA" => Sockets, "rt_api_ldap_err2string", "wldap32 message strings";
    "wldap32": "ldap_err2stringW" => Sockets, "rt_api_ldap_err2string_w", "wldap32 message strings";
    "wldap32": "ldap_unbind_s" => Sockets, "rt_api_ldap_unbind_s", "UnbindRequest, close the socket";
    "wldap32": "LdapGetLastError" => Sockets, "rt_api_ldap_get_last_error", "thread's last LDAP code";
    "wldap32": "LdapMapErrorToWin32" => Sockets, "rt_api_ldap_map_error_to_win32", "LDAP code to Win32 error";

    // --- Loader, shell and the user32 string helpers ---
    "kernel32": "LoadLibraryExA" => DynamicLoader, "rt_api_load_library_ex_a", "statically linked module handle or NULL";
    "kernel32": "LoadLibraryExW" => DynamicLoader, "rt_api_load_library_ex_w", "statically linked module handle or NULL";
    "shell32": "ShellExecuteA" => Process, "rt_api_shell_execute_a", "posix_spawn open / xdg-open";
    "shell32": "ShellExecuteW" => Process, "rt_api_shell_execute_w", "posix_spawn open / xdg-open";
    "shell32": "ShellExecuteExW" => Process, "rt_api_shell_execute_ex_w", "open(1) for documents, CreateProcess for programs";
    "wininet": "InternetCrackUrlW" => Sockets, "rt_api_internet_crack_url_w", "URL parser with wininet's rules";
    "sensapi": "IsNetworkAlive" => Sockets, "rt_api_is_network_alive", "getifaddrs(3)";
    "sensapi": "IsDestinationReachableW" => Sockets, "rt_api_is_destination_reachable_w", "getaddrinfo(3) + route check";
    "wintrust": "WinVerifyTrust" => Security, "rt_api_win_verify_trust", "no Authenticode: NOSIGNATURE / SUBJECT_NOT_TRUSTED";
    "user32": "CharUpperA" => Direct, "rt_api_char_upper_a", "ASCII upper-casing in place";
    "user32": "CharUpperW" => Direct, "rt_api_char_upper_w", "ASCII upper-casing in place";
    "user32": "CharLowerA" => Direct, "rt_api_char_lower_a", "ASCII lower-casing in place";
    "user32": "CharLowerW" => Direct, "rt_api_char_lower_w", "ASCII lower-casing in place";
    "user32": "CharUpperBuffA" => Direct, "rt_api_char_upper_buff_a", "ASCII upper-casing of n characters";
    "user32": "CharUpperBuffW" => Direct, "rt_api_char_upper_buff_w", "ASCII upper-casing of n characters";
    "user32": "CharLowerBuffA" => Direct, "rt_api_char_lower_buff_a", "ASCII lower-casing of n characters";
    "user32": "CharLowerBuffW" => Direct, "rt_api_char_lower_buff_w", "ASCII lower-casing of n characters";

    // --- Console programs: user32 and shell32 helpers, DLL directories, netapi32 ---
    "user32": "wsprintfA" => SystemInfo, "rt_api_wsprintf_a", "user32 format rules, 1024 characters";
    "user32": "wsprintfW" => SystemInfo, "rt_api_wsprintf_w", "user32 format rules, 1024 characters";
    "user32": "wvsprintfA" => SystemInfo, "rt_api_wvsprintf_a", "user32 format rules, 1024 characters";
    "user32": "wvsprintfW" => SystemInfo, "rt_api_wvsprintf_w", "user32 format rules, 1024 characters";
    "user32": "CharPrevExA" => Direct, "rt_api_char_prev_ex_a", "one byte back (UTF-8 has no lead bytes)";
    "user32": "CharNextExA" => Direct, "rt_api_char_next_ex_a", "one byte on, stopping at the NUL";
    "user32": "WaitForInputIdle" => Process, "rt_api_wait_for_input_idle", "0 at once: native children have no message queue";
    "kernel32": "AddDllDirectory" => FileIo, "rt_api_add_dll_directory", "checked and recorded; every DLL is linked in";
    "kernel32": "RemoveDllDirectory" => FileIo, "rt_api_remove_dll_directory", "drop a recorded directory";
    "kernel32": "SetDefaultDllDirectories" => FileIo, "rt_api_set_default_dll_directories", "checked and recorded";
    "kernel32": "SetDllDirectoryA" => FileIo, "rt_api_set_dll_directory_a", "checked and recorded";
    "kernel32": "SetDllDirectoryW" => FileIo, "rt_api_set_dll_directory_w", "checked and recorded";
    "kernel32": "GetDllDirectoryA" => FileIo, "rt_api_get_dll_directory_a", "the recorded SetDllDirectory path";
    "kernel32": "GetDllDirectoryW" => FileIo, "rt_api_get_dll_directory_w", "the recorded SetDllDirectory path";
    "netapi32": "NetGetDCName" => Security, "rt_api_net_get_dc_name", "NERR_DCNotFound: no domain";
    "netapi32": "NetUserGetInfo" => Security, "rt_api_net_user_get_info", "the current user from getpwuid";
    "netapi32": "NetApiBufferFree" => Security, "rt_api_net_api_buffer_free", "free the result block";
    "mpr": "WNetOpenEnumA" | "WNetOpenEnumW" | "WNetAddConnection2A" | "WNetAddConnection2W" | "WNetAddConnection3W" | "WNetCancelConnection2W" | "WNetGetConnectionA" | "WNetGetConnectionW" | "WNetGetUniversalNameW" | "WNetGetResourceParentW" | "WNetGetResourceInformationW" | "WNetGetProviderNameW" | "WNetConnectionDialog1A" | "WNetConnectionDialog1W" | "WNetDisconnectDialog" | "WNetGetUserW" => Security, "rt_api_wnet_no_network", "ERROR_NO_NETWORK: no Windows network provider";
    "mpr": "WNetEnumResourceA" | "WNetEnumResourceW" | "WNetCloseEnum" => Security, "rt_api_wnet_bad_handle", "ERROR_INVALID_HANDLE: no enumeration opens";
    "mpr": "WNetGetLastErrorW" => Security, "rt_api_wnet_get_last_error_w", "no extended error";
    "kernel32": "DisableThreadLibraryCalls" => Direct, "rt_api_disable_thread_library_calls", "no DLL_THREAD_* for that DllMain";
    "iphlpapi": "GetIfTable2" => Sockets, "rt_api_get_if_table2", "if_nameindex + getifaddrs as MIB_IF_ROW2";
    "iphlpapi": "GetIfTable2Ex" => Sockets, "rt_api_get_if_table2_ex", "if_nameindex + getifaddrs as MIB_IF_ROW2";
    "iphlpapi": "FreeMibTable" => Sockets, "rt_api_free_mib_table", "free the table block";
    "iphlpapi": "ConvertInterfaceLuidToNameW" => Sockets, "rt_api_convert_interface_luid_to_name_w", "host interface name";
    "iphlpapi": "ConvertInterfaceLuidToNameA" => Sockets, "rt_api_convert_interface_luid_to_name_a", "host interface name";
    "iphlpapi": "ConvertInterfaceNameToLuidW" => Sockets, "rt_api_convert_interface_name_to_luid_w", "host interface by name";
    "iphlpapi": "ConvertInterfaceIndexToLuid" => Sockets, "rt_api_convert_interface_index_to_luid", "host interface by index";
    "iphlpapi": "ConvertInterfaceLuidToIndex" => Sockets, "rt_api_convert_interface_luid_to_index", "host interface index";
    "rpcrt4": "UuidToStringW" => Security, "rt_api_uuid_to_string_w", "lower-case UUID string";
    "rpcrt4": "UuidToStringA" => Security, "rt_api_uuid_to_string_a", "lower-case UUID string";
    "rpcrt4": "UuidFromStringW" => Security, "rt_api_uuid_from_string_w", "parse the 36-character form";
    "rpcrt4": "UuidFromStringA" => Security, "rt_api_uuid_from_string_a", "parse the 36-character form";
    "rpcrt4": "UuidCreate" => Security, "rt_api_uuid_create", "random version 4 UUID";
    "rpcrt4": "RpcStringFreeW" | "RpcStringFreeA" => Security, "rt_api_rpc_string_free", "free and clear the string";
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::lookup_api;
    use rosettost_pe::ImportSymbol;

    #[test]
    fn ws2_32_ordinals_resolve_to_named_lowerings() {
        for (ord, name) in [
            (19u16, "send"),
            (111, "WSAGetLastError"),
            (115, "WSAStartup"),
        ] {
            assert_eq!(ordinal_name("ws2_32.dll", ord), Some(name));
        }
        assert_eq!(ordinal_name("kernel32.dll", 19), None);
        assert_eq!(ordinal_name("ws2_32.dll", 9999), None);
    }

    #[test]
    fn every_catalog_entry_resolves_through_lookup_api() {
        for (dll, name) in all_entries() {
            let spec = lookup_api(dll, &ImportSymbol::ByName(name.to_string()))
                .unwrap_or_else(|| panic!("{dll}!{name} does not resolve"));
            assert!(spec.lowering_symbol.starts_with("rt_api_"), "{dll}!{name}");
        }
    }

    #[test]
    fn ws2_32_ordinal_imports_resolve_to_socket_lowerings() {
        for (dll, ord, sym) in [
            ("ws2_32.dll", 19u16, "rt_api_ws_send"),
            ("ws2_32.dll", 16, "rt_api_ws_recv"),
            ("ws2_32.dll", 111, "rt_api_ws_get_last_error"),
            ("ws2_32.dll", 115, "rt_api_ws_startup"),
            ("ws2_32.dll", 151, "rt_api_ws_fd_isset"),
            ("wsock32.dll", 3, "rt_api_ws_closesocket"),
        ] {
            let spec = lookup_api(dll, &ImportSymbol::ByOrdinal(ord))
                .unwrap_or_else(|| panic!("{dll}#{ord} does not resolve"));
            assert_eq!(spec.lowering_symbol, sym, "{dll}#{ord}");
        }
        for ord in 1u16..=151 {
            if let Some(name) = ordinal_name("ws2_32.dll", ord) {
                assert!(
                    lookup_api("ws2_32.dll", &ImportSymbol::ByOrdinal(ord)).is_some(),
                    "ws2_32#{ord} ({name}) has no lowering"
                );
            }
        }
    }

    #[test]
    fn oleaut32_ordinal_imports_resolve_to_bstr_and_variant_lowerings() {
        for (ord, sym) in [
            (2u16, "rt_api_sys_alloc_string"),
            (3, "rt_api_sys_realloc_string"),
            (4, "rt_api_sys_alloc_string_len"),
            (5, "rt_api_sys_realloc_string_len"),
            (6, "rt_api_sys_free_string"),
            (7, "rt_api_sys_string_len"),
            (8, "rt_api_variant_init"),
            (9, "rt_api_variant_clear"),
            (10, "rt_api_variant_copy"),
            (149, "rt_api_sys_string_byte_len"),
            (150, "rt_api_sys_alloc_string_byte_len"),
        ] {
            let spec = lookup_api("oleaut32.dll", &ImportSymbol::ByOrdinal(ord))
                .unwrap_or_else(|| panic!("oleaut32#{ord} does not resolve"));
            assert_eq!(spec.lowering_symbol, sym, "oleaut32#{ord}");
        }
        assert!(lookup_api("oleaut32.dll", &ImportSymbol::ByOrdinal(1)).is_none());
        assert!(lookup_api("ole32.dll", &ImportSymbol::ByOrdinal(2)).is_none());
    }

    #[test]
    fn wldap32_imports_resolve_as_cdecl_on_x86() {
        for name in [
            "ldap_init",
            "ldap_search_s",
            "ldap_err2string",
            "ber_free",
            "ldap_get_values_lenW",
        ] {
            let sym = ImportSymbol::ByName(name.into());
            let spec = lookup_api("wldap32.dll", &sym).unwrap_or_else(|| panic!("{name}"));
            assert!(
                crate::lookup_api_for_arch(rosettost_pe::Architecture::X86, "wldap32.dll", &sym)
                    .is_some(),
                "{name} on x86"
            );
            // wldap32 exports are cdecl (LDAPAPI): the caller pops their arguments itself, so
            // the call site pops nothing more.
            assert!(crate::x86_adapter_is_cdecl(spec.lowering_symbol), "{name}");
        }
    }

    #[test]
    fn load_library_ex_has_its_own_lowerings() {
        for (name, sym) in [
            ("LoadLibraryExA", "rt_api_load_library_ex_a"),
            ("LoadLibraryExW", "rt_api_load_library_ex_w"),
        ] {
            let spec = lookup_api("kernel32.dll", &ImportSymbol::ByName(name.into())).unwrap();
            assert_eq!(spec.lowering_symbol, sym);
        }
    }

    #[test]
    fn api_set_dlls_fold_into_kernel32() {
        let spec = lookup_api(
            "api-ms-win-core-synch-l1-2-0.dll",
            &ImportSymbol::ByName("WaitOnAddress".into()),
        )
        .unwrap();
        assert_eq!(spec.lowering_symbol, "rt_api_wait_on_address");
    }

    #[test]
    fn combase_and_the_com_api_set_find_the_ole32_com_basics() {
        for dll in ["combase.dll", "api-ms-win-core-com-l1-1-0.dll"] {
            let spec = lookup_api(dll, &ImportSymbol::ByName("CoTaskMemFree".into()))
                .unwrap_or_else(|| panic!("{dll}"));
            assert_eq!(spec.lowering_symbol, "rt_api_co_task_mem_free");
            // and the COM basics the GUI catalog lowers
            for (name, sym) in [
                ("CoGetMalloc", "rt_api_co_get_malloc"),
                ("CoSetProxyBlanket", "rt_api_co_set_proxy_blanket"),
            ] {
                let spec = lookup_api(dll, &ImportSymbol::ByName(name.into()))
                    .unwrap_or_else(|| panic!("{dll}!{name}"));
                assert_eq!(spec.lowering_symbol, sym);
            }
        }
        // The other core API sets still fold into kernel32.
        assert!(
            lookup_api(
                "api-ms-win-core-handle-l1-1-0.dll",
                &ImportSymbol::ByName("CompareObjectHandles".into())
            )
            .is_some()
        );
    }

    #[test]
    fn the_c_language_handler_resolves_from_kernel32_and_ntdll() {
        // Older MinGW import libraries bind __C_specific_handler to kernel32 (Lua's and Perl's
        // official x64 builds do); ntdll exports it too.
        for dll in [
            "kernel32.dll",
            "ntdll.dll",
            "vcruntime140.dll",
            "msvcrt.dll",
        ] {
            let spec = lookup_api(dll, &ImportSymbol::ByName("__C_specific_handler".into()))
                .unwrap_or_else(|| panic!("{dll}"));
            assert_eq!(
                spec.lowering_symbol, "rt_api_crt_c_specific_handler",
                "{dll}"
            );
        }
    }

    #[test]
    fn get_error_info_resolves_by_name_and_ordinal() {
        for sym in [
            ImportSymbol::ByName("GetErrorInfo".into()),
            ImportSymbol::ByOrdinal(200),
        ] {
            let spec = lookup_api("oleaut32.dll", &sym).unwrap();
            assert_eq!(spec.lowering_symbol, "rt_api_get_error_info");
        }
    }
}
