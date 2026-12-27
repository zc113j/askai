/*
 * Copyright (C) 2026  zc113j  (GPL-3.0, see LICENSE)
 * proc.h - 进程执行 / shell 调用
 *
 * 这一层只负责"怎么组织命令并拿到输出", 实际的进程创建由
 * platform.c 提供 (Windows: CreateProcess, Linux: fork/exec)。
 */
#ifndef EAGENT_PROC_H
#define EAGENT_PROC_H

#include "platform.h"

/*
 * 运行一个命令行并捕获输出。
 *   script     : 要执行的脚本内容 (交给当前平台的 shell)
 *   workdir    : 工作目录, NULL 用当前目录
 *   timeout_ms : 0 表示不限时
 *   show_window: 仅 Windows 有意义 (0=隐藏, 5=正常, 6=最小化)
 *   out_file   : 非 NULL 时把输出同时写入该文件
 * 返回 0 成功 (不代表脚本退出码为 0)
 */
int proc_run_script(const char *script_utf8,
                    const char *workdir,
                    int         timeout_ms,
                    int         show_window,
                    const char *out_file,
                    ea_proc_result *result);

/* 临时工作目录 (自动创建), 静态缓冲区 */
const char *proc_temp_dir(void);

/* 杀掉 shell 进程 */
int proc_kill_shell(ea_pid_t pid);

/* 按名字杀进程, 返回数量 */
int proc_kill_by_name(const char *exe_name);

#endif /* EAGENT_PROC_H */
