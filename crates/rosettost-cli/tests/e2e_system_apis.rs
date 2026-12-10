//! End-to-end tests for the system API lowerings: kernel objects and waits, child processes
//! and pipes, file system calls, system information, sockets, IDN conversions and security.
//! Each test cross-compiles a `tests/fixtures/glue_*.c` fixture with MinGW, translates it to a
//! host binary and runs it. Fixtures print `ok <check>` or `FAIL <check>` per check.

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
    let dir = std::env::temp_dir().join(format!("rosettost_sys_{name}_{}", std::process::id()));
    let _ = fs::remove_dir_all(&dir);
    fs::create_dir_all(&dir).unwrap();
    dir
}

/// Compiles `tests/fixtures/<fixture>.c` (with `<fixture>.rc` when there is one) and translates
/// it to a host binary in `dir`. Returns `None` when MinGW is missing and
/// ROSETTOST_ALLOW_MISSING_TOOLCHAIN=1 allows skipping.
fn build_fixture(dir: &Path, fixture: &str, libs: &[&str]) -> Option<PathBuf> {
    if !common::require_tool("x86_64-w64-mingw32-gcc") {
        return None;
    }
    let exe = dir.join(format!("{fixture}.exe"));
    let src = repo_root().join(format!("tests/fixtures/{fixture}.c"));
    let rc = repo_root().join(format!("tests/fixtures/{fixture}.rc"));
    let mut objects = Vec::new();
    if rc.exists() {
        if !common::require_tool("x86_64-w64-mingw32-windres") {
            return None;
        }
        let res = dir.join(format!("{fixture}_res.o"));
        let status = Command::new("x86_64-w64-mingw32-windres")
            .arg(&rc)
            .args(["-O", "coff", "-o"])
            .arg(&res)
            .status()
            .unwrap();
        assert!(status.success(), "failed to compile {}", rc.display());
        objects.push(res);
    }
    let status = Command::new("x86_64-w64-mingw32-gcc")
        .args(["-O2", "-nostdlib", "-e", "entry"])
        .arg(&src)
        .args(&objects)
        .arg("-o")
        .arg(&exe)
        .args(libs)
        .arg("-lkernel32")
        .status()
        .unwrap();
    assert!(status.success(), "failed to compile {}", src.display());

    let bin = dir.join(fixture);
    let conv = Command::new(env!("CARGO_BIN_EXE_rosettost"))
        .args(["convert", "--host-binary"])
        .arg(&exe)
        .arg("-o")
        .arg(&bin)
        .output()
        .unwrap();
    assert!(
        conv.status.success(),
        "convert failed: {}",
        String::from_utf8_lossy(&conv.stderr)
    );
    Some(bin)
}

/// Runs `cmd` and returns its output, killing it if it runs longer than `secs` seconds.
fn output_within(cmd: &mut Command, secs: u64) -> Output {
    let mut child = cmd
        .stdout(std::process::Stdio::piped())
        .stderr(std::process::Stdio::piped())
        .spawn()
        .unwrap();
    let deadline = std::time::Instant::now() + std::time::Duration::from_secs(secs);
    while child.try_wait().unwrap().is_none() {
        if std::time::Instant::now() > deadline {
            let _ = child.kill();
            break;
        }
        std::thread::sleep(std::time::Duration::from_millis(50));
    }
    child.wait_with_output().unwrap()
}

fn assert_all_checks_passed(out: &Output, done_marker: &str) {
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(
        !stdout.contains("FAIL") && stdout.contains(done_marker),
        "fixture reported failures (exit {:?}):\n{stdout}\nstderr: {}",
        out.status.code(),
        String::from_utf8_lossy(&out.stderr)
    );
    assert!(
        out.status.success(),
        "exit {:?}: {stdout}",
        out.status.code()
    );
}

#[test]
fn kernel_objects_and_waits_behave_like_windows() {
    let tmp = fresh_dir("sync");
    let Some(bin) = build_fixture(&tmp, "glue_sync_win64", &["-lsynchronization"]) else {
        return;
    };
    let out = Command::new(&bin).current_dir(&tmp).output().unwrap();
    assert_all_checks_passed(&out, "glue_sync=ok");
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn child_processes_pipes_and_named_pipes() {
    let tmp = fresh_dir("process");
    let Some(bin) = build_fixture(&tmp, "glue_process_win64", &[]) else {
        return;
    };
    let out = Command::new(&bin).current_dir(&tmp).output().unwrap();
    assert_all_checks_passed(&out, "glue_process=ok");
    let _ = fs::remove_dir_all(&tmp);
}

/// The guest sees PATH as a Windows list and finds native programs under their .exe names, as
/// Rust's Command searches for them; children start suspended until ResumeThread or
/// NtResumeProcess (hyperfine), and job objects count, limit and end their processes.
#[test]
fn path_search_suspended_children_and_job_objects() {
    let tmp = fresh_dir("jobs");
    let Some(bin) = build_fixture(&tmp, "glue_jobs_win64", &[]) else {
        return;
    };
    let out = output_within(
        Command::new(&bin)
            .current_dir(&tmp)
            .env("PATH", "/usr/bin:/bin:tools:"),
        120,
    );
    assert_all_checks_passed(&out, "glue_jobs=ok");
    // The fixture joined a kill-on-close job and left a child in it: ending the fixture closed
    // the job's last handle, which ends the child.
    assert_job_child_ended(&out);

    // The same when the program returns from its entry point instead of calling ExitProcess.
    let out = output_within(Command::new(&bin).arg("mode-return").current_dir(&tmp), 60);
    assert!(out.status.success(), "mode-return exit {:?}", out.status);
    assert_job_child_ended(&out);

    // Closing the last handle to its own kill-on-close job ends the program itself.
    let out = output_within(Command::new(&bin).arg("mode-close").current_dir(&tmp), 60);
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(
        stdout.contains("closing") && !stdout.contains("survived") && out.status.code() == Some(0),
        "mode-close: exit {:?}, output {stdout}",
        out.status
    );
    let _ = fs::remove_dir_all(&tmp);
}

/// The child whose pid the job fixture printed (`jobs_self_child=`) ends within two seconds.
fn assert_job_child_ended(out: &Output) {
    let stdout = String::from_utf8_lossy(&out.stdout);
    let pid = stdout
        .lines()
        .find_map(|l| l.strip_prefix("jobs_self_child="))
        .expect("the fixture prints its child's pid")
        .trim()
        .to_string();
    let gone = (0..40).any(|_| {
        let ps = Command::new("ps")
            .args(["-o", "stat=", "-p", &pid])
            .output()
            .unwrap();
        let stat = String::from_utf8_lossy(&ps.stdout);
        let ended = stat.trim().is_empty() || stat.trim().starts_with('Z');
        if !ended {
            std::thread::sleep(std::time::Duration::from_millis(50));
        }
        ended
    });
    assert!(gone, "the kill-on-close job left child {pid} running");
}

/// ninja reads its subprocess pipes through a completion port, and Rust's std makes its pipes
/// with NtCreateNamedPipeFile and NtOpenFile.
#[test]
fn completion_ports_and_nt_pipes_behave_like_windows() {
    let tmp = fresh_dir("iocp");
    let Some(bin) = build_fixture(&tmp, "glue_iocp_win64", &["-lntdll"]) else {
        return;
    };
    let out = Command::new(&bin).current_dir(&tmp).output().unwrap();
    assert_all_checks_passed(&out, "glue_iocp=ok");
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn file_system_calls_follow_windows_rules() {
    let tmp = fresh_dir("files");
    let Some(bin) = build_fixture(&tmp, "glue_files_win64", &[]) else {
        return;
    };
    let work = tmp.join("work");
    fs::create_dir_all(&work).unwrap();
    let out = Command::new(&bin).current_dir(&work).output().unwrap();
    assert_all_checks_passed(&out, "glue_files=ok");
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn system_information_messages_locale_and_resources() {
    let tmp = fresh_dir("sysinfo");
    let Some(bin) = build_fixture(&tmp, "glue_sysinfo_win64", &["-lntdll", "-lversion"]) else {
        return;
    };
    // A FIFO with no writer: GetBinaryType must reject it instead of waiting.
    #[cfg(unix)]
    {
        let status = Command::new("mkfifo")
            .arg(tmp.join("binary_type_fifo"))
            .status()
            .unwrap();
        assert!(status.success(), "mkfifo failed");
    }
    let out = output_within(Command::new(&bin).current_dir(&tmp), 120);
    assert_all_checks_passed(&out, "glue_sysinfo=ok");
    let _ = fs::remove_dir_all(&tmp);
}

/// Inlined MSVC code reads KUSER_SHARED_DATA at 0x7FFE0000 directly (tick count, version,
/// processor features); its fields must agree with the APIs that report the same things.
#[test]
fn kuser_shared_data_matches_the_apis() {
    let tmp = fresh_dir("kuser");
    let Some(bin) = build_fixture(&tmp, "kuser_shared_data", &[]) else {
        return;
    };
    let out = Command::new(&bin).current_dir(&tmp).output().unwrap();
    assert_all_checks_passed(&out, "kuser_shared_data=ok");
    #[cfg(target_os = "linux")]
    {
        // Past 49.7 days of uptime GetTickCount has wrapped and the 64-bit clocks have not.
        let shim = long_uptime_shim(&tmp);
        let out = Command::new(&bin)
            .current_dir(&tmp)
            .env("LD_PRELOAD", &shim)
            .output()
            .unwrap();
        assert_all_checks_passed(&out, "kuser_shared_data=ok");
    }
    let _ = fs::remove_dir_all(&tmp);
}

/// The page's clocks must not race with guest loads: Apple Silicon reorders plain loads that
/// x64 code expects in order, and a KSYSTEM_TIME read could accept a torn time. Builds the
/// translated fixture with ThreadSanitizer and requires a clean run.
#[cfg(target_os = "linux")]
#[test]
fn kuser_shared_data_clock_reads_do_not_race() {
    let tmp = fresh_dir("kuser_tsan");
    if build_fixture(&tmp, "kuser_shared_data", &[]).is_none() || !common::require_tool("clang") {
        return;
    }
    let conv = Command::new(env!("CARGO_BIN_EXE_rosettost"))
        .args(["convert", "--emit-only", "--host-binary"])
        .arg(tmp.join("kuser_shared_data.exe"))
        .arg("-o")
        .arg(tmp.join("emit.app"))
        .output()
        .unwrap();
    assert!(
        conv.status.success(),
        "convert failed: {}",
        String::from_utf8_lossy(&conv.stderr)
    );
    let bin = tmp.join("kuser_tsan");
    let cc = Command::new("clang")
        .args(["-O1", "-w", "-fsanitize=thread", "-frounding-math"])
        .arg(tmp.join("emit.app/Contents/RosettostSource/translated.c"))
        .arg("-o")
        .arg(&bin)
        .args(["-pthread", "-lm", "-ldl"])
        .output()
        .unwrap();
    assert!(
        cc.status.success(),
        "clang -fsanitize=thread failed: {}",
        String::from_utf8_lossy(&cc.stderr)
    );
    // setarch -R: ThreadSanitizer refuses some of the address layouts newer kernels randomize.
    let out = Command::new("setarch")
        .args([std::env::consts::ARCH, "-R"])
        .arg(&bin)
        .current_dir(&tmp)
        .output()
        .unwrap();
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(!stderr.contains("ThreadSanitizer"), "{stderr}");
    assert_all_checks_passed(&out, "kuser_shared_data=ok");
    let _ = fs::remove_dir_all(&tmp);
}

/// Builds an LD_PRELOAD library that adds 50 days to CLOCK_MONOTONIC, the clock behind the
/// translated binary's tick counts on Linux.
#[cfg(target_os = "linux")]
fn long_uptime_shim(dir: &Path) -> PathBuf {
    let src = dir.join("long_uptime.c");
    fs::write(
        &src,
        r#"#define _GNU_SOURCE
#include <dlfcn.h>
#include <time.h>
int clock_gettime(clockid_t id, struct timespec *ts) {
    static int (*real)(clockid_t, struct timespec *);
    if (!real) real = (int (*)(clockid_t, struct timespec *))dlsym(RTLD_NEXT, "clock_gettime");
    int r = real(id, ts);
    if (r == 0 && id == CLOCK_MONOTONIC) ts->tv_sec += 50 * 86400;
    return r;
}
"#,
    )
    .unwrap();
    let lib = dir.join("long_uptime.so");
    let status = Command::new("cc")
        .args(["-shared", "-fPIC", "-O2", "-o"])
        .arg(&lib)
        .arg(&src)
        .arg("-ldl")
        .status()
        .unwrap();
    assert!(status.success(), "failed to build {}", src.display());
    lib
}

#[test]
fn sockets_behave_like_winsock() {
    let tmp = fresh_dir("net");
    let Some(bin) = build_fixture(&tmp, "glue_net_win64", &["-lws2_32", "-liphlpapi"]) else {
        return;
    };
    let mut cmd = Command::new(&bin);
    // Linux answers getsockopt(SO_ACCEPTCONN); macOS fails it with ENOPROTOOPT.
    if cfg!(target_os = "linux") {
        cmd.env("ROSETTOST_TEST_KERNEL_ACCEPTCONN", "1");
    }
    let out = cmd.current_dir(&tmp).output().unwrap();
    assert_all_checks_passed(&out, "glue_net=ok");
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn console_program_helpers_behave_like_windows() {
    let tmp = fresh_dir("console_apps");
    let libs = [
        "-luser32",
        "-lshell32",
        "-lole32",
        "-lnetapi32",
        "-ladvapi32",
    ];
    let Some(bin) = build_fixture(&tmp, "glue_console_apps_win64", &libs) else {
        return;
    };
    let out = Command::new(&bin)
        .current_dir(&tmp)
        .env("ROSETTOST_HEADLESS_GUI", "1")
        .output()
        .unwrap();
    assert_all_checks_passed(&out, "glue_console_apps=ok");
    let _ = fs::remove_dir_all(&tmp);
}

/// Cursor visibility, the window rectangle and WriteConsoleOutput on a real terminal: the fixture
/// runs under `script` on an 80x24 pseudo-terminal.
#[cfg(target_os = "linux")]
#[test]
fn console_cells_and_cursor_on_a_terminal() {
    if Command::new("script")
        .arg("--version")
        .output()
        .map(|o| !o.status.success())
        .unwrap_or(true)
    {
        eprintln!("skipping: util-linux script not installed");
        return;
    }
    let tmp = fresh_dir("console_cells");
    let Some(bin) = build_fixture(&tmp, "glue_console_cells_win64", &[]) else {
        return;
    };
    let out = Command::new("script")
        .arg("-qfec")
        .arg(format!("stty cols 80 rows 24; {}", bin.display()))
        .arg("/dev/null")
        .current_dir(&tmp)
        .output()
        .unwrap();
    let text = String::from_utf8_lossy(&out.stdout);
    assert!(
        !text.contains("FAIL") && text.contains("glue_console_cells=ok"),
        "console cell checks failed:\n{text}"
    );
    // Cursor hidden then shown again, and "Hi" written at row 2, column 3 in bright green with
    // the cursor saved and restored around it.
    for want in [
        "\x1b[?25l",
        "\x1b[?25h",
        "\x1b7\x1b[2;3H\x1b[0;92;40mHi",
        "\x1b[4;79H\x1b[0;37;40mzz\x1b[0m\x1b8",
        // Byte 0xC4 in code page 437 is U+2500.
        "\x1b7\x1b[7;6H\x1b[0;37;40m\u{2500}",
    ] {
        assert!(text.contains(want), "missing {want:?} in {text:?}");
    }
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn raise_fail_fast_exception_ends_the_process_at_once() {
    let tmp = fresh_dir("fail_fast");
    let Some(bin) = build_fixture(&tmp, "glue_fail_fast_win64", &[]) else {
        return;
    };
    let out = Command::new(&bin).current_dir(&tmp).output().unwrap();
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(
        stdout == "before\n" && stderr.contains("0xE0001234"),
        "stdout {stdout:?}, stderr {stderr:?}"
    );
    #[cfg(unix)]
    {
        // The exit status keeps the low byte of the code, as a Unix process can.
        assert_eq!(out.status.code(), Some(0x34), "{:?}", out.status);
    }

    // A call outside the program names the address and the caller, and keeps the native stack
    // that ROSETTOST_TRACE_CRASH asks for.
    let out = Command::new(&bin)
        .arg("badcall")
        .env("ROSETTOST_TRACE_CRASH", "1")
        .current_dir(&tmp)
        .output()
        .unwrap();
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(
        out.status.code() == Some(125)
            && stderr.contains("indirect call target 0x1234 outside guest image")
            && stderr.lines().count() > 2,
        "exit {:?}, stderr {stderr:?}",
        out.status.code()
    );

    // Failing fast gives the terminal back as it was: echo is on again afterwards.
    #[cfg(target_os = "linux")]
    if Command::new("script")
        .arg("--version")
        .output()
        .is_ok_and(|o| o.status.success())
    {
        let out = Command::new("script")
            .arg("-qfec")
            .arg(format!("stty sane; {} tty; stty -a", bin.display()))
            .arg("/dev/null")
            .current_dir(&tmp)
            .output()
            .unwrap();
        let text = String::from_utf8_lossy(&out.stdout);
        assert!(
            text.contains("0xE0001234") && text.contains(" echo ") && text.contains(" icanon"),
            "{text}"
        );
    }
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn idn_conversions_behave_like_normaliz() {
    let tmp = fresh_dir("idn");
    let Some(bin) = build_fixture(&tmp, "glue_idn_win64", &["-lnormaliz"]) else {
        return;
    };
    let out = Command::new(&bin).current_dir(&tmp).output().unwrap();
    assert_all_checks_passed(&out, "glue_idn=ok");
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn ldap_behaves_like_wldap32() {
    // The fixture runs its own LDAP server on 127.0.0.1, so nothing outside the test is needed.
    let tmp = fresh_dir("ldap");
    let Some(bin) = build_fixture(&tmp, "glue_ldap_win64", &["-lwldap32", "-lws2_32"]) else {
        return;
    };
    let out = Command::new(&bin).current_dir(&tmp).output().unwrap();
    assert_all_checks_passed(&out, "glue_ldap=ok");

    // The same program as a 32-bit app: the cdecl calls and the x86 layouts of LDAP,
    // LDAPMessage and berval. -fno-builtin keeps GCC from turning the fixture's string loops
    // into calls to a C library it doesn't link.
    if !common::require_tool("i686-w64-mingw32-gcc") {
        return;
    }
    let exe = tmp.join("glue_ldap_x86.exe");
    let status = Command::new("i686-w64-mingw32-gcc")
        .args(["-O2", "-fno-builtin", "-nostdlib", "-e", "_entry"])
        .arg(repo_root().join("tests/fixtures/glue_ldap_win64.c"))
        .arg("-o")
        .arg(&exe)
        .args(["-lwldap32", "-lws2_32", "-lkernel32"])
        .status()
        .unwrap();
    assert!(status.success(), "failed to compile the x86 LDAP fixture");
    let bin = tmp.join("glue_ldap_x86");
    let conv = Command::new(env!("CARGO_BIN_EXE_rosettost"))
        .args(["convert", "--host-binary"])
        .arg(&exe)
        .arg("-o")
        .arg(&bin)
        .output()
        .unwrap();
    assert!(
        conv.status.success(),
        "convert failed: {}",
        String::from_utf8_lossy(&conv.stderr)
    );
    let out = Command::new(&bin).current_dir(&tmp).output().unwrap();
    assert_all_checks_passed(&out, "glue_ldap=ok");
    let _ = fs::remove_dir_all(&tmp);
}

/// True when the host has a CA bundle for the ROOT certificate store to serve (the same paths
/// the glue reads).
fn host_has_ca_bundle() -> bool {
    if std::env::var_os("SSL_CERT_FILE").is_some_and(|p| Path::new(&p).is_file()) {
        return true;
    }
    let paths: &[&str] = if cfg!(target_os = "macos") {
        &["/etc/ssl/cert.pem"]
    } else {
        &[
            "/etc/ssl/certs/ca-certificates.crt",
            "/etc/pki/tls/certs/ca-bundle.crt",
            "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem",
            "/etc/ssl/ca-bundle.pem",
            "/etc/ssl/cert.pem",
        ]
    };
    paths.iter().any(|p| Path::new(p).is_file())
}

#[test]
fn security_tokens_descriptors_and_hashes() {
    let tmp = fresh_dir("security");
    let libs = [
        "-ladvapi32",
        "-lbcrypt",
        "-luserenv",
        "-ldbghelp",
        "-lsecur32",
        "-lcrypt32",
        "-lmpr",
    ];
    let Some(bin) = build_fixture(&tmp, "glue_security_win64", &libs) else {
        return;
    };
    let mut cmd = Command::new(&bin);
    cmd.current_dir(&tmp);
    if !host_has_ca_bundle() {
        eprintln!("no CA bundle on this host: skipping the ROOT certificate store content checks");
        cmd.env("ROSETTOST_NO_CA_BUNDLE", "1");
    }
    let out = cmd.output().unwrap();
    assert_all_checks_passed(&out, "glue_security=ok");
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn serial_port_calls_on_a_terminal() {
    // `script` gives the fixture a pseudo-terminal, which takes termios like a serial device
    // does. util-linux takes the command after -c and the log file last; BSD `script` on macOS
    // takes the log file first and the command after it.
    if !common::require_tool("script") {
        return;
    }
    let tmp = fresh_dir("comm");
    let Some(bin) = build_fixture(&tmp, "glue_comm_win64", &[]) else {
        return;
    };
    let mut cmd = Command::new("script");
    if cfg!(target_os = "macos") {
        cmd.arg("-q").arg("/dev/null").arg(&bin);
    } else {
        cmd.arg("-qfec").arg(&bin).arg("/dev/null");
    }
    let out = cmd
        .current_dir(&tmp)
        .stdin(std::process::Stdio::null())
        .output()
        .unwrap();
    assert_all_checks_passed(&out, "glue_comm=ok");
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn registry_enumeration_and_trees() {
    let tmp = fresh_dir("registry2");
    let Some(bin) = build_fixture(&tmp, "glue_registry2_win64", &["-ladvapi32"]) else {
        return;
    };
    // The Linux store lives in ROSETTOST_REG_DIR. HOME points at the temp dir as well, so nothing
    // reaches the real home folder and %HOME% expands to a known path.
    let out = Command::new(&bin)
        .current_dir(&tmp)
        .env("HOME", &tmp)
        .env("ROSETTOST_REG_DIR", tmp.join("reg_store"))
        .output()
        .unwrap();
    assert_all_checks_passed(&out, "glue_registry2=ok");
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn shlwapi_paths_and_strings() {
    let tmp = fresh_dir("shlwapi");
    if !common::require_tool("x86_64-w64-mingw32-dlltool") {
        return;
    }
    // StrCmpICA, as Notepad3 imports it: by ordinal.
    let implib = tmp.join("libshlwapi_ord.a");
    let status = Command::new("x86_64-w64-mingw32-dlltool")
        .arg("-d")
        .arg(repo_root().join("tests/fixtures/glue_shlwapi_ordinals.def"))
        .arg("-l")
        .arg(&implib)
        .status()
        .unwrap();
    assert!(status.success(), "dlltool failed");
    let implib = implib.to_string_lossy().into_owned();
    let libs = [implib.as_str(), "-lshlwapi", "-lpathcch", "-lole32"];
    let Some(bin) = build_fixture(&tmp, "glue_shlwapi_win64", &libs) else {
        return;
    };
    let work = tmp.join("work");
    fs::create_dir_all(&work).unwrap();
    let out = Command::new(&bin).current_dir(&work).output().unwrap();
    assert_all_checks_passed(&out, "glue_shlwapi=ok");
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn ole_bstrs_variants_com_loader_shell_and_char_case() {
    if !common::require_tool("x86_64-w64-mingw32-dlltool") {
        return;
    }
    let tmp = fresh_dir("ole");
    // MinGW's liboleaut32.a imports by name, while MSVC apps import oleaut32 by ordinal, so the
    // fixture links an import library whose entries are ordinals only.
    let implib = tmp.join("liboleaut32_ord.a");
    let status = Command::new("x86_64-w64-mingw32-dlltool")
        .arg("-d")
        .arg(repo_root().join("tests/fixtures/glue_ole_oleaut32.def"))
        .arg("-l")
        .arg(&implib)
        .status()
        .unwrap();
    assert!(status.success(), "dlltool failed");
    let implib = implib.to_string_lossy().into_owned();
    let libs = [implib.as_str(), "-lole32", "-lshell32", "-luser32"];
    let Some(bin) = build_fixture(&tmp, "glue_ole_win64", &libs) else {
        return;
    };
    let dump = Command::new("x86_64-w64-mingw32-objdump")
        .arg("-p")
        .arg(tmp.join("glue_ole_win64.exe"))
        .output()
        .unwrap();
    let dump = String::from_utf8_lossy(&dump.stdout);
    let oleaut = dump
        .split("DLL Name: ")
        .find(|s| s.starts_with("OLEAUT32.dll"))
        .expect("the fixture imports OLEAUT32.dll");
    assert!(
        !oleaut.contains("SysAllocString"),
        "oleaut32 must be imported by ordinal:\n{oleaut}"
    );
    let work = tmp.join("work");
    fs::create_dir_all(&work).unwrap();
    let out = Command::new(&bin).current_dir(&work).output().unwrap();
    assert_all_checks_passed(&out, "glue_ole=ok");
    let _ = fs::remove_dir_all(&tmp);
}

/// Builds an import library for `tests/fixtures/<def>` in `dir` and returns its path.
fn import_lib_from_def(dir: &Path, def: &str, name: &str) -> Option<String> {
    if !common::require_tool("x86_64-w64-mingw32-dlltool") {
        return None;
    }
    let implib = dir.join(name);
    let status = Command::new("x86_64-w64-mingw32-dlltool")
        .arg("-d")
        .arg(repo_root().join("tests/fixtures").join(def))
        .arg("-l")
        .arg(&implib)
        .status()
        .unwrap();
    assert!(status.success(), "dlltool failed for {def}");
    Some(implib.to_string_lossy().into_owned())
}

/// vcomp140.dll, the MSVC OpenMP runtime: teams, worksharing loops, barriers, single,
/// reductions, critical sections and locks, with a team of four from OMP_NUM_THREADS.
#[test]
fn openmp_runtime_runs_teams_of_guest_threads() {
    let tmp = fresh_dir("vcomp");
    let Some(implib) = import_lib_from_def(&tmp, "glue_vcomp.def", "libvcomp140.a") else {
        return;
    };
    let Some(bin) = build_fixture(&tmp, "glue_vcomp_win64", &[implib.as_str()]) else {
        return;
    };
    let out = output_within(
        Command::new(&bin)
            .current_dir(&tmp)
            .env("OMP_NUM_THREADS", "4"),
        120,
    );
    assert_all_checks_passed(&out, "glue_vcomp=ok");
    let _ = fs::remove_dir_all(&tmp);
}

/// bcrypt AES keys and PBKDF2 against published vectors, the asymmetric calls' failures, and
/// crypt32's CryptDecodeObjectEx and PFX checks.
#[test]
fn bcrypt_keys_pbkdf2_and_crypt32_decoding() {
    let tmp = fresh_dir("bcrypt_keys");
    let Some(bin) = build_fixture(&tmp, "glue_bcrypt_keys_win64", &["-lbcrypt", "-lcrypt32"])
    else {
        return;
    };
    let out = output_within(Command::new(&bin).current_dir(&tmp), 120);
    assert_all_checks_passed(&out, "glue_bcrypt_keys=ok");
    let _ = fs::remove_dir_all(&tmp);
}

/// Adapters, unicast addresses, best routes and DNS over the host's network configuration, the
/// processor topology, the legacy thread pool, the event log and the other ImageMagick and
/// aria2 extras.
#[test]
fn adapters_topology_thread_pool_and_extras() {
    let tmp = fresh_dir("winmisc");
    let libs = ["-liphlpapi", "-ldnsapi", "-lws2_32", "-ladvapi32"];
    let Some(bin) = build_fixture(&tmp, "glue_winmisc_win64", &libs) else {
        return;
    };
    let work = tmp.join("work");
    fs::create_dir_all(&work).unwrap();
    let out = output_within(Command::new(&bin).current_dir(&work), 120);
    assert_all_checks_passed(&out, "glue_winmisc=ok");
    let _ = fs::remove_dir_all(&tmp);
}
