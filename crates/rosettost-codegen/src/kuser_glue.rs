//! KUSER_SHARED_DATA, the read-only page Windows maps at 0x7FFE0000 in every process.
//!
//! Inlined system code reads it directly instead of calling an API: MSVC's ARM64 atomics check
//! `ProcessorFeatures[PF_ARM_V81_ATOMIC_INSTRUCTIONS_AVAILABLE]`, GetTickCount-style code reads
//! `TickCountQuad`, version checks read `NtMajorVersion`. On macOS that address is inside the
//! main binary's 4 GB `__PAGEZERO`, and a smaller `-pagezero_size` is refused for arm64
//! executables, so the page cannot sit at its Windows address. Guest registers keep the Windows
//! address, so code that compares it or computes with it behaves as on Windows, and the load
//! helpers (`rd8`..`rd64` in `CPU_AND_HELPERS_H`) send a load inside the page to
//! `rt_kuser_read` here.
//!
//! Fields that also have an API (version, processor features, system time, QPC frequency,
//! processor count, physical memory, the Windows directory) hold what that API reports. The
//! clocks are computed when they are read, from the clocks the APIs use, so no thread writes
//! the page and GetTickCount always agrees with `TickCountQuad`.

pub const GLUE_KUSER_C: &str = r#"
#ifdef __APPLE__
#include <sys/sysctl.h>
#endif

/* Windows 10 22H2 (10.0.19045), a workstation: what GetVersionEx, RtlGetVersion and the page
   report. */
#define RT_WIN_MAJOR 10u
#define RT_WIN_MINOR 0u
#define RT_WIN_BUILD 19045u
/* The Windows directory, as GetWindowsDirectory and KUSER_SHARED_DATA.NtSystemRoot report it. */
#define RT_WIN_DIR "C:\\usr"

/* IsProcessorFeaturePresent, for the API and for KUSER_SHARED_DATA.ProcessorFeatures. */
uint64_t rt_processor_feature(uint32_t pf) {
#ifdef RT_ARCH_ARM64
    return rt_a64_processor_feature(pf);
#else
    /* PF_XMMI (SSE), PF_XMMI64 (SSE2), PF_NX_ENABLED, PF_XSAVE_ENABLED. */
    return (pf == 6 || pf == 10 || pf == 12 || pf == 17) ? 1ULL : 0ULL;
#endif
}

/* The fixed fields. The clock fields in it stay zero: rt_kuser_read computes them. */
static uint8_t g_kuser[0x1000];
static pthread_once_t g_kuser_once = PTHREAD_ONCE_INIT;

/* Timer tick: 15.625 ms (156250 units of 100 ns), the Windows default. TickCountMultiplier is
   milliseconds per tick in 8.24 fixed point, so GetTickCount is
   (TickCountQuad * TickCountMultiplier) >> 24. */
#define RT_KUSER_TICK_100NS 156250ULL
#define RT_KUSER_TICK_MULT ((uint32_t)((RT_KUSER_TICK_100NS << 24) / 10000ULL))

static uint64_t rt_kuser_ticks(void) { return rt_monotonic_ns() / 100ULL / RT_KUSER_TICK_100NS; }

/* GetTickCount and GetTickCount64, computed from the tick count the way kernelbase does, so a
   guest that mixes the API with TickCountQuad never sees time go backwards. */
uint64_t rt_tick_count_ms(void) {
    return (uint64_t)(((unsigned __int128)rt_kuser_ticks() * RT_KUSER_TICK_MULT) >> 24);
}

static uint64_t rt_kuser_interrupt_time(void) { return rt_monotonic_ns() / 100ULL; }
static uint64_t rt_kuser_system_time(void) {
    uint64_t ft = 0;
    rt_win_get_system_time_as_ft(&ft);
    return ft;
}
/* UTC minus local time, in 100 ns units, as GetTimeZoneInformation's Bias in minutes. */
static uint64_t rt_kuser_zone_bias(void) {
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    return (uint64_t)(-(int64_t)tm.tm_gmtoff * 10000000LL);
}

static void rt_kuser_put16(uint32_t off, uint16_t v) { memcpy(g_kuser + off, &v, 2); }
static void rt_kuser_put32(uint32_t off, uint32_t v) { memcpy(g_kuser + off, &v, 4); }
static void rt_kuser_put64(uint32_t off, uint64_t v) { memcpy(g_kuser + off, &v, 8); }

static void rt_kuser_init(void) {
    uint32_t ncpu = (uint32_t)sysconf(_SC_NPROCESSORS_ONLN);
    if (!ncpu) ncpu = 1;
    uint64_t mem = 0;
#ifdef __APPLE__
    size_t mlen = sizeof(mem);
    sysctlbyname("hw.memsize", &mem, &mlen, NULL, 0);
#else
    mem = (uint64_t)sysconf(_SC_PHYS_PAGES) * (uint64_t)sysconf(_SC_PAGESIZE);
#endif

    rt_kuser_put32(0x004, RT_KUSER_TICK_MULT);  /* TickCountMultiplier */
#ifdef RT_ARCH_ARM64
    rt_kuser_put16(0x02C, 0xAA64u);             /* ImageNumberLow/High: IMAGE_FILE_MACHINE_ARM64 */
    rt_kuser_put16(0x02E, 0xAA64u);
    rt_kuser_put16(0x26A, 12u);                 /* NativeProcessorArchitecture: ARM64 */
    rt_kuser_put32(0x2F8, 0xD65F03C0u);         /* TestRetInstruction: RET */
#else
    rt_kuser_put16(0x02C, 0x8664u);             /* IMAGE_FILE_MACHINE_AMD64 */
    rt_kuser_put16(0x02E, 0x8664u);
    rt_kuser_put16(0x26A, 9u);                  /* PROCESSOR_ARCHITECTURE_AMD64 */
    g_kuser[0x2F8] = 0xC3;                      /* RET */
#endif
    const char *root = RT_WIN_DIR;              /* NtSystemRoot, UTF-16 */
    for (uint32_t i = 0; root[i] && i < 259; i++) rt_kuser_put16(0x030 + 2 * i, (uint8_t)root[i]);
    rt_kuser_put32(0x244, 0);                   /* LargePageMinimum: no large pages, as the API */
    rt_kuser_put32(0x260, RT_WIN_BUILD);        /* NtBuildNumber */
    rt_kuser_put32(0x264, 1u);                  /* NtProductType: NtProductWinNt (workstation) */
    g_kuser[0x268] = 1;                         /* ProductTypeIsValid */
    rt_kuser_put32(0x26C, RT_WIN_MAJOR);        /* NtMajorVersion */
    rt_kuser_put32(0x270, RT_WIN_MINOR);        /* NtMinorVersion */
    for (uint32_t pf = 0; pf < 64; pf++) g_kuser[0x274 + pf] = rt_processor_feature(pf) ? 1 : 0;
    rt_kuser_put32(0x2D0, 0x100u);              /* SuiteMask: VER_SUITE_SINGLEUSERTS */
    g_kuser[0x2D4] = 0;                         /* KdDebuggerEnabled */
    rt_kuser_put32(0x2E8, (uint32_t)(mem / 4096ULL)); /* NumberOfPhysicalPages (4 KB pages) */
    g_kuser[0x2EC] = 0;                         /* SafeBootMode */
    rt_kuser_put64(0x300, 1000000000ULL);       /* QpcFrequency, as QueryPerformanceFrequency */
#ifdef __APPLE__
    rt_kuser_put32(0x330, arc4random());        /* Cookie */
#else
    rt_kuser_put32(0x330, (uint32_t)(rt_monotonic_ns() * 2654435761u) ^ (uint32_t)getpid());
#endif
    rt_kuser_put16(0x36A, (uint16_t)ncpu);      /* UnparkedProcessorCount */
    rt_kuser_put32(0x3C0, ncpu);                /* ActiveProcessorCount */
    g_kuser[0x3C4] = 1;                         /* ActiveGroupCount */
    g_kuser[0x3C6] = 0;                         /* QpcBypassEnabled: QPC goes through the API */
}

/* Copies the bytes of a field (`len` bytes of `src`, at page offset `at`) that fall inside a
   read of `size` bytes at offset `off` into that read's bytes `dst`. */
static void rt_kuser_overlay(uint8_t *dst, uint32_t off, uint32_t size, uint32_t at, const void *src, uint32_t len) {
    uint32_t lo = off > at ? off : at;
    uint32_t hi = off + size < at + len ? off + size : at + len;
    if (lo < hi) memcpy(dst + (lo - off), (const uint8_t *)src + (lo - at), hi - lo);
}

/* A KSYSTEM_TIME { LowPart, High1Time, High2Time } at `at`, read now. Each load sees one value
   and the clocks only move forward, so a reader that takes High1Time, LowPart, High2Time and
   retries while the high halves differ never accepts a torn time. */
static void rt_kuser_time(uint8_t *dst, uint32_t off, uint32_t size, uint32_t at, uint64_t (*now)(void)) {
    if (off >= at + 12 || at >= off + size) return;
    uint64_t v = now();
    uint32_t t[3] = { (uint32_t)v, (uint32_t)(v >> 32), (uint32_t)(v >> 32) };
    rt_kuser_overlay(dst, off, size, at, t, 12);
}

/* A guest load of `size` bytes at `a`, which is inside the page: the fixed fields from the copy,
   the clocks as they are now. */
__attribute__((cold, noinline)) uint64_t rt_kuser_read(uint64_t a, uint32_t size) {
    uint32_t off = (uint32_t)(a - RT_KUSER_VA);
    if (off + size > 0x1000) rt_trap("KUSER_SHARED_DATA: read past the end of the page");
    pthread_once(&g_kuser_once, rt_kuser_init);
    uint8_t v[8] = { 0 };
    memcpy(v, g_kuser + off, size);
    if (off < 4) {
        uint32_t ticks = (uint32_t)rt_kuser_ticks();
        rt_kuser_overlay(v, off, size, 0x000, &ticks, 4);        /* TickCountLowDeprecated */
    }
    rt_kuser_time(v, off, size, 0x008, rt_kuser_interrupt_time); /* InterruptTime */
    rt_kuser_time(v, off, size, 0x014, rt_kuser_system_time);    /* SystemTime */
    rt_kuser_time(v, off, size, 0x020, rt_kuser_zone_bias);      /* TimeZoneBias */
    rt_kuser_time(v, off, size, 0x320, rt_kuser_ticks);          /* TickCount (TickCountQuad) */
    if (off < 0x244 && off + size > 0x240) {
        time_t now = time(NULL);
        struct tm tm;
        localtime_r(&now, &tm);
        uint32_t id = tm.tm_isdst > 0 ? 2u : 1u;
        rt_kuser_overlay(v, off, size, 0x240, &id, 4);           /* TimeZoneId */
    }
    uint64_t r;
    memcpy(&r, v, 8);
    return r;
}
"#;
