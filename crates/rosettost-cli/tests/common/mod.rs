use std::process::Command;

/// Returns true when `tool` can be run. A missing tool fails the test, so a machine without
/// mingw-w64 can't report the end-to-end suite as passed. Set
/// `ROSETTOST_ALLOW_MISSING_TOOLCHAIN=1` to skip those tests on purpose instead.
pub fn require_tool(tool: &str) -> bool {
    if Command::new(tool).arg("--version").output().is_ok() {
        return true;
    }
    if std::env::var("ROSETTOST_ALLOW_MISSING_TOOLCHAIN").as_deref() == Ok("1") {
        eprintln!("SKIPPED: {tool} not found and ROSETTOST_ALLOW_MISSING_TOOLCHAIN=1 is set");
        return false;
    }
    panic!(
        "{tool} not found on PATH. Install mingw-w64 (apt install mingw-w64 or brew install mingw-w64), \
         or set ROSETTOST_ALLOW_MISSING_TOOLCHAIN=1 to skip the tests that need it."
    );
}
