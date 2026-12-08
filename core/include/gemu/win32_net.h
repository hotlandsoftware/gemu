#pragma once
/*
 * Name lookups that also work on Windows 2000 (see gemu/win32_compat.h).
 *
 * getaddrinfo(), freeaddrinfo() and getnameinfo() came to ws2_32.dll in XP
 * (5.1).  On XP and later these wrappers call them; on Windows 2000 they
 * do the IPv4 lookups with gethostbyname(), gethostbyaddr() and friends,
 * as Microsoft's wspiapi.h does - 2000 has no IPv6 stack to look up for.
 *
 * Include after <winsock2.h> and <ws2tcpip.h>; the call sites keep the
 * usual names.
 */
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>

int  gemu_getaddrinfo(const char *node, const char *service, const struct addrinfo *hints,
                      struct addrinfo **res);
void gemu_freeaddrinfo(struct addrinfo *ai);
int  gemu_getnameinfo(const struct sockaddr *sa, socklen_t salen, char *host, DWORD hostlen,
                      char *serv, DWORD servlen, int flags);
#define getaddrinfo  gemu_getaddrinfo
#define freeaddrinfo gemu_freeaddrinfo
#define getnameinfo  gemu_getnameinfo
#endif
