//! End-to-end tests for Windows exceptions in x64, ARM64 and x86 guests: structured
//! exceptions, C++ exceptions and the exceptions the translated code raises itself (divide
//! errors, int3, brk).
//!
//! - `eh_cxx_mingw.cpp`: g++ -static, where libstdc++ and libgcc's SEH unwinder are guest code
//!   running on the lowered RaiseException, RtlUnwindEx and RtlVirtualUnwind.
//! - `eh_seh_msvc.c`: clang for x86_64-pc-windows-msvc, `__try`/`__except`/`__finally` through
//!   vcruntime's `__C_specific_handler`.
//! - `eh_cxx_msvc.cpp`: clang C++ for the MSVC ABI, `throw` and `catch` through vcruntime's
//!   `_CxxThrowException` and `__CxxFrameHandler3`.
//! - `eh_fh4_msvc.cpp` with `eh_fh4_x64.s` or `eh_fh4_arm64.s`: hand-written FuncInfo4 tables
//!   for `__CxxFrameHandler4`.
//! - `eh_fpc_msvc.c` with `eh_fpc_x64.s`: Free Pascal's scope tables and language handler.
//! - The MSVC fixtures are built for x64 and ARM64 (clang for aarch64-pc-windows-msvc).
//!
//! Each fixture prints `ok <check>` or `FAIL <check>` and a final `<tag>=ok`.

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

fn fixtures() -> PathBuf {
    repo_root().join("tests/fixtures")
}

fn fresh_dir(name: &str) -> PathBuf {
    let dir = std::env::temp_dir().join(format!("rosettost_eh_{name}_{}", std::process::id()));
    let _ = fs::remove_dir_all(&dir);
    fs::create_dir_all(&dir).unwrap();
    dir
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

fn convert(exe: &Path, bin: &Path) {
    let conv = Command::new(env!("CARGO_BIN_EXE_rosettost"))
        .args(["convert", "--host-binary"])
        .arg(exe)
        .arg("-o")
        .arg(bin)
        .output()
        .unwrap();
    assert_ok("rosettost convert", &conv);
}

fn run(bin: &Path, args: &[&str]) -> Output {
    Command::new(bin).args(args).output().unwrap()
}

/// Every check passed and the last line is `<tag>=ok`. Returns stdout.
fn assert_checks(out: &Output, tag: &str) -> String {
    let stdout = String::from_utf8_lossy(&out.stdout).into_owned();
    let stderr = String::from_utf8_lossy(&out.stderr);
    let failed: Vec<&str> = stdout.lines().filter(|l| l.starts_with("FAIL")).collect();
    assert!(
        failed.is_empty() && stdout.contains(&format!("{tag}=ok\n")),
        "{tag}: {failed:?}\nstdout:\n{stdout}\nstderr:\n{stderr}"
    );
    stdout
}

fn runs(cmd: &Path, arg: &str) -> bool {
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
    candidates.into_iter().find(|c| runs(c, "--version"))
}

fn find_llvm_dlltool() -> Option<PathBuf> {
    let mut candidates: Vec<PathBuf> = [
        "llvm-dlltool",
        "llvm-dlltool-20",
        "llvm-dlltool-19",
        "llvm-dlltool-18",
    ]
    .iter()
    .map(PathBuf::from)
    .collect();
    candidates.push(PathBuf::from("/opt/rocm/llvm/bin/llvm-dlltool"));
    candidates.into_iter().find(|c| {
        Command::new(c)
            .arg("--help")
            .output()
            .is_ok_and(|o| !o.stdout.is_empty() || !o.stderr.is_empty())
    })
}

/// Builds `sources` (C, C++ or assembly in `tests/fixtures`) with clang for the MSVC ABI and
/// links them with lld-link against import libraries made from `eh_kernel32.def`,
/// `eh_vcruntime.def` and `eh_msvcrt.def`. The first source names the program. None when the
/// toolchain is missing and ROSETTOST_ALLOW_MISSING_TOOLCHAIN=1 allows skipping.
fn build_msvc(dir: &Path, sources: &[&str], extra_flags: &[&str]) -> Option<PathBuf> {
    build_msvc_for(Arch::X64, dir, sources, extra_flags)
}

/// The guest architecture a fixture is built for.
#[derive(Clone, Copy, PartialEq, Eq)]
enum Arch {
    X64,
    Arm64,
    X86,
}

impl Arch {
    fn triple(self) -> &'static str {
        match self {
            Arch::X64 => "--target=x86_64-pc-windows-msvc",
            Arch::Arm64 => "--target=aarch64-pc-windows-msvc",
            Arch::X86 => "--target=i686-pc-windows-msvc",
        }
    }
    fn machine(self) -> &'static str {
        match self {
            Arch::X64 => "/machine:x64",
            Arch::Arm64 => "/machine:arm64",
            Arch::X86 => "/machine:x86",
        }
    }
}

/// `build_msvc` for any of the three architectures.
fn build_msvc_for(
    arch: Arch,
    dir: &Path,
    sources: &[&str],
    extra_flags: &[&str],
) -> Option<PathBuf> {
    for tool in ["clang", "clang++"] {
        if !common::require_tool(tool) {
            return None;
        }
    }
    let Some(lld_link) = find_lld_link() else {
        common::tool_missing("lld-link");
        return None;
    };
    let mut libs = Vec::new();
    if arch == Arch::X86 {
        // x86 import libraries need stdcall decorations (GetStdHandle@4) on the symbols but not
        // on the imported names, which llvm-dlltool's --kill-at gives and lld-link /lib does not.
        let Some(dlltool) = find_llvm_dlltool() else {
            common::tool_missing("llvm-dlltool");
            return None;
        };
        for def in ["eh_kernel32_x86", "eh_vcruntime_x86", "eh_msvcrt_x86"] {
            let lib = dir.join(format!("{def}.lib"));
            let out = Command::new(&dlltool)
                .args(["-m", "i386", "-k", "-d"])
                .arg(fixtures().join(format!("{def}.def")))
                .arg("-l")
                .arg(&lib)
                .output()
                .unwrap();
            assert_ok("llvm-dlltool", &out);
            libs.push(lib);
        }
    } else {
        for def in ["eh_kernel32", "eh_vcruntime", "eh_vcruntime1", "eh_msvcrt"] {
            let lib = dir.join(format!("{def}.lib"));
            let out = Command::new(&lld_link)
                .arg("/lib")
                .arg(format!(
                    "/def:{}",
                    fixtures().join(format!("{def}.def")).display()
                ))
                .arg(arch.machine())
                .arg(format!("/out:{}", lib.display()))
                .output()
                .unwrap();
            assert_ok("lld-link /lib", &out);
            libs.push(lib);
        }
    }
    let mut objs = Vec::new();
    for source in sources {
        let (stem, ext) = source.rsplit_once('.').unwrap();
        let obj = dir.join(format!("{stem}.obj"));
        let compiler = if ext == "cpp" { "clang++" } else { "clang" };
        let mut cc = Command::new(compiler);
        cc.args([arch.triple(), "-c"]);
        if ext != "s" {
            // MSVC gives every non-leaf function unwind data; clang needs asking for it.
            cc.args([
                "-O2",
                "-ffreestanding",
                "-fno-builtin",
                "-fno-stack-protector",
                "-fasynchronous-unwind-tables",
                "-Wall",
            ])
            .args(extra_flags);
        }
        if ext == "cpp" {
            cc.args(["-fexceptions", "-fcxx-exceptions"]);
        }
        let out = cc
            .arg(fixtures().join(source))
            .arg("-o")
            .arg(&obj)
            .output()
            .unwrap();
        assert_ok(compiler, &out);
        objs.push(obj);
    }
    let stem = sources[0].rsplit_once('.').unwrap().0;
    let exe = dir.join(format!("{stem}.exe"));
    let link = Command::new(&lld_link)
        .args(["/entry:entry", "/subsystem:console", "/nodefaultlib"])
        // The fixtures have no SAFESEH table (the runtime does not check one either).
        .args(if arch == Arch::X86 {
            &["/safeseh:no"][..]
        } else {
            &[][..]
        })
        .args(&objs)
        .args(&libs)
        .arg(format!("/out:{}", exe.display()))
        .output()
        .unwrap();
    assert_ok("lld-link", &link);
    let bin = dir.join(stem);
    convert(&exe, &bin);
    Some(bin)
}

#[test]
fn mingw_cxx_exceptions_unwind_through_the_lowered_ntdll_primitives() {
    if !common::require_tool("x86_64-w64-mingw32-g++") {
        return;
    }
    let dir = fresh_dir("mingw_cxx");
    let exe = dir.join("eh_cxx_mingw.exe");
    let cc = Command::new("x86_64-w64-mingw32-g++")
        .args(["-O2", "-static"])
        .arg(fixtures().join("eh_cxx_mingw.cpp"))
        .arg("-o")
        .arg(&exe)
        .output()
        .unwrap();
    assert_ok("x86_64-w64-mingw32-g++", &cc);
    let bin = dir.join("eh_cxx_mingw");
    convert(&exe, &bin);

    let out = run(&bin, &[]);
    assert_checks(&out, "eh_cxx");
    assert_eq!(out.status.code(), Some(0));

    // Nothing catches it: MinGW's top-level filter lets RaiseException return, libstdc++ calls
    // std::terminate, and abort ends the process with exit code 3, as on Windows.
    let out = run(&bin, &["terminate"]);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert_eq!(
        String::from_utf8_lossy(&out.stdout),
        "throwing nothing catches\n"
    );
    assert!(
        stderr.contains("terminate called after throwing an instance of 'std::runtime_error'"),
        "stderr: {stderr}"
    );
    assert_eq!(out.status.code(), Some(3), "stderr: {stderr}");
    let _ = fs::remove_dir_all(&dir);
}

#[test]
fn msvc_structured_exceptions_run_filters_finally_blocks_and_vectored_handlers() {
    seh_checks(Arch::X64, "msvc_seh");
}

/// ARM64: the same fixture, with its divide check raised by `brk #0xf004` as MSVC emits it.
#[test]
fn arm64_structured_exceptions_run_filters_finally_blocks_and_vectored_handlers() {
    seh_checks(Arch::Arm64, "arm64_seh");
}

fn seh_checks(arch: Arch, name: &str) {
    let dir = fresh_dir(name);
    let Some(bin) = build_msvc_for(arch, &dir, &["eh_seh_msvc.c"], &[]) else {
        return;
    };
    let out = run(&bin, &[]);
    assert_checks(&out, "eh_seh");
    assert_eq!(out.status.code(), Some(0));

    // An exception nothing handles ends the process with its code (the host keeps the low
    // byte: 0xE0000123 -> 0x23), after the report Windows Error Reporting would give.
    let out = run(&bin, &["unhandled"]);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert_eq!(String::from_utf8_lossy(&out.stdout), "raising\n");
    assert!(
        stderr.contains("unhandled exception 0xE0000123") && stderr.contains("eh_seh_msvc.exe+0x"),
        "stderr: {stderr}"
    );
    assert_eq!(out.status.code(), Some(0x23));

    // A top-level filter returning EXCEPTION_EXECUTE_HANDLER: the stack unwinds (running
    // __finally blocks) and the process exits with the exception code.
    let out = run(&bin, &["filter"]);
    assert_eq!(
        String::from_utf8_lossy(&out.stdout),
        "top-level filter saw 0xe0000042\nfinally ran during the exit unwind\n"
    );
    assert_eq!(out.status.code(), Some(0x42));

    // A top-level filter or a vectored handler that continues a noncontinuable exception raises
    // STATUS_NONCONTINUABLE_EXCEPTION (0xC0000025) instead of resuming after RaiseException.
    // One that continues that status too ends the process with it.
    for mode in ["continue", "vectored", "continue-always", "vectored-always"] {
        let out = run(&bin, &[mode]);
        let stderr = String::from_utf8_lossy(&out.stderr);
        assert_eq!(String::from_utf8_lossy(&out.stdout), "", "{mode}: {stderr}");
        assert!(
            stderr.contains("unhandled exception 0xC0000025"),
            "{mode}: {stderr}"
        );
        assert_eq!(out.status.code(), Some(0x25), "{mode}");
    }

    // An unhandled int3 (brk #0xf000 on ARM64) is EXCEPTION_BREAKPOINT (0x80000003).
    let out = run(&bin, &["breakpoint"]);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(
        stderr.contains("unhandled exception 0x80000003 (breakpoint)"),
        "stderr: {stderr}"
    );
    assert_eq!(out.status.code(), Some(3));
    let _ = fs::remove_dir_all(&dir);
}

#[test]
fn msvc_cxx_exceptions_go_through_the_vcruntime_frame_handler() {
    cxx_checks(Arch::X64, "msvc_cxx");
}

/// ARM64 catch funclets run with the parent frame's x29 and nonvolatile registers.
#[test]
fn arm64_cxx_exceptions_go_through_the_vcruntime_frame_handler() {
    cxx_checks(Arch::Arm64, "arm64_cxx");
}

fn cxx_checks(arch: Arch, name: &str) {
    let dir = fresh_dir(name);
    let Some(bin) = build_msvc_for(arch, &dir, &["eh_cxx_msvc.cpp"], &[]) else {
        return;
    };
    let out = run(&bin, &[]);
    assert_checks(&out, "eh_cxx_msvc");
    assert_eq!(out.status.code(), Some(0));

    // Without the CRT startup there is no top-level filter calling terminate(): the exception
    // is unhandled and the report names the thrown type.
    let out = run(&bin, &["uncaught"]);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(
        stderr.contains("unhandled exception 0xE06D7363 (C++ exception of type struct Derived)"),
        "stderr: {stderr}"
    );
    assert_eq!(out.status.code(), Some(0x63));
    let _ = fs::remove_dir_all(&dir);
}

/// Cases from the review: continuing after int3 and `int 0x2c` (which used to break the
/// translation), vectored handlers removed by an earlier handler, unwinding at an epilog's
/// tail jump.
#[test]
fn exception_edge_cases_in_c() {
    let dir = fresh_dir("regress_c");
    let Some(bin) = build_msvc(&dir, &["eh_regress_msvc.c", "eh_regress_tail.s"], &[]) else {
        return;
    };
    let out = run(&bin, &[]);
    assert_checks(&out, "eh_regress");
    assert_eq!(out.status.code(), Some(0));
    let _ = fs::remove_dir_all(&dir);
}

/// Cases from the review: a structured exception caught by `catch(...)` under /EHa, and a
/// longjmp after an exception was caught in the function that called setjmp.
#[test]
fn exception_edge_cases_in_cxx() {
    let dir = fresh_dir("regress_cxx");
    let Some(bin) = build_msvc(&dir, &["eh_regress_msvc.cpp"], &["-fasync-exceptions"]) else {
        return;
    };
    let out = run(&bin, &[]);
    assert_checks(&out, "eh_regress_cxx");
    assert_eq!(out.status.code(), Some(0));
    let _ = fs::remove_dir_all(&dir);
}

/// __CxxFrameHandler4 (vcruntime140_1.dll) with hand-written FuncInfo4 tables: continuation
/// indexes and addresses, DtorWithObj and DtorWithPtrToObj unwind entries.
#[test]
fn x64_fh4_tables_go_through_the_lowered_cxx_frame_handler4() {
    let dir = fresh_dir("x64_fh4");
    let Some(bin) = build_msvc(&dir, &["eh_fh4_msvc.cpp", "eh_fh4_x64.s"], &[]) else {
        return;
    };
    let out = run(&bin, &[]);
    assert_checks(&out, "eh_fh4");
    assert_eq!(out.status.code(), Some(0));
    let _ = fs::remove_dir_all(&dir);
}

/// Free Pascal's scope tables (`{ Typ, Start, End, Handler }`): catch-all, typed and implicit
/// scopes resume at addresses only the tables name, and finally procedures are only called by
/// the language handler.
#[test]
fn x64_free_pascal_scope_tables_resume_their_except_blocks() {
    let dir = fresh_dir("x64_fpc");
    let Some(bin) = build_msvc(&dir, &["eh_fpc_msvc.c", "eh_fpc_x64.s"], &[]) else {
        return;
    };
    let out = run(&bin, &[]);
    assert_checks(&out, "eh_fpc");
    assert_eq!(out.status.code(), Some(0));
    let _ = fs::remove_dir_all(&dir);
}

#[test]
fn arm64_fh4_tables_go_through_the_lowered_cxx_frame_handler4() {
    let dir = fresh_dir("arm64_fh4");
    let Some(bin) = build_msvc_for(
        Arch::Arm64,
        &dir,
        &["eh_fh4_msvc.cpp", "eh_fh4_arm64.s"],
        &[],
    ) else {
        return;
    };
    let out = run(&bin, &[]);
    assert_checks(&out, "eh_fh4");
    assert_eq!(out.status.code(), Some(0));
    let _ = fs::remove_dir_all(&dir);
}

/// The ARM64 unwinder from guest code: RtlVirtualUnwind over packed and full unwind data, and
/// a handler stepping over `brk #0xf000`.
#[test]
fn arm64_virtual_unwind_walks_packed_and_full_unwind_data() {
    let dir = fresh_dir("arm64_unwind");
    let Some(bin) = build_msvc_for(
        Arch::Arm64,
        &dir,
        &["eh_unwind_arm64.c", "eh_unwind_any_reg_arm64.s"],
        &[],
    ) else {
        return;
    };
    let out = run(&bin, &[]);
    assert_checks(&out, "eh_unwind");
    assert_eq!(out.status.code(), Some(0));
    let _ = fs::remove_dir_all(&dir);
}

/// x86: `__try` through msvcrt's `_except_handler3` on the `fs:[0]` chain, faults raised by
/// the translated code (divide errors, int3) included.
#[test]
fn x86_structured_exceptions_run_filters_finally_blocks_and_vectored_handlers() {
    seh_checks(Arch::X86, "x86_seh");
}

/// x86 C++ through `__CxxFrameHandler3` (FuncInfo in eax), catch funclets returning their
/// continuation, and `_CxxThrowException` with absolute ThrowInfo pointers.
#[test]
fn x86_cxx_exceptions_go_through_the_vcruntime_frame_handler() {
    cxx_checks(Arch::X86, "x86_cxx");
}

/// MinGW i686 uses DWARF-2 unwinding: libgcc's unwinder is guest code that reads .eh_frame,
/// and __builtin_eh_return returns into a landing pad in a live frame.
#[test]
fn mingw_i686_dw2_cxx_exceptions_reach_their_landing_pads() {
    if !common::require_tool("i686-w64-mingw32-g++") {
        return;
    }
    // A compiler built for SJLJ exceptions (Homebrew's) can't produce the program this test is
    // about, so it counts as a missing DWARF-2 toolchain.
    if common::mingw_uses_sjlj_exceptions("i686-w64-mingw32-g++") {
        common::tool_missing("a DWARF-2 i686-w64-mingw32-g++ (this one throws with SJLJ)");
        return;
    }
    let dir = fresh_dir("mingw_i686_cxx");
    let exe = dir.join("eh_cxx_mingw.exe");
    let cc = Command::new("i686-w64-mingw32-g++")
        .args(["-O2", "-static"])
        .arg(fixtures().join("eh_cxx_mingw.cpp"))
        .arg("-o")
        .arg(&exe)
        .output()
        .unwrap();
    assert_ok("i686-w64-mingw32-g++", &cc);
    let bin = dir.join("eh_cxx_mingw");
    convert(&exe, &bin);

    let out = run(&bin, &[]);
    assert_checks(&out, "eh_cxx");
    assert_eq!(out.status.code(), Some(0));

    let out = run(&bin, &["terminate"]);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(
        stderr.contains("terminate called after throwing an instance of 'std::runtime_error'"),
        "stderr: {stderr}"
    );
    assert_eq!(out.status.code(), Some(3), "stderr: {stderr}");
    let _ = fs::remove_dir_all(&dir);
}

/// Catch blocks abandoned from a nested catch, and catches nested in a recursive catch.
fn catch_cases(arch: Arch, name: &str) {
    let dir = fresh_dir(name);
    let Some(bin) = build_msvc_for(arch, &dir, &["eh_catch_cases.cpp"], &[]) else {
        return;
    };
    let out = run(&bin, &[]);
    assert_checks(&out, "eh_catch_cases");
    assert_eq!(out.status.code(), Some(0));
    let _ = fs::remove_dir_all(&dir);
}

#[test]
fn x64_catch_blocks_end_in_unusual_ways() {
    catch_cases(Arch::X64, "x64_catch_cases");
}

#[test]
fn arm64_catch_blocks_end_in_unusual_ways() {
    catch_cases(Arch::Arm64, "arm64_catch_cases");
}

#[test]
fn x86_catch_blocks_end_in_unusual_ways() {
    catch_cases(Arch::X86, "x86_catch_cases");
}

/// x86 longjmp out of a __try unwinds the SEH chain back to the setjmp frame.
#[test]
fn x86_longjmp_unwinds_the_seh_chain() {
    let dir = fresh_dir("x86_longjmp");
    let Some(bin) = build_msvc_for(Arch::X86, &dir, &["eh_longjmp_x86.c"], &[]) else {
        return;
    };
    let out = run(&bin, &[]);
    assert_checks(&out, "eh_longjmp");
    assert_eq!(out.status.code(), Some(0));
    let _ = fs::remove_dir_all(&dir);
}
