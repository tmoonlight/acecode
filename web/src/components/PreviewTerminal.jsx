// 右侧详情面板的「终端」页签:一个页签一个终端,占满页签内容区。
//
// xterm 实例存在 lib/previewTerminalRegistry.js(组件之外):详情面板隐藏、切页签、
// 切会话都会卸载本组件,这里只把实例的承载元素接上 / 摘下,不销毁。关页签时由
// ChatView 销毁实例并结束终端。本文件带着 xterm,只能按需加载。

import { useEffect, useLayoutEffect, useRef } from 'react';
import { desktopHostOs } from '../lib/desktopFilesystemTransfer.js';
import { FILE_TREE_DROP_EVENT, fileTreeTerminalText } from '../lib/fileTreeDrop.js';
import { previewTerminal, registerPreviewTerminal } from '../lib/previewTerminalRegistry.js';
import { useTheme } from '../theme.jsx';
import { createPtyTerminal, ptyTerminalCopyOrPaste, ptyTerminalTheme } from './ptyTerminal.js';

function attachTerminal(ptyId, container, mode) {
  const existing = previewTerminal(ptyId);
  if (existing) {
    container.appendChild(existing.host);
    return existing;
  }
  // xterm 打开时要量字符宽高,承载元素先进页面再建实例。
  const host = document.createElement('div');
  host.className = 'ace-preview-terminal-host';
  container.appendChild(host);
  const terminal = createPtyTerminal({
    id: ptyId,
    container: host,
    mode,
    // 页签没显示时回调先记在实例上,下次显示时由组件补报。
    onTitle: (title) => {
      terminal.title = String(title || '').trim();
      terminal.listener?.onTitle?.(terminal.title);
    },
    onExit: () => terminal.listener?.onExit?.(),
    onGone: () => {
      terminal.exited = true;
      terminal.term.options.disableStdin = true;
      terminal.term.write('\r\n\x1b[90m[terminal session ended]\x1b[0m\r\n');
      terminal.listener?.onExit?.();
    },
  });
  terminal.host = host;
  terminal.title = '';
  registerPreviewTerminal(ptyId, terminal);
  return terminal;
}

export function PreviewTerminal({ ptyId, onTitle, onExit }) {
  const { theme: mode } = useTheme();
  const containerRef = useRef(null);
  const listenerRef = useRef({ onTitle, onExit });
  listenerRef.current = { onTitle, onExit };

  useLayoutEffect(() => {
    const container = containerRef.current;
    if (!container || !ptyId) return undefined;
    const terminal = attachTerminal(ptyId, container, mode);
    terminal.listener = {
      onTitle: (title) => listenerRef.current.onTitle?.(title),
      onExit: () => listenerRef.current.onExit?.(),
    };
    // 页签不在前台期间发生的变化补报一次。
    if (terminal.title) terminal.listener.onTitle(terminal.title);
    if (terminal.exited) terminal.listener.onExit();

    let frame = 0;
    const refit = () => {
      if (frame) return;
      frame = requestAnimationFrame(() => {
        frame = 0;
        if (container.clientWidth > 0 && container.clientHeight > 0) terminal.refit();
      });
    };
    const observer = new ResizeObserver(refit);
    observer.observe(container);
    const focusFrame = requestAnimationFrame(() => {
      terminal.refit();
      // 承载元素摘下期间 xterm 不重绘,接回后整屏刷一次。
      try { terminal.term.refresh(0, terminal.term.rows - 1); } catch {}
      terminal.focus();
    });
    return () => {
      observer.disconnect();
      if (frame) cancelAnimationFrame(frame);
      cancelAnimationFrame(focusFrame);
      terminal.listener = null;
      if (terminal.host.parentNode === container) container.removeChild(terminal.host);
    };
    // mode 只在首次创建时用,之后由下面的 effect 跟随主题。
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [ptyId]);

  useEffect(() => {
    const terminal = previewTerminal(ptyId);
    if (terminal?.term) terminal.term.options.theme = ptyTerminalTheme(mode);
  }, [mode, ptyId]);

  // 右侧文件树里的行拖到终端上:贴入加好引号的绝对路径(与底部控制台相同)。
  useEffect(() => {
    const onDrop = (event) => {
      const detail = event.detail;
      if (!detail || detail.handled || detail.kind !== 'console') return;
      if (!containerRef.current?.contains(detail.target)) return;
      const terminal = previewTerminal(ptyId);
      if (!terminal) return;
      detail.handled = terminal.send(fileTreeTerminalText(detail.items, desktopHostOs()));
      if (detail.handled) terminal.focus();
    };
    window.addEventListener(FILE_TREE_DROP_EVENT, onDrop);
    return () => window.removeEventListener(FILE_TREE_DROP_EVENT, onDrop);
  }, [ptyId]);

  return (
    <div
      ref={containerRef}
      className="ace-console-term ace-preview-terminal"
      data-ace-focus-region="terminal"
      data-tab-id={ptyId}
      onContextMenu={(event) => {
        // 与底部控制台相同:有选区复制,没有选区粘贴,不弹通用右键菜单。
        event.preventDefault();
        event.stopPropagation();
        const terminal = previewTerminal(ptyId);
        if (!terminal) return;
        ptyTerminalCopyOrPaste(terminal.term).then((pasted) => { if (pasted) terminal.focus(); });
      }}
    />
  );
}

export default PreviewTerminal;
