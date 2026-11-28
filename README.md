<img src="assets/icon.svg" width="64" height="64" alt="Rosettost icon">

# rosettost

Ahead-of-time static translator that converts Windows PE applications (`x64`, `ARM64`, and `x86` 32-bit) into standalone native Apple Silicon macOS `.app` bundles without a virtual machine, CPU emulator, Wine, or recreated Windows DLLs.

Windows API calls are lowered directly to native macOS and POSIX equivalents (`AppKit`, `CoreGraphics`, `CoreFoundation` `CFPreferences`, `pthreads`, and libc/POSIX) compiled straight into the output binary. See [docs/scope.md](docs/scope.md) for the roadmap and [docs/stack.md](docs/stack.md) for the translation pipeline.

## Quick start

Inspect a Windows `.exe` (and any companion `.dll` files beside it) to see its architecture, companion DLLs, API lowerings, the instructions the lifter can't translate yet, and compatibility status:

```bash
cargo run --release -p rosettost-cli -- inspect path/to/app.exe
```

Convert a Windows x64, ARM64, or x86 executable into a signed native Apple Silicon `.app` bundle on macOS:

```bash
cargo run --release -p rosettost-cli -- convert path/to/app.exe -o MyApp.app
```

Translate and run a Windows console or GUI app directly (forwarding arguments and exit status):

```bash
cargo run --release -p rosettost-cli -- run path/to/app.exe -- --version
```

`run` keeps each translation in `~/Library/Caches/rosettost` on macOS and `~/.cache/rosettost` (or `$XDG_CACHE_HOME/rosettost`) on Linux, so running the same `.exe` again starts it straight away. The cache key covers the `.exe` and companion DLL bytes, the Rosettost build and `ROSETTOST_OPT_LEVEL`. Pass `--no-cache` to translate from scratch, set `ROSETTOST_CACHE_DIR` to use another folder, and delete the folder to clear it. If the cache folder can't be written, or another user could write to it, `run` prints a warning and translates into a temporary folder instead.

Translation spends most of its time in clang. Rosettost splits the lifted code into translation units of similar size and compiles them in parallel, one clang process per core, as long as the estimated memory of the running processes fits in three quarters of the free memory. Set `ROSETTOST_JOBS` to use fewer processes. `convert` ends with a line that says where the time went, and on a terminal both `convert` and `run` show the compile progress while a translation takes longer than a second.

On Linux, emit the `.app` bundle skeleton and generated C/Objective-C source (`--emit-only`), or build a host-native verification binary (`--host-binary`):

```bash
cargo run --release -p rosettost-cli -- convert path/to/app.exe -o MyApp.app --emit-only
```

## What works today (`0.4.0-alpha`)

- **Architectures:** Windows x64 (AMD64) is the main target. Windows ARM64 (AArch64) and Windows x86 (32-bit, via a 2 GiB base-offset arena whose pages are only committed when the app touches them) are experimental.
- **x86 apps:** 32-bit guests call the same C runtime and system API lowerings as 64-bit ones, through adapters generated from one signature per API (`crates/rosettost-ir/src/x86_abi.rs`). They get their own threads with a stack and TEB each, and the x86 lifter covers x87, SSE through SSE4.2, AES-NI, PCLMULQDQ, SHA, BMI and the rotate-through-carry instructions. The official `7zr.exe` (x86) creates, lists, tests and extracts `.7z` archives, and `busybox32.exe` runs `sh`, `ls`, `sort`, `wc`, `sha256sum` and `tar`.
- **Console apps:** x64 console apps that carry their own C runtime work. Official Windows x64 `sqlite3.exe` (3.54.1, 8,566 lifted functions, 146/146 imports lowered with zero stubs) runs natively as a signed Apple Silicon `.app`, and its C runtime takes the AVX2 code paths.
- **x64 instruction sets:** SSE through SSE4.2, AVX, AVX2, FMA, F16C, BMI1/BMI2, ADX, AES-NI, PCLMULQDQ, SHA and the x87 subset compilers emit are lifted. The lifted CPUID reports exactly that set, so code behind a CPUID check for AVX-512 (or MMX) never runs, and `inspect` lists those instructions as traps.
- **C runtime imports:** about 1,100 exports of `msvcrt.dll` (MinGW apps), the UCRT (`ucrtbase.dll` and the `api-ms-win-crt-*` DLLs used by MSVC `/MD` apps) and `vcruntime140.dll` are lowered: process startup and exit handlers, stdio streams with the Windows `FILE` layout, low-level file descriptors, the Windows `printf`/`scanf` format rules, strings, wide strings, locale, time, math, `qsort`, threads, signals and `setjmp`/`longjmp`. Every x64, ARM64 and x86 app in the test corpus has all its CRT imports covered. See [docs/scope.md](docs/scope.md#the-c-runtime) for the details.
- **Exceptions (x64, ARM64, x86):** structured exceptions (`__try`/`__except`/`__finally`, `RaiseException`, vectored handlers, the unhandled-exception filter) and C++ exceptions work, both when the handlers are guest code (MinGW, MSVC `/MT`) and when they are C runtime imports (`/MD`, `__CxxFrameHandler3` and `__CxxFrameHandler4`). x86 uses the `fs:[0]` handler chain, and MinGW i686 its DWARF-2 unwinder. Divide errors, `int3`, `ud2` and ARM64 `brk` in translated code raise the matching Windows exception. See [docs/scope.md](docs/scope.md#exceptions).
- **Multi-DLL apps:** Recursive companion DLL discovery, 64 KiB-aligned single-image static linking, export forwarders, `DllMain` attach/detach lifecycle (thread notifications included), and `LoadLibrary`/`GetProcAddress`. `GetProcAddress` also finds lowered kernel32 APIs the program names but doesn't import. A DLL the program only loads by name at run time, such as a Python extension module, is linked with `--load-dll FILE` (repeat it per DLL): `rosettost run --load-dll python/_socket.pyd python/python.exe -- script.py`.
- **Loader:** static TLS (`__declspec(thread)`, `thread_local`) with a block per thread and module, and TLS callbacks for process and thread attach and detach, on all three architectures. Delay-loaded imports are audited and resolved at startup like normal imports, so a delay-loaded companion DLL's `DllMain` runs at startup instead of on first call. An x86 exe without base relocations runs when its preferred base fits in the 2 GiB guest address space.
- **Win32 GUI apps:** Classic `user32`/`gdi32` windows, buttons, labels, text inputs, menus, keyboard events, timers, and painting lowered directly to Objective-C `AppKit` and `CoreGraphics`. Window positions follow Windows screen coordinates measured from the top of the screen, and Quit (<kbd>Cmd</kbd>+<kbd>Q</kbd>) sends `WM_CLOSE` so the app shuts down through its own code.
- **Registry:** `advapi32` keys and values lowered directly to macOS `CFPreferences` plists.
- **System APIs:** kernel objects and `WaitForMultipleObjects`, native child processes with pipes and named pipes, the Windows file system calls on the Mac's own disk, Winsock over BSD sockets, tokens and SIDs for the current user, random numbers and hashes, `FormatMessage`, versions (Windows 10 22H2), locale data (en-US), INI files and serial ports, IDN host names (UTS #46 and Punycode), an LDAP client over TCP, and the host's CA bundle as the Windows root certificate store. A program that starts its own `.exe` (busybox's pipelines and `$(...)`) runs the converted program again, with its inheritable handles. Calls that can't be done on a Mac fail with the documented Windows error.
- **Console apps in the corpus:** busybox (x64 and ARM64) runs pipelines and command substitution, fd searches a tree, Python 3.12 runs scripts with `os`, `pathlib`, `subprocess`, `threading`, `zlib`, `sqlite3` and sockets, curl fetches `file://`, `http://` and verified `https://` URLs, and plink, pscp, 7-Zip (ARM64) and `sqlite3_analyzer` run.

`inspect` ends with one of three statuses:

| Status | Meaning |
|---|---|
| `READY` | Every import is lowered and every lifted instruction is translated. |
| `READY with N unsupported instruction sites in M functions` | The app converts, but N instructions compile to a runtime trap. The app crashes if it reaches one, which is often never (for example code behind a CPUID check). `convert` prints the same warning. |
| `BLOCKED` | Unsupported imports, architecture or format. `convert` refuses the binary unless `--allow-stubs` covers the imports. |

## Development checks

```bash
cargo fmt --all -- --check
cargo clippy --workspace --all-targets -- -D warnings
cargo test --workspace
```

The end-to-end tests compile Windows fixtures with mingw-w64 (`x86_64-w64-mingw32-gcc` and `i686-w64-mingw32-gcc`) and fail when it's missing. Set `ROSETTOST_ALLOW_MISSING_TOOLCHAIN=1` to skip them on purpose.
