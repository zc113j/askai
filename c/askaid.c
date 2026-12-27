/*
 * Copyright (C) 2026  zc113j  (GPL-3.0, see LICENSE)
 * askaid.c - askai 主程序 (纯 C, 无 Python 依赖)
 *
 * 职责:
 *   - HTTP 服务器: 静态前端 (web/) + API 路由
 *   - WebSocket 服务端: 浏览器通过它调用后端 (JSON-RPC)
 *   - 对话循环: 通过 CDP 驱动 DeepSeek 网页
 *   - 工具执行: PowerShell / 上传 / 截图 / 放大
 *
 * 线程模型:
 *   main        accept 循环 (http_serve_forever)
 *   conn 线程   每个 HTTP/WS 连接一个 (http.c 内部管理)
 *   worker      对话循环 (一次只跑一个, 由 SESSION.busy 保证)
 *
 * 安全设计:
 *   - 只监听 127.0.0.1
 *   - 启动生成一次性 token, 前端从注入的 __ASKAI_BOOT__ 拿到
 *   - WS 握手校验 token, 不对就关 4001
 *   - POST /api/bg 要求 X-Askai-Token 头
 */
#include "cdp.h"
#include "dirdiff.h"
#include "http.h"
#include "json.h"
#include "net.h"
#include "platform.h"
#include "proc.h"
#include "session.h"
#include "tools.h"
#include "ws.h"

/* 构建期生成的嵌入前端资源 (工具: tools/embed_web.py 或 .ps1)。
 * 有它就不需要 web/ 目录, 单 exe 即可运行。
 * 文件名写死, 不要用 -D 传 —— 生成的头里有 #ifndef ASKAI_EMBED_WEB_H 守卫,
 * 若外面再用 -D 定义同名宏, 守卫会判定"已包含"而把整个文件体跳过。 */
#if defined(ASKAI_WEB_EMBEDDED)
#  include "askai_embed_web.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <time.h>

#ifdef ASKAI_OS_WINDOWS
#  include <windows.h>
#  include <io.h>
#  include <fcntl.h>
#else
#  include <pthread.h>
#  include <unistd.h>
#endif

#ifndef ASKAI_VERSION_STR
#  define ASKAI_VERSION_STR "0.0.0"
#endif

#define APP_TITLE   "askai"
#define DEFAULT_PORT 8765
#define WS_PORT_OFFSET 1          /* WS 用 8766 = HTTP + 1 */
#define CDP_PORT    CDP_DEFAULT_PORT
#define DEEPSEEK_URL "https://chat.deepseek.com/"

/* ============================ 全局 ============================ */

static char g_token[64];
static char g_web_root[1024];
static char g_exe_dir[1024];
static int  g_http_port = DEFAULT_PORT;
static int  g_ws_port = DEFAULT_PORT + WS_PORT_OFFSET;

/* 已连接的浏览器 WS。单用户场景, 上限很小。 */
#define MAX_CLIENTS 8
typedef struct {
    http_conn *conn;
    int        active;
} client_slot;

static client_slot g_clients[MAX_CLIENTS];

/* 广播用的锁 */
#ifdef ASKAI_OS_WINDOWS
static CRITICAL_SECTION g_lock;
static int g_lock_ready = 0;
#  define LOCK()   do { if (g_lock_ready) EnterCriticalSection(&g_lock); } while (0)
#  define UNLOCK() do { if (g_lock_ready) LeaveCriticalSection(&g_lock); } while (0)
#else
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
#  define LOCK()   pthread_mutex_lock(&g_lock)
#  define UNLOCK() pthread_mutex_unlock(&g_lock)
#endif

/* ============================ 日志 / 广播 ============================ */

static void log_line(const char *fmt, ...) {
    char buf[4096];
    va_list ap;
    time_t now;
    struct tm *tmv;
    char ts[32];

    time(&now);
    tmv = localtime(&now);
    strftime(ts, sizeof(ts), "%H:%M:%S", tmv);

    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    printf("[%s] %s\n", ts, buf);
    fflush(stdout);
}

/* 向所有已连接浏览器广播一条 JSON 文本 */
static void broadcast(const char *json) {
    int i;
    size_t len = strlen(json);
    char *frame;
    long fn;

    if (!json || !len) return;

    frame = (char *)malloc(ws_frame_size(len, 0));
    if (!frame) return;
    fn = ws_encode_text(json, len, frame, ws_frame_size(len, 0));
    if (fn <= 0) { free(frame); return; }

    LOCK();
    for (i = 0; i < MAX_CLIENTS; i++) {
        if (g_clients[i].active && g_clients[i].conn) {
            http_write_raw(g_clients[i].conn, frame, (size_t)fn);
        }
    }
    UNLOCK();

    free(frame);
}

/* 广播一条日志事件 */
static void emit_log(const char *fmt, ...) {
    char text[4096];
    char ts[32];
    time_t now;
    struct tm *tmv;
    json_writer w;
    char *js;
    va_list ap;

    time(&now);
    tmv = localtime(&now);
    strftime(ts, sizeof(ts), "%H:%M:%S", tmv);

    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);

    printf("[%s] %s\n", ts, text);
    fflush(stdout);

    jw_init(&w, strlen(text) * 2 + 128);
    jw_raw_lit(&w, "{\"type\":\"log\",\"text\":");
    {
        char line[4200];
        snprintf(line, sizeof(line), "[%s] %s", ts, text);
        jw_str(&w, line);
    }
    jw_raw_lit(&w, "}");

    js = w.buf;
    if (js && !w.oom) broadcast(js);
    jw_free(&w);
}

static void emit_status(const char *text) {
    json_writer w;
    char *js;

    jw_init(&w, strlen(text) * 2 + 128);
    jw_raw_lit(&w, "{\"type\":\"status\",\"text\":");
    jw_str(&w, text);
    jw_raw_lit(&w, "}");

    js = w.buf;
    if (js && !w.oom) broadcast(js);
    jw_free(&w);
}

static void emit_state(void) {
    char *js = session_state_event_json();
    if (js) {
        broadcast(js);
        free(js);
    }
}

/* ============================ 工具函数 ============================ */

static void gen_token(char *out, size_t cap) {
    static const char hex[] = "0123456789abcdef";
    size_t i;
    unsigned int seed;

    seed = (unsigned int)(time(NULL) ^ (unsigned long long)(size_t)out);
#ifdef ASKAI_OS_WINDOWS
    seed ^= (unsigned int)GetCurrentProcessId();
    seed ^= (unsigned int)GetTickCount();
#else
    seed ^= (unsigned int)getpid();
#endif

    for (i = 0; i < 32 && i + 1 < cap; i++) {
        seed = seed * 1103515245u + 12345u;
        out[i] = hex[(seed >> 16) & 0x0F];
    }
    out[i < cap ? i : cap - 1] = '\0';
}

static int file_ok(const char *path) {
    FILE *f;
    if (!path || !path[0]) return 0;
    f = fopen(path, "rb");
    if (!f) return 0;
    fclose(f);
    return 1;
}

/* ============================ RPC 分发 ============================ */

static void send_rpc_ok(http_conn *c, int id, const char *data_json) {
    json_writer w;
    char *js;

    jw_init(&w, 256);
    jw_raw_lit(&w, "{\"type\":\"rpc_result\",\"id\":");
    jw_int(&w, id);
    jw_raw_lit(&w, ",\"ok\":true,\"data\":");
    if (data_json && data_json[0]) {
        jw_raw(&w, data_json, strlen(data_json));
    } else {
        jw_raw_lit(&w, "null");
    }
    jw_raw_lit(&w, "}");

    js = w.buf;
    if (js && !w.oom) {
        char *frame = (char *)malloc(ws_frame_size(w.len, 0));
        if (frame) {
            long fn = ws_encode_text(js, w.len, frame, ws_frame_size(w.len, 0));
            if (fn > 0) http_write_raw(c, frame, (size_t)fn);
            free(frame);
        }
    }
    jw_free(&w);
}

static void send_rpc_err(http_conn *c, int id, const char *msg) {
    json_writer w;
    char *js;

    jw_init(&w, 256);
    jw_raw_lit(&w, "{\"type\":\"rpc_result\",\"id\":");
    jw_int(&w, id);
    jw_raw_lit(&w, ",\"ok\":false,\"error\":");
    jw_str(&w, msg ? msg : "未知错误");
    jw_raw_lit(&w, "}");

    js = w.buf;
    if (js && !w.oom) {
        char *frame = (char *)malloc(ws_frame_size(w.len, 0));
        if (frame) {
            long fn = ws_encode_text(js, w.len, frame, ws_frame_size(w.len, 0));
            if (fn > 0) http_write_raw(c, frame, (size_t)fn);
            free(frame);
        }
    }
    jw_free(&w);
}

/* 对话循环 (跑在独立线程) */
static void conversation_thread(void *arg);

/* C 内核直通: 走 dirdiff 等已有实现 */
static const char *core_call(const char *cmd, const char *args_json);

/* 前向声明 */
static void do_send(http_conn *c, int id, const json_value *params);

/* ---------- 各 RPC 实现 ---------- */

static void rpc_state(http_conn *c, int id) {
    char *js = session_state_event_json();
    if (js) {
        /* 从 {"type":"state","state":X} 里取出 X */
        json_value *v = json_parse(js, strlen(js), NULL, 0);
        if (v) {
            const json_value *st = json_obj_get(v, "state");
            if (st) {
                /* 直接重发原始文本的 state 部分不方便, 简单做法:
                   让前端用事件里的 state; RPC 答复就回一个标志 */
            }
            json_free(v);
        }
        free(js);
    }
    send_rpc_ok(c, id, NULL);
    emit_state();
}

static void rpc_set_config(http_conn *c, int id, const json_value *p) {
    session_t *s = session_get();
    const json_value *v;

    if (!p) { send_rpc_err(c, id, "缺少参数"); return; }

    v = json_obj_get(p, "work_dir");
    if (v && v->type == JSON_STR) {
        snprintf(s->work_dir, sizeof(s->work_dir), "%s", v->u.str.ptr);
    }

    v = json_obj_get(p, "model");
    if (v && v->type == JSON_STR) {
        snprintf(s->model, sizeof(s->model), "%s", v->u.str.ptr);
        {
            char before[32];
            snprintf(before, sizeof(before), "%s", s->model);
            session_normalize_model();
            if (strcmp(before, s->model) != 0) {
                emit_log("未知模型 %s, 回落到 %s", before, s->model);
            }
        }
    }

    v = json_obj_get(p, "auto_execute");
    if (v) s->auto_execute = json_get_bool(p, "auto_execute", 0);

    v = json_obj_get(p, "enable_delay");
    if (v) s->enable_delay = json_get_bool(p, "enable_delay", 1);

    v = json_obj_get(p, "delay_min");
    if (v) s->delay_min = json_get_int(p, "delay_min", 3);

    v = json_obj_get(p, "delay_max");
    if (v) s->delay_max = json_get_int(p, "delay_max", 8);

    v = json_obj_get(p, "show_window");
    if (v) s->show_window = json_get_int(p, "show_window", 0);

    v = json_obj_get(p, "max_rounds");
    if (v) s->max_rounds = json_get_int(p, "max_rounds", 12);

    /* 边界修正 */
    if (s->delay_min < 0) s->delay_min = 0;
    if (s->delay_max < s->delay_min) s->delay_max = s->delay_min;
    if (s->max_rounds < 1) s->max_rounds = 1;

    session_save_config();
    emit_state();
    send_rpc_ok(c, id, NULL);
}

static void rpc_set_background(http_conn *c, int id, const json_value *p) {
    session_t *s = session_get();
    const char *kind = json_get_str(p, "kind", "");
    char err[512];

    if (strcmp(kind, SESSION_BG_GRADIENT) == 0) {
        session_clear_bg_image();
        emit_log("背景: 内置渐变");
        emit_state();
        send_rpc_ok(c, id, NULL);
        return;
    }

    if (strcmp(kind, SESSION_BG_IMAGE) == 0) {
        const char *path = json_get_str(p, "path", "");
        const char *name = json_get_str(p, "name", "");

        if (!path[0]) {
            /* 没有新路径: 只是把模式切回 image (图片已存在) */
            if (session_bg_has_image()) {
                snprintf(s->bg_kind, sizeof(s->bg_kind), "%s",
                         SESSION_BG_IMAGE);
                session_save_config();
                emit_state();
                send_rpc_ok(c, id, NULL);
                return;
            }
            send_rpc_err(c, id, "还没有自定义图片, 请先选择");
            return;
        }

        if (session_set_bg_image(path, name, err, sizeof(err)) != 0) {
            emit_log("设置背景失败: %s", err);
            send_rpc_err(c, id, err);
            return;
        }
        emit_log("背景: 自定义图片 %s", s->bg_name);
        emit_state();
        send_rpc_ok(c, id, NULL);
        return;
    }

    send_rpc_err(c, id, "未知背景类型");
}

static void rpc_pick_background(http_conn *c, int id) {
    /* 原生对话框交给 PowerShell */
    ea_proc_result r;
    const char *script =
        "Add-Type -AssemblyName System.Windows.Forms\r\n"
        "$dlg = New-Object System.Windows.Forms.OpenFileDialog\r\n"
        "$dlg.Multiselect = $false\r\n"
        "$dlg.Title = '选择背景图片'\r\n"
        "$dlg.Filter = '图片文件|*.png;*.jpg;*.jpeg;*.gif;*.webp;*.bmp|所有文件|*.*'\r\n"
        "if ($dlg.ShowDialog() -eq [System.Windows.Forms.DialogResult]::OK) {\r\n"
        "  Write-Output $dlg.FileName\r\n"
        "}\r\n";
    char picked[1024];
    char err[512];

    picked[0] = '\0';
    memset(&r, 0, sizeof(r));
    if (proc_run_script(script, NULL, 180000, 5, NULL, &r) == 0) {
        if (r.stdout_text && r.stdout_len) {
            const char *p = r.stdout_text;
            const char *nl = strrchr(p, '\n');
            const char *use = nl ? nl + 1 : p;
            char *t;
            snprintf(picked, sizeof(picked), "%s", use);
            t = picked + strlen(picked);
            while (t > picked && (t[-1] == '\r' || t[-1] == '\n' ||
                                  t[-1] == ' ')) t--;
            *t = '\0';
        }
    }
    ea_proc_result_free(&r);

    if (!picked[0] || !file_ok(picked)) {
        send_rpc_ok(c, id, "{\"picked\":false}");
        return;
    }

    if (session_set_bg_image(picked, picked, err, sizeof(err)) != 0) {
        emit_log("设置背景失败: %s", err);
        send_rpc_err(c, id, err);
        return;
    }
    emit_log("背景: 自定义图片 %s", session_get()->bg_name);
    emit_state();
    send_rpc_ok(c, id, "{\"picked\":true}");
}

static void rpc_browse(http_conn *c, int id, const json_value *p) {
    char dir[1400];
    char cur[1400];
    char parent[1400];
    ea_dir_entry *list;
    int n = 0;
    int i;
    int has_parent;
    json_writer w;

    snprintf(dir, sizeof(dir), "%s", json_get_str(p, "path", ""));

    /*
     * 空路径 = 从工作目录开始; 工作目录也没设就从盘符根开始。
     */
    if (!dir[0]) {
        session_t *s = session_get();
        if (s->work_dir[0]) {
            snprintf(dir, sizeof(dir), "%s", s->work_dir);
        } else {
#ifdef ASKAI_OS_WINDOWS
            const char *drive = getenv("SystemDrive");
            snprintf(dir, sizeof(dir), "%s", (drive && drive[0]) ? drive : "C:");
            ea_path_join(dir, sizeof(dir), dir, "\\");
#else
            snprintf(dir, sizeof(dir), "%s", "/");
#endif
        }
    }

    /* 规范化: 去掉尾部多余的 "\" */
    {
        size_t dl = strlen(dir);
        while (dl > 3 && (dir[dl - 1] == '\\' || dir[dl - 1] == '/')) {
            dir[--dl] = '\0';
        }
    }
    snprintf(cur, sizeof(cur), "%s", dir);

    list = ea_list_dir(cur, &n);
    if (!list && n == 0) {
        /* 目录读不了 */
        char msg[1600];
        snprintf(msg, sizeof(msg), "无法读取: %s", cur);
        send_rpc_err(c, id, msg);
        return;
    }

    has_parent = ea_path_parent(cur, parent, sizeof(parent));

    jw_init(&w, 4096 + (size_t)n * 256);
    jw_raw_lit(&w, "{\"path\":");
    jw_str(&w, cur);
    jw_raw_lit(&w, ",\"parent\":");
    if (has_parent) jw_str(&w, parent);
    else jw_raw_lit(&w, "null");
    jw_raw_lit(&w, ",\"dirs\":");
    jw_raw(&w, "[", 1);
    {
        int first = 1;
        for (i = 0; i < n; i++) {
            if (!list[i].is_dir) continue;
            if (!first) jw_raw(&w, ",", 1);
            first = 0;
            jw_raw_lit(&w, "{\"name\":");
            jw_str(&w, list[i].name);
            jw_raw_lit(&w, ",\"path\":");
            jw_str(&w, list[i].path);
            jw_raw(&w, "}", 1);
        }
    }
    jw_raw(&w, "]", 1);
    jw_raw_lit(&w, ",\"files\":");
    jw_raw(&w, "[", 1);
    {
        int first = 1;
        for (i = 0; i < n; i++) {
            if (list[i].is_dir) continue;
            if (!first) jw_raw(&w, ",", 1);
            first = 0;
            jw_raw_lit(&w, "{\"name\":");
            jw_str(&w, list[i].name);
            jw_raw_lit(&w, ",\"path\":");
            jw_str(&w, list[i].path);
            jw_raw_lit(&w, ",\"size\":");
            jw_int(&w, (long long)list[i].size);
            jw_raw(&w, "}", 1);
        }
    }
    jw_raw(&w, "]", 1);
    jw_raw(&w, "}", 1);

    if (w.oom) {
        jw_free(&w);
        ea_dir_list_free(list, n);
        send_rpc_err(c, id, "内存不足");
        return;
    }

    send_rpc_ok(c, id, w.buf);
    jw_free(&w);
    ea_dir_list_free(list, n);
}

static void rpc_add_files(http_conn *c, int id, const json_value *p) {
    const json_value *arr = json_obj_get(p, "files");
    int added = 0;
    size_t i;

    if (arr && arr->type == JSON_ARR) {
        for (i = 0; i < arr->u.arr.count; i++) {
            const json_value *it = arr->u.arr.items[i];
            if (it && it->type == JSON_STR) {
                added += session_add_upload_file(it->u.str.ptr);
            }
        }
    }
    emit_state();

    {
        char buf[128];
        snprintf(buf, sizeof(buf), "{\"added\":%d}", added);
        send_rpc_ok(c, id, buf);
    }
}

static void rpc_send(http_conn *c, int id, const json_value *p) {
    session_t *s = session_get();
    const char *text = json_get_str(p, "text", "");

    if (s->busy) {
        send_rpc_err(c, id, "正在处理中, 请等待或先急停");
        return;
    }
    if (!text[0]) {
        send_rpc_err(c, id, "内容为空");
        return;
    }
    if (!s->work_dir[0]) {
        send_rpc_err(c, id, "请先设置工作目录");
        return;
    }

    do_send(c, id, p);
}

static void rpc_stop(http_conn *c, int id) {
    session_t *s = session_get();
    s->stop_requested = 1;
    emit_status("急停中...");
    emit_log("请求急停");
    proc_kill_by_name("powershell");
    send_rpc_ok(c, id, NULL);
}

static void rpc_stop_thinking(http_conn *c, int id) {
    session_t *s = session_get();
    cdp_conn *cdp;
    char err[512];
    int was_busy = s->busy;
    int aborted = 0;

    s->stop_requested = 1;

    cdp = cdp_connect_page(CDP_PORT, "chat.deepseek.com", err, sizeof(err));
    if (cdp) {
        aborted = cdp_click_stop(cdp);
        cdp_close(cdp);
    }

    emit_log(aborted ? "已停止网页生成" : "已停止 askai 等待");
    emit_state();

    {
        char buf[128];
        snprintf(buf, sizeof(buf),
                 "{\"aborted\":%s,\"was_busy\":%s}",
                 aborted ? "true" : "false",
                 was_busy ? "true" : "false");
        send_rpc_ok(c, id, buf);
    }
}

static void rpc_export_chat(http_conn *c, int id) {
    (void)c; (void)id;
}

static void rpc_screenshot(http_conn *c, int id) {
    tool_result r;
    char path[1024];

    tool_exec_getjpg(session_get()->work_dir, 85, &r);
    if (!r.ok) {
        send_rpc_err(c, id, r.message ? r.message : "截图失败");
        tool_result_free(&r);
        return;
    }

    snprintf(path, sizeof(path), "%s",
             r.nfiles ? r.files[0] : "");

    {
        json_writer w;
        char *js;
        char url[2048];
        char *enc;
        char *p;

        /* 简单 URL 编码: 把反斜杠和空格转掉 */
        snprintf(url, sizeof(url), "%s", path);
        enc = url;
        for (p = url; *p; p++) {
            if (*p == '\\') *p = '/';
        }
        (void)enc;

        jw_init(&w, 512);
        jw_raw_lit(&w, "{\"path\":");
        jw_str(&w, path);
        jw_raw_lit(&w, ",\"url\":");
        jw_str(&w, url);
        jw_raw_lit(&w, "}");
        js = w.buf;
        if (js && !w.oom) send_rpc_ok(c, id, js);
        else send_rpc_err(c, id, "编码失败");
        jw_free(&w);
    }

    tool_result_free(&r);
}

/* ============================ C 内核直通 ============================ */

#define ASKAI_RESULT_CAP_LOCAL (4u * 1024u * 1024u)

static char g_core_buf[ASKAI_RESULT_CAP_LOCAL];

static const char *core_call(const char *cmd, const char *args_json) {
    if (!cmd) return NULL;

    if (strcmp(cmd, "dir_diff") == 0) {
        char old_dir[1024];
        char new_dir[1024];
        json_value *v;
        char *out = NULL;
        char err[512];

        old_dir[0] = '\0';
        new_dir[0] = '\0';

        v = json_parse(args_json ? args_json : "",
                       args_json ? strlen(args_json) : 0, NULL, 0);
        if (v) {
            snprintf(old_dir, sizeof(old_dir), "%s",
                     json_get_str(v, "old_dir", ""));
            snprintf(new_dir, sizeof(new_dir), "%s",
                     json_get_str(v, "new_dir", ""));
            json_free(v);
        }
        if (!old_dir[0] || !new_dir[0]) return NULL;

        if (dirdiff_compare(old_dir, new_dir, 0, &out, err, sizeof(err)) == 0 &&
            out) {
            snprintf(g_core_buf, sizeof(g_core_buf), "%s", out);
            free(out);
            return g_core_buf;
        }
        free(out);
        return NULL;
    }

    if (strcmp(cmd, "list_tree") == 0) {
        char dir[1024];
        json_value *v;
        char *out = NULL;
        char err[512];

        dir[0] = '\0';
        v = json_parse(args_json ? args_json : "",
                       args_json ? strlen(args_json) : 0, NULL, 0);
        if (v) {
            snprintf(dir, sizeof(dir), "%s", json_get_str(v, "dir", ""));
            json_free(v);
        }
        if (!dir[0]) return NULL;

        if (dirdiff_list_tree(dir, 0, 0, &out, err, sizeof(err)) == 0 && out) {
            snprintf(g_core_buf, sizeof(g_core_buf), "%s", out);
            free(out);
            return g_core_buf;
        }
        free(out);
        return NULL;
    }

    return NULL;
}

static void rpc_dir_diff(http_conn *c, int id, const json_value *p) {
    const char *old_dir = json_get_str(p, "old_dir", "");
    const char *new_dir = json_get_str(p, "new_dir", "");

    if (!old_dir[0] || !new_dir[0]) {
        send_rpc_err(c, id, "请提供 old_dir 和 new_dir");
        return;
    }

    {
        char args[4096];
        char *res;
        snprintf(args, sizeof(args),
                 "{\"old_dir\":\"%s\",\"new_dir\":\"%s\"}", old_dir, new_dir);
        res = (char *)core_call("dir_diff", args);
        if (res) send_rpc_ok(c, id, res);
        else send_rpc_err(c, id, "比对失败");
    }
}

/* C 内核直通 */
static void rpc_core(http_conn *c, int id, const json_value *p) {
    const char *cmd = json_get_str(p, "cmd", "");
    const json_value *args = json_obj_get(p, "args");

    if (!cmd[0]) {
        send_rpc_err(c, id, "缺少 cmd");
        return;
    }

    if (strcmp(cmd, "run_ps") == 0) {
        const char *script = args ? json_get_str(args, "script", "") : "";
        int timeout_ms = args ? json_get_int(args, "timeout_ms", 120000) : 120000;
        tool_result r;

        if (!script[0]) { send_rpc_err(c, id, "run_ps 缺少 script"); return; }

        tool_exec_ps(script, session_get()->work_dir, timeout_ms, 0, &r);
        {
            json_writer w;
            char *js;
            jw_init(&w, 1024);
            jw_raw_lit(&w, "{\"exit_code\":");
            jw_int(&w, r.exit_code);
            jw_raw_lit(&w, ",\"stdout\":");
            jw_str(&w, r.message ? r.message : "");
            jw_raw_lit(&w, ",\"timed_out\":");
            jw_bool(&w, r.timed_out);
            jw_raw_lit(&w, "}");
            js = w.buf;
            if (js && !w.oom) send_rpc_ok(c, id, js);
            else send_rpc_err(c, id, "编码失败");
            jw_free(&w);
        }
        tool_result_free(&r);
        return;
    }

    {
        char args_buf[8192];
        const char *res;
        snprintf(args_buf, sizeof(args_buf), "%s", "{}");
        res = core_call(cmd, args_buf);
        if (res) send_rpc_ok(c, id, res);
        else send_rpc_err(c, id, "内核调用失败");
    }
}

/* ============================ 对话循环 ============================ */

static void do_send(http_conn *c, int id, const json_value *params) {
    session_t *s = session_get();
    const char *text = json_get_str(params, "text", "");

    s->busy = 1;
    s->stop_requested = 0;
    s->dialog_count++;
    emit_state();
    emit_status("等待 AI 回复...");
    emit_log("--- 第 1 轮: 发送 %zu 字符", strlen(text));
    send_rpc_ok(c, id, "{\"started\":true}");

    /* 拷贝一份文本给线程 */
    {
        char *text_copy = strdup(text);
#ifdef ASKAI_OS_WINDOWS
        HANDLE h = CreateThread(NULL, 0,
                                (LPTHREAD_START_ROUTINE)conversation_thread,
                                text_copy, 0, NULL);
        if (h) CloseHandle(h);
        else { free(text_copy); s->busy = 0; emit_state(); }
#else
        pthread_t t;
        if (pthread_create(&t, NULL, (void *(*)(void *))conversation_thread,
                           text_copy) == 0) {
            pthread_detach(t);
        } else {
            free(text_copy);
            s->busy = 0;
            emit_state();
        }
#endif
    }
}

static void conversation_thread(void *arg) {
    session_t *s = session_get();
    char *text = (char *)arg;
    cdp_conn *cdp = NULL;
    char err[512];
    char *files[64];
    int nfiles = 0;
    int round_no;
    int i;

    /* 拷走上传文件列表 */
    for (i = 0; i < s->n_upload_files && i < 64; i++) {
        files[nfiles++] = strdup(s->upload_files[i]);
    }
    session_clear_upload_files();

    emit_log("连接浏览器 CDP...");

    /* 确保浏览器在跑 */
    if (cdp_ensure_browser(CDP_PORT, NULL, NULL, err, sizeof(err)) != 0) {
        emit_log("启动浏览器失败: %s", err);
        broadcast("{\"type\":\"reply\",\"text\":\"错误: 无法启动浏览器\"}");
        emit_status("失败");
        goto done;
    }

    cdp = cdp_connect_page(CDP_PORT, "chat.deepseek.com", err, sizeof(err));
    if (!cdp) {
        emit_log("连接 CDP 失败: %s", err);
        broadcast("{\"type\":\"reply\",\"text\":\"错误: 无法连接浏览器\"}");
        emit_status("失败");
        goto done;
    }

    /* 没有打开 DeepSeek 就导航过去 */
    if (!cdp_page_ready(cdp)) {
        emit_log("页面未就绪, 打开 %s", DEEPSEEK_URL);
        cdp_navigate(cdp, DEEPSEEK_URL, 30000);

        /*
         * DeepSeek 是 SPA, 导航后 DOM 不会立刻可用。
         * 固定等 3 秒在慢机器 / 冷启动时经常不够, 会误报"找不到输入框"。
         * 这里轮询到就绪为止, 最多 20 秒。
         */
        {
            int waited = 0;
            while (waited < 20000 && !cdp_page_ready(cdp)) {
                ea_sleep_ms(500);
                waited += 500;
                /* 停在登录页就没必要继续等, 直接给出明确提示 */
                if (cdp_is_signin_page(cdp)) break;
            }

            if (!cdp_page_ready(cdp) && cdp_is_signin_page(cdp)) {
                char *u = cdp_current_url(cdp);
                emit_log("停在登录页: %s", u ? u : "?");
                free(u);
                emit_log("请在打开的 Edge 窗口里登录 DeepSeek, "
                         "登录完成后重新发送即可");
                broadcast("{\"type\":\"reply\",\"text\":"
                          "\"需要登录 DeepSeek：请在自动打开的 Edge 窗口里"
                          "完成登录（扫码或账号密码），登录成功后回到本页面"
                          "重新点发送。浏览器窗口请勿关闭。\"}");
                emit_status("等待登录");
                goto done;
            }

            if (!cdp_page_ready(cdp)) {
                emit_log("页面加载超时, 仍在尝试继续");
            } else {
                emit_log("页面已就绪 (等待 %d ms)", waited);
            }
        }
    }

    {
        char *reply_text = NULL;
        char *base_reply = NULL;   /* 发送前页面上最后一条回复的文本 */
        int base_count = 0;
        int sent_ok = 0;

        /* 记录发送前的基线: 消息条数 + 最后一条回复文本 */
        base_count = cdp_reply_count(cdp);
        if (base_count < 0) base_count = 0;
        base_reply = cdp_get_last_reply(cdp);
        emit_log("基线: %d 条消息, 旧回复 %d 字符",
                 base_count, base_reply ? (int)strlen(base_reply) : 0);

        /* 发送 */
        if (cdp_fill_input(cdp, text, err, sizeof(err)) != 0) {
            emit_log("填输入框失败: %s", err);
            broadcast("{\"type\":\"reply\",\"text\":\"错误: 找不到输入框, 请确认已登录 DeepSeek\"}");
            emit_status("失败");
            free(base_reply);
            goto done;
        }

        if (cdp_click_send(cdp, err, sizeof(err)) != 0) {
            emit_log("点发送失败: %s", err);
            broadcast("{\"type\":\"reply\",\"text\":\"错误: 找不到发送按钮\"}");
            emit_status("失败");
            free(base_reply);
            goto done;
        }

        /*
         * 确认消息真的发出去了。
         * 点到的按钮可能不是发送键, 表现是"点了没反应", 输入框里的文字
         * 还在。判据: 消息条数增加, 或已经开始生成。
         *
         * 等待时间给足 60 秒: 慢网络下 DeepSeek 生成首字可能要十几秒,
         * 之前只等 15 秒就判失败, 用户会看到"明明有回复却说没发出去"。
         * 一旦检测到输入框被清空也算发出 (DeepSeek 发出后会清空输入框)。
         */
        for (round_no = 0; round_no < 120; round_no++) {
            ea_sleep_ms(500);
            if (cdp_reply_count(cdp) > base_count || cdp_is_generating(cdp)) {
                sent_ok = 1;
                break;
            }
            if (s->stop_requested) break;
        }

        if (!sent_ok) {
            char *u = cdp_current_url(cdp);
            emit_log("消息未能发出 (条数未增加, 也未开始生成)");
            emit_log("当前页面: %s", u ? u : "?");
            free(u);
            free(base_reply);
            broadcast("{\"type\":\"reply\",\"text\":"
                      "\"错误: 消息没能发送出去。可能点到的不是发送按钮, "
                      "或当前页面不在对话中。请在浏览器窗口里确认后重试。\"}");
            emit_status("失败");
            goto done;
        }

        emit_log("已发送, 等待回复...");

        /*
         * 轮询回复。
         *
         * 判据不能只看"最后一条回复有内容": 页面上本来就有上一轮的回复,
         * 那样每次都会立刻返回同一句旧话。也不能只看条数: DeepSeek 用
         * 虚拟列表, 节点会被回收复用, 条数经常不变。
         * 正确做法是与发送前的文本基线比对 —— 内容变了才是新回复。
         *
         * 两个额外防御:
         *   1. 新内容不能等于用户刚发的那句话 —— 刚发送时最后一条消息
         *      是用户自己的输入, 不能当成 AI 回复。
         *   2. 结束判定要求"连续两次读到相同内容": 只看 is_generating 会漏,
         *      因为生成结束和正文写入 DOM 有先后差, 那一瞬间能读到空内容,
         *      表现为"浏览器里明明有回复, 客户端却说没有"。
         */
        reply_text = NULL;
        {
            char *prev_seen = NULL;    /* 上一轮读到的新内容 */
            int stable = 0;            /* 内容连续两次一致的次数 */

            for (round_no = 0; round_no < 300; round_no++) {
                char *cur;
                int generating;
                int is_new;

                if (s->stop_requested) {
                    emit_log("已急停(等待阶段)");
                    free(prev_seen);
                    goto done;
                }

                ea_sleep_ms(1000);

                generating = cdp_is_generating(cdp);
                cur = cdp_get_last_reply(cdp);
                is_new = (cur && cur[0] &&
                          (!base_reply || strcmp(cur, base_reply) != 0));

                /* 防御 1: 最后一条是用户刚发的输入, 不算回复 */
                if (is_new && text && text[0]) {
                    char *a = cur;
                    const char *b = text;
                    /* 去掉两侧空白后比较 */
                    while (*a == ' ' || *a == '\n' || *a == '\t' ||
                           *a == '\r') a++;
                    while (*b == ' ' || *b == '\n' || *b == '\t' ||
                           *b == '\r') b++;
                    if (strcmp(a, b) == 0) is_new = 0;
                }

                if (is_new) {
                    stable = (prev_seen && strcmp(cur, prev_seen) == 0)
                             ? stable + 1 : 0;
                    free(prev_seen);
                    prev_seen = strdup(cur);

                    free(reply_text);
                    reply_text = cur;
                } else {
                    free(cur);
                    stable = 0;
                }

                /* 拿到新内容 + 不在生成 + 内容已稳定 */
                if (reply_text && reply_text[0] && !generating && stable >= 1) {
                    break;
                }
            }
            free(prev_seen);
        }

        if (!reply_text || !reply_text[0]) {
            /*
             * 没取到内容不等于没有回复 —— 可能是 DOM 还没把正文写进去。
             * 这里再给 10 秒机会, 期间持续读取, 而不是立刻判失败。
             */
            int retry;
            emit_log("尚未取到内容, 再等 10 秒...");
            for (retry = 0; retry < 20; retry++) {
                char *cur;
                ea_sleep_ms(500);
                if (s->stop_requested) break;
                cur = cdp_get_last_reply(cdp);
                if (cur && cur[0] &&
                    (!base_reply || strcmp(cur, base_reply) != 0)) {
                    reply_text = cur;
                    break;
                }
                free(cur);
            }
        }

        if (!reply_text || !reply_text[0]) {
            char *u = cdp_current_url(cdp);
            emit_log("取回内容为空, 放弃");
            emit_log("当前页面: %s", u ? u : "?");
            free(u);
            broadcast("{\"type\":\"reply\",\"text\":"
                      "\"错误: 浏览器里有回复, 但没能取回内容。"
                      "请检查 DeepSeek 页面是否正常显示, 或重试。\"}");
            emit_status("失败");
            free(reply_text);
            free(base_reply);
            goto done;
        }

        emit_log("取回 %zu 字符", strlen(reply_text));
        {
            json_writer w;
            char *js;
            jw_init(&w, strlen(reply_text) * 2 + 128);
            jw_raw_lit(&w, "{\"type\":\"reply\",\"text\":");
            jw_str(&w, reply_text);
            jw_raw_lit(&w, "}");
            js = w.buf;
            if (js && !w.oom) broadcast(js);
            jw_free(&w);
        }

        /* 检测工具调用 */
        {
            tool_call call;
            if (tool_find_call(reply_text, &call)) {
                tool_result tr;
                char *ev;

                emit_log("检测到工具调用: %s", call.name);
                emit_status("执行工具...");
                s->tool_count++;
                emit_state();

                /* ps 需要确认, 这里按 auto_execute 决定 */
                if (strcmp(call.name, "ps") == 0 && !s->auto_execute) {
                    /* TODO: 前端确认流程 */
                    emit_log("需要用户确认 (自动执行已关闭), 跳过");
                    memset(&tr, 0, sizeof(tr));
                    tr.ok = 0;
                    tr.message = strdup("用户未确认, 命令未执行");
                } else {
                    tool_execute(&call, s->work_dir, 1, &tr);
                }

                ev = tool_result_to_event_json(call.name, &tr);
                if (ev) { broadcast(ev); free(ev); }

                tool_result_free(&tr);
                tool_call_free(&call);
            } else {
                emit_log("本轮未调用工具, 对话结束");
            }
        }

        free(reply_text);
        free(base_reply);
    }

done:
    if (cdp) cdp_close(cdp);
    for (i = 0; i < nfiles; i++) free(files[i]);
    free(text);

    s->busy = 0;
    s->stop_requested = 0;
    emit_state();
    emit_status("就绪");
}

/* ============================ RPC 入口 ============================ */

static void handle_rpc(http_conn *c, const char *text, size_t len) {
    json_value *v = json_parse(text, len, NULL, 0);
    const char *method;
    int id;
    const json_value *params;

    if (!v || v->type != JSON_OBJ) {
        if (v) json_free(v);
        return;
    }

    id = json_get_int(v, "id", 0);
    method = json_get_str(v, "method", "");
    params = json_obj_get(v, "params");

    if (!method[0]) {
        send_rpc_err(c, id, "缺少 method");
        json_free(v);
        return;
    }

    if (strcmp(method, "state") == 0) {
        emit_state();
        /* 直接把快照塞进 rpc 结果 */
        {
            session_t *s = session_get();
            char *js = session_state_event_json();
            if (js) {
                json_value *sv = json_parse(js, strlen(js), NULL, 0);
                const json_value *st = sv ? json_obj_get(sv, "state") : NULL;
                (void)st;
                if (sv) json_free(sv);
                free(js);
            }
            (void)s;
        }
        send_rpc_ok(c, id, "{}");
    } else if (strcmp(method, "set_config") == 0) {
        rpc_set_config(c, id, params);
    } else if (strcmp(method, "set_background") == 0) {
        rpc_set_background(c, id, params);
    } else if (strcmp(method, "pick_background") == 0) {
        rpc_pick_background(c, id);
    } else if (strcmp(method, "browse") == 0) {
        rpc_browse(c, id, params);
        send_rpc_ok(c, id, NULL);
    } else if (strcmp(method, "add_files") == 0) {
        rpc_add_files(c, id, params);
    } else if (strcmp(method, "clear_files") == 0) {
        session_clear_upload_files();
        emit_state();
        send_rpc_ok(c, id, "{\"files\":[]}");
    } else if (strcmp(method, "send") == 0) {
        rpc_send(c, id, params);
    } else if (strcmp(method, "stop") == 0) {
        rpc_stop(c, id);
    } else if (strcmp(method, "stop_thinking") == 0) {
        rpc_stop_thinking(c, id);
    } else if (strcmp(method, "screenshot") == 0) {
        rpc_screenshot(c, id);
    } else if (strcmp(method, "dir_diff") == 0) {
        rpc_dir_diff(c, id, params);
    } else if (strcmp(method, "export_chat") == 0) {
        send_rpc_err(c, id, "暂未实现");
    } else if (strcmp(method, "ping") == 0) {
        send_rpc_ok(c, id, "{\"pong\":true}");
    } else if (strcmp(method, "core") == 0) {
        rpc_core(c, id, params);
    } else if (strcmp(method, "confirm") == 0) {
        send_rpc_ok(c, id, "{\"ok\":true}");
    } else {
        send_rpc_err(c, id, "未知方法");
    }

    json_free(v);
}

/* ============================ WebSocket 连接 ============================ */

static int ws_handler(http_conn *conn, const http_request *req) {
    char resp[512];
    size_t rlen;
    char token[128];
    char hello[256];
    int slot;
    char buf[65536];
    size_t have = 0;

    /* 只接受 /ws 路径 */
    if (strcmp(req->path, "/ws") != 0) {
        const char *m = "404 Not Found";
        http_send_text(conn, 404, "text/plain; charset=utf-8", m, strlen(m));
        return 0;
    }

    /* 校验 token */
    if (http_query_get(req->query, "token", token, sizeof(token)) != 0 ||
        strcmp(token, g_token) != 0) {
        const char *m = "403 Forbidden: bad token";
        http_send_text(conn, 403, "text/plain; charset=utf-8", m, strlen(m));
        return 0;
    }

    if (ws_build_handshake(req->headers, resp, sizeof(resp), &rlen) != 0) {
        const char *m = "400 Bad Request";
        http_send_text(conn, 400, "text/plain; charset=utf-8", m, strlen(m));
        return 0;
    }

    if (http_write_raw(conn, resp, rlen) != 0) return 0;

    /* 占一个客户端槽位 */
    LOCK();
    slot = -1;
    {
        int i;
        for (i = 0; i < MAX_CLIENTS; i++) {
            if (!g_clients[i].active) {
                g_clients[i].active = 1;
                g_clients[i].conn = conn;
                slot = i;
                break;
            }
        }
    }
    UNLOCK();

    if (slot < 0) {
        char close_frame[64];
        long cn = ws_encode_close(WS_CLOSE_GOING_AWAY, "too many clients",
                                  close_frame, sizeof(close_frame));
        if (cn > 0) http_write_raw(conn, close_frame, (size_t)cn);
        return 0;
    }

    log_line("浏览器已连接");

    /* 发 hello */
    snprintf(hello, sizeof(hello),
             "{\"type\":\"hello\",\"core\":\"%s\",\"version\":\"%s\"}",
             ASKAI_VERSION_STR, ASKAI_VERSION_STR);
    {
        size_t hl = strlen(hello);
        char *frame = (char *)malloc(ws_frame_size(hl, 0));
        if (frame) {
            long fn = ws_encode_text(hello, hl, frame, ws_frame_size(hl, 0));
            if (fn > 0) http_write_raw(conn, frame, (size_t)fn);
            free(frame);
        }
    }

    emit_state();

    /* 收消息循环 */
    for (;;) {
        ws_frame f;
        int rc;
        long n;

        rc = ws_decode_frame(buf, have, &f);
        if (rc == 1) {
            size_t consumed = f.consumed;

            if (f.op == WS_OP_CLOSE) {
                ws_frame_free(&f);
                break;
            }
            if (f.op == WS_OP_PING) {
                char pong[512];
                long pn = ws_encode_frame(WS_OP_PONG, f.payload, f.len, 0,
                                          pong, sizeof(pong));
                if (pn > 0) http_write_raw(conn, pong, (size_t)pn);
                ws_frame_free(&f);
            } else if (f.op == WS_OP_TEXT) {
                handle_rpc(conn, f.payload, f.len);
                ws_frame_free(&f);
            } else {
                ws_frame_free(&f);
            }

            memmove(buf, buf + consumed, have - consumed);
            have -= consumed;
            continue;
        }
        if (rc == -1) break;

        n = http_read_raw(conn, buf + have, sizeof(buf) - have);
        if (n <= 0) break;
        have += (size_t)n;
    }

    LOCK();
    g_clients[slot].active = 0;
    g_clients[slot].conn = NULL;
    UNLOCK();

    log_line("浏览器断开");
    return 0;
}

/* ============================ HTTP 路由 ============================ */

static void serve_index(http_conn *c) {
    char path[1200];
    FILE *f;
    char *html;
    long size;
    char *boot_inject;
    char *pos;
    json_writer w;
    char *out;
    size_t outlen;

    /* 先用嵌入资源 (单 exe 模式), 没有再回落到磁盘 */
    f = NULL;
    html = NULL;
    size = 0;
#if defined(ASKAI_WEB_EMBEDDED)
    {
        unsigned int i;
        for (i = 0; i < askai_web_count; i++) {
            if (strcmp(askai_web_table[i].name, "index.html") == 0) {
                size = (long)askai_web_table[i].len;
                html = (char *)malloc((size_t)size + 1);
                if (!html) {
                    http_send_text(c, 500, "text/plain; charset=utf-8", "OOM", 3);
                    return;
                }
                memcpy(html, askai_web_table[i].data, (size_t)size);
                html[size] = '\0';
                break;
            }
        }
    }
#endif

    if (!html) {
        ea_path_join(path, sizeof(path), g_web_root, "index.html");
        f = fopen(path, "rb");
        if (!f) {
            char msg[1200];
            snprintf(msg, sizeof(msg), "前端缺失: %s", path);
            http_send_text(c, 500, "text/plain; charset=utf-8", msg, strlen(msg));
            return;
        }
        fseek(f, 0, SEEK_END);
        size = ftell(f);
        rewind(f);
        if (size <= 0) { fclose(f); http_send_text(c, 500, "text/plain", "empty", 5); return; }

        html = (char *)malloc((size_t)size + 1);
        if (!html) { fclose(f); return; }
        if (fread(html, 1, (size_t)size, f) != (size_t)size) {
            free(html); fclose(f); return;
        }
        html[size] = '\0';
        fclose(f);
    }

    /* 构造 __ASKAI_BOOT__ 注入脚本 */
    jw_init(&w, 512);
    jw_raw_lit(&w, "<script>window.__ASKAI_BOOT__ = {\"token\":");
    jw_str(&w, g_token);
    jw_raw_lit(&w, ",\"version\":");
    jw_str(&w, ASKAI_VERSION_STR);
    jw_raw_lit(&w, ",\"wsPort\":");
    jw_int(&w, g_ws_port);
    jw_raw_lit(&w, ",\"host\":\"127.0.0.1\"};</script>");
    boot_inject = w.buf;

    /* 替换 <!--ASKAI_BOOT--> */
    pos = strstr(html, "<!--ASKAI_BOOT-->");
    {
        size_t prefix = pos ? (size_t)(pos - html) : (size_t)size;
        size_t suffix_off = pos ? prefix + strlen("<!--ASKAI_BOOT-->") : (size_t)size;
        size_t suffix_len = (size_t)size - suffix_off;
        size_t ilen = boot_inject ? w.len : 0;

        outlen = prefix + ilen + suffix_len;
        out = (char *)malloc(outlen + 1);
        if (!out) { free(html); jw_free(&w); return; }
        memcpy(out, html, prefix);
        if (ilen) memcpy(out + prefix, boot_inject, ilen);
        if (suffix_len) memcpy(out + prefix + ilen, html + suffix_off, suffix_len);
        out[outlen] = '\0';
    }

    jw_free(&w);
    free(html);

    http_send_text(c, 200, "text/html; charset=utf-8", out, outlen);
    free(out);
}

static void serve_static(http_conn *c, const char *path) {
    char safe[1200];
    char full[2400];
    const char *p = path;

    /* 防目录穿越 */
    while (*p == '/') p++;
    if (strstr(p, "..")) {
        const char *m = "非法路径";
        http_send_text(c, 403, "text/plain; charset=utf-8", m, strlen(m));
        return;
    }
    snprintf(safe, sizeof(safe), "%s", p);
    {
        char *q;
        for (q = safe; *q; q++) {
            if (*q == '\\') *q = '/';
        }
    }

    /* 先用嵌入资源 (单 exe 模式), 没有再回落到磁盘 */
#if defined(ASKAI_WEB_EMBEDDED)
    {
        unsigned int i;
        for (i = 0; i < askai_web_count; i++) {
            if (strcmp(askai_web_table[i].name, safe) == 0) {
                http_send_text(c, 200, http_mime_by_path(safe),
                               (const char *)askai_web_table[i].data,
                               (size_t)askai_web_table[i].len);
                return;
            }
        }
    }
#endif

    ea_path_join(full, sizeof(full), g_web_root, safe);

    if (!file_ok(full)) {
        const char *m = "404 Not Found";
        http_send_text(c, 404, "text/plain; charset=utf-8", m, strlen(m));
        return;
    }
    http_send_file(c, full, http_mime_by_path(full));
}

static void serve_bg(http_conn *c) {
    const char *path;
    FILE *f;
    unsigned char head[16];
    size_t n;
    const char *ctype;

    if (!session_bg_has_image()) {
        const char *m = "404 Not Found";
        http_send_text(c, 404, "text/plain; charset=utf-8", m, strlen(m));
        return;
    }

    path = session_bg_image_path();

    /* 文件名叫 custom.img, 扩展名认不出类型, 按文件头判断 */
    ctype = NULL;
    f = fopen(path, "rb");
    if (f) {
        n = fread(head, 1, sizeof(head), f);
        fclose(f);
        ctype = http_sniff_image(head, n);
    }
    if (!ctype || !ctype[0]) ctype = "application/octet-stream";

    http_send_file(c, path, ctype);
}

static void serve_file(http_conn *c, const char *query) {
    char path[2048];
    char full[2048];

    if (http_query_get(query, "path", path, sizeof(path)) != 0) {
        const char *m = "缺少 path";
        http_send_text(c, 400, "text/plain; charset=utf-8", m, strlen(m));
        return;
    }
    snprintf(full, sizeof(full), "%s", path);

    if (!file_ok(full)) {
        const char *m = "文件不存在";
        http_send_text(c, 404, "text/plain; charset=utf-8", m, strlen(m));
        return;
    }
    http_send_file(c, full, http_mime_by_path(full));
}

static void on_request(http_conn *c, const http_request *req) {
    if (strcmp(req->method, "GET") == 0) {
        if (strcmp(req->path, "/") == 0) {
            serve_index(c);
        } else if (strcmp(req->path, "/api/bg") == 0) {
            serve_bg(c);
        } else if (strcmp(req->path, "/api/file") == 0) {
            serve_file(c, req->query);
        } else if (strcmp(req->path, "/api/info") == 0) {
            char buf[512];
            snprintf(buf, sizeof(buf),
                     "{\"name\":\"%s\",\"version\":\"%s\",\"platform\":\"%s\"}",
                     APP_TITLE, ASKAI_VERSION_STR, ea_platform_name());
            http_send_json(c, 200, buf, strlen(buf));
        } else if (strcmp(req->path, "/favicon.ico") == 0) {
            http_send_text(c, 204, "text/plain", "", 0);
        } else {
            serve_static(c, req->path);
        }
        return;
    }

    if (strcmp(req->method, "POST") == 0) {
        if (strcmp(req->path, "/api/bg") == 0) {
            char token[256];
            const char *ct = "";
            char *data = NULL;
            char name[256];
            long dlen;
            char err[512];
            char *hdr_token;

            /* 校验 token 头 */
            token[0] = '\0';
            {
                const char *h = strstr(req->headers, "X-Askai-Token:");
                if (!h) h = strstr(req->headers, "x-askai-token:");
                if (h) {
                    const char *v = h + strlen("X-Askai-Token:");
                    const char *eol = strchr(v, '\r');
                    size_t n2 = eol ? (size_t)(eol - v) : strlen(v);
                    while (n2 && (*v == ' ' || *v == '\t')) { v++; n2--; }
                    if (n2 >= sizeof(token)) n2 = sizeof(token) - 1;
                    memcpy(token, v, n2);
                    token[n2] = '\0';
                }
            }
            hdr_token = token;
            if (strcmp(hdr_token, g_token) != 0) {
                const char *m = "{\"error\":\"无效的访问令牌\"}";
                http_send_json(c, 403, m, strlen(m));
                return;
            }

            /* 取 Content-Type */
            {
                const char *h = strstr(req->headers, "Content-Type:");
                if (!h) h = strstr(req->headers, "content-type:");
                if (h) {
                    static char ctype[256];
                    const char *v = h + strlen("Content-Type:");
                    const char *eol = strchr(v, '\r');
                    size_t n2 = eol ? (size_t)(eol - v) : strlen(v);
                    while (n2 && (*v == ' ' || *v == '\t')) { v++; n2--; }
                    if (n2 >= sizeof(ctype)) n2 = sizeof(ctype) - 1;
                    memcpy(ctype, v, n2);
                    ctype[n2] = '\0';
                    ct = ctype;
                }
            }

            name[0] = '\0';
            dlen = http_parse_multipart(req->body, req->body_len, ct,
                                        &data, name, sizeof(name));
            if (dlen <= 0) {
                /* 可能是裸 body */
                if (req->body_len > 0) {
                    data = (char *)malloc(req->body_len + 1);
                    if (data) {
                        memcpy(data, req->body, req->body_len);
                        data[req->body_len] = '\0';
                        dlen = (long)req->body_len;
                    }
                }
            }
            if (dlen <= 0 || !data) {
                const char *m = "{\"error\":\"没有收到图片数据\"}";
                http_send_json(c, 400, m, strlen(m));
                free(data);
                return;
            }

            if (session_set_bg_image_bytes(data, (size_t)dlen, name,
                                           err, sizeof(err)) != 0) {
                char buf[1024];
                json_writer w;
                jw_init(&w, 256);
                jw_raw_lit(&w, "{\"error\":");
                jw_str(&w, err);
                jw_raw_lit(&w, "}");
                snprintf(buf, sizeof(buf), "%s", w.buf ? w.buf : "{}");
                jw_free(&w);
                http_send_json(c, 415, buf, strlen(buf));
                free(data);
                return;
            }
            free(data);

            emit_log("背景: 自定义图片 %s", session_get()->bg_name);
            emit_state();
            {
                const char *m = "{\"ok\":true}";
                http_send_json(c, 200, m, strlen(m));
            }
            return;
        }

        {
            const char *m = "404 Not Found";
            http_send_text(c, 404, "text/plain; charset=utf-8", m, strlen(m));
        }
        return;
    }

    {
        const char *m = "405 Method Not Allowed";
        http_send_text(c, 405, "text/plain; charset=utf-8", m, strlen(m));
    }
}

/* ============================ main ============================ */

static void resolve_exe_dir(const char *argv0) {
#ifdef ASKAI_OS_WINDOWS
    char buf[1024];
    DWORD n = GetModuleFileNameA(NULL, buf, sizeof(buf));
    if (n > 0 && n < sizeof(buf)) {
        char *p = buf + strlen(buf);
        while (p > buf && *p != '\\' && *p != '/') p--;
        if (p > buf) *p = '\0';
        snprintf(g_exe_dir, sizeof(g_exe_dir), "%s", buf);
        return;
    }
    (void)argv0;
#else
    char buf[1024];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0) {
        char *p;
        buf[n] = '\0';
        p = strrchr(buf, '/');
        if (p) *p = '\0';
        snprintf(g_exe_dir, sizeof(g_exe_dir), "%s", buf);
        return;
    }
    (void)argv0;
#endif
    snprintf(g_exe_dir, sizeof(g_exe_dir), ".");
}

int main(int argc, char **argv) {
    http_config cfg;
    http_server *srv;
    char err[512];
    int i;
    const char *web_override = NULL;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            g_http_port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--web") == 0 && i + 1 < argc) {
            web_override = argv[++i];
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            printf("用法: %s [--port N] [--web DIR]\n", argv[0]);
            return 0;
        }
    }

    setvbuf(stdout, NULL, _IONBF, 0);

#ifdef ASKAI_OS_WINDOWS
    SetConsoleOutputCP(65001);
    InitializeCriticalSection(&g_lock);
    g_lock_ready = 1;
#endif

    resolve_exe_dir(argv[0]);
    if (web_override) {
        snprintf(g_web_root, sizeof(g_web_root), "%s", web_override);
    } else {
        ea_path_join(g_web_root, sizeof(g_web_root), g_exe_dir, "web");
    }

    gen_token(g_token, sizeof(g_token));
    session_init();

    /* HTTP 与 WebSocket 共用同一个端口, 这里先对齐再打印, 避免误导 */
    g_ws_port = g_http_port;

    printf("==============================================================\n");
    printf("  %s v%s (%s)\n", APP_TITLE, ASKAI_VERSION_STR, ea_platform_name());
    printf("==============================================================\n");
    printf("  地址: http://127.0.0.1:%d/\n", g_http_port);
    printf("  WebSocket: ws://127.0.0.1:%d/ws (与 HTTP 同端口)\n", g_ws_port);
    printf("  前端目录: %s\n", g_web_root);
    printf("  配置: %s\n", session_config_path());
    printf("  工作目录: %s\n",
           session_get()->work_dir[0] ? session_get()->work_dir : "(未设置)");
    printf("  背景: %s%s\n", session_get()->bg_kind,
           session_bg_has_image() ? " (有自定义图片)" : "");
    printf("==============================================================\n");
    printf("  按 Ctrl+C 停止\n\n");

    memset(&cfg, 0, sizeof(cfg));
    cfg.bind_addr = "127.0.0.1";
    cfg.port = g_http_port;
    cfg.web_root = g_web_root;
    cfg.on_request = on_request;
    cfg.on_ws = ws_handler;

    srv = http_start(&cfg, err, sizeof(err));
    if (!srv) {
        fprintf(stderr, "启动失败: %s\n", err);
        return 1;
    }

    /*
     * HTTP 和 WebSocket 共用同一个监听端口:
     * /ws 路径上做 Upgrade, 其它路径走普通 HTTP。
     * 前端连 ws://host:<port>/ws 即可, 不需要第二个端口。
     */
    g_ws_port = g_http_port;
    fflush(stdout);

    http_serve_forever(srv);
    http_stop(srv);
    return 0;
}
