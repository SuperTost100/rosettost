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
| `CreateProcess` | Native Mac programs found on `PATH` (a native `tool` also answers for `tool.exe`). The program's own `.exe` starts the converted program again, with its inheritable handles and file mappings; other Windows `.exe` files fail with `ERROR_BAD_EXE_FORMAT` |

Mac paths such as `/Users/you/file.txt` work too, because `\` and `/` both separate and a path starting with one is relative to the root of `C:`. Other drive letters and network paths (`\\server\share`) fail with the usual Windows errors.

## The C runtime

Imports from `msvcrt.dll` (and the older `msvcr*.dll`), the UCRT (`ucrtbase.dll` and the `api-ms-win-crt-*-l1-1-0.dll` forwarders) and `vcruntime140.dll` are lowered onto the host C library. The catalog is `crates/rosettost-ir/src/crt_catalog.rs` and the glue is in `crates/rosettost-codegen/src/crt/`. The guest sees Windows types and values:

| Area | What the guest sees |
|---|---|
| Types | `wchar_t` is UTF-16, `long` is 32 bits, `time_t` is 64 bits, `struct tm` is nine `int`s, `_stat` and `_finddata` use the Windows layouts |
| `errno` | Windows numbers (`EAGAIN` is 11, `ENOTEMPTY` is 41) and Windows `strerror` text |
| Streams | msvcrt's public 48-byte `FILE`, with `stdin`/`stdout`/`stderr` at `&_iob[0..2]`; each one is backed by a host `FILE *` |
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
