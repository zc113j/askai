/*
 * Copyright (C) 2026  zc113j  (GPL-3.0, see LICENSE)
 * http.h - 极简 HTTP/1.1 服务器 (纯 C99, 无第三方依赖)
 *
 * 职责:
 *   - 监听端口, 接受连接, 每个连接一个线程
 *   - GET 静态文件 (web/ 目录), GET /api/* 路由
 *   - POST /api/bg: multipart 上传背景图
 *   - 把 Upgrade: websocket 的请求交给 ws 层处理
 *
 * 不实现: keep-alive 复用 (每个请求一个连接)、chunked、gzip、HTTPS。
 * 只监听 127.0.0.1, 本机使用, 这些都不需要。
 */
#ifndef ASKAI_HTTP_H
#define ASKAI_HTTP_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 请求体上限 (背景图 48MB + multipart 开销) */
#define ASKAI_HTTP_MAX_BODY (52u * 1024u * 1024u)
/* 请求头上限 */
#define ASKAI_HTTP_MAX_HEAD (16u * 1024u)

/*
 * 已解析的请求。
 * 指针都指向 conn 内部缓冲区, 生命周期与本次请求一致。
 */
typedef struct {
    char  *method;      /* "GET" / "POST" */
    char  *path;        /* 已 URL 解码的路径, 如 "/api/bg" */
    char  *query;       /* ? 之后的部分, 无则空串 */
    char *headers;      /* 完整原始头文本 */
    char  *body;        /* 请求体 (仅 POST, 否则 NULL) */
    size_t body_len;
} http_request;

typedef struct http_conn http_conn;

/*
 * WebSocket 升级回调。
 * 返回 0 表示已接管连接 (回调内部负责收发送和关闭);
 * 非 0 表示没有接管, 由 http 层正常响应。
 */
typedef int (*http_ws_handler)(http_conn *conn, const http_request *req);

/* 普通请求回调: 负责写完整响应 */
typedef void (*http_handler)(http_conn *conn, const http_request *req);

typedef struct {
    const char      *bind_addr;   /* "127.0.0.1" */
    int              port;
    const char      *web_root;    /* 静态文件根目录 */
    http_handler     on_request;  /* 处理非 WS 请求 */
    http_ws_handler  on_ws;       /* 处理 WS 升级, 可为 NULL */
} http_config;

typedef struct http_server http_server;

/* 创建并监听。失败返回 NULL 并写 err。 */
http_server *http_start(const http_config *cfg, char *err, size_t errcap);

/*
 * accept 循环。阻塞直到 http_stop。调用方在自己的线程里跑。
 * (http_start 只监听, 不接管当前线程)
 */
void http_serve_forever(http_server *srv);

/* 停止并释放 (会让 accept 循环退出) */
void http_stop(http_server *srv);

/* 服务实际监听的端口 (port 传 0 时由系统分配) */
int http_port(const http_server *srv);

/* ---------------------- 供 handler 使用的响应 API ---------------------- */

/* 发一个简单文本响应 */
void http_send_text(http_conn *c, int status, const char *ctype,
                    const char *body, size_t len);

/* 发 JSON (自动补 charset) */
void http_send_json(http_conn *c, int status, const char *json, size_t len);

/* 发文件; 路径由调用方保证安全。成功返回 0。 */
int http_send_file(http_conn *c, const char *path, const char *ctype);

/* 发响应头 (不含 body), 供需要自定义 body 的场合 */
void http_send_head(http_conn *c, int status, const char *ctype,
                    size_t content_length, const char *extra_headers);

/* 直接写裸字节 (已含完整响应) */
int http_write_raw(http_conn *conn, const char *data, size_t len);

/* 读原始字节 (WS 层用) */
long http_read_raw(http_conn *conn, char *buf, size_t cap);

/* 定义状态码文本 */
const char *http_status_text(int code);

/* 根据扩展名猜 MIME, 认不出返回 application/octet-stream */
const char *http_mime_by_path(const char *path);

/* 按文件头判断图片 MIME, 认不出返回空串 */
const char *http_sniff_image(const unsigned char *head, size_t len);

/*
 * 从 multipart/form-data 里取第一个带 filename 的部分。
 * 返回 malloc 的图片数据 (需 free), 文件名写入 name_out。
 * 成功返回数据长度 (>0), 失败返回 -1。
 */
long http_parse_multipart(const char *body, size_t body_len,
                          const char *content_type,
                          char **data_out, char *name_out, size_t name_cap);

/* URL 解码 in -> out, 返回解码后长度 */
size_t http_url_decode(const char *in, char *out, size_t cap);

/* 从 query 里取参数值, 找到返回 0 */
int http_query_get(const char *query, const char *key,
                   char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* ASKAI_HTTP_H */
