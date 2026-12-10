//! Resumable translation (`ROSETTOST_RESUMABLE=1`): translated code continues at any return
//! address, so programs that switch stacks themselves run. `tests/fixtures/resume_switch_win64.c`
//! switches coroutines with a `ret` into another stack, jumps back to a saved return address
//! from deeper calls, recurses a million calls deep and continues from an exception handler at
//! another function.

mod common;

use std::fs;
use std::path::PathBuf;
use std::process::Command;

fn repo_root() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR"))
        .parent()
        .unwrap()
        .parent()
        .unwrap()
        .to_path_buf()
}

#[test]
fn stack_switching_code_runs_when_translated_resumable() {
    if !common::require_tool("x86_64-w64-mingw32-gcc") {
        return;
    }
    let dir = std::env::temp_dir().join(format!("rosettost_resumable_{}", std::process::id()));
    let _ = fs::remove_dir_all(&dir);
    fs::create_dir_all(&dir).unwrap();
    let exe = dir.join("resume_switch_win64.exe");
    let status = Command::new("x86_64-w64-mingw32-gcc")
        .args(["-O2", "-nostdlib", "-e", "entry"])
        .arg(repo_root().join("tests/fixtures/resume_switch_win64.c"))
        .arg("-o")
        .arg(&exe)
        .arg("-lkernel32")
        .status()
        .unwrap();
    assert!(status.success(), "failed to compile resume_switch_win64.c");

    let bin = dir.join("resume_switch");
    let conv = Command::new(env!("CARGO_BIN_EXE_rosettost"))
        .env("ROSETTOST_RESUMABLE", "1")
        .args(["convert", "--host-binary"])
        .arg(&exe)
        .arg("-o")
        .arg(&bin)
        .output()
        .unwrap();
    assert!(
        conv.status.success(),
        "convert failed:\n{}",
        String::from_utf8_lossy(&conv.stderr)
    );

    let run = Command::new(&bin).output().unwrap();
    let stdout = String::from_utf8_lossy(&run.stdout);
    assert_eq!(
        stdout,
        "generator sum=500500\nring counts=100,200,300\njumps back=5\nrecursion depth=1000000\nhandler continued with=42\nfresh stack ran=1\nhandler continued at a catch continuation with=42\n",
        "stderr: {}",
        String::from_utf8_lossy(&run.stderr)
    );
    assert_eq!(run.status.code(), Some(0));
    let _ = fs::remove_dir_all(&dir);
}
