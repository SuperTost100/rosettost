/* A program with the section names UPX gives a packed program (UPX0, UPX1). A real UPX file
   keeps its compressed code in UPX1 and unpacks it into UPX0 when it starts; Rosettost knows it
   by those names and must refuse it with the advice to unpack it first. */
#include <windows.h>

__attribute__((section("UPX0"), used)) static volatile int unpacked_here = 0;
__attribute__((section("UPX1"), used)) static volatile int packed_here = 1;

void entry(void) {
    ExitProcess((UINT)(unpacked_here + packed_here));
}
