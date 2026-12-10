use std::process::{Command, Output};

/// Returns true when `tool` can be run. A missing tool fails the test, so a machine without
/// the cross toolchain can't report the end-to-end suite as passed. Set
/// `ROSETTOST_ALLOW_MISSING_TOOLCHAIN=1` to skip those tests on purpose instead.
pub fn require_tool(tool: &str) -> bool {
    if Command::new(tool).arg("--version").output().is_ok() {
        return true;
    }
    tool_missing(tool);
    false
}

/// Fails the test because `tool` is missing or unusable, or returns when
/// `ROSETTOST_ALLOW_MISSING_TOOLCHAIN=1` asks to skip.
pub fn tool_missing(tool: &str) {
    if std::env::var("ROSETTOST_ALLOW_MISSING_TOOLCHAIN").as_deref() == Ok("1") {
        eprintln!(
            "SKIPPED: {tool} is missing or does not run, and ROSETTOST_ALLOW_MISSING_TOOLCHAIN=1 is set"
        );
        return;
    }
    panic!(
        "{tool} is missing or does not run. Install it (CI installs clang, mingw-w64 and lld), \
         or set ROSETTOST_ALLOW_MISSING_TOOLCHAIN=1 to skip the tests that need it."
    );
}

/// Whether the MinGW C++ `compiler` throws exceptions with setjmp/longjmp (SJLJ) instead of
/// DWARF-2 or SEH unwind tables. Homebrew's i686 MinGW is built for SJLJ; Ubuntu's uses DWARF-2.
#[allow(dead_code)]
pub fn mingw_uses_sjlj_exceptions(compiler: &str) -> bool {
    let Ok(out) = Command::new(compiler)
        .args(["-dM", "-E", "-x", "c++", "-"])
        .stdin(std::process::Stdio::null())
        .output()
    else {
        return false;
    };
    String::from_utf8_lossy(&out.stdout).contains("__USING_SJLJ_EXCEPTIONS__")
}

/// Extra flags that make the MinGW `compiler` (gcc or g++) link a fixture against msvcrt.dll.
/// Ubuntu's MinGW defaults to msvcrt.dll and needs none; Homebrew's defaults to the UCRT, so
/// it gets the msvcrt headers and import library instead.
#[allow(dead_code)]
pub fn mingw_msvcrt_flags(compiler: &str) -> Vec<&'static str> {
    use std::io::Write as _;
    let Ok(mut child) = Command::new(compiler)
        .args(["-E", "-x", "c", "-"])
        .stdin(std::process::Stdio::piped())
        .stdout(std::process::Stdio::piped())
        .stderr(std::process::Stdio::null())
        .spawn()
    else {
        return Vec::new();
    };
    let _ =
        child.stdin.take().unwrap().write_all(
            b"#include <_mingw.h>\n#ifdef _UCRT\nrosettost_default_crt_is_ucrt\n#endif\n",
        );
    let out = child.wait_with_output().unwrap();
    if String::from_utf8_lossy(&out.stdout).contains("rosettost_default_crt_is_ucrt") {
        vec!["-mcrtdll=msvcrt-os", "-D__MSVCRT_VERSION__=0x700"]
    } else {
        Vec::new()
    }
}

/// Runs `cmd` and returns its output, killing it if it runs longer than `secs` seconds, so a
/// fixture that hangs fails its test instead of stalling the run.
#[allow(dead_code)]
pub fn output_within(cmd: &mut Command, secs: u64) -> Output {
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
