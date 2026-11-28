//! End-to-end tests for Windows exceptions in x64 guests: structured exceptions, C++
//! exceptions and the exceptions the translated code raises itself (divide errors, int3).
//!
//! - `eh_cxx_mingw.cpp`: g++ -static, where libstdc++ and libgcc's SEH unwinder are guest code
//!   running on the lowered RaiseException, RtlUnwindEx and RtlVirtualUnwind.
//! - `eh_seh_msvc.c`: clang for x86_64-pc-windows-msvc, `__try`/`__except`/`__finally` through
//!   vcruntime's `__C_specific_handler`.
//! - `eh_cxx_msvc.cpp`: clang C++ for the MSVC ABI, `throw` and `catch` through vcruntime's
//!   `_CxxThrowException` and `__CxxFrameHandler3`.
//!
//! Each fixture prints `ok <check>` or `FAIL <check>` and a final `<tag>=ok`.

mod common;

use std::fs;
use std::path::{Path, PathBuf};
use std::process::{Command, Output};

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
    let dir = std::env::temp_dir().join(format!("rosettost_eh_{name}_{}", std::process::id()));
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
    convert_with(exe, bin, &[]);
}

fn convert_with(exe: &Path, bin: &Path, extra: &[&str]) {
    let conv = Command::new(env!("CARGO_BIN_EXE_rosettost"))
        .args(["convert", "--host-binary"])
        .args(extra)
        .arg(exe)
        .arg("-o")
        .arg(bin)
        .output()
        .unwrap();
    assert_ok("rosettost convert", &conv);
}

fn run(bin: &Path, args: &[&str]) -> Output {
    Command::new(bin).args(args).output().unwrap()
}

/// Every check passed and the last line is `<tag>=ok`. Returns stdout.
fn assert_checks(out: &Output, tag: &str) -> String {
    let stdout = String::from_utf8_lossy(&out.stdout).into_owned();
    let stderr = String::from_utf8_lossy(&out.stderr);
    let failed: Vec<&str> = stdout.lines().filter(|l| l.starts_with("FAIL")).collect();
    assert!(
        failed.is_empty() && stdout.contains(&format!("{tag}=ok\n")),
        "{tag}: {failed:?}\nstdout:\n{stdout}\nstderr:\n{stderr}"
    );
    stdout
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

/// Builds `fixture` with clang for the MSVC ABI and links it with lld-link against import
/// libraries made from `eh_kernel32.def` and `eh_vcruntime.def`. None when the toolchain is
/// missing and ROSETTOST_ALLOW_MISSING_TOOLCHAIN=1 allows skipping.
fn build_msvc(dir: &Path, fixture: &str, cxx: bool) -> Option<PathBuf> {
    let compiler = if cxx { "clang++" } else { "clang" };
    if !common::require_tool(compiler) {
        return None;
    }
    let Some(lld_link) = find_lld_link() else {
        common::tool_missing("lld-link");
        return None;
    };
    let mut libs = Vec::new();
    for def in ["eh_kernel32", "eh_vcruntime"] {
        let lib = dir.join(format!("{def}.lib"));
        let out = Command::new(&lld_link)
            .arg("/lib")
            .arg(format!(
                "/def:{}",
                fixtures().join(format!("{def}.def")).display()
            ))
            .arg("/machine:x64")
            .arg(format!("/out:{}", lib.display()))
            .output()
            .unwrap();
        assert_ok("lld-link /lib", &out);
        libs.push(lib);
    }
    let stem = fixture.split('.').next().unwrap();
    let obj = dir.join(format!("{stem}.obj"));
    // MSVC gives every non-leaf function unwind data; clang needs asking for it.
    let mut cc = Command::new(compiler);
    cc.arg("--target=x86_64-pc-windows-msvc").args([
        "-O2",
        "-ffreestanding",
        "-fno-builtin",
        "-fno-stack-protector",
        "-fasynchronous-unwind-tables",
        "-Wall",
        "-c",
    ]);
    if cxx {
        cc.args(["-fexceptions", "-fcxx-exceptions"]);
    }
    let out = cc
        .arg(fixtures().join(fixture))
        .arg("-o")
        .arg(&obj)
        .output()
        .unwrap();
    assert_ok(compiler, &out);
    let exe = dir.join(format!("{stem}.exe"));
    let link = Command::new(&lld_link)
        .args(["/entry:entry", "/subsystem:console", "/nodefaultlib"])
        .arg(&obj)
        .args(&libs)
        .arg(format!("/out:{}", exe.display()))
        .output()
        .unwrap();
    assert_ok("lld-link", &link);
    let bin = dir.join(stem);
    convert(&exe, &bin);
    Some(bin)
}

#[test]
fn mingw_cxx_exceptions_unwind_through_the_lowered_ntdll_primitives() {
    if !common::require_tool("x86_64-w64-mingw32-g++") {
        return;
    }
    let dir = fresh_dir("mingw_cxx");
    let exe = dir.join("eh_cxx_mingw.exe");
    let cc = Command::new("x86_64-w64-mingw32-g++")
        .args(["-O2", "-static"])
        .arg(fixtures().join("eh_cxx_mingw.cpp"))
        .arg("-o")
        .arg(&exe)
        .output()
        .unwrap();
    assert_ok("x86_64-w64-mingw32-g++", &cc);
    let bin = dir.join("eh_cxx_mingw");
    // shortcut: the static libstdc++ imports GetThreadId, which the system API lowering
    // (PR #24) adds; the fixture never calls it. Drop --allow-stubs once that is on main.
    convert_with(&exe, &bin, &["--allow-stubs"]);

    let out = run(&bin, &[]);
    assert_checks(&out, "eh_cxx");
    assert_eq!(out.status.code(), Some(0));

    // Nothing catches it: MinGW's top-level filter lets RaiseException return, libstdc++ calls
    // std::terminate, and abort ends the process with exit code 3, as on Windows.
    let out = run(&bin, &["terminate"]);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert_eq!(
        String::from_utf8_lossy(&out.stdout),
        "throwing nothing catches\n"
    );
    assert!(
        stderr.contains("terminate called after throwing an instance of 'std::runtime_error'"),
        "stderr: {stderr}"
    );
    assert_eq!(out.status.code(), Some(3), "stderr: {stderr}");
    let _ = fs::remove_dir_all(&dir);
}

#[test]
fn msvc_structured_exceptions_run_filters_finally_blocks_and_vectored_handlers() {
    let dir = fresh_dir("msvc_seh");
    let Some(bin) = build_msvc(&dir, "eh_seh_msvc.c", false) else {
        return;
    };
    let out = run(&bin, &[]);
    assert_checks(&out, "eh_seh");
    assert_eq!(out.status.code(), Some(0));

    // An exception nothing handles ends the process with its code (the host keeps the low
    // byte: 0xE0000123 -> 0x23), after the report Windows Error Reporting would give.
    let out = run(&bin, &["unhandled"]);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert_eq!(String::from_utf8_lossy(&out.stdout), "raising\n");
    assert!(
        stderr.contains("unhandled exception 0xE0000123") && stderr.contains("eh_seh_msvc.exe+0x"),
        "stderr: {stderr}"
    );
    assert_eq!(out.status.code(), Some(0x23));

    // A top-level filter returning EXCEPTION_EXECUTE_HANDLER: the stack unwinds (running
    // __finally blocks) and the process exits with the exception code.
    let out = run(&bin, &["filter"]);
    assert_eq!(
        String::from_utf8_lossy(&out.stdout),
        "top-level filter saw 0xe0000042\nfinally ran during the exit unwind\n"
    );
    assert_eq!(out.status.code(), Some(0x42));

    // An unhandled int3 is EXCEPTION_BREAKPOINT (0x80000003).
    let out = run(&bin, &["breakpoint"]);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(
        stderr.contains("unhandled exception 0x80000003 (breakpoint)"),
        "stderr: {stderr}"
    );
    assert_eq!(out.status.code(), Some(3));
    let _ = fs::remove_dir_all(&dir);
}

#[test]
fn msvc_cxx_exceptions_go_through_the_vcruntime_frame_handler() {
    let dir = fresh_dir("msvc_cxx");
    let Some(bin) = build_msvc(&dir, "eh_cxx_msvc.cpp", true) else {
        return;
    };
    let out = run(&bin, &[]);
    assert_checks(&out, "eh_cxx_msvc");
    assert_eq!(out.status.code(), Some(0));

    // Without the CRT startup there is no top-level filter calling terminate(): the exception
    // is unhandled and the report names the thrown type.
    let out = run(&bin, &["uncaught"]);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(
        stderr.contains("unhandled exception 0xE06D7363 (C++ exception of type struct Derived)"),
        "stderr: {stderr}"
    );
    assert_eq!(out.status.code(), Some(0x63));
    let _ = fs::remove_dir_all(&dir);
}
