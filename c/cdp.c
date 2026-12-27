/*
 * Copyright (C) 2026  zc113j  (GPL-3.0, see LICENSE)
 * cdp.c - Chrome DevTools Protocol 客户端实现
 */
#include "cdp.h"
#include "json.h"
#include "net.h"
#include "platform.h"
#include "ws.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct cdp_conn {
    ws_client *ws;
    int        next_id;
    char       err[512];
};

/* ============================ 工具 ============================ */

static void set_err(cdp_conn *c, const char *msg) {
    if (c) {
        snprintf(c->err, sizeof(c->err), "%s", msg ? msg : "");
    }
}

const char *cdp_error(cdp_conn *c) {
    return c ? c->err : "";
}

/* ============================ 浏览器发现 ============================ */

int cdp_port_open(int port) {
    net_sock *n = net_connect("127.0.0.1", port, 400);
    if (!n) return 0;
    net_close(n);
    return 1;
}

const char *cdp_find_browser(void) {
    static char found[1024];
    static const char *cands[] = {
        "%ProgramFiles(x86)%\\Microsoft\\Edge\\Application\\msedge.exe",
        "%ProgramFiles%\\Microsoft\\Edge\\Application\\msedge.exe",
        "%LocalAppData%\\Microsoft\\Edge\\Application\\msedge.exe",
        "%ProgramFiles%\\Google\\Chrome\\Application\\chrome.exe",
        "%ProgramFiles(x86)%\\Google\\Chrome\\Application\\chrome.exe",
        "%LocalAppData%\\Google\\Chrome\\Application\\chrome.exe",
        NULL
    };
    int i;

    found[0] = '\0';
#ifdef ASKAI_OS_WINDOWS
    for (i = 0; cands[i]; i++) {
        char expanded[1024];
        char *p;
        size_t o = 0;
        const char *s = cands[i];

        /* 手动展开 %VAR% */
        while (*s && o + 1 < sizeof(expanded)) {
            if (*s == '%' && (p = strchr(s + 1, '%')) != NULL) {
                char name[128];
                size_t nlen = (size_t)(p - s - 1);
                const char *val;
                size_t vlen;
                if (nlen < sizeof(name)) {
                    memcpy(name, s + 1, nlen);
                    name[nlen] = '\0';
                    val = getenv(name);
                    vlen = val ? strlen(val) : 0;
                    if (vlen && o + vlen < sizeof(expanded)) {
                        memcpy(expanded + o, val, vlen);
                        o += vlen;
                    }
                }
                s = p + 1;
            } else {
                expanded[o++] = *s++;
            }
        }
        expanded[o] = '\0';

        {
            FILE *f = fopen(expanded, "rb");
            if (f) {
                fclose(f);
                snprintf(found, sizeof(found), "%s", expanded);
                return found;
            }
        }
    }
#endif
    return NULL;
}

/*
 * 判断这个调试端口后面是不是一个"能用"的浏览器。
 * 条件: /json/list 能解析出至少一个 type=page 且有 webSocketDebuggerUrl 的条目。
 * 光看端口通是不够的 —— 无头实例、别的程序、半死的残留进程都可能占着端口。
 */
int cdp_browser_usable(int port) {
    size_t len = 0;
    char *json;
    json_value *v;
    int ok = 0;
    size_t i;

    json = cdp_http_json(port, "/json/list", &len);
    if (!json) return 0;

    v = json_parse(json, len, NULL, 0);
    free(json);
    if (!v) return 0;

    if (v->type == JSON_ARR) {
        for (i = 0; i < v->u.arr.count; i++) {
            const json_value *item = v->u.arr.items[i];
            const char *type;
            const char *ws;

            if (!item || item->type != JSON_OBJ) continue;
            type = json_get_str(item, "type", "");
            if (strcmp(type, "page") != 0) continue;
            ws = json_get_str(item, "webSocketDebuggerUrl", "");
            if (ws[0]) { ok = 1; break; }
        }
    }

    json_free(v);
    return ok;
}

int cdp_ensure_browser(int port, const char *browser_path,
                       const char *user_data_dir, char *err, size_t errcap) {
    const char *exe = browser_path ? browser_path : cdp_find_browser();
    char portarg[64];
    char profarg[1200];
    int rc;
    int i;

    if (err && errcap) err[0] = '\0';

    /*
     * 端口已通不代表能用: 可能是别的程序占着 9222, 或者是上次留下的
     * 无头实例 (没有可见窗口)。用户会看到"Edge 没弹出来"却无从排查。
     * 所以这里要求 /json/list 能返回至少一个 page, 才算真的可用。
     */
    if (cdp_port_open(port)) {
        if (cdp_browser_usable(port)) return 0;
        if (err) {
            snprintf(err, errcap,
                     "调试端口 %d 被占用, 但不是可用的浏览器窗口\n"
                     "(可能是残留进程或别的程序)。\n"
                     "请结束占用该端口的进程后重试。", port);
        }
        return CDP_ERR_CONNECT;
    }
    if (!exe) {
        if (err) snprintf(err, errcap, "找不到 Edge / Chrome");
        return CDP_ERR_CONNECT;
    }

    snprintf(portarg, sizeof(portarg), "--remote-debugging-port=%d", port);
    /*
     * profile 用绝对路径。相对路径会落在当前工作目录下, 不同启动方式
     * 会得到不同的 profile, 导致"每次都是新窗口 / 又要重新登录"。
     * 也不能用浏览器默认 profile —— 那样 Edge 会把参数转交给已在运行的
     * 实例, 调试端口不生效。
     */
    if (user_data_dir && user_data_dir[0]) {
        snprintf(profarg, sizeof(profarg), "--user-data-dir=%s", user_data_dir);
    } else {
        char base[1024];
        char tmp[1200];

        base[0] = '\0';
#ifdef ASKAI_OS_WINDOWS
        {
            const char *la = getenv("LOCALAPPDATA");
            if (!la || !la[0]) la = getenv("APPDATA");
            if (la && la[0]) {
                ea_path_join(tmp, sizeof(tmp), la, "askai");
                ea_path_join(base, sizeof(base), tmp, "cdp-profile");
            }
        }
#else
        {
            const char *home = getenv("HOME");
            const char *xdg = getenv("XDG_DATA_HOME");
            if (xdg && xdg[0]) {
                ea_path_join(tmp, sizeof(tmp), xdg, "askai");
                ea_path_join(base, sizeof(base), tmp, "cdp-profile");
            } else if (home && home[0]) {
                ea_path_join(tmp, sizeof(tmp), home, ".local/share/askai");
                ea_path_join(base, sizeof(base), tmp, "cdp-profile");
            }
        }
#endif
        if (base[0]) {
            ea_mkdir_p(base);
            snprintf(profarg, sizeof(profarg), "--user-data-dir=%s", base);
        } else {
            snprintf(profarg, sizeof(profarg),
                     "--user-data-dir=askai-cdp-profile");
        }
    }

    /*
     * 分离启动浏览器。
     *
     * 这里必须用 ea_proc_spawn 而不是 ea_proc_run:
     *   - ea_proc_run 会同步等待, 而浏览器启动后一直不退出, 必然超时
     *   - ea_proc_run 在 show_window=0 时加 CREATE_NO_WINDOW, 子进程被关进
     *     隐藏窗口站, 浏览器进程存在、调试端口也开, 但窗口永远不出现
     *   - 经 shell 用 start 也不可靠: 在 PowerShell 里 start 是
     *     Start-Process 的别名, 参数形式不同, 会静默失败 (退出码 1)
     *
     * ea_proc_spawn 直接 CreateProcessW / fork+exec, 立即返回,
     * 子进程继承正常窗口站, 窗口可见。
     */
    {
        const char *spawn_argv[10];
        ea_pid_t child = 0;
        int k = 0;

        /* 启动时就把 DeepSeek 打开, 否则 Edge 会停在默认主页 (Bing) */
        spawn_argv[k++] = portarg;
        spawn_argv[k++] = profarg;
        spawn_argv[k++] = "--no-first-run";
        spawn_argv[k++] = "--no-default-browser-check";
        spawn_argv[k++] = CDP_START_URL;
        spawn_argv[k] = NULL;

        rc = ea_proc_spawn(exe, spawn_argv, NULL, &child);
        (void)child;
    }

    /* 等端口起来, 最多 20 秒 */
    for (i = 0; i < 40; i++) {
        ea_sleep_ms(500);
        if (cdp_port_open(port) && cdp_browser_usable(port)) return 0;
    }

    if (err) snprintf(err, errcap, "浏览器启动了但调试端口 %d 没打开", port);
    return CDP_ERR_CONNECT;
}

char *cdp_http_json(int port, const char *path, size_t *len) {
    net_sock *n = net_connect("127.0.0.1", port, 3000);
    char *body;

    if (len) *len = 0;
    if (!n) return NULL;
    net_set_timeout(n, 5000);
    body = net_http_get(n, "127.0.0.1", port, path, NULL, 0, len);
    net_close(n);
    return body;
}

/*
 * 从 /json/list 里找 webSocketDebuggerUrl。
 * 用最小 JSON 解析: 遍历数组, 每个对象取 type / url / webSocketDebuggerUrl。
 */
int cdp_pick_page_ws(int port, const char *prefer_url,
                     char *out, size_t cap) {
    size_t len = 0;
    char *json = cdp_http_json(port, "/json/list", &len);
    json_value *v;
    char first_ws[1024];
    char match_ws[1024];
    size_t i;

    if (out && cap) out[0] = '\0';
    if (!json) return -1;

    first_ws[0] = '\0';
    match_ws[0] = '\0';

    v = json_parse(json, len, NULL, 0);
    free(json);
    if (!v) return -1;

    if (v->type != JSON_ARR) {
        json_free(v);
        return -1;
    }

    for (i = 0; i < v->u.arr.count; i++) {
        const json_value *item = v->u.arr.items[i];
        const char *type;
        const char *wsurl;
        const char *url;

        if (!item || item->type != JSON_OBJ) continue;
        type = json_get_str(item, "type", "");
        if (strcmp(type, "page") != 0) continue;

        wsurl = json_get_str(item, "webSocketDebuggerUrl", "");
        if (!wsurl[0]) continue;
        url = json_get_str(item, "url", "");

        if (!first_ws[0]) {
            snprintf(first_ws, sizeof(first_ws), "%s", wsurl);
        }
        if (prefer_url && prefer_url[0] && strstr(url, prefer_url)) {
            snprintf(match_ws, sizeof(match_ws), "%s", wsurl);
            break;
        }
    }

    json_free(v);

    if (match_ws[0]) {
        snprintf(out, cap, "%s", match_ws);
        return 0;
    }
    if (first_ws[0]) {
        snprintf(out, cap, "%s", first_ws);
        return 0;
    }
    return -1;
}

/* ============================ 连接 ============================ */

cdp_conn *cdp_connect_ws(const char *ws_url, char *err, size_t errcap) {
    cdp_conn *c;
    char host[256];
    char path[1024];
    int port = 80;
    const char *p;

    if (err && errcap) err[0] = '\0';
    if (!ws_url) {
        if (err) snprintf(err, errcap, "ws_url 为空");
        return NULL;
    }

    /* 解析 ws://host:port/path */
    if (strncmp(ws_url, "ws://", 5) != 0) {
        if (err) snprintf(err, errcap, "不支持的 WS URL: %s", ws_url);
        return NULL;
    }
    p = ws_url + 5;

    {
        const char *slash = strchr(p, '/');
        const char *colon;
        size_t hostlen;

        if (!slash) {
            if (err) snprintf(err, errcap, "WS URL 缺少路径");
            return NULL;
        }
        colon = memchr(p, ':', (size_t)(slash - p));
        if (colon) {
            hostlen = (size_t)(colon - p);
            port = atoi(colon + 1);
        } else {
            hostlen = (size_t)(slash - p);
        }
        if (hostlen >= sizeof(host)) hostlen = sizeof(host) - 1;
        memcpy(host, p, hostlen);
        host[hostlen] = '\0';
        snprintf(path, sizeof(path), "%s", slash);
    }

    c = (cdp_conn *)calloc(1, sizeof(*c));
    if (!c) {
        if (err) snprintf(err, errcap, "内存不足");
        return NULL;
    }
    c->next_id = 1;

    c->ws = wsc_connect(host, port, path, c->err, sizeof(c->err));
    if (!c->ws) {
        if (err) snprintf(err, errcap, "%s", c->err);
        free(c);
        return NULL;
    }

    return c;
}

cdp_conn *cdp_connect_page(int port, const char *prefer_url,
                           char *err, size_t errcap) {
    char wsurl[1024];

    if (cdp_pick_page_ws(port, prefer_url, wsurl, sizeof(wsurl)) != 0) {
        if (err) snprintf(err, errcap, "找不到可连接的页面 target");
        return NULL;
    }
    return cdp_connect_ws(wsurl, err, errcap);
}

void cdp_close(cdp_conn *c) {
    if (!c) return;
    if (c->ws) wsc_close(c->ws);
    free(c);
}

/* ============================ 调用 ============================ */

/*
 * 发命令并等响应。
 * json.c 没有泛型序列化, 所以返回整个响应原文 (malloc), 调用方自行解析。
 */
static char *cdp_call_raw(cdp_conn *c, const char *method, const char *params,
                          int timeout_ms) {
    json_writer w;
    char *msg;
    int my_id;
    int loops;

    if (!c || !c->ws) return NULL;

    my_id = c->next_id++;

    jw_init(&w, 512);
    jw_raw_lit(&w, "{\"id\":");
    jw_int(&w, my_id);
    jw_raw_lit(&w, ",\"method\":");
    jw_str(&w, method);
    jw_raw_lit(&w, ",\"params\":");
    if (params && params[0]) {
        jw_raw(&w, params, strlen(params));
    } else {
        jw_raw_lit(&w, "{}");
    }
    jw_raw_lit(&w, "}");

    if (w.oom || !w.buf) {
        jw_free(&w);
        set_err(c, "构造请求失败");
        return NULL;
    }

    msg = (char *)malloc(w.len + 1);
    if (!msg) { jw_free(&w); return NULL; }
    memcpy(msg, w.buf, w.len);
    msg[w.len] = '\0';
    jw_free(&w);

    if (wsc_send_text(c->ws, msg, strlen(msg)) != 0) {
        free(msg);
        set_err(c, "发送失败");
        return NULL;
    }
    free(msg);

    for (loops = 0; loops < 2000; loops++) {
        size_t rlen = 0;
        char *text = wsc_recv_text(c->ws, &rlen, timeout_ms);
        json_value *v;
        const json_value *idv;

        if (!text) {
            snprintf(c->err, sizeof(c->err), "等待响应失败: %s",
                     wsc_error(c->ws));
            return NULL;
        }

        v = json_parse(text, rlen, NULL, 0);
        if (!v) { free(text); continue; }

        idv = json_obj_get(v, "id");
        if (!idv || idv->type != JSON_NUM || (int)idv->u.num != my_id) {
            json_free(v);
            free(text);
            continue;
        }

        {
            const json_value *errorv = json_obj_get(v, "error");
            if (errorv && errorv->type == JSON_OBJ) {
                const char *em = json_get_str(errorv, "message", "CDP 错误");
                snprintf(c->err, sizeof(c->err), "%s", em);
                json_free(v);
                free(text);
                return NULL;
            }
        }

        json_free(v);
        return text;
    }

    set_err(c, "等待响应超时");
    return NULL;
}

/* 执行 JS, 返回 result.value 的字符串 (malloc) */
char *cdp_eval(cdp_conn *c, const char *expr, int timeout_ms) {
    json_writer w;
    char *raw;
    json_value *v;
    char *out = NULL;

    if (!c || !expr) return NULL;

    jw_init(&w, strlen(expr) * 2 + 256);
    jw_raw_lit(&w, "{\"expression\":");
    jw_str(&w, expr);
    jw_raw(&w, ",\"returnByValue\":true,\"awaitPromise\":true,"
               "\"userGesture\":true}", 63);
    if (w.oom || !w.buf) { jw_free(&w); return NULL; }

    raw = cdp_call_raw(c, "Runtime.evaluate", w.buf, timeout_ms);
    jw_free(&w);
    if (!raw) return NULL;

    v = json_parse(raw, strlen(raw), NULL, 0);
    free(raw);
    if (!v) return NULL;

    {
        const json_value *res = json_obj_get(v, "result");
        const json_value *exc = res ? json_obj_get(res, "exceptionDetails")
                                    : NULL;

        if (exc && exc->type == JSON_OBJ) {
            const json_value *txt = json_obj_get(exc, "text");
            snprintf(c->err, sizeof(c->err), "JS 异常: %s",
                     (txt && txt->type == JSON_STR) ? txt->u.str.ptr : "未知");
            json_free(v);
            return NULL;
        }

        if (res && res->type == JSON_OBJ) {
            const json_value *rv = json_obj_get(res, "result");
            if (rv && rv->type == JSON_OBJ) {
                const json_value *val = json_obj_get(rv, "value");
                if (val && val->type == JSON_STR) {
                    out = (char *)malloc(val->u.str.len + 1);
                    if (out) {
                        memcpy(out, val->u.str.ptr, val->u.str.len);
                        out[val->u.str.len] = '\0';
                    }
                } else if (val && val->type == JSON_BOOL) {
                    out = strdup(val->u.boolean ? "true" : "false");
                } else if (val && val->type == JSON_NUM) {
                    char nb[64];
                    snprintf(nb, sizeof(nb), "%g", val->u.num);
                    out = strdup(nb);
                }
            }
        }
    }

    json_free(v);
    return out;
}

char *cdp_call(cdp_conn *c, const char *method, const char *params,
               int timeout_ms) {
    char *raw = cdp_call_raw(c, method, params, timeout_ms);
    if (!raw) return NULL;
    return raw;
}

char *cdp_eval_string(cdp_conn *c, const char *expr, int timeout_ms) {
    return cdp_eval(c, expr, timeout_ms);
}

int cdp_set_files(cdp_conn *c, const char *selector, const char *files,
                  char *err, size_t errcap) {
    (void)c; (void)selector; (void)files;
    if (err && errcap) snprintf(err, errcap, "set_files 暂未实现");
    return -1;
}

int cdp_navigate(cdp_conn *c, const char *url, int timeout_ms) {
    json_writer w;
    char *raw;
    int ok = -1;

    if (!c || !url) return -1;

    jw_init(&w, 512);
    jw_raw_lit(&w, "{\"url\":");
    jw_str(&w, url);
    jw_raw_lit(&w, "}");

    if (!w.oom && w.buf) {
        raw = cdp_call_raw(c, "Page.navigate", w.buf, timeout_ms);
        if (raw) { ok = 0; free(raw); }
    }
    jw_free(&w);
    return ok;
}

/* ============================ DeepSeek 页面 ============================ */

/* 选择器与 py/cdp.py 保持一致, DeepSeek 改版时优先改这里 */
static const char *JS_PAGE_READY =
    "(()=>{const s=['textarea#chat-input','textarea[placeholder]',"
    "'div[contenteditable=\"true\"]','textarea'];"
    "for(const q of s){const e=document.querySelector(q);"
    "if(e&&e.offsetParent!==null)return 'yes';}return 'no';})()";

/* 当前地址, 用于区分"停在登录页"和"页面没加载出来" */
static const char *JS_CURRENT_URL = "location.href";

/* 是否停在登录页 */
static const char *JS_IS_SIGNIN =
    "(()=>{const h=location.href||'';"
    "if(h.indexOf('sign_in')>=0||h.indexOf('signin')>=0)return 'yes';"
    "const t=document.body?document.body.innerText:'';"
    "if(t&&(t.indexOf('登录')>=0||t.indexOf('Sign in')>=0)&&"
    "t.indexOf('发送消息')<0)return 'yes';"
    "return 'no';})()";

/*
 * 是否正在生成。
 *
 * 不能只依赖按钮选择器: DeepSeek 用的是自定义设计系统 (ds-button),
 * aria-label 和 class 都会随版本变, 命中率不稳。
 * 这里同时看三个信号, 任一成立即认为在生成:
 *   1. 存在停止类按钮
 *   2. 回复容器带 typing / streaming 标记 (DeepSeek 实际用法)
 *   3. 页面底部有光标闪烁元素
 * 宁可多判一次"在生成", 也不要漏判导致提前取到半截内容。
 */
static const char *JS_IS_GENERATING =
    "(()=>{"
    "const sels=['[aria-label*=\"停止\"]','[aria-label*=\"Stop\"]',"
    "'div[class*=\"stop\"]','button[class*=\"stop\"]',"
    "'[data-testid*=\"stop\"]'];"
    "for(const q of sels){const n=document.querySelectorAll(q);"
    "for(const e of n){if(e.offsetParent!==null)return 'yes';}}"
    /* DeepSeek 在生成时给容器加状态类 */
    "const stateSels=['[class*=\"streaming\"]','[class*=\"typing\"]',"
    "'[class*=\"generating\"]','[class*=\"loading\"]'];"
    "for(const q of stateSels){const n=document.querySelectorAll(q);"
    "for(const e of n){if(e.offsetParent===null)continue;"
    "const c=(e.className||'').toString();"
    /* 排除明显的静态误判 */
    "if(/loading|streaming|typing|generating/i.test(c))return 'yes';}}"
    "return 'no';})()";

/*
 * 取"最后一条助手回复"的文本。
 *
 * DeepSeek 的前端结构不稳定: ds-markdown 容器在改版后可能不存在,
 * 虚拟列表 (.ds-virtual-list-visible-items) 也可能为空 —— 此时
 * 回复正文仍会挂在某个没有特征 class 的 div 上。
 * 之前只认 ds-markdown, 结果"浏览器里明明有回复，客户端却说没有"。
 *
 * 这里做三级回退, 从精确到宽泛:
 *   1. 虚拟列表里的最后一条消息 (结构正常时最准)
 *   2. ds-markdown 容器 (老结构)
 *   3. 全文扫描: 在 body 里找文本长度最大的叶子块
 * 第 3 级不做精确区分用户/AI, 由调用方用"排除用户输入"来兜底。
 */
static const char *JS_GET_LAST_REPLY =
    "(()=>{"
    "const trim=s=>(s||'').replace(/^\\s+|\\s+$/g,'');"
    /* 1) 虚拟列表 */
    "const vl=document.querySelector('.ds-virtual-list-visible-items')"
    "||document.querySelector('[class*=\"virtual-list-visible\"]');"
    "if(vl){"
    "for(let i=vl.children.length-1;i>=0;i--){"
    "const t=trim(vl.children[i].innerText);"
    "if(t)return t;}}"
    /* 2) ds-markdown */
    "const md=document.querySelectorAll('div[class*=\"ds-markdown\"]');"
    "if(md.length){"
    "for(let i=md.length-1;i>=0;i--){"
    "const t=trim(md[i].innerText);"
    "if(t)return t;}}"
    /* 3) 全文扫描: 只在主对话区找文本量最大的叶子块 */
    "let best='';let bestLen=0;"
    "const skip=/^(SCRIPT|STYLE|HEAD|NOSCRIPT|NAV|ASIDE|BUTTON|TEXTAREA)$/;"
    /* 历史会话列表通常在侧边栏, 必须排除, 否则会把旧对话当成本轮回复 */
    "const sidebarSel='nav,aside,[class*=\"sidebar\"],[class*=\"history\"],"
    "[class*=\"sider\"]';"
    "document.querySelectorAll('div,section,article,p,pre,li').forEach(function(e){"
    "if(skip.test(e.tagName))return;"
    "if(e.closest('script,style,head,noscript'))return;"
    "if(e.closest(sidebarSel))return;"
    "if(e.children.length>3)return;"
    "const t=trim(e.innerText);"
    "if(!t||t.length<2)return;"
    "if(/^(深度思考|联网搜索|复制|重新生成|点赞|踩|分享)$/.test(t))return;"
    "if(t.length>bestLen){bestLen=t.length;best=t;}"
    "});"
    "return best;})()";

/*
 * 当前对话里的消息条数。
 * 结构正常时用虚拟列表; 否则退回到"按段落粗估", 只要不为 0 即可,
 * 调用方主要靠文本基线比对, 条数只是辅助信号。
 */
static const char *JS_MESSAGE_COUNT =
    "(()=>{"
    "const vl=document.querySelector('.ds-virtual-list-visible-items')"
    "||document.querySelector('[class*=\"virtual-list-visible\"]');"
    "if(vl&&vl.children.length)return String(vl.children.length);"
    "const md=document.querySelectorAll('div[class*=\"ds-markdown\"]');"
    "if(md.length)return String(md.length);"
    "return '0';})()";

/*
 * 发送按钮。
 *
 * DeepSeek 用的是自定义设计系统 (ds-button ds-button--primary ...),
 * 没有 class="send" 也没有 aria-label。
 * 之前按 role=button + aria-disabled=false 匹配, 命中的是页面其它按钮,
 * 表现就是"点了没反应, 文字还留在输入框里"。
 *
 * 策略: 从输入框出发向上找容器, 在容器内找 primary/filled 样式且
 * 不是禁用态的按钮。找不到再退回回车提交。
 */
static const char *JS_CLICK_SEND =
    "(()=>{"
    "const ta=document.querySelector("
    "'textarea[placeholder],textarea,div[contenteditable=\"true\"]');"
    "if(!ta)return 'no';"
    "function usable(e){"
    "if(e.offsetParent===null)return false;"
    "if(e.getAttribute('aria-disabled')==='true')return false;"
    "if(e.disabled)return false;"
    "return true;}"
    /* 优先: 显式发送语义 */
    "const named=['[aria-label*=\"发送\"]','[aria-label*=\"Send\"]',"
    "'[data-testid*=\"send\"]','div[class*=\"send\"]','button[class*=\"send\"]'];"
    "for(const q of named){const n=document.querySelectorAll(q);"
    "for(const e of n){if(!usable(e))continue;e.click();return 'ok';}}"
    /* 其次: 输入框附近的主按钮 (DeepSeek 实际结构) */
    "let box=ta.parentElement;"
    "for(let d=0;d<7&&box;d++,box=box.parentElement){"
    "const bs=box.querySelectorAll('div[role=\"button\"],button');"
    "for(const b of bs){"
    "if(!usable(b))continue;"
    "const c=(b.className||'').toString();"
    "if(c.indexOf('primary')>=0||c.indexOf('filled')>=0){"
    "b.click();return 'ok';}}}"
    /* 兜底: 回车 */
    "ta.focus();['keydown','keypress','keyup'].forEach(t=>"
    "ta.dispatchEvent(new KeyboardEvent(t,{key:'Enter',code:'Enter',"
    "keyCode:13,which:13,bubbles:true})));"
    "return 'enter';})()";

static const char *JS_CLICK_STOP =
    "(()=>{const s=['[aria-label*=\"停止\"]','[aria-label*=\"Stop\"]',"
    "'div[class*=\"stop\"]','button[class*=\"stop\"]'];"
    "for(const q of s){const n=document.querySelectorAll(q);"
    "for(const e of n){if(e.offsetParent===null)continue;"
    "e.click();return 'ok';}}return 'no';})()";

int cdp_page_ready(cdp_conn *c) {
    char *r = cdp_eval(c, JS_PAGE_READY, 10000);
    int ok = (r && strcmp(r, "yes") == 0);
    free(r);
    return ok;
}

int cdp_is_signin_page(cdp_conn *c) {
    char *r = cdp_eval(c, JS_IS_SIGNIN, 10000);
    int ok = (r && strcmp(r, "yes") == 0);
    free(r);
    return ok;
}

char *cdp_current_url(cdp_conn *c) {
    return cdp_eval(c, JS_CURRENT_URL, 10000);
}

int cdp_is_generating(cdp_conn *c) {
    char *r = cdp_eval(c, JS_IS_GENERATING, 10000);
    int ok = (r && strcmp(r, "yes") == 0);
    free(r);
    return ok;
}

char *cdp_get_last_reply(cdp_conn *c) {
    return cdp_eval(c, JS_GET_LAST_REPLY, 20000);
}

int cdp_reply_count(cdp_conn *c) {
    char *r = cdp_eval(c, JS_MESSAGE_COUNT, 10000);
    int n = -1;
    if (r) {
        n = atoi(r);
        free(r);
    }
    return n;
}

int cdp_fill_input(cdp_conn *c, const char *text, char *err, size_t errcap) {
    static const char *TAIL =
        ";const s=['textarea#chat-input','textarea[placeholder]',"
        "'div[contenteditable=\"true\"]','textarea'];"
        "let el=null;for(const q of s){const e=document.querySelector(q);"
        "if(e&&e.offsetParent!==null){el=e;break;}}"
        "if(!el)return 'nofield';"
        "el.focus();"
        "if(el.tagName==='TEXTAREA'){"
        "const set=Object.getOwnPropertyDescriptor("
        "window.HTMLTextAreaElement.prototype,'value').set;"
        "set.call(el,T);}else{el.textContent=T;}"
        "el.dispatchEvent(new Event('input',{bubbles:true}));"
        "el.dispatchEvent(new Event('change',{bubbles:true}));"
        "return 'ok';})()";
    json_writer w;
    char *r;
    int ok;

    if (err && errcap) err[0] = '\0';
    if (!c || !text) return -1;

    jw_init(&w, strlen(text) * 2 + strlen(TAIL) + 64);
    jw_raw_lit(&w, "(()=>{const T=");
    jw_str(&w, text);
    jw_raw(&w, TAIL, strlen(TAIL));

    if (w.oom || !w.buf) {
        jw_free(&w);
        if (err) snprintf(err, errcap, "构造脚本失败");
        return -1;
    }

    r = cdp_eval(c, w.buf, 30000);
    jw_free(&w);

    ok = (r && strcmp(r, "ok") == 0);
    if (!ok && err && errcap) {
        snprintf(err, errcap, "%s", r ? "页面里找不到输入框" : c->err);
    }
    free(r);
    return ok ? 0 : -1;
}

int cdp_click_send(cdp_conn *c, char *err, size_t errcap) {
    char *r;
    int ok;

    if (err && errcap) err[0] = '\0';
    r = cdp_eval(c, JS_CLICK_SEND, 30000);
    ok = (r && strcmp(r, "no") != 0);
    if (!ok && err && errcap) {
        snprintf(err, errcap, "找不到发送按钮");
    }
    free(r);
    return ok ? 0 : -1;
}

int cdp_click_stop(cdp_conn *c) {
    char *r = cdp_eval(c, JS_CLICK_STOP, 15000);
    int ok = (r && strcmp(r, "ok") == 0);
    free(r);
    return ok;
}
