/*
 * Copyright (C) 2026  zc113j  (GPL-3.0, see LICENSE)
 * session.h - 会话状态 + 配置持久化
 *
 * 单用户单会话。状态在浏览器断开重连后依然保留。
 * 配置写到 %LOCALAPPDATA%\askai\config.ini (Linux: ~/.local/share/askai)。
 */
#ifndef ASKAI_SESSION_H
#define ASKAI_SESSION_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 合法的模型取值。前端下拉框必须与此一致, 否则会"选不上" */
#define SESSION_VALID_MODEL_WEB  "\xE7\xBD\x91\xE9\xA1\xB5\xE7\x89\x88"  /* 网页版 */
#define SESSION_VALID_MODEL_API  "API"
#define SESSION_DEFAULT_MODEL    SESSION_VALID_MODEL_WEB

/* 背景类型 */
#define SESSION_BG_GRADIENT "gradient"
#define SESSION_BG_IMAGE    "image"
#define SESSION_DEFAULT_BG  SESSION_BG_GRADIENT

/* 自定义背景大小上限 (48 MB) */
#define SESSION_BG_MAX_BYTES (48u * 1024u * 1024u)

typedef struct {
    /* 运行状态 */
    char  work_dir[1024];
    char  upload_files[64][1024];
    int   n_upload_files;
    int   dialog_count;
    int   tool_count;
    volatile int busy;
    volatile int stop_requested;

    /* 配置 */
    int   auto_execute;
    int   enable_delay;
    int   delay_min;
    int   delay_max;
    char  model[32];
    int   show_window;
    int   max_rounds;

    /* 背景 */
    char  bg_kind[16];
    char  bg_name[256];
    int   bg_version;
} session_t;

/* 全局单例 */
session_t *session_get(void);

/* 初始化: 解析路径并 load_config */
void session_init(void);

/* 读写配置 */
void session_load_config(void);
void session_save_config(void);

/* 配置路径 (static 缓冲区) */
const char *session_config_path(void);
const char *session_data_dir(void);
const char *session_bg_dir(void);
const char *session_bg_image_path(void);
const char *session_bg_meta_path(void);

/* 背景操作。返回 0 成功, -1 失败并写 err。 */
int session_set_bg_image(const char *src, const char *name,
                         char *err, size_t errcap);
int session_set_bg_image_bytes(const char *data, size_t len,
                               const char *name, char *err, size_t errcap);
int session_clear_bg_image(void);
int session_bg_has_image(void);

/* 把当前状态编码成 {"type":"state","state":{...}} (malloc, 需 free) */
char *session_state_event_json(void);

/* 上传文件列表操作 */
int  session_add_upload_file(const char *path);
void session_clear_upload_files(void);

/* 校验模型值, 非法则回落默认 */
void session_normalize_model(void);

#ifdef __cplusplus
}
#endif

#endif /* ASKAI_SESSION_H */
