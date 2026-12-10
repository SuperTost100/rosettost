//! System information and the rest of kernel32/ntdll: versions (Windows 10 22H2), memory status,
//! computer and folder names, environment, time conversions, FormatMessage, resources and
//! version.dll, INI files, Local/Global memory, atoms and the NtReadFile/NtWriteFile pair.
//! `GLUE_LOCALE_EXT_C` adds code pages, locale data and date/time formatting; `GLUE_CONSOLE_EXT_C`
//! adds console code pages, titles, colors, cursor moves and input records.

pub const GLUE_SYSINFO_C: &str = r##"
#include <sys/utsname.h>
#ifdef __APPLE__
#include <sys/sysctl.h>
#include <mach/mach.h>
#endif

/* RT_WIN_MAJOR, RT_WIN_MINOR, RT_WIN_BUILD and RT_WIN_DIR come from kuser_glue.rs. */

static uint64_t rt_win_get_version_ex(uint8_t *info, bool wide) {
    if (!info) { g_last_error = 87; return 0; }
    uint32_t size = 0; memcpy(&size, info, 4);
    uint32_t base = wide ? 276u : 148u, ex = wide ? 284u : 156u;
    if (size != base && size != ex) { g_last_error = 122; return 0; }
    memset(info + 4, 0, size - 4);
    uint32_t v[4] = { RT_WIN_MAJOR, RT_WIN_MINOR, RT_WIN_BUILD, 2u /* VER_PLATFORM_WIN32_NT */ };
    memcpy(info + 4, v, 16);
    if (size == ex) {
        uint8_t *e = info + base;
        uint16_t suite = 0x100u; /* VER_SUITE_SINGLEUSERTS */
        memcpy(e + 4, &suite, 2);
        e[6] = 1; /* VER_NT_WORKSTATION */
    }
    return 1;
}

/* VerifyVersionInfo, comparing the way Windows does: major, minor and service pack form one
   ordered value when several of them are asked for together. */
static int rt_ver_cmp(uint64_t a, uint64_t b) { return a < b ? -1 : a > b ? 1 : 0; }
static bool rt_ver_cond(int cmp, uint32_t cond) {
    switch (cond) {
    case 1: return cmp == 0;
    case 2: return cmp > 0;
    case 3: return cmp >= 0;
    case 4: return cmp < 0;
    case 5: return cmp <= 0;
    default: return false;
    }
}
/* GetProcessMitigationPolicy(process, policy, buffer, length) for this process: DEP (0) is on
   and permanent, ProcessDynamicCodePolicy (2) has ProhibitDynamicCode (see
   rt_dynamic_code_blocked), and the other policies are off. Every policy is a DWORD of flags
   except DEP's 8 bytes and the options mask (5). */
static uint64_t rt_get_process_mitigation_policy(uint64_t process, uint32_t policy, uint8_t *buf, uint64_t len) {
    if (process != ~0ULL) { g_last_error = 5; return 0; } /* shortcut: this process's pseudo handle only */
    if (policy > 18) { g_last_error = 87; return 0; }
    if (policy == 5) {
        /* ProcessMitigationOptionsMask: the PROCESS_CREATION_MITIGATION_POLICY_* bits that
           Windows 10 22H2 knows, in one or two ULONG64s: DEP, ATL thunks and SEHOP, every
           two-bit field of the first word, and the second word's fields up to CET user shadow
           stacks. rt_win_create_process takes these bits in PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY
           and doesn't apply them. */
        static const uint64_t mask[2] = { 0x3333333333333307ULL, 0x33333330ULL };
        if (!buf || (len != 8u && len != 16u)) { g_last_error = 87; return 0; }
        memcpy(buf, mask, (size_t)len);
        return 1;
    }
    uint64_t need = policy == 0 ? 8u : 4u;
    if (!buf || len != need) { g_last_error = 87; return 0; }
    memset(buf, 0, (size_t)need);
    if (policy == 0) { buf[0] = 1; buf[4] = 1; } /* Enable, Permanent */
    if (policy == 2) buf[0] = 1;                 /* ProhibitDynamicCode */
    return 1;
}

static uint64_t rt_win_verify_version(const uint8_t *info, uint32_t mask, uint64_t cond, bool wide) {
    if (!info || !mask) { g_last_error = 87; return 0; }
    uint32_t base = wide ? 276u : 148u;
    uint32_t maj = 0, min = 0, build = 0, plat = 0;
    memcpy(&maj, info + 4, 4); memcpy(&min, info + 8, 4); memcpy(&build, info + 12, 4); memcpy(&plat, info + 16, 4);
    uint16_t spmaj = 0, spmin = 0, suite = 0; uint8_t ptype = 0;
    memcpy(&spmaj, info + base, 2); memcpy(&spmin, info + base + 2, 2); memcpy(&suite, info + base + 4, 2); ptype = info[base + 6];
    #define RT_COND(i) ((uint32_t)((cond >> ((i) * 3)) & 7u))
    bool ok = true;
    if (mask & 0x80u) ok = ok && rt_ver_cond(rt_ver_cmp(1, ptype), RT_COND(7));
    if (mask & 0x40u) { /* VER_SUITENAME: AND = all, OR = any */
        uint16_t have = 0x100u;
        ok = ok && (RT_COND(6) == 7 ? (have & suite) != 0 : (have & suite) == suite);
    }
    if (mask & 0x8u) ok = ok && rt_ver_cond(rt_ver_cmp(2, plat), RT_COND(3));
    if (mask & 0x4u) ok = ok && rt_ver_cond(rt_ver_cmp(RT_WIN_BUILD, build), RT_COND(2));
    if (mask & 0x33u) {
        /* The first of major, minor, SP major, SP minor that is asked for chooses the condition. */
        uint32_t c = (mask & 2u) ? RT_COND(1) : (mask & 1u) ? RT_COND(0) : (mask & 0x20u) ? RT_COND(5) : RT_COND(4);
        uint64_t have = 0, want = 0;
        if (mask & 2u) { have = RT_WIN_MAJOR; want = maj; }
        if (mask & 1u) { have = have * 0x10000u + RT_WIN_MINOR; want = want * 0x10000u + min; }
        if (mask & 0x20u) { have = have * 0x10000u; want = want * 0x10000u + spmaj; }
        if (mask & 0x10u) { have = have * 0x10000u; want = want * 0x10000u + spmin; }
        ok = ok && rt_ver_cond(rt_ver_cmp(have, want), c);
    }
    #undef RT_COND
    if (!ok) { g_last_error = 1150; return 0; } /* ERROR_OLD_WIN_VERSION */
    return 1;
}

static uint64_t rt_ver_set_condition_mask(uint64_t m, uint32_t type, uint8_t cond) {
    if (!type) return m;
    uint64_t c = cond & 7u;
    int shift = (type & 0x80u) ? 21 : (type & 0x40u) ? 18 : (type & 0x20u) ? 15 : (type & 0x10u) ? 12
              : (type & 0x8u) ? 9 : (type & 0x4u) ? 6 : (type & 0x2u) ? 3 : 0;
    return m | (c << shift);
}

/* --- Memory status --- */
static void rt_mem_totals(uint64_t *total, uint64_t *avail) {
    uint64_t page = (uint64_t)sysconf(_SC_PAGESIZE);
#ifdef __APPLE__
    uint64_t mem = 0; size_t len = sizeof(mem);
    sysctlbyname("hw.memsize", &mem, &len, NULL, 0);
    *total = mem;
    vm_statistics64_data_t vs; mach_msg_type_number_t cnt = HOST_VM_INFO64_COUNT;
    if (host_statistics64(mach_host_self(), HOST_VM_INFO64, (host_info64_t)&vs, &cnt) == KERN_SUCCESS)
        *avail = ((uint64_t)vs.free_count + (uint64_t)vs.inactive_count + (uint64_t)vs.purgeable_count) * page;
    else *avail = mem / 2;
#else
    *total = (uint64_t)sysconf(_SC_PHYS_PAGES) * page;
    *avail = (uint64_t)sysconf(_SC_AVPHYS_PAGES) * page;
    FILE *f = fopen("/proc/meminfo", "r");
    if (f) {
        char line[256]; unsigned long long kb;
        while (fgets(line, sizeof(line), f)) if (sscanf(line, "MemAvailable: %llu kB", &kb) == 1) { *avail = kb * 1024ULL; break; }
        fclose(f);
    }
#endif
    if (*avail > *total) *avail = *total;
}

/* MEMORYSTATUSEX (64 bytes) when ex, MEMORYSTATUS (56 bytes) otherwise. */
/* NtQuerySystemInformation. SystemBasicInformation holds what GetSystemInfo and
   GlobalMemoryStatusEx report.
   shortcut: other classes get STATUS_INVALID_INFO_CLASS (callers treat it as "not available");
   answer a class when an app needs its data. */
static uint32_t rt_nt_query_system_information(uint32_t cls, uint8_t *buf, uint32_t len, uint64_t ret_len) {
    if (cls != 0) return 0xC0000003u; /* STATUS_INVALID_INFO_CLASS */
    if (ret_len) wr32(ret_len, 0x40u);
    if (len != 0x40u) return 0xC0000004u; /* STATUS_INFO_LENGTH_MISMATCH */
    if (!buf) return 0xC0000005u;
    uint8_t si[48];
    rt_win_get_system_info(si);
    uint64_t total = 0, avail = 0;
    rt_mem_totals(&total, &avail);
    uint32_t page, gran, pages;
    memcpy(&page, si + 4, 4);
    memcpy(&gran, si + 40, 4);
    pages = (uint32_t)(total / (page ? page : 4096u));
    uint32_t timer = 156250u, lowest = 1u; /* 15.625 ms in 100 ns units */
    memset(buf, 0, 0x40);
    memcpy(buf + 4, &timer, 4);
    memcpy(buf + 8, &page, 4);
    memcpy(buf + 0xC, &pages, 4);
    memcpy(buf + 0x10, &lowest, 4);
    memcpy(buf + 0x14, &pages, 4);
    memcpy(buf + 0x18, &gran, 4);
    memcpy(buf + 0x20, si + 8, 8);  /* lowest and highest user address */
    memcpy(buf + 0x28, si + 16, 8);
    memcpy(buf + 0x30, si + 24, 8); /* active processor mask */
    buf[0x38] = si[32];             /* processor count */
    return 0;
}

static uint64_t rt_win_memory_status(uint8_t *m, bool ex) {
    if (!m) return 0;
    if (ex) { uint32_t len = 0; memcpy(&len, m, 4); if (len != 64) { g_last_error = 87; return 0; } }
    uint64_t total = 0, avail = 0;
    rt_mem_totals(&total, &avail);
    uint32_t load = total ? (uint32_t)(100 - (avail * 100) / total) : 0;
    uint64_t vtotal = 0x7FFFFFFE0000ULL, vavail = vtotal - 0x100000000ULL;
    uint64_t v[7] = { total, avail, total * 2, avail + total, vtotal, vavail, 0 };
    uint32_t len = ex ? 64u : 56u;
    memset(m, 0, len);
    memcpy(m, &len, 4);
    memcpy(m + 4, &load, 4);
    memcpy(m + 8, v, ex ? 56 : 48);
    return 1;
}

/* SetThreadLocale and GetThreadLocale: the calling thread's LCID, the user's (0x0409) until it is
   set. LOCALE_USER_DEFAULT and LOCALE_SYSTEM_DEFAULT stand for it.
   shortcut: any LCID with a primary language and a sort ID up to 5 is accepted; check it
   against the locale table once there is one. */
static _Thread_local uint32_t g_thread_lcid = 0;
static bool rt_set_thread_locale(uint32_t lcid) {
    if (lcid == 0x0400u || lcid == 0x0800u) lcid = 0x0409u; /* LOCALE_USER_DEFAULT, LOCALE_SYSTEM_DEFAULT */
    if ((lcid & 0x3FFu) == 0 || ((lcid >> 16) & 0xFu) > 5u || (lcid >> 20) != 0) { g_last_error = 87; return false; }
    g_thread_lcid = lcid;
    return true;
}

/* --- Names and folders --- */
static void rt_host_name(char *out, size_t cap, int part) {
    char h[256] = "localhost";
    gethostname(h, sizeof(h));
    h[sizeof(h) - 1] = '\0';
    char *dot = strchr(h, '.');
    if (part == 0) { if (dot) *dot = '\0'; snprintf(out, cap, "%s", h); }   /* host */
    else if (part == 1) snprintf(out, cap, "%s", dot ? dot + 1 : "");     /* domain */
    else snprintf(out, cap, "%s", h);                                       /* fully qualified */
}

/* GetComputerName(Ex): *size in characters; ERROR_MORE_DATA with the size needed when short. */
static uint64_t rt_win_computer_name(uint32_t fmt, void *buf, uint32_t *size, bool wide) {
    if (!size) { g_last_error = 87; return 0; }
    char name[256];
    if (fmt == 0 || fmt == 4) { /* NetBIOS: upper case, at most 15 characters */
        rt_host_name(name, sizeof(name), 0);
        name[15] = '\0';
        for (char *p = name; *p; p++) *p = (char)toupper((unsigned char)*p);
    } else if (fmt == 1 || fmt == 5) rt_host_name(name, sizeof(name), 0);
    else if (fmt == 2 || fmt == 6) rt_host_name(name, sizeof(name), 1);
    else if (fmt == 3 || fmt == 7) rt_host_name(name, sizeof(name), 2);
    else { g_last_error = 87; return 0; }
    size_t need = wide ? rt_utf8_to_utf16_n(name, -1, NULL, 0) : strlen(name) + 1;
    if (!buf || *size < need) { *size = (uint32_t)need; g_last_error = 234; return 0; }
    if (wide) rt_utf8_to_utf16_n(name, -1, (uint16_t*)buf, *size); else memcpy(buf, name, need);
    *size = (uint32_t)(need - 1);
    return 1;
}

/* The Windows and system folders are real Mac folders: C:\usr (Windows) and C:\usr\lib (system),
   read-only system locations as on Windows. */
static uint64_t rt_win_sys_dir(void *buf, uint32_t cap, bool system, bool wide) {
    return rt_return_str(system ? RT_WIN_DIR "\\lib" : RT_WIN_DIR, cap, buf, wide);
}

static uint64_t rt_win_module_file_name_a(uint64_t hmod, char *buf, uint32_t cap) {
    if (!buf || cap == 0) { g_last_error = 122; return 0; }
    char path[2048];
    snprintf(path, sizeof(path), "%s", g_exe_path);
    if (hmod && hmod != g_image_base) {
        uint32_t off = (uint32_t)(hmod - g_image_base);
        const char *name = NULL;
        for (size_t i = 0; g_loaded_modules[i].name; i++) if (g_loaded_modules[i].rva_offset == off) name = g_loaded_modules[i].name;
        if (!name || hmod < g_image_base) { g_last_error = 126; return 0; }
        char *bs = strrchr(path, '\\');
        snprintf(bs ? bs + 1 : path, sizeof(path) - (size_t)(bs ? bs + 1 - path : 0), "%s", name);
    }
    size_t n = strlen(path);
    if (n + 1 > cap) { memcpy(buf, path, cap - 1); buf[cap - 1] = '\0'; g_last_error = 122; return cap; }
    memcpy(buf, path, n + 1);
    return n;
}

/* --- Environment: the guest's view (rt_env_guest_get), names case-insensitive --- */
static uint64_t rt_win_get_env(const char *name, void *buf, uint32_t size, bool wide) {
    if (!name) { g_last_error = 87; return 0; }
    char *v = rt_env_guest_get(name);
    if (!v) { g_last_error = 203; return 0; } /* ERROR_ENVVAR_NOT_FOUND */
    g_last_error = 0;
    uint64_t r = rt_return_str(v, size, buf, wide);
    free(v);
    return r;
}

static uint64_t rt_win_set_env(const char *name, const char *val) {
    if (!name || !*name || strchr(name, '=')) { g_last_error = 87; return 0; }
    if (!val && !rt_env_host_get(name, NULL, 0)) { g_last_error = 203; return 0; }
    if (!rt_env_guest_set(name, val)) { g_last_error = 8; return 0; }
    return 1;
}

/* ExpandEnvironmentStrings: %NAME% expands, unknown names stay as written. Returns the size
   needed in characters, with the terminator. */
static uint64_t rt_win_expand_env(const char *src, void *dst, uint32_t cap, bool wide) {
    if (!src) { g_last_error = 87; return 0; }
    size_t outcap = strlen(src) + 1, o = 0;
    char *out = (char*)malloc(outcap);
    if (!out) { g_last_error = 8; return 0; }
    for (const char *p = src; *p; ) {
        const char *end = (*p == '%') ? strchr(p + 1, '%') : NULL;
        char *val = NULL;
        size_t take = 1;
        if (end && end > p + 1) {
            char name[512];
            snprintf(name, sizeof(name), "%.*s", (int)(end - p - 1), p + 1);
            val = rt_env_guest_get(name);
            if (val) take = (size_t)(end - p) + 1;
        }
        const char *piece = val ? val : p;
        size_t plen = val ? strlen(val) : 1;
        if (o + plen + 1 > outcap) { outcap = (o + plen + 1) * 2; char *no = (char*)realloc(out, outcap); if (!no) { free(out); free(val); g_last_error = 8; return 0; } out = no; }
        memcpy(out + o, piece, plen); o += plen;
        free(val);
        p += take;
    }
    out[o] = '\0';
    size_t need = wide ? rt_utf8_to_utf16_n(out, -1, NULL, 0) : o + 1;
    if (dst && cap >= need) { if (wide) rt_utf8_to_utf16_n(out, -1, (uint16_t*)dst, cap); else memcpy(dst, out, o + 1); }
    free(out);
    return (uint64_t)need;
}

static uint64_t rt_win_get_env_strings_a(void) {
    char **env = rt_env_guest_vector();
    size_t total = 2;
    for (char **e = env; e && *e; e++) total += strlen(*e) + 1;
    char *block = (char*)calloc(total, 1);
    if (!block) { rt_free_env_vector(env); return 0; }
    size_t pos = 0;
    for (char **e = env; e && *e; e++) { size_t n = strlen(*e) + 1; memcpy(block + pos, *e, n); pos += n; }
    rt_free_env_vector(env);
    return (uint64_t)(uintptr_t)block;
}

/* --- Time --- */
static int64_t rt_local_bias_100ns(time_t at) {
    struct tm tm; localtime_r(&at, &tm);
    return (int64_t)tm.tm_gmtoff * 10000000LL;
}

static uint64_t rt_win_ft_local(const uint64_t *in, uint64_t *out, bool to_local) {
    if (!in || !out) { g_last_error = 87; return 0; }
    /* Windows applies the current offset (with the current daylight saving state). */
    int64_t bias = rt_local_bias_100ns(time(NULL));
    *out = to_local ? (uint64_t)((int64_t)*in + bias) : (uint64_t)((int64_t)*in - bias);
    return 1;
}

static uint64_t rt_win_ft_to_dos(const uint64_t *ft, uint16_t *date, uint16_t *timev) {
    if (!ft || !date || !timev) { g_last_error = 87; return 0; }
    uint16_t st[8];
    rt_win_ft_to_systime(ft, st);
    if (st[0] < 1980 || st[0] > 2107) { g_last_error = 87; return 0; }
    *date = (uint16_t)(((st[0] - 1980) << 9) | (st[1] << 5) | st[3]);
    *timev = (uint16_t)((st[4] << 11) | (st[5] << 5) | (st[6] / 2));
    return 1;
}

static uint64_t rt_win_dos_to_ft(uint16_t date, uint16_t timev, uint64_t *ft) {
    if (!ft) { g_last_error = 87; return 0; }
    uint16_t st[8] = { (uint16_t)(1980 + (date >> 9)), (uint16_t)((date >> 5) & 15), 0, (uint16_t)(date & 31),
                       (uint16_t)(timev >> 11), (uint16_t)((timev >> 5) & 63), (uint16_t)((timev & 31) * 2), 0 };
    return rt_win_systime_to_ft(st, ft);
}

/* --- Activation contexts ---
   What a context selects on Windows is side-by-side assemblies, chiefly common controls 6, which
   every program gets here anyway. So contexts are handles with no content: CreateActCtxW gives one
   for a manifest that exists, QueryActCtxW describes the active one or a module's
   (ActivationContextBasicInformation), and ActivateActCtx/DeactivateActCtx keep a per-thread
   stack of cookies. No assembly redirects a DLL, window class or COM server, so
   FindActCtxSectionString finds nothing, as in a context without such entries. The SDK's
   ISOLATION_AWARE_ENABLED wrappers, which MFC apps such as WinMerge use, need the first three.
   shortcut: QueryActCtxW answers only ActivationContextBasicInformation; the detailed classes
   need a manifest reader.
   shortcut: a new thread starts with an empty stack, where Windows may start it in the context
   its creator had active; nothing here looks up the active context, so only GetCurrentActCtx
   in the new thread tells. Carry it in CreateThread when contexts redirect something. */
#define RT_ACTCTX_MODULE 0x7FAC0000u /* the context of the program's own manifest */
static uint32_t g_actctx_next = 1;
static _Thread_local uint64_t g_actctx_handles[64], g_actctx_cookies[64];
static _Thread_local int g_actctx_depth = 0;
static uint64_t g_actctx_cookie_seq = 0; /* process-wide, so no two threads share a cookie */
static bool rt_resource_find_s(uint64_t hmod, uint64_t type, const char *type_s, uint64_t name, const char *name_s, uint16_t lang, uint8_t **data, uint32_t *size, const uint8_t **entry_out);
static bool rt_module_base(uint64_t hmod, uint64_t *base);
static uint64_t rt_create_act_ctx(const uint8_t *ac) {
    uint32_t cb = 0, flags = 0;
    if (ac) { memcpy(&cb, ac, 4); memcpy(&flags, ac + 4, 4); }
    if (!ac || cb < 16) { g_last_error = 87; return ~0ULL; }
    uint64_t src = 0;
    memcpy(&src, ac + 8, 8);
    bool from_module = (flags & 0x80u) != 0; /* ACTCTX_FLAG_HMODULE_VALID: a manifest resource */
    if (from_module && (flags & 0x8u)) {     /* ACTCTX_FLAG_RESOURCE_NAME_VALID: that RT_MANIFEST */
        if (cb < 56) { g_last_error = 87; return ~0ULL; }
        uint64_t name = 0, hmod = 0;
        memcpy(&name, ac + 32, 8);
        memcpy(&hmod, ac + 48, 8);
        char name8[512];
        if (name >= 0x10000 && !rt_utf16_to_utf8((const uint16_t *)(uintptr_t)name, name8, sizeof(name8))) { g_last_error = 87; return ~0ULL; }
        uint8_t *data;
        uint32_t size;
        if (!rt_resource_find_s(hmod, 24, NULL, name, name >= 0x10000 ? name8 : NULL, 0, &data, &size, NULL)) return ~0ULL;
    } else if (!from_module) {
        char path[2048], host[2048];
        struct stat st;
        if (!src || !rt_utf16_to_utf8((const uint16_t *)(uintptr_t)src, path, sizeof(path))) { g_last_error = 87; return ~0ULL; }
        if (!rt_map_win_path(path, host, sizeof(host)) || stat(host, &st) != 0) { g_last_error = 2; return ~0ULL; }
    }
    return RT_ACTCTX_MODULE + __atomic_fetch_add(&g_actctx_next, 1u, __ATOMIC_SEQ_CST);
}
static uint64_t rt_query_act_ctx(uint32_t flags, uint64_t h, uint32_t info_class, uint8_t *buf, uint64_t cb, uint64_t needed) {
    if (info_class != 1) { g_last_error = 87; return 0; } /* ActivationContextBasicInformation */
    uint64_t base;
    if (flags & 0x4u) h = g_actctx_depth ? g_actctx_handles[g_actctx_depth - 1] : 0; /* USE_ACTIVE_ACTCTX */
    else if (flags & 0x18u) { /* IS_HMODULE, IS_ADDRESS: the context of the image it names */
        bool in_image = (flags & 0x8u) ? h && rt_module_base(h, &base) : h >= g_image_base && h < g_image_base + g_pe_image_size;
        if (!in_image) { g_last_error = 126; return 0; } /* ERROR_MOD_NOT_FOUND */
        h = RT_ACTCTX_MODULE;
    }
    if (needed) wr64(needed, 16);
    if (!buf || cb < 16) { g_last_error = 122; return 0; } /* ERROR_INSUFFICIENT_BUFFER */
    memset(buf, 0, 16);
    memcpy(buf, &h, 8);
    return 1;
}
static uint64_t rt_activate_act_ctx(uint64_t h, uint64_t cookie_out) {
    if (!cookie_out) { g_last_error = 87; return 0; }
    if (g_actctx_depth == 64) { g_last_error = 8; return 0; }
    uint64_t cookie = __atomic_add_fetch(&g_actctx_cookie_seq, 1u, __ATOMIC_SEQ_CST);
    g_actctx_handles[g_actctx_depth] = h;
    g_actctx_cookies[g_actctx_depth++] = cookie;
    wr64(cookie_out, cookie);
    return 1;
}
/* DeactivateActCtx(flags, cookie) pops the top frame. A lower one ends with the frames above it
   only with DEACTIVATE_ACTCTX_FLAG_FORCE_EARLY_DEACTIVATION (1), which in turn refuses the top.
   shortcut: where Windows raises STATUS_SXS_EARLY_DEACTIVATION or ..._INVALID_DEACTIVATION, this
   returns FALSE with the matching error and leaves the stack alone; raise them when a caller
   relies on the exception. */
static uint64_t rt_deactivate_act_ctx(uint32_t flags, uint64_t cookie) {
    if (flags & ~1u) { g_last_error = 87; return 0; }
    int i = g_actctx_depth - 1;
    while (i >= 0 && g_actctx_cookies[i] != cookie) i--;
    if (i < 0) { g_last_error = 14085; return 0; } /* ERROR_SXS_INVALID_DEACTIVATION */
    bool top = i == g_actctx_depth - 1;
    if (top && (flags & 1u)) { g_last_error = 87; return 0; }
    if (!top && !(flags & 1u)) { g_last_error = 14084; return 0; } /* ERROR_SXS_EARLY_DEACTIVATION */
    g_actctx_depth = i;
    return 1;
}

static void rt_win_get_local_time(uint16_t st[8]) {
    if (!st) return;
    struct timeval tv; gettimeofday(&tv, NULL);
    struct tm tm; localtime_r(&tv.tv_sec, &tm);
    rt_tm_to_systime(&tm, (uint16_t)(tv.tv_usec / 1000), st);
}

/* TzSpecificLocalTimeToSystemTime with the host's zone (tz NULL). */
static uint64_t rt_win_local_to_systime(const uint16_t *local, uint16_t *utc) {
    if (!local || !utc) { g_last_error = 87; return 0; }
    struct tm tm; memset(&tm, 0, sizeof(tm));
    tm.tm_year = local[0] - 1900; tm.tm_mon = local[1] - 1; tm.tm_mday = local[3];
    tm.tm_hour = local[4]; tm.tm_min = local[5]; tm.tm_sec = local[6]; tm.tm_isdst = -1;
    time_t t = mktime(&tm);
    struct tm g; gmtime_r(&t, &g);
    rt_tm_to_systime(&g, local[7], utc);
    return 1;
}

/* --- FormatMessage --- */
typedef struct { uint32_t id; const char *text; } RtMsg;
static const RtMsg g_sys_messages[] = {
    { 0, "The operation completed successfully." }, { 1, "Incorrect function." },
    { 2, "The system cannot find the file specified." }, { 3, "The system cannot find the path specified." },
    { 4, "The system cannot open the file." }, { 5, "Access is denied." }, { 6, "The handle is invalid." },
    { 8, "Not enough memory resources are available to process this command." },
    { 13, "The data is invalid." }, { 14, "Not enough memory resources are available to complete this operation." },
    { 15, "The system cannot find the drive specified." }, { 17, "The system cannot move the file to a different disk drive." },
    { 18, "There are no more files." }, { 19, "The media is write protected." }, { 21, "The device is not ready." },
    { 24, "The program issued a command but the command length is incorrect." },
    { 31, "A device attached to the system is not functioning." },
    { 32, "The process cannot access the file because it is being used by another process." },
    { 33, "The process cannot access the file because another process has locked a portion of the file." },
    { 38, "Reached the end of the file." }, { 50, "The request is not supported." },
    { 53, "The network path was not found." }, { 80, "The file exists." },
    { 87, "The parameter is incorrect." }, { 109, "The pipe has been ended." },
    { 110, "The system cannot open the device or file specified." },
    { 111, "The file name is too long." }, { 112, "There is not enough space on the disk." },
    { 120, "This function is not supported on this system." },
    { 122, "The data area passed to a system call is too small." },
    { 123, "The filename, directory name, or volume label syntax is incorrect." },
    { 126, "The specified module could not be found." }, { 127, "The specified procedure could not be found." },
    { 145, "The directory is not empty." }, { 170, "The requested resource is in use." },
    { 183, "Cannot create a file when that file already exists." },
    { 193, "%1 is not a valid Win32 application." }, { 203, "The system could not find the environment option that was entered." },
    { 206, "The filename or extension is too long." }, { 216, "This version of %1 is not compatible with the version of Windows you're running." },
    { 231, "All pipe instances are busy." }, { 232, "The pipe is being closed." },
    { 233, "No process is on the other end of the pipe." }, { 234, "More data is available." },
    { 258, "The wait operation timed out." }, { 259, "No more data is available." },
    { 267, "The directory name is invalid." }, { 288, "Attempt to release mutex not owned by caller." },
    { 298, "Too many posts were made to a semaphore." }, { 299, "Only part of a ReadProcessMemory or WriteProcessMemory request was completed." },
    { 317, "The system cannot find message text for message number 0x%1 in the message file for %2." },
    { 487, "Attempt to access invalid address." }, { 535, "There is a process on other end of the pipe." },
    { 995, "The I/O operation has been aborted because of either a thread exit or an application request." },
    { 996, "Overlapped I/O event is not in a signaled state." }, { 997, "Overlapped I/O operation is in progress." },
    { 998, "Invalid access to memory location." }, { 1150, "The specified program requires a newer version of Windows." },
    { 1168, "Element not found." }, { 1314, "A required privilege is not held by the client." },
    { 1460, "This operation returned because the timeout period expired." },
    { 1813, "The specified resource type cannot be found in the image file." },
    { 4390, "The file or directory is not a reparse point." },
    { 10004, "A blocking operation was interrupted by a call to WSACancelBlockingCall." },
    { 10009, "The file handle supplied is not valid." }, { 10013, "An attempt was made to access a socket in a way forbidden by its access permissions." },
    { 10014, "The system detected an invalid pointer address in attempting to use a pointer argument in a call." },
    { 10022, "An invalid argument was supplied." }, { 10024, "Too many open sockets." },
    { 10035, "A non-blocking socket operation could not be completed immediately." },
    { 10036, "A blocking operation is currently executing." },
    { 10038, "An operation was attempted on something that is not a socket." },
    { 10047, "An address incompatible with the requested protocol was used." },
    { 10048, "Only one usage of each socket address (protocol/network address/port) is normally permitted." },
    { 10049, "The requested address is not valid in its context." }, { 10050, "A socket operation encountered a dead network." },
    { 10051, "A socket operation was attempted to an unreachable network." },
    { 10053, "An established connection was aborted by the software in your host machine." },
    { 10054, "An existing connection was forcibly closed by the remote host." },
    { 10057, "A request to send or receive data was disallowed because the socket is not connected and (when sending on a datagram socket using a sendto call) no address was supplied." },
    { 10060, "A connection attempt failed because the connected party did not properly respond after a period of time, or established connection failed because connected host has failed to respond." },
    { 10061, "No connection could be made because the target machine actively refused it." },
    { 10065, "A socket operation was attempted to an unreachable host." },
    { 10093, "Either the application has not called WSAStartup, or WSAStartup failed." },
    { 11001, "No such host is known." }, { 11002, "This is usually a temporary error during hostname resolution and means that the local server did not receive a response from an authoritative server." },
    { 11004, "The requested name is valid, but no data of the requested type was found." },
};

/* A message from a module's RT_MESSAGETABLE (type 11, id 1), as UTF-8. */
static bool rt_resource_find(uint64_t hmod, uint64_t type, uint64_t name, uint16_t lang, uint8_t **data, uint32_t *size);
static bool rt_module_message(uint64_t hmod, uint32_t id, char *out, size_t cap) {
    uint8_t *tbl; uint32_t tsz;
    if (!rt_resource_find(hmod, 11, 1, 0, &tbl, &tsz) || tsz < 4) return false;
    uint32_t nblocks = 0; memcpy(&nblocks, tbl, 4);
    for (uint32_t b = 0; b < nblocks && 4 + 12 * (b + 1) <= tsz; b++) {
        uint32_t lo, hi, off;
        memcpy(&lo, tbl + 4 + 12 * b, 4); memcpy(&hi, tbl + 8 + 12 * b, 4); memcpy(&off, tbl + 12 + 12 * b, 4);
        if (id < lo || id > hi) continue;
        uint32_t pos = off;
        for (uint32_t k = lo; k < id; k++) { uint16_t len = 0; memcpy(&len, tbl + pos, 2); if (!len) return false; pos += len; }
        uint16_t len = 0, flags = 0;
        memcpy(&len, tbl + pos, 2); memcpy(&flags, tbl + pos + 2, 2);
        if (len < 4 || pos + len > tsz) return false;
        if (flags & 1u) {
            size_t nch = (len - 4u) / 2u;
            uint16_t *w = (uint16_t*)calloc(nch + 1, 2);
            if (!w) return false;
            memcpy(w, tbl + pos + 4, nch * 2);
            bool ok = rt_utf16_to_utf8(w, out, cap);
            free(w);
            return ok;
        }
        snprintf(out, cap, "%.*s", (int)(len - 4u), (const char*)(tbl + pos + 4));
        return true;
    }
    return false;
}

/* Expand %1..%99 (with !printf! formats), %0, %n, %t, %% and %<punct> in a message. args holds
   8-byte slots (a va_list or an argument array; both are arrays on Win64). */
static bool rt_format_inserts(const char *msg, const uint64_t *args, bool ignore_inserts, bool wide_args, char **out_s) {
    size_t cap = strlen(msg) * 2 + 64, o = 0;
    char *out = (char*)malloc(cap);
    if (!out) return false;
    #define RT_PUT(str, n) do { size_t _n = (n); if (o + _n + 1 > cap) { cap = (o + _n + 1) * 2; char *_r = (char*)realloc(out, cap); if (!_r) { free(out); return false; } out = _r; } memcpy(out + o, (str), _n); o += _n; } while (0)
    for (const char *p = msg; *p; p++) {
        if (*p != '%' || ignore_inserts) { RT_PUT(p, 1); continue; }
        char c = p[1];
        if (c == '\0') break;
        if (c == '0') break; /* %0: end without a newline */
        if (c == 'n') { RT_PUT("\r\n", 2); p++; continue; }
        if (c == 't') { RT_PUT("\t", 1); p++; continue; }
        if (c >= '1' && c <= '9') {
            int idx = c - '0';
            p++;
            if (p[1] >= '0' && p[1] <= '9') { idx = idx * 10 + (p[1] - '0'); p++; }
            char spec[32] = "s";
            if (p[1] == '!') {
                const char *e = strchr(p + 2, '!');
                if (e && e - (p + 2) < 30) { snprintf(spec, sizeof(spec), "%.*s", (int)(e - (p + 2)), p + 2); p = e; }
            }
            if (!args) { free(out); g_last_error = 87; return false; }
            uint64_t v = args[idx - 1];
            char piece[1024];
            char conv = spec[strlen(spec) - 1];
            char fmt[40];
            if (conv == 's' || conv == 'S') {
                bool wide_str = (conv == 'S') != wide_args;
                if (strchr(spec, 'h')) wide_str = false;
                if (strchr(spec, 'l') || strchr(spec, 'w')) wide_str = true;
#ifdef RT_ARCH_X86
                v = v ? (uint64_t)(uintptr_t)rt_x86_host((uint32_t)v) : 0;
#endif
                const char *s8 = "(null)";
                char conv8[1024];
                if (v && wide_str) { if (rt_utf16_to_utf8((const uint16_t*)(uintptr_t)v, conv8, sizeof(conv8))) s8 = conv8; }
                else if (v) s8 = (const char*)(uintptr_t)v;
                char flagw[32] = ""; size_t fl = 0;
                for (const char *q = spec; *q && strchr("-+ #0123456789.", *q) && fl + 1 < sizeof(flagw); q++) flagw[fl++] = *q;
                flagw[fl] = '\0';
                snprintf(fmt, sizeof(fmt), "%%%ss", flagw);
                snprintf(piece, sizeof(piece), fmt, s8);
            } else {
                char flagw[32] = ""; size_t fl = 0;
                for (const char *q = spec; *q && strchr("-+ #0123456789.", *q) && fl + 1 < sizeof(flagw); q++) flagw[fl++] = *q;
                flagw[fl] = '\0';
                bool is64 = strstr(spec, "I64") || strstr(spec, "ll") || strchr(spec, 'I');
                switch (conv) {
                case 'd': case 'i': snprintf(fmt, sizeof(fmt), "%%%slld", flagw); snprintf(piece, sizeof(piece), fmt, is64 ? (long long)v : (long long)(int32_t)v); break;
                case 'u': snprintf(fmt, sizeof(fmt), "%%%sllu", flagw); snprintf(piece, sizeof(piece), fmt, is64 ? (unsigned long long)v : (unsigned long long)(uint32_t)v); break;
                case 'x': case 'X': case 'o': snprintf(fmt, sizeof(fmt), "%%%sll%c", flagw, conv); snprintf(piece, sizeof(piece), fmt, is64 ? (unsigned long long)v : (unsigned long long)(uint32_t)v); break;
                case 'c': case 'C': snprintf(piece, sizeof(piece), "%c", (char)v); break;
#ifdef RT_ARCH_X86
                case 'p': snprintf(piece, sizeof(piece), "%08X", (unsigned)v); break;
#else
                case 'p': snprintf(piece, sizeof(piece), "%016llX", (unsigned long long)v); break;
#endif
                default: snprintf(piece, sizeof(piece), "%llu", (unsigned long long)v); break;
                }
            }
            RT_PUT(piece, strlen(piece));
            continue;
        }
        RT_PUT(p + 1, 1); /* %%, %., %!, %space */
        p++;
    }
    out[o] = '\0';
    #undef RT_PUT
    *out_s = out;
    return true;
}

static uint64_t rt_win_format_message(uint32_t flags, uint64_t source, uint32_t id, uint32_t lang, void *buffer, uint32_t size, uint64_t args, bool wide) {
    (void)lang;
    char text[4096];
    const char *msg = NULL;
    if (flags & 0x400u) { /* FROM_STRING */
        if (!source) { g_last_error = 87; return 0; }
        if (wide) { if (!rt_utf16_to_utf8((const uint16_t*)(uintptr_t)source, text, sizeof(text))) { g_last_error = 206; return 0; } msg = text; }
        else msg = (const char*)(uintptr_t)source;
    } else {
        if ((flags & 0x800u) && rt_module_message(source ? source : g_image_base, id, text, sizeof(text))) msg = text;
        if (!msg && (flags & 0x1000u)) {
            for (size_t i = 0; i < sizeof(g_sys_messages) / sizeof(g_sys_messages[0]); i++) {
                if (g_sys_messages[i].id == id) { snprintf(text, sizeof(text), "%s\r\n", g_sys_messages[i].text); msg = text; break; }
            }
        }
        if (!msg) { g_last_error = (flags & 0x1800u) ? 317u : 87u; return 0; } /* ERROR_MR_MID_NOT_FOUND */
    }
    const uint64_t *argv = NULL;
    if (args) argv = (flags & 0x2000u) ? (const uint64_t*)(uintptr_t)args : (const uint64_t*)(uintptr_t)rd64(args);
    char *formatted = NULL;
    if (!rt_format_inserts(msg, argv, (flags & 0x200u) != 0, wide, &formatted)) return 0;
    uint32_t width = flags & 0xFFu;
    if (width == 0xFFu) { /* MAX_WIDTH_MASK: line breaks in the text become spaces */
        char *w = formatted;
        size_t o = 0;
        for (size_t i = 0; formatted[i]; i++) {
            if (formatted[i] == '\r' && formatted[i + 1] == '\n') { if (formatted[i + 2]) w[o++] = ' '; i++; }
            else w[o++] = formatted[i];
        }
        w[o] = '\0';
    }
    size_t need = wide ? rt_utf8_to_utf16_n(formatted, -1, NULL, 0) : strlen(formatted) + 1;
    if (!buffer) { free(formatted); g_last_error = 87; return 0; }
    if (flags & 0x100u) { /* ALLOCATE_BUFFER: LocalAlloc'd, freed with LocalFree */
        size_t units = need > size ? need : size;
        void *mem = (void*)(uintptr_t)rt_win_heap_alloc(8u, units * (wide ? 2 : 1));
        if (!mem) { free(formatted); g_last_error = 8; return 0; }
        if (wide) rt_utf8_to_utf16_n(formatted, -1, (uint16_t*)mem, units); else memcpy(mem, formatted, need);
        uint64_t pv = (uint64_t)(uintptr_t)mem;
        memcpy(buffer, &pv, 8);
    } else {
        if (size < need) { free(formatted); g_last_error = 122; return 0; }
        if (wide) rt_utf8_to_utf16_n(formatted, -1, (uint16_t*)buffer, size); else memcpy(buffer, formatted, need);
    }
    free(formatted);
    return (uint64_t)(need - 1);
}

/* --- Resources --- */
/* PE files on disk mapped for their resources only (the icons ExtractIconEx takes from a file
   the program didn't load): the headers and sections laid out at their RVAs, so the resource code
   reads them like a loaded module. Each read maps its own copy and releases it when done.
   shortcut: at most 16 mapped at once, each up to 256 MB; grow the table if more threads read
   icons from files at the same time. */
#define RT_MAX_DATA_IMAGES 16
static uint64_t g_data_images[RT_MAX_DATA_IMAGES];
static pthread_mutex_t g_data_images_mu = PTHREAD_MUTEX_INITIALIZER;
/* Whether the resource directory at `off` (from the resource root, `room` bytes before the image
   ends) and everything the resource lookups follow from it lie inside the image: entries, names,
   subdirectories (types, names, languages) and the data they point at. `budget` caps the entries
   visited, so directories that share subdirectories can't make the walk explode. */
static bool rt_data_image_dir_ok(const uint8_t *root, uint32_t room, uint32_t image_size, uint32_t off, int level, uint32_t *budget) {
    if ((uint64_t)off + 16 > room) return false;
    uint16_t nn, ni; memcpy(&nn, root + off + 12, 2); memcpy(&ni, root + off + 14, 2);
    uint32_t n = (uint32_t)nn + ni;
    if ((uint64_t)off + 16 + 8ull * n > room || n > *budget) return false;
    *budget -= n;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t nm, eo; memcpy(&nm, root + off + 16 + 8 * i, 4); memcpy(&eo, root + off + 20 + 8 * i, 4);
        if (nm & 0x80000000u) {
            uint32_t so = nm & 0x7FFFFFFFu;
            if ((uint64_t)so + 2 > room) return false;
            uint16_t len; memcpy(&len, root + so, 2);
            if ((uint64_t)so + 2 + 2ull * len > room) return false;
        }
        if (level < 2) {
            if ((eo & 0x80000000u) && !rt_data_image_dir_ok(root, room, image_size, eo & 0x7FFFFFFFu, level + 1, budget)) return false;
        } else if (!(eo & 0x80000000u)) {
            if ((uint64_t)eo + 16 > room) return false;
            uint32_t drva, dsz; memcpy(&drva, root + eo, 4); memcpy(&dsz, root + eo + 4, 4);
            if ((uint64_t)drva + dsz > image_size) return false;
        }
    }
    return true;
}
/* Whether what rt_resource_root and the resource lookups read of an image of `image_size` bytes
   lies inside it. A loaded module's tables come from the converted program; a file from disk can
   hold anything. */
static bool rt_data_image_ok(const uint8_t *img, uint32_t image_size) {
    if (image_size < 0x40) return false;
    uint32_t lfanew; memcpy(&lfanew, img + 0x3C, 4);
    if (lfanew > 0x1000 || (uint64_t)lfanew + 24 + 112 + 24 > image_size) return false;
    const uint8_t *opt = img + lfanew + 24;
    uint16_t magic; memcpy(&magic, opt, 2);
    uint32_t count, rva, size;
    memcpy(&count, opt + (magic == 0x20B ? 108 : 92), 4);
    const uint8_t *dirs = opt + (magic == 0x20B ? 112 : 96);
    memcpy(&rva, dirs + 16, 4); memcpy(&size, dirs + 20, 4);
    if (count < 3 || !rva || !size) return true; /* no resources: nothing is read */
    if (rva >= image_size) return false;
    uint32_t budget = 1u << 20;
    return rt_data_image_dir_ok(img + rva, image_size - rva, image_size, 0, 0, &budget);
}
static uint64_t rt_data_image_map(const uint8_t *f, size_t n) {
    if (n < 0x40 || f[0] != 'M' || f[1] != 'Z') return 0;
    uint32_t pe; memcpy(&pe, f + 0x3C, 4);
    if ((uint64_t)pe + 24 > n || memcmp(f + pe, "PE\0\0", 4) != 0) return 0;
    uint16_t nsec, optsz; memcpy(&nsec, f + pe + 6, 2); memcpy(&optsz, f + pe + 20, 2);
    size_t opt = (size_t)pe + 24, sect = opt + optsz;
    if (opt + 64 > n || sect + (size_t)nsec * 40 > n) return 0;
    uint32_t image_size, headers; memcpy(&image_size, f + opt + 56, 4); memcpy(&headers, f + opt + 60, 4);
    if (!image_size || image_size > (256u << 20) || headers > n || headers > image_size) return 0;
    uint8_t *img = (uint8_t*)calloc(1, image_size);
    if (!img) return 0;
    memcpy(img, f, headers);
    for (uint16_t i = 0; i < nsec; i++) {
        const uint8_t *s = f + sect + (size_t)i * 40;
        uint32_t va, raw_size, raw_off; memcpy(&va, s + 12, 4); memcpy(&raw_size, s + 16, 4); memcpy(&raw_off, s + 20, 4);
        if (va >= image_size || raw_off >= n) continue;
        size_t len = raw_size;
        if (len > n - raw_off) len = n - raw_off;
        if (len > image_size - va) len = image_size - va;
        memcpy(img + va, f + raw_off, len);
    }
    if (!rt_data_image_ok(img, image_size)) { free(img); return 0; }
    return (uint64_t)(uintptr_t)img;
}
/* A data image of the file contents `f`, registered so the resource code accepts it as a
   module; 0 when it isn't a PE file with sound resource tables, or the table is full. Release it
   with rt_data_image_free. */
static uint64_t rt_data_image_load(const uint8_t *f, size_t n) {
    uint64_t base = rt_data_image_map(f, n);
    if (!base) return 0;
    pthread_mutex_lock(&g_data_images_mu);
    int slot = -1;
    for (int i = 0; i < RT_MAX_DATA_IMAGES && slot < 0; i++) if (!g_data_images[i]) slot = i;
    if (slot >= 0) g_data_images[slot] = base;
    pthread_mutex_unlock(&g_data_images_mu);
    if (slot < 0) { free((void*)(uintptr_t)base); return 0; }
    return base;
}
static void rt_data_image_free(uint64_t base) {
    pthread_mutex_lock(&g_data_images_mu);
    for (int i = 0; i < RT_MAX_DATA_IMAGES; i++) if (g_data_images[i] == base) g_data_images[i] = 0;
    pthread_mutex_unlock(&g_data_images_mu);
    free((void*)(uintptr_t)base);
}

static bool rt_module_base(uint64_t hmod, uint64_t *base) {
    if (hmod == 0) { *base = g_image_base; return true; }
    if (hmod >= g_image_base && hmod < g_image_base + g_pe_image_size) { *base = hmod; return true; }
    pthread_mutex_lock(&g_data_images_mu);
    bool found = false;
    for (int i = 0; i < RT_MAX_DATA_IMAGES && !found; i++)
        if (g_data_images[i] && hmod == g_data_images[i]) found = true;
    pthread_mutex_unlock(&g_data_images_mu);
    if (found) *base = hmod;
    return found;
}

static const uint8_t *rt_resource_root(uint64_t base, uint32_t *rsrc_rva);
/* The `index`-th entry of resource type `type` in the module at `base`, in directory order
   (named entries first, then IDs, as Windows stores them): its ID, or its name copied into
   `name` (UTF-16, NUL-terminated) with *id set to 0. The number of entries when index < 0. */
static int rt_resource_nth(uint64_t base, uint16_t type, int index, uint16_t *id, uint16_t *name, size_t name_cap) {
    uint32_t rva = 0;
    const uint8_t *root = rt_resource_root(base, &rva);
    if (!root) return 0;
    const uint8_t *tdir = NULL;
    uint16_t nn, ni;
    memcpy(&nn, root + 12, 2); memcpy(&ni, root + 14, 2);
    for (int i = 0; i < nn + ni && !tdir; i++) {
        uint32_t nm, off; memcpy(&nm, root + 16 + 8 * i, 4); memcpy(&off, root + 20 + 8 * i, 4);
        if (!(nm & 0x80000000u) && nm == type && (off & 0x80000000u)) tdir = root + (off & 0x7FFFFFFFu);
    }
    if (!tdir) return 0;
    memcpy(&nn, tdir + 12, 2); memcpy(&ni, tdir + 14, 2);
    int count = nn + ni;
    if (index < 0) return count;
    if (index >= count) return 0;
    uint32_t nm; memcpy(&nm, tdir + 16 + 8 * index, 4);
    if (nm & 0x80000000u) {
        const uint8_t *s = root + (nm & 0x7FFFFFFFu);
        uint16_t len; memcpy(&len, s, 2);
        size_t k = len < name_cap ? len : name_cap - 1;
        memcpy(name, s + 2, k * 2);
        name[k] = 0;
        *id = 0;
    } else {
        *id = (uint16_t)nm;
    }
    return 1;
}

static const uint8_t *rt_resource_root(uint64_t base, uint32_t *rsrc_rva) {
    uint32_t lfanew = rd32(base + 0x3C);
    if (rd16(base) != 0x5A4D || lfanew > 0x1000 || rd32(base + lfanew) != 0x4550) return NULL;
    uint64_t opt = base + lfanew + 24;
    uint16_t magic = rd16(opt);
    uint64_t dirs = opt + (magic == 0x20B ? 112 : 96);
    uint32_t count = rd32(opt + (magic == 0x20B ? 108 : 92));
    if (count < 3) return NULL;
    *rsrc_rva = rd32(dirs + 16);
    if (!*rsrc_rva || !rd32(dirs + 20)) return NULL;
    return (const uint8_t*)(uintptr_t)(base + *rsrc_rva);
}

/* Find id (or a name, if the value is a pointer) among a directory's entries. */
static const uint8_t *rt_resource_entry(const uint8_t *root, const uint8_t *dir, uint64_t key, bool by_name, const char *name_up) {
    uint16_t named = 0, ids = 0;
    memcpy(&named, dir + 12, 2); memcpy(&ids, dir + 14, 2);
    for (uint32_t i = 0; i < (uint32_t)named + ids; i++) {
        const uint8_t *e = dir + 16 + 8 * i;
        uint32_t nm = 0, off = 0;
        memcpy(&nm, e, 4); memcpy(&off, e + 4, 4);
        bool hit;
        if (nm & 0x80000000u) {
            if (!by_name) continue;
            const uint8_t *s = root + (nm & 0x7FFFFFFFu);
            uint16_t len = 0; memcpy(&len, s, 2);
            char n8[256]; size_t j;
            for (j = 0; j < len && j < 255; j++) { uint16_t ch = 0; memcpy(&ch, s + 2 + 2 * j, 2); n8[j] = (char)(ch < 128 ? toupper(ch) : '?'); }
            n8[j] = '\0';
            hit = strcmp(n8, name_up) == 0;
        } else {
            hit = !by_name && (key == 0xFFFFFFFFu || nm == key);
        }
        if (hit) return e;
    }
    return NULL;
}

/* A resource's data and size. type and name are integer IDs or strings ("#123" is ID 123);
   lang 0 takes the first language. */
static bool rt_resource_find_s(uint64_t hmod, uint64_t type, const char *type_s, uint64_t name, const char *name_s, uint16_t lang, uint8_t **data, uint32_t *size, const uint8_t **entry_out) {
    uint64_t base;
    uint32_t rva = 0;
    if (!rt_module_base(hmod, &base)) { g_last_error = 1812; return false; } /* ERROR_RESOURCE_DATA_NOT_FOUND */
    const uint8_t *root = rt_resource_root(base, &rva);
    if (!root) { g_last_error = 1812; return false; }
    const uint8_t *keys_s[2] = { (const uint8_t*)type_s, (const uint8_t*)name_s };
    uint64_t keys[2] = { type, name };
    const uint8_t *dir = root;
    for (int level = 0; level < 3; level++) {
        const uint8_t *e;
        if (level < 2) {
            const char *s = (const char*)keys_s[level];
            uint64_t k = keys[level];
            bool by_name = false;
            char up[256] = "";
            if (s) {
                if (s[0] == '#') k = strtoul(s + 1, NULL, 10);
                else { by_name = true; size_t j; for (j = 0; s[j] && j < 255; j++) up[j] = (char)toupper((unsigned char)s[j]); up[j] = '\0'; }
            }
            e = rt_resource_entry(root, dir, k, by_name, up);
            if (!e) { g_last_error = level == 0 ? 1813u : 1814u; return false; } /* TYPE / NAME_NOT_FOUND */
        } else {
            e = rt_resource_entry(root, dir, lang ? lang : 0xFFFFFFFFu, false, "");
            if (!e && lang) e = rt_resource_entry(root, dir, 0xFFFFFFFFu, false, "");
            if (!e) { g_last_error = 1815; return false; } /* ERROR_RESOURCE_LANG_NOT_FOUND */
        }
        uint32_t off = 0; memcpy(&off, e + 4, 4);
        if (level < 2) {
            if (!(off & 0x80000000u)) { g_last_error = 1812; return false; }
            dir = root + (off & 0x7FFFFFFFu);
        } else {
            if (off & 0x80000000u) { g_last_error = 1812; return false; }
            const uint8_t *de = root + off;
            uint32_t drva = 0, dsz = 0;
            memcpy(&drva, de, 4); memcpy(&dsz, de + 4, 4);
            *data = (uint8_t*)(uintptr_t)(base + drva);
            *size = dsz;
            if (entry_out) *entry_out = de;
            return true;
        }
    }
    return false;
}

static bool rt_resource_find(uint64_t hmod, uint64_t type, uint64_t name, uint16_t lang, uint8_t **data, uint32_t *size) {
    return rt_resource_find_s(hmod, type, NULL, name, NULL, lang, data, size, NULL);
}

/* FindResource(Ex): the HRSRC is the IMAGE_RESOURCE_DATA_ENTRY. */
static uint64_t rt_win_find_resource(uint64_t hmod, uint64_t name, uint64_t type, uint16_t lang, bool wide) {
    char n8[512], t8[512];
    const char *ns = NULL, *ts = NULL;
    if (name >= 0x10000) { if (wide) { if (!rt_utf16_to_utf8((const uint16_t*)(uintptr_t)name, n8, sizeof(n8))) return 0; ns = n8; } else ns = (const char*)(uintptr_t)name; }
    if (type >= 0x10000) { if (wide) { if (!rt_utf16_to_utf8((const uint16_t*)(uintptr_t)type, t8, sizeof(t8))) return 0; ts = t8; } else ts = (const char*)(uintptr_t)type; }
    uint8_t *data; uint32_t size; const uint8_t *entry = NULL;
    if (!rt_resource_find_s(hmod, type, ts, name, ns, lang, &data, &size, &entry)) return 0;
    return (uint64_t)(uintptr_t)entry;
}

static uint64_t rt_win_load_resource(uint64_t hmod, uint64_t hrsrc) {
    uint64_t base;
    if (!hrsrc || !rt_module_base(hmod, &base)) { g_last_error = 6; return 0; }
    return base + rd32(hrsrc);
}

/* --- version.dll: this program's own VS_VERSION_INFO --- */
static bool rt_is_own_exe(const char *win_path) {
    char host[2048];
    if (!win_path || !rt_map_win_path(win_path, host, sizeof(host))) return false;
    pthread_once(&g_host_exe_once, rt_find_host_exe);
    char *real = realpath(host, NULL);
    bool same = real && strcmp(real, g_host_exe) == 0;
    free(real);
    return same;
}

static bool rt_own_version_block(uint8_t **data, uint32_t *size) {
    return rt_resource_find(0, 16, 1, 0, data, size);
}

/* Version information is read from this program's resources. Other files fail with
   ERROR_RESOURCE_TYPE_NOT_FOUND: shortcut: reading another PE's resources from disk is not done
   yet; add it when an app needs another file's version. */
static uint64_t rt_win_version_info_size(const char *path, uint32_t *handle) {
    if (handle) *handle = 0;
    uint8_t *d; uint32_t sz;
    struct stat st; char host[2048];
    if (!path || !rt_map_win_path(path, host, sizeof(host)) || stat(host, &st) != 0) { g_last_error = 2; return 0; }
    if (!rt_is_own_exe(path) || !rt_own_version_block(&d, &sz)) { g_last_error = 1813; return 0; }
    return (uint64_t)sz * 2; /* room for the converted strings Windows adds */
}

static uint64_t rt_win_version_info(const char *path, uint32_t len, uint8_t *buf) {
    uint8_t *d; uint32_t sz;
    if (!buf) { g_last_error = 87; return 0; }
    if (!rt_is_own_exe(path) || !rt_own_version_block(&d, &sz)) { g_last_error = 1813; return 0; }
    memcpy(buf, d, len < sz ? len : sz);
    if (len < sz) { g_last_error = 122; return 0; }
    return 1;
}

/* VerQueryValueW: walk the block tree ("\\", "\\VarFileInfo\\Translation",
   "\\StringFileInfo\\040904b0\\ProductName"); keys compare case-insensitively. */
static size_t rt_wlen(const uint16_t *s) { size_t n = 0; while (s[n]) n++; return n; }
static uint64_t rt_win_ver_query(const uint8_t *block, const uint16_t *sub, uint64_t *out, uint32_t *out_len) {
    if (!block || !sub || !out) { g_last_error = 87; return 0; }
    const uint8_t *node = block;
    const uint16_t *p = sub;
    for (;;) {
        while (*p == '\\') p++;
        uint16_t nlen = 0, vlen = 0, ty = 0;
        memcpy(&nlen, node, 2); memcpy(&vlen, node + 2, 2); memcpy(&ty, node + 4, 2);
        const uint16_t *key = (const uint16_t*)(const void*)(node + 6);
        size_t klen = rt_wlen(key);
        size_t voff = ((6 + 2 * (klen + 1)) + 3) & ~(size_t)3;
        if (!*p) {
            *out = (uint64_t)(uintptr_t)(node + voff);
            if (out_len) *out_len = vlen;
            if (!vlen) { g_last_error = 1813; return 0; }
            return 1;
        }
        const uint16_t *seg_end = p;
        while (*seg_end && *seg_end != '\\') seg_end++;
        size_t vbytes = ty == 1 ? (size_t)vlen * 2 : vlen;
        size_t coff = (voff + vbytes + 3) & ~(size_t)3;
        bool found = false;
        while (coff + 6 <= nlen) {
            const uint8_t *child = node + coff;
            uint16_t clen = 0; memcpy(&clen, child, 2);
            if (clen == 0) break;
            const uint16_t *ckey = (const uint16_t*)(const void*)(child + 6);
            size_t n = (size_t)(seg_end - p), j;
            for (j = 0; j < n; j++) {
                uint16_t a = ckey[j], b = p[j];
                if (a < 128) a = (uint16_t)tolower(a);
                if (b < 128) b = (uint16_t)tolower(b);
                if (a != b || !ckey[j]) break;
            }
            if (j == n && ckey[n] == 0) { node = child; found = true; break; }
            coff = (coff + clen + 3) & ~(size_t)3;
        }
        if (!found) { g_last_error = 1813; return 0; }
        p = seg_end;
    }
}

/* --- Local and Global memory: handles are the block pointers (GMEM_MOVEABLE blocks never move) --- */
static uint64_t rt_win_global_alloc(uint32_t flags, size_t size) {
    return rt_win_heap_alloc((flags & 0x40u) ? 8u : 0u, size); /* GMEM_ZEROINIT / LMEM_ZEROINIT */
}
static uint64_t rt_win_global_realloc(void *h, size_t size, uint32_t flags) {
    if (!h) { g_last_error = 6; return 0; }
    if (flags & 0x80u) return (uint64_t)(uintptr_t)h; /* GMEM_MODIFY: only the flags change */
    return rt_win_heap_realloc((flags & 0x40u) ? 8u : 0u, h, size);
}

/* --- Atoms: strings to 16-bit values from 0xC000; "#n" and values below 0xC000 are integers --- */
typedef struct { char name[256]; uint16_t refs; } RtAtom;
static RtAtom g_atoms[0x4000];
static pthread_mutex_t g_atom_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t rt_win_atom(const char *name, int op) { /* op 0 add, 1 find */
    if (!name) { g_last_error = 87; return 0; }
    if ((uintptr_t)name < 0xC000) return (uint64_t)(uintptr_t)name;
    if (name[0] == '#') { unsigned long v = strtoul(name + 1, NULL, 10); if (v == 0 || v >= 0xC000) { g_last_error = 87; return 0; } return v; }
    pthread_mutex_lock(&g_atom_mu);
    int free_slot = -1;
    for (int i = 0; i < 0x4000; i++) {
        if (g_atoms[i].refs && strcasecmp(g_atoms[i].name, name) == 0) {
            if (op == 0) g_atoms[i].refs++;
            pthread_mutex_unlock(&g_atom_mu);
            return 0xC000u + (unsigned)i;
        }
        if (!g_atoms[i].refs && free_slot < 0) free_slot = i;
    }
    if (op == 1 || free_slot < 0 || strlen(name) > 255) { pthread_mutex_unlock(&g_atom_mu); g_last_error = op == 1 ? 2u : 8u; return 0; }
    snprintf(g_atoms[free_slot].name, sizeof(g_atoms[0].name), "%s", name);
    g_atoms[free_slot].refs = 1;
    pthread_mutex_unlock(&g_atom_mu);
    return 0xC000u + (unsigned)free_slot;
}
static uint64_t rt_win_delete_atom(uint16_t atom) {
    if (atom < 0xC000) return 0;
    pthread_mutex_lock(&g_atom_mu);
    RtAtom *a = &g_atoms[atom - 0xC000];
    if (!a->refs) { pthread_mutex_unlock(&g_atom_mu); g_last_error = 6; return atom; }
    a->refs--;
    pthread_mutex_unlock(&g_atom_mu);
    return 0;
}
static uint64_t rt_win_atom_name(uint16_t atom, void *buf, int32_t cap, bool wide) {
    char name[260];
    if (atom < 0xC000) snprintf(name, sizeof(name), "#%u", atom);
    else {
        pthread_mutex_lock(&g_atom_mu);
        bool ok = g_atoms[atom - 0xC000].refs != 0;
        if (ok) snprintf(name, sizeof(name), "%s", g_atoms[atom - 0xC000].name);
        pthread_mutex_unlock(&g_atom_mu);
        if (!ok) { g_last_error = 6; return 0; }
    }
    if (cap <= 0 || !buf) { g_last_error = 122; return 0; }
    uint64_t r = rt_return_str(name, (uint32_t)cap, buf, wide);
    if (r >= (uint64_t)cap) { g_last_error = 122; return 0; }
    return r;
}

/* --- INI files (Get/WritePrivateProfile*) --- */
typedef struct { char *text; bool utf16; bool bom8; } RtIni;

static bool rt_ini_load(const char *win_path, RtIni *ini, char *host, size_t host_cap) {
    ini->text = NULL; ini->utf16 = false; ini->bom8 = false;
    char path[2048];
    if (!strchr(win_path, '\\') && !strchr(win_path, '/') && !strchr(win_path, ':')) snprintf(path, sizeof(path), "C:\\usr\\%s", win_path);
    else snprintf(path, sizeof(path), "%s", win_path);
    if (!rt_map_win_path(path, host, host_cap)) return false;
    FILE *f = fopen(host, "rb");
    if (!f) { ini->text = strdup(""); return ini->text != NULL; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *raw = (uint8_t*)malloc((size_t)(n > 0 ? n : 0) + 2);
    size_t got = raw ? fread(raw, 1, (size_t)(n > 0 ? n : 0), f) : 0;
    fclose(f);
    if (!raw) return false;
    raw[got] = 0; raw[got + 1] = 0;
    if (got >= 2 && raw[0] == 0xFF && raw[1] == 0xFE) {
        ini->utf16 = true;
        size_t nch = (got - 2) / 2;
        uint16_t *w = (uint16_t*)calloc(nch + 1, 2);
        if (!w) { free(raw); return false; }
        memcpy(w, raw + 2, nch * 2);
        ini->text = (char*)malloc(nch * 3 + 1);
        if (ini->text) { size_t l = 0; rt_utf16_to_utf8_n(w, (int)nch, ini->text, nch * 3 + 1, &l); ini->text[l] = '\0'; }
        free(w); free(raw);
        return ini->text != NULL;
    }
    if (got >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF) { ini->bom8 = true; ini->text = strdup((char*)raw + 3); free(raw); return ini->text != NULL; }
    ini->text = (char*)raw;
    return true;
}

static bool rt_ini_save(const char *host, const RtIni *ini) {
    FILE *f = fopen(host, "wb");
    if (!f) { g_last_error = rt_errno_to_win32(errno); return false; }
    bool ok = true;
    if (ini->utf16) {
        size_t n = rt_utf8_to_utf16_n(ini->text, -1, NULL, 0);
        uint16_t *w = (uint16_t*)malloc(n * 2);
        if (!w) { fclose(f); return false; }
        rt_utf8_to_utf16_n(ini->text, -1, w, n);
        ok = fwrite("\xFF\xFE", 1, 2, f) == 2 && fwrite(w, 2, n - 1, f) == n - 1;
        free(w);
    } else {
        if (ini->bom8) ok = fwrite("\xEF\xBB\xBF", 1, 3, f) == 3;
        size_t l = strlen(ini->text);
        ok = ok && fwrite(ini->text, 1, l, f) == l;
    }
    if (fclose(f) != 0) ok = false;
    if (!ok) g_last_error = 112;
    return ok;
}

/* Lines: returns pointers to the start of each line; trims for comparisons happen in callers. */
static void rt_ini_trim(const char *s, size_t n, const char **out, size_t *out_n) {
    while (n && (*s == ' ' || *s == '\t')) { s++; n--; }
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r')) n--;
    *out = s; *out_n = n;
}

/* Find a section's body [start, end) in text; returns false if missing. */
static bool rt_ini_section(const char *text, const char *section, size_t *hdr, size_t *start, size_t *end) {
    size_t i = 0, len = strlen(text);
    bool in = false;
    while (i <= len) {
        size_t e = i; while (e < len && text[e] != '\n') e++;
        const char *t; size_t tn;
        rt_ini_trim(text + i, e - i, &t, &tn);
        if (tn >= 2 && t[0] == '[') {
            if (in) { *end = i; return true; }
            const char *close = memchr(t, ']', tn);
            if (close) {
                const char *nm; size_t nn;
                rt_ini_trim(t + 1, (size_t)(close - t - 1), &nm, &nn);
                if (nn == strlen(section) && strncasecmp(nm, section, nn) == 0) { in = true; *hdr = i; *start = e < len ? e + 1 : e; }
            }
        }
        if (e >= len) break;
        i = e + 1;
    }
    if (in) { *end = len; return true; }
    return false;
}

static uint64_t rt_ini_copy_out(const char *s, size_t n, void *buf, uint32_t size, bool wide, bool multi) {
    /* Truncation keeps size - 1 characters (size - 2 for double-null lists). */
    if (!buf || size == 0) return 0;
    char tmp[65536];
    size_t keep = n < sizeof(tmp) - 2 ? n : sizeof(tmp) - 2;
    memcpy(tmp, s, keep);
    size_t limit = multi ? (size >= 2 ? size - 2 : 0) : size - 1;
    if (wide) {
        /* Count UTF-16 units: convert to a temporary buffer piecewise. */
        uint16_t *w = (uint16_t*)calloc(keep + 2, 2);
        if (!w) return 0;
        size_t units = 0;
        for (size_t i = 0; i < keep; ) {
            size_t j = i; while (j < keep && tmp[j]) j++;
            char save = tmp[j]; tmp[j] = '\0';
            units += rt_utf8_to_utf16_n(tmp + i, -1, w + units, keep + 2 - units) - 1;
            tmp[j] = save;
            if (j < keep) w[units++] = 0;
            i = j + 1;
        }
        size_t out_n = units > limit ? limit : units;
        memcpy(buf, w, out_n * 2);
        ((uint16_t*)buf)[out_n] = 0;
        if (multi && size >= 2) ((uint16_t*)buf)[out_n + 1] = 0;
        free(w);
        return out_n;
    }
    size_t out_n = keep > limit ? limit : keep;
    memcpy(buf, tmp, out_n);
    ((char*)buf)[out_n] = '\0';
    if (multi && size >= 2) ((char*)buf)[out_n + 1] = '\0';
    return out_n;
}

static uint64_t rt_win_ini_get(const char *section, const char *key, const char *def, void *buf, uint32_t size, const char *file, bool wide) {
    if (!file) file = "win.ini";
    RtIni ini; char host[2048];
    if (!rt_ini_load(file, &ini, host, sizeof(host))) return 0;
    char list[65536]; size_t ln = 0;
    uint64_t r = 0;
    if (!section) { /* every section name */
        const char *t = ini.text; size_t len = strlen(t), i = 0;
        while (i < len) {
            size_t e = i; while (e < len && t[e] != '\n') e++;
            const char *s; size_t sn; rt_ini_trim(t + i, e - i, &s, &sn);
            const char *close = sn > 1 && s[0] == '[' ? memchr(s, ']', sn) : NULL;
            if (close) { const char *nm; size_t nn; rt_ini_trim(s + 1, (size_t)(close - s - 1), &nm, &nn); if (ln + nn + 2 < sizeof(list)) { memcpy(list + ln, nm, nn); ln += nn; list[ln++] = '\0'; } }
            i = e + 1;
        }
        r = rt_ini_copy_out(list, ln, buf, size, wide, true);
        free(ini.text);
        return r;
    }
    size_t hdr, st, en;
    bool have = rt_ini_section(ini.text, section, &hdr, &st, &en);
    if (have) {
        size_t i = st;
        while (i < en) {
            size_t e = i; while (e < en && ini.text[e] != '\n') e++;
            const char *s; size_t sn; rt_ini_trim(ini.text + i, e - i, &s, &sn);
            const char *eq = sn && s[0] != ';' ? memchr(s, '=', sn) : NULL;
            if (eq) {
                const char *k; size_t kn; rt_ini_trim(s, (size_t)(eq - s), &k, &kn);
                const char *v; size_t vn; rt_ini_trim(eq + 1, sn - (size_t)(eq + 1 - s), &v, &vn);
                if (!key) { if (ln + kn + 2 < sizeof(list)) { memcpy(list + ln, k, kn); ln += kn; list[ln++] = '\0'; } }
                else if (kn == strlen(key) && strncasecmp(k, key, kn) == 0) {
                    if (vn >= 2 && ((v[0] == '"' && v[vn - 1] == '"') || (v[0] == '\'' && v[vn - 1] == '\''))) { v++; vn -= 2; }
                    r = rt_ini_copy_out(v, vn, buf, size, wide, false);
                    free(ini.text);
                    return r;
                }
            }
            i = e + 1;
        }
    }
    free(ini.text);
    if (!key && have) return rt_ini_copy_out(list, ln, buf, size, wide, true);
    const char *d = def ? def : "";
    size_t dn = strlen(d);
    while (dn && d[dn - 1] == ' ') dn--;
    g_last_error = 2;
    return rt_ini_copy_out(d, dn, buf, size, wide, false);
}

/* Set (value), delete a key (value NULL) or delete a section (key NULL); section_body replaces a
   whole section ("k=v\0k=v\0\0"). */
static uint64_t rt_win_ini_write(const char *section, const char *key, const char *value, const char *section_body, const char *file) {
    if (!section) { g_last_error = 87; return 0; }
    if (!file) file = "win.ini";
    RtIni ini; char host[2048];
    if (!rt_ini_load(file, &ini, host, sizeof(host))) return 0;
    size_t len = strlen(ini.text);
    size_t cap = len + 4096 + (value ? strlen(value) : 0) + (key ? strlen(key) : 0) + strlen(section);
    if (section_body) { for (const char *p = section_body; *p; p += strlen(p) + 1) cap += strlen(p) + 2; }
    char *out = (char*)malloc(cap);
    if (!out) { free(ini.text); g_last_error = 8; return 0; }
    size_t o = 0;
    size_t hdr, st, en;
    bool have = rt_ini_section(ini.text, section, &hdr, &st, &en);
    const char *nl = strstr(ini.text, "\r\n") ? "\r\n" : (len ? "\n" : "\r\n");
    #define RT_ADD(s, n) do { memcpy(out + o, (s), (n)); o += (n); } while (0)
    if (!have) {
        RT_ADD(ini.text, len);
        if (!key && !section_body) { free(out); free(ini.text); return 1; } /* deleting a missing section */
        if (key && !value) { free(out); free(ini.text); return 1; }
        if (o && out[o - 1] != '\n') RT_ADD(nl, strlen(nl));
        RT_ADD("[", 1); RT_ADD(section, strlen(section)); RT_ADD("]", 1); RT_ADD(nl, strlen(nl));
        if (section_body) { for (const char *p = section_body; *p; p += strlen(p) + 1) { RT_ADD(p, strlen(p)); RT_ADD(nl, strlen(nl)); } }
        else { RT_ADD(key, strlen(key)); RT_ADD("=", 1); RT_ADD(value, strlen(value)); RT_ADD(nl, strlen(nl)); }
    } else if (!key && !section_body) {
        RT_ADD(ini.text, hdr); RT_ADD(ini.text + en, len - en);
    } else {
        RT_ADD(ini.text, st);
        bool done = false;
        if (section_body) {
            for (const char *p = section_body; *p; p += strlen(p) + 1) { RT_ADD(p, strlen(p)); RT_ADD(nl, strlen(nl)); }
            done = true;
        } else {
            size_t i = st, last_entry_end = st;
            while (i < en) {
                size_t e = i; while (e < en && ini.text[e] != '\n') e++;
                size_t line_end = e < en ? e + 1 : e;
                const char *s; size_t sn; rt_ini_trim(ini.text + i, e - i, &s, &sn);
                const char *eq = sn && s[0] != ';' ? memchr(s, '=', sn) : NULL;
                bool match = false;
                if (eq) { const char *k; size_t kn; rt_ini_trim(s, (size_t)(eq - s), &k, &kn); match = kn == strlen(key) && strncasecmp(k, key, kn) == 0; }
                if (match && !done) {
                    if (value) { RT_ADD(key, strlen(key)); RT_ADD("=", 1); RT_ADD(value, strlen(value)); RT_ADD(nl, strlen(nl)); }
                    done = true;
                } else {
                    RT_ADD(ini.text + i, line_end - i);
                }
                if (sn) last_entry_end = o;
                i = line_end;
            }
            if (!done && value) {
                /* New keys go after the section's last entry, before blank lines. */
                size_t tail = o - last_entry_end;
                char *keep_tail = (char*)malloc(tail + 1);
                if (keep_tail) memcpy(keep_tail, out + last_entry_end, tail);
                o = last_entry_end;
                if (o && out[o - 1] != '\n') RT_ADD(nl, strlen(nl));
                RT_ADD(key, strlen(key)); RT_ADD("=", 1); RT_ADD(value, strlen(value)); RT_ADD(nl, strlen(nl));
                if (keep_tail) { RT_ADD(keep_tail, tail); free(keep_tail); }
            }
            done = true;
        }
        (void)done;
        if (!section_body) {} else {}
        RT_ADD(ini.text + en, len - en);
    }
    #undef RT_ADD
    out[o] = '\0';
    free(ini.text);
    ini.text = out;
    bool ok = rt_ini_save(host, &ini);
    free(out);
    return ok ? 1 : 0;
}

/* --- ntdll --- */
static uint32_t rt_errno_to_ntstatus(int e) {
    switch (e) {
    case EBADF: return 0xC0000008u;   /* STATUS_INVALID_HANDLE */
    case EACCES: case EPERM: return 0xC0000022u;
    case ENOENT: return 0xC0000034u;  /* STATUS_OBJECT_NAME_NOT_FOUND */
    case ENOSPC: return 0xC000007Fu;  /* STATUS_DISK_FULL */
    case EINVAL: return 0xC000000Du;
    case EPIPE: case ECONNRESET: return 0xC000014Bu; /* STATUS_PIPE_BROKEN */
    case EISDIR: return 0xC00000BAu;  /* STATUS_FILE_IS_A_DIRECTORY */
    case ENOMEM: return 0xC0000017u;
    default: return 0xC0000001u;      /* STATUS_UNSUCCESSFUL */
    }
}

static uint32_t rt_nt_status_to_dos(uint32_t st) {
    switch (st) {
    case 0: return 0;
    case 0x103u: return 997; case 0x102u: return 258;
    case 0x80000005u: return 234; case 0x80000006u: return 18; /* NO_MORE_FILES */
    case 0xC0000001u: return 31; case 0xC0000002u: return 1; case 0xC0000005u: return 998;
    case 0xC0000008u: return 6; case 0xC000000Du: return 87; case 0xC000000Fu: return 2;
    case 0xC0000011u: return 38; case 0xC0000017u: return 8; case 0xC0000022u: return 5;
    case 0xC0000023u: return 122; case 0xC0000033u: return 123; case 0xC0000034u: return 2;
    case 0xC0000035u: return 183; case 0xC000003Au: return 3; case 0xC0000043u: return 32;
    case 0xC0000054u: return 33; case 0xC000007Fu: return 112; case 0xC00000BAu: return 5;
    case 0xC00000BBu: return 50; case 0xC0000101u: return 145; case 0xC0000103u: return 267;
    case 0xC0000120u: return 995; case 0xC000014Bu: return 109; case 0xC0000135u: return 126;
    case 0xC0000139u: return 127; case 0xC0000061u: return 1314;
    default: return 317; /* ERROR_MR_MID_NOT_FOUND */
    }
}

/* FILE_WRITE_TO_END_OF_FILE: the end is found and written in one step, so two handles appending
   at once both keep their data. The write goes through a second descriptor of the same file
   opened with O_APPEND, which leaves the handle's own flags (and its offset writes) alone; the
   handle's position then moves to the end, as after any synchronous write. A file that can't be
   reopened (a pipe, or one renamed in the meantime) falls back to seeking to the end. */
static ssize_t rt_nt_append(int fd, const void *buf, uint32_t len) {
    struct stat sb, ab;
    int afd = -1;
    if (fstat(fd, &sb) == 0 && S_ISREG(sb.st_mode)) {
#ifdef __APPLE__
        char p[MAXPATHLEN];
        if (fcntl(fd, F_GETPATH, p) != -1) afd = open(p, O_WRONLY | O_APPEND | O_CLOEXEC);
#else
        char p[64];
        snprintf(p, sizeof(p), "/proc/self/fd/%d", fd);
        afd = open(p, O_WRONLY | O_APPEND | O_CLOEXEC);
#endif
        if (afd >= 0 && (fstat(afd, &ab) != 0 || ab.st_dev != sb.st_dev || ab.st_ino != sb.st_ino)) { close(afd); afd = -1; }
    }
    if (afd < 0) return (lseek(fd, 0, SEEK_END) < 0 && errno != ESPIPE) ? -1 : write(fd, buf, len);
    ssize_t n = write(afd, buf, len);
    int e = errno;
    close(afd);
    if (n >= 0) lseek(fd, 0, SEEK_END);
    errno = e;
    return n;
}

/* NtReadFile / NtWriteFile, completed synchronously: IO_STATUS_BLOCK {status, information}. */
static uint32_t rt_nt_rw(uint64_t h, uint64_t ev, uint8_t *iosb, void *buf, uint32_t len, const int64_t *off, bool is_write) {
    int fd = rt_handle_to_fd(h);
    if (fd < 0) return 0xC0000008u;
    ssize_t n;
    bool use_off = off && *off >= 0;
    if (is_write) {
        if (off && *off == -1) n = rt_nt_append(fd, buf, len); /* FILE_WRITE_TO_END_OF_FILE */
        else n = use_off ? pwrite(fd, buf, len, (off_t)*off) : write(fd, buf, len);
    } else {
        n = use_off ? pread(fd, buf, len, (off_t)*off) : read(fd, buf, len);
        if (n < 0 && errno == ESPIPE) n = read(fd, buf, len);
    }
    uint32_t st;
    if (n < 0) st = rt_errno_to_ntstatus(errno);
    else if (!is_write && n == 0 && len > 0) {
        struct stat sb;
        bool is_pipe = rt_is_win_pipe(fd) || (fstat(fd, &sb) == 0 && (S_ISFIFO(sb.st_mode) || S_ISSOCK(sb.st_mode)));
        st = is_pipe ? 0xC000014Bu : 0xC0000011u; /* PIPE_BROKEN : END_OF_FILE */
    } else st = 0;
    if (iosb) {
        uint64_t sv = st, info = n > 0 ? (uint64_t)n : 0;
        memcpy(iosb, &sv, 8); memcpy(iosb + 8, &info, 8);
    }
    if (ev) rt_win_event_op(ev, 0);
    return st;
}

/* NtQueryInformationFile. Only FileModeInformation (16): FILE_SYNCHRONOUS_IO_NONALERT for a
   handle opened without FILE_FLAG_OVERLAPPED. Other classes fail with STATUS_INVALID_INFO_CLASS. */
static uint32_t rt_nt_query_information_file(uint64_t h, uint8_t *iosb, uint8_t *buf, uint32_t len, uint32_t cls) {
    if (cls != 16u) return 0xC0000003u;
    int fd = rt_handle_to_fd(h);
    if (fd < 0) return 0xC0000008u; /* STATUS_INVALID_HANDLE */
    if (!buf || len < 4) return 0xC0000004u; /* STATUS_INFO_LENGTH_MISMATCH */
    uint32_t mode = g_rt_fd_async_hook && g_rt_fd_async_hook(fd) ? 0u : 0x20u;
    memcpy(buf, &mode, 4);
    if (iosb) { uint64_t st = 0, info = 4; memcpy(iosb, &st, 8); memcpy(iosb + 8, &info, 8); }
    return 0;
}

static uint32_t g_wer_flags = 0, g_priority_boost_off = 0;

/* GetSystemTimes: the time all CPUs spent idle, in the kernel (which on Windows includes the
   idle time) and in user mode, as FILETIME durations. */
static uint64_t rt_win_get_system_times(uint64_t *idle, uint64_t *kernel, uint64_t *user) {
    uint64_t t_user = 0, t_sys = 0, t_idle = 0, hz = 100;
#ifdef __APPLE__
    host_cpu_load_info_data_t li;
    mach_msg_type_number_t cnt = HOST_CPU_LOAD_INFO_COUNT;
    mach_port_t host = mach_host_self();
    kern_return_t kr = host_statistics(host, HOST_CPU_LOAD_INFO, (host_info_t)&li, &cnt);
    mach_port_deallocate(mach_task_self(), host);
    if (kr != KERN_SUCCESS) { g_last_error = 31; return 0; }
    t_user = (uint64_t)li.cpu_ticks[CPU_STATE_USER] + li.cpu_ticks[CPU_STATE_NICE];
    t_sys = li.cpu_ticks[CPU_STATE_SYSTEM];
    t_idle = li.cpu_ticks[CPU_STATE_IDLE];
#else
    FILE *f = fopen("/proc/stat", "r");
    unsigned long long u = 0, n = 0, sy = 0, id = 0, io = 0, irq = 0, sirq = 0;
    int got = f ? fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu", &u, &n, &sy, &id, &io, &irq, &sirq) : 0;
    if (f) fclose(f);
    if (got < 4) { g_last_error = 31; return 0; }
    t_user = u + n; t_sys = sy + irq + sirq; t_idle = id + io;
    long tck = sysconf(_SC_CLK_TCK);
    if (tck > 0) hz = (uint64_t)tck;
#endif
    if (idle) *idle = t_idle * 10000000ULL / hz;
    if (kernel) *kernel = (t_sys + t_idle) * 10000000ULL / hz;
    if (user) *user = t_user * 10000000ULL / hz;
    return 1;
}

/* RaiseFailFastException: the process ends at once with the exception code, running no
   exception handlers and no exit routines, as Windows does. */
static void rt_win_raise_fail_fast(const uint8_t *record) {
    uint32_t code = 0xC0000602u; /* STATUS_FAIL_FAST_EXCEPTION */
    if (record) memcpy(&code, record, 4);
    fprintf(stderr, "[rosettost] fail fast: exception 0x%08X\n", code);
    fflush(stderr);
    rt_run_exit_hook(); /* puts the terminal back; no guest exit routine runs */
    _exit((int)code);
}

/* The processors of group 0, the only group: at most 64, as many as a Windows group holds.
   GetActiveProcessorCount reports the same number. */
static int rt_group_cpus(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)(n > 64 ? 64 : n) : 1;
}
"##;

pub const GLUE_LOCALE_EXT_C: &str = r##"
/* --- Code pages: UTF-8 for CP_ACP, CP_OEMCP and CP_THREAD_ACP (GetACP reports 65001 on the
   Mac), tables for 1252 and 437, Latin-1 and ASCII. --- */
static const uint16_t g_cp1252_hi[32] = {
    0x20AC, 0xFFFF, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0xFFFF, 0x017D, 0xFFFF,
    0xFFFF, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0xFFFF, 0x017E, 0x0178 };
static const uint16_t g_cp437_hi[128] = {
    0x00C7,0x00FC,0x00E9,0x00E2,0x00E4,0x00E0,0x00E5,0x00E7,0x00EA,0x00EB,0x00E8,0x00EF,0x00EE,0x00EC,0x00C4,0x00C5,
    0x00C9,0x00E6,0x00C6,0x00F4,0x00F6,0x00F2,0x00FB,0x00F9,0x00FF,0x00D6,0x00DC,0x00A2,0x00A3,0x00A5,0x20A7,0x0192,
    0x00E1,0x00ED,0x00F3,0x00FA,0x00F1,0x00D1,0x00AA,0x00BA,0x00BF,0x2310,0x00AC,0x00BD,0x00BC,0x00A1,0x00AB,0x00BB,
    0x2591,0x2592,0x2593,0x2502,0x2524,0x2561,0x2562,0x2556,0x2555,0x2563,0x2551,0x2557,0x255D,0x255C,0x255B,0x2510,
    0x2514,0x2534,0x252C,0x251C,0x2500,0x253C,0x255E,0x255F,0x255A,0x2554,0x2569,0x2566,0x2560,0x2550,0x256C,0x2567,
    0x2568,0x2564,0x2565,0x2559,0x2558,0x2552,0x2553,0x256B,0x256A,0x2518,0x250C,0x2588,0x2584,0x258C,0x2590,0x2580,
    0x03B1,0x00DF,0x0393,0x03C0,0x03A3,0x03C3,0x00B5,0x03C4,0x03A6,0x0398,0x03A9,0x03B4,0x221E,0x03C6,0x03B5,0x2229,
    0x2261,0x00B1,0x2265,0x2264,0x2320,0x2321,0x00F7,0x2248,0x00B0,0x2219,0x00B7,0x221A,0x207F,0x00B2,0x25A0,0x00A0 };

/* 0: UTF-8, 1: a single-byte table, -1: unsupported. */
static int rt_cp_kind(uint32_t cp) {
    switch (cp) {
    case 0: case 1: case 2: case 3: case 65001: return 0;
    case 1252: case 437: case 28591: case 20127: return 1;
    default: return -1;
    }
}

static uint16_t rt_sb_to_u(uint32_t cp, uint8_t b) {
    if (b < 0x80) return b;
    if (cp == 20127) return 0xFFFF;
    if (cp == 28591) return b;
    if (cp == 437) return g_cp437_hi[b - 0x80];
    if (b < 0xA0) return g_cp1252_hi[b - 0x80];
    return b;
}

static int rt_u_to_sb(uint32_t cp, uint16_t u) {
    if (u < 0x80) return u;
    for (int b = 0x80; b < 0x100; b++) if (rt_sb_to_u(cp, (uint8_t)b) == u) return b;
    return -1;
}

static bool rt_valid_utf8(const char *s, int n) {
    const uint8_t *p = (const uint8_t*)s;
    for (int i = 0; i < n; ) {
        uint8_t c = p[i];
        int len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
        if (!len || i + len > n || (len == 2 && c < 0xC2) || (len == 4 && c > 0xF4)) return false;
        uint32_t cp = len == 1 ? c : len == 2 ? (c & 0x1Fu) : len == 3 ? (c & 0x0Fu) : (c & 0x07u);
        for (int k = 1; k < len; k++) {
            if ((p[i + k] & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (p[i + k] & 0x3Fu);
        }
        /* Overlong forms, UTF-16 surrogates and values past U+10FFFF are not characters. */
        if ((len == 3 && cp < 0x800) || (len == 4 && (cp < 0x10000 || cp > 0x10FFFF)) || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
        i += len;
    }
    return true;
}

static uint64_t rt_win_mb_to_wc_cp(uint32_t cp, uint32_t flags, const char *src, int32_t slen, uint16_t *dst, int32_t dlen) {
    int kind = rt_cp_kind(cp);
    if (!src || slen == 0 || dlen < 0 || kind < 0) { g_last_error = kind < 0 ? 87u : 87u; return 0; }
    int n = slen < 0 ? (int)strlen(src) + 1 : slen;
    if (kind == 0) {
        if ((flags & 8u) && !rt_valid_utf8(src, n)) { g_last_error = 1113; return 0; } /* ERROR_NO_UNICODE_TRANSLATION */
        size_t need = rt_utf8_to_utf16_n(src, n, NULL, 0);
        if (dlen == 0) return need;
        if ((size_t)dlen < need) { g_last_error = 122; return 0; }
        rt_utf8_to_utf16_n(src, n, dst, (size_t)dlen);
        return need;
    }
    if (dlen == 0) return (uint64_t)n;
    if (dlen < n) { g_last_error = 122; return 0; }
    for (int i = 0; i < n; i++) {
        uint16_t u = rt_sb_to_u(cp, (uint8_t)src[i]);
        if (u == 0xFFFF) { if (flags & 8u) { g_last_error = 1113; return 0; } u = (uint8_t)src[i]; }
        dst[i] = u;
    }
    return (uint64_t)n;
}

static uint64_t rt_win_wc_to_mb_cp(uint32_t cp, const uint16_t *src, int32_t slen, char *dst, int32_t dlen, const char *def_char, uint32_t *used_def) {
    int kind = rt_cp_kind(cp);
    if (!src || slen == 0 || dlen < 0 || kind < 0) { g_last_error = 87; return 0; }
    int n = slen; if (n < 0) { n = 0; while (src[n]) n++; n++; }
    if (kind == 0) {
        /* Windows rejects a default character for CP_UTF8 and CP_UTF7 themselves. CP_ACP and
           CP_OEMCP are single-byte code pages there, so callers pass one; here they are UTF-8,
           which never needs it. */
        if ((cp == 65001u || cp == 65000u) && (def_char || used_def)) { g_last_error = 87; return 0; }
        if (used_def) *used_def = 0;
        size_t cap = (size_t)n * 3 + 4, ul = 0;
        char *tmp = (char*)malloc(cap);
        if (!tmp) { g_last_error = 8; return 0; }
        rt_utf16_to_utf8_n(src, n, tmp, cap, &ul);
        if (dlen == 0) { free(tmp); return ul; }
        if ((size_t)dlen < ul) { free(tmp); g_last_error = 122; return 0; }
        memcpy(dst, tmp, ul); free(tmp);
        return ul;
    }
    if (dlen != 0 && dlen < n) { g_last_error = 122; return 0; }
    bool used = false;
    for (int i = 0; i < n; i++) {
        int b = rt_u_to_sb(cp, src[i]);
        if (b < 0) { used = true; b = def_char ? (uint8_t)*def_char : '?'; }
        if (dlen) dst[i] = (char)b;
    }
    if (used_def) *used_def = used ? 1 : 0;
    return (uint64_t)n;
}

static uint64_t rt_win_get_cp_info_ex(uint32_t cp, uint8_t *info, bool wide) {
    int kind = rt_cp_kind(cp);
    if (!info || kind < 0) { g_last_error = 87; return 0; }
    uint32_t real = (cp <= 3) ? 65001u : cp;
    memset(info, 0, wide ? 544 : 288);
    uint32_t maxc = kind == 0 ? 4u : 1u;
    memcpy(info, &maxc, 4);
    info[4] = '?';
    uint16_t uni = '?';
    memcpy(info + 18, &uni, 2);
    memcpy(info + 20, &real, 4);
    char name[64];
    snprintf(name, sizeof(name), "%u (%s)", real, real == 65001 ? "UTF-8" : real == 1252 ? "ANSI - Latin I" : real == 437 ? "OEM - United States" : real == 28591 ? "ISO 8859-1 Latin I" : "US-ASCII");
    if (wide) rt_utf8_to_utf16_n(name, -1, (uint16_t*)(void*)(info + 24), 260); else snprintf((char*)info + 24, 260, "%s", name);
    return 1;
}

/* --- Locale data: en-US. shortcut: the Mac's own locale is not consulted; read it through
   CFLocale when apps need localized formats. --- */
static const char *g_day_names[7] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
static const char *g_month_names[12] = { "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December" };

static const char *rt_locale_value(uint32_t lctype, char *tmp, size_t cap) {
    uint32_t t = lctype & 0x0FFFFFFFu & ~0x80000000u;
    if (t >= 0x2A && t <= 0x30) return g_day_names[(t - 0x2A + 1) % 7];               /* SDAYNAME1 = Monday */
    if (t >= 0x31 && t <= 0x37) { snprintf(tmp, cap, "%.3s", g_day_names[(t - 0x31 + 1) % 7]); return tmp; }
    if (t >= 0x38 && t <= 0x43) return g_month_names[t - 0x38];
    if (t >= 0x44 && t <= 0x4F) { snprintf(tmp, cap, "%.3s", g_month_names[t - 0x44]); return tmp; }
    switch (t) {
    case 0x01: return "0409";      /* LOCALE_ILANGUAGE */
    case 0x02: return "English (United States)";
    case 0x03: return "ENU";
    case 0x04: return "English";
    case 0x05: return "1";         /* ICOUNTRY */
    case 0x06: return "United States";
    case 0x07: return "USA";
    case 0x08: return "United States";
    case 0x09: return "0409";      /* IDEFAULTLANGUAGE */
    case 0x0A: return "1";
    case 0x0B: return "65001";     /* IDEFAULTCODEPAGE (OEM) */
    case 0x0C: return ",";         /* SLIST */
    case 0x0D: return "1";         /* IMEASURE: U.S. */
    case 0x0E: return ".";         /* SDECIMAL */
    case 0x0F: return ",";         /* STHOUSAND */
    case 0x10: return "3;0";       /* SGROUPING */
    case 0x11: return "2";         /* IDIGITS */
    case 0x12: return "1";         /* ILZERO */
    case 0x13: return "0123456789";
    case 0x14: return "$";         /* SCURRENCY */
    case 0x15: return "USD";       /* SINTLSYMBOL */
    case 0x16: return ".";
    case 0x17: return ",";
    case 0x18: return "3;0";
    case 0x19: return "2";
    case 0x1A: return "2";
    case 0x1B: return "0";         /* ICURRENCY */
    case 0x1C: return "0";         /* INEGCURR */
    case 0x1D: return "/";         /* SDATE */
    case 0x1E: return ":";         /* STIME */
    case 0x1F: return "M/d/yyyy";  /* SSHORTDATE */
    case 0x20: return "dddd, MMMM d, yyyy"; /* SLONGDATE */
    case 0x21: return "0";         /* IDATE */
    case 0x22: return "0";
    case 0x23: return "0";         /* ITIME: 12 hour */
    case 0x25: return "0";
    case 0x28: return "AM";        /* S1159 */
    case 0x29: return "PM";        /* S2359 */
    case 0x1001: return "English";          /* SENGLISHLANGUAGENAME */
    case 0x1002: return "United States";    /* SENGLISHCOUNTRYNAME */
    case 0x1003: return "h:mm:ss tt";       /* STIMEFORMAT */
    case 0x1004: return "65001";            /* IDEFAULTANSICODEPAGE */
    case 0x1005: return "0";                /* ITIMEMARKPOSN */
    case 0x1006: return "MMMM yyyy";        /* SYEARMONTH */
    case 0x1007: return "US Dollar";        /* SENGCURRNAME */
    case 0x1008: return "US Dollar";        /* SNATIVECURRNAME */
    case 0x1009: return "1";                /* ICALENDARTYPE: Gregorian */
    case 0x100A: return "1";                /* IPAPERSIZE: letter */
    case 0x100B: return "0";                /* IOPTIONALCALENDAR */
    case 0x100C: return "6";                /* IFIRSTDAYOFWEEK: Sunday */
    case 0x100D: return "0";                /* IFIRSTWEEKOFYEAR */
    case 0x1010: return "0";                /* IPOSSIGNPOSN */
    case 0x1011: return "10000";            /* IDEFAULTMACCODEPAGE */
    case 0x1012: return "037";              /* IDEFAULTEBCDICCODEPAGE */
    case 0x1014: return "1";                /* IDIGITSUBSTITUTION: none */
    case 0x0070: return "0";                /* IREADINGLAYOUT: left to right */
    case 0x0079: return "h:mm tt";          /* SSHORTTIME */
    case 0x0050: return "-";       /* SNEGATIVESIGN */
    case 0x0051: return "";        /* SPOSITIVESIGN */
    case 0x0059: return "en";      /* SISO639LANGNAME */
    case 0x005A: return "US";      /* SISO3166CTRYNAME */
    case 0x005B: return "0409";
    case 0x005C: return "en-US";   /* SNAME */
    case 0x0067: return "eng";
    case 0x0068: return "USA";
    case 0x006B: return "en-US";
    case 0x006C: return "Infinity";
    case 0x006D: return "-Infinity";
    case 0x0069: return "NaN";
    case 0x0074: return "Latn;";
    case 0x0078: return "MMMM d";           /* SMONTHDAY */
    default: return NULL;
    }
}

/* GetLocaleInfo(A/W/Ex). LOCALE_RETURN_NUMBER (0x20000000) returns the value as a DWORD. */
static uint64_t rt_win_locale_info(uint32_t lctype, void *buf, int32_t cap, bool wide) {
    char tmp[64];
    const char *v = rt_locale_value(lctype, tmp, sizeof(tmp));
    if (!v) { g_last_error = 1004; return 0; } /* ERROR_INVALID_FLAGS */
    if (lctype & 0x20000000u) {
        uint32_t units = wide ? 2u : 4u;
        if (cap == 0) return units;
        if (!buf || cap < (int32_t)units) { g_last_error = 122; return 0; }
        uint32_t num = (uint32_t)strtoul(v, NULL, (lctype & 0xFFFFu) == 0x01 || (lctype & 0xFFFFu) == 0x09 ? 16 : 10);
        memcpy(buf, &num, 4);
        return units;
    }
    size_t need = wide ? rt_utf8_to_utf16_n(v, -1, NULL, 0) : strlen(v) + 1;
    if (cap == 0) return need;
    if (cap < 0 || !buf || (size_t)cap < need) { g_last_error = 122; return 0; }
    if (wide) rt_utf8_to_utf16_n(v, -1, (uint16_t*)buf, (size_t)cap); else memcpy(buf, v, need);
    return need;
}

/* Date and time pictures (d, dd, ddd, dddd, M.., y.., g; h, hh, H, HH, m, mm, s, ss, t, tt;
   '...' literals). */
static size_t rt_format_picture(const char *pic, const uint16_t st[8], char *out, size_t cap, bool is_time, uint32_t tflags) {
    size_t o = 0;
    #define RT_EMIT(s) do { const char *_s = (s); size_t _n = strlen(_s); if (o + _n < cap) { memcpy(out + o, _s, _n); o += _n; } } while (0)
    for (const char *p = pic; *p; ) {
        char c = *p;
        size_t run = 1; while (p[run] == c) run++;
        char tmp[32];
        if (c == '\'') {
            const char *e = strchr(p + 1, '\'');
            size_t n = e ? (size_t)(e - p - 1) : strlen(p + 1);
            if (o + n < cap) { memcpy(out + o, p + 1, n); o += n; }
            p = e ? e + 1 : p + 1 + n;
            continue;
        }
        if (!is_time && c == 'd') {
            if (run == 1) snprintf(tmp, sizeof(tmp), "%u", st[3]); else if (run == 2) snprintf(tmp, sizeof(tmp), "%02u", st[3]);
            else if (run == 3) snprintf(tmp, sizeof(tmp), "%.3s", g_day_names[st[2] % 7]); else snprintf(tmp, sizeof(tmp), "%s", g_day_names[st[2] % 7]);
            RT_EMIT(tmp);
        } else if (!is_time && c == 'M') {
            uint16_t m = st[1] >= 1 && st[1] <= 12 ? st[1] : 1;
            if (run == 1) snprintf(tmp, sizeof(tmp), "%u", m); else if (run == 2) snprintf(tmp, sizeof(tmp), "%02u", m);
            else if (run == 3) snprintf(tmp, sizeof(tmp), "%.3s", g_month_names[m - 1]); else snprintf(tmp, sizeof(tmp), "%s", g_month_names[m - 1]);
            RT_EMIT(tmp);
        } else if (!is_time && c == 'y') {
            if (run == 1) snprintf(tmp, sizeof(tmp), "%u", st[0] % 100); else if (run == 2) snprintf(tmp, sizeof(tmp), "%02u", st[0] % 100);
            else snprintf(tmp, sizeof(tmp), "%u", st[0]);
            RT_EMIT(tmp);
        } else if (!is_time && c == 'g') {
            RT_EMIT("A.D.");
        } else if (is_time && (c == 'h' || c == 'H')) {
            unsigned h = st[4];
            if (c == 'h' && !(tflags & 8u)) { h %= 12; if (h == 0) h = 12; }
            snprintf(tmp, sizeof(tmp), run >= 2 ? "%02u" : "%u", h);
            RT_EMIT(tmp);
        } else if (is_time && (c == 'm' || c == 's')) {
            /* TIME_NOMINUTESORSECONDS (1) drops both, TIME_NOSECONDS (2) the seconds, each with
               the separator in front of it. */
            if ((c == 'm' && (tflags & 1u)) || (c == 's' && (tflags & 3u))) {
                while (o > 0 && (out[o - 1] == ':' || out[o - 1] == '.')) o--;
                p += run;
                continue;
            }
            snprintf(tmp, sizeof(tmp), run >= 2 ? "%02u" : "%u", c == 'm' ? st[5] : st[6]); RT_EMIT(tmp);
        } else if (is_time && c == 't') {
            if (!(tflags & 4u)) { const char *mk = st[4] < 12 ? "AM" : "PM"; snprintf(tmp, sizeof(tmp), "%.*s", run >= 2 ? 2 : 1, mk); RT_EMIT(tmp); }
        } else {
            if (o + run < cap) { memcpy(out + o, p, run); o += run; }
        }
        p += run;
    }
    #undef RT_EMIT
    out[o] = '\0';
    return o;
}

static uint64_t rt_win_date_time_format(uint32_t flags, const uint16_t *st_in, const char *pic, void *buf, int32_t cap, bool is_time, bool wide) {
    uint16_t st[8];
    if (st_in) memcpy(st, st_in, 16);
    else { struct timeval tv; gettimeofday(&tv, NULL); struct tm tm; localtime_r(&tv.tv_sec, &tm); rt_tm_to_systime(&tm, (uint16_t)(tv.tv_usec / 1000), st); }
    if (!is_time && (st[1] < 1 || st[1] > 12 || st[3] < 1 || st[3] > 31)) { g_last_error = 87; return 0; }
    if (is_time && (st[4] > 23 || st[5] > 59 || st[6] > 59)) { g_last_error = 87; return 0; }
    if (!is_time) {
        /* Recompute the weekday rather than trusting wDayOfWeek. */
        struct tm tm; memset(&tm, 0, sizeof(tm));
        tm.tm_year = st[0] - 1900; tm.tm_mon = st[1] - 1; tm.tm_mday = st[3]; tm.tm_hour = 12;
        time_t t = timegm(&tm); struct tm g; gmtime_r(&t, &g); st[2] = (uint16_t)g.tm_wday;
    }
    if (!pic) pic = is_time ? "h:mm:ss tt" : (flags & 2u) ? "dddd, MMMM d, yyyy" : (flags & 8u) ? "MMMM yyyy" : "M/d/yyyy";
    char out[512];
    rt_format_picture(pic, st, out, sizeof(out), is_time, is_time ? flags : 0);
    size_t need = wide ? rt_utf8_to_utf16_n(out, -1, NULL, 0) : strlen(out) + 1;
    if (cap == 0) return need;
    if (cap < 0 || !buf || (size_t)cap < need) { g_last_error = 122; return 0; }
    if (wide) rt_utf8_to_utf16_n(out, -1, (uint16_t*)buf, (size_t)cap); else memcpy(buf, out, need);
    return need;
}

/* CompareStringOrdinal: code unit order, optionally after simple upper-casing. */
static uint16_t rt_upcase(uint16_t c) {
    if (c >= 'a' && c <= 'z') return (uint16_t)(c - 32);
    if (c >= 0xE0 && c <= 0xFE && c != 0xF7) return (uint16_t)(c - 32);
    if (c >= 0x100 && c < 0x180 && (c & 1)) return (uint16_t)(c - 1);
    if (c >= 0x3B1 && c <= 0x3C9 && c != 0x3C2) return (uint16_t)(c - 32);
    if (c >= 0x430 && c <= 0x44F) return (uint16_t)(c - 32);
    if (c >= 0x450 && c <= 0x45F) return (uint16_t)(c - 80);
    return c;
}
static uint64_t rt_win_compare_ordinal(const uint16_t *a, int32_t na, const uint16_t *b, int32_t nb, bool ic) {
    if (!a || !b) { g_last_error = 87; return 0; }
    int la = na < 0 ? (int)rt_wlen(a) : na, lb = nb < 0 ? (int)rt_wlen(b) : nb;
    int m = la < lb ? la : lb;
    for (int i = 0; i < m; i++) {
        uint16_t x = ic ? rt_upcase(a[i]) : a[i], y = ic ? rt_upcase(b[i]) : b[i];
        if (x != y) return x < y ? 1 : 3;
    }
    return la == lb ? 2 : la < lb ? 1 : 3;
}

/* --- Locale names ---
   The runtime's locale data is en-US, but the names and LCIDs of other locales are fixed facts,
   so LocaleNameToLCID, LCIDToLocaleName, IsValidLocaleName and ResolveLocaleName know these.
   shortcut: the common locales only (every language Notepad3 ships among them); take the full
   NLS table when an app asks for one that's missing. */
static const struct { const char *name; uint32_t lcid; } g_locale_names[] = {
    { "en-US", 0x0409 }, { "en-GB", 0x0809 }, { "en-AU", 0x0C09 }, { "en-CA", 0x1009 }, { "af-ZA", 0x0436 },
    { "ar-SA", 0x0401 }, { "be-BY", 0x0423 }, { "bg-BG", 0x0402 }, { "ca-ES", 0x0403 }, { "cs-CZ", 0x0405 },
    { "da-DK", 0x0406 }, { "de-DE", 0x0407 }, { "de-AT", 0x0C07 }, { "de-CH", 0x0807 }, { "el-GR", 0x0408 },
    { "es-ES", 0x0C0A }, { "es-MX", 0x080A }, { "et-EE", 0x0425 }, { "fa-IR", 0x0429 }, { "fi-FI", 0x040B },
    { "fr-FR", 0x040C }, { "fr-CA", 0x0C0C }, { "he-IL", 0x040D }, { "hi-IN", 0x0439 }, { "hr-HR", 0x041A },
    { "hu-HU", 0x040E }, { "id-ID", 0x0421 }, { "it-IT", 0x0410 }, { "ja-JP", 0x0411 }, { "ko-KR", 0x0412 },
    { "lt-LT", 0x0427 }, { "lv-LV", 0x0426 }, { "nb-NO", 0x0414 }, { "nl-NL", 0x0413 }, { "pl-PL", 0x0415 },
    { "pt-BR", 0x0416 }, { "pt-PT", 0x0816 }, { "ro-RO", 0x0418 }, { "ru-RU", 0x0419 }, { "sk-SK", 0x041B },
    { "sl-SI", 0x0424 }, { "sr-Latn-RS", 0x241A }, { "sv-SE", 0x041D }, { "th-TH", 0x041E }, { "tr-TR", 0x041F },
    { "uk-UA", 0x0422 }, { "vi-VN", 0x042A }, { "zh-CN", 0x0804 }, { "zh-TW", 0x0404 }, { "zh-HK", 0x0C04 },
    { "", 0x007F }, /* LOCALE_NAME_INVARIANT, LOCALE_INVARIANT */
};
#define RT_NLOCALE_NAMES (sizeof(g_locale_names) / sizeof(g_locale_names[0]))
/* The table index of a locale name (NULL, LOCALE_NAME_USER_DEFAULT, is en-US; the empty name is
   the invariant locale), or -1. */
static int rt_locale_name_index(const uint16_t *wname) {
    char n[86];
    if (!wname) return 0;
    if (!rt_utf16_to_utf8(wname, n, sizeof(n))) return -1;
    for (char *p = n; *p; p++) if (*p == '_') *p = '-';
    for (size_t i = 0; i < RT_NLOCALE_NAMES; i++) if (strcasecmp(n, g_locale_names[i].name) == 0) return (int)i;
    return -1;
}
/* The table index of an LCID; the default and neutral ones are en-US. */
static int rt_locale_lcid_index(uint32_t lcid) {
    if (lcid == 0x0400 || lcid == 0x0800 || lcid == 0) return 0; /* LOCALE_USER_DEFAULT, LOCALE_SYSTEM_DEFAULT, LOCALE_NEUTRAL */
    for (size_t i = 0; i < RT_NLOCALE_NAMES; i++) if (g_locale_names[i].lcid == lcid) return (int)i;
    return -1;
}
/* Writes `name` as UTF-16 into buf[cap]; the characters with the NUL, or 0 with
   ERROR_INSUFFICIENT_BUFFER. A NULL buffer with cap 0 asks for the size. */
static int32_t rt_locale_put(const char *name, uint16_t *buf, int32_t cap) {
    int32_t need = (int32_t)strlen(name) + 1;
    if (!buf && cap == 0) return need;
    if (!buf || cap < need) { g_last_error = 122; return 0; }
    rt_utf8_to_utf16_n(name, -1, buf, (size_t)cap);
    return need;
}
/* ResolveLocaleName: the locale itself, or for a neutral name ("de") the first specific locale
   of that language. */
static int32_t rt_resolve_locale_name(const uint16_t *wname, uint16_t *buf, int32_t cap) {
    int i = rt_locale_name_index(wname);
    if (i < 0 && wname) {
        char n[86];
        if (!rt_utf16_to_utf8(wname, n, sizeof(n))) return 0;
        size_t len = strlen(n);
        for (size_t k = 0; k < RT_NLOCALE_NAMES && i < 0; k++)
            if (strncasecmp(g_locale_names[k].name, n, len) == 0 && g_locale_names[k].name[len] == '-') i = (int)k;
    }
    if (i < 0) { g_last_error = 87; return 0; }
    return rt_locale_put(g_locale_names[i].name, buf, cap);
}

/* SetProcessPreferredUILanguages(dwFlags, pwszLanguagesBuffer, pulNumLanguages): the list is
   names (MUI_LANGUAGE_NAME 8) or hex IDs (MUI_LANGUAGE_ID 4), double-NUL-terminated, and
   *pulNumLanguages takes how many of its languages are known, at most five; a NULL list clears
   it and counts 0. shortcut: the list isn't kept, since resources load in en-US either way; keep
   it for GetProcessPreferredUILanguages when an app reads it back. */
static uint64_t rt_set_process_ui_languages(uint32_t flags, const uint16_t *list, uint32_t *num) {
    if ((flags & ~0xCu) || (flags & 0x4u && flags & 0x8u)) { g_last_error = 87; return 0; }
    uint32_t taken = 0;
    for (const uint16_t *p = list; p && *p && taken < 5; p += rt_wlen(p) + 1) {
        if (!(flags & 0x4u)) { taken += rt_locale_name_index(p) >= 0; continue; }
        uint32_t id = 0;
        size_t k = 0;
        for (; p[k]; k++) {
            uint32_t d = p[k] >= '0' && p[k] <= '9' ? p[k] - '0' : (p[k] | 0x20u) >= 'a' && (p[k] | 0x20u) <= 'f' ? (p[k] | 0x20u) - 'a' + 10 : 16;
            if (d > 15 || k >= 4) break;
            id = id * 16 + d;
        }
        taken += !p[k] && id && rt_locale_lcid_index(id) >= 0;
    }
    if (num) *num = taken;
    return 1;
}

/* GetUserPreferredUILanguages(dwFlags, pulNumLanguages, pwszLanguagesBuffer, pcchLanguagesBuffer):
   one language, en-US, as a name (MUI_LANGUAGE_NAME 8) or a hex ID (MUI_LANGUAGE_ID 4), in a
   double-NUL-terminated list. */
static uint64_t rt_get_preferred_ui_languages(uint32_t flags, uint32_t *num, uint16_t *buf, uint32_t *cch) {
    if (!num || !cch || (flags & 0x4u && flags & 0x8u)) { g_last_error = 87; return 0; }
    const char *lang = (flags & 0x4u) ? "0409" : "en-US";
    uint32_t need = (uint32_t)strlen(lang) + 2;
    *num = 1;
    if (!buf) { *cch = need; return 1; }
    if (*cch < need) { *cch = need; g_last_error = 122; return 0; }
    rt_utf8_to_utf16_n(lang, -1, buf, *cch);
    buf[need - 1] = 0;
    *cch = need;
    return 1;
}
"##;

pub const GLUE_CONSOLE_EXT_C: &str = r##"
/* Console code pages: output in a single-byte code page is converted to UTF-8 for the
   terminal; input stays UTF-8. */
static uint32_t g_console_cp = 65001, g_console_out_cp = 65001;
static char g_console_title[1024] = "";

static int rt_console_fd(uint64_t h, bool *tty) {
    int fd = rt_handle_to_fd(h);
    *tty = fd >= 0 && isatty(fd);
    return fd;
}

static uint64_t rt_win_set_console_cp(uint32_t cp, bool output) {
    if (rt_cp_kind(cp) < 0) { g_last_error = 87; return 0; }
    if (output) g_console_out_cp = cp; else g_console_cp = cp;
    return 1;
}

static uint64_t rt_win_console_title(void *buf, uint32_t cap, bool wide) {
    if (!g_console_title[0]) rt_win_exe_path(g_console_title, sizeof(g_console_title));
    if (!buf || cap == 0) { g_last_error = 122; return 0; }
    size_t n = wide ? rt_utf8_to_utf16_n(g_console_title, -1, NULL, 0) - 1 : strlen(g_console_title);
    if (n + 1 > cap) n = cap - 1;
    if (wide) { uint16_t *w = (uint16_t*)buf; size_t full = rt_utf8_to_utf16_n(g_console_title, -1, NULL, 0); uint16_t *tmp = (uint16_t*)malloc(full * 2); if (!tmp) return 0; rt_utf8_to_utf16_n(g_console_title, -1, tmp, full); memcpy(w, tmp, n * 2); w[n] = 0; free(tmp); }
    else { memcpy(buf, g_console_title, n); ((char*)buf)[n] = '\0'; }
    return n;
}

static void rt_console_emit(const char *s) {
    int fd = isatty(1) ? 1 : isatty(2) ? 2 : -1;
    if (fd >= 0) rt_write_all(fd, s, strlen(s));
}

static uint64_t rt_win_set_console_title(const char *title) {
    if (!title) { g_last_error = 87; return 0; }
    snprintf(g_console_title, sizeof(g_console_title), "%s", title);
    char esc[1100];
    snprintf(esc, sizeof(esc), "\033]0;%s\007", title);
    rt_console_emit(esc);
    return 1;
}

/* Character attributes become SGR colors (Windows bit order: blue 1, green 2, red 4). */
static uint16_t g_console_attr = 0x07;
static uint64_t rt_win_set_text_attr(uint64_t h, uint16_t attr) {
    bool tty; int fd = rt_console_fd(h, &tty);
    if (fd < 0 || !tty) { g_last_error = 6; return 0; }
    int fg = ((attr & 1) ? 4 : 0) | ((attr & 2) ? 2 : 0) | ((attr & 4) ? 1 : 0);
    int bg = ((attr & 0x10) ? 4 : 0) | ((attr & 0x20) ? 2 : 0) | ((attr & 0x40) ? 1 : 0);
    char esc[64];
    snprintf(esc, sizeof(esc), "\033[0;%d;%d%s%sm", (attr & 8) ? 90 + fg : 30 + fg, (attr & 0x80) ? 100 + bg : 40 + bg,
             (attr & 0x4000) ? ";7" : "", (attr & 0x8000) ? ";4" : "");
    g_console_attr = attr;
    rt_write_all(fd, esc, strlen(esc));
    return 1;
}

static uint64_t rt_win_set_cursor_pos(uint64_t h, uint32_t coord) {
    bool tty; int fd = rt_console_fd(h, &tty);
    if (fd < 0 || !tty) { g_last_error = 6; return 0; }
    int16_t x = (int16_t)(coord & 0xFFFF), y = (int16_t)(coord >> 16);
    if (x < 0 || y < 0) { g_last_error = 87; return 0; }
    char esc[32];
    snprintf(esc, sizeof(esc), "\033[%d;%dH", y + 1, x + 1);
    rt_write_all(fd, esc, strlen(esc));
    return 1;
}

/* FillConsoleOutputCharacter: write the character n times from the cell, then put the cursor back. */
static uint64_t rt_win_fill_chars(uint64_t h, uint32_t ch, uint32_t n, uint32_t coord, uint32_t *written) {
    bool tty; int fd = rt_console_fd(h, &tty);
    if (fd < 0 || !tty) { g_last_error = 6; return 0; }
    char cell[8] = { 0 };
    uint16_t w1[2] = { (uint16_t)ch, 0 };
    if (!rt_utf16_to_utf8(w1, cell, sizeof(cell)) || !cell[0]) snprintf(cell, sizeof(cell), " ");
    char esc[32];
    snprintf(esc, sizeof(esc), "\0337\033[%u;%uH", (coord >> 16) + 1, (coord & 0xFFFF) + 1);
    rt_write_all(fd, esc, strlen(esc));
    size_t cl = strlen(cell);
    char *run = (char*)malloc(cl * 256);
    if (run) {
        for (int i = 0; i < 256; i++) memcpy(run + i * cl, cell, cl);
        for (uint32_t left = n; left > 0; ) { uint32_t k = left > 256 ? 256 : left; rt_write_all(fd, run, k * cl); left -= k; }
        free(run);
    }
    rt_write_all(fd, "\0338", 2);
    if (written) *written = n;
    return 1;
}

/* Cursor size and visibility: visibility is the DECTCEM escape; the size is only kept. */
static uint32_t g_cursor_size = 25, g_cursor_visible = 1;
static uint64_t rt_win_set_cursor_info(uint64_t h, const uint8_t *info) {
    bool tty; int fd = rt_console_fd(h, &tty);
    if (fd < 0 || !tty) { g_last_error = 6; return 0; }
    uint32_t size = 0, vis = 0;
    if (!info) { g_last_error = 998; return 0; }
    memcpy(&size, info, 4); memcpy(&vis, info + 4, 4);
    if (size < 1 || size > 100) { g_last_error = 87; return 0; }
    g_cursor_size = size; g_cursor_visible = vis != 0;
    rt_write_all(fd, vis ? "\033[?25h" : "\033[?25l", 6);
    return 1;
}
static uint64_t rt_win_get_cursor_info(uint64_t h, uint8_t *info) {
    bool tty; int fd = rt_console_fd(h, &tty);
    if (fd < 0 || !tty) { g_last_error = 6; return 0; }
    if (!info) { g_last_error = 998; return 0; }
    memcpy(info, &g_cursor_size, 4); memcpy(info + 4, &g_cursor_visible, 4);
    return 1;
}

/* SetConsoleWindowInfo: the window is the terminal's, which a program cannot move or resize, so
   only a request for the window as it is succeeds. */
static uint64_t rt_win_set_console_window_info(uint64_t h, bool absolute, const int16_t *rect) {
    int fd = rt_handle_to_fd(h);
    struct winsize ws;
    if (fd < 0 || !isatty(fd) || ioctl(fd, TIOCGWINSZ, &ws) != 0) { g_last_error = 6; return 0; }
    if (!rect) { g_last_error = 998; return 0; }
    int16_t l = rect[0], t = rect[1], r = rect[2], b = rect[3];
    bool same = absolute ? (l == 0 && t == 0 && r == (int16_t)(ws.ws_col - 1) && b == (int16_t)(ws.ws_row - 1))
                         : (l == 0 && t == 0 && r == 0 && b == 0);
    if (same) return 1;
    if ((absolute && (l < 0 || t < 0 || r < l || b < t)) || r >= (int16_t)ws.ws_col || b >= (int16_t)ws.ws_row) { g_last_error = 87; return 0; }
    g_last_error = 50; /* ERROR_NOT_SUPPORTED */
    return 0;
}

/* WriteConsoleOutput: CHAR_INFO cells {char, attributes} from a buffer of `size` cells, starting
   at `from`, written into the screen rectangle `region` (clipped to the terminal, and updated
   to what was written). The cursor stays where it was. */
static uint64_t rt_win_write_console_output(uint64_t h, const uint8_t *cells, uint32_t size, uint32_t from, int16_t *region, bool wide) {
    int fd = rt_handle_to_fd(h);
    struct winsize ws;
    if (fd < 0 || !isatty(fd) || ioctl(fd, TIOCGWINSZ, &ws) != 0) { g_last_error = 6; return 0; }
    if (!cells || !region) { g_last_error = 998; return 0; }
    int bw = (int16_t)(size & 0xFFFF), bh = (int16_t)(size >> 16), fx = (int16_t)(from & 0xFFFF), fy = (int16_t)(from >> 16);
    int l = region[0], t = region[1], r = region[2], b = region[3];
    if (l < 0) { fx -= l; l = 0; }
    if (t < 0) { fy -= t; t = 0; }
    if (r >= ws.ws_col) r = ws.ws_col - 1;
    if (b >= ws.ws_row) b = ws.ws_row - 1;
    if (r - l >= bw - fx) r = l + bw - fx - 1;
    if (b - t >= bh - fy) b = t + bh - fy - 1;
    if (fx < 0 || fy < 0 || r < l || b < t) { region[2] = (int16_t)(region[0] - 1); region[3] = (int16_t)(region[1] - 1); return 1; }
    rt_write_all(fd, "\0337", 2);
    uint16_t cur_attr = 0xFFFF;
    for (int y = t; y <= b; y++) {
        char esc[64];
        snprintf(esc, sizeof(esc), "\033[%d;%dH", y + 1, l + 1);
        rt_write_all(fd, esc, strlen(esc));
        for (int x = l; x <= r; x++) {
            const uint8_t *cell = cells + 4 * ((size_t)(fy + y - t) * (size_t)bw + (size_t)(fx + x - l));
            uint16_t ch = 0, attr = 0;
            memcpy(&ch, cell, 2); memcpy(&attr, cell + 2, 2);
            if (attr != cur_attr) {
                int fg = ((attr & 1) ? 4 : 0) | ((attr & 2) ? 2 : 0) | ((attr & 4) ? 1 : 0);
                int bg = ((attr & 0x10) ? 4 : 0) | ((attr & 0x20) ? 2 : 0) | ((attr & 0x40) ? 1 : 0);
                snprintf(esc, sizeof(esc), "\033[0;%d;%dm", (attr & 8) ? 90 + fg : 30 + fg, (attr & 0x80) ? 100 + bg : 40 + bg);
                rt_write_all(fd, esc, strlen(esc));
                cur_attr = attr;
            }
            char out[8] = { 0 };
            /* An ANSI cell is a byte in the console output code page. */
            uint16_t u = ch;
            if (!wide) {
                uint8_t b = (uint8_t)ch;
                u = rt_cp_kind(g_console_out_cp) == 1 ? rt_sb_to_u(g_console_out_cp, b) : (b < 0x80 ? b : 0xFFFD);
                if (u == 0xFFFF) u = '?';
            }
            uint16_t w1[2] = { u, 0 };
            if (!w1[0] || !rt_utf16_to_utf8(w1, out, sizeof(out)) || !out[0]) { out[0] = ' '; out[1] = 0; }
            rt_write_all(fd, out, strlen(out));
        }
    }
    rt_write_all(fd, "\033[0m\0338", 6);
    region[0] = (int16_t)l; region[1] = (int16_t)t; region[2] = (int16_t)r; region[3] = (int16_t)b;
    return 1;
}

/* --- Screen buffers: a second buffer is the terminal's alternate screen --- */
static int g_alt_buffer_fd = -1;
static uint64_t rt_win_create_screen_buffer(void) {
    if (!isatty(1)) { g_last_error = 6; return RT_INVALID_HANDLE; }
    int fd = fcntl(1, F_DUPFD_CLOEXEC, 3);
    if (fd < 0) { g_last_error = rt_errno_to_win32(errno); return RT_INVALID_HANDLE; }
    g_alt_buffer_fd = fd;
    return RT_HANDLE_FD_OFFSET + (uint64_t)fd;
}
static uint64_t rt_win_set_active_buffer(uint64_t h) {
    int fd = rt_handle_to_fd(h);
    if (fd < 0 || !isatty(fd)) { g_last_error = 6; return 0; }
    rt_write_all(fd, fd == g_alt_buffer_fd ? "\033[?1049h" : "\033[?1049l", 8);
    return 1;
}
static uint64_t rt_win_set_buffer_size(uint64_t h, uint32_t coord) {
    int fd = rt_handle_to_fd(h);
    struct winsize ws;
    if (fd < 0 || !isatty(fd) || ioctl(fd, TIOCGWINSZ, &ws) != 0) { g_last_error = 6; return 0; }
    uint16_t cols = (uint16_t)(coord & 0xFFFF), rows = (uint16_t)(coord >> 16);
    if (cols < ws.ws_col || rows < ws.ws_row) { g_last_error = 87; return 0; } /* smaller than the window */
    if (cols == ws.ws_col && rows == ws.ws_row) return 1;
    g_last_error = 50; /* a terminal's buffer cannot be made larger than its window */
    return 0;
}

/* --- Input records from the terminal --- */
typedef struct { uint16_t vk; uint16_t ch; uint32_t ctrl; } RtKey;
static RtKey g_key_queue[256];
static size_t g_key_head = 0, g_key_count = 0;
/* The head key's key-down record was read and its key-up record is still queued. */
static bool g_key_head_up_only = false;
static pthread_mutex_t g_key_mu = PTHREAD_MUTEX_INITIALIZER;

static void rt_key_push(uint16_t vk, uint16_t ch, uint32_t ctrl) {
    if (g_key_count >= 256) return;
    g_key_queue[(g_key_head + g_key_count) % 256] = (RtKey){ vk, ch, ctrl };
    g_key_count++;
}

/* Put the terminal in character mode for input records (restored when the process ends). */
static void rt_console_raw(int fd) {
    static bool raw = false;
    if (raw) return;
    pthread_mutex_lock(&g_tty_mode_mu);
    rt_tty_save_locked(fd);
    struct termios t;
    if (tcgetattr(fd, &t) == 0) {
        t.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
        t.c_cc[VMIN] = 1; t.c_cc[VTIME] = 0;
        tcsetattr(fd, TCSANOW, &t);
    }
    pthread_mutex_unlock(&g_tty_mode_mu);
    raw = true;
}

/* Parse bytes into key events. Escape sequences give arrows, Home/End, Insert/Delete, page keys
   and F1-F4. */
static void rt_parse_keys(const uint8_t *b, size_t n) {
    for (size_t i = 0; i < n; ) {
        uint8_t c = b[i];
        if (c == 0x1B && i + 2 < n + 0 && (b[i + 1] == '[' || b[i + 1] == 'O')) {
            size_t j = i + 2; unsigned num = 0;
            while (j < n && b[j] >= '0' && b[j] <= '9') { num = num * 10 + (b[j] - '0'); j++; }
            if (j < n) {
                uint8_t f = b[j]; uint16_t vk = 0;
                if (f == 'A') vk = 0x26; else if (f == 'B') vk = 0x28; else if (f == 'C') vk = 0x27; else if (f == 'D') vk = 0x25;
                else if (f == 'H') vk = 0x24; else if (f == 'F') vk = 0x23;
                else if (f == 'P') vk = 0x70; else if (f == 'Q') vk = 0x71; else if (f == 'R') vk = 0x72; else if (f == 'S') vk = 0x73;
                else if (f == '~') vk = num == 1 ? 0x24 : num == 2 ? 0x2D : num == 3 ? 0x2E : num == 4 ? 0x23 : num == 5 ? 0x21 : num == 6 ? 0x22 : 0;
                if (vk) { rt_key_push(vk, 0, 0x100u /* ENHANCED_KEY */); i = j + 1; continue; }
            }
        }
        if (c == 0x1B) { rt_key_push(0x1B, 0x1B, 0); i++; continue; }
        if (c == '\r' || c == '\n') { rt_key_push(0x0D, '\r', 0); i++; continue; }
        if (c == 0x7F || c == 0x08) { rt_key_push(0x08, 0x08, 0); i++; continue; }
        if (c == '\t') { rt_key_push(0x09, '\t', 0); i++; continue; }
        if (c < 0x20) { rt_key_push((uint16_t)('A' + c - 1), c, 0x8u /* LEFT_CTRL_PRESSED */); i++; continue; }
        if (c < 0x80) {
            uint16_t vk = (c >= 'a' && c <= 'z') ? (uint16_t)(c - 32) : (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' ? c : 0;
            rt_key_push(vk, c, (c >= 'A' && c <= 'Z') ? 0x10u : 0u);
            i++;
            continue;
        }
        size_t len = (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
        if (i + len > n) break;
        char u8[5] = { 0 }; memcpy(u8, b + i, len);
        uint16_t w[3] = { 0, 0, 0 };
        rt_utf8_to_utf16_n(u8, (int)len, w, 2);
        rt_key_push(0, w[0], 0);
        if (w[1]) rt_key_push(0, w[1], 0);
        i += len;
    }
}

/* Read whatever input is waiting (wait for some when block is set). */
static bool rt_fill_keys(int fd, bool block) {
    rt_console_raw(fd);
    int avail = 0;
    if (ioctl(fd, FIONREAD, &avail) != 0) avail = 0;
    if (avail <= 0 && !block) return true;
    uint8_t buf[256];
    ssize_t n = read(fd, buf, avail > 0 ? (size_t)(avail < 256 ? avail : 256) : 1);
    if (n <= 0) return false;
    size_t total = (size_t)n;
    if (buf[0] == 0x1B && total == 1) {
        /* An escape sequence's rest arrives right after its ESC. */
        struct pollfd p = { fd, POLLIN, 0 };
        if (poll(&p, 1, 30) > 0) { ssize_t m = read(fd, buf + 1, sizeof(buf) - 1); if (m > 0) total += (size_t)m; }
    }
    rt_parse_keys(buf, total);
    return true;
}

/* INPUT_RECORD (20 bytes) KEY_EVENT records: each key gives a key-down and a key-up event. */
static uint64_t rt_win_console_input(uint64_t h, uint8_t *recs, uint32_t len, uint32_t *got, bool peek, bool wide) {
    int fd = rt_handle_to_fd(h);
    if (fd < 0 || !isatty(fd)) { g_last_error = 6; return 0; }
    pthread_mutex_lock(&g_key_mu);
    if (!peek) while (g_key_count == 0) { pthread_mutex_unlock(&g_key_mu); if (!rt_fill_keys(fd, true)) { g_last_error = 6; return 0; } pthread_mutex_lock(&g_key_mu); }
    else rt_fill_keys(fd, false);
    uint32_t n = 0;
    size_t idx = 0;
    bool half = false; /* stopped after a key-down record */
    while (idx < g_key_count && recs && n < len) {
        RtKey k = g_key_queue[(g_key_head + idx) % 256];
        int down = (idx == 0 && g_key_head_up_only) ? 0 : 1;
        for (; down >= 0 && n < len; down--) {
            uint8_t *r = recs + 20 * n;
            memset(r, 0, 20);
            uint16_t type = 1; uint32_t bdown = (uint32_t)down; uint16_t rep = 1;
            memcpy(r, &type, 2); memcpy(r + 4, &bdown, 4); memcpy(r + 8, &rep, 2);
            memcpy(r + 10, &k.vk, 2);
            if (wide) memcpy(r + 14, &k.ch, 2); else r[14] = (uint8_t)(k.ch < 0x100 ? k.ch : '?');
            memcpy(r + 16, &k.ctrl, 4);
            n++;
        }
        if (down >= 0) { half = true; break; } /* the key-up did not fit */
        idx++;
    }
    if (!peek) {
        g_key_head = (g_key_head + idx) % 256; g_key_count -= idx;
        if (idx > 0 || half) g_key_head_up_only = half;
    }
    pthread_mutex_unlock(&g_key_mu);
    if (got) *got = n;
    return 1;
}

static uint64_t rt_win_console_input_count(uint64_t h, uint32_t *count) {
    int fd = rt_handle_to_fd(h);
    if (fd < 0 || !isatty(fd) || !count) { g_last_error = 6; return 0; }
    pthread_mutex_lock(&g_key_mu);
    rt_fill_keys(fd, false);
    *count = (uint32_t)(g_key_count * 2 - (g_key_count && g_key_head_up_only ? 1 : 0));
    pthread_mutex_unlock(&g_key_mu);
    return 1;
}

static uint64_t rt_win_beep(uint32_t ms) {
    int fd = open("/dev/tty", O_WRONLY | O_NOCTTY);
    if (fd < 0) { g_last_error = 50; return 0; }
    rt_write_all(fd, "\a", 1);
    close(fd);
    rt_win_sleep(ms > 5000 ? 5000 : ms);
    return 1;
}
"##;

/// Lowering bodies for the system information, locale and console families.
pub fn api_body(sym: &str) -> Option<&'static str> {
    Some(match sym {
        // --- Versions ---
        "rt_api_get_version" => {
            "c->rax = (RT_WIN_BUILD << 16) | (RT_WIN_MINOR << 8) | RT_WIN_MAJOR;"
        }
        "rt_api_get_version_ex_a" => {
            "c->rax = rt_win_get_version_ex((uint8_t*)(uintptr_t)c->rcx, false);"
        }
        "rt_api_get_version_ex_w" => {
            "c->rax = rt_win_get_version_ex((uint8_t*)(uintptr_t)c->rcx, true);"
        }
        "rt_api_rtl_get_current_peb" => "rt_teb_base(); c->rax = (uint64_t)(uintptr_t)g_peb_buf;",
        // The build number has the high nibble 0xF of a free (release) build.
        "rt_api_rtl_get_nt_version_numbers" => {
            "if (c->rcx) wr32(c->rcx, RT_WIN_MAJOR); if (c->rdx) wr32(c->rdx, RT_WIN_MINOR); if (c->r8) wr32(c->r8, 0xF0000000u | RT_WIN_BUILD);"
        }
        "rt_api_rtl_get_version" => {
            "uint8_t *_i = (uint8_t*)(uintptr_t)c->rcx; uint32_t _sz = _i ? rd32(c->rcx) : 0; if (!_i) c->rax = 0xC000000Du; else { uint32_t _keep = _sz; if (_sz != 276u && _sz != 284u) { _sz = 276u; } memcpy(_i, &_sz, 4); rt_win_get_version_ex(_i, true); memcpy(_i, &_keep, 4); c->rax = 0; }"
        }
        "rt_api_verify_version_info_a" => {
            "c->rax = rt_win_verify_version((const uint8_t*)(uintptr_t)c->rcx, (uint32_t)c->rdx, c->r8, false);"
        }
        "rt_api_verify_version_info_w" => {
            "c->rax = rt_win_verify_version((const uint8_t*)(uintptr_t)c->rcx, (uint32_t)c->rdx, c->r8, true);"
        }
        "rt_api_ver_set_condition_mask" => {
            "c->rax = rt_ver_set_condition_mask(c->rcx, (uint32_t)c->rdx, (uint8_t)c->r8);"
        }
        "rt_api_get_process_mitigation_policy" => {
            "c->rax = rt_get_process_mitigation_policy(c->rcx, (uint32_t)c->rdx, (uint8_t*)(uintptr_t)c->r8, c->r9);"
        }
        "rt_api_get_product_info" => {
            "if (!rd64(c->rsp + 0x20)) { g_last_error = 87; c->rax = 0; } else { wr32(rd64(c->rsp + 0x20), 0x30u); c->rax = 1; } /* PRODUCT_PROFESSIONAL */"
        }
        // --- System information ---
        "rt_api_get_native_system_info" => "rt_win_get_system_info((void*)(uintptr_t)c->rcx);",
        "rt_api_global_memory_status" => {
            "rt_win_memory_status((uint8_t*)(uintptr_t)c->rcx, false);"
        }
        "rt_api_global_memory_status_ex" => {
            "c->rax = rt_win_memory_status((uint8_t*)(uintptr_t)c->rcx, true);"
        }
        "rt_api_nt_query_system_information" => {
            "c->rax = rt_nt_query_system_information((uint32_t)c->rcx, (uint8_t*)(uintptr_t)c->rdx, (uint32_t)c->r8, c->r9);"
        }
        "rt_api_get_large_page_minimum" => "c->rax = 0; /* no large pages */",
        "rt_api_get_active_processor_count" => {
            "uint32_t _g = (uint32_t)(uint16_t)c->rcx; if (_g != 0 && _g != 0xFFFFu) { g_last_error = 87; c->rax = 0; } else c->rax = (uint64_t)rt_group_cpus();"
        }
        "rt_api_get_active_processor_group_count" => "c->rax = 1;",
        "rt_api_get_thread_locale" => "c->rax = g_thread_lcid ? g_thread_lcid : 0x0409u;",
        "rt_api_set_thread_locale" => "c->rax = rt_set_thread_locale((uint32_t)c->rcx);",
        "rt_api_get_computer_name_a" => {
            "c->rax = rt_win_computer_name(0, (void*)(uintptr_t)c->rcx, (uint32_t*)(uintptr_t)c->rdx, false);"
        }
        "rt_api_create_act_ctx_w" => {
            "c->rax = rt_create_act_ctx((const uint8_t*)(uintptr_t)c->rcx);"
        }
        "rt_api_query_act_ctx_w" => {
            "c->rax = rt_query_act_ctx((uint32_t)c->rcx, c->rdx, (uint32_t)c->r9, (uint8_t*)(uintptr_t)rd64(c->rsp + 0x20), rd64(c->rsp + 0x28), rd64(c->rsp + 0x30));"
        }
        "rt_api_activate_act_ctx" => "c->rax = rt_activate_act_ctx(c->rcx, c->rdx);",
        "rt_api_deactivate_act_ctx" => "c->rax = rt_deactivate_act_ctx((uint32_t)c->rcx, c->rdx);",
        "rt_api_get_current_act_ctx" => {
            "if (!c->rcx) { g_last_error = 87; c->rax = 0; } else { wr64(c->rcx, g_actctx_depth ? g_actctx_handles[g_actctx_depth - 1] : 0); c->rax = 1; }"
        }
        "rt_api_release_act_ctx" => "(void)c;",
        "rt_api_find_act_ctx_section_string_w" => {
            "g_last_error = 14007; c->rax = 0; /* ERROR_SXS_KEY_NOT_FOUND */"
        }
        "rt_api_get_computer_name_w" => {
            "c->rax = rt_win_computer_name(0, (void*)(uintptr_t)c->rcx, (uint32_t*)(uintptr_t)c->rdx, true);"
        }
        "rt_api_get_computer_name_ex_a" => {
            "c->rax = rt_win_computer_name((uint32_t)c->rcx, (void*)(uintptr_t)c->rdx, (uint32_t*)(uintptr_t)c->r8, false);"
        }
        "rt_api_get_computer_name_ex_w" => {
            "c->rax = rt_win_computer_name((uint32_t)c->rcx, (void*)(uintptr_t)c->rdx, (uint32_t*)(uintptr_t)c->r8, true);"
        }
        "rt_api_get_system_directory_a" => {
            "c->rax = rt_win_sys_dir((void*)(uintptr_t)c->rcx, (uint32_t)c->rdx, true, false);"
        }
        "rt_api_get_system_directory_w" => {
            "c->rax = rt_win_sys_dir((void*)(uintptr_t)c->rcx, (uint32_t)c->rdx, true, true);"
        }
        "rt_api_get_windows_directory_a" => {
            "c->rax = rt_win_sys_dir((void*)(uintptr_t)c->rcx, (uint32_t)c->rdx, false, false);"
        }
        "rt_api_get_windows_directory_w" => {
            "c->rax = rt_win_sys_dir((void*)(uintptr_t)c->rcx, (uint32_t)c->rdx, false, true);"
        }
        "rt_api_get_module_file_name_a" => {
            "c->rax = rt_win_module_file_name_a(c->rcx, (char*)(uintptr_t)c->rdx, (uint32_t)c->r8);"
        }
        "rt_api_set_error_mode" => {
            "static uint32_t _mode = 0; uint32_t _old = __atomic_exchange_n(&_mode, (uint32_t)c->rcx, __ATOMIC_SEQ_CST); c->rax = _old;"
        }
        "rt_api_get_error_mode" => "c->rax = 0;",
        "rt_api_set_thread_execution_state" => {
            "c->rax = 0; /* not supported: no sleep assertions */"
        }
        "rt_api_register_application_restart" => "c->rax = 0; /* S_OK */",
        "rt_api_get_system_times" => {
            "c->rax = rt_win_get_system_times((uint64_t*)(uintptr_t)c->rcx, (uint64_t*)(uintptr_t)c->rdx, (uint64_t*)(uintptr_t)c->r8);"
        }
        "rt_api_raise_fail_fast_exception" => {
            "rt_win_raise_fail_fast((const uint8_t*)(uintptr_t)c->rcx);"
        }
        // Windows Error Reporting does not exist on a Mac: the flags are kept for WerGetFlags.
        "rt_api_wer_set_flags" => {
            "__atomic_store_n(&g_wer_flags, (uint32_t)c->rcx, __ATOMIC_RELAXED); c->rax = 0; /* S_OK */"
        }
        "rt_api_wer_get_flags" => {
            "uint32_t *_f = (uint32_t*)(uintptr_t)c->rdx; if (!_f) c->rax = 0x80070057u; /* E_INVALIDARG */ else { *_f = __atomic_load_n(&g_wer_flags, __ATOMIC_RELAXED); c->rax = 0; }"
        }
        // The scheduler has no priority boost to turn off; the setting is kept for the getter.
        "rt_api_set_process_priority_boost" => {
            "__atomic_store_n(&g_priority_boost_off, (uint32_t)c->rdx != 0, __ATOMIC_RELAXED); c->rax = 1;"
        }
        "rt_api_get_process_priority_boost" => {
            "uint32_t *_d = (uint32_t*)(uintptr_t)c->rdx; if (!_d) { g_last_error = 998; c->rax = 0; } else { *_d = __atomic_load_n(&g_priority_boost_off, __ATOMIC_RELAXED); c->rax = 1; }"
        }
        "rt_api_get_application_restart_settings" => {
            "c->rax = 0x80070490u; /* HRESULT_FROM_WIN32(ERROR_NOT_FOUND) */"
        }
        // --- Environment ---
        "rt_api_get_environment_variable_w" => {
            "RT_W2U(_n, c->rcx, 0); c->rax = rt_win_get_env(_n, (void*)(uintptr_t)c->rdx, (uint32_t)c->r8, true);"
        }
        "rt_api_set_environment_variable_a" => {
            "c->rax = rt_win_set_env((const char*)(uintptr_t)c->rcx, (const char*)(uintptr_t)c->rdx);"
        }
        "rt_api_set_environment_variable_w" => {
            "RT_W2U(_n, c->rcx, 0); RT_W2U(_v, c->rdx, 0); c->rax = rt_win_set_env(_n, _v);"
        }
        "rt_api_expand_environment_strings_a" => {
            "c->rax = rt_win_expand_env((const char*)(uintptr_t)c->rcx, (void*)(uintptr_t)c->rdx, (uint32_t)c->r8, false);"
        }
        "rt_api_expand_environment_strings_w" => {
            "RT_W2U(_s, c->rcx, 0); c->rax = rt_win_expand_env(_s, (void*)(uintptr_t)c->rdx, (uint32_t)c->r8, true);"
        }
        "rt_api_get_env_strings_a" => "c->rax = rt_win_get_env_strings_a();",
        // --- Time ---
        "rt_api_get_local_time" => "rt_win_get_local_time((uint16_t*)(uintptr_t)c->rcx);",
        "rt_api_set_system_time" => {
            "g_last_error = 1314; c->rax = 0; /* ERROR_PRIVILEGE_NOT_HELD */"
        }
        "rt_api_compare_file_time" => {
            "uint64_t _a = rd64(c->rcx), _b = rd64(c->rdx); c->rax = (uint64_t)(int64_t)(_a < _b ? -1 : _a > _b ? 1 : 0);"
        }
        "rt_api_file_time_to_local" => {
            "c->rax = rt_win_ft_local((const uint64_t*)(uintptr_t)c->rcx, (uint64_t*)(uintptr_t)c->rdx, true);"
        }
        "rt_api_local_to_file_time" => {
            "c->rax = rt_win_ft_local((const uint64_t*)(uintptr_t)c->rcx, (uint64_t*)(uintptr_t)c->rdx, false);"
        }
        "rt_api_file_time_to_dos" => {
            "c->rax = rt_win_ft_to_dos((const uint64_t*)(uintptr_t)c->rcx, (uint16_t*)(uintptr_t)c->rdx, (uint16_t*)(uintptr_t)c->r8);"
        }
        "rt_api_dos_to_file_time" => {
            "c->rax = rt_win_dos_to_ft((uint16_t)c->rcx, (uint16_t)c->rdx, (uint64_t*)(uintptr_t)c->r8);"
        }
        "rt_api_get_system_time_adjustment" => {
            "if (c->rcx) wr32(c->rcx, 156250u); if (c->rdx) wr32(c->rdx, 156250u); if (c->r8) wr32(c->r8, 1u); c->rax = 1;"
        }
        "rt_api_tz_local_to_system_time" => {
            "if (c->rcx) { g_last_error = 50; c->rax = 0; } else c->rax = rt_win_local_to_systime((const uint16_t*)(uintptr_t)c->rdx, (uint16_t*)(uintptr_t)c->r8);"
        }
        "rt_api_get_tz_info_for_year" => {
            "if (!c->r8) { g_last_error = 87; c->rax = 0; } else { rt_win_get_tz_info((void*)(uintptr_t)c->r8); c->rax = 1; }"
        }
        // --- Strings ---
        "rt_api_mul_div" => {
            "int64_t _a = (int32_t)(uint32_t)c->rcx, _b = (int32_t)(uint32_t)c->rdx, _d = (int32_t)(uint32_t)c->r8; if (_d == 0) c->rax = 0xFFFFFFFFu; else { if (_d < 0) { _a = -_a; _d = -_d; } int64_t _p = _a * _b; int64_t _r = (_p >= 0) ? (_p + _d / 2) / _d : (_p - _d / 2) / _d; c->rax = (_r > 2147483647LL || _r < -2147483647LL) ? 0xFFFFFFFFu : (uint32_t)(int32_t)_r; }"
        }
        "rt_api_lstrlen_w" => {
            "c->rax = c->rcx ? (uint32_t)rt_wlen((const uint16_t*)(uintptr_t)c->rcx) : 0;"
        }
        "rt_api_lstrcmp_w" => {
            "const uint16_t *_a = (const uint16_t*)(uintptr_t)c->rcx, *_b = (const uint16_t*)(uintptr_t)c->rdx; static const uint16_t _e[1] = { 0 }; c->rax = (uint64_t)(int64_t)((int)rt_win_compare_ordinal(_a ? _a : _e, -1, _b ? _b : _e, -1, false) - 2);"
        }
        "rt_api_lstrcmpi_w" => {
            "const uint16_t *_a = (const uint16_t*)(uintptr_t)c->rcx, *_b = (const uint16_t*)(uintptr_t)c->rdx; static const uint16_t _e[1] = { 0 }; c->rax = (uint64_t)(int64_t)((int)rt_win_compare_ordinal(_a ? _a : _e, -1, _b ? _b : _e, -1, true) - 2);"
        }
        "rt_api_lstrcmpi_a" => {
            "const char *_a = c->rcx ? (const char*)(uintptr_t)c->rcx : \"\", *_b = c->rdx ? (const char*)(uintptr_t)c->rdx : \"\"; int _r = strcasecmp(_a, _b); c->rax = (uint64_t)(int64_t)(_r < 0 ? -1 : _r > 0 ? 1 : 0);"
        }
        "rt_api_lstrcpyn_w" => {
            "uint16_t *_d = (uint16_t*)(uintptr_t)c->rcx; const uint16_t *_s = (const uint16_t*)(uintptr_t)c->rdx; int32_t _n = (int32_t)(uint32_t)c->r8; if (!_d || !_s || _n <= 0) c->rax = _d && _n > 0 ? (uint64_t)(uintptr_t)_d : 0; else { int32_t _i = 0; for (; _i < _n - 1 && _s[_i]; _i++) _d[_i] = _s[_i]; _d[_i] = 0; c->rax = (uint64_t)(uintptr_t)_d; }"
        }
        "rt_api_lstrcpyn_a" => {
            "char *_d = (char*)(uintptr_t)c->rcx; const char *_s = (const char*)(uintptr_t)c->rdx; int32_t _n = (int32_t)(uint32_t)c->r8; if (!_d || !_s || _n <= 0) c->rax = _d && _n > 0 ? (uint64_t)(uintptr_t)_d : 0; else { int32_t _i = 0; for (; _i < _n - 1 && _s[_i]; _i++) _d[_i] = _s[_i]; _d[_i] = 0; c->rax = (uint64_t)(uintptr_t)_d; }"
        }
        "rt_api_lstrcpy_w" => {
            "uint16_t *_d = (uint16_t*)(uintptr_t)c->rcx; const uint16_t *_s = (const uint16_t*)(uintptr_t)c->rdx; if (!_d || !_s) c->rax = 0; else { size_t _i = 0; do { _d[_i] = _s[_i]; } while (_s[_i++]); c->rax = c->rcx; }"
        }
        "rt_api_lstrcat_w" => {
            "uint16_t *_d = (uint16_t*)(uintptr_t)c->rcx; const uint16_t *_s = (const uint16_t*)(uintptr_t)c->rdx; if (!_d || !_s) c->rax = 0; else { size_t _o = rt_wlen(_d), _i = 0; do { _d[_o + _i] = _s[_i]; } while (_s[_i++]); c->rax = c->rcx; }"
        }
        "rt_api_lstrcat_a" => {
            "if (!c->rcx || !c->rdx) c->rax = 0; else { strcat((char*)(uintptr_t)c->rcx, (const char*)(uintptr_t)c->rdx); c->rax = c->rcx; }"
        }
        // --- FormatMessage ---
        "rt_api_format_message_a" => {
            "c->rax = rt_win_format_message((uint32_t)c->rcx, c->rdx, (uint32_t)c->r8, (uint32_t)c->r9, (void*)(uintptr_t)rd64(c->rsp + 0x20), (uint32_t)rd64(c->rsp + 0x28), rd64(c->rsp + 0x30), false);"
        }
        "rt_api_format_message_w" => {
            "c->rax = rt_win_format_message((uint32_t)c->rcx, c->rdx, (uint32_t)c->r8, (uint32_t)c->r9, (void*)(uintptr_t)rd64(c->rsp + 0x20), (uint32_t)rd64(c->rsp + 0x28), rd64(c->rsp + 0x30), true);"
        }
        // --- Resources and version.dll ---
        "rt_api_find_resource_a" => {
            "c->rax = rt_win_find_resource(c->rcx, c->rdx, c->r8, 0, false);"
        }
        "rt_api_find_resource_w" => {
            "c->rax = rt_win_find_resource(c->rcx, c->rdx, c->r8, 0, true);"
        }
        "rt_api_find_resource_ex_a" => {
            "c->rax = rt_win_find_resource(c->rcx, c->r8, c->rdx, (uint16_t)c->r9, false);"
        }
        "rt_api_find_resource_ex_w" => {
            "c->rax = rt_win_find_resource(c->rcx, c->r8, c->rdx, (uint16_t)c->r9, true);"
        }
        "rt_api_load_resource" => "c->rax = rt_win_load_resource(c->rcx, c->rdx);",
        "rt_api_lock_resource" => "c->rax = c->rcx;",
        "rt_api_sizeof_resource" => "c->rax = c->rdx ? rd32(c->rdx + 4) : (g_last_error = 6, 0);",
        "rt_api_free_resource" => "c->rax = 0;",
        "rt_api_get_file_version_info_size_a" => {
            "c->rax = rt_win_version_info_size((const char*)(uintptr_t)c->rcx, (uint32_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_get_file_version_info_size_w" => {
            "RT_W2U(_p, c->rcx, 0); c->rax = rt_win_version_info_size(_p, (uint32_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_get_file_version_info_size_ex_w" => {
            "RT_W2U(_p, c->rdx, 0); c->rax = rt_win_version_info_size(_p, (uint32_t*)(uintptr_t)c->r8);"
        }
        "rt_api_get_file_version_info_a" => {
            "c->rax = rt_win_version_info((const char*)(uintptr_t)c->rcx, (uint32_t)c->r8, (uint8_t*)(uintptr_t)c->r9);"
        }
        "rt_api_get_file_version_info_w" => {
            "RT_W2U(_p, c->rcx, 0); c->rax = rt_win_version_info(_p, (uint32_t)c->r8, (uint8_t*)(uintptr_t)c->r9);"
        }
        "rt_api_get_file_version_info_ex_w" => {
            "RT_W2U(_p, c->rdx, 0); c->rax = rt_win_version_info(_p, (uint32_t)c->r9, (uint8_t*)(uintptr_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_ver_query_value_w" => {
            "c->rax = rt_win_ver_query((const uint8_t*)(uintptr_t)c->rcx, (const uint16_t*)(uintptr_t)c->rdx, (uint64_t*)(uintptr_t)c->r8, (uint32_t*)(uintptr_t)c->r9);"
        }
        // --- Local and Global memory ---
        "rt_api_local_alloc" | "rt_api_global_alloc" => {
            "c->rax = rt_win_global_alloc((uint32_t)c->rcx, (size_t)c->rdx);"
        }
        "rt_api_local_realloc" | "rt_api_global_realloc" => {
            "c->rax = rt_win_global_realloc((void*)(uintptr_t)c->rcx, (size_t)c->rdx, (uint32_t)c->r8);"
        }
        "rt_api_local_free" | "rt_api_global_free" => {
            "rt_win_heap_free((void*)(uintptr_t)c->rcx); c->rax = 0;"
        }
        "rt_api_local_size" | "rt_api_global_size" => {
            "uint64_t _s = c->rcx ? rt_win_heap_size((void*)(uintptr_t)c->rcx) : ~0ULL; if (_s == ~0ULL) { g_last_error = 6; _s = 0; } c->rax = _s;"
        }
        "rt_api_global_lock" => "c->rax = c->rcx; if (!c->rcx) g_last_error = 6;",
        "rt_api_global_unlock" => {
            "g_last_error = 0; c->rax = 0; /* not locked any more (lock counts are not tracked) */"
        }
        "rt_api_global_flags" => "c->rax = 0;",
        "rt_api_global_handle" => "c->rax = c->rcx;",
        // --- Atoms ---
        "rt_api_add_atom_a" => "c->rax = rt_win_atom((const char*)(uintptr_t)c->rcx, 0);",
        "rt_api_add_atom_w" => {
            "if (c->rcx < 0xC000) c->rax = c->rcx; else { RT_W2U(_n, c->rcx, 0); c->rax = rt_win_atom(_n, 0); }"
        }
        "rt_api_find_atom_a" => "c->rax = rt_win_atom((const char*)(uintptr_t)c->rcx, 1);",
        "rt_api_find_atom_w" => {
            "if (c->rcx < 0xC000) c->rax = c->rcx; else { RT_W2U(_n, c->rcx, 0); c->rax = rt_win_atom(_n, 1); }"
        }
        "rt_api_delete_atom" => "c->rax = rt_win_delete_atom((uint16_t)c->rcx);",
        "rt_api_get_atom_name_a" => {
            "c->rax = rt_win_atom_name((uint16_t)c->rcx, (void*)(uintptr_t)c->rdx, (int32_t)(uint32_t)c->r8, false);"
        }
        "rt_api_get_atom_name_w" => {
            "c->rax = rt_win_atom_name((uint16_t)c->rcx, (void*)(uintptr_t)c->rdx, (int32_t)(uint32_t)c->r8, true);"
        }
        // --- INI files ---
        "rt_api_get_private_profile_string_a" => {
            "c->rax = rt_win_ini_get((const char*)(uintptr_t)c->rcx, (const char*)(uintptr_t)c->rdx, (const char*)(uintptr_t)c->r8, (void*)(uintptr_t)c->r9, (uint32_t)rd64(c->rsp + 0x20), (const char*)(uintptr_t)rd64(c->rsp + 0x28), false);"
        }
        "rt_api_get_private_profile_string_w" => {
            "RT_W2U(_s, c->rcx, 0); RT_W2U(_k, c->rdx, 0); RT_W2U(_d, c->r8, 0); RT_W2U(_f, rd64(c->rsp + 0x28), 0); c->rax = rt_win_ini_get(_s, _k, _d, (void*)(uintptr_t)c->r9, (uint32_t)rd64(c->rsp + 0x20), _f, true);"
        }
        "rt_api_get_private_profile_int_a" => {
            "char _v[64]; const char *_s = (const char*)(uintptr_t)c->rcx, *_k = (const char*)(uintptr_t)c->rdx, *_f = (const char*)(uintptr_t)c->r9; uint64_t _n = rt_win_ini_get(_s, _k, NULL, _v, sizeof(_v), _f, false); if (_n == 0) c->rax = (uint32_t)c->r8; else { const char *_p = _v; while (*_p == ' ') _p++; long _x = 0; bool _neg = *_p == '-'; if (_neg) _p++; if (!(*_p >= '0' && *_p <= '9')) c->rax = (uint32_t)c->r8; else { while (*_p >= '0' && *_p <= '9') _x = _x * 10 + (*_p++ - '0'); c->rax = (uint32_t)(_neg ? -_x : _x); } }"
        }
        "rt_api_get_private_profile_int_w" => {
            "char _v[64]; RT_W2U(_s, c->rcx, 0); RT_W2U(_k, c->rdx, 0); RT_W2U(_f, c->r9, 0); uint64_t _n = rt_win_ini_get(_s, _k, NULL, _v, sizeof(_v), _f, false); if (_n == 0) c->rax = (uint32_t)c->r8; else { const char *_p = _v; while (*_p == ' ') _p++; long _x = 0; bool _neg = *_p == '-'; if (_neg) _p++; if (!(*_p >= '0' && *_p <= '9')) c->rax = (uint32_t)c->r8; else { while (*_p >= '0' && *_p <= '9') _x = _x * 10 + (*_p++ - '0'); c->rax = (uint32_t)(_neg ? -_x : _x); } }"
        }
        "rt_api_get_private_profile_section_w" => {
            "RT_W2U(_s, c->rcx, 0); RT_W2U(_f, c->r9, 0); static char _keys[65536]; uint64_t _n = rt_win_ini_get(_s, NULL, \"\", _keys, sizeof(_keys), _f, false); static char _all[131072]; size_t _o = 0; for (const char *_k = _keys; _n && *_k && _o < sizeof(_all) - 2048; _k += strlen(_k) + 1) { char _v[2048]; rt_win_ini_get(_s, _k, \"\", _v, sizeof(_v), _f, false); _o += (size_t)snprintf(_all + _o, sizeof(_all) - _o, \"%s=%s\", _k, _v) + 1; } c->rax = rt_ini_copy_out(_all, _o, (void*)(uintptr_t)c->rdx, (uint32_t)c->r8, true, true);"
        }
        "rt_api_write_private_profile_string_a" => {
            "c->rax = rt_win_ini_write((const char*)(uintptr_t)c->rcx, (const char*)(uintptr_t)c->rdx, (const char*)(uintptr_t)c->r8, NULL, (const char*)(uintptr_t)c->r9);"
        }
        "rt_api_write_private_profile_string_w" => {
            "RT_W2U(_s, c->rcx, 0); RT_W2U(_k, c->rdx, 0); RT_W2U(_v, c->r8, 0); RT_W2U(_f, c->r9, 0); c->rax = rt_win_ini_write(_s, _k, _v, NULL, _f);"
        }
        "rt_api_write_private_profile_section_w" => {
            "RT_W2U(_s, c->rcx, 0); RT_W2U(_f, c->r8, 0); const uint16_t *_w = (const uint16_t*)(uintptr_t)c->rdx; static char _body[65536]; size_t _o = 0; if (_w) { while (*_w && _o < sizeof(_body) - 1024) { char _line[1024]; if (!rt_utf16_to_utf8(_w, _line, sizeof(_line))) break; size_t _l = strlen(_line) + 1; memcpy(_body + _o, _line, _l); _o += _l; _w += rt_wlen(_w) + 1; } } _body[_o] = 0; c->rax = rt_win_ini_write(_s, NULL, NULL, _w ? _body : NULL, _f);"
        }
        // --- ntdll ---
        "rt_api_nt_read_file" => {
            "c->rax = rt_nt_rw(c->rcx, c->rdx, (uint8_t*)(uintptr_t)rd64(c->rsp + 0x20), (void*)(uintptr_t)rd64(c->rsp + 0x28), (uint32_t)rd64(c->rsp + 0x30), (const int64_t*)(uintptr_t)rd64(c->rsp + 0x38), false);"
        }
        "rt_api_nt_write_file" => {
            "c->rax = rt_nt_rw(c->rcx, c->rdx, (uint8_t*)(uintptr_t)rd64(c->rsp + 0x20), (void*)(uintptr_t)rd64(c->rsp + 0x28), (uint32_t)rd64(c->rsp + 0x30), (const int64_t*)(uintptr_t)rd64(c->rsp + 0x38), true);"
        }
        "rt_api_rtl_nt_status_to_dos_error" => "c->rax = rt_nt_status_to_dos((uint32_t)c->rcx);",
        "rt_api_nt_query_information_file" => {
            "c->rax = rt_nt_query_information_file(c->rcx, (uint8_t*)(uintptr_t)c->rdx, (uint8_t*)(uintptr_t)c->r8, (uint32_t)c->r9, (uint32_t)rd64(c->rsp + 0x20));"
        }
        // --- Code pages and locale ---
        "rt_api_mb_to_wc" => {
            "c->rax = rt_win_mb_to_wc_cp((uint32_t)c->rcx, (uint32_t)c->rdx, (const char*)(uintptr_t)c->r8, (int32_t)(uint32_t)c->r9, (uint16_t*)(uintptr_t)rd64(c->rsp + 0x20), (int32_t)(uint32_t)rd64(c->rsp + 0x28));"
        }
        "rt_api_wc_to_mb" => {
            "c->rax = rt_win_wc_to_mb_cp((uint32_t)c->rcx, (const uint16_t*)(uintptr_t)c->r8, (int32_t)(uint32_t)c->r9, (char*)(uintptr_t)rd64(c->rsp + 0x20), (int32_t)(uint32_t)rd64(c->rsp + 0x28), (const char*)(uintptr_t)rd64(c->rsp + 0x30), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x38));"
        }
        "rt_api_is_valid_code_page" => "c->rax = rt_cp_kind((uint32_t)c->rcx) >= 0 ? 1 : 0;",
        "rt_api_get_cp_info_ex_a" => {
            "c->rax = rt_win_get_cp_info_ex((uint32_t)c->rcx, (uint8_t*)(uintptr_t)c->r8, false);"
        }
        "rt_api_get_cp_info_ex_w" => {
            "c->rax = rt_win_get_cp_info_ex((uint32_t)c->rcx, (uint8_t*)(uintptr_t)c->r8, true);"
        }
        "rt_api_is_dbcs_lead_byte" => {
            "c->rax = 0; /* UTF-8 and the single-byte code pages have no DBCS lead bytes */"
        }
        "rt_api_get_locale_info_a" => {
            "c->rax = rt_win_locale_info((uint32_t)c->rdx, (void*)(uintptr_t)c->r8, (int32_t)(uint32_t)c->r9, false);"
        }
        "rt_api_get_locale_info_w" => {
            "c->rax = rt_win_locale_info((uint32_t)c->rdx, (void*)(uintptr_t)c->r8, (int32_t)(uint32_t)c->r9, true);"
        }
        "rt_api_get_locale_info_ex" => {
            "c->rax = rt_win_locale_info((uint32_t)c->rdx, (void*)(uintptr_t)c->r8, (int32_t)(uint32_t)c->r9, true);"
        }
        "rt_api_get_locale_name" => {
            "int32_t _cap = (int32_t)(uint32_t)c->rdx; size_t _need = 6; if (!c->rcx || _cap < (int32_t)_need) { g_last_error = 122; c->rax = 0; } else { rt_utf8_to_utf16_n(\"en-US\", -1, (uint16_t*)(uintptr_t)c->rcx, (size_t)_cap); c->rax = _need; }"
        }
        "rt_api_get_lang_id" => "c->rax = 0x0409u;",
        // GetUserPreferredUILanguages(dwFlags, pulNumLanguages, pwszLanguagesBuffer, pcchLanguagesBuffer)
        "rt_api_get_user_preferred_ui_languages" => {
            "c->rax = rt_get_preferred_ui_languages((uint32_t)c->rcx, (uint32_t*)(uintptr_t)c->rdx, (uint16_t*)(uintptr_t)c->r8, (uint32_t*)(uintptr_t)c->r9);"
        }
        // SetThreadUILanguage(LangId): the language set, or the current one for 0.
        "rt_api_set_thread_ui_language" => {
            "c->rax = (uint16_t)c->rcx ? (uint16_t)c->rcx : 0x0409u;"
        }
        // SetProcessPreferredUILanguages(dwFlags, pwszLanguagesBuffer, pulNumLanguages)
        "rt_api_set_process_preferred_ui_languages" => {
            "c->rax = rt_set_process_ui_languages((uint32_t)c->rcx, (const uint16_t*)(uintptr_t)c->rdx, (uint32_t*)(uintptr_t)c->r8);"
        }
        // LocaleNameToLCID(lpName, dwFlags), LCIDToLocaleName(Locale, lpName, cchName, dwFlags),
        // IsValidLocaleName(lpLocaleName), ResolveLocaleName(lpNameToResolve, lpLocaleName, cchLocaleName)
        "rt_api_locale_name_to_lcid" => {
            "int _i = rt_locale_name_index((const uint16_t*)(uintptr_t)c->rcx); if (_i < 0) { g_last_error = 87; c->rax = 0; } else c->rax = g_locale_names[_i].lcid;"
        }
        "rt_api_lcid_to_locale_name" => {
            "int _i = rt_locale_lcid_index((uint32_t)c->rcx); if (_i < 0) { g_last_error = 87; c->rax = 0; return; } c->rax = (uint32_t)rt_locale_put(g_locale_names[_i].name, (uint16_t*)(uintptr_t)c->rdx, (int32_t)(uint32_t)c->r8);"
        }
        "rt_api_is_valid_locale_name" => {
            "c->rax = c->rcx && rt_locale_name_index((const uint16_t*)(uintptr_t)c->rcx) >= 0;"
        }
        "rt_api_resolve_locale_name" => {
            "c->rax = (uint32_t)rt_resolve_locale_name((const uint16_t*)(uintptr_t)c->rcx, (uint16_t*)(uintptr_t)c->rdx, (int32_t)(uint32_t)c->r8);"
        }
        "rt_api_compare_string_ordinal" => {
            "c->rax = rt_win_compare_ordinal((const uint16_t*)(uintptr_t)c->rcx, (int32_t)(uint32_t)c->rdx, (const uint16_t*)(uintptr_t)c->r8, (int32_t)(uint32_t)c->r9, (uint32_t)rd64(c->rsp + 0x20) != 0);"
        }
        "rt_api_compare_string_ex" => {
            "c->rax = rt_win_compare_string_w((uint32_t)c->rdx, (const uint16_t*)(uintptr_t)c->r8, (int32_t)(uint32_t)c->r9, (const uint16_t*)(uintptr_t)rd64(c->rsp + 0x20), (int32_t)(uint32_t)rd64(c->rsp + 0x28));"
        }
        "rt_api_lc_map_string_ex" => {
            "c->rax = rt_win_lc_map_string_w((uint32_t)c->rdx, (const uint16_t*)(uintptr_t)c->r8, (int32_t)(uint32_t)c->r9, (uint16_t*)(uintptr_t)rd64(c->rsp + 0x20), (int32_t)(uint32_t)rd64(c->rsp + 0x28));"
        }
        "rt_api_lc_map_string_a" => {
            "uint32_t _f = (uint32_t)c->rdx; const char *_s = (const char*)(uintptr_t)c->r8; int32_t _n = (int32_t)(uint32_t)c->r9; char *_d = (char*)(uintptr_t)rd64(c->rsp + 0x20); int32_t _dn = (int32_t)(uint32_t)rd64(c->rsp + 0x28); if (!_s || (_f & 0x400u)) { g_last_error = 87; c->rax = 0; } else { int32_t _len = _n < 0 ? (int32_t)strlen(_s) + 1 : _n; if (_dn == 0) c->rax = (uint32_t)_len; else if (_dn < _len) { g_last_error = 122; c->rax = 0; } else { for (int32_t _i = 0; _i < _len; _i++) { char _ch = _s[_i]; if (_f & 0x100u) _ch = (char)tolower((unsigned char)_ch); if (_f & 0x200u) _ch = (char)toupper((unsigned char)_ch); _d[_i] = _ch; } c->rax = (uint32_t)_len; } }"
        }
        "rt_api_get_string_type_ex_w" => {
            "c->rax = rt_win_get_string_type_w((uint32_t)c->rdx, (const uint16_t*)(uintptr_t)c->r8, (int32_t)(uint32_t)c->r9, (uint16_t*)(uintptr_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_get_string_type_ex_a" => {
            "const char *_s = (const char*)(uintptr_t)c->r8; int32_t _n = (int32_t)(uint32_t)c->r9; uint16_t *_o = (uint16_t*)(uintptr_t)rd64(c->rsp + 0x20); if (!_s || !_o) { g_last_error = 87; c->rax = 0; } else { int32_t _len = _n < 0 ? (int32_t)strlen(_s) + 1 : _n; uint16_t _w[1]; c->rax = 1; for (int32_t _i = 0; _i < _len; _i++) { _w[0] = (uint8_t)_s[_i]; rt_win_get_string_type_w((uint32_t)c->rdx, _w, 1, _o + _i); } }"
        }
        "rt_api_fold_string_w" => {
            "const uint16_t *_s = (const uint16_t*)(uintptr_t)c->rdx; int32_t _n = (int32_t)(uint32_t)c->r8; uint16_t *_d = (uint16_t*)(uintptr_t)c->r9; int32_t _dn = (int32_t)(uint32_t)rd64(c->rsp + 0x20); if (!_s || !c->rcx) { g_last_error = 87; c->rax = 0; } else { int32_t _len = _n < 0 ? (int32_t)rt_wlen(_s) + 1 : _n; if (_dn == 0) c->rax = (uint32_t)_len; else if (_dn < _len) { g_last_error = 122; c->rax = 0; } else { /* shortcut: only fullwidth ASCII and Arabic-Indic digits are folded; add Unicode folding tables when needed */ for (int32_t _i = 0; _i < _len; _i++) { uint16_t _ch = _s[_i]; if (_ch >= 0xFF01 && _ch <= 0xFF5E) _ch = (uint16_t)(_ch - 0xFEE0); if (((uint32_t)c->rcx & 0x80u) && _ch >= 0x660 && _ch <= 0x669) _ch = (uint16_t)('0' + _ch - 0x660); _d[_i] = _ch; } c->rax = (uint32_t)_len; } }"
        }
        "rt_api_get_date_format_w" => {
            "RT_W2U(_pic, c->r9, 0); c->rax = rt_win_date_time_format((uint32_t)c->rdx, (const uint16_t*)(uintptr_t)c->r8, _pic, (void*)(uintptr_t)rd64(c->rsp + 0x20), (int32_t)(uint32_t)rd64(c->rsp + 0x28), false, true);"
        }
        "rt_api_get_time_format_w" => {
            "RT_W2U(_pic, c->r9, 0); c->rax = rt_win_date_time_format((uint32_t)c->rdx, (const uint16_t*)(uintptr_t)c->r8, _pic, (void*)(uintptr_t)rd64(c->rsp + 0x20), (int32_t)(uint32_t)rd64(c->rsp + 0x28), true, true);"
        }
        "rt_api_get_date_format_a" => {
            "c->rax = rt_win_date_time_format((uint32_t)c->rdx, (const uint16_t*)(uintptr_t)c->r8, (const char*)(uintptr_t)c->r9, (void*)(uintptr_t)rd64(c->rsp + 0x20), (int32_t)(uint32_t)rd64(c->rsp + 0x28), false, false);"
        }
        "rt_api_get_time_format_a" => {
            "c->rax = rt_win_date_time_format((uint32_t)c->rdx, (const uint16_t*)(uintptr_t)c->r8, (const char*)(uintptr_t)c->r9, (void*)(uintptr_t)rd64(c->rsp + 0x20), (int32_t)(uint32_t)rd64(c->rsp + 0x28), true, false);"
        }
        "rt_api_get_date_format_ex" => {
            "RT_W2U(_pic, c->r9, 0); c->rax = rt_win_date_time_format((uint32_t)c->rdx, (const uint16_t*)(uintptr_t)c->r8, _pic, (void*)(uintptr_t)rd64(c->rsp + 0x20), (int32_t)(uint32_t)rd64(c->rsp + 0x28), false, true);"
        }
        "rt_api_get_time_format_ex" => {
            "RT_W2U(_pic, c->r9, 0); c->rax = rt_win_date_time_format((uint32_t)c->rdx, (const uint16_t*)(uintptr_t)c->r8, _pic, (void*)(uintptr_t)rd64(c->rsp + 0x20), (int32_t)(uint32_t)rd64(c->rsp + 0x28), true, true);"
        }
        // --- Console ---
        "rt_api_get_console_cp" => "c->rax = g_console_cp;",
        "rt_api_get_console_output_cp" => "c->rax = g_console_out_cp;",
        "rt_api_set_console_cp" => "c->rax = rt_win_set_console_cp((uint32_t)c->rcx, false);",
        "rt_api_set_console_output_cp" => "c->rax = rt_win_set_console_cp((uint32_t)c->rcx, true);",
        "rt_api_get_console_title_a" => {
            "c->rax = rt_win_console_title((void*)(uintptr_t)c->rcx, (uint32_t)c->rdx, false);"
        }
        "rt_api_get_console_title_w" => {
            "c->rax = rt_win_console_title((void*)(uintptr_t)c->rcx, (uint32_t)c->rdx, true);"
        }
        "rt_api_set_console_title_a" => {
            "c->rax = rt_win_set_console_title((const char*)(uintptr_t)c->rcx);"
        }
        "rt_api_set_console_title_w" => {
            "RT_W2U(_t, c->rcx, 0); c->rax = rt_win_set_console_title(_t);"
        }
        "rt_api_set_console_text_attribute" => {
            "c->rax = rt_win_set_text_attr(c->rcx, (uint16_t)c->rdx);"
        }
        "rt_api_set_console_cursor_position" => {
            "c->rax = rt_win_set_cursor_pos(c->rcx, (uint32_t)c->rdx);"
        }
        "rt_api_fill_console_output_character_a" => {
            "c->rax = rt_win_fill_chars(c->rcx, (uint8_t)c->rdx, (uint32_t)c->r8, (uint32_t)c->r9, (uint32_t*)(uintptr_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_fill_console_output_character_w" => {
            "c->rax = rt_win_fill_chars(c->rcx, (uint16_t)c->rdx, (uint32_t)c->r8, (uint32_t)c->r9, (uint32_t*)(uintptr_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_fill_console_output_attribute" => {
            "g_last_error = 50; c->rax = 0; /* a terminal cannot recolor cells it already shows */"
        }
        "rt_api_get_console_window" => "c->rax = 0; /* no console window */",
        "rt_api_alloc_console" | "rt_api_attach_console" => {
            "g_last_error = 5; c->rax = 0; /* the process already has its terminal */"
        }
        "rt_api_create_console_screen_buffer" => "c->rax = rt_win_create_screen_buffer();",
        "rt_api_set_console_cursor_info" => {
            "c->rax = rt_win_set_cursor_info(c->rcx, (const uint8_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_get_console_cursor_info" => {
            "c->rax = rt_win_get_cursor_info(c->rcx, (uint8_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_set_console_window_info" => {
            "c->rax = rt_win_set_console_window_info(c->rcx, (uint32_t)c->rdx != 0, (const int16_t*)(uintptr_t)c->r8);"
        }
        "rt_api_write_console_output_a" => {
            "c->rax = rt_win_write_console_output(c->rcx, (const uint8_t*)(uintptr_t)c->rdx, (uint32_t)c->r8, (uint32_t)c->r9, (int16_t*)(uintptr_t)rd64(c->rsp + 0x20), false);"
        }
        "rt_api_write_console_output_w" => {
            "c->rax = rt_win_write_console_output(c->rcx, (const uint8_t*)(uintptr_t)c->rdx, (uint32_t)c->r8, (uint32_t)c->r9, (int16_t*)(uintptr_t)rd64(c->rsp + 0x20), true);"
        }
        "rt_api_set_console_active_screen_buffer" => "c->rax = rt_win_set_active_buffer(c->rcx);",
        "rt_api_set_console_screen_buffer_size" => {
            "c->rax = rt_win_set_buffer_size(c->rcx, (uint32_t)c->rdx);"
        }
        "rt_api_get_number_of_console_input_events" => {
            "c->rax = rt_win_console_input_count(c->rcx, (uint32_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_peek_console_input_a" => {
            "c->rax = rt_win_console_input(c->rcx, (uint8_t*)(uintptr_t)c->rdx, (uint32_t)c->r8, (uint32_t*)(uintptr_t)c->r9, true, false);"
        }
        "rt_api_peek_console_input_w" => {
            "c->rax = rt_win_console_input(c->rcx, (uint8_t*)(uintptr_t)c->rdx, (uint32_t)c->r8, (uint32_t*)(uintptr_t)c->r9, true, true);"
        }
        "rt_api_read_console_input_a" => {
            "c->rax = rt_win_console_input(c->rcx, (uint8_t*)(uintptr_t)c->rdx, (uint32_t)c->r8, (uint32_t*)(uintptr_t)c->r9, false, false);"
        }
        "rt_api_read_console_input_w" => {
            "c->rax = rt_win_console_input(c->rcx, (uint8_t*)(uintptr_t)c->rdx, (uint32_t)c->r8, (uint32_t*)(uintptr_t)c->r9, false, true);"
        }
        "rt_api_flush_console_input_buffer" => {
            "pthread_mutex_lock(&g_key_mu); g_key_count = 0; g_key_head_up_only = false; pthread_mutex_unlock(&g_key_mu); int _fd = rt_handle_to_fd(c->rcx); if (_fd >= 0 && isatty(_fd)) tcflush(_fd, TCIFLUSH); c->rax = 1;"
        }
        "rt_api_beep" => "c->rax = rt_win_beep((uint32_t)c->rdx);",
        _ => return None,
    })
}
