/*
 * Copyright (C) 2026  zc113j  (GPL-3.0, see LICENSE)
 * selftest.c - C 内核自检程序
 *
 * 跨平台: 只用 platform.h 的抽象, 不直接调用 Windows API。
 * Linux 无头模式下跳过截图用例 (会单独断言"明确报错")。
 */
#include "platform.h"
#include "askai_core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ASKAI_OS_WINDOWS
#  include <windows.h>
#  include <direct.h>
#else
#  include <sys/stat.h>
#  include <unistd.h>
#endif

#define PBUF 1024

static int g_pass = 0;
static int g_fail = 0;

static void check(int cond, const char *what) {
    if (cond) {
        g_pass++;
        printf("  [PASS] %s\n", what);
    } else {
        g_fail++;
        printf("  [FAIL] %s\n", what);
    }
}

/* 响应里是否含某子串 */
static int json_has(const char *json, const char *needle) {
    return json && strstr(json, needle) != NULL;
}

/* 路径转义: 反斜杠 -> 双反斜杠, 供 JSON 字符串使用 */
static void json_escape_path(const char *in, char *out, size_t cap) {
    size_t o = 0;
    size_t i;
    for (i = 0; in && in[i] && o + 3 < cap; i++) {
        if (in[i] == '\\' || in[i] == '"') out[o++] = '\\';
        out[o++] = in[i];
    }
    out[o] = '\0';
}

/* 删除文件, 忽略失败 */
static void rm(const char *path) {
    if (!path) return;
    remove(path);
}

/* 取文件大小, 不存在返回 -1 */
static long long file_size(const char *path) {
    FILE *f = fopen(path, "rb");
    long long sz;
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    sz = (long long)ftell(f);
    fclose(f);
    return sz;
}

/* 建目录, 忽略已存在 */
static void mkdir_one(const char *path) {
    ea_mkdir_p(path);
}

static void write_text_file(const char *path, const char *content) {
    FILE *f = fopen(path, "wb");
    if (f) {
        fwrite(content, 1, strlen(content), f);
        fclose(f);
    }
}

int main(void) {
    char tmpdir[PBUF];
    char req[16384];
    char esc1[PBUF * 2];
    char esc2[PBUF * 2];
    char p1[PBUF];
    char p2[PBUF];
    char d1[PBUF], d2[PBUF];
    char sep;
    const char *r;

#ifdef ASKAI_OS_WINDOWS
    SetConsoleOutputCP(CP_UTF8);
#endif

    sep = ea_path_sep();

    printf("=== askai core self-test ===\n");
    printf("platform: %s\n", ea_platform_name());
    printf("arch    : %s\n", ea_arch_name());
    printf("version : %s\n", askai_version());
    printf("shell   : %s\n\n", ea_shell_name());

    if (ea_temp_dir(tmpdir, sizeof(tmpdir)) != 0) {
        printf("cannot get temp dir\n");
        return 1;
    }
    printf("temp: %s\n\n", tmpdir);

    /* ---- 1. ping ---- */
    printf("[1] ping\n");
    r = handle_command("{\"cmd\":\"ping\"}");
    check(r != NULL, "returns non-null");
    check(json_has(r, "\"ok\":true"), "ok:true");
    check(json_has(r, "askai core"), "has name");

    /* ---- 2. 错误处理 ---- */
    printf("\n[2] error handling\n");
    r = handle_command("{\"cmd\":\"no_such_command\"}");
    check(json_has(r, "\"ok\":false"), "unknown cmd -> ok:false");
    r = handle_command("{bad json");
    check(json_has(r, "\"ok\":false"), "bad json -> ok:false");
    r = handle_command("");
    check(json_has(r, "\"ok\":false"), "empty -> ok:false");

    /* ---- 3. run_ps (跨平台的命令执行) ---- */
    printf("\n[3] run_ps (shell 执行)\n");
#ifdef ASKAI_OS_WINDOWS
    r = handle_command(
        "{\"cmd\":\"run_ps\",\"args\":{\"script\":\"Write-Output 'hello-askai'\","
        "\"timeout_ms\":30000}}");
#else
    r = handle_command(
        "{\"cmd\":\"run_ps\",\"args\":{\"script\":\"echo hello-askai\","
        "\"timeout_ms\":30000}}");
#endif
    check(json_has(r, "\"ok\":true"), "ok:true");
    check(json_has(r, "hello-askai"), "stdout captured");
    check(json_has(r, "\"exit_code\":0"), "exit_code 0");

    /* 非零退出码 */
#ifdef ASKAI_OS_WINDOWS
    r = handle_command(
        "{\"cmd\":\"run_ps\",\"args\":{\"script\":\"exit 3\",\"timeout_ms\":30000}}");
#else
    r = handle_command(
        "{\"cmd\":\"run_ps\",\"args\":{\"script\":\"exit 3\",\"timeout_ms\":30000}}");
#endif
    check(json_has(r, "\"exit_code\":3"), "exit code 3 propagated");

    /* ---- 4. screen_info ---- */
    printf("\n[4] screen_info\n");
    r = handle_command("{\"cmd\":\"screen_info\"}");
    check(json_has(r, "\"ok\":true"), "ok:true");

    /* ---- 5. 截图 (平台相关) ---- */
    printf("\n[5] screenshot\n");
    ea_path_join(p1, sizeof(p1), tmpdir, "ea_selftest.jpg");
    rm(p1);
    json_escape_path(p1, esc1, sizeof(esc1));
    snprintf(req, sizeof(req),
             "{\"cmd\":\"screenshot\",\"args\":{\"path\":\"%s\",\"quality\":80}}",
             esc1);
    r = handle_command(req);
#if ASKAI_HAS_SCREENSHOT
    check(json_has(r, "\"ok\":true"), "ok:true");
    {
        long long sz = file_size(p1);
        printf("       screenshot size: %lld bytes\n", sz);
        check(sz > 1000, "file created and non-trivial");
    }
    rm(p1);
#else
    /* 无头模式: 应返回明确错误而不是崩溃 */
    check(json_has(r, "\"ok\":false"), "headless -> ok:false (expected)");
    check(json_has(r, "screenshot"), "error mentions screenshot");
    printf("       headless 模式, 截图按预期不可用\n");
#endif

    /* ---- 6. 文件读写 ---- */
    printf("\n[6] write_file / read_file\n");
    ea_path_join(p1, sizeof(p1), tmpdir, "ea_selftest.txt");
    json_escape_path(p1, esc1, sizeof(esc1));
    snprintf(req, sizeof(req),
             "{\"cmd\":\"write_file\",\"args\":{\"path\":\"%s\","
             "\"text\":\"line1\\nline2 中文\\n\"}}", esc1);
    r = handle_command(req);
    check(json_has(r, "\"ok\":true"), "write ok:true");

    snprintf(req, sizeof(req),
             "{\"cmd\":\"read_file\",\"args\":{\"path\":\"%s\"}}", esc1);
    r = handle_command(req);
    check(json_has(r, "line1"), "read back content");
    check(json_has(r, "中文"), "read back UTF-8 Chinese");
    rm(p1);

    /* ---- 7. 配置读写 ---- */
    printf("\n[7] cfg_set / cfg_get\n");
    ea_path_join(p1, sizeof(p1), tmpdir, "ea_selftest.ini");
    rm(p1);
    json_escape_path(p1, esc1, sizeof(esc1));

    snprintf(req, sizeof(req),
             "{\"cmd\":\"cfg_set\",\"args\":{\"ini\":\"%s\",\"section\":\"API\","
             "\"key\":\"API_key\",\"value\":\"sk-test-123\"}}", esc1);
    r = handle_command(req);
    check(json_has(r, "\"written\":true"), "cfg write ok");

    snprintf(req, sizeof(req),
             "{\"cmd\":\"cfg_get\",\"args\":{\"ini\":\"%s\",\"section\":\"API\","
             "\"key\":\"API_key\",\"default\":\"none\"}}", esc1);
    r = handle_command(req);
    check(json_has(r, "sk-test-123"), "cfg read back");

    snprintf(req, sizeof(req),
             "{\"cmd\":\"cfg_get\",\"args\":{\"ini\":\"%s\",\"section\":\"API\","
             "\"key\":\"missing\",\"default\":\"fallback\"}}", esc1);
    r = handle_command(req);
    check(json_has(r, "fallback"), "cfg default used");
    rm(p1);

    /* ---- 8. 目录比对 ---- */
    printf("\n[8] dir_diff\n");
    ea_path_join(d1, sizeof(d1), tmpdir, "ea_d1");
    ea_path_join(d2, sizeof(d2), tmpdir, "ea_d2");
    mkdir_one(d1);
    mkdir_one(d2);

    {
        char f[PBUF];
        ea_path_join(f, sizeof(f), d1, "same.txt");     write_text_file(f, "same");
        ea_path_join(f, sizeof(f), d2, "same.txt");     write_text_file(f, "same");
        ea_path_join(f, sizeof(f), d1, "onlyold.txt");  write_text_file(f, "old");
        ea_path_join(f, sizeof(f), d2, "onlynew.txt");  write_text_file(f, "new");
        ea_path_join(f, sizeof(f), d1, "changed.txt");  write_text_file(f, "aaaa");
        ea_path_join(f, sizeof(f), d2, "changed.txt");  write_text_file(f, "bbbbbbbb");
    }

    json_escape_path(d1, esc1, sizeof(esc1));
    json_escape_path(d2, esc2, sizeof(esc2));
    snprintf(req, sizeof(req),
             "{\"cmd\":\"dir_diff\",\"args\":{\"old_dir\":\"%s\",\"new_dir\":\"%s\"}}",
             esc1, esc2);
    r = handle_command(req);
    check(json_has(r, "\"ok\":true"), "ok:true");
    check(json_has(r, "onlynew.txt"), "added detected");
    check(json_has(r, "onlyold.txt"), "removed detected");
    check(json_has(r, "changed.txt"), "modified detected");

    /* ---- 9. 目录树 ---- */
    printf("\n[9] list_tree\n");
    snprintf(req, sizeof(req),
             "{\"cmd\":\"list_tree\",\"args\":{\"dir\":\"%s\"}}", esc2);
    r = handle_command(req);
    check(json_has(r, "\"ok\":true"), "ok:true");
    check(json_has(r, "same.txt"), "lists file");

    /* ---- 10. 进程终止 ---- */
    printf("\n[10] kill_ps\n");
    {
        char killreq[256];
        snprintf(killreq, sizeof(killreq),
                 "{\"cmd\":\"kill_ps\",\"args\":{\"name\":\"%s\"}}",
                 "definitely_not_running_xyz");
        r = handle_command(killreq);
    }
    check(json_has(r, "\"killed\":0"), "killed 0 for nonexistent");

    /* ---- 清理 ---- */
    {
        char f[PBUF];
        ea_path_join(f, sizeof(f), d2, "same.txt");     rm(f);
        ea_path_join(f, sizeof(f), d2, "onlynew.txt");  rm(f);
        ea_path_join(f, sizeof(f), d2, "changed.txt");  rm(f);
        ea_path_join(f, sizeof(f), d1, "same.txt");     rm(f);
        ea_path_join(f, sizeof(f), d1, "onlyold.txt");  rm(f);
        ea_path_join(f, sizeof(f), d1, "changed.txt");  rm(f);
#ifdef ASKAI_OS_WINDOWS
        _rmdir(d1);
        _rmdir(d2);
#else
        rmdir(d1);
        rmdir(d2);
#endif
    }
    (void)sep;

    printf("\n=== result: %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
