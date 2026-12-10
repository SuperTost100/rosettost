//! The function table every Go binary carries (`runtime.pclntab`), which the Go runtime reads
//! for tracebacks and garbage collection. The translator reads the function entries, names and
//! `deferreturn` offsets from it.

use crate::Section;

/// One function of a Go module.
#[derive(Debug, Clone)]
pub struct GoFunc {
    pub entry_rva: u32,
    pub name: String,
    /// Offset from the entry of the `CALL runtime.deferreturn` a recovered panic continues at,
    /// or 0.
    pub deferreturn: u32,
}

/// The magic numbers of the table layouts since Go 1.18 (1.20 changed only the magic).
const MAGICS: [u32; 2] = [0xFFFF_FFF1, 0xFFFF_FFF0];

/// The functions of the Go module in `bytes`, sorted by entry, or none when no table is found.
pub(crate) fn parse_pclntab(bytes: &[u8], sections: &[Section], image_base: u64) -> Vec<GoFunc> {
    for s in sections.iter().filter(|s| !s.executable) {
        let start = s.raw_offset as usize;
        let end = start.saturating_add(s.raw_size as usize).min(bytes.len());
        if start >= end {
            continue;
        }
        let data = &bytes[start..end];
        let mut at = 0usize;
        while at + 8 <= data.len() {
            let magic = u32::from_le_bytes(data[at..at + 4].try_into().unwrap());
            if MAGICS.contains(&magic)
                && data[at + 4] == 0
                && data[at + 5] == 0
                && matches!(data[at + 6], 1 | 2 | 4)
                && matches!(data[at + 7], 4 | 8)
                && let Some(funcs) = read_table(data, at, sections, image_base)
            {
                return funcs;
            }
            at += 8;
        }
    }
    Vec::new()
}

fn read_table(
    data: &[u8],
    hdr: usize,
    sections: &[Section],
    image_base: u64,
) -> Option<Vec<GoFunc>> {
    let ptr = usize::from(data[hdr + 7]);
    let word = |i: usize| -> Option<u64> {
        let o = hdr.checked_add(8)?.checked_add(i.checked_mul(ptr)?)?;
        let b = data.get(o..o + ptr)?;
        Some(if ptr == 8 {
            u64::from_le_bytes(b.try_into().ok()?)
        } else {
            u64::from(u32::from_le_bytes(b.try_into().ok()?))
        })
    };
    let nfunc = usize::try_from(word(0)?).ok()?;
    let text_start = word(2)?;
    let funcname_off = usize::try_from(word(3)?).ok()?;
    let pcln_off = usize::try_from(word(7)?).ok()?;
    if nfunc == 0 || nfunc > 4_000_000 {
        return None;
    }
    // A position-independent image keeps textStart for the loader to fill in; the entries are
    // then offsets from the start of .text, where the Go linker puts runtime.text.
    let text_rva = if text_start == 0 {
        sections.iter().find(|s| s.name == ".text")?.virtual_address
    } else {
        u32::try_from(text_start.checked_sub(image_base)?).ok()?
    };
    let names = hdr.checked_add(funcname_off)?;
    let functab = hdr.checked_add(pcln_off)?;
    let u32_at = |o: usize| -> Option<u32> {
        Some(u32::from_le_bytes(
            data.get(o..o.checked_add(4)?)?.try_into().ok()?,
        ))
    };
    let mut funcs = Vec::with_capacity(nfunc);
    let mut last_entry = 0u32;
    for k in 0..nfunc {
        let entry_off = u32_at(functab + 8 * k)?;
        let func_off = u32_at(functab + 8 * k + 4)? as usize;
        // The table is sorted by entry; anything else means this is not a function table.
        if k > 0 && entry_off < last_entry {
            return None;
        }
        last_entry = entry_off;
        let f = functab.checked_add(func_off)?;
        // _func starts with entryOff, nameOff, args and deferreturn.
        if u32_at(f)? != entry_off {
            return None;
        }
        let name_off = u32_at(f + 4)? as usize;
        let deferreturn = u32_at(f + 12)?;
        let n0 = names.checked_add(name_off)?;
        let name_len = data.get(n0..)?.iter().position(|&b| b == 0)?;
        let name = String::from_utf8_lossy(&data[n0..n0 + name_len]).into_owned();
        funcs.push(GoFunc {
            entry_rva: text_rva.checked_add(entry_off)?,
            name,
            deferreturn,
        });
    }
    Some(funcs)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn section(name: &str, va: u32, raw: u32, size: u32, executable: bool) -> Section {
        Section {
            name: name.to_string(),
            virtual_address: va,
            virtual_size: size,
            raw_offset: raw,
            raw_size: size,
            characteristics: 0,
            executable,
            readable: true,
            writable: false,
            entropy: 0.0,
        }
    }

    /// A Go 1.20+ table with two functions: `main.main` at .text+0x40 and `main.f` at
    /// .text+0x100 with a deferreturn call at +0x2a.
    fn table(text_start: u64) -> Vec<u8> {
        let mut t = vec![0u8; 0x200];
        t[0..4].copy_from_slice(&0xFFFF_FFF1u32.to_le_bytes());
        t[6] = 1; // minLC
        t[7] = 8; // ptrSize
        let words: [u64; 8] = [2, 0, text_start, 0x60, 0, 0, 0, 0x80];
        for (i, w) in words.iter().enumerate() {
            t[8 + 8 * i..16 + 8 * i].copy_from_slice(&w.to_le_bytes());
        }
        t[0x60..0x6a].copy_from_slice(b"main.main\0");
        t[0x6a..0x71].copy_from_slice(b"main.f\0");
        // functab at 0x80: {entryOff, funcOff} pairs, then the _func records.
        let funcs = [(0x40u32, 0x20u32, 0u32, 0u32), (0x100, 0x40, 10, 0x2a)];
        for (k, &(entry, foff, name, defer)) in funcs.iter().enumerate() {
            let at = 0x80 + 8 * k;
            t[at..at + 4].copy_from_slice(&entry.to_le_bytes());
            t[at + 4..at + 8].copy_from_slice(&foff.to_le_bytes());
            let f = 0x80 + foff as usize;
            t[f..f + 4].copy_from_slice(&entry.to_le_bytes());
            t[f + 4..f + 8].copy_from_slice(&name.to_le_bytes());
            t[f + 12..f + 16].copy_from_slice(&defer.to_le_bytes());
        }
        t
    }

    #[test]
    fn reads_entries_names_and_deferreturn_offsets() {
        let mut bytes = vec![0u8; 0x400];
        bytes.extend(table(0));
        let sections = [
            section(".text", 0x1000, 0x200, 0x200, true),
            section(".rdata", 0x3000, 0x400, 0x200, false),
        ];
        let funcs = parse_pclntab(&bytes, &sections, 0x1_4000_0000);
        let got: Vec<(u32, &str, u32)> = funcs
            .iter()
            .map(|f| (f.entry_rva, f.name.as_str(), f.deferreturn))
            .collect();
        assert_eq!(got, [(0x1040, "main.main", 0), (0x1100, "main.f", 0x2a)]);

        // A table whose textStart is filled in gives entries from that address.
        let mut bytes = vec![0u8; 0x400];
        bytes.extend(table(0x1_4000_2000));
        let funcs = parse_pclntab(&bytes, &sections, 0x1_4000_0000);
        assert_eq!(funcs[0].entry_rva, 0x2040);
    }

    #[test]
    fn a_table_whose_entries_go_down_is_no_table() {
        let mut t = table(0);
        // The second function now starts before the first.
        t[0x88..0x8c].copy_from_slice(&0x10u32.to_le_bytes());
        t[0xc0..0xc4].copy_from_slice(&0x10u32.to_le_bytes());
        let mut bytes = vec![0u8; 0x400];
        bytes.extend(t);
        let sections = [section(".rdata", 0x3000, 0x400, 0x200, false)];
        assert!(parse_pclntab(&bytes, &sections, 0).is_empty());
    }
}
