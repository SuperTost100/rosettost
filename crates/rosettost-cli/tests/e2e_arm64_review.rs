//! ARM64 lifter coverage: ordinary C compiled by clang -O2 for Windows ARM64 must behave exactly
//! like the same C compiled natively, and hand-written AArch64 edge cases must match the values
//! the architecture defines (checked against qemu-aarch64, see `a64rev_semantics.c`).
//!
//! Needs clang (with the AArch64 target) and lld-link. Set `ROSETTOST_LLD_LINK` to point at
//! lld-link if it is not on PATH.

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

fn rosettost_bin() -> PathBuf {
    PathBuf::from(env!("CARGO_BIN_EXE_rosettost"))
}

fn fixture(name: &str) -> PathBuf {
    repo_root().join("tests/fixtures").join(name)
}

fn runs(cmd: &str, arg: &str) -> bool {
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
    candidates
        .into_iter()
        .find(|c| runs(&c.to_string_lossy(), "--version"))
}

/// The ARM64 cross toolchain.
struct Toolchain {
    lld_link: PathBuf,
    /// Import libraries for KERNEL32 and ADVAPI32, linked into every fixture.
    import_libs: Vec<PathBuf>,
}

/// Finds the toolchain. A missing one fails the test, unless ROSETTOST_ALLOW_MISSING_TOOLCHAIN=1
/// makes this return `None`.
fn toolchain(tmp: &Path, test: &str) -> Option<Toolchain> {
    if !common::require_tool("clang") {
        return None;
    }
    let Some(lld_link) = find_lld_link() else {
        eprintln!(
            "{test} needs lld-link for Windows ARM64 (the `lld` package, or ROSETTOST_LLD_LINK)"
        );
        common::tool_missing("lld-link");
        return None;
    };
    let mut import_libs = Vec::new();
    for (def, name) in [
        ("a64rev_kernel32.def", "kernel32_arm64.lib"),
        ("a64isa_advapi32.def", "advapi32_arm64.lib"),
    ] {
        let lib_path = tmp.join(name);
        let lib = Command::new(&lld_link)
            .arg("/lib")
            .arg(format!("/def:{}", fixture(def).display()))
            .arg("/machine:arm64")
            .arg(format!("/out:{}", lib_path.display()))
            .output()
            .unwrap();
        assert_ok("lld-link /lib", &lib);
        import_libs.push(lib_path);
    }
    Some(Toolchain {
        lld_link,
        import_libs,
    })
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

/// Compiles `src` with clang for aarch64-pc-windows-msvc and links a console PE with entry `entry`.
fn build_arm64_pe(tc: &Toolchain, src: &Path, exe: &Path, extra_cflags: &[&str]) {
    let obj = exe.with_extension("obj");
    let cc = Command::new("clang")
        .args([
            "--target=aarch64-pc-windows-msvc",
            "-O2",
            "-ffreestanding",
            "-fno-builtin",
            "-fno-stack-protector",
            "-ffp-contract=off",
            "-fno-math-errno",
            "-Wall",
            "-c",
        ])
        .args(extra_cflags)
        .arg(src)
        .arg("-o")
        .arg(&obj)
        .output()
        .unwrap();
    assert_ok("clang (aarch64-pc-windows-msvc)", &cc);
    let link = Command::new(&tc.lld_link)
        .args(["/entry:entry", "/subsystem:console", "/nodefaultlib"])
        .arg(&obj)
        .args(&tc.import_libs)
        .arg(format!("/out:{}", exe.display()))
        .output()
        .unwrap();
    assert_ok("lld-link", &link);
}

/// Lifts `exe` to a host binary with rosettost and runs it.
fn lift_and_run(exe: &Path) -> Output {
    let bin = exe.with_extension("bin");
    let conv = Command::new(rosettost_bin())
        .args(["convert", "--host-binary"])
        .arg(exe)
        .arg("-o")
        .arg(&bin)
        .output()
        .unwrap();
    assert_ok("rosettost convert", &conv);
    Command::new(&bin).output().unwrap()
}

fn temp_dir(name: &str) -> PathBuf {
    let tmp = std::env::temp_dir().join(format!("rosettost_{name}_{}", std::process::id()));
    let _ = fs::remove_dir_all(&tmp);
    fs::create_dir_all(&tmp).unwrap();
    tmp
}

#[test]
fn arm64_clang_o2_program_matches_native_build() {
    let tmp = temp_dir("a64rev_program");
    let Some(tc) = toolchain(&tmp, "arm64_clang_o2_program_matches_native_build") else {
        return;
    };
    let src = fixture("a64rev_program.c");

    let native = tmp.join("program_native");
    let cc = Command::new("cc")
        .args(["-O2", "-ffp-contract=off", "-fno-math-errno", "-Wall"])
        .arg(&src)
        .arg("-o")
        .arg(&native)
        .arg("-lm")
        .output()
        .unwrap();
    assert_ok("native cc", &cc);
    let expected = Command::new(&native).output().unwrap();
    assert_ok("native program", &expected);
    let expected = String::from_utf8(expected.stdout).unwrap();
    assert!(expected.ends_with("done\n"), "native output:\n{expected}");

    // ARMv8.0 uses LDAXR/STLXR loops for atomics, ARMv8.1 uses LSE (LDADDAL, CASAL, SWPAL, ...).
    for (march, name) in [("armv8-a", "v80"), ("armv8.1-a", "v81")] {
        let exe = tmp.join(format!("program_{name}.exe"));
        build_arm64_pe(&tc, &src, &exe, &[&format!("-march={march}")]);
        let run = lift_and_run(&exe);
        assert_ok(&format!("lifted program ({march})"), &run);
        let got = String::from_utf8_lossy(&run.stdout);
        assert_eq!(got, expected, "lifted {march} output differs from native");
    }
    let _ = fs::remove_dir_all(&tmp);
}

/// Number of `check(...)` calls in the Windows build of `a64rev_semantics.c`.
const SEMANTICS_CHECKS: usize = 96;

#[test]
fn arm64_instruction_semantics_match_architecture() {
    let tmp = temp_dir("a64rev_semantics");
    let Some(tc) = toolchain(&tmp, "arm64_instruction_semantics_match_architecture") else {
        return;
    };
    let exe = tmp.join("semantics.exe");
    build_arm64_pe(&tc, &fixture("a64rev_semantics.c"), &exe, &[]);
    let run = lift_and_run(&exe);
    let out = String::from_utf8_lossy(&run.stdout);
    let bad: Vec<&str> = out.lines().filter(|l| l.contains(" BAD ")).collect();
    assert!(bad.is_empty(), "mismatches:\n{}", bad.join("\n"));
    assert_ok("lifted semantics program", &run);
    assert_eq!(
        out.lines().filter(|l| l.contains(" ok ")).count(),
        SEMANTICS_CHECKS,
        "output:\n{out}"
    );
    assert!(out.ends_with("all ok\n"), "output:\n{out}");
    let _ = fs::remove_dir_all(&tmp);
}

/// Builds `src`, lifts and runs it, and checks that it printed `checks` "ok" lines, no "BAD"
/// line, and "all ok" last. Returns the PE for further inspection.
fn run_self_checking(tc: &Toolchain, tmp: &Path, src: &str, march: &str, checks: usize) -> PathBuf {
    let exe = tmp.join(Path::new(src).with_extension("exe"));
    build_arm64_pe(tc, &fixture(src), &exe, &[&format!("-march={march}")]);
    let run = lift_and_run(&exe);
    let out = String::from_utf8_lossy(&run.stdout);
    let bad: Vec<&str> = out.lines().filter(|l| l.contains(" BAD")).collect();
    assert!(
        bad.is_empty(),
        "mismatches:\n{}\nstderr: {}",
        bad.join("\n"),
        String::from_utf8_lossy(&run.stderr)
    );
    assert_ok(&format!("lifted {src}"), &run);
    let ok = out
        .lines()
        .filter(|l| *l != "all ok" && l.split_whitespace().nth(1) == Some("ok"))
        .count();
    assert_eq!(ok, checks, "output:\n{out}");
    assert!(out.ends_with("all ok\n"), "output:\n{out}");
    exe
}

/// Number of checks in `a64isa_crypto.c`.
const CRYPTO_CHECKS: usize = 36;

#[test]
fn arm64_crypto_extensions_match_test_vectors() {
    let tmp = temp_dir("a64isa_crypto");
    let Some(tc) = toolchain(&tmp, "arm64_crypto_extensions_match_test_vectors") else {
        return;
    };
    run_self_checking(
        &tc,
        &tmp,
        "a64isa_crypto.c",
        "armv8.2-a+aes+sha2+sha3+crc",
        CRYPTO_CHECKS,
    );
    let _ = fs::remove_dir_all(&tmp);
}

/// Number of checks in `a64isa_system.c`.
const SYSTEM_CHECKS: usize = 29;

#[test]
fn arm64_structure_system_and_discovery_cases() {
    let tmp = temp_dir("a64isa_system");
    let Some(tc) = toolchain(&tmp, "arm64_structure_system_and_discovery_cases") else {
        return;
    };
    let exe = run_self_checking(&tc, &tmp, "a64isa_system.c", "armv8.4-a", SYSTEM_CHECKS);
    // The data in .text (switch tables, words after a call that never returns, an ADR-referenced
    // blob) must not be lifted as code, so nothing is reported as untranslatable.
    let inspect = Command::new(rosettost_bin())
        .args(["inspect", "--json"])
        .arg(&exe)
        .output()
        .unwrap();
    assert_ok("rosettost inspect", &inspect);
    let report: serde_json::Value = serde_json::from_slice(&inspect.stdout).unwrap();
    assert_eq!(
        report["unsupported_instructions"]["total_sites"], 0,
        "{}",
        report["unsupported_instructions"]
    );
    let _ = fs::remove_dir_all(&tmp);
}

/// The ARM64 build of `kuser_shared_data.c`: MSVC-style code that builds the address 0x7FFE0000
/// with MOVZ/MOVK/ORR and reads KUSER_SHARED_DATA must see the same values the APIs report.
#[test]
fn arm64_kuser_shared_data_matches_the_apis() {
    let tmp = temp_dir("a64_kuser");
    let Some(tc) = toolchain(&tmp, "arm64_kuser_shared_data_matches_the_apis") else {
        return;
    };
    let exe = tmp.join("kuser_shared_data.exe");
    build_arm64_pe(
        &tc,
        &fixture("kuser_shared_data.c"),
        &exe,
        &["-march=armv8.1-a"],
    );
    let run = lift_and_run(&exe);
    let out = String::from_utf8_lossy(&run.stdout);
    assert!(
        !out.contains("FAIL") && out.ends_with("kuser_shared_data=ok\n"),
        "output:\n{out}\nstderr: {}",
        String::from_utf8_lossy(&run.stderr)
    );
    assert_ok("lifted kuser_shared_data", &run);
    let _ = fs::remove_dir_all(&tmp);
}

/// vcomp140.dll from Windows ARM64 code: the nine-argument static loop initializers and a fork
/// with region arguments past x7 take them from the stack, and the reduction's double is in d0.
#[test]
fn arm64_openmp_calls_read_stack_arguments() {
    let tmp = temp_dir("a64_vcomp");
    let Some(mut tc) = toolchain(&tmp, "arm64_openmp_calls_read_stack_arguments") else {
        return;
    };
    let vcomp = tmp.join("vcomp140_arm64.lib");
    let lib = Command::new(&tc.lld_link)
        .arg("/lib")
        .arg(format!("/def:{}", fixture("glue_vcomp.def").display()))
        .arg("/machine:arm64")
        .arg(format!("/out:{}", vcomp.display()))
        .output()
        .unwrap();
    assert_ok("lld-link /lib", &lib);
    tc.import_libs.push(vcomp);
    let exe = tmp.join("glue_vcomp_arm64.exe");
    build_arm64_pe(&tc, &fixture("glue_vcomp_arm64.c"), &exe, &[]);
    let bin = exe.with_extension("bin");
    let conv = Command::new(rosettost_bin())
        .args(["convert", "--host-binary"])
        .arg(&exe)
        .arg("-o")
        .arg(&bin)
        .output()
        .unwrap();
    assert_ok("rosettost convert", &conv);
    let run = Command::new(&bin)
        .env("OMP_NUM_THREADS", "4")
        .output()
        .unwrap();
    let out = String::from_utf8_lossy(&run.stdout);
    assert!(
        !out.contains("FAIL") && out.ends_with("glue_vcomp_arm64=ok\n"),
        "output:\n{out}\nstderr: {}",
        String::from_utf8_lossy(&run.stderr)
    );
    assert_ok("lifted glue_vcomp_arm64", &run);
    let _ = fs::remove_dir_all(&tmp);
}
