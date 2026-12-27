/*
 * Copyright (C) 2026  zc113j  (GPL-3.0, see LICENSE)
 * dirdiff.c - 目录比对 / 目录树列举 (跨平台)
 *
 * 遍历用 POSIX dirent / Windows FindFirstFile 两套实现,
 * 但对外暴露同一套 entry_t, 上层逻辑 (排序/归并/出 JSON) 完全共享。
 *
 * 相对路径统一用 '/' 分隔, 保证同一比对在 Windows 和 Linux 上结果可比。
 */
#include "dirdiff.h"
#include "json.h"
#include "platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>

#ifdef ASKAI_OS_WINDOWS
#  include <windows.h>
#else
#  include <dirent.h>
#  include <strings.h>
#  include <unistd.h>
#endif

#define LIT(s) (sizeof(s) - 1u)
#define PATH_CAP 2048

/* ============================ 数据结构 ============================ */

typedef struct {
    char      *rel;       /* 相对路径, 小写, '/' 分隔 (用于比较) */
    char      *rel_show;  /* 原始大小写 */
    long long  size;
    long long  mtime;     /* Unix 秒 */
} entry_t;

typedef struct {
    entry_t *items;
    size_t   count;
    size_t   cap;
} entry_list;

static void el_init(entry_list *l) {
    l->items = NULL;
    l->count = l->cap = 0;
}

static void el_free(entry_list *l) {
    size_t i;
    for (i = 0; i < l->count; i++) {
        free(l->items[i].rel);
        free(l->items[i].rel_show);
    }
    free(l->items);
    el_init(l);
}

static entry_t *el_push(entry_list *l) {
    if (l->count >= l->cap) {
        size_t ncap = l->cap ? l->cap * 2 : 256;
        entry_t *nb = (entry_t *)realloc(l->items, ncap * sizeof(entry_t));
        if (!nb) return NULL;
        l->items = nb;
        l->cap = ncap;
    }
    memset(&l->items[l->count], 0, sizeof(entry_t));
    return &l->items[l->count++];
}

/* ============================ 工具 ============================ */

static char *dup_str(const char *s) {
    size_t n;
    char *p;
    if (!s) return NULL;
    n = strlen(s);
    p = (char *)malloc(n + 1);
    if (p) memcpy(p, s, n + 1);
    return p;
}

static void lower_ascii(char *s) {
    for (; s && *s; s++) {
        if (*s >= 'A' && *s <= 'Z') *s = (char)(*s - 'A' + 'a');
    }
}

static void mtime_str(long long t, char *out, size_t cap) {
    time_t tt = (time_t)t;
    struct tm tmv;
#ifdef ASKAI_OS_WINDOWS
    if (localtime_s(&tmv, &tt) != 0) {
        snprintf(out, cap, "-");
        return;
    }
#else
    if (!localtime_r(&tt, &tmv)) {
        snprintf(out, cap, "-");
        return;
    }
#endif
    snprintf(out, cap, "%04d-%02d-%02d %02d:%02d:%02d",
             tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
             tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
}

/* 需要跳过的目录名 (逐层缓存会造成海量噪音) */
static int should_skip_dir(const char *name) {
    static const char *skip[] = {
        ".git", ".svn", ".hg", "node_modules", "__pycache__",
        ".idea", ".vscode", "$RECYCLE.BIN", ".DS_Store",
        NULL
    };
    int i;
#ifdef ASKAI_OS_WINDOWS
    for (i = 0; skip[i]; i++) {
        if (strcasecmp(name, skip[i]) == 0) return 1;
    }
#else
    for (i = 0; skip[i]; i++) {
        if (strcasecmp(name, skip[i]) == 0) return 1;
    }
#endif
    return 0;
}

/* 判断目录是否存在 */
static int dir_exists(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return 0;
#ifdef ASKAI_OS_WINDOWS
    return (st.st_mode & _S_IFDIR) != 0;
#else
    return S_ISDIR(st.st_mode);
#endif
}

/* ============================ 递归遍历: Windows ============================ */

#ifdef ASKAI_OS_WINDOWS

static WCHAR *u2w(const char *s) {
    int n;
    WCHAR *w;
    if (!s) return NULL;
    n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) return NULL;
    w = (WCHAR *)malloc((size_t)n * sizeof(WCHAR));
    if (!w) return NULL;
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}

static char *w2u(const WCHAR *w) {
    int n;
    char *s;
    if (!w) return NULL;
    n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    if (n <= 0) return NULL;
    s = (char *)malloc((size_t)n);
    if (!s) return NULL;
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL);
    return s;
}

/* FILETIME -> Unix 秒 */
static long long filetime_to_unix(const FILETIME *ft) {
    ULARGE_INTEGER u;
    u.LowPart = ft->dwLowDateTime;
    u.HighPart = ft->dwHighDateTime;
    return (long long)((u.QuadPart - 116444736000000000ULL) / 10000000ULL);
}

static void walk_dir_impl(const char *abs_dir, const char *rel_prefix,
                          entry_list *out, int max_entries, int *hit_limit) {
    WCHAR *wabs;
    WCHAR pattern[PATH_CAP];
    WIN32_FIND_DATAW fd;
    HANDLE h;

    if (*hit_limit) return;
    if (max_entries > 0 && out->count >= (size_t)max_entries) {
        *hit_limit = 1;
        return;
    }

    wabs = u2w(abs_dir);
    if (!wabs) return;
    swprintf(pattern, PATH_CAP, L"%s\\*", wabs);
    free(wabs);

    h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;

    do {
        char *name_u;
        char *rel_u;
        char child[PATH_CAP];
        int is_dir;

        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0)
            continue;

        is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;

        name_u = w2u(fd.cFileName);
        if (!name_u) continue;
        if (is_dir && should_skip_dir(name_u)) {
            free(name_u);
            continue;
        }

        if (rel_prefix && *rel_prefix) {
            size_t need = strlen(rel_prefix) + strlen(name_u) + 2;
            rel_u = (char *)malloc(need);
            if (rel_u) snprintf(rel_u, need, "%s/%s", rel_prefix, name_u);
        } else {
            rel_u = dup_str(name_u);
        }

        ea_path_join(child, sizeof(child), abs_dir, name_u);
        free(name_u);

        if (!rel_u) continue;

        if (is_dir) {
            walk_dir_impl(child, rel_u, out, max_entries, hit_limit);
            free(rel_u);
        } else {
            entry_t *e = el_push(out);
            if (!e) { free(rel_u); break; }
            e->rel_show = rel_u;
            e->rel = dup_str(rel_u);
            if (e->rel) lower_ascii(e->rel);
            e->size = ((long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            e->mtime = filetime_to_unix(&fd.ftLastWriteTime);
            if (max_entries > 0 && out->count >= (size_t)max_entries) {
                *hit_limit = 1;
                break;
            }
        }
    } while (FindNextFileW(h, &fd));

    FindClose(h);
}

#else /* POSIX */

static void walk_dir_impl(const char *abs_dir, const char *rel_prefix,
                          entry_list *out, int max_entries, int *hit_limit) {
    DIR *d;
    struct dirent *ent;

    if (*hit_limit) return;
    if (max_entries > 0 && out->count >= (size_t)max_entries) {
        *hit_limit = 1;
        return;
    }

    d = opendir(abs_dir);
    if (!d) return;

    while ((ent = readdir(d)) != NULL) {
        char child[PATH_CAP];
        char *rel_u;
        struct stat st;
        int is_dir;

        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;

        ea_path_join(child, sizeof(child), abs_dir, ent->d_name);
        if (lstat(child, &st) != 0) continue;

        is_dir = S_ISDIR(st.st_mode);
        if (is_dir && should_skip_dir(ent->d_name)) continue;

        if (rel_prefix && *rel_prefix) {
            size_t need = strlen(rel_prefix) + strlen(ent->d_name) + 2;
            rel_u = (char *)malloc(need);
            if (rel_u) snprintf(rel_u, need, "%s/%s", rel_prefix, ent->d_name);
        } else {
            rel_u = dup_str(ent->d_name);
        }
        if (!rel_u) continue;

        if (is_dir) {
            walk_dir_impl(child, rel_u, out, max_entries, hit_limit);
            free(rel_u);
        } else {
            entry_t *e = el_push(out);
            if (!e) { free(rel_u); break; }
            e->rel_show = rel_u;
            e->rel = dup_str(rel_u);
            if (e->rel) lower_ascii(e->rel);
            e->size = (long long)st.st_size;
            e->mtime = (long long)st.st_mtime;
            if (max_entries > 0 && out->count >= (size_t)max_entries) {
                *hit_limit = 1;
                break;
            }
        }
    }

    closedir(d);
}

#endif

static int cmp_entry(const void *a, const void *b) {
    const entry_t *ea = (const entry_t *)a;
    const entry_t *eb = (const entry_t *)b;
    return strcmp(ea->rel ? ea->rel : "", eb->rel ? eb->rel : "");
}

/* ============================ 目录比对 ============================ */

int dirdiff_compare(const char *dir_old, const char *dir_new,
                    int max_entries, char **out_json, char *err, int errcap) {
    entry_list a, b;
    json_writer w;
    int limit_a = 0, limit_b = 0;
    int added = 0, removed = 0, modified = 0, same = 0;

    if (out_json) *out_json = NULL;
    if (!dir_old || !dir_new || !out_json) {
        if (err && errcap) snprintf(err, errcap, "null argument");
        return -1;
    }

    if (!dir_exists(dir_old)) {
        if (err && errcap) snprintf(err, errcap, "old dir not found: %s", dir_old);
        return -2;
    }
    if (!dir_exists(dir_new)) {
        if (err && errcap) snprintf(err, errcap, "new dir not found: %s", dir_new);
        return -2;
    }

    el_init(&a);
    el_init(&b);
    walk_dir_impl(dir_old, "", &a, max_entries, &limit_a);
    walk_dir_impl(dir_new, "", &b, max_entries, &limit_b);

    if (a.count > 1) qsort(a.items, a.count, sizeof(entry_t), cmp_entry);
    if (b.count > 1) qsort(b.items, b.count, sizeof(entry_t), cmp_entry);

    jw_init(&w, 64 * 1024);
    jw_raw(&w, "{\"ok\":true,\"added\":[", LIT("{\"ok\":true,\"added\":["));

    /* ---- added ---- */
    {
        int first = 1;
        size_t ia = 0, ib = 0;
        while (ia < a.count && ib < b.count) {
            int c = strcmp(a.items[ia].rel ? a.items[ia].rel : "",
                           b.items[ib].rel ? b.items[ib].rel : "");
            if (c == 0) { ia++; ib++; }
            else if (c < 0) { ia++; }
            else {
                if (!first) jw_raw(&w, ",", 1);
                first = 0;
                jw_raw(&w, "{\"path\":", LIT("{\"path\":"));
                jw_str(&w, b.items[ib].rel_show);
                jw_raw(&w, ",\"size\":", LIT(",\"size\":"));
                jw_int(&w, (long long)b.items[ib].size);
                jw_raw(&w, "}", 1);
                added++;
                ib++;
            }
        }
        while (ib < b.count) {
            if (!first) jw_raw(&w, ",", 1);
            first = 0;
            jw_raw(&w, "{\"path\":", LIT("{\"path\":"));
            jw_str(&w, b.items[ib].rel_show);
            jw_raw(&w, ",\"size\":", LIT(",\"size\":"));
            jw_int(&w, (long long)b.items[ib].size);
            jw_raw(&w, "}", 1);
            added++;
            ib++;
        }
    }
    jw_raw(&w, "],\"removed\":[", LIT("],\"removed\":["));

    /* ---- removed ---- */
    {
        int first = 1;
        size_t ia = 0, ib = 0;
        while (ia < a.count && ib < b.count) {
            int c = strcmp(a.items[ia].rel ? a.items[ia].rel : "",
                           b.items[ib].rel ? b.items[ib].rel : "");
            if (c == 0) { ia++; ib++; }
            else if (c < 0) {
                if (!first) jw_raw(&w, ",", 1);
                first = 0;
                jw_raw(&w, "{\"path\":", LIT("{\"path\":"));
                jw_str(&w, a.items[ia].rel_show);
                jw_raw(&w, ",\"size\":", LIT(",\"size\":"));
                jw_int(&w, (long long)a.items[ia].size);
                jw_raw(&w, "}", 1);
                removed++;
                ia++;
            } else { ib++; }
        }
        while (ia < a.count) {
            if (!first) jw_raw(&w, ",", 1);
            first = 0;
            jw_raw(&w, "{\"path\":", LIT("{\"path\":"));
            jw_str(&w, a.items[ia].rel_show);
            jw_raw(&w, ",\"size\":", LIT(",\"size\":"));
            jw_int(&w, (long long)a.items[ia].size);
            jw_raw(&w, "}", 1);
            removed++;
            ia++;
        }
    }
    jw_raw(&w, "],\"modified\":[", LIT("],\"modified\":["));

    /* ---- modified ---- */
    {
        int first = 1;
        size_t ia = 0, ib = 0;
        while (ia < a.count && ib < b.count) {
            int c = strcmp(a.items[ia].rel ? a.items[ia].rel : "",
                           b.items[ib].rel ? b.items[ib].rel : "");
            if (c < 0) { ia++; continue; }
            if (c > 0) { ib++; continue; }

            if (a.items[ia].size != b.items[ib].size ||
                a.items[ia].mtime != b.items[ib].mtime) {
                char ts[64];
                if (!first) jw_raw(&w, ",", 1);
                first = 0;
                mtime_str(b.items[ib].mtime, ts, sizeof(ts));
                jw_raw(&w, "{\"path\":", LIT("{\"path\":"));
                jw_str(&w, b.items[ib].rel_show);
                jw_raw(&w, ",\"size_old\":", LIT(",\"size_old\":"));
                jw_int(&w, (long long)a.items[ia].size);
                jw_raw(&w, ",\"size\":", LIT(",\"size\":"));
                jw_int(&w, (long long)b.items[ib].size);
                jw_raw(&w, ",\"mtime\":", LIT(",\"mtime\":"));
                jw_str(&w, ts);
                jw_raw(&w, "}", 1);
                modified++;
            } else {
                same++;
            }
            ia++; ib++;
        }
    }
    jw_raw(&w, "],\"same_count\":", LIT("],\"same_count\":"));
    jw_int(&w, (long long)same);
    jw_raw(&w, ",\"added_count\":", LIT(",\"added_count\":"));
    jw_int(&w, (long long)added);
    jw_raw(&w, ",\"removed_count\":", LIT(",\"removed_count\":"));
    jw_int(&w, (long long)removed);
    jw_raw(&w, ",\"modified_count\":", LIT(",\"modified_count\":"));
    jw_int(&w, (long long)modified);
    jw_raw(&w, ",\"truncated\":", LIT(",\"truncated\":"));
    jw_bool(&w, (limit_a || limit_b) ? 1 : 0);
    jw_raw(&w, "}", 1);

    if (w.oom) {
        jw_free(&w);
        el_free(&a); el_free(&b);
        if (err && errcap) snprintf(err, errcap, "out of memory");
        return -3;
    }

    *out_json = w.buf;
    el_free(&a);
    el_free(&b);
    return 0;
}

/* ============================ 目录树列举 ============================ */

int dirdiff_list_tree(const char *dir, int max_depth, int max_entries,
                      char **out_json, char *err, int errcap) {
    entry_list l;
    json_writer jw;
    int limit = 0;
    size_t i;

    if (out_json) *out_json = NULL;
    if (!dir || !out_json) {
        if (err && errcap) snprintf(err, errcap, "null argument");
        return -1;
    }

    if (!dir_exists(dir)) {
        if (err && errcap) snprintf(err, errcap, "dir not found: %s", dir);
        return -2;
    }

    el_init(&l);
    walk_dir_impl(dir, "", &l, max_entries > 0 ? max_entries : 20000, &limit);

    if (l.count > 1) qsort(l.items, l.count, sizeof(entry_t), cmp_entry);

    jw_init(&jw, 64 * 1024);
    jw_raw(&jw, "{\"ok\":true,\"count\":", LIT("{\"ok\":true,\"count\":"));
    jw_int(&jw, (long long)l.count);
    jw_raw(&jw, ",\"truncated\":", LIT(",\"truncated\":"));
    jw_bool(&jw, limit ? 1 : 0);
    jw_raw(&jw, ",\"files\":[", LIT(",\"files\":["));

    for (i = 0; i < l.count; i++) {
        char ts[64];
        int depth = 0;
        const char *p;
        if (i) jw_raw(&jw, ",", 1);
        mtime_str(l.items[i].mtime, ts, sizeof(ts));
        for (p = l.items[i].rel_show; p && *p; p++) if (*p == '/') depth++;

        jw_raw(&jw, "{\"path\":", LIT("{\"path\":"));
        jw_str(&jw, l.items[i].rel_show);
        jw_raw(&jw, ",\"size\":", LIT(",\"size\":"));
        jw_int(&jw, (long long)l.items[i].size);
        jw_raw(&jw, ",\"mtime\":", LIT(",\"mtime\":"));
        jw_str(&jw, ts);
        jw_raw(&jw, ",\"depth\":", LIT(",\"depth\":"));
        jw_int(&jw, depth);
        jw_raw(&jw, "}", 1);

        if (max_depth > 0 && depth > max_depth) continue;
    }
    jw_raw(&jw, "]}", LIT("]}"));

    el_free(&l);

    if (jw.oom) {
        jw_free(&jw);
        if (err && errcap) snprintf(err, errcap, "out of memory");
        return -3;
    }
    *out_json = jw.buf;
    return 0;
}
