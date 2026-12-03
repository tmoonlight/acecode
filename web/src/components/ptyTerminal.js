// 一个终端(xterm 实例 + 到 daemon 的 WebSocket)的命令式生命周期。
// 底部控制台(ConsoleDock)和右侧详情面板的终端页签(PreviewTerminal)共用这一份;
// 本模块带着 xterm,只能被按需加载的组件引用。
//
// 协议(lib/consoleDock.js::parsePtyFrame):服务端 binary 帧首字节 0x00 为
// JSON 控制帧({cursor}/{exit_code}),其余为原始 VT 字节直喂 xterm;键入
// 字节原样 ws.send。断线(非 1000)按 nextReconnectDelay 退避,携带本地
// cursor 续传。

import { Terminal } from '@xterm/xterm';
import { FitAddon } from '@xterm/addon-fit';
import '@xterm/xterm/css/xterm.css';

import { createApi } from '../lib/api.js';
import { getToken } from '../lib/auth.js';
import { matchAppShortcut } from '../lib/appShortcuts.js';
import { nextReconnectDelay, parsePtyFrame, ptyWsUrl } from '../lib/consoleDock.js';
import { CONSOLE_FONT_SIZE, resolveConsoleFont } from '../lib/consoleFont.js';
import { copyTextToSystemClipboard, readTextFromSystemClipboard } from '../lib/systemClipboard.js';

const api = createApi();

export const PTY_TERMINAL_THEMES = {
  dark: {
    background: '#181818', foreground: '#cccccc',
    cursor: '#cccccc', selectionBackground: 'rgba(204,204,204,0.25)',
  },
  light: {
    background: '#fbfbfb', foreground: '#3b3b3b',
    cursor: '#3b3b3b', selectionBackground: 'rgba(59,59,59,0.18)',
  },
};

export function ptyTerminalTheme(mode) {
  return PTY_TERMINAL_THEMES[mode === 'dark' ? 'dark' : 'light'];
}

// 在 container 里建一个 xterm 并连上终端 id。container 此刻必须已在页面里且有尺寸
// (xterm 打开时要量字符宽高)。返回的 entry 字段供调用方直接读(term / fit / ws /
// cursor / disposed),回调:
//   onTitle(title)        终端里的程序经 OSC 0/2 改了标题
//   onExit(code)          进程退出
//   onGone()              daemon 已经没有这个终端(daemon 重启过)
//   shouldReconnect()     异常断线后是否继续重连,缺省一直重连到退出为止
export function createPtyTerminal({
  id,
  container,
  mode = 'light',
  onTitle,
  onExit,
  onGone,
  shouldReconnect,
}) {
  const entry = {
    id,
    term: null, fit: null, ws: null, container,
    cursor: 0, tries: 0, reconnectTimer: null, resizeTimer: null,
    disposed: false, exited: false,
  };

  const scheduleResize = (cols, rows) => {
    if (entry.disposed) return;
    if (entry.resizeTimer) clearTimeout(entry.resizeTimer);
    // 100ms 防抖(opencode 同款):拖拽中不打爆 resize 端点。
    entry.resizeTimer = setTimeout(() => {
      entry.resizeTimer = null;
      api.resizePty(id, cols, rows).catch(() => {});
    }, 100);
  };

  const connect = () => {
    if (entry.disposed) return;
    const url = ptyWsUrl({
      id,
      cursor: entry.cursor,
      token: getToken() || '',
      pageProtocol: location.protocol,
      pageHost: location.host,
    });
    const ws = new WebSocket(url);
    ws.binaryType = 'arraybuffer';
    entry.ws = ws;

    ws.onopen = () => {
      if (entry.disposed || entry.ws !== ws) return;
      entry.tries = 0;
      // 重连后把当前尺寸推给后端(连接断开期间可能拖过大小)。
      if (entry.term) scheduleResize(entry.term.cols, entry.term.rows);
    };
    ws.onmessage = (ev) => {
      if (entry.disposed || entry.ws !== ws) return;
      if (typeof ev.data === 'string') {
        entry.term?.write(ev.data);
        entry.cursor += ev.data.length;
        return;
      }
      const frame = parsePtyFrame(ev.data);
      if (frame.kind === 'data') {
        entry.term?.write(frame.bytes);
        entry.cursor += frame.bytes.length;
        return;
      }
      const payload = frame.payload;
      if (!payload) return;
      if (typeof payload.cursor === 'number') entry.cursor = payload.cursor;
      if (typeof payload.exit_code === 'number') {
        entry.exited = true;
        onExit?.(payload.exit_code);
        if (entry.term) {
          entry.term.options.disableStdin = true;
          entry.term.write(
            `\r\n\x1b[90m[process exited with code ${payload.exit_code}]\x1b[0m\r\n`);
        }
      }
    };
    ws.onclose = (ev) => {
      if (entry.ws === ws) entry.ws = null;
      if (entry.disposed) return;
      if (ev.code === 1000) {
        // 正常关闭又没收到过退出通知:daemon 不认识这个终端了,重连没有意义。
        if (!entry.exited) onGone?.();
        return;
      }
      if (entry.exited || (shouldReconnect && !shouldReconnect())) return;
      entry.reconnectTimer = setTimeout(() => {
        entry.reconnectTimer = null;
        entry.tries += 1;
        connect();
      }, nextReconnectDelay(entry.tries));
    };
  };

  const term = new Terminal({
    fontSize: CONSOLE_FONT_SIZE,
    fontFamily: resolveConsoleFont(container.ownerDocument, CONSOLE_FONT_SIZE),
    scrollback: 10000,
    cursorBlink: true,
    theme: ptyTerminalTheme(mode),
    convertEol: false,
  });
  const fit = new FitAddon();
  term.loadAddon(fit);
  term.open(container);
  // Ctrl+` 必须放行冒泡到 window(useGlobalShortcut),否则终端聚焦时
  // toggle 失灵 — opencode 同款处理,最易踩的坑。
  // Ctrl+K(搜索面板)同理:xterm 处理过的键会 stopPropagation,不放行的话
  // 终端聚焦时快捷键静默失效;代价是 shell 里的 Ctrl+K(bash kill-line)
  // 让位给应用快捷键,与 VS Code 集成终端默认行为一致。
  term.attachCustomKeyEventHandler((ev) => {
    const shortcut = matchAppShortcut(ev);
    if (shortcut && !['stop', 'reasoningUp', 'reasoningDown', 'dictation'].includes(shortcut)) return false;
    return true;
  });
  term.onData((data) => {
    if (entry.ws && entry.ws.readyState === WebSocket.OPEN) entry.ws.send(data);
  });
  term.onResize(({ cols, rows }) => scheduleResize(cols, rows));
  // 终端内程序经 OSC 0/2 设置标题(cmd 的 title 命令 / TUI 应用) →
  // 标题跟随,并同步回 daemon(刷新恢复会话时标题不丢)。
  term.onTitleChange((title) => {
    onTitle?.(title);
    const trimmed = String(title || '').trim();
    if (trimmed) api.setPtyTitle(id, trimmed).catch(() => {});
  });
  entry.term = term;
  entry.fit = fit;

  entry.refit = () => {
    try { fit.fit(); } catch {}
  };
  entry.focus = () => {
    term.focus();
    // xterm 的可输入元素是隐藏 textarea;rAF 等 open/display 切换完成后再
    // 聚焦,避免 display:none 期间 focus 落空。
    requestAnimationFrame(() => { try { term.textarea?.focus(); } catch {} });
  };
  // 把文本当作键入送进终端(不自动回车)。连接没开着时返回 false。
  entry.send = (text) => {
    if (!text || entry.disposed || !entry.ws || entry.ws.readyState !== WebSocket.OPEN) return false;
    entry.ws.send(text);
    return true;
  };
  entry.dispose = () => {
    if (entry.disposed) return;
    entry.disposed = true;
    if (entry.reconnectTimer) clearTimeout(entry.reconnectTimer);
    if (entry.resizeTimer) clearTimeout(entry.resizeTimer);
    if (entry.ws) {
      try { entry.ws.onclose = entry.ws.onmessage = null; entry.ws.close(1000); } catch {}
    }
    try { term.dispose(); } catch {}
  };

  connect();
  return entry;
}

// VS Code 式终端右键(rightClickBehavior=copyPaste):有选区 → 复制并清选区;
// 无选区 → 把剪贴板文本粘进终端。粘贴走 term.paste —— 它按 bracketed-paste 模式
// 正确包装后经 onData → ws.send,多行粘贴不会被 shell 逐行抢跑(同 xterm Ctrl+V)。
// 返回是否粘贴了内容(调用方据此把焦点放回终端)。
export async function ptyTerminalCopyOrPaste(term) {
  if (!term) return false;
  try {
    if (typeof term.hasSelection === 'function' && term.hasSelection()) {
      const sel = term.getSelection?.() || '';
      if (sel) {
        await copyTextToSystemClipboard(sel);
        term.clearSelection?.();
        return false;
      }
    }
    const result = await readTextFromSystemClipboard();
    if (result?.ok && result.text) {
      term.paste(result.text);
      return true;
    }
  } catch { /* 剪贴板读写失败静默忽略 */ }
  return false;
}
