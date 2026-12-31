import { normalizeTreePath } from './fileTreeChangeStatus.js';
import { fileLinkTargetFromElement, resolveFileLinkAbsolutePath } from './fileLinkContextMenu.js';
import {
  MERMAID_EXPORT_TARGET_SELECTOR,
  mermaidExportTargetFromElement,
} from './mermaidExport.js';

export const DESKTOP_CONTEXT_ACTIONS = Object.freeze({
  SAVE_FILE_AS: 'save_file_as',
  COPY_FILE_CONTENTS: 'copy_file_contents',
  OPEN_IN_EXPLORER: 'open_in_explorer',
  LOCATE_FILE: 'locate_file',
  SHOW_IN_FILE_LIST: 'show_in_file_list',
  PIN_SESSION: 'pin_session',
  UNPIN_SESSION: 'unpin_session',
  MARK_SESSION_READ: 'mark_session_read',
  MARK_SESSION_UNREAD: 'mark_session_unread',
  OPEN_SESSION: 'open_session',
  RENAME_SESSION: 'rename_session',
  COPY_SESSION_TITLE: 'copy_session_title',
  COPY_SESSION_ID: 'copy_session_id',
  EXPORT_SESSION: 'export_session',
  SESSION_CHANNELS: 'session_channels',
  SWITCH_SESSION_CHANNEL: 'switch_session_channel',
  ARCHIVE_SESSION: 'archive_session',
  DELETE_SESSION: 'delete_session',
  ACTIVATE_WORKSPACE: 'activate_workspace',
  EXPAND_WORKSPACE: 'expand_workspace',
  COLLAPSE_WORKSPACE: 'collapse_workspace',
  NEW_WORKSPACE_SESSION: 'new_workspace_session',
  IMPORT_OPENCODE_SESSIONS: 'import_opencode_sessions',
  EDIT_WORKSPACE: 'edit_workspace',
  RENAME_WORKSPACE: 'rename_workspace',
  COPY_WORKSPACE_PATH: 'copy_workspace_path',
  REMOVE_WORKSPACE: 'remove_workspace',
  PREVIEW_FILE: 'preview_file',
  REFRESH_DETAILS: 'refresh_details',
  CLOSE_PREVIEW_TAB: 'close_preview_tab',
  CLOSE_OTHER_PREVIEW_TABS: 'close_other_preview_tabs',
  CLOSE_PREVIEW_TABS_TO_RIGHT: 'close_preview_tabs_to_right',
  CLOSE_ALL_PREVIEW_TABS: 'close_all_preview_tabs',
  REOPEN_CLOSED_PREVIEW_TAB: 'reopen_closed_preview_tab',
  COPY_RELATIVE_PATH: 'copy_relative_path',
  COPY_ABSOLUTE_PATH: 'copy_absolute_path',
  COPY_FILE_NAME: 'copy_file_name',
  COPY_SUBMENU: 'copy_submenu',
  ADD_FILE_CONTEXT: 'add_file_context',
  ADD_DIRECTORY_CONTEXT: 'add_directory_context',
  ADD_SELECTION_CONTEXT: 'add_selection_context',
  ANNOTATE_SELECTION: 'annotate_selection',
  TOGGLE_PREVIEW_PRESENTATION: 'toggle_preview_presentation',
  REFRESH_FILE_TREE: 'refresh_file_tree',
  EXPAND_DIRECTORY: 'expand_directory',
  COLLAPSE_DIRECTORY: 'collapse_directory',
  COPY_PREVIEW_TEXT: 'copy_preview_text',
  COPY_PREVIEW_METADATA: 'copy_preview_metadata',
  SHOW_HTML_SOURCE: 'show_html_source',
  SHOW_HTML_PAGE: 'show_html_page',
  COPY_PREVIEW_IMAGE: 'copy_preview_image',
  EXPORT_MERMAID_PNG: 'export_mermaid_png',
  EXPORT_MERMAID_SVG: 'export_mermaid_svg',
  EXPORT_MERMAID_SOURCE: 'export_mermaid_source',
  COPY_FILE_DIFF: 'copy_file_diff',
  COPY_ALL_DIFFS: 'copy_all_diffs',
  LOCATE_IN_FILE_TREE: 'locate_in_file_tree',
  EXPAND_ALL_DIFFS: 'expand_all_diffs',
  COLLAPSE_ALL_DIFFS: 'collapse_all_diffs',
  COPY_MESSAGE_TEXT: 'copy_message_text',
  FORK_MESSAGE: 'fork_message',
  COPY_VISIBLE_TOOL_OUTPUT: 'copy_visible_tool_output',
  COPY_FULL_TOOL_OUTPUT: 'copy_full_tool_output',
  EXPAND_TOOL: 'expand_tool',
  COLLAPSE_TOOL: 'collapse_tool',
  PREVIEW_ATTACHMENT: 'preview_attachment',
  COPY_ATTACHMENT_IMAGE: 'copy_attachment_image',
  COPY_ATTACHMENT_NAME: 'copy_attachment_name',
  COPY_ATTACHMENT_URL: 'copy_attachment_url',
  REMOVE_ATTACHMENT: 'remove_attachment',
  SELECT_ALL: 'select_all',
  COPY: 'copy',
  PASTE: 'paste',
  CUT: 'cut',
  INSPECT: 'inspect',
});

export const NATIVE_ONLY_CONTEXT_ACTIONS = Object.freeze([
  DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER,
  DESKTOP_CONTEXT_ACTIONS.LOCATE_FILE,
  DESKTOP_CONTEXT_ACTIONS.EXPORT_SESSION,
  DESKTOP_CONTEXT_ACTIONS.INSPECT,
]);

const NATIVE_ONLY_CONTEXT_ACTION_SET = new Set(NATIVE_ONLY_CONTEXT_ACTIONS);

export const OPEN_IN_EXPLORER_TARGET_SELECTOR = '[data-desktop-open-in-explorer-path]';
export const SESSION_PIN_TARGET_SELECTOR = '[data-desktop-session-id]';
export const SESSION_TARGET_SELECTOR = '[data-desktop-session-id]';
export const WORKSPACE_TARGET_SELECTOR = '[data-desktop-workspace-id]';
export const FILE_TARGET_SELECTOR = '[data-desktop-file-path]';
export const TURN_FILE_TARGET_SELECTOR = '[data-desktop-turn-file-path]';
export const PREVIEW_TARGET_SELECTOR = '[data-desktop-preview-path]';
export const PREVIEW_TAB_TARGET_SELECTOR = '[data-desktop-preview-tab-key]';
export const REVIEW_TARGET_SELECTOR = '[data-desktop-review-kind]';
export const MESSAGE_TARGET_SELECTOR = '[data-desktop-message-role]';
export const TOOL_TARGET_SELECTOR = '[data-desktop-tool-id]';
export const ATTACHMENT_TARGET_SELECTOR = '[data-desktop-attachment-id]';
export const MERMAID_TARGET_SELECTOR = MERMAID_EXPORT_TARGET_SELECTOR;

export const SESSION_PIN_TOGGLE_EVENT = 'acecode:session-pin-toggle';
export const DESKTOP_CONTEXT_ACTION_EVENT = 'acecode:desktop-context-action';
export const OPEN_DESKTOP_CONTEXT_MENU_EVENT = 'acecode:open-desktop-context-menu';
export const CLOSE_DESKTOP_CONTEXT_MENU_EVENT = 'acecode:close-desktop-context-menu';
export const CONTEXT_MENU_DELEGATE_EVENT = 'acecode:context-menu-delegate';
export const CONTEXT_MENU_DELEGATE_SELECTOR = '[data-desktop-context-menu-delegate]';
export const SESSION_HEADER_CONTEXT_MENU_DELEGATE = 'session-header';
export const SPEECH_MICROPHONE_CONTEXT_MENU_DELEGATE = 'speech-microphone';

// Explicit toolbar entry point; native right-click continues through contextmenu.
export function openDesktopContextMenu(options) {
  document.dispatchEvent(new CustomEvent(OPEN_DESKTOP_CONTEXT_MENU_EVENT, { detail: options }));
}

export function closeDesktopContextMenu() {
  document.dispatchEvent(new Event(CLOSE_DESKTOP_CONTEXT_MENU_EVENT));
}

// 右键委托:区域根节点标 data-desktop-context-menu-delegate="<name>",右键时
// DesktopContextMenu 先把点位广播给认领方,认领了就不再走通用菜单。输入框内右键
// 仍是复制 / 粘贴菜单,不委托;在 data-desktop-context-menu-editable 里面的输入区(Word 预览的段落)照样委托。
export function contextMenuDelegateFromElement(target) {
  const editable = editableTargetFromElement(target);
  if (editable && !closest(editable, '[data-desktop-context-menu-editable]')) return null;
  const element = closest(target, CONTEXT_MENU_DELEGATE_SELECTOR);
  const name = getAttr(element, 'data-desktop-context-menu-delegate', 'desktopContextMenuDelegate');
  return name ? { name, element } : null;
}

export function dispatchContextMenuDelegate(delegate, { x = 0, y = 0, target = null } = {}, eventTarget = globalThis.window) {
  if (!delegate?.name || !eventTarget || typeof eventTarget.dispatchEvent !== 'function') return false;
  const detail = { name: delegate.name, element: delegate.element || null, x, y, target, handled: false };
  eventTarget.dispatchEvent(new CustomEvent(CONTEXT_MENU_DELEGATE_EVENT, { detail }));
  return !!detail.handled;
}

// 显式打开菜单的一方可以接管个别动作(例如顶栏的「重命名」就地编辑标题,
// 而不是派发给侧栏行)。只替换 onSelect,文案 / 分组 / 可用态保持不变。
export function applyContextMenuActionOverrides(items = [], overrides = null) {
  if (!overrides || typeof overrides !== 'object') return items;
  return items.map((item) => {
    const id = typeof item === 'string' ? item : item?.id;
    const onSelect = id ? overrides[id] : null;
    if (typeof onSelect !== 'function') return item;
    return typeof item === 'string' ? { id, onSelect } : { ...item, onSelect };
  });
}
export const CONTEXT_MENU_REOPEN_DELAY_MS = 10;

const EDITABLE_TEXT_INPUT_TYPES = new Set([
  '',
  'email',
  'password',
  'search',
  'tel',
  'text',
  'url',
]);

const GROUPS = Object.freeze({
  OBJECT: 'object',
  FILE: 'file',
  SELECTION: 'selection',
  REVIEW: 'review',
  CONTENT: 'content',
  GENERIC: 'generic',
  DEBUG: 'debug',
  DANGER: 'danger',
});

function getAttr(el, name, datasetName = '') {
  if (!el) return '';
  if (typeof el.getAttribute === 'function') return el.getAttribute(name) || '';
  return el.dataset?.[datasetName || name.replace(/^data-/, '').replace(/-([a-z])/g, (_, c) => c.toUpperCase())] || '';
}

function boolAttr(el, name, datasetName = '') {
  return getAttr(el, name, datasetName) === 'true';
}

function numberAttr(el, name, datasetName = '') {
  const n = Number(getAttr(el, name, datasetName));
  return Number.isFinite(n) ? n : 0;
}

function closest(target, selector) {
  if (!target || typeof target.closest !== 'function') return null;
  return target.closest(selector);
}

function editableTagName(element) {
  return String(element?.tagName || element?.nodeName || '').toLowerCase();
}

function explicitContentEditableValue(element) {
  if (!element || typeof element.getAttribute !== 'function') return null;
  const value = element.getAttribute('contenteditable');
  return value == null ? null : String(value).trim().toLowerCase();
}

export function editableTargetFromElement(target) {
  let element = target && typeof target === 'object' ? target : null;
  while (element) {
    const tagName = editableTagName(element);
    if (tagName === 'textarea') {
      return element.disabled || element.readOnly ? null : element;
    }
    if (tagName === 'input') {
      const type = String(element.type || '').toLowerCase();
      return !element.disabled && !element.readOnly && EDITABLE_TEXT_INPUT_TYPES.has(type)
        ? element
        : null;
    }

    const contentEditable = explicitContentEditableValue(element);
    if (contentEditable === '' || contentEditable === 'true' || contentEditable === 'plaintext-only') {
      return element;
    }
    element = element.parentElement || null;
  }
  return null;
}

function actionDescriptor(id, target = null, opts = {}) {
  return {
    id,
    labelKey: opts.labelKey || id,
    target,
    group: opts.group || GROUPS.OBJECT,
    enabled: opts.enabled !== false,
    danger: !!opts.danger,
    confirm: opts.confirm || '',
    separatorBefore: !!opts.separatorBefore,
    ...(opts.label ? { label: opts.label } : {}),
    ...(opts.key ? { key: opts.key } : {}),
    ...(opts.checked ? { checked: true } : {}),
    ...(Array.isArray(opts.children) ? { children: opts.children } : {}),
  };
}

function addAction(items, id, target, opts = {}) {
  items.push(actionDescriptor(id, target, opts));
}

function addPreviewNavigationItems(items, preview) {
  if (!preview) return;
  addAction(items, DESKTOP_CONTEXT_ACTIONS.SHOW_IN_FILE_LIST, preview, { group: GROUPS.CONTENT });
  const path = resolveFileLinkAbsolutePath(preview.cwd, preview.path);
  if (path) addAction(items, DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER, { path, kind: 'file' }, { group: GROUPS.CONTENT });
}

// 一项都没有的菜单不弹:自定义菜单不画,浏览器原生菜单也不放出来。
export function shouldOpenContextMenu(items = []) {
  return Array.isArray(items) && items.length > 0;
}

export function contextMenuOpenDelay({ hasVisibleMenu = false, hasPendingMenu = false } = {}) {
  return hasVisibleMenu || hasPendingMenu ? CONTEXT_MENU_REOPEN_DELAY_MS : 0;
}

export function isNativeOnlyContextMenuAction(action) {
  const id = typeof action === 'string' ? action : action?.id;
  return NATIVE_ONLY_CONTEXT_ACTION_SET.has(id);
}

export function canRunContextMenuAction(action, { allowNativeActions = true } = {}) {
  return allowNativeActions || !isNativeOnlyContextMenuAction(action);
}

// 二级菜单的子项同样过滤;子项全被滤掉时连同触发项一起去掉。
export function filterContextMenuItemsForRuntime(items = [], { allowNativeActions = true } = {}) {
  return items
    .filter((item) => canRunContextMenuAction(item, { allowNativeActions }))
    .map((item) => (Array.isArray(item?.children)
      ? { ...item, children: filterContextMenuItemsForRuntime(item.children, { allowNativeActions }) }
      : item))
    .filter((item) => !Array.isArray(item?.children) || item.children.length > 0);
}

export function withMenuSeparators(items = []) {
  let lastGroup = '';
  return items.map((item, index) => {
    const group = item?.group || '';
    const separatorBefore = !!item?.separatorBefore || (index > 0 && group && lastGroup && group !== lastGroup);
    lastGroup = group || lastGroup;
    return separatorBefore === !!item?.separatorBefore ? item : { ...item, separatorBefore };
  });
}

function finalizeContextMenuItems(items, allowNativeActions) {
  return withMenuSeparators(filterContextMenuItemsForRuntime(items, { allowNativeActions }));
}

export function buildDesktopContextMenuItems({
  editable = false,
  hasSelection = false,
  debug = false,
  allowNativeActions = true,
  openInExplorer = false,
  openInExplorerTarget = null,
  sessionPinTarget = null,
  sessionTarget = null,
  sidebarSession = false,
  sessionChannels = [],
  workspaceTarget = null,
  fileTarget = null,
  previewTarget = null,
  reviewTarget = null,
  messageTarget = null,
  toolTarget = null,
  attachmentTarget = null,
  mermaidTarget = null,
  previewTabTarget = null,
  previewPresentationTarget = null,
  fileLinkTarget = null,
  turnFileTarget = null,
} = {}) {
  const items = [];

  if (!editable && turnFileTarget) {
    const enabled = !!turnFileTarget.absolutePath;
    addAction(items, DESKTOP_CONTEXT_ACTIONS.SAVE_FILE_AS, turnFileTarget, { enabled });
    addAction(items, DESKTOP_CONTEXT_ACTIONS.COPY_ABSOLUTE_PATH, turnFileTarget, { enabled, label: '复制路径' });
    addAction(items, DESKTOP_CONTEXT_ACTIONS.COPY_FILE_CONTENTS, turnFileTarget, { enabled });
    addAction(items, DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER,
      { path: turnFileTarget.absolutePath, kind: 'file' },
      { enabled, label: '在资源管理器中打开' });
    return finalizeContextMenuItems(items, allowNativeActions);
  }

  if (!editable && mermaidTarget) {
    addAction(items, DESKTOP_CONTEXT_ACTIONS.EXPORT_MERMAID_PNG, mermaidTarget, { group: GROUPS.CONTENT });
    addAction(items, DESKTOP_CONTEXT_ACTIONS.EXPORT_MERMAID_SVG, mermaidTarget, { group: GROUPS.CONTENT });
    addAction(items, DESKTOP_CONTEXT_ACTIONS.EXPORT_MERMAID_SOURCE, mermaidTarget, { group: GROUPS.CONTENT });
    if (previewPresentationTarget) {
      addAction(items, DESKTOP_CONTEXT_ACTIONS.TOGGLE_PREVIEW_PRESENTATION, previewPresentationTarget, { group: GROUPS.SELECTION });
    }
    addPreviewNavigationItems(items, previewTarget);
    return finalizeContextMenuItems(items, allowNativeActions);
  }

  if (!editable && previewTabTarget) {
    addAction(items, DESKTOP_CONTEXT_ACTIONS.CLOSE_PREVIEW_TAB, previewTabTarget, { group: GROUPS.OBJECT });
    addAction(items, DESKTOP_CONTEXT_ACTIONS.CLOSE_OTHER_PREVIEW_TABS, previewTabTarget, { group: GROUPS.OBJECT, enabled: previewTabTarget.hasOthers });
    addAction(items, DESKTOP_CONTEXT_ACTIONS.CLOSE_PREVIEW_TABS_TO_RIGHT, previewTabTarget, { group: GROUPS.OBJECT, enabled: previewTabTarget.hasRight });
    addAction(items, DESKTOP_CONTEXT_ACTIONS.CLOSE_ALL_PREVIEW_TABS, previewTabTarget, { group: GROUPS.GENERIC });
    addAction(items, DESKTOP_CONTEXT_ACTIONS.REOPEN_CLOSED_PREVIEW_TAB, previewTabTarget, { group: GROUPS.GENERIC, enabled: previewTabTarget.canReopen });
    if (previewPresentationTarget) {
      addAction(items, DESKTOP_CONTEXT_ACTIONS.TOGGLE_PREVIEW_PRESENTATION, previewPresentationTarget, { group: GROUPS.SELECTION });
    }
    if (previewTabTarget.tabType === 'file') {
      addAction(items, DESKTOP_CONTEXT_ACTIONS.SHOW_IN_FILE_LIST, previewTabTarget, { group: GROUPS.FILE });
      addAction(items, DESKTOP_CONTEXT_ACTIONS.COPY_ABSOLUTE_PATH, previewTabTarget, { group: GROUPS.FILE, enabled: !!previewTabTarget.absolutePath });
      addAction(items, DESKTOP_CONTEXT_ACTIONS.COPY_RELATIVE_PATH, previewTabTarget, { group: GROUPS.FILE, enabled: !!previewTabTarget.relativePath });
      addAction(items, DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER, { path: previewTabTarget.absolutePath, kind: 'file' }, { group: GROUPS.CONTENT, enabled: !!previewTabTarget.absolutePath });
    }
    return finalizeContextMenuItems(items, allowNativeActions);
  }

  // 对话里的文件链接只给针对这个文件的操作(仿 Claude 桌面版):引用、
  // 复制 ▸ 绝对路径 / 文件名、在资源管理器中显示。
  if (!editable && fileLinkTarget) {
    const directory = fileLinkTarget.kind === 'directory';
    if (fileLinkTarget.canAddContext) {
      addAction(
        items,
        directory ? DESKTOP_CONTEXT_ACTIONS.ADD_DIRECTORY_CONTEXT : DESKTOP_CONTEXT_ACTIONS.ADD_FILE_CONTEXT,
        fileLinkTarget,
        { group: GROUPS.FILE },
      );
    }
    addAction(items, DESKTOP_CONTEXT_ACTIONS.COPY_SUBMENU, fileLinkTarget, {
      group: GROUPS.FILE,
      children: [
        actionDescriptor(DESKTOP_CONTEXT_ACTIONS.COPY_ABSOLUTE_PATH, fileLinkTarget, {
          label: '绝对路径',
          enabled: !!fileLinkTarget.absolutePath,
        }),
        actionDescriptor(DESKTOP_CONTEXT_ACTIONS.COPY_FILE_NAME, fileLinkTarget, {
          label: directory ? '文件夹名' : '文件名',
          enabled: !!fileLinkTarget.name,
        }),
      ],
    });
    addAction(
      items,
      DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER,
      { path: fileLinkTarget.absolutePath, kind: fileLinkTarget.kind },
      {
        group: GROUPS.CONTENT,
        enabled: !!fileLinkTarget.absolutePath,
        ...(directory ? {} : { label: '在资源管理器中显示' }),
      },
    );
    if (hasSelection) addAction(items, DESKTOP_CONTEXT_ACTIONS.COPY, null, { group: GROUPS.GENERIC });
    return finalizeContextMenuItems(items, allowNativeActions);
  }

  if (hasSelection && previewTarget &&
      (previewTarget.kind === 'text' || previewTarget.kind === 'markdown')) {
    addAction(items, DESKTOP_CONTEXT_ACTIONS.ANNOTATE_SELECTION, previewTarget, { group: GROUPS.SELECTION });
  }
  if (previewPresentationTarget) {
    addAction(items, DESKTOP_CONTEXT_ACTIONS.TOGGLE_PREVIEW_PRESENTATION, previewPresentationTarget, { group: GROUPS.SELECTION });
  }
  // HTML 文件:页面视图与源代码视图互切(源代码视图在桌面版是可编辑的文本框,也要给)。
  if (previewTarget?.htmlView) {
    addAction(
      items,
      previewTarget.htmlView === 'page'
        ? DESKTOP_CONTEXT_ACTIONS.SHOW_HTML_SOURCE
        : DESKTOP_CONTEXT_ACTIONS.SHOW_HTML_PAGE,
      previewTarget,
      { group: GROUPS.SELECTION },
    );
  }

  // File navigation remains available while editing the displayed file.
  addPreviewNavigationItems(items, previewTarget);

  if (!editable) {
    if (sessionTarget) {
      // 没有工作区的任务带的是它自己的工作目录(生成的文件都在里面)。
      const workspacePath = sessionTarget.workspacePath || '';
      addAction(items, sessionTarget.pinned ? DESKTOP_CONTEXT_ACTIONS.UNPIN_SESSION : DESKTOP_CONTEXT_ACTIONS.PIN_SESSION, sessionTarget);
      addAction(items, sessionTarget.unread ? DESKTOP_CONTEXT_ACTIONS.MARK_SESSION_READ : DESKTOP_CONTEXT_ACTIONS.MARK_SESSION_UNREAD, sessionTarget);
      addAction(items, DESKTOP_CONTEXT_ACTIONS.RENAME_SESSION, sessionTarget);
      addAction(items, DESKTOP_CONTEXT_ACTIONS.COPY_SESSION_TITLE, sessionTarget, { enabled: !!sessionTarget.title });
      addAction(items, DESKTOP_CONTEXT_ACTIONS.COPY_SESSION_ID, sessionTarget);
      addAction(items, DESKTOP_CONTEXT_ACTIONS.EXPORT_SESSION, sessionTarget);
      addAction(
        items,
        DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER,
        { path: workspacePath, kind: 'workspace' },
        { enabled: !!workspacePath },
      );
      // 点未勾选的平台切到这个会话，再点已勾选的平台解除绑定。
      if (sessionChannels.length > 0) {
        addAction(items, DESKTOP_CONTEXT_ACTIONS.SESSION_CHANNELS, sessionTarget, {
          children: sessionChannels.map((channel) => actionDescriptor(
            DESKTOP_CONTEXT_ACTIONS.SWITCH_SESSION_CHANNEL,
            { ...sessionTarget, channel: channel.platform },
            { key: channel.platform, label: channel.label, checked: channel.active },
          )),
        });
      }
      if (sessionTarget.canArchive) {
        addAction(items, DESKTOP_CONTEXT_ACTIONS.ARCHIVE_SESSION, sessionTarget, {
          group: GROUPS.DANGER,
          danger: true,
        });
      }
      if (sidebarSession && sessionTarget.canArchive) {
        const title = sessionTarget.title || '未命名会话';
        addAction(items, DESKTOP_CONTEXT_ACTIONS.DELETE_SESSION, sessionTarget, {
          group: GROUPS.DANGER,
          danger: true,
          confirm: `彻底删除会话“${title}”？此操作不可撤销。`,
        });
      }
    } else if (sessionPinTarget) {
      addAction(items, sessionPinTarget.pinned ? DESKTOP_CONTEXT_ACTIONS.UNPIN_SESSION : DESKTOP_CONTEXT_ACTIONS.PIN_SESSION, sessionPinTarget);
    }

    if (workspaceTarget) {
      addAction(items, DESKTOP_CONTEXT_ACTIONS.ACTIVATE_WORKSPACE, workspaceTarget, { enabled: !workspaceTarget.active });
      addAction(items, workspaceTarget.expanded ? DESKTOP_CONTEXT_ACTIONS.COLLAPSE_WORKSPACE : DESKTOP_CONTEXT_ACTIONS.EXPAND_WORKSPACE, workspaceTarget);
      addAction(items, DESKTOP_CONTEXT_ACTIONS.NEW_WORKSPACE_SESSION, workspaceTarget);
      if (workspaceTarget.opencodeImportCount > 0) {
        addAction(items, DESKTOP_CONTEXT_ACTIONS.IMPORT_OPENCODE_SESSIONS, workspaceTarget);
      }
      if (workspaceTarget.canEdit) {
        addAction(items, DESKTOP_CONTEXT_ACTIONS.EDIT_WORKSPACE, workspaceTarget);
      }
      addAction(items, DESKTOP_CONTEXT_ACTIONS.RENAME_WORKSPACE, workspaceTarget, { enabled: workspaceTarget.canRename !== false });
      addAction(items, DESKTOP_CONTEXT_ACTIONS.COPY_WORKSPACE_PATH, workspaceTarget, { enabled: !!workspaceTarget.path });
      if (workspaceTarget.path) {
        addAction(items, DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER, { path: workspaceTarget.path, kind: 'workspace' });
      }
      if (workspaceTarget.canRemove) {
        addAction(items, DESKTOP_CONTEXT_ACTIONS.REMOVE_WORKSPACE, workspaceTarget, {
          group: GROUPS.DANGER,
          danger: true,
          confirm: '仅从桌面项目列表移除，不会删除磁盘文件。继续？',
        });
      }
    }

    if (fileTarget) {
      if (fileTarget.kind === 'directory') {
        if (fileTarget.absolutePath) {
          addAction(items, DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER, { path: fileTarget.absolutePath, kind: 'directory' }, { group: GROUPS.FILE });
        }
        addAction(items, DESKTOP_CONTEXT_ACTIONS.COPY_RELATIVE_PATH, fileTarget, { group: GROUPS.FILE, enabled: !!fileTarget.relativePath });
        addAction(items, DESKTOP_CONTEXT_ACTIONS.COPY_ABSOLUTE_PATH, fileTarget, { group: GROUPS.FILE, enabled: !!fileTarget.absolutePath });
        if (fileTarget.canAddContext) {
          addAction(items, DESKTOP_CONTEXT_ACTIONS.ADD_DIRECTORY_CONTEXT, fileTarget, { group: GROUPS.FILE });
        }
        addAction(items, DESKTOP_CONTEXT_ACTIONS.REFRESH_FILE_TREE, fileTarget, { group: GROUPS.FILE });
        addAction(items, fileTarget.expanded ? DESKTOP_CONTEXT_ACTIONS.COLLAPSE_DIRECTORY : DESKTOP_CONTEXT_ACTIONS.EXPAND_DIRECTORY, fileTarget, { group: GROUPS.FILE });
      } else {
        addAction(items, DESKTOP_CONTEXT_ACTIONS.PREVIEW_FILE, fileTarget, { group: GROUPS.FILE });
        addAction(
          items,
          DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER,
          { path: fileTarget.absolutePath, kind: 'file' },
          { group: GROUPS.FILE, enabled: !!fileTarget.absolutePath },
        );
        addAction(items, DESKTOP_CONTEXT_ACTIONS.COPY_RELATIVE_PATH, fileTarget, { group: GROUPS.FILE, enabled: !!fileTarget.relativePath });
        addAction(items, DESKTOP_CONTEXT_ACTIONS.COPY_ABSOLUTE_PATH, fileTarget, { group: GROUPS.FILE, enabled: !!fileTarget.absolutePath });
        addAction(items, DESKTOP_CONTEXT_ACTIONS.LOCATE_FILE, fileTarget, { group: GROUPS.FILE, enabled: !!fileTarget.locatePath });
        if (fileTarget.canAddContext) {
          addAction(items, DESKTOP_CONTEXT_ACTIONS.ADD_FILE_CONTEXT, fileTarget, { group: GROUPS.FILE });
        }
      }
    }

    if (previewTarget) {
      addAction(items, DESKTOP_CONTEXT_ACTIONS.REFRESH_DETAILS, previewTarget, {
        group: GROUPS.CONTENT,
      });
      if (previewTarget.kind === 'image' && previewTarget.copyImageUrl) {
        addAction(items, DESKTOP_CONTEXT_ACTIONS.COPY_PREVIEW_IMAGE, previewTarget, {
          group: GROUPS.CONTENT,
        });
      }
      addAction(items, DESKTOP_CONTEXT_ACTIONS.COPY_PREVIEW_TEXT, previewTarget, {
        group: GROUPS.CONTENT,
        enabled: previewTarget.kind === 'text' || previewTarget.kind === 'markdown',
      });
      addAction(items, DESKTOP_CONTEXT_ACTIONS.COPY_PREVIEW_METADATA, previewTarget, { group: GROUPS.CONTENT });
    }

    if (reviewTarget) {
      if (reviewTarget.canRefresh) {
        addAction(items, DESKTOP_CONTEXT_ACTIONS.REFRESH_DETAILS, reviewTarget, { group: GROUPS.REVIEW });
      }
      if (reviewTarget.kind === 'summary') {
        addAction(items, DESKTOP_CONTEXT_ACTIONS.COPY_ALL_DIFFS, reviewTarget, { group: GROUPS.REVIEW });
        addAction(items, DESKTOP_CONTEXT_ACTIONS.EXPAND_ALL_DIFFS, reviewTarget, { group: GROUPS.REVIEW });
        addAction(items, DESKTOP_CONTEXT_ACTIONS.COLLAPSE_ALL_DIFFS, reviewTarget, { group: GROUPS.REVIEW });
      } else {
        addAction(items, DESKTOP_CONTEXT_ACTIONS.COPY_FILE_DIFF, reviewTarget, { group: GROUPS.REVIEW });
        addAction(items, DESKTOP_CONTEXT_ACTIONS.COPY_RELATIVE_PATH, reviewTarget, { group: GROUPS.REVIEW, enabled: !!reviewTarget.file });
        addAction(items, DESKTOP_CONTEXT_ACTIONS.PREVIEW_FILE, reviewTarget, { group: GROUPS.REVIEW, enabled: !!reviewTarget.file });
        addAction(
          items,
          DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER,
          { path: reviewTarget.absolutePath, kind: 'file' },
          {
            group: GROUPS.REVIEW,
            enabled: !!reviewTarget.absolutePath,
          },
        );
        addAction(items, DESKTOP_CONTEXT_ACTIONS.LOCATE_IN_FILE_TREE, reviewTarget, { group: GROUPS.REVIEW, enabled: !!reviewTarget.file });
      }
    }

    if (messageTarget) {
      addAction(items, DESKTOP_CONTEXT_ACTIONS.COPY_MESSAGE_TEXT, messageTarget, { group: GROUPS.CONTENT, enabled: !!messageTarget.text });
      addAction(items, DESKTOP_CONTEXT_ACTIONS.FORK_MESSAGE, messageTarget, { group: GROUPS.CONTENT, enabled: !!messageTarget.messageId && messageTarget.canFork });
    }

    if (toolTarget) {
      addAction(items, DESKTOP_CONTEXT_ACTIONS.COPY_VISIBLE_TOOL_OUTPUT, toolTarget, { group: GROUPS.CONTENT, enabled: !!toolTarget.visibleOutput });
      addAction(items, DESKTOP_CONTEXT_ACTIONS.COPY_FULL_TOOL_OUTPUT, toolTarget, { group: GROUPS.CONTENT, enabled: !!toolTarget.fullOutput });
      addAction(items, toolTarget.expanded ? DESKTOP_CONTEXT_ACTIONS.COLLAPSE_TOOL : DESKTOP_CONTEXT_ACTIONS.EXPAND_TOOL, toolTarget, {
        group: GROUPS.CONTENT,
        enabled: toolTarget.canToggle !== false,
      });
    }

    if (attachmentTarget) {
      if (!attachmentTarget.mutable) {
        addAction(items, DESKTOP_CONTEXT_ACTIONS.COPY_ATTACHMENT_IMAGE, attachmentTarget, {
          group: GROUPS.CONTENT,
          enabled: !!attachmentTarget.copyImageUrl,
        });
      }
      addAction(items, DESKTOP_CONTEXT_ACTIONS.PREVIEW_ATTACHMENT, attachmentTarget, {
        group: GROUPS.CONTENT,
        enabled: !!attachmentTarget.previewUrl,
      });
      addAction(items, DESKTOP_CONTEXT_ACTIONS.COPY_ATTACHMENT_NAME, attachmentTarget, { group: GROUPS.CONTENT, enabled: !!attachmentTarget.name });
      addAction(items, DESKTOP_CONTEXT_ACTIONS.COPY_ATTACHMENT_URL, attachmentTarget, {
        group: GROUPS.CONTENT,
        enabled: !!(attachmentTarget.url || attachmentTarget.path),
      });
      addAction(
        items,
        DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER,
        { path: attachmentTarget.path, kind: 'file' },
        {
          group: GROUPS.CONTENT,
          enabled: !!attachmentTarget.path,
        },
      );
      if (attachmentTarget.mutable) {
        addAction(items, DESKTOP_CONTEXT_ACTIONS.REMOVE_ATTACHMENT, attachmentTarget, {
          group: GROUPS.DANGER,
          danger: true,
          confirm: '移除这个待发送附件？',
        });
      }
    }

    const explorerTarget = openInExplorerTarget || (openInExplorer ? { path: '', kind: '' } : null);
    if (explorerTarget && !items.some((item) => item.id === DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER)) {
      addAction(items, DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER, explorerTarget);
    }
  }

  // 「全选」只在已经选中一段文本时给出;没有选区时一律不出,菜单因此可能一项不剩,
  // 由 shouldOpenContextMenu 决定不弹。
  if (hasSelection && !sessionTarget && !sessionPinTarget) {
    addAction(items, DESKTOP_CONTEXT_ACTIONS.SELECT_ALL, null, { group: GROUPS.GENERIC });
  }
  if (hasSelection) addAction(items, DESKTOP_CONTEXT_ACTIONS.COPY, null, { group: GROUPS.GENERIC });
  if (editable) {
    addAction(items, DESKTOP_CONTEXT_ACTIONS.PASTE, null, { group: GROUPS.GENERIC });
    addAction(items, DESKTOP_CONTEXT_ACTIONS.CUT, null, { group: GROUPS.GENERIC });
  }
  if (debug) addAction(items, DESKTOP_CONTEXT_ACTIONS.INSPECT, null, { group: GROUPS.DEBUG });

  return finalizeContextMenuItems(items, allowNativeActions);
}

export function openInExplorerTargetFromElement(target) {
  const el = closest(target, OPEN_IN_EXPLORER_TARGET_SELECTOR);
  if (!el) return null;
  const path = getAttr(el, 'data-desktop-open-in-explorer-path', 'desktopOpenInExplorerPath');
  if (!path) return null;
  const kind = getAttr(el, 'data-desktop-open-in-explorer-kind', 'desktopOpenInExplorerKind');
  return { path, kind };
}

export function sessionPinTargetFromElement(target) {
  const session = sessionTargetFromElement(target);
  return session ? {
    sessionId: session.sessionId,
    workspaceHash: session.workspaceHash,
    noWorkspace: session.noWorkspace,
    pinned: session.pinned,
  } : null;
}

export function sessionTargetFromElement(target) {
  const el = closest(target, SESSION_TARGET_SELECTOR);
  if (!el) return null;
  const sessionId = getAttr(el, 'data-desktop-session-id', 'desktopSessionId');
  if (!sessionId) return null;
  return {
    type: 'session',
    sessionId,
    workspaceHash: getAttr(el, 'data-desktop-session-workspace', 'desktopSessionWorkspace'),
    workspacePath: getAttr(el, 'data-desktop-session-workspace-path', 'desktopSessionWorkspacePath'),
    noWorkspace: boolAttr(el, 'data-desktop-session-no-workspace', 'desktopSessionNoWorkspace'),
    title: getAttr(el, 'data-desktop-session-title', 'desktopSessionTitle'),
    sessionPath: getAttr(el, 'data-desktop-session-path', 'desktopSessionPath'),
    pinned: boolAttr(el, 'data-desktop-session-pinned', 'desktopSessionPinned'),
    unread: boolAttr(el, 'data-desktop-session-unread', 'desktopSessionUnread'),
    canArchive: boolAttr(el, 'data-desktop-session-archive', 'desktopSessionArchive'),
  };
}

export function workspaceTargetFromElement(target) {
  const el = closest(target, WORKSPACE_TARGET_SELECTOR);
  if (!el) return null;
  const workspaceHash = getAttr(el, 'data-desktop-workspace-id', 'desktopWorkspaceId');
  if (!workspaceHash) return null;
  return {
    type: 'workspace',
    workspaceHash,
    name: getAttr(el, 'data-desktop-workspace-name', 'desktopWorkspaceName'),
    path: getAttr(el, 'data-desktop-workspace-path', 'desktopWorkspacePath')
      || getAttr(el, 'data-desktop-open-in-explorer-path', 'desktopOpenInExplorerPath'),
    active: boolAttr(el, 'data-desktop-workspace-active', 'desktopWorkspaceActive'),
    expanded: boolAttr(el, 'data-desktop-workspace-expanded', 'desktopWorkspaceExpanded'),
    canRename: getAttr(el, 'data-desktop-workspace-rename', 'desktopWorkspaceRename') !== 'false',
    canEdit: boolAttr(el, 'data-desktop-workspace-edit', 'desktopWorkspaceEdit'),
    canRemove: boolAttr(el, 'data-desktop-workspace-remove', 'desktopWorkspaceRemove'),
    opencodeImportCount: numberAttr(el, 'data-desktop-workspace-opencode-import-count', 'desktopWorkspaceOpencodeImportCount'),
  };
}

export function fileTargetFromElement(target) {
  const el = closest(target, FILE_TARGET_SELECTOR);
  if (!el) return null;
  const relativePath = getAttr(el, 'data-desktop-file-path', 'desktopFilePath');
  if (!relativePath) return null;
  return {
    type: 'file',
    relativePath,
    absolutePath: getAttr(el, 'data-desktop-file-absolute-path', 'desktopFileAbsolutePath'),
    locatePath: getAttr(el, 'data-desktop-file-locate-path', 'desktopFileLocatePath'),
    kind: getAttr(el, 'data-desktop-file-kind', 'desktopFileKind') || 'file',
    selected: boolAttr(el, 'data-desktop-file-selected', 'desktopFileSelected'),
    expanded: boolAttr(el, 'data-desktop-file-expanded', 'desktopFileExpanded'),
    canPreview: boolAttr(el, 'data-desktop-file-preview', 'desktopFilePreview'),
    canAddContext: boolAttr(el, 'data-desktop-file-add-context', 'desktopFileAddContext'),
  };
}

export function turnFileTargetFromElement(target) {
  const el = closest(target, TURN_FILE_TARGET_SELECTOR);
  if (!el) return null;
  const path = getAttr(el, 'data-desktop-turn-file-path');
  if (!path) return null;
  const cwd = getAttr(el, 'data-desktop-turn-file-cwd');
  return { type: 'turn-file', path, cwd, absolutePath: resolveFileLinkAbsolutePath(cwd, path) };
}

export function previewTargetFromElement(target) {
  const el = closest(target, PREVIEW_TARGET_SELECTOR);
  if (!el) return null;
  const path = getAttr(el, 'data-desktop-preview-path', 'desktopPreviewPath');
  if (!path) return null;
  const htmlView = getAttr(el, 'data-desktop-preview-html-view', 'desktopPreviewHtmlView');
  return {
    ...(htmlView ? { htmlView } : {}),
    type: 'preview',
    element: el,
    cwd: getAttr(el, 'data-desktop-preview-cwd', 'desktopPreviewCwd'),
    path,
    kind: getAttr(el, 'data-desktop-preview-kind', 'desktopPreviewKind') || 'text',
    size: getAttr(el, 'data-desktop-preview-size', 'desktopPreviewSize'),
    contentType: getAttr(el, 'data-desktop-preview-content-type', 'desktopPreviewContentType'),
    copyImageUrl: getAttr(el, 'data-desktop-preview-copy-image-url', 'desktopPreviewCopyImageUrl'),
  };
}

export function previewTabTargetFromElement(target) {
  const el = closest(target, PREVIEW_TAB_TARGET_SELECTOR);
  if (!el) return null;
  const key = getAttr(el, 'data-desktop-preview-tab-key', 'desktopPreviewTabKey');
  if (!key) return null;
  return {
    type: 'preview-tab',
    element: el,
    key,
    tabType: getAttr(el, 'data-desktop-preview-tab-type', 'desktopPreviewTabType') || 'file',
    relativePath: getAttr(el, 'data-desktop-preview-tab-path', 'desktopPreviewTabPath'),
    absolutePath: getAttr(el, 'data-desktop-preview-tab-absolute-path', 'desktopPreviewTabAbsolutePath'),
    hasOthers: boolAttr(el, 'data-desktop-preview-tab-has-others', 'desktopPreviewTabHasOthers'),
    hasRight: boolAttr(el, 'data-desktop-preview-tab-has-right', 'desktopPreviewTabHasRight'),
    canReopen: boolAttr(el, 'data-desktop-preview-tab-can-reopen', 'desktopPreviewTabCanReopen'),
  };
}

export function reviewTargetFromElement(target) {
  const el = closest(target, REVIEW_TARGET_SELECTOR);
  if (!el) return null;
  const kind = getAttr(el, 'data-desktop-review-kind', 'desktopReviewKind');
  if (!kind) return null;
  return {
    type: 'review',
    kind,
    file: getAttr(el, 'data-desktop-review-file', 'desktopReviewFile'),
    absolutePath: getAttr(el, 'data-desktop-review-absolute-path', 'desktopReviewAbsolutePath'),
    canRefresh: !!closest(target, '[data-desktop-review-refresh="true"]'),
  };
}

export function messageTargetFromElement(target) {
  const el = closest(target, MESSAGE_TARGET_SELECTOR);
  if (!el) return null;
  const role = getAttr(el, 'data-desktop-message-role', 'desktopMessageRole');
  if (!role) return null;
  return {
    type: 'message',
    role,
    messageId: getAttr(el, 'data-desktop-message-id', 'desktopMessageId'),
    itemId: getAttr(el, 'data-desktop-message-item-id', 'desktopMessageItemId'),
    text: getAttr(el, 'data-desktop-message-text', 'desktopMessageText'),
    canFork: boolAttr(el, 'data-desktop-message-can-fork', 'desktopMessageCanFork'),
  };
}

export function toolTargetFromElement(target) {
  const el = closest(target, TOOL_TARGET_SELECTOR);
  if (!el) return null;
  const id = getAttr(el, 'data-desktop-tool-id', 'desktopToolId');
  if (!id) return null;
  return {
    type: 'tool',
    id,
    name: getAttr(el, 'data-desktop-tool-name', 'desktopToolName'),
    visibleOutput: getAttr(el, 'data-desktop-tool-visible-output', 'desktopToolVisibleOutput'),
    fullOutput: getAttr(el, 'data-desktop-tool-full-output', 'desktopToolFullOutput'),
    expanded: boolAttr(el, 'data-desktop-tool-expanded', 'desktopToolExpanded'),
    canToggle: getAttr(el, 'data-desktop-tool-toggle', 'desktopToolToggle') !== 'false',
  };
}

export function attachmentTargetFromElement(target) {
  const el = closest(target, ATTACHMENT_TARGET_SELECTOR);
  if (!el) return null;
  const id = getAttr(el, 'data-desktop-attachment-id', 'desktopAttachmentId');
  if (!id) return null;
  return {
    type: 'attachment',
    id,
    name: getAttr(el, 'data-desktop-attachment-name', 'desktopAttachmentName'),
    url: getAttr(el, 'data-desktop-attachment-url', 'desktopAttachmentUrl'),
    path: getAttr(el, 'data-desktop-attachment-path', 'desktopAttachmentPath'),
    previewUrl: getAttr(el, 'data-desktop-attachment-preview-url', 'desktopAttachmentPreviewUrl'),
    copyImageUrl: getAttr(el, 'data-desktop-attachment-copy-image-url', 'desktopAttachmentCopyImageUrl'),
    mimeType: getAttr(el, 'data-desktop-attachment-mime-type', 'desktopAttachmentMimeType'),
    kind: getAttr(el, 'data-desktop-attachment-kind', 'desktopAttachmentKind'),
    mutable: boolAttr(el, 'data-desktop-attachment-mutable', 'desktopAttachmentMutable'),
  };
}

export function mermaidTargetFromElement(target) {
  return mermaidExportTargetFromElement(target);
}

export function contextTargetsFromElement(target) {
  const panel = closest(target, '[data-preview-presentation]');
  return {
    previewPresentationTarget: panel ? {
      type: 'preview-presentation',
      element: panel,
      active: getAttr(panel, 'data-preview-presentation') === 'active',
    } : null,
    openInExplorerTarget: openInExplorerTargetFromElement(target),
    sessionTarget: sessionTargetFromElement(target),
    workspaceTarget: workspaceTargetFromElement(target),
    fileTarget: fileTargetFromElement(target),
    turnFileTarget: turnFileTargetFromElement(target),
    previewTarget: previewTargetFromElement(target),
    previewTabTarget: previewTabTargetFromElement(target),
    reviewTarget: reviewTargetFromElement(target),
    messageTarget: messageTargetFromElement(target),
    toolTarget: toolTargetFromElement(target),
    attachmentTarget: attachmentTargetFromElement(target),
    mermaidTarget: mermaidTargetFromElement(target),
    fileLinkTarget: fileLinkTargetFromElement(target),
  };
}

export function joinWorkspacePath(cwd = '', relativePath = '') {
  const base = String(cwd || '').replace(/\\/g, '/').replace(/[\\/]+$/g, '');
  const rawRel = String(relativePath || '').replace(/\\/g, '/');
  const normalizedRel = normalizeTreePath(rawRel);
  if (/^[A-Za-z]:\//.test(normalizedRel)) return normalizedRel;
  // 本来就是完整路径(网络共享,或 macOS / Linux 上工作目录之外的文件)时不再拼接。
  if (/^\/\/[^/?]/.test(rawRel) || (rawRel.startsWith('/') && base.startsWith('/') && !base.startsWith('//'))) {
    return rawRel;
  }
  const rel = rawRel.replace(/^[\\/]+/g, '');
  if (!base) return rel;
  return rel ? `${base}/${rel}` : base;
}

export function containingWorkspacePath(cwd = '', relativePath = '') {
  const rel = String(relativePath || '').replace(/\\/g, '/');
  const idx = rel.lastIndexOf('/');
  const parent = idx >= 0 ? rel.slice(0, idx) : '';
  return joinWorkspacePath(cwd, parent);
}

export function clampContextMenuPosition({
  x,
  y,
  width,
  height,
  viewportWidth,
  viewportHeight,
  margin = 6,
}) {
  const safeWidth = Math.max(0, Number(width) || 0);
  const safeHeight = Math.max(0, Number(height) || 0);
  const safeViewportWidth = Math.max(0, Number(viewportWidth) || 0);
  const safeViewportHeight = Math.max(0, Number(viewportHeight) || 0);
  const maxLeft = Math.max(margin, safeViewportWidth - safeWidth - margin);
  const maxTop = Math.max(margin, safeViewportHeight - safeHeight - margin);
  return {
    left: Math.min(Math.max(Number(x) || margin, margin), maxLeft),
    top: Math.min(Math.max(Number(y) || margin, margin), maxTop),
  };
}
