/* Carries the build information record every Go program has ("\xff Go buildinf:", the pointer
   size and flags, aligned to 16 in its data), which is how Rosettost recognizes a Go program
   and refuses it with an explanation. */
#include <windows.h>

__attribute__((used, aligned(16))) static const char go_buildinfo[32] = "\xff Go buildinf:\x08\x02";

void entry(void) {
    ExitProcess((UINT)go_buildinfo[1]);
}
