/*
 * Copyright (C) 2026  zc113j  (GPL-3.0, see LICENSE)
 * ws.c - WebSocket 帧编解码实现
 *
 * 手写 SHA-1 与 Base64, 避免为了握手引入 OpenSSL 依赖。
 * 这两段都是教科书实现, 只用于 Sec-WebSocket-Accept 的生成, 不是安全边界。
 */
#include "ws.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================ SHA-1 ============================ */

typedef struct {
    uint32_t h[5];
    uint64_t bits;
    unsigned char buf[64];
    size_t   buflen;
} sha1_ctx;

static uint32_t sha1_rol(uint32_t v, int n) {
    return (v << n) | (v >> (32 - n));
}

static void sha1_block(sha1_ctx *c, const unsigned char *p) {
    uint32_t w[80];
    uint32_t a, b, d, e, f, k, t, cc;
    int i;

    for (i = 0; i < 16; i++) {
        w[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) |
               ((uint32_t)p[i * 4 + 2] << 8) | ((uint32_t)p[i * 4 + 3]);
    }
    for (i = 16; i < 80; i++) {
        w[i] = sha1_rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }

    a = c->h[0]; b = c->h[1]; cc = c->h[2]; d = c->h[3]; e = c->h[4];

    for (i = 0; i < 80; i++) {
        if (i < 20) {
            f = (b & cc) | ((~b) & d);
            k = 0x5A827999u;
        } else if (i < 40) {
            f = b ^ cc ^ d;
            k = 0x6ED9EBA1u;
        } else if (i < 60) {
            f = (b & cc) | (b & d) | (cc & d);
            k = 0x8F1BBCDCu;
        } else {
            f = b ^ cc ^ d;
            k = 0xCA62C1D6u;
        }
        t = sha1_rol(a, 5) + f + e + k + w[i];
        e = d; d = cc; cc = sha1_rol(b, 30); b = a; a = t;
    }

    c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d; c->h[4] += e;
}

static void sha1_init(sha1_ctx *c) {
    c->h[0] = 0x67452301u; c->h[1] = 0xEFCDAB89u; c->h[2] = 0x98BADCFEu;
    c->h[3] = 0x10325476u; c->h[4] = 0xC3D2E1F0u;
    c->bits = 0;
    c->buflen = 0;
}

static void sha1_update(sha1_ctx *c, const void *data, size_t len) {
    const unsigned char *p = (const unsigned char *)data;
    c->bits += (uint64_t)len * 8;

    if (c->buflen) {
        size_t need = 64 - c->buflen;
        if (len < need) {
            memcpy(c->buf + c->buflen, p, len);
            c->buflen += len;
            return;
        }
        memcpy(c->buf + c->buflen, p, need);
        sha1_block(c, c->buf);
        p += need;
        len -= need;
        c->buflen = 0;
    }
    while (len >= 64) {
        sha1_block(c, p);
        p += 64;
        len -= 64;
    }
    if (len) {
        memcpy(c->buf, p, len);
        c->buflen = len;
    }
}

static void sha1_final(sha1_ctx *c, unsigned char out[20]) {
    uint64_t bits = c->bits;
    unsigned char pad = 0x80;
    unsigned char zero = 0;
    unsigned char lenbuf[8];
    int i;

    sha1_update(c, &pad, 1);
    while (c->buflen != 56) {
        sha1_update(c, &zero, 1);
    }
    for (i = 0; i < 8; i++) {
        lenbuf[i] = (unsigned char)((bits >> (56 - i * 8)) & 0xFF);
    }
    sha1_update(c, lenbuf, 8);

    for (i = 0; i < 5; i++) {
        out[i * 4]     = (unsigned char)((c->h[i] >> 24) & 0xFF);
        out[i * 4 + 1] = (unsigned char)((c->h[i] >> 16) & 0xFF);
        out[i * 4 + 2] = (unsigned char)((c->h[i] >> 8) & 0xFF);
        out[i * 4 + 3] = (unsigned char)(c->h[i] & 0xFF);
    }
}

/* ============================ Base64 ============================ */

static const char B64[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

/* 编码, 返回写入长度 (不含 NUL), cap 不足返回 -1 */
static long base64_encode(const unsigned char *in, size_t len,
                          char *out, size_t cap) {
    size_t need = (len + 2) / 3 * 4;
    size_t i, o = 0;

    if (need + 1 > cap) {
        return -1;
    }
    for (i = 0; i + 2 < len; i += 3) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8) |
                     in[i + 2];
        out[o++] = B64[(v >> 18) & 0x3F];
        out[o++] = B64[(v >> 12) & 0x3F];
        out[o++] = B64[(v >> 6) & 0x3F];
        out[o++] = B64[v & 0x3F];
    }
    if (i < len) {
        uint32_t v = (uint32_t)in[i] << 16;
        int rem = (int)(len - i);
        if (rem == 2) {
            v |= (uint32_t)in[i + 1] << 8;
        }
        out[o++] = B64[(v >> 18) & 0x3F];
        out[o++] = B64[(v >> 12) & 0x3F];
        out[o++] = (rem == 2) ? B64[(v >> 6) & 0x3F] : '=';
        out[o++] = '=';
    }
    out[o] = '\0';
    return (long)o;
}

/* ============================ HTTP 头解析 ============================ */

static int ci_equal(const char *a, const char *b, size_t n) {
    size_t i;
    for (i = 0; i < n; i++) {
        char ca = a[i], cb = b[i];
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) return 0;
    }
    return 1;
}

int ws_header_get(const char *headers, const char *name,
                  char *out, size_t cap) {
    const char *p = headers;
    size_t nlen = strlen(name);

    if (!headers || !name || !out || cap == 0) {
        return -1;
    }
    out[0] = '\0';

    while (p && *p) {
        const char *eol = strchr(p, '\n');
        size_t linelen = eol ? (size_t)(eol - p) : strlen(p);

        /* 行首匹配 "name:" (大小写不敏感) */
        if (linelen > nlen && p[nlen] == ':' && ci_equal(p, name, nlen)) {
            const char *v = p + nlen + 1;
            const char *vend = p + linelen;
            size_t vlen;

            while (v < vend && (*v == ' ' || *v == '\t')) v++;
            while (vend > v && (vend[-1] == '\r' || vend[-1] == ' ' ||
                                vend[-1] == '\t')) {
                vend--;
            }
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

int ws_build_handshake(const char *headers, char *out, size_t cap,
                       size_t *out_len) {
    char key[128];
    char concat[256];
    unsigned char digest[20];
    char accept[64];
    sha1_ctx ctx;
    int n;

    if (ws_header_get(headers, "Sec-WebSocket-Key", key, sizeof(key)) != 0) {
        return -1;
    }
    if (key[0] == '\0') {
        return -1;
    }

    /* RFC 6455: accept = base64(sha1(key + GUID)) */
    snprintf(concat, sizeof(concat), "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11",
             key);

    sha1_init(&ctx);
    sha1_update(&ctx, concat, strlen(concat));
    sha1_final(&ctx, digest);

    if (base64_encode(digest, sizeof(digest), accept, sizeof(accept)) < 0) {
        return -1;
    }

    n = snprintf(out, cap,
                 "HTTP/1.1 101 Switching Protocols\r\n"
                 "Upgrade: websocket\r\n"
                 "Connection: Upgrade\r\n"
                 "Sec-WebSocket-Accept: %s\r\n"
                 "\r\n",
                 accept);
    if (n < 0 || (size_t)n >= cap) {
        return -1;
    }
    if (out_len) {
        *out_len = (size_t)n;
    }
    return 0;
}

/* ============================ 帧编码 ============================ */

size_t ws_frame_size(size_t payload_len, int mask) {
    size_t hdr;
    if (payload_len < 126) {
        hdr = 2;
    } else if (payload_len <= 0xFFFFu) {
        hdr = 4;
    } else {
        hdr = 10;
    }
    return hdr + (mask ? 4 : 0) + payload_len;
}

long ws_encode_frame(int op, const char *payload, size_t len, int mask,
                     char *out, size_t cap) {
    size_t need = ws_frame_size(len, mask);
    size_t o = 0;
    size_t i;
    unsigned char maskkey[4];

    if (!out || need > cap) {
        return -1;
    }

    if (mask) {
        /* 掩码键用时间/地址做种子; 服务端发帧通常不用掩码 */
        static unsigned int seed = 0x9E3779B9u;
        seed = seed * 1103515245u + 12345u;
        maskkey[0] = (unsigned char)(seed >> 24);
        maskkey[1] = (unsigned char)(seed >> 16);
        maskkey[2] = (unsigned char)(seed >> 8);
        maskkey[3] = (unsigned char)(seed);
    }

    /* 第一字节: FIN + opcode */
    out[o++] = (char)(0x80 | (op & 0x0F));

    /* 第二字节: MASK + 长度 */
    if (len < 126) {
        out[o++] = (char)((mask ? 0x80 : 0) | (unsigned char)len);
    } else if (len <= 0xFFFFu) {
        out[o++] = (char)((mask ? 0x80 : 0) | 126);
        out[o++] = (char)((len >> 8) & 0xFF);
        out[o++] = (char)(len & 0xFF);
    } else {
        int k;
        out[o++] = (char)((mask ? 0x80 : 0) | 127);
        for (k = 7; k >= 0; k--) {
            out[o++] = (char)(((uint64_t)len >> (k * 8)) & 0xFF);
        }
    }

    if (mask) {
        memcpy(out + o, maskkey, 4);
        o += 4;
        for (i = 0; i < len; i++) {
            out[o + i] = (char)(((unsigned char)payload[i]) ^ maskkey[i & 3]);
        }
        o += len;
    } else if (len) {
        memcpy(out + o, payload, len);
        o += len;
    }

    return (long)o;
}

long ws_encode_text(const char *json, size_t len, char *out, size_t cap) {
    return ws_encode_frame(WS_OP_TEXT, json, len, 0, out, cap);
}

long ws_encode_close(int code, const char *reason, char *out, size_t cap) {
    char body[128];
    size_t rlen = reason ? strlen(reason) : 0;
    size_t blen;

    if (rlen > 123) rlen = 123;
    body[0] = (char)((code >> 8) & 0xFF);
    body[1] = (char)(code & 0xFF);
    if (rlen) {
        memcpy(body + 2, reason, rlen);
    }
    blen = 2 + rlen;
    return ws_encode_frame(WS_OP_CLOSE, body, blen, 0, out, cap);
}

/* ============================ 帧解码 ============================ */

int ws_decode_frame_ex(const char *buf, size_t len, ws_frame *frame,
                       int expect_mask) {
    const unsigned char *p = (const unsigned char *)buf;
    size_t need = 2;
    size_t paylen;
    int masked;
    int op;
    size_t hdrlen;
    unsigned char maskkey[4];
    size_t i;

    memset(frame, 0, sizeof(*frame));

    if (len < 2) {
        return 0;
    }

    op       = p[0] & 0x0F;
    frame->fin = (p[0] & 0x80) ? 1 : 0;
    masked   = (p[1] & 0x80) ? 1 : 0;
    paylen   = (size_t)(p[1] & 0x7F);

    /* 控制帧不能分片, 负载 <= 125 */
    if (op & 0x08) {
        if (!frame->fin || paylen > 125) {
            frame->error = 1;
            return -1;
        }
    }

    if (paylen == 126) {
        need = 4;
        if (len < need) return 0;
        paylen = ((size_t)p[2] << 8) | (size_t)p[3];
        hdrlen = 4;
    } else if (paylen == 127) {
        uint64_t v = 0;
        int k;
        need = 10;
        if (len < need) return 0;
        for (k = 0; k < 8; k++) {
            v = (v << 8) | p[2 + k];
        }
        if (v > ASKAI_WS_MAX_FRAME) {
            frame->error = 2;   /* 帧太大 */
            return -1;
        }
        paylen = (size_t)v;
        hdrlen = 10;
    } else {
        hdrlen = 2;
    }

    if (masked) {
        if (len < hdrlen + 4) return 0;
        memcpy(maskkey, p + hdrlen, 4);
        hdrlen += 4;
    }

    if (len < hdrlen + paylen) {
        return 0;   /* 数据还没收全 */
    }

    frame->op  = op;
    frame->len = paylen;
    frame->consumed = hdrlen + paylen;

    /* +1 便于当 C 字符串用 */
    frame->payload = (char *)malloc(paylen + 1);
    if (!frame->payload) {
        frame->error = 3;
        return -1;
    }
    if (paylen) {
        memcpy(frame->payload, p + hdrlen, paylen);
        if (masked) {
            for (i = 0; i < paylen; i++) {
                frame->payload[i] =
                    (char)(((unsigned char)frame->payload[i]) ^ maskkey[i & 3]);
            }
        }
    }
    frame->payload[paylen] = '\0';

    /* 服务端收帧时客户端必须加掩码; 客户端收帧时服务端不加掩码 */
    if (expect_mask && !masked) {
        frame->error = 4;
        free(frame->payload);
        frame->payload = NULL;
        return -1;
    }

    return 1;
}

int ws_decode_frame(const char *buf, size_t len, ws_frame *frame) {
    return ws_decode_frame_ex(buf, len, frame, 1);
}

void ws_frame_free(ws_frame *frame) {
    if (frame && frame->payload) {
        free(frame->payload);
        frame->payload = NULL;
        frame->len = 0;
    }
}

const char *ws_error_text(int code) {
    switch (code) {
        case 1: return "控制帧格式错误 (不能分片或负载超过 125 字节)";
        case 2: return "帧超过上限";
        case 3: return "内存不足";
        case 4: return "客户端帧未加掩码";
        default: return "未知帧错误";
    }
}
