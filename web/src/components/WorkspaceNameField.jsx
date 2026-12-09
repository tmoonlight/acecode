import { useRef, useState } from 'react';
import { WorkspaceIcon } from './WorkspaceIcon.jsx';
import { WorkspaceIconPicker } from './WorkspaceIconPicker.jsx';

// 「编辑项目」与「新建项目」共用的名称行:左侧图标按钮弹出选图标层,右侧是项目名称。
// 选图标层渲染在调用方的 <form> 里,收起它不影响表单草稿。
export function WorkspaceNameField({ name, icon, onNameChange, onIconChange }) {
  const iconButtonRef = useRef(null);
  const [pickerOpen, setPickerOpen] = useState(false);
  return (
    <>
      <div className="mt-3.5 h-[34px] rounded-md border border-border bg-surface flex items-stretch focus-within:border-fg-mute">
        <button
          ref={iconButtonRef}
          type="button"
          aria-label="选择图标"
          aria-haspopup="dialog"
          aria-expanded={pickerOpen}
          onClick={() => setPickerOpen((open) => !open)}
          className="w-[34px] shrink-0 flex items-center justify-center rounded-l-md border-r border-border text-fg hover:bg-surface-hi"
        >
          <WorkspaceIcon id={icon.id} color={icon.color} open={pickerOpen} size={15} />
        </button>
        <input
          value={name}
          onChange={(event) => onNameChange(event.target.value)}
          maxLength={240}
          autoComplete="off"
          spellCheck={false}
          aria-label="项目名称"
          placeholder="项目名称"
          className="min-w-0 flex-1 px-2.5 bg-transparent text-[13px] text-fg outline-none placeholder:text-fg-mute/60"
        />
      </div>
      {pickerOpen && (
        <WorkspaceIconPicker
          anchorRef={iconButtonRef}
          value={icon}
          onChange={onIconChange}
          onClose={() => setPickerOpen(false)}
        />
      )}
    </>
  );
}
