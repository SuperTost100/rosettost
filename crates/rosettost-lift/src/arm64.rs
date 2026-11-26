use crate::{LiftError, Lifter};
use rosettost_ir::{LiftedFunction, ResolvedImport};
use rosettost_pe::{Architecture, PeFile, RelocationKind};
use std::collections::{BTreeMap, BTreeSet, VecDeque};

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
    ) -> Result<Vec<LiftedFunction>, LiftError> {
        let mut func_queue: VecDeque<u32> = VecDeque::new();
        let mut known_funcs: BTreeSet<u32> = BTreeSet::new();

        let enqueue = |rva: u32, q: &mut VecDeque<u32>, seen: &mut BTreeSet<u32>| {
            if (rva & 3) == 0 && is_exec_rva(pe, rva) && seen.insert(rva) {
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
                    && is_exec_rva(pe, target_rva)
                {
                    enqueue(target_rva, &mut func_queue, &mut known_funcs);
                }
            }
        }

        let mut decoded_funcs: BTreeMap<u32, BTreeMap<u32, u32>> = BTreeMap::new();
        while let Some(fn_rva) = func_queue.pop_front() {
            let (insns, callees) = decode_function_arm64(pe, fn_rva, &known_funcs);
            for callee in callees {
                enqueue(callee, &mut func_queue, &mut known_funcs);
            }
            decoded_funcs.insert(fn_rva, insns);
        }

        // Identify ARM64 IAT import thunks: `ADRP Xn, page; LDR Xn, [Xn, #off]; BR Xn`
        let mut iat_thunks: BTreeMap<u32, &ResolvedImport> = BTreeMap::new();
        for (&fn_rva, insns) in &decoded_funcs {
            if let Some(iat_rva) = detect_arm64_iat_thunk(fn_rva, insns)
                && let Some(resolved) = iat_lowerings.get(&iat_rva)
            {
                iat_thunks.insert(fn_rva, resolved);
            }
        }

        let mut lifted = Vec::with_capacity(decoded_funcs.len());
        for (&fn_rva, insns) in &decoded_funcs {
            lifted.push(lift_function_arm64(
                rva_offset,
                fn_rva,
                insns,
                &known_funcs,
                &iat_thunks,
            )?);
        }
        Ok(lifted)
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

fn decode_function_arm64(
    pe: &PeFile,
    fn_rva: u32,
    known_funcs: &BTreeSet<u32>,
) -> (BTreeMap<u32, u32>, Vec<u32>) {
    let mut insns: BTreeMap<u32, u32> = BTreeMap::new();
    let mut queue: VecDeque<u32> = VecDeque::new();
    let mut visited: BTreeSet<u32> = BTreeSet::new();
    let mut callees: Vec<u32> = Vec::new();

    queue.push_back(fn_rva);
    visited.insert(fn_rva);

    while let Some(mut cur) = queue.pop_front() {
        let mut recent_adrp: [Option<u32>; 32] = [None; 32];
        while insns.len() < 32_768 {
            if insns.contains_key(&cur) {
                break;
            }
            if !is_exec_rva(pe, cur) {
                break;
            }
            let Some(w) = read_word(pe, cur) else {
                break;
            };
            insns.insert(cur, w);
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
                    callees.push(t);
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
                    && (t & 3) == 0
                    && is_exec_rva(pe, t)
                {
                    callees.push(t);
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
                    }
                }
                if is_bl {
                    cur = next;
                    continue;
                }
                break;
            }
            // B.cond: 01010100 imm19 0 cond
            if (w & 0xFF00_0010) == 0x5400_0000 {
                let off = sign_extend(u64::from((w >> 5) & 0x7FFFF), 19) * 4;
                if let Some(t) = add_signed_rva(cur, off)
                    && is_exec_rva(pe, t)
                    && visited.insert(t)
                {
                    queue.push_back(t);
                }
                cur = next;
                continue;
            }
            // CBZ / CBNZ: sf 011010 op imm19 rt
            if (w & 0x7E00_0000) == 0x3400_0000 {
                let off = sign_extend(u64::from((w >> 5) & 0x7FFFF), 19) * 4;
                if let Some(t) = add_signed_rva(cur, off)
                    && is_exec_rva(pe, t)
                    && visited.insert(t)
                {
                    queue.push_back(t);
                }
                cur = next;
                continue;
            }
            // TBZ / TBNZ: b5 011011 op b40 imm14 rt
            if (w & 0x7E00_0000) == 0x3600_0000 {
                let off = sign_extend(u64::from((w >> 5) & 0x3FFF), 14) * 4;
                if let Some(t) = add_signed_rva(cur, off)
                    && is_exec_rva(pe, t)
                    && visited.insert(t)
                {
                    queue.push_back(t);
                }
                cur = next;
                continue;
            }
            // RET (0xD65F_0000) / BR (0xD61F_0000) / BRK (0xD420_0000)
            if (w & 0xFFFF_FC1F) == 0xD65F_0000
                || (w & 0xFFFF_FC1F) == 0xD61F_0000
                || (w & 0xFFE0_001F) == 0xD420_0000
            {
                break;
            }
            cur = next;
        }
    }
    (insns, callees)
}

fn lift_function_arm64(
    rva_offset: u32,
    fn_rva: u32,
    insns: &BTreeMap<u32, u32>,
    known_funcs: &BTreeSet<u32>,
    iat_thunks: &BTreeMap<u32, &ResolvedImport>,
) -> Result<LiftedFunction, LiftError> {
    let mut body = Vec::with_capacity(insns.len() * 2 + 2);
    let label_rvas: Vec<u32> = insns.keys().copied().collect();
    body.push(format!(
        "const uint64_t _mod_base = g_image_base + 0x{rva_offset:x}ULL; (void)_mod_base;"
    ));
    if let Some(&first_rva) = label_rvas.first()
        && first_rva != fn_rva
    {
        body.push(format!("goto L_{fn_rva:x};"));
    }
    for (&rva, &w) in insns {
        body.push(format!("L_{rva:x}: ;"));
        lift_arm64_word(
            rva_offset,
            rva,
            w,
            insns,
            known_funcs,
            iat_thunks,
            &mut body,
        );
    }
    let combined = rva_offset.saturating_add(fn_rva);
    Ok(LiftedFunction {
        rva: combined,
        name: format!("fn_{combined:x}"),
        body_statements: body,
        label_rvas,
    })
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

fn lift_arm64_word(
    rva_offset: u32,
    rva: u32,
    w: u32,
    insns: &BTreeMap<u32, u32>,
    known_funcs: &BTreeSet<u32>,
    iat_thunks: &BTreeMap<u32, &ResolvedImport>,
    out: &mut Vec<String>,
) {
    let next_rva = rva.saturating_add(4);

    // 1. NOP / YIELD / HINT
    if w == 0xD503_201F || (w & 0xFFFF_F01F) == 0xD503_201F {
        return;
    }
    // DMB / DSB / ISB memory barriers
    if (w & 0xFFFF_F09F) == 0xD503_309F {
        out.push("__atomic_thread_fence(__ATOMIC_SEQ_CST);".to_string());
        return;
    }
    // BRK
    if (w & 0xFFE0_001F) == 0xD420_0000 {
        out.push(format!("rt_trap(\"ARM64 BRK at RVA 0x{rva:x}\");"));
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
        out.push(format!("rt_tail_indirect(c, {}); return;", rx(rn, true)));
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
                if let Some(imp) = iat_thunks.get(&t) {
                    out.push(format!("rt_arm64_call_api(c, {});", imp.lowering_symbol));
                } else if known_funcs.contains(&t) {
                    let combined = rva_offset.saturating_add(t);
                    out.push(format!(
                        "c->x[30] = _mod_base + 0x{next_rva:x}ULL; fn_{combined:x}(c);"
                    ));
                } else {
                    out.push(format!("rt_trap(\"ARM64 unresolved BL 0x{t:x}\");"));
                }
            } else if insns.contains_key(&t) {
                out.push(format!("goto L_{t:x};"));
            } else if let Some(imp) = iat_thunks.get(&t) {
                out.push(format!(
                    "rt_arm64_call_api(c, {}); return;",
                    imp.lowering_symbol
                ));
            } else if known_funcs.contains(&t) {
                let combined = rva_offset.saturating_add(t);
                out.push(format!("fn_{combined:x}(c); return;"));
            } else {
                out.push(format!("rt_trap(\"ARM64 unresolved B 0x{t:x}\");"));
            }
        }
        return;
    }

    // 4. B.cond
    if (w & 0xFF00_0010) == 0x5400_0000 {
        let cond = arm64_cond(w & 0xF);
        let off = sign_extend(u64::from((w >> 5) & 0x7FFFF), 19) * 4;
        if let Some(t) = add_signed_rva(rva, off) {
            if insns.contains_key(&t) {
                out.push(format!("if ({cond}) goto L_{t:x};"));
            } else if known_funcs.contains(&t) {
                let combined = rva_offset.saturating_add(t);
                out.push(format!("if ({cond}) {{ fn_{combined:x}(c); return; }}"));
            }
        }
        return;
    }

    // 5. CBZ / CBNZ
    if (w & 0x7E00_0000) == 0x3400_0000 {
        let is_64 = (w & 0x8000_0000) != 0;
        let nz = (w & 0x0100_0000) != 0;
        let rt = w & 0x1F;
        let off = sign_extend(u64::from((w >> 5) & 0x7FFFF), 19) * 4;
        if let Some(t) = add_signed_rva(rva, off) {
            let cmp = if nz { "!=" } else { "==" };
            let cond = format!("({} {cmp} 0ULL)", rx(rt, is_64));
            if insns.contains_key(&t) {
                out.push(format!("if {cond} goto L_{t:x};"));
            } else if known_funcs.contains(&t) {
                let combined = rva_offset.saturating_add(t);
                out.push(format!("if {cond} {{ fn_{combined:x}(c); return; }}"));
            }
        }
        return;
    }

    // 6. TBZ / TBNZ
    if (w & 0x7E00_0000) == 0x3600_0000 {
        let nz = (w & 0x0100_0000) != 0;
        let bit = ((w >> 31) << 5) | ((w >> 19) & 0x1F);
        let rt = w & 0x1F;
        let off = sign_extend(u64::from((w >> 5) & 0x3FFF), 14) * 4;
        if let Some(t) = add_signed_rva(rva, off) {
            let cmp = if nz { "!=" } else { "==" };
            let cond = format!("((({} >> {bit}) & 1ULL) {cmp} 0ULL)", rx(rt, true));
            if insns.contains_key(&t) {
                out.push(format!("if {cond} goto L_{t:x};"));
            }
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
            _ => out.push(format!("rt_trap(\"ARM64 unsupported dp3 at 0x{rva:x}\");")),
        }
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
            out.push(format!(
                "uint64_t _v1 = rd{bits}(_ea); uint64_t _v2 = rd{bits}(_ea + {scale}ULL);"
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
                0 => wx(rt, false, &format!("rd32({addr})"), out),
                1 => wx(rt, true, &format!("rd64({addr})"), out),
                2 => wx(
                    rt,
                    true,
                    &format!("(uint64_t)(int64_t)(int32_t)rd32({addr})"),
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
        emit_arm64_ldst(size, opc, rt, &addr, out);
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
        emit_arm64_ldst(size, opc, rt, "_ea", out);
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
        emit_arm64_ldst(size, opc, rt, &addr, out);
        return;
    }

    out.push(format!(
        "rt_trap(\"unsupported ARM64 instruction 0x{w:08x} at RVA 0x{rva:x}\");"
    ));
}

fn emit_arm64_ldst(size: u32, opc: u32, rt: u32, addr: &str, out: &mut Vec<String>) {
    // PRFM (prefetch memory): size == 3 && opc == 2 is a non-faulting hint, never writes a register.
    if size == 3 && opc == 2 {
        return;
    }
    let bits = 8u32 << size;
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
            wx(rt, size == 3, &format!("rd{bits}({addr})"), out);
        }
        2 => {
            // LDRS -> 64-bit sign-extended
            wx(
                rt,
                true,
                &format!("(uint64_t)(int64_t)(int{bits}_t)rd{bits}({addr})"),
                out,
            );
        }
        _ => {
            // LDRS -> 32-bit sign-extended
            wx(
                rt,
                false,
                &format!("(uint32_t)(int32_t)(int{bits}_t)rd{bits}({addr})"),
                out,
            );
        }
    }
}
