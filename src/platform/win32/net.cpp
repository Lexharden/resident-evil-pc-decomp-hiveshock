// net.cpp - Windows (Winsock 2) implementation of the plat_net_* calls.
//
// Port-added for the HiveShock bridge (src/game/hiveshock/). Every socket is
// non-blocking: the game polls them once per frame and never waits. Winsock is
// started on first use; the process exit releases it.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include "../platform.h"

#include <string.h>

#pragma comment(lib, "ws2_32.lib")

static BOOL s_wsaStarted = FALSE;

static BOOL net_startup(void)
{
    if (s_wsaStarted) return TRUE;
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return FALSE;
    s_wsaStarted = TRUE;
    return TRUE;
}

static int net_set_nonblocking(SOCKET s)
{
    u_long on = 1;
    return ioctlsocket(s, FIONBIO, &on) == 0 ? 0 : -1;
}

int plat_net_listen(int port, BOOL anyInterface)
{
    if (!net_startup()) return PLAT_SOCKET_NONE;
    const SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return PLAT_SOCKET_NONE;

    // Unlike SO_REUSEADDR on POSIX, Winsock's would let a second process take
    // the same port; exclusive use is what a single game instance wants.
    BOOL one = TRUE;
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*)&one, sizeof(one));

    sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)port);
    addr.sin_addr.s_addr = htonl(anyInterface ? INADDR_ANY : INADDR_LOOPBACK);

    if (bind(s, (sockaddr*)&addr, sizeof(addr)) != 0 || listen(s, 8) != 0 ||
        net_set_nonblocking(s) != 0) {
        closesocket(s);
        return PLAT_SOCKET_NONE;
    }
    return (int)s;
}

int plat_net_accept(int listener)
{
    if (listener < 0) return PLAT_SOCKET_NONE;
    const SOCKET s = accept((SOCKET)listener, NULL, NULL);
    if (s == INVALID_SOCKET) return PLAT_SOCKET_NONE;
    if (net_set_nonblocking(s) != 0) {
        closesocket(s);
        return PLAT_SOCKET_NONE;
    }
    return (int)s;
}

int plat_net_connect_start(const char* host, int port)
{
    if (!net_startup()) return PLAT_SOCKET_NONE;

    sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) return PLAT_SOCKET_NONE;

    const SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return PLAT_SOCKET_NONE;
    if (net_set_nonblocking(s) != 0) {
        closesocket(s);
        return PLAT_SOCKET_NONE;
    }
    BOOL one = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one));

    if (connect(s, (sockaddr*)&addr, sizeof(addr)) != 0 &&
        WSAGetLastError() != WSAEWOULDBLOCK) {
        closesocket(s);
        return PLAT_SOCKET_NONE;
    }
    return (int)s;
}

int plat_net_connect_poll(int sock)
{
    if (sock < 0) return -1;
    fd_set writable, failed;
    FD_ZERO(&writable);
    FD_ZERO(&failed);
    FD_SET((SOCKET)sock, &writable);
    FD_SET((SOCKET)sock, &failed);
    timeval zero = { 0, 0 };
    const int n = select(0, NULL, &writable, &failed, &zero);
    if (n == 0) return 0;
    if (n < 0 || FD_ISSET((SOCKET)sock, &failed)) return -1;
    return FD_ISSET((SOCKET)sock, &writable) ? 1 : 0;
}

int plat_net_recv(int sock, void* buffer, int size)
{
    if (sock < 0) return -1;
    const int n = recv((SOCKET)sock, (char*)buffer, size, 0);
    if (n > 0) return n;
    if (n == 0) return -1;                                   // orderly close
    return WSAGetLastError() == WSAEWOULDBLOCK ? 0 : -1;
}

int plat_net_send(int sock, const void* data, int size)
{
    if (sock < 0) return -1;
    const int n = send((SOCKET)sock, (const char*)data, size, 0);
    if (n >= 0) return n;
    return WSAGetLastError() == WSAEWOULDBLOCK ? 0 : -1;
}

void plat_net_close(int sock)
{
    if (sock >= 0) closesocket((SOCKET)sock);
}
