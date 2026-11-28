//! Programs Rosettost can't translate ahead of time must fail with an explanation, not crash:
//! code generated at run time (JIT compilers) and packed executables. Go programs are
//! recognized by their build information, which the same tests check. Each fixture in
//! `tests/fixtures/limit_*.c` is cross-compiled with MinGW.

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
    if !common::require_tool("x86_64-w64-mingw32-gcc") {
        return None;
    }
    let path = dir.join(out);
    let status = Command::new("x86_64-w64-mingw32-gcc")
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
    // Code in memory from VirtualAlloc, then in a buffer of the program's own data.
    for args in [&[][..], &["static"][..]] {
        let run = Command::new(&bin).args(args).output().unwrap();
        let stderr = String::from_utf8_lossy(&run.stderr);
        assert!(
            run.status.code() == Some(125)
                && stderr.contains("wrote into executable memory while running"),
            "{args:?}: exit {:?}, stderr: {stderr}",
            run.status.code()
        );
    }
    // The explanation goes through the same trap as others, so the backtrace still comes.
    let run = Command::new(&bin)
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

/// A packed companion DLL blocks the program too, and the message names the DLL. A Go DLL is
/// translated with the program.
#[test]
fn packed_dlls_are_named_and_go_dlls_translated() {
    let tmp = fresh_dir("dlls");
    for (define, want) in [
        ("-DPACKED_DLL", Some("limitlib.dll is packed with UPX")),
        ("-DGO_DLL", None),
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
        let bin = tmp.join("host");
        let conv = rosettost(&["convert", "--host-binary"], &exe, Some(&bin));
        let msg = text(&conv);
        if let Some(want) = want {
            assert!(
                report.trim_end().ends_with("Status: BLOCKED"),
                "{define}: {report}"
            );
            assert!(
                !conv.status.success() && msg.contains(want),
                "{define}: {msg}"
            );
        } else {
            // A Go DLL makes the whole program resumable; limit_value() returns 3.
            assert!(
                report.contains("go_runtime") && report.trim_end().ends_with("Status: READY"),
                "{define}: {report}"
            );
            assert!(conv.status.success(), "{define}: {msg}");
            assert_eq!(Command::new(&bin).status().unwrap().code(), Some(3));
        }
    }
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn go_programs_are_recognized_by_their_build_information() {
    let tmp = fresh_dir("go");
    let Some(exe) = build_exe(&tmp, "limit_go_marker_win64") else {
        return;
    };
    // An x64 Go program is translated resumable and runs.
    let report = text(&rosettost(&["inspect"], &exe, None));
    assert!(
        report.contains("go_runtime") && report.trim_end().ends_with("Status: READY"),
        "{report}"
    );
    let bin = tmp.join("go");
    let conv = rosettost(&["convert", "--host-binary"], &exe, Some(&bin));
    assert!(conv.status.success(), "{}", text(&conv));
    // ExitProcess(go_buildinfo[1]), the space after the marker's 0xff.
    assert_eq!(Command::new(&bin).status().unwrap().code(), Some(32));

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
