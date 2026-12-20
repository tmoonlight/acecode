import { useLayoutEffect, useRef, useState } from 'react';
import { clsx } from '../lib/format.js';
import { notifyNativeSurfaceOverlayChange } from '../lib/agentBrowserSurfaceCoordinator.js';
import { SIDEBAR_SORT_OPTIONS } from '../lib/sidebarSort.js';
import { submenuPosition } from '../lib/submenuPosition.js';
import { AnchoredMenu } from './AnchoredMenu.jsx';
import { VsIcon } from './Icon.jsx';

const MENU_ITEM_CLASS = 'w-full h-8 px-2 rounded-md flex items-center gap-2 text-[13px] text-fg-2 hover:bg-surface-hi hover:text-fg transition text-left';

function MenuIcon({ name }) {
  return (
    <span className="w-5 shrink-0 flex items-center justify-center">
      <VsIcon name={name} size={18} />
    </span>
  );
}

function SortOptions({ sort, onSelect }) {
  return SIDEBAR_SORT_OPTIONS.map((option) => (
    <button
      key={option.value}
      type="button"
      role="menuitemradio"
      aria-checked={option.value === sort}
      className={MENU_ITEM_CLASS}
      onClick={() => onSelect(option.value)}
    >
      <MenuIcon name={option.icon} />
      <span className="flex-1 min-w-0 truncate">{option.label}</span>
      {option.value === sort && <VsIcon name="check" size={14} className="shrink-0" />}
    </button>
  ));
}

// 侧栏分区标题右侧的配置菜单。「工作区」有排序方式(子菜单)和折叠所有工作区;
// 「任务」只有排序,不传 onCollapseAll,三种方式直接列出来,不多套一层子菜单。
// 标题栏的按钮平时只在悬停时出现;菜单打开期间靠 aria-expanded 保持可见(globals.css)。
export function SidebarSectionMenu({ sectionId, label, sort, onSortChange, onCollapseAll }) {
  const anchorRef = useRef(null);
  const triggerRef = useRef(null);
  const submenuRef = useRef(null);
  const [open, setOpen] = useState(false);
  const [submenuOpen, setSubmenuOpen] = useState(false);

  const closeMenu = () => {
    setSubmenuOpen(false);
    setOpen(false);
  };
  const selectSort = (value) => {
    closeMenu();
    onSortChange(value);
  };

  useLayoutEffect(() => {
    if (!submenuOpen) return;
    const trigger = triggerRef.current;
    const submenu = submenuRef.current;
    const menu = trigger?.closest('.ace-anchored-menu');
    if (!trigger || !submenu || !menu) return;
    const rect = submenu.getBoundingClientRect();
    const position = submenuPosition({
      menuRect: menu.getBoundingClientRect(),
      itemRect: trigger.getBoundingClientRect(),
      submenuWidth: rect.width,
      submenuHeight: rect.height,
      viewportWidth: document.documentElement.clientWidth,
      viewportHeight: window.innerHeight,
      preferredSide: 'right',
    });
    Object.assign(submenu.style, {
      left: `${position.left}px`, top: `${position.top}px`, visibility: 'visible',
    });
  });

  useLayoutEffect(() => {
    if (!submenuOpen) return undefined;
    notifyNativeSurfaceOverlayChange();
    return () => notifyNativeSurfaceOverlayChange();
  }, [submenuOpen]);

  return (
    <>
      <button
        ref={anchorRef}
        data-sidebar-section-menu={sectionId}
        type="button"
        onClick={() => {
          setSubmenuOpen(false);
          setOpen((value) => !value);
        }}
        className="ace-sidebar-heading-collapse-btn"
        title={label}
        aria-label={label}
        aria-haspopup="menu"
        aria-expanded={open}
      >
        <VsIcon name="sliders" size={18} />
      </button>
      {open && (
        <AnchoredMenu
          anchorRef={anchorRef}
          onClose={closeMenu}
          width={onCollapseAll ? 200 : 180}
          role="menu"
          aria-label={label}
          className="z-50 rounded-xl border border-border bg-surface p-1 ace-shadow-lg"
        >
          {!onCollapseAll ? <SortOptions sort={sort} onSelect={selectSort} /> : (
            <>
              <button
                ref={triggerRef}
                type="button"
                role="menuitem"
                aria-haspopup="menu"
                aria-expanded={submenuOpen}
                className={clsx(MENU_ITEM_CLASS, submenuOpen && 'bg-surface-hi text-fg')}
                onMouseEnter={() => setSubmenuOpen(true)}
                onClick={() => setSubmenuOpen(true)}
                onKeyDown={(event) => {
                  if (event.key !== 'ArrowRight') return;
                  event.preventDefault();
                  setSubmenuOpen(true);
                  requestAnimationFrame(() => {
                    submenuRef.current?.querySelector('[aria-checked="true"]')?.focus();
                  });
                }}
              >
                <MenuIcon name="SortArrows" />
                <span className="flex-1 min-w-0 truncate">排序方式</span>
                <VsIcon name="expandRight" size={14} className="shrink-0 text-fg-mute" />
              </button>
              {submenuOpen && (
                <div
                  ref={submenuRef}
                  role="menu"
                  aria-label="排序方式"
                  className="fixed z-50 w-[180px] rounded-xl border border-border bg-surface p-1 ace-shadow-lg"
                  style={{ left: 0, top: 0, visibility: 'hidden' }}
                  onKeyDown={(event) => {
                    if (event.key !== 'ArrowLeft') return;
                    event.preventDefault();
                    setSubmenuOpen(false);
                    triggerRef.current?.focus();
                  }}
                >
                  <SortOptions sort={sort} onSelect={selectSort} />
                </div>
              )}
              <div role="separator" className="h-px bg-border mx-1 my-1" />
              <button
                data-sidebar-collapse-all-workspaces="true"
                type="button"
                role="menuitem"
                className={MENU_ITEM_CLASS}
                onMouseEnter={() => setSubmenuOpen(false)}
                onClick={() => {
                  closeMenu();
                  onCollapseAll();
                }}
              >
                <MenuIcon name="collapseAll" />
                <span className="flex-1 min-w-0 truncate">折叠所有工作区</span>
              </button>
            </>
          )}
        </AnchoredMenu>
      )}
    </>
  );
}
