use crate::{LiftError, Lifter};
use iced_x86::{
    ConditionCode, Decoder, DecoderOptions, FlowControl, Instruction, Mnemonic, OpKind, Register,
};
use rosettost_ir::{LiftedFunction, ResolvedImport};
use rosettost_pe::{Architecture, PeFile, RelocationKind};
use std::collections::{BTreeMap, BTreeSet, VecDeque};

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
    ) -> Result<Vec<LiftedFunction>, LiftError> {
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

        let mut decoded_funcs: BTreeMap<u32, (BTreeMap<u32, Instruction>, BTreeSet<u32>)> =
            BTreeMap::new();
        while let Some(fn_rva) = func_queue.pop_front() {
            let (insns, switch_targets, callees) = decode_function_x86(pe, fn_rva, &known_funcs);
            for callee in callees {
                enqueue(callee, &mut func_queue, &mut known_funcs);
            }
            decoded_funcs.insert(fn_rva, (insns, switch_targets));
        }

        // Identify direct IAT thunk functions (`jmp dword ptr [iat_va]`).
        let mut iat_thunks: BTreeMap<u32, &ResolvedImport> = BTreeMap::new();
        for (&fn_rva, (insns, _)) in &decoded_funcs {
            if let Some(first) = insns.get(&fn_rva)
                && first.mnemonic() == Mnemonic::Jmp
                && first.op0_kind() == OpKind::Memory
                && let Some(iat_rva) = abs_mem_rva(pe, first)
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

        let pop_table = import_pop_table(iat_lowerings);
        let mut lifted = Vec::with_capacity(decoded_funcs.len());
        for (fn_rva, (insns, switch_targets)) in &decoded_funcs {
            lifted.push(lift_function_x86(
                pe,
                &highlow_relocs,
                rva_offset,
                *fn_rva,
                insns,
                switch_targets,
                &known_funcs,
                iat_lowerings,
                &iat_thunks,
                &pop_table,
            )?);
        }
        Ok(lifted)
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

fn decode_function_x86(
    pe: &PeFile,
    fn_rva: u32,
    known_funcs: &BTreeSet<u32>,
) -> (BTreeMap<u32, Instruction>, BTreeSet<u32>, Vec<u32>) {
    let mut insns: BTreeMap<u32, Instruction> = BTreeMap::new();
    let mut block_queue: VecDeque<u32> = VecDeque::new();
    let mut visited: BTreeSet<u32> = BTreeSet::new();
    let mut switch_targets: BTreeSet<u32> = BTreeSet::new();
    let mut callees: Vec<u32> = Vec::new();
    let mut table_candidates: Vec<u32> = Vec::new();

    block_queue.push_back(fn_rva);
    visited.insert(fn_rva);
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
    pop_table: &str,
) -> Result<LiftedFunction, LiftError> {
    let mut body = Vec::with_capacity(insns.len() * 2 + 2);
    let label_rvas: Vec<u32> = insns.keys().copied().collect();
    body.push(format!(
        "const uint32_t _mod_va = (uint32_t)(g_x86_img_va + 0x{rva_offset:x}u); (void)_mod_va;"
    ));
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
            pop_table,
            &mut body,
        )?;
    }
    let combined = rva_offset.saturating_add(fn_rva);
    Ok(LiftedFunction {
        rva: combined,
        name: format!("fn_{combined:x}"),
        body_statements: body,
        label_rvas,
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
    pop_table: &str,
    out: &mut Vec<String>,
) -> Result<(), LiftError> {
    let next_rva = rva.saturating_add(instr.len() as u32);
    let m = instr.mnemonic();

    match m {
        Mnemonic::Nop | Mnemonic::Endbr32 | Mnemonic::Fnop => {}
        Mnemonic::Int3 | Mnemonic::Ud2 => {
            out.push(format!(
                "rt_trap(\"x86 guest trap at RVA 0x{rva:x}: {instr}\");"
            ));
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
        Mnemonic::Idiv | Mnemonic::Div => {
            let bits = op_bit_width(instr, 0);
            let s = read_op_x86(pe, highlow_relocs, rva, instr, 0);
            match (m, bits) {
                (Mnemonic::Idiv, 8) => out.push(format!(
                    "{{ int16_t _n = (int16_t)(uint16_t)c->rax; int8_t _d = (int8_t)(uint8_t)({s}); uint8_t _q = (uint8_t)(int8_t)(_n / _d); uint8_t _r = (uint8_t)(int8_t)(_n % _d); c->rax = (c->rax & ~0xFFFFULL) | (uint16_t)_q | ((uint16_t)_r << 8); }}"
                )),
                (Mnemonic::Div, 8) => out.push(format!(
                    "{{ uint16_t _n = (uint16_t)c->rax; uint8_t _d = (uint8_t)({s}); uint8_t _q = (uint8_t)(_n / _d); uint8_t _r = (uint8_t)(_n % _d); c->rax = (c->rax & ~0xFFFFULL) | (uint16_t)_q | ((uint16_t)_r << 8); }}"
                )),
                (Mnemonic::Idiv, 16) => out.push(format!(
                    "{{ int32_t _n = ((int32_t)(uint16_t)c->rdx << 16) | (uint16_t)c->rax; int16_t _d = (int16_t)(uint16_t)({s}); c->rax = (c->rax & ~0xFFFFULL) | (uint16_t)(int16_t)(_n / _d); c->rdx = (c->rdx & ~0xFFFFULL) | (uint16_t)(int16_t)(_n % _d); }}"
                )),
                (Mnemonic::Div, 16) => out.push(format!(
                    "{{ uint32_t _n = ((uint32_t)(uint16_t)c->rdx << 16) | (uint16_t)c->rax; uint16_t _d = (uint16_t)({s}); c->rax = (c->rax & ~0xFFFFULL) | (uint16_t)(_n / _d); c->rdx = (c->rdx & ~0xFFFFULL) | (uint16_t)(_n % _d); }}"
                )),
                (Mnemonic::Idiv, _) => out.push(format!(
                    "{{ int64_t _n = ((int64_t)(uint32_t)c->rdx << 32) | (uint32_t)c->rax; int32_t _d = (int32_t)(uint32_t)({s}); c->rax = (uint32_t)(int32_t)(_n / _d); c->rdx = (uint32_t)(int32_t)(_n % _d); }}"
                )),
                _ => out.push(format!(
                    "{{ uint64_t _n = ((uint64_t)(uint32_t)c->rdx << 32) | (uint32_t)c->rax; uint32_t _d = (uint32_t)({s}); c->rax = (uint32_t)(_n / _d); c->rdx = (uint32_t)(_n % _d); }}"
                )),
            }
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
                        out.push(import_call(imp));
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
                    out.push(import_call(imp));
                    out.push("return;".to_string());
                    return Ok(());
                }
                let target = read_op_x86(pe, highlow_relocs, rva, instr, 0);
                emit_indirect_jmp_x86(&target, switch_targets, fn_insns, pop_table, out);
            } else {
                let target = read_op_x86(pe, highlow_relocs, rva, instr, 0);
                emit_indirect_jmp_x86(&target, switch_targets, fn_insns, pop_table, out);
            }
        }
        Mnemonic::Call => {
            if instr.op0_kind() == OpKind::NearBranch32 {
                if let Some(t) = va_to_rva(pe, instr.near_branch32()) {
                    if let Some(imp) = iat_thunks.get(&t) {
                        out.push(import_call(imp));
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
                    out.push(import_call(imp));
                    return Ok(());
                }
                let target = read_op_x86(pe, highlow_relocs, rva, instr, 0);
                emit_indirect_call_x86(&target, next_rva, pop_table, out);
            } else {
                let target = read_op_x86(pe, highlow_relocs, rva, instr, 0);
                emit_indirect_call_x86(&target, next_rva, pop_table, out);
            }
        }
        Mnemonic::Ret => {
            if instr.op_count() == 1 && instr.op0_kind() == OpKind::Immediate16 {
                let imm = instr.immediate16();
                out.push(format!(
                    "c->rsp = (uint32_t)(c->rsp + {}u); return;",
                    4 + usize::from(imm)
                ));
            } else {
                out.push("c->rsp = (uint32_t)(c->rsp + 4u); return;".to_string());
            }
        }

        _ => {
            if !lift_fp_x86(pe, highlow_relocs, rva, instr, out) {
                out.push(format!(
                    "rt_trap(\"unsupported x86 instruction at RVA 0x{rva:x}: {instr}\");"
                ));
            }
        }
    }
    Ok(())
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

fn xmm_reg(reg: Register) -> Option<String> {
    let idx = (reg as u32).checked_sub(Register::XMM0 as u32)?;
    (idx < 8).then(|| format!("c->xmm[{idx}]"))
}

fn st_idx(reg: Register) -> u32 {
    (reg as u32).wrapping_sub(Register::ST0 as u32) & 7
}

/// The ST(i) operand of a register-form FXCH/FCOM/FUCOM other than the implicit ST(0):
/// the second operand of `op st(0), st(i)`, the only operand of `op st(i)`, or ST(1) when the
/// operand is implicit. An explicit `st(0)` stays ST(0).
fn x87_other_operand(instr: &Instruction) -> u32 {
    match instr.op_count() {
        2 => st_idx(instr.op1_register()),
        1 => st_idx(instr.op0_register()),
        _ => 1,
    }
}

/// Lifts the scalar SSE/SSE2 and x87 subset that compilers emit for float math.
/// Returns false for anything else (the caller emits a runtime trap).
fn lift_fp_x86(
    pe: &PeFile,
    highlow_relocs: &BTreeSet<u32>,
    rva: u32,
    instr: &Instruction,
    out: &mut Vec<String>,
) -> bool {
    let m = instr.mnemonic();
    let addr = || mem_addr_x86(pe, highlow_relocs, rva, instr);
    let mem_bytes = instr.memory_size().size();
    // Pointer to `n` bytes of an XMM register or memory operand (None for anything else).
    let xmm_bytes = |op: u32, n: usize| -> Option<String> {
        match instr.op_kind(op) {
            OpKind::Register => xmm_reg(instr.op_register(op)),
            OpKind::Memory => Some(format!("((uint8_t*)rt_x86_ptr({}, {n}))", addr())),
            _ => None,
        }
    };
    let f64_src = |op: u32| -> Option<String> {
        match instr.op_kind(op) {
            OpKind::Register => xmm_reg(instr.op_register(op)).map(|r| format!("rt_xmm_f64({r})")),
            OpKind::Memory => Some(format!("rt_x86_rdf64({})", addr())),
            _ => None,
        }
    };
    let f32_src = |op: u32| -> Option<String> {
        match instr.op_kind(op) {
            OpKind::Register => xmm_reg(instr.op_register(op)).map(|r| format!("rt_xmm_f32({r})")),
            OpKind::Memory => Some(format!("rt_x86_rdf32({})", addr())),
            _ => None,
        }
    };
    let dst_xmm = || {
        (instr.op_kind(0) == OpKind::Register)
            .then(|| xmm_reg(instr.op_register(0)))
            .flatten()
    };
    // x87 memory operand as a long double, by its size (float, double, 80-bit or integer).
    let x87_load = |int: bool| -> String {
        let a = addr();
        match (int, mem_bytes) {
            (false, 4) => format!("(long double)rt_x86_rdf32({a})"),
            (false, 8) => format!("(long double)rt_x86_rdf64({a})"),
            (false, _) => format!("rt_x86_rdf80({a})"),
            (true, 2) => format!("(long double)(int16_t)rd16_x86({a})"),
            (true, 4) => format!("(long double)(int32_t)rd32_x86({a})"),
            (true, _) => format!("(long double)(int64_t)rd64_x86({a})"),
        }
    };
    let pop = "(void)rt_x87_pop();";

    let line = match m {
        // --- SSE moves ---
        Mnemonic::Movss | Mnemonic::Movsd | Mnemonic::Movd | Mnemonic::Movq => {
            let n = match m {
                Mnemonic::Movss | Mnemonic::Movd => 4,
                _ => 8,
            };
            let gpr =
                |op: u32| instr.op_kind(op) == OpKind::Register && instr.op_register(op).is_gpr32();
            if gpr(1) {
                // movd xmm, r32
                let Some(d) = dst_xmm() else { return false };
                let v = read_reg_x86(instr.op_register(1));
                format!(
                    "{{ uint32_t _v = {v}; uint8_t _b[16] = {{0}}; memcpy(_b, &_v, 4); memcpy({d}, _b, 16); }}"
                )
            } else if gpr(0) {
                // movd r32, xmm
                let Some(sx) = xmm_bytes(1, 4) else {
                    return false;
                };
                let mut w = Vec::new();
                write_reg_x86(instr.op_register(0), "_v", &mut w);
                format!("{{ uint32_t _v; memcpy(&_v, {sx}, 4); {} }}", w.join(" "))
            } else {
                let (Some(d), Some(sx)) = (xmm_bytes(0, n), xmm_bytes(1, n)) else {
                    return false;
                };
                let zero_extend = instr.op_kind(0) == OpKind::Register
                    && (instr.op_kind(1) == OpKind::Memory || matches!(m, Mnemonic::Movq));
                if zero_extend {
                    format!(
                        "{{ uint8_t _b[16] = {{0}}; memcpy(_b, {sx}, {n}); memcpy({d}, _b, 16); }}"
                    )
                } else {
                    format!("memmove({d}, {sx}, {n});")
                }
            }
        }
        Mnemonic::Movaps
        | Mnemonic::Movapd
        | Mnemonic::Movups
        | Mnemonic::Movupd
        | Mnemonic::Movdqa
        | Mnemonic::Movdqu => {
            let (Some(d), Some(sx)) = (xmm_bytes(0, 16), xmm_bytes(1, 16)) else {
                return false;
            };
            format!("memmove({d}, {sx}, 16);")
        }
        // --- SSE bitwise (full register) ---
        Mnemonic::Xorps
        | Mnemonic::Xorpd
        | Mnemonic::Pxor
        | Mnemonic::Andps
        | Mnemonic::Andpd
        | Mnemonic::Pand
        | Mnemonic::Orps
        | Mnemonic::Orpd
        | Mnemonic::Por
        | Mnemonic::Andnps
        | Mnemonic::Andnpd
        | Mnemonic::Pandn => {
            let (Some(d), Some(sx)) = (dst_xmm(), xmm_bytes(1, 16)) else {
                return false;
            };
            let expr = match m {
                Mnemonic::Xorps | Mnemonic::Xorpd | Mnemonic::Pxor => "_d[_i] ^ _s[_i]",
                Mnemonic::Andps | Mnemonic::Andpd | Mnemonic::Pand => "_d[_i] & _s[_i]",
                Mnemonic::Orps | Mnemonic::Orpd | Mnemonic::Por => "_d[_i] | _s[_i]",
                _ => "~_d[_i] & _s[_i]",
            };
            format!(
                "{{ uint8_t _s[16], *_d = {d}; memcpy(_s, {sx}, 16); for (int _i = 0; _i < 16; _i++) _d[_i] = (uint8_t)({expr}); }}"
            )
        }
        // --- SSE scalar arithmetic ---
        Mnemonic::Addsd
        | Mnemonic::Subsd
        | Mnemonic::Mulsd
        | Mnemonic::Divsd
        | Mnemonic::Minsd
        | Mnemonic::Maxsd
        | Mnemonic::Addss
        | Mnemonic::Subss
        | Mnemonic::Mulss
        | Mnemonic::Divss
        | Mnemonic::Minss
        | Mnemonic::Maxss => {
            let double = matches!(
                m,
                Mnemonic::Addsd
                    | Mnemonic::Subsd
                    | Mnemonic::Mulsd
                    | Mnemonic::Divsd
                    | Mnemonic::Minsd
                    | Mnemonic::Maxsd
            );
            let (Some(d), Some(b)) = (dst_xmm(), if double { f64_src(1) } else { f32_src(1) })
            else {
                return false;
            };
            let (ty, get, set) = if double {
                ("double", "rt_xmm_f64", "rt_xmm_set_f64")
            } else {
                ("float", "rt_xmm_f32", "rt_xmm_set_f32")
            };
            let op = match m {
                Mnemonic::Addsd | Mnemonic::Addss => "_a + _b",
                Mnemonic::Subsd | Mnemonic::Subss => "_a - _b",
                Mnemonic::Mulsd | Mnemonic::Mulss => "_a * _b",
                Mnemonic::Divsd | Mnemonic::Divss => "_a / _b",
                // MIN/MAX return the second operand when unordered or equal.
                Mnemonic::Minsd | Mnemonic::Minss => "(_a < _b ? _a : _b)",
                _ => "(_a > _b ? _a : _b)",
            };
            format!("{{ {ty} _a = {get}({d}), _b = {b}; {set}({d}, {op}); }}")
        }
        // --- The packed-double and integer-lane ops gcc emits for unsigned conversions ---
        Mnemonic::Addpd | Mnemonic::Subpd | Mnemonic::Mulpd | Mnemonic::Divpd => {
            let (Some(d), Some(sx)) = (dst_xmm(), xmm_bytes(1, 16)) else {
                return false;
            };
            let op = match m {
                Mnemonic::Addpd => "+",
                Mnemonic::Subpd => "-",
                Mnemonic::Mulpd => "*",
                _ => "/",
            };
            format!(
                "{{ double _a[2], _b[2]; memcpy(_a, {d}, 16); memcpy(_b, {sx}, 16); for (int _i = 0; _i < 2; _i++) _a[_i] = _a[_i] {op} _b[_i]; memcpy({d}, _a, 16); }}"
            )
        }
        Mnemonic::Cmppd | Mnemonic::Cmpsd | Mnemonic::Cmpps | Mnemonic::Cmpss => {
            // Scalar forms read only 4 or 8 bytes from memory.
            let n = if instr.op1_kind() == OpKind::Memory {
                mem_bytes
            } else {
                16
            };
            let (Some(d), Some(sx)) = (dst_xmm(), xmm_bytes(1, n)) else {
                return false;
            };
            let pred = match instr.immediate8() & 7 {
                0 => "_a[_i] == _b[_i]",
                1 => "_a[_i] < _b[_i]",
                2 => "_a[_i] <= _b[_i]",
                3 => "(_a[_i] != _a[_i] || _b[_i] != _b[_i])",
                4 => "!(_a[_i] == _b[_i])",
                5 => "!(_a[_i] < _b[_i])",
                6 => "!(_a[_i] <= _b[_i])",
                _ => "!(_a[_i] != _a[_i] || _b[_i] != _b[_i])",
            };
            let (ty, mask, lanes) = match m {
                Mnemonic::Cmppd => ("double", "uint64_t", 2),
                Mnemonic::Cmpsd => ("double", "uint64_t", 1),
                Mnemonic::Cmpps => ("float", "uint32_t", 4),
                _ => ("float", "uint32_t", 1),
            };
            format!(
                "{{ {ty} _a[16 / sizeof({ty})], _b[16 / sizeof({ty})]; {mask} _r[16 / sizeof({ty})]; memcpy(_a, {d}, 16); memset(_b, 0, 16); memcpy(_b, {sx}, {n}); memcpy(_r, {d}, 16); for (int _i = 0; _i < {lanes}; _i++) _r[_i] = ({pred}) ? ({mask})~({mask})0 : 0; memcpy({d}, _r, 16); }}"
            )
        }
        Mnemonic::Cvttpd2dq => {
            let (Some(d), Some(sx)) = (dst_xmm(), xmm_bytes(1, 16)) else {
                return false;
            };
            format!(
                "{{ double _a[2]; memcpy(_a, {sx}, 16); uint32_t _r[4] = {{ rt_x86_f2i32(_a[0]), rt_x86_f2i32(_a[1]), 0, 0 }}; memcpy({d}, _r, 16); }}"
            )
        }
        Mnemonic::Punpckldq | Mnemonic::Unpcklpd | Mnemonic::Unpckhpd => {
            let (Some(d), Some(sx)) = (dst_xmm(), xmm_bytes(1, 16)) else {
                return false;
            };
            let pick = match m {
                Mnemonic::Punpckldq => "_a[0], _b[0], _a[1], _b[1]",
                Mnemonic::Unpcklpd => "_a[0], _a[1], _b[0], _b[1]",
                _ => "_a[2], _a[3], _b[2], _b[3]",
            };
            format!(
                "{{ uint32_t _a[4], _b[4]; memcpy(_a, {d}, 16); memcpy(_b, {sx}, 16); uint32_t _r[4] = {{ {pick} }}; memcpy({d}, _r, 16); }}"
            )
        }
        Mnemonic::Pslld | Mnemonic::Psrld | Mnemonic::Psrad | Mnemonic::Psllq | Mnemonic::Psrlq
            if instr.op1_kind() == OpKind::Immediate8 =>
        {
            let Some(d) = dst_xmm() else { return false };
            let n = u32::from(instr.immediate8());
            let (ty, lanes, expr) = match m {
                Mnemonic::Pslld if n < 32 => ("uint32_t", 4, format!("_v[_i] << {n}")),
                Mnemonic::Psrld if n < 32 => ("uint32_t", 4, format!("_v[_i] >> {n}")),
                Mnemonic::Psrad => (
                    "uint32_t",
                    4,
                    format!("(uint32_t)((int32_t)_v[_i] >> {})", n.min(31)),
                ),
                Mnemonic::Psllq if n < 64 => ("uint64_t", 2, format!("_v[_i] << {n}")),
                Mnemonic::Psrlq if n < 64 => ("uint64_t", 2, format!("_v[_i] >> {n}")),
                Mnemonic::Pslld | Mnemonic::Psrld => ("uint32_t", 4, "0".to_string()),
                _ => ("uint64_t", 2, "0".to_string()),
            };
            format!(
                "{{ {ty} _v[{lanes}]; memcpy(_v, {d}, 16); for (int _i = 0; _i < {lanes}; _i++) _v[_i] = {expr}; memcpy({d}, _v, 16); }}"
            )
        }
        Mnemonic::Sqrtsd => {
            let (Some(d), Some(b)) = (dst_xmm(), f64_src(1)) else {
                return false;
            };
            format!("rt_xmm_set_f64({d}, __builtin_sqrt({b}));")
        }
        Mnemonic::Sqrtss => {
            let (Some(d), Some(b)) = (dst_xmm(), f32_src(1)) else {
                return false;
            };
            format!("rt_xmm_set_f32({d}, __builtin_sqrtf({b}));")
        }
        // --- SSE conversions ---
        Mnemonic::Cvtsi2sd | Mnemonic::Cvtsi2ss => {
            let Some(d) = dst_xmm() else { return false };
            let v = read_op_x86(pe, highlow_relocs, rva, instr, 1);
            if m == Mnemonic::Cvtsi2sd {
                format!("rt_xmm_set_f64({d}, (double)(int32_t)({v}));")
            } else {
                format!("rt_xmm_set_f32({d}, (float)(int32_t)({v}));")
            }
        }
        Mnemonic::Cvttsd2si | Mnemonic::Cvtsd2si | Mnemonic::Cvttss2si | Mnemonic::Cvtss2si => {
            let src = if matches!(m, Mnemonic::Cvttsd2si | Mnemonic::Cvtsd2si) {
                f64_src(1)
            } else {
                f32_src(1)
            };
            let Some(v) = src else { return false };
            let v = if matches!(m, Mnemonic::Cvtsd2si | Mnemonic::Cvtss2si) {
                format!("__builtin_rint({v})")
            } else {
                v
            };
            let mut w = Vec::new();
            write_reg_x86(instr.op_register(0), &format!("rt_x86_f2i32({v})"), &mut w);
            w.join(" ")
        }
        Mnemonic::Cvtsd2ss => {
            let (Some(d), Some(b)) = (dst_xmm(), f64_src(1)) else {
                return false;
            };
            format!("rt_xmm_set_f32({d}, (float)({b}));")
        }
        Mnemonic::Cvtss2sd => {
            let (Some(d), Some(b)) = (dst_xmm(), f32_src(1)) else {
                return false;
            };
            format!("rt_xmm_set_f64({d}, (double)({b}));")
        }
        Mnemonic::Ucomisd | Mnemonic::Comisd | Mnemonic::Ucomiss | Mnemonic::Comiss => {
            let double = matches!(m, Mnemonic::Ucomisd | Mnemonic::Comisd);
            let (a, b) = if double {
                (f64_src(0), f64_src(1))
            } else {
                (f32_src(0), f32_src(1))
            };
            let (Some(a), Some(b)) = (a, b) else {
                return false;
            };
            format!("rt_x86_fcmp_flags(c, {a}, {b});")
        }

        // --- x87 loads and stores ---
        Mnemonic::Fld => match instr.op0_kind() {
            OpKind::Memory => format!("rt_x87_push({});", x87_load(false)),
            OpKind::Register => format!(
                "{{ long double _v = RT_ST({}); rt_x87_push(_v); }}",
                st_idx(instr.op0_register())
            ),
            _ => return false,
        },
        Mnemonic::Fild => format!("rt_x87_push({});", x87_load(true)),
        Mnemonic::Fld1 => "rt_x87_push(1.0L);".to_string(),
        Mnemonic::Fldz => "rt_x87_push(0.0L);".to_string(),
        Mnemonic::Fldpi => "rt_x87_push(3.14159265358979323846264338327950288L);".to_string(),
        Mnemonic::Fldl2e => "rt_x87_push(1.44269504088896340735992468100189214L);".to_string(),
        Mnemonic::Fldl2t => "rt_x87_push(3.32192809488736234787031942948939018L);".to_string(),
        Mnemonic::Fldlg2 => "rt_x87_push(0.301029995663981195213738894724493027L);".to_string(),
        Mnemonic::Fldln2 => "rt_x87_push(0.693147180559945309417232121458176568L);".to_string(),
        Mnemonic::Fst | Mnemonic::Fstp => {
            let store = match instr.op0_kind() {
                OpKind::Memory => {
                    let a = addr();
                    match mem_bytes {
                        4 => format!("rt_x86_wrf32({a}, (float)RT_ST(0));"),
                        8 => format!("rt_x86_wrf64({a}, (double)RT_ST(0));"),
                        _ => format!("rt_x86_wrf80({a}, RT_ST(0));"),
                    }
                }
                OpKind::Register => format!("RT_ST({}) = RT_ST(0);", st_idx(instr.op0_register())),
                _ => return false,
            };
            if m == Mnemonic::Fstp {
                format!("{store} {pop}")
            } else {
                store
            }
        }
        Mnemonic::Fist | Mnemonic::Fistp | Mnemonic::Fisttp => {
            let v = if m == Mnemonic::Fisttp {
                "__builtin_truncl(RT_ST(0))"
            } else {
                "rt_x87_round(RT_ST(0))"
            };
            let a = addr();
            let store = match mem_bytes {
                2 => format!("wr16_x86({a}, rt_x86_f2i16({v}));"),
                4 => format!("wr32_x86({a}, rt_x86_f2i32({v}));"),
                _ => format!("wr64_x86({a}, rt_x86_f2i64({v}));"),
            };
            if m == Mnemonic::Fist {
                store
            } else {
                format!("{store} {pop}")
            }
        }

        // --- x87 arithmetic ---
        Mnemonic::Fadd
        | Mnemonic::Faddp
        | Mnemonic::Fiadd
        | Mnemonic::Fsub
        | Mnemonic::Fsubp
        | Mnemonic::Fisub
        | Mnemonic::Fsubr
        | Mnemonic::Fsubrp
        | Mnemonic::Fisubr
        | Mnemonic::Fmul
        | Mnemonic::Fmulp
        | Mnemonic::Fimul
        | Mnemonic::Fdiv
        | Mnemonic::Fdivp
        | Mnemonic::Fidiv
        | Mnemonic::Fdivr
        | Mnemonic::Fdivrp
        | Mnemonic::Fidivr => {
            let int = matches!(
                m,
                Mnemonic::Fiadd
                    | Mnemonic::Fisub
                    | Mnemonic::Fisubr
                    | Mnemonic::Fimul
                    | Mnemonic::Fidiv
                    | Mnemonic::Fidivr
            );
            let (dst, src) = if instr.op0_kind() == OpKind::Memory {
                (0, x87_load(int))
            } else if instr.op_count() == 2 {
                (
                    st_idx(instr.op0_register()),
                    format!("RT_ST({})", st_idx(instr.op1_register())),
                )
            } else {
                (1, "RT_ST(0)".to_string())
            };
            let op = match m {
                Mnemonic::Fadd | Mnemonic::Faddp | Mnemonic::Fiadd => "_d + _s",
                Mnemonic::Fsub | Mnemonic::Fsubp | Mnemonic::Fisub => "_d - _s",
                Mnemonic::Fsubr | Mnemonic::Fsubrp | Mnemonic::Fisubr => "_s - _d",
                Mnemonic::Fmul | Mnemonic::Fmulp | Mnemonic::Fimul => "_d * _s",
                Mnemonic::Fdiv | Mnemonic::Fdivp | Mnemonic::Fidiv => "_d / _s",
                _ => "_s / _d",
            };
            let popping = matches!(
                m,
                Mnemonic::Faddp
                    | Mnemonic::Fsubp
                    | Mnemonic::Fsubrp
                    | Mnemonic::Fmulp
                    | Mnemonic::Fdivp
                    | Mnemonic::Fdivrp
            );
            format!(
                "{{ long double _s = {src}, _d = RT_ST({dst}); RT_ST({dst}) = {op}; }}{}",
                if popping { pop } else { "" }
            )
        }
        Mnemonic::Fchs => "RT_ST(0) = -RT_ST(0);".to_string(),
        Mnemonic::Fabs => "RT_ST(0) = __builtin_fabsl(RT_ST(0));".to_string(),
        Mnemonic::Fsqrt => "RT_ST(0) = __builtin_sqrtl(RT_ST(0));".to_string(),
        Mnemonic::Frndint => "RT_ST(0) = rt_x87_round(RT_ST(0));".to_string(),
        Mnemonic::Fxch => {
            let i = x87_other_operand(instr);
            format!("{{ long double _t = RT_ST(0); RT_ST(0) = RT_ST({i}); RT_ST({i}) = _t; }}")
        }
        Mnemonic::Fcmovb
        | Mnemonic::Fcmove
        | Mnemonic::Fcmovbe
        | Mnemonic::Fcmovu
        | Mnemonic::Fcmovnb
        | Mnemonic::Fcmovne
        | Mnemonic::Fcmovnbe
        | Mnemonic::Fcmovnu => {
            let cond = match m {
                Mnemonic::Fcmovb => "c->cf",
                Mnemonic::Fcmove => "c->zf",
                Mnemonic::Fcmovbe => "(c->cf || c->zf)",
                Mnemonic::Fcmovu => "c->pf",
                Mnemonic::Fcmovnb => "!c->cf",
                Mnemonic::Fcmovne => "!c->zf",
                Mnemonic::Fcmovnbe => "(!c->cf && !c->zf)",
                _ => "!c->pf",
            };
            format!(
                "if ({cond}) RT_ST(0) = RT_ST({});",
                st_idx(instr.op1_register())
            )
        }

        // --- x87 compares and control ---
        Mnemonic::Fcomi | Mnemonic::Fucomi | Mnemonic::Fcomip | Mnemonic::Fucomip => {
            let i = st_idx(instr.op1_register());
            let cmp = format!("rt_x86_fcmp_flags(c, RT_ST(0), RT_ST({i}));");
            if matches!(m, Mnemonic::Fcomip | Mnemonic::Fucomip) {
                format!("{cmp} {pop}")
            } else {
                cmp
            }
        }
        Mnemonic::Fcom
        | Mnemonic::Fcomp
        | Mnemonic::Fucom
        | Mnemonic::Fucomp
        | Mnemonic::Ficom
        | Mnemonic::Ficomp => {
            let src = if instr.op0_kind() == OpKind::Memory {
                x87_load(matches!(m, Mnemonic::Ficom | Mnemonic::Ficomp))
            } else {
                let i = x87_other_operand(instr);
                format!("RT_ST({i})")
            };
            let cmp = format!("rt_x87_fcom(RT_ST(0), {src});");
            if matches!(m, Mnemonic::Fcomp | Mnemonic::Fucomp | Mnemonic::Ficomp) {
                format!("{cmp} {pop}")
            } else {
                cmp
            }
        }
        Mnemonic::Fcompp | Mnemonic::Fucompp => {
            format!("rt_x87_fcom(RT_ST(0), RT_ST(1)); {pop} {pop}")
        }
        Mnemonic::Ftst => "rt_x87_fcom(RT_ST(0), 0.0L);".to_string(),
        Mnemonic::Fnstsw | Mnemonic::Fstsw => {
            if instr.op0_kind() == OpKind::Register {
                let mut w = Vec::new();
                write_reg_x86(instr.op0_register(), "rt_x86_fpu_sw()", &mut w);
                w.join(" ")
            } else {
                format!("wr16_x86({}, rt_x86_fpu_sw());", addr())
            }
        }
        Mnemonic::Fnstcw | Mnemonic::Fstcw => format!("wr16_x86({}, rt_x87_cw());", addr()),
        Mnemonic::Fldcw => format!("rt_x87_set_cw(rd16_x86({}));", addr()),
        Mnemonic::Fninit | Mnemonic::Finit => "rt_x87_init();".to_string(),
        // Exception flags and tags are not modelled.
        Mnemonic::Fnclex | Mnemonic::Fclex | Mnemonic::Wait | Mnemonic::Ffree => String::new(),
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

fn emit_indirect_call_x86(target: &str, next_rva: u32, pop_table: &str, out: &mut Vec<String>) {
    let ret = format!("(uint32_t)(_mod_va + 0x{next_rva:x}u)");
    if pop_table.is_empty() {
        out.push(format!("rt_call_indirect(c, (uint32_t)({target}), {ret});"));
    } else {
        out.push(format!(
            "{{ uint32_t _t = (uint32_t)({target}); {} rt_call_indirect(c, _t, {ret}); c->rsp = (uint32_t)(c->rsp + _pop); }}",
            import_pop_lookup(pop_table, "_t")
        ));
    }
}

fn emit_indirect_jmp_x86(
    target: &str,
    switch_targets: &BTreeSet<u32>,
    fn_insns: &BTreeMap<u32, Instruction>,
    pop_table: &str,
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
    if pop_table.is_empty() {
        out.push("rt_tail_indirect(c, _jt); return; }".to_string());
    } else {
        out.push(format!(
            "{} rt_tail_indirect(c, _jt); c->rsp = (uint32_t)(c->rsp + _pop); return; }}",
            import_pop_lookup(pop_table, "_jt")
        ));
    }
}

fn import_pop_lookup(pop_table: &str, target: &str) -> String {
    format!(
        "static const uint32_t _pops[] = {{{pop_table}}}; uint32_t _pop = rt_x86_import_pop({target}, _mod_va, _pops, sizeof(_pops) / sizeof(_pops[0]));"
    )
}

/// The x86 adapters for C-runtime lowerings, `rt_api_return_*` and `--allow-stubs` stubs leave
/// their arguments on the stack (cdecl), because one adapter stands in for imports with different
/// argument counts. When such an import is a stdcall API, its call site pops the arguments.
fn caller_pops_import(imp: &ResolvedImport) -> bool {
    imp.is_stub
        || imp.lowering_symbol.starts_with("rt_api_return_")
        || imp.lowering_symbol.starts_with("rt_api_crt_")
        // The exception APIs are argument-less no-ops on x86 (rosettost_ir::eh_x86_noop).
        || rosettost_ir::eh_x86_noop(&imp.lowering_symbol)
        // Shared with APIs that take arguments: HeapCreate and FlsAlloc.
        || imp.lowering_symbol == "rt_api_get_process_heap"
        || imp.lowering_symbol == "rt_api_tls_alloc"
}

/// Extra argument bytes the call site pops after calling `imp`'s adapter.
/// `None` means a stdcall import whose argument count is unknown.
fn import_extra_pop(imp: &ResolvedImport) -> Option<u32> {
    let dll = imp.dll.to_ascii_lowercase();
    let cdecl_dll = dll.starts_with("api-ms-win-crt-")
        || dll.starts_with("msvcr")
        || dll.starts_with("ucrtbase")
        || dll.starts_with("vcruntime");
    if !caller_pops_import(imp) || cdecl_dll {
        return Some(0);
    }
    if msvc_mangled_is_cdecl(&imp.symbol) {
        return Some(0);
    }
    stdcall_decoration_bytes(&imp.symbol).or_else(|| known_stdcall_arg_bytes(&imp.symbol))
}

/// True for an MSVC C++ name whose calling-convention code is `A` (__cdecl), such as
/// `?_Xlength_error@std@@YAXPBD@Z`. The caller pops cdecl arguments, so the stub needs no pop.
/// Globals and static members (`Y`, `Z`, `C`, `D`, `K`, `L`, `S`, `T`) put the convention
/// right after the access code; other members put a `this` qualifier in between.
fn msvc_mangled_is_cdecl(symbol: &str) -> bool {
    let Some(rest) = symbol
        .strip_prefix('?')
        .and_then(|s| s.split_once("@@").map(|(_, r)| r))
    else {
        return false;
    };
    let mut codes = rest.chars();
    let cc = match codes.next() {
        Some('Y' | 'Z' | 'C' | 'D' | 'K' | 'L' | 'S' | 'T') => codes.next(),
        Some(_) => codes.nth(1),
        None => None,
    };
    cc == Some('A')
}

/// Argument bytes from a stdcall decoration such as `_Sleep@4` or `Sleep@4`.
fn stdcall_decoration_bytes(symbol: &str) -> Option<u32> {
    let (_, n) = symbol.rsplit_once('@')?;
    n.parse().ok()
}

/// Argument bytes of the undecorated stdcall APIs that reach a caller-popped adapter.
fn known_stdcall_arg_bytes(symbol: &str) -> Option<u32> {
    Some(match symbol {
        "GetProcessHeap"
        | "TlsAlloc"
        | "IsDebuggerPresent"
        | "IsThreadAFiber"
        | "AreFileApisANSI"
        | "DebugBreak"
        | "GetCurrentProcessorNumber" => 0,
        "SetUnhandledExceptionFilter"
        | "UnhandledExceptionFilter"
        | "RtlCaptureContext"
        | "HeapDestroy"
        | "ResumeThread"
        | "IsValidCodePage"
        | "FreeLibrary"
        | "lstrlenA"
        | "lstrlenW"
        | "SetErrorMode"
        | "FlsAlloc" => 4,
        "RtlPcToFileHeader"
        | "SetConsoleCtrlHandler"
        | "SetFileAttributesA"
        | "SetFileAttributesW"
        | "HeapCompact"
        | "IsDBCSLeadByteEx"
        | "IsValidLocale"
        | "EnumSystemLocalesA"
        | "EnumSystemLocalesW"
        | "lstrcmpA"
        | "lstrcmpW"
        | "lstrcmpiA"
        | "lstrcmpiW"
        | "lstrcpyA"
        | "lstrcpyW"
        | "LoadCursorA"
        | "LoadCursorW"
        | "LoadIconA"
        | "LoadIconW" => 8,
        "HeapValidate" | "HeapCreate" => 12,
        "RtlUnwind" | "GetOverlappedResult" | "VirtualProtect" => 16,
        _ => return None,
    })
}

/// C statement for a direct call to an import's x86 adapter, popping stdcall arguments the
/// adapter leaves on the stack.
fn import_call(imp: &ResolvedImport) -> String {
    let sym = &imp.lowering_symbol;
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

/// `{IAT RVA, bytes}` pairs (C initializer) for the module's imports that need a call-site pop,
/// used for indirect calls that may land on an API sentinel. Empty when there are none.
fn import_pop_table(iat_lowerings: &BTreeMap<u32, ResolvedImport>) -> String {
    iat_lowerings
        .iter()
        .filter_map(|(&iat_rva, imp)| match import_extra_pop(imp) {
            Some(0) => None,
            Some(n) => Some(format!("0x{iat_rva:x}u, {n}u")),
            None => Some(format!("0x{iat_rva:x}u, 0xFFFFFFFFu")),
        })
        .collect::<Vec<_>>()
        .join(", ")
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
    let mut parts: Vec<String> = Vec::new();
    let base = instr.memory_base();
    if base != Register::None {
        parts.push(read_reg_x86(base));
    }
    let idx = instr.memory_index();
    if idx != Register::None {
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
    use super::msvc_mangled_is_cdecl;

    #[test]
    fn msvc_mangled_calling_convention() {
        // Global __cdecl, global __stdcall, static member __cdecl.
        assert!(msvc_mangled_is_cdecl("?_Xlength_error@std@@YAXPBD@Z"));
        assert!(!msvc_mangled_is_cdecl("?f@@YGXH@Z"));
        assert!(msvc_mangled_is_cdecl("?get@Cls@@SAHXZ"));
        // Member functions: `this` qualifier, then __thiscall (E) or __cdecl (A).
        assert!(!msvc_mangled_is_cdecl("?size@Vec@@QBEIXZ"));
        assert!(msvc_mangled_is_cdecl("?vararg@Cls@@QAAXHZZ"));
        // Not MSVC C++ names.
        assert!(!msvc_mangled_is_cdecl("HeapCreate"));
        assert!(!msvc_mangled_is_cdecl("_Sleep@4"));
    }
}
