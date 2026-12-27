/*
 * Copyright (C) 2026  zc113j  (GPL-3.0, see LICENSE)
 * tools.h - 工具协议 (对应原版 EAgent 的"识别头/识别尾"机制)
 *
 * 原版通过注释标记从 AI 回复文本里截取工具调用:
 *
 *     # EAgent_ps_识别头_完全保留本行注释
 *     <PowerShell 脚本>
 *     # EAgent_ps_识别尾_完全保留本行注释
 *
 * 本模块沿用完全相同的标记, 因此原版的提示词和内置 skill 无需修改。
 * 这些标记是 AI 提示词契约的一部分, 绝对不要改名。
 *
 * 提供的工具:
 *   ps        执行 PowerShell 命令
 *   upload    上传本地文件给 AI
 *   getjpg    屏幕截图回传
 *   zoom      图片放大 (切分后回传)
 */
#ifndef ASKAI_TOOLS_H
#define ASKAI_TOOLS_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 一次工具调用 */
typedef struct {
    char  name[16];      /* "ps" / "upload" / "getjpg" / "zoom" */
    char *payload;       /* malloc, 需 free */
    size_t payload_len;
} tool_call;

/* 工具执行结果 */
typedef struct {
    int   ok;
    char *message;       /* malloc, 需 free */
    char **files;        /* malloc 数组, 每个元素 malloc */
    size_t nfiles;
    int   exit_code;
    int   timed_out;
} tool_result;

void tool_result_free(tool_result *r);

/*
 * 从 AI 回复里找第一个工具调用。
 * 按声明顺序检测 (ps -> upload -> getjpg -> zoom)。
 * 找到返回 1 并填充 call, 否则返回 0。
 */
int tool_find_call(const char *reply, tool_call *call);

void tool_call_free(tool_call *c);

/*
 * 解析上传工具里的文件路径列表。
 * 原版格式: agent_上传文件_head('D:\1.jpg','C:\2.doc')agent_上传文件_end
 * 返回 malloc 的路径数组, *count 写入数量。
 */
char **tool_parse_upload_paths(const char *payload, size_t *count);

void tool_free_paths(char **paths, size_t count);

/* 网页版单次最多上传文件数 */
#define TOOL_MAX_UPLOAD_FILES 20

/* 执行工具。workdir 为工作目录, allow_auto 跳过 ps 确认。 */
void tool_execute(const tool_call *call,
                  const char *workdir,
                  int allow_auto,
                  tool_result *out);

/* 各工具单独入口 (便于测试) */
void tool_exec_ps(const char *payload, const char *workdir,
                  int timeout_ms, int show_window, tool_result *out);
void tool_exec_upload(const char *payload, tool_result *out);
void tool_exec_getjpg(const char *workdir, int quality, tool_result *out);
void tool_exec_zoom(const char *payload, const char *workdir,
                    int grid, int scale, tool_result *out);

/* 把结果编码成给前端的事件 JSON (malloc) */
char *tool_result_to_event_json(const char *name, const tool_result *r);

#ifdef __cplusplus
}
#endif

#endif /* ASKAI_TOOLS_H */
