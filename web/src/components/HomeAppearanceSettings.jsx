import { useEffect, useRef, useState } from 'react';
import { clsx } from '../lib/format.js';
import {
  HOME_APPEARANCE_IMAGE_TYPES,
  HOME_ICON_SIZE_MAX,
  HOME_ICON_SIZE_MIN,
  HOME_TITLE_MAX_LENGTH,
  homeAppearanceImageProblem,
  homeAppearanceUploadErrorText,
  normalizeHomeIconShape,
  normalizeHomeIconSize,
  normalizeHomeTitleText,
  parseHomeIconSizeInput,
} from '../lib/homeAppearance.js';
import { toast } from './Toast.jsx';

const MODE_OPTIONS = [
  { key: 'theme', label: '跟随主题' },
  { key: 'custom', label: '自定义' },
];
// 图标可以为空:多一个「无」,首页标题上方什么都不画。
const ICON_MODE_OPTIONS = [...MODE_OPTIONS, { key: 'none', label: '无' }];
// 自定义图标的裁切形状,与 lib/homeAppearance.js 的 HOME_ICON_SHAPES 一一对应。
const ICON_SHAPE_OPTIONS = [
  { key: 'fit', label: '不裁切' },
  { key: 'rect', label: '矩形' },
  { key: 'rounded', label: '圆角矩形' },
  { key: 'circle', label: '圆形' },
];
const MODE_GRID_COLUMNS = { 2: 'grid-cols-2', 3: 'grid-cols-3', 4: 'grid-cols-4' };
// 设置页缩略图跟着裁切形状变,看一眼就知道首页上会是什么样。
const ICON_THUMB_SHAPE_CLASS = {
  fit: 'object-contain rounded',
  rect: 'object-cover',
  rounded: 'object-cover rounded-[22%]',
  circle: 'object-cover rounded-full',
};

// equalWidth:按钮等宽(选项文字长短差不多时);为假时各按文字宽度排,
// 「裁切」四个选项在英文下最长的有 "Rounded rectangle",等宽会撑出卡片。
function ModeSwitch({ labelledBy, mode, disabled = false, onChange, name, options = MODE_OPTIONS, equalWidth = true }) {
  return (
    <div
      role="group"
      aria-labelledby={labelledBy}
      className={clsx(
        'gap-1 p-0.5 rounded-lg border border-border bg-surface-alt shrink-0',
        equalWidth ? clsx('grid', MODE_GRID_COLUMNS[options.length] || 'grid-cols-2') : 'flex',
      )}
    >
      {options.map((option) => {
        const active = mode === option.key;
        return (
          <button
            key={option.key}
            type="button"
            aria-pressed={active}
            disabled={disabled}
            data-home-appearance-mode={`${name}:${option.key}`}
            onClick={() => { if (!active) onChange(option.key); }}
            className={clsx(
              'h-7 min-w-16 px-3 rounded-md text-[12px] font-normal whitespace-nowrap transition disabled:opacity-60',
              active ? 'bg-accent text-white shadow-sm' : 'text-fg-2 hover:bg-surface-hi hover:text-fg',
            )}
          >
            {option.label}
          </button>
        );
      })}
    </div>
  );
}

// allowNone:多一个「无」(只有图标有)。hidden 为真时就是「无」,哪怕还存着图。
function ImageRow({ kind, label, image, url, busy, onChosen, onRemove, allowNone = false, hidden = false, onHiddenChange, thumbClassName = '', children = null }) {
  const labelId = `settings-home-${kind}-label`;
  const fileInput = useRef(null);
  const pick = () => fileInput.current?.click();
  const mode = allowNone && hidden ? 'none' : image ? 'custom' : 'theme';
  const change = (next) => {
    if (next === 'custom') { pick(); return; }
    if (allowNone) onHiddenChange?.(next === 'none');
    if (image) onRemove(kind);
  };
  return (
    <div className="flex flex-col px-3.5 py-2.5 rounded-md bg-surface border border-border mb-2 max-w-md" data-home-appearance-row={kind}>
      <input
        ref={fileInput}
        type="file"
        accept={HOME_APPEARANCE_IMAGE_TYPES.join(',')}
        className="hidden"
        data-home-appearance-file={kind}
        onChange={(event) => {
          const file = event.target.files?.[0];
          event.target.value = '';
          if (file) onChosen(kind, file);
        }}
      />
      <div className="flex items-center justify-between gap-3">
        <div id={labelId} className="text-[13px] font-normal">{label}</div>
        <ModeSwitch
          name={kind}
          labelledBy={labelId}
          mode={mode}
          disabled={busy}
          options={allowNone ? ICON_MODE_OPTIONS : MODE_OPTIONS}
          onChange={change}
        />
      </div>
      {mode === 'custom' && url && (
        <div className="flex items-center gap-3 mt-2.5">
          <img
            src={url}
            alt=""
            draggable={false}
            className={clsx(
              'h-12 border border-border bg-surface-alt',
              kind === 'icon' ? clsx('w-12', thumbClassName) : 'w-20 rounded object-cover',
            )}
          />
          <button
            type="button"
            disabled={busy}
            onClick={pick}
            className="px-1.5 py-0.5 text-[11px] hover:underline disabled:opacity-60"
          >
            更换图片
          </button>
        </div>
      )}
      {mode === 'custom' && children}
    </div>
  );
}

// 尺寸输入框:打字时只改草稿,失焦或回车才保存(每次保存都是整份外观偏好)。
// 不是数字就退回原值,超出范围夹到上下限。
function IconSizeField({ value, disabled, onCommit }) {
  const [draft, setDraft] = useState(String(value));
  const focused = useRef(false);
  useEffect(() => {
    if (!focused.current) setDraft(String(value));
  }, [value]);
  const commit = () => {
    const next = parseHomeIconSizeInput(draft);
    setDraft(String(next ?? value));
    if (next !== null && next !== value) onCommit(next);
  };
  return (
    <div className="flex items-center gap-1.5">
      <input
        type="number"
        min={HOME_ICON_SIZE_MIN}
        max={HOME_ICON_SIZE_MAX}
        step={1}
        value={draft}
        disabled={disabled}
        aria-labelledby="settings-home-icon-size-label"
        data-home-icon-size-field="true"
        onFocus={() => { focused.current = true; }}
        onBlur={() => { focused.current = false; commit(); }}
        onChange={(event) => setDraft(event.target.value)}
        onKeyDown={(event) => {
          if (event.key === 'Enter' && !event.nativeEvent.isComposing) event.currentTarget.blur();
        }}
        className="w-16 h-7 px-2 text-[12px] text-center rounded-md border border-border bg-surface-alt text-fg outline-none focus:border-accent transition disabled:opacity-60"
      />
      <span className="text-[12px] text-fg-mute">px</span>
    </div>
  );
}

function IconStyleFields({ size, shape, disabled, onChange }) {
  return (
    <div className="flex flex-col gap-2 mt-2.5" data-home-icon-style="true">
      <div className="flex items-center justify-between gap-3">
        <span id="settings-home-icon-size-label" className="text-[12px] text-fg-mute whitespace-nowrap">尺寸</span>
        <IconSizeField value={size} disabled={disabled} onCommit={(next) => onChange({ homeIconSize: next })} />
      </div>
      {/* 放不下(英文、大字号)时整组按钮换到下一行,不撑出卡片。 */}
      <div className="flex flex-wrap items-center justify-between gap-x-3 gap-y-1.5">
        <span id="settings-home-icon-shape-label" className="text-[12px] text-fg-mute whitespace-nowrap">裁切</span>
        <ModeSwitch
          name="icon-shape"
          labelledBy="settings-home-icon-shape-label"
          mode={shape}
          disabled={disabled}
          options={ICON_SHAPE_OPTIONS}
          equalWidth={false}
          onChange={(next) => onChange({ homeIconShape: next })}
        />
      </div>
    </div>
  );
}

function TitleField({ label, value, placeholder, onCommit, fieldKey }) {
  const [draft, setDraft] = useState(value);
  const focused = useRef(false);
  // 别处(另一个窗口、保存失败回滚)改了值时跟上;正在输入时不打断。
  useEffect(() => {
    if (!focused.current) setDraft(value);
  }, [value]);
  const commit = () => {
    const next = normalizeHomeTitleText(draft);
    setDraft(next);
    if (next !== value) onCommit(next);
  };
  return (
    <>
      <span className="text-[12px] text-fg-mute whitespace-nowrap">{label}</span>
      <input
        type="text"
        value={draft}
        placeholder={placeholder}
        maxLength={HOME_TITLE_MAX_LENGTH}
        aria-label={label}
        data-home-title-field={fieldKey}
        onFocus={() => { focused.current = true; }}
        onBlur={() => { focused.current = false; commit(); }}
        onChange={(event) => setDraft(event.target.value)}
        onKeyDown={(event) => {
          if (event.key === 'Enter' && !event.nativeEvent.isComposing) event.currentTarget.blur();
        }}
        className="min-w-0 h-7 px-2 text-[12px] rounded-md border border-border bg-surface-alt text-fg outline-none focus:border-accent transition"
      />
    </>
  );
}

// 设置 > 外观 > 首页:背景、图标、标题。三样默认都跟随主题;图片选了就是自定义,
// 切回「跟随主题」即删掉;图标还可以选「无」;标题两段留空 = 内置文案。
export function HomeAppearanceSettings({
  titleNoWorkspace = '',
  titleWorkspace = '',
  onTitlesChange = () => {},
  iconHidden = false,
  onIconHiddenChange = () => {},
  iconSize,
  iconShape,
  onIconStyleChange = () => {},
  images,
}) {
  const homeIconSize = normalizeHomeIconSize(iconSize);
  const homeIconShape = normalizeHomeIconShape(iconShape);
  const [busyKind, setBusyKind] = useState('');
  const [titleEditing, setTitleEditing] = useState(false);
  const titleCustom = titleEditing || !!titleNoWorkspace || !!titleWorkspace;

  const runImageAction = async (kind, action) => {
    setBusyKind(kind);
    try {
      await action();
    } catch (error) {
      toast({ kind: 'err', text: `首页图片没有保存：${homeAppearanceUploadErrorText(error)}` });
    } finally {
      setBusyKind('');
    }
  };
  const chosen = (kind, file) => {
    const problem = homeAppearanceImageProblem(file, kind);
    if (problem) {
      toast({ kind: 'err', text: problem });
      return;
    }
    void runImageAction(kind, async () => {
      await images.upload(kind, file);
      // 从「无」直接选了一张图:图传上去之后再取消隐藏,中途失败仍保持「无」。
      if (kind === 'icon' && iconHidden) onIconHiddenChange(false);
    });
  };
  const remove = (kind) => runImageAction(kind, () => images.remove(kind));

  return (
    <div data-settings-home-appearance="true">
      <ImageRow
        kind="background"
        label="背景"
        image={images?.images?.background}
        url={images?.urls?.background}
        busy={busyKind === 'background'}
        onChosen={chosen}
        onRemove={remove}
      />
      <ImageRow
        kind="icon"
        label="图标"
        image={images?.images?.icon}
        url={images?.urls?.icon}
        busy={busyKind === 'icon'}
        onChosen={chosen}
        onRemove={remove}
        allowNone
        hidden={iconHidden}
        onHiddenChange={onIconHiddenChange}
        thumbClassName={ICON_THUMB_SHAPE_CLASS[homeIconShape]}
      >
        <IconStyleFields
          size={homeIconSize}
          shape={homeIconShape}
          disabled={busyKind === 'icon'}
          onChange={onIconStyleChange}
        />
      </ImageRow>
      <div className="flex flex-col px-3.5 py-2.5 rounded-md bg-surface border border-border mb-2 max-w-md" data-home-appearance-row="title">
        <div className="flex items-center justify-between gap-3">
          <div id="settings-home-title-label" className="text-[13px] font-normal">标题</div>
          <ModeSwitch
            name="title"
            labelledBy="settings-home-title-label"
            mode={titleCustom ? 'custom' : 'theme'}
            onChange={(next) => {
              setTitleEditing(next === 'custom');
              if (next === 'theme' && (titleNoWorkspace || titleWorkspace)) {
                onTitlesChange({ homeTitleNoWorkspace: '', homeTitleWorkspace: '' });
              }
            }}
          />
        </div>
        {titleCustom && (
          <div className="grid grid-cols-[auto_minmax(0,1fr)] items-center gap-x-3 gap-y-2 mt-2.5">
            <TitleField
              fieldKey="no-workspace"
              label="无工作区"
              value={titleNoWorkspace}
              placeholder="我们该做什么？"
              onCommit={(next) => onTitlesChange({ homeTitleNoWorkspace: next })}
            />
            <TitleField
              fieldKey="workspace"
              label="有工作区"
              value={titleWorkspace}
              placeholder="我们该在 {workspace} 中做什么？"
              onCommit={(next) => onTitlesChange({ homeTitleWorkspace: next })}
            />
          </div>
        )}
      </div>
    </div>
  );
}
