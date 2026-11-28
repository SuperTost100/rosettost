//! BMI1, BMI2, ADX, CRC32, MOVBE and LAHF/SAHF. Flags the manuals leave undefined are left
//! as they were.

use super::{mask_for_bits, op_bit_width, read_op, write_op};
use iced_x86::{Instruction, Mnemonic};
use rosettost_pe::PeFile;

/// `c->sf` and `c->zf` for the `bits`-wide value `_r`.
fn sf_zf(bits: u32) -> String {
    format!(
        "c->sf = (uint8_t)((_r >> {}) & 1u); c->zf = (_r == 0);",
        bits - 1
    )
}

/// Lifts `instr` if it is one of the scalar bit-manipulation instructions this module handles.
pub(super) fn lift_bitops(pe: &PeFile, instr: &Instruction, out: &mut Vec<String>) -> bool {
    let m = instr.mnemonic();
    let bits = op_bit_width(instr, 0);
    let mask = mask_for_bits(bits);
    let push = |head: String, val: &str, out: &mut Vec<String>| {
        out.push(head);
        write_op(pe, instr, 0, val, out);
        out.push("}".to_string());
    };
    match m {
        Mnemonic::Andn => {
            let (a, b) = (read_op(pe, instr, 1), read_op(pe, instr, 2));
            push(
                format!(
                    "{{ uint64_t _r = (~({a}) & ({b})) & {mask}; {} c->cf = 0; c->of = 0;",
                    sf_zf(bits)
                ),
                "_r",
                out,
            );
        }
        Mnemonic::Bextr => {
            let (src, ctl) = (read_op(pe, instr, 1), read_op(pe, instr, 2));
            push(
                format!(
                    "{{ uint64_t _s = ({src}) & {mask}, _k = ({ctl}); unsigned _st = (unsigned)(_k & 0xFF), _ln = (unsigned)((_k >> 8) & 0xFF); uint64_t _r = _st < {bits} ? _s >> _st : 0; if (_ln < {bits}) _r &= (1ULL << _ln) - 1; c->zf = (_r == 0); c->cf = 0; c->of = 0;"
                ),
                "_r",
                out,
            );
        }
        Mnemonic::Blsi | Mnemonic::Blsmsk | Mnemonic::Blsr => {
            let src = read_op(pe, instr, 1);
            let (expr, flags) = match m {
                Mnemonic::Blsi => ("_s & (0 - _s)", format!("{} c->cf = (_s != 0);", sf_zf(bits))),
                Mnemonic::Blsmsk => (
                    "_s ^ (_s - 1)",
                    format!("c->sf = (uint8_t)((_r >> {}) & 1u); c->zf = 0; c->cf = (_s == 0);", bits - 1),
                ),
                _ => ("_s & (_s - 1)", format!("{} c->cf = (_s == 0);", sf_zf(bits))),
            };
            push(
                format!(
                    "{{ uint64_t _s = ({src}) & {mask}; uint64_t _r = ({expr}) & {mask}; {flags} c->of = 0;"
                ),
                "_r",
                out,
            );
        }
        Mnemonic::Bzhi => {
            let (src, idx) = (read_op(pe, instr, 1), read_op(pe, instr, 2));
            push(
                format!(
                    "{{ uint64_t _s = ({src}) & {mask}; unsigned _n = (unsigned)(({idx}) & 0xFF); uint64_t _r = _n < {bits} ? _s & ((1ULL << _n) - 1) : _s; c->cf = (_n > {}); {} c->of = 0;",
                    bits - 1,
                    sf_zf(bits)
                ),
                "_r",
                out,
            );
        }
        Mnemonic::Mulx => {
            // hi:lo = rdx * src. The low half is written first, so the high half wins when both
            // destinations are the same register.
            let src = read_op(pe, instr, 2);
            if bits == 64 {
                out.push(format!(
                    "{{ unsigned __int128 _p = (unsigned __int128)c->rdx * (uint64_t)({src}); uint64_t _lo = (uint64_t)_p, _hi = (uint64_t)(_p >> 64);"
                ));
            } else {
                out.push(format!(
                    "{{ uint64_t _p = (uint64_t)(uint32_t)c->rdx * (uint32_t)({src}); uint64_t _lo = (uint32_t)_p, _hi = _p >> 32;"
                ));
            }
            write_op(pe, instr, 1, "_lo", out);
            write_op(pe, instr, 0, "_hi", out);
            out.push("}".to_string());
        }
        Mnemonic::Pdep | Mnemonic::Pext => {
            let (src, sel) = (read_op(pe, instr, 1), read_op(pe, instr, 2));
            let f = if m == Mnemonic::Pdep {
                "rt_pdep"
            } else {
                "rt_pext"
            };
            push(
                format!("{{ uint64_t _r = {f}(({src}) & {mask}, ({sel}) & {mask});"),
                "_r",
                out,
            );
        }
        Mnemonic::Rorx => {
            let src = read_op(pe, instr, 1);
            let n = instr.immediate8() as u32 & (bits - 1);
            let val = if n == 0 {
                "_s".to_string()
            } else {
                format!("((_s >> {n}) | (_s << {})) & {mask}", bits - n)
            };
            push(
                format!("{{ uint64_t _s = ({src}) & {mask}; uint64_t _r = {val};"),
                "_r",
                out,
            );
        }
        Mnemonic::Sarx | Mnemonic::Shlx | Mnemonic::Shrx => {
            let (src, cnt) = (read_op(pe, instr, 1), read_op(pe, instr, 2));
            let cmask = if bits == 64 { 63 } else { 31 };
            let expr = match m {
                Mnemonic::Shlx => "(_s << _n)".to_string(),
                Mnemonic::Shrx => "(_s >> _n)".to_string(),
                _ => format!("(uint64_t)((int{bits}_t)_s >> _n)"),
            };
            push(
                format!(
                    "{{ uint64_t _s = ({src}) & {mask}; unsigned _n = (unsigned)(({cnt}) & {cmask}); uint64_t _r = {expr} & {mask};"
                ),
                "_r",
                out,
            );
        }
        Mnemonic::Adcx | Mnemonic::Adox => {
            let flag = if m == Mnemonic::Adcx { "cf" } else { "of" };
            let (a, b) = (read_op(pe, instr, 0), read_op(pe, instr, 1));
            push(
                format!(
                    "{{ uint64_t _a = ({a}) & {mask}, _b = ({b}) & {mask}; uint64_t _r = (_a + _b + c->{flag}) & {mask}; c->{flag} = c->{flag} ? (_r <= _a) : (_r < _a);"
                ),
                "_r",
                out,
            );
        }
        Mnemonic::Crc32 => {
            let acc = read_op(pe, instr, 0);
            let src = read_op(pe, instr, 1);
            let bytes = op_bit_width(instr, 1) / 8;
            push(
                format!("{{ uint64_t _r = rt_crc32c((uint32_t)({acc}), (uint64_t)({src}), {bytes});"),
                "_r",
                out,
            );
        }
        Mnemonic::Movbe => {
            let src = read_op(pe, instr, 1);
            let swap = match bits {
                16 => "__builtin_bswap16((uint16_t)_s)",
                32 => "__builtin_bswap32((uint32_t)_s)",
                _ => "__builtin_bswap64(_s)",
            };
            push(
                format!("{{ uint64_t _s = ({src}); uint64_t _r = {swap};"),
                "_r",
                out,
            );
        }
        // shortcut: AF is not modelled, so lahf stores 0 for it and sahf drops it; upgrade if
        // a guest ever relies on BCD adjust semantics through AH.
        Mnemonic::Lahf => out.push(
            "c->rax = (c->rax & ~0xFF00ULL) | ((uint64_t)((c->sf << 7) | (c->zf << 6) | (c->pf << 2) | 2u | c->cf) << 8);"
                .to_string(),
        ),
        Mnemonic::Sahf => out.push(
            "{ uint8_t _h = (uint8_t)(c->rax >> 8); c->sf = (_h >> 7) & 1u; c->zf = (_h >> 6) & 1u; c->pf = (_h >> 2) & 1u; c->cf = _h & 1u; }"
                .to_string(),
        ),
        _ => return false,
    }
    true
}
