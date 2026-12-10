import { readCppSource } from './cppSourcePaths.testHelper.js';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';

function source(relativePath) {
  return readFileSync(new URL(relativePath, import.meta.url), 'utf8');
}

function between(text, start, end) {
  const from = text.indexOf(start);
  const to = text.indexOf(end, from + start.length);
  assert.ok(from >= 0, `missing start marker: ${start}`);
  assert.ok(to > from, `missing end marker: ${end}`);
  return text.slice(from, to);
}

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

// 场景:点详情面板页签栏的加号。
// 期望:不弹菜单,直接开一个空白页签;页签里是「打开」区的六张卡片,顺序固定。
// 回归:加号又变回下拉菜单,或卡片在别处另开页签而不是接替这个空白页签。
run('preview plus button opens a blank tab whose cards replace that tab', () => {
  const preview = source('../components/PreviewDetailsPanel.jsx');
  const newTab = source('../components/PreviewNewTab.jsx');
  const chat = source('../components/ChatView.jsx');
  const addButton = between(preview, 'const addButton = (', '</button>');

  assert.match(addButton, /onClick=\{\(\) => onOpenNewTab\?\.\(\)\}/);
  assert.doesNotMatch(addButton, /aria-haspopup|aria-expanded/);
  assert.doesNotMatch(preview, /PreviewAddMenu|ace-preview-add-menu/);
  assert.match(chat, /const openNewPreviewTab = useStableCallback\(\(\) => \(\s*selectPreview\(\(prev\) => openNewTab\(prev, previewContext\)\)/);
  assert.match(chat, /onOpenNewTab=\{openNewPreviewTab\}/);

  const grid = between(newTab, '<div className="ace-preview-newtab-grid">', '</div>');
  assert.deepEqual(
    [...grid.matchAll(/<(Terminal|Slides)Card\b|<ToolCard icon="[^"]+" label="([^"]+)"/g)]
      .map((match) => match[2] || { Terminal: '终端', Slides: '幻灯片' }[match[1]]),
    ['文件', '幻灯片', '终端', '侧边聊天', '变更', '浏览器'],
  );
  // 浏览器卡片只在宿主有内嵌浏览器时出现;页面不带搜索栏。
  assert.match(grid, /\{browserAvailable && \(/);
  assert.doesNotMatch(newTab, /<input\b/);
  // 卡片回调都带上空白页签自己的 key,目标内容接替它的位置。
  for (const action of ['File', 'Slides', 'Terminal', 'SideChat', 'Changes', 'Browser']) {
    assert.match(preview, new RegExp(`onNewTab${action}\\(tabKey`));
  }
  assert.match(chat, /replacePreviewTab\(/);
});

// 场景:空白页签里的终端卡片。
// 期望:卡片本身用默认终端打开;右侧是并排的另一个按钮,弹出终端类型菜单
//       (不把按钮嵌在按钮里);终端页签带着 xterm,只在第一次打开终端时才加载。
run('terminal card is a split button and the terminal tab loads xterm on demand', () => {
  const preview = source('../components/PreviewDetailsPanel.jsx');
  const newTab = source('../components/PreviewNewTab.jsx');
  const chat = source('../components/ChatView.jsx');
  const terminal = source('../components/PreviewTerminal.jsx');
  const card = between(newTab, 'function TerminalCard', 'export function PreviewNewTab');

  assert.match(card, /className="ace-preview-newtab-split-main"[\s\S]*?onClick=\{\(\) => open\(\)\}/);
  assert.match(card, /className="ace-preview-newtab-split-caret"[\s\S]*?aria-haspopup="menu"/);
  assert.match(card, /<AnchoredMenu/);
  assert.match(card, /buildShellMenuItems\(shells\.shells, shells\.defaultId\)/);
  assert.match(card, /<GitBashPathDialog/);

  assert.match(preview, /const PreviewTerminal = lazy\(\(\) => import\('\.\/PreviewTerminal\.jsx'\)/);
  for (const file of [preview, newTab, chat]) {
    assert.doesNotMatch(file, /from '@xterm|from '\.\/ptyTerminal\.js'|from '\.\/PreviewTerminal\.jsx'/);
  }
  // 终端实例存在组件之外,组件卸载只摘承载元素;关页签才销毁并结束终端。
  assert.match(terminal, /registerPreviewTerminal\(ptyId, terminal\)/);
  assert.doesNotMatch(terminal, /\.dispose\(\)/);
  assert.match(chat, /disposePreviewTerminal\(tab\.ptyId\);\s*api\.deletePty\(tab\.ptyId\)/);
  // 右键沿用底部控制台的复制 / 粘贴(DesktopContextMenu 按这个类名放行)。
  assert.match(terminal, /className="ace-console-term ace-preview-terminal"/);
});

run('preview plus button follows the last tab until measured overflow pins it', () => {
  const preview = source('../components/PreviewDetailsPanel.jsx');
  const scroll = source('./previewTabScroll.js');
  const styles = source('../styles/globals.css');

  assert.match(scroll, /export function previewTabListOverflows/);
  assert.match(preview, /const \[tabsOverflow, setTabsOverflow\] = useState\(false\)/);
  assert.match(preview, /onOverflowChange\?\.\(overflow\)/);
  assert.match(preview, /!tabsOverflow && addButton/);
  assert.match(preview, /\{tabsOverflow && addButton\}/);
  assert.match(preview, /!tabsOverflow && 'is-add-inline'/);
  assert.match(
    styles,
    /\.ace-preview-details-tab-scroll-shell\.is-add-inline \.ace-preview-details-tab-list\s*\{[\s\S]*?flex: 0 1 auto;/,
  );
});

// 场景:详情面板里页签开得很多。
// 期望:页签先压窄再横向滚动。下限 72px(图标加两三个字),当前页签与有未保存修改的
//       页签一直露着关闭按钮,下限 90px;没露出来的关闭按钮不占位(收缩系数远大于标题,
//       压窄时先把宽度让给标题),标题截断处渐隐,不用省略号。
// 回归:页签最窄 104px 就开始滚动,8 个页签只看得见不到 4 个;或没被截断的标题被渐隐弄淡。
run('preview tabs compress before they scroll and hidden close buttons yield to the title', () => {
  const styles = source('../styles/globals.css');
  const tab = between(styles, '\n.ace-preview-details-tab {', '}');
  const label = between(styles, '\n.ace-preview-details-tab-label {', '}');
  const close = between(styles, '\n.ace-preview-details-tab-close {', '}');

  assert.match(tab, /flex: 0 1 180px;\s*min-width: 72px;\s*max-width: 240px;/);
  assert.match(
    styles,
    /\.ace-preview-details-tab\.is-active,\s*\.ace-preview-details-tab\[data-preview-tab-dirty="true"\]\s*\{\s*min-width: 90px;/,
  );
  // 渐隐区就是标题右边多出的内边距,两个数必须相等。
  assert.match(label, /padding-right: 10px;/);
  assert.match(label, /text-overflow: clip;/);
  assert.match(label, /mask-image: linear-gradient\(to right, #000 calc\(100% - 10px\), transparent\);/);
  assert.match(close, /flex: 0 1000 24px;\s*min-width: 0;/);
  assert.match(
    styles,
    /\.ace-preview-details-tab\.is-active \.ace-preview-details-tab-close,\s*\.ace-preview-details-tab:hover \.ace-preview-details-tab-close,\s*\.ace-preview-details-tab:focus-visible \.ace-preview-details-tab-close\s*\{\s*flex-shrink: 0;\s*opacity: 1;\s*pointer-events: auto;/,
  );
  assert.match(styles, /\.ace-preview-details-tab-close\.is-dirty\s*\{\s*flex-shrink: 0;/);
});

// 场景:右侧面板收着,用户点顶栏的右侧面板按钮或按快捷键把它打开。
// 期望:「打开」交给 ChatView 登记的回调。当前视图一个页签都没有时开一个「新标签页」;
//       有页签时只展开,页签里列表的收起偏好不动,被隐藏的详情恢复出来。
//       触屏窄窗口的弹出层、没有 ChatView 的页面照旧开合。ChatView 内部拿 onToggleSidePanel
//       当「展开」用的调用点不走这条规则。
// 回归:面板收着时点对话里的文件链接,除了文件页签还多出一个空白页签;或每次重新打开都把
//       列表强制带出来;或详情被隐藏、列表又收着时按钮点了什么都不出现。
run('top bar right-panel toggle opens details without forcing the list out', () => {
  const app = source('../App.jsx');
  const chat = source('../components/ChatView.jsx');
  const tabs = source('./previewTabs.js');
  const prefs = source('./uiPrefs.js');
  const toggle = between(app, 'const toggleRightPanelFromChrome = useStableCallback', '\n  });');
  const opener = between(chat, 'const openRightPanelFromChrome = useStableCallback', '\n  });');

  assert.match(tabs, /export function openNewTabWhenEmpty\(state, context = \{\}\)/);
  assert.match(prefs, /export function expandRightPanel\(uiPrefs\)/);
  // 停靠模式下回调接手之前先收掉别的弹出层(悬浮的摘要面板),与原来的开合一致。
  assert.match(toggle, /if \(!popupMode\) responsiveSidebars\.closePopup\(\);/);
  assert.match(toggle, /if \(rightPanelOpenerRef\.current\?\.\(\{ popup: popupMode \}\)\) return undefined;/);
  assert.match(toggle, /return toggleSidePanel\(\);/);
  assert.match(app, /const expandRightPanelKeepingList = useStableCallback\(\(\) => setUiPrefs\(expandRightPanel\)\)/);
  assert.match(app, /onToggleRightPanel=\{toggleRightPanelFromChrome\}/);
  assert.match(app, /toggleRightPanel: \(\) => \{ void toggleRightPanelFromChrome\(\); \}/);
  assert.match(app, /onToggleSidePanel=\{toggleSidePanel\}/);
  assert.match(app, /onRegisterRightPanelOpener=\{registerRightPanelOpener\}/);
  assert.match(app, /onExpandRightPanel=\{expandRightPanelKeepingList\}/);

  // 没有页签:开空白页签,只露出详情。
  assert.match(opener, /if \(openNewTabWhenEmpty\(state, context\) !== state\) \{[\s\S]*?onRevealPreviewPanel\?\.\(\);[\s\S]*?setPreviewPanelHidden\(false\);\s*return true;\s*\}/);
  // 有页签:被隐藏的详情先恢复(右侧只有详情这一块,弹出层打开后也得有东西可显示);
  // 弹出层由 App 开合,停靠时只展开。
  assert.match(opener, /setPreviewPanelHidden\(false\);\s*if \(popup \|\| !onExpandRightPanel\) return false;\s*onExpandRightPanel\(\);\s*return true;/);
  assert.doesNotMatch(opener, /onToggleSidePanel|onRevealSidePanelList/);
  // 宫格视图里的 ChatView 没有右侧面板,不登记。
  assert.match(chat, /showSidePanel \? onRegisterRightPanelOpener\?\.\(openRightPanelFromChrome\) : undefined/);
});

// 场景:文件树 / 变更列表并入页签。
// 期望:右侧没有独立的列表栏;列表由 PreviewDetailsPanel 摆在页签内容右边,显示哪一种跟着
//       当前页签的类型;「文件」卡片打开的是带文件树的「文件」页签(接替空白页签);
//       文件页签每个视图只有一个,在树里点别的文件是原地换预览。
// 回归:列表又成了页签栏旁边的独立一栏;或每点一个文件多开一个页签。
run('lists live inside their tabs: file tree in the file tab, change list in the changes tab', () => {
  const preview = source('../components/PreviewDetailsPanel.jsx');
  const chat = source('../components/ChatView.jsx');
  const side = source('../components/SidePanel.jsx');
  const tabs = source('./previewTabs.js');
  assert.doesNotMatch(chat, /ace-side-panel-shell/);
  assert.doesNotMatch(side, /role="tab"/);
  assert.match(preview, /export function previewTabListMode\(tab\)/);
  assert.match(preview, /className="ace-preview-details-list"/);
  assert.match(chat, /listPane=\{previewListPane\}/);
  assert.match(chat, /mode=\{previewListMode\}/);
  assert.match(chat, /onNewTabFile=\{sidePanelFilesEnabled \? openNewTabFiles : null\}/);
  assert.match(chat, /const opened = openFilesTab\(prev, \{ \.\.\.previewContext, cwd: sidePanelCwd \}\);\s*return replacePreviewTab\(opened, \{/);
  assert.match(tabs, /fileTabsByView: \{ \.\.\.\(source\.fileTabsByView \|\| \{\}\), \[view\]: \[tab\] \}/);
});

run('preview file action uses the native single-file picker when present and the web picker otherwise', () => {
  const picker = source('./desktopPreviewFilePicker.js');
  const chat = source('../components/ChatView.jsx');
  const desktop = readCppSource('desktop/main.cpp');
  const nativePicker = readCppSource('desktop/context_picker.cpp');
  const singleFilePicker = between(
    nativePicker,
    'SingleFilePickOutcome pick_single_file(',
    '} // namespace acecode::desktop',
  );

  assert.match(picker, /aceDesktop_pickPreviewFile\(\{ cwd:/);
  // add-web-path-picker:没有 bridge 时退到 web 路径选择器的文件模式,按钮不再随 bridge 隐藏。
  assert.match(picker, /export async function pickPreviewFile\(/);
  assert.match(picker, /webPicker\(\{ mode: 'file', initialPath: String\(cwd \|\| ''\), purpose: 'preview'/);
  assert.match(chat, /const openPreviewFilePicker = useStableCallback\(async/);
  assert.match(chat, /pickPreviewFile\(sidePanelCwd, \{ api \}\)/);
  assert.match(chat, /openFilePreview\(picked\.path\)/);
  // 文件选择器从「文件」页签里文件树的头部调出(「文件」卡片打开的是文件树本身)。
  assert.match(chat, /onOpenFilePicker=\{sidePanelCwd \? openPreviewFilePicker : null\}/);
  assert.doesNotMatch(chat, /hasNativePreviewFilePicker\(\)/);
  assert.match(desktop, /host\.bind\("aceDesktop_pickPreviewFile"/);
  assert.match(desktop, /acecode::desktop::pick_single_file/);
  assert.match(singleFilePicker, /set_initial_folder\(dialog, default_folder, true\)/);
  assert.match(nativePicker, /dialog->SetFolder\(item\)/);
  assert.match(nativePicker, /std::replace\(wide_path\.begin\(\), wide_path\.end\(\), L'\/', L'\\\\'\)/);
  assert.match(singleFilePicker, /FOS_FILEMUSTEXIST/);
  assert.doesNotMatch(singleFilePicker, /FOS_ALLOWMULTISELECT/);
});

run('details close button hides the panel without closing tabs or Browser pages', () => {
  const preview = source('../components/PreviewDetailsPanel.jsx');
  const chat = source('../components/ChatView.jsx');
  const closeTitleIndex = preview.indexOf('title="隐藏详情面板"');
  const closeButtonStart = preview.lastIndexOf('<button', closeTitleIndex);
  const closeButtonEnd = preview.indexOf('</button>', closeTitleIndex);
  const closeAction = preview.slice(closeButtonStart, closeButtonEnd);
  const hideCallback = between(chat, 'const hidePreviewPanel = useStableCallback', 'const reorderPreview');

  assert.match(closeAction, /onClick=\{onHide\}/);
  assert.doesNotMatch(closeAction, /onCloseAll/);
  assert.match(chat, /previewTabsOpen && !sidePanelCollapsed && !previewPanelHidden/);
  assert.match(hideCallback, /setPreviewPanelHidden\(true\)/);
  assert.doesNotMatch(hideCallback, /closePreviewTab|closeVisiblePreviewTabs|closeAgentBrowserPage/);
  assert.match(chat, /const openFilePreview[\s\S]*setPreviewPanelHidden\(false\)/);
  assert.match(chat, /const showBrowserPage[\s\S]*setPreviewPanelHidden\(false\)/);
});

// 场景:用户关页签(点叉、中键、关闭其它 / 右侧、全部关闭),之后按 Ctrl+Shift+T。
// 期望:只在 performPreviewClose 这一处记进「最近关闭」,浏览器网址在关页面之前取;侧边聊天弹出、
// 空白页签被卡片接替这些内部关闭走 previewTabs.js 的纯函数,不记;快捷键、页签右键、新标签页
// 「最近关闭」用同一个重新打开入口。
// 回归:记录点挪进 closePreviewTab(内部关闭也进队列),或页面先关掉导致浏览器页签记不到网址。
run('user tab closes feed the recently-closed queue that Ctrl+Shift+T reopens', () => {
  const chat = source('../components/ChatView.jsx');
  const closeFn = between(chat, 'const performPreviewClose = useStableCallback', 'const requestPreviewClose');
  assert.match(closeFn, /rememberClosedPreviewTabs\(closed, \{/);
  assert.ok(closeFn.indexOf('agentBrowserPageStoreSnapshot') < closeFn.indexOf('closeAgentBrowserPage'),
    'browser URLs are read before the pages close');
  assert.equal(chat.match(/rememberClosedPreviewTabs\(/g).length, 1);
  assert.doesNotMatch(source('./previewTabs.js'), /closedPreviewTabs\.js|rememberClosedPreviewTabs/);
  assert.match(chat, /reopenPreviewTab: \(\) => \{/);
  assert.match(chat, /onReopenClosedTab=\{reopenClosedPreview\}/);
  assert.match(source('../components/PreviewDetailsPanel.jsx'), /REOPEN_CLOSED_PREVIEW_TAB[\s\S]{0,80}onReopenClosedTab\?\.\(\)/);
});

run('middle-click on a preview tab closes it via auxclick and suppresses autoscroll on mousedown', () => {
  const preview = source('../components/PreviewDetailsPanel.jsx');

  // The tab button routes middle-click close through onAuxClick -> onCloseTab,
  // reusing the same close path as the close button and the context menu
  // (which inherits the unsaved-draft confirmation in ChatView).
  assert.match(
    preview,
    /onAuxClick=\{\(event\) => \{[\s\S]*?event\.button === 1[\s\S]*?event\.preventDefault\(\)[\s\S]*?onCloseTab\?\.\(tab\.key\)/,
  );

  // mousedown for the middle button only suppresses the browser autoscroll
  // cursor; it must NOT close the tab (closing happens on auxclick).
  const mousedownBody = between(
    preview,
    'const handleTabMouseDown = useCallback',
    'if (event.button !== 0) return;',
  );
  assert.match(mousedownBody, /event\.button === 1[\s\S]*event\.preventDefault\(\)[\s\S]*return;/);
  assert.doesNotMatch(mousedownBody, /onCloseTab/);
});

run('dirty file tabs show a solid dot and every destructive tab action is guarded', () => {
  const preview = source('../components/PreviewDetailsPanel.jsx');
  const chat = source('../components/ChatView.jsx');
  const styles = source('../styles/globals.css');

  assert.match(preview, /const dirty = previewTabHasUnsavedDraft\(tab\)/);
  assert.match(preview, /ace-preview-details-tab-dirty-dot/);
  assert.match(styles, /\.ace-preview-details-tab-dirty-dot\s*\{[\s\S]*width: 9px;[\s\S]*border-radius: 999px/);
  assert.match(chat, /requestPreviewApproval\([\s\S]*'close'/);
  for (const kind of ['one', 'all', 'others', 'right']) {
    assert.match(chat, new RegExp(`requestPreviewClose\\('${kind}'`));
  }
  assert.match(chat, /'保存中\.\.\.' : '保存'/);
  assert.match(chat, />\s*不保存\s*</);
  assert.match(chat, />\s*取消\s*</);
  assert.match(chat, /saveEditableFileDraftBatch\(api/);
  assert.match(chat, /if \(!result.ok\)[\s\S]*throw new Error/);
});

run('editable file details open directly with highlighted source or semantic Markdown', () => {
  const filePreview = source('../components/FilePreviewContent.jsx');
  const markdownEditor = source('../components/MarkdownWysiwygEditor.jsx');
  const draft = source('./editableFileDraft.js');

  assert.match(filePreview, /\(nextKind === 'text' \|\| nextKind === 'markdown'\) && isDesktopShell\(\)/);
  assert.match(filePreview, /api\.readEditableFile\(cwd, path\)/);
  assert.match(draft, /api\.saveEditableFile\(cwd, path, text, readId\)/);
  assert.match(filePreview, /<MarkdownWysiwygEditor/);
  assert.match(filePreview, /function HighlightedTextEditor/);
  assert.match(filePreview, /hljs\.highlight\(normalizedSourceText/);
  assert.match(filePreview, /className="h-full overflow-auto text-\[11px\] ace-preview"/);
  assert.match(filePreview, /<textarea[\s\S]*'ace-file-text-editor'/);
  assert.match(filePreview, /data-ace-editable-preview-text="true"/);
  assert.match(filePreview, /onCompositionStart=\{\(\) => setComposing\(true\)\}/);
  assert.doesNotMatch(filePreview, /aria-label="编辑文件"|beginEditing|ace-file-editor-button/);
  // 编辑接口拒绝(工作区外、编码、过大)后退回只读:必须在操作栏标出「只读」并带上原因,
  // 否则用户点进正文没有光标、也不知道为什么(曾被当成「编辑模式进不去」报上来)。
  assert.match(filePreview, /!activeEdit\?\.editing && activeEdit\?\.readOnlyReason/);
  assert.match(filePreview, /className="ace-file-readonly-badge"[^>]*title=\{readOnlyReason\}>只读</);
  assert.match(markdownEditor, /markdownToSlate\(normalizedValue\)/);
  assert.match(markdownEditor, /slateToMarkdown\(legalDocument\(document\)\)/);
  assert.match(markdownEditor, /compositionRef\.current\.active/);
  assert.match(markdownEditor, /isShortcut\(event, 'save'\)/);
});

run('editing reuses the original preview chrome without save status or Markdown toolbar', () => {
  const filePreview = source('../components/FilePreviewContent.jsx');
  const markdownEditor = source('../components/MarkdownWysiwygEditor.jsx');
  const chat = source('../components/ChatView.jsx');

  assert.doesNotMatch(filePreview, /ace-file-editor-shell|ace-file-editor-statusbar/);
  assert.doesNotMatch(filePreview, /所有更改已保存|文件已保存/);
  assert.doesNotMatch(chat, /kind: 'ok', text: [^\n]*(?:文件已保存|已保存 \$\{saveResult\.savedCount\} 个文件)/);
  assert.doesNotMatch(markdownEditor, /MarkdownToolbar|ace-markdown-toolbar/);
  assert.match(filePreview, /renderMenu\(actions, codeThemeButton\)[\s\S]*<MarkdownWysiwygEditor/);
  assert.match(markdownEditor, /className="h-full overflow-auto ace-md ace-side-markdown-preview"/);
});

run('read-only and editable Markdown surfaces fill the available preview width', () => {
  const filePreview = source('../components/FilePreviewContent.jsx');
  const markdownEditor = source('../components/MarkdownWysiwygEditor.jsx');
  const styles = source('../styles/globals.css');

  assert.match(filePreview, /className="h-full overflow-auto ace-md ace-side-markdown-preview"/);
  assert.match(markdownEditor, /className="h-full overflow-auto ace-md ace-side-markdown-preview"/);
  assert.match(styles, /\.ace-side-preview-code\s*\{[^}]*display:\s*flex;/s);
  assert.match(
    styles,
    /\.ace-side-markdown-preview\s*\{[^}]*flex:\s*1 1 auto;[^}]*width:\s*100%;[^}]*box-sizing:\s*border-box;/s,
  );
});

run('editable previews retain selection, inactive marks and annotation decorations', () => {
  const filePreview = source('../components/FilePreviewContent.jsx');
  const markdownEditor = source('../components/MarkdownWysiwygEditor.jsx');
  const overlay = source('../components/SelectionAnnotationOverlay.jsx');
  const chat = source('../components/ChatView.jsx');
  const context = source('./selectionChatContext.js');
  const decorations = source('./selectionSourceDecorations.js');

  assert.match(filePreview, /inactiveRange=\{inactiveSourceSelection\}/);
  assert.match(filePreview, /managedDecorations/);
  assert.match(markdownEditor, /ace-inactive-selection-mark/);
  assert.match(markdownEditor, /ace-selection-reference-mark/);
  assert.match(overlay, /managedDecorations/);
  assert.match(chat, /selectionContextFromWindowSelection\(\{ target: selectionTarget \}\)/);
  assert.match(chat, /document\.addEventListener\('select'/);
  assert.match(context, /managedSlateTextOffsetWithinElement/);
  assert.match(context, /\[data-slate-string="true"\]/);
  assert.match(decorations, /\[data-slate-string="true"\]/);
  assert.match(decorations, /\.ace-markdown-code-highlight/);
});

run('side chat entries share an isolated floating conversation controller', () => {
  const chat = source('../components/ChatView.jsx');
  assert.match(chat, /sideChatSessions\.get\([\s\S]*?api\.streamSideChat\(sid, options\)/);
  assert.match(chat, /sideChat\.submit\(question\)/);
  assert.match(chat, /onDraftChange: sideChat\.setDraft,/);
  assert.match(chat, /<SideChatWindow\s+\{\.\.\.sideChatViewProps\}/);
  assert.match(chat, /<SideChatPanel \{\.\.\.sideChatViewProps\} \/>/);
  assert.doesNotMatch(chat, /<SideQuestion(?:Composer|Card)/);
});

// 场景:侧边聊天有两种展示 —— 顶栏按钮下的悬浮窗口,和详情面板里的页签。
// 期望:两者互斥(页签存在时不显示窗口,顶栏按钮也不算按下);点空白页签的卡片把它
//       停靠进页签,点顶栏按钮把它弹出成窗口。
// 回归:停靠 / 弹出经过 sideChat.close(),把正在生成的回答停掉;或者窗口与页签同时出现。
run('side chat docks into a preview tab and pops back out without stopping the answer', () => {
  const chat = source('../components/ChatView.jsx');
  const side = source('../components/SideChatWindow.jsx');
  const dock = between(chat, 'const openNewTabSideChat = useStableCallback', 'const openNewTabChanges');
  const toggle = between(chat, 'const toggleSideChatWindow = useStableCallback', 'const sendSelectionToSideChat');
  const undock = between(toggle, 'if (docked) {', 'return;');
  const show = between(chat, 'const showSideChat = useStableCallback', 'const openSideQuestionComposer');

  assert.match(chat, /const sideChatDocked = previewTabs\.some\(\(tab\) => tab\.type === PREVIEW_TAB_TYPES\.SIDE_CHAT\)/);
  assert.match(chat, /open=\{sideChatState\.open && !sideChatDocked\}/);
  assert.match(chat, /sideChatOpen=\{sideChatState\.open && !sideChatDocked\}/);
  assert.match(chat, /onToggleSideChat=\{toggleSideChatWindow\}/);

  assert.match(dock, /openSideChatTab\(prev, previewContext\)/);
  assert.match(dock, /sideChat\.open\(\)/);
  assert.doesNotMatch(dock, /sideChat\.close\(/);
  assert.match(undock, /closePreviewTab\(prev, \{ \.\.\.previewContext, tabKey: docked\.key \}\)/);
  assert.match(undock, /sideChat\.open\(\)/);
  assert.doesNotMatch(undock, /sideChat\.close\(/);
  // /btw、/side、「发到侧边对话」:停靠着就激活页签,不另开窗口。
  assert.match(show, /activatePreviewTab\(prev, \{ \.\.\.previewContext, tabKey: docked\.key \}\)/);
  assert.equal((chat.match(/showSideChat\(\);/g) || []).length, 3);
  // 只有关掉页签才等同最小化。
  assert.match(chat, /tab\.type === PREVIEW_TAB_TYPES\.SIDE_CHAT\)\) sideChat\.close\(\);/);
  // 页签外壳保留窗口的按键隔离,但没有 Esc 关闭,卸载时也不碰控制器。
  const panel = between(side, 'export function SideChatPanel', 'export default SideChatWindow');
  assert.match(panel, /onKeyDown=\{\(event\) => \{[\s\S]*?event\.stopPropagation\(\);/);
  assert.doesNotMatch(panel, /isDismissShortcut|onClose/);
});

// 场景:侧边回答生成中,用户切到别的会话或离开会话页。
// 期望:ChatView 的 effect 清理函数不碰侧边控制器,回答在后台继续生成;
// 只有用户点最小化 / 清空 / 停止才结束请求。
// 回归:切换会话时清理函数调用 sideChat.suspend(),把侧边回答停在「已停止」。
run('leaving a session never stops its side chat from an effect cleanup', () => {
  const chat = source('../components/ChatView.jsx');
  assert.doesNotMatch(chat, /return \(\) => sideChat\.\w+\(/);
  assert.doesNotMatch(chat, /sideChat\.suspend\(/);
});

// 场景:侧边回答还在生成,用户在侧边输入框里写了下一句。
// 期望:侧边对话没有插话,它的输入框声明 canSteer={false},按钮显示排队、响排队音。
// 回归:侧边输入框沿用主输入框的插话模式,显示「发送」,实际却排到回答结束才发。
run('side chat composer declares that it cannot steer', () => {
  const side = source('../components/SideChatWindow.jsx');
  assert.match(side, /<InputBar[\s\S]*?canSteer=\{false\}/);
});
