//! Differential tests for x64 instruction semantics.
//!
//! `tests/fixtures/x64sem_cases.c` is built as a Win64 exe, lifted with `--host-binary` and run,
//! and also built natively and run on this x86-64 host. The real CPU's output is the reference:
//! every line must match.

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

fn scratch_dir(name: &str) -> PathBuf {
    let dir = std::env::temp_dir().join(format!("rosettost_{name}_{}", std::process::id()));
    let _ = fs::remove_dir_all(&dir);
    fs::create_dir_all(&dir).unwrap();
    dir
}

/// Builds `src` as a Win64 exe and lifts it to a host binary. Returns `None` when mingw is missing.
fn lift_fixture(src: &Path, dir: &Path) -> Option<PathBuf> {
    let exe = dir.join("fixture.exe");
    let status = Command::new("x86_64-w64-mingw32-gcc")
        .args(["-O2", "-nostdlib", "-e", "entry"])
        .arg(src)
        .arg("-o")
        .arg(&exe)
        .arg("-lkernel32")
        .status()
        .ok()?;
    assert!(status.success(), "failed to compile {}", src.display());

    let lifted = dir.join("fixture_lifted");
    let conv = Command::new(env!("CARGO_BIN_EXE_rosettost"))
        .args(["convert", "--host-binary"])
        .arg(&exe)
        .arg("-o")
        .arg(&lifted)
        .output()
        .unwrap();
    assert!(
        conv.status.success(),
        "convert --host-binary failed: {}",
        String::from_utf8_lossy(&conv.stderr)
    );
    Some(lifted)
}

fn run(bin: &Path) -> Output {
    Command::new(bin).output().unwrap()
}

#[test]
fn lifted_x64_semantics_match_the_real_cpu() {
    if !cfg!(target_arch = "x86_64") {
        eprintln!("skipping: the reference run needs an x86-64 host");
        return;
    }
    let dir = scratch_dir("x64sem");
    let src = repo_root().join("tests/fixtures/x64sem_cases.c");
    let Some(lifted) = lift_fixture(&src, &dir) else {
        eprintln!("skipping: x86_64-w64-mingw32-gcc not installed");
        return;
    };

    // -mno-red-zone: the cases push inside inline asm, which would clobber a SysV red zone.
    let native = dir.join("fixture_native");
    let status = Command::new("gcc")
        .args(["-O2", "-mno-red-zone"])
        .arg(&src)
        .arg("-o")
        .arg(&native)
        .status()
        .unwrap();
    assert!(status.success(), "native build failed");

    let expected = run(&native);
    assert!(expected.status.success(), "native reference failed");
    let actual = run(&lifted);
    let expected = String::from_utf8_lossy(&expected.stdout).into_owned();
    let actual_out = String::from_utf8_lossy(&actual.stdout).into_owned();

    let mismatches: Vec<String> = expected
        .lines()
        .zip(actual_out.lines())
        .filter(|(e, a)| e != a)
        .map(|(e, a)| format!("  real CPU {e}\n  lifted   {a}"))
        .collect();
    assert!(
        mismatches.is_empty() && expected.lines().count() == actual_out.lines().count(),
        "{} of {} lines differ (lifted printed {} lines, exit {:?}, stderr: {})\n{}",
        mismatches.len(),
        expected.lines().count(),
        actual_out.lines().count(),
        actual.status.code(),
        String::from_utf8_lossy(&actual.stderr),
        mismatches.join("\n")
    );
    assert!(actual.status.success());
    let _ = fs::remove_dir_all(&dir);
}

#[test]
fn unmodelled_register_traps_instead_of_writing_rax() {
    let dir = scratch_dir("x64sem_mmx");
    let src = repo_root().join("tests/fixtures/x64sem_mmx.c");
    let Some(lifted) = lift_fixture(&src, &dir) else {
        eprintln!("skipping: x86_64-w64-mingw32-gcc not installed");
        return;
    };
    let out = run(&lifted);
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(
        !out.status.success(),
        "expected a trap, got stdout={stdout}"
    );
    assert!(
        stderr.contains("unsupported register") && stderr.contains("mm0"),
        "stderr={stderr}"
    );
    assert!(!stdout.contains('7'), "rax was overwritten: {stdout}");
    let _ = fs::remove_dir_all(&dir);
}
