# ============================================================================
# Copyright (C) 2026  zc113j  (GPL-3.0, see LICENSE)
# askai - 跨平台构建
#
# 支持平台:
#   windows-x64   (MinGW-w64 / MSVC)      <- 官方发行版只发布这个
#   linux-x64     (gcc/clang)
#   linux-x86     (-m32, 需 gcc-multilib)
#   linux-arm     (交叉编译, 需 arm-linux-gnueabihf-gcc)
#
# 注意: 源码在 Windows 和 Linux 上都能编。
#       只是发布流水线只出 Windows 包, 不出 Linux 包。
#
# 用法:
#   cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
#   cmake --build build -j
#   ctest --test-dir build --output-on-failure
#
# 交叉编译示例 (在 x64 Linux 上编 ARM):
#   cmake -S . -B build-arm \
#         -DCMAKE_C_COMPILER=arm-linux-gnueabihf-gcc \
#         -DCMAKE_CXX_COMPILER=arm-linux-gnueabihf-g++ \
#         -DCMAKE_SYSTEM_NAME=Linux \
#         -DCMAKE_SYSTEM_PROCESSOR=arm
# ============================================================================

cmake_minimum_required(VERSION 3.16)

# 源码与产物分离: 推荐 -S <源码> -B <产物目录>
# 若在源码树内构建 (in-source), 给出提醒
if(CMAKE_BINARY_DIR STREQUAL CMAKE_SOURCE_DIR)
    message(WARNING
        "检测到源内构建 (in-source build)。\n"
        "建议把产物放到单独目录, 保持源码干净:\n"
        "  cmake -S . -B ../askai-execute/cmake-build")
endif()

# ---- 版本号: 唯一来源是 VERSION 文件 ----
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" ASKAI_VERSION_RAW)
string(STRIP "${ASKAI_VERSION_RAW}" ASKAI_VERSION)

project(askaiCore
    VERSION ${ASKAI_VERSION}
    DESCRIPTION "askai 内核"
    LANGUAGES C CXX)

message(STATUS "askai 版本: ${ASKAI_VERSION}")

# 动态库后缀: Windows 用 .dll, Linux 用 .so
if(WIN32)
    set(ASKAI_LIB_SUFFIX ".dll")
else()
    set(ASKAI_LIB_SUFFIX ".so")
endif()

# ============================================================================
# 平台判定
# ============================================================================

if(WIN32)
    set(ASKAI_OS "windows")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(ASKAI_OS "linux")
else()
    message(FATAL_ERROR
        "不支持的平台: ${CMAKE_SYSTEM_NAME}\n"
        "本项目支持 Windows 和 Linux。")
endif()

# CPU 架构规范名
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
    set(ASKAI_ARCH "x64")
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(i[3-6]86|x86|X86)$")
    set(ASKAI_ARCH "x86")
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
    set(ASKAI_ARCH "arm64")
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm|armv7l|armv6l)$")
    set(ASKAI_ARCH "arm")
else()
    set(ASKAI_ARCH "unknown")
endif()

set(ASKAI_PLATFORM "${ASKAI_OS}-${ASKAI_ARCH}")
message(STATUS "目标平台: ${ASKAI_PLATFORM}")

# Linux 默认无头: 不提供截图 (无 X11/Wayland 依赖)
option(ASKAI_LINUX_HEADLESS "Linux 作为无头服务端, 不编译截图" ON)
if(ASKAI_OS STREQUAL "linux")
    message(STATUS "Linux 无头模式: ${ASKAI_LINUX_HEADLESS}")
endif()

# ============================================================================
# 编译器选项
# ============================================================================

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

# 公共编译选项
set(ASKAI_C_FLAGS -O2 -Wall -Wextra -Wno-unused-parameter
                   -Wno-missing-field-initializers -Wno-format-truncation)
set(ASKAI_CXX_FLAGS ${ASKAI_C_FLAGS})

# 位置无关代码 (共享库需要)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# Windows: 静态链接运行库, 避免用户机缺 libgcc/libstdc++ dll。
# 必须用 link_options 而不是 compile_options, 否则链接期不生效。
if(WIN32)
    add_link_options(-static-libgcc -static-libstdc++ -static)
endif()

# ============================================================================
# 嵌入前端资源: 把 web/ 转成 C 数组, 编译进 exe
#
# 这样发布物只有一个 askaid.exe, 不需要 web/ 目录。
# 生成工具优先用 Python, 没有则用 PowerShell; 都没有就跳过 (回落读磁盘)。
# 运行时不需要任何脚本语言。
# ============================================================================

set(ASKAI_WEB_FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/web/index.html
    ${CMAKE_CURRENT_SOURCE_DIR}/web/app.js
    ${CMAKE_CURRENT_SOURCE_DIR}/web/style.css)

set(ASKAI_EMBED_H "${CMAKE_CURRENT_BINARY_DIR}/generated/askai_embed_web.h")

find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    set(ASKAI_EMBED_CMD
        ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_web.py
        ${ASKAI_EMBED_H} askai_web)
    set(ASKAI_EMBED_DESC "Python3")
elseif(WIN32)
    set(ASKAI_EMBED_CMD
        powershell -NoProfile -ExecutionPolicy Bypass -File
        ${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_web.ps1
        -Out ${ASKAI_EMBED_H} -Prefix askai_web -Files)
    set(ASKAI_EMBED_DESC "PowerShell")
else()
    set(ASKAI_EMBED_CMD "")
endif()

if(ASKAI_EMBED_CMD)
    message(STATUS "嵌入前端: 用 ${ASKAI_EMBED_DESC} 生成 ${ASKAI_EMBED_H}")
    add_custom_command(
        OUTPUT ${ASKAI_EMBED_H}
        COMMAND ${ASKAI_EMBED_CMD} ${ASKAI_WEB_FILES}
        DEPENDS ${ASKAI_WEB_FILES}
                ${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_web.py
                ${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_web.ps1
        COMMENT "生成嵌入前端资源 askai_embed_web.h"
        VERBATIM)
    set(ASKAI_EMBED_DEP ${ASKAI_EMBED_H})
else()
    message(WARNING "找不到 Python 或 PowerShell, 无法嵌入前端; "
                    "运行时需要 web/ 目录。")
    set(ASKAI_EMBED_DEP "")
endif()

# ============================================================================
# 源文件
# ============================================================================

set(ASKAI_C_SOURCES
    c/json.c
    c/platform.c
    c/proc.c
    c/dirdiff.c
    c/askai_core.c)

# 截图: Windows 用 GDI+ (C++), Linux 无头模式下不编译
set(ASKAI_CXX_SOURCES "")
if(ASKAI_OS STREQUAL "windows")
    list(APPEND ASKAI_CXX_SOURCES c/screenshot.cpp)
elseif(NOT ASKAI_LINUX_HEADLESS)
    message(STATUS "Linux 桌面截图尚未实现, 按无头处理")
endif()

# ============================================================================
# 目标: 共享库
# ============================================================================

set(ASKAI_LIB_NAME "askai_core")

add_library(${ASKAI_LIB_NAME} SHARED
    ${ASKAI_C_SOURCES}
    ${ASKAI_CXX_SOURCES})

target_include_directories(${ASKAI_LIB_NAME} PRIVATE c)

target_compile_definitions(${ASKAI_LIB_NAME} PRIVATE
    ASKAI_CORE_EXPORTS
    ASKAI_VERSION_STR="${ASKAI_VERSION}"
    $<$<BOOL:${ASKAI_LINUX_HEADLESS}>:ASKAI_LINUX_HEADLESS=1>)

# Windows 不要 "lib" 前缀 (旧版本按 askai_core.dll 找)
set_target_properties(${ASKAI_LIB_NAME} PROPERTIES
    OUTPUT_NAME ${ASKAI_LIB_NAME}
    PREFIX ""
    SUFFIX "${ASKAI_LIB_SUFFIX}"
    VERSION ${ASKAI_VERSION}
    SOVERSION ${ASKAI_VERSION})

# 平台库
if(WIN32)
    target_link_libraries(${ASKAI_LIB_NAME} PRIVATE
        gdiplus gdi32 user32 ole32 shell32 advapi32 kernel32)
else()
    target_link_libraries(${ASKAI_LIB_NAME} PRIVATE
        pthread dl m)
endif()

# ============================================================================
# 目标: 自检可执行文件
# ============================================================================

if(WIN32)
    set(ASKAI_SELFTEST_LINK_LIBS gdiplus gdi32 user32 ole32 shell32 advapi32)
else()
    set(ASKAI_SELFTEST_LINK_LIBS pthread dl m)
endif()

add_executable(askai_selftest
    c/selftest.c
    ${ASKAI_C_SOURCES}
    ${ASKAI_CXX_SOURCES})

target_include_directories(askai_selftest PRIVATE c)
target_compile_definitions(askai_selftest PRIVATE
    ASKAI_CORE_EXPORTS
    ASKAI_VERSION_STR="${ASKAI_VERSION}"
    $<$<BOOL:${ASKAI_LINUX_HEADLESS}>:ASKAI_LINUX_HEADLESS=1>)
target_link_libraries(askai_selftest PRIVATE ${ASKAI_SELFTEST_LINK_LIBS})

# ============================================================================
# 测试
# ============================================================================

enable_testing()
add_test(NAME selftest COMMAND askai_selftest)

# ============================================================================
# 目标: askaid 主程序 (纯 C, 无 Python 依赖)
# ============================================================================

set(ASKAID_SOURCES
    c/json.c
    c/platform.c
    c/proc.c
    c/dirdiff.c
    c/ws.c
    c/http.c
    c/net.c
    c/cdp.c
    c/tools.c
    c/session.c
    c/askaid.c)
if(ASKAI_OS STREQUAL "windows")
    list(APPEND ASKAID_SOURCES c/screenshot.cpp)
endif()

add_executable(askaid ${ASKAID_SOURCES} ${ASKAI_EMBED_DEP})

target_include_directories(askaid PRIVATE
    c
    ${CMAKE_CURRENT_BINARY_DIR}/generated)
target_compile_definitions(askaid PRIVATE
    ASKAI_VERSION_STR="${ASKAI_VERSION}"
    $<$<BOOL:${ASKAI_LINUX_HEADLESS}>:ASKAI_LINUX_HEADLESS=1>
    $<$<BOOL:${ASKAI_EMBED_DEP}>:ASKAI_WEB_EMBEDDED=1>)

if(WIN32)
    target_link_libraries(askaid PRIVATE
        ws2_32 gdiplus gdi32 user32 ole32 shell32 advapi32 kernel32)
    # 单文件可执行: 不依赖外部 libgcc/libstdc++/libwinpthread dll
    # -mwindows 会让控制台消失, 但我们需控制台输出日志,
    # 所以改用普通子系统 (保留控制台窗口)
    target_link_options(askaid PRIVATE
        -static-libgcc -static-libstdc++ -static -Wl,--subsystem,console)
else()
    target_link_libraries(askaid PRIVATE pthread dl m)
endif()

# ============================================================================
# 安装 / 打包
# ============================================================================

install(TARGETS ${ASKAI_LIB_NAME} askaid
    RUNTIME DESTINATION bin
    LIBRARY DESTINATION lib
    ARCHIVE DESTINATION lib)

install(DIRECTORY web/ DESTINATION web)
install(FILES zh_cn.readme DIRECTORIES LICENSE VERSION DESTINATION .)

# CPack
set(CPACK_PACKAGE_NAME "askai")
set(CPACK_PACKAGE_VERSION "${ASKAI_VERSION}")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "askai - 用浏览器操控的 AI Agent")
set(CPACK_PACKAGE_VENDOR "EAgent")
if(WIN32)
    set(CPACK_GENERATOR "ZIP")
else()
    set(CPACK_GENERATOR "TGZ")
endif()
set(CPACK_PACKAGE_FILE_NAME
    "askai-${ASKAI_VERSION}-${ASKAI_PLATFORM}")

include(CPack)

# ============================================================================
# 汇总输出
# ============================================================================

message(STATUS "")
message(STATUS "===== askai 构建配置 =====")
message(STATUS "  版本     : ${ASKAI_VERSION}")
message(STATUS "  平台     : ${ASKAI_PLATFORM}")
message(STATUS "  编译器   : ${CMAKE_C_COMPILER_ID} ${CMAKE_C_COMPILER_VERSION}")
message(STATUS "  构建类型 : ${CMAKE_BUILD_TYPE}")
if(ASKAI_OS STREQUAL "windows")
    message(STATUS "  截图支持 : 是 (GDI+)")
elseif(ASKAI_LINUX_HEADLESS)
    message(STATUS "  截图支持 : 否 (Linux 无头模式)")
else()
    message(STATUS "  截图支持 : 否 (Linux 桌面截图未实现)")
endif()
message(STATUS "  发行范围 : 官方只发布 Windows 包 (源码跨平台)")
message(STATUS "==========================")
