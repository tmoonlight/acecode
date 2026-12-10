// 守着几条靠约定维持、改错了不会立刻报错的规矩。说明见 docs/slides.md。
import assert from 'node:assert/strict';
import fs from 'node:fs';
import { UNUSED_ENGINE_ASSETS, stripUnusedEngineAssets } from '../../../scripts/slides-engine-vite.mjs';
import { SLIDE_ACTIONS } from '../permissionToolPreview.js';
import { SLIDE_THEMES } from './themes.js';

const read = (path) => fs.readFileSync(new URL(path, import.meta.url), 'utf8');

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

run('the installed engine still has exactly the assets the build leaves out', () => {
  const dist = new URL('../../../node_modules/@betteroffice/pptx/dist/', import.meta.url);
  const chunks = fs.readdirSync(dist).filter((name) => /^(index|chunk-.*)\.js$/.test(name))
    .map((name) => fs.readFileSync(new URL(name, dist), 'utf8'));
  const found = new Set(chunks.flatMap((code) => stripUnusedEngineAssets(code).found));
  assert.deepEqual([...found].sort(), [...UNUSED_ENGINE_ASSETS].sort());
  const { code } = stripUnusedEngineAssets(`a=${UNUSED_ENGINE_ASSETS[0]};b=1`);
  assert.equal(code, 'a=new URL("about:blank");b=1');
});

run('the engine is only loaded when a presentation is opened', () => {
  assert.match(read('../../components/FilePreviewContent.jsx'), /lazy\(\(\) => import\('\.\/slides\/SlideEditor\.jsx'\)\)/);
  assert.match(read('./editorStore.js'), /import\('\.\/engine\.js'\)/);
  assert.doesNotMatch(read('./editorStore.js'), /from '\.\/engine\.js'/);
});

run('the instructions given to the model match what the page understands', () => {
  const daemon = read('../../../../src/host/session_host/slide_edit_suggestion.cpp');
  const page = read('./aiEdit.js');
  const offered = [...daemon.matchAll(/\\"op\\":\\"(\w+)\\"/g)].map((match) => match[1]).sort();
  const understood = [...new Set([...page.matchAll(/item\.op === '(\w+)'/g)].map((match) => match[1]))].sort();
  assert.deepEqual(offered, understood);
});

run('every edit the model can ask for is named in the confirmation', () => {
  const schema = read('../../../../src/adapters/slides/deck_edit.cpp').match(/properties\["action"\] = choice\(\{([^}]*)\}/)[1];
  assert.deepEqual(Object.keys(SLIDE_ACTIONS).sort(), [...schema.matchAll(/"(\w+)"/g)].map((match) => match[1]).sort());
});

run('the editor listens for keys inside itself, never on the window', () => {
  for (const file of ['SlideEditor', 'SlideStage', 'SlideRail', 'SlideToolbar']) {
    assert.doesNotMatch(read(`../../components/slides/${file}.jsx`), /(window|document)\.addEventListener\('key/, file);
  }
});

run('the looks offered by the page are the ones the daemon can make', () => {
  const daemon = read('../../../../src/adapters/slides/deck_template.cpp');
  const made = [...daemon.matchAll(/make_theme\("(\w+)", "([^"]+)", \w+, \w+,\s*\{([^}]*)\}/g)]
    .map(([, id, name, colors]) => ({ id, name, colors: colors.match(/[0-9A-F]{6}/g) }));
  assert.deepEqual(SLIDE_THEMES.map(({ id, name }) => ({ id, name })), made.map(({ id, name }) => ({ id, name })));
  SLIDE_THEMES.forEach((theme, i) => {
    assert.deepEqual(theme.accents, made[i].colors.slice(4, 7).map((color) => `#${color}`), theme.id);
  });
});
