/*
 * Copyright (C) 2026  zc113j  (GPL-3.0, see LICENSE)
 * tools.c - 工具协议实现
 *
 * 关键约束: MARKERS 里的字符串是 AI 提示词契约, 一个字节都不能改。
 */
#include "tools.h"

#include "json.h"
#include "platform.h"
#include "proc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================ 标记定义 ============================ */

typedef struct {
    const char *name;
    const char *head;
    const char *tail;
} marker;

/*
 * !!! 这些字符串绝对不要改 !!!
 * 它们是 AI 提示词的一部分, 改了 AI 就不认工具调用了。
 */
static const marker MARKERS[] = {
    { "ps",
      "# EAgent_ps_\xE8\xAF\x86\xE5\x88\xAB\xE5\xA4\xB4_\xE5\xAE\x8C\xE5\x85\xA8\xE4\xBF\x9D\xE7\x95\x99\xE6\x9C\xAC\xE8\xA1\x8C\xE6\xB3\xA8\xE9\x87\x8A",
      "# EAgent_ps_\xE8\xAF\x86\xE5\x88\xAB\xE5\xB0\xBE_\xE5\xAE\x8C\xE5\x85\xA8\xE4\xBF\x9D\xE7\x95\x99\xE6\x9C\xAC\xE8\xA1\x8C\xE6\xB3\xA8\xE9\x87\x8A" },
    { "upload",
      "EAgent_\xE4\xB8\x8A\xE4\xBC\xA0\xE6\x96\x87\xE4\xBB\xB6_\xE8\xAF\x86\xE5\x88\xAB\xE5\xA4\xB4_\xE5\xAE\x8C\xE5\x85\xA8\xE4\xBF\x9D\xE7\x95\x99\xE6\x9C\xAC\xE8\xA1\x8C\xE6\xB3\xA8\xE9\x87\x8A",
      "EAgent_\xE4\xB8\x8A\xE4\xBC\xA0\xE6\x96\x87\xE4\xBB\xB6_\xE8\xAF\x86\xE5\x88\xAB\xE5\xB0\xBE_\xE5\xAE\x8C\xE5\x85\xA8\xE4\xBF\x9D\xE7\x95\x99\xE6\x9C\xAC\xE8\xA1\x8C\xE6\xB3\xA8\xE9\x87\x8A" },
    { "getjpg",
      "EAgent_getjpg_\xE8\xAF\x86\xE5\x88\xAB\xE5\xA4\xB4_\xE5\xAE\x8C\xE5\x85\xA8\xE4\xBF\x9D\xE7\x95\x99\xE6\x9C\xAC\xE8\xA1\x8C\xE6\xB3\xA8\xE9\x87\x8A",
      "EAgent_getjpg_\xE8\xAF\x86\xE5\x88\xAB\xE5\xB0\xBE_\xE5\xAE\x8C\xE5\x85\xA8\xE4\xBF\x9D\xE7\x95\x99\xE6\x9C\xAC\xE8\xA1\x8C\xE6\xB3\xA8\xE9\x87\x8A" },
    { "zoom",
      "EAgent_\xE5\x9B\xBE\xE7\x89\x87\xE6\x94\xBE\xE5\xA4\xA7_\xE8\xAF\x86\xE5\x88\xAB\xE5\xA4\xB4_\xE5\xAE\x8C\xE5\x85\xA8\xE4\xBF\x9D\xE7\x95\x99\xE6\x9C\xAC\xE8\xA1\x8C\xE6\xB3\xA8\xE9\x87\x8A",
      "EAgent_\xE5\x9B\xBE\xE7\x89\x87\xE6\x94\xBE\xE5\xA4\xA7_\xE8\xAF\x86\xE5\x88\xAB\xE5\xB0\xBE_\xE5\xAE\x8C\xE5\x85\xA8\xE4\xBF\x9D\xE7\x95\x99\xE6\x9C\xAC\xE8\xA1\x8C\xE6\xB3\xA8\xE9\x87\x8A" },
};

#define NMARKERS (sizeof(MARKERS) / sizeof(MARKERS[0]))

static const char *UPLOAD_HEAD =
    "agent_\xE4\xB8\x8A\xE4\xBC\xA0\xE6\x96\x87\xE4\xBB\xB6_head(";
static const char *UPLOAD_END =
    ")agent_\xE4\xB8\x8A\xE4\xBC\xA0\xE6\x96\x87\xE4\xBB\xB6_end";

/* ============================ 内存辅助 ============================ */

static char *dupn(const char *s, size_t n) {
    char *p = (char *)malloc(n + 1);
    if (!p) return NULL;
    if (n) memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

static char *dup_cstr(const char *s) {
    return s ? dupn(s, strlen(s)) : NULL;
}

void tool_call_free(tool_call *c) {
    if (!c) return;
    free(c->payload);
    c->payload = NULL;
    c->payload_len = 0;
}

void tool_result_free(tool_result *r) {
    size_t i;
    if (!r) return;
    free(r->message);
    r->message = NULL;
    for (i = 0; i < r->nfiles; i++) free(r->files[i]);
    free(r->files);
    r->files = NULL;
    r->nfiles = 0;
}

static void result_set_message(tool_result *r, const char *msg) {
    free(r->message);
    r->message = dup_cstr(msg);
}

static void result_add_file(tool_result *r, const char *path) {
    char **nf = (char **)realloc(r->files, (r->nfiles + 1) * sizeof(char *));
    if (!nf) return;
    r->files = nf;
    r->files[r->nfiles] = dup_cstr(path);
    if (r->files[r->nfiles]) r->nfiles++;
}

/* ============================ 工具调用识别 ============================ */

int tool_find_call(const char *reply, tool_call *call) {
    size_t i;

    if (!reply || !call) return 0;
    memset(call, 0, sizeof(*call));

    for (i = 0; i < NMARKERS; i++) {
        const char *head = MARKERS[i].head;
        const char *tail = MARKERS[i].tail;
        const char *start = strstr(reply, head);
        const char *end;
        size_t plen;

        if (!start) continue;

        start += strlen(head);
        end = strstr(start, tail);

        if (end) {
            plen = (size_t)(end - start);
        } else {
            /* 有头没尾: 取到结尾, 容错 */
            plen = strlen(start);
        }

        /* 去掉首尾空白 */
        while (plen && (*start == ' ' || *start == '\t' ||
                        *start == '\r' || *start == '\n')) {
            start++;
            plen--;
        }
        while (plen && (start[plen - 1] == ' ' || start[plen - 1] == '\t' ||
                        start[plen - 1] == '\r' || start[plen - 1] == '\n')) {
            plen--;
        }

        snprintf(call->name, sizeof(call->name), "%s", MARKERS[i].name);
        call->payload = dupn(start, plen);
        call->payload_len = plen;
        return call->payload ? 1 : 0;
    }

    return 0;
}

/* ============================ 上传路径解析 ============================ */

char **tool_parse_upload_paths(const char *payload, size_t *count) {
    char **out = NULL;
    size_t n = 0;
    const char *inner = payload;
    char *inner_buf = NULL;
    const char *p;

    if (count) *count = 0;
    if (!payload) return NULL;

    /* 取 head( ... )end 之间的内容 */
    {
        const char *h = strstr(payload, UPLOAD_HEAD);
        if (h) {
            const char *s = h + strlen(UPLOAD_HEAD);
            const char *e = strstr(s, UPLOAD_END);
            size_t n2;

            if (e) {
                n2 = (size_t)(e - s);
            } else {
                n2 = strlen(s);
            }
            inner_buf = dupn(s, n2);
            inner = inner_buf ? inner_buf : payload;
        }
    }

    /* 优先按单引号解析 */
    p = inner;
    while ((p = strchr(p, '\'')) != NULL) {
        const char *e = strchr(p + 1, '\'');
        char *path;
        size_t len;
        size_t i;
        int dup = 0;

        if (!e) break;
        len = (size_t)(e - p - 1);
        path = dupn(p + 1, len);
        p = e + 1;
        if (!path) continue;

        /* 去重保序 */
        for (i = 0; i < n; i++) {
            if (strcmp(out[i], path) == 0) { dup = 1; break; }
        }
        if (dup) { free(path); continue; }

        {
            char **nf = (char **)realloc(out, (n + 1) * sizeof(char *));
            if (!nf) { free(path); break; }
            out = nf;
            out[n++] = path;
        }
    }

    /* 没有引号则按行解析 */
    if (n == 0) {
        const char *line = inner;
        while (line && *line) {
            const char *eol = strchr(line, '\n');
            size_t linelen = eol ? (size_t)(eol - line) : strlen(line);
            char *s = dupn(line, linelen);
            if (s) {
                char *b = s;
                char *t;
                while (*b == ' ' || *b == '\t' || *b == '\'' || *b == '"' ||
                       *b == ',') b++;
                t = b + strlen(b);
                while (t > b && (t[-1] == ' ' || t[-1] == '\t' ||
                                 t[-1] == '\r' || t[-1] == '\'' ||
                                 t[-1] == '"' || t[-1] == ',')) {
                    t--;
                }
                *t = '\0';
                if (*b) {
                    char **nf = (char **)realloc(out, (n + 1) * sizeof(char *));
                    if (nf) {
                        out = nf;
                        out[n++] = dup_cstr(b);
                        if (!out[n - 1]) n--;
                    }
                }
                free(s);
            }
            line = eol ? eol + 1 : NULL;
        }
    }

    free(inner_buf);

    if (count) *count = n;
    return out;
}

void tool_free_paths(char **paths, size_t count) {
    size_t i;
    if (!paths) return;
    for (i = 0; i < count; i++) free(paths[i]);
    free(paths);
}

/* ============================ 文件存在检查 ============================ */

static int file_exists(const char *path) {
    FILE *f;
    if (!path || !path[0]) return 0;
    f = fopen(path, "rb");
    if (!f) return 0;
    fclose(f);
    return 1;
}

/* ============================ ps ============================ */

void tool_exec_ps(const char *payload, const char *workdir,
                  int timeout_ms, int show_window, tool_result *out) {
    ea_proc_result r;
    char msg[8192];
    const char *script;

    if (!out) return;
    memset(out, 0, sizeof(*out));

    script = payload ? payload : "";
    while (*script == ' ' || *script == '\t' || *script == '\r' ||
           *script == '\n') {
        script++;
    }
    if (!*script) {
        out->ok = 0;
        result_set_message(out, "空脚本, 未执行");
        return;
    }

    memset(&r, 0, sizeof(r));
    if (proc_run_script(script, workdir, timeout_ms, show_window, NULL, &r) != 0) {
        out->ok = 0;
        result_set_message(out, "启动 shell 失败");
        ea_proc_result_free(&r);
        return;
    }

    msg[0] = '\0';
    if (r.stdout_text && r.stdout_len) {
        size_t n = r.stdout_len;
        if (n > sizeof(msg) - 64) n = sizeof(msg) - 64;
        memcpy(msg, r.stdout_text, n);
        msg[n] = '\0';
    }
    if (r.timed_out) {
        strncat(msg, "\n[askai] 命令超时被终止", sizeof(msg) - strlen(msg) - 1);
    }
    if (r.exit_code != 0) {
        char tail[64];
        snprintf(tail, sizeof(tail), "\n[askai] 退出码 %d", r.exit_code);
        strncat(msg, tail, sizeof(msg) - strlen(msg) - 1);
    }

    out->ok = 1;
    out->exit_code = r.exit_code;
    out->timed_out = r.timed_out;
    {
        char *p = msg;
        char *tail;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        tail = p + strlen(p);
        while (tail > p && (tail[-1] == ' ' || tail[-1] == '\t' ||
                            tail[-1] == '\r' || tail[-1] == '\n')) {
            tail--;
        }
        *tail = '\0';
        result_set_message(out, *p ? p : "(命令执行完毕, 无输出)");
    }

    ea_proc_result_free(&r);
}

/* ============================ upload ============================ */

void tool_exec_upload(const char *payload, tool_result *out) {
    char **paths;
    size_t n = 0;
    size_t i;
    char msg[4096];

    if (!out) return;
    memset(out, 0, sizeof(*out));

    paths = tool_parse_upload_paths(payload, &n);
    if (!paths || n == 0) {
        out->ok = 0;
        result_set_message(out, "未解析出任何文件路径");
        tool_free_paths(paths, n);
        return;
    }

    /* 只保留存在的文件 */
    {
        size_t missing = 0;
        for (i = 0; i < n; i++) {
            if (file_exists(paths[i])) {
                result_add_file(out, paths[i]);
            } else {
                missing++;
            }
        }
        if (missing) {
            msg[0] = '\0';
            snprintf(msg, sizeof(msg), "以下文件不存在:\n");
            for (i = 0; i < n; i++) {
                if (!file_exists(paths[i])) {
                    strncat(msg, paths[i], sizeof(msg) - strlen(msg) - 1);
                    strncat(msg, "\n", sizeof(msg) - strlen(msg) - 1);
                }
            }
            out->ok = 0;
            result_set_message(out, msg);
            tool_free_paths(paths, n);
            return;
        }
    }

    if (out->nfiles > TOOL_MAX_UPLOAD_FILES) {
        snprintf(msg, sizeof(msg),
                 "一次最多上传 %d 个文件, 当前 %zu 个。请分批上传。",
                 TOOL_MAX_UPLOAD_FILES, out->nfiles);
        out->ok = 0;
        result_set_message(out, msg);
        tool_free_paths(paths, n);
        return;
    }

    snprintf(msg, sizeof(msg), "准备上传 %zu 个文件", out->nfiles);
    out->ok = 1;
    result_set_message(out, msg);

    tool_free_paths(paths, n);
}

/* ============================ getjpg ============================ */

void tool_exec_getjpg(const char *workdir, int quality, tool_result *out) {
    char path[1024];
    char base[900];
    ea_proc_result r;
    /* 脚本里 path 出现两次, 留足余量避免 snprintf 截断 */
    char script[4096];
    char msg[1024];

    if (!out) return;
    memset(out, 0, sizeof(*out));

    if (workdir && workdir[0]) {
        snprintf(base, sizeof(base), "%s", workdir);
    } else {
        snprintf(base, sizeof(base), "%s", proc_temp_dir());
    }
    ea_mkdir_p(base);
    ea_path_join(path, sizeof(path), base, "屏幕截图.jpg");

    /* 用 PowerShell + .NET 截图, 和原版保持一致 */
    snprintf(script, sizeof(script),
             "Add-Type -AssemblyName System.Windows.Forms\r\n"
             "Add-Type -AssemblyName System.Drawing\r\n"
             "$b=[System.Windows.Forms.SystemInformation]::VirtualScreen\r\n"
             "$bmp=New-Object System.Drawing.Bitmap($b.Width,$b.Height)\r\n"
             "$g=[System.Drawing.Graphics]::FromImage($bmp)\r\n"
             "$g.CopyFromScreen($b.Left,$b.Top,0,0,$bmp.Size)\r\n"
             "$g.Dispose()\r\n"
             "$enc=[System.Drawing.Imaging.ImageCodecInfo]::GetImageEncoders()"
             "|Where-Object{$_.MimeType -eq 'image/jpeg'}\r\n"
             "$ps=New-Object System.Drawing.Imaging.EncoderParameters(1)\r\n"
             "$ps.Param[0]=New-Object System.Drawing.Imaging.EncoderParameter("
             "[System.Drawing.Imaging.Encoder]::Quality,%d)\r\n"
             "$bmp.Save('%s',$enc,$ps)\r\n"
             "$bmp.Dispose()\r\n"
             "Write-Output '%s'\r\n", quality, path, path);

    memset(&r, 0, sizeof(r));
    if (proc_run_script(script, NULL, 60000, 0, NULL, &r) != 0) {
        out->ok = 0;
        result_set_message(out, "截图命令启动失败");
        ea_proc_result_free(&r);
        return;
    }
    ea_proc_result_free(&r);

    if (!file_exists(path)) {
        snprintf(msg, sizeof(msg), "截图文件未生成: %s", path);
        out->ok = 0;
        result_set_message(out, msg);
        return;
    }

    result_add_file(out, path);
    out->ok = 1;
    {
        char note[1200];
        snprintf(note, sizeof(note),
                 "[备注] 屏幕截图已保存, 请查看上传的图片以确定坐标。");
        result_set_message(out, note);
    }
}

/* ============================ zoom ============================ */

void tool_exec_zoom(const char *payload, const char *workdir,
                    int grid, int scale, tool_result *out) {
    char src[1024];
    char outdir[1200];
    ea_proc_result r;
    char script[4096];
    char msg[2048];
    const char *p;

    if (!out) return;
    memset(out, 0, sizeof(*out));

    /* 去引号和空白 */
    p = payload ? payload : "";
    while (*p == ' ' || *p == '\'' || *p == '"') p++;
    snprintf(src, sizeof(src), "%s", p);
    {
        size_t n = strlen(src);
        while (n && (src[n - 1] == ' ' || src[n - 1] == '\'' ||
                     src[n - 1] == '"' || src[n - 1] == '\r' ||
                     src[n - 1] == '\n')) {
            src[--n] = '\0';
        }
    }

    if (!file_exists(src)) {
        snprintf(msg, sizeof(msg), "图片不存在: %s", src);
        out->ok = 0;
        result_set_message(out, msg);
        return;
    }
    if (grid < 1) grid = 1;
    if (grid > 8) grid = 8;
    if (scale < 1) scale = 1;
    if (scale > 8) scale = 8;

    if (workdir && workdir[0]) {
        snprintf(outdir, sizeof(outdir), "%s", workdir);
    } else {
        snprintf(outdir, sizeof(outdir), "%s", proc_temp_dir());
    }
    {
        char zdir[1200];
        ea_path_join(zdir, sizeof(zdir), outdir, "zoom");
        snprintf(outdir, sizeof(outdir), "%s", zdir);
        ea_mkdir_p(outdir);
    }

    snprintf(script, sizeof(script),
             "Add-Type -AssemblyName System.Drawing\r\n"
             "$src='%s'\r\n$out='%s'\r\n$grid=%d\r\n$scale=%d\r\n"
             "$img=[System.Drawing.Image]::FromFile($src)\r\n"
             "try{\r\n"
             "  $w=[int]($img.Width/$grid)\r\n"
             "  $h=[int]($img.Height/$grid)\r\n"
             "  for($i=0;$i -lt $grid;$i++){\r\n"
             "    for($j=0;$j -lt $grid;$j++){\r\n"
             "      $rect=New-Object System.Drawing.Rectangle(($i*$w),($j*$h),$w,$h)\r\n"
             "      $bmp=New-Object System.Drawing.Bitmap(($w*$scale),($h*$scale))\r\n"
             "      $g=[System.Drawing.Graphics]::FromImage($bmp)\r\n"
             "      $g.InterpolationMode='HighQualityBicubic'\r\n"
             "      $g.DrawImage($img,(New-Object System.Drawing.Rectangle(0,0,($w*$scale),($h*$scale))),$rect,'Pixel')\r\n"
             "      $g.Dispose()\r\n"
             "      $pp=Join-Path $out \"part_${i}_${j}.jpg\"\r\n"
             "      $bmp.Save($pp,[System.Drawing.Imaging.ImageFormat]::Jpeg)\r\n"
             "      $bmp.Dispose()\r\n"
             "      Write-Output $pp\r\n"
             "    }\r\n"
             "  }\r\n"
             "} finally { $img.Dispose() }\r\n",
             src, outdir, grid, scale);

    memset(&r, 0, sizeof(r));
    if (proc_run_script(script, NULL, 60000, 0, NULL, &r) != 0) {
        out->ok = 0;
        result_set_message(out, "放大命令启动失败");
        ea_proc_result_free(&r);
        return;
    }

    /* 收集输出里的文件路径 */
    if (r.stdout_text && r.stdout_len) {
        const char *line = r.stdout_text;
        while (line && *line) {
            const char *eol = strchr(line, '\n');
            size_t linelen = eol ? (size_t)(eol - line) : strlen(line);
            char *one = dupn(line, linelen);
            if (one) {
                char *b = one;
                char *t;
                while (*b == ' ' || *b == '\t' || *b == '\r') b++;
                t = b + strlen(b);
                while (t > b && (t[-1] == ' ' || t[-1] == '\t' ||
                                 t[-1] == '\r')) t--;
                *t = '\0';
                if (*b && file_exists(b)) result_add_file(out, b);
                free(one);
            }
            line = eol ? eol + 1 : NULL;
        }
    }
    ea_proc_result_free(&r);

    if (out->nfiles == 0) {
        out->ok = 0;
        result_set_message(out, "未生成切块文件");
        return;
    }

    out->ok = 1;
    snprintf(msg, sizeof(msg), "已放大并切分为 %zu 块, 将分批上传",
             out->nfiles);
    result_set_message(out, msg);
}

/* ============================ 分发 ============================ */

void tool_execute(const tool_call *call,
                  const char *workdir,
                  int allow_auto,
                  tool_result *out) {
    if (!call || !out) return;
    memset(out, 0, sizeof(*out));

    if (strcmp(call->name, "ps") == 0) {
        if (!allow_auto) {
            out->ok = 0;
            result_set_message(out, "需要用户确认才能执行命令");
            return;
        }
        tool_exec_ps(call->payload, workdir, 120000, 0, out);
        return;
    }

    if (strcmp(call->name, "upload") == 0) {
        tool_exec_upload(call->payload, out);
        return;
    }

    if (strcmp(call->name, "getjpg") == 0) {
        tool_exec_getjpg(workdir, 85, out);
        return;
    }

    if (strcmp(call->name, "zoom") == 0) {
        tool_exec_zoom(call->payload, workdir, 2, 2, out);
        return;
    }

    out->ok = 0;
    result_set_message(out, "未知工具");
}

char *tool_result_to_event_json(const char *name, const tool_result *r) {
    json_writer w;
    char *out;
    size_t i;

    if (!r) return NULL;

    jw_init(&w, 512);
    jw_raw_lit(&w, "{\"type\":\"tool_result\",\"name\":");
    jw_str(&w, name ? name : "");
    jw_raw_lit(&w, ",\"ok\":");
    jw_bool(&w, r->ok);
    jw_raw_lit(&w, ",\"message\":");
    jw_str(&w, r->message ? r->message : "");
    jw_raw_lit(&w, ",\"files\":[");
    for (i = 0; i < r->nfiles; i++) {
        if (i) jw_raw_lit(&w, ",");
        jw_str(&w, r->files[i]);
    }
    jw_raw_lit(&w, "]}");

    out = w.buf;
    if (w.oom || !out) { jw_free(&w); return NULL; }
    return out;
}
