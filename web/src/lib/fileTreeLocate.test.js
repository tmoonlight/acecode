import assert from 'node:assert/strict';
import {
  addFileTreeRevealTarget,
  fileTreeLocatePlan,
  fileTreeLocateReloadPaths,
  mergeRevealedEntries,
  missingRevealChildren,
  pathAncestors,
  previewFileLocatePlan,
  pruneFileTreeRevealTargets,
} from './fileTreeLocate.js';

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

run('pathAncestors lists parent directories without the leaf', () => {
  assert.deepEqual(pathAncestors('src/headless/headless_runner.cpp'), ['src', 'src/headless']);
  assert.deepEqual(pathAncestors('src/worktree'), ['src']);
  assert.deepEqual(pathAncestors('AGENTS.md'), []);
});

run('fileTreeLocatePlan expands ancestors for a file', () => {
  assert.deepEqual(fileTreeLocatePlan('src/headless/headless_runner.cpp'), {
    selectedPath: 'src/headless/headless_runner.cpp',
    expandedDirs: ['src', 'src/headless'],
  });
});

run('fileTreeLocatePlan can include the directory itself', () => {
  assert.deepEqual(fileTreeLocatePlan('src/worktree/', '', { includeSelf: true }), {
    selectedPath: 'src/worktree',
    expandedDirs: ['src', 'src/worktree'],
  });
});

run('fileTreeLocatePlan strips cwd from absolute directory paths', () => {
  assert.deepEqual(fileTreeLocatePlan(
    'C:\\Users\\shao\\acecode\\src\\headless\\',
    'C:/Users/shao/acecode',
    { includeSelf: true },
  ), {
    selectedPath: 'src/headless',
    expandedDirs: ['src', 'src/headless'],
  });
});

run('fileTreeLocatePlan returns null for empty paths', () => {
  assert.equal(fileTreeLocatePlan(''), null);
  assert.equal(fileTreeLocatePlan('C:/repo', 'C:/repo', { includeSelf: true }), null);
});

run('preview file locate uses the actual workspace and expands only ancestors', () => {
  assert.deepEqual(previewFileLocatePlan({ workspaceCwd: 'C:/worktree', cwd: 'c:/WORKTREE/src', path: './lib/../app.js' }), {
    selectedPath: 'src/app.js', expandedDirs: ['src'],
  });
  assert.deepEqual(previewFileLocatePlan({ workspaceCwd: 'C:/repo', path: 'README.md' }), {
    selectedPath: 'README.md', expandedDirs: [],
  });
  assert.deepEqual(previewFileLocatePlan({ workspaceCwd: '//server/share/repo', path: '\\\\?\\UNC\\SERVER\\share\\repo\\src\\a.js' }), {
    selectedPath: 'src/a.js', expandedDirs: ['src'],
  });
});

run('preview file locate rejects outside, sibling-prefix and missing workspaces', () => {
  for (const input of [
    { workspaceCwd: 'C:/repo', path: 'C:/repo-other/a.js' },
    { workspaceCwd: 'C:/repo', path: 'src/../../a.js' },
    { workspaceCwd: 'C:/repo', cwd: 'D:/outside', path: 'a.js' },
    { workspaceCwd: 'C:/worktree', cwd: 'C:/repo', path: 'a.js' },
    { workspaceCwd: '', cwd: 'C:/repo', path: 'a.js' },
    { workspaceCwd: '/repo', path: '/REPO/a.js' },
    { workspaceCwd: '//server/share/repo', path: '//server/other/repo/a.js' },
    { workspaceCwd: 'C:/repo', path: '' },
    { workspaceCwd: 'C:/repo', path: 'C:/repo' },
  ]) assert.equal(previewFileLocatePlan(input), null, JSON.stringify(input));
});

// 触发场景:「在文件列表展示」定位 src/later/inner/created.js,而 src 在 later 建出来之前就列过、
// 后来被收起或全部折叠。期望:根目录和每一级父目录都在重拉清单里,且不重复、不含目标文件本身。
// 回归:以前只按缓存展开,src 的旧列表里没有 later,树停在 src 这一层不再往下。
run('locate reloads the root and every ancestor directory', () => {
  assert.deepEqual(fileTreeLocateReloadPaths(fileTreeLocatePlan('src/later/inner/created.js')),
    ['', 'src', 'src/later', 'src/later/inner']);
  // 聊天里定位目录时(includeSelf),目录自身也要重拉,才能看到它刚生成的子项。
  assert.deepEqual(fileTreeLocateReloadPaths(fileTreeLocatePlan('src/gen', '', { includeSelf: true })), ['', 'src', 'src/gen']);
  assert.deepEqual(fileTreeLocateReloadPaths(fileTreeLocatePlan('README.md')), ['']);
  assert.deepEqual(fileTreeLocateReloadPaths(null), []);
});

// 触发场景:反复定位不同文件。期望:同一路径只记一次并挪到最后,超过上限丢最旧的;
// 重复定位最后一个时返回原数组(不触发工作台写入)。
run('reveal targets keep the most recent unique paths', () => {
  let targets = addFileTreeRevealTarget([], '.acecode/tmp/run/check.py');
  targets = addFileTreeRevealTarget(targets, 'web/dist/index.html');
  targets = addFileTreeRevealTarget(targets, '.acecode/tmp/run/check.py');
  assert.deepEqual(targets, ['web/dist/index.html', '.acecode/tmp/run/check.py']);
  assert.equal(addFileTreeRevealTarget(targets, './.acecode/tmp/run/check.py'), targets);
  assert.deepEqual(addFileTreeRevealTarget(['a', 'b', 'c'], 'd', 3), ['b', 'c', 'd']);
  assert.equal(addFileTreeRevealTarget(targets, ''), targets);
});

// 触发场景:定位 .acecode/tmp/run/check.py 与 web/dist/index.html;服务端普通列表不含 `.` 开头的项
// 和 dist 这类目录。期望:只在缺的那一层报出缺的那一项;普通列表里已有的不算缺;别的目录不受影响。
// 回归:以前这类目标在根目录(或 web 目录)就找不到行,树完全不展开或停在 web。
run('missing reveal children are only the filtered steps toward a target', () => {
  const targets = ['.acecode/tmp/run/check.py', 'web/dist/index.html', 'src/a.js'];
  const root = [{ path: 'src' }, { path: 'web' }];
  assert.deepEqual(missingRevealChildren('', root, targets), ['.acecode']);
  assert.deepEqual(missingRevealChildren('web', [{ path: 'web/src' }], targets), ['web/dist']);
  assert.deepEqual(missingRevealChildren('.acecode', [{ path: '.acecode/tmp' }], targets), []);
  assert.deepEqual(missingRevealChildren('src', [{ path: 'src/a.js' }], targets), []);
  // 目标本身是目录、或与当前目录同名前缀(srcx 不在 src 下)时不误报。
  assert.deepEqual(missingRevealChildren('src', [], ['src', 'srcx/b.js']), []);
});

// 触发场景:根目录的完整列表(带隐藏项)里有 .acecode、.git、.env。期望:只并入要露出的 .acecode,
// .git / .env 仍不显示;顺序沿用服务端排序;两次请求之间新出现、只在普通列表里的项不丢。
run('merge adds only the revealed entries in server order', () => {
  const normal = [{ path: 'src', kind: 'dir' }, { path: 'other.js', kind: 'file' }];
  const full = [
    { path: '.acecode', kind: 'dir' }, { path: '.git', kind: 'dir' }, { path: 'src', kind: 'dir' },
    { path: '.env', kind: 'file' }, { path: 'other.js', kind: 'file' },
  ];
  assert.deepEqual(mergeRevealedEntries(normal, full, ['.acecode']).map(e => e.path), ['.acecode', 'src', 'other.js']);
  assert.deepEqual(mergeRevealedEntries([...normal, { path: 'new.js' }], full, ['.acecode']).map(e => e.path),
    ['.acecode', 'src', 'other.js', 'new.js']);
  // 完整列表里也没有要露出的项(已删除)或完整列表取失败时,原样返回普通列表。
  assert.equal(mergeRevealedEntries(normal, full, ['.gone']), normal);
  assert.equal(mergeRevealedEntries(normal, null, ['.acecode']), normal);
});

// 触发场景:定位过的 .acecode/tmp/run 被删掉(或是服务端不列的目录联接)。期望:经过它的目标
// 都去掉,别的目标保留;没有可去的时返回原数组。
// 回归保护:不清理的话,之后每次刷新都要为这个目录多发一次带隐藏项的请求。
run('prune drops targets under children that are gone', () => {
  const targets = ['.acecode/tmp/run/check.py', '.acecode/tmp/runner.txt', 'web/dist/index.html'];
  assert.deepEqual(pruneFileTreeRevealTargets(targets, ['.acecode/tmp/run']), ['.acecode/tmp/runner.txt', 'web/dist/index.html']);
  assert.equal(pruneFileTreeRevealTargets(targets, []), targets);
  assert.equal(pruneFileTreeRevealTargets(targets, ['src']), targets);
});
