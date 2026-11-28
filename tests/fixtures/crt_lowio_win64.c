/* msvcrt's low-level I/O table as Perl uses it: __pioinfo entries mirror the descriptors, and
   after closesocket Perl clears the entry's handle so that _close (or fclose) frees the
   descriptor without closing the socket again. Also WSCEnumProtocols and WSASocket with the
   protocol info it returns, which is how Perl makes its sockets. */
#include <winsock2.h>
#include <windows.h>
#include <ws2spi.h>
#include <io.h>
#include <fcntl.h>
#include "crt_common.h"

/* msvcrt.dll's ioinfo on x64: 56 bytes. */
typedef struct {
    intptr_t osfhnd;
    char osfile;
    char pipech;
    int lockinitflag;
    CRITICAL_SECTION lock;
} ioinfo;
__declspec(dllimport) extern ioinfo *__pioinfo[];
#define PIOINFO(fd) (__pioinfo[(fd) >> 5] + ((fd) & 31))
#define FOPEN 0x01
#define FPIPE 0x08
#define FTEXT 0x80

static SOCKET ifs_socket(void) {
    DWORD len = 0;
    int err = 0;
    int r = WSCEnumProtocols(NULL, NULL, &len, &err);
    check("wsc_size_query", r == SOCKET_ERROR && err == WSAENOBUFS && len == 4 * sizeof(WSAPROTOCOL_INFOW));
    WSAPROTOCOL_INFOW *p = (WSAPROTOCOL_INFOW*)malloc(len);
    int n = WSCEnumProtocols(NULL, p, &len, &err);
    check("wsc_enumerates", n == 4);
    SOCKET s = INVALID_SOCKET;
    int tcp4 = -1;
    for (int i = 0; i < n; i++)
        if (p[i].iAddressFamily == AF_INET && p[i].iSocketType == SOCK_STREAM && p[i].iProtocol == IPPROTO_TCP) tcp4 = i;
    check("wsc_tcp_ifs", tcp4 >= 0 && (p[tcp4].dwServiceFlags1 & XP1_IFS_HANDLES) && p[tcp4].iMaxSockAddr == 16 &&
          p[tcp4].ProtocolChain.ChainLen == BASE_PROTOCOL && wcscmp(p[tcp4].szProtocol, L"MSAFD Tcpip [TCP/IP]") == 0);
    if (tcp4 >= 0) {
        /* Perl converts the info to the A layout; the fields before szProtocol are the same. */
        WSAPROTOCOL_INFOA a;
        memcpy(&a, &p[tcp4], offsetof(WSAPROTOCOL_INFOA, szProtocol));
        strcpy(a.szProtocol, "MSAFD Tcpip [TCP/IP]");
        s = WSASocketA(FROM_PROTOCOL_INFO, FROM_PROTOCOL_INFO, FROM_PROTOCOL_INFO, &a, 0, 0);
    }
    check("wsasocket_from_info", s != INVALID_SOCKET);
    int udp_only[] = { IPPROTO_UDP, 0 };
    len = 4 * sizeof(WSAPROTOCOL_INFOW);
    n = WSCEnumProtocols(udp_only, p, &len, &err);
    check("wsc_filter", n == 2 && p[0].iProtocol == IPPROTO_UDP && p[1].iProtocol == IPPROTO_UDP && len == 2 * sizeof(WSAPROTOCOL_INFOW));
    free(p);
    return s;
}

int main(void) {
    WSADATA wd;
    WSAStartup(MAKEWORD(2, 2), &wd);

    check("stdout_entry", __pioinfo[0] && (PIOINFO(1)->osfile & FOPEN) && PIOINFO(1)->osfhnd == _get_osfhandle(1));

    int fd = _open("lowio_text.txt", _O_CREAT | _O_RDWR | _O_TRUNC, 0600);
    check("open_entry", fd >= 0 && __pioinfo[fd >> 5] && (PIOINFO(fd)->osfile & FOPEN) && (PIOINFO(fd)->osfile & FTEXT) &&
          PIOINFO(fd)->osfhnd == _get_osfhandle(fd) && PIOINFO(fd)->osfhnd != -1);
    int bfd = _open("lowio_bin.txt", _O_CREAT | _O_RDWR | _O_TRUNC | _O_BINARY, 0600);
    check("binary_entry", bfd >= 0 && (PIOINFO(bfd)->osfile & FOPEN) && !(PIOINFO(bfd)->osfile & FTEXT));
    _close(bfd);
    check("close_frees_entry", PIOINFO(bfd)->osfile == 0 && PIOINFO(bfd)->osfhnd == -1);

    /* An entry whose handle the app cleared: _close frees it and the handle stays open. */
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    PIOINFO(fd)->osfhnd = (intptr_t)INVALID_HANDLE_VALUE;
    check("get_osfhandle_sees_table", _get_osfhandle(fd) == -1);
    check("close_detached", _close(fd) == 0 && PIOINFO(fd)->osfile == 0);
    DWORD w = 0;
    check("handle_survives_detached_close", WriteFile(h, "abc", 3, &w, NULL) && w == 3);
    CloseHandle(h);

    int pfd[2];
    check("pipe_entries", _pipe(pfd, 256, _O_BINARY) == 0 && (PIOINFO(pfd[0])->osfile & FPIPE) && (PIOINFO(pfd[1])->osfile & FPIPE));
    int d = _dup(pfd[1]);
    check("dup_entry", d >= 0 && (PIOINFO(d)->osfile & FOPEN) && PIOINFO(d)->osfhnd == _get_osfhandle(d));
    _close(d); _close(pfd[0]); _close(pfd[1]);

    /* Perl's my_close: closesocket, clear the handle, then _close. */
    SOCKET s = ifs_socket();
    int sfd = _open_osfhandle((intptr_t)s, _O_RDWR | _O_BINARY);
    check("socket_fd_entry", sfd >= 0 && PIOINFO(sfd)->osfhnd == (intptr_t)s && (PIOINFO(sfd)->osfile & FOPEN));
    check("closesocket", closesocket(s) == 0);
    PIOINFO(sfd)->osfhnd = (intptr_t)INVALID_HANDLE_VALUE;
    errno = 0;
    check("close_after_closesocket", _close(sfd) == 0 && errno == 0);

    /* Perl's my_fclose: the same through a FILE. */
    SOCKET s2 = WSASocketA(AF_INET, SOCK_STREAM, IPPROTO_TCP, NULL, 0, 0);
    int sfd2 = _open_osfhandle((intptr_t)s2, _O_RDWR | _O_BINARY);
    FILE *f = _fdopen(sfd2, "r+b");
    check("fdopen_socket", f != NULL);
    closesocket(s2);
    PIOINFO(sfd2)->osfhnd = (intptr_t)INVALID_HANDLE_VALUE;
    check("fclose_after_closesocket", fclose(f) == 0);

    FILE *g = fopen("lowio_text.txt", "r");
    check("fopen_after", g != NULL && (PIOINFO(_fileno(g))->osfile & FOPEN));
    if (g) fclose(g);
    _unlink("lowio_text.txt");
    _unlink("lowio_bin.txt");
    WSACleanup();
    return finish("crt_lowio");
}
