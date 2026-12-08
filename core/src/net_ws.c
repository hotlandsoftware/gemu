/* WebSocket client transport for the wss/ws network backend: see net_ws.h.
 * RFC 6455 client side - the opening handshake, masked binary frames out,
 * binary (possibly fragmented) messages in, ping/pong and close - over a
 * non-blocking TCP socket, with TLS from OpenSSL's libssl for wss://. */

#ifdef _WIN32
#  define FD_SETSIZE 1024          /* as net.c: must precede winsock2.h */
#  include <winsock2.h>
#  include <ws2tcpip.h>
#  include "gemu/win32_net.h"   /* getaddrinfo & co. on Windows 2000 too */
typedef SOCKET ws_sock;
#  define WS_BAD_SOCK INVALID_SOCKET
#  define ws_close_sock closesocket
#else
#  include <errno.h>
#  include <fcntl.h>
#  include <netdb.h>
#  include <poll.h>
#  include <sys/socket.h>
#  include <netinet/in.h>
#  include <netinet/tcp.h>
#  include <unistd.h>
typedef int ws_sock;
#  define WS_BAD_SOCK (-1)
#  define ws_close_sock close
#endif
#include "net_ws.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef HAVE_SSL
#  include <openssl/err.h>
#  include <openssl/evp.h>
#  include <openssl/rand.h>
#  include <openssl/ssl.h>
#endif

#define WS_CONNECT_MS   10000        /* TCP connect, TLS and handshake */
#define WS_OUT_MAX      (4u << 20)   /* queued output before frames drop */
#define WS_MSG_MAX      (1u << 20)   /* largest message accepted */

struct NetWs {
    char url[512];
    char host[256];
    char port[8];
    char path[256];
    bool tls;
    NetWsConn *c;
};

struct NetWsConn {
    ws_sock fd;
#ifdef HAVE_SSL
    SSL_CTX *ctx;
    SSL *ssl;
#endif
    uint8_t *in;  size_t in_len, in_cap;      /* raw bytes received */
    uint8_t *out; size_t out_len, out_cap;    /* raw bytes to send */
    uint8_t *msg; size_t msg_len, msg_cap;    /* a fragmented message */
    bool msg_binary, msg_active;
    bool want_write;                          /* TLS needs the socket writable */
    uint32_t rng;
};

/* ── helpers ──────────────────────────────────────────────────────────────── */

static uint32_t ws_rand(NetWsConn *c) {
    /* xorshift32: frame masks only need to vary (RFC 6455 10.3 asks for
     * unpredictability against proxies, which TLS already blinds). */
    uint32_t x = c->rng ? c->rng : 0x9E3779B9u;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return c->rng = x;
}

static void seed_bytes(uint8_t *p, size_t n) {
#ifdef HAVE_SSL
    if (RAND_bytes(p, (int)n) == 1) return;
#endif
    uint64_t x = (uint64_t)time(NULL) ^ (uint64_t)(uintptr_t)p ^ (uint64_t)clock() << 20;
    for (size_t i = 0; i < n; i++) {
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;
        p[i] = (uint8_t)x;
    }
}

static bool buf_reserve(uint8_t **b, size_t *cap, size_t need) {
    if (need <= *cap) return true;
    size_t n = *cap ? *cap : 4096;
    while (n < need) n *= 2;
    uint8_t *p = realloc(*b, n);
    if (!p) return false;
    *b = p;
    *cap = n;
    return true;
}

static void base64(const uint8_t *in, size_t n, char *out) {
    static const char t[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t o = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16;
        if (i + 1 < n) v |= (uint32_t)in[i + 1] << 8;
        if (i + 2 < n) v |= in[i + 2];
        out[o++] = t[(v >> 18) & 63];
        out[o++] = t[(v >> 12) & 63];
        out[o++] = i + 1 < n ? t[(v >> 6) & 63] : '=';
        out[o++] = i + 2 < n ? t[v & 63] : '=';
    }
    out[o] = 0;
}

static int sock_err(void) {
#ifdef _WIN32
    return WSAGetLastError();
#else
    return errno;
#endif
}

static bool sock_would_block(int e) {
#ifdef _WIN32
    return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS;
#else
    return e == EAGAIN || e == EWOULDBLOCK || e == EINPROGRESS || e == EINTR;
#endif
}

static bool sock_nonblock(ws_sock fd, bool on) {
#ifdef _WIN32
    u_long v = on;
    return ioctlsocket(fd, FIONBIO, &v) == 0;
#else
    int fl = fcntl(fd, F_GETFL);
    return fl >= 0 && fcntl(fd, F_SETFL, on ? fl | O_NONBLOCK : fl & ~O_NONBLOCK) == 0;
#endif
}

/* Wait until fd is readable (or writable); false on timeout or error. */
static bool sock_wait(ws_sock fd, bool write, int ms) {
#ifdef _WIN32
    fd_set s, x;
    FD_ZERO(&s); FD_ZERO(&x);
    FD_SET(fd, &s); FD_SET(fd, &x);
    struct timeval tv = { ms / 1000, (ms % 1000) * 1000 };
    int r = select(0, write ? NULL : &s, write ? &s : NULL, &x, &tv);
    return r > 0 && !FD_ISSET(fd, &x);
#else
    struct pollfd p = { .fd = fd, .events = write ? POLLOUT : POLLIN };
    int r;
    do r = poll(&p, 1, ms); while (r < 0 && errno == EINTR);
    return r > 0 && !(p.revents & (POLLERR | POLLNVAL));
#endif
}

/* ── URL ──────────────────────────────────────────────────────────────────── */

NetWs *net_ws_new(const char *url, const char *what) {
    NetWs *w = calloc(1, sizeof(*w));
    if (!w) return NULL;
    snprintf(w->url, sizeof(w->url), "%s", url);
    const char *p;
    if (!strncmp(url, "wss://", 6)) { w->tls = true; p = url + 6; }
    else if (!strncmp(url, "ws://", 5)) { p = url + 5; }
    else {
        fprintf(stderr, "gemu: %s: url=%s: expected ws://HOST[:PORT][/PATH] "
                "or wss://...\n", what, url);
        free(w);
        return NULL;
    }
#ifndef HAVE_SSL
    if (w->tls) {
        fprintf(stderr, "gemu: %s: wss:// needs TLS, which is not in this build "
                "(configure did not find OpenSSL's libssl); a ws:// relay works\n", what);
        free(w);
        return NULL;
    }
#endif
    size_t hl = strcspn(p, ":/?");
    if (!hl || hl >= sizeof(w->host)) {
        fprintf(stderr, "gemu: %s: url=%s: no host\n", what, url);
        free(w);
        return NULL;
    }
    memcpy(w->host, p, hl);
    p += hl;
    snprintf(w->port, sizeof(w->port), "%s", w->tls ? "443" : "80");
    if (*p == ':') {
        size_t pl = strcspn(++p, "/?");
        if (!pl || pl >= sizeof(w->port)) {
            fprintf(stderr, "gemu: %s: url=%s: bad port\n", what, url);
            free(w);
            return NULL;
        }
        memcpy(w->port, p, pl);
        w->port[pl] = 0;
        p += pl;
    }
    snprintf(w->path, sizeof(w->path), "%s%s", *p == '/' ? "" : "/", p);
    return w;
}

const char *net_ws_url(const NetWs *w) { return w->url; }

/* ── connection ───────────────────────────────────────────────────────────── */

static void conn_free(NetWsConn *c) {
    if (!c) return;
#ifdef HAVE_SSL
    if (c->ssl) SSL_free(c->ssl);
    if (c->ctx) SSL_CTX_free(c->ctx);
#endif
    if (c->fd != WS_BAD_SOCK) ws_close_sock(c->fd);
    free(c->in);
    free(c->out);
    free(c->msg);
    free(c);
}

/* Raw I/O on the connection: >0 bytes, 0 would block, -1 closed or failed. */
static long conn_read(NetWsConn *c, void *buf, size_t n) {
#ifdef HAVE_SSL
    if (c->ssl) {
        int r = SSL_read(c->ssl, buf, (int)n);
        if (r > 0) return r;
        int e = SSL_get_error(c->ssl, r);
        if (e == SSL_ERROR_WANT_READ) return 0;
        if (e == SSL_ERROR_WANT_WRITE) { c->want_write = true; return 0; }
        return -1;
    }
#endif
    long r = (long)recv(c->fd, buf, (int)n, 0);
    if (r > 0) return r;
    if (r < 0 && sock_would_block(sock_err())) return 0;
    return -1;
}

static long conn_write(NetWsConn *c, const void *buf, size_t n) {
#ifdef HAVE_SSL
    if (c->ssl) {
        int r = SSL_write(c->ssl, buf, (int)n);
        if (r > 0) return r;
        int e = SSL_get_error(c->ssl, r);
        if (e == SSL_ERROR_WANT_WRITE) { c->want_write = true; return 0; }
        if (e == SSL_ERROR_WANT_READ) return 0;
        return -1;
    }
#endif
#ifdef MSG_NOSIGNAL
    long r = (long)send(c->fd, buf, n, MSG_NOSIGNAL);
#else
    long r = (long)send(c->fd, buf, (int)n, 0);
#endif
    if (r > 0) return r;
    if (r < 0 && sock_would_block(sock_err())) { c->want_write = true; return 0; }
    return -1;
}

/* Blocking-with-deadline versions for the handshake. */
static bool conn_write_all(NetWsConn *c, const char *buf, size_t n) {
    while (n) {
        c->want_write = false;
        long r = conn_write(c, buf, n);
        if (r < 0) return false;
        if (r == 0 && !sock_wait(c->fd, c->want_write, WS_CONNECT_MS)) return false;
        buf += r;
        n -= (size_t)r;
    }
    return true;
}

static bool tcp_connect(NetWsConn *c, const NetWs *w) {
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    int g = getaddrinfo(w->host, w->port, &hints, &res);
    if (g != 0) {
        fprintf(stderr, "gemu: network %s: cannot resolve %s: %s\n", w->url, w->host,
                gai_strerror(g));
        return false;
    }
    for (struct addrinfo *a = res; a; a = a->ai_next) {
        ws_sock fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (fd == WS_BAD_SOCK) continue;
        sock_nonblock(fd, true);
        int r = connect(fd, a->ai_addr, (int)a->ai_addrlen);
        bool ok = r == 0;
        if (!ok && sock_would_block(sock_err()) && sock_wait(fd, true, WS_CONNECT_MS)) {
            int err = 0;
            socklen_t len = sizeof(err);
            ok = getsockopt(fd, SOL_SOCKET, SO_ERROR, (char *)&err, &len) == 0 && !err;
        }
        if (ok) {
            int one = 1;      /* frames are latency-sensitive: no Nagle */
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof(one));
            c->fd = fd;
            freeaddrinfo(res);
            return true;
        }
        ws_close_sock(fd);
    }
    freeaddrinfo(res);
    fprintf(stderr, "gemu: network %s: cannot connect to %s port %s\n", w->url,
            w->host, w->port);
    return false;
}

#ifdef HAVE_SSL
static bool tls_connect(NetWsConn *c, const NetWs *w) {
    c->ctx = SSL_CTX_new(TLS_client_method());
    if (!c->ctx) return false;
    SSL_CTX_set_min_proto_version(c->ctx, TLS1_2_VERSION);
    SSL_CTX_set_verify(c->ctx, SSL_VERIFY_PEER, NULL);
    SSL_CTX_set_default_verify_paths(c->ctx);
    SSL_CTX_set_mode(c->ctx, SSL_MODE_ENABLE_PARTIAL_WRITE |
                             SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
    c->ssl = SSL_new(c->ctx);
    if (!c->ssl) return false;
    SSL_set_tlsext_host_name(c->ssl, w->host);       /* SNI */
    /* certificate name check (OpenSSL 4 splits names from IP addresses) */
#if OPENSSL_VERSION_NUMBER >= 0x40000000L
    if (!SSL_set1_dnsname(c->ssl, w->host)) return false;
#else
    if (!SSL_set1_host(c->ssl, w->host)) return false;
#endif
    SSL_set_fd(c->ssl, (int)c->fd);
    for (;;) {
        int r = SSL_connect(c->ssl);
        if (r == 1) return true;
        int e = SSL_get_error(c->ssl, r);
        if ((e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) &&
            sock_wait(c->fd, e == SSL_ERROR_WANT_WRITE, WS_CONNECT_MS))
            continue;
        unsigned long code = ERR_get_error();
        long v = SSL_get_verify_result(c->ssl);
        fprintf(stderr, "gemu: network %s: TLS handshake failed: %s\n", w->url,
                v != X509_V_OK ? X509_verify_cert_error_string(v)
                : code ? ERR_reason_error_string(code) : "connection closed");
        return false;
    }
}
#endif

/* The opening handshake (RFC 6455 4.1). */
static bool ws_handshake(NetWsConn *c, const NetWs *w) {
    uint8_t nonce[16];
    char key[32], req[1024];
    seed_bytes(nonce, sizeof(nonce));
    memcpy(&c->rng, nonce, sizeof(c->rng));
    base64(nonce, sizeof(nonce), key);
    bool default_port = !strcmp(w->port, w->tls ? "443" : "80");
    int n = snprintf(req, sizeof(req),
                     "GET %s HTTP/1.1\r\nHost: %s%s%s\r\nUpgrade: websocket\r\n"
                     "Connection: Upgrade\r\nSec-WebSocket-Key: %s\r\n"
                     "Sec-WebSocket-Version: 13\r\nUser-Agent: gemu\r\n\r\n",
                     w->path, w->host, default_port ? "" : ":",
                     default_port ? "" : w->port, key);
    if (n <= 0 || (size_t)n >= sizeof(req) || !conn_write_all(c, req, (size_t)n)) {
        fprintf(stderr, "gemu: network %s: could not send the WebSocket request\n", w->url);
        return false;
    }
    /* The response header; bytes after it are the first frames. */
    char *end = NULL;
    while (!end) {
        if (!buf_reserve(&c->in, &c->in_cap, c->in_len + 4097)) return false;
        if (c->in_len > 16384) break;
        long r = conn_read(c, c->in + c->in_len, 4096);
        if (r < 0) break;
        if (r == 0) {
            if (!sock_wait(c->fd, false, WS_CONNECT_MS)) break;
            continue;
        }
        c->in_len += (size_t)r;
        c->in[c->in_len] = 0;
        end = strstr((char *)c->in, "\r\n\r\n");
    }
    if (!end) {
        fprintf(stderr, "gemu: network %s: no WebSocket response\n", w->url);
        return false;
    }
    *end = 0;
    char *hdr = (char *)c->in;
    int status = 0;
    if (sscanf(hdr, "HTTP/%*s %d", &status) != 1 || status != 101) {
        char line[160];
        snprintf(line, sizeof(line), "%.*s", (int)strcspn(hdr, "\r\n"), hdr);
        fprintf(stderr, "gemu: network %s: the server refused the WebSocket "
                "connection (%s)\n", w->url, line);
        return false;
    }
#ifdef HAVE_SSL
    /* Sec-WebSocket-Accept = base64(SHA-1(key + the RFC's GUID)) */
    char src[96], want[32];
    unsigned char sha[EVP_MAX_MD_SIZE];
    unsigned int sha_len = 0;
    snprintf(src, sizeof(src), "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", key);
    if (EVP_Digest(src, strlen(src), sha, &sha_len, EVP_sha1(), NULL) == 1) {
        base64(sha, sha_len, want);
        bool ok = false;
        for (char *l = hdr; l && *l; l = strstr(l, "\r\n") ? strstr(l, "\r\n") + 2 : NULL) {
            if (!strncasecmp(l, "Sec-WebSocket-Accept:", 21)) {
                char *v = l + 21;
                while (*v == ' ' || *v == '\t') v++;
                ok = !strncmp(v, want, strlen(want));
                break;
            }
        }
        if (!ok) {
            fprintf(stderr, "gemu: network %s: bad Sec-WebSocket-Accept from the "
                    "server\n", w->url);
            return false;
        }
    }
#endif
    size_t used = (size_t)(end + 4 - (char *)c->in);
    memmove(c->in, c->in + used, c->in_len - used);
    c->in_len -= used;
    return true;
}

NetWsConn *net_ws_open(const NetWs *w) {
    NetWsConn *c = calloc(1, sizeof(*c));
    if (!c) return NULL;
    c->fd = WS_BAD_SOCK;
    bool ok = tcp_connect(c, w);
#ifdef HAVE_SSL
    if (ok && w->tls) ok = tls_connect(c, w);
#endif
    if (ok) ok = ws_handshake(c, w);
    if (!ok) {
        conn_free(c);
        return NULL;
    }
    return c;
}

void net_ws_attach(NetWs *w, NetWsConn *c) {
    conn_free(w->c);
    w->c = c;
}

void net_ws_free(NetWs *w) {
    if (!w) return;
    conn_free(w->c);
    free(w);
}

bool net_ws_connected(const NetWs *w) { return w->c != NULL; }

long long net_ws_fd(const NetWs *w) {
    return w->c ? (long long)w->c->fd : -1;
}

bool net_ws_want_write(const NetWs *w) {
    return w->c && (w->c->out_len || w->c->want_write);
}

bool net_ws_has_buffered(const NetWs *w) {
#ifdef HAVE_SSL
    if (w->c && w->c->ssl && SSL_pending(w->c->ssl) > 0) return true;
#endif
    (void)w;
    return false;
}

/* ── frames ───────────────────────────────────────────────────────────────── */

/* Queue one client frame (always masked, RFC 6455 5.3). */
static bool queue_frame(NetWsConn *c, unsigned opcode, const uint8_t *p, size_t len) {
    size_t hdr = 2 + (len >= 126 ? (len > 0xFFFF ? 8 : 2) : 0) + 4;
    if (c->out_len + hdr + len > WS_OUT_MAX) return false;
    if (!buf_reserve(&c->out, &c->out_cap, c->out_len + hdr + len)) return false;
    uint8_t *o = c->out + c->out_len;
    size_t k = 0;
    o[k++] = (uint8_t)(0x80 | opcode);
    if (len < 126) {
        o[k++] = (uint8_t)(0x80 | len);
    } else if (len <= 0xFFFF) {
        o[k++] = 0x80 | 126;
        o[k++] = (uint8_t)(len >> 8);
        o[k++] = (uint8_t)len;
    } else {
        o[k++] = 0x80 | 127;
        for (int i = 7; i >= 0; i--) o[k++] = (uint8_t)((uint64_t)len >> (8 * i));
    }
    uint32_t m = ws_rand(c);
    uint8_t mask[4] = { (uint8_t)(m >> 24), (uint8_t)(m >> 16), (uint8_t)(m >> 8), (uint8_t)m };
    memcpy(o + k, mask, 4);
    k += 4;
    for (size_t i = 0; i < len; i++) o[k + i] = p[i] ^ mask[i & 3];
    c->out_len += k + len;
    return true;
}

/* Write what's queued; false if the connection failed. */
static bool flush_out(NetWsConn *c) {
    c->want_write = false;
    size_t done = 0;
    while (done < c->out_len) {
        long r = conn_write(c, c->out + done, c->out_len - done);
        if (r < 0) return false;
        if (r == 0) break;
        done += (size_t)r;
    }
    memmove(c->out, c->out + done, c->out_len - done);
    c->out_len -= done;
    return true;
}

void net_ws_send(NetWs *w, const uint8_t *frame, size_t len) {
    NetWsConn *c = w->c;
    if (!c) return;
    if (queue_frame(c, 0x2, frame, len) && !flush_out(c))
        c->want_write = true;      /* the next service() notices the failure */
}

/* Parse complete frames from c->in.  Returns false on a protocol error or a
 * close from the server. */
static bool parse_frames(NetWsConn *c, NetWsFrameFn cb, void *ud) {
    size_t off = 0;
    bool alive = true;
    while (alive) {
        size_t avail = c->in_len - off;
        const uint8_t *b = c->in + off;
        if (avail < 2) break;
        bool fin = b[0] & 0x80;
        unsigned op = b[0] & 0x0F;
        bool masked = b[1] & 0x80;
        uint64_t len = b[1] & 0x7F;
        size_t h = 2;
        if (len == 126) {
            if (avail < 4) break;
            len = (uint64_t)b[2] << 8 | b[3];
            h = 4;
        } else if (len == 127) {
            if (avail < 10) break;
            len = 0;
            for (int i = 0; i < 8; i++) len = len << 8 | b[2 + i];
            h = 10;
        }
        if (len > WS_MSG_MAX) return false;
        uint8_t mask[4] = { 0 };
        if (masked) {
            if (avail < h + 4) break;
            memcpy(mask, b + h, 4);
            h += 4;
        }
        if (avail < h + len) break;
        uint8_t *p = c->in + off + h;
        if (masked)                        /* servers don't, but tolerate it */
            for (uint64_t i = 0; i < len; i++) p[i] ^= mask[i & 3];
        off += h + (size_t)len;
        switch (op) {
        case 0x0:                          /* continuation */
            if (!c->msg_active) return false;
            /* fall through */
        case 0x1: case 0x2:                /* text, binary */
            if (op) {
                c->msg_binary = op == 0x2;
                c->msg_len = 0;
                c->msg_active = true;
            }
            if (fin && c->msg_len == 0) {  /* the usual case: one frame */
                if (c->msg_binary) cb(ud, p, (size_t)len);
                c->msg_active = false;
                break;
            }
            if (c->msg_len + len > WS_MSG_MAX ||
                !buf_reserve(&c->msg, &c->msg_cap, c->msg_len + (size_t)len))
                return false;
            memcpy(c->msg + c->msg_len, p, (size_t)len);
            c->msg_len += (size_t)len;
            if (fin) {
                if (c->msg_binary) cb(ud, c->msg, c->msg_len);
                c->msg_active = false;
                c->msg_len = 0;
            }
            break;
        case 0x8:                          /* close: echo it, then end */
            queue_frame(c, 0x8, p, len >= 2 ? 2 : 0);
            flush_out(c);
            alive = false;
            break;
        case 0x9:                          /* ping */
            queue_frame(c, 0xA, p, (size_t)len);
            break;
        case 0xA:                          /* pong */
            break;
        default:
            return false;
        }
    }
    memmove(c->in, c->in + off, c->in_len - off);
    c->in_len -= off;
    return alive;
}

bool net_ws_service(NetWs *w, NetWsFrameFn cb, void *ud) {
    NetWsConn *c = w->c;
    if (!c) return false;
    bool ok = true;
    c->want_write = false;
    for (int k = 0; k < 256; k++) {
        if (!buf_reserve(&c->in, &c->in_cap, c->in_len + 16384)) { ok = false; break; }
        long r = conn_read(c, c->in + c->in_len, 16384);
        if (r < 0) { ok = false; break; }
        if (r == 0) break;
        c->in_len += (size_t)r;
    }
    if (ok) ok = parse_frames(c, cb, ud);
    if (ok) ok = flush_out(c);
    if (!ok) {
        conn_free(c);
        w->c = NULL;
    }
    return ok;
}
