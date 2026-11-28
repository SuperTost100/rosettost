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
| `CreateProcess` | Native Mac programs found on `PATH` (a native `tool` also answers for `tool.exe`); Windows `.exe` files fail with `ERROR_BAD_EXE_FORMAT` |

Mac paths such as `/Users/you/file.txt` work too, because `\` and `/` both separate and a path starting with one is relative to the root of `C:`. Other drive letters and network paths (`\\server\share`) fail with the usual Windows errors.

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
