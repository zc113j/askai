/*
 * Copyright (C) 2026  zc113j  (GPL-3.0, see LICENSE)
 * json.c - 极简 JSON 解析/生成器实现
 */
#include "json.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#ifdef _WIN32
#  include <windows.h>
#endif

/* ============================ 内存工具 ============================ */

static void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    return p;
}

static void *xcalloc(size_t n, size_t sz) {
    void *p = calloc(n ? n : 1, sz ? sz : 1);
    return p;
}

static char *xstrndup(const char *s, size_t n) {
    char *p = (char *)xmalloc(n + 1);
    if (!p) return NULL;
    if (n) memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

/* ============================ 解析器 ============================ */

typedef struct {
    const char *p;
    const char *end;
    const char *start;
    char       *err;
    size_t      errcap;
    int         failed;
} parser;

static void perr(parser *ps, const char *msg) {
    if (ps->failed) return;
    ps->failed = 1;
    if (ps->err && ps->errcap) {
        snprintf(ps->err, ps->errcap, "%s at offset %lld",
                    msg, (long long)(ps->p - ps->start));
    }
}

static void skip_ws(parser *ps) {
    while (ps->p < ps->end) {
        char c = *ps->p;
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') ps->p++;
        else break;
    }
}

static json_value *new_value(json_type t) {
    json_value *v = (json_value *)xcalloc(1, sizeof(json_value));
    if (v) v->type = t;
    return v;
}

static json_value *parse_value(parser *ps, int depth);

/* 解析 \uXXXX 为 UTF-8; 支持代理对 */
static int parse_hex4(parser *ps, unsigned *out) {
    unsigned v = 0;
    int i;
    if (ps->end - ps->p < 4) { perr(ps, "truncated \\u escape"); return 0; }
    for (i = 0; i < 4; i++) {
        char c = ps->p[i];
        v <<= 4;
        if (c >= '0' && c <= '9')      v |= (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
        else { perr(ps, "bad hex in \\u escape"); return 0; }
    }
    ps->p += 4;
    *out = v;
    return 1;
}

static void utf8_encode(unsigned cp, char *out, size_t *n) {
    if (cp < 0x80) {
        out[0] = (char)cp; *n = 1;
    } else if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        *n = 2;
    } else if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        *n = 3;
    } else {
        out[0] = (char)(0xF0 | (cp >> 18));
        out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[3] = (char)(0x80 | (cp & 0x3F));
        *n = 4;
    }
}

static char *parse_string_raw(parser *ps, size_t *outlen) {
    /* ps->p 指向开引号 */
    size_t cap = 32, len = 0;
    char *buf;

    if (ps->p >= ps->end || *ps->p != '"') { perr(ps, "expected string"); return NULL; }
    ps->p++;

    buf = (char *)xmalloc(cap);
    if (!buf) { perr(ps, "oom"); return NULL; }

    while (ps->p < ps->end) {
        unsigned char c = (unsigned char)*ps->p;

        if (c == '"') {
            ps->p++;
            buf[len] = '\0';
            *outlen = len;
            return buf;
        }

        if (len + 8 >= cap) {
            char *nb;
            cap *= 2;
            nb = (char *)realloc(buf, cap);
            if (!nb) { free(buf); perr(ps, "oom"); return NULL; }
            buf = nb;
        }

        if (c == '\\') {
            ps->p++;
            if (ps->p >= ps->end) { free(buf); perr(ps, "truncated escape"); return NULL; }
            switch (*ps->p) {
            case '"':  buf[len++] = '"';  ps->p++; break;
            case '\\': buf[len++] = '\\'; ps->p++; break;
            case '/':  buf[len++] = '/';  ps->p++; break;
            case 'b':  buf[len++] = '\b'; ps->p++; break;
            case 'f':  buf[len++] = '\f'; ps->p++; break;
            case 'n':  buf[len++] = '\n'; ps->p++; break;
            case 'r':  buf[len++] = '\r'; ps->p++; break;
            case 't':  buf[len++] = '\t'; ps->p++; break;
            case 'u': {
                unsigned cp;
                ps->p++;  /* 跳过 'u' */
                if (!parse_hex4(ps, &cp)) { free(buf); return NULL; }
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    /* 高位代理, 期待 \uD[C-F]xx */
                    unsigned lo;
                    if (ps->end - ps->p >= 6 && ps->p[0] == '\\' && ps->p[1] == 'u') {
                        ps->p += 2;
                        if (!parse_hex4(ps, &lo)) { free(buf); return NULL; }
                        if (lo >= 0xDC00 && lo <= 0xDFFF) {
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        } else {
                            cp = 0xFFFD;
                        }
                    } else {
                        cp = 0xFFFD;
                    }
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    cp = 0xFFFD;  /* 孤立低位代理 */
                }
                {
                    size_t n = 0;
                    utf8_encode(cp, buf + len, &n);
                    len += n;
                }
                break;
            }
            default:
                free(buf); perr(ps, "bad escape"); return NULL;
            }
        } else if (c < 0x20) {
            free(buf); perr(ps, "raw control char in string"); return NULL;
        } else {
            buf[len++] = (char)c;
            ps->p++;
        }
    }

    free(buf);
    perr(ps, "unterminated string");
    return NULL;
}

static json_value *parse_number(parser *ps) {
    const char *s = ps->p;
    char *endp = NULL;
    double d;
    char tmp[64];
    size_t n = 0;

    /* 手动收集合法数字字符, 避免 strtod 读越界 */
    while (ps->p < ps->end && n < sizeof(tmp) - 1) {
        char c = *ps->p;
        if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' ||
            c == 'e' || c == 'E') {
            tmp[n++] = c;
            ps->p++;
        } else {
            break;
        }
    }
    if (n == 0) { perr(ps, "expected number"); return NULL; }
    tmp[n] = '\0';

    d = strtod(tmp, &endp);
    if (endp == tmp) { ps->p = s; perr(ps, "invalid number"); return NULL; }

    {
        json_value *v = new_value(JSON_NUM);
        if (!v) { perr(ps, "oom"); return NULL; }
        v->u.num = d;
        return v;
    }
}

static json_value *parse_array(parser *ps, int depth) {
    json_value *v = new_value(JSON_ARR);
    size_t cap = 8;

    if (!v) { perr(ps, "oom"); return NULL; }
    ps->p++; /* '[' */

    v->u.arr.items = (json_value **)xcalloc(cap, sizeof(json_value *));
    v->u.arr.count = 0;
    if (!v->u.arr.items) { free(v); perr(ps, "oom"); return NULL; }

    skip_ws(ps);
    if (ps->p < ps->end && *ps->p == ']') { ps->p++; return v; }

    for (;;) {
        json_value *item;
        skip_ws(ps);
        item = parse_value(ps, depth + 1);
        if (!item) { json_free(v); return NULL; }

        if (v->u.arr.count >= cap) {
            json_value **ni;
            cap *= 2;
            ni = (json_value **)realloc(v->u.arr.items, cap * sizeof(json_value *));
            if (!ni) { json_free(item); json_free(v); perr(ps, "oom"); return NULL; }
            v->u.arr.items = ni;
        }
        v->u.arr.items[v->u.arr.count++] = item;

        skip_ws(ps);
        if (ps->p >= ps->end) { json_free(v); perr(ps, "unterminated array"); return NULL; }
        if (*ps->p == ',') { ps->p++; continue; }
        if (*ps->p == ']') { ps->p++; return v; }
        json_free(v); perr(ps, "expected ',' or ']'"); return NULL;
    }
}

static json_value *parse_object(parser *ps, int depth) {
    json_value *v = new_value(JSON_OBJ);
    size_t cap = 8;

    if (!v) { perr(ps, "oom"); return NULL; }
    ps->p++; /* '{' */

    v->u.obj.keys   = (char **)xcalloc(cap, sizeof(char *));
    v->u.obj.keylen = (size_t *)xcalloc(cap, sizeof(size_t));
    v->u.obj.vals   = (json_value **)xcalloc(cap, sizeof(json_value *));
    v->u.obj.count  = 0;
    if (!v->u.obj.keys || !v->u.obj.keylen || !v->u.obj.vals) {
        json_free(v); perr(ps, "oom"); return NULL;
    }

    skip_ws(ps);
    if (ps->p < ps->end && *ps->p == '}') { ps->p++; return v; }

    for (;;) {
        char *key;
        size_t klen = 0;
        json_value *val;

        skip_ws(ps);
        key = parse_string_raw(ps, &klen);
        if (!key) { json_free(v); return NULL; }

        skip_ws(ps);
        if (ps->p >= ps->end || *ps->p != ':') {
            free(key); json_free(v); perr(ps, "expected ':'"); return NULL;
        }
        ps->p++;

        val = parse_value(ps, depth + 1);
        if (!val) { free(key); json_free(v); return NULL; }

        if (v->u.obj.count >= cap) {
            char **nk; size_t *nkl; json_value **nv;
            cap *= 2;
            nk  = (char **)realloc(v->u.obj.keys, cap * sizeof(char *));
            nkl = (size_t *)realloc(v->u.obj.keylen, cap * sizeof(size_t));
            nv  = (json_value **)realloc(v->u.obj.vals, cap * sizeof(json_value *));
            if (!nk || !nkl || !nv) {
                free(key); json_free(val); json_free(v); perr(ps, "oom"); return NULL;
            }
            v->u.obj.keys = nk; v->u.obj.keylen = nkl; v->u.obj.vals = nv;
        }
        v->u.obj.keys[v->u.obj.count]   = key;
        v->u.obj.keylen[v->u.obj.count] = klen;
        v->u.obj.vals[v->u.obj.count]   = val;
        v->u.obj.count++;

        skip_ws(ps);
        if (ps->p >= ps->end) { json_free(v); perr(ps, "unterminated object"); return NULL; }
        if (*ps->p == ',') { ps->p++; continue; }
        if (*ps->p == '}') { ps->p++; return v; }
        json_free(v); perr(ps, "expected ',' or '}'"); return NULL;
    }
}

static json_value *parse_value(parser *ps, int depth) {
    if (depth > 200) { perr(ps, "nesting too deep"); return NULL; }
    skip_ws(ps);
    if (ps->p >= ps->end) { perr(ps, "unexpected end of input"); return NULL; }

    switch (*ps->p) {
    case '{': return parse_object(ps, depth);
    case '[': return parse_array(ps, depth);
    case '"': {
        size_t len = 0;
        char *s = parse_string_raw(ps, &len);
        json_value *v;
        if (!s) return NULL;
        v = new_value(JSON_STR);
        if (!v) { free(s); perr(ps, "oom"); return NULL; }
        v->u.str.ptr = s;
        v->u.str.len = len;
        return v;
    }
    case 't':
        if (ps->end - ps->p >= 4 && memcmp(ps->p, "true", 4) == 0) {
            json_value *v = new_value(JSON_BOOL);
            if (!v) { perr(ps, "oom"); return NULL; }
            v->u.boolean = 1;
            ps->p += 4;
            return v;
        }
        perr(ps, "bad literal"); return NULL;
    case 'f':
        if (ps->end - ps->p >= 5 && memcmp(ps->p, "false", 5) == 0) {
            json_value *v = new_value(JSON_BOOL);
            if (!v) { perr(ps, "oom"); return NULL; }
            v->u.boolean = 0;
            ps->p += 5;
            return v;
        }
        perr(ps, "bad literal"); return NULL;
    case 'n':
        if (ps->end - ps->p >= 4 && memcmp(ps->p, "null", 4) == 0) {
            json_value *v = new_value(JSON_NULL);
            if (!v) { perr(ps, "oom"); return NULL; }
            ps->p += 4;
            return v;
        }
        perr(ps, "bad literal"); return NULL;
    default:
        return parse_number(ps);
    }
}

json_value *json_parse(const char *text, size_t len, char *err, size_t errcap) {
    parser ps;
    json_value *v;

    if (err && errcap) err[0] = '\0';
    if (!text) {
        if (err && errcap) snprintf(err, errcap, "null input");
        return NULL;
    }

    ps.p = text;
    ps.end = text + len;
    ps.start = text;
    ps.err = err;
    ps.errcap = errcap;
    ps.failed = 0;

    v = parse_value(&ps, 0);
    if (!v) return NULL;

    skip_ws(&ps);
    if (ps.p != ps.end) {
        json_free(v);
        if (err && errcap) {
            snprintf(err, errcap, "trailing data at offset %lld",
                        (long long)(ps.p - ps.start));
        }
        return NULL;
    }
    return v;
}

void json_free(json_value *v) {
    size_t i;
    if (!v) return;
    switch (v->type) {
    case JSON_STR:
        free(v->u.str.ptr);
        break;
    case JSON_ARR:
        for (i = 0; i < v->u.arr.count; i++) json_free(v->u.arr.items[i]);
        free(v->u.arr.items);
        break;
    case JSON_OBJ:
        for (i = 0; i < v->u.obj.count; i++) {
            free(v->u.obj.keys[i]);
            json_free(v->u.obj.vals[i]);
        }
        free(v->u.obj.keys);
        free(v->u.obj.keylen);
        free(v->u.obj.vals);
        break;
    default:
        break;
    }
    free(v);
}

const json_value *json_obj_get(const json_value *obj, const char *key) {
    size_t i, klen;
    if (!obj || obj->type != JSON_OBJ || !key) return NULL;
    klen = strlen(key);
    for (i = 0; i < obj->u.obj.count; i++) {
        if (obj->u.obj.keylen[i] == klen &&
            memcmp(obj->u.obj.keys[i], key, klen) == 0) {
            return obj->u.obj.vals[i];
        }
    }
    return NULL;
}

const char *json_get_str(const json_value *obj, const char *key, const char *def) {
    const json_value *v = json_obj_get(obj, key);
    if (!v || v->type != JSON_STR) return def;
    return v->u.str.ptr;
}

int json_get_int(const json_value *obj, const char *key, int def) {
    const json_value *v = json_obj_get(obj, key);
    if (!v) return def;
    if (v->type == JSON_NUM) return (int)v->u.num;
    if (v->type == JSON_BOOL) return v->u.boolean;
    return def;
}

int json_get_bool(const json_value *obj, const char *key, int def) {
    const json_value *v = json_obj_get(obj, key);
    if (!v) return def;
    if (v->type == JSON_BOOL) return v->u.boolean;
    if (v->type == JSON_NUM) return v->u.num != 0;
    return def;
}

const json_value *json_get_obj(const json_value *obj, const char *key) {
    const json_value *v = json_obj_get(obj, key);
    return (v && v->type == JSON_OBJ) ? v : NULL;
}

const json_value *json_get_arr(const json_value *obj, const char *key) {
    const json_value *v = json_obj_get(obj, key);
    return (v && v->type == JSON_ARR) ? v : NULL;
}

/* ============================ 生成器 ============================ */

void jw_init(json_writer *w, size_t initial_cap) {
    if (!w) return;
    w->buf = (char *)xmalloc(initial_cap ? initial_cap : 256);
    w->len = 0;
    w->cap = initial_cap ? initial_cap : 256;
    w->oom = (w->buf == NULL);
    if (w->buf) w->buf[0] = '\0';
}

void jw_free(json_writer *w) {
    if (!w) return;
    free(w->buf);
    w->buf = NULL;
    w->len = w->cap = 0;
}

static void jw_ensure(json_writer *w, size_t extra) {
    size_t need;
    char *nb;
    if (!w || w->oom) return;
    need = w->len + extra + 1;
    if (need <= w->cap) return;
    while (w->cap < need) w->cap *= 2;
    nb = (char *)realloc(w->buf, w->cap);
    if (!nb) { w->oom = 1; return; }
    w->buf = nb;
}

void jw_raw(json_writer *w, const char *s, size_t n) {
    if (!w || w->oom || !s) return;
    jw_ensure(w, n);
    if (w->oom) return;
    memcpy(w->buf + w->len, s, n);
    w->len += n;
    w->buf[w->len] = '\0';
}

void jw_cstr(json_writer *w, const char *s) {
    if (!s) { jw_raw(w, "", 0); return; }
    jw_raw(w, s, strlen(s));
}

void jw_strn(json_writer *w, const char *s, size_t n) {
    size_t i;
    char esc[8];
    if (!w) return;
    if (!s) { jw_raw(w, "null", 4); return; }

    jw_raw(w, "\"", 1);
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
        case '"':  jw_raw(w, "\\\"", 2); break;
        case '\\': jw_raw(w, "\\\\", 2); break;
        case '\n': jw_raw(w, "\\n", 2);  break;
        case '\r': jw_raw(w, "\\r", 2);  break;
        case '\t': jw_raw(w, "\\t", 2);  break;
        case '\b': jw_raw(w, "\\b", 2);  break;
        case '\f': jw_raw(w, "\\f", 2);  break;
        default:
            if (c < 0x20) {
                snprintf(esc, sizeof(esc), "\\u%04x", c);
                jw_raw(w, esc, 6);
            } else {
                jw_raw(w, (const char *)&s[i], 1);
            }
        }
    }
    jw_raw(w, "\"", 1);
}

void jw_str(json_writer *w, const char *s) {
    if (!s) { jw_null(w); return; }
    jw_strn(w, s, strlen(s));
}

void jw_int(json_writer *w, long long v) {
    char tmp[32];
    int n = snprintf(tmp, sizeof(tmp), "%lld", v);
    if (n > 0) jw_raw(w, tmp, (size_t)n);
}

void jw_bool(json_writer *w, int v) {
    if (v) jw_raw(w, "true", 4);
    else   jw_raw(w, "false", 5);
}

void jw_null(json_writer *w) {
    jw_raw(w, "null", 4);
}

void jw_kv_str(json_writer *w, const char *key, const char *val) {
    jw_str(w, key);
    jw_raw(w, ":", 1);
    jw_str(w, val);
}

void jw_kv_int(json_writer *w, const char *key, long long val) {
    jw_str(w, key);
    jw_raw(w, ":", 1);
    jw_int(w, val);
}

/* ============================ 代码页转换 ============================ */

/*
 * Windows 上做 GBK <-> UTF-8 转换 (PowerShell 输出常是 GBK)。
 * Linux 原生 UTF-8, 两个函数退化为"原样拷贝"。
 */
#ifdef _WIN32

static char *codepage_convert(UINT from_cp, UINT to_cp,
                              const char *src, size_t srclen, size_t *outlen) {
    int wlen, olen;
    WCHAR *wb;
    char *ob;

    if (!src) { if (outlen) *outlen = 0; return NULL; }
    if (srclen == 0) {
        char *e = (char *)malloc(1);
        if (e) e[0] = '\0';
        if (outlen) *outlen = 0;
        return e;
    }

    wlen = MultiByteToWideChar(from_cp, 0, src, (int)srclen, NULL, 0);
    if (wlen <= 0) {
        char *p = (char *)malloc(srclen + 1);
        if (!p) { if (outlen) *outlen = 0; return NULL; }
        memcpy(p, src, srclen);
        p[srclen] = '\0';
        if (outlen) *outlen = srclen;
        return p;
    }
    wb = (WCHAR *)malloc((size_t)wlen * sizeof(WCHAR));
    if (!wb) { if (outlen) *outlen = 0; return NULL; }
    if (MultiByteToWideChar(from_cp, 0, src, (int)srclen, wb, wlen) <= 0) {
        free(wb);
        {
            char *p = (char *)malloc(srclen + 1);
            if (!p) { if (outlen) *outlen = 0; return NULL; }
            memcpy(p, src, srclen);
            p[srclen] = '\0';
            if (outlen) *outlen = srclen;
            return p;
        }
    }

    olen = WideCharToMultiByte(to_cp, 0, wb, wlen, NULL, 0, NULL, NULL);
    if (olen <= 0) {
        free(wb);
        {
            char *p = (char *)malloc(srclen + 1);
            if (!p) { if (outlen) *outlen = 0; return NULL; }
            memcpy(p, src, srclen);
            p[srclen] = '\0';
            if (outlen) *outlen = srclen;
            return p;
        }
    }
    ob = (char *)malloc((size_t)olen + 1);
    if (!ob) { free(wb); if (outlen) *outlen = 0; return NULL; }
    WideCharToMultiByte(to_cp, 0, wb, wlen, ob, olen, NULL, NULL);
    ob[olen] = '\0';
    free(wb);

    if (outlen) *outlen = (size_t)olen;
    return ob;
}

char *gbk_to_utf8(const char *src, size_t srclen, size_t *outlen) {
    return codepage_convert(936, CP_UTF8, src, srclen, outlen);
}

char *utf8_to_gbk(const char *src, size_t srclen, size_t *outlen) {
    return codepage_convert(CP_UTF8, 936, src, srclen, outlen);
}

#else /* 非 Windows: 原样拷贝 */

char *gbk_to_utf8(const char *src, size_t srclen, size_t *outlen) {
    char *p;
    if (!src) { if (outlen) *outlen = 0; return NULL; }
    p = (char *)malloc(srclen + 1);
    if (!p) { if (outlen) *outlen = 0; return NULL; }
    if (srclen) memcpy(p, src, srclen);
    p[srclen] = '\0';
    if (outlen) *outlen = srclen;
    return p;
}

char *utf8_to_gbk(const char *src, size_t srclen, size_t *outlen) {
    return gbk_to_utf8(src, srclen, outlen);
}

#endif

/* ============================ UTF-8 校验 ============================ */

int json_is_valid_utf8(const char *s, size_t n) {
    size_t i = 0;
    if (!s) return 1;
    while (i < n) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x80) { i++; continue; }
        if ((c & 0xE0) == 0xC0) {
            if (i + 1 >= n || ((unsigned char)s[i + 1] & 0xC0) != 0x80) return 0;
            i += 2;
        } else if ((c & 0xF0) == 0xE0) {
            if (i + 2 >= n ||
                ((unsigned char)s[i + 1] & 0xC0) != 0x80 ||
                ((unsigned char)s[i + 2] & 0xC0) != 0x80) return 0;
            i += 3;
        } else if ((c & 0xF8) == 0xF0) {
            if (i + 3 >= n ||
                ((unsigned char)s[i + 1] & 0xC0) != 0x80 ||
                ((unsigned char)s[i + 2] & 0xC0) != 0x80 ||
                ((unsigned char)s[i + 3] & 0xC0) != 0x80) return 0;
            i += 4;
        } else {
            return 0;
        }
    }
    return 1;
}
