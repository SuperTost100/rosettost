/* Winsock in a 32-bit app over 127.0.0.1: WSADATA's x86 layout, a listening socket, a client
 * thread, select with x86 fd_sets, send/recv, getsockname/getpeername, getaddrinfo's x86
 * addrinfo list, gethostbyname's x86 hostent and inet_ntoa. Prints one line per check. */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <stdio.h>
#include <string.h>

static unsigned short g_port;

static DWORD WINAPI client(void *param) {
    (void)param;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in to;
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons(g_port);
    to.sin_addr.s_addr = inet_addr("127.0.0.1");
    if (connect(s, (struct sockaddr *)&to, sizeof(to)) != 0) return 1;
    send(s, "ping", 4, 0);
    char buf[8] = {0};
    int n = recv(s, buf, sizeof(buf) - 1, 0);
    closesocket(s);
    return n == 4 && strcmp(buf, "pong") == 0 ? 0 : 2;
}

int main(void) {
    WSADATA wd;
    memset(&wd, 0xAA, sizeof(wd));
    int st = WSAStartup(MAKEWORD(2, 2), &wd);
    printf("startup=%d version=%d.%d desc=%d\n", st, LOBYTE(wd.wVersion), HIBYTE(wd.wVersion), wd.szDescription[0] != (char)0xAA && wd.szDescription[0] != 0);

    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = inet_addr("127.0.0.1");
    bind(ls, (struct sockaddr *)&sa, sizeof(sa));
    int salen = sizeof(sa);
    getsockname(ls, (struct sockaddr *)&sa, &salen);
    g_port = ntohs(sa.sin_port);
    listen(ls, 1);
    printf("listen port_set=%d addr=%s\n", g_port != 0, inet_ntoa(sa.sin_addr));

    HANDLE th = CreateThread(NULL, 0, client, NULL, 0, NULL);
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(ls, &rfds);
    struct timeval tv = {10, 0};
    int ready = select(0, &rfds, NULL, NULL, &tv);
    printf("select=%d isset=%d count=%u\n", ready, FD_ISSET(ls, &rfds) != 0, rfds.fd_count);
    struct sockaddr_in peer;
    int plen = sizeof(peer);
    SOCKET cs = accept(ls, (struct sockaddr *)&peer, &plen);
    char buf[8] = {0};
    int n = recv(cs, buf, sizeof(buf) - 1, 0);
    send(cs, "pong", 4, 0);
    struct sockaddr_in pn;
    int pnlen = sizeof(pn);
    getpeername(cs, (struct sockaddr *)&pn, &pnlen);
    WaitForSingleObject(th, INFINITE);
    DWORD code = 9;
    GetExitCodeThread(th, &code);
    printf("recv=%d %s peer=%s client=%lu\n", n, buf, inet_ntoa(pn.sin_addr), code);
    closesocket(cs);
    closesocket(ls);

    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_NUMERICHOST;
    int gai = getaddrinfo("127.0.0.1", "8080", &hints, &res);
    int nodes = 0, port = 0, fam = 0;
    for (struct addrinfo *a = res; a; a = a->ai_next) {
        nodes++;
        fam = a->ai_family;
        port = ntohs(((struct sockaddr_in *)a->ai_addr)->sin_port);
    }
    printf("getaddrinfo=%d nodes_ok=%d family=%d port=%d addrlen=%d\n", gai, nodes >= 1, fam, port, res ? (int)res->ai_addrlen : -1);
    freeaddrinfo(res);
    struct hostent *he = gethostbyname("127.0.0.1");
    printf("hostent type=%d len=%d addr=%s\n", he ? he->h_addrtype : -1, he ? he->h_length : -1,
           he ? inet_ntoa(*(struct in_addr *)he->h_addr_list[0]) : "none");
    printf("cleanup=%d\n", WSACleanup());
    printf("sockets=ok\n");
    return 0;
}
