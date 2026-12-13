// 右侧文件树接收系统文件拖入:落点规则、各平台的认领方式、复制结果的整理。
// 系统级拖放没法在 Node 里发起,这里分别模拟三条入口拿到的东西:
//   - Windows 新版 WebView2:桌面壳送回不带坐标的路径数组(__aceFileTreeAcceptFileDrop);
//   - macOS / Windows 旧版运行时:带坐标的 payload 经 routeNativeFileDrop 路由;
//   - Linux:drop 事件里的 text/uri-list(由 desktopFilesystemTransfer 解析,这里只测类型判断)。
import { readCppSource } from './cppSourcePaths.testHelper.js';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import {
  claimPendingDrop,
  dataTransferHasExternalFiles,
  FILE_TREE_DROP_DIR_ATTR,
  FILE_TREE_EXTERNAL_DROP_ATTR,
  FILE_TREE_EXTERNAL_DROP_CLAIM_MS,
  fileImportFailureMessage,
  fileTreeExternalDropSupported,
  fileTreeExternalDropTargetFrom,
  registerNativeFileTreeDrop,
  registerWindowsFileTreeClaim,
  summarizeFileImport,
  treeParentDir,
} from './fileTreeExternalDrop.js';
import { nativeFileDropTarget, routeNativeFileDrop } from './macNativeFileDrag.js';

function test(name, fn) {
  try { fn(); console.log('ok -', name); }
  catch (error) { console.error('not ok -', name); throw error; }
}

function source(path) {
  return readFileSync(fileURLToPath(new URL(path, import.meta.url)), 'utf8').replace(/\r\n?/g, '\n');
}

// 极简 DOM:每个节点有属性和父节点,closest 支持本模块用到的几种选择器。
function node(attrs = {}, parent = null) {
  const el = {
    attrs,
    parent,
    getAttribute(name) { return Object.prototype.hasOwnProperty.call(this.attrs, name) ? this.attrs[name] : null; },
    contains(other) {
      for (let cur = other; cur; cur = cur.parent) if (cur === this) return true;
      return false;
    },
    closest(selector) {
      for (let cur = this; cur; cur = cur.parent) if (matches(cur, selector)) return cur;
      return null;
    },
  };
  return el;
}

function matches(el, selector) {
  const exact = /^\[([^=\]]+)="([^"]*)"\]$/.exec(selector);
  if (exact) return el.getAttribute(exact[1]) === exact[2];
  const present = /^\[([^=\]]+)\]$/.exec(selector);
  if (present) return el.getAttribute(present[1]) !== null;
  if (selector.startsWith('.')) return String(el.attrs.class || '').split(/\s+/).includes(selector.slice(1));
  return false;
}

// 一棵树:根目录下 src(展开,里面有 a.js 和空的提示行)和 README.md。
function sampleTree() {
  const tree = node({ [FILE_TREE_EXTERNAL_DROP_ATTR]: 'true' });
  const srcWrap = node({ [FILE_TREE_DROP_DIR_ATTR]: 'src' }, tree);
  const srcRow = node({ 'data-desktop-file-path': 'src', 'data-desktop-file-kind': 'directory' }, srcWrap);
  const srcLabel = node({}, srcRow);
  const childWrap = node({}, srcWrap);
  const childRow = node({ 'data-desktop-file-path': 'src/a.js', 'data-desktop-file-kind': 'file' }, childWrap);
  const message = node({}, srcWrap);
  const readmeWrap = node({}, tree);
  const readmeRow = node({ 'data-desktop-file-path': 'README.md', 'data-desktop-file-kind': 'file' }, readmeWrap);
  return { tree, srcRow, srcLabel, childRow, message, readmeRow };
}

function transfer(types, data = {}) {
  return { types, getData: (type) => data[type] || '' };
}

// 场景:从系统拖文件,经过树上的不同位置(照 VS Code 资源管理器的落点规则)。
// 期望:文件夹行 = 这个文件夹;文件行 = 它所在的文件夹;文件夹里的提示行(空目录 / 加载中)
// 也算这个文件夹;空白处 = 根目录;只有命中文件夹行本身才触发悬停展开。
test('drop target follows the VS Code explorer rules', () => {
  const t = sampleTree();
  assert.deepEqual(
    pick(fileTreeExternalDropTargetFrom(t.srcLabel)),
    { dir: 'src', folderRow: true },
  );
  assert.deepEqual(pick(fileTreeExternalDropTargetFrom(t.childRow)), { dir: 'src', folderRow: false });
  assert.deepEqual(pick(fileTreeExternalDropTargetFrom(t.message)), { dir: 'src', folderRow: false });
  assert.deepEqual(pick(fileTreeExternalDropTargetFrom(t.readmeRow)), { dir: '', folderRow: false });
  assert.deepEqual(pick(fileTreeExternalDropTargetFrom(t.tree)), { dir: '', folderRow: false });
});

function pick(target) {
  return target ? { dir: target.dir, folderRow: target.folderRow } : null;
}

// 场景:树没开放拖入(浏览器里、面板窗口里),或者拖到了盖在树上的菜单 / 弹层上。
// 期望:不认,交给外层原有的处理。
test('ineligible trees and overlays are not drop targets', () => {
  const closedTree = node({});
  const row = node({ 'data-desktop-file-path': 'a.txt', 'data-desktop-file-kind': 'file' }, closedTree);
  assert.equal(fileTreeExternalDropTargetFrom(row), null);
  const t = sampleTree();
  const overlay = node({ 'data-ace-native-overlay': 'overlap' }, t.srcRow);
  assert.equal(fileTreeExternalDropTargetFrom(overlay), null);
  assert.equal(fileTreeExternalDropTargetFrom(null), null);
});

test('parent directory of tree paths', () => {
  assert.equal(treeParentDir('a/b/c.txt'), 'a/b');
  assert.equal(treeParentDir('c.txt'), '');
  assert.equal(treeParentDir('a\\b.txt'), 'a');
});

// 场景:区分系统文件拖入与页面里的其它拖动。
// 期望:带 Files(含路由合成悬停的占位 File)或 file:// 的 uri-list 才算;页面里拖图片
// (带 text/html)、拖文字、拖网址都不算。
test('only filesystem drags are accepted', () => {
  assert.equal(dataTransferHasExternalFiles(transfer(['Files'])), true);
  assert.equal(dataTransferHasExternalFiles(transfer(['text/uri-list'], { 'text/uri-list': 'file:///home/u/a.txt' })), true);
  assert.equal(dataTransferHasExternalFiles(transfer(['text/uri-list'], { 'text/uri-list': 'https://example.com' })), false);
  assert.equal(dataTransferHasExternalFiles(transfer(['text/html', 'text/uri-list', 'Files'])), false);
  assert.equal(dataTransferHasExternalFiles(transfer(['text/plain'])), false);
  assert.equal(dataTransferHasExternalFiles(null), false);
});

// 场景:Windows 新版 WebView2 上,drop 之后桌面壳异步送回路径。
// 期望:认领只看 drop 时记下的落点,在时限内、只用一次;超时或时间倒退都不认。
test('pending Windows drop can be claimed once within the window', () => {
  const pending = { dir: 'src', ts: 1000 };
  assert.equal(claimPendingDrop(pending, 1000 + FILE_TREE_EXTERNAL_DROP_CLAIM_MS), pending);
  assert.equal(claimPendingDrop(pending, 1001 + FILE_TREE_EXTERNAL_DROP_CLAIM_MS), null);
  assert.equal(claimPendingDrop(pending, 999), null);
  assert.equal(claimPendingDrop({ ...pending, claimed: true }, 1100), null);
  assert.equal(claimPendingDrop(null, 1100), null);
});

// 场景:同一页面里挂着多棵树(切过会话的视图),桌面壳调用全局认领函数。
// 期望:只有一棵树认领;全部注销后全局函数被删掉,不留给桌面壳一个空壳;
// 字符串形式的路径数组(旧版桌面壳)也能解析。
test('Windows claim is shared by registered trees and removed when all unregister', () => {
  const win = {};
  const calls = [];
  const offA = registerWindowsFileTreeClaim((paths) => { calls.push(['a', paths]); return false; }, win);
  const offB = registerWindowsFileTreeClaim((paths) => { calls.push(['b', paths]); return true; }, win);
  assert.equal(typeof win.__aceFileTreeAcceptFileDrop, 'function');
  assert.equal(win.__aceFileTreeAcceptFileDrop(['C:\\x.txt']), true);
  assert.equal(win.__aceFileTreeAcceptFileDrop(JSON.stringify(['C:\\y.txt'])), true);
  assert.equal(win.__aceFileTreeAcceptFileDrop([]), false);
  assert.deepEqual(calls.map(([who]) => who), ['a', 'b', 'a', 'b']);
  offA();
  assert.equal(typeof win.__aceFileTreeAcceptFileDrop, 'function');
  offB();
  assert.equal(win.__aceFileTreeAcceptFileDrop, undefined);
});

// 场景:macOS / Windows 旧版运行时,原生层带着松手坐标把路径交给路由。
// 期望:命中树上某一行时只交给这棵树登记的接收函数一次,并带上命中的元素
// (树据此算出目标文件夹);树没登记接收函数时不认。
test('coordinate router delivers file tree drops with the hit element', () => {
  const t = sampleTree();
  const received = [];
  const off = registerNativeFileTreeDrop(t.tree, (payload) => received.push(payload));
  const target = nativeFileDropTarget(t.childRow);
  assert.equal(target.kind, 'file-tree');
  assert.equal(target.element, t.tree);
  const win = { innerWidth: 100, innerHeight: 100 };
  const doc = { elementFromPoint: () => t.childRow };
  assert.equal(routeNativeFileDrop({ paths: ['/Users/u/a.png'], location: { xRatio: 0.5, yRatio: 0.5 } }, win, doc), true);
  assert.equal(received.length, 1);
  assert.deepEqual(received[0].paths, ['/Users/u/a.png']);
  assert.equal(received[0].nativeLocation, true);
  assert.equal(fileTreeExternalDropTargetFrom(received[0].element).dir, 'src');
  off();
  assert.equal(routeNativeFileDrop({ paths: ['/Users/u/a.png'], location: { xRatio: 0.5, yRatio: 0.5 } }, win, doc), false);
});

// 场景:复制完成后整理结果。
// 期望:只拖进来一个文件时给出要打开的文件;文件夹、多项不自动打开;失败和
// 「文件夹里有文件没复制成」都列出来,超过上限的折成「另有 N 项」。
test('import summary picks the file to open and lists failures', () => {
  const single = summarizeFileImport([{ status: 'imported', kind: 'file', name: 'a.txt', path: 'src/a.txt' }]);
  assert.deepEqual(single.openFile, { path: 'src/a.txt', name: 'a.txt' });
  assert.equal(single.failures.length, 0);
  assert.equal(summarizeFileImport([{ status: 'imported', kind: 'dir', name: 'docs', path: 'docs' }]).openFile, null);
  const mixed = summarizeFileImport([
    { status: 'imported', kind: 'file', name: 'a.txt', path: 'a.txt' },
    { status: 'failed', kind: 'dir', source_name: 'proj', reason: 'into_itself' },
    { status: 'imported', kind: 'dir', name: 'big', path: 'big', entries_failed: 2 },
    { status: 'skipped', kind: 'file', name: 'b.txt', reason: 'same_location' },
  ]);
  assert.equal(mixed.openFile, null);
  assert.equal(mixed.importedCount, 2);
  assert.deepEqual(mixed.failures, [
    { name: 'proj', text: '不能复制到它自己里面' },
    { name: 'big', text: '2 个文件没复制成' },
  ]);
  const many = Array.from({ length: 5 }, (_, i) => ({ name: `f${i}`, text: '复制失败' }));
  assert.equal(fileImportFailureMessage(many), 'f0:复制失败;f1:复制失败;f2:复制失败;另有 2 项');
  assert.equal(fileImportFailureMessage([]), '');
});

// 场景:普通浏览器、桌面版的面板窗口。
// 期望:都不开放(拿不到本机路径 / 桌面壳只把路径送回主窗口)。
test('external drop is limited to the desktop main window', () => {
  assert.equal(fileTreeExternalDropSupported({}), false);
  assert.equal(fileTreeExternalDropSupported({ __ACECODE_DESKTOP_SHELL__: true }), true);
  assert.equal(fileTreeExternalDropSupported({ __ACECODE_DESKTOP_SHELL__: true, __ACECODE_PANEL_WINDOW__: 'p1' }), false);
});

// 场景:Windows 新版 WebView2 的路径由桌面壳异步送回,只调写死的几个全局函数。
// 期望:桌面壳的无坐标分支先问文件树,树认领了就不再交给控制台和输入框(它们的悬停记录
// 可能还没过期,否则会两边都收);文件树的拖放事件阻止冒泡,外层「拖到对话里添加附件」
// 不会再处理同一次拖放;任何 drop 先在捕获阶段清掉树上旧的落点。
test('desktop shell and file tree are wired together', () => {
  const main = readCppSource('desktop/main.cpp').replace(/\r\n?/g, '\n');
  const legacy = main.slice(main.indexOf('var legacy=p.paths;'));
  assert.match(legacy, /^var legacy=p\.paths;"\n\s+"try\{if\(typeof window\.__aceFileTreeAcceptFileDrop==='function'&&window\.__aceFileTreeAcceptFileDrop\(legacy\)===true\)\{return;\}\}/);
  assert.ok(legacy.indexOf('__aceFileTreeAcceptFileDrop') < legacy.indexOf('__aceConsoleAcceptFileDrop(legacy)'));
  const hook = source('./useFileTreeExternalDrop.js');
  assert.match(hook, /event\.stopPropagation\(\);\n\s+if \(DOM_DROP\)/);
  assert.match(hook, /postWindowsNativeFilesystemDrop\(event\.dataTransfer\)/);
  assert.match(hook, /window\.addEventListener\('drop', forgetPending, true\)/);
  const panel = source('../components/SidePanel.jsx');
  assert.match(panel, /data-file-tree-external-drop=\{externalDropAllowed \? 'true' : undefined\}/);
  assert.match(panel, /data-file-tree-drop-dir=\{isDir \? e\.path : undefined\}/);
});
