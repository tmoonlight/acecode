import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const srcRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');

function source(relativePath) {
  return fs.readFileSync(path.join(srcRoot, relativePath), 'utf8').replace(/\r\n?/g, '\n');
}

function test(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

test('shared SessionRow renders only the Sidebar-owned hover card', () => {
  const sidebar = source('components/Sidebar.jsx');
  const rowStart = sidebar.indexOf('function SessionRow({');
  const rowEnd = sidebar.indexOf('\nfunction OpencodeImportSelectAllCheckbox(', rowStart);
  assert.ok(rowStart >= 0 && rowEnd > rowStart);
  const row = sidebar.slice(rowStart, rowEnd);

  assert.match(row, /const hoverDetails = sessionHoverDetails\(s\);/);
  assert.match(row, /useContext\(SessionHoverLifecycleContext\)/);
  assert.match(row, /sessionHoverLifecycle\.activeOwner === hoverCardId/);
  assert.doesNotMatch(row, /const \[(?:hovered|focusWithin),/);
  assert.match(row, /SESSION_HOVER_LIFECYCLE_ACTIONS\.POINTER_ENTER/);
  assert.match(row, /SESSION_HOVER_LIFECYCLE_ACTIONS\.POINTER_LEAVE/);
  assert.match(row, /sessionHoverFocusIsVisible\(event\.target/);
  assert.match(row, /SESSION_HOVER_LIFECYCLE_ACTIONS\.KEYBOARD_ENTER/);
  assert.match(row, /SESSION_HOVER_LIFECYCLE_ACTIONS\.KEYBOARD_LEAVE/);
  assert.match(row, /\{hoverCardVisible && \(\s*<SessionHoverCard/);
  assert.equal((row.match(/<SessionHoverCard/g) || []).length, 1);
  assert.match(row, /aria-describedby=\{hoverCardVisible \? hoverCardId : undefined\}/);
});

test('Sidebar owns one lifecycle reducer and clears stale trigger boundaries', () => {
  const sidebar = source('components/Sidebar.jsx');

  assert.match(sidebar, /const SessionHoverLifecycleContext = createContext\(/);
  assert.match(
    sidebar,
    /useReducer\(\s*reduceSessionHoverLifecycle,\s*undefined,\s*createSessionHoverLifecycleState/,
  );
  assert.match(sidebar, /activeOwner: activeSessionHoverOwner\(sessionHoverState\)/);
  assert.match(sidebar, /<SessionHoverLifecycleContext\.Provider value=\{sessionHoverContextValue\}>/);
  assert.match(sidebar, /if \(collapsed\) clearSessionHover\(\)/);
  // 列表滚动仍先清掉悬停卡片,再同步顶部分隔线(lib/sidebarListDivider.js)。
  assert.match(sidebar, /onScroll=\{handleSidebarListScroll\}/);
  assert.match(sidebar, /const handleSidebarListScroll = useCallback\(\(\) => \{\s*clearSessionHover\(\);/);
  assert.match(sidebar, /window\.addEventListener\('pointerdown', handlePointerDown, true\)/);
  assert.match(sidebar, /window\.addEventListener\('blur', clearSessionHover\)/);
  assert.match(sidebar, /document\.addEventListener\('visibilitychange', handleVisibilityChange\)/);
  assert.match(sidebar, /SESSION_HOVER_LIFECYCLE_ACTIONS\.CLEAR_OWNER/);
});

test('hover card lazily shares Git lookup and invalidates on Git state changes', () => {
  const sidebar = source('components/Sidebar.jsx');
  const cardStart = sidebar.indexOf('function SessionHoverCard({');
  const cardEnd = sidebar.indexOf('\nfunction SessionRow({', cardStart);
  assert.ok(cardStart >= 0 && cardEnd > cardStart);
  const card = sidebar.slice(cardStart, cardEnd);

  // git info 缓存必须是**跨组件共享的单例**(lib/gitInfoCache.js),不能由
  // Sidebar 自己 new 一份 —— GitSessionPill 读同一个 cwd,各建一份就等于
  // 每次切会话都重复打一次 /api/git/info(daemon 侧 5~7 个 git 子进程)。
  assert.match(sidebar, /import \{[^}]*gitInfoCache[^}]*\} from '\.\.\/lib\/gitInfoCache\.js'/);
  assert.doesNotMatch(sidebar, /createSessionHoverGitInfoCache\(/);
  assert.match(card, /gitInfoCache\.peek\(api, cwd, owner\)/);
  assert.match(card, /gitInfoCache\.get\(api, cwd, owner\)/);
  assert.match(card, /window\.addEventListener\(GIT_STATE_CHANGED_EVENT, handleGitStateChanged\)/);
  assert.match(card, /gitInfoCache\.invalidate\(api, changedCwd \|\| cwd, owner\)/);
  assert.match(card, /computeSessionHoverCardPosition/);
  assert.match(card, /role="tooltip"/);
  assert.match(card, /createPortal\([\s\S]*document\.body/);
  assert.match(card, /details\.isGitRepository && \(/);
  assert.doesNotMatch(card, /加载|失败|错误/);
});

test('side panel shares Git lookup without losing its session API context', () => {
  const sidePanel = source('components/SidePanel.jsx');
  assert.match(sidePanel, /gitInfoCache\.get\(api, cwd, owner\)/);
  assert.match(sidePanel, /gitInfoCache\.invalidate\(api, cwd, owner\)/);
  assert.doesNotMatch(sidePanel, /gitInfoCache\.get\(cwd\)/);
});

test('hover card styling escapes sidebar clipping without intercepting controls', () => {
  const styles = source('styles/globals.css');
  const start = styles.indexOf('.ace-session-hover-card {');
  const end = styles.indexOf('@keyframes ace-opencode-import-session-flash', start);
  assert.ok(start >= 0 && end > start);
  const cardStyles = styles.slice(start, end);

  assert.match(cardStyles, /position: fixed/);
  assert.match(cardStyles, /pointer-events: none/);
  assert.match(cardStyles, /max-width: min\(420px, calc\(100vw - 16px\)\)/);
  assert.match(cardStyles, /background: var\(--ace-surface\)/);
  assert.match(cardStyles, /border: 1px solid var\(--ace-border\)/);
  assert.match(cardStyles, /box-shadow: var\(--ace-shadow-lg\)/);
  assert.match(cardStyles, /overflow-wrap: anywhere/);
  assert.match(
    cardStyles,
    /@media \(prefers-reduced-motion: reduce\) \{\s*\.ace-session-hover-card \{\s*animation: none;/,
  );
});
