/*
 * Copyright (C) 2026  zc113j  (GPL-3.0, see LICENSE)
 * askai_core.c - askai C 内核主入口
 *
 * 统一协议:
 *   请求: {"cmd":"<命令>","args":{...}}
 *   成功: {"ok":true,"data":<任意>}
 *   失败: {"ok":false,"error":"..."}
 *
 * 命令一览:
 *   ping            - 健康检查, 返回版本/位数
 *   version         - 返回版本字符串
 *   run_ps          - 执行 PowerShell
 *   kill_ps         - 杀死 powershell 进程
 *   screenshot      - 全屏/区域截图
 *   dir_diff        - 目录比对
 *   list_tree       - 目录树列举
 *   cfg_get         - 读 ini
 *   cfg_set         - 写 ini
 *   write_file      - 写文件 (UTF-8 文本或 base64 二进制)
 *   read_file       - 读文件
 *   zip_dir         - 目录打包为 zip
 *   screen_info     - 屏幕/鼠标信息
 */
#include "askai_core.h"
#include "json.h"
#include "proc.h"
#if ASKAI_HAS_SCREENSHOT
#  include "screenshot.h"
#endif
#include "dirdiff.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ASKAI_OS_WINDOWS
#  include <windows.h>
#else
#  include <pthread.h>
#  include <unistd.h>
#endif

/* 版本号由 CMake 从 VERSION 文件注入, 这里只做兜底 */
#ifndef ASKAI_VERSION_STR
#  define ASKAI_VERSION_STR "0.0.0-unknown"
#endif

/* 字符串字面量长度 (不含结尾 NUL), 避免手写魔法数字导致 JSON 被截断 */
#define LIT(s) (sizeof(s) - 1u)

/* 全局结果缓冲 + 互斥, ctypes 侧拿到的指针在此 */
static char  *g_result = NULL;
static size_t g_result_cap = 0;

#ifdef ASKAI_OS_WINDOWS
static CRITICAL_SECTION g_lock;
static LONG   g_lock_inited = 0;

static void ensure_lock(void) {
    if (InterlockedCompareExchange(&g_lock_inited, 1, 0) == 0) {
        InitializeCriticalSection(&g_lock);
        g_lock_inited = 2;
    } else {
        while (InterlockedCompareExchange(&g_lock_inited, 2, 2) != 2) {
            Sleep(1);
        }
    }
}
#  define LOCK()   EnterCriticalSection(&g_lock)
#  define UNLOCK() LeaveCriticalSection(&g_lock)
#else
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static void ensure_lock(void) { /* 静态初始化, 无需额外动作 */ }
#  define LOCK()   pthread_mutex_lock(&g_lock)
#  define UNLOCK() pthread_mutex_unlock(&g_lock)
#endif

/* 默认不显示窗口: Windows 是 SW_HIDE, 其它平台此值被忽略 */
#ifndef ASKAI_SHOW_HIDE
#  define ASKAI_SHOW_HIDE 0
#endif

/* 路径缓冲长度: 不直接用 Win32 的 ASKAI_PATH_MAX, 保证跨平台 */
#ifndef ASKAI_PATH_MAX
#  define ASKAI_PATH_MAX 1024
#endif

/* 把 writer 的内容交给 g_result */
static const char *publish(json_writer *w) {
    ensure_lock();
    LOCK();
    if (w->oom || !w->buf) {
        static const char fallback[] =
            "{\"ok\":false,\"error\":\"out of memory building response\"}";
        free(g_result);
        g_result_cap = sizeof(fallback);
        g_result = (char *)malloc(g_result_cap);
        if (g_result) memcpy(g_result, fallback, sizeof(fallback));
        UNLOCK();
        jw_free(w);
        return g_result ? g_result : fallback;
    }
    free(g_result);
    g_result = w->buf;          /* 接管所有权 */
    g_result_cap = w->cap;
    w->buf = NULL;
    UNLOCK();
    jw_free(w);
    return g_result;
}

static const char *err_response(const char *msg) {
    json_writer w;
    jw_init(&w, 256);
    jw_raw(&w, "{\"ok\":false,\"error\":", LIT("{\"ok\":false,\"error\":"));
    jw_str(&w, msg ? msg : "unknown error");
    jw_raw(&w, "}", LIT("}"));
    return publish(&w);
}

/* 打开数据段 */
static void open_ok(json_writer *w) {
    jw_raw(w, "{\"ok\":true,\"data\":", LIT("{\"ok\":true,\"data\":"));
}
static void close_ok(json_writer *w) {
    jw_raw(w, "}", LIT("}"));
}

/* ============================ 各命令实现 ============================ */

static const char *cmd_ping(const json_value *args) {
    json_writer w;
    (void)args;
    jw_init(&w, 512);
    open_ok(&w);
    jw_raw(&w, "{\"name\":\"askai core\",\"version\":", LIT("{\"name\":\"askai core\",\"version\":"));
    jw_str(&w, ASKAI_VERSION_STR);
    jw_raw(&w, ",\"arch\":", LIT(",\"arch\":"));
    jw_str(&w, sizeof(void *) == 8 ? "x64" : "x86");
    jw_raw(&w, ",\"ps_dir\":", LIT(",\"ps_dir\":"));
    jw_str(&w, proc_temp_dir());
    jw_raw(&w, "}", LIT("}"));
    close_ok(&w);
    return publish(&w);
}

static const char *cmd_run_ps(const json_value *args) {
    const char *script;
    const char *workdir;
    const char *out_file;
    int timeout_ms, show_window;
    ea_proc_result r;
    json_writer w;
    char err[512];

    script     = json_get_str(args, "script", NULL);
    workdir    = json_get_str(args, "workdir", NULL);
    out_file   = json_get_str(args, "out_file", NULL);
    timeout_ms = json_get_int(args, "timeout_ms", 120000);
    show_window= json_get_int(args, "show_window", ASKAI_SHOW_HIDE);

    if (!script) return err_response("run_ps: missing 'script'");

    memset(&r, 0, sizeof(r));
    if (proc_run_script(script, workdir, timeout_ms, show_window,
                        out_file, &r) != 0 && !r.launched) {
        err[0] = '\0';
        snprintf(err, sizeof(err), "launch failed: %s",
                    r.stderr_text ? r.stderr_text : "?");
        ea_proc_result_free(&r);
        return err_response(err);
    }

    jw_init(&w, 4096);
    open_ok(&w);
    jw_raw(&w, "{\"exit_code\":", LIT("{\"exit_code\":"));
    jw_int(&w, r.exit_code);
    jw_raw(&w, ",\"pid\":", LIT(",\"pid\":"));
    jw_int(&w, (long long)r.pid);
    jw_raw(&w, ",\"timed_out\":", LIT(",\"timed_out\":"));
    jw_bool(&w, r.timed_out);
    jw_raw(&w, ",\"stdout\":", LIT(",\"stdout\":"));
    jw_strn(&w, r.stdout_text ? r.stdout_text : "", r.stdout_len);
    jw_raw(&w, ",\"stdout_len\":", LIT(",\"stdout_len\":"));
    jw_int(&w, (long long)r.stdout_len);
    jw_raw(&w, "}", LIT("}"));
    close_ok(&w);

    ea_proc_result_free(&r);
    return publish(&w);
}

static const char *cmd_kill_ps(const json_value *args) {
    const char *name = json_get_str(args, "name", "powershell");
    int pid = json_get_int(args, "pid", 0);
    int killed;
    json_writer w;

    if (pid > 0) {
        killed = proc_kill_shell((ea_pid_t)pid) ? 1 : 0;
    } else {
        char exe[128];
        snprintf(exe, sizeof(exe), "%s.exe", name ? name : "powershell");
        killed = proc_kill_by_name(exe);
    }

    jw_init(&w, 128);
    open_ok(&w);
    jw_raw(&w, "{\"killed\":", LIT("{\"killed\":"));
    jw_int(&w, killed);
    jw_raw(&w, "}", LIT("}"));
    close_ok(&w);
    return publish(&w);
}

static const char *cmd_screenshot(const json_value *args) {
    const char *path = json_get_str(args, "path", NULL);
    int quality = json_get_int(args, "quality", 85);
    int x = json_get_int(args, "x", 0);
    int y = json_get_int(args, "y", 0);
    int w_ = json_get_int(args, "w", 0);
    int h_ = json_get_int(args, "h", 0);
    char err[512];
    char fallback[ASKAI_PATH_MAX];
    json_writer w;

    if (!path || !*path) {
        snprintf(fallback, ASKAI_PATH_MAX, "%s\\screenshot.jpg",
                    proc_temp_dir());
        path = fallback;
    }

#if !ASKAI_HAS_SCREENSHOT
    (void)x; (void)y; (void)w_; (void)h_; (void)quality;
    return err_response("screenshot not available on this platform "
                        "(Linux headless build)");
#else
    err[0] = '\0';
    if (screenshot_save_rect(path, x, y, w_, h_, quality, err, sizeof(err)) != 0) {
        return err_response(err[0] ? err : "screenshot failed");
    }
#endif

    jw_init(&w, 512);
    open_ok(&w);
    jw_raw(&w, "{\"path\":", LIT("{\"path\":"));
    jw_str(&w, path);
    jw_raw(&w, "}", LIT("}"));
    close_ok(&w);
    return publish(&w);
}

/* 把一段裸 JSON 包成 {"ok":true,"data":<json>} 后发布 (接管 raw 所有权) */
static const char *publish_wrapped(char *raw) {
    json_writer w;
    const char *res;

    if (!raw) return err_response("internal: null payload");

    jw_init(&w, strlen(raw) + 64);
    open_ok(&w);
    jw_cstr(&w, raw);
    close_ok(&w);
    free(raw);

    res = publish(&w);
    return res;
}

static const char *cmd_dir_diff(const json_value *args) {
    const char *old_dir = json_get_str(args, "old_dir", NULL);
    const char *new_dir = json_get_str(args, "new_dir", NULL);
    int max_entries = json_get_int(args, "max_entries", 0);
    char *out = NULL;
    char err[512];

    if (!old_dir || !new_dir) return err_response("dir_diff: need old_dir & new_dir");

    err[0] = '\0';
    if (dirdiff_compare(old_dir, new_dir, max_entries, &out, err, sizeof(err)) != 0) {
        free(out);
        return err_response(err[0] ? err : "dir_diff failed");
    }
    return publish_wrapped(out);
}

static const char *cmd_list_tree(const json_value *args) {
    const char *dir = json_get_str(args, "dir", NULL);
    int max_depth = json_get_int(args, "max_depth", 0);
    int max_entries = json_get_int(args, "max_entries", 20000);
    char *out = NULL;
    char err[512];

    if (!dir) return err_response("list_tree: need dir");

    err[0] = '\0';
    if (dirdiff_list_tree(dir, max_depth, max_entries, &out, err, sizeof(err)) != 0) {
        free(out);
        return err_response(err[0] ? err : "list_tree failed");
    }
    return publish_wrapped(out);
}

/* ============================ INI 读写 ============================ */
/*
 * Windows 直接用系统 API (行为和旧版一致)。
 * 其它平台用下面的简易实现: 只支持 [section] + key=value,
 * 够 cfg_get / cfg_set 用。
 */
#ifdef ASKAI_OS_WINDOWS

static void cfg_read(const char *sec, const char *key, const char *def,
                     char *buf, size_t cap, const char *ini) {
    GetPrivateProfileStringA(sec, key, def ? def : "", buf,
                             (DWORD)cap, ini);
}

static int cfg_write(const char *sec, const char *key,
                     const char *val, const char *ini) {
    BOOL ok = WritePrivateProfileStringA(sec, key, val ? val : "", ini);
    return ok ? 1 : 0;
}

#else

/* 去首尾空白, 返回新起点, 并截断尾部 */
static char *trim_ws(char *s) {
    char *e;
    while (*s == ' ' || *s == '\t') s++;
    e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' ||
                     e[-1] == '\r' || e[-1] == '\n')) {
        *--e = '\0';
    }
    return s;
}

static void cfg_read(const char *sec, const char *key, const char *def,
                     char *buf, size_t cap, const char *ini) {
    FILE *f;
    char line[4096];
    int in_sec = 0;
    int found = 0;

    if (cap == 0) return;
    snprintf(buf, cap, "%s", def ? def : "");

    f = fopen(ini, "rb");
    if (!f) return;

    while (fgets(line, sizeof(line), f)) {
        char *t = trim_ws(line);
        if (*t == '\0' || *t == ';' || *t == '#') continue;
        if (*t == '[') {
            char *rb = strchr(t, ']');
            if (rb) {
                *rb = '\0';
                in_sec = (strcmp(trim_ws(t + 1), sec) == 0);
            }
            continue;
        }
        if (!in_sec) continue;
        {
            char *eq = strchr(t, '=');
            if (eq) {
                char *k;
                *eq = '\0';
                k = trim_ws(t);
                if (strcmp(k, key) == 0) {
                    snprintf(buf, cap, "%s", trim_ws(eq + 1));
                    found = 1;
                    break;
                }
            }
        }
    }
    fclose(f);
    (void)found;
}

static int cfg_write(const char *sec, const char *key,
                     const char *val, const char *ini) {
    FILE *f;
    char line[4096];
    char *content = NULL;
    size_t cap = 0, len = 0;
    char *p;
    int in_sec = 0, written = 0, sec_found = 0;
    char newsec[512];

    if (!sec || !key || !ini) return 0;

    /* 全部读进内存 */
    f = fopen(ini, "rb");
    if (f) {
        size_t n;
        cap = 8192;
        content = (char *)malloc(cap);
        if (!content) { fclose(f); return 0; }
        while ((n = fread(content + len, 1, cap - len - 1, f)) > 0) {
            len += n;
            if (len + 1 >= cap) {
                char *nb;
                cap *= 2;
                nb = (char *)realloc(content, cap);
                if (!nb) { free(content); fclose(f); return 0; }
                content = nb;
            }
        }
        fclose(f);
        content[len] = '\0';
    } else {
        content = (char *)malloc(1);
        if (!content) return 0;
        content[0] = '\0';
    }

    f = fopen(ini, "wb");
    if (!f) { free(content); return 0; }

    snprintf(newsec, sizeof(newsec), "[%s]", sec);

    p = content;
    while (*p) {
        char *nl = strchr(p, '\n');
        size_t ll = nl ? (size_t)(nl - p) : strlen(p);
        char save = p[ll];
        p[ll] = '\0';

        if (p[0] == '[') {
            if (in_sec && !written) {
                fprintf(f, "%s=%s\n", key, val ? val : "");
                written = 1;
            }
            {
                char tmp[512];
                snprintf(tmp, sizeof(tmp), "%s", p);
                {
                    char *rb = strchr(tmp, ']');
                    if (rb) *rb = '\0';
                    in_sec = (strcmp(trim_ws(tmp + 1), sec) == 0);
                    if (in_sec) sec_found = 1;
                }
            }
        } else if (in_sec && !written) {
            char tmp[4096];
            snprintf(tmp, sizeof(tmp), "%s", p);
            {
                char *eq = strchr(tmp, '=');
                if (eq) {
                    *eq = '\0';
                    if (strcmp(trim_ws(tmp), key) == 0) {
                        fprintf(f, "%s=%s\n", key, val ? val : "");
                        written = 1;
                        p[ll] = save;
                        p += ll;
                        if (*p == '\n') p++;
                        continue;
                    }
                }
            }
        }

        fprintf(f, "%s\n", p);
        p[ll] = save;
        p += ll;
        if (*p == '\n') p++;
    }

    if (!written) {
        if (!sec_found) fprintf(f, "%s\n", newsec);
        fprintf(f, "%s=%s\n", key, val ? val : "");
    }

    fclose(f);
    free(content);
    return 1;
}

#endif /* ASKAI_OS_WINDOWS */

static const char *cmd_cfg_get(const json_value *args) {
    const char *ini = json_get_str(args, "ini", NULL);
    const char *sec = json_get_str(args, "section", NULL);
    const char *key = json_get_str(args, "key", NULL);
    const char *def = json_get_str(args, "default", "");
    char buf[8192];
    json_writer w;

    if (!ini || !sec || !key) return err_response("cfg_get: need ini/section/key");

    buf[0] = '\0';
    cfg_read(sec, key, def, buf, sizeof(buf), ini);

    jw_init(&w, 1024);
    open_ok(&w);
    jw_raw(&w, "{\"value\":", LIT("{\"value\":"));
    jw_str(&w, buf);
    jw_raw(&w, "}", LIT("}"));
    close_ok(&w);
    return publish(&w);
}

static const char *cmd_cfg_set(const json_value *args) {
    const char *ini = json_get_str(args, "ini", NULL);
    const char *sec = json_get_str(args, "section", NULL);
    const char *key = json_get_str(args, "key", NULL);
    const char *val = json_get_str(args, "value", "");
    json_writer w;
    int ok;

    if (!ini || !sec || !key) return err_response("cfg_set: need ini/section/key");

    ok = cfg_write(sec, key, val ? val : "", ini);

    jw_init(&w, 128);
    open_ok(&w);
    jw_raw(&w, "{\"written\":", LIT("{\"written\":"));
    jw_bool(&w, ok ? 1 : 0);
    jw_raw(&w, "}", LIT("}"));
    close_ok(&w);
    return publish(&w);
}

static const char *cmd_write_file(const json_value *args) {
    const char *path = json_get_str(args, "path", NULL);
    const char *text = json_get_str(args, "text", NULL);
    const char *b64  = json_get_str(args, "base64", NULL);
    FILE *f;
    json_writer w;
    size_t written = 0;

    if (!path) return err_response("write_file: need path");
    if (!text && !b64) return err_response("write_file: need text or base64");

    f = fopen(path, "wb");
    if (!f) return err_response("write_file: cannot open for writing");

    if (text) {
        size_t n = strlen(text);
        written = fwrite(text, 1, n, f);
        (void)written;
    } else {
        /* 简易 base64 解码 */
        static int rev[256];
        static int rev_inited = 0;
        const char *p = b64;
        unsigned acc = 0;
        int nbits = 0;
        if (!rev_inited) {
            int i;
            for (i = 0; i < 256; i++) rev[i] = -1;
            for (i = 'A'; i <= 'Z'; i++) rev[i] = i - 'A';
            for (i = 'a'; i <= 'z'; i++) rev[i] = i - 'a' + 26;
            for (i = '0'; i <= '9'; i++) rev[i] = i - '0' + 52;
            rev[(int)'+'] = 62;
            rev[(int)'/'] = 63;
            rev_inited = 1;
        }
        while (*p) {
            int v = rev[(unsigned char)*p];
            p++;
            if (v < 0) continue;   /* 跳过 '=' 和空白 */
            acc = (acc << 6) | (unsigned)v;
            nbits += 6;
            if (nbits >= 8) {
                unsigned char byte;
                nbits -= 8;
                byte = (unsigned char)((acc >> nbits) & 0xFF);
                fputc(byte, f);
                written++;
            }
        }
    }
    fclose(f);

    jw_init(&w, 256);
    open_ok(&w);
    jw_raw(&w, "{\"bytes\":", LIT("{\"bytes\":"));
    jw_int(&w, (long long)written);
    jw_raw(&w, "}", LIT("}"));
    close_ok(&w);
    return publish(&w);
}

static const char *cmd_read_file(const json_value *args) {
    const char *path = json_get_str(args, "path", NULL);
    int max_bytes = json_get_int(args, "max_bytes", 8 * 1024 * 1024);
    FILE *f;
    char *buf;
    size_t n;
    json_writer w;

    if (!path) return err_response("read_file: need path");
    f = fopen(path, "rb");
    if (!f) return err_response("read_file: cannot open");

    buf = (char *)malloc((size_t)max_bytes + 1);
    if (!buf) { fclose(f); return err_response("read_file: oom"); }
    n = fread(buf, 1, (size_t)max_bytes, f);
    fclose(f);
    buf[n] = '\0';

    /* 源文件可能是 GBK(易语言/PowerShell 常见), 但已是 UTF-8 时不能再转。
     * 判据: 整段能按 UTF-8 严格解码就原样保留, 否则按 GBK 转换。 */
    if (!json_is_valid_utf8(buf, n)) {
        size_t utf8_len = 0;
        char *converted = gbk_to_utf8(buf, n, &utf8_len);
        if (converted) {
            free(buf);
            buf = converted;
            n = utf8_len;
        }
    }

    jw_init(&w, n + 1024);
    open_ok(&w);
    jw_raw(&w, "{\"size\":", LIT("{\"size\":"));
    jw_int(&w, (long long)n);
    jw_raw(&w, ",\"text\":", LIT(",\"text\":"));
    jw_strn(&w, buf, n);
    jw_raw(&w, "}", LIT("}"));
    close_ok(&w);
    free(buf);
    return publish(&w);
}

static const char *cmd_screen_info(const json_value *args) {
    json_writer w;
    (void)args;

    jw_init(&w, 512);
    open_ok(&w);

#ifdef ASKAI_OS_WINDOWS
    {
        POINT pt;
        GetCursorPos(&pt);
        jw_raw(&w, "{\"virtual_x\":", LIT("{\"virtual_x\":"));
        jw_int(&w, GetSystemMetrics(SM_XVIRTUALSCREEN));
        jw_raw(&w, ",\"virtual_y\":", LIT(",\"virtual_y\":"));
        jw_int(&w, GetSystemMetrics(SM_YVIRTUALSCREEN));
        jw_raw(&w, ",\"virtual_w\":", LIT(",\"virtual_w\":"));
        jw_int(&w, GetSystemMetrics(SM_CXVIRTUALSCREEN));
        jw_raw(&w, ",\"virtual_h\":", LIT(",\"virtual_h\":"));
        jw_int(&w, GetSystemMetrics(SM_CYVIRTUALSCREEN));
        jw_raw(&w, ",\"primary_w\":", LIT(",\"primary_w\":"));
        jw_int(&w, GetSystemMetrics(SM_CXSCREEN));
        jw_raw(&w, ",\"primary_h\":", LIT(",\"primary_h\":"));
        jw_int(&w, GetSystemMetrics(SM_CYSCREEN));
        jw_raw(&w, ",\"monitors\":", LIT(",\"monitors\":"));
        jw_int(&w, GetSystemMetrics(SM_CMONITORS));
        jw_raw(&w, ",\"mouse_x\":", LIT(",\"mouse_x\":"));
        jw_int(&w, pt.x);
        jw_raw(&w, ",\"mouse_y\":", LIT(",\"mouse_y\":"));
        jw_int(&w, pt.y);
        jw_raw(&w, ",\"headless\":false", LIT(",\"headless\":false"));
    }
#else
    /* Linux 无头构建: 没有屏幕概念, 明确告知调用方 */
    jw_raw(&w, "{\"virtual_x\":0", LIT("{\"virtual_x\":0"));
    jw_raw(&w, ",\"virtual_y\":0", LIT(",\"virtual_y\":0"));
    jw_raw(&w, ",\"virtual_w\":0", LIT(",\"virtual_w\":0"));
    jw_raw(&w, ",\"virtual_h\":0", LIT(",\"virtual_h\":0"));
    jw_raw(&w, ",\"primary_w\":0", LIT(",\"primary_w\":0"));
    jw_raw(&w, ",\"primary_h\":0", LIT(",\"primary_h\":0"));
    jw_raw(&w, ",\"monitors\":0", LIT(",\"monitors\":0"));
    jw_raw(&w, ",\"mouse_x\":0", LIT(",\"mouse_x\":0"));
    jw_raw(&w, ",\"mouse_y\":0", LIT(",\"mouse_y\":0"));
    jw_raw(&w, ",\"headless\":true", LIT(",\"headless\":true"));
#endif
    jw_raw(&w, "}", 1);
    close_ok(&w);
    return publish(&w);
}

/* ============================ 分发 ============================ */

typedef const char *(*cmd_fn)(const json_value *args);

typedef struct {
    const char *name;
    cmd_fn      fn;
} cmd_entry;

static const cmd_entry g_commands[] = {
    { "ping",        cmd_ping        },
    { "run_ps",      cmd_run_ps      },
    { "kill_ps",     cmd_kill_ps     },
    { "screenshot",  cmd_screenshot  },
    { "dir_diff",    cmd_dir_diff    },
    { "list_tree",   cmd_list_tree   },
    { "cfg_get",     cmd_cfg_get     },
    { "cfg_set",     cmd_cfg_set     },
    { "write_file",  cmd_write_file  },
    { "read_file",   cmd_read_file   },
    { "screen_info", cmd_screen_info },
    { NULL, NULL }
};

const char *handle_command(const char *json_in) {
    json_value *root;
    const json_value *args;
    char err[256];
    size_t i;
    const char *cmd;
    const char *result = NULL;

    ensure_lock();

    if (!json_in || !*json_in) return err_response("empty request");

    err[0] = '\0';
    root = json_parse(json_in, strlen(json_in), err, sizeof(err));
    if (!root) {
        static char buf[512];
        snprintf(buf, sizeof(buf), "json parse error: %s", err[0] ? err : "?");
        return err_response(buf);
    }
    if (root->type != JSON_OBJ) {
        json_free(root);
        return err_response("request must be a JSON object");
    }

    cmd = json_get_str(root, "cmd", NULL);
    if (!cmd) {
        json_free(root);
        return err_response("missing 'cmd'");
    }

    args = json_get_obj(root, "args");
    if (!args) args = root;   /* 允许扁平参数 */

    for (i = 0; g_commands[i].name; i++) {
        if (strcmp(g_commands[i].name, cmd) == 0) {
            result = g_commands[i].fn(args);
            break;
        }
    }

    json_free(root);

    if (!result) {
        static char ubuf[256];
        snprintf(ubuf, sizeof(ubuf), "unknown command: %s", cmd);
        return err_response(ubuf);
    }
    return result;
}

const char *askai_version(void) {
    return ASKAI_VERSION_STR;
}

#ifdef ASKAI_OS_WINDOWS
BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID lpReserved) {
    (void)hModule; (void)lpReserved;
    if (reason == DLL_PROCESS_DETACH) {
        free(g_result);
        g_result = NULL;
        if (g_lock_inited == 2) {
            DeleteCriticalSection(&g_lock);
            g_lock_inited = 0;
        }
    }
    return TRUE;
}
#endif
