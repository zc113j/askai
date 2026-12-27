/*
 * Copyright (C) 2026  zc113j  (GPL-3.0, see LICENSE)
 * ws.h - WebSocket 帧编解码 (RFC 6455 子集, 纯 C99)
 *
 * 只实现 askai 需要的部分:
 *   - 服务端握手 (计算 Sec-WebSocket-Accept, SHA-1 + Base64)
 *   - 服务端收帧: 客户端必须掩码, 这里会解掩码
 *   - 服务端发帧: 不掩码
 *   - 文本帧 / 二进制帧 / 关闭 / ping / pong / 分片续帧
 *   - 支持 64 位长度 (最大 16 MB, 由 ASKAI_WS_MAX_FRAME 限制)
 *
 * 不实现: 扩展协商 (permessage-deflate)、子协议。握手时明确忽略,
 * 这样浏览器不会启用压缩, 帧格式保持简单。
 *
 * 这个模块不碰 socket, 只做字节 <-> 帧。收发由调用方负责。
 */
#ifndef ASKAI_WS_H
#define ASKAI_WS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 单帧上限, 超过视为协议错误并断开 */
#define ASKAI_WS_MAX_FRAME (16u * 1024u * 1024u)

/* 帧操作码 */
enum {
    WS_OP_CONT   = 0x0,  /* 续帧 */
    WS_OP_TEXT   = 0x1,
    WS_OP_BINARY = 0x2,
    WS_OP_CLOSE  = 0x8,
    WS_OP_PING   = 0x9,
    WS_OP_PONG   = 0xA
};

/*
 * 握手: 从 HTTP 请求头里取出 Sec-WebSocket-Key,
 * 生成完整的 101 响应写入 out (含结尾 \r\n\r\n)。
 *
 *   headers : 完整 HTTP 请求头文本 (NUL 结尾)
 *   out     : 输出缓冲区
 *   cap     : 缓冲区容量
 *   out_len : 实际写入长度
 * 返回 0 成功, -1 失败 (缺少关键头 / 缓冲区不足)
 */
int ws_build_handshake(const char *headers, char *out, size_t cap,
                       size_t *out_len);

/* 提取 HTTP 请求头的某个字段值, 写入 out。找到返回 0。 */
int ws_header_get(const char *headers, const char *name,
                  char *out, size_t cap);

/*
 * 编码一帧到 out。
 *   op      : 操作码
 *   payload : 负载
 *   len     : 负载长度
 *   mask    : 非 0 时对负载加掩码 (服务端发帧用 0)
 * 返回写入字节数, 缓冲区不足返回 -1。
 */
long ws_encode_frame(int op, const char *payload, size_t len, int mask,
                     char *out, size_t cap);

/* 计算编码一帧需要的字节数 (含头 + 掩码) */
size_t ws_frame_size(size_t payload_len, int mask);

/*
 * 解析结果
 */
typedef struct {
    int     op;          /* 操作码 */
    int     fin;         /* 是否最后一帧 */
    char   *payload;     /* malloc 分配的负载 (已解掩码, 结尾补 NUL) */
    size_t  len;         /* 负载长度 */
    size_t  consumed;    /* 本次解析消耗的字节数 */
    int     error;       /* 非 0 表示解析失败, 见 ws_error_text */
} ws_frame;

/*
 * 尝试从 buf[0..len) 解析一帧。
 *   - 返回 1: 解析成功, frame 已填充 (需要 ws_frame_free)
 *   - 返回 0: 数据不完整, 需要更多字节
 *   - 返回 -1: 协议错误
 *
 * expect_mask: 服务端必须传 1 (客户端帧必须加掩码);
 *              客户端连 CDP 时传 0 (服务端帧不加掩码)。
 */
int ws_decode_frame_ex(const char *buf, size_t len, ws_frame *frame,
                       int expect_mask);

/* 等价于 expect_mask = 1 (服务端收帧) */
int ws_decode_frame(const char *buf, size_t len, ws_frame *frame);

void ws_frame_free(ws_frame *frame);

/* 编码一条 JSON 文本帧 (便捷封装), 返回写入字节数 */
long ws_encode_text(const char *json, size_t len, char *out, size_t cap);

/* 关闭帧带状态码 */
long ws_encode_close(int code, const char *reason, char *out, size_t cap);

/* 错误码文本 */
const char *ws_error_text(int code);

/* 协议错误码 (关闭帧用) */
enum {
    WS_CLOSE_NORMAL        = 1000,
    WS_CLOSE_GOING_AWAY    = 1001,
    WS_CLOSE_PROTOCOL_ERR  = 1002,
    WS_CLOSE_UNSUPPORTED   = 1003,
    WS_CLOSE_TOO_BIG       = 1009,
    WS_CLOSE_BAD_TOKEN     = 4001,   /* askai 自定义: 鉴权失败 */
    WS_CLOSE_INTERNAL      = 1011
};

#ifdef __cplusplus
}
#endif

#endif /* ASKAI_WS_H */
