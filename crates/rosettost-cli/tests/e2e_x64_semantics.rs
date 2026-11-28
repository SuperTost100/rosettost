//! Differential tests for x64 instruction semantics.
//!
//! `tests/fixtures/x64sem_cases.c` is built as a Win64 exe, lifted with `--host-binary` and run,
//! and also built natively and run on this x86-64 host. The real CPU's output is the reference:
//! every line must match.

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

fn scratch_dir(name: &str) -> PathBuf {
    let dir = std::env::temp_dir().join(format!("rosettost_{name}_{}", std::process::id()));
    let _ = fs::remove_dir_all(&dir);
    fs::create_dir_all(&dir).unwrap();
    dir
}

/// Builds `src` as a Win64 exe. Returns `None` when mingw is missing and
/// ROSETTOST_ALLOW_MISSING_TOOLCHAIN=1 allows skipping.
fn build_win64(src: &Path, dir: &Path) -> Option<PathBuf> {
    build_win64_with(src, dir, &["-O2"])
}

fn build_win64_with(src: &Path, dir: &Path, flags: &[&str]) -> Option<PathBuf> {
    if !common::require_tool("x86_64-w64-mingw32-gcc") {
        return None;
    }
    let exe = dir.join("fixture.exe");
    let status = Command::new("x86_64-w64-mingw32-gcc")
        .args(flags)
        .args(["-nostdlib", "-e", "entry"])
        .arg(src)
        .arg("-o")
        .arg(&exe)
        .arg("-lkernel32")
        .status()
        .unwrap();
    assert!(status.success(), "failed to compile {}", src.display());
    Some(exe)
}

/// Builds `src` as a Win64 exe and lifts it to a host binary. Returns `None` when mingw is missing.
fn lift_fixture(src: &Path, dir: &Path) -> Option<PathBuf> {
    lift_fixture_with(src, dir, &["-O2"])
}

fn lift_fixture_with(src: &Path, dir: &Path, flags: &[&str]) -> Option<PathBuf> {
    lift_fixture_at(src, dir, flags, None)
}

/// Like `lift_fixture_with`, compiling the lifted code at `opt_level` (`ROSETTOST_OPT_LEVEL`)
/// when it is set.
fn lift_fixture_at(
    src: &Path,
    dir: &Path,
    flags: &[&str],
    opt_level: Option<&str>,
) -> Option<PathBuf> {
    let exe = build_win64_with(src, dir, flags)?;
    let lifted = dir.join("fixture_lifted");
    let mut conv = Command::new(env!("CARGO_BIN_EXE_rosettost"));
    if let Some(level) = opt_level {
        conv.env("ROSETTOST_OPT_LEVEL", level);
    }
    let conv = conv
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
    check_x64_semantics(None);
}

/// Big apps compile their lifted code at -O1, where clang's optimizations differ (the setc
/// carry chain case crashed clang 18 there and not at -O2).
#[test]
fn lifted_x64_semantics_match_the_real_cpu_at_o1() {
    check_x64_semantics(Some("1"));
}

fn check_x64_semantics(opt_level: Option<&str>) {
    if !cfg!(target_arch = "x86_64") {
        eprintln!("skipping: the reference run needs an x86-64 host");
        return;
    }
    // The fixture's roundsd, pmovsxdq and pinsrb cases run natively as SSE4.1 instructions.
    #[cfg(target_arch = "x86_64")]
    if !std::arch::is_x86_feature_detected!("sse4.1") {
        eprintln!("skipping: the native reference run needs SSE4.1, which this CPU lacks");
        return;
    }
    let dir = scratch_dir(&format!("x64sem_o{}", opt_level.unwrap_or("default")));
    let src = repo_root().join("tests/fixtures/x64sem_cases.c");
    let Some(lifted) = lift_fixture_at(&src, &dir, &["-O2"], opt_level) else {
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

/// Every SSE/AVX/AVX2/FMA/F16C/AES/PCLMUL/SHA/BMI/ADX form in `x64sem_simd_cases.h`, run
/// over five input sets (random bits, ordinary floats and doubles, NaN/infinity/denormal edge
/// cases, strings) and compared with the real CPU: all 256 bits of ymm0-ymm3, rax, rcx, rdx,
/// the defined flags and the memory operand.
#[test]
fn lifted_x64_vector_and_bit_instructions_match_the_real_cpu() {
    #[cfg(target_arch = "x86_64")]
    {
        let missing: Vec<&str> = [
            ("avx2", std::arch::is_x86_feature_detected!("avx2")),
            ("fma", std::arch::is_x86_feature_detected!("fma")),
            ("f16c", std::arch::is_x86_feature_detected!("f16c")),
            ("bmi1", std::arch::is_x86_feature_detected!("bmi1")),
            ("bmi2", std::arch::is_x86_feature_detected!("bmi2")),
            ("adx", std::arch::is_x86_feature_detected!("adx")),
            ("aes", std::arch::is_x86_feature_detected!("aes")),
            (
                "pclmulqdq",
                std::arch::is_x86_feature_detected!("pclmulqdq"),
            ),
            ("sse4.2", std::arch::is_x86_feature_detected!("sse4.2")),
            ("popcnt", std::arch::is_x86_feature_detected!("popcnt")),
            ("lzcnt", std::arch::is_x86_feature_detected!("lzcnt")),
            ("movbe", std::arch::is_x86_feature_detected!("movbe")),
        ]
        .into_iter()
        .filter(|(_, ok)| !ok)
        .map(|(f, _)| f)
        .collect();
        if !missing.is_empty() {
            eprintln!("skipping: the native reference run needs {missing:?}, which this CPU lacks");
            return;
        }
    }
    if !cfg!(target_arch = "x86_64") {
        eprintln!("skipping: the reference run needs an x86-64 host");
        return;
    }
    let dir = scratch_dir("x64sem_simd");
    let src = repo_root().join("tests/fixtures/x64sem_simd.c");
    let Some(lifted) = lift_fixture(&src, &dir) else {
        eprintln!("skipping: x86_64-w64-mingw32-gcc not installed");
        return;
    };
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
    // Cases needing an extension this CPU lacks (SHA-NI on older Intel) print "skipped" natively.
    let skipped = expected.lines().filter(|l| l.ends_with(" skipped")).count();
    if skipped > 0 {
        eprintln!("note: {skipped} lines skipped because this CPU lacks SHA-NI");
    }
    let mismatches: Vec<String> = expected
        .lines()
        .zip(actual_out.lines())
        .filter(|(e, a)| e != a && !e.ends_with(" skipped") && !dot_product_nans_agree(e, a))
        .take(20)
        .map(|(e, a)| format!("  real CPU {e}\n  lifted   {a}"))
        .collect();
    assert!(
        mismatches.is_empty() && expected.lines().count() == actual_out.lines().count(),
        "lines differ (lifted printed {} of {} lines, exit {:?}, stderr: {})\n{}",
        actual_out.lines().count(),
        expected.lines().count(),
        actual.status.code(),
        String::from_utf8_lossy(&actual.stderr),
        mismatches.join("\n")
    );
    assert!(actual.status.success());
    let _ = fs::remove_dir_all(&dir);
}

/// Loops GCC vectorizes with -O3 -march=haswell (AVX2, FMA, BMI2, gathers), lifted and run,
/// against the same program built natively.
#[test]
fn lifted_haswell_compiler_output_matches_the_real_cpu() {
    #[cfg(target_arch = "x86_64")]
    if !(std::arch::is_x86_feature_detected!("avx2")
        && std::arch::is_x86_feature_detected!("fma")
        && std::arch::is_x86_feature_detected!("bmi2")
        && std::arch::is_x86_feature_detected!("movbe"))
    {
        eprintln!("skipping: the native reference run needs a Haswell-class CPU");
        return;
    }
    if !cfg!(target_arch = "x86_64") {
        eprintln!("skipping: the reference run needs an x86-64 host");
        return;
    }
    let dir = scratch_dir("x64sem_haswell");
    let src = repo_root().join("tests/fixtures/x64sem_haswell.c");
    // No FMA contraction, so both compilers compute the same operations.
    let flags = ["-O3", "-march=haswell", "-ffp-contract=off"];
    let Some(lifted) = lift_fixture_with(&src, &dir, &flags) else {
        eprintln!("skipping: x86_64-w64-mingw32-gcc not installed");
        return;
    };
    let native = dir.join("fixture_native");
    let status = Command::new("gcc")
        .args(flags)
        .arg(&src)
        .arg("-o")
        .arg(&native)
        .status()
        .unwrap();
    assert!(status.success(), "native build failed");
    let expected = run(&native);
    assert!(expected.status.success(), "native reference failed");
    let actual = run(&lifted);
    assert_eq!(
        String::from_utf8_lossy(&actual.stdout),
        String::from_utf8_lossy(&expected.stdout),
        "stderr: {}",
        String::from_utf8_lossy(&actual.stderr)
    );
    assert!(actual.status.success());
    let _ = fs::remove_dir_all(&dir);
}

/// div/idiv cases the CPU raises #DE for (zero divisor, quotient overflow in 16, 32 and 64
/// bits) stop with the guest divide-error trap, at -O0 too, where a C division that overflows
/// would raise a host SIGFPE instead.
#[test]
fn divide_errors_trap_as_guest_divide_errors() {
    for case in 0..5 {
        for opt in ["0", "2"] {
            let dir = scratch_dir(&format!("x64sem_div{case}_{opt}"));
            let src = repo_root().join("tests/fixtures/x64sem_divide_error.c");
            let define = format!("-DCASE={case}");
            let Some(exe) = build_win64_with(&src, &dir, &["-O2", &define]) else {
                eprintln!("skipping: x86_64-w64-mingw32-gcc not installed");
                return;
            };
            let lifted = dir.join("fixture_lifted");
            let conv = Command::new(env!("CARGO_BIN_EXE_rosettost"))
                .args(["convert", "--host-binary"])
                .arg(&exe)
                .arg("-o")
                .arg(&lifted)
                .env("ROSETTOST_OPT_LEVEL", opt)
                .output()
                .unwrap();
            assert!(
                conv.status.success(),
                "convert failed: {}",
                String::from_utf8_lossy(&conv.stderr)
            );
            let out = run(&lifted);
            let stderr = String::from_utf8_lossy(&out.stderr);
            assert_eq!(
                String::from_utf8_lossy(&out.stdout),
                "before\n",
                "case {case} at -O{opt}"
            );
            assert!(
                stderr.contains("guest integer divide error"),
                "case {case} at -O{opt}: exit {:?}, stderr {stderr}",
                out.status.code()
            );
            let _ = fs::remove_dir_all(&dir);
        }
    }
}

/// The lifted CPUID reports exactly the extensions the lifter implements: AVX2, FMA, BMI2,
/// SHA and friends, and XCR0 with AVX state; no AVX-512.
#[test]
fn lifted_cpuid_reports_the_implemented_extensions() {
    let dir = scratch_dir("x64sem_cpuid");
    let src = repo_root().join("tests/fixtures/x64sem_cpuid.c");
    let Some(lifted) = lift_fixture(&src, &dir) else {
        eprintln!("skipping: x86_64-w64-mingw32-gcc not installed");
        return;
    };
    let out = run(&lifted);
    assert!(out.status.success(), "{out:?}");
    assert_eq!(
        String::from_utf8_lossy(&out.stdout),
        "max=13 vendor=GenuineIntel\n\
         leaf1.ecx=3ed81203 leaf1.edx=070bfbff\n\
         leaf7.ebx=20080128 leaf7.ecx=00000000 leaf7.edx=00000000\n\
         ext.ecx=00000121 ext.edx=20100000\n\
         xcr0=00000007\n"
    );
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

/// `lock bts/btr/btc` must update only the byte holding the bit: a 32- or 64-bit atomic on an
/// unaligned address can fault on arm64 when it crosses a 16-byte boundary, which an x86-64
/// host never shows, so this checks the generated C.
#[test]
fn lock_bit_ops_use_byte_atomics() {
    let dir = scratch_dir("x64sem_lockbt");
    let src = repo_root().join("tests/fixtures/x64sem_cases.c");
    let Some(exe) = build_win64(&src, &dir) else {
        eprintln!("skipping: x86_64-w64-mingw32-gcc not installed");
        return;
    };
    let app = dir.join("Fixture.app");
    let emit = Command::new(env!("CARGO_BIN_EXE_rosettost"))
        .args(["convert", "--emit-only"])
        .arg(&exe)
        .arg("-o")
        .arg(&app)
        .output()
        .unwrap();
    assert!(
        emit.status.success(),
        "emit-only failed: {}",
        String::from_utf8_lossy(&emit.stderr)
    );
    let c = fs::read_to_string(app.join("Contents/RosettostSource/translated.c")).unwrap();
    for f in [
        "__atomic_fetch_or",
        "__atomic_fetch_and",
        "__atomic_fetch_xor",
    ] {
        assert!(
            c.contains(&format!("{f}((uint8_t*)(uintptr_t)(_ea + (_b >> 3))")),
            "no byte-wide {f} for lock bt*"
        );
        for w in [16, 32, 64] {
            assert!(
                !c.contains(&format!("{f}((uint{w}_t*)(uintptr_t)_ea")),
                "lock bt* uses a {w}-bit {f}"
            );
        }
    }
    let _ = fs::remove_dir_all(&dir);
}

/// DPPS and DPPD add their products in an order Intel and AMD don't specify, so when two
/// products are NaN, which payload comes out differs between CPU models (CI runners and
/// Ryzen disagree). For those instructions a quiet-NaN result lane matches any quiet NaN;
/// every other bit, including the other registers and every non-NaN lane, must still match.
/// shortcut: a lane with a single NaN product has only one valid payload, but the printed line
/// doesn't say how many products were NaN, so it gets the same tolerance; make the fixture
/// print per-lane NaN counts if payload propagation through DPPS ever needs a tighter check.
fn dot_product_nans_agree(expected: &str, actual: &str) -> bool {
    let mnemonic = expected.split_whitespace().next().unwrap_or("");
    let lane_hex = match mnemonic.trim_start_matches('v') {
        "dpps" => 8,
        "dppd" => 16,
        _ => return false,
    };
    let (e_fields, a_fields): (Vec<&str>, Vec<&str>) = (
        expected.split_whitespace().collect(),
        actual.split_whitespace().collect(),
    );
    // Fields: mnemonic and operands up to "#<input set>", then ymm0 (the result), then the rest.
    let Some(result_at) = e_fields.iter().position(|f| f.contains('#')).map(|i| i + 1) else {
        return false;
    };
    if e_fields.len() != a_fields.len()
        || e_fields[..result_at] != a_fields[..result_at]
        || e_fields[result_at + 1..] != a_fields[result_at + 1..]
    {
        return false;
    }
    let (e, a) = (e_fields[result_at], a_fields[result_at]);
    if e.len() != a.len() || e.len() % lane_hex != 0 {
        return false;
    }
    // An arithmetic result is always a quiet NaN, whichever payload wins, so only quiet NaNs
    // (exponent all ones, top mantissa bit set) count.
    let is_quiet_nan = |lane: &str| {
        let bits = u64::from_str_radix(lane, 16).unwrap_or(0);
        if lane_hex == 8 {
            (bits >> 22) & 0x1ff == 0x1ff
        } else {
            (bits >> 51) & 0xfff == 0xfff
        }
    };
    (0..e.len()).step_by(lane_hex).all(|i| {
        let (el, al) = (&e[i..i + lane_hex], &a[i..i + lane_hex]);
        el == al || (is_quiet_nan(el) && is_quiet_nan(al))
    })
}

#[test]
fn dot_product_nan_tolerance_is_narrow() {
    let real = "dpps $0xf3, %xmm1, %xmm0#3 ff8000007fe00000 aa";
    assert!(dot_product_nans_agree(
        real,
        "dpps $0xf3, %xmm1, %xmm0#3 ff8000007fc00000 aa"
    ));
    // A NaN against a number, a different other register, or another instruction still differs.
    assert!(!dot_product_nans_agree(
        real,
        "dpps $0xf3, %xmm1, %xmm0#3 ff80000000000000 aa"
    ));
    assert!(!dot_product_nans_agree(
        real,
        "dpps $0xf3, %xmm1, %xmm0#3 ff8000007fc00000 ab"
    ));
    assert!(!dot_product_nans_agree(
        "addps %xmm1, %xmm0#3 7fe00000 aa",
        "addps %xmm1, %xmm0#3 7fc00000 aa"
    ));
}
