#pragma once
/*
 * Sockets the same way on POSIX and Windows (Winsock 2, delay-loaded:
 * core/src/win32_delayload.c).  A file that wants a bigger FD_SETSIZE or
 * WIN32_LEAN_AND_MEAN defines it before including this.
 */
#include <stdbool.h>
#include <stddef.h>
#ifdef _WIN32
#  include <winsock2.h>
#  include <ws2tcpip.h>
#  include "gemu/win32_net.h"   /* getaddrinfo & co. on Windows 2000 too */
typedef SOCKET gemu_sock_t;
#  define GEMU_BAD_SOCK      INVALID_SOCKET
#  define gemu_sock_close(s) closesocket(s)
#else
#  include <sys/socket.h>
#  include <netinet/in.h>
#  include <arpa/inet.h>
#  include <netdb.h>
#  include <unistd.h>
typedef int gemu_sock_t;
#  define GEMU_BAD_SOCK      (-1)
#  define gemu_sock_close(s) close(s)
#endif
#ifndef MSG_NOSIGNAL   /* Windows has no SIGPIPE; macOS has SO_NOSIGPIPE instead */
#  define MSG_NOSIGNAL 0
#endif
#ifndef INADDR_NONE    /* macOS hides it under _POSIX_C_SOURCE */
#  define INADDR_NONE 0xffffffffu
#endif

/* WSAStartup on Windows (each call to be matched by nothing: the process
 * keeps Winsock until it exits); true elsewhere.  False if there's no
 * Winsock (Windows 95 without the Winsock 2 update, Win32s). */
bool gemu_sock_startup(void);

/* Non-blocking on or off; false on failure. */
bool gemu_sock_nonblock(gemu_sock_t fd, bool on);

/* All n bytes, blocking; false if the connection fails first. */
bool gemu_sock_sendall(gemu_sock_t fd, const void *buf, size_t n);

/* An IPv4 TCP socket listening on host ("*" or "0.0.0.0": every address;
 * otherwise a dotted quad) and port with SO_REUSEADDR, or GEMU_BAD_SOCK
 * with the reason in err. */
gemu_sock_t gemu_tcp_listen(const char *host, int port, int backlog, char *err, size_t err_len);
