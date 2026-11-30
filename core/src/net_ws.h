#pragma once
/* WebSocket client transport for the wss/ws network backend (net.c): one
 * Ethernet frame per binary message, as Ethernet-over-WebSocket relays
 * (v86's, for one) carry them.  Private to core/src.
 *
 * A NetWs holds the URL; its connection comes and goes.  net_ws_open() is a
 * blocking connect (TCP, TLS for wss://, the RFC 6455 handshake) that
 * touches no NetWs state, so the network thread can run it without its lock
 * and attach the result with net_ws_attach().  Everything else is
 * non-blocking and called with the caller's lock held. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct NetWs NetWs;
typedef struct NetWsConn NetWsConn;

/* Parse ws://HOST[:PORT][/PATH] or wss://...; NULL (with a message naming
 * `what`) for a bad URL, or wss:// in a build without TLS. */
NetWs *net_ws_new(const char *url, const char *what);
void   net_ws_free(NetWs *w);
const char *net_ws_url(const NetWs *w);

/* A new connection to w's URL, or NULL (reported on stderr). */
NetWsConn *net_ws_open(const NetWs *w);
/* Make c w's connection (closing any old one). */
void net_ws_attach(NetWs *w, NetWsConn *c);
bool net_ws_connected(const NetWs *w);

/* The socket to poll (-1 when not connected), and whether to wait for
 * writability as well as readability. */
long long net_ws_fd(const NetWs *w);
bool net_ws_want_write(const NetWs *w);
/* Bytes already decrypted and waiting: poll without blocking. */
bool net_ws_has_buffered(const NetWs *w);

/* Queue one frame as a binary message (dropped while disconnected or when
 * the send queue is full - a congested link). */
void net_ws_send(NetWs *w, const uint8_t *frame, size_t len);

/* After a poll: read what arrived (delivering each binary message to cb)
 * and write what's queued.  Returns false when the connection has ended -
 * it is then closed, and net_ws_open() may be tried again. */
typedef void (*NetWsFrameFn)(void *ud, const uint8_t *frame, size_t len);
bool net_ws_service(NetWs *w, NetWsFrameFn cb, void *ud);
