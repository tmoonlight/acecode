// 侧栏「共享任务」分区里的行:别人分享给我的会话。
//
// 外观与会话行同一套类名(悬停时右侧槽位从分享者名字换成操作图标),但它不是本机会话:
// 不带 data-desktop-session-*(否则右键会出归档 / 删除菜单,多选和拖拽也会把它算进去),
// 不走会话的恢复、置顶、归档。唯一的行内操作是移除这条连接。

import { clsx } from '../lib/format.js';
import { sharedTaskTitle } from '../lib/sharedTasks.js';
import { VsIcon } from './Icon.jsx';

function SharedTaskRow({ task, active, onOpen, onRemove }) {
  const title = sharedTaskTitle(task);
  const owner = typeof task.owner === 'string' ? task.owner : '';
  return (
    <div
      data-sidebar-shared-task={task.id}
      className={clsx(
        'ace-sidebar-session-row ace-sidebar-tree-row-grid ace-sidebar-primary-text group grid grid-cols-[24px_minmax(0,1fr)_auto] items-center gap-x-[7px] ml-1.5 mr-0 my-px pl-[3px] pr-[1px] rounded-md text-[14px] transition',
        active ? 'is-tree-active bg-accent-soft/50 text-accent' : 'text-fg hover:bg-surface-hi',
      )}
      onClick={(event) => {
        if (event.defaultPrevented) return;
        if (event.target?.closest?.('[data-sidebar-row-control="true"]')) return;
        onOpen?.(task);
      }}
    >
      <span className="flex w-6 h-7 items-center justify-center shrink-0" aria-hidden="true" />
      <button
        type="button"
        onClick={(event) => { event.preventDefault(); event.stopPropagation(); onOpen?.(task); }}
        aria-current={active ? 'page' : undefined}
        title={owner ? `${owner} · ${title}` : title}
        className="ace-sidebar-session-title-button ace-sidebar-tree-content flex min-w-0 w-full items-center gap-1.5 px-0 py-[4.5px] bg-transparent text-left cursor-pointer"
      >
        <span className="min-w-0 truncate">{title}</span>
      </button>
      <span className="flex w-full min-w-0 items-center justify-end gap-2">
        {owner && (
          <span className="ace-sidebar-row-idle-slot ace-sidebar-meta-text max-w-[96px] truncate text-right text-[13px] text-fg-mute shrink-0">
            {owner}
          </span>
        )}
        <button
          type="button"
          data-sidebar-row-control="true"
          onClick={(event) => { event.preventDefault(); event.stopPropagation(); onRemove?.(task); }}
          className="ace-sidebar-row-hover-action w-[18px] h-7 rounded items-center justify-center shrink-0 text-fg-mute hover:text-fg hover:bg-surface-hi transition hidden group-hover:flex group-focus-within:flex"
          title="移除"
          aria-label="移除"
        >
          <VsIcon name="close" size={18} />
        </button>
      </span>
    </div>
  );
}

export function SidebarSharedTaskList({ tasks = [], activeTaskId = '', onOpen, onRemove }) {
  return (
    <div className="my-1" data-sidebar-shared-task-list="true">
      {tasks.map((task) => (
        <SharedTaskRow
          key={task.id}
          task={task}
          active={task.id === activeTaskId}
          onOpen={onOpen}
          onRemove={onRemove}
        />
      ))}
    </div>
  );
}
