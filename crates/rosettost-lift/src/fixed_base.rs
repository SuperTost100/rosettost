//! x64 executables without relocations whose preferred base can't be mapped. macOS reserves the
//! low 4 GB of every 64-bit process, so an image based at 0x400000 (old MinGW builds such as
//! Lua's and Perl's) has to load elsewhere there. The translator prepares for that: the lifter
//! writes the image addresses it finds in instructions as `_mod_base + rva` (see
//! `x64::fixed_image_rva`), and this module turns the 8-byte pointers in the image's data into
//! relocations that the loader applies only when the image moves. On Linux the image keeps its
//! preferred base and none of this changes a value.

use crate::x64::{
    fixed_image_rva, image_displacement_rva, image_immediate_rva, image_immediate_value,
};
use iced_x86::{Decoder, DecoderOptions, OpKind};
use rosettost_ir::LiftedFunction;
use rosettost_pe::{PackerWarning, PeFile, Relocation, RelocationKind};

/// What moving the image involves.
#[derive(Debug, Default)]
pub struct MovePlan {
    /// Aligned 8-byte data words that hold image addresses: patched when the image moves.
    pub data_relocations: Vec<Relocation>,
    /// Unaligned 8-byte data windows that look like image addresses: left alone.
    pub unaligned: Vec<(u32, u64)>,
    /// Instructions with an image address the lifter translated.
    pub code_sites: usize,
    /// Of those, the ones whose address is a 32-bit immediate, with their text.
    pub imm32_sites: Vec<(u32, String)>,
    /// Immediates in the image's range that stay numbers (see `x64::image_immediate_rva`).
    pub number_sites: Vec<(u32, String)>,
}

/// Plans the move of `pe` (an x64 image without relocations) from its lifted functions, which
/// it takes one at a time as the lifter hands them on.
pub struct MovePlanner {
    plan: MovePlan,
    /// The bytes of decoded instructions. Code sections also hold data (MinGW links its
    /// constructor and destructor lists into .text), and a table there can decode as code too
    /// (a pointer ending in 0xc3 is a `ret`), so aligned words are patched wherever they are:
    /// translated code never reads its own instruction bytes. Only the list of unaligned
    /// candidates skips decoded instructions, which would otherwise fill it with noise.
    in_code: Vec<bool>,
}

impl MovePlanner {
    pub fn new(image_len: usize) -> Self {
        MovePlanner {
            plan: MovePlan::default(),
            in_code: vec![false; image_len],
        }
    }

    pub fn add(&mut self, pe: &PeFile, f: &LiftedFunction) {
        let (plan, in_code) = (&mut self.plan, &mut self.in_code);
        for &rva in &f.label_rvas {
            let Some(bytes) = (1..=15).rev().find_map(|n| pe.read_bytes_at_rva(rva, n)) else {
                continue;
            };
            let mut decoder = Decoder::with_ip(
                64,
                bytes,
                pe.image_base + u64::from(rva),
                DecoderOptions::NONE,
            );
            let instr = decoder.decode();
            if instr.is_invalid() {
                continue;
            }
            let start = rva as usize;
            let end = (start + instr.len()).min(in_code.len());
            if start < end {
                in_code[start..end].fill(true);
            }
            let imm32 = (0..instr.op_count()).any(|op| {
                image_immediate_rva(pe, &instr, op).is_some()
                    && matches!(
                        instr.op_kind(op),
                        OpKind::Immediate32 | OpKind::Immediate32to64
                    )
            });
            let any_imm =
                (0..instr.op_count()).any(|op| image_immediate_rva(pe, &instr, op).is_some());
            if imm32 {
                plan.imm32_sites.push((rva, instr.to_string()));
            }
            if (0..instr.op_count()).any(|op| {
                image_immediate_rva(pe, &instr, op).is_none()
                    && image_immediate_value(&instr, op)
                        .is_some_and(|v| fixed_image_rva(pe, v).is_some())
            }) {
                plan.number_sites.push((rva, instr.to_string()));
            }
            if any_imm || image_displacement_rva(pe, &instr).is_some() {
                plan.code_sites += 1;
            }
        }
    }

    /// The plan, once every function of `pe` was added.
    pub fn finish(self, pe: &PeFile, image: &[u8]) -> MovePlan {
        let (mut plan, in_code) = (self.plan, self.in_code);
        for s in &pe.sections {
            let start = s.virtual_address as usize;
            let end = start
                .saturating_add(s.virtual_size.min(s.raw_size) as usize)
                .min(image.len());
            let mut pos = start;
            while pos + 8 <= end {
                let value = u64::from_le_bytes(image[pos..pos + 8].try_into().unwrap());
                if fixed_image_rva(pe, value).is_some() {
                    if pos.is_multiple_of(8) {
                        plan.data_relocations.push(Relocation {
                            rva: pos as u32,
                            kind: RelocationKind::Dir64,
                        });
                    } else if !in_code[pos..pos + 8].contains(&true) {
                        plan.unaligned.push((pos as u32, value));
                    }
                }
                pos += 1;
            }
        }
        plan
    }
}

impl MovePlan {
    /// The warnings `inspect` lists: one summary, then each site to check.
    pub fn warnings(&self, pe: &PeFile) -> Vec<PackerWarning> {
        let mut w = vec![PackerWarning {
            kind: "moves_image".to_string(),
            detail: format!(
                "has no relocations and is based at 0x{:x}; where that range is taken (on a Mac, below 4 GB) it loads elsewhere, with {} image addresses in its code and {} pointers in its data patched",
                pe.image_base,
                self.code_sites,
                self.data_relocations.len()
            ),
        }];
        for (rva, text) in &self.imm32_sites {
            w.push(PackerWarning {
                kind: "moved_image_imm32".to_string(),
                detail: format!(
                    "RVA 0x{rva:x}: `{text}` holds an image address in a 32-bit immediate; it is translated to the moved address, but code that keeps it in 32 bits would cut it"
                ),
            });
        }
        for (rva, text) in &self.number_sites {
            w.push(PackerWarning {
                kind: "moved_image_number".to_string(),
                detail: format!(
                    "RVA 0x{rva:x}: `{text}` has an immediate in the image's range; it stays a number, so if it is an address it keeps the old one"
                ),
            });
        }
        for (rva, value) in &self.unaligned {
            w.push(PackerWarning {
                kind: "moved_image_unaligned".to_string(),
                detail: format!(
                    "RVA 0x{rva:x}: the unaligned 8 bytes 0x{value:x} look like an image address and are not patched"
                ),
            });
        }
        w
    }
}
