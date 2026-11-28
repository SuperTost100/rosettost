<p align="center">
  <img src="assets/icon.svg" width="96" height="96" alt="Rosettost icon: a Rosetta Stone">
</p>

<h1 align="center">Rosettost</h1>

<p align="center">
  A command-line tool that turns Windows apps into native Apple Silicon Mac apps, ahead of time.<br>
  Give it an x64, ARM64 or x86 Windows program and it builds a Mac app that needs no emulator, virtual machine or Wine.
</p>

<p align="center">
  <a href="https://github.com/SuperTost100/rosettost/actions/workflows/ci.yml"><img alt="CI" src="https://img.shields.io/github/actions/workflow/status/SuperTost100/rosettost/ci.yml?branch=main&label=checks&color=0284c7"></a>
  <a href="LICENSE"><img alt="License: MIT" src="https://img.shields.io/badge/license-MIT-0284c7"></a>
</p>

<p align="center">
  <a href="#install">Install</a> ·
  <a href="#usage">Usage</a> ·
  <a href="#documentation">Documentation</a>
</p>

```text
$ rosettost inspect jq.exe | tail -1
Status: READY
$ echo '{"trip":"Oslo","km":[12,28]}' | rosettost run jq.exe -- '.km | add'
40
$ rosettost run sqlite3.exe -- trips.db "SELECT city, sum(km) FROM trips GROUP BY city;"
Lisbon|19
Oslo|40
```

The official Windows builds of jq and SQLite, translated on their first run and cached after that. This session ran on Linux, where `run` builds a Linux binary for testing. On a Mac the same commands build Apple Silicon ones.

## Why Rosettost

Running a Windows tool on a Mac usually means a virtual machine, Wine or CrossOver, or an emulator that translates the app while it runs. Rosettost does the work once, before the app starts. It lifts the app's machine code into C, replaces each Windows API call with native macOS code (POSIX, Foundation, AppKit and CoreGraphics), and compiles the result with clang into an ordinary Apple Silicon binary. The finished app contains no Windows DLLs and no emulator: the app's own code runs as native ARM64, and its Windows calls go straight to macOS.

Rosettost is a free command-line tool that runs on your own machine. It has no account and no server, and it uploads nothing: the `.exe`, the generated C and the finished app stay on your disk. A converted app sees the Mac's real file system, with `C:\` mapped to `/`, so it opens and saves the same files you do, with your permissions.

It's alpha software (`0.4.0-alpha`). Console apps and classic Win32 GUI apps work. Games, DirectX, Vulkan, .NET, Electron apps and installers are [out of scope for now](docs/scope.md#deferred-beyond-v1).

## What it runs

**Command-line tools.** zstd, jq, ripgrep, fd, NASM, sqlite3, curl (`http`, `https` with verified certificates and `file://`), plink and pscp, 7-Zip, BusyBox with its shell pipelines (x64 and ARM64), and the embeddable Python 3.12 with `os`, `pathlib`, `sqlite3`, `zlib`, `subprocess` and sockets.

**Classic Windows apps.** PuTTY connects, shows colours, and copies and pastes. PuTTYgen generates and saves keys. Notepad2 opens, edits and saves files, and Notepad++ shows its tabs and editor and takes your typing. Rosettost draws their windows, dialogs and controls the Windows way inside AppKit windows, and puts their menus in the Mac menu bar.

**Three architectures.** x64 is the main target. ARM64 and 32-bit x86 builds run too: PuTTY and BusyBox on all three, 7-Zip on ARM64 and x86.

**A check before you convert.** `rosettost inspect` lists every imported Windows API with the native code it becomes, counts the instructions the translator can't handle yet, and tells you whether the app is `READY` or `BLOCKED`.

The full list, with what was checked for each app, is in [What Rosettost runs](docs/compatibility.md).

<table>
  <tr>
    <td width="50%">
      <picture>
        <source media="(prefers-color-scheme: dark)" srcset="docs/screenshots/putty-dark.png">
        <img alt="PuTTY running as a native Mac app, in a session to 127.0.0.1 showing a coloured ls listing of a demo project and a build that finishes in 0.4 s." src="docs/screenshots/putty-light.png">
      </picture>
    </td>
    <td width="50%">
      <picture>
        <source media="(prefers-color-scheme: dark)" srcset="docs/screenshots/notepadpp-dark.png">
        <img alt="Notepad++ running as a native Mac app, with notes.txt and demo.py open in tabs, Python syntax highlighting, code folding and the status bar." src="docs/screenshots/notepadpp-light.png">
      </picture>
    </td>
  </tr>
  <tr>
    <td>PuTTY x64 in a Telnet session, with the server's colours.</td>
    <td>Notepad++ with two files open in tabs.</td>
  </tr>
  <tr>
    <td width="50%">
      <picture>
        <source media="(prefers-color-scheme: dark)" srcset="docs/screenshots/puttygen-dark.png">
        <img alt="PuTTYgen running as a native Mac app, right after generating a 2048-bit RSA key with the comment demo-key and its SHA256 fingerprint." src="docs/screenshots/puttygen-light.png">
      </picture>
    </td>
    <td width="50%">
      <picture>
        <source media="(prefers-color-scheme: dark)" srcset="docs/screenshots/notepad2-dark.png">
        <img alt="Notepad2 running as a native Mac app, editing a hello.c file with C syntax highlighting, the toolbar and the status bar." src="docs/screenshots/notepad2-light.png">
      </picture>
    </td>
  </tr>
  <tr>
    <td>PuTTYgen after generating an RSA key.</td>
    <td>Notepad2 editing a C file.</td>
  </tr>
</table>

## Install

There are no prebuilt releases yet, so you build Rosettost from source. You need:

- **To convert apps:** an Apple Silicon Mac with the Xcode Command Line Tools (`xcode-select --install`), which bring clang and `codesign`. Converted apps need macOS 13 or later.
- **To build Rosettost:** a stable Rust toolchain from [rustup](https://rustup.rs).
- **On Linux,** clang. Rosettost builds and runs there for development, and `run` builds Linux binaries for testing.

```bash
git clone https://github.com/SuperTost100/rosettost.git
cd rosettost
cargo install --path crates/rosettost-cli
```

`cargo install` puts `rosettost` in `~/.cargo/bin`. To build without installing, run `cargo build --release -p rosettost-cli` and use `target/release/rosettost`.

## Usage

Check an app first. The last line of the report says whether it converts:

```bash
rosettost inspect sqlite3.exe
```

```text
File: sqlite3.exe
Architecture: x64 (AMD64) (supported)
Subsystem: Console
Entry point RVA: 0x55b0
Imports: 146/146 supported
...
Status: READY with 4 unsupported instruction sites in 1 functions; these crash if reached
```

`READY with ... unsupported instruction sites` means a few instructions compile to a trap that stops the app if it reaches one. The four in sqlite3 are AVX-512 instructions, and a translated app reports a CPU without AVX-512, so code that checks the CPU first never runs them.

Translate and run an app in one step. Arguments after `--` go to the app, and the exit status comes back:

```bash
rosettost run sqlite3.exe -- trips.db "CREATE TABLE trips(city, km); INSERT INTO trips VALUES ('Lisbon', 12), ('Oslo', 40), ('Lisbon', 7);"
```

That's how `trips.db` in the session at the top was made. It's an ordinary file in the current folder.

The first run translates the app, which took 5.6 s for jq and 31 s for sqlite3 on a 6-core Linux machine. `run` caches the result, so later runs start at once.

Convert an app into a Mac `.app` bundle, signed ad hoc:

```bash
rosettost convert sqlite3.exe -o SQLite3.app
./SQLite3.app/Contents/MacOS/sqlite3 :memory: "SELECT sqlite_version();"
```

A GUI app opens like any other Mac app, from Finder or with `open PuTTY.app`. CI converts sqlite3 and the test programs this way on macOS 15 and runs them. Opening a converted app from Finder or `open` is not verified, because that needs a Mac with a desktop session.

Options, the cache, environment variables and the debugging aids are in [Using the rosettost command](docs/usage.md).

## Your data

- **Files.** A converted app reads and writes the Mac's real disk with your permissions. `C:\Users\you\notes.txt` and `/Users/you/notes.txt` are the same file. Other drive letters and network paths fail with the usual Windows errors.
- **Registry.** Keys the app writes under `HKEY_CURRENT_USER` go to a plist in `~/Library/Preferences/`.
- **Translations.** `run` keeps its builds in `~/Library/Caches/rosettost` on macOS and `~/.cache/rosettost` on Linux. Delete the folder to clear it.
- **Network.** Rosettost itself never connects anywhere. A converted app connects only where the original would, such as PuTTY to the server you type in.

Rosettost has no telemetry.

## Development

The checks CI runs on Linux:

```bash
cargo fmt --all -- --check
cargo clippy --workspace --all-targets -- -D warnings
cargo test --workspace
```

The end-to-end tests compile Windows test programs with mingw-w64 (`x86_64-w64-mingw32-gcc` and `i686-w64-mingw32-gcc`), translate them, run the result and compare the output. They fail when mingw-w64 is missing. Set `ROSETTOST_ALLOW_MISSING_TOOLCHAIN=1` to skip them on purpose. On Debian or Ubuntu, `sudo apt-get install clang mingw-w64 lld` installs what they need.

A second CI job builds Rosettost on an Apple Silicon runner, converts the test programs and the official `sqlite3.exe` into signed `.app` bundles, and runs them, including a GUI app against the real window server.

## Documentation

| Read this                                       | To learn                                                                  |
| ----------------------------------------------- | ------------------------------------------------------------------------- |
| [What Rosettost runs](docs/compatibility.md)    | The apps checked end to end, and what each part of the translator covers  |
| [Using the rosettost command](docs/usage.md)    | Every command and option, the cache, translation times and the variables  |
| [Scope](docs/scope.md)                          | Path and registry mapping, the C runtime, exceptions, milestones and limits |
| [Stack and architecture](docs/stack.md)         | The translation pipeline, the crates and the memory model                 |

## License

Rosettost is released under the [MIT license](LICENSE).
