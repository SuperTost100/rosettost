use crate::{LiftError, Lifter};
use iced_x86::{
    ConditionCode, Decoder, DecoderOptions, FlowControl, Instruction, Mnemonic, OpKind, Register,
};
use rosettost_ir::{LiftedFunction, ResolvedImport};
use rosettost_pe::{Architecture, PeFile};
use std::collections::{BTreeMap, BTreeSet, VecDeque};

pub struct X64Lifter;

impl Lifter for X64Lifter {
    fn architecture(&self) -> Architecture {
        Architecture::X64
    }

    fn lift(
        &self,
        pe: &PeFile,
        _app_name: &str,
        iat_lowerings: &BTreeMap<u32, ResolvedImport>,
    ) -> Result<Vec<LiftedFunction>, LiftError> {
        let pdata_ranges: BTreeMap<u32, u32> = pe
            .runtime_functions
            .iter()
            .map(|rf| (rf.begin_rva, rf.end_rva))
            .collect();

        // Collect all initial function entry points.
        let mut func_queue: VecDeque<u32> = VecDeque::new();
        let mut known_funcs: BTreeSet<u32> = BTreeSet::new();

        let enqueue = |rva: u32, q: &mut VecDeque<u32>, seen: &mut BTreeSet<u32>| {
            if is_exec_rva(pe, rva) && seen.insert(rva) {
                q.push_back(rva);
            }
        };

        enqueue(pe.entry_point_rva, &mut func_queue, &mut known_funcs);
        for exp in &pe.exports {
            if exp.forwarder.is_none() {
                enqueue(exp.rva, &mut func_queue, &mut known_funcs);
            }
        }
        for rf in &pe.runtime_functions {
            enqueue(rf.begin_rva, &mut func_queue, &mut known_funcs);
        }

        // First pass: discover all reachable functions and their decoded instructions.
        let mut decoded_funcs: BTreeMap<u32, BTreeMap<u32, Instruction>> = BTreeMap::new();
        while let Some(fn_rva) = func_queue.pop_front() {
            let fn_end = pdata_ranges.get(&fn_rva).copied();
            let (insns, discovered_callees) =
                decode_function(pe, fn_rva, fn_end, &known_funcs, &pdata_ranges);
            for callee in discovered_callees {
                enqueue(callee, &mut func_queue, &mut known_funcs);
            }
            decoded_funcs.insert(fn_rva, insns);
        }

        // Identify direct IAT thunk functions (`jmp qword ptr [rip + iat_rva]`) so direct calls
        // to them can be lowered cleanly inline at the call site.
        let mut iat_thunks: BTreeMap<u32, &ResolvedImport> = BTreeMap::new();
        for (&fn_rva, insns) in &decoded_funcs {
            if let Some(first) = insns.get(&fn_rva)
                && first.mnemonic() == Mnemonic::Jmp
                && first.op0_kind() == OpKind::Memory
                && let Some(iat_rva) = rip_relative_rva(pe, first)
                && let Some(resolved) = iat_lowerings.get(&iat_rva)
            {
                iat_thunks.insert(fn_rva, resolved);
            }
        }

        // Second pass: lift every discovered function into C statements.
        let mut lifted = Vec::with_capacity(decoded_funcs.len());
        for (fn_rva, insns) in &decoded_funcs {
            let func = lift_function(pe, *fn_rva, insns, &known_funcs, iat_lowerings, &iat_thunks)?;
            lifted.push(func);
        }

        Ok(lifted)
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

fn rip_relative_rva(pe: &PeFile, instr: &Instruction) -> Option<u32> {
    if instr.is_ip_rel_memory_operand() {
        va_to_rva(pe, instr.ip_rel_memory_address())
    } else {
        None
    }
}

fn decode_function(
    pe: &PeFile,
    fn_rva: u32,
    fn_end: Option<u32>,
    known_funcs: &BTreeSet<u32>,
    pdata_ranges: &BTreeMap<u32, u32>,
) -> (BTreeMap<u32, Instruction>, Vec<u32>) {
    let mut insns: BTreeMap<u32, Instruction> = BTreeMap::new();
    let mut block_queue: VecDeque<u32> = VecDeque::new();
    let mut visited_blocks: BTreeSet<u32> = BTreeSet::new();
    let mut callees: Vec<u32> = Vec::new();

    block_queue.push_back(fn_rva);
    visited_blocks.insert(fn_rva);

    let max_insns = 32_768usize;

    while let Some(mut cur_rva) = block_queue.pop_front() {
        while insns.len() < max_insns {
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
            let sec_end_off = (sec.raw_offset as usize)
                .saturating_add(sec.raw_size as usize)
                .min(pe.raw.len());
            if off >= sec_end_off {
                break;
            }
            let slice = &pe.raw[off..sec_end_off];
            let rip = pe.image_base.saturating_add(u64::from(cur_rva));
            let mut decoder = Decoder::with_ip(64, slice, rip, DecoderOptions::NONE);
            if !decoder.can_decode() {
                break;
            }
            let instr = decoder.decode();
            if instr.is_invalid() || instr.len() == 0 {
                break;
            }
            insns.insert(cur_rva, instr);

            // Detect LEA references to code pointers (including leaf functions without .pdata).
            if instr.mnemonic() == Mnemonic::Lea
                && let Some(target_rva) = rip_relative_rva(pe, &instr)
                && is_exec_rva(pe, target_rva)
            {
                callees.push(target_rva);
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
                        && visited_blocks.insert(target_rva)
                    {
                        block_queue.push_back(target_rva);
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
                            || fn_end.is_some_and(|end| target_rva < fn_rva || target_rva >= end);
                        if is_tail_call {
                            if is_exec_rva(pe, target_rva) {
                                callees.push(target_rva);
                            }
                        } else if is_exec_rva(pe, target_rva) && visited_blocks.insert(target_rva) {
                            block_queue.push_back(target_rva);
                        }
                    }
                    break;
                }
                FlowControl::Return
                | FlowControl::IndirectBranch
                | FlowControl::Exception
                | FlowControl::Interrupt => {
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

    (insns, callees)
}

fn lift_function(
    pe: &PeFile,
    fn_rva: u32,
    insns: &BTreeMap<u32, Instruction>,
    known_funcs: &BTreeSet<u32>,
    iat_lowerings: &BTreeMap<u32, ResolvedImport>,
    iat_thunks: &BTreeMap<u32, &ResolvedImport>,
) -> Result<LiftedFunction, LiftError> {
    let mut body = Vec::with_capacity(insns.len() * 2);
    let label_rvas: Vec<u32> = insns.keys().copied().collect();

    // Ensure execution enters at fn_rva even if a basic block exists at a lower RVA.
    if let Some(&first_rva) = label_rvas.first()
        && first_rva != fn_rva
    {
        body.push(format!("goto L_{fn_rva:x};"));
    }

    for (&rva, instr) in insns {
        body.push(format!("L_{rva:x}: ; /* {instr} */"));
        lift_instruction(
            pe,
            rva,
            instr,
            insns,
            known_funcs,
            iat_lowerings,
            iat_thunks,
            &mut body,
        )?;
    }

    Ok(LiftedFunction {
        rva: fn_rva,
        name: format!("fn_{fn_rva:x}"),
        body_statements: body,
        label_rvas,
    })
}

#[allow(clippy::too_many_arguments)]
fn lift_instruction(
    pe: &PeFile,
    rva: u32,
    instr: &Instruction,
    fn_insns: &BTreeMap<u32, Instruction>,
    known_funcs: &BTreeSet<u32>,
    iat_lowerings: &BTreeMap<u32, ResolvedImport>,
    iat_thunks: &BTreeMap<u32, &ResolvedImport>,
    out: &mut Vec<String>,
) -> Result<(), LiftError> {
    let next_rva = rva.saturating_add(instr.len() as u32);
    let m = instr.mnemonic();

    match m {
        Mnemonic::Nop | Mnemonic::Endbr64 | Mnemonic::Endbr32 | Mnemonic::Fnop => {}
        Mnemonic::Int3 | Mnemonic::Ud2 => {
            out.push(format!(
                "rt_trap(\"guest trap at RVA 0x{rva:x}: {instr}\");"
            ));
        }

        // --- Data movement ---
        Mnemonic::Mov => {
            let src = read_op(pe, instr, 1);
            write_op(pe, instr, 0, &src, out);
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
            write_op(pe, instr, 0, &addr, out);
        }
        Mnemonic::Xchg => {
            let a = read_op(pe, instr, 0);
            let b = read_op(pe, instr, 1);
            out.push(format!("{{ uint64_t _tmp = {a};"));
            write_op(pe, instr, 0, &b, out);
            write_op(pe, instr, 1, "_tmp", out);
            out.push("}".to_string());
        }
        Mnemonic::Push => {
            let val = read_op(pe, instr, 0);
            out.push(format!("c->rsp -= 8; wr64(c->rsp, (uint64_t)({val}));"));
        }
        Mnemonic::Pop => {
            out.push("{ uint64_t _v = rd64(c->rsp); c->rsp += 8;".to_string());
            write_op(pe, instr, 0, "_v", out);
            out.push("}".to_string());
        }
        Mnemonic::Leave => {
            out.push("c->rsp = c->rbp; c->rbp = rd64(c->rsp); c->rsp += 8;".to_string());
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
        Mnemonic::Idiv => emit_div(pe, instr, true, out),
        Mnemonic::Div => emit_div(pe, instr, false, out),

        // --- Shifts & Rotates ---
        Mnemonic::Shl | Mnemonic::Sal => emit_shift(pe, instr, "shl", out),
        Mnemonic::Shr => emit_shift(pe, instr, "shr", out),
        Mnemonic::Sar => emit_shift(pe, instr, "sar", out),
        Mnemonic::Rol => emit_shift(pe, instr, "rol", out),
        Mnemonic::Ror => emit_shift(pe, instr, "ror", out),

        // --- Bit tests / scans ---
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
            let cond = cond_expr(instr.condition_code());
            let src = read_op(pe, instr, 1);
            out.push(format!("if ({cond}) {{"));
            write_op(pe, instr, 0, &src, out);
            out.push("}".to_string());
        }
        _ if instr.condition_code() != ConditionCode::None && is_setcc(m) => {
            let cond = cond_expr(instr.condition_code());
            write_op(pe, instr, 0, &format!("({cond}) ? 1ULL : 0ULL"), out);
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
                emit_cond_branch(target_rva, &cond, fn_insns, known_funcs, out);
            }
        }
        Mnemonic::Jrcxz | Mnemonic::Jecxz => {
            if let Some(target_rva) = va_to_rva(pe, instr.near_branch_target()) {
                let cond = if m == Mnemonic::Jecxz {
                    "((uint32_t)c->rcx == 0u)"
                } else {
                    "(c->rcx == 0ULL)"
                };
                emit_cond_branch(target_rva, cond, fn_insns, known_funcs, out);
            }
        }

        // --- Control flow ---
        _ if instr.flow_control() == FlowControl::ConditionalBranch => {
            let cond = cond_expr(instr.condition_code());
            if let Some(target_rva) = va_to_rva(pe, instr.near_branch_target()) {
                emit_cond_branch(target_rva, cond, fn_insns, known_funcs, out);
            }
        }
        Mnemonic::Jmp => {
            if instr.op0_kind() == OpKind::NearBranch64 {
                if let Some(target_rva) = va_to_rva(pe, instr.near_branch_target()) {
                    if fn_insns.contains_key(&target_rva) {
                        out.push(format!("goto L_{target_rva:x};"));
                    } else if let Some(imp) = iat_thunks.get(&target_rva) {
                        // Tail jump to an IAT thunk: pop guest return address first so Win64 stack args align.
                        out.push(format!("c->rsp += 8; {}(c); return;", imp.lowering_symbol));
                    } else if known_funcs.contains(&target_rva) {
                        out.push(format!("fn_{target_rva:x}(c); return;"));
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
                    out.push(format!("c->rsp += 8; {}(c); return;", imp.lowering_symbol));
                    return Ok(());
                }
                let target = read_op(pe, instr, 0);
                out.push(format!("rt_tail_indirect(c, {target}); return;"));
            } else {
                let target = read_op(pe, instr, 0);
                out.push(format!("rt_tail_indirect(c, {target}); return;"));
            }
        }
        Mnemonic::Call => {
            if instr.op0_kind() == OpKind::NearBranch64 {
                if let Some(target_rva) = va_to_rva(pe, instr.near_branch_target()) {
                    if let Some(imp) = iat_thunks.get(&target_rva) {
                        // Direct call to an IAT thunk -> lower directly to the macOS API call.
                        out.push(format!("{}(c);", imp.lowering_symbol));
                    } else if known_funcs.contains(&target_rva) {
                        out.push(format!(
                            "c->rsp -= 8; wr64(c->rsp, g_image_base + 0x{next_rva:x}ULL); fn_{target_rva:x}(c);"
                        ));
                    } else {
                        out.push(format!(
                            "rt_trap(\"unresolved call target 0x{target_rva:x}\");"
                        ));
                    }
                }
            } else if instr.op0_kind() == OpKind::Memory {
                if let Some(iat_rva) = rip_relative_rva(pe, instr)
                    && let Some(imp) = iat_lowerings.get(&iat_rva)
                {
                    out.push(format!("{}(c);", imp.lowering_symbol));
                    return Ok(());
                }
                let target = read_op(pe, instr, 0);
                out.push(format!(
                    "rt_call_indirect(c, {target}, g_image_base + 0x{next_rva:x}ULL);"
                ));
            } else {
                let target = read_op(pe, instr, 0);
                out.push(format!(
                    "rt_call_indirect(c, {target}, g_image_base + 0x{next_rva:x}ULL);"
                ));
            }
        }
        Mnemonic::Ret => {
            if instr.op_count() == 1 && instr.op0_kind() == OpKind::Immediate16 {
                let imm = instr.immediate16();
                out.push(format!("c->rsp += {}; return;", 8 + usize::from(imm)));
            } else {
                out.push("c->rsp += 8; return;".to_string());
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
        Mnemonic::Movaps | Mnemonic::Movups | Mnemonic::Movdqa | Mnemonic::Movdqu => {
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
        Mnemonic::Addsd | Mnemonic::Subsd | Mnemonic::Mulsd | Mnemonic::Divsd => {
            let op = match m {
                Mnemonic::Addsd => "+",
                Mnemonic::Subsd => "-",
                Mnemonic::Mulsd => "*",
                _ => "/",
            };
            let d = xmm_index(instr.op0_register());
            let rhs = read_xmm_f64(pe, instr, 1);
            out.push(format!(
                "{{ double _a; memcpy(&_a, c->xmm[{d}], 8); double _r = _a {op} ({rhs}); memcpy(c->xmm[{d}], &_r, 8); }}"
            ));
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
        Mnemonic::Cvttsd2si => {
            let rhs = read_xmm_f64(pe, instr, 1);
            out.push(format!("{{ int64_t _r = (int64_t)({rhs});"));
            write_op(pe, instr, 0, "(uint64_t)_r", out);
            out.push("}".to_string());
        }
        Mnemonic::Ucomisd | Mnemonic::Comisd => {
            let d = xmm_index(instr.op0_register());
            let rhs = read_xmm_f64(pe, instr, 1);
            out.push(format!(
                "{{ double _a; memcpy(&_a, c->xmm[{d}], 8); double _b = ({rhs}); rt_ucomisd(c, _a, _b); }}"
            ));
        }
        Mnemonic::Cpuid => {
            out.push("c->rax = 0; c->rbx = 0; c->rcx = 0; c->rdx = 0;".to_string());
        }
        Mnemonic::Rdtsc => {
            out.push("{ uint64_t _t = rt_monotonic_ns(); c->rax = _t & 0xFFFFFFFFULL; c->rdx = _t >> 32; }".to_string());
        }

        _ => {
            // Emit a runtime trap with the exact RVA and instruction text so any
            // unreachable exotic opcode in cold CRT startup code doesn't block lifting,
            // while executing it fails loudly with the exact instruction to implement next.
            out.push(format!(
                "rt_trap(\"unimplemented x64 instruction at RVA 0x{rva:x}: {instr}\");"
            ));
        }
    }

    Ok(())
}

fn emit_cond_branch(
    target_rva: u32,
    cond: &str,
    fn_insns: &BTreeMap<u32, Instruction>,
    known_funcs: &BTreeSet<u32>,
    out: &mut Vec<String>,
) {
    if fn_insns.contains_key(&target_rva) {
        out.push(format!("if ({cond}) goto L_{target_rva:x};"));
    } else if known_funcs.contains(&target_rva) {
        out.push(format!("if ({cond}) {{ fn_{target_rva:x}(c); return; }}"));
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
                _ => out.push(format!(
                    "{{ int32_t _p = (int32_t)(int16_t)c->rax * (int32_t)(int16_t)({src}); c->rax = (c->rax & ~0xFFFFULL) | (uint16_t)_p; c->rdx = (c->rdx & ~0xFFFFULL) | (uint16_t)((uint32_t)_p >> 16); }}"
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
        _ => out.push(format!(
            "{{ uint32_t _p = (uint32_t)(uint16_t)c->rax * (uint32_t)(uint16_t)({src}); c->rax = (c->rax & ~0xFFFFULL) | (uint16_t)_p; c->rdx = (c->rdx & ~0xFFFFULL) | (uint16_t)(_p >> 16); }}"
        )),
    }
}

fn emit_div(pe: &PeFile, instr: &Instruction, signed: bool, out: &mut Vec<String>) {
    let bits = op_bit_width(instr, 0);
    let src = read_op(pe, instr, 0);
    match (signed, bits) {
        (true, 64) => out.push(format!(
            "{{ __int128 _n = ((__int128)(int64_t)c->rdx << 64) | (unsigned __int128)c->rax; int64_t _d = (int64_t)({src}); c->rax = (uint64_t)(int64_t)(_n / _d); c->rdx = (uint64_t)(int64_t)(_n % _d); }}"
        )),
        (false, 64) => out.push(format!(
            "{{ unsigned __int128 _n = ((unsigned __int128)c->rdx << 64) | (unsigned __int128)c->rax; uint64_t _d = (uint64_t)({src}); c->rax = (uint64_t)(_n / _d); c->rdx = (uint64_t)(_n % _d); }}"
        )),
        (true, 32) => out.push(format!(
            "{{ int64_t _n = ((int64_t)(uint32_t)c->rdx << 32) | (uint32_t)c->rax; int32_t _d = (int32_t)(uint32_t)({src}); c->rax = (uint32_t)(int32_t)(_n / _d); c->rdx = (uint32_t)(int32_t)(_n % _d); }}"
        )),
        (false, 32) => out.push(format!(
            "{{ uint64_t _n = ((uint64_t)(uint32_t)c->rdx << 32) | (uint32_t)c->rax; uint32_t _d = (uint32_t)({src}); c->rax = (uint32_t)(_n / _d); c->rdx = (uint32_t)(_n % _d); }}"
        )),
        _ => out.push("rt_trap(\"unsupported 8/16-bit div/idiv\");".to_string()),
    }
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
            return format!("(g_image_base + 0x{target_rva:x}ULL)");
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
    if disp != 0 || parts.is_empty() {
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

fn read_op(pe: &PeFile, instr: &Instruction, op: u32) -> String {
    match instr.op_kind(op) {
        OpKind::Register => read_reg(instr.op_register(op)),
        OpKind::Memory => {
            let addr = mem_addr_expr(pe, instr);
            let bits = op_bit_width(instr, op);
            format!("rd{bits}({addr})")
        }
        OpKind::Immediate8 => format!("0x{:x}ULL", instr.immediate8()),
        OpKind::Immediate8_2nd => format!("0x{:x}ULL", instr.immediate8_2nd()),
        OpKind::Immediate16 => format!("0x{:x}ULL", instr.immediate16()),
        OpKind::Immediate32 => format!("0x{:x}ULL", instr.immediate32()),
        OpKind::Immediate64 => format!("0x{:x}ULL", instr.immediate64()),
        OpKind::Immediate8to16 => format!("0x{:x}ULL", instr.immediate8to16() as u16),
        OpKind::Immediate8to32 => format!("0x{:x}ULL", instr.immediate8to32() as u32),
        OpKind::Immediate8to64 => format!("0x{:x}ULL", instr.immediate8to64() as u64),
        OpKind::Immediate32to64 => format!("0x{:x}ULL", instr.immediate32to64() as u64),
        _ => "0ULL".to_string(),
    }
}

fn write_op(pe: &PeFile, instr: &Instruction, op: u32, val: &str, out: &mut Vec<String>) {
    match instr.op_kind(op) {
        OpKind::Register => write_reg(instr.op_register(op), val, out),
        OpKind::Memory => {
            let addr = mem_addr_expr(pe, instr);
            let bits = op_bit_width(instr, op);
            out.push(format!("wr{bits}({addr}, (uint{bits}_t)({val}));"));
        }
        _ => {}
    }
}

fn reg_field(reg: Register) -> (&'static str, RegSlice) {
    use RegSlice::*;
    match reg {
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

        _ => ("rax", Full64),
    }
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
    let (field, slice) = reg_field(reg);
    match slice {
        RegSlice::Full64 => format!("c->{field}"),
        RegSlice::Low32 => format!("((uint64_t)(uint32_t)c->{field})"),
        RegSlice::Low16 => format!("((uint64_t)(uint16_t)c->{field})"),
        RegSlice::Low8 => format!("((uint64_t)(uint8_t)c->{field})"),
        RegSlice::High8 => format!("((uint64_t)(uint8_t)(c->{field} >> 8))"),
    }
}

fn write_reg(reg: Register, val: &str, out: &mut Vec<String>) {
    let (field, slice) = reg_field(reg);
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
