/*
 * Copyright (C) 2026  zc113j  (GPL-3.0, see LICENSE)
 * net.c - TCP 客户端 + WebSocket 客户端实现
 *
 * 用于连 CDP (Edge 的 --remote-debugging-port)。
 */
#include "net.h"
#include "platform.h"
#include "ws.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ASKAI_OS_WINDOWS
#  include <winsock2.h>
#  include <ws2tcpip.h>
#  include <windows.h>
#  define CLOSESOCK closesocket
typedef SOCKET sock_t;
#else
#  include <arpa/inet.h>
#  include <errno.h>
#  include <fcntl.h>
#  include <netinet/in.h>
#  include <netinet/tcp.h>
#  include <sys/socket.h>
#  include <sys/types.h>
#  include <unistd.h>
#  define CLOSESOCK close
#  define INVALID_SOCKET (-1)
typedef int sock_t;
#endif

struct net_sock {
    sock_t s;
};

struct ws_client {
    sock_t  s;
    char    err[256];
    int     closed;
    int     timeout_ms;
    char   *pending;        /* 已读但未消费的字节 (留给下一次解析) */
    size_t  plen;
    size_t  pcap;
};

/* ============================ 底层 socket 收发 ============================ */

static long sock_send(sock_t s, const char *data, size_t len) {
#ifdef ASKAI_OS_WINDOWS
    return (long)send(s, data, (int)len, 0);
#else
    return (long)send(s, data, len, MSG_NOSIGNAL);
#endif
}

static long sock_recv(sock_t s, char *buf, size_t cap) {
#ifdef ASKAI_OS_WINDOWS
    return (long)recv(s, buf, (int)cap, 0);
#else
    return (long)recv(s, buf, cap, 0);
#endif
}

static int send_all_raw(sock_t s, const char *data, size_t len) {
    size_t off = 0;
    while (off < len) {
        long n = sock_send(s, data + off, len - off);
        if (n <= 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

/* ============================ TCP ============================ */

static int global_init_done = 0;

static void net_global_init(void) {
    if (global_init_done) return;
    global_init_done = 1;
#ifdef ASKAI_OS_WINDOWS
    {
        WSADATA w;
        WSAStartup(MAKEWORD(2, 2), &w);
    }
#endif
}

static sock_t tcp_connect_raw(const char *host, int port, int timeout_ms) {
    struct sockaddr_in addr;
    sock_t s;

    net_global_init();

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, host ? host : "127.0.0.1", &addr.sin_addr) != 1) {
        return INVALID_SOCKET;
    }

    s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == INVALID_SOCKET) return INVALID_SOCKET;

#ifdef ASKAI_OS_WINDOWS
    {
        u_long nb = 1;
        ioctlsocket(s, FIONBIO, &nb);
    }
#else
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
#endif

    if (connect(s, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        fd_set wfds;
        struct timeval tv;
        int rc;

        FD_ZERO(&wfds);
        FD_SET(s, &wfds);
        tv.tv_sec = timeout_ms / 1000;
        tv.tv_usec = (timeout_ms % 1000) * 1000;

        rc = select((int)s + 1, NULL, &wfds, NULL, &tv);
        if (rc <= 0) {
            CLOSESOCK(s);
            return INVALID_SOCKET;
        }
    }

#ifdef ASKAI_OS_WINDOWS
    {
        u_long nb = 0;
        ioctlsocket(s, FIONBIO, &nb);
    }
#else
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) & ~O_NONBLOCK);
#endif

    return s;
}

net_sock *net_connect(const char *host, int port, int timeout_ms) {
    sock_t s = tcp_connect_raw(host, port, timeout_ms);
    net_sock *n;

    if (s == INVALID_SOCKET) return NULL;
    n = (net_sock *)calloc(1, sizeof(*n));
    if (!n) { CLOSESOCK(s); return NULL; }
    n->s = s;
    return n;
}

void net_close(net_sock *s) {
    if (!s) return;
    CLOSESOCK(s->s);
    free(s);
}

int net_send_all(net_sock *s, const char *data, size_t len) {
    if (!s) return -1;
    return send_all_raw(s->s, data, len);
}

long net_recv(net_sock *s, char *buf, size_t cap) {
    if (!s) return -1;
    return sock_recv(s->s, buf, cap);
}

void net_set_timeout(net_sock *s, int ms) {
    if (!s) return;
#ifdef ASKAI_OS_WINDOWS
    {
        DWORD t = (DWORD)ms;
        setsockopt(s->s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&t, sizeof(t));
        setsockopt(s->s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&t, sizeof(t));
    }
#else
    {
        struct timeval tv;
        tv.tv_sec = ms / 1000;
        tv.tv_usec = (ms % 1000) * 1000;
        setsockopt(s->s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(s->s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    }
#endif
}

/* ============================ HTTP GET ============================ */

char *net_http_get(net_sock *s, const char *host, int port, const char *path,
                   char *headers_out, size_t headers_cap, size_t *body_len) {
    char req[1024];
    int n;
    char *raw = NULL;
    size_t rawlen = 0, rawcap = 0;
    char buf[8192];
    long got;
    size_t header_end = 0;
    int found_end = 0;
    long content_length = -1;
    size_t i;

    if (body_len) *body_len = 0;

    n = snprintf(req, sizeof(req),
                 "GET %s HTTP/1.1\r\n"
                 "Host: %s:%d\r\n"
                 "Connection: close\r\n"
                 "Accept: application/json\r\n"
                 "\r\n", path, host ? host : "127.0.0.1", port);
    if (n < 0 || (size_t)n >= sizeof(req)) return NULL;

    if (net_send_all(s, req, (size_t)n) != 0) return NULL;

    for (;;) {
        got = net_recv(s, buf, sizeof(buf));
        if (got <= 0) break;
        if (rawlen + (size_t)got + 1 > rawcap) {
            size_t ncap = rawcap ? rawcap * 2 : 16384;
            char *nb;
            while (ncap < rawlen + (size_t)got + 1) ncap *= 2;
            nb = (char *)realloc(raw, ncap);
            if (!nb) { free(raw); return NULL; }
            raw = nb;
            rawcap = ncap;
        }
        memcpy(raw + rawlen, buf, (size_t)got);
        rawlen += (size_t)got;
        raw[rawlen] = '\0';

        if (!found_end) {
            for (i = 0; i + 3 < rawlen; i++) {
                if (raw[i] == '\r' && raw[i + 1] == '\n' &&
                    raw[i + 2] == '\r' && raw[i + 3] == '\n') {
                    header_end = i + 4;
                    found_end = 1;
                    break;
                }
            }
            if (found_end) {
                const char *p = raw;
                while (p && *p && (size_t)(p - raw) < header_end) {
                    const char *eol = strchr(p, '\n');
                    size_t linelen = eol ? (size_t)(eol - p) : strlen(p);
                    if (linelen > 15 && linelen >= 15 &&
                        (p[0] == 'C' || p[0] == 'c') &&
                        strncasecmp(p, "Content-Length:", 15) == 0) {
                        content_length = atol(p + 15);
                        break;
                    }
                    if (!eol) break;
                    p = eol + 1;
                }
            }
        }

        if (found_end && content_length >= 0 &&
            rawlen >= header_end + (size_t)content_length) {
            break;
        }
        if (found_end && content_length < 0 && got < (long)sizeof(buf)) {
            break;   /* 无 Content-Length 且已读空 */
        }
    }

    if (!found_end) { free(raw); return NULL; }

    if (headers_out && headers_cap) {
        size_t n2 = header_end < headers_cap ? header_end : headers_cap - 1;
        memcpy(headers_out, raw, n2);
        headers_out[n2] = '\0';
    }

    {
        size_t blen = rawlen - header_end;
        char *body = (char *)malloc(blen + 1);
        if (!body) { free(raw); return NULL; }
        memcpy(body, raw + header_end, blen);
        body[blen] = '\0';
        if (body_len) *body_len = blen;
        free(raw);
        return body;
    }
}

/* ============================ WebSocket 客户端 ============================ */

static void wsc_seterr(ws_client *c, const char *fmt, ...) {
    va_list ap;
    if (!c) return;
    va_start(ap, fmt);
    vsnprintf(c->err, sizeof(c->err), fmt, ap);
    va_end(ap);
}

const char *wsc_error(ws_client *c) {
    return c ? c->err : "";
}

static void make_ws_key(char *out, size_t cap) {
    unsigned char raw[16];
    static const char B64[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t o = 0;
    int i;

    {
        unsigned int seed = (unsigned int)(ea_now_ms() & 0xFFFFFFFFu);
        seed ^= (unsigned int)(size_t)out;
        for (i = 0; i < 16; i++) {
            seed = seed * 1103515245u + 12345u;
            raw[i] = (unsigned char)(seed >> 16);
        }
    }

    for (i = 0; i < 15; i += 3) {
        uint32_t v = ((uint32_t)raw[i] << 16) | ((uint32_t)raw[i + 1] << 8) |
                     raw[i + 2];
        if (o + 5 >= cap) break;
        out[o++] = B64[(v >> 18) & 0x3F];
        out[o++] = B64[(v >> 12) & 0x3F];
        out[o++] = B64[(v >> 6) & 0x3F];
        out[o++] = B64[v & 0x3F];
    }
    if (o + 5 < cap) {
        uint32_t v = ((uint32_t)raw[15]) << 16;
        out[o++] = B64[(v >> 18) & 0x3F];
        out[o++] = B64[(v >> 12) & 0x3F];
        out[o++] = '=';
        out[o++] = '=';
    }
    out[o] = '\0';
}

ws_client *wsc_connect(const char *host, int port, const char *path,
                       char *err, size_t errcap) {
    sock_t s;
    ws_client *c;
    char key[64];
    char req[1024];
    int n;
    char resp[8192];
    long got;
    size_t total = 0;
    int have_end = 0;
    size_t hend = 0;
    size_t i;

    if (err && errcap) err[0] = '\0';

    s = tcp_connect_raw(host, port, 5000);
    if (s == INVALID_SOCKET) {
        if (err) snprintf(err, errcap, "无法连接 %s:%d", host, port);
        return NULL;
    }

    make_ws_key(key, sizeof(key));

    n = snprintf(req, sizeof(req),
                 "GET %s HTTP/1.1\r\n"
                 "Host: %s:%d\r\n"
                 "Upgrade: websocket\r\n"
                 "Connection: Upgrade\r\n"
                 "Sec-WebSocket-Key: %s\r\n"
                 "Sec-WebSocket-Version: 13\r\n"
                 "\r\n",
                 path, host, port, key);
    if (n < 0 || (size_t)n >= sizeof(req)) {
        CLOSESOCK(s);
        if (err) snprintf(err, errcap, "请求头过长");
        return NULL;
    }

    if (send_all_raw(s, req, (size_t)n) != 0) {
        CLOSESOCK(s);
        if (err) snprintf(err, errcap, "握手发送失败");
        return NULL;
    }

    while (total < sizeof(resp) - 1) {
        got = sock_recv(s, resp + total, sizeof(resp) - 1 - total);
        if (got <= 0) break;
        total += (size_t)got;
        resp[total] = '\0';
        for (i = 0; i + 3 < total; i++) {
            if (resp[i] == '\r' && resp[i + 1] == '\n' &&
                resp[i + 2] == '\r' && resp[i + 3] == '\n') {
                have_end = 1;
                hend = i + 4;
                break;
            }
        }
        if (have_end) break;
    }

    if (!have_end) {
        CLOSESOCK(s);
        if (err) snprintf(err, errcap, "握手无响应或响应不完整");
        return NULL;
    }

    if (strncmp(resp, "HTTP/1.1 101", 12) != 0 &&
        strncmp(resp, "HTTP/1.0 101", 12) != 0) {
        char line[200];
        size_t linelen = 0;
        while (resp[linelen] && resp[linelen] != '\r' &&
               linelen < sizeof(line) - 1) {
            line[linelen] = resp[linelen];
            linelen++;
        }
        line[linelen] = '\0';
        CLOSESOCK(s);
        if (err) snprintf(err, errcap, "握手被拒绝: %s", line);
        return NULL;
    }

    c = (ws_client *)calloc(1, sizeof(*c));
    if (!c) { CLOSESOCK(s); return NULL; }
    c->s = s;
    c->timeout_ms = 30000;

    /* 握手响应头之后可能已经跟着帧数据, 存起来不丢 */
    if (total > hend) {
        size_t extra = total - hend;
        c->pending = (char *)malloc(extra);
        if (c->pending) {
            memcpy(c->pending, resp + hend, extra);
            c->plen = extra;
            c->pcap = extra;
        }
    }

    return c;
}

void wsc_close(ws_client *c) {
    if (!c) return;
    if (!c->closed) {
        char buf[256];
        long n = ws_encode_close(WS_CLOSE_NORMAL, NULL, buf, sizeof(buf));
        if (n > 0) send_all_raw(c->s, buf, (size_t)n);
        CLOSESOCK(c->s);
        c->closed = 1;
    }
    free(c->pending);
    free(c);
}

void wsc_set_timeout(ws_client *c, int ms) {
    if (c) c->timeout_ms = ms;
}

int wsc_send_text(ws_client *c, const char *text, size_t len) {
    char *frame;
    size_t need;
    long n;

    if (!c || c->closed) return -1;
    need = ws_frame_size(len, 1);
    frame = (char *)malloc(need);
    if (!frame) return -1;

    n = ws_encode_frame(WS_OP_TEXT, text, len, 1, frame, need);
    if (n <= 0) { free(frame); wsc_seterr(c, "编码帧失败"); return -1; }

    if (send_all_raw(c->s, frame, (size_t)n) != 0) {
        free(frame);
        wsc_seterr(c, "发送失败");
        c->closed = 1;
        return -1;
    }
    free(frame);
    return 0;
}

/* 往 pending 缓冲追加数据 */
static int pend_append(ws_client *c, const char *data, size_t len) {
    if (c->plen + len > c->pcap) {
        size_t ncap = c->pcap ? c->pcap : 8192;
        char *nb;
        while (ncap < c->plen + len) ncap *= 2;
        nb = (char *)realloc(c->pending, ncap);
        if (!nb) return -1;
        c->pending = nb;
        c->pcap = ncap;
    }
    memcpy(c->pending + c->plen, data, len);
    c->plen += len;
    return 0;
}

/* 从 pending 头部消费 n 字节 */
static void pend_consume(ws_client *c, size_t n) {
    if (n >= c->plen) {
        c->plen = 0;
        return;
    }
    memmove(c->pending, c->pending + n, c->plen - n);
    c->plen -= n;
}

char *wsc_recv_text(ws_client *c, size_t *len, int timeout_ms) {
    char *frag = NULL;
    size_t fraglen = 0;
    char buf[8192];
    long got;

    if (len) *len = 0;
    if (!c || c->closed) return NULL;

    if (timeout_ms > 0) {
#ifdef ASKAI_OS_WINDOWS
        DWORD t = (DWORD)timeout_ms;
        setsockopt(c->s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&t, sizeof(t));
#else
        struct timeval tv;
        tv.tv_sec = timeout_ms / 1000;
        tv.tv_usec = (timeout_ms % 1000) * 1000;
        setsockopt(c->s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif
    }

    for (;;) {
        ws_frame f;
        int rc;

        /* 先尝试从缓冲里解析。客户端收帧: 服务端不加掩码 */
        rc = ws_decode_frame_ex(c->pending ? c->pending : "", c->plen, &f, 0);

        if (rc == 1) {
            pend_consume(c, f.consumed);

            if (f.op == WS_OP_CLOSE) {
                ws_frame_free(&f);
                wsc_seterr(c, "对端关闭了连接");
                c->closed = 1;
                free(frag);
                return NULL;
            }
            if (f.op == WS_OP_PING) {
                char pong[64 + 128];
                long pn = ws_encode_frame(WS_OP_PONG, f.payload, f.len, 1,
                                          pong, sizeof(pong));
                if (pn > 0) send_all_raw(c->s, pong, (size_t)pn);
                ws_frame_free(&f);
                continue;
            }
            if (f.op == WS_OP_PONG) {
                ws_frame_free(&f);
                continue;
            }

            if (f.op == WS_OP_CONT || f.op == WS_OP_TEXT || f.op == WS_OP_BINARY) {
                if (f.len) {
                    char *nf = (char *)realloc(frag, fraglen + f.len + 1);
                    if (!nf) { ws_frame_free(&f); free(frag); return NULL; }
                    frag = nf;
                    memcpy(frag + fraglen, f.payload, f.len);
                    fraglen += f.len;
                    frag[fraglen] = '\0';
                }
                ws_frame_free(&f);
                if (f.fin) {
                    if (!frag) {
                        frag = (char *)malloc(1);
                        if (!frag) return NULL;
                        frag[0] = '\0';
                    }
                    if (len) *len = fraglen;
                    return frag;
                }
                continue;   /* 还有续帧 */
            }

            ws_frame_free(&f);
            continue;
        }

        if (rc == -1) {
            wsc_seterr(c, "帧解析失败: %s", ws_error_text(f.error));
            c->closed = 1;
            free(frag);
            return NULL;
        }

        /* rc == 0: 数据不够, 继续读 */
        got = sock_recv(c->s, buf, sizeof(buf));
        if (got <= 0) {
            wsc_seterr(c, got == 0 ? "连接已关闭" : "读取超时或出错");
            c->closed = 1;
            free(frag);
            return NULL;
        }
        if (pend_append(c, buf, (size_t)got) != 0) {
            free(frag);
            return NULL;
        }
    }
}
