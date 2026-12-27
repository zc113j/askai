/*
 * Copyright (C) 2026  zc113j  (GPL-3.0, see LICENSE)
 * net.h - TCP 客户端 + WebSocket 客户端 (用于连 CDP)
 *
 * 之所以单列一个文件: http.c 里的 socket 代码是"服务端"视角
 * (listen/accept), 这里需要"客户端"视角 (connect), 两者的
 * 平台差异和错误处理不一样, 混在一起容易出错。
 */
#ifndef ASKAI_NET_H
#define ASKAI_NET_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct net_sock net_sock;

/* 连接到 host:port, 超时 ms。失败返回 NULL。 */
net_sock *net_connect(const char *host, int port, int timeout_ms);

/* 关闭并释放 */
void net_close(net_sock *s);

/*
 * 发一个完整 HTTP/1.1 GET 请求并读完响应。
 * 返回 malloc 的 body (需 free), *body_len 写入长度。
 * headers_out (可为 NULL) 收原始响应头。
 * 失败返回 NULL。
 */
char *net_http_get(net_sock *s, const char *host, int port, const char *path,
                   char *headers_out, size_t headers_cap, size_t *body_len);

/* 发送全部字节 */
int net_send_all(net_sock *s, const char *data, size_t len);

/* 读一些字节, 返回 >0 字节数, 0 对端关闭, <0 错误 */
long net_recv(net_sock *s, char *buf, size_t cap);

/* 设置读超时 (ms), 0 表示阻塞 */
void net_set_timeout(net_sock *s, int ms);

/* ============================ WebSocket 客户端 ============================ */

typedef struct ws_client ws_client;

/*
 * 对 host:port 做 WebSocket 握手, 路径 path (如 "/devtools/page/ABC")。
 * 内部会建立 TCP 连接。失败返回 NULL 并写 err。
 */
ws_client *wsc_connect(const char *host, int port, const char *path,
                       char *err, size_t errcap);

void wsc_close(ws_client *c);

/* 发一条文本帧, 失败返回 -1 */
int wsc_send_text(ws_client *c, const char *text, size_t len);

/*
 * 收一条完整文本消息 (自动拼接分片, 自动回 pong)。
 * 返回 malloc 的文本 (需 free), len 写入长度。
 * 超时/断开返回 NULL。
 */
char *wsc_recv_text(ws_client *c, size_t *len, int timeout_ms);

/* 设置超时 */
void wsc_set_timeout(ws_client *c, int ms);

/* 最近一次错误描述 */
const char *wsc_error(ws_client *c);

#ifdef __cplusplus
}
#endif

#endif /* ASKAI_NET_H */
