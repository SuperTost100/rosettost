# What Rosettost runs

This page lists the real apps Rosettost has been checked with and what each part of the translator covers in `0.4.0-alpha`. The plan and the limits are in [scope.md](scope.md), and how the translator works is in [stack.md](stack.md).

## Apps checked end to end

These are the official Windows builds, translated and run with `rosettost run` (console apps) or converted to a `.app` (GUI apps). Each was checked by its output, not only by starting.

### Console apps

| App                         | Architectures | What was checked                                                                                              |
| --------------------------- | ------------- | ------------------------------------------------------------------------------------------------------------- |
| zstd 1.5.6                  | x64           | Compresses a file and decompresses it back                                                                    |
| jq                          | x64           | Filters JSON from standard input                                                                              |
| ripgrep 14.1.1              | x64           | Searches files and prints line numbers                                                                        |
| fd 10.2.0                   | x64           | Finds files by extension in a folder tree                                                                     |
| NASM 2.16.03                | x64           | Prints its version                                                                                            |
| SQLite 3.54.1               | x64           | `sqlite3` runs queries on memory and file databases, and `sqlite3_analyzer` prints its report                 |
| Python 3.12 (embeddable)    | x64           | A script that uses `os`, `pathlib`, `zlib`, `threading`, `subprocess`, `sqlite3` and sockets                  |
| curl 8.23.0                 | x64           | `http://`, `https://` with verified certificates, and `file://`                                               |
| BusyBox (busybox-w32)       | x64, ARM64    | `sh` with pipelines and `$(...)`, `ls` and `sha256sum`                                                        |
| BusyBox (busybox-w32)       | x86           | `sh`, `ls`, `sort`, `wc`, `sha256sum` and `tar` as single commands. Pipelines don't work on x86 yet           |
| plink and pscp (PuTTY 0.85) | x64           | Print their versions, and plink completes an SSH key exchange with a local server                             |
| 7-Zip (`7za`, `7zr`)        | ARM64, x86    | Create, list, test and extract `.7z` archives, and report a missing file or a wrong password with exit code 2 |
| Lua 5.4.8 (LuaBinaries)     | x64, x86      | `lua54` runs a script with tables, string formatting, file I/O, `pcall` and coroutines; `luac54` compiles it |
| XZ Utils 5.8.4              | x64, x86      | Compresses with `-9` and with four threads, and decompresses to the same bytes as the host's `xz`             |
| Ninja 1.13.2                | x64           | Builds a two-step `build.ninja` whose rules run native programs, then finds nothing to do on the second run   |
| just 1.59.0                 | x64           | Lists a justfile's recipes and runs recipes with arguments through `/bin/sh`, or through `sh` found on `PATH` |
| hyperfine 2.0.0             | x64           | Benchmarks `sleep 0.01` and a shell loop, with the user and system times of each run                        |
| bat 0.27.0                  | x64           | Prints a Lua file with syntax highlighting                                                                     |
| Perl 5.32 (Strawberry Perl) | x64           | `perl -e` scripts, TCP sockets, and ExifTool 13.64 reading the size and comment of a PNG                      |
| aria2 1.37.0                | x64           | Downloads a file from a local HTTP server, over one connection and over four, to the same bytes               |
| ImageMagick 7.1.2 (Q16)     | x64           | `magick` resizes a PNG to half its size on OpenMP threads (with `--allow-stubs`, see below)                   |

Python loads its extension modules by name, so pass the ones a script needs with `--load-dll`:

```bash
rosettost run --load-dll python/_socket.pyd --load-dll python/_sqlite3.pyd --load-dll python/select.pyd --load-dll python/unicodedata.pyd python/python.exe -- script.py
```

Perl does the same with its XS modules, which ExifTool's package keeps in `exiftool_files/lib/auto/`. ExifTool's own `exiftool(-k).exe` only starts `perl.exe`, which a converted app can't do (see [Programs and DLLs](#programs-and-dlls)), so run the translated `perl.exe` on `exiftool.pl`:

```bash
E=exiftool_files
DLLS=""
for m in Fcntl POSIX File/Glob List/Util Cwd Encode Time/HiRes Data/Dumper Digest/MD5 MIME/Base64 IO Storable Compress/Raw/Zlib re mro; do DLLS="$DLLS --load-dll $E/lib/auto/$m/${m##*/}.xs.dll"; done
rosettost run $DLLS $E/perl.exe -- $E/exiftool.pl photo.png
```

ImageMagick imports five GDI+ calls (`GdipLoadImageFromFile` and others) and urlmon's `URLDownloadToFileA`, which belong to the GUI lowerings and aren't there yet. `--allow-stubs` links them as stubs, and `magick` doesn't call them to read, resize and write PNG files.

### Go programs

| App                     | Architectures | What was checked                                                                                         |
| ----------------------- | ------------- | -------------------------------------------------------------------------------------------------------- |
| GitHub CLI (gh) 2.106.0 | x64           | `--version`, `help`, `config set` and `config list`, `alias set` and `alias list`, and `auth status`     |
| restic 0.20.0           | x64           | `init`, `backup`, `snapshots` and `check` with a repository in a local folder, and `restore` (see below) |
| Hugo 0.170.1            | x64           | `new site`, `new theme` and `new content`, then `build` renders the Markdown post                        |
| rclone 1.76.0           | x64           | `version`, and `copy`, `ls` and `check` between local folders                                            |

`restic restore` writes every file back with the same contents, then exits with status 1, because it also sets the Windows security descriptor it saved for each file and `SetNamedSecurityInfoW` fails with `ERROR_NOT_SUPPORTED`: Rosettost doesn't map Windows ACLs onto POSIX permissions.

Go programs are translated resumable and get a few environment defaults, which [scope.md](scope.md#go-programs) describes together with what doesn't work yet: HTTPS, and Go programs for ARM64 and x86. On a busy 6-core Linux machine with three clang jobs, translating one of them took 4 to 10 minutes with `ROSETTOST_OPT_LEVEL=0`, and restic took 16 minutes at the default `-O1`.

### GUI apps

| App               | Architectures   | What was checked                                                                                               |
| ----------------- | --------------- | -------------------------------------------------------------------------------------------------------------- |
| PuTTY 0.85        | x64, ARM64, x86 | Connects to a local Telnet or raw server, shows the server's ANSI colours, sends typing, copies and pastes     |
| PuTTYgen          | x64             | Generates a 2048-bit RSA key from mouse movement and saves both key files, which `ssh-keygen` on the Mac reads |
| Notepad2          | x64             | Toolbar, editor and status bar, typing, File > Open and File > Save As                                         |
| Notepad++ 8.9.9.1 | x64             | Toolbar, tab bar, Scintilla editor and status bar, typing                                                      |

Notepad++ reads its XML configuration from the folder of its `.exe`, and `convert` doesn't copy those files into the bundle yet. Copy them next to the binary in `Contents/MacOS/` by hand.

Rosettost draws these apps' windows, resource dialogs and controls the Windows way inside AppKit windows, shows their file dialogs as Mac open and save panels, and puts their menus in the Mac menu bar.

<table>
  <tr>
    <td width="50%">
      <img alt="PuTTYgen running as a native Mac app, right after generating a 2048-bit RSA key with the comment demo-key and its SHA256 fingerprint." src="screenshots/puttygen-light.png">
    </td>
    <td width="50%">
      <picture>
        <source media="(prefers-color-scheme: dark)" srcset="screenshots/notepad2-dark.png">
        <img alt="Notepad2 running as a native Mac app, editing a hello.c file with C syntax highlighting, the toolbar and the status bar." src="screenshots/notepad2-light.png">
      </picture>
    </td>
  </tr>
  <tr>
    <td>PuTTYgen after generating an RSA key.</td>
    <td>Notepad2 editing a C file.</td>
  </tr>
</table>

## Architectures

Windows x64 (AMD64) is the main target. Windows ARM64 (AArch64) and Windows x86 (32-bit) work for the apps above and are less complete.

32-bit x86 guests run in a 2 GiB address arena whose pages are only committed when the app touches them. They call the same C runtime, system API and GUI lowerings as 64-bit guests, through adapters generated from one signature per API (`crates/rosettost-ir/src/x86_abi.rs`), and get their own threads with a stack and TEB each. An x86 exe without base relocations runs when its preferred base fits in the arena. Some GUI lowerings have no x86 signature yet, so a 32-bit GUI app that imports one fails to convert, and `inspect` names the import.

## Instruction sets

| Architecture | Lifted                                                                                                                 |
| ------------ | ---------------------------------------------------------------------------------------------------------------------- |
| x64          | SSE through SSE4.2, AVX, AVX2, FMA, F16C, BMI1 and BMI2, ADX, AES-NI, PCLMULQDQ, SHA and the x87 subset compilers emit |
| x86          | x87, SSE through SSE4.2, AES-NI, PCLMULQDQ, SHA, BMI and the rotate-through-carry instructions                         |
| ARM64        | The base ISA, floating point, SIMD, atomics, jump tables and the crypto extensions                                     |

The lifted CPUID reports exactly the x64 set above, so code behind a CPUID check for AVX-512 (or MMX) never runs, and `inspect` lists those instructions as traps.

## Windows APIs

- **C runtime.** About 1,100 exports of `msvcrt.dll` (MinGW apps), the UCRT (`ucrtbase.dll` and the `api-ms-win-crt-*` DLLs of MSVC `/MD` apps) and `vcruntime140.dll`: startup and exit handlers, stdio with the Windows `FILE` layout, file descriptors, the Windows `printf` and `scanf` rules, strings, wide strings, locale, time, math, threads, signals and `setjmp`/`longjmp`. Details in [scope.md](scope.md#the-c-runtime).
- **Exceptions.** Structured exceptions (`__try`/`__except`/`__finally`, `RaiseException`, vectored handlers, the unhandled-exception filter) and C++ exceptions work on x64, ARM64 and x86, both when the handlers are guest code (MinGW, MSVC `/MT`) and when they are C runtime imports (`/MD`, `__CxxFrameHandler3` and `__CxxFrameHandler4`). Divide errors, `int3`, `ud2` and ARM64 `brk` raise the matching Windows exception. Details in [scope.md](scope.md#exceptions).
- **System APIs.** Kernel objects and `WaitForMultipleObjects`, I/O completion ports, native child processes with pipes (also the unnamed pipes Rust makes with `NtCreateNamedPipeFile`), named pipes and inherited handles, the Windows file calls on the Mac's own disk, Winsock over BSD sockets, the network adapters and addresses (`GetAdaptersAddresses`) from the host's interfaces, the system root certificates through crypt32, tokens and SIDs for the current user, random numbers, hashes, AES and PBKDF2 through bcrypt (no RSA or elliptic-curve keys yet), the MSVC OpenMP runtime (`vcomp140.dll`) on threads of the app's own, `FormatMessage`, versions (Windows 10 22H2), locale data (en-US), INI files, serial ports and the `KUSER_SHARED_DATA` page. Calls that can't work on a Mac fail with the documented Windows error.
- **Registry.** `advapi32` keys and values go to `CFPreferences` plists in `~/Library/Preferences/`.
- **Classic Win32 GUI.** A window manager and GDI rasterizer of Rosettost's own, written against Windows behaviour and drawn into AppKit windows: messages and timers, dialogs from resources, the standard controls, the comctl32 controls (tree view, list view, toolbar, status bar, tabs and others), the common file dialogs as Mac open and save panels, the clipboard on `NSPasteboard`, and menus in the Mac menu bar. Quit (<kbd>Cmd</kbd>+<kbd>Q</kbd>) sends `WM_CLOSE`, so the app shuts down through its own code. Apps draw the classic Windows look, because there are no visual styles, and printing fails as it does with no printer installed.

## Programs and DLLs

- **x64 executables without base relocations** (old MinGW builds such as the official Lua and Perl ones) load at their preferred base when it's free, which their code and data hold as constants. On a Mac it isn't free below 4 GB, because macOS reserves the low 4 GB of every 64-bit process, so the official Lua and Perl x64 builds (based at `0x400000`) load elsewhere: the translator finds their own addresses in their code and data and patches them, and `convert` says how many. This finds addresses by their values, so `inspect` lists the places it couldn't settle for sure (see [Executables without relocations](scope.md#executables-without-relocations)). Windows itself doesn't load ARM64 images without relocations, so Rosettost refuses those.
- **Companion DLLs** next to the `.exe` are found recursively and linked into one image, with export forwarders, `DllMain` attach and detach (thread notifications included), and `LoadLibrary` and `GetProcAddress`. A DLL the program only loads by name goes in with `--load-dll`.
- **Static TLS** (`__declspec(thread)`, `thread_local`) gets a block per thread and module, and TLS callbacks run for process and thread attach and detach.
- **Delay-loaded imports** are resolved at startup like normal imports.
- **Programs that start themselves**, such as busybox for each pipeline stage, start their own translated binary.
- **Other Windows programs** can't be started from a converted app: `CreateProcess` runs native Mac programs found on `PATH`, and a native `tool` also answers for `tool.exe`. The guest sees `PATH` as a Windows list, and children can start suspended and be put in job objects (see [scope.md](scope.md#path-and-finding-programs)).
