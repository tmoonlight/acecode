import { isDismissShortcut } from '../lib/shortcutBindings.js';
// SlashDropdown:输入框敲 / 时弹出的命令补全浮层。
//
// 以 InputBar 为锚点智能选择上/下方,8 行理想可视区,空间不足时限高滚动。
// 按「项目技能 → 命令 → 插件 → 全局技能」分组(规则在 groupSlashCommands),组标题滚动时
// 吸顶;组标题不占选中下标,键盘只在命令行之间移动。
// 键盘:↑/↓/PgUp/PgDn/Home/End/Enter/Tab/Esc;鼠标:hover 高亮 + click 等价 Enter。
// 选中后调 onSelect(item) — InputBar 决定是插入文本还是别的。

import {
  useCallback,
  useEffect,
  useId,
  useLayoutEffect,
  useMemo,
  useRef,
  useState,
} from 'react';
import {
  groupSlashCommands,
  slashCommandGroupLabel,
  slashCommandKindPresentation,
  slashCommandMatchedAlias,
  slashCommandsBelowViewport,
} from '../lib/slashCommands.js';
import {
  computeAnchoredDropdownLayout,
  DROPDOWN_GAP_PX,
} from '../lib/dropdownPlacement.js';
import { clsx } from '../lib/format.js';
import { shouldHandleComposerDropdownKey } from '../lib/composerDropdownKeyboard.js';
import { VsIcon } from './Icon.jsx';

const VISIBLE_ROWS = 8;
const ROW_HEIGHT = 36; // px
const GROUP_HEADER_HEIGHT = 28; // px
// 8 行命令 + 1 个吸顶组标题。
const MAX_LIST_HEIGHT = VISIBLE_ROWS * ROW_HEIGHT + GROUP_HEADER_HEIGHT;
const ROW_SIZES = { rowHeight: ROW_HEIGHT, headerHeight: GROUP_HEADER_HEIGHT };

function sameLayout(left, right) {
  return left.placement === right.placement
    && left.constrained === right.constrained
    && Math.abs((left.maxHeight ?? 0) - (right.maxHeight ?? 0)) < 0.5;
}

export function SlashDropdown({ items, query, onSelect, onClose }) {
  const grouped = useMemo(() => groupSlashCommands(query, items), [query, items]);
  const ranked = grouped.items;
  const groupIdPrefix = useId();
  const [selectedIndex, setSelectedIndex] = useState(0);
  const [layout, setLayout] = useState({ placement: 'above', maxHeight: null });
  const [scrollMetrics, setScrollMetrics] = useState({
    scrollTop: 0,
    clientHeight: MAX_LIST_HEIGHT,
  });
  const popupRef = useRef(null);
  const listRef = useRef(null);
  const rowRefs = useRef(new Map());
  const indicatorHeightRef = useRef(0);
  const measuredPlacementRef = useRef(null);
  const measureFrameRef = useRef(null);

  // 顶部不再单独提示「上面还有几条」:吸顶的组标题已经说明当前位置,两条叠在顶上只占行。
  const visibleBottom = scrollMetrics.clientHeight > 0
    ? scrollMetrics.scrollTop + scrollMetrics.clientHeight
    : 0;
  const belowCount = slashCommandsBelowViewport(grouped.groups, visibleBottom, ROW_SIZES);
  const showsBelowIndicator = belowCount > 0;

  const updateScrollMetrics = useCallback(() => {
    const list = listRef.current;
    if (!list) return;
    const next = {
      scrollTop: list.scrollTop,
      clientHeight: list.clientHeight,
    };
    setScrollMetrics((previous) => (
      Math.abs(previous.scrollTop - next.scrollTop) < 0.5
      && previous.clientHeight === next.clientHeight
        ? previous
        : next
    ));
  }, []);

  const measureLayout = useCallback(() => {
    const popup = popupRef.current;
    const list = listRef.current;
    const anchor = popup?.parentElement;
    if (!popup || !list || !anchor) return;

    const anchorRect = anchor.getBoundingClientRect();
    const visualViewport = window.visualViewport;
    const viewportTop = Number.isFinite(visualViewport?.offsetTop)
      ? visualViewport.offsetTop
      : 0;
    const viewportHeight = Number.isFinite(visualViewport?.height)
      ? visualViewport.height
      : window.innerHeight;
    const indicator = popup.querySelector('[data-scroll-indicator]');
    if (indicator) {
      indicatorHeightRef.current = Math.max(
        indicatorHeightRef.current,
        indicator.getBoundingClientRect().height,
      );
    }

    const borderHeight = Math.max(0, popup.offsetHeight - popup.clientHeight);
    const idealListHeight = Math.min(list.scrollHeight, MAX_LIST_HEIGHT);
    const idealIndicatorHeight = list.scrollHeight > MAX_LIST_HEIGHT
      ? indicatorHeightRef.current
      : 0;
    const preferredHeight = borderHeight + idealListHeight + idealIndicatorHeight;
    const next = computeAnchoredDropdownLayout({
      anchorTop: anchorRect.top,
      anchorBottom: anchorRect.bottom,
      viewportTop,
      viewportHeight,
      preferredHeight,
      previousPlacement: measuredPlacementRef.current,
    });

    measuredPlacementRef.current = next.placement;
    setLayout((previous) => (sameLayout(previous, next) ? previous : next));
  }, [ranked.length, grouped.groups.length]);

  const scheduleMeasureLayout = useCallback(() => {
    if (measureFrameRef.current != null) return;
    measureFrameRef.current = window.requestAnimationFrame(() => {
      measureFrameRef.current = null;
      measureLayout();
    });
  }, [measureLayout]);

  // 列表变化时把 selectedIndex 钉到 0(避免越界 / 滑出范围)。
  useEffect(() => { setSelectedIndex(0); }, [ranked.length, query]);

  // 选中行滚入可视区。
  useEffect(() => {
    const row = rowRefs.current.get(selectedIndex);
    if (row) row.scrollIntoView({ block: 'nearest' });
  }, [selectedIndex]);

  // 键盘事件挂在 window 的捕获阶段,确保不被 textarea 默认行为吃掉(尤其是 Enter)。
  // InputBar 通过 prop `onClose` 控制何时取消挂载,这里组件 unmount 自动解绑。
  const onKey = useCallback((event) => {
    if (!shouldHandleComposerDropdownKey(event)) return;
    const total = ranked.length;
    if (isDismissShortcut(event)) {
      event.preventDefault();
      event.stopImmediatePropagation();
      onClose?.();
      return;
    }
    if (event.key === 'Enter' || event.key === 'Tab') {
      if (total === 0) return;
      event.preventDefault();
      event.stopPropagation();
      onSelect?.(ranked[selectedIndex]);
      return;
    }
    if (total === 0) return;
    let next = selectedIndex;
    if (event.key === 'ArrowDown')      next = Math.min(total - 1, selectedIndex + 1);
    else if (event.key === 'ArrowUp')   next = Math.max(0, selectedIndex - 1);
    else if (event.key === 'PageDown')  next = Math.min(total - 1, selectedIndex + VISIBLE_ROWS);
    else if (event.key === 'PageUp')    next = Math.max(0, selectedIndex - VISIBLE_ROWS);
    else if (event.key === 'Home')      next = 0;
    else if (event.key === 'End')       next = total - 1;
    else return;
    event.preventDefault();
    event.stopPropagation();
    setSelectedIndex(next);
  }, [ranked, selectedIndex, onSelect, onClose]);

  useLayoutEffect(() => {
    window.addEventListener('keydown', onKey, true);
    return () => window.removeEventListener('keydown', onKey, true);
  }, [onKey]);

  useLayoutEffect(() => {
    // 工具栏等控件会保留编辑器焦点，不能只依赖 blur。让外部点击继续到达原目标。
    const onPointerDown = (event) => {
      if (!popupRef.current?.contains(event.target)) onClose();
    };
    document.addEventListener('pointerdown', onPointerDown, true);
    window.addEventListener('blur', onClose);
    return () => {
      document.removeEventListener('pointerdown', onPointerDown, true);
      window.removeEventListener('blur', onClose);
    };
  }, [onClose]);

  useLayoutEffect(() => {
    measureLayout();

    const visualViewport = window.visualViewport;
    const handleCapturedScroll = (event) => {
      if (event.target === listRef.current) return;
      scheduleMeasureLayout();
    };
    window.addEventListener('resize', scheduleMeasureLayout);
    window.addEventListener('scroll', handleCapturedScroll, true);
    visualViewport?.addEventListener?.('resize', scheduleMeasureLayout);
    visualViewport?.addEventListener?.('scroll', scheduleMeasureLayout);

    let resizeObserver = null;
    if (typeof ResizeObserver !== 'undefined') {
      resizeObserver = new ResizeObserver(scheduleMeasureLayout);
      const anchor = popupRef.current?.parentElement;
      if (anchor) resizeObserver.observe(anchor);
    }

    return () => {
      window.removeEventListener('resize', scheduleMeasureLayout);
      window.removeEventListener('scroll', handleCapturedScroll, true);
      visualViewport?.removeEventListener?.('resize', scheduleMeasureLayout);
      visualViewport?.removeEventListener?.('scroll', scheduleMeasureLayout);
      resizeObserver?.disconnect();
      if (measureFrameRef.current != null) {
        window.cancelAnimationFrame(measureFrameRef.current);
        measureFrameRef.current = null;
      }
    };
  }, [measureLayout, scheduleMeasureLayout]);

  useLayoutEffect(() => {
    updateScrollMetrics();
  }, [
    layout.maxHeight,
    layout.placement,
    ranked.length,
    grouped.groups.length,
    showsBelowIndicator,
    updateScrollMetrics,
  ]);

  if (!items || items.length === 0) {
    // 命令清单还没加载,什么都不渲染(InputBar 应该等 commands 非空再挂载本组件)
    return null;
  }

  const opensBelow = layout.placement === 'below';
  // 组标题不占下标:按显示顺序给每条命令一个全局下标,与 ranked 一一对应。
  let rowIndex = 0;

  return (
    <div
      ref={popupRef}
      role="listbox"
      data-ace-native-overlay="overlap"
      aria-label="斜杠命令"
      data-placement={layout.placement}
      data-constrained={layout.constrained ? 'true' : 'false'}
      className="absolute left-0 right-0 flex flex-col bg-surface border border-border rounded-md ace-shadow-lg overflow-hidden font-sans"
      style={{
        zIndex: 60,
        top: opensBelow ? `calc(100% + ${DROPDOWN_GAP_PX}px)` : 'auto',
        bottom: opensBelow ? 'auto' : `calc(100% + ${DROPDOWN_GAP_PX}px)`,
        maxHeight: layout.maxHeight == null ? undefined : `${layout.maxHeight}px`,
      }}
      onMouseDown={(e) => e.preventDefault()} // 阻止失焦,让 textarea 仍持焦点
    >
      <div
        ref={listRef}
        className="min-h-0 flex-1 overflow-y-auto"
        style={{ maxHeight: MAX_LIST_HEIGHT }}
        onScroll={updateScrollMetrics}
      >
        {ranked.length === 0 ? (
          <div className="px-3 py-3 text-center text-fg-mute text-[12px]">无匹配命令</div>
        ) : grouped.groups.map((group) => {
          const headerId = `${groupIdPrefix}-group-${group.key}`;
          return (
            <div key={group.key} role="group" aria-labelledby={headerId} data-command-group={group.key}>
              {/* 组标题吸顶在列表顶部;放在自己的组里,下一组的标题上来时把它推走。 */}
              <div
                id={headerId}
                role="presentation"
                data-command-group-header={group.key}
                className="sticky top-0 z-[1] flex items-center px-3 bg-surface text-fg-mute text-[11px] font-medium tracking-normal"
                style={{ height: GROUP_HEADER_HEIGHT }}
              >
                {slashCommandGroupLabel(group.key)}
              </div>
              {group.items.map((it) => {
                const idx = rowIndex;
                rowIndex += 1;
                const selected = idx === selectedIndex;
                const presentation = slashCommandKindPresentation(it);
                // 敲的是别名时显示 "原名 (别名)";选中仍插入原名。
                const matchedAlias = slashCommandMatchedAlias(it, query);
                return (
                  <div
                    key={it.kind + ':' + it.name}
                    ref={(el) => { if (el) rowRefs.current.set(idx, el); else rowRefs.current.delete(idx); }}
                    role="option"
                    aria-selected={selected}
                    aria-label={`${presentation.label} ${it.name}${matchedAlias ? ` (${matchedAlias})` : ''}${it.description ? ' ' + it.description : ''}`}
                    data-command-kind={it.kind}
                    onMouseEnter={() => setSelectedIndex(idx)}
                    onClick={() => onSelect?.(it)}
                    className={clsx(
                      'flex items-center gap-2 px-3 cursor-pointer text-[13px] tracking-normal',
                      selected ? 'bg-surface-hi text-fg' : 'text-fg hover:bg-surface-hi/60',
                    )}
                    // 选中行滚入可视区时让出吸顶组标题的高度,往上翻时不会被标题盖住。
                    style={{ height: ROW_HEIGHT, scrollMarginTop: GROUP_HEADER_HEIGHT }}
                  >
                    <span
                      className="inline-flex h-5 w-5 shrink-0 items-center justify-center rounded text-accent"
                      title={presentation.label}
                      aria-hidden="true"
                      style={{ transform: 'translateY(2px)' }}
                    >
                      <VsIcon name={presentation.icon} size={14} />
                    </span>
                    <span className="min-w-0 max-w-[220px] shrink-0 truncate text-accent font-medium text-[13px]">
                      {it.name}
                      {matchedAlias && (
                        <span data-command-alias="true" className="font-normal text-fg-mute"> ({matchedAlias})</span>
                      )}
                    </span>
                    <span className="min-w-0 flex-1 truncate text-fg-mute text-[13px]">{it.description}</span>
                  </div>
                );
              })}
            </div>
          );
        })}
      </div>
      {belowCount > 0 && (
        <div
          data-scroll-indicator="below"
          className="shrink-0 px-3 py-1 text-[11px] text-fg-mute bg-surface-alt border-t border-border"
        >
          <VsIcon name="ArrowDown" size={12} /> {belowCount} more below
        </div>
      )}
    </div>
  );
}
