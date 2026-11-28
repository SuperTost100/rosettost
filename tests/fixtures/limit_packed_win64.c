/* A program laid out as UPX lays out a packed one: the entry point is in a section named UPX1,
   next to an empty UPX0 (a real UPX file keeps its compressed code in UPX1 and its stub unpacks
   it into UPX0). Rosettost must refuse it with the advice to unpack it first. */
#include <windows.h>

__attribute__((section("UPX0"), used)) static volatile int unpacked_here = 0;

__attribute__((section("UPX1"))) void entry(void) {
    ExitProcess((UINT)unpacked_here);
}
