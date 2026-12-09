//! Exception support in the x64 lifter.
//!
//! Exceptions resume guest code at addresses that normal control flow never reaches: GCC landing
//! pads, `__except` blocks and C++ catch continuations. This module finds them in the unwind
//! data so the lifter decodes them, and emits the native jump point a lifted function needs to
//! be resumed at one of them while its C frame is still live (see `eh/header.h` in codegen).
//!
//! The language-specific data that follows a handler RVA in UNWIND_INFO has no type tag, so each
//! format is recognised by its shape and only accepted when every address it holds lands where
//! the format says it must:
//! - MSVC `__C_specific_handler` scope tables (`__try`/`__except`/`__finally`),
//! - MSVC C++ `FuncInfo` (`__CxxFrameHandler3`, magic 0x1993052x) and the compressed
//!   `FuncInfo4` (`__CxxFrameHandler4`),
//! - GCC's LSDA (`__gxx_personality_seh0`),
//! - Free Pascal's scope tables (`__FPC_specific_handler`).
//!
//! Catch funclets return their continuation address in rax with a RIP-relative `lea` into the
//! parent function; the lifter collects those separately (`interior_refs` in x64.rs).

use rosettost_pe::PeFile;
use std::collections::{BTreeMap, BTreeSet};

const UNW_FLAG_EHANDLER: u8 = 1;
const UNW_FLAG_UHANDLER: u8 = 2;
const UNW_FLAG_CHAININFO: u8 = 4;

/// What the unwind data of a module says about exception control flow.
#[derive(Default, Debug)]
pub(crate) struct EhTables {
    /// Resume targets, keyed by the start of the .pdata function (after merging chained
    /// fragments) that contains them.
    pub resume: BTreeMap<u32, BTreeSet<u32>>,
    /// Code only reached through exception tables or the dispatcher: language handlers,
    /// filters, `__finally` blocks, catch funclets and unwind actions.
    pub roots: BTreeSet<u32>,
    /// Starts of the .pdata functions whose unwind info names a language handler.
    pub with_handler: BTreeSet<u32>,
}

/// The .pdata function (merged range) containing `rva`.
pub(crate) fn pdata_root(pdata_ranges: &BTreeMap<u32, u32>, rva: u32) -> Option<(u32, u32)> {
    let (&lo, &hi) = pdata_ranges.range(..=rva).next_back()?;
    (rva < hi).then_some((lo, hi))
}

pub(crate) fn scan(pe: &PeFile, pdata_ranges: &BTreeMap<u32, u32>) -> EhTables {
    let mut t = EhTables::default();
    for rf in &pe.runtime_functions {
        if rf.unwind_rva & 1 != 0 {
            continue;
        }
        let Some(hdr) = pe.read_bytes_at_rva(rf.unwind_rva, 4) else {
            continue;
        };
        let flags = hdr[0] >> 3;
        if flags & UNW_FLAG_CHAININFO != 0 || flags & (UNW_FLAG_EHANDLER | UNW_FLAG_UHANDLER) == 0 {
            continue;
        }
        let count = u32::from(hdr[2]);
        let handler_at = rf.unwind_rva + 4 + 2 * ((count + 1) & !1);
        let Some(handler) = read_u32(pe, handler_at) else {
            continue;
        };
        let Some((lo, hi)) = pdata_root(pdata_ranges, rf.begin_rva) else {
            continue;
        };
        t.with_handler.insert(lo);
        if is_exec(pe, handler) {
            t.roots.insert(handler);
        }
        let data = handler_at + 4;
        let mut found = EhData::default();
        let parsed = parse_fh3(pe, data, &mut found)
            || parse_lsda(pe, data, rf.begin_rva, lo, hi, &mut found)
            || parse_scope_table(pe, data, lo, hi, &mut found)
            || parse_fh4(pe, data, rf.begin_rva, &mut found)
            || parse_fpc_scopes(pe, data, lo, hi, &mut found);
        if !parsed {
            continue;
        }
        t.roots
            .extend(found.roots.into_iter().filter(|&r| is_exec(pe, r)));
        for target in found.targets {
            if let Some((flo, fhi)) = pdata_root(pdata_ranges, target)
                && target > flo
                && target < fhi
            {
                t.resume.entry(flo).or_default().insert(target);
            }
        }
    }
    t
}

#[derive(Default)]
pub(crate) struct EhData {
    pub(crate) roots: Vec<u32>,
    pub(crate) targets: Vec<u32>,
}

pub(crate) fn read_u32(pe: &PeFile, rva: u32) -> Option<u32> {
    pe.read_bytes_at_rva(rva, 4)
        .map(|b| u32::from_le_bytes(b.try_into().unwrap()))
}

pub(crate) fn is_exec(pe: &PeFile, rva: u32) -> bool {
    pe.section_containing_rva(rva)
        .is_some_and(|s| s.executable && pe.rva_to_offset(rva).is_some())
}

fn is_data(pe: &PeFile, rva: u32) -> bool {
    rva != 0 && pe.rva_to_offset(rva).is_some()
}

/// `__C_specific_handler`'s SCOPE_TABLE: a count, then `{ Begin, End, Handler, JumpTarget }`.
/// Handler is a filter or `__finally` RVA, or 1 for `__except(EXCEPTION_EXECUTE_HANDLER)`;
/// JumpTarget is the `__except` block, or 0 for a `__finally`.
pub(crate) fn parse_scope_table(
    pe: &PeFile,
    data: u32,
    lo: u32,
    hi: u32,
    out: &mut EhData,
) -> bool {
    let Some(count) = read_u32(pe, data) else {
        return false;
    };
    if count == 0 || count > 1024 {
        return false;
    }
    let mut roots = Vec::new();
    let mut targets = Vec::new();
    for i in 0..count {
        let e = data + 4 + 16 * i;
        let (Some(begin), Some(end), Some(handler), Some(target)) = (
            read_u32(pe, e),
            read_u32(pe, e + 4),
            read_u32(pe, e + 8),
            read_u32(pe, e + 12),
        ) else {
            return false;
        };
        if begin < lo || begin >= end || end > hi {
            return false;
        }
        if target != 0 {
            if target <= lo || target >= hi {
                return false;
            }
            targets.push(target);
        }
        if handler != 1 {
            if !is_exec(pe, handler) {
                return false;
            }
            roots.push(handler);
        } else if target == 0 {
            return false;
        }
    }
    out.roots.extend(roots);
    out.targets.extend(targets);
    true
}

/// Free Pascal's scope table (`rtl/win64/seh64.inc`): a count, then `{ Typ, Start, End, Handler }`.
/// Typ 0 is a `finally` (Handler is the finally procedure), 1 a catch-all `except` (resumes at
/// End; Handler is the end of the except block), 2 an implicit finally (Handler runs, then the
/// handler resumes at End) and anything else the RVA of a filter list
/// `{ count, { ClassRva or -1, HandlerRva }... }` whose handlers are the resume targets.
pub(crate) fn parse_fpc_scopes(pe: &PeFile, data: u32, lo: u32, hi: u32, out: &mut EhData) -> bool {
    let Some(count) = read_u32(pe, data) else {
        return false;
    };
    if count == 0 || count > 1024 {
        return false;
    }
    let in_fn = |rva: u32| rva > lo && rva < hi;
    let mut roots = Vec::new();
    let mut targets = Vec::new();
    for i in 0..count {
        let e = data + 4 + 16 * i;
        let (Some(typ), Some(start), Some(end), Some(handler)) = (
            read_u32(pe, e),
            read_u32(pe, e + 4),
            read_u32(pe, e + 8),
            read_u32(pe, e + 12),
        ) else {
            return false;
        };
        if start < lo || start >= end || !in_fn(end) {
            return false;
        }
        match typ {
            0 | 2 => {
                if !is_exec(pe, handler) {
                    return false;
                }
                roots.push(handler);
                if typ == 2 {
                    targets.push(end);
                }
            }
            1 => {
                if handler < end || handler > hi {
                    return false;
                }
                targets.push(end);
            }
            filters => {
                // The list may sit in an executable section (.rdata merged into .text); its
                // entries are what tells it apart from other handler data.
                let Some(n) = read_u32(pe, filters) else {
                    return false;
                };
                if n == 0 || n > 256 {
                    return false;
                }
                for k in 0..n {
                    let (Some(class), Some(h)) = (
                        read_u32(pe, filters + 4 + 8 * k),
                        read_u32(pe, filters + 8 + 8 * k),
                    ) else {
                        return false;
                    };
                    let class_ok = class == u32::MAX || pe.section_containing_rva(class).is_some();
                    if !class_ok || !in_fn(h) {
                        return false;
                    }
                    targets.push(h);
                }
            }
        }
    }
    out.roots.extend(roots);
    out.targets.extend(targets);
    true
}

/// MSVC's C++ `FuncInfo` (x64): the handler data holds its RVA. Catch funclets and unwind
/// actions are code only the frame handler calls. Continuations come from the funclets' `lea`.
pub(crate) fn parse_fh3(pe: &PeFile, data: u32, out: &mut EhData) -> bool {
    let Some(fi) = read_u32(pe, data) else {
        return false;
    };
    let Some(magic) = read_u32(pe, fi) else {
        return false;
    };
    if !(0x1993_0520..=0x1993_0522).contains(&magic) {
        return false;
    }
    let (Some(max_state), Some(unwind_map), Some(n_try), Some(try_map)) = (
        read_u32(pe, fi + 4),
        read_u32(pe, fi + 8),
        read_u32(pe, fi + 12),
        read_u32(pe, fi + 16),
    ) else {
        return false;
    };
    for s in 0..max_state.min(1 << 16) {
        if let Some(action) = read_u32(pe, unwind_map.wrapping_add(8 * s + 4))
            && action != 0
        {
            out.roots.push(action);
        }
    }
    for t in 0..n_try.min(1 << 12) {
        let e = try_map.wrapping_add(20 * t);
        let (Some(n_catch), Some(handlers)) = (read_u32(pe, e + 12), read_u32(pe, e + 16)) else {
            break;
        };
        for h in 0..n_catch.min(1 << 10) {
            if let Some(funclet) = read_u32(pe, handlers.wrapping_add(20 * h + 12)) {
                out.roots.push(funclet);
            }
        }
    }
    true
}

/// A byte cursor over guest memory for the variable-length encodings.
struct Cursor<'a> {
    pe: &'a PeFile,
    rva: u32,
}

impl Cursor<'_> {
    fn u8(&mut self) -> Option<u8> {
        let b = self.pe.read_bytes_at_rva(self.rva, 1)?[0];
        self.rva += 1;
        Some(b)
    }
    fn u32(&mut self) -> Option<u32> {
        let v = read_u32(self.pe, self.rva)?;
        self.rva += 4;
        Some(v)
    }
    fn uleb(&mut self) -> Option<u64> {
        let mut v = 0u64;
        for shift in (0..64).step_by(7) {
            let b = self.u8()?;
            v |= u64::from(b & 0x7f) << shift;
            if b & 0x80 == 0 {
                return Some(v);
            }
        }
        None
    }
    /// FH4's compressed unsigned: the low bits of the first byte give the length (1 to 5
    /// bytes) and the value is the little-endian number above them.
    fn fh4_unsigned(&mut self) -> Option<u32> {
        let first = self.u8()?;
        let len = match first & 0x0f {
            0xf => 5,
            n if n & 1 == 0 => 1,
            n if n & 3 == 1 => 2,
            n if n & 7 == 3 => 3,
            _ => 4,
        };
        if len == 5 {
            return self.u32();
        }
        let mut raw = u64::from(first);
        for i in 1..len {
            raw |= u64::from(self.u8()?) << (8 * i);
        }
        Some((raw >> len) as u32)
    }
    /// A DW_EH_PE_* encoded value: only the forms GCC uses in SEH call-site tables.
    fn dwarf(&mut self, enc: u8) -> Option<u64> {
        match enc & 0x0f {
            0x01 => self.uleb(),
            0x02 => {
                let lo = self.u8()?;
                let hi = self.u8()?;
                Some(u64::from(u16::from_le_bytes([lo, hi])))
            }
            0x03 | 0x0b => self.u32().map(u64::from),
            _ => None,
        }
    }
}

/// GCC's LSDA, which `__gxx_personality_seh0` reads from the handler data: a header, then a
/// call-site table whose landing pads are offsets from the function start.
pub(crate) fn parse_lsda(
    pe: &PeFile,
    data: u32,
    fn_begin: u32,
    lo: u32,
    hi: u32,
    out: &mut EhData,
) -> bool {
    let mut c = Cursor { pe, rva: data };
    let parse = |c: &mut Cursor| -> Option<Vec<u32>> {
        if c.u8()? != 0xff {
            return None; // LPStart is always omitted (the function start) in GCC output
        }
        if c.u8()? != 0xff {
            c.uleb()?;
        }
        let cs_enc = c.u8()?;
        if !matches!(cs_enc, 0x01 | 0x02 | 0x03 | 0x0b) {
            return None;
        }
        let len = c.uleb()?;
        if len > 1 << 20 {
            return None;
        }
        let end = c.rva.checked_add(len as u32)?;
        let mut pads = Vec::new();
        while c.rva < end {
            let start = c.dwarf(cs_enc)?;
            let span = c.dwarf(cs_enc)?;
            let lp = c.dwarf(cs_enc)?;
            c.uleb()?;
            let start = u64::from(fn_begin) + start;
            if start < u64::from(lo) || start + span > u64::from(hi) {
                return None;
            }
            if lp != 0 {
                let pad = u64::from(fn_begin) + lp;
                if pad <= u64::from(lo) || pad >= u64::from(hi) {
                    return None;
                }
                pads.push(pad as u32);
            }
        }
        (c.rva == end).then_some(pads)
    };
    match parse(&mut c) {
        Some(pads) => {
            out.targets.extend(pads);
            true
        }
        None => false,
    }
}

/// MSVC's compressed `FuncInfo4` (`__CxxFrameHandler4`): catch funclets and the continuation
/// addresses the try-block handler map keeps for them.
pub(crate) fn parse_fh4(pe: &PeFile, data: u32, fn_begin: u32, out: &mut EhData) -> bool {
    let Some(fi) = read_u32(pe, data) else {
        return false;
    };
    if !is_data(pe, fi) || is_exec(pe, fi) {
        return false;
    }
    let parse = || -> Option<EhData> {
        let mut c = Cursor { pe, rva: fi };
        let header = c.u8()?;
        if header & 0x82 != 0 {
            return None; // reserved bit, or separated code segments
        }
        if header & 0x04 != 0 {
            c.fh4_unsigned()?;
        }
        let unwind_map = if header & 0x08 != 0 { c.u32()? } else { 0 };
        let try_map = if header & 0x10 != 0 { c.u32()? } else { 0 };
        let ip_map = c.u32()?;
        if !is_data(pe, ip_map) {
            return None;
        }
        let mut found = EhData::default();
        // Unwind actions (destructor funclets, or the destructors themselves): only the frame
        // handler calls them, through these RVAs.
        if is_data(pe, unwind_map) {
            found.roots.extend(fh4_unwind_actions(pe, unwind_map));
        }
        if try_map == 0 {
            return Some(found);
        }
        if !is_data(pe, try_map) {
            return None;
        }
        let mut t = Cursor { pe, rva: try_map };
        let n_try = t.fh4_unsigned()?;
        if n_try == 0 || n_try > 4096 {
            return None;
        }
        for _ in 0..n_try {
            let low = t.fh4_unsigned()?;
            let high = t.fh4_unsigned()?;
            let catch_high = t.fh4_unsigned()?;
            let handlers = t.u32()?;
            if low > high || high > catch_high || !is_data(pe, handlers) {
                return None;
            }
            let mut h = Cursor { pe, rva: handlers };
            let n = h.fh4_unsigned()?;
            if n == 0 || n > 1024 {
                return None;
            }
            for _ in 0..n {
                let hh = h.u8()?;
                if hh & 0xc0 != 0 {
                    return None;
                }
                if hh & 1 != 0 {
                    h.fh4_unsigned()?;
                }
                if hh & 2 != 0 {
                    h.u32()?;
                }
                if hh & 4 != 0 {
                    h.fh4_unsigned()?;
                }
                let funclet = h.u32()?;
                if !is_exec(pe, funclet) {
                    return None;
                }
                found.roots.push(funclet);
                let conts = (hh >> 4) & 3;
                if conts == 3 {
                    return None;
                }
                for _ in 0..conts {
                    let cont = if hh & 8 != 0 {
                        h.u32()?
                    } else {
                        fn_begin.checked_add(h.fh4_unsigned()?)?
                    };
                    if !is_exec(pe, cont) {
                        return None;
                    }
                    found.targets.push(cont);
                }
            }
        }
        Some(found)
    };
    match parse() {
        Some(found) => {
            out.roots.extend(found.roots);
            out.targets.extend(found.targets);
            true
        }
        None => false,
    }
}

/// The actions of the FH4 unwind map at `rva`: entries of `{ next offset << 2 | type }`, then
/// an action RVA unless the type is 0 (no action), then an object offset for types 1 and 2
/// (a destructor with the object, or with a pointer to it).
fn fh4_unwind_actions(pe: &PeFile, rva: u32) -> Vec<u32> {
    let mut c = Cursor { pe, rva };
    let mut actions = Vec::new();
    let Some(n) = c.fh4_unsigned() else {
        return actions;
    };
    for _ in 0..n.min(1 << 16) {
        let Some(v) = c.fh4_unsigned() else {
            break;
        };
        let kind = v & 3;
        if kind == 0 {
            continue;
        }
        let Some(action) = c.u32() else {
            break;
        };
        if kind != 3 && c.fh4_unsigned().is_none() {
            break;
        }
        if is_exec(pe, action) {
            actions.push(action);
        }
    }
    actions
}

/// The code a C++ `ThrowInfo` at `rva` names: the thrown type's destructor and the copy
/// constructors of the types it can be caught as. vcruntime calls them through image RVAs, so
/// nothing else references them. Empty unless the data has the exact ThrowInfo shape.
pub(crate) fn throw_info_code(pe: &PeFile, rva: u32) -> Vec<u32> {
    let parse = || -> Option<Vec<u32>> {
        let attributes = read_u32(pe, rva)?;
        let unwind = read_u32(pe, rva + 4)?;
        let forward = read_u32(pe, rva + 8)?;
        let cta = read_u32(pe, rva + 12)?;
        if attributes > 0x1f
            || (unwind != 0 && !is_exec(pe, unwind))
            || (forward != 0 && !is_exec(pe, forward))
        {
            return None;
        }
        if !is_data(pe, cta) || is_exec(pe, cta) {
            return None;
        }
        let n = read_u32(pe, cta)?;
        if n == 0 || n > 64 {
            return None;
        }
        let mut code: Vec<u32> = Vec::new();
        if unwind != 0 {
            code.push(unwind);
        }
        for i in 0..n {
            let ct = read_u32(pe, cta + 4 + 4 * i)?;
            let props = read_u32(pe, ct)?;
            let td = read_u32(pe, ct + 4)?;
            let copy = read_u32(pe, ct + 24)?;
            if props > 0x1f || !is_data(pe, td) || (copy != 0 && !is_exec(pe, copy)) {
                return None;
            }
            // A TypeDescriptor: vftable pointer, spare, then the decorated name (".?AV...").
            if pe.read_bytes_at_rva(td + 16, 1)?[0] != b'.' {
                return None;
            }
            if copy != 0 {
                code.push(copy);
            }
        }
        Some(code)
    };
    parse().unwrap_or_default()
}

/// Whether the `lea` target `rva` starts real code: not inside an instruction the function
/// already decodes, and the first instructions from it decode to plausible user-mode code.
pub(crate) fn starts_plausible_code(
    pe: &PeFile,
    rva: u32,
    insns: &BTreeMap<u32, iced_x86::Instruction>,
) -> bool {
    if insns.contains_key(&rva) {
        return true;
    }
    if let Some((&prev, i)) = insns.range(..rva).next_back()
        && prev + i.len() as u32 > rva
    {
        return false;
    }
    let Some(sec) = pe.section_containing_rva(rva) else {
        return false;
    };
    let Some(off) = pe.rva_to_offset(rva) else {
        return false;
    };
    let end = (sec.raw_offset as usize)
        .saturating_add(sec.raw_size as usize)
        .min(pe.raw.len());
    if off >= end {
        return false;
    }
    let ip = pe.image_base.saturating_add(u64::from(rva));
    let mut d =
        iced_x86::Decoder::with_ip(64, &pe.raw[off..end], ip, iced_x86::DecoderOptions::NONE);
    for _ in 0..8 {
        if !d.can_decode() {
            return false;
        }
        let i = d.decode();
        if i.is_invalid() || super::is_implausible_user_code(&i) {
            return false;
        }
        if i.flow_control() != iced_x86::FlowControl::Next {
            break;
        }
    }
    true
}

/// Statements that make a lifted function resumable at `targets` (module RVAs): a jump point
/// registered with the runtime at entry, and a switch from the resume address to the labels.
/// They go right after `_mod_base` is defined.
pub(crate) fn resume_prologue(combined_fn_rva: u32, targets: &[u32]) -> Vec<String> {
    let mut v = vec![
        "rt_eh_frame_push(&_ehf, c, _mod_base);".to_string(),
        "if (__builtin_expect(_setjmp(_ehf.jb) != 0, 0)) {".to_string(),
        "switch (rt_eh_resume_pc - _mod_base) {".to_string(),
    ];
    for t in targets {
        v.push(format!("case 0x{t:x}ULL: goto L_{t:x};"));
    }
    v.push("default: break; }".to_string());
    v.push(format!(
        "rt_eh_no_resume_label(&_ehf, 0x{combined_fn_rva:x}u); }}"
    ));
    v
}

/// Gives the resume record and the setjmp record of one function the same frame identity. The
/// two records are distinct objects, so their addresses are compared as integers.
pub(crate) const PAIR_WITH_SETJMP: &str = "{ uintptr_t _e = (uintptr_t)&_ehf, _s = (uintptr_t)&_sjf; const void *_lo = (const void *)(_e < _s ? _e : _s); _ehf.low = _lo; _sjf.low = _lo; }";

/// The declaration of the jump point record; it must come before any label.
pub(crate) const RESUME_FRAME_DECL: &str =
    "RtEhFrame _ehf __attribute__((cleanup(rt_eh_frame_end)));";

/// The C statement for an instruction that raises a guest exception (`code` is a C expression
/// for the NTSTATUS) with the context's Rip at `rip`. The dispatcher either resumes elsewhere
/// or continues here: at one of `labels` (decoded instructions of this function: the
/// instruction itself, so it runs again, or the next one), or at another address of a live
/// frame. In a resumable module any other address is a jump there (a Go handler continues at
/// the runtime's `sigresume`).
pub(crate) fn fault_stmt(
    rip: u32,
    labels: &[u32],
    code: &str,
    nparams: u32,
    (p0, p1): (&str, &str),
    resumable: bool,
) -> String {
    let mut s = format!(
        "{{ uint64_t _ip = rt_eh_raise_fault(c, {code}, _mod_base + 0x{rip:x}ULL, {nparams}u, {p0}, {p1});"
    );
    for l in labels {
        s.push_str(&format!(
            " if (_ip == _mod_base + 0x{l:x}ULL) goto L_{l:x};"
        ));
    }
    if resumable {
        s.push_str(" return rt_resumable_continue(c, _ip); }");
    } else {
        s.push_str(" rt_eh_continue_at(c, _ip); }");
    }
    s
}

#[cfg(test)]
mod tests {
    use super::*;

    fn cursor_over(bytes: &[u8]) -> (PeFile, u32) {
        // A minimal PE32+ image with one readable section holding `bytes` at RVA 0x1000.
        let mut img = vec![0u8; 0x400];
        img[0] = b'M';
        img[1] = b'Z';
        img[0x3c] = 0x80;
        img[0x80..0x84].copy_from_slice(b"PE\0\0");
        let coff = 0x84;
        img[coff..coff + 2].copy_from_slice(&0x8664u16.to_le_bytes());
        img[coff + 2..coff + 4].copy_from_slice(&1u16.to_le_bytes());
        img[coff + 16..coff + 18].copy_from_slice(&240u16.to_le_bytes());
        img[coff + 18..coff + 20].copy_from_slice(&0x22u16.to_le_bytes());
        let opt = coff + 20;
        img[opt..opt + 2].copy_from_slice(&0x20bu16.to_le_bytes());
        img[opt + 16..opt + 20].copy_from_slice(&0x1000u32.to_le_bytes());
        img[opt + 24..opt + 32].copy_from_slice(&0x1_4000_0000u64.to_le_bytes());
        img[opt + 32..opt + 36].copy_from_slice(&0x1000u32.to_le_bytes());
        img[opt + 36..opt + 40].copy_from_slice(&0x200u32.to_le_bytes());
        img[opt + 56..opt + 60].copy_from_slice(&0x2000u32.to_le_bytes());
        img[opt + 60..opt + 64].copy_from_slice(&0x400u32.to_le_bytes());
        img[opt + 68..opt + 70].copy_from_slice(&3u16.to_le_bytes());
        img[opt + 108..opt + 112].copy_from_slice(&16u32.to_le_bytes());
        let sec = opt + 240;
        img[sec..sec + 5].copy_from_slice(b".data");
        img[sec + 8..sec + 12].copy_from_slice(&0x1000u32.to_le_bytes());
        img[sec + 12..sec + 16].copy_from_slice(&0x1000u32.to_le_bytes());
        img[sec + 16..sec + 20].copy_from_slice(&0x200u32.to_le_bytes());
        img[sec + 20..sec + 24].copy_from_slice(&0x400u32.to_le_bytes());
        img[sec + 36..sec + 40].copy_from_slice(&0xC000_0040u32.to_le_bytes());
        let mut data = bytes.to_vec();
        data.resize(0x200, 0);
        img.extend_from_slice(&data);
        (PeFile::parse(img).expect("test image parses"), 0x1000)
    }

    /// A PE32+ image with a data section at RVA 0x1000 holding `data` and a code section at
    /// RVA 0x2000 holding `code`.
    fn data_and_code(data: &[u8], code: &[u8]) -> PeFile {
        let (one, _) = cursor_over(data);
        let mut img = one.raw;
        let coff = 0x84;
        img[coff + 2..coff + 4].copy_from_slice(&2u16.to_le_bytes());
        let opt = coff + 20;
        img[opt + 56..opt + 60].copy_from_slice(&0x3000u32.to_le_bytes());
        let sec = opt + 240 + 40;
        img[sec..sec + 5].copy_from_slice(b".text");
        img[sec + 8..sec + 12].copy_from_slice(&0x1000u32.to_le_bytes());
        img[sec + 12..sec + 16].copy_from_slice(&0x2000u32.to_le_bytes());
        img[sec + 16..sec + 20].copy_from_slice(&0x200u32.to_le_bytes());
        img[sec + 20..sec + 24].copy_from_slice(&0x600u32.to_le_bytes());
        img[sec + 36..sec + 40].copy_from_slice(&0x6000_0020u32.to_le_bytes());
        let mut text = code.to_vec();
        text.resize(0x200, 0xcc);
        img.extend_from_slice(&text);
        PeFile::parse(img).expect("test image parses")
    }

    /// An FH4 unwind action nothing else references is still a root, as in FH3.
    #[test]
    fn fh4_unwind_map_actions_are_roots() {
        let mut data = vec![0u8; 0x100];
        // Handler data at 0x1000: the FuncInfo4 at 0x1010. Header 0x08: an unwind map, no
        // try map. Then the unwind map's RVA and the IP map's.
        data[0..4].copy_from_slice(&0x1010u32.to_le_bytes());
        data[0x10] = 0x08;
        data[0x11..0x15].copy_from_slice(&0x1040u32.to_le_bytes());
        data[0x15..0x19].copy_from_slice(&0x1080u32.to_le_bytes());
        // Two entries: a destructor with its object (type 1, object offset 0x28) and an RVA
        // action (type 3).
        data[0x40] = 2 << 1;
        data[0x41] = 1 << 1;
        data[0x42..0x46].copy_from_slice(&0x2000u32.to_le_bytes());
        data[0x46] = 0x28 << 1;
        data[0x47] = ((1 << 2) | 3) << 1;
        data[0x48..0x4c].copy_from_slice(&0x2010u32.to_le_bytes());
        let pe = data_and_code(&data, &[0xc3]);
        let mut out = EhData::default();
        assert!(parse_fh4(&pe, 0x1000, 0x2000, &mut out));
        assert!(
            out.roots.contains(&0x2000) && out.roots.contains(&0x2010),
            "{:x?}",
            out.roots
        );
    }

    #[test]
    fn fh4_unsigned_matches_the_vcruntime_encoding() {
        // 1 byte: value << 1; 2 bytes: (value << 2) | 1; 3: (value << 3) | 3; 4: (value << 4) | 7;
        // 5: 0x0f then the raw 32-bit value.
        let enc: Vec<u8> = [
            vec![5 << 1],
            (300u16 << 2 | 1).to_le_bytes().to_vec(),
            (100_000u32 << 3 | 3).to_le_bytes()[..3].to_vec(),
            (20_000_000u32 << 4 | 7).to_le_bytes().to_vec(),
            [vec![0x0f], 0xdead_beefu32.to_le_bytes().to_vec()].concat(),
        ]
        .concat();
        let (pe, rva) = cursor_over(&enc);
        let mut c = Cursor { pe: &pe, rva };
        assert_eq!(c.fh4_unsigned(), Some(5));
        assert_eq!(c.fh4_unsigned(), Some(300));
        assert_eq!(c.fh4_unsigned(), Some(100_000));
        assert_eq!(c.fh4_unsigned(), Some(20_000_000));
        assert_eq!(c.fh4_unsigned(), Some(0xdead_beef));
        assert_eq!(c.rva, rva + enc.len() as u32);
    }

    /// After the longjmp, the jump point reads the resume address from the thread: the frame
    /// record is a non-volatile automatic object, so a field changed after `_setjmp` has no
    /// defined value there.
    #[test]
    fn resume_prologue_reads_the_resume_address_from_the_thread() {
        let v = resume_prologue(0x2000, &[0x2010]).join("\n");
        assert!(
            v.contains("switch (rt_eh_resume_pc - _mod_base)") && !v.contains(".resume"),
            "{v}"
        );
    }

    #[test]
    fn fault_continuations_only_jump_to_decoded_labels() {
        // `int 0x2c` reports the next instruction as Rip; without it decoded there is no label.
        let s = fault_stmt(0x1006, &[], "0xC0000420u", 0, ("0", "0"), false);
        assert!(!s.contains("goto"), "{s}");
        let s = fault_stmt(
            0x1000,
            &[0x1000, 0x1001],
            "0x80000003u",
            1,
            ("0", "0"),
            false,
        );
        assert!(
            s.contains("goto L_1000;") && s.contains("goto L_1001;"),
            "{s}"
        );
    }

    #[test]
    fn lsda_landing_pads_are_offsets_from_the_function_start() {
        // The call-site table of a GCC function: two calls, one with a landing pad at +0x30.
        let lsda = [
            0xff, 0xff, 0x01, 0x08, 0x05, 0x11, 0x30, 0x00, 0x49, 0x06, 0x00, 0x00,
        ];
        let (pe, rva) = cursor_over(&lsda);
        let mut out = EhData::default();
        assert!(parse_lsda(&pe, rva, 0x1510, 0x1510, 0x155f, &mut out));
        assert_eq!(out.targets, vec![0x1540]);
        // A pad outside the function means this is not an LSDA.
        let mut out = EhData::default();
        assert!(!parse_lsda(&pe, rva, 0x1510, 0x1510, 0x1530, &mut out));
    }
}
