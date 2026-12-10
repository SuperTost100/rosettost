use crate::{FunctionSink, LiftError, Lifter};
use rosettost_ir::{LiftedFunction, ResolvedImport};
use rosettost_pe::{Architecture, PeFile, RelocationKind};
use std::collections::{BTreeMap, BTreeSet, VecDeque};

mod eh;
mod fp_simd;

pub struct Arm64Lifter;

impl Lifter for Arm64Lifter {
    fn architecture(&self) -> Architecture {
        Architecture::Arm64
    }

    fn lift(
        &self,
        pe: &PeFile,
        rva_offset: u32,
        _app_name: &str,
        iat_lowerings: &BTreeMap<u32, ResolvedImport>,
        sink: &mut FunctionSink<'_>,
    ) -> Result<(), LiftError> {
        // (function start, weak). Weak starts are only referenced as addresses (DIR64 pointers,
        // ADR/ADRP+ADD) and may be data placed in `.text`; they are lifted only when their bytes
        // decode as plausible code, or when real code later calls them directly.
        let mut func_queue: VecDeque<(u32, bool)> = VecDeque::new();
        let mut known_funcs: BTreeSet<u32> = BTreeSet::new();
        let mut rejected_weak: BTreeSet<u32> = BTreeSet::new();

        let enqueue = |rva: u32, q: &mut VecDeque<(u32, bool)>, seen: &mut BTreeSet<u32>| {
            if (rva & 3) == 0 && is_exec_rva(pe, rva) && seen.insert(rva) {
                q.push_back((rva, false));
            }
        };

        if pe.entry_point_rva != 0 {
            enqueue(pe.entry_point_rva, &mut func_queue, &mut known_funcs);
        }
        // Code only the exception dispatcher reaches (language handlers, filters, funclets),
        // and the addresses exceptions continue at, per function.
        let eh_tables = eh::scan(pe);
        let mut resume: BTreeMap<u32, BTreeSet<u32>> = eh_tables.resume.clone();
        let no_extra: BTreeSet<u32> = BTreeSet::new();
        for &r in &eh_tables.roots {
            enqueue(r, &mut func_queue, &mut known_funcs);
        }
        for exp in &pe.exports {
            if exp.forwarder.is_none() {
                enqueue(exp.rva, &mut func_queue, &mut known_funcs);
            }
        }
        for &cb in pe.tls_callback_rvas() {
            enqueue(cb, &mut func_queue, &mut known_funcs);
        }
        for rf in &pe.runtime_functions {
            enqueue(rf.begin_rva, &mut func_queue, &mut known_funcs);
        }
        for reloc in &pe.relocations {
            if reloc.kind == RelocationKind::Dir64
                && let Some(bytes) = pe.read_bytes_at_rva(reloc.rva, 8)
            {
                let va = u64::from_le_bytes(bytes.try_into().unwrap());
                if let Some(target_rva) = va
                    .checked_sub(pe.image_base)
                    .and_then(|d| u32::try_from(d).ok())
                    && (target_rva & 3) == 0
                    && is_exec_rva(pe, target_rva)
                {
                    func_queue.push_back((target_rva, true));
                }
            }
        }

        // Strong starts are decoded first. Weak ones wait until no strong start is left, so the
        // functions known not to return are known by then: decoding a weak candidate stops after
        // a call to one, instead of running into the data that often follows it.
        let mut weak_queue: VecDeque<u32> = VecDeque::new();
        for (rva, weak) in std::mem::take(&mut func_queue) {
            if weak {
                weak_queue.push_back(rva);
            } else {
                func_queue.push_back((rva, false));
            }
        }
        let mut decoded_funcs: BTreeMap<u32, DecodedFunction> = BTreeMap::new();
        let mut noreturn: BTreeSet<u32> = BTreeSet::new();
        let mut noreturn_stale = true;
        // Addresses formed inside a function with a language handler: catch continuations.
        let mut interior: BTreeSet<u32> = BTreeSet::new();
        let mut seen_data_refs: BTreeSet<u32> = BTreeSet::new();
        loop {
            loop {
                let fn_rva = if let Some((rva, _)) = func_queue.pop_front() {
                    rva
                } else if let Some(rva) = weak_queue.pop_front() {
                    if known_funcs.contains(&rva) || rejected_weak.contains(&rva) {
                        continue;
                    }
                    if noreturn_stale {
                        // Computed once: functions decoded later are absent from the set, which
                        // only means decoding continues after calls to them.
                        noreturn = noreturn_functions(&decoded_funcs);
                        noreturn_stale = false;
                    }
                    let extra = resume.get(&rva).unwrap_or(&no_extra);
                    let mut decoded =
                        decode_function_arm64(pe, rva, &known_funcs, &noreturn, extra);
                    if decoded.implausible {
                        // The bad bytes may follow a call to a helper that never returns and is not
                        // decoded yet (only this candidate calls it). Decode its direct callees,
                        // see which of them never return, and try once more.
                        let callees: BTreeMap<u32, DecodedFunction> = decoded
                            .callees
                            .iter()
                            .filter(|t| !decoded_funcs.contains_key(t))
                            .map(|&t| {
                                let extra = resume.get(&t).unwrap_or(&no_extra);
                                (
                                    t,
                                    decode_function_arm64(pe, t, &known_funcs, &noreturn, extra),
                                )
                            })
                            .collect();
                        let mut with_callees = noreturn.clone();
                        with_callees.extend(noreturn_functions_assuming(&callees, &noreturn));
                        if with_callees.len() > noreturn.len() {
                            decoded =
                                decode_function_arm64(pe, rva, &known_funcs, &with_callees, extra);
                        }
                    }
                    if decoded.implausible {
                        rejected_weak.insert(rva);
                        continue;
                    }
                    known_funcs.insert(rva);
                    for &callee in &decoded.callees {
                        enqueue(callee, &mut func_queue, &mut known_funcs);
                    }
                    split_code_refs(&eh_tables, &decoded, &mut weak_queue, &mut interior);
                    for &r in &decoded.data_refs {
                        if seen_data_refs.insert(r) {
                            for code in crate::x64::eh::throw_info_code(pe, r) {
                                enqueue(code, &mut func_queue, &mut known_funcs);
                            }
                        }
                    }
                    decoded_funcs.insert(rva, decoded);
                    continue;
                } else {
                    break;
                };
                let extra = resume.get(&fn_rva).unwrap_or(&no_extra);
                let decoded = decode_function_arm64(pe, fn_rva, &known_funcs, &noreturn, extra);
                for &callee in &decoded.callees {
                    enqueue(callee, &mut func_queue, &mut known_funcs);
                }
                split_code_refs(&eh_tables, &decoded, &mut weak_queue, &mut interior);
                // Destructors and copy constructors of thrown C++ types.
                for &r in &decoded.data_refs {
                    if seen_data_refs.insert(r) {
                        for code in crate::x64::eh::throw_info_code(pe, r) {
                            enqueue(code, &mut func_queue, &mut known_funcs);
                        }
                    }
                }
                decoded_funcs.insert(fn_rva, decoded);
            }
            // Catch continuations: the function holding one resumes there, so decode it again
            // with the continuation as a start when normal control flow does not reach it.
            let redo = continuation_redos(&eh_tables, &interior, &mut resume, &decoded_funcs);
            interior.clear();
            if redo.is_empty() {
                break;
            }
            func_queue.extend(redo.into_iter().map(|lo| (lo, false)));
        }

        // Decode again the functions that call one that never returns, so the bytes after such
        // a call (padding, literal pools, the next function) are not lifted as part of them.
        let mut settled: BTreeSet<u32> = BTreeSet::new();
        for _ in 0..4 {
            let noreturn = noreturn_functions(&decoded_funcs);
            let redo: Vec<u32> = decoded_funcs
                .iter()
                .filter(|(rva, _)| !settled.contains(rva))
                .filter(|(_, d)| {
                    d.insns.iter().any(|(&rva, &w)| {
                        bl_target(rva, w).is_some_and(|t| noreturn.contains(&t))
                            && d.insns.contains_key(&rva.saturating_add(4))
                    })
                })
                .map(|(&rva, _)| rva)
                .collect();
            if redo.is_empty() {
                break;
            }
            for rva in redo {
                let extra = resume.get(&rva).unwrap_or(&no_extra);
                let decoded = decode_function_arm64(pe, rva, &known_funcs, &noreturn, extra);
                if decoded.insns.len() == decoded_funcs[&rva].insns.len() {
                    // The code after the call is reached another way too.
                    settled.insert(rva);
                }
                decoded_funcs.insert(rva, decoded);
            }
        }

        // Identify ARM64 IAT import thunks: `ADRP Xn, page; LDR Xn, [Xn, #off]; BR Xn`
        let mut iat_thunks: BTreeMap<u32, &ResolvedImport> = BTreeMap::new();
        for (&fn_rva, decoded) in &decoded_funcs {
            if let Some(iat_rva) = detect_arm64_iat_thunk(fn_rva, &decoded.insns)
                && let Some(resolved) = iat_lowerings.get(&iat_rva)
            {
                iat_thunks.insert(fn_rva, resolved);
            }
        }

        let nonlocal: BTreeMap<u32, NonLocal> = decoded_funcs
            .iter()
            .filter_map(|(&rva, d)| Some((rva, classify_nonlocal(rva, &d.insns)?)))
            .collect();

        for (&fn_rva, decoded) in &decoded_funcs {
            let ctx = LiftCtx {
                rva_offset,
                insns: &decoded.insns,
                jump_tables: &decoded.jump_tables,
                known_funcs: &known_funcs,
                iat_thunks: &iat_thunks,
                nonlocal: &nonlocal,
                resume: resume.get(&fn_rva).unwrap_or(&no_extra),
            };
            sink(lift_function_arm64(&ctx, fn_rva))?;
        }
        Ok(())
    }
}

/// Sends a decoded function's address references on: an address inside a function with a
/// language handler is a catch continuation, anything else a weak function candidate.
/// The functions to decode again for the catch continuations in `interior` (which are added to
/// `resume`): those holding a new one they haven't decoded. A continuation asked for before and
/// still missing (the function reached the instruction cap first) asks for nothing, or the
/// same decode would be scheduled forever.
fn continuation_redos(
    eh_tables: &eh::EhTables,
    interior: &BTreeSet<u32>,
    resume: &mut BTreeMap<u32, BTreeSet<u32>>,
    decoded_funcs: &BTreeMap<u32, DecodedFunction>,
) -> BTreeSet<u32> {
    let mut redo = BTreeSet::new();
    for &r in interior {
        let Some(lo) = eh_tables.handler_function_around(r) else {
            continue;
        };
        if resume.entry(lo).or_default().insert(r)
            && decoded_funcs
                .get(&lo)
                .is_some_and(|d| !d.insns.contains_key(&r))
        {
            redo.insert(lo);
        }
    }
    redo
}

fn split_code_refs(
    eh_tables: &eh::EhTables,
    decoded: &DecodedFunction,
    weak_queue: &mut VecDeque<u32>,
    interior: &mut BTreeSet<u32>,
) {
    for &r in &decoded.code_refs {
        if eh_tables.handler_function_around(r).is_some() {
            interior.insert(r);
        } else {
            weak_queue.push_back(r);
        }
    }
}

fn is_exec_rva(pe: &PeFile, rva: u32) -> bool {
    pe.section_containing_rva(rva)
        .is_some_and(|s| s.executable && pe.rva_to_offset(rva).is_some())
}

fn read_word(pe: &PeFile, rva: u32) -> Option<u32> {
    let b = pe.read_bytes_at_rva(rva, 4)?;
    Some(u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
}

fn sign_extend(val: u64, bits: u32) -> i64 {
    let shift = 64 - bits;
    ((val << shift) as i64) >> shift
}

fn add_signed_rva(rva: u32, delta: i64) -> Option<u32> {
    let target = i64::from(rva).checked_add(delta)?;
    u32::try_from(target).ok()
}

fn decode_adrp_rva(rva: u32, word: u32) -> Option<(u32, u32)> {
    // ADRP: op=1, bit28..24 = 10000
    if (word & 0x9F00_0000) != 0x9000_0000 {
        return None;
    }
    let rd = word & 0x1F;
    let immlo = u64::from((word >> 29) & 0x3);
    let immhi = u64::from((word >> 5) & 0x7FFFF);
    let imm = sign_extend((immhi << 2) | immlo, 21) << 12;
    let page = i64::from(rva & !0xFFF).checked_add(imm)?;
    Some((rd, u32::try_from(page).ok()?))
}

fn detect_arm64_iat_thunk(fn_rva: u32, insns: &BTreeMap<u32, u32>) -> Option<u32> {
    let w0 = *insns.get(&fn_rva)?;
    let w1 = *insns.get(&fn_rva.checked_add(4)?)?;
    let w2 = *insns.get(&fn_rva.checked_add(8)?)?;
    let (rd0, page_rva) = decode_adrp_rva(fn_rva, w0)?;
    // LDR Xt, [Xn, #uimm12*8]: 0xF940_0000 mask 0xFFC0_0000
    if (w1 & 0xFFC0_0000) != 0xF940_0000 {
        return None;
    }
    let rt = w1 & 0x1F;
    let rn = (w1 >> 5) & 0x1F;
    if rn != rd0 {
        return None;
    }
    let imm12 = ((w1 >> 10) & 0xFFF) * 8;
    // BR Xn: 0xD61F_0000 | (rn << 5)
    if (w2 & 0xFFFF_FC1F) != 0xD61F_0000 || ((w2 >> 5) & 0x1F) != rt {
        return None;
    }
    page_rva.checked_add(imm12)
}

/// Target of a `BL` at `rva`; `None` for any other instruction.
fn bl_target(rva: u32, w: u32) -> Option<u32> {
    if (w & 0xFC00_0000) != 0x9400_0000 {
        return None;
    }
    add_signed_rva(rva, sign_extend(u64::from(w & 0x03FF_FFFF), 26) * 4)
}

/// Decoded functions that cannot return to their caller: no `RET`, no `BR`, and every tail
/// call and every call at the end of the decoded code goes
/// to another such function (the compiler's `[[noreturn]]` helpers, `_invalid_parameter`
/// wrappers, throw helpers). Starts from all functions and removes each one with a way out
/// until nothing changes, so mutually recursive helpers stay in the set.
fn noreturn_functions(funcs: &BTreeMap<u32, DecodedFunction>) -> BTreeSet<u32> {
    noreturn_functions_assuming(funcs, &BTreeSet::new())
}

/// [`noreturn_functions`] for `funcs`, given that the functions in `assumed` (outside `funcs`)
/// are already known not to return.
fn noreturn_functions_assuming(
    funcs: &BTreeMap<u32, DecodedFunction>,
    assumed: &BTreeSet<u32>,
) -> BTreeSet<u32> {
    // Per function: whether it certainly has a way out, and the functions it returns through.
    let mut deps: BTreeMap<u32, Vec<u32>> = BTreeMap::new();
    let mut returns: BTreeSet<u32> = BTreeSet::new();
    for (&f, d) in funcs {
        let mut exit = d.insns.len() >= MAX_FUNCTION_INSNS;
        let mut through: Vec<u32> = Vec::new();
        let mut tail = |t: u32, exit: &mut bool| {
            if funcs.contains_key(&t) {
                through.push(t);
            } else if assumed.contains(&t) {
                // never returns: no way out through it
            } else {
                *exit = true; // an import thunk or an unresolved target
            }
        };
        for (&rva, &w) in &d.insns {
            // Any BR counts, even with a recovered jump table: a table may be incomplete, and a
            // function wrongly taken for one that never returns would cut its callers short.
            if (w & 0xFFFF_FC1F) == 0xD65F_0000 || (w & 0xFFFF_FC1F) == 0xD61F_0000 {
                exit = true;
            }
            if (w & 0xFC00_0000) == 0x1400_0000 {
                let off = sign_extend(u64::from(w & 0x03FF_FFFF), 26) * 4;
                if let Some(t) = add_signed_rva(rva, off)
                    && !d.insns.contains_key(&t)
                {
                    tail(t, &mut exit);
                }
            }
            if let Some(t) = conditional_branch_target(rva, w)
                && !d.insns.contains_key(&t)
            {
                tail(t, &mut exit);
            }
            if falls_through(w) && !d.insns.contains_key(&rva.saturating_add(4)) {
                match bl_target(rva, w) {
                    Some(t) => tail(t, &mut exit),
                    None => exit = true,
                }
            }
        }
        if exit {
            returns.insert(f);
        } else {
            deps.insert(f, through);
        }
    }
    loop {
        let newly: Vec<u32> = deps
            .iter()
            .filter(|(_, through)| through.iter().any(|t| returns.contains(t)))
            .map(|(&f, _)| f)
            .collect();
        if newly.is_empty() {
            break;
        }
        for f in newly {
            deps.remove(&f);
            returns.insert(f);
        }
    }
    deps.into_keys().collect()
}

/// Instructions decoded for one function, plus the jump tables recovered at its `BR` sites.
struct DecodedFunction {
    insns: BTreeMap<u32, u32>,
    /// `BR` instruction RVA -> case targets recovered from its jump table.
    jump_tables: BTreeMap<u32, Vec<u32>>,
    /// Direct `BL` targets and `B` tail calls: certainly code.
    callees: Vec<u32>,
    /// Executable addresses formed with ADR or ADRP+ADD that are not jump table parts: code
    /// (callbacks, leaf functions) or data placed in `.text`.
    code_refs: Vec<u32>,
    /// The function decoded an encoding compilers never emit (see [`is_implausible_word`]).
    implausible: bool,
    /// Data addresses formed with ADRP+ADD (a C++ ThrowInfo names code nothing else calls).
    data_refs: Vec<u32>,
}

/// Cap on instructions decoded per function.
const MAX_FUNCTION_INSNS: usize = 32_768;

/// Encodings no Windows compiler emits in user-mode code: the reserved group (UDF, including the
/// all-zero word), the unallocated groups, SME and SVE. Windows does not run SVE or SME code, and
/// MSVC places jump tables and constants inside `.text`, so a weakly referenced start that
/// decodes into one of these is data.
fn is_implausible_word(w: u32) -> bool {
    matches!((w >> 25) & 0xF, 0b0000..=0b0011) || is_undefined_word(w)
}

/// Words the architecture leaves undefined, which raise an exception when executed: the
/// reserved group (UDF and the rest of op0 = 0000 with bit 31 clear), the unallocated groups
/// op0 = 0001 and 0011, and SIMD structure loads and stores with bit 31 set (0xCCCCCCCC, the
/// padding MSVC puts after calls that do not return, is one). Lifting one as a trap is exact.
fn is_undefined_word(w: u32) -> bool {
    match (w >> 25) & 0xF {
        0b0000 => (w >> 31) == 0,
        0b0001 | 0b0011 => true,
        _ => (w & 0xBE00_0000) == 0x8C00_0000,
    }
}

/// Whether execution can continue at the next word after `w`.
fn falls_through(w: u32) -> bool {
    let is_b = (w & 0xFC00_0000) == 0x1400_0000;
    let is_br_or_ret = (w & 0xFFFF_FC1F) == 0xD61F_0000 || (w & 0xFFFF_FC1F) == 0xD65F_0000;
    // `brk #0xf000` is __debugbreak, which a handler may step over; other BRKs end the path
    // (clang's trap after calls that do not return, __fastfail).
    let is_brk = (w & 0xFFE0_001F) == 0xD420_0000 && (w >> 5) & 0xFFFF != 0xF000;
    !(is_b || is_br_or_ret || is_brk || is_undefined_word(w))
}

/// The decoded instructions of a function as a control flow graph, to find the value a register
/// holds where a straight-line run starts. Compilers load a jump table base into a register
/// once, before a loop around the `switch`, so it is not in the run that ends in `BR`.
///
/// Calls do not count as writing x0-x18: with interprocedural register allocation LLVM keeps a
/// table base in x14 across calls to functions it knows leave x14 alone. Getting a table wrong
/// cannot change what the program does, because the lifted `BR` still dispatches on the
/// address it computes at run time; the table only decides which targets get a direct label.
struct Cfg<'a> {
    fn_rva: u32,
    insns: &'a BTreeMap<u32, u32>,
    preds: BTreeMap<u32, Vec<u32>>,
}

impl<'a> Cfg<'a> {
    fn new(
        fn_rva: u32,
        insns: &'a BTreeMap<u32, u32>,
        jump_tables: &BTreeMap<u32, Vec<u32>>,
    ) -> Self {
        let mut preds: BTreeMap<u32, Vec<u32>> = BTreeMap::new();
        for (&rva, &w) in insns {
            let mut succ: Vec<u32> = Vec::new();
            if falls_through(w) {
                succ.push(rva.saturating_add(4));
            }
            if (w & 0xFC00_0000) == 0x1400_0000 {
                let off = sign_extend(u64::from(w & 0x03FF_FFFF), 26) * 4;
                succ.extend(add_signed_rva(rva, off));
            }
            succ.extend(conditional_branch_target(rva, w));
            if let Some(t) = jump_tables.get(&rva) {
                succ.extend(t.iter().copied());
            }
            for s in succ {
                if insns.contains_key(&s) {
                    preds.entry(s).or_default().push(rva);
                }
            }
        }
        Cfg {
            fn_rva,
            insns,
            preds,
        }
    }

    /// The address `reg` holds on entry to the instruction at `rva`, when every path from the
    /// function entry sets it to the same ADR or ADRP(+ADD) value, with the RVAs of the ADR and
    /// ADD instructions that form it.
    fn address_before(&self, rva: u32, reg: u32, depth: u32) -> Option<(u32, BTreeSet<u32>)> {
        if depth > 4 || reg == 31 {
            return None;
        }
        let mut defs: BTreeSet<u32> = BTreeSet::new();
        let mut seen: BTreeSet<u32> = BTreeSet::from([rva]);
        let mut work = vec![rva];
        while let Some(at) = work.pop() {
            if at == self.fn_rva {
                return None; // the register comes from the caller
            }
            // Code with no known predecessor is reached through a jump table that is not
            // recovered yet, often the very one being resolved: its case bodies loop back.
            let Some(preds) = self.preds.get(&at) else {
                continue;
            };
            for &p in preds {
                if gpr_writes(self.insns[&p]).contains(&Some(reg)) {
                    defs.insert(p);
                } else if seen.insert(p) {
                    work.push(p);
                }
            }
        }
        let mut value: Option<u32> = None;
        let mut insns = BTreeSet::new();
        for d in defs {
            let (v, from) = self.eval_def(d, reg, depth)?;
            if *value.get_or_insert(v) != v {
                return None;
            }
            insns.extend(from);
        }
        Some((value?, insns))
    }

    /// The address the instruction at `rva` writes to `reg`: ADR, ADRP, ADD #imm or MOV.
    fn eval_def(&self, rva: u32, reg: u32, depth: u32) -> Option<(u32, BTreeSet<u32>)> {
        let w = self.insns[&rva];
        if (w & 0x1F) != reg {
            return None;
        }
        if (w & 0x9F00_0000) == 0x1000_0000 {
            let immlo = u64::from((w >> 29) & 0x3);
            let immhi = u64::from((w >> 5) & 0x7FFFF);
            let t = add_signed_rva(rva, sign_extend((immhi << 2) | immlo, 21))?;
            return Some((t, BTreeSet::from([rva])));
        }
        if let Some((_, page)) = decode_adrp_rva(rva, w) {
            return Some((page, BTreeSet::new()));
        }
        if (w & 0xFF80_0000) == 0x9100_0000 {
            let rn = (w >> 5) & 0x1F;
            let shift = if (w & 0x0040_0000) != 0 { 12 } else { 0 };
            let imm = ((w >> 10) & 0xFFF) << shift;
            let (base, _) = self.address_before(rva, rn, depth + 1)?;
            return Some((base.checked_add(imm)?, BTreeSet::from([rva])));
        }
        if (w & 0xFFE0_FFE0) == 0xAA00_03E0 {
            return self.address_before(rva, (w >> 16) & 0x1F, depth + 1);
        }
        None
    }
}

/// A `BR` whose jump table could not be recovered from its own straight-line run, kept to retry
/// once the rest of the function is decoded.
struct PendingBr {
    run: Vec<(u32, u32)>,
    entry_bound: Option<(u32, u64)>,
}

/// Decodes the function at `fn_rva`, also from `extra` (addresses exceptions continue at).
fn decode_function_arm64(
    pe: &PeFile,
    fn_rva: u32,
    known_funcs: &BTreeSet<u32>,
    noreturn: &BTreeSet<u32>,
    extra: &BTreeSet<u32>,
) -> DecodedFunction {
    // Jump tables sit in `.text` too, sometimes right after a call that does not return. Decoding
    // falls through into them before the `BR` that uses them is found, so decode again with the
    // table bytes excluded whenever that happened.
    let mut barriers: Vec<(u32, u32)> = Vec::new();
    loop {
        let (decoded, tables) =
            decode_function_pass(pe, fn_rva, known_funcs, noreturn, &barriers, extra);
        // A range a branch jumps into is code, whatever the table guess said.
        let branch_targets: BTreeSet<u32> = decoded
            .insns
            .iter()
            .filter_map(|(&rva, &w)| {
                conditional_branch_target(rva, w).or_else(|| {
                    ((w & 0xFC00_0000) == 0x1400_0000).then(|| {
                        add_signed_rva(rva, sign_extend(u64::from(w & 0x03FF_FFFF), 26) * 4)
                    })?
                })
            })
            .collect();
        let overlapping: Vec<(u32, u32)> = tables
            .into_iter()
            .filter(|&(lo, hi)| decoded.insns.range(lo..hi).next().is_some())
            .filter(|&(lo, hi)| branch_targets.range(lo..hi).next().is_none())
            .filter(|r| !barriers.contains(r))
            .collect();
        if overlapping.is_empty() || barriers.len() > 64 {
            return decoded;
        }
        barriers.extend(overlapping);
    }
}

/// One decoding pass; returns the function and the byte ranges of the jump tables it recovered.
fn decode_function_pass(
    pe: &PeFile,
    fn_rva: u32,
    known_funcs: &BTreeSet<u32>,
    noreturn: &BTreeSet<u32>,
    barriers: &[(u32, u32)],
    extra: &BTreeSet<u32>,
) -> (DecodedFunction, Vec<(u32, u32)>) {
    let mut insns: BTreeMap<u32, u32> = BTreeMap::new();
    let mut jump_tables: BTreeMap<u32, Vec<u32>> = BTreeMap::new();
    let mut table_ranges: Vec<(u32, u32)> = Vec::new();
    let mut queue: VecDeque<u32> = VecDeque::new();
    let mut visited: BTreeSet<u32> = BTreeSet::new();
    let mut callees: Vec<u32> = Vec::new();
    let mut implausible = false;
    // Code addresses formed with ADR or ADRP+ADD: (instruction RVA, target). They become code
    // references once decoding finishes, unless they turned out to form a jump table anchor or
    // base.
    let mut address_taken: Vec<(u32, u32)> = Vec::new();
    let mut data_refs: Vec<u32> = Vec::new();
    let mut jump_table_addr_insns: BTreeSet<u32> = BTreeSet::new();
    // Run start -> (index register, entry count) proven by the `CMP; B.LS/B.LO` whose taken edge
    // is the only known way into it, for jump tables placed behind such a branch.
    let mut entry_bounds: BTreeMap<u32, (u32, u64)> = BTreeMap::new();
    let mut pending: BTreeMap<u32, PendingBr> = BTreeMap::new();
    let in_barrier = |rva: u32| barriers.iter().any(|&(lo, hi)| rva >= lo && rva < hi);

    queue.push_back(fn_rva);
    visited.insert(fn_rva);
    for &r in extra {
        if r & 3 == 0 && visited.insert(r) {
            queue.push_back(r);
        }
    }

    loop {
        while let Some(mut cur) = queue.pop_front() {
            let entry_bound = entry_bounds.get(&cur).copied();
            let mut recent_adrp: [Option<u32>; 32] = [None; 32];
            // The straight-line run decoded so far, for jump table pattern matching at `BR`.
            let mut run: Vec<(u32, u32)> = Vec::new();
            while insns.len() < MAX_FUNCTION_INSNS {
                if insns.contains_key(&cur) || in_barrier(cur) || !is_exec_rva(pe, cur) {
                    break;
                }
                let Some(w) = read_word(pe, cur) else {
                    break;
                };
                implausible |= is_implausible_word(w);
                insns.insert(cur, w);
                run.push((cur, w));
                let next = cur.saturating_add(4);

                // Discover address-taken leaf functions formed via ADR or ADRP+ADD.
                if (w & 0x9F00_0000) == 0x1000_0000 {
                    // ADR Xd, target
                    let immlo = u64::from((w >> 29) & 0x3);
                    let immhi = u64::from((w >> 5) & 0x7FFFF);
                    let imm = sign_extend((immhi << 2) | immlo, 21);
                    if let Some(t) = add_signed_rva(cur, imm)
                        && (t & 3) == 0
                        && is_exec_rva(pe, t)
                    {
                        address_taken.push((cur, t));
                    }
                } else if let Some((rd, page)) = decode_adrp_rva(cur, w) {
                    recent_adrp[rd as usize] = Some(page);
                } else if (w & 0xFF80_0000) == 0x9100_0000 {
                    // ADD Xd, Xn, #imm12
                    let rn = ((w >> 5) & 0x1F) as usize;
                    let rd = (w & 0x1F) as usize;
                    let shift12 = (w & 0x0040_0000) != 0;
                    let imm12 = ((w >> 10) & 0xFFF) << (if shift12 { 12 } else { 0 });
                    if let Some(page) = recent_adrp[rn]
                        && let Some(t) = page.checked_add(imm12)
                    {
                        if (t & 3) == 0 && is_exec_rva(pe, t) {
                            address_taken.push((cur, t));
                        } else if pe.rva_to_offset(t).is_some() {
                            data_refs.push(t);
                        }
                    }
                    if rd < 31 {
                        recent_adrp[rd] = None;
                    }
                }

                // B (0x1400_0000) / BL (0x9400_0000)
                if (w & 0x7C00_0000) == 0x1400_0000 {
                    let is_bl = (w & 0x8000_0000) != 0;
                    let off = sign_extend(u64::from(w & 0x03FF_FFFF), 26) * 4;
                    if let Some(t) = add_signed_rva(cur, off)
                        && is_exec_rva(pe, t)
                    {
                        if is_bl || (t != fn_rva && known_funcs.contains(&t)) {
                            callees.push(t);
                        } else if visited.insert(t) {
                            queue.push_back(t);
                        } else {
                            entry_bounds.remove(&t);
                        }
                    }
                    if is_bl {
                        if add_signed_rva(cur, off).is_some_and(|t| noreturn.contains(&t)) {
                            break;
                        }
                        cur = next;
                        continue;
                    }
                    break;
                }
                if let Some(t) = conditional_branch_target(cur, w) {
                    if is_exec_rva(pe, t) {
                        if visited.insert(t) {
                            queue.push_back(t);
                            if let Some(bound) = taken_branch_bound(&run) {
                                entry_bounds.insert(t, bound);
                            }
                        } else {
                            entry_bounds.remove(&t);
                        }
                    }
                    cur = next;
                    continue;
                }
                // BR Xn: a jump table dispatch when the preceding code matches the pattern.
                if (w & 0xFFFF_FC1F) == 0xD61F_0000 {
                    match recover_jump_table_arm64(pe, &run, entry_bound, known_funcs, None) {
                        Some(table) => {
                            jump_table_addr_insns.extend(&table.address_insns);
                            table_ranges.push(table.bytes);
                            for &t in &table.targets {
                                if visited.insert(t) {
                                    queue.push_back(t);
                                }
                            }
                            jump_tables.insert(cur, table.targets);
                        }
                        None => {
                            pending.insert(
                                cur,
                                PendingBr {
                                    run: std::mem::take(&mut run),
                                    entry_bound,
                                },
                            );
                        }
                    }
                    break;
                }
                // RET, BRK, and UDF or unallocated words (the guard or padding compilers put
                // after calls that do not return)
                if !falls_through(w) {
                    break;
                }
                cur = next;
            }
        }

        // Retry the `BR`s left over with the whole function's control flow, which can follow a
        // table base back to where it was loaded before a loop.
        let mut recovered: Vec<(u32, JumpTable)> = Vec::new();
        {
            let cfg = Cfg::new(fn_rva, &insns, &jump_tables);
            for (&br, p) in &pending {
                if let Some(table) =
                    recover_jump_table_arm64(pe, &p.run, p.entry_bound, known_funcs, Some(&cfg))
                {
                    recovered.push((br, table));
                }
            }
        }
        if recovered.is_empty() {
            break;
        }
        // The case bodies decoded from here on can reuse the base register (x14 = x27 in a
        // case, then reloaded before the loop goes round), which would make a second look at
        // the same `BR` ambiguous. The table found now stays: see [`Cfg`] for why a wrong one
        // is harmless as long as it is not also a decoding barrier, so tables found through the
        // control flow (whose base may be a stale guess) never become one: they are the
        // compiler-style tables in `.rdata` anyway.
        for (br, table) in recovered {
            pending.remove(&br);
            jump_table_addr_insns.extend(&table.address_insns);
            for &t in &table.targets {
                if visited.insert(t) {
                    queue.push_back(t);
                }
            }
            jump_tables.insert(br, table.targets);
        }
    }

    let code_refs = address_taken
        .into_iter()
        .filter(|(insn_rva, _)| !jump_table_addr_insns.contains(insn_rva))
        .map(|(_, target)| target)
        .collect();
    (
        DecodedFunction {
            insns,
            jump_tables,
            callees,
            code_refs,
            implausible,
            data_refs,
        },
        table_ranges,
    )
}

/// Target RVA of B.cond, CBZ/CBNZ or TBZ/TBNZ; `None` for any other instruction.
fn conditional_branch_target(rva: u32, w: u32) -> Option<u32> {
    let off = if (w & 0xFF00_0010) == 0x5400_0000 || (w & 0x7E00_0000) == 0x3400_0000 {
        // B.cond: 01010100 imm19 0 cond; CBZ/CBNZ: sf 011010 op imm19 rt
        sign_extend(u64::from((w >> 5) & 0x7FFFF), 19) * 4
    } else if (w & 0x7E00_0000) == 0x3600_0000 {
        // TBZ/TBNZ: b5 011011 op b40 imm14 rt
        sign_extend(u64::from((w >> 5) & 0x3FFF), 14) * 4
    } else {
        return None;
    };
    add_signed_rva(rva, off)
}

struct JumpTable {
    /// RVAs of the ADR/ADRP+ADD instructions forming the anchor and the table base. They take
    /// addresses of code or data, not of functions.
    address_insns: BTreeSet<u32>,
    targets: Vec<u32>,
    /// The table's bytes, `[start, end)`.
    bytes: (u32, u32),
}

/// General-purpose registers an instruction writes, for the backwards def search below. It may
/// over-report (that only makes a jump table pattern fail to match) but never misses a write.
fn gpr_writes(w: u32) -> [Option<u32>; 4] {
    let rd = w & 0x1F;
    let rn = (w >> 5) & 0x1F;
    let rt2 = (w >> 10) & 0x1F;
    let rs = (w >> 16) & 0x1F;
    let op0 = (w >> 25) & 0xF;
    match op0 {
        // Data processing (immediate) and data processing (register)
        0b1000 | 0b1001 | 0b0101 | 0b1101 => [Some(rd), None, None, None],
        // SIMD & FP data processing: FMOV/UMOV/FCVTZS and friends write general registers.
        0b0111 | 0b1111 => [Some(rd), None, None, None],
        // Branches, exception generation and system instructions
        0b1010 | 0b1011 => {
            if (w & 0xFC00_0000) == 0x9400_0000 || (w & 0xFFFF_FC1F) == 0xD63F_0000 {
                [Some(30), None, None, None]
            } else if (w & 0xFFD0_0000) == 0xD510_0000 {
                // MSR/MRS/SYS/SYSL: only the L=1 forms write Rt.
                [((w & 0x0020_0000) != 0).then_some(rd), None, None, None]
            } else {
                [None, None, None, None]
            }
        }
        // Loads and stores
        _ if (op0 & 0b0101) == 0b0100 => {
            if (w & 0x0400_0000) != 0 {
                // SIMD & FP loads and stores only write the base on writeback.
                [Some(rn), None, None, None]
            } else if (w & 0x3A00_0000) == 0x2800_0000 && (w & 0x0040_0000) == 0 {
                // STP/STNP: only the base on writeback.
                [Some(rn), None, None, None]
            } else if (w & 0x3800_0000) == 0x3800_0000
                && (w & 0x3F20_0C00) != 0x3820_0000
                && ((w >> 22) & 3) == 0
            {
                // STR/STRB/STRH (not an LSE atomic): only the base on writeback.
                [Some(rn), None, None, None]
            } else if (w & 0x3B00_0000) == 0x3900_0000 || (w & 0x3B20_0C00) == 0x3820_0800 {
                // LDR* (unsigned immediate or register offset) has no writeback, so the base
                // still holds the table address in `adr x10, tbl; ldrsb x9, [x10, w8, uxtw]`.
                [Some(rd), None, None, None]
            } else if (w & 0x3B20_0000) == 0x3800_0000 {
                // LDUR/LDTR and LDR* pre/post-index: bits 20:12 are the offset, not a register.
                let writeback = (w >> 10) & 1 != 0;
                [Some(rd), writeback.then_some(rn), None, None]
            } else if (w & 0x3F00_0000) == 0x0800_0000 {
                // Exclusives, acquire/release and CAS: Rt, Rt2 (LDXP), the status register
                // (STXR) or compared register Rs, and Rs+1 for CASP.
                [Some(rd), Some(rt2), Some(rs), Some((rs + 1) & 31)]
            } else {
                // Other loads, load pairs and atomics.
                let second = if (w & 0x3A00_0000) == 0x2800_0000 {
                    rt2
                } else {
                    rs
                };
                [Some(rd), Some(second), Some(rn), None]
            }
        }
        _ => [None, None, None, None],
    }
}

/// Index in `run[..before]` of the last instruction writing `reg`.
fn find_def(run: &[(u32, u32)], before: usize, reg: u32) -> Option<usize> {
    (0..before)
        .rev()
        .find(|&i| gpr_writes(run[i].1).contains(&Some(reg)))
}

/// Address an `ADR Xd` or `ADRP Xd` + `ADD Xd, Xd, #lo12` pair puts in `reg`, with the RVAs of
/// the instructions that complete it. A register set before the run started is followed through
/// `cfg` when one is given.
fn resolve_address_def(
    run: &[(u32, u32)],
    before: usize,
    reg: u32,
    cfg: Option<&Cfg>,
) -> Option<(u32, BTreeSet<u32>)> {
    let Some(i) = find_def(run, before, reg) else {
        return cfg?.address_before(run.first()?.0, reg, 0);
    };
    let (rva, w) = run[i];
    if (w & 0x9F00_0000) == 0x1000_0000 && (w & 0x1F) == reg {
        let immlo = u64::from((w >> 29) & 0x3);
        let immhi = u64::from((w >> 5) & 0x7FFFF);
        return Some((
            add_signed_rva(rva, sign_extend((immhi << 2) | immlo, 21))?,
            BTreeSet::from([rva]),
        ));
    }
    if (w & 0xFF80_0000) == 0x9100_0000 && (w & 0x1F) == reg {
        let rn = (w >> 5) & 0x1F;
        let shift = if (w & 0x0040_0000) != 0 { 12 } else { 0 };
        let imm = ((w >> 10) & 0xFFF) << shift;
        let page = match find_def(run, i, rn) {
            Some(j) => {
                let (adrp_rva, adrp_w) = run[j];
                let (adrp_rd, page) = decode_adrp_rva(adrp_rva, adrp_w)?;
                (adrp_rd == rn).then_some(page)?
            }
            None => cfg?.address_before(run.first()?.0, rn, 1)?.0,
        };
        return Some((page.checked_add(imm)?, BTreeSet::from([rva])));
    }
    None
}

/// Whether `w` may change NZCV. Over-reports: every call and system instruction counts, and so
/// does anything unallocated.
fn may_set_flags(w: u32) -> bool {
    let s_bit = (w & 0x2000_0000) != 0;
    match (w >> 25) & 0xF {
        // Data processing (immediate): ADDS/SUBS, ANDS
        0b1000 | 0b1001 => {
            ((w & 0x1F00_0000) == 0x1100_0000 && s_bit)
                || ((w & 0x1F80_0000) == 0x1200_0000 && (w >> 29) & 3 == 3)
        }
        // Data processing (register): ADDS/SUBS, ANDS/BICS, ADCS/SBCS, CCMP/CCMN, SETF, RMIF
        0b0101 | 0b1101 => {
            ((w & 0x1F00_0000) == 0x0B00_0000 && s_bit)
                || ((w & 0x1F00_0000) == 0x0A00_0000 && (w >> 29) & 3 == 3)
                || ((w & 0x1FE0_0000) == 0x1A00_0000 && s_bit)
                || (w & 0x1FE0_0000) == 0x1A40_0000
        }
        // SIMD and FP: only FCMP/FCMPE and FCCMP/FCCMPE
        0b0111 | 0b1111 => (w & 0x5F20_FC07) == 0x1E20_2000 || (w & 0x5F20_0C00) == 0x1E20_0400,
        // B, CBZ/CBNZ, TBZ/TBNZ and B.cond leave NZCV alone
        0b1010 | 0b1011 => {
            let is_b = (w & 0xFC00_0000) == 0x1400_0000;
            let is_cbz_tbz = (w & 0x7C00_0000) == 0x3400_0000;
            let is_bcond = (w & 0xFF00_0010) == 0x5400_0000;
            !(is_b || is_cbz_tbz || is_bcond)
        }
        op0 if (op0 & 0b0101) == 0b0100 => false,
        _ => true,
    }
}

/// `(register, count)` when `run` ends in `CMP Rn, #imm` + `B.LS`/`B.LO`: on the taken edge `Rn`
/// is below `count`. Clang emits this when the default case is the likely fall-through; GCC may
/// schedule instructions that leave NZCV and `Rn` alone between the two (`mov x22, x9`).
fn taken_branch_bound(run: &[(u32, u32)]) -> Option<(u32, u64)> {
    let (&(_, bcond), before) = run.split_last()?;
    if (bcond & 0xFF00_0010) != 0x5400_0000 {
        return None;
    }
    let i = before
        .iter()
        .rposition(|&(_, w)| (w & 0x7F00_001F) == 0x7100_001F || may_set_flags(w))?;
    let cmp = before[i].1;
    if (cmp & 0x7F00_001F) != 0x7100_001F {
        return None;
    }
    let rn = (cmp >> 5) & 0x1F;
    if before[i + 1..]
        .iter()
        .any(|&(_, w)| gpr_writes(w).contains(&Some(rn)))
    {
        return None;
    }
    let shift = if (cmp & 0x0040_0000) != 0 { 12 } else { 0 };
    let imm = u64::from((cmp >> 10) & 0xFFF) << shift;
    match bcond & 0xF {
        9 => Some((rn, imm + 1)), // B.LS
        3 => Some((rn, imm)),     // B.LO
        _ => None,
    }
}

/// Number of table entries, from the `CMP Widx, #imm` + `B.HI`/`B.HS` range check guarding the
/// lookup, or from `entry_bound` (see [`taken_branch_bound`]) when the run starts after the check.
/// `MOV` copies of the index register are followed.
fn jump_table_bound(
    run: &[(u32, u32)],
    load_idx: usize,
    index_reg: u32,
    entry_bound: Option<(u32, u64)>,
) -> Option<u64> {
    let mut regs: BTreeSet<u32> = BTreeSet::from([index_reg]);
    let mut pending_cond: Option<u32> = None;
    for i in (0..load_idx).rev() {
        let w = run[i].1;
        if (w & 0xFF00_0010) == 0x5400_0000 {
            let cond = w & 0xF;
            // B.HI / B.HS to the default case, or B.GT / B.GE (a negative index is undefined
            // behaviour in the program, so the signed check bounds it as well).
            if matches!(cond, 8 | 2 | 12 | 10) {
                pending_cond = Some(cond);
            }
            continue;
        }
        // CMP Rn, #imm (SUBS ZR, Rn, #imm)
        if (w & 0x7F00_001F) == 0x7100_001F {
            let rn = (w >> 5) & 0x1F;
            let shift = if (w & 0x0040_0000) != 0 { 12 } else { 0 };
            let imm = u64::from((w >> 10) & 0xFFF) << shift;
            if !regs.contains(&rn) && !copied_before(run, i, rn, &regs) {
                return None;
            }
            return match pending_cond {
                Some(8 | 12) => Some(imm + 1), // B.HI / B.GT default
                Some(2 | 10) => Some(imm),     // B.HS / B.GE default
                _ => None,
            };
        }
        // CCMP Rn, #imm5, #nzcv, cond: when cond fails, NZCV = nzcv. If that value takes the
        // branch to the default, falling through means cond held and Rn passed the check.
        if (w & 0x7FE0_0C10) == 0x7A40_0800 {
            let rn = (w >> 5) & 0x1F;
            let imm = u64::from((w >> 16) & 0x1F);
            let (n, z, c, v) = ((w >> 3) & 1, (w >> 2) & 1, (w >> 1) & 1, w & 1);
            if !regs.contains(&rn) && !copied_before(run, i, rn, &regs) {
                return None;
            }
            return match pending_cond {
                Some(8) if c == 1 && z == 0 => Some(imm + 1),
                Some(2) if c == 1 => Some(imm),
                Some(12) if z == 0 && n == v => Some(imm + 1),
                Some(10) if n == v => Some(imm),
                _ => None,
            };
        }
        // The index is a bit field: AND with a low mask, UBFX, LSR or UXTB/UXTH. That bounds
        // it whatever the branches before tested.
        if let Some(count) = bit_field_bound(w)
            && regs.contains(&(w & 0x1F))
        {
            return (count <= 4096).then_some(count);
        }
        // MOV Rd, Rm (ORR Rd, ZR, Rm): before this point the index lived in Rm.
        if (w & 0x7FE0_FFE0) == 0x2A00_03E0 {
            if regs.remove(&(w & 0x1F)) {
                regs.insert((w >> 16) & 0x1F);
            }
            continue;
        }
        if pending_cond.is_some() && may_set_flags(w) {
            // The B.HI/B.HS tests flags this instruction set, not a range check.
            return None;
        }
        if gpr_writes(w).iter().flatten().any(|r| regs.contains(r)) {
            // The index is computed between the range check and the lookup; give up.
            return None;
        }
    }
    entry_bound
        .filter(|(reg, _)| pending_cond.is_none() && regs.contains(reg))
        .map(|(_, count)| count)
}

/// Number of values the result of `w` can take when `w` extracts an unsigned bit field into
/// Rd: AND (immediate) with a mask of low bits, or UBFM with imms >= immr (UBFX, LSR, UXTB,
/// UXTH).
fn bit_field_bound(w: u32) -> Option<u64> {
    let is_64 = (w & 0x8000_0000) != 0;
    if (w & 0x7F80_0000) == 0x1200_0000 {
        // AND (immediate), not ANDS
        let mask = decode_bitmasks((w >> 22) & 1, (w >> 10) & 0x3F, (w >> 16) & 0x3F, is_64)?;
        return (mask & mask.wrapping_add(1) == 0).then(|| mask.wrapping_add(1));
    }
    if (w & 0x7F80_0000) == 0x5300_0000 {
        // UBFM
        let immr = (w >> 16) & 0x3F;
        let imms = (w >> 10) & 0x3F;
        if imms >= immr && imms - immr < 63 {
            return Some(1u64 << (imms - immr + 1));
        }
    }
    None
}

/// Value of an extended-register operand before its shift (UXTB ... SXTX).
fn extend_value(opt: u32, v: u64) -> u64 {
    match opt {
        0 => v & 0xFF,
        1 => v & 0xFFFF,
        2 => v & 0xFFFF_FFFF,
        4 => sign_extend(v & 0xFF, 8) as u64,
        5 => sign_extend(v & 0xFFFF, 16) as u64,
        6 => sign_extend(v & 0xFFFF_FFFF, 32) as u64,
        _ => v,
    }
}

/// Whether `reg` holds the same value as one of `regs` at `run[at]`, through an earlier
/// `MOV` between them that nothing overwrote since (`mov w8, w0; cmp w0, #N`).
fn copied_before(run: &[(u32, u32)], at: usize, reg: u32, regs: &BTreeSet<u32>) -> bool {
    for i in (0..at).rev() {
        let w = run[i].1;
        if (w & 0x7FE0_FFE0) == 0x2A00_03E0 {
            let (rd, rm) = (w & 0x1F, (w >> 16) & 0x1F);
            if (rd == reg && regs.contains(&rm)) || (rm == reg && regs.contains(&rd)) {
                return true;
            }
        }
        if gpr_writes(w)
            .iter()
            .flatten()
            .any(|r| *r == reg || regs.contains(r))
        {
            return false;
        }
    }
    false
}

/// Recovers the case targets of a compiler-generated jump table ending in `BR Xt`:
///
/// ```text
///   cmp   wIdx, #N-1 ; b.hi default
///   adrp  xTab, table ; add xTab, xTab, :lo12:table     (or adr xTab, table)
///   adr   xAnc, anchor
///   ldrb  wEnt, [xTab, xIdx]           (ldrh/ldr/ldrsw/... [xTab, xIdx, lsl #size])
///   add   xT, xAnc, xEnt, lsl #2       (or wEnt, sxtw #2)
///   br    xT
/// ```
fn recover_jump_table_arm64(
    pe: &PeFile,
    run: &[(u32, u32)],
    entry_bound: Option<(u32, u64)>,
    known_funcs: &BTreeSet<u32>,
    cfg: Option<&Cfg>,
) -> Option<JumpTable> {
    let br_idx = run.len().checked_sub(1)?;
    let target_reg = (run[br_idx].1 >> 5) & 0x1F;

    // xT = xAnc + transform(xEnt)
    let add_idx = find_def(run, br_idx, target_reg)?;
    let add_w = run[add_idx].1;
    // How the ADD (or SUB, for tables of backward offsets as in memcmp) turns the loaded entry
    // into a byte offset: an extend option (`None` for the shifted-register form, where only
    // LSL makes sense) and a left shift.
    let is_sub = (add_w & 0x4000_0000) != 0;
    let (extend, amt) = if (add_w & 0xBF20_0000) == 0x8B00_0000 {
        if (add_w >> 22) & 3 != 0 {
            return None;
        }
        (None, (add_w >> 10) & 0x3F)
    } else if (add_w & 0xBFE0_0000) == 0x8B20_0000 {
        (Some((add_w >> 13) & 7), (add_w >> 10) & 7)
    } else {
        return None;
    };
    if (add_w & 0x1F) != target_reg {
        return None;
    }
    let anchor_reg = (add_w >> 5) & 0x1F;
    let entry_reg = (add_w >> 16) & 0x1F;

    let (anchor, anchor_insns) = resolve_address_def(run, add_idx, anchor_reg, cfg)?;

    // wEnt = load [xTab, xIdx, ...] (register offset, general-purpose)
    let load_idx = find_def(run, add_idx, entry_reg)?;
    let load_w = run[load_idx].1;
    if (load_w & 0x3F20_0C00) != 0x3820_0800 || (load_w & 0x1F) != entry_reg {
        return None;
    }
    let size = (load_w >> 30) & 3;
    let opc = (load_w >> 22) & 3;
    let scaled = (load_w >> 12) & 1 != 0;
    if opc == 0 || size == 3 || (size > 0 && !scaled) {
        return None;
    }
    let table_reg = (load_w >> 5) & 0x1F;
    let index_reg = (load_w >> 16) & 0x1F;
    let (table, table_insns) = resolve_address_def(run, load_idx, table_reg, cfg)?;

    // Without a range check (a switch over an enum, or an index the compiler proved small) the
    // table length is unknown. Read it until an entry leaves the function, which reads every
    // real entry and maybe a few of the next table's: those still land on instruction
    // boundaries of this function, so they only add labels. Only done for tables outside
    // executable sections, so the reading never runs into code.
    let bound = jump_table_bound(run, load_idx, index_reg, entry_bound);
    let extent = match bound {
        Some(count) if count == 0 || count > 4096 => return None,
        Some(_) => None,
        None if is_exec_rva(pe, table) => return None,
        None => {
            let br = run.last()?.0;
            Some(function_extent(pe, br).or_else(|| neighbour_extent(known_funcs, br))?)
        }
    };
    let count = bound.unwrap_or(MAX_OPEN_TABLE_ENTRIES) as u32;
    let entry_bytes = 1u32 << size;
    let mut targets = BTreeSet::new();
    let mut read = 0u32;
    while read < count {
        let Some(bytes) = table
            .checked_add(read * entry_bytes)
            .and_then(|a| pe.read_bytes_at_rva(a, entry_bytes as usize))
        else {
            break;
        };
        let raw = bytes
            .iter()
            .rev()
            .fold(0u64, |acc, &b| (acc << 8) | u64::from(b));
        let bits = 8 * entry_bytes;
        let loaded = match opc {
            1 => raw,                                             // LDRB/LDRH/LDR W
            2 => sign_extend(raw, bits) as u64,                   // LDRS* to X
            _ => u64::from(sign_extend(raw, bits) as u64 as u32), // LDRS* to W
        };
        let offset = extend.map_or(loaded, |opt| extend_value(opt, loaded)) << amt;
        let target = if is_sub {
            u64::from(anchor).wrapping_sub(offset)
        } else {
            u64::from(anchor).wrapping_add(offset)
        };
        let target = u32::try_from(target).ok();
        let valid = target.filter(|&t| {
            (t & 3) == 0 && is_exec_rva(pe, t) && extent.is_none_or(|(lo, hi)| t >= lo && t < hi)
        });
        match valid {
            Some(t) => targets.insert(t),
            None if extent.is_some() => break,
            None => return None,
        };
        read += 1;
    }
    if targets.is_empty() || (extent.is_none() && read < count) {
        return None;
    }
    Some(JumpTable {
        address_insns: anchor_insns.into_iter().chain(table_insns).collect(),
        // An open-ended table is not a decoding barrier: it is not in `.text`.
        bytes: if extent.is_none() {
            (table, table.checked_add(count * entry_bytes)?)
        } else {
            (table, table)
        },
        targets: targets.into_iter().collect(),
    })
}

/// Cap on the entries read from a jump table whose length is unknown.
const MAX_OPEN_TABLE_ENTRIES: u64 = 256;

/// The known function starts around `rva`, for code without `.pdata` (MinGW builds often have
/// it for only a few functions).
fn neighbour_extent(known_funcs: &BTreeSet<u32>, rva: u32) -> Option<(u32, u32)> {
    let lo = *known_funcs.range(..=rva).next_back()?;
    let hi = known_funcs
        .range(rva.saturating_add(1)..)
        .next()
        .copied()
        .unwrap_or(u32::MAX);
    Some((lo, hi))
}

/// `[start, end)` of the `.pdata` function holding `rva`. The end comes from the packed unwind
/// data, or from the FunctionLength field of the `.xdata` record.
fn function_extent(pe: &PeFile, rva: u32) -> Option<(u32, u32)> {
    pe.runtime_functions.iter().find_map(|rf| {
        let end = if rf.end_rva > rf.begin_rva {
            rf.end_rva
        } else {
            let header = read_word(pe, rf.unwind_rva)?;
            rf.begin_rva.checked_add((header & 0x3_FFFF) * 4)?
        };
        (rva >= rf.begin_rva && rva < end).then_some((rf.begin_rva, end))
    })
}

/// Everything the per-instruction lifter needs to know about the enclosing function and module.
struct LiftCtx<'a> {
    rva_offset: u32,
    insns: &'a BTreeMap<u32, u32>,
    jump_tables: &'a BTreeMap<u32, Vec<u32>>,
    known_funcs: &'a BTreeSet<u32>,
    iat_thunks: &'a BTreeMap<u32, &'a ResolvedImport>,
    nonlocal: &'a BTreeMap<u32, NonLocal>,
    /// Addresses exceptions continue at while this function's C frame is live.
    resume: &'a BTreeSet<u32>,
}

/// A guest function implementing setjmp or longjmp itself (MinGW links its own
/// `__mingw_setjmp`/`__mingw_longjmp` into the program instead of importing them).
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum NonLocal {
    SetJmp,
    LongJmp,
}

/// Recognizes a setjmp or longjmp written in AArch64: a leaf of at most 64 straight-line
/// instructions ending in RET. setjmp stores x29/x30 to the buffer in x0, copies SP out and
/// returns 0; longjmp loads x29/x30 from the buffer in x0, moves a register into SP and returns
/// the value it got in x1.
fn classify_nonlocal(fn_rva: u32, insns: &BTreeMap<u32, u32>) -> Option<NonLocal> {
    let mut body = Vec::new();
    let mut rva = fn_rva;
    loop {
        let w = *insns.get(&rva)?;
        body.push(w);
        if (w & 0xFFFF_FC1F) == 0xD65F_0000 {
            break;
        }
        let is_branch = matches!((w >> 25) & 0xF, 0b1010 | 0b1011)
            && (w & 0xFFFF_F01F) != 0xD503_201F // hints (PAC, BTI) are fine
            && (w & 0xFFD0_0000) != 0xD510_0000; // so are MRS/MSR of FPCR/FPSR
        if is_branch || body.len() > 64 {
            return None;
        }
        rva = rva.checked_add(4)?;
    }
    let [.., before_ret, _] = body[..] else {
        return None;
    };
    // STP/LDP X29, X30, [X0, #imm] (signed offset)
    let pair_fp_lr = |load: bool| {
        body.iter()
            .any(|&w| (w & 0xFFC0_7FFF) == (if load { 0xA940_781D } else { 0xA900_781D }))
    };
    let sp_to_reg = body.iter().any(|&w| (w & 0xFFFF_FFE0) == 0x9100_03E0); // mov xN, sp
    let reg_to_sp = body.iter().any(|&w| (w & 0xFFFF_FC1F) == 0x9100_001F); // mov sp, xN
    let returns_zero = before_ret == 0xD280_0000 || before_ret == 0x2A1F_03E0; // mov x0, #0 / mov w0, wzr
    // mov x0, x1 / mov w0, w1, or MinGW's `cmp w1, #0; csinc w0, w1, wzr, ne`, which returns
    // 1 for a value of 0 (any condition and width: CSINC Rd=0, Rn=1, Rm=ZR).
    let returns_x1 = matches!(before_ret, 0xAA01_03E0 | 0x2A01_03E0)
        || (before_ret & 0x7FFF_0FFF) == 0x1A9F_0420;
    if pair_fp_lr(false) && sp_to_reg && returns_zero {
        Some(NonLocal::SetJmp)
    } else if pair_fp_lr(true) && reg_to_sp && returns_x1 {
        Some(NonLocal::LongJmp)
    } else {
        None
    }
}

const A64_SETJMP_PREPARE: &str = "rt_a64_sj_prepare(";
const EH_CAPTURE_CONTEXT: &str = "rt_api_eh_capture_context";
/// Gives the resume record and the guest-setjmp record of one function the same identity. The
/// two records are distinct objects, so their addresses are compared as integers.
const PAIR_WITH_A64_SETJMP: &str = "{ uintptr_t _e = (uintptr_t)&_ehf, _s = (uintptr_t)&_a64sjf; const void *_lo = (const void *)(_e < _s ? _e : _s); _ehf.low = _lo; _a64sjf.low = _lo; }";
/// The function's guest-setjmp record (see `RtA64SjFrame` in the ARM64 glue).
const A64_SETJMP_FRAME_DECL: &str =
    "volatile RtA64SjFrame _a64sjf __attribute__((cleanup(rt_a64_sj_frame_end))) = { 0 };";

fn lift_function_arm64(ctx: &LiftCtx, fn_rva: u32) -> LiftedFunction {
    let rva_offset = ctx.rva_offset;
    let mut body = Vec::with_capacity(ctx.insns.len() * 2 + 2);
    let label_rvas: Vec<u32> = ctx.insns.keys().copied().collect();
    body.push(format!(
        "const uint64_t _mod_base = g_image_base + 0x{rva_offset:x}ULL; (void)_mod_base;"
    ));
    // Exceptions resume at these addresses while this function's C frame is live, and so does
    // RtlRestoreContext with a context RtlCaptureContext took here.
    let mut targets: BTreeSet<u32> = ctx
        .resume
        .iter()
        .copied()
        .filter(|r| ctx.insns.contains_key(r))
        .collect();
    for (&rva, &w) in ctx.insns {
        let next = rva.saturating_add(4);
        if bl_target(rva, w)
            .and_then(|t| ctx.iat_thunks.get(&t))
            .is_some_and(|imp| imp.lowering_symbol == EH_CAPTURE_CONTEXT)
            && ctx.insns.contains_key(&next)
        {
            targets.insert(next);
        }
    }
    let combined_fn = rva_offset.saturating_add(fn_rva);
    if !targets.is_empty() {
        let t: Vec<u32> = targets.into_iter().collect();
        body.extend(crate::x64::eh::resume_prologue(combined_fn, &t));
    }
    if let Some(&first_rva) = label_rvas.first()
        && first_rva != fn_rva
    {
        body.push(format!("goto L_{fn_rva:x};"));
    }
    for (&rva, &w) in ctx.insns {
        body.push(format!("L_{rva:x}: ;"));
        lift_arm64_word(ctx, rva, w, &mut body);
        // Decoding stopped after this instruction (at a jump table, the end of the section or
        // the size cap), so falling through would land on whatever label comes next instead.
        let next = rva.saturating_add(4);
        if falls_through(w) && !ctx.insns.contains_key(&next) {
            body.push(format!(
                "rt_trap(\"ARM64 code at RVA 0x{rva:x} runs into undecoded bytes at 0x{next:x}\");"
            ));
        }
    }
    let has_setjmp = body.iter().any(|s| s.contains(A64_SETJMP_PREPARE));
    if has_setjmp {
        // Where the setjmps in this function register; it unregisters when the function returns.
        body.insert(0, A64_SETJMP_FRAME_DECL.to_string());
    }
    if let Some(push) = body.iter().position(|s| s.starts_with("rt_eh_frame_push(")) {
        if has_setjmp {
            body.insert(push + 1, PAIR_WITH_A64_SETJMP.to_string());
        }
        body.insert(0, crate::x64::eh::RESUME_FRAME_DECL.to_string());
    }
    let combined = combined_fn;
    LiftedFunction {
        rva: combined,
        name: format!("fn_{combined:x}"),
        body_statements: body,
        label_rvas,
        resume_points: Vec::new(),
        resumable: false,
    }
}

/// Emits a conditional branch. A target outside the decoded instructions (for example past the
/// per-function cap) traps with its RVA instead of silently falling through.
fn emit_cond_branch(ctx: &LiftCtx, rva: u32, cond: &str, target: u32, out: &mut Vec<String>) {
    if ctx.insns.contains_key(&target) {
        out.push(format!("if ({cond}) goto L_{target:x};"));
    } else if ctx.known_funcs.contains(&target) {
        let combined = ctx.rva_offset.saturating_add(target);
        out.push(format!("if ({cond}) {{ fn_{combined:x}(c); return; }}"));
    } else {
        out.push(format!(
            "if ({cond}) rt_trap(\"ARM64 branch at RVA 0x{rva:x} to undecoded target 0x{target:x}\");"
        ));
    }
}

/// `BR Xn`: a recovered jump table dispatches to local labels; anything else is a tail call.
fn emit_indirect_branch(ctx: &LiftCtx, rva: u32, target: &str, out: &mut Vec<String>) {
    let locals: Vec<u32> = ctx
        .jump_tables
        .get(&rva)
        .map(|t| {
            t.iter()
                .copied()
                .filter(|r| ctx.insns.contains_key(r))
                .collect()
        })
        .unwrap_or_default();
    if locals.is_empty() {
        out.push(format!("rt_tail_indirect(c, {target}); return;"));
        return;
    }
    out.push(format!("{{ uint64_t _jt = {target};"));
    out.push("switch (_jt - _mod_base) {".to_string());
    for r in locals {
        out.push(format!("case 0x{r:x}ULL: goto L_{r:x};"));
    }
    out.push("default: break; }".to_string());
    out.push("rt_tail_indirect(c, _jt); return; }".to_string());
}

fn rx(r: u32, is_64: bool) -> String {
    if r == 31 {
        "0ULL".to_string()
    } else if is_64 {
        format!("c->x[{r}]")
    } else {
        format!("((uint64_t)(uint32_t)c->x[{r}])")
    }
}

fn rx_sp(r: u32, is_64: bool) -> String {
    if r == 31 {
        if is_64 {
            "c->sp".to_string()
        } else {
            "((uint64_t)(uint32_t)c->sp)".to_string()
        }
    } else {
        rx(r, is_64)
    }
}

fn wx(r: u32, is_64: bool, val: &str, out: &mut Vec<String>) {
    if r == 31 {
        // XZR discards the result, but the value is still computed: `LDAR WZR` is a real load.
        out.push(format!("(void)({val});"));
        return;
    }
    if is_64 {
        out.push(format!("c->x[{r}] = (uint64_t)({val});"));
    } else {
        out.push(format!("c->x[{r}] = (uint64_t)(uint32_t)({val});"));
    }
}

fn wx_sp(r: u32, is_64: bool, val: &str, out: &mut Vec<String>) {
    if r == 31 {
        if is_64 {
            out.push(format!("c->sp = (uint64_t)({val});"));
        } else {
            out.push(format!("c->sp = (uint64_t)(uint32_t)({val});"));
        }
    } else {
        wx(r, is_64, val, out);
    }
}

fn arm64_cond(cond: u32) -> &'static str {
    match cond & 0xF {
        0 => "(c->zf != 0)",                    // EQ
        1 => "(c->zf == 0)",                    // NE
        2 => "(c->cf != 0)",                    // CS/HS
        3 => "(c->cf == 0)",                    // CC/LO
        4 => "(c->sf != 0)",                    // MI
        5 => "(c->sf == 0)",                    // PL
        6 => "(c->of != 0)",                    // VS
        7 => "(c->of == 0)",                    // VC
        8 => "(c->cf != 0 && c->zf == 0)",      // HI
        9 => "(c->cf == 0 || c->zf != 0)",      // LS
        10 => "(c->sf == c->of)",               // GE
        11 => "(c->sf != c->of)",               // LT
        12 => "(c->zf == 0 && c->sf == c->of)", // GT
        13 => "(c->zf != 0 || c->sf != c->of)", // LE
        _ => "1",                               // AL / NV
    }
}

fn decode_bitmasks(n: u32, imms: u32, immr: u32, is_64: bool) -> Option<u64> {
    let combined = (n << 6) | (!imms & 0x3F);
    let len = 31u32.checked_sub(combined.leading_zeros())?;
    if len < 1 || (!is_64 && len >= 6) {
        return None;
    }
    let esize = 1u32 << len;
    let levels = esize - 1;
    let s = imms & levels;
    let r = immr & levels;
    if s == levels {
        return None;
    }
    let welem = if s + 1 == 64 {
        u64::MAX
    } else {
        (1u64 << (s + 1)) - 1
    };
    let elem = if r == 0 {
        welem
    } else {
        let low = welem >> r;
        let high = welem.wrapping_shl(esize - r);
        let mask = if esize == 64 {
            u64::MAX
        } else {
            (1u64 << esize) - 1
        };
        (low | high) & mask
    };
    let mut res = 0u64;
    let total = if is_64 { 64 } else { 32 };
    let mut shift = 0;
    while shift < total {
        res |= elem << shift;
        shift += esize;
    }
    Some(res)
}

fn shift_reg_expr(reg_expr: &str, shift_ty: u32, amt: u32, is_64: bool) -> String {
    if amt == 0 {
        return reg_expr.to_string();
    }
    if is_64 {
        match shift_ty {
            0 => format!("((uint64_t)({reg_expr}) << {amt})"),
            1 => format!("((uint64_t)({reg_expr}) >> {amt})"),
            2 => format!("((uint64_t)((int64_t)({reg_expr}) >> {amt}))"),
            _ => format!(
                "(((uint64_t)({reg_expr}) >> {amt}) | ((uint64_t)({reg_expr}) << {}))",
                64 - amt
            ),
        }
    } else {
        match shift_ty {
            0 => format!("((uint64_t)(uint32_t)((uint32_t)({reg_expr}) << {amt}))"),
            1 => format!("((uint64_t)(uint32_t)((uint32_t)({reg_expr}) >> {amt}))"),
            2 => format!("((uint64_t)(uint32_t)((int32_t)(uint32_t)({reg_expr}) >> {amt}))"),
            _ => format!(
                "((uint64_t)(uint32_t)(((uint32_t)({reg_expr}) >> {amt}) | ((uint32_t)({reg_expr}) << {})))",
                32 - amt
            ),
        }
    }
}

fn extend_reg_expr(reg_expr: &str, opt: u32, amt: u32) -> String {
    let base = match opt & 7 {
        0 => format!("((uint64_t)(uint8_t)({reg_expr}))"),
        1 => format!("((uint64_t)(uint16_t)({reg_expr}))"),
        2 => format!("((uint64_t)(uint32_t)({reg_expr}))"),
        3 => format!("((uint64_t)({reg_expr}))"),
        4 => format!("((uint64_t)(int64_t)(int8_t)({reg_expr}))"),
        5 => format!("((uint64_t)(int64_t)(int16_t)({reg_expr}))"),
        6 => format!("((uint64_t)(int64_t)(int32_t)({reg_expr}))"),
        _ => format!("((uint64_t)({reg_expr}))"),
    };
    if amt == 0 {
        base
    } else {
        format!("({base} << {amt})")
    }
}

fn lift_arm64_word(ctx: &LiftCtx, rva: u32, w: u32, out: &mut Vec<String>) {
    let rva_offset = ctx.rva_offset;
    let next_rva = rva.saturating_add(4);

    // UDF and unallocated encodings raise an exception on hardware too.
    if is_undefined_word(w) {
        out.push(format!(
            "rt_trap(\"ARM64 undefined instruction 0x{w:08x} at RVA 0x{rva:x}\");"
        ));
        return;
    }
    // SIMD & FP data processing, and SIMD & FP loads/stores (V = 1)
    if (w & 0x0E00_0000) == 0x0E00_0000 {
        fp_simd::lift_data_processing(rva, w, out);
        return;
    }
    if (w & 0x0A00_0000) == 0x0800_0000 && (w & 0x0400_0000) != 0 {
        fp_simd::lift_load_store(rva, w, out);
        return;
    }

    // 1. NOP / YIELD / HINT
    if w == 0xD503_201F || (w & 0xFFFF_F01F) == 0xD503_201F {
        return;
    }
    // DMB / DSB / ISB memory barriers
    if (w & 0xFFFF_F09F) == 0xD503_309F {
        out.push("__atomic_thread_fence(__ATOMIC_SEQ_CST);".to_string());
        return;
    }
    // CLREX
    if (w & 0xFFFF_F0FF) == 0xD503_305F {
        out.push("rt_a64_excl_size = 0;".to_string());
        return;
    }
    // MRS / MSR (register)
    if (w & 0xFFD0_0000) == 0xD510_0000 {
        lift_system_register(rva, w, out);
        return;
    }
    // MSR DIT, #imm
    if (w & 0xFFFF_F0FF) == 0xD503_405F {
        let imm = (w >> 8) & 1;
        out.push(format!("rt_a64_set_dit({}ULL);", u64::from(imm) << 24));
        return;
    }
    // SYS: data and instruction cache maintenance
    if (w & 0xFFF8_0000) == 0xD508_0000 {
        lift_sys(rva, w, out);
        return;
    }
    // BRK: a guest exception (a handler may continue at the BRK or after it)
    if (w & 0xFFE0_001F) == 0xD420_0000 {
        let labels: Vec<u32> = [rva, next_rva]
            .into_iter()
            .filter(|r| ctx.insns.contains_key(r))
            .collect();
        out.push(eh::brk_stmt(rva, (w >> 5) & 0xFFFF, &labels));
        return;
    }

    // 2. RET [Xn]
    if (w & 0xFFFF_FC1F) == 0xD65F_0000 {
        out.push("return;".to_string());
        return;
    }
    // BR Xn / BLR Xn
    if (w & 0xFFFF_FC1F) == 0xD61F_0000 {
        let rn = (w >> 5) & 0x1F;
        emit_indirect_branch(ctx, rva, &rx(rn, true), out);
        return;
    }
    if (w & 0xFFFF_FC1F) == 0xD63F_0000 {
        let rn = (w >> 5) & 0x1F;
        out.push(format!(
            "rt_call_indirect(c, {}, _mod_base + 0x{next_rva:x}ULL);",
            rx(rn, true)
        ));
        return;
    }

    // 3. B / BL
    if (w & 0x7C00_0000) == 0x1400_0000 {
        let is_bl = (w & 0x8000_0000) != 0;
        let off = sign_extend(u64::from(w & 0x03FF_FFFF), 26) * 4;
        if let Some(t) = add_signed_rva(rva, off) {
            if is_bl {
                let combined = rva_offset.saturating_add(t);
                if let Some(imp) = ctx.iat_thunks.get(&t) {
                    // BL links x30 for the API as for any callee (the exception lowerings
                    // read their return address there).
                    out.push(format!(
                        "c->x[30] = _mod_base + 0x{next_rva:x}ULL; rt_arm64_call_api(c, {});",
                        imp.lowering_symbol
                    ));
                } else if ctx.nonlocal.get(&t) == Some(&NonLocal::SetJmp) {
                    // The guest setjmp still fills the guest buffer; the native setjmp in this
                    // function's frame is where a longjmp to that buffer comes back to.
                    out.push(format!(
                        "{{ jmp_buf *_jb = {A64_SETJMP_PREPARE}c->x[0], &_a64sjf); if (_setjmp(*_jb) == 0) {{ c->x[30] = _mod_base + 0x{next_rva:x}ULL; fn_{combined:x}(c); }} }}"
                    ));
                } else if ctx.nonlocal.get(&t) == Some(&NonLocal::LongJmp) {
                    // The guest longjmp restores the guest registers from the buffer; then the
                    // native stack unwinds to the function whose setjmp filled it.
                    out.push(format!(
                        "{{ uint64_t _jbuf = c->x[0]; c->x[30] = _mod_base + 0x{next_rva:x}ULL; fn_{combined:x}(c); rt_a64_sj_jump(_jbuf); }}"
                    ));
                } else if ctx.known_funcs.contains(&t) {
                    let combined = rva_offset.saturating_add(t);
                    out.push(format!(
                        "c->x[30] = _mod_base + 0x{next_rva:x}ULL; fn_{combined:x}(c);"
                    ));
                } else {
                    out.push(format!("rt_trap(\"ARM64 unresolved BL 0x{t:x}\");"));
                }
            } else if ctx.insns.contains_key(&t) {
                out.push(format!("goto L_{t:x};"));
            } else if let Some(imp) = ctx.iat_thunks.get(&t) {
                out.push(format!(
                    "rt_arm64_call_api(c, {}); return;",
                    imp.lowering_symbol
                ));
            } else if ctx.nonlocal.get(&t) == Some(&NonLocal::LongJmp) {
                let combined = rva_offset.saturating_add(t);
                out.push(format!(
                    "{{ uint64_t _jbuf = c->x[0]; fn_{combined:x}(c); rt_a64_sj_jump(_jbuf); }}"
                ));
            } else if ctx.known_funcs.contains(&t) {
                let combined = rva_offset.saturating_add(t);
                out.push(format!("fn_{combined:x}(c); return;"));
            } else {
                out.push(format!("rt_trap(\"ARM64 unresolved B 0x{t:x}\");"));
            }
        }
        return;
    }

    // 4. B.cond / CBZ / CBNZ / TBZ / TBNZ
    if (w & 0xFF00_0010) == 0x5400_0000
        || (w & 0x7E00_0000) == 0x3400_0000
        || (w & 0x7E00_0000) == 0x3600_0000
    {
        let rt = w & 0x1F;
        let nz = (w & 0x0100_0000) != 0;
        let cmp = if nz { "!=" } else { "==" };
        let cond = if (w & 0xFF00_0010) == 0x5400_0000 {
            arm64_cond(w & 0xF).to_string()
        } else if (w & 0x7E00_0000) == 0x3400_0000 {
            let is_64 = (w & 0x8000_0000) != 0;
            format!("{} {cmp} 0ULL", rx(rt, is_64))
        } else {
            let bit = ((w >> 31) << 5) | ((w >> 19) & 0x1F);
            format!("(({} >> {bit}) & 1ULL) {cmp} 0ULL", rx(rt, true))
        };
        match conditional_branch_target(rva, w) {
            Some(t) => emit_cond_branch(ctx, rva, &cond, t, out),
            None => out.push(format!(
                "if ({cond}) rt_trap(\"ARM64 branch at RVA 0x{rva:x} leaves the address space\");"
            )),
        }
        return;
    }

    // 7. ADR / ADRP
    if (w & 0x1F00_0000) == 0x1000_0000 {
        let is_page = (w & 0x8000_0000) != 0;
        let rd = w & 0x1F;
        let immlo = u64::from((w >> 29) & 0x3);
        let immhi = u64::from((w >> 5) & 0x7FFFF);
        let imm = sign_extend((immhi << 2) | immlo, 21);
        let target = if is_page {
            add_signed_rva(rva & !0xFFF, imm << 12)
        } else {
            add_signed_rva(rva, imm)
        };
        if let Some(t) = target {
            wx(rd, true, &format!("(_mod_base + 0x{t:x}ULL)"), out);
        }
        return;
    }

    // 8. MOVZ / MOVN / MOVK
    if (w & 0x1F80_0000) == 0x1280_0000 {
        let is_64 = (w & 0x8000_0000) != 0;
        let opc = (w >> 29) & 3;
        let hw = ((w >> 21) & 3) * 16;
        let imm16 = u64::from((w >> 5) & 0xFFFF);
        let rd = w & 0x1F;
        match opc {
            0 => {
                // MOVN
                let v = !(imm16 << hw);
                wx(rd, is_64, &format!("0x{v:x}ULL"), out);
            }
            2 => {
                // MOVZ
                let v = imm16 << hw;
                wx(rd, is_64, &format!("0x{v:x}ULL"), out);
            }
            3 => {
                // MOVK
                let mask = !(0xFFFFu64 << hw);
                let v = imm16 << hw;
                wx(
                    rd,
                    is_64,
                    &format!("(({} & 0x{mask:x}ULL) | 0x{v:x}ULL)", rx(rd, is_64)),
                    out,
                );
            }
            _ => {}
        }
        return;
    }

    // 9. ADD / ADDS / SUB / SUBS (immediate)
    if (w & 0x1F00_0000) == 0x1100_0000 {
        let is_64 = (w & 0x8000_0000) != 0;
        let is_sub = (w & 0x4000_0000) != 0;
        let set_flags = (w & 0x2000_0000) != 0;
        let shift12 = (w & 0x0040_0000) != 0;
        let imm12 = u64::from((w >> 10) & 0xFFF) << (if shift12 { 12 } else { 0 });
        let rn = (w >> 5) & 0x1F;
        let rd = w & 0x1F;
        let bits = if is_64 { 64 } else { 32 };
        let lhs = rx_sp(rn, is_64);
        if set_flags {
            let helper = if is_sub {
                format!("rt_arm64_subs{bits}")
            } else {
                format!("rt_arm64_adds{bits}")
            };
            out.push(format!(
                "{{ uint64_t _r = {helper}(c, {lhs}, 0x{imm12:x}ULL);"
            ));
            wx(rd, is_64, "_r", out);
            out.push("}".to_string());
        } else {
            let op = if is_sub { "-" } else { "+" };
            wx_sp(rd, is_64, &format!("({lhs} {op} 0x{imm12:x}ULL)"), out);
        }
        return;
    }

    // 10. Logical (immediate): AND / ORR / EOR / ANDS
    if (w & 0x1F80_0000) == 0x1200_0000 {
        let is_64 = (w & 0x8000_0000) != 0;
        let opc = (w >> 29) & 3;
        let n = (w >> 22) & 1;
        let immr = (w >> 16) & 0x3F;
        let imms = (w >> 10) & 0x3F;
        let rn = (w >> 5) & 0x1F;
        let rd = w & 0x1F;
        if let Some(imm) = decode_bitmasks(n, imms, immr, is_64) {
            let lhs = rx(rn, is_64);
            let bits = if is_64 { 64 } else { 32 };
            match opc {
                0 => wx_sp(rd, is_64, &format!("({lhs} & 0x{imm:x}ULL)"), out),
                1 => wx_sp(rd, is_64, &format!("({lhs} | 0x{imm:x}ULL)"), out),
                2 => wx_sp(rd, is_64, &format!("({lhs} ^ 0x{imm:x}ULL)"), out),
                _ => {
                    out.push(format!(
                        "{{ uint64_t _r = rt_logic{bits}(c, {lhs} & 0x{imm:x}ULL);"
                    ));
                    wx(rd, is_64, "_r", out);
                    out.push("}".to_string());
                }
            }
        }
        return;
    }

    // 11. Bitfield: SBFM / BFM / UBFM
    if (w & 0x1F80_0000) == 0x1300_0000 {
        let is_64 = (w & 0x8000_0000) != 0;
        let opc = (w >> 29) & 3;
        let immr = (w >> 16) & 0x3F;
        let imms = (w >> 10) & 0x3F;
        let rn = (w >> 5) & 0x1F;
        let rd = w & 0x1F;
        let bits = if is_64 { 64u32 } else { 32u32 };
        let src = rx(rn, is_64);
        let dst_old = rx(rd, is_64);
        let res = format!("rt_arm64_bfm({opc}u, {bits}u, {dst_old}, {src}, {immr}u, {imms}u)");
        wx(rd, is_64, &res, out);
        return;
    }

    // 12. ADD / ADDS / SUB / SUBS (shifted register)
    if (w & 0x1F20_0000) == 0x0B00_0000 {
        let is_64 = (w & 0x8000_0000) != 0;
        let is_sub = (w & 0x4000_0000) != 0;
        let set_flags = (w & 0x2000_0000) != 0;
        let shift_ty = (w >> 22) & 3;
        let rm = (w >> 16) & 0x1F;
        let imm6 = (w >> 10) & 0x3F;
        let rn = (w >> 5) & 0x1F;
        let rd = w & 0x1F;
        let bits = if is_64 { 64 } else { 32 };
        let lhs = rx(rn, is_64);
        let rhs = shift_reg_expr(&rx(rm, is_64), shift_ty, imm6, is_64);
        if set_flags {
            let helper = if is_sub {
                format!("rt_arm64_subs{bits}")
            } else {
                format!("rt_arm64_adds{bits}")
            };
            out.push(format!("{{ uint64_t _r = {helper}(c, {lhs}, {rhs});"));
            wx(rd, is_64, "_r", out);
            out.push("}".to_string());
        } else {
            let op = if is_sub { "-" } else { "+" };
            wx(rd, is_64, &format!("({lhs} {op} {rhs})"), out);
        }
        return;
    }

    // 13. ADD / ADDS / SUB / SUBS (extended register)
    if (w & 0x1FE0_0000) == 0x0B20_0000 {
        let is_64 = (w & 0x8000_0000) != 0;
        let is_sub = (w & 0x4000_0000) != 0;
        let set_flags = (w & 0x2000_0000) != 0;
        let rm = (w >> 16) & 0x1F;
        let opt = (w >> 13) & 7;
        let imm3 = (w >> 10) & 7;
        let rn = (w >> 5) & 0x1F;
        let rd = w & 0x1F;
        let bits = if is_64 { 64 } else { 32 };
        let lhs = rx_sp(rn, is_64);
        let rhs = extend_reg_expr(&rx(rm, true), opt, imm3);
        if set_flags {
            let helper = if is_sub {
                format!("rt_arm64_subs{bits}")
            } else {
                format!("rt_arm64_adds{bits}")
            };
            out.push(format!("{{ uint64_t _r = {helper}(c, {lhs}, {rhs});"));
            wx(rd, is_64, "_r", out);
            out.push("}".to_string());
        } else {
            let op = if is_sub { "-" } else { "+" };
            wx_sp(rd, is_64, &format!("({lhs} {op} {rhs})"), out);
        }
        return;
    }

    // 14. Logical (shifted register): AND / BIC / ORR / ORN / EOR / EON / ANDS / BICS
    if (w & 0x1F00_0000) == 0x0A00_0000 {
        let is_64 = (w & 0x8000_0000) != 0;
        let opc = (w >> 29) & 3;
        let shift_ty = (w >> 22) & 3;
        let inv = (w & 0x0020_0000) != 0;
        let rm = (w >> 16) & 0x1F;
        let imm6 = (w >> 10) & 0x3F;
        let rn = (w >> 5) & 0x1F;
        let rd = w & 0x1F;
        let bits = if is_64 { 64 } else { 32 };
        let lhs = rx(rn, is_64);
        let rhs_raw = shift_reg_expr(&rx(rm, is_64), shift_ty, imm6, is_64);
        let rhs = if inv {
            format!("(~({rhs_raw}))")
        } else {
            rhs_raw
        };
        match opc {
            0 => wx(rd, is_64, &format!("({lhs} & {rhs})"), out),
            1 => wx(rd, is_64, &format!("({lhs} | {rhs})"), out),
            2 => wx(rd, is_64, &format!("({lhs} ^ {rhs})"), out),
            _ => {
                out.push(format!(
                    "{{ uint64_t _r = rt_logic{bits}(c, {lhs} & {rhs});"
                ));
                wx(rd, is_64, "_r", out);
                out.push("}".to_string());
            }
        }
        return;
    }

    // 15. Conditional select: CSEL / CSINC / CSINV / CSNEG
    if (w & 0x1FE0_0800) == 0x1A80_0000 {
        let is_64 = (w & 0x8000_0000) != 0;
        let op = (w >> 30) & 1;
        let o2 = (w >> 10) & 1;
        let rm = (w >> 16) & 0x1F;
        let cond = arm64_cond((w >> 12) & 0xF);
        let rn = (w >> 5) & 0x1F;
        let rd = w & 0x1F;
        let a = rx(rn, is_64);
        let b = rx(rm, is_64);
        let fb = match (op, o2) {
            (0, 0) => b,
            (0, 1) => format!("({b} + 1ULL)"),
            (1, 0) => format!("(~({b}))"),
            _ => format!("(0ULL - ({b}))"),
        };
        wx(rd, is_64, &format!("({cond} ? ({a}) : ({fb}))"), out);
        return;
    }

    // 16. Data-processing (2 source): UDIV / SDIV / LSLV / LSRV / ASRV / RORV
    if (w & 0x5FE0_0000) == 0x1AC0_0000 {
        let is_64 = (w & 0x8000_0000) != 0;
        let rm = (w >> 16) & 0x1F;
        let op2 = (w >> 10) & 0x3F;
        let rn = (w >> 5) & 0x1F;
        let rd = w & 0x1F;
        let a = rx(rn, is_64);
        let b = rx(rm, is_64);
        let mask = if is_64 { 63 } else { 31 };
        match op2 {
            2 => {
                // UDIV
                let expr = if is_64 {
                    format!("(({b}) ? (({a}) / ({b})) : 0ULL)")
                } else {
                    format!("((uint32_t)({b}) ? ((uint32_t)({a}) / (uint32_t)({b})) : 0u)")
                };
                wx(rd, is_64, &expr, out);
            }
            3 => {
                // SDIV (ARM64 defines x/0 == 0 and INT_MIN/-1 == INT_MIN without trapping)
                if is_64 {
                    out.push(format!(
                        "{{ int64_t _a = (int64_t)({a}), _b = (int64_t)({b}); uint64_t _q = (_b == 0) ? 0ULL : ((_a == INT64_MIN && _b == -1LL) ? (uint64_t)INT64_MIN : (uint64_t)(_a / _b));"
                    ));
                    wx(rd, true, "_q", out);
                    out.push("}".to_string());
                } else {
                    out.push(format!(
                        "{{ int32_t _a = (int32_t)(uint32_t)({a}), _b = (int32_t)(uint32_t)({b}); uint32_t _q = (_b == 0) ? 0u : ((_a == INT32_MIN && _b == -1) ? (uint32_t)INT32_MIN : (uint32_t)(_a / _b));"
                    ));
                    wx(rd, false, "_q", out);
                    out.push("}".to_string());
                }
            }
            8 => wx(rd, is_64, &format!("(({a}) << (({b}) & {mask}u))"), out),
            9 => wx(rd, is_64, &format!("(({a}) >> (({b}) & {mask}u))"), out),
            10 => {
                let expr = if is_64 {
                    format!("((uint64_t)((int64_t)({a}) >> (({b}) & 63u)))")
                } else {
                    format!("((uint32_t)((int32_t)(uint32_t)({a}) >> (({b}) & 31u)))")
                };
                wx(rd, is_64, &expr, out);
            }
            11 => {
                let bits = if is_64 { 64 } else { 32 };
                wx(rd, is_64, &format!("rt_arm64_ror({bits}u, {a}, {b})"), out);
            }
            // CRC32B/H/W/X and CRC32CB/H/W/X: only the X forms use a 64-bit register.
            16..=23 if is_64 == ((op2 & 3) == 3) => {
                let bytes = 1u32 << (op2 & 3);
                let castagnoli = (op2 >> 2) & 1;
                wx(
                    rd,
                    false,
                    &format!(
                        "rt_a64_crc32((uint32_t){}, {}, {bytes}u, {castagnoli})",
                        rx(rn, false),
                        rx(rm, true)
                    ),
                    out,
                );
            }
            _ => out.push(format!(
                "rt_trap(\"ARM64 unsupported dp2 op2={op2} at 0x{rva:x}\");"
            )),
        }
        return;
    }

    // 17. Data-processing (3 source): MADD / MSUB / SMADDL / UMADDL
    if (w & 0x1F00_0000) == 0x1B00_0000 {
        let is_64 = (w & 0x8000_0000) != 0;
        let op31 = (w >> 21) & 7;
        let rm = (w >> 16) & 0x1F;
        let o0 = (w >> 15) & 1;
        let ra = (w >> 10) & 0x1F;
        let rn = (w >> 5) & 0x1F;
        let rd = w & 0x1F;
        match (op31, o0) {
            (0, 0) => wx(
                rd,
                is_64,
                &format!(
                    "({} + ({} * {}))",
                    rx(ra, is_64),
                    rx(rn, is_64),
                    rx(rm, is_64)
                ),
                out,
            ),
            (0, 1) => wx(
                rd,
                is_64,
                &format!(
                    "({} - ({} * {}))",
                    rx(ra, is_64),
                    rx(rn, is_64),
                    rx(rm, is_64)
                ),
                out,
            ),
            (1, 0) => wx(
                rd,
                true,
                &format!(
                    "({} + (uint64_t)((int64_t)(int32_t){} * (int64_t)(int32_t){}))",
                    rx(ra, true),
                    rx(rn, false),
                    rx(rm, false)
                ),
                out,
            ),
            (5, 0) => wx(
                rd,
                true,
                &format!(
                    "({} + ((uint64_t){} * (uint64_t){}))",
                    rx(ra, true),
                    rx(rn, false),
                    rx(rm, false)
                ),
                out,
            ),
            (1, 1) => wx(
                rd,
                true,
                &format!(
                    "({} - (uint64_t)((int64_t)(int32_t){} * (int64_t)(int32_t){}))",
                    rx(ra, true),
                    rx(rn, false),
                    rx(rm, false)
                ),
                out,
            ),
            (5, 1) => wx(
                rd,
                true,
                &format!(
                    "({} - ((uint64_t){} * (uint64_t){}))",
                    rx(ra, true),
                    rx(rn, false),
                    rx(rm, false)
                ),
                out,
            ),
            (2, 0) => wx(
                rd,
                true,
                &format!(
                    "(uint64_t)(((__int128)(int64_t){} * (__int128)(int64_t){}) >> 64)",
                    rx(rn, true),
                    rx(rm, true)
                ),
                out,
            ),
            (6, 0) => wx(
                rd,
                true,
                &format!(
                    "(uint64_t)(((unsigned __int128){} * (unsigned __int128){}) >> 64)",
                    rx(rn, true),
                    rx(rm, true)
                ),
                out,
            ),
            _ => out.push(format!("rt_trap(\"ARM64 unsupported dp3 at 0x{rva:x}\");")),
        }
        return;
    }

    // Data-processing (1 source): RBIT / REV16 / REV / REV32 / CLZ / CLS
    if (w & 0x7FFF_0000) == 0x5AC0_0000 {
        let is_64 = (w & 0x8000_0000) != 0;
        let opcode = (w >> 10) & 0x3F;
        let rn = (w >> 5) & 0x1F;
        let rd = w & 0x1F;
        let bits = if is_64 { 64 } else { 32 };
        let a = rx(rn, is_64);
        let expr = match (opcode, is_64) {
            (0, false) => format!("(rt_a64_rbit64({a}) >> 32)"),
            (0, true) => format!("rt_a64_rbit64({a})"),
            (1, _) => format!("rt_a64_rev16({a})"),
            (2, false) => format!("__builtin_bswap32((uint32_t){a})"),
            (2, true) => format!("rt_a64_rev32({a})"),
            (3, true) => format!("__builtin_bswap64({a})"),
            (4, _) => format!("rt_a64_clz({bits}u, {a})"),
            (5, _) => format!("rt_a64_cls({bits}u, {a})"),
            _ => {
                out.push(format!(
                    "rt_trap(\"ARM64 unsupported dp1 opcode={opcode} at 0x{rva:x}\");"
                ));
                return;
            }
        };
        wx(rd, is_64, &expr, out);
        return;
    }

    // ADC / ADCS / SBC / SBCS (SBC adds NOT(Rm) plus the carry)
    if (w & 0x1FE0_FC00) == 0x1A00_0000 {
        let is_64 = (w & 0x8000_0000) != 0;
        let is_sub = (w & 0x4000_0000) != 0;
        let set_flags = u32::from((w & 0x2000_0000) != 0);
        let rm = (w >> 16) & 0x1F;
        let rn = (w >> 5) & 0x1F;
        let rd = w & 0x1F;
        let bits = if is_64 { 64 } else { 32 };
        let b = if is_sub {
            format!("(~{})", rx(rm, is_64))
        } else {
            rx(rm, is_64)
        };
        out.push(format!(
            "{{ uint64_t _r = rt_a64_adc{bits}(c, {}, {b}, {set_flags});",
            rx(rn, is_64)
        ));
        wx(rd, is_64, "_r", out);
        out.push("}".to_string());
        return;
    }

    // CCMN / CCMP (register and immediate)
    if (w & 0x3FE0_0410) == 0x3A40_0000 {
        let is_64 = (w & 0x8000_0000) != 0;
        let is_cmp = (w & 0x4000_0000) != 0;
        let imm_form = (w & 0x0800) != 0;
        let rm_or_imm = (w >> 16) & 0x1F;
        let cond = arm64_cond((w >> 12) & 0xF);
        let rn = (w >> 5) & 0x1F;
        let nzcv = w & 0xF;
        let bits = if is_64 { 64 } else { 32 };
        let b = if imm_form {
            format!("0x{rm_or_imm:x}ULL")
        } else {
            rx(rm_or_imm, is_64)
        };
        let helper = if is_cmp { "subs" } else { "adds" };
        out.push(format!(
            "if ({cond}) {{ (void)rt_arm64_{helper}{bits}(c, {}, {b}); }} else {{ c->sf = {}; c->zf = {}; c->cf = {}; c->of = {}; }}",
            rx(rn, is_64),
            (nzcv >> 3) & 1,
            (nzcv >> 2) & 1,
            (nzcv >> 1) & 1,
            nzcv & 1
        ));
        return;
    }

    // EXTR (ROR immediate is EXTR with Rn == Rm)
    if (w & 0x7FA0_0000) == 0x1380_0000 {
        let is_64 = (w & 0x8000_0000) != 0;
        let rm = (w >> 16) & 0x1F;
        let lsb = (w >> 10) & 0x3F;
        let rn = (w >> 5) & 0x1F;
        let rd = w & 0x1F;
        let bits = if is_64 { 64 } else { 32 };
        let expr = if lsb == 0 {
            rx(rm, is_64)
        } else if lsb < bits {
            format!(
                "(({} >> {lsb}) | ({} << {}))",
                rx(rm, is_64),
                rx(rn, is_64),
                bits - lsb
            )
        } else {
            out.push(format!("rt_trap(\"ARM64 invalid EXTR at 0x{rva:x}\");"));
            return;
        };
        wx(rd, is_64, &expr, out);
        return;
    }

    // Load/store exclusive, load-acquire/store-release, CAS
    if (w & 0x3F00_0000) == 0x0800_0000 {
        lift_exclusive(rva, w, out);
        return;
    }
    // LSE atomic memory operations: LDADD / LDCLR / LDEOR / LDSET / LD{S,U}{MAX,MIN} / SWP / LDAPR
    if (w & 0x3F20_0C00) == 0x3820_0000 {
        lift_lse_atomic(rva, w, out);
        return;
    }

    // 18. LDP / STP (64-bit & 32-bit, signed offset / pre-index / post-index)
    if (w & 0x3E00_0000) == 0x2800_0000 && (w & 0x0400_0000) == 0 {
        let opc = (w >> 30) & 3;
        let is_64 = opc == 2;
        let is_ld = (w & 0x0040_0000) != 0;
        let mode = (w >> 23) & 3; // 1 = post-index, 2 = signed offset, 3 = pre-index
        let imm7 = sign_extend(u64::from((w >> 15) & 0x7F), 7);
        let scale = if is_64 { 8i64 } else { 4i64 };
        let byte_off = imm7 * scale;
        let rt2 = (w >> 10) & 0x1F;
        let rn = (w >> 5) & 0x1F;
        let rt = w & 0x1F;
        let bits = if is_64 { 64 } else { 32 };
        let base = rx_sp(rn, true);
        let addr = match mode {
            1 => base.clone(),
            _ => format!("({base} + (uint64_t)({byte_off}LL))"),
        };
        out.push(format!("{{ uint64_t _ea = {addr};"));
        if is_ld {
            // An SP-based pair is on the stack, never in KUSER_SHARED_DATA.
            let r = if rn == 31 { "_raw" } else { "" };
            out.push(format!(
                "uint64_t _v1 = rd{bits}{r}(_ea); uint64_t _v2 = rd{bits}{r}(_ea + {scale}ULL);"
            ));
            if mode == 1 || mode == 3 {
                wx_sp(
                    rn,
                    true,
                    &format!("({base} + (uint64_t)({byte_off}LL))"),
                    out,
                );
            }
            if opc == 1 {
                // LDPSW
                wx(rt, true, "(uint64_t)(int64_t)(int32_t)_v1", out);
                wx(rt2, true, "(uint64_t)(int64_t)(int32_t)_v2", out);
            } else {
                wx(rt, is_64, "_v1", out);
                wx(rt2, is_64, "_v2", out);
            }
        } else {
            out.push(format!(
                "wr{bits}(_ea, (uint{bits}_t){}); wr{bits}(_ea + {scale}ULL, (uint{bits}_t){});",
                rx(rt, is_64),
                rx(rt2, is_64)
            ));
            if mode == 1 || mode == 3 {
                wx_sp(
                    rn,
                    true,
                    &format!("({base} + (uint64_t)({byte_off}LL))"),
                    out,
                );
            }
        }
        out.push("}".to_string());
        return;
    }

    // 19. LDR literal (PC-relative)
    if (w & 0x3B00_0000) == 0x1800_0000 && (w & 0x0400_0000) == 0 {
        let opc = (w >> 30) & 3;
        let imm19 = sign_extend(u64::from((w >> 5) & 0x7FFFF), 19) * 4;
        let rt = w & 0x1F;
        if let Some(t) = add_signed_rva(rva, imm19) {
            let addr = format!("(_mod_base + 0x{t:x}ULL)");
            match opc {
                0 => wx(rt, false, &format!("rd32_raw({addr})"), out),
                1 => wx(rt, true, &format!("rd64_raw({addr})"), out),
                2 => wx(
                    rt,
                    true,
                    &format!("(uint64_t)(int64_t)(int32_t)rd32_raw({addr})"),
                    out,
                ),
                _ => {}
            }
        }
        return;
    }

    // 20. LDR / STR (unsigned immediate, unscaled/pre/post immediate, register offset)
    if (w & 0x3B00_0000) == 0x3900_0000 && (w & 0x0400_0000) == 0 {
        // Unsigned scaled immediate
        let size = (w >> 30) & 3;
        let opc = (w >> 22) & 3;
        let imm12 = u64::from((w >> 10) & 0xFFF) << size;
        let rn = (w >> 5) & 0x1F;
        let rt = w & 0x1F;
        let addr = format!("({} + 0x{imm12:x}ULL)", rx_sp(rn, true));
        emit_arm64_ldst(size, opc, rt, &addr, rn == 31, out);
        return;
    }
    if (w & 0x3B20_0000) == 0x3800_0000 && (w & 0x0400_0000) == 0 {
        // Unscaled / pre-index / post-index immediate
        let size = (w >> 30) & 3;
        let opc = (w >> 22) & 3;
        let imm9 = sign_extend(u64::from((w >> 12) & 0x1FF), 9);
        let idx_mode = (w >> 10) & 3; // 0 = unscaled, 1 = post-index, 3 = pre-index
        let rn = (w >> 5) & 0x1F;
        let rt = w & 0x1F;
        let base = rx_sp(rn, true);
        let ea = if idx_mode == 1 {
            base.clone()
        } else {
            format!("({base} + (uint64_t)({imm9}LL))")
        };
        out.push(format!("{{ uint64_t _ea = {ea};"));
        emit_arm64_ldst(size, opc, rt, "_ea", rn == 31, out);
        if idx_mode == 1 || idx_mode == 3 {
            wx_sp(rn, true, &format!("({base} + (uint64_t)({imm9}LL))"), out);
        }
        out.push("}".to_string());
        return;
    }
    if (w & 0x3B20_0C00) == 0x3820_0800 && (w & 0x0400_0000) == 0 {
        // Register offset
        let size = (w >> 30) & 3;
        let opc = (w >> 22) & 3;
        let rm = (w >> 16) & 0x1F;
        let opt = (w >> 13) & 7;
        let s_bit = (w >> 12) & 1;
        let rn = (w >> 5) & 0x1F;
        let rt = w & 0x1F;
        let shift = if s_bit != 0 { size } else { 0 };
        let off = extend_reg_expr(&rx(rm, true), opt, shift);
        let addr = format!("({} + {off})", rx_sp(rn, true));
        emit_arm64_ldst(size, opc, rt, &addr, false, out);
        return;
    }

    out.push(format!(
        "rt_trap(\"unsupported ARM64 instruction 0x{w:08x} at RVA 0x{rva:x}\");"
    ));
}

/// MRS / MSR for the registers user code touches: NZCV, FPCR, FPSR and DIT, the cache geometry
/// in DCZID_EL0, and the reads Windows answers for EL0 (CurrentEL and the ID registers, with the
/// values the registry's "CP 40xx" entries report).
fn lift_system_register(rva: u32, w: u32, out: &mut Vec<String>) {
    const NZCV: u32 = 0x5A10; // S3_3_C4_C2_0
    const DIT: u32 = 0x5A15; // S3_3_C4_C2_5
    const FPCR: u32 = 0x5A20; // S3_3_C4_C4_0
    const FPSR: u32 = 0x5A21; // S3_3_C4_C4_1
    const DCZID_EL0: u32 = 0x5807; // S3_3_C0_C0_7
    const CURRENT_EL: u32 = 0x4212; // S3_0_C4_C2_2
    const ID_AA64PFR0_EL1: u32 = 0x4020; // S3_0_C0_C4_0
    const ID_AA64PFR1_EL1: u32 = 0x4021; // S3_0_C0_C4_1
    const ID_AA64ISAR0_EL1: u32 = 0x4030; // S3_0_C0_C6_0
    const ID_AA64ISAR1_EL1: u32 = 0x4031; // S3_0_C0_C6_1
    const ID_AA64ISAR2_EL1: u32 = 0x4032; // S3_0_C0_C6_2
    let is_read = (w & 0x0020_0000) != 0;
    let sysreg = (w >> 5) & 0x7FFF;
    let rt = w & 0x1F;
    let value = rx(rt, true);
    match (sysreg, is_read) {
        (NZCV, true) => wx(rt, true, "rt_a64_get_nzcv(c)", out),
        (NZCV, false) => out.push(format!("rt_a64_set_nzcv(c, {value});")),
        (DIT, true) => wx(rt, true, "rt_a64_dit", out),
        (DIT, false) => out.push(format!("rt_a64_set_dit({value});")),
        (FPCR, true) => wx(rt, true, "rt_a64_fpcr", out),
        (FPCR, false) => out.push(format!("rt_a64_set_fpcr({value});")),
        (FPSR, true) => wx(rt, true, "rt_a64_get_fpsr()", out),
        (FPSR, false) => out.push(format!("rt_a64_set_fpsr({value});")),
        // DC ZVA allowed, blocks of 2^4 words (64 bytes, as on Apple Silicon).
        (DCZID_EL0, true) => wx(rt, true, "4ULL", out),
        // User code runs at EL0.
        (CURRENT_EL, true) => wx(rt, true, "0ULL", out),
        (ID_AA64PFR0_EL1, true) => wx(rt, true, "RT_A64_ID_AA64PFR0", out),
        (ID_AA64ISAR0_EL1, true) => wx(rt, true, "RT_A64_ID_AA64ISAR0", out),
        (ID_AA64ISAR1_EL1, true) => wx(rt, true, "RT_A64_ID_AA64ISAR1", out),
        (ID_AA64PFR1_EL1 | ID_AA64ISAR2_EL1, true) => wx(rt, true, "0ULL", out),
        _ => out.push(format!(
            "rt_trap(\"ARM64 unsupported system register access 0x{w:08x} at RVA 0x{rva:x}\");"
        )),
    }
}

/// SYS instructions EL0 may run: DC ZVA zeroes a 64-byte block (the size DCZID_EL0 reports).
/// The cache cleans and invalidations have nothing to do, because lifted code never reads
/// instructions from guest memory.
fn lift_sys(rva: u32, w: u32, out: &mut Vec<String>) {
    let op1 = (w >> 16) & 7;
    let crn = (w >> 12) & 0xF;
    let crm = (w >> 8) & 0xF;
    let op2 = (w >> 5) & 7;
    let rt = w & 0x1F;
    match (op1, crn, crm, op2) {
        (3, 7, 4, 1) => out.push(format!(
            "memset((void *)(uintptr_t)({} & ~63ULL), 0, 64);",
            rx(rt, true)
        )),
        // DC CVAC, CVAU, CVAP, CVADP, CIVAC and IC IVAU
        (3, 7, 10..=14, 1) | (3, 7, 5, 1) => {}
        _ => out.push(format!(
            "rt_trap(\"ARM64 unsupported system register access 0x{w:08x} at RVA 0x{rva:x}\");"
        )),
    }
}

/// C type of a `bits`-wide unsigned memory operand.
fn mem_type(bits: u32) -> String {
    format!("uint{bits}_t")
}

/// LDXR/STXR and friends, LDAR/STLR, and the CAS family. STXR is emulated with a compare-and-swap
/// against the value LDXR saw, which is what the exclusive monitor guarantees in practice.
/// shortcut: the compare-and-swap can't see another thread's writes that put the reserved value
/// back (an ABA), so STXR and STXP succeed where hardware would fail them; track reservations
/// per address if a guest's lock-free code relies on that failure.
fn lift_exclusive(rva: u32, w: u32, out: &mut Vec<String>) {
    let size = (w >> 30) & 3;
    let o2 = (w >> 23) & 1;
    let is_load = (w >> 22) & 1 != 0;
    let o1 = (w >> 21) & 1;
    let rs = (w >> 16) & 0x1F;
    let rt2 = (w >> 10) & 0x1F;
    let rn = (w >> 5) & 0x1F;
    let rt = w & 0x1F;
    let bits = 8u32 << size;
    let bytes = 1u32 << size;
    let is_64 = size == 3;
    let ty = mem_type(bits);
    let ea = rx_sp(rn, true);
    match (o2, o1) {
        (0, 0) if is_load => {
            // LDXR / LDAXR
            out.push(format!(
                "{{ uint64_t _ea = {ea}; uint64_t _v = (uint64_t)__atomic_load_n(({ty} *)(uintptr_t)_ea, __ATOMIC_SEQ_CST); rt_a64_excl_addr = _ea; rt_a64_excl_val = _v; rt_a64_excl_size = {bytes}u;"
            ));
            wx(rt, is_64, "_v", out);
            out.push("}".to_string());
        }
        (0, 0) => {
            // STXR / STLXR: Ws = 0 on success, 1 on failure
            out.push(format!(
                "{{ uint64_t _ea = {ea}; {ty} _new = ({ty}){}; uint32_t _st = 1u; if (rt_a64_excl_size == {bytes}u && rt_a64_excl_addr == _ea) {{ {ty} _exp = ({ty})rt_a64_excl_val; if (__atomic_compare_exchange_n(({ty} *)(uintptr_t)_ea, &_exp, _new, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) _st = 0u; }} rt_a64_excl_size = 0;",
                rx(rt, is_64)
            ));
            wx(rs, false, "_st", out);
            out.push("}".to_string());
        }
        (0, 1) if size == 2 && is_load => {
            // LDXP / LDAXP of two W registers: one 64-bit reservation
            out.push(format!(
                "{{ uint64_t _ea = {ea}; uint64_t _v = __atomic_load_n((uint64_t *)(uintptr_t)_ea, __ATOMIC_SEQ_CST); rt_a64_excl_addr = _ea; rt_a64_excl_val = _v; rt_a64_excl_size = 8u;"
            ));
            wx(rt, false, "_v", out);
            wx(rt2, false, "(_v >> 32)", out);
            out.push("}".to_string());
        }
        (0, 1) if size == 2 => {
            // STXP / STLXP of two W registers
            out.push(format!(
                "{{ uint64_t _ea = {ea}; uint64_t _new = (uint64_t)(uint32_t){} | ((uint64_t)(uint32_t){} << 32); uint32_t _st = 1u; if (rt_a64_excl_size == 8u && rt_a64_excl_addr == _ea) {{ uint64_t _exp = rt_a64_excl_val; if (__atomic_compare_exchange_n((uint64_t *)(uintptr_t)_ea, &_exp, _new, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) _st = 0u; }} rt_a64_excl_size = 0;",
                rx(rt, false),
                rx(rt2, false)
            ));
            wx(rs, false, "_st", out);
            out.push("}".to_string());
        }
        (0, 1) if size == 3 && is_load => {
            // LDXP / LDAXP of two X registers: one 128-bit reservation. The two halves are read
            // separately; a torn read makes the STXP compare-and-swap fail, so the guest's loop
            // retries, which is what a lost reservation does on hardware.
            out.push(format!(
                "{{ uint64_t _ea = {ea}; uint64_t _lo = __atomic_load_n((uint64_t *)(uintptr_t)_ea, __ATOMIC_SEQ_CST), _hi = __atomic_load_n((uint64_t *)(uintptr_t)(_ea + 8ULL), __ATOMIC_SEQ_CST); rt_a64_excl_addr = _ea; rt_a64_excl_val = _lo; rt_a64_excl_val_hi = _hi; rt_a64_excl_size = 16u;"
            ));
            wx(rt, true, "_lo", out);
            wx(rt2, true, "_hi", out);
            out.push("}".to_string());
        }
        (0, 1) if size == 3 => {
            // STXP / STLXP of two X registers
            out.push(format!(
                "{{ uint64_t _ea = {ea}; unsigned __int128 _new = (unsigned __int128){} | ((unsigned __int128){} << 64); uint32_t _st = 1u; if (rt_a64_excl_size == 16u && rt_a64_excl_addr == _ea) {{ unsigned __int128 _exp = (unsigned __int128)rt_a64_excl_val | ((unsigned __int128)rt_a64_excl_val_hi << 64); if (rt_a64_cas128(_ea, &_exp, _new)) _st = 0u; }} rt_a64_excl_size = 0;",
                rx(rt, true),
                rx(rt2, true)
            ));
            wx(rs, false, "_st", out);
            out.push("}".to_string());
        }
        (0, 1) if size < 2 && rt2 == 31 => {
            // CASP / CASPA / CASPL / CASPAL: the even/odd pairs Rs:Rs+1 and Rt:Rt+1, the first
            // register at the lower address. Rs:Rs+1 receives the old value either way.
            let (s1, t1) = (rs + 1, rt + 1);
            if size == 0 {
                out.push(format!(
                    "{{ uint64_t _exp = (uint64_t)(uint32_t){} | ((uint64_t)(uint32_t){} << 32); uint64_t _new = (uint64_t)(uint32_t){} | ((uint64_t)(uint32_t){} << 32); __atomic_compare_exchange_n((uint64_t *)(uintptr_t)({ea}), &_exp, _new, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);",
                    rx(rs, false),
                    rx(s1, false),
                    rx(rt, false),
                    rx(t1, false)
                ));
                wx(rs, false, "_exp", out);
                wx(s1, false, "(_exp >> 32)", out);
            } else {
                out.push(format!(
                    "{{ unsigned __int128 _exp = (unsigned __int128){} | ((unsigned __int128){} << 64); unsigned __int128 _new = (unsigned __int128){} | ((unsigned __int128){} << 64); (void)rt_a64_cas128({ea}, &_exp, _new);",
                    rx(rs, true),
                    rx(s1, true),
                    rx(rt, true),
                    rx(t1, true)
                ));
                wx(rs, true, "(uint64_t)_exp", out);
                wx(s1, true, "(uint64_t)(_exp >> 64)", out);
            }
            out.push("}".to_string());
        }
        (1, 0) if is_load => {
            // LDAR / LDLAR. Sequentially consistent, as LDAR/STLR pairs are (RCsc).
            wx(
                rt,
                is_64,
                &format!("(uint64_t)__atomic_load_n(({ty} *)(uintptr_t)({ea}), __ATOMIC_SEQ_CST)"),
                out,
            );
        }
        (1, 0) => {
            // STLR / STLLR
            out.push(format!(
                "__atomic_store_n(({ty} *)(uintptr_t)({ea}), ({ty}){}, __ATOMIC_SEQ_CST);",
                rx(rt, is_64)
            ));
        }
        (1, 1) if rt2 == 31 => {
            // CAS / CASA / CASL / CASAL: Rs receives the old value either way
            out.push(format!(
                "{{ {ty} _exp = ({ty}){}; __atomic_compare_exchange_n(({ty} *)(uintptr_t)({ea}), &_exp, ({ty}){}, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);",
                rx(rs, is_64),
                rx(rt, is_64)
            ));
            wx(rs, is_64, "(uint64_t)_exp", out);
            out.push("}".to_string());
        }
        _ => out.push(format!(
            "rt_trap(\"ARM64 unsupported exclusive/atomic 0x{w:08x} at RVA 0x{rva:x}\");"
        )),
    }
}

/// ARMv8.1 LSE atomics. Every ordering variant maps to sequentially consistent, which is at
/// least as strong as what the guest asked for.
fn lift_lse_atomic(rva: u32, w: u32, out: &mut Vec<String>) {
    let size = (w >> 30) & 3;
    let rs = (w >> 16) & 0x1F;
    let o3 = (w >> 15) & 1;
    let opc = (w >> 12) & 7;
    let rn = (w >> 5) & 0x1F;
    let rt = w & 0x1F;
    let bits = 8u32 << size;
    let is_64 = size == 3;
    let ty = mem_type(bits);
    let sty = format!("int{bits}_t");
    let ptr = format!("(({ty} *)(uintptr_t)({}))", rx_sp(rn, true));
    let order = "__ATOMIC_SEQ_CST";
    let fetch = |op: &str| {
        (
            format!("__atomic_fetch_{op}(_p, _v, {order})"),
            String::new(),
        )
    };
    // Signed and unsigned MAX/MIN have no C builtin: compare-and-swap loop on the old value.
    let minmax = |keep_old: &str| {
        (
            "__atomic_load_n(_p, __ATOMIC_RELAXED)".to_string(),
            format!(
                " {ty} _new; do {{ _new = ({keep_old}) ? _old : _v; }} while (!__atomic_compare_exchange_n(_p, &_old, _new, 1, {order}, __ATOMIC_RELAXED));"
            ),
        )
    };
    let (old, update) = match (o3, opc) {
        (0, 0) => fetch("add"),
        (0, 1) => (
            format!("__atomic_fetch_and(_p, ({ty})~_v, {order})"),
            String::new(),
        ),
        (0, 2) => fetch("xor"),
        (0, 3) => fetch("or"),
        (0, 4) => minmax(&format!("({sty})_old > ({sty})_v")),
        (0, 5) => minmax(&format!("({sty})_old < ({sty})_v")),
        (0, 6) => minmax("_old > _v"),
        (0, 7) => minmax("_old < _v"),
        (1, 0) => (
            format!("__atomic_exchange_n(_p, _v, {order})"),
            String::new(),
        ),
        // LDAPR
        (1, 4) if rs == 31 => (
            "__atomic_load_n(_p, __ATOMIC_ACQUIRE)".to_string(),
            String::new(),
        ),
        _ => {
            out.push(format!(
                "rt_trap(\"ARM64 unsupported atomic 0x{w:08x} at RVA 0x{rva:x}\");"
            ));
            return;
        }
    };
    out.push(format!(
        "{{ {ty} *_p = {ptr}; {ty} _v = ({ty}){}; (void)_v; {ty} _old = {old};{update}",
        rx(rs, is_64)
    ));
    wx(rt, is_64, "(uint64_t)_old", out);
    out.push("}".to_string());
}

/// `raw` marks an address that cannot be inside KUSER_SHARED_DATA (SP-based), whose loads skip
/// the check in `rd8`..`rd64`.
fn emit_arm64_ldst(size: u32, opc: u32, rt: u32, addr: &str, raw: bool, out: &mut Vec<String>) {
    // PRFM (prefetch memory): size == 3 && opc == 2 is a non-faulting hint, never writes a register.
    if size == 3 && opc == 2 {
        return;
    }
    let bits = 8u32 << size;
    let r = if raw { "_raw" } else { "" };
    match opc {
        0 => {
            // STR
            out.push(format!(
                "wr{bits}({addr}, (uint{bits}_t){});",
                rx(rt, size == 3)
            ));
        }
        1 => {
            // LDR unsigned
            wx(rt, size == 3, &format!("rd{bits}{r}({addr})"), out);
        }
        2 => {
            // LDRS -> 64-bit sign-extended
            wx(
                rt,
                true,
                &format!("(uint64_t)(int64_t)(int{bits}_t)rd{bits}{r}({addr})"),
                out,
            );
        }
        _ => {
            // LDRS -> 32-bit sign-extended
            wx(
                rt,
                false,
                &format!("(uint32_t)(int32_t)(int{bits}_t)rd{bits}{r}({addr})"),
                out,
            );
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn lift_one(insns: &BTreeMap<u32, u32>, known_funcs: &BTreeSet<u32>, rva: u32) -> String {
        let jump_tables = BTreeMap::new();
        let iat_thunks = BTreeMap::new();
        let nonlocal = BTreeMap::new();
        let no_resume = BTreeSet::new();
        let ctx = LiftCtx {
            rva_offset: 0,
            insns,
            jump_tables: &jump_tables,
            known_funcs,
            iat_thunks: &iat_thunks,
            nonlocal: &nonlocal,
            resume: &no_resume,
        };
        let mut out = Vec::new();
        lift_arm64_word(&ctx, rva, insns[&rva], &mut out);
        out.join("\n")
    }

    /// A continuation the function's decode can't reach (it hit the instruction cap) asks for
    /// one more decode, not one per pass.
    #[test]
    fn a_missing_continuation_is_retried_once() {
        let eh_tables = eh::EhTables {
            ranges: BTreeMap::from([(0x1000, 0x2000)]),
            with_handler: BTreeSet::from([0x1000]),
            ..Default::default()
        };
        let decoded = DecodedFunction {
            insns: BTreeMap::from([(0x1000, 0xD65F_03C0)]),
            jump_tables: BTreeMap::new(),
            callees: Vec::new(),
            code_refs: Vec::new(),
            implausible: false,
            data_refs: Vec::new(),
        };
        let decoded_funcs = BTreeMap::from([(0x1000, decoded)]);
        let interior = BTreeSet::from([0x1100]);
        let mut resume = BTreeMap::new();
        let first = continuation_redos(&eh_tables, &interior, &mut resume, &decoded_funcs);
        assert_eq!(first, BTreeSet::from([0x1000]));
        let again = continuation_redos(&eh_tables, &interior, &mut resume, &decoded_funcs);
        assert!(again.is_empty(), "{again:x?}");
    }

    /// The guest-setjmp record changes after `_setjmp` (a second setjmp in the function adds an
    /// entry), so it must be volatile to keep that change across a longjmp back to the first.
    /// The frame records are ordered by their addresses as integers.
    #[test]
    fn setjmp_frame_record_survives_the_longjmp() {
        assert!(A64_SETJMP_FRAME_DECL.starts_with("volatile RtA64SjFrame _a64sjf "));
        for pair in [PAIR_WITH_A64_SETJMP, crate::x64::eh::PAIR_WITH_SETJMP] {
            assert!(
                pair.contains("(uintptr_t)&_ehf") && !pair.contains("(const void *)&"),
                "{pair}"
            );
        }
    }

    #[test]
    fn conditional_branches_to_undecoded_targets_trap() {
        // b.ne +0x40, cbz x3, +0x40, tbnz w5, #2, +0x40, each from RVA 0x1000 to 0x1040.
        for word in [0x5400_0201u32, 0xB400_0203, 0x3710_0205] {
            let insns = BTreeMap::from([(0x1000, word)]);
            let c = lift_one(&insns, &BTreeSet::new(), 0x1000);
            assert!(
                c.contains("rt_trap(") && c.contains("0x1040"),
                "0x{word:08x} lifted to: {c}"
            );
            assert!(
                c.starts_with("if ("),
                "0x{word:08x} must stay conditional: {c}"
            );
        }
    }

    #[test]
    fn conditional_branches_leaving_the_address_space_trap_only_when_taken() {
        // b.ne -0x2000 and cbz x3, -0x2000 from RVA 0x1000.
        for word in [0x54FF_0001u32, 0xB4FF_0003] {
            let insns = BTreeMap::from([(0x1000, word)]);
            let c = lift_one(&insns, &BTreeSet::new(), 0x1000);
            assert!(
                c.starts_with("if (") && c.contains("leaves the address space"),
                "0x{word:08x} lifted to: {c}"
            );
        }
    }

    #[test]
    fn loads_to_the_zero_register_still_load() {
        for (word, load) in [
            (0x88DF_FC3Fu32, "__atomic_load_n"), // ldar wzr, [x1]
            (0xC8DF_FC3F, "__atomic_load_n"),    // ldar xzr, [x1]
            (0xB940_003F, "rd32("),              // ldr wzr, [x1]
            (0x3940_003F, "rd8("),               // ldrb wzr, [x1]
        ] {
            let insns = BTreeMap::from([(0x1000, word)]);
            let c = lift_one(&insns, &BTreeSet::new(), 0x1000);
            assert!(
                c.contains(load) && !c.contains("c->x[31]"),
                "0x{word:08x} lifted to: {c}"
            );
        }
    }

    /// The KUSER_SHARED_DATA address is a plain number in registers; only the load helpers
    /// (`rd8`..`rd64` in the glue) send an access inside the page to the runtime's copy.
    #[test]
    fn the_kuser_shared_data_address_stays_a_number() {
        for word in [
            0xD2AF_FFD0u32, // mov x16, #0x7ffe0000
            0x52AF_FFC3,    // mov w3, #0x7ffe0000
            0xB26F_37E0,    // orr x0, xzr, #0x7ffe0000
            0x320F_37E5,    // orr w5, wzr, #0x7ffe0000
            0x72AF_FFC2,    // movk w2, #0x7ffe, lsl #16
        ] {
            let insns = BTreeMap::from([(0x1000, word)]);
            let c = lift_one(&insns, &BTreeSet::new(), 0x1000);
            assert!(
                c.contains("0x7ffe0000ULL") && !c.contains("kuser"),
                "0x{word:08x} lifted to: {c}"
            );
        }
        // A load through a register is checked; one from the stack is not.
        for (word, load) in [
            (0xB940_0020u32, "rd32((c->x[1]"), // ldr w0, [x1]
            (0xF940_07E0, "rd64_raw((c->sp"),  // ldr x0, [sp, #8]
        ] {
            let insns = BTreeMap::from([(0x1000, word)]);
            let c = lift_one(&insns, &BTreeSet::new(), 0x1000);
            assert!(c.contains(load), "0x{word:08x} lifted to: {c}");
        }
    }

    #[test]
    fn conditional_branches_reach_local_labels_and_functions() {
        let insns = BTreeMap::from([(0x1000, 0x5400_0201u32), (0x1040, 0xD65F_03C0)]);
        assert_eq!(
            lift_one(&insns, &BTreeSet::new(), 0x1000),
            "if ((c->zf == 0)) goto L_1040;"
        );
        // TBZ to another function's entry is a conditional tail call.
        let insns = BTreeMap::from([(0x1000, 0x3610_0205u32)]);
        let c = lift_one(&insns, &BTreeSet::from([0x1040]), 0x1000);
        assert_eq!(
            c,
            "if (((c->x[5] >> 2) & 1ULL) == 0ULL) { fn_1040(c); return; }"
        );
    }
}
