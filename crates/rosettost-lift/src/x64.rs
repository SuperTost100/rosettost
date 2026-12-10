use crate::{FunctionSink, LiftError, Lifter};
use iced_x86::{ConditionCode, FlowControl, Instruction, Mnemonic, OpKind, Register};
use rosettost_ir::{LiftedFunction, ResolvedImport};
use rosettost_pe::{Architecture, PeFile};
use std::collections::{BTreeMap, BTreeSet, VecDeque};

pub(crate) mod bitops;
pub(crate) mod eh;
pub(crate) mod guest;
pub(crate) mod insn_runs;
pub(crate) mod simd;
pub(crate) mod x87;

use guest::{Guest, X64Guest};
use insn_runs::{InsnRuns, decode_at};

pub struct X64Lifter {
    /// Lift for a resumable module (see `TranslatedModule::resumable`).
    pub resumable: bool,
}

impl Lifter for X64Lifter {
    fn architecture(&self) -> Architecture {
        Architecture::X64
    }

    fn lift(
        &self,
        pe: &PeFile,
        rva_offset: u32,
        _app_name: &str,
        iat_lowerings: &BTreeMap<u32, ResolvedImport>,
        sink: &mut FunctionSink<'_>,
    ) -> Result<(), LiftError> {
        // Merge chained x64 .pdata fragments (UNW_FLAG_CHAININFO = 0x4) into their root function.
        let mut pdata_ranges: BTreeMap<u32, u32> = BTreeMap::new();
        let mut root_pdata_starts: Vec<u32> = Vec::new();
        let mut sorted_rfs = pe.runtime_functions.clone();
        sorted_rfs.sort_by_key(|rf| rf.begin_rva);
        let mut last_root: Option<u32> = None;
        for rf in &sorted_rfs {
            let is_chained = is_chained_unwind_info(pe, rf.unwind_rva);
            if is_chained && let Some(root) = last_root {
                let entry = pdata_ranges.entry(root).or_insert(rf.end_rva);
                if rf.end_rva > *entry {
                    *entry = rf.end_rva;
                }
            } else {
                pdata_ranges.insert(rf.begin_rva, rf.end_rva);
                root_pdata_starts.push(rf.begin_rva);
                last_root = Some(rf.begin_rva);
            }
        }

        // Collect all initial function entry points. Strong sources (entry point, exports,
        // .pdata starts and direct call targets) are trusted. Weak sources (absolute pointers
        // found through DIR64 relocations and RIP-relative LEAs) often point at data that
        // lives in an executable section: strings and tables in a .text with merged .rdata,
        // or MinGW's constructor lists. Those are only lifted when their code looks real.
        // The queue holds `(rva, weak)`.
        let mut func_queue: VecDeque<(u32, bool)> = VecDeque::new();
        let mut known_funcs: BTreeSet<u32> = BTreeSet::new();

        let enqueue = |rva: u32, q: &mut VecDeque<(u32, bool)>, seen: &mut BTreeSet<u32>| {
            if is_exec_rva(pe, rva) && seen.insert(rva) {
                q.push_back((rva, false));
            }
        };

        if pe.entry_point_rva != 0 {
            enqueue(pe.entry_point_rva, &mut func_queue, &mut known_funcs);
        }
        // Code only the exception dispatcher reaches: language handlers, filters, __finally
        // blocks, catch funclets and unwind actions.
        let eh_tables = eh::scan(pe, &pdata_ranges);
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
        for begin_rva in root_pdata_starts {
            enqueue(begin_rva, &mut func_queue, &mut known_funcs);
        }
        // A Go module lists every function in its function table, assembly helpers without
        // .pdata among them (runtime.goexit, the callback trampolines).
        for f in &pe.go_funcs {
            enqueue(f.entry_rva, &mut func_queue, &mut known_funcs);
        }
        // Function pointers stored in .rdata/.data via DIR64 relocations (vtables, CRT init tables).
        for reloc in &pe.relocations {
            if reloc.kind == rosettost_pe::RelocationKind::Dir64
                && let Some(bytes) = pe.read_bytes_at_rva(reloc.rva, 8)
            {
                let va = u64::from_le_bytes(bytes.try_into().unwrap());
                if let Some(target_rva) = va_to_rva(pe, va)
                    && is_exec_rva(pe, target_rva)
                    && !is_strictly_inside_pdata(&pdata_ranges, target_rva)
                {
                    func_queue.push_back((target_rva, true));
                }
            }
        }
        // An image linked without relocations has no list of its pointers, so look for them in
        // its data instead: every 8-byte window, at any offset because packed structs hold
        // unaligned pointers, that holds an address in an executable section. Code sections
        // hold pointer tables too (MinGW's constructor list sits in .text), so their aligned
        // windows count as well. Such a match is only a weak candidate, which decoding drops
        // when it is not code.
        if pe.relocs_stripped {
            for s in &pe.sections {
                let start = s.raw_offset as usize;
                let end = start.saturating_add(s.raw_size as usize).min(pe.raw.len());
                let mut pos = start;
                while pos + 8 <= end {
                    if s.executable && !(s.virtual_address as usize + pos - start).is_multiple_of(8)
                    {
                        pos += 1;
                        continue;
                    }
                    let va = u64::from_le_bytes(pe.raw[pos..pos + 8].try_into().unwrap());
                    if let Some(target_rva) = va_to_rva(pe, va)
                        && is_exec_rva(pe, target_rva)
                        && !is_strictly_inside_pdata(&pdata_ranges, target_rva)
                    {
                        func_queue.push_back((target_rva, true));
                    }
                    pos += 1;
                }
            }
        }

        // First pass: discover all reachable functions, their instructions and local switch
        // targets. A weak candidate rejected here is still lifted if real code later calls it
        // directly, because rejection does not mark it as known.
        let mut decoded_funcs: BTreeMap<u32, DiscoveredFunction> = BTreeMap::new();
        let mut rejected_weak: BTreeSet<u32> = BTreeSet::new();
        // Addresses exceptions resume at, per function: from the unwind data, and the catch
        // continuations funclets load with `lea` (collected while decoding).
        let mut resume: BTreeMap<u32, BTreeSet<u32>> = eh_tables.resume.clone();
        // Code a Go function reaches only when a recovered panic continues there (its
        // `CALL runtime.deferreturn`) is decoded from that address too.
        let mut go_roots: BTreeMap<u32, BTreeSet<u32>> = BTreeMap::new();
        for f in &pe.go_funcs {
            if f.deferreturn != 0 {
                go_roots
                    .entry(f.entry_rva)
                    .or_default()
                    .insert(f.entry_rva.saturating_add(f.deferreturn));
            }
        }
        let mut interior_refs: BTreeSet<u32> = BTreeSet::new();
        let mut seen_data_refs: BTreeSet<u32> = BTreeSet::new();
        let no_roots = BTreeSet::new();
        loop {
            while let Some((fn_rva, weak)) = func_queue.pop_front() {
                if weak && (known_funcs.contains(&fn_rva) || rejected_weak.contains(&fn_rva)) {
                    continue;
                }
                let region = code_region(pe, &pdata_ranges, fn_rva);
                let extra: BTreeSet<u32> = resume
                    .get(&fn_rva)
                    .unwrap_or(&no_roots)
                    .union(go_roots.get(&fn_rva).unwrap_or(&no_roots))
                    .copied()
                    .collect();
                let d = decode_function(pe, fn_rva, region, &known_funcs, &pdata_ranges, &extra);
                if weak {
                    if d.implausible {
                        rejected_weak.insert(fn_rva);
                        continue;
                    }
                    known_funcs.insert(fn_rva);
                }
                for callee in d.callees {
                    enqueue(callee, &mut func_queue, &mut known_funcs);
                }
                for r in d.code_refs {
                    if !known_funcs.contains(&r) && !rejected_weak.contains(&r) {
                        func_queue.push_back((r, true));
                    }
                }
                interior_refs.extend(d.interior_refs);
                // Destructors and copy constructors of thrown C++ types.
                for r in d.data_refs {
                    if seen_data_refs.insert(r) {
                        for code in eh::throw_info_code(pe, r) {
                            enqueue(code, &mut func_queue, &mut known_funcs);
                        }
                    }
                }
                decoded_funcs.insert(
                    fn_rva,
                    DiscoveredFunction::new(pe, fn_rva, &d.insns, d.local_switch_targets),
                );
            }
            // A `lea` into the body of a function with a language handler is a catch
            // continuation (or a `_local_unwind` target): decode that function again with it.
            let mut redo: BTreeSet<u32> = BTreeSet::new();
            // The refs are sorted, so the ones into one function come together.
            let mut body: Option<(u32, BTreeMap<u32, Instruction>)> = None;
            for &r in &interior_refs {
                let Some((lo, _)) = eh::pdata_root(&pdata_ranges, r) else {
                    continue;
                };
                if !eh_tables.with_handler.contains(&lo)
                    || resume.get(&lo).is_some_and(|t| t.contains(&r))
                {
                    continue;
                }
                let Some(func) = decoded_funcs.get(&lo) else {
                    continue;
                };
                if body.as_ref().is_none_or(|(rva, _)| *rva != lo) {
                    body = Some((lo, func.insns.decode(pe)));
                }
                let insns = body.as_ref().map(|(_, insns)| insns).unwrap();
                if !eh::starts_plausible_code(pe, r, insns) {
                    continue;
                }
                resume.entry(lo).or_default().insert(r);
                redo.insert(lo);
            }
            interior_refs.clear();
            if redo.is_empty() {
                break;
            }
            for lo in redo {
                decoded_funcs.remove(&lo);
                func_queue.push_back((lo, false));
            }
        }

        // Identify direct IAT thunk functions (`jmp qword ptr [rip + iat_rva]`) so direct calls
        // to them can be lowered cleanly inline at the call site.
        let mut iat_thunks: BTreeMap<u32, &ResolvedImport> = BTreeMap::new();
        for (&fn_rva, func) in &decoded_funcs {
            if let Some(iat_rva) = func.jmp_through
                && let Some(resolved) = iat_lowerings.get(&iat_rva)
            {
                iat_thunks.insert(fn_rva, resolved);
            }
        }

        // Second pass: lift every discovered function into C statements, one at a time.
        let saved_pcs = go_saved_pcs(pe);
        let ctx = FnCtx {
            pe,
            rva_offset,
            known_funcs: &known_funcs,
            iat_lowerings,
            iat_thunks: &iat_thunks,
            resumable: self.resumable,
            saved_pcs: &saved_pcs,
        };
        for (&fn_rva, func) in &decoded_funcs {
            let insns = func.insns.decode(pe);
            sink(lift_function(
                &ctx,
                fn_rva,
                &insns,
                &func.local_switch_targets,
                resume.get(&fn_rva).unwrap_or(&no_roots),
            )?)?;
        }

        Ok(())
    }
}

fn is_chained_unwind_info(pe: &PeFile, unwind_rva: u32) -> bool {
    if (unwind_rva & 1) != 0 {
        return true;
    }
    if let Some(b) = pe.read_bytes_at_rva(unwind_rva, 1) {
        let flags = b[0] >> 3;
        (flags & 0x4) != 0
    } else {
        false
    }
}

fn is_strictly_inside_pdata(pdata_ranges: &BTreeMap<u32, u32>, rva: u32) -> bool {
    if let Some((&begin, &end)) = pdata_ranges.range(..=rva).next_back() {
        rva > begin && rva < end
    } else {
        false
    }
}

fn is_exec_rva(pe: &PeFile, rva: u32) -> bool {
    pe.section_containing_rva(rva)
        .is_some_and(|s| s.executable && pe.rva_to_offset(rva).is_some())
}

fn va_to_rva(pe: &PeFile, va: u64) -> Option<u32> {
    let delta = va.checked_sub(pe.image_base)?;
    u32::try_from(delta).ok()
}

/// The RVA a constant names when it is an address in an image without relocations, from its
/// preferred base to its end inclusive (a pointer one past the last byte is valid). Such an
/// image moves when its base can't be mapped (macOS reserves the low 4 GB), so the lifter writes
/// these constants as `_mod_base + rva`, which is the same value while the image stays put.
pub(crate) fn fixed_image_rva(pe: &PeFile, value: u64) -> Option<u32> {
    if !pe.relocs_stripped || value < pe.image_base {
        return None;
    }
    let rva = value - pe.image_base;
    (rva <= u64::from(pe.size_of_image)).then_some(rva as u32)
}

fn rip_relative_rva(pe: &PeFile, instr: &Instruction) -> Option<u32> {
    if instr.is_ip_rel_memory_operand() {
        va_to_rva(pe, instr.ip_rel_memory_address())
    } else {
        None
    }
}

/// What the first pass keeps of a function until it is lifted.
struct DiscoveredFunction {
    insns: InsnRuns,
    local_switch_targets: BTreeSet<u32>,
    /// The memory operand's RVA when the function starts with a near `jmp [rip + x]`: an IAT
    /// thunk when `x` is an IAT slot. A far `jmp fword [rip + x]` is no thunk: its lifted body
    /// reports the unsupported instruction.
    jmp_through: Option<u32>,
}

impl DiscoveredFunction {
    fn new(
        pe: &PeFile,
        fn_rva: u32,
        insns: &BTreeMap<u32, Instruction>,
        local_switch_targets: BTreeSet<u32>,
    ) -> Self {
        let jmp_through = insns
            .get(&fn_rva)
            .filter(|first| first.is_jmp_near_indirect() && first.op0_kind() == OpKind::Memory)
            .and_then(|first| rip_relative_rva(pe, first));
        DiscoveredFunction {
            insns: InsnRuns::new(insns),
            local_switch_targets,
            jmp_through,
        }
    }
}

/// What decoding one function from its entry point found.
struct DecodedFunction {
    insns: BTreeMap<u32, Instruction>,
    local_switch_targets: BTreeSet<u32>,
    /// Direct call and tail-call targets: real code.
    callees: Vec<u32>,
    /// RIP-relative LEA targets inside executable sections: code or data.
    code_refs: Vec<u32>,
    /// RIP-relative LEA targets strictly inside a .pdata function: catch continuations when
    /// that function has a language handler.
    interior_refs: Vec<u32>,
    /// RIP-relative LEA targets outside executable sections (a C++ ThrowInfo among them).
    data_refs: Vec<u32>,
    /// The bytes did not decode cleanly, or decoded to instructions compilers never emit in
    /// user-mode code (port I/O, privileged instructions): almost certainly data.
    implausible: bool,
}

/// `add byte ptr [rax], al`, the decoding of two zero bytes. Compilers do emit it (a byte
/// update through a pointer returned in rax), so on its own it proves nothing; as the first
/// instruction or twice in a row (four zero bytes) it is padding or data.
fn is_zero_bytes_add(instr: &Instruction) -> bool {
    instr.mnemonic() == Mnemonic::Add
        && instr.op0_kind() == OpKind::Memory
        && instr.memory_base() == Register::RAX
        && instr.memory_index() == Register::None
        && instr.memory_displacement64() == 0
        && instr.memory_segment() == Register::DS
        && instr.op1_kind() == OpKind::Register
        && instr.op1_register() == Register::AL
        && instr.len() == 2
}

/// Instructions no compiler emits in a user-mode Windows program. Seeing one where a weakly
/// referenced function should start means the bytes are data (ASCII decodes to ins/outs,
/// for example: `l` `m` `n` `o` are 0x6c..0x6f).
fn is_implausible_user_code(instr: &Instruction) -> bool {
    if instr.is_jmp_far()
        || instr.is_jmp_far_indirect()
        || instr.is_call_far()
        || instr.is_call_far_indirect()
        || instr.is_privileged()
    {
        return true;
    }
    match instr.mnemonic() {
        Mnemonic::Insb
        | Mnemonic::Insw
        | Mnemonic::Insd
        | Mnemonic::Outsb
        | Mnemonic::Outsw
        | Mnemonic::Outsd
        | Mnemonic::Int1
        | Mnemonic::Iret
        | Mnemonic::Iretd
        | Mnemonic::Iretq
        | Mnemonic::Retf
        | Mnemonic::Enter
        | Mnemonic::Xlatb
        | Mnemonic::Sldt
        | Mnemonic::Str
        | Mnemonic::Sgdt
        | Mnemonic::Sidt
        | Mnemonic::Smsw
        | Mnemonic::Lsl
        | Mnemonic::Lar
        | Mnemonic::Verr
        | Mnemonic::Verw
        | Mnemonic::Ud0
        | Mnemonic::Ud1
        | Mnemonic::Fbld
        | Mnemonic::Fbstp => true,
        Mnemonic::Int => !matches!(instr.immediate8(), 0x29 | 0x2c),
        Mnemonic::Mov => (0..instr.op_count()).any(|op| {
            instr.op_kind(op) == OpKind::Register && instr.op_register(op).is_segment_register()
        }),
        _ => false,
    }
}

/// The stretch of code a function's local control flow stays inside.
#[derive(Clone, Copy)]
struct CodeRegion {
    lo: u32,
    hi: u32,
    /// `true` for one function's .pdata range, `false` for a gap between .pdata functions
    /// (which may hold several leaf functions).
    from_pdata: bool,
}

impl CodeRegion {
    fn contains(&self, rva: u32) -> bool {
        rva >= self.lo && rva < self.hi
    }
}

/// Where the function starting at `fn_rva` may branch locally. With .pdata, that is the
/// .pdata range holding `fn_rva` (its own, or the one it is an entry into: GCC jumps into
/// the middle of other functions after cross-jumping), or else the gap between the .pdata
/// functions around it, where only leaf functions live. A branch out of the region is a
/// tail call, and decoding never runs past its end into another function. Without .pdata
/// there is no reliable bound.
fn code_region(pe: &PeFile, pdata_ranges: &BTreeMap<u32, u32>, fn_rva: u32) -> Option<CodeRegion> {
    if pdata_ranges.is_empty() {
        return None;
    }
    let before = pdata_ranges.range(..=fn_rva).next_back();
    if let Some((&lo, &hi)) = before
        && fn_rva < hi
    {
        return Some(CodeRegion {
            lo,
            hi,
            from_pdata: true,
        });
    }
    let sec = pe.section_containing_rva(fn_rva)?;
    let sec_lo = sec.virtual_address;
    let sec_hi = sec
        .virtual_address
        .saturating_add(sec.virtual_size.max(sec.raw_size));
    let lo = before.map_or(sec_lo, |(_, &end)| end.max(sec_lo));
    let hi = pdata_ranges
        .range(fn_rva.saturating_add(1)..)
        .next()
        .map_or(sec_hi, |(&begin, _)| begin.min(sec_hi));
    Some(CodeRegion {
        lo,
        hi,
        from_pdata: false,
    })
}

fn decode_function(
    pe: &PeFile,
    fn_rva: u32,
    region: Option<CodeRegion>,
    known_funcs: &BTreeSet<u32>,
    pdata_ranges: &BTreeMap<u32, u32>,
    extra_roots: &BTreeSet<u32>,
) -> DecodedFunction {
    // A switch table is read only up to the next table the function references, and the
    // tables it reads are data (MSVC puts them in .text right after the function). Tables
    // referenced from blocks that only a switch reaches are unknown on the first pass, so
    // decode again with what the previous pass found.
    let mut hints = TableHints::default();
    let mut pass = 0;
    loop {
        let (d, found) = decode_function_pass(
            pe,
            fn_rva,
            region,
            known_funcs,
            pdata_ranges,
            &hints,
            extra_roots,
        );
        pass += 1;
        if pass == 3 || (found.stops.is_subset(&hints.stops) && found.data.is_subset(&hints.data)) {
            return d;
        }
        hints.stops.extend(found.stops);
        hints.data.extend(found.data);
    }
}

#[derive(Default)]
struct TableHints {
    /// Every address the function's code references as a possible table.
    stops: BTreeSet<u32>,
    /// Tables that switch targets were read from.
    data: BTreeSet<u32>,
}

fn decode_function_pass(
    pe: &PeFile,
    fn_rva: u32,
    region: Option<CodeRegion>,
    known_funcs: &BTreeSet<u32>,
    pdata_ranges: &BTreeMap<u32, u32>,
    hints: &TableHints,
    extra_roots: &BTreeSet<u32>,
) -> (DecodedFunction, TableHints) {
    let mut used_tables: BTreeSet<u32> = BTreeSet::new();
    let outside = |rva: u32| region.is_some_and(|r| !r.contains(rva));
    let mut implausible = false;
    let mut code_refs: Vec<u32> = Vec::new();
    let mut interior_refs: Vec<u32> = Vec::new();
    let mut data_refs: Vec<u32> = Vec::new();
    let mut insns: BTreeMap<u32, Instruction> = BTreeMap::new();
    let mut block_queue: VecDeque<u32> = VecDeque::new();
    let mut visited_blocks: BTreeSet<u32> = BTreeSet::new();
    let mut local_switch_targets: BTreeSet<u32> = BTreeSet::new();
    let mut callees: Vec<u32> = Vec::new();
    let mut table_candidates: Vec<u32> = Vec::new();

    block_queue.push_back(fn_rva);
    visited_blocks.insert(fn_rva);
    for &r in extra_roots {
        if visited_blocks.insert(r) {
            block_queue.push_back(r);
        }
    }

    let max_insns = 65_536usize;
    // Switch targets must stay inside the function. A gap between .pdata functions can be
    // most of .text when only a few functions have unwind data, so it is no bound there.
    let (table_lo, table_hi) = match region {
        Some(r) if r.from_pdata => (r.lo, r.hi),
        Some(r) => (fn_rva, fn_rva.saturating_add(0x4000).min(r.hi)),
        None => (fn_rva, fn_rva.saturating_add(0x4000)),
    };

    // Indirect jumps are resolved once every block reachable without them is decoded, so the
    // table reader knows all the tables this function references and can stop at the next one.
    let mut pending_jumps: Vec<u32> = Vec::new();
    loop {
        while let Some(mut cur_rva) = block_queue.pop_front() {
            let mut prev_zero_add = false;
            while insns.len() < max_insns {
                if insns.contains_key(&cur_rva) || outside(cur_rva) || hints.data.contains(&cur_rva)
                {
                    break;
                }
                let Some(instr) = decode_at(pe, cur_rva) else {
                    break;
                };
                if instr.is_invalid() || instr.len() == 0 {
                    implausible = true;
                    break;
                }
                let zero_add = is_zero_bytes_add(&instr);
                if is_implausible_user_code(&instr)
                    || (zero_add && (cur_rva == fn_rva || prev_zero_add))
                {
                    implausible = true;
                }
                prev_zero_add = zero_add;
                insns.insert(cur_rva, instr);

                // Detect LEA references to code pointers (including leaf functions without .pdata)
                // and collect switch-table candidates.
                if instr.mnemonic() == Mnemonic::Lea
                    && let Some(target_rva) = rip_relative_rva(pe, &instr)
                {
                    if is_exec_rva(pe, target_rva)
                        && !is_strictly_inside_pdata(pdata_ranges, target_rva)
                        && region.is_none_or(|r| !r.from_pdata || !r.contains(target_rva))
                    {
                        code_refs.push(target_rva);
                    }
                    if is_exec_rva(pe, target_rva)
                        && is_strictly_inside_pdata(pdata_ranges, target_rva)
                    {
                        interior_refs.push(target_rva);
                    }
                    if !is_exec_rva(pe, target_rva) {
                        data_refs.push(target_rva);
                    }
                    table_candidates.push(target_rva);
                }
                if instr.memory_index_scale() >= 4
                    && instr.memory_displacement64() != 0
                    && let Ok(disp_rva) = u32::try_from(instr.memory_displacement64())
                    && pe.rva_to_offset(disp_rva).is_some()
                {
                    table_candidates.push(disp_rva);
                }

                let next_rva = cur_rva.saturating_add(instr.len() as u32);
                match instr.flow_control() {
                    FlowControl::Next => {
                        cur_rva = next_rva;
                    }
                    FlowControl::Call => {
                        if instr.op0_kind() == OpKind::NearBranch64
                            && let Some(target_rva) = va_to_rva(pe, instr.near_branch_target())
                            && is_exec_rva(pe, target_rva)
                        {
                            callees.push(target_rva);
                        }
                        cur_rva = next_rva;
                    }
                    FlowControl::ConditionalBranch => {
                        if let Some(target_rva) = va_to_rva(pe, instr.near_branch_target())
                            && is_exec_rva(pe, target_rva)
                        {
                            // A conditional jump out of the region is a conditional tail call,
                            // for example into a GCC `.cold` partition.
                            if outside(target_rva) {
                                callees.push(target_rva);
                            } else if visited_blocks.insert(target_rva) {
                                block_queue.push_back(target_rva);
                            }
                        }
                        if visited_blocks.insert(next_rva) {
                            block_queue.push_back(next_rva);
                        }
                        break;
                    }
                    FlowControl::UnconditionalBranch => {
                        if instr.op0_kind() == OpKind::NearBranch64
                            && let Some(target_rva) = va_to_rva(pe, instr.near_branch_target())
                        {
                            let is_tail_call = (target_rva != fn_rva
                                && (pdata_ranges.contains_key(&target_rva)
                                    || known_funcs.contains(&target_rva)))
                                || outside(target_rva);
                            if is_tail_call {
                                if is_exec_rva(pe, target_rva) {
                                    callees.push(target_rva);
                                }
                            } else if is_exec_rva(pe, target_rva)
                                && visited_blocks.insert(target_rva)
                            {
                                block_queue.push_back(target_rva);
                            }
                        }
                        break;
                    }
                    FlowControl::IndirectBranch => {
                        // `jmp [mem]` without an index register is a tail call through a
                        // pointer (an import, a global or a vtable slot), never a switch.
                        let through_pointer = instr.op0_kind() == OpKind::Memory
                            && instr.memory_index() == Register::None;
                        if !through_pointer {
                            pending_jumps.push(cur_rva);
                        }
                        break;
                    }
                    // A handler can continue after int3 or `int n` (a debugger-style handler
                    // advances Rip), so decode on, except after __fastfail (int 0x29) and
                    // into int3 padding.
                    FlowControl::Interrupt
                        if !(instr.mnemonic() == Mnemonic::Int && instr.immediate8() == 0x29)
                            && pe
                                .rva_to_offset(next_rva)
                                .and_then(|o| pe.raw.get(o))
                                .is_some_and(|&b| b != 0xcc) =>
                    {
                        cur_rva = next_rva;
                    }
                    FlowControl::Return | FlowControl::Exception | FlowControl::Interrupt => {
                        break;
                    }
                    FlowControl::IndirectCall => {
                        cur_rva = next_rva;
                    }
                    _ => {
                        cur_rva = next_rva;
                    }
                }
            }
        }
        if pending_jumps.is_empty() {
            break;
        }
        let candidates: BTreeSet<u32> = table_candidates
            .iter()
            .chain(&hints.stops)
            .copied()
            .collect();
        // A function without unwind data in a big gap (GHC code) has thousands of candidates
        // and of jumps, and reading every candidate for every jump took minutes. A reading
        // that finds no table for a jump is skipped exactly: a table needs one entry inside
        // the jump's window when the bounds check says it has one entry, and two otherwise.
        // So the candidates are indexed by where their readings' first entry lands, and by
        // the higher of their first two entries when both are past the window's start (the
        // same for every jump of this pass).
        let mut leading: BTreeMap<u32, [[Option<u32>; 2]; 3]> = BTreeMap::new();
        let mut by_first_entry: BTreeMap<u32, Vec<usize>> = BTreeMap::new();
        let mut by_second_entry: BTreeMap<u32, Vec<usize>> = BTreeMap::new();
        for (pos, &c) in table_candidates.iter().enumerate() {
            let entries = *leading.entry(c).or_insert_with(|| {
                let stop_at = candidates.range(c.saturating_add(1)..).next().copied();
                leading_code_entries(pe, c, stop_at)
            });
            for [first, second] in entries {
                if let Some(t) = first {
                    by_first_entry.entry(t).or_default().push(pos);
                    if let Some(u) = second
                        && t.min(u) >= table_lo
                    {
                        by_second_entry.entry(t.max(u)).or_default().push(pos);
                    }
                }
            }
        }
        for jmp_rva in std::mem::take(&mut pending_jumps) {
            // The bounds check gives the entry count when it sits right before the jump. The
            // register feeding the jump gives the table. Without either, every table candidate
            // is tried, each read only up to the next candidate.
            let count = two_level_table_count(pe, &insns, jmp_rva).or_else(|| {
                // The byte-register bound is only trusted for MSVC tables, which sit in
                // the code section: elsewhere a too-large count reads past the table into
                // unrelated data and invents cases.
                let msvc_table =
                    jump_table_base(pe, &insns, jmp_rva).is_some_and(|t| is_exec_rva(pe, t));
                jump_table_entry_count(&insns, jmp_rva, msvc_table)
            });
            // Without unwind data the window also reaches past the jump: a function can run on
            // into blocks far from its entry (code it jumps to that nothing calls, such as the
            // second half of curl's setopt switch), and their switches dispatch near them.
            let (jlo, jhi) = match region {
                Some(r) if r.from_pdata => (table_lo, table_hi),
                _ => {
                    let hi = table_hi.max(jmp_rva.saturating_add(0x4000));
                    (table_lo, region.map_or(hi, |r| hi.min(r.hi)))
                }
            };
            let read = |t: u32, known_base: bool| {
                let stop_at = candidates.range(t.saturating_add(1)..).next().copied();
                // The code that turns an entry into the target names the encoding.
                let encoding = known_base
                    .then(|| jump_table_encoding(pe, &insns, jmp_rva, t))
                    .flatten();
                recover_jump_table(pe, t, jlo, jhi, count, stop_at, known_base, encoding)
            };
            let exact = jump_table_base(pe, &insns, jmp_rva)
                .map(|t| (t, read(t, true)))
                .filter(|(_, t)| !t.is_empty());
            let mut tables: Vec<(u32, Vec<u32>)> = match exact {
                Some(t) => vec![t],
                None => {
                    // The candidates in reverse order, without those that read nothing here.
                    let index = if count == Some(1) {
                        &by_first_entry
                    } else {
                        &by_second_entry
                    };
                    let mut maybe: Vec<usize> = if jlo < jhi {
                        index
                            .range(jlo..jhi)
                            .flat_map(|(_, p)| p.iter().copied())
                            .collect()
                    } else {
                        Vec::new()
                    };
                    maybe.sort_unstable_by(|a, b| b.cmp(a));
                    maybe.dedup();
                    maybe
                        .into_iter()
                        .map(|pos| {
                            let c = table_candidates[pos];
                            (c, read(c, false))
                        })
                        .collect()
                }
            };
            if let Some(n) = count
                && tables.iter().any(|(_, t)| t.len() == n)
            {
                tables.retain(|(_, t)| t.len() == n);
            }
            used_tables.extend(
                tables
                    .iter()
                    .filter(|(_, t)| !t.is_empty())
                    .map(|(r, _)| *r),
            );
            for t in tables.into_iter().flat_map(|(_, t)| t) {
                // A case outside the function is code GCC moved to a `.cold` partition. The
                // dispatch reaches it as a tail call, like a branch into that partition.
                if t < jlo || t >= jhi || outside(t) {
                    callees.push(t);
                    continue;
                }
                local_switch_targets.insert(t);
                if visited_blocks.insert(t) {
                    block_queue.push_back(t);
                }
            }
        }
    }

    let found = TableHints {
        stops: table_candidates.into_iter().collect(),
        data: used_tables,
    };
    (
        DecodedFunction {
            insns,
            local_switch_targets,
            callees,
            code_refs,
            interior_refs,
            data_refs,
            implausible,
        },
        found,
    )
}

/// The number of entries of the jump table used by the indirect `jmp` at `jmp_rva`, taken from
/// the bounds check that guards it: `cmp idx, N` then `ja default` (N + 1 entries) or
/// `jae default` (N entries), with the table code on the fall-through path, or a mask of the
/// index (`and idx, 3`: 4 entries). The compare or mask must be on the register that indexes
/// the table load (or one copied into it), so an unrelated check right before the dispatch is
/// not taken as the bound.
fn jump_table_entry_count(
    insns: &BTreeMap<u32, Instruction>,
    jmp_rva: u32,
    byte_bound: bool,
) -> Option<usize> {
    entry_count_from(insns, jmp_rva, Vec::new(), byte_bound)
}

/// The entry count of the second table of an MSVC two-level switch: a byte table maps the
/// bounded index to a case number, and the case number indexes the table of targets.
///
/// ```text
/// cmp    eax, 0x72              ; the byte table has 0x73 entries
/// ja     default
/// movzx  eax, byte [r10 + rax + bytes]
/// mov    ecx, [r10 + rax*4 + targets]
/// add    rcx, r10
/// jmp    rcx
/// ```
///
/// The bounds check counts the byte table; the target table has one entry more than the
/// largest byte in it. The byte load may also read `[rax + r10*1 + bytes]`: with a scale of 1
/// its two registers are interchangeable, and the bounded index is the one that isn't the image
/// base the target load adds.
fn two_level_table_count(
    pe: &PeFile,
    insns: &BTreeMap<u32, Instruction>,
    jmp_rva: u32,
) -> Option<usize> {
    let prev_of = |rva: u32| {
        insns
            .range(..rva)
            .next_back()
            .filter(|(r, i)| **r + i.len() as u32 == rva)
            .map(|(r, i)| (*r, *i))
    };
    let mut cur = jmp_rva;
    let mut case_reg = None;
    let mut base_reg = Register::None;
    for _ in 0..8 {
        let (rva, prev) = prev_of(cur)?;
        if prev.flow_control() != FlowControl::Next {
            return None;
        }
        match case_reg {
            None if prev.memory_index_scale() == 4 && prev.memory_index() != Register::None => {
                case_reg = Some(prev.memory_index().full_register());
                base_reg = prev.memory_base().full_register();
            }
            Some(reg)
                if prev.op_count() >= 1
                    && prev.op0_kind() == OpKind::Register
                    && prev.op0_register().full_register() == reg =>
            {
                // The case number must come straight from a byte table indexed by the bounded
                // index; any other write means this is not a two-level dispatch.
                if prev.mnemonic() != Mnemonic::Movzx
                    || prev.op1_kind() != OpKind::Memory
                    || prev.memory_size().size() != 1
                    || prev.memory_index() == Register::None
                    || prev.memory_index_scale() != 1
                {
                    return None;
                }
                let bytes_rva = u32::try_from(prev.memory_displacement64()).ok()?;
                let index = if prev.memory_index().full_register() == base_reg
                    && prev.memory_base() != Register::None
                {
                    prev.memory_base().full_register()
                } else {
                    prev.memory_index().full_register()
                };
                let n = entry_count_from(insns, rva, vec![index], false)?;
                let off = pe.rva_to_offset(bytes_rva)?;
                let bytes = pe.raw.get(off..off.checked_add(n)?)?;
                return bytes.iter().max().map(|&m| usize::from(m) + 1);
            }
            _ => {}
        }
        cur = rva;
    }
    None
}

/// The bounds check before `start` on the switch index: `index_regs` are the registers known to
/// hold the index at `start` (more are found from the table loads walking back).
/// `byte_bound` accepts an index zero-extended from a byte register as the bound (256).
fn entry_count_from(
    insns: &BTreeMap<u32, Instruction>,
    start: u32,
    mut index_regs: Vec<Register>,
    byte_bound: bool,
) -> Option<usize> {
    let prev_of = |rva: u32| {
        insns
            .range(..rva)
            .next_back()
            .filter(|(r, i)| **r + i.len() as u32 == rva)
            .map(|(r, i)| (*r, *i))
    };
    let mut cur = start;
    for _ in 0..16 {
        let (prev_rva, prev) = prev_of(cur)?;
        match prev.flow_control() {
            FlowControl::Next => {
                // Walking backwards, a write to an index register ends its history, unless it
                // is a plain copy: then the source register held the index before.
                let writes = prev.op_count() >= 1
                    && prev.op0_kind() == OpKind::Register
                    && !matches!(
                        prev.mnemonic(),
                        Mnemonic::Cmp | Mnemonic::Test | Mnemonic::Bt
                    );
                if writes && prev.mnemonic() != Mnemonic::And {
                    let dst = prev.op0_register().full_register();
                    if let Some(pos) = index_regs.iter().position(|r| *r == dst) {
                        // An index zero-extended from a byte register has 256 values: MSVC
                        // dispatches Python's opcodes this way, with no compare.
                        if byte_bound
                            && prev.mnemonic() == Mnemonic::Movzx
                            && prev.op1_kind() == OpKind::Register
                            && prev.op1_register().size() == 1
                        {
                            return Some(256);
                        }
                        index_regs.remove(pos);
                        let copy = matches!(
                            prev.mnemonic(),
                            Mnemonic::Mov | Mnemonic::Movsxd | Mnemonic::Movzx | Mnemonic::Movsx
                        ) && prev.op1_kind() == OpKind::Register;
                        if copy {
                            index_regs.push(prev.op1_register().full_register());
                        }
                    }
                }
                if prev.memory_index_scale() >= 4 && prev.memory_index() != Register::None {
                    index_regs.push(prev.memory_index().full_register());
                }
                // `and idx, 2^k - 1` bounds the index without a compare.
                if prev.mnemonic() == Mnemonic::And
                    && prev.op0_kind() == OpKind::Register
                    && index_regs.contains(&prev.op0_register().full_register())
                    && matches!(
                        prev.op1_kind(),
                        OpKind::Immediate8
                            | OpKind::Immediate8to32
                            | OpKind::Immediate8to64
                            | OpKind::Immediate32
                            | OpKind::Immediate32to64
                    )
                {
                    let n = prev.immediate(1).wrapping_add(1);
                    return (n.is_power_of_two() && n <= 4096).then_some(n as usize);
                }
                cur = prev_rva;
            }
            FlowControl::ConditionalBranch => {
                let (cmp_rva, cmp) = prev_of(prev_rva)?;
                if cmp.mnemonic() != Mnemonic::Cmp
                    || cmp.op0_kind() != OpKind::Register
                    || !compares_index(insns, cmp_rva, &cmp, &index_regs)
                    || !matches!(
                        cmp.op1_kind(),
                        OpKind::Immediate8
                            | OpKind::Immediate8to16
                            | OpKind::Immediate8to32
                            | OpKind::Immediate8to64
                            | OpKind::Immediate16
                            | OpKind::Immediate32
                            | OpKind::Immediate32to64
                    )
                {
                    return None;
                }
                let bits = cmp.op0_register().size() * 8;
                let mask = if bits >= 64 {
                    u64::MAX
                } else {
                    (1u64 << bits) - 1
                };
                let limit = cmp.immediate(1) & mask;
                let n = match prev.condition_code() {
                    ConditionCode::a => limit.checked_add(1)?,
                    ConditionCode::ae => limit,
                    _ => return None,
                };
                return usize::try_from(n).ok().filter(|&n| n > 0 && n <= 4096);
            }
            _ => return None,
        }
    }
    None
}

/// Whether the `cmp` at `cmp_rva` tests the switch index: its register is one of `index_regs`,
/// or the index was copied from it earlier and neither register changed in between
/// (`movzx r8d, dl` ... `cmp dl, 3`). The walk back is linear and may cross conditional jumps,
/// which write no registers.
fn compares_index(
    insns: &BTreeMap<u32, Instruction>,
    cmp_rva: u32,
    cmp: &Instruction,
    index_regs: &[Register],
) -> bool {
    let reg = cmp.op0_register().full_register();
    if index_regs.contains(&reg) {
        return true;
    }
    let mut cur = cmp_rva;
    for _ in 0..16 {
        let Some((&rva, prev)) = insns
            .range(..cur)
            .next_back()
            .filter(|(r, i)| **r + i.len() as u32 == cur)
        else {
            return false;
        };
        if !matches!(
            prev.flow_control(),
            FlowControl::Next | FlowControl::ConditionalBranch
        ) {
            return false;
        }
        if prev.flow_control() == FlowControl::Next
            && prev.op_count() >= 1
            && prev.op0_kind() == OpKind::Register
            && !matches!(
                prev.mnemonic(),
                Mnemonic::Cmp | Mnemonic::Test | Mnemonic::Bt
            )
        {
            let dst = prev.op0_register().full_register();
            let copies_cmp_reg = matches!(
                prev.mnemonic(),
                Mnemonic::Mov | Mnemonic::Movsxd | Mnemonic::Movzx | Mnemonic::Movsx
            ) && prev.op1_kind() == OpKind::Register
                && prev.op1_register().full_register() == reg;
            if index_regs.contains(&dst) {
                return copies_cmp_reg;
            }
            if dst == reg {
                return false;
            }
        }
        cur = rva;
    }
    false
}

/// The switch table the indirect `jmp` at `jmp_rva` reads, found by following its target
/// register back to the scaled load that produced it:
/// - Clang/GCC: `lea B, [rip+table]` ... `movsxd R, [B+idx*4]; add R, B; jmp R`
/// - MSVC: `mov R32, [IMAGEBASE+idx*4+table_rva]; add R, IMAGEBASE; jmp R`
/// - absolute: `jmp [B+idx*8]` or `mov R, [B+idx*8+disp]; jmp R`
fn jump_table_base(pe: &PeFile, insns: &BTreeMap<u32, Instruction>, jmp_rva: u32) -> Option<u32> {
    let jmp = insns.get(&jmp_rva)?;
    let table_from_load = |load: &Instruction| -> Option<u32> {
        if load.memory_index_scale() < 4 || load.memory_index() == Register::None {
            return None;
        }
        let disp = load.memory_displacement64();
        if disp != 0 {
            return u32::try_from(disp)
                .ok()
                .filter(|&r| pe.rva_to_offset(r).is_some());
        }
        let base = load.memory_base().full_register();
        if base == Register::None {
            return None;
        }
        // The LEA that set the base register: the closest one before the jump, or failing
        // that (a loop back edge) any in the function.
        let lea_target = |(_, i): (&u32, &Instruction)| {
            (i.mnemonic() == Mnemonic::Lea
                && i.op0_kind() == OpKind::Register
                && i.op0_register().full_register() == base)
                .then(|| rip_relative_rva(pe, i))
                .flatten()
        };
        insns
            .range(..jmp_rva)
            .rev()
            .find_map(lea_target)
            .or_else(|| insns.range(jmp_rva..).find_map(lea_target))
    };
    if jmp.op0_kind() == OpKind::Memory {
        return table_from_load(jmp);
    }
    if jmp.op0_kind() != OpKind::Register {
        return None;
    }
    let target = jmp.op0_register().full_register();
    let mut cur = jmp_rva;
    for _ in 0..8 {
        let (&prev_rva, prev) = insns
            .range(..cur)
            .next_back()
            .filter(|(r, i)| **r + i.len() as u32 == cur)?;
        if prev.flow_control() != FlowControl::Next {
            return None;
        }
        let writes_target = prev.op_count() >= 1
            && prev.op0_kind() == OpKind::Register
            && prev.op0_register().full_register() == target;
        if writes_target {
            match prev.mnemonic() {
                // `add R, B`: R holds the entry, B the base it is relative to.
                Mnemonic::Add if prev.op1_kind() == OpKind::Register => {}
                Mnemonic::Mov | Mnemonic::Movsxd if prev.op1_kind() == OpKind::Memory => {
                    return table_from_load(prev);
                }
                _ => return None,
            }
        }
        cur = prev_rva;
    }
    None
}

/// The entry encoding the dispatch at `jmp_rva` uses for the table at `table_rva`, as an index
/// into `recover_jump_table`'s decoders: 0 when it adds the image base (MSVC's RVA tables), 1
/// when it adds the table's own address (GCC, Clang), 2 for `jmp [table + index*8]`. `None`
/// when the code doesn't show it.
fn jump_table_encoding(
    pe: &PeFile,
    insns: &BTreeMap<u32, Instruction>,
    jmp_rva: u32,
    table_rva: u32,
) -> Option<usize> {
    let jmp = insns.get(&jmp_rva)?;
    if jmp.op0_kind() == OpKind::Memory {
        return (jmp.memory_index_scale() == 8).then_some(2);
    }
    if jmp.op0_kind() != OpKind::Register {
        return None;
    }
    let target = jmp.op0_register().full_register();
    let mut cur = jmp_rva;
    let mut base = None;
    for _ in 0..8 {
        let (&prev_rva, prev) = insns
            .range(..cur)
            .next_back()
            .filter(|(r, i)| **r + i.len() as u32 == cur)?;
        if prev.flow_control() != FlowControl::Next {
            return None;
        }
        if prev.op_count() >= 1
            && prev.op0_kind() == OpKind::Register
            && prev.op0_register().full_register() == target
        {
            match prev.mnemonic() {
                Mnemonic::Add if prev.op1_kind() == OpKind::Register => {
                    base = Some(prev.op1_register().full_register());
                    break;
                }
                Mnemonic::Mov if prev.op1_kind() == OpKind::Memory => {
                    return (prev.memory_index_scale() == 8).then_some(2);
                }
                _ => return None,
            }
        }
        cur = prev_rva;
    }
    let base = base?;
    let lea = insns.range(..jmp_rva).rev().find_map(|(_, i)| {
        (i.mnemonic() == Mnemonic::Lea
            && i.op0_kind() == OpKind::Register
            && i.op0_register().full_register() == base)
            .then(|| rip_relative_rva(pe, i))
            .flatten()
    })?;
    if lea == table_rva {
        Some(1)
    } else if lea == 0 {
        Some(0)
    } else {
        None
    }
}

/// Entry widths of the table encodings `recover_jump_table` reads, by encoding index.
const ENTRY_WIDTHS: [usize; 3] = [4, 4, 8];

/// The RVA one entry `b` of the switch table at `table_rva` jumps to, in `encoding`.
fn decode_entry(pe: &PeFile, table_rva: u32, encoding: usize, b: &[u8]) -> Option<u32> {
    match encoding {
        // MSVC 32-bit RVA table (`image_base + entry_u32`).
        0 => Some(u32::from_le_bytes(b.try_into().unwrap())),
        // GCC/MinGW/Clang table-relative signed 32-bit offsets (`table_rva + entry_i32`).
        1 => {
            let rel = i32::from_le_bytes(b.try_into().unwrap());
            (i64::from(table_rva) + i64::from(rel)).try_into().ok()
        }
        // Absolute 64-bit VA table (`entry_u64 - image_base`).
        _ => va_to_rva(pe, u64::from_le_bytes(b.try_into().unwrap())),
    }
}

/// The first two entries of each encoding's reading of the table at `table_rva`, as far as
/// they point at code, as `recover_jump_table` reads it with the next table at `stop_at`.
fn leading_code_entries(
    pe: &PeFile,
    table_rva: u32,
    stop_at: Option<u32>,
) -> [[Option<u32>; 2]; 3] {
    let Some(off) = pe.rva_to_offset(table_rva) else {
        return [[None; 2]; 3];
    };
    let max_bytes = stop_at.map_or(usize::MAX, |s| s.saturating_sub(table_rva) as usize);
    std::array::from_fn(|i| {
        let width = ENTRY_WIDTHS[i];
        let entry = |n: usize| {
            let pos = off + n * width;
            if pos + width > pe.raw.len() || (n + 1) * width > max_bytes {
                return None;
            }
            decode_entry(pe, table_rva, i, &pe.raw[pos..pos + width])
                .filter(|&t| is_exec_rva(pe, t))
        };
        let first = entry(0);
        [first, first.and_then(|_| entry(1))]
    })
}

/// Reads the switch table at `table_rva`. Entries are read until one does not point into the
/// function, until `count` entries when the bounds check gave the size, and never into the
/// next table at `stop_at`. When both the size and the table (`known_base`, from the code that
/// indexes it) are known and no reading stays inside the function, a table whose entries all
/// point at code, some inside the function, is taken too: GCC points cases, often the default,
/// at the function's `.cold` partition.
#[allow(clippy::too_many_arguments)]
fn recover_jump_table(
    pe: &PeFile,
    table_rva: u32,
    fn_rva: u32,
    fn_end: u32,
    count: Option<usize>,
    stop_at: Option<u32>,
    known_base: bool,
    encoding: Option<usize>,
) -> Vec<u32> {
    let Some(off) = pe.rva_to_offset(table_rva) else {
        return Vec::new();
    };
    let in_fn = |rva: u32| rva >= fn_rva && rva < fn_end && is_exec_rva(pe, rva);
    let max = count.unwrap_or(1024).min(4096);
    let max_bytes = stop_at.map_or(usize::MAX, |s| s.saturating_sub(table_rva) as usize);
    let read = |encoding: usize, accept: &dyn Fn(u32) -> bool| {
        let width = ENTRY_WIDTHS[encoding];
        let mut out = Vec::new();
        let mut pos = off;
        while pos + width <= pe.raw.len() && out.len() < max && pos - off + width <= max_bytes {
            match decode_entry(pe, table_rva, encoding, &pe.raw[pos..pos + width])
                .filter(|&t| accept(t))
            {
                Some(t) => out.push(t),
                None => break,
            }
            pos += width;
        }
        out
    };
    // With the encoding known from the dispatch, only that reading counts: a table-relative
    // offset can also look like an RVA of code.
    let wanted = |i: usize| encoding.is_none_or(|e| e == i);
    let modes: Vec<Vec<u32>> = (0..ENTRY_WIDTHS.len())
        .map(|i| {
            if wanted(i) {
                read(i, &in_fn)
            } else {
                Vec::new()
            }
        })
        .collect();
    if let Some(n) = count {
        if let Some(exact) = modes.iter().find(|m| m.len() == n) {
            return exact.clone();
        }
        let any_code = |rva: u32| is_exec_rva(pe, rva);
        if known_base
            && let Some(split) = (0..ENTRY_WIDTHS.len())
                .filter(|&i| wanted(i))
                .map(|i| read(i, &any_code))
                .find(|m| m.len() == n && m.iter().any(|&t| in_fn(t)))
        {
            return split;
        }
    } else if let Some(e) = encoding.filter(|_| known_base && is_exec_rva(pe, table_rva)) {
        // No bounds check next to the dispatch (MSVC can test the index in another fragment
        // of the function), but the code that indexes the table names it, and the table sits
        // in the code section as MSVC puts it. Its cases can sit in the function's other
        // .pdata fragments and its cold section, so read entries while they point at code; the
        // next table and the int3 padding after the table stop it.
        // Only with the encoding the dispatch uses, so an ambiguous table keeps the strict
        // reading.
        let any_code = |rva: u32| is_exec_rva(pe, rva);
        let split = read(e, &any_code);
        if split.len() >= 2 && split.len() > modes[e].len() && split.iter().any(|&t| in_fn(t)) {
            return split;
        }
    }
    let min = count.unwrap_or(2).min(2);
    modes
        .into_iter()
        .find(|m| m.len() >= min)
        .unwrap_or_default()
}

/// What every function of one module is lifted with.
#[derive(Clone, Copy)]
struct FnCtx<'a> {
    pe: &'a PeFile,
    rva_offset: u32,
    known_funcs: &'a BTreeSet<u32>,
    iat_lowerings: &'a BTreeMap<u32, ResolvedImport>,
    iat_thunks: &'a BTreeMap<u32, &'a ResolvedImport>,
    resumable: bool,
    /// Addresses other than return addresses that the program saves and jumps back to.
    saved_pcs: &'a BTreeSet<u32>,
}

fn lift_function(
    ctx: &FnCtx,
    fn_rva: u32,
    insns: &BTreeMap<u32, Instruction>,
    local_switch_targets: &BTreeSet<u32>,
    resume_targets: &BTreeSet<u32>,
) -> Result<LiftedFunction, LiftError> {
    let FnCtx {
        pe,
        rva_offset,
        known_funcs,
        iat_lowerings,
        iat_thunks,
        resumable,
        saved_pcs,
    } = *ctx;
    let mut body = Vec::with_capacity(insns.len() * 2 + 2);
    let label_rvas: Vec<u32> = insns.keys().copied().collect();

    body.push(format!(
        "const uint64_t _mod_base = g_image_base + 0x{rva_offset:x}ULL; (void)_mod_base;"
    ));
    // Exceptions resume at these addresses while this function's C frame is live, and so does
    // RtlRestoreContext with a context RtlCaptureContext took here.
    let mut targets: BTreeSet<u32> = resume_targets
        .iter()
        .copied()
        .filter(|r| insns.contains_key(r))
        .collect();
    for (&rva, instr) in insns {
        let next = rva.saturating_add(instr.len() as u32);
        if instr.mnemonic() == Mnemonic::Call
            && insns.contains_key(&next)
            && direct_import(pe, instr, iat_lowerings, iat_thunks)
                .is_some_and(|i| i.lowering_symbol == EH_CAPTURE_CONTEXT)
        {
            targets.insert(next);
        }
    }
    let combined_fn = rva_offset.saturating_add(fn_rva);
    if !targets.is_empty() {
        let t: Vec<u32> = targets.into_iter().collect();
        body.extend(eh::resume_prologue(combined_fn, &t));
    }
    let resume_points = if resumable {
        let points = resume_labels(pe, insns, iat_lowerings, iat_thunks, saved_pcs);
        body.push(resumable_entry(rva_offset, fn_rva, &points));
        points
            .into_iter()
            .map(|r| (rva_offset.saturating_add(r), r))
            .collect()
    } else {
        Vec::new()
    };

    // Ensure execution enters at fn_rva even if a basic block exists at a lower RVA.
    if let Some(&first_rva) = label_rvas.first()
        && first_rva != fn_rva
    {
        body.push(format!("goto L_{fn_rva:x};"));
    }

    for (&rva, instr) in insns {
        body.push(format!("L_{rva:x}: ;"));
        lift_instruction(ctx, rva, instr, insns, local_switch_targets, &mut body)?;
        // Execution continues at the next instruction, but decoding stopped there (the end
        // of the function's region, usually after a call that does not return). The next
        // label in the C body belongs to other code, so make the fall-through explicit.
        let next_rva = rva.saturating_add(instr.len() as u32);
        let falls_through = matches!(
            instr.flow_control(),
            FlowControl::Next
                | FlowControl::Call
                | FlowControl::IndirectCall
                | FlowControl::ConditionalBranch
        );
        // Code decoded from an exception resume point can overlap other instructions: then
        // the next label in the C body is not where execution continues.
        let next_label = insns.range(rva.saturating_add(1)..).next().map(|(r, _)| *r);
        if falls_through && insns.contains_key(&next_rva) && next_label != Some(next_rva) {
            body.push(format!("goto L_{next_rva:x};"));
        }
        if falls_through && !insns.contains_key(&next_rva) {
            if known_funcs.contains(&next_rva) {
                let combined = rva_offset.saturating_add(next_rva);
                body.push(tail_call_stmt(combined, resumable));
            } else {
                body.push(format!(
                    "rt_trap(\"fell off the end of decoded code at 0x{next_rva:x}\");"
                ));
            }
        }
    }

    if body.iter().any(|s| s.contains(SETJMP_PREPARE)) {
        // The frame record setjmp registers in; it unregisters when this function returns.
        body.insert(
            0,
            "volatile RtSjFrame _sjf __attribute__((cleanup(rt_sj_frame_end))) = { 0 };"
                .to_string(),
        );
    }
    if let Some(push) = body.iter().position(|s| s.starts_with("rt_eh_frame_push(")) {
        if body.iter().any(|s| s.contains(SETJMP_PREPARE)) {
            // Both records live in this function's frame: an exception resuming it must keep
            // its setjmp registrations, and a longjmp into it its resume point.
            body.insert(push + 1, eh::PAIR_WITH_SETJMP.to_string());
        }
        body.insert(0, eh::RESUME_FRAME_DECL.to_string());
    }

    Ok(LiftedFunction {
        rva: combined_fn,
        name: format!("fn_{combined_fn:x}"),
        body_statements: body,
        label_rvas,
        resume_points,
        resumable,
    })
}

/// The labels a resumable function can be entered at: the return address of every call that
/// pushes one (a call to a lifted function or through a pointer, not an API lowered in place),
/// and the decoded `saved_pcs`. The Go scheduler saves such an address and later jumps back to
/// it, possibly on another stack, when no C frame that made the call is left.
fn resume_labels(
    pe: &PeFile,
    insns: &BTreeMap<u32, Instruction>,
    iat_lowerings: &BTreeMap<u32, ResolvedImport>,
    iat_thunks: &BTreeMap<u32, &ResolvedImport>,
    saved_pcs: &BTreeSet<u32>,
) -> Vec<u32> {
    let mut labels: BTreeSet<u32> = insns
        .iter()
        .filter(|(_, i)| {
            i.mnemonic() == Mnemonic::Call
                && !(i.is_call_far() || i.is_call_far_indirect())
                && direct_import(pe, i, iat_lowerings, iat_thunks).is_none()
        })
        .map(|(&rva, i)| rva.saturating_add(i.len() as u32))
        .filter(|r| insns.contains_key(r))
        .collect();
    if let (Some((&lo, _)), Some((&hi, _))) = (insns.first_key_value(), insns.last_key_value()) {
        labels.extend(saved_pcs.range(lo..=hi).filter(|r| insns.contains_key(r)));
    }
    labels.into_iter().collect()
}

/// The places in a Go module that the runtime jumps to other than return addresses:
/// `runtime.goexit+1`, the return address `newproc` gives every goroutine's function, and each
/// function's `CALL runtime.deferreturn`, where a recovered panic continues.
fn go_saved_pcs(pe: &PeFile) -> BTreeSet<u32> {
    let mut pcs = BTreeSet::new();
    for f in &pe.go_funcs {
        if f.deferreturn != 0 {
            pcs.insert(f.entry_rva.saturating_add(f.deferreturn));
        }
        if f.name == "runtime.goexit" {
            pcs.insert(f.entry_rva.saturating_add(1));
        }
    }
    pcs
}

/// The entry of a resumable function: `at` names a resume point to continue at, or is 0 for
/// the start. Entered at the start with the native stack nearly used up, it returns its own
/// address instead, which unwinds every C frame to the nearest native caller; that one enters
/// the function again on an empty native stack. Deep guest recursion therefore can't overflow
/// the native stack.
fn resumable_entry(rva_offset: u32, fn_rva: u32, points: &[u32]) -> String {
    let combined_fn = rva_offset.saturating_add(fn_rva);
    let mut s = String::from("if (__builtin_expect(at != 0u, 0)) {");
    if !points.is_empty() {
        s.push_str(" switch (at) {");
        for &p in points {
            let combined = rva_offset.saturating_add(p);
            s.push_str(&format!(" case 0x{combined:x}u: goto L_{p:x};"));
        }
        s.push_str(" default: break; }");
    }
    s.push_str(&format!(
        " return rt_no_resume_point(c, at, 0x{combined_fn:x}u); }} else if (__builtin_expect(RT_HOST_SP() < c->host_floor, 0)) return _mod_base + 0x{fn_rva:x}ULL;"
    ));
    s
}

/// A tail call to the lifted function at combined RVA `combined`.
fn tail_call_stmt(combined: u32, resumable: bool) -> String {
    if resumable {
        format!("return fn_{combined:x}(c, 0u);")
    } else {
        format!("fn_{combined:x}(c); return;")
    }
}

/// A call that pushed `ret` (a C expression) as its return address; `call` is the C call
/// expression. In a resumable module the call continues here only when the callee returned to
/// that address. Any other address is where the guest continues, and the caller hands it up.
fn call_stmt(call: &str, ret: &str, resumable: bool) -> String {
    if resumable {
        format!("{{ uint64_t _r = {call}; if (__builtin_expect(_r != {ret}, 0)) return _r; }}")
    } else {
        format!("{call};")
    }
}

const SETJMP_PREPARE: &str = "rt_sj_prepare(";
const EH_CAPTURE_CONTEXT: &str = "rt_api_eh_capture_context";

/// The import a `call` reaches directly: through its IAT slot or an IAT thunk.
fn direct_import<'a>(
    pe: &PeFile,
    instr: &Instruction,
    iat_lowerings: &'a BTreeMap<u32, ResolvedImport>,
    iat_thunks: &BTreeMap<u32, &'a ResolvedImport>,
) -> Option<&'a ResolvedImport> {
    if instr.op0_kind() == OpKind::NearBranch64 {
        let target = va_to_rva(pe, instr.near_branch_target())?;
        iat_thunks.get(&target).copied()
    } else if instr.op0_kind() == OpKind::Memory {
        iat_lowerings.get(&rip_relative_rva(pe, instr)?)
    } else {
        None
    }
}

/// The C statement for a direct call to an imported API returning to `ret_rva`. setjmp is
/// emitted in place: the native setjmp has to run in this lifted function's own frame, so a
/// later longjmp can return into it. The exception lowerings get the guest return address,
/// which a call to an API does not push.
fn api_call_stmt(lowering_symbol: &str, ret_rva: u32) -> String {
    if lowering_symbol == rosettost_ir::CRT_SETJMP_SYMBOL {
        format!("{{ jmp_buf *_jb = {SETJMP_PREPARE}c, &_sjf); if (_setjmp(*_jb)) {{}} }}")
    } else if rosettost_ir::eh_needs_return_address(lowering_symbol) {
        format!("rt_eh_ret = _mod_base + 0x{ret_rva:x}ULL; {lowering_symbol}(c);")
    } else {
        format!("{lowering_symbol}(c);")
    }
}

/// The C statement for a tail jump to an imported API: the API returns straight to our caller.
/// In a resumable module the function returns the address the API returns to.
fn api_tail_stmt(lowering_symbol: &str, resumable: bool) -> String {
    let eh_ret = if rosettost_ir::eh_needs_return_address(lowering_symbol) {
        "rt_eh_ret = _r; "
    } else {
        ""
    };
    if resumable {
        format!(
            "{{ uint64_t _r = rd64_raw(c->rsp); c->rsp += 8; {eh_ret}{lowering_symbol}(c); return _r; }}"
        )
    } else if eh_ret.is_empty() {
        format!("c->rsp += 8; {lowering_symbol}(c); return;")
    } else {
        format!("rt_eh_ret = rd64_raw(c->rsp); c->rsp += 8; {lowering_symbol}(c); return;")
    }
}

fn lift_instruction(
    ctx: &FnCtx,
    rva: u32,
    instr: &Instruction,
    fn_insns: &BTreeMap<u32, Instruction>,
    local_switch_targets: &BTreeSet<u32>,
    out: &mut Vec<String>,
) -> Result<(), LiftError> {
    let FnCtx {
        pe,
        rva_offset,
        known_funcs,
        iat_lowerings,
        iat_thunks,
        resumable,
        ..
    } = *ctx;
    let next_rva = rva.saturating_add(instr.len() as u32);
    let m = instr.mnemonic();

    // `mov r/m, sreg` reads a segment selector. In a 64-bit Windows process these are fixed:
    // CS 0x33, FS 0x53 (the 32-bit TEB selector), and SS, DS, ES and GS 0x2B. The Free Pascal
    // runtime reads SS at startup (Double Commander).
    if m == Mnemonic::Mov
        && instr.op_count() == 2
        && instr.op1_kind() == OpKind::Register
        && instr.op1_register().is_segment_register()
    {
        let sel = match instr.op1_register() {
            Register::CS => 0x33u32,
            Register::FS => 0x53,
            _ => 0x2B,
        };
        write_op(pe, instr, 0, &format!("0x{sel:x}ULL"), out);
        return Ok(());
    }
    // Only GPRs, XMM/YMM registers and (for the modelled x87 subset) ST(i) have state in
    // CpuState. Anything else (MMX, AVX-512 zmm and mask registers, segment and control
    // registers) must not silently alias rax.
    let has_unmodelled_reg = (0..instr.op_count()).any(|op| {
        instr.op_kind(op) == OpKind::Register && {
            let reg = instr.op_register(op);
            !(reg.is_gpr() || reg.is_xmm() || reg.is_ymm() || (reg.is_st() && x87::handles(m)))
        }
    });
    if has_unmodelled_reg {
        out.push(format!(
            "rt_trap(\"unsupported register at RVA 0x{rva:x}: {instr}\");"
        ));
        return Ok(());
    }
    let g = X64Guest(pe);
    if bitops::lift_bitops(&g, instr, out)
        || simd::lift_vector(&g, instr, out)
        || x87::lift_x87(&g, rva, instr, out)
    {
        return Ok(());
    }

    match m {
        // Without CET shadow stacks (CPUID does not report them) rdssp and incssp are NOPs.
        Mnemonic::Nop
        | Mnemonic::Endbr64
        | Mnemonic::Endbr32
        | Mnemonic::Fnop
        | Mnemonic::Rdsspd
        | Mnemonic::Rdsspq
        | Mnemonic::Incsspd
        | Mnemonic::Incsspq => {}
        // Windows reports both with the context's Rip at the instruction itself.
        Mnemonic::Int3 => out.push(eh::fault_stmt(
            rva,
            &local_continuations(rva, next_rva, fn_insns),
            "0x80000003u /* EXCEPTION_BREAKPOINT */",
            1,
            ("0", "0"),
            resumable,
        )),
        Mnemonic::Ud2 => out.push(eh::fault_stmt(
            rva,
            &local_continuations(rva, next_rva, fn_insns),
            "0xC000001Du /* EXCEPTION_ILLEGAL_INSTRUCTION */",
            0,
            ("0", "0"),
            resumable,
        )),

        // --- Data movement ---
        Mnemonic::Mov => {
            let src = read_op(pe, instr, 1);
            if instr.op0_kind() == OpKind::Register && image_immediate_rva(pe, instr, 1).is_some() {
                write_reg(
                    full_register_for_image_address(instr.op0_register()),
                    &src,
                    out,
                );
            } else {
                write_op(pe, instr, 0, &src, out);
            }
        }
        Mnemonic::Movzx => {
            let src = read_op(pe, instr, 1);
            write_op(pe, instr, 0, &src, out);
        }
        Mnemonic::Movsx | Mnemonic::Movsxd => {
            let src_bits = op_bit_width(instr, 1);
            let src = read_op(pe, instr, 1);
            let sext = sign_extend_expr(&src, src_bits);
            write_op(pe, instr, 0, &sext, out);
        }
        Mnemonic::Lea => {
            let addr = mem_addr_expr(pe, instr);
            let dest = instr.op0_register();
            if image_displacement_rva(pe, instr).is_some() && dest.size() == 4 {
                // A 32-bit lea cuts its result to 32 bits; once the image has moved above 4 GB
                // that would cut the address, so then it keeps all 64.
                let val = format!(
                    "(g_image_moved_size ? (uint64_t)({addr}) : (uint64_t)(uint32_t)({addr}))"
                );
                write_reg(dest.full_register(), &val, out);
            } else {
                write_op(pe, instr, 0, &addr, out);
            }
        }
        Mnemonic::Xchg => {
            if instr.op0_kind() == OpKind::Memory || instr.op1_kind() == OpKind::Memory {
                let bits = op_bit_width(instr, 0);
                let reg_op = if instr.op0_kind() == OpKind::Memory {
                    1
                } else {
                    0
                };
                let addr = mem_addr_expr(pe, instr);
                let val = read_op(pe, instr, reg_op);
                out.push(format!(
                    "{{ uint{bits}_t _old = __atomic_exchange_n((uint{bits}_t*)(uintptr_t)({addr}), (uint{bits}_t)({val}), __ATOMIC_SEQ_CST);"
                ));
                write_op(pe, instr, reg_op, "_old", out);
                out.push("}".to_string());
            } else {
                let a = read_op(pe, instr, 0);
                let b = read_op(pe, instr, 1);
                out.push(format!("{{ uint64_t _tmp = {a};"));
                write_op(pe, instr, 0, &b, out);
                write_op(pe, instr, 1, "_tmp", out);
                out.push("}".to_string());
            }
        }
        Mnemonic::Push => {
            // Read the source before rsp moves: `push [rsp+8]` and `push rsp` use the old rsp.
            let val = read_op(pe, instr, 0);
            let size = -instr.stack_pointer_increment();
            let bits = size * 8;
            out.push(format!(
                "{{ uint{bits}_t _v = (uint{bits}_t)({val}); c->rsp -= {size}; wr{bits}(c->rsp, _v); }}"
            ));
        }
        Mnemonic::Pop => {
            // A 16-bit pop reads 2 bytes and moves rsp by 2, like the 16-bit push.
            let size = instr.stack_pointer_increment();
            let bits = size * 8;
            out.push(format!(
                "{{ uint64_t _v = rd{bits}_raw(c->rsp); c->rsp += {size};"
            ));
            write_op(pe, instr, 0, "_v", out);
            out.push("}".to_string());
        }
        Mnemonic::Leave => {
            out.push("c->rsp = c->rbp; c->rbp = rd64_raw(c->rsp); c->rsp += 8;".to_string());
        }
        Mnemonic::Cbw => {
            out.push(
                "c->rax = (c->rax & ~0xFFFFULL) | (uint16_t)(int16_t)(int8_t)(c->rax & 0xFF);"
                    .to_string(),
            );
        }
        Mnemonic::Cwde => {
            out.push(
                "c->rax = (uint64_t)(uint32_t)(int32_t)(int16_t)(c->rax & 0xFFFF);".to_string(),
            );
        }
        Mnemonic::Cdqe => {
            out.push("c->rax = (uint64_t)(int64_t)(int32_t)(c->rax & 0xFFFFFFFFULL);".to_string());
        }
        Mnemonic::Cdq => {
            out.push(
                "c->rdx = ((int32_t)(c->rax & 0xFFFFFFFFULL) < 0) ? 0xFFFFFFFFULL : 0ULL;"
                    .to_string(),
            );
        }
        Mnemonic::Cqo => {
            out.push("c->rdx = ((int64_t)c->rax < 0) ? ~0ULL : 0ULL;".to_string());
        }
        Mnemonic::Bswap => {
            let bits = op_bit_width(instr, 0);
            let src = read_op(pe, instr, 0);
            let swapped = if bits == 32 {
                format!("__builtin_bswap32((uint32_t)({src}))")
            } else {
                format!("__builtin_bswap64((uint64_t)({src}))")
            };
            write_op(pe, instr, 0, &swapped, out);
        }

        // --- Atomic LOCK-prefixed memory RMW operations ---
        Mnemonic::Add | Mnemonic::Sub | Mnemonic::And | Mnemonic::Or | Mnemonic::Xor
            if instr.has_lock_prefix() && instr.op0_kind() == OpKind::Memory =>
        {
            let bits = op_bit_width(instr, 0);
            let addr = mem_addr_expr(pe, instr);
            let b = read_op(pe, instr, 1);
            let (atomic_fn, flag_fn) = match m {
                Mnemonic::Add => ("__atomic_fetch_add", format!("rt_add{bits}(c, _old, _rhs)")),
                Mnemonic::Sub => ("__atomic_fetch_sub", format!("rt_sub{bits}(c, _old, _rhs)")),
                Mnemonic::And => (
                    "__atomic_fetch_and",
                    format!("rt_logic{bits}(c, _old & _rhs)"),
                ),
                Mnemonic::Or => (
                    "__atomic_fetch_or",
                    format!("rt_logic{bits}(c, _old | _rhs)"),
                ),
                _ => (
                    "__atomic_fetch_xor",
                    format!("rt_logic{bits}(c, _old ^ _rhs)"),
                ),
            };
            out.push(format!(
                "{{ uint{bits}_t _rhs = (uint{bits}_t)({b}); uint{bits}_t _old = {atomic_fn}((uint{bits}_t*)(uintptr_t)({addr}), _rhs, __ATOMIC_SEQ_CST); (void){flag_fn}; }}"
            ));
        }
        Mnemonic::Inc | Mnemonic::Dec
            if instr.has_lock_prefix() && instr.op0_kind() == OpKind::Memory =>
        {
            let bits = op_bit_width(instr, 0);
            let addr = mem_addr_expr(pe, instr);
            let (atomic_fn, flag_fn) = if m == Mnemonic::Inc {
                ("__atomic_fetch_add", format!("rt_add{bits}(c, _old, 1)"))
            } else {
                ("__atomic_fetch_sub", format!("rt_sub{bits}(c, _old, 1)"))
            };
            out.push(format!(
                "{{ uint8_t _old_cf = c->cf; uint{bits}_t _old = {atomic_fn}((uint{bits}_t*)(uintptr_t)({addr}), (uint{bits}_t)1, __ATOMIC_SEQ_CST); (void){flag_fn}; c->cf = _old_cf; }}"
            ));
        }
        Mnemonic::Xadd if instr.has_lock_prefix() && instr.op0_kind() == OpKind::Memory => {
            let bits = op_bit_width(instr, 0);
            let addr = mem_addr_expr(pe, instr);
            let b = read_op(pe, instr, 1);
            out.push(format!(
                "{{ uint{bits}_t _rhs = (uint{bits}_t)({b}); uint{bits}_t _old = __atomic_fetch_add((uint{bits}_t*)(uintptr_t)({addr}), _rhs, __ATOMIC_SEQ_CST); (void)rt_add{bits}(c, _old, _rhs);"
            ));
            write_op(pe, instr, 1, "_old", out);
            out.push("}".to_string());
        }
        Mnemonic::Cmpxchg if instr.has_lock_prefix() && instr.op0_kind() == OpKind::Memory => {
            let bits = op_bit_width(instr, 0);
            let addr = mem_addr_expr(pe, instr);
            let src = read_op(pe, instr, 1);
            let acc_reg = match bits {
                8 => Register::AL,
                16 => Register::AX,
                32 => Register::EAX,
                _ => Register::RAX,
            };
            let acc = read_reg(acc_reg);
            out.push(format!(
                "{{ uint{bits}_t _exp = (uint{bits}_t)({acc}); uint{bits}_t _des = (uint{bits}_t)({src}); uint{bits}_t _orig = _exp; bool _ok = __atomic_compare_exchange_n((uint{bits}_t*)(uintptr_t)({addr}), &_exp, _des, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); (void)rt_sub{bits}(c, _orig, _exp); if (!_ok) {{"
            ));
            write_reg(acc_reg, "_exp", out);
            out.push("} }".to_string());
        }
        // --- Arithmetic & Flags ---
        Mnemonic::Add => emit_binop_flags(pe, instr, "add", out),
        Mnemonic::Adc => emit_adc_sbb(pe, instr, true, out),
        Mnemonic::Sub => emit_binop_flags(pe, instr, "sub", out),
        Mnemonic::Sbb => emit_adc_sbb(pe, instr, false, out),
        Mnemonic::Cmp => {
            let bits = op_bit_width(instr, 0);
            let a = read_op(pe, instr, 0);
            let b = read_op(pe, instr, 1);
            out.push(format!("(void)rt_sub{bits}(c, {a}, {b});"));
        }
        Mnemonic::Inc => {
            let bits = op_bit_width(instr, 0);
            let a = read_op(pe, instr, 0);
            out.push(format!("{{ uint8_t _old_cf = c->cf; uint64_t _r = rt_add{bits}(c, {a}, 1); c->cf = _old_cf;"));
            write_op(pe, instr, 0, "_r", out);
            out.push("}".to_string());
        }
        Mnemonic::Dec => {
            let bits = op_bit_width(instr, 0);
            let a = read_op(pe, instr, 0);
            out.push(format!("{{ uint8_t _old_cf = c->cf; uint64_t _r = rt_sub{bits}(c, {a}, 1); c->cf = _old_cf;"));
            write_op(pe, instr, 0, "_r", out);
            out.push("}".to_string());
        }
        Mnemonic::Neg => {
            let bits = op_bit_width(instr, 0);
            let a = read_op(pe, instr, 0);
            out.push(format!("{{ uint64_t _r = rt_sub{bits}(c, 0, {a});"));
            write_op(pe, instr, 0, "_r", out);
            out.push("}".to_string());
        }
        Mnemonic::Not => {
            let a = read_op(pe, instr, 0);
            write_op(pe, instr, 0, &format!("~({a})"), out);
        }
        Mnemonic::And => emit_logic_op(pe, instr, "&", true, out),
        Mnemonic::Or => emit_logic_op(pe, instr, "|", true, out),
        Mnemonic::Xor => emit_logic_op(pe, instr, "^", true, out),
        Mnemonic::Test => emit_logic_op(pe, instr, "&", false, out),

        Mnemonic::Imul => emit_imul(pe, instr, out),
        Mnemonic::Mul => emit_mul(pe, instr, out),
        Mnemonic::Idiv | Mnemonic::Div => {
            let signed = m == Mnemonic::Idiv;
            let fault = eh::fault_stmt(
                rva,
                &local_continuations(rva, next_rva, fn_insns),
                "(_de == 1 ? 0xC0000094u : 0xC0000095u)",
                0,
                ("0", "0"),
                resumable,
            );
            emit_div(pe, instr, signed, &fault, out)
        }

        // --- Shifts & Rotates ---
        Mnemonic::Shl | Mnemonic::Sal => emit_shift(pe, instr, "shl", out),
        Mnemonic::Shr => emit_shift(pe, instr, "shr", out),
        Mnemonic::Sar => emit_shift(pe, instr, "sar", out),
        Mnemonic::Rol => emit_shift(pe, instr, "rol", out),
        Mnemonic::Ror => emit_shift(pe, instr, "ror", out),

        // --- Bit tests / scans ---
        Mnemonic::Bt | Mnemonic::Bts | Mnemonic::Btr | Mnemonic::Btc
            if instr.op0_kind() == OpKind::Memory =>
        {
            emit_bit_test_mem(pe, instr, out);
        }
        Mnemonic::Bt | Mnemonic::Bts | Mnemonic::Btr | Mnemonic::Btc => {
            let bits = op_bit_width(instr, 0);
            let a = read_op(pe, instr, 0);
            let idx = read_op(pe, instr, 1);
            let mask = bits - 1;
            out.push(format!(
                "{{ uint64_t _v = {a}; uint64_t _b = ({idx}) & {mask}ULL; c->cf = (uint8_t)((_v >> _b) & 1ULL);"
            ));
            match m {
                Mnemonic::Bts => {
                    write_op(pe, instr, 0, "_v | (1ULL << _b)", out);
                }
                Mnemonic::Btr => {
                    write_op(pe, instr, 0, "_v & ~(1ULL << _b)", out);
                }
                Mnemonic::Btc => {
                    write_op(pe, instr, 0, "_v ^ (1ULL << _b)", out);
                }
                _ => {}
            }
            out.push("}".to_string());
        }
        Mnemonic::Bsf => {
            let bits = op_bit_width(instr, 1);
            let src = read_op(pe, instr, 1);
            out.push(format!(
                "{{ uint64_t _s = {src}; if (_s == 0) {{ c->zf = 1; }} else {{ c->zf = 0; uint64_t _i = (uint64_t)__builtin_ctzll(_s & {});",
                mask_for_bits(bits)
            ));
            write_op(pe, instr, 0, "_i", out);
            out.push("} }".to_string());
        }
        Mnemonic::Bsr => {
            let bits = op_bit_width(instr, 1);
            let src = read_op(pe, instr, 1);
            out.push(format!(
                "{{ uint64_t _s = ({src}) & {}; if (_s == 0) {{ c->zf = 1; }} else {{ c->zf = 0; uint64_t _i = (uint64_t)(63 - __builtin_clzll(_s));",
                mask_for_bits(bits)
            ));
            write_op(pe, instr, 0, "_i", out);
            out.push("} }".to_string());
        }

        // --- Atomic RMW ---
        Mnemonic::Xadd => {
            let bits = op_bit_width(instr, 0);
            let a = read_op(pe, instr, 0);
            let b = read_op(pe, instr, 1);
            out.push(format!(
                "{{ uint64_t _old = {a}; uint64_t _sum = rt_add{bits}(c, _old, {b});"
            ));
            write_op(pe, instr, 0, "_sum", out);
            write_op(pe, instr, 1, "_old", out);
            out.push("}".to_string());
        }
        Mnemonic::Cmpxchg => {
            let bits = op_bit_width(instr, 0);
            let dst = read_op(pe, instr, 0);
            let src = read_op(pe, instr, 1);
            let acc = read_reg(match bits {
                8 => Register::AL,
                16 => Register::AX,
                32 => Register::EAX,
                _ => Register::RAX,
            });
            out.push(format!(
                "{{ uint64_t _d = {dst}; (void)rt_sub{bits}(c, {acc}, _d); if (c->zf) {{"
            ));
            write_op(pe, instr, 0, &src, out);
            out.push("} else {".to_string());
            write_reg(
                match bits {
                    8 => Register::AL,
                    16 => Register::AX,
                    32 => Register::EAX,
                    _ => Register::RAX,
                },
                "_d",
                out,
            );
            out.push("} }".to_string());
        }

        // --- Direction flag & String ops ---
        Mnemonic::Cld => out.push("c->df = 0;".to_string()),
        Mnemonic::Std => out.push("c->df = 1;".to_string()),
        Mnemonic::Movsb | Mnemonic::Movsw | Mnemonic::Movsd | Mnemonic::Movsq
            if is_string_op(instr) =>
        {
            let step = match m {
                Mnemonic::Movsb => 1,
                Mnemonic::Movsw => 2,
                Mnemonic::Movsd => 4,
                _ => 8,
            };
            let bits = step * 8;
            if instr.has_rep_prefix() {
                out.push(format!(
                    "while (c->rcx != 0) {{ wr{bits}(c->rdi, rd{bits}(c->rsi)); int64_t _d = c->df ? -{step} : {step}; c->rsi += _d; c->rdi += _d; c->rcx--; }}"
                ));
            } else {
                out.push(format!(
                    "{{ wr{bits}(c->rdi, rd{bits}(c->rsi)); int64_t _d = c->df ? -{step} : {step}; c->rsi += _d; c->rdi += _d; }}"
                ));
            }
        }
        Mnemonic::Stosb | Mnemonic::Stosw | Mnemonic::Stosd | Mnemonic::Stosq => {
            let step = match m {
                Mnemonic::Stosb => 1,
                Mnemonic::Stosw => 2,
                Mnemonic::Stosd => 4,
                _ => 8,
            };
            let bits = step * 8;
            if instr.has_rep_prefix() {
                out.push(format!(
                    "while (c->rcx != 0) {{ wr{bits}(c->rdi, (uint{bits}_t)c->rax); int64_t _d = c->df ? -{step} : {step}; c->rdi += _d; c->rcx--; }}"
                ));
            } else {
                out.push(format!(
                    "{{ wr{bits}(c->rdi, (uint{bits}_t)c->rax); int64_t _d = c->df ? -{step} : {step}; c->rdi += _d; }}"
                ));
            }
        }
        Mnemonic::Scasb => {
            if instr.has_repne_prefix() {
                out.push(
                    "while (c->rcx != 0) { (void)rt_sub8(c, c->rax & 0xFF, rd8(c->rdi)); c->rdi += c->df ? -1 : 1; c->rcx--; if (c->zf) break; }"
                        .to_string(),
                );
            } else if instr.has_repe_prefix() {
                out.push(
                    "while (c->rcx != 0) { (void)rt_sub8(c, c->rax & 0xFF, rd8(c->rdi)); c->rdi += c->df ? -1 : 1; c->rcx--; if (!c->zf) break; }"
                        .to_string(),
                );
            } else {
                out.push(
                    "(void)rt_sub8(c, c->rax & 0xFF, rd8(c->rdi)); c->rdi += c->df ? -1 : 1;"
                        .to_string(),
                );
            }
        }

        // --- Conditional move & set ---
        _ if instr.condition_code() != ConditionCode::None && is_cmov(m) => {
            // The destination is written either way, so a 32-bit cmov always clears bits 63:32.
            let cond = cond_expr(instr.condition_code());
            let src = read_op(pe, instr, 1);
            let dst = read_op(pe, instr, 0);
            write_op(pe, instr, 0, &format!("({cond}) ? ({src}) : ({dst})"), out);
        }
        _ if instr.condition_code() != ConditionCode::None && is_setcc(m) => {
            let cond = cond_expr(instr.condition_code());
            match (instr.op0_kind(), reg_field(instr.op0_register())) {
                // A byte store instead of masking the whole register: clang 18's x86 backend
                // crashes ("Cannot select ... trunc to i64") on the masked form inside carry
                // chains, which multi-precision code is full of. The hosts are little-endian,
                // so the first byte of the field is the low byte of the register.
                (OpKind::Register, Some((field, RegSlice::Low8))) => out.push(format!(
                    "*(uint8_t *)&c->{field} = (uint8_t)(({cond}) ? 1u : 0u);"
                )),
                _ => write_op(pe, instr, 0, &format!("({cond}) ? 1ULL : 0ULL"), out),
            }
        }

        // --- Counter-based branches (loop / loope / loopne / jrcxz / jecxz) ---
        Mnemonic::Loop | Mnemonic::Loope | Mnemonic::Loopne => {
            if let Some(target_rva) = va_to_rva(pe, instr.near_branch_target()) {
                let is_32 = matches!(
                    instr.code(),
                    iced_x86::Code::Loop_rel8_64_ECX
                        | iced_x86::Code::Loope_rel8_64_ECX
                        | iced_x86::Code::Loopne_rel8_64_ECX
                );
                let (dec_stmt, nz_expr) = if is_32 {
                    (
                        "c->rcx = (uint64_t)((uint32_t)c->rcx - 1u);",
                        "((uint32_t)c->rcx != 0u)",
                    )
                } else {
                    ("c->rcx -= 1ULL;", "(c->rcx != 0ULL)")
                };
                let cond = match m {
                    Mnemonic::Loope => format!("({nz_expr} && c->zf)"),
                    Mnemonic::Loopne => format!("({nz_expr} && !c->zf)"),
                    _ => nz_expr.to_string(),
                };
                out.push(dec_stmt.to_string());
                emit_cond_branch(ctx, target_rva, &cond, fn_insns, out);
            }
        }
        Mnemonic::Jrcxz | Mnemonic::Jecxz => {
            if let Some(target_rva) = va_to_rva(pe, instr.near_branch_target()) {
                let cond = if m == Mnemonic::Jecxz {
                    "((uint32_t)c->rcx == 0u)"
                } else {
                    "(c->rcx == 0ULL)"
                };
                emit_cond_branch(ctx, target_rva, cond, fn_insns, out);
            }
        }

        // --- Control flow ---
        _ if instr.flow_control() == FlowControl::ConditionalBranch => {
            let cond = cond_expr(instr.condition_code());
            if let Some(target_rva) = va_to_rva(pe, instr.near_branch_target()) {
                emit_cond_branch(ctx, target_rva, cond, fn_insns, out);
            }
        }
        // A far call or jump loads a new code segment, which user-mode Windows code never
        // does on purpose; the decoder reaches these when it runs into data.
        Mnemonic::Call | Mnemonic::Jmp
            if instr.is_call_far()
                || instr.is_call_far_indirect()
                || instr.is_jmp_far()
                || instr.is_jmp_far_indirect() =>
        {
            out.push(unimplemented_trap(rva, instr));
        }
        Mnemonic::Jmp => {
            if instr.op0_kind() == OpKind::NearBranch64 {
                if let Some(target_rva) = va_to_rva(pe, instr.near_branch_target()) {
                    if fn_insns.contains_key(&target_rva) {
                        out.push(format!("goto L_{target_rva:x};"));
                    } else if let Some(imp) = iat_thunks.get(&target_rva) {
                        // Tail jump to an IAT thunk: pop guest return address first so Win64 stack args align.
                        out.push(api_tail_stmt(&imp.lowering_symbol, resumable));
                    } else if known_funcs.contains(&target_rva) {
                        let combined = rva_offset.saturating_add(target_rva);
                        out.push(tail_call_stmt(combined, resumable));
                    } else {
                        out.push(format!(
                            "rt_trap(\"unresolved jmp target 0x{target_rva:x}\");"
                        ));
                    }
                }
            } else if instr.op0_kind() == OpKind::Memory {
                if let Some(iat_rva) = rip_relative_rva(pe, instr)
                    && let Some(imp) = iat_lowerings.get(&iat_rva)
                {
                    out.push(api_tail_stmt(&imp.lowering_symbol, resumable));
                    return Ok(());
                }
                let target = read_op(pe, instr, 0);
                emit_indirect_jmp(&target, local_switch_targets, fn_insns, resumable, out);
            } else {
                let target = read_op(pe, instr, 0);
                emit_indirect_jmp(&target, local_switch_targets, fn_insns, resumable, out);
            }
        }
        Mnemonic::Call => {
            let ret = format!("_mod_base + 0x{next_rva:x}ULL");
            if instr.op0_kind() == OpKind::NearBranch64 {
                if let Some(target_rva) = va_to_rva(pe, instr.near_branch_target()) {
                    if let Some(imp) = iat_thunks.get(&target_rva) {
                        // Direct call to an IAT thunk -> lower directly to the macOS API call.
                        out.push(api_call_stmt(&imp.lowering_symbol, next_rva));
                    } else if known_funcs.contains(&target_rva) {
                        let combined = rva_offset.saturating_add(target_rva);
                        let call = if resumable {
                            format!("fn_{combined:x}(c, 0u)")
                        } else {
                            format!("fn_{combined:x}(c)")
                        };
                        out.push(format!(
                            "c->rsp -= 8; wr64(c->rsp, {ret}); {}",
                            call_stmt(&call, &ret, resumable)
                        ));
                    } else {
                        out.push(format!(
                            "rt_trap(\"unresolved call target 0x{target_rva:x}\");"
                        ));
                    }
                }
            } else {
                if instr.op0_kind() == OpKind::Memory
                    && let Some(iat_rva) = rip_relative_rva(pe, instr)
                    && let Some(imp) = iat_lowerings.get(&iat_rva)
                {
                    out.push(api_call_stmt(&imp.lowering_symbol, next_rva));
                    return Ok(());
                }
                let target = read_op(pe, instr, 0);
                let call = if resumable {
                    format!("rt_resumable_call(c, {target}, {ret})")
                } else {
                    format!("rt_call_indirect(c, {target}, {ret})")
                };
                out.push(call_stmt(&call, &ret, resumable));
            }
        }
        Mnemonic::Ret => {
            let pop = if instr.op_count() == 1 && instr.op0_kind() == OpKind::Immediate16 {
                8 + usize::from(instr.immediate16())
            } else {
                8
            };
            if resumable {
                // The caller continues only if this is the address it pushed.
                out.push(format!(
                    "{{ uint64_t _r = rd64_raw(c->rsp); c->rsp += {pop}; return _r; }}"
                ));
            } else {
                out.push(format!("c->rsp += {pop}; return;"));
            }
        }

        // --- Basic SSE / SSE2 used by GCC/Clang/MSVC prologues and scalar floats ---
        Mnemonic::Xorps | Mnemonic::Xorpd | Mnemonic::Pxor => {
            let d = xmm_index(instr.op0_register());
            if instr.op1_kind() == OpKind::Register {
                let s = xmm_index(instr.op1_register());
                if d == s {
                    out.push(format!("memset(c->xmm[{d}], 0, 16);"));
                } else {
                    out.push(format!(
                        "for (int _i = 0; _i < 16; _i++) c->xmm[{d}][_i] ^= c->xmm[{s}][_i];"
                    ));
                }
            } else {
                let addr = mem_addr_expr(pe, instr);
                out.push(format!(
                    "{{ uint8_t _m[16]; memcpy(_m, (const void*)(uintptr_t)({addr}), 16); for (int _i = 0; _i < 16; _i++) c->xmm[{d}][_i] ^= _m[_i]; }}"
                ));
            }
        }
        Mnemonic::Movaps
        | Mnemonic::Movups
        | Mnemonic::Movapd
        | Mnemonic::Movupd
        | Mnemonic::Movdqa
        | Mnemonic::Movdqu
        | Mnemonic::Movntdq
        | Mnemonic::Movntps
        | Mnemonic::Movntpd => {
            if instr.op0_kind() == OpKind::Register && instr.op1_kind() == OpKind::Register {
                let d = xmm_index(instr.op0_register());
                let s = xmm_index(instr.op1_register());
                out.push(format!("memcpy(c->xmm[{d}], c->xmm[{s}], 16);"));
            } else if instr.op0_kind() == OpKind::Register {
                let d = xmm_index(instr.op0_register());
                let addr = mem_addr_expr(pe, instr);
                out.push(format!(
                    "memcpy(c->xmm[{d}], (const void*)(uintptr_t)({addr}), 16);"
                ));
            } else {
                let s = xmm_index(instr.op1_register());
                let addr = mem_addr_expr(pe, instr);
                out.push(format!(
                    "memcpy((void*)(uintptr_t)({addr}), c->xmm[{s}], 16);"
                ));
            }
        }
        Mnemonic::Movq => {
            if is_xmm(instr.op0_register()) && instr.op1_kind() == OpKind::Register {
                let d = xmm_index(instr.op0_register());
                if is_xmm(instr.op1_register()) {
                    let s = xmm_index(instr.op1_register());
                    out.push(format!(
                        "memcpy(c->xmm[{d}], c->xmm[{s}], 8); memset(c->xmm[{d}] + 8, 0, 8);"
                    ));
                } else {
                    let src = read_op(pe, instr, 1);
                    out.push(format!(
                        "{{ uint64_t _q = {src}; memcpy(c->xmm[{d}], &_q, 8); memset(c->xmm[{d}] + 8, 0, 8); }}"
                    ));
                }
            } else if instr.op0_kind() == OpKind::Register && is_xmm(instr.op1_register()) {
                let s = xmm_index(instr.op1_register());
                out.push(format!("{{ uint64_t _q; memcpy(&_q, c->xmm[{s}], 8);"));
                write_op(pe, instr, 0, "_q", out);
                out.push("}".to_string());
            } else if is_xmm(instr.op0_register()) {
                let d = xmm_index(instr.op0_register());
                let addr = mem_addr_expr(pe, instr);
                out.push(format!(
                    "memcpy(c->xmm[{d}], (const void*)(uintptr_t)({addr}), 8); memset(c->xmm[{d}] + 8, 0, 8);"
                ));
            } else {
                let s = xmm_index(instr.op1_register());
                let addr = mem_addr_expr(pe, instr);
                out.push(format!(
                    "memcpy((void*)(uintptr_t)({addr}), c->xmm[{s}], 8);"
                ));
            }
        }
        Mnemonic::Movsd if !is_string_op(instr) => {
            if is_xmm(instr.op0_register()) && instr.op1_kind() == OpKind::Register {
                let d = xmm_index(instr.op0_register());
                let s = xmm_index(instr.op1_register());
                out.push(format!("memcpy(c->xmm[{d}], c->xmm[{s}], 8);"));
            } else if is_xmm(instr.op0_register()) {
                let d = xmm_index(instr.op0_register());
                let addr = mem_addr_expr(pe, instr);
                out.push(format!(
                    "memcpy(c->xmm[{d}], (const void*)(uintptr_t)({addr}), 8); memset(c->xmm[{d}] + 8, 0, 8);"
                ));
            } else {
                let s = xmm_index(instr.op1_register());
                let addr = mem_addr_expr(pe, instr);
                out.push(format!(
                    "memcpy((void*)(uintptr_t)({addr}), c->xmm[{s}], 8);"
                ));
            }
        }
        Mnemonic::Movss => {
            if is_xmm(instr.op0_register()) && instr.op1_kind() == OpKind::Register {
                let d = xmm_index(instr.op0_register());
                let s = xmm_index(instr.op1_register());
                out.push(format!("memcpy(c->xmm[{d}], c->xmm[{s}], 4);"));
            } else if is_xmm(instr.op0_register()) {
                let d = xmm_index(instr.op0_register());
                let addr = mem_addr_expr(pe, instr);
                out.push(format!(
                    "memcpy(c->xmm[{d}], (const void*)(uintptr_t)({addr}), 4); memset(c->xmm[{d}] + 4, 0, 12);"
                ));
            } else {
                let s = xmm_index(instr.op1_register());
                let addr = mem_addr_expr(pe, instr);
                out.push(format!(
                    "memcpy((void*)(uintptr_t)({addr}), c->xmm[{s}], 4);"
                ));
            }
        }
        Mnemonic::Cvtsi2sd => {
            let d = xmm_index(instr.op0_register());
            let bits = op_bit_width(instr, 1);
            let src = read_op(pe, instr, 1);
            let cast = if bits == 32 {
                format!("(double)(int32_t)(uint32_t)({src})")
            } else {
                format!("(double)(int64_t)({src})")
            };
            out.push(format!(
                "{{ double _r = {cast}; memcpy(c->xmm[{d}], &_r, 8); }}"
            ));
        }
        Mnemonic::Cvttsd2si | Mnemonic::Cvtsd2si => {
            let rhs = read_xmm_f64(pe, instr, 1);
            emit_cvt_to_int(&g, instr, &rhs, m == Mnemonic::Cvttsd2si, out);
        }
        Mnemonic::Ucomisd | Mnemonic::Comisd => {
            let d = xmm_index(instr.op0_register());
            let rhs = read_xmm_f64(pe, instr, 1);
            out.push(format!(
                "{{ double _a; memcpy(&_a, c->xmm[{d}], 8); double _b = ({rhs}); rt_ucomisd(c, _a, _b); }}"
            ));
        }
        // Both report exactly what this lifter implements (see rt_cpuid in x64_simd_glue).
        Mnemonic::Pushfq => {
            out.push("{ uint64_t _f = rt_rflags(c); c->rsp -= 8; wr64(c->rsp, _f); }".to_string())
        }
        Mnemonic::Popfq => out.push(
            "{ uint64_t _f = rd64_raw(c->rsp); c->rsp += 8; rt_set_rflags(c, _f); }".to_string(),
        ),
        Mnemonic::Cpuid => out.push("rt_cpuid(c);".to_string()),
        Mnemonic::Xgetbv => out.push("rt_xgetbv(c);".to_string()),
        // Guest threads run on host threads, so a fence orders the host's memory accesses too.
        Mnemonic::Mfence | Mnemonic::Sfence | Mnemonic::Lfence => {
            out.push("__atomic_thread_fence(__ATOMIC_SEQ_CST);".to_string())
        }
        Mnemonic::Pause
        | Mnemonic::Prefetcht0
        | Mnemonic::Prefetcht1
        | Mnemonic::Prefetcht2
        | Mnemonic::Prefetchnta
        | Mnemonic::Prefetchw
        | Mnemonic::Clflush => {}
        Mnemonic::Clc => out.push("c->cf = 0;".to_string()),
        Mnemonic::Stc => out.push("c->cf = 1;".to_string()),
        Mnemonic::Cmc => out.push("c->cf ^= 1;".to_string()),
        Mnemonic::Cwd => {
            out.push(
                "c->rdx = (c->rdx & ~0xFFFFULL) | (((int16_t)(c->rax & 0xFFFF) < 0) ? 0xFFFFULL : 0ULL);"
                    .to_string(),
            );
        }
        // shortcut: the sticky exception flags (bits 5:0) and FZ/DAZ are stored but not
        // produced or honoured; track host FP exceptions if a guest ever depends on them.
        Mnemonic::Stmxcsr => {
            write_op(pe, instr, 0, "rt_mxcsr", out);
        }
        Mnemonic::Ldmxcsr => {
            let val = read_op(pe, instr, 0);
            out.push(format!(
                "{{ uint32_t _m = (uint32_t)({val}); unsigned _rc = (_m >> 13) & 3u; rt_mxcsr = _m; fesetround(_rc == 0 ? FE_TONEAREST : _rc == 1 ? FE_DOWNWARD : _rc == 2 ? FE_UPWARD : FE_TOWARDZERO); }}"
            ));
        }
        Mnemonic::Shld => {
            let bits = op_bit_width(instr, 0);
            let dst = read_op(pe, instr, 0);
            let src = read_op(pe, instr, 1);
            let cnt = read_op(pe, instr, 2);
            out.push(format!(
                "{{ uint64_t _r = rt_shld{bits}(c, {dst}, {src}, {cnt});"
            ));
            write_op(pe, instr, 0, "_r", out);
            out.push("}".to_string());
        }
        Mnemonic::Shrd => {
            let bits = op_bit_width(instr, 0);
            let dst = read_op(pe, instr, 0);
            let src = read_op(pe, instr, 1);
            let cnt = read_op(pe, instr, 2);
            out.push(format!(
                "{{ uint64_t _r = rt_shrd{bits}(c, {dst}, {src}, {cnt});"
            ));
            write_op(pe, instr, 0, "_r", out);
            out.push("}".to_string());
        }
        Mnemonic::Cmpsb => {
            if instr.has_repe_prefix() {
                out.push(
                    "while (c->rcx != 0) { (void)rt_sub8(c, rd8(c->rsi), rd8(c->rdi)); int64_t _d = c->df ? -1 : 1; c->rsi += _d; c->rdi += _d; c->rcx--; if (!c->zf) break; }"
                        .to_string(),
                );
            } else if instr.has_repne_prefix() {
                out.push(
                    "while (c->rcx != 0) { (void)rt_sub8(c, rd8(c->rsi), rd8(c->rdi)); int64_t _d = c->df ? -1 : 1; c->rsi += _d; c->rdi += _d; c->rcx--; if (c->zf) break; }"
                        .to_string(),
                );
            } else {
                out.push(
                    "{ (void)rt_sub8(c, rd8(c->rsi), rd8(c->rdi)); int64_t _d = c->df ? -1 : 1; c->rsi += _d; c->rdi += _d; }"
                        .to_string(),
                );
            }
        }
        Mnemonic::Movd => {
            if is_xmm(instr.op0_register()) {
                let d = xmm_index(instr.op0_register());
                let src = read_op(pe, instr, 1);
                out.push(format!(
                    "{{ uint32_t _w = (uint32_t)({src}); memset(c->xmm[{d}], 0, 16); memcpy(c->xmm[{d}], &_w, 4); }}"
                ));
            } else {
                let s = xmm_index(instr.op1_register());
                out.push(format!("{{ uint32_t _w; memcpy(&_w, c->xmm[{s}], 4);"));
                write_op(pe, instr, 0, "(uint64_t)_w", out);
                out.push("}".to_string());
            }
        }
        Mnemonic::Ucomiss | Mnemonic::Comiss => {
            let d = xmm_index(instr.op0_register());
            let rhs = read_xmm_f32(pe, instr, 1);
            out.push(format!(
                "rt_ucomisd(c, (double)rt_xmm_f32(c->xmm[{d}]), (double)({rhs}));"
            ));
        }
        Mnemonic::Cvtsi2ss => {
            let d = xmm_index(instr.op0_register());
            let bits = op_bit_width(instr, 1);
            let src = read_op(pe, instr, 1);
            let cast = if bits == 32 {
                format!("(float)(int32_t)(uint32_t)({src})")
            } else {
                format!("(float)(int64_t)({src})")
            };
            out.push(format!(
                "{{ float _r = {cast}; memcpy(c->xmm[{d}], &_r, 4); }}"
            ));
        }
        Mnemonic::Cvttss2si | Mnemonic::Cvtss2si => {
            let rhs = format!("(double)({})", read_xmm_f32(pe, instr, 1));
            emit_cvt_to_int(&g, instr, &rhs, m == Mnemonic::Cvttss2si, out);
        }
        Mnemonic::Cvtss2sd => {
            let d = xmm_index(instr.op0_register());
            let rhs = read_xmm_f32(pe, instr, 1);
            out.push(format!(
                "{{ double _r = (double)({rhs}); memcpy(c->xmm[{d}], &_r, 8); }}"
            ));
        }
        Mnemonic::Cvtsd2ss => {
            let d = xmm_index(instr.op0_register());
            let rhs = read_xmm_f64(pe, instr, 1);
            out.push(format!(
                "{{ float _r = (float)({rhs}); memcpy(c->xmm[{d}], &_r, 4); }}"
            ));
        }
        Mnemonic::Pand | Mnemonic::Andps | Mnemonic::Andpd => {
            emit_xmm_bitwise(pe, instr, "&=", out);
        }
        Mnemonic::Por | Mnemonic::Orps | Mnemonic::Orpd => {
            emit_xmm_bitwise(pe, instr, "|=", out);
        }
        Mnemonic::Pandn | Mnemonic::Andnps | Mnemonic::Andnpd => {
            let d = xmm_index(instr.op0_register());
            let rhs = load_xmm_16(pe, instr, 1);
            out.push(format!(
                "{{ uint8_t _b[16]; {rhs} for (int _i = 0; _i < 16; _i++) c->xmm[{d}][_i] = (~c->xmm[{d}][_i]) & _b[_i]; }}"
            ));
        }
        Mnemonic::Pcmpeqb => {
            let d = xmm_index(instr.op0_register());
            let rhs = load_xmm_16(pe, instr, 1);
            out.push(format!(
                "{{ uint8_t _b[16]; {rhs} for (int _i = 0; _i < 16; _i++) c->xmm[{d}][_i] = (c->xmm[{d}][_i] == _b[_i]) ? 0xFF : 0; }}"
            ));
        }
        Mnemonic::Pcmpeqw => {
            let d = xmm_index(instr.op0_register());
            let rhs = load_xmm_16(pe, instr, 1);
            out.push(format!(
                "{{ uint8_t _b[16]; {rhs} rt_xmm_pcmpeqw(c->xmm[{d}], _b); }}"
            ));
        }
        Mnemonic::Pcmpeqd => {
            let d = xmm_index(instr.op0_register());
            let rhs = load_xmm_16(pe, instr, 1);
            out.push(format!(
                "{{ uint8_t _b[16]; {rhs} rt_xmm_pcmpeqd(c->xmm[{d}], _b); }}"
            ));
        }
        Mnemonic::Pcmpgtb => {
            let d = xmm_index(instr.op0_register());
            let rhs = load_xmm_16(pe, instr, 1);
            out.push(format!(
                "{{ uint8_t _b[16]; {rhs} for (int _i = 0; _i < 16; _i++) c->xmm[{d}][_i] = ((int8_t)c->xmm[{d}][_i] > (int8_t)_b[_i]) ? 0xFF : 0; }}"
            ));
        }
        Mnemonic::Pmovmskb => {
            let s = xmm_index(instr.op1_register());
            out.push(format!("{{ uint32_t _m = rt_xmm_pmovmskb(c->xmm[{s}]);"));
            write_op(pe, instr, 0, "(uint64_t)_m", out);
            out.push("}".to_string());
        }
        Mnemonic::Pshufd => {
            let d = xmm_index(instr.op0_register());
            let rhs = load_xmm_16(pe, instr, 1);
            let imm = instr.immediate8();
            out.push(format!(
                "{{ uint8_t _b[16]; {rhs} rt_xmm_pshufd(c->xmm[{d}], _b, 0x{imm:02x}); }}"
            ));
        }
        Mnemonic::Punpcklbw => {
            let d = xmm_index(instr.op0_register());
            let rhs = load_xmm_16(pe, instr, 1);
            out.push(format!(
                "{{ uint8_t _b[16], _r[16]; {rhs} for (int _i = 0; _i < 8; _i++) {{ _r[2*_i] = c->xmm[{d}][_i]; _r[2*_i+1] = _b[_i]; }} memcpy(c->xmm[{d}], _r, 16); }}"
            ));
        }
        Mnemonic::Punpcklwd => {
            let d = xmm_index(instr.op0_register());
            let rhs = load_xmm_16(pe, instr, 1);
            out.push(format!(
                "{{ uint8_t _b[16], _r[16]; {rhs} for (int _i = 0; _i < 4; _i++) {{ memcpy(_r+4*_i, c->xmm[{d}]+2*_i, 2); memcpy(_r+4*_i+2, _b+2*_i, 2); }} memcpy(c->xmm[{d}], _r, 16); }}"
            ));
        }
        Mnemonic::Punpckldq | Mnemonic::Unpcklps => {
            let d = xmm_index(instr.op0_register());
            let rhs = load_xmm_16(pe, instr, 1);
            out.push(format!(
                "{{ uint8_t _b[16], _r[16]; {rhs} memcpy(_r, c->xmm[{d}], 4); memcpy(_r+4, _b, 4); memcpy(_r+8, c->xmm[{d}]+4, 4); memcpy(_r+12, _b+4, 4); memcpy(c->xmm[{d}], _r, 16); }}"
            ));
        }
        Mnemonic::Punpcklqdq | Mnemonic::Unpcklpd | Mnemonic::Movlhps => {
            let d = xmm_index(instr.op0_register());
            let rhs = load_xmm_16(pe, instr, 1);
            out.push(format!(
                "{{ uint8_t _b[16]; {rhs} memcpy(c->xmm[{d}]+8, _b, 8); }}"
            ));
        }
        Mnemonic::Movhlps => {
            let d = xmm_index(instr.op0_register());
            let s = xmm_index(instr.op1_register());
            out.push(format!("memcpy(c->xmm[{d}], c->xmm[{s}]+8, 8);"));
        }
        Mnemonic::Pslldq => {
            let d = xmm_index(instr.op0_register());
            let cnt = (instr.immediate8() as usize).min(16);
            out.push(format!(
                "{{ uint8_t _r[16] = {{0}}; if ({cnt} < 16) memcpy(_r + {cnt}, c->xmm[{d}], 16 - {cnt}); memcpy(c->xmm[{d}], _r, 16); }}"
            ));
        }
        Mnemonic::Psrldq => {
            let d = xmm_index(instr.op0_register());
            let cnt = (instr.immediate8() as usize).min(16);
            out.push(format!(
                "{{ uint8_t _r[16] = {{0}}; if ({cnt} < 16) memcpy(_r, c->xmm[{d}] + {cnt}, 16 - {cnt}); memcpy(c->xmm[{d}], _r, 16); }}"
            ));
        }
        Mnemonic::Pminub => {
            let d = xmm_index(instr.op0_register());
            let rhs = load_xmm_16(pe, instr, 1);
            out.push(format!(
                "{{ uint8_t _b[16]; {rhs} for (int _i = 0; _i < 16; _i++) if (_b[_i] < c->xmm[{d}][_i]) c->xmm[{d}][_i] = _b[_i]; }}"
            ));
        }
        Mnemonic::Pmaxub => {
            let d = xmm_index(instr.op0_register());
            let rhs = load_xmm_16(pe, instr, 1);
            out.push(format!(
                "{{ uint8_t _b[16]; {rhs} for (int _i = 0; _i < 16; _i++) if (_b[_i] > c->xmm[{d}][_i]) c->xmm[{d}][_i] = _b[_i]; }}"
            ));
        }
        Mnemonic::Paddb | Mnemonic::Psubb => {
            let d = xmm_index(instr.op0_register());
            let rhs = load_xmm_16(pe, instr, 1);
            let op = if m == Mnemonic::Paddb { "+=" } else { "-=" };
            out.push(format!(
                "{{ uint8_t _b[16]; {rhs} for (int _i = 0; _i < 16; _i++) c->xmm[{d}][_i] {op} _b[_i]; }}"
            ));
        }
        Mnemonic::Paddd | Mnemonic::Psubd => {
            let d = xmm_index(instr.op0_register());
            let rhs = load_xmm_16(pe, instr, 1);
            let op = if m == Mnemonic::Paddd { "+" } else { "-" };
            out.push(format!(
                "{{ uint8_t _b[16]; {rhs} uint32_t _x[4], _y[4]; memcpy(_x, c->xmm[{d}], 16); memcpy(_y, _b, 16); for (int _i = 0; _i < 4; _i++) _x[_i] = _x[_i] {op} _y[_i]; memcpy(c->xmm[{d}], _x, 16); }}"
            ));
        }
        Mnemonic::Paddq | Mnemonic::Psubq => {
            let d = xmm_index(instr.op0_register());
            let rhs = load_xmm_16(pe, instr, 1);
            let op = if m == Mnemonic::Paddq { "+" } else { "-" };
            out.push(format!(
                "{{ uint8_t _b[16]; {rhs} uint64_t _x[2], _y[2]; memcpy(_x, c->xmm[{d}], 16); memcpy(_y, _b, 16); for (int _i = 0; _i < 2; _i++) _x[_i] = _x[_i] {op} _y[_i]; memcpy(c->xmm[{d}], _x, 16); }}"
            ));
        }
        Mnemonic::Movnti => {
            let src = read_op(pe, instr, 1);
            write_op(pe, instr, 0, &src, out);
        }
        Mnemonic::Movhpd | Mnemonic::Movhps => {
            if is_xmm(instr.op0_register()) {
                let d = xmm_index(instr.op0_register());
                let addr = mem_addr_expr(pe, instr);
                out.push(format!(
                    "memcpy(c->xmm[{d}] + 8, (const void*)(uintptr_t)({addr}), 8);"
                ));
            } else {
                let s = xmm_index(instr.op1_register());
                let addr = mem_addr_expr(pe, instr);
                out.push(format!(
                    "memcpy((void*)(uintptr_t)({addr}), c->xmm[{s}] + 8, 8);"
                ));
            }
        }
        Mnemonic::Movlpd | Mnemonic::Movlps => {
            if is_xmm(instr.op0_register()) {
                let d = xmm_index(instr.op0_register());
                let addr = mem_addr_expr(pe, instr);
                out.push(format!(
                    "memcpy(c->xmm[{d}], (const void*)(uintptr_t)({addr}), 8);"
                ));
            } else {
                let s = xmm_index(instr.op1_register());
                let addr = mem_addr_expr(pe, instr);
                out.push(format!(
                    "memcpy((void*)(uintptr_t)({addr}), c->xmm[{s}], 8);"
                ));
            }
        }
        Mnemonic::Pshuflw => {
            let d = xmm_index(instr.op0_register());
            let rhs = load_xmm_16(pe, instr, 1);
            let imm = instr.immediate8();
            out.push(format!(
                "{{ uint8_t _b[16]; {rhs} rt_xmm_pshuflw(c->xmm[{d}], _b, 0x{imm:02x}); }}"
            ));
        }
        Mnemonic::Pshufhw => {
            let d = xmm_index(instr.op0_register());
            let rhs = load_xmm_16(pe, instr, 1);
            let imm = instr.immediate8();
            out.push(format!(
                "{{ uint8_t _b[16]; {rhs} rt_xmm_pshufhw(c->xmm[{d}], _b, 0x{imm:02x}); }}"
            ));
        }
        Mnemonic::Packuswb => {
            let d = xmm_index(instr.op0_register());
            let rhs = load_xmm_16(pe, instr, 1);
            out.push(format!(
                "{{ uint8_t _b[16]; {rhs} rt_xmm_packuswb(c->xmm[{d}], _b); }}"
            ));
        }
        Mnemonic::Cvtps2pd => {
            let d = xmm_index(instr.op0_register());
            let rhs = if instr.op1_kind() == OpKind::Register {
                let s = xmm_index(instr.op1_register());
                format!("memcpy(_f, c->xmm[{s}], 8);")
            } else {
                let addr = mem_addr_expr(pe, instr);
                format!("memcpy(_f, (const void*)(uintptr_t)({addr}), 8);")
            };
            out.push(format!(
                "{{ float _f[2]; {rhs} double _r[2] = {{ (double)_f[0], (double)_f[1] }}; memcpy(c->xmm[{d}], _r, 16); }}"
            ));
        }
        Mnemonic::Cvtpd2ps => {
            let d = xmm_index(instr.op0_register());
            let rhs = load_xmm_16(pe, instr, 1);
            out.push(format!(
                "{{ uint8_t _b[16]; {rhs} double _a[2]; memcpy(_a, _b, 16); float _r[4] = {{ (float)_a[0], (float)_a[1], 0.0f, 0.0f }}; memcpy(c->xmm[{d}], _r, 16); }}"
            ));
        }
        Mnemonic::Cvtdq2pd => {
            let d = xmm_index(instr.op0_register());
            let rhs = if instr.op1_kind() == OpKind::Register {
                let s = xmm_index(instr.op1_register());
                format!("memcpy(_i, c->xmm[{s}], 8);")
            } else {
                let addr = mem_addr_expr(pe, instr);
                format!("memcpy(_i, (const void*)(uintptr_t)({addr}), 8);")
            };
            out.push(format!(
                "{{ int32_t _i[2]; {rhs} double _r[2] = {{ (double)_i[0], (double)_i[1] }}; memcpy(c->xmm[{d}], _r, 16); }}"
            ));
        }
        Mnemonic::Cvtdq2ps => {
            let d = xmm_index(instr.op0_register());
            let rhs = load_xmm_16(pe, instr, 1);
            out.push(format!(
                "{{ uint8_t _b[16]; {rhs} int32_t _i[4]; memcpy(_i, _b, 16); float _r[4] = {{ (float)_i[0], (float)_i[1], (float)_i[2], (float)_i[3] }}; memcpy(c->xmm[{d}], _r, 16); }}"
            ));
        }
        Mnemonic::Pinsrw => {
            let d = xmm_index(instr.op0_register());
            let src = read_op(pe, instr, 1);
            let lane = (instr.immediate8() & 7) as usize * 2;
            out.push(format!(
                "{{ uint16_t _w = (uint16_t)({src}); memcpy(c->xmm[{d}] + {lane}, &_w, 2); }}"
            ));
        }
        Mnemonic::Pextrw => {
            let s = xmm_index(instr.op1_register());
            let lane = (instr.immediate8() & 7) as usize * 2;
            out.push(format!(
                "{{ uint16_t _w; memcpy(&_w, c->xmm[{s}] + {lane}, 2);"
            ));
            write_op(pe, instr, 0, "(uint64_t)_w", out);
            out.push("}".to_string());
        }
        Mnemonic::Pmaxsd | Mnemonic::Pminsd => {
            let d = xmm_index(instr.op0_register());
            let rhs = load_xmm_16(pe, instr, 1);
            let cmp = if m == Mnemonic::Pmaxsd { ">" } else { "<" };
            out.push(format!(
                "{{ uint8_t _b[16]; {rhs} int32_t _x[4], _y[4]; memcpy(_x, c->xmm[{d}], 16); memcpy(_y, _b, 16); for (int _i = 0; _i < 4; _i++) if (_y[_i] {cmp} _x[_i]) _x[_i] = _y[_i]; memcpy(c->xmm[{d}], _x, 16); }}"
            ));
        }
        Mnemonic::Paddw | Mnemonic::Psubw => {
            let d = xmm_index(instr.op0_register());
            let rhs = load_xmm_16(pe, instr, 1);
            let op = if m == Mnemonic::Paddw { "+" } else { "-" };
            out.push(format!(
                "{{ uint8_t _b[16]; {rhs} uint16_t _x[8], _y[8]; memcpy(_x, c->xmm[{d}], 16); memcpy(_y, _b, 16); for (int _i = 0; _i < 8; _i++) _x[_i] = (uint16_t)(_x[_i] {op} _y[_i]); memcpy(c->xmm[{d}], _x, 16); }}"
            ));
        }
        Mnemonic::Psllq | Mnemonic::Psrlq => {
            let d = xmm_index(instr.op0_register());
            let cnt = read_sse_shift_count(pe, instr);
            let op = if m == Mnemonic::Psllq { "<<" } else { ">>" };
            out.push(format!(
                "{{ uint64_t _sh = ({cnt}); uint64_t _x[2]; memcpy(_x, c->xmm[{d}], 16); for (int _i = 0; _i < 2; _i++) _x[_i] = (_sh >= 64) ? 0ULL : (_x[_i] {op} _sh); memcpy(c->xmm[{d}], _x, 16); }}"
            ));
        }
        Mnemonic::Pslld | Mnemonic::Psrld => {
            let d = xmm_index(instr.op0_register());
            let cnt = read_sse_shift_count(pe, instr);
            let op = if m == Mnemonic::Pslld { "<<" } else { ">>" };
            out.push(format!(
                "{{ uint64_t _sh = ({cnt}); uint32_t _x[4]; memcpy(_x, c->xmm[{d}], 16); for (int _i = 0; _i < 4; _i++) _x[_i] = (_sh >= 32) ? 0u : (_x[_i] {op} _sh); memcpy(c->xmm[{d}], _x, 16); }}"
            ));
        }
        Mnemonic::Psrad => {
            let d = xmm_index(instr.op0_register());
            let cnt = read_sse_shift_count(pe, instr);
            out.push(format!(
                "{{ uint64_t _sh = ({cnt}); int32_t _x[4]; memcpy(_x, c->xmm[{d}], 16); for (int _i = 0; _i < 4; _i++) _x[_i] = (_sh >= 32) ? (_x[_i] < 0 ? -1 : 0) : (_x[_i] >> _sh); memcpy(c->xmm[{d}], _x, 16); }}"
            ));
        }
        Mnemonic::Shufpd => {
            let d = xmm_index(instr.op0_register());
            let rhs = load_xmm_16(pe, instr, 1);
            let imm = instr.immediate8();
            let lo_off = ((imm & 1) as usize) * 8;
            let hi_off = (((imm >> 1) & 1) as usize) * 8;
            out.push(format!(
                "{{ uint8_t _b[16], _r[16]; {rhs} memcpy(_r, c->xmm[{d}] + {lo_off}, 8); memcpy(_r + 8, _b + {hi_off}, 8); memcpy(c->xmm[{d}], _r, 16); }}"
            ));
        }
        Mnemonic::Punpckhbw => {
            let d = xmm_index(instr.op0_register());
            let rhs = load_xmm_16(pe, instr, 1);
            out.push(format!(
                "{{ uint8_t _b[16], _r[16]; {rhs} for (int _i = 0; _i < 8; _i++) {{ _r[2*_i] = c->xmm[{d}][8+_i]; _r[2*_i+1] = _b[8+_i]; }} memcpy(c->xmm[{d}], _r, 16); }}"
            ));
        }
        Mnemonic::Punpckhwd => {
            let d = xmm_index(instr.op0_register());
            let rhs = load_xmm_16(pe, instr, 1);
            out.push(format!(
                "{{ uint8_t _b[16], _r[16]; {rhs} for (int _i = 0; _i < 4; _i++) {{ memcpy(_r+4*_i, c->xmm[{d}]+8+2*_i, 2); memcpy(_r+4*_i+2, _b+8+2*_i, 2); }} memcpy(c->xmm[{d}], _r, 16); }}"
            ));
        }
        Mnemonic::Punpckhdq | Mnemonic::Unpckhps => {
            let d = xmm_index(instr.op0_register());
            let rhs = load_xmm_16(pe, instr, 1);
            out.push(format!(
                "{{ uint8_t _b[16], _r[16]; {rhs} memcpy(_r, c->xmm[{d}]+8, 4); memcpy(_r+4, _b+8, 4); memcpy(_r+8, c->xmm[{d}]+12, 4); memcpy(_r+12, _b+12, 4); memcpy(c->xmm[{d}], _r, 16); }}"
            ));
        }
        Mnemonic::Punpckhqdq | Mnemonic::Unpckhpd => {
            let d = xmm_index(instr.op0_register());
            let rhs = load_xmm_16(pe, instr, 1);
            out.push(format!(
                "{{ uint8_t _b[16], _r[16]; {rhs} memcpy(_r, c->xmm[{d}]+8, 8); memcpy(_r+8, _b+8, 8); memcpy(c->xmm[{d}], _r, 16); }}"
            ));
        }
        Mnemonic::Cvttpd2dq => {
            let d = xmm_index(instr.op0_register());
            let rhs = load_xmm_16(pe, instr, 1);
            let lane = |i: usize| {
                format!(
                    "((_a[{i}] > -2147483649.0 && _a[{i}] < 2147483648.0) ? (int32_t)_a[{i}] : INT32_MIN)"
                )
            };
            out.push(format!(
                "{{ uint8_t _b[16]; {rhs} double _a[2]; memcpy(_a, _b, 16); int32_t _r[4] = {{ {}, {}, 0, 0 }}; memcpy(c->xmm[{d}], _r, 16); }}",
                lane(0),
                lane(1)
            ));
        }
        Mnemonic::Roundsd | Mnemonic::Roundss => {
            let d = xmm_index(instr.op0_register());
            let imm = instr.immediate8();
            // imm8 bit 2 selects MXCSR.RC, otherwise bits 1:0 give the rounding mode.
            let rc = (imm & 4 == 0).then_some(imm & 3);
            if m == Mnemonic::Roundsd {
                let rhs = read_xmm_f64(pe, instr, 1);
                let r = rounding_expr("_x", rc);
                out.push(format!(
                    "{{ double _x = ({rhs}); double _r = {r}; memcpy(c->xmm[{d}], &_r, 8); }}"
                ));
            } else {
                let rhs = read_xmm_f32(pe, instr, 1);
                let r = rounding_expr("_x", rc);
                out.push(format!(
                    "{{ double _x = (double)({rhs}); float _r = (float){r}; memcpy(c->xmm[{d}], &_r, 4); }}"
                ));
            }
        }
        Mnemonic::Cmpsd | Mnemonic::Cmpss if !is_string_op(instr) => {
            let d = xmm_index(instr.op0_register());
            let pred = match instr.immediate8() & 7 {
                0 => "_a == _b",
                1 => "_a < _b",
                2 => "_a <= _b",
                3 => "__builtin_isunordered(_a, _b)",
                4 => "!(_a == _b)",
                5 => "!(_a < _b)",
                6 => "!(_a <= _b)",
                _ => "!__builtin_isunordered(_a, _b)",
            };
            if m == Mnemonic::Cmpsd {
                let rhs = read_xmm_f64(pe, instr, 1);
                out.push(format!(
                    "{{ double _a = rt_xmm_f64(c->xmm[{d}]), _b = ({rhs}); uint64_t _m = ({pred}) ? ~0ULL : 0ULL; memcpy(c->xmm[{d}], &_m, 8); }}"
                ));
            } else {
                let rhs = read_xmm_f32(pe, instr, 1);
                out.push(format!(
                    "{{ float _a = rt_xmm_f32(c->xmm[{d}]), _b = ({rhs}); uint32_t _m = ({pred}) ? ~0u : 0u; memcpy(c->xmm[{d}], &_m, 4); }}"
                ));
            }
        }
        Mnemonic::Pmovsxdq => {
            let d = xmm_index(instr.op0_register());
            let src = if instr.op1_kind() == OpKind::Register {
                let s = xmm_index(instr.op1_register());
                format!("memcpy(_s, c->xmm[{s}], 8);")
            } else {
                let addr = mem_addr_expr(pe, instr);
                format!("memcpy(_s, (const void*)(uintptr_t)({addr}), 8);")
            };
            out.push(format!(
                "{{ int32_t _s[2]; {src} int64_t _r[2] = {{ _s[0], _s[1] }}; memcpy(c->xmm[{d}], _r, 16); }}"
            ));
        }
        Mnemonic::Pinsrb => {
            let d = xmm_index(instr.op0_register());
            let src = read_op(pe, instr, 1);
            let lane = instr.immediate8() & 15;
            out.push(format!("c->xmm[{d}][{lane}] = (uint8_t)({src});"));
        }

        Mnemonic::Int => {
            let conts = local_continuations(rva, next_rva, fn_insns);
            match instr.immediate8() {
                // __fastfail: Windows ends the process at once with STATUS_STACK_BUFFER_OVERRUN
                // and calls no exception handler, so neither does this.
                0x29 => out.push(format!("rt_eh_fast_fail(c, _mod_base + 0x{rva:x}ULL);")),
                0x03 => out.push(eh::fault_stmt(
                    rva,
                    &conts,
                    "0x80000003u /* EXCEPTION_BREAKPOINT */",
                    1,
                    ("0", "0"),
                    resumable,
                )),
                // __int2c: Rip already points past the instruction, as on Windows.
                0x2c => out.push(eh::fault_stmt(
                    next_rva,
                    &conts[1..],
                    "0xC0000420u /* STATUS_ASSERTION_FAILURE */",
                    0,
                    ("0", "0"),
                    resumable,
                )),
                // Any other vector is a general-protection fault in user mode.
                _ => out.push(eh::fault_stmt(
                    rva,
                    &conts,
                    "0xC0000005u /* EXCEPTION_ACCESS_VIOLATION */",
                    2,
                    ("0", "~0ULL"),
                    resumable,
                )),
            }
        }
        Mnemonic::Rdtsc => {
            out.push("{ uint64_t _t = rt_monotonic_ns(); c->rax = _t & 0xFFFFFFFFULL; c->rdx = _t >> 32; }".to_string());
        }

        _ => {
            // Emit a runtime trap with the exact RVA and instruction text so any
            // unreachable exotic opcode in cold CRT startup code doesn't block lifting,
            // while executing it fails loudly with the exact instruction to implement next.
            out.push(unimplemented_trap(rva, instr));
        }
    }

    Ok(())
}

/// The runtime trap for an instruction the lifter does not translate. `inspect` counts these
/// by the message prefix.
fn unimplemented_trap(rva: u32, instr: &Instruction) -> String {
    format!("rt_trap(\"unimplemented x64 instruction at RVA 0x{rva:x}: {instr}\");")
}

/// Memory operands the scalar paths can read and write: the glue has rd/wr helpers for 8, 16,
/// 32 and 64 bits only. Wider operands (far pointers, tbytes, vectors) belong to the paths that
/// know their layout.
fn scalar_mem_bits(bits: u32) -> bool {
    matches!(bits, 8 | 16 | 32 | 64)
}

fn mem_operand_trap(pe: &PeFile, instr: &Instruction) -> String {
    let rva = va_to_rva(pe, instr.ip()).unwrap_or(0);
    unimplemented_trap(rva, instr)
}

/// cvt(t)sd2si / cvt(t)ss2si. `src` is a double expression. Out-of-range and NaN inputs give
/// the x86 "integer indefinite" value instead of a C cast (which is undefined behaviour).
fn emit_cvt_to_int(
    g: &dyn Guest,
    instr: &Instruction,
    src: &str,
    truncate: bool,
    out: &mut Vec<String>,
) {
    let (lo, hi, indefinite) = if g.op_bit_width(instr, 0) == 32 {
        ("-2147483648.0", "2147483648.0", "0x80000000ULL")
    } else {
        (
            "-9223372036854775808.0",
            "9223372036854775808.0",
            "0x8000000000000000ULL",
        )
    };
    let rounded = rounding_expr("_x", if truncate { Some(3) } else { None });
    out.push(format!(
        "{{ double _x = ({src}); double _t = {rounded}; uint64_t _r = (_t >= {lo} && _t < {hi}) ? (uint64_t)(int64_t)_t : {indefinite};"
    ));
    g.write_op(instr, 0, "_r", out);
    out.push("}".to_string());
}

/// Rounds the double `x` to an integral value. `rc` is the SSE rounding-control field
/// (0 nearest-even, 1 down, 2 up, 3 toward zero); `None` reads it from the guest MXCSR.
fn rounding_expr(x: &str, rc: Option<u8>) -> String {
    match rc {
        Some(0) => format!("__builtin_roundeven({x})"),
        Some(1) => format!("__builtin_floor({x})"),
        Some(2) => format!("__builtin_ceil({x})"),
        Some(_) => format!("__builtin_trunc({x})"),
        None => format!(
            "(((rt_mxcsr >> 13) & 3u) == 0 ? __builtin_roundeven({x}) : ((rt_mxcsr >> 13) & 3u) == 1 ? __builtin_floor({x}) : ((rt_mxcsr >> 13) & 3u) == 2 ? __builtin_ceil({x}) : __builtin_trunc({x}))"
        ),
    }
}

/// bt/bts/btr/btc with a memory operand. A register bit offset is signed and addresses a bit
/// string starting at the operand (it is not masked to the operand width); an immediate offset
/// is masked. With LOCK, bts/btr/btc are atomic read-modify-writes.
fn emit_bit_test_mem(pe: &PeFile, instr: &Instruction, out: &mut Vec<String>) {
    let m = instr.mnemonic();
    let bits = op_bit_width(instr, 0);
    let mask = bits - 1;
    let base = mem_addr_expr(pe, instr);
    let idx = read_op(pe, instr, 1);
    if instr.op1_kind() == OpKind::Register {
        let shift = bits.trailing_zeros();
        let bytes = bits / 8;
        let off = sign_extend_expr(&idx, bits);
        out.push(format!(
            "{{ int64_t _off = (int64_t)({off}); uint64_t _ea = {base} + (uint64_t)((_off >> {shift}) * {bytes}); unsigned _b = (unsigned)(_off & {mask});"
        ));
    } else {
        out.push(format!(
            "{{ uint64_t _ea = {base}; unsigned _b = (unsigned)(({idx}) & {mask}ULL);"
        ));
    }
    // Each RMW form is `_v <op> <operand>`, which maps directly onto an __atomic_fetch_* call.
    let (op, atomic_fn, operand) = match m {
        Mnemonic::Bts => ("|", "__atomic_fetch_or", "_bit"),
        Mnemonic::Btr => ("&", "__atomic_fetch_and", "~_bit"),
        _ => ("^", "__atomic_fetch_xor", "_bit"),
    };
    if instr.has_lock_prefix() && m != Mnemonic::Bt {
        // Only the byte holding the bit is updated atomically: a word-sized atomic on an
        // unaligned address can fault on arm64 when it crosses a 16-byte boundary.
        out.push(format!(
            "uint8_t _bit = (uint8_t)(1u << (_b & 7)); uint8_t _v = {atomic_fn}((uint8_t*)(uintptr_t)(_ea + (_b >> 3)), (uint8_t)({operand}), __ATOMIC_SEQ_CST);"
        ));
        out.push("c->cf = (uint8_t)((_v >> (_b & 7)) & 1u); }".to_string());
        return;
    }
    out.push(format!("uint{bits}_t _bit = (uint{bits}_t)(1ULL << _b);"));
    if m == Mnemonic::Bt {
        out.push(format!("uint{bits}_t _v = rd{bits}(_ea);"));
    } else {
        out.push(format!(
            "uint{bits}_t _v = rd{bits}(_ea); wr{bits}(_ea, (uint{bits}_t)(_v {op} {operand}));"
        ));
    }
    out.push("c->cf = (uint8_t)((_v >> _b) & 1u); }".to_string());
}

fn emit_cond_branch(
    ctx: &FnCtx,
    target_rva: u32,
    cond: &str,
    fn_insns: &BTreeMap<u32, Instruction>,
    out: &mut Vec<String>,
) {
    if fn_insns.contains_key(&target_rva) {
        out.push(format!("if ({cond}) goto L_{target_rva:x};"));
    } else if ctx.known_funcs.contains(&target_rva) {
        let combined = ctx.rva_offset.saturating_add(target_rva);
        let tail = tail_call_stmt(combined, ctx.resumable);
        out.push(format!("if ({cond}) {{ {tail} }}"));
    } else {
        out.push(format!(
            "if ({cond}) rt_trap(\"unresolved conditional branch target 0x{target_rva:x}\");"
        ));
    }
}

fn is_string_op(instr: &Instruction) -> bool {
    // Distinguish SSE2 movsd (xmm) from string movsd (implicit MemorySegDI / MemorySegSI operands).
    instr.op_count() == 0
        || matches!(
            instr.op0_kind(),
            OpKind::MemorySegDI
                | OpKind::MemorySegSI
                | OpKind::MemoryESDI
                | OpKind::MemoryESEDI
                | OpKind::MemoryESRDI
                | OpKind::MemorySegRDI
                | OpKind::MemorySegRSI
                | OpKind::MemorySegEDI
                | OpKind::MemorySegESI
        )
        || matches!(
            instr.op1_kind(),
            OpKind::MemorySegDI
                | OpKind::MemorySegSI
                | OpKind::MemoryESDI
                | OpKind::MemoryESEDI
                | OpKind::MemoryESRDI
                | OpKind::MemorySegRDI
                | OpKind::MemorySegRSI
                | OpKind::MemorySegEDI
                | OpKind::MemorySegESI
        )
}

fn is_cmov(m: Mnemonic) -> bool {
    matches!(
        m,
        Mnemonic::Cmova
            | Mnemonic::Cmovae
            | Mnemonic::Cmovb
            | Mnemonic::Cmovbe
            | Mnemonic::Cmove
            | Mnemonic::Cmovg
            | Mnemonic::Cmovge
            | Mnemonic::Cmovl
            | Mnemonic::Cmovle
            | Mnemonic::Cmovne
            | Mnemonic::Cmovno
            | Mnemonic::Cmovnp
            | Mnemonic::Cmovns
            | Mnemonic::Cmovo
            | Mnemonic::Cmovp
            | Mnemonic::Cmovs
    )
}

fn is_setcc(m: Mnemonic) -> bool {
    matches!(
        m,
        Mnemonic::Seta
            | Mnemonic::Setae
            | Mnemonic::Setb
            | Mnemonic::Setbe
            | Mnemonic::Sete
            | Mnemonic::Setg
            | Mnemonic::Setge
            | Mnemonic::Setl
            | Mnemonic::Setle
            | Mnemonic::Setne
            | Mnemonic::Setno
            | Mnemonic::Setnp
            | Mnemonic::Setns
            | Mnemonic::Seto
            | Mnemonic::Setp
            | Mnemonic::Sets
    )
}

fn is_xmm(reg: Register) -> bool {
    reg.is_xmm()
}

fn xmm_index(reg: Register) -> usize {
    reg.number()
}

/// A jump through a register or memory: to a local switch target, or else through the
/// runtime. In a resumable module the runtime calls a function that starts there, or returns
/// the address, which a C frame further up continues at.
fn emit_indirect_jmp(
    target: &str,
    local_switch_targets: &BTreeSet<u32>,
    fn_insns: &BTreeMap<u32, Instruction>,
    resumable: bool,
    out: &mut Vec<String>,
) {
    let valid_locals: Vec<u32> = local_switch_targets
        .iter()
        .copied()
        .filter(|r| fn_insns.contains_key(r))
        .collect();
    let jump = |t: &str| {
        if resumable {
            format!("return rt_resumable_jump(c, {t});")
        } else {
            format!("rt_tail_indirect(c, {t}); return;")
        }
    };
    if valid_locals.is_empty() {
        out.push(jump(target));
        return;
    }
    out.push(format!("{{ uint64_t _jt = {target};"));
    out.push("if (_jt >= _mod_base && _jt < g_image_base + g_pe_image_size) {".to_string());
    out.push("switch (_jt - _mod_base) {".to_string());
    for r in valid_locals {
        out.push(format!("case 0x{r:x}ULL: goto L_{r:x};"));
    }
    out.push("default: break; } }".to_string());
    out.push(format!("{} }}", jump("_jt")));
}

fn read_sse_shift_count(pe: &PeFile, instr: &Instruction) -> String {
    match instr.op1_kind() {
        OpKind::Register => {
            let s = xmm_index(instr.op1_register());
            format!("rd64((uint64_t)(uintptr_t)c->xmm[{s}])")
        }
        OpKind::Memory => {
            let addr = mem_addr_expr(pe, instr);
            format!("rd64({addr})")
        }
        _ => read_op(pe, instr, 1),
    }
}

fn read_xmm_f32(pe: &PeFile, instr: &Instruction, op: u32) -> String {
    if instr.op_kind(op) == OpKind::Register {
        let s = xmm_index(instr.op_register(op));
        format!("rt_xmm_f32(c->xmm[{s}])")
    } else {
        let addr = mem_addr_expr(pe, instr);
        format!("rt_rd_f32({addr})")
    }
}

fn load_xmm_16(pe: &PeFile, instr: &Instruction, op: u32) -> String {
    if instr.op_kind(op) == OpKind::Register {
        let s = xmm_index(instr.op_register(op));
        format!("memcpy(_b, c->xmm[{s}], 16);")
    } else {
        let addr = mem_addr_expr(pe, instr);
        format!("memcpy(_b, (const void*)(uintptr_t)({addr}), 16);")
    }
}

fn emit_xmm_bitwise(pe: &PeFile, instr: &Instruction, op: &str, out: &mut Vec<String>) {
    let d = xmm_index(instr.op0_register());
    let rhs = load_xmm_16(pe, instr, 1);
    out.push(format!(
        "{{ uint8_t _b[16]; {rhs} for (int _i = 0; _i < 16; _i++) c->xmm[{d}][_i] {op} _b[_i]; }}"
    ));
}

fn read_xmm_f64(pe: &PeFile, instr: &Instruction, op: u32) -> String {
    if instr.op_kind(op) == OpKind::Register {
        let s = xmm_index(instr.op_register(op));
        format!("rt_xmm_f64(c->xmm[{s}])")
    } else {
        let addr = mem_addr_expr(pe, instr);
        format!("rt_rd_f64({addr})")
    }
}

fn cond_expr(cc: ConditionCode) -> &'static str {
    match cc {
        ConditionCode::o => "c->of",
        ConditionCode::no => "!c->of",
        ConditionCode::b => "c->cf",
        ConditionCode::ae => "!c->cf",
        ConditionCode::e => "c->zf",
        ConditionCode::ne => "!c->zf",
        ConditionCode::be => "(c->cf || c->zf)",
        ConditionCode::a => "(!c->cf && !c->zf)",
        ConditionCode::s => "c->sf",
        ConditionCode::ns => "!c->sf",
        ConditionCode::p => "c->pf",
        ConditionCode::np => "!c->pf",
        ConditionCode::l => "(c->sf != c->of)",
        ConditionCode::ge => "(c->sf == c->of)",
        ConditionCode::le => "(c->zf || (c->sf != c->of))",
        ConditionCode::g => "(!c->zf && (c->sf == c->of))",
        _ => "0",
    }
}

fn emit_binop_flags(pe: &PeFile, instr: &Instruction, kind: &str, out: &mut Vec<String>) {
    let bits = op_bit_width(instr, 0);
    let a = read_op(pe, instr, 0);
    let b = read_op(pe, instr, 1);
    out.push(format!("{{ uint64_t _r = rt_{kind}{bits}(c, {a}, {b});"));
    write_op(pe, instr, 0, "_r", out);
    out.push("}".to_string());
}

fn emit_adc_sbb(pe: &PeFile, instr: &Instruction, is_add: bool, out: &mut Vec<String>) {
    let bits = op_bit_width(instr, 0);
    let a = read_op(pe, instr, 0);
    let b = read_op(pe, instr, 1);
    let helper = if is_add { "rt_adc" } else { "rt_sbb" };
    out.push(format!("{{ uint64_t _r = {helper}{bits}(c, {a}, {b});"));
    write_op(pe, instr, 0, "_r", out);
    out.push("}".to_string());
}

fn emit_logic_op(
    pe: &PeFile,
    instr: &Instruction,
    op: &str,
    write_back: bool,
    out: &mut Vec<String>,
) {
    let bits = op_bit_width(instr, 0);
    let a = read_op(pe, instr, 0);
    let b = read_op(pe, instr, 1);
    out.push(format!(
        "{{ uint64_t _r = rt_logic{bits}(c, ({a}) {op} ({b}));"
    ));
    if write_back {
        write_op(pe, instr, 0, "_r", out);
    }
    out.push("}".to_string());
}

fn emit_shift(pe: &PeFile, instr: &Instruction, kind: &str, out: &mut Vec<String>) {
    let bits = op_bit_width(instr, 0);
    let a = read_op(pe, instr, 0);
    let cnt = read_op(pe, instr, 1);
    out.push(format!("{{ uint64_t _r = rt_{kind}{bits}(c, {a}, {cnt});"));
    write_op(pe, instr, 0, "_r", out);
    out.push("}".to_string());
}

fn emit_imul(pe: &PeFile, instr: &Instruction, out: &mut Vec<String>) {
    let bits = op_bit_width(instr, 0);
    match instr.op_count() {
        1 => {
            let src = read_op(pe, instr, 0);
            match bits {
                64 => out.push(format!(
                    "{{ __int128 _p = (__int128)(int64_t)c->rax * (__int128)(int64_t)({src}); c->rax = (uint64_t)_p; c->rdx = (uint64_t)(_p >> 64); c->cf = c->of = (_p != (__int128)(int64_t)c->rax); }}"
                )),
                32 => out.push(format!(
                    "{{ int64_t _p = (int64_t)(int32_t)c->rax * (int64_t)(int32_t)({src}); c->rax = (uint32_t)_p; c->rdx = (uint32_t)((uint64_t)_p >> 32); c->cf = c->of = (_p != (int64_t)(int32_t)c->rax); }}"
                )),
                16 => out.push(format!(
                    "{{ int32_t _p = (int32_t)(int16_t)c->rax * (int32_t)(int16_t)({src}); c->rax = (c->rax & ~0xFFFFULL) | (uint16_t)_p; c->rdx = (c->rdx & ~0xFFFFULL) | (uint16_t)((uint32_t)_p >> 16); c->cf = c->of = (_p != (int32_t)(int16_t)_p); }}"
                )),
                // imul r/m8: AX = AL * src8; rdx is not touched.
                _ => out.push(format!(
                    "{{ int16_t _p = (int16_t)((int8_t)c->rax * (int8_t)({src})); c->rax = (c->rax & ~0xFFFFULL) | (uint16_t)_p; c->cf = c->of = (_p != (int16_t)(int8_t)_p); }}"
                )),
            }
        }
        2 | 3 => {
            let (a_op, b_op) = if instr.op_count() == 2 {
                (0, 1)
            } else {
                (1, 2)
            };
            let a = sign_extend_expr(&read_op(pe, instr, a_op), bits);
            let b = sign_extend_expr(&read_op(pe, instr, b_op), bits);
            match bits {
                64 => {
                    out.push(format!(
                        "{{ __int128 _p = (__int128)(int64_t)({a}) * (__int128)(int64_t)({b}); int64_t _t = (int64_t)_p; c->cf = c->of = (_p != (__int128)_t);"
                    ));
                    write_op(pe, instr, 0, "(uint64_t)_t", out);
                    out.push("}".to_string());
                }
                32 => {
                    out.push(format!(
                        "{{ int64_t _p = (int64_t)({a}) * (int64_t)({b}); int32_t _t = (int32_t)_p; c->cf = c->of = (_p != (int64_t)_t);"
                    ));
                    write_op(pe, instr, 0, "(uint64_t)(uint32_t)_t", out);
                    out.push("}".to_string());
                }
                _ => {
                    out.push(format!(
                        "{{ int32_t _p = (int32_t)({a}) * (int32_t)({b}); int16_t _t = (int16_t)_p; c->cf = c->of = (_p != (int32_t)_t);"
                    ));
                    write_op(pe, instr, 0, "(uint64_t)(uint16_t)_t", out);
                    out.push("}".to_string());
                }
            }
        }
        _ => {}
    }
}

fn emit_mul(pe: &PeFile, instr: &Instruction, out: &mut Vec<String>) {
    let bits = op_bit_width(instr, 0);
    let src = read_op(pe, instr, 0);
    match bits {
        64 => out.push(format!(
            "{{ unsigned __int128 _p = (unsigned __int128)c->rax * (unsigned __int128)({src}); c->rax = (uint64_t)_p; c->rdx = (uint64_t)(_p >> 64); c->cf = c->of = (c->rdx != 0); }}"
        )),
        32 => out.push(format!(
            "{{ uint64_t _p = (uint64_t)(uint32_t)c->rax * (uint64_t)(uint32_t)({src}); c->rax = (uint32_t)_p; c->rdx = (uint32_t)(_p >> 32); c->cf = c->of = (c->rdx != 0); }}"
        )),
        16 => out.push(format!(
            "{{ uint32_t _p = (uint32_t)(uint16_t)c->rax * (uint32_t)(uint16_t)({src}); c->rax = (c->rax & ~0xFFFFULL) | (uint16_t)_p; c->rdx = (c->rdx & ~0xFFFFULL) | (uint16_t)(_p >> 16); c->cf = c->of = ((_p >> 16) != 0); }}"
        )),
        // mul r/m8: AX = AL * src8; rdx is not touched.
        _ => out.push(format!(
            "{{ uint16_t _p = (uint16_t)((uint8_t)c->rax * (uint8_t)({src})); c->rax = (c->rax & ~0xFFFFULL) | _p; c->cf = c->of = ((_p >> 8) != 0); }}"
        )),
    }
}

/// The labels a handler may continue a faulting instruction at without leaving this function:
/// the instruction itself and, when it was decoded, the next one.
fn local_continuations(rva: u32, next_rva: u32, fn_insns: &BTreeMap<u32, Instruction>) -> Vec<u32> {
    let mut v = vec![rva];
    if fn_insns.contains_key(&next_rva) {
        v.push(next_rva);
    }
    v
}

/// div/idiv. The helper returns 1 for a zero divisor and 2 for a quotient that does not fit;
/// both are #DE, which Windows reports as EXCEPTION_INT_DIVIDE_BY_ZERO and
/// EXCEPTION_INT_OVERFLOW. `fault` raises it (it reads `_de`).
fn emit_div(pe: &PeFile, instr: &Instruction, signed: bool, fault: &str, out: &mut Vec<String>) {
    let bits = op_bit_width(instr, 0);
    let src = read_op(pe, instr, 0);
    let kind = if signed { "s" } else { "u" };
    out.push(format!(
        "{{ unsigned _de = rt_div{bits}{kind}(c, (uint64_t)({src})); if (__builtin_expect(_de != 0, 0)) {fault} }}"
    ));
}

fn op_bit_width(instr: &Instruction, op: u32) -> u32 {
    match instr.op_kind(op) {
        OpKind::Register => (instr.op_register(op).size() * 8) as u32,
        OpKind::Memory => (instr.memory_size().size() * 8).max(8) as u32,
        OpKind::Immediate8 | OpKind::Immediate8_2nd => 8,
        OpKind::Immediate16 => 16,
        OpKind::Immediate32 | OpKind::Immediate8to32 => 32,
        OpKind::Immediate64 | OpKind::Immediate8to64 | OpKind::Immediate32to64 => 64,
        OpKind::Immediate8to16 => 16,
        _ => 64,
    }
}

fn mask_for_bits(bits: u32) -> &'static str {
    match bits {
        8 => "0xFFULL",
        16 => "0xFFFFULL",
        32 => "0xFFFFFFFFULL",
        _ => "0xFFFFFFFFFFFFFFFFULL",
    }
}

fn sign_extend_expr(expr: &str, bits: u32) -> String {
    match bits {
        8 => format!("(uint64_t)(int64_t)(int8_t)({expr})"),
        16 => format!("(uint64_t)(int64_t)(int16_t)({expr})"),
        32 => format!("(uint64_t)(int64_t)(int32_t)({expr})"),
        _ => format!("(uint64_t)({expr})"),
    }
}

fn mem_addr_expr(pe: &PeFile, instr: &Instruction) -> String {
    if instr.is_ip_rel_memory_operand() {
        let target_va = instr.ip_rel_memory_address();
        if let Some(target_rva) = va_to_rva(pe, target_va) {
            return format!("(_mod_base + 0x{target_rva:x}ULL)");
        }
        return format!("0x{target_va:x}ULL");
    }

    let mut parts: Vec<String> = Vec::new();
    let base = instr.memory_base();
    if base != Register::None {
        parts.push(read_reg(base));
    }
    let idx = instr.memory_index();
    if idx != Register::None {
        let scale = instr.memory_index_scale();
        if scale > 1 {
            parts.push(format!("({} * {scale}ULL)", read_reg(idx)));
        } else {
            parts.push(read_reg(idx));
        }
    }
    let disp = instr.memory_displacement64() as i64;
    if let Some(rva) = fixed_image_rva(pe, disp as u64).filter(|_| disp > 0) {
        parts.push(format!("(_mod_base + 0x{rva:x}ULL)"));
    } else if disp != 0 || parts.is_empty() {
        if disp >= 0 {
            parts.push(format!("0x{:x}ULL", disp as u64));
        } else {
            parts.push(format!("(uint64_t)(-0x{:x}LL)", disp.wrapping_neg()));
        }
    }

    // Handle GS:[0x30] / GS:[0x60] TEB/PEB reads commonly emitted by MSVC/MinGW CRT.
    if instr.segment_prefix() == Register::GS {
        return format!("(rt_teb_base() + ({}))", parts.join(" + "));
    }

    format!("({})", parts.join(" + "))
}

/// Whether the memory operand is on the stack, in the module's image or in the TEB, so it can
/// never be inside KUSER_SHARED_DATA and its load skips the check in `rd8`..`rd64`.
fn outside_kuser_page(pe: &PeFile, instr: &Instruction) -> bool {
    if instr.is_ip_rel_memory_operand() {
        return va_to_rva(pe, instr.ip_rel_memory_address()).is_some();
    }
    instr.segment_prefix() == Register::GS
        || (instr.memory_base() == Register::RSP && instr.memory_index() == Register::None)
}

/// The RVA an immediate operand names in an image without relocations (see `fixed_image_rva`).
/// Only an immediate that `mov` or `push` puts somewhere counts as an address. In arithmetic,
/// comparisons and masks (`imul`, `cmp`, `and`) a value in the image's range is far more often a
/// number, and so is the base itself anywhere (0x400000 is also 4 MiB, and a program may compare
/// its module handle with it). Those stay as they are, and `inspect` lists them.
pub(crate) fn image_immediate_rva(pe: &PeFile, instr: &Instruction, op: u32) -> Option<u32> {
    if !matches!(instr.mnemonic(), Mnemonic::Mov | Mnemonic::Push) {
        return None;
    }
    image_immediate_value(instr, op)
        .and_then(|value| fixed_image_rva(pe, value))
        .filter(|&rva| rva != 0)
}

/// The value of an immediate operand that can hold an address.
pub(crate) fn image_immediate_value(instr: &Instruction, op: u32) -> Option<u64> {
    match instr.op_kind(op) {
        OpKind::Immediate32 => Some(u64::from(instr.immediate32())),
        OpKind::Immediate64 => Some(instr.immediate64()),
        OpKind::Immediate32to64 => Some(instr.immediate32to64() as u64),
        _ => None,
    }
}

/// Whether the memory operand's displacement is an address in an image without relocations.
pub(crate) fn image_displacement_rva(pe: &PeFile, instr: &Instruction) -> Option<u32> {
    if instr.is_ip_rel_memory_operand()
        || !(0..instr.op_count()).any(|op| instr.op_kind(op) == OpKind::Memory)
    {
        return None;
    }
    let disp = instr.memory_displacement64() as i64;
    if disp <= 0 {
        return None;
    }
    fixed_image_rva(pe, disp as u64)
}

/// A 32-bit register that receives an image address keeps all 64 bits of it: after the image
/// moves above 4 GB the address no longer fits in 32, and zero-extending it would cut it.
fn full_register_for_image_address(dest: Register) -> Register {
    if dest.size() == 4 {
        dest.full_register()
    } else {
        dest
    }
}

fn read_op(pe: &PeFile, instr: &Instruction, op: u32) -> String {
    match instr.op_kind(op) {
        OpKind::Register => read_reg(instr.op_register(op)),
        OpKind::Memory => {
            let addr = mem_addr_expr(pe, instr);
            let bits = op_bit_width(instr, op);
            if !scalar_mem_bits(bits) {
                let trap = mem_operand_trap(pe, instr);
                return format!("({}, 0ULL)", trap.trim_end_matches(';'));
            }
            let raw = if outside_kuser_page(pe, instr) {
                "_raw"
            } else {
                ""
            };
            format!("rd{bits}{raw}({addr})")
        }
        OpKind::Immediate8 => format!("0x{:x}ULL", instr.immediate8()),
        OpKind::Immediate8_2nd => format!("0x{:x}ULL", instr.immediate8_2nd()),
        OpKind::Immediate16 => format!("0x{:x}ULL", instr.immediate16()),
        OpKind::Immediate32 | OpKind::Immediate64 | OpKind::Immediate32to64
            if image_immediate_rva(pe, instr, op).is_some() =>
        {
            let rva = image_immediate_rva(pe, instr, op).unwrap_or_default();
            format!("(_mod_base + 0x{rva:x}ULL)")
        }
        OpKind::Immediate32 => format!("0x{:x}ULL", instr.immediate32()),
        OpKind::Immediate64 => format!("0x{:x}ULL", instr.immediate64()),
        OpKind::Immediate8to16 => format!("0x{:x}ULL", instr.immediate8to16() as u16),
        OpKind::Immediate8to32 => format!("0x{:x}ULL", instr.immediate8to32() as u32),
        OpKind::Immediate8to64 => format!("0x{:x}ULL", instr.immediate8to64() as u64),
        OpKind::Immediate32to64 => format!("0x{:x}ULL", instr.immediate32to64() as u64),
        kind => format!("(rt_trap(\"unsupported x64 operand kind {kind:?}: {instr}\"), 0ULL)"),
    }
}

fn write_op(pe: &PeFile, instr: &Instruction, op: u32, val: &str, out: &mut Vec<String>) {
    match instr.op_kind(op) {
        OpKind::Register => write_reg(instr.op_register(op), val, out),
        OpKind::Memory => {
            let addr = mem_addr_expr(pe, instr);
            let bits = op_bit_width(instr, op);
            if !scalar_mem_bits(bits) {
                out.push(mem_operand_trap(pe, instr));
                return;
            }
            out.push(format!("wr{bits}({addr}, (uint{bits}_t)({val}));"));
        }
        kind => out.push(format!(
            "rt_trap(\"unsupported x64 destination kind {kind:?}: {instr}\");"
        )),
    }
}

fn reg_field(reg: Register) -> Option<(&'static str, RegSlice)> {
    use RegSlice::*;
    Some(match reg {
        Register::RAX => ("rax", Full64),
        Register::EAX => ("rax", Low32),
        Register::AX => ("rax", Low16),
        Register::AL => ("rax", Low8),
        Register::AH => ("rax", High8),

        Register::RCX => ("rcx", Full64),
        Register::ECX => ("rcx", Low32),
        Register::CX => ("rcx", Low16),
        Register::CL => ("rcx", Low8),
        Register::CH => ("rcx", High8),

        Register::RDX => ("rdx", Full64),
        Register::EDX => ("rdx", Low32),
        Register::DX => ("rdx", Low16),
        Register::DL => ("rdx", Low8),
        Register::DH => ("rdx", High8),

        Register::RBX => ("rbx", Full64),
        Register::EBX => ("rbx", Low32),
        Register::BX => ("rbx", Low16),
        Register::BL => ("rbx", Low8),
        Register::BH => ("rbx", High8),

        Register::RSP => ("rsp", Full64),
        Register::ESP => ("rsp", Low32),
        Register::SP => ("rsp", Low16),
        Register::SPL => ("rsp", Low8),

        Register::RBP => ("rbp", Full64),
        Register::EBP => ("rbp", Low32),
        Register::BP => ("rbp", Low16),
        Register::BPL => ("rbp", Low8),

        Register::RSI => ("rsi", Full64),
        Register::ESI => ("rsi", Low32),
        Register::SI => ("rsi", Low16),
        Register::SIL => ("rsi", Low8),

        Register::RDI => ("rdi", Full64),
        Register::EDI => ("rdi", Low32),
        Register::DI => ("rdi", Low16),
        Register::DIL => ("rdi", Low8),

        Register::R8 => ("r8", Full64),
        Register::R8D => ("r8", Low32),
        Register::R8W => ("r8", Low16),
        Register::R8L => ("r8", Low8),

        Register::R9 => ("r9", Full64),
        Register::R9D => ("r9", Low32),
        Register::R9W => ("r9", Low16),
        Register::R9L => ("r9", Low8),

        Register::R10 => ("r10", Full64),
        Register::R10D => ("r10", Low32),
        Register::R10W => ("r10", Low16),
        Register::R10L => ("r10", Low8),

        Register::R11 => ("r11", Full64),
        Register::R11D => ("r11", Low32),
        Register::R11W => ("r11", Low16),
        Register::R11L => ("r11", Low8),

        Register::R12 => ("r12", Full64),
        Register::R12D => ("r12", Low32),
        Register::R12W => ("r12", Low16),
        Register::R12L => ("r12", Low8),

        Register::R13 => ("r13", Full64),
        Register::R13D => ("r13", Low32),
        Register::R13W => ("r13", Low16),
        Register::R13L => ("r13", Low8),

        Register::R14 => ("r14", Full64),
        Register::R14D => ("r14", Low32),
        Register::R14W => ("r14", Low16),
        Register::R14L => ("r14", Low8),

        Register::R15 => ("r15", Full64),
        Register::R15D => ("r15", Low32),
        Register::R15W => ("r15", Low16),
        Register::R15L => ("r15", Low8),

        _ => return None,
    })
}

#[derive(Clone, Copy)]
enum RegSlice {
    Full64,
    Low32,
    Low16,
    Low8,
    High8,
}

fn read_reg(reg: Register) -> String {
    let Some((field, slice)) = reg_field(reg) else {
        return format!("(rt_trap(\"unmapped x64 register {reg:?}\"), 0ULL)");
    };
    match slice {
        RegSlice::Full64 => format!("c->{field}"),
        RegSlice::Low32 => format!("((uint64_t)(uint32_t)c->{field})"),
        RegSlice::Low16 => format!("((uint64_t)(uint16_t)c->{field})"),
        RegSlice::Low8 => format!("((uint64_t)(uint8_t)c->{field})"),
        RegSlice::High8 => format!("((uint64_t)(uint8_t)(c->{field} >> 8))"),
    }
}

fn write_reg(reg: Register, val: &str, out: &mut Vec<String>) {
    let Some((field, slice)) = reg_field(reg) else {
        out.push(format!("rt_trap(\"unmapped x64 register {reg:?}\");"));
        return;
    };
    match slice {
        RegSlice::Full64 => out.push(format!("c->{field} = (uint64_t)({val});")),
        // x86-64 zero-extends 32-bit writes to the full 64-bit register.
        RegSlice::Low32 => out.push(format!("c->{field} = (uint64_t)(uint32_t)({val});")),
        RegSlice::Low16 => out.push(format!(
            "c->{field} = (c->{field} & ~0xFFFFULL) | (uint64_t)(uint16_t)({val});"
        )),
        RegSlice::Low8 => out.push(format!(
            "c->{field} = (c->{field} & ~0xFFULL) | (uint64_t)(uint8_t)({val});"
        )),
        RegSlice::High8 => out.push(format!(
            "c->{field} = (c->{field} & ~0xFF00ULL) | (((uint64_t)(uint8_t)({val})) << 8);"
        )),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Only a near `jmp [rip + x]` makes a function an IAT thunk that call sites lower inline.
    #[test]
    fn far_indirect_jump_is_no_iat_thunk() {
        // 0x1000: jmp qword [rip + 0xfa]; 0x1010: rex.w jmp fword [rip + 0xe9]. Both read 0x1100.
        let mut code = vec![0xff, 0x25, 0xfa, 0x00, 0x00, 0x00];
        code.resize(0x10, 0xcc);
        code.extend_from_slice(&[0x48, 0xff, 0x2d, 0xe9, 0x00, 0x00, 0x00]);
        let pe = insn_runs::tests::image_with_code(&code);
        let first = |rva| BTreeMap::from([(rva, insn_runs::decode_at(&pe, rva).unwrap())]);
        let near = DiscoveredFunction::new(&pe, 0x1000, &first(0x1000), BTreeSet::new());
        assert_eq!(near.jmp_through, Some(0x1100));
        assert!(
            insn_runs::decode_at(&pe, 0x1010)
                .unwrap()
                .is_jmp_far_indirect()
        );
        let far = DiscoveredFunction::new(&pe, 0x1010, &first(0x1010), BTreeSet::new());
        assert_eq!(far.jmp_through, None);
    }

    /// The jump table reader skips a candidate for a jump when its leading entries say no
    /// reading can find a table there. That must never skip a table `recover_jump_table`
    /// would find.
    #[test]
    fn skipped_table_candidates_read_no_table() {
        // Words that are code RVAs (an MSVC table), small offsets (a table-relative one, from
        // the candidate's own address) and garbage, mixed.
        let mut seed = 0x2545_f491_4f6c_dd1du64;
        let mut next = || {
            seed ^= seed << 13;
            seed ^= seed >> 7;
            seed ^= seed << 17;
            seed
        };
        let mut code = Vec::new();
        for _ in 0..0x80 {
            let r = next();
            let word = match r % 4 {
                0 => 0x1000 + (r >> 8) as u32 % 0x200,
                1 => ((r >> 8) as u32 % 0x100).wrapping_sub(0x80),
                2 => (r >> 8) as u32,
                _ => 0x1100 + (r >> 8) as u32 % 0x20,
            };
            code.extend_from_slice(&word.to_le_bytes());
        }
        let pe = insn_runs::tests::image_with_code(&code);
        let mut found = 0;
        for c in (0x1000..0x1200).step_by(2) {
            let stop_at = (next() % 3 == 0).then(|| c + 4 + (next() % 0x40) as u32);
            let entries = leading_code_entries(&pe, c, stop_at);
            for _ in 0..8 {
                let jlo = 0x1000 + (next() % 0x180) as u32;
                let jhi = jlo + 1 + (next() % 0x100) as u32;
                let count = [None, Some(1), Some(2), Some(3), Some(5)][(next() % 5) as usize];
                let table = recover_jump_table(&pe, c, jlo, jhi, count, stop_at, false, None);
                let in_window = |t: Option<u32>| t.is_some_and(|t| t >= jlo && t < jhi);
                let may_read = entries.iter().any(|[first, second]| {
                    in_window(*first) && (count == Some(1) || in_window(*second))
                });
                assert!(
                    table.is_empty() || may_read,
                    "candidate 0x{c:x} window 0x{jlo:x}-0x{jhi:x} count {count:?} read {table:x?}"
                );
                found += usize::from(!table.is_empty());
            }
        }
        assert!(
            found > 20,
            "the data should hold tables to find, found {found}"
        );
    }

    #[test]
    fn resumable_entry_jumps_to_each_resume_point_and_checks_the_native_stack() {
        let s = resumable_entry(0x10000, 0x1000, &[0x1010, 0x1024]);
        assert!(
            s.contains("case 0x11010u: goto L_1010;") && s.contains("case 0x11024u: goto L_1024;"),
            "{s}"
        );
        assert!(
            s.contains("return rt_no_resume_point(c, at, 0x11000u);"),
            "{s}"
        );
        assert!(
            s.contains("RT_HOST_SP() < c->host_floor, 0)) return _mod_base + 0x1000ULL;"),
            "{s}"
        );
        // Without resume points there is no switch, only the stack check.
        assert!(!resumable_entry(0, 0x1000, &[]).contains("switch"));
    }

    #[test]
    fn resumable_calls_continue_only_at_their_own_return_address() {
        let ret = "_mod_base + 0x1005ULL";
        assert_eq!(
            call_stmt("fn_2000(c, 0u)", ret, true),
            "{ uint64_t _r = fn_2000(c, 0u); if (__builtin_expect(_r != _mod_base + 0x1005ULL, 0)) return _r; }"
        );
        assert_eq!(call_stmt("fn_2000(c)", ret, false), "fn_2000(c);");
        assert_eq!(tail_call_stmt(0x2000, true), "return fn_2000(c, 0u);");
        assert_eq!(tail_call_stmt(0x2000, false), "fn_2000(c); return;");
        assert!(api_tail_stmt("rt_api_sleep", true).ends_with("rt_api_sleep(c); return _r; }"));
        assert_eq!(
            api_tail_stmt("rt_api_sleep", false),
            "c->rsp += 8; rt_api_sleep(c); return;"
        );
    }
}
