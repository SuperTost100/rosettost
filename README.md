<p align="center">
  <img src="assets/icon.svg" width="80" height="80" alt="">
</p>

<h1 align="center">Rosettost</h1>

<p align="center">
  A command-line tool that compiles Windows programs into native Apple Silicon apps.<br>
  Convert an x64, ARM64 or x86 Windows program into a Mac app that needs no emulator, VM or Wine.
</p>

<p align="center">
  <a href="https://github.com/SuperTost100/rosettost/actions/workflows/ci.yml"><img alt="CI" src="https://img.shields.io/github/actions/workflow/status/SuperTost100/rosettost/ci.yml?branch=main&label=checks"></a>
  <a href="LICENSE"><img alt="MIT license" src="https://img.shields.io/badge/license-MIT-0284c7"></a>
</p>

<p align="center">
  <a href="#install">Install</a> ·
  <a href="#usage">Usage</a> ·
  <a href="#documentation">Documentation</a>
</p>

```bash
echo '{"trip":"Oslo","km":[12,28]}' | rosettost run jq.exe -- '.km | add'
rosettost run sqlite3.exe -- trips.db "SELECT city, sum(km) FROM trips GROUP BY city;"
```

```text
40
Lisbon|19
Oslo|40
```

These are the official Windows builds of jq and SQLite, translated on their first run and cached after that. The session ran on Linux, where `run` builds a Linux binary for testing, and on a Mac the same commands build Apple Silicon ones.

## Install

There are no prebuilt releases yet, so you build Rosettost from source:

- **macOS:** an Apple Silicon Mac with the Xcode Command Line Tools (`xcode-select --install`), which bring clang and `codesign`, and a stable Rust toolchain from [rustup](https://rustup.rs). Converted apps need macOS 13 or later.
- **Linux:** clang and a stable Rust toolchain. Rosettost builds and runs there for development, and `run` builds Linux binaries for testing.

```bash
git clone https://github.com/SuperTost100/rosettost.git
cd rosettost
cargo install --path crates/rosettost-cli
```

`cargo install` puts `rosettost` in `~/.cargo/bin`. To build without installing, run `cargo build --release -p rosettost-cli` and use `target/release/rosettost`.

## Usage

`rosettost inspect` lists every imported Windows API with the native code it becomes and counts the instructions the translator can't handle yet. The last line says whether the app converts:

```bash
rosettost inspect sqlite3.exe
```

```text
Imports: 146/146 supported
Status: READY with 4 unsupported instruction sites in 1 functions; these crash if reached
```

`run` translates an app and runs it in one step. Arguments after `--` go to the app, its exit status comes back, and later runs start at once from the cache. This command made `trips.db`, an ordinary file in the current folder:

```bash
rosettost run sqlite3.exe -- trips.db "CREATE TABLE trips(city, km); INSERT INTO trips VALUES ('Lisbon', 12), ('Oslo', 40), ('Lisbon', 7);"
```

`convert` writes a Mac `.app` bundle, signed ad hoc. A GUI app then opens like any other Mac app, from Finder or with `open PuTTY.app`, which is not verified because it needs a Mac with a desktop session:

```bash
rosettost convert sqlite3.exe -o SQLite3.app
./SQLite3.app/Contents/MacOS/sqlite3 :memory: "SELECT sqlite_version();"
```

Options, translation times, the cache and the environment variables are in [Using the rosettost command](docs/usage.md).

## What it runs

**Run Windows command-line tools.** Official builds of jq, ripgrep, fd, zstd, SQLite, curl with verified HTTPS, 7-Zip, BusyBox with its shell pipelines, Python 3.12, Perl with ExifTool, Lua, Ninja, just, bat, aria2 and ImageMagick. The Go programs gh, restic, Hugo and rclone run too.

**Use classic Windows apps.** PuTTY connects, shows colours, and copies and pastes. PuTTYgen generates and saves keys, Notepad2 opens, edits and saves files, and Notepad++ takes typing in its tabs. Their menus go in the Mac menu bar.

**Convert ARM64 and 32-bit apps.** x64 is the main target, and ARM64 and x86 are less complete. PuTTY and BusyBox run on all three, and 7-Zip on ARM64 and x86.

What was checked for each app is in [What Rosettost runs](docs/compatibility.md), with screenshots of PuTTYgen and Notepad2.

<table>
  <tr>
    <td width="50%"><picture>
      <source media="(prefers-color-scheme: dark)" srcset="docs/screenshots/putty-dark.png">
      <img alt="PuTTY running as a native Mac app, in a session to 127.0.0.1 showing a coloured ls listing of a demo project and a build that finishes in 0.4 s." src="docs/screenshots/putty-light.png">
    </picture></td>
    <td width="50%"><picture>
      <source media="(prefers-color-scheme: dark)" srcset="docs/screenshots/notepadpp-dark.png">
      <img alt="Notepad++ running as a native Mac app, with notes.txt and demo.py open in tabs, Python syntax highlighting, code folding and the status bar." src="docs/screenshots/notepadpp-light.png">
    </picture></td>
  </tr>
  <tr>
    <td>PuTTY x64 in a Telnet session, with the server's colours.</td>
    <td>Notepad++ with two files open in tabs.</td>
  </tr>
</table>

## How it works

Running a Windows tool on a Mac usually means a virtual machine, Wine or CrossOver, or an emulator that translates the app while it runs. Rosettost translates once, before the app starts: it lifts the machine code into C, replaces each Windows API call with native macOS code (POSIX, Foundation, AppKit and CoreGraphics) and compiles the result with clang. The finished app contains no Windows DLLs and no emulator.

Rosettost runs on your machine and uploads nothing. A converted app sees the Mac's real disk with your permissions, with `C:\` mapped to `/`, and [what else it can reach](docs/usage.md#what-a-converted-app-can-reach) is listed in the usage guide. Rosettost is alpha software (`0.4.0-alpha`): games, DirectX, Vulkan, .NET, Electron apps and installers are [out of scope for now](docs/scope.md#deferred-beyond-v1).

## Development

The checks CI runs on Linux:

```bash
cargo fmt --all -- --check
cargo clippy --workspace --all-targets -- -D warnings
cargo test --workspace
```

The end-to-end tests compile Windows test programs with mingw-w64 (`x86_64-w64-mingw32-gcc` and `i686-w64-mingw32-gcc`), translate them, run the result and compare the output. They fail when mingw-w64 is missing, and `ROSETTOST_ALLOW_MISSING_TOOLCHAIN=1` skips them on purpose. On Debian or Ubuntu, `sudo apt-get install clang mingw-w64 lld` installs what they need.

A second CI job builds Rosettost on an Apple Silicon runner, converts the test programs and the official `sqlite3.exe` into signed `.app` bundles, and runs them, including a GUI app against the real window server.

## Documentation

| Read this                                    | To learn                                                                    |
| -------------------------------------------- | --------------------------------------------------------------------------- |
| [What Rosettost runs](docs/compatibility.md) | The apps checked end to end, and what each part of the translator covers    |
| [Using the rosettost command](docs/usage.md) | Every command and option, the cache, translation times and the variables    |
| [Scope](docs/scope.md)                       | Path and registry mapping, the C runtime, exceptions, milestones and limits |
| [Stack and architecture](docs/stack.md)      | The translation pipeline, the crates and the memory model                   |

## License

Rosettost is released under the [MIT license](LICENSE).
