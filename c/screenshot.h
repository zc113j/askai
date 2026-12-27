/*
 * Copyright (C) 2026  zc113j  (GPL-3.0, see LICENSE)
 * screenshot.h - 屏幕截图 (GDI + GDI+ 编码为 JPEG/PNG)
 *
 * 实现文件是 screenshot.cpp (GDI+ 只有 C++ 接口)。
 * 这里用 extern "C" 保证 C 和 C++ 两侧符号一致。
 */
#ifndef EAGENT_SCREENSHOT_H
#define EAGENT_SCREENSHOT_H

#ifdef __cplusplus
extern "C" {
#endif

/*
 * 抓取全部虚拟屏幕 (多显示器合成)。
 *   out_path : 输出文件路径 (UTF-8), 扩展名决定格式: .jpg/.jpeg -> JPEG, 其它 -> PNG
 *   quality  : JPEG 质量 1-100, <=0 用默认 85
 *   return   : 0 成功, 非 0 失败 (err 中给原因)
 */
int screenshot_save(const char *out_path, int quality, char *err, int errcap);

/* 抓取指定区域 (逻辑坐标); w<=0||h<=0 表示全屏 */
int screenshot_save_rect(const char *out_path, int x, int y, int w, int h,
                         int quality, char *err, int errcap);

#ifdef __cplusplus
}
#endif

#endif /* EAGENT_SCREENSHOT_H */
