use std::process::Command;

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
