import assert from 'node:assert/strict';
import { ApiError } from './api.js';
import { navigateTranscriptFile } from './transcriptFileNavigation.js';

const cwd = 'C:/repo/.acecode/worktrees/one';
const error = (status, reason) => new ApiError(status, { error: reason });
const binary = error(415, 'binary');
const tooLarge = error(415, 'file too large');

async function click(path, failures = [], options = {}) {
  const checks = [];
  const actions = [];
  await navigateTranscriptFile({
    cwd, path, mode: 'shell', signal: new AbortController().signal,
    api: { async checkFilePreview(root, file, kind) {
      checks.push([root, file, kind]);
      const failure = failures[checks.length - 1];
      if (failure) throw failure;
    } },
    openPreview: (file, line) => actions.push(['preview', file, line]),
    reveal: target => actions.push(['reveal', target]),
    ...options,
  });
  return { checks, actions };
}

const reveal = path => [['reveal', { path, kind: 'file' }]];
const preview = (path, line = null) => [['preview', path, line]];
for (const name of ['归档.ZIP', 'installer.exe', 'music.mp3', 'video.MP4', 'old.xls', 'a.doc', 'a.ppt']) {
  const result = await click('./dir/../' + name);
  assert.deepEqual(result.actions, reveal('C:\\repo\\.acecode\\worktrees\\one\\' + name));
  assert.deepEqual(result.checks, []);
}
assert.deepEqual((await click('D:/out/a.7z', [], { cwd: '' })).actions, reveal('D:\\out\\a.7z'));
assert.deepEqual((await click('bin/a.exe', [], { cwd: '' })).actions, preview('bin/a.exe'));
assert.deepEqual(await click('a.bin', [], { mode: 'browser' }), { actions: preview('a.bin'), checks: [] });

for (const [file, kind] of Object.entries({
  Makefile: 'text', 'data.unusual': 'text', 'src/x.cpp': 'text', 'readme.md': 'markdown',
  'index.html': 'text', 'data.csv': 'text', 'a.svg': 'image', 'a.PNG': 'image', 'b.pdf': 'pdf',
  'c.docx': 'word', 'd.xlsx': 'spreadsheet', 'e.xlsm': 'spreadsheet', 'f.pptx': 'presentation',
})) {
  assert.deepEqual(await click(file, [], { line: 12 }), {
    checks: [[cwd, file, kind]], actions: preview(file, 12),
  });
}

const unknown = 'D:/other/file.noformat';
const result = await click(unknown, [binary, error(415, 'unsafe text')]);
assert.deepEqual(result.checks, [['D:/other', 'file.noformat', 'text'], ['D:/other', 'file.noformat', 'editable']]);
assert.deepEqual(result.actions, reveal('D:\\other\\file.noformat'));
assert.deepEqual((await click(unknown, [binary, error(400, 'unknown workspace')])).actions, result.actions);
assert.deepEqual((await click('wide.txt', [binary])).actions, preview('wide.txt'));
assert.deepEqual((await click('/tmp/raw', [binary], { mode: 'webapp' })).actions, reveal('/tmp/raw'));
for (const [file, failure] of [
  ['big.md', tooLarge], ['big.pdf', tooLarge], ['big.docx', error(413, 'file too large')],
  ['big.pptx', tooLarge], ['unsupported.png', error(415, 'unsupported file type')],
]) {
  assert.deepEqual((await click('/tmp/' + file, [failure])).actions, reveal('/tmp/' + file));
}
for (const failure of [error(404, 'not found'), error(403, 'forbidden'), error(415, 'other'), new Error('offline')]) {
  assert.deepEqual((await click('notes.txt', [failure])).actions, preview('notes.txt'));
}
assert.deepEqual(await click('draft.txt', [tooLarge], {
  tabs: [{ cwd, path: 'draft.txt', edit: { dirty: true } }],
}), { actions: preview('draft.txt'), checks: [] });

// A late result from the previous session or click cannot activate a tab or Explorer.
for (const failure of [null, tooLarge]) {
  const controller = new AbortController();
  const pending = click('late.txt', [failure], { signal: controller.signal });
  controller.abort();
  assert.deepEqual((await pending).actions, []);
}
console.log('[pass] transcript files preserve previews and drafts, reveal unsupported files once and ignore stale checks');
