//! Loader features real apps depend on: static TLS with TLS callbacks (x64, ARM64 and x86),
//! delay-loaded imports, and executables without base relocations, which only run at their
//! preferred base. The fixtures are built with clang for `*-pc-windows-msvc` and lld-link, then
//! translated with `--host-binary` and run.
//!
//! Needs clang and lld-link (set `ROSETTOST_LLD_LINK` if lld-link is not on PATH), plus the
//! i686 MinGW kernel32 import library for the x86 fixtures.

mod common;

use std::fs;
use std::path::{Path, PathBuf};
use std::process::{Command, Output};

fn fixture(name: &str) -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR"))
        .join("../../tests/fixtures")
        .join(name)
}

fn runs(cmd: &Path, arg: &str) -> bool {
    Command::new(cmd)
        .arg(arg)
        .output()
        .is_ok_and(|o| o.status.success())
}

fn find_lld_link() -> Option<PathBuf> {
    if let Some(p) = std::env::var_os("ROSETTOST_LLD_LINK") {
        return Some(PathBuf::from(p));
    }
    let mut candidates: Vec<PathBuf> = ["lld-link", "lld-link-20", "lld-link-19", "lld-link-18"]
        .iter()
        .map(PathBuf::from)
        .collect();
    if let Ok(entries) = fs::read_dir("/usr/lib") {
        for e in entries.flatten() {
            if e.file_name().to_string_lossy().starts_with("llvm-") {
                candidates.push(e.path().join("bin/lld-link"));
            }
        }
    }
    candidates.push(PathBuf::from("/opt/rocm/llvm/bin/lld-link"));
    candidates.into_iter().find(|c| runs(c, "--version"))
}

/// The i686 kernel32 import library from MinGW (lld-link reads it like an MSVC one).
/// Asks the cross compiler where it is, so Linux and Homebrew layouts both work.
fn mingw_kernel32_x86() -> Option<PathBuf> {
    let out = Command::new("i686-w64-mingw32-gcc")
        .arg("-print-file-name=libkernel32.a")
        .output()
        .ok()?;
    let path = PathBuf::from(String::from_utf8_lossy(&out.stdout).trim());
    // gcc prints the bare name back when it can't find the file.
    (out.status.success() && path.is_absolute() && path.is_file()).then_some(path)
}

struct Toolchain {
    lld_link: PathBuf,
    dir: PathBuf,
}

/// Finds clang and lld-link. A missing tool fails the test, unless
/// ROSETTOST_ALLOW_MISSING_TOOLCHAIN=1 makes this return `None`.
fn toolchain(test: &str) -> Option<Toolchain> {
    if !common::require_tool("clang") {
        return None;
    }
    let Some(lld_link) = find_lld_link() else {
        eprintln!("{test} needs lld-link (the `lld` package, or ROSETTOST_LLD_LINK)");
        common::tool_missing("lld-link");
        return None;
    };
    let dir = std::env::temp_dir().join(format!("rosettost_loader_{test}_{}", std::process::id()));
    let _ = fs::remove_dir_all(&dir);
    fs::create_dir_all(&dir).unwrap();
    Some(Toolchain { lld_link, dir })
}

fn assert_ok(what: &str, out: &Output) {
    assert!(
        out.status.success(),
        "{what} failed ({:?}):\nstdout: {}\nstderr: {}",
        out.status.code(),
        String::from_utf8_lossy(&out.stdout),
        String::from_utf8_lossy(&out.stderr)
    );
}

impl Toolchain {
    fn path(&self, name: &str) -> PathBuf {
        self.dir.join(name)
    }

    /// An MSVC-style import library built from a fixture `.def`.
    fn import_lib(&self, def: &str, machine: &str) -> PathBuf {
        let lib = self.path(&format!("{def}_{machine}.lib"));
        let out = Command::new(&self.lld_link)
            .arg("/lib")
            .arg(format!("/def:{}", fixture(def).display()))
            .arg(format!("/machine:{machine}"))
            .arg(format!("/out:{}", lib.display()))
            .output()
            .unwrap();
        assert_ok("lld-link /lib", &out);
        lib
    }

    fn compile(&self, target: &str, src: &str, obj: &str, defines: &[&str]) -> PathBuf {
        let obj = self.path(obj);
        let out = Command::new("clang")
            .arg(format!("--target={target}"))
            .args([
                "-O2",
                "-ffreestanding",
                "-fno-builtin",
                "-fno-stack-protector",
                "-Wall",
                "-Werror",
                "-c",
            ])
            .args(defines.iter().map(|d| format!("-D{d}")))
            .arg(fixture(src))
            .arg("-o")
            .arg(&obj)
            .output()
            .unwrap();
        assert_ok(&format!("clang --target={target} {src}"), &out);
        obj
    }

    fn link(&self, args: &[&str], inputs: &[&Path], out_name: &str) -> PathBuf {
        let out_path = self.path(out_name);
        let out = Command::new(&self.lld_link)
            .args(["/nodefaultlib"])
            .args(args)
            .args(inputs)
            .arg(format!("/out:{}", out_path.display()))
            .output()
            .unwrap();
        assert_ok(&format!("lld-link {out_name}"), &out);
        out_path
    }
}

fn rosettost(args: &[&str], exe: &Path) -> Output {
    Command::new(env!("CARGO_BIN_EXE_rosettost"))
        .args(args)
        .arg(exe)
        .output()
        .unwrap()
}

/// Translates `exe` to a host binary beside it and runs it.
fn translate_and_run(exe: &Path) -> Output {
    let inspect = rosettost(&["inspect"], exe);
    assert_ok("rosettost inspect", &inspect);
    let report = String::from_utf8_lossy(&inspect.stdout);
    assert!(
        report.contains("Status: READY"),
        "{} is not READY:\n{report}",
        exe.display()
    );
    let bin = exe.with_extension("bin");
    let conv = Command::new(env!("CARGO_BIN_EXE_rosettost"))
        .args(["convert", "--host-binary"])
        .arg(exe)
        .arg("-o")
        .arg(&bin)
        .output()
        .unwrap();
    assert_ok("rosettost convert", &conv);
    Command::new(&bin)
        .current_dir(exe.parent().unwrap())
        .output()
        .unwrap()
}

/// Every check passed, the done marker printed, and the DLL_PROCESS_DETACH callback ran last.
fn assert_tls_fixture_passed(out: &Output, what: &str) {
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(
        out.status.success() && !stdout.contains("FAIL"),
        "{what} exited {:?}:\n{stdout}\nstderr: {}",
        out.status.code(),
        String::from_utf8_lossy(&out.stderr)
    );
    assert!(
        stdout.ends_with("tls_static=ok\nprocess_detach=ok\n"),
        "{what}: missing done marker or DLL_PROCESS_DETACH callback:\n{stdout}"
    );
}

/// Builds tls_static.c for `target` (alone, and with tls_dll.dll when `with_dll`) and checks
/// TLS blocks, callbacks and thread notifications.
fn run_tls_fixture(tc: &Toolchain, target: &str, machine: &str, with_dll: bool) {
    let k32 = tc.import_lib("loader_kernel32.def", machine);
    let entry = ["/entry:entry", "/subsystem:console"];

    let obj = tc.compile(target, "tls_static.c", &format!("tls_{machine}.obj"), &[]);
    let exe = tc.link(&entry, &[&obj, &k32], &format!("tls_{machine}.exe"));
    assert_tls_fixture_passed(&translate_and_run(&exe), &format!("{machine} TLS exe"));

    if with_dll {
        let dll_obj = tc.compile(target, "tls_dll.c", &format!("tls_dll_{machine}.obj"), &[]);
        let implib = tc.path("tls_dll.lib");
        tc.link(
            &[
                "/dll",
                "/entry:DllMain",
                &format!("/implib:{}", implib.display()),
            ],
            &[&dll_obj, &k32],
            "tls_dll.dll",
        );
        let obj = tc.compile(
            target,
            "tls_static.c",
            &format!("tls_app_{machine}.obj"),
            &["WITH_DLL"],
        );
        let exe = tc.link(
            &entry,
            &[&obj, &k32, &implib],
            &format!("tls_app_{machine}.exe"),
        );
        assert_tls_fixture_passed(
            &translate_and_run(&exe),
            &format!("{machine} TLS exe with a TLS DLL"),
        );

        // The main thread calls ExitThread while a worker runs on.
        let obj = tc.compile(
            target,
            "tls_main_exit.c",
            &format!("tls_main_exit_{machine}.obj"),
            &[],
        );
        let exe = tc.link(
            &entry,
            &[&obj, &k32, &implib],
            &format!("tls_main_exit_{machine}.exe"),
        );
        let out = translate_and_run(&exe);
        let stdout = String::from_utf8_lossy(&out.stdout);
        assert!(
            out.status.success()
                && !stdout.contains("FAIL")
                && stdout.ends_with("tls_main_exit=ok\n"),
            "{machine} main-thread ExitThread exited {:?}:\n{stdout}\nstderr: {}",
            out.status.code(),
            String::from_utf8_lossy(&out.stderr)
        );
    }
}

#[test]
fn x64_static_tls_callbacks_and_threads() {
    let Some(tc) = toolchain("x64_tls") else {
        return;
    };
    run_tls_fixture(&tc, "x86_64-pc-windows-msvc", "x64", true);
    let _ = fs::remove_dir_all(&tc.dir);
}

#[test]
fn arm64_static_tls_callbacks_and_threads() {
    let Some(tc) = toolchain("arm64_tls") else {
        return;
    };
    run_tls_fixture(&tc, "aarch64-pc-windows-msvc", "arm64", true);
    let _ = fs::remove_dir_all(&tc.dir);
}

/// x86 guest threads: each CreateThread thread gets its own TEB, TLS blocks and thread
/// notifications, with and without a TLS DLL, and the main thread can ExitThread.
#[test]
fn x86_static_tls_callbacks_and_threads() {
    let Some(tc) = toolchain("x86_tls") else {
        return;
    };
    let Some(k32) = mingw_kernel32_x86() else {
        common::tool_missing("i686-w64-mingw32 libkernel32.a");
        return;
    };
    let target = "i686-pc-windows-msvc";
    let entry = ["/entry:entry", "/subsystem:console", "/safeseh:no"];
    let obj = tc.compile(target, "tls_static.c", "tls_x86.obj", &[]);
    let exe = tc.link(&entry, &[&obj, &k32], "tls_x86.exe");
    assert_tls_fixture_passed(&translate_and_run(&exe), "x86 TLS exe");

    let dll_obj = tc.compile(target, "tls_dll.c", "tls_dll_x86.obj", &[]);
    let implib = tc.path("tls_dll.lib");
    tc.link(
        &[
            "/dll",
            "/entry:DllMain",
            "/safeseh:no",
            &format!("/implib:{}", implib.display()),
        ],
        &[&dll_obj, &k32],
        "tls_dll.dll",
    );
    let obj = tc.compile(target, "tls_static.c", "tls_app_x86.obj", &["WITH_DLL"]);
    let exe = tc.link(&entry, &[&obj, &k32, &implib], "tls_app_x86.exe");
    assert_tls_fixture_passed(&translate_and_run(&exe), "x86 TLS exe with a TLS DLL");

    let obj = tc.compile(target, "tls_main_exit.c", "tls_main_exit_x86.obj", &[]);
    let exe = tc.link(&entry, &[&obj, &k32, &implib], "tls_main_exit_x86.exe");
    let out = translate_and_run(&exe);
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(
        out.status.success() && !stdout.contains("FAIL") && stdout.ends_with("tls_main_exit=ok\n"),
        "x86 main-thread ExitThread exited {:?}:\n{stdout}\nstderr: {}",
        out.status.code(),
        String::from_utf8_lossy(&out.stderr)
    );
    let _ = fs::remove_dir_all(&tc.dir);
}

/// Lua's and Perl's official x64 builds and Go programs have no relocations. Rosettost maps such
/// an image at its preferred base when the program starts. The base here is above 4 GB, where
/// macOS has room too (it reserves the low 4 GB of every process).
#[test]
fn x64_exe_without_relocations_runs_at_its_preferred_base() {
    let Some(tc) = toolchain("x64_fixed") else {
        return;
    };
    let k32 = tc.import_lib("loader_kernel32.def", "x64");
    let obj = tc.compile(
        "x86_64-pc-windows-msvc",
        "x64_fixed_base.c",
        "fixed64.obj",
        &["FIXED_BASE=0x150000000ull"],
    );
    let exe = tc.link(
        &[
            "/entry:entry",
            "/subsystem:console",
            "/fixed",
            "/base:0x150000000",
        ],
        &[&obj, &k32],
        "fixed64.exe",
    );
    let out = translate_and_run(&exe);
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(
        out.status.success() && !stdout.contains("FAIL") && stdout.ends_with("x64_fixed_base=ok\n"),
        "fixed-base x64 exe exited {:?}:\n{stdout}\nstderr: {}",
        out.status.code(),
        String::from_utf8_lossy(&out.stderr)
    );
    let _ = fs::remove_dir_all(&tc.dir);
}

/// The same at base 0x400000, where old MinGW x64 builds (Lua's, Perl's) sit. macOS reserves the
/// low 4 GB, so there the image moves: the translator found its addresses in code and data and
/// the loader patches them. On Linux it loads at 0x400000 as before, and the second run forces
/// the move with ROSETTOST_TEST_MOVE_IMAGE=1 so both systems exercise it.
#[test]
fn x64_exe_without_relocations_below_4gb_moves_when_its_base_is_taken() {
    let Some(tc) = toolchain("x64_fixed_low") else {
        return;
    };
    let k32 = tc.import_lib("loader_kernel32.def", "x64");
    let obj = tc.compile(
        "x86_64-pc-windows-msvc",
        "x64_fixed_base.c",
        "fixed64_low.obj",
        &["FIXED_BASE=0x400000ull", "MAY_MOVE", "ABS_REFS"],
    );
    let exe = tc.link(
        &[
            "/entry:entry",
            "/subsystem:console",
            "/fixed",
            "/base:0x400000",
            "/largeaddressaware:no",
        ],
        &[&obj, &k32],
        "fixed64_low.exe",
    );
    // inspect lists the 32-bit immediates (push and mov r32) as sites to check
    let inspect = rosettost(&["inspect"], &exe);
    let report = String::from_utf8_lossy(&inspect.stdout);
    assert!(
        report.contains("[moves_image]")
            && !report.contains("[relocs_stripped]")
            && report.matches("[moved_image_imm32]").count() == 2,
        "inspect doesn't describe the move:\n{report}"
    );
    let out = translate_and_run(&exe);
    let stdout = String::from_utf8_lossy(&out.stdout);
    let expected = if cfg!(target_os = "macos") {
        "image moved\n"
    } else {
        "image at preferred base\n"
    };
    assert!(
        out.status.success()
            && !stdout.contains("FAIL")
            && stdout.contains(expected)
            && stdout.ends_with("x64_fixed_base=ok\n"),
        "fixed-base x64 exe at 0x400000 exited {:?}:\n{stdout}\nstderr: {}",
        out.status.code(),
        String::from_utf8_lossy(&out.stderr)
    );
    let forced = Command::new(exe.with_extension("bin"))
        .current_dir(exe.parent().unwrap())
        .env("ROSETTOST_TEST_MOVE_IMAGE", "1")
        .output()
        .unwrap();
    let stdout = String::from_utf8_lossy(&forced.stdout);
    assert!(
        forced.status.success()
            && !stdout.contains("FAIL")
            && stdout.contains("image moved\n")
            && stdout.ends_with("x64_fixed_base=ok\n"),
        "fixed-base x64 exe moved on purpose exited {:?}:\n{stdout}\nstderr: {}",
        forced.status.code(),
        String::from_utf8_lossy(&forced.stderr)
    );
    let _ = fs::remove_dir_all(&tc.dir);
}

/// When readable memory already holds the preferred range, a pointer the translator missed would
/// read it instead of faulting, so the image doesn't move and the program stops as before. A Mac
/// can't map anything below 4 GB, so this case only exists elsewhere.
#[test]
fn x64_image_does_not_move_over_readable_memory() {
    if cfg!(target_os = "macos") {
        return;
    }
    let Some(tc) = toolchain("x64_fixed_occupied") else {
        return;
    };
    let k32 = tc.import_lib("loader_kernel32.def", "x64");
    let obj = tc.compile(
        "x86_64-pc-windows-msvc",
        "x64_fixed_base.c",
        "fixed64_occupied.obj",
        &["FIXED_BASE=0x400000ull", "MAY_MOVE", "MISSED_POINTER"],
    );
    let exe = tc.link(
        &[
            "/entry:entry",
            "/subsystem:console",
            "/fixed",
            "/base:0x400000",
        ],
        &[&obj, &k32],
        "fixed64_occupied.exe",
    );
    let bin = exe.with_extension("bin");
    let conv = rosettost(
        &["convert", "--host-binary", "-o", bin.to_str().unwrap()],
        &exe,
    );
    assert_ok("rosettost convert", &conv);
    let out = Command::new(&bin)
        .current_dir(exe.parent().unwrap())
        .env("ROSETTOST_TEST_OCCUPY_BASE", "1")
        .output()
        .unwrap();
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(
        !out.status.success()
            && out.stdout.is_empty()
            && stderr.contains("must load at 0x400000, but that address range is in use"),
        "the image ran over readable memory, exit {:?}\nstdout: {}\nstderr: {stderr}",
        out.status.code(),
        String::from_utf8_lossy(&out.stdout)
    );
    let _ = fs::remove_dir_all(&tc.dir);
}

/// A pointer the translator can't patch (unaligned in a packed struct) faults once the image has
/// moved, and the fault message says which RVA it was.
#[test]
fn x64_moved_image_names_a_pointer_the_translator_missed() {
    let Some(tc) = toolchain("x64_fixed_missed") else {
        return;
    };
    let k32 = tc.import_lib("loader_kernel32.def", "x64");
    let obj = tc.compile(
        "x86_64-pc-windows-msvc",
        "x64_fixed_base.c",
        "fixed64_missed.obj",
        &["FIXED_BASE=0x400000ull", "MAY_MOVE", "MISSED_POINTER"],
    );
    let exe = tc.link(
        &[
            "/entry:entry",
            "/subsystem:console",
            "/fixed",
            "/base:0x400000",
        ],
        &[&obj, &k32],
        "fixed64_missed.exe",
    );
    let inspect = rosettost(&["inspect"], &exe);
    let report = String::from_utf8_lossy(&inspect.stdout);
    assert!(
        report.contains("[moved_image_unaligned]"),
        "inspect doesn't list the unaligned pointer:\n{report}"
    );
    let bin = exe.with_extension("bin");
    let conv = rosettost(
        &["convert", "--host-binary", "-o", bin.to_str().unwrap()],
        &exe,
    );
    assert_ok("rosettost convert", &conv);
    let out = Command::new(&bin)
        .current_dir(exe.parent().unwrap())
        .env("ROSETTOST_TEST_MOVE_IMAGE", "1")
        .output()
        .unwrap();
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(
        !out.status.success()
            && stderr.contains("of the image at the base it was linked for (0x400000)")
            && stderr.contains("didn't find this pointer"),
        "the missed pointer exited {:?}\nstdout: {}\nstderr: {stderr}",
        out.status.code(),
        String::from_utf8_lossy(&out.stdout)
    );
    let _ = fs::remove_dir_all(&tc.dir);
}

/// Windows doesn't load ARM64 images without relocations, and lld-link refuses to make one, so
/// the test marks a normal one as relocation-free. Rosettost must refuse it rather than run it
/// with the functions its data points to undiscovered.
#[test]
fn arm64_exe_without_relocations_is_refused() {
    let Some(tc) = toolchain("arm64_fixed") else {
        return;
    };
    let k32 = tc.import_lib("loader_kernel32.def", "arm64");
    let obj = tc.compile(
        "aarch64-pc-windows-msvc",
        "x64_fixed_base.c",
        "fixed_a64.obj",
        &["FIXED_BASE=0x140000000ull"],
    );
    let exe = tc.link(
        &["/entry:entry", "/subsystem:console"],
        &[&obj, &k32],
        "fixed_a64.exe",
    );
    let mut bytes = fs::read(&exe).unwrap();
    let pe = u32::from_le_bytes(bytes[0x3c..0x40].try_into().unwrap()) as usize;
    bytes[pe + 22] |= 1; // IMAGE_FILE_RELOCS_STRIPPED in the COFF characteristics
    fs::write(&exe, &bytes).unwrap();
    let conv = Command::new(env!("CARGO_BIN_EXE_rosettost"))
        .args(["convert", "--host-binary"])
        .arg(&exe)
        .arg("-o")
        .arg(tc.path("fixed_a64.bin"))
        .output()
        .unwrap();
    let stderr = String::from_utf8_lossy(&conv.stderr);
    assert!(
        !conv.status.success() && stderr.contains("ARM64 executable without relocations"),
        "convert of a relocation-free ARM64 exe: {stderr}"
    );
    let _ = fs::remove_dir_all(&tc.dir);
}

#[test]
fn x86_exe_without_relocations_runs_at_its_preferred_base() {
    let Some(tc) = toolchain("x86_fixed") else {
        return;
    };
    let Some(k32) = mingw_kernel32_x86() else {
        common::tool_missing("i686-w64-mingw32 libkernel32.a");
        return;
    };
    let obj = tc.compile("i686-pc-windows-msvc", "x86_fixed_base.c", "fixed.obj", &[]);
    let link_args = |base: &'static str| {
        [
            "/entry:entry",
            "/subsystem:console",
            "/safeseh:no",
            "/fixed",
            base,
        ]
    };
    let exe = tc.link(&link_args("/base:0x01000000"), &[&obj, &k32], "fixed.exe");
    let out = translate_and_run(&exe);
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(
        out.status.success() && !stdout.contains("FAIL") && stdout.ends_with("x86_fixed_base=ok\n"),
        "fixed-base x86 exe exited {:?}:\n{stdout}\nstderr: {}",
        out.status.code(),
        String::from_utf8_lossy(&out.stderr)
    );

    // A base the 2 GiB guest address space can't hold must be refused, not relocated wrongly.
    let high = tc.link(
        &link_args("/base:0x70000000"),
        &[&obj, &k32],
        "fixed_high.exe",
    );
    let conv = Command::new(env!("CARGO_BIN_EXE_rosettost"))
        .args(["convert", "--host-binary"])
        .arg(&high)
        .arg("-o")
        .arg(tc.path("fixed_high.bin"))
        .output()
        .unwrap();
    let stderr = String::from_utf8_lossy(&conv.stderr);
    assert!(
        !conv.status.success() && stderr.contains("IMAGE_FILE_RELOCS_STRIPPED"),
        "convert of a fixed exe at 0x70000000: {stderr}"
    );
    let _ = fs::remove_dir_all(&tc.dir);
}

#[test]
fn delay_loaded_imports_resolve_at_startup() {
    let Some(tc) = toolchain("delay") else {
        return;
    };
    let target = "x86_64-pc-windows-msvc";
    let k32 = tc.import_lib("loader_kernel32.def", "x64");
    let crt = tc.import_lib("loader_msvcrt.def", "x64");
    let dll_obj = tc.compile(target, "tls_dll.c", "tls_dll.obj", &[]);
    let implib = tc.path("tls_dll.lib");
    tc.link(
        &[
            "/dll",
            "/entry:DllMain",
            &format!("/implib:{}", implib.display()),
        ],
        &[&dll_obj, &k32],
        "tls_dll.dll",
    );
    let obj = tc.compile(target, "delay_import.c", "delay.obj", &[]);
    let exe = tc.link(
        &[
            "/entry:entry",
            "/subsystem:console",
            "/delayload:KERNEL32.dll",
            "/delayload:tls_dll.dll",
        ],
        &[&obj, &k32, &crt, &implib],
        "delay.exe",
    );

    let inspect = rosettost(&["inspect", "--json"], &exe);
    assert_ok("rosettost inspect --json", &inspect);
    let report: serde_json::Value = serde_json::from_slice(&inspect.stdout).unwrap();
    assert_eq!(report["has_delay_imports"], true);
    let lowered: Vec<String> = report["supported_details"]
        .as_array()
        .unwrap()
        .iter()
        .map(|i| i["symbol"].as_str().unwrap().to_string())
        .collect();
    for sym in ["GetCurrentProcessId", "WriteFile", "dll_tls_get", "puts"] {
        assert!(
            lowered.iter().any(|s| s == sym),
            "{sym} missing from the audited imports: {lowered:?}"
        );
    }

    let out = translate_and_run(&exe);
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(
        out.status.success()
            && !stdout.contains("FAIL")
            && !stdout.contains("delay_helper_reached")
            && stdout.ends_with("delay_import=ok\n"),
        "delay-load exe exited {:?}:\n{stdout}\nstderr: {}",
        out.status.code(),
        String::from_utf8_lossy(&out.stderr)
    );
    let _ = fs::remove_dir_all(&tc.dir);
}
