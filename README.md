<img src="assets/icon.svg" width="64" height="64" alt="Rosettost icon">

# rosettost

Ahead-of-time static translator that converts Windows PE applications (`x64`, `ARM64`, and `x86` 32-bit) into standalone native Apple Silicon macOS `.app` bundles without a virtual machine, CPU emulator, Wine, or recreated Windows DLLs.

Windows API calls are lowered directly to native macOS and POSIX equivalents (`AppKit`, `CoreGraphics`, `CoreFoundation` `CFPreferences`, `pthreads`, and libc/POSIX) compiled straight into the output binary. See [docs/scope.md](docs/scope.md) for the roadmap and [docs/stack.md](docs/stack.md) for the translation pipeline.

## Quick start

Inspect a Windows `.exe` (and any companion `.dll` files beside it) to see its architecture, companion DLLs, API lowerings, and compatibility status:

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

On Linux, emit the `.app` bundle skeleton and generated C/Objective-C source (`--emit-only`), or build a host-native verification binary (`--host-binary`):

```bash
cargo run --release -p rosettost-cli -- convert path/to/app.exe -o MyApp.app --emit-only
```

## What works today (`0.4.0-alpha`)

- **Architectures:** Windows x64 (AMD64), Windows ARM64 (AArch64), and Windows x86 (32-bit, via a 64 MiB base-offset virtual arena compatible with macOS `__PAGEZERO`).
- **Multi-DLL apps:** Recursive companion DLL discovery, 64 KiB-aligned single-image static linking, export forwarders, `DllMain` attach/detach lifecycle, and `LoadLibrary`/`GetProcAddress`.
- **Console and CRT apps:** Verified end-to-end with official Windows x64 `sqlite3.exe` (3.54.1, 8,115 lifted functions, 146/146 imports lowered with zero stubs) running natively as a signed Apple Silicon `.app`.
- **Win32 GUI apps:** Classic `user32`/`gdi32` windows, buttons, labels, text inputs, menus, keyboard events, timers, and painting lowered directly to Objective-C `AppKit` and `CoreGraphics`.
- **Registry:** `advapi32` keys and values lowered directly to macOS `CFPreferences` plists.

## Development checks

```bash
cargo fmt --all -- --check
cargo clippy --workspace --all-targets -- -D warnings
cargo test --workspace
```
