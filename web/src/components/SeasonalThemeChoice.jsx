// 节日主题自动换上之后,首页右下角的两个按钮。点哪个都算选好,之后不再出现。
export function SeasonalThemeChoice({ onRestore, onKeep }) {
  return (
    <div className="ace-seasonal-theme-choice">
      <button type="button" onClick={onRestore}>还原旧主题</button>
      <button type="button" className="is-primary" onClick={onKeep}>使用该主题</button>
    </div>
  );
}
