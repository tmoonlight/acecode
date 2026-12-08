import { VsIcon } from './Icon.jsx';

// 页签栏操作区的第一个按钮:把右侧面板拉出成独立窗口,或(已经拉出时)放回主窗口。
// action:{ kind: 'popOut' | 'dock', onClick }。
export function PanelWindowButton({ action, className = '', size = 16 }) {
  const dock = action?.kind === 'dock';
  const label = dock ? '放回主窗口' : '在新窗口中打开';
  return (
    <button
      type="button"
      className={className}
      data-panel-window-action={dock ? 'dock' : 'pop-out'}
      onClick={action?.onClick}
      title={label}
      aria-label={label}
    >
      <VsIcon name={dock ? 'windowDock' : 'windowPopOut'} size={size} />
    </button>
  );
}
