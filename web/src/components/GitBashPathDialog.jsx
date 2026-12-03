// 「指定 Git Bash 路径」对话框:没自动找到 Git Bash 时让用户填 bash.exe 的完整路径。
// 后端校验并永久保存,同时把 Git Bash 设为默认终端。底部控制台和新标签页的终端卡片共用。

import { useState } from 'react';
import { Modal } from './Modal.jsx';
import { toast } from './Toast.jsx';

export function GitBashPathDialog({ api, onClose, onSaved }) {
  const [path, setPath] = useState('');
  const [error, setError] = useState('');

  const submit = async () => {
    const value = path.trim();
    if (!value) { setError('请输入 bash.exe 完整路径'); return; }
    try {
      const config = await api.setConsoleShellConfig({ git_bash_path: value, default_shell: 'git-bash' });
      toast({ kind: 'ok', text: '已记住 Git Bash 路径' });
      onSaved?.(config);
    } catch (err) {
      setError(err?.body?.error || err?.message || '保存失败');
    }
  };

  return (
    <Modal onClose={onClose} width={460}>
      {({ close }) => (
        <div className="p-4 flex flex-col gap-3">
          <div className="text-sm font-medium text-fg">指定 Git Bash 路径</div>
          <div className="text-[12px] text-fg-mute leading-relaxed">
            未自动找到 Git Bash。请输入 <code>bash.exe</code> 的完整路径
            (例如 <code>C:\Program Files\Git\bin\bash.exe</code>)。保存后会永久记住。
          </div>
          <input
            type="text"
            autoFocus
            className="w-full h-9 px-2.5 rounded-md bg-surface-alt border border-border text-fg text-[13px] outline-none focus:border-accent"
            placeholder="C:\Program Files\Git\bin\bash.exe"
            value={path}
            onChange={(e) => { setPath(e.target.value); setError(''); }}
          />
          {error && <div className="text-[12px] text-danger">{error}</div>}
          <div className="flex justify-end gap-2 pt-1">
            <button
              type="button"
              className="h-8 px-3 rounded-md border border-border text-fg text-[12px] hover:bg-surface-hi"
              onClick={close}
            >
              取消
            </button>
            <button
              type="button"
              data-ace-dialog-primary="true"
              className="h-8 px-3 rounded-md bg-accent text-white text-[12px] font-medium hover:opacity-90"
              onClick={submit}
            >
              保存并打开
            </button>
          </div>
        </div>
      )}
    </Modal>
  );
}
