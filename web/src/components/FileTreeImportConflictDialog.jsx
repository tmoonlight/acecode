// 从系统往右侧文件树拖文件时,目标文件夹里已有同名项:一次问清全部冲突。
// 「保留两者」是默认操作(Enter),不会改动已有内容;「覆盖」对文件夹是合并。
import { Modal } from './Modal.jsx';
import { FileTypeIcon, VsIcon } from './Icon.jsx';

const LIST_LIMIT = 6;

export function FileTreeImportConflictDialog({ conflict, onResolve }) {
  const conflicts = Array.isArray(conflict?.conflicts) ? conflict.conflicts : [];
  if (conflicts.length === 0) return null;
  const shown = conflicts.slice(0, LIST_LIMIT);
  const rest = conflicts.length - shown.length;
  const hasFolder = conflicts.some(item => item?.kind === 'dir');
  const title = conflicts.length === 1
    ? `“${conflicts[0].name}”已存在`
    : `已有 ${conflicts.length} 个同名项目`;
  return (
    <Modal
      onClose={() => onResolve('cancel')}
      width={420}
      labelledBy="ace-file-import-conflict-title"
    >
      {() => (
        <div className="ace-modal-form">
          <div className="shrink-0 px-5 pt-4 pb-2">
            <h2 id="ace-file-import-conflict-title" className="text-[15px] font-semibold text-fg break-all">
              {title}
            </h2>
          </div>
          {conflicts.length > 1 && (
            <ul className="px-5 pb-2 flex flex-col gap-1 text-[12px] text-fg">
              {shown.map(item => (
                <li key={item.name} className="flex items-center gap-1.5 min-w-0">
                  {item.kind === 'dir'
                    ? <VsIcon name="folder" size={16} className="shrink-0" />
                    : <FileTypeIcon path={item.name} size={16} className="shrink-0" />}
                  <span className="truncate">{item.name}</span>
                </li>
              ))}
              {rest > 0 && <li className="text-fg-mute">{`另有 ${rest} 项`}</li>}
            </ul>
          )}
          {hasFolder && (
            <p className="px-5 pb-3 text-[12px] leading-5 text-fg-mute">
              覆盖文件夹会合并内容:同名文件被替换,其余保留。
            </p>
          )}
          <div className="shrink-0 px-5 py-3 border-t border-border bg-surface-alt flex items-center justify-end gap-2">
            <button type="button" onClick={() => onResolve('cancel')} className="ace-path-picker-soft-btn">
              取消
            </button>
            <button type="button" onClick={() => onResolve('replace')} className="ace-path-picker-soft-btn">
              覆盖
            </button>
            <button
              type="button"
              data-ace-dialog-primary="true"
              onClick={() => onResolve('keep_both')}
              className="h-8 min-w-[82px] px-3 rounded-lg bg-accent text-white text-[12px] font-medium hover:brightness-110 flex items-center justify-center"
            >
              保留两者
            </button>
          </div>
        </div>
      )}
    </Modal>
  );
}
