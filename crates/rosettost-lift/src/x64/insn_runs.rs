//! Compact storage for the instructions function discovery finds.

use iced_x86::{Decoder, DecoderOptions, Instruction};
use rosettost_pe::PeFile;
use std::collections::BTreeMap;

/// A function's instruction addresses, as runs of back-to-back instructions: `(first RVA,
/// count)`. Every function is discovered before any is lifted, and keeping their decoded
/// `Instruction`s (40 bytes each, in a map) took gigabytes in programs with 100 MB of code,
/// so the first pass keeps only where the instructions are and the second decodes each
/// function again just before lifting it. Decoding the same bytes gives the same instructions.
pub(crate) struct InsnRuns(Vec<(u32, u32)>);

impl InsnRuns {
    pub(crate) fn new(insns: &BTreeMap<u32, Instruction>) -> Self {
        let mut runs: Vec<(u32, u32)> = Vec::new();
        let mut next = None;
        for (&rva, instr) in insns {
            match runs.last_mut() {
                Some((_, count)) if next == Some(rva) => *count += 1,
                _ => runs.push((rva, 1)),
            }
            next = Some(rva.saturating_add(instr.len() as u32));
        }
        runs.shrink_to_fit();
        InsnRuns(runs)
    }

    /// The instructions again, as `decode_at` decoded them when the function was discovered.
    pub(crate) fn decode(&self, pe: &PeFile) -> BTreeMap<u32, Instruction> {
        let mut insns = BTreeMap::new();
        for &(start, count) in &self.0 {
            let mut rva = start;
            for _ in 0..count {
                let Some(instr) = decode_at(pe, rva) else {
                    break;
                };
                insns.insert(rva, instr);
                rva = rva.saturating_add(instr.len() as u32);
            }
        }
        insns
    }
}

/// The instruction at `rva`, decoded from the bytes up to the end of its section's file data.
/// `None` when the RVA is outside an executable section's file data. The instruction can be
/// invalid.
pub(crate) fn decode_at(pe: &PeFile, rva: u32) -> Option<Instruction> {
    let sec = pe.section_containing_rva(rva)?;
    if !sec.executable {
        return None;
    }
    let off = pe.rva_to_offset(rva)?;
    let sec_end_off = (sec.raw_offset as usize)
        .saturating_add(sec.raw_size as usize)
        .min(pe.raw.len());
    if off >= sec_end_off {
        return None;
    }
    let rip = pe.image_base.saturating_add(u64::from(rva));
    let mut decoder = Decoder::with_ip(64, &pe.raw[off..sec_end_off], rip, DecoderOptions::NONE);
    Some(decoder.decode())
}

#[cfg(test)]
pub(crate) mod tests {
    use super::*;

    /// A minimal PE32+ image with one executable section holding `code` at RVA 0x1000; the
    /// section's file data is 0x200 bytes.
    pub(crate) fn image_with_code(code: &[u8]) -> PeFile {
        let mut img = vec![0u8; 0x400];
        img[0] = b'M';
        img[1] = b'Z';
        img[0x3c] = 0x80;
        img[0x80..0x84].copy_from_slice(b"PE\0\0");
        let coff = 0x84;
        img[coff..coff + 2].copy_from_slice(&0x8664u16.to_le_bytes());
        img[coff + 2..coff + 4].copy_from_slice(&1u16.to_le_bytes());
        img[coff + 16..coff + 18].copy_from_slice(&240u16.to_le_bytes());
        img[coff + 18..coff + 20].copy_from_slice(&0x22u16.to_le_bytes());
        let opt = coff + 20;
        img[opt..opt + 2].copy_from_slice(&0x20bu16.to_le_bytes());
        img[opt + 16..opt + 20].copy_from_slice(&0x1000u32.to_le_bytes());
        img[opt + 24..opt + 32].copy_from_slice(&0x1_4000_0000u64.to_le_bytes());
        img[opt + 32..opt + 36].copy_from_slice(&0x1000u32.to_le_bytes());
        img[opt + 36..opt + 40].copy_from_slice(&0x200u32.to_le_bytes());
        img[opt + 56..opt + 60].copy_from_slice(&0x2000u32.to_le_bytes());
        img[opt + 60..opt + 64].copy_from_slice(&0x400u32.to_le_bytes());
        img[opt + 68..opt + 70].copy_from_slice(&3u16.to_le_bytes());
        img[opt + 108..opt + 112].copy_from_slice(&16u32.to_le_bytes());
        let sec = opt + 240;
        img[sec..sec + 5].copy_from_slice(b".text");
        img[sec + 8..sec + 12].copy_from_slice(&0x1000u32.to_le_bytes());
        img[sec + 12..sec + 16].copy_from_slice(&0x1000u32.to_le_bytes());
        img[sec + 16..sec + 20].copy_from_slice(&0x200u32.to_le_bytes());
        img[sec + 20..sec + 24].copy_from_slice(&0x400u32.to_le_bytes());
        img[sec + 36..sec + 40].copy_from_slice(&0x6000_0020u32.to_le_bytes());
        let mut data = code.to_vec();
        data.resize(0x200, 0xcc);
        img.extend_from_slice(&data);
        PeFile::parse(img).expect("test image parses")
    }

    #[test]
    fn runs_decode_back_to_the_same_instructions() {
        let mut code = vec![
            0x48, 0x89, 0xc8, // 0x1000: mov rax, rcx
            0x48, 0x83, 0xc0, 0x01, // 0x1003: add rax, 1
            0xc3, // 0x1007: ret
        ];
        code.resize(0x10, 0x90);
        code.extend_from_slice(&[0x48, 0xb8, 1, 2, 3, 4, 5, 6, 7, 8]); // 0x1010: mov rax, imm64
        code.extend_from_slice(&[0xeb, 0xfe]); // 0x101a: jmp $
        let pe = image_with_code(&code);
        // Two blocks, a gap, and an instruction decoded from inside another one (an exception
        // resume point can overlap other code).
        let mut insns = BTreeMap::new();
        for rva in [0x1000, 0x1003, 0x1007, 0x1010, 0x101a, 0x1012] {
            insns.insert(rva, decode_at(&pe, rva).unwrap());
        }
        let runs = InsnRuns::new(&insns);
        assert_eq!(
            runs.0,
            vec![(0x1000, 3), (0x1010, 1), (0x1012, 1), (0x101a, 1)]
        );
        assert_eq!(runs.decode(&pe), insns);
        assert_eq!(decode_at(&pe, 0x3000), None);
    }
}
