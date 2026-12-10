//! End-to-end checks for the 32-bit x86 path: guest memory bounds in the import bridge,
//! stdcall argument pops for shared adapters, and the SSE/x87/string instructions the lifter
//! supports. Each fixture is compiled with i686-w64-mingw32-gcc, converted with
//! `--host-binary` and run.

mod common;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::{Command, Output};

fn rosettost_bin() -> PathBuf {
    PathBuf::from(env!("CARGO_BIN_EXE_rosettost"))
}

fn fixture(name: &str) -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR"))
        .join("../../tests/fixtures")
        .join(name)
}

fn have(tool: &str, arg: &str) -> bool {
    Command::new(tool).arg(arg).output().is_ok()
}

fn scratch(test: &str) -> PathBuf {
    let dir = std::env::temp_dir().join(format!("rosettost_x86rev_{test}_{}", std::process::id()));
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

/// Compiles `src` to an i686 PE and converts it to a host binary.
fn build_and_convert(src: &Path, dir: &Path, name: &str, flags: &[&str], stubs: bool) -> PathBuf {
    let exe = dir.join(format!("{name}.exe"));
    let cc = Command::new("i686-w64-mingw32-gcc")
        .args([
            "-O2",
            "-fno-builtin",
            "-fno-math-errno",
            "-nostdlib",
            "-e",
            "_entry@0",
        ])
        .args(flags)
        .arg(src)
        .args(["-lkernel32", "-ladvapi32", "-lmsvcrt", "-lgcc", "-o"])
        .arg(&exe)
        .output()
        .unwrap();
    check(&cc, "i686-w64-mingw32-gcc");
    let bin = dir.join(name);
    let mut conv = Command::new(rosettost_bin());
    conv.arg("convert");
    if stubs {
        conv.arg("--allow-stubs");
    }
    let conv = conv
        .arg("--host-binary")
        .arg(&exe)
        .arg("-o")
        .arg(&bin)
        .output()
        .unwrap();
    check(&conv, "rosettost convert");
    bin
}

fn run_in(bin: &Path, dir: &Path) -> Output {
    Command::new(bin).current_dir(dir).output().unwrap()
}

fn assert_trap(out: &Output, what: &str) {
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert_eq!(out.status.code(), Some(125), "{what}: stderr={stderr}");
    assert!(
        stderr.contains("[rosettost trap] x86 out-of-bounds memory access"),
        "{what}: stderr={stderr}"
    );
    assert!(
        !String::from_utf8_lossy(&out.stdout).contains("survived"),
        "{what} kept running"
    );
}

#[test]
fn x86_api_arguments_stay_inside_the_guest_arena() {
    if !common::require_tool("i686-w64-mingw32-gcc") {
        return;
    }
    let dir = scratch("bounds");
    let src = fixture("x86rev_bounds.c");
    let cases = [
        (1, "WriteFile past the arena end"),
        (2, "memset past the arena end"),
        (3, "unterminated string at the arena end"),
        (4, "near-NULL store"),
        (6, "WriteFile from above the arena"),
    ];
    for (case, what) in cases {
        let bin = build_and_convert(
            &src,
            &dir,
            &format!("case{case}"),
            &[&format!("-DCASE={case}")],
            false,
        );
        let out = run_in(&bin, &dir);
        assert_trap(&out, what);
    }
    let leaked = fs::metadata(dir.join("leak.bin"))
        .map(|m| m.len())
        .unwrap_or(0);
    assert_eq!(leaked, 0, "WriteFile copied host memory into leak.bin");

    let bin = build_and_convert(&src, &dir, "case5", &["-DCASE=5"], false);
    let out = run_in(&bin, &dir);
    assert!(
        out.status.success(),
        "HeapReAlloc with a corrupted header exited {:?}: {}",
        out.status.code(),
        String::from_utf8_lossy(&out.stderr)
    );
    assert_eq!(String::from_utf8_lossy(&out.stdout).trim(), "realloc_ok");

    let bin = build_and_convert(&src, &dir, "case7", &["-DCASE=7"], false);
    let out = run_in(&bin, &dir);
    assert!(
        out.status.success(),
        "HeapAlloc after a corrupted block size exited {:?}: {}",
        out.status.code(),
        String::from_utf8_lossy(&out.stderr)
    );
    assert_eq!(String::from_utf8_lossy(&out.stdout).trim(), "heap_walk_ok");
    let _ = fs::remove_dir_all(&dir);
}

#[test]
fn x86_shared_adapters_pop_stdcall_arguments() {
    if !common::require_tool("i686-w64-mingw32-gcc") {
        return;
    }
    let dir = scratch("stdcall");
    let bin = build_and_convert(&fixture("x86rev_stdcall.c"), &dir, "stdcall", &[], false);
    let out = run_in(&bin, &dir);
    // The fixture ends with TerminateProcess(GetCurrentProcess(), 7).
    assert_eq!(out.status.code(), Some(7), "x86rev_stdcall exit status");
    assert_eq!(
        String::from_utf8_lossy(&out.stdout).trim(),
        "seh2=141 ptr=71 tail=81 lstrlen=54 heap=92 terminate=7"
    );
    let _ = fs::remove_dir_all(&dir);
}

#[test]
fn x86_virtual_protect_alloc_ex_resume_thread_and_overlapped_result() {
    if !common::require_tool("i686-w64-mingw32-gcc") {
        return;
    }
    let dir = scratch("sysapis");
    let bin = build_and_convert(&fixture("x86rev_sysapis.c"), &dir, "sysapis", &[], false);
    let out = run_in(&bin, &dir);
    assert!(
        out.status.success(),
        "stderr={}",
        String::from_utf8_lossy(&out.stderr)
    );
    assert_eq!(
        String::from_utf8_lossy(&out.stdout).trim(),
        "protect=3111 alloc_ex=8111 resume=41 overlapped=5111 recommit=6111 restart=71"
    );
    let _ = fs::remove_dir_all(&dir);
}

#[test]
fn x86_stdcall_stub_with_unknown_arguments_traps() {
    if !common::require_tool("i686-w64-mingw32-gcc") {
        return;
    }
    let dir = scratch("stub");
    let bin = build_and_convert(&fixture("x86rev_stub.c"), &dir, "stub", &[], true);
    let out = run_in(&bin, &dir);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert_eq!(out.status.code(), Some(125), "stderr={stderr}");
    assert_eq!(String::from_utf8_lossy(&out.stdout).trim(), "crt_stub=0");
    assert!(
        stderr.contains(
            "x86 stdcall import KERNEL32.dll!GetSystemTimes has an unknown argument count"
        ),
        "stderr={stderr}"
    );
    let _ = fs::remove_dir_all(&dir);
}

/// Output of tests/fixtures/x86rev_fpu.c, identical for a native `gcc -m32` build.
const FPU_EXPECTED: &str = "fmul=2375 poly=4875000 mix=-831818 sqrt=2645751 toi=-7 \
toi_big=-2147483648 toll=-123456789012345 tou=3000000000 itod=-7000000 lltod=-123456789012345 \
ulltod=1099511627775 tof=100000001 min=-1250000 negabs=-1250000 cmp=1228 ld=4000 \
div=-123456789012 mod=-345 udiv=512 shr=17179869183 strlen=11 memcmp=-98000 cmpsw_back=1 \
lodsb=261 lodswd=305424556 scasd=36 cx8=10 cx8_seen=2864434397 pushfd=69 popfd=1111 id=1 \
lahf=71111 cwd=655350 cpuid=1 rdtsc=1 fisttp=-2 fcom_st0=640";

#[test]
fn x86_float_string_and_int64_code_matches_native() {
    if !common::require_tool("i686-w64-mingw32-gcc") {
        return;
    }
    let dir = scratch("fpu");
    let src = fixture("x86rev_fpu.c");
    let native_cc = have("gcc", "--version");
    // Default x87 codegen, pre-P6 x87 (FCOM + FNSTSW + SAHF), and SSE2 scalar math.
    let variants: [(&str, &[&str]); 3] = [
        ("x87", &[]),
        ("i386", &["-march=i386"]),
        ("sse2", &["-msse2", "-mfpmath=sse"]),
    ];
    for (name, flags) in variants {
        let bin = build_and_convert(&src, &dir, name, flags, false);
        let out = run_in(&bin, &dir);
        check(&out, name);
        let lifted = String::from_utf8_lossy(&out.stdout).trim().to_string();
        assert_eq!(lifted, FPU_EXPECTED, "{name}: lifted output");

        // Native 32-bit reference build, when the host has a multilib gcc.
        let native = dir.join(format!("{name}_native"));
        let built = native_cc
            && Command::new("gcc")
                .args([
                    "-m32",
                    "-O2",
                    "-fno-builtin",
                    "-fno-math-errno",
                    "-fno-pie",
                    "-no-pie",
                ])
                .args(flags)
                .arg(&src)
                .arg("-o")
                .arg(&native)
                .output()
                .is_ok_and(|o| o.status.success());
        if built {
            let out = run_in(&native, &dir);
            check(&out, &format!("{name} native"));
            assert_eq!(
                String::from_utf8_lossy(&out.stdout).trim(),
                lifted,
                "{name}: lifted and native gcc -m32 builds differ"
            );
        }
    }
    let _ = fs::remove_dir_all(&dir);
}
