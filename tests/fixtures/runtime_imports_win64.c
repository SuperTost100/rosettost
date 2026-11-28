/* APIs found by LoadLibrary + GetProcAddress at run time, never imported: the translator finds
   their names in the image and compiles their lowerings in. */
#include <winsock2.h>
#include "glue_common.h"

typedef int (WINAPI *WSAStartupFn)(WORD, LPWSADATA);
typedef int (WINAPI *WSACleanupFn)(void);
typedef SOCKET (WINAPI *SocketFn)(int, int, int);
typedef int (WINAPI *CloseSocketFn)(SOCKET);
typedef DWORD (WINAPI *CharUpperBuffAFn)(LPSTR, DWORD);

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    HMODULE ws = LoadLibraryA("ws2_32.dll");
    check("load_system_dll", ws != NULL);
    WSAStartupFn startup = (WSAStartupFn)(void *)GetProcAddress(ws, "WSAStartup");
    SocketFn sock = (SocketFn)(void *)GetProcAddress(ws, "socket");
    CloseSocketFn closes = (CloseSocketFn)(void *)GetProcAddress(ws, "closesocket");
    WSACleanupFn cleanup = (WSACleanupFn)(void *)GetProcAddress(ws, "WSACleanup");
    check("runtime_procs_found", startup && sock && closes && cleanup);
    WSADATA wsa;
    check("call_through_pointer", startup && startup(MAKEWORD(2, 2), &wsa) == 0);
    SOCKET s = sock ? sock(AF_INET, SOCK_STREAM, 0) : INVALID_SOCKET;
    check("socket_works", s != INVALID_SOCKET);
    if (s != INVALID_SOCKET) closes(s);
    if (cleanup) cleanup();
    /* the same DLL with a path, as load_system32_dll-style code passes it */
    check("load_with_path", LoadLibraryA("C:\\Windows\\System32\\WS2_32.DLL") == ws);
    /* a function of another DLL is not found through this one */
    SetLastError(0);
    check_num("wrong_dll_fails", GetProcAddress(ws, "GetSystemMetrics") == NULL && GetLastError() == ERROR_PROC_NOT_FOUND, GetLastError());
    HMODULE user = LoadLibraryA("user32");
    /* a console app only finds the user32 functions that need no window server */
    CharUpperBuffAFn upper = user ? (CharUpperBuffAFn)(void *)GetProcAddress(user, "CharUpperBuffA") : NULL;
    char word[] = "abc";
    check("user32_by_name", upper && upper(word, 2) == 2 && word[0] == 'A' && word[1] == 'B' && word[2] == 'c');
    /* a name two DLLs export is found through each of them */
    HMODULE nt = LoadLibraryA("ntdll.dll");
    check("ntdll_export", nt && GetProcAddress(nt, "VerSetConditionMask") != NULL);
    HMODULE k32 = GetModuleHandleA("kernel32.dll");
    check("kernel32_export", k32 && GetProcAddress(k32, "VerSetConditionMask") != NULL);
    /* and kernel32 doesn't hand out another DLL's functions */
    check("kernel32_not_user32", k32 && GetProcAddress(k32, "GetSystemMetrics") == NULL);
    SetLastError(0);
    check_num("unknown_dll_fails", LoadLibraryA("d3d12.dll") == NULL && GetLastError() == ERROR_MOD_NOT_FOUND, GetLastError());
    SetLastError(0);
    check_num("unknown_proc_fails", GetProcAddress(ws, "NoSuchFunction") == NULL && GetLastError() == ERROR_PROC_NOT_FOUND, GetLastError());
    finish("runtime_imports");
}
