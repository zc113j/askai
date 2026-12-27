/*
 * Copyright (C) 2026  zc113j  (GPL-3.0, see LICENSE)
 * session.c - 会话状态 + 配置持久化
 */
#include "session.h"

#include "http.h"
#include "json.h"
#include "platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 版本号由构建系统注入; 单独编译时给个兜底 */
#ifndef ASKAI_VERSION_STR
#  define ASKAI_VERSION_STR "0.0.0"
#endif

static session_t g_session;
static int g_inited = 0;

static char g_config_path[1200];
static char g_data_dir[1200];
static char g_bg_dir[1200];
static char g_bg_image[1200];
static char g_bg_meta[1200];

session_t *session_get(void) {
    if (!g_inited) session_init();
    return &g_session;
}

/* ============================ 路径 ============================ */

static void ensure_parent_dir(const char *path) {
    char tmp[1200];
    size_t i;
    size_t n;

    snprintf(tmp, sizeof(tmp), "%s", path);
    n = strlen(tmp);
    for (i = 0; i < n; i++) {
        if (tmp[i] == '/' || tmp[i] == '\\') {
            char save = tmp[i];
            tmp[i] = '\0';
            if (i > 1) ea_mkdir_p(tmp);
            tmp[i] = save;
        }
    }
}

void session_init(void) {
    if (g_inited) return;
    g_inited = 1;
    memset(&g_session, 0, sizeof(g_session));

#ifdef ASKAI_OS_WINDOWS
    {
        const char *base = getenv("LOCALAPPDATA");
        if (!base || !base[0]) base = getenv("APPDATA");
        if (!base || !base[0]) base = ".";
        snprintf(g_data_dir, sizeof(g_data_dir), "%s\\askai", base);
    }
#else
    {
        const char *home = getenv("HOME");
        const char *xdg = getenv("XDG_DATA_HOME");
        if (xdg && xdg[0]) {
            snprintf(g_data_dir, sizeof(g_data_dir), "%s/askai", xdg);
        } else if (home && home[0]) {
            snprintf(g_data_dir, sizeof(g_data_dir),
                     "%s/.local/share/askai", home);
        } else {
            snprintf(g_data_dir, sizeof(g_data_dir), "./askai-data");
        }
    }
#endif

    ea_path_join(g_config_path, sizeof(g_config_path), g_data_dir, "config.ini");

    /* 注意: ea_path_join 的 out 不能与 a 是同一块缓冲区 (会覆盖输入),
       所以连续拼接要用临时变量中转 */
    {
        char tmp[1200];
        ea_path_join(tmp, sizeof(tmp), g_data_dir, "data");
        ea_path_join(g_bg_dir, sizeof(g_bg_dir), tmp, "bg");
    }
    ea_path_join(g_bg_image, sizeof(g_bg_image), g_bg_dir, "custom.img");
    ea_path_join(g_bg_meta, sizeof(g_bg_meta), g_bg_dir, "bg.json");

    /* 默认值 */
    snprintf(g_session.model, sizeof(g_session.model), "%s",
             SESSION_DEFAULT_MODEL);
    snprintf(g_session.bg_kind, sizeof(g_session.bg_kind), "%s",
             SESSION_DEFAULT_BG);
    g_session.enable_delay = 1;
    g_session.delay_min = 3;
    g_session.delay_max = 8;
    g_session.max_rounds = 12;

    session_load_config();
}

const char *session_config_path(void) { return g_config_path; }
const char *session_data_dir(void)    { return g_data_dir; }
const char *session_bg_dir(void)      { return g_bg_dir; }
const char *session_bg_image_path(void) { return g_bg_image; }
const char *session_bg_meta_path(void)  { return g_bg_meta; }

/* ============================ 配置读写 ============================ */

/* 从 ini 里读一个键值, 找不到返回默认值 */
static void ini_read(const char *path, const char *section, const char *key,
                     const char *def, char *out, size_t cap) {
    FILE *f;
    char line[2048];
    int in_section = 0;
    char want[256];

    if (out && cap) snprintf(out, cap, "%s", def ? def : "");
    if (!path || !section || !key) return;

    f = fopen(path, "rb");
    if (!f) return;

    snprintf(want, sizeof(want), "[%s]", section);

    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        char *eq;
        size_t n;

        /* 去尾部换行 */
        n = strlen(p);
        while (n && (p[n - 1] == '\n' || p[n - 1] == '\r')) p[--n] = '\0';

        /* 跳过空格 */
        while (*p == ' ' || *p == '\t') p++;

        if (*p == '[') {
            in_section = (strncmp(p, want, strlen(want)) == 0);
            continue;
        }
        if (!in_section || *p == ';' || *p == '#' || !*p) continue;

        eq = strchr(p, '=');
        if (!eq) continue;
        {
            size_t klen = (size_t)(eq - p);
            /* 去键尾部空格 */
            while (klen && (p[klen - 1] == ' ' || p[klen - 1] == '\t')) klen--;
            if (klen != strlen(key) || strncmp(p, key, klen) != 0) continue;
        }
        {
            char *v = eq + 1;
            char *t;
            while (*v == ' ' || *v == '\t') v++;
            t = v + strlen(v);
            while (t > v && (t[-1] == ' ' || t[-1] == '\t')) t--;
            *t = '\0';
            if (out && cap) snprintf(out, cap, "%s", v);
        }
        break;
    }
    fclose(f);
}

/* 把整份配置重写 (简单可靠, 配置量很小) */
void session_save_config(void) {
    FILE *f;
    session_t *s = &g_session;

    ensure_parent_dir(g_config_path);
    f = fopen(g_config_path, "wb");
    if (!f) return;

    fprintf(f, "[askai]\n");
    fprintf(f, "workdir=%s\n", s->work_dir);
    fprintf(f, "auto_execute=%d\n", s->auto_execute ? 1 : 0);
    fprintf(f, "enable_delay=%d\n", s->enable_delay ? 1 : 0);
    fprintf(f, "delay_min=%d\n", s->delay_min);
    fprintf(f, "delay_max=%d\n", s->delay_max);
    fprintf(f, "model=%s\n", s->model);
    fprintf(f, "show_window=%d\n", s->show_window);
    fprintf(f, "max_rounds=%d\n", s->max_rounds);
    fprintf(f, "bg_kind=%s\n", s->bg_kind);
    fclose(f);
}

void session_load_config(void) {
    char buf[2048];
    session_t *s = &g_session;

    ini_read(g_config_path, "askai", "workdir", "", buf, sizeof(buf));
    if (buf[0]) {
        snprintf(s->work_dir, sizeof(s->work_dir), "%s", buf);
    }

    ini_read(g_config_path, "askai", "auto_execute", "0", buf, sizeof(buf));
    s->auto_execute = (buf[0] == '1');

    ini_read(g_config_path, "askai", "enable_delay", "1", buf, sizeof(buf));
    s->enable_delay = (buf[0] != '0');

    ini_read(g_config_path, "askai", "delay_min", "3", buf, sizeof(buf));
    s->delay_min = atoi(buf);

    ini_read(g_config_path, "askai", "delay_max", "8", buf, sizeof(buf));
    s->delay_max = atoi(buf);

    ini_read(g_config_path, "askai", "model", SESSION_DEFAULT_MODEL,
             buf, sizeof(buf));
    snprintf(s->model, sizeof(s->model), "%s", buf);
    session_normalize_model();

    ini_read(g_config_path, "askai", "show_window", "0", buf, sizeof(buf));
    s->show_window = atoi(buf);

    ini_read(g_config_path, "askai", "max_rounds", "12", buf, sizeof(buf));
    s->max_rounds = atoi(buf);
    if (s->max_rounds < 1) s->max_rounds = 1;

    ini_read(g_config_path, "askai", "bg_kind", SESSION_DEFAULT_BG,
             buf, sizeof(buf));
    snprintf(s->bg_kind, sizeof(s->bg_kind), "%s", buf);

    /* 加载 bg.json */
    {
        FILE *f = fopen(g_bg_meta, "rb");
        if (f) {
            char meta[2048];
            size_t n = fread(meta, 1, sizeof(meta) - 1, f);
            meta[n] = '\0';
            fclose(f);

            {
                json_value *v = json_parse(meta, n, NULL, 0);
                if (v && v->type == JSON_OBJ) {
                    const char *kind = json_get_str(v, "kind", "");
                    const char *nm = json_get_str(v, "name", "");
                    int ver = json_get_int(v, "version", 0);

                    if (strcmp(kind, SESSION_BG_IMAGE) == 0) {
                        FILE *img = fopen(g_bg_image, "rb");
                        if (img) {
                            fseek(img, 0, SEEK_END);
                            if (ftell(img) > 0) {
                                snprintf(s->bg_kind, sizeof(s->bg_kind), "%s",
                                         SESSION_BG_IMAGE);
                                snprintf(s->bg_name, sizeof(s->bg_name), "%s",
                                         nm[0] ? nm : "custom");
                                s->bg_version = ver;
                            } else {
                                /* 图片是空的, 回落渐变 */
                                snprintf(s->bg_kind, sizeof(s->bg_kind), "%s",
                                         SESSION_DEFAULT_BG);
                                s->bg_name[0] = '\0';
                            }
                            fclose(img);
                        } else {
                            snprintf(s->bg_kind, sizeof(s->bg_kind), "%s",
                                     SESSION_DEFAULT_BG);
                            s->bg_name[0] = '\0';
                        }
                    }
                    json_free(v);
                }
            }
        }
    }

    /* 工作目录不存在就清空 */
    if (s->work_dir[0]) {
        /* 用 fopen 探测目录下能否读到文件太麻烦, 直接尝试创建 */
        if (ea_mkdir_p(s->work_dir) != 0) {
            s->work_dir[0] = '\0';
        }
    }
}

void session_normalize_model(void) {
    session_t *s = &g_session;
    if (strcmp(s->model, SESSION_VALID_MODEL_WEB) == 0) return;
    if (strcmp(s->model, SESSION_VALID_MODEL_API) == 0) return;
    snprintf(s->model, sizeof(s->model), "%s", SESSION_DEFAULT_MODEL);
}

/* ============================ 背景 ============================ */

int session_bg_has_image(void) {
    session_t *s = &g_session;
    FILE *f;

    if (strcmp(s->bg_kind, SESSION_BG_IMAGE) != 0) return 0;
    f = fopen(g_bg_image, "rb");
    if (!f) return 0;
    fclose(f);
    return 1;
}

static void write_bg_meta(void) {
    FILE *f;
    session_t *s = &g_session;

    ensure_parent_dir(g_bg_meta);
    f = fopen(g_bg_meta, "wb");
    if (!f) return;
    fprintf(f, "{\n  \"kind\": \"%s\",\n  \"name\": \"%s\",\n"
               "  \"version\": %d\n}\n",
            s->bg_kind,
            s->bg_name[0] ? s->bg_name : "",
            s->bg_version);
    fclose(f);
}

/* 只保留文件名部分, 防止路径穿越 */
static void basename_only(const char *in, char *out, size_t cap) {
    const char *base = in ? in : "";
    const char *p;

    for (p = base; *p; p++) {
        if (*p == '\\' || *p == '/') base = p + 1;
    }
    snprintf(out, cap, "%s", base);
}

int session_set_bg_image(const char *src, const char *name,
                         char *err, size_t errcap) {
    FILE *in;
    FILE *out;
    char buf[65536];
    size_t n;
    char clean_name[256];

    if (err && errcap) err[0] = '\0';
    if (!src || !src[0]) {
        if (err) snprintf(err, errcap, "找不到这个文件");
        return -1;
    }

    in = fopen(src, "rb");
    if (!in) {
        if (err) snprintf(err, errcap, "打不开文件: %s", src);
        return -1;
    }

    /* 校验是图片: 按文件头 */
    n = fread(buf, 1, 16, in);
    if (!http_sniff_image((const unsigned char *)buf, n)[0]) {
        fclose(in);
        if (err) snprintf(err, errcap,
                          "不是支持的图片格式 (PNG / JPG / GIF / WebP)");
        return -1;
    }
    rewind(in);

    /* 大小检查 */
    fseek(in, 0, SEEK_END);
    {
        long sz = ftell(in);
        rewind(in);
        if (sz <= 0) {
            fclose(in);
            if (err) snprintf(err, errcap, "文件是空的");
            return -1;
        }
        if ((unsigned long)sz > SESSION_BG_MAX_BYTES) {
            fclose(in);
            if (err) {
                snprintf(err, errcap, "图片太大 (%.1f MB), 上限 %.0f MB",
                         (double)sz / 1048576.0,
                         (double)SESSION_BG_MAX_BYTES / 1048576.0);
            }
            return -1;
        }
    }

    ea_mkdir_p(g_bg_dir);
    out = fopen(g_bg_image, "wb");
    if (!out) {
        fclose(in);
        if (err) snprintf(err, errcap, "无法写入 %s", g_bg_image);
        return -1;
    }

    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) {
            fclose(in);
            fclose(out);
            if (err) snprintf(err, errcap, "写入失败");
            return -1;
        }
    }
    fclose(in);
    fclose(out);

    basename_only(name && name[0] ? name : src, clean_name, sizeof(clean_name));

    snprintf(g_session.bg_kind, sizeof(g_session.bg_kind), "%s",
             SESSION_BG_IMAGE);
    snprintf(g_session.bg_name, sizeof(g_session.bg_name), "%s", clean_name);
    g_session.bg_version++;

    write_bg_meta();
    session_save_config();
    return 0;
}

int session_set_bg_image_bytes(const char *data, size_t len,
                               const char *name, char *err, size_t errcap) {
    FILE *out;

    if (err && errcap) err[0] = '\0';
    if (!data || len == 0) {
        if (err) snprintf(err, errcap, "没有收到图片数据");
        return -1;
    }
    if (len > SESSION_BG_MAX_BYTES) {
        if (err) {
            snprintf(err, errcap, "图片太大, 上限 %.0f MB",
                     (double)SESSION_BG_MAX_BYTES / 1048576.0);
        }
        return -1;
    }
    if (!http_sniff_image((const unsigned char *)data, len)[0]) {
        if (err) snprintf(err, errcap,
                          "不是支持的图片格式 (PNG / JPG / GIF / WebP)");
        return -1;
    }

    ea_mkdir_p(g_bg_dir);
    out = fopen(g_bg_image, "wb");
    if (!out) {
        if (err) snprintf(err, errcap, "无法写入 %s", g_bg_image);
        return -1;
    }
    if (fwrite(data, 1, len, out) != len) {
        fclose(out);
        if (err) snprintf(err, errcap, "写入失败");
        return -1;
    }
    fclose(out);

    {
        char clean_name[256];
        basename_only(name && name[0] ? name : "custom", clean_name,
                      sizeof(clean_name));
        snprintf(g_session.bg_name, sizeof(g_session.bg_name), "%s",
                 clean_name);
    }
    snprintf(g_session.bg_kind, sizeof(g_session.bg_kind), "%s",
             SESSION_BG_IMAGE);
    g_session.bg_version++;

    write_bg_meta();
    session_save_config();
    return 0;
}

int session_clear_bg_image(void) {
    snprintf(g_session.bg_kind, sizeof(g_session.bg_kind), "%s",
             SESSION_DEFAULT_BG);
    g_session.bg_name[0] = '\0';
    g_session.bg_version++;

    remove(g_bg_image);

    write_bg_meta();
    session_save_config();
    return 0;
}

/* ============================ 上传文件 ============================ */

int session_add_upload_file(const char *path) {
    session_t *s = &g_session;
    int i;

    if (!path || !path[0]) return 0;
    if (s->n_upload_files >= (int)(sizeof(s->upload_files) /
                                   sizeof(s->upload_files[0]))) {
        return 0;
    }
    for (i = 0; i < s->n_upload_files; i++) {
        if (strcmp(s->upload_files[i], path) == 0) return 0;
    }
    {
        FILE *f = fopen(path, "rb");
        if (!f) return 0;
        fclose(f);
    }
    snprintf(s->upload_files[s->n_upload_files], 1024, "%s", path);
    s->n_upload_files++;
    return 1;
}

void session_clear_upload_files(void) {
    g_session.n_upload_files = 0;
}

/* ============================ 状态 JSON ============================ */

char *session_state_event_json(void) {
    session_t *s = &g_session;
    json_writer w;
    char *out;
    int i;

    jw_init(&w, 2048);

    jw_raw_lit(&w, "{\"type\":\"state\",\"state\":{");

    jw_raw_lit(&w, "\"work_dir\":");
    jw_str(&w, s->work_dir);

    jw_raw_lit(&w, ",\"upload_files\":[");
    for (i = 0; i < s->n_upload_files; i++) {
        if (i) jw_raw_lit(&w, ",");
        jw_str(&w, s->upload_files[i]);
    }
    jw_raw_lit(&w, "]");

    jw_raw_lit(&w, ",\"dialog_count\":");
    jw_int(&w, s->dialog_count);

    jw_raw_lit(&w, ",\"tool_count\":");
    jw_int(&w, s->tool_count);

    jw_raw_lit(&w, ",\"busy\":");
    jw_bool(&w, s->busy != 0);

    jw_raw_lit(&w, ",\"auto_execute\":");
    jw_bool(&w, s->auto_execute != 0);

    jw_raw_lit(&w, ",\"enable_delay\":");
    jw_bool(&w, s->enable_delay != 0);

    jw_raw_lit(&w, ",\"delay_min\":");
    jw_int(&w, s->delay_min);

    jw_raw_lit(&w, ",\"delay_max\":");
    jw_int(&w, s->delay_max);

    jw_raw_lit(&w, ",\"model\":");
    jw_str(&w, s->model);

    jw_raw_lit(&w, ",\"show_window\":");
    jw_int(&w, s->show_window);

    jw_raw_lit(&w, ",\"max_rounds\":");
    jw_int(&w, s->max_rounds);

    jw_raw_lit(&w, ",\"background\":{");
    jw_raw_lit(&w, "\"kind\":");
    jw_str(&w, s->bg_kind);
    jw_raw_lit(&w, ",\"name\":");
    jw_str(&w, s->bg_name);
    jw_raw_lit(&w, ",\"version\":");
    jw_int(&w, s->bg_version);
    jw_raw_lit(&w, ",\"has_image\":");
    jw_bool(&w, session_bg_has_image());
    jw_raw_lit(&w, "}");

    jw_raw_lit(&w, ",\"version\":");
    jw_str(&w, ASKAI_VERSION_STR);

    jw_raw_lit(&w, "}}");

    out = w.buf;
    if (w.oom || !out) { jw_free(&w); return NULL; }
    return out;
}
