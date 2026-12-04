import { isDismissShortcut } from '../lib/shortcutBindings.js';
import { useRef, useState } from 'react';
import { createPortal } from 'react-dom';
import { VsIcon } from './Icon.jsx';
import { tr } from '../i18n/index.js';
import { SESSION_HEADER_CONTEXT_MENU_DELEGATE } from '../lib/desktopContextMenu.js';
import { useSessionTitleAnimation } from '../lib/useSessionTitleAnimation.js';
import { SessionTitleText } from './SessionTitleText.jsx';

// 顶栏「重命名」就地编辑:Enter / 失焦提交,Esc 放弃;输入法合成中的 Enter 不提交。
// 挂载时全选原标题,直接输入即替换。
function SessionTitleRenameInput({ title, onCommit, onCancel }) {
  const [draft, setDraft] = useState(title || '');
  const doneRef = useRef(false);
  const finish = (commit) => {
    if (doneRef.current) return;
    doneRef.current = true;
    if (commit) onCommit?.(draft);
    else onCancel?.();
  };
  return (
    <input
      autoFocus
      value={draft}
      aria-label="会话标题"
      data-session-title-rename-input="true"
      onFocus={(e) => e.target.select()}
      onChange={(e) => setDraft(e.target.value)}
      onBlur={() => finish(true)}
      onKeyDown={(e) => {
        if (e.nativeEvent?.isComposing || e.keyCode === 229) return;
        if (e.key === 'Enter') {
          e.preventDefault();
          finish(true);
        } else if (isDismissShortcut(e)) {
          e.preventDefault();
          e.stopPropagation();
          finish(false);
        }
      }}
      className="ace-session-title-rename-input min-w-0 w-[420px] max-w-full h-6 px-1.5 rounded border border-accent bg-surface text-[13px] font-semibold text-fg outline-none"
    />
  );
}

// ChatView owns the session state; only its presentation moves into window chrome.
// Every page renders it, so the action buttons stay put; pages without a session
// (new task, scheduled tasks, expert components) leave the title area empty.
export function SessionTitleBar({
  titleTarget,
  actionsTarget,
  title: sessionTitle,
  sessionRef,
  titleReady: sessionTitleReady = true,
  showLabel = true,
  workspaceLabel: sessionWorkspaceLabel,
  remoteControlBound: sessionRemoteControlBound,
  auxiliaryTitle = null,
  renaming = false,
  onRenameCommit,
  onRenameCancel,
  labelRef,
  children,
}) {
  // 共享会话页(别人分享给我的会话)不是本机会话:标题与旁边的标签由页面给,
  // 本机会话的标题、工作区名、远程控制标记在这一页都不适用。
  const title = auxiliaryTitle ? auxiliaryTitle.title : sessionTitle;
  const titleReady = auxiliaryTitle ? true : sessionTitleReady;
  const workspaceLabel = auxiliaryTitle ? (auxiliaryTitle.label || '') : sessionWorkspaceLabel;
  const remoteControlBound = auxiliaryTitle ? false : sessionRemoteControlBound;
  const titleAnimation = useSessionTitleAnimation(sessionRef, title, titleReady);
  const label = showLabel && (
    <div ref={labelRef} className="ace-session-title flex flex-1 items-center gap-2 min-w-0 overflow-hidden">
      <span className="ace-session-title-text flex min-w-0 items-center gap-1.5">
        {remoteControlBound && (
          <VsIcon name="computer" size={14} className="text-accent"
            alt={tr('remoteControl.connectedSession')} data-remote-control-session-icon="true" />
        )}
        {renaming ? (
          <SessionTitleRenameInput title={title} onCommit={onRenameCommit} onCancel={onRenameCancel} />
        ) : (
          <span className="text-[13px] font-semibold text-fg truncate" title={title}>
            <SessionTitleText title={title} animation={titleAnimation} />
          </span>
        )}
      </span>
      {workspaceLabel && !renaming && (
        <span className="ace-session-workspace shrink-0 truncate px-2.5 py-0.5 rounded-full text-[10px] font-medium border bg-surface-hi text-fg-mute border-transparent"
          title={workspaceLabel} data-session-workspace-label="true">
          {workspaceLabel}
        </span>
      )}
    </div>
  );
  const actions = <div className="ace-session-title-actions ml-auto flex items-center gap-1 shrink-0">{children}</div>;
  if (titleTarget && actionsTarget) {
    return <>{label && createPortal(label, titleTarget)}{createPortal(actions, actionsTarget)}</>;
  }
  return (
    <div className="ace-session-header h-9 px-3 flex items-center justify-between bg-surface shrink-0 gap-2"
      data-desktop-context-menu-delegate={SESSION_HEADER_CONTEXT_MENU_DELEGATE}>
      {label}{actions}
    </div>
  );
}
