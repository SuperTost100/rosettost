//! Dispatch for resumable modules (see `TranslatedModule::resumable`), x64 only.
//!
//! A lifted function returns the guest address execution continues at. A call site goes on
//! only when that is its own return address, and otherwise returns the address too, so a guest
//! jump to some other place (the Go scheduler switching goroutines, say) unwinds the C stack.
//! The unwinding stops in `rt_run_guest`, which every native entry into guest code goes
//! through (the entry point, thread start routines and callbacks): it enters the function that
//! holds the address at that resume point and loops until the guest returns to the native
//! caller. The C frames of lifted functions hold no guest state, so dropping them and entering
//! a function again in the middle is the same as continuing in the old frame.

use crate::Functions;
use rosettost_ir::{Feature, TranslatedModule};
use std::fmt::Write as _;

/// Emits the entry table, the native call helper, `rt_resumable_call`, `rt_resumable_jump`,
/// `rt_run_guest` and the native-facing `rt_call_indirect`.
pub(crate) fn emit_dispatch(out: &mut String, module: &TranslatedModule, funcs: Functions<'_>) {
    emit_entry_table(out, funcs);
    emit_native_call(out, module);
    out.push_str(RESUMABLE_DISPATCH_C);
}

/// The table of every address a lifted function can be entered at: its start (`at` 0) and its
/// resume points (`at` is the address's RVA). A resume point that is also some function's
/// start is entered as that function: the code from there on is the same.
fn emit_entry_table(out: &mut String, funcs: Functions<'_>) {
    out.push_str("typedef uint64_t (*RtGuestFn)(CpuState *, uint32_t);\n");
    out.push_str("typedef struct { uint32_t rva; uint32_t at; RtGuestFn fn; } RtGuestEntry;\n");
    let mut entries: std::collections::BTreeMap<u32, (u32, &str)> = Default::default();
    for (rva, name) in funcs.rvas_and_names() {
        entries.insert(rva, (0, name));
    }
    for (name, points) in funcs.resume_points() {
        for &(rva, _) in points {
            entries.entry(rva).or_insert((rva, name));
        }
    }
    if entries.is_empty() {
        out.push_str("static const RtGuestEntry *rt_guest_entry_at(uint64_t rva) { (void)rva; return NULL; }\n\n");
        return;
    }
    let slots = (entries.len() * 2).next_power_of_two();
    let bits = slots.trailing_zeros();
    let mut table: Vec<Option<(u32, u32, &str)>> = vec![None; slots];
    for (&rva, &(at, name)) in &entries {
        let mut i = crate::guest_fn_slot(rva, bits);
        while table[i].is_some() {
            i = (i + 1) & (slots - 1);
        }
        table[i] = Some((rva, at, name));
    }
    writeln!(
        out,
        "static const RtGuestEntry g_guest_entries[{slots}] = {{"
    )
    .unwrap();
    for slot in &table {
        match slot {
            Some((rva, at, name)) => {
                writeln!(out, "    {{ 0x{rva:x}u, 0x{at:x}u, {name} }},").unwrap()
            }
            None => out.push_str("    { 0u, 0u, NULL },\n"),
        }
    }
    out.push_str("};\n");
    writeln!(
        out,
        "static const RtGuestEntry *rt_guest_entry_at(uint64_t rva) {{\n\
    if (rva > 0xFFFFFFFFull) return NULL;\n\
    uint32_t i = (uint32_t)((uint32_t)rva * 0x9E3779B1u) >> {shift};\n\
    while (g_guest_entries[i].fn) {{\n\
        if (g_guest_entries[i].rva == (uint32_t)rva) return &g_guest_entries[i];\n\
        i = (i + 1u) & {mask}u;\n\
    }}\n\
    return NULL;\n\
}}\n",
        shift = 32 - bits,
        mask = slots - 1
    )
    .unwrap();
}

/// `rt_is_native(target)`: whether `target` names an API lowering or a native GUI entry point.
/// `rt_call_native(c, target, ret_va)`: calls it and returns 1, or returns 0 when `target` is
/// neither. Calling an API pushes no return address; the exception lowerings get `ret_va` as
/// theirs.
fn emit_native_call(out: &mut String, module: &TranslatedModule) {
    let gui = module.required_features.contains(&Feature::GuiWindowing);
    out.push_str("static int rt_is_native(uint64_t target) {\n");
    out.push_str("    uint64_t sent_base = (uint64_t)(uintptr_t)g_api_sentinels;\n");
    out.push_str("    if (g_api_sentinel_count > 0 && target >= sent_base && target < sent_base + g_api_sentinel_count) return 1;\n");
    if gui {
        out.push_str("    if (rt_gui_native_entry(target)) return 1;\n");
    }
    out.push_str("    return 0;\n}\n");
    out.push_str("static int rt_call_native(CpuState *c, uint64_t target, uint64_t ret_va) {\n");
    out.push_str("    (void)ret_va;\n");
    out.push_str("    uint64_t sent_base = (uint64_t)(uintptr_t)g_api_sentinels;\n");
    out.push_str("    if (g_api_sentinel_count > 0 && target >= sent_base && target < sent_base + g_api_sentinel_count) {\n");
    out.push_str("        switch (target - sent_base) {\n");
    for (idx, imp) in module.api_lowerings().enumerate() {
        let sym = &imp.lowering_symbol;
        if rosettost_ir::eh_needs_return_address(sym) {
            writeln!(
                out,
                "        case {idx}ULL: rt_eh_ret = ret_va; {sym}(c); return 1;"
            )
        } else {
            writeln!(out, "        case {idx}ULL: {sym}(c); return 1;")
        }
        .unwrap();
    }
    out.push_str(
        "        default: rt_trap(\"unknown indirect API sentinel\");\n        }\n    }\n",
    );
    if gui {
        out.push_str("    { RtGuiNativeFn nf = rt_gui_native_entry(target); if (nf) { nf(c); return 1; } }\n");
    }
    out.push_str("    return 0;\n}\n");
}

const RESUMABLE_DISPATCH_C: &str = r#"
/* The address the guest continued at is outside every function's entries: say where, and stop. */
__attribute__((noreturn)) static void rt_cannot_continue(uint64_t pc, const char *how) {
    rt_foreign_code_check(pc);
    char m[200];
    if (pc - g_image_base < g_pe_image_size)
        snprintf(m, sizeof(m), "%s RVA 0x%llx, which no translated function can be entered at", how, (unsigned long long)(pc - g_image_base));
    else
        snprintf(m, sizeof(m), "%s 0x%llx, outside the guest image", how, (unsigned long long)pc);
    rt_trap(m);
    _exit(125);
}

uint64_t rt_no_resume_point(CpuState *c, uint32_t at, uint32_t fn_rva) {
    (void)c;
    char m[160];
    snprintf(m, sizeof(m), "lifted function fn_%x has no resume point at RVA 0x%x", fn_rva, at);
    rt_trap(m);
    _exit(125);
}

uint64_t rt_resumable_call(CpuState *c, uint64_t target, uint64_t ret_va) {
    if (rt_call_native(c, target, ret_va)) return ret_va;
    const RtGuestEntry *e = rt_guest_entry_at(target - g_image_base);
    if (!e) rt_cannot_continue(target, "indirect call to");
    c->rsp -= 8; wr64(c->rsp, ret_va);
    return e->fn(c, e->at);
}

/* A jump to a function's start is a tail call. A jump to any other entry (the Go scheduler
   resuming a goroutine) returns the address, so the C frames up to one that continues there,
   or to rt_run_guest, return too. Only a jump to an API reads the return address on the stack:
   a fiber can start with its stack pointer at the end of its stack. */
uint64_t rt_resumable_jump(CpuState *c, uint64_t target) {
    if (rt_is_native(target)) {
        uint64_t ra = rd64_raw(c->rsp);
        c->rsp += 8;
        rt_call_native(c, target, ra);
        return ra;
    }
    const RtGuestEntry *e = rt_guest_entry_at(target - g_image_base);
    if (!e) rt_cannot_continue(target, "indirect jump to");
    if (e->at == 0) return e->fn(c, 0u);
    return target;
}

/* An exception handler continues at ip, with EXCEPTION_CONTINUE_EXECUTION and another Rip. An
   entry continues like a jump. Any other address continues as it does without resumable
   translation, in the live function that has it as an exception resume point (a catch
   continuation, say). */
uint64_t rt_resumable_continue(CpuState *c, uint64_t ip) {
    if (!rt_is_native(ip) && !rt_guest_entry_at(ip - g_image_base)) rt_eh_continue_at(c, ip);
    return rt_resumable_jump(c, ip);
}

/* Native code may run this far below the deepest lifted frame: the glue, the exception
   dispatcher and signal handlers. */
#define RT_NATIVE_RESERVE (256u * 1024u)
/* Where a lifted function entered at its start unwinds to rt_run_guest instead (host_floor). */
static uintptr_t rt_host_floor(void) {
    static _Thread_local uintptr_t stack_lo;
    uintptr_t sp = RT_HOST_SP();
    if (!stack_lo) {
        uintptr_t lo = 0;
#if defined(__APPLE__)
        pthread_t t = pthread_self();
        lo = (uintptr_t)pthread_get_stackaddr_np(t) - pthread_get_stacksize_np(t);
#elif defined(__linux__)
        pthread_attr_t a;
        void *addr = NULL;
        size_t size = 0;
        if (pthread_getattr_np(pthread_self(), &a) == 0) {
            if (pthread_attr_getstack(&a, &addr, &size) == 0) lo = (uintptr_t)addr;
            pthread_attr_destroy(&a);
        }
#endif
        /* shortcut: without the thread's stack bounds assume 1 MB below the first entry; add
           the query for other hosts if one is ever targeted. */
        stack_lo = lo ? lo : sp - 1024u * 1024u;
    }
    uintptr_t floor = stack_lo + RT_NATIVE_RESERVE;
    /* A native caller that is already this deep (a callback) still gets room of its own. */
    if (sp < floor + 64u * 1024u) floor = sp - 64u * 1024u;
    return floor;
}

/* Runs guest code from pc until it returns stop_va with the stack pointer at stop_sp. */
static void rt_run_guest(CpuState *c, uint64_t pc, uint64_t stop_va, uint64_t stop_sp) {
    uintptr_t outer = c->host_floor;
    c->host_floor = rt_host_floor();
    for (;;) {
        const RtGuestEntry *e = rt_guest_entry_at(pc - g_image_base);
        if (e) {
            pc = e->fn(c, e->at);
        } else {
            /* A return or a jump to an API: it runs with the return address the guest left. */
            if (!rt_is_native(pc)) rt_cannot_continue(pc, "the program continued at");
            uint64_t ra = rd64_raw(c->rsp);
            c->rsp += 8;
            rt_call_native(c, pc, ra);
            pc = ra;
        }
        if (pc == stop_va && c->rsp == stop_sp) break;
    }
    c->host_floor = outer;
}

/* Native code calling guest code (thread start routines, callbacks, DllMain). */
void rt_call_indirect(CpuState *c, uint64_t target, uint64_t ret_va) {
    if (rt_call_native(c, target, ret_va)) return;
    c->rsp -= 8; wr64(c->rsp, ret_va);
    rt_run_guest(c, target, ret_va, c->rsp + 8);
}

"#;
