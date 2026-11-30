// net.cpp - Linux (BSD sockets) implementation of the plat_net_* calls.
//
// Port-added for the HiveShock bridge (src/game/hiveshock/). Every socket is
// non-blocking: the game polls them once per frame and never waits.
#include "../platform.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int net_set_nonblocking(int s)
{
    const int flags = fcntl(s, F_GETFL, 0);
    if (flags < 0) return -1;
    return fcntl(s, F_SETFL, flags | O_NONBLOCK);
}

int plat_net_listen(int port, BOOL anyInterface)
{
    const int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return PLAT_SOCKET_NONE;

    // A game restarted right after closing must get its port back at once.
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)port);
    addr.sin_addr.s_addr = htonl(anyInterface ? INADDR_ANY : INADDR_LOOPBACK);

    if (bind(s, (sockaddr*)&addr, sizeof(addr)) != 0 || listen(s, 8) != 0 ||
        net_set_nonblocking(s) != 0) {
        close(s);
        return PLAT_SOCKET_NONE;
    }
    return s;
}

int plat_net_accept(int listener)
{
    if (listener < 0) return PLAT_SOCKET_NONE;
    const int s = accept(listener, NULL, NULL);
    if (s < 0) return PLAT_SOCKET_NONE;
    if (net_set_nonblocking(s) != 0) {
        close(s);
        return PLAT_SOCKET_NONE;
    }
    return s;
}

int plat_net_connect_start(const char* host, int port)
{
    sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) return PLAT_SOCKET_NONE;

    const int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return PLAT_SOCKET_NONE;
    if (net_set_nonblocking(s) != 0) {
        close(s);
        return PLAT_SOCKET_NONE;
    }
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

    if (connect(s, (sockaddr*)&addr, sizeof(addr)) != 0 && errno != EINPROGRESS) {
        close(s);
        return PLAT_SOCKET_NONE;
    }
    return s;
}

int plat_net_connect_poll(int sock)
{
    if (sock < 0) return -1;
    pollfd p;
    p.fd = sock;
    p.events = POLLOUT;
    p.revents = 0;
    const int n = poll(&p, 1, 0);
    if (n == 0) return 0;
    if (n < 0) return -1;

    int err = 0;
    socklen_t len = sizeof(err);
    if (getsockopt(sock, SOL_SOCKET, SO_ERROR, &err, &len) != 0 || err != 0) return -1;
    return 1;
}

int plat_net_recv(int sock, void* buffer, int size)
{
    if (sock < 0) return -1;
    const ssize_t n = recv(sock, buffer, (size_t)size, 0);
    if (n > 0) return (int)n;
    if (n == 0) return -1;                                   // orderly close
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return 0;
    return -1;
}

int plat_net_send(int sock, const void* data, int size)
{
    if (sock < 0) return -1;
    // MSG_NOSIGNAL: a peer that went away must not raise SIGPIPE, which the
    // crash handler would report as a fatal signal.
    const ssize_t n = send(sock, data, (size_t)size, MSG_NOSIGNAL);
    if (n >= 0) return (int)n;
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return 0;
    return -1;
}

void plat_net_close(int sock)
{
    if (sock >= 0) close(sock);
}
