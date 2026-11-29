//! Catalog of the Win32 GUI APIs (user32, gdi32, gdiplus, msimg32, comctl32, comdlg32, imm32,
//! uxtheme and the GUI parts of shell32) lowered by the GUI glue in `rosettost-codegen/src/gui`.
//!
//! The table is `gui_catalog.txt`: one `<dll> <export> <lowering symbol>` line per export, with
//! `#<n>` for exports only reachable by ordinal. Every entry needs the `GuiWindowing` feature.
//! A codegen test checks that each symbol is defined by the glue and that the glue defines no
//! lowering the table leaves out.

use crate::{ApiSpec, Feature, LoweringKind};
use std::collections::HashMap;
use std::sync::OnceLock;

const TABLE: &str = include_str!("gui_catalog.txt");

struct Entry {
    canonical_id: &'static str,
    symbol: &'static str,
}

fn table() -> &'static HashMap<(&'static str, &'static str), Entry> {
    static MAP: OnceLock<HashMap<(&'static str, &'static str), Entry>> = OnceLock::new();
    MAP.get_or_init(|| {
        let mut map = HashMap::new();
        for line in TABLE.lines() {
            let line = line.trim();
            if line.is_empty() || line.starts_with('#') {
                continue;
            }
            let mut parts = line.split_whitespace();
            let (Some(dll), Some(name), Some(symbol)) = (parts.next(), parts.next(), parts.next())
            else {
                continue;
            };
            // winspool.drv keeps its extension; the others are .dll
            let dll_full: &'static str = if dll.contains('.') {
                Box::leak(dll.to_string().into_boxed_str())
            } else {
                Box::leak(format!("{dll}.dll").into_boxed_str())
            };
            let canonical_id: &'static str = Box::leak(format!("{dll}!{name}").into_boxed_str());
            map.insert(
                (dll_full, name),
                Entry {
                    canonical_id,
                    symbol,
                },
            );
        }
        map
    })
}

/// The export names of this catalog.
pub(crate) fn entry_names() -> impl Iterator<Item = &'static str> {
    table().keys().map(|&(_, name)| name)
}

/// The catalog entry for `dll!name` (`dll` lowercase with its `.dll` suffix).
pub(crate) fn lookup(dll: &str, name: &str) -> Option<ApiSpec> {
    let e = table().get(&(dll, name))?;
    Some(ApiSpec {
        canonical_id: e.canonical_id,
        kind: LoweringKind::MinimalGlue,
        feature: Some(Feature::GuiWindowing),
        macos_equivalent: macos_equivalent(dll),
        lowering_symbol: e.symbol,
    })
}

/// The name of an export only reachable by ordinal (comctl32's subclassing and string
/// helpers, shell32's drag-and-drop ones), as the table spells it: `#<ordinal>`.
pub(crate) fn ordinal_name(dll: &str, ord: u16) -> Option<&'static str> {
    let key = format!("#{ord}");
    table()
        .iter()
        .find(|((d, n), _)| *d == dll && *n == key)
        .map(|((_, n), _)| *n)
}

fn macos_equivalent(dll: &str) -> &'static str {
    match dll {
        "user32.dll" => "Rosettost window manager on NSWindow / NSView",
        "gdi32.dll" | "msimg32.dll" => "GDI rasterizer into Windows-layout surfaces, CoreText text",
        "comctl32.dll" => "common controls drawn by built-in window procedures",
        "comdlg32.dll" => "NSOpenPanel / NSSavePanel / NSFontPanel / NSColorPanel",
        "imm32.dll" => "NSTextInputClient",
        "uxtheme.dll" | "dwmapi.dll" => "classic (unthemed) drawing",
        "gdiplus.dll" => "CoreGraphics drawing, ImageIO codecs, CoreText glyphs",
        "winspool.drv" => "no printers: the documented failures",
        "wininet.dll" => "NSURLSession",
        "uiautomationcore.dll" => "no UI Automation clients on macOS",
        _ => "Rosettost GUI glue",
    }
}

/// Every lowering symbol in the catalog.
pub fn gui_lowering_symbols() -> Vec<&'static str> {
    let mut v: Vec<&'static str> = table().values().map(|e| e.symbol).collect();
    v.sort_unstable();
    v.dedup();
    v
}
