// 右侧详情面板加号打开的空白页签(版式照 Codex 桌面版的 New Tab「打开」区):
// 文件 / 终端 / 侧边聊天 / 变更 / 浏览器。点一张卡片,对应内容就接替这个页签;
// 没开成(取消选文件、建终端失败)时页签原样留着。
//
// 每个 onOpen* 传 null 表示当前页面用不了(卡片禁用);浏览器卡片在宿主没有
// 内嵌浏览器时不显示。

import { useEffect, useRef, useState } from 'react';
import { buildShellMenuItems, normalizeShells } from '../lib/consoleShells.js';
import { AnchoredMenu } from './AnchoredMenu.jsx';
import { GitBashPathDialog } from './GitBashPathDialog.jsx';
import { VsIcon } from './Icon.jsx';

function ToolCard({ icon, label, disabled, onClick }) {
  return (
    <button type="button" className="ace-preview-newtab-card" disabled={disabled} onClick={() => onClick?.()}>
      <VsIcon name={icon} size={20} />
      <span>{label}</span>
    </button>
  );
}

// 终端卡片:点卡片本身用默认终端打开;右侧箭头选终端类型(与底部控制台加号旁的下拉相同)。
function TerminalCard({ api, disabled, onOpen }) {
  const cardRef = useRef(null);
  const [shells, setShells] = useState({ shells: [], defaultId: '' });
  const [menuOpen, setMenuOpen] = useState(false);
  const [bashPrompt, setBashPrompt] = useState(false);
  const available = typeof onOpen === 'function';

  useEffect(() => {
    if (!available) return undefined;
    let alive = true;
    const refresh = () => api.listPtyShells()
      .then((data) => { if (alive) setShells(normalizeShells(data)); })
      .catch(() => { /* 列表拉取失败:下拉留空,卡片仍用默认终端 */ });
    refresh();
    window.addEventListener('ace-console-config-changed', refresh);
    return () => {
      alive = false;
      window.removeEventListener('ace-console-config-changed', refresh);
    };
  }, [api, available]);

  const open = async (shellId) => {
    const result = await onOpen?.(shellId);
    // 页签还在(终端没开成)才会走到这里:Git Bash 没找到时让用户指定路径。
    if (result?.needsPath && cardRef.current?.isConnected) setBashPrompt(true);
  };
  const pick = (item) => {
    setMenuOpen(false);
    if (item.needsPath || !item.available) {
      setBashPrompt(true);
      return;
    }
    open(item.id);
  };
  const items = buildShellMenuItems(shells.shells, shells.defaultId);
  const blocked = disabled || !available;

  return (
    <div ref={cardRef} className="ace-preview-newtab-card ace-preview-newtab-split">
      <button
        type="button"
        className="ace-preview-newtab-split-main"
        disabled={blocked}
        onClick={() => open()}
      >
        <VsIcon name="terminal" size={20} />
        <span>终端</span>
      </button>
      <button
        type="button"
        className="ace-preview-newtab-split-caret"
        title="选择终端类型"
        aria-label="选择终端类型"
        aria-haspopup="menu"
        aria-expanded={menuOpen}
        disabled={blocked}
        onClick={() => setMenuOpen((value) => !value)}
      >
        <VsIcon name="expandDown" size={14} />
      </button>
      {menuOpen && (
        <AnchoredMenu
          anchorRef={cardRef}
          onClose={() => setMenuOpen(false)}
          width={184}
          align="end"
          className="ace-console-shell-menu"
          role="menu"
        >
          {items.map((item) => (
            <button
              key={item.id}
              type="button"
              role="menuitem"
              className="ace-console-shell-item"
              data-default={item.isDefault ? 'true' : undefined}
              onClick={() => pick(item)}
            >
              <span className="ace-console-shell-label">{item.label}</span>
              {item.needsPath && <span className="ace-console-shell-tag">需指定路径</span>}
              {item.isDefault && <VsIcon name="check" size={12} className="shrink-0 opacity-70" />}
            </button>
          ))}
          {items.length === 0 && <div className="ace-console-shell-empty">无可用 shell</div>}
        </AnchoredMenu>
      )}
      {bashPrompt && (
        <GitBashPathDialog
          api={api}
          onClose={() => setBashPrompt(false)}
          onSaved={(config) => {
            setShells(normalizeShells(config));
            setBashPrompt(false);
            open('git-bash');
          }}
        />
      )}
    </div>
  );
}

export function PreviewNewTab({
  api,
  browserAvailable = false,
  onOpenFile,
  onOpenTerminal,
  onOpenSideChat,
  onOpenChanges,
  onOpenBrowser,
}) {
  const rootRef = useRef(null);
  // 有的卡片要等一步(选文件、建终端、建浏览器页):等的时候别的卡片先不可点。
  const [pending, setPending] = useState(false);
  const run = (action) => async (...args) => {
    if (pending || typeof action !== 'function') return undefined;
    setPending(true);
    try {
      return await action(...args);
    } finally {
      // 开成了页签已被接替,组件随之卸载,不再写状态。
      if (rootRef.current?.isConnected) setPending(false);
    }
  };

  return (
    <div ref={rootRef} className="ace-preview-newtab">
      <div className="ace-preview-newtab-inner">
        <h3 className="ace-preview-newtab-heading">打开</h3>
        <div className="ace-preview-newtab-grid">
          <ToolCard icon="folderOpen" label="文件" disabled={pending || !onOpenFile} onClick={run(onOpenFile)} />
          <TerminalCard api={api} disabled={pending} onOpen={onOpenTerminal ? run(onOpenTerminal) : null} />
          <ToolCard icon="chat" label="侧边聊天" disabled={pending || !onOpenSideChat} onClick={run(onOpenSideChat)} />
          <ToolCard icon="diff" label="变更" disabled={pending || !onOpenChanges} onClick={run(onOpenChanges)} />
          {browserAvailable && (
            <ToolCard icon="globe" label="浏览器" disabled={pending || !onOpenBrowser} onClick={run(onOpenBrowser)} />
          )}
        </div>
      </div>
    </div>
  );
}
