//! Exception support in the ARM64 lifter.
//!
//! As on x64 (see `x64/eh.rs`), exceptions continue at addresses normal control flow never
//! reaches: `__except` blocks, C++ catch continuations and GCC landing pads. They are found in
//! the language-specific data of the `.xdata` records, whose formats (scope tables, `FuncInfo`,
//! `FuncInfo4`, GCC's LSDA) are the same as on x64 and share its parsers. Catch funclets return
//! their continuation in x0, formed with ADR or ADRP+ADD into the parent function; the lifter
//! collects those while decoding.

use crate::x64::eh::{EhData, parse_fh3, parse_fh4, parse_lsda, parse_scope_table, read_u32};
use rosettost_pe::PeFile;
use std::collections::{BTreeMap, BTreeSet};

/// What the unwind data of an ARM64 module says about exception control flow.
#[derive(Default, Debug)]
pub(crate) struct EhTables {
    /// `.pdata` function start -> end, for every record with a known length.
    pub ranges: BTreeMap<u32, u32>,
    /// Resume targets, keyed by the start of the `.pdata` function that contains them.
    pub resume: BTreeMap<u32, BTreeSet<u32>>,
    /// Code only reached through exception tables or the dispatcher: language handlers,
    /// filters, `__finally` blocks, catch funclets and unwind actions.
    pub roots: BTreeSet<u32>,
    /// Starts of the `.pdata` functions whose `.xdata` names a language handler.
    pub with_handler: BTreeSet<u32>,
}

impl EhTables {
    /// The `.pdata` function strictly containing `rva` (not at its start), when that function
    /// has a language handler: an address formed there is a catch continuation.
    pub(crate) fn handler_function_around(&self, rva: u32) -> Option<u32> {
        let (&lo, &hi) = self.ranges.range(..=rva).next_back()?;
        (rva > lo && rva < hi && self.with_handler.contains(&lo)).then_some(lo)
    }
}

/// The `.xdata` header fields this module needs: the function length in bytes and, when the
/// X bit is set, the RVA of the exception handler RVA (the handler data follows it).
fn xdata_layout(pe: &PeFile, xdata: u32) -> Option<(u32, Option<u32>)> {
    let h = read_u32(pe, xdata)?;
    let len = (h & 0x3_ffff) * 4;
    let has_x = (h >> 20) & 1 != 0;
    let e = (h >> 21) & 1 != 0;
    let mut epilogs = (h >> 22) & 0x1f;
    let mut words = (h >> 27) & 0x1f;
    let mut p = xdata.checked_add(4)?;
    if epilogs == 0 && words == 0 {
        let ext = read_u32(pe, p)?;
        epilogs = ext & 0xffff;
        words = (ext >> 16) & 0xff;
        p = p.checked_add(4)?;
    }
    if !e {
        p = p.checked_add(4 * epilogs)?;
    }
    let handler_at = p.checked_add(4 * words)?;
    Some((len, has_x.then_some(handler_at)))
}

pub(crate) fn scan(pe: &PeFile) -> EhTables {
    let mut t = EhTables::default();
    let mut handlers: Vec<(u32, u32)> = Vec::new(); // (function start, handler RVA's RVA)
    for rf in &pe.runtime_functions {
        match rf.unwind_rva & 3 {
            0 => {
                let Some((len, handler_at)) = xdata_layout(pe, rf.unwind_rva) else {
                    continue;
                };
                t.ranges
                    .insert(rf.begin_rva, rf.begin_rva.saturating_add(len));
                if let Some(at) = handler_at {
                    handlers.push((rf.begin_rva, at));
                }
            }
            1 | 2 => {
                t.ranges.insert(rf.begin_rva, rf.end_rva);
            }
            _ => {}
        }
    }
    for (begin, at) in handlers {
        let Some(handler) = read_u32(pe, at) else {
            continue;
        };
        let hi = t.ranges[&begin];
        t.with_handler.insert(begin);
        if is_code(pe, handler) {
            t.roots.insert(handler);
        }
        let data = at + 4;
        let mut found = EhData::default();
        let parsed = parse_fh3(pe, data, &mut found)
            || parse_lsda(pe, data, begin, begin, hi, &mut found)
            || parse_scope_table(pe, data, begin, hi, &mut found)
            || parse_fh4(pe, data, begin, &mut found);
        if !parsed {
            continue;
        }
        t.roots
            .extend(found.roots.into_iter().filter(|&r| is_code(pe, r)));
        for target in found.targets {
            if let Some((&flo, &fhi)) = t.ranges.range(..=target).next_back()
                && target > flo
                && target < fhi
                && target & 3 == 0
            {
                t.resume.entry(flo).or_default().insert(target);
            }
        }
    }
    t
}

fn is_code(pe: &PeFile, rva: u32) -> bool {
    rva & 3 == 0 && crate::x64::eh::is_exec(pe, rva)
}

/// The C statement for a `BRK #imm` at `rva`. Windows raises EXCEPTION_BREAKPOINT for
/// `__debugbreak` (0xF000), STATUS_ASSERTION_FAILURE for 0xF001, STATUS_INTEGER_DIVIDE_BY_ZERO
/// for the divide check MSVC emits (0xF004), and ends the process without handlers for
/// `__fastfail` (0xF003). The context's Pc is the BRK itself, so a handler that continues
/// execution steps over it by adding 4.
pub(crate) fn brk_stmt(rva: u32, imm: u32, labels: &[u32]) -> String {
    let code = match imm {
        0xF003 => return format!("rt_eh_fast_fail(c, _mod_base + 0x{rva:x}ULL);"),
        0xF001 => "0xC0000420u",
        0xF004 => "0xC0000094u",
        _ => "0x80000003u",
    };
    let nparams = if code == "0x80000003u" { 1 } else { 0 };
    crate::x64::eh::fault_stmt(rva, labels, code, nparams, ("0", "0"), false)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn brk_immediates_raise_the_windows_codes() {
        assert!(brk_stmt(0x1000, 0xF000, &[0x1000, 0x1004]).contains("0x80000003u"));
        assert!(brk_stmt(0x1000, 0xF004, &[]).contains("0xC0000094u"));
        assert!(brk_stmt(0x1000, 0xF003, &[]).starts_with("rt_eh_fast_fail("));
        let s = brk_stmt(0x1000, 0xF000, &[0x1004]);
        assert!(
            s.contains("goto L_1004;") && !s.contains("goto L_1000;"),
            "{s}"
        );
    }
}
