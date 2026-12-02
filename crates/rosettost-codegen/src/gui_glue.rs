/// Pure C conversion between Windows screen coordinates and AppKit frames. Kept separate from
/// the windowing glue so a unit test can compile and run it on any host.
pub const GUI_COORDS_C: &str = r#"
/* Windows screen coordinates grow down from the top-left corner of the primary screen;
   AppKit's grow up from its bottom-left corner. `area` is the AppKit rectangle that the
   Windows coordinate space maps onto: the primary screen's visible frame, so Windows y = 0
   sits just below the menu bar. Rectangles are { x, y, w, h } with AppKit's bottom-left origin. */
typedef struct { double x, y, w, h; } RtGuiRect;

static int32_t rt_gui_round(double v) { return (int32_t)(v < 0 ? v - 0.5 : v + 0.5); }

/* Windows outer window rectangle (left, top, width, height) -> AppKit window frame. */
static RtGuiRect rt_gui_frame_from_win(RtGuiRect area, int32_t left, int32_t top, int32_t width, int32_t height) {
    RtGuiRect f;
    f.x = area.x + left;
    f.y = (area.y + area.h) - top - height;
    f.w = width;
    f.h = height;
    return f;
}

/* AppKit window frame -> Windows RECT { left, top, right, bottom }. */
static void rt_gui_win_rect_from_frame(RtGuiRect area, RtGuiRect f, int32_t rc[4]) {
    rc[0] = rt_gui_round(f.x - area.x);
    rc[1] = rt_gui_round((area.y + area.h) - (f.y + f.h));
    rc[2] = rc[0] + rt_gui_round(f.w);
    rc[3] = rc[1] + rt_gui_round(f.h);
}
"#;

/// The Win32 GUI glue (user32, gdi32, comctl32, comdlg32 and the GUI parts of shell32, imm32
/// and uxtheme), in emission order. `gui/base.c` describes the design.
pub const GUI_SOURCES: &[(&str, &str)] = &[
    ("base.c", include_str!("gui/base.c")),
    ("gdi.c", include_str!("gui/gdi.c")),
    ("text.c", include_str!("gui/text.c")),
    ("wnd.c", include_str!("gui/wnd.c")),
    ("msg.c", include_str!("gui/msg.c")),
    ("cocoa.c", include_str!("gui/cocoa.c")),
    ("script.c", include_str!("gui/script.c")),
    ("sys.c", include_str!("gui/sys.c")),
    ("menu.c", include_str!("gui/menu.c")),
    ("res.c", include_str!("gui/res.c")),
    ("comdlg.c", include_str!("gui/comdlg.c")),
    ("shell.c", include_str!("gui/shell.c")),
    ("ime.c", include_str!("gui/ime.c")),
    ("controls.c", include_str!("gui/controls.c")),
    ("button.c", include_str!("gui/button.c")),
    ("edit.c", include_str!("gui/edit.c")),
    ("listbox.c", include_str!("gui/listbox.c")),
    ("dialog.c", include_str!("gui/dialog.c")),
    ("mdi.c", include_str!("gui/mdi.c")),
    ("msgbox.c", include_str!("gui/msgbox.c")),
    ("stubs.c", include_str!("gui/stubs.c")),
    ("api.c", include_str!("gui/api.c")),
    ("api_gdi.c", include_str!("gui/api_gdi.c")),
    ("comctl.c", include_str!("gui/comctl.c")),
    ("comctl_imagelist.c", include_str!("gui/comctl_imagelist.c")),
    ("comctl_tree.c", include_str!("gui/comctl_tree.c")),
    ("comctl_bars.c", include_str!("gui/comctl_bars.c")),
    ("comctl_tips.c", include_str!("gui/comctl_tips.c")),
    ("comctl_list.c", include_str!("gui/comctl_list.c")),
    ("comctl_tool.c", include_str!("gui/comctl_tool.c")),
    ("user2.c", include_str!("gui/user2.c")),
    ("shell2.c", include_str!("gui/shell2.c")),
    ("ole_dnd.c", include_str!("gui/ole_dnd.c")),
    ("gdiplus.c", include_str!("gui/gdiplus.c")),
    ("gdiplus_draw.c", include_str!("gui/gdiplus_draw.c")),
    ("print.c", include_str!("gui/print.c")),
    ("dde.c", include_str!("gui/dde.c")),
    ("inet.c", include_str!("gui/inet.c")),
    ("ole_stream.c", include_str!("gui/ole_stream.c")),
];

/// The 32-bit side of the GUI glue (`gui/x86.c`): message and structure thunks and the
/// hand-written x86 adapters. Emitted for x86 guests after the x86 runtime it builds on.
pub const GUI_X86_C: &str = include_str!("gui/x86.c");

/// Appends the x86 part of the GUI glue.
pub fn emit_gui_x86(out: &mut String) {
    out.push_str(
        "
/* ---- gui/x86.c ---- */
",
    );
    out.push_str(GUI_X86_C);
}

/// Every lowering whose x86 adapter `gui/x86.c` writes by hand: the first argument of an
/// `RT_X86_GUI_ADAPTER(name)` or `RT_X86_GUI_ADAPTER_<kind>(name, ...)`.
#[cfg(test)]
pub fn x86_adapters_defined() -> std::collections::BTreeSet<String> {
    let mut set = std::collections::BTreeSet::new();
    for (i, _) in GUI_X86_C.match_indices("RT_X86_GUI_ADAPTER") {
        let rest = &GUI_X86_C[i + "RT_X86_GUI_ADAPTER".len()..];
        let rest = rest.trim_start_matches(|c: char| c.is_ascii_alphanumeric() || c == '_');
        if let Some(arg) = rest.strip_prefix("(rt_api_") {
            let end = arg.find([')', ',']).unwrap_or(arg.len());
            set.insert(format!("rt_api_{}", &arg[..end]));
        }
    }
    set
}

/// Appends the GUI glue. It comes after the system glue it builds on (kernel objects,
/// resources, the heap).
pub fn emit_gui_runtime(out: &mut String) {
    out.push_str(GUI_COORDS_C);
    for (name, src) in GUI_SOURCES {
        out.push_str("\n/* ---- gui/");
        out.push_str(name);
        out.push_str(" ---- */\n");
        out.push_str(src);
    }
}

/// Every lowering the GUI glue defines with `RT_GUI_API(name)`.
pub fn defined_symbols() -> &'static std::collections::BTreeSet<String> {
    static SET: std::sync::OnceLock<std::collections::BTreeSet<String>> =
        std::sync::OnceLock::new();
    SET.get_or_init(|| {
        let mut set = std::collections::BTreeSet::new();
        for (_, src) in GUI_SOURCES {
            for (i, _) in src.match_indices("RT_GUI_API(rt_api_") {
                let rest = &src[i + "RT_GUI_API(".len()..];
                if let Some(end) = rest.find(')') {
                    set.insert(rest[..end].to_string());
                }
            }
        }
        set
    })
}

/// Whether the GUI glue defines lowering `sym` itself.
pub fn defines(sym: &str) -> bool {
    defined_symbols().contains(sym)
}

/// Lowerings the GUI glue defines in place of another family's version when an app has
/// windows: MessageBox becomes a modal dialog instead of a standalone alert.
pub const GUI_OVERRIDES: &[&str] = &["rt_api_message_box_a", "rt_api_message_box_w"];

#[cfg(test)]
mod tests {
    use super::GUI_COORDS_C;
    use std::process::Command;

    /// Compiles the coordinate helpers into a small C program and checks real cases: a
    /// window at Windows (120, 120) must land 120 pt below the top of the visible area,
    /// not 120 pt above the bottom of the screen.
    #[test]
    fn windows_coordinates_flip_to_appkit_and_back() {
        let dir = std::env::temp_dir().join(format!("rosettost-coords-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let src = dir.join("coords.c");
        let bin = dir.join("coords");
        let program = format!(
            r#"#include <stdint.h>
#include <stdio.h>
{GUI_COORDS_C}
static int fails = 0;
static void expect(const char *what, double got, double want) {{
    if (got != want) {{ printf("%s: got %g, want %g\n", what, got, want); fails++; }}
}}
int main(void) {{
    /* 1440x900 screen with a 25 pt menu bar on top and a 70 pt Dock at the bottom. */
    RtGuiRect area = {{ 0, 70, 1440, 805 }};
    RtGuiRect f = rt_gui_frame_from_win(area, 120, 120, 420, 268);
    expect("frame.x", f.x, 120);
    expect("frame.y", f.y, 875 - 120 - 268);
    expect("frame top", f.y + f.h, 875 - 120);
    int32_t rc[4];
    rt_gui_win_rect_from_frame(area, f, rc);
    expect("left", rc[0], 120); expect("top", rc[1], 120);
    expect("right", rc[2], 540); expect("bottom", rc[3], 388);
    /* Dock on the left: x is measured from the visible area's left edge. */
    RtGuiRect left_dock = {{ 64, 0, 1376, 875 }};
    f = rt_gui_frame_from_win(left_dock, 0, 0, 300, 200);
    expect("left dock frame.x", f.x, 64);
    expect("left dock frame.y", f.y, 675);
    /* A frame AppKit placed at a fractional point rounds to the nearest pixel. */
    RtGuiRect moved = {{ 200.4, 300.6, 640, 480 }};
    rt_gui_win_rect_from_frame(area, moved, rc);
    expect("rounded left", rc[0], 200); expect("rounded top", rc[1], 94);
    return fails;
}}
"#
        );
        std::fs::write(&src, program).unwrap();
        let cc = Command::new("clang")
            .arg("-Wall")
            .arg("-Werror")
            .arg("-Wno-unused-function")
            .arg("-o")
            .arg(&bin)
            .arg(&src)
            .output()
            .expect("clang is required to build Rosettost output");
        assert!(
            cc.status.success(),
            "{}",
            String::from_utf8_lossy(&cc.stderr)
        );
        let run = Command::new(&bin).output().unwrap();
        let _ = std::fs::remove_dir_all(&dir);
        assert!(
            run.status.success(),
            "{}",
            String::from_utf8_lossy(&run.stdout)
        );
    }

    /// Every catalog symbol is defined by the glue, and the glue defines nothing the catalog
    /// leaves out (a lowering nobody can import is dead code, or a missing catalog line).
    #[test]
    fn catalog_and_glue_agree() {
        let defined = super::defined_symbols();
        let listed: std::collections::BTreeSet<String> = rosettost_ir::gui_lowering_symbols()
            .into_iter()
            .map(String::from)
            .collect();
        let missing: Vec<_> = listed.difference(defined).collect();
        let unlisted: Vec<_> = defined
            .difference(&listed)
            .filter(|s| !super::GUI_OVERRIDES.contains(&s.as_str()))
            .collect();
        assert!(
            missing.is_empty(),
            "catalog symbols with no RT_GUI_API: {missing:?}"
        );
        assert!(
            unlisted.is_empty(),
            "RT_GUI_API lowerings not in gui_catalog.txt: {unlisted:?}"
        );
    }

    /// A module importing every GUI lowering, for the compile checks.
    fn module_with_every_gui_lowering(
        arch: rosettost_pe::Architecture,
    ) -> rosettost_ir::TranslatedModule {
        use rosettost_ir::{
            CompatibilityReport, Feature, LiftedFunction, ResolvedImport, TranslatedModule,
        };
        use rosettost_pe::{Architecture, Subsystem};
        use std::collections::BTreeSet;
        let mut iat_lowerings = std::collections::BTreeMap::new();
        for (i, sym) in rosettost_ir::gui_lowering_symbols().into_iter().enumerate() {
            iat_lowerings.insert(
                0x3000 + 8 * i as u32,
                ResolvedImport {
                    dll: "user32.dll".to_string(),
                    symbol: sym.to_string(),
                    lowering_symbol: sym.to_string(),
                    is_stub: false,
                    macos_equivalent: String::new(),
                },
            );
        }
        let features: BTreeSet<Feature> = [
            Feature::GuiWindowing,
            Feature::SyncPrimitives,
            Feature::SystemInfo,
            Feature::Heap,
            Feature::FileIo,
            Feature::ProcessEnv,
            Feature::Registry,
            Feature::StdIoHandles,
        ]
        .into_iter()
        .collect();
        let image_base = if arch == Architecture::X86 {
            0x40_0000
        } else {
            0x1_4000_0000
        };
        TranslatedModule {
            app_name: "gui".to_string(),
            architecture: arch,
            subsystem: Subsystem::WindowsGui,
            image_base,
            entry_point_rva: 0x1000,
            virtual_image: vec![0; 16],
            relocations: Vec::new(),
            loaded_modules: Vec::new(),
            functions: vec![LiftedFunction {
                rva: 0x1000,
                name: "fn_1000".to_string(),
                body_statements: vec!["return;".to_string()],
                label_rvas: Vec::new(),
                resume_points: Vec::new(),
                resumable: false,
            }],
            iat_lowerings,
            dynamic_lowerings: Vec::new(),
            iat_patches: Default::default(),
            required_features: features.clone(),
            resumable: false,
            report: CompatibilityReport {
                architecture: arch,
                architecture_supported: true,
                subsystem: Subsystem::WindowsGui,
                is_dll: false,
                is_dotnet: false,
                packer: None,
                packed_module: None,
                is_go: false,
                go_module: None,
                go_without_table: false,
                go_without_table_module: None,
                relocs_stripped: false,
                relocs_stripped_unsupported: false,
                has_tls: false,
                has_delay_imports: false,
                entry_point_executable: true,
                entry_point_rva: 0x1000,
                total_imports: 0,
                supported_imports: 0,
                unsupported_imports: Vec::new(),
                supported_details: Vec::new(),
                required_features: features,
                companion_dlls: Vec::new(),
                warnings: Vec::new(),
            },
        }
    }

    fn assert_compiles(module: &rosettost_ir::TranslatedModule, src: &str, what: &str) {
        use std::io::Write as _;
        use std::process::Stdio;
        let mut clang = Command::new("clang")
            .args([
                "-fsyntax-only",
                "-Wall",
                "-Werror",
                "-Wno-unused-function",
                "-Wno-unused-variable",
                "-Wno-unused-label",
                "-Wno-unused-but-set-variable",
            ])
            .args(crate::syntax_check_args(module))
            .arg("-")
            .stdin(Stdio::piped())
            .stderr(Stdio::piped())
            .spawn()
            .expect("clang is required to build Rosettost output");
        clang
            .stdin
            .take()
            .unwrap()
            .write_all(src.as_bytes())
            .unwrap();
        let out = clang.wait_with_output().unwrap();
        assert!(
            out.status.success(),
            "{what} does not compile:\n{}",
            String::from_utf8_lossy(&out.stderr)
        );
    }

    /// The GUI glue, with every lowering imported, compiles warning-free for both 64-bit
    /// guest architectures (as Objective-C on macOS, as C elsewhere).
    #[test]
    fn gui_glue_compiles_for_64_bit_guests() {
        for arch in [
            rosettost_pe::Architecture::X64,
            rosettost_pe::Architecture::Arm64,
        ] {
            let module = module_with_every_gui_lowering(arch);
            let src = crate::emit_c_source(&module);
            assert_compiles(&module, &src, &format!("{arch:?} GUI glue"));
        }
    }

    /// Every x86 GUI adapter, generated from its signature or written by hand in gui/x86.c,
    /// compiles with the GUI glue for a 32-bit guest, and every `!:` signature has its
    /// hand-written adapter (and no other lowering does).
    #[test]
    fn every_x86_gui_adapter_compiles() {
        let module = module_with_every_gui_lowering(rosettost_pe::Architecture::X86);
        let src = crate::emit_c_source(&module);
        let missing: Vec<&str> = rosettost_ir::gui_lowering_symbols()
            .into_iter()
            .filter(|s| rosettost_ir::is_x86_supported_lowering(s))
            .filter(|s| src.contains(&format!("missing x86 adapter for {s}\"")))
            .collect();
        assert!(
            missing.is_empty(),
            "supported x86 GUI lowerings without an adapter: {missing:?}"
        );
        let glue: std::collections::BTreeSet<String> = rosettost_ir::x86_gui_glue_adapters()
            .into_iter()
            .map(String::from)
            .collect();
        assert_eq!(
            glue,
            super::x86_adapters_defined(),
            "`!:` signatures and RT_X86_GUI_ADAPTER definitions differ"
        );
        assert_compiles(&module, &src, "the x86 GUI glue with every adapter");
    }
}
