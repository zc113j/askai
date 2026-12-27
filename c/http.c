/*
 * Copyright (C) 2026  zc113j  (GPL-3.0, see LICENSE)
 * http.c - 极简 HTTP/1.1 服务器实现
 *
 * 线程模型: 主线程 accept, 每个连接起一个 detached 线程处理一次请求。
 * 本机单用户场景, 并发量很小, 这样最简单也最不容易出错。
 */
#include "http.h"
#include "platform.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ASKAI_OS_WINDOWS
#  include <winsock2.h>
#  include <ws2tcpip.h>
#  include <windows.h>
#  include <io.h>
#  define CLOSESOCK closesocket
#  define SOCK_ERR  WSAGetLastError()
typedef SOCKET sock_t;
#else
#  include <arpa/inet.h>
#  include <netinet/in.h>
#  include <netinet/tcp.h>
#  include <pthread.h>
#  include <sys/socket.h>
#  include <sys/types.h>
#  include <unistd.h>
#  define CLOSESOCK close
#  define SOCK_ERR  errno
#  define INVALID_SOCKET (-1)
typedef int sock_t;
#endif

struct http_conn {
    sock_t sock;
    char  *rbuf;
    size_t rlen;
    size_t rcap;
    int    closed;
};

struct http_server {
    sock_t     listen_sock;
    int        port;
    char      *web_root;
    http_handler    on_request;
    http_ws_handler on_ws;
    volatile int stop;
};

/* ============================ 小工具 ============================ */

const char *http_status_text(int code) {
    switch (code) {
        case 200: return "OK";
        case 204: return "No Content";
        case 400: return "Bad Request";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 413: return "Payload Too Large";
        case 415: return "Unsupported Media Type";
        case 500: return "Internal Server Error";
        case 501: return "Not Implemented";
        default:  return "OK";
    }
}

static const char *ext_of(const char *path) {
    const char *dot = strrchr(path, '.');
    const char *slash = strrchr(path, '/');
    if (!dot) return "";
    if (slash && dot < slash) return "";
    return dot + 1;
}

static int ci_eq(const char *a, const char *b) {
    while (*a && *b) {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) return 0;
        a++; b++;
    }
    return *a == '\0' && *b == '\0';
}

static int ci_ncmp(const char *a, const char *b, size_t n) {
    size_t i;
    for (i = 0; i < n; i++) {
        char ca = a[i], cb = b[i];
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) return (unsigned char)ca - (unsigned char)cb;
        if (ca == '\0') return 0;
    }
    return 0;
}

const char *http_mime_by_path(const char *path) {
    const char *e = ext_of(path);
    if (ci_eq(e, "html") || ci_eq(e, "htm")) return "text/html; charset=utf-8";
    if (ci_eq(e, "css"))  return "text/css; charset=utf-8";
    if (ci_eq(e, "js"))   return "application/javascript; charset=utf-8";
    if (ci_eq(e, "json")) return "application/json; charset=utf-8";
    if (ci_eq(e, "svg"))  return "image/svg+xml";
    if (ci_eq(e, "png"))  return "image/png";
    if (ci_eq(e, "jpg") || ci_eq(e, "jpeg")) return "image/jpeg";
    if (ci_eq(e, "gif"))  return "image/gif";
    if (ci_eq(e, "webp")) return "image/webp";
    if (ci_eq(e, "ico"))  return "image/x-icon";
    if (ci_eq(e, "txt") || ci_eq(e, "md")) return "text/plain; charset=utf-8";
    return "application/octet-stream";
}

const char *http_sniff_image(const unsigned char *h, size_t len) {
    if (len >= 8 && memcmp(h, "\x89PNG\r\n\x1a\n", 8) == 0) return "image/png";
    if (len >= 3 && h[0] == 0xFF && h[1] == 0xD8 && h[2] == 0xFF) return "image/jpeg";
    if (len >= 6 && (memcmp(h, "GIF87a", 6) == 0 || memcmp(h, "GIF89a", 6) == 0))
        return "image/gif";
    if (len >= 12 && memcmp(h, "RIFF", 4) == 0 && memcmp(h + 8, "WEBP", 4) == 0)
        return "image/webp";
    return "";
}

/* ============================ URL 解码 ============================ */

static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

size_t http_url_decode(const char *in, char *out, size_t cap) {
    size_t o = 0;
    if (!in || !out || cap == 0) return 0;
    while (*in && o + 1 < cap) {
        if (*in == '%' && hexval((unsigned char)in[1]) >= 0 &&
            hexval((unsigned char)in[2]) >= 0) {
            out[o++] = (char)(hexval((unsigned char)in[1]) * 16 +
                              hexval((unsigned char)in[2]));
            in += 3;
        } else if (*in == '+') {
            out[o++] = ' ';
            in++;
        } else {
            out[o++] = *in++;
        }
    }
    out[o] = '\0';
    return o;
}

int http_query_get(const char *query, const char *key,
                   char *out, size_t cap) {
    size_t klen;
    const char *p;

    if (!query || !key || !out || cap == 0) return -1;
    out[0] = '\0';
    klen = strlen(key);
    p = query;

    while (p && *p) {
        const char *amp = strchr(p, '&');
        const char *end = amp ? amp : p + strlen(p);
        if ((size_t)(end - p) > klen && p[klen] == '=' &&
            memcmp(p, key, klen) == 0) {
            char tmp[1024];
            size_t n = (size_t)(end - p - klen - 1);
            if (n >= sizeof(tmp)) n = sizeof(tmp) - 1;
            memcpy(tmp, p + klen + 1, n);
            tmp[n] = '\0';
            http_url_decode(tmp, out, cap);
            return 0;
        }
        p = amp ? amp + 1 : NULL;
    }
    return -1;
}

/* ============================ multipart ============================ */

long http_parse_multipart(const char *body, size_t body_len,
                          const char *ctype,
                          char **data_out, char *name_out, size_t name_cap) {
    char boundary[256];
    size_t blen;
    const char *end;
    const char *cursor;

    if (data_out) *data_out = NULL;
    if (name_out && name_cap) name_out[0] = '\0';
    if (!body || !ctype) return -1;

    if (ci_ncmp(ctype, "multipart/form-data", 19) != 0) {
        return -1;
    }

    {
        const char *b = NULL;
        const char *q = ctype;
        while ((q = strchr(q, ';')) != NULL) {
            q++;
            while (*q == ' ') q++;
            if (strncmp(q, "boundary=", 9) == 0) { b = q + 9; break; }
        }
        if (!b) return -1;
        if (*b == '"') b++;
        blen = 0;
        while (*b && *b != '"' && *b != ';' && blen < sizeof(boundary) - 3) {
            boundary[blen++] = *b++;
        }
        boundary[blen] = '\0';
        if (!blen) return -1;
    }

    end = body + body_len;
    cursor = body;

    for (;;) {
        char sep[264];
        size_t seplen;
        const char *found = NULL;
        const char *part_head;
        const char *scan;
        const char *data;
        const char *data_end = NULL;
        char endsep[280];
        size_t elen;

        sep[0] = '-'; sep[1] = '-';
        memcpy(sep + 2, boundary, blen);
        seplen = blen + 2;
        sep[seplen] = '\0';

        for (scan = cursor; scan + seplen <= end; scan++) {
            if (memcmp(scan, sep, seplen) == 0) { found = scan; break; }
        }
        if (!found) return -1;

        part_head = found + seplen;
        if (part_head + 2 <= end && part_head[0] == '-' && part_head[1] == '-')
            return -1;

        if (part_head + 2 <= end && part_head[0] == '\r' && part_head[1] == '\n')
            part_head += 2;

        data = NULL;
        for (scan = part_head; scan + 4 <= end; scan++) {
            if (scan[0] == '\r' && scan[1] == '\n' &&
                scan[2] == '\r' && scan[3] == '\n') {
                data = scan + 4;
                break;
            }
        }
        if (!data) return -1;

        endsep[0] = '\r'; endsep[1] = '\n';
        endsep[2] = '-'; endsep[3] = '-';
        memcpy(endsep + 4, boundary, blen);
        elen = blen + 4;
        endsep[elen] = '\0';

        for (scan = data; scan + elen <= end; scan++) {
            if (memcmp(scan, endsep, elen) == 0) { data_end = scan; break; }
        }
        if (!data_end) return -1;

        {
            int has_file = 0;
            for (scan = part_head; scan + 10 < data; scan++) {
                if (strncmp(scan, "filename=\"", 10) == 0) {
                    const char *fn = scan + 10;
                    const char *fend = strchr(fn, '"');
                    if (fend && name_out && name_cap) {
                        size_t n = (size_t)(fend - fn);
                        char *base;
                        char *s;
                        if (n >= name_cap) n = name_cap - 1;
                        memcpy(name_out, fn, n);
                        name_out[n] = '\0';
                        base = name_out;
                        for (s = name_out; *s; s++) {
                            if (*s == '\\' || *s == '/') base = s + 1;
                        }
                        if (base != name_out) {
                            memmove(name_out, base, strlen(base) + 1);
                        }
                    }
                    has_file = 1;
                    break;
                }
            }
            if (has_file) {
                size_t dlen = (size_t)(data_end - data);
                char *buf = (char *)malloc(dlen + 1);
                if (!buf) return -1;
                memcpy(buf, data, dlen);
                buf[dlen] = '\0';
                if (data_out) *data_out = buf;
                return (long)dlen;
            }
        }

        cursor = data_end + elen;
    }
}

/* ============================ 底层读写 ============================ */

static long sock_read(sock_t s, char *buf, size_t cap) {
#ifdef ASKAI_OS_WINDOWS
    return (long)recv(s, buf, (int)cap, 0);
#else
    return (long)recv(s, buf, cap, 0);
#endif
}

static int sock_write_all(sock_t s, const char *data, size_t len) {
    size_t off = 0;
    while (off < len) {
        long n;
#ifdef ASKAI_OS_WINDOWS
        n = (long)send(s, data + off, (int)(len - off), 0);
#else
        n = (long)send(s, data + off, len - off, MSG_NOSIGNAL);
#endif
        if (n <= 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

int http_write_raw(http_conn *c, const char *data, size_t len) {
    if (!c || c->closed) return -1;
    if (sock_write_all(c->sock, data, len) != 0) {
        c->closed = 1;
        return -1;
    }
    return 0;
}

long http_read_raw(http_conn *c, char *buf, size_t cap) {
    if (!c || c->closed) return -1;
    return sock_read(c->sock, buf, cap);
}

static int rbuf_reserve(http_conn *c, size_t need) {
    if (c->rcap - c->rlen >= need) return 0;
    {
        size_t ncap = c->rcap ? c->rcap : 4096;
        char *nb;
        while (ncap - c->rlen < need) ncap *= 2;
        nb = (char *)realloc(c->rbuf, ncap);
        if (!nb) return -1;
        c->rbuf = nb;
        c->rcap = ncap;
    }
    return 0;
}

void http_send_head(http_conn *c, int status, const char *ctype,
                    size_t content_length, const char *extra) {
    char head[1024];
    int n;

    if (!c || c->closed) return;
    n = snprintf(head, sizeof(head),
                 "HTTP/1.1 %d %s\r\n"
                 "Content-Type: %s\r\n"
                 "Content-Length: %llu\r\n"
                 "Cache-Control: no-store\r\n"
                 "Connection: close\r\n"
                 "%s"
                 "\r\n",
                 status, http_status_text(status),
                 ctype ? ctype : "application/octet-stream",
                 (unsigned long long)content_length,
                 extra ? extra : "");
    if (n < 0 || (size_t)n >= sizeof(head)) {
        c->closed = 1;
        return;
    }
    http_write_raw(c, head, (size_t)n);
}

void http_send_text(http_conn *c, int status, const char *ctype,
                    const char *body, size_t len) {
    http_send_head(c, status, ctype, len, NULL);
    if (body && len) http_write_raw(c, body, len);
}

void http_send_json(http_conn *c, int status, const char *json, size_t len) {
    http_send_text(c, status, "application/json; charset=utf-8", json, len);
}

int http_send_file(http_conn *c, const char *path, const char *ctype) {
    FILE *f;
    long size;
    char head[512];
    int n;
    char buf[65536];

    if (!c) return -1;
    f = fopen(path, "rb");
    if (!f) {
        const char *m = "404 Not Found";
        http_send_text(c, 404, "text/plain; charset=utf-8", m, strlen(m));
        return -1;
    }
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    size = ftell(f);
    if (size < 0) { fclose(f); return -1; }
    rewind(f);

    n = snprintf(head, sizeof(head),
                 "HTTP/1.1 200 OK\r\n"
                 "Content-Type: %s\r\n"
                 "Content-Length: %ld\r\n"
                 "Cache-Control: no-store\r\n"
                 "Connection: close\r\n"
                 "\r\n",
                 ctype ? ctype : http_mime_by_path(path), size);
    if (n < 0 || (size_t)n >= sizeof(head)) { fclose(f); return -1; }
    if (http_write_raw(c, head, (size_t)n) != 0) { fclose(f); return -1; }

    for (;;) {
        size_t got = fread(buf, 1, sizeof(buf), f);
        if (got == 0) break;
        if (http_write_raw(c, buf, got) != 0) { fclose(f); return -1; }
    }
    fclose(f);
    return 0;
}

/* ============================ 请求解析 ============================ */

static char *find_header_end(char *buf, size_t len) {
    size_t i;
    for (i = 0; i + 3 < len; i++) {
        if (buf[i] == '\r' && buf[i + 1] == '\n' &&
            buf[i + 2] == '\r' && buf[i + 3] == '\n') {
            return buf + i + 4;
        }
    }
    return NULL;
}

static int head_field(const char *head, const char *name,
                      char *out, size_t cap) {
    const char *p = head;
    size_t nlen = strlen(name);
    out[0] = '\0';
    while (p && *p) {
        const char *eol = strchr(p, '\n');
        size_t linelen = eol ? (size_t)(eol - p) : strlen(p);
        if (linelen > nlen && p[nlen] == ':' && ci_ncmp(p, name, nlen) == 0) {
            const char *v = p + nlen + 1;
            const char *vend = p + linelen;
            size_t vlen;
            while (v < vend && (*v == ' ' || *v == '\t')) v++;
            while (vend > v && (vend[-1] == '\r' || vend[-1] == ' ' ||
                                vend[-1] == '\t')) vend--;
            vlen = (size_t)(vend - v);
            if (vlen >= cap) vlen = cap - 1;
            memcpy(out, v, vlen);
            out[vlen] = '\0';
            return 0;
        }
        if (!eol) break;
        p = eol + 1;
    }
    return -1;
}

static void handle_conn(http_server *srv, http_conn *c) {
    char *hdr_end = NULL;
    char line[2048];
    const char *sp1, *sp2;
    char method[16], rawpath[2048], path[2048];
    char query[1024];
    char *qmark;
    char *body = NULL;
    size_t body_len = 0;
    http_request req;

    for (;;) {
        long n;
        if (c->rlen >= ASKAI_HTTP_MAX_HEAD) {
            const char *m = "413 Payload Too Large";
            http_send_text(c, 413, "text/plain; charset=utf-8", m, strlen(m));
            return;
        }
        if (rbuf_reserve(c, 2048) != 0) return;
        n = sock_read(c->sock, c->rbuf + c->rlen, c->rcap - c->rlen);
        if (n <= 0) return;
        c->rlen += (size_t)n;
        hdr_end = find_header_end(c->rbuf, c->rlen);
        if (hdr_end) break;
    }

    {
        char *crlf = strstr(c->rbuf, "\r\n");
        size_t linelen;
        if (!crlf) return;
        linelen = (size_t)(crlf - c->rbuf);
        if (linelen >= sizeof(line)) return;
        memcpy(line, c->rbuf, linelen);
        line[linelen] = '\0';
    }
    sp1 = strchr(line, ' ');
    if (!sp1) {
        const char *m = "400 Bad Request";
        http_send_text(c, 400, "text/plain; charset=utf-8", m, strlen(m));
        return;
    }
    {
        size_t mlen = (size_t)(sp1 - line);
        if (mlen >= sizeof(method)) return;
        memcpy(method, line, mlen);
        method[mlen] = '\0';
    }
    sp2 = strchr(sp1 + 1, ' ');
    if (!sp2) {
        const char *m = "400 Bad Request";
        http_send_text(c, 400, "text/plain; charset=utf-8", m, strlen(m));
        return;
    }
    {
        size_t plen = (size_t)(sp2 - sp1 - 1);
        if (plen >= sizeof(rawpath)) return;
        memcpy(rawpath, sp1 + 1, plen);
        rawpath[plen] = '\0';
    }

    qmark = strchr(rawpath, '?');
    if (qmark) {
        *qmark = '\0';
        snprintf(query, sizeof(query), "%s", qmark + 1);
    } else {
        query[0] = '\0';
    }
    http_url_decode(rawpath, path, sizeof(path));

    if (strcmp(method, "POST") == 0) {
        char clen_s[32];
        long clen = 0;
        size_t already;

        if (head_field(c->rbuf, "Content-Length", clen_s, sizeof(clen_s)) == 0) {
            clen = atol(clen_s);
        }
        if (clen < 0 || (size_t)clen > ASKAI_HTTP_MAX_BODY) {
            const char *m = "413 Payload Too Large";
            http_send_text(c, 413, "text/plain; charset=utf-8", m, strlen(m));
            return;
        }
        body = (char *)malloc((size_t)clen + 1);
        if (!body) return;

        already = c->rlen - (size_t)(hdr_end - c->rbuf);
        if (already > (size_t)clen) already = (size_t)clen;
        if (already) memcpy(body, hdr_end, already);

        while (already < (size_t)clen) {
            long n = sock_read(c->sock, body + already, (size_t)clen - already);
            if (n <= 0) { free(body); return; }
            already += (size_t)n;
        }
        body[clen] = '\0';
        body_len = (size_t)clen;
    }

    req.method   = method;
    req.path     = path;
    req.query    = query;
    req.headers  = c->rbuf;
    req.body     = body;
    req.body_len = body_len;

    {
        char upgrade[64];
        int is_ws = 0;
        if (head_field(c->rbuf, "Upgrade", upgrade, sizeof(upgrade)) == 0) {
            if (ci_ncmp(upgrade, "websocket", 9) == 0) is_ws = 1;
        }
        if (is_ws && srv->on_ws) {
            srv->on_ws(c, &req);
        } else if (srv->on_request) {
            srv->on_request(c, &req);
        } else {
            const char *m = "404 Not Found";
            http_send_text(c, 404, "text/plain; charset=utf-8", m, strlen(m));
        }
    }

    free(body);
}

/* ============================ 线程 / 监听 ============================ */

typedef struct {
    http_server *srv;
    sock_t       sock;
} conn_ctx;

static void conn_run(void *arg) {
    conn_ctx *ctx = (conn_ctx *)arg;
    http_conn c;

    memset(&c, 0, sizeof(c));
    c.sock = ctx->sock;

    handle_conn(ctx->srv, &c);

    CLOSESOCK(c.sock);
    free(c.rbuf);
    free(ctx);
}

#ifdef ASKAI_OS_WINDOWS
static DWORD WINAPI conn_thread_win(LPVOID arg) {
    conn_run(arg);
    return 0;
}
#else
static void *conn_thread_posix(void *arg) {
    conn_run(arg);
    return NULL;
}
#endif

http_server *http_start(const http_config *cfg, char *err, size_t errcap) {
    http_server *srv;
    sock_t ls;
    struct sockaddr_in addr;
    int yes = 1;

    if (err && errcap) err[0] = '\0';

#ifdef ASKAI_OS_WINDOWS
    {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
            if (err) snprintf(err, errcap, "WSAStartup 失败");
            return NULL;
        }
    }
#endif

    ls = socket(AF_INET, SOCK_STREAM, 0);
    if (ls == INVALID_SOCKET) {
        if (err) snprintf(err, errcap, "socket() 失败: %d", SOCK_ERR);
        return NULL;
    }

    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof(yes));

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)cfg->port);
    if (inet_pton(AF_INET, cfg->bind_addr ? cfg->bind_addr : "127.0.0.1",
                  &addr.sin_addr) != 1) {
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    }

    if (bind(ls, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        if (err) snprintf(err, errcap, "bind %s:%d 失败: %d",
                          cfg->bind_addr ? cfg->bind_addr : "127.0.0.1",
                          cfg->port, SOCK_ERR);
        CLOSESOCK(ls);
        return NULL;
    }

    if (listen(ls, 32) != 0) {
        if (err) snprintf(err, errcap, "listen 失败: %d", SOCK_ERR);
        CLOSESOCK(ls);
        return NULL;
    }

    srv = (http_server *)calloc(1, sizeof(*srv));
    if (!srv) {
        CLOSESOCK(ls);
        if (err) snprintf(err, errcap, "内存不足");
        return NULL;
    }
    srv->listen_sock = ls;
    srv->on_request  = cfg->on_request;
    srv->on_ws       = cfg->on_ws;
    srv->web_root    = cfg->web_root ? strdup(cfg->web_root) : NULL;
    srv->stop        = 0;

    {
        struct sockaddr_in got;
#ifdef ASKAI_OS_WINDOWS
        int glen = (int)sizeof(got);
#else
        socklen_t glen = sizeof(got);
#endif
        if (getsockname(ls, (struct sockaddr *)&got, &glen) == 0) {
            srv->port = ntohs(got.sin_port);
        } else {
            srv->port = cfg->port;
        }
    }

    return srv;
}

int http_port(const http_server *srv) {
    return srv ? srv->port : 0;
}

void http_serve_forever(http_server *srv) {
    if (!srv) return;
    while (!srv->stop) {
        struct sockaddr_in peer;
#ifdef ASKAI_OS_WINDOWS
        int plen = (int)sizeof(peer);
#else
        socklen_t plen = sizeof(peer);
#endif
        sock_t cs = accept(srv->listen_sock, (struct sockaddr *)&peer, &plen);
        conn_ctx *ctx;

        if (cs == INVALID_SOCKET) {
            if (srv->stop) break;
            continue;
        }
        ctx = (conn_ctx *)malloc(sizeof(*ctx));
        if (!ctx) { CLOSESOCK(cs); continue; }
        ctx->srv = srv;
        ctx->sock = cs;

#ifdef ASKAI_OS_WINDOWS
        {
            HANDLE h = CreateThread(NULL, 0, conn_thread_win, ctx, 0, NULL);
            if (h) CloseHandle(h);
            else { CLOSESOCK(cs); free(ctx); }
        }
#else
        {
            pthread_t t;
            if (pthread_create(&t, NULL, conn_thread_posix, ctx) == 0) {
                pthread_detach(t);
            } else {
                CLOSESOCK(cs);
                free(ctx);
            }
        }
#endif
    }
}

void http_stop(http_server *srv) {
    if (!srv) return;
    srv->stop = 1;
    CLOSESOCK(srv->listen_sock);
    free(srv->web_root);
    free(srv);
}
