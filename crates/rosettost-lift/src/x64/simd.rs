//! Vector instructions: SSE through SSE4.2, AVX, AVX2, FMA, F16C, AES-NI, PCLMULQDQ and SHA.
//!
//! Each instruction loads its sources into `RtV` temporaries (32 bytes, a whole ymm register),
//! calls an `rt_v_*` helper from the generated runtime (rosettost-codegen's `x64_simd_glue`)
//! and writes the destination back. A legacy SSE write keeps bits 255:128 of the destination
//! register, a VEX.128 write zeroes them and a VEX.256 write sets all 256 bits, as on the CPU.
//! EVEX (AVX-512) encodings are left to trap: CPUID does not report AVX-512.

use super::{emit_cvt_to_int, mem_addr_expr, op_bit_width, read_op, read_xmm_f64, write_op};
use iced_x86::{EncodingKind, Instruction, OpKind, Register};
use rosettost_pe::PeFile;

#[derive(Clone, Copy, PartialEq, Eq)]
enum Shape {
    /// Two sources: legacy `op0 = op0 . op1`, VEX `op0 = op1 . op2`.
    Bin,
    /// One source: `op0 = f(op1)`.
    Un,
}

/// Legacy SSE forms that the main match in x64.rs lifts itself.
const LEGACY_ELSEWHERE: &[&str] = &[
    "xorps",
    "xorpd",
    "pxor",
    "movaps",
    "movups",
    "movapd",
    "movupd",
    "movdqa",
    "movdqu",
    "movntdq",
    "movntps",
    "movntpd",
    "movq",
    "movsd",
    "movss",
    "movd",
    "cvtsi2sd",
    "cvttsd2si",
    "cvtsd2si",
    "ucomisd",
    "comisd",
    "ucomiss",
    "comiss",
    "cvtsi2ss",
    "cvttss2si",
    "cvtss2si",
    "cvtss2sd",
    "cvtsd2ss",
    "pand",
    "andps",
    "andpd",
    "por",
    "orps",
    "orpd",
    "pandn",
    "andnps",
    "andnpd",
    "pcmpeqb",
    "pcmpeqw",
    "pcmpeqd",
    "pcmpgtb",
    "pmovmskb",
    "pshufd",
    "punpcklbw",
    "punpcklwd",
    "punpckldq",
    "unpcklps",
    "punpcklqdq",
    "unpcklpd",
    "movlhps",
    "movhlps",
    "pslldq",
    "psrldq",
    "pminub",
    "pmaxub",
    "paddb",
    "psubb",
    "paddd",
    "psubd",
    "paddq",
    "psubq",
    "movhpd",
    "movhps",
    "movlpd",
    "movlps",
    "pshuflw",
    "pshufhw",
    "packuswb",
    "cvtps2pd",
    "cvtpd2ps",
    "cvtdq2pd",
    "cvtdq2ps",
    "pinsrw",
    "pextrw",
    "pmaxsd",
    "pminsd",
    "paddw",
    "psubw",
    "psllq",
    "psrlq",
    "pslld",
    "psrld",
    "psrad",
    "shufpd",
    "punpckhbw",
    "punpckhwd",
    "punpckhdq",
    "unpckhps",
    "punpckhqdq",
    "unpckhpd",
    "cvttpd2dq",
    "roundsd",
    "roundss",
    "cmpsd",
    "cmpss",
    "pmovsxdq",
    "pinsrb",
];

/// Instructions with one `rt_v_<helper>` call; the first name is the mnemonic without the VEX
/// `v`, the second the helper.
const GENERIC: &[(&str, &str, Shape)] = &[
    ("paddb", "paddb", Shape::Bin),
    ("paddw", "paddw", Shape::Bin),
    ("paddd", "paddd", Shape::Bin),
    ("paddq", "paddq", Shape::Bin),
    ("psubb", "psubb", Shape::Bin),
    ("psubw", "psubw", Shape::Bin),
    ("psubd", "psubd", Shape::Bin),
    ("psubq", "psubq", Shape::Bin),
    ("paddsb", "paddsb", Shape::Bin),
    ("paddsw", "paddsw", Shape::Bin),
    ("paddusb", "paddusb", Shape::Bin),
    ("paddusw", "paddusw", Shape::Bin),
    ("psubsb", "psubsb", Shape::Bin),
    ("psubsw", "psubsw", Shape::Bin),
    ("psubusb", "psubusb", Shape::Bin),
    ("psubusw", "psubusw", Shape::Bin),
    ("pmullw", "pmullw", Shape::Bin),
    ("pmulhw", "pmulhw", Shape::Bin),
    ("pmulhuw", "pmulhuw", Shape::Bin),
    ("pmulld", "pmulld", Shape::Bin),
    ("pmulhrsw", "pmulhrsw", Shape::Bin),
    ("pavgb", "pavgb", Shape::Bin),
    ("pavgw", "pavgw", Shape::Bin),
    ("pand", "pand", Shape::Bin),
    ("pandn", "pandn", Shape::Bin),
    ("por", "por", Shape::Bin),
    ("pxor", "pxor", Shape::Bin),
    ("andps", "pand", Shape::Bin),
    ("andpd", "pand", Shape::Bin),
    ("andnps", "pandn", Shape::Bin),
    ("andnpd", "pandn", Shape::Bin),
    ("orps", "por", Shape::Bin),
    ("orpd", "por", Shape::Bin),
    ("xorps", "pxor", Shape::Bin),
    ("xorpd", "pxor", Shape::Bin),
    ("pcmpeqb", "pcmpeqb", Shape::Bin),
    ("pcmpeqw", "pcmpeqw", Shape::Bin),
    ("pcmpeqd", "pcmpeqd", Shape::Bin),
    ("pcmpeqq", "pcmpeqq", Shape::Bin),
    ("pcmpgtb", "pcmpgtb", Shape::Bin),
    ("pcmpgtw", "pcmpgtw", Shape::Bin),
    ("pcmpgtd", "pcmpgtd", Shape::Bin),
    ("pcmpgtq", "pcmpgtq", Shape::Bin),
    ("pminub", "pminub", Shape::Bin),
    ("pminuw", "pminuw", Shape::Bin),
    ("pminud", "pminud", Shape::Bin),
    ("pminsb", "pminsb", Shape::Bin),
    ("pminsw", "pminsw", Shape::Bin),
    ("pminsd", "pminsd", Shape::Bin),
    ("pmaxub", "pmaxub", Shape::Bin),
    ("pmaxuw", "pmaxuw", Shape::Bin),
    ("pmaxud", "pmaxud", Shape::Bin),
    ("pmaxsb", "pmaxsb", Shape::Bin),
    ("pmaxsw", "pmaxsw", Shape::Bin),
    ("pmaxsd", "pmaxsd", Shape::Bin),
    ("psignb", "psignb", Shape::Bin),
    ("psignw", "psignw", Shape::Bin),
    ("psignd", "psignd", Shape::Bin),
    ("psllvd", "psllvd", Shape::Bin),
    ("psllvq", "psllvq", Shape::Bin),
    ("psrlvd", "psrlvd", Shape::Bin),
    ("psrlvq", "psrlvq", Shape::Bin),
    ("psravd", "psravd", Shape::Bin),
    ("addps", "addps", Shape::Bin),
    ("addpd", "addpd", Shape::Bin),
    ("subps", "subps", Shape::Bin),
    ("subpd", "subpd", Shape::Bin),
    ("mulps", "mulps", Shape::Bin),
    ("mulpd", "mulpd", Shape::Bin),
    ("divps", "divps", Shape::Bin),
    ("divpd", "divpd", Shape::Bin),
    ("minps", "minps", Shape::Bin),
    ("minpd", "minpd", Shape::Bin),
    ("maxps", "maxps", Shape::Bin),
    ("maxpd", "maxpd", Shape::Bin),
    ("cmpps", "cmpps", Shape::Bin),
    ("cmppd", "cmppd", Shape::Bin),
    ("blendps", "blendps", Shape::Bin),
    ("blendpd", "blendpd", Shape::Bin),
    ("pblendd", "pblendd", Shape::Bin),
    ("pblendw", "pblendw", Shape::Bin),
    ("addsubps", "addsubps", Shape::Bin),
    ("addsubpd", "addsubpd", Shape::Bin),
    ("addss", "addss", Shape::Bin),
    ("addsd", "addsd", Shape::Bin),
    ("subss", "subss", Shape::Bin),
    ("subsd", "subsd", Shape::Bin),
    ("mulss", "mulss", Shape::Bin),
    ("mulsd", "mulsd", Shape::Bin),
    ("divss", "divss", Shape::Bin),
    ("divsd", "divsd", Shape::Bin),
    ("minss", "minss", Shape::Bin),
    ("minsd", "minsd", Shape::Bin),
    ("maxss", "maxss", Shape::Bin),
    ("maxsd", "maxsd", Shape::Bin),
    ("sqrtss", "sqrtss", Shape::Bin),
    ("sqrtsd", "sqrtsd", Shape::Bin),
    ("rcpss", "rcpss", Shape::Bin),
    ("rsqrtss", "rsqrtss", Shape::Bin),
    ("cmpss", "cmpss", Shape::Bin),
    ("cmpsd", "cmpsd", Shape::Bin),
    ("roundss", "roundss", Shape::Bin),
    ("roundsd", "roundsd", Shape::Bin),
    ("cvtss2sd", "cvtss2sd", Shape::Bin),
    ("cvtsd2ss", "cvtsd2ss", Shape::Bin),
    ("pmuludq", "pmuludq", Shape::Bin),
    ("pmuldq", "pmuldq", Shape::Bin),
    ("pmaddwd", "pmaddwd", Shape::Bin),
    ("pmaddubsw", "pmaddubsw", Shape::Bin),
    ("psadbw", "psadbw", Shape::Bin),
    ("phaddw", "phaddw", Shape::Bin),
    ("phaddd", "phaddd", Shape::Bin),
    ("phaddsw", "phaddsw", Shape::Bin),
    ("phsubw", "phsubw", Shape::Bin),
    ("phsubd", "phsubd", Shape::Bin),
    ("phsubsw", "phsubsw", Shape::Bin),
    ("haddps", "haddps", Shape::Bin),
    ("haddpd", "haddpd", Shape::Bin),
    ("hsubps", "hsubps", Shape::Bin),
    ("hsubpd", "hsubpd", Shape::Bin),
    ("pshufb", "pshufb", Shape::Bin),
    ("palignr", "palignr", Shape::Bin),
    ("punpcklbw", "punpcklbw", Shape::Bin),
    ("punpcklwd", "punpcklwd", Shape::Bin),
    ("punpckldq", "punpckldq", Shape::Bin),
    ("punpcklqdq", "punpcklqdq", Shape::Bin),
    ("punpckhbw", "punpckhbw", Shape::Bin),
    ("punpckhwd", "punpckhwd", Shape::Bin),
    ("punpckhdq", "punpckhdq", Shape::Bin),
    ("punpckhqdq", "punpckhqdq", Shape::Bin),
    ("unpcklps", "punpckldq", Shape::Bin),
    ("unpcklpd", "punpcklqdq", Shape::Bin),
    ("unpckhps", "punpckhdq", Shape::Bin),
    ("unpckhpd", "punpckhqdq", Shape::Bin),
    ("packsswb", "packsswb", Shape::Bin),
    ("packssdw", "packssdw", Shape::Bin),
    ("packuswb", "packuswb", Shape::Bin),
    ("packusdw", "packusdw", Shape::Bin),
    ("shufps", "shufps", Shape::Bin),
    ("shufpd", "shufpd", Shape::Bin),
    ("dpps", "dpps", Shape::Bin),
    ("dppd", "dppd", Shape::Bin),
    ("mpsadbw", "mpsadbw", Shape::Bin),
    ("insertps", "insertps", Shape::Bin),
    ("insertf128", "insert128", Shape::Bin),
    ("inserti128", "insert128", Shape::Bin),
    ("perm2f128", "perm2x128", Shape::Bin),
    ("perm2i128", "perm2x128", Shape::Bin),
    ("permd", "permd", Shape::Bin),
    ("permps", "permd", Shape::Bin),
    ("movhlps", "movhlps", Shape::Bin),
    ("movlhps", "movlhps", Shape::Bin),
    ("aesenc", "aesenc", Shape::Bin),
    ("aesenclast", "aesenclast", Shape::Bin),
    ("aesdec", "aesdec", Shape::Bin),
    ("aesdeclast", "aesdeclast", Shape::Bin),
    ("pclmulqdq", "pclmulqdq", Shape::Bin),
    ("sha1rnds4", "sha1rnds4", Shape::Bin),
    ("sha1nexte", "sha1nexte", Shape::Bin),
    ("sha1msg1", "sha1msg1", Shape::Bin),
    ("sha1msg2", "sha1msg2", Shape::Bin),
    ("sha256msg1", "sha256msg1", Shape::Bin),
    ("sha256msg2", "sha256msg2", Shape::Bin),
    ("pabsb", "pabsb", Shape::Un),
    ("pabsw", "pabsw", Shape::Un),
    ("pabsd", "pabsd", Shape::Un),
    ("sqrtps", "sqrtps", Shape::Un),
    ("sqrtpd", "sqrtpd", Shape::Un),
    ("rcpps", "rcpps", Shape::Un),
    ("rsqrtps", "rsqrtps", Shape::Un),
    ("roundps", "roundps", Shape::Un),
    ("roundpd", "roundpd", Shape::Un),
    ("cvtdq2ps", "cvtdq2ps", Shape::Un),
    ("cvtps2dq", "cvtps2dq", Shape::Un),
    ("cvttps2dq", "cvttps2dq", Shape::Un),
    ("cvtps2pd", "cvtps2pd", Shape::Un),
    ("cvtdq2pd", "cvtdq2pd", Shape::Un),
    ("cvtpd2ps", "cvtpd2ps", Shape::Un),
    ("cvtpd2dq", "cvtpd2dq", Shape::Un),
    ("cvttpd2dq", "cvttpd2dq", Shape::Un),
    ("cvtph2ps", "cvtph2ps", Shape::Un),
    ("cvtps2ph", "cvtps2ph", Shape::Un),
    ("movsldup", "movsldup", Shape::Un),
    ("movshdup", "movshdup", Shape::Un),
    ("movddup", "movddup", Shape::Un),
    ("pshufd", "pshufd", Shape::Un),
    ("pshuflw", "pshuflw", Shape::Un),
    ("pshufhw", "pshufhw", Shape::Un),
    ("pslldq", "pslldq", Shape::Un),
    ("psrldq", "psrldq", Shape::Un),
    ("phminposuw", "phminposuw", Shape::Un),
    ("pmovsxbw", "pmovsxbw", Shape::Un),
    ("pmovsxbd", "pmovsxbd", Shape::Un),
    ("pmovsxbq", "pmovsxbq", Shape::Un),
    ("pmovsxwd", "pmovsxwd", Shape::Un),
    ("pmovsxwq", "pmovsxwq", Shape::Un),
    ("pmovsxdq", "pmovsxdq", Shape::Un),
    ("pmovzxbw", "pmovzxbw", Shape::Un),
    ("pmovzxbd", "pmovzxbd", Shape::Un),
    ("pmovzxbq", "pmovzxbq", Shape::Un),
    ("pmovzxwd", "pmovzxwd", Shape::Un),
    ("pmovzxwq", "pmovzxwq", Shape::Un),
    ("pmovzxdq", "pmovzxdq", Shape::Un),
    ("broadcastss", "broadcastss", Shape::Un),
    ("broadcastsd", "broadcastsd", Shape::Un),
    ("pbroadcastb", "pbroadcastb", Shape::Un),
    ("pbroadcastw", "pbroadcastw", Shape::Un),
    ("pbroadcastd", "pbroadcastd", Shape::Un),
    ("pbroadcastq", "pbroadcastq", Shape::Un),
    ("broadcastf128", "broadcast128", Shape::Un),
    ("broadcasti128", "broadcast128", Shape::Un),
    ("extractf128", "extract128", Shape::Un),
    ("extracti128", "extract128", Shape::Un),
    ("permq", "permq", Shape::Un),
    ("permpd", "permq", Shape::Un),
    ("aesimc", "aesimc", Shape::Un),
    ("aeskeygenassist", "aeskeygenassist", Shape::Un),
    // Plain moves: loads, stores and register copies of the full operand.
    ("movaps", "mov", Shape::Un),
    ("movups", "mov", Shape::Un),
    ("movapd", "mov", Shape::Un),
    ("movupd", "mov", Shape::Un),
    ("movdqa", "mov", Shape::Un),
    ("movdqu", "mov", Shape::Un),
    ("movntps", "mov", Shape::Un),
    ("movntpd", "mov", Shape::Un),
    ("movntdq", "mov", Shape::Un),
    ("movntdqa", "mov", Shape::Un),
    ("lddqu", "mov", Shape::Un),
    ("movd", "mov", Shape::Un),
];

fn is_vec(reg: Register) -> bool {
    reg.is_xmm() || reg.is_ymm()
}

fn is_imm(kind: OpKind) -> bool {
    matches!(
        kind,
        OpKind::Immediate8
            | OpKind::Immediate8_2nd
            | OpKind::Immediate16
            | OpKind::Immediate32
            | OpKind::Immediate64
            | OpKind::Immediate8to16
            | OpKind::Immediate8to32
            | OpKind::Immediate8to64
            | OpKind::Immediate32to64
    )
}

fn mem_bytes(instr: &Instruction) -> usize {
    match instr.memory_size().size() {
        0 => 16,
        n => n.min(32),
    }
}

/// Bytes the instruction works on: its widest vector register or memory operand.
fn vlen(instr: &Instruction) -> usize {
    let mut vl = 16;
    for op in 0..instr.op_count() {
        match instr.op_kind(op) {
            OpKind::Register if instr.op_register(op).is_ymm() => vl = 32,
            OpKind::Memory if mem_bytes(instr) == 32 => vl = 32,
            _ => {}
        }
    }
    vl
}

/// How the destination register is written: 0 legacy (bits 255:128 kept), else the VEX width.
fn put_mode(instr: &Instruction, vex: bool) -> usize {
    if !vex {
        0
    } else if instr.op0_kind() == OpKind::Register && instr.op0_register().is_ymm() {
        32
    } else {
        16
    }
}

fn imm8(instr: &Instruction) -> u32 {
    (0..instr.op_count())
        .rev()
        .find(|&op| is_imm(instr.op_kind(op)))
        .map_or(0, |op| (instr.immediate(op) & 0xFF) as u32)
}

/// C that fills the `RtV` named `var` from operand `op`.
fn load(pe: &PeFile, instr: &Instruction, op: u32, var: &str) -> String {
    match instr.op_kind(op) {
        OpKind::Register if is_vec(instr.op_register(op)) => {
            format!("rt_vget(c, &{var}, {});", instr.op_register(op).number())
        }
        OpKind::Memory => format!(
            "rt_vmem(&{var}, {}, {});",
            mem_addr_expr(pe, instr),
            mem_bytes(instr)
        ),
        _ => format!(
            "memset(&{var}, 0, 32); {var}.q[0] = (uint64_t)({});",
            read_op(pe, instr, op)
        ),
    }
}

/// C that writes the `RtV` named `var` to operand 0.
fn store(pe: &PeFile, instr: &Instruction, var: &str, mode: usize) -> String {
    match instr.op0_kind() {
        OpKind::Register if is_vec(instr.op0_register()) => format!(
            "rt_vput(c, {}, &{var}, {mode});",
            instr.op0_register().number()
        ),
        OpKind::Memory => format!(
            "memcpy((void*)(uintptr_t)({}), {var}.b, {});",
            mem_addr_expr(pe, instr),
            mem_bytes(instr)
        ),
        _ => {
            let mut v = Vec::new();
            write_op(pe, instr, 0, &format!("{var}.q[0]"), &mut v);
            v.join(" ")
        }
    }
}

fn emit_generic(
    pe: &PeFile,
    instr: &Instruction,
    vex: bool,
    helper: &str,
    shape: Shape,
    imm: u32,
    out: &mut Vec<String>,
) {
    let (a, b) = match shape {
        Shape::Bin if vex => (1, Some(2)),
        Shape::Bin => (0, Some(1)),
        Shape::Un => (1, None),
    };
    let vl = vlen(instr);
    let la = load(pe, instr, a, "_a");
    let (lb, bvar) = match b {
        Some(b) => (load(pe, instr, b, "_b"), "_b"),
        None => (String::new(), "_a"),
    };
    let st = store(pe, instr, "_r", put_mode(instr, vex));
    out.push(format!(
        "{{ RtV _a, _b, _r; (void)_b; {la} {lb} rt_v_{helper}(&_r, &_a, &{bvar}, {vl}, {imm}); {st} }}"
    ));
}

/// Lifts `instr` if it is a vector instruction this module handles.
pub(super) fn lift_vector(pe: &PeFile, instr: &Instruction, out: &mut Vec<String>) -> bool {
    let vex = match instr.encoding() {
        EncodingKind::VEX => true,
        EncodingKind::Legacy => false,
        _ => return false,
    };
    let regs = || {
        (0..instr.op_count())
            .filter(|&op| instr.op_kind(op) == OpKind::Register)
            .map(|op| instr.op_register(op))
    };
    // MMX forms share the SSE mnemonics; their registers are not modelled.
    if regs().any(|r| r.is_mm()) {
        return false;
    }
    let full = format!("{:?}", instr.mnemonic()).to_ascii_lowercase();
    let name = if vex {
        match full.strip_prefix('v') {
            Some(n) => n,
            None => return false,
        }
    } else {
        if LEGACY_ELSEWHERE.contains(&full.as_str()) || !regs().any(is_vec) {
            return false;
        }
        full.as_str()
    };
    let n = instr.op_count();
    let imm = imm8(instr);

    // Forms whose helper or operands depend on the operand kinds.
    match name {
        "movq" => {
            let reg_to_reg = instr.op0_kind() == OpKind::Register
                && instr.op1_kind() == OpKind::Register
                && is_vec(instr.op0_register())
                && is_vec(instr.op1_register());
            let helper = if reg_to_reg { "movq" } else { "mov" };
            emit_generic(pe, instr, vex, helper, Shape::Un, imm, out);
            return true;
        }
        "movss" | "movsd" if n == 3 => {
            let helper = if name == "movss" { "movss3" } else { "movsd3" };
            emit_generic(pe, instr, vex, helper, Shape::Bin, imm, out);
            return true;
        }
        "movss" | "movsd" => {
            emit_generic(pe, instr, vex, "mov", Shape::Un, imm, out);
            return true;
        }
        "movlps" | "movlpd" | "movhps" | "movhpd" => {
            let high = name.starts_with("movh");
            let (helper, shape) = match (n == 3, high) {
                (true, false) => ("movlps3", Shape::Bin),
                (true, true) => ("movhps3", Shape::Bin),
                (false, false) => ("mov", Shape::Un),
                (false, true) => ("movhigh", Shape::Un),
            };
            emit_generic(pe, instr, vex, helper, shape, imm, out);
            return true;
        }
        "permilps" | "permilpd" => {
            if is_imm(instr.op_kind(n - 1)) {
                let helper = format!("{name}_imm");
                emit_generic(pe, instr, vex, &helper, Shape::Un, imm, out);
            } else {
                emit_generic(pe, instr, vex, name, Shape::Bin, imm, out);
            }
            return true;
        }
        "insertps" => {
            // With a memory source the dword comes from memory, not lane imm[7:6].
            let src = if vex { 2 } else { 1 };
            let imm = if instr.op_kind(src) == OpKind::Memory {
                imm & 0x3F
            } else {
                imm
            };
            emit_generic(pe, instr, vex, name, Shape::Bin, imm, out);
            return true;
        }
        _ => {}
    }
    if let Some(&(_, helper, shape)) = GENERIC.iter().find(|(m, _, _)| *m == name) {
        emit_generic(pe, instr, vex, helper, shape, imm, out);
        return true;
    }
    lift_special(pe, instr, vex, name, imm, out)
}

fn lift_special(
    pe: &PeFile,
    instr: &Instruction,
    vex: bool,
    name: &str,
    imm: u32,
    out: &mut Vec<String>,
) -> bool {
    let n = instr.op_count();
    let vl = vlen(instr);
    let mode = put_mode(instr, vex);
    match name {
        "psllw" | "pslld" | "psllq" | "psrlw" | "psrld" | "psrlq" | "psraw" | "psrad" => {
            let esz = match name.as_bytes()[4] {
                b'w' => 2,
                b'd' => 4,
                _ => 8,
            };
            let kind = match &name[..4] {
                "psll" => 0,
                "psrl" => 1,
                _ => 2,
            };
            let (src, cnt) = if vex { (1, 2) } else { (0, 1) };
            let la = load(pe, instr, src, "_a");
            let (lb, count) = if is_imm(instr.op_kind(cnt)) {
                (String::new(), format!("{}ULL", instr.immediate(cnt) & 0xFF))
            } else {
                (load(pe, instr, cnt, "_b"), "_b.q[0]".to_string())
            };
            let st = store(pe, instr, "_r", mode);
            out.push(format!(
                "{{ RtV _a, _b, _r; (void)_b; {la} {lb} rt_v_shift(&_r, &_a, {count}, {vl}, {esz}, {kind}); {st} }}"
            ));
        }
        "blendvps" | "blendvpd" | "pblendvb" => {
            let esz = match name {
                "blendvps" => 4,
                "blendvpd" => 8,
                _ => 1,
            };
            let (a, b) = if vex { (1, 2) } else { (0, 1) };
            // VEX names the mask register as the fourth operand; legacy always uses XMM0.
            let mask = if vex {
                instr.op_register(3).number()
            } else {
                0
            };
            let la = load(pe, instr, a, "_a");
            let lb = load(pe, instr, b, "_b");
            let st = store(pe, instr, "_r", mode);
            out.push(format!(
                "{{ RtV _a, _b, _m, _r; {la} {lb} rt_vget(c, &_m, {mask}); rt_v_blendv(&_r, &_a, &_b, &_m, {vl}, {esz}); {st} }}"
            ));
        }
        "sha256rnds2" => {
            let lb = load(pe, instr, 1, "_b");
            let st = store(pe, instr, "_r", mode);
            out.push(format!(
                "{{ RtV _a, _b, _k, _r; rt_vget(c, &_a, {}); {lb} rt_vget(c, &_k, 0); rt_v_sha256rnds2(&_r, &_a, &_b, &_k); {st} }}",
                instr.op0_register().number()
            ));
        }
        "pextrb" | "pextrw" | "pextrd" | "pextrq" | "extractps" => {
            let (field, lanes) = match name {
                "pextrb" => ("b", 16),
                "pextrw" => ("w", 8),
                "pextrq" => ("q", 2),
                _ => ("d", 4),
            };
            let la = load(pe, instr, 1, "_a");
            let mut w = Vec::new();
            let lane = imm as usize % lanes;
            write_op(
                pe,
                instr,
                0,
                &format!("(uint64_t)_a.{field}[{lane}]"),
                &mut w,
            );
            out.push(format!("{{ RtV _a; {la} {} }}", w.join(" ")));
        }
        "pinsrb" | "pinsrw" | "pinsrd" | "pinsrq" => {
            let (field, ty, lanes) = match name {
                "pinsrb" => ("b", "uint8_t", 16),
                "pinsrw" => ("w", "uint16_t", 8),
                "pinsrq" => ("q", "uint64_t", 2),
                _ => ("d", "uint32_t", 4),
            };
            let (base, val) = if vex { (1, 2) } else { (0, 1) };
            let la = load(pe, instr, base, "_r");
            let v = read_op(pe, instr, val);
            let lane = imm as usize % lanes;
            let st = store(pe, instr, "_r", mode);
            out.push(format!(
                "{{ RtV _r; {la} _r.{field}[{lane}] = ({ty})({v}); {st} }}"
            ));
        }
        "movmskps" | "movmskpd" | "pmovmskb" => {
            let esz = match name {
                "movmskps" => 4,
                "movmskpd" => 8,
                _ => 1,
            };
            let la = load(pe, instr, 1, "_a");
            let mut w = Vec::new();
            write_op(pe, instr, 0, "_m", &mut w);
            out.push(format!(
                "{{ RtV _a; {la} uint32_t _m = 0; for (int _i = 0; _i < {}; _i++) _m |= (uint32_t)(_a.b[_i * {esz} + {}] >> 7) << _i; {} }}",
                vl / esz,
                esz - 1,
                w.join(" ")
            ));
        }
        "ptest" | "testps" | "testpd" => {
            let mask = match name {
                "testps" => "0x8000000080000000ULL",
                "testpd" => "0x8000000000000000ULL",
                _ => "~0ULL",
            };
            let la = load(pe, instr, 0, "_a");
            let lb = load(pe, instr, 1, "_b");
            out.push(format!(
                "{{ RtV _a, _b; {la} {lb} uint64_t _z = 0, _n = 0; for (int _i = 0; _i < {}; _i++) {{ _z |= _a.q[_i] & _b.q[_i] & {mask}; _n |= ~_a.q[_i] & _b.q[_i] & {mask}; }} c->zf = _z == 0; c->cf = _n == 0; c->of = 0; c->sf = 0; c->pf = 0; }}",
                vl / 8
            ));
        }
        "comiss" | "ucomiss" | "comisd" | "ucomisd" => {
            let field = if name.ends_with("ss") { "f" } else { "df" };
            let la = load(pe, instr, 0, "_a");
            let lb = load(pe, instr, 1, "_b");
            out.push(format!(
                "{{ RtV _a, _b; {la} {lb} rt_ucomisd(c, (double)_a.{field}[0], (double)_b.{field}[0]); }}"
            ));
        }
        "cvtsi2ss" | "cvtsi2sd" => {
            let bits = op_bit_width(instr, 2);
            let src = read_op(pe, instr, 2);
            let int = if bits == 32 {
                format!("(int32_t)(uint32_t)({src})")
            } else {
                format!("(int64_t)({src})")
            };
            let (field, ty) = if name == "cvtsi2ss" {
                ("f", "float")
            } else {
                ("df", "double")
            };
            let la = load(pe, instr, 1, "_r");
            let st = store(pe, instr, "_r", mode);
            out.push(format!(
                "{{ RtV _r; {la} _r.{field}[0] = ({ty}){int}; {st} }}"
            ));
        }
        "cvtsd2si" | "cvttsd2si" => {
            let src = read_xmm_f64(pe, instr, 1);
            emit_cvt_to_int(pe, instr, &src, name == "cvttsd2si", out);
        }
        "cvtss2si" | "cvttss2si" => {
            let src = super::read_xmm_f32(pe, instr, 1);
            emit_cvt_to_int(
                pe,
                instr,
                &format!("(double)({src})"),
                name == "cvttss2si",
                out,
            );
        }
        "ldmxcsr" => {
            let val = read_op(pe, instr, 0);
            out.push(format!(
                "{{ uint32_t _m = (uint32_t)({val}); unsigned _rc = (_m >> 13) & 3u; rt_mxcsr = _m; fesetround(_rc == 0 ? FE_TONEAREST : _rc == 1 ? FE_DOWNWARD : _rc == 2 ? FE_UPWARD : FE_TOWARDZERO); }}"
            ));
        }
        "stmxcsr" => write_op(pe, instr, 0, "rt_mxcsr", out),
        "zeroupper" => out.push("memset(c->ymmh, 0, sizeof c->ymmh);".to_string()),
        "zeroall" => out.push(
            "memset(c->xmm, 0, sizeof c->xmm); memset(c->ymmh, 0, sizeof c->ymmh);".to_string(),
        ),
        "maskmovps" | "maskmovpd" | "pmaskmovd" | "pmaskmovq" => {
            let esz = match name {
                "maskmovps" | "pmaskmovd" => 4,
                _ => 8,
            };
            let addr = mem_addr_expr(pe, instr);
            // Elements whose mask bit is clear are neither read nor written, so they cannot fault.
            if instr.op0_kind() == OpKind::Memory {
                out.push(format!(
                    "{{ RtV _m, _v; rt_vget(c, &_m, {}); rt_vget(c, &_v, {}); uint64_t _ea = {addr}; for (int _i = 0; _i < {}; _i++) if (_m.b[_i * {esz} + {}] & 0x80) memcpy((void*)(uintptr_t)(_ea + _i * {esz}), _v.b + _i * {esz}, {esz}); }}",
                    instr.op1_register().number(),
                    instr.op2_register().number(),
                    vl / esz,
                    esz - 1
                ));
            } else {
                let st = store(pe, instr, "_r", mode);
                out.push(format!(
                    "{{ RtV _m, _r; rt_vget(c, &_m, {}); memset(&_r, 0, 32); uint64_t _ea = {addr}; for (int _i = 0; _i < {}; _i++) if (_m.b[_i * {esz} + {}] & 0x80) memcpy(_r.b + _i * {esz}, (const void*)(uintptr_t)(_ea + _i * {esz}), {esz}); {st} }}",
                    instr.op1_register().number(),
                    vl / esz,
                    esz - 1
                ));
            }
        }
        "maskmovdqu" => {
            let regs: Vec<usize> = (0..n)
                .filter(|&op| {
                    instr.op_kind(op) == OpKind::Register && is_vec(instr.op_register(op))
                })
                .map(|op| instr.op_register(op).number())
                .collect();
            let [data, mask] = regs[..] else {
                return false;
            };
            out.push(format!(
                "{{ RtV _v, _m; rt_vget(c, &_v, {data}); rt_vget(c, &_m, {mask}); for (int _i = 0; _i < 16; _i++) if (_m.b[_i] & 0x80) wr8(c->rdi + _i, _v.b[_i]); }}"
            ));
        }
        "gatherdps" | "gatherdpd" | "gatherqps" | "gatherqpd" | "pgatherdd" | "pgatherdq"
        | "pgatherqd" | "pgatherqq" => {
            let wide_index = name.contains("gatherq");
            let dsz = if name.ends_with("ps") || name.ends_with("dd") || name.ends_with("qd") {
                4
            } else {
                8
            };
            let isz = if wide_index { 8 } else { 4 };
            let idx_reg = instr.memory_index();
            if !is_vec(idx_reg) {
                return false;
            }
            let dst_bytes = if instr.op0_register().is_ymm() {
                32
            } else {
                16
            };
            let count = (dst_bytes / dsz).min(idx_reg.size() / isz);
            let base = instr.memory_base();
            let base_expr = if base == Register::None {
                "0ULL".to_string()
            } else {
                super::read_reg(base)
            };
            let disp = instr.memory_displacement64();
            let scale = instr.memory_index_scale();
            let index = if wide_index {
                "_x.sq[_i]"
            } else {
                "(int64_t)_x.sd[_i]"
            };
            out.push(format!(
                "{{ RtV _d, _m, _x, _z; rt_vget(c, &_d, {d}); rt_vget(c, &_m, {m}); rt_vget(c, &_x, {x}); uint64_t _base = {base_expr} + 0x{disp:x}ULL; for (int _i = 0; _i < {count}; _i++) if (_m.b[_i * {dsz} + {top}] & 0x80) memcpy(_d.b + _i * {dsz}, (const void*)(uintptr_t)(_base + (uint64_t)({index} * {scale})), {dsz}); memset(_d.b + {used}, 0, {rest}); memset(&_z, 0, 32); rt_vput(c, {d}, &_d, 32); rt_vput(c, {m}, &_z, 32); }}",
                d = instr.op0_register().number(),
                m = instr.op2_register().number(),
                x = idx_reg.number(),
                top = dsz - 1,
                used = count * dsz,
                rest = 32 - count * dsz,
            ));
        }
        "pcmpestri" | "pcmpestri64" | "pcmpestrm" | "pcmpestrm64" | "pcmpistri" | "pcmpistrm" => {
            let words = imm & 1;
            let la = load(pe, instr, 0, "_a");
            let lb = load(pe, instr, 1, "_b");
            let lens = if name.starts_with("pcmpe") {
                let (ax, dx) = if name.ends_with("64") {
                    ("(int64_t)c->rax", "(int64_t)c->rdx")
                } else {
                    ("(int64_t)(int32_t)c->rax", "(int64_t)(int32_t)c->rdx")
                };
                format!(
                    "int _la = rt_pcmpstr_elen({ax}, {words}), _lb = rt_pcmpstr_elen({dx}, {words});"
                )
            } else {
                format!(
                    "int _la = rt_pcmpstr_ilen(&_a, {words}), _lb = rt_pcmpstr_ilen(&_b, {words});"
                )
            };
            let result = if name.contains("stri") {
                format!("c->rcx = rt_pcmpstr_index(_res, {imm});")
            } else {
                format!(
                    "RtV _m; rt_pcmpstr_mask(&_m, _res, {imm}); rt_vput(c, 0, &_m, {});",
                    if vex { 16 } else { 0 }
                )
            };
            out.push(format!(
                "{{ RtV _a, _b; {la} {lb} {lens} uint32_t _res = rt_pcmpstr(c, &_a, &_b, _la, _lb, {imm}); {result} }}"
            ));
        }
        _ if name.starts_with("fm") || name.starts_with("fnm") => {
            return emit_fma(pe, instr, name, out);
        }
        _ => return false,
    }
    true
}

/// vfmadd/vfmsub/vfnmadd/vfnmsub/vfmaddsub/vfmsubadd with operand order 132, 213 or 231.
fn emit_fma(pe: &PeFile, instr: &Instruction, name: &str, out: &mut Vec<String>) -> bool {
    let kinds = [
        ("fmaddsub", 4),
        ("fmsubadd", 5),
        ("fnmadd", 2),
        ("fnmsub", 3),
        ("fmadd", 0),
        ("fmsub", 1),
    ];
    let Some((rest, kind)) = kinds
        .iter()
        .find_map(|(p, k)| name.strip_prefix(p).map(|r| (r, *k)))
    else {
        return false;
    };
    if rest.len() != 5 {
        return false;
    }
    let (order, ty) = rest.split_at(3);
    let Ok(order) = order.parse::<u32>() else {
        return false;
    };
    if !matches!(order, 132 | 213 | 231) {
        return false;
    }
    let (dbl, scalar) = match ty {
        "ps" => (0, false),
        "pd" => (1, false),
        "ss" => (0, true),
        "sd" => (1, true),
        _ => return false,
    };
    let vl = vlen(instr);
    let count = if scalar {
        1
    } else {
        vl / if dbl == 1 { 8 } else { 4 }
    };
    let lb = load(pe, instr, 1, "_b");
    let lc = load(pe, instr, 2, "_c");
    let st = store(pe, instr, "_r", put_mode(instr, true));
    out.push(format!(
        "{{ RtV _a, _b, _c, _r; rt_vget(c, &_a, {}); {lb} {lc} rt_v_fma(&_r, &_a, &_b, &_c, {count}, {dbl}, {order}, {kind}); {st} }}",
        instr.op0_register().number()
    ));
    true
}
