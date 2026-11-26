//! End-to-end tests for the Win32 runtime glue: path mapping, file locks, file mapping,
//! VirtualAlloc, threads, process exit and console I/O. Each test cross-compiles a
//! `tests/fixtures/glue_*.c` fixture with MinGW, translates it to a host binary and runs it.
//! Fixtures print `ok <check>` or `FAIL <check>` per check.

mod common;

use std::fs;
use std::io::{BufRead, BufReader, Write};
use std::path::{Path, PathBuf};
use std::process::{Child, Command, ExitStatus, Output, Stdio};
use std::sync::mpsc;
use std::thread;
use std::time::Duration;

fn repo_root() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR"))
        .parent()
        .unwrap()
        .parent()
        .unwrap()
        .to_path_buf()
}

fn fresh_dir(name: &str) -> PathBuf {
    let dir = std::env::temp_dir().join(format!("rosettost_glue_{name}_{}", std::process::id()));
    let _ = fs::remove_dir_all(&dir);
    fs::create_dir_all(&dir).unwrap();
    dir
}

/// Compiles `tests/fixtures/<fixture>.c` and translates it to a host binary in `dir`.
/// Returns `None` when MinGW is missing and ROSETTOST_ALLOW_MISSING_TOOLCHAIN=1 allows skipping.
fn build_fixture(dir: &Path, fixture: &str, libs: &[&str]) -> Option<PathBuf> {
    if !common::require_tool("x86_64-w64-mingw32-gcc") {
        return None;
    }
    let exe = dir.join(format!("{fixture}.exe"));
    let src = repo_root().join(format!("tests/fixtures/{fixture}.c"));
    let status = Command::new("x86_64-w64-mingw32-gcc")
        .args(["-O2", "-nostdlib", "-e", "entry"])
        .arg(&src)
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

/// The host folder that backs C:\ for an app, given the HOME the app ran with.
fn drive_c(home: &Path, app: &str) -> PathBuf {
    home.join("Library/Application Support")
        .join(app)
        .join("drive_c")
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

fn files_named(root: &Path, prefix: &str, found: &mut Vec<PathBuf>) {
    let Ok(entries) = fs::read_dir(root) else {
        return;
    };
    for entry in entries.flatten() {
        let path = entry.path();
        if path.is_dir() {
            files_named(&path, prefix, found);
        } else if entry.file_name().to_string_lossy().starts_with(prefix) {
            found.push(path);
        }
    }
}

#[test]
fn paths_stay_in_drive_c_and_look_like_windows() {
    let tmp = fresh_dir("paths");
    let Some(bin) = build_fixture(&tmp, "glue_paths_win64", &[]) else {
        return;
    };
    fs::write(tmp.join("glue_data.txt"), "beside-exe").unwrap();
    let home = tmp.join("home");
    let cwd = tmp.join("cwd");
    fs::create_dir_all(&home).unwrap();
    fs::create_dir_all(&cwd).unwrap();

    let out = Command::new(&bin)
        .env("HOME", &home)
        .current_dir(&cwd)
        .output()
        .unwrap();
    assert_all_checks_passed(&out, "glue_paths=ok");

    let c = drive_c(&home, "glue_paths_win64");
    for name in [
        "esc_abs.txt",
        "esc_rootrel.txt",
        "esc_drive_rel.txt",
        "esc_prefix.txt",
        "esc_mixed.txt",
        "esc_rel.txt",
        "esc_after_dir.txt",
        "esc_users.txt",
        "esc_chain.txt",
        "rootrel.txt",
        "sub/inner.txt",
        "sub/rel.txt",
        "Windows/Temp/t.txt",
    ] {
        assert!(
            c.join(name).is_file(),
            "C:\\{name} is not in {}",
            c.display()
        );
    }
    // Nothing an escape attempt created may live outside drive_c.
    let mut escaped = Vec::new();
    files_named(&tmp, "esc_", &mut escaped);
    escaped.retain(|p| !p.starts_with(&c));
    assert!(escaped.is_empty(), "files outside drive_c: {escaped:?}");
    assert_eq!(
        fs::read_dir(&cwd).unwrap().count(),
        0,
        "host cwd was written"
    );
    assert!(!tmp.join("new.txt").exists(), "install folder was written");
    assert!(
        !tmp.join("newdir").exists(),
        "folder created in the install folder"
    );
    assert!(
        tmp.join("glue_data.txt").is_file(),
        "file deleted from the install folder"
    );
    assert!(!c.join("sub/NUL").exists(), "NUL created a file");

    let _ = fs::remove_dir_all(&tmp);
}

/// Reads lines from a child's stdout on a thread, so the test can wait with a timeout.
fn line_reader(child: &mut Child) -> (mpsc::Receiver<String>, thread::JoinHandle<String>) {
    let stdout = child.stdout.take().unwrap();
    let (tx, rx) = mpsc::channel();
    let handle = thread::spawn(move || {
        let mut all = String::new();
        for line in BufReader::new(stdout).lines() {
            let Ok(line) = line else { break };
            all.push_str(&line);
            all.push('\n');
            let _ = tx.send(line);
        }
        all
    });
    (rx, handle)
}

/// Waits for a child to exit, killing it after `timeout`. Returns `None` if it had to be killed.
fn wait_or_kill(child: &mut Child, timeout: Duration) -> Option<ExitStatus> {
    let deadline = std::time::Instant::now() + timeout;
    while std::time::Instant::now() < deadline {
        if let Some(status) = child.try_wait().unwrap() {
            return Some(status);
        }
        thread::sleep(Duration::from_millis(50));
    }
    let _ = child.kill();
    let _ = child.wait();
    None
}

fn wait_for_line(rx: &mpsc::Receiver<String>, want: &str, timeout: Duration) -> bool {
    let deadline = std::time::Instant::now() + timeout;
    while let Some(left) = deadline.checked_duration_since(std::time::Instant::now()) {
        match rx.recv_timeout(left) {
            Ok(line) if line == want => return true,
            Ok(_) => {}
            Err(_) => return false,
        }
    }
    false
}

#[test]
fn file_locks_survive_closes_and_wait_like_windows() {
    let tmp = fresh_dir("locks");
    let Some(bin) = build_fixture(&tmp, "glue_locks_win64", &[]) else {
        return;
    };
    let home = tmp.join("home");
    fs::create_dir_all(&home).unwrap();

    let mut holder = Command::new(&bin)
        .env("HOME", &home)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .spawn()
        .unwrap();
    let (holder_rx, holder_out) = line_reader(&mut holder);
    let ready = wait_for_line(&holder_rx, "ready", Duration::from_secs(10));

    let mut prober = Command::new(&bin)
        .arg("probe")
        .env("HOME", &home)
        .stdout(Stdio::piped())
        .spawn()
        .unwrap();
    let (probe_rx, probe_out) = line_reader(&mut prober);
    let probed = ready && wait_for_line(&probe_rx, "probe_checked", Duration::from_secs(5));

    // Ending the holder releases its lock, which lets the prober's waiting thread finish.
    let mut stdin = holder.stdin.take().unwrap();
    let _ = stdin.write_all(b"\n");
    drop(stdin);
    let holder_status = wait_or_kill(&mut holder, Duration::from_secs(10));
    let probe_status = wait_or_kill(&mut prober, Duration::from_secs(10));
    let holder_text = holder_out.join().unwrap();
    let probe_text = probe_out.join().unwrap();

    assert!(ready, "holder never got ready:\n{holder_text}");
    assert!(probed, "prober stalled:\n{probe_text}");
    for (text, status, marker) in [
        (&holder_text, holder_status, "glue_locks_hold=ok"),
        (&probe_text, probe_status, "glue_locks_probe=ok"),
    ] {
        assert!(
            !text.contains("FAIL") && text.contains(marker) && status.is_some_and(|s| s.success()),
            "lock checks failed ({status:?}):\n{text}"
        );
    }
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn file_mapping_views_and_virtual_alloc_addresses() {
    let tmp = fresh_dir("memory");
    let Some(bin) = build_fixture(&tmp, "glue_memory_win64", &[]) else {
        return;
    };
    let home = tmp.join("home");
    fs::create_dir_all(&home).unwrap();
    let out = Command::new(&bin).env("HOME", &home).output().unwrap();
    assert_all_checks_passed(&out, "glue_memory=ok");
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn exit_thread_wakes_waiters_and_exit_process_flushes() {
    let tmp = fresh_dir("threads");
    let Some(bin) = build_fixture(&tmp, "glue_threads_win64", &["-lmsvcrt"]) else {
        return;
    };
    let home = tmp.join("home");
    fs::create_dir_all(&home).unwrap();
    let out = Command::new(&bin).env("HOME", &home).output().unwrap();
    assert_all_checks_passed(&out, "glue_threads=ok");
    assert!(
        String::from_utf8_lossy(&out.stdout).contains("puts_before_exit_process\n"),
        "ExitProcess dropped buffered output: {}",
        String::from_utf8_lossy(&out.stdout)
    );
    let _ = fs::remove_dir_all(&tmp);
}

#[test]
fn console_reads_lines_and_writes_newlines_like_conhost() {
    // util-linux `script` runs the fixture on a pseudo-terminal.
    if Command::new("script")
        .arg("--version")
        .output()
        .map(|o| !o.status.success())
        .unwrap_or(true)
    {
        eprintln!("skipping console test: util-linux script not installed");
        return;
    }
    let tmp = fresh_dir("console");
    let Some(bin) = build_fixture(&tmp, "glue_console_win64", &[]) else {
        return;
    };
    let home = tmp.join("home");
    fs::create_dir_all(&home).unwrap();

    let mut child = Command::new("script")
        .arg("-qfec")
        .arg(&bin)
        .arg("/dev/null")
        .env("HOME", &home)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .spawn()
        .unwrap();
    let mut stdout = child.stdout.take().unwrap();
    let seen = std::sync::Arc::new(std::sync::Mutex::new(Vec::new()));
    let reader = {
        let seen = seen.clone();
        thread::spawn(move || {
            let mut chunk = [0u8; 4096];
            while let Ok(n) = std::io::Read::read(&mut stdout, &mut chunk) {
                if n == 0 {
                    break;
                }
                seen.lock().unwrap().extend_from_slice(&chunk[..n]);
            }
        })
    };
    let output_contains =
        |needle: &str| String::from_utf8_lossy(&seen.lock().unwrap()).contains(needle);
    // One line at a time, as a person types; each read must return after its line. "hidden"
    // is typed while the fixture has echo off, so the terminal must not show it.
    let mut stdin = child.stdin.take().unwrap();
    for line in [
        "abc\n",
        "def\n",
        "\u{e9}\u{20ac}\n",
        "hidden\n",
        "\u{1f600}\n",
        "con\n",
    ] {
        thread::sleep(Duration::from_millis(400));
        stdin.write_all(line.as_bytes()).unwrap();
        stdin.flush().unwrap();
    }
    // The fixture writes "prog\r" and then waits for a line: the "\r" must not be held back.
    let deadline = std::time::Instant::now() + Duration::from_secs(5);
    let mut progress_shown = false;
    while std::time::Instant::now() < deadline {
        if output_contains("prog\r") {
            progress_shown = true;
            break;
        }
        thread::sleep(Duration::from_millis(50));
    }
    stdin.write_all(b"go\n").unwrap();
    stdin.flush().unwrap();
    // Keep stdin open until the fixture is done: it must not need EOF to return a line.
    let status = wait_or_kill(&mut child, Duration::from_secs(10));
    drop(stdin);
    reader.join().unwrap();
    let out = String::from_utf8_lossy(&seen.lock().unwrap()).into_owned();

    assert!(status.is_some(), "console fixture hung:\n{out:?}");
    assert!(
        !out.contains("FAIL") && out.contains("glue_console=ok"),
        "console checks failed:\n{out}"
    );
    assert!(progress_shown, "a trailing \\r was held back: {out:?}");
    assert!(
        !out.contains("hidden"),
        "typed text echoed with echo off: {out:?}"
    );
    // "w2\r" and "\n" arrive in separate writes, so that "\r" is already out when the "\n"
    // comes; the terminal adds its own "\r" before the newline.
    let console_writes = "<w1\r\nw2\r\r\nf1\r\nf2\r\ng0\r\ng1\rg2>\r\n";
    assert!(
        out.contains(console_writes),
        "console newlines not translated: {out:?}"
    );
    assert!(
        out.contains("<c1\r\nc2>\r\n"),
        "CONOUT$ newlines not translated: {out:?}"
    );
    let rest = out.replace(console_writes, "");
    assert!(
        !rest.contains("\r\r") && !rest.contains("\n\r"),
        "stray carriage return: {out:?}"
    );
    let _ = fs::remove_dir_all(&tmp);
}
