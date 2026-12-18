/* Sockets the same way on POSIX and Windows: see gemu/sock.h. */
#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#endif
#include "gemu/sock.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#ifndef _WIN32
#  include <fcntl.h>
#endif

bool gemu_sock_startup(void) {
#ifdef _WIN32
    WSADATA wsa;
    return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
#else
    return true;
#endif
}

bool gemu_sock_nonblock(gemu_sock_t fd, bool on) {
#ifdef _WIN32
    u_long v = on;
    return ioctlsocket(fd, FIONBIO, &v) == 0;
#else
    int fl = fcntl(fd, F_GETFL);
    return fl >= 0 && fcntl(fd, F_SETFL, on ? fl | O_NONBLOCK : fl & ~O_NONBLOCK) == 0;
#endif
}

bool gemu_sock_sendall(gemu_sock_t fd, const void *buf, size_t n) {
    const char *p = buf;
    while (n) {
        int r = (int)send(fd, p, (int)n, MSG_NOSIGNAL);
        if (r <= 0) return false;
        p += r;
        n -= (size_t)r;
    }
    return true;
}

gemu_sock_t gemu_tcp_listen(const char *host, int port, int backlog, char *err, size_t err_len) {
    if (!gemu_sock_startup()) {
        snprintf(err, err_len, "no Winsock 2");
        return GEMU_BAD_SOCK;
    }
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    if (strcmp(host, "*") == 0 || strcmp(host, "0.0.0.0") == 0) {
        a.sin_addr.s_addr = htonl(INADDR_ANY);
    } else {
        /* inet_addr, not inet_pton: that one is Vista's on Windows */
        a.sin_addr.s_addr = inet_addr(host);
        if (a.sin_addr.s_addr == INADDR_NONE) {
            snprintf(err, err_len, "invalid listen host '%s'", host);
            return GEMU_BAD_SOCK;
        }
    }
    gemu_sock_t fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd == GEMU_BAD_SOCK) {
        snprintf(err, err_len, "socket() failed");
        return GEMU_BAD_SOCK;
    }
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof(one));
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(fd, backlog) < 0) {
        snprintf(err, err_len, "failed to listen on %s:%d", host, port);
        gemu_sock_close(fd);
        return GEMU_BAD_SOCK;
    }
    return fd;
}
