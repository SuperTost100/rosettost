//! Known-answer tests for the x86 (32-bit) lifter's instruction semantics.
//!
//! `tests/fixtures/x86sem_cases.c` runs SSE through SSE4.2, AES-NI, PCLMULQDQ, SHA, the scalar
//! bit instructions, RCL/RCR, ENTER, AAM/AAD/SALC and the x87 with fixed inputs. It is built
//! with i686-w64-mingw32-gcc, lifted with `--host-binary` and run. Its output must equal
//! `tests/fixtures/x86sem_cases.expected`, which is the output of the same file built with
//! `gcc -m32` and run on an x86-64 CPU:
//!
//! ```text
//! gcc -m32 -O2 -msse4.2 -maes -mpclmul -msha -mbmi -mbmi2 -madx -mlzcnt -mpopcnt -mmovbe \
//!     -fno-pie -no-pie tests/fixtures/x86sem_cases.c -o x86sem && ./x86sem
//! ```
//!
//! The transcendental x87 results are the exception: the lifter computes FSIN, FCOS and friends
//! with the host C library at long double precision, so those lines must match
//! `tests/fixtures/x86sem_x87_host.c` built for the host instead (the x87 itself reduces large
//! arguments with a 66-bit pi and gives a different sin(-1e5)).

mod common;

use std::collections::BTreeSet;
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

fn check(out: &Output, what: &str) {
    assert!(
        out.status.success(),
        "{what} failed: {}",
        String::from_utf8_lossy(&out.stderr)
    );
}

/// Builds `src` as an i686 PE with `flags` and lifts it to a host binary. Returns `None` when
/// mingw is missing and ROSETTOST_ALLOW_MISSING_TOOLCHAIN=1 allows skipping.
fn lift_x86(src: &Path, dir: &Path, flags: &[&str]) -> Option<PathBuf> {
    if !common::require_tool("i686-w64-mingw32-gcc") {
        return None;
    }
    let exe = dir.join("fixture.exe");
    let cc = Command::new("i686-w64-mingw32-gcc")
        .args(["-O2", "-fno-builtin", "-nostdlib", "-e", "_entry@0"])
        .args(flags)
        .arg(src)
        .args(["-lkernel32", "-lgcc", "-o"])
        .arg(&exe)
        .output()
        .unwrap();
    check(&cc, "i686-w64-mingw32-gcc");
    let lifted = dir.join("fixture_lifted");
    let conv = Command::new(env!("CARGO_BIN_EXE_rosettost"))
        .args(["convert", "--host-binary"])
        .arg(&exe)
        .arg("-o")
        .arg(&lifted)
        .output()
        .unwrap();
    check(&conv, "rosettost convert");
    Some(lifted)
}

fn run(bin: &Path) -> String {
    let out = Command::new(bin).output().unwrap();
    check(&out, &bin.display().to_string());
    String::from_utf8(out.stdout).unwrap()
}

fn case_name(line: &str) -> &str {
    line.split('=').next().unwrap_or(line)
}

#[test]
fn lifted_x86_instructions_match_known_answers() {
    let dir = scratch_dir("x86sem_cases");
    let src = repo_root().join("tests/fixtures/x86sem_cases.c");
    let flags = [
        "-msse4.2", "-maes", "-mpclmul", "-msha", "-mbmi", "-mbmi2", "-madx", "-mlzcnt",
        "-mpopcnt", "-mmovbe",
    ];
    let Some(lifted) = lift_x86(&src, &dir, &flags) else {
        return;
    };
    let actual = run(&lifted);

    // The transcendental cases against the host C library.
    if !common::require_tool("clang") {
        return;
    }
    let host = dir.join("x87_host");
    let cc = Command::new("clang")
        .arg("-O2")
        .arg(repo_root().join("tests/fixtures/x86sem_x87_host.c"))
        .arg("-o")
        .arg(&host)
        .arg("-lm")
        .output()
        .unwrap();
    check(&cc, "clang x86sem_x87_host.c");
    let host_lines = run(&host);
    let host_names: BTreeSet<&str> = host_lines.lines().map(case_name).collect();
    let actual_lines: BTreeSet<&str> = actual.lines().collect();
    for line in host_lines.lines() {
        assert!(
            actual_lines.contains(line),
            "x87 case differs from the host long double result: expected {line}, lifted output has {:?}",
            actual.lines().find(|l| case_name(l) == case_name(line))
        );
    }

    // Everything else against the real CPU's output.
    let expected =
        fs::read_to_string(repo_root().join("tests/fixtures/x86sem_cases.expected")).unwrap();
    let rest: Vec<&str> = actual
        .lines()
        .filter(|l| !host_names.contains(case_name(l)))
        .collect();
    let want: Vec<&str> = expected.lines().collect();
    let mismatches: Vec<String> = want
        .iter()
        .zip(rest.iter())
        .filter(|(w, a)| w != a)
        .map(|(w, a)| format!("  expected {w}\n  lifted   {a}"))
        .collect();
    assert!(
        mismatches.is_empty() && rest.len() == want.len(),
        "{} of {} lines differ ({} lifted lines):\n{}",
        mismatches.len(),
        want.len(),
        rest.len(),
        mismatches.join("\n")
    );
    let _ = fs::remove_dir_all(&dir);
}

/// The x87's 80-bit arithmetic, which the lifter computes in software on every host:
/// `tests/fixtures/x86sem_x87_ext.c` must print `x86sem_x87_ext.expected`, its output on an
/// x86-64 CPU (the fixture's header shows the command). It covers rounding in every mode and
/// precision control, denormals, overflow, NaN propagation, unsupported encodings, FPREM and
/// FPREM1, FSCALE, FXTRACT, FST, FIST and FILD.
#[test]
fn lifted_x87_extended_precision_matches_known_answers() {
    let dir = scratch_dir("x86sem_x87_ext");
    let src = repo_root().join("tests/fixtures/x86sem_x87_ext.c");
    let Some(lifted) = lift_x86(&src, &dir, &[]) else {
        return;
    };
    let actual = run(&lifted);
    let expected =
        fs::read_to_string(repo_root().join("tests/fixtures/x86sem_x87_ext.expected")).unwrap();
    let (got, want): (Vec<&str>, Vec<&str>) =
        (actual.lines().collect(), expected.lines().collect());
    let mismatches: Vec<String> = want
        .iter()
        .zip(got.iter())
        .filter(|(w, a)| w != a)
        .map(|(w, a)| format!("  expected {w}\n  lifted   {a}"))
        .collect();
    assert!(
        mismatches.is_empty() && got.len() == want.len(),
        "{} of {} lines differ ({} lifted lines):\n{}",
        mismatches.len(),
        want.len(),
        got.len(),
        mismatches.join("\n")
    );
    let _ = fs::remove_dir_all(&dir);
}

/// The lifted CPUID reports exactly what the x86 lifter implements: SSE through SSE4.2, AES,
/// PCLMULQDQ, SHA, POPCNT, LZCNT, BMI1, BMI2, ADX, MOVBE and FXSR, and no MMX, AVX or XSAVE,
/// so XCR0 holds only x87 and SSE state.
#[test]
fn lifted_x86_cpuid_reports_the_implemented_extensions() {
    let dir = scratch_dir("x86sem_cpuid");
    let src = repo_root().join("tests/fixtures/x86sem_cpuid.c");
    let Some(lifted) = lift_x86(&src, &dir, &[]) else {
        return;
    };
    assert_eq!(
        run(&lifted),
        "max=00000007 vendor=GenuineIntel\n\
         leaf1.ecx=02d80203 leaf1.edx=070bfbff\n\
         leaf7.ebx=20080108 leaf7.ecx=00000000 leaf7.edx=00000000\n\
         leafd.eax=00000000\n\
         ext.max=80000004\n\
         ext.ecx=00000121 ext.edx=00100000\n\
         brand=Rosettost translated x86 CPU\n\
         xcr0=0000000300000000\n"
    );
    let _ = fs::remove_dir_all(&dir);
}
