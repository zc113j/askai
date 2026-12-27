/*
 * Copyright (C) 2026  zc113j  (GPL-3.0, see LICENSE)
 * json.h - 极简 JSON 解析/生成器 (C99, 无第三方依赖)
 *
 * 只覆盖 askai 需要的子集:
 *   - 解析: null / true / false / number / string(含 \uXXXX 转 UTF-8) / object / array
 *   - 生成: 带转义的字符串拼接
 * 不支持: 注释、尾逗号、NaN/Infinity
 */
#ifndef EAGENT_JSON_H
#define EAGENT_JSON_H

#include <stddef.h>

typedef enum {
    JSON_NULL = 0,
    JSON_BOOL,
    JSON_NUM,
    JSON_STR,
    JSON_ARR,
    JSON_OBJ
} json_type;

typedef struct json_value json_value;

struct json_value {
    json_type type;
    union {
        int         boolean;
        double      num;
        struct {
            char   *ptr;
            size_t  len;   /* 不含结尾 NUL */
        } str;
        struct {
            json_value **items;
            size_t       count;
        } arr;
        struct {
            char       **keys;   /* keys[i] 是第 i 个成员的键 */
            size_t      *keylen;
            json_value **vals;
            size_t       count;
        } obj;
    } u;
};

/* 解析失败返回 NULL, 并可通过 err 返回错误位置描述 */
json_value *json_parse(const char *text, size_t len, char *err, size_t errcap);
void        json_free(json_value *v);

/* 对象取值, 找不到返回 NULL */
const json_value *json_obj_get(const json_value *obj, const char *key);

/* 便捷读取: 类型不符或缺失时返回默认值 */
const char *json_get_str(const json_value *obj, const char *key, const char *def);
int         json_get_int(const json_value *obj, const char *key, int def);
int         json_get_bool(const json_value *obj, const char *key, int def);

/* 取嵌套对象, 如 json_get_obj(obj, "args") */
const json_value *json_get_obj(const json_value *obj, const char *key);
const json_value *json_get_arr(const json_value *obj, const char *key);

/* ---- 生成器 ---- */
typedef struct {
    char  *buf;
    size_t len;
    size_t cap;
    int    oom;      /* 置位后所有写入被丢弃 */
} json_writer;

void jw_init(json_writer *w, size_t initial_cap);
void jw_free(json_writer *w);
void jw_raw(json_writer *w, const char *s, size_t n);
void jw_cstr(json_writer *w, const char *s);

/*
 * 写字符串字面量, 长度编译期自动取 sizeof-1。
 * 手写长度极易算出 1-2 字节偏差导致 JSON 被截断,
 * 所以拼接 JSON 时一律用这个而不是 jw_raw。
 */
#define jw_raw_lit(w, lit) jw_raw((w), (lit), sizeof(lit) - 1u)
void jw_str(json_writer *w, const char *s);           /* 带引号+转义 */
void jw_strn(json_writer *w, const char *s, size_t n);
void jw_int(json_writer *w, long long v);
void jw_bool(json_writer *w, int v);
void jw_null(json_writer *w);
/* 生成 UTF-8 -> 安全 JSON 字符串的 key:value */
void jw_kv_str(json_writer *w, const char *key, const char *val);
void jw_kv_int(json_writer *w, const char *key, long long val);

/* 把 buf 中 GBK 字节序列转换为 UTF-8 (Windows 下 PowerShell 输出常是 GBK)
 * 返回 malloc 的 UTF-8 字符串, 调用方负责 free。失败时退化为原样拷贝。 */
char *gbk_to_utf8(const char *src, size_t srclen, size_t *outlen);
/* UTF-8 -> GBK, 反向转换 */
char *utf8_to_gbk(const char *src, size_t srclen, size_t *outlen);

/* 判断字节串是否是合法 UTF-8 (严格校验) */
int json_is_valid_utf8(const char *s, size_t n);

#endif /* EAGENT_JSON_H */
