# Using the rosettost command

`rosettost` has three commands: `inspect` checks a Windows binary, `run` translates it and runs it at once, and `convert` writes a Mac `.app` bundle. All three read the `.exe` and the companion DLLs in its folder.

## inspect

```bash
rosettost inspect path/to/app.exe
```

`inspect` prints the architecture, the subsystem (console or GUI), the companion DLLs it found, how each imported Windows API is lowered, the instructions the lifter can't translate yet, and a status on the last line:

| Status                                                      | Meaning                                                                                                                                                                                                             |
| ----------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `READY`                                                     | Every import is lowered and every lifted instruction is translated.                                                                                                                                                 |
| `READY with N unsupported instruction sites in M functions` | The app converts, but N instructions compile to a runtime trap. The app stops if it reaches one, which is often never, for example when the code checks CPUID for AVX-512 first. `convert` prints the same warning. |
| `BLOCKED`                                                   | Unsupported imports, architecture or format. `convert` refuses the binary unless `--allow-stubs` covers the imports.                                                                                                |

| Option              | What it does                                                            |
| ------------------- | ----------------------------------------------------------------------- |
| `--dll-dir <DIR>`   | Also look for companion DLLs in this folder. Repeatable.                |
| `--load-dll <FILE>` | Also link a DLL the program only loads by name at run time. Repeatable. |
| `--json`            | Print the report as JSON.                                               |

The official `sqlite3.exe` reports `READY with 4 unsupported instruction sites in 1 functions`. The four are AVX-512 instructions, and a translated app reports a CPU without AVX-512, so code that checks the CPU first never runs them.

## run

```bash
rosettost run path/to/app.exe -- --version
```

`run` translates the app into a native binary for the machine you're on and runs it. Everything after `--` goes to the app, and `run` exits with the app's exit status, so you can use it in scripts and pipelines.

The first run of an app translates it, which takes from a few seconds to a few minutes (see [How long a translation takes](#how-long-a-translation-takes)). `run` keeps each translation in a cache, so the next run starts at once:

- macOS: `~/Library/Caches/rosettost`
- Linux: `$XDG_CACHE_HOME/rosettost`, or `~/.cache/rosettost`

The cache key covers the bytes of the `.exe` and its companion DLLs, the Rosettost build, `ROSETTOST_OPT_LEVEL` and `ROSETTOST_RESUMABLE`. Pass `--no-cache` to translate from scratch, set `ROSETTOST_CACHE_DIR` to use another folder, and delete the folder to clear it. If the cache folder can't be written, or another user could write to it, `run` prints a warning and translates into a temporary folder instead.

| Option              | What it does                                                                                            |
| ------------------- | ------------------------------------------------------------------------------------------------------- |
| `--dll-dir <DIR>`   | Also look for companion DLLs in this folder. Repeatable.                                                |
| `--load-dll <FILE>` | Also link a DLL the program only loads by name, such as a plugin or a Python `.pyd` module. Repeatable. |
| `--allow-stubs`     | Link unsupported imports as stubs that log each call, instead of refusing the binary.                   |
| `--no-cache`        | Translate from scratch without reading or writing the cache.                                            |

## convert

On a Mac, `convert` writes an Apple Silicon `.app` bundle with an `Info.plist` and the app's icon, and signs it ad hoc:

```bash
rosettost convert path/to/app.exe -o MyApp.app
```

It ends with a line that says where the time went, such as `Time: 31.1 s (read and lift 0.6 s, write C 0.2 s, clang 30.2 s for 30 units on 6 jobs, link 0.1 s)`. A console app's binary is in `MyApp.app/Contents/MacOS/` and runs from a terminal. A GUI app opens like any other Mac app.

On Linux, `convert` can't link a Mac binary. Two options build something else instead:

| Option          | Output                                                                                                    |
| --------------- | --------------------------------------------------------------------------------------------------------- |
| `--emit-only`   | The `.app` skeleton and the generated C and Objective-C source, without running clang. Works on any host. |
| `--host-binary` | A native binary for the machine you're on, which the end-to-end tests run on Linux.                       |

`convert` also takes `--dll-dir`, `--load-dll` and `--allow-stubs`, as `run` does.

## How long a translation takes

Almost all of a translation is clang. Rosettost splits the lifted code into translation units of similar size and compiles them in parallel, one clang process per core, as long as the estimated memory of the running processes fits in three quarters of the free memory. On a terminal, `convert` and `run` show the compile progress while a translation takes longer than a second.

Times for `convert --host-binary` on a 6-core Linux machine with clang 18:

| App                         |   Time | Largest clang process |
| --------------------------- | -----: | --------------------: |
| NASM                        |  3.5 s |                148 MB |
| jq                          |  5.6 s |                187 MB |
| zstd                        | 16.5 s |                148 MB |
| sqlite3                     | 31.4 s |                300 MB |
| ripgrep                     | 36.2 s |                377 MB |
| Notepad++                   | 50.0 s |                319 MB |
| Python with `python312.dll` | 76.5 s |                597 MB |

Lifting is quick next to clang, and its memory grows with the size of the program's code. Rosettost writes each lifted function's C to a scratch file as soon as it is lifted, and `inspect` only counts the unsupported instructions in it, so neither keeps the whole program's C in memory. On the same machine, `inspect` takes 1.3 s and 29 MB for Notepad++, 42 s and 330 MB for ffmpeg (105 MB of x64 code), and 2 min 19 s and 1.9 GB for pandoc, whose GHC code has no unwind data and lifts to very large functions. `convert --emit-only` writes 3.4 GB of C for ffmpeg in 50 s with a peak of 380 MB. The scratch file sits in the folder the output goes to and is as large as the C, so that filesystem needs free space for about twice the C. It has no name in the folder, so it disappears when the conversion ends, also when you stop it with Ctrl-C.

## Environment variables

| Variable              | Default                                   | What it does                                                                                            |
| --------------------- | ----------------------------------------- | ------------------------------------------------------------------------------------------------------- |
| `ROSETTOST_CACHE_DIR` | The per-user cache folder above           | Where `run` keeps translations.                                                                         |
| `ROSETTOST_JOBS`      | One per core                              | The most clang processes that run at once.                                                              |
| `ROSETTOST_OPT_LEVEL` | `1` for more than 256 functions, else `2` | The clang optimization level for the lifted code: `0`, `1` or `2`. `0` builds fastest and runs slowest. |
| `ROSETTOST_RESUMABLE` | Unset                                     | `1` translates an x64 program so its code can continue at any return address, for programs that switch stacks themselves (coroutine libraries). See [Programs that switch stacks](stack.md#programs-that-switch-stacks). |

These help when an app misbehaves after translation:

| Variable                      | What it does                                                                                                                                                                                                                           |
| ----------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `ROSETTOST_TRACE_CRASH=1`     | Adds the native stack to a trap message. Its `fn_<rva>` frames name the guest functions.                                                                                                                                               |
| `ROSETTOST_TRACE_EH=1`        | Prints every frame the exception dispatcher and the unwinder walk, and every resume.                                                                                                                                                   |
| `ROSETTOST_GUI_TRACE=api`     | Prints each GUI API call with its first four arguments.                                                                                                                                                                                |
| `ROSETTOST_GUI_SCRIPT=<file>` | On a Mac, drives a GUI app from a script of mouse and keyboard events, menu picks, dialog answers and PNG snapshots, sent to the app's own windows. The commands are listed at the top of `crates/rosettost-codegen/src/gui/script.c`. |

## What a converted app can reach

Rosettost has no account and no server, and it uploads nothing: the `.exe`, the generated C and the finished app stay on your disk. A converted app reaches the same things the original would on Windows:

- **Files.** A converted app reads and writes the Mac's real disk with your permissions. `C:\Users\you\notes.txt` and `/Users/you/notes.txt` are the same file. Other drive letters and network paths fail with the usual Windows errors. The full mapping is in [scope.md](scope.md#macos-path-and-registry-mapping).
- **Registry.** Keys the app writes under `HKEY_CURRENT_USER` go to a plist in `~/Library/Preferences/`.
- **Translations.** `run` keeps its builds in the cache folder described under [run](#run). Delete the folder to clear it.
- **Network.** Rosettost itself never connects anywhere. A converted app connects only where the original would, such as PuTTY to the server you type in.

Rosettost has no telemetry.
