//! Go programs: `tests/fixtures/go/probe` is built with the Go toolchain for windows/amd64 and
//! run translated. Its checks cover what the Go runtime does that plain C programs don't:
//! goroutines switching stacks, stacks that grow (and move), panics and recover through
//! deferred calls (an integer divided by zero among them), timers in a select, child processes,
//! files, an HTTP server and client on the network poller, and the garbage collector. ARM64 and
//! x86 Go programs are refused with the reason.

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
    let dir = std::env::temp_dir().join(format!("rosettost_go_{name}_{}", std::process::id()));
    let _ = fs::remove_dir_all(&dir);
    fs::create_dir_all(&dir).unwrap();
    dir
}

/// Builds the probe for Windows on `goarch` into `out`. `None` when the Go toolchain is missing
/// and ROSETTOST_ALLOW_MISSING_TOOLCHAIN=1 allows skipping.
fn build_probe(goarch: &str, out: &Path) -> Option<()> {
    if !common::require_tool("go") {
        return None;
    }
    let build = Command::new("go")
        .args(["build", "-trimpath", "-ldflags=-s", "-o"])
        .arg(out)
        .arg(".")
        .current_dir(repo_root().join("tests/fixtures/go/probe"))
        .env("GOOS", "windows")
        .env("GOARCH", goarch)
        .env("CGO_ENABLED", "0")
        .env("GOTOOLCHAIN", "local")
        .env("GOFLAGS", "")
        .output()
        .unwrap();
    assert!(
        build.status.success(),
        "go build failed:\n{}",
        String::from_utf8_lossy(&build.stderr)
    );
    Some(())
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
fn go_programs_run_translated() {
    let dir = fresh_dir("probe");
    let exe = dir.join("goprobe.exe");
    if build_probe("amd64", &exe).is_none() {
        return;
    }
    let report = text(&rosettost(&["inspect"], &exe, None));
    assert!(
        report.contains("[go_runtime]") && report.contains("Status: READY"),
        "{report}"
    );
    let bin = dir.join("goprobe");
    let conv = rosettost(&["convert", "--host-binary"], &exe, Some(&bin));
    assert!(conv.status.success(), "convert failed:\n{}", text(&conv));

    let run = Command::new(&bin)
        .args([
            "hello",
            "goroutines",
            "recursion",
            "panic",
            "select",
            "exec",
            "file",
            "http",
            "gc",
        ])
        .output()
        .unwrap();
    let stdout = String::from_utf8_lossy(&run.stdout);
    let expected = "hello: windows/amd64\n\
        goroutines: sum=333833500 counter=10000\n\
        recursion: 200000 500000\n\
        panic: defer 2, defer 1, defer 0, recovered boom | runtime error: index out of range [5] with length 3 | runtime error: integer divide by zero | 3 <nil> | assignment to entry in nil map\n\
        select: got=42 ticks>=5:true elapsed>=200ms:true\n\
        exec: hello from a child | found on the PATH | got input | exit 3\n\
        file: 3 lines, 29 bytes, b.txt(dir=false) sub(dir=true), old name gone: true, removed: true\n\
        http: 200 you asked for /page/0; 200 you asked for /page/1; 200 you asked for /page/2; 200 you asked for /page/3; 200 you asked for /page/4\n\
        gc: total=640000 collections>=5:true\n";
    assert_eq!(
        stdout,
        expected,
        "stderr: {}",
        String::from_utf8_lossy(&run.stderr)
    );
    assert_eq!(run.status.code(), Some(0));

    // Async preemption is off and os/exec accepts programs without an extension, unless the
    // user set those variables.
    let env = |vars: &[(&str, &str)]| {
        let mut cmd = Command::new(&bin);
        cmd.arg("env").env_remove("GODEBUG").env_remove("PATHEXT");
        for (k, v) in vars {
            cmd.env(k, v);
        }
        String::from_utf8_lossy(&cmd.output().unwrap().stdout).into_owned()
    };
    assert_eq!(env(&[]), "env: GODEBUG=asyncpreemptoff=1 PATHEXT=;\n");
    assert_eq!(
        env(&[("GODEBUG", "gctrace=0"), ("PATHEXT", ".EXE")]),
        "env: GODEBUG=gctrace=0 PATHEXT=.EXE\n"
    );
    let _ = fs::remove_dir_all(&dir);
}

#[test]
fn go_programs_for_other_architectures_are_refused_with_the_reason() {
    let dir = fresh_dir("arch");
    for (goarch, name) in [("arm64", "ARM64"), ("386", "x86")] {
        let exe = dir.join(format!("goprobe_{goarch}.exe"));
        if build_probe(goarch, &exe).is_none() {
            return;
        }
        let report = text(&rosettost(&["inspect"], &exe, None));
        assert!(
            report.contains("[go_runtime]") && report.trim_end().ends_with("Status: BLOCKED"),
            "{goarch}: {report}"
        );
        let conv = rosettost(&["convert", "--host-binary"], &exe, Some(&dir.join(goarch)));
        let msg = text(&conv);
        assert!(
            !conv.status.success()
                && msg.contains(&format!("Go programs for {name}"))
                && msg.contains("are not supported yet"),
            "{goarch}: {msg}"
        );
    }
    let _ = fs::remove_dir_all(&dir);
}
