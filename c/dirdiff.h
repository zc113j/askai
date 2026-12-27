/*
 * Copyright (C) 2026  zc113j  (GPL-3.0, see LICENSE)
 * dirdiff.h - 目录比对 (对应原版 子程序_目录比对工具)
 */
#ifndef EAGENT_DIRDIFF_H
#define EAGENT_DIRDIFF_H

#include <stddef.h>

/*
 * 递归比对两个目录。
 *   dir_old / dir_new : UTF-8 路径
 *   max_entries       : 最多返回多少条差异, 0 表示不限
 *   out_json          : 输出 JSON 字符串 (malloc, 调用方 free)
 * 输出结构:
 *   {"ok":true,"added":[...],"removed":[...],"modified":[...],
 *    "same_count":N,"scan_errors":[...]}
 *   每条形如 {"path":"相对\\路径","size":123,"mtime":"2026-12-06 12:00:00"}
 * 返回 0 成功
 */
int dirdiff_compare(const char *dir_old, const char *dir_new,
                    int max_entries, char **out_json, char *err, int errcap);

/* 列出目录树为 JSON (对应原版 call_reload_title 的目录刷新) */
int dirdiff_list_tree(const char *dir, int max_depth, int max_entries,
                      char **out_json, char *err, int errcap);

#endif /* EAGENT_DIRDIFF_H */
