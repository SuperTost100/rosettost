/* Carries the build information marker every Go program has ("\xff Go buildinf:"), which is
   how Rosettost recognizes a Go program and refuses it with an explanation. */
#include <windows.h>

__attribute__((used)) static const char go_buildinfo[32] = "\xff Go buildinf:\x08\x02";

void entry(void) {
    ExitProcess((UINT)go_buildinfo[1]);
}
