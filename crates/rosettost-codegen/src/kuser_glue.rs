//! KUSER_SHARED_DATA, the read-only page Windows maps at 0x7FFE0000 in every process.
//!
//! Inlined system code reads it directly instead of calling an API: MSVC's ARM64 atomics check
//! `ProcessorFeatures[PF_ARM_V81_ATOMIC_INSTRUCTIONS_AVAILABLE]`, GetTickCount-style code reads
//! `TickCountQuad`, version checks read `NtMajorVersion`. On macOS that address is inside the
//! main binary's 4 GB `__PAGEZERO`, and a smaller `-pagezero_size` is refused for arm64
//! executables, so the page cannot sit at its Windows address. The runtime keeps a copy
//! elsewhere and the lifters send guest code there: an instruction that builds the constant
//! 0x7FFE0000, or an absolute memory operand inside the page, gets `rt_kuser_base()` instead
//! (see `rt_kuser_map` in `CPU_AND_HELPERS_H` and the lifters).
//!
//! The page is filled the first time guest code asks for it. Fields that also have an API
//! (version, processor features, tick count, system time, QPC frequency, processor count,
//! physical memory, the Windows directory) hold what that API reports. A helper thread then
//! keeps the clocks current, every 15.625 ms like the Windows timer tick.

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

static uint8_t *g_kuser;
static pthread_once_t g_kuser_once = PTHREAD_ONCE_INIT;

/* Timer tick: 15.625 ms (156250 units of 100 ns), the Windows default. */
#define RT_KUSER_TICK_100NS 156250ULL

static void rt_kuser_put16(uint32_t off, uint16_t v) { memcpy(g_kuser + off, &v, 2); }
static void rt_kuser_put32(uint32_t off, uint32_t v) {
    __atomic_store_n((uint32_t *)(void *)(g_kuser + off), v, __ATOMIC_RELAXED);
}
static void rt_kuser_put64(uint32_t off, uint64_t v) { memcpy(g_kuser + off, &v, 8); }

/* A KSYSTEM_TIME { LowPart, High1Time, High2Time } in the order Windows writes it: High2Time,
   LowPart, High1Time. A reader takes High1Time, LowPart, High2Time and retries when the two
   high halves differ, so it never sees a torn value. */
static void rt_kuser_put_time(uint32_t off, uint64_t v) {
    rt_kuser_put32(off + 8, (uint32_t)(v >> 32));
    __atomic_thread_fence(__ATOMIC_RELEASE);
    rt_kuser_put32(off, (uint32_t)v);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    rt_kuser_put32(off + 4, (uint32_t)(v >> 32));
}

/* The clocks: InterruptTime and TickCount from the clock GetTickCount and QueryPerformanceCounter
   use, SystemTime as GetSystemTimeAsFileTime reports it. With `zone`, also the time zone bias
   and TimeZoneId, which only change at a daylight saving switch. */
static void rt_kuser_update(bool zone) {
    uint64_t interrupt = rt_monotonic_ns() / 100ULL;
    uint64_t ticks = interrupt / RT_KUSER_TICK_100NS;
    uint64_t now_ft = 0;
    rt_win_get_system_time_as_ft(&now_ft);
    rt_kuser_put_time(0x008, interrupt);   /* InterruptTime */
    rt_kuser_put_time(0x014, now_ft);      /* SystemTime */
    rt_kuser_put_time(0x320, ticks);       /* TickCount (TickCountQuad) */
    rt_kuser_put32(0x000, (uint32_t)ticks); /* TickCountLowDeprecated */
    if (zone) {
        time_t now = time(NULL);
        struct tm tm;
        localtime_r(&now, &tm);
        /* UTC minus local time, in 100 ns units, as GetTimeZoneInformation's Bias in minutes. */
        int64_t bias = -(int64_t)tm.tm_gmtoff * 10000000LL;
        rt_kuser_put_time(0x020, (uint64_t)bias);                  /* TimeZoneBias */
        rt_kuser_put32(0x240, tm.tm_isdst > 0 ? 2u : 1u);          /* TimeZoneId */
    }
}

static void *rt_kuser_ticker(void *arg) {
    (void)arg;
    for (uint32_t n = 1;; n++) {
        struct timespec ts = { 0, (long)(RT_KUSER_TICK_100NS * 100ULL) };
        while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {}
        rt_kuser_update(n % 64u == 0); /* the zone about once a second */
    }
    return NULL;
}

static void rt_kuser_init(void) {
    /* 64 KB aligned, so a guest MOVK that sets bits 0-15 of the page address still points
       into the page (MOVZ #0x7FFE, LSL #16 becomes the page base; see the ARM64 lifter). */
    const size_t align = 0x10000;
    uint8_t *raw = (uint8_t *)mmap(NULL, 2 * align, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (raw == MAP_FAILED) rt_trap("KUSER_SHARED_DATA: out of memory");
    g_kuser = (uint8_t *)(((uintptr_t)raw + align - 1) & ~(uintptr_t)(align - 1));

    uint32_t ncpu = (uint32_t)sysconf(_SC_NPROCESSORS_ONLN);
    if (!ncpu) ncpu = 1;
    uint64_t mem = 0;
#ifdef __APPLE__
    size_t mlen = sizeof(mem);
    sysctlbyname("hw.memsize", &mem, &mlen, NULL, 0);
#else
    mem = (uint64_t)sysconf(_SC_PHYS_PAGES) * (uint64_t)sysconf(_SC_PAGESIZE);
#endif

    /* TickCountMultiplier: milliseconds per tick in 8.24 fixed point, so GetTickCount is
       (TickCountQuad * TickCountMultiplier) >> 24. */
    rt_kuser_put32(0x004, (uint32_t)((RT_KUSER_TICK_100NS << 24) / 10000ULL));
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
    rt_kuser_update(true);

    /* The ticker takes no signals, so console handlers and timers stay on the guest's threads. */
    sigset_t all, old;
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &old);
    pthread_t th;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&attr, 64 * 1024);
    if (pthread_create(&th, &attr, rt_kuser_ticker, NULL) != 0) {
        fprintf(stderr, "[rosettost] KUSER_SHARED_DATA clocks will not advance: no ticker thread\n");
    }
    pthread_attr_destroy(&attr);
    pthread_sigmask(SIG_SETMASK, &old, NULL);
}

/* The host address of the guest's KUSER_SHARED_DATA (0x7FFE0000 on Windows). */
uint64_t rt_kuser_base(void) {
    pthread_once(&g_kuser_once, rt_kuser_init);
    return (uint64_t)(uintptr_t)g_kuser;
}
"#;
