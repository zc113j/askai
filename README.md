<!-- Copyright (C) 2026  zc113j  (GPL-3.0, see LICENSE) -->

# askai

用纯 C 实现的 EAgent：**C 写后端（HTTP + WebSocket + CDP 自动化），浏览器做界面**。

整个程序是**单个 exe**，前端页面已编译进去，零运行时依赖，
不需要 Python、不需要 DLL、不需要 web 目录。

原版 [EAgent](https://github.com/YaoGaoChaoLe/EAgent) 是易语言单文件 exe。
本项目把它重写为 C，保留同样的工具协议（识别头/识别尾）与使用方式。

> 官方只发布 Windows 版。源码本身跨平台，Linux 上能编译运行，
> 但不提供官方的 Linux 发行包。

---

## 下载与安装

1. 下载 `askai-2.0.0-windows-x64.zip`
2. 解压
3. 双击 `askaid.exe`

就这三步。不需要安装 Python、运行库、或任何依赖。

exe 可以放在任何地方，单独一个文件就能跑，不依赖同目录的任何东西。

解压后的内容：

| 文件 | 说明 |
|---|---|
| `askaid.exe` | 主程序（518 KB，双击运行，自带前端） |
| `README.md` | 本文件 |
| `LICENSE` | GPL-3.0 全文 |
| `BUILD_INFO.txt` | 构建信息 |

---

## 快速开始

1. 双击 `askaid.exe`，会弹出一个黑色控制台窗口，并自动打开浏览器。
2. 若浏览器没自动打开，手动访问 <http://127.0.0.1:8765/>
3. 点顶栏「工作目录」→ 选一个文件夹 → 「使用此目录」。
4. 输入消息，点「发送」（或 `Ctrl+Enter`）。
5. 首次发送会自动启动带调试端口的 Edge 窗口。
   **在那个 Edge 里手动登录 DeepSeek**（这一步必须人工，程序无法代劳）。
6. 登录后回到 askai 页面继续发送。

   > 注意：用本页面发消息，**不要**在 DeepSeek 网页里发 —— 网页只用来显示。
7. AI 若调用工具，页面会弹出安全警告让你审查 PowerShell 命令。

控制台窗口不要关。关掉窗口 = 程序退出。

---

## 命令行参数

```text
askaid.exe                     默认 127.0.0.1:8765
askaid.exe --port 9000         换端口
askaid.exe --web D:\some\web   用磁盘上的前端目录 (开发调试用)
askaid.exe --help
```

前端页面已经编译进 exe，正常情况下不需要 `--web`。
只有改了页面想不重新编译就看效果时，才用 `--web` 指向源码里的 `web/`。

所有访问都限定在 127.0.0.1，外部机器连不上，只有本机能用。

---

## 界面说明

| 位置 | 内容 |
|---|---|
| 顶栏 | 工作目录、模型选择、自动执行开关、延迟设置、背景、急停、主题 |
| 左侧 | 对话消息流（支持 Markdown）、附件列表、输入框 |
| 右侧 | 实时日志、工具按钮（截图 / 目录比对 / 目录树 / 备份） |
| 弹窗 | 安全确认、目录浏览、目录比对、截图预览、背景设置 |

---

## 功能一览

- 让 DeepSeek 网页版替你执行 PowerShell
- 读取屏幕截图并理解
- 上传文件给 AI 分析
- 目录比对（找出新增 / 删除 / 修改的文件）
- 目录树导出
- 背景自定义（内置渐变 或 你自己的图片）
- 急停按钮 / 强制停止思考

数据目录：

| 内容 | 路径 |
|---|---|
| 截图 | `%LOCALAPPDATA%\askai\data\shot\` |
| 配置 | `%LOCALAPPDATA%\askai\config.ini` |
| 背景图 | `%LOCALAPPDATA%\askai\data\bg\custom.img` |

删掉整个 `%LOCALAPPDATA%\askai\` 目录 = 恢复出厂设置。

---

## 背景设置

因版权原因，程序不内置任何第三方壁纸。点顶栏「背景」按钮打开设置：

| 选项 | 说明 |
|---|---|
| 动态渐变 | 内置 CSS 渐变，缓慢移动，无外部素材 |
| 自定义图片 | 你自己的图片，PNG / JPG / GIF / WebP，上限 48 MB |

自定义图片有两种给法：

- **选择本机图片** —— 后端弹原生文件对话框，直接读本机路径
- **上传图片** —— 从浏览器走 HTTP 上传

图片不放在 `web/` 静态目录，也不打进发行包里。
切回渐变会删掉这张图。

格式判断看文件头（magic number），不看扩展名。

---

## 安全提示

1. 程序只监听 127.0.0.1，外部机器无法访问。
2. **没有任何沙箱**：AI 生成的 PowerShell 在你点「允许」后会真实执行。
   请务必审查命令内容，尤其是删除、格式化、访问网络的操作。
3. 默认「自动执行」是关闭的，每条命令都要你手动确认。
4. 工具循环上限 12 轮，防止 AI 陷入死循环。
5. 急停按钮会同时杀掉正在运行的 PowerShell。

---

## 已知风险

本程序通过 CDP 自动化操作 DeepSeek 网页，这**违反了 DeepSeek 用户协议**。
高频使用会被限流，极端情况下会封号。这是本方案的固有风险。

原版教训：自动在提示词里附加额外要求，触发了风控导致封号。
本版本只保留可打断的随机延迟，不附加任何隐藏提示词。

建议：正常节奏使用，别挂机刷。

---

## 常见问题

<details>
<summary>浏览器打不开页面？</summary>

确认控制台窗口还在、没报错。看控制台打印的地址是哪个端口，手动访问那个地址。
</details>

<details>
<summary>提示「找不到输入框, 请确认已登录 DeepSeek」？</summary>

说明那个 Edge 窗口里还没登录 DeepSeek。去登录后重试。
</details>

<details>
<summary>窗口一闪就没了？</summary>

八成是端口被占用。换一个：

```text
askaid.exe --port 9000
```
</details>

<details>
<summary>能装在别的电脑上用吗？</summary>

可以，整个文件夹复制过去即可，静态链接不依赖任何运行库。
</details>

<details>
<summary>能局域网访问吗？</summary>

不能，只绑定 127.0.0.1。这是安全设计，防止别人控制你的电脑。
</details>

<details>
<summary>杀毒软件报毒？</summary>

本程序会启动 PowerShell、操作浏览器、截屏，这些都是敏感行为，
容易触发启发式告警。源码全部公开，可自行审查。
</details>

---

## 技术说明

HTTP 和 WebSocket 共用一个端口（默认 8765）。`/ws` 路径做 Upgrade，
其余路径走普通 HTTP。只占用一个端口。

不引第三方库，以下都是从零手写的：

| 组件 | 说明 |
|---|---|
| SHA-1 + Base64 | WebSocket 握手的 `Sec-WebSocket-Accept`，对照 RFC 6455 官方向量验证 |
| WebSocket 帧 | 收发都实现，支持分片 / 64 位长度 |
| HTTP/1.1 | 静态文件、路由、multipart 解析、防目录穿越 |
| TCP 客户端 | 非阻塞 connect + select 超时 |
| JSON | 解析 + 生成，含 `\uXXXX` 转 UTF-8 |
| INI 读写 | 配置持久化 |

截图用 Windows 自带的 GDI+（这也是唯一一个 `.cpp` 文件的原因：
GDI+ 只有 C++ 接口，没有纯 C 绑定）。

工具协议标记（`EAgent_ps_识别头` 等）与原版逐字节一致，
所以原版的提示词和内置 skill 无需修改即可用。

### 单文件是怎么做到的

前端三个文件（`index.html` / `app.js` / `style.css`）在编译时被转成
C 字节数组，作为静态数据链进 exe。运行时从内存直接发出，不读磁盘。所以：

- 不需要 `web/` 目录
- 不需要任何 DLL
- exe 复制到哪都能跑

转换由 `tools/embed_web.py`（或 `.ps1`）完成，只在编译时跑一次，
产物是纯 C 数组。运行时依然不需要 Python 或 PowerShell。

唯一的例外是截图用的 GDI+，那是 Windows 自带的系统 DLL，
每个 Windows 都内置，不需要另外安装。

---

## 跨平台状态

源码在 Windows 和 Linux 上都能编译运行，用条件编译隔离平台差异：

| 平台 | 状态 |
|---|---|
| Windows | 完整功能，含截图（GDI+）和 PowerShell 执行 |
| Linux | 能编译能运行，无头模式（不截图），命令用 `/bin/sh` |

但不发布 Linux 发行包 —— 官方 Release 只有 Windows x64。

自己编 Linux 版：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

Linux 上要注意：

- 截图功能不可用（没有 X11/Wayland 依赖）
- 系统命令走 `/bin/sh` 而不是 PowerShell
- 需要浏览器支持 CDP（装了 Edge 或 Chrome 即可）

---

## 目录结构

```text
askai/
├── c/                  全部 C 源码
├── web/                前端源码 (编译时嵌入 exe)
├── tools/              构建期工具 (把 web/ 转成 C 数组)
├── CMakeLists.txt      构建入口
├── VERSION             版本号
├── README.md           本文件
├── DIRECTORIES         目录约定
└── LICENSE             GPL-3.0 全文
```

源码与编译产物分离存放，详见 `DIRECTORIES` 文件。

不使用任何第三方图标或图片素材。品牌区只有文字，
背景由内置 CSS 渐变或用户自定义图片提供。

---

## 许可

本项目沿用上游的 GPL-3.0 协议，全文见 [LICENSE](LICENSE)。

---

## 与上游 EAgent 的关系

本实现是 [EAgent](https://github.com/YaoGaoChaoLe/EAgent) 的 C 语言重写版。

**与原版的主要差异：**

- **语言**：易语言 → C11（仅 `screenshot.cpp` 用 C++ 调 GDI+），无 Python
- **架构**：单文件 GUI exe → 本地 HTTP/WebSocket 服务 + 浏览器前端
- **依赖**：不引第三方库，HTTP/1.1、WebSocket (RFC 6455)、SHA-1、
  Base64、JSON、INI、TCP 客户端均自行实现
- **前端**：三个静态文件在编译时嵌入可执行文件，单文件分发
- **新增**：HTTP 与 WebSocket 共用端口、一次性 token 鉴权、
  目录浏览与比对、背景自定义
- **素材**：不使用任何第三方图标或壁纸

**保持一致的部分：**

- 工具协议标记（`EAgent_ps_识别头` 等）逐字节保留，
  原版提示词与 skill 可直接复用
- CDP 自动化的核心思路

---

## 免责声明

本程序按「现状」提供，不附带任何担保。

CDP 自动化违反 DeepSeek 用户协议，存在限流与封号风险，使用后果自负。
本程序无沙箱，AI 生成的命令会真实执行，可能删除文件或泄露数据，
请在使用前审查每一条命令。作者不对任何直接或间接损失承担责任。
