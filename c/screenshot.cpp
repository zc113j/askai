/*
 * Copyright (C) 2026  zc113j  (GPL-3.0, see LICENSE)
 * screenshot.cpp - 屏幕截图实现 (GDI + GDI+ 编码 JPEG/PNG)
 *
 * 注意: GDI+ 在 Windows SDK 中只提供 C++ 接口 (命名空间 Gdiplus + 类),
 *       没有纯 C 的 gdiplus.h 绑定。因此本文件必须用 C++ 编译。
 *       其余源文件保持纯 C11。对接层用一个 extern "C" 函数桥接。
 *
 * 流程: GetDC(NULL) -> BitBlt 到内存 DC -> GDI+ 编码 JPEG/PNG
 * 多显示器: 用 SM_XVIRTUALSCREEN 系列取整个虚拟桌面
 */
#include "screenshot.h"

#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

using namespace Gdiplus;

static ULONG_PTR g_gdiplus_token = 0;
static int       g_gdiplus_inited = 0;

static int gdip_startup(char *err, int errcap) {
    GdiplusStartupInput input;
    GdiplusStartupOutput output;
    if (g_gdiplus_inited) return 0;
    if (GdiplusStartup(&g_gdiplus_token, &input, &output) != Ok) {
        if (err && errcap) snprintf(err, errcap, "GdiplusStartup failed");
        return -1;
    }
    g_gdiplus_inited = 1;
    return 0;
}

/* 根据 MIME 取编码器 CLSID */
static int get_encoder_clsid(const WCHAR *mime, CLSID *clsid) {
    UINT num = 0, size = 0, i;
    GetImageEncodersSize(&num, &size);
    if (size == 0) return -1;

    ImageCodecInfo *info = (ImageCodecInfo *)malloc(size);
    if (!info) return -1;
    GetImageEncoders(num, size, info);
    for (i = 0; i < num; i++) {
        if (wcscmp(info[i].MimeType, mime) == 0) {
            *clsid = info[i].Clsid;
            free(info);
            return 0;
        }
    }
    free(info);
    return -1;
}

static WCHAR *utf8_to_wide(const char *s) {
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

/* 判断是否走 JPEG */
static int wants_jpeg(const char *path) {
    size_t plen = strlen(path);
    if (plen >= 5 && _stricmp(path + plen - 5, ".jpeg") == 0) return 1;
    if (plen >= 4) {
        const char *ext = path + plen - 4;
        if (_stricmp(ext, ".jpg") == 0) return 1;
    }
    return 0;
}

extern "C" int screenshot_save_rect(const char *out_path, int x, int y, int w, int h,
                                    int quality, char *err, int errcap) {
    HDC hScreen = NULL, hMem = NULL;
    HBITMAP hBmp = NULL, hOld = NULL;
    int rc = -1;
    WCHAR *wpath = NULL;
    CLSID clsid;

    if (!out_path || !*out_path) {
        if (err && errcap) snprintf(err, errcap, "empty output path");
        return -1;
    }
    if (gdip_startup(err, errcap) != 0) return -1;

    /* 默认全虚拟屏 */
    if (w <= 0 || h <= 0) {
        x = GetSystemMetrics(SM_XVIRTUALSCREEN);
        y = GetSystemMetrics(SM_YVIRTUALSCREEN);
        w = GetSystemMetrics(SM_CXVIRTUALSCREEN);
        h = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    }
    if (w <= 0 || h <= 0) {
        if (err && errcap) snprintf(err, errcap, "invalid screen size %dx%d", w, h);
        return -1;
    }

    hScreen = GetDC(NULL);
    if (!hScreen) {
        if (err && errcap) snprintf(err, errcap, "GetDC(NULL) failed");
        return -1;
    }
    hMem = CreateCompatibleDC(hScreen);
    hBmp = CreateCompatibleBitmap(hScreen, w, h);
    if (!hMem || !hBmp) {
        if (err && errcap) snprintf(err, errcap, "CreateCompatible* failed");
        goto cleanup;
    }
    hOld = (HBITMAP)SelectObject(hMem, hBmp);

    /* CAPTUREBLT 捕获分层窗口 */
    if (!BitBlt(hMem, 0, 0, w, h, hScreen, x, y, SRCCOPY | CAPTUREBLT)) {
        if (err && errcap) snprintf(err, errcap, "BitBlt failed");
        goto cleanup;
    }

    wpath = utf8_to_wide(out_path);
    if (!wpath) {
        if (err && errcap) snprintf(err, errcap, "bad path encoding");
        goto cleanup;
    }

    {
        Bitmap *bmp = Bitmap::FromHBITMAP(hBmp, NULL);
        if (!bmp) {
            if (err && errcap) snprintf(err, errcap, "Bitmap::FromHBITMAP failed");
            free(wpath);
            goto cleanup;
        }

        if (wants_jpeg(out_path)) {
            if (get_encoder_clsid(L"image/jpeg", &clsid) != 0) {
                if (err && errcap) snprintf(err, errcap, "no jpeg encoder");
            } else {
                ULONG q = (ULONG)((quality > 0 && quality <= 100) ? quality : 85);
                EncoderParameters params;
                params.Count = 1;
                params.Parameter[0].Guid           = EncoderQuality;
                params.Parameter[0].Type           = EncoderParameterValueTypeLong;
                params.Parameter[0].NumberOfValues = 1;
                params.Parameter[0].Value          = &q;

                if (bmp->Save(wpath, &clsid, &params) == Ok) rc = 0;
                else if (err && errcap) snprintf(err, errcap, "Bitmap::Save(jpeg) failed");
            }
        } else {
            if (get_encoder_clsid(L"image/png", &clsid) == 0) {
                if (bmp->Save(wpath, &clsid, NULL) == Ok) rc = 0;
                else if (err && errcap) snprintf(err, errcap, "Bitmap::Save(png) failed");
            } else {
                if (err && errcap) snprintf(err, errcap, "no png encoder");
            }
        }
        delete bmp;
    }
    free(wpath);

cleanup:
    if (hOld) SelectObject(hMem, hOld);
    if (hBmp) DeleteObject(hBmp);
    if (hMem) DeleteDC(hMem);
    if (hScreen) ReleaseDC(NULL, hScreen);
    return rc;
}

extern "C" int screenshot_save(const char *out_path, int quality, char *err, int errcap) {
    return screenshot_save_rect(out_path, 0, 0, 0, 0, quality, err, errcap);
}
