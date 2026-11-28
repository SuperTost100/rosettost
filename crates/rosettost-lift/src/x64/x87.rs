//! The x87 instructions compilers and runtimes emit: long double support in MinGW's printf and
//! libm, integer conversions, transcendental helpers and the control word. For x64 guests the
//! stack holds doubles (`rt_x87` in the runtime, see the x87 helpers in x64_simd_glue); for
//! x86 guests it holds `RtF80`, the 80-bit extended format computed in software (`rt_x87l_*` in
//! rosettost-codegen's x86_bridge). Both share
//! the status, control and top-of-stack variables (`rt_x87_sw`, `rt_x87_fpcw`, `rt_x87_top`).

use super::guest::Guest;
use iced_x86::{Instruction, MemorySize, Mnemonic as M, OpKind, Register};

/// Mnemonics this module lifts; ST(i) operands are only modelled for these.
pub(crate) fn handles(m: M) -> bool {
    matches!(
        m,
        M::Fld
            | M::Fst
            | M::Fstp
            | M::Fild
            | M::Fist
            | M::Fistp
            | M::Fisttp
            | M::Fxch
            | M::Fchs
            | M::Fabs
            | M::Fsqrt
            | M::Frndint
            | M::Fsin
            | M::Fcos
            | M::Fsincos
            | M::Fptan
            | M::Fpatan
            | M::F2xm1
            | M::Fyl2x
            | M::Fyl2xp1
            | M::Fscale
            | M::Fprem
            | M::Fprem1
            | M::Ftst
            | M::Fxam
            | M::Fld1
            | M::Fldz
            | M::Fldpi
            | M::Fldl2e
            | M::Fldln2
            | M::Fldl2t
            | M::Fldlg2
            | M::Fadd
            | M::Faddp
            | M::Fsub
            | M::Fsubp
            | M::Fsubr
            | M::Fsubrp
            | M::Fmul
            | M::Fmulp
            | M::Fdiv
            | M::Fdivp
            | M::Fdivr
            | M::Fdivrp
            | M::Fiadd
            | M::Fisub
            | M::Fisubr
            | M::Fimul
            | M::Fidiv
            | M::Fidivr
            | M::Fcom
            | M::Fcomp
            | M::Fcompp
            | M::Fucom
            | M::Fucomp
            | M::Fucompp
            | M::Ficom
            | M::Ficomp
            | M::Fcomi
            | M::Fcomip
            | M::Fucomi
            | M::Fucomip
            | M::Fcmovb
            | M::Fcmove
            | M::Fcmovbe
            | M::Fcmovu
            | M::Fcmovnb
            | M::Fcmovne
            | M::Fcmovnbe
            | M::Fcmovnu
            | M::Fldcw
            | M::Fnstcw
            | M::Fstcw
            | M::Fnstsw
            | M::Fstsw
            | M::Fninit
            | M::Finit
            | M::Fnclex
            | M::Fclex
            | M::Wait
            | M::Ffree
            | M::Fincstp
            | M::Fdecstp
            | M::Fnstenv
            | M::Fstenv
            | M::Fldenv
    )
}

/// The ST(i) slot for an x87 register operand.
fn st(reg: Register) -> String {
    format!("RT_ST({})", reg as usize - Register::ST0 as usize)
}

/// The C names that differ between the double (x64) and RtF80 (x86) stacks.
struct Flavor {
    /// Type of an ST(i) value.
    ty: &'static str,
    /// Prefix of the runtime helpers.
    helper: &'static str,
    /// Sets ZF, PF and CF from comparing two `ty` values (fcomi).
    ucomi: &'static str,
    wide: bool,
}

impl Flavor {
    fn of(g: &dyn Guest) -> Self {
        if g.x87_wide() {
            Flavor {
                ty: "RtF80",
                helper: "rt_x87l_",
                ucomi: "rt_x86_fcmp_flags",
                wide: true,
            }
        } else {
            Flavor {
                ty: "double",
                helper: "rt_x87_",
                ucomi: "rt_ucomisd",
                wide: false,
            }
        }
    }
    /// A constant at the stack's precision: `narrow` is the x64 double, `wide` the RtF80
    /// (sign and exponent, significand) rounded to nearest.
    fn k(&self, narrow: &'static str, wide: &'static str) -> &'static str {
        if self.wide { wide } else { narrow }
    }
}

/// A memory operand as an ST(i) value, by its size and kind.
fn mem_value(g: &dyn Guest, f: &Flavor, instr: &Instruction) -> Option<String> {
    let addr = g.mem_addr(instr);
    let h = f.helper;
    // Loads into an RtF80 go through its conversion helpers; the double stack casts.
    let conv = |from: &str, v: String| {
        if f.wide {
            format!("{h}from_{from}({v})")
        } else {
            format!("(double){v}")
        }
    };
    Some(match instr.memory_size() {
        MemorySize::Float32 => conv("f32", format!("rt_rd_f32({})", g.host(&addr, 4))),
        MemorySize::Float64 if f.wide => conv("f64", format!("rt_rd_f64({})", g.host(&addr, 8))),
        MemorySize::Float64 => format!("rt_rd_f64({})", g.host(&addr, 8)),
        MemorySize::Float80 => format!("{h}from80({})", g.host(&addr, 10)),
        MemorySize::Int16 => conv("i64", format!("(int16_t)rd16({})", g.host(&addr, 2))),
        MemorySize::Int32 => conv("i64", format!("(int32_t)rd32({})", g.host(&addr, 4))),
        MemorySize::Int64 => conv("i64", format!("(int64_t)rd64({})", g.host(&addr, 8))),
        _ => return None,
    })
}

fn trap(g: &dyn Guest, rva: u32, instr: &Instruction, out: &mut Vec<String>) {
    out.push(format!("rt_trap(\"{} 0x{rva:x}: {instr}\");", g.x87_trap()));
}

/// Lifts `instr` if it is an x87 instruction this module handles.
pub(crate) fn lift_x87(
    g: &dyn Guest,
    rva: u32,
    instr: &Instruction,
    out: &mut Vec<String>,
) -> bool {
    let m = instr.mnemonic();
    if !handles(m) {
        return false;
    }
    let f = Flavor::of(g);
    let (ty, h) = (f.ty, f.helper);
    let n = instr.op_count();
    let reg = |op: u32| instr.op_register(op);
    match m {
        M::Fld | M::Fild => {
            let val = if instr.op0_kind() == OpKind::Register {
                st(reg(0))
            } else {
                match mem_value(g, &f, instr) {
                    Some(v) => v,
                    None => {
                        trap(g, rva, instr, out);
                        return true;
                    }
                }
            };
            out.push(format!("{{ {ty} _v = {val}; rt_x87_push(_v); }}"));
        }
        M::Fst | M::Fstp => {
            let store = if instr.op0_kind() == OpKind::Register {
                format!("{} = _v;", st(reg(0)))
            } else {
                let addr = g.mem_addr(instr);
                match instr.memory_size() {
                    MemorySize::Float32 => {
                        format!("float _f = {h}to_f32(_v); memcpy((void*)(uintptr_t)({}), &_f, 4);", g.host(&addr, 4))
                    }
                    // An RtF80 is rounded to double with the control word's mode.
                    MemorySize::Float64 if f.wide => format!(
                        "double _q = {h}to_f64(_v); memcpy((void*)(uintptr_t)({}), &_q, 8);",
                        g.host(&addr, 8)
                    ),
                    MemorySize::Float64 => format!("memcpy((void*)(uintptr_t)({}), &_v, 8);", g.host(&addr, 8)),
                    MemorySize::Float80 => format!("{h}to80({}, _v);", g.host(&addr, 10)),
                    _ => {
                        trap(g, rva, instr, out);
                        return true;
                    }
                }
            };
            let pop = if m == M::Fstp { " rt_x87_pop();" } else { "" };
            out.push(format!("{{ {ty} _v = RT_ST(0); {store}{pop} }}"));
        }
        M::Fist | M::Fistp | M::Fisttp => {
            let bits = match instr.memory_size() {
                MemorySize::Int16 => 16,
                MemorySize::Int32 => 32,
                MemorySize::Int64 => 64,
                _ => {
                    trap(g, rva, instr, out);
                    return true;
                }
            };
            let trunc = u8::from(m == M::Fisttp);
            out.push(format!(
                "{{ uint64_t _i = {h}to_int(RT_ST(0), {bits}, {trunc});"
            ));
            g.write_op(instr, 0, "_i", out);
            if m != M::Fist {
                out.push("rt_x87_pop();".to_string());
            }
            out.push("}".to_string());
        }
        M::Fxch => {
            // `fxch st(i)`: the last operand, which may be ST(0) itself.
            let other = if n == 0 { Register::ST1 } else { reg(n - 1) };
            let o = st(other);
            out.push(format!(
                "{{ {ty} _t = RT_ST(0); RT_ST(0) = {o}; {o} = _t; }}"
            ));
        }
        // FCHS and FABS change only the sign bit, NaNs included.
        M::Fchs if f.wide => out.push("RT_ST(0).se ^= 0x8000u;".to_string()),
        M::Fabs if f.wide => out.push("RT_ST(0).se &= 0x7FFFu;".to_string()),
        M::Fchs => out.push("RT_ST(0) = -RT_ST(0);".to_string()),
        M::Fabs => out.push("RT_ST(0) = __builtin_fabs(RT_ST(0));".to_string()),
        M::Fsqrt => out.push(format!("RT_ST(0) = {h}sqrt(RT_ST(0));")),
        M::Frndint => out.push(format!("RT_ST(0) = {h}rint(RT_ST(0));")),
        // The RtF80 stack has a helper per instruction, which also leaves an operand of
        // 2^63 or more in place with C2 set, as the x87 does.
        M::Fsin | M::Fcos | M::Fsincos | M::Fptan | M::Fpatan | M::F2xm1 | M::Fyl2x
        | M::Fyl2xp1
            if f.wide =>
        {
            let name = format!("{m:?}").to_ascii_lowercase();
            out.push(format!("{h}{name}();"));
        }
        // shortcut: the transcendental instructions use the C library at double precision
        // and clear C2 (argument in range) instead of reducing huge arguments the x87 way.
        M::Fsin => out.push("RT_ST(0) = __builtin_sin(RT_ST(0)); rt_x87_sw &= (uint16_t)~0x0400u;".to_string()),
        M::Fcos => out.push("RT_ST(0) = __builtin_cos(RT_ST(0)); rt_x87_sw &= (uint16_t)~0x0400u;".to_string()),
        M::Fsincos => out.push(
            "{ double _v = RT_ST(0); RT_ST(0) = __builtin_sin(_v); rt_x87_push(__builtin_cos(_v)); rt_x87_sw &= (uint16_t)~0x0400u; }"
                .to_string(),
        ),
        M::Fptan => out.push(
            "{ RT_ST(0) = __builtin_tan(RT_ST(0)); rt_x87_push(1.0); rt_x87_sw &= (uint16_t)~0x0400u; }".to_string(),
        ),
        M::Fpatan => out.push(
            "{ double _r = __builtin_atan2(RT_ST(1), RT_ST(0)); rt_x87_pop(); RT_ST(0) = _r; }".to_string(),
        ),
        M::F2xm1 => out.push(
            "RT_ST(0) = __builtin_expm1(RT_ST(0) * 0.69314718055994530942);".to_string(),
        ),
        M::Fyl2x => out.push(
            "{ double _r = RT_ST(1) * __builtin_log2(RT_ST(0)); rt_x87_pop(); RT_ST(0) = _r; }".to_string(),
        ),
        M::Fyl2xp1 => out.push(
            "{ double _r = RT_ST(1) * (__builtin_log1p(RT_ST(0)) * 1.44269504088896340736); rt_x87_pop(); RT_ST(0) = _r; }"
                .to_string(),
        ),
        M::Fscale => out.push(format!("RT_ST(0) = {h}scale(RT_ST(0), RT_ST(1));")),
        M::Fprem => out.push(format!("{h}fprem();")),
        M::Fprem1 => out.push(format!("{h}fprem1();")),
        M::Ftst => out.push(format!("{h}compare(RT_ST(0), {});", f.k("0.0", "RT_F80(0, 0)"))),
        M::Fxam => out.push(format!("{h}fxam(RT_ST(0));")),
        M::Fld1 | M::Fldz | M::Fldpi | M::Fldl2e | M::Fldln2 | M::Fldl2t | M::Fldlg2 => {
            // shortcut: the constants are rounded to nearest, while the x87 rounds its internal
            // 66-bit pi, log2(e), ln(2), log2(10) and log10(2) with the control word's mode;
            // apply the mode if a guest loads them with another rounding mode set.
            let k = match m {
                M::Fld1 => f.k("1.0", "RT_F80(0x3FFF, 0x8000000000000000ULL)"),
                M::Fldz => f.k("0.0", "RT_F80(0, 0)"),
                M::Fldpi => f.k(
                    "3.14159265358979323846",
                    "RT_F80(0x4000, 0xC90FDAA22168C235ULL)",
                ),
                M::Fldl2e => f.k(
                    "1.44269504088896340736",
                    "RT_F80(0x3FFF, 0xB8AA3B295C17F0BCULL)",
                ),
                M::Fldln2 => f.k(
                    "0.69314718055994530942",
                    "RT_F80(0x3FFE, 0xB17217F7D1CF79ACULL)",
                ),
                M::Fldl2t => f.k(
                    "3.32192809488736234787",
                    "RT_F80(0x4000, 0xD49A784BCD1B8AFEULL)",
                ),
                _ => f.k(
                    "0.30102999566398119521",
                    "RT_F80(0x3FFD, 0x9A209A84FBCFF799ULL)",
                ),
            };
            out.push(format!("rt_x87_push({k});"));
        }
        M::Fadd | M::Faddp | M::Fsub | M::Fsubp | M::Fsubr | M::Fsubrp | M::Fmul | M::Fmulp
        | M::Fdiv | M::Fdivp | M::Fdivr | M::Fdivrp | M::Fiadd | M::Fisub | M::Fisubr
        | M::Fimul | M::Fidiv | M::Fidivr => {
            let (op, reversed) = match m {
                M::Fadd | M::Faddp | M::Fiadd => (0, false),
                M::Fsub | M::Fsubp | M::Fisub => (1, false),
                M::Fsubr | M::Fsubrp | M::Fisubr => (1, true),
                M::Fmul | M::Fmulp | M::Fimul => (2, false),
                M::Fdiv | M::Fdivp | M::Fidiv => (3, false),
                _ => (3, true),
            };
            let pop = matches!(m, M::Faddp | M::Fsubp | M::Fsubrp | M::Fmulp | M::Fdivp | M::Fdivrp);
            // dst = dst op src, or src op dst for the reversed forms.
            let (dst, src) = if instr.op0_kind() == OpKind::Memory {
                match mem_value(g, &f, instr) {
                    Some(v) => ("RT_ST(0)".to_string(), v),
                    None => {
                        trap(g, rva, instr, out);
                        return true;
                    }
                }
            } else if n == 2 {
                (st(reg(0)), st(reg(1)))
            } else if n == 1 {
                (st(reg(0)), "RT_ST(0)".to_string())
            } else {
                ("RT_ST(1)".to_string(), "RT_ST(0)".to_string())
            };
            let (a, b) = if reversed { ("_s", "_d") } else { ("_d", "_s") };
            let pop = if pop { " rt_x87_pop();" } else { "" };
            out.push(format!(
                "{{ {ty} _d = {dst}, _s = {src}; {dst} = {h}arith({a}, {b}, {op});{pop} }}"
            ));
        }
        M::Fcom | M::Fcomp | M::Fcompp | M::Fucom | M::Fucomp | M::Fucompp | M::Ficom
        | M::Ficomp => {
            let src = if n >= 1 && instr.op_kind(n - 1) == OpKind::Memory {
                match mem_value(g, &f, instr) {
                    Some(v) => v,
                    None => {
                        trap(g, rva, instr, out);
                        return true;
                    }
                }
            } else if n >= 1 {
                // The explicit register, even ST(0); ST(1) only when there is none.
                st(reg(n - 1))
            } else {
                "RT_ST(1)".to_string()
            };
            let pops = match m {
                M::Fcompp | M::Fucompp => " rt_x87_pop(); rt_x87_pop();",
                M::Fcomp | M::Fucomp | M::Ficomp => " rt_x87_pop();",
                _ => "",
            };
            out.push(format!("{h}compare(RT_ST(0), {src});{pops}"));
        }
        M::Fcomi | M::Fcomip | M::Fucomi | M::Fucomip => {
            let src = st(reg(n - 1));
            let pop = if matches!(m, M::Fcomip | M::Fucomip) {
                " rt_x87_pop();"
            } else {
                ""
            };
            out.push(format!("{}(c, RT_ST(0), {src});{pop}", f.ucomi));
        }
        M::Fcmovb | M::Fcmove | M::Fcmovbe | M::Fcmovu | M::Fcmovnb | M::Fcmovne
        | M::Fcmovnbe | M::Fcmovnu => {
            let cond = match m {
                M::Fcmovb => "c->cf",
                M::Fcmove => "c->zf",
                M::Fcmovbe => "(c->cf || c->zf)",
                M::Fcmovu => "c->pf",
                M::Fcmovnb => "!c->cf",
                M::Fcmovne => "!c->zf",
                M::Fcmovnbe => "(!c->cf && !c->zf)",
                _ => "!c->pf",
            };
            out.push(format!("if ({cond}) RT_ST(0) = {};", st(reg(1))));
        }
        M::Fldcw => {
            let v = g.read_op(instr, 0);
            out.push(format!("rt_x87_fpcw = (uint16_t)({v});"));
        }
        M::Fnstcw | M::Fstcw => g.write_op(instr, 0, "(uint64_t)rt_x87_fpcw", out),
        M::Fnstsw | M::Fstsw => g.write_op(
            instr,
            0,
            "(uint64_t)((rt_x87_sw & ~0x3800u) | ((rt_x87_top & 7u) << 11))",
            out,
        ),
        M::Fninit | M::Finit => {
            out.push("rt_x87_top = 0; rt_x87_sw = 0; rt_x87_fpcw = 0x037F;".to_string())
        }
        M::Fnclex | M::Fclex => out.push("rt_x87_sw &= 0x7F00u;".to_string()),
        M::Wait | M::Ffree => {}
        M::Fincstp => out.push("rt_x87_top = (rt_x87_top + 1) & 7;".to_string()),
        M::Fdecstp => out.push("rt_x87_top = (rt_x87_top - 1) & 7;".to_string()),
        M::Fnstenv | M::Fstenv | M::Fldenv => {
            let bytes = if instr.memory_size() == MemorySize::FpuEnv14 {
                14
            } else {
                28
            };
            // Both stacks share these helpers: they touch no ST(i).
            let f = if m == M::Fldenv {
                "rt_x87_fldenv"
            } else {
                "rt_x87_fnstenv"
            };
            out.push(format!("{f}({}, {bytes});", g.host(&g.mem_addr(instr), bytes)))
        }
        _ => return false,
    }
    true
}
