//! ARM64 lifter coverage: ordinary C compiled by clang -O2 for Windows ARM64 must behave exactly
//! like the same C compiled natively, and hand-written AArch64 edge cases must match the values
//! the architecture defines (checked against qemu-aarch64, see `a64rev_semantics.c`).
//!
//! Needs clang (with the AArch64 target) and lld-link. Set `ROSETTOST_LLD_LINK` to point at
//! lld-link if it is not on PATH.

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

/// The ARM64 cross toolchain, or `None` (with a loud message) when it is not installed.
struct Toolchain {
    lld_link: PathBuf,
    import_lib: PathBuf,
}

fn toolchain(tmp: &Path, test: &str) -> Option<Toolchain> {
    let lld_link = find_lld_link();
    if !runs("clang", "--version") || lld_link.is_none() {
        eprintln!(
            "\n**********************************************************************\n\
             SKIPPING {test}: needs clang and lld-link for Windows ARM64\n\
             (install the `lld` package, or set ROSETTOST_LLD_LINK).\n\
             **********************************************************************\n"
        );
        return None;
    }
    let lld_link = lld_link.unwrap();
    let import_lib = tmp.join("kernel32_arm64.lib");
    let lib = Command::new(&lld_link)
        .arg("/lib")
        .arg(format!("/def:{}", fixture("a64rev_kernel32.def").display()))
        .arg("/machine:arm64")
        .arg(format!("/out:{}", import_lib.display()))
        .output()
        .unwrap();
    assert_ok("lld-link /lib", &lib);
    Some(Toolchain {
        lld_link,
        import_lib,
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
        .arg(&tc.import_lib)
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
