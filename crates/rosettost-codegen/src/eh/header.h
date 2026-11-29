
/* --- Windows exceptions: declarations lifted code needs ---
   An exception resumes guest code inside a function whose C frame is still live (a landing pad,
   an __except block, a catch continuation). Such a function keeps an RtEhFrame on its C stack:
   a native jump point plus the guest stack pointer at entry, which identifies the guest frame.
   The runtime finds the frame that holds the target context, loads the guest registers into
   its CpuState and longjmps there; the function then jumps to the label of the target RVA.
   Frames form a per-thread stack and unregister when the function returns. */
#include <setjmp.h>
typedef struct RtEhFrame {
    struct RtEhFrame *outer;
    CpuState *cpu;
    uint64_t entry_rsp; /* guest stack pointer at entry (x64 and x86: the address of the return address) */
    uint64_t mod_base;
    /* The lowest address of this function's frame records (it may hold a setjmp record too):
       records below it belong to deeper calls. Null means the record itself. */
    const void *low;
    /* x86: the RVAs this function resumes at (found by address there, not by a switch alone). */
    const uint32_t *targets;
    uint32_t ntargets;
    jmp_buf jb;
} RtEhFrame;
extern _Thread_local RtEhFrame *rt_eh_top;
/* The guest address to continue at, set right before the longjmp to a frame's jump point. It
   lives outside the frame: a non-volatile automatic object changed after _setjmp has no
   defined value once the longjmp returns there. */
extern _Thread_local uint64_t rt_eh_resume_pc;
/* The guest return address of the current call to an exception lowering (a call to an API
   pushes none). Set by the lifted call site right before the call. */
extern _Thread_local uint64_t rt_eh_ret;
static inline void rt_eh_frame_push(RtEhFrame *f, CpuState *c, uint64_t mod_base) {
    f->cpu = c;
#ifdef RT_ARCH_ARM64
    f->entry_rsp = c->sp;
#else
    f->entry_rsp = c->rsp;
#endif
    f->mod_base = mod_base;
    f->low = 0;
    f->targets = 0;
    f->ntargets = 0;
    f->outer = rt_eh_top;
    rt_eh_top = f;
}
void rt_eh_frame_unlink(RtEhFrame *f);
/* A longjmp or resume left every lifted frame deeper than `limit` on the native stack. */
void rt_eh_drop_native_below(const void *limit);
static inline void rt_eh_frame_end(RtEhFrame *f) {
    if (rt_eh_top == f) rt_eh_top = f->outer;
    else rt_eh_frame_unlink(f);
}
__attribute__((noreturn)) void rt_eh_no_resume_label(RtEhFrame *f, uint32_t fn_rva);
/* An instruction raised `code` with the context's Rip at `rip`. Returns the address to continue
   at when a handler continues execution (the registers are already loaded), and does not
   return when a handler unwinds or nothing handles it. */
uint64_t rt_eh_raise_fault(CpuState *c, uint32_t code, uint64_t rip, uint32_t nparams, uint64_t p0, uint64_t p1);
/* Continue at `rip` in a live frame other than the current instruction's neighbours. */
__attribute__((noreturn)) void rt_eh_continue_at(CpuState *c, uint64_t rip);
/* __fastfail (int 0x29): end the process without running any handler, as Windows does. */
__attribute__((noreturn)) void rt_eh_fast_fail(CpuState *c, uint64_t rip);
#ifdef RT_ARCH_X86
/* An indirect jump into the body of a live function (static CRTs jump to __except blocks and
   catch continuations), and a return through a rewritten return address (GCC's
   __builtin_eh_return to a landing pad). Both return when no live frame resumes there. */
void rt_eh_x86_jump_into(CpuState *c, uint32_t target);
void rt_eh_x86_return_to(CpuState *c, uint32_t target);
#endif
