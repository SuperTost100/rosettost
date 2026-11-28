//! Lifted functions written out as C while they are lifted, so the translator never holds a
//! big program's C in memory: ffmpeg's 105 MB of x64 code becomes gigabytes of C.

use crate::{SCRATCH_COUNTER, SiteScanner, UnsupportedSites, emitted_len, write_function};
use rosettost_ir::LiftedFunction;
use std::fs::{File, OpenOptions};
use std::io::{self, BufWriter, Read, Seek, SeekFrom, Write};
use std::ops::Range;
use std::path::Path;
use std::sync::atomic::Ordering;

/// Whether `f` reads or writes the ARM64 FPSR, which makes the build keep FP exceptions exact.
pub(crate) fn touches_fpsr(f: &LiftedFunction) -> bool {
    f.body_statements
        .iter()
        .any(|s| s.contains("rt_a64_get_fpsr(") || s.contains("rt_a64_set_fpsr("))
}

/// A scratch file in `dir` that only this process can reach. On Unix its name is removed as
/// soon as it is open, so the system frees it when the process ends, even when Ctrl-C ends the
/// conversion.
/// shortcut: elsewhere the file keeps its name and is removed when dropped, so an interrupted
/// conversion leaves it behind; use a delete-on-close file if Rosettost runs on Windows.
struct ScratchFile {
    file: File,
    #[cfg(not(unix))]
    path: std::path::PathBuf,
}

impl ScratchFile {
    fn create_in(dir: &Path) -> io::Result<Self> {
        let seq = SCRATCH_COUNTER.fetch_add(1, Ordering::Relaxed);
        let pid = std::process::id();
        for attempt in 0..1000u32 {
            let path = dir.join(format!(".rosettost-lifted-{pid}-{seq}-{attempt}.c"));
            let mut options = OpenOptions::new();
            options.read(true).write(true).create_new(true);
            #[cfg(unix)]
            {
                use std::os::unix::fs::OpenOptionsExt;
                options.mode(0o600);
            }
            match options.open(&path) {
                Ok(file) => {
                    #[cfg(unix)]
                    {
                        std::fs::remove_file(&path)?;
                        return Ok(ScratchFile { file });
                    }
                    #[cfg(not(unix))]
                    return Ok(ScratchFile { file, path });
                }
                Err(e) if e.kind() == io::ErrorKind::AlreadyExists => continue,
                Err(e) => return Err(e),
            }
        }
        Err(io::Error::new(
            io::ErrorKind::AlreadyExists,
            "failed to create a scratch file for the lifted code",
        ))
    }
}

#[cfg(not(unix))]
impl Drop for ScratchFile {
    fn drop(&mut self) {
        let _ = std::fs::remove_file(&self.path);
    }
}

/// One function in a [`LiftedCode`] file.
pub(crate) struct WrittenFunction {
    pub(crate) rva: u32,
    pub(crate) name: String,
    /// Bytes of C, as [`emitted_len`] counts them.
    pub(crate) len: u64,
    /// The addresses it can be entered at besides its start, in a resumable module.
    pub(crate) resume_points: Vec<(u32, u32)>,
}

/// Takes lifted functions one at a time (a lifter's sink) and appends their C to a scratch
/// file, keeping only their addresses, names and sizes.
pub struct LiftedCodeWriter {
    scratch: ScratchFile,
    out: BufWriter<File>,
    functions: Vec<WrittenFunction>,
    sites: SiteScanner,
    touches_fpsr: bool,
}

impl LiftedCodeWriter {
    /// A writer whose scratch file is in the temporary folder.
    pub fn new() -> io::Result<Self> {
        Self::new_in(&std::env::temp_dir())
    }

    /// A writer whose scratch file is in `dir`. The file grows to the size of the program's
    /// C, so `dir` should be on the filesystem the output goes to.
    pub fn new_in(dir: &Path) -> io::Result<Self> {
        let scratch = ScratchFile::create_in(dir)?;
        let out = BufWriter::with_capacity(1 << 20, scratch.file.try_clone()?);
        Ok(LiftedCodeWriter {
            scratch,
            out,
            functions: Vec::new(),
            sites: SiteScanner::default(),
            touches_fpsr: false,
        })
    }

    pub fn push(&mut self, f: &LiftedFunction) -> io::Result<()> {
        self.sites.add(f);
        self.touches_fpsr |= touches_fpsr(f);
        write_function(&mut self.out, f)?;
        self.functions.push(WrittenFunction {
            rva: f.rva,
            name: f.name.clone(),
            len: emitted_len(f),
            resume_points: f.resume_points.clone(),
        });
        Ok(())
    }

    pub fn finish(mut self) -> io::Result<LiftedCode> {
        self.out.flush()?;
        let mut offsets = Vec::with_capacity(self.functions.len() + 1);
        let mut end = 0u64;
        offsets.push(end);
        for f in &self.functions {
            end += f.len;
            offsets.push(end);
        }
        self.functions.shrink_to_fit();
        drop(self.out);
        Ok(LiftedCode {
            scratch: self.scratch,
            functions: self.functions,
            offsets,
            sites: self.sites.finish(),
            touches_fpsr: self.touches_fpsr,
        })
    }
}

/// The C of every lifted function of a module, in lift order, in a scratch file that goes away
/// with this. Codegen reads it back unit by unit in place of `TranslatedModule::functions`.
pub struct LiftedCode {
    scratch: ScratchFile,
    pub(crate) functions: Vec<WrittenFunction>,
    /// Start of each function's C in the file, and the file's length last.
    offsets: Vec<u64>,
    sites: UnsupportedSites,
    pub(crate) touches_fpsr: bool,
}

impl LiftedCode {
    /// Number of lifted functions.
    pub fn len(&self) -> usize {
        self.functions.len()
    }

    pub fn is_empty(&self) -> bool {
        self.functions.is_empty()
    }

    /// The unsupported instruction sites in the lifted code, as
    /// [`crate::scan_unsupported_sites`] counts them.
    pub fn unsupported_sites(&self) -> &UnsupportedSites {
        &self.sites
    }

    /// Copies the C of the functions in `range` to `out`. The file has one position, so
    /// copies don't run at the same time (`&mut self` is not needed only because `File` reads
    /// through a shared reference).
    pub(crate) fn copy_to(&self, range: Range<usize>, out: &mut dyn Write) -> io::Result<()> {
        let start = self.offsets[range.start];
        let len = self.offsets[range.end] - start;
        let mut file = &self.scratch.file;
        file.seek(SeekFrom::Start(start))?;
        let copied = io::copy(&mut file.take(len), out)?;
        if copied != len {
            return Err(io::Error::new(
                io::ErrorKind::UnexpectedEof,
                "the lifted code file is shorter than what was written to it",
            ));
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn names_in(dir: &Path) -> Vec<String> {
        std::fs::read_dir(dir)
            .unwrap()
            .map(|e| e.unwrap().file_name().to_string_lossy().into_owned())
            .collect()
    }

    /// The scratch file has no name in its folder while the program is lifted, so a conversion
    /// stopped with Ctrl-C (which runs no destructors) leaves nothing behind.
    #[cfg(unix)]
    #[test]
    fn the_scratch_file_has_no_name_while_lifting() {
        let dir = crate::make_scratch_dir().unwrap();
        let f = LiftedFunction {
            rva: 0x1000,
            name: "fn_1000".to_string(),
            body_statements: vec!["return;".to_string()],
            label_rvas: Vec::new(),
            resume_points: Vec::new(),
            resumable: false,
        };
        let mut writer = LiftedCodeWriter::new_in(&dir).unwrap();
        writer.push(&f).unwrap();
        assert_eq!(names_in(&dir), Vec::<String>::new());
        let code = writer.finish().unwrap();
        assert_eq!(names_in(&dir), Vec::<String>::new());
        assert!(!code.touches_fpsr);
        let mut c = Vec::new();
        code.copy_to(0..1, &mut c).unwrap();
        assert_eq!(
            c,
            b"void fn_1000(CpuState *c) {\n    (void)c;\n    return;\n}\n\n"
        );
        drop(code);
        std::fs::remove_dir(&dir).unwrap();
    }
}
