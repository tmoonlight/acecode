// 右侧详情面板加号打开的空白页签(版式照 Codex 桌面版的 New Tab「打开」区):
// 文件 / 幻灯片 / 终端 / 侧边聊天 / 变更 / 浏览器。点一张卡片,对应内容就接替这个页签;
// 没开成(取消选文件、建终端失败)时页签原样留着。下面的「最近关闭」列出还能重新打开的
// 页签(与 Ctrl+Shift+T 同一个队列,队列空时不显示)。
//
// 每个 onOpen* 传 null 表示当前页面用不了(卡片禁用);浏览器卡片在宿主没有
// 内嵌浏览器时不显示。

import { useEffect, useRef, useState } from 'react';
import { buildShellMenuItems, normalizeShells } from '../lib/consoleShells.js';
import { AnchoredMenu } from './AnchoredMenu.jsx';
import { SLIDE_THEMES } from '../lib/slides/themes.js';
import { GitBashPathDialog } from './GitBashPathDialog.jsx';
import { VsIcon } from './Icon.jsx';

function ToolCard({ icon, label, disabled, onClick }) {
  return (
    <button type="button" className="ace-preview-newtab-card" disabled={disabled} onClick={() => onClick?.()}>
      <VsIcon name={icon} size={16} />
      <span>{label}</span>
    </button>
  );
}

// 幻灯片卡片:点卡片本身在工作目录里新建一份空白 PPT 并打开;右侧箭头选外观。只有桌面版能改文件,
// 别处不显示。
function SlidesCard({ api, disabled, onOpen }) {
  const cardRef = useRef(null);
  const [editable, setEditable] = useState(false);
  const [menuOpen, setMenuOpen] = useState(false);

  useEffect(() => {
    let alive = true;
    api.health?.().then((health) => { if (alive) setEditable(health?.desktop_managed === true); }, () => {});
    return () => { alive = false; };
  }, [api]);

  if (!editable) return null;
  const blocked = disabled || !onOpen;
  return (
    <div ref={cardRef} className="ace-preview-newtab-card ace-preview-newtab-split">
      <button type="button" className="ace-preview-newtab-split-main" disabled={blocked} onClick={() => onOpen()}>
        <VsIcon name="Slides" size={16} />
        <span>幻灯片</span>
      </button>
      <button type="button" className="ace-preview-newtab-split-caret" title="选择外观" aria-label="选择外观"
        aria-haspopup="menu" aria-expanded={menuOpen} disabled={blocked} onClick={() => setMenuOpen((value) => !value)}>
        <VsIcon name="expandDown" size={14} />
      </button>
      {menuOpen && (
        <AnchoredMenu anchorRef={cardRef} onClose={() => setMenuOpen(false)} width={184} align="end"
          className="ace-console-shell-menu" role="menu">
          {SLIDE_THEMES.map((theme) => (
            <button key={theme.id} type="button" role="menuitem" className="ace-console-shell-item"
              onClick={() => { setMenuOpen(false); onOpen(theme.id); }}>
              <span className="ace-slide-theme-dot" style={{ background: theme.back, color: theme.accents[0] }} />
              <span className="ace-console-shell-label">{theme.name}</span>
            </button>
          ))}
        </AnchoredMenu>
      )}
    </div>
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
        <VsIcon name="terminal" size={16} />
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
  onOpenSlides,
  onOpenTerminal,
  onOpenSideChat,
  onOpenChanges,
  onOpenBrowser,
  // 最近关闭、还能重新打开的页签:[{ id, label, icon }],最近关的在前。点一行,那个页签接替这个空白页签。
  recentlyClosed = [],
  onReopenClosed = null,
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
          <SlidesCard api={api} disabled={pending} onOpen={onOpenSlides ? run(onOpenSlides) : null} />
          <TerminalCard api={api} disabled={pending} onOpen={onOpenTerminal ? run(onOpenTerminal) : null} />
          <ToolCard icon="chat" label="侧边聊天" disabled={pending || !onOpenSideChat} onClick={run(onOpenSideChat)} />
          <ToolCard icon="diff" label="变更" disabled={pending || !onOpenChanges} onClick={run(onOpenChanges)} />
          {browserAvailable && (
            <ToolCard icon="globe" label="浏览器" disabled={pending || !onOpenBrowser} onClick={run(onOpenBrowser)} />
          )}
        </div>
        {recentlyClosed.length > 0 && onReopenClosed && (
          <>
            <h3 className="ace-preview-newtab-heading ace-preview-newtab-heading-next">最近关闭</h3>
            <div className="ace-preview-newtab-recent">
              {recentlyClosed.map((item) => (
                <button
                  key={item.id}
                  type="button"
                  className="ace-preview-newtab-recent-item"
                  disabled={pending}
                  onClick={() => run(onReopenClosed)(item.id)}
                >
                  {item.icon}
                  <span className="ace-preview-newtab-recent-label">{item.label}</span>
                </button>
              ))}
            </div>
          </>
        )}
      </div>
    </div>
  );
}
