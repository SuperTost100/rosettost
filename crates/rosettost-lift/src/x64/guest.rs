//! How the shared vector, x87 and bit-manipulation lifting reaches guest operands, so the same
//! code in `simd.rs`, `x87.rs` and `bitops.rs` serves the x64 lifter (guest addresses are host
//! addresses) and the x86 lifter (guest addresses index the 32-bit arena through `rt_x86_ptr`).

use iced_x86::{Instruction, Register};
use rosettost_pe::PeFile;

pub(crate) trait Guest {
    /// C expression for the guest address of the instruction's memory operand.
    fn mem_addr(&self, instr: &Instruction) -> String;
    /// C expression (`uint64_t`) for the host address of `bytes` bytes at the guest address
    /// `addr`, a C expression that may depend on runtime values.
    fn host(&self, addr: &str, bytes: usize) -> String;
    fn read_op(&self, instr: &Instruction, op: u32) -> String;
    fn write_op(&self, instr: &Instruction, op: u32, val: &str, out: &mut Vec<String>);
    fn op_bit_width(&self, instr: &Instruction, op: u32) -> u32;
    /// Base register plus displacement of a VSIB (gather) operand, without the vector index.
    fn vsib_base(&self, instr: &Instruction) -> String;
    /// True for a legacy SSE mnemonic (lowercase, as `simd.rs` names it) that the
    /// architecture's own lifter handles instead of `simd.rs`.
    fn legacy_elsewhere(&self, name: &str) -> bool;
    /// Whether VEX encodings (AVX, AVX2, FMA, F16C, BMI) are lifted.
    fn lifts_vex(&self) -> bool;
    /// True when the x87 stack holds `RtF80`, the 80-bit format in software (x86 guests,
    /// `rt_x87l_*` helpers), instead of `double` (x64 guests, `rt_x87_*` helpers).
    fn x87_wide(&self) -> bool;
    /// Start of the trap message for an x87 operand the shared code cannot lift.
    fn x87_trap(&self) -> &'static str;
}

/// x64 guests: guest addresses are host addresses.
pub(crate) struct X64Guest<'a>(pub &'a PeFile);

/// Legacy SSE forms that the main match in x64.rs lifts itself.
const X64_LEGACY_ELSEWHERE: &[&str] = &[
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
    "ldmxcsr",
    "stmxcsr",
];

impl Guest for X64Guest<'_> {
    fn mem_addr(&self, instr: &Instruction) -> String {
        super::mem_addr_expr(self.0, instr)
    }
    fn host(&self, addr: &str, _bytes: usize) -> String {
        addr.to_string()
    }
    fn read_op(&self, instr: &Instruction, op: u32) -> String {
        super::read_op(self.0, instr, op)
    }
    fn write_op(&self, instr: &Instruction, op: u32, val: &str, out: &mut Vec<String>) {
        super::write_op(self.0, instr, op, val, out)
    }
    fn op_bit_width(&self, instr: &Instruction, op: u32) -> u32 {
        super::op_bit_width(instr, op)
    }
    fn vsib_base(&self, instr: &Instruction) -> String {
        let base = instr.memory_base();
        let base_expr = if base == Register::None {
            "0ULL".to_string()
        } else {
            super::read_reg(base)
        };
        format!("{base_expr} + 0x{:x}ULL", instr.memory_displacement64())
    }
    fn legacy_elsewhere(&self, name: &str) -> bool {
        X64_LEGACY_ELSEWHERE.contains(&name)
    }
    fn lifts_vex(&self) -> bool {
        true
    }
    fn x87_wide(&self) -> bool {
        false
    }
    fn x87_trap(&self) -> &'static str {
        "unsupported x87 operand at RVA"
    }
}
