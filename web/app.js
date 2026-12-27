/* ==========================================================================
   Copyright (C) 2026  zc113j  (GPL-3.0, see LICENSE)
   askai Web 前端逻辑

   与后端通信: WebSocket JSON-RPC
     请求: {id, method, params}
     响应: {type: "rpc_result", id, ok, data|error}
     推送: {type: "log"|"status"|"reply"|"state"|"confirm_request"|...}
   ========================================================================== */

(() => {
  "use strict";

  const BOOT = window.__ASKAI_BOOT__ || {};
  const TOKEN = BOOT.token || "";
  const HOST = BOOT.host || location.hostname || "127.0.0.1";
  const WS_PORT = BOOT.wsPort || 8766;

  // ------------------------------------------------------------------
  // 状态
  // ------------------------------------------------------------------
  const state = {
    ws: null,
    connected: false,
    reconnectTimer: null,
    reconnectDelay: 800,
    pending: new Map(),      // id -> {resolve, reject}
    nextId: 1,
    session: {},
    confirmId: null,
    browsePath: "",
    browsing: false,
    modelValue: "网页版",         // true = 选目录模式
  };

  const $ = (id) => document.getElementById(id);
  const el = {
    workdirLabel: $("workdir-label"),
    modelTrigger: $("model-trigger"),
    modelValue: $("model-value"),
    modelPanel: $("model-panel"),
    modelDd: $("model-dd"),
    autoExecute: $("auto-execute"),
    enableDelay: $("enable-delay"),
    delayMin: $("delay-min"),
    delayMax: $("delay-max"),
    btnStop: $("btn-stop"),
    btnTheme: $("btn-theme"),
    btnPickDir: $("btn-pick-dir"),
    connBadge: $("conn-badge"),
    counter: $("counter"),
    messages: $("messages"),
    input: $("input"),
    hint: $("hint"),
    btnSend: $("btn-send"),
    btnStopThinking: $("btn-stop-thinking"),
    btnAddFile: $("btn-add-file"),
    btnClearFiles: $("btn-clear-files"),
    attachments: $("attachments"),
    attachList: $("attach-list"),
    log: $("log"),
    btnClearLog: $("btn-clear-log"),
    btnClearChat: $("btn-clear-chat"),
    btnExport: $("btn-export"),
    btnScreenshot: $("btn-screenshot"),
    btnDiff: $("btn-diff"),
    btnTree: $("btn-tree"),
    btnBackup: $("btn-backup"),
    toasts: $("toasts"),
    // 安全确认
    confirmMask: $("confirm-mask"),
    confirmScript: $("confirm-script"),
    btnAllow: $("btn-allow"),
    btnDeny: $("btn-deny"),
    // 目录浏览
    browseMask: $("browse-mask"),
    browsePath: $("browse-path"),
    browseList: $("browse-list"),
    btnBrowseUp: $("btn-browse-up"),
    btnBrowseChoose: $("btn-browse-choose"),
    btnBrowseClose: $("btn-browse-close"),
    // 目录比对
    diffMask: $("diff-mask"),
    diffOld: $("diff-old"),
    diffNew: $("diff-new"),
    diffResult: $("diff-result"),
    btnDiffRun: $("btn-diff-run"),
    btnDiffClose: $("btn-diff-close"),
    // 图片
    imageMask: $("image-mask"),
    previewImage: $("preview-image"),
    btnImageClose: $("btn-image-close"),
    // 背景
    appBg: $("app-bg"),
    btnBg: $("btn-bg"),
    bgMask: $("bg-mask"),
    bgFile: $("bg-file"),
    bgImageName: $("bg-image-name"),
    bgSwatchImage: $("bg-swatch-image"),
    bgCustomState: $("bg-custom-state"),
    bgOptionImage: $("bg-option-image"),
    bgKindImage: $("bg-kind-image"),
    btnBgSelect: $("btn-bg-select"),
    btnBgUpload: $("btn-bg-upload"),
    btnBgClear: $("btn-bg-clear"),
    btnBgClose: $("btn-bg-close"),
    btnBgDone: $("btn-bg-done"),
  };

  // ------------------------------------------------------------------
  // 工具函数
  // ------------------------------------------------------------------
  function esc(s) {
    return String(s == null ? "" : s)
      .replace(/&/g, "&amp;")
      .replace(/</g, "&lt;")
      .replace(/>/g, "&gt;")
      .replace(/"/g, "&quot;");
  }

  function toast(msg, kind = "", ms = 3200) {
    const d = document.createElement("div");
    d.className = "toast " + kind;
    d.textContent = msg;
    el.toasts.appendChild(d);
    setTimeout(() => {
      d.style.opacity = "0";
      d.style.transition = "opacity .2s";
      setTimeout(() => d.remove(), 220);
    }, ms);
  }

  function fmtSize(bytes) {
    if (bytes < 1024) return bytes + " B";
    if (bytes < 1024 * 1024) return (bytes / 1024).toFixed(1) + " KB";
    return (bytes / 1024 / 1024).toFixed(1) + " MB";
  }

  /**
   * 极简 Markdown 渲染 (够用即可, 不引外部库)
   * 支持: 代码块 / 行内代码 / 粗体 / 斜体 / 标题 / 列表 / 链接 / 段落
   */
  function renderMarkdown(text) {
    if (!text) return "";
    // 按代码块切分, 避免在代码块里做 Markdown 替换
    const parts = String(text).split(/```/);
    let out = "";

    parts.forEach((part, i) => {
      if (i % 2 === 1) {
        // 代码块: 第一行可能是语言标识
        const lines = part.split("\n");
        let lang = "";
        if (lines.length > 1 && /^[\w+-]*$/.test(lines[0].trim())) {
          lang = lines[0].trim();
          lines.shift();
        }
        out += `<pre data-lang="${esc(lang)}"><code>${esc(lines.join("\n"))}</code></pre>`;
        return;
      }

      let s = esc(part);

      // 行内代码
      s = s.replace(/`([^`\n]+)`/g, "<code>$1</code>");
      // 粗体 / 斜体
      s = s.replace(/\*\*([^*\n]+)\*\*/g, "<strong>$1</strong>");
      s = s.replace(/(^|[^*])\*([^*\n]+)\*/g, "$1<em>$2</em>");
      // 链接
      s = s.replace(/\[([^\]]+)\]\((https?:\/\/[^)\s]+)\)/g,
        '<a href="$2" target="_blank" rel="noopener noreferrer">$1</a>');
      // 标题
      s = s.replace(/^######\s+(.+)$/gm, "<h6>$1</h6>");
      s = s.replace(/^#####\s+(.+)$/gm, "<h5>$1</h5>");
      s = s.replace(/^####\s+(.+)$/gm, "<h4>$1</h4>");
      s = s.replace(/^###\s+(.+)$/gm, "<h3>$1</h3>");
      s = s.replace(/^##\s+(.+)$/gm, "<h2>$1</h2>");
      s = s.replace(/^#\s+(.+)$/gm, "<h1>$1</h1>");
      // 无序列表
      s = s.replace(/^[\-\*]\s+(.+)$/gm, "<li>$1</li>");
      s = s.replace(/(<li>[\s\S]*?<\/li>)/g, (m) => `<ul>${m}</ul>`);
      // 段落: 连续非空行合并
      s = s.split(/\n{2,}/).map((block) => {
        if (!block.trim()) return "";
        if (/^\s*<(ul|ol|pre|h\d|blockquote)/.test(block.trim())) return block;
        return `<p>${block.replace(/\n/g, "<br>")}</p>`;
      }).join("");

      out += s;
    });

    return out;
  }

  // ------------------------------------------------------------------
  // WebSocket
  // ------------------------------------------------------------------
  function connect() {
    if (state.ws) {
      try { state.ws.close(); } catch (_) { /* ignore */ }
      state.ws = null;
    }

    const url = `ws://${HOST}:${WS_PORT}/ws?token=${encodeURIComponent(TOKEN)}`;
    setConn("connecting");

    let ws;
    try {
      ws = new WebSocket(url);
    } catch (e) {
      scheduleReconnect();
      return;
    }
    state.ws = ws;

    ws.onopen = () => {
      state.connected = true;
      state.reconnectDelay = 800;
      setConn("on");
      logLine("[前端] 已连接后端", "ok");
    };

    ws.onmessage = (ev) => {
      let msg;
      try { msg = JSON.parse(ev.data); } catch (_) { return; }
      handleMessage(msg);
    };

    ws.onclose = () => {
      state.connected = false;
      setConn("off");
      // 未完成的请求全部失败
      for (const [, p] of state.pending) {
        p.reject(new Error("连接已断开"));
      }
      state.pending.clear();
      if (state.confirmId) {
        hideConfirm();
      }
      scheduleReconnect();
    };

    ws.onerror = () => {
      // onclose 会随后触发
    };
  }

  function scheduleReconnect() {
    if (state.reconnectTimer) return;
    state.reconnectTimer = setTimeout(() => {
      state.reconnectTimer = null;
      state.reconnectDelay = Math.min(state.reconnectDelay * 1.5, 8000);
      connect();
    }, state.reconnectDelay);
  }

  function setConn(kind) {
    const map = {
      on: ["已连接", "on"],
      off: ["未连接", "off"],
      connecting: ["连接中", "busy"],
      busy: ["处理中", "busy"],
    };
    const [label, st] = map[kind] || map.off;
    el.connBadge.textContent = label;
    el.connBadge.dataset.state = st;
  }

  /** 发 RPC 请求, 返回 Promise */
  function rpc(method, params = {}) {
    return new Promise((resolve, reject) => {
      if (!state.ws || state.ws.readyState !== WebSocket.OPEN) {
        reject(new Error("未连接到后端"));
        return;
      }
      const id = state.nextId++;
      state.pending.set(id, { resolve, reject });
      try {
        state.ws.send(JSON.stringify({ id, method, params }));
      } catch (e) {
        state.pending.delete(id);
        reject(e);
        return;
      }
      // 超时保护: 目录选择框可能等很久, 给 5 分钟
      setTimeout(() => {
        if (state.pending.has(id)) {
          state.pending.delete(id);
          reject(new Error("请求超时"));
        }
      }, 300000);
    });
  }

  // ------------------------------------------------------------------
  // 消息处理
  // ------------------------------------------------------------------
  function handleMessage(msg) {
    switch (msg.type) {
      case "hello":
        if (msg.core) logLine("[前端] C 内核 " + msg.core, "ok");
        break;

      case "state":
        applyState(msg.state);
        break;

      case "log":
        logLine(msg.text);
        break;

      case "status":
        el.hint.textContent = msg.text;
        if (msg.text === "就绪") {
          setConn("on");
          /* 就绪 = 本轮结束, 兜底清掉可能残留的占位 */
          removeTyping();
        } else if (msg.text && msg.text.includes("急停")) {
          setConn("busy");
        } else if (msg.text === "失败" || msg.text === "等待登录") {
          /* 失败/等待交互时后端不会再发 reply, 这里负责收尾 */
          removeTyping();
        }
        break;

      case "reply":
        removeTyping();
        if (msg.text) addMessage("assistant", msg.text);
        break;

      case "tool_result":
        addToolResult(msg);
        break;

      case "confirm_request":
        showConfirm(msg.id, msg.script);
        break;

      case "confirm_closed":
        hideConfirm();
        break;

      case "rpc_result": {
        const p = state.pending.get(msg.id);
        if (!p) break;
        state.pending.delete(msg.id);
        if (msg.ok) p.resolve(msg.data);
        else p.reject(new Error(msg.error || "未知错误"));
        break;
      }

      default:
        break;
    }
  }

  function applyState(s) {
    if (!s) return;
    state.session = s;

    // 工作目录
    if (s.work_dir) {
      el.workdirLabel.textContent = s.work_dir;
      el.workdirLabel.classList.add("set");
      el.workdirLabel.title = s.work_dir;
    } else {
      el.workdirLabel.textContent = "(未设置)";
      el.workdirLabel.classList.remove("set");
      el.workdirLabel.title = "";
    }

    // 控件同步 (避免用户正在编辑时被覆盖)
    setModelValue(s.model || "网页版");
    if (document.activeElement !== el.autoExecute) {
      el.autoExecute.checked = !!s.auto_execute;
    }
    if (document.activeElement !== el.enableDelay) {
      el.enableDelay.checked = !!s.enable_delay;
    }
    if (document.activeElement !== el.delayMin) {
      el.delayMin.value = s.delay_min ?? 3;
    }
    if (document.activeElement !== el.delayMax) {
      el.delayMax.value = s.delay_max ?? 8;
    }

    el.btnStop.disabled = !s.busy;
    el.btnStopThinking.disabled = !s.busy;
    el.btnSend.disabled = !!s.busy;
    el.counter.textContent = `对话 ${s.dialog_count || 0} / 工具 ${s.tool_count || 0}`;

    renderAttachments(s.upload_files || []);

    if (s.background) applyBackground(s.background);

    if (s.busy) {
      setConn("busy");
      showTyping();   /* 内部已做幂等判重 */
    } else {
      removeTyping();
      if (state.connected) setConn("on");
    }
  }

  // ------------------------------------------------------------------
  // 消息渲染
  // ------------------------------------------------------------------
  function clearEmptyHint() {
    const hint = el.messages.querySelector(".empty-hint");
    if (hint) hint.remove();
  }

  function addMessage(role, text) {
    clearEmptyHint();
    const d = document.createElement("div");
    d.className = "msg " + role;
    const roleName = role === "user" ? "你" : role === "error" ? "错误" : "AI";
    d.innerHTML =
      `<div class="msg-role">${roleName}</div>` +
      (role === "assistant" ? renderMarkdown(text) : `<p>${esc(text)}</p>`);
    el.messages.appendChild(d);

    // AI 回复走晕染入场: 整体从下往上浮起 + 模糊收敛,
    // 而不是内容一块块硬蹦出来
    if (role === "assistant") inkIn(d);

    scrollBottom();
  }

  /**
   * 水墨晕染式入场。
   * 按块级元素逐段渗入: 每段带一点延迟依次浮现, 起始带 blur 与透明度,
   * 像墨滴在纸上洇开, 而不是整块直接闪现。
   * 如果内容只有一个块 (常见于短回复), 就退化为整体晕染,
   * 依然是模糊收敛而不是硬蹦。
   */
  function inkIn(root) {
    if (!root || typeof root.animate !== "function") return;

    var nodes = root.querySelectorAll("p, li, h1, h2, h3, pre, blockquote, tr");
    var targets = nodes.length ? Array.prototype.slice.call(nodes) : [root];
    // 段数越多每段延迟越短, 避免长回复入场拖太久
    var step = Math.max(12, Math.min(48, 480 / targets.length));

    targets.forEach(function (n, i) {
      n.animate(
        [
          { opacity: 0, filter: "blur(3px)", transform: "translateY(4px)" },
          { opacity: 1, filter: "blur(0px)", transform: "translateY(0)" }
        ],
        {
          duration: 340,
          delay: Math.min(i * step, 480),
          easing: "cubic-bezier(0.2, 0, 0, 1)",
          fill: "both"
        }
      );
    });
  }

  function addToolResult(msg) {
    clearEmptyHint();
    const d = document.createElement("div");
    d.className = "msg tool";
    const icon = msg.ok ? "[OK]" : "[FAIL]";
    let body = `${icon} 工具 ${esc(msg.name)} ${msg.ok ? "成功" : "失败"}`;
    if (msg.message) {
      const m = String(msg.message);
      body += "\n" + esc(m.length > 700 ? m.slice(0, 700) + " ..." : m);
    }
    if (msg.files && msg.files.length) {
      body += `\n文件: ${msg.files.map(esc).join(", ")}`;
    }
    d.innerHTML = `<div class="msg-role">工具</div><div>${body.replace(/\n/g, "<br>")}</div>`;
    el.messages.appendChild(d);

    // 图片类结果给个预览链接
    if (msg.files && msg.files.length && msg.name === "getjpg") {
      const f = msg.files[0];
      const a = document.createElement("a");
      a.href = "#";
      a.textContent = "查看截图";
      a.style.cssText = "display:inline-block;margin-top:6px;color:var(--accent);font-size:12px;";
      a.onclick = (e) => {
        e.preventDefault();
        el.previewImage.src =
          `/api/file?path=${encodeURIComponent(f)}&t=${Date.now()}`;
        el.imageMask.hidden = false;
      };
      d.appendChild(a);
    }
    scrollBottom();
  }

  /**
   * 显示"正在回复"占位。
   * 必须幂等: 发送流程和 applyState 都会调用它, 不查重就会出现
   * 两条 AI 消息, 其中一条永远停在"正在回复"。
   */
  function showTyping() {
    clearEmptyHint();
    // 已经有一条就不再追加
    if (el.messages.querySelector(".typing-msg")) return;

    const d = document.createElement("div");
    d.className = "msg assistant typing-msg";
    d.innerHTML = `<div class="msg-role">AI</div>
      <div class="typing">正在回复, 请稍候</div>`;
    el.messages.appendChild(d);
    scrollBottom();
  }

  function removeTyping() {
    // 可能残留多条 (历史竞态造成), 全部清掉
    const list = el.messages.querySelectorAll(".typing-msg");
    for (let i = 0; i < list.length; i++) list[i].remove();
  }

  function scrollBottom() {
    el.messages.scrollTop = el.messages.scrollHeight;
  }

  // ------------------------------------------------------------------
  // 日志
  // ------------------------------------------------------------------
  function logLine(line, kind = "") {
    const d = document.createElement("div");
    if (kind) d.className = "l-" + kind;
    else if (/失败|错误|异常|!!!/i.test(line)) d.className = "l-err";
    else if (/成功|完成|就绪/i.test(line)) d.className = "l-ok";
    else if (/延迟|等待|风控/i.test(line)) d.className = "l-warn";
    d.textContent = line;
    el.log.appendChild(d);
    // 限制日志行数
    while (el.log.childElementCount > 800) {
      el.log.removeChild(el.log.firstChild);
    }
    el.log.scrollTop = el.log.scrollHeight;
  }

  // ------------------------------------------------------------------
  // 附件
  // ------------------------------------------------------------------
  function renderAttachments(files) {
    if (!files || files.length === 0) {
      el.attachments.hidden = true;
      el.attachList.innerHTML = "";
      return;
    }
    el.attachments.hidden = false;
    el.attachList.innerHTML = files
      .map((f) => {
        const name = String(f).split(/[\\/]/).pop();
        return `<span class="attach-chip" title="${esc(f)}">${esc(name)}</span>`;
      })
      .join("");
  }

  // ------------------------------------------------------------------
  // 安全确认
  // ------------------------------------------------------------------
  function showConfirm(id, script) {
    state.confirmId = id;
    el.confirmScript.textContent = script || "(空)";
    el.confirmMask.hidden = false;
    // 滚到顶部, 让用户先看命令开头
    el.confirmScript.scrollTop = 0;
    toast("AI 请求执行命令, 请审查", "warn", 5000);
  }

  function hideConfirm() {
    state.confirmId = null;
    el.confirmMask.hidden = true;
  }

  async function answerConfirm(allow) {
    const id = state.confirmId;
    if (!id) return;
    hideConfirm();
    try {
      await rpc("confirm", { id, allow });
      logLine(`[用户] ${allow ? "允许" : "拒绝"}执行命令`, allow ? "ok" : "warn");
    } catch (e) {
      toast("确认失败: " + e.message, "err");
    }
  }

  // ------------------------------------------------------------------
  // 目录浏览
  // ------------------------------------------------------------------
  async function openBrowse(startPath) {
    state.browsing = true;
    el.browseMask.hidden = false;
    await loadBrowse(startPath || state.session.work_dir || "");
  }

  async function loadBrowse(path) {
    el.browseList.innerHTML = `<div class="browse-item dim">加载中...</div>`;
    try {
      const d = await rpc("browse", { path });
      state.browsePath = d.path;
      el.browsePath.textContent = d.path;

      const rows = [];
      if (d.parent) {
        rows.push(
          `<div class="browse-item" data-nav="parent"><span class="ico">UP</span>` +
          `<span class="nm">..</span></div>`
        );
      }
      for (const dir of d.dirs) {
        rows.push(
          `<div class="browse-item" data-nav="dir" data-path="${esc(dir.path)}">` +
          `<span class="ico">DIR</span><span class="nm">${esc(dir.name)}</span></div>`
        );
      }
      for (const f of d.files) {
        rows.push(
          `<div class="browse-item" data-nav="file" data-path="${esc(f.path)}">` +
          `<span class="ico">FILE</span><span class="nm">${esc(f.name)}</span>` +
          `<span class="sz">${fmtSize(f.size)}</span></div>`
        );
      }
      if (rows.length === 0) {
        rows.push(`<div class="browse-item dim">(空目录)</div>`);
      }
      el.browseList.innerHTML = rows.join("");
      state._parentPath = d.parent;

      el.browseList.querySelectorAll(".browse-item[data-nav]").forEach((node) => {
        node.onclick = () => {
          const kind = node.dataset.nav;
          if (kind === "parent") {
            if (state._parentPath) loadBrowse(state._parentPath);
          } else if (kind === "dir") {
            loadBrowse(node.dataset.path);
          } else if (kind === "file") {
            // 文件模式: 直接添加为附件
            if (!state.browsing) {
              rpc("add_files", { files: [node.dataset.path] })
                .then(() => toast("已添加文件", "ok"))
                .catch((e) => toast(e.message, "err"));
            }
          }
        };
        // 双击目录直接进入
        node.ondblclick = () => {
          if (node.dataset.nav === "dir") loadBrowse(node.dataset.path);
        };
      });
    } catch (e) {
      el.browseList.innerHTML =
        `<div class="browse-item dim">无法读取: ${esc(e.message)}</div>`;
    }
  }

  async function chooseBrowsePath() {
    if (!state.browsePath) return;
    try {
      const s = await rpc("set_config", { work_dir: state.browsePath });
      applyState(s);
      logLine(`[前端] 工作目录设为 ${state.browsePath}`, "ok");
      toast("工作目录已设置", "ok");
      el.browseMask.hidden = true;
    } catch (e) {
      toast("设置失败: " + e.message, "err");
    }
  }

  // ------------------------------------------------------------------
  // 目录比对
  // ------------------------------------------------------------------
  let diffPickTarget = null;

  async function runDiff() {
    const oldDir = el.diffOld.value.trim();
    const newDir = el.diffNew.value.trim();
    if (!oldDir || !newDir) {
      toast("请填写旧目录和新目录", "warn");
      return;
    }
    el.diffResult.textContent = "比对中...";
    try {
      const d = await rpc("dir_diff", { old_dir: oldDir, new_dir: newDir });
      const lines = [];
      const push = (cls, items, prefix) => {
        if (!items || !items.length) return;
        for (const it of items) {
          lines.push(
            `<span class="${cls}">${prefix} ${esc(it.path)}` +
            (it.size != null ? ` (${fmtSize(it.size)})` : "") +
            `</span>`
          );
        }
      };
      lines.push(`<span>新增 ${d.added?.length || 0} / 删除 ${d.removed?.length || 0} / 修改 ${d.modified?.length || 0} / 未变 ${d.same_count || 0}</span>`);
      lines.push("");
      push("add", d.added, "+");
      push("del", d.removed, "-");
      push("mod", d.modified, "~");
      if (lines.length <= 2) lines.push(`<span>两个目录完全一致</span>`);
      el.diffResult.innerHTML = lines.join("\n");
    } catch (e) {
      el.diffResult.innerHTML = `<span class="del">比对失败: ${esc(e.message)}</span>`;
    }
  }

  // ------------------------------------------------------------------
  // 发送
  // ------------------------------------------------------------------
  async function send() {
    const text = el.input.value.trim();
    if (!text) {
      toast("请输入内容", "warn");
      return;
    }
    if (!state.session.work_dir) {
      toast("请先设置工作目录", "warn");
      return;
    }

    el.btnSend.disabled = true;
    addMessage("user", text);
    el.input.value = "";

    /*
     * 先放占位再发 RPC。
     * 之前是 await rpc("send") 之后才 showTyping(), 而回复可能比
     * RPC 的响应先到: reply 事件先执行 removeTyping(), 紧接着
     * await 返回又把占位加回来 —— 界面上就多出一条永远停在
     * "正在回复"的 AI 消息。
     */
    showTyping();

    try {
      await rpc("send", { text });
    } catch (e) {
      removeTyping();
      addMessage("error", e.message);
      el.btnSend.disabled = false;
      toast(e.message, "err");
    }
  }

  async function stop() {
    try {
      await rpc("stop");
      toast("已发送急停", "warn");
    } catch (e) {
      toast("急停失败: " + e.message, "err");
    }
  }

  /**
   * 强制停止思考: 不杀 PowerShell, 只中断等待 AI 回复。
   * 后端会尝试点击网页的停止生成按钮。
   */
  async function stopThinking() {
    el.btnStopThinking.disabled = true;
    try {
      const r = await rpc("stop_thinking");
      if (r && r.aborted) {
        toast("已停止思考", "warn");
      } else if (r && r.was_busy) {
        toast("已停止 askai 等待", "warn");
      } else {
        toast("当前没有进行中的对话", "warn");
      }
    } catch (e) {
      toast("停止失败: " + e.message, "err");
    } finally {
      el.btnStopThinking.disabled = false;
    }
  }

  // ------------------------------------------------------------------
  // 工具按钮
  // ------------------------------------------------------------------
  async function doScreenshot() {
    try {
      el.hint.textContent = "截图...";
      const d = await rpc("screenshot", {});
      el.previewImage.src = d.url;
      el.imageMask.hidden = false;
      logLine(`[前端] 截图: ${d.path}`, "ok");
      el.hint.textContent = "就绪";
    } catch (e) {
      toast("截图失败: " + e.message, "err");
      el.hint.textContent = "截图失败";
    }
  }

  async function doTree() {
    if (!state.session.work_dir) {
      toast("请先设置工作目录", "warn");
      return;
    }
    try {
      const d = await rpc("list_tree", { dir: state.session.work_dir });
      const files = d.files || [];
      logLine(`[前端] 目录树: ${d.count} 个文件`, "ok");
      const preview = files.slice(0, 40)
        .map((f) => `  ${f.path}  (${fmtSize(f.size)})`)
        .join("\n");
      addMessage("tool", `目录树 (共 ${d.count} 个文件${d.truncated ? ", 已截断" : ""}):\n${preview}`);
    } catch (e) {
      toast("读取目录树失败: " + e.message, "err");
    }
  }

  async function doBackup() {
    if (!state.session.work_dir) {
      toast("请先设置工作目录", "warn");
      return;
    }
    const ts = new Date().toISOString().replace(/[:.]/g, "-").slice(0, 19);
    const target = `${state.session.work_dir}\\backup_${ts}.zip`;
    toast("正在备份...", "");
    try {
      const r = await rpc("core", {
        cmd: "run_ps",
        args: {
          script: `Compress-Archive -Path '${state.session.work_dir}\\*' -DestinationPath '${target}' -Force`,
          timeout_ms: 300000,
        },
      });
      if (r.exit_code === 0) {
        logLine(`[前端] 备份完成: ${target}`, "ok");
        toast("备份完成", "ok");
      } else {
        throw new Error(r.stdout || "备份命令失败");
      }
    } catch (e) {
      toast("备份失败: " + e.message, "err");
    }
  }

  async function doExport() {
    try {
      const d = await rpc("export_chat", {});
      const blob = new Blob([d.content], { type: "text/markdown;charset=utf-8" });
      const url = URL.createObjectURL(blob);
      const a = document.createElement("a");
      a.href = url;
      a.download = `askai_chat_${Date.now()}.md`;
      a.click();
      URL.revokeObjectURL(url);
      toast("已下载聊天记录", "ok");
    } catch (e) {
      toast("导出失败: " + e.message, "err");
    }
  }

  // ------------------------------------------------------------------
  // 自定义下拉 (原生 select 的选项面板无法毛玻璃)
  // ------------------------------------------------------------------

  // 合法模型值, 必须与后端 VALID_MODELS 一致。
  // 收到未知值时回落到默认, 否则下拉框会显示一个不存在的项且无法再选。
  const VALID_MODELS = ["网页版", "API"];
  const DEFAULT_MODEL = "网页版";

  function setModelValue(v) {
    let value = String(v || "").trim();
    if (!VALID_MODELS.includes(value)) {
      if (value) {
        console.warn("[askai] 未知模型值, 回落:", value);
      }
      value = DEFAULT_MODEL;
    }
    state.modelValue = value;
    if (el.modelValue) el.modelValue.textContent = state.modelValue;
    if (el.modelPanel) {
      el.modelPanel.querySelectorAll(".dd-item").forEach((n) => {
        n.classList.toggle("selected", n.dataset.value === state.modelValue);
      });
    }
  }

  function closeDropdown() {
    if (!el.modelPanel) return;
    el.modelPanel.hidden = true;
    el.modelTrigger.setAttribute("aria-expanded", "false");
  }

  function toggleDropdown() {
    if (!el.modelPanel) return;
    const willOpen = el.modelPanel.hidden;
    el.modelPanel.hidden = !willOpen;
    el.modelTrigger.setAttribute("aria-expanded", willOpen ? "true" : "false");
  }

  function initDropdown() {
    if (!el.modelTrigger) return;

    el.modelTrigger.onclick = (e) => {
      e.stopPropagation();
      toggleDropdown();
    };

    el.modelPanel.querySelectorAll(".dd-item").forEach((item) => {
      item.onclick = (e) => {
        e.stopPropagation();
        setModelValue(item.dataset.value);
        closeDropdown();
        syncConfig();
      };
    });

    // 点击外部关闭
    document.addEventListener("click", (e) => {
      if (!el.modelDd.contains(e.target)) closeDropdown();
    });

    // ESC 关闭
    document.addEventListener("keydown", (e) => {
      if (e.key === "Escape") closeDropdown();
    });
  }

  // ------------------------------------------------------------------
  // 设置同步
  // ------------------------------------------------------------------
  let configTimer = null;

  function syncConfig() {
    clearTimeout(configTimer);
    configTimer = setTimeout(async () => {
      try {
        const s = await rpc("set_config", {
          model: state.modelValue,
          auto_execute: el.autoExecute.checked,
          enable_delay: el.enableDelay.checked,
          delay_min: parseInt(el.delayMin.value, 10) || 0,
          delay_max: parseInt(el.delayMax.value, 10) || 0,
        });
        applyState(s);
      } catch (e) {
        // 静默失败, 下次再同步
      }
    }, 350);
  }

  // ------------------------------------------------------------------
  // 背景 (内置动态渐变 / 自定义图片)
  //
  // 出于版权原因, 不再内置第三方壁纸。两种来源:
  //   gradient = CSS 生成的动态渐变
  //   image    = 用户自己的图片, 存在用户目录, 通过 /api/bg 输出
  // ------------------------------------------------------------------

  const BG_GRADIENT = "gradient";
  const BG_IMAGE = "image";
  const BG_MAX_BYTES = 48 * 1024 * 1024;

  /** 把后端返回的 background 对象应用到 DOM */
  function applyBackground(bg) {
    if (!bg || !el.appBg) return;
    const kind = bg.kind === BG_IMAGE ? BG_IMAGE : BG_GRADIENT;
    el.appBg.dataset.kind = kind;

    if (kind === BG_IMAGE && bg.has_image) {
      // 带版本号, 换图后强制浏览器重新拉取
      el.appBg.style.backgroundImage =
        `url("/api/bg?v=${encodeURIComponent(bg.version || 0)}")`;
    } else {
      // 渐变模式: 清掉内联图片, 让 CSS 里的 linear-gradient 生效
      el.appBg.style.backgroundImage = "";
    }

    // 弹窗里的状态
    const name = bg.name || "";
    if (el.bgImageName) {
      el.bgImageName.textContent = name || "未选择";
    }
    if (el.bgSwatchImage) {
      el.bgSwatchImage.style.backgroundImage =
        (kind === BG_IMAGE && bg.has_image)
          ? `url("/api/bg?v=${encodeURIComponent(bg.version || 0)}")`
          : "";
    }
    if (el.bgCustomState) {
      el.bgCustomState.textContent = name ? `当前: ${name}` : "未选择文件";
    }
    if (el.btnBgClear) {
      el.btnBgClear.disabled = !(kind === BG_IMAGE && bg.has_image);
    }
    if (el.bgOptionImage) {
      el.bgOptionImage.classList.toggle("has-image",
        !!(kind === BG_IMAGE && bg.has_image));
    }

    // 单选按钮同步
    document.querySelectorAll('input[name="bg-kind"]').forEach((r) => {
      r.checked = (r.value === kind);
      const card = r.closest(".bg-option");
      if (card) card.classList.toggle("checked", r.checked);
    });
  }

  /** 校验浏览器里选的文件, 返回可读的错误或空串 */
  function checkImageFile(file) {
    if (!file) return "没有选择文件";
    if (file.size <= 0) return "文件是空的";
    if (file.size > BG_MAX_BYTES) {
      return `图片太大 (${(file.size / 1048576).toFixed(1)} MB), 上限 ${BG_MAX_BYTES / 1048576} MB`;
    }
    const ok = ["image/png", "image/jpeg", "image/gif", "image/webp"];
    if (file.type && !ok.includes(file.type)) {
      return "只支持 PNG / JPG / GIF / WebP";
    }
    return "";
  }

  /** 走 HTTP 上传: 浏览器 -> 后端, 不用碰原生对话框 */
  async function uploadBackgroundFile(file) {
    const bad = checkImageFile(file);
    if (bad) {
      toast(bad, "err", 5000);
      return;
    }

    el.btnBgUpload.disabled = true;
    const old = el.btnBgUpload.textContent;
    el.btnBgUpload.textContent = "上传中";
    try {
      const fd = new FormData();
      fd.append("file", file, file.name || "background");
      const resp = await fetch("/api/bg", {
        method: "POST",
        headers: { "X-Askai-Token": TOKEN },
        body: fd,
      });
      let data = null;
      try { data = await resp.json(); } catch (_) { /* 非 JSON */ }
      if (!resp.ok) {
        throw new Error((data && data.error) || `上传失败 HTTP ${resp.status}`);
      }
      applyBackground(data.background);
      logLine(`[前端] 背景已设为 ${file.name}`, "ok");
      toast("背景已更新", "ok");
    } catch (e) {
      toast(e.message, "err", 5000);
    } finally {
      el.btnBgUpload.disabled = false;
      el.btnBgUpload.textContent = old;
    }
  }

  /** 让后端弹原生对话框选本机图片 (适合家里本机用) */
  async function pickLocalBackground() {
    el.btnBgSelect.disabled = true;
    try {
      const d = await rpc("pick_background");
      if (d && d.background) applyBackground(d.background);
      if (d && d.picked) toast("背景已更新", "ok");
    } catch (e) {
      toast("选择失败: " + e.message, "err", 5000);
    } finally {
      el.btnBgSelect.disabled = false;
    }
  }

  /** 切回内置动态渐变并删掉已存图片 */
  async function clearBackground() {
    try {
      const bg = await rpc("set_background", { kind: BG_GRADIENT });
      applyBackground(bg);
      toast("已切回内置渐变", "ok");
    } catch (e) {
      toast("切换失败: " + e.message, "err", 5000);
    }
  }

  function openBgModal() {
    el.bgMask.hidden = false;
    el.btnBg.setAttribute("aria-expanded", "true");
    if (state.session.background) applyBackground(state.session.background);
  }

  function closeBgModal() {
    el.bgMask.hidden = true;
    el.btnBg.setAttribute("aria-expanded", "false");
  }

  function initBackground() {
    if (!el.btnBg) return;

    el.btnBg.onclick = (e) => {
      e.stopPropagation();
      if (el.bgMask.hidden) openBgModal();
      else closeBgModal();
    };

    el.btnBgClose.onclick = closeBgModal;
    el.btnBgDone.onclick = closeBgModal;

    // 点遮罩关闭
    el.bgMask.addEventListener("click", (e) => {
      if (e.target === el.bgMask) closeBgModal();
    });

    // 单选: 切渐变 = 立刻生效; 切图片 = 只切选中态, 等用户选文件
    document.querySelectorAll('input[name="bg-kind"]').forEach((r) => {
      r.onchange = () => {
        document.querySelectorAll(".bg-option").forEach((c) => {
          c.classList.toggle("checked", c.dataset.kind === r.value);
        });
        if (r.value === BG_GRADIENT) {
          clearBackground();
        } else if (!state.session.background ||
                   !state.session.background.has_image) {
          toast("点「选择本机图片」或「上传图片」挑一张", "", 4200);
        } else {
          rpc("set_background", { kind: BG_IMAGE })
            .then(applyBackground)
            .catch((e) => toast(e.message, "err"));
        }
      };
    });

    // 本机选择: 后端原生对话框
    el.btnBgSelect.onclick = pickLocalBackground;

    // 浏览器上传: 隐藏 input 由按钮触发
    el.btnBgUpload.onclick = () => el.bgFile.click();
    el.bgFile.onchange = async () => {
      const f = el.bgFile.files && el.bgFile.files[0];
      // 清空 value, 这样选同一个文件也能再次触发 change
      el.bgFile.value = "";
      if (f) await uploadBackgroundFile(f);
    };

    el.btnBgClear.onclick = clearBackground;
  }

  // ------------------------------------------------------------------
  // 事件绑定
  // ------------------------------------------------------------------
  function bind() {
    el.btnPickDir.onclick = () => {
      state.browsing = true;
      openBrowse();
    };

    el.btnSend.onclick = send;
    el.btnStop.onclick = stop;
    el.btnStopThinking.onclick = stopThinking;

    el.input.addEventListener("keydown", (e) => {
      if (e.key === "Enter" && (e.ctrlKey || e.metaKey)) {
        e.preventDefault();
        send();
      }
    });

    // 自动增高
    el.input.addEventListener("input", () => {
      el.input.style.height = "auto";
      el.input.style.height = Math.min(el.input.scrollHeight, 240) + "px";
    });

    el.btnAddFile.onclick = () => {
      state.browsing = false;
      openBrowse();
    };

    el.btnClearFiles.onclick = async () => {
      try {
        await rpc("clear_files");
      } catch (e) {
        toast(e.message, "err");
      }
    };

    el.btnClearChat.onclick = async () => {
      el.messages.innerHTML =
        `<div class="empty-hint"><p>对话已清空。</p></div>`;
      try { await rpc("clear_chat"); } catch (_) { /* ignore */ }
    };

    el.btnClearLog.onclick = () => { el.log.innerHTML = ""; };
    el.btnExport.onclick = doExport;

    el.btnScreenshot.onclick = doScreenshot;
    el.btnTree.onclick = doTree;
    el.btnBackup.onclick = doBackup;
    el.btnDiff.onclick = () => { el.diffMask.hidden = false; };

    // 主题
    el.btnTheme.onclick = () => {
      const cur = document.body.dataset.theme;
      const next = cur === "dark" ? "light" : "dark";
      document.body.dataset.theme = next;
      localStorage.setItem("askai-theme", next);
    };

    // 配置变更
    [el.autoExecute, el.enableDelay, el.delayMin, el.delayMax]
      .forEach((n) => n.addEventListener("change", syncConfig));

    // 安全确认
    el.btnAllow.onclick = () => answerConfirm(true);
    el.btnDeny.onclick = () => answerConfirm(false);

    // 目录浏览
    el.btnBrowseUp.onclick = () => {
      if (state._parentPath) loadBrowse(state._parentPath);
    };
    el.btnBrowseClose.onclick = () => { el.browseMask.hidden = true; };
    el.btnBrowseChoose.onclick = () => {
      if (state.browsing) chooseBrowsePath();
      else el.browseMask.hidden = true;
    };

    // 目录比对
    el.btnDiffRun.onclick = runDiff;
    el.btnDiffClose.onclick = () => { el.diffMask.hidden = true; };
    [["#diff-old", "diffOld"], ["#diff-new", "diffNew"]].forEach(() => {});
    el.diffOld.onfocus = () => { diffPickTarget = "old"; };
    el.diffNew.onfocus = () => { diffPickTarget = "new"; };

    // 图片
    el.btnImageClose.onclick = () => {
      el.imageMask.hidden = true;
      el.previewImage.src = "";
    };

    // 点遮罩关闭 (确认框除外, 防止误点)
    [el.browseMask, el.diffMask, el.imageMask].forEach((m) => {
      m.addEventListener("click", (e) => {
        if (e.target === m) m.hidden = true;
      });
    });

    // ESC 关闭弹窗
    document.addEventListener("keydown", (e) => {
      if (e.key !== "Escape") return;
      if (!el.imageMask.hidden) el.imageMask.hidden = true;
      else if (!el.diffMask.hidden) el.diffMask.hidden = true;
      else if (!el.browseMask.hidden) el.browseMask.hidden = true;
    });
  }

  // ------------------------------------------------------------------
  // 启动
  // ------------------------------------------------------------------
  function boot() {
    const savedTheme = localStorage.getItem("askai-theme");
    if (savedTheme) document.body.dataset.theme = savedTheme;

    if (!TOKEN) {
      logLine("[前端] 缺少 token, 无法连接。请通过 http://127.0.0.1:<port>/ 访问", "err");
      toast("缺少访问令牌, 请用服务端给的地址打开", "err", 8000);
      return;
    }

    initDropdown();
    initBackground();
    bind();
    connect();
    logLine("[前端] 初始化完成");
  }

  if (document.readyState === "loading") {
    document.addEventListener("DOMContentLoaded", boot);
  } else {
    boot();
  }
})();
