use crate::x64::guest::Guest;
use crate::x64::{bitops, simd, x87};
use crate::{FunctionSink, LiftError, Lifter};
use iced_x86::{
    Code, ConditionCode, Decoder, DecoderOptions, FlowControl, Instruction, MemorySize, Mnemonic,
    OpKind, Register,
};
use rosettost_ir::{LiftedFunction, ResolvedImport};
use rosettost_pe::{Architecture, PeFile, RelocationKind};
use std::collections::{BTreeMap, BTreeSet, VecDeque};

mod eh;

pub struct X86Lifter;

impl Lifter for X86Lifter {
    fn architecture(&self) -> Architecture {
        Architecture::X86
    }

    fn lift(
        &self,
        pe: &PeFile,
        rva_offset: u32,
        _app_name: &str,
        iat_lowerings: &BTreeMap<u32, ResolvedImport>,
        sink: &mut FunctionSink<'_>,
    ) -> Result<(), LiftError> {
        let mut func_queue: VecDeque<u32> = VecDeque::new();
        let mut known_funcs: BTreeSet<u32> = BTreeSet::new();

        let enqueue = |rva: u32, q: &mut VecDeque<u32>, seen: &mut BTreeSet<u32>| {
            if is_exec_rva(pe, rva) && seen.insert(rva) {
                q.push_back(rva);
            }
        };

        if pe.entry_point_rva != 0 {
            enqueue(pe.entry_point_rva, &mut func_queue, &mut known_funcs);
        }
        for exp in &pe.exports {
            if exp.forwarder.is_none() {
                enqueue(exp.rva, &mut func_queue, &mut known_funcs);
            }
        }
        for &cb in pe.tls_callback_rvas() {
            enqueue(cb, &mut func_queue, &mut known_funcs);
        }
        // Discover 32-bit function pointers via HIGHLOW relocations in data/rdata sections.
        for reloc in &pe.relocations {
            if reloc.kind == RelocationKind::HighLow
                && let Some(bytes) = pe.read_bytes_at_rva(reloc.rva, 4)
            {
                let va = u32::from_le_bytes(bytes.try_into().unwrap());
                if let Some(target_rva) = va_to_rva(pe, va)
                    && is_exec_rva(pe, target_rva)
                {
                    enqueue(target_rva, &mut func_queue, &mut known_funcs);
                }
            }
        }
        // An image linked without relocations has no list of its pointers, so look for them in
        // its data instead: every 4-byte window, at any offset because packed structs hold
        // unaligned pointers, that holds an address in an executable section. This can also
        // pick up a jump table entry or a constant, which only adds an extra function that
        // nothing calls.
        if pe.relocs_stripped {
            for s in pe.sections.iter().filter(|s| !s.executable) {
                let start = s.raw_offset as usize;
                let end = start.saturating_add(s.raw_size as usize).min(pe.raw.len());
                let mut pos = start;
                while pos + 4 <= end {
                    let va = u32::from_le_bytes(pe.raw[pos..pos + 4].try_into().unwrap());
                    if let Some(target_rva) = va_to_rva(pe, va)
                        && is_exec_rva(pe, target_rva)
                    {
                        enqueue(target_rva, &mut func_queue, &mut known_funcs);
                    }
                    pos += 1;
                }
            }
        }

        // Addresses exceptions continue at, per function: GCC landing pads from .eh_frame, then
        // what the MSVC registrations name (found in the decoded code, so this repeats until
        // nothing new turns up).
        let mut resume: BTreeMap<u32, BTreeSet<u32>> = BTreeMap::new();
        let no_extra: BTreeSet<u32> = BTreeSet::new();
        let fde_pads = eh::scan_eh_frame(pe);
        for f in &fde_pads {
            enqueue(f.begin, &mut func_queue, &mut known_funcs);
            resume.entry(f.begin).or_default().extend(&f.pads);
        }
        let mut decoded_funcs: BTreeMap<u32, (BTreeMap<u32, Instruction>, BTreeSet<u32>)> =
            BTreeMap::new();
        for _ in 0..16 {
            while let Some(fn_rva) = func_queue.pop_front() {
                let extra = resume.get(&fn_rva).unwrap_or(&no_extra);
                let (insns, switch_targets, callees) =
                    decode_function_x86(pe, fn_rva, &known_funcs, extra);
                for callee in callees {
                    enqueue(callee, &mut func_queue, &mut known_funcs);
                }
                decoded_funcs.insert(fn_rva, (insns, switch_targets));
            }
            let found = eh::scan_msvc(pe, &decoded_funcs);
            for &r in &found.roots {
                enqueue(r, &mut func_queue, &mut known_funcs);
            }
            // A catch continuation resumes in the function, or in the catch funclet it lies in
            // (the continuation of a try block inside a catch block).
            let mut wanted = found.resume;
            // A landing pad resumes in every function that runs code of its FDE.
            for fde in &fde_pads {
                for (&f, (insns, _)) in &decoded_funcs {
                    if insns.range(fde.begin..fde.end).next().is_some() {
                        wanted.entry(f).or_default().extend(&fde.pads);
                    }
                }
            }
            for (f, funclets) in &found.catch_funclets {
                for h in funclets {
                    let Some((insns, _)) = decoded_funcs.get(h) else {
                        continue;
                    };
                    for cont in eh::funclet_continuations(pe, insns) {
                        let owner = funclets
                            .iter()
                            .find(|g| {
                                *g != h
                                    && decoded_funcs
                                        .get(g)
                                        .is_some_and(|(gi, _)| gi.contains_key(&cont))
                            })
                            .unwrap_or(f);
                        wanted.entry(*owner).or_default().insert(cont);
                    }
                }
            }
            let mut redo: BTreeSet<u32> = BTreeSet::new();
            for (f, targets) in wanted {
                let have = resume.entry(f).or_default();
                for t in targets {
                    if have.insert(t)
                        && decoded_funcs
                            .get(&f)
                            .is_some_and(|(insns, _)| !insns.contains_key(&t))
                    {
                        redo.insert(f);
                    }
                }
            }
            if func_queue.is_empty() && redo.is_empty() {
                break;
            }
            func_queue.extend(redo);
        }

        // Identify direct IAT thunk functions (`jmp dword ptr [iat_va]`).
        let mut iat_thunks: BTreeMap<u32, &ResolvedImport> = BTreeMap::new();
        for (&fn_rva, (insns, _)) in &decoded_funcs {
            if let Some(first) = insns.get(&fn_rva)
                && let Some(iat_rva) = jmp_through_slot(pe, first)
                && let Some(resolved) = iat_lowerings.get(&iat_rva)
            {
                iat_thunks.insert(fn_rva, resolved);
            }
        }

        let highlow_relocs: BTreeSet<u32> = pe
            .relocations
            .iter()
            .filter(|r| r.kind == RelocationKind::HighLow)
            .map(|r| r.rva)
            .collect();

        for (fn_rva, (insns, switch_targets)) in &decoded_funcs {
            sink(lift_function_x86(
                pe,
                &highlow_relocs,
                rva_offset,
                *fn_rva,
                insns,
                switch_targets,
                &known_funcs,
                iat_lowerings,
                &iat_thunks,
                resume.get(fn_rva).unwrap_or(&no_extra),
            )?)?;
        }
        Ok(())
    }
}

fn is_exec_rva(pe: &PeFile, rva: u32) -> bool {
    pe.section_containing_rva(rva)
        .is_some_and(|s| s.executable && pe.rva_to_offset(rva).is_some())
}

fn va_to_rva(pe: &PeFile, va: u32) -> Option<u32> {
    let base = u32::try_from(pe.image_base).ok()?;
    let rva = va.checked_sub(base)?;
    (rva < pe.size_of_image).then_some(rva)
}

fn abs_mem_rva(pe: &PeFile, instr: &Instruction) -> Option<u32> {
    if instr.memory_base() == Register::None && instr.memory_index() == Register::None {
        va_to_rva(pe, instr.memory_displacement32())
    } else {
        None
    }
}

/// The memory operand's RVA when `first` is a near `jmp [x]`: the function is an IAT thunk
/// when `x` is an IAT slot. A far `jmp fword [x]` is no thunk: its lifted body reports the
/// unsupported instruction.
fn jmp_through_slot(pe: &PeFile, first: &Instruction) -> Option<u32> {
    if first.is_jmp_near_indirect() && first.op0_kind() == OpKind::Memory {
        abs_mem_rva(pe, first)
    } else {
        None
    }
}

/// Decodes the function at `fn_rva`, also from `extra` (addresses exceptions continue at).
fn decode_function_x86(
    pe: &PeFile,
    fn_rva: u32,
    known_funcs: &BTreeSet<u32>,
    extra: &BTreeSet<u32>,
) -> (BTreeMap<u32, Instruction>, BTreeSet<u32>, Vec<u32>) {
    let mut insns: BTreeMap<u32, Instruction> = BTreeMap::new();
    let mut block_queue: VecDeque<u32> = VecDeque::new();
    let mut visited: BTreeSet<u32> = BTreeSet::new();
    let mut switch_targets: BTreeSet<u32> = BTreeSet::new();
    let mut callees: Vec<u32> = Vec::new();
    let mut table_candidates: Vec<u32> = Vec::new();

    block_queue.push_back(fn_rva);
    visited.insert(fn_rva);
    for &r in extra {
        if visited.insert(r) {
            block_queue.push_back(r);
        }
    }
    let bound_end = fn_rva.saturating_add(0x4000);

    while let Some(mut cur_rva) = block_queue.pop_front() {
        while insns.len() < 32_768 {
            if insns.contains_key(&cur_rva) {
                break;
            }
            let Some(sec) = pe.section_containing_rva(cur_rva) else {
                break;
            };
            if !sec.executable {
                break;
            }
            let Some(off) = pe.rva_to_offset(cur_rva) else {
                break;
            };
            let sec_end = (sec.raw_offset as usize)
                .saturating_add(sec.raw_size as usize)
                .min(pe.raw.len());
            if off >= sec_end {
                break;
            }
            let slice = &pe.raw[off..sec_end];
            let eip = pe.image_base.saturating_add(u64::from(cur_rva));
            let mut dec = Decoder::with_ip(32, slice, eip, DecoderOptions::NONE);
            if !dec.can_decode() {
                break;
            }
            let instr = dec.decode();
            if instr.is_invalid() || instr.len() == 0 {
                break;
            }
            insns.insert(cur_rva, instr);

            // Detect 32-bit immediate code/table pointers.
            if instr.memory_index_scale() == 4
                && let Some(disp_rva) = va_to_rva(pe, instr.memory_displacement32())
                && pe.rva_to_offset(disp_rva).is_some()
            {
                table_candidates.push(disp_rva);
            }
            // A code address in an immediate, or in `lea reg, [absolute]`.
            let lea_target = (instr.mnemonic() == Mnemonic::Lea)
                .then(|| abs_mem_rva(pe, &instr))
                .flatten();
            let imm_targets = (0..instr.op_count())
                .filter(|&op| instr.op_kind(op) == OpKind::Immediate32)
                .filter_map(|_| va_to_rva(pe, instr.immediate32()));
            for target_rva in imm_targets.chain(lea_target) {
                if is_exec_rva(pe, target_rva)
                    // Without relocations the scan of relocated words never sees code
                    // addresses in code, so take nearby ones too.
                    && (target_rva < fn_rva || target_rva >= bound_end || pe.relocs_stripped)
                {
                    callees.push(target_rva);
                }
            }

            let next_rva = cur_rva.saturating_add(instr.len() as u32);
            match instr.flow_control() {
                FlowControl::Next => cur_rva = next_rva,
                FlowControl::Call => {
                    if instr.op0_kind() == OpKind::NearBranch32
                        && let Some(t) = va_to_rva(pe, instr.near_branch32())
                        && is_exec_rva(pe, t)
                    {
                        callees.push(t);
                    }
                    cur_rva = next_rva;
                }
                FlowControl::ConditionalBranch => {
                    if let Some(t) = va_to_rva(pe, instr.near_branch32())
                        && is_exec_rva(pe, t)
                        && visited.insert(t)
                    {
                        block_queue.push_back(t);
                    }
                    cur_rva = next_rva;
                }
                FlowControl::UnconditionalBranch => {
                    if instr.op0_kind() == OpKind::NearBranch32
                        && let Some(t) = va_to_rva(pe, instr.near_branch32())
                        && is_exec_rva(pe, t)
                    {
                        if t != fn_rva && known_funcs.contains(&t) {
                            callees.push(t);
                        } else if visited.insert(t) {
                            block_queue.push_back(t);
                        }
                    }
                    break;
                }
                FlowControl::IndirectBranch => {
                    if instr.mnemonic() == Mnemonic::Jmp && abs_mem_rva(pe, &instr).is_none() {
                        for &cand in &table_candidates {
                            for t in recover_jump_table_x86(pe, cand, fn_rva, bound_end) {
                                switch_targets.insert(t);
                                if visited.insert(t) {
                                    block_queue.push_back(t);
                                }
                            }
                        }
                    }
                    break;
                }
                FlowControl::IndirectCall => cur_rva = next_rva,
                // A handler can continue after int3 (a debugger-style breakpoint), so decode on,
                // except into int3 padding.
                FlowControl::Interrupt
                    if instr.mnemonic() == Mnemonic::Int3
                        && pe
                            .rva_to_offset(next_rva)
                            .and_then(|o| pe.raw.get(o))
                            .is_some_and(|&b| b != 0xcc) =>
                {
                    cur_rva = next_rva
                }
                FlowControl::Return | FlowControl::Interrupt | FlowControl::Exception => break,
                _ => cur_rva = next_rva,
            }
        }
    }

    (insns, switch_targets, callees)
}

fn recover_jump_table_x86(pe: &PeFile, table_rva: u32, fn_rva: u32, fn_end: u32) -> Vec<u32> {
    let Some(off) = pe.rva_to_offset(table_rva) else {
        return Vec::new();
    };
    let in_fn = |r: u32| r >= fn_rva && r < fn_end && is_exec_rva(pe, r);
    let mut out = Vec::new();
    let mut pos = off;
    while pos + 4 <= pe.raw.len() && out.len() < 512 {
        let va = u32::from_le_bytes(pe.raw[pos..pos + 4].try_into().unwrap());
        if let Some(r) = va_to_rva(pe, va).filter(|&r| in_fn(r)) {
            out.push(r);
            pos += 4;
        } else {
            break;
        }
    }
    if out.len() >= 2 { out } else { Vec::new() }
}

#[allow(clippy::too_many_arguments)]
fn lift_function_x86(
    pe: &PeFile,
    highlow_relocs: &BTreeSet<u32>,
    rva_offset: u32,
    fn_rva: u32,
    insns: &BTreeMap<u32, Instruction>,
    switch_targets: &BTreeSet<u32>,
    known_funcs: &BTreeSet<u32>,
    iat_lowerings: &BTreeMap<u32, ResolvedImport>,
    iat_thunks: &BTreeMap<u32, &ResolvedImport>,
    resume: &BTreeSet<u32>,
) -> Result<LiftedFunction, LiftError> {
    let mut body = Vec::with_capacity(insns.len() * 2 + 2);
    let label_rvas: Vec<u32> = insns.keys().copied().collect();
    body.push(format!(
        "const uint32_t _mod_va = (uint32_t)(g_x86_img_va + 0x{rva_offset:x}u); (void)_mod_va;"
    ));
    // Exceptions continue at these addresses while this function's C frame is live.
    let targets: Vec<u32> = resume
        .iter()
        .copied()
        .filter(|r| insns.contains_key(r))
        .collect();
    if !targets.is_empty() {
        body.extend(eh::resume_prologue(
            rva_offset.saturating_add(fn_rva),
            &targets,
        ));
    }
    if let Some(&first_rva) = label_rvas.first()
        && first_rva != fn_rva
    {
        body.push(format!("goto L_{fn_rva:x};"));
    }
    for (&rva, instr) in insns {
        body.push(format!("L_{rva:x}: ;"));
        lift_instr_x86(
            pe,
            highlow_relocs,
            rva_offset,
            rva,
            instr,
            insns,
            switch_targets,
            known_funcs,
            iat_lowerings,
            iat_thunks,
            &mut body,
        )?;
        // Code decoded from an exception resume point can overlap other instructions: then
        // the next label in the C body is not where execution continues.
        let next_rva = rva.saturating_add(instr.len() as u32);
        let falls_through = matches!(
            instr.flow_control(),
            FlowControl::Next
                | FlowControl::Call
                | FlowControl::IndirectCall
                | FlowControl::ConditionalBranch
        );
        let next_label = insns.range(rva.saturating_add(1)..).next().map(|(r, _)| *r);
        if falls_through && insns.contains_key(&next_rva) && next_label != Some(next_rva) {
            body.push(format!("goto L_{next_rva:x};"));
        }
    }
    let has_setjmp = body.iter().any(|s| s.contains("rt_sj_prepare("));
    if has_setjmp {
        // The frame record setjmp registers in; it unregisters when this function returns.
        body.insert(
            0,
            "volatile RtSjFrame _sjf __attribute__((cleanup(rt_sj_frame_end))) = { 0 };"
                .to_string(),
        );
    }
    if let Some(push) = body.iter().position(|s| s.starts_with("rt_eh_frame_push(")) {
        if has_setjmp {
            body.insert(push + 1, crate::x64::eh::PAIR_WITH_SETJMP.to_string());
        }
        body.insert(0, crate::x64::eh::RESUME_FRAME_DECL.to_string());
    }
    let combined = rva_offset.saturating_add(fn_rva);
    Ok(LiftedFunction {
        rva: combined,
        name: format!("fn_{combined:x}"),
        body_statements: body,
        label_rvas,
        resume_points: Vec::new(),
        resumable: false,
    })
}

#[allow(clippy::too_many_arguments)]
fn lift_instr_x86(
    pe: &PeFile,
    highlow_relocs: &BTreeSet<u32>,
    rva_offset: u32,
    rva: u32,
    instr: &Instruction,
    fn_insns: &BTreeMap<u32, Instruction>,
    switch_targets: &BTreeSet<u32>,
    known_funcs: &BTreeSet<u32>,
    iat_lowerings: &BTreeMap<u32, ResolvedImport>,
    iat_thunks: &BTreeMap<u32, &ResolvedImport>,
    out: &mut Vec<String>,
) -> Result<(), LiftError> {
    let next_rva = rva.saturating_add(instr.len() as u32);
    let m = instr.mnemonic();

    // Only general-purpose, XMM and (for the x87 instructions) ST(i) registers have state in
    // CpuState. Anything else (MMX, segment, control and debug registers) must not silently
    // alias eax, as in the x64 lifter.
    let has_unmodelled_reg = (0..instr.op_count()).any(|op| {
        instr.op_kind(op) == OpKind::Register && {
            let reg = instr.op_register(op);
            !((reg.is_gpr32() || reg.is_gpr16() || reg.is_gpr8()) || reg.is_xmm() || reg.is_st())
        }
    });
    if has_unmodelled_reg {
        out.push(format!(
            "rt_trap(\"unsupported register at RVA 0x{rva:x}: {instr}\");"
        ));
        return Ok(());
    }

    match m {
        Mnemonic::Nop | Mnemonic::Endbr32 | Mnemonic::Fnop => {}
        // int3 raises EXCEPTION_BREAKPOINT and ud2 EXCEPTION_ILLEGAL_INSTRUCTION, with the
        // instruction itself as the context's Eip.
        Mnemonic::Int3 | Mnemonic::Ud2 => {
            let labels: Vec<u32> = [rva, next_rva]
                .into_iter()
                .filter(|r| fn_insns.contains_key(r))
                .collect();
            out.push(if m == Mnemonic::Int3 {
                eh::fault_stmt(rva, &labels, "0x80000003u", 1)
            } else {
                eh::fault_stmt(rva, &labels, "0xC000001Du", 0)
            });
        }

        Mnemonic::Mov => {
            let src = read_op_x86(pe, highlow_relocs, rva, instr, 1);
            write_op_x86(pe, highlow_relocs, rva, instr, 0, &src, out);
        }
        Mnemonic::Movzx => {
            let src = read_op_x86(pe, highlow_relocs, rva, instr, 1);
            write_op_x86(pe, highlow_relocs, rva, instr, 0, &src, out);
        }
        Mnemonic::Movsx => {
            let src_bits = op_bit_width(instr, 1);
            let src = read_op_x86(pe, highlow_relocs, rva, instr, 1);
            let sext = sign_extend_32(&src, src_bits);
            write_op_x86(pe, highlow_relocs, rva, instr, 0, &sext, out);
        }
        Mnemonic::Lea => {
            let addr = mem_addr_x86(pe, highlow_relocs, rva, instr);
            write_op_x86(pe, highlow_relocs, rva, instr, 0, &addr, out);
        }
        Mnemonic::Xchg => {
            if instr.op0_kind() == OpKind::Memory || instr.op1_kind() == OpKind::Memory {
                let bits = op_bit_width(instr, 0);
                let reg_op = if instr.op0_kind() == OpKind::Memory {
                    1
                } else {
                    0
                };
                let addr = mem_addr_x86(pe, highlow_relocs, rva, instr);
                let val = read_op_x86(pe, highlow_relocs, rva, instr, reg_op);
                out.push(format!(
                    "{{ uint{bits}_t _old = __atomic_exchange_n((uint{bits}_t*)rt_x86_ptr({addr}, {}), (uint{bits}_t)({val}), __ATOMIC_SEQ_CST);",
                    bits / 8
                ));
                write_op_x86(pe, highlow_relocs, rva, instr, reg_op, "_old", out);
                out.push("}".to_string());
            } else {
                let a = read_op_x86(pe, highlow_relocs, rva, instr, 0);
                let b = read_op_x86(pe, highlow_relocs, rva, instr, 1);
                out.push(format!("{{ uint32_t _tmp = (uint32_t)({a});"));
                write_op_x86(pe, highlow_relocs, rva, instr, 0, &b, out);
                write_op_x86(pe, highlow_relocs, rva, instr, 1, "_tmp", out);
                out.push("}".to_string());
            }
        }
        Mnemonic::Push => {
            let val = read_op_x86(pe, highlow_relocs, rva, instr, 0);
            out.push(format!(
                "{{ uint32_t _v = (uint32_t)({val}); c->rsp = (uint32_t)(c->rsp - 4u); wr32_x86((uint32_t)c->rsp, _v); }}"
            ));
        }
        Mnemonic::Pop => {
            out.push(
                "{ uint32_t _v = rd32_x86((uint32_t)c->rsp); c->rsp = (uint32_t)(c->rsp + 4u);"
                    .to_string(),
            );
            write_op_x86(pe, highlow_relocs, rva, instr, 0, "_v", out);
            out.push("}".to_string());
        }
        Mnemonic::Leave => {
            out.push("c->rsp = (uint32_t)c->rbp; c->rbp = rd32_x86((uint32_t)c->rsp); c->rsp = (uint32_t)(c->rsp + 4u);".to_string());
        }
        Mnemonic::Cbw => {
            out.push(
                "c->rax = (c->rax & ~0xFFFFULL) | (uint16_t)(int16_t)(int8_t)(c->rax & 0xFF);"
                    .to_string(),
            );
        }
        Mnemonic::Cwde => {
            out.push("c->rax = (uint32_t)(int32_t)(int16_t)(c->rax & 0xFFFF);".to_string());
        }
        Mnemonic::Cdq => {
            out.push("c->rdx = ((int32_t)(uint32_t)c->rax < 0) ? 0xFFFFFFFFu : 0u;".to_string());
        }
        Mnemonic::Cwd => {
            out.push("c->rdx = (c->rdx & ~0xFFFFULL) | (((int16_t)(uint16_t)c->rax < 0) ? 0xFFFFu : 0u);".to_string());
        }
        Mnemonic::Cpuid => out.push("rt_x86_cpuid(c);".to_string()),
        Mnemonic::Rdtsc => out.push(
            "{ uint64_t _t = rt_x86_rdtsc(); c->rax = (uint32_t)_t; c->rdx = (uint32_t)(_t >> 32); }"
                .to_string(),
        ),
        Mnemonic::Pushfd => out.push(
            "c->rsp = (uint32_t)(c->rsp - 4u); wr32_x86((uint32_t)c->rsp, rt_x86_eflags(c));"
                .to_string(),
        ),
        Mnemonic::Popfd => out.push(
            "rt_x86_set_eflags(c, rd32_x86((uint32_t)c->rsp)); c->rsp = (uint32_t)(c->rsp + 4u);"
                .to_string(),
        ),
        Mnemonic::Lahf => out.push(
            "c->rax = (c->rax & ~0xFF00ULL) | ((uint64_t)(((uint32_t)c->sf << 7) | ((uint32_t)c->zf << 6) | ((uint32_t)c->pf << 2) | 2u | c->cf) << 8);"
                .to_string(),
        ),
        Mnemonic::Sahf => out.push(
            "{ uint8_t _ah = (uint8_t)(c->rax >> 8); c->sf = (_ah >> 7) & 1u; c->zf = (_ah >> 6) & 1u; c->pf = (_ah >> 2) & 1u; c->cf = _ah & 1u; }"
                .to_string(),
        ),
        Mnemonic::Cmpxchg8b => {
            let addr = mem_addr_x86(pe, highlow_relocs, rva, instr);
            out.push(format!(
                "{{ uint64_t _exp = ((uint64_t)(uint32_t)c->rdx << 32) | (uint32_t)c->rax; uint64_t _des = ((uint64_t)(uint32_t)c->rcx << 32) | (uint32_t)c->rbx; bool _ok = __atomic_compare_exchange_n((uint64_t*)rt_x86_ptr({addr}, 8), &_exp, _des, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); c->zf = _ok; if (!_ok) {{ c->rax = (uint32_t)_exp; c->rdx = (uint32_t)(_exp >> 32); }} }}"
            ));
        }
        Mnemonic::Bswap => {
            let src = read_op_x86(pe, highlow_relocs, rva, instr, 0);
            write_op_x86(
                pe,
                highlow_relocs,
                rva,
                instr,
                0,
                &format!("__builtin_bswap32((uint32_t)({src}))"),
                out,
            );
        }

        // --- Atomic LOCK ops ---
        Mnemonic::Add | Mnemonic::Sub | Mnemonic::And | Mnemonic::Or | Mnemonic::Xor
            if instr.has_lock_prefix() && instr.op0_kind() == OpKind::Memory =>
        {
            let bits = op_bit_width(instr, 0);
            let addr = mem_addr_x86(pe, highlow_relocs, rva, instr);
            let b = read_op_x86(pe, highlow_relocs, rva, instr, 1);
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
                "{{ uint{bits}_t _rhs = (uint{bits}_t)({b}); uint{bits}_t _old = {atomic_fn}((uint{bits}_t*)rt_x86_ptr({addr}, {}), _rhs, __ATOMIC_SEQ_CST); (void){flag_fn}; }}",
                bits / 8
            ));
        }
        Mnemonic::Xadd if instr.has_lock_prefix() && instr.op0_kind() == OpKind::Memory => {
            let bits = op_bit_width(instr, 0);
            let addr = mem_addr_x86(pe, highlow_relocs, rva, instr);
            let b = read_op_x86(pe, highlow_relocs, rva, instr, 1);
            out.push(format!(
                "{{ uint{bits}_t _rhs = (uint{bits}_t)({b}); uint{bits}_t _old = __atomic_fetch_add((uint{bits}_t*)rt_x86_ptr({addr}, {}), _rhs, __ATOMIC_SEQ_CST); (void)rt_add{bits}(c, _old, _rhs);",
                bits / 8
            ));
            write_op_x86(pe, highlow_relocs, rva, instr, 1, "_old", out);
            out.push("}".to_string());
        }
        Mnemonic::Cmpxchg if instr.op0_kind() == OpKind::Memory => {
            let bits = op_bit_width(instr, 0);
            let addr = mem_addr_x86(pe, highlow_relocs, rva, instr);
            let src = read_op_x86(pe, highlow_relocs, rva, instr, 1);
            let acc_reg = match bits {
                8 => Register::AL,
                16 => Register::AX,
                _ => Register::EAX,
            };
            let acc = read_reg_x86(acc_reg);
            out.push(format!(
                "{{ uint{bits}_t _exp = (uint{bits}_t)({acc}); uint{bits}_t _des = (uint{bits}_t)({src}); uint{bits}_t _orig = _exp; bool _ok = __atomic_compare_exchange_n((uint{bits}_t*)rt_x86_ptr({addr}, {}), &_exp, _des, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); (void)rt_sub{bits}(c, _orig, _exp); if (!_ok) {{",
                bits / 8
            ));
            write_reg_x86(acc_reg, "_exp", out);
            out.push("} }".to_string());
        }

        // --- Arithmetic & Flags ---
        Mnemonic::Add => emit_binop_x86(pe, highlow_relocs, rva, instr, "add", out),
        Mnemonic::Adc => emit_binop_x86(pe, highlow_relocs, rva, instr, "adc", out),
        Mnemonic::Sub => emit_binop_x86(pe, highlow_relocs, rva, instr, "sub", out),
        Mnemonic::Sbb => emit_binop_x86(pe, highlow_relocs, rva, instr, "sbb", out),
        Mnemonic::Cmp => {
            let bits = op_bit_width(instr, 0);
            let a = read_op_x86(pe, highlow_relocs, rva, instr, 0);
            let b = read_op_x86(pe, highlow_relocs, rva, instr, 1);
            out.push(format!("(void)rt_sub{bits}(c, {a}, {b});"));
        }
        Mnemonic::Inc => {
            let bits = op_bit_width(instr, 0);
            let a = read_op_x86(pe, highlow_relocs, rva, instr, 0);
            out.push(format!(
                "{{ uint8_t _ocf = c->cf; uint64_t _r = rt_add{bits}(c, {a}, 1); c->cf = _ocf;"
            ));
            write_op_x86(pe, highlow_relocs, rva, instr, 0, "_r", out);
            out.push("}".to_string());
        }
        Mnemonic::Dec => {
            let bits = op_bit_width(instr, 0);
            let a = read_op_x86(pe, highlow_relocs, rva, instr, 0);
            out.push(format!(
                "{{ uint8_t _ocf = c->cf; uint64_t _r = rt_sub{bits}(c, {a}, 1); c->cf = _ocf;"
            ));
            write_op_x86(pe, highlow_relocs, rva, instr, 0, "_r", out);
            out.push("}".to_string());
        }
        Mnemonic::Neg => {
            let bits = op_bit_width(instr, 0);
            let a = read_op_x86(pe, highlow_relocs, rva, instr, 0);
            out.push(format!("{{ uint64_t _r = rt_sub{bits}(c, 0, {a});"));
            write_op_x86(pe, highlow_relocs, rva, instr, 0, "_r", out);
            out.push("}".to_string());
        }
        Mnemonic::Not => {
            let a = read_op_x86(pe, highlow_relocs, rva, instr, 0);
            write_op_x86(pe, highlow_relocs, rva, instr, 0, &format!("~({a})"), out);
        }
        Mnemonic::And => emit_logic_x86(pe, highlow_relocs, rva, instr, "&", out),
        Mnemonic::Or => emit_logic_x86(pe, highlow_relocs, rva, instr, "|", out),
        Mnemonic::Xor => emit_logic_x86(pe, highlow_relocs, rva, instr, "^", out),
        Mnemonic::Test => {
            let bits = op_bit_width(instr, 0);
            let a = read_op_x86(pe, highlow_relocs, rva, instr, 0);
            let b = read_op_x86(pe, highlow_relocs, rva, instr, 1);
            out.push(format!("(void)rt_logic{bits}(c, ({a}) & ({b}));"));
        }
        Mnemonic::Shl | Mnemonic::Sal => emit_shift_x86(pe, highlow_relocs, rva, instr, "shl", out),
        Mnemonic::Shr => emit_shift_x86(pe, highlow_relocs, rva, instr, "shr", out),
        Mnemonic::Sar => emit_shift_x86(pe, highlow_relocs, rva, instr, "sar", out),
        Mnemonic::Rol => emit_shift_x86(pe, highlow_relocs, rva, instr, "rol", out),
        Mnemonic::Ror => emit_shift_x86(pe, highlow_relocs, rva, instr, "ror", out),
        Mnemonic::Shld | Mnemonic::Shrd => {
            let bits = op_bit_width(instr, 0);
            let d = read_op_x86(pe, highlow_relocs, rva, instr, 0);
            let s = read_op_x86(pe, highlow_relocs, rva, instr, 1);
            let cnt = read_op_x86(pe, highlow_relocs, rva, instr, 2);
            let helper = if m == Mnemonic::Shld {
                "rt_shld"
            } else {
                "rt_shrd"
            };
            out.push(format!(
                "{{ uint64_t _r = {helper}{bits}(c, {d}, {s}, {cnt});"
            ));
            write_op_x86(pe, highlow_relocs, rva, instr, 0, "_r", out);
            out.push("}".to_string());
        }
        Mnemonic::Imul => {
            let bits = op_bit_width(instr, 0);
            match instr.op_count() {
                1 => {
                    let s = read_op_x86(pe, highlow_relocs, rva, instr, 0);
                    match bits {
                        8 => out.push(format!(
                            "{{ int16_t _p = (int16_t)(int8_t)(uint8_t)c->rax * (int16_t)(int8_t)(uint8_t)({s}); c->rax = (c->rax & ~0xFFFFULL) | (uint16_t)_p; c->cf = c->of = (_p != (int16_t)(int8_t)(uint8_t)_p); }}"
                        )),
                        16 => out.push(format!(
                            "{{ int32_t _p = (int32_t)(int16_t)(uint16_t)c->rax * (int32_t)(int16_t)(uint16_t)({s}); c->rax = (c->rax & ~0xFFFFULL) | (uint16_t)_p; c->rdx = (c->rdx & ~0xFFFFULL) | (uint16_t)((uint32_t)_p >> 16); c->cf = c->of = (_p != (int32_t)(int16_t)(uint16_t)_p); }}"
                        )),
                        _ => out.push(format!(
                            "{{ int64_t _p = (int64_t)(int32_t)(uint32_t)c->rax * (int64_t)(int32_t)(uint32_t)({s}); c->rax = (uint32_t)_p; c->rdx = (uint32_t)((uint64_t)_p >> 32); c->cf = c->of = (_p != (int64_t)(int32_t)(uint32_t)_p); }}"
                        )),
                    }
                }
                2 => {
                    let a = read_op_x86(pe, highlow_relocs, rva, instr, 0);
                    let b = read_op_x86(pe, highlow_relocs, rva, instr, 1);
                    out.push(format!(
                        "{{ int64_t _p = (int64_t)(int{bits}_t)(uint{bits}_t)({a}) * (int64_t)(int{bits}_t)(uint{bits}_t)({b}); c->cf = c->of = (_p != (int64_t)(int{bits}_t)(uint{bits}_t)_p);"
                    ));
                    write_op_x86(pe, highlow_relocs, rva, instr, 0, "(uint32_t)_p", out);
                    out.push("}".to_string());
                }
                _ => {
                    let a = read_op_x86(pe, highlow_relocs, rva, instr, 1);
                    let b = read_op_x86(pe, highlow_relocs, rva, instr, 2);
                    out.push(format!(
                        "{{ int64_t _p = (int64_t)(int{bits}_t)(uint{bits}_t)({a}) * (int64_t)(int{bits}_t)(uint{bits}_t)({b}); c->cf = c->of = (_p != (int64_t)(int{bits}_t)(uint{bits}_t)_p);"
                    ));
                    write_op_x86(pe, highlow_relocs, rva, instr, 0, "(uint32_t)_p", out);
                    out.push("}".to_string());
                }
            }
        }
        Mnemonic::Mul => {
            let bits = op_bit_width(instr, 0);
            let s = read_op_x86(pe, highlow_relocs, rva, instr, 0);
            match bits {
                8 => out.push(format!(
                    "{{ uint16_t _p = (uint16_t)(uint8_t)c->rax * (uint16_t)(uint8_t)({s}); c->rax = (c->rax & ~0xFFFFULL) | _p; c->cf = c->of = ((_p >> 8) != 0); }}"
                )),
                16 => out.push(format!(
                    "{{ uint32_t _p = (uint32_t)(uint16_t)c->rax * (uint32_t)(uint16_t)({s}); c->rax = (c->rax & ~0xFFFFULL) | (uint16_t)_p; c->rdx = (c->rdx & ~0xFFFFULL) | (uint16_t)(_p >> 16); c->cf = c->of = ((_p >> 16) != 0); }}"
                )),
                _ => out.push(format!(
                    "{{ uint64_t _p = (uint64_t)(uint32_t)c->rax * (uint64_t)(uint32_t)({s}); c->rax = (uint32_t)_p; c->rdx = (uint32_t)(_p >> 32); c->cf = c->of = (c->rdx != 0); }}"
                )),
            }
        }
        // The checks are the x64 lifter's (rt_div* in the SIMD helpers): a zero divisor or a
        // quotient that does not fit is #DE, raised as EXCEPTION_INT_DIVIDE_BY_ZERO or
        // EXCEPTION_INT_OVERFLOW with the division as the context's Eip.
        Mnemonic::Idiv | Mnemonic::Div => {
            let bits = op_bit_width(instr, 0);
            let s = read_op_x86(pe, highlow_relocs, rva, instr, 0);
            let kind = if m == Mnemonic::Idiv { "s" } else { "u" };
            let labels: Vec<u32> = [rva, next_rva]
                .into_iter()
                .filter(|r| fn_insns.contains_key(r))
                .collect();
            let fault = eh::fault_stmt(
                rva,
                &labels,
                "(_de == 1 ? 0xC0000094u : 0xC0000095u)",
                0,
            );
            out.push(format!(
                "{{ unsigned _de = rt_div{bits}{kind}(c, (uint64_t)({s})); if (__builtin_expect(_de != 0, 0)) {fault} }}"
            ));
        }

        // --- Bit operations ---
        Mnemonic::Bsf | Mnemonic::Bsr => {
            let src = read_op_x86(pe, highlow_relocs, rva, instr, 1);
            let op_fn = if m == Mnemonic::Bsf {
                "__builtin_ctz"
            } else {
                "31u - (uint32_t)__builtin_clz"
            };
            out.push(format!(
                "{{ uint32_t _v = (uint32_t)({src}); c->zf = (_v == 0u); if (_v != 0u) {{ uint32_t _r = (uint32_t)({op_fn}(_v));"
            ));
            write_op_x86(pe, highlow_relocs, rva, instr, 0, "_r", out);
            out.push("} }".to_string());
        }
        Mnemonic::Bt | Mnemonic::Bts | Mnemonic::Btr | Mnemonic::Btc => {
            let bits = op_bit_width(instr, 0);
            let b = read_op_x86(pe, highlow_relocs, rva, instr, 1);
            if instr.op0_kind() == OpKind::Memory && instr.op1_kind() == OpKind::Register {
                let addr = mem_addr_x86(pe, highlow_relocs, rva, instr);
                let shift = if bits == 16 { 4u32 } else { 5u32 };
                let bytes = bits / 8;
                let idx_expr = if bits == 16 {
                    format!("(int32_t)(int16_t)(uint16_t)({b})")
                } else {
                    format!("(int32_t)(uint32_t)({b})")
                };
                out.push(format!(
                    "{{ int32_t _idx = {idx_expr}; int32_t _woff = (_idx < 0) ? ~((~_idx) >> {shift}) : (_idx >> {shift}); uint32_t _ea = (uint32_t)(({addr}) + (uint32_t)(_woff * {bytes})); uint32_t _v = rd{bits}_x86(_ea); unsigned _bit = (unsigned)_idx & {}; c->cf = (uint8_t)((_v >> _bit) & 1u);",
                    bits - 1
                ));
                match m {
                    Mnemonic::Bts => out.push(format!(
                        "wr{bits}_x86(_ea, (uint{bits}_t)(_v | (1u << _bit)));"
                    )),
                    Mnemonic::Btr => out.push(format!(
                        "wr{bits}_x86(_ea, (uint{bits}_t)(_v & ~(1u << _bit)));"
                    )),
                    Mnemonic::Btc => out.push(format!(
                        "wr{bits}_x86(_ea, (uint{bits}_t)(_v ^ (1u << _bit)));"
                    )),
                    _ => {}
                }
                out.push("}".to_string());
            } else {
                let a = read_op_x86(pe, highlow_relocs, rva, instr, 0);
                out.push(format!(
                    "{{ uint32_t _v = (uint32_t)({a}); unsigned _bit = (unsigned)({b}) & {}; c->cf = (uint8_t)((_v >> _bit) & 1u);",
                    bits - 1
                ));
                match m {
                    Mnemonic::Bts => {
                        write_op_x86(
                            pe,
                            highlow_relocs,
                            rva,
                            instr,
                            0,
                            "(_v | (1u << _bit))",
                            out,
                        );
                    }
                    Mnemonic::Btr => {
                        write_op_x86(
                            pe,
                            highlow_relocs,
                            rva,
                            instr,
                            0,
                            "(_v & ~(1u << _bit))",
                            out,
                        );
                    }
                    Mnemonic::Btc => {
                        write_op_x86(
                            pe,
                            highlow_relocs,
                            rva,
                            instr,
                            0,
                            "(_v ^ (1u << _bit))",
                            out,
                        );
                    }
                    _ => {}
                }
                out.push("}".to_string());
            }
        }

        // --- Odds and ends that CPUID or compilers make reachable ---
        Mnemonic::Cmc => out.push("c->cf ^= 1;".to_string()),
        Mnemonic::Xgetbv => out.push("rt_x86_xgetbv(c);".to_string()),
        // Guest threads run on host threads, so a fence must order the host's memory accesses
        // too. Prefetches and the spin-wait hint have no effect to model.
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
        Mnemonic::Movnti => {
            let src = read_op_x86(pe, highlow_relocs, rva, instr, 1);
            write_op_x86(pe, highlow_relocs, rva, instr, 0, &src, out);
        }
        // __fastfail and __int2c: the guest asks to stop.
        Mnemonic::Int if matches!(instr.immediate8(), 0x29 | 0x2c) => {
            out.push(format!(
                "rt_trap(\"x86 guest int 0x{:02x} at RVA 0x{rva:x}\");",
                instr.immediate8()
            ));
        }
        // Only the 32-bit form; the 16-bit one (operand-size prefix) pushes 2-byte frame
        // pointers and falls through to a trap.
        Mnemonic::Enter if instr.code() == Code::Enterd_imm16_imm8 => emit_enter_x86(instr, out),
        // AAM and AAD set SF, ZF and PF from AL; OF, AF and CF are undefined and kept.
        Mnemonic::Aam => {
            let base = instr.immediate8();
            if base == 0 {
                out.push(format!(
                    "rt_trap(\"x86 guest divide error (aam 0) at RVA 0x{rva:x}\");"
                ));
            } else {
                out.push(format!(
                    "{{ uint8_t _al = (uint8_t)c->rax; uint8_t _r = (uint8_t)(_al % {base}u), _cf = c->cf, _of = c->of; c->rax = (c->rax & ~0xFFFFULL) | ((uint64_t)(_al / {base}u) << 8) | _r; (void)rt_logic8(c, _r); c->cf = _cf; c->of = _of; }}"
                ));
            }
        }
        Mnemonic::Aad => {
            let base = instr.immediate8();
            out.push(format!(
                "{{ uint8_t _r = (uint8_t)((uint8_t)c->rax + (uint8_t)(c->rax >> 8) * {base}u); uint8_t _cf = c->cf, _of = c->of; c->rax = (c->rax & ~0xFFFFULL) | _r; (void)rt_logic8(c, _r); c->cf = _cf; c->of = _of; }}"
            ));
        }
        Mnemonic::Salc => out.push(
            "c->rax = (c->rax & ~0xFFULL) | (c->cf ? 0xFFu : 0u);".to_string(),
        ),

        // --- Flags & String ops ---
        Mnemonic::Cld => out.push("c->df = 0;".to_string()),
        Mnemonic::Std => out.push("c->df = 1;".to_string()),
        Mnemonic::Clc => out.push("c->cf = 0;".to_string()),
        Mnemonic::Stc => out.push("c->cf = 1;".to_string()),
        Mnemonic::Movsb | Mnemonic::Movsw | Mnemonic::Movsd if is_string_op(instr) => {
            let sz = match m {
                Mnemonic::Movsb => 1u32,
                Mnemonic::Movsw => 2u32,
                _ => 4u32,
            };
            let bits = sz * 8;
            let step = format!(
                "wr{bits}_x86((uint32_t)c->rdi, rd{bits}_x86((uint32_t)c->rsi)); c->rsi = (uint32_t)(c->rsi + (c->df ? -{sz} : {sz})); c->rdi = (uint32_t)(c->rdi + (c->df ? -{sz} : {sz}));"
            );
            if instr.has_rep_prefix() {
                out.push(format!(
                    "while ((uint32_t)c->rcx) {{ {step} c->rcx = (uint32_t)(c->rcx - 1u); }}"
                ));
            } else {
                out.push(step);
            }
        }
        Mnemonic::Stosb | Mnemonic::Stosw | Mnemonic::Stosd => {
            let sz = match m {
                Mnemonic::Stosb => 1u32,
                Mnemonic::Stosw => 2u32,
                _ => 4u32,
            };
            let bits = sz * 8;
            let step = format!(
                "wr{bits}_x86((uint32_t)c->rdi, (uint{bits}_t)c->rax); c->rdi = (uint32_t)(c->rdi + (c->df ? -{sz} : {sz}));"
            );
            if instr.has_rep_prefix() {
                out.push(format!(
                    "while ((uint32_t)c->rcx) {{ {step} c->rcx = (uint32_t)(c->rcx - 1u); }}"
                ));
            } else {
                out.push(step);
            }
        }

        Mnemonic::Lodsb
        | Mnemonic::Lodsw
        | Mnemonic::Lodsd
        | Mnemonic::Scasb
        | Mnemonic::Scasw
        | Mnemonic::Scasd
        | Mnemonic::Cmpsb
        | Mnemonic::Cmpsw
        | Mnemonic::Cmpsd
            if is_string_op(instr) =>
        {
            emit_string_scan_x86(instr, out);
        }

        // --- Conditional move & setcc ---
        _ if is_cmov(m) => {
            let cond = cond_expr(instr.condition_code());
            let src = read_op_x86(pe, highlow_relocs, rva, instr, 1);
            out.push(format!("if ({cond}) {{"));
            write_op_x86(pe, highlow_relocs, rva, instr, 0, &src, out);
            out.push("}".to_string());
        }
        _ if is_setcc(m) => {
            let cond = cond_expr(instr.condition_code());
            write_op_x86(
                pe,
                highlow_relocs,
                rva,
                instr,
                0,
                &format!("(({cond}) ? 1u : 0u)"),
                out,
            );
        }

        // --- Control flow ---
        Mnemonic::Loop | Mnemonic::Loope | Mnemonic::Loopne => {
            if let Some(t) = va_to_rva(pe, instr.near_branch32()) {
                out.push("c->rcx = (uint32_t)(c->rcx - 1u);".to_string());
                let cond = match m {
                    Mnemonic::Loope => "((uint32_t)c->rcx != 0u && c->zf)",
                    Mnemonic::Loopne => "((uint32_t)c->rcx != 0u && !c->zf)",
                    _ => "((uint32_t)c->rcx != 0u)",
                };
                emit_cond_x86(rva_offset, t, cond, fn_insns, known_funcs, out);
            }
        }
        Mnemonic::Jecxz => {
            if let Some(t) = va_to_rva(pe, instr.near_branch32()) {
                emit_cond_x86(
                    rva_offset,
                    t,
                    "((uint32_t)c->rcx == 0u)",
                    fn_insns,
                    known_funcs,
                    out,
                );
            }
        }
        _ if instr.flow_control() == FlowControl::ConditionalBranch => {
            let cond = cond_expr(instr.condition_code());
            if let Some(t) = va_to_rva(pe, instr.near_branch32()) {
                emit_cond_x86(rva_offset, t, cond, fn_insns, known_funcs, out);
            }
        }
        // Far jumps and calls (to a segment:offset pointer) never occur in flat Win32 code; they
        // show up when data is decoded as code.
        Mnemonic::Jmp | Mnemonic::Call
            if matches!(
                instr.op0_kind(),
                OpKind::FarBranch16 | OpKind::FarBranch32
            ) || (instr.op0_kind() == OpKind::Memory && instr.memory_size().size() > 4) =>
        {
            out.push(format!(
                "rt_trap(\"unsupported x86 instruction at RVA 0x{rva:x}: {instr}\");"
            ));
        }
        Mnemonic::Jmp => {
            if instr.op0_kind() == OpKind::NearBranch32 {
                if let Some(t) = va_to_rva(pe, instr.near_branch32()) {
                    if fn_insns.contains_key(&t) {
                        out.push(format!("goto L_{t:x};"));
                    } else if let Some(imp) = iat_thunks.get(&t) {
                        out.push("c->rsp = (uint32_t)(c->rsp + 4u);".to_string());
                        out.push(import_call(imp, TAIL_RET));
                        out.push("return;".to_string());
                    } else if known_funcs.contains(&t) {
                        let combined = rva_offset.saturating_add(t);
                        out.push(format!("fn_{combined:x}(c); return;"));
                    } else {
                        out.push(format!("rt_trap(\"x86 unresolved jmp target 0x{t:x}\");"));
                    }
                }
            } else if instr.op0_kind() == OpKind::Memory {
                if let Some(iat_rva) = abs_mem_rva(pe, instr)
                    && let Some(imp) = iat_lowerings.get(&iat_rva)
                {
                    out.push("c->rsp = (uint32_t)(c->rsp + 4u);".to_string());
                    out.push(import_call(imp, TAIL_RET));
                    out.push("return;".to_string());
                    return Ok(());
                }
                let target = read_op_x86(pe, highlow_relocs, rva, instr, 0);
                emit_indirect_jmp_x86(&target, switch_targets, fn_insns, out);
            } else {
                let target = read_op_x86(pe, highlow_relocs, rva, instr, 0);
                emit_indirect_jmp_x86(&target, switch_targets, fn_insns, out);
            }
        }
        Mnemonic::Call => {
            if instr.op0_kind() == OpKind::NearBranch32 {
                if let Some(t) = va_to_rva(pe, instr.near_branch32()) {
                    if let Some(imp) = iat_thunks.get(&t) {
                        out.push(import_call(imp, &format!("_mod_va + 0x{next_rva:x}u")));
                    } else if known_funcs.contains(&t) {
                        let combined = rva_offset.saturating_add(t);
                        out.push(format!(
                            "c->rsp = (uint32_t)(c->rsp - 4u); wr32_x86((uint32_t)c->rsp, _mod_va + 0x{next_rva:x}u); fn_{combined:x}(c);"
                        ));
                    } else {
                        out.push(format!("rt_trap(\"x86 unresolved call target 0x{t:x}\");"));
                    }
                }
            } else if instr.op0_kind() == OpKind::Memory {
                if let Some(iat_rva) = abs_mem_rva(pe, instr)
                    && let Some(imp) = iat_lowerings.get(&iat_rva)
                {
                    out.push(import_call(imp, &format!("_mod_va + 0x{next_rva:x}u")));
                    return Ok(());
                }
                let target = read_op_x86(pe, highlow_relocs, rva, instr, 0);
                emit_indirect_call_x86(&target, next_rva, out);
            } else {
                let target = read_op_x86(pe, highlow_relocs, rva, instr, 0);
                emit_indirect_call_x86(&target, next_rva, out);
            }
        }
        Mnemonic::Ret => {
            if instr.op_count() == 1 && instr.op0_kind() == OpKind::Immediate16 {
                let imm = instr.immediate16();
                out.push(format!(
                    "c->rsp = (uint32_t)(c->rsp + {}u); return;",
                    4 + usize::from(imm)
                ));
            } else if loads_esp_from_register(fn_insns, rva) {
                // GCC's __builtin_eh_return: esp was just loaded from a register and the return
                // address rewritten, so this returns to a landing pad in a live frame.
                out.push("{ uint32_t _t = rd32_x86((uint32_t)c->rsp); c->rsp = (uint32_t)(c->rsp + 4u); rt_eh_x86_return_to(c, _t); return; }".to_string());
            } else {
                out.push("c->rsp = (uint32_t)(c->rsp + 4u); return;".to_string());
            }
        }

        _ => {
            if !lift_shared_x86(pe, highlow_relocs, rva, instr, out) {
                out.push(format!(
                    "rt_trap(\"unsupported x86 instruction at RVA 0x{rva:x}: {instr}\");"
                ));
            }
        }
    }
    Ok(())
}

/// Whether the instruction right before `rva` is `mov esp, reg` with a register other than
/// ebp: the epilog of a function that returns through __builtin_eh_return. Ordinary epilogs
/// restore esp from ebp, or pop registers last.
fn loads_esp_from_register(insns: &BTreeMap<u32, Instruction>, rva: u32) -> bool {
    insns.range(..rva).next_back().is_some_and(|(&prev, i)| {
        prev.saturating_add(i.len() as u32) == rva
            && matches!(i.code(), Code::Mov_r32_rm32 | Code::Mov_rm32_r32)
            && i.op0_kind() == OpKind::Register
            && i.op0_register() == Register::ESP
            && i.op1_kind() == OpKind::Register
            && i.op1_register() != Register::EBP
    })
}

/// ENTER size, level: pushes EBP, copies `level - 1` frame pointers from the enclosing frame,
/// pushes the new frame pointer, points EBP at it and reserves `size` bytes. The level is taken
/// modulo 32, as on the CPU.
fn emit_enter_x86(instr: &Instruction, out: &mut Vec<String>) {
    let size = instr.immediate16();
    let level = instr.immediate8_2nd() & 31;
    let mut s = String::from(
        "{ c->rsp = (uint32_t)(c->rsp - 4u); wr32_x86((uint32_t)c->rsp, (uint32_t)c->rbp); uint32_t _frame = (uint32_t)c->rsp;",
    );
    if level > 0 {
        s.push_str(&format!(
            " for (unsigned _i = 1; _i < {level}u; _i++) {{ c->rbp = (uint32_t)(c->rbp - 4u); c->rsp = (uint32_t)(c->rsp - 4u); wr32_x86((uint32_t)c->rsp, rd32_x86((uint32_t)c->rbp)); }} c->rsp = (uint32_t)(c->rsp - 4u); wr32_x86((uint32_t)c->rsp, _frame);"
        ));
    }
    s.push_str(&format!(
        " c->rbp = _frame; c->rsp = (uint32_t)(c->rsp - {size}u); }}"
    ));
    out.push(s);
}

/// LODS, SCAS and CMPS in all sizes, with REP / REPE / REPNE and the direction flag.
fn emit_string_scan_x86(instr: &Instruction, out: &mut Vec<String>) {
    let (sz, acc) = match instr.mnemonic() {
        Mnemonic::Lodsb | Mnemonic::Scasb | Mnemonic::Cmpsb => (1u32, Register::AL),
        Mnemonic::Lodsw | Mnemonic::Scasw | Mnemonic::Cmpsw => (2, Register::AX),
        _ => (4, Register::EAX),
    };
    let bits = sz * 8;
    let step_si = format!("c->rsi = (uint32_t)(c->rsi + (c->df ? -{sz} : {sz}));");
    let step_di = format!("c->rdi = (uint32_t)(c->rdi + (c->df ? -{sz} : {sz}));");
    let (step, compares) = match instr.mnemonic() {
        Mnemonic::Lodsb | Mnemonic::Lodsw | Mnemonic::Lodsd => {
            let mut w = Vec::new();
            write_reg_x86(acc, &format!("rd{bits}_x86((uint32_t)c->rsi)"), &mut w);
            (format!("{} {step_si}", w.join(" ")), false)
        }
        Mnemonic::Scasb | Mnemonic::Scasw | Mnemonic::Scasd => (
            format!(
                "(void)rt_sub{bits}(c, {}, rd{bits}_x86((uint32_t)c->rdi)); {step_di}",
                read_reg_x86(acc)
            ),
            true,
        ),
        _ => (
            format!(
                "(void)rt_sub{bits}(c, rd{bits}_x86((uint32_t)c->rsi), rd{bits}_x86((uint32_t)c->rdi)); {step_si} {step_di}"
            ),
            true,
        ),
    };
    let stop = if !compares {
        ""
    } else if instr.has_repne_prefix() {
        " if (c->zf) break;"
    } else {
        " if (!c->zf) break;"
    };
    if instr.has_rep_prefix() || instr.has_repne_prefix() {
        out.push(format!(
            "while ((uint32_t)c->rcx) {{ {step} c->rcx = (uint32_t)(c->rcx - 1u);{stop} }}"
        ));
    } else {
        out.push(step);
    }
}

/// x86 guests for the shared vector, x87 and bit-manipulation lifting: guest addresses index
/// the 32-bit arena, so every host access goes through `rt_x86_ptr`, which checks the bounds.
struct X86Guest<'a> {
    pe: &'a PeFile,
    highlow_relocs: &'a BTreeSet<u32>,
    rva: u32,
}

impl Guest for X86Guest<'_> {
    fn mem_addr(&self, instr: &Instruction) -> String {
        mem_addr_x86(self.pe, self.highlow_relocs, self.rva, instr)
    }
    fn host(&self, addr: &str, bytes: usize) -> String {
        format!("(uint64_t)(uintptr_t)rt_x86_ptr((uint32_t)({addr}), {bytes})")
    }
    fn read_op(&self, instr: &Instruction, op: u32) -> String {
        read_op_x86(self.pe, self.highlow_relocs, self.rva, instr, op)
    }
    fn write_op(&self, instr: &Instruction, op: u32, val: &str, out: &mut Vec<String>) {
        write_op_x86(self.pe, self.highlow_relocs, self.rva, instr, op, val, out)
    }
    fn op_bit_width(&self, instr: &Instruction, op: u32) -> u32 {
        op_bit_width(instr, op)
    }
    fn vsib_base(&self, instr: &Instruction) -> String {
        mem_addr_parts_x86(self.pe, self.highlow_relocs, self.rva, instr, false)
    }
    fn legacy_elsewhere(&self, _name: &str) -> bool {
        false
    }
    // shortcut: AVX, AVX2, FMA and F16C are not lifted for x86 guests and rt_x86_cpuid does not
    // report them; allow VEX here (and report AVX and XSAVE) once x86 tests cover the VEX forms.
    fn lifts_vex(&self) -> bool {
        false
    }
    fn x87_wide(&self) -> bool {
        true
    }
    fn x87_trap(&self) -> &'static str {
        "unsupported x86 instruction at RVA"
    }
}

/// The scalar instructions of `x64/bitops.rs` that x86 guests use. The rest of that module
/// (CMPXCHG8B, LAHF/SAHF, FXSAVE/XSAVE) is lifted by x86.rs itself or not at all.
fn shared_bitop(m: Mnemonic) -> bool {
    matches!(
        m,
        Mnemonic::Popcnt
            | Mnemonic::Tzcnt
            | Mnemonic::Lzcnt
            | Mnemonic::Andn
            | Mnemonic::Bextr
            | Mnemonic::Blsi
            | Mnemonic::Blsmsk
            | Mnemonic::Blsr
            | Mnemonic::Bzhi
            | Mnemonic::Mulx
            | Mnemonic::Pdep
            | Mnemonic::Pext
            | Mnemonic::Rorx
            | Mnemonic::Sarx
            | Mnemonic::Shlx
            | Mnemonic::Shrx
            | Mnemonic::Adcx
            | Mnemonic::Adox
            | Mnemonic::Crc32
            | Mnemonic::Movbe
            | Mnemonic::Rcl
            | Mnemonic::Rcr
    )
}

/// Lifts the SSE, x87 and bit-manipulation instructions, mostly through the code shared with
/// the x64 lifter. Returns false for anything else (the caller emits a runtime trap).
fn lift_shared_x86(
    pe: &PeFile,
    highlow_relocs: &BTreeSet<u32>,
    rva: u32,
    instr: &Instruction,
    out: &mut Vec<String>,
) -> bool {
    let g = X86Guest {
        pe,
        highlow_relocs,
        rva,
    };
    let m = instr.mnemonic();
    if (shared_bitop(m) && bitops::lift_bitops(&g, instr, out))
        || simd::lift_vector(&g, instr, out)
        || x87::lift_x87(&g, rva, instr, out)
    {
        return true;
    }
    let line = match m {
        Mnemonic::Fxtract => "rt_x87l_fxtract();".to_string(),
        // FSAVE stores the environment and ST0-ST7 (10 bytes each), then initializes the FPU
        // like FNINIT; FRSTOR loads both back.
        Mnemonic::Fnsave | Mnemonic::Fsave | Mnemonic::Frstor => {
            let env = if instr.memory_size() == MemorySize::FpuState94 {
                14
            } else {
                28
            };
            let ptr = g.host(&g.mem_addr(instr), env + 80);
            if m == Mnemonic::Frstor {
                format!(
                    "{{ uint64_t _a = {ptr}; rt_x87_fldenv(_a, {env}); for (int _i = 0; _i < 8; _i++) RT_ST(_i) = rt_x87l_from80(_a + {env} + 10 * _i); }}"
                )
            } else {
                format!(
                    "{{ uint64_t _a = {ptr}; rt_x87_fnstenv(_a, {env}); for (int _i = 0; _i < 8; _i++) rt_x87l_to80(_a + {env} + 10 * _i, RT_ST(_i)); rt_x87_top = 0; rt_x87_sw = 0; rt_x87_fpcw = 0x037F; }}"
                )
            }
        }
        Mnemonic::Fxsave => format!("rt_x86_fxsave(c, {});", g.mem_addr(instr)),
        Mnemonic::Fxrstor => format!("rt_x86_fxrstor(c, {});", g.mem_addr(instr)),
        _ => return false,
    };
    out.push(line);
    true
}

fn emit_cond_x86(
    rva_offset: u32,
    t: u32,
    cond: &str,
    fn_insns: &BTreeMap<u32, Instruction>,
    known_funcs: &BTreeSet<u32>,
    out: &mut Vec<String>,
) {
    if fn_insns.contains_key(&t) {
        out.push(format!("if ({cond}) goto L_{t:x};"));
    } else if known_funcs.contains(&t) {
        let combined = rva_offset.saturating_add(t);
        out.push(format!("if ({cond}) {{ fn_{combined:x}(c); return; }}"));
    } else {
        out.push(format!(
            "if ({cond}) rt_trap(\"x86 unresolved branch target 0x{t:x}\");"
        ));
    }
}

/// An indirect call may land on an API sentinel whose adapter leaves stdcall arguments on the
/// stack (`rt_x86_import_pop` knows each sentinel's count), so the call site pops them.
fn emit_indirect_call_x86(target: &str, next_rva: u32, out: &mut Vec<String>) {
    let ret = format!("(uint32_t)(_mod_va + 0x{next_rva:x}u)");
    out.push(format!(
        "{{ uint32_t _t = (uint32_t)({target}); uint32_t _pop = rt_x86_import_pop(_t); rt_call_indirect(c, _t, {ret}); c->rsp = (uint32_t)(c->rsp + _pop); }}"
    ));
}

fn emit_indirect_jmp_x86(
    target: &str,
    switch_targets: &BTreeSet<u32>,
    fn_insns: &BTreeMap<u32, Instruction>,
    out: &mut Vec<String>,
) {
    let locals: Vec<u32> = switch_targets
        .iter()
        .copied()
        .filter(|r| fn_insns.contains_key(r))
        .collect();
    out.push(format!("{{ uint32_t _jt = (uint32_t)({target});"));
    if !locals.is_empty() {
        out.push(
            "if (_jt >= _mod_va && _jt < g_x86_img_va + (uint32_t)g_pe_image_size) {".to_string(),
        );
        out.push("switch (_jt - _mod_va) {".to_string());
        for r in locals {
            out.push(format!("case 0x{r:x}u: goto L_{r:x};"));
        }
        out.push("default: break; } }".to_string());
    }
    out.push(
        "uint32_t _pop = rt_x86_import_pop(_jt); rt_tail_indirect(c, _jt); c->rsp = (uint32_t)(c->rsp + _pop); return; }"
            .to_string(),
    );
}

/// Extra argument bytes the call site pops after calling `imp`'s adapter.
/// `None` means a stdcall import whose argument count is unknown.
fn import_extra_pop(imp: &ResolvedImport) -> Option<u32> {
    rosettost_ir::x86_import_extra_pop(&imp.dll, &imp.symbol, &imp.lowering_symbol, imp.is_stub)
}

/// The guest return address of a tail jump to an import, after its return slot was popped.
const TAIL_RET: &str = "rd32_x86((uint32_t)c->rsp - 4u)";

/// C statement for a direct call to an import's x86 adapter, popping stdcall arguments the
/// adapter leaves on the stack. The exception lowerings get the guest return address `ret`
/// (a C expression), which a call to an API does not push.
fn import_call(imp: &ResolvedImport, ret: &str) -> String {
    let call = import_call_stmt(imp);
    if rosettost_ir::eh_needs_return_address(&imp.lowering_symbol) {
        format!("rt_eh_ret = {ret}; {call}")
    } else {
        call
    }
}

fn import_call_stmt(imp: &ResolvedImport) -> String {
    let sym = &imp.lowering_symbol;
    // setjmp is emitted in place: the native setjmp has to run in this lifted function's own
    // frame, so a later longjmp can return into it. _setjmp3 is cdecl, so nothing is popped.
    if sym == rosettost_ir::CRT_SETJMP_SYMBOL {
        return "{ jmp_buf *_jb = rt_sj_prepare(c, &_sjf); if (_setjmp(*_jb)) {} }".to_string();
    }
    match import_extra_pop(imp) {
        Some(0) => format!("x86_{sym}(c);"),
        Some(n) => format!("x86_{sym}(c); c->rsp = (uint32_t)(c->rsp + {n}u);"),
        None => {
            let name: String = format!("{}!{}", imp.dll, imp.symbol)
                .chars()
                .filter(|ch| ch.is_ascii_graphic() && *ch != '"' && *ch != '\\')
                .collect();
            format!("rt_trap(\"x86 stdcall import {name} has an unknown argument count\");")
        }
    }
}

fn emit_binop_x86(
    pe: &PeFile,
    highlow_relocs: &BTreeSet<u32>,
    rva: u32,
    instr: &Instruction,
    op: &str,
    out: &mut Vec<String>,
) {
    let bits = op_bit_width(instr, 0);
    let a = read_op_x86(pe, highlow_relocs, rva, instr, 0);
    let b = read_op_x86(pe, highlow_relocs, rva, instr, 1);
    out.push(format!("{{ uint64_t _r = rt_{op}{bits}(c, {a}, {b});"));
    write_op_x86(pe, highlow_relocs, rva, instr, 0, "_r", out);
    out.push("}".to_string());
}

fn emit_logic_x86(
    pe: &PeFile,
    highlow_relocs: &BTreeSet<u32>,
    rva: u32,
    instr: &Instruction,
    sym: &str,
    out: &mut Vec<String>,
) {
    let bits = op_bit_width(instr, 0);
    let a = read_op_x86(pe, highlow_relocs, rva, instr, 0);
    let b = read_op_x86(pe, highlow_relocs, rva, instr, 1);
    out.push(format!(
        "{{ uint64_t _r = rt_logic{bits}(c, ({a}) {sym} ({b}));"
    ));
    write_op_x86(pe, highlow_relocs, rva, instr, 0, "_r", out);
    out.push("}".to_string());
}

fn emit_shift_x86(
    pe: &PeFile,
    highlow_relocs: &BTreeSet<u32>,
    rva: u32,
    instr: &Instruction,
    op: &str,
    out: &mut Vec<String>,
) {
    let bits = op_bit_width(instr, 0);
    let a = read_op_x86(pe, highlow_relocs, rva, instr, 0);
    let cnt = read_op_x86(pe, highlow_relocs, rva, instr, 1);
    out.push(format!("{{ uint64_t _r = rt_{op}{bits}(c, {a}, {cnt});"));
    write_op_x86(pe, highlow_relocs, rva, instr, 0, "_r", out);
    out.push("}".to_string());
}

fn imm_byte_size(instr: &Instruction) -> u32 {
    let mut total = 0u32;
    for op in 0..instr.op_count() {
        total += match instr.op_kind(op) {
            OpKind::Immediate8
            | OpKind::Immediate8_2nd
            | OpKind::Immediate8to16
            | OpKind::Immediate8to32
            | OpKind::Immediate8to64 => 1,
            OpKind::Immediate16 => 2,
            OpKind::Immediate32 | OpKind::Immediate32to64 => 4,
            OpKind::Immediate64 => 8,
            _ => 0,
        };
    }
    total
}

fn has_disp_reloc(relocs: &BTreeSet<u32>, rva: u32, instr: &Instruction) -> bool {
    if instr.memory_displ_size() != 4 {
        return false;
    }
    let imm_sz = imm_byte_size(instr);
    let len = instr.len() as u32;
    if len < imm_sz + 4 {
        return false;
    }
    relocs.contains(&rva.saturating_add(len - imm_sz - 4))
}

fn has_imm32_reloc(relocs: &BTreeSet<u32>, rva: u32, instr: &Instruction) -> bool {
    let len = instr.len() as u32;
    if len < 4 {
        return false;
    }
    relocs.contains(&rva.saturating_add(len - 4))
}

fn op_bit_width(instr: &Instruction, op: u32) -> u32 {
    match instr.op_kind(op) {
        OpKind::Register => (instr.op_register(op).size() * 8) as u32,
        OpKind::Memory => (instr.memory_size().size() * 8).max(8) as u32,
        OpKind::Immediate8 | OpKind::Immediate8_2nd => 8,
        OpKind::Immediate16 => 16,
        _ => 32,
    }
}

fn sign_extend_32(expr: &str, bits: u32) -> String {
    match bits {
        8 => format!("(uint32_t)(int32_t)(int8_t)({expr})"),
        16 => format!("(uint32_t)(int32_t)(int16_t)({expr})"),
        _ => format!("(uint32_t)({expr})"),
    }
}

fn mem_addr_x86(
    pe: &PeFile,
    highlow_relocs: &BTreeSet<u32>,
    rva: u32,
    instr: &Instruction,
) -> String {
    mem_addr_parts_x86(pe, highlow_relocs, rva, instr, true)
}

/// The memory operand's address, or with `with_index` false its base and displacement only
/// (the VSIB base of a gather).
fn mem_addr_parts_x86(
    pe: &PeFile,
    highlow_relocs: &BTreeSet<u32>,
    rva: u32,
    instr: &Instruction,
    with_index: bool,
) -> String {
    let mut parts: Vec<String> = Vec::new();
    let base = instr.memory_base();
    if base != Register::None {
        parts.push(read_reg_x86(base));
    }
    let idx = instr.memory_index();
    if with_index && idx != Register::None {
        let scale = instr.memory_index_scale();
        if scale > 1 {
            parts.push(format!("({} * {scale}u)", read_reg_x86(idx)));
        } else {
            parts.push(read_reg_x86(idx));
        }
    }
    let disp = instr.memory_displacement32();
    if disp != 0 || parts.is_empty() {
        // Relocate absolute image displacements only when backed by a PE HIGHLOW relocation.
        if has_disp_reloc(highlow_relocs, rva, instr)
            && let Some(target_rva) = va_to_rva(pe, disp)
        {
            parts.push(format!("(_mod_va + 0x{target_rva:x}u)"));
        } else {
            parts.push(format!("0x{disp:x}u"));
        }
    }
    if instr.segment_prefix() == Register::FS {
        return format!("(uint32_t)(RT_X86_TEB_VA + ({}))", parts.join(" + "));
    }
    format!("(uint32_t)({})", parts.join(" + "))
}

fn read_op_x86(
    pe: &PeFile,
    highlow_relocs: &BTreeSet<u32>,
    rva: u32,
    instr: &Instruction,
    op: u32,
) -> String {
    match instr.op_kind(op) {
        OpKind::Register => read_reg_x86(instr.op_register(op)),
        OpKind::Memory => {
            let addr = mem_addr_x86(pe, highlow_relocs, rva, instr);
            let bits = op_bit_width(instr, op);
            format!("rd{bits}_x86({addr})")
        }
        OpKind::Immediate8 => format!("0x{:x}u", instr.immediate8()),
        OpKind::Immediate8_2nd => format!("0x{:x}u", instr.immediate8_2nd()),
        OpKind::Immediate16 => format!("0x{:x}u", instr.immediate16()),
        OpKind::Immediate32 => {
            let v = instr.immediate32();
            if has_imm32_reloc(highlow_relocs, rva, instr)
                && let Some(target_rva) = va_to_rva(pe, v)
            {
                format!("(_mod_va + 0x{target_rva:x}u)")
            } else {
                format!("0x{v:x}u")
            }
        }
        OpKind::Immediate8to16 => format!("0x{:x}u", instr.immediate8to16() as u16),
        OpKind::Immediate8to32 => format!("0x{:x}u", instr.immediate8to32() as u32),
        _ => "0u".to_string(),
    }
}

fn write_op_x86(
    pe: &PeFile,
    highlow_relocs: &BTreeSet<u32>,
    rva: u32,
    instr: &Instruction,
    op: u32,
    val: &str,
    out: &mut Vec<String>,
) {
    match instr.op_kind(op) {
        OpKind::Register => write_reg_x86(instr.op_register(op), val, out),
        OpKind::Memory => {
            let addr = mem_addr_x86(pe, highlow_relocs, rva, instr);
            let bits = op_bit_width(instr, op);
            out.push(format!("wr{bits}_x86({addr}, (uint{bits}_t)({val}));"));
        }
        _ => {}
    }
}

fn reg_field_x86(reg: Register) -> (&'static str, u8) {
    // kind: 0 = Low32, 1 = Low16, 2 = Low8, 3 = High8
    match reg {
        Register::EAX => ("rax", 0),
        Register::AX => ("rax", 1),
        Register::AL => ("rax", 2),
        Register::AH => ("rax", 3),
        Register::ECX => ("rcx", 0),
        Register::CX => ("rcx", 1),
        Register::CL => ("rcx", 2),
        Register::CH => ("rcx", 3),
        Register::EDX => ("rdx", 0),
        Register::DX => ("rdx", 1),
        Register::DL => ("rdx", 2),
        Register::DH => ("rdx", 3),
        Register::EBX => ("rbx", 0),
        Register::BX => ("rbx", 1),
        Register::BL => ("rbx", 2),
        Register::BH => ("rbx", 3),
        Register::ESP => ("rsp", 0),
        Register::SP => ("rsp", 1),
        Register::EBP => ("rbp", 0),
        Register::BP => ("rbp", 1),
        Register::ESI => ("rsi", 0),
        Register::SI => ("rsi", 1),
        Register::EDI => ("rdi", 0),
        Register::DI => ("rdi", 1),
        _ => ("rax", 0),
    }
}

fn read_reg_x86(reg: Register) -> String {
    let (f, k) = reg_field_x86(reg);
    match k {
        0 => format!("((uint32_t)c->{f})"),
        1 => format!("((uint32_t)(uint16_t)c->{f})"),
        2 => format!("((uint32_t)(uint8_t)c->{f})"),
        _ => format!("((uint32_t)(uint8_t)(c->{f} >> 8))"),
    }
}

fn write_reg_x86(reg: Register, val: &str, out: &mut Vec<String>) {
    let (f, k) = reg_field_x86(reg);
    match k {
        0 => out.push(format!("c->{f} = (uint64_t)(uint32_t)({val});")),
        1 => out.push(format!(
            "c->{f} = (c->{f} & ~0xFFFFULL) | (uint64_t)(uint16_t)({val});"
        )),
        2 => out.push(format!(
            "c->{f} = (c->{f} & ~0xFFULL) | (uint64_t)(uint8_t)({val});"
        )),
        _ => out.push(format!(
            "c->{f} = (c->{f} & ~0xFF00ULL) | (((uint64_t)(uint8_t)({val})) << 8);"
        )),
    }
}

fn cond_expr(cc: ConditionCode) -> &'static str {
    match cc {
        ConditionCode::e => "(c->zf != 0)",
        ConditionCode::ne => "(c->zf == 0)",
        ConditionCode::b => "(c->cf != 0)",
        ConditionCode::ae => "(c->cf == 0)",
        ConditionCode::be => "(c->cf != 0 || c->zf != 0)",
        ConditionCode::a => "(c->cf == 0 && c->zf == 0)",
        ConditionCode::l => "(c->sf != c->of)",
        ConditionCode::ge => "(c->sf == c->of)",
        ConditionCode::le => "(c->zf != 0 || c->sf != c->of)",
        ConditionCode::g => "(c->zf == 0 && c->sf == c->of)",
        ConditionCode::s => "(c->sf != 0)",
        ConditionCode::ns => "(c->sf == 0)",
        ConditionCode::o => "(c->of != 0)",
        ConditionCode::no => "(c->of == 0)",
        ConditionCode::p => "(c->pf != 0)",
        ConditionCode::np => "(c->pf == 0)",
        _ => "0",
    }
}

/// True for the string-instruction forms (MOVS/CMPS/SCAS/LODS/STOS), as opposed to the SSE
/// MOVSD/CMPSD that share their mnemonics. SCAS and LODS name the accumulator first.
fn is_string_op(instr: &Instruction) -> bool {
    instr.op_count() == 0
        || (0..instr.op_count()).any(|op| {
            matches!(
                instr.op_kind(op),
                OpKind::MemorySegDI
                    | OpKind::MemorySegSI
                    | OpKind::MemoryESDI
                    | OpKind::MemoryESEDI
                    | OpKind::MemorySegEDI
                    | OpKind::MemorySegESI
            )
        })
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

#[cfg(test)]
mod tests {
    use super::*;

    /// A minimal PE32 image with one executable section holding `code` at RVA 0x1000.
    fn pe32_with_code(code: &[u8]) -> PeFile {
        let mut img = vec![0u8; 0x400];
        img[0] = b'M';
        img[1] = b'Z';
        img[0x3c] = 0x80;
        img[0x80..0x84].copy_from_slice(b"PE\0\0");
        let coff = 0x84;
        img[coff..coff + 2].copy_from_slice(&0x14cu16.to_le_bytes());
        img[coff + 2..coff + 4].copy_from_slice(&1u16.to_le_bytes());
        img[coff + 16..coff + 18].copy_from_slice(&224u16.to_le_bytes());
        img[coff + 18..coff + 20].copy_from_slice(&0x102u16.to_le_bytes());
        let opt = coff + 20;
        img[opt..opt + 2].copy_from_slice(&0x10bu16.to_le_bytes());
        img[opt + 16..opt + 20].copy_from_slice(&0x1000u32.to_le_bytes());
        img[opt + 28..opt + 32].copy_from_slice(&0x40_0000u32.to_le_bytes());
        img[opt + 32..opt + 36].copy_from_slice(&0x1000u32.to_le_bytes());
        img[opt + 36..opt + 40].copy_from_slice(&0x200u32.to_le_bytes());
        img[opt + 56..opt + 60].copy_from_slice(&0x2000u32.to_le_bytes());
        img[opt + 60..opt + 64].copy_from_slice(&0x400u32.to_le_bytes());
        img[opt + 68..opt + 70].copy_from_slice(&3u16.to_le_bytes());
        img[opt + 92..opt + 96].copy_from_slice(&16u32.to_le_bytes());
        let sec = opt + 224;
        img[sec..sec + 5].copy_from_slice(b".text");
        img[sec + 8..sec + 12].copy_from_slice(&0x1000u32.to_le_bytes());
        img[sec + 12..sec + 16].copy_from_slice(&0x1000u32.to_le_bytes());
        img[sec + 16..sec + 20].copy_from_slice(&0x200u32.to_le_bytes());
        img[sec + 20..sec + 24].copy_from_slice(&0x400u32.to_le_bytes());
        img[sec + 36..sec + 40].copy_from_slice(&0x6000_0020u32.to_le_bytes());
        let mut data = code.to_vec();
        data.resize(0x200, 0);
        img.extend_from_slice(&data);
        PeFile::parse(img).expect("test image parses")
    }

    #[test]
    fn decoding_stops_at_int3_padding() {
        // int3 that a handler can step over, then code; and int3 followed by more int3 padding
        // and the next function's code.
        let pe = pe32_with_code(&[0xcc, 0x90, 0xc3]);
        let (insns, _, _) = decode_function_x86(&pe, 0x1000, &BTreeSet::new(), &BTreeSet::new());
        assert_eq!(
            insns.keys().copied().collect::<Vec<_>>(),
            [0x1000, 0x1001, 0x1002]
        );
        let pe = pe32_with_code(&[0xcc, 0xcc, 0xcc, 0x55, 0xc3]);
        let (insns, _, _) = decode_function_x86(&pe, 0x1000, &BTreeSet::new(), &BTreeSet::new());
        assert_eq!(insns.keys().copied().collect::<Vec<_>>(), [0x1000]);
    }

    /// Only a near `jmp [x]` makes a function an IAT thunk that call sites lower inline.
    #[test]
    fn far_indirect_jump_is_no_iat_thunk() {
        // jmp dword [0x401100], then jmp fword [0x401100].
        let pe = pe32_with_code(&[
            0xff, 0x25, 0x00, 0x11, 0x40, 0x00, 0xff, 0x2d, 0x00, 0x11, 0x40, 0x00,
        ]);
        let (insns, _, _) = decode_function_x86(&pe, 0x1000, &BTreeSet::new(), &BTreeSet::new());
        assert_eq!(jmp_through_slot(&pe, &insns[&0x1000]), Some(0x1100));
        let (insns, _, _) = decode_function_x86(&pe, 0x1006, &BTreeSet::new(), &BTreeSet::new());
        assert!(insns[&0x1006].is_jmp_far_indirect());
        assert_eq!(jmp_through_slot(&pe, &insns[&0x1006]), None);
    }

    /// A resume entry inside an instruction decodes a second stream; the normal path still
    /// continues at the instruction after the one it is in.
    #[test]
    fn overlapping_resume_entry_keeps_the_normal_successor() {
        // 0x1000: mov eax, 0x90909040; 0x1005: ret. From 0x1001: inc eax; nop; nop; nop.
        let pe = pe32_with_code(&[0xb8, 0x40, 0x90, 0x90, 0x90, 0xc3]);
        let resume = BTreeSet::from([0x1001]);
        let (insns, switch_targets, _) =
            decode_function_x86(&pe, 0x1000, &BTreeSet::new(), &resume);
        assert!(insns.contains_key(&0x1001) && insns.contains_key(&0x1005));
        let f = lift_function_x86(
            &pe,
            &BTreeSet::new(),
            0,
            0x1000,
            &insns,
            &switch_targets,
            &BTreeSet::new(),
            &BTreeMap::new(),
            &BTreeMap::new(),
            &resume,
        )
        .unwrap();
        let body = f.body_statements.join("\n");
        let mov = body.find("L_1000: ;").unwrap();
        let next = body[mov..].find("L_1001: ;").unwrap() + mov;
        assert!(
            body[mov..next].contains("goto L_1005;"),
            "the mov must not fall into the resume stream:\n{body}"
        );
    }

    #[test]
    fn msvc_mangled_calling_convention() {
        // Global __cdecl, global __stdcall, static member __cdecl.
        assert!(rosettost_ir::is_cdecl_mangled_name(
            "?_Xlength_error@std@@YAXPBD@Z"
        ));
        assert!(!rosettost_ir::is_cdecl_mangled_name("?f@@YGXH@Z"));
        assert!(rosettost_ir::is_cdecl_mangled_name("?get@Cls@@SAHXZ"));
        // Member functions: `this` qualifier, then __thiscall (E) or __cdecl (A).
        assert!(!rosettost_ir::is_cdecl_mangled_name("?size@Vec@@QBEIXZ"));
        assert!(rosettost_ir::is_cdecl_mangled_name("?vararg@Cls@@QAAXHZZ"));
        // Not MSVC C++ names.
        assert!(!rosettost_ir::is_cdecl_mangled_name("HeapCreate"));
        assert!(!rosettost_ir::is_cdecl_mangled_name("_Sleep@4"));
    }
}
