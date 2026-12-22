// Word 和 Excel 预览读不出来时、文件在别处改过时、AI 正在改和刚改好时显示的内容。
import { cancelDocumentAi } from '../../lib/documents/documentAi.js';
import { formatBytes } from '../../lib/format.js';
import { isMissingFileError, missingResourceMessage } from '../../lib/previewResourceMissing.js';
import { VsIcon } from '../Icon.jsx';

function loadErrorMessage(error) {
  const { error: reason, detail, size } = error?.body && typeof error.body === 'object' ? error.body : {};
  if (reason === 'file too large') return `文件过大 (${formatBytes(Number(size || 0))}),无法在浏览器内预览`;
  if (reason === 'unreadable document') return detail === 'encrypted or legacy file' ? '这个文件设了密码，无法打开' : '这个文件已损坏，无法打开';
  if (reason) return reason;
  return error?.status ? `读取失败 (HTTP ${error.status})` : '这个文件已损坏，无法打开';
}

// onUndo:撤销 AI 刚做的修改。
export function DocumentStatus({ store, path, onUndo }) {
  if (store?.status === 'ready' && store.conflict) {
    const { place, theirs, choose } = store.conflict;
    return (
      <div className="ace-document-outdated" role="alert">
        <span>{theirs ? `${place} 在别处改成了「${theirs}」` : `${place} 在别处改过`}</span>
        <button type="button" onClick={() => choose(true)}>保留我的</button>
        <button type="button" onClick={() => choose(false)}>用新内容</button>
      </div>
    );
  }
  if (store?.status === 'ready' && store.blocked) {
    return (
      <div className="ace-document-outdated" role="status">
        <span>文件正被其他程序占用，关闭后自动保存</span>
        <button type="button" onClick={() => store.giveUp?.()}>放弃修改</button>
      </div>
    );
  }
  if (store?.status === 'ready' && store.ai) {
    return (
      <div className="ace-document-outdated" role="status">
        <i className="ace-slide-spinner" />
        <span>{store.ai.request}</span>
        <button type="button" onClick={() => cancelDocumentAi(store)}>取消</button>
      </div>
    );
  }
  if (store?.status === 'ready' && store.aiNote) {
    return (
      <div className="ace-document-outdated" role="status">
        <span title={store.aiNote}>{store.aiNote}</span>
        <button type="button" onClick={onUndo}>撤销</button>
        <button type="button" onClick={() => { store.aiNote = ''; store.emit(); }}>关闭</button>
      </div>
    );
  }
  if (store?.status === 'ready') {
    return store.outdated ? <div className="ace-document-outdated" role="status">文件在别处改过</div> : null;
  }
  if (store?.status !== 'error') return <div className="ace-empty-state ace-document-cover">加载中...</div>;
  if (isMissingFileError(store.loadError)) {
    return (
      <div className="ace-empty-state ace-document-cover ace-preview-missing" data-preview-missing="true">
        <VsIcon name="warningCircle" size={28} className="ace-preview-missing-icon" />
        <div className="ace-preview-missing-title">{missingResourceMessage(path)}</div>
        <div className="text-fg-mute text-[10px] opacity-70 break-all">{path}</div>
      </div>
    );
  }
  return (
    <div className="ace-empty-state ace-document-cover" role="alert">
      <div className="text-danger text-[12px] mb-1">{loadErrorMessage(store.loadError)}</div>
      <div className="text-fg-mute text-[10px] opacity-70 break-all">{path}</div>
    </div>
  );
}
