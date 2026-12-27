/*
 * Copyright (C) 2026  zc113j  (GPL-3.0, see LICENSE)
 * platform.h - 平台抽象层
 *
 * 目标: 让上层代码不直接依赖 windows.h, 由这里统一分流。
 * 支持: Windows (x64) / Linux (x64, x86, arm)
 *
 * 约定:
 *   用 ASKAI_OS_WINDOWS / ASKAI_OS_LINUX 做条件编译, 不在业务代码里
 *   出现 #ifdef _WIN32。
 */
#ifndef ASKAI_PLATFORM_H
#define ASKAI_PLATFORM_H

/* ============================ 平台判定 ============================ */

#if defined(_WIN32) || defined(_WIN64)
#  define ASKAI_OS_WINDOWS 1
#else
#  define ASKAI_OS_LINUX 1
#endif

/* ============================ 导出符号 ============================ */

#ifdef ASKAI_OS_WINDOWS
#  ifdef ASKAI_CORE_EXPORTS
#    define ASKAI_API __declspec(dllexport)
#  else
#    define ASKAI_API __declspec(dllimport)
#  endif
#  define EAGENT_CALL __cdecl
#else
#  if defined(__GNUC__) && __GNUC__ >= 4
#    define ASKAI_API __attribute__((visibility("default")))
#  else
#    define ASKAI_API
#  endif
#  define EAGENT_CALL
#endif

/* ============================ 基础类型 ============================ */

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>

typedef int64_t  ea_time_t;
typedef uint64_t ea_size_t;
typedef uint32_t ea_pid_t;

/* ============================ CRT 差异兼容 ============================ */
/*
 * MSVC 把 POSIX 函数带下划线前缀暴露 (_strdup/_stricmp/_snprintf),
 * POSIX 系统上是 strdup/strcasecmp/snprintf。
 * 业务代码统一用不带下划线的名字, 由这里抹平, 避免每个 .c 里写 #ifdef。
 */
#ifdef ASKAI_OS_WINDOWS
#  define strdup   _strdup
#  define strcasecmp _stricmp
#  define strncasecmp _strnicmp
#endif

/* ============================ 平台能力 ============================ */

/*
 * 本编译目标是否支持桌面截图。
 * Linux 无头模式 (只做服务端) 不支持, 截图命令会返回明确错误。
 */
#if defined(ASKAI_OS_WINDOWS)
#  define ASKAI_HAS_SCREENSHOT 1
#elif defined(ASKAI_LINUX_HEADLESS)
#  define ASKAI_HAS_SCREENSHOT 0
#else
#  define ASKAI_HAS_SCREENSHOT 1
#endif

/* 平台名, 形如 "windows-x64" / "linux-arm64" */
const char *ea_platform_name(void);

/* 编译目标的 CPU 架构, 形如 "x64" / "x86" / "arm64" / "arm" */
const char *ea_arch_name(void);

/* ============================ 路径工具 ============================ */

/* 路径分隔符, Windows '\\', 其它 '/' */
char ea_path_sep(void);

/* 拼接路径, 写入 out (cap 为容量), 自动补分隔符。返回 out */
char *ea_path_join(char *out, size_t cap, const char *a, const char *b);

/* 保证目录存在 (递归创建) */
int ea_mkdir_p(const char *path);

/* 取临时目录 (不含尾分隔符), 失败返回 NULL */
int ea_temp_dir(char *out, size_t cap);

/* ============================ 目录列举 ============================ */

/*
 * 列举一个目录下的子目录与文件 (不含 . 和 ..), 按名字排序。
 * 返回 malloc 的数组, 调用方用 ea_dir_list_free 释放。
 * 失败 (目录不存在/无权限) 返回 NULL, 且 *count 置 0。
 */
typedef struct {
    char *name;        /* 文件名 (不含路径) */
    char *path;        /* 完整路径 */
    int   is_dir;
    long long size;
} ea_dir_entry;

ea_dir_entry *ea_list_dir(const char *path, int *count);

/* 释放 ea_list_dir 的结果 */
void ea_dir_list_free(ea_dir_entry *list, int count);

/* 取父目录路径 (写入 out)。已是根目录返回 0 表示没有父目录。 */
int ea_path_parent(const char *path, char *out, size_t cap);

/* ============================ 时间 ============================ */

/* 当前时间戳, 毫秒 */
ea_time_t ea_now_ms(void);

/* 睡眠 ms 毫秒 */
void ea_sleep_ms(int ms);

/* ============================ 进程 ============================ */

typedef struct {
    ea_pid_t pid;
    int      exit_code;
    int      timed_out;
    int      launched;
    char    *stdout_text;   /* UTF-8, malloc 分配 */
    size_t   stdout_len;
    char    *stderr_text;
    size_t   stderr_len;
} ea_proc_result;

void ea_proc_result_free(ea_proc_result *r);

/*
 * 运行一个命令并捕获输出。
 *   argv       : NULL 结尾的参数数组 (第一个是可执行文件)
 *   workdir    : 工作目录, 可为 NULL
 *   timeout_ms : 0 表示不限时
 *   show_window: 仅 Windows 有意义, 0=隐藏
 * 返回 0 成功 (不代表子进程退出码为 0)
 */
int ea_proc_run(const char *const argv[],
                const char *workdir,
                int         timeout_ms,
                int         show_window,
                ea_proc_result *result);

/* 杀掉进程及其子进程 */
int ea_proc_kill(ea_pid_t pid);

/*
 * 分离启动一个程序 (不等待它退出, 不捕获输出)。
 * 用于拉起浏览器这类"启动后要一直运行、且需要可见窗口"的进程。
 *
 * 与 ea_proc_run 的区别:
 *   ea_proc_run      同步等待 + 捕获输出 + show_window=0 时加 CREATE_NO_WINDOW
 *                    (子进程会被关进隐藏窗口站, 浏览器窗口永远不显示)
 *   ea_proc_spawn    立即返回, 子进程独立运行, 窗口正常可见
 *
 *   exe       : 可执行文件完整路径
 *   argv      : NULL 结尾的额外参数 (不含 exe 本身), 可为 NULL
 *   workdir   : 工作目录, 可为 NULL
 * 返回 0 成功, 并把子进程 pid 写入 *out_pid (可为 NULL)。
 */
int ea_proc_spawn(const char *exe,
                  const char *const argv[],
                  const char *workdir,
                  ea_pid_t *out_pid);

/* 按可执行文件名杀掉所有进程, 返回杀掉数量 */
int ea_proc_kill_by_name(const char *exe_name);

/*
 * 取得本平台执行命令用的 shell 与参数前缀。
 * Windows: {"powershell.exe", "-NoProfile", "-NonInteractive", "-ExecutionPolicy",
 *           "Bypass", "-Command", NULL}
 * Linux  : {"/bin/sh", "-c", NULL}
 * 返回 static 缓冲区, 不要 free。
 */
const char *const *ea_shell_argv(void);

/* shell 的名字, 用于日志, 如 "powershell" / "sh" */
const char *ea_shell_name(void);

#endif /* ASKAI_PLATFORM_H */
