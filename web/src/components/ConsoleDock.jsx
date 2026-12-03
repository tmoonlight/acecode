// 控制台停靠区(openspec/changes/add-console-dock,specs/console-dock-ui)。
//
// 结构:顶边拖拽手柄 + tab 栏(新建/逐个关闭/整体收起) + 每 tab 一个 xterm
// 容器(display 切换)。xterm/WS/重连等命令式资源全放 ref Map,不进 React
// state — 折叠只把高度归 0,实例与连接全部保活,重开即续(SidePanel 同模式)。
//
// 单个终端的 xterm 与连接协议在 components/ptyTerminal.js(与右侧详情面板的
// 终端页签共用);刷新页面后 listPty 恢复 running 会话并从 cursor=0 回放。

import { useCallback, useEffect, useLayoutEffect, useRef, useState, useSyncExternalStore } from 'react';
import { sessionWorkbench } from '../lib/sessionWorkbench.js';
import { useWorkbenchState } from '../lib/useWorkbenchState.js';
import { withAppShortcutHint } from '../lib/appShortcuts.js';

import { createApi } from '../lib/api.js';
import {
  CONSOLE_DOCK_MIN_HEIGHT,
  activateTab,
  addTab,
  clampDockHeight,
  createDockTabs,
  fitDockHeight,
  markTabExited,
  ptyCreateOptions,
  removeTab,
  renameTab,
  restoreDockTabs,
} from '../lib/consoleDock.js';
import { previewTerminalPtyIds } from '../lib/previewTabs.js';
import { formatDroppedPaths, parseUriList } from '../lib/consoleDropPaths.js';
import { FILE_TREE_DROP_EVENT, fileTreeTerminalText } from '../lib/fileTreeDrop.js';
import { postWindowsNativeFilesystemDrop } from '../lib/desktopNativeFilesystemDrop.js';
import { fileDropDiagnostic } from '../lib/macNativeFileDrag.js';
import { normalizeShells, buildShellMenuItems } from '../lib/consoleShells.js';
import { useTheme } from '../theme.jsx';
import { VsIcon } from './Icon.jsx';
import { AnchoredMenu } from './AnchoredMenu.jsx';
import { GitBashPathDialog } from './GitBashPathDialog.jsx';
import { createPtyTerminal, ptyTerminalCopyOrPaste, ptyTerminalTheme } from './ptyTerminal.js';
import { toast } from './Toast.jsx';

const api = createApi();

// 宿主 OS:desktop 壳由 init_script 注入 window.__ACECODE_OS__;浏览器直连兜底
// 从 userAgent 推断(直连模式拖放拿不到完整路径,功能基本只对 desktop 有意义)。
function detectHostOs() {
  if (typeof window !== 'undefined') {
    const os = window.__ACECODE_OS__;
    if (os === 'windows' || os === 'macos' || os === 'linux') return os;
  }
  const ua = (typeof navigator !== 'undefined' && navigator.userAgent) || '';
  if (/Windows/i.test(ua)) return 'windows';
  if (/Mac/i.test(ua)) return 'macos';
  return 'linux';
}

// 是否由 native 接管系统文件拖放(Windows/WebView2 + macOS/WKWebView)。
// 为真:终端区不 preventDefault,让系统拖放下沉到 native 层后回传路径;
// 为假(Linux/WebKitGTK):走 web drop 直接读 text/uri-list。
function nativeFileDropEnabled() {
  return typeof window !== 'undefined' && window.__ACECODE_NATIVE_FILE_DROP__ === true;
}

// dataTransfer 是否携带文件(区分纯文本拖放,避免对选中文本等误响应)。
function transferHasFiles(dataTransfer) {
  if (!dataTransfer) return false;
  try {
    const types = dataTransfer.types;
    return !!types && Array.from(types).includes('Files');
  } catch {
    return false;
  }
}

const HOST_OS = detectHostOs();
const NATIVE_DROP = nativeFileDropEnabled();

export function ConsoleDock({ owner, open, height: preferredHeight, onHeightChange, onToggle, consoleInfo, preferredCwd = '' }) {
  const { theme: mode } = useTheme();
  const dockRef = useRef(null);
  const [availableHeight, setAvailableHeight] = useState(null);
  const height = fitDockHeight(preferredHeight, availableHeight);

  useLayoutEffect(() => {
    const container = dockRef.current?.parentElement;
    if (!container) return undefined;
    const measure = () => setAvailableHeight(container.clientHeight);
    measure();
    const observer = new ResizeObserver(measure);
    observer.observe(container);
    return () => observer.disconnect();
  }, []);
  const [tabsState, setTabsState] = useWorkbenchState(owner, 'consoleTabs', createDockTabs);
  const [creating, setCreating] = useWorkbenchState(owner, '$consoleCreating', false);
  useSyncExternalStore(sessionWorkbench.subscribe, sessionWorkbench.version, sessionWorkbench.version);
  const allTabs = sessionWorkbench.entries('consoleTabs')
    .filter(([tabOwner]) => sessionWorkbench.get(tabOwner, '$consoleRestored', false) === true)
    .flatMap(([tabOwner, state]) => state.tabs.map((tab) => ({ ...tab, owner: tabOwner })));
  // + 旁 shell 下拉框(控制台 Shell 选择器):可用 shell 列表 / 默认 id / 菜单开合 /
  // 「指定 bash 路径」模态状态。
  const [shells, setShells] = useState([]);
  const [defaultShellId, setDefaultShellId] = useState('');
  const [shellMenuOpen, setShellMenuOpen] = useState(false);
  const shellGroupRef = useRef(null);
  const [bashPrompt, setBashPrompt] = useState(null); // null 或 {} 表示模态打开
  const entriesRef = useRef(new Map()); // id → {term, fit, ws, container, cursor, tries, timers, disposed}
  const bodyRef = useRef(null);
  const tabsStateRef = useRef(tabsState);
  tabsStateRef.current = tabsState;

  const backend = consoleInfo?.backend || '';

  useEffect(() => {
    const refresh = () => api.listPtyShells().then((data) => {
      const normalized = normalizeShells(data);
      setShells(normalized.shells);
      setDefaultShellId(normalized.defaultId);
    }).catch(() => {});
    window.addEventListener('ace-console-config-changed', refresh);
    return () => window.removeEventListener('ace-console-config-changed', refresh);
  }, []);

  // ── xterm 实例生命周期 ─────────────────────────────────────────────

  const focusTab = useCallback((id) => {
    const entry = entriesRef.current.get(id);
    const t = entry?.term;
    if (!t) return;
    t.focus();
    // xterm 的可输入元素是隐藏 textarea;rAF 等 open/display 切换完成后再
    // 聚焦,避免 display:none 期间 focus 落空。
    requestAnimationFrame(() => { try { t.textarea?.focus(); } catch {} });
  }, []);

  const teardownEntry = useCallback((id) => {
    const entry = entriesRef.current.get(id);
    if (!entry) return;
    entry.dispose();
    entriesRef.current.delete(id);
  }, []);

  // tab 容器挂载回调:首次拿到 DOM 时创建 xterm 并连 WS。
  const mountContainer = useCallback((id, tabOwner, el) => {
    if (!el) return;
    // 容器被 React 重建的极端情况:保持原实例(display 切换不触发)。
    if (entriesRef.current.has(id)) return;
    const tabsOf = () => sessionWorkbench.get(tabOwner, 'consoleTabs', createDockTabs).tabs;
    const entry = createPtyTerminal({
      id,
      container: el,
      mode,
      onExit: (exitCode) => {
        sessionWorkbench.set(tabOwner, 'consoleTabs', (s) => markTabExited(s, id, exitCode), createDockTabs);
      },
      onTitle: (title) => {
        sessionWorkbench.set(tabOwner, 'consoleTabs', (s) => renameTab(s, id, title), createDockTabs);
      },
      shouldReconnect: () => {
        const tab = tabsOf().find((t) => t.id === id);
        return !!tab && tab.status !== 'exited';
      },
    });
    entry.owner = tabOwner;
    entriesRef.current.set(id, entry);
    requestAnimationFrame(() => {
      entry.refit();
      // 新建 tab 挂载完成时它已是 activeId(addTab 切激活)→ 焦点直接进终端,
      // 用户敲键即生效,无需先点一下。
      if (tabsStateRef.current.activeId === id) focusTab(id);
    });
  }, [focusTab, mode]);

  // 主题切换:更新所有存活实例的配色。
  useEffect(() => {
    const theme = ptyTerminalTheme(mode);
    for (const entry of entriesRef.current.values()) {
      if (entry.term) entry.term.options.theme = theme;
    }
  }, [mode]);

  // 高度变化 / 展开 / 切 tab:rAF 节流 refit 当前激活终端。
  useEffect(() => {
    if (!open) return;
    const raf = requestAnimationFrame(() => {
      const entry = entriesRef.current.get(tabsState.activeId);
      try { entry?.fit?.fit(); } catch {}
    });
    return () => cancelAnimationFrame(raf);
  }, [open, height, tabsState.activeId]);

  // 切 tab / 展开 dock:焦点跟到激活终端(不挂 height — 拖高时不抢焦点)。
  // 新建 tab 的首次聚焦由 mountContainer 处理(此刻 term 尚未 mount)。
  useEffect(() => {
    if (!open || !tabsState.activeId) return;
    focusTab(tabsState.activeId);
  }, [open, tabsState.activeId, focusTab]);

  // 组件卸载(理论上只在整页离开)回收全部资源。
  useEffect(() => () => {
    for (const id of [...entriesRef.current.keys()]) teardownEntry(id);
  }, [teardownEntry]);

  // ── 会话操作 ───────────────────────────────────────────────────────

  // 新建终端。shellId 省略 → 用默认 shell;指定 → 用该 shell。后端对 git-bash
  // 未指定路径返回 400 {needs_path} → 弹「指定 bash 路径」模态。
  const createTab = useCallback(async (shellId) => {
    if (sessionWorkbench.get(owner, '$consoleCreating', false)) return;
    setCreating(true);
    try {
      const info = await api.createPty(ptyCreateOptions({ shellId, cwd: preferredCwd, owner }));
      setTabsState((s) => addTab(s, info));
    } catch (err) {
      if (err?.body?.needs_path || err?.body?.shell === 'git-bash') {
        setBashPrompt({ shellId: 'git-bash' });
      } else {
        console.warn('[console] create pty failed', err);
      }
    } finally {
      setCreating(false);
    }
  }, [owner, preferredCwd, setCreating, setTabsState]);

  // 拉取当前 OS 可用 shell(dock 打开时一次)。
  const loadShells = useCallback(async () => {
    try {
      const { shells: ns, defaultId } = normalizeShells(await api.listPtyShells());
      setShells(ns);
      setDefaultShellId(defaultId);
    } catch { /* 列表拉取失败:下拉留空,+ 仍用默认 shell */ }
  }, []);

  // Placement follows the trigger while the dock or viewport changes size.
  const toggleShellMenu = useCallback(() => {
    setShellMenuOpen((v) => !v);
  }, []);

  // 下拉选 shell:可用 → 新建 + 持久化为默认;需指定路径(git-bash)→ 弹模态。
  const pickShell = useCallback(async (item) => {
    setShellMenuOpen(false);
    if (!item) return;
    if (item.needsPath || !item.available) {
      setBashPrompt({ shellId: item.id });
      return;
    }
    await createTab(item.id);
    try {
      const { shells: ns, defaultId } =
        normalizeShells(await api.setConsoleShellConfig({ default_shell: item.id }));
      setShells(ns);
      setDefaultShellId(defaultId);
    } catch { /* 默认持久化失败不致命:本次仍以该 shell 打开 */ }
  }, [createTab]);

  // 用户指定的 Git Bash 路径已保存:刷新列表 → 用 git-bash 新建。
  const onBashPathSaved = useCallback(async (config) => {
    const { shells: ns, defaultId } = normalizeShells(config);
    setShells(ns);
    setDefaultShellId(defaultId);
    setBashPrompt(null);
    await createTab('git-bash');
  }, [createTab]);

  const closeTab = useCallback((id) => {
    teardownEntry(id);
    // 关掉最后一个 tab → 整个 dock 收起。副作用(onToggle = 父 setState)
    // 放在 setTabsState 更新器外,避免"在另一组件渲染期间 setState"告警。
    const willBeEmpty = tabsStateRef.current.tabs.filter((t) => t.id !== id).length === 0;
    setTabsState((s) => removeTab(s, id));
    api.deletePty(id).catch(() => {});
    if (willBeEmpty) {
      // 重置 restore 闸门:下次展开重新拉起一个新终端(否则展开后空面板)。
      sessionWorkbench.set(owner, '$consoleRestored', false);
      onToggle(false);
    }
  }, [owner, teardownEntry, onToggle, setTabsState]);

  // 首次展开:恢复 daemon 上仍存活的会话(页面刷新场景,cursor=0 全量回放),
  // 没有则自动建第一个 tab。
  useEffect(() => {
    if (!open || sessionWorkbench.get(owner, '$consoleRestored', false)) return;
    sessionWorkbench.set(owner, '$consoleRestored', 'loading');
    (async () => {
      try {
        const out = await api.listPty(owner);
        const heldByPreviewTabs = previewTerminalPtyIds(sessionWorkbench.get(owner, 'previews', () => ({})));
        const restored = setTabsState((prev) => restoreDockTabs(
          prev, out?.sessions || [], sessionWorkbench.resolve(owner), heldByPreviewTabs,
        ));
        sessionWorkbench.set(owner, '$consoleRestored', true);
        if (restored.tabs.length === 0) await createTab();
      } catch (error) {
        sessionWorkbench.set(owner, '$consoleRestored', false);
        toast({ kind: 'err', text: error?.message || '恢复终端失败' });
      }
    })();
  }, [owner, open, createTab, setTabsState]);

  // dock 打开时拉取可用 shell 列表(+ 旁下拉框)。
  useEffect(() => {
    if (open) loadShells();
  }, [open, loadShells]);

  useEffect(() => {
    setShellMenuOpen(false);
    setBashPrompt(null);
  }, [open, owner]);

  // ── 顶边拖拽(startSidebarResize 模式改纵向,只动 dock 高度) ─────────

  const dragActiveRef = useRef(false);
  const startDrag = useCallback((event) => {
    if (event.button != null && event.button !== 0) return;
    if (dragActiveRef.current) return;
    dragActiveRef.current = true;
    event.preventDefault();
    const startY = event.clientY;
    const startHeight = height;
    document.body.classList.add('ace-resizing');
    if (event.pointerId != null) event.currentTarget.setPointerCapture?.(event.pointerId);

    const onMove = (moveEvent) => {
      const next = clampDockHeight(
        startHeight + (startY - moveEvent.clientY), window.innerHeight);
      onHeightChange(next);
    };
    const onStop = () => {
      dragActiveRef.current = false;
      document.body.classList.remove('ace-resizing');
      window.removeEventListener('pointermove', onMove);
      window.removeEventListener('pointerup', onStop);
      window.removeEventListener('pointercancel', onStop);
    };
    window.addEventListener('pointermove', onMove);
    window.addEventListener('pointerup', onStop, { once: true });
    window.addEventListener('pointercancel', onStop, { once: true });
  }, [height, onHeightChange]);

  // ── 文件拖放注入(plan: 桌面控制台拖放文件 → 插入完整路径)───────────
  // 把拖入终端的文件完整路径作为输入注入对应终端(等同键入,不自动回车)。
  // Windows/macOS 由 native 拦截系统拖放后回传(NATIVE_DROP);Linux/WebKitGTK
  // 直接从 web drop 的 text/uri-list 拿。命中目标终端靠「最近悬停 tab + 时间戳」。

  const [dropHoverTabId, setDropHoverTabId] = useState(null);
  const dropHoverRef = useRef({ tabId: null, ts: 0 });

  const injectTextToTab = useCallback((tabId, text) => {
    if (!text) return false;
    const entry = entriesRef.current.get(tabId);
    if (entry?.ws && !entry.disposed && entry.ws.readyState === WebSocket.OPEN) {
      entry.ws.send(text);
      focusTab(tabId); // 注入后聚焦,用户可直接继续输入 / 回车执行
      return true;
    }
    return false;
  }, [focusTab]);

  const markDropHover = useCallback((tabId) => {
    dropHoverRef.current = { tabId, ts: Date.now() };
    setDropHoverTabId((cur) => (cur === tabId ? cur : tabId));
  }, []);

  const clearDropHover = useCallback((tabId) => {
    if (dropHoverRef.current.tabId === tabId) dropHoverRef.current = { tabId: null, ts: 0 };
    setDropHoverTabId((cur) => (cur === tabId ? null : cur));
  }, []);

  const handleTermDragEnter = useCallback((tabId, event) => {
    if (!transferHasFiles(event.dataTransfer)) return;
    // Web 模式与 Windows additional-object bridge 都需要 preventDefault 才会
    // 触发后续 drop；macOS native 模式不拦，让 WKWebView 原生处理。
    if (!NATIVE_DROP || HOST_OS === 'windows') event.preventDefault();
    markDropHover(tabId);
  }, [markDropHover]);

  const handleTermDragOver = useCallback((tabId, event) => {
    if (!transferHasFiles(event.dataTransfer)) return;
    if (!NATIVE_DROP || HOST_OS === 'windows') {
      event.preventDefault();
      try { event.dataTransfer.dropEffect = 'copy'; } catch { /* 某些环境只读 */ }
    }
    markDropHover(tabId);
  }, [markDropHover]);

  const handleTermDragLeave = useCallback((tabId, event) => {
    // 仅当真正离开容器(relatedTarget 不在容器内)才清,避免在 xterm 内部子元素
    // 之间移动时 enter/leave 抖动造成的误清。
    const to = event.relatedTarget;
    if (to && event.currentTarget.contains(to)) return;
    clearDropHover(tabId);
  }, [clearDropHover]);

  const handleTermDrop = useCallback((tabId, event) => {
    if (NATIVE_DROP) {
      // Windows WebView2:把这一次 drop 的完整 File 批次交给 native,由
      // ICoreWebView2File 取可信绝对路径。成功后接管默认行为,避免 file://
      // 导航再次触发旧兜底；macOS 仍走 WKWebView 原生 performDragOperation。
      if (HOST_OS === 'windows' && postWindowsNativeFilesystemDrop(event.dataTransfer)) {
        event.preventDefault();
        event.stopPropagation();
      }
      return;
    }
    event.preventDefault();
    const uris = parseUriList(event.dataTransfer?.getData?.('text/uri-list') || '');
    clearDropHover(tabId);
    if (uris.length) injectTextToTab(tabId, formatDroppedPaths(uris, HOST_OS));
  }, [injectTextToTab, clearDropHover]);

  // VS Code 式终端右键:有选区 → 复制;无选区 → 粘贴(ptyTerminalCopyOrPaste)。
  // 不弹通用右键菜单(外层 DesktopContextMenu 已对 .ace-console-term 放行)。
  const handleTermContextMenu = useCallback((tabId, event) => {
    event.preventDefault();
    event.stopPropagation();
    const term = entriesRef.current.get(tabId)?.term;
    if (!term) return;
    ptyTerminalCopyOrPaste(term).then((pasted) => { if (pasted) focusTab(tabId); });
  }, [focusTab]);

  // 右侧文件树里的行拖到终端上:贴入加好引号的绝对路径,与从系统拖文件进来相同。
  useEffect(() => {
    const onDrop = (event) => {
      const detail = event.detail;
      if (!detail || detail.handled || detail.kind !== 'console') return;
      const tabId = detail.target?.dataset?.tabId;
      if (!tabId || !bodyRef.current?.contains(detail.target)) return;
      detail.handled = injectTextToTab(tabId, fileTreeTerminalText(detail.items, HOST_OS));
    };
    window.addEventListener(FILE_TREE_DROP_EVENT, onDrop);
    return () => window.removeEventListener(FILE_TREE_DROP_EVENT, onDrop);
  }, [injectTextToTab]);

  // NATIVE_DROP:注册全局回调,native 拦到系统文件拖放后经 host.eval 调它回传路径。
  useEffect(() => {
    if (!NATIVE_DROP) return undefined;
    window.__aceConsoleAcceptFileDrop = (payload) => {
      const coordinateAuthorized = payload?.nativeLocation === true;
      let paths = coordinateAuthorized ? payload.paths : payload;
      if (typeof payload === 'string') {
        try { paths = JSON.parse(payload); } catch { return; }
      }
      if (!Array.isArray(paths) || paths.length === 0) return;
      const hover = dropHoverRef.current;
      // 带原生坐标的 macOS drop 已由顶层 router 命中具体 tab；legacy payload
      // 仍依赖最近 hover,保持 Windows/旧 bridge 行为。
      if (!coordinateAuthorized && (!hover.tabId || Date.now() - hover.ts > 1500)) return;
      const targetId = coordinateAuthorized ? payload.tabId : hover.tabId;
      if (!targetId) return;
      dropHoverRef.current = { tabId: null, ts: 0 };
      setDropHoverTabId(null);
      const inserted = injectTextToTab(targetId, formatDroppedPaths(paths, HOST_OS));
      if (coordinateAuthorized) {
        fileDropDiagnostic('drop-result', {
          count: paths.length, accepted: inserted, target: 'console', failed: false,
        });
      }
    };
    return () => {
      try { delete window.__aceConsoleAcceptFileDrop; }
      catch { window.__aceConsoleAcceptFileDrop = undefined; }
    };
  }, [injectTextToTab]);

  // ── 渲染 ───────────────────────────────────────────────────────────

  return (
    <div
      ref={dockRef}
      className="ace-console-dock"
      data-ace-focus-region="terminal"
      data-collapsed={!open}
      style={{ height: open ? height : 0 }}
    >
      <div
        role="separator"
        aria-orientation="horizontal"
        aria-label="调整控制台高度"
        className="ace-console-resize-handle"
        onPointerDown={startDrag}
        title="拖动调整控制台高度"
      />
      <div className="ace-console-tabbar">
        <div className="flex items-center gap-1 min-w-0 overflow-x-auto">
          {tabsState.tabs.map((tab) => (
            <div
              key={tab.id}
              className="ace-console-tab"
              data-active={tab.id === tabsState.activeId}
              data-exited={tab.status === 'exited'}
              onClick={() => setTabsState((s) => activateTab(s, tab.id))}
            >
              <VsIcon name="terminal" size={13} className="shrink-0 opacity-70" />
              {/* overflow-hidden + whitespace-nowrap 不带 truncate:超界硬截断,
                  text-overflow 保持默认 clip(不要 … 省略号占版面)。 */}
              <span className="overflow-hidden whitespace-nowrap text-[12px]">
                {tab.title}
                {tab.status === 'exited' ? ' (已退出)' : ''}
              </span>
              <button
                type="button"
                className="ace-console-tab-close"
                title="关闭终端"
                onClick={(ev) => { ev.stopPropagation(); closeTab(tab.id); }}
              >
                <VsIcon name="close" size={12} />
              </button>
            </div>
          ))}
          <div className="ace-console-newgroup" ref={shellGroupRef}>
            <button
              type="button"
              className="ace-console-iconbtn"
              title="新建终端(默认 shell)"
              disabled={creating}
              onClick={() => createTab()}
            >
              <VsIcon name="add" size={14} />
            </button>
            <button
              type="button"
              className="ace-console-iconbtn ace-console-shell-caret"
              title="选择 shell"
              aria-haspopup="menu"
              aria-expanded={shellMenuOpen}
              disabled={creating}
              onClick={toggleShellMenu}
            >
              <VsIcon name="expandDown" size={12} />
            </button>
            {open && shellMenuOpen && (
              <AnchoredMenu
                anchorRef={shellGroupRef}
                onClose={() => setShellMenuOpen(false)}
                width={184}
                className="ace-console-shell-menu"
                data-ace-focus-region="terminal"
                data-collapsed={!open}
                role="menu"
              >
                {buildShellMenuItems(shells, defaultShellId).map((item) => (
                  <button
                    key={item.id}
                    type="button"
                    role="menuitem"
                    className="ace-console-shell-item"
                    data-default={item.isDefault ? 'true' : undefined}
                    onClick={() => pickShell(item)}
                  >
                    <span className="ace-console-shell-label">{item.label}</span>
                    {item.needsPath && (
                      <span className="ace-console-shell-tag">需指定路径</span>
                    )}
                    {item.isDefault && (
                      <VsIcon name="check" size={12} className="shrink-0 opacity-70" />
                    )}
                  </button>
                ))}
                {buildShellMenuItems(shells, defaultShellId).length === 0 && (
                  <div className="ace-console-shell-empty">无可用 shell</div>
                )}
              </AnchoredMenu>
            )}
          </div>
        </div>
        <div className="flex items-center gap-1 shrink-0">
          {backend === 'pipe' && (
            <span
              className="text-[11px] text-fg-mute px-2"
              title="当前系统不支持伪终端,运行于兼容模式:交互式程序(vim/top 等)不可用"
            >
              兼容模式
            </span>
          )}
          <button
            type="button"
            className="ace-console-iconbtn"
            title={withAppShortcutHint('收起控制台', 'console')}
            onClick={() => onToggle(false)}
          >
            <VsIcon name="close" size={14} />
          </button>
        </div>
      </div>
      <div ref={bodyRef} className="ace-console-body">
        {allTabs.map((tab) => (
          <div
            key={tab.id}
            className="ace-console-term"
            data-tab-id={tab.id}
            data-drop-active={dropHoverTabId === tab.id ? 'true' : undefined}
            style={{ display: tab.id === tabsState.activeId ? 'block' : 'none' }}
            ref={(el) => mountContainer(tab.id, tab.owner, el)}
            onDragEnter={(e) => handleTermDragEnter(tab.id, e)}
            onDragOver={(e) => handleTermDragOver(tab.id, e)}
            onDragLeave={(e) => handleTermDragLeave(tab.id, e)}
            onDrop={(e) => handleTermDrop(tab.id, e)}
            onContextMenu={(e) => handleTermContextMenu(tab.id, e)}
          />
        ))}
        {tabsState.tabs.length === 0 && (
          <div className="h-full flex items-center justify-center text-fg-mute text-sm">
            {creating ? '正在启动终端…' : '没有打开的终端'}
          </div>
        )}
      </div>
      {bashPrompt && (
        <GitBashPathDialog api={api} onClose={() => setBashPrompt(null)} onSaved={onBashPathSaved} />
      )}
    </div>
  );
}
