//! comctl32 end to end: MinGW fixtures that link comctl32 are converted to native macOS
//! binaries and run headless. Each fixture drives its controls itself and prints one line per
//! failed check, then its verdict.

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

/// Compiles a GUI fixture against comctl32, with the resources of the `.rc` file next to it
/// when there is one. Returns false only when MinGW is missing and
/// `ROSETTOST_ALLOW_MISSING_TOOLCHAIN=1` allows skipping.
fn compile_gui_fixture(src: &Path, out_exe: &Path) -> bool {
    if !common::require_tool("x86_64-w64-mingw32-gcc") {
        return false;
    }
    let rc = src.with_extension("rc");
    let mut objects = Vec::new();
    if rc.exists() {
        if !common::require_tool("x86_64-w64-mingw32-windres") {
            return false;
        }
        let res = out_exe.with_extension("res.o");
        let status = Command::new("x86_64-w64-mingw32-windres")
            .arg(&rc)
            .args(["-O", "coff", "-o"])
            .arg(&res)
            .status()
            .expect("running x86_64-w64-mingw32-windres");
        assert!(status.success(), "failed to compile {}", rc.display());
        objects.push(res);
    }
    let status = Command::new("x86_64-w64-mingw32-gcc")
        .args(["-O2", "-nostdlib", "-e", "entry", "-mwindows"])
        .arg(src)
        .args(&objects)
        .arg("-o")
        .arg(out_exe)
        .args(["-lcomctl32", "-luser32", "-lgdi32", "-lkernel32"])
        .status()
        .expect("running x86_64-w64-mingw32-gcc");
    assert!(status.success(), "failed to compile {}", src.display());
    true
}

/// Converts and runs `fixture` headless; returns its standard output.
fn convert_and_run(fixture: &str, tag: &str) -> Option<String> {
    let tmp = std::env::temp_dir().join(format!("rosettost_e2e_{tag}_{}", std::process::id()));
    let _ = fs::remove_dir_all(&tmp);
    fs::create_dir_all(&tmp).unwrap();
    let exe = tmp.join(format!("{tag}.exe"));
    if !compile_gui_fixture(&repo_root().join("tests/fixtures").join(fixture), &exe) {
        return None;
    }
    let native = tmp.join(format!("{tag}_native"));
    let conv = Command::new(rosettost_bin())
        .args(["convert", "--host-binary"])
        .arg(&exe)
        .arg("-o")
        .arg(&native)
        .output()
        .unwrap();
    assert!(
        conv.status.success(),
        "convert failed: {}",
        String::from_utf8_lossy(&conv.stderr)
    );
    let run = Command::new(&native)
        .env("ROSETTOST_HEADLESS_GUI", "1")
        .output()
        .unwrap();
    let stdout = String::from_utf8_lossy(&run.stdout).to_string();
    assert!(
        run.status.success(),
        "{fixture} exited {:?}:\n{stdout}\nstderr: {}",
        run.status.code(),
        String::from_utf8_lossy(&run.stderr)
    );
    let _ = fs::remove_dir_all(&tmp);
    Some(stdout)
}

/// InitCommonControlsEx, SetWindowSubclass and friends, image lists and the tree view:
/// item order and TVGN navigation, notification codes and their order (A or W by
/// WM_NOTIFYFORMAT), keyboard and mouse selection, and the drawn highlight.
#[test]
fn comctl32_subclassing_imagelists_and_tree_view() {
    let Some(out) = convert_and_run("gui_comctl_win64.c", "gui_comctl") else {
        return;
    };
    assert_eq!(out.trim(), "gui_comctl=ok", "{out}");
}

/// Status bar, progress bar, trackbar, up-down control and the drag-list helpers: their
/// messages, the WM_NOTIFY and scroll messages the parent gets, and the drawn result.
#[test]
fn comctl32_bars_updown_and_drag_lists() {
    let Some(out) = convert_and_run("gui_comctl_bars_win64.c", "gui_comctl_bars") else {
        return;
    };
    assert_eq!(out.trim(), "gui_comctl_bars=ok", "{out}");
}

/// Tooltips (tools, callback text in the tool window's character set, showing after the
/// delay through TTF_SUBCLASS and TTM_RELAYEVENT, tracking) and the tab control (order,
/// selection notifications, hit testing, geometry and drawing).
#[test]
fn comctl32_tooltips_and_tabs() {
    let Some(out) = convert_and_run("gui_comctl_tips_win64.c", "gui_comctl_tips") else {
        return;
    };
    assert_eq!(out.trim(), "gui_comctl_tips=ok", "{out}");
}

/// The header control and the list view: column and item order after inserts and deletes,
/// texts in A and W, selection by message, click, ctrl/shift click and keys with the
/// LVN_ITEMCHANGING/ED fields, header clicks and divider drags, sorting, owner data,
/// A notifications for an ANSI parent, and the drawn highlight and header face.
#[test]
fn comctl32_header_and_list_view() {
    let Some(out) = convert_and_run("gui_comctl_list_win64.c", "gui_comctl_list") else {
        return;
    };
    assert_eq!(out.trim(), "gui_comctl_list=ok", "{out}");
}

/// The toolbar and the rebar: button order and TB_COMMANDTOINDEX after inserts and deletes,
/// button geometry, WM_COMMAND from clicks (none for a disabled button or a release outside),
/// check buttons and groups, TBN_DROPDOWN, hot tracking, A or W notifications, TB_ADDBITMAP,
/// CreateMappedBitmap and CreateToolbarEx; rebar band order and rows, the children's places,
/// RBN_HEIGHTCHANGE and RBN_CHILDSIZE; and the drawn buttons and bands.
#[test]
fn comctl32_toolbar_and_rebar() {
    let Some(out) = convert_and_run("gui_comctl_tool_win64.c", "gui_comctl_tool") else {
        return;
    };
    assert_eq!(out.trim(), "gui_comctl_tool=ok", "{out}");
}
