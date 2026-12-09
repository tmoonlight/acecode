import { useEffect, useRef, useState } from 'react';
import { Modal } from './Modal.jsx';
import { VsIcon } from './Icon.jsx';
import { WorkspaceFolderRow } from './WorkspaceFolderRow.jsx';
import { WorkspaceNameField } from './WorkspaceNameField.jsx';
import { pickWorkspaceFolder } from '../lib/workspaceFolderPicker.js';
import {
  addProjectFolder,
  canCreateProject,
  createProjectDraft,
  createProjectFromDraft,
  defaultProjectLocation,
  projectCreationErrorMessage,
  removeProjectFolder,
} from '../lib/projectCreation.js';

// 「新建项目」:名称 + 图标 + 源文件夹,版式与「编辑项目」相同。源文件夹可以不选:
// 不选就在 ACECode 默认项目目录下按项目名建一个空目录;选了,第一个是项目的主文件夹,
// 其余是附加文件夹。创建的两步编排与「已是项目的文件夹不覆盖」在 lib/projectCreation.js。
export function CreateProjectModal({ api, onClose, onCreated }) {
  const [draft, setDraft] = useState(createProjectDraft);
  const [defaultParentDir, setDefaultParentDir] = useState('');
  const [adding, setAdding] = useState(false);
  const [creating, setCreating] = useState(false);
  const [error, setError] = useState('');
  // 目录已建好但资料没保存上时记下第一步的结果,再点「创建项目」只补保存。
  const pendingRef = useRef(null);
  const defaultLocation = defaultProjectLocation(defaultParentDir, draft.name);

  useEffect(() => {
    let cancelled = false;
    api.getProjectDefaults()
      .then((result) => {
        if (!cancelled) setDefaultParentDir(String(result?.parent_dir || ''));
      })
      .catch(() => {});
    return () => { cancelled = true; };
  }, [api]);

  const updateDraft = (change) => {
    setDraft(change);
    setError('');
  };

  const addFolder = async () => {
    if (adding) return;
    setAdding(true);
    try {
      const picked = await pickWorkspaceFolder({ api });
      if (picked) updateDraft((prev) => addProjectFolder(prev, picked));
    } catch (pickError) {
      setError(projectCreationErrorMessage(pickError));
    } finally {
      setAdding(false);
    }
  };

  const createProject = async (event, close) => {
    event.preventDefault();
    if (creating || !canCreateProject(draft)) return;
    setCreating(true);
    setError('');
    try {
      const workspace = await createProjectFromDraft({ api, draft, pending: pendingRef.current });
      pendingRef.current = null;
      await onCreated?.(workspace);
      close();
    } catch (requestError) {
      if (requestError?.pendingProject) pendingRef.current = requestError.pendingProject;
      setError(projectCreationErrorMessage(requestError));
    } finally {
      setCreating(false);
    }
  };

  return (
    <Modal
      onClose={onClose}
      width={440}
      dismissOnBackdrop={false}
      labelledBy="ace-create-project-title"
    >
      {({ close }) => (
        <form onSubmit={(event) => createProject(event, close)} className="ace-modal-form ace-create-project-dialog">
          <div className="px-5 pt-4 pb-4">
            <div className="flex items-center justify-between gap-3">
              <h2 id="ace-create-project-title" className="text-[16px] font-semibold text-fg">新建项目</h2>
              <button
                type="button"
                onClick={close}
                aria-label="关闭"
                className="w-7 h-7 -mr-1.5 rounded-md flex items-center justify-center text-fg-mute hover:text-fg hover:bg-surface-hi"
              >
                <VsIcon name="close" size={16} />
              </button>
            </div>

            <WorkspaceNameField
              name={draft.name}
              icon={draft.icon}
              onNameChange={(name) => updateDraft((prev) => ({ ...prev, name }))}
              onIconChange={(icon) => updateDraft((prev) => ({ ...prev, icon }))}
            />

            <div className="mt-4 text-[13px] font-medium text-fg">源文件夹</div>
            {draft.folders.length === 0 ? (
              <div className="ace-create-project-empty mt-2 rounded-md border border-border bg-surface px-3 py-5 flex flex-col items-center gap-2.5">
                {defaultLocation && (
                  <div className="max-w-full truncate text-[12px] text-fg-mute" title={defaultLocation}>
                    {`默认创建在 ${defaultLocation}`}
                  </div>
                )}
                <button
                  type="button"
                  onClick={addFolder}
                  disabled={adding}
                  className="h-7 pl-2 pr-2.5 rounded-full bg-surface-hi text-[12.5px] text-fg flex items-center gap-1.5 hover:opacity-80 disabled:opacity-60"
                >
                  <VsIcon name="folderAdd" size={14} className="shrink-0" />
                  <span>添加</span>
                </button>
              </div>
            ) : (
              <div className="ace-edit-workspace-folders mt-2 rounded-md border border-border bg-surface divide-y divide-border">
                {draft.folders.map((folder) => (
                  <WorkspaceFolderRow
                    key={folder}
                    path={folder}
                    onRemove={() => updateDraft((prev) => removeProjectFolder(prev, folder))}
                  />
                ))}
                <button
                  type="button"
                  onClick={addFolder}
                  disabled={adding}
                  className="ace-edit-workspace-folder-row w-full h-[38px] px-3 flex items-center gap-2.5 text-left text-[13px] text-fg hover:bg-surface-hi rounded-b-md disabled:opacity-60"
                >
                  <VsIcon name="folderAdd" size={14} className="text-fg-mute shrink-0" />
                  <span>添加文件夹</span>
                </button>
              </div>
            )}

            {error && (
              <div role="alert" className="mt-3 text-[12px] leading-5 text-danger break-words">
                {error}
              </div>
            )}
          </div>

          <div className="px-5 pb-4 flex items-center justify-end gap-2">
            <button
              type="button"
              onClick={close}
              disabled={creating}
              className="h-8 px-3 rounded-[5px] text-[12px] text-fg-mute hover:text-fg hover:bg-surface-hi disabled:opacity-50"
            >
              取消
            </button>
            <button
              type="submit"
              data-ace-dialog-primary="true"
              disabled={creating || !canCreateProject(draft)}
              className="h-8 min-w-[60px] px-3.5 rounded-[5px] bg-fg text-bg text-[12px] font-medium hover:opacity-90 disabled:opacity-50 flex items-center justify-center gap-1.5"
            >
              {creating && <span className="ace-spinner w-3 h-3" />}
              创建项目
            </button>
          </div>
        </form>
      )}
    </Modal>
  );
}
