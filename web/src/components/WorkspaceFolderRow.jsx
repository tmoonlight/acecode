import { VsIcon } from './Icon.jsx';
import { workspaceFolderName } from '../lib/workspaceProfile.js';

// 「编辑项目」与「新建项目」源文件夹列表里的一行。没有 onRemove 的行不可移除
// (编辑项目里的主文件夹)。
export function WorkspaceFolderRow({ path, onRemove }) {
  return (
    <div className="ace-edit-workspace-folder-row h-[38px] px-3 flex items-center gap-2.5 text-[13px] text-fg">
      <VsIcon name="folder" size={14} className="text-fg-mute shrink-0" />
      <span className="min-w-0 flex-1 truncate">{workspaceFolderName(path)}</span>
      {onRemove && (
        <button
          type="button"
          onClick={onRemove}
          aria-label="移除"
          className="w-6 h-6 -mr-1 rounded flex items-center justify-center text-fg-mute hover:text-fg hover:bg-surface-hi shrink-0"
        >
          <VsIcon name="close" size={12} />
        </button>
      )}
    </div>
  );
}
