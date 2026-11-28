//! The clang driver: splits the lifted code into translation units of similar size and
//! compiles all units in parallel, largest first, with as many workers as the cores and the
//! free memory allow.

use crate::CodegenError;
use std::ops::Range;
use std::path::PathBuf;
use std::process::Command;
use std::sync::{Condvar, Mutex};
use std::thread;

const MIB: u64 = 1024 * 1024;

/// Translation units aim for 1/24 of the lifted code, so even small apps fill six cores, but
/// stay between these sizes (bytes of C). Each clang process parses the shared header (up to
/// about 0.2 s for the biggest apps), which bounds the small end; clang memory grows with the
/// unit, which bounds the large end. The split depends only on the input, so the same app
/// always gets the same units, and the same code, on any machine.
const MIN_UNIT_BYTES: u64 = 256 * 1024;
const MAX_UNIT_BYTES: u64 = 2 * MIB;
const UNITS_PER_MODULE: u64 = 24;

/// No clang process should need more memory than this.
const UNIT_MEMORY_CAP: u64 = 1536 * MIB;

/// Memory budget when the free memory can't be read.
const FALLBACK_BUDGET: u64 = 4096 * MIB;

/// One clang invocation: compile `src` to `obj`.
pub(crate) struct Unit {
    pub src: PathBuf,
    pub obj: PathBuf,
    pub opt: &'static str,
    /// Size of the C source in bytes; the scheduling and progress weight.
    pub bytes: u64,
    /// Estimated peak memory of the clang process.
    pub memory: u64,
}

/// Peak clang memory for a unit of `bytes` of C whose largest function is `largest_fn` bytes.
/// Measured with clang 18 at -O1 on the corpus: a 7 MB unit of 300 KB functions peaked at
/// 444 MB, a unit holding one 1.7 MB function at 372 MB, and a 3 MB python312.dll unit
/// (header included) with a 400 KB function at 564 MB. The estimate stays above all three;
/// how much a function needs depends on its control flow as much as on its size.
pub(crate) fn estimate_memory(bytes: u64, largest_fn: u64) -> u64 {
    100 * MIB + bytes * 96 + largest_fn * 512
}

/// Whether a unit of `bytes` of C (shared header included) whose largest function is
/// `largest_fn` bytes stays under [`UNIT_MEMORY_CAP`] when optimized.
pub(crate) fn fits_memory_cap(bytes: u64, largest_fn: u64) -> bool {
    estimate_memory(bytes, largest_fn) <= UNIT_MEMORY_CAP
}

/// Splits functions with the given C sizes into consecutive groups for translation units.
/// Neighbouring functions stay together, as before, so calls between them can still inline.
pub(crate) fn partition(sizes: &[u64]) -> Vec<Range<usize>> {
    let total: u64 = sizes.iter().sum();
    let target = (total / UNITS_PER_MODULE).clamp(MIN_UNIT_BYTES, MAX_UNIT_BYTES);
    let mut groups = Vec::new();
    let mut start = 0;
    let mut acc = 0u64;
    for (i, &size) in sizes.iter().enumerate() {
        if i > start && acc + size > target {
            groups.push(start..i);
            start = i;
            acc = 0;
        }
        acc += size;
    }
    if start < sizes.len() {
        groups.push(start..sizes.len());
    }
    groups
}

/// Progress of the compile step, reported after each finished unit.
#[derive(Debug, Clone, Copy)]
pub struct CompileProgress {
    pub done_units: usize,
    pub total_units: usize,
    pub done_bytes: u64,
    pub total_bytes: u64,
    pub jobs: usize,
}

impl CompileProgress {
    /// Share of the C source compiled so far, in percent. Weighting by size keeps the figure
    /// honest when a few large units take most of the time.
    pub fn percent(&self) -> u32 {
        if self.total_bytes == 0 {
            return 100;
        }
        (self.done_bytes * 100 / self.total_bytes) as u32
    }
}

/// Number of parallel clang workers: `ROSETTOST_JOBS` when set, else every core.
pub(crate) fn worker_count() -> usize {
    if let Some(n) = std::env::var("ROSETTOST_JOBS")
        .ok()
        .and_then(|v| v.parse::<usize>().ok())
        .filter(|&n| n > 0)
    {
        return n;
    }
    thread::available_parallelism()
        .map(|n| n.get())
        .unwrap_or(2)
}

/// Memory the running clang processes may use together: three quarters of what the system
/// reports as available when the build starts, or of the room left under the memory limits
/// of our cgroup when that is smaller.
pub(crate) fn memory_budget() -> u64 {
    available_memory()
        .map(|m| m / 4 * 3)
        .unwrap_or(FALLBACK_BUDGET)
}

fn available_memory() -> Option<u64> {
    if cfg!(target_os = "linux") {
        let meminfo = std::fs::read_to_string("/proc/meminfo").ok()?;
        let available = parse_meminfo_available(&meminfo)?;
        Some(cgroup_headroom().map_or(available, |room| room.min(available)))
    } else if cfg!(target_os = "macos") {
        let out = Command::new("vm_stat").output().ok()?;
        parse_vm_stat_available(&String::from_utf8_lossy(&out.stdout))
    } else {
        None
    }
}

/// Room left under the tightest `memory.max` of our cgroup and its parents (cgroup v2), for
/// builds in a container or a systemd slice with a memory limit. Clang processes that go
/// past that limit get killed even when the machine has memory free.
/// shortcut: cgroup v1 limits are ignored; read `memory.limit_in_bytes` if a v1-only host
/// needs it.
fn cgroup_headroom() -> Option<u64> {
    let cgroup = std::fs::read_to_string("/proc/self/cgroup").ok()?;
    let root = PathBuf::from("/sys/fs/cgroup");
    let mut dir = root.join(cgroup_v2_path(&cgroup)?.trim_start_matches('/'));
    let mut tightest: Option<u64> = None;
    loop {
        let read = |name: &str| std::fs::read_to_string(dir.join(name));
        if let (Ok(max), Ok(current)) = (read("memory.max"), read("memory.current")) {
            let stat = read("memory.stat").unwrap_or_default();
            if let Some(room) = cgroup_room(&max, &current, &stat) {
                tightest = Some(tightest.map_or(room, |t| t.min(room)));
            }
        }
        if dir == root || !dir.pop() {
            break;
        }
    }
    tightest
}

/// The cgroup v2 path from `/proc/self/cgroup` (its `0::` line).
fn cgroup_v2_path(proc_self_cgroup: &str) -> Option<&str> {
    proc_self_cgroup
        .lines()
        .find_map(|l| l.strip_prefix("0::"))
        .map(str::trim)
}

/// Room under one cgroup's `memory.max`, or `None` when it has no limit. Inactive page cache
/// counts as free, because the kernel drops it before it kills anything.
fn cgroup_room(max: &str, current: &str, stat: &str) -> Option<u64> {
    let max: u64 = max.trim().parse().ok()?;
    let current: u64 = current.trim().parse().ok()?;
    let inactive_file: u64 = stat
        .lines()
        .find_map(|l| l.strip_prefix("inactive_file "))
        .and_then(|v| v.trim().parse().ok())
        .unwrap_or(0);
    Some(max.saturating_sub(current.saturating_sub(inactive_file)))
}

/// `MemAvailable` from Linux `/proc/meminfo`, in bytes.
fn parse_meminfo_available(meminfo: &str) -> Option<u64> {
    let line = meminfo.lines().find(|l| l.starts_with("MemAvailable:"))?;
    let kib: u64 = line.split_whitespace().nth(1)?.parse().ok()?;
    Some(kib * 1024)
}

/// Free, inactive and speculative pages from macOS `vm_stat`, in bytes: the memory the kernel
/// can hand out without swapping.
fn parse_vm_stat_available(vm_stat: &str) -> Option<u64> {
    let page_size: u64 = vm_stat
        .lines()
        .next()?
        .split("page size of ")
        .nth(1)?
        .split_whitespace()
        .next()?
        .parse()
        .ok()?;
    let pages = |key: &str| -> Option<u64> {
        let line = vm_stat.lines().find(|l| l.starts_with(key))?;
        line.split(':')
            .nth(1)?
            .trim()
            .trim_end_matches('.')
            .parse()
            .ok()
    };
    let free = pages("Pages free")?;
    let inactive = pages("Pages inactive").unwrap_or(0);
    let speculative = pages("Pages speculative").unwrap_or(0);
    Some((free + inactive + speculative) * page_size)
}

/// Wakes the waiting workers when a worker ends, also when `command` or `progress` panics.
/// Without it they would wait forever and the panic would never surface. After a panic the
/// pool's lock is poisoned, so they panic in turn and the scope passes the panic on.
struct WakeOnExit<'a>(&'a Condvar);

impl Drop for WakeOnExit<'_> {
    fn drop(&mut self) {
        self.0.notify_all();
    }
}

struct Pool {
    next: usize,
    running: usize,
    in_flight_memory: u64,
    done_units: usize,
    done_bytes: u64,
    error: Option<CodegenError>,
}

/// Compiles every unit, largest first. A worker starts the next unit only when the estimated
/// memory of the units already running plus this one fits in `budget` (a unit always starts
/// when nothing else runs, so a unit above the budget still builds, alone). Stops starting
/// units after the first failure and returns it. Calls `progress` after each unit, one call
/// at a time and in order, so it should return quickly.
pub(crate) fn compile_units(
    units: &mut [Unit],
    jobs: usize,
    budget: u64,
    command: &(dyn Fn(&Unit) -> Command + Sync),
    progress: &(dyn Fn(CompileProgress) + Sync),
) -> Result<(), CodegenError> {
    units.sort_by_key(|u| std::cmp::Reverse(u.bytes));
    let units: &[Unit] = units;
    let total_bytes: u64 = units.iter().map(|u| u.bytes).sum();
    let jobs = jobs.clamp(1, units.len().max(1));
    let pool = Mutex::new(Pool {
        next: 0,
        running: 0,
        in_flight_memory: 0,
        done_units: 0,
        done_bytes: 0,
        error: None,
    });
    let wake = Condvar::new();

    thread::scope(|s| {
        for _ in 0..jobs {
            s.spawn(|| {
                let _wake_others = WakeOnExit(&wake);
                loop {
                    let unit = {
                        let mut p = pool.lock().unwrap();
                        loop {
                            if p.error.is_some() || p.next >= units.len() {
                                break None;
                            }
                            let u = &units[p.next];
                            if p.running == 0 || p.in_flight_memory + u.memory <= budget {
                                p.next += 1;
                                p.running += 1;
                                p.in_flight_memory += u.memory;
                                break Some(u);
                            }
                            p = wake.wait(p).unwrap();
                        }
                    };
                    let Some(unit) = unit else {
                        wake.notify_all();
                        break;
                    };
                    let result = match command(unit).output() {
                        Ok(out) if out.status.success() => Ok(()),
                        Ok(out) => Err(CodegenError::CompilerFailed(
                            String::from_utf8_lossy(&out.stderr).into_owned(),
                        )),
                        Err(e) => Err(CodegenError::Io(e)),
                    };
                    {
                        // Report under the lock, so reports arrive in order.
                        let mut p = pool.lock().unwrap();
                        p.running -= 1;
                        p.in_flight_memory -= unit.memory;
                        match result {
                            Ok(()) => {
                                p.done_units += 1;
                                p.done_bytes += unit.bytes;
                            }
                            Err(e) => {
                                p.error.get_or_insert(e);
                            }
                        }
                        progress(CompileProgress {
                            done_units: p.done_units,
                            total_units: units.len(),
                            done_bytes: p.done_bytes,
                            total_bytes,
                            jobs,
                        });
                    }
                    wake.notify_all();
                }
            });
        }
    });
    match pool.into_inner().unwrap().error {
        Some(e) => Err(e),
        None => Ok(()),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::{AtomicU64, AtomicUsize, Ordering};

    #[test]
    fn partition_keeps_order_and_balances_units() {
        // 100 functions of 100 KB: 10 MB of C, so units aim for 10 MB / 24 = 426 KB.
        let sizes = vec![100 * 1024; 100];
        let groups = partition(&sizes);
        assert_eq!(groups.first().unwrap().start, 0);
        assert_eq!(groups.last().unwrap().end, 100);
        for pair in groups.windows(2) {
            assert_eq!(pair[0].end, pair[1].start);
        }
        assert!(groups.iter().all(|g| g.len() == 4), "{groups:?}");
    }

    #[test]
    fn partition_gives_a_huge_function_its_own_unit() {
        let sizes = [10_000, 10_000, 5 * MIB, 10_000];
        assert_eq!(partition(&sizes), vec![0..2, 2..3, 3..4]);
    }

    #[test]
    fn partition_caps_unit_size_and_handles_empty_input() {
        let sizes = vec![MIB / 2; 400];
        assert!(partition(&sizes).iter().all(|g| g.len() <= 4));
        assert!(partition(&[]).is_empty());
        assert_eq!(partition(&[1, 2, 3]), vec![0..3]);
    }

    #[test]
    fn memory_cap_counts_the_whole_unit() {
        // rg's 1.7 MB function in a full unit with python312.dll's 1 MB header still fits.
        assert!(fits_memory_cap(3 * MIB, 1700 * 1024));
        // The function alone fits, but not with 4 MB of header and neighbours around it.
        assert!(fits_memory_cap(2400 * 1024, 2400 * 1024));
        assert!(!fits_memory_cap(6 * MIB, 2400 * 1024));
        assert!(!fits_memory_cap(3 * MIB, 3 * MIB));
    }

    #[test]
    fn reads_available_memory_on_linux_and_macos() {
        let meminfo =
            "MemTotal:       22000000 kB\nMemFree:  1000 kB\nMemAvailable:   17000000 kB\n";
        assert_eq!(parse_meminfo_available(meminfo), Some(17_000_000 * 1024));
        let vm_stat = "Mach Virtual Memory Statistics: (page size of 16384 bytes)\n\
Pages free:                               10000.\n\
Pages active:                            500000.\n\
Pages inactive:                           20000.\n\
Pages speculative:                         3000.\n";
        assert_eq!(parse_vm_stat_available(vm_stat), Some(33_000 * 16384));
        assert_eq!(parse_vm_stat_available("garbage"), None);
    }

    #[test]
    fn reads_cgroup_v2_limits() {
        let proc_self = "1:name=systemd:/x\n0::/user.slice/app.slice/agent.scope\n";
        assert_eq!(
            cgroup_v2_path(proc_self),
            Some("/user.slice/app.slice/agent.scope")
        );
        assert_eq!(cgroup_v2_path("1:memory:/x\n"), None);
        let stat = "anon 900\nfile 300\ninactive_file 200\nactive_file 100\n";
        assert_eq!(cgroup_room("2000\n", "1200\n", stat), Some(1000));
        assert_eq!(cgroup_room("1000", "1500", ""), Some(0));
        assert_eq!(cgroup_room("max\n", "1200", stat), None);
    }

    #[test]
    fn scheduler_passes_a_progress_panic_on_instead_of_hanging() {
        // The budget fits one unit at a time, so the second worker waits while the first
        // one's progress report panics.
        let (tx, rx) = std::sync::mpsc::channel();
        thread::spawn(move || {
            let result = std::panic::catch_unwind(|| {
                let mut units: Vec<Unit> = (1..=3).map(|i| unit(i, 100)).collect();
                let ok = |_: &Unit| Command::new("true");
                let _ = compile_units(&mut units, 2, 100, &ok, &|_| panic!("progress failed"));
            });
            let _ = tx.send(result.is_err());
        });
        let panicked = rx
            .recv_timeout(std::time::Duration::from_secs(30))
            .expect("compile_units hung after a panic");
        assert!(panicked);
    }

    fn unit(bytes: u64, memory: u64) -> Unit {
        Unit {
            src: PathBuf::new(),
            obj: PathBuf::new(),
            opt: "-O1",
            bytes,
            memory,
        }
    }

    #[test]
    fn scheduler_respects_the_memory_budget_and_reports_every_unit() {
        // Each unit sleeps briefly; with a budget of two units no more than two run at once,
        // although four workers are free.
        let mut units: Vec<Unit> = (1..=8).map(|i| unit(i, 100)).collect();
        let running = AtomicUsize::new(0);
        let peak = AtomicUsize::new(0);
        let last_bytes = AtomicU64::new(0);
        let command = |_: &Unit| {
            let now = running.fetch_add(1, Ordering::SeqCst) + 1;
            peak.fetch_max(now, Ordering::SeqCst);
            let mut cmd = Command::new("sh");
            cmd.arg("-c").arg("sleep 0.05");
            cmd
        };
        let progress = |p: CompileProgress| {
            running.fetch_sub(1, Ordering::SeqCst);
            last_bytes.fetch_max(p.done_bytes, Ordering::SeqCst);
        };
        compile_units(&mut units, 4, 200, &command, &progress).unwrap();
        assert!(peak.load(Ordering::SeqCst) <= 2);
        assert_eq!(last_bytes.load(Ordering::SeqCst), 36);
        // Largest first.
        assert_eq!(units[0].bytes, 8);
    }

    #[test]
    fn scheduler_runs_a_unit_above_the_budget_alone_and_reports_failures() {
        let mut units = vec![unit(1, 10_000)];
        let ok = |_: &Unit| Command::new("true");
        compile_units(&mut units, 2, 100, &ok, &|_| {}).unwrap();

        let mut units: Vec<Unit> = (1..=3).map(|i| unit(i, 1)).collect();
        let fail = |_: &Unit| {
            let mut cmd = Command::new("sh");
            cmd.arg("-c").arg("echo broken >&2; exit 1");
            cmd
        };
        match compile_units(&mut units, 2, 100, &fail, &|_| {}) {
            Err(CodegenError::CompilerFailed(msg)) => assert!(msg.contains("broken")),
            other => panic!("expected a compiler failure, got {other:?}"),
        }
    }
}
