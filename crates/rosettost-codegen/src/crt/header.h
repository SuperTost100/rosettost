
/* --- Windows C runtime: declarations lifted code needs (setjmp/longjmp) --- */
#include <setjmp.h>
/* A lifted function that calls setjmp keeps one RtSjFrame on its own C stack. The native setjmp
   sits in that function's body, so longjmp can return into it while it is still running. The
   frame unregisters itself when the function returns (the cleanup attribute), which is how a
   longjmp to a function that already returned is caught.
   The lifted function's frame is volatile: a second setjmp in the same function changes it after
   the first one's _setjmp, and C keeps such a change across a longjmp back to the first only for
   a volatile automatic object. */
struct RtSjEntry;
typedef struct RtSjFrame {
    volatile struct RtSjFrame *outer;
    struct RtSjEntry *entries;
    int active;
    /* x64 and x86: the lowest address of the function's frame records when it also has an exception
       resume record (see eh/header.h); null means this record. */
    const void *low;
} RtSjFrame;
jmp_buf *rt_sj_prepare(CpuState *c, volatile RtSjFrame *frame);
void rt_sj_frame_end(volatile RtSjFrame *frame);
