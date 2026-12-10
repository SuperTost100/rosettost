//! Lists the `(dll, name)` patterns of the `match` in `lookup_api` (src/lib.rs), so the
//! converter can enumerate every API name it lowers (`api_names`). The other catalogs are
//! tables already; this one is a `match`, which code can't list at run time.

use std::fmt::Write as _;

fn main() {
    println!("cargo:rerun-if-changed=src/lib.rs");
    let src = std::fs::read_to_string("src/lib.rs").expect("reading src/lib.rs");
    let start = src
        .find("pub fn lookup_api(")
        .expect("lookup_api in src/lib.rs");
    let body = &src[start..];
    let body = &body[body
        .find("match (dll, name) {")
        .expect("the match in lookup_api")..];
    let end = body
        .find("\n        _ => None,")
        .expect("the end of the match");
    let body = &body[..end];

    let mut pairs: Vec<(String, String)> = Vec::new();
    let mut lines = body.lines().skip(1).peekable();
    while let Some(line) = lines.next() {
        // An arm's pattern starts at the arm indentation and ends at `=>`, maybe lines later.
        if !line.starts_with("        (") {
            continue;
        }
        let mut pat = line.to_string();
        while !pat.contains("=>") {
            match lines.next() {
                Some(l) => pat.push_str(l),
                None => break,
            }
        }
        let pat = &pat[..pat.find("=>").unwrap_or(pat.len())];
        let inner = pat.trim().trim_start_matches('(').trim_end_matches(')');
        let Some((dlls, names)) = split_top_level_comma(inner) else {
            continue;
        };
        let (Some(dlls), Some(names)) = (literals(dlls), literals(names)) else {
            // An arm with a binding (`("crt", other)`) lists no names.
            continue;
        };
        for d in &dlls {
            for n in &names {
                pairs.push((d.clone(), n.clone()));
            }
        }
    }
    assert!(
        pairs.len() > 100,
        "found only {} names in lookup_api",
        pairs.len()
    );

    let mut out = String::from("pub(crate) const CORE_API_NAMES: &[(&str, &str)] = &[\n");
    for (d, n) in &pairs {
        writeln!(out, "    ({d:?}, {n:?}),").unwrap();
    }
    out.push_str("];\n");
    let path = std::path::Path::new(&std::env::var("OUT_DIR").unwrap()).join("core_api_names.rs");
    std::fs::write(path, out).expect("writing core_api_names.rs");
}

/// Splits `a, b` at the comma outside string literals.
fn split_top_level_comma(s: &str) -> Option<(&str, &str)> {
    let mut in_str = false;
    for (i, ch) in s.char_indices() {
        match ch {
            '"' => in_str = !in_str,
            ',' if !in_str => return Some((&s[..i], &s[i + 1..])),
            _ => {}
        }
    }
    None
}

/// The string literals of `"a" | "b"`, or `None` when the alternative is anything else.
fn literals(s: &str) -> Option<Vec<String>> {
    let s = s.trim().trim_end_matches(',').trim();
    let mut out = Vec::new();
    for alt in s.split('|') {
        let alt = alt.trim();
        let lit = alt.strip_prefix('"')?.strip_suffix('"')?;
        if lit.contains('"') || lit.contains('\\') {
            return None;
        }
        out.push(lit.to_string());
    }
    (!out.is_empty()).then_some(out)
}
