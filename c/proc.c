/*
 * Copyright (C) 2026  zc113j  (GPL-3.0, see LICENSE)
 * proc.c - shell 脚本执行
 *
 * 设计: 把"脚本"翻译成 argv, 交给 platform.c 的 ea_proc_run。
 *   Windows : powershell.exe -NoProfile -NonInteractive -Command <script>
 *   Linux   : /bin/sh -c <script>
 *
 * 编码处理:
 *   Windows 的 PowerShell 输出常是 GBK, 需要转 UTF-8;
 *   Linux 原生 UTF-8, 不做转换。
 */
#include "proc.h"
#include "json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================ 临时目录 ============================ */

const char *proc_temp_dir(void) {
    static char buf[1024];
    static int inited = 0;

    if (!inited) {
        char base[1024];
        if (ea_temp_dir(base, sizeof(base)) == 0) {
            ea_path_join(buf, sizeof(buf), base, "askai");
        } else {
            snprintf(buf, sizeof(buf), "askai");
        }
        ea_mkdir_p(buf);
        inited = 1;
    }
    return buf;
}

/* ============================ UTF-8 检测 ============================ */

static int looks_like_utf8(const char *s, size_t n) {
    size_t i = 0;
    while (i < n) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x80) { i++; continue; }
        if ((c & 0xE0) == 0xC0) {
            if (i + 1 >= n || ((unsigned char)s[i + 1] & 0xC0) != 0x80) return 0;
            i += 2;
        } else if ((c & 0xF0) == 0xE0) {
            if (i + 2 >= n ||
                ((unsigned char)s[i + 1] & 0xC0) != 0x80 ||
                ((unsigned char)s[i + 2] & 0xC0) != 0x80) return 0;
            i += 3;
        } else if ((c & 0xF8) == 0xF0) {
            if (i + 3 >= n ||
                ((unsigned char)s[i + 1] & 0xC0) != 0x80 ||
                ((unsigned char)s[i + 2] & 0xC0) != 0x80 ||
                ((unsigned char)s[i + 3] & 0xC0) != 0x80) return 0;
            i += 4;
        } else {
            return 0;
        }
    }
    return 1;
}

/* ============================ 主实现 ============================ */

int proc_run_script(const char *script_utf8,
                    const char *workdir,
                    int         timeout_ms,
                    int         show_window,
                    const char *out_file,
                    ea_proc_result *result) {
    const char *const *shell;
    const char **argv = NULL;
    size_t nshell = 0;
    size_t i;
    int rc;
    char *wrapped = NULL;
    char *tmp_path = NULL;

    if (!script_utf8 || !result) return -1;
    memset(result, 0, sizeof(*result));

    shell = ea_shell_argv();
    while (shell[nshell]) nshell++;

    /* 需要 out_file 时, 落一个临时脚本再包一层重定向 */
    if (out_file && *out_file) {
        FILE *f;
        size_t need;

        tmp_path = (char *)malloc(1024);
        if (!tmp_path) {
            result->stderr_text = strdup("oom");
            return -1;
        }
#ifdef ASKAI_OS_WINDOWS
        ea_path_join(tmp_path, 1024, proc_temp_dir(), "ea_script.ps1");
#else
        ea_path_join(tmp_path, 1024, proc_temp_dir(), "ea_script.sh");
#endif

        f = fopen(tmp_path, "wb");
        if (!f) {
            free(tmp_path);
            result->stderr_text = strdup("cannot create temp script");
            return -1;
        }
        fwrite(script_utf8, 1, strlen(script_utf8), f);
        fclose(f);

        need = strlen(tmp_path) + strlen(out_file) + 64;
        wrapped = (char *)malloc(need);
        if (!wrapped) {
            free(tmp_path);
            result->stderr_text = strdup("oom");
            return -1;
        }
#ifdef ASKAI_OS_WINDOWS
        snprintf(wrapped, need, "& '%s' *> '%s'", tmp_path, out_file);
#else
        snprintf(wrapped, need, "sh '%s' > '%s' 2>&1", tmp_path, out_file);
#endif
    }

    /* 组装 argv: shell 前缀 + 脚本文本 */
    argv = (const char **)calloc(nshell + 2, sizeof(char *));
    if (!argv) {
        free(wrapped);
        free(tmp_path);
        result->stderr_text = strdup("oom");
        return -1;
    }
    for (i = 0; i < nshell; i++) argv[i] = shell[i];
    argv[nshell] = wrapped ? wrapped : script_utf8;
    argv[nshell + 1] = NULL;

    rc = ea_proc_run(argv, workdir, timeout_ms, show_window, result);

    free(wrapped);
    free(tmp_path);
    free((void *)argv);

#ifdef ASKAI_OS_WINDOWS
    /* PowerShell 输出可能是 GBK, 转 UTF-8 */
    if (result->stdout_text && result->stdout_len > 0 &&
        !looks_like_utf8(result->stdout_text, result->stdout_len)) {
        size_t newlen = 0;
        char *conv = gbk_to_utf8(result->stdout_text, result->stdout_len, &newlen);
        if (conv) {
            free(result->stdout_text);
            result->stdout_text = conv;
            result->stdout_len = newlen;
        }
    }
#else
    (void)looks_like_utf8;
#endif

    return rc;
}

int proc_kill_shell(ea_pid_t pid) {
    return ea_proc_kill(pid);
}

int proc_kill_by_name(const char *exe_name) {
    return ea_proc_kill_by_name(exe_name);
}
