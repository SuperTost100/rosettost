//! The x87 instructions x64 compilers and runtimes still emit: long double support in MinGW's
//! printf and libm, integer conversions, transcendental helpers and the control word. The
//! stack holds doubles (`rt_x87` in the runtime); see the x87 helpers in x64_simd_glue.

use super::{mem_addr_expr, read_op, write_op};
use iced_x86::{Instruction, MemorySize, Mnemonic as M, OpKind, Register};
use rosettost_pe::PeFile;

/// Mnemonics this module lifts; ST(i) operands are only modelled for these.
pub(super) fn handles(m: M) -> bool {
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

/// A memory operand as a double, by its size and kind.
fn mem_value(pe: &PeFile, instr: &Instruction) -> Option<String> {
    let addr = mem_addr_expr(pe, instr);
    Some(match instr.memory_size() {
        MemorySize::Float32 => format!("(double)rt_rd_f32({addr})"),
        MemorySize::Float64 => format!("rt_rd_f64({addr})"),
        MemorySize::Float80 => format!("rt_x87_from80({addr})"),
        MemorySize::Int16 => format!("(double)(int16_t)rd16({addr})"),
        MemorySize::Int32 => format!("(double)(int32_t)rd32({addr})"),
        MemorySize::Int64 => format!("(double)(int64_t)rd64({addr})"),
        _ => return None,
    })
}

fn trap(rva: u32, instr: &Instruction, out: &mut Vec<String>) {
    out.push(format!(
        "rt_trap(\"unsupported x87 operand at RVA 0x{rva:x}: {instr}\");"
    ));
}

/// Lifts `instr` if it is an x87 instruction this module handles.
pub(super) fn lift_x87(pe: &PeFile, rva: u32, instr: &Instruction, out: &mut Vec<String>) -> bool {
    let m = instr.mnemonic();
    if !handles(m) {
        return false;
    }
    let n = instr.op_count();
    let reg = |op: u32| instr.op_register(op);
    match m {
        M::Fld | M::Fild => {
            let val = if instr.op0_kind() == OpKind::Register {
                st(reg(0))
            } else {
                match mem_value(pe, instr) {
                    Some(v) => v,
                    None => {
                        trap(rva, instr, out);
                        return true;
                    }
                }
            };
            out.push(format!("{{ double _v = {val}; rt_x87_push(_v); }}"));
        }
        M::Fst | M::Fstp => {
            let store = if instr.op0_kind() == OpKind::Register {
                format!("{} = _v;", st(reg(0)))
            } else {
                let addr = mem_addr_expr(pe, instr);
                match instr.memory_size() {
                    MemorySize::Float32 => {
                        format!("float _f = rt_x87_to_f32(_v); memcpy((void*)(uintptr_t)({addr}), &_f, 4);")
                    }
                    MemorySize::Float64 => format!("memcpy((void*)(uintptr_t)({addr}), &_v, 8);"),
                    MemorySize::Float80 => format!("rt_x87_to80({addr}, _v);"),
                    _ => {
                        trap(rva, instr, out);
                        return true;
                    }
                }
            };
            let pop = if m == M::Fstp { " rt_x87_pop();" } else { "" };
            out.push(format!("{{ double _v = RT_ST(0); {store}{pop} }}"));
        }
        M::Fist | M::Fistp | M::Fisttp => {
            let bits = match instr.memory_size() {
                MemorySize::Int16 => 16,
                MemorySize::Int32 => 32,
                MemorySize::Int64 => 64,
                _ => {
                    trap(rva, instr, out);
                    return true;
                }
            };
            let trunc = u8::from(m == M::Fisttp);
            out.push(format!(
                "{{ uint64_t _i = rt_x87_to_int(RT_ST(0), {bits}, {trunc});"
            ));
            write_op(pe, instr, 0, "_i", out);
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
                "{{ double _t = RT_ST(0); RT_ST(0) = {o}; {o} = _t; }}"
            ));
        }
        M::Fchs => out.push("RT_ST(0) = -RT_ST(0);".to_string()),
        M::Fabs => out.push("RT_ST(0) = __builtin_fabs(RT_ST(0));".to_string()),
        M::Fsqrt => out.push("RT_ST(0) = rt_x87_sqrt(RT_ST(0));".to_string()),
        M::Frndint => out.push("RT_ST(0) = rt_x87_rint(RT_ST(0));".to_string()),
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
        M::Fscale => out.push("RT_ST(0) = rt_x87_scale(RT_ST(0), RT_ST(1));".to_string()),
        M::Fprem => out.push("rt_x87_fprem();".to_string()),
        M::Fprem1 => out.push("rt_x87_fprem1();".to_string()),
        M::Ftst => out.push("rt_x87_compare(RT_ST(0), 0.0);".to_string()),
        M::Fxam => out.push("rt_x87_fxam(RT_ST(0));".to_string()),
        M::Fld1 | M::Fldz | M::Fldpi | M::Fldl2e | M::Fldln2 | M::Fldl2t | M::Fldlg2 => {
            let k = match m {
                M::Fld1 => "1.0",
                M::Fldz => "0.0",
                M::Fldpi => "3.14159265358979323846",
                M::Fldl2e => "1.44269504088896340736",
                M::Fldln2 => "0.69314718055994530942",
                M::Fldl2t => "3.32192809488736234787",
                _ => "0.30102999566398119521",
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
                match mem_value(pe, instr) {
                    Some(v) => ("RT_ST(0)".to_string(), v),
                    None => {
                        trap(rva, instr, out);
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
                "{{ double _d = {dst}, _s = {src}; {dst} = rt_x87_arith({a}, {b}, {op});{pop} }}"
            ));
        }
        M::Fcom | M::Fcomp | M::Fcompp | M::Fucom | M::Fucomp | M::Fucompp | M::Ficom
        | M::Ficomp => {
            let src = if n >= 1 && instr.op_kind(n - 1) == OpKind::Memory {
                match mem_value(pe, instr) {
                    Some(v) => v,
                    None => {
                        trap(rva, instr, out);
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
            out.push(format!("rt_x87_compare(RT_ST(0), {src});{pops}"));
        }
        M::Fcomi | M::Fcomip | M::Fucomi | M::Fucomip => {
            let src = st(reg(n - 1));
            let pop = if matches!(m, M::Fcomip | M::Fucomip) {
                " rt_x87_pop();"
            } else {
                ""
            };
            out.push(format!("rt_ucomisd(c, RT_ST(0), {src});{pop}"));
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
            let v = read_op(pe, instr, 0);
            out.push(format!("rt_x87_fpcw = (uint16_t)({v});"));
        }
        M::Fnstcw | M::Fstcw => write_op(pe, instr, 0, "(uint64_t)rt_x87_fpcw", out),
        M::Fnstsw | M::Fstsw => write_op(
            pe,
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
            let f = if m == M::Fldenv {
                "rt_x87_fldenv"
            } else {
                "rt_x87_fnstenv"
            };
            out.push(format!("{f}({}, {bytes});", mem_addr_expr(pe, instr)))
        }
        _ => return false,
    }
    true
}
