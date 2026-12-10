mod common;

use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;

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

/// Compiles a Win64 fixture. Returns false only when mingw is missing and
/// `ROSETTOST_ALLOW_MISSING_TOOLCHAIN=1` allows skipping; otherwise a missing toolchain panics.
fn compile_win64_fixture(src: &Path, out_exe: &Path, extra_flags: &[&str]) -> bool {
    if !common::require_tool("x86_64-w64-mingw32-gcc") {
        return false;
    }
    let status = Command::new("x86_64-w64-mingw32-gcc")
        .arg("-O2")
        .arg("-nostdlib")
        .arg("-e")
        .arg("entry")
        .arg(src)
        .arg("-o")
        .arg(out_exe)
        .args(extra_flags)
        .arg("-lkernel32")
        .status()
        .expect("running x86_64-w64-mingw32-gcc");
    assert!(
        status.success(),
        "failed to compile Win64 fixture {}",
        src.display()
    );
    true
}

#[test]
fn end_to_end_hello_win64_executes_natively() {
    let tmp = std::env::temp_dir().join(format!("rosettost_e2e_hello_{}", std::process::id()));
    let _ = fs::remove_dir_all(&tmp);
    fs::create_dir_all(&tmp).unwrap();

    let exe = tmp.join("hello_win64.exe");
    let src = repo_root().join("tests/fixtures/hello_win64.c");
    if !compile_win64_fixture(&src, &exe, &[]) {
        return;
    }

    // 1. Inspect reports READY and no GUI glue.
    let inspect = Command::new(rosettost_bin())
        .args(["inspect", "--json"])
        .arg(&exe)
        .output()
        .unwrap();
    assert!(inspect.status.success(), "{:?}", inspect);
    let report: serde_json::Value = serde_json::from_slice(&inspect.stdout).unwrap();
    assert_eq!(report["architecture"], "x64");
    assert_eq!(report["unsupported_imports"].as_array().unwrap().len(), 0);
    assert_eq!(report["unsupported_instructions"]["total_sites"], 0);
    assert_eq!(report["status"], "READY");

    // 2. Emit-only generates .app bundle skeleton with Info.plist and no unused GUI glue.
    let app_bundle = tmp.join("HelloWin64.app");
    let emit = Command::new(rosettost_bin())
        .args(["convert", "--emit-only"])
        .arg(&exe)
        .arg("-o")
        .arg(&app_bundle)
        .output()
        .unwrap();
    assert!(
        emit.status.success(),
        "emit-only failed: {}",
        String::from_utf8_lossy(&emit.stderr)
    );
    assert!(app_bundle.join("Contents/Info.plist").exists());
    let gen_c =
        fs::read_to_string(app_bundle.join("Contents/RosettostSource/translated.c")).unwrap();
    assert!(
        !gen_c.contains("rt_win_message_box_a"),
        "console binary should not include unused GUI glue"
    );

    // 3. Compile host-native translated executable and run it.
    let native_bin = tmp.join("hello_translated");
    let conv = Command::new(rosettost_bin())
        .args(["convert", "--host-binary"])
        .arg(&exe)
        .arg("-o")
        .arg(&native_bin)
        .output()
        .unwrap();
    assert!(
        conv.status.success(),
        "convert --host-binary failed: {}",
        String::from_utf8_lossy(&conv.stderr)
    );

    let run = Command::new(&native_bin).output().unwrap();
    assert!(
        run.status.success(),
        "translated binary exited with {:?}: stderr={}",
        run.status.code(),
        String::from_utf8_lossy(&run.stderr)
    );
    let stdout = String::from_utf8_lossy(&run.stdout);
    assert!(
        stdout.contains("Hello from Windows x64 via Rosettost!"),
        "stdout={stdout}"
    );
    assert!(stdout.contains("fib(10)=55"), "stdout={stdout}");
    assert!(stdout.contains("timer=ok"), "stdout={stdout}");
    assert!(stdout.contains("pid=ok"), "stdout={stdout}");

    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn end_to_end_file_heap_and_indirect_calls() {
    let tmp = std::env::temp_dir().join(format!("rosettost_e2e_file_{}", std::process::id()));
    let _ = fs::remove_dir_all(&tmp);
    fs::create_dir_all(&tmp).unwrap();

    let exe = tmp.join("file_heap_win64.exe");
    let src = repo_root().join("tests/fixtures/file_heap_win64.c");
    if !compile_win64_fixture(&src, &exe, &[]) {
        return;
    }

    let native_bin = tmp.join("file_heap_translated");
    let conv = Command::new(rosettost_bin())
        .args(["convert", "--host-binary"])
        .arg(&exe)
        .arg("-o")
        .arg(&native_bin)
        .output()
        .unwrap();
    assert!(
        conv.status.success(),
        "convert failed: {}",
        String::from_utf8_lossy(&conv.stderr)
    );

    // A relative path lands in the host working directory.
    let test_file = tmp.join("roundtrip.txt");
    let run = Command::new(&native_bin)
        .env("ROSETTOST_TEST_FILE", "roundtrip.txt")
        .current_dir(&tmp)
        .output()
        .unwrap();
    assert!(
        run.status.success(),
        "translated binary exited {:?}: stdout={} stderr={}",
        run.status.code(),
        String::from_utf8_lossy(&run.stdout),
        String::from_utf8_lossy(&run.stderr)
    );
    let stdout = String::from_utf8_lossy(&run.stdout);
    assert!(stdout.contains("file_heap_indirect=ok"), "stdout={stdout}");
    assert!(
        !test_file.exists(),
        "DeleteFileA should have removed the temp file"
    );

    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn end_to_end_msgbox_win64_gui_lowering() {
    let tmp = std::env::temp_dir().join(format!("rosettost_e2e_gui_{}", std::process::id()));
    let _ = fs::remove_dir_all(&tmp);
    fs::create_dir_all(&tmp).unwrap();

    let exe = tmp.join("msgbox_win64.exe");
    let src = repo_root().join("tests/fixtures/msgbox_win64.c");
    if !compile_win64_fixture(&src, &exe, &["-mwindows", "-luser32"]) {
        return;
    }

    let native_bin = tmp.join("msgbox_translated");
    let conv = Command::new(rosettost_bin())
        .args(["convert", "--host-binary"])
        .arg(&exe)
        .arg("-o")
        .arg(&native_bin)
        .output()
        .unwrap();
    assert!(
        conv.status.success(),
        "convert failed: {}",
        String::from_utf8_lossy(&conv.stderr)
    );

    let run = Command::new(&native_bin)
        .env("ROSETTOST_HEADLESS_MSGBOX", "1")
        .output()
        .unwrap();
    assert!(
        run.status.success(),
        "msgbox binary exited {:?}: stderr={}",
        run.status.code(),
        String::from_utf8_lossy(&run.stderr)
    );
    let stdout = String::from_utf8_lossy(&run.stdout);
    assert!(
        stdout.contains("[MessageBox] Rosettost GUI: Hello native macOS from Windows x64!"),
        "stdout={stdout}"
    );

    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn unsupported_import_blocks_by_default_and_works_with_allow_stubs() {
    let tmp = std::env::temp_dir().join(format!("rosettost_e2e_stub_{}", std::process::id()));
    let _ = fs::remove_dir_all(&tmp);
    fs::create_dir_all(&tmp).unwrap();

    let exe = tmp.join("unsupported_win64.exe");
    let src = repo_root().join("tests/fixtures/unsupported_import_win64.c");
    if !compile_win64_fixture(&src, &exe, &[]) {
        return;
    }

    // Default conversion must refuse unsupported imports clearly.
    let native_bin = tmp.join("stubbed_bin");
    let blocked = Command::new(rosettost_bin())
        .args(["convert", "--host-binary"])
        .arg(&exe)
        .arg("-o")
        .arg(&native_bin)
        .output()
        .unwrap();
    assert!(
        !blocked.status.success(),
        "expected failure without --allow-stubs"
    );

    // With --allow-stubs it builds, logs the stub to stderr, and runs to completion.
    let allowed = Command::new(rosettost_bin())
        .args(["convert", "--host-binary", "--allow-stubs"])
        .arg(&exe)
        .arg("-o")
        .arg(&native_bin)
        .output()
        .unwrap();
    assert!(
        allowed.status.success(),
        "allow-stubs failed: {}",
        String::from_utf8_lossy(&allowed.stderr)
    );

    let run = Command::new(&native_bin).output().unwrap();
    assert!(run.status.success());
    assert!(String::from_utf8_lossy(&run.stdout).contains("after_stub=ok"));
    assert!(String::from_utf8_lossy(&run.stderr).contains("SetSystemPowerState"));

    let _ = fs::remove_dir_all(&tmp);
}

/// `convert --emit-only` stages the lifted C next to the output, so a temporary folder that is
/// small, full or missing doesn't matter, and nothing of it is left in the output folder.
#[test]
fn emit_only_stages_the_lifted_code_on_the_output_filesystem() {
    let tmp = std::env::temp_dir().join(format!("rosettost_e2e_stage_{}", std::process::id()));
    let _ = fs::remove_dir_all(&tmp);
    fs::create_dir_all(&tmp).unwrap();
    let exe = tmp.join("hello_win64.exe");
    let src = repo_root().join("tests/fixtures/hello_win64.c");
    if !compile_win64_fixture(&src, &exe, &[]) {
        return;
    }

    let app = tmp.join("Hello.app");
    let emit = Command::new(rosettost_bin())
        .args(["convert", "--emit-only"])
        .arg(&exe)
        .arg("-o")
        .arg(&app)
        .env("TMPDIR", tmp.join("missing"))
        .output()
        .unwrap();
    assert!(
        emit.status.success(),
        "emit-only failed without a temporary folder: {}",
        String::from_utf8_lossy(&emit.stderr)
    );
    let c = fs::read_to_string(app.join("Contents/RosettostSource/translated.c")).unwrap();
    assert!(c.contains("void fn_"), "no lifted functions in the C");
    let mut left: Vec<String> = fs::read_dir(&tmp)
        .unwrap()
        .map(|e| e.unwrap().file_name().to_string_lossy().into_owned())
        .collect();
    left.sort();
    assert_eq!(left, ["Hello.app", "hello_win64.exe"]);
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn review_regression_suite_and_xml_plist_escaping() {
    let tmp = std::env::temp_dir().join(format!("rosettost_e2e_reg_{}", std::process::id()));
    let _ = fs::remove_dir_all(&tmp);
    fs::create_dir_all(&tmp).unwrap();

    // Test XML escaping in Info.plist with '&' in filename.
    let xml_exe = tmp.join("Sales & Finance.exe");
    let hello_src = repo_root().join("tests/fixtures/hello_win64.c");
    if !compile_win64_fixture(&hello_src, &xml_exe, &[]) {
        return;
    }
    let xml_app = tmp.join("Sales & Finance.app");
    let emit = Command::new(rosettost_bin())
        .args(["convert", "--emit-only"])
        .arg(&xml_exe)
        .arg("-o")
        .arg(&xml_app)
        .output()
        .unwrap();
    assert!(emit.status.success());
    let plist = fs::read_to_string(xml_app.join("Contents/Info.plist")).unwrap();
    assert!(
        plist.contains("<string>Sales &amp; Finance</string>"),
        "plist not XML-escaped: {plist}"
    );

    // Run runtime regression fixture (TerminateProcess, imul overflow, file sharing, Win32 errno, VirtualFree).
    let reg_exe = tmp.join("review_regressions_win64.exe");
    let reg_src = repo_root().join("tests/fixtures/review_regressions_win64.c");
    assert!(compile_win64_fixture(&reg_src, &reg_exe, &[]));

    let native_bin = tmp.join("review_regressions");
    let conv = Command::new(rosettost_bin())
        .args(["convert", "--host-binary"])
        .arg(&reg_exe)
        .arg("-o")
        .arg(&native_bin)
        .output()
        .unwrap();
    assert!(
        conv.status.success(),
        "convert failed: {}",
        String::from_utf8_lossy(&conv.stderr)
    );

    let run = Command::new(&native_bin)
        .env("ROSETTOST_SHARE_FILE", "share_test.txt")
        .current_dir(&tmp)
        .output()
        .unwrap();
    assert!(
        run.status.success(),
        "regression fixture exited {:?}: stderr={}",
        run.status.code(),
        String::from_utf8_lossy(&run.stderr)
    );
    assert!(String::from_utf8_lossy(&run.stdout).contains("review_regressions=ok"));

    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn end_to_end_switch_jump_table_win64() {
    let tmp = std::env::temp_dir().join(format!("rosettost_e2e_switch_{}", std::process::id()));
    let _ = fs::remove_dir_all(&tmp);
    fs::create_dir_all(&tmp).unwrap();

    let exe = tmp.join("switch_table_win64.exe");
    let src = repo_root().join("tests/fixtures/switch_table_win64.c");
    if !compile_win64_fixture(&src, &exe, &[]) {
        return;
    }

    let native_bin = tmp.join("switch_table_native");
    let conv = Command::new(rosettost_bin())
        .args(["convert", "--host-binary"])
        .arg(&exe)
        .arg("-o")
        .arg(&native_bin)
        .output()
        .unwrap();
    assert!(
        conv.status.success(),
        "convert failed: {}",
        String::from_utf8_lossy(&conv.stderr)
    );

    let run = Command::new(&native_bin).output().unwrap();
    assert!(
        run.status.success(),
        "switch_table binary exited {:?}: stderr={}",
        run.status.code(),
        String::from_utf8_lossy(&run.stderr)
    );
    assert!(String::from_utf8_lossy(&run.stdout).contains("switch_table=321"));

    let _ = fs::remove_dir_all(&tmp);
}

/// GCC points switch cases at the function's `.cold` partition, outside its .pdata range. The
/// jump table must still be read in full: the cases after such an entry are real.
#[test]
fn end_to_end_switch_cases_in_a_cold_partition() {
    let tmp =
        std::env::temp_dir().join(format!("rosettost_e2e_switch_cold_{}", std::process::id()));
    let _ = fs::remove_dir_all(&tmp);
    fs::create_dir_all(&tmp).unwrap();

    let exe = tmp.join("switch_cold_win64.exe");
    let src = repo_root().join("tests/fixtures/switch_cold_win64.c");
    if !compile_win64_fixture(&src, &exe, &[]) {
        return;
    }
    let native_bin = tmp.join("switch_cold_native");
    let conv = Command::new(rosettost_bin())
        .args(["convert", "--host-binary"])
        .arg(&exe)
        .arg("-o")
        .arg(&native_bin)
        .output()
        .unwrap();
    assert!(
        conv.status.success(),
        "convert failed: {}",
        String::from_utf8_lossy(&conv.stderr)
    );
    let run = Command::new(&native_bin).output().unwrap();
    assert!(
        run.status.success() && String::from_utf8_lossy(&run.stdout).contains("switch_cold=321"),
        "switch_cold binary exited {:?}: stdout={} stderr={}",
        run.status.code(),
        String::from_utf8_lossy(&run.stdout),
        String::from_utf8_lossy(&run.stderr)
    );
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn end_to_end_threads_lock_atomic_and_wait_timeout() {
    let tmp = std::env::temp_dir().join(format!("rosettost_e2e_threads_{}", std::process::id()));
    let _ = fs::remove_dir_all(&tmp);
    fs::create_dir_all(&tmp).unwrap();

    let exe = tmp.join("threads_atomic_win64.exe");
    let src = repo_root().join("tests/fixtures/threads_atomic_win64.c");
    if !compile_win64_fixture(&src, &exe, &[]) {
        return;
    }

    let native_bin = tmp.join("threads_atomic_native");
    let conv = Command::new(rosettost_bin())
        .args(["convert", "--host-binary"])
        .arg(&exe)
        .arg("-o")
        .arg(&native_bin)
        .output()
        .unwrap();
    assert!(
        conv.status.success(),
        "convert failed: {}",
        String::from_utf8_lossy(&conv.stderr)
    );

    let run = Command::new(&native_bin).output().unwrap();
    assert!(
        run.status.success(),
        "threads binary exited {:?}: stderr={}",
        run.status.code(),
        String::from_utf8_lossy(&run.stderr)
    );
    assert!(String::from_utf8_lossy(&run.stdout).contains("threads_atomic=100000"));

    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn end_to_end_multidll_and_rosettost_run() {
    let tmp = std::env::temp_dir().join(format!("rosettost_e2e_multidll_{}", std::process::id()));
    let _ = fs::remove_dir_all(&tmp);
    fs::create_dir_all(&tmp).unwrap();

    if !common::require_tool("x86_64-w64-mingw32-gcc") {
        return;
    }

    let dll_src = repo_root().join("tests/fixtures/math_helper_dll_win64.c");
    let app_src = repo_root().join("tests/fixtures/multidll_app_win64.c");
    let dll_path = tmp.join("math_helper.dll");
    let implib_path = tmp.join("libmath_helper.a");
    let exe_path = tmp.join("multidll_app.exe");

    let dll_build = Command::new("x86_64-w64-mingw32-gcc")
        .args(["-O2", "-shared", "-nostdlib", "-e", "DllMain"])
        .arg(format!("-Wl,--out-implib,{}", implib_path.display()))
        .arg(&dll_src)
        .args(["-lkernel32", "-o"])
        .arg(&dll_path)
        .output()
        .unwrap();
    assert!(
        dll_build.status.success(),
        "mingw DLL build failed: {}",
        String::from_utf8_lossy(&dll_build.stderr)
    );

    let app_build = Command::new("x86_64-w64-mingw32-gcc")
        .args(["-O2", "-nostdlib", "-e", "entry"])
        .arg(&app_src)
        .arg(&implib_path)
        .args(["-lkernel32", "-o"])
        .arg(&exe_path)
        .output()
        .unwrap();
    assert!(
        app_build.status.success(),
        "mingw multi-DLL app build failed: {}",
        String::from_utf8_lossy(&app_build.stderr)
    );

    // 1. Inspect should discover math_helper.dll and report READY.
    let inspect = Command::new(rosettost_bin())
        .args(["inspect"])
        .arg(&exe_path)
        .output()
        .unwrap();
    assert!(
        inspect.status.success(),
        "inspect failed: {}",
        String::from_utf8_lossy(&inspect.stderr)
    );
    let inspect_stdout = String::from_utf8_lossy(&inspect.stdout);
    assert!(
        inspect_stdout.contains("math_helper.dll")
            && inspect_stdout.lines().any(|l| l == "Status: READY"),
        "unexpected inspect output:\n{inspect_stdout}"
    );

    // 2. Convert should statically link math_helper.dll and execute DllMain + exports + data export + LoadLibrary/GetProcAddress.
    let native_bin = tmp.join("multidll_native");
    let conv = Command::new(rosettost_bin())
        .args(["convert", "--host-binary"])
        .arg(&exe_path)
        .arg("-o")
        .arg(&native_bin)
        .output()
        .unwrap();
    assert!(
        conv.status.success(),
        "convert failed: {}",
        String::from_utf8_lossy(&conv.stderr)
    );

    let run = Command::new(&native_bin).output().unwrap();
    assert!(
        run.status.success(),
        "translated multi-DLL binary exited {:?}: stderr={}",
        run.status.code(),
        String::from_utf8_lossy(&run.stderr)
    );
    let stdout = String::from_utf8_lossy(&run.stdout);
    assert_eq!(
        stdout.trim(),
        "magic=4919 sum=42 ctr=41->50 dyn=123 addr=1 exe=1 arg=0\ndetach=ok",
        "unexpected output: {stdout}"
    );

    // 3. `rosettost run` should build, preserve original exe path, forward arguments, run DllMain detach, and propagate exit code 7.
    let run_cmd = Command::new(rosettost_bin())
        .args(["run"])
        .arg(&exe_path)
        .args(["--", "--flag", "ping"])
        .env("ROSETTOST_CACHE_DIR", tmp.join("cache"))
        .output()
        .unwrap();
    assert_eq!(
        run_cmd.status.code(),
        Some(7),
        "expected exit code 7, got {:?}: stdout={}, stderr={}",
        run_cmd.status.code(),
        String::from_utf8_lossy(&run_cmd.stdout),
        String::from_utf8_lossy(&run_cmd.stderr)
    );
    assert_eq!(
        String::from_utf8_lossy(&run_cmd.stdout).trim(),
        "magic=4919 sum=42 ctr=41->50 dyn=123 addr=1 exe=1 arg=1\ndetach=ok"
    );

    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn end_to_end_registry_persistence_win64() {
    let tmp = std::env::temp_dir().join(format!("rosettost_e2e_regdb_{}", std::process::id()));
    let _ = fs::remove_dir_all(&tmp);
    fs::create_dir_all(&tmp).unwrap();

    let exe = tmp.join("registry_win64.exe");
    let src = repo_root().join("tests/fixtures/registry_win64.c");
    if !compile_win64_fixture(&src, &exe, &["-ladvapi32"]) {
        return;
    }

    let native_bin = tmp.join("registry_native");
    let conv = Command::new(rosettost_bin())
        .args(["convert", "--host-binary"])
        .arg(&exe)
        .arg("-o")
        .arg(&native_bin)
        .output()
        .unwrap();
    assert!(
        conv.status.success(),
        "convert failed: {}",
        String::from_utf8_lossy(&conv.stderr)
    );

    let reg_dir = tmp.join("reg_store");
    let write_run = Command::new(&native_bin)
        .env("ROSETTOST_REG_DIR", &reg_dir)
        .output()
        .unwrap();
    assert!(
        write_run.status.success(),
        "registry write failed {:?}: stderr={}",
        write_run.status.code(),
        String::from_utf8_lossy(&write_run.stderr)
    );
    assert_eq!(
        String::from_utf8_lossy(&write_run.stdout).trim(),
        "reg_write=ok"
    );

    // Second invocation verifies registry values persisted across processes.
    let read_run = Command::new(&native_bin)
        .env("ROSETTOST_REG_DIR", &reg_dir)
        .arg("read")
        .output()
        .unwrap();
    assert!(
        read_run.status.success(),
        "registry read failed {:?}: stderr={}",
        read_run.status.code(),
        String::from_utf8_lossy(&read_run.stderr)
    );
    assert_eq!(
        String::from_utf8_lossy(&read_run.stdout).trim(),
        "reg_read=NativeMacPrefs:2026"
    );

    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn end_to_end_win32_gui_app_win64() {
    let tmp = std::env::temp_dir().join(format!("rosettost_e2e_win32gui_{}", std::process::id()));
    let _ = fs::remove_dir_all(&tmp);
    fs::create_dir_all(&tmp).unwrap();

    let exe = tmp.join("win32_gui_app_win64.exe");
    let src = repo_root().join("tests/fixtures/win32_gui_app_win64.c");
    if !compile_win64_fixture(&src, &exe, &["-mwindows", "-luser32", "-lgdi32"]) {
        return;
    }

    // Verify emit-only generates Objective-C (.m) source referencing AppKit + CoreGraphics.
    let app_bundle = tmp.join("Win32GuiDemo.app");
    let emit = Command::new(rosettost_bin())
        .args(["convert", "--emit-only"])
        .arg(&exe)
        .arg("-o")
        .arg(&app_bundle)
        .output()
        .unwrap();
    assert!(
        emit.status.success(),
        "emit-only failed: {}",
        String::from_utf8_lossy(&emit.stderr)
    );
    let emitted_m = app_bundle.join("Contents/RosettostSource/translated.m");
    assert!(emitted_m.exists(), "expected translated.m for GUI app");
    let m_src = fs::read_to_string(&emitted_m).unwrap();
    assert!(m_src.contains("AppKit/AppKit.h") && m_src.contains("NSWindow"));

    let native_bin = tmp.join("win32_gui_native");
    let conv = Command::new(rosettost_bin())
        .args(["convert", "--host-binary"])
        .arg(&exe)
        .arg("-o")
        .arg(&native_bin)
        .output()
        .unwrap();
    assert!(
        conv.status.success(),
        "convert failed: {}",
        String::from_utf8_lossy(&conv.stderr)
    );

    let run = Command::new(&native_bin)
        .env("ROSETTOST_HEADLESS_GUI", "1")
        .output()
        .unwrap();
    assert!(
        run.status.success(),
        "win32 GUI app exited {:?}: stdout={}, stderr={}",
        run.status.code(),
        String::from_utf8_lossy(&run.stdout),
        String::from_utf8_lossy(&run.stderr)
    );
    assert_eq!(String::from_utf8_lossy(&run.stdout).trim(), "win32_gui=ok");

    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn inspect_and_convert_report_unsupported_instruction_sites() {
    let tmp = std::env::temp_dir().join(format!("rosettost_e2e_traps_{}", std::process::id()));
    let _ = fs::remove_dir_all(&tmp);
    fs::create_dir_all(&tmp).unwrap();

    let exe = tmp.join("unsupported_instr_win64.exe");
    let src = repo_root().join("tests/fixtures/unsupported_instr_win64.c");
    if !compile_win64_fixture(&src, &exe, &[]) {
        return;
    }

    // All imports are supported, but one lifted AVX-512 instruction compiles to rt_trap,
    // so the status must not be plain READY.
    let inspect = Command::new(rosettost_bin())
        .arg("inspect")
        .arg(&exe)
        .output()
        .unwrap();
    assert!(inspect.status.success(), "{inspect:?}");
    let text = String::from_utf8_lossy(&inspect.stdout);
    assert!(
        text.contains("Unsupported instructions: 1 sites in 1 functions (top: vpermb ×1)"),
        "inspect output:\n{text}"
    );
    assert!(
        text.lines().any(|l| l
            == "Status: READY with 1 unsupported instruction sites in 1 functions; these crash if reached"),
        "inspect output:\n{text}"
    );

    let json = Command::new(rosettost_bin())
        .args(["inspect", "--json"])
        .arg(&exe)
        .output()
        .unwrap();
    let report: serde_json::Value = serde_json::from_slice(&json.stdout).unwrap();
    assert_eq!(report["status"], "READY_WITH_UNSUPPORTED_INSTRUCTIONS");
    assert_eq!(report["unsupported_instructions"]["total_sites"], 1);
    assert_eq!(
        report["unsupported_instructions"]["by_mnemonic"][0]["mnemonic"],
        "vpermb"
    );

    // convert warns about the site, and the binary still runs because the path is never taken.
    let native_bin = tmp.join("unsupported_instr_native");
    let conv = Command::new(rosettost_bin())
        .args(["convert", "--host-binary"])
        .arg(&exe)
        .arg("-o")
        .arg(&native_bin)
        .output()
        .unwrap();
    assert!(
        conv.status.success(),
        "convert failed: {}",
        String::from_utf8_lossy(&conv.stderr)
    );
    let conv_out = String::from_utf8_lossy(&conv.stdout);
    assert!(
        conv_out.contains("Warning: 1 unsupported instruction sites in 1 functions"),
        "convert output:\n{conv_out}"
    );
    let run = Command::new(&native_bin).output().unwrap();
    assert!(run.status.success(), "{run:?}");
    assert_eq!(
        String::from_utf8_lossy(&run.stdout).trim(),
        "avx512_gate=skipped"
    );

    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn switch_far_from_the_function_entry_keeps_its_cases() {
    let tmp = std::env::temp_dir().join(format!("rosettost_e2e_far_sw_{}", std::process::id()));
    let _ = fs::remove_dir_all(&tmp);
    fs::create_dir_all(&tmp).unwrap();

    let exe = tmp.join("switch_far_win64.exe");
    let src = repo_root().join("tests/fixtures/switch_far_win64.s");
    if !compile_win64_fixture(&src, &exe, &[]) {
        return;
    }
    let native_bin = tmp.join("switch_far_native");
    let conv = Command::new(rosettost_bin())
        .args(["convert", "--host-binary"])
        .arg(&exe)
        .arg("-o")
        .arg(&native_bin)
        .output()
        .unwrap();
    assert!(
        conv.status.success(),
        "convert failed: {}",
        String::from_utf8_lossy(&conv.stderr)
    );
    let run = Command::new(&native_bin).output().unwrap();
    assert!(run.status.success(), "{run:?}");
    assert_eq!(String::from_utf8_lossy(&run.stdout).trim(), "far_switch=c2");

    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn switch_tables_with_cases_outside_the_function_keep_every_case() {
    let tmp = std::env::temp_dir().join(format!("rosettost_e2e_split_sw_{}", std::process::id()));
    let _ = fs::remove_dir_all(&tmp);
    fs::create_dir_all(&tmp).unwrap();

    let exe = tmp.join("switch_split_win64.exe");
    let src = repo_root().join("tests/fixtures/switch_split_win64.s");
    if !compile_win64_fixture(&src, &exe, &[]) {
        return;
    }
    let native_bin = tmp.join("switch_split_native");
    let conv = Command::new(rosettost_bin())
        .args(["convert", "--host-binary"])
        .arg(&exe)
        .arg("-o")
        .arg(&native_bin)
        .output()
        .unwrap();
    assert!(
        conv.status.success(),
        "convert failed: {}",
        String::from_utf8_lossy(&conv.stderr)
    );
    let run = Command::new(&native_bin).output().unwrap();
    assert!(run.status.success(), "{run:?}");
    assert_eq!(
        String::from_utf8_lossy(&run.stdout),
        "split_two=ok\nsplit_op=ok\nsplit_idx=ok\n"
    );

    let _ = fs::remove_dir_all(&tmp);
}

/// Converts the assembly fixture `name`.s to a host binary; returns its path and the number of
/// lifted functions `convert` reported.
fn convert_asm_fixture(tmp: &Path, name: &str) -> Option<(PathBuf, u64)> {
    let exe = tmp.join(format!("{name}.exe"));
    let src = repo_root().join(format!("tests/fixtures/{name}.s"));
    if !compile_win64_fixture(&src, &exe, &[]) {
        return None;
    }
    let bin = tmp.join(format!("{name}_native"));
    let conv = Command::new(rosettost_bin())
        .args(["convert", "--host-binary"])
        .arg(&exe)
        .arg("-o")
        .arg(&bin)
        .output()
        .unwrap();
    let stdout = String::from_utf8_lossy(&conv.stdout).into_owned();
    assert!(
        conv.status.success(),
        "convert failed: {}",
        String::from_utf8_lossy(&conv.stderr)
    );
    let functions = stdout
        .split_once('(')
        .and_then(|(_, rest)| rest.split_whitespace().next())
        .and_then(|n| n.parse().ok())
        .unwrap_or_else(|| panic!("no function count in: {stdout}"));
    Some((bin, functions))
}

#[test]
fn switch_entries_decode_the_way_the_dispatch_adds_them() {
    let tmp = std::env::temp_dir().join(format!("rosettost_e2e_sw_enc_{}", std::process::id()));
    let _ = fs::remove_dir_all(&tmp);
    fs::create_dir_all(&tmp).unwrap();
    let Some((bin, _)) = convert_asm_fixture(&tmp, "switch_encoding_win64") else {
        return;
    };
    let run = Command::new(&bin).output().unwrap();
    assert!(run.status.success(), "{run:?}");
    assert_eq!(String::from_utf8_lossy(&run.stdout), "encoding=c1\n");
    let _ = fs::remove_dir_all(&tmp);
}

/// The switch-table readers must stop at the end of a table. Reading past one turns the data
/// after it into new functions: on fd that gave 85,823 lifted functions instead of 7,358.
#[test]
fn switch_tables_are_read_only_to_their_end() {
    let tmp = std::env::temp_dir().join(format!("rosettost_e2e_sw_bnd_{}", std::process::id()));
    let _ = fs::remove_dir_all(&tmp);
    fs::create_dir_all(&tmp).unwrap();
    let Some((bin, functions)) = convert_asm_fixture(&tmp, "switch_bounds_win64") else {
        return;
    };
    // `entry` and `print`; the 200 functions the stray entries point at must not appear.
    assert!(functions <= 4, "{functions} lifted functions");
    let run = Command::new(&bin).output().unwrap();
    assert!(run.status.success(), "{run:?}");
    assert_eq!(
        String::from_utf8_lossy(&run.stdout),
        "bounds_gcc=ok\nbounds_msvc=ok\nbounds_msvc2=ok\n"
    );
    let _ = fs::remove_dir_all(&tmp);
}

/// Two --load-dll DLLs in different folders, the first importing the second: the order on the
/// command line must not matter. Bare file names are found in the current directory.
#[test]
fn load_dll_finds_named_dlls_imported_by_other_named_dlls() {
    if !common::require_tool("x86_64-w64-mingw32-gcc") {
        return;
    }
    let tmp = std::env::temp_dir().join(format!("rosettost_e2e_chain_{}", std::process::id()));
    let _ = fs::remove_dir_all(&tmp);
    let (dir_a, dir_b) = (tmp.join("a"), tmp.join("b"));
    fs::create_dir_all(&dir_a).unwrap();
    fs::create_dir_all(&dir_b).unwrap();
    let fixtures = repo_root().join("tests/fixtures");
    let gcc = |args: &[&std::ffi::OsStr]| {
        let o = Command::new("x86_64-w64-mingw32-gcc")
            .args(args)
            .arg("-lkernel32")
            .output()
            .unwrap();
        assert!(o.status.success(), "{}", String::from_utf8_lossy(&o.stderr));
    };
    let (b_dll, b_lib) = (dir_b.join("plugin_b.dll"), dir_b.join("libplugin_b.a"));
    let implib = format!("-Wl,--out-implib,{}", b_lib.display());
    gcc(&[
        "-O2".as_ref(),
        "-shared".as_ref(),
        "-nostdlib".as_ref(),
        "-e".as_ref(),
        "DllMain".as_ref(),
        implib.as_ref(),
        fixtures.join("plugin_b_win64.c").as_os_str(),
        "-o".as_ref(),
        b_dll.as_os_str(),
    ]);
    let a_dll = dir_a.join("plugin_a.dll");
    gcc(&[
        "-O2".as_ref(),
        "-shared".as_ref(),
        "-nostdlib".as_ref(),
        "-e".as_ref(),
        "DllMain".as_ref(),
        fixtures.join("plugin_a_win64.c").as_os_str(),
        b_lib.as_os_str(),
        "-o".as_ref(),
        a_dll.as_os_str(),
    ]);
    let host = tmp.join("chain_host.exe");
    gcc(&[
        "-O2".as_ref(),
        "-nostdlib".as_ref(),
        "-e".as_ref(),
        "entry".as_ref(),
        fixtures.join("plugin_chain_host_win64.c").as_os_str(),
        "-o".as_ref(),
        host.as_os_str(),
    ]);
    for (order, dlls) in [
        ("a_then_b", [&a_dll, &b_dll]),
        ("b_then_a", [&b_dll, &a_dll]),
    ] {
        let bin = tmp.join(format!("chain_{order}"));
        let conv = Command::new(rosettost_bin())
            .args(["convert", "--host-binary"])
            .args(["--load-dll".as_ref(), dlls[0].as_os_str()])
            .args(["--load-dll".as_ref(), dlls[1].as_os_str()])
            .arg(&host)
            .arg("-o")
            .arg(&bin)
            .output()
            .unwrap();
        assert!(
            conv.status.success(),
            "{order}: convert failed: {}",
            String::from_utf8_lossy(&conv.stderr)
        );
        let run = Command::new(&bin).output().unwrap();
        assert_eq!(
            String::from_utf8_lossy(&run.stdout),
            "chain=42\n",
            "{order}"
        );
    }
    // Bare names, run from the folder that holds both DLLs: that folder is searched too.
    let dir_c = tmp.join("c");
    fs::create_dir_all(&dir_c).unwrap();
    fs::copy(&a_dll, dir_c.join("plugin_a.dll")).unwrap();
    fs::copy(&b_dll, dir_c.join("plugin_b.dll")).unwrap();
    let bin = tmp.join("chain_bare");
    let conv = Command::new(rosettost_bin())
        .current_dir(&dir_c)
        .args(["convert", "--host-binary"])
        .args(["--load-dll", "plugin_a.dll", "--load-dll", "plugin_b.dll"])
        .arg(&host)
        .arg("-o")
        .arg(&bin)
        .output()
        .unwrap();
    assert!(
        conv.status.success(),
        "bare names: convert failed: {}",
        String::from_utf8_lossy(&conv.stderr)
    );
    let run = Command::new(&bin).output().unwrap();
    assert_eq!(
        String::from_utf8_lossy(&run.stdout),
        "chain=42\n",
        "bare names"
    );
    // A named DLL wins over a file of the same name in a searched folder: here the current
    // directory holds another plugin_b.dll (b_value 1), and the one named is in b/.
    gcc(&[
        "-O2".as_ref(),
        "-shared".as_ref(),
        "-nostdlib".as_ref(),
        "-e".as_ref(),
        "DllMain".as_ref(),
        "-DB_VALUE=1".as_ref(),
        fixtures.join("plugin_b_win64.c").as_os_str(),
        "-o".as_ref(),
        dir_c.join("plugin_b.dll").as_os_str(),
    ]);
    let bin = tmp.join("chain_named_wins");
    let conv = Command::new(rosettost_bin())
        .current_dir(&dir_c)
        .args(["convert", "--host-binary"])
        .args(["--load-dll", "plugin_a.dll", "--load-dll"])
        .arg(&b_dll)
        .arg(&host)
        .arg("-o")
        .arg(&bin)
        .output()
        .unwrap();
    assert!(
        conv.status.success(),
        "named DLL: convert failed: {}",
        String::from_utf8_lossy(&conv.stderr)
    );
    let run = Command::new(&bin).output().unwrap();
    assert_eq!(
        String::from_utf8_lossy(&run.stdout),
        "chain=42\n",
        "the named plugin_b.dll"
    );
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn load_dll_links_a_plugin_the_program_loads_by_name() {
    if !common::require_tool("x86_64-w64-mingw32-gcc") {
        return;
    }
    let tmp = std::env::temp_dir().join(format!("rosettost_e2e_plugin_{}", std::process::id()));
    let _ = fs::remove_dir_all(&tmp);
    fs::create_dir_all(&tmp).unwrap();
    let plugin = tmp.join("plugin.dll");
    let host = tmp.join("plugin_host.exe");
    let build = |args: &[&str], src: &str, out: &Path| {
        let o = Command::new("x86_64-w64-mingw32-gcc")
            .args(args)
            .arg("-I")
            .arg(repo_root().join("tests/fixtures"))
            .arg(repo_root().join("tests/fixtures").join(src))
            .arg("-o")
            .arg(out)
            .args(["-liphlpapi", "-lrpcrt4", "-luser32", "-lkernel32"])
            .output()
            .unwrap();
        assert!(
            o.status.success(),
            "{src}: {}",
            String::from_utf8_lossy(&o.stderr)
        );
    };
    build(
        &["-O2", "-shared", "-nostdlib", "-e", "DllMain"],
        "plugin_dll_win64.c",
        &plugin,
    );
    build(
        &["-O2", "-nostdlib", "-e", "entry"],
        "plugin_host_win64.c",
        &host,
    );

    let convert = |extra: &[&std::ffi::OsStr], out: &Path| {
        let conv = Command::new(rosettost_bin())
            .args(["convert", "--host-binary"])
            .args(extra)
            .arg(&host)
            .arg("-o")
            .arg(out)
            .output()
            .unwrap();
        assert!(
            conv.status.success(),
            "convert failed: {}",
            String::from_utf8_lossy(&conv.stderr)
        );
    };
    // Nothing imports plugin.dll, so only --load-dll links it.
    let with = tmp.join("plugin_host_with");
    convert(&["--load-dll".as_ref(), plugin.as_os_str()], &with);
    let run = Command::new(&with)
        .current_dir(&tmp)
        .env("ROSETTOST_HEADLESS_GUI", "1")
        .output()
        .unwrap();
    let stdout = String::from_utf8_lossy(&run.stdout);
    assert!(
        run.status.success() && !stdout.contains("FAIL") && stdout.contains("plugin_host=ok"),
        "{stdout}\n{}",
        String::from_utf8_lossy(&run.stderr)
    );

    let without = tmp.join("plugin_host_without");
    convert(&[], &without);
    let run = Command::new(&without)
        .current_dir(&tmp)
        .env("ROSETTOST_HEADLESS_GUI", "1")
        .output()
        .unwrap();
    assert!(
        String::from_utf8_lossy(&run.stdout).contains("FAIL plugin_loads_by_name"),
        "{run:?}"
    );

    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn far_branches_through_memory_trap_instead_of_breaking_the_build() {
    let tmp = std::env::temp_dir().join(format!("rosettost_e2e_far_{}", std::process::id()));
    let _ = fs::remove_dir_all(&tmp);
    fs::create_dir_all(&tmp).unwrap();

    let exe = tmp.join("far_branch_win64.exe");
    let src = repo_root().join("tests/fixtures/far_branch_win64.c");
    if !compile_win64_fixture(&src, &exe, &[]) {
        return;
    }

    // Each far call or jump is one unsupported site. The scalar paths have no 48- or 80-bit
    // memory helpers, so lifting them as near calls used to emit `rd48` and fail in clang.
    let json = Command::new(rosettost_bin())
        .args(["inspect", "--json"])
        .arg(&exe)
        .output()
        .unwrap();
    assert!(json.status.success(), "{json:?}");
    let report: serde_json::Value = serde_json::from_slice(&json.stdout).unwrap();
    assert_eq!(report["status"], "READY_WITH_UNSUPPORTED_INSTRUCTIONS");
    assert_eq!(report["unsupported_instructions"]["total_sites"], 3);
    let by_mnemonic: Vec<(String, u64)> = report["unsupported_instructions"]["by_mnemonic"]
        .as_array()
        .unwrap()
        .iter()
        .map(|m| {
            (
                m["mnemonic"].as_str().unwrap().to_string(),
                m["count"].as_u64().unwrap(),
            )
        })
        .collect();
    assert_eq!(
        by_mnemonic,
        vec![("call".to_string(), 2), ("jmp".to_string(), 1)]
    );

    let native_bin = tmp.join("far_branch_native");
    let conv = Command::new(rosettost_bin())
        .args(["convert", "--host-binary"])
        .arg(&exe)
        .arg("-o")
        .arg(&native_bin)
        .output()
        .unwrap();
    assert!(
        conv.status.success(),
        "convert failed: {}",
        String::from_utf8_lossy(&conv.stderr)
    );
    let run = Command::new(&native_bin).output().unwrap();
    assert!(run.status.success(), "{run:?}");
    assert_eq!(
        String::from_utf8_lossy(&run.stdout).trim(),
        "far_gate=skipped"
    );

    let _ = fs::remove_dir_all(&tmp);
}

#[cfg(unix)]
#[test]
fn rosettost_run_reuses_cached_translation() {
    use std::os::unix::fs::PermissionsExt;

    let tmp = std::env::temp_dir().join(format!("rosettost_e2e_runcache_{}", std::process::id()));
    let _ = fs::remove_dir_all(&tmp);
    fs::create_dir_all(&tmp).unwrap();

    let exe = tmp.join("hello_win64.exe");
    let src = repo_root().join("tests/fixtures/hello_win64.c");
    if !compile_win64_fixture(&src, &exe, &[]) {
        return;
    }
    let cache = tmp.join("cache");
    // Returns (stdout, stderr) of a successful `rosettost run`.
    let run_in = |cache_dir: &Path, extra: &[&str], opt_level: Option<&str>| {
        let mut cmd = Command::new(rosettost_bin());
        cmd.arg("run")
            .args(extra)
            .arg(&exe)
            .env("ROSETTOST_CACHE_DIR", cache_dir)
            .env_remove("ROSETTOST_OPT_LEVEL");
        if let Some(level) = opt_level {
            cmd.env("ROSETTOST_OPT_LEVEL", level);
        }
        let out = cmd.output().unwrap();
        assert!(out.status.success(), "{out:?}");
        (
            String::from_utf8_lossy(&out.stdout).into_owned(),
            String::from_utf8_lossy(&out.stderr).into_owned(),
        )
    };
    let run = |extra: &[&str], opt_level: Option<&str>| run_in(&cache, extra, opt_level).0;
    let entries = || -> Vec<PathBuf> {
        let mut v: Vec<PathBuf> = fs::read_dir(cache.join("run"))
            .unwrap()
            .map(|e| e.unwrap().path())
            .collect();
        v.sort();
        v
    };
    const WARNING: &str = "warning: not using the run cache";

    // First run translates and stores exactly one finished entry (no temp dirs left behind).
    assert!(run(&[], None).contains("fib(10)=55"));
    let first = entries();
    assert_eq!(first.len(), 1, "{first:?}");
    // On macOS `run` builds an app bundle, elsewhere a flat executable.
    let cached_bin = if cfg!(target_os = "macos") {
        first[0].join("hello_win64.app/Contents/MacOS/hello_win64")
    } else {
        first[0].join("hello_win64")
    };
    assert!(cached_bin.is_file(), "{} is missing", cached_bin.display());

    // Swap the cached binary for a script: if the second run prints its output, it ran the
    // cached entry without translating again.
    fs::write(&cached_bin, "#!/bin/sh\necho from-cache\n").unwrap();
    fs::set_permissions(&cached_bin, fs::Permissions::from_mode(0o755)).unwrap();
    assert_eq!(run(&[], None).trim(), "from-cache");

    // --no-cache translates from scratch and leaves the cache alone.
    assert!(run(&["--no-cache"], None).contains("fib(10)=55"));
    assert_eq!(entries(), first);

    // A cache root that other users can write to is not trusted: run translates into a
    // temporary directory instead and says why.
    let root = cache.join("run");
    fs::set_permissions(&root, fs::Permissions::from_mode(0o777)).unwrap();
    let (out, err) = run_in(&cache, &[], None);
    assert!(out.contains("fib(10)=55"), "{out}");
    assert!(
        err.contains(WARNING) && err.contains("writable by other users"),
        "{err}"
    );
    fs::set_permissions(&root, fs::Permissions::from_mode(0o700)).unwrap();

    // Neither is a cached executable that is a symlink, even to a regular file.
    let planted = tmp.join("planted.sh");
    fs::rename(&cached_bin, &planted).unwrap();
    std::os::unix::fs::symlink(&planted, &cached_bin).unwrap();
    let (out, err) = run_in(&cache, &[], None);
    assert!(out.contains("fib(10)=55"), "{out}");
    assert!(
        err.contains(WARNING) && err.contains("is a symlink"),
        "{err}"
    );

    // A different optimisation level is a different translation, so it gets its own entry.
    assert!(run(&[], Some("1")).contains("fib(10)=55"));
    assert_eq!(entries().len(), 2);

    // A cache directory that can't be created (here because a file is in the way) doesn't
    // stop the program from running.
    let blocked = tmp.join("not-a-dir");
    fs::write(&blocked, "").unwrap();
    let (out, err) = run_in(&blocked, &[], None);
    assert!(out.contains("fib(10)=55"), "{out}");
    assert!(err.contains(WARNING), "{err}");

    let _ = fs::remove_dir_all(&tmp);
}

/// Data that lives in .text and back-to-back switch tables must not be decoded as code (both
/// used to produce dozens of `in`/`outsd`/`insb` trap sites), while a switch with an unrelated
/// check before its dispatch and a pointer-only callback containing `add [rax], al` still work.
#[test]
fn discovery_skips_data_in_code_and_reads_switch_tables_exactly() {
    let tmp = std::env::temp_dir().join(format!("rosettost_e2e_discovery_{}", std::process::id()));
    let _ = fs::remove_dir_all(&tmp);
    fs::create_dir_all(&tmp).unwrap();

    let exe = tmp.join("code_discovery_win64.exe");
    let src = repo_root().join("tests/fixtures/code_discovery_win64.c");
    if !compile_win64_fixture(&src, &exe, &[]) {
        return;
    }

    let json = Command::new(rosettost_bin())
        .args(["inspect", "--json"])
        .arg(&exe)
        .output()
        .unwrap();
    let report: serde_json::Value = serde_json::from_slice(&json.stdout).unwrap();
    assert_eq!(
        report["unsupported_instructions"]["total_sites"], 0,
        "{}",
        report["unsupported_instructions"]
    );

    let native_bin = tmp.join("code_discovery_native");
    let conv = Command::new(rosettost_bin())
        .args(["convert", "--host-binary"])
        .arg(&exe)
        .arg("-o")
        .arg(&native_bin)
        .output()
        .unwrap();
    assert!(
        conv.status.success(),
        "convert failed: {}",
        String::from_utf8_lossy(&conv.stderr)
    );
    let run = Command::new(&native_bin).output().unwrap();
    assert!(run.status.success(), "{run:?}");
    assert_eq!(
        String::from_utf8_lossy(&run.stdout),
        "lmno1 2 3 4 5 lo325\n"
    );

    let _ = fs::remove_dir_all(&tmp);
}
