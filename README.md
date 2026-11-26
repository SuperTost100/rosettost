<img src="assets/icon.svg" width="64" height="64" alt="Rosettost icon">

# rosettost

Ahead-of-time static translator that converts Windows PE applications (x64, ARM64 and x86) into standalone native Apple Silicon macOS `.app` bundles without a virtual machine, CPU emulator, Wine or recreated Windows DLLs.

See [docs/scope.md](docs/scope.md) for the milestone plan and [docs/stack.md](docs/stack.md) for the translation pipeline.

## Quick start

Inspect a Windows PE binary and see every API lowering and compatibility status:

```bash
cargo run -p rosettost-cli -- inspect path/to/app.exe
```

Convert a Windows x64 binary into a signed native Apple Silicon `.app` bundle on macOS:

```bash
cargo run -p rosettost-cli -- convert path/to/app.exe -o MyApp.app
```

On Linux, emit the `.app` bundle skeleton and generated C source without macOS linking (`--emit-only`), or build a host verification binary (`--host-binary`):

```bash
cargo run -p rosettost-cli -- convert path/to/app.exe -o MyApp.app --emit-only
```

## Development checks

```bash
cargo fmt --all -- --check
cargo clippy --workspace --all-targets -- -D warnings
cargo test --workspace
```
