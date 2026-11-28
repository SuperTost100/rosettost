/* An ordinary program with a variable in a section named `.adata`, a name ASPack also uses.
   Its entry point is in `.text`, so it isn't packed and must convert, with a warning. */
#include <windows.h>

__attribute__((section(".adata"), used)) static volatile int table = 7;

void entry(void) {
    ExitProcess((UINT)table);
}
