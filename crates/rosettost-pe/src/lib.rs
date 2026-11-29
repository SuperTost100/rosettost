mod go;

pub use go::GoFunc;
use serde::Serialize;
use std::collections::HashMap;
use thiserror::Error;

const DOS_MAGIC: u16 = 0x5A4D; // "MZ"
const PE_SIGNATURE: [u8; 4] = *b"PE\0\0";
const PE32_MAGIC: u16 = 0x010B;
const PE32_PLUS_MAGIC: u16 = 0x020B;

const MACHINE_I386: u16 = 0x014C;
const MACHINE_AMD64: u16 = 0x8664;
const MACHINE_ARM64: u16 = 0xAA64;

const IMAGE_SCN_MEM_EXECUTE: u32 = 0x2000_0000;
const IMAGE_SCN_MEM_READ: u32 = 0x4000_0000;
const IMAGE_SCN_MEM_WRITE: u32 = 0x8000_0000;

/// Section names that packers and protectors give the sections holding the compressed or
/// encrypted program, with the tool's name. Such a program writes its real code into memory
/// when it starts, so there is nothing to translate ahead of time.
const KNOWN_PACKER_SECTIONS: &[(&str, &str)] = &[
    ("upx0", "UPX"),
    ("upx1", "UPX"),
    ("upx2", "UPX"),
    (".vmp0", "VMProtect"),
    (".vmp1", "VMProtect"),
    (".themida", "Themida"),
    (".aspack", "ASPack"),
    (".adata", "ASPack"),
    (".nsp0", "NsPack"),
    (".nsp1", "NsPack"),
    (".petite", "Petite"),
    (".mpress1", "MPRESS"),
    (".mpress2", "MPRESS"),
];

/// The marker of the build information record every Go module carries.
const GO_BUILDINFO_MAGIC: &[u8] = b"\xff Go buildinf:";

/// Whether the file has Go's build information record where the Go linker puts it: inside a
/// section's data, at an address aligned to 16, followed by the pointer size (4 or 8). The
/// marker bytes alone, in an overlay or a string, don't count.
fn has_go_buildinfo(bytes: &[u8], sections: &[Section]) -> bool {
    sections.iter().any(|s| {
        let start = s.raw_offset as usize;
        let end = start.saturating_add(s.raw_size as usize).min(bytes.len());
        if start >= end {
            return false;
        }
        let data = &bytes[start..end];
        let mut from = 0;
        while let Some(i) = data[from..]
            .windows(GO_BUILDINFO_MAGIC.len())
            .position(|w| w == GO_BUILDINFO_MAGIC)
        {
            let at = from + i;
            let rva = u64::from(s.virtual_address) + at as u64;
            if rva.is_multiple_of(16)
                && matches!(data.get(at + GO_BUILDINFO_MAGIC.len()), Some(4 | 8))
            {
                return true;
            }
            from = at + 1;
        }
        false
    })
}

#[derive(Debug, Error)]
pub enum PeError {
    #[error("file is too small or truncated while reading {context}")]
    Truncated { context: &'static str },
    #[error("invalid DOS MZ signature: 0x{0:04x}")]
    InvalidDosMagic(u16),
    #[error("invalid PE signature at offset 0x{0:x}")]
    InvalidPeSignature(usize),
    #[error("unsupported optional header magic: 0x{0:04x}")]
    UnsupportedOptionalHeader(u16),
    #[error("unsupported COFF machine architecture: 0x{0:04x}")]
    UnsupportedMachine(u16),
    #[error("invalid section or RVA mapping: {0}")]
    InvalidMapping(String),
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum Architecture {
    X64,
    Arm64,
    X86,
}

impl Architecture {
    pub fn display_name(self) -> &'static str {
        match self {
            Architecture::X64 => "x64 (AMD64)",
            Architecture::Arm64 => "ARM64 (AArch64)",
            Architecture::X86 => "x86 (32-bit)",
        }
    }

    pub fn is_64bit(self) -> bool {
        matches!(self, Architecture::X64 | Architecture::Arm64)
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum Subsystem {
    Console,
    WindowsGui,
    Other(u16),
}

#[derive(Debug, Clone, Serialize)]
pub struct Section {
    pub name: String,
    pub virtual_address: u32,
    pub virtual_size: u32,
    pub raw_offset: u32,
    pub raw_size: u32,
    pub characteristics: u32,
    pub executable: bool,
    pub readable: bool,
    pub writable: bool,
    pub entropy: f64,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[serde(tag = "kind", content = "value", rename_all = "snake_case")]
pub enum ImportSymbol {
    ByName(String),
    ByOrdinal(u16),
}

impl ImportSymbol {
    pub fn display(&self) -> String {
        match self {
            ImportSymbol::ByName(name) => name.clone(),
            ImportSymbol::ByOrdinal(ord) => format!("#{ord}"),
        }
    }
}

#[derive(Debug, Clone, Serialize)]
pub struct ImportEntry {
    pub dll_name: String,
    pub dll_lower: String,
    pub symbol: ImportSymbol,
    pub iat_rva: u32,
    /// The import comes from the delay-load directory. Its IAT slot is resolved at startup like
    /// a normal import, so the delay-load helper in the guest never runs.
    pub delay_load: bool,
}

#[derive(Debug, Clone, Serialize)]
pub struct ExportEntry {
    pub name: Option<String>,
    pub ordinal: u32,
    pub rva: u32,
    pub forwarder: Option<String>,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum RelocationKind {
    Absolute,
    HighLow,
    Dir64,
    Other(u8),
}

#[derive(Debug, Clone, Copy, Serialize)]
pub struct Relocation {
    pub rva: u32,
    pub kind: RelocationKind,
}

#[derive(Debug, Clone, Copy, Serialize)]
pub struct RuntimeFunction {
    pub begin_rva: u32,
    pub end_rva: u32,
    pub unwind_rva: u32,
}

#[derive(Debug, Clone, Serialize)]
pub struct PackerWarning {
    pub kind: String,
    pub detail: String,
}

/// The static TLS directory (`IMAGE_TLS_DIRECTORY`), with every address turned into an RVA.
#[derive(Debug, Clone, Serialize)]
pub struct TlsDirectory {
    /// RVA of the per-thread template that each new thread's block is copied from.
    pub raw_data_rva: u32,
    /// Bytes copied from the template.
    pub raw_data_size: u32,
    /// Zero bytes that follow the copied template in each block.
    pub zero_fill: u32,
    /// RVA of the 32-bit slot the loader writes this module's TLS index to (0 when absent).
    pub index_rva: u32,
    /// RVA of the NULL-terminated callback array (0 when absent).
    pub callbacks_rva: u32,
    /// The callbacks listed in the file, as RVAs. The runtime reads the array from memory, as
    /// Windows does; this list makes sure the lifter translates each one.
    pub callback_rvas: Vec<u32>,
    /// `Characteristics`; bits 20-23 hold the block alignment.
    pub characteristics: u32,
}

#[derive(Debug, Clone, Copy)]
struct DataDirectory {
    rva: u32,
    size: u32,
}

#[derive(Debug, Clone)]
pub struct PeFile {
    pub raw: Vec<u8>,
    pub architecture: Architecture,
    pub is_dll: bool,
    pub relocs_stripped: bool,
    pub has_tls: bool,
    pub has_delay_imports: bool,
    pub tls: Option<TlsDirectory>,
    pub subsystem: Subsystem,
    pub image_base: u64,
    pub entry_point_rva: u32,
    pub size_of_image: u32,
    pub size_of_headers: u32,
    pub stack_reserve: u64,
    pub sections: Vec<Section>,
    pub imports: Vec<ImportEntry>,
    pub exports: Vec<ExportEntry>,
    pub relocations: Vec<Relocation>,
    pub runtime_functions: Vec<RuntimeFunction>,
    pub is_dotnet: bool,
    /// The packer or protector whose stub the entry point starts (`UPX`, `VMProtect`...): the
    /// entry point lies in a section with that tool's name.
    pub packer: Option<&'static str>,
    /// Go code (the module has Go's build information record).
    pub is_go: bool,
    /// The Go module's functions, from its function table, sorted by entry.
    pub go_funcs: Vec<GoFunc>,
    pub warnings: Vec<PackerWarning>,
    iat_index: HashMap<u32, usize>,
}

impl PeFile {
    pub fn parse(bytes: Vec<u8>) -> Result<Self, PeError> {
        let dos_magic = read_u16(&bytes, 0, "DOS header")?;
        if dos_magic != DOS_MAGIC {
            return Err(PeError::InvalidDosMagic(dos_magic));
        }

        let pe_offset = read_u32(&bytes, 0x3C, "e_lfanew")? as usize;
        let sig = slice_at(&bytes, pe_offset, 4, "PE signature")?;
        if sig != PE_SIGNATURE {
            return Err(PeError::InvalidPeSignature(pe_offset));
        }

        let coff_offset = pe_offset + 4;
        let machine = read_u16(&bytes, coff_offset, "COFF machine")?;
        let architecture = match machine {
            MACHINE_AMD64 => Architecture::X64,
            MACHINE_ARM64 => Architecture::Arm64,
            MACHINE_I386 => Architecture::X86,
            other => return Err(PeError::UnsupportedMachine(other)),
        };

        let num_sections = read_u16(&bytes, coff_offset + 2, "NumberOfSections")? as usize;
        let opt_header_size = read_u16(&bytes, coff_offset + 16, "SizeOfOptionalHeader")? as usize;
        let characteristics = read_u16(&bytes, coff_offset + 18, "Characteristics")?;
        let relocs_stripped = (characteristics & 0x0001) != 0;
        let is_dll = (characteristics & 0x2000) != 0;

        let opt_offset = coff_offset + 20;
        let opt_magic = read_u16(&bytes, opt_offset, "OptionalHeader.Magic")?;
        let is_pe32_plus = match opt_magic {
            PE32_MAGIC => false,
            PE32_PLUS_MAGIC => true,
            other => return Err(PeError::UnsupportedOptionalHeader(other)),
        };

        let entry_point_rva = read_u32(&bytes, opt_offset + 16, "AddressOfEntryPoint")?;
        let image_base = if is_pe32_plus {
            read_u64(&bytes, opt_offset + 24, "ImageBase")?
        } else {
            u64::from(read_u32(&bytes, opt_offset + 28, "ImageBase")?)
        };
        let size_of_image = read_u32(&bytes, opt_offset + 56, "SizeOfImage")?;
        let size_of_headers = read_u32(&bytes, opt_offset + 60, "SizeOfHeaders")?;
        let subsystem_raw = read_u16(&bytes, opt_offset + 68, "Subsystem")?;
        let subsystem = match subsystem_raw {
            2 => Subsystem::WindowsGui,
            3 => Subsystem::Console,
            other => Subsystem::Other(other),
        };
        let stack_reserve = if is_pe32_plus {
            read_u64(&bytes, opt_offset + 72, "SizeOfStackReserve")?
        } else {
            u64::from(read_u32(&bytes, opt_offset + 72, "SizeOfStackReserve")?)
        };

        let (num_rva_offset, dd_start) = if is_pe32_plus {
            (opt_offset + 108, opt_offset + 112)
        } else {
            (opt_offset + 92, opt_offset + 96)
        };
        let num_data_dirs =
            (read_u32(&bytes, num_rva_offset, "NumberOfRvaAndSizes")? as usize).min(16);
        let mut data_dirs = Vec::with_capacity(num_data_dirs);
        for i in 0..num_data_dirs {
            let base = dd_start + i * 8;
            if base + 8 > opt_offset + opt_header_size {
                break;
            }
            data_dirs.push(DataDirectory {
                rva: read_u32(&bytes, base, "DataDirectory.VirtualAddress")?,
                size: read_u32(&bytes, base + 4, "DataDirectory.Size")?,
            });
        }

        let sections_offset = opt_offset + opt_header_size;
        let mut sections = Vec::with_capacity(num_sections);
        for i in 0..num_sections {
            let off = sections_offset + i * 40;
            let name_bytes = slice_at(&bytes, off, 8, "Section.Name")?;
            let name = String::from_utf8_lossy(name_bytes)
                .trim_end_matches('\0')
                .to_string();
            let virtual_size = read_u32(&bytes, off + 8, "Section.VirtualSize")?;
            let virtual_address = read_u32(&bytes, off + 12, "Section.VirtualAddress")?;
            let raw_size = read_u32(&bytes, off + 16, "Section.SizeOfRawData")?;
            let raw_offset = read_u32(&bytes, off + 20, "Section.PointerToRawData")?;
            let scn_chars = read_u32(&bytes, off + 36, "Section.Characteristics")?;

            let entropy = if raw_size > 0 {
                let start = raw_offset as usize;
                let end = start.saturating_add(raw_size as usize).min(bytes.len());
                if start < end {
                    shannon_entropy(&bytes[start..end])
                } else {
                    0.0
                }
            } else {
                0.0
            };

            sections.push(Section {
                name,
                virtual_address,
                virtual_size,
                raw_offset,
                raw_size,
                characteristics: scn_chars,
                executable: (scn_chars & IMAGE_SCN_MEM_EXECUTE) != 0,
                readable: (scn_chars & IMAGE_SCN_MEM_READ) != 0,
                writable: (scn_chars & IMAGE_SCN_MEM_WRITE) != 0,
                entropy,
            });
        }

        let dir = |idx: usize| -> Option<DataDirectory> {
            data_dirs
                .get(idx)
                .copied()
                .filter(|d| d.rva != 0 && d.size != 0)
        };

        let has_tls = dir(9).is_some();
        let has_delay_imports = dir(13).is_some();
        let is_dotnet = dir(14).is_some();
        let mut imports = parse_imports(&bytes, &sections, dir(1), is_pe32_plus)?;
        imports.extend(parse_delay_imports(
            &bytes,
            &sections,
            dir(13),
            is_pe32_plus,
            image_base,
        )?);
        let tls = parse_tls(
            &bytes,
            &sections,
            dir(9),
            is_pe32_plus,
            image_base,
            size_of_image,
        )?;
        let exports = parse_exports(&bytes, &sections, dir(0))?;
        let relocations = parse_relocations(&bytes, &sections, dir(5))?;
        let runtime_functions = parse_pdata(&bytes, &sections, dir(3), architecture)?;

        let mut warnings = Vec::new();
        let mut packer = None;
        let is_go = has_go_buildinfo(&bytes, &sections);
        let go_funcs = if is_go {
            go::parse_pclntab(&bytes, &sections, image_base)
        } else {
            Vec::new()
        };
        if is_go && go_funcs.is_empty() {
            warnings.push(PackerWarning {
                kind: "go_no_function_table".to_string(),
                detail: "no Go function table (runtime.pclntab) was found, which Go 1.18 and later write: the translator needs it to know where the Go runtime continues, so this program can't be translated"
                    .to_string(),
            });
        }
        if is_go {
            warnings.push(PackerWarning {
                kind: "go_runtime".to_string(),
                detail: "Go program: its scheduler resumes goroutines at saved addresses in the middle of functions, so it is translated to continue at any return address, and runs with asynchronous preemption off (GODEBUG=asyncpreemptoff=1); x64 only"
                    .to_string(),
            });
        }
        if is_dotnet {
            warnings.push(PackerWarning {
                kind: "dotnet_clr".to_string(),
                detail: "PE contains a .NET CLR header (managed IL assembly, deferred beyond v1)"
                    .to_string(),
            });
        }
        if relocs_stripped {
            warnings.push(PackerWarning {
                kind: "relocs_stripped".to_string(),
                detail: "PE has IMAGE_FILE_RELOCS_STRIPPED set, so it only runs at its preferred base address"
                    .to_string(),
            });
        }
        for section in &sections {
            let lower = section.name.to_ascii_lowercase();
            if let Some(&(_, tool)) = KNOWN_PACKER_SECTIONS.iter().find(|(s, _)| *s == lower) {
                // A packer's stub is the entry point. A section that only has the name (a
                // program's own `.adata`, say) is no proof, so it stays a warning.
                let span = section.virtual_size.max(section.raw_size);
                let entry_here = entry_point_rva >= section.virtual_address
                    && entry_point_rva - section.virtual_address < span;
                let detail = if entry_here {
                    packer.get_or_insert(tool);
                    format!(
                        "section '{}' holds the entry point and has the name {tool} gives its unpacking stub",
                        section.name
                    )
                } else {
                    format!(
                        "section '{}' has a name {tool} uses, but the entry point is elsewhere, so the file is treated as unpacked",
                        section.name
                    )
                };
                warnings.push(PackerWarning {
                    kind: "known_packer_section".to_string(),
                    detail,
                });
            }
            if section.executable && section.entropy > 7.2 && section.raw_size >= 4096 {
                warnings.push(PackerWarning {
                    kind: "high_entropy_code".to_string(),
                    detail: format!(
                        "executable section '{}' has high Shannon entropy ({:.2}), which suggests packing or encryption",
                        section.name, section.entropy
                    ),
                });
            }
            if section.executable && section.writable {
                warnings.push(PackerWarning {
                    kind: "rwx_section".to_string(),
                    detail: format!(
                        "section '{}' is both writable and executable (possible self-modifying code or packer)",
                        section.name
                    ),
                });
            }
        }

        let mut iat_index = HashMap::with_capacity(imports.len());
        for (idx, imp) in imports.iter().enumerate() {
            iat_index.insert(imp.iat_rva, idx);
        }

        Ok(Self {
            raw: bytes,
            architecture,
            is_dll,
            relocs_stripped,
            has_tls,
            has_delay_imports,
            tls,
            subsystem,
            image_base,
            entry_point_rva,
            size_of_image,
            size_of_headers,
            stack_reserve,
            sections,
            imports,
            exports,
            relocations,
            runtime_functions,
            is_dotnet,
            packer,
            is_go,
            go_funcs,
            warnings,
            iat_index,
        })
    }

    pub fn rva_to_offset(&self, rva: u32) -> Option<usize> {
        rva_to_offset_in(&self.sections, rva)
    }

    pub fn section_containing_rva(&self, rva: u32) -> Option<&Section> {
        self.sections.iter().find(|s| {
            let span = s.virtual_size.max(s.raw_size);
            rva >= s.virtual_address && rva < s.virtual_address.saturating_add(span)
        })
    }

    pub fn read_bytes_at_rva(&self, rva: u32, len: usize) -> Option<&[u8]> {
        let off = self.rva_to_offset(rva)?;
        self.raw.get(off..off.checked_add(len)?)
    }

    /// TLS callbacks listed in the file. They run before the entry point, so the lifters treat
    /// them as function entry points.
    pub fn tls_callback_rvas(&self) -> &[u32] {
        self.tls.as_ref().map_or(&[], |t| &t.callback_rvas)
    }

    pub fn import_by_iat_rva(&self, rva: u32) -> Option<&ImportEntry> {
        self.iat_index.get(&rva).map(|&idx| &self.imports[idx])
    }

    /// Materializes the loaded PE image into a flat vector of `size_of_image` bytes,
    /// placing headers and every section at its virtual RVA offset.
    pub fn build_virtual_image(&self) -> Result<Vec<u8>, PeError> {
        let img_len = self.size_of_image as usize;
        if img_len == 0 || img_len > 512 * 1024 * 1024 {
            return Err(PeError::InvalidMapping(format!(
                "SizeOfImage out of bounds: {img_len}"
            )));
        }
        let mut image = vec![0u8; img_len];
        let hdr_copy = (self.size_of_headers as usize)
            .min(self.raw.len())
            .min(img_len);
        image[..hdr_copy].copy_from_slice(&self.raw[..hdr_copy]);

        for s in &self.sections {
            if s.raw_size == 0 {
                continue;
            }
            let dst_start = s.virtual_address as usize;
            let src_start = s.raw_offset as usize;
            if dst_start >= img_len || src_start >= self.raw.len() {
                continue;
            }
            let copy_len = (s.raw_size as usize)
                .min(self.raw.len() - src_start)
                .min(img_len - dst_start);
            image[dst_start..dst_start + copy_len]
                .copy_from_slice(&self.raw[src_start..src_start + copy_len]);
        }
        Ok(image)
    }
}

fn rva_to_offset_in(sections: &[Section], rva: u32) -> Option<usize> {
    for s in sections {
        let span = s.virtual_size.max(s.raw_size);
        if rva >= s.virtual_address && rva < s.virtual_address.saturating_add(span) {
            let delta = rva - s.virtual_address;
            if delta < s.raw_size {
                return Some((s.raw_offset + delta) as usize);
            }
            return None;
        }
    }
    None
}

fn parse_imports(
    bytes: &[u8],
    sections: &[Section],
    dir: Option<DataDirectory>,
    is_pe32_plus: bool,
) -> Result<Vec<ImportEntry>, PeError> {
    let Some(dir) = dir else {
        return Ok(Vec::new());
    };
    let Some(mut desc_off) = rva_to_offset_in(sections, dir.rva) else {
        return Err(PeError::InvalidMapping(format!(
            "import directory RVA 0x{:x} does not map into any section",
            dir.rva
        )));
    };
    let desc_end = desc_off.checked_add(dir.size as usize).ok_or_else(|| {
        PeError::InvalidMapping("import directory size overflows offset".to_string())
    })?;
    if desc_end > bytes.len() {
        return Err(PeError::Truncated {
            context: "import directory table",
        });
    }

    let mut out = Vec::new();
    let entry_size = if is_pe32_plus { 8 } else { 4 };
    let ordinal_flag: u64 = if is_pe32_plus { 1u64 << 63 } else { 1u64 << 31 };

    loop {
        if desc_off + 20 > desc_end {
            break;
        }
        let orig_first_thunk = read_u32(bytes, desc_off, "ImportDesc.OriginalFirstThunk")?;
        let name_rva = read_u32(bytes, desc_off + 12, "ImportDesc.Name")?;
        let first_thunk = read_u32(bytes, desc_off + 16, "ImportDesc.FirstThunk")?;
        if orig_first_thunk == 0 && name_rva == 0 && first_thunk == 0 {
            break;
        }

        let dll_name = read_cstr_rva(bytes, sections, name_rva).ok_or_else(|| {
            PeError::InvalidMapping(format!(
                "import descriptor DLL name RVA 0x{name_rva:x} is unmappable"
            ))
        })?;
        let dll_lower = dll_name.to_ascii_lowercase();
        let lookup_rva = if orig_first_thunk != 0 {
            orig_first_thunk
        } else {
            first_thunk
        };

        let Some(mut thunk_off) = rva_to_offset_in(sections, lookup_rva) else {
            return Err(PeError::InvalidMapping(format!(
                "import thunk table RVA 0x{lookup_rva:x} for '{dll_name}' is unmappable"
            )));
        };

        let mut idx: u32 = 0;
        loop {
            if thunk_off + entry_size > bytes.len() {
                return Err(PeError::Truncated {
                    context: "import thunk table",
                });
            }
            let val = if is_pe32_plus {
                read_u64(bytes, thunk_off, "ImportThunk64")?
            } else {
                u64::from(read_u32(bytes, thunk_off, "ImportThunk32")?)
            };
            if val == 0 {
                break;
            }
            let symbol = if (val & ordinal_flag) != 0 {
                ImportSymbol::ByOrdinal((val & 0xFFFF) as u16)
            } else {
                let hint_name_rva = (val & 0x7FFF_FFFF) as u32;
                let sym_name = read_cstr_rva(bytes, sections, hint_name_rva.saturating_add(2))
                    .ok_or_else(|| {
                        PeError::InvalidMapping(format!(
                            "import hint/name RVA 0x{hint_name_rva:x} for '{dll_name}' is unmappable"
                        ))
                    })?;
                ImportSymbol::ByName(sym_name)
            };
            let iat_rva = first_thunk.saturating_add(idx * entry_size as u32);
            out.push(ImportEntry {
                dll_name: dll_name.clone(),
                dll_lower: dll_lower.clone(),
                symbol,
                iat_rva,
                delay_load: false,
            });
            thunk_off += entry_size;
            idx += 1;
        }

        desc_off += 20;
    }

    Ok(out)
}

/// Reads the delay-load import directory (`IMAGE_DELAYLOAD_DESCRIPTOR` array). Each name-table
/// entry becomes an [`ImportEntry`] whose IAT slot is the matching delay IAT slot.
fn parse_delay_imports(
    bytes: &[u8],
    sections: &[Section],
    dir: Option<DataDirectory>,
    is_pe32_plus: bool,
    image_base: u64,
) -> Result<Vec<ImportEntry>, PeError> {
    let Some(dir) = dir else {
        return Ok(Vec::new());
    };
    let Some(mut desc_off) = rva_to_offset_in(sections, dir.rva) else {
        return Err(PeError::InvalidMapping(format!(
            "delay import directory RVA 0x{:x} does not map into any section",
            dir.rva
        )));
    };
    let entry_size = if is_pe32_plus { 8 } else { 4 };
    let ordinal_flag: u64 = if is_pe32_plus { 1u64 << 63 } else { 1u64 << 31 };
    let mut out = Vec::new();

    // The table ends with an all-zero descriptor; the directory size is not always exact.
    for _ in 0..4096 {
        let attributes = read_u32(bytes, desc_off, "DelayImportDesc.Attributes")?;
        let name_field = read_u32(bytes, desc_off + 4, "DelayImportDesc.DllNameRVA")?;
        let iat_field = read_u32(
            bytes,
            desc_off + 12,
            "DelayImportDesc.ImportAddressTableRVA",
        )?;
        let int_field = read_u32(bytes, desc_off + 16, "DelayImportDesc.ImportNameTableRVA")?;
        if name_field == 0 && iat_field == 0 && int_field == 0 {
            break;
        }
        // Attributes bit 0 (dlattrRva) marks RVAs. Without it the fields are VAs (Visual C++ 6).
        let to_rva = |v: u32| -> u32 {
            if attributes & 1 != 0 {
                v
            } else {
                v.wrapping_sub(image_base as u32)
            }
        };
        let name_rva = to_rva(name_field);
        let iat_rva = to_rva(iat_field);
        let int_rva = to_rva(int_field);

        let dll_name = read_cstr_rva(bytes, sections, name_rva).ok_or_else(|| {
            PeError::InvalidMapping(format!(
                "delay import DLL name RVA 0x{name_rva:x} is unmappable"
            ))
        })?;
        let dll_lower = dll_name.to_ascii_lowercase();
        let Some(mut thunk_off) = rva_to_offset_in(sections, int_rva) else {
            return Err(PeError::InvalidMapping(format!(
                "delay import name table RVA 0x{int_rva:x} for '{dll_name}' is unmappable"
            )));
        };

        let mut idx: u32 = 0;
        loop {
            let val = if is_pe32_plus {
                read_u64(bytes, thunk_off, "DelayImportThunk64")?
            } else {
                u64::from(read_u32(bytes, thunk_off, "DelayImportThunk32")?)
            };
            if val == 0 {
                break;
            }
            let symbol = if (val & ordinal_flag) != 0 {
                ImportSymbol::ByOrdinal((val & 0xFFFF) as u16)
            } else {
                let hint_name_rva = to_rva((val & 0x7FFF_FFFF) as u32);
                let sym_name = read_cstr_rva(bytes, sections, hint_name_rva.saturating_add(2))
                    .ok_or_else(|| {
                        PeError::InvalidMapping(format!(
                            "delay import hint/name RVA 0x{hint_name_rva:x} for '{dll_name}' is unmappable"
                        ))
                    })?;
                ImportSymbol::ByName(sym_name)
            };
            out.push(ImportEntry {
                dll_name: dll_name.clone(),
                dll_lower: dll_lower.clone(),
                symbol,
                iat_rva: iat_rva.saturating_add(idx * entry_size as u32),
                delay_load: true,
            });
            thunk_off += entry_size;
            idx += 1;
        }
        desc_off += 32;
    }
    Ok(out)
}

/// Reads `IMAGE_TLS_DIRECTORY32/64`. Its fields are VAs at the preferred base.
fn parse_tls(
    bytes: &[u8],
    sections: &[Section],
    dir: Option<DataDirectory>,
    is_pe32_plus: bool,
    image_base: u64,
    size_of_image: u32,
) -> Result<Option<TlsDirectory>, PeError> {
    let Some(dir) = dir else {
        return Ok(None);
    };
    let Some(off) = rva_to_offset_in(sections, dir.rva) else {
        return Err(PeError::InvalidMapping(format!(
            "TLS directory RVA 0x{:x} does not map into any section",
            dir.rva
        )));
    };
    let ptr = |o: usize, ctx: &'static str| -> Result<u64, PeError> {
        if is_pe32_plus {
            read_u64(bytes, o, ctx)
        } else {
            read_u32(bytes, o, ctx).map(u64::from)
        }
    };
    let w = if is_pe32_plus { 8 } else { 4 };
    let start_va = ptr(off, "TLS.StartAddressOfRawData")?;
    let end_va = ptr(off + w, "TLS.EndAddressOfRawData")?;
    let index_va = ptr(off + 2 * w, "TLS.AddressOfIndex")?;
    let callbacks_va = ptr(off + 3 * w, "TLS.AddressOfCallBacks")?;
    let zero_fill = read_u32(bytes, off + 4 * w, "TLS.SizeOfZeroFill")?;
    let characteristics = read_u32(bytes, off + 4 * w + 4, "TLS.Characteristics")?;

    // A VA with `len` bytes after it inside the image, as an RVA; 0 stays "absent".
    let to_rva = |va: u64, len: u64, what: &str| -> Result<u32, PeError> {
        if va == 0 {
            return Ok(0);
        }
        va.checked_sub(image_base)
            .filter(|rva| rva.saturating_add(len) <= u64::from(size_of_image))
            .map(|rva| rva as u32)
            .ok_or_else(|| {
                PeError::InvalidMapping(format!(
                    "TLS directory {what} 0x{va:x} lies outside the image"
                ))
            })
    };
    let raw_data_size = if start_va == 0 && end_va == 0 {
        0
    } else {
        end_va.checked_sub(start_va).ok_or_else(|| {
            PeError::InvalidMapping("TLS template ends before it starts".to_string())
        })?
    };
    let raw_data_rva = to_rva(start_va, raw_data_size, "template")?;
    let index_rva = to_rva(index_va, 4, "AddressOfIndex")?;
    let callbacks_rva = to_rva(callbacks_va, w as u64, "AddressOfCallBacks")?;

    let mut callback_rvas = Vec::new();
    if callbacks_rva != 0
        && let Some(mut cb_off) = rva_to_offset_in(sections, callbacks_rva)
    {
        // The array may also sit in uninitialized data and be filled in at run time; only the
        // part present in the file is listed here.
        for _ in 0..1024 {
            let Ok(va) = ptr(cb_off, "TLS callback") else {
                break;
            };
            if va == 0 {
                break;
            }
            if let Ok(rva) = to_rva(va, 1, "callback") {
                callback_rvas.push(rva);
            }
            cb_off += w;
        }
    }

    Ok(Some(TlsDirectory {
        raw_data_rva,
        raw_data_size: u32::try_from(raw_data_size).map_err(|_| {
            PeError::InvalidMapping("TLS template is larger than 4 GiB".to_string())
        })?,
        zero_fill,
        index_rva,
        callbacks_rva,
        callback_rvas,
        characteristics,
    }))
}

fn parse_exports(
    bytes: &[u8],
    sections: &[Section],
    dir: Option<DataDirectory>,
) -> Result<Vec<ExportEntry>, PeError> {
    let Some(dir) = dir else {
        return Ok(Vec::new());
    };
    let Some(off) = rva_to_offset_in(sections, dir.rva) else {
        return Ok(Vec::new());
    };
    if off + 40 > bytes.len() {
        return Ok(Vec::new());
    }

    let ordinal_base = read_u32(bytes, off + 16, "Export.Base")?;
    let num_funcs = read_u32(bytes, off + 20, "Export.NumberOfFunctions")? as usize;
    let num_names = read_u32(bytes, off + 24, "Export.NumberOfNames")? as usize;
    let funcs_rva = read_u32(bytes, off + 28, "Export.AddressOfFunctions")?;
    let names_rva = read_u32(bytes, off + 32, "Export.AddressOfNames")?;
    let ords_rva = read_u32(bytes, off + 36, "Export.AddressOfNameOrdinals")?;

    let mut name_by_index: HashMap<usize, String> = HashMap::new();
    if let (Some(names_off), Some(ords_off)) = (
        rva_to_offset_in(sections, names_rva),
        rva_to_offset_in(sections, ords_rva),
    ) {
        for i in 0..num_names {
            if names_off + (i + 1) * 4 > bytes.len() || ords_off + (i + 1) * 2 > bytes.len() {
                break;
            }
            let name_rva = read_u32(bytes, names_off + i * 4, "Export.NameRva")?;
            let func_idx = read_u16(bytes, ords_off + i * 2, "Export.NameOrdinal")? as usize;
            if let Some(name) = read_cstr_rva(bytes, sections, name_rva) {
                name_by_index.insert(func_idx, name);
            }
        }
    }

    let mut exports = Vec::new();
    if let Some(funcs_off) = rva_to_offset_in(sections, funcs_rva) {
        for i in 0..num_funcs {
            if funcs_off + (i + 1) * 4 > bytes.len() {
                break;
            }
            let func_rva = read_u32(bytes, funcs_off + i * 4, "Export.FuncRva")?;
            if func_rva == 0 {
                continue;
            }
            let is_forwarder = func_rva >= dir.rva && func_rva < dir.rva.saturating_add(dir.size);
            let forwarder = if is_forwarder {
                read_cstr_rva(bytes, sections, func_rva)
            } else {
                None
            };
            exports.push(ExportEntry {
                name: name_by_index.remove(&i),
                ordinal: ordinal_base.saturating_add(i as u32),
                rva: func_rva,
                forwarder,
            });
        }
    }
    Ok(exports)
}

fn parse_relocations(
    bytes: &[u8],
    sections: &[Section],
    dir: Option<DataDirectory>,
) -> Result<Vec<Relocation>, PeError> {
    let Some(dir) = dir else {
        return Ok(Vec::new());
    };
    let Some(start_off) = rva_to_offset_in(sections, dir.rva) else {
        return Ok(Vec::new());
    };
    let end_off = start_off.saturating_add(dir.size as usize).min(bytes.len());
    let mut off = start_off;
    let mut relocs = Vec::new();

    while off + 8 <= end_off {
        let page_rva = read_u32(bytes, off, "BaseReloc.VirtualAddress")?;
        let block_size = read_u32(bytes, off + 4, "BaseReloc.SizeOfBlock")? as usize;
        if block_size < 8 || off + block_size > end_off {
            break;
        }
        let count = (block_size - 8) / 2;
        for i in 0..count {
            let entry = read_u16(bytes, off + 8 + i * 2, "BaseReloc.Entry")?;
            let ty = (entry >> 12) as u8;
            let delta = u32::from(entry & 0x0FFF);
            let kind = match ty {
                0 => RelocationKind::Absolute,
                3 => RelocationKind::HighLow,
                10 => RelocationKind::Dir64,
                other => RelocationKind::Other(other),
            };
            if kind != RelocationKind::Absolute {
                relocs.push(Relocation {
                    rva: page_rva.saturating_add(delta),
                    kind,
                });
            }
        }
        off += block_size;
    }

    Ok(relocs)
}

fn parse_pdata(
    bytes: &[u8],
    sections: &[Section],
    dir: Option<DataDirectory>,
    arch: Architecture,
) -> Result<Vec<RuntimeFunction>, PeError> {
    let Some(dir) = dir else {
        return Ok(Vec::new());
    };
    let Some(start_off) = rva_to_offset_in(sections, dir.rva) else {
        return Ok(Vec::new());
    };
    let end_off = start_off.saturating_add(dir.size as usize).min(bytes.len());
    let mut funcs = Vec::new();

    match arch {
        Architecture::X64 => {
            let mut off = start_off;
            while off + 12 <= end_off {
                let begin_rva = read_u32(bytes, off, "RUNTIME_FUNCTION.BeginAddress")?;
                let end_rva = read_u32(bytes, off + 4, "RUNTIME_FUNCTION.EndAddress")?;
                let unwind_rva = read_u32(bytes, off + 8, "RUNTIME_FUNCTION.UnwindInfoAddress")?;
                if begin_rva != 0 && end_rva > begin_rva {
                    funcs.push(RuntimeFunction {
                        begin_rva,
                        end_rva,
                        unwind_rva,
                    });
                }
                off += 12;
            }
        }
        Architecture::Arm64 => {
            // ARM64 .pdata entries are 8 bytes: BeginAddress + UnwindData/packed length.
            let mut off = start_off;
            while off + 8 <= end_off {
                let begin_rva = read_u32(bytes, off, "ARM64_RUNTIME_FUNCTION.BeginAddress")?;
                let unwind = read_u32(bytes, off + 4, "ARM64_RUNTIME_FUNCTION.UnwindData")?;
                if begin_rva != 0 {
                    let flag = unwind & 0x3;
                    let end_rva = if flag != 0 {
                        let func_len_words = (unwind >> 2) & 0x7FF;
                        begin_rva.saturating_add(func_len_words * 4)
                    } else {
                        begin_rva
                    };
                    funcs.push(RuntimeFunction {
                        begin_rva,
                        end_rva,
                        unwind_rva: unwind,
                    });
                }
                off += 8;
            }
        }
        Architecture::X86 => {}
    }

    Ok(funcs)
}

fn read_cstr_rva(bytes: &[u8], sections: &[Section], rva: u32) -> Option<String> {
    let start = rva_to_offset_in(sections, rva)?;
    let tail = bytes.get(start..)?;
    let nul = tail
        .iter()
        .position(|&b| b == 0)
        .unwrap_or(tail.len().min(256));
    Some(String::from_utf8_lossy(&tail[..nul]).into_owned())
}

fn slice_at<'a>(
    bytes: &'a [u8],
    offset: usize,
    len: usize,
    context: &'static str,
) -> Result<&'a [u8], PeError> {
    let end = offset
        .checked_add(len)
        .ok_or(PeError::Truncated { context })?;
    bytes.get(offset..end).ok_or(PeError::Truncated { context })
}

fn read_u16(bytes: &[u8], offset: usize, context: &'static str) -> Result<u16, PeError> {
    let s = slice_at(bytes, offset, 2, context)?;
    Ok(u16::from_le_bytes([s[0], s[1]]))
}

fn read_u32(bytes: &[u8], offset: usize, context: &'static str) -> Result<u32, PeError> {
    let s = slice_at(bytes, offset, 4, context)?;
    Ok(u32::from_le_bytes([s[0], s[1], s[2], s[3]]))
}

fn read_u64(bytes: &[u8], offset: usize, context: &'static str) -> Result<u64, PeError> {
    let s = slice_at(bytes, offset, 8, context)?;
    Ok(u64::from_le_bytes([
        s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7],
    ]))
}

fn shannon_entropy(data: &[u8]) -> f64 {
    if data.is_empty() {
        return 0.0;
    }
    let mut counts = [0u64; 256];
    for &b in data {
        counts[b as usize] += 1;
    }
    let len = data.len() as f64;
    let mut entropy = 0.0;
    for &c in &counts {
        if c > 0 {
            let p = c as f64 / len;
            entropy -= p * p.log2();
        }
    }
    entropy
}

#[cfg(test)]
mod tests {
    use super::*;

    fn synthetic_pe(machine: u16, pe32_plus: bool) -> Vec<u8> {
        let mut buf = vec![0u8; 0x600];
        buf[0..2].copy_from_slice(&DOS_MAGIC.to_le_bytes());
        buf[0x3C..0x40].copy_from_slice(&0x80u32.to_le_bytes());
        buf[0x80..0x84].copy_from_slice(&PE_SIGNATURE);
        // COFF header at 0x84
        buf[0x84..0x86].copy_from_slice(&machine.to_le_bytes());
        buf[0x86..0x88].copy_from_slice(&1u16.to_le_bytes()); // 1 section
        let opt_size: u16 = if pe32_plus { 240 } else { 224 };
        buf[0x94..0x96].copy_from_slice(&opt_size.to_le_bytes());
        // Optional header at 0x98
        let magic = if pe32_plus {
            PE32_PLUS_MAGIC
        } else {
            PE32_MAGIC
        };
        buf[0x98..0x9A].copy_from_slice(&magic.to_le_bytes());
        buf[0x98 + 16..0x98 + 20].copy_from_slice(&0x1000u32.to_le_bytes()); // EntryPoint
        if pe32_plus {
            buf[0x98 + 24..0x98 + 32].copy_from_slice(&0x140000000u64.to_le_bytes());
            buf[0x98 + 108..0x98 + 112].copy_from_slice(&16u32.to_le_bytes());
        } else {
            buf[0x98 + 28..0x98 + 32].copy_from_slice(&0x00400000u32.to_le_bytes());
            buf[0x98 + 92..0x98 + 96].copy_from_slice(&16u32.to_le_bytes());
        }
        buf[0x98 + 56..0x98 + 60].copy_from_slice(&0x3000u32.to_le_bytes()); // SizeOfImage
        buf[0x98 + 60..0x98 + 64].copy_from_slice(&0x200u32.to_le_bytes()); // SizeOfHeaders
        buf[0x98 + 68..0x98 + 70].copy_from_slice(&3u16.to_le_bytes()); // Console

        let sec_off = 0x98 + opt_size as usize;
        buf[sec_off..sec_off + 5].copy_from_slice(b".text");
        buf[sec_off + 8..sec_off + 12].copy_from_slice(&0x200u32.to_le_bytes());
        buf[sec_off + 12..sec_off + 16].copy_from_slice(&0x1000u32.to_le_bytes());
        buf[sec_off + 16..sec_off + 20].copy_from_slice(&0x200u32.to_le_bytes());
        buf[sec_off + 20..sec_off + 24].copy_from_slice(&0x400u32.to_le_bytes());
        buf[sec_off + 36..sec_off + 40]
            .copy_from_slice(&(IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ).to_le_bytes());
        buf[0x400] = 0xC3; // ret
        buf
    }

    #[test]
    fn parses_x64_arm64_and_x86_headers() {
        let pe64 = PeFile::parse(synthetic_pe(MACHINE_AMD64, true)).unwrap();
        assert_eq!(pe64.architecture, Architecture::X64);
        assert_eq!(pe64.entry_point_rva, 0x1000);
        assert_eq!(pe64.read_bytes_at_rva(0x1000, 1), Some(&[0xC3][..]));

        let pe_arm = PeFile::parse(synthetic_pe(MACHINE_ARM64, true)).unwrap();
        assert_eq!(pe_arm.architecture, Architecture::Arm64);

        let pe32 = PeFile::parse(synthetic_pe(MACHINE_I386, false)).unwrap();
        assert_eq!(pe32.architecture, Architecture::X86);
        assert_eq!(pe32.image_base, 0x0040_0000);
    }

    #[test]
    fn rejects_invalid_dos_magic() {
        let err = PeFile::parse(vec![0x00, 0x00, 0x00, 0x00]).unwrap_err();
        assert!(matches!(err, PeError::InvalidDosMagic(0)));
    }
}
