//! End-to-end tests for the Windows C runtime lowering. The `crt_*_win64.c` fixtures link
//! MinGW's full CRT startup against msvcrt.dll; `crt_ucrt.c` is an MSVC-style UCRT program
//! built with clang and lld-link for x64 and ARM64. Each fixture prints `ok <check>` or
//! `FAIL <check>` and a final `<tag>=ok`.

mod common;

use std::fs;
use std::io::Write as _;
use std::path::{Path, PathBuf};
use std::process::{Command, Output, Stdio};

fn repo_root() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR"))
        .parent()
        .unwrap()
        .parent()
        .unwrap()
        .to_path_buf()
}

fn fixtures() -> PathBuf {
    repo_root().join("tests/fixtures")
}

fn fresh_dir(name: &str) -> PathBuf {
    let dir = std::env::temp_dir().join(format!("rosettost_crt_{name}_{}", std::process::id()));
    let _ = fs::remove_dir_all(&dir);
    fs::create_dir_all(&dir).unwrap();
    dir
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

fn convert(exe: &Path, bin: &Path) {
    let conv = Command::new(env!("CARGO_BIN_EXE_rosettost"))
        .args(["convert", "--host-binary"])
        .arg(exe)
        .arg("-o")
        .arg(bin)
        .output()
        .unwrap();
    assert_ok("rosettost convert", &conv);
}

/// Compiles `tests/fixtures/<fixture>.c` with MinGW and its normal C runtime startup, then
/// translates it to a host binary in `dir`. Returns `None` when MinGW is missing and
/// ROSETTOST_ALLOW_MISSING_TOOLCHAIN=1 allows skipping.
fn build_mingw(dir: &Path, fixture: &str) -> Option<PathBuf> {
    build_mingw_with(dir, fixture, &[])
}

/// [`build_mingw`] with extra libraries (import libraries) on the link line.
fn build_mingw_with(dir: &Path, fixture: &str, libs: &[PathBuf]) -> Option<PathBuf> {
    if !common::require_tool("x86_64-w64-mingw32-gcc") {
        return None;
    }
    let exe = dir.join(format!("{fixture}.exe"));
    // -fno-builtin keeps GCC from folding printf calls with its own rules; MinGW's own printf
    // (__USE_MINGW_ANSI_STDIO) would bypass msvcrt.dll.
    let cc = Command::new("x86_64-w64-mingw32-gcc")
        .args([
            "-O2",
            "-fno-builtin",
            "-Wno-format",
            "-D__USE_MINGW_ANSI_STDIO=0",
        ])
        .args(common::mingw_msvcrt_flags("x86_64-w64-mingw32-gcc"))
        .arg("-I")
        .arg(fixtures())
        .arg(fixtures().join(format!("{fixture}.c")))
        .arg("-o")
        .arg(&exe)
        .args(libs)
        .output()
        .unwrap();
    assert_ok("x86_64-w64-mingw32-gcc", &cc);
    let bin = dir.join(fixture);
    convert(&exe, &bin);
    Some(bin)
}

fn run(bin: &Path, cwd: &Path, args: &[&str], env: &[(&str, &str)], stdin: &str) -> Output {
    let mut child = Command::new(bin)
        .args(args)
        .envs(env.iter().copied())
        .current_dir(cwd)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .unwrap();
    child
        .stdin
        .take()
        .unwrap()
        .write_all(stdin.as_bytes())
        .unwrap();
    child.wait_with_output().unwrap()
}

fn assert_checks(out: &Output, tag: &str) -> String {
    assert_checks_min(out, tag, 11)
}

/// assert_checks for a fixture with at least `min` checks.
fn assert_checks_min(out: &Output, tag: &str, min: usize) -> String {
    let stdout = String::from_utf8_lossy(&out.stdout).into_owned();
    let checks = stdout.lines().filter(|l| l.starts_with("ok ")).count();
    assert!(
        !stdout.contains("FAIL") && stdout.contains(&format!("{tag}=ok")) && checks >= min,
        "{tag} reported failures (exit {:?}):\n{stdout}\nstderr: {}",
        out.status.code(),
        String::from_utf8_lossy(&out.stderr)
    );
    stdout
}

#[test]
fn printf_family_formats_like_msvcrt() {
    let tmp = fresh_dir("printf");
    let Some(bin) = build_mingw(&tmp, "crt_printf_win64") else {
        return;
    };
    let out = run(&bin, &tmp, &[], &[], "");
    let stdout = assert_checks(&out, "crt_printf");
    assert_ok("crt_printf", &out);
    for line in ["printf-out 7\n", "fprintf-out 005\n", "wide-out café € 9\n"] {
        assert!(stdout.contains(line), "missing {line:?} in:\n{stdout}");
    }
    assert_eq!(String::from_utf8_lossy(&out.stderr), "to-stderr ok\n");
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn scanf_family_parses_like_msvcrt() {
    let tmp = fresh_dir("scanf");
    let Some(bin) = build_mingw(&tmp, "crt_scanf_win64") else {
        return;
    };
    let out = run(&bin, &tmp, &[], &[], "77 stdin-word\n");
    assert_checks(&out, "crt_scanf");
    assert_ok("crt_scanf", &out);
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn strings_numbers_locale_and_sorting() {
    let tmp = fresh_dir("strings");
    let Some(bin) = build_mingw(&tmp, "crt_strings_win64") else {
        return;
    };
    let out = run(&bin, &tmp, &[], &[], "");
    assert_checks(&out, "crt_strings");
    assert_ok("crt_strings", &out);
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn msvcp60_string_keeps_the_vc6_layout_and_semantics() {
    if !common::require_tool("x86_64-w64-mingw32-dlltool") {
        return;
    }
    let tmp = fresh_dir("msvcp60");
    // MinGW can't emit MSVC-mangled names, so the .def maps C names to msvcp60's exports.
    let implib = tmp.join("libmsvcp60_vc6.a");
    let dlltool = Command::new("x86_64-w64-mingw32-dlltool")
        .arg("-d")
        .arg(fixtures().join("crt_msvcp60.def"))
        .arg("-l")
        .arg(&implib)
        .output()
        .unwrap();
    assert_ok("dlltool", &dlltool);
    let Some(bin) = build_mingw_with(&tmp, "crt_msvcp60_win64", &[implib]) else {
        return;
    };
    let dump = Command::new("x86_64-w64-mingw32-objdump")
        .arg("-p")
        .arg(tmp.join("crt_msvcp60_win64.exe"))
        .output()
        .unwrap();
    let dump = String::from_utf8_lossy(&dump.stdout);
    assert!(
        dump.contains(
            "??4?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QEAAAEAV01@PEBD@Z"
        ),
        "the fixture must import msvcp60's mangled names:\n{dump}"
    );
    let out = run(&bin, &tmp, &[], &[], "");
    assert_checks(&out, "crt_msvcp60");
    assert_ok("crt_msvcp60", &out);
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn programs_that_start_themselves_run_the_translation() {
    let tmp = fresh_dir("self_spawn");
    let Some(bin) = build_mingw(&tmp, "crt_self_spawn") else {
        return;
    };
    let out = run(&bin, &tmp, &[], &[], "");
    let stdout = assert_checks(&out, "crt_self_spawn");
    assert_ok("crt_self_spawn", &out);
    // Both _spawnv children print their arguments to the inherited standard output.
    assert_eq!(
        stdout.matches("child argc=4 [a] [b] [c]\n").count(),
        2,
        "{stdout}"
    );
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn c_runtime_spawn_and_exec_of_the_program_itself() {
    let tmp = fresh_dir("spawn_only");
    // build_mingw also converts; this test runs the .exe through `rosettost run` instead, so
    // the program's path is the Windows .exe, as for a user.
    let Some(_) = build_mingw(&tmp, "crt_spawn_only") else {
        return;
    };
    let out = Command::new(env!("CARGO_BIN_EXE_rosettost"))
        .arg("run")
        .arg(tmp.join("crt_spawn_only.exe"))
        .env("ROSETTOST_CACHE_DIR", tmp.join("cache"))
        .current_dir(&tmp)
        .output()
        .unwrap();
    let stdout = assert_checks_min(&out, "crt_spawn_only", 2);
    assert_ok("crt_spawn_only", &out);
    // The children see the argv[0] their parent chose.
    assert!(stdout.contains("child argv0=kid argc=2\n"), "{stdout}");
    assert!(stdout.contains("child argv0=kid2 argc=3\n"), "{stdout}");
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn streams_descriptors_and_file_system() {
    let tmp = fresh_dir("stdio");
    let Some(bin) = build_mingw(&tmp, "crt_stdio_win64") else {
        return;
    };
    let work = tmp.join("work");
    fs::create_dir_all(&work).unwrap();
    let out = run(&bin, &work, &[], &[], "");
    assert_checks(&out, "crt_stdio");
    assert_ok("crt_stdio", &out);
    // The files the fixture wrote are where its Windows paths said, as plain Mac files.
    assert_eq!(
        fs::read(work.join("b.txt")).unwrap(),
        b"line one\nline two\nxyz\ntail\n"
    );
    assert!(!work.join("sub").exists());
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn startup_environment_exit_handlers_signals_threads_and_setjmp() {
    let tmp = fresh_dir("startup");
    let Some(bin) = build_mingw(&tmp, "crt_startup_win64") else {
        return;
    };
    let out = run(
        &bin,
        &tmp,
        &["one", "two words"],
        &[("CRT_TEST_VAR", "value1")],
        "",
    );
    let stdout = assert_checks(&out, "crt_startup");
    assert_eq!(
        out.status.code(),
        Some(7),
        "exit(7) code; stdout:\n{stdout}"
    );
    // exit() runs atexit/_onexit handlers last registered first, after main's output.
    let tail: Vec<&str> = stdout
        .lines()
        .skip_while(|l| *l != "main done")
        .filter(|l| !l.starts_with("ok ") && !l.starts_with("crt_startup="))
        .collect();
    assert_eq!(tail, ["main done", "atexit 2", "onexit 3", "atexit 1"]);

    // longjmp into a function that has returned stops the process instead of jumping.
    let dead = run(&bin, &tmp, &["dead-longjmp"], &[], "");
    assert_eq!(dead.status.code(), Some(125));
    assert!(String::from_utf8_lossy(&dead.stdout).contains("calling longjmp"));
    let stderr = String::from_utf8_lossy(&dead.stderr);
    assert!(
        stderr.contains("longjmp to jmp_buf") && stderr.contains("not active"),
        "stderr: {stderr}"
    );

    // abort() runs the guest's SIGABRT handler and exits with code 3, as on Windows.
    let ab = run(&bin, &tmp, &["abort"], &[], "");
    assert_eq!(ab.status.code(), Some(3));
    assert_eq!(String::from_utf8_lossy(&ab.stdout), "sigabrt handler ran\n");

    // _execvpe searches PATH and passes the environment it was given.
    let ex = run(&bin, &tmp, &["execvpe"], &[], "");
    assert_eq!(String::from_utf8_lossy(&ex.stdout), "env=from-envp\n");

    // PATH is a Windows list in the CRT's environment and goes back to host form for a child.
    let path = run(&bin, &tmp, &["path"], &[("PATH", "/usr/bin:/bin")], "");
    assert_eq!(
        String::from_utf8_lossy(&path.stdout),
        "crt=C:\\usr\\bin;C:\\bin\nwide=C:\\usr\\bin;C:\\bin\npathext=.COM;.EXE;.BAT;.CMD\n\
         set=C:\\bin;C:\\usr\\bin\nchild=/bin:/usr/bin\nrc=0\n"
    );

    let job = run(&bin, &tmp, &["job"], &[], "");
    assert_eq!(String::from_utf8_lossy(&job.stdout), "in_job=1\n");

    // A host SIGINT runs the guest handler on a thread of its own.
    let mut child = Command::new(&bin)
        .arg("ctrl-c")
        .current_dir(&tmp)
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .unwrap();
    let mut reader = std::io::BufReader::new(child.stdout.take().unwrap());
    let mut line = String::new();
    std::io::BufRead::read_line(&mut reader, &mut line).unwrap();
    assert_eq!(line, "ready\n");
    let kill = Command::new("kill")
        .args(["-INT", &child.id().to_string()])
        .status()
        .unwrap();
    assert!(kill.success());
    line.clear();
    std::io::BufRead::read_line(&mut reader, &mut line).unwrap();
    assert_eq!(line, "handler ran on another thread\n");
    assert!(child.wait().unwrap().success());
    let _ = fs::remove_dir_all(&tmp);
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

/// Builds `crt_ucrt.c` for `target` with clang and lld-link, importing from ucrtbase.dll,
/// api-ms-win-crt-stdio-l1-1-0.dll, vcruntime140.dll and msvcrt.dll through `crt_ucrt_*.def`.
fn build_ucrt(dir: &Path, target: &str, machine: &str) -> Option<PathBuf> {
    if !common::require_tool("clang") {
        return None;
    }
    let Some(lld_link) = find_lld_link() else {
        common::tool_missing("lld-link");
        return None;
    };
    let mut libs = Vec::new();
    for def in ["ucrtbase", "stdio", "vcruntime", "msvcrt"] {
        let lib = dir.join(format!("{def}.lib"));
        let out = Command::new(&lld_link)
            .arg("/lib")
            .arg(format!(
                "/def:{}",
                fixtures().join(format!("crt_ucrt_{def}.def")).display()
            ))
            .arg(format!("/machine:{machine}"))
            .arg(format!("/out:{}", lib.display()))
            .output()
            .unwrap();
        assert_ok("lld-link /lib", &out);
        libs.push(lib);
    }
    let obj = dir.join("crt_ucrt.obj");
    // Vectorization is off so the fixture stays on the scalar SSE the x64 lifter translates.
    let cc = Command::new("clang")
        .arg(format!("--target={target}"))
        .args([
            "-O2",
            "-ffreestanding",
            "-fno-builtin",
            "-fno-stack-protector",
            "-fno-vectorize",
            "-fno-slp-vectorize",
            "-Wall",
            "-c",
        ])
        .arg(fixtures().join("crt_ucrt.c"))
        .arg("-o")
        .arg(&obj)
        .output()
        .unwrap();
    assert_ok("clang", &cc);
    let exe = dir.join("crt_ucrt.exe");
    let link = Command::new(&lld_link)
        .args(["/entry:entry", "/subsystem:console", "/nodefaultlib"])
        .arg(&obj)
        .args(&libs)
        .arg(format!("/out:{}", exe.display()))
        .output()
        .unwrap();
    assert_ok("lld-link", &link);
    let bin = dir.join("crt_ucrt");
    convert(&exe, &bin);
    Some(bin)
}

fn check_ucrt(target: &str, machine: &str, name: &str) {
    let tmp = fresh_dir(name);
    let Some(bin) = build_ucrt(&tmp, target, machine) else {
        return;
    };
    let out = run(&bin, &tmp, &["arg1"], &[("CRT_UCRT_VAR", "ucrt-value")], "");
    let stdout = assert_checks(&out, "crt_ucrt");
    assert_eq!(
        out.status.code(),
        Some(3),
        "exit(3) code; stdout:\n{stdout}"
    );
    // The atexit handler runs after the last line main printed, on exit().
    assert!(
        stdout.contains("ucrt printf 42\n") && stdout.ends_with("crt_ucrt=ok\nucrt atexit ran\n"),
        "stdout:\n{stdout}"
    );
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn ucrt_program_runs_on_x64() {
    check_ucrt("x86_64-pc-windows-msvc", "x64", "ucrt_x64");
}

#[test]
fn ucrt_program_runs_on_arm64() {
    check_ucrt("aarch64-pc-windows-msvc", "arm64", "ucrt_arm64");
}

/// msvcrt's `__pioinfo` table mirrors the descriptors, and an entry whose handle the app
/// cleared (Perl after closesocket) is freed by `_close` and `fclose` without closing anything.
/// Perl makes its sockets from `WSCEnumProtocols` provider info.
#[test]
fn lowio_table_and_perl_socket_close() {
    let tmp = fresh_dir("lowio");
    let Some(bin) = build_mingw_with(&tmp, "crt_lowio_win64", &[PathBuf::from("-lws2_32")]) else {
        return;
    };
    let out = run(&bin, &tmp, &[], &[], "");
    assert_checks_min(&out, "crt_lowio", 20);
    assert_ok("crt_lowio", &out);
    let _ = fs::remove_dir_all(&tmp);
}
