//! Lifted functions written out as C while they are lifted, so the translator never holds a
//! big program's C in memory: ffmpeg's 105 MB of x64 code becomes gigabytes of C.

use crate::{SiteScanner, UnsupportedSites, emitted_len, make_scratch_dir, write_function};
use rosettost_ir::LiftedFunction;
use std::fs::{self, File};
use std::io::{self, BufWriter, Read, Seek, SeekFrom, Write};
use std::ops::Range;
use std::path::PathBuf;

/// Whether `f` reads or writes the ARM64 FPSR, which makes the build keep FP exceptions exact.
pub(crate) fn touches_fpsr(f: &LiftedFunction) -> bool {
    f.body_statements
        .iter()
        .any(|s| s.contains("rt_a64_get_fpsr(") || s.contains("rt_a64_set_fpsr("))
}

/// A private scratch directory, removed with everything in it when dropped.
struct ScratchDir(PathBuf);

impl Drop for ScratchDir {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.0);
    }
}

/// One function in a [`LiftedCode`] file.
pub(crate) struct WrittenFunction {
    pub(crate) rva: u32,
    pub(crate) name: String,
    /// Bytes of C, as [`emitted_len`] counts them.
    pub(crate) len: u64,
}

/// Takes lifted functions one at a time (a lifter's sink) and appends their C to a scratch
/// file, keeping only their addresses, names and sizes.
pub struct LiftedCodeWriter {
    dir: ScratchDir,
    out: BufWriter<File>,
    functions: Vec<WrittenFunction>,
    sites: SiteScanner,
    touches_fpsr: bool,
}

impl LiftedCodeWriter {
    pub fn new() -> io::Result<Self> {
        let dir = ScratchDir(make_scratch_dir()?);
        let out = BufWriter::with_capacity(1 << 20, File::create(dir.0.join("functions.c"))?);
        Ok(LiftedCodeWriter {
            dir,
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
        Ok(LiftedCode {
            path: self.dir.0.join("functions.c"),
            _dir: self.dir,
            functions: self.functions,
            offsets,
            sites: self.sites.finish(),
            touches_fpsr: self.touches_fpsr,
        })
    }
}

/// The C of every lifted function of a module, in lift order, in a scratch file that is
/// removed when this is dropped. Codegen reads it back unit by unit in place of
/// `TranslatedModule::functions`.
pub struct LiftedCode {
    path: PathBuf,
    _dir: ScratchDir,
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

    /// Copies the C of the functions in `range` to `out`.
    pub(crate) fn copy_to(&self, range: Range<usize>, out: &mut dyn Write) -> io::Result<()> {
        let start = self.offsets[range.start];
        let len = self.offsets[range.end] - start;
        let mut file = File::open(&self.path)?;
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

    #[test]
    fn the_scratch_file_goes_away_with_the_code() {
        let f = LiftedFunction {
            rva: 0x1000,
            name: "fn_1000".to_string(),
            body_statements: vec!["return;".to_string()],
            label_rvas: Vec::new(),
        };
        let mut writer = LiftedCodeWriter::new().unwrap();
        writer.push(&f).unwrap();
        let dir = writer.dir.0.clone();
        let code = writer.finish().unwrap();
        assert!(code.path.is_file());
        assert!(!code.touches_fpsr);
        drop(code);
        assert!(!dir.exists());

        // A lift that fails drops the writer unfinished.
        let writer = LiftedCodeWriter::new().unwrap();
        let dir = writer.dir.0.clone();
        drop(writer);
        assert!(!dir.exists());
    }
}
