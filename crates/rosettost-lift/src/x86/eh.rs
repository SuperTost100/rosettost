//! Exception support in the x86 lifter.
//!
//! x86 has no unwind tables: SEH handlers are registered at run time on the `fs:[0]` chain, so
//! the addresses an exception continues at come from the data the registering code names:
//!
//! - `__try` (`_except_handler3`/`_except_handler4`): the function pushes or stores the address
//!   of its scope table, whose entries are `{ EnclosingLevel, Filter, Handler }`. Filters and
//!   `__finally` blocks are called (roots); `__except` blocks are jumped to (resume targets).
//! - C++ (`__CxxFrameHandler3`): the function registers a thunk that loads its `FuncInfo` into
//!   eax. Catch funclets and unwind actions are called; a catch funclet returns its
//!   continuation in eax (`mov eax, offset`), a resume target of the function.
//! - GCC's DWARF unwinder (MinGW i686): `.eh_frame` FDEs point at GCC LSDAs whose landing
//!   pads are resume targets of every lifted function that runs the FDE's code (GCC jumps
//!   into a function's `.cold` part, which the lifter decodes as part of the function).

use crate::x64::eh::{EhData, parse_lsda};
use iced_x86::{Code, Decoder, DecoderOptions, FlowControl, Instruction, OpKind, Register};
use rosettost_pe::PeFile;
use std::collections::{BTreeMap, BTreeSet};

/// What a module's exception data says about control flow.
#[derive(Default, Debug)]
pub(crate) struct X86Eh {
    /// Code only exception handling reaches: filters, `__finally` blocks, catch funclets,
    /// unwind actions.
    pub roots: BTreeSet<u32>,
    /// Resume targets, keyed by the function they continue in.
    pub resume: BTreeMap<u32, BTreeSet<u32>>,
    /// C++ functions and their catch funclets, whose `mov eax, offset` gives continuations.
    pub catch_funclets: BTreeMap<u32, BTreeSet<u32>>,
}

fn va_to_rva(pe: &PeFile, va: u32) -> Option<u32> {
    let rva = va.checked_sub(u32::try_from(pe.image_base).ok()?)?;
    (rva < pe.size_of_image).then_some(rva)
}

fn read_u32(pe: &PeFile, rva: u32) -> Option<u32> {
    crate::x64::eh::read_u32(pe, rva)
}

fn is_exec(pe: &PeFile, rva: u32) -> bool {
    crate::x64::eh::is_exec(pe, rva)
}

fn is_data(pe: &PeFile, rva: u32) -> bool {
    pe.rva_to_offset(rva).is_some() && !is_exec(pe, rva)
}

/// The RVA of code at guest address `va`.
fn code_rva(pe: &PeFile, va: u32) -> Option<u32> {
    va_to_rva(pe, va).filter(|&r| is_exec(pe, r))
}

/// The 32-bit immediates of an instruction (push imm32, mov r/m32, imm32).
fn immediates(instr: &Instruction) -> impl Iterator<Item = u32> + '_ {
    (0..instr.op_count())
        .filter(|&op| instr.op_kind(op) == OpKind::Immediate32)
        .map(|_| instr.immediate32())
}

/// Scans the decoded functions for the scope tables and C++ handler thunks they register.
/// Decoded functions: entry RVA -> (instructions, jump table targets).
pub(crate) type Decoded = BTreeMap<u32, (BTreeMap<u32, Instruction>, BTreeSet<u32>)>;

pub(crate) fn scan_msvc(pe: &PeFile, funcs: &Decoded) -> X86Eh {
    let mut t = X86Eh::default();
    for (&f, (insns, _)) in funcs {
        for instr in insns.values() {
            for imm in immediates(instr) {
                let Some(rva) = va_to_rva(pe, imm) else {
                    continue;
                };
                if is_exec(pe, rva) {
                    if let Some(fi) = thunk_func_info(pe, rva)
                        && let Some(found) = parse_func_info(pe, fi)
                    {
                        t.roots.extend(found.roots);
                        t.catch_funclets.entry(f).or_default().extend(found.targets);
                    }
                } else if is_data(pe, rva)
                    && let Some(found) = parse_scope_table(pe, rva)
                {
                    t.roots.extend(found.roots);
                    t.resume.entry(f).or_default().extend(found.targets);
                }
            }
        }
    }
    t
}

/// The FuncInfo a C++ handler thunk at `rva` loads: `mov eax, offset FuncInfo` (after an
/// optional cookie check) before it jumps to __CxxFrameHandler3.
fn thunk_func_info(pe: &PeFile, rva: u32) -> Option<u32> {
    let off = pe.rva_to_offset(rva)?;
    let end = pe.raw.len().min(off + 96);
    let ip = pe.image_base + u64::from(rva);
    let mut d = Decoder::with_ip(32, &pe.raw[off..end], ip, DecoderOptions::NONE);
    for _ in 0..16 {
        if !d.can_decode() {
            return None;
        }
        let i = d.decode();
        if i.is_invalid() {
            return None;
        }
        if i.code() == Code::Mov_r32_imm32 && i.op0_register() == Register::EAX {
            let fi = va_to_rva(pe, i.immediate32())?;
            let magic = read_u32(pe, fi)?;
            return (is_data(pe, fi) && (0x1993_0520..=0x1993_0522).contains(&magic)).then_some(fi);
        }
        if i.flow_control() != FlowControl::Next && i.flow_control() != FlowControl::Call {
            return None;
        }
    }
    None
}

/// x86 FuncInfo { magic, maxState, pUnwindMap, nTryBlocks, pTryBlockMap, ... } with absolute
/// pointers. Roots: unwind actions and catch funclets; targets: the catch funclets.
fn parse_func_info(pe: &PeFile, fi: u32) -> Option<EhData> {
    let max_state = read_u32(pe, fi + 4)?;
    let unwind_map = read_u32(pe, fi + 8)?;
    let n_try = read_u32(pe, fi + 12)?;
    let try_map = read_u32(pe, fi + 16)?;
    if max_state > 1 << 16 || n_try > 1 << 12 {
        return None;
    }
    let mut out = EhData::default();
    if max_state > 0 {
        let umap = va_to_rva(pe, unwind_map)?;
        for s in 0..max_state {
            let action = read_u32(pe, umap + 8 * s + 4)?;
            if action != 0 {
                out.roots.push(code_rva(pe, action)?);
            }
        }
    }
    if n_try > 0 {
        let tmap = va_to_rva(pe, try_map)?;
        for t in 0..n_try {
            let e = tmap + 20 * t;
            let n_catch = read_u32(pe, e + 12)?;
            let handlers = va_to_rva(pe, read_u32(pe, e + 16)?)?;
            if n_catch > 1 << 10 {
                return None;
            }
            for h in 0..n_catch {
                let funclet = code_rva(pe, read_u32(pe, handlers + 16 * h + 12)?)?;
                out.roots.push(funclet);
                out.targets.push(funclet);
            }
        }
    }
    Some(out)
}

/// An EH3 scope table (entries from the start, the outermost level -1) or an EH4 one (four
/// cookie offsets, then entries, the outermost level -2). Entries are { EnclosingLevel,
/// Filter, Handler } with absolute pointers; a null filter makes the handler a __finally block.
/// Roots: filters and __finally blocks; targets: __except blocks.
fn parse_scope_table(pe: &PeFile, rva: u32) -> Option<EhData> {
    let (entries, top) = if read_u32(pe, rva)? == u32::MAX {
        (rva, u32::MAX)
    } else if read_u32(pe, rva + 16)? == 0xFFFF_FFFE {
        (rva + 16, 0xFFFF_FFFE)
    } else {
        return None;
    };
    let mut out = EhData::default();
    let mut n = 0u32;
    for i in 0..256u32 {
        let e = entries + 12 * i;
        let (Some(encl), Some(filter), Some(handler)) =
            (read_u32(pe, e), read_u32(pe, e + 4), read_u32(pe, e + 8))
        else {
            break;
        };
        if !(encl == top || encl < i) {
            break;
        }
        let Some(handler) = code_rva(pe, handler) else {
            break;
        };
        if filter == 0 {
            out.roots.push(handler);
        } else {
            let Some(filter) = code_rva(pe, filter) else {
                break;
            };
            out.roots.push(filter);
            out.targets.push(handler);
        }
        n += 1;
    }
    (n > 0).then_some(out)
}

/// The continuations a catch funclet returns: `mov eax, offset` of code.
pub(crate) fn funclet_continuations(pe: &PeFile, insns: &BTreeMap<u32, Instruction>) -> Vec<u32> {
    insns
        .values()
        .filter(|i| i.code() == Code::Mov_r32_imm32 && i.op0_register() == Register::EAX)
        .filter_map(|i| code_rva(pe, i.immediate32()))
        .collect()
}

/// A byte cursor over a section's raw data at guest RVA `rva`.
struct Cfi<'a> {
    data: &'a [u8],
    pos: usize,
    rva: u32,
    image_base: u32,
}

impl<'a> Cfi<'a> {
    /// A cursor at the same position that reads nothing at or past `end`.
    fn bounded(&self, end: usize) -> Cfi<'a> {
        Cfi {
            data: &self.data[..end.min(self.data.len())],
            pos: self.pos,
            rva: self.rva,
            image_base: self.image_base,
        }
    }
    /// Reads an augmentation length; returns where the augmentation data ends, if that is
    /// inside the bytes this cursor may read.
    fn augmentation_end(&mut self) -> Option<usize> {
        let n = usize::try_from(self.uleb()?).ok()?;
        self.pos.checked_add(n).filter(|&e| e <= self.data.len())
    }
    fn u8(&mut self) -> Option<u8> {
        let b = *self.data.get(self.pos)?;
        self.pos += 1;
        Some(b)
    }
    fn u16(&mut self) -> Option<u16> {
        Some(u16::from(self.u8()?) | (u16::from(self.u8()?) << 8))
    }
    fn u32(&mut self) -> Option<u32> {
        let b = self.data.get(self.pos..self.pos + 4)?;
        self.pos += 4;
        Some(u32::from_le_bytes(b.try_into().unwrap()))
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
    fn sleb(&mut self) -> Option<i64> {
        let mut v = 0i64;
        let mut shift = 0;
        loop {
            let b = self.u8()?;
            v |= i64::from(b & 0x7f) << shift;
            shift += 7;
            if b & 0x80 == 0 {
                if shift < 64 && b & 0x40 != 0 {
                    v |= -1i64 << shift;
                }
                return Some(v);
            }
            if shift >= 64 {
                return None;
            }
        }
    }
    fn cstr(&mut self) -> Option<Vec<u8>> {
        let start = self.pos;
        while self.u8()? != 0 {}
        Some(self.data[start..self.pos - 1].to_vec())
    }
    /// A value in the DW_EH_PE format of `enc` (its low four bits).
    fn value(&mut self, enc: u8) -> Option<u32> {
        Some(match enc & 0x0f {
            0x00 | 0x03 | 0x0b => self.u32()?,
            0x01 => self.uleb()? as u32,
            0x09 => self.sleb()? as u32,
            0x02 => u32::from(self.u16()?),
            0x0a => self.u16()? as i16 as i32 as u32,
            _ => return None,
        })
    }
    /// A DW_EH_PE-encoded pointer, as an RVA: absolute (an image VA) or pc-relative. A null
    /// pointer is None.
    fn pointer(&mut self, enc: u8) -> Option<u32> {
        let field = self.rva.wrapping_add(self.pos as u32);
        let v = self.value(enc)?;
        if v == 0 {
            return None;
        }
        match enc & 0x70 {
            0x00 => v.checked_sub(self.image_base),
            0x10 => Some(field.wrapping_add(v)),
            _ => None,
        }
    }
}

/// The code of an FDE with an LSDA: its range and the landing pads its call sites name.
#[derive(Debug)]
pub(crate) struct FdePads {
    pub begin: u32,
    pub end: u32,
    pub pads: BTreeSet<u32>,
}

/// The landing pads GCC's LSDAs in `.eh_frame` name, per FDE. The section is found by its
/// content (MinGW names it through the COFF string table).
pub(crate) fn scan_eh_frame(pe: &PeFile) -> Vec<FdePads> {
    let mut pads: Vec<FdePads> = Vec::new();
    let Ok(image_base) = u32::try_from(pe.image_base) else {
        return pads;
    };
    for s in pe.sections.iter().filter(|s| !s.executable) {
        let start = s.raw_offset as usize;
        let end = start.saturating_add(s.raw_size.min(s.virtual_size.max(s.raw_size)) as usize);
        let Some(data) = pe.raw.get(start..end.min(pe.raw.len())) else {
            continue;
        };
        let mut c = Cfi {
            data,
            pos: 0,
            rva: s.virtual_address,
            image_base,
        };
        if !starts_with_cie(&mut c) {
            continue;
        }
        c.pos = 0;
        scan_cfi(pe, &mut c, &mut pads);
    }
    pads
}

fn starts_with_cie(c: &mut Cfi) -> bool {
    let parse = |c: &mut Cfi| -> Option<bool> {
        let len = c.u32()?;
        let id = c.u32()?;
        let version = c.u8()?;
        let aug = c.cstr()?;
        Some(
            len >= 8
                && len != u32::MAX
                && id == 0
                && matches!(version, 1 | 3)
                && aug.first() == Some(&b'z'),
        )
    };
    parse(c).unwrap_or(false)
}

/// Walks the CIE and FDE records: for every FDE with an LSDA, its landing pads.
fn scan_cfi(pe: &PeFile, c: &mut Cfi, pads: &mut Vec<FdePads>) {
    // CIE offset -> (FDE pointer encoding, LSDA encoding, has augmentation data)
    let mut cies: BTreeMap<usize, (u8, u8, bool)> = BTreeMap::new();
    while c.pos + 4 <= c.data.len() {
        let rec = c.pos;
        let Some(len) = c.u32() else { break };
        if len == 0 || len == u32::MAX {
            break;
        }
        let body = c.pos;
        let next = body + len as usize;
        if next > c.data.len() {
            break;
        }
        let Some(id) = c.u32() else { break };
        // The record's fields are read from its own bytes only.
        let mut r = c.bounded(next);
        if id == 0 {
            if let Some(cie) = parse_cie(&mut r) {
                cies.insert(rec, cie);
            }
        } else if let Some(&(fde_enc, lsda_enc, z)) = cies.get(&(body.wrapping_sub(id as usize)))
            && let Some((begin, len, lsda)) = parse_fde(&mut r, fde_enc, lsda_enc, z)
            && let Some(lsda) = lsda
        {
            // GCC moves landing pads into the function's .cold part, which can lie before or
            // after it: only the format bounds them here.
            let mut found = EhData::default();
            if parse_lsda(pe, lsda, begin, 0, u32::MAX, &mut found) && !found.targets.is_empty() {
                pads.push(FdePads {
                    begin,
                    end: begin.saturating_add(len),
                    pads: found.targets.into_iter().collect(),
                });
            }
        }
        c.pos = next;
    }
}

fn parse_cie(c: &mut Cfi) -> Option<(u8, u8, bool)> {
    let version = c.u8()?;
    let aug = c.cstr()?;
    c.uleb()?; // code alignment
    c.sleb()?; // data alignment
    if version == 1 {
        c.u8()?;
    } else {
        c.uleb()?;
    }
    let (mut fde_enc, mut lsda_enc) = (0u8, 0xffu8);
    let z = aug.first() == Some(&b'z');
    if z {
        let end = c.augmentation_end()?;
        let mut a = c.bounded(end);
        for &ch in &aug[1..] {
            match ch {
                b'P' => {
                    let enc = a.u8()?;
                    a.value(enc)?;
                }
                b'L' => lsda_enc = a.u8()?,
                b'R' => fde_enc = a.u8()?,
                b'S' | b'B' => {}
                _ => break,
            }
        }
        c.pos = end;
    }
    Some((fde_enc, lsda_enc, z))
}

/// An FDE's function start (an RVA), its length and its LSDA, if any.
fn parse_fde(c: &mut Cfi, fde_enc: u8, lsda_enc: u8, z: bool) -> Option<(u32, u32, Option<u32>)> {
    let begin = c.pointer(fde_enc)?;
    let len = c.value(fde_enc)?;
    let mut lsda = None;
    if z {
        let end = c.augmentation_end()?;
        if lsda_enc != 0xff && end > c.pos {
            lsda = c.bounded(end).pointer(lsda_enc);
        }
        c.pos = end;
    }
    Some((begin, len, lsda))
}

/// Statements that make a lifted x86 function resumable at `targets`: the jump point of
/// `x64::eh::resume_prologue`, plus the list of targets, which the runtime looks frames up by.
pub(crate) fn resume_prologue(combined_fn_rva: u32, targets: &[u32]) -> Vec<String> {
    let list: Vec<String> = targets.iter().map(|t| format!("0x{t:x}u")).collect();
    let mut v = vec![
        "rt_eh_frame_push(&_ehf, c, _mod_va);".to_string(),
        format!(
            "{{ static const uint32_t _eht[] = {{ {} }}; _ehf.targets = _eht; _ehf.ntargets = {}u; }}",
            list.join(", "),
            targets.len()
        ),
        "if (__builtin_expect(_setjmp(_ehf.jb) != 0, 0)) {".to_string(),
        "switch ((uint32_t)rt_eh_resume_pc - _mod_va) {".to_string(),
    ];
    for t in targets {
        v.push(format!("case 0x{t:x}u: goto L_{t:x};"));
    }
    v.push("default: break; }".to_string());
    v.push(format!(
        "rt_eh_no_resume_label(&_ehf, 0x{combined_fn_rva:x}u); }}"
    ));
    v
}

/// The C statement for an instruction that raises a guest exception at `rva`; see
/// `x64::eh::fault_stmt`.
pub(crate) fn fault_stmt(rva: u32, labels: &[u32], code: &str, nparams: u32) -> String {
    let mut s = format!(
        "{{ uint32_t _ip = (uint32_t)rt_eh_raise_fault(c, {code}, _mod_va + 0x{rva:x}u, {nparams}u, 0, 0);"
    );
    for l in labels {
        s.push_str(&format!(" if (_ip == _mod_va + 0x{l:x}u) goto L_{l:x};"));
    }
    s.push_str(" rt_eh_continue_at(c, _ip); }");
    s
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn fault_continuations_only_jump_to_decoded_labels() {
        let s = fault_stmt(0x1000, &[0x1000, 0x1001], "0x80000003u", 1);
        assert!(
            s.contains("goto L_1000;") && s.contains("goto L_1001;"),
            "{s}"
        );
        assert!(!fault_stmt(0x1000, &[], "0xC0000094u", 0).contains("goto"));
    }

    fn cfi(data: &[u8]) -> Cfi<'_> {
        Cfi {
            data,
            pos: 0,
            rva: 0x3000,
            image_base: 0x40_0000,
        }
    }

    /// A ULEB128 augmentation length of u64::MAX.
    const HUGE: [u8; 10] = [0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x01];

    /// CIE bodies after the id: version 1, augmentation, code and data alignment, return
    /// register, then the augmentation length and data.
    #[test]
    fn cie_augmentation_stays_inside_its_record() {
        let head = [1, b'z', b'R', 0, 1, 0x7c, 8];
        // A length near 2^64 must not overflow the cursor.
        let huge = [&head[..], &HUGE].concat();
        assert_eq!(parse_cie(&mut cfi(&huge)), None);
        // Zero augmentation bytes: the byte after them is not the FDE pointer encoding.
        let empty = [&head[..], &[0, 0x1b]].concat();
        assert_eq!(parse_cie(&mut cfi(&empty)), None);
        let ok = [&head[..], &[1, 0x1b]].concat();
        assert_eq!(parse_cie(&mut cfi(&ok)), Some((0x1b, 0xff, true)));
    }

    /// An FDE's LSDA pointer comes from its own augmentation bytes.
    #[test]
    fn fde_lsda_stays_inside_its_augmentation() {
        // begin and length (absolute, 4 bytes each), then the augmentation.
        let head = [0x00, 0x10, 0x40, 0x00, 0x20, 0, 0, 0];
        // 2 augmentation bytes, then bytes a 4-byte LSDA pointer would run into.
        let short = [&head[..], &[2, 0x00, 0x20, 0x40, 0x00, 0x00, 0x00]].concat();
        assert_eq!(
            parse_fde(&mut cfi(&short), 0x00, 0x00, true),
            Some((0x1000, 0x20, None))
        );
        let huge = [&head[..], &HUGE].concat();
        assert_eq!(parse_fde(&mut cfi(&huge), 0x00, 0x00, true), None);
        let ok = [&head[..], &[4, 0x00, 0x20, 0x40, 0x00]].concat();
        assert_eq!(
            parse_fde(&mut cfi(&ok), 0x00, 0x00, true),
            Some((0x1000, 0x20, Some(0x2000)))
        );
    }

    #[test]
    fn resume_prologue_lists_its_targets() {
        let v = resume_prologue(0x2000, &[0x2010, 0x2040]).join("\n");
        assert!(
            v.contains("0x2010u, 0x2040u") && v.contains("ntargets = 2u"),
            "{v}"
        );
        assert!(v.contains("case 0x2040u: goto L_2040;"), "{v}");
        // The resume address comes from the thread, not from the frame changed after _setjmp.
        assert!(
            v.contains("switch ((uint32_t)rt_eh_resume_pc - _mod_va)") && !v.contains(".resume"),
            "{v}"
        );
    }
}
