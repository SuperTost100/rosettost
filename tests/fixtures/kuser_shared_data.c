/* Reads KUSER_SHARED_DATA (SharedUserData, the read-only page Windows maps at 0x7FFE0000 in
 * every process) directly, the way inlined MSVC code does, and compares each field with what
 * the matching API returns: GetTickCount, GetTickCount64, GetSystemTimeAsFileTime,
 * GetVersionExW, IsProcessorFeaturePresent, GetNativeSystemInfo, GlobalMemoryStatusEx,
 * QueryPerformanceFrequency and GetWindowsDirectoryW.
 *
 * Offsets are the Windows 10/11 layout (ntddk.h / ntexapi.h). The same source builds for x64
 * with MinGW and for ARM64 with clang --target=aarch64-pc-windows-msvc, with no C library and
 * no SDK headers. Each check prints "ok <name>" or "FAIL <name>"; the last line is
 * "kuser_shared_data=ok" when all passed. */

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;
typedef void *HANDLE;

typedef struct {
    u32 size, major, minor, build, platform;
    u16 csd[128];
} OSVERSIONINFOW;

typedef struct {
    u16 arch, reserved;
    u32 page_size;
    void *min_addr, *max_addr;
    u64 active_mask;
    u32 cpus, cpu_type, granularity;
    u16 level, revision;
} SYSTEM_INFO;

typedef struct {
    u32 length, load;
    u64 total_phys, avail_phys, total_page, avail_page, total_virtual, avail_virtual, avail_ext;
} MEMORYSTATUSEX;

__declspec(dllimport) HANDLE __stdcall GetStdHandle(u32);
__declspec(dllimport) int __stdcall WriteFile(HANDLE, const void *, u32, u32 *, void *);
__declspec(dllimport) void __stdcall ExitProcess(u32);
__declspec(dllimport) int __stdcall IsProcessorFeaturePresent(u32);
__declspec(dllimport) u32 __stdcall GetTickCount(void);
__declspec(dllimport) u64 __stdcall GetTickCount64(void);
__declspec(dllimport) void __stdcall Sleep(u32);
__declspec(dllimport) void __stdcall GetSystemTimeAsFileTime(u64 *);
__declspec(dllimport) int __stdcall GetVersionExW(OSVERSIONINFOW *);
__declspec(dllimport) void __stdcall GetNativeSystemInfo(SYSTEM_INFO *);
__declspec(dllimport) int __stdcall GlobalMemoryStatusEx(MEMORYSTATUSEX *);
__declspec(dllimport) int __stdcall QueryPerformanceFrequency(u64 *);
__declspec(dllimport) u32 __stdcall GetWindowsDirectoryW(u16 *, u32);

static HANDLE g_out;
static u32 g_fails;
static u32 slen(const char *s) { u32 n = 0; while (s[n]) n++; return n; }
static void put(const char *s) { u32 w; WriteFile(g_out, s, slen(s), &w, 0); }
static void put_num(u64 v) {
    char b[24];
    int i = 23;
    b[i] = 0;
    do { b[--i] = (char)('0' + v % 10); v /= 10; } while (v);
    put(b + i);
}
static void check(const char *name, int ok, u64 got) {
    put(ok ? "ok " : "FAIL ");
    put(name);
    if (!ok) { put(" got "); put_num(got); }
    put("\n");
    if (!ok) g_fails++;
}

/* SharedUserData, as winnt.h spells it on x64 and ARM64. */
#define KUSER ((const volatile u8 *)0x7FFE0000ULL)
#define KU8(off) (*(const volatile u8 *)(KUSER + (off)))
#define KU16(off) (*(const volatile u16 *)(KUSER + (off)))
#define KU32(off) (*(const volatile u32 *)(KUSER + (off)))
#define KU64(off) (*(const volatile u64 *)(KUSER + (off)))

/* A KSYSTEM_TIME read the way ntdll does it: High1Time, LowPart, High2Time, again until the
 * two high halves agree. */
static u64 ksystem_time(u32 off) {
    for (;;) {
        u32 hi1 = KU32(off + 4), lo = KU32(off), hi2 = KU32(off + 8);
        if (hi1 == hi2) return ((u64)hi1 << 32) | lo;
    }
}

/* GetTickCount as kernelbase computes it from the page: TickCountQuad * TickCountMultiplier >> 24. */
static u64 page_tick_ms(void) {
    u64 ticks = ksystem_time(0x320);
    u64 mult = KU32(0x4);
    return (ticks * mult) >> 24;
}

/* The base address comes in as a run-time pointer, so the compiler cannot fold it into the
 * load: the caller materializes the constant 0x7FFE0000 in a register. */
__attribute__((noinline)) static u32 features_from(const volatile u8 *base, u32 *count) {
    u32 n = 0, mismatches = 0;
    for (u32 i = 0; i < 64; i++) {
        u8 have = base[0x274 + i];
        n += have;
        if ((have != 0) != (IsProcessorFeaturePresent(i) != 0)) mismatches++;
    }
    *count = n;
    return mismatches;
}

/* The ways guest code builds a pointer into the page, written out in assembly so each one is
 * really exercised: an immediate move of the page base, MOVZ+MOVK of an address inside it, the
 * bitmask-immediate ORR form on ARM64, and absolute (disp32 and moffs) operands on x64. */
static u32 asm_forms(void) {
    u32 ok = 0;
    u32 want_major = KU32(0x26C);
#if defined(__aarch64__)
    u64 v;
    __asm__ volatile("movz %0, #0x7ffe, lsl #16\n\tldr %w0, [%0, #0x26c]" : "=&r"(v));
    ok += (u32)v == want_major;
    __asm__ volatile("movz %0, #0x26c\n\tmovk %0, #0x7ffe, lsl #16\n\tldr %w0, [%0]" : "=&r"(v));
    ok += (u32)v == want_major;
    __asm__ volatile("mov %w0, #0x7ffe0000\n\tldr %w0, [%0, #0x26c]" : "=&r"(v));
    ok += (u32)v == want_major;
    __asm__ volatile("orr %0, xzr, #0x7ffe0000\n\tldr %w0, [%0, #0x26c]" : "=&r"(v));
    ok += (u32)v == want_major;
    /* The high half first, then the low half with a 32-bit MOVK. */
    __asm__ volatile("movz %w0, #0x7ffe, lsl #16\n\tmovk %w0, #0x26c\n\tldr %w0, [%0]" : "=&r"(v));
    ok += (u32)v == want_major;
#elif defined(__x86_64__)
    u64 v;
    __asm__ volatile("movl $0x7ffe0000, %k0\n\tmovl 0x26c(%0), %k0" : "=&r"(v));
    ok += (u32)v == want_major;
    __asm__ volatile("movq $0x7ffe0000, %0\n\tmovl 0x26c(%0), %k0" : "=&r"(v));
    ok += (u32)v == want_major;
    __asm__ volatile("movl 0x7ffe026c, %k0" : "=r"(v));
    ok += (u32)v == want_major;
    u32 a;
    __asm__ volatile("movabsl 0x7ffe026c, %0" : "=a"(a));
    ok += a == want_major;
#endif
    return ok;
}

/* The page's address is also a plain number: guest code that moves it into a register and
   compares it, or computes with it, sees the value it would see on Windows. */
static u32 asm_numbers(void) {
    u32 ok = 0;
    u64 v;
#if defined(__aarch64__)
    __asm__ volatile("mov %w0, #0x7ffe0000" : "=r"(v));
    ok += v == 0x7FFE0000ULL;
    __asm__ volatile("movz %w0, #0x7ffe, lsl #16\n\tmovk %w0, #0x26c" : "=r"(v));
    ok += v == 0x7FFE026CULL;
    __asm__ volatile("movz %0, #0x26c\n\tmovk %0, #0x7ffe, lsl #16\n\tadd %w0, %w0, #4" : "=r"(v));
    ok += v == 0x7FFE0270ULL;
#elif defined(__x86_64__)
    __asm__ volatile("movl $0x7ffe0000, %k0" : "=r"(v));
    ok += v == 0x7FFE0000ULL;
    __asm__ volatile("movq $0x7ffe0010, %0\n\taddl $4, %k0" : "=r"(v));
    ok += v == 0x7FFE0014ULL;
    __asm__ volatile("leaq 0x7ffe0020, %0" : "=r"(v));
    ok += v == 0x7FFE0020ULL;
#endif
    return ok;
}

void entry(void) {
    g_out = GetStdHandle((u32)-11);

    /* Tick count: the multiplier of a 15.625 ms timer, and GetTickCount from the page agrees
       with the API to within a few ticks. */
    check("tick_multiplier", KU32(0x4) == 0x0FA00000u, KU32(0x4));
    /* GetTickCount64 and the page are the same clock: a reading of the page between two API
       calls falls between their results. GetTickCount is its low 32 bits, which wrap after
       49.7 days of uptime, so it is compared in 32-bit arithmetic. */
    u64 api0 = GetTickCount64();
    u64 page = page_tick_ms();
    u64 api1 = GetTickCount64();
    u32 api32 = GetTickCount();
    check("tick_count_not_behind", page >= api0, api0 - page);
    check("tick_count_not_ahead", page <= api1, page - api1);
    check("get_tick_count_low_bits", (u32)(api32 - (u32)page) < 500u, api32 - (u32)page);
    /* The deprecated field falls between two reads of TickCount around it, however long the
       process was paused between the reads (32-bit arithmetic, for the wrap). */
    u32 tick_before = (u32)ksystem_time(0x320);
    u32 tick_low = KU32(0x0);
    u32 tick_after = (u32)ksystem_time(0x320);
    check("tick_count_low_deprecated", (u32)(tick_low - tick_before) <= (u32)(tick_after - tick_before), tick_low);
    /* The page keeps moving: after a 200 ms sleep it has advanced by about that much. */
    Sleep(200);
    u64 later = page_tick_ms();
    check("tick_count_advances", later >= page + 100 && later < page + 3000, later - page);

    /* InterruptTime (100 ns since boot) matches GetTickCount64; SystemTime matches
       GetSystemTimeAsFileTime. */
    u64 it = ksystem_time(0x8) / 10000u, t64 = GetTickCount64();
    check("interrupt_time", it + 500 > t64 && it < t64 + 500, it);
    u64 ft = 0;
    GetSystemTimeAsFileTime(&ft);
    u64 st = ksystem_time(0x14);
    check("system_time", st + 10000000u > ft && st < ft + 10000000u, st);

    /* Version: what GetVersionExW says. */
    OSVERSIONINFOW vi;
    for (u32 i = 0; i < sizeof(vi); i++) ((volatile u8 *)&vi)[i] = 0;
    vi.size = sizeof(vi);
    GetVersionExW(&vi);
    check("nt_major_version", KU32(0x26C) == vi.major && vi.major >= 10, KU32(0x26C));
    check("nt_minor_version", KU32(0x270) == vi.minor, KU32(0x270));
    check("nt_build_number", KU32(0x260) == vi.build && vi.build != 0, KU32(0x260));
    check("nt_product_type", KU32(0x264) == 1 && KU8(0x268) == 1, KU32(0x264));
    check("suite_mask", KU32(0x2D0) == 0x100u, KU32(0x2D0));

    /* Processor features: the array agrees with IsProcessorFeaturePresent for every index. */
    u32 count = 0;
    u32 mismatches = features_from(KUSER, &count);
    check("processor_features_match_api", mismatches == 0, mismatches);
    check("processor_features_some_present", count > 0, count);
#if defined(__aarch64__)
    /* PF_ARM_V8, PF_ARM_V8_CRYPTO, PF_ARM_V8_CRC32, PF_ARM_V81_ATOMIC: what MSVC's inlined
       atomics and crypto dispatch read. */
    check("pf_arm_v8", KU8(0x274 + 29) == 1, KU8(0x274 + 29));
    check("pf_arm_v8_crypto", KU8(0x274 + 30) == 1, KU8(0x274 + 30));
    check("pf_arm_v8_crc32", KU8(0x274 + 31) == 1, KU8(0x274 + 31));
    check("pf_arm_v81_atomic", KU8(0x274 + 34) == 1, KU8(0x274 + 34));
    check("pf_xsave_absent", KU8(0x274 + 17) == 0, KU8(0x274 + 17));
#endif
    check("pf_nx", KU8(0x274 + 12) == 1, KU8(0x274 + 12));

    /* Machine: architecture, processors, memory, QPC frequency. */
    SYSTEM_INFO si;
    for (u32 i = 0; i < sizeof(si); i++) ((volatile u8 *)&si)[i] = 0;
    GetNativeSystemInfo(&si);
    check("native_processor_architecture", KU16(0x26A) == si.arch, KU16(0x26A));
    check("active_processor_count", KU32(0x3C0) == si.cpus && si.cpus > 0, KU32(0x3C0));
    check("active_group_count", KU8(0x3C4) == 1, KU8(0x3C4));
    MEMORYSTATUSEX ms;
    for (u32 i = 0; i < sizeof(ms); i++) ((volatile u8 *)&ms)[i] = 0;
    ms.length = sizeof(ms);
    GlobalMemoryStatusEx(&ms);
    check("number_of_physical_pages", KU32(0x2E8) == (u32)(ms.total_phys / 4096u) && KU32(0x2E8) != 0, KU32(0x2E8));
    u64 qpf = 0;
    QueryPerformanceFrequency(&qpf);
    check("qpc_frequency", KU64(0x300) == qpf && qpf != 0, KU64(0x300));

    /* Not under a kernel debugger, not in safe mode. */
    check("kd_debugger_enabled", KU8(0x2D4) == 0, KU8(0x2D4));
    check("safe_boot_mode", KU8(0x2EC) == 0, KU8(0x2EC));

    /* NtSystemRoot is the Windows directory. */
    u16 windir[260];
    u32 len = GetWindowsDirectoryW(windir, 260);
    u32 same = len > 0;
    /* GCC addresses windir here as an offset from the page's address (windir - 0x7FFE0030 plus
       the loop pointer), so that sum must reach windir, not the runtime's copy of the page. */
    for (u32 i = 0; same && i <= len; i++) same = KU16(0x30 + 2 * i) == windir[i];
    check("nt_system_root", same, len);

    u32 forms = asm_forms();
#if defined(__aarch64__)
    check("pointer_forms", forms == 5, forms);
#else
    check("pointer_forms", forms == 4, forms);
#endif
    u32 numbers = asm_numbers();
    check("address_is_a_number", numbers == 3, numbers);

    put(g_fails ? "kuser_shared_data=fail\n" : "kuser_shared_data=ok\n");
    ExitProcess(g_fails ? 1 : 0);
}
