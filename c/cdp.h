/*
 * Copyright (C) 2026  zc113j  (GPL-3.0, see LICENSE)
 * cdp.h - Chrome DevTools Protocol 客户端
 *
 * 职责: 用 CDP 在 DeepSeek 网页里模拟人类操作
 *       (填输入框 -> 挂文件 -> 点发送 -> 轮询等待回复 -> 抠出回复文本)
 *
 * 只覆盖需要的最小命令集:
 *   Runtime.evaluate  — 执行 JS 并取回结果
 *   DOM.setFileInputFiles — 给 <input type=file> 挂真实文件
 *   Page.navigate / Page.enable
 *
 * 有意不做: Style / Network / Performance 等域, 风险面越小越好。
 *
 * 安全提示:
 *   通过 CDP 自动操作网页版同样违反 DeepSeek 用户协议。本模块只做
 *   "模拟人类操作", 不逆向 API、不中转。请自行控制频率。
 */
#ifndef ASKAI_CDP_H
#define ASKAI_CDP_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CDP_DEFAULT_PORT 9222

/*
 * 启动浏览器时直接打开的地址。
 * 不给 URL 的话 Edge 会停在默认主页 (Bing), 用户看到的是一片搜索页,
 * 既不知道该干什么, 后续 CDP 也会连到错误页面上。
 */
#define CDP_START_URL "https://chat.deepseek.com/"

typedef struct cdp_conn cdp_conn;

/* 错误码 */
enum {
    CDP_OK = 0,
    CDP_ERR_CONNECT  = -1,   /* 连不上浏览器 */
    CDP_ERR_HANDSHAKE= -2,
    CDP_ERR_TIMEOUT  = -3,
    CDP_ERR_PROTOCOL = -4,
    CDP_ERR_JS       = -5,   /* JS 抛异常 */
    CDP_ERR_NOTFOUND = -6,   /* 页面元素找不到 */
    CDP_ERR_MEMORY   = -7
};

/* ---------------------- 浏览器发现 / 启动 ---------------------- */

/* 找 Edge / Chrome 可执行文件, 返回 static 缓冲区, 找不到返回 NULL */
const char *cdp_find_browser(void);

/* 端口是否已在监听 */
int cdp_port_open(int port);

/*
 * 端口后面是否是一个"能用"的浏览器。
 * 只检查端口通是不够的: 无头实例、别的程序、残留进程都会占着端口
 * 却没有可见窗口, 表现为"Edge 没弹出来"。
 * 这里要求 /json/list 至少返回一个带 webSocketDebuggerUrl 的 page。
 * 返回 1 可用 / 0 不可用。
 */
int cdp_browser_usable(int port);

/*
 * 确保 [port] 上有可调试的浏览器; 没有就启动一个 (headless = 0)
 *   browser_path: NULL 则自动查找
 * 返回 0 成功。
 * 若端口被非浏览器程序或不可用实例占据, 返回错误并在 err 里说明原因。
 */
int cdp_ensure_browser(int port, const char *browser_path,
                       const char *user_data_dir, char *err, size_t errcap);

/* 查询 /json/list, 返回 JSON 文本 (malloc, 需 free) */
char *cdp_http_json(int port, const char *path, size_t *len);

/*
 * 从 /json/list 里挑一个页面 target 的 webSocketDebuggerUrl。
 *   prefer_url : 优先匹配包含该子串的 target, 可为 NULL
 * 结果写入 out。找不到返回 -1。
 */
int cdp_pick_page_ws(int port, const char *prefer_url,
                     char *out, size_t cap);

/* ---------------------- 连接 / 调用 ---------------------- */

/* 连接某个 target 的 WebSocket URL */
cdp_conn *cdp_connect_ws(const char *ws_url, char *err, size_t errcap);

/* 按端口自动挑页面并连接 */
cdp_conn *cdp_connect_page(int port, const char *prefer_url,
                           char *err, size_t errcap);

void cdp_close(cdp_conn *c);

/* 最近一次错误 */
const char *cdp_error(cdp_conn *c);

/*
 * 发一条 CDP 命令, 等它的响应。
 *   method : "Runtime.evaluate"
 *   params : 参数 JSON (可为 NULL, 表示 {})
 * 返回 malloc 的 result JSON (需 free), 失败返回 NULL。
 * 注意: 返回的是响应里的 result 字段 (不是整个响应)。
 */
char *cdp_call(cdp_conn *c, const char *method, const char *params,
               int timeout_ms);

/* 简化: 执行 JS 表达式, 返回字符串结果 (malloc) */
char *cdp_eval_string(cdp_conn *c, const char *expr, int timeout_ms);

/* 执行 JS 并返回完整 result JSON (含 exceptionDetails) */
char *cdp_eval(cdp_conn *c, const char *expr, int timeout_ms);

/* 给 CSS 选择器对应的 file input 挂文件。files 是分号分隔的绝对路径。 */
int cdp_set_files(cdp_conn *c, const char *selector, const char *files,
                  char *err, size_t errcap);

/* ---------------------- DeepSeek 页面高层操作 ---------------------- */

/* 页面是否已经登录 (有输入框就算登录了) */
int cdp_page_ready(cdp_conn *c);

/*
 * 当前页面是否是登录页。
 * 用于区分"停在登录页等你操作"和"页面根本没加载出来",
 * 两者都给"找不到输入框", 但处理方式完全不同。
 */
int cdp_is_signin_page(cdp_conn *c);

/* 当前页面地址 (malloc, 需 free)。拿不到返回 NULL。 */
char *cdp_current_url(cdp_conn *c);

/* 填输入框。成功返回 0。 */
int cdp_fill_input(cdp_conn *c, const char *text, char *err, size_t errcap);

/* 点发送。 */
int cdp_click_send(cdp_conn *c, char *err, size_t errcap);

/* 点停止生成。 */
int cdp_click_stop(cdp_conn *c);

/* 是否正在生成 */
int cdp_is_generating(cdp_conn *c);

/* 取最后一条回复的纯文本 (malloc)。没有回复返回 NULL。 */
char *cdp_get_last_reply(cdp_conn *c);

/*
 * 页面上现有的助手回复条数 (失败返回 -1)。
 * 发送前记下基线, 轮询时只有条数变多才说明有新回复 ——
 * 光看"最后一条回复有内容"会把上一轮的旧结果当成本轮的。
 */
int cdp_reply_count(cdp_conn *c);

/* 导航到 URL */
int cdp_navigate(cdp_conn *c, const char *url, int timeout_ms);

#ifdef __cplusplus
}
#endif

#endif /* ASKAI_CDP_H */
