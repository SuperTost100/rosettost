/* A program that starts itself through the C runtime alone, with no CreateProcess import:
   _spawnl with _P_WAIT and _execl of its own .exe must run the translated program again. */
#include <windows.h>
#include <process.h>
#include "crt_common.h"

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "child") == 0) {
        printf("child argv0=%s argc=%d\n", argv[0], argc);
        fflush(stdout);
        return 9;
    }
    char self[MAX_PATH];
    GetModuleFileNameA(NULL, self, sizeof(self));
    if (argc >= 2 && strcmp(argv[1], "exec") == 0) {
        fflush(stdout);
        _execl(self, "kid2", "child", "x", NULL);
        printf("exec failed errno=%d\n", errno);
        return 1;
    }
    fflush(stdout);
    check_int("spawn_wait_self", _spawnl(_P_WAIT, self, "kid", "child", NULL), 9);
    fflush(stdout);
    check_int("exec_self", _spawnl(_P_WAIT, self, "kid", "exec", NULL), 9);
    fputs(g_fails ? "crt_spawn_only=fail\n" : "crt_spawn_only=ok\n", stdout);
    return g_fails ? 1 : 0;
}
