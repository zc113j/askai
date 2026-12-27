/*
 * Copyright (C) 2026  zc113j  (GPL-3.0, see LICENSE)
 * platform.c - 平台抽象层实现
 *
 * Windows 与 Linux 的差异都收敛在这个文件里, 上层不感知。
 */
#include "platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ASKAI_OS_WINDOWS
#  include <windows.h>
#  include <direct.h>
#  include <process.h>
#  include <tlhelp32.h>
#else
#  include <errno.h>
#  include <fcntl.h>
#  include <signal.h>
#  include <sys/stat.h>
#  include <sys/types.h>
#  include <sys/wait.h>
#  include <time.h>
#  include <unistd.h>
#  if defined(__linux__)
#    include <dirent.h>
#    include <spawn.h>
#  endif
extern char **environ;
#endif

/* ============================ 平台 / 架构名 ============================ */

const char *ea_arch_name(void) {
#if defined(__x86_64__) || defined(_M_X64)
    return "x64";
#elif defined(__i386__) || defined(_M_IX86)
    return "x86";
#elif defined(__aarch64__) || defined(_M_ARM64)
    return "arm64";
#elif defined(__arm__) || defined(_M_ARM)
    return "arm";
#else
    return "unknown";
#endif
}

const char *ea_platform_name(void) {
    static char buf[64];
#ifdef ASKAI_OS_WINDOWS
    const char *os = "windows";
#else
    const char *os = "linux";
#endif
    snprintf(buf, sizeof(buf), "%s-%s", os, ea_arch_name());
    return buf;
}

/* ============================ 路径 ============================ */

char ea_path_sep(void) {
#ifdef ASKAI_OS_WINDOWS
    return '\\';
#else
    return '/';
#endif
}

char *ea_path_join(char *out, size_t cap, const char *a, const char *b) {
    char sep;
    size_t len;

    if (!out || cap == 0) return out;
    out[0] = '\0';
    if (!a) a = "";
    if (!b) b = "";

    sep = ea_path_sep();
    len = strlen(a);

    /* a 已以分隔符结尾则不再补 */
    if (len > 0 && (a[len - 1] == '/' || a[len - 1] == '\\')) {
        snprintf(out, cap, "%s%s", a, b);
    } else if (len == 0) {
        snprintf(out, cap, "%s", b);
    } else {
        snprintf(out, cap, "%s%c%s", a, sep, b);
    }
    return out;
}

int ea_mkdir_p(const char *path) {
    if (!path || !*path) return -1;

#ifdef ASKAI_OS_WINDOWS
    {
        char tmp[1024];
        size_t i, n;
        snprintf(tmp, sizeof(tmp), "%s", path);
        n = strlen(tmp);
        for (i = 3; i < n; i++) {           /* 跳过 "C:\" */
            if (tmp[i] == '\\' || tmp[i] == '/') {
                char c = tmp[i];
                tmp[i] = '\0';
                _mkdir(tmp);
                tmp[i] = c;
            }
        }
        if (_mkdir(tmp) == 0 || errno == EEXIST) return 0;
        /* 已存在也算成功 */
        return -1;
    }
#else
    {
        char tmp[1024];
        size_t i, n;
        snprintf(tmp, sizeof(tmp), "%s", path);
        n = strlen(tmp);
        for (i = 1; i < n; i++) {
            if (tmp[i] == '/') {
                tmp[i] = '\0';
                mkdir(tmp, 0755);
                tmp[i] = '/';
            }
        }
        if (mkdir(tmp, 0755) == 0) return 0;
        if (errno == EEXIST) return 0;
        return -1;
    }
#endif
}

int ea_temp_dir(char *out, size_t cap) {
    if (!out || cap == 0) return -1;
    out[0] = '\0';

#ifdef ASKAI_OS_WINDOWS
    {
        DWORD n = GetTempPathA((DWORD)cap, out);
        if (n == 0 || n >= cap) return -1;
        /* 去掉尾部分隔符, 上层统一用 ea_path_join 拼接 */
        while (n > 0 && (out[n - 1] == '\\' || out[n - 1] == '/')) {
            out[--n] = '\0';
        }
        return 0;
    }
#else
    {
        const char *t = getenv("TMPDIR");
        if (!t || !*t) t = getenv("TMP");
        if (!t || !*t) t = getenv("TEMP");
        if (!t || !*t) t = "/tmp";
        snprintf(out, cap, "%s", t);
        return 0;
    }
#endif
}

/* ============================ 时间 ============================ */

ea_time_t ea_now_ms(void) {
#ifdef ASKAI_OS_WINDOWS
    return (ea_time_t)GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (ea_time_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
#endif
}

void ea_sleep_ms(int ms) {
    if (ms <= 0) return;
#ifdef ASKAI_OS_WINDOWS
    Sleep((DWORD)ms);
#else
    {
        struct timespec ts;
        ts.tv_sec = ms / 1000;
        ts.tv_nsec = (long)(ms % 1000) * 1000000L;
        nanosleep(&ts, NULL);
    }
#endif
}

/* ============================ 目录列举 ============================ */

#ifdef ASKAI_OS_WINDOWS
/* 定义在文件后半部分 (进程执行段) */
static WCHAR *ea_to_wide(const char *s);
#endif

static int cmp_entry(const void *a, const void *b) {
    const ea_dir_entry *x = (const ea_dir_entry *)a;
    const ea_dir_entry *y = (const ea_dir_entry *)b;
    /* 目录排在文件前面, 同类按名字不分大小写比较 */
    if (x->is_dir != y->is_dir) return x->is_dir ? -1 : 1;
    {
        const char *p = x->name;
        const char *q = y->name;
        while (*p && *q) {
            int cp = (*p >= 'a' && *p <= 'z') ? *p - 32 : *p;
            int cq = (*q >= 'a' && *q <= 'z') ? *q - 32 : *q;
            if (cp != cq) return cp - cq;
            p++; q++;
        }
        return (int)(unsigned char)*p - (int)(unsigned char)*q;
    }
}

void ea_dir_list_free(ea_dir_entry *list, int count) {
    int i;
    if (!list) return;
    for (i = 0; i < count; i++) {
        free(list[i].name);
        free(list[i].path);
    }
    free(list);
}

int ea_path_parent(const char *path, char *out, size_t cap) {
    size_t len;
    if (!path || !path[0] || !out || cap == 0) return 0;
    snprintf(out, cap, "%s", path);
    len = strlen(out);
    /* 去掉尾部分隔符 */
    while (len > 1 && (out[len - 1] == '\\' || out[len - 1] == '/')) {
        out[--len] = '\0';
    }
    /* Windows 盘符根 "C:\" 没有父目录 */
    if (len <= 3 && out[1] == ':') return 0;
    if (len <= 1) return 0;
    while (len > 0) {
        len--;
        if (out[len] == '\\' || out[len] == '/') {
            if (len == 2 && out[1] == ':') {
                out[3] = '\0';   /* 保留 "C:\" */
            } else {
                out[len] = '\0';
            }
            return 1;
        }
    }
    return 0;
}

#ifdef ASKAI_OS_WINDOWS

ea_dir_entry *ea_list_dir(const char *path, int *count) {
    WIN32_FIND_DATAW fd;
    HANDLE h;
    wchar_t *wpat = NULL;
    wchar_t *wpath = NULL;
    char pattern[1400];
    ea_dir_entry *list = NULL;
    int cap = 0, n = 0;

    if (count) *count = 0;
    if (!path || !path[0]) return NULL;

    snprintf(pattern, sizeof(pattern), "%s\\*", path);
    wpat = ea_to_wide(pattern);
    if (!wpat) return NULL;

    h = FindFirstFileW(wpat, &fd);
    free(wpat);
    if (h == INVALID_HANDLE_VALUE) return NULL;

    do {
        char name[1024];
        if (wcscmp(fd.cFileName, L".") == 0 ||
            wcscmp(fd.cFileName, L"..") == 0) continue;

        if (WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1,
                                name, sizeof(name), NULL, NULL) <= 0) {
            continue;
        }

        if (n >= cap) {
            int ncap = cap ? cap * 2 : 64;
            ea_dir_entry *nb = (ea_dir_entry *)realloc(
                list, (size_t)ncap * sizeof(ea_dir_entry));
            if (!nb) break;
            list = nb;
            cap = ncap;
        }

        list[n].name = strdup(name);
        list[n].path = (char *)malloc(2400);
        list[n].is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
        if (list[n].is_dir) {
            snprintf(list[n].path, 2400, "%s\\%s", path, name);
            list[n].size = 0;
        } else {
            snprintf(list[n].path, 2400, "%s\\%s", path, name);
            list[n].size = ((long long)fd.nFileSizeHigh << 32) |
                           (long long)fd.nFileSizeLow;
        }
        if (!list[n].name || !list[n].path) {
            free(list[n].name);
            free(list[n].path);
            break;
        }
        n++;
    } while (FindNextFileW(h, &fd));

    FindClose(h);
    free(wpath);

    if (n > 1) qsort(list, (size_t)n, sizeof(ea_dir_entry), cmp_entry);
    if (count) *count = n;
    return list;
}

#else /* ASKAI_OS_LINUX */

ea_dir_entry *ea_list_dir(const char *path, int *count) {
    DIR *d;
    struct dirent *ent;
    ea_dir_entry *list = NULL;
    int cap = 0, n = 0;

    if (count) *count = 0;
    if (!path || !path[0]) return NULL;

    d = opendir(path);
    if (!d) return NULL;

    while ((ent = readdir(d)) != NULL) {
        struct stat st;
        char full[2400];
        int is_dir = 0;
        long long sz = 0;

        if (strcmp(ent->d_name, ".") == 0 ||
            strcmp(ent->d_name, "..") == 0) continue;

        snprintf(full, sizeof(full), "%s/%s", path, ent->d_name);
        if (stat(full, &st) == 0) {
            is_dir = S_ISDIR(st.st_mode) ? 1 : 0;
            sz = (long long)st.st_size;
        }

        if (n >= cap) {
            int ncap = cap ? cap * 2 : 64;
            ea_dir_entry *nb = (ea_dir_entry *)realloc(
                list, (size_t)ncap * sizeof(ea_dir_entry));
            if (!nb) break;
            list = nb;
            cap = ncap;
        }

        list[n].name = strdup(ent->d_name);
        list[n].path = (char *)malloc(2400);
        list[n].is_dir = is_dir;
        list[n].size = sz;
        if (!list[n].name || !list[n].path) {
            free(list[n].name);
            free(list[n].path);
            break;
        }
        snprintf(list[n].path, 2400, "%s", full);
        n++;
    }

    closedir(d);
    if (n > 1) qsort(list, (size_t)n, sizeof(ea_dir_entry), cmp_entry);
    if (count) *count = n;
    return list;
}

#endif /* ASKAI_OS_WINDOWS */

/* ============================ 进程结果 ============================ */

void ea_proc_result_free(ea_proc_result *r) {
    if (!r) return;
    free(r->stdout_text);
    free(r->stderr_text);
    memset(r, 0, sizeof(*r));
}

/* ============================ shell ============================ */

#ifdef ASKAI_OS_WINDOWS
static const char *const g_shell_argv[] = {
    "powershell.exe", "-NoProfile", "-NonInteractive",
    "-ExecutionPolicy", "Bypass", "-Command", NULL
};
#else
static const char *const g_shell_argv[] = {
    "/bin/sh", "-c", NULL
};
#endif

const char *const *ea_shell_argv(void) {
    return g_shell_argv;
}

const char *ea_shell_name(void) {
#ifdef ASKAI_OS_WINDOWS
    return "powershell";
#else
    return "sh";
#endif
}

/* ============================ 进程执行: Windows ============================ */

#ifdef ASKAI_OS_WINDOWS

static WCHAR *ea_to_wide(const char *s) {
    int n;
    WCHAR *w;
    if (!s) return NULL;
    n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) return NULL;
    w = (WCHAR *)malloc((size_t)n * sizeof(WCHAR));
    if (!w) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n) <= 0) {
        free(w);
        return NULL;
    }
    return w;
}

/* 把 argv 拼成命令行 (Windows 必须传字符串) */
static char *ea_build_cmdline(const char *const argv[]) {
    size_t cap = 4096, len = 0;
    char *buf = (char *)malloc(cap);
    int i;

    if (!buf) return NULL;
    buf[0] = '\0';

    for (i = 0; argv[i]; i++) {
        size_t need = strlen(argv[i]) + 4;
        if (len + need + 1 > cap) {
            char *nb;
            while (len + need + 1 > cap) cap *= 2;
            nb = (char *)realloc(buf, cap);
            if (!nb) { free(buf); return NULL; }
            buf = nb;
        }
        if (i) buf[len++] = ' ';
        /* 含空格则加引号 */
        if (strchr(argv[i], ' ')) {
            int n = snprintf(buf + len, cap - len, "\"%s\"", argv[i]);
            if (n > 0) len += (size_t)n;
        } else {
            int n = snprintf(buf + len, cap - len, "%s", argv[i]);
            if (n > 0) len += (size_t)n;
        }
    }
    return buf;
}

static char *ea_normalize_output(const char *raw, size_t rawlen, size_t *outlen) {
    /* Windows: 输出可能是 GBK, 交给调用方 (proc.c) 判断, 这里原样返回 */
    char *p;
    if (!raw || rawlen == 0) {
        if (outlen) *outlen = 0;
        p = (char *)malloc(1);
        if (p) p[0] = '\0';
        return p;
    }
    p = (char *)malloc(rawlen + 1);
    if (!p) { if (outlen) *outlen = 0; return NULL; }
    memcpy(p, raw, rawlen);
    p[rawlen] = '\0';
    if (outlen) *outlen = rawlen;
    return p;
}

int ea_proc_run(const char *const argv[],
                const char *workdir,
                int         timeout_ms,
                int         show_window,
                ea_proc_result *result) {
    SECURITY_ATTRIBUTES sa;
    HANDLE rd = NULL, wr = NULL;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    WCHAR *wcmd = NULL, *wdir = NULL;
    char *cmdline = NULL;
    char *raw = NULL;
    size_t rawlen = 0, rawcap = 0;
    DWORD start_tick;
    int timed_out = 0;
    int rc = 0;

    if (!result || !argv || !argv[0]) return -1;
    memset(result, 0, sizeof(*result));

    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;

    if (!CreatePipe(&rd, &wr, &sa, 1 << 20)) {
        result->stderr_text = _strdup("CreatePipe failed");
        return -1;
    }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.hStdOutput = wr;
    si.hStdError = wr;
    si.hStdInput = NULL;
    si.wShowWindow = (WORD)(show_window > 0 ? show_window : SW_HIDE);

    memset(&pi, 0, sizeof(pi));

    cmdline = ea_build_cmdline(argv);
    if (!cmdline) {
        CloseHandle(rd); CloseHandle(wr);
        result->stderr_text = _strdup("build cmdline failed");
        return -1;
    }
    wcmd = ea_to_wide(cmdline);
    if (!wcmd) {
        CloseHandle(rd); CloseHandle(wr);
        free(cmdline);
        result->stderr_text = _strdup("cmdline encoding failed");
        return -1;
    }
    if (workdir) wdir = ea_to_wide(workdir);

    {
        DWORD flags = CREATE_UNICODE_ENVIRONMENT;
        if (si.wShowWindow == SW_HIDE) flags |= CREATE_NO_WINDOW;

        if (!CreateProcessW(NULL, wcmd, NULL, NULL, TRUE, flags, NULL,
                            wdir, &si, &pi)) {
            char msg[256];
            snprintf(msg, sizeof(msg), "CreateProcess failed: error %lu",
                     (unsigned long)GetLastError());
            result->stderr_text = _strdup(msg);
            CloseHandle(rd); CloseHandle(wr);
            free(wcmd); free(wdir); free(cmdline);
            return -1;
        }
    }

    free(wcmd);
    free(wdir);
    free(cmdline);
    CloseHandle(wr);
    wr = NULL;

    result->launched = 1;
    result->pid = (ea_pid_t)pi.dwProcessId;

    start_tick = (DWORD)ea_now_ms();
    for (;;) {
        DWORD avail = 0;
        char chunk[8192];
        DWORD got = 0;

        if (PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL) && avail > 0) {
            if (!ReadFile(rd, chunk, sizeof(chunk), &got, NULL)) break;
            if (got == 0) break;
            if (rawlen + got + 1 > rawcap) {
                size_t ncap = rawcap ? rawcap * 2 : 65536;
                char *nb;
                while (ncap < rawlen + got + 1) ncap *= 2;
                nb = (char *)realloc(raw, ncap);
                if (!nb) { rc = -2; break; }
                raw = nb; rawcap = ncap;
            }
            memcpy(raw + rawlen, chunk, got);
            rawlen += got;
            continue;
        }

        if (WaitForSingleObject(pi.hProcess, 20) == WAIT_OBJECT_0) {
            if (!PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL) || avail == 0) break;
            continue;
        }

        if (timeout_ms > 0 && (int)((DWORD)ea_now_ms() - start_tick) > timeout_ms) {
            timed_out = 1;
            ea_proc_kill((ea_pid_t)pi.dwProcessId);
            break;
        }
    }

    if (!timed_out) WaitForSingleObject(pi.hProcess, 5000);
    {
        DWORD code = 0;
        if (GetExitCodeProcess(pi.hProcess, &code)) result->exit_code = (int)code;
    }
    result->timed_out = timed_out;

    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(rd);

    result->stdout_text = ea_normalize_output(raw, rawlen, &result->stdout_len);
    free(raw);
    if (!result->stdout_text) result->stdout_text = _strdup("");
    return rc;
}

int ea_proc_kill(ea_pid_t pid) {
    HANDLE snap;
    PROCESSENTRY32W pe;
    ea_pid_t *kids = NULL;
    size_t nkids = 0, cap = 0, i;
    int killed = 0;

    if (pid == 0) return 0;

    snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                if (pe.th32ParentProcessID == pid) {
                    if (nkids >= cap) {
                        size_t ncap = cap ? cap * 2 : 16;
                        ea_pid_t *nb = (ea_pid_t *)realloc(kids, ncap * sizeof(ea_pid_t));
                        if (!nb) break;
                        kids = nb; cap = ncap;
                    }
                    kids[nkids++] = (ea_pid_t)pe.th32ProcessID;
                }
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }
    for (i = 0; i < nkids; i++) ea_proc_kill(kids[i]);
    free(kids);

    {
        HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, (DWORD)pid);
        if (h) {
            if (TerminateProcess(h, 1)) killed = 1;
            WaitForSingleObject(h, 3000);
            CloseHandle(h);
        }
    }
    return killed;
}

int ea_proc_kill_by_name(const char *exe_name) {
    HANDLE snap;
    PROCESSENTRY32W pe;
    WCHAR *want;
    int killed = 0;
    DWORD self = GetCurrentProcessId();

    if (!exe_name) return 0;
    want = ea_to_wide(exe_name);
    if (!want) return 0;

    snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) { free(want); return 0; }

    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID == self) continue;
            if (_wcsicmp(pe.szExeFile, want) != 0) continue;
            {
                HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE,
                                       pe.th32ProcessID);
                if (h) {
                    if (TerminateProcess(h, 1)) killed++;
                    WaitForSingleObject(h, 3000);
                    CloseHandle(h);
                }
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    free(want);
    return killed;
}

/*
 * 分离启动 (Windows)。
 * 直接 CreateProcessW, 不经过 shell, 不等待, 窗口正常显示。
 * 拉起浏览器必须用这个: 走 ea_proc_run 会因为 CREATE_NO_WINDOW
 * 让子进程进入隐藏窗口站, 浏览器进程存在但永远不显示窗口。
 */
int ea_proc_spawn(const char *exe,
                  const char *const argv[],
                  const char *workdir,
                  ea_pid_t *out_pid) {
    char *cmdline;
    wchar_t *wcmd = NULL;
    wchar_t *wdir = NULL;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    int i;
    size_t cap = 4096, len = 0;
    int rc = -1;

    if (out_pid) *out_pid = 0;
    if (!exe || !exe[0]) return -1;

    /* 拼命令行: 可执行文件 + 参数 */
    cmdline = (char *)malloc(cap);
    if (!cmdline) return -1;
    cmdline[0] = '\0';

    {
        int n = snprintf(cmdline, cap, "\"%s\"", exe);
        if (n > 0) len = (size_t)n;
    }

    if (argv) {
        for (i = 0; argv[i]; i++) {
            size_t need = strlen(argv[i]) + 4;
            if (len + need + 1 > cap) {
                char *nb;
                while (len + need + 1 > cap) cap *= 2;
                nb = (char *)realloc(cmdline, cap);
                if (!nb) { free(cmdline); return -1; }
                cmdline = nb;
            }
            cmdline[len++] = ' ';
            if (strchr(argv[i], ' ')) {
                int n = snprintf(cmdline + len, cap - len, "\"%s\"", argv[i]);
                if (n > 0) len += (size_t)n;
            } else {
                int n = snprintf(cmdline + len, cap - len, "%s", argv[i]);
                if (n > 0) len += (size_t)n;
            }
        }
    }

    wcmd = ea_to_wide(cmdline);
    free(cmdline);
    if (!wcmd) return -1;

    if (workdir && workdir[0]) {
        wdir = ea_to_wide(workdir);
    }

    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    /* 不加 STARTF_USESTDHANDLES, 也不加 CREATE_NO_WINDOW:
       让子进程继承正常的窗口站, 浏览器才能显示界面 */
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_SHOWNORMAL;

    memset(&pi, 0, sizeof(pi));

    if (CreateProcessW(NULL, wcmd, NULL, NULL, FALSE, 0, NULL,
                       wdir, &si, &pi)) {
        if (out_pid) *out_pid = (ea_pid_t)pi.dwProcessId;
        /* 不等待, 立刻关闭句柄释放资源 */
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        rc = 0;
    }

    free(wcmd);
    free(wdir);
    return rc;
}

/* ============================ 进程执行: POSIX ============================ */

#else /* ASKAI_OS_LINUX */

int ea_proc_run(const char *const argv[],
                const char *workdir,
                int         timeout_ms,
                int         show_window,
                ea_proc_result *result) {
    int pipefd[2];
    pid_t pid;
    char *raw = NULL;
    size_t rawlen = 0, rawcap = 0;
    ea_time_t start;
    int timed_out = 0;
    int status = 0;
    int rc = 0;
    int reaped = 0;       /* 是否已 waitpid 回收过子进程 */

    (void)show_window;   /* POSIX 无窗口概念 */

    if (!result || !argv || !argv[0]) return -1;
    memset(result, 0, sizeof(*result));

    if (pipe(pipefd) != 0) {
        result->stderr_text = strdup("pipe failed");
        return -1;
    }

    pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        result->stderr_text = strdup("fork failed");
        return -1;
    }

    if (pid == 0) {
        /* 子进程: 独立进程组, 便于整组杀 */
        setpgid(0, 0);
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        dup2(pipefd[1], STDERR_FILENO);
        if (pipefd[1] > STDERR_FILENO) close(pipefd[1]);

        if (workdir && *workdir) {
            if (chdir(workdir) != 0) _exit(127);
        }
        execvp(argv[0], (char *const *)argv);
        _exit(127);   /* exec 失败 */
    }

    /* 父进程 */
    setpgid(pid, pid);
    close(pipefd[1]);
    result->launched = 1;
    result->pid = (ea_pid_t)pid;

    start = ea_now_ms();
    for (;;) {
        char chunk[8192];
        ssize_t got;
        fd_set rfds;
        struct timeval tv;
        int sel;

        FD_ZERO(&rfds);
        FD_SET(pipefd[0], &rfds);
        tv.tv_sec = 0;
        tv.tv_usec = 20000;   /* 20ms */

        sel = select(pipefd[0] + 1, &rfds, NULL, NULL, &tv);
        if (sel > 0 && FD_ISSET(pipefd[0], &rfds)) {
            got = read(pipefd[0], chunk, sizeof(chunk));
            if (got > 0) {
                if (rawlen + (size_t)got + 1 > rawcap) {
                    size_t ncap = rawcap ? rawcap * 2 : 65536;
                    char *nb;
                    while (ncap < rawlen + (size_t)got + 1) ncap *= 2;
                    nb = (char *)realloc(raw, ncap);
                    if (!nb) { rc = -2; break; }
                    raw = nb; rawcap = ncap;
                }
                memcpy(raw + rawlen, chunk, (size_t)got);
                rawlen += (size_t)got;
                continue;
            }
            if (got == 0) break;   /* EOF */
            break;                 /* read 出错 */
        }

        {
            pid_t w = waitpid(pid, &status, WNOHANG);
            if (w == pid) {
                reaped = 1;
                /* 进程结束, 把管道剩余读完 */
                for (;;) {
                    char rest[8192];
                    ssize_t g = read(pipefd[0], rest, sizeof(rest));
                    if (g <= 0) break;
                    if (rawlen + (size_t)g + 1 > rawcap) {
                        size_t ncap = rawcap ? rawcap * 2 : 65536;
                        char *nb;
                        while (ncap < rawlen + (size_t)g + 1) ncap *= 2;
                        nb = (char *)realloc(raw, ncap);
                        if (!nb) { rc = -2; break; }
                        raw = nb; rawcap = ncap;
                    }
                    memcpy(raw + rawlen, rest, (size_t)g);
                    rawlen += (size_t)g;
                }
                break;
            }
        }

        if (timeout_ms > 0 && (int)(ea_now_ms() - start) > timeout_ms) {
            timed_out = 1;
            ea_proc_kill((ea_pid_t)pid);
            waitpid(pid, &status, 0);
            reaped = 1;
            break;
        }
    }

    close(pipefd[0]);

    /*
     * 若因管道 EOF 退出 (子进程已关 stdout/stderr 但尚未被回收),
     * 这里必须补一次 waitpid, 否则 status 保持初始值 0,
     * 导致非零退出码被吞掉。
     * 用 reaped 标志判断是否已回收过, 比看 exit_code 可靠 —— 子进程
     * 正常退出码 0 和"还没回收"值都是 0, 无法区分。
     */
    if (!timed_out && !reaped) {
        int st2 = 0;
        pid_t w;
        for (;;) {
            w = waitpid(pid, &st2, 0);
            if (w == pid) { status = st2; reaped = 1; break; }
            if (w < 0 && errno == EINTR) continue;
            break;
        }
    }

    if (reaped) {
        if (WIFEXITED(status)) result->exit_code = WEXITSTATUS(status);
        else if (WIFSIGNALED(status)) result->exit_code = 128 + WTERMSIG(status);
    }
    result->timed_out = timed_out;

    /* POSIX 输出本就是 UTF-8 (除非用户程序自己输出 GBK), 原样返回 */
    if (raw) {
        char *p = (char *)malloc(rawlen + 1);
        if (p) {
            memcpy(p, raw, rawlen);
            p[rawlen] = '\0';
            result->stdout_text = p;
            result->stdout_len = rawlen;
        }
        free(raw);
    }
    if (!result->stdout_text) result->stdout_text = strdup("");

    return rc;
}

/*
 * 分离启动 (POSIX)。
 * fork + exec, 父进程立即返回, 子进程脱离会话独立运行。
 */
int ea_proc_spawn(const char *exe,
                  const char *const argv[],
                  const char *workdir,
                  ea_pid_t *out_pid) {
    pid_t pid;

    if (out_pid) *out_pid = 0;
    if (!exe || !exe[0]) return -1;

    pid = fork();
    if (pid < 0) return -1;

    if (pid == 0) {
        /* 子进程: 脱离会话, 重定向到 /dev/null */
        int fd;
        setsid();
        fd = open("/dev/null", O_RDWR);
        if (fd >= 0) {
            dup2(fd, STDIN_FILENO);
            dup2(fd, STDOUT_FILENO);
            dup2(fd, STDERR_FILENO);
            if (fd > STDERR_FILENO) close(fd);
        }
        if (workdir && workdir[0]) {
            if (chdir(workdir) != 0) _exit(127);
        }
        if (argv && argv[0]) {
            execvp(exe, (char *const *)argv);
        } else {
            char *a[2];
            a[0] = (char *)exe;
            a[1] = NULL;
            execvp(exe, a);
        }
        _exit(127);
    }

    if (out_pid) *out_pid = (ea_pid_t)pid;
    return 0;
}

int ea_proc_kill(ea_pid_t pid) {
    if (pid == 0) return 0;
    /* 负的 pid 表示整个进程组 (setpgid 设过) */
    if (kill(-(pid_t)pid, SIGTERM) == 0) {
        ea_sleep_ms(150);
        kill(-(pid_t)pid, SIGKILL);
        return 1;
    }
    if (kill((pid_t)pid, SIGTERM) == 0) {
        ea_sleep_ms(150);
        kill((pid_t)pid, SIGKILL);
        return 1;
    }
    return 0;
}

int ea_proc_kill_by_name(const char *exe_name) {
    /*
     * Linux 下按名字杀进程需要遍历 /proc。
     * 只用于 PowerShell 这类急停场景, Linux 上一般是 sh,
     * 保守起见: 杀掉本进程组之外的同名进程。
     */
    DIR *d;
    struct dirent *ent;
    int killed = 0;
    pid_t self = getpid();

    if (!exe_name) return 0;
    d = opendir("/proc");
    if (!d) return 0;

    while ((ent = readdir(d)) != NULL) {
        char path[512], line[512];
        FILE *f;
        pid_t p;

        p = (pid_t)atoi(ent->d_name);
        if (p <= 0 || p == self) continue;

        snprintf(path, sizeof(path), "/proc/%d/comm", p);
        f = fopen(path, "r");
        if (!f) continue;
        if (fgets(line, sizeof(line), f)) {
            size_t n = strlen(line);
            while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';
            if (n > 0 && strcmp(line, exe_name) == 0) {
                if (kill(p, SIGTERM) == 0) killed++;
            }
        }
        fclose(f);
    }
    closedir(d);
    return killed;
}

#endif /* ASKAI_OS_WINDOWS / ASKAI_OS_LINUX */
