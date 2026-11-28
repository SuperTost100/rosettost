//! 32-bit x86 apps on the full C runtime and the system API lowerings: each fixture is an
//! ordinary MinGW program (its own CRT startup, msvcrt imports), compiled with
//! i686-w64-mingw32-gcc, converted with `--host-binary` and run. The fixtures cover the parts of
//! the x86 bridge where 32-bit and 64-bit guests differ: stack arguments and varargs, 32-bit
//! pointers into the guest arena, structures with pointer-sized fields, x86 FILE objects,
//! callbacks into guest code and guest threads with their own stacks and TEBs.

mod common;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::{Command, Output};

fn fixture(name: &str) -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR"))
        .join("../../tests/fixtures")
        .join(name)
}

fn scratch(test: &str) -> PathBuf {
    let dir = std::env::temp_dir().join(format!("rosettost_x86api_{test}_{}", std::process::id()));
    let _ = fs::remove_dir_all(&dir);
    fs::create_dir_all(&dir).unwrap();
    dir
}

fn check(out: &Output, what: &str) {
    assert!(
        out.status.success(),
        "{what} failed: {}{}",
        String::from_utf8_lossy(&out.stdout),
        String::from_utf8_lossy(&out.stderr)
    );
}

/// Compiles `src` with the MinGW cross compiler `cc` and converts it to a host binary.
fn build(cc: &str, src: &str, dir: &Path, name: &str, libs: &[&str]) -> PathBuf {
    let exe = dir.join(format!("{name}.exe"));
    let out = Command::new(cc)
        .args(["-O2", "-Wall", "-Werror", "-D__USE_MINGW_ANSI_STDIO=0"])
        .args(common::mingw_msvcrt_flags(cc))
        .arg(fixture(src))
        .arg("-o")
        .arg(&exe)
        .args(libs)
        .output()
        .unwrap();
    check(&out, cc);
    let bin = dir.join(name);
    let conv = Command::new(env!("CARGO_BIN_EXE_rosettost"))
        .args(["convert", "--host-binary"])
        .arg(&exe)
        .arg("-o")
        .arg(&bin)
        .output()
        .unwrap();
    check(&conv, "rosettost convert");
    bin
}

fn run(bin: &Path, dir: &Path, args: &[&str]) -> Output {
    Command::new(bin)
        .args(args)
        .current_dir(dir)
        .env("RT_FIXTURE", "hello")
        .output()
        .unwrap()
}

fn assert_output(out: &Output, code: i32, expected: &str, what: &str) {
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert_eq!(
        out.status.code(),
        Some(code),
        "{what} exit status; stdout:\n{stdout}\nstderr:\n{}",
        String::from_utf8_lossy(&out.stderr)
    );
    assert_eq!(stdout, expected, "{what} output");
}

const CRT_EXPECTED: &str = "argc=3 argv1=one argv2=two
envp=1 getenv=hello
putenv=42
mix -7 -1234567890123 3.142 str Z  2.50|42  |00ff 9876543210 1.234568e+004 4000000000
sprintf=a-12-0.5 n=8
snprintf n=-1
sscanf n=5 17 2.5 word 123456789012 -3
strtol=-31 rest=ZZ
strtod=1500.0 rest=x
qsort=1 3 5 7 9
bsearch=3
ftell=15
fgets=line one
fread=18 last=c eof=1
errno=2 No such file or directory null=1
stdout-ok
!
setjmp=5
gmtime=1971-01-01 01:01:01 wday=5 yday=0
math=0.841471 1448.154688 1.414214 -3.000000 0.463648
malloc=1
wide=5-wide len=6
str=Hello World chr=o World rchr=orld cmp=-1 dup=copy
strtok=3
locale=C point=.
done
atexit2
atexit1
";

/// printf/scanf with every argument size, stdio through the x86 FILE, errno, qsort and bsearch
/// callbacks, setjmp/longjmp, time, x87 math results, the heap and atexit. The x64 build of the
/// same program, on the already-verified 64-bit CRT lowering, prints the same thing.
#[test]
fn x86_crt_startup_stdio_printf_scanf_and_callbacks() {
    if !common::require_tool("i686-w64-mingw32-gcc") {
        return;
    }
    let dir = scratch("crt");
    let bin = build("i686-w64-mingw32-gcc", "x86api_crt.c", &dir, "crt32", &[]);
    let out = run(&bin, &dir, &["one", "two"]);
    assert_output(&out, 3, CRT_EXPECTED, "x86 CRT fixture");
    if common::require_tool("x86_64-w64-mingw32-gcc") {
        let bin64 = build("x86_64-w64-mingw32-gcc", "x86api_crt.c", &dir, "crt64", &[]);
        assert_output(
            &run(&bin64, &dir, &["one", "two"]),
            3,
            CRT_EXPECTED,
            "x64 CRT fixture",
        );
    }
    let _ = fs::remove_dir_all(&dir);
}

const THREADS_EXPECTED: &str = "timeout=1
waitall=1 prev=0
thread1 exit=11 distinct_tid=1
thread2 exit=77 distinct_tid=1
thread3 exit=13 distinct_tid=1
thread4 exit=14 distinct_tid=1
locked=80000 atomic=80000 sem=4 tls=4 errno=4
main tls=7 errno=0
beginthreadex=55 66
autoreset=1 1
mutex=1
threads=ok
";

#[test]
fn x86_threads_critical_sections_events_and_tls_slots() {
    if !common::require_tool("i686-w64-mingw32-gcc") {
        return;
    }
    let dir = scratch("threads");
    let bin = build(
        "i686-w64-mingw32-gcc",
        "x86api_threads.c",
        &dir,
        "threads",
        &[],
    );
    assert_output(
        &run(&bin, &dir, &[]),
        0,
        THREADS_EXPECTED,
        "x86 threads fixture",
    );
    let _ = fs::remove_dir_all(&dir);
}

const SYSTEM_EXPECTED: &str = "modules ws=1 same=1 proc=1 none=1 err=127 free=1
file put=10 pos=4 got=456 size=10 links=1
find=2 size=10 dir=1
fullpath part=b.txt inside=1 len_ok=1
move=1
view=09 mapped=1 below2g=1
mapped_write=X
rmdir=1
virtual aligned=1 reserved=1 committed=1 zero=1
release=1
free_after=1
memstatus len=32 total_virtual=7ffe0000 phys=1
sysinfo page=4096 gran=65536 max=7FFEFFFF cpus=1
startupinfo cb=68
heap size=5000 zero=1
utf8 wn=6 e=00e9 bn=7 same=1
format=abc and 42 n=10
env=value1 n=6
module_named=1
process ok=1 pid=1 out=child-output exit=0
system=ok
";

#[test]
fn x86_files_mappings_virtual_memory_and_processes() {
    if !common::require_tool("i686-w64-mingw32-gcc") {
        return;
    }
    let dir = scratch("system");
    let bin = build(
        "i686-w64-mingw32-gcc",
        "x86api_system.c",
        &dir,
        "x86api_system",
        &[],
    );
    assert_output(
        &run(&bin, &dir, &[]),
        0,
        SYSTEM_EXPECTED,
        "x86 system fixture",
    );
    let _ = fs::remove_dir_all(&dir);
}

const SOCKETS_EXPECTED: &str = "startup=0 version=2.2 desc=1
listen port_set=1 addr=127.0.0.1
select=1 isset=1 count=1
recv=4 ping peer=127.0.0.1 client=0
getaddrinfo=0 nodes_ok=1 family=2 port=8080 addrlen=16
hostent type=2 len=4 addr=127.0.0.1
cleanup=0
sockets=ok
";

#[test]
fn x86_sockets_over_loopback() {
    if !common::require_tool("i686-w64-mingw32-gcc") {
        return;
    }
    let dir = scratch("sockets");
    let bin = build(
        "i686-w64-mingw32-gcc",
        "x86api_sockets.c",
        &dir,
        "sockets",
        &["-lws2_32"],
    );
    assert_output(
        &run(&bin, &dir, &[]),
        0,
        SOCKETS_EXPECTED,
        "x86 sockets fixture",
    );
    let _ = fs::remove_dir_all(&dir);
}

const REVIEW_EXPECTED: &str = "strtol=42 rest=x strtok_s=a
connect pending=1 signaled=1 result=1 internal=0
aligned 64k=1 256m=1
variant copy=0 val=-1 clear=0
bstr realloc=1 len=5 same=1
pctype upper=1
virtualalloc base=1 release=1
freelibrary_exit=42
restart=0
wfindfirsti64=1 name=x86api_review.tmp next=-1
srw=80000
review=ok
";

/// Findings from the review of the x86 bridge, each of which trapped, hung or returned the
/// wrong value before its fix.
#[test]
fn x86_bridge_review_regressions() {
    if !common::require_tool("i686-w64-mingw32-gcc") {
        return;
    }
    let dir = scratch("review");
    let bin = build(
        "i686-w64-mingw32-gcc",
        "x86api_review.c",
        &dir,
        "review",
        &["-loleaut32"],
    );
    assert_output(
        &run(&bin, &dir, &[]),
        0,
        REVIEW_EXPECTED,
        "x86 review fixture",
    );
    let _ = fs::remove_dir_all(&dir);
}

/// A stdcall API reached through a GetProcAddress pointer pops its own arguments, as it would
/// on Windows, whichever way its adapter works.
#[test]
fn x86_apis_from_get_proc_address_keep_the_stack_balanced() {
    if !common::require_tool("i686-w64-mingw32-gcc") {
        return;
    }
    let dir = scratch("dynamic");
    let bin = build(
        "i686-w64-mingw32-gcc",
        "x86api_dynamic.c",
        &dir,
        "dynamic",
        &[],
    );
    assert_output(
        &run(&bin, &dir, &[]),
        0,
        "lstrlenA=4 esp=0 set_error=1234 esp=0\nsystem_dll_handles=ok\n",
        "x86 GetProcAddress fixture",
    );
    let _ = fs::remove_dir_all(&dir);
}

/// div/idiv raise #DE like the x64 lifter (EXCEPTION_INT_DIVIDE_BY_ZERO or _OVERFLOW), fences order host
/// memory, and a segment register operand traps instead of reading EAX.
#[test]
fn x86_divide_errors_fences_and_unmodelled_registers() {
    if !common::require_tool("i686-w64-mingw32-gcc") {
        return;
    }
    let dir = scratch("divide");
    let bin = build(
        "i686-w64-mingw32-gcc",
        "x86api_divide.c",
        &dir,
        "divide",
        &["-msse2"],
    );
    assert_output(
        &run(&bin, &dir, &[]),
        0,
        "div=-3 udiv=1333333333 flag=2\n",
        "x86 divide",
    );
    // The divide errors are raised as Windows exceptions; nothing handles them, so the process
    // ends with the exception code (the host keeps its low byte), as on Windows.
    for (arg, code, message) in [
        ("zero", 0x94, "unhandled exception 0xC0000094"),
        ("overflow", 0x95, "unhandled exception 0xC0000095"),
        ("segment", 125, "unsupported register at RVA"),
    ] {
        let out = run(&bin, &dir, &[arg]);
        let stderr = String::from_utf8_lossy(&out.stderr);
        assert_eq!(out.status.code(), Some(code), "{arg}: {stderr}");
        assert!(stderr.contains(message), "{arg}: {stderr}");
    }
    let app = dir.join("divide.app");
    let emit = Command::new(env!("CARGO_BIN_EXE_rosettost"))
        .args(["convert", "--emit-only"])
        .arg(dir.join("divide.exe"))
        .arg("-o")
        .arg(&app)
        .output()
        .unwrap();
    check(&emit, "rosettost convert --emit-only");
    let src = fs::read_to_string(app.join("Contents/RosettostSource/translated.c")).unwrap();
    assert!(
        src.contains("__atomic_thread_fence(__ATOMIC_SEQ_CST)"),
        "mfence was lifted without a host fence"
    );
    let _ = fs::remove_dir_all(&dir);
}
