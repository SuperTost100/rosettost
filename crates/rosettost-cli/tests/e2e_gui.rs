//! End-to-end tests for the Win32 GUI glue. Each test cross-compiles a `tests/fixtures/gui_*.c`
//! fixture (and its `.rc` resource script) with MinGW, translates it to a host binary and runs
//! it headless. Fixtures print `ok <check>` or `FAIL <check>` per check.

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
    let dir = std::env::temp_dir().join(format!("rosettost_gui_{name}_{}", std::process::id()));
    let _ = fs::remove_dir_all(&dir);
    fs::create_dir_all(&dir).unwrap();
    dir
}

/// Compiles `tests/fixtures/<fixture>.c` with its resources as a GUI program and translates it
/// to a host binary in `dir`. Returns `None` when MinGW is missing and
/// ROSETTOST_ALLOW_MISSING_TOOLCHAIN=1 allows skipping.
fn build_fixture(dir: &Path, fixture: &str, libs: &[&str]) -> Option<PathBuf> {
    build_fixture_for("x86_64", dir, fixture, libs)
}

/// build_fixture for a MinGW target: "x86_64" (Win64) or "i686" (32-bit x86).
fn build_fixture_for(arch: &str, dir: &Path, fixture: &str, libs: &[&str]) -> Option<PathBuf> {
    let gcc = format!("{arch}-w64-mingw32-gcc");
    let windres = format!("{arch}-w64-mingw32-windres");
    if !common::require_tool(&gcc) || !common::require_tool(&windres) {
        return None;
    }
    // 32-bit C symbols carry a leading underscore.
    let entry = if arch == "i686" { "_entry" } else { "entry" };
    let exe = dir.join(format!("{fixture}.exe"));
    let src = repo_root().join(format!("tests/fixtures/{fixture}.c"));
    let rc = repo_root().join(format!("tests/fixtures/{fixture}.rc"));
    let mut objects = Vec::new();
    if rc.exists() {
        let res = dir.join(format!("{fixture}_res.o"));
        let status = Command::new(&windres)
            .arg(&rc)
            .args(["-O", "coff", "-o"])
            .arg(&res)
            .status()
            .unwrap();
        assert!(status.success(), "failed to compile {}", rc.display());
        objects.push(res);
    }
    let status = Command::new(&gcc)
        .args(["-O2", "-nostdlib", "-mwindows", "-e", entry])
        .arg(&src)
        .args(&objects)
        .arg("-o")
        .arg(&exe)
        .args(libs)
        .args(["-luser32", "-lgdi32", "-lkernel32"])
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

fn set_writable(dir: &Path, writable: bool) {
    use std::os::unix::fs::PermissionsExt;
    fs::set_permissions(
        dir,
        fs::Permissions::from_mode(if writable { 0o755 } else { 0o555 }),
    )
    .unwrap();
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

fn run_headless(bin: &Path) -> Output {
    common::output_within(Command::new(bin).env("ROSETTOST_HEADLESS_GUI", "1"), 120)
}

#[test]
fn message_queues_between_threads_behave_like_win32() {
    let tmp = fresh_dir("queue");
    let Some(bin) = build_fixture(&tmp, "gui_queue_win64", &[]) else {
        return;
    };
    assert_all_checks_passed(&run_headless(&bin), "gui_queue=ok");
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn windows_dialogs_text_and_pixels_behave_like_win32() {
    let tmp = fresh_dir("core");
    let Some(bin) = build_fixture(
        &tmp,
        "gui_core_win64",
        &["-lws2_32", "-lshell32", "-lole32", "-lcomctl32"],
    ) else {
        return;
    };
    assert_all_checks_passed(&run_headless(&bin), "gui_core=ok");
    let _ = fs::remove_dir_all(&tmp);
}

/// The same checks through the x86 adapters: 32-bit arguments, structures and messages.
#[test]
fn x86_windows_dialogs_text_and_pixels_behave_like_win32() {
    let tmp = fresh_dir("core_x86");
    // i686 GCC turns a byte loop into a strlen call, which msvcrt provides.
    let Some(bin) = build_fixture_for(
        "i686",
        &tmp,
        "gui_core_win64",
        &["-lws2_32", "-lshell32", "-lole32", "-lcomctl32", "-lmsvcrt"],
    ) else {
        return;
    };
    assert_all_checks_passed(&run_headless(&bin), "gui_core=ok");
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn mdi_frames_clients_and_children_behave_like_win32() {
    let tmp = fresh_dir("mdi");
    let Some(bin) = build_fixture(&tmp, "gui_mdi_win64", &[]) else {
        return;
    };
    assert_all_checks_passed(&run_headless(&bin), "gui_mdi=ok");
    let _ = fs::remove_dir_all(&tmp);
}

/// The same MDI checks through the x86 adapters: MDICREATESTRUCT, CLIENTCREATESTRUCT and
/// WM_MDIGETACTIVE's flag in their 32-bit layouts.
#[test]
fn x86_mdi_frames_clients_and_children_behave_like_win32() {
    let tmp = fresh_dir("mdi_x86");
    let Some(bin) = build_fixture_for("i686", &tmp, "gui_mdi_win64", &["-lmsvcrt"]) else {
        return;
    };
    assert_all_checks_passed(&run_headless(&bin), "gui_mdi=ok");
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn gdiplus_draws_measures_and_codes_like_win32() {
    let tmp = fresh_dir("gdiplus");
    let Some(bin) = build_fixture(&tmp, "gui_gdiplus_win64", &["-lgdiplus"]) else {
        return;
    };
    let mut run = Command::new(&bin);
    if !cfg!(target_os = "macos") {
        // GDI+ draws with CoreGraphics and decodes with ImageIO.
        run.env("ROSETTOST_TEST_NO_DRAWING", "1");
    }
    let out = run
        .current_dir(&tmp)
        .env("ROSETTOST_HEADLESS_GUI", "1")
        .output()
        .unwrap();
    assert_all_checks_passed(&out, "gui_gdiplus=ok");
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn shell_ole_and_user32_extras_behave_like_win32() {
    let tmp = fresh_dir("shell_ole");
    let Some(bin) = build_fixture(
        &tmp,
        "gui_shell_ole_win64",
        &[
            "-lcomctl32",
            "-lole32",
            "-lshell32",
            "-lshlwapi",
            "-lwininet",
            "-lsensapi",
            "-lwintrust",
        ],
    ) else {
        return;
    };
    let work = tmp.join("work");
    let trash = tmp.join("trash");
    // The fixture's own home, so the Desktop path it checks doesn't depend on the runner's.
    let home = tmp.join("home");
    fs::create_dir_all(&work).unwrap();
    fs::create_dir_all(&trash).unwrap();
    fs::create_dir_all(&home).unwrap();
    // A folder the fixture can't change, for a move that has to fail.
    let ro = work.join("ops").join("ro");
    fs::create_dir_all(&ro).unwrap();
    fs::write(ro.join("f.txt"), "f").unwrap();
    set_writable(&ro, false);
    let mut run = Command::new(&bin);
    if !cfg!(target_os = "macos") {
        run.env("ROSETTOST_TEST_NO_ASSOC", "1");
    }
    let out = common::output_within(
        run.current_dir(&work)
            .env("ROSETTOST_HEADLESS_GUI", "1")
            .env("ROSETTOST_TEST_TRASH_DIR", &trash)
            .env("HOME", &home),
        120,
    );
    set_writable(&ro, true);
    assert_all_checks_passed(&out, "gui_shell_ole=ok");
    let _ = fs::remove_dir_all(&tmp);
}
