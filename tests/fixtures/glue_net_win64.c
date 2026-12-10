/* Winsock: TCP over 127.0.0.1 with getaddrinfo, non-blocking connect and select, refused
   connects in exceptfds, WSAEventSelect, WSAPoll, UDP, socket options, overlapped AcceptEx and
   WSARecv with CancelIoEx, name and address helpers, and WSA error codes. */
#define _WIN32_WINNT 0x0A00
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include "glue_common.h"

ULONG WINAPI if_nametoindex(PCSTR name);

static unsigned short port_of(SOCKET s) {
    struct sockaddr_in a; int len = sizeof(a);
    if (getsockname(s, (struct sockaddr *)&a, &len) != 0) return 0;
    return ntohs(a.sin_port);
}

static SOCKET tcp_listener(unsigned short *port) {
    struct addrinfo hints, *res = NULL;
    zero(&hints, sizeof(hints));
    hints.ai_family = AF_INET; hints.ai_socktype = SOCK_STREAM; hints.ai_flags = AI_PASSIVE | AI_NUMERICHOST;
    if (getaddrinfo("127.0.0.1", "0", &hints, &res) != 0 || !res) return INVALID_SOCKET;
    SOCKET s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (s == INVALID_SOCKET || bind(s, res->ai_addr, (int)res->ai_addrlen) != 0 || listen(s, 8) != 0) { freeaddrinfo(res); return INVALID_SOCKET; }
    freeaddrinfo(res);
    *port = port_of(s);
    return s;
}

static int connect_to(SOCKET s, unsigned short port) {
    struct sockaddr_in a; zero(&a, sizeof(a));
    a.sin_family = AF_INET; a.sin_port = htons(port); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return connect(s, (struct sockaddr *)&a, sizeof(a));
}

static DWORD wait_event(WSAEVENT ev, SOCKET s, long *events, int *errs) {
    DWORD r = WSAWaitForMultipleEvents(1, &ev, FALSE, 5000, FALSE);
    WSANETWORKEVENTS ne; zero(&ne, sizeof(ne));
    if (r == WSA_WAIT_EVENT_0 && WSAEnumNetworkEvents(s, ev, &ne) == 0) {
        *events = ne.lNetworkEvents;
        for (int i = 0; i < FD_MAX_EVENTS; i++) errs[i] = ne.iErrorCode[i];
    }
    return r;
}

static char g_buf[256];

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    WSADATA wsa;
    check("socket_before_startup_fails", socket(AF_INET, SOCK_STREAM, 0) == INVALID_SOCKET && WSAGetLastError() == WSANOTINITIALISED);
    check("wsa_startup", WSAStartup(MAKEWORD(2, 2), &wsa) == 0 && wsa.wVersion == 0x0202 && wsa.wHighVersion == 0x0202);

    /* TCP: listener, non-blocking connect, select for writability, accept. */
    unsigned short port = 0;
    SOCKET lst = tcp_listener(&port);
    check("tcp_listener", lst != INVALID_SOCKET && port != 0);
    SOCKET cli = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    int acc = 0, acc_len = sizeof(acc);
    check("so_acceptconn_listener", getsockopt(lst, SOL_SOCKET, SO_ACCEPTCONN, (char *)&acc, &acc_len) == 0 && acc == 1);
    acc = 1; acc_len = sizeof(acc);
    check("so_acceptconn_other", getsockopt(cli, SOL_SOCKET, SO_ACCEPTCONN, (char *)&acc, &acc_len) == 0 && acc == 0);
    /* A second handle to the listener listens too. The test runner sets this variable on hosts
       whose kernel answers SO_ACCEPTCONN; elsewhere the glue only knows what listen recorded. */
    if (GetEnvironmentVariableA("ROSETTOST_TEST_KERNEL_ACCEPTCONN", g_buf, sizeof(g_buf)) > 0) {
        HANDLE dup = NULL;
        acc = 0; acc_len = sizeof(acc);
        check("so_acceptconn_duplicate",
              DuplicateHandle(GetCurrentProcess(), (HANDLE)lst, GetCurrentProcess(), &dup, 0, FALSE, DUPLICATE_SAME_ACCESS)
              && getsockopt((SOCKET)dup, SOL_SOCKET, SO_ACCEPTCONN, (char *)&acc, &acc_len) == 0 && acc == 1);
        if (dup) CloseHandle(dup);
    }
    u_long nb = 1;
    check("fionbio", ioctlsocket(cli, FIONBIO, &nb) == 0);
    int r = connect_to(cli, port);
    check_num("nonblocking_connect_would_block", r == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK, (unsigned)WSAGetLastError());
    fd_set wr, ex; FD_ZERO(&wr); FD_ZERO(&ex); FD_SET(cli, &wr); FD_SET(cli, &ex);
    struct timeval tv = { 5, 0 };
    r = select(0, NULL, &wr, &ex, &tv);
    check_num("select_connected_writable", r == 1 && FD_ISSET(cli, &wr) && !FD_ISSET(cli, &ex), (unsigned)r);
    struct sockaddr_in peer; int plen = sizeof(peer);
    SOCKET srv = accept(lst, (struct sockaddr *)&peer, &plen);
    check("accept", srv != INVALID_SOCKET && plen == sizeof(peer) && peer.sin_family == AF_INET && peer.sin_addr.s_addr == htonl(INADDR_LOOPBACK));

    /* Data both ways. */
    check("send_client", send(cli, "hello", 5, 0) == 5);
    fd_set rd; FD_ZERO(&rd); FD_SET(srv, &rd);
    tv.tv_sec = 5; tv.tv_usec = 0;
    check("select_readable", select(0, &rd, NULL, NULL, &tv) == 1 && FD_ISSET(srv, &rd));
    u_long avail = 0;
    check_num("fionread", ioctlsocket(srv, FIONREAD, &avail) == 0 && avail == 5, avail);
    zero(g_buf, sizeof(g_buf));
    check("recv_server", recv(srv, g_buf, sizeof(g_buf), 0) == 5 && seq(g_buf, "hello"));
    check("send_server", send(srv, "world", 5, 0) == 5);
    FD_ZERO(&rd); FD_SET(cli, &rd);
    select(0, &rd, NULL, NULL, &tv);
    zero(g_buf, sizeof(g_buf));
    check("recv_client", recv(cli, g_buf, sizeof(g_buf), 0) == 5 && seq(g_buf, "world"));
    r = recv(cli, g_buf, sizeof(g_buf), 0);
    check_num("nonblocking_recv_would_block", r == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK, (unsigned)WSAGetLastError());
    check("shutdown_send", shutdown(cli, SD_SEND) == 0);
    check("recv_end_of_stream", recv(srv, g_buf, sizeof(g_buf), 0) == 0);

    /* WSAPoll sees data waiting. */
    send(srv, "p", 1, 0);
    WSAPOLLFD pfd; pfd.fd = cli; pfd.events = POLLRDNORM; pfd.revents = 0;
    r = WSAPoll(&pfd, 1, 5000);
    check_num("wsapoll_readable", r == 1 && (pfd.revents & POLLRDNORM), (unsigned)pfd.revents);
    closesocket(cli); closesocket(srv);

    /* A refused connect shows up in exceptfds with SO_ERROR = WSAECONNREFUSED. */
    unsigned short dead = 0;
    SOCKET tmp = tcp_listener(&dead);
    closesocket(tmp);
    cli = socket(AF_INET, SOCK_STREAM, 0);
    ioctlsocket(cli, FIONBIO, &nb);
    r = connect_to(cli, dead);
    int werr = WSAGetLastError();
    FD_ZERO(&wr); FD_ZERO(&ex); FD_SET(cli, &wr); FD_SET(cli, &ex);
    tv.tv_sec = 5;
    r = (r == SOCKET_ERROR && werr == WSAEWOULDBLOCK) ? select(0, NULL, &wr, &ex, &tv) : -2;
    check_num("refused_in_exceptfds", r == 1 && FD_ISSET(cli, &ex) && !FD_ISSET(cli, &wr), (unsigned)r);
    int soerr = 0, slen = sizeof(soerr);
    check_num("refused_so_error", getsockopt(cli, SOL_SOCKET, SO_ERROR, (char *)&soerr, &slen) == 0 && soerr == WSAECONNREFUSED, (unsigned)soerr);
    closesocket(cli);

    /* select times out; empty sets are invalid. */
    SOCKET idle = socket(AF_INET, SOCK_DGRAM, 0);
    FD_ZERO(&rd); FD_SET(idle, &rd);
    tv.tv_sec = 0; tv.tv_usec = 50000;
    DWORD t0 = GetTickCount();
    r = select(0, &rd, NULL, NULL, &tv);
    check_num("select_timeout", r == 0 && GetTickCount() - t0 >= 40, (unsigned)r);
    FD_ZERO(&rd);
    check("select_empty_sets_invalid", select(0, &rd, NULL, NULL, &tv) == SOCKET_ERROR && WSAGetLastError() == WSAEINVAL);
    closesocket(idle);

    /* WSAEventSelect: FD_ACCEPT, then FD_READ and FD_CLOSE on the accepted socket. */
    {
        unsigned short p2 = 0;
        SOCKET l2 = tcp_listener(&p2);
        WSAEVENT ev = WSACreateEvent();
        check("event_select_listener", WSAEventSelect(l2, ev, FD_ACCEPT) == 0);
        check("event_not_signaled_yet", WSAWaitForMultipleEvents(1, &ev, FALSE, 20, FALSE) == WSA_WAIT_TIMEOUT);
        SOCKET c2 = socket(AF_INET, SOCK_STREAM, 0);
        check("blocking_connect", connect_to(c2, p2) == 0);
        long evs = 0; int errs[FD_MAX_EVENTS];
        DWORD w = wait_event(ev, l2, &evs, errs);
        check_num("fd_accept", w == WSA_WAIT_EVENT_0 && (evs & FD_ACCEPT), (unsigned)evs);
        SOCKET s2 = accept(l2, NULL, NULL);
        check("accept_after_event", s2 != INVALID_SOCKET);
        WSAEVENT ev2 = WSACreateEvent();
        check("event_select_stream", WSAEventSelect(s2, ev2, FD_READ | FD_CLOSE) == 0);
        u_long blk = 0;
        check("event_selected_stays_nonblocking", ioctlsocket(s2, FIONBIO, &blk) == SOCKET_ERROR && WSAGetLastError() == WSAEINVAL);
        send(c2, "x", 1, 0);
        evs = 0;
        w = wait_event(ev2, s2, &evs, errs);
        check_num("fd_read", w == WSA_WAIT_EVENT_0 && (evs & FD_READ), (unsigned)evs);
        char ch = 0;
        check("recv_after_fd_read", recv(s2, &ch, 1, 0) == 1 && ch == 'x');
        closesocket(c2);
        evs = 0;
        w = wait_event(ev2, s2, &evs, errs);
        check_num("fd_close", w == WSA_WAIT_EVENT_0 && (evs & FD_CLOSE) && errs[FD_CLOSE_BIT] == 0, (unsigned)evs);
        closesocket(s2); closesocket(l2);
        WSACloseEvent(ev); WSACloseEvent(ev2);
    }

    /* UDP. */
    {
        SOCKET u1 = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP), u2 = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        struct sockaddr_in a; zero(&a, sizeof(a));
        a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        bind(u1, (struct sockaddr *)&a, sizeof(a)); bind(u2, (struct sockaddr *)&a, sizeof(a));
        unsigned short p1 = port_of(u1), p2 = port_of(u2);
        a.sin_port = htons(p2);
        check("sendto", sendto(u1, "dgram", 5, 0, (struct sockaddr *)&a, sizeof(a)) == 5);
        struct sockaddr_in from; int flen = sizeof(from);
        zero(g_buf, sizeof(g_buf));
        check("recvfrom", recvfrom(u2, g_buf, sizeof(g_buf), 0, (struct sockaddr *)&from, &flen) == 5 && seq(g_buf, "dgram") && ntohs(from.sin_port) == p1 && flen == sizeof(from));
        DWORD tmo = 100;
        check("set_rcvtimeo", setsockopt(u2, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tmo, sizeof(tmo)) == 0);
        DWORD got_tmo = 0; int olen = sizeof(got_tmo);
        check_num("get_rcvtimeo", getsockopt(u2, SOL_SOCKET, SO_RCVTIMEO, (char *)&got_tmo, &olen) == 0 && got_tmo == 100 && olen == 4, got_tmo);
        r = recv(u2, g_buf, sizeof(g_buf), 0);
        check_num("recv_timeout_wsaetimedout", r == SOCKET_ERROR && WSAGetLastError() == WSAETIMEDOUT, (unsigned)WSAGetLastError());
        BOOL on = TRUE; BOOL got_on = FALSE; olen = sizeof(got_on);
        check("reuseaddr", setsockopt(u1, SOL_SOCKET, SO_REUSEADDR, (const char *)&on, sizeof(on)) == 0
              && getsockopt(u1, SOL_SOCKET, SO_REUSEADDR, (char *)&got_on, &olen) == 0 && got_on == TRUE);
        int ty = 0; olen = sizeof(ty);
        check("so_type", getsockopt(u1, SOL_SOCKET, SO_TYPE, (char *)&ty, &olen) == 0 && ty == SOCK_DGRAM);
        check("unknown_option", setsockopt(u1, SOL_SOCKET, 0x3000, (const char *)&on, sizeof(on)) == SOCKET_ERROR && WSAGetLastError() == WSAENOPROTOOPT);
        /* A datagram larger than the buffer: the start arrives and the call fails with WSAEMSGSIZE. */
        sendto(u1, "toolong", 7, 0, (struct sockaddr *)&a, sizeof(a));
        zero(g_buf, sizeof(g_buf));
        r = recv(u2, g_buf, 3, 0);
        check_num("recv_truncated_wsaemsgsize", r == SOCKET_ERROR && WSAGetLastError() == WSAEMSGSIZE && g_buf[0] == 't' && g_buf[2] == 'o' && g_buf[3] == 0, (unsigned)WSAGetLastError());
        sendto(u1, "toolong", 7, 0, (struct sockaddr *)&a, sizeof(a));
        WSABUF wb; wb.buf = g_buf; wb.len = 4;
        DWORD wgot = 0, wfl = 0;
        r = WSARecv(u2, &wb, 1, &wgot, &wfl, NULL, NULL);
        check_num("wsarecv_truncated_wsaemsgsize", r == SOCKET_ERROR && WSAGetLastError() == WSAEMSGSIZE, (unsigned)WSAGetLastError());
        /* An empty datagram is readable data, not a close. */
        WSAEVENT uev = WSACreateEvent();
        WSAEventSelect(u2, uev, FD_READ | FD_CLOSE);
        sendto(u1, "", 0, 0, (struct sockaddr *)&a, sizeof(a));
        DWORD uw = WSAWaitForMultipleEvents(1, &uev, FALSE, 2000, FALSE);
        WSANETWORKEVENTS une; zero(&une, sizeof(une));
        WSAEnumNetworkEvents(u2, uev, &une);
        check_num("empty_datagram_fd_read", uw == WSA_WAIT_EVENT_0 && (une.lNetworkEvents & FD_READ) && !(une.lNetworkEvents & FD_CLOSE), (unsigned)une.lNetworkEvents);
        WSAEventSelect(u2, uev, 0);
        WSACloseEvent(uev);
        closesocket(u1); closesocket(u2);
    }

    /* Overlapped calls, as Go's network poller makes them. */
    {
        unsigned short oport = 0;
        SOCKET ol = tcp_listener(&oport);
        SOCKET oa = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, NULL, 0, WSA_FLAG_OVERLAPPED);
        /* Go finds them by name in mswsock.dll. */
        HMODULE mswsock = LoadLibraryA("mswsock.dll");
        LPFN_ACCEPTEX accept_ex = mswsock ? (LPFN_ACCEPTEX)(void *)GetProcAddress(mswsock, "AcceptEx") : NULL;
        LPFN_GETACCEPTEXSOCKADDRS get_addrs = mswsock ? (LPFN_GETACCEPTEXSOCKADDRS)(void *)GetProcAddress(mswsock, "GetAcceptExSockaddrs") : NULL;
        check("accept_ex_pointers", accept_ex && get_addrs);
        /* A local address block larger than the remote one: GetAcceptExSockaddrs finds both
           where AcceptEx put them. */
        enum { LOCAL = sizeof(struct sockaddr_in6) + 16, REMOTE = sizeof(struct sockaddr_in) + 16 };
        static char abuf[LOCAL + REMOTE];
        OVERLAPPED aov; zero(&aov, sizeof(aov));
        aov.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
        DWORD ab = 0, aflags = 0;
        BOOL started = accept_ex && accept_ex(ol, oa, abuf, 0, LOCAL, REMOTE, &ab, &aov);
        check_num("accept_ex_pending", !started && WSAGetLastError() == WSA_IO_PENDING, (unsigned)WSAGetLastError());
        SOCKET oc = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        connect_to(oc, oport);
        check("accept_ex_completes", WaitForSingleObject(aov.hEvent, 5000) == WAIT_OBJECT_0 && WSAGetOverlappedResult(ol, &aov, &ab, FALSE, &aflags));
        struct sockaddr *la = NULL, *ra = NULL;
        int lal = 0, ral = 0;
        if (get_addrs) get_addrs(abuf, 0, LOCAL, REMOTE, &la, &lal, &ra, &ral);
        check_num("accept_ex_addresses", la && ra && la->sa_family == AF_INET && ra->sa_family == AF_INET
                  && ntohs(((struct sockaddr_in *)la)->sin_port) == oport && ntohs(((struct sockaddr_in *)ra)->sin_port) == port_of(oc), (unsigned)ral);
        /* CancelIoEx ends a pending WSARecv, also once an overlapped pipe exists. */
        static char rb[16];
        WSABUF rwb; rwb.buf = rb; rwb.len = sizeof(rb);
        OVERLAPPED rov; zero(&rov, sizeof(rov));
        rov.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
        DWORD rgot = 0, rfl = 0;
        r = WSARecv(oa, &rwb, 1, &rgot, &rfl, &rov, NULL);
        check_num("wsarecv_pending", r == SOCKET_ERROR && WSAGetLastError() == WSA_IO_PENDING, (unsigned)WSAGetLastError());
        HANDLE pipe = CreateNamedPipeA("\\\\.\\pipe\\rosettost-net-cancel", PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED, PIPE_TYPE_BYTE, 1, 512, 512, 0, NULL);
        check("overlapped_pipe", pipe != INVALID_HANDLE_VALUE);
        check_num("cancel_io_ex_socket", CancelIoEx((HANDLE)oa, &rov), GetLastError());
        DWORD cgot = 0, cfl = 0;
        BOOL ended = WaitForSingleObject(rov.hEvent, 5000) == WAIT_OBJECT_0;
        BOOL cok = ended && WSAGetOverlappedResult(oa, &rov, &cgot, FALSE, &cfl);
        check_num("wsarecv_cancelled", ended && !cok && WSAGetLastError() == WSA_OPERATION_ABORTED, (unsigned)WSAGetLastError());
        /* Nothing is sent, so the connection must not wait for the cancelled receive. */
        closesocket(oc);
        oc = INVALID_SOCKET;
        CloseHandle(pipe);
        CloseHandle(aov.hEvent);
        CloseHandle(rov.hEvent);
        closesocket(oa); closesocket(ol);
    }

    /* Names and addresses. */
    char host[256];
    check("gethostname", gethostname(host, sizeof(host)) == 0 && host[0] != 0);
    check("gethostname_too_small", gethostname(host, 1) == SOCKET_ERROR && WSAGetLastError() == WSAEFAULT);
    struct in_addr ia;
    check("inet_pton", inet_pton(AF_INET, "10.1.2.3", &ia) == 1 && ia.S_un.S_un_b.s_b1 == 10 && ia.S_un.S_un_b.s_b4 == 3);
    char txt[64];
    check("inet_ntop", inet_ntop(AF_INET, &ia, txt, sizeof(txt)) != NULL && seq(txt, "10.1.2.3"));
    check("inet_addr", inet_addr("1.2.3.4") == 0x04030201u && inet_addr("bogus") == INADDR_NONE);
    ia.s_addr = inet_addr("192.168.0.9");
    check("inet_ntoa", seq(inet_ntoa(ia), "192.168.0.9"));
    struct sockaddr_in na; zero(&na, sizeof(na));
    na.sin_family = AF_INET; na.sin_port = htons(80); na.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    char nh[64], ns[16];
    check("getnameinfo_numeric", getnameinfo((struct sockaddr *)&na, sizeof(na), nh, sizeof(nh), ns, sizeof(ns), NI_NUMERICHOST | NI_NUMERICSERV) == 0 && seq(nh, "127.0.0.1") && seq(ns, "80"));
    DWORD slen2 = sizeof(txt);
    check("address_to_string", WSAAddressToStringA((struct sockaddr *)&na, sizeof(na), NULL, txt, &slen2) == 0 && seq(txt, "127.0.0.1:80"));
    struct sockaddr_in back; int blen = sizeof(back);
    check("string_to_address", WSAStringToAddressA("10.0.0.7:443", AF_INET, NULL, (struct sockaddr *)&back, &blen) == 0 && ntohs(back.sin_port) == 443 && back.sin_addr.s_addr == inet_addr("10.0.0.7"));
    struct addrinfo hints, *res = NULL;
    zero(&hints, sizeof(hints));
    hints.ai_family = AF_UNSPEC; hints.ai_flags = AI_NUMERICHOST; hints.ai_socktype = SOCK_STREAM;
    check("getaddrinfo_ipv6_layout", getaddrinfo("::1", "8080", &hints, &res) == 0 && res && res->ai_family == AF_INET6 && res->ai_addrlen == 28
          && res->ai_addr->sa_family == AF_INET6 && ntohs(((struct sockaddr_in6 *)res->ai_addr)->sin6_port) == 8080);
    if (res) freeaddrinfo(res);
    check("getaddrinfo_unknown_host", getaddrinfo("no-such-host.invalid", NULL, NULL, &res) == WSAHOST_NOT_FOUND);
    check("if_nametoindex", if_nametoindex("lo") != 0 || if_nametoindex("lo0") != 0);

    /* Errors for something that is not a socket. */
    r = send((SOCKET)12345, "x", 1, 0);
    check_num("not_a_socket", r == SOCKET_ERROR && WSAGetLastError() == WSAENOTSOCK, (unsigned)WSAGetLastError());
    WSASetLastError(1234);
    check("set_last_error", WSAGetLastError() == 1234);

    closesocket(lst);
    check("wsa_cleanup", WSACleanup() == 0);
    finish("glue_net");
}
