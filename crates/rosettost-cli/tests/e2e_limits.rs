//! Programs Rosettost can't translate ahead of time must fail with an explanation, not crash:
//! code generated at run time (JIT compilers), packed executables, and Go code without a Go
//! function table. Each fixture in `tests/fixtures/limit_*.c` is cross-compiled with MinGW.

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
    build(dir, fixture, &format!("{fixture}.exe"), &["-e", "entry"])
}

/// Compiles a fixture with extra gcc arguments into `dir/out`.
fn build(dir: &Path, fixture: &str, out: &str, args: &[&str]) -> Option<PathBuf> {
    build_with("x86_64-w64-mingw32-gcc", dir, fixture, out, args)
}

fn build_with(cc: &str, dir: &Path, fixture: &str, out: &str, args: &[&str]) -> Option<PathBuf> {
    if !common::require_tool(cc) {
        return None;
    }
    let path = dir.join(out);
    let status = Command::new(cc)
        .args(["-O2", "-nostdlib"])
        .args(args)
        .arg(repo_root().join(format!("tests/fixtures/{fixture}.c")))
        .arg("-o")
        .arg(&path)
        .arg("-lkernel32")
        .current_dir(dir)
        .status()
        .unwrap();
    assert!(status.success(), "failed to compile {fixture} {args:?}");
    Some(path)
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
    // The dynamic code policy refuses executable memory from VirtualProtect and VirtualAlloc
    // (exit 3 is ERROR_DYNAMIC_CODE_BLOCKED), with one note on stderr.
    for args in [&[][..], &["alloc"][..]] {
        let run = Command::new(&bin).args(args).output().unwrap();
        let stderr = String::from_utf8_lossy(&run.stderr);
        assert!(
            run.status.code() == Some(3)
                && stderr
                    .matches("dynamic code policy (ProhibitDynamicCode)")
                    .count()
                    == 1,
            "{args:?}: exit {:?}, stderr: {stderr}",
            run.status.code()
        );
    }
    // Code written into an executable file mapping, which the policy leaves alone, still stops
    // with the explanation.
    let run = Command::new(&bin).arg("mapping").output().unwrap();
    let stderr = String::from_utf8_lossy(&run.stderr);
    assert!(
        run.status.code() == Some(125)
            && stderr.contains("wrote into executable memory while running"),
        "mapping: exit {:?}, stderr: {stderr}",
        run.status.code()
    );
    // The explanation goes through the same trap as others, so the backtrace still comes.
    let run = Command::new(&bin)
        .arg("mapping")
        .env("ROSETTOST_TRACE_CRASH", "1")
        .output()
        .unwrap();
    let stderr = String::from_utf8_lossy(&run.stderr);
    assert!(
        stderr.contains("wrote into executable memory") && stderr.lines().count() > 2,
        "{stderr}"
    );
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn code_generated_at_run_time_stops_with_an_explanation_on_x86() {
    let tmp = fresh_dir("jit_x86");
    let Some(exe) = build_with(
        "i686-w64-mingw32-gcc",
        &tmp,
        "limit_jit_win64",
        "jit.exe",
        &["-e", "_entry"],
    ) else {
        return;
    };
    let bin = tmp.join("jit");
    let conv = rosettost(&["convert", "--host-binary"], &exe, Some(&bin));
    assert!(conv.status.success(), "convert failed: {}", text(&conv));
    for args in [&[][..], &["alloc"][..]] {
        let run = Command::new(&bin).args(args).output().unwrap();
        let stderr = String::from_utf8_lossy(&run.stderr);
        assert!(
            run.status.code() == Some(3)
                && stderr
                    .matches("dynamic code policy (ProhibitDynamicCode)")
                    .count()
                    == 1,
            "{args:?}: exit {:?}, stderr: {stderr}",
            run.status.code()
        );
    }
    let run = Command::new(&bin).arg("mapping").output().unwrap();
    let stderr = String::from_utf8_lossy(&run.stderr);
    assert!(
        run.status.code() == Some(125)
            && stderr.contains("wrote into executable memory while running"),
        "mapping: exit {:?}, stderr: {stderr}",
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
        !conv.status.success()
            && msg.contains("limit_packed_win64.exe is packed with UPX")
            && msg.contains("upx -d limit_packed_win64.exe"),
        "{msg}"
    );
    let _ = fs::remove_dir_all(&tmp);
}

/// A section with a packer's name proves nothing by itself: ASPack's `.adata` is also an
/// ordinary section name. With the entry point in `.text` the program converts and runs.
#[test]
fn a_packer_section_name_alone_only_warns() {
    let tmp = fresh_dir("adata");
    let Some(exe) = build_exe(&tmp, "limit_adata_win64") else {
        return;
    };
    let report = text(&rosettost(&["inspect"], &exe, None));
    assert!(
        report.contains("known_packer_section") && report.contains("Status: READY"),
        "{report}"
    );
    let bin = tmp.join("adata");
    let conv = rosettost(&["convert", "--host-binary"], &exe, Some(&bin));
    assert!(conv.status.success(), "{}", text(&conv));
    assert_eq!(Command::new(&bin).status().unwrap().code(), Some(7));
    let _ = fs::remove_dir_all(&tmp);
}

/// A packed companion DLL, or one with Go code but no Go function table, blocks the program
/// too, and the message names the DLL.
#[test]
fn packed_and_tableless_go_dlls_are_named() {
    let tmp = fresh_dir("dlls");
    for (define, want) in [
        ("-DPACKED_DLL", "limitlib.dll is packed with UPX"),
        (
            "-DGO_DLL",
            "Go 1.18 or later is needed (limitlib.dll has Go code)",
        ),
    ] {
        let Some(_) = build(
            &tmp,
            "limit_dll_win64",
            "limitlib.dll",
            &["-shared", "-e", "dll_entry", define],
        ) else {
            return;
        };
        let Some(exe) = build(
            &tmp,
            "limit_dll_win64",
            "host.exe",
            &["-e", "entry", "-DHOST", "limitlib.dll"],
        ) else {
            return;
        };
        let report = text(&rosettost(&["inspect"], &exe, None));
        assert!(
            report.trim_end().ends_with("Status: BLOCKED"),
            "{define}: {report}"
        );
        let conv = rosettost(&["convert", "--host-binary"], &exe, Some(&tmp.join("host")));
        let msg = text(&conv);
        assert!(
            !conv.status.success() && msg.contains(want),
            "{define}: {msg}"
        );
    }
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn go_programs_are_recognized_by_their_build_information() {
    let tmp = fresh_dir("go");
    let Some(exe) = build_exe(&tmp, "limit_go_marker_win64") else {
        return;
    };
    // The record alone, without a Go function table, is refused with the reason. Real Go
    // programs, which have both, run (e2e_go).
    let report = text(&rosettost(&["inspect"], &exe, None));
    assert!(
        report.contains("go_runtime")
            && report.contains("go_no_function_table")
            && report.trim_end().ends_with("Status: BLOCKED"),
        "{report}"
    );
    let conv = rosettost(&["convert", "--host-binary"], &exe, Some(&tmp.join("go")));
    let msg = text(&conv);
    assert!(
        !conv.status.success() && msg.contains("Go 1.18 or later is needed: no Go function table"),
        "{msg}"
    );

    // The marker bytes outside the program's sections (appended to the file) are no record.
    let Some(plain) = build_exe(&tmp, "limit_adata_win64") else {
        return;
    };
    let mut bytes = fs::read(&plain).unwrap();
    bytes.extend_from_slice(b"\xff Go buildinf:\x08\x02");
    fs::write(&plain, &bytes).unwrap();
    let report = text(&rosettost(&["inspect"], &plain, None));
    assert!(
        !report.contains("go_runtime") && report.contains("Status: READY"),
        "{report}"
    );
    let _ = fs::remove_dir_all(&tmp);
}
