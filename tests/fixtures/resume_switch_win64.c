/* Stack switching the way the Go scheduler does it, for resumable translation
   (ROSETTOST_RESUMABLE=1). Each check prints one line:
   - coroutines that switch stacks with a `ret` into the other stack (swapcontext style),
   - a save of the caller's stack pointer and return address and a later jump back to it from
     deeper calls (Go's mcall and gogo),
   - a recursion a million calls deep on a 64 MB stack, deeper than the native stack,
   - a vectored exception handler that continues at another function, which jumps back to a
     saved return address (Go's sigpanic),
   - a fiber started with its stack pointer at the very end of its stack, so nothing may read
     above it,
   - a vectored exception handler that continues at a catch continuation, an address that is
     neither a function nor a return address. */
#include <windows.h>
#include <stdint.h>

typedef struct { uint64_t sp; } Ctx;
typedef struct { uint64_t sp, pc; } Buf;

/* ctx_swap(from, to): pushes the registers Win64 makes the callee save, stores the stack pointer
   in *from, loads *to's and pops the other coroutine's registers, so the `ret` returns there. */
void ctx_swap(Ctx *from, Ctx *to);
/* save_ctx(b): stores the caller's stack pointer and return address in *b and returns 0. */
uint64_t save_ctx(Buf *b) __attribute__((returns_twice));
/* jump_to(b, v): continues at the return address save_ctx stored, as if it returned v. */
__attribute__((noreturn)) void jump_to(Buf *b, uint64_t v);
__asm__(
    ".text\n"
    ".globl ctx_swap\n"
    "ctx_swap:\n"
    "  push %rbx\n  push %rbp\n  push %rdi\n  push %rsi\n"
    "  push %r12\n  push %r13\n  push %r14\n  push %r15\n"
    "  sub $168, %rsp\n"
    "  movdqu %xmm6, 0(%rsp)\n  movdqu %xmm7, 16(%rsp)\n  movdqu %xmm8, 32(%rsp)\n"
    "  movdqu %xmm9, 48(%rsp)\n  movdqu %xmm10, 64(%rsp)\n  movdqu %xmm11, 80(%rsp)\n"
    "  movdqu %xmm12, 96(%rsp)\n  movdqu %xmm13, 112(%rsp)\n  movdqu %xmm14, 128(%rsp)\n"
    "  movdqu %xmm15, 144(%rsp)\n"
    "  mov %rsp, (%rcx)\n"
    "  mov (%rdx), %rsp\n"
    "  movdqu 0(%rsp), %xmm6\n  movdqu 16(%rsp), %xmm7\n  movdqu 32(%rsp), %xmm8\n"
    "  movdqu 48(%rsp), %xmm9\n  movdqu 64(%rsp), %xmm10\n  movdqu 80(%rsp), %xmm11\n"
    "  movdqu 96(%rsp), %xmm12\n  movdqu 112(%rsp), %xmm13\n  movdqu 128(%rsp), %xmm14\n"
    "  movdqu 144(%rsp), %xmm15\n"
    "  add $168, %rsp\n"
    "  pop %r15\n  pop %r14\n  pop %r13\n  pop %r12\n"
    "  pop %rsi\n  pop %rdi\n  pop %rbp\n  pop %rbx\n"
    "  ret\n"
    ".globl save_ctx\n"
    "save_ctx:\n"
    "  mov (%rsp), %rax\n  mov %rax, 8(%rcx)\n"
    "  lea 8(%rsp), %rax\n  mov %rax, (%rcx)\n"
    "  xor %eax, %eax\n  ret\n"
    ".globl jump_to\n"
    "jump_to:\n"
    "  mov %rdx, %rax\n  mov (%rcx), %rsp\n  jmp *8(%rcx)\n");

/* start_fresh(top, fn): jumps to fn with the stack pointer at top, the end of a stack with
   nothing mapped above it, the way a fiber library starts a fiber. fresh_fn puts the caller's
   stack pointer back and returns to start_fresh's caller. */
void start_fresh(uint64_t top, void (*fn)(void));
void fresh_fn(void);
uint64_t g_fresh_sp, g_fresh_ran;
__asm__(
    ".text\n"
    ".globl start_fresh\n"
    "start_fresh:\n"
    "  mov %rsp, g_fresh_sp(%rip)\n  mov %rcx, %rsp\n  jmp *%rdx\n"
    ".globl fresh_fn\n"
    "fresh_fn:\n"
    "  push %rbp\n  movq $1, g_fresh_ran(%rip)\n  pop %rbp\n"
    "  mov g_fresh_sp(%rip), %rsp\n  ret\n");

/* catch_host() returns 42 from its catch continuation, which `lea` names, as MSVC's catch
   funclets name theirs: the ud2 faults and on_ud2 continues there. The function has a language
   handler, which is what makes the address an exception resume point. */
int catch_host(void);
uint64_t g_catch_at;
EXCEPTION_DISPOSITION catch_lang_handler(PEXCEPTION_RECORD r, void *frame, PCONTEXT ctx, void *dc) {
    (void)r; (void)frame; (void)ctx; (void)dc;
    return ExceptionContinueSearch;
}
__asm__(
    ".text\n"
    ".globl catch_host\n"
    ".def catch_host; .scl 2; .type 32; .endef\n"
    ".seh_proc catch_host\n"
    "catch_host:\n"
    "  push %rbx\n"
    "  .seh_pushreg %rbx\n"
    "  sub $32, %rsp\n"
    "  .seh_stackalloc 32\n"
    "  .seh_endprologue\n"
    "  .seh_handler catch_lang_handler, @except\n"
    "  lea catch_continuation(%rip), %rax\n"
    "  mov %rax, g_catch_at(%rip)\n"
    "  mov $7, %ebx\n"
    "  ud2\n"
    "  mov $8, %ebx\n"
    "catch_continuation:\n"
    "  lea 35(%rbx), %eax\n"
    "  add $32, %rsp\n"
    "  pop %rbx\n"
    "  ret\n"
    ".seh_endproc\n");

static HANDLE g_out;

static void put(const char *s) {
    DWORD n = 0, w = 0;
    while (s[n]) n++;
    WriteFile(g_out, s, n, &w, NULL);
}

static void put_u64(uint64_t v) {
    char b[24];
    int i = 23;
    b[i] = 0;
    do { b[--i] = (char)('0' + v % 10); v /= 10; } while (v);
    put(b + i);
}

/* A coroutine stack whose first switch to `ctx` enters `fn`: the registers ctx_swap pops are
   zero, then comes `fn` as the return address, and above it a null return address for `fn`
   with its shadow space. */
static void coro_init(Ctx *ctx, void (*fn)(void), uint64_t size) {
    uint8_t *mem = (uint8_t *)VirtualAlloc(NULL, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!mem) ExitProcess(90);
    uint64_t top = ((uint64_t)(uintptr_t)(mem + size)) & ~15ULL;
    uint64_t entry_sp = top - 56; /* 8 mod 16, as at the entry of any function */
    *(uint64_t *)(uintptr_t)entry_sp = 0;
    *(uint64_t *)(uintptr_t)(entry_sp - 8) = (uint64_t)(uintptr_t)fn;
    ctx->sp = entry_sp - 8 - 64 - 168;
    for (uint64_t a = ctx->sp; a < entry_sp - 8; a += 8) *(volatile uint64_t *)(uintptr_t)a = 0;
}

/* --- a generator: the producer yields 1..1000 to the consumer --- */
static Ctx g_main, g_gen;
static volatile uint64_t g_value;
static volatile int g_gen_done;

static void generator(void) {
    for (uint64_t i = 1; i <= 1000; i++) {
        g_value = i;
        ctx_swap(&g_gen, &g_main);
    }
    g_gen_done = 1;
    ctx_swap(&g_gen, &g_main);
}

/* --- three coroutines pass a token around, 100 rounds --- */
static Ctx g_ring[3];
static volatile uint64_t g_ring_count[3];
static volatile int g_ring_left = 3;

static void ring_member(int me) {
    for (int round = 0; round < 100; round++) {
        g_ring_count[me] += (uint64_t)(me + 1);
        ctx_swap(&g_ring[me], &g_ring[(me + 1) % 3]);
    }
    g_ring_left--;
    for (;;) ctx_swap(&g_ring[me], g_ring_left == 0 ? &g_main : &g_ring[(me + 1) % 3]);
}
static void ring0(void) { ring_member(0); }
static void ring1(void) { ring_member(1); }
static void ring2(void) { ring_member(2); }

/* --- jumps back to a saved return address from deeper calls --- */
static Buf g_buf;
static volatile uint64_t g_jumps;

__attribute__((noinline)) static void jump_deep(int depth) {
    if (depth > 0) {
        jump_deep(depth - 1);
        g_value = (uint64_t)depth; /* keeps the call from being a tail call */
        return;
    }
    jump_to(&g_buf, ++g_jumps);
}

/* --- a recursion a million calls deep --- */
static Ctx g_deep;
static volatile uint64_t g_sink, g_deep_result;

__attribute__((noinline)) static uint64_t deep(uint64_t n) {
    if (n == 0) return 0;
    uint64_t r = deep(n - 1);
    g_sink = n; /* a store after the call: not a loop the compiler can make */
    return r + 1;
}

static void deep_main(void) {
    g_deep_result = deep(1000000);
    ctx_swap(&g_deep, &g_main);
}

/* --- an exception handler that continues at another function --- */
static Buf g_fault_buf;
static volatile int g_zero;

__attribute__((noinline)) static void recovered(void) { jump_to(&g_fault_buf, 42); }

static LONG CALLBACK on_fault(EXCEPTION_POINTERS *ep) {
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_INT_DIVIDE_BY_ZERO) return EXCEPTION_CONTINUE_SEARCH;
    /* As if the faulting instruction had called recovered(). */
    ep->ContextRecord->Rsp -= 8;
    *(DWORD64 *)(uintptr_t)ep->ContextRecord->Rsp = ep->ContextRecord->Rip;
    ep->ContextRecord->Rip = (DWORD64)(uintptr_t)recovered;
    return EXCEPTION_CONTINUE_EXECUTION;
}

static LONG CALLBACK on_ud2(EXCEPTION_POINTERS *ep) {
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_ILLEGAL_INSTRUCTION || !g_catch_at) return EXCEPTION_CONTINUE_SEARCH;
    ep->ContextRecord->Rip = g_catch_at;
    return EXCEPTION_CONTINUE_EXECUTION;
}

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);

    coro_init(&g_gen, generator, 1 << 16);
    uint64_t sum = 0;
    for (;;) {
        ctx_swap(&g_main, &g_gen);
        if (g_gen_done) break;
        sum += g_value;
    }
    put("generator sum=");
    put_u64(sum);
    put("\n");

    coro_init(&g_ring[0], ring0, 1 << 16);
    coro_init(&g_ring[1], ring1, 1 << 16);
    coro_init(&g_ring[2], ring2, 1 << 16);
    ctx_swap(&g_main, &g_ring[0]);
    put("ring counts=");
    for (int i = 0; i < 3; i++) {
        put_u64(g_ring_count[i]);
        put(i < 2 ? "," : "\n");
    }

    volatile uint64_t r = save_ctx(&g_buf);
    if (r < 5) jump_deep(20 + (int)r);
    put("jumps back=");
    put_u64(r);
    put("\n");

    coro_init(&g_deep, deep_main, 64ULL << 20);
    ctx_swap(&g_main, &g_deep);
    put("recursion depth=");
    put_u64(g_deep_result);
    put("\n");

    AddVectoredExceptionHandler(1, on_fault);
    volatile uint64_t f = save_ctx(&g_fault_buf);
    if (f == 0) g_sink = 10 / (uint64_t)g_zero;
    put("handler continued with=");
    put_u64(f);
    put("\n");

    /* Two pages reserved and the lower one committed: reading at the top faults. */
    uint8_t *fresh = (uint8_t *)VirtualAlloc(NULL, 2 * 4096, MEM_RESERVE, PAGE_NOACCESS);
    if (!fresh || !VirtualAlloc(fresh, 4096, MEM_COMMIT, PAGE_READWRITE)) ExitProcess(91);
    start_fresh((uint64_t)(uintptr_t)(fresh + 4096), fresh_fn);
    put("fresh stack ran=");
    put_u64(g_fresh_ran);
    put("\n");

    AddVectoredExceptionHandler(1, on_ud2);
    int caught = catch_host();
    put("handler continued at a catch continuation with=");
    put_u64((uint64_t)caught);
    put("\n");

    ExitProcess(sum == 500500 && r == 5 && g_deep_result == 1000000 && f == 42 && g_fresh_ran == 1 && caught == 42 ? 0 : 1);
}
