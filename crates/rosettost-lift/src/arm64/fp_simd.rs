//! Floating-point and Advanced SIMD (NEON) lifting for ARM64.
//!
//! The V registers live in the thread-local `rt_a64_v[32]` array of `RtA64V` unions declared by
//! rosettost-codegen (`arm64_glue.rs`). Lane `i` of register `n` is `rt_a64_v[n].<field>[i]`, where
//! the field is `u8`/`u16`/`u32`/`u64` (or `i*`, `f32`, `f64`). Arithmetic goes through the
//! `rt_a64_*` helpers wherever host C semantics differ from AArch64 (NaNs, conversions).
//!
//! Decoding follows the encoding tables of the Arm Architecture Reference Manual (DDI 0487),
//! section C4.1 "SIMD and floating-point". Anything not handled here traps at run time with the
//! instruction word, like the integer lifter.

use super::{add_signed_rva, arm64_cond, rx, rx_sp, sign_extend, wx, wx_sp};

const UF: [&str; 4] = ["u8", "u16", "u32", "u64"];
const SF: [&str; 4] = ["i8", "i16", "i32", "i64"];
const UT: [&str; 4] = ["uint8_t", "uint16_t", "uint32_t", "uint64_t"];
const ST: [&str; 4] = ["int8_t", "int16_t", "int32_t", "int64_t"];

/// Unsigned type to do lane arithmetic in, so narrow lanes never hit signed `int` overflow.
fn acc(size: u32) -> &'static str {
    if size == 3 { "uint64_t" } else { "uint32_t" }
}

fn v(n: u32) -> String {
    format!("rt_a64_v[{n}]")
}

fn trap(rva: u32, w: u32, out: &mut Vec<String>) {
    out.push(format!(
        "rt_trap(\"unsupported ARM64 SIMD/FP instruction 0x{w:08x} at RVA 0x{rva:x}\");"
    ));
}

/// A scalar floating-point precision: single (`f32`) or double (`f64`).
#[derive(Clone, Copy)]
struct Fp {
    /// Union field and helper suffix: `f32` / `f64`.
    name: &'static str,
    ctype: &'static str,
    /// Lane size index of the same width (2 = 32-bit, 3 = 64-bit).
    size: u32,
}

const F32: Fp = Fp {
    name: "f32",
    ctype: "float",
    size: 2,
};
const F64: Fp = Fp {
    name: "f64",
    ctype: "double",
    size: 3,
};

/// Scalar FP `ftype` field: 0 = single, 1 = double. Half precision is not supported.
fn fp_from_ftype(ftype: u32) -> Option<Fp> {
    match ftype {
        0 => Some(F32),
        1 => Some(F64),
        _ => None,
    }
}

/// Vector FP `sz` bit: 0 = single, 1 = double.
fn fp_from_sz(sz: u32) -> Fp {
    if sz == 0 { F32 } else { F64 }
}

fn sreg(n: u32, fp: Fp) -> String {
    format!("{}.{}[0]", v(n), fp.name)
}

fn set_scalar(rd: u32, fp: Fp, expr: &str, out: &mut Vec<String>) {
    out.push(format!("rt_a64_set_{}({rd}, {expr});", fp.name));
}

/// Number of `size`-sized lanes in a 64-bit (Q = 0) or 128-bit (Q = 1) vector.
fn lane_count(q: bool, size: u32) -> u32 {
    (if q { 16 } else { 8 }) >> size
}

/// Emits a lane loop. `_n`, `_m` and `_d` are copies of Vn, Vm and the old Vd; `_r` is the result,
/// zeroed (so a 64-bit result clears the upper half) or a copy of Vd when `keep_dest`. `body`
/// assigns lanes of `_r` for lane index `_i`.
fn emit_lanes(
    out: &mut Vec<String>,
    rd: u32,
    rn: u32,
    rm: u32,
    count: u32,
    keep_dest: bool,
    body: &str,
) {
    let keep = if keep_dest { " _r = _d;" } else { "" };
    out.push(format!(
        "{{ RtA64V _n = {}, _m = {}, _d = {}, _r = {{0}}; (void)_n; (void)_m; (void)_d;{keep} for (int _i = 0; _i < {count}; _i++) {{ {body} }} {} = _r; }}",
        v(rn),
        v(rm),
        v(rd),
        v(rd)
    ));
}

/// Expression for lane `idx` of the concatenation Vn:Vm (`count` lanes each), from `_n`/`_m`.
fn concat_lane(field: &str, count: u32, idx: &str) -> String {
    format!("(({idx}) < {count} ? _n.{field}[{idx}] : _m.{field}[({idx}) - {count}])")
}

/// All-ones lane mask when `cond` holds.
fn mask(cond: &str) -> String {
    format!("(({cond}) ? ~(uint64_t)0 : 0)")
}

/// Sign- or zero-extends a narrow lane value into the arithmetic type of a `dst_size` lane.
fn extend(expr: &str, src_size: u32, dst_size: u32, signed: bool) -> String {
    if signed {
        format!("({})({})({expr})", acc(dst_size), ST[src_size as usize])
    } else {
        format!("({})({expr})", acc(dst_size))
    }
}

// ---------------------------------------------------------------------------------------------
// Loads and stores
// ---------------------------------------------------------------------------------------------

/// Emits a load or store of `bytes` (1, 2, 4, 8 or 16) between V register `rt` and `addr`.
fn emit_vreg_access(is_load: bool, bytes: u32, rt: u32, addr: &str, out: &mut Vec<String>) {
    match (is_load, bytes) {
        (true, 16) => out.push(format!("{} = rt_a64_load_q({addr});", v(rt))),
        (false, 16) => out.push(format!("rt_a64_store_q({addr}, {});", v(rt))),
        (true, _) => out.push(format!(
            "rt_a64_set_u64({rt}, (uint64_t)rd{}({addr}));",
            bytes * 8
        )),
        (false, _) => out.push(format!(
            "wr{}({addr}, {}.{}[0]);",
            bytes * 8,
            v(rt),
            UF[bytes.trailing_zeros() as usize]
        )),
    }
}

/// SIMD & FP loads and stores (V = 1).
pub(super) fn lift_load_store(rva: u32, w: u32, out: &mut Vec<String>) {
    let rn = (w >> 5) & 0x1F;
    let rt = w & 0x1F;

    // LD1-LD4 / ST1-ST4 (multiple structures), with optional post-index
    if (w & 0xBFBF_0000) == 0x0C00_0000 || (w & 0xBFA0_0000) == 0x0C80_0000 {
        lift_ld_st_multiple(rva, w, out);
        return;
    }
    // LD1-LD4 / ST1-ST4 (single structure) and LD1R-LD4R, with optional post-index
    if (w & 0xBF9F_0000) == 0x0D00_0000 || (w & 0xBF80_0000) == 0x0D80_0000 {
        lift_ld_st_single(rva, w, out);
        return;
    }
    // LDR (literal): opc 00 = S, 01 = D, 10 = Q
    if (w & 0x3F00_0000) == 0x1C00_0000 {
        let opc = (w >> 30) & 3;
        let imm19 = sign_extend(u64::from((w >> 5) & 0x7FFFF), 19) * 4;
        match (opc, add_signed_rva(rva, imm19)) {
            (0..=2, Some(t)) => emit_vreg_access(
                true,
                4 << opc,
                rt,
                &format!("(_mod_base + 0x{t:x}ULL)"),
                out,
            ),
            _ => trap(rva, w, out),
        }
        return;
    }

    // LDP / STP / LDNP / STNP: opc 00 = S, 01 = D, 10 = Q
    if (w & 0x3E00_0000) == 0x2C00_0000 {
        let opc = (w >> 30) & 3;
        if opc == 3 {
            trap(rva, w, out);
            return;
        }
        let bytes = 4u32 << opc;
        let mode = (w >> 23) & 3; // 0 = no-allocate, 1 = post-index, 2 = offset, 3 = pre-index
        let is_load = (w & 0x0040_0000) != 0;
        let byte_off = sign_extend(u64::from((w >> 15) & 0x7F), 7) * i64::from(bytes);
        let rt2 = (w >> 10) & 0x1F;
        let base = rx_sp(rn, true);
        let ea = if mode == 1 {
            base.clone()
        } else {
            format!("({base} + (uint64_t)({byte_off}LL))")
        };
        out.push(format!("{{ uint64_t _ea = {ea};"));
        if is_load && bytes == 16 {
            // Read both before writing either, in case rt == rt2.
            out.push(format!(
                "RtA64V _v1 = rt_a64_load_q(_ea), _v2 = rt_a64_load_q(_ea + 16ULL); {} = _v1; {} = _v2;",
                v(rt),
                v(rt2)
            ));
        } else {
            emit_vreg_access(is_load, bytes, rt, "_ea", out);
            emit_vreg_access(is_load, bytes, rt2, &format!("(_ea + {bytes}ULL)"), out);
        }
        if mode == 1 || mode == 3 {
            wx_sp(
                rn,
                true,
                &format!("({base} + (uint64_t)({byte_off}LL))"),
                out,
            );
        }
        out.push("}".to_string());
        return;
    }

    // LDR / STR (B, H, S, D, Q): size 00 with opc 1x is the 128-bit form.
    let size = (w >> 30) & 3;
    let opc = (w >> 22) & 3;
    let is_load = (opc & 1) != 0;
    let bytes = if (opc & 2) != 0 {
        if size != 0 {
            trap(rva, w, out);
            return;
        }
        16
    } else {
        1u32 << size
    };
    let log2 = bytes.trailing_zeros();
    if (w & 0x3F00_0000) == 0x3D00_0000 {
        // Unsigned scaled immediate
        let imm12 = u64::from((w >> 10) & 0xFFF) << log2;
        let addr = format!("({} + 0x{imm12:x}ULL)", rx_sp(rn, true));
        emit_vreg_access(is_load, bytes, rt, &addr, out);
        return;
    }
    if (w & 0x3F20_0000) == 0x3C00_0000 && ((w >> 10) & 3) != 2 {
        // Unscaled (LDUR/STUR), post-index or pre-index immediate
        let imm9 = sign_extend(u64::from((w >> 12) & 0x1FF), 9);
        let idx_mode = (w >> 10) & 3;
        let base = rx_sp(rn, true);
        let ea = if idx_mode == 1 {
            base.clone()
        } else {
            format!("({base} + (uint64_t)({imm9}LL))")
        };
        out.push(format!("{{ uint64_t _ea = {ea};"));
        emit_vreg_access(is_load, bytes, rt, "_ea", out);
        if idx_mode != 0 {
            wx_sp(rn, true, &format!("({base} + (uint64_t)({imm9}LL))"), out);
        }
        out.push("}".to_string());
        return;
    }
    if (w & 0x3F20_0C00) == 0x3C20_0800 {
        // Register offset
        let rm = (w >> 16) & 0x1F;
        let opt = (w >> 13) & 7;
        let shift = if (w >> 12) & 1 != 0 { log2 } else { 0 };
        let off = super::extend_reg_expr(&rx(rm, true), opt, shift);
        let addr = format!("({} + {off})", rx_sp(rn, true));
        emit_vreg_access(is_load, bytes, rt, &addr, out);
        return;
    }

    trap(rva, w, out);
}

/// Post-index writeback for the structure loads/stores: `Rm == 31` adds the transfer size.
fn emit_struct_writeback(w: u32, rn: u32, total_bytes: u32, out: &mut Vec<String>) {
    if (w & 0x0080_0000) == 0 {
        return;
    }
    let rm = (w >> 16) & 0x1F;
    let inc = if rm == 31 {
        format!("{total_bytes}ULL")
    } else {
        rx(rm, true)
    };
    wx_sp(rn, true, &format!("(_ea + {inc})"), out);
}

fn lift_ld_st_multiple(rva: u32, w: u32, out: &mut Vec<String>) {
    let q = (w & 0x4000_0000) != 0;
    let is_load = (w & 0x0040_0000) != 0;
    let opcode = (w >> 12) & 0xF;
    let size = (w >> 10) & 3;
    let rn = (w >> 5) & 0x1F;
    let rt = w & 0x1F;
    // (registers repeated, structure elements) per ARM ARM "LD1 (multiple structures)" etc.
    let (rpt, selem) = match opcode {
        0b0000 => (1, 4),
        0b0010 => (4, 1),
        0b0100 => (1, 3),
        0b0110 => (3, 1),
        0b0111 => (1, 1),
        0b1000 => (1, 2),
        0b1010 => (2, 1),
        _ => {
            trap(rva, w, out);
            return;
        }
    };
    if size == 3 && !q && selem != 1 {
        trap(rva, w, out);
        return;
    }
    let ebytes = 1u32 << size;
    let elements = lane_count(q, size);
    let bits = ebytes * 8;
    let field = UF[size as usize];
    out.push(format!("{{ uint64_t _ea = {};", rx_sp(rn, true)));
    if is_load && !q {
        for r in 0..rpt * selem {
            out.push(format!("{}.u64[1] = 0;", v((rt + r) % 32)));
        }
    }
    let mut offs = 0u32;
    for r in 0..rpt {
        for e in 0..elements {
            for s in 0..selem {
                let tt = (rt + r + s) % 32;
                if is_load {
                    out.push(format!(
                        "{}.{field}[{e}] = rd{bits}(_ea + {offs}ULL);",
                        v(tt)
                    ));
                } else {
                    out.push(format!(
                        "wr{bits}(_ea + {offs}ULL, {}.{field}[{e}]);",
                        v(tt)
                    ));
                }
                offs += ebytes;
            }
        }
    }
    emit_struct_writeback(w, rn, offs, out);
    out.push("}".to_string());
}

/// LD1-LD4 / ST1-ST4 (single structure, one lane of 1-4 consecutive registers) and LD1R-LD4R
/// (load and replicate to every lane), with optional post-index.
fn lift_ld_st_single(rva: u32, w: u32, out: &mut Vec<String>) {
    let q = (w & 0x4000_0000) != 0;
    let is_load = (w & 0x0040_0000) != 0;
    let r_bit = (w >> 21) & 1;
    let opcode = (w >> 13) & 7;
    let s_bit = (w >> 12) & 1;
    let size_field = (w >> 10) & 3;
    let rn = (w >> 5) & 0x1F;
    let rt = w & 0x1F;
    // Number of registers (structure elements): opcode<0>:R + 1.
    let selem = (((opcode & 1) << 1) | r_bit) + 1;
    let (size, index) = match opcode >> 1 {
        0 => (0, (u32::from(q) << 3) | (s_bit << 2) | size_field),
        1 if size_field & 1 == 0 => (1, (u32::from(q) << 2) | (s_bit << 1) | (size_field >> 1)),
        2 if size_field == 0 => (2, (u32::from(q) << 1) | s_bit),
        2 if size_field == 1 && s_bit == 0 => (3, u32::from(q)),
        3 if is_load && s_bit == 0 => (size_field, 0), // LDnR
        _ => {
            trap(rva, w, out);
            return;
        }
    };
    let ebytes = 1u32 << size;
    let bits = ebytes * 8;
    let field = UF[size as usize];
    out.push(format!("{{ uint64_t _ea = {};", rx_sp(rn, true)));
    if opcode >> 1 == 3 {
        // Read every element before writing any register, then replicate each to all lanes.
        for k in 0..selem {
            out.push(format!(
                "{} _e{k} = rd{bits}(_ea + {}ULL);",
                UT[size as usize],
                k * ebytes
            ));
        }
        for k in 0..selem {
            out.push(format!(
                "{{ RtA64V _r = {{0}}; for (int _i = 0; _i < {}; _i++) _r.{field}[_i] = _e{k}; {} = _r; }}",
                lane_count(q, size),
                v((rt + k) % 32)
            ));
        }
    } else {
        for k in 0..selem {
            let reg = v((rt + k) % 32);
            let addr = format!("_ea + {}ULL", k * ebytes);
            if is_load {
                out.push(format!("{reg}.{field}[{index}] = rd{bits}({addr});"));
            } else {
                out.push(format!("wr{bits}({addr}, {reg}.{field}[{index}]);"));
            }
        }
    }
    emit_struct_writeback(w, rn, selem * ebytes, out);
    out.push("}".to_string());
}

// ---------------------------------------------------------------------------------------------
// Data processing
// ---------------------------------------------------------------------------------------------

/// SIMD & FP data processing (op0 = x111).
pub(super) fn lift_data_processing(rva: u32, w: u32, out: &mut Vec<String>) {
    let handled = if crypto(w, out) {
        true
    } else if (w & 0x5F00_0000) == 0x1E00_0000 {
        scalar_fp(w, out)
    } else if (w & 0x5F00_0000) == 0x1F00_0000 {
        fp_dp3(w, out)
    } else if (w & 0x9F00_0000) == 0x0E00_0000 || (w & 0x9F00_0000) == 0x0F00_0000 {
        advsimd_vector(w, out)
    } else if (w & 0xDF00_0000) == 0x5E00_0000 || (w & 0xDF00_0000) == 0x5F00_0000 {
        advsimd_scalar(w, out)
    } else {
        false
    };
    if !handled {
        trap(rva, w, out);
    }
}

// ---- Cryptographic extensions -----------------------------------------------------------------

/// AES, SHA-1, SHA-256, SHA-512 and SHA-3 (EOR3, RAX1, XAR, BCAX). The hashing and AES rounds
/// run in `rt_a64_*` helpers of the runtime, which use the host's own instructions on ARM64.
fn crypto(w: u32, out: &mut Vec<String>) -> bool {
    let rd = w & 0x1F;
    let rn = (w >> 5) & 0x1F;
    let rm = (w >> 16) & 0x1F;
    // AESE / AESD / AESMC / AESIMC
    if (w & 0xFFFE_0C00) == 0x4E28_0800 {
        let opcode = (w >> 12) & 0x1F;
        if !(4..=7).contains(&opcode) {
            return false;
        }
        out.push(format!("rt_a64_aes({}u, {rd}u, {rn}u);", opcode - 4));
        return true;
    }
    // SHA1C / SHA1P / SHA1M / SHA1SU0 / SHA256H / SHA256H2 / SHA256SU1 (three registers)
    if (w & 0xFFE0_8C00) == 0x5E00_0000 {
        match (w >> 12) & 7 {
            op @ 0..=3 => out.push(format!("rt_a64_sha1({op}u, {rd}u, {rn}u, {rm}u);")),
            op @ 4..=6 => out.push(format!("rt_a64_sha256({}u, {rd}u, {rn}u, {rm}u);", op - 4)),
            _ => return false,
        }
        return true;
    }
    // SHA1H / SHA1SU1 / SHA256SU0 (two registers)
    if (w & 0xFFFE_0C00) == 0x5E28_0800 {
        match (w >> 12) & 0x1F {
            0 => out.push(format!("rt_a64_sha1(4u, {rd}u, {rn}u, {rn}u);")),
            1 => out.push(format!("rt_a64_sha1(5u, {rd}u, {rn}u, {rn}u);")),
            2 => out.push(format!("rt_a64_sha256(3u, {rd}u, {rn}u, {rn}u);")),
            _ => return false,
        }
        return true;
    }
    // SHA512H / SHA512H2 / SHA512SU1 / RAX1
    if (w & 0xFFE0_F000) == 0xCE60_8000 {
        match (w >> 10) & 3 {
            3 => emit_lanes(
                out,
                rd,
                rn,
                rm,
                2,
                false,
                "_r.u64[_i] = _n.u64[_i] ^ ((_m.u64[_i] << 1) | (_m.u64[_i] >> 63));",
            ),
            op => out.push(format!("rt_a64_sha512({op}u, {rd}u, {rn}u, {rm}u);")),
        }
        return true;
    }
    // SHA512SU0
    if (w & 0xFFFF_FC00) == 0xCEC0_8000 {
        out.push(format!("rt_a64_sha512(3u, {rd}u, {rn}u, {rn}u);"));
        return true;
    }
    // EOR3 / BCAX: Vd = Vn ^ Vm ^ Va, Vd = Vn ^ (Vm & ~Va)
    if (w & 0xFFC0_8000) == 0xCE00_0000 {
        let ra = (w >> 10) & 0x1F;
        let op = if (w & 0x0020_0000) == 0 {
            "_m.u64[_i] ^ _a.u64[_i]"
        } else {
            "_m.u64[_i] & ~_a.u64[_i]"
        };
        out.push(format!("{{ RtA64V _a = {}; (void)_a;", v(ra)));
        emit_lanes(
            out,
            rd,
            rn,
            rm,
            2,
            false,
            &format!("_r.u64[_i] = _n.u64[_i] ^ ({op});"),
        );
        out.push("}".to_string());
        return true;
    }
    // XAR: each doubleword of Vn ^ Vm rotated right by imm6
    if (w & 0xFFE0_0000) == 0xCE80_0000 {
        let imm6 = (w >> 10) & 0x3F;
        let rot = if imm6 == 0 {
            "_x".to_string()
        } else {
            format!("((_x >> {imm6}) | (_x << {}))", 64 - imm6)
        };
        emit_lanes(
            out,
            rd,
            rn,
            rm,
            2,
            false,
            &format!("uint64_t _x = _n.u64[_i] ^ _m.u64[_i]; _r.u64[_i] = {rot};"),
        );
        return true;
    }
    false
}

// ---- Scalar floating point --------------------------------------------------------------------

fn scalar_fp(w: u32, out: &mut Vec<String>) -> bool {
    if (w & 0x0020_0000) == 0 {
        return fp_fixed_conversion(w, out);
    }
    if (w & 0x8000_0000) != 0 && ((w >> 10) & 0x3F) != 0 {
        return false; // M = 1 is unallocated outside the conversions
    }
    match (w >> 10) & 3 {
        1 => fp_cond_compare(w, out),
        2 => fp_dp2(w, out),
        3 => fp_cond_select(w, out),
        _ if (w >> 10) & 0x3F == 0 => fp_int_conversion(w, out),
        _ if (w >> 10) & 0x1F == 0x10 => fp_dp1(w, out),
        _ if (w >> 10) & 0xF == 0x8 => fp_compare(w, out),
        _ if (w >> 10) & 0x7 == 0x4 => fp_mov_imm(w, out),
        _ => false,
    }
}

/// VFPExpandImm: the 8-bit FMOV immediate as a float or double bit pattern.
fn vfp_expand_imm(imm8: u32, double: bool) -> u64 {
    let sign = u64::from((imm8 >> 7) & 1);
    let b6 = u64::from((imm8 >> 6) & 1);
    let exp_low = u64::from((imm8 >> 4) & 3);
    let frac = u64::from(imm8 & 0xF);
    if double {
        let exp = ((b6 ^ 1) << 10) | (if b6 != 0 { 0xFF << 2 } else { 0 }) | exp_low;
        (sign << 63) | (exp << 52) | (frac << 48)
    } else {
        let exp = ((b6 ^ 1) << 7) | (if b6 != 0 { 0x1F << 2 } else { 0 }) | exp_low;
        (sign << 31) | (exp << 23) | (frac << 19)
    }
}

fn fp_mov_imm(w: u32, out: &mut Vec<String>) -> bool {
    let Some(fp) = fp_from_ftype((w >> 22) & 3) else {
        return false;
    };
    let bits = vfp_expand_imm((w >> 13) & 0xFF, fp.size == 3);
    out.push(format!("rt_a64_set_u64({}, 0x{bits:x}ULL);", w & 0x1F));
    true
}

fn fp_dp1(w: u32, out: &mut Vec<String>) -> bool {
    let ftype = (w >> 22) & 3;
    let opcode = (w >> 15) & 0x3F;
    let rn = (w >> 5) & 0x1F;
    let rd = w & 0x1F;
    let Some(fp) = fp_from_ftype(ftype) else {
        return false;
    };
    let x = sreg(rn, fp);
    let s = fp.name;
    match opcode {
        0 => out.push(format!(
            "rt_a64_set_u64({rd}, (uint64_t){}.{}[0]);",
            v(rn),
            UF[fp.size as usize]
        )),
        1 => set_scalar(rd, fp, &format!("rt_a64_fabs_{s}({x})"), out),
        2 => set_scalar(rd, fp, &format!("rt_a64_fneg_{s}({x})"), out),
        3 => set_scalar(rd, fp, &format!("rt_a64_fsqrt_{s}({x})"), out),
        4 if ftype == 1 => set_scalar(rd, F32, &format!("(float){x}"), out),
        5 if ftype == 0 => set_scalar(rd, F64, &format!("(double){x}"), out),
        8..=15 if opcode != 13 => {
            let mode = [0, 1, 2, 3, 4, 0, 5, 6][(opcode - 8) as usize];
            set_scalar(rd, fp, &format!("rt_a64_frint_{s}({x}, {mode}u)"), out);
        }
        _ => return false,
    }
    true
}

fn fp_binop_expr(fp: Fp, opcode: u32, a: &str, b: &str) -> Option<String> {
    let s = fp.name;
    Some(match opcode {
        0 => format!("rt_a64_fmul_{s}({a}, {b})"),
        1 => format!("rt_a64_fdiv_{s}({a}, {b})"),
        2 => format!("rt_a64_fadd_{s}({a}, {b})"),
        3 => format!("rt_a64_fsub_{s}({a}, {b})"),
        4 => format!("rt_a64_fmax_{s}({a}, {b})"),
        5 => format!("rt_a64_fmin_{s}({a}, {b})"),
        6 => format!("rt_a64_fmaxnm_{s}({a}, {b})"),
        7 => format!("rt_a64_fminnm_{s}({a}, {b})"),
        8 => format!("rt_a64_fneg_{s}(rt_a64_fmul_{s}({a}, {b}))"),
        _ => return None,
    })
}

fn fp_dp2(w: u32, out: &mut Vec<String>) -> bool {
    let Some(fp) = fp_from_ftype((w >> 22) & 3) else {
        return false;
    };
    let rm = (w >> 16) & 0x1F;
    let opcode = (w >> 12) & 0xF;
    let rn = (w >> 5) & 0x1F;
    let rd = w & 0x1F;
    let Some(expr) = fp_binop_expr(fp, opcode, &sreg(rn, fp), &sreg(rm, fp)) else {
        return false;
    };
    set_scalar(rd, fp, &expr, out);
    true
}

fn fp_dp3(w: u32, out: &mut Vec<String>) -> bool {
    if (w & 0x8000_0000) != 0 {
        return false;
    }
    let Some(fp) = fp_from_ftype((w >> 22) & 3) else {
        return false;
    };
    let o1 = (w >> 21) & 1;
    let rm = (w >> 16) & 0x1F;
    let o0 = (w >> 15) & 1;
    let ra = (w >> 10) & 0x1F;
    let rn = (w >> 5) & 0x1F;
    let rd = w & 0x1F;
    let s = fp.name;
    let neg = |x: String| format!("rt_a64_fneg_{s}({x})");
    let (a, n) = match (o1, o0) {
        (0, 0) => (sreg(ra, fp), sreg(rn, fp)),      // FMADD: a + n*m
        (0, _) => (sreg(ra, fp), neg(sreg(rn, fp))), // FMSUB: a - n*m
        (_, 0) => (neg(sreg(ra, fp)), neg(sreg(rn, fp))), // FNMADD: -a - n*m
        _ => (neg(sreg(ra, fp)), sreg(rn, fp)),      // FNMSUB: -a + n*m
    };
    set_scalar(
        rd,
        fp,
        &format!("rt_a64_fmadd_{s}({a}, {n}, {})", sreg(rm, fp)),
        out,
    );
    true
}

fn fp_compare(w: u32, out: &mut Vec<String>) -> bool {
    let Some(fp) = fp_from_ftype((w >> 22) & 3) else {
        return false;
    };
    if (w >> 14) & 3 != 0 {
        return false;
    }
    let rm = (w >> 16) & 0x1F;
    let rn = (w >> 5) & 0x1F;
    let with_zero = (w >> 3) & 1 != 0;
    let b = if with_zero {
        format!("({})0", fp.ctype)
    } else {
        sreg(rm, fp)
    };
    // FCMP and FCMPE differ only in which NaNs raise Invalid Operation.
    out.push(format!(
        "rt_a64_fcmp_{}(c, {}, {b});",
        fp.name,
        sreg(rn, fp)
    ));
    true
}

fn fp_cond_compare(w: u32, out: &mut Vec<String>) -> bool {
    let Some(fp) = fp_from_ftype((w >> 22) & 3) else {
        return false;
    };
    let rm = (w >> 16) & 0x1F;
    let cond = arm64_cond((w >> 12) & 0xF);
    let rn = (w >> 5) & 0x1F;
    let nzcv = w & 0xF;
    out.push(format!(
        "if ({cond}) rt_a64_fcmp_{}(c, {}, {}); else {{ c->sf = {}; c->zf = {}; c->cf = {}; c->of = {}; }}",
        fp.name,
        sreg(rn, fp),
        sreg(rm, fp),
        (nzcv >> 3) & 1,
        (nzcv >> 2) & 1,
        (nzcv >> 1) & 1,
        nzcv & 1
    ));
    true
}

fn fp_cond_select(w: u32, out: &mut Vec<String>) -> bool {
    let Some(fp) = fp_from_ftype((w >> 22) & 3) else {
        return false;
    };
    let rm = (w >> 16) & 0x1F;
    let cond = arm64_cond((w >> 12) & 0xF);
    let rn = (w >> 5) & 0x1F;
    let rd = w & 0x1F;
    let field = UF[fp.size as usize];
    out.push(format!(
        "rt_a64_set_u64({rd}, (uint64_t)({cond} ? {}.{field}[0] : {}.{field}[0]));",
        v(rn),
        v(rm)
    ));
    true
}

/// Float to integer conversion expression for a `dst_64`-bit destination register.
fn fp_to_int_expr(value: &str, signed: bool, dst_64: bool, mode: u32) -> String {
    let helper = match (signed, dst_64) {
        (true, true) => "rt_a64_cvt_s64",
        (false, true) => "rt_a64_cvt_u64",
        (true, false) => "rt_a64_cvt_s32",
        (false, false) => "rt_a64_cvt_u32",
    };
    let cast = if dst_64 { "uint64_t" } else { "uint32_t" };
    format!("({cast}){helper}((double)({value}), {mode}u)")
}

/// Integer to float conversion expression.
fn int_to_fp_expr(fp: Fp, src: &str, signed: bool, src_64: bool) -> String {
    let ity = match (signed, src_64) {
        (true, true) => "int64_t",
        (false, true) => "uint64_t",
        (true, false) => "int32_t",
        (false, false) => "uint32_t",
    };
    format!("({})({ity})({src})", fp.ctype)
}

fn fp_int_conversion(w: u32, out: &mut Vec<String>) -> bool {
    let sf = (w & 0x8000_0000) != 0;
    let ftype = (w >> 22) & 3;
    let rmode = (w >> 19) & 3;
    let opcode = (w >> 16) & 7;
    let rn = (w >> 5) & 0x1F;
    let rd = w & 0x1F;
    if (w & 0x2000_0000) != 0 {
        return false;
    }
    // FMOV between general and FP registers (bit copies)
    if opcode >= 6 {
        match (sf, ftype, rmode, opcode) {
            (false, 0, 0, 6) => wx(rd, false, &format!("{}.u32[0]", v(rn)), out),
            (false, 0, 0, 7) => out.push(format!(
                "rt_a64_set_u64({rd}, (uint64_t)(uint32_t){});",
                rx(rn, false)
            )),
            (true, 1, 0, 6) => wx(rd, true, &format!("{}.u64[0]", v(rn)), out),
            (true, 1, 0, 7) => out.push(format!("rt_a64_set_u64({rd}, {});", rx(rn, true))),
            (true, 2, 1, 6) => wx(rd, true, &format!("{}.u64[1]", v(rn)), out),
            (true, 2, 1, 7) => out.push(format!("{}.u64[1] = {};", v(rd), rx(rn, true))),
            _ => return false,
        }
        return true;
    }
    let Some(fp) = fp_from_ftype(ftype) else {
        return false;
    };
    let signed = opcode & 1 == 0;
    match (rmode, opcode) {
        // FCVT{N,P,M,Z}{S,U}: rmode is the rounding mode (nearest-even, +inf, -inf, zero)
        (_, 0 | 1) => wx(
            rd,
            sf,
            &fp_to_int_expr(&sreg(rn, fp), signed, sf, rmode),
            out,
        ),
        // FCVTA{S,U}: nearest, ties away
        (0, 4 | 5) => wx(rd, sf, &fp_to_int_expr(&sreg(rn, fp), signed, sf, 4), out),
        // SCVTF / UCVTF
        (0, 2 | 3) => set_scalar(rd, fp, &int_to_fp_expr(fp, &rx(rn, sf), signed, sf), out),
        _ => return false,
    }
    true
}

fn fp_fixed_conversion(w: u32, out: &mut Vec<String>) -> bool {
    let sf = (w & 0x8000_0000) != 0;
    let rmode = (w >> 19) & 3;
    let opcode = (w >> 16) & 7;
    let scale = (w >> 10) & 0x3F;
    let rn = (w >> 5) & 0x1F;
    let rd = w & 0x1F;
    let Some(fp) = fp_from_ftype((w >> 22) & 3) else {
        return false;
    };
    if (w & 0x2000_0000) != 0 || (!sf && scale < 32) {
        return false;
    }
    let fbits = 64 - scale;
    let signed = opcode & 1 == 0;
    match (rmode, opcode) {
        (0, 2 | 3) => {
            let suffix = if fp.size == 2 { "f" } else { "" };
            let value = int_to_fp_expr(fp, &rx(rn, sf), signed, sf);
            set_scalar(rd, fp, &format!("({value} / 0x1p{fbits}{suffix})"), out);
        }
        (3, 0 | 1) => {
            let value = format!("((double){} * 0x1p{fbits})", sreg(rn, fp));
            wx(rd, sf, &fp_to_int_expr(&value, signed, sf, 3), out);
        }
        _ => return false,
    }
    true
}

// ---- Advanced SIMD, vector forms ---------------------------------------------------------------

fn advsimd_vector(w: u32, out: &mut Vec<String>) -> bool {
    if (w & 0x9FF8_0400) == 0x0F00_0400 {
        return modified_immediate(w, out);
    }
    if (w & 0x9F80_0400) == 0x0F00_0400 {
        return shift_immediate(w, out, false);
    }
    if (w & 0x9F00_0400) == 0x0F00_0000 {
        return indexed_element(w, out, false);
    }
    if (w & 0x9FE0_8400) == 0x0E00_0400 {
        return copy(w, out);
    }
    if (w & 0x9F20_0400) == 0x0E20_0400 {
        return three_same(w, out, false);
    }
    if (w & 0x9F3E_0C00) == 0x0E30_0800 {
        return across_lanes(w, out);
    }
    if (w & 0x9F3E_0C00) == 0x0E20_0800 {
        return two_reg_misc(w, out, false);
    }
    if (w & 0x9F20_0C00) == 0x0E20_0000 {
        return three_different(w, out);
    }
    if (w & 0xBF20_8C00) == 0x0E00_0800 {
        return permute(w, out);
    }
    if (w & 0xBFE0_8400) == 0x2E00_0000 {
        return ext(w, out);
    }
    if (w & 0xBFE0_8C00) == 0x0E00_0000 {
        return table_lookup(w, out);
    }
    false
}

/// AdvSIMDExpandImm: the 64-bit pattern of a MOVI/MVNI/ORR/BIC/FMOV (vector) immediate.
fn advsimd_expand_imm(op: u32, cmode: u32, imm8: u32) -> u64 {
    let imm8 = u64::from(imm8);
    let rep32 = |x: u64| x | (x << 32);
    let rep16 = |x: u64| x.wrapping_mul(0x0001_0001_0001_0001);
    match cmode >> 1 {
        0 => rep32(imm8),
        1 => rep32(imm8 << 8),
        2 => rep32(imm8 << 16),
        3 => rep32(imm8 << 24),
        4 => rep16(imm8),
        5 => rep16(imm8 << 8),
        6 if cmode & 1 == 0 => rep32((imm8 << 8) | 0xFF),
        6 => rep32((imm8 << 16) | 0xFFFF),
        _ => match (cmode & 1, op) {
            (0, 0) => imm8.wrapping_mul(0x0101_0101_0101_0101),
            (0, _) => (0..8)
                .filter(|i| (imm8 >> i) & 1 != 0)
                .fold(0u64, |acc, i| acc | (0xFF << (8 * i))),
            (_, 0) => rep32(vfp_expand_imm(imm8 as u32, false)),
            _ => vfp_expand_imm(imm8 as u32, true),
        },
    }
}

fn modified_immediate(w: u32, out: &mut Vec<String>) -> bool {
    let q = (w & 0x4000_0000) != 0;
    let op = (w >> 29) & 1;
    let cmode = (w >> 12) & 0xF;
    let imm8 = (((w >> 16) & 7) << 5) | ((w >> 5) & 0x1F);
    let rd = w & 0x1F;
    if (w >> 11) & 1 != 0 || (cmode == 0xF && op == 1 && !q) {
        return false;
    }
    let imm = advsimd_expand_imm(op, cmode, imm8);
    let vd = v(rd);
    let hi = |e: &str| if q { e.to_string() } else { "0".to_string() };
    let is_orr_bic = cmode < 12 && (cmode & 1) == 1;
    if is_orr_bic {
        let (op_c, value) = if op == 0 {
            ("|", format!("0x{imm:x}ULL"))
        } else {
            ("&", format!("~0x{imm:x}ULL"))
        };
        out.push(format!(
            "{vd}.u64[0] = {vd}.u64[0] {op_c} {value}; {vd}.u64[1] = {};",
            hi(&format!("{vd}.u64[1] {op_c} {value}"))
        ));
    } else {
        // MOVI / MVNI / FMOV
        let value = if op == 1 && cmode < 14 { !imm } else { imm };
        out.push(format!(
            "{vd}.u64[0] = 0x{value:x}ULL; {vd}.u64[1] = {};",
            hi(&format!("0x{value:x}ULL"))
        ));
    }
    true
}

fn copy(w: u32, out: &mut Vec<String>) -> bool {
    let q = (w & 0x4000_0000) != 0;
    let op = (w >> 29) & 1;
    let imm5 = (w >> 16) & 0x1F;
    let imm4 = (w >> 11) & 0xF;
    let rn = (w >> 5) & 0x1F;
    let rd = w & 0x1F;
    let size = imm5.trailing_zeros();
    if size > 3 {
        return false;
    }
    let index = imm5 >> (size + 1);
    let field = UF[size as usize];
    match (op, imm4) {
        (0, 0b0000) if size < 3 || q => emit_lanes(
            out,
            rd,
            rn,
            rn,
            lane_count(q, size),
            false,
            &format!("_r.{field}[_i] = _n.{field}[{index}];"),
        ),
        (0, 0b0001) if size < 3 || q => emit_lanes(
            out,
            rd,
            rn,
            rn,
            lane_count(q, size),
            false,
            &format!("_r.{field}[_i] = ({}){};", UT[size as usize], rx(rn, true)),
        ),
        // SMOV
        (0, 0b0101) if size < 2 || (size == 2 && q) => wx(
            rd,
            q,
            &format!(
                "(uint64_t)(int64_t){}.{}[{index}]",
                v(rn),
                SF[size as usize]
            ),
            out,
        ),
        // UMOV
        (0, 0b0111) if (size < 3 && !q) || (size == 3 && q) => {
            wx(rd, q, &format!("(uint64_t){}.{field}[{index}]", v(rn)), out)
        }
        // INS (general)
        (0, 0b0011) if q => out.push(format!(
            "{}.{field}[{index}] = ({}){};",
            v(rd),
            UT[size as usize],
            rx(rn, true)
        )),
        // INS (element)
        (1, _) if q => {
            let src = imm4 >> size;
            out.push(format!(
                "{{ {} _e = {}.{field}[{src}]; {}.{field}[{index}] = _e; }}",
                UT[size as usize],
                v(rn),
                v(rd)
            ));
        }
        _ => return false,
    }
    true
}

/// Integer three-same operation for one lane; `None` when not handled.
fn int_three_same_lane(u: bool, size: u32, opcode: u32, count: u32) -> Option<String> {
    let f = UF[size as usize];
    let s = SF[size as usize];
    let ut = UT[size as usize];
    let st = ST[size as usize];
    let a = acc(size);
    let bits = 8u32 << size;
    let n = format!("_n.{f}[_i]");
    let m = format!("_m.{f}[_i]");
    let sn = format!("_n.{s}[_i]");
    let sm = format!("_m.{s}[_i]");
    let pair = |op: &dyn Fn(&str, &str) -> String| {
        let x = concat_lane(f, count, "2 * _i");
        let y = concat_lane(f, count, "2 * _i + 1");
        format!("_r.{f}[_i] = {};", op(&x, &y))
    };
    let smin = format!("(({st})((({ut})1) << {}))", bits - 1);
    let smax = format!("(({st})~(({ut})1 << {}))", bits - 1);
    Some(match (u, opcode) {
        (false, 0b00001) => format!(
            "{{ {st} _s; _r.{s}[_i] = __builtin_add_overflow({sn}, {sm}, &_s) ? ({sn} < 0 ? {smin} : {smax}) : _s; }}"
        ),
        (true, 0b00001) => {
            format!(
                "{{ {ut} _s = ({ut})({n} + {m}); _r.{f}[_i] = _s < {n} ? ({ut})~({ut})0 : _s; }}"
            )
        }
        (false, 0b00101) => format!(
            "{{ {st} _s; _r.{s}[_i] = __builtin_sub_overflow({sn}, {sm}, &_s) ? ({sn} < 0 ? {smin} : {smax}) : _s; }}"
        ),
        (true, 0b00101) => format!("_r.{f}[_i] = {n} < {m} ? 0 : ({ut})({n} - {m});"),
        (false, 0b00110) => format!("_r.{f}[_i] = {};", mask(&format!("{sn} > {sm}"))),
        (true, 0b00110) => format!("_r.{f}[_i] = {};", mask(&format!("{n} > {m}"))),
        (false, 0b00111) => format!("_r.{f}[_i] = {};", mask(&format!("{sn} >= {sm}"))),
        (true, 0b00111) => format!("_r.{f}[_i] = {};", mask(&format!("{n} >= {m}"))),
        // SSHL / USHL: shift by the signed low byte of each Vm lane; negative shifts right.
        (_, 0b01000) => {
            let right = if u {
                format!("(-_sh >= {bits} ? 0 : ({ut})({n} >> -_sh))")
            } else {
                format!("({ut})({sn} >> (-_sh >= {bits} ? {} : -_sh))", bits - 1)
            };
            format!(
                "{{ int _sh = (int8_t)_m.u8[_i * {}]; _r.{f}[_i] = _sh >= 0 ? (_sh >= {bits} ? 0 : ({ut})(({a}){n} << _sh)) : {right}; }}",
                1 << size
            )
        }
        (false, 0b01100) => format!("_r.{s}[_i] = {sn} > {sm} ? {sn} : {sm};"),
        (true, 0b01100) => format!("_r.{f}[_i] = {n} > {m} ? {n} : {m};"),
        (false, 0b01101) => format!("_r.{s}[_i] = {sn} < {sm} ? {sn} : {sm};"),
        (true, 0b01101) => format!("_r.{f}[_i] = {n} < {m} ? {n} : {m};"),
        (false, 0b01110) => {
            format!("_r.{f}[_i] = {sn} > {sm} ? ({ut})({n} - {m}) : ({ut})({m} - {n});")
        }
        (true, 0b01110) => {
            format!("_r.{f}[_i] = {n} > {m} ? ({ut})({n} - {m}) : ({ut})({m} - {n});")
        }
        (false, 0b01111) => format!(
            "_r.{f}[_i] = ({ut})(_d.{f}[_i] + ({sn} > {sm} ? ({ut})({n} - {m}) : ({ut})({m} - {n})));"
        ),
        (true, 0b01111) => format!(
            "_r.{f}[_i] = ({ut})(_d.{f}[_i] + ({n} > {m} ? ({ut})({n} - {m}) : ({ut})({m} - {n})));"
        ),
        (false, 0b10000) => format!("_r.{f}[_i] = ({ut})(({a}){n} + ({a}){m});"),
        (true, 0b10000) => format!("_r.{f}[_i] = ({ut})(({a}){n} - ({a}){m});"),
        (false, 0b10001) => format!("_r.{f}[_i] = {};", mask(&format!("({n} & {m}) != 0"))),
        (true, 0b10001) => format!("_r.{f}[_i] = {};", mask(&format!("{n} == {m}"))),
        (false, 0b10010) if size < 3 => {
            format!("_r.{f}[_i] = ({ut})(({a})_d.{f}[_i] + ({a}){n} * ({a}){m});")
        }
        (true, 0b10010) if size < 3 => {
            format!("_r.{f}[_i] = ({ut})(({a})_d.{f}[_i] - ({a}){n} * ({a}){m});")
        }
        (false, 0b10011) if size < 3 => format!("_r.{f}[_i] = ({ut})(({a}){n} * ({a}){m});"),
        (false, 0b10100) => {
            let x = concat_lane(s, count, "2 * _i");
            let y = concat_lane(s, count, "2 * _i + 1");
            format!("_r.{s}[_i] = {x} > {y} ? {x} : {y};")
        }
        (true, 0b10100) => pair(&|x, y| format!("{x} > {y} ? {x} : {y}")),
        (false, 0b10101) => {
            let x = concat_lane(s, count, "2 * _i");
            let y = concat_lane(s, count, "2 * _i + 1");
            format!("_r.{s}[_i] = {x} < {y} ? {x} : {y};")
        }
        (true, 0b10101) => pair(&|x, y| format!("{x} < {y} ? {x} : {y}")),
        (false, 0b10111) => pair(&|x, y| format!("({ut})(({a}){x} + ({a}){y})")),
        _ => return None,
    })
}

/// Floating-point three-same operation for one lane (`a` is size<1>, `fp` from size<0>).
fn fp_three_same_lane(u: bool, a: u32, opcode: u32, fp: Fp, count: u32) -> Option<String> {
    let f = fp.name;
    let uf = UF[fp.size as usize];
    let n = format!("_n.{f}[_i]");
    let m = format!("_m.{f}[_i]");
    let d = format!("_d.{f}[_i]");
    let x = concat_lane(f, count, "2 * _i");
    let y = concat_lane(f, count, "2 * _i + 1");
    let set = |e: String| format!("_r.{f}[_i] = {e};");
    let cmp = |c: String| format!("_r.{uf}[_i] = {};", mask(&c));
    Some(match (u, opcode, a) {
        (false, 0b11000, 0) => set(format!("rt_a64_fmaxnm_{f}({n}, {m})")),
        (false, 0b11000, _) => set(format!("rt_a64_fminnm_{f}({n}, {m})")),
        (false, 0b11001, 0) => set(format!("rt_a64_fmadd_{f}({d}, {n}, {m})")),
        (false, 0b11001, _) => set(format!("rt_a64_fmadd_{f}({d}, rt_a64_fneg_{f}({n}), {m})")),
        (false, 0b11010, 0) => set(format!("rt_a64_fadd_{f}({n}, {m})")),
        (false, 0b11010, _) => set(format!("rt_a64_fsub_{f}({n}, {m})")),
        (false, 0b11100, 0) => cmp(format!("{n} == {m}")),
        (false, 0b11110, 0) => set(format!("rt_a64_fmax_{f}({n}, {m})")),
        (false, 0b11110, _) => set(format!("rt_a64_fmin_{f}({n}, {m})")),
        (true, 0b11000, 0) => set(format!("rt_a64_fmaxnm_{f}({x}, {y})")),
        (true, 0b11000, _) => set(format!("rt_a64_fminnm_{f}({x}, {y})")),
        (true, 0b11010, 0) => set(format!("rt_a64_fadd_{f}({x}, {y})")),
        (true, 0b11010, _) => set(format!("rt_a64_fabs_{f}(rt_a64_fsub_{f}({n}, {m}))")),
        (true, 0b11011, 0) => set(format!("rt_a64_fmul_{f}({n}, {m})")),
        (true, 0b11100, 0) => cmp(format!("{n} >= {m}")),
        (true, 0b11100, _) => cmp(format!("{n} > {m}")),
        (true, 0b11101, 0) => cmp(format!("rt_a64_fabs_{f}({n}) >= rt_a64_fabs_{f}({m})")),
        (true, 0b11101, _) => cmp(format!("rt_a64_fabs_{f}({n}) > rt_a64_fabs_{f}({m})")),
        (true, 0b11110, 0) => set(format!("rt_a64_fmax_{f}({x}, {y})")),
        (true, 0b11110, _) => set(format!("rt_a64_fmin_{f}({x}, {y})")),
        (true, 0b11111, 0) => set(format!("rt_a64_fdiv_{f}({n}, {m})")),
        _ => return None,
    })
}

/// Three registers of the same type. `scalar` selects the AdvSIMD scalar encoding (one lane).
fn three_same(w: u32, out: &mut Vec<String>, scalar: bool) -> bool {
    let q = (w & 0x4000_0000) != 0;
    let u = (w & 0x2000_0000) != 0;
    let size = (w >> 22) & 3;
    let rm = (w >> 16) & 0x1F;
    let opcode = (w >> 11) & 0x1F;
    let rn = (w >> 5) & 0x1F;
    let rd = w & 0x1F;
    if opcode >= 0b11000 {
        let fp = fp_from_sz(size & 1);
        if !scalar && fp.size == 3 && !q {
            return false;
        }
        let scalar_ok = matches!(
            (u, opcode, size >> 1),
            (true, 0b11010, 1) | (_, 0b11100, _) | (true, 0b11101, _)
        );
        if scalar && !scalar_ok {
            return false;
        }
        let count = if scalar { 1 } else { lane_count(q, fp.size) };
        let Some(body) = fp_three_same_lane(u, size >> 1, opcode, fp, count) else {
            return false;
        };
        emit_lanes(out, rd, rn, rm, count, false, &body);
        return true;
    }
    if opcode == 0b00011 {
        if scalar {
            return false;
        }
        // Bitwise: AND / BIC / ORR / ORN / EOR / BSL / BIT / BIF on 64-bit chunks
        let n = "_n.u64[_i]";
        let m = "_m.u64[_i]";
        let d = "_d.u64[_i]";
        let expr = match (u, size) {
            (false, 0) => format!("{n} & {m}"),
            (false, 1) => format!("{n} & ~{m}"),
            (false, 2) => format!("{n} | {m}"),
            (false, _) => format!("{n} | ~{m}"),
            (true, 0) => format!("{n} ^ {m}"),
            (true, 1) => format!("({d} & {n}) | (~{d} & {m})"),
            (true, 2) => format!("({d} & ~{m}) | ({n} & {m})"),
            (true, _) => format!("({d} & {m}) | ({n} & ~{m})"),
        };
        emit_lanes(
            out,
            rd,
            rn,
            rm,
            if q { 2 } else { 1 },
            false,
            &format!("_r.u64[_i] = {expr};"),
        );
        return true;
    }
    if scalar {
        // Scalar integer three-same exists for these opcodes, 64-bit lanes except saturating ops.
        let ok = match opcode {
            0b00001 | 0b00101 => true,
            0b00110 | 0b00111 | 0b01000 | 0b10000 | 0b10001 => size == 3,
            _ => false,
        };
        if !ok {
            return false;
        }
    } else if size == 3 && !q {
        return false;
    }
    let count = if scalar { 1 } else { lane_count(q, size) };
    let Some(body) = int_three_same_lane(u, size, opcode, count) else {
        return false;
    };
    emit_lanes(out, rd, rn, rm, count, false, &body);
    true
}

/// Long, wide and narrow ops with mixed element sizes (SADDL, UADDW, SMULL, UMLAL, ...).
fn three_different(w: u32, out: &mut Vec<String>) -> bool {
    let q = (w & 0x4000_0000) != 0;
    let u = (w & 0x2000_0000) != 0;
    let size = (w >> 22) & 3;
    let rm = (w >> 16) & 0x1F;
    let opcode = (w >> 12) & 0xF;
    let rn = (w >> 5) & 0x1F;
    let rd = w & 0x1F;
    // PMULL / PMULL2: polynomial (carry-less) multiply of bytes or of one doubleword
    if opcode == 0b1110 && !u {
        if size != 0 && size != 3 {
            return false;
        }
        out.push(format!(
            "rt_a64_pmull({rd}u, {rn}u, {rm}u, {size}u, {});",
            u32::from(q)
        ));
        return true;
    }
    if size == 3 {
        return false;
    }
    let dsize = size + 1;
    let count = 8 >> size; // destination lanes
    let off = if q { count } else { 0 };
    let sf = UF[size as usize];
    let df = UF[dsize as usize];
    let dt = UT[dsize as usize];
    let a = acc(dsize);
    let signed = !u;
    let nx = extend(&format!("_n.{sf}[_i + {off}]"), size, dsize, signed);
    let mx = extend(&format!("_m.{sf}[_i + {off}]"), size, dsize, signed);
    let nw = format!("({a})_n.{df}[_i]");
    let dw = format!("({a})_d.{df}[_i]");
    // Absolute difference, computed in 64-bit signed arithmetic (sources are at most 32-bit).
    let (src_n, src_m) = if signed {
        (
            format!("(int64_t)_n.{}[_i + {off}]", SF[size as usize]),
            format!("(int64_t)_m.{}[_i + {off}]", SF[size as usize]),
        )
    } else {
        (
            format!("(int64_t)_n.{sf}[_i + {off}]"),
            format!("(int64_t)_m.{sf}[_i + {off}]"),
        )
    };
    let abd = format!("({a})({src_n} > {src_m} ? {src_n} - {src_m} : {src_m} - {src_n})");
    let expr = match opcode {
        0b0000 => format!("{nx} + {mx}"),
        0b0001 => format!("{nw} + {mx}"),
        0b0010 => format!("{nx} - {mx}"),
        0b0011 => format!("{nw} - {mx}"),
        0b0101 => format!("{dw} + {abd}"),
        0b0111 => abd,
        0b1000 => format!("{dw} + {nx} * {mx}"),
        0b1010 => format!("{dw} - {nx} * {mx}"),
        0b1100 => format!("{nx} * {mx}"),
        _ => return false,
    };
    emit_lanes(
        out,
        rd,
        rn,
        rm,
        count,
        false,
        &format!("_r.{df}[_i] = ({dt})({expr});"),
    );
    true
}

/// Integer two-register-misc operation for one lane; `None` when not handled.
fn int_two_reg_lane(u: bool, size: u32, opcode: u32, q: bool) -> Option<(String, u32, bool)> {
    let f = UF[size as usize];
    let s = SF[size as usize];
    let ut = UT[size as usize];
    let bits = 8u32 << size;
    let n = format!("_n.{f}[_i]");
    let sn = format!("_n.{s}[_i]");
    let count = lane_count(q, size);
    let lane = |e: String| Some((format!("_r.{f}[_i] = ({ut})({e});"), count, false));
    let cmp = |c: String| Some((format!("_r.{f}[_i] = {};", mask(&c)), count, false));
    match (u, opcode) {
        (false, 0b00000) if size < 3 => lane(format!("_n.{f}[_i ^ {}]", (8 >> size) - 1)),
        (false, 0b00001) if size == 0 => lane("_n.u8[_i ^ 1]".to_string()),
        (true, 0b00000) if size < 2 => lane(format!("_n.{f}[_i ^ {}]", (4 >> size) - 1)),
        // SADDLP / UADDLP / SADALP / UADALP: pairwise long add (optionally accumulate)
        (_, 0b00010) | (_, 0b00110) if size < 3 => {
            let dsize = size + 1;
            let df = UF[dsize as usize];
            let x = extend(&format!("_n.{f}[2 * _i]"), size, dsize, !u);
            let y = extend(&format!("_n.{f}[2 * _i + 1]"), size, dsize, !u);
            let accum = if opcode == 0b00110 {
                format!("({})_d.{df}[_i] + ", acc(dsize))
            } else {
                String::new()
            };
            Some((
                format!("_r.{df}[_i] = ({})({accum}{x} + {y});", UT[dsize as usize]),
                lane_count(q, dsize),
                false,
            ))
        }
        (false, 0b00100) if size < 3 => lane(format!(
            "rt_a64_cls(32u, (uint64_t)(uint32_t)(int32_t){sn}) - {}",
            32 - bits
        )),
        (true, 0b00100) if size < 3 => lane(format!("rt_a64_clz(32u, {n}) - {}", 32 - bits)),
        (false, 0b00101) if size == 0 => lane(format!("__builtin_popcount({n})")),
        (true, 0b00101) if size == 0 => lane(format!("~{n}")),
        (true, 0b00101) if size == 1 => Some((
            "_r.u8[_i] = (uint8_t)(rt_a64_rbit64(_n.u8[_i]) >> 56);".to_string(),
            lane_count(q, 0),
            false,
        )),
        (false, 0b01000) => cmp(format!("{sn} > 0")),
        (true, 0b01000) => cmp(format!("{sn} >= 0")),
        (false, 0b01001) => cmp(format!("{n} == 0")),
        (true, 0b01001) => cmp(format!("{sn} <= 0")),
        (false, 0b01010) => cmp(format!("{sn} < 0")),
        (false, 0b01011) => lane(format!("{sn} < 0 ? ({ut})(0 - ({}){n}) : {n}", acc(size))),
        (true, 0b01011) => lane(format!("0 - ({}){n}", acc(size))),
        // XTN / SQXTN / UQXTN / SQXTUN: narrow from 2*esize lanes into the low or high half
        (_, 0b10010) | (_, 0b10100) if size < 3 => {
            let wsize = size + 1;
            let wf = UF[wsize as usize];
            let ws = SF[wsize as usize];
            let umax = format!("(({ut})~({ut})0)");
            let smax = format!("(int64_t)(({})(({ut})~({ut})0 >> 1))", ST[size as usize]);
            let smin = format!("(-{smax} - 1)");
            let value = match (u, opcode) {
                (false, 0b10010) => format!("_n.{wf}[_i]"),
                (true, 0b10010) => format!(
                    "(_n.{ws}[_i] < 0 ? 0 : ((uint64_t)_n.{ws}[_i] > {umax} ? {umax} : _n.{wf}[_i]))"
                ),
                (false, _) => format!(
                    "((int64_t)_n.{ws}[_i] > {smax} ? {smax} : ((int64_t)_n.{ws}[_i] < {smin} ? {smin} : (int64_t)_n.{ws}[_i]))"
                ),
                (true, _) => format!("((uint64_t)_n.{wf}[_i] > {umax} ? {umax} : _n.{wf}[_i])"),
            };
            let half = 8 >> size;
            let off = if q { half } else { 0 };
            Some((format!("_r.{f}[_i + {off}] = ({ut})({value});"), half, q))
        }
        _ => None,
    }
}

/// Floating-point two-register-misc operation for one lane; `None` when not handled.
fn fp_two_reg_lane(u: bool, a: u32, opcode: u32, fp: Fp) -> Option<String> {
    let f = fp.name;
    let uf = UF[fp.size as usize];
    let n = format!("_n.{f}[_i]");
    let set = |e: String| Some(format!("_r.{f}[_i] = {e};"));
    let to_int = |signed: bool, mode: u32| {
        let ty = if fp.size == 3 {
            if signed {
                "rt_a64_cvt_s64"
            } else {
                "rt_a64_cvt_u64"
            }
        } else if signed {
            "rt_a64_cvt_s32"
        } else {
            "rt_a64_cvt_u32"
        };
        Some(format!(
            "_r.{uf}[_i] = ({}){ty}((double){n}, {mode}u);",
            UT[fp.size as usize]
        ))
    };
    let cmp = |c: String| Some(format!("_r.{uf}[_i] = {};", mask(&c)));
    let frint = |mode: u32| set(format!("rt_a64_frint_{f}({n}, {mode}u)"));
    match (u, opcode, a) {
        (false, 0b11000, 0) => frint(0),
        (false, 0b11000, _) => frint(1),
        (false, 0b11001, 0) => frint(2),
        (false, 0b11001, _) => frint(3),
        (true, 0b11000, 0) => frint(4),
        (true, 0b11001, 0) => frint(5),
        (true, 0b11001, _) => frint(6),
        (_, 0b11010, 0) => to_int(!u, 0),
        (_, 0b11010, _) => to_int(!u, 1),
        (_, 0b11011, 0) => to_int(!u, 2),
        (_, 0b11011, _) => to_int(!u, 3),
        (_, 0b11100, 0) => to_int(!u, 4),
        (_, 0b11101, 0) => {
            let src = if u {
                format!("_n.{uf}[_i]")
            } else {
                format!("_n.{}[_i]", SF[fp.size as usize])
            };
            set(format!("({}){src}", fp.ctype))
        }
        (false, 0b01100, 1) => cmp(format!("{n} > 0")),
        (true, 0b01100, 1) => cmp(format!("{n} >= 0")),
        (false, 0b01101, 1) => cmp(format!("{n} == 0")),
        (true, 0b01101, 1) => cmp(format!("{n} <= 0")),
        (false, 0b01110, 1) => cmp(format!("{n} < 0")),
        (false, 0b01111, 1) => set(format!("rt_a64_fabs_{f}({n})")),
        (true, 0b01111, 1) => set(format!("rt_a64_fneg_{f}({n})")),
        (true, 0b11111, 1) => set(format!("rt_a64_fsqrt_{f}({n})")),
        _ => None,
    }
}

fn two_reg_misc(w: u32, out: &mut Vec<String>, scalar: bool) -> bool {
    // Bit 30 is always set in the scalar encoding; scalar results go to lane 0.
    let q = !scalar && (w & 0x4000_0000) != 0;
    let u = (w & 0x2000_0000) != 0;
    let size = (w >> 22) & 3;
    let opcode = (w >> 12) & 0x1F;
    let rn = (w >> 5) & 0x1F;
    let rd = w & 0x1F;

    // FCVTN / FCVTL between single and double (vector only)
    if !scalar && !u && size == 1 && (opcode == 0b10110 || opcode == 0b10111) {
        if opcode == 0b10110 {
            let off = if q { 2 } else { 0 };
            emit_lanes(
                out,
                rd,
                rn,
                rn,
                2,
                q,
                &format!("_r.f32[_i + {off}] = (float)_n.f64[_i];"),
            );
        } else {
            let off = if q { 2 } else { 0 };
            emit_lanes(
                out,
                rd,
                rn,
                rn,
                2,
                false,
                &format!("_r.f64[_i] = (double)_n.f32[_i + {off}];"),
            );
        }
        return true;
    }

    let is_fp = opcode >= 0b11000 || (size >= 2 && (0b01100..=0b01111).contains(&opcode));
    if is_fp {
        let fp = fp_from_sz(size & 1);
        if !scalar && fp.size == 3 && !q {
            return false;
        }
        let count = if scalar { 1 } else { lane_count(q, fp.size) };
        let Some(body) = fp_two_reg_lane(u, size >> 1, opcode, fp) else {
            return false;
        };
        emit_lanes(out, rd, rn, rn, count, false, &body);
        return true;
    }
    if scalar {
        // Scalar integer forms: compares against zero, ABS and NEG on 64-bit lanes, and the
        // saturating narrows.
        let ok = match opcode {
            0b01000..=0b01011 => size == 3,
            0b10010 => u,
            0b10100 => true,
            _ => false,
        };
        if !ok {
            return false;
        }
    } else if size == 3 && !q && opcode != 0b10010 && opcode != 0b10100 {
        return false;
    }
    let Some((body, count, keep)) = int_two_reg_lane(u, size, opcode, q) else {
        return false;
    };
    emit_lanes(out, rd, rn, rn, if scalar { 1 } else { count }, keep, &body);
    true
}

fn across_lanes(w: u32, out: &mut Vec<String>) -> bool {
    let q = (w & 0x4000_0000) != 0;
    let u = (w & 0x2000_0000) != 0;
    let size = (w >> 22) & 3;
    let opcode = (w >> 12) & 0x1F;
    let rn = (w >> 5) & 0x1F;
    let rd = w & 0x1F;

    // FMAXNMV / FMINNMV / FMAXV / FMINV (single precision, 4 lanes): pairwise tree as in the
    // ARM pseudocode, which fixes which NaN wins.
    if u && (opcode == 0b01100 || opcode == 0b01111) {
        if !q || size & 1 != 0 {
            return false;
        }
        let op = match (opcode, size >> 1) {
            (0b01100, 0) => "fmaxnm",
            (0b01100, _) => "fminnm",
            (_, 0) => "fmax",
            _ => "fmin",
        };
        let x = v(rn);
        out.push(format!(
            "rt_a64_set_f32({rd}, rt_a64_{op}_f32(rt_a64_{op}_f32({x}.f32[0], {x}.f32[1]), rt_a64_{op}_f32({x}.f32[2], {x}.f32[3])));"
        ));
        return true;
    }

    if size == 3 || (size == 2 && !q) {
        return false;
    }
    let count = lane_count(q, size);
    let f = UF[size as usize];
    let s = SF[size as usize];
    let (dsize, init, step) = match (u, opcode) {
        (_, 0b00011) => {
            let x = extend(&format!("_n.{f}[_i]"), size, 3, !u);
            (size + 1, "0".to_string(), format!("_acc = _acc + {x};"))
        }
        (false, 0b01010) => (
            size,
            format!("_n.{s}[0]"),
            format!("if (_n.{s}[_i] > _acc) _acc = _n.{s}[_i];"),
        ),
        (true, 0b01010) => (
            size,
            format!("_n.{f}[0]"),
            format!("if (_n.{f}[_i] > _acc) _acc = _n.{f}[_i];"),
        ),
        (false, 0b11010) => (
            size,
            format!("_n.{s}[0]"),
            format!("if (_n.{s}[_i] < _acc) _acc = _n.{s}[_i];"),
        ),
        (true, 0b11010) => (
            size,
            format!("_n.{f}[0]"),
            format!("if (_n.{f}[_i] < _acc) _acc = _n.{f}[_i];"),
        ),
        (false, 0b11011) => (size, "0".to_string(), format!("_acc = _acc + _n.{f}[_i];")),
        _ => return false,
    };
    let signed_compare = !u && (opcode == 0b01010 || opcode == 0b11010);
    let acc_ty = if signed_compare {
        "int64_t"
    } else {
        "uint64_t"
    };
    out.push(format!(
        "{{ RtA64V _n = {}; {acc_ty} _acc = {init}; for (int _i = 0; _i < {count}; _i++) {{ {step} }} rt_a64_set_u64({rd}, (uint64_t)({})_acc); }}",
        v(rn),
        UT[dsize as usize]
    ));
    true
}

/// Shift by immediate. `immh` picks the element size; `scalar` selects the one-lane encoding.
fn shift_immediate(w: u32, out: &mut Vec<String>, scalar: bool) -> bool {
    let q = (w & 0x4000_0000) != 0;
    let u = (w & 0x2000_0000) != 0;
    let immh = (w >> 19) & 0xF;
    let immhb = (w >> 16) & 0x7F;
    let opcode = (w >> 11) & 0x1F;
    let rn = (w >> 5) & 0x1F;
    let rd = w & 0x1F;
    let size = 31 - immh.leading_zeros(); // 0..=3
    let esize = 8u32 << size;
    let right = 2 * esize - immhb; // 1..=esize
    let left = immhb - esize; // 0..esize-1
    let f = UF[size as usize];
    let s = SF[size as usize];
    let ut = UT[size as usize];
    if scalar {
        let ok = match opcode {
            0b00000 | 0b00010 | 0b00100 | 0b00110 | 0b01010 => size == 3,
            0b01000 => u && size == 3,
            0b11100 | 0b11111 => size >= 2,
            _ => false,
        };
        if !ok {
            return false;
        }
    } else if size == 3 && !q && !matches!(opcode, 0b10000 | 0b10001 | 0b10100) {
        return false;
    }
    let count = if scalar { 1 } else { lane_count(q, size) };
    // Plain shift right of lane `_i`, as a 128-bit value so shifting by esize stays defined.
    let shr = |rounding: bool| {
        let src = if u {
            format!("(__int128)_n.{f}[_i]")
        } else {
            format!("(__int128)_n.{s}[_i]")
        };
        let round = if rounding {
            format!(" + ((__int128)1 << {})", right - 1)
        } else {
            String::new()
        };
        format!("({ut})(({src}{round}) >> {right})")
    };
    let (body, count, keep) = match (u, opcode) {
        (_, 0b00000) => (format!("_r.{f}[_i] = {};", shr(false)), count, false),
        (_, 0b00010) => (
            format!("_r.{f}[_i] = ({ut})(_d.{f}[_i] + {});", shr(false)),
            count,
            false,
        ),
        (_, 0b00100) => (format!("_r.{f}[_i] = {};", shr(true)), count, false),
        (_, 0b00110) => (
            format!("_r.{f}[_i] = ({ut})(_d.{f}[_i] + {});", shr(true)),
            count,
            false,
        ),
        // SRI: shift right and insert
        (true, 0b01000) => {
            let keep_mask = if right == esize {
                format!("({ut})~({ut})0")
            } else {
                format!("({ut})~(({ut})~({ut})0 >> {right})")
            };
            (
                format!(
                    "_r.{f}[_i] = ({ut})((_d.{f}[_i] & {keep_mask}) | {});",
                    shr(false)
                ),
                count,
                false,
            )
        }
        (false, 0b01010) => (
            format!("_r.{f}[_i] = ({ut})(({})_n.{f}[_i] << {left});", acc(size)),
            count,
            false,
        ),
        // SLI: shift left and insert
        (true, 0b01010) => (
            format!(
                "_r.{f}[_i] = ({ut})((_d.{f}[_i] & ~(({})~({ut})0 << {left})) | (({})_n.{f}[_i] << {left}));",
                acc(size),
                acc(size)
            ),
            count,
            false,
        ),
        // SHRN / RSHRN: narrow; here `size` is the destination element size
        (false, 0b10000 | 0b10001) if size < 3 => {
            let wf = UF[(size + 1) as usize];
            let round = if opcode == 0b10001 {
                format!(" + ((unsigned __int128)1 << {})", right - 1)
            } else {
                String::new()
            };
            let half = 8 >> size;
            let off = if q { half } else { 0 };
            (
                format!(
                    "_r.{f}[_i + {off}] = ({ut})(((unsigned __int128)_n.{wf}[_i]{round}) >> {right});"
                ),
                half,
                q,
            )
        }
        // SSHLL / USHLL (and SXTL / UXTL): `size` is the source element size
        (_, 0b10100) if size < 3 => {
            let dsize = size + 1;
            let df = UF[dsize as usize];
            let half = 8 >> size;
            let off = if q { half } else { 0 };
            let x = extend(&format!("_n.{f}[_i + {off}]"), size, dsize, !u);
            (
                format!("_r.{df}[_i] = ({})({x} << {left});", UT[dsize as usize]),
                half,
                false,
            )
        }
        // SCVTF / UCVTF (fixed point)
        (_, 0b11100) if size >= 2 => {
            let fp = fp_from_sz(size & 1);
            let src = if u {
                format!("_n.{f}[_i]")
            } else {
                format!("_n.{s}[_i]")
            };
            let suffix = if fp.size == 2 { "f" } else { "" };
            (
                format!(
                    "_r.{}[_i] = ({})({src}) / 0x1p{right}{suffix};",
                    fp.name, fp.ctype
                ),
                count,
                false,
            )
        }
        // FCVTZS / FCVTZU (fixed point)
        (_, 0b11111) if size >= 2 => {
            let fp = fp_from_sz(size & 1);
            let helper = match (u, size) {
                (false, 2) => "rt_a64_cvt_s32",
                (true, 2) => "rt_a64_cvt_u32",
                (false, _) => "rt_a64_cvt_s64",
                (true, _) => "rt_a64_cvt_u64",
            };
            (
                format!(
                    "_r.{f}[_i] = ({ut}){helper}((double)_n.{}[_i] * 0x1p{right}, 3u);",
                    fp.name
                ),
                count,
                false,
            )
        }
        _ => return false,
    };
    emit_lanes(out, rd, rn, rn, if scalar { 1 } else { count }, keep, &body);
    true
}

fn permute(w: u32, out: &mut Vec<String>) -> bool {
    let q = (w & 0x4000_0000) != 0;
    let size = (w >> 22) & 3;
    let rm = (w >> 16) & 0x1F;
    let opcode = (w >> 12) & 7;
    let rn = (w >> 5) & 0x1F;
    let rd = w & 0x1F;
    if size == 3 && !q {
        return false;
    }
    let count = lane_count(q, size);
    let f = UF[size as usize];
    let part = opcode >> 2;
    let pick = |idx: String| format!("((_i & 1) ? _m.{f}[{idx}] : _n.{f}[{idx}])");
    let src = match opcode & 3 {
        1 => concat_lane(f, count, &format!("2 * _i + {part}")), // UZP1 / UZP2
        2 => pick(format!("(_i & ~1) + {part}")),                // TRN1 / TRN2
        3 => pick(format!("{} + _i / 2", part * count / 2)),     // ZIP1 / ZIP2
        _ => return false,
    };
    emit_lanes(
        out,
        rd,
        rn,
        rm,
        count,
        false,
        &format!("_r.{f}[_i] = {src};"),
    );
    true
}

fn ext(w: u32, out: &mut Vec<String>) -> bool {
    let q = (w & 0x4000_0000) != 0;
    let rm = (w >> 16) & 0x1F;
    let imm4 = (w >> 11) & 0xF;
    let rn = (w >> 5) & 0x1F;
    let rd = w & 0x1F;
    if !q && imm4 >= 8 {
        return false;
    }
    let count = if q { 16 } else { 8 };
    let src = concat_lane("u8", count, &format!("_i + {imm4}"));
    emit_lanes(
        out,
        rd,
        rn,
        rm,
        count,
        false,
        &format!("_r.u8[_i] = {src};"),
    );
    true
}

fn table_lookup(w: u32, out: &mut Vec<String>) -> bool {
    let q = (w & 0x4000_0000) != 0;
    let rm = (w >> 16) & 0x1F;
    let len = ((w >> 13) & 3) + 1;
    let is_tbx = (w >> 12) & 1 != 0;
    let rn = (w >> 5) & 0x1F;
    let rd = w & 0x1F;
    let regs: Vec<String> = (0..len).map(|i| v((rn + i) % 32)).collect();
    let miss = if is_tbx { "_d.u8[_i]" } else { "0" };
    out.push(format!("{{ RtA64V _t[{len}] = {{ {} }};", regs.join(", ")));
    emit_lanes(
        out,
        rd,
        rm,
        rm,
        if q { 16 } else { 8 },
        false,
        &format!(
            "unsigned _k = _n.u8[_i]; _r.u8[_i] = _k < {} ? _t[_k / 16].u8[_k % 16] : {miss};",
            len * 16
        ),
    );
    out.push("}".to_string());
    true
}

/// Vector (or scalar) by element: MUL/MLA/MLS, SMULL/UMULL/SMLAL/UMLAL/SMLSL/UMLSL, FMUL/FMLA/FMLS.
fn indexed_element(w: u32, out: &mut Vec<String>, scalar: bool) -> bool {
    let q = (w & 0x4000_0000) != 0;
    let u = (w & 0x2000_0000) != 0;
    let size = (w >> 22) & 3;
    let l = (w >> 21) & 1;
    let m_bit = (w >> 20) & 1;
    let rm4 = (w >> 16) & 0xF;
    let opcode = (w >> 12) & 0xF;
    let h = (w >> 11) & 1;
    let rn = (w >> 5) & 0x1F;
    let rd = w & 0x1F;

    let is_fp = !u && matches!(opcode, 0b0001 | 0b0101 | 0b1001);
    if is_fp {
        if size < 2 {
            return false; // half precision
        }
        let fp = fp_from_sz(size & 1);
        let (index, rm) = if fp.size == 2 {
            ((h << 1) | l, (m_bit << 4) | rm4)
        } else if l == 0 {
            (h, (m_bit << 4) | rm4)
        } else {
            return false;
        };
        if !scalar && fp.size == 3 && !q {
            return false;
        }
        let f = fp.name;
        let elem = format!("_m.{f}[{index}]");
        let expr = match opcode {
            0b1001 => format!("rt_a64_fmul_{f}(_n.{f}[_i], {elem})"),
            0b0001 => format!("rt_a64_fmadd_{f}(_d.{f}[_i], _n.{f}[_i], {elem})"),
            _ => format!("rt_a64_fmadd_{f}(_d.{f}[_i], rt_a64_fneg_{f}(_n.{f}[_i]), {elem})"),
        };
        let count = if scalar { 1 } else { lane_count(q, fp.size) };
        emit_lanes(
            out,
            rd,
            rn,
            rm,
            count,
            false,
            &format!("_r.{f}[_i] = {expr};"),
        );
        return true;
    }
    if scalar {
        return false;
    }
    let (index, rm) = match size {
        1 => ((h << 2) | (l << 1) | m_bit, rm4),
        2 => ((h << 1) | l, (m_bit << 4) | rm4),
        _ => return false,
    };
    let f = UF[size as usize];
    let ut = UT[size as usize];
    let a = acc(size);
    let elem = format!("({a})_m.{f}[{index}]");
    let n = format!("({a})_n.{f}[_i]");
    let same = |expr: String| (format!("_r.{f}[_i] = ({ut})({expr});"), lane_count(q, size));
    let (body, count) = match (u, opcode) {
        (false, 0b1000) => same(format!("{n} * {elem}")),
        (true, 0b0000) => same(format!("({a})_d.{f}[_i] + {n} * {elem}")),
        (true, 0b0100) => same(format!("({a})_d.{f}[_i] - {n} * {elem}")),
        (_, 0b1010) | (_, 0b0010) | (_, 0b0110) => {
            let dsize = size + 1;
            let df = UF[dsize as usize];
            let da = acc(dsize);
            let half = 8 >> size;
            let off = if q { half } else { 0 };
            let x = extend(&format!("_n.{f}[_i + {off}]"), size, dsize, !u);
            let y = extend(&format!("_m.{f}[{index}]"), size, dsize, !u);
            let expr = match opcode {
                0b1010 => format!("{x} * {y}"),
                0b0010 => format!("({da})_d.{df}[_i] + {x} * {y}"),
                _ => format!("({da})_d.{df}[_i] - {x} * {y}"),
            };
            (
                format!("_r.{df}[_i] = ({})({expr});", UT[dsize as usize]),
                half,
            )
        }
        _ => return false,
    };
    emit_lanes(out, rd, rn, rm, count, false, &body);
    true
}

// ---- Advanced SIMD, scalar forms ---------------------------------------------------------------

fn advsimd_scalar(w: u32, out: &mut Vec<String>) -> bool {
    let rn = (w >> 5) & 0x1F;
    let rd = w & 0x1F;
    if (w & 0xDF80_0400) == 0x5F00_0400 && (w >> 19) & 0xF != 0 {
        return shift_immediate(w, out, true);
    }
    if (w & 0xDF00_0400) == 0x5F00_0000 {
        return indexed_element(w, out, true);
    }
    // DUP (element), scalar form: `mov s0, v1.s[2]`
    if (w & 0xFFE0_FC00) == 0x5E00_0400 {
        let imm5 = (w >> 16) & 0x1F;
        let size = imm5.trailing_zeros();
        if size > 3 {
            return false;
        }
        out.push(format!(
            "rt_a64_set_u64({rd}, (uint64_t){}.{}[{}]);",
            v(rn),
            UF[size as usize],
            imm5 >> (size + 1)
        ));
        return true;
    }
    if (w & 0xDF20_0400) == 0x5E20_0400 {
        return three_same(w, out, true);
    }
    if (w & 0xDF3E_0C00) == 0x5E30_0800 {
        return scalar_pairwise(w, out);
    }
    if (w & 0xDF3E_0C00) == 0x5E20_0800 {
        return two_reg_misc(w, out, true);
    }
    false
}

fn scalar_pairwise(w: u32, out: &mut Vec<String>) -> bool {
    let u = (w & 0x2000_0000) != 0;
    let size = (w >> 22) & 3;
    let opcode = (w >> 12) & 0x1F;
    let rn = (w >> 5) & 0x1F;
    let rd = w & 0x1F;
    let x = v(rn);
    if !u && opcode == 0b11011 && size == 3 {
        // ADDP Dd, Vn.2D
        out.push(format!("rt_a64_set_u64({rd}, {x}.u64[0] + {x}.u64[1]);"));
        return true;
    }
    if !u {
        return false;
    }
    let fp = fp_from_sz(size & 1);
    let op = match (opcode, size >> 1) {
        (0b01101, 0) => "fadd",
        (0b01100, 0) => "fmaxnm",
        (0b01100, _) => "fminnm",
        (0b01111, 0) => "fmax",
        (0b01111, _) => "fmin",
        _ => return false,
    };
    let f = fp.name;
    set_scalar(
        rd,
        fp,
        &format!("rt_a64_{op}_{f}({x}.{f}[0], {x}.{f}[1])"),
        out,
    );
    true
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn fmov_immediates_expand_like_vfp_expand_imm() {
        assert_eq!(vfp_expand_imm(0x70, true), 0x3FF0_0000_0000_0000); // 1.0
        assert_eq!(vfp_expand_imm(0xC8, true), 0xBFC8_0000_0000_0000); // -0.1875
        assert_eq!(vfp_expand_imm(0x04, false), 0x4020_0000); // 2.5f
        assert_eq!(vfp_expand_imm(0x7F, false), 0x3FF8_0000); // 1.9375f
    }

    #[test]
    fn advsimd_immediates_expand() {
        assert_eq!(advsimd_expand_imm(0, 0b0100, 0xAB), 0x00AB_0000_00AB_0000);
        assert_eq!(advsimd_expand_imm(1, 0b1101, 0x05), 0x0005_FFFF_0005_FFFF);
        assert_eq!(advsimd_expand_imm(0, 0b1100, 0x05), 0x0000_05FF_0000_05FF);
        assert_eq!(advsimd_expand_imm(1, 0b1110, 0xA5), 0xFF00_FF00_00FF_00FF);
        assert_eq!(advsimd_expand_imm(0, 0b1110, 0x3C), 0x3C3C_3C3C_3C3C_3C3C);
        assert_eq!(advsimd_expand_imm(1, 0b1111, 0x70), 0x3FF0_0000_0000_0000);
    }
}
