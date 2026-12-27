/*
 * Copyright (C) 2026  zc113j  (GPL-3.0, see LICENSE)
 * askai_core.h - askai C 内核公开接口
 *
 * 设计原则:
 *   1. 纯 C ABI, 不依赖 Python 头文件 -> Python 侧用 ctypes 直接调用
 *   2. 单一入口 handle_command(JSON) -> const char* (JSON)
 *   3. 返回的字符串由 C 内部静态缓冲区持有, 调用方不可 free
 *      下一次调用会覆盖 -> Python 侧需立即拷贝
 */
#ifndef ASKAI_CORE_H
#define ASKAI_CORE_H

#include "platform.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 返回缓冲区大小: 16 MB, 足够容纳目录 diff / 文件树 JSON */
#define ASKAI_RESULT_CAP (16u * 1024u * 1024u)

/*
 * 核心入口。
 *   json_in : 请求 JSON, 形如 {"cmd":"run_ps","args":{...}}
 *   return  : 响应 JSON, 形如 {"ok":true,"data":...}
 *             或 {"ok":false,"error":"..."}
 * 线程安全: 内部串行化, 可多线程调用但结果缓冲区共享
 */
ASKAI_API const char *handle_command(const char *json_in);

/* 版本号, 便于 Python 侧校验 DLL 是否匹配 */
ASKAI_API const char *askai_version(void);

#ifdef __cplusplus
}
#endif

#endif /* ASKAI_CORE_H */
