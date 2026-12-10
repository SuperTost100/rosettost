# Rosettost stack and architecture

Rosettost is a Rust workspace that translates Windows PE binaries into portable C and Objective-C source, then invokes Apple Clang (`clang -O2 -arch arm64`) to build a native Apple Silicon Mach-O executable inside a signed `.app` bundle.

## Why this stack

- **Rust for the translator core.** Rust produces a single native binary for both Linux (`devbox`) and macOS (Apple Silicon), provides bounds-checked PE parsing and pairs cleanly with `iced-x86` for full x86/x64 decoding.
- **C and Objective-C codegen compiled with `clang -O2`.** Emitting C and Objective-C keeps the generated output human-inspectable, lets `clang -O2` dead-code eliminate unused CPU flag computations and lets Rosettost call AppKit, Foundation, CoreGraphics and POSIX directly without manually building `objc_msgSend` LLVM IR. Both `Zertrox123/x64-mac-recomp` and `NightSightProductions/Recomp-Framework` proved this compilation strategy on Apple Silicon.
- **SwiftUI for the later macOS wrapper.** Once the CLI converts real apps reliably, a thin SwiftUI wrapper invokes the same translation engine and registers `.exe` open handling.

## Translation pipeline

```mermaid
flowchart LR
    PE["Windows PE (.exe / .dll)"] --> Parser["rosettost-pe"]
    Parser --> Audit["Pre-flight audit and API catalog"]
    Audit --> Lifter["rosettost-lift (x64 / ARM64 / x86)"]
    Lifter --> IR["rosettost-ir (shared IR + FeatureSet)"]
    IR --> Codegen["rosettost-codegen (C / Obj-C + minimal glue)"]
    Codegen --> Clang["clang -O2 -arch arm64"]
    Clang --> Bundle["Signed macOS .app bundle"]
```

## Workspace crates

| Crate | Responsibility |
|---|---|
| `rosettost-pe` | Bounds-checked PE32 and PE32+ parser covering x64, ARM64 and x86 headers, sections, imports (by name and ordinal), exports, `.reloc` base relocations, `.pdata` `RUNTIME_FUNCTION` tables, `.rsrc` icons and packer entropy heuristics |
| `rosettost-ir` | Architecture-independent translation module, Win32-to-macOS API lowering catalog, `FeatureSet` dependency tracker and compatibility report types |
| `rosettost-lift` | `Lifter` trait plus ISA implementations (`x64` via `iced-x86`, with `arm64` and `x86` frontends wired into the same interface) and control-flow / function discovery |
| `rosettost-codegen` | C and Objective-C emitter, selective per-feature native macOS glue generator, `clang` driver and `.app` bundle packager (`Info.plist`, icon, ad-hoc codesign) |
| `rosettost-cli` | `rosettost` CLI exposing `inspect`, `convert` and `run` commands |

## Memory and ABI model

- **x64 and ARM64 (64-bit guests).** The PE image sections are embedded and mapped into a 16 KiB-aligned native buffer, with `.reloc` fixups applied at startup against the runtime base address. Guest pointers therefore equal native 64-bit pointers, so strings and buffers in `.rdata`, `.data` and the guest stack pass straight into macOS POSIX and Cocoa functions with no copying. An x64 executable without `.reloc` is mapped at its preferred base instead, and the lifter finds the functions its data points to by scanning the data for addresses in its code. When that base isn't free (always below 4 GB on a Mac), the image goes anywhere: the lifter writes the image addresses it finds in instructions as offsets from the run-time base, and the aligned 8-byte data words that hold image addresses become relocations the loader applies (`crates/rosettost-lift/src/fixed_base.rs`).
- **x86 (32-bit guests, experimental since `0.4.0-alpha`).** Guest 32-bit addresses index into a dedicated 2 GiB base-offset arena, reserved at startup and backed by lazily zero-filled pages, with unmapped guard pages after it. `FS:` accesses route to the current thread's TEB (the main thread's is at guest address `0x10000`, other threads get theirs from the heap with their own stack). The image sits at its preferred base when it fits (so executables without relocations work), the heap follows it, and the main-thread stack and the API sentinel addresses sit at the top.
- **x86 API calls.** The lowerings are written once for the Win64 argument layout and take host pointers. Each x86 import gets an adapter generated from its signature in `crates/rosettost-ir/src/x86_abi.rs`: it reads the 4-byte stack slots, checks that every guest buffer lies inside the arena and turns it into a host pointer, converts structures whose x86 layout differs (`SECURITY_ATTRIBUTES`, `OVERLAPPED`, `STARTUPINFO`, `PROCESS_INFORMATION`, `fd_set`, `WSADATA` and others), and turns arena pointers in the result back into guest addresses. The glue's own `malloc` family allocates from the arena in x86 builds, so everything it hands the guest is reachable, and the C runtime keeps its guest-visible data (`errno`, `_iob` with msvcrt's 32-byte x86 `FILE`, `argv`, the environment) there with 4-byte pointers. Callbacks (`qsort`, `atexit`, thread start routines) run on the guest stack with 32-bit arguments.
- **Static TLS.** Each module with a TLS directory gets an index written to its `AddressOfIndex`, and each thread gets a block per module copied from the template, reached through `TEB.ThreadLocalStoragePointer` (`gs:[0x58]` on x64, `[x18, #0x58]` on ARM64, `fs:[0x2C]` on x86). TLS callbacks and `DllMain` get process and thread attach and detach notifications in load order, one at a time under a loader lock.
- **IAT and indirect calls.** Direct calls to PE Import Address Table slots (and thunks that jump straight to an IAT slot) are lowered directly at the call site. Indirect calls through registers or function pointers dispatch through a generated guest-address lookup table covering both lifted guest functions and imported API entry points.

## Programs that switch stacks

A lifted function returns to the C function that called it, so by default translated code can only continue after a `call` in the C frame that made it. Programs that switch stacks themselves break that rule: the Go scheduler saves a goroutine's stack pointer and return address and later jumps back to them from another stack, and a coroutine library returns into another stack with a `ret`. Such programs are translated **resumable**. Go programs are detected and translated that way automatically, and `ROSETTOST_RESUMABLE=1` asks for it for any other x64 program.

In a resumable translation:

- Every lifted function is `uint64_t fn_<rva>(CpuState *c, uint32_t at)`. It returns the guest address execution continues at, which for a `ret` is the address it popped, and `at` names the resume point to enter at (0 for the start).
- A call site goes on only when the callee returned the call's own return address. Any other address means the guest went somewhere else, so the caller returns that address too, and the C stack unwinds until a frame expects it.
- The unwinding ends in `rt_run_guest`, which every native entry into guest code goes through: the entry point, thread start routines, `DllMain` and callbacks from the glue. It looks the address up in a table of function starts and resume points, enters the function that holds it there, and loops until the guest returns to the native caller.
- The resume points of a function are the return address of every call that pushes one, plus addresses the Go runtime jumps to that aren't return addresses (`runtime.goexit+1` and each function's `CALL runtime.deferreturn`, read from the Go function table).
- A jump through a register to a function's start is a tail call. A jump to a resume point (Go's `gogo`) returns the address like a mismatched `ret`. An exception handler that continues at another address (Go's `sigresume`) does the same, and one that continues at an exception resume point of a live function, such as a catch continuation, continues there as in other translations.
- A function entered at its start checks the native stack pointer against a floor near the bottom of the thread's native stack. Below it, the function returns its own address instead, which unwinds every C frame to `rt_run_guest`, and that enters the function again on an empty native stack. A guest recursion as deep as its own stack allows therefore never overflows the native one.

The C frames of lifted functions hold no guest state (registers and flags are in `CpuState`, and the guest stack is guest memory), so entering a function again in the middle is the same as continuing in the old frame. The price is a compare and a branch at every call site and at every function entry, and a switch over the resume points in every function, so other programs aren't translated this way: their generated C is the same as before resumable translation existed.

A C runtime `setjmp` still belongs to the C frame that ran it. When that frame unwinds because the guest switched stacks, and the guest later enters the function again and calls `longjmp` on the same buffer, the program stops with `setjmp is not active`.

## How the generated C is compiled

- **Lifting.** Function discovery keeps each function's instructions as runs of addresses and decodes them again when it lifts the function. Each lifted function's C goes straight to an unnamed scratch file on the output's filesystem, which the translation units are copied from, so memory grows with the largest function rather than with the whole program.
- **Translation units.** A shared header (`rt_common.h`) holds the CPU state, the helpers and a declaration of every lifted function. The image bytes go into `rt_image.c` as one string literal (compiled at `-O0`), the glue and the dispatchers into `rt_runtime.c` (`-O2`), and the lifted functions, in address order, into `rt_code_NNN.c` units of about 1/24 of the code each, between 256 KB and 2 MB of C. Code units build at `-O1` when the module has more than 256 functions and at `-O2` otherwise (`ROSETTOST_OPT_LEVEL` overrides that).
- **Indirect calls.** `rt_call_indirect` and `rt_tail_indirect` find the lifted function for a guest address in a hash table generated with the code, so their cost at compile time doesn't grow with the number of functions.
- **Scheduling.** Units compile largest first on one worker per core (`ROSETTOST_JOBS` sets fewer). A worker starts a unit only when the estimated peak memory of the running clang processes, this one included, fits in three quarters of the memory that was free when the build started. A function too large to optimize in about 1.5 GB builds at `-O0`.

## Build and verification workflow

Development, unit tests and MinGW-compiled Windows PE integration tests run on `devbox` (Linux x86_64), where generated C code can also be compiled with host `clang` to verify translated execution, stdout, exit codes and file I/O automatically. Apple Silicon Mach-O compilation, `otool -L` linkage checks, `codesign --verify` and live `.app` execution tests run on Tost's linked MacBook Pro.
