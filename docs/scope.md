# Rosettost scope

Rosettost is a static ahead-of-time translator that converts Windows PE applications for x64, ARM64 and x86 (32-bit) into standalone native Apple Silicon macOS `.app` bundles. Converted apps run natively on Apple Silicon without a virtual machine, CPU emulator, Wine or recreated Windows DLLs, because Rosettost lowers Windows API calls into native macOS POSIX, Foundation, AppKit and CoreGraphics calls at conversion time.

## Product shape

Rosettost ships in two layers built in order:

1. A Rust command-line tool (`rosettost`) that inspects PE binaries, produces a pre-flight compatibility report, lifts machine code and lowers Windows API calls into C and Objective-C, compiles the output with Apple Clang (`clang -O2`) and packages a signed Apple Silicon `.app` bundle.
2. A native SwiftUI macOS app that wraps the CLI for drag-and-drop conversion and optional double-click `.exe` handling once the CLI engine converts real apps reliably.

## API lowering rules

Every Windows API import follows one of two paths at conversion time:

- **Direct inline lowering.** Stateless calls such as `Sleep`, `ExitProcess`, `GetTickCount64`, `GetCurrentProcessId` and standard C runtime functions are emitted directly as native macOS calls at the call site.
- **Minimal per-feature native glue.** Stateful Windows concepts that have no single macOS equivalent (`HANDLE` tables, `WaitForMultipleObjects`, UTF-16 `C:\` path mapping, Win32 `HWND` message loops on AppKit's `NSRunLoop` and the Windows Registry) compile only the small native macOS helper functions required by the imports the binary actually uses straight into the output binary.

No compatibility runtime, fake Windows DLL or Wine prefix is shipped.

## macOS path and Registry mapping

Converted apps see the Mac's own file system, with no sandbox and no private drive. Drive `C:` is the Mac's root folder, so a Windows path names the same file a Mac path does, and the app can read and write whatever the user can:

| Windows location | macOS target |
|---|---|
| `C:\` | `/` |
| `C:\Users\you\Documents\notes.txt` | `/Users/you/Documents/notes.txt` |
| Relative paths and the current directory | The folder the app was started from |
| `GetModuleFileName` | The real path of the executable, as `C:\...` |
| `GetTempPath` | `$TMPDIR` (or `/tmp`), as `C:\...` |
| `HKCU\Software\...` | `NSUserDefaults` / plist in `~/Library/Preferences/` |
| `GetWindowsDirectory` / `GetSystemDirectory` | `/usr` and `/usr/lib`, as `C:\usr` and `C:\usr\lib` (read-only system folders, as on Windows) |
| `GetUserProfileDirectory` | `$HOME`, as `C:\...` |
| Named pipes `\\.\pipe\name` | Unix domain sockets in `/tmp/rosettost-pipes-<uid>/` |
| Named pagefile-backed file mappings | POSIX shared memory objects (`shm_open`), shared with other converted apps |
| `PATH` and `PATHEXT` | The Mac's `PATH` as a Windows list (`/usr/bin:/bin` is `C:\usr\bin;C:\bin`), and `PATHEXT` is `.COM;.EXE;.BAT;.CMD` when the Mac has none |
| `CreateProcess` | Native Mac programs found on `PATH` (a native `tool` also answers for `tool.exe`). The program's own `.exe` starts the converted program again, with its inheritable handles and file mappings; other Windows `.exe` files fail with `ERROR_BAD_EXE_FORMAT` |

Mac paths such as `/Users/you/file.txt` work too, because `\` and `/` both separate and a path starting with one is relative to the root of `C:`. Other drive letters and network paths (`\\server\share`) fail with the usual Windows errors.

### PATH and finding programs

Windows programs split `PATH` at `;` and expect Windows folders in it, so every place the guest reads the environment shows it in that form: `GetEnvironmentVariable`, `GetEnvironmentStrings`, `ExpandEnvironmentStrings`, and the C runtime's `getenv`, `_wgetenv`, `_environ` and `_wenviron`. An empty entry becomes `.` and a relative one keeps its place. The process environment itself keeps the Mac form, because native libraries and native children read it. When the guest sets `PATH` (`SetEnvironmentVariable`, `_putenv`), the Mac form of the new list goes into the process environment, and entries that name no Mac folder (another drive, a network share) are left out of it, while the guest reads back exactly what it wrote. A native child started with an environment the guest built (a `CreateProcess` block, `_spawnve`, the C runtime's own copy) gets that environment with `PATH` converted back to the Mac form.

A Windows program becomes a native program without `.exe` when it is translated, so the guest's program searches treat a native executable `tool` as `tool.exe` too: `GetFileAttributes`, `GetFileAttributesEx` and `SearchPath` report `C:\bin\tool.exe` as existing when `/bin/tool` is a native executable file and no `/bin/tool.exe` exists, and `CreateProcess`, `_spawnvp` and `_execvp` start it. This is how a Rust program finds a native program by its bare name, because Rust's `Command` looks for `<folder>\<name>.exe` in each `PATH` folder and then starts that path. `CreateProcess` searches the program's folder, the current directory and then `PATH`, without the Windows and system folders, which hold no programs on a Mac.

### Suspended children and job objects

`posix_spawn` can't start a process suspended, so a child created with `CREATE_SUSPENDED` starts as the converted program itself, which waits on a pipe before any guest code runs. `ResumeThread` on the child's primary thread (or `NtResumeProcess` on its process) writes to the pipe, and the waiting process then becomes the real program with `execve`, keeping its process ID, arguments, environment and handles. `SuspendThread` and `NtSuspendProcess` on a running child send `SIGSTOP`, and the matching resume sends `SIGCONT`. If the parent ends without resuming the child, the child exits with code 1 instead of starting.

Job objects list the child processes assigned to them:

| Call | What it does |
|---|---|
| `AssignProcessToJobObject` | Adds a child this program started, or this program itself, after which the children it starts join the job too (unless `CREATE_BREAKAWAY_FROM_JOB` with a breakaway limit) |
| `QueryInformationJobObject` | Accounting (CPU times from `wait4` for ended members, from `/proc` or `proc_pid_rusage` for running ones), the limits, the process ID list |
| `SetInformationJobObject` | `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`, `ACTIVE_PROCESS`, `PRIORITY_CLASS`, the breakaway flags, `DIE_ON_UNHANDLED_EXCEPTION`, an `AFFINITY` of every CPU, and a completion port for the new-process, exit, active-process-zero and process-limit messages. Working set, CPU time, memory and scheduling limits fail with `ERROR_NOT_SUPPORTED`, because macOS can't apply them to another process |
| `TerminateJobObject`, `CloseHandle` | End the members with `SIGKILL`; the last handle to a kill-on-close job does too, also when this program exits |

A member's own children don't join its job, because the native process tree isn't followed, so ending a job ends only its direct members. A process belongs to one job at a time, as before Windows 8.

## The C runtime

Imports from `msvcrt.dll` (and the older `msvcr*.dll`), the UCRT (`ucrtbase.dll` and the `api-ms-win-crt-*-l1-1-0.dll` forwarders) and `vcruntime140.dll` are lowered onto the host C library. The catalog is `crates/rosettost-ir/src/crt_catalog.rs` and the glue is in `crates/rosettost-codegen/src/crt/`. The guest sees Windows types and values:

| Area | What the guest sees |
|---|---|
| Types | `wchar_t` is UTF-16, `long` is 32 bits, `time_t` is 64 bits, `struct tm` is nine `int`s, `_stat` and `_finddata` use the Windows layouts |
| `errno` | Windows numbers (`EAGAIN` is 11, `ENOTEMPTY` is 41) and Windows `strerror` text |
| Streams | msvcrt's public 48-byte `FILE`, with `stdin`/`stdout`/`stderr` at `&_iob[0..2]`; each one is backed by a host `FILE *` |
| Descriptors | Host file descriptors. msvcrt's `__pioinfo` table mirrors the ones the C runtime opens, and an entry whose handle the app sets to `INVALID_HANDLE_VALUE` (as Perl does after `closesocket`) is freed by `_close` and `fclose` without closing anything |
| `printf`/`scanf` | Microsoft size prefixes (`I64`, `I32`, `I`, `h`, `l` as 32 bits, `w`), `%S`/`%C`/`%Z`, `%s` wide in wide functions, `%n` refused unless `_set_printf_count_output` enables it, and each function's own truncation and return rules; msvcrt prints three-digit exponents, `1.#INF00` and 17 significant digits rounded half up, the UCRT follows its option bits |
| Startup and exit | `argv[0]` is the Windows path of the program, the environment is the CRT's own copy with case-insensitive names, and `exit` runs `atexit`/`_onexit` handlers last registered first |
| Locale | `"C"` and UTF-8 locales; in `"C"` a byte converts to the character of the same value, as on Windows, and `setlocale` refuses other locales |
| `setjmp`/`longjmp` | The x64 lifter emits a native `setjmp` in the calling function; `longjmp` into a function that has returned stops the app with a message |
| Processes | `system` and `_popen` use `/bin/sh -c`; `_spawn*` and `_exec*` run host programs or the program itself, so another Windows `.exe` fails with `ENOEXEC`. `_spawn*` returns a kernel32 process handle and joins its arguments into one command line, as msvcrt does |

Text mode does not translate `"\n"` to `"\r\n"` when writing, nor back when reading. A converted app is a Mac app, so it writes Mac text files, and a Windows text file it reads keeps its `"\r"` characters. Wide output to a stream in `_O_U16TEXT` or `ccs=UTF-16LE` mode writes UTF-16LE to files and pipes and UTF-8 to a terminal.

These parts are not done yet:

- `setjmp` in ARM64 guests and `setjmp` reached through a function pointer stop the app with a message.
- x86 guests: positional `printf` arguments (`%1$d`, the `_p` functions) stop the app with a message, and so does a `setjmp` reached through a function pointer.
- Without an invalid-parameter handler, Windows ends the process on an invalid CRT argument. Here the call returns the documented error instead.

## Exceptions

All three architectures get Windows exception handling with the Windows algorithms, working on the guest's own state. Lifted code keeps the real return addresses and saved registers on the guest stack, so guest frames look exactly as on Windows. The runtime is in `crates/rosettost-codegen/src/eh/`.

x64 and ARM64 unwind with the modules' `.pdata`: `UNWIND_INFO` on x64, and on ARM64 the `.xdata` unwind codes (prolog and epilog scopes, `save_next`, `end_c` fragments, the custom-stack codes), packed unwind data and `.pdata` link records. On ARM64 the establisher frame is the stack pointer at entry, a return address is looked up at the call before it (`ControlPcIsUnwound`), and funclets run with the nonvolatile registers of their frame, as on Windows.

| Part | What it does |
|---|---|
| ntdll primitives (x64, ARM64) | `RtlCaptureContext`, `RtlLookupFunctionEntry`, `RtlPcToFileHeader`, `RtlVirtualUnwind`, `RtlUnwind`/`RtlUnwindEx` (termination handlers, target unwind, collided unwinds), `RtlRestoreContext` (`setjmp` buffers and consolidation callbacks), `RtlAddFunctionTable` and `RtlCaptureStackBackTrace` |
| ntdll primitives (x86) | The `fs:[0]` chain of `EXCEPTION_REGISTRATION_RECORD`s: `RaiseException` calls each handler, `RtlUnwind` calls them again with `EH_UNWINDING` and unlinks them. Native code that calls a guest handler links a guard record for the call, as ntdll does, so nested exceptions and collided unwinds behave as on Windows. Exception records and contexts live in guest memory with 32-bit pointers |
| Dispatch | `RaiseException` and `RtlRaiseException` call vectored handlers, then frame handlers (with nested exceptions), then vectored continue handlers. With no handler, the top-level filter from `SetUnhandledExceptionFilter` runs. If it does not continue, the app prints the exception code and address and exits with the code, as Windows Error Reporting ends it |
| vcruntime (x64, ARM64) | `__C_specific_handler`, `__CxxFrameHandler3` (and `__CxxFrameHandler`, `__GSHandlerCheck_EH`), `__CxxFrameHandler4` (and `__GSHandlerCheck_EH4`) with the compressed `FuncInfo4` tables, `_CxxThrowException` and `_local_unwind` |
| C runtime (x86) | `_except_handler3`, `_except_handler4_common`, `_global_unwind2`, `_local_unwind2`, `_local_unwind4`, `__CxxFrameHandler`/`__CxxFrameHandler3` (with `FuncInfo` in eax), `_CxxThrowException` and `__current_exception` |
| Raised by translated code | `div`/`idiv` raise `EXCEPTION_INT_DIVIDE_BY_ZERO` or `EXCEPTION_INT_OVERFLOW`, `int3` raises `EXCEPTION_BREAKPOINT`, `ud2` raises `EXCEPTION_ILLEGAL_INSTRUCTION`. On ARM64, `brk #0xf000` (`__debugbreak`) raises `EXCEPTION_BREAKPOINT`, `brk #0xf004` (MSVC's divide check) `EXCEPTION_INT_DIVIDE_BY_ZERO` and `brk #0xf001` `STATUS_ASSERTION_FAILURE`. `__fastfail` (`int 0x29`, `brk #0xf003`) ends the process with `STATUS_STACK_BUFFER_OVERRUN` without running handlers, as Windows does |

Exceptions continue in functions whose C frame is still live (a GCC landing pad, an `__except` block, a catch continuation). The lifter finds those addresses in the exception data, decodes them, and gives the functions that contain them a native jump point at entry. Other functions pay nothing. On x64 and ARM64 the data is in `.pdata`: GCC's LSDA, scope tables, `FuncInfo`, `FuncInfo4`, and the `lea` (x64) or `adrp`/`add` (ARM64) a catch funclet returns its continuation with. x86 has no tables, so the lifter reads what the code registers: the scope tables and C++ handler thunks a function stores, the `mov eax, offset` its catch funclets return, and for MinGW the landing pads of the LSDAs in `.eh_frame`. MinGW i686 uses DWARF-2 unwinding, whose unwinder is libgcc guest code. Its `__builtin_eh_return` (a `ret` right after `mov esp, reg`) and the static CRT's `jmp` to an `__except` block or continuation reach the live frame that resumes at the target.

Limits:

- A host `SIGSEGV` or `SIGBUS` has no precise guest instruction, so it ends the app as an unhandled `EXCEPTION_ACCESS_VIOLATION` instead of reaching `__except` blocks or vectored handlers.
- An exception thrown in a guest callback that native glue calls (a `qsort` comparator, a window procedure) counts as unhandled there instead of unwinding into the code that called the API.
- `longjmp` from a statically linked MSVC CRT continues at its `setjmp` only if the lifter gave that call a resume point, which it does not do yet.
- On x64 and ARM64, the imported `longjmp` jumps straight to its `setjmp` and skips the `__finally` blocks and destructors of the frames it leaves, which MSVC's `longjmp` runs through `RtlUnwindEx`. On x86 it unwinds the `fs:[0]` chain back to the `setjmp` frame, as Windows does.
- `RtlRestoreContext` can continue at a context `RtlCaptureContext` took only when the capture was a direct call: a call through a function pointer gets no resume point, because giving one to every indirect call would put a jump point in most functions.
- ARM64 unwind codes for SVE state (`alloc_z`, `save_zreg`, `save_preg`) and the kernel-only custom stacks (`MSFT_OP_TRAP_FRAME`, `MSFT_OP_EC_CONTEXT`) stop the app with a message.
- `FuncInfo4` tables were checked against the x64 tables MSVC writes (Notepad++). ARM64 `FuncInfo4` reads IP offsets in bytes like x64, which no MSVC-built ARM64 test binary has confirmed yet.
- x86: the SAFESEH table and the cookies `_except_handler4` checks are not checked. The `/MT` path (the static CRT's own `_except_handler4` and `__CxxFrameHandler3`) has no test, because building one needs the MSVC CRT. MinGW's setjmp/longjmp-based (sjlj) exceptions are not handled, only DWARF-2.

## Unsupported APIs and binaries

Before generating code, `rosettost` runs a pre-flight audit of the input PE and any bundled DLLs. It reports every imported function as supported or unsupported and flags packed sections, encrypted payloads or unsupported executable formats. By default conversion fails clearly when unsupported imports exist, while `--allow-stubs` lets non-critical calls such as telemetry or crash reporters link with logging stubs. The audit also lifts the code and counts the instructions the lifter can't translate yet. Each one compiles to a runtime trap, so `inspect` reports `READY` only when there are none, and `convert` warns with the count and the most frequent mnemonics.

The long-term goal is full coverage across native Windows apps so nothing stays unsupported by the end of development. Early versions (`0.0.x-dev` and `0.1.0-alpha`) report unsupported APIs explicitly while coverage expands milestone by milestone.

## Limits of translating ahead of time

Rosettost translates the machine code a program contains when it is converted. Code that only exists once the program runs has no translation, so these programs stop with a message that says why, instead of crashing somewhere later.

### Code generated at run time

JIT compilers (V8 and Node.js, LuaJIT, the .NET and Java runtimes, PCRE2's regex JIT, browser JavaScript engines) write machine code into memory and then run it. That code has no translation, so every translated program runs under Windows' dynamic code policy (`ProcessDynamicCodePolicy` with `ProhibitDynamicCode`), the policy Windows applies to hardened processes such as browser sandboxes:

- `VirtualAlloc`, `VirtualAllocEx` and `VirtualProtect` refuse every `PAGE_EXECUTE*` protection with `ERROR_DYNAMIC_CODE_BLOCKED` (1655), and the memory keeps its old protection.
- `GetProcessMitigationPolicy(ProcessDynamicCodePolicy)` reports `ProhibitDynamicCode`.
- The first refusal prints one note on stderr:

  ```text
  [rosettost] note: the program asked for executable memory, which Windows' dynamic code policy (ProhibitDynamicCode) refuses; Rosettost applies it because code made at run time can't run
  ```

Programs that check for the policy, or whose JIT reports the failed allocation, fall back to interpreting: PCRE2's `pcre2_jit_compile` fails and its interpreter runs the pattern, as Notepad3 does for its hyperlink, color and occurrence highlighting. A program that executes code it generated anyway, through a file mapping viewed with `FILE_MAP_EXECUTE`, which the policy leaves alone, stops with this message and exit code 125:

```text
[rosettost trap] the program called code at 0x... that it wrote into executable memory while running, as a JIT compiler does. Rosettost translates a program's code before it runs, so code made at run time can't run.
```

`inspect` warns about it in advance (`runtime_code`) when the program imports `FlushInstructionCache`, which programs call after writing such code. The warning doesn't block the conversion, because many programs only generate code on some paths, or only when a CPU feature check passes. 32-bit x86 guests run in one read-write arena without page protections, so there the call ends with the general "indirect call target outside guest image" trap instead.

### Packed executables

A packed executable (UPX, MPRESS, ASPack, NsPack, Petite) keeps the real program compressed and unpacks it into memory when it starts, and a protector (VMProtect, Themida) encrypts or virtualizes it. `inspect` reports such a file as `BLOCKED` with the packer's name when its entry point is in a section with the name that packer gives its unpacking stub, and `convert` refuses it, naming the packed `.exe` or DLL. A section with such a name that doesn't hold the entry point (a program's own `.adata`, say) only gets a warning:

```text
app.exe is packed with UPX: its real code is unpacked into memory when it starts, so it can't be translated ahead of time. Unpack it first with `upx -d app.exe` and convert again
```

`upx -d app.exe` restores the original file, which converts like any other. Protected executables can't be converted. Self-extracting programs (PyInstaller one-file builds, installers) aren't detected: they write their real program and DLLs to disk when they start, and then fail when they load a DLL that wasn't linked in or start a Windows `.exe` (see the next section).

### DLLs and programs loaded at run time

`convert` links the DLLs the `.exe` imports, found next to it or with `--dll-dir`, and the ones passed with `--load-dll`. A DLL the program only loads by name isn't linked even when it sits next to the `.exe`, and neither is one it finds later or extracts at run time: `LoadLibrary` fails with `ERROR_MOD_NOT_FOUND`, as on Windows when the file is missing, and the program reports that the way it would on Windows. Python's and Perl's extension modules are this case, so pass them with `--load-dll` (see [What Rosettost runs](compatibility.md#console-apps)). Another Windows `.exe` can't be started either, because it would need its own translation: `CreateProcess` fails with `ERROR_BAD_EXE_FORMAT`.

### Executables without relocations

An x64 executable linked without relocations (`/fixed`, or an old MinGW build such as the official Lua 5.4 and Perl 5.32 ones) holds its own addresses as constants, and Windows always loads it at its preferred base. Rosettost does the same when that range is free. On a Mac a base below 4 GB never is: macOS reserves the low 4 GB of every 64-bit process, and an Apple silicon Mac doesn't run a program that shrinks that reservation. Such an image loads elsewhere, and the translator patches the addresses it finds:

- **In code:** memory operands with an absolute address, and immediates that `mov` or `push` puts somewhere (`mov r64, imm64`, `mov r32, imm32`, `push imm32`) whose value lies in the image. A `mov` into a 32-bit register keeps the whole 64-bit address, and so does a 32-bit `lea` with an absolute address, but only once the image has moved. Immediates in arithmetic, comparisons and masks (`imul`, `cmp`, `and`) stay numbers, and so does the base itself, since `0x400000` is also 4 MiB.
- **In data:** every 8-byte-aligned word whose value lies between the base and the end of the image, end included, in data sections and in the data that code sections hold (MinGW keeps its constructor list in `.text`).

`convert` says how many it patched, and `inspect` lists what it couldn't settle for sure: each 32-bit immediate it translated (code that keeps the address in 32 bits would cut it), each immediate in the image's range it left as a number, and each unaligned 8-byte value that looks like an image address (not patched). A number that only looks like an address gets patched too, and a pointer the scan misses keeps its old value. Reading through such a pointer stops the program with a message that names its RVA:

```text
[rosettost] 0x4030a0 is RVA 0x30a0 of the image at the base it was linked for (0x400000). The image has no relocations and loads at 0x... instead because that range wasn't free, and the translator didn't find this pointer to move it.
```

The image only moves when nothing can be read in its old range, so that such a pointer faults: on a Mac the range is in the reserved low 4 GB, and elsewhere it has to be free, and the loader reserves it without access. When other memory holds it, the program stops at start, as before. On Linux the preferred base is free, so nothing moves. `ROSETTOST_TEST_MOVE_IMAGE=1` moves the image anyway, which the tests use to cover both cases.

## Go programs

x64 Go programs run. Rosettost recognizes one by the build information record every Go module carries (`inspect` lists it as `go_runtime`), and translates it resumable, as [Programs that switch stacks](stack.md#programs-that-switch-stacks) describes: the Go scheduler switches goroutines, and moves a goroutine to a larger stack when it grows, by jumping to a saved return address on another stack. The function table in every Go binary (`runtime.pclntab`) gives the translator all the functions, and the two kinds of address the runtime continues at that aren't return addresses: `runtime.goexit+1`, where every goroutine's function returns, and each function's `CALL runtime.deferreturn`, where a recovered panic continues.

A Go program gets these defaults in its environment, unless the user set the variable. Child processes see them too, as they would see a variable the user set:

| Variable | Default | Why |
| --- | --- | --- |
| `GODEBUG` | `asyncpreemptoff=1` | The runtime preempts a goroutine that runs too long by suspending its thread and changing its registers, and `SuspendThread` fails here with `ERROR_NOT_SUPPORTED`. Goroutines are still preempted at function calls. A loop without calls keeps its thread until it ends, and because the garbage collector's stop-the-world phases wait for it, every other goroutine waits too. |
| `PATHEXT` | `;` | os/exec on Windows only starts a file whose extension `PATHEXT` lists, and Mac programs have none. With an empty list, `exec.Command("/bin/echo")` starts `/bin/echo`, and `exec.Command("echo")` finds it on the `PATH`. |
| `USERPROFILE` | `$HOME`, as `C:\...` | `os.UserHomeDir` reads it. |
| `APPDATA` and `LOCALAPPDATA` | `$HOME/Library/Application Support`, as `C:\...` | `os.UserConfigDir` and `os.UserCacheDir` read them, and programs that keep settings or a cache stop without them (restic with `%LocalAppData% is not defined`). It is the folder `SHGetFolderPath` gives for both. |

Go reaches most Windows APIs through `LoadLibrary` and `GetProcAddress`, with names it keeps in Go strings, which have no terminator. For a Go program, Rosettost links every lowered API whose name appears anywhere in the image, the registry and GUI ones included: Go reads the time zone names and the MIME types from the registry, and a clipboard package looks up the user32 clipboard calls when it starts. Sockets work through overlapped Winsock calls (`WSARecv`, `WSASend`, `AcceptEx`, `ConnectEx`) completed on the I/O completion port Go's network poller waits on, and host names resolve, `localhost` included.

These parts don't work yet:

- ARM64 and x86 Go programs are refused, because only the x64 lifter generates resumable code.
- Go programs built with Go before 1.18 are refused, because the translator reads the function table (`runtime.pclntab`) that Go 1.18 and later write to find where the runtime continues.
- HTTPS: `crypto/x509` verifies certificates with the Windows chain engine (`CertGetCertificateChain`), which Rosettost doesn't have, so the program panics with `Failed to find CertGetCertificateChain procedure in crypt32.dll` when it first verifies a certificate.
- A nil pointer dereference ends the program as an unhandled access violation instead of a Go panic, because a host `SIGSEGV` has no precise guest instruction (see [Exceptions](#exceptions)). An integer divided by zero panics as on Windows.
- `AcceptEx` that also reads the first data and `ConnectEx` that also sends some fail with `WSAEOPNOTSUPP`. Go uses neither.
- Translating a big Go program takes long. restic (40 MB) is about 600 MB of C, which took 16 minutes at the default `-O1` with three clang jobs on a busy 6-core Linux machine, and 4 minutes with `ROSETTOST_OPT_LEVEL=0`. rclone (86 MB) took 10 minutes at `-O0`.

## Milestones

| Milestone | Scope | Verification targets |
|---|---|---|
| `0.0.1-dev` | Multi-arch PE frontend, IR and API catalog, x64 static lifter, C/Objective-C codegen, `.app` bundler and `inspect`/`convert` CLI | Cross-compiled MinGW x64 console and `MessageBoxW` fixtures verified on Linux and Apple Silicon macOS |
| `0.1.0-alpha` | Expanded x64 Win32 console and CRT lowering, multi-DLL static linking, file I/O, threads and pre-flight reports | MinGW x64 test suite plus `sqlite3.exe` and `7za.exe` |
| `0.2.0-alpha` | Classic Win32 GUI lowering (`user32`, `gdi32`, `comctl32`, `shell32` to AppKit and CoreGraphics) and Registry-to-plist mapping | MinGW GUI fixtures plus `PuTTY` and `Notepad2` |
| `0.3.0-alpha` | Windows ARM64 PE lifting (same AArch64 ISA with Windows ABI, TLS and call rewriting) | ARM64 builds of the console and GUI suite |
| `0.4.0-alpha` | Windows x86 (32-bit) lifting (4 GB pointer arena, `FS:` TEB, x87/stdcall) and native SwiftUI macOS wrapper | x86 (32-bit) test suite and drag-and-drop macOS app |

## Deferred beyond v1

- Managed `.NET` IL assemblies, Electron apps and Java launchers (not native Win32 machine code).
- 3D Direct3D 9/11/12 and Vulkan game pipelines.
- Windows installer packages (`.msi`, NSIS and Inno Setup).
- Kernel drivers and binaries protected by kernel anti-cheat or obfuscated runtime unpackers.
