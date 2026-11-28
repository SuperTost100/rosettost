//! Programs Rosettost can't translate ahead of time must fail with an explanation, not crash:
//! code generated at run time (JIT compilers), packed executables and Go programs. Each fixture
//! in `tests/fixtures/limit_*.c` is cross-compiled with MinGW.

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

fn fresh_dir(name: &str) -> PathBuf {
    let dir = std::env::temp_dir().join(format!("rosettost_limit_{name}_{}", std::process::id()));
    let _ = fs::remove_dir_all(&dir);
    fs::create_dir_all(&dir).unwrap();
    dir
}

/// Compiles `tests/fixtures/<fixture>.c` into `dir`. Returns `None` when MinGW is missing and
/// ROSETTOST_ALLOW_MISSING_TOOLCHAIN=1 allows skipping.
fn build_exe(dir: &Path, fixture: &str) -> Option<PathBuf> {
    if !common::require_tool("x86_64-w64-mingw32-gcc") {
        return None;
    }
    let exe = dir.join(format!("{fixture}.exe"));
    let status = Command::new("x86_64-w64-mingw32-gcc")
        .args(["-O2", "-nostdlib", "-e", "entry"])
        .arg(repo_root().join(format!("tests/fixtures/{fixture}.c")))
        .arg("-o")
        .arg(&exe)
        .arg("-lkernel32")
        .status()
        .unwrap();
    assert!(status.success(), "failed to compile {fixture}");
    Some(exe)
}

fn rosettost(args: &[&str], exe: &Path, out: Option<&Path>) -> Output {
    let mut cmd = Command::new(env!("CARGO_BIN_EXE_rosettost"));
    cmd.args(args).arg(exe);
    if let Some(out) = out {
        cmd.arg("-o").arg(out);
    }
    cmd.output().unwrap()
}

fn text(out: &Output) -> String {
    format!(
        "{}{}",
        String::from_utf8_lossy(&out.stdout),
        String::from_utf8_lossy(&out.stderr)
    )
}

#[test]
fn code_generated_at_run_time_stops_with_an_explanation() {
    let tmp = fresh_dir("jit");
    let Some(exe) = build_exe(&tmp, "limit_jit_win64") else {
        return;
    };
    let inspect = rosettost(&["inspect"], &exe, None);
    let report = text(&inspect);
    assert!(
        report.contains("runtime_code") && report.contains("Status: READY"),
        "inspect should warn about run-time code and still convert:\n{report}"
    );
    let bin = tmp.join("jit");
    let conv = rosettost(&["convert", "--host-binary"], &exe, Some(&bin));
    assert!(conv.status.success(), "convert failed: {}", text(&conv));
    let run = Command::new(&bin).output().unwrap();
    let stderr = String::from_utf8_lossy(&run.stderr);
    assert!(
        run.status.code() == Some(125)
            && stderr.contains("wrote into executable memory while running"),
        "exit {:?}, stderr: {stderr}",
        run.status.code()
    );
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn packed_programs_are_refused_with_how_to_unpack_them() {
    let tmp = fresh_dir("packed");
    let Some(exe) = build_exe(&tmp, "limit_packed_win64") else {
        return;
    };
    let report = text(&rosettost(&["inspect"], &exe, None));
    assert!(
        report.contains("UPX") && report.trim_end().ends_with("Status: BLOCKED"),
        "{report}"
    );
    let conv = rosettost(
        &["convert", "--host-binary"],
        &exe,
        Some(&tmp.join("packed")),
    );
    let msg = text(&conv);
    assert!(
        !conv.status.success() && msg.contains("packed with UPX") && msg.contains("upx -d"),
        "{msg}"
    );
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn go_programs_are_refused_with_the_reason() {
    let tmp = fresh_dir("go");
    let Some(exe) = build_exe(&tmp, "limit_go_marker_win64") else {
        return;
    };
    let report = text(&rosettost(&["inspect"], &exe, None));
    assert!(
        report.contains("go_runtime") && report.trim_end().ends_with("Status: BLOCKED"),
        "{report}"
    );
    let conv = rosettost(&["convert", "--host-binary"], &exe, Some(&tmp.join("go")));
    let msg = text(&conv);
    assert!(
        !conv.status.success() && msg.contains("Go programs are not supported yet"),
        "{msg}"
    );
    let _ = fs::remove_dir_all(&tmp);
}
